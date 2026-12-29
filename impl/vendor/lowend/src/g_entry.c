/* g_entry.c - see g_entry.h. */
#include "g_entry.h"

#include <string.h>

static unsigned bytes_of(g_ty t, unsigned ptr_bits) {
    unsigned b = t == G_TY_I1 ? 8 : g_ty_bits(t, ptr_bits);
    return b / 8;
}

/* A value of type t at p + off; its state token follows *st. */
static g_err load_at(g_b *b, g_val p, uint64_t off, g_ty t, g_val *st, g_val *out) {
    g_err e;
    g_val o, q, v;
    unsigned n = bytes_of(t, b->m->ptr_bits);
    if ((e = g_b_iconst(b, G_TY_I64, off, 0, &o)) != G_OK) return e;
    if ((e = g_b_pure(b, G_PTRADD, (const g_val[]){p, o}, 2, &q)) != G_OK) return e;
    if ((e = g_b_load(b, t == G_TY_I1 ? G_TY_I8 : t, q, n, *st, &v, st)) != G_OK) return e;
    if (t == G_TY_I1) return g_b_conv(b, G_TRUNC, v, G_TY_I1, out);
    *out = v;
    return G_OK;
}

static g_err store_at(g_b *b, g_val p, uint64_t off, g_ty t, g_val v, g_val *st) {
    g_err e;
    g_val o, q;
    unsigned n = bytes_of(t, b->m->ptr_bits);
    if (t == G_TY_I1 && (e = g_b_conv(b, G_ZEXT, v, G_TY_I8, &v)) != G_OK) return e;
    if ((e = g_b_iconst(b, G_TY_I64, off, 0, &o)) != G_OK) return e;
    if ((e = g_b_pure(b, G_PTRADD, (const g_val[]){p, o}, 2, &q)) != G_OK) return e;
    return g_b_store(b, q, v, n, *st, st);
}

/* Gives f, whose np parameters and nr results hold no state token, one more parameter and result:
 * the token, which every return hands back. */
static g_err give_state(g_mod *m, g_sym f, g_ty *pt, uint32_t np, g_ty *rt, uint32_t nr) {
    g_err e;
    g_ftype ft;
    pt[np] = rt[nr] = G_TY_ST;
    if ((e = g_mod_ftype(m, pt, np + 1, rt, nr + 1, &ft)) != G_OK) return e;
    g_syminfo *si = g_mod_sym(m, f);
    if (si->pabi) {
        void *p;
        if ((e = g_arena_alloc(&m->arena, (np + 1) * sizeof(g_pabi), alignof(g_pabi), &p)) != G_OK) return e;
        memcpy(p, si->pabi, np * sizeof(g_pabi));
        ((g_pabi *)p)[np] = (g_pabi){.st = G_NONE};
        si->pabi = p;
    }
    si->ftype = ft.i;
    /* parameters are consecutive values, so all of them move to the end */
    g_regioninfo *body = g_mod_rgn(m, (g_region){si->body});
    uint32_t was = body->params, now = m->vals.len;
    for (uint32_t k = 0; k <= np; k++) {
        g_valinfo v = {.ty = (uint8_t)pt[k], .def = G_VD_PARAM, .at = si->body, .idx = k};
        if ((e = g_vec_push(&m->vals, &m->arena, &v, nullptr)) != G_OK) return e;
    }
    body->params = now, body->nparams = np + 1;
    for (uint32_t k = 0; k < m->args.len; k++) {
        uint32_t *v = g_vec_at(&m->args, k);
        if (*v >= was && *v - was < np) *v = *v - was + now;
    }
    for (uint32_t n = 0; n < m->nodes.len; n++) {
        g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        if (ni->op != G_RETURN) continue;
        uint32_t r = ni->rgn;
        while (r != G_NONE && g_mod_rgn(m, (g_region){r})->parent != G_NONE)
            r = g_mod_node(m, (g_node){g_mod_rgn(m, (g_region){r})->parent})->rgn;
        if (r != si->body) continue;
        uint32_t first = m->args.len, st = now + np;
        for (uint32_t k = 0; k <= ni->nargs; k++) {
            uint32_t v = k < ni->nargs ? *(uint32_t *)g_vec_at(&m->args, ni->args + k) : st;
            if ((e = g_vec_push(&m->args, &m->arena, &v, nullptr)) != G_OK) return e;
        }
        ni->args = first, ni->nargs++;
    }
    return G_OK;
}

static uint8_t kind_of(g_ty t) {
    return g_ty_is_int(t) ? G_ENTRY_INT : t == G_TY_PTR ? G_ENTRY_PTR : G_ENTRY_FLOAT;
}

g_err g_entry_add(g_mod *m, g_sym f, const char *name, const char *sig_name, g_sym *entry, const char **why) {
    if (m == nullptr || name == nullptr || sig_name == nullptr || entry == nullptr || why == nullptr)
        return G_ERR_INVALID_ARG;
    *why = nullptr;
    if (f.i >= m->syms.len || g_mod_sym(m, f)->kind != G_SK_FUNC) {
        *why = "not a function of the module";
        return G_OK;
    }
    g_sym taken;
    if (g_mod_find_sym(m, name, strlen(name), &taken) == G_OK || g_mod_find_sym(m, sig_name, strlen(sig_name), &taken) == G_OK) {
        *why = "the module already has a symbol of the entry's name";
        return G_OK;
    }
    /* f's types, copied: adding to the module may move them */
    const g_ftypeinfo *fi = g_mod_ftypeinfo(m, (g_ftype){g_mod_sym(m, f)->ftype});
    uint32_t np = fi->nparams, nr = fi->nres;
    if (np > G_ENTRY_MAX || nr > G_ENTRY_MAX) {
        *why = "more than 64 parameters or results";
        return G_OK;
    }
    g_ty pt[G_ENTRY_MAX + 1], rt[G_ENTRY_MAX + 1];
    for (uint32_t k = 0; k < np; k++) pt[k] = g_mod_ftype_param(m, fi, k);
    for (uint32_t k = 0; k < nr; k++) rt[k] = g_mod_ftype_result(m, fi, k);
    bool takes = np && pt[np - 1] == G_TY_ST, gives = nr && rt[nr - 1] == G_TY_ST;
    if (takes != gives) {
        *why = takes ? "it takes a state token and gives none, and a G-IR call passes one in and out"
                     : "it gives a state token and takes none, and a G-IR call passes one in and out";
        return G_OK;
    }
    for (uint32_t k = 0; k < np + nr; k++)
        if (g_ty_is_lane(k < np ? pt[k] : rt[k - np])) {
            *why = "it takes or gives lanes, which a program's arguments and output do not spell";
            return G_OK;
        }
    g_err e;
    g_ftype ft;
    g_region body;
    if (!takes) {
        if ((e = give_state(m, f, pt, np, rt, nr)) != G_OK) return e;
        np++, nr++;
    }
    if ((e = g_mod_ftype(m, (const g_ty[]){G_TY_PTR, G_TY_PTR, G_TY_ST}, 3, (const g_ty[]){G_TY_ST}, 1, &ft)) != G_OK) return e;
    if ((e = g_mod_func(m, name, strlen(name), ft, entry, &body)) != G_OK) return e;
    g_b b;
    g_b_init(&b, m, body);
    g_val in = g_region_param(m, body, 0), out = g_region_param(m, body, 1), st = g_region_param(m, body, 2);
    g_val args[G_ENTRY_MAX + 1];
    uint32_t j = 0;
    for (uint32_t k = 0; k < np; k++) /* the values first: the state handed to f follows every load */
        if (pt[k] != G_TY_ST && (e = load_at(&b, in, (uint64_t)G_ENTRY_SLOT * j++, pt[k], &st, &args[k])) != G_OK) return e;
    for (uint32_t k = 0; k < np; k++)
        if (pt[k] == G_TY_ST) args[k] = st;
    g_node call;
    if ((e = g_b_call(&b, f, args, np, &call)) != G_OK) return e;
    for (uint32_t k = 0; k < nr; k++)
        if (rt[k] == G_TY_ST) st = g_node_result(m, call, k);
    j = 0;
    for (uint32_t k = 0; k < nr; k++)
        if (rt[k] != G_TY_ST &&
            (e = store_at(&b, out, (uint64_t)G_ENTRY_SLOT * j++, rt[k], g_node_result(m, call, k), &st)) != G_OK)
            return e;
    if ((e = g_b_return(&b, &st, 1)) != G_OK) return e;
    /* the description */
    uint8_t sig[2 + 4 * G_ENTRY_MAX];
    uint32_t n = 2, va = 0, vr = 0;
    for (uint32_t k = 0; k < np; k++)
        if (pt[k] != G_TY_ST) sig[n++] = kind_of(pt[k]), sig[n++] = (uint8_t)g_ty_bits(pt[k], m->ptr_bits), va++;
    for (uint32_t k = 0; k < nr; k++)
        if (rt[k] != G_TY_ST) sig[n++] = kind_of(rt[k]), sig[n++] = (uint8_t)g_ty_bits(rt[k], m->ptr_bits), vr++;
    sig[0] = (uint8_t)va, sig[1] = (uint8_t)vr;
    g_sym sd;
    return g_mod_data(m, sig_name, strlen(sig_name), 1, sig, n, &sd);
}
