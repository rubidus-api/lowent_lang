/* g_pass_merge.c - a loop parameter, or a result of a region, that is one value whichever way it came,
 * or that nobody asks for.
 *
 *     %r, $e = loop (%i = %z, %p = %a, $l = $s) { ... next %j, %p, $m }
 *
 * %p is %a in every round, so %p goes and what asks for it asks for %a. A front end that hands every
 * live variable to every loop writes mostly such parameters, and each costs a register all the way
 * round. The same for a result that every exit gives the same value.
 *
 * p is v when every value given for it is v, or p itself, or was found to be v before: true at the
 * first round, and at each later one if it was in the round before. v has to be seen where p's node
 * stands: a value made inside the region is another in every round, and is not seen after it.
 * A parameter asked for only to be given to itself, or to others nobody asks for, goes likewise, also when
 * something is made of it on the way: a counter that only counts.
 * States are left alone.
 */
#include "g_pass.h"

#include <string.h>

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static const g_regioninfo *rgn(const g_mod *m, uint32_t r) { return g_mod_rgn(m, (g_region){r}); }

uint32_t g_pass_given_to(const g_mod *m, uint32_t n) {
    const g_nodeinfo *ni = node(m, n);
    if (ni->op == G_LOOP) return rgn(m, ni->sub_rgn)->params;
    if (ni->op == G_NEXT) return rgn(m, ni->rgn)->params;
    if (ni->op != G_EXIT) return G_NONE;
    uint32_t r = ni->rgn;
    for (uint32_t k = 0; k < ni->aux; k++) r = node(m, rgn(m, r)->parent)->rgn;
    return node(m, rgn(m, r)->parent)->res;
}

/* The node whose parameter or result v is, and the region v lies in. */
static uint32_t owner(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    return vi->def == G_VD_RESULT ? vi->at : rgn(m, vi->at)->parent;
}

static uint32_t home(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    return vi->def == G_VD_RESULT ? node(m, vi->at)->rgn : vi->at;
}

/* Whether region r is region in or lies in it. */
static bool within(const g_mod *m, uint32_t r, uint32_t in) {
    while (r != in) {
        uint32_t up = rgn(m, r)->parent;
        if (up == G_NONE) return false;
        r = node(m, up)->rgn;
    }
    return true;
}

static uint32_t of(const uint32_t *gone, uint32_t v) {
    while (gone[v] != G_NONE) v = gone[v];
    return v;
}

enum : uint32_t { MANY = G_NONE - 1 };

/* Marks in gone, with G_PASS_UNASKED, the parameters and results nobody asks for. Whether there are any. */
static g_err unasked(const g_mod *m, g_arena *a, uint32_t *gone, bool *any) {
    void *p;
    g_err e = g_arena_alloc(a, ((size_t)m->vals.len + 1) * sizeof(bool), alignof(bool), &p);
    if (e != G_OK) return e;
    bool *asked = p;
    memset(asked, 0, (size_t)m->vals.len + 1);
    for (bool more = true; more;) {
        more = false;
        for (uint32_t n = m->nodes.len; n-- > 0;) {
            const uint32_t to = g_pass_given_to(m, n);
            if (g_op_flags((g_op)node(m, n)->op) & G_OPF_PURE) { /* asks for something only when it is asked for */
                bool wanted = false;
                for (uint32_t k = 0; k < node(m, n)->nres; k++) wanted |= asked[node(m, n)->res + k];
                if (!wanted) continue;
            }
            for (uint32_t k = 0; k < node(m, n)->nargs; k++) {
                const uint32_t v = of(gone, g_mod_arg(m, node(m, n), k));
                if (asked[v] || (to != G_NONE && (gone[to + k] != G_NONE || !asked[to + k]))) continue;
                asked[v] = more = true;
            }
        }
    }
    for (uint32_t v = 0; v < m->vals.len; v++) {
        const uint32_t o = owner(m, v);
        if (asked[v] || gone[v] != G_NONE || o == G_NONE || node(m, o)->nsub == 0 || g_mod_val(m, (g_val){v})->ty == G_TY_ST) continue;
        gone[v] = G_PASS_UNASKED;
        *any = true;
    }
    return G_OK;
}

g_err g_pass_merge(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_arena a;
    g_arena_init(&a, 0);
    size_t nv = (size_t)m->vals.len + 1;
    void *p;
    g_err e = g_arena_alloc(&a, 2 * nv * sizeof(uint32_t), alignof(uint32_t), &p);
    if (e != G_OK) goto out;
    uint32_t *gone = p, *one = gone + nv; /* one: the only value given but itself, G_NONE for none, MANY */
    memset(gone, 0xff, nv * sizeof *gone);
    for (bool found = true; found;) {
        found = false;
        memset(one, 0xff, nv * sizeof *one);
        for (uint32_t n = 0; n < m->nodes.len; n++) {
            uint32_t to = g_pass_given_to(m, n);
            for (uint32_t k = 0; to != G_NONE && k < node(m, n)->nargs; k++) {
                uint32_t v = of(gone, g_mod_arg(m, node(m, n), k)), *w = &one[to + k];
                if (v != to + k && v != *w) *w = *w == G_NONE ? v : (uint32_t)MANY;
            }
        }
        for (uint32_t v = 0; v < m->vals.len; v++) {
            if (gone[v] != G_NONE || one[v] >= MANY || g_mod_val(m, (g_val){v})->ty == G_TY_ST) continue;
            if (!within(m, node(m, owner(m, v))->rgn, home(m, one[v]))) continue;
            gone[v] = one[v];
            found = *changed = true;
        }
    }
    for (uint32_t v = 0; v < m->vals.len; v++)
        if (gone[v] != G_NONE) gone[v] = of(gone, v);
    if ((e = unasked(m, &a, gone, changed)) != G_OK || !*changed) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_leave_out(m, &dst, s, gone);
    if (e == G_OK) {
        g_mod_free(m);
        *m = dst;
    } else {
        g_mod_free(&dst);
    }
out:
    g_arena_free(&a);
    if (e != G_OK) *changed = false;
    return e;
}
