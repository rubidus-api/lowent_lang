/* g_pass_strength.c - a product with a loop's counter is carried round the loop as a sum.
 *
 *     loop (%i = %a) {                    %m0 = mul %n, %a
 *       ... %m = mul %n, %i ...    ->     loop (%i = %a, %m = %m0) {
 *       next (add %i, 1)                    ... next (add %i, 1), (add %m, %n)
 *     }                                   }
 *
 * Both count in 2^w, where n * (i + k) = n * i + n * k whatever overflows. Only a plain `mul`: one whose
 * overflow is asked for stays. Only in a loop that holds no other, n known before it and not a constant
 * (a processor multiplies by many of those with a shift), and for no more than FEW products a loop, for
 * each one takes a register the whole way round.
 */
#include "g_pass.h"

#include <string.h>

enum { FEW = 2 };

typedef struct {
    uint32_t i, by;  /* the counter (a parameter of the loop) and n */
    uint32_t init;   /* what the counter begins with */
    uint64_t step;
    g_val m;         /* in the copy: the product, inside the loop */
    g_val each;      /* what it grows by */
} product;

typedef struct {
    g_vec all;       /* product; those of one loop one after another */
    uint32_t *of;    /* by node: the product a mul is, or a loop's or next's first one; G_NONE */
    uint32_t *count; /* by node: how many values the loop or next is given besides */
    g_val *vals;     /* those of the node being copied; a loop's parameters after it is made */
} strength;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }

static bool number(const g_mod *m, uint32_t v, uint64_t *k) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_RESULT || node(m, vi->at)->op != G_CONST) return false;
    *k = g_mod_const(m, node(m, vi->at)->aux)->lo;
    return true;
}

/* Whether region r is `in` or lies in it. */
static bool within(const g_mod *m, uint32_t r, uint32_t in) {
    while (r != in) {
        const uint32_t up = g_mod_rgn(m, (g_region){r})->parent;
        if (up == G_NONE) return false;
        r = node(m, up)->rgn;
    }
    return true;
}

static uint32_t region_of(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    return vi->def == G_VD_PARAM ? vi->at : node(m, vi->at)->rgn;
}

/* The next of region r's loop into *next; false when r holds a loop. */
static bool next_of(const g_mod *m, uint32_t r, uint32_t *next) {
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (ni->op == G_LOOP) return false;
        if (ni->op == G_NEXT) *next = n; /* there is one: only the body itself ends in it */
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (!next_of(m, ni->sub_rgn + k, next)) return false;
    }
    return true;
}

/* Whether parameter v of the loop round region body grows by a constant each round. */
static bool counter(const g_mod *m, uint32_t body, const g_nodeinfo *next, uint32_t v, uint64_t *step) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_PARAM || vi->at != body) return false;
    const g_valinfo *to = g_mod_val(m, (g_val){g_mod_arg(m, next, vi->idx)});
    if (to->def != G_VD_RESULT) return false;
    const g_nodeinfo *a = node(m, to->at);
    if (a->op != G_ADD && a->op != G_SUB) return false;
    if (g_mod_arg(m, a, 0) != v || !number(m, g_mod_arg(m, a, 1), step)) return false;
    if (a->op == G_SUB) *step = 0 - *step;
    return true;
}

/* The products of region r (of the loop round region body) onto x->all, from index first on. */
static g_err products(strength *x, const g_mod *m, g_arena *a, uint32_t r, uint32_t body, uint32_t loop, uint32_t next, uint32_t first) {
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        g_err e;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if ((e = products(x, m, a, ni->sub_rgn + k, body, loop, next, first)) != G_OK) return e;
        if (ni->op != G_MUL) continue;
        const g_ty ty = (g_ty)g_mod_val(m, (g_val){ni->res})->ty;
        if (!g_ty_is_int(ty) || ty == G_TY_I1 || ty == G_TY_I128) continue;
        for (uint32_t k = 0; k < 2; k++) {
            product p = {.i = g_mod_arg(m, ni, k), .by = g_mod_arg(m, ni, 1 - k)};
            uint64_t c;
            if (!counter(m, body, node(m, next), p.i, &p.step) || number(m, p.by, &c) || within(m, region_of(m, p.by), body)) continue;
            uint32_t at = first;
            while (at < x->all.len && (((product *)g_vec_at(&x->all, at))->i != p.i || ((product *)g_vec_at(&x->all, at))->by != p.by)) at++;
            if (at == x->all.len) {
                if (at - first == FEW) continue;
                p.init = g_mod_arg(m, node(m, loop), g_mod_val(m, (g_val){p.i})->idx);
                if ((e = g_vec_push(&x->all, a, &p, nullptr)) != G_OK) return e;
            }
            x->of[n] = at;
            break;
        }
    }
    return G_OK;
}

static g_err times(g_b *b, const g_mod *dst, g_ty ty, g_op op, g_val u, g_val v, g_val *out) {
    const g_val a[2] = {u, v};
    g_node n;
    g_err e = g_b_op(b, op, 0, 0, a, 2, &ty, 1, 0, &n);
    if (e == G_OK) *out = g_node_result(dst, n, 0);
    return e;
}

static g_err strength_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    strength *x = vctx;
    if (x->of[n] == G_NONE) return G_OK;
    const g_nodeinfo *ni = node(src, n);
    product *p = g_vec_at(&x->all, x->of[n]);
    if (ni->op == G_MUL) {
        vmap[ni->res] = p->m;
        *handled = true;
        return G_OK;
    }
    for (uint32_t k = 0; k < x->count[n]; k++) {
        const g_ty ty = (g_ty)g_mod_val(src, (g_val){p[k].i})->ty;
        g_err e;
        if (ni->op == G_NEXT) {
            if ((e = times(b, dst, ty, G_ADD, p[k].m, p[k].each, &x->vals[k])) != G_OK) return e;
            continue;
        }
        if ((e = times(b, dst, ty, G_MUL, vmap[p[k].by], vmap[p[k].init], &x->vals[k])) != G_OK) return e;
        p[k].each = vmap[p[k].by];
        if (p[k].step != 1) {
            const unsigned w = g_ty_bits(ty, src->ptr_bits);
            g_val s;
            if ((e = g_b_iconst(b, ty, w < 64 ? p[k].step & ((1ull << w) - 1) : p[k].step, 0, &s)) != G_OK ||
                (e = times(b, dst, ty, G_MUL, p[k].each, s, &p[k].each)) != G_OK)
                return e;
        }
    }
    return G_OK;
}

/* A loop of the copy has its parameters: the products of its body are named. */
static void strength_made(void *vctx, uint32_t n) {
    strength *x = vctx;
    for (uint32_t k = 0; k < x->count[n]; k++) ((product *)g_vec_at(&x->all, x->of[n] + k))->m = x->vals[k];
}

g_err g_pass_strength(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_arena a;
    g_arena_init(&a, 0);
    void *of, *count;
    g_val vals[FEW];
    strength x = {.vals = vals};
    g_vec_init(&x.all, sizeof(product), alignof(product));
    const size_t nn = (size_t)m->nodes.len + 1;
    g_err e = g_arena_alloc(&a, nn * sizeof(uint32_t), alignof(uint32_t), &of);
    if (e == G_OK) e = g_arena_alloc(&a, nn * sizeof(uint32_t), alignof(uint32_t), &count);
    if (e != G_OK) goto out;
    x.of = of;
    x.count = count;
    memset(of, 0xff, nn * sizeof(uint32_t));
    memset(count, 0, nn * sizeof(uint32_t));
    for (uint32_t n = 0; n < m->nodes.len && e == G_OK; n++) {
        if (node(m, n)->op != G_LOOP) continue;
        const uint32_t body = node(m, n)->sub_rgn, first = x.all.len;
        uint32_t next = G_NONE;
        if (!next_of(m, body, &next) || next == G_NONE) continue;
        e = products(&x, m, &a, body, body, n, next, first);
        if (x.all.len == first) continue;
        x.of[n] = x.of[next] = first;
        x.count[n] = x.count[next] = x.all.len - first;
    }
    if (e != G_OK || x.all.len == 0) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    const g_pass_more more = {.count = x.count, .vals = x.vals, .made = strength_made};
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_more(m, &dst, s, strength_cb, &x, &more);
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
