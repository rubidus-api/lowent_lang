/* g_pass_div.c - division by a constant as multiplication and shifts (see g_pass.h).
 *
 * A `div` or `rem` whose divisor is a constant other than 0 (and, signed, other than -1) can
 * never trap: which of the two it is, is decided here and not on every run. Its state goes
 * straight through, and its answer is computed without dividing. w is the width, a the dividend.
 *
 * Unsigned, d no power of 2: with m = ceil(2^(w+k) / d) and e = m*d - 2^(w+k) <= 2^k the quotient
 * is floor(m*a / 2^(w+k)) for every a below 2^w. The least such k is taken; when only k = ceil(log2 d)
 * will do, m has w+1 bits, and its top bit is an addition of a.
 * Signed, |d| no power of 2: with m = floor(2^(w+s) / |d|) + 1 and e = m*|d| - 2^(w+s) < 2^(s+1),
 * floor(m*a / 2^(w+s)) is the quotient for a >= 0 and one less than it for a < 0.
 * Powers of 2 are shifts; a negative dividend is first moved up by 2^k - 1, so that the shift
 * rounds towards 0. i128 has no cheap high product: there only powers of 2 are rewritten.
 *
 * tests/gir_tv.py proves both against division (check-rules), and tests/pass_test.c compares
 * every dividend at 8 bits with every divisor.
 */
#include "g_pass.h"

#include <string.h>

/* The node being built: the first error stops the rest, so the formulas read as formulas. */
typedef struct {
    g_b *b;
    g_ty ty;
    unsigned w;
    g_err err;
} dv;

static g_val kval(dv *x, uint64_t lo, uint64_t hi) {
    g_val v = {G_NONE};
    if (x->w < 64) lo &= (UINT64_C(1) << x->w) - 1;
    if (x->w <= 64) hi = 0;
    if (x->err == G_OK) x->err = g_b_iconst(x->b, x->ty, lo, hi, &v);
    return v;
}

static g_val op2(dv *x, g_op op, g_val p, g_val q) {
    g_val v = {G_NONE};
    if (x->err == G_OK) x->err = g_b_pure(x->b, op, (const g_val[]){p, q}, 2, &v);
    return v;
}

static g_val shift(dv *x, g_op op, g_val p, unsigned by) { return by == 0 ? p : op2(x, op, p, kval(x, by, 0)); }

/* floor(2^p / d) mod 2^64 and the remainder, for 2 < d < 2^63: the long division of a 1 and p zeros. */
static uint64_t pow2_div(unsigned p, uint64_t d, uint64_t *rem) {
    uint64_t q = 0, r = 1;
    for (unsigned i = 0; i < p; i++) {
        r *= 2;
        q = q * 2 + (r >= d);
        if (r >= d) r -= d;
    }
    *rem = r;
    return q;
}

/* The k with d == 2^k, or -1. */
static int log2_of(uint64_t lo, uint64_t hi) {
    if ((lo != 0) == (hi != 0)) return -1;
    uint64_t v = lo ? lo : hi;
    if (v & (v - 1)) return -1;
    int k = lo ? 0 : 64;
    while (v >>= 1) k++;
    return k;
}

/* a / d, unsigned; d is above 2, no power of 2 and at most 64 bits wide. */
static g_val udiv(dv *x, g_val a, uint64_t d) {
    unsigned w = x->w, len = 0;
    if (d >> (w - 1)) { /* above half the range: it goes in once or not at all */
        g_val c = {G_NONE}, q = {G_NONE};
        g_val dk = kval(x, d, 0);
        if (x->err == G_OK) x->err = g_b_icmp(x->b, G_ICMP_UGE, a, dk, &c);
        if (x->err == G_OK) x->err = g_b_conv(x->b, G_ZEXT, c, x->ty, &q);
        return q;
    }
    while (d >> len) len++; /* 2^(len-1) < d < 2^len, len < w */
    for (unsigned k = 0; k < len; k++) {
        uint64_t r, m = pow2_div(w + k, d, &r) + 1;
        if (d - r <= UINT64_C(1) << k) return shift(x, G_SHR_U, op2(x, G_MULHI_U, a, kval(x, m, 0)), k);
    }
    uint64_t r, m = pow2_div(w + len, d, &r) + 1; /* its top bit, 2^w, falls away in kval */
    g_val t = op2(x, G_MULHI_U, a, kval(x, m, 0));
    /* (a + t) >> len, without the carry a + t may have: t <= a */
    return shift(x, G_SHR_U, op2(x, G_ADD, shift(x, G_SHR_U, op2(x, G_SUB, a, t), 1), t), len - 1);
}

/* a / d for a signed a; 2 < d < 2^(w-1), no power of 2. */
static g_val sdiv(dv *x, g_val a, uint64_t d) {
    unsigned w = x->w, s = 0;
    uint64_t r, m;
    for (;; s++) { /* ends: at s = ceil(log2 d) - 1, d - r <= d < 2^(s+1) */
        m = pow2_div(w + s, d, &r) + 1;
        if (d - r < UINT64_C(2) << s) break;
    }
    g_val h = op2(x, G_MULHI_S, a, kval(x, m, 0));
    if (m >> (w - 1)) h = op2(x, G_ADD, h, a); /* mulhi.s read m as m - 2^w */
    g_val neg = shift(x, G_SHR_U, a, w - 1);
    return op2(x, G_ADD, shift(x, G_SHR_S, h, s), neg);
}

static g_err div_cb(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)ctx, (void)dst;
    const g_nodeinfo *ni = g_mod_node(src, (g_node){n});
    g_op op = (g_op)ni->op;
    if (op != G_DIV_S && op != G_DIV_U && op != G_REM_S && op != G_REM_U) return G_OK;
    const g_valinfo *vi = g_mod_val(src, (g_val){g_mod_arg(src, ni, 1)});
    if (vi->def != G_VD_RESULT || g_mod_node(src, (g_node){vi->at})->op != G_CONST) return G_OK;
    const g_const *c = g_mod_const(src, g_mod_node(src, (g_node){vi->at})->aux);

    dv x = {.b = b, .ty = (g_ty)g_mod_val(src, (g_val){ni->res})->ty, .err = G_OK};
    unsigned w = x.w = g_ty_bits(x.ty, src->ptr_bits);
    bool sg = op == G_DIV_S || op == G_REM_S, rem = op == G_REM_S || op == G_REM_U, neg = false;
    uint64_t lo = c->lo, hi = w > 64 ? c->hi : 0, ones = w < 64 ? (UINT64_C(1) << w) - 1 : ~UINT64_C(0);
    lo &= ones;
    if (lo == 0 && hi == 0) return G_OK; /* always traps */
    if (sg) {
        if (lo == ones && (w <= 64 || hi == ~UINT64_C(0))) return G_OK; /* -1: traps at the least a */
        neg = w > 64 ? hi >> 63 : lo >> (w - 1);
        if (neg) { /* the magnitude; that of the least value is itself, read unsigned */
            lo = (~lo + 1) & ones;
            hi = w > 64 ? ~hi + (lo == 0) : 0;
        }
    }
    int k = log2_of(lo, hi);
    if (k < 0 && w > 64) return G_OK;

    g_val a = vmap[g_mod_arg(src, ni, 0)], v;
    if (k >= 0) {
        uint64_t mlo = k >= 64 ? 0 : ~UINT64_C(0) << k, mhi = k > 64 ? ~UINT64_C(0) << (k - 64) : ~UINT64_C(0);
        if (!sg) {
            v = rem ? op2(&x, G_AND, a, kval(&x, ~mlo, ~mhi)) : shift(&x, G_SHR_U, a, (unsigned)k);
        } else {
            g_val up = a; /* a, moved up by 2^k - 1 when it is negative */
            if (k > 0) up = op2(&x, G_ADD, a, shift(&x, G_SHR_U, shift(&x, G_SHR_S, a, w - 1), w - (unsigned)k));
            v = rem ? op2(&x, G_SUB, a, op2(&x, G_AND, up, kval(&x, mlo, mhi))) : shift(&x, G_SHR_S, up, (unsigned)k);
        }
    } else {
        v = sg ? sdiv(&x, a, lo) : udiv(&x, a, lo);
        if (rem) v = op2(&x, G_SUB, a, op2(&x, G_MUL, v, kval(&x, lo, 0)));
    }
    if (neg && !rem) v = op2(&x, G_SUB, kval(&x, 0, 0), v); /* the remainder's sign is the dividend's */
    if (x.err != G_OK) return x.err;
    vmap[ni->res] = v;
    if (ni->nres > 1) vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 2)];
    *handled = true;
    return G_OK;
}

g_err g_pass_div(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    bool any = false;
    for (uint32_t n = 0; n < m->nodes.len && !any; n++) {
        g_op op = (g_op)g_mod_node(m, (g_node){n})->op;
        any = op == G_DIV_S || op == G_DIV_U || op == G_REM_S || op == G_REM_U;
    }
    if (!any) return G_OK;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, s, div_cb, nullptr);
    if (e == G_OK) return g_pass_commit_if_changed(m, &dst, changed);
    g_mod_free(&dst);
    return e;
}
