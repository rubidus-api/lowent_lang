/* g_pass_walk.c - an address made anew each round out of a sum becomes a pointer that walks.
 *
 *     loop (%i = %a) {                         %p0 = ptradd %base, (%row + %a) << c
 *       %s = add %row, %i                      loop (%i = %a, %p = %p0) {
 *       %x = shl %s, c                  ->       ... load %p ...
 *       ... load (ptradd %base, %x) ...          next (add %i, %d), (ptradd %p, %d << c)
 *       next (add %i, %d)                      }
 *     }
 *
 * %base, %row and %d are known before the loop. All of it counts in 2^w, so what overflows does not matter.
 * Only where the sum is asked for by this address alone: a sum a check asks for as well is made anyway, and
 * %base + %i << c by itself is one operand of a load. Only where every round passes: the pointer walks in each.
 * Not for bytes: timed, those got no faster. Only in a loop that holds no other, and only while the
 * loop carries no more than MOST values and the state, for each takes a register the whole way round.
 */
#include "g_pass.h"

#include <string.h>

enum { FEW = 4, MOST = 7 }; /* FEW: at one go; the next round of the passes may add more, up to MOST */

typedef struct {
    uint32_t at;              /* the ptradd */
    uint32_t base, row, i;    /* i: a parameter of the loop */
    uint32_t init, by;        /* what i begins with and what it grows by each round */
    unsigned shift;
    g_val p, each;            /* in the copy: the pointer inside the loop, and what it grows by */
} step;

typedef struct {
    g_vec all;       /* step; those of one loop one after another */
    uint32_t *of;    /* by node: the step a ptradd is, or a loop's or next's first one; G_NONE */
    uint32_t *count; /* by node: how many values the loop or next is given besides */
    uint32_t *uses;  /* by value: how often it is asked for */
    g_val *vals;     /* those of the node being copied; a loop's parameters after it is made */
} walks;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }

/* The node that makes v, null for a parameter. */
static const g_nodeinfo *maker(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    return vi->def == G_VD_RESULT ? node(m, vi->at) : nullptr;
}

static bool number(const g_mod *m, uint32_t v, uint64_t *k) {
    const g_nodeinfo *ni = maker(m, v);
    if (!ni || ni->op != G_CONST) return false;
    *k = g_mod_const(m, ni->aux)->lo;
    return true;
}

/* Whether v is known before the loop round region body. */
static bool before(const g_mod *m, uint32_t v, uint32_t body) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    uint32_t r = vi->def == G_VD_PARAM ? vi->at : node(m, vi->at)->rgn;
    while (r != body) {
        const uint32_t up = g_mod_rgn(m, (g_region){r})->parent;
        if (up == G_NONE) return true;
        r = node(m, up)->rgn;
    }
    return false;
}

/* The next of region r's loop into *next; false when r holds a loop. */
static bool next_of(const g_mod *m, uint32_t r, uint32_t *next) {
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (ni->op == G_LOOP) return false;
        if (ni->op == G_NEXT) *next = n;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (!next_of(m, ni->sub_rgn + k, next)) return false;
    }
    return true;
}

/* Whether v is a parameter of the loop that grows by a value known before it: s->i, by and init. */
static bool grows(const g_mod *m, uint32_t body, uint32_t loop, uint32_t next, uint32_t v, step *s) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_PARAM || vi->at != body) return false;
    const g_nodeinfo *a = maker(m, g_mod_arg(m, node(m, next), vi->idx));
    if (!a || a->op != G_ADD) return false;
    for (uint32_t k = 0; k < 2; k++) {
        uint64_t c;
        const uint32_t by = g_mod_arg(m, a, 1 - k);
        if (g_mod_arg(m, a, k) != v || (!number(m, by, &c) && !before(m, by, body))) continue;
        s->i = v;
        s->by = by;
        s->init = g_mod_arg(m, node(m, loop), vi->idx);
        return true;
    }
    return false;
}

/* How region r is left without passing node `at`: bit d for d regions further out than r's own node, bit 63 for
 * another round of the loop. */
static uint64_t around(const g_mod *m, uint32_t r, uint32_t at) {
    uint64_t ways = 0;
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (n == at) return ways;
        if (ni->op == G_NEXT) return ways | 1ull << 63;
        if (ni->op == G_EXIT) return ways | 1ull << (ni->aux < 63 ? ni->aux : 63);
        if (g_op_kind((g_op)ni->op) == G_OPK_TERM) return ways; /* the function ends */
        if (ni->nsub == 0) continue;
        uint64_t in = 0;
        for (uint32_t k = 0; k < ni->nsub; k++) in |= around(m, ni->sub_rgn + k, at);
        ways |= (in & 1ull << 63) | (in & ~(1ull << 63)) >> 1;
        if (!(in & 1)) return ways;
    }
    return ways;
}

static bool is_step(const walks *x, const g_mod *m, uint32_t body, uint32_t loop, uint32_t next, uint32_t n, step *s) {
    const g_nodeinfo *ni = node(m, n);
    if (ni->op != G_PTRADD) return false;
    s->at = n;
    s->base = g_mod_arg(m, ni, 0);
    if (!before(m, s->base, body)) return false;
    uint32_t v = g_mod_arg(m, ni, 1);
    const g_nodeinfo *a = maker(m, v);
    uint64_t c = 0;
    if (!a || a->op != G_SHL || x->uses[v] != 1 || !number(m, g_mod_arg(m, a, 1), &c)) return false;
    v = g_mod_arg(m, a, 0);
    a = maker(m, v);
    s->shift = (unsigned)c;
    if (!a || a->op != G_ADD || x->uses[v] != 1) return false;
    for (uint32_t k = 0; k < 2; k++) {
        uint64_t j;
        s->row = g_mod_arg(m, a, k);
        if (!number(m, s->row, &j) && before(m, s->row, body) && grows(m, body, loop, next, g_mod_arg(m, a, 1 - k), s)) return !(around(m, body, n) >> 63);
    }
    return false;
}

static g_err steps(walks *x, const g_mod *m, g_arena *a, uint32_t r, uint32_t body, uint32_t loop, uint32_t next, uint32_t first) {
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        g_err e;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if ((e = steps(x, m, a, ni->sub_rgn + k, body, loop, next, first)) != G_OK) return e;
        step s = {0};
        const uint32_t have = x->all.len - first;
        if (have == FEW || g_mod_rgn(m, (g_region){body})->nparams + have > MOST || !is_step(x, m, body, loop, next, n, &s)) continue;
        x->of[n] = x->all.len;
        if ((e = g_vec_push(&x->all, a, &s, nullptr)) != G_OK) return e;
    }
    return G_OK;
}

static g_err two(g_b *b, const g_mod *dst, g_ty ty, g_op op, g_val u, g_val v, g_val *out) {
    const g_val a[2] = {u, v};
    g_node n;
    g_err e = g_b_op(b, op, 0, 0, a, 2, &ty, 1, 0, &n);
    if (e == G_OK) *out = g_node_result(dst, n, 0);
    return e;
}

/* v << shift */
static g_err scaled(g_b *b, const g_mod *dst, g_ty ty, g_val v, unsigned shift, g_val *out) {
    g_val c;
    g_err e = g_b_iconst(b, ty, shift, 0, &c);
    return e == G_OK ? two(b, dst, ty, G_SHL, v, c, out) : e;
}

static g_err walk_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    walks *x = vctx;
    if (x->of[n] == G_NONE) return G_OK;
    const g_nodeinfo *ni = node(src, n);
    step *s = g_vec_at(&x->all, x->of[n]);
    if (ni->op == G_PTRADD) {
        vmap[ni->res] = s->p;
        *handled = true;
        return G_OK;
    }
    for (uint32_t k = 0; k < x->count[n]; k++) {
        g_err e;
        if (ni->op == G_NEXT) {
            if ((e = two(b, dst, G_TY_PTR, G_PTRADD, s[k].p, s[k].each, &x->vals[k])) != G_OK) return e;
            continue;
        }
        const g_ty ty = (g_ty)g_mod_val(src, (g_val){s[k].i})->ty;
        g_val v;
        uint64_t c;
        if ((e = two(b, dst, ty, G_ADD, vmap[s[k].row], vmap[s[k].init], &v)) != G_OK || (e = scaled(b, dst, ty, v, s[k].shift, &v)) != G_OK ||
            (e = two(b, dst, G_TY_PTR, G_PTRADD, vmap[s[k].base], v, &x->vals[k])) != G_OK)
            return e;
        if (number(src, s[k].by, &c)) {
            const unsigned w = g_ty_bits(ty, src->ptr_bits);
            c <<= s[k].shift;
            e = g_b_iconst(b, ty, w < 64 ? c & ((1ull << w) - 1) : c, 0, &s[k].each);
        } else {
            e = scaled(b, dst, ty, vmap[s[k].by], s[k].shift, &s[k].each);
        }
        if (e != G_OK) return e;
    }
    return G_OK;
}

static void walk_made(void *vctx, uint32_t n) {
    walks *x = vctx;
    for (uint32_t k = 0; k < x->count[n]; k++) ((step *)g_vec_at(&x->all, x->of[n] + k))->p = x->vals[k];
}

g_err g_pass_walk(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_arena a;
    g_arena_init(&a, 0);
    void *of, *count, *uses;
    g_val vals[FEW];
    walks x = {.vals = vals};
    g_vec_init(&x.all, sizeof(step), alignof(step));
    const size_t nn = (size_t)m->nodes.len + 1, nv = (size_t)m->vals.len + 1;
    g_err e = g_arena_alloc(&a, nn * sizeof(uint32_t), alignof(uint32_t), &of);
    if (e == G_OK) e = g_arena_alloc(&a, nn * sizeof(uint32_t), alignof(uint32_t), &count);
    if (e == G_OK) e = g_arena_alloc(&a, nv * sizeof(uint32_t), alignof(uint32_t), &uses);
    if (e != G_OK) goto out;
    x.of = of;
    x.count = count;
    x.uses = uses;
    memset(of, 0xff, nn * sizeof(uint32_t));
    for (uint32_t n = 0; n < m->nodes.len; n++)
        for (uint32_t k = 0; k < node(m, n)->nargs; k++) x.uses[g_mod_arg(m, node(m, n), k)]++;
    for (uint32_t n = 0; n < m->nodes.len && e == G_OK; n++) {
        if (node(m, n)->op != G_LOOP) continue;
        const uint32_t body = node(m, n)->sub_rgn, first = x.all.len;
        uint32_t next = G_NONE;
        if (!next_of(m, body, &next) || next == G_NONE) continue;
        e = steps(&x, m, &a, body, body, n, next, first);
        if (x.all.len == first) continue;
        x.of[n] = x.of[next] = first;
        x.count[n] = x.count[next] = x.all.len - first;
    }
    if (e != G_OK || x.all.len == 0) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    const g_pass_more more = {.count = x.count, .vals = x.vals, .made = walk_made};
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_more(m, &dst, s, walk_cb, &x, &more);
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
