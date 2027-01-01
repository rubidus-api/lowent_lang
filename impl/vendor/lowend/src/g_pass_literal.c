/* g_pass_literal.c - bytes that nobody writes are read when compiling, and a short loop over them is unrolled.
 *
 *     data @get x"474554"                      block {
 *     loop (%i = 0) {                            if (load %p) != 'G' { exit 2, ... }
 *       if %i == 3 { exit 1, ... }       ->      if (load (ptradd %p, 1)) != 'E' { exit 2, ... }
 *       ... load (ptradd @get, %i) ...           if (load (ptradd %p, 2)) != 'T' { exit 2, ... }
 *       next (add %i, 1)                         exit 1, ...
 *     }                                        }
 *
 * Data may be written: only that of which no address goes anywhere but to a load is taken for what it began with. An
 * address is followed through sums, regions, loops and calls of the module's own functions.
 * A loop is unrolled where constants alone say in which round it ends, at most ROUNDS go round, each of them reads
 * such bytes, and the copies hold no more than NODES nodes. Loops that read none stay: unrolled, those got no faster.
 */
#include "g_pass.h"

#include <string.h>

enum { ROUNDS = 16, NODES = 256, DEPTH = 8, CARRIED = 16 };

static const g_nodeinfo *node(const g_mod *m, uint32_t n) { return g_mod_node(m, (g_node){n}); }

/* ---- data nobody writes ------------------------------------------------------------------ */

/* Whether operand k of node n, an address, is only read through there, if the values in ro are. */
static bool reads(const g_mod *m, const bool *ro, uint32_t n, uint32_t k) {
    const g_nodeinfo *ni = node(m, n);
    const uint32_t to = g_pass_given_to(m, n);
    if (to != G_NONE) return ro[to + k];
    switch ((g_op)ni->op) {
    case G_READABLE: return true;
    case G_LOAD: return !(ni->flags & G_NF_VOLATILE);
    case G_MEMCPY: return k == 1 && !(ni->flags & G_NF_VOLATILE);
    case G_ICMP: return true;
    case G_PTRADD: return k == 0 && ro[ni->res];
    case G_CALL: {
        const g_syminfo *s = g_mod_sym(m, (g_sym){ni->aux});
        return s->kind == G_SK_FUNC && !s->pabi && ro[g_mod_rgn(m, (g_region){s->body})->params + k];
    }
    default: return false;
    }
}

/* kept[s]: symbol s is data that holds what it began with. */
static g_err kept_data(const g_mod *m, g_arena *a, bool **kept, bool *any) {
    void *p, *q;
    g_err e = g_arena_alloc(a, m->syms.len + 1, 1, &p);
    if (e != G_OK) return e;
    *kept = p;
    *any = false;
    for (uint32_t s = 0; s < m->syms.len; s++) *any |= (*kept)[s] = g_mod_sym(m, (g_sym){s})->kind == G_SK_DATA;
    if (!*any || (e = g_arena_alloc(a, m->vals.len + 1, 1, &q)) != G_OK) return e;
    bool *ro = q;
    memset(ro, 1, m->vals.len);
    for (bool more = true; more;) {
        more = false;
        for (uint32_t n = m->nodes.len; n-- > 0;)
            for (uint32_t k = 0; k < node(m, n)->nargs; k++) {
                const uint32_t v = g_mod_arg(m, node(m, n), k);
                if (ro[v] && !reads(m, ro, n, k)) more = true, ro[v] = false;
            }
    }
    *any = false;
    for (uint32_t n = 0; n < m->nodes.len; n++)
        if (node(m, n)->op == G_SYMADDR && !ro[node(m, n)->res]) (*kept)[node(m, n)->aux] = false;
    for (uint32_t s = 0; s < m->syms.len; s++) *any |= (*kept)[s];
    return G_OK;
}

/* ---- what is known when compiling -------------------------------------------------------- */

typedef struct { bool is; uint32_t sym; uint64_t at; } known; /* sym: G_NONE for a number, or an address in that symbol */

typedef struct {
    uint32_t params, n; /* the parameters of the loop being looked at */
    known v[CARRIED];
} round_of;

static uint64_t cut(uint64_t x, unsigned w) { return w < 64 ? x & ((1ull << w) - 1) : x; }

static bool holds(g_icmp p, uint64_t a, uint64_t b, unsigned w) {
    const uint64_t top = 1ull << (w - 1), sa = a ^ top, sb = b ^ top;
    switch (p) {
    case G_ICMP_EQ: return a == b;
    case G_ICMP_NE: return a != b;
    case G_ICMP_ULT: return a < b;
    case G_ICMP_ULE: return a <= b;
    case G_ICMP_UGT: return a > b;
    case G_ICMP_UGE: return a >= b;
    case G_ICMP_SLT: return sa < sb;
    case G_ICMP_SLE: return sa <= sb;
    case G_ICMP_SGT: return sa > sb;
    case G_ICMP_SGE: return sa >= sb;
    case G_ICMP_COUNT: break;
    }
    return false;
}

static known of(const g_mod *m, const round_of *r, uint32_t v, unsigned depth) {
    const known no = {false, G_NONE, 0};
    const g_valinfo *vi = g_mod_val(m, (g_val){v});
    if (r && v >= r->params && v - r->params < r->n) return r->v[v - r->params];
    if (vi->def != G_VD_RESULT || depth == DEPTH) return no;
    const g_nodeinfo *ni = node(m, vi->at);
    const g_ty ty = (g_ty)vi->ty;
    if (ni->op == G_SYMADDR) return (known){true, ni->aux, 0};
    if (!g_ty_is_int(ty) && ty != G_TY_PTR) return no;
    const unsigned w = g_ty_bits(ty, m->ptr_bits);
    if (w > 64) return no;
    if (ni->op == G_CONST) return (known){true, G_NONE, cut(g_mod_const(m, ni->aux)->lo, w)};
    if (ni->flags || ni->nres != 1 || ni->nargs == 0 || ni->nargs > 2) return no;
    known x[2] = {no, no};
    switch ((g_op)ni->op) {
    case G_ADD: case G_SUB: case G_MUL: case G_SHL: case G_PTRADD: case G_ICMP: case G_ZEXT: case G_TRUNC: break;
    default: return no;
    }
    for (uint32_t k = 0; k < ni->nargs; k++)
        if (!(x[k] = of(m, r, g_mod_arg(m, ni, k), depth + 1)).is || (x[k].sym != G_NONE && (ni->op != G_PTRADD || k))) return no;
    const g_ty from = (g_ty)g_mod_val(m, (g_val){g_mod_arg(m, ni, 0)})->ty;
    if (g_ty_bits(from, m->ptr_bits) > 64) return no;
    uint64_t z = x[0].at;
    switch ((g_op)ni->op) {
    case G_ADD: case G_PTRADD: z += x[1].at; break;
    case G_SUB: z -= x[1].at; break;
    case G_MUL: z *= x[1].at; break;
    case G_SHL:
        if (x[1].at >= w) return no;
        z <<= x[1].at;
        break;
    case G_ICMP: z = holds((g_icmp)ni->sub, x[0].at, x[1].at, g_ty_bits(from, m->ptr_bits)); break;
    default: break;
    }
    return (known){true, x[0].sym, cut(z, w)};
}

/* Whether n loads a number from a known place in kept data, which no volatile load asks for; the number it gives. */
static bool literal(const g_mod *m, const bool *kept, const g_nodeinfo *ni, known p, g_ty ty, uint64_t *out) {
    if (ni->op != G_LOAD || !p.is || p.sym == G_NONE || !kept[p.sym] || !g_ty_is_int(ty)) return false;
    const g_syminfo *s = g_mod_sym(m, (g_sym){p.sym});
    const unsigned w = g_ty_bits(ty, m->ptr_bits);
    if (w < 8 || w > 64 || p.at > s->nbytes || s->nbytes - p.at < w / 8) return false;
    *out = 0;
    for (unsigned k = 0; k < w / 8; k++) *out |= (uint64_t)s->bytes[p.at + k] << (8 * k);
    return true;
}

/* ---- loops ------------------------------------------------------------------------------- */

typedef struct {
    const g_mod *m;
    const bool *kept;
    uint8_t *rounds;  /* by node: how often a loop goes round, NONE when it stays */
    uint32_t body;    /* of the loop being copied, G_NONE outside */
    g_val *carried;   /* what the round being copied gives the next one, or null: it does not come to that */
    uint32_t reads;   /* bytes of kept data the round looked at reads */
    bool change;
} lit;

enum : uint8_t { NONE = 0 };
static constexpr uint64_t AGAIN = 1ull << 63;

/* How region r is left in the round r0: bit d for d regions further out than its own node, AGAIN for another round. */
static uint64_t ways(lit *x, const round_of *r0, uint32_t r) {
    const g_mod *m = x->m;
    uint64_t out = 0, v;
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (ni->op == G_LOAD && literal(m, x->kept, ni, of(m, r0, g_mod_arg(m, ni, 0), 0), (g_ty)g_mod_val(m, (g_val){ni->res})->ty, &v)) x->reads++;
        if (ni->op == G_NEXT) return out | AGAIN;
        if (ni->op == G_EXIT) return out | 1ull << (ni->aux < 62 ? ni->aux : 62);
        if (g_op_kind((g_op)ni->op) == G_OPK_TERM) return out;
        if (ni->nsub == 0) continue;
        uint64_t in = 0;
        const known c = ni->op == G_IF ? of(m, r0, g_mod_arg(m, ni, 0), 0) : (known){false, G_NONE, 0};
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (!c.is || k == (c.at ? 0 : 1)) in |= ways(x, r0, ni->sub_rgn + k);
        out |= in >> 1;
        if (!(in & 1)) return out;
    }
    return out;
}

/* The nodes of region r that become code; more than NODES when it holds a loop. */
static uint32_t size_of(const g_mod *m, uint32_t r) {
    uint32_t c = 0;
    for (uint32_t n = g_mod_rgn(m, (g_region){r})->first; n != G_NONE; n = node(m, n)->next) {
        const g_nodeinfo *ni = node(m, n);
        if (ni->op == G_LOOP) return NODES + 1;
        c += ni->op != G_CONST && !g_op_is_said((g_op)ni->op);
        for (uint32_t k = 0; k < ni->nsub; k++) c += size_of(m, ni->sub_rgn + k);
    }
    return c;
}

/* How often loop n goes round before the round in which it ends, NONE when it is to stay. */
static uint8_t goes_round(lit *x, uint32_t n) {
    const g_mod *m = x->m;
    const g_nodeinfo *ni = node(m, n);
    const g_regioninfo *body = g_mod_rgn(m, (g_region){ni->sub_rgn});
    if (body->nparams > CARRIED || body->last == G_NONE || node(m, body->last)->op != G_NEXT) return NONE;
    const g_nodeinfo *next = node(m, body->last);
    bool st = false;
    for (uint32_t k = 0; k < next->nargs; k++) st |= g_mod_val(m, (g_val){g_mod_arg(m, next, k)})->ty == G_TY_ST;
    for (uint32_t k = 0; k < ni->nres; k++) {
        const g_ty ty = (g_ty)g_mod_val(m, (g_val){ni->res + k})->ty;
        if (ty == G_TY_ST ? !st : !g_ty_is_int(ty)) return NONE;
    }
    const uint32_t size = size_of(m, ni->sub_rgn);
    round_of r = {.params = body->params, .n = body->nparams};
    for (uint32_t k = 0; k < r.n; k++) r.v[k] = of(m, nullptr, g_mod_arg(m, ni, k), 0);
    for (uint32_t k = 0; k <= ROUNDS && (k + 1) * size <= NODES; k++) {
        x->reads = 0;
        if (!(ways(x, &r, ni->sub_rgn) & AGAIN)) return (uint8_t)k;
        if (x->reads == 0) return NONE;
        round_of s = r;
        for (uint32_t j = 0; j < r.n; j++) s.v[j] = of(m, &r, g_mod_arg(m, next, j), 0);
        r = s;
    }
    return NONE;
}

static g_err lit_cb(void *vctx, const g_mod *src, g_mod *dst, g_b *b, uint32_t n, g_val *vmap, bool *handled) {
    lit *x = vctx;
    const g_nodeinfo *ni = node(src, n);
    g_err e;
    if (ni->op == G_LOAD) {
        uint64_t v;
        const g_ty ty = (g_ty)g_mod_val(src, (g_val){ni->res})->ty;
        if (!literal(src, x->kept, ni, of(dst, nullptr, vmap[g_mod_arg(src, ni, 0)].i, 0), ty, &v)) return G_OK;
        if ((e = g_b_iconst(b, ty, v, 0, &vmap[ni->res])) != G_OK) return e;
        vmap[ni->res + 1] = vmap[g_mod_arg(src, ni, 1)];
        *handled = x->change = true;
        return G_OK;
    }
    if (ni->op == G_NEXT && ni->rgn == x->body) {
        for (uint32_t k = 0; k < ni->nargs; k++) x->carried[k] = vmap[g_mod_arg(src, ni, k)];
        *handled = true;
        return G_OK;
    }
    if (ni->op != G_LOOP || x->rounds[n] == NONE) return G_OK;
    g_ty ty[CARRIED];
    g_val vals[CARRIED], out[CARRIED];
    if (ni->nres > CARRIED) return G_OK;
    for (uint32_t k = 0; k < ni->nres; k++) ty[k] = (g_ty)g_mod_val(src, (g_val){ni->res + k})->ty;
    g_node block;
    g_region in;
    if ((e = g_b_block(b, ty, ni->nres, &block, &in)) != G_OK) return e;
    const uint32_t params = g_mod_rgn(src, (g_region){ni->sub_rgn})->params;
    for (uint32_t k = 0; k < ni->nargs; k++) vals[k] = vmap[g_mod_arg(src, ni, k)];
    x->body = ni->sub_rgn;
    x->carried = vals;
    for (uint32_t k = 0; k <= x->rounds[n]; k++) {
        for (uint32_t j = 0; j < ni->nargs; j++) vmap[params + j] = vals[j];
        if ((e = g_pass_copy_rgn(src, dst, ni->sub_rgn, in, vmap, lit_cb, x)) != G_OK) return e;
    }
    x->body = G_NONE;
    /* the last round never comes to its end: anything may stand there */
    g_b end;
    g_b_init(&end, dst, in);
    g_val st = {G_NONE};
    for (uint32_t j = 0; j < ni->nargs; j++)
        if (g_mod_val(src, (g_val){params + j})->ty == G_TY_ST) st = vals[j];
    for (uint32_t k = 0; k < ni->nres; k++) {
        out[k] = st;
        if (ty[k] != G_TY_ST && (e = g_b_iconst(&end, ty[k], 0, 0, &out[k])) != G_OK) return e;
    }
    if ((e = g_b_exit(&end, 0, out, ni->nres)) != G_OK) return e;
    for (uint32_t k = 0; k < ni->nres; k++) vmap[ni->res + k] = g_node_result(dst, block, k);
    *handled = x->change = true;
    return G_OK;
}

g_err g_pass_literal(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    *changed = false;
    g_arena a;
    g_arena_init(&a, 0);
    bool *kept, any;
    void *rounds;
    lit x = {.m = m, .body = G_NONE};
    g_err e = kept_data(m, &a, &kept, &any);
    if (e != G_OK || !any) goto out;
    if ((e = g_arena_alloc(&a, (size_t)m->nodes.len + 1, 1, &rounds)) != G_OK) goto out;
    x.kept = kept;
    x.rounds = rounds;
    any = false;
    for (uint32_t n = 0; n < m->nodes.len; n++) {
        const g_nodeinfo *ni = node(m, n);
        uint64_t v;
        if (ni->op == G_LOOP) any |= (x.rounds[n] = goes_round(&x, n)) != NONE;
        else if (ni->op == G_LOAD) any |= literal(m, kept, ni, of(m, nullptr, g_mod_arg(m, ni, 0), 0), (g_ty)g_mod_val(m, (g_val){ni->res})->ty, &v);
    }
    if (!any) goto out;
    g_mod dst;
    if ((e = g_pass_clone_decls(m, &dst)) != G_OK) goto out;
    for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
        if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = g_pass_rewrite_func(m, &dst, s, lit_cb, &x);
    if (e != G_OK || !x.change) {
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
