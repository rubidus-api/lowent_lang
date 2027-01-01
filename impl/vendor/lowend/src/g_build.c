/* g_build.c - the G-IR builder: appends nodes and regions to a module. */
#include "g_ir.h"

#include <string.h>

void g_b_init(g_b *b, g_mod *m, g_region at) {
    b->m = m;
    b->at = at;
    b->loc = G_NONE;
}

static bool ty_ok(g_ty t) { return t > G_TY_NONE && t < G_TY_COUNT; }

static bool val_ok(const g_mod *m, g_val v) { return v.i < m->vals.len; }

static g_ty val_ty(const g_mod *m, g_val v) { return (g_ty)g_mod_val(m, v)->ty; }

/* The region is open: it exists and its last node is not a terminator. */
static bool region_open(const g_mod *m, g_region r) {
    if (r.i >= m->rgns.len) return false;
    const g_regioninfo *ri = g_mod_rgn(m, r);
    if (ri->last == G_NONE) return true;
    return g_op_kind((g_op)g_mod_node(m, (g_node){ri->last})->op) != G_OPK_TERM;
}

/* Appends a node to b->at with its operands, results and nsub fresh regions of kind `rk`
 * (the last of them `rk_last`). Counts and types are checked by the callers. */
static g_err append(g_b *b, g_op op, unsigned sub, unsigned nflags, const g_val *args,
                    uint32_t nargs, const g_ty *rtys, uint32_t nres, uint32_t aux,
                    uint32_t nsub, g_rkind rk, g_rkind rk_last, g_node *out) {
    g_mod *m = b->m;
    g_err e;
    if (!region_open(m, b->at)) return G_ERR_INVALID_ARG;
    if ((nargs > 0 && args == nullptr) || (nres > 0 && rtys == nullptr)) return G_ERR_INVALID_ARG;
    if (sub > 255 || nflags > 255) return G_ERR_INVALID_ARG;
    for (uint32_t k = 0; k < nargs; k++) if (!val_ok(m, args[k])) return G_ERR_INVALID_ARG;
    for (uint32_t k = 0; k < nres; k++) if (!ty_ok(rtys[k])) return G_ERR_INVALID_ARG;

    if ((e = g_vec_reserve(&m->args, &m->arena, (uint64_t)m->args.len + nargs)) != G_OK) return e;
    if ((e = g_vec_reserve(&m->vals, &m->arena, (uint64_t)m->vals.len + nres)) != G_OK) return e;
    if ((e = g_vec_reserve(&m->rgns, &m->arena, (uint64_t)m->rgns.len + nsub)) != G_OK) return e;
    if ((e = g_vec_reserve(&m->nodes, &m->arena, (uint64_t)m->nodes.len + 1)) != G_OK) return e;

    uint32_t n = m->nodes.len;
    g_nodeinfo ni = {
        .op = (uint8_t)op, .sub = (uint8_t)sub, .flags = (uint8_t)nflags,
        .ty = (uint8_t)(nres > 0 ? rtys[0] : G_TY_NONE),
        .args = m->args.len, .nargs = nargs, .res = m->vals.len, .nres = nres, .aux = aux,
        .sub_rgn = nsub > 0 ? m->rgns.len : G_NONE, .nsub = nsub,
        .rgn = b->at.i, .prev = g_mod_rgn(m, b->at)->last, .next = G_NONE, .loc = b->loc,
    };
    for (uint32_t k = 0; k < nargs; k++) {
        if ((e = g_vec_push(&m->args, &m->arena, &args[k].i, nullptr)) != G_OK) return e;
    }
    for (uint32_t k = 0; k < nres; k++) {
        g_valinfo v = {.ty = (uint8_t)rtys[k], .def = G_VD_RESULT, .at = n, .idx = k};
        if ((e = g_vec_push(&m->vals, &m->arena, &v, nullptr)) != G_OK) return e;
    }
    for (uint32_t k = 0; k < nsub; k++) {
        g_regioninfo r = {.kind = (uint8_t)(k + 1 == nsub ? rk_last : rk), .params = m->vals.len,
                          .nparams = 0, .first = G_NONE, .last = G_NONE, .parent = n};
        if ((e = g_vec_push(&m->rgns, &m->arena, &r, nullptr)) != G_OK) return e;
    }
    if ((e = g_vec_push(&m->nodes, &m->arena, &ni, nullptr)) != G_OK) return e;

    g_regioninfo *ri = g_mod_rgn(m, b->at);
    if (ri->last == G_NONE) ri->first = n;
    else g_mod_node(m, (g_node){ri->last})->next = n;
    ri->last = n;
    if (out) out->i = n;
    return G_OK;
}

g_err g_b_op(g_b *b, g_op op, unsigned sub, unsigned node_flags, const g_val *args,
             uint32_t nargs, const g_ty *rtys, uint32_t nres, uint32_t aux, g_node *out) {
    if (b == nullptr || b->m == nullptr || (unsigned)op >= G_OP_COUNT) return G_ERR_INVALID_ARG;
    g_opkind k = g_op_kind(op);
    if (k == G_OPK_REGION) return G_ERR_INVALID_ARG; /* g_b_if, g_b_loop, ... */
    if (node_flags & ~(unsigned)(G_NF_NT | G_NF_VOLATILE | G_NF_CABI)) return G_ERR_INVALID_ARG;
    if ((nargs > 0 && args == nullptr) || (nres > 0 && rtys == nullptr)) return G_ERR_INVALID_ARG;
    if ((node_flags & G_NF_VOLATILE) && op != G_LOAD && op != G_STORE) return G_ERR_INVALID_ARG;
    if ((node_flags & G_NF_CABI) && op != G_CALLI) return G_ERR_INVALID_ARG;
    g_shape s = g_op_shape(op, (node_flags & G_NF_NT) != 0);
    if (!s.ok) return G_ERR_INVALID_ARG;
    uint32_t st = s.state ? 1u : 0u;
    if (s.nargs >= 0 ? nargs != (uint32_t)s.nargs + st : nargs < st) return G_ERR_INVALID_ARG;
    if (k == G_OPK_TERM) {
        if (nres != 0) return G_ERR_INVALID_ARG;
    } else if (s.nres >= 0 ? nres != (uint32_t)s.nres + st : nres < st) {
        return G_ERR_INVALID_ARG;
    }
    if (st) {
        if (args == nullptr || !val_ok(b->m, args[nargs - 1]) || val_ty(b->m, args[nargs - 1]) != G_TY_ST)
            return G_ERR_INVALID_ARG;
        if (k != G_OPK_TERM && rtys[nres - 1] != G_TY_ST) return G_ERR_INVALID_ARG;
    }
    if (g_op_subk(op) == G_SUBK_NONE && sub != 0 && !g_op_has_class(op) && !g_op_has_lane(op)) return G_ERR_INVALID_ARG;
    return append(b, op, sub, node_flags, args, nargs, rtys, nres, aux, 0, G_RK_BLOCK, G_RK_BLOCK, out);
}

static g_err one(g_b *b, g_op op, unsigned sub, unsigned nf, const g_val *args, uint32_t nargs,
                 const g_ty *rtys, uint32_t nres, uint32_t aux, g_val *out) {
    if (out == nullptr) return G_ERR_INVALID_ARG;
    g_node n;
    g_err e = g_b_op(b, op, sub, nf, args, nargs, rtys, nres, aux, &n);
    if (e == G_OK) *out = g_node_result(b->m, n, 0);
    return e;
}

static g_err two(g_b *b, g_op op, unsigned sub, unsigned nf, const g_val *args, uint32_t nargs,
                 const g_ty *rtys, uint32_t aux, g_val *a, g_val *c) {
    if (a == nullptr || c == nullptr) return G_ERR_INVALID_ARG;
    g_node n;
    g_err e = g_b_op(b, op, sub, nf, args, nargs, rtys, 2, aux, &n);
    if (e == G_OK) {
        *a = g_node_result(b->m, n, 0);
        *c = g_node_result(b->m, n, 1);
    }
    return e;
}

static g_err push_const(g_mod *m, uint64_t lo, uint64_t hi, uint32_t *idx) {
    g_const c = {lo, hi};
    return g_vec_push(&m->consts, &m->arena, &c, idx);
}

g_err g_b_iconst(g_b *b, g_ty ty, uint64_t lo, uint64_t hi, g_val *out) {
    if (b == nullptr || !g_ty_is_int(ty) || (ty != G_TY_I128 && hi != 0)) return G_ERR_INVALID_ARG;
    unsigned bits = g_ty_bits(ty, b->m->ptr_bits);
    if (bits < 64 && (lo >> bits) != 0) return G_ERR_INVALID_ARG;
    if (!region_open(b->m, b->at)) return G_ERR_INVALID_ARG;
    uint32_t c;
    g_err e = push_const(b->m, lo, hi, &c);
    if (e != G_OK) return e;
    return one(b, G_CONST, 0, 0, nullptr, 0, &ty, 1, c, out);
}

g_err g_b_fconst(g_b *b, g_ty ty, uint64_t bits, g_val *out) {
    if (b == nullptr || !g_ty_is_float(ty)) return G_ERR_INVALID_ARG;
    if (ty == G_TY_F32 && (bits >> 32) != 0) return G_ERR_INVALID_ARG;
    if (!region_open(b->m, b->at)) return G_ERR_INVALID_ARG;
    uint32_t c;
    g_err e = push_const(b->m, bits, 0, &c);
    if (e != G_OK) return e;
    return one(b, G_CONST, 0, 0, nullptr, 0, &ty, 1, c, out);
}

g_err g_b_pure(g_b *b, g_op op, const g_val *args, uint32_t nargs, g_val *out) {
    if (b == nullptr || nargs == 0 || args == nullptr || !val_ok(b->m, args[0])) return G_ERR_INVALID_ARG;
    if (!(g_op_flags(op) & G_OPF_PURE)) return G_ERR_INVALID_ARG;
    g_ty t = val_ty(b->m, args[0]);
    return one(b, op, 0, 0, args, nargs, &t, 1, 0, out);
}

g_err g_b_ovf(g_b *b, g_op op, g_val x, g_val y, g_val *v, g_val *o) {
    if (b == nullptr || !val_ok(b->m, x) || g_op_sig(op) != G_SIG_INT_OVF) return G_ERR_INVALID_ARG;
    g_val a[2] = {x, y};
    g_ty r[2] = {val_ty(b->m, x), G_TY_I1};
    return two(b, op, 0, 0, a, 2, r, 0, v, o);
}

static bool is_divrem(g_op op) { return op == G_DIV_S || op == G_DIV_U || op == G_REM_S || op == G_REM_U; }

g_err g_b_divst(g_b *b, g_op op, g_val x, g_val y, g_val st, g_val *v, g_val *st_out) {
    if (b == nullptr || !is_divrem(op) || !val_ok(b->m, x)) return G_ERR_INVALID_ARG;
    g_val a[3] = {x, y, st};
    g_ty r[2] = {val_ty(b->m, x), G_TY_ST};
    return two(b, op, 0, 0, a, 3, r, 0, v, st_out);
}

g_err g_b_divnt(g_b *b, g_op op, g_val x, g_val y, g_val *v) {
    if (b == nullptr || !is_divrem(op) || !val_ok(b->m, x)) return G_ERR_INVALID_ARG;
    g_val a[2] = {x, y};
    g_ty t = val_ty(b->m, x);
    return one(b, op, 0, G_NF_NT, a, 2, &t, 1, 0, v);
}

g_err g_b_icmp(g_b *b, g_icmp pred, g_val x, g_val y, g_val *out) {
    if (b == nullptr || (unsigned)pred >= G_ICMP_COUNT) return G_ERR_INVALID_ARG;
    g_val a[2] = {x, y};
    g_ty t = G_TY_I1;
    return one(b, G_ICMP, pred, 0, a, 2, &t, 1, 0, out);
}

g_err g_b_fcmp(g_b *b, g_fcmp pred, g_val x, g_val y, g_val *out) {
    if (b == nullptr || (unsigned)pred >= G_FCMP_COUNT) return G_ERR_INVALID_ARG;
    g_val a[2] = {x, y};
    g_ty t = G_TY_I1;
    return one(b, G_FCMP, pred, 0, a, 2, &t, 1, 0, out);
}

g_err g_b_select(g_b *b, g_val c, g_val x, g_val y, g_val *out) {
    if (b == nullptr || !val_ok(b->m, x)) return G_ERR_INVALID_ARG;
    g_val a[3] = {c, x, y};
    g_ty t = val_ty(b->m, x);
    return one(b, G_SELECT, 0, 0, a, 3, &t, 1, 0, out);
}

g_err g_b_conv(g_b *b, g_op op, g_val x, g_ty to, g_val *out) {
    if (b == nullptr) return G_ERR_INVALID_ARG;
    g_sig s = g_op_sig(op);
    bool ok = s == G_SIG_EXT || s == G_SIG_TRUNC || s == G_SIG_ITOF || s == G_SIG_FRESIZE ||
              s == G_SIG_BITCAST;
    if (!ok) return G_ERR_INVALID_ARG;
    return one(b, op, 0, 0, &x, 1, &to, 1, 0, out);
}

g_err g_b_fcvt(g_b *b, g_op op, g_val x, g_ty to, g_val st, g_val *v, g_val *st_out) {
    if (b == nullptr || g_op_sig(op) != G_SIG_FTOI) return G_ERR_INVALID_ARG;
    g_val a[2] = {x, st};
    g_ty r[2] = {to, G_TY_ST};
    return two(b, op, 0, 0, a, 2, r, 0, v, st_out);
}

static bool align_ok(uint64_t a) { return a != 0 && (a & (a - 1)) == 0 && a <= (1u << 30); }

g_err g_b_load(g_b *b, g_ty ty, g_val p, uint32_t align, g_val st, g_val *v, g_val *st_out) {
    if (b == nullptr || !align_ok(align)) return G_ERR_INVALID_ARG;
    g_val a[2] = {p, st};
    g_ty r[2] = {ty, G_TY_ST};
    return two(b, G_LOAD, 0, 0, a, 2, r, align, v, st_out);
}

g_err g_b_store(g_b *b, g_val p, g_val v, uint32_t align, g_val st, g_val *st_out) {
    if (b == nullptr || !align_ok(align)) return G_ERR_INVALID_ARG;
    g_val a[3] = {p, v, st};
    g_ty t = G_TY_ST;
    return one(b, G_STORE, 0, 0, a, 3, &t, 1, align, st_out);
}

g_err g_b_slot(g_b *b, uint64_t size, uint64_t align, g_val st, g_val *p, g_val *st_out) {
    if (b == nullptr || size == 0 || !align_ok(align)) return G_ERR_INVALID_ARG;
    if (!region_open(b->m, b->at)) return G_ERR_INVALID_ARG;
    uint32_t c;
    g_err e = push_const(b->m, size, align, &c);
    if (e != G_OK) return e;
    g_ty r[2] = {G_TY_PTR, G_TY_ST};
    return two(b, G_SLOT, 0, 0, &st, 1, r, c, p, st_out);
}

g_err g_b_symaddr(g_b *b, g_sym s, g_val *out) {
    if (b == nullptr || s.i >= b->m->syms.len) return G_ERR_INVALID_ARG;
    g_ty t = G_TY_PTR;
    return one(b, G_SYMADDR, 0, 0, nullptr, 0, &t, 1, s.i, out);
}

g_err g_b_trapif(g_b *b, g_val cond, g_trap t, g_val st, g_val *st_out) {
    if (b == nullptr || t.i >= b->m->traps.len) return G_ERR_INVALID_ARG;
    g_val a[2] = {cond, st};
    g_ty r = G_TY_ST;
    return one(b, G_TRAPIF, 0, 0, a, 2, &r, 1, t.i, st_out);
}

g_err g_b_newctx(g_b *b, g_val place, g_val stack, g_val size, g_val fn, g_val arg, g_val st, g_val *st_out) {
    const g_val a[6] = {place, stack, size, fn, arg, st};
    const g_ty r = G_TY_ST;
    return one(b, G_NEWCTX, 0, 0, a, 6, &r, 1, 0, st_out);
}

g_err g_b_swapctx(g_b *b, g_val from, g_val to, g_val st, g_val *st_out) {
    const g_val a[3] = {from, to, st};
    const g_ty r = G_TY_ST;
    return one(b, G_SWAPCTX, 0, 0, a, 3, &r, 1, 0, st_out);
}

g_err g_b_readable(g_b *b, g_val p, g_val n) {
    if (b == nullptr || !region_open(b->m, b->at)) return G_ERR_INVALID_ARG;
    const g_val a[2] = {p, n};
    g_node at;
    return g_b_op(b, G_READABLE, 0, 0, a, 2, nullptr, 0, 0, &at);
}

g_err g_b_fact(g_b *b, g_val v, uint64_t lo, uint64_t hi, uint32_t cert) {
    if (b == nullptr || !region_open(b->m, b->at)) return G_ERR_INVALID_ARG;
    g_factinfo f = {lo, hi, cert};
    uint32_t at;
    g_err e = g_vec_push(&b->m->facts, &b->m->arena, &f, &at);
    g_node n;
    return e != G_OK ? e : g_b_op(b, G_FACT, 0, 0, &v, 1, nullptr, 0, at, &n);
}

/* Result types of a function type, for a call node. */
static g_err call_node(g_b *b, g_op op, unsigned nflags, uint32_t ft, uint32_t aux, const g_val *args,
                       uint32_t nargs, g_node *out) {
    g_mod *m = b->m;
    const g_ftypeinfo f = *g_mod_ftypeinfo(m, (g_ftype){ft});
    if (f.nres == 0 || g_mod_ftype_result(m, &f, f.nres - 1) != G_TY_ST) return G_ERR_INVALID_ARG;
    void *p;
    g_err e = g_arena_alloc(&m->arena, (size_t)f.nres * sizeof(g_ty), alignof(g_ty), &p);
    if (e != G_OK) return e;
    g_ty *rtys = p;
    for (uint32_t k = 0; k < f.nres; k++) rtys[k] = g_mod_ftype_result(m, &f, k);
    return g_b_op(b, op, 0, nflags, args, nargs, rtys, f.nres, aux, out);
}

g_err g_b_call(g_b *b, g_sym callee, const g_val *args, uint32_t nargs, g_node *out) {
    if (b == nullptr || callee.i >= b->m->syms.len) return G_ERR_INVALID_ARG;
    const g_syminfo *s = g_mod_sym(b->m, callee);
    if (s->kind == G_SK_DATA) return G_ERR_INVALID_ARG;
    return call_node(b, G_CALL, 0, s->ftype, callee.i, args, nargs, out);
}

static g_err calli_node(g_b *b, unsigned nflags, g_ftype ft, g_val fn, const g_val *args, uint32_t nargs, g_node *out) {
    if (b == nullptr || ft.i >= b->m->ftypes.len || nargs > G_INDEX_MAX - 1) return G_ERR_INVALID_ARG;
    if (nargs > 0 && args == nullptr) return G_ERR_INVALID_ARG;
    void *p;
    g_err e = g_arena_alloc(&b->m->arena, ((size_t)nargs + 1) * sizeof(g_val), alignof(g_val), &p);
    if (e != G_OK) return e;
    g_val *all = p;
    all[0] = fn;
    for (uint32_t k = 0; k < nargs; k++) all[k + 1] = args[k];
    return call_node(b, G_CALLI, nflags, ft.i, ft.i, all, nargs + 1, out);
}

g_err g_b_calli(g_b *b, g_ftype ft, g_val fn, const g_val *args, uint32_t nargs, g_node *out) {
    return calli_node(b, 0, ft, fn, args, nargs, out);
}

g_err g_b_calli_c(g_b *b, g_ftype ft, g_val fn, const g_val *args, uint32_t nargs, g_node *out) {
    return calli_node(b, G_NF_CABI, ft, fn, args, nargs, out);
}

/* ---- regions ---------------------------------------------------------------------------- */

static g_err region_node(g_b *b, g_op op, const g_val *args, uint32_t nargs, const g_ty *rtys,
                         uint32_t nres, uint32_t aux, uint32_t nsub, g_rkind rk, g_rkind rk_last,
                         g_node *out) {
    if (b == nullptr || b->m == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    return append(b, op, 0, 0, args, nargs, rtys, nres, aux, nsub, rk, rk_last, out);
}

g_err g_b_if(g_b *b, g_val cond, const g_ty *rtys, uint32_t nres, g_node *out, g_region *then_r,
             g_region *else_r) {
    if (then_r == nullptr || else_r == nullptr) return G_ERR_INVALID_ARG;
    g_err e = region_node(b, G_IF, &cond, 1, rtys, nres, 0, 2, G_RK_THEN, G_RK_ELSE, out);
    if (e == G_OK) {
        *then_r = g_node_region(b->m, *out, 0);
        *else_r = g_node_region(b->m, *out, 1);
    }
    return e;
}

g_err g_b_switch(g_b *b, g_val sel, const uint64_t *cases, uint32_t ncases, const g_ty *rtys,
                 uint32_t nres, g_node *out, g_region *first) {
    if (b == nullptr || first == nullptr || ncases >= G_INDEX_MAX || (ncases > 0 && cases == nullptr))
        return G_ERR_INVALID_ARG;
    for (uint32_t i = 0; i < ncases; i++)
        for (uint32_t j = i + 1; j < ncases; j++)
            if (cases[i] == cases[j]) return G_ERR_INVALID_ARG;
    if (!region_open(b->m, b->at)) return G_ERR_INVALID_ARG;
    g_mod *m = b->m;
    uint32_t c0 = m->consts.len;
    g_err e = g_vec_reserve(&m->consts, &m->arena, (uint64_t)c0 + ncases);
    if (e != G_OK) return e;
    for (uint32_t k = 0; k < ncases; k++) {
        if ((e = push_const(m, cases[k], 0, nullptr)) != G_OK) return e;
    }
    e = region_node(b, G_SWITCH, &sel, 1, rtys, nres, c0, ncases + 1, G_RK_CASE, G_RK_CASE, out);
    if (e == G_OK) *first = g_node_region(m, *out, 0);
    return e;
}

g_err g_b_loop(g_b *b, const g_val *init, uint32_t ninit, const g_ty *rtys, uint32_t nres,
               g_node *out, g_region *body) {
    if (body == nullptr) return G_ERR_INVALID_ARG;
    g_err e = region_node(b, G_LOOP, init, ninit, rtys, nres, 0, 1, G_RK_LOOP, G_RK_LOOP, out);
    if (e != G_OK) return e;
    g_mod *m = b->m;
    g_region r = g_node_region(m, *out, 0);
    if ((e = g_vec_reserve(&m->vals, &m->arena, (uint64_t)m->vals.len + ninit)) != G_OK) return e;
    g_mod_rgn(m, r)->params = m->vals.len;
    for (uint32_t k = 0; k < ninit; k++) {
        g_valinfo v = {.ty = (uint8_t)val_ty(m, init[k]), .def = G_VD_PARAM, .at = r.i, .idx = k};
        if ((e = g_vec_push(&m->vals, &m->arena, &v, nullptr)) != G_OK) return e;
    }
    g_mod_rgn(m, r)->nparams = ninit;
    *body = r;
    return G_OK;
}

g_err g_b_block(g_b *b, const g_ty *rtys, uint32_t nres, g_node *out, g_region *body) {
    if (body == nullptr) return G_ERR_INVALID_ARG;
    g_err e = region_node(b, G_BLOCK, nullptr, 0, rtys, nres, 0, 1, G_RK_BLOCK, G_RK_BLOCK, out);
    if (e == G_OK) *body = g_node_region(b->m, *out, 0);
    return e;
}

/* ---- terminators ------------------------------------------------------------------------ */

g_err g_b_exit(g_b *b, uint32_t depth, const g_val *vals, uint32_t n) {
    return g_b_op(b, G_EXIT, 0, 0, vals, n, nullptr, 0, depth, nullptr);
}

g_err g_b_next(g_b *b, const g_val *vals, uint32_t n) {
    return g_b_op(b, G_NEXT, 0, 0, vals, n, nullptr, 0, 0, nullptr);
}

g_err g_b_return(g_b *b, const g_val *vals, uint32_t n) {
    return g_b_op(b, G_RETURN, 0, 0, vals, n, nullptr, 0, 0, nullptr);
}

g_err g_b_trap(g_b *b, g_trap t, g_val st) {
    if (b == nullptr || t.i >= b->m->traps.len) return G_ERR_INVALID_ARG;
    return g_b_op(b, G_TRAP, 0, 0, &st, 1, nullptr, 0, t.i, nullptr);
}

g_err g_b_tailcall(g_b *b, g_sym callee, const g_val *args, uint32_t nargs) {
    if (b == nullptr || callee.i >= b->m->syms.len) return G_ERR_INVALID_ARG;
    if (g_mod_sym(b->m, callee)->kind == G_SK_DATA) return G_ERR_INVALID_ARG;
    return g_b_op(b, G_TAILCALL, 0, 0, args, nargs, nullptr, 0, callee.i, nullptr);
}
