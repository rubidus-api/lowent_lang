/* g_pass_count.c - counting what holds, without a branch.
 *
 *     %r = block { ...                        %r = block { ...
 *       if %c { %y = add %x, 1; exit 1, %y }    %b = zext %c
 *       else { yield }                   ->     %y = add %x, %b
 *       yield %x }                              yield %y }
 *
 * and the same with `sub`. Where %y is made before the `if`, for something else asks for it, or both are
 * any two values made before, one is taken by the comparison:
 *
 *     if %c { exit k+1, %y } else { yield }   ->   %z = select %c, %y, %x
 *     exit k, %x                                   exit k, %z
 *
 * A processor guesses such a branch, and in a loop over data it guesses wrong
 * about as often as the data turns; the sum costs the same every time. Only in a loop that holds no
 * other, where the arm does nothing but add the one, and everything else given is the same both ways.
 * A sum only for a comparison x86-64 has in the carry (equal or not, or unsigned): `adc` then costs what a
 * branch guessed right does. A bit made with `setcc` first made such a loop twice as slow on even data.
 */
#include "g_pass.h"

typedef struct {
    uint32_t yield; /* the node to write otherwise, G_NONE outside of one */
    uint32_t which; /* its operand that is one or the other */
    g_val got;
} counting;

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }

static bool is_one(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_RESULT || node(m, vi->at)->op != G_CONST) return false;
    const g_const *c = g_mod_const(m, node(m, vi->at)->aux);
    return c->lo == 1 && c->hi == 0;
}

static bool has_loop(const g_mod *m, uint32_t r) {
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (ni->op == G_LOOP) return true;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (has_loop(m, ni->sub_rgn + k)) return true;
    }
    return false;
}

/* Whether region r stands in a loop that holds no other. */
static bool innermost(const g_mod *m, uint32_t r) {
    for (;;) {
        const uint32_t up = g_mod_rgn(m, (g_region){r})->parent;
        if (up == G_NONE) return false;
        if (node(m, up)->op == G_LOOP) return !has_loop(m, r);
        r = node(m, up)->rgn;
    }
}

/* Whether c is a comparison of integers, with carry one the carry can hold. */
static bool compares(const g_mod *m, uint32_t c, bool carry) {
    const g_valinfo *vi = g_mod_val(m, (g_val){c});
    if (vi->def != G_VD_RESULT) return false;
    const g_nodeinfo *d = node(m, vi->at);
    return d->op == G_ICMP && (!carry || d->sub <= G_ICMP_NE || d->sub >= G_ICMP_ULT) &&
           g_mod_val(m, (g_val){g_mod_arg(m, d, 0)})->ty != G_TY_I128;
}

/* Whether node n is such an if: *add its sum, G_NONE for two values made before, and *which the operand of
 * the way out after it that is one or the other. */
static bool counts(const g_mod *m, uint32_t n, uint32_t *add, uint32_t *which) {
    const g_nodeinfo *ni = node(m, n);
    if (ni->op != G_IF || ni->nres != 0 || ni->next == G_NONE || !compares(m, g_mod_arg(m, ni, 0), false)) return false;
    const g_nodeinfo *y = node(m, ni->next);
    if (y->op != G_EXIT) return false;
    const uint32_t no = g_mod_rgn(m, (g_region){ni->sub_rgn + 1})->first, s = g_mod_rgn(m, (g_region){ni->sub_rgn})->first;
    if (no == G_NONE || node(m, no)->op != G_EXIT || node(m, no)->aux != 0 || s == G_NONE) return false;
    const g_nodeinfo *si = node(m, s), *e = si;
    const bool sum = si->op == G_ADD || si->op == G_SUB;
    if (sum) {
        if (si->next == G_NONE || !is_one(m, g_mod_arg(m, si, 1)) || !compares(m, g_mod_arg(m, ni, 0), true)) return false;
        e = node(m, si->next);
    }
    if (e->op != G_EXIT || e->aux != y->aux + 1 || e->nargs != y->nargs) return false;
    *which = G_NONE;
    for (uint32_t k = 0; k < e->nargs; k++) {
        const uint32_t a = g_mod_arg(m, e, k), b = g_mod_arg(m, y, k);
        if (a == b) continue;
        const g_ty ty = (g_ty)g_mod_val(m, (g_val){a})->ty;
        if (!(g_ty_is_int(ty) || (ty == G_TY_PTR && !sum)) || ty == G_TY_I1 || ty == G_TY_I128) return false;
        if (*which != G_NONE || (sum && (a != si->res || b != g_mod_arg(m, si, 0)))) return false;
        *which = k;
    }
    *add = sum ? s : G_NONE;
    return *which != G_NONE && innermost(m, ni->rgn);
}

static g_err count_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    counting *x = vctx;
    const g_nodeinfo *ni = node(src, n);
    g_err e;
    if (n == x->yield) {
        g_arena tmp;
        void *p;
        g_arena_init(&tmp, 0);
        if ((e = g_arena_alloc(&tmp, ni->nargs * sizeof(g_val), alignof(g_val), &p)) == G_OK) {
            g_val *a = p;
            for (uint32_t k = 0; k < ni->nargs; k++) a[k] = vmap[g_mod_arg(src, ni, k)];
            a[x->which] = x->got;
            e = g_b_exit(b, ni->aux, a, ni->nargs);
        }
        g_arena_free(&tmp);
        x->yield = G_NONE;
        *handled = true;
        return e;
    }
    uint32_t s, which;
    if (!counts(src, n, &s, &which)) return G_OK;
    *handled = true;
    if (s == G_NONE) {
        const g_nodeinfo *y = node(src, ni->next), *yes = node(src, g_mod_rgn(src, (g_region){ni->sub_rgn})->first);
        const uint32_t v = g_mod_arg(src, yes, which);
        const g_val a[3] = {vmap[g_mod_arg(src, ni, 0)], vmap[v], vmap[g_mod_arg(src, y, which)]};
        const g_ty ty = (g_ty)g_mod_val(src, (g_val){v})->ty;
        g_node out;
        if ((e = g_b_op(b, G_SELECT, 0, 0, a, 3, &ty, 1, 0, &out)) != G_OK) return e;
        *x = (counting){ni->next, which, g_node_result(dst, out, 0)};
        return G_OK;
    }
    const g_nodeinfo *si = node(src, s);
    const g_ty ty = (g_ty)g_mod_val(src, (g_val){si->res})->ty;
    g_val a[2] = {vmap[g_mod_arg(src, si, 0)], {G_NONE}};
    g_node out;
    if ((e = g_b_conv(b, G_ZEXT, vmap[g_mod_arg(src, ni, 0)], ty, &a[1])) != G_OK) return e;
    g_b_set_loc(b, si->loc);
    if ((e = g_b_op(b, (g_op)si->op, si->sub, si->flags, a, 2, &ty, 1, 0, &out)) != G_OK) return e;
    *x = (counting){ni->next, which, g_node_result(dst, out, 0)};
    return G_OK;
}

g_err g_pass_count(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    bool any = false;
    uint32_t s, which;
    for (uint32_t n = 0; n < m->nodes.len && !any; n++) any = counts(m, n, &s, &which);
    if (!any) return G_OK;
    counting x = {.yield = G_NONE};
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    for (uint32_t f = 0; f < m->syms.len && e == G_OK; f++)
        if (g_mod_sym(m, (g_sym){f})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, f, count_cb, &x);
    if (e != G_OK) {
        g_mod_free(&dst);
        return e;
    }
    g_mod_free(m);
    *m = dst;
    *changed = true;
    return G_OK;
}
