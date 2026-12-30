/* g_pass_apart.c - a check of several things asks each of them by itself.
 *
 *     %c = or %a, %b                 $2 = trapif %a, $1 code=9
 *     $2 = trapif %c, $1 code=9  ->  $3 = trapif %b, $2 code=9
 *
 * Which of them fires cannot be told from outside: the trap, its place and all that was done before are the
 * same, and nothing lies between. A comparison and a jump that is never taken cost less than making two bits,
 * joining them and asking again, and a check that is found never to fire can go while the other stays. It runs
 * behind "sets", which makes one question of several about one value.
 */
#include "g_pass.h"

enum { MOST = 4 }; /* checks made of one */

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }

/* The `or` of bits that made v, or null. */
static const g_nodeinfo *joined(const g_mod *m, uint32_t v) {
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (vi->def != G_VD_RESULT || vi->ty != G_TY_I1) return nullptr;
    const g_nodeinfo *ni = node(m, vi->at);
    return ni->op == G_OR ? ni : nullptr;
}

/* What v asks, into part[]: how many, or more than MOST. */
static unsigned parts(const g_mod *m, uint32_t v, uint32_t part[MOST], unsigned n) {
    const g_nodeinfo *o = n < MOST ? joined(m, v) : nullptr;
    if (o) return n = parts(m, g_mod_arg(m, o, 0), part, n), parts(m, g_mod_arg(m, o, 1), part, n);
    if (n < MOST) part[n] = v;
    return n + 1;
}

static g_err apart_cb(void *ctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    (void)ctx, (void)dst;
    const g_nodeinfo *ni = node(src, n);
    uint32_t part[MOST];
    if (ni->op != G_TRAPIF || !joined(src, g_mod_arg(src, ni, 0))) return G_OK;
    const unsigned k = parts(src, g_mod_arg(src, ni, 0), part, 0);
    if (k > MOST) return G_OK;
    g_val st = vmap[g_mod_arg(src, ni, 1)];
    for (unsigned i = 0; i < k; i++) {
        const g_err e = g_b_trapif(b, vmap[part[i]], (g_trap){ni->aux}, st, &st);
        if (e != G_OK) return e;
    }
    vmap[ni->res] = st;
    *handled = true;
    return G_OK;
}

g_err g_pass_apart(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    bool any = false;
    uint32_t part[MOST];
    for (uint32_t n = 0; n < m->nodes.len && !any; n++) {
        const g_nodeinfo *ni = node(m, n);
        any = ni->op == G_TRAPIF && joined(m, g_mod_arg(m, ni, 0)) && parts(m, g_mod_arg(m, ni, 0), part, 0) <= MOST;
    }
    if (!any) return G_OK;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    for (uint32_t f = 0; f < m->syms.len && e == G_OK; f++)
        if (g_mod_sym(m, (g_sym){f})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, f, apart_cb, nullptr);
    if (e != G_OK) {
        g_mod_free(&dst);
        return e;
    }
    g_mod_free(m);
    *m = dst;
    *changed = true;
    return G_OK;
}
