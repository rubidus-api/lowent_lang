/* g_pass_late.c - a sum only the ways out ask for is made on those ways.
 *
 *     %j = add %i, 1                 if %c {
 *     if %c { exit 2, %j }     ->      %j = add %i, 1; exit 2, %j
 *     else { yield }                 } else { yield }
 *
 * %j lies beside %i in a register of its own from where it is made to the last way out, and is copied
 * there; made on the way, it is one instruction in the register it is wanted in, and the ways that do
 * not ask for it do without. Only a sum or difference with a constant, asked for by a few exits and
 * nexts further in, and never moved into a loop. It runs last: the pass "aegraph" would put it back.
 */
#include "g_pass.h"

#include <string.h>

enum { FEW = 4 }; /* the most copies of one sum */

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }

/* The node to move that made v, or G_NONE. */
static uint32_t sum_of(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_RESULT) return G_NONE;
    const g_nodeinfo *ni = node(m, vi->at);
    if ((ni->op != G_ADD && ni->op != G_SUB) || !g_ty_is_int((g_ty)vi->ty) || vi->ty == G_TY_I128) return G_NONE;
    const g_valinfo *by = g_mod_val(m, (g_val){g_mod_arg(m, ni, 1)});
    return by->def == G_VD_RESULT && node(m, by->at)->op == G_CONST ? vi->at : G_NONE;
}

/* Whether region r lies further in than region `in`, with no loop between. */
static bool inside(const g_mod *m, uint32_t r, uint32_t in) {
    if (r == in) return false;
    while (r != in) {
        const uint32_t up = g_mod_rgn(m, (g_region){r})->parent;
        if (up == G_NONE || node(m, up)->op == G_LOOP) return false;
        r = node(m, up)->rgn;
    }
    return true;
}

typedef struct { uint8_t *asked; } late; /* by node: how many ways ask for it; 0 for one that stays */

static g_err late_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    const late *x = vctx;
    const g_nodeinfo *ni = node(src, n);
    if (x->asked[n]) {
        *handled = true;
        return G_OK;
    }
    if (ni->op != G_EXIT && ni->op != G_NEXT) return G_OK;
    for (uint32_t k = 0; k < ni->nargs; k++) {
        const uint32_t v = g_mod_arg(src, ni, k), s = sum_of(src, v);
        if (s == G_NONE || !x->asked[s]) continue;
        bool again = false; /* the same sum given twice */
        for (uint32_t i = 0; i < k; i++) again |= g_mod_arg(src, ni, i) == v;
        if (again) continue;
        const g_nodeinfo *si = node(src, s);
        const g_val a[2] = {vmap[g_mod_arg(src, si, 0)], vmap[g_mod_arg(src, si, 1)]};
        const g_ty ty = (g_ty)g_mod_val(src, (g_val){v})->ty;
        g_node out;
        const uint32_t loc = b->loc;
        g_b_set_loc(b, si->loc);
        g_err e = g_b_op(b, (g_op)si->op, si->sub, si->flags, a, 2, &ty, 1, 0, &out);
        if (e != G_OK) return e;
        g_b_set_loc(b, loc);
        vmap[v] = g_node_result(dst, out, 0);
    }
    return G_OK;
}

g_err g_pass_late(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_arena a;
    g_arena_init(&a, 0);
    void *p;
    g_err e = g_arena_alloc(&a, (size_t)m->nodes.len + 1, 1, &p);
    if (e != G_OK) goto out;
    late x = {p};
    memset(p, 0, (size_t)m->nodes.len + 1);
    for (uint32_t n = 0; n < m->nodes.len; n++) {
        const g_nodeinfo *ni = node(m, n);
        const bool way = ni->op == G_EXIT || ni->op == G_NEXT;
        for (uint32_t k = 0; k < ni->nargs; k++) {
            const uint32_t s = sum_of(m, g_mod_arg(m, ni, k));
            if (s == G_NONE) continue;
            if (way && x.asked[s] < FEW && inside(m, ni->rgn, node(m, s)->rgn)) x.asked[s]++;
            else x.asked[s] = UINT8_MAX;
        }
    }
    bool any = false;
    for (uint32_t n = 0; n < m->nodes.len; n++) {
        if (x.asked[n] == UINT8_MAX) x.asked[n] = 0;
        /* what a sum that moves is made from stays: it is asked for by the sum, no way out */
        any |= x.asked[n] > 0;
    }
    if (!any) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, s, late_cb, &x);
    if (e != G_OK) {
        g_mod_free(&dst);
        goto out;
    }
    g_mod_free(m);
    *m = dst;
    *changed = true;
out:
    g_arena_free(&a);
    return e;
}
