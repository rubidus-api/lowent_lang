/* l_a64.c - lowering G-IR to aarch64 M-IR (see l_a64.h). */
#include "l_a64.h"

#include "l_ctx.h"
#include "t_a64.h"

#include <string.h>

typedef l_ctx L;

enum { NARG = 8, MAX_PLACES = 64 }; /* registers of each kind for arguments and results, places past them */

#define E(x, op, w, cc, ...)                                                                \
    emit(x, T_A64_##op, w, cc, (const m_opnd[]){__VA_ARGS__}, sizeof((const m_opnd[]){__VA_ARGS__}) / sizeof(m_opnd))
#define U(r) m_use(r, M_C_REG)
#define D(r) m_def(r, M_C_REG)

/* ---- small helpers ----------------------------------------------------------------------- */

/* A w-byte register (4 or 8) holding v. */
static uint32_t kreg(L *x, unsigned w, uint64_t v) {
    uint32_t r = newreg(x, w, M_RC_INT);
    E(x, MOVI, w, 0, D(r), m_imm(w == 4 ? (int64_t)(uint32_t)v : (int64_t)v));
    return r;
}

/* r = op a, r = a op b and r = a op k at width w, into a fresh register of rw bytes. An
 * immediate must be one the instruction holds. */
static uint32_t one(L *x, unsigned op, unsigned w, uint32_t a, unsigned rw) {
    uint32_t r = newreg(x, rw, M_RC_INT);
    emit(x, op, w, 0, (const m_opnd[]){D(r), U(a)}, 2);
    return r;
}
static uint32_t two(L *x, unsigned op, unsigned w, uint32_t a, uint32_t b, unsigned rw) {
    uint32_t r = newreg(x, rw, M_RC_INT);
    emit(x, op, w, 0, (const m_opnd[]){D(r), U(a), U(b)}, 3);
    return r;
}
static uint32_t two_k(L *x, unsigned op, unsigned w, uint32_t a, uint64_t k, unsigned rw) {
    uint32_t r = newreg(x, rw, M_RC_INT);
    emit(x, op, w, 0, (const m_opnd[]){D(r), U(a), m_imm((int64_t)k)}, 3);
    return r;
}

/* a compared with b, or with k: the flags. */
static uint32_t cmp(L *x, unsigned w, uint32_t a, uint32_t b) {
    uint32_t fl = newreg(x, 0, M_RC_FLAGS);
    E(x, CMP, w, 0, U(a), U(b), m_flags_def(fl));
    return fl;
}
static uint32_t cmp_k(L *x, unsigned w, uint32_t a, uint64_t k) {
    uint32_t fl = newreg(x, 0, M_RC_FLAGS);
    E(x, CMP, w, 0, U(a), m_imm((int64_t)k), m_flags_def(fl));
    return fl;
}

/* 0 or 1 from condition cc of flags value fl. */
static uint32_t flag_bit(L *x, unsigned cc, uint32_t fl) {
    uint32_t r = newreg(x, 1, M_RC_INT);
    E(x, CSET, 4, cc, D(r), m_flags_use(fl));
    return r;
}

/* Clears the bits above type t of r, which an operation at 32 bits may have set. */
static uint32_t narrow(L *x, uint32_t r, g_ty t) {
    switch (t) {
    case G_TY_I1: return two_k(x, T_A64_AND, 4, r, 1, 1);
    case G_TY_I8: return one(x, T_A64_UXTB, 4, r, 1);
    case G_TY_I16: return one(x, T_A64_UXTH, 4, r, 2);
    default: return r;
    }
}

/* r, a value of type t, sign-extended to w bytes (4 or 8). */
static uint32_t sx(L *x, uint32_t r, g_ty t, unsigned w) {
    switch (t) {
    case G_TY_I1: return one(x, T_A64_NEG, w, r, w); /* 0 or 1 -> 0 or -1 */
    case G_TY_I8: return one(x, T_A64_SXTB, w, r, w);
    case G_TY_I16: return one(x, T_A64_SXTH, w, r, w);
    case G_TY_I32: return w == 8 ? one(x, T_A64_SXTW, 8, r, 8) : r;
    default: return r;
    }
}

/* A copy of r in a register as wide as type t (r holds a value of t, zero-extended). */
static uint32_t as_type(L *x, uint32_t r, g_ty t) { return one(x, T_A64_MOV, opw(t), r, (unsigned)bytes_of(t)); }

/* The address of slot k. */
static uint32_t slot_at(L *x, uint32_t k) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, M_NONE, k, 0));
    return r;
}

/* The address of a symbol. */
static uint32_t sym_at(L *x, uint32_t s) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, s, M_NONE, 0));
    return r;
}

static bool lower_plain(L *x, uint32_t n, const g_nodeinfo *ni);

/* ---- instruction selection ------------------------------------------------------------------- */
/* With L_F_ISEL a value may be left out at its definition and made part of the instructions that
 * use it (lazy_kind). Which ones is only a matter of speed: l_reg makes any of them in a register
 * when asked (force), and G-IR being SSA, what they are made of is still there. */

/* The value of v, an integer constant of up to 64 bits, zero-extended from its type. */
static bool known(const L *x, uint32_t v, uint64_t *k) {
    const g_nodeinfo *d = def_of(x, v);
    g_ty t = ty_of(x, v);
    if (!d || d->op != G_CONST || in_xmm(t) || is_wide(t) || bytes_of(t) <= 0) return false;
    unsigned bits = bits_of(t);
    *k = g_mod_const(x->g, d->aux)->lo & (bits == 64 ? ~0ull : (1ull << bits) - 1);
    return true;
}

/* The other argument and the constant of a node with one: the second, or the first of one that
 * commutes. */
static bool with_k(const L *x, const g_nodeinfo *d, bool commutes, uint32_t *v, uint64_t *k) {
    uint32_t a = g_mod_arg(x->g, d, 0), b = g_mod_arg(x->g, d, 1);
    if (known(x, b, k)) return *v = a, true;
    if (commutes && known(x, a, k)) return *v = b, true;
    return false;
}

/* 0 - k in type t. */
static uint64_t minus(uint64_t k, g_ty t) { return (0 - k) & (bits_of(t) == 64 ? ~0ull : (1ull << bits_of(t)) - 1); }

/* k, of type t, as the operand of a comparison at the width that does it: sign-extended for a signed one. */
static uint64_t cmp_const(uint64_t k, g_ty t, bool sg) {
    unsigned bits = bits_of(t);
    if (sg && bits < 32 && k >> (bits - 1) & 1) k = (uint32_t)(k | ~0ull << bits);
    return k;
}

/* Whether cmp holds k at w bytes, or cmn its negation: the flags are the same, but for k = 0. */
static bool cmp_holds(uint64_t k, unsigned w) { return t_a64_arith_imm(k) || t_a64_arith_imm(minus(k, w == 8 ? G_TY_I64 : G_TY_I32)); }

static uint32_t cmp_with(L *x, unsigned w, uint32_t a, uint64_t k) {
    uint64_t m = minus(k, w == 8 ? G_TY_I64 : G_TY_I32);
    if (t_a64_arith_imm(k)) return cmp_k(x, w, a, k);
    if (!t_a64_arith_imm(m)) return cmp(x, w, a, kreg(x, w, k));
    uint32_t fl = newreg(x, 0, M_RC_FLAGS);
    E(x, CMN, w, 0, U(a), m_imm((int64_t)m), m_flags_def(fl));
    return fl;
}

/* r + d, of 8 bytes. */
static uint32_t add_k(L *x, uint32_t r, int64_t d) {
    if (d == 0) return r;
    if (t_a64_arith_imm((uint64_t)d)) return two_k(x, T_A64_ADD, 8, r, (uint64_t)d, 8);
    if (t_a64_arith_imm(0 - (uint64_t)d)) return two_k(x, T_A64_SUB, 8, r, 0 - (uint64_t)d, 8);
    return two(x, T_A64_ADD, 8, r, kreg(x, 8, (uint64_t)d), 8);
}

#define MAX_DISP (1 << 30) /* a folded displacement stays below this, so slot places fit too */

static bool small(uint64_t k) { return (int64_t)k <= (MAX_DISP >> 3) && (int64_t)k >= -(MAX_DISP >> 3); }

/* Whether d can stand inside an address's offset: *v shifted by *sh, plus *disp. */
static bool offset_part(const L *x, const g_nodeinfo *d, uint32_t *v, unsigned *sh, int64_t *disp) {
    uint64_t k;
    *sh = 0;
    *disp = 0;
    if (d->ty != G_TY_I64) return false;
    switch ((g_op)d->op) {
    case G_ADD:
        if (!with_k(x, d, true, v, &k) || !small(k)) return false;
        *disp = (int64_t)k;
        return true;
    case G_SHL:
        if (!with_k(x, d, false, v, &k) || k < 1 || k > 3) return false;
        *sh = (unsigned)k;
        return true;
    case G_MUL:
        if (!with_k(x, d, true, v, &k) || (k != 2 && k != 4 && k != 8)) return false;
        *sh = k == 2 ? 1 : k == 4 ? 2 : 3;
        return true;
    default: return false;
    }
}

/* What a ptradd computes, as far as its parts are lazy: base + (index << sh) + disp. */
typedef struct {
    uint32_t base, index; /* G-IR values; index G_NONE for none */
    unsigned sh;
    int64_t disp;
} addr_parts;

static addr_parts parts_of_addr(const L *x, const g_nodeinfo *d) {
    addr_parts r = {g_mod_arg(x->g, d, 0), G_NONE, 0, 0};
    uint64_t k;
    for (uint32_t e = g_mod_arg(x->g, d, 1), in;; e = in) { /* the offset, outside in */
        unsigned s;
        int64_t c;
        if (known(x, e, &k) && small(k)) {
            r.disp += (int64_t)k * (1 << r.sh);
            break;
        }
        if (x->lazy[e] != LZ_ADDR || !offset_part(x, def_of(x, e), &in, &s, &c) || (s && r.sh) || r.disp > MAX_DISP / 2 || r.disp < -(MAX_DISP / 2)) {
            r.index = e;
            break;
        }
        r.disp += c * (1 << r.sh);
        r.sh += s;
    }
    while (x->lazy[r.base] == LZ_ADDR) { /* ptradds of constants under it */
        const g_nodeinfo *q = def_of(x, r.base);
        if (!known(x, g_mod_arg(x->g, q, 1), &k) || !small(k) || r.disp + (int64_t)k > MAX_DISP || r.disp + (int64_t)k < -MAX_DISP) break;
        r.disp += (int64_t)k;
        r.base = g_mod_arg(x->g, q, 0);
    }
    return r;
}

static m_opnd mem_index(L *x, uint32_t base, uint32_t index, unsigned sh) {
    m_mem mm = {.base = base, .index = index, .scale = (uint8_t)(1u << sh), .sym = M_NONE, .slot = M_NONE};
    uint32_t k = M_NONE;
    if (!failed(x)) ok(x, m_mem_new(x->m, x->f, &mm, &k));
    return m_memop(k);
}

/* base + (index << sh) in a register; a lazy product as the index in one instruction with it. */
static uint32_t base_index(L *x, const addr_parts *p, uint32_t node) {
    uint32_t b = l_reg(x, p->base, node), r;
    if (p->sh == 0 && x->lazy[p->index] == LZ_MUL) {
        const g_nodeinfo *q = def_of(x, p->index);
        uint32_t m = arg(x, q, 0, node), n = arg(x, q, 1, node);
        r = newreg(x, 8, M_RC_INT);
        E(x, MADD, 8, 0, D(r), U(m), U(n), U(b));
        return r;
    }
    uint32_t i = l_reg(x, p->index, node);
    r = newreg(x, 8, M_RC_INT);
    E(x, LEA, 8, 0, D(r), mem_index(x, b, i, p->sh));
    return r;
}

static uint32_t ptradd_reg(L *x, const g_nodeinfo *d, uint32_t node) {
    addr_parts p = parts_of_addr(x, d);
    if (p.index != G_NONE) return add_k(x, base_index(x, &p, node), p.disp);
    uint32_t r;
    if (x->slotk[p.base] == M_NONE) {
        uint32_t b = l_reg(x, p.base, node);
        r = add_k(x, b, p.disp);
        return r == b ? one(x, T_A64_MOV, 8, b, 8) : r;
    }
    r = newreg(x, 8, M_RC_INT);
    E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, M_NONE, x->slotk[p.base], (int32_t)p.disp));
    return r;
}

/* The memory operand of an access of size bytes through pointer v: a base with a displacement, or
 * with an index as it is or times size; the machine has no form with both. */
static m_opnd addr(L *x, uint32_t v, unsigned size, uint32_t node) {
    addr_parts p = {v, G_NONE, 0, 0};
    if (x->isel && x->lazy[v] == LZ_ADDR) p = parts_of_addr(x, def_of(x, v));
    if (p.index == G_NONE && x->isel && x->slotk[p.base] != M_NONE) return mem_at(x, M_NONE, M_NONE, x->slotk[p.base], (int32_t)p.disp);
    uint32_t b;
    if (p.index == G_NONE) b = l_reg(x, p.base, node);
    else if (p.disp || (p.sh && 1u << p.sh != size) || x->lazy[p.index] == LZ_MUL) b = base_index(x, &p, node);
    else {
        b = l_reg(x, p.base, node);
        uint32_t i = l_reg(x, p.index, node);
        return mem_index(x, b, i, p.sh);
    }
    if (!t_a64_reach(p.disp, size)) b = add_k(x, b, p.disp), p.disp = 0;
    return failed(x) ? m_memop(M_NONE) : mem_at(x, b, M_NONE, M_NONE, (int32_t)p.disp);
}

/* Whether an access of size bytes through ptradd d takes no instruction of its own for the address. */
static bool direct(const L *x, const g_nodeinfo *d, unsigned size) {
    uint32_t e = g_mod_arg(x->g, d, 1), v;
    uint64_t k;
    unsigned sh;
    int64_t disp;
    if (known(x, e, &k)) {
        const g_nodeinfo *b = def_of(x, g_mod_arg(x->g, d, 0));
        return t_a64_reach((int64_t)k, size) || (b && b->op == G_SLOT); /* the frame places those */
    }
    if (!offset_part(x, def_of(x, e) ? def_of(x, e) : d, &v, &sh, &disp)) return true;
    return sh && 1u << sh == size;
}

/* Whether argument k of u, the constant c, can be part of the instruction. */
static bool holds(const L *x, const g_nodeinfo *u, uint32_t k, uint64_t c) {
    g_ty t = ty_of(x, g_mod_arg(x->g, u, k));
    unsigned w = opw(t);
    uint64_t other;
    if (u->nargs > 1 && k < 2 && ty_of(x, g_mod_arg(x->g, u, 1 - k)) == t && known(x, g_mod_arg(x->g, u, 1 - k), &other)) return false;
    switch ((g_op)u->op) {
    case G_ADD: return (g_ty)u->ty == t && (t_a64_arith_imm(c) || t_a64_arith_imm(minus(c, t)));
    case G_SUB: return k == 1 && (t_a64_arith_imm(c) || t_a64_arith_imm(minus(c, t)));
    case G_AND:
    case G_OR:
    case G_XOR: return t_a64_logic_imm(c, w) || (u->op == G_XOR && c == (w == 8 ? ~0ull : 0xffffffffull));
    case G_SHL:
    case G_SHR_S:
    case G_SHR_U:
    case G_ROTL: return k == 1 && !is_wide((g_ty)u->ty);
    case G_ICMP: return cmp_holds(cmp_const(c, t, u->sub >= 2 && u->sub <= 5), w);
    case G_ADDO_S:
    case G_ADDO_U: return bytes_of(t) >= 4 && t_a64_arith_imm(c);
    case G_SUBO_S:
    case G_SUBO_U: return k == 1 && bytes_of(t) >= 4 && t_a64_arith_imm(c);
    case G_STORE: return k == 1 && c == 0;
    case G_PTRADD: return k == 1 && small(c) && (t_a64_arith_imm(c) || t_a64_arith_imm(0 - c) || x->lazy[u->res] == LZ_ADDR);
    default: return false;
    }
}

/* Whether a constant is made in one instruction: movz or movn. */
static bool one_mov(uint64_t c, unsigned w) {
    unsigned n = 0, ones = 0;
    for (unsigned k = 0; k < w / 2; k++) {
        unsigned p = c >> (16 * k) & 0xffff;
        n += p != 0;
        ones += p != 0xffff;
    }
    return n <= 1 || ones <= 1;
}

/* Whether u, an and, keeps the n bits from lo on of what a shift right (*v is its value) takes down. */
static bool field(const L *x, const g_nodeinfo *u, uint32_t *v, unsigned *lo, unsigned *n) {
    g_ty t = (g_ty)u->ty;
    uint64_t mask, by;
    if (is_wide(t) || g_ty_is_lane(t) || t == G_TY_I1 || !with_k(x, u, true, v, &mask) || (mask & (mask + 1)) != 0 || mask == 0) return false;
    const g_valinfo *vi = g_mod_val(x->g, (g_val){*v});
    if (vi->def != G_VD_RESULT) return false;
    const g_nodeinfo *d = g_mod_node(x->g, (g_node){vi->at});
    if (d->op != G_SHR_U || !known(x, g_mod_arg(x->g, d, 1), &by)) return false;
    *lo = (unsigned)(by & (bits_of(t) - 1));
    for (*n = 0; *n < 64 && (mask >> *n & 1);) ++*n;
    return *lo != 0;
}

/* How node u can take in argument k, whose definition is d (in the same region or not): the
 * lazy_kind, with ONE when it pays only if u is its one use; LZ_NO when it cannot. */
enum { ONE = 16 };
static unsigned can_fold(const L *x, const g_nodeinfo *u, uint32_t k, const g_nodeinfo *d, bool same) {
    uint32_t v;
    unsigned lo, n, sh, uk = u->nres ? x->lazy[u->res] : LZ_NO;
    int64_t disp;
    uint64_t c;
    g_op op = (g_op)u->op;
    if (d->op == G_CONST) {
        if (!known(x, d->res, &c)) return LZ_NO;
        if (holds(x, u, k, c)) return LZ_CONST;
        /* made again at each use, a move that would have been one; never where a loop repeats it */
        bool cheap = one_mov(c, opw((g_ty)d->ty));
        bool moves = g_op_kind(op) != G_OPK_PLAIN || op == G_CALL || op == G_CALLI;
        if (cheap && (same || moves)) return LZ_CONST;
        return same ? LZ_CONST | ONE : LZ_NO;
    }
    if (op == G_LOAD || op == G_STORE) {
        g_ty t = op == G_LOAD ? (g_ty)ty_of(x, u->res) : ty_of(x, g_mod_arg(x->g, u, 1));
        if (k != 0 || is_wide(t)) return LZ_NO;
        if (d->op == G_SLOT) return LZ_SLOT;
        if (d->op != G_PTRADD || !same) return LZ_NO;
        return direct(x, d, (unsigned)bytes_of(t)) ? LZ_ADDR : LZ_ADDR | ONE;
    }
    if (op == G_PTRADD && k == 0) {
        if (!known(x, g_mod_arg(x->g, u, 1), &c) || !small(c)) return LZ_NO;
        if (d->op == G_SLOT) return LZ_SLOT;
        return d->op == G_PTRADD && same && known(x, g_mod_arg(x->g, d, 1), &c) && small(c) ? LZ_ADDR : LZ_NO;
    }
    if (d->op == G_ICMP && (op == G_IF || op == G_TRAPIF || (op == G_SELECT && !is_wide((g_ty)u->ty) && !g_ty_is_lane((g_ty)u->ty))))
        return k == 0 && !is_wide(ty_of(x, g_mod_arg(x->g, d, 0))) ? LZ_CMP : LZ_NO; /* a cmp at each use costs what a tst of the bit does */
    if (!same) return LZ_NO;
    bool inside = op == G_PTRADD || uk == LZ_ADDR; /* of an address */
    if (inside && offset_part(x, d, &v, &sh, &disp)) {
        if (op == G_PTRADD || op == G_ADD) return sh ? LZ_ADDR : LZ_ADDR | ONE;
        return d->op == G_ADD ? LZ_ADDR | ONE : LZ_NO;
    }
    g_ty ut = (g_ty)u->ty;
    switch (op) {
    case G_PTRADD: return d->op == G_MUL && (uk == LZ_NO || x->uses[u->res] == 1) ? LZ_MUL | ONE : LZ_NO;
    case G_ADD:
    case G_SUB:
        if (uk == LZ_ADDR || (op == G_SUB && k == 0) || is_wide(ut) || g_ty_is_lane(ut) || known(x, g_mod_arg(x->g, u, 1 - k), &c)) return LZ_NO;
        if (d->op == G_MUL) return LZ_MUL | ONE;
        return d->op == G_SHL && ut != G_TY_I1 && known(x, g_mod_arg(x->g, d, 1), &c) ? LZ_SHL | ONE : LZ_NO;
    case G_AND: return field(x, u, &v, &lo, &n) && v == d->res ? LZ_FIELD | ONE : LZ_NO;
    case G_ICMP:
        return d->op == G_AND && !is_wide((g_ty)d->ty) && u->sub <= G_ICMP_NE && known(x, g_mod_arg(x->g, u, 1 - k), &c) && c == 0 ? LZ_TST | ONE : LZ_NO;
    case G_SELECT:
        if (is_wide(ut) || g_ty_is_lane(ut)) return LZ_NO;
        [[fallthrough]];
    case G_IF:
    case G_TRAPIF:
        if (k != 0) return LZ_NO;
        return d->op == G_FCMP && d->sub != G_FCMP_ONE && d->sub != G_FCMP_UEQ ? LZ_CMP | ONE : LZ_NO; /* these two need two codes */
    default: return LZ_NO;
    }
}

/* Marks the lazy values of a function, users before definitions: those that every use takes in,
 * all in the same way. */
static bool mark_lazy(L *x, uint32_t body) {
    enum { COUNT = 0x07ffffff, KIND_AT = 27 }; /* folds: how many uses, and their kind and ONE above */
    g_vec w;
    g_vec_init(&w, sizeof(uint32_t), alignof(uint32_t));
    if (!l_walk(x, body, &w)) return false;
    for (uint32_t i = w.len; i-- > 0;) {
        const g_nodeinfo *ni = g_mod_node(x->g, (g_node){*(const uint32_t *)g_vec_at(&w, i)});
        uint32_t r = ni->res;
        if (ni->nres > 0 && x->uses[r] == (x->folds[r] & COUNT)) {
            unsigned kind = x->folds[r] >> KIND_AT;
            uint64_t c;
            if (x->uses[r] == 0) x->lazy[r] = known(x, r, &c) ? LZ_CONST : LZ_NO; /* nothing wants it */
            else if (!(kind & ONE) || x->uses[r] == 1) x->lazy[r] = kind & (ONE - 1);
        }
        for (uint32_t k = 0; k < ni->nargs; k++) {
            uint32_t v = g_mod_arg(x->g, ni, k);
            const g_valinfo *vi = g_mod_val(x->g, (g_val){v});
            x->uses[v]++;
            if (vi->def != G_VD_RESULT) continue;
            const g_nodeinfo *d = g_mod_node(x->g, (g_node){vi->at});
            unsigned how = can_fold(x, ni, k, d, d->rgn == ni->rgn), had = x->folds[v] >> KIND_AT;
            if (how == LZ_NO || (had && (had & (ONE - 1)) != (how & (ONE - 1)))) continue;
            x->folds[v] = ((x->folds[v] & COUNT) + 1) | (had | how) << KIND_AT;
        }
    }
    return true;
}

/* A product or a shifted value taken into an addition or subtraction of a: a op (p * q), a op (p << k). */
static uint32_t add_folded(L *x, bool sub, g_ty t, uint32_t a, uint32_t v, uint32_t node) {
    const g_nodeinfo *d = def_of(x, v);
    unsigned w = opw(t), nb = (unsigned)bytes_of(t);
    uint32_t ra = l_reg(x, a, node), p = arg(x, d, 0, node), r;
    uint64_t c = 0;
    if (d->op == G_MUL) {
        uint32_t q = arg(x, d, 1, node);
        r = newreg(x, nb, M_RC_INT);
        emit(x, sub ? T_A64_MSUB : T_A64_MADD, w, 0, (const m_opnd[]){D(r), U(p), U(q), U(ra)}, 4);
    } else {
        (void)known(x, g_mod_arg(x->g, d, 1), &c);
        r = newreg(x, nb, M_RC_INT);
        emit(x, sub ? T_A64_SUBSL : T_A64_ADDSL, w, 0, (const m_opnd[]){D(r), U(ra), U(p), m_imm((int64_t)(c & (bits_of(t) - 1)))}, 4);
    }
    return narrow(x, r, t);
}

/* A node of integers up to 64 bits lowered with what it takes in; false when it takes in nothing. */
static bool lower_folded(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty;
    uint32_t v, a, res = ni->res;
    uint64_t k;
    if (op == G_PTRADD) {
        bind(x, res, ptradd_reg(x, ni, n));
        return true;
    }
    if (op == G_STORE) {
        uint32_t s = g_mod_arg(x->g, ni, 1);
        unsigned size = (unsigned)bytes_of(ty_of(x, s));
        if (!known(x, s, &k) || k != 0) return false;
        E(x, STZ, size, 0, addr(x, g_mod_arg(x->g, ni, 0), size, n));
        return true;
    }
    unsigned w = bytes_of(t) > 0 ? opw(t) : 0, nb = bytes_of(t) > 0 ? (unsigned)bytes_of(t) : 0, bits = nb ? bits_of(t) : 0;
    switch (op) {
    case G_ADD:
    case G_SUB: {
        bool sub = op == G_SUB;
        if (sub && known(x, g_mod_arg(x->g, ni, 0), &k) && k == 0) {
            a = arg(x, ni, 1, n);
            uint32_t r = newreg(x, nb, M_RC_INT);
            E(x, NEG, w, 0, D(r), U(a));
            bind(x, res, narrow(x, r, t));
            return true;
        }
        if (with_k(x, ni, !sub, &v, &k)) {
            bool same = t_a64_arith_imm(k);
            if (!same && !t_a64_arith_imm(minus(k, t))) return false;
            a = l_reg(x, v, n);
            bind(x, res, narrow(x, two_k(x, sub == same ? T_A64_SUB : T_A64_ADD, w, a, same ? k : minus(k, t), nb), t));
            return true;
        }
        for (uint32_t i = 2; i-- > sub;) {
            uint32_t o = g_mod_arg(x->g, ni, i);
            if (x->lazy[o] != LZ_MUL && x->lazy[o] != LZ_SHL) continue;
            bind(x, res, add_folded(x, sub, t, g_mod_arg(x->g, ni, 1 - i), o, n));
            return true;
        }
        return false;
    }
    case G_AND:
    case G_OR:
    case G_XOR: /* these stay zero-extended */
        if (!with_k(x, ni, true, &v, &k)) return false;
        if (op == G_XOR && k == (w == 8 ? ~0ull : 0xffffffffull)) {
            bind(x, res, one(x, T_A64_MVN, w, l_reg(x, v, n), nb));
            return true;
        }
        if (op == G_AND && x->lazy[v] == LZ_FIELD) {
            unsigned lo, many;
            if (!field(x, ni, &v, &lo, &many)) return false;
            a = arg(x, def_of(x, v), 0, n);
            uint32_t r;
            if (lo + many >= bits_of(t)) r = two_k(x, T_A64_LSR, w, a, lo, nb); /* all that the shift leaves */
            else {
                r = newreg(x, nb, M_RC_INT);
                emit(x, T_A64_UBFX, w, 0, (const m_opnd[]){D(r), U(a), m_imm(lo), m_imm(many)}, 4);
            }
            bind(x, res, r);
            return true;
        }
        if (!t_a64_logic_imm(k, w)) return false;
        a = l_reg(x, v, n);
        bind(x, res, two_k(x, op == G_AND ? T_A64_AND : op == G_OR ? T_A64_ORR : T_A64_EOR, w, a, k, nb));
        return true;
    case G_SHL:
    case G_SHR_S:
    case G_SHR_U:
    case G_ROTL: {
        if (t == G_TY_I1 || !with_k(x, ni, false, &v, &k)) return false;
        a = l_reg(x, v, n);
        k &= bits - 1; /* a power of two */
        uint32_t r;
        if (k == 0) r = as_type(x, a, t);
        else if (op == G_SHL) r = narrow(x, two_k(x, T_A64_LSL, w, a, k, nb), t);
        else if (op == G_SHR_U) r = two_k(x, T_A64_LSR, w, a, k, nb);
        else if (op == G_SHR_S) r = narrow(x, two_k(x, T_A64_ASR, w, sx(x, a, t, w), k, nb), t);
        else if (nb >= 4) r = two_k(x, T_A64_ROR, w, a, bits - k, nb);
        else {
            uint32_t up = two_k(x, T_A64_LSL, 4, a, k, 4), down = two_k(x, T_A64_LSR, 4, a, bits - k, 4);
            r = narrow(x, two(x, T_A64_ORR, 4, up, down, nb), t);
        }
        bind(x, res, r);
        return true;
    }
    default: return false;
    }
}

/* The register of a lazy value, made here; a constant's is used again within its block. */
static uint32_t force(L *x, uint32_t v) {
    uint8_t kind = x->lazy[v];
    if (failed(x)) return M_NONE;
    if (kind == LZ_CONST && x->kb[v] == x->b) return x->vmap[v];
    if (kind == LZ_SLOT) return slot_at(x, x->slotk[v]);
    uint32_t n = g_mod_val(x->g, (g_val){v})->at, r = M_NONE;
    x->lazy[v] = LZ_NO;
    if (lower_plain(x, n, g_mod_node(x->g, (g_node){n}))) r = x->vmap[v];
    x->lazy[v] = kind;
    x->kb[v] = x->b;
    return r;
}

/* ---- traps, conditions -------------------------------------------------------------------- */

/* Code that calls the trap routine with the address of record rec, and does not come back. */
static void trap_body(L *x, uint32_t rec) {
    if (rec == M_NONE) return;
    uint32_t r = sym_at(x, l_trap_sym(x, rec));
    E(x, BL, 0, 0, m_symop(x->trap_sym), m_fixed(U(r), A_X0));
    emit(x, T_A64_UDF, 0, 0, nullptr, 0);
}

/* A call to a C routine taking three integers, whose result is not used. */
static void call_c3(L *x, uint32_t sym, const uint32_t a[3]) {
    E(x, BL, 0, 0, m_symop(sym), m_fixed(U(a[0]), A_X0), m_fixed(U(a[1]), A_X0 + 1), m_fixed(U(a[2]), A_X0 + 2));
}

/* The flags of node d, an icmp of integers up to 64 bits; the condition code. */
static unsigned icmp_flags(L *x, const g_nodeinfo *d, uint32_t node, uint32_t *fl) {
    static const unsigned cc[] = {A_CC_EQ, A_CC_NE, A_CC_LT, A_CC_LE, A_CC_GT, A_CC_GE, A_CC_LO, A_CC_LS, A_CC_HI, A_CC_HS};
    static const uint8_t swapped[] = {0, 1, 4, 5, 2, 3, 8, 9, 6, 7};
    uint32_t ga = g_mod_arg(x->g, d, 0), gb = g_mod_arg(x->g, d, 1);
    unsigned p = d->sub;
    g_ty t = ty_of(x, ga);
    bool sg = p >= 2 && p <= 5;
    uint64_t k;
    if (x->isel && known(x, ga, &k) && !known(x, gb, &k)) {
        uint32_t s = ga;
        ga = gb;
        gb = s;
        p = swapped[p];
    }
    if (x->isel && known(x, gb, &k)) {
        if (k == 0 && x->lazy[ga] == LZ_TST) {
            const g_nodeinfo *q = def_of(x, ga);
            uint32_t v;
            if (with_k(x, q, true, &v, &k) && t_a64_logic_imm(k, opw(t))) {
                uint32_t r = l_reg(x, v, node);
                *fl = newreg(x, 0, M_RC_FLAGS);
                E(x, TST, opw(t), 0, U(r), m_imm((int64_t)k), m_flags_def(*fl));
            } else {
                uint32_t r = arg(x, q, 0, node), o = arg(x, q, 1, node);
                *fl = newreg(x, 0, M_RC_FLAGS);
                E(x, TST, opw(t), 0, U(r), U(o), m_flags_def(*fl));
            }
            return cc[p];
        }
        k = cmp_const(k, t, sg);
        if (cmp_holds(k, opw(t))) {
            uint32_t r = l_reg(x, ga, node);
            *fl = cmp_with(x, opw(t), sg ? sx(x, r, t, opw(t)) : r, k);
            return cc[p];
        }
    }
    uint32_t a = l_reg(x, ga, node), b = l_reg(x, gb, node);
    if (sg) {
        a = sx(x, a, t, opw(t));
        b = sx(x, b, t, opw(t));
    }
    *fl = cmp(x, opw(t), a, b);
    return cc[p];
}

static uint32_t fflags(L *x, unsigned w, uint32_t a, uint32_t b);
static unsigned fcmp_cc(unsigned p, unsigned *cc2);

/* Flags that say whether condition c (an i1) holds; the condition code. The next instruction
 * emitted must be the one that reads them. */
static unsigned cond(L *x, uint32_t c, uint32_t node, uint32_t *fl) {
    if (x->isel && x->of_val == c) {
        *fl = x->of_fl;
        return x->of_cc;
    }
    if (x->isel && x->lazy[c] == LZ_CMP) {
        const g_nodeinfo *d = def_of(x, c);
        if (d->op == G_ICMP) return icmp_flags(x, d, node, fl);
        unsigned cc2;
        uint32_t a = arg(x, d, 0, node), b = arg(x, d, 1, node);
        *fl = fflags(x, (unsigned)bytes_of(ty_of(x, g_mod_arg(x->g, d, 0))), a, b);
        return fcmp_cc(d->sub, &cc2);
    }
    *fl = cmp_k(x, 4, l_reg(x, c, node), 0);
    return A_CC_NE;
}

/* An overflow bit: condition cc of fl, in a register, or left in the flags for the next node. */
static uint32_t overflow_bit(L *x, const g_nodeinfo *ni, unsigned cc, uint32_t fl) {
    if (!l_next_tests(x, ni, ni->res + 1)) return flag_bit(x, cc, fl);
    x->of_val = ni->res + 1;
    x->of_fl = fl;
    x->of_cc = cc;
    return M_NONE;
}

/* Flags fl from comparing the value of type st in s (and sh, an i128's high half) with constant c. */
static void is_case(L *x, g_ty st, uint32_t s, uint32_t sh, const g_const *c, uint32_t fl) {
    if (is_wide(st)) {
        uint32_t l = two(x, T_A64_EOR, 8, s, kreg(x, 8, c->lo), 8), h = two(x, T_A64_EOR, 8, sh, kreg(x, 8, c->hi), 8);
        E(x, CMP, 8, 0, U(two(x, T_A64_ORR, 8, l, h, 8)), m_imm(0), m_flags_def(fl));
        return;
    }
    unsigned w = opw(st);
    uint64_t k = w == 8 ? c->lo : c->lo & ((1ull << bits_of(st)) - 1);
    uint64_t m = minus(k, w == 8 ? G_TY_I64 : G_TY_I32);
    if (!t_a64_arith_imm(k) && t_a64_arith_imm(m)) E(x, CMN, w, 0, U(s), m_imm((int64_t)m), m_flags_def(fl));
    else E(x, CMP, w, 0, U(s), t_a64_arith_imm(k) ? m_imm((int64_t)k) : U(kreg(x, w, k)), m_flags_def(fl));
}

/* ---- calls and returns -------------------------------------------------------------------- */
/* lowend's own convention, for arguments and results alike: integers in x0 - x7, floats in
 * v0 - v7, an i128 in two integer registers; the rest in order in places of 8 bytes, in the area
 * the caller keeps at the bottom of its frame. An i128 takes two registers or two places, never
 * one of each. Lanes go where a float goes, and take two places. */

/* Where the next values go. */
typedef struct {
    uint32_t ni, nf, np; /* integer registers, vector registers and places taken */
} seats;

/* A value of type t: true with its first register in *at, or false with its first place there. */
static bool seat(seats *s, g_ty t, uint32_t *at) {
    bool fl = in_xmm(t);
    uint32_t n = is_wide(t) || g_ty_is_lane(t) ? 2 : 1, *next = fl ? &s->nf : &s->ni;
    if (*next + (fl ? 1 : n) <= NARG) {
        *at = (fl ? A_V0 : A_X0) + *next;
        *next += fl ? 1 : n;
        return true;
    }
    *at = s->np;
    s->np += n;
    return false;
}

/* The registers of value v of type t: how many. */
static unsigned parts_of(L *x, uint32_t v, g_ty t, uint32_t node, uint32_t r[2]) {
    if (is_wide(t)) return l_pair(x, v, &r[0], &r[1]) ? 2 : 0;
    r[0] = l_reg(x, v, node);
    return r[0] == M_NONE ? 0 : 1;
}

/* The place at j of the outgoing (or incoming) area, for a part of a value of type t; the area
 * grows to hold it. */
static bool place(L *x, bool incoming, uint32_t j, g_ty t, uint32_t n, m_opnd *mo) {
    uint32_t end = j + (g_ty_is_lane(t) ? 2 : 1);
    if (end > MAX_PLACES) return refuse(x, n, "more than 64 values past the registers in one call or return (this version)");
    uint32_t *sl = incoming ? &x->in : &x->out;
    if (*sl == M_NONE && !ok(x, m_slot_args(x->m, x->f, incoming ? M_SLOT_ARGS_IN : M_SLOT_ARGS_OUT, 8, sl))) return false;
    m_slot *ms = m_func_slot(x->f, *sl);
    if (ms->size < 8ull * end) ms->size = 8ull * end;
    *mo = mem_at(x, M_NONE, M_NONE, *sl, (int32_t)(8 * j));
    return !failed(x);
}

/* Register r to memory and back: an integer's 8 bytes, a float's own. */
static void put(L *x, m_opnd mo, uint32_t r) {
    if (failed(x)) return;
    const m_vreg *v = m_func_vreg(x->f, r);
    bool fl = v->cls == M_RC_FLOAT;
    emit(x, fl ? T_A64_FMOV : T_A64_MOV, fl ? v->width : 8, 0, (const m_opnd[]){mo, U(r)}, 2);
}
static void get(L *x, uint32_t r, m_opnd mo) {
    if (failed(x)) return;
    const m_vreg *v = m_func_vreg(x->f, r);
    bool fl = v->cls == M_RC_FLOAT;
    emit(x, fl ? T_A64_FMOV : T_A64_MOV, fl ? v->width : 8, 0, (const m_opnd[]){D(r), mo}, 2);
}

static bool c_return_struct(L *x);

/* The results: values of types ty[0..n) in v, an i128 as two. */
static bool emit_return(L *x, uint32_t node, const g_ty *ty, uint32_t n, const uint32_t *v) {
    if (x->is_cabi && x->cabi_sret != G_NONE) return c_return_struct(x);
    m_opnd ops[2 * NARG], mo;
    seats s = {0, 0, 0};
    uint32_t k = 0, at;
    for (uint32_t i = 0; i < n; i++) {
        unsigned np = is_wide(ty[i]) ? 2 : 1;
        bool in_reg = seat(&s, ty[i], &at);
        for (unsigned h = 0; h < np; h++, v++) {
            if (in_reg) {
                ops[k++] = m_fixed(U(*v), at + h);
                continue;
            }
            if (!place(x, true, at + h, ty[i], node, &mo)) return false;
            put(x, mo, *v);
        }
    }
    emit(x, T_A64_RET, 0, 0, ops, k);
    return !failed(x);
}

/* wide = raw zero-extended from narrow integer type t: the bits of raw above t are not
 * trusted (C leaves them undefined). */
static void widen(L *x, uint32_t wide, uint32_t raw, g_ty t) {
    if (t == G_TY_I1) E(x, AND, 4, 0, D(wide), U(raw), m_imm(1));
    else if (t == G_TY_I8) E(x, UXTB, 4, 0, D(wide), U(raw));
    else if (t == G_TY_I16) E(x, UXTH, 4, 0, D(wide), U(raw));
    else E(x, MOV, 4, 0, D(wide), U(raw)); /* at 32 bits: clears the top */
}

/* The places of function type ft past the registers: its arguments' or its results'. */
static uint32_t places_of(L *x, const g_ftypeinfo *ft, bool results) {
    uint32_t n = results ? ft->nres : ft->nparams, at;
    seats s = {0, 0, 0};
    for (uint32_t k = 0; k < n; k++) {
        g_ty t = results ? g_mod_ftype_result(x->g, ft, k) : g_mod_ftype_param(x->g, ft, k);
        if (t != G_TY_ST) (void)seat(&s, t, &at);
    }
    return s.np;
}

/* A call (or calli) of a function of the module, or a tail call: a jump after the frame is
 * gone, its stack arguments written over the area this function was entered with. That area
 * holds as many places as this function's stack arguments or results, whichever is more
 * (every caller keeps that many); a callee that needs more is refused. */
static bool lower_call(L *x, uint32_t n, const g_nodeinfo *ni, bool tail) {
    bool calli = ni->op == G_CALLI;
    m_opnd ops[1 + 4 * NARG], mo;
    uint32_t k = 0, at, r[2];
    seats s = {0, 0, 0};
    ops[k++] = calli ? U(arg(x, ni, 0, n)) : m_symop(ni->aux);
    for (uint32_t i = calli; i < ni->nargs; i++) {
        uint32_t v = g_mod_arg(x->g, ni, i);
        g_ty t = ty_of(x, v);
        if (t == G_TY_ST) continue;
        unsigned np = parts_of(x, v, t, n, r);
        if (np == 0) return false;
        bool in_reg = seat(&s, t, &at);
        for (unsigned h = 0; h < np; h++) {
            if (in_reg) {
                ops[k++] = m_fixed(U(r[h]), at + h);
                continue;
            }
            if (!place(x, tail, at + h, t, n, &mo)) return false;
            put(x, mo, r[h]);
        }
    }
    if (tail) { /* incoming arguments were copied to registers at entry: the area is free */
        const g_ftypeinfo *own = g_mod_ftypeinfo(x->g, (g_ftype){g_mod_sym(x->g, (g_sym){x->sym})->ftype});
        uint32_t room = places_of(x, own, false), rr = places_of(x, own, true);
        if (rr > room) room = rr;
        if (s.np > room) return refuse(x, n, L_WHY_TAIL_ROOM);
        emit(x, T_A64_TAIL, 0, 0, ops, k);
        return !failed(x);
    }
    /* calli may reach C (an extern's address), which leaves the bits above a narrow result
     * undefined: those come into a register of their own and are zero-extended after the call */
    uint32_t raw[NARG], val[NARG], nraw = 0, late[2 * G_MAX_DEPTH], from[2 * G_MAX_DEPTH], nlate = 0; /* read after the call */
    g_ty lty[2 * G_MAX_DEPTH];
    if (ni->nres > G_MAX_DEPTH) return refuse(x, n, "a call with too many results");
    s = (seats){0, 0, 0};
    for (uint32_t i = 0; i < ni->nres; i++) {
        uint32_t v = ni->res + i;
        g_ty t = ty_of(x, v);
        if (t == G_TY_ST) continue;
        unsigned np = parts_of(x, v, t, n, r);
        if (np == 0) return false;
        bool in_reg = seat(&s, t, &at);
        for (unsigned h = 0; h < np; h++) {
            if (!in_reg) {
                late[nlate] = r[h];
                lty[nlate] = t;
                from[nlate++] = at + h;
                continue;
            }
            if (calli && !in_xmm(t) && np == 1 && bytes_of(t) < 8) {
                raw[nraw] = newreg(x, (unsigned)bytes_of(t), M_RC_INT);
                val[nraw] = v;
                r[h] = raw[nraw++];
            }
            ops[k++] = m_fixed(D(r[h]), at + h);
        }
    }
    if (s.np && !place(x, false, s.np - 1, G_TY_I64, n, &mo)) return false; /* the area, before the call */
    emit(x, calli ? T_A64_BLR : T_A64_BL, 0, 0, ops, k);
    for (uint32_t j = 0; j < nlate; j++) {
        if (!place(x, false, from[j], lty[j], n, &mo)) return false;
        get(x, late[j], mo);
    }
    for (uint32_t j = 0; j < nraw; j++) widen(x, l_reg(x, val[j], n), raw[j], ty_of(x, val[j]));
    return !failed(x);
}

static bool tailcall(L *x, uint32_t n, const g_nodeinfo *ni) { return lower_call(x, n, ni, true); }

/* ---- the C ABI (AAPCS64) ------------------------------------------------------------------ */

/* How C passes a struct: up to four floats or doubles and nothing else (a homogeneous
 * aggregate), one to a vector register; anything else of at most 16 bytes, eight bytes to an
 * integer register; anything larger by the address of a copy the caller makes. */
typedef struct {
    bool mem;     /* by its address */
    bool fl;      /* in vector registers */
    uint8_t nreg; /* registers it takes, unless mem */
    uint8_t elt;  /* bytes to a register: 4 or 8 */
    bool even;    /* aligned to 16: an even integer register, a stack place at 16 (GNU C's aligned on
                   * the struct and not on a member does not count in C; G-IR cannot say which) */
    uint64_t size;
    uint32_t align;
} c_struct;

/* The bytes of part i of a struct that is not mem. */
static unsigned part_size(const c_struct *c, unsigned i) {
    uint64_t left = c->size - (uint64_t)i * c->elt;
    return left < c->elt ? (unsigned)left : c->elt;
}

static bool classify(const g_mod *g, uint32_t st_idx, c_struct *out) {
    if (st_idx >= g->structs.len) return false;
    const g_structinfo *st = g_mod_structinfo(g, (g_struct){st_idx});
    if (st->size == 0 || st->align == 0 || (st->align & (st->align - 1)) != 0 || st->nfields == 0) return false;
    *out = (c_struct){.size = st->size, .align = st->align, .elt = 8, .mem = st->size > 16, .even = st->align >= 16};
    g_ty one_ty = (g_ty)g_mod_sfield(g, st, 0)->ty;
    bool same = one_ty == G_TY_F32 || one_ty == G_TY_F64;
    unsigned covered = 0, elt = one_ty == G_TY_F32 ? 4 : 8;
    for (uint32_t k = 0; k < st->nfields; k++) {
        const g_sfield *f = g_mod_sfield(g, st, k);
        g_ty t = (g_ty)f->ty;
        int nb = is_wide(t) ? 16 : bytes_of(t);
        if (nb <= 0 || g_ty_is_lane(t)) return false;
        uint64_t size = (uint64_t)nb;
        if (f->count == 0 || f->off > st->size || f->count > (st->size - f->off) / size) return false;
        if (t != one_ty || f->off % elt != 0) same = false;
        for (uint32_t j = 0; same && j < f->count; j++) {
            uint64_t at = f->off / elt + j;
            if (at >= 4) same = false;
            else covered |= 1u << at;
        }
    }
    uint64_t n = st->size / elt;
    if (same && st->size % elt == 0 && n <= 4 && covered == (1u << n) - 1) {
        out->fl = true;
        out->mem = false;
        out->elt = (uint8_t)elt;
        out->nreg = (uint8_t)n;
    } else if (!out->mem) {
        out->nreg = (uint8_t)((st->size + 7) / 8);
    }
    return true;
}

/* Where the next arguments go. */
typedef struct {
    uint32_t ni, nf; /* integer and vector registers taken */
    uint64_t stk;    /* bytes of the stack area taken */
} c_place;

/* One argument or parameter. */
typedef struct {
    bool skip, sret, byval, on_stack;
    uint8_t ext;    /* g_ext of a narrow integer argument */
    g_ty t;
    uint32_t v;     /* the G-IR value */
    uint32_t first; /* its first register */
    uint64_t at;    /* or its bytes of the stack area */
    c_struct cs;    /* byval and sret */
    uint32_t r[4];  /* the vregs its parts are in; of a mem struct, r[0]: the address */
} c_arg;

/* Gives argument a its registers or its place. What does not fit in the registers left goes to
 * the stack whole, and so does every later argument of that kind. */
static void assign(c_place *p, c_arg *a) {
    bool parts = a->byval && !a->cs.mem, wide = is_wide(a->t), even = wide || (parts && a->cs.even);
    bool fl = parts ? a->cs.fl : in_xmm(a->t);
    uint32_t n = parts ? a->cs.nreg : wide ? 2 : 1, *next = fl ? &p->nf : &p->ni;
    if (even && !fl) *next = (*next + 1) & ~1u;
    if (*next + n <= NARG) {
        a->first = *next;
        *next += n;
        return;
    }
    *next = NARG;
    if (even) p->stk = (p->stk + 15) & ~15ull;
    a->on_stack = true;
    a->at = p->stk;
    p->stk += ((parts ? a->cs.size : wide ? 16 : 8) + 7) & ~7ull;
}

static bool c_area(L *x, bool incoming, uint64_t end, uint32_t node) {
    if (end == 0) return true;
    if (end > 65536) return refuse(x, node, "more than 64 KiB of stack arguments in one call (this version)");
    uint32_t *sl = incoming ? &x->in : &x->out;
    if (*sl == M_NONE && !ok(x, m_slot_args(x->m, x->f, incoming ? M_SLOT_ARGS_IN : M_SLOT_ARGS_OUT, end, sl))) return false;
    m_slot *ms = m_func_slot(x->f, *sl);
    if (ms->size < end) ms->size = end;
    return !failed(x);
}

/* The largest piece a load or store moves of n bytes left. */
static unsigned piece(uint64_t n) { return n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1; }

/* The n bytes at off of what base (a register) or slot holds, in a register: no byte past them
 * is read. Four or eight bytes may go to a vector register. */
static uint32_t load_part(L *x, uint32_t base, uint32_t slot, uint64_t off, unsigned n, bool fl) {
    if (fl) {
        uint32_t r = newreg(x, n, M_RC_FLOAT);
        E(x, FMOV, n, 0, D(r), mem_at(x, base, M_NONE, slot, (int32_t)off));
        return r;
    }
    uint32_t acc = M_NONE;
    for (unsigned p = 0; p < n; p += piece(n - p)) {
        uint32_t t = newreg(x, 8, M_RC_INT);
        E(x, MOV, piece(n - p), 0, D(t), mem_at(x, base, M_NONE, slot, (int32_t)(off + p))); /* clears the rest */
        if (p) t = two_k(x, T_A64_LSL, 8, t, 8 * p, 8);
        acc = acc == M_NONE ? t : two(x, T_A64_ORR, 8, acc, t, 8);
    }
    return acc;
}

/* The other way: no byte past them is written. */
static void store_part(L *x, uint32_t base, uint32_t slot, uint64_t off, unsigned n, bool fl, uint32_t v) {
    if (fl) {
        E(x, FMOV, n, 0, mem_at(x, base, M_NONE, slot, (int32_t)off), U(v));
        return;
    }
    for (unsigned p = 0; p < n; p += piece(n - p)) {
        uint32_t t = p ? two_k(x, T_A64_LSR, 8, v, 8 * p, 8) : v;
        E(x, MOV, piece(n - p), 0, mem_at(x, base, M_NONE, slot, (int32_t)(off + p)), U(t));
    }
}

/* size bytes from the address src to slot at off. */
static void copy_to_slot(L *x, uint32_t slot, uint64_t off, uint32_t src, uint64_t size) {
    if (size > 64) {
        uint32_t dst = newreg(x, 8, M_RC_INT);
        E(x, LEA, 8, 0, D(dst), mem_at(x, M_NONE, M_NONE, slot, (int32_t)off));
        uint32_t len = kreg(x, 8, size);
        call_c3(x, x->memcpy_sym, (const uint32_t[]){dst, src, len});
        return;
    }
    for (uint64_t p = 0; p < size; p += piece(size - p)) {
        unsigned w = piece(size - p);
        uint32_t t = newreg(x, w, M_RC_INT);
        E(x, MOV, w, 0, D(t), mem_at(x, src, M_NONE, M_NONE, (int32_t)p));
        E(x, MOV, w, 0, mem_at(x, M_NONE, M_NONE, slot, (int32_t)(off + p)), U(t));
    }
}

/* raw as the value of parameter or result v: a float, a float's bits, eight bytes, or a narrow
 * value C left undefined bits above. */
static void take(L *x, uint32_t v, uint32_t raw, uint32_t node) {
    uint32_t r = l_reg(x, v, node);
    if (failed(x)) return;
    if (in_xmm(ty_of(x, v)))
        emit(x, m_func_vreg(x->f, raw)->cls == M_RC_FLOAT ? T_A64_FMOV : T_A64_FMOVGX, (unsigned)bytes_of(ty_of(x, v)), 0,
             (const m_opnd[]){D(r), U(raw)}, 2);
    else if (bytes_of(ty_of(x, v)) < 8) widen(x, r, raw, ty_of(x, v));
    else E(x, MOV, 8, 0, D(r), U(raw));
}

/* The struct of argument a, whose passing pa says, or a refusal. */
static bool c_struct_of(L *x, c_arg *a, g_pabi pa, bool is_first, uint32_t node) {
    a->byval = pa.kind == G_PABI_BYVAL;
    a->sret = pa.kind == G_PABI_SRET;
    if (pa.kind == G_PABI_NONE) return true;
    if (a->t != G_TY_PTR || (a->sret && !is_first) || !classify(x->g, pa.st, &a->cs))
        return refuse(x, node, "a struct argument that is not a ptr to a valid struct");
    return a->cs.size <= INT32_MAX || refuse(x, node, "a struct too large for this version");
}

/* The registers C gives results v[0..n) back in, added to ops. Two are the members of a struct:
 * both floats of one type, in v0 and v1; else eight bytes each, in x0 and x1, a float as its
 * bits. An i128 is alone, in x0 and x1, and needs no take (*wide). */
static bool c_results(L *x, uint32_t node, const uint32_t *v, uint32_t n, uint32_t *raw, m_opnd *ops, uint32_t *k, bool *wide) {
    g_ty t0 = ty_of(x, v[0]), t1 = n > 1 ? ty_of(x, v[1]) : t0;
    if (is_wide(t0) || is_wide(t1)) {
        uint32_t r[2];
        if (n > 1) return refuse(x, node, "a call to C with an i128 result and another");
        if (!l_pair(x, v[0], &r[0], &r[1])) return false;
        for (unsigned h = 0; h < 2; h++) ops[(*k)++] = m_fixed(D(r[h]), A_X0 + h);
        *wide = true;
        return true;
    }
    bool fl = in_xmm(t0) && t0 == t1;
    if (n > 1 && !fl && bytes_of(t0) < 8 && bytes_of(t1) < 8)
        return refuse(x, node, "a call to C with two results that share one register");
    for (uint32_t i = 0; i < n; i++) {
        raw[i] = newreg(x, (unsigned)bytes_of(ty_of(x, v[i])), fl ? M_RC_FLOAT : M_RC_INT);
        ops[(*k)++] = m_fixed(D(raw[i]), (fl ? A_V0 : A_X0) + i);
    }
    return !failed(x);
}

/* A call by the C ABI: to an extern, to an export or cabi function, or calli.c. */
static bool lower_c_call(L *x, uint32_t n, const g_nodeinfo *ni) {
    bool ind = ni->op == G_CALLI;
    const g_syminfo *cs = ind ? nullptr : g_mod_sym(x->g, (g_sym){ni->aux});
    bool ext = cs && cs->kind == G_SK_EXTERN;
    if (ext && cs->conv != 0) return refuse(x, n, "a call to an extern with a convention other than the C one");
    const g_ftypeinfo *ft = g_mod_ftypeinfo(x->g, (g_ftype){ind ? ni->aux : cs->ftype});
    const g_pabi *pabi = ind ? ft->pabi : cs->pabi;
    uint32_t target = ind ? arg(x, ni, 0, n) : M_NONE, na = ni->nargs - ind;
    void *mem = nullptr;
    if (failed(x) || !ok(x, g_arena_alloc(x->a, ((size_t)na + 1) * sizeof(c_arg), alignof(c_arg), &mem))) return false;
    c_arg *as = mem, *back = nullptr; /* back: the sret argument */
    memset(as, 0, (size_t)na * sizeof *as);

    /* where each goes */
    c_place p = {0, 0, 0};
    for (uint32_t i = 0; i < na; i++) {
        c_arg *a = &as[i];
        a->v = g_mod_arg(x->g, ni, i + ind);
        a->t = ty_of(x, a->v);
        a->skip = a->t == G_TY_ST;
        if (a->skip) continue;
        g_pabi pa = pabi && i < ft->nparams ? pabi[i] : (g_pabi){G_EXT_NONE, G_PABI_NONE, G_NONE};
        if (!c_struct_of(x, a, pa, i == 0, n)) return false;
        a->ext = ind ? pa.ext : ext && cs->ext && i < ft->nparams ? cs->ext[i] : G_EXT_NONE;
        if (a->sret) back = a;
        else assign(&p, a);
    }
    if (!c_area(x, false, p.stk, n)) return false;

    /* the copies and the stack first: a copy may call memcpy, which breaks the registers */
    for (uint32_t i = 0; i < na; i++) {
        c_arg *a = &as[i];
        if (a->skip || a->sret) continue;
        if (is_wide(a->t)) {
            if (!l_pair(x, a->v, &a->r[0], &a->r[1])) return false;
            for (unsigned h = 0; a->on_stack && h < 2; h++) put(x, mem_at(x, M_NONE, M_NONE, x->out, (int32_t)(a->at + 8 * h)), a->r[h]);
            continue;
        }
        uint32_t r = l_reg(x, a->v, n);
        if (failed(x)) return false;
        if (a->byval && !a->cs.mem) {
            if (a->on_stack) copy_to_slot(x, x->out, a->at, r, a->cs.size);
            continue;
        }
        if (a->byval) { /* a copy of its own, which the callee may write to */
            uint32_t sl = M_NONE;
            if (!ok(x, m_slot_new(x->m, x->f, a->cs.size, a->cs.align, &sl))) return false;
            copy_to_slot(x, sl, 0, r, a->cs.size);
            r = slot_at(x, sl);
        } else if (!in_xmm(a->t) && bytes_of(a->t) < 4) { /* a C function may be written to rely on it */
            r = a->ext == G_EXT_SIGN ? sx(x, r, a->t, 4) : as_type(x, r, G_TY_I32);
        }
        a->r[0] = r;
        if (a->on_stack) put(x, mem_at(x, M_NONE, M_NONE, x->out, (int32_t)a->at), r);
    }

    /* the registers: the target, 8 + 8 arguments, x8, four results */
    m_opnd ops[1 + 2 * NARG + 1 + 4];
    uint32_t k = 0, nr = 0, raw[2], val[2];
    ops[k++] = ind ? U(target) : m_symop(ni->aux);
    for (uint32_t i = 0; i < na; i++) {
        const c_arg *a = &as[i];
        if (a->skip || a->sret || a->on_stack) continue;
        if (!a->byval || a->cs.mem) {
            ops[k++] = m_fixed(U(a->r[0]), (in_xmm(a->t) ? A_V0 : A_X0) + a->first);
            if (is_wide(a->t)) ops[k++] = m_fixed(U(a->r[1]), A_X0 + a->first + 1);
            continue;
        }
        uint32_t src = l_reg(x, a->v, n);
        for (unsigned j = 0; j < a->cs.nreg; j++) {
            uint32_t r = load_part(x, src, M_NONE, (uint64_t)j * a->cs.elt, part_size(&a->cs, j), a->cs.fl);
            ops[k++] = m_fixed(U(r), (a->cs.fl ? A_V0 : A_X0) + a->first + j);
        }
    }
    uint32_t back_to = back ? l_reg(x, back->v, n) : M_NONE;
    unsigned parts = back && !back->cs.mem ? back->cs.nreg : 0;
    if (back && back->cs.mem) ops[k++] = m_fixed(U(back_to), A_X8);
    for (unsigned j = 0; j < parts; j++) {
        back->r[j] = newreg(x, back->cs.elt, back->cs.fl ? M_RC_FLOAT : M_RC_INT);
        ops[k++] = m_fixed(D(back->r[j]), (back->cs.fl ? A_V0 : A_X0) + j);
    }
    for (uint32_t i = 0; i < ni->nres; i++) {
        if (ty_of(x, ni->res + i) == G_TY_ST) continue;
        if (back) return refuse(x, n, "a call with sret and a value result");
        if (nr == (ext ? 2 : 1)) return refuse(x, n, "a C-ABI call with more results than C gives back in registers");
        val[nr++] = ni->res + i;
    }
    bool wide = false;
    if (nr && !c_results(x, n, val, nr, raw, ops, &k, &wide)) return false;
    emit(x, ind ? T_A64_BLR : T_A64_BL, 0, 0, ops, k);
    for (unsigned j = 0; j < parts; j++)
        store_part(x, back_to, M_NONE, (uint64_t)j * back->cs.elt, part_size(&back->cs, j), back->cs.fl, back->r[j]);
    for (uint32_t i = 0; i < nr && !wide; i++) take(x, val[i], raw[i], n);
    return !failed(x);
}

/* The entry of a function C calls (export or cabi). */
static bool c_entry(L *x, const g_syminfo *si) {
    const g_ftypeinfo *ft = g_mod_ftypeinfo(x->g, (g_ftype){si->ftype});
    const g_regioninfo *body = g_mod_rgn(x->g, (g_region){si->body});
    uint32_t nres = 0, nops = 0;
    for (uint32_t k = 0; k < ft->nres; k++) nres += g_mod_ftype_result(x->g, ft, k) != G_TY_ST;
    void *mem = nullptr;
    if (!ok(x, g_arena_alloc(x->a, ((size_t)body->nparams + 1) * sizeof(c_arg), alignof(c_arg), &mem))) return false;
    c_arg *as = mem;
    memset(as, 0, (size_t)body->nparams * sizeof *as);
    m_opnd ops[2 * NARG + 1];
    c_place p = {0, 0, 0};
    x->is_cabi = true;
    for (uint32_t k = 0; k < body->nparams; k++) {
        c_arg *a = &as[k];
        a->v = body->params + k;
        a->t = ty_of(x, a->v);
        a->skip = a->t == G_TY_ST;
        if (a->skip) continue;
        if (!c_struct_of(x, a, si->pabi && k < ft->nparams ? si->pabi[k] : (g_pabi){G_EXT_NONE, G_PABI_NONE, G_NONE}, k == 0, G_NONE))
            return false;
        if (a->sret) {
            x->cabi_sret = si->pabi[k].st;
            x->abi = &a->cs;
            if (a->cs.mem) ops[nops++] = m_fixed(m_def(l_reg(x, a->v, G_NONE), M_C_ANY), A_X8);
            continue;
        }
        assign(&p, a);
        bool parts = a->byval && !a->cs.mem, wide = is_wide(a->t), fl = parts ? a->cs.fl : in_xmm(a->t);
        for (unsigned j = 0; !a->on_stack && j < (parts ? a->cs.nreg : wide ? 2u : 1u); j++) {
            a->r[j] = newreg(x, parts ? a->cs.elt : wide ? 8 : (unsigned)bytes_of(a->t), fl ? M_RC_FLOAT : M_RC_INT);
            ops[nops++] = m_fixed(m_def(a->r[j], M_C_ANY), (fl ? A_V0 : A_X0) + a->first + j);
        }
    }
    if (nres > (x->abi ? 0 : 1)) return refuse(x, G_NONE, "a C-ABI function returns at most one value besides st (use sret for structs)");
    if (nops) emit(x, M_OP_ARGS, 0, 0, ops, nops);
    if (!c_area(x, true, p.stk, G_NONE)) return false;

    for (uint32_t k = 0; k < body->nparams && !failed(x); k++) {
        const c_arg *a = &as[k];
        if (a->skip || (a->sret && a->cs.mem)) continue;
        if (a->sret || (a->byval && !a->cs.mem && !a->on_stack)) { /* a slot, whose address the body gets */
            uint32_t sl = M_NONE, zero = a->sret ? kreg(x, 8, 0) : M_NONE;
            if (!ok(x, m_slot_new(x->m, x->f, a->cs.size, a->cs.align, &sl))) return false;
            for (unsigned j = 0; j < a->cs.nreg; j++)
                store_part(x, M_NONE, sl, (uint64_t)j * a->cs.elt, part_size(&a->cs, j), a->byval && a->cs.fl, a->sret ? zero : a->r[j]);
            if (a->sret) x->cabi_sret_slot = sl;
            bind(x, a->v, slot_at(x, sl));
        } else if (a->byval && (!a->cs.mem || a->cs.align > 16)) { /* where the caller put it */
            uint32_t r = a->r[0];
            if (a->on_stack) {
                r = newreg(x, 8, M_RC_INT);
                emit(x, a->cs.mem ? T_A64_MOV : T_A64_LEA, 8, 0, (const m_opnd[]){D(r), mem_at(x, M_NONE, M_NONE, x->in, (int32_t)a->at)}, 2);
            }
            if (a->cs.align > 16) { /* the stack keeps 16 at most, and so do the copies gcc makes */
                uint32_t sl = M_NONE;
                if (!ok(x, m_slot_new(x->m, x->f, a->cs.size, a->cs.align, &sl))) return false;
                copy_to_slot(x, sl, 0, r, a->cs.size);
                r = slot_at(x, sl);
            }
            bind(x, a->v, r);
        } else {
            uint32_t raw[2] = {a->r[0], a->r[1]};
            bool fl = in_xmm(a->t);
            for (unsigned h = 0; a->on_stack && h < (is_wide(a->t) ? 2 : 1); h++) {
                raw[h] = newreg(x, fl ? (unsigned)bytes_of(a->t) : 8, fl ? M_RC_FLOAT : M_RC_INT);
                get(x, raw[h], mem_at(x, M_NONE, M_NONE, x->in, (int32_t)(a->at + 8 * h)));
            }
            if (is_wide(a->t)) bind2(x, a->v, raw[0], raw[1]);
            else take(x, a->v, raw[0], G_NONE);
        }
    }
    return !failed(x);
}

/* The return of a function whose struct result C takes. */
static bool c_return_struct(L *x) {
    const c_struct *c = x->abi;
    m_opnd ops[4];
    uint32_t k = 0;
    for (; !c->mem && k < c->nreg; k++) {
        uint32_t r = load_part(x, M_NONE, x->cabi_sret_slot, (uint64_t)k * c->elt, part_size(c, k), c->fl);
        ops[k] = m_fixed(U(r), (c->fl ? A_V0 : A_X0) + k);
    }
    emit(x, T_A64_RET, 0, 0, ops, k);
    return !failed(x);
}

/* ---- plain operations -------------------------------------------------------------------- */

/* The set bits of a (8 bytes), into an 8-byte register: counted in fields of 2, 4 and 8 bits,
 * then the bytes summed. One instruction a statement: a fixed order. */
static uint32_t pop64(L *x, uint32_t a) {
    uint64_t m1 = 0x5555555555555555ull, m2 = 0x3333333333333333ull, m4 = 0x0f0f0f0f0f0f0f0full;
    uint32_t h = two_k(x, T_A64_LSR, 8, a, 1, 8);
    h = two_k(x, T_A64_AND, 8, h, m1, 8);
    uint32_t p = two(x, T_A64_SUB, 8, a, h, 8), l = two_k(x, T_A64_AND, 8, p, m2, 8);
    h = two_k(x, T_A64_LSR, 8, p, 2, 8);
    h = two_k(x, T_A64_AND, 8, h, m2, 8);
    p = two(x, T_A64_ADD, 8, l, h, 8);
    h = two_k(x, T_A64_LSR, 8, p, 4, 8);
    p = two(x, T_A64_ADD, 8, p, h, 8);
    p = two_k(x, T_A64_AND, 8, p, m4, 8);
    p = two(x, T_A64_MUL, 8, p, kreg(x, 8, 0x0101010101010101ull), 8);
    return two_k(x, T_A64_LSR, 8, p, 56, 8);
}

/* div and rem: the machine gives 0 for a division by 0 and MIN for MIN / -1, so the traps are
 * looked for first. */
static uint32_t lower_div(L *x, uint32_t n, const g_nodeinfo *ni, uint32_t a, uint32_t b) {
    g_ty t = (g_ty)ni->ty;
    bool sg = ni->op == G_DIV_S || ni->op == G_REM_S, rem = ni->op == G_REM_S || ni->op == G_REM_U;
    unsigned w = opw(t), bits = bits_of(t);
    if (!(ni->flags & G_NF_NT)) {
        uint64_t k = 0, m1 = bits == 64 ? ~0ull : (1ull << bits) - 1;
        bool kn = x->isel && known(x, g_mod_arg(x->g, ni, 1), &k); /* a divisor known now decides what can come */
        if (!kn || k == 0) l_trap_when(x, A_CC_EQ, cmp_k(x, w, b, 0), G_NONE, n);
        if (sg && (!kn || k == m1)) { /* (a ^ MIN) | ~b is 0 just then, both of the type's bits */
            uint32_t p = two_k(x, T_A64_EOR, w, a, 1ull << (bits - 1), w);
            uint32_t q = bits < 32 ? two_k(x, T_A64_EOR, 4, b, (1ull << bits) - 1, 4) : one(x, T_A64_MVN, w, b, w);
            uint32_t both = two(x, T_A64_ORR, w, p, q, w);
            l_trap_when(x, A_CC_EQ, cmp_k(x, w, both, 0), G_NONE, n);
        }
    }
    if (sg && t != G_TY_I1) { /* signed i1: 0 / -1 is all that is left, 0 either way */
        a = sx(x, a, t, w);
        b = sx(x, b, t, w);
    }
    uint32_t r = two(x, sg && t != G_TY_I1 ? T_A64_SDIV : T_A64_UDIV, w, a, b, w);
    if (rem) { /* a - q b */
        uint32_t q = r;
        r = newreg(x, w, M_RC_INT);
        E(x, MSUB, w, 0, D(r), U(q), U(b), U(a));
    }
    return narrow(x, r, t);
}

/* The wrapped result in *v; whether the exact one does not fit the type. */
static uint32_t lower_ovf(L *x, uint32_t n, const g_nodeinfo *ni, uint32_t *v) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty;
    bool sg = op == G_ADDO_S || op == G_SUBO_S || op == G_MULO_S;
    bool mul = op == G_MULO_S || op == G_MULO_U, sub = op == G_SUBO_S || op == G_SUBO_U;
    unsigned nb = (unsigned)bytes_of(t);
    if (!mul && nb >= 4) { /* the flags say it; the carry after a subtraction means no borrow */
        uint32_t ga;
        uint64_t k;
        bool imm = x->isel && with_k(x, ni, !sub, &ga, &k) && t_a64_arith_imm(k);
        uint32_t a = imm ? l_reg(x, ga, n) : arg(x, ni, 0, n), b = imm ? M_NONE : arg(x, ni, 1, n);
        uint32_t fl = newreg(x, 0, M_RC_FLAGS);
        *v = newreg(x, nb, M_RC_INT);
        emit(x, sub ? T_A64_SUBS : T_A64_ADDS, nb, 0, (const m_opnd[]){D(*v), U(a), imm ? m_imm((int64_t)k) : U(b), m_flags_def(fl)}, 4);
        return overflow_bit(x, ni, sg ? A_CC_VS : sub ? A_CC_LO : A_CC_HS, fl);
    }
    uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
    if (nb == 8) { /* the high half against what the low one says it should be */
        *v = two(x, T_A64_MUL, 8, a, b, 8);
        uint32_t hi = two(x, sg ? T_A64_SMULH : T_A64_UMULH, 8, a, b, 8);
        uint32_t fl = sg ? cmp(x, 8, hi, two_k(x, T_A64_ASR, 8, *v, 63, 8)) : cmp_k(x, 8, hi, 0);
        return overflow_bit(x, ni, A_CC_NE, fl);
    }
    if (nb == 4) { /* the exact product, against the wrapped one extended again */
        uint32_t p = two(x, sg ? T_A64_SMULL : T_A64_UMULL, 8, a, b, 8);
        *v = one(x, T_A64_MOV, 4, p, 4);
        return overflow_bit(x, ni, A_CC_NE, cmp(x, 8, p, sg ? sx(x, *v, t, 8) : *v));
    }
    /* narrower: the exact result fits in 32 bits (a borrow shows in the bits above the type) */
    uint32_t sa = sg ? sx(x, a, t, 4) : a, sb = sg ? sx(x, b, t, 4) : b;
    uint32_t p = two(x, mul ? T_A64_MUL : sub ? T_A64_SUB : T_A64_ADD, 4, sa, sb, 4);
    *v = narrow(x, p, t);
    return overflow_bit(x, ni, A_CC_NE, cmp(x, 4, p, sg ? sx(x, *v, t, 4) : *v));
}

/* Shifts and rotates: the count modulo the width, which the machine does at 32 and 64 bits. */
static uint32_t lower_shift(L *x, g_op op, g_ty t, uint32_t a, uint32_t c) {
    unsigned nb = (unsigned)bytes_of(t), w = opw(t);
    if (t == G_TY_I1) return as_type(x, a, t); /* modulo 1 the count is 0 */
    if (op == G_ROTL) {
        for (unsigned s = 8 * nb; s < 32; s *= 2) { /* a narrow value over and over, to 32 bits */
            uint32_t h = two_k(x, T_A64_LSL, 4, a, s, 4);
            a = two(x, T_A64_ORR, 4, a, h, 4);
        }
        return narrow(x, two(x, T_A64_ROR, w, a, one(x, T_A64_NEG, w, c, w), w), t);
    }
    if (nb < 4) c = two_k(x, T_A64_AND, 4, c, 8 * nb - 1, 4);
    if (op == G_SHR_S) a = sx(x, a, t, w);
    return narrow(x, two(x, op == G_SHL ? T_A64_LSL : op == G_SHR_S ? T_A64_ASR : T_A64_LSR, w, a, c, w), t);
}

/* ---- floats ------------------------------------------------------------------------------- */

/* A float register holding the bits v of a w-byte float. */
static uint32_t fconst(L *x, unsigned w, uint64_t v) {
    uint32_t i = kreg(x, w, v), r = newreg(x, w, M_RC_FLOAT);
    E(x, FMOVGX, w, 0, D(r), U(i));
    return r;
}

/* The bits of 2^e as a w-byte float, negated when neg; plus 1 below it when one (e < the
 * mantissa's bits; for e = 0 the carry makes it 2). */
static uint64_t fpow2(unsigned w, unsigned e, bool neg, bool one) {
    unsigned m = w == 4 ? 23 : 52, bias = w == 4 ? 127 : 1023;
    uint64_t b = (uint64_t)(bias + e) << m;
    if (one) b += 1ull << (m - e);
    return b | (neg ? 1ull << (8 * w - 1) : 0);
}

/* r = op a and r = a op b on floats of w bytes. */
static uint32_t fun(L *x, unsigned op, unsigned w, uint32_t a) {
    uint32_t r = newreg(x, w, M_RC_FLOAT);
    emit(x, op, w, 0, (const m_opnd[]){D(r), U(a)}, 2);
    return r;
}
static uint32_t fbin(L *x, unsigned op, unsigned w, uint32_t a, uint32_t b) {
    uint32_t r = newreg(x, w, M_RC_FLOAT);
    emit(x, op, w, 0, (const m_opnd[]){D(r), U(a), U(b)}, 3);
    return r;
}

/* The flags of a against b: less N, equal ZC, greater C, unordered CV. */
static uint32_t fflags(L *x, unsigned w, uint32_t a, uint32_t b) {
    uint32_t fl = newreg(x, 0, M_RC_FLAGS);
    E(x, FCMP, w, 0, U(a), U(b), m_flags_def(fl));
    return fl;
}

/* The condition code of an fcmp, and a second one that holds where the first misses. */
static unsigned fcmp_cc(unsigned p, unsigned *cc2) {
    *cc2 = A_NCC;
    switch (p) {
    case G_FCMP_OEQ: return A_CC_EQ;
    case G_FCMP_ONE: *cc2 = A_CC_GT; return A_CC_MI;
    case G_FCMP_OLT: return A_CC_MI;
    case G_FCMP_OLE: return A_CC_LS;
    case G_FCMP_OGT: return A_CC_GT;
    case G_FCMP_OGE: return A_CC_GE;
    case G_FCMP_ORD: return A_CC_VC;
    case G_FCMP_UEQ: *cc2 = A_CC_VS; return A_CC_EQ;
    case G_FCMP_UNE: return A_CC_NE;
    case G_FCMP_ULT: return A_CC_LT;
    case G_FCMP_ULE: return A_CC_LE;
    case G_FCMP_UGT: return A_CC_HI;
    case G_FCMP_UGE: return A_CC_PL;
    default: return A_CC_VS; /* uno */
    }
}

/* fcvt's range checks for an integer of N bits: traps unless a is in range, as NaN never is.
 * An f32's 2^128 is its infinity, above every finite one. */
static void fcvt_checks(L *x, uint32_t n, uint32_t a, unsigned w, unsigned N, bool sg) {
    /* below: a > MIN - 1 when that is exact at w, else a >= MIN; a > -1 unsigned */
    bool gt = !sg || N <= (w == 4 ? 24u : 53u);
    uint32_t lo = fconst(x, w, sg ? fpow2(w, N - 1, true, gt) : fpow2(w, 0, true, false));
    l_trap_when(x, gt ? A_CC_LE : A_CC_LT, fflags(x, w, a, lo), G_NONE, n); /* or unordered */
    /* above: a < 2^(N-1), or 2^N unsigned */
    uint32_t hi = fconst(x, w, fpow2(w, sg ? N - 1 : N, false, false));
    l_trap_when(x, A_CC_PL, fflags(x, w, a, hi), G_NONE, n);
}

/* fcvt of float a (w bytes) to integer type t up to 64 bits, toward zero. */
static uint32_t lower_fcvt(L *x, uint32_t n, uint32_t a, unsigned w, g_ty t, bool sg, bool nt) {
    if (!nt) fcvt_checks(x, n, a, w, bits_of(t), sg);
    unsigned op = w == 4 ? (sg ? T_A64_FCVTZS_S : T_A64_FCVTZU_S) : (sg ? T_A64_FCVTZS_D : T_A64_FCVTZU_D);
    return narrow(x, one(x, op, opw(t), a, opw(t)), t);
}

/* itof of integer a of type it, up to 64 bits, to a float of w bytes: rounded once. */
static uint32_t lower_itof(L *x, uint32_t a, g_ty it, unsigned w, bool sg) {
    unsigned op = w == 4 ? (sg ? T_A64_SCVTF_S : T_A64_UCVTF_S) : (sg ? T_A64_SCVTF_D : T_A64_UCVTF_D);
    uint32_t src = sg ? sx(x, a, it, opw(it)) : a, r = newreg(x, w, M_RC_FLOAT);
    emit(x, op, opw(it), 0, (const m_opnd[]){D(r), U(src)}, 2);
    return r;
}

/* m ? a : b, bit by bit. */
static uint32_t vsel(L *x, uint32_t m, uint32_t a, uint32_t b) {
    uint32_t r = newreg(x, 16, M_RC_FLOAT);
    E(x, BSL, 16, 0, m_reuse(D(r), 1), U(m), U(a), U(b));
    return r;
}

/* Whether ni is lowered by lower_float: a float operation, or a constant, select, load or store
 * of a float (or of lanes, which move the same way). */
static bool float_node(const L *x, const g_nodeinfo *ni) {
    switch ((g_op)ni->op) {
    case G_CONST:
    case G_SELECT:
    case G_LOAD: return in_xmm((g_ty)ni->ty);
    case G_STORE: return in_xmm(ty_of(x, g_mod_arg(x->g, ni, 1)));
    case G_FADD:
    case G_FSUB:
    case G_FMUL:
    case G_FDIV:
    case G_FMIN:
    case G_FMAX:
    case G_FSQRT:
    case G_FNEG:
    case G_FABS:
    case G_FCMP:
    case G_FCVT_S:
    case G_FCVT_U:
    case G_ITOF_S:
    case G_ITOF_U:
    case G_FEXT:
    case G_FTRUNC:
    case G_BITCAST: return true;
    default: return false;
    }
}

/* fmin and fmax are G-IR's as the machine has them: NaN from a NaN, -0 below +0. */
static bool lower_float(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty, from = ni->nargs ? ty_of(x, g_mod_arg(x->g, ni, 0)) : G_TY_ST;
    uint32_t res = ni->res, a = M_NONE, b = M_NONE;
    if (from != G_TY_ST && op != G_LOAD && op != G_STORE && op != G_SELECT) a = arg(x, ni, 0, n);
    if (ni->nargs > 1 && ty_of(x, g_mod_arg(x->g, ni, 1)) != G_TY_ST) b = arg(x, ni, 1, n);
    if (failed(x)) return false;
    unsigned w = bytes_of(t) > 0 ? (unsigned)bytes_of(t) : 0;
    switch (op) {
    case G_CONST: bind(x, res, fconst(x, w, g_mod_const(x->g, ni->aux)->lo)); break;
    case G_FADD: bind(x, res, fbin(x, T_A64_FADD, w, a, b)); break;
    case G_FSUB: bind(x, res, fbin(x, T_A64_FSUB, w, a, b)); break;
    case G_FMUL: bind(x, res, fbin(x, T_A64_FMUL, w, a, b)); break;
    case G_FDIV: bind(x, res, fbin(x, T_A64_FDIV, w, a, b)); break;
    case G_FMIN: bind(x, res, fbin(x, T_A64_FMIN, w, a, b)); break;
    case G_FMAX: bind(x, res, fbin(x, T_A64_FMAX, w, a, b)); break;
    case G_FSQRT: bind(x, res, fun(x, T_A64_FSQRT, w, a)); break;
    case G_FNEG: bind(x, res, fun(x, T_A64_FNEG, w, a)); break;
    case G_FABS: bind(x, res, fun(x, T_A64_FABS, w, a)); break;
    case G_FEXT:
    case G_FTRUNC: bind(x, res, fun(x, T_A64_FCVT, w, a)); break;
    case G_FCMP: {
        unsigned cc2, cc = fcmp_cc(ni->sub, &cc2);
        uint32_t fl = fflags(x, (unsigned)bytes_of(from), a, b), r = flag_bit(x, cc, fl);
        if (cc2 != A_NCC) r = two(x, T_A64_ORR, 4, r, flag_bit(x, cc2, fl), 1);
        bind(x, res, r);
        break;
    }
    case G_SELECT: {
        uint32_t c = arg(x, ni, 2, n); /* a ? b : c */
        if (w == 16) { /* a mask of the condition */
            uint32_t m = newreg(x, 16, M_RC_FLOAT);
            E(x, DUP_D, 16, 0, D(m), U(sx(x, arg(x, ni, 0, n), G_TY_I1, 8)));
            bind(x, res, vsel(x, m, b, c));
            break;
        }
        uint32_t fl, r = newreg(x, w, M_RC_FLOAT);
        unsigned cc = cond(x, g_mod_arg(x->g, ni, 0), n, &fl);
        E(x, FCSEL, w, cc, D(r), U(b), U(c), m_flags_use(fl));
        bind(x, res, r);
        break;
    }
    case G_FCVT_S:
    case G_FCVT_U: bind(x, res, lower_fcvt(x, n, a, (unsigned)bytes_of(from), t, op == G_FCVT_S, (ni->flags & G_NF_NT) != 0)); break;
    case G_ITOF_S:
    case G_ITOF_U: bind(x, res, lower_itof(x, a, from, w, op == G_ITOF_S)); break;
    case G_BITCAST: {
        uint32_t r = newreg(x, w, in_xmm(t) ? M_RC_FLOAT : M_RC_INT);
        emit(x, in_xmm(t) ? T_A64_FMOVGX : T_A64_FMOVXG, w, 0, (const m_opnd[]){D(r), U(a)}, 2);
        bind(x, res, r);
        break;
    }
    case G_LOAD: {
        uint32_t r = newreg(x, w, M_RC_FLOAT);
        E(x, FMOV, w, 0, D(r), addr(x, g_mod_arg(x->g, ni, 0), w, n));
        bind(x, res, r);
        break;
    }
    case G_STORE: put(x, addr(x, g_mod_arg(x->g, ni, 0), (unsigned)bytes_of(ty_of(x, g_mod_arg(x->g, ni, 1))), n), b); break;
    default: return refuse(x, n, "the lowering has no case for a float operation it says it lowers (a bug)");
    }
    return !failed(x);
}

/* ---- 128-bit integers --------------------------------------------------------------------- */
/* Two 8-byte halves. A shift's count is taken modulo 128: the machine takes its low 6 bits for
 * each half, and bit 6 moves a half across. */

/* a op b with the carry from fin; the flags into fout. */
static uint32_t carry_op(L *x, unsigned op, uint32_t a, uint32_t b, uint32_t fin, uint32_t *fout) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    *fout = newreg(x, 0, M_RC_FLAGS);
    emit(x, op, 8, 0, (const m_opnd[]){D(r), U(a), U(b), m_flags_use(fin), m_flags_def(*fout)}, 5);
    return r;
}
static uint32_t flag_op(L *x, unsigned op, uint32_t a, uint32_t b, uint32_t *fout) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    *fout = newreg(x, 0, M_RC_FLAGS);
    emit(x, op, 8, 0, (const m_opnd[]){D(r), U(a), U(b), m_flags_def(*fout)}, 4);
    return r;
}

/* cc ? a : b at 8 bytes, from flags fl. */
static uint32_t pick8(L *x, unsigned cc, uint32_t fl, uint32_t a, uint32_t b) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    E(x, CSEL, 8, cc, D(r), U(a), U(b), m_flags_use(fl));
    return r;
}

/* The flags of bit 6 of a shift's count: ne when it is set. */
static uint32_t bit6(L *x, uint32_t c) {
    uint32_t fl = newreg(x, 0, M_RC_FLAGS);
    E(x, TST, 8, 0, U(c), m_imm(64), m_flags_def(fl));
    return fl;
}

/* The high half of (hi, lo) << c, and the low half of (hi, lo) >> c, for c modulo 64: the other
 * half goes one place first, so that a count of 0 brings nothing across. */
static uint32_t up_across(L *x, uint32_t hi, uint32_t lo, uint32_t c, uint32_t notc) {
    uint32_t h = two(x, T_A64_LSL, 8, hi, c, 8), l = two_k(x, T_A64_LSR, 8, lo, 1, 8);
    l = two(x, T_A64_LSR, 8, l, notc, 8);
    return two(x, T_A64_ORR, 8, h, l, 8);
}
static uint32_t down_across(L *x, uint32_t hi, uint32_t lo, uint32_t c, uint32_t notc) {
    uint32_t l = two(x, T_A64_LSR, 8, lo, c, 8), h = two_k(x, T_A64_LSL, 8, hi, 1, 8);
    h = two(x, T_A64_LSL, 8, h, notc, 8);
    return two(x, T_A64_ORR, 8, l, h, 8);
}

/* (*lo, *hi) shifted by c: up, or down with the bits of fill (0, or all of the sign) coming in. */
static void shl128(L *x, uint32_t *lo, uint32_t *hi, uint32_t c) {
    uint32_t notc = one(x, T_A64_MVN, 8, c, 8), h = up_across(x, *hi, *lo, c, notc), l = two(x, T_A64_LSL, 8, *lo, c, 8);
    uint32_t zero = kreg(x, 8, 0), fl = bit6(x, c);
    *hi = pick8(x, A_CC_NE, fl, l, h);
    *lo = pick8(x, A_CC_NE, fl, zero, l);
}
static void shr128(L *x, uint32_t *lo, uint32_t *hi, uint32_t c, bool sg) {
    uint32_t notc = one(x, T_A64_MVN, 8, c, 8), l = down_across(x, *hi, *lo, c, notc);
    uint32_t h = two(x, sg ? T_A64_ASR : T_A64_LSR, 8, *hi, c, 8), fill = sg ? two_k(x, T_A64_ASR, 8, *hi, 63, 8) : kreg(x, 8, 0);
    uint32_t fl = bit6(x, c);
    *lo = pick8(x, A_CC_NE, fl, h, l);
    *hi = pick8(x, A_CC_NE, fl, fill, h);
}

/* (lo, hi) - (bl, bh) */
static void sub128(L *x, uint32_t *lo, uint32_t *hi, uint32_t bl, uint32_t bh) {
    uint32_t f1, f2, l = flag_op(x, T_A64_SUBS, *lo, bl, &f1);
    *hi = carry_op(x, T_A64_SBCS, *hi, bh, f1, &f2);
    *lo = l;
}

/* (lo, hi) ^ s - s: the pair negated where s is all ones, kept where it is 0. */
static void neg_if(L *x, uint32_t *lo, uint32_t *hi, uint32_t s) {
    *lo = two(x, T_A64_EOR, 8, *lo, s, 8);
    *hi = two(x, T_A64_EOR, 8, *hi, s, 8);
    sub128(x, lo, hi, s, s);
}

/* Whether (al, ah) is (bl, bh), as 0 in one register. */
static uint32_t differ128(L *x, uint32_t al, uint32_t ah, uint32_t bl, uint32_t bh) {
    uint32_t l = two(x, T_A64_EOR, 8, al, bl, 8), h = two(x, T_A64_EOR, 8, ah, bh, 8);
    return two(x, T_A64_ORR, 8, l, h, 8);
}

/* New parameters of 8 bytes for block b. */
static void params8(L *x, uint32_t b, uint32_t *out, unsigned n) {
    for (unsigned k = 0; k < n; k++) {
        out[k] = newreg(x, 8, M_RC_INT);
        if (!failed(x)) ok(x, m_block_param(x->m, x->f, b, out[k]));
    }
}

static void go(L *x, uint32_t b, const uint32_t *v, uint32_t n) {
    m_opnd to = to_block(x, b, v, n);
    emit(x, T_A64_B, 0, 0, &to, 1);
}
static void go_if(L *x, unsigned cc, uint32_t fl, uint32_t b) {
    E(x, BCC, 0, cc, m_blockop(b, M_NONE, 0), m_flags_use(fl));
}

/* Unsigned a / b and a % b at 128 bits, b not 0; q and r get (lo, hi). Both high halves 0: one
 * division. Else the quotient's high half is ah / bl when bh is 0 and 0 otherwise, the remainder
 * starts as ah % bl or as ah, below b either way, and 64 rounds bring in the low half's bits from
 * the top: r = 2r + bit, less b where that does not borrow. r never passes 128 bits: with bh 0 it
 * stays below 2^65, and else before round i it is at most the dividend's top 64 + i bits. */
static void udiv128(L *x, uint32_t al, uint32_t ah, uint32_t bl, uint32_t bh, uint32_t q[2], uint32_t r[2]) {
    uint32_t fast = newblock(x), slow = newblock(x), loop = newblock(x), again = newblock(x), out = newblock(x);
    uint32_t done = newblock(x), res[4], lp[5];
    params8(x, done, res, 4);
    params8(x, loop, lp, 5);
    if (failed(x)) return;
    uint32_t top = two(x, T_A64_ORR, 8, ah, bh, 8);
    go_if(x, A_CC_NE, cmp_k(x, 8, top, 0), slow);
    go(x, fast, nullptr, 0);
    x->b = fast;
    {
        uint32_t q0 = two(x, T_A64_UDIV, 8, al, bl, 8), r0 = newreg(x, 8, M_RC_INT), z = kreg(x, 8, 0);
        E(x, MSUB, 8, 0, D(r0), U(q0), U(bl), U(al));
        uint32_t z2 = kreg(x, 8, 0);
        go(x, done, (const uint32_t[]){q0, z, r0, z2}, 4);
    }
    x->b = slow;
    uint32_t q1; /* it dominates out */
    {
        uint32_t qh = two(x, T_A64_UDIV, 8, ah, bl, 8), rh = newreg(x, 8, M_RC_INT), z = kreg(x, 8, 0); /* by 0 it gives 0 */
        E(x, MSUB, 8, 0, D(rh), U(qh), U(bl), U(ah));
        uint32_t fl = cmp_k(x, 8, bh, 0);
        q1 = pick8(x, A_CC_EQ, fl, qh, z);
        uint32_t r0 = pick8(x, A_CC_EQ, fl, rh, ah), z1 = kreg(x, 8, 0), z2 = kreg(x, 8, 0), k = kreg(x, 8, 64);
        uint32_t a = one(x, T_A64_MOV, 8, al, 8);
        go(x, loop, (const uint32_t[]){r0, z1, a, z2, k}, 5);
    }
    x->b = loop; /* lp: remainder lo, hi, the dividend's bits left, quotient, rounds left */
    uint32_t f1, f2, f3, f4, f5;
    uint32_t a2 = flag_op(x, T_A64_ADDS, lp[2], lp[2], &f1);
    uint32_t rl = carry_op(x, T_A64_ADCS, lp[0], lp[0], f1, &f2), rh = carry_op(x, T_A64_ADCS, lp[1], lp[1], f2, &f3);
    uint32_t tl = flag_op(x, T_A64_SUBS, rl, bl, &f4), th = carry_op(x, T_A64_SBCS, rh, bh, f4, &f5);
    uint32_t nl = pick8(x, A_CC_HS, f5, tl, rl), nh = pick8(x, A_CC_HS, f5, th, rh), bit = newreg(x, 8, M_RC_INT);
    E(x, CSET, 8, A_CC_HS, D(bit), m_flags_use(f5));
    uint32_t nq = two(x, T_A64_ADD, 8, two(x, T_A64_ADD, 8, lp[3], lp[3], 8), bit, 8);
    uint32_t left = two_k(x, T_A64_SUB, 8, lp[4], 1, 8);
    go_if(x, A_CC_NE, cmp_k(x, 8, left, 0), again);
    go(x, out, nullptr, 0);
    x->b = again;
    go(x, loop, (const uint32_t[]){nl, nh, a2, nq, left}, 5);
    x->b = out;
    go(x, done, (const uint32_t[]){nq, q1, nl, nh}, 4);
    x->b = done;
    q[0] = res[0], q[1] = res[1], r[0] = res[2], r[1] = res[3];
}

/* The 256-bit product of a and b, unsigned, into w[0..4) from the low word up:
 * al bl + (al bh + ah bl) 2^64 + ah bh 2^128, summed by two chains of carries. */
static void mul256(L *x, uint32_t al, uint32_t ah, uint32_t bl, uint32_t bh, uint32_t w[4]) {
    uint32_t p[4][2]; /* al bl, al bh, ah bl, ah bh: (low, high) */
    const uint32_t ms[4][2] = {{al, bl}, {al, bh}, {ah, bl}, {ah, bh}};
    for (unsigned k = 0; k < 4; k++) {
        p[k][0] = two(x, T_A64_MUL, 8, ms[k][0], ms[k][1], 8);
        p[k][1] = two(x, T_A64_UMULH, 8, ms[k][0], ms[k][1], 8);
    }
    uint32_t z = kreg(x, 8, 0), f;
    /* word 1 = p0h + p1l + p2l; word 2 = p1h + p3l + p2h; word 3 = p3h, each with the carries */
    uint32_t a1 = flag_op(x, T_A64_ADDS, p[0][1], p[1][0], &f);
    uint32_t a2 = carry_op(x, T_A64_ADCS, p[1][1], p[3][0], f, &f);
    uint32_t a3 = carry_op(x, T_A64_ADCS, p[3][1], z, f, &f);
    w[1] = flag_op(x, T_A64_ADDS, a1, p[2][0], &f);
    w[2] = carry_op(x, T_A64_ADCS, a2, p[2][1], f, &f);
    w[3] = carry_op(x, T_A64_ADCS, a3, z, f, &f);
    w[0] = p[0][0];
}

/* fcvt of float a (w bytes) to an i128, toward zero. Below 2^63 in magnitude the 64-bit
 * conversion, sign-extended; from there on a is a whole number: its mantissa shifted left by its
 * exponent less the mantissa's bits (11 to 75 at f64, 40 to 104 at f32), negated when a is. Both
 * are made, and the exponent picks. */
static void lower_fcvt128(L *x, uint32_t n, uint32_t a, unsigned w, bool sg, bool nt, uint32_t *lo, uint32_t *hi) {
    if (!nt) fcvt_checks(x, n, a, w, 128, sg);
    unsigned mb = w == 4 ? 23 : 52, bias = w == 4 ? 127 : 1023, ew = w == 4 ? 0xff : 0x7ff;
    uint32_t sl = one(x, w == 4 ? T_A64_FCVTZS_S : T_A64_FCVTZS_D, 8, a, 8), sh = two_k(x, T_A64_ASR, 8, sl, 63, 8);
    uint32_t bits = one(x, T_A64_FMOVXG, w, a, 8); /* at 4 bytes it clears the top half */
    uint32_t e = two_k(x, T_A64_LSR, 8, bits, mb, 8);
    e = two_k(x, T_A64_AND, 8, e, ew, 8);
    uint32_t mant = two_k(x, T_A64_AND, 8, bits, (1ull << mb) - 1, 8);
    mant = two_k(x, T_A64_ORR, 8, mant, 1ull << mb, 8);
    uint32_t c = two_k(x, T_A64_SUB, 8, e, bias + mb, 8), bl = mant, bh = kreg(x, 8, 0);
    shl128(x, &bl, &bh, c);
    if (sg) { /* the sign: the float's top bit, as all ones or zeros */
        uint32_t s = two_k(x, T_A64_LSL, 8, bits, 64 - 8 * w, 8);
        neg_if(x, &bl, &bh, two_k(x, T_A64_ASR, 8, s, 63, 8));
    }
    uint32_t fl = cmp_k(x, 8, e, bias + 63);
    *lo = pick8(x, A_CC_LO, fl, sl, bl);
    *hi = pick8(x, A_CC_LO, fl, sh, bh);
}

/* itof of the i128 (lo, hi) to a w-byte float. A value that fits 64 signed bits converts as such.
 * Else its magnitude m, 2^63 or more, goes down by c = 65 - clz(its high half) to 63 bits, the
 * bits lost kept as a low bit set, is converted (the one rounding, 10 bits or more past any
 * mantissa) and multiplied by 2^c exactly (an f32 past its range becomes infinity, as rounding
 * says); then the sign. Both are made, and one is picked. */
static uint32_t lower_itof128(L *x, uint32_t lo, uint32_t hi, unsigned w, bool sg) {
    unsigned cvt = w == 4 ? T_A64_SCVTF_S : T_A64_SCVTF_D, mb = w == 4 ? 23 : 52, bias = w == 4 ? 127 : 1023;
    uint32_t direct = newreg(x, w, M_RC_FLOAT);
    emit(x, cvt, 8, 0, (const m_opnd[]){D(direct), U(lo)}, 2);
    uint32_t ml = lo, mh = hi, s = sg ? two_k(x, T_A64_ASR, 8, hi, 63, 8) : M_NONE;
    if (sg) neg_if(x, &ml, &mh, s);
    uint32_t lz = one(x, T_A64_CLZ, 8, mh, 8), c = two(x, T_A64_SUB, 8, kreg(x, 8, 65), lz, 8);
    uint32_t v = ml, vh = mh, kl = kreg(x, 8, ~0ull), kh = kreg(x, 8, ~0ull);
    shr128(x, &v, &vh, c, false);
    shl128(x, &kl, &kh, c); /* the bits that stay */
    uint32_t lostl = two(x, T_A64_AND, 8, ml, one(x, T_A64_MVN, 8, kl, 8), 8);
    uint32_t losth = two(x, T_A64_AND, 8, mh, one(x, T_A64_MVN, 8, kh, 8), 8), low = newreg(x, 8, M_RC_INT);
    uint32_t fs = cmp_k(x, 8, two(x, T_A64_ORR, 8, lostl, losth, 8), 0);
    E(x, CSET, 8, A_CC_NE, D(low), m_flags_use(fs));
    uint32_t f = newreg(x, w, M_RC_FLOAT), p2 = newreg(x, w, M_RC_FLOAT);
    emit(x, cvt, 8, 0, (const m_opnd[]){D(f), U(two(x, T_A64_ORR, 8, v, low, 8))}, 2);
    uint32_t e = two_k(x, T_A64_ADD, 8, c, bias, 8);
    E(x, FMOVGX, w, 0, D(p2), U(two_k(x, T_A64_LSL, 8, e, mb, 8)));
    uint32_t big = fbin(x, T_A64_FMUL, w, f, p2), r = newreg(x, w, M_RC_FLOAT);
    if (sg) {
        uint32_t minus = fun(x, T_A64_FNEG, w, big), fn = cmp_k(x, 8, s, 0), q = newreg(x, w, M_RC_FLOAT);
        E(x, FCSEL, w, A_CC_NE, D(q), U(minus), U(big), m_flags_use(fn));
        big = q;
    }
    /* it fits: hi is all of lo's sign, which is 0 when the value has none */
    uint32_t sign = two_k(x, sg ? T_A64_ASR : T_A64_LSR, 8, lo, 63, 8);
    uint32_t d = two(x, sg ? T_A64_EOR : T_A64_ORR, 8, hi, sign, 8);
    E(x, FCSEL, w, A_CC_EQ, D(r), U(direct), U(big), m_flags_use(cmp_k(x, 8, d, 0)));
    return r;
}

/* Whether ni takes or gives an i128 (a call aside). */
static bool wide_node(const L *x, const g_nodeinfo *ni) {
    if (ni->op == G_CALL || ni->op == G_CALLI) return false;
    if (is_wide((g_ty)ni->ty)) return true;
    for (uint32_t k = 0; k < ni->nargs; k++)
        if (is_wide(ty_of(x, g_mod_arg(x->g, ni, k)))) return true;
    return false;
}

static bool wide_div(L *x, uint32_t n, const g_nodeinfo *ni, uint32_t al, uint32_t ah, uint32_t bl, uint32_t bh) {
    g_op op = (g_op)ni->op;
    bool sg = op == G_DIV_S || op == G_REM_S, rem = op == G_REM_S || op == G_REM_U;
    if (!(ni->flags & G_NF_NT)) { /* the traps: a divisor of 0, and signed MIN / -1 */
        l_trap_when(x, A_CC_EQ, cmp_k(x, 8, two(x, T_A64_ORR, 8, bl, bh, 8), 0), G_NONE, n);
        if (sg) {
            uint32_t m1 = kreg(x, 8, ~0ull), t1 = two_k(x, T_A64_EOR, 8, ah, 1ull << 63, 8);
            t1 = two(x, T_A64_ORR, 8, al, t1, 8);
            uint32_t t2 = differ128(x, bl, bh, m1, m1);
            l_trap_when(x, A_CC_EQ, cmp_k(x, 8, two(x, T_A64_ORR, 8, t1, t2, 8), 0), G_NONE, n);
        }
    }
    if (failed(x)) return false;
    /* signed: divide the magnitudes; the quotient takes the sign of a ^ b, the remainder a's */
    uint32_t sa = M_NONE, sq = M_NONE, q[2], r[2];
    if (sg) {
        sa = two_k(x, T_A64_ASR, 8, ah, 63, 8);
        uint32_t sb = two_k(x, T_A64_ASR, 8, bh, 63, 8);
        sq = two(x, T_A64_EOR, 8, sa, sb, 8);
        neg_if(x, &al, &ah, sa);
        neg_if(x, &bl, &bh, sb);
    }
    udiv128(x, al, ah, bl, bh, q, r);
    if (failed(x)) return false;
    uint32_t *v = rem ? r : q;
    if (sg) neg_if(x, &v[0], &v[1], rem ? sa : sq);
    bind2(x, ni->res, v[0], v[1]);
    return !failed(x);
}

static bool lower_wide(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty;
    uint32_t res = ni->res, al = M_NONE, ah = M_NONE, bl = M_NONE, bh = M_NONE;
    g_ty a0 = ni->nargs ? ty_of(x, g_mod_arg(x->g, ni, 0)) : G_TY_ST, a1 = ni->nargs > 1 ? ty_of(x, g_mod_arg(x->g, ni, 1)) : G_TY_ST;
    if (is_wide(a0)) (void)l_pair(x, g_mod_arg(x->g, ni, 0), &al, &ah);
    else if (a0 != G_TY_ST) al = arg(x, ni, 0, n);
    if (is_wide(a1)) (void)l_pair(x, g_mod_arg(x->g, ni, 1), &bl, &bh);
    if (failed(x)) return false;
    switch (op) {
    case G_CONST: {
        const g_const *c = g_mod_const(x->g, ni->aux);
        uint32_t lo = kreg(x, 8, c->lo);
        bind2(x, res, lo, kreg(x, 8, c->hi));
        return !failed(x);
    }
    case G_ADD:
    case G_SUB:
    case G_ADDO_S:
    case G_ADDO_U:
    case G_SUBO_S:
    case G_SUBO_U: {
        bool sub = op == G_SUB || op == G_SUBO_S || op == G_SUBO_U;
        uint32_t f1, f2, lo = flag_op(x, sub ? T_A64_SUBS : T_A64_ADDS, al, bl, &f1);
        uint32_t hi = carry_op(x, sub ? T_A64_SBCS : T_A64_ADCS, ah, bh, f1, &f2);
        bind2(x, res, lo, hi);
        if (op != G_ADD && op != G_SUB)
            bind(x, res + 1, flag_bit(x, op == G_ADDO_S || op == G_SUBO_S ? A_CC_VS : sub ? A_CC_LO : A_CC_HS, f2));
        return !failed(x);
    }
    case G_AND:
    case G_OR:
    case G_XOR: {
        unsigned mop = op == G_AND ? T_A64_AND : op == G_OR ? T_A64_ORR : T_A64_EOR;
        uint32_t lo = two(x, mop, 8, al, bl, 8);
        bind2(x, res, lo, two(x, mop, 8, ah, bh, 8));
        return !failed(x);
    }
    case G_MUL: { /* al bl whole, and the low halves of the cross products */
        uint32_t lo = two(x, T_A64_MUL, 8, al, bl, 8), h0 = two(x, T_A64_UMULH, 8, al, bl, 8);
        uint32_t h1 = newreg(x, 8, M_RC_INT), h2 = newreg(x, 8, M_RC_INT);
        E(x, MADD, 8, 0, D(h1), U(al), U(bh), U(h0));
        E(x, MADD, 8, 0, D(h2), U(ah), U(bl), U(h1));
        bind2(x, res, lo, h2);
        return !failed(x);
    }
    case G_ICMP: {
        unsigned p = ni->sub;
        if (p <= G_ICMP_NE) {
            uint32_t fl = cmp_k(x, 8, differ128(x, al, ah, bl, bh), 0);
            bind(x, res, flag_bit(x, p == G_ICMP_EQ ? A_CC_EQ : A_CC_NE, fl));
            return !failed(x);
        }
        /* the flags of the whole subtraction say lt, ge, lo and hs; le, gt, ls and hi swap */
        static const unsigned ccs[] = {0, 0, A_CC_LT, A_CC_GE, A_CC_LT, A_CC_GE, A_CC_LO, A_CC_HS, A_CC_LO, A_CC_HS};
        bool swap = p == G_ICMP_SLE || p == G_ICMP_SGT || p == G_ICMP_ULE || p == G_ICMP_UGT;
        uint32_t f1 = cmp(x, 8, swap ? bl : al, swap ? al : bl), f2;
        (void)carry_op(x, T_A64_SBCS, swap ? bh : ah, swap ? ah : bh, f1, &f2);
        bind(x, res, flag_bit(x, ccs[p], f2));
        return !failed(x);
    }
    case G_SELECT: {
        uint32_t el, eh;
        if (!l_pair(x, g_mod_arg(x->g, ni, 2), &el, &eh)) return false;
        uint32_t fl = cmp_k(x, 4, al, 0), lo = pick8(x, A_CC_NE, fl, bl, el);
        bind2(x, res, lo, pick8(x, A_CC_NE, fl, bh, eh));
        return !failed(x);
    }
    case G_ZEXT: {
        uint32_t lo = one(x, T_A64_MOV, 8, al, 8);
        bind2(x, res, lo, kreg(x, 8, 0));
        return !failed(x);
    }
    case G_SEXT: {
        uint32_t lo = a0 == G_TY_I64 ? one(x, T_A64_MOV, 8, al, 8) : sx(x, al, a0, 8);
        bind2(x, res, lo, two_k(x, T_A64_ASR, 8, lo, 63, 8));
        return !failed(x);
    }
    case G_TRUNC: bind(x, res, opw(t) == 8 || t == G_TY_I32 ? as_type(x, al, t) : narrow(x, al, t)); return !failed(x);
    case G_SHL: shl128(x, &al, &ah, bl); bind2(x, res, al, ah); return !failed(x);
    case G_SHR_S:
    case G_SHR_U: shr128(x, &al, &ah, bl, op == G_SHR_S); bind2(x, res, al, ah); return !failed(x);
    case G_ROTL: { /* bit 6 of the count swaps the halves, its low 6 bits turn both */
        uint32_t fl = bit6(x, bl), l = pick8(x, A_CC_NE, fl, ah, al), h = pick8(x, A_CC_NE, fl, al, ah);
        uint32_t notc = one(x, T_A64_MVN, 8, bl, 8), hi = up_across(x, h, l, bl, notc);
        bind2(x, res, up_across(x, l, h, bl, notc), hi);
        return !failed(x);
    }
    case G_POPCNT: {
        uint32_t l = pop64(x, al), h = pop64(x, ah);
        l = two(x, T_A64_ADD, 8, l, h, 8);
        bind2(x, res, l, kreg(x, 8, 0));
        return !failed(x);
    }
    case G_CLZ:
    case G_CTZ: { /* the count of the half that decides, or 64 and the other's */
        bool ctz = op == G_CTZ;
        uint32_t f = ctz ? one(x, T_A64_RBIT, 8, al, 8) : ah, s = ctz ? one(x, T_A64_RBIT, 8, ah, 8) : al;
        uint32_t c1 = one(x, T_A64_CLZ, 8, f, 8), c2 = one(x, T_A64_CLZ, 8, s, 8);
        c2 = two_k(x, T_A64_ADD, 8, c2, 64, 8);
        uint32_t lo = pick8(x, A_CC_EQ, cmp_k(x, 8, f, 0), c2, c1);
        bind2(x, res, lo, kreg(x, 8, 0));
        return !failed(x);
    }
    case G_BSWAP: {
        uint32_t lo = one(x, T_A64_REV, 8, ah, 8);
        bind2(x, res, lo, one(x, T_A64_REV, 8, al, 8));
        return !failed(x);
    }
    case G_LOAD: {
        uint32_t lo = newreg(x, 8, M_RC_INT), hi = newreg(x, 8, M_RC_INT);
        E(x, MOV, 8, 0, D(lo), mem_at(x, al, M_NONE, M_NONE, 0));
        E(x, MOV, 8, 0, D(hi), mem_at(x, al, M_NONE, M_NONE, 8));
        bind2(x, res, lo, hi);
        return !failed(x);
    }
    case G_STORE:
        E(x, MOV, 8, 0, mem_at(x, al, M_NONE, M_NONE, 0), U(bl));
        E(x, MOV, 8, 0, mem_at(x, al, M_NONE, M_NONE, 8), U(bh));
        return !failed(x);
    case G_MULHI_S:
    case G_MULHI_U:
    case G_MULO_S:
    case G_MULO_U: { /* the unsigned product; signed, its high half less b where a < 0 and a where b < 0 */
        bool sg = op == G_MULHI_S || op == G_MULO_S;
        uint32_t w[4];
        mul256(x, al, ah, bl, bh, w);
        if (sg) {
            uint32_t sa = two_k(x, T_A64_ASR, 8, ah, 63, 8), sb = two_k(x, T_A64_ASR, 8, bh, 63, 8);
            uint32_t t1l = two(x, T_A64_AND, 8, bl, sa, 8), t1h = two(x, T_A64_AND, 8, bh, sa, 8);
            uint32_t t2l = two(x, T_A64_AND, 8, al, sb, 8), t2h = two(x, T_A64_AND, 8, ah, sb, 8);
            sub128(x, &w[2], &w[3], t1l, t1h);
            sub128(x, &w[2], &w[3], t2l, t2h);
        }
        if (op == G_MULHI_S || op == G_MULHI_U) {
            bind2(x, res, w[2], w[3]);
            return !failed(x);
        }
        /* overflow: the high half is not what the low half extends to */
        uint32_t e = sg ? two_k(x, T_A64_ASR, 8, w[1], 63, 8) : kreg(x, 8, 0);
        uint32_t fl = cmp_k(x, 8, differ128(x, w[2], w[3], e, e), 0);
        bind2(x, res, w[0], w[1]);
        bind(x, res + 1, flag_bit(x, A_CC_NE, fl));
        return !failed(x);
    }
    case G_DIV_S:
    case G_DIV_U:
    case G_REM_S:
    case G_REM_U: return wide_div(x, n, ni, al, ah, bl, bh);
    case G_FCVT_S:
    case G_FCVT_U: {
        uint32_t lo, hi;
        lower_fcvt128(x, n, al, (unsigned)bytes_of(a0), op == G_FCVT_S, (ni->flags & G_NF_NT) != 0, &lo, &hi);
        bind2(x, res, lo, hi);
        return !failed(x);
    }
    case G_ITOF_S:
    case G_ITOF_U: bind(x, res, lower_itof128(x, al, ah, (unsigned)bytes_of(t), op == G_ITOF_S)); return !failed(x);
    case G_FACT:
    case G_READABLE: return true; /* nothing to run */
    default: return refuse(x, n, "the lowering has no case for an i128 operation it says it lowers (a bug)");
    }
}

/* ---- lanes -------------------------------------------------------------------------------- */
/* Lanes live in one v register, lane 0 lowest, every bit defined. The rows for elements of 1, 2, 4
 * and 8 bytes stand in that order in the table. */

/* v with lane k of its elements of n bytes taken from general register r. */
static uint32_t ins(L *x, uint32_t v, unsigned n, unsigned k, uint32_t r) {
    uint32_t q = newreg(x, 16, M_RC_FLOAT);
    emit(x, T_A64_INS_B + (n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : 3), 16, 0, (const m_opnd[]){m_reuse(D(q), 1), U(v), U(r), m_imm(k)}, 4);
    return q;
}

/* Two general registers as one vector. */
static uint32_t join(L *x, uint32_t lo, uint32_t hi) {
    uint32_t v = newreg(x, 16, M_RC_FLOAT);
    E(x, FMOVGX, 8, 0, D(v), U(lo)); /* clears the top half */
    return ins(x, v, 8, 1, hi);
}

/* Lane k (of elements of n bytes) in a general register, zero-extended. */
static uint32_t lane_int(L *x, uint32_t v, unsigned n, unsigned k) {
    uint32_t r = newreg(x, n, M_RC_INT);
    emit(x, T_A64_UMOV_B + (n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : 3), n == 8 ? 8 : 4, 0, (const m_opnd[]){D(r), U(v), m_imm(k)}, 3);
    return r;
}

static uint32_t vcmp(L *x, unsigned op, uint32_t a, uint32_t b, bool swap, bool inverse) {
    uint32_t r = fbin(x, op, 16, swap ? b : a, swap ? a : b);
    return inverse ? fun(x, T_A64_VNOT, 16, r) : r;
}

static uint32_t vicmp(L *x, unsigned p, unsigned ix, uint32_t a, uint32_t b) {
    static const struct { uint8_t row; bool swap, inverse; } how[G_ICMP_COUNT] = { /* rows: eq gt ge hi hs, four each */
        [G_ICMP_EQ] = {0, false, false}, [G_ICMP_NE] = {0, false, true},   [G_ICMP_SGT] = {1, false, false}, [G_ICMP_SGE] = {2, false, false},
        [G_ICMP_SLT] = {1, true, false}, [G_ICMP_SLE] = {2, true, false},  [G_ICMP_UGT] = {3, false, false}, [G_ICMP_UGE] = {4, false, false},
        [G_ICMP_ULT] = {3, true, false}, [G_ICMP_ULE] = {4, true, false},
    };
    return vcmp(x, T_A64_CMEQ_B + 4u * how[p].row + ix, a, b, how[p].swap, how[p].inverse);
}

/* The machine's comparisons are false for a NaN: an unordered question is the opposite one denied. */
static uint32_t vfcmp(L *x, unsigned p, bool d, uint32_t a, uint32_t b) {
    unsigned eq = d ? T_A64_FCMEQ_D : T_A64_FCMEQ_S, gt = d ? T_A64_FCMGT_D : T_A64_FCMGT_S, ge = d ? T_A64_FCMGE_D : T_A64_FCMGE_S;
    switch (p) {
    case G_FCMP_OEQ: return vcmp(x, eq, a, b, false, false);
    case G_FCMP_UNE: return vcmp(x, eq, a, b, false, true);
    case G_FCMP_OGT: return vcmp(x, gt, a, b, false, false);
    case G_FCMP_ULE: return vcmp(x, gt, a, b, false, true);
    case G_FCMP_OGE: return vcmp(x, ge, a, b, false, false);
    case G_FCMP_ULT: return vcmp(x, ge, a, b, false, true);
    case G_FCMP_OLT: return vcmp(x, gt, a, b, true, false);
    case G_FCMP_UGE: return vcmp(x, gt, a, b, true, true);
    case G_FCMP_OLE: return vcmp(x, ge, a, b, true, false);
    case G_FCMP_UGT: return vcmp(x, ge, a, b, true, true);
    default: break;
    }
    /* two questions: a > b, or a >= b for ord and uno; and b > a */
    uint32_t u = fbin(x, p == G_FCMP_ONE || p == G_FCMP_UEQ ? gt : ge, 16, a, b), v = fbin(x, gt, 16, b, a);
    uint32_t r = fbin(x, T_A64_VORR, 16, u, v);
    return p == G_FCMP_ONE || p == G_FCMP_ORD ? r : fun(x, T_A64_VNOT, 16, r);
}

/* Whether ni is lowered by lower_lanes: its result or first argument is lanes, and it is not one
 * that moves them whole (load, store, select: lower_float; calls know them). */
static bool lane_node(const L *x, const g_nodeinfo *ni) {
    switch ((g_op)ni->op) {
    case G_CALL:
    case G_CALLI:
    case G_LOAD:
    case G_STORE:
    case G_SELECT: return false;
    default: break;
    }
    if (ni->nres == 1 && g_ty_is_lane((g_ty)ni->ty)) return true;
    return ni->nargs > 0 && g_ty_is_lane(ty_of(x, g_mod_arg(x->g, ni, 0)));
}

static bool lower_lanes(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty, at = ty_of(x, g_mod_arg(x->g, ni, 0));
    uint32_t res = ni->res, a = M_NONE, b = M_NONE, c = M_NONE, lo, hi, r;
    if (is_wide(at)) { /* a bitcast from i128 */
        if (!l_pair(x, g_mod_arg(x->g, ni, 0), &lo, &hi)) return false;
        bind(x, res, join(x, lo, hi));
        return !failed(x);
    }
    a = arg(x, ni, 0, n);
    if (ni->nargs > 1) b = arg(x, ni, 1, n);
    if (ni->nargs > 2) c = arg(x, ni, 2, n);
    if (failed(x)) return false;
    g_ty e = g_ty_elem(g_ty_is_lane(t) ? t : at);
    unsigned w = (unsigned)bytes_of(e), ix = w == 1 ? 0 : w == 2 ? 1 : w == 4 ? 2 : 3, k = ni->sub;
    bool d = w == 8;
    switch (op) {
    case G_BITCAST:
        if (is_wide(t)) {
            lo = lane_int(x, a, 8, 0);
            bind2(x, res, lo, lane_int(x, a, 8, 1));
            return !failed(x);
        }
        r = fun(x, T_A64_FMOV, 16, a);
        break;
    case G_ADD: r = fbin(x, T_A64_VADD_B + ix, 16, a, b); break;
    case G_SUB: r = fbin(x, T_A64_VSUB_B + ix, 16, a, b); break;
    case G_MUL:
        if (d) { /* the machine has none: each lane by itself */
            uint32_t a0 = lane_int(x, a, 8, 0), b0 = lane_int(x, b, 8, 0), a1 = lane_int(x, a, 8, 1), b1 = lane_int(x, b, 8, 1);
            lo = two(x, T_A64_MUL, 8, a0, b0, 8);
            r = join(x, lo, two(x, T_A64_MUL, 8, a1, b1, 8));
        } else {
            r = fbin(x, T_A64_VMUL_B + ix, 16, a, b);
        }
        break;
    case G_AND: r = fbin(x, T_A64_VAND, 16, a, b); break;
    case G_OR: r = fbin(x, T_A64_VORR, 16, a, b); break;
    case G_XOR: r = fbin(x, T_A64_VEOR, 16, a, b); break;
    case G_FADD: r = fbin(x, T_A64_VFADD_S + d, 16, a, b); break;
    case G_FSUB: r = fbin(x, T_A64_VFSUB_S + d, 16, a, b); break;
    case G_FMUL: r = fbin(x, T_A64_VFMUL_S + d, 16, a, b); break;
    case G_FDIV: r = fbin(x, T_A64_VFDIV_S + d, 16, a, b); break;
    case G_FMIN: r = fbin(x, T_A64_VFMIN_S + d, 16, a, b); break;
    case G_FMAX: r = fbin(x, T_A64_VFMAX_S + d, 16, a, b); break;
    case G_FSQRT: r = fun(x, T_A64_VFSQRT_S + d, 16, a); break;
    case G_FNEG: r = fun(x, T_A64_VFNEG_S + d, 16, a); break;
    case G_FABS: r = fun(x, T_A64_VFABS_S + d, 16, a); break;
    case G_VICMP: r = vicmp(x, ni->sub, ix, a, b); break;
    case G_VFCMP: r = vfcmp(x, ni->sub, d, a, b); break;
    case G_VSEL: r = vsel(x, a, b, c); break;
    case G_SHUFFLE: r = fbin(x, T_A64_TBL, 16, a, b); break; /* 0 for a number past 15, as G-IR has it */
    case G_SPLAT:
        r = newreg(x, 16, M_RC_FLOAT);
        if (in_xmm(e)) emit(x, d ? T_A64_DUPV_D : T_A64_DUPV_S, 16, 0, (const m_opnd[]){D(r), U(a), m_imm(0)}, 3);
        else emit(x, T_A64_DUP_B + ix, 16, 0, (const m_opnd[]){D(r), U(a)}, 2);
        break;
    case G_EXTRACT:
        if (!in_xmm(e)) {
            r = lane_int(x, a, w, k);
            break;
        }
        r = newreg(x, w, M_RC_FLOAT);
        emit(x, d ? T_A64_LANE_D : T_A64_LANE_S, 16, 0, (const m_opnd[]){D(r), U(a), m_imm(k)}, 3);
        break;
    case G_INSERT:
        if (!in_xmm(e)) {
            r = ins(x, a, w, k, b);
            break;
        }
        r = newreg(x, 16, M_RC_FLOAT);
        emit(x, d ? T_A64_INSV_D : T_A64_INSV_S, 16, 0, (const m_opnd[]){m_reuse(D(r), 1), U(a), U(b), m_imm(k)}, 4);
        break;
    default: return refuse(x, n, "the lowering has no case for an operation on lanes (a bug)");
    }
    bind(x, res, r);
    return !failed(x);
}

/* ---- atomics ------------------------------------------------------------------------------ */
/* C11's orders as the architecture's manual maps them: an acquire (and seq_cst) load is ldar, a
 * release (and seq_cst) store stlr, a relaxed one plain; a read-modify-write is a loop of ldxr, or
 * ldaxr to acquire, and stxr, or stlxr to release. seq_cst needs no more: ldar and ldaxr never pass
 * an stlr or stlxr before them. An acquire fence is dmb ishld, the others dmb ish. ARMv8.0 has no
 * single instruction for any of the loops. Narrow values stay zero-extended: ldar and ldxr clear
 * the bits above, and the expected value of a compare-and-swap is one. */
static bool lower_atomic(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_order o = op == G_ARMW ? g_rmw_sub_order(ni->sub) : (g_order)ni->sub;
    bool acq = o == G_ORDER_ACQUIRE || o == G_ORDER_ACQ_REL || o == G_ORDER_SEQ_CST;
    bool rel = o == G_ORDER_RELEASE || o == G_ORDER_ACQ_REL || o == G_ORDER_SEQ_CST;
    if (op == G_FENCE) {
        if (o != G_ORDER_RELAXED) emit(x, rel ? T_A64_DMB : T_A64_DMBLD, 0, 0, nullptr, 0);
        return !failed(x);
    }
    g_ty t = op == G_ALOAD ? ty_of(x, ni->res) : ty_of(x, g_mod_arg(x->g, ni, 1));
    unsigned w = (unsigned)bytes_of(t);
    if (w == 0 || w > 8 || t == G_TY_I1 || in_xmm(t)) return refuse(x, n, "an atomic of a type no atomic takes (a bug)");
    uint32_t p = arg(x, ni, 0, n), v = op == G_ALOAD ? M_NONE : arg(x, ni, 1, n);
    uint32_t nv = op == G_ACAS ? arg(x, ni, 2, n) : M_NONE;
    if (failed(x)) return false;
    if (op == G_ASTORE) {
        if (rel) E(x, STLR, w, 0, U(v), U(p));
        else E(x, MOV, w, 0, mem_at(x, p, M_NONE, M_NONE, 0), U(v));
        return !failed(x);
    }
    uint32_t old = newreg(x, w, M_RC_INT);
    m_opnd d = D(old), up = U(p), uv = U(v), how = m_imm((acq ? 1 : 0) | (rel ? 2 : 0));
    if (op == G_ALOAD) {
        if (acq) E(x, LDAR, w, 0, d, up);
        else E(x, MOV, w, 0, d, mem_at(x, p, M_NONE, M_NONE, 0));
        bind(x, ni->res, old);
        return !failed(x);
    }
    d.when = M_EARLY; /* written while the loop still reads the others */
    up.when = uv.when = M_LATE;
    if (op == G_ACAS) {
        m_opnd un = U(nv);
        un.when = M_LATE;
        uint32_t fl = newreg(x, 0, M_RC_FLAGS);
        E(x, CAS, w, 0, d, up, uv, un, how, m_flags_def(fl));
        bind(x, ni->res, old);
        bind(x, ni->res + 1, flag_bit(x, A_CC_EQ, fl));
        return !failed(x);
    }
    static const uint16_t rows[G_RMW_COUNT] = {
        [G_RMW_ADD] = T_A64_RMW_ADD, [G_RMW_SUB] = T_A64_RMW_SUB, [G_RMW_AND] = T_A64_RMW_AND,
        [G_RMW_OR] = T_A64_RMW_OR,   [G_RMW_XOR] = T_A64_RMW_XOR, [G_RMW_XCHG] = T_A64_RMW_XCHG,
    };
    emit(x, rows[g_rmw_sub_op(ni->sub)], w, 0, (const m_opnd[]){d, up, uv, how}, 4);
    bind(x, ni->res, old);
    return !failed(x);
}

/* ---- a node -------------------------------------------------------------------------------- */

static bool lower_plain(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty;
    uint32_t res = ni->res;
    if (g_op_subk((g_op)ni->op) == G_SUBK_ORDER || g_op_subk((g_op)ni->op) == G_SUBK_RMW) return lower_atomic(x, n, ni);
    if (lane_node(x, ni)) return lower_lanes(x, n, ni);
    if (wide_node(x, ni)) return lower_wide(x, n, ni);
    if (float_node(x, ni)) return lower_float(x, n, ni);
    unsigned nb = bytes_of(t) > 0 ? (unsigned)bytes_of(t) : 0, w = opw(t);
    uint32_t a = M_NONE, b = M_NONE;
    if (x->isel && lower_folded(x, n, ni)) return !failed(x);
    switch (op) { /* those that read their arguments themselves */
    case G_CALL:
    case G_CALLI:
    case G_FACT:
    case G_READABLE:
    case G_ICMP:
    case G_SELECT:
    case G_TRAPIF:
    case G_LOAD:
    case G_STORE:
    case G_ADDO_S:
    case G_ADDO_U:
    case G_SUBO_S:
    case G_SUBO_U:
    case G_MULO_S:
    case G_MULO_U: break;
    default:
        if (ni->nargs > 0 && ty_of(x, g_mod_arg(x->g, ni, 0)) != G_TY_ST) a = arg(x, ni, 0, n);
        if (ni->nargs > 1 && ty_of(x, g_mod_arg(x->g, ni, 1)) != G_TY_ST) b = arg(x, ni, 1, n);
        if (failed(x)) return false;
    }
    switch (op) {
    case G_CONST: {
        uint64_t v = g_mod_const(x->g, ni->aux)->lo;
        uint32_t r = newreg(x, nb, M_RC_INT);
        E(x, MOVI, w, 0, D(r), m_imm((int64_t)(nb == 8 ? v : v & ((1ull << bits_of(t)) - 1))));
        bind(x, res, r);
        return true;
    }
    case G_ADD: bind(x, res, narrow(x, two(x, T_A64_ADD, w, a, b, nb), t)); return true;
    case G_SUB: bind(x, res, narrow(x, two(x, T_A64_SUB, w, a, b, nb), t)); return true;
    case G_MUL: bind(x, res, narrow(x, two(x, T_A64_MUL, w, a, b, nb), t)); return true;
    case G_AND: bind(x, res, two(x, T_A64_AND, w, a, b, nb)); return true; /* these stay zero-extended */
    case G_OR: bind(x, res, two(x, T_A64_ORR, w, a, b, nb)); return true;
    case G_XOR: bind(x, res, two(x, T_A64_EOR, w, a, b, nb)); return true;
    case G_MULHI_S:
    case G_MULHI_U: {
        bool sg = op == G_MULHI_S;
        if (t == G_TY_I1) { /* the product of two 1-bit values fits in one bit, either way */
            uint32_t r = newreg(x, 1, M_RC_INT);
            E(x, MOVI, 4, 0, D(r), m_imm(0));
            bind(x, res, r);
        } else if (nb == 8) {
            bind(x, res, two(x, sg ? T_A64_SMULH : T_A64_UMULH, 8, a, b, 8));
        } else if (nb == 4) {
            bind(x, res, two_k(x, T_A64_LSR, 8, two(x, sg ? T_A64_SMULL : T_A64_UMULL, 8, a, b, 8), 32, 4));
        } else { /* the whole product fits in 32 bits */
            uint32_t sa = sg ? sx(x, a, t, 4) : a, sb = sg ? sx(x, b, t, 4) : b;
            bind(x, res, narrow(x, two_k(x, T_A64_LSR, 4, two(x, T_A64_MUL, 4, sa, sb, 4), 8 * nb, nb), t));
        }
        return true;
    }
    case G_DIV_S:
    case G_DIV_U:
    case G_REM_S:
    case G_REM_U: bind(x, res, lower_div(x, n, ni, a, b)); return true;
    case G_ADDO_S:
    case G_ADDO_U:
    case G_SUBO_S:
    case G_SUBO_U:
    case G_MULO_S:
    case G_MULO_U: {
        uint32_t v = M_NONE, o = lower_ovf(x, n, ni, &v);
        bind(x, res, v);
        bind(x, res + 1, o);
        return true;
    }
    case G_SHL:
    case G_SHR_S:
    case G_SHR_U:
    case G_ROTL: bind(x, res, lower_shift(x, op, t, a, b)); return true;
    case G_POPCNT: bind(x, res, as_type(x, pop64(x, a), t)); return true;
    case G_CTZ:
    case G_CLZ: { /* of 0 the machine gives 32 or 64 */
        unsigned bits = bits_of(t);
        if (op == G_CTZ) { /* a bit just above a narrow type: 0 counts as the width */
            if (bits < 32) a = two_k(x, T_A64_ORR, 4, a, 1ull << bits, 4);
            bind(x, res, one(x, T_A64_CLZ, w, one(x, T_A64_RBIT, w, a, w), nb));
        } else {
            uint32_t z = one(x, T_A64_CLZ, w, a, nb);
            bind(x, res, bits < 32 ? two_k(x, T_A64_SUB, 4, z, 32 - bits, nb) : z);
        }
        return !failed(x);
    }
    case G_BSWAP:
        if (nb == 1) bind(x, res, as_type(x, a, t)); /* one byte (or i1): itself */
        else if (nb == 2) bind(x, res, two_k(x, T_A64_LSR, 4, one(x, T_A64_REV, 4, a, 4), 16, 2));
        else bind(x, res, one(x, T_A64_REV, nb, a, nb));
        return true;
    case G_ICMP: {
        uint32_t fl;
        unsigned cc = icmp_flags(x, ni, n, &fl);
        bind(x, res, flag_bit(x, cc, fl));
        return true;
    }
    case G_SELECT: {
        uint32_t fl, p = arg(x, ni, 1, n), q = arg(x, ni, 2, n); /* before the flags */
        unsigned cc = cond(x, g_mod_arg(x->g, ni, 0), n, &fl);
        uint32_t r = newreg(x, nb, M_RC_INT);
        E(x, CSEL, w, cc, D(r), U(p), U(q), m_flags_use(fl));
        bind(x, res, r);
        return true;
    }
    case G_ZEXT: bind(x, res, as_type(x, a, t)); return true; /* already zero-extended */
    case G_TRUNC: bind(x, res, t == G_TY_I32 ? one(x, T_A64_MOV, 4, a, 4) : narrow(x, a, t)); return true;
    case G_SEXT: bind(x, res, narrow(x, sx(x, a, ty_of(x, g_mod_arg(x->g, ni, 0)), w), t)); return true;
    case G_FACT:
    case G_READABLE: return true; /* nothing to run */
    case G_TRAPIF: {
        uint32_t fl;
        unsigned cc = cond(x, g_mod_arg(x->g, ni, 0), n, &fl);
        l_trap_when(x, cc, fl, ni->aux, n);
        return true;
    }
    case G_LOAD: {
        unsigned size = (unsigned)bytes_of(ty_of(x, res));
        m_opnd mo = addr(x, g_mod_arg(x->g, ni, 0), size, n);
        uint32_t r = newreg(x, size, M_RC_INT);
        E(x, MOV, size, 0, D(r), mo); /* clears the bits above */
        bind(x, res, r);
        return true;
    }
    case G_STORE: {
        unsigned size = (unsigned)bytes_of(ty_of(x, g_mod_arg(x->g, ni, 1)));
        m_opnd mo = addr(x, g_mod_arg(x->g, ni, 0), size, n);
        E(x, MOV, size, 0, mo, U(arg(x, ni, 1, n)));
        return true;
    }
    case G_SLOT: { /* zero-filled each time its node runs */
        const g_const *c = g_mod_const(x->g, ni->aux);
        uint64_t size = (uint64_t)c->lo, align = (uint64_t)c->hi;
        if (size > INT32_MAX || align > (1u << 30)) return refuse(x, n, "a slot too large for this version");
        uint32_t k = M_NONE;
        if (!ok(x, m_slot_new(x->m, x->f, size, (uint32_t)align, &k))) return false;
        if (x->isel) x->slotk[res] = k;
        bool blank = !l_slot_overwritten(x->g, n, size);
        uint32_t r = !x->isel || x->lazy[res] != LZ_SLOT || (blank && size > 256) ? slot_at(x, k) : M_NONE;
        if (blank && size > 256) {
            uint32_t zero = kreg(x, 8, 0), len = kreg(x, 8, size);
            call_c3(x, x->memset_sym, (const uint32_t[]){r, zero, len});
        } else if (blank) {
            for (uint64_t off = 0; off < size;) {
                unsigned part = size - off >= 8 ? 8 : size - off >= 4 ? 4 : size - off >= 2 ? 2 : 1;
                E(x, STZ, part, 0, mem_at(x, M_NONE, M_NONE, k, (int32_t)off));
                off += part;
            }
        }
        bind(x, res, r);
        return true;
    }
    case G_PTRADD: bind(x, res, two(x, T_A64_ADD, 8, a, b, 8)); return true;
    case G_SYMADDR: bind(x, res, sym_at(x, ni->aux)); return true;
    case G_MEMCPY:
    case G_MEMSET: {
        uint32_t len = arg(x, ni, 2, n);
        call_c3(x, op == G_MEMCPY ? x->memcpy_sym : x->memset_sym, (const uint32_t[]){a, b, len});
        return true;
    }
    case G_NEWCTX: {
        const uint32_t size = arg(x, ni, 2, n), fn = arg(x, ni, 3, n), to = arg(x, ni, 4, n);
        call_c3(x, x->ctx_sym, (const uint32_t[]){a, b, size});
        call_c3(x, x->ctx_sym + 1, (const uint32_t[]){a, fn, to});
        return true;
    }
    case G_SWAPCTX: E(x, BL, 0, 0, m_symop(x->ctx_sym + 2), m_fixed(U(a), A_X0), m_fixed(U(b), A_X0 + 1)); return true;
    case G_CALL:
    case G_CALLI: {
        const g_syminfo *cs = op == G_CALL ? g_mod_sym(x->g, (g_sym){ni->aux}) : nullptr;
        bool c = cs ? cs->kind == G_SK_EXTERN || g_sym_is_cabi(cs) : (ni->flags & G_NF_CABI) != 0;
        return c ? lower_c_call(x, n, ni) : lower_call(x, n, ni, false);
    }
    default: return refuse(x, n, "the lowering has no case for an operation it says it lowers (a bug)");
    }
}

/* ---- functions --------------------------------------------------------------------------- */

static bool lower_func(L *x, uint32_t s) {
    const g_syminfo *si = g_mod_sym(x->g, (g_sym){s});
    const g_regioninfo *body = g_mod_rgn(x->g, (g_region){si->body});
    if (!ok(x, m_func_new(x->m, s, &x->f))) return false;
    x->b = x->f->entry;
    x->nctl = 0;
    if (g_sym_is_cabi(si)) return c_entry(x, si) && l_region(x, si->body) && !failed(x);
    m_opnd ops[2 * NARG], mo;
    uint32_t k = 0, npast = 0, at, r[2], past[MAX_PLACES], from[MAX_PLACES];
    g_ty pty[MAX_PLACES];
    seats st = {0, 0, 0};
    for (uint32_t i = 0; i < body->nparams; i++) {
        uint32_t p = body->params + i;
        g_ty t = ty_of(x, p);
        if (t == G_TY_ST) continue;
        unsigned np = parts_of(x, p, t, G_NONE, r);
        if (np == 0) return false;
        bool in_reg = seat(&st, t, &at);
        if (st.np > MAX_PLACES) return refuse(x, G_NONE, "more than 64 arguments past the registers (this version)");
        for (unsigned h = 0; h < np; h++) {
            if (in_reg) ops[k++] = m_fixed(m_def(r[h], M_C_ANY), at + h);
            else past[npast] = r[h], pty[npast] = t, from[npast++] = at + h;
        }
    }
    if (k) emit(x, M_OP_ARGS, 0, 0, ops, k);
    for (uint32_t j = 0; j < npast; j++) { /* from the area the caller filled, in order */
        if (!place(x, true, from[j], pty[j], G_NONE, &mo)) return false;
        get(x, past[j], mo);
    }
    return l_region(x, si->body) && !failed(x);
}

const l_lowering *l_a64_lowering(void) {
    static const l_lowering t = {
        .target = t_a64_target, .jump = T_A64_B, .branch = T_A64_BCC, .equal = A_CC_EQ,
        .mark_lazy = mark_lazy, .force = force, .func = lower_func, .plain = lower_plain, .cond = cond,
        .is_case = is_case, .ret = emit_return, .tailcall = tailcall, .trap = trap_body,
    };
    return &t;
}
