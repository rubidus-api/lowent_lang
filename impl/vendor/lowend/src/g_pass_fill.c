/* g_pass_fill.c - a loop that only writes one byte over and over is memset.
 *
 *     $e = loop (%i = 0, $l = $s) {
 *       ... if %i < %n { $m = store (%p + %i * 8), 0, $l; next %i + 1, $m } else { exit $l } ...
 *     }
 *
 * becomes $e = memset %p, 0, %n * 8, $s. The body is walked twice, once with the answer that goes round
 * and once with the other: the first way has to end in `next` with i + 1 after one store, the second has to
 * leave the loop with no store at all, and nothing else on either way may touch memory or trap. The value
 * stored is a constant of equal bytes, each round's place starts where the one before it ended, and %n and
 * %p are made before the loop.
 *
 * %n * 8 does not overflow: the loop writes all those bytes, and no object has 2^63 of them.
 * A module that defines memset itself is left as it is: its loop would call itself.
 */
#include "g_pass.h"

#include <string.h>

enum { FI_NAMES = 32 };

typedef struct {
    const g_mod *m;
    uint32_t loop;                  /* the node */
    uint32_t i;                     /* its counter */
    uint32_t n;                     /* the counter goes up to here */
    uint32_t base;
    uint64_t byte;
    unsigned shift;                 /* each round writes 1 << shift bytes */
    bool goes;                      /* the way walked: the one that goes round */
    uint32_t stores;
    uint32_t ends;                  /* the exit or next it came to */
    uint32_t nnames;
    struct { uint32_t v, is; } names[FI_NAMES]; /* what the blocks gone through gave */
} fi;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }
static const g_regioninfo *rgn(const g_mod *m, uint32_t r) { return g_mod_rgn(m, (g_region){r}); }

static uint32_t of(const fi *x, uint32_t v) {
    for (uint32_t k = x->nnames; k-- > 0;)
        if (x->names[k].v == v) v = x->names[k].is; /* it was given earlier than the block it came out of */
    return v;
}

/* The node that made v, null for a parameter. */
static const g_nodeinfo *made(const fi *x, uint32_t v) {
    const g_valinfo *vi = g_mod_val(x->m, (g_val){v});
    return vi->def == G_VD_RESULT ? node(x->m, vi->at) : nullptr;
}

static bool number(const fi *x, uint32_t v, uint64_t *k) {
    const g_nodeinfo *ni = made(x, v);
    if (!ni || ni->op != G_CONST || !g_ty_is_int((g_ty)g_mod_val(x->m, (g_val){v})->ty)) return false;
    const g_const *c = g_mod_const(x->m, ni->aux);
    *k = c->lo;
    return c->hi == 0 || g_mod_val(x->m, (g_val){v})->ty != G_TY_I128;
}

/* Whether v is made before the loop, and so is the same in every round. */
static bool before(const fi *x, uint32_t v) {
    const g_valinfo *vi = g_mod_val(x->m, (g_val){v});
    uint32_t r = vi->def == G_VD_RESULT ? node(x->m, vi->at)->rgn : vi->at;
    for (uint32_t at = node(x->m, x->loop)->rgn;;) {
        if (at == r) return true;
        const uint32_t up = rgn(x->m, at)->parent;
        if (up == G_NONE) return false;
        at = node(x->m, up)->rgn;
    }
}

/* Whether the answer to c is known on the way walked: c asks whether the counter is still below n. */
static bool answer(fi *x, uint32_t c, bool *yes) {
    const g_nodeinfo *q = made(x, of(x, c));
    if (!q || q->op != G_ICMP) return false;
    uint32_t l = of(x, g_mod_arg(x->m, q, 0)), r = of(x, g_mod_arg(x->m, q, 1));
    g_icmp p = (g_icmp)q->sub;
    if (r == x->i) {
        const uint32_t t = l;
        l = r;
        r = t;
        p = p == G_ICMP_UGT ? G_ICMP_ULT : p == G_ICMP_ULE ? G_ICMP_UGE : p == G_ICMP_EQ || p == G_ICMP_NE ? p : G_ICMP_SLT;
    }
    if (l != x->i || r == x->i || !before(x, r) || (x->n != G_NONE && x->n != r)) return false;
    x->n = r;
    if (p == G_ICMP_ULT || p == G_ICMP_NE) *yes = x->goes;
    else if (p == G_ICMP_UGE || p == G_ICMP_EQ) *yes = !x->goes;
    else return false;
    return true;
}

/* The store of a round: base + (i << shift), a constant of equal bytes. */
static bool stores(fi *x, const g_nodeinfo *ni) {
    if (ni->flags & G_NF_VOLATILE || x->stores++) return false;
    const uint32_t v = of(x, g_mod_arg(x->m, ni, 1));
    const g_ty ty = (g_ty)g_mod_val(x->m, (g_val){v})->ty;
    uint64_t k, by;
    if (!g_ty_is_int(ty) || ty == G_TY_I128 || ty == G_TY_I1 || !number(x, v, &k)) return false;
    const unsigned bytes = g_ty_bits(ty, x->m->ptr_bits) / 8;
    x->shift = bytes == 1 ? 0 : bytes == 2 ? 1 : bytes == 4 ? 2 : 3;
    x->byte = k & 0xFF;
    for (unsigned b = 1; b < bytes; b++)
        if ((k >> 8 * b & 0xFF) != x->byte) return false;
    const g_nodeinfo *at = made(x, of(x, g_mod_arg(x->m, ni, 0)));
    if (!at || at->op != G_PTRADD) return false;
    x->base = of(x, g_mod_arg(x->m, at, 0));
    if (!before(x, x->base)) return false;
    const uint32_t off = of(x, g_mod_arg(x->m, at, 1));
    if (off == x->i) return bytes == 1;
    const g_nodeinfo *o = made(x, off);
    if (!o || o->nargs != 2 || of(x, g_mod_arg(x->m, o, 0)) != x->i || !number(x, of(x, g_mod_arg(x->m, o, 1)), &by)) return false;
    return (o->op == G_SHL && by == x->shift) || (o->op == G_MUL && by == bytes);
}

/* Walks region r. False: something stands in the way. x->ends: where the way leaves r. */
static bool walk(fi *x, uint32_t r) {
    for (uint32_t n = rgn(x->m, r)->first; n != G_NONE; n = node(x->m, n)->next) {
        const g_nodeinfo *ni = node(x->m, n);
        const g_op op = (g_op)ni->op;
        if (op == G_EXIT || op == G_NEXT) {
            x->ends = n;
            return true;
        }
        if (op == G_IF || op == G_BLOCK) {
            bool yes = true;
            if (op == G_IF && !answer(x, g_mod_arg(x->m, ni, 0), &yes)) return false;
            if (!walk(x, ni->sub_rgn + (yes ? 0 : 1))) return false;
            const uint32_t to = g_pass_given_to(x->m, x->ends);
            const g_nodeinfo *e = node(x->m, x->ends);
            uint32_t up = e->rgn;
            if (e->op == G_EXIT)
                for (uint32_t k = 0; k < e->aux; k++) up = node(x->m, rgn(x->m, up)->parent)->rgn;
            if (e->op == G_NEXT || rgn(x->m, up)->parent != n) return true; /* it goes further out */
            for (uint32_t k = 0; k < e->nargs; k++) {
                if (x->nnames == FI_NAMES) return false;
                x->names[x->nnames].is = of(x, g_mod_arg(x->m, e, k));
                x->names[x->nnames++].v = to + k;
            }
        } else if (op == G_STORE) {
            if (!stores(x, ni)) return false;
        } else if (!g_op_is_said(op) && (ni->nsub || !(g_op_flags(op) & G_OPF_PURE))) {
            return false;
        }
    }
    return false;
}

/* What result k of the loop is after it: the counter came to n, or it was there before. */
static uint32_t left_with(const fi *x, uint32_t v) {
    v = of(x, v);
    if (v == x->i) return x->n;
    return before(x, v) ? v : G_NONE;
}

static bool is_fill(fi *x, uint32_t n) {
    const g_nodeinfo *ni = node(x->m, n);
    if (ni->op != G_LOOP || ni->nargs != 2) return false;
    uint64_t k;
    *x = (fi){.m = x->m, .loop = n, .i = rgn(x->m, ni->sub_rgn)->params, .n = G_NONE};
    const g_ty ty = (g_ty)g_mod_val(x->m, (g_val){x->i})->ty;
    if (g_mod_val(x->m, (g_val){x->i + 1})->ty != G_TY_ST || !g_ty_is_int(ty) || g_ty_bits(ty, x->m->ptr_bits) != x->m->ptr_bits) return false;
    if (!number(x, g_mod_arg(x->m, ni, 0), &k) || k != 0) return false;
    x->goes = true;
    if (!walk(x, ni->sub_rgn) || x->stores != 1 || node(x->m, x->ends)->op != G_NEXT || x->n == G_NONE) return false;
    const g_nodeinfo *step = made(x, of(x, g_mod_arg(x->m, node(x->m, x->ends), 0)));
    if (!step || step->op != G_ADD || of(x, g_mod_arg(x->m, step, 0)) != x->i || !number(x, of(x, g_mod_arg(x->m, step, 1)), &k) || k != 1) return false;
    x->goes = false;
    x->nnames = x->stores = 0;
    if (!walk(x, ni->sub_rgn) || x->stores || node(x->m, x->ends)->op != G_EXIT) return false;
    if (g_pass_given_to(x->m, x->ends) != ni->res) return false; /* it leaves more than the loop */
    for (uint32_t r = 0; r + 1 < ni->nres; r++)
        if (left_with(x, g_mod_arg(x->m, node(x->m, x->ends), r)) == G_NONE) return false;
    return ni->nres > 0;
}

static g_err fill_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    fi *x = vctx;
    if (!is_fill(x, n)) return G_OK;
    const g_nodeinfo *ni = node(src, n);
    const g_ty ty = (g_ty)g_mod_val(src, (g_val){x->i})->ty, st = G_TY_ST;
    g_val len = vmap[x->n], by;
    g_node out;
    g_err e;
    if (x->shift) {
        g_val a[2] = {len, {G_NONE}};
        if ((e = g_b_iconst(b, ty, x->shift, 0, &a[1])) != G_OK || (e = g_b_op(b, G_SHL, 0, 0, a, 2, &ty, 1, 0, &out)) != G_OK) return e;
        len = g_node_result(dst, out, 0);
    }
    if ((e = g_b_iconst(b, G_TY_I8, x->byte, 0, &by)) != G_OK) return e;
    const g_val a[4] = {vmap[x->base], by, len, vmap[g_mod_arg(src, ni, 1)]};
    if ((e = g_b_op(b, G_MEMSET, 0, 0, a, 4, &st, 1, 0, &out)) != G_OK) return e;
    for (uint32_t r = 0; r + 1 < ni->nres; r++) vmap[ni->res + r] = vmap[left_with(x, g_mod_arg(src, node(src, x->ends), r))];
    vmap[ni->res + ni->nres - 1] = g_node_result(dst, out, 0);
    *handled = true;
    return G_OK;
}

g_err g_pass_fill(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_sym own;
    if (g_mod_find_sym(m, "memset", 6, &own) == G_OK && g_mod_sym(m, own)->kind == G_SK_FUNC) return G_OK;
    fi x = {.m = m};
    bool any = false;
    for (uint32_t n = 0; n < m->nodes.len && !any; n++) any = is_fill(&x, n);
    if (!any) return G_OK;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, s, fill_cb, &x);
    if (e != G_OK) {
        g_mod_free(&dst);
        return e;
    }
    g_mod_free(m);
    *m = dst;
    *changed = true;
    return G_OK;
}
