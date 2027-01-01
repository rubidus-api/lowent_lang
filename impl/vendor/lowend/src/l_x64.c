/* l_x64.c - lowering G-IR to x86-64 M-IR (see l_x64.h). */
#include "l_x64.h"
#include "l_x64_two.h"

#include "l_ctx.h"
#include "t_x64.h"

#include <string.h>

/* A calling convention: which registers arguments and results take, for calls between lowend's
 * functions and for C alike (what C does with structures apart). */
typedef struct {
    const unsigned *args, *args_pn, *res; /* the integer registers, in order; args_pn with preserve_none */
    unsigned nargs, nargs_pn, nfargs;     /* how many, and how many of xmm0 on */
    bool shared;     /* the k-th argument takes the k-th register of its class, whatever came before it */
    unsigned shadow; /* bytes a caller leaves free below the arguments on the stack, for every call */
    bool by_ref;     /* C takes a structure in one integer register when it has 1, 2, 4 or 8 bytes, whatever
                      * is in it; another one, and an i128, by the address of a copy the caller makes; and
                      * gives an i128 in xmm0 */
} conv;

static const conv sysv = {
    .args = (const unsigned[]){T_RDI, T_RSI, T_RDX, T_RCX, T_R8, T_R9}, .nargs = 6, .nfargs = 8,
    .args_pn = (const unsigned[]){T_RDI, T_RSI, T_RDX, T_RCX, T_R8, T_R9, T_R12, T_R13, T_R14, T_R15}, .nargs_pn = 10,
    .res = (const unsigned[]){T_RAX, T_RDX, T_RCX, T_RSI, T_RDI, T_R8},
};
static const conv win64 = {
    .args = (const unsigned[]){T_RCX, T_RDX, T_R8, T_R9}, .nargs = 4, .nfargs = 4,
    .args_pn = (const unsigned[]){T_RCX, T_RDX, T_R8, T_R9}, .nargs_pn = 4,
    .res = (const unsigned[]){T_RAX, T_RDX, T_RCX, T_R8, T_R9, T_R10},
    .shared = true, .shadow = 32, .by_ref = true,
};

/* SysV AMD64 §3.2.3 eightbyte classification for structs and unions. */
typedef enum { SYSV_NO_CLASS, SYSV_INT, SYSV_SSE, SYSV_MEM } sysv_cls;
typedef struct {
    bool mem;
    uint8_t n8;
    sysv_cls cls[2];
    uint8_t eb_size[2];
    uint8_t nint, nsse;
    uint64_t size;
    uint32_t align;
} sysv_info;

typedef l_ctx L;

/* In a C-ABI function with sret: how its struct is classified. */
static sysv_info *sret(L *x) { return x->abi; }
static const conv *cv(const L *x) { return x->t->abi; }

/* The registers a list of arguments, or of results, has taken so far. */
typedef struct {
    const unsigned *regs;
    unsigned maxi, maxf, ni, nf;
    bool shared;
} cursor;

/* Before a call: the area at the bottom of the frame that every call leaves its callee. */
static void leave_shadow(L *x) {
    if (cv(x)->shadow && x->out == M_NONE) ok(x, m_slot_args(x->m, x->f, M_SLOT_ARGS_OUT, cv(x)->shadow, &x->out));
}

static cursor args_from(const L *x, bool pn) {
    const conv *c = cv(x);
    return (cursor){.regs = pn ? c->args_pn : c->args, .maxi = pn ? c->nargs_pn : c->nargs, .maxf = c->nfargs, .shared = c->shared};
}
static cursor results_from(const L *x) { return (cursor){.regs = cv(x)->res, .maxi = 6, .maxf = 4}; }

/* Whether ni integers and nf floats more still go in registers, and the next register of a class. */
static bool fits(const cursor *c, unsigned ni, unsigned nf) {
    if (c->shared) return c->ni + c->nf + ni + nf <= c->maxi;
    return (ni == 0 || c->ni + ni <= c->maxi) && (nf == 0 || c->nf + nf <= c->maxf);
}
static unsigned take(cursor *c, bool fl) {
    unsigned at = c->shared ? c->ni + c->nf : fl ? c->nf : c->ni;
    if (fl) c->nf++;
    else c->ni++;
    return fl ? T_XMM0 + at : c->regs[at];
}

/* ---- small helpers --------------------------------------------------------------------- */

/* The shared parts, by short names. */
static bool pair(L *x, uint32_t v, uint32_t *lo, uint32_t *hi) { return l_pair(x, v, lo, hi); }
static uint32_t reg(L *x, uint32_t v, uint32_t node) { return l_reg(x, v, node); }
static void trap_when(L *x, unsigned cc, uint32_t fl, uint32_t trap, uint32_t node) { l_trap_when(x, cc, fl, trap, node); }

static void widen(L *x, uint32_t wide, uint32_t raw, g_ty t);
#define E(x, op, w, cc, ...)                                                                \
    emit(x, T_X64_##op, w, cc, (const m_opnd[]){__VA_ARGS__}, sizeof((const m_opnd[]){__VA_ARGS__}) / sizeof(m_opnd))
#define U(r) m_use(r, M_C_REG)
#define D(r) m_def(r, M_C_REG)
#define DT(r) m_reuse(m_def(r, M_C_REG), 1) /* a two-address def */

/* A constant into a fresh register. */
static uint32_t constant(L *x, g_ty t, uint64_t v) {
    unsigned n = (unsigned)bytes_of(t);
    uint32_t r = newreg(x, n, M_RC_INT);
    if (n < 8) {
        uint64_t m = n == 1 && t == G_TY_I1 ? 1 : (1ull << (8 * n)) - 1;
        v &= m;
        E(x, MOV, 4, 0, D(r), m_imm((int64_t)(int32_t)(uint32_t)v));
    } else if ((int64_t)v >= INT32_MIN && (int64_t)v <= INT32_MAX) {
        E(x, MOV, 8, 0, D(r), m_imm((int64_t)v));
    } else {
        E(x, MOVABS, 8, 0, D(r), m_imm((int64_t)v));
    }
    return r;
}

/* Clears the bits above type t of r, which an operation at 32 bits may have set. */
static uint32_t narrow(L *x, uint32_t r, g_ty t) {
    uint32_t q;
    switch (t) {
    case G_TY_I1:
        q = newreg(x, 1, M_RC_INT);
        E(x, AND, 4, 0, DT(q), U(r), m_imm(1));
        return q;
    case G_TY_I8:
        q = newreg(x, 1, M_RC_INT);
        E(x, MOVZB, 4, 0, D(q), U(r));
        return q;
    case G_TY_I16:
        q = newreg(x, 2, M_RC_INT);
        E(x, MOVZW, 4, 0, D(q), U(r));
        return q;
    default: return r;
    }
}

/* A w-byte register holding v. */
static uint32_t kreg(L *x, unsigned w, uint64_t v) {
    uint32_t r = newreg(x, w, M_RC_INT);
    if (w == 4) E(x, MOV, 4, 0, D(r), m_imm((int64_t)(int32_t)(uint32_t)v));
    else if ((int64_t)v >= INT32_MIN && (int64_t)v <= INT32_MAX) E(x, MOV, 8, 0, D(r), m_imm((int64_t)v));
    else E(x, MOVABS, 8, 0, D(r), m_imm((int64_t)v));
    return r;
}

/* r, a value of type t, sign-extended to w bytes (4 or 8). */
static uint32_t sx(L *x, uint32_t r, g_ty t, unsigned w) {
    uint32_t q = newreg(x, w, M_RC_INT);
    switch (t) {
    case G_TY_I1: E(x, NEG, w, 0, DT(q), U(r)); break; /* 0 or 1 -> 0 or -1 */
    case G_TY_I8: E(x, MOVSB, w, 0, D(q), U(r)); break;
    case G_TY_I16: E(x, MOVSW, w, 0, D(q), U(r)); break;
    case G_TY_I32:
        if (w == 8) E(x, MOVSL, 8, 0, D(q), U(r));
        else E(x, MOV, 4, 0, D(q), U(r));
        break;
    default: E(x, MOV, 8, 0, D(q), U(r)); break;
    }
    return q;
}

/* A copy of r in a register as wide as type t (r holds a value of t, zero-extended). */
static uint32_t as_type(L *x, uint32_t r, g_ty t) {
    uint32_t q = newreg(x, (unsigned)bytes_of(t), M_RC_INT);
    E(x, MOV, opw(t), 0, D(q), U(r));
    return q;
}

/* 0 or 1 from condition cc of flags value fl. */
static uint32_t flag_bit(L *x, unsigned cc, uint32_t fl) {
    uint32_t s = newreg(x, 1, M_RC_INT), r = newreg(x, 1, M_RC_INT);
    E(x, SETCC, 1, cc, D(s), m_flags_use(fl));
    E(x, MOVZB, 4, 0, D(r), U(s));
    return r;
}

/* An instruction op at width w taking (a, b) into a fresh register, setting flags value fl. */
static uint32_t two_fl(L *x, unsigned op, unsigned w, uint32_t a, uint32_t b, unsigned rw, uint32_t fl) {
    uint32_t r = newreg(x, rw, M_RC_INT);
    if (!failed(x))
        ok(x, m_emit(x->m, x->f, x->b, op, w, 0, (const m_opnd[]){DT(r), U(a), U(b), m_flags_def(fl)}, 4, x->loc, nullptr));
    return r;
}

/* An instruction op at width w on a and an immediate, into a fresh register. */
static uint32_t two_imm(L *x, unsigned op, unsigned w, uint32_t a, int64_t k) {
    uint32_t r = newreg(x, w, M_RC_INT);
    if (!failed(x))
        ok(x, m_emit(x->m, x->f, x->b, op, w, 0, (const m_opnd[]){DT(r), U(a), m_imm(k)}, 3, x->loc, nullptr));
    return r;
}

/* ---- folding into users (isel) ----------------------------------------------------------- */

/* A constant of 16 bytes: lanes 0 - 7 of a byte in lo. */
typedef struct {
    uint64_t lo, hi;
} lane_k;

/* Whether v is lanes made from an i128 constant: *k its bits. */
static bool lane_const(const L *x, uint32_t v, lane_k *k) {
    const g_nodeinfo *d = def_of(x, v);
    if (!d || d->op != G_BITCAST || !g_ty_is_lane((g_ty)d->ty)) return false;
    const g_nodeinfo *c = def_of(x, g_mod_arg(x->g, d, 0));
    if (!c || c->op != G_CONST) return false;
    const g_const *w = g_mod_const(x->g, c->aux);
    *k = (lane_k){w->lo, w->hi};
    return true;
}

/* Which of the two traps of a division by v can fire at all: at -O1 a constant v decides both. */
static void div_traps(const L *x, uint32_t v, bool *zero, bool *minus1) {
    *zero = *minus1 = true;
    const g_nodeinfo *d = x->isel ? def_of(x, v) : nullptr;
    if (!d || d->op != G_CONST) return;
    const g_const *c = g_mod_const(x->g, d->aux);
    unsigned w = bits_of(ty_of(x, v));
    uint64_t ones = w < 64 ? (1ull << w) - 1 : ~0ull, hi = w > 64 ? c->hi : 0;
    *zero = (c->lo & ones) == 0 && hi == 0;
    *minus1 = (c->lo & ones) == ones && (w <= 64 || hi == ~0ull);
}

/* Whether v is a constant an instruction can hold; *k gets it zero-extended from its type
 * (sign-extended when it is 8 bytes). */
static bool kval(const L *x, uint32_t v, int64_t *k) {
    if (!x->isel || x->lazy[v] != LZ_CONST) return false;
    uint64_t c = g_mod_const(x->g, def_of(x, v)->aux)->lo;
    unsigned bits = bits_of(ty_of(x, v));
    *k = (int64_t)(bits == 64 ? c : c & ((1ull << bits) - 1));
    return true;
}

/* The immediate of k (from kval) for an instruction at w bytes: its low bytes, sign-extended. */
static int64_t imm_at(int64_t k, unsigned w) {
    return w == 1 ? (int8_t)(uint8_t)k : w == 2 ? (int16_t)(uint16_t)k : w == 4 ? (int32_t)(uint32_t)k : k;
}

/* Arguments of a node with one constant: true with the other value and the constant. */
static bool with_k(const L *x, const g_nodeinfo *d, bool commutes, uint32_t *v, int64_t *k) {
    uint32_t a = g_mod_arg(x->g, d, 0), b = g_mod_arg(x->g, d, 1);
    if (kval(x, b, k)) return *v = a, true;
    if (commutes && kval(x, a, k)) return *v = b, true;
    return false;
}

/* Whether d can stand inside an address's offset: *v shifted by *sh, plus *disp. */
static bool offset_part(const L *x, const g_nodeinfo *d, uint32_t *v, unsigned *sh, int64_t *disp) {
    int64_t k;
    *sh = 0;
    *disp = 0;
    if (d->ty != G_TY_I64) return false;
    switch ((g_op)d->op) {
    case G_ADD: return with_k(x, d, true, v, disp);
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

#define MAX_DISP (1 << 30) /* a folded displacement stays below this, so slot places fit too */

/* The address node d (a ptradd) computes, as a memory operand: its constant ptradds, a slot,
 * and an index scaled and displaced, as far as they are lazy; the rest in registers. */
static m_opnd ptradd_mem(L *x, const g_nodeinfo *d, uint32_t node) {
    uint32_t p = g_mod_arg(x->g, d, 0), e = g_mod_arg(x->g, d, 1), idx = M_NONE;
    unsigned sh = 0;
    int64_t disp = 0, k;
    for (;;) { /* the offset, outside in */
        uint32_t in;
        unsigned s;
        if (kval(x, e, &k)) {
            if (k > (MAX_DISP >> 3) || k < -(MAX_DISP >> 3)) idx = e;
            else disp += k * (1 << sh);
            break;
        }
        if (x->lazy[e] != LZ_ADDR || !offset_part(x, def_of(x, e), &in, &s, &k) || (s && sh) ||
            k > (MAX_DISP >> 3) || k < -(MAX_DISP >> 3) || disp > MAX_DISP / 2 || disp < -(MAX_DISP / 2)) {
            idx = e;
            break;
        }
        disp += k * (1 << sh);
        sh += s;
        e = in;
    }
    while (x->lazy[p] == LZ_ADDR) { /* ptradds of constants under it */
        const g_nodeinfo *q = def_of(x, p);
        if (!kval(x, g_mod_arg(x->g, q, 1), &k) || disp + k > MAX_DISP || disp + k < -MAX_DISP) break;
        disp += k;
        p = g_mod_arg(x->g, q, 0);
    }
    m_mem mm = {.base = M_NONE, .index = M_NONE, .scale = 1, .disp = (int32_t)disp, .sym = M_NONE, .slot = x->slotk[p]};
    if (mm.slot == M_NONE) mm.base = reg(x, p, node);
    if (idx != M_NONE) {
        mm.index = reg(x, idx, node);
        mm.scale = (uint8_t)(1u << sh);
    }
    uint32_t mk = M_NONE;
    if (!failed(x)) ok(x, m_mem_new(x->m, x->f, &mm, &mk));
    return m_memop(mk);
}

/* The memory operand of a load or store through pointer p. */
static m_opnd addr(L *x, uint32_t p, uint32_t node) {
    if (x->isel) {
        if (x->slotk[p] != M_NONE) return mem_at(x, M_NONE, M_NONE, x->slotk[p], 0);
        if (x->lazy[p] == LZ_ADDR) return ptradd_mem(x, def_of(x, p), node);
    }
    uint32_t r = reg(x, p, node);
    return failed(x) ? m_memop(M_NONE) : mem_at(x, r, M_NONE, M_NONE, 0);
}

/* Whether icmp d can be asked so that the answer is the carry: *a compared with *b, or with *k when
 * *b is M_NONE, after an xor of the two when *same; the carry is the answer, or its opposite (*not). */
static bool as_carry(const L *x, const g_nodeinfo *d, uint32_t *a, uint32_t *b, int64_t *k, bool *same, bool *not) {
    *a = g_mod_arg(x->g, d, 0);
    *b = g_mod_arg(x->g, d, 1);
    if (bytes_of(ty_of(x, *a)) <= 0 || (d->sub > G_ICMP_NE && d->sub < G_ICMP_ULT) || kval(x, *a, k)) return false;
    *same = d->sub <= G_ICMP_NE;
    *not = d->sub == G_ICMP_NE || d->sub == G_ICMP_UGE || d->sub == G_ICMP_ULE;
    if (kval(x, *b, k)) {
        *b = M_NONE;
        if (d->sub != G_ICMP_UGT && d->sub != G_ICMP_ULE) return true;
        if (*k < 0 || *k >= INT32_MAX) return false; /* a > k is !(a < k + 1) */
        ++*k;
        *not = !*not;
    } else if (d->sub == G_ICMP_UGT || d->sub == G_ICMP_ULE) { /* a > b is b < a */
        uint32_t t = *a;
        *a = *b;
        *b = t;
    }
    return true;
}

/* Whether region r lies in region `in` with no loop between, so that what is made there is made as often. */
static bool as_often(const L *x, uint32_t r, uint32_t in) {
    while (r != in) {
        const uint32_t up = g_mod_rgn(x->g, (g_region){r})->parent;
        if (up == G_NONE || g_mod_node(x->g, (g_node){up})->op == G_LOOP) return false;
        r = g_mod_node(x->g, (g_node){up})->rgn;
    }
    return true;
}

/* Which arguments of node u can fold their value's definition d; `same_rgn`: they lie in one region. An address is
 * folded where the way to u passes no loop: inside one it would hold two registers for one. */
static bool can_fold(const L *x, const g_nodeinfo *u, uint32_t k, const g_nodeinfo *d, bool same_rgn) {
    uint32_t v;
    unsigned sh;
    int64_t disp;
    lane_k c;
    if (d->op == G_ZEXT) /* a comparison's bit to add or subtract */
        return (u->op == G_ADD || (u->op == G_SUB && k == 1)) && same_rgn && bytes_of((g_ty)d->ty) >= 4 &&
               ty_of(x, g_mod_arg(x->g, d, 0)) == G_TY_I1;
    switch ((g_op)u->op) {
    case G_BITCAST: return g_ty_is_lane((g_ty)u->ty) && d->op == G_CONST && is_wide((g_ty)d->ty);
    case G_SHUFFLE: return k == 1 && d->op == G_BITCAST && lane_const(x, g_mod_arg(x->g, u, 1), &c);
    case G_LOAD:
    case G_STORE:
        if (k != 0 || is_wide(ty_of(x, u->op == G_LOAD ? u->res : g_mod_arg(x->g, u, 1)))) return false;
        return d->op == G_SLOT || (d->op == G_PTRADD && as_often(x, u->rgn, d->rgn));
    case G_PTRADD:
        if (k == 1) return as_often(x, u->rgn, d->rgn) && offset_part(x, d, &v, &sh, &disp);
        return d->op == G_SLOT || (d->op == G_PTRADD && as_often(x, u->rgn, d->rgn) && kval(x, g_mod_arg(x->g, d, 1), &disp));
    case G_ADD: /* under an offset already folded */
        return x->lazy[u->res] == LZ_ADDR && as_often(x, u->rgn, d->rgn) && offset_part(x, d, &v, &sh, &disp);
    case G_SHL:
    case G_MUL:
        return x->lazy[u->res] == LZ_ADDR && as_often(x, u->rgn, d->rgn) && d->op == G_ADD && offset_part(x, d, &v, &sh, &disp);
    case G_SELECT:
        if (in_xmm((g_ty)u->ty) || is_wide((g_ty)u->ty)) return false;
        [[fallthrough]];
    case G_IF:
    case G_TRAPIF:
        if (k != 0) return false;
        if (d->op == G_FCMP) return same_rgn && d->sub != G_FCMP_OEQ && d->sub != G_FCMP_UNE; /* these two need two codes */
        return d->op == G_ICMP && bytes_of(ty_of(x, g_mod_arg(x->g, d, 0))) > 0;
    case G_ZEXT: {
        uint32_t a, b;
        bool same, not;
        return x->lazy[u->res] == LZ_BIT && d->op == G_ICMP && as_carry(x, d, &a, &b, &disp, &same, &not);
    }
    case G_ICMP: /* an and compared with 0: test */
        return d->op == G_AND && same_rgn && u->sub <= G_ICMP_NE && bytes_of((g_ty)d->ty) > 0 && kval(x, g_mod_arg(x->g, u, 1 - k), &disp) && disp == 0;
    default: return false;
    }
}

/* Marks the lazy values of a function: constants first, then, users before definitions,
 * values every use of which can fold them. */
static bool mark_lazy(L *x, uint32_t body) {
    g_vec w;
    g_vec_init(&w, sizeof(uint32_t), alignof(uint32_t));
    if (!l_walk(x, body, &w)) return false;
    for (uint32_t i = 0; i < w.len; i++) {
        const g_nodeinfo *ni = g_mod_node(x->g, (g_node){*(const uint32_t *)g_vec_at(&w, i)});
        if (ni->op != G_CONST || in_xmm((g_ty)ni->ty) || bytes_of((g_ty)ni->ty) <= 0) continue;
        int64_t c = (int64_t)g_mod_const(x->g, ni->aux)->lo;
        if (bytes_of((g_ty)ni->ty) < 8 || (c >= INT32_MIN && c <= INT32_MAX)) x->lazy[ni->res] = LZ_CONST;
    }
    for (uint32_t i = w.len; i-- > 0;) {
        const g_nodeinfo *ni = g_mod_node(x->g, (g_node){*(const uint32_t *)g_vec_at(&w, i)});
        uint32_t r = ni->res;
        if (ni->nres > 0 && x->uses[r] > 0 && x->uses[r] == x->folds[r]) {
            if (ni->op == G_SLOT) x->lazy[r] = LZ_SLOT;
            else if (ni->op == G_ICMP) x->lazy[r] = LZ_CMP; /* a cmp at each use costs what a test of the bit does */
            else if (ni->op == G_FCMP) x->lazy[r] = x->uses[r] == 1 ? LZ_CMP : LZ_NO;
            else if (ni->op == G_AND) x->lazy[r] = x->uses[r] == 1 ? LZ_TST : LZ_NO;
            else if (ni->op == G_ZEXT) x->lazy[r] = x->uses[r] == 1 ? LZ_BIT : LZ_NO;
            else if (ni->op == G_CONST || ni->op == G_BITCAST) x->lazy[r] = LZ_LANES;
            else x->lazy[r] = LZ_ADDR;
        }
        for (uint32_t k = 0; k < ni->nargs; k++) {
            uint32_t v = g_mod_arg(x->g, ni, k);
            const g_valinfo *vi = g_mod_val(x->g, (g_val){v});
            x->uses[v]++;
            if (vi->def != G_VD_RESULT || x->lazy[v] == LZ_CONST) continue;
            const g_nodeinfo *d = g_mod_node(x->g, (g_node){vi->at});
            x->folds[v] += can_fold(x, ni, k, d, d->rgn == ni->rgn);
        }
    }
    return true;
}

/* Code that calls the trap routine with the address of record rec, and does not come back. */
static void trap_body(L *x, uint32_t rec) {
    if (rec == M_NONE) return;
    uint32_t r = newreg(x, 8, M_RC_INT);
    leave_shadow(x);
    E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, l_trap_sym(x, rec), M_NONE, 0));
    E(x, CALL, 0, 0, m_symop(x->trap_sym), m_fixed(U(r), cv(x)->args[0]));
    emit(x, T_X64_UD2, 0, 0, nullptr, 0);
}

/* A call to a C routine (the same argument registers as lowend's own convention, for as many
 * integers as there are) whose result is not used. */
static void call_c(L *x, uint32_t sym, const uint32_t *args, unsigned n) {
    m_opnd ops[7];
    leave_shadow(x);
    ops[0] = m_symop(sym);
    for (unsigned k = 0; k < n; k++) ops[1 + k] = m_fixed(U(args[k]), cv(x)->args[k]);
    emit(x, T_X64_CALL, 0, 0, ops, 1 + n);
}

/* ---- plain operations ------------------------------------------------------------------ */

/* A two-address operation at width w, result into a fresh register. */
static uint32_t two(L *x, unsigned op, unsigned w, uint32_t a, uint32_t b, unsigned rw) {
    uint32_t r = newreg(x, rw, M_RC_INT);
    if (!failed(x)) ok(x, m_emit(x->m, x->f, x->b, op, w, 0, (const m_opnd[]){DT(r), U(a), U(b)}, 3, x->loc, nullptr));
    return r;
}

/* Flags of comparing a with b as type t for predicate p; the condition code. */
static unsigned compare(L *x, g_ty t, unsigned p, uint32_t a, uint32_t b, uint32_t fl) {
    static const unsigned cc[] = {T_CC_E, T_CC_NE, T_CC_L, T_CC_LE, T_CC_G, T_CC_GE, T_CC_B, T_CC_BE, T_CC_A, T_CC_AE};
    bool sgn = p >= 2 && p <= 5;
    unsigned w = opw(t);
    if (sgn && t == G_TY_I1) { /* as signed, i1 is 0 or -1: negate both */
        uint32_t na = newreg(x, 4, M_RC_INT), nb = newreg(x, 4, M_RC_INT);
        E(x, NEG, 4, 0, DT(na), U(a));
        E(x, NEG, 4, 0, DT(nb), U(b));
        a = na;
        b = nb;
    } else if (sgn && (t == G_TY_I8 || t == G_TY_I16)) {
        w = (unsigned)bytes_of(t); /* the narrow cmp sets the flags as that width */
    }
    E(x, CMP, w, 0, U(a), U(b), m_flags_def(fl));
    return cc[p];
}

/* Flags of node d, an icmp of integers up to 64 bits; the condition code. */
static unsigned icmp_flags(L *x, const g_nodeinfo *d, uint32_t node, uint32_t *fl) {
    static const uint8_t swapped[] = {0, 1, 4, 5, 2, 3, 8, 9, 6, 7};
    uint32_t a = g_mod_arg(x->g, d, 0), b = g_mod_arg(x->g, d, 1);
    unsigned p = d->sub;
    g_ty t = ty_of(x, a);
    bool sgn = p >= 2 && p <= 5;
    int64_t k;
    *fl = newreg(x, 0, M_RC_FLAGS);
    if (!(sgn && t == G_TY_I1)) {
        if (kval(x, a, &k) && !kval(x, b, &k)) {
            uint32_t s = a;
            a = b;
            b = s;
            p = swapped[p];
        }
        if (kval(x, b, &k)) {
            static const unsigned cc[] = {T_CC_E, T_CC_NE, T_CC_L, T_CC_LE, T_CC_G, T_CC_GE, T_CC_B, T_CC_BE, T_CC_A, T_CC_AE};
            unsigned w = sgn && bytes_of(t) < 4 ? (unsigned)bytes_of(t) : opw(t);
            if (k == 0 && x->lazy[a] == LZ_TST) {
                const g_nodeinfo *q = def_of(x, a);
                uint32_t v;
                if (with_k(x, q, true, &v, &k)) {
                    uint32_t rv = reg(x, v, node);
                    if (k >= 0 && k <= INT32_MAX) w = 4; /* the bits above are 0 in k */
                    E(x, TEST, w, 0, U(rv), m_imm(imm_at(k, w)), m_flags_def(*fl));
                } else {
                    uint32_t r0 = arg(x, q, 0, node), r1 = arg(x, q, 1, node);
                    E(x, TEST, w, 0, U(r0), U(r1), m_flags_def(*fl));
                }
                return cc[p];
            }
            uint32_t ra = reg(x, a, node);
            if (k == 0) E(x, TEST, w, 0, U(ra), U(ra), m_flags_def(*fl)); /* CF and OF 0, as cmp with 0 */
            else E(x, CMP, w, 0, U(ra), m_imm(imm_at(k, w)), m_flags_def(*fl));
            return cc[p];
        }
    }
    uint32_t ra = reg(x, a, node), rb = reg(x, b, node);
    if (failed(x)) return 0;
    return compare(x, t, p, ra, rb, *fl);
}

/* The flags of comparing a with b (ucomis: ZF PF CF all set when unordered). */
static void fflags(L *x, unsigned w, uint32_t a, uint32_t b, uint32_t fl) { E(x, UCOMIS, w, 0, U(a), U(b), m_flags_def(fl)); }

/* fcmp: the operands' order, the condition, and a second condition that and (or or) joins. */
static void fcmp_how(unsigned p, bool *swap, unsigned *cc, unsigned *cc2, bool *both) {
    *swap = false, *cc2 = T_NCC, *both = false;
    switch (p) {
    case G_FCMP_OEQ: *cc = T_CC_E, *cc2 = T_CC_NP, *both = true; break;
    case G_FCMP_ONE: *cc = T_CC_NE; break; /* ZF clear: ordered and apart */
    case G_FCMP_OLT: *swap = true, *cc = T_CC_A; break;
    case G_FCMP_OLE: *swap = true, *cc = T_CC_AE; break;
    case G_FCMP_OGT: *cc = T_CC_A; break;
    case G_FCMP_OGE: *cc = T_CC_AE; break;
    case G_FCMP_ORD: *cc = T_CC_NP; break;
    case G_FCMP_UEQ: *cc = T_CC_E; break; /* ZF set: equal or unordered */
    case G_FCMP_UNE: *cc = T_CC_NE, *cc2 = T_CC_P; break;
    case G_FCMP_ULT: *cc = T_CC_B; break;
    case G_FCMP_ULE: *cc = T_CC_BE; break;
    case G_FCMP_UGT: *swap = true, *cc = T_CC_B; break;
    case G_FCMP_UGE: *swap = true, *cc = T_CC_BE; break;
    default: *cc = T_CC_P; break; /* uno */
    }
}

/* Flags of node d, an fcmp that one condition code tells; that code. */
static unsigned fcmp_flags(L *x, const g_nodeinfo *d, uint32_t node, uint32_t *fl) {
    uint32_t ga = g_mod_arg(x->g, d, 0), a = reg(x, ga, node), b = reg(x, g_mod_arg(x->g, d, 1), node);
    unsigned cc, cc2;
    bool swap, both;
    fcmp_how(d->sub, &swap, &cc, &cc2, &both);
    *fl = newreg(x, 0, M_RC_FLAGS);
    if (!failed(x)) fflags(x, (unsigned)bytes_of(ty_of(x, ga)), swap ? b : a, swap ? a : b, *fl);
    return cc;
}

/* Flags that say whether condition c (an i1) holds; the condition code. The next instruction
 * emitted must be the one that reads them. */
static unsigned cond(L *x, uint32_t c, uint32_t node, uint32_t *fl) {
    if (x->isel && x->of_val == c) {
        *fl = x->of_fl;
        return x->of_cc;
    }
    if (x->isel && x->lazy[c] == LZ_CMP) {
        const g_nodeinfo *d = def_of(x, c);
        return d->op == G_FCMP ? fcmp_flags(x, d, node, fl) : icmp_flags(x, d, node, fl);
    }
    uint32_t r = reg(x, c, node);
    *fl = newreg(x, 0, M_RC_FLAGS);
    E(x, TEST, 4, 0, U(r), U(r), m_flags_def(*fl));
    return T_CC_NE;
}

/* An overflow bit: condition cc of fl, in a register or left in the flags for the next node. */
static uint32_t overflow_bit(L *x, const g_nodeinfo *ni, unsigned cc, uint32_t fl) {
    if (!l_next_tests(x, ni, ni->res + 1)) return flag_bit(x, cc, fl);
    x->of_val = ni->res + 1;
    x->of_fl = fl;
    x->of_cc = cc;
    return M_NONE;
}

/* a op k at width w into a fresh register of rw bytes. */
static uint32_t two_k(L *x, unsigned op, unsigned w, uint32_t a, int64_t k, unsigned rw) {
    uint32_t r = newreg(x, rw, M_RC_INT);
    if (!failed(x))
        ok(x, m_emit(x->m, x->f, x->b, op, w, 0, (const m_opnd[]){DT(r), U(a), m_imm(imm_at(k, w))}, 3, x->loc, nullptr));
    return r;
}

/* v + z or v - z, where z is the bit of a comparison widened (LZ_BIT): the comparison leaves it in the
 * carry, which adc and sbb take in one instruction. */
static uint32_t with_bit(L *x, bool sub, g_ty t, uint32_t v, uint32_t z, uint32_t node) {
    uint32_t c = g_mod_arg(x->g, def_of(x, z), 0), rv = reg(x, v, node), a, b;
    unsigned w = opw(t), rb = (unsigned)bytes_of(t);
    bool same, not;
    int64_t k = 0;
    if (x->lazy[c] != LZ_CMP || !as_carry(x, def_of(x, c), &a, &b, &k, &same, &not)) { /* it is in a register */
        uint32_t rc = reg(x, c, node);
        return failed(x) ? M_NONE : two(x, sub ? T_X64_SUB : T_X64_ADD, w, rv, rc, rb);
    }
    g_ty at = ty_of(x, a);
    unsigned aw = opw(at), ab = (unsigned)bytes_of(at);
    uint32_t ra = reg(x, a, node), fl = newreg(x, 0, M_RC_FLAGS), out = newreg(x, 0, M_RC_FLAGS), r = newreg(x, rb, M_RC_INT);
    uint32_t rk = b != M_NONE ? reg(x, b, node) : M_NONE;
    if (failed(x)) return M_NONE;
    if (same) { /* equal when the bits that differ, as a number, are below 1 */
        if (b != M_NONE) ra = two(x, T_X64_XOR, aw, ra, rk, ab);
        else if (k != 0) ra = two_k(x, T_X64_XOR, aw, ra, k, ab);
        E(x, CMP, aw, 0, U(ra), m_imm(1), m_flags_def(fl));
    } else if (b != M_NONE) {
        E(x, CMP, aw, 0, U(ra), U(rk), m_flags_def(fl));
    } else {
        E(x, CMP, aw, 0, U(ra), m_imm(imm_at(k, aw)), m_flags_def(fl));
    }
    /* v + CF, v - CF; and with 1 - CF for the bit: v - -1 - CF, v + -1 + CF */
    emit(x, sub == not ? T_X64_ADC : T_X64_SBB, w, 0, (const m_opnd[]){DT(r), U(rv), m_imm(not ? -1 : 0), m_flags_use(fl), m_flags_def(out)}, 5);
    return r;
}

/* ---- SysV AMD64 C ABI ------------------------------------------------------------------ */

static sysv_cls sysv_merge(sysv_cls a, sysv_cls b) {
    if (a == b) return a;
    if (a == SYSV_NO_CLASS) return b;
    if (b == SYSV_NO_CLASS) return a;
    if (a == SYSV_MEM || b == SYSV_MEM) return SYSV_MEM;
    if (a == SYSV_INT || b == SYSV_INT) return SYSV_INT;
    return SYSV_SSE;
}

static bool classify_struct(const g_mod *g, uint32_t st_idx, sysv_info *out) {
    if (st_idx >= g->structs.len) return false;
    const g_structinfo *st = g_mod_structinfo(g, (g_struct){st_idx});
    if (st->size == 0 || st->align == 0 || (st->align & (st->align - 1)) != 0 || st->nfields == 0) return false;
    *out = (sysv_info){.size = st->size, .align = st->align};
    if (st->size > 16) {
        out->mem = true;
        return true;
    }
    out->n8 = (uint8_t)((st->size + 7) / 8);
    out->eb_size[0] = (uint8_t)(st->size < 8 ? st->size : 8);
    out->eb_size[1] = (uint8_t)(st->size > 8 ? st->size - 8 : 0);
    out->cls[0] = out->cls[1] = SYSV_NO_CLASS;
    for (uint32_t k = 0; k < st->nfields; k++) {
        const g_sfield *f = g_mod_sfield(g, st, k);
        uint64_t fsize = 0, falign = 0;
        sysv_cls fc = SYSV_NO_CLASS;
        switch ((g_ty)f->ty) {
        case G_TY_I1:
        case G_TY_I8: fsize = 1; falign = 1; fc = SYSV_INT; break;
        case G_TY_I16: fsize = 2; falign = 2; fc = SYSV_INT; break;
        case G_TY_I32: fsize = 4; falign = 4; fc = SYSV_INT; break;
        case G_TY_I64:
        case G_TY_PTR: fsize = 8; falign = 8; fc = SYSV_INT; break;
        case G_TY_I128: fsize = 16; falign = 16; fc = SYSV_INT; break;
        case G_TY_F32: fsize = 4; falign = 4; fc = SYSV_SSE; break;
        case G_TY_F64: fsize = 8; falign = 8; fc = SYSV_SSE; break;
        default: return false;
        }
        if (f->count == 0 || f->off > st->size || f->count > (st->size - f->off) / fsize) return false;
        if (f->off % falign != 0) {
            out->mem = true;
            return true;
        }
        for (uint32_t j = 0; j < f->count; j++) {
            uint64_t lo = f->off + (uint64_t)j * fsize;
            uint64_t hi = lo + fsize - 1;
            for (uint64_t eb = lo / 8; eb <= hi / 8; eb++) out->cls[eb] = sysv_merge(out->cls[eb], fc);
        }
    }
    for (uint8_t eb = 0; eb < out->n8; eb++) {
        if (out->cls[eb] == SYSV_INT) out->nint++;
        else if (out->cls[eb] == SYSV_SSE) out->nsse++;
    }
    return true;
}

/* How C passes a structure on x's platform. */
static bool classify(const L *x, uint32_t st, sysv_info *si) {
    if (!classify_struct(x->g, st, si)) return false;
    if (!cv(x)->by_ref) return true;
    uint64_t z = si->size;
    *si = (sysv_info){.size = z, .align = si->align, .mem = z != 1 && z != 2 && z != 4 && z != 8};
    if (!si->mem) si->n8 = si->nint = 1, si->eb_size[0] = (uint8_t)z, si->cls[0] = SYSV_INT;
    return true;
}

static bool c_arg_slot(L *x, bool incoming, uint64_t end_bytes, uint32_t node) {
    if (end_bytes > 65536) return refuse(x, node, "more than 64 KiB of stack arguments in one call (this version)");
    uint64_t sz = (end_bytes + 7) & ~7ull;
    if (sz == 0) sz = 8;
    uint32_t *sl = incoming ? &x->in : &x->out;
    if (*sl == M_NONE && !ok(x, m_slot_args(x->m, x->f, incoming ? M_SLOT_ARGS_IN : M_SLOT_ARGS_OUT, sz, sl))) return false;
    m_slot *ms = m_func_slot(x->f, *sl);
    if (ms->size < sz) ms->size = sz;
    return !failed(x);
}

/* Exact-byte non-over-reading load of 1..8 bytes into an 8-byte integer register. */
static uint32_t load_eb_int(L *x, uint32_t base, uint32_t slot, int32_t off, unsigned nbytes) {
    uint32_t acc = M_NONE;
    for (unsigned p = 0; p < nbytes;) {
        unsigned rem = nbytes - p;
        unsigned w = rem >= 8 ? 8 : rem >= 4 ? 4 : rem >= 2 ? 2 : 1;
        uint32_t t = newreg(x, 8, M_RC_INT);
        m_opnd mo = mem_at(x, base, M_NONE, slot, off + (int32_t)p);
        if (w == 1) E(x, MOVZB, 4, 0, D(t), mo);
        else if (w == 2) E(x, MOVZW, 4, 0, D(t), mo);
        else E(x, MOV, w, 0, D(t), mo);
        if (p > 0) t = two_imm(x, T_X64_SHL, 8, t, (int64_t)(8 * p));
        acc = acc == M_NONE ? t : two(x, T_X64_OR, 8, acc, t, 8);
        p += w;
    }
    return acc;
}

/* Exact-byte non-over-writing store of 1..8 bytes from an 8-byte integer register. */
static void store_eb_int(L *x, uint32_t base, uint32_t slot, int32_t off, uint32_t val, unsigned nbytes) {
    for (unsigned p = 0; p < nbytes;) {
        unsigned rem = nbytes - p;
        unsigned w = rem >= 8 ? 8 : rem >= 4 ? 4 : rem >= 2 ? 2 : 1;
        uint32_t src = p == 0 ? val : two_imm(x, T_X64_SHR, 8, val, (int64_t)(8 * p));
        E(x, MOV, w, 0, mem_at(x, base, M_NONE, slot, off + (int32_t)p), U(src));
        p += w;
    }
}

/* Exact-byte load of 1..8 bytes into an xmm register. */
static uint32_t load_eb_sse(L *x, uint32_t base, uint32_t slot, int32_t off, unsigned nbytes) {
    if (nbytes == 4 || nbytes == 8) {
        uint32_t r = newreg(x, nbytes, M_RC_FLOAT);
        E(x, FMOV, nbytes, 0, D(r), mem_at(x, base, M_NONE, slot, off));
        return r;
    }
    uint32_t iv = load_eb_int(x, base, slot, off, nbytes);
    uint32_t r = newreg(x, 8, M_RC_FLOAT);
    E(x, MOVGX, 8, 0, D(r), U(iv));
    return r;
}

/* Exact-byte store of 1..8 bytes from an xmm register. */
static void store_eb_sse(L *x, uint32_t base, uint32_t slot, int32_t off, uint32_t fval, unsigned nbytes) {
    if (nbytes == 4 || nbytes == 8) {
        E(x, FMOV, nbytes, 0, mem_at(x, base, M_NONE, slot, off), U(fval));
        return;
    }
    uint32_t iv = newreg(x, 8, M_RC_INT);
    E(x, MOVXG, 8, 0, D(iv), U(fval));
    store_eb_int(x, base, slot, off, iv, nbytes);
}

/* Copies size bytes from [src_ptr] to [slot sl + out_off] without reading or writing past size. */
static void copy_to(L *x, uint32_t sl, uint32_t out_off, uint32_t src_ptr, uint64_t size) {
    if (size > 64) {
        uint32_t dst = newreg(x, 8, M_RC_INT);
        E(x, LEA, 8, 0, D(dst), mem_at(x, M_NONE, M_NONE, sl, (int32_t)out_off));
        uint32_t len = kreg(x, 8, size);
        uint32_t a3[3] = {dst, src_ptr, len};
        call_c(x, x->memcpy_sym, a3, 3);
        return;
    }
    for (uint64_t p = 0; p < size;) {
        unsigned w = size - p >= 8 ? 8 : size - p >= 4 ? 4 : size - p >= 2 ? 2 : 1;
        uint32_t t = newreg(x, w, M_RC_INT);
        m_opnd src = mem_at(x, src_ptr, M_NONE, M_NONE, (int32_t)p);
        if (w == 1) E(x, MOVZB, 4, 0, D(t), src);
        else if (w == 2) E(x, MOVZW, 4, 0, D(t), src);
        else E(x, MOV, w, 0, D(t), src);
        E(x, MOV, w, 0, mem_at(x, M_NONE, M_NONE, sl, (int32_t)(out_off + p)), U(t));
        p += w;
    }
}

/* Zero-fills size bytes of local slot sl without writing past size. */
static void zero_slot_exact(L *x, uint32_t sl, uint64_t size) {
    for (uint64_t p = 0; p < size;) {
        unsigned w = size - p >= 8 ? 8 : size - p >= 4 ? 4 : size - p >= 2 ? 2 : 1;
        E(x, MOV, w, 0, mem_at(x, M_NONE, M_NONE, sl, (int32_t)p), m_imm(0));
        p += w;
    }
}

static uint32_t widen_c_arg(L *x, uint32_t r, int nb, unsigned e, unsigned dstw) {
    uint32_t w = newreg(x, dstw, M_RC_INT);
    unsigned op = e == G_EXT_SIGN ? (nb == 1 ? T_X64_MOVSB : T_X64_MOVSW) : (nb == 1 ? T_X64_MOVZB : T_X64_MOVZW);
    emit(x, op, dstw, 0, (const m_opnd[]){D(w), U(r)}, 2);
    return w;
}

typedef struct {
    bool skip;
    bool byval;
    bool on_stack;
    uint32_t v;
    g_ty t;
    unsigned ext;
    uint64_t stk_off;
    sysv_info si;
    unsigned at[2]; /* its registers */
    uint32_t copy;  /* with conv.by_ref: the address of the copy passed for it, else M_NONE */
} c_arg_plan;

/* Passes argument ap by the address of a copy of its own (conv.by_ref). */
static bool pass_copy(L *x, c_arg_plan *ap, uint32_t n) {
    uint32_t sl = M_NONE, lo = M_NONE, hi = M_NONE, p = M_NONE;
    uint64_t size = ap->byval ? ap->si.size : 16;
    if (ap->byval) p = reg(x, ap->v, n);
    else if (!pair(x, ap->v, &lo, &hi)) return false;
    if (failed(x) || !ok(x, m_slot_new(x->m, x->f, size, 16, &sl))) return false;
    if (ap->byval) {
        copy_to(x, sl, 0, p, size);
    } else {
        E(x, MOV, 8, 0, mem_at(x, M_NONE, M_NONE, sl, 0), U(lo));
        E(x, MOV, 8, 0, mem_at(x, M_NONE, M_NONE, sl, 8), U(hi));
    }
    ap->copy = newreg(x, 8, M_RC_INT);
    E(x, LEA, 8, 0, D(ap->copy), mem_at(x, M_NONE, M_NONE, sl, 0));
    return !failed(x);
}

static uint32_t vextract(L *x, uint32_t a, unsigned k, g_ty t);

/* C-ABI call lowering, for SysV and, with conv.by_ref, Windows: used for direct calls to externs (conv == 0),
 * direct calls to export/cabi functions, and calli.c. */
static bool lower_c_call(L *x, uint32_t n, const g_nodeinfo *ni) {
    bool is_calli = ni->op == G_CALLI;
    uint32_t first = is_calli ? 1 : 0, target = M_NONE;
    const g_syminfo *callee = nullptr;
    const g_ftypeinfo *ft = nullptr;
    const g_pabi *pabi = nullptr;
    const uint8_t *sym_ext = nullptr;
    bool need_ext = true, allow_two_res = false;
    if (is_calli) {
        if (ni->nargs == 0) return refuse(x, n, "a calli.c without a target address");
        if (ni->aux >= x->g->ftypes.len) return refuse(x, n, "a calli.c with an invalid function type");
        target = arg(x, ni, 0, n);
        if (failed(x)) return false;
        ft = g_mod_ftypeinfo(x->g, (g_ftype){ni->aux});
        pabi = ft->pabi;
        need_ext = true;
    } else {
        callee = g_mod_sym(x->g, (g_sym){ni->aux});
        if (callee->kind == G_SK_EXTERN) {
            if (callee->conv != 0) return refuse(x, n, "a call to an extern with a convention other than the C one");
            need_ext = true;
            allow_two_res = true;
            sym_ext = callee->ext;
        } else {
            need_ext = false;
        }
        ft = g_mod_ftypeinfo(x->g, (g_ftype){callee->ftype});
        pabi = callee->pabi;
    }

    uint32_t nvals_res = 0, wide_res = M_NONE;
    for (uint32_t i = 0; i < ni->nres; i++) {
        g_ty t = ty_of(x, ni->res + i);
        if (t != G_TY_ST) nvals_res++;
        if (is_wide(t)) wide_res = ni->res + i;
    }

    bool has_sret = pabi && ft->nparams > 0 && pabi[0].kind == G_PABI_SRET;
    sysv_info sret_si = {0};
    uint32_t sret_ptr = M_NONE;
    if (has_sret) {
        if (ni->nargs <= first || ty_of(x, g_mod_arg(x->g, ni, first)) != G_TY_PTR)
            return refuse(x, n, "an sret call whose first argument is not ptr");
        if (nvals_res != 0) return refuse(x, n, "a call with sret and a value result");
        if (!classify(x, pabi[0].st, &sret_si)) return refuse(x, n, "an sret call naming an invalid struct");
        sret_ptr = arg(x, ni, first, n);
        if (failed(x)) return false;
        allow_two_res = false;
    }

    uint32_t nargs_total = ni->nargs > first ? ni->nargs - first : 0;
    c_arg_plan *plan = nullptr;
    if (nargs_total) {
        void *mem = nullptr;
        if (!ok(x, g_arena_alloc(x->a, (size_t)nargs_total * sizeof(*plan), alignof(c_arg_plan), &mem))) return false;
        plan = mem;
        memset(plan, 0, (size_t)nargs_total * sizeof(*plan));
    }

    /* Phase 1: classify arguments and compute register / stack assignment. */
    cursor cu = args_from(x, false);
    unsigned sret_at = has_sret && sret_si.mem ? take(&cu, false) : 0;
    uint64_t stk_off = cv(x)->shadow;
    for (uint32_t pi = 0; pi < nargs_total; pi++) {
        c_arg_plan *ap = &plan[pi];
        if (has_sret && pi == 0) {
            ap->skip = true;
            continue;
        }
        uint32_t v = g_mod_arg(x->g, ni, first + pi);
        g_ty t = ty_of(x, v);
        ap->v = v;
        ap->t = t;
        ap->copy = M_NONE;
        if (t == G_TY_ST) {
            ap->skip = true;
            continue;
        }
        g_pabi pa = pabi && pi < ft->nparams ? pabi[pi] : (g_pabi){G_EXT_NONE, G_PABI_NONE, G_NONE};
        if (pa.kind == G_PABI_SRET) return refuse(x, n, "an sret modifier on an argument other than the first");
        if (pa.kind == G_PABI_BYVAL) {
            if (t != G_TY_PTR) return refuse(x, n, "a byval argument that is not ptr");
            if (!classify(x, pa.st, &ap->si)) return refuse(x, n, "a byval argument naming an invalid struct");
            if (ap->si.align > 16) return refuse(x, n, L_WHY_BYVAL_ALIGN);
            ap->byval = true;
            if (cv(x)->by_ref && ap->si.mem) {
                if (!pass_copy(x, ap, n)) return false;
                goto one_int;
            }
            if (!ap->si.mem && fits(&cu, ap->si.nint, ap->si.nsse)) {
                for (uint8_t eb = 0; eb < ap->si.n8; eb++)
                    if (ap->si.cls[eb] != SYSV_NO_CLASS) ap->at[eb] = take(&cu, ap->si.cls[eb] == SYSV_SSE);
            } else { /* stack-passed: register reversion (do not consume remaining regs) */
                uint64_t al = ap->si.align > 8 ? ap->si.align : 8;
                stk_off = (stk_off + al - 1) / al * al;
                ap->on_stack = true;
                ap->stk_off = stk_off;
                stk_off += (ap->si.size + 7) & ~7ull;
            }
            continue;
        }
        if (is_wide(t)) { /* __int128: two GPRs or 16-byte aligned stack slot (register reversion) */
            if (cv(x)->by_ref) {
                if (!pass_copy(x, ap, n)) return false;
                goto one_int;
            }
            if (fits(&cu, 2, 0)) {
                ap->at[0] = take(&cu, false);
                ap->at[1] = take(&cu, false);
            } else {
                stk_off = (stk_off + 15) & ~15ull;
                ap->on_stack = true;
                ap->stk_off = stk_off;
                stk_off += 16;
            }
            continue;
        }
        if (in_xmm(t)) {
            if (fits(&cu, 0, 1)) {
                ap->at[0] = take(&cu, true);
            } else {
                stk_off = (stk_off + 7) & ~7ull;
                ap->on_stack = true;
                ap->stk_off = stk_off;
                stk_off += 8;
            }
            continue;
        }
        int nb = bytes_of(t);
        if (nb <= 0) return refuse(x, n, type_why(t));
        if (nb < 4) {
            unsigned e = is_calli ? (pabi && pi < ft->nparams ? pabi[pi].ext : G_EXT_NONE)
                                  : (sym_ext && pi < ft->nparams ? sym_ext[pi] : (need_ext ? G_EXT_NONE : G_EXT_ZERO));
            if (need_ext && (e == G_EXT_NONE || (e == G_EXT_SIGN && t == G_TY_I1)))
                return refuse(x, n, "a narrow integer argument to an extern that says no extension for it (sext or zext)");
            ap->ext = e == G_EXT_NONE ? G_EXT_ZERO : e;
        }
    one_int:
        if (fits(&cu, 1, 0)) {
            ap->at[0] = take(&cu, false);
        } else {
            stk_off = (stk_off + 7) & ~7ull;
            ap->on_stack = true;
            ap->stk_off = stk_off;
            stk_off += 8;
        }
    }
    if (stk_off > 0 && !c_arg_slot(x, false, stk_off, n)) return false;

    /* Phase 2: emit all stack copies before loading register args (memcpy clobbers regs). */
    for (uint32_t pi = 0; pi < nargs_total; pi++) {
        const c_arg_plan *ap = &plan[pi];
        if (ap->skip || !ap->on_stack) continue;
        if (ap->copy != M_NONE) {
            E(x, MOV, 8, 0, mem_at(x, M_NONE, M_NONE, x->out, (int32_t)ap->stk_off), U(ap->copy));
        } else if (ap->byval) {
            uint32_t p = reg(x, ap->v, n);
            if (failed(x)) return false;
            copy_to(x, x->out, (uint32_t)ap->stk_off, p, ap->si.size);
        } else if (is_wide(ap->t)) {
            uint32_t lo, hi;
            if (!pair(x, ap->v, &lo, &hi)) return false;
            E(x, MOV, 8, 0, mem_at(x, M_NONE, M_NONE, x->out, (int32_t)ap->stk_off), U(lo));
            E(x, MOV, 8, 0, mem_at(x, M_NONE, M_NONE, x->out, (int32_t)(ap->stk_off + 8)), U(hi));
        } else if (in_xmm(ap->t)) {
            uint32_t r = reg(x, ap->v, n);
            if (failed(x)) return false;
            E(x, FMOV, (unsigned)bytes_of(ap->t), 0, mem_at(x, M_NONE, M_NONE, x->out, (int32_t)ap->stk_off), U(r));
        } else {
            uint32_t r = reg(x, ap->v, n);
            if (failed(x)) return false;
            int nb = bytes_of(ap->t);
            if (nb > 0 && nb < 4) r = widen_c_arg(x, r, nb, ap->ext, ap->ext == G_EXT_SIGN ? 8 : 4);
            E(x, MOV, 8, 0, mem_at(x, M_NONE, M_NONE, x->out, (int32_t)ap->stk_off), U(r));
        }
        if (failed(x)) return false;
    }

    /* Phase 3: load register args, attach result defs, emit CALL / CALLR. */
    static const unsigned cres[2] = {T_RAX, T_RDX};
    m_opnd ops[1 + 6 + 8 + 4];
    uint32_t k = 0, nr = 0, nfr = 0, fix[2], fixv[2], sret_rv[2] = {M_NONE, M_NONE}, wide_x = M_NONE;
    ops[k++] = is_calli ? U(target) : m_symop(ni->aux);
    if (has_sret && sret_si.mem) ops[k++] = m_fixed(U(sret_ptr), sret_at);
    for (uint32_t pi = 0; pi < nargs_total; pi++) {
        const c_arg_plan *ap = &plan[pi];
        if (ap->skip || ap->on_stack) continue;
        if (ap->copy != M_NONE) {
            ops[k++] = m_fixed(U(ap->copy), ap->at[0]);
            continue;
        }
        if (ap->byval) {
            uint32_t p = reg(x, ap->v, n);
            if (failed(x)) return false;
            for (uint8_t eb = 0; eb < ap->si.n8; eb++) {
                if (ap->si.cls[eb] == SYSV_INT) {
                    uint32_t v = load_eb_int(x, p, M_NONE, (int32_t)(eb * 8), ap->si.eb_size[eb]);
                    ops[k++] = m_fixed(U(v), ap->at[eb]);
                } else if (ap->si.cls[eb] == SYSV_SSE) {
                    uint32_t v = load_eb_sse(x, p, M_NONE, (int32_t)(eb * 8), ap->si.eb_size[eb]);
                    ops[k++] = m_fixed(U(v), ap->at[eb]);
                }
            }
            continue;
        }
        if (in_xmm(ap->t)) {
            uint32_t r = reg(x, ap->v, n);
            if (failed(x)) return false;
            ops[k++] = m_fixed(U(r), ap->at[0]);
            continue;
        }
        if (is_wide(ap->t)) {
            uint32_t lo, hi;
            if (!pair(x, ap->v, &lo, &hi)) return false;
            ops[k++] = m_fixed(U(lo), ap->at[0]);
            ops[k++] = m_fixed(U(hi), ap->at[1]);
            continue;
        }
        uint32_t r = reg(x, ap->v, n);
        if (failed(x)) return false;
        int nb = bytes_of(ap->t);
        if (nb > 0 && nb < 4) r = widen_c_arg(x, r, nb, ap->ext, 4);
        ops[k++] = m_fixed(U(r), ap->at[0]);
    }
    if (has_sret) {
        if (!sret_si.mem) {
            for (uint8_t eb = 0; eb < sret_si.n8; eb++) {
                if (sret_si.cls[eb] == SYSV_INT) {
                    sret_rv[eb] = newreg(x, 8, M_RC_INT);
                    ops[k++] = m_fixed(D(sret_rv[eb]), cres[nr++]);
                } else if (sret_si.cls[eb] == SYSV_SSE) {
                    sret_rv[eb] = newreg(x, sret_si.eb_size[eb] == 4 ? 4 : 8, M_RC_FLOAT);
                    ops[k++] = m_fixed(D(sret_rv[eb]), T_XMM0 + nfr++);
                }
            }
        }
    } else if (wide_res != M_NONE) { /* __int128 comes back in rax:rdx, alone */
        if (nvals_res > 1) return refuse(x, n, "a call to an extern with an i128 result and another (C returns them in memory; not called in this version)");
        uint32_t lo, hi;
        if (cv(x)->by_ref) {
            wide_x = newreg(x, 16, M_RC_FLOAT);
            ops[k++] = m_fixed(D(wide_x), T_XMM0);
        } else {
            if (!pair(x, wide_res, &lo, &hi)) return false;
            ops[k++] = m_fixed(D(lo), T_RAX);
            ops[k++] = m_fixed(D(hi), T_RDX);
        }
    } else {
        if (cv(x)->by_ref && nvals_res > 1)
            return refuse(x, n, "a call to an extern with more than one result (C on Windows returns two values in memory)");
        uint32_t max_res = allow_two_res ? 2 : 1;
        for (uint32_t i = 0; i < ni->nres; i++) {
            g_ty t = ty_of(x, ni->res + i);
            if (t == G_TY_ST) continue;
            if (nr + nfr == max_res)
                return refuse(x, n, allow_two_res ? "a call to an extern with more than two results"
                                                  : "a C-ABI call with more than one value result");
            if (in_xmm(t)) {
                uint32_t r = reg(x, ni->res + i, n);
                if (failed(x)) return false;
                ops[k++] = m_fixed(D(r), T_XMM0 + nfr++);
                continue;
            }
            int nb = bytes_of(t);
            if (nb <= 0) return refuse(x, n, type_why(t));
            uint32_t raw = newreg(x, (unsigned)nb, M_RC_INT);
            ops[k++] = m_fixed(D(raw), cres[nr]);
            fix[nr] = raw;
            fixv[nr++] = ni->res + i;
        }
    }
    emit(x, is_calli ? T_X64_CALLR : T_X64_CALL, 0, 0, ops, k);

    if (wide_x != M_NONE) {
        uint32_t lo = vextract(x, wide_x, 0, G_TY_I64);
        uint32_t hi = vextract(x, wide_x, 1, G_TY_I64);
        bind2(x, wide_res, lo, hi);
        return !failed(x);
    }

    /* Phase 4: store register-returned sret or zero-extend narrow scalar results. */
    if (has_sret) {
        if (!sret_si.mem) {
            for (uint8_t eb = 0; eb < sret_si.n8; eb++) {
                if (sret_si.cls[eb] == SYSV_INT) store_eb_int(x, sret_ptr, M_NONE, (int32_t)(eb * 8), sret_rv[eb], sret_si.eb_size[eb]);
                else if (sret_si.cls[eb] == SYSV_SSE) store_eb_sse(x, sret_ptr, M_NONE, (int32_t)(eb * 8), sret_rv[eb], sret_si.eb_size[eb]);
            }
        }
    } else {
        for (uint32_t i = 0; i < nr; i++) {
            g_ty t = ty_of(x, fixv[i]);
            uint32_t r = newreg(x, (unsigned)bytes_of(t), M_RC_INT);
            if (t == G_TY_I1) E(x, AND, 4, 0, DT(r), U(fix[i]), m_imm(1));
            else if (t == G_TY_I8) E(x, MOVZB, 4, 0, D(r), U(fix[i]));
            else if (t == G_TY_I16) E(x, MOVZW, 4, 0, D(r), U(fix[i]));
            else E(x, MOV, (unsigned)bytes_of(t), 0, D(r), U(fix[i])); /* a 32-bit mov clears the top */
            bind(x, fixv[i], r);
        }
    }
    return !failed(x);
}

/* ---- floats ---------------------------------------------------------------------------- */

/* A float of w bytes lives in an xmm register (class M_RC_FLOAT); an f32's register holds
 * nothing defined above its 32 bits. */

/* A float register holding the bits v of a w-byte float. */
static uint32_t fconst(L *x, unsigned w, uint64_t v) {
    uint32_t i = kreg(x, w, v), r = newreg(x, w, M_RC_FLOAT);
    E(x, MOVGX, w, 0, D(r), U(i));
    return r;
}

/* The bits of 2^e as a w-byte float, negated when neg; plus 1 below it when one (e < the
 * mantissa's bits: the carry of 1 << (m - e) is what 2^e + 1 needs, 2 for e = 0). */
static uint64_t fpow2(unsigned w, unsigned e, bool neg, bool one) {
    unsigned m = w == 4 ? 23 : 52, bias = w == 4 ? 127 : 1023;
    uint64_t b = (uint64_t)(bias + e) << m;
    if (one) b += 1ull << (m - e);
    return b | (neg ? 1ull << (8 * w - 1) : 0);
}

/* A two-address float instruction op at width w on (a, b), into a fresh register. */
static uint32_t fop(L *x, unsigned op, unsigned w, uint32_t a, uint32_t b) {
    uint32_t r = newreg(x, w, M_RC_FLOAT);
    emit(x, op, w, 0, (const m_opnd[]){DT(r), U(a), U(b)}, 3);
    return r;
}

/* All ones where predicate pred (cmps's: 0 eq, 3 unordered) holds of a and b, else zeros. */
static uint32_t fmask(L *x, unsigned w, unsigned pred, uint32_t a, uint32_t b) {
    uint32_t r = newreg(x, w, M_RC_FLOAT);
    E(x, CMPS, w, 0, DT(r), U(a), U(b), m_imm(pred));
    return r;
}

/* m ? a : b, bit by bit, for a mask m of all ones or zeros. */
static uint32_t fpick(L *x, unsigned w, uint32_t m, uint32_t a, uint32_t b) {
    uint32_t ya = fop(x, T_X64_ANDP, w, m, a);
    uint32_t nb = fop(x, T_X64_ANDNP, w, m, b); /* ~m & b */
    return fop(x, T_X64_ORP, w, ya, nb);
}

/* fcvt.s / fcvt.u of float a (w bytes) to integer type t: the range checked first unless nt
 * (NaN fails every check: ucomis says unordered as below and equal), toward zero after. */
/* fcvt's range checks for N bits: traps unless x is in range (NaN fails every check: ucomis
 * says unordered as below and equal). An f32's 2^128 is its infinity, above every finite one. */
static void fcvt_checks(L *x, uint32_t n, uint32_t a, unsigned w, unsigned N, bool sg) {
    /* below: x > MIN - 1 when that is exact at w, else x >= MIN; x > -1 unsigned */
    bool gt = !sg || N <= (w == 4 ? 24u : 53u);
    uint32_t lo = fconst(x, w, sg ? fpow2(w, N - 1, true, gt) : fpow2(w, 0, true, false)), fl = newreg(x, 0, M_RC_FLAGS);
    fflags(x, w, a, lo, fl);
    trap_when(x, gt ? T_CC_BE : T_CC_B, fl, G_NONE, n);
    /* above: x < 2^(N-1), or 2^N unsigned */
    uint32_t hi = fconst(x, w, fpow2(w, sg ? N - 1 : N, false, false)), fh = newreg(x, 0, M_RC_FLAGS);
    fflags(x, w, hi, a, fh);
    trap_when(x, T_CC_BE, fh, G_NONE, n);
}

static uint32_t lower_fcvt(L *x, uint32_t n, uint32_t a, unsigned w, g_ty t, bool sg, bool nt) {
    unsigned N = bits_of(t), cvt = w == 4 ? T_X64_CVTTSS2SI : T_X64_CVTTSD2SI;
    if (!nt) fcvt_checks(x, n, a, w, N, sg);
    if (sg || N < 32) { /* fits a 32-bit conversion, or a 64-bit one for i64 */
        unsigned cw = N <= 32 ? 4 : 8;
        uint32_t r = newreg(x, cw, M_RC_INT);
        emit(x, cvt, cw, 0, (const m_opnd[]){D(r), U(a)}, 2);
        return narrow(x, r, t);
    }
    if (N == 32) { /* through the signed 64-bit conversion, its low half */
        uint32_t r = newreg(x, 8, M_RC_INT), q = newreg(x, 4, M_RC_INT);
        emit(x, cvt, 8, 0, (const m_opnd[]){D(r), U(a)}, 2);
        E(x, MOV, 4, 0, D(q), U(r));
        return q;
    }
    /* u64: from 2^63 up, convert x - 2^63 and put the top bit back */
    uint32_t big = fconst(x, w, fpow2(w, 63, false, false)), fl = newreg(x, 0, M_RC_FLAGS);
    uint32_t r1 = newreg(x, 8, M_RC_INT), r2 = newreg(x, 8, M_RC_INT), r = newreg(x, 8, M_RC_INT);
    emit(x, cvt, 8, 0, (const m_opnd[]){D(r1), U(a)}, 2);
    uint32_t d = fop(x, T_X64_FSUB, w, a, big);
    emit(x, cvt, 8, 0, (const m_opnd[]){D(r2), U(d)}, 2);
    uint32_t top = kreg(x, 8, 1ull << 63);
    uint32_t r3 = two(x, T_X64_XOR, 8, r2, top, 8);
    fflags(x, w, a, big, fl);
    E(x, CMOVCC, 8, T_CC_AE, DT(r), U(r1), U(r3), m_flags_use(fl));
    return r;
}

/* itof.s / itof.u of integer a of type it to a w-byte float. */
static uint32_t lower_itof(L *x, uint32_t a, g_ty it, unsigned w, bool sg) {
    unsigned cvt = w == 4 ? T_X64_CVTSI2SS : T_X64_CVTSI2SD;
    if (sg || it != G_TY_I64) { /* as a 64-bit signed value, exact */
        uint32_t src = a, r = newreg(x, w, M_RC_FLOAT);
        if (sg && it != G_TY_I64) src = sx(x, a, it, 8); /* i1 is 0 or -1 */
        else if (!sg) { /* zero-extended already: the same value at 64 bits, not negative */
            src = newreg(x, 8, M_RC_INT);
            E(x, MOV, 4, 0, D(src), U(a));
        }
        emit(x, cvt, 8, 0, (const m_opnd[]){D(r), U(src)}, 2);
        return r;
    }
    /* u64: from 2^63 up, convert (x >> 1) | (x & 1) (rounding kept by the sticky bit) and
     * double it; a mask from the sign picks, with no branch */
    uint32_t fl = newreg(x, 0, M_RC_FLAGS), y = newreg(x, 8, M_RC_INT), r2 = newreg(x, w, M_RC_FLOAT);
    uint32_t half = two_imm(x, T_X64_SHR, 8, a, 1);
    uint32_t low = two_imm(x, T_X64_AND, 8, a, 1);
    uint32_t h = two(x, T_X64_OR, 8, half, low, 8);
    E(x, TEST, 8, 0, U(a), U(a), m_flags_def(fl));
    E(x, CMOVCC, 8, T_CC_S, DT(y), U(a), U(h), m_flags_use(fl));
    emit(x, cvt, 8, 0, (const m_opnd[]){D(r2), U(y)}, 2);
    uint32_t dbl = fop(x, T_X64_FADD, w, r2, r2);
    uint32_t s = two_imm(x, T_X64_SAR, 8, a, 63), m = newreg(x, w, M_RC_FLOAT);
    E(x, MOVGX, w, 0, D(m), U(s));
    return fpick(x, w, m, dbl, r2);
}

/* ---- conversions between floats and 128-bit integers -------------------------------- */

static uint32_t copy8(L *x, uint32_t r);
static uint32_t pick8(L *x, unsigned cc, uint32_t fl, uint32_t a, uint32_t b);
static uint32_t shd(L *x, unsigned op, uint32_t dst, uint32_t src, uint32_t c);
static uint32_t sh8(L *x, unsigned op, uint32_t a, uint32_t c);
static uint32_t count64(L *x, bool ctz, uint32_t a);
static void neg_if(L *x, uint32_t *lo, uint32_t *hi, uint32_t s);

/* fcvt of float a (w bytes) to an i128 (lo, hi), toward zero. Below 2^63 in magnitude the
 * 64-bit conversion, sign-extended; from there on x is a whole number, its mantissa shifted
 * left by its exponent less the mantissa's bits (11 to 75 at f64, 40 to 104 at f32), then
 * negated when x is. No branch: both made, the exponent picks. */
static void lower_fcvt128(L *x, uint32_t n, uint32_t a, unsigned w, bool sg, bool nt, uint32_t *lo, uint32_t *hi) {
    if (!nt) fcvt_checks(x, n, a, w, 128, sg);
    unsigned mb = w == 4 ? 23 : 52, bias = w == 4 ? 127 : 1023, ew = w == 4 ? 0xff : 0x7ff;
    uint32_t sl = newreg(x, 8, M_RC_INT);
    emit(x, w == 4 ? T_X64_CVTTSS2SI : T_X64_CVTTSD2SI, 8, 0, (const m_opnd[]){D(sl), U(a)}, 2);
    uint32_t sh = two_imm(x, T_X64_SAR, 8, sl, 63);
    uint32_t bits = newreg(x, w, M_RC_INT); /* movd clears the top half */
    E(x, MOVXG, w, 0, D(bits), U(a));
    uint32_t e = two_imm(x, T_X64_AND, 8, two_imm(x, T_X64_SHR, 8, bits, mb), ew);
    uint32_t one = kreg(x, 8, 1ull << mb);
    uint32_t mant = two(x, T_X64_OR, 8, two(x, T_X64_AND, 8, bits, kreg(x, 8, (1ull << mb) - 1), 8), one, 8);
    uint32_t c = two_imm(x, T_X64_SUB, 8, e, bias + mb), z = kreg(x, 8, 0), fl = newreg(x, 0, M_RC_FLAGS);
    uint32_t h1 = shd(x, T_X64_SHLD, z, mant, c), l1 = sh8(x, T_X64_SHL, mant, c);
    E(x, TEST, 8, 0, U(c), m_imm(64), m_flags_def(fl));
    uint32_t bh = pick8(x, T_CC_NE, fl, h1, l1), bl = pick8(x, T_CC_NE, fl, l1, kreg(x, 8, 0));
    if (sg) { /* the sign: the float's top bit, as all ones or zeros */
        uint32_t s = two_imm(x, T_X64_SAR, 8, two_imm(x, T_X64_SHL, 8, bits, 64 - 8 * w), 63);
        neg_if(x, &bl, &bh, s);
    }
    uint32_t fe = newreg(x, 0, M_RC_FLAGS);
    E(x, CMP, 8, 0, U(e), m_imm(bias + 63), m_flags_def(fe));
    *lo = pick8(x, T_CC_B, fe, bl, sl);
    *hi = pick8(x, T_CC_B, fe, bh, sh);
}

/* itof of the i128 (lo, hi) to a w-byte float. A value that fits 64 signed bits converts as
 * such. Else its magnitude m (2^63 or more) is shifted right by c = 65 - clz(high half) to
 * 63 bits, the bits shifted out kept as a sticky low bit, converted (the one rounding, with
 * 40 bits or more beyond any mantissa) and multiplied by 2^c exactly (an f32 past its range
 * becomes infinity, as rounding says); the sign put back. No branch: both made, then picked. */
static uint32_t lower_itof128(L *x, uint32_t lo, uint32_t hi, unsigned w, bool sg) {
    unsigned cvt = w == 4 ? T_X64_CVTSI2SS : T_X64_CVTSI2SD, mb = w == 4 ? 23 : 52, bias = w == 4 ? 127 : 1023;
    uint32_t direct = newreg(x, w, M_RC_FLOAT), ff = newreg(x, 0, M_RC_FLAGS);
    emit(x, cvt, 8, 0, (const m_opnd[]){D(direct), U(lo)}, 2);
    /* fits: hi is lo's sign extension (signed), hi and lo's top bit 0 (unsigned) */
    uint32_t d = sg ? two(x, T_X64_XOR, 8, hi, two_imm(x, T_X64_SAR, 8, lo, 63), 8)
                    : two(x, T_X64_OR, 8, hi, two_imm(x, T_X64_SHR, 8, lo, 63), 8);
    uint32_t ml = lo, mh = hi, s = M_NONE;
    if (sg) {
        s = two_imm(x, T_X64_SAR, 8, hi, 63);
        neg_if(x, &ml, &mh, s);
    }
    uint32_t lz = count64(x, false, mh), c = two(x, T_X64_SUB, 8, kreg(x, 8, 65), lz, 8), fl = newreg(x, 0, M_RC_FLAGS);
    uint32_t l1 = shd(x, T_X64_SHRD, ml, mh, c), h1 = sh8(x, T_X64_SHR, mh, c);
    /* the bits shifted out: the low c of m */
    uint32_t k = two_imm(x, T_X64_SUB, 8, sh8(x, T_X64_SHL, kreg(x, 8, 1), c), 1);
    E(x, TEST, 8, 0, U(c), m_imm(64), m_flags_def(fl));
    uint32_t v = pick8(x, T_CC_NE, fl, l1, h1);
    uint32_t mlo = pick8(x, T_CC_NE, fl, k, kreg(x, 8, ~0ull)), mhi = pick8(x, T_CC_NE, fl, kreg(x, 8, 0), k);
    uint32_t losth = two(x, T_X64_AND, 8, mh, mhi, 8), lost = two(x, T_X64_OR, 8, two(x, T_X64_AND, 8, ml, mlo, 8), losth, 8);
    uint32_t fs = newreg(x, 0, M_RC_FLAGS);
    E(x, TEST, 8, 0, U(lost), U(lost), m_flags_def(fs));
    uint32_t st = flag_bit(x, T_CC_NE, fs), st8 = newreg(x, 8, M_RC_INT);
    E(x, MOVZB, 4, 0, D(st8), U(st));
    uint32_t vs = two(x, T_X64_OR, 8, v, st8, 8), f = newreg(x, w, M_RC_FLOAT), p2 = newreg(x, w, M_RC_FLOAT);
    emit(x, cvt, 8, 0, (const m_opnd[]){D(f), U(vs)}, 2);
    E(x, MOVGX, w, 0, D(p2), U(two_imm(x, T_X64_SHL, 8, two_imm(x, T_X64_ADD, 8, c, bias), mb)));
    uint32_t scaled = fop(x, T_X64_FMUL, w, f, p2), sb = newreg(x, w, M_RC_INT), db = newreg(x, w, M_RC_INT);
    E(x, MOVXG, w, 0, D(sb), U(scaled));
    E(x, MOVXG, w, 0, D(db), U(direct));
    if (sg) sb = two(x, T_X64_XOR, w, sb, two(x, T_X64_AND, w, s, kreg(x, w, 1ull << (8 * w - 1)), w), w);
    E(x, TEST, 8, 0, U(d), U(d), m_flags_def(ff));
    uint32_t rb = newreg(x, w, M_RC_INT), r = newreg(x, w, M_RC_FLOAT);
    E(x, CMOVCC, w, T_CC_E, DT(rb), U(sb), U(db), m_flags_use(ff));
    E(x, MOVGX, w, 0, D(r), U(rb));
    return r;
}

static bool lower_float(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty;
    uint32_t res = ni->res;
    switch (op) {
    case G_CONST: {
        const g_const *c = g_mod_const(x->g, ni->aux);
        bind(x, res, fconst(x, (unsigned)bytes_of(t), c->lo));
        return true;
    }
    case G_FADD:
    case G_FSUB:
    case G_FMUL:
    case G_FDIV: {
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        unsigned mop = op == G_FADD ? T_X64_FADD : op == G_FSUB ? T_X64_FSUB : op == G_FMUL ? T_X64_FMUL : T_X64_FDIV;
        bind(x, res, fop(x, mop, (unsigned)bytes_of(t), a, b));
        return true;
    }
    case G_FMIN:
    case G_FMAX: {
        /* mins / maxs give the second operand for two zeros or a NaN: where the two are
         * equal, take a | b (min: -0 below +0) or a & b (max); where unordered, a + b */
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        unsigned w = (unsigned)bytes_of(t);
        bool mn = op == G_FMIN;
        uint32_t m = fop(x, mn ? T_X64_FMIN : T_X64_FMAX, w, a, b);
        uint32_t eq = fmask(x, w, 0, a, b);
        uint32_t ab = fop(x, mn ? T_X64_ORP : T_X64_ANDP, w, a, b);
        uint32_t z = fpick(x, w, eq, ab, m);
        uint32_t un = fmask(x, w, 3, a, b);
        uint32_t nan = fop(x, T_X64_FADD, w, a, b);
        bind(x, res, fpick(x, w, un, nan, z));
        return true;
    }
    case G_FSQRT: {
        uint32_t a = arg(x, ni, 0, n), r = newreg(x, (unsigned)bytes_of(t), M_RC_FLOAT);
        if (failed(x)) return false;
        E(x, FSQRT, (unsigned)bytes_of(t), 0, D(r), U(a));
        bind(x, res, r);
        return true;
    }
    case G_FNEG:
    case G_FABS: { /* the sign bit flipped, or cleared */
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        unsigned w = (unsigned)bytes_of(t);
        uint64_t sign = 1ull << (8 * w - 1);
        uint32_t k = fconst(x, w, op == G_FNEG ? sign : (sign - 1) | sign >> 1);
        bind(x, res, fop(x, op == G_FNEG ? T_X64_XORP : T_X64_ANDP, w, a, k));
        return true;
    }
    case G_FCMP: {
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n), fl = newreg(x, 0, M_RC_FLAGS);
        if (failed(x)) return false;
        unsigned w = (unsigned)bytes_of(ty_of(x, g_mod_arg(x->g, ni, 0))), cc, cc2;
        bool swap, both;
        fcmp_how(ni->sub, &swap, &cc, &cc2, &both);
        fflags(x, w, swap ? b : a, swap ? a : b, fl);
        uint32_t r = flag_bit(x, cc, fl);
        if (cc2 != T_NCC) r = two(x, both ? T_X64_AND : T_X64_OR, 4, r, flag_bit(x, cc2, fl), 1);
        bind(x, res, r);
        return true;
    }
    case G_SELECT: { /* a mask from the condition: the floats never pass through an integer register */
        uint32_t c = arg(x, ni, 0, n), a = arg(x, ni, 1, n), b = arg(x, ni, 2, n);
        if (failed(x)) return false;
        unsigned w = (unsigned)bytes_of(t);
        uint32_t s = sx(x, c, G_TY_I1, 8), m = newreg(x, w, M_RC_FLOAT);
        E(x, MOVGX, w == 4 ? 4 : 8, 0, D(m), U(s));
        if (w == 16) m = fop(x, T_X64_PUNPCKLQDQ, 16, m, m);
        bind(x, res, fpick(x, w, m, a, b));
        return true;
    }
    case G_FCVT_S:
    case G_FCVT_U: {
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        unsigned w = (unsigned)bytes_of(ty_of(x, g_mod_arg(x->g, ni, 0)));
        if (is_wide(t)) {
            uint32_t lo, hi;
            lower_fcvt128(x, n, a, w, op == G_FCVT_S, (ni->flags & G_NF_NT) != 0, &lo, &hi);
            bind2(x, res, lo, hi);
            return !failed(x);
        }
        bind(x, res, lower_fcvt(x, n, a, w, t, op == G_FCVT_S, (ni->flags & G_NF_NT) != 0));
        return true;
    }
    case G_ITOF_S:
    case G_ITOF_U: {
        g_ty it = ty_of(x, g_mod_arg(x->g, ni, 0));
        if (is_wide(it)) {
            uint32_t lo, hi;
            if (!pair(x, g_mod_arg(x->g, ni, 0), &lo, &hi)) return false;
            bind(x, res, lower_itof128(x, lo, hi, (unsigned)bytes_of(t), op == G_ITOF_S));
            return !failed(x);
        }
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        bind(x, res, lower_itof(x, a, it, (unsigned)bytes_of(t), op == G_ITOF_S));
        return true;
    }
    case G_FEXT:
    case G_FTRUNC: {
        uint32_t a = arg(x, ni, 0, n), r = newreg(x, op == G_FEXT ? 8 : 4, M_RC_FLOAT);
        if (failed(x)) return false;
        if (op == G_FEXT) E(x, CVTSS2SD, 8, 0, D(r), U(a));
        else E(x, CVTSD2SS, 4, 0, D(r), U(a));
        bind(x, res, r);
        return true;
    }
    case G_BITCAST: { /* movd / movq; movd to a general register clears its top half */
        g_ty from = ty_of(x, g_mod_arg(x->g, ni, 0));
        if (bytes_of(t) <= 0 || bytes_of(from) <= 0) return refuse(x, n, type_why(bytes_of(t) <= 0 ? t : from));
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        unsigned w = (unsigned)bytes_of(t);
        uint32_t r = newreg(x, w, in_xmm(t) ? M_RC_FLOAT : M_RC_INT);
        if (in_xmm(t)) E(x, MOVGX, w, 0, D(r), U(a));
        else E(x, MOVXG, w, 0, D(r), U(a));
        bind(x, res, r);
        return true;
    }
    case G_LOAD:
    case G_STORE: {
        bool st = op == G_STORE;
        unsigned w = (unsigned)bytes_of(st ? ty_of(x, g_mod_arg(x->g, ni, 1)) : ty_of(x, res));
        m_opnd mo = addr(x, g_mod_arg(x->g, ni, 0), n);
        uint32_t v = st ? arg(x, ni, 1, n) : M_NONE;
        if (failed(x)) return false;
        if (st) {
            E(x, FMOV, w, 0, mo, U(v));
            return true;
        }
        uint32_t r = newreg(x, w, M_RC_FLOAT);
        E(x, FMOV, w, 0, D(r), mo);
        bind(x, res, r);
        return true;
    }
    default: return refuse(x, n, "the lowering has no case for a float operation it says it lowers (a bug)");
    }
}

/* Whether node ni is lowered by lower_float: a float operation, or a constant, select, load
 * or store of a float (or of lanes: they move the same way). */
static bool float_node(const L *x, const g_nodeinfo *ni) {
    switch ((g_op)ni->op) {
    case G_CONST:
    case G_SELECT: return in_xmm((g_ty)ni->ty);
    case G_LOAD: return in_xmm(ty_of(x, ni->res));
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

/* ---- counting bits of 64 ---------------------------------------------------------------- */

/* The set bits of a (8 bytes), into an 8-byte register. No popcnt below x86-64-v2: count in
 * fields of 2, 4 and 8 bits, then sum the bytes. One instruction per statement, so the order
 * does not hang on the compiler. */
static uint32_t pop64(L *x, uint32_t a) {
    uint32_t m1 = kreg(x, 8, 0x5555555555555555ull), m2 = kreg(x, 8, 0x3333333333333333ull);
    uint32_t m4 = kreg(x, 8, 0x0f0f0f0f0f0f0f0full), h = kreg(x, 8, 0x0101010101010101ull);
    uint32_t x1 = two(x, T_X64_AND, 8, two_imm(x, T_X64_SHR, 8, a, 1), m1, 8);
    uint32_t x2 = two(x, T_X64_SUB, 8, a, x1, 8);
    uint32_t lo2 = two(x, T_X64_AND, 8, x2, m2, 8);
    uint32_t hi2 = two(x, T_X64_AND, 8, two_imm(x, T_X64_SHR, 8, x2, 2), m2, 8);
    uint32_t x3 = two(x, T_X64_ADD, 8, lo2, hi2, 8);
    uint32_t x4 = two(x, T_X64_AND, 8, two(x, T_X64_ADD, 8, x3, two_imm(x, T_X64_SHR, 8, x3, 4), 8), m4, 8);
    return two_imm(x, T_X64_SHR, 8, two(x, T_X64_IMUL, 8, x4, h, 8), 56);
}

/* ctz (or clz) of a, 8 bytes, 64 for 0. bsf and bsr of 0 leave their destination undefined, so
 * they never see 0: ctz = bsf(a | 2^63) + (a == 0), clz = 63 - bsr(a | 1) + (a == 0). */
static uint32_t count64(L *x, bool ctz, uint32_t a) {
    uint32_t fl = newreg(x, 0, M_RC_FLAGS);
    E(x, TEST, 8, 0, U(a), U(a), m_flags_def(fl));
    uint32_t z = flag_bit(x, T_CC_E, fl), i = newreg(x, 8, M_RC_INT);
    if (ctz) {
        E(x, BSF, 8, 0, D(i), U(two(x, T_X64_OR, 8, a, kreg(x, 8, 1ull << 63), 8)));
        return two(x, T_X64_ADD, 8, i, z, 8);
    }
    E(x, BSR, 8, 0, D(i), U(two_imm(x, T_X64_OR, 8, a, 1)));
    return two(x, T_X64_ADD, 8, two(x, T_X64_SUB, 8, kreg(x, 8, 63), i, 8), z, 8);
}

/* ---- 128-bit integers -------------------------------------------------------------------- */
/* Two 8-byte halves. Carries go through adc and sbb, shifts through shld and shrd with a cmov
 * on bit 6 of the count (G-IR takes it modulo 128, x86 each half modulo 64). What takes a loop
 * or many instructions (division, the high half of a product, the overflow of one,
 * conversions to and from floats) is not lowered yet. */

static uint32_t copy8(L *x, uint32_t r) {
    uint32_t q = newreg(x, 8, M_RC_INT);
    E(x, MOV, 8, 0, D(q), U(r));
    return q;
}

/* An instruction reading and writing the flags: dst = a op b with carry in from fin. */
static uint32_t carry_op(L *x, unsigned op, uint32_t a, uint32_t b, uint32_t fin, uint32_t fout) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    if (!failed(x))
        ok(x, m_emit(x->m, x->f, x->b, op, 8, 0, (const m_opnd[]){DT(r), U(a), U(b), m_flags_use(fin), m_flags_def(fout)}, 5,
                     x->loc, nullptr));
    return r;
}

/* cmov at 8 bytes: a, or b where cc holds in flags fl. */
static uint32_t pick8(L *x, unsigned cc, uint32_t fl, uint32_t a, uint32_t b) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    E(x, CMOVCC, 8, cc, DT(r), U(a), U(b), m_flags_use(fl));
    return r;
}

/* shld / shrd dst, src by c (in rcx). */
static uint32_t shd(L *x, unsigned op, uint32_t dst, uint32_t src, uint32_t c) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    if (!failed(x))
        ok(x, m_emit(x->m, x->f, x->b, op, 8, 0, (const m_opnd[]){DT(r), U(dst), U(src), m_fixed(U(c), T_RCX)}, 4, x->loc,
                     nullptr));
    return r;
}

/* shl / shr / sar a by c (in rcx), at 8 bytes. */
static uint32_t sh8(L *x, unsigned op, uint32_t a, uint32_t c) {
    uint32_t r = newreg(x, 8, M_RC_INT);
    emit(x, op, 8, 0, (const m_opnd[]){DT(r), U(a), m_fixed(U(c), T_RCX)}, 3);
    return r;
}

/* New block parameters of 8 bytes, n of them, for block b. */
static void params8(L *x, uint32_t b, uint32_t *out, unsigned n) {
    for (unsigned k = 0; k < n; k++) {
        out[k] = newreg(x, 8, M_RC_INT);
        if (!failed(x)) ok(x, m_block_param(x->m, x->f, b, out[k]));
    }
}

/* (lo, hi) ^ s - s: the pair negated where s is all ones, kept where it is 0. */
static void neg_if(L *x, uint32_t *lo, uint32_t *hi, uint32_t s) {
    uint32_t f1 = newreg(x, 0, M_RC_FLAGS), f2 = newreg(x, 0, M_RC_FLAGS);
    uint32_t xl = two(x, T_X64_XOR, 8, *lo, s, 8), xh = two(x, T_X64_XOR, 8, *hi, s, 8); /* both before the carry */
    uint32_t l = two_fl(x, T_X64_SUB, 8, xl, s, 8, f1);
    *hi = carry_op(x, T_X64_SBB, xh, s, f1, f2);
    *lo = l;
}

/* Unsigned a / b and a % b at 128 bits, b not 0; q and r get (lo, hi). Where b's high half is
 * 0, two 64-bit divisions: the high half by b, then its remainder and the low half (the
 * remainder is below b, so the second never faults). Else the quotient fits in 64 bits and
 * the remainder starts as the high half (below b); 64 rounds of restoring division bring in
 * the low half's bits from the top, r = 2r + bit by one add and two adc. r never passes 128
 * bits: before round i it is at most the dividend's top 64 + i bits, below 2^127. */
static void udiv128(L *x, uint32_t al, uint32_t ah, uint32_t bl, uint32_t bh, uint32_t q[2], uint32_t r[2]) {
    uint32_t fast = newblock(x), slow = newblock(x), loop = newblock(x), again = newblock(x), out = newblock(x);
    uint32_t done = newblock(x), fl = newreg(x, 0, M_RC_FLAGS), res[4], lp[5];
    params8(x, done, res, 4);
    params8(x, loop, lp, 5);
    if (failed(x)) return;
    E(x, TEST, 8, 0, U(bh), U(bh), m_flags_def(fl));
    E(x, JCC, 0, T_CC_NE, m_blockop(slow, M_NONE, 0), m_flags_use(fl));
    E(x, JMP, 0, 0, m_blockop(fast, M_NONE, 0));
    x->b = fast;
    {
        uint32_t z = kreg(x, 8, 0), q1 = newreg(x, 8, M_RC_INT), r1 = newreg(x, 8, M_RC_INT);
        uint32_t q0 = newreg(x, 8, M_RC_INT), r0 = newreg(x, 8, M_RC_INT);
        E(x, DIV, 8, 0, m_fixed(D(q1), T_RAX), m_fixed(D(r1), T_RDX), m_fixed(U(ah), T_RAX), m_fixed(U(z), T_RDX), U(bl));
        E(x, DIV, 8, 0, m_fixed(D(q0), T_RAX), m_fixed(D(r0), T_RDX), m_fixed(U(al), T_RAX), m_fixed(U(r1), T_RDX), U(bl));
        uint32_t z2 = kreg(x, 8, 0);
        E(x, JMP, 0, 0, to_block(x, done, (const uint32_t[]){q0, q1, r0, z2}, 4));
    }
    x->b = slow;
    {
        uint32_t z = kreg(x, 8, 0), z2 = kreg(x, 8, 0), k = kreg(x, 8, 64), ah1 = copy8(x, ah), al1 = copy8(x, al);
        E(x, JMP, 0, 0, to_block(x, loop, (const uint32_t[]){ah1, z, al1, z2, k}, 5));
    }
    x->b = loop; /* lp: remainder lo, hi, the dividend's bits left, quotient, rounds left */
    uint32_t f1 = newreg(x, 0, M_RC_FLAGS), f2 = newreg(x, 0, M_RC_FLAGS), f3 = newreg(x, 0, M_RC_FLAGS);
    uint32_t a2 = two_fl(x, T_X64_ADD, 8, lp[2], lp[2], 8, f1);
    uint32_t rl = carry_op(x, T_X64_ADC, lp[0], lp[0], f1, f2), rh = carry_op(x, T_X64_ADC, lp[1], lp[1], f2, f3);
    uint32_t f4 = newreg(x, 0, M_RC_FLAGS), f5 = newreg(x, 0, M_RC_FLAGS);
    uint32_t tl = two_fl(x, T_X64_SUB, 8, rl, bl, 8, f4), th = carry_op(x, T_X64_SBB, rh, bh, f4, f5);
    /* no borrow: r >= b, subtract and put a 1 in the quotient */
    uint32_t nl = pick8(x, T_CC_AE, f5, rl, tl), nh = pick8(x, T_CC_AE, f5, rh, th);
    uint32_t take = flag_bit(x, T_CC_AE, f5), take8 = newreg(x, 8, M_RC_INT);
    E(x, MOVZB, 4, 0, D(take8), U(take)); /* the bit, as a whole register */
    uint32_t nq = two(x, T_X64_ADD, 8, two(x, T_X64_ADD, 8, lp[3], lp[3], 8), take8, 8);
    uint32_t f7 = newreg(x, 0, M_RC_FLAGS), ni2 = two_fl(x, T_X64_SUB, 8, lp[4], kreg(x, 8, 1), 8, f7);
    E(x, JCC, 0, T_CC_NE, m_blockop(again, M_NONE, 0), m_flags_use(f7));
    E(x, JMP, 0, 0, m_blockop(out, M_NONE, 0));
    x->b = again;
    E(x, JMP, 0, 0, to_block(x, loop, (const uint32_t[]){nl, nh, a2, nq, ni2}, 5));
    x->b = out;
    {
        uint32_t z = kreg(x, 8, 0);
        E(x, JMP, 0, 0, to_block(x, done, (const uint32_t[]){nq, z, nl, nh}, 4));
    }
    x->b = done;
    q[0] = res[0], q[1] = res[1], r[0] = res[2], r[1] = res[3];
}

/* The 256-bit product of a and b, unsigned, into w[0..4) from the low word up: four 64-bit
 * muls, al·bl + (al·bh + ah·bl)·2^64 + ah·bh·2^128, summed by two add/adc chains. */
static void mul256(L *x, uint32_t al, uint32_t ah, uint32_t bl, uint32_t bh, uint32_t w[4]) {
    uint32_t p[4][2]; /* al·bl, al·bh, ah·bl, ah·bh: (low, high) */
    const uint32_t ms[4][2] = {{al, bl}, {al, bh}, {ah, bl}, {ah, bh}};
    for (unsigned k = 0; k < 4; k++) {
        p[k][0] = newreg(x, 8, M_RC_INT), p[k][1] = newreg(x, 8, M_RC_INT);
        E(x, MUL1, 8, 0, m_fixed(D(p[k][0]), T_RAX), m_fixed(D(p[k][1]), T_RDX), m_fixed(U(ms[k][0]), T_RAX), U(ms[k][1]));
    }
    uint32_t z = kreg(x, 8, 0), f[6];
    for (unsigned k = 0; k < 6; k++) f[k] = newreg(x, 0, M_RC_FLAGS);
    /* word 1 = p0h + p1l + p2l; word 2 = p1h + p3l + p2h; word 3 = p3h, each with the carries */
    uint32_t a1 = two_fl(x, T_X64_ADD, 8, p[0][1], p[1][0], 8, f[0]);
    uint32_t a2 = carry_op(x, T_X64_ADC, p[1][1], p[3][0], f[0], f[1]);
    uint32_t a3 = carry_op(x, T_X64_ADC, p[3][1], z, f[1], f[2]);
    w[1] = two_fl(x, T_X64_ADD, 8, a1, p[2][0], 8, f[3]);
    w[2] = carry_op(x, T_X64_ADC, a2, p[2][1], f[3], f[4]);
    w[3] = carry_op(x, T_X64_ADC, a3, z, f[4], f[5]);
    w[0] = p[0][0];
}

/* (al, ah) - (bl, bh) */
static void sub128(L *x, uint32_t *al, uint32_t *ah, uint32_t bl, uint32_t bh) {
    uint32_t f1 = newreg(x, 0, M_RC_FLAGS), f2 = newreg(x, 0, M_RC_FLAGS);
    uint32_t l = two_fl(x, T_X64_SUB, 8, *al, bl, 8, f1);
    *ah = carry_op(x, T_X64_SBB, *ah, bh, f1, f2);
    *al = l;
}

/* ---- lanes ------------------------------------------------------------------------------ */

/* Lanes live in one xmm register, lane 0 lowest, every bit defined. SSE2 alone: what it lacks
 * (a multiply of bytes, doublewords or quadwords, a comparison of quadwords, an unsigned one,
 * a shuffle of bytes) is made of what it has. */

#define V(op, a, b) fop(x, T_X64_##op, 16, a, b)

/* A packed row that takes an immediate: a shift (its dst is its src) or a pshufd. */
static uint32_t vk(L *x, unsigned op, uint32_t a, unsigned k) {
    uint32_t r = newreg(x, 16, M_RC_FLOAT);
    m_opnd d = op == T_X64_PSHUFD ? D(r) : DT(r);
    emit(x, op, 16, 0, (const m_opnd[]){d, U(a), m_imm(k)}, 3);
    return r;
}

/* A general register's low w bytes (4 or 8) in lane 0, zeros above. */
static uint32_t from_gpr(L *x, uint32_t r, unsigned w) {
    uint32_t v = newreg(x, 16, M_RC_FLOAT);
    E(x, MOVGX, w, 0, D(v), U(r));
    return v;
}

static uint32_t vconst(L *x, lane_k k) {
    if (k.lo == k.hi && (k.lo == 0 || k.lo == ~0ull)) {
        uint32_t r = newreg(x, 16, M_RC_FLOAT);
        if (k.lo) E(x, VONES, 16, 0, D(r));
        else E(x, VZERO, 16, 0, D(r));
        return r;
    }
    if (k.lo == k.hi && k.lo >> 32 == (k.lo & 0xffffffff)) {
        uint32_t w = kreg(x, 4, k.lo & 0xffffffff);
        return vk(x, T_X64_PSHUFD, from_gpr(x, w, 4), 0);
    }
    uint32_t gl = kreg(x, 8, k.lo);
    uint32_t lo = from_gpr(x, gl, 8);
    if (k.hi == 0) return lo;
    if (k.hi == k.lo) return V(PUNPCKLQDQ, lo, lo);
    uint32_t gh = kreg(x, 8, k.hi);
    uint32_t hi = from_gpr(x, gh, 8);
    return V(PUNPCKLQDQ, lo, hi);
}

/* The constant with v in every lane of n bytes. */
static uint32_t vconst_all(L *x, unsigned n, uint64_t v) {
    uint64_t w = n == 8 ? v : v & ((1ull << (8 * n)) - 1);
    for (unsigned b = n; b < 8; b *= 2) w |= w << (8 * b);
    return vconst(x, (lane_k){w, w});
}

/* Lane 0 (n bytes) of v in every lane. */
static uint32_t splat0(L *x, uint32_t v, unsigned n) {
    if (n == 1) v = V(PUNPCKLBW, v, v);
    if (n <= 2) v = V(PUNPCKLWD, v, v);
    return n == 8 ? V(PUNPCKLQDQ, v, v) : vk(x, T_X64_PSHUFD, v, 0);
}

static uint32_t vnot(L *x, uint32_t v) {
    uint32_t ones = vconst(x, (lane_k){~0ull, ~0ull});
    return V(PXOR, v, ones);
}

/* m ? a : b, bit by bit. */
static uint32_t vpick(L *x, uint32_t m, uint32_t a, uint32_t b) {
    uint32_t ya = V(PAND, m, a);
    uint32_t nb = V(PANDN, m, b);
    return V(POR, ya, nb);
}

static uint32_t vmul(L *x, unsigned n, uint32_t a, uint32_t b) {
    if (n == 2) return V(PMULLW, a, b);
    if (n == 1) { /* the even bytes as words; the odd ones as the high bytes of words */
        uint32_t m = vconst_all(x, 2, 0xff);
        uint32_t p = V(PMULLW, a, b);
        uint32_t even = V(PAND, p, m);
        uint32_t ah = vk(x, T_X64_PSRLW, a, 8);
        uint32_t bh = V(PANDN, m, b);
        uint32_t odd = V(PMULLW, ah, bh);
        return V(POR, even, odd);
    }
    if (n == 4) { /* lanes 0 and 2, then 1 and 3, as 64-bit products; their low halves back in order */
        uint32_t even = V(PMULUDQ, a, b);
        uint32_t ah = vk(x, T_X64_PSRLQ, a, 32);
        uint32_t bh = vk(x, T_X64_PSRLQ, b, 32);
        uint32_t odd = V(PMULUDQ, ah, bh);
        uint32_t e = vk(x, T_X64_PSHUFD, even, 0x08);
        uint32_t o = vk(x, T_X64_PSHUFD, odd, 0x08);
        return V(PUNPCKLDQ, e, o);
    }
    /* al * bl + ((ah * bl + al * bh) << 32) */
    uint32_t ah = vk(x, T_X64_PSRLQ, a, 32);
    uint32_t bh = vk(x, T_X64_PSRLQ, b, 32);
    uint32_t p1 = V(PMULUDQ, ah, b);
    uint32_t p2 = V(PMULUDQ, a, bh);
    uint32_t mid = V(PADDQ, p1, p2);
    uint32_t top = vk(x, T_X64_PSLLQ, mid, 32);
    uint32_t low = V(PMULUDQ, a, b);
    return V(PADDQ, low, top);
}

static uint32_t veq(L *x, unsigned n, uint32_t a, uint32_t b) {
    if (n < 8) return fop(x, n == 1 ? T_X64_PCMPEQB : n == 2 ? T_X64_PCMPEQW : T_X64_PCMPEQD, 16, a, b);
    uint32_t e = V(PCMPEQD, a, b);
    uint32_t s = vk(x, T_X64_PSHUFD, e, 0xb1); /* the other half of each lane */
    return V(PAND, e, s);
}

/* a > b, signed. */
static uint32_t vgt(L *x, unsigned n, uint32_t a, uint32_t b) {
    if (n < 8) return fop(x, n == 1 ? T_X64_PCMPGTB : n == 2 ? T_X64_PCMPGTW : T_X64_PCMPGTD, 16, a, b);
    /* the high halves decide; where they are equal, b - a borrows out of its low half exactly
     * when a is above b, and its high half is then all ones, else 0 */
    uint32_t e = V(PCMPEQD, a, b);
    uint32_t d = V(PSUBQ, b, a);
    uint32_t ed = V(PAND, e, d);
    uint32_t g = V(PCMPGTD, a, b);
    uint32_t r = V(POR, ed, g);
    return vk(x, T_X64_PSHUFD, r, 0xf5);
}

static uint32_t vicmp(L *x, unsigned p, unsigned n, uint32_t a, uint32_t b) {
    if (p == G_ICMP_EQ) return veq(x, n, a, b);
    if (p == G_ICMP_NE) return vnot(x, veq(x, n, a, b));
    bool uns = p >= G_ICMP_ULT;
    unsigned q = uns ? p - G_ICMP_ULT + G_ICMP_SLT : p;
    bool swap = q == G_ICMP_SLT || q == G_ICMP_SGE, neg = q == G_ICMP_SLE || q == G_ICMP_SGE; /* of a > b */
    if (swap) {
        uint32_t t = a;
        a = b;
        b = t;
    }
    if (uns && n == 1) { /* a <= b where the smaller is a */
        uint32_t mn = V(PMINUB, a, b);
        uint32_t le = V(PCMPEQB, mn, a);
        return neg ? le : vnot(x, le);
    }
    if (uns) { /* with the sign bit turned over the order is the signed one */
        uint32_t k = vconst_all(x, n, 1ull << (8 * n - 1));
        a = V(PXOR, a, k);
        b = V(PXOR, b, k);
    }
    uint32_t r = vgt(x, n, a, b);
    return neg ? vnot(x, r) : r;
}

static uint32_t vfmask(L *x, unsigned op, unsigned pred, uint32_t a, uint32_t b) {
    uint32_t r = newreg(x, 16, M_RC_FLOAT);
    emit(x, op, 16, 0, (const m_opnd[]){DT(r), U(a), U(b), m_imm(pred)}, 4);
    return r;
}

static uint32_t vfcmp(L *x, unsigned p, unsigned n, uint32_t a, uint32_t b) {
    enum { EQ, LT, LE, UNORD, NEQ, NLT, NLE, ORD }; /* cmpps's */
    static const struct { uint8_t pred; bool swap; } how[G_FCMP_COUNT] = {
        [G_FCMP_OEQ] = {EQ, false},  [G_FCMP_OLT] = {LT, false},  [G_FCMP_OLE] = {LE, false},  [G_FCMP_OGT] = {LT, true},
        [G_FCMP_OGE] = {LE, true},   [G_FCMP_ORD] = {ORD, false}, [G_FCMP_UNE] = {NEQ, false}, [G_FCMP_ULT] = {NLE, true},
        [G_FCMP_ULE] = {NLT, true},  [G_FCMP_UGT] = {NLE, false}, [G_FCMP_UGE] = {NLT, false}, [G_FCMP_UNO] = {UNORD, false},
    };
    unsigned op = n == 4 ? T_X64_CMPPS : T_X64_CMPPD;
    if (p == G_FCMP_ONE || p == G_FCMP_UEQ) { /* two questions */
        uint32_t m = vfmask(x, op, p == G_FCMP_ONE ? NEQ : EQ, a, b);
        uint32_t u = vfmask(x, op, p == G_FCMP_ONE ? ORD : UNORD, a, b);
        return fop(x, p == G_FCMP_ONE ? T_X64_ANDP : T_X64_ORP, 16, m, u);
    }
    return how[p].swap ? vfmask(x, op, how[p].pred, b, a) : vfmask(x, op, how[p].pred, a, b);
}

/* Lane k of v, elements of type e. */
static uint32_t vextract(L *x, uint32_t v, unsigned k, g_ty e) {
    unsigned n = (unsigned)bytes_of(e);
    if (in_xmm(e)) { /* moved down to lane 0 */
        uint32_t r = newreg(x, n, M_RC_FLOAT);
        E(x, PSHUFD, 16, 0, D(r), U(v), m_imm(n == 4 ? k : k ? 0xee : 0x44));
        return r;
    }
    if (n >= 4) {
        uint32_t r = newreg(x, n, M_RC_INT);
        if (k) v = vk(x, T_X64_PSHUFD, v, n == 4 ? k : 0xee);
        E(x, MOVXG, n, 0, D(r), U(v));
        return r;
    }
    uint32_t w = newreg(x, 4, M_RC_INT);
    E(x, PEXTRW, 4, 0, D(w), U(v), m_imm(n == 1 ? k / 2 : k));
    if (n == 2) return as_type(x, w, e);
    return k & 1 ? as_type(x, two_imm(x, T_X64_SHR, 4, w, 8), e) : narrow(x, w, e);
}

static uint32_t pinsrw(L *x, uint32_t v, uint32_t r, unsigned k) {
    uint32_t q = newreg(x, 16, M_RC_FLOAT);
    E(x, PINSRW, 16, 0, DT(q), U(v), U(r), m_imm(k));
    return q;
}

/* v with its lane k replaced by s, of type e. */
static uint32_t vinsert(L *x, uint32_t v, uint32_t s, unsigned k, g_ty e) {
    unsigned n = (unsigned)bytes_of(e);
    if (n == 8) {
        if (!in_xmm(e)) s = from_gpr(x, s, 8);
        if (k) return V(PUNPCKLQDQ, v, s);
        uint32_t top = vk(x, T_X64_PSHUFD, v, 0xee);
        return V(PUNPCKLQDQ, s, top);
    }
    if (n == 4) { /* its two words */
        if (in_xmm(e)) {
            uint32_t g = newreg(x, 4, M_RC_INT);
            E(x, MOVXG, 4, 0, D(g), U(s));
            s = g;
        }
        uint32_t lo = pinsrw(x, v, s, 2 * k);
        uint32_t hs = two_imm(x, T_X64_SHR, 4, s, 16);
        return pinsrw(x, lo, hs, 2 * k + 1);
    }
    if (n == 2) return pinsrw(x, v, s, k);
    uint32_t w = newreg(x, 4, M_RC_INT); /* the word it is half of */
    E(x, PEXTRW, 4, 0, D(w), U(v), m_imm(k / 2));
    uint32_t keep = two_imm(x, T_X64_AND, 4, w, k & 1 ? 0xff : 0xff00);
    if (k & 1) s = two_imm(x, T_X64_SHL, 4, s, 8);
    uint32_t nw = two(x, T_X64_OR, 4, keep, s, 4);
    return pinsrw(x, v, nw, k / 2);
}

static m_opnd mem_byte(L *x, uint32_t base, uint32_t index, int32_t disp) {
    m_mem mm = {.base = base, .index = index, .scale = 1, .disp = disp, .sym = M_NONE, .slot = M_NONE};
    uint32_t k = M_NONE;
    ok(x, m_mem_new(x->m, x->f, &mm, &k));
    return m_memop(k);
}

/* shuffle by a constant order, when one or two instructions do it; M_NONE otherwise. */
static uint32_t vshuffle_k(L *x, uint32_t v, const uint8_t b[16]) {
    bool zero = true, words = true, down = true, up = true, one = b[0] < 16;
    unsigned imm = 0, dn = b[0], un = 0; /* down: byte i is i + dn; up: i - un */
    while (un < 16 && b[un] > 15) un++;
    for (unsigned i = 0; i < 16; i++) {
        zero &= b[i] > 15;
        words &= b[i] < 16 && b[i] % 4 == i % 4 && b[i] / 4 == b[i & ~3u] / 4;
        down &= i + dn < 16 ? b[i] == i + dn : b[i] > 15;
        up &= i < un ? b[i] > 15 : b[i] == i - un;
        one &= b[i] == b[0];
        if (i % 4 == 0) imm |= (unsigned)(b[i] / 4 & 3) << (i / 2);
    }
    if (zero) return vconst(x, (lane_k){0, 0});
    if (words) return imm == 0xe4 ? v : vk(x, T_X64_PSHUFD, v, imm);
    if (down) return vk(x, T_X64_PSRLDQ, v, dn);
    if (up) return vk(x, T_X64_PSLLDQ, v, un);
    if (one) return splat0(x, b[0] ? vk(x, T_X64_PSRLDQ, v, b[0]) : v, 1);
    return M_NONE;
}

/* Each byte of the result the byte of v that idx's names, 0 past 15. SSE2 has no such
 * instruction: through memory, byte by byte. */
static uint32_t vshuffle(L *x, uint32_t v, uint32_t idx_v, uint32_t node) {
    lane_k c;
    bool k = lane_const(x, idx_v, &c);
    uint8_t b[16];
    for (unsigned i = 0; k && i < 16; i++) b[i] = (uint8_t)((i < 8 ? c.lo : c.hi) >> (8 * (i % 8)));
    if (k) {
        uint32_t r = vshuffle_k(x, v, b);
        if (r != M_NONE || failed(x)) return r;
    }
    /* 0: v; 16: zeros; 32: the order; 48: the result */
    uint32_t sl = M_NONE;
    if (!ok(x, m_slot_new(x->m, x->f, 64, 16, &sl))) return M_NONE;
    E(x, FMOV, 16, 0, mem_at(x, M_NONE, M_NONE, sl, 0), U(v));
    uint32_t base = M_NONE;
    if (!k) {
        uint32_t idx = reg(x, idx_v, node);
        uint32_t z = vconst(x, (lane_k){0, 0});
        E(x, FMOV, 16, 0, mem_at(x, M_NONE, M_NONE, sl, 16), U(z));
        uint32_t most = vconst_all(x, 1, 16);
        uint32_t in = V(PMINUB, idx, most); /* 16 and up name a zero */
        E(x, FMOV, 16, 0, mem_at(x, M_NONE, M_NONE, sl, 32), U(in));
        base = newreg(x, 8, M_RC_INT);
        E(x, LEA, 8, 0, D(base), mem_at(x, M_NONE, M_NONE, sl, 0));
    }
    for (int32_t i = 0; i < 16; i++) {
        m_opnd to = mem_at(x, M_NONE, M_NONE, sl, 48 + i);
        if (k && b[i] > 15) {
            E(x, MOV, 1, 0, to, m_imm(0));
            continue;
        }
        m_opnd from;
        if (k) from = mem_at(x, M_NONE, M_NONE, sl, b[i]);
        else {
            uint32_t j = newreg(x, 8, M_RC_INT);
            E(x, MOVZB, 8, 0, D(j), mem_at(x, M_NONE, M_NONE, sl, 32 + i));
            from = mem_byte(x, base, j, 0);
        }
        uint32_t t = newreg(x, 4, M_RC_INT);
        E(x, MOVZB, 4, 0, D(t), from);
        E(x, MOV, 1, 0, to, U(t));
    }
    uint32_t r = newreg(x, 16, M_RC_FLOAT);
    E(x, FMOV, 16, 0, D(r), mem_at(x, M_NONE, M_NONE, sl, 48));
    return r;
}

/* Whether node ni is lowered by lower_lanes: its result or an argument is lanes, and it is not
 * one that moves them whole (load, store, select: lower_float; calls know them). */
static bool lane_node(const L *x, const g_nodeinfo *ni) {
    switch ((g_op)ni->op) {
    case G_CALL: case G_CALLI: case G_LOAD: case G_STORE: case G_SELECT: return false;
    default: break;
    }
    if (ni->nres == 1 && g_ty_is_lane((g_ty)ni->ty)) return true;
    return ni->nargs > 0 && g_ty_is_lane(ty_of(x, g_mod_arg(x->g, ni, 0)));
}

static bool lower_lanes(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty, at = ty_of(x, g_mod_arg(x->g, ni, 0));
    uint32_t res = ni->res, a = M_NONE, b = M_NONE, c = M_NONE;
    if (op == G_BITCAST) {
        lane_k k;
        if (lane_const(x, res, &k)) {
            bind(x, res, vconst(x, k));
            return !failed(x);
        }
        if (is_wide(at)) { /* the halves put together */
            uint32_t lo, hi;
            if (!pair(x, g_mod_arg(x->g, ni, 0), &lo, &hi)) return false;
            uint32_t vl = from_gpr(x, lo, 8);
            uint32_t vh = from_gpr(x, hi, 8);
            bind(x, res, V(PUNPCKLQDQ, vl, vh));
            return !failed(x);
        }
        a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        if (is_wide(t)) {
            uint32_t lo = vextract(x, a, 0, G_TY_I64);
            uint32_t hi = vextract(x, a, 1, G_TY_I64);
            bind2(x, res, lo, hi);
        } else {
            uint32_t r = newreg(x, 16, M_RC_FLOAT);
            E(x, FMOV, 16, 0, D(r), U(a));
            bind(x, res, r);
        }
        return !failed(x);
    }
    a = arg(x, ni, 0, n);
    if (ni->nargs > 1 && op != G_SHUFFLE) b = arg(x, ni, 1, n);
    if (ni->nargs > 2) c = arg(x, ni, 2, n);
    if (failed(x)) return false;
    g_ty e = g_ty_elem(g_ty_is_lane(t) ? t : at);
    unsigned w = (unsigned)bytes_of(e), ix = w == 1 ? 0 : w == 2 ? 1 : w == 4 ? 2 : 3;
    bool d = e == G_TY_F64;
    uint32_t r;
    switch (op) {
    case G_ADD: r = fop(x, T_X64_PADDB + ix, 16, a, b); break; /* b w d q stand in order */
    case G_SUB: r = fop(x, T_X64_PSUBB + ix, 16, a, b); break;
    case G_MUL: r = vmul(x, w, a, b); break;
    case G_AND: r = V(PAND, a, b); break;
    case G_OR: r = V(POR, a, b); break;
    case G_XOR: r = V(PXOR, a, b); break;
    case G_FADD: r = fop(x, d ? T_X64_ADDPD : T_X64_ADDPS, 16, a, b); break;
    case G_FSUB: r = fop(x, d ? T_X64_SUBPD : T_X64_SUBPS, 16, a, b); break;
    case G_FMUL: r = fop(x, d ? T_X64_MULPD : T_X64_MULPS, 16, a, b); break;
    case G_FDIV: r = fop(x, d ? T_X64_DIVPD : T_X64_DIVPS, 16, a, b); break;
    case G_FMIN:
    case G_FMAX: { /* as the scalar ones (lower_float), lane by lane */
        bool mn = op == G_FMIN;
        unsigned cmp = d ? T_X64_CMPPD : T_X64_CMPPS;
        uint32_t m = fop(x, mn ? (d ? T_X64_MINPD : T_X64_MINPS) : (d ? T_X64_MAXPD : T_X64_MAXPS), 16, a, b);
        uint32_t eq = vfmask(x, cmp, 0, a, b);
        uint32_t ab = fop(x, mn ? T_X64_ORP : T_X64_ANDP, 16, a, b);
        uint32_t z = fpick(x, 16, eq, ab, m);
        uint32_t un = vfmask(x, cmp, 3, a, b);
        uint32_t nan = fop(x, d ? T_X64_ADDPD : T_X64_ADDPS, 16, a, b);
        r = fpick(x, 16, un, nan, z);
        break;
    }
    case G_FSQRT:
        r = newreg(x, 16, M_RC_FLOAT);
        emit(x, d ? T_X64_SQRTPD : T_X64_SQRTPS, 16, 0, (const m_opnd[]){D(r), U(a)}, 2);
        break;
    case G_FNEG:
    case G_FABS: {
        uint64_t sign = 1ull << (8 * w - 1);
        uint32_t k = vconst_all(x, w, op == G_FNEG ? sign : sign - 1);
        r = fop(x, op == G_FNEG ? T_X64_XORP : T_X64_ANDP, 16, a, k);
        break;
    }
    case G_VICMP: r = vicmp(x, ni->sub, w, a, b); break;
    case G_VFCMP: r = vfcmp(x, ni->sub, w, a, b); break;
    case G_VSEL: r = vpick(x, a, b, c); break;
    case G_SPLAT: r = splat0(x, in_xmm(e) ? a : from_gpr(x, a, w == 8 ? 8 : 4), w); break;
    case G_EXTRACT: r = vextract(x, a, ni->sub, e); break;
    case G_INSERT: r = vinsert(x, a, b, ni->sub, e); break;
    case G_SHUFFLE: r = vshuffle(x, a, g_mod_arg(x->g, ni, 1), n); break;
    default: return refuse(x, n, "the lowering has no case for an operation on lanes (a bug)");
    }
    bind(x, res, r);
    return !failed(x);
}

/* Whether node ni is lowered by lower_wide: an operation with an i128 result or argument
 * (calls know the pairs themselves). */
static bool wide_node(const L *x, const g_nodeinfo *ni) {
    if (ni->op == G_CALL || ni->op == G_CALLI) return false;
    if (is_wide((g_ty)ni->ty)) return true;
    for (uint32_t k = 0; k < ni->nargs; k++)
        if (is_wide(ty_of(x, g_mod_arg(x->g, ni, k)))) return true;
    return false;
}

static bool lower_wide(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    uint32_t res = ni->res, al = M_NONE, ah = M_NONE, bl = M_NONE, bh = M_NONE;
    g_ty a0 = ni->nargs ? ty_of(x, g_mod_arg(x->g, ni, 0)) : G_TY_ST;
    g_ty a1 = ni->nargs > 1 ? ty_of(x, g_mod_arg(x->g, ni, 1)) : G_TY_ST;
    /* the operands: an i128 as its pair (the others as their kind of operation wants them) */
    if (is_wide(a0) && !pair(x, g_mod_arg(x->g, ni, 0), &al, &ah)) return false;
    if (is_wide(a1) && !pair(x, g_mod_arg(x->g, ni, 1), &bl, &bh)) return false;
    switch (op) {
    case G_CONST: {
        const g_const *c = g_mod_const(x->g, ni->aux);
        uint32_t kh = kreg(x, 8, c->hi);
        bind2(x, res, kreg(x, 8, c->lo), kh);
        return !failed(x);
    }
    case G_ADD:
    case G_SUB:
    case G_ADDO_S:
    case G_ADDO_U:
    case G_SUBO_S:
    case G_SUBO_U: {
        bool sub = op == G_SUB || op == G_SUBO_S || op == G_SUBO_U;
        uint32_t f1 = newreg(x, 0, M_RC_FLAGS), f2 = newreg(x, 0, M_RC_FLAGS);
        uint32_t lo = two_fl(x, sub ? T_X64_SUB : T_X64_ADD, 8, al, bl, 8, f1);
        uint32_t hi = carry_op(x, sub ? T_X64_SBB : T_X64_ADC, ah, bh, f1, f2);
        bind2(x, res, lo, hi);
        if (op != G_ADD && op != G_SUB) bind(x, res + 1, flag_bit(x, op == G_ADDO_S || op == G_SUBO_S ? T_CC_O : T_CC_B, f2));
        return !failed(x);
    }
    case G_AND:
    case G_OR:
    case G_XOR: {
        unsigned mop = op == G_AND ? T_X64_AND : op == G_OR ? T_X64_OR : T_X64_XOR;
        uint32_t vh = two(x, mop, 8, ah, bh, 8);
        bind2(x, res, two(x, mop, 8, al, bl, 8), vh);
        return !failed(x);
    }
    case G_MUL: { /* the low 128 bits: al * bl whole, plus the low halves of the cross products */
        uint32_t lo = newreg(x, 8, M_RC_INT), hi0 = newreg(x, 8, M_RC_INT);
        E(x, MUL1, 8, 0, m_fixed(D(lo), T_RAX), m_fixed(D(hi0), T_RDX), m_fixed(U(al), T_RAX), U(bl));
        uint32_t c1 = two(x, T_X64_IMUL, 8, al, bh, 8), c2 = two(x, T_X64_IMUL, 8, ah, bl, 8);
        bind2(x, res, lo, two(x, T_X64_ADD, 8, two(x, T_X64_ADD, 8, hi0, c1, 8), c2, 8));
        return !failed(x);
    }
    case G_ICMP: {
        unsigned p = ni->sub;
        uint32_t fl = newreg(x, 0, M_RC_FLAGS);
        unsigned cc;
        if (p <= 1) { /* eq, ne: both halves equal */
            uint32_t dh = two(x, T_X64_XOR, 8, ah, bh, 8), d = two(x, T_X64_OR, 8, two(x, T_X64_XOR, 8, al, bl, 8), dh, 8);
            E(x, TEST, 8, 0, U(d), U(d), m_flags_def(fl));
            cc = p == 0 ? T_CC_E : T_CC_NE;
        } else { /* cmp the low halves, sbb the high ones: the flags of the 128-bit subtraction
                  * for l, ge, b, ae; le, g, be, a swap the operands */
            static const unsigned ccs[] = {0, 0, T_CC_L, T_CC_GE, T_CC_L, T_CC_GE, T_CC_B, T_CC_AE, T_CC_B, T_CC_AE};
            bool swap = p == 3 || p == 4 || p == 7 || p == 8;
            uint32_t f1 = newreg(x, 0, M_RC_FLAGS);
            E(x, CMP, 8, 0, U(swap ? bl : al), U(swap ? al : bl), m_flags_def(f1));
            (void)carry_op(x, T_X64_SBB, swap ? bh : ah, swap ? ah : bh, f1, fl);
            cc = ccs[p];
        }
        bind(x, res, flag_bit(x, cc, fl));
        return !failed(x);
    }
    case G_SELECT: {
        uint32_t c = arg(x, ni, 0, n), fl = newreg(x, 0, M_RC_FLAGS), tl, th, el, eh;
        if (failed(x) || !pair(x, g_mod_arg(x->g, ni, 1), &tl, &th) || !pair(x, g_mod_arg(x->g, ni, 2), &el, &eh)) return false;
        E(x, TEST, 4, 0, U(c), U(c), m_flags_def(fl));
        uint32_t vh = pick8(x, T_CC_NE, fl, eh, th);
        bind2(x, res, pick8(x, T_CC_NE, fl, el, tl), vh);
        return !failed(x);
    }
    case G_ZEXT:
    case G_SEXT: {
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        if (op == G_ZEXT) {
            uint32_t zh = kreg(x, 8, 0);
            bind2(x, res, copy8(x, a), zh);
        }
        else {
            uint32_t lo = sx(x, a, a0, 8);
            bind2(x, res, lo, two_imm(x, T_X64_SAR, 8, lo, 63));
        }
        return !failed(x);
    }
    case G_TRUNC: {
        g_ty t = (g_ty)ni->ty;
        uint32_t r = newreg(x, (unsigned)bytes_of(t), M_RC_INT);
        E(x, MOV, opw(t), 0, D(r), U(al));
        bind(x, res, t == G_TY_I64 || t == G_TY_I32 ? r : narrow(x, r, t));
        return !failed(x);
    }
    case G_SHL:
    case G_SHR_S:
    case G_SHR_U: {
        /* the count's low 6 bits shift each half (x86 masks them), bit 6 moves a half across */
        uint32_t c = bl, fl = newreg(x, 0, M_RC_FLAGS), lo, hi, fill;
        if (op == G_SHL) {
            uint32_t h1 = shd(x, T_X64_SHLD, ah, al, c), l1 = sh8(x, T_X64_SHL, al, c);
            fill = kreg(x, 8, 0);
            E(x, TEST, 8, 0, U(c), m_imm(64), m_flags_def(fl));
            hi = pick8(x, T_CC_NE, fl, h1, l1);
            lo = pick8(x, T_CC_NE, fl, l1, fill);
        } else {
            bool sg = op == G_SHR_S;
            uint32_t l1 = shd(x, T_X64_SHRD, al, ah, c), h1 = sh8(x, sg ? T_X64_SAR : T_X64_SHR, ah, c);
            fill = sg ? two_imm(x, T_X64_SAR, 8, ah, 63) : kreg(x, 8, 0);
            E(x, TEST, 8, 0, U(c), m_imm(64), m_flags_def(fl));
            lo = pick8(x, T_CC_NE, fl, l1, h1);
            hi = pick8(x, T_CC_NE, fl, h1, fill);
        }
        bind2(x, res, lo, hi);
        return !failed(x);
    }
    case G_ROTL: { /* bit 6 of the count swaps the halves, its low 6 bits rotate both */
        uint32_t c = bl, fl = newreg(x, 0, M_RC_FLAGS);
        E(x, TEST, 8, 0, U(c), m_imm(64), m_flags_def(fl));
        uint32_t sl = pick8(x, T_CC_NE, fl, al, ah), sh = pick8(x, T_CC_NE, fl, ah, al);
        uint32_t vh = shd(x, T_X64_SHLD, sh, sl, c);
        bind2(x, res, shd(x, T_X64_SHLD, sl, sh, c), vh);
        return !failed(x);
    }
    case G_POPCNT: {
        uint32_t zh = kreg(x, 8, 0), ph = pop64(x, ah);
        bind2(x, res, two(x, T_X64_ADD, 8, pop64(x, al), ph, 8), zh);
        return !failed(x);
    }
    case G_CLZ:
    case G_CTZ: { /* the count of the half that decides, or 64 + the other's */
        bool ctz = op == G_CTZ;
        uint32_t first = ctz ? al : ah, second = ctz ? ah : al, fl = newreg(x, 0, M_RC_FLAGS);
        uint32_t c1 = count64(x, ctz, first), c2 = two_imm(x, T_X64_ADD, 8, count64(x, ctz, second), 64);
        E(x, TEST, 8, 0, U(first), U(first), m_flags_def(fl));
        uint32_t zh = kreg(x, 8, 0);
        bind2(x, res, pick8(x, T_CC_E, fl, c1, c2), zh);
        return !failed(x);
    }
    case G_BSWAP: {
        uint32_t lo = newreg(x, 8, M_RC_INT), hi = newreg(x, 8, M_RC_INT);
        E(x, BSWAP, 8, 0, DT(lo), U(ah));
        E(x, BSWAP, 8, 0, DT(hi), U(al));
        bind2(x, res, lo, hi);
        return !failed(x);
    }
    case G_LOAD:
    case G_STORE: { /* two 8-byte moves, low half first */
        uint32_t p = arg(x, ni, 0, n);
        if (failed(x)) return false;
        if (op == G_STORE) {
            E(x, MOV, 8, 0, mem_at(x, p, M_NONE, M_NONE, 0), U(bl));
            E(x, MOV, 8, 0, mem_at(x, p, M_NONE, M_NONE, 8), U(bh));
            return !failed(x);
        }
        uint32_t lo = newreg(x, 8, M_RC_INT), hi = newreg(x, 8, M_RC_INT);
        E(x, MOV, 8, 0, D(lo), mem_at(x, p, M_NONE, M_NONE, 0));
        E(x, MOV, 8, 0, D(hi), mem_at(x, p, M_NONE, M_NONE, 8));
        bind2(x, res, lo, hi);
        return !failed(x);
    }
    case G_MULHI_S:
    case G_MULHI_U:
    case G_MULO_S:
    case G_MULO_U: {
        /* the unsigned product; signed, its high half less b where a < 0 and a where b < 0 */
        bool sg = op == G_MULHI_S || op == G_MULO_S, hi_only = op == G_MULHI_S || op == G_MULHI_U;
        uint32_t w[4];
        mul256(x, al, ah, bl, bh, w);
        if (sg) {
            uint32_t sa = two_imm(x, T_X64_SAR, 8, ah, 63), sb = two_imm(x, T_X64_SAR, 8, bh, 63);
            uint32_t t1l = two(x, T_X64_AND, 8, bl, sa, 8), t1h = two(x, T_X64_AND, 8, bh, sa, 8);
            uint32_t t2l = two(x, T_X64_AND, 8, al, sb, 8), t2h = two(x, T_X64_AND, 8, ah, sb, 8);
            sub128(x, &w[2], &w[3], t1l, t1h);
            sub128(x, &w[2], &w[3], t2l, t2h);
        }
        if (hi_only) {
            bind2(x, res, w[2], w[3]);
            return !failed(x);
        }
        /* overflow: the high half is not what the low half extends to (0, or its sign when signed) */
        uint32_t e = sg ? two_imm(x, T_X64_SAR, 8, w[1], 63) : kreg(x, 8, 0), fl = newreg(x, 0, M_RC_FLAGS);
        uint32_t dh = two(x, T_X64_XOR, 8, w[3], e, 8), d = two(x, T_X64_OR, 8, two(x, T_X64_XOR, 8, w[2], e, 8), dh, 8);
        E(x, TEST, 8, 0, U(d), U(d), m_flags_def(fl));
        bind2(x, res, w[0], w[1]);
        bind(x, res + 1, flag_bit(x, T_CC_NE, fl));
        return !failed(x);
    }
    case G_DIV_S:
    case G_DIV_U:
    case G_REM_S:
    case G_REM_U: {
        bool sg = op == G_DIV_S || op == G_REM_S, rem = op == G_REM_S || op == G_REM_U;
        if (!(ni->flags & G_NF_NT)) { /* the traps: a divisor of 0, and signed MIN / -1 */
            bool zero, minus1;
            div_traps(x, g_mod_arg(x->g, ni, 1), &zero, &minus1);
            if (zero) {
                uint32_t fz = newreg(x, 0, M_RC_FLAGS);
                two_fl(x, T_X64_OR, 8, bl, bh, 8, fz);
                trap_when(x, T_CC_E, fz, G_NONE, n);
            }
            if (sg && minus1) {
                uint32_t m1 = kreg(x, 8, ~0ull), fo = newreg(x, 0, M_RC_FLAGS);
                uint32_t t1 = two(x, T_X64_OR, 8, al, two(x, T_X64_XOR, 8, ah, kreg(x, 8, 1ull << 63), 8), 8);
                uint32_t t2h = two(x, T_X64_XOR, 8, bh, m1, 8), t2 = two(x, T_X64_OR, 8, two(x, T_X64_XOR, 8, bl, m1, 8), t2h, 8);
                two_fl(x, T_X64_OR, 8, t1, t2, 8, fo);
                trap_when(x, T_CC_E, fo, G_NONE, n);
            }
        }
        if (failed(x)) return false;
        /* signed: divide the magnitudes; the quotient takes the sign of a ^ b, the remainder a's */
        uint32_t sa = M_NONE, sq = M_NONE;
        if (sg) {
            sa = two_imm(x, T_X64_SAR, 8, ah, 63);
            uint32_t sb = two_imm(x, T_X64_SAR, 8, bh, 63);
            sq = two(x, T_X64_XOR, 8, sa, sb, 8);
            neg_if(x, &al, &ah, sa);
            neg_if(x, &bl, &bh, sb);
        }
        uint32_t q[2], r[2];
        udiv128(x, al, ah, bl, bh, q, r);
        if (failed(x)) return false;
        uint32_t *v = rem ? r : q;
        if (sg) neg_if(x, &v[0], &v[1], rem ? sa : sq);
        bind2(x, res, v[0], v[1]);
        return !failed(x);
    }
    default: return refuse(x, n, "the lowering has no case for an i128 operation it says it lowers (a bug)");
    }
}

/* ---- atomics ---------------------------------------------------------------------------- */
/* x86-64 is TSO: a plain load is an acquire load and a plain store a release store, so aload
 * is mov and astore is mov but for seq_cst, which takes xchg (a locked write: the later loads
 * of this thread wait for it). armw add and sub are lock xadd, xchg is xchg, and, or and xor
 * a lock cmpxchg loop; acas is lock cmpxchg; fence seq_cst is mfence, the others order
 * nothing the CPU would reorder. lowend reorders no memory access across another. Narrow
 * values stay zero-extended: the register each row writes at the narrow width is one that
 * held a zero-extended value. */

static uint32_t load_int(L *x, uint32_t p, int nb) {
    uint32_t r = newreg(x, (unsigned)nb, M_RC_INT);
    m_opnd mo = mem_at(x, p, M_NONE, M_NONE, 0);
    if (nb == 1) E(x, MOVZB, 4, 0, D(r), mo);
    else if (nb == 2) E(x, MOVZW, 4, 0, D(r), mo);
    else E(x, MOV, (unsigned)nb, 0, D(r), mo);
    return r;
}

/* lock cmpxchg: rax holds `expect`; the memory's old value, zero-extended, into a fresh
 * register, ZF into fl. A narrow cmpxchg that fails writes only al or ax. */
static uint32_t cmpxchg(L *x, unsigned w, uint32_t p, uint32_t expect, uint32_t nv, uint32_t fl) {
    uint32_t seen = newreg(x, w, M_RC_INT);
    E(x, CMPXCHG, w, 0, m_fixed(D(seen), T_RAX), U(nv), m_fixed(U(expect), T_RAX), mem_at(x, p, M_NONE, M_NONE, 0),
      m_flags_def(fl));
    if (w >= 4) return seen;
    uint32_t r = newreg(x, w, M_RC_INT);
    if (w == 1) E(x, MOVZB, 4, 0, D(r), U(seen));
    else E(x, MOVZW, 4, 0, D(r), U(seen));
    return r;
}

static bool lower_atomic(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    uint32_t res = ni->res;
    if (op == G_FENCE) {
        if (ni->sub == G_ORDER_SEQ_CST) emit(x, T_X64_MFENCE, 0, 0, nullptr, 0);
        return true;
    }
    g_ty vt = op == G_ALOAD ? ty_of(x, res) : ty_of(x, g_mod_arg(x->g, ni, 1));
    int nb = bytes_of(vt);
    if (nb <= 0 || vt == G_TY_I1 || in_xmm(vt)) return refuse(x, n, "an atomic of a type no atomic takes (a bug)");
    unsigned w = (unsigned)nb;
    uint32_t p = arg(x, ni, 0, n);
    if (failed(x)) return false;
    switch (op) {
    case G_ALOAD: bind(x, res, load_int(x, p, nb)); return !failed(x);
    case G_ASTORE: {
        uint32_t v = arg(x, ni, 1, n);
        if (failed(x)) return false;
        if (ni->sub == G_ORDER_SEQ_CST) {
            uint32_t junk = newreg(x, w, M_RC_INT);
            E(x, XCHGM, w, 0, m_reuse(m_def(junk, M_C_REG), 1), U(v), mem_at(x, p, M_NONE, M_NONE, 0));
        } else {
            E(x, MOV, w, 0, mem_at(x, p, M_NONE, M_NONE, 0), U(v));
        }
        return !failed(x);
    }
    case G_ACAS: {
        uint32_t e = arg(x, ni, 1, n), nv = arg(x, ni, 2, n), fl = newreg(x, 0, M_RC_FLAGS);
        if (failed(x)) return false;
        bind(x, res, cmpxchg(x, w, p, e, nv, fl));
        bind(x, res + 1, flag_bit(x, T_CC_E, fl));
        return !failed(x);
    }
    case G_ARMW: break;
    default: return refuse(x, n, "the lowering has no case for an atomic it says it lowers (a bug)");
    }
    uint32_t v = arg(x, ni, 1, n);
    if (failed(x)) return false;
    g_rmw how = g_rmw_sub_op(ni->sub);
    if (how == G_RMW_ADD || how == G_RMW_SUB || how == G_RMW_XCHG) {
        uint32_t src = v;
        if (how == G_RMW_SUB) { /* lock xadd of the negation */
            uint32_t fl = newreg(x, 0, M_RC_FLAGS);
            src = newreg(x, w, M_RC_INT);
            E(x, NEG, w, 0, DT(src), U(v), m_flags_def(fl));
        }
        uint32_t old = newreg(x, w, M_RC_INT);
        if (how == G_RMW_XCHG) E(x, XCHGM, w, 0, m_reuse(m_def(old, M_C_REG), 1), U(src), mem_at(x, p, M_NONE, M_NONE, 0));
        else {
            uint32_t fl = newreg(x, 0, M_RC_FLAGS);
            E(x, XADD, w, 0, m_reuse(m_def(old, M_C_REG), 1), U(src), mem_at(x, p, M_NONE, M_NONE, 0), m_flags_def(fl));
        }
        bind(x, res, old);
        return !failed(x);
    }
    /* and, or, xor: read, combine, lock cmpxchg; again from what it saw while another thread
     * changed the memory in between.  here: jmp loop(old0); loop(old): new = old op v;
     * seen = cmpxchg; jne again; jmp done.  again: jmp loop(seen) */
    uint32_t old0 = load_int(x, p, nb), loop = newblock(x), again = newblock(x), done = newblock(x);
    uint32_t old = newreg(x, w, M_RC_INT);
    if (failed(x) || !ok(x, m_block_param(x->m, x->f, loop, old))) return false;
    E(x, JMP, 0, 0, to_block(x, loop, &old0, 1));
    x->b = loop;
    unsigned mop = how == G_RMW_AND ? T_X64_AND : how == G_RMW_OR ? T_X64_OR : T_X64_XOR;
    uint32_t fl0 = newreg(x, 0, M_RC_FLAGS), fl = newreg(x, 0, M_RC_FLAGS);
    uint32_t nv = two_fl(x, mop, w, old, v, w, fl0);
    uint32_t seen = cmpxchg(x, w, p, old, nv, fl);
    E(x, JCC, 0, T_CC_NE, m_blockop(again, M_NONE, 0), m_flags_use(fl));
    E(x, JMP, 0, 0, m_blockop(done, M_NONE, 0));
    x->b = again;
    E(x, JMP, 0, 0, to_block(x, loop, &seen, 1));
    x->b = done;
    bind(x, res, old);
    return !failed(x);
}

/* ---- calls between the module's functions -------------------------------------------- */
/* lowend's own convention: integer and float arguments in the registers of the target's conv (on
 * Linux rdi rsi rdx rcx r8 r9 and xmm0 - xmm7), the rest 8 bytes each in the area the caller keeps at the bottom of its frame (the callee's
 * incoming area, above its return address), in order. Integer results in its six (rax rdx rcx
 * rsi rdi r8), floats in xmm0 - xmm3, the rest 8 bytes each in that same area, in order, written by the
 * callee before it returns (the arguments there are dead by then). An i128 takes two
 * registers or two places, never one of each. Lanes go where a float goes, and take two places. */

#define L_MAX_PLACES 64

/* The registers of its class, or the places past them, a value of type t takes. */
static uint32_t regs_n(g_ty t) { return is_wide(t) ? 2 : 1; }
static uint32_t places_n(g_ty t) { return is_wide(t) || g_ty_is_lane(t) ? 2 : 1; }

/* Place j of the outgoing (or incoming) area, which grows to hold it and `more` after it. */
static bool place(L *x, bool incoming, uint32_t j, uint32_t more, uint32_t n, m_opnd *mo) {
    if (j + more >= L_MAX_PLACES) return refuse(x, n, "more than 64 values past the registers in one call or return (this version)");
    uint32_t *sl = incoming ? &x->in : &x->out;
    if (*sl == M_NONE && !ok(x, m_slot_args(x->m, x->f, incoming ? M_SLOT_ARGS_IN : M_SLOT_ARGS_OUT, 8, sl))) return false;
    m_slot *ms = m_func_slot(x->f, *sl);
    uint64_t end = cv(x)->shadow + 8ull * (j + more + 1);
    if (ms->size < end) ms->size = end;
    *mo = mem_at(x, M_NONE, M_NONE, *sl, (int32_t)(cv(x)->shadow + 8 * j));
    return !failed(x);
}

/* Moves between a register and a place: 8 bytes for an integer, the float's own width. */
static void to_place(L *x, m_opnd mo, uint32_t r) {
    const m_vreg *v = m_func_vreg(x->f, r);
    if (v->cls == M_RC_FLOAT) emit(x, T_X64_FMOV, v->width, 0, (const m_opnd[]){mo, U(r)}, 2);
    else emit(x, T_X64_MOV, 8, 0, (const m_opnd[]){mo, U(r)}, 2);
}
static void from_place(L *x, uint32_t r, m_opnd mo) {
    const m_vreg *v = m_func_vreg(x->f, r);
    if (v->cls == M_RC_FLOAT) emit(x, T_X64_FMOV, v->width, 0, (const m_opnd[]){D(r), mo}, 2);
    else emit(x, T_X64_MOV, 8, 0, (const m_opnd[]){D(r), mo}, 2);
}

/* Values of types ty[0..n) (no state token) in vregs v (an i128 as two, low first): the
 * results of a return, into their registers and places, then ret. */
static bool emit_return(L *x, uint32_t node, const g_ty *ty, uint32_t n, const uint32_t *v) {
    if (x->is_cabi && x->cabi_sret != G_NONE) {
        if (sret(x)->mem) { /* SysV §3.2.3: hidden sret pointer must be returned in %rax */
            E(x, RET, 0, 0, m_fixed(U(x->cabi_sret_reg), T_RAX));
            return !failed(x);
        }
        static const unsigned cres[2] = {T_RAX, T_RDX};
        m_opnd ops[4];
        uint32_t k = 0, nr = 0, nfr = 0;
        for (uint8_t eb = 0; eb < sret(x)->n8; eb++) {
            if (sret(x)->cls[eb] == SYSV_INT) {
                uint32_t r = load_eb_int(x, M_NONE, x->cabi_sret_slot, (int32_t)(eb * 8), sret(x)->eb_size[eb]);
                ops[k++] = m_fixed(U(r), cres[nr++]);
            } else if (sret(x)->cls[eb] == SYSV_SSE) {
                uint32_t r = load_eb_sse(x, M_NONE, x->cabi_sret_slot, (int32_t)(eb * 8), sret(x)->eb_size[eb]);
                ops[k++] = m_fixed(U(r), T_XMM0 + nfr++);
            }
        }
        emit(x, T_X64_RET, 0, 0, ops, k);
        return !failed(x);
    }
    if (x->is_cabi && cv(x)->by_ref && n == 1 && is_wide(ty[0])) { /* an i128, in xmm0 */
        uint32_t vl = from_gpr(x, v[0], 8);
        uint32_t vh = from_gpr(x, v[1], 8);
        E(x, RET, 0, 0, m_fixed(U(fop(x, T_X64_PUNPCKLQDQ, 16, vl, vh)), T_XMM0));
        return !failed(x);
    }
    m_opnd ops[6 + 4];
    uint32_t k = 0, np = 0, iv = 0;
    cursor cu = results_from(x);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t nh = regs_n(ty[i]);
        bool fl = in_xmm(ty[i]), in_reg = fits(&cu, fl ? 0 : nh, fl);
        for (uint32_t h = 0; h < nh; h++, iv++) {
            if (in_reg) {
                ops[k++] = m_fixed(U(v[iv]), take(&cu, fl));
                continue;
            }
            m_opnd mo;
            uint32_t more = places_n(ty[i]) - nh;
            if (!place(x, true, np, more, node, &mo)) return false;
            np += 1 + more;
            to_place(x, mo, v[iv]);
        }
    }
    emit(x, T_X64_RET, 0, 0, ops, k);
    return !failed(x);
}

/* The places of function type ft past the registers: its arguments' or its results' (an
 * i128 in two registers or two places). */
static uint32_t places_of(L *x, const g_ftypeinfo *ft, bool results, bool pn) {
    uint32_t n = results ? ft->nres : ft->nparams, np = 0;
    cursor cu = results ? results_from(x) : args_from(x, pn);
    for (uint32_t k = 0; k < n; k++) {
        g_ty t = results ? g_mod_ftype_result(x->g, ft, k) : g_mod_ftype_param(x->g, ft, k);
        if (t == G_TY_ST) continue;
        uint32_t nh = regs_n(t);
        bool fl = in_xmm(t);
        if (fits(&cu, fl ? 0 : nh, fl)) {
            for (uint32_t h = 0; h < nh; h++) (void)take(&cu, fl);
        } else {
            np += places_n(t);
        }
    }
    return np;
}

static bool sym_is_pn(const L *x, uint32_t s) {
    return x->pn && s < x->g->syms.len && x->pn[s];
}

static bool same_types(const g_mod *g, const g_ftypeinfo *a, const g_ftypeinfo *b, bool *wide) {
    if (a->nparams != b->nparams || a->nres != b->nres) return false;
    for (uint32_t k = 0; k < a->nparams; k++) {
        g_ty t = g_mod_ftype_param(g, a, k);
        if (t != g_mod_ftype_param(g, b, k)) return false;
        *wide |= is_wide(t);
    }
    for (uint32_t k = 0; k < a->nres; k++) {
        g_ty t = g_mod_ftype_result(g, a, k);
        if (t != g_mod_ftype_result(g, b, k)) return false;
        *wide |= is_wide(t);
    }
    return true;
}

/* Whether a calli may reach a C-ABI function of the module that takes or gives an i128, which C and
 * lowend's own convention pass differently where conv.by_ref holds. */
static bool wide_for_c(const L *x, const g_nodeinfo *ni) {
    for (uint32_t s = 0; s < x->g->syms.len; s++) {
        const g_syminfo *si = g_mod_sym(x->g, (g_sym){s});
        bool wide = false;
        if (si->kind == G_SK_FUNC && g_sym_is_cabi(si) &&
            same_types(x->g, g_mod_ftypeinfo(x->g, (g_ftype){ni->aux}), g_mod_ftypeinfo(x->g, (g_ftype){si->ftype}), &wide) && wide)
            return true;
    }
    return false;
}

/* A call (or calli) of a function of the module, or a tail call: a jump after the frame is
 * gone, its stack arguments written over the area this function was entered with. That area
 * holds as many places as this function's stack arguments or results, whichever is more
 * (every caller keeps that many); a callee that needs more is refused. The callee's results
 * are this function's, and go to its caller as the callee leaves them. */
static bool lower_call(L *x, uint32_t n, const g_nodeinfo *ni, bool tail) {
    g_op op = (g_op)ni->op;
    uint32_t first = op == G_CALLI ? 1 : 0, target = M_NONE;
    if (op == G_CALLI) {
        target = arg(x, ni, 0, n);
        if (failed(x)) return false;
    }
    bool pn_call = (op == G_CALL || op == G_TAILCALL) && sym_is_pn(x, ni->aux);
    if (op == G_CALLI && cv(x)->by_ref && wide_for_c(x, ni))
        return refuse(x, n, "a calli with an i128 of a type that a C-ABI function of the module has (C passes it otherwise on Windows: calli.c calls such a function)");
    if (!tail) leave_shadow(x);
    cursor cu = args_from(x, pn_call), cr = results_from(x);
    m_opnd ops[1 + 10 + 8 + 6 + 4];
    uint32_t k = 0, nst = 0;
    ops[k++] = op == G_CALLI ? U(target) : m_symop(ni->aux);
    for (uint32_t i = first; i < ni->nargs; i++) {
        uint32_t v = g_mod_arg(x->g, ni, i);
        g_ty at = ty_of(x, v);
        if (at == G_TY_ST) continue;
        uint32_t part[2], np = 1;
        if (is_wide(at) ? !pair(x, v, &part[0], &part[1]) : (part[0] = reg(x, v, n)) == M_NONE) return false;
        if (is_wide(at)) np = 2;
        bool fl = in_xmm(at);
        if (fits(&cu, fl ? 0 : np, fl)) { /* an i128 takes two registers or none */
            for (uint32_t h = 0; h < np; h++) ops[k++] = m_fixed(U(part[h]), take(&cu, fl));
            continue;
        }
        for (uint32_t h = 0; h < np; h++) { /* past the registers: in the area the callee reads */
            m_opnd mo;
            uint32_t more = places_n(at) - np;
            if (!place(x, tail, nst, more, n, &mo)) return false;
            nst += 1 + more;
            to_place(x, mo, part[h]);
        }
    }
    if (tail) { /* incoming arguments were copied to registers at entry: the area is free */
        const g_ftypeinfo *own = g_mod_ftypeinfo(x->g, (g_ftype){g_mod_sym(x->g, (g_sym){x->sym})->ftype});
        bool self_pn = sym_is_pn(x, x->sym);
        uint32_t room = places_of(x, own, false, self_pn), rr = places_of(x, own, true, self_pn);
        if (rr > room) room = rr;
        if (nst > room) return refuse(x, n, L_WHY_TAIL_ROOM);
        emit(x, T_X64_TAILJMP, 0, 0, ops, k);
        return !failed(x);
    }
    /* the results. calli may reach C (an extern's address), which leaves the bits above a
     * narrow result undefined: those results come into a register of their own and are
     * zero-extended after the call, as from a call to an extern by name */
    uint32_t mem[2 * G_MAX_DEPTH], memv[2 * G_MAX_DEPTH], nmem = 0, nplace = 0;
    uint32_t raw[6], wide[6], nwide = 0;
    g_ty wty[6];
    if (ni->nres > G_MAX_DEPTH) return refuse(x, n, "a call with too many results");
    for (uint32_t i = 0; i < ni->nres; i++) {
        g_ty rt = ty_of(x, ni->res + i);
        if (rt == G_TY_ST) continue;
        if (!is_wide(rt) && bytes_of(rt) <= 0) return refuse(x, n, type_why(rt));
        uint32_t part[2], np = is_wide(rt) ? 2 : 1;
        if (is_wide(rt) ? !pair(x, ni->res + i, &part[0], &part[1]) : (part[0] = reg(x, ni->res + i, n)) == M_NONE) return false;
        bool fl = in_xmm(rt), in_reg = fits(&cr, fl ? 0 : np, fl);
        for (uint32_t h = 0; h < np; h++) {
            uint32_t r = part[h];
            if (!in_reg) { /* read from the area after the call */
                mem[nmem] = nplace, memv[nmem++] = r;
                nplace += 1 + places_n(rt) - np;
                continue;
            }
            if (in_xmm(rt)) {
                ops[k++] = m_fixed(D(r), take(&cr, true));
                continue;
            }
            int nb = bytes_of(rt);
            if (op == G_CALLI && !is_wide(rt) && nb > 0 && nb < 8) { /* narrow integers */
                raw[nwide] = newreg(x, (unsigned)nb, M_RC_INT);
                wty[nwide] = rt;
                wide[nwide] = r;
                r = raw[nwide++];
            }
            ops[k++] = m_fixed(D(r), take(&cr, false));
        }
    }
    if (nmem) { /* the area must be there before the call, as large as the results */
        m_opnd mo;
        if (!place(x, false, nplace - 1, 0, n, &mo)) return false;
    }
    emit(x, op == G_CALLI ? T_X64_CALLR : (pn_call ? T_X64_CALL_PN : T_X64_CALL), 0, 0, ops, k);
    for (uint32_t i = 0; i < nmem; i++) {
        m_opnd mo;
        if (!place(x, false, mem[i], 0, n, &mo)) return false; /* the area is whole already */
        from_place(x, memv[i], mo);
    }
    for (uint32_t i = 0; i < nwide; i++) widen(x, wide[i], raw[i], wty[i]);
    return !failed(x);
}

static bool lower_plain(L *x, uint32_t n, const g_nodeinfo *ni) {
    g_op op = (g_op)ni->op;
    g_ty t = (g_ty)ni->ty;
    uint32_t res = ni->res;
    if (lane_node(x, ni)) return lower_lanes(x, n, ni);
    if (float_node(x, ni)) return lower_float(x, n, ni);
    if (g_op_subk(op) == G_SUBK_ORDER || g_op_subk(op) == G_SUBK_RMW) return lower_atomic(x, n, ni);
    if (wide_node(x, ni)) return lower_wide(x, n, ni);
    switch (op) {
    case G_CONST: {
        if (bytes_of(t) <= 0) return refuse(x, n, type_why(t));
        const g_const *c = g_mod_const(x->g, ni->aux);
        bind(x, res, constant(x, t, c->lo));
        return true;
    }
    case G_ADD:
    case G_SUB:
    case G_AND:
    case G_OR:
    case G_XOR: {
        if (bytes_of(t) <= 0) return refuse(x, n, type_why(t));
        uint32_t kv;
        int64_t k;
        if (op == G_SUB && kval(x, g_mod_arg(x->g, ni, 0), &k) && k == 0) { /* 0 - b */
            uint32_t b = arg(x, ni, 1, n), r = newreg(x, (unsigned)bytes_of(t), M_RC_INT);
            E(x, NEG, opw(t), 0, DT(r), U(b));
            bind(x, res, narrow(x, r, t));
            return true;
        }
        for (unsigned j = 2; x->isel && j-- > 0 && (op == G_ADD || op == G_SUB);) {
            if (x->lazy[g_mod_arg(x->g, ni, j)] != LZ_BIT) continue;
            uint32_t r = with_bit(x, op == G_SUB, t, g_mod_arg(x->g, ni, 1 - j), g_mod_arg(x->g, ni, j), n);
            if (failed(x)) return false;
            bind(x, res, narrow(x, r, t));
            return true;
        }
        bool imm = with_k(x, ni, op != G_SUB, &kv, &k);
        uint32_t a = imm ? reg(x, kv, n) : arg(x, ni, 0, n), b = imm ? M_NONE : arg(x, ni, 1, n);
        if (failed(x)) return false;
        unsigned mop = op == G_ADD ? T_X64_ADD : op == G_SUB ? T_X64_SUB : op == G_AND ? T_X64_AND
                       : op == G_OR ? T_X64_OR : T_X64_XOR;
        uint32_t r = imm ? two_k(x, mop, opw(t), a, k, (unsigned)bytes_of(t)) : two(x, mop, opw(t), a, b, (unsigned)bytes_of(t));
        /* and, or, xor of zero-extended values stay zero-extended */
        bind(x, res, op == G_ADD || op == G_SUB ? narrow(x, r, t) : r);
        return true;
    }
    case G_ICMP: {
        g_ty at = ty_of(x, g_mod_arg(x->g, ni, 0));
        if (bytes_of(at) <= 0) return refuse(x, n, type_why(at));
        uint32_t fl;
        unsigned cc = icmp_flags(x, ni, n, &fl);
        if (failed(x)) return false;
        bind(x, res, flag_bit(x, cc, fl));
        return true;
    }
    case G_SELECT: {
        if (bytes_of(t) <= 0) return refuse(x, n, type_why(t));
        uint32_t a = arg(x, ni, 1, n), b = arg(x, ni, 2, n), fl; /* before the flags are set */
        uint32_t r = newreg(x, (unsigned)bytes_of(t), M_RC_INT);
        unsigned cc = cond(x, g_mod_arg(x->g, ni, 0), n, &fl);
        if (failed(x)) return false;
        E(x, CMOVCC, opw(t), cc, DT(r), U(b), U(a), m_flags_use(fl));
        bind(x, res, r);
        return true;
    }
    case G_ZEXT:
    case G_SEXT:
    case G_TRUNC: {
        g_ty from = ty_of(x, g_mod_arg(x->g, ni, 0));
        if (bytes_of(t) <= 0 || bytes_of(from) <= 0) return refuse(x, n, type_why(bytes_of(t) <= 0 ? t : from));
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        unsigned rb = (unsigned)bytes_of(t);
        uint32_t r = newreg(x, rb, M_RC_INT);
        if (op == G_ZEXT) { /* already zero-extended: a copy */
            E(x, MOV, opw(t), 0, D(r), U(a));
        } else if (op == G_TRUNC) {
            if (t == G_TY_I32) E(x, MOV, 4, 0, D(r), U(a));
            else {
                E(x, MOV, 4, 0, D(r), U(a));
                r = narrow(x, r, t);
            }
        } else if (from == G_TY_I1) { /* 0 or -1 at the new width */
            E(x, NEG, opw(t), 0, DT(r), U(a));
            r = narrow(x, r, t);
        } else {
            unsigned mop = from == G_TY_I8 ? T_X64_MOVSB : from == G_TY_I16 ? T_X64_MOVSW : T_X64_MOVSL;
            unsigned w = t == G_TY_I64 ? 8 : 4;
            if (!failed(x)) ok(x, m_emit(x->m, x->f, x->b, mop, w, 0, (const m_opnd[]){D(r), U(a)}, 2, x->loc, nullptr));
            r = narrow(x, r, t);
        }
        bind(x, res, r);
        return true;
    }
    case G_MUL: {
        uint32_t kv;
        int64_t k;
        if (t != G_TY_I1 && with_k(x, ni, true, &kv, &k)) {
            uint32_t a = reg(x, kv, n), r;
            unsigned w = opw(t);
            if (failed(x)) return false;
            if (k > 0 && (k & (k - 1)) == 0) {
                r = two_k(x, T_X64_SHL, w, a, __builtin_ctzll((unsigned long long)k), (unsigned)bytes_of(t));
            } else if (w == 8 && (k == 3 || k == 5 || k == 9)) {
                r = newreg(x, 8, M_RC_INT);
                m_mem mm = {.base = a, .index = a, .scale = (uint8_t)(k - 1), .sym = M_NONE, .slot = M_NONE};
                uint32_t mk = M_NONE;
                ok(x, m_mem_new(x->m, x->f, &mm, &mk));
                E(x, LEA, 8, 0, D(r), m_memop(mk));
            } else {
                r = newreg(x, (unsigned)bytes_of(t), M_RC_INT);
                E(x, IMUL3, w, 0, D(r), U(a), m_imm(imm_at(k, w)));
            }
            bind(x, res, narrow(x, r, t));
            return true;
        }
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        bind(x, res, narrow(x, two(x, T_X64_IMUL, opw(t), a, b, (unsigned)bytes_of(t)), t));
        return true;
    }
    case G_MULHI_S:
    case G_MULHI_U: {
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        bool sg = op == G_MULHI_S;
        unsigned nb = (unsigned)bytes_of(t);
        if (t == G_TY_I1) { /* the product of two 1-bit values fits in one bit, either way */
            bind(x, res, constant(x, t, 0));
        } else if (nb >= 4) { /* the one-operand form: the high half in rdx */
            uint32_t lo = newreg(x, nb, M_RC_INT), hi = newreg(x, nb, M_RC_INT);
            emit(x, sg ? T_X64_IMUL1 : T_X64_MUL1, nb, 0,
                 (const m_opnd[]){m_fixed(D(lo), T_RAX), m_fixed(D(hi), T_RDX), m_fixed(U(a), T_RAX), U(b)}, 4);
            bind(x, res, hi);
        } else { /* the whole product fits in 32 bits */
            uint32_t sa = sg ? sx(x, a, t, 4) : a, sb = sg ? sx(x, b, t, 4) : b;
            uint32_t p = two(x, T_X64_IMUL, 4, sa, sb, 4);
            bind(x, res, narrow(x, two_imm(x, sg ? T_X64_SAR : T_X64_SHR, 4, p, 8 * nb), t));
        }
        return true;
    }
    case G_DIV_S:
    case G_DIV_U:
    case G_REM_S:
    case G_REM_U: {
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        bool sg = op == G_DIV_S || op == G_REM_S, rem = op == G_REM_S || op == G_REM_U;
        unsigned nb = (unsigned)bytes_of(t), w = opw(t);
        if (!(ni->flags & G_NF_NT)) { /* the traps, checked: a divisor of 0, and signed MIN / -1 */
            bool zero, minus1;
            div_traps(x, g_mod_arg(x->g, ni, 1), &zero, &minus1);
            if (zero) {
                uint32_t fl = newreg(x, 0, M_RC_FLAGS);
                E(x, TEST, w, 0, U(b), U(b), m_flags_def(fl));
                trap_when(x, T_CC_E, fl, G_NONE, n);
            }
            if (sg && minus1) { /* (a ^ MIN) | (b ^ -1) is 0 just then; values are zero-extended */
                uint64_t mask = bits_of(t) == 64 ? ~0ull : (1ull << bits_of(t)) - 1, min = 1ull << (bits_of(t) - 1);
                uint32_t fo = newreg(x, 0, M_RC_FLAGS);
                uint32_t t1 = two(x, T_X64_XOR, w, a, kreg(x, w, min), w), t2 = two(x, T_X64_XOR, w, b, kreg(x, w, mask), w);
                two_fl(x, T_X64_OR, w, t1, t2, w, fo);
                trap_when(x, T_CC_E, fo, G_NONE, n);
            }
        }
        if (failed(x)) return false;
        /* Past the checks no division faults. There is no 8-bit row: i8 works at 32 bits,
         * sign-extended when signed; i1 too, where signed 0 / -1 is all that is left and
         * unsigned division gives the same 0. */
        if (t == G_TY_I1) sg = false;
        unsigned dw = nb >= 2 ? nb : 4;
        uint32_t dvd = a, dvs = b;
        if (sg && t == G_TY_I8) {
            dvd = sx(x, a, t, 4);
            dvs = sx(x, b, t, 4);
        }
        uint32_t hi = newreg(x, dw, M_RC_INT), q = newreg(x, dw, M_RC_INT), r = newreg(x, dw, M_RC_INT);
        if (sg) emit(x, T_X64_CXX, dw, 0, (const m_opnd[]){m_fixed(D(hi), T_RDX), m_fixed(U(dvd), T_RAX)}, 2);
        else E(x, MOV, 4, 0, D(hi), m_imm(0));
        emit(x, sg ? T_X64_IDIV : T_X64_DIV, dw, 0,
             (const m_opnd[]){m_fixed(D(q), T_RAX), m_fixed(D(r), T_RDX), m_fixed(U(dvd), T_RAX), m_fixed(U(hi), T_RDX), U(dvs)}, 5);
        bind(x, res, narrow(x, rem ? r : q, t));
        return true;
    }
    case G_ADDO_S:
    case G_ADDO_U:
    case G_SUBO_S:
    case G_SUBO_U:
    case G_MULO_S:
    case G_MULO_U: {
        bool sg = op == G_ADDO_S || op == G_SUBO_S || op == G_MULO_S;
        bool mul = op == G_MULO_S || op == G_MULO_U, sub = op == G_SUBO_S || op == G_SUBO_U;
        unsigned nb = (unsigned)bytes_of(t);
        uint32_t v, o, kv;
        int64_t k;
        if (t != G_TY_I1 && with_k(x, ni, !sub, &kv, &k) && (!mul || k == 2)) { /* a constant in the instruction; 2 * a is a + a */
            uint32_t r = reg(x, kv, n), fl = newreg(x, 0, M_RC_FLAGS);
            v = newreg(x, nb, M_RC_INT);
            if (failed(x)) return false;
            emit(x, sub ? T_X64_SUB : T_X64_ADD, nb, 0, (const m_opnd[]){DT(v), U(r), mul ? U(r) : m_imm(imm_at(k, nb)), m_flags_def(fl)}, 4);
            bind(x, res + 1, overflow_bit(x, ni, sg ? T_CC_O : T_CC_B, fl));
            bind(x, res, v);
            return !failed(x);
        }
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        if (t == G_TY_I1) { /* as signed, 1 is -1: -1 + -1, 0 - -1 and -1 * -1 overflow */
            if (mul) {
                v = two(x, T_X64_AND, 4, a, b, 1);
                o = sg ? two(x, T_X64_AND, 4, a, b, 1) : constant(x, G_TY_I1, 0);
            } else {
                v = two(x, T_X64_XOR, 4, a, b, 1);
                o = two(x, T_X64_AND, 4, sub ? two_imm(x, T_X64_XOR, 4, a, 1) : a, b, 1);
            }
        } else if (!mul) { /* at the type's own width the flags say it */
            uint32_t fl = newreg(x, 0, M_RC_FLAGS);
            v = two_fl(x, sub ? T_X64_SUB : T_X64_ADD, nb, a, b, nb, fl);
            o = overflow_bit(x, ni, sg ? T_CC_O : T_CC_B, fl);
        } else if (nb >= 4) {
            uint32_t fl = newreg(x, 0, M_RC_FLAGS);
            if (sg) {
                v = two_fl(x, T_X64_IMUL, nb, a, b, nb, fl);
            } else {
                uint32_t hi = newreg(x, nb, M_RC_INT);
                v = newreg(x, nb, M_RC_INT);
                emit(x, T_X64_MUL1, nb, 0,
                     (const m_opnd[]){m_fixed(D(v), T_RAX), m_fixed(D(hi), T_RDX), m_fixed(U(a), T_RAX), U(b), m_flags_def(fl)}, 5);
            }
            o = overflow_bit(x, ni, sg ? T_CC_O : T_CC_B, fl);
        } else { /* the exact product fits in 32 bits: does it fit the type? */
            uint32_t sa = sg ? sx(x, a, t, 4) : a, sb = sg ? sx(x, b, t, 4) : b, fl = newreg(x, 0, M_RC_FLAGS);
            uint32_t p = two(x, T_X64_IMUL, 4, sa, sb, 4);
            v = narrow(x, p, t);
            uint32_t back = sg ? sx(x, v, t, 4) : v;
            E(x, CMP, 4, 0, U(p), U(back), m_flags_def(fl));
            o = overflow_bit(x, ni, T_CC_NE, fl);
        }
        bind(x, res, v);
        bind(x, res + 1, o);
        return true;
    }
    case G_SHL:
    case G_SHR_S:
    case G_SHR_U:
    case G_ROTL: {
        unsigned nb = (unsigned)bytes_of(t);
        int64_t k;
        if (t != G_TY_I1 && kval(x, g_mod_arg(x->g, ni, 1), &k)) { /* the count, modulo the width */
            uint32_t a = arg(x, ni, 0, n);
            if (failed(x)) return false;
            uint32_t src = op == G_SHR_S ? sx(x, a, t, opw(t)) : a;
            unsigned mop = op == G_SHL ? T_X64_SHL : op == G_SHR_S ? T_X64_SAR : op == G_SHR_U ? T_X64_SHR : T_X64_ROL;
            uint32_t r = two_k(x, mop, op == G_ROTL ? nb : opw(t), src, k & (int64_t)(bits_of(t) - 1), nb);
            bind(x, res, op == G_SHR_U || op == G_ROTL ? r : narrow(x, r, t));
            return true;
        }
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        if (t == G_TY_I1) { /* the count modulo 1 is 0 */
            bind(x, res, as_type(x, a, t));
            return true;
        }
        /* x86 takes the count modulo 32 or 64; narrower types cut it first */
        uint32_t c = nb < 4 ? two_imm(x, T_X64_AND, 4, b, (int64_t)bits_of(t) - 1) : b;
        uint32_t src = op == G_SHR_S ? sx(x, a, t, opw(t)) : a, r = newreg(x, nb, M_RC_INT);
        unsigned mop = op == G_SHL ? T_X64_SHL : op == G_SHR_S ? T_X64_SAR : op == G_SHR_U ? T_X64_SHR : T_X64_ROL;
        unsigned w = op == G_ROTL ? nb : opw(t); /* a rotate works at the type's own width */
        emit(x, mop, w, 0, (const m_opnd[]){DT(r), U(src), m_fixed(U(c), T_RCX)}, 3);
        bind(x, res, op == G_SHR_U || op == G_ROTL ? r : narrow(x, r, t));
        return true;
    }
    case G_POPCNT: {
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        bind(x, res, as_type(x, pop64(x, a), t));
        return true;
    }
    case G_CTZ:
    case G_CLZ: {
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        unsigned w = bits_of(t);
        uint32_t r;
        if (w < 64 && op == G_CTZ) { /* a bit just above the type: 0 counts as the width */
            uint32_t o = two(x, T_X64_OR, 8, a, kreg(x, 8, 1ull << w), 8);
            r = newreg(x, 8, M_RC_INT);
            E(x, BSF, 8, 0, D(r), U(o));
        } else if (w < 64) { /* clz = w - bsr(2a + 1), and bsr(1) = 0 */
            uint32_t o = two_imm(x, T_X64_OR, 8, two(x, T_X64_ADD, 8, a, a, 8), 1), i = newreg(x, 8, M_RC_INT);
            E(x, BSR, 8, 0, D(i), U(o));
            r = two(x, T_X64_SUB, 4, kreg(x, 4, w), i, 4);
        } else {
            r = count64(x, op == G_CTZ, a);
        }
        bind(x, res, as_type(x, r, t));
        return true;
    }
    case G_BSWAP: {
        uint32_t a = arg(x, ni, 0, n);
        if (failed(x)) return false;
        unsigned nb = (unsigned)bytes_of(t);
        if (nb == 1) bind(x, res, as_type(x, a, t)); /* one byte (or i1): itself */
        else if (nb == 2) {
            uint32_t r = newreg(x, 4, M_RC_INT);
            E(x, BSWAP, 4, 0, DT(r), U(a));
            bind(x, res, as_type(x, two_imm(x, T_X64_SHR, 4, r, 16), t));
        } else {
            uint32_t r = newreg(x, nb, M_RC_INT);
            E(x, BSWAP, nb, 0, DT(r), U(a));
            bind(x, res, r);
        }
        return true;
    }
    case G_FACT:
    case G_READABLE: return true; /* nothing to run */
    case G_TRAPIF: {
        uint32_t fl;
        unsigned cc = cond(x, g_mod_arg(x->g, ni, 0), n, &fl);
        if (failed(x)) return false;
        trap_when(x, cc, fl, ni->aux, n);
        return true;
    }
    case G_LOAD:
    case G_STORE: {
        bool st = op == G_STORE;
        g_ty vt = st ? ty_of(x, g_mod_arg(x->g, ni, 1)) : ty_of(x, res);
        int nb = bytes_of(vt);
        if (nb <= 0) return refuse(x, n, type_why(vt));
        m_opnd mo = addr(x, g_mod_arg(x->g, ni, 0), n);
        int64_t k;
        if (st && kval(x, g_mod_arg(x->g, ni, 1), &k)) {
            if (failed(x)) return false;
            E(x, MOV, (unsigned)nb, 0, mo, m_imm(imm_at(k, (unsigned)nb)));
            return true;
        }
        uint32_t v = st ? arg(x, ni, 1, n) : M_NONE;
        if (failed(x)) return false;
        if (st) {
            E(x, MOV, (unsigned)nb, 0, mo, U(v));
            return true;
        }
        uint32_t r = newreg(x, (unsigned)nb, M_RC_INT);
        if (nb == 1) E(x, MOVZB, 4, 0, D(r), mo);
        else if (nb == 2) E(x, MOVZW, 4, 0, D(r), mo);
        else E(x, MOV, (unsigned)nb, 0, D(r), mo);
        bind(x, res, r);
        return true;
    }
    case G_SLOT: {
        const g_const *c = g_mod_const(x->g, ni->aux);
        uint64_t size = (uint64_t)c->lo, align = (uint64_t)c->hi;
        if (size > INT32_MAX || align > (1u << 30)) return refuse(x, n, "a slot too large for this version");
        uint32_t k = M_NONE, r = M_NONE;
        if (!ok(x, m_slot_new(x->m, x->f, size, (uint32_t)align, &k))) return false;
        if (x->isel) x->slotk[res] = k;
        if (!x->isel || x->lazy[res] != LZ_SLOT || size > 256) {
            r = newreg(x, 8, M_RC_INT);
            E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, M_NONE, k, 0));
        }
        /* a slot starts zero-filled, each time its node runs (unless immediately overwritten whole) */
        if (l_slot_overwritten(x->g, n, size)) {
            bind(x, res, r);
            return true;
        }
        if (size > 256) {
            uint32_t zero = kreg(x, 4, 0); /* one instruction per statement: a fixed order */
            uint32_t len = kreg(x, 8, size);
            uint32_t a3[3] = {r, zero, len};
            call_c(x, x->memset_sym, a3, 3);
        } else {
            for (uint64_t off = 0; off < size;) {
                unsigned w = size - off >= 8 ? 8 : size - off >= 4 ? 4 : size - off >= 2 ? 2 : 1;
                E(x, MOV, w, 0, mem_at(x, M_NONE, M_NONE, k, (int32_t)off), m_imm(0));
                off += w;
            }
        }
        bind(x, res, r);
        return true;
    }
    case G_PTRADD: {
        if (x->isel) {
            m_opnd mo = ptradd_mem(x, ni, n);
            uint32_t r = newreg(x, 8, M_RC_INT);
            if (failed(x)) return false;
            E(x, LEA, 8, 0, D(r), mo);
            bind(x, res, r);
            return true;
        }
        uint32_t a = arg(x, ni, 0, n), b = arg(x, ni, 1, n);
        if (failed(x)) return false;
        bind(x, res, two(x, T_X64_ADD, 8, a, b, 8));
        return true;
    }
    case G_SYMADDR: {
        uint32_t r = newreg(x, 8, M_RC_INT);
        E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, ni->aux, M_NONE, 0));
        bind(x, res, r);
        return true;
    }
    case G_MEMCPY:
    case G_MEMSET: {
        uint32_t a3[3];
        for (uint32_t k = 0; k < 3; k++) a3[k] = arg(x, ni, k, n); /* in order: arg may make a vreg */
        if (failed(x)) return false;
        call_c(x, op == G_MEMCPY ? x->memcpy_sym : x->memset_sym, a3, 3);
        return true;
    }
    case G_NEWCTX:
    case G_SWAPCTX: {
        uint32_t v[5];
        for (uint32_t k = 0; k + 1 < ni->nargs; k++) v[k] = arg(x, ni, k, n);
        if (failed(x)) return false;
        if (op == G_SWAPCTX) {
            call_c(x, x->ctx_sym + 2, v, 2);
            return true;
        }
        call_c(x, x->ctx_sym, v, 3);
        call_c(x, x->ctx_sym + 1, (const uint32_t[]){v[0], v[3], v[4]}, 3);
        return true;
    }
    case G_CALL:
    case G_CALLI:
        if (op == G_CALL) {
            const g_syminfo *cs = g_mod_sym(x->g, (g_sym){ni->aux});
            if (cs->kind == G_SK_EXTERN || g_sym_is_cabi(cs)) return lower_c_call(x, n, ni);
        } else if (ni->flags & G_NF_CABI) {
            return lower_c_call(x, n, ni);
        }
        return lower_call(x, n, ni, false);
    default: {
        const char *why = l_x64_unlowered(op);
        return refuse(x, n, why ? why : "the lowering has no case for an operation it says it lowers (a bug)");
    }
    }
}

/* The register of a lazy value, made here: every value it needs is still there, G-IR being
 * SSA. A constant's is used again within its block. */
static uint32_t force(L *x, uint32_t v) {
    uint8_t kind = x->lazy[v];
    if (failed(x)) return M_NONE;
    if (kind == LZ_CONST && x->kb[v] == x->b) return x->vmap[v];
    uint32_t r = M_NONE;
    if (kind == LZ_SLOT) {
        r = newreg(x, 8, M_RC_INT);
        E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, M_NONE, x->slotk[v], 0));
        return r;
    }
    uint32_t n = g_mod_val(x->g, (g_val){v})->at;
    x->lazy[v] = LZ_NO;
    if (lower_plain(x, n, g_mod_node(x->g, (g_node){n}))) r = x->vmap[v];
    x->lazy[v] = kind;
    x->kb[v] = x->b;
    return r;
}

/* wide = raw zero-extended from narrow integer type t: the bits of raw above t are not
 * trusted (C leaves them undefined). */
static void widen(L *x, uint32_t wide, uint32_t raw, g_ty t) {
    if (t == G_TY_I1) {
        uint32_t z = newreg(x, 4, M_RC_INT);
        E(x, MOVZB, 4, 0, D(z), U(raw));
        E(x, AND, 4, 0, DT(wide), U(z), m_imm(1));
    } else if (t == G_TY_I8) E(x, MOVZB, 4, 0, D(wide), U(raw));
    else if (t == G_TY_I16) E(x, MOVZW, 4, 0, D(wide), U(raw));
    else E(x, MOV, 4, 0, D(wide), U(raw)); /* a 32-bit mov clears the top */
}

/* ---- functions ------------------------------------------------------------------------- */

typedef struct {
    bool skip;
    bool sret;
    bool byval;
    bool on_stack;
    bool by_ref; /* it comes as an address (conv.by_ref) */
    uint32_t p;
    g_ty t;
    uint64_t stk_off;
    sysv_info si;
    uint32_t reg_v[2];
} c_param_plan;

/* C-ABI callee lowering, SysV or Windows, for functions marked export or cabi. */
static bool lower_func_cabi(L *x, uint32_t s, const g_syminfo *si) {
    const g_ftypeinfo *fi = g_mod_ftypeinfo(x->g, (g_ftype){si->ftype});
    const g_regioninfo *body = g_mod_rgn(x->g, (g_region){si->body});
    uint32_t nres_vals = 0;
    for (uint32_t k = 0; k < fi->nres; k++)
        if (g_mod_ftype_result(x->g, fi, k) != G_TY_ST) nres_vals++;
    bool has_sret = si->pabi && fi->nparams > 0 && si->pabi[0].kind == G_PABI_SRET;
    if (has_sret) {
        if (nres_vals != 0) return refuse(x, G_NONE, "a C-ABI function with sret cannot also return a value");
        if (body->nparams == 0 || ty_of(x, body->params) != G_TY_PTR)
            return refuse(x, G_NONE, "a C-ABI function whose sret parameter is not ptr");
        if (!ok(x, g_arena_alloc(x->a, sizeof(sysv_info), alignof(sysv_info), &x->abi))) return false;
        if (!classify(x, si->pabi[0].st, sret(x)))
            return refuse(x, G_NONE, "a C-ABI function naming an invalid sret struct");
        x->cabi_sret = si->pabi[0].st;
    } else if (nres_vals > 1) {
        return refuse(x, G_NONE, "a C-ABI function returns at most one value besides st (use sret for structs)");
    }

    if (!ok(x, m_func_new(x->m, s, &x->f))) return false;
    x->b = x->f->entry;
    x->nctl = 0;
    x->is_cabi = true;

    c_param_plan *plan = nullptr;
    if (body->nparams) {
        void *mem = nullptr;
        if (!ok(x, g_arena_alloc(x->a, (size_t)body->nparams * sizeof(*plan), alignof(c_param_plan), &mem))) return false;
        plan = mem;
        memset(plan, 0, (size_t)body->nparams * sizeof(*plan));
    }

    m_opnd aops[6 + 8];
    uint32_t naops = 0;
    cursor cu = args_from(x, false);
    uint64_t stk_off = cv(x)->shadow;
    uint32_t *raw = nullptr, *wide = nullptr, nwide = 0;
    g_ty *wty = nullptr;
    if (body->nparams) {
        void *m1 = nullptr, *m2 = nullptr, *m3 = nullptr;
        if (!ok(x, g_arena_alloc(x->a, (size_t)body->nparams * sizeof(uint32_t), alignof(uint32_t), &m1)) ||
            !ok(x, g_arena_alloc(x->a, (size_t)body->nparams * sizeof(uint32_t), alignof(uint32_t), &m2)) ||
            !ok(x, g_arena_alloc(x->a, (size_t)body->nparams * sizeof(g_ty), alignof(g_ty), &m3)))
            return false;
        raw = m1;
        wide = m2;
        wty = m3;
    }

    for (uint32_t k = 0; k < body->nparams; k++) {
        c_param_plan *pp = &plan[k];
        uint32_t p = body->params + k;
        g_ty t = ty_of(x, p);
        pp->p = p;
        pp->t = t;
        if (t == G_TY_ST) {
            pp->skip = true;
            continue;
        }
        g_pabi pa = si->pabi && k < fi->nparams ? si->pabi[k] : (g_pabi){G_EXT_NONE, G_PABI_NONE, G_NONE};
        if (pa.kind == G_PABI_SRET) {
            if (k != 0) return refuse(x, G_NONE, "an sret modifier on a parameter other than the first");
            pp->sret = true;
            if (sret(x)->mem) {
                uint32_t r = newreg(x, 8, M_RC_INT);
                pp->reg_v[0] = r;
                x->cabi_sret_reg = r;
                aops[naops++] = m_fixed(m_def(r, M_C_ANY), take(&cu, false));
            }
            continue;
        }
        if (pa.kind == G_PABI_BYVAL) {
            if (t != G_TY_PTR) return refuse(x, G_NONE, "a byval parameter that is not ptr");
            if (!classify(x, pa.st, &pp->si)) return refuse(x, G_NONE, "a byval parameter naming an invalid struct");
            if (pp->si.align > 16) return refuse(x, G_NONE, L_WHY_BYVAL_ALIGN);
            pp->byval = true;
            if (cv(x)->by_ref && pp->si.mem) goto by_ref;
            if (!pp->si.mem && fits(&cu, pp->si.nint, pp->si.nsse)) {
                for (uint8_t eb = 0; eb < pp->si.n8; eb++) {
                    if (pp->si.cls[eb] == SYSV_INT) {
                        pp->reg_v[eb] = newreg(x, 8, M_RC_INT);
                        aops[naops++] = m_fixed(m_def(pp->reg_v[eb], M_C_ANY), take(&cu, false));
                    } else if (pp->si.cls[eb] == SYSV_SSE) {
                        pp->reg_v[eb] = newreg(x, pp->si.eb_size[eb] == 4 ? 4 : 8, M_RC_FLOAT);
                        aops[naops++] = m_fixed(m_def(pp->reg_v[eb], M_C_ANY), take(&cu, true));
                    }
                }
            } else { /* stack-passed: register reversion */
                uint64_t al = pp->si.align > 8 ? pp->si.align : 8;
                stk_off = (stk_off + al - 1) / al * al;
                pp->on_stack = true;
                pp->stk_off = stk_off;
                stk_off += (pp->si.size + 7) & ~7ull;
            }
            continue;
        }
        if (is_wide(t) && cv(x)->by_ref) {
        by_ref: /* the address of the caller's copy, which is this function's to keep */
            pp->by_ref = true;
            pp->reg_v[0] = newreg(x, 8, M_RC_INT);
            if (fits(&cu, 1, 0)) {
                aops[naops++] = m_fixed(m_def(pp->reg_v[0], M_C_ANY), take(&cu, false));
            } else {
                pp->on_stack = true;
                pp->stk_off = stk_off;
                stk_off += 8;
            }
            continue;
        }
        if (is_wide(t)) {
            uint32_t h[2];
            if (!pair(x, p, &h[0], &h[1])) return false;
            if (fits(&cu, 2, 0)) {
                aops[naops++] = m_fixed(m_def(h[0], M_C_ANY), take(&cu, false));
                aops[naops++] = m_fixed(m_def(h[1], M_C_ANY), take(&cu, false));
            } else {
                stk_off = (stk_off + 15) & ~15ull;
                pp->on_stack = true;
                pp->stk_off = stk_off;
                pp->reg_v[0] = h[0];
                pp->reg_v[1] = h[1];
                stk_off += 16;
            }
            continue;
        }
        uint32_t r = reg(x, p, G_NONE);
        if (failed(x)) return false;
        bool fl = in_xmm(t), in_reg = fits(&cu, !fl, fl);
        /* C-ABI callee: a narrow argument comes into a register of its own, then is widened */
        if (!fl && bytes_of(t) < 8) {
            wide[nwide] = r;
            wty[nwide] = t;
            r = raw[nwide++] = newreg(x, in_reg ? (unsigned)bytes_of(t) : 8, M_RC_INT);
        }
        if (in_reg) {
            aops[naops++] = m_fixed(m_def(r, M_C_ANY), take(&cu, fl));
        } else {
            pp->on_stack = true;
            pp->stk_off = stk_off;
            pp->reg_v[0] = r;
            stk_off += 8;
        }
    }
    if (naops) emit(x, M_OP_ARGS, 0, 0, aops, naops);
    if (stk_off > cv(x)->shadow && !c_arg_slot(x, true, stk_off, G_NONE)) return false;

    for (uint32_t k = 0; k < body->nparams && !failed(x); k++) {
        const c_param_plan *pp = &plan[k];
        if (pp->skip) continue;
        if (pp->sret) {
            if (sret(x)->mem) {
                bind(x, pp->p, pp->reg_v[0]);
            } else {
                uint32_t sl = M_NONE, r = newreg(x, 8, M_RC_INT);
                if (!ok(x, m_slot_new(x->m, x->f, sret(x)->size, sret(x)->align, &sl))) return false;
                zero_slot_exact(x, sl, sret(x)->size);
                E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, M_NONE, sl, 0));
                bind(x, pp->p, r);
                x->cabi_sret_slot = sl;
            }
            continue;
        }
        if (pp->by_ref) {
            if (pp->on_stack) E(x, MOV, 8, 0, D(pp->reg_v[0]), mem_at(x, M_NONE, M_NONE, x->in, (int32_t)pp->stk_off));
            if (pp->byval) {
                bind(x, pp->p, pp->reg_v[0]);
                continue;
            }
            uint32_t lo, hi;
            if (!pair(x, pp->p, &lo, &hi)) return false;
            E(x, MOV, 8, 0, D(lo), mem_at(x, pp->reg_v[0], M_NONE, M_NONE, 0));
            E(x, MOV, 8, 0, D(hi), mem_at(x, pp->reg_v[0], M_NONE, M_NONE, 8));
            continue;
        }
        if (pp->byval) {
            uint32_t r = newreg(x, 8, M_RC_INT);
            if (pp->on_stack) {
                E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, M_NONE, x->in, (int32_t)pp->stk_off));
            } else {
                uint32_t sl = M_NONE;
                if (!ok(x, m_slot_new(x->m, x->f, pp->si.size, pp->si.align, &sl))) return false;
                for (uint8_t eb = 0; eb < pp->si.n8; eb++) {
                    if (pp->si.cls[eb] == SYSV_INT) store_eb_int(x, M_NONE, sl, (int32_t)(eb * 8), pp->reg_v[eb], pp->si.eb_size[eb]);
                    else if (pp->si.cls[eb] == SYSV_SSE) store_eb_sse(x, M_NONE, sl, (int32_t)(eb * 8), pp->reg_v[eb], pp->si.eb_size[eb]);
                }
                E(x, LEA, 8, 0, D(r), mem_at(x, M_NONE, M_NONE, sl, 0));
            }
            bind(x, pp->p, r);
            continue;
        }
        if (!pp->on_stack) continue;
        if (is_wide(pp->t)) {
            emit(x, T_X64_MOV, 8, 0, (const m_opnd[]){D(pp->reg_v[0]), mem_at(x, M_NONE, M_NONE, x->in, (int32_t)pp->stk_off)}, 2);
            emit(x, T_X64_MOV, 8, 0, (const m_opnd[]){D(pp->reg_v[1]), mem_at(x, M_NONE, M_NONE, x->in, (int32_t)(pp->stk_off + 8))}, 2);
        } else if (in_xmm(pp->t)) {
            emit(x, T_X64_FMOV, (unsigned)bytes_of(pp->t), 0, (const m_opnd[]){D(pp->reg_v[0]), mem_at(x, M_NONE, M_NONE, x->in, (int32_t)pp->stk_off)}, 2);
        } else {
            emit(x, T_X64_MOV, 8, 0, (const m_opnd[]){D(pp->reg_v[0]), mem_at(x, M_NONE, M_NONE, x->in, (int32_t)pp->stk_off)}, 2);
        }
    }
    for (uint32_t i = 0; i < nwide; i++) widen(x, wide[i], raw[i], wty[i]);
    return l_region(x, si->body) && !failed(x);
}

static bool lower_func(L *x, uint32_t s) {
    const g_syminfo *si = g_mod_sym(x->g, (g_sym){s});
    const g_regioninfo *body = g_mod_rgn(x->g, (g_region){si->body});
    if (g_sym_is_cabi(si)) return lower_func_cabi(x, s, si);
    if (!ok(x, m_func_new(x->m, s, &x->f))) return false;
    x->b = x->f->entry;
    x->nctl = 0;
    bool self_pn = sym_is_pn(x, s);
    cursor cu = args_from(x, self_pn);
    m_opnd ops[10 + 8];
    uint32_t nin = 0, nst = 0, np = 0, stk[64]; /* np: the second places lanes take */
    g_ty sty[64];
    for (uint32_t k = 0; k < body->nparams; k++) {
        uint32_t p = body->params + k;
        g_ty t = ty_of(x, p);
        if (t == G_TY_ST) continue;
        if (is_wide(t)) { /* two registers, or two places past them: never one of each */
            uint32_t h[2];
            if (!pair(x, p, &h[0], &h[1])) return false;
            bool in_regs = fits(&cu, 2, 0);
            for (unsigned j = 0; j < 2; j++) {
                if (in_regs) {
                    ops[nin++] = m_fixed(m_def(h[j], M_C_ANY), take(&cu, false));
                } else {
                    if (nst == 64) return refuse(x, G_NONE, "more than 64 arguments past the registers (this version)");
                    sty[nst] = G_TY_I64;
                    stk[nst++] = h[j];
                }
            }
            continue;
        }
        uint32_t r = reg(x, p, G_NONE);
        if (failed(x)) return false;
        bool fl = in_xmm(t), in_reg = fits(&cu, !fl, fl);
        if (!in_reg && nst == 64) return refuse(x, G_NONE, "more than 64 arguments past the registers (this version)");
        if (in_reg) {
            ops[nin++] = m_fixed(m_def(r, M_C_ANY), take(&cu, fl));
        } else {
            sty[nst] = t;
            stk[nst++] = r;
            np += places_n(t) - 1;
        }
    }
    if (nin) emit(x, M_OP_ARGS, 0, 0, ops, nin);
    if (nst) { /* the arguments past the registers, from the area the caller filled, in order */
        if (!ok(x, m_slot_args(x->m, x->f, M_SLOT_ARGS_IN, cv(x)->shadow + 8ull * (nst + np), &x->in))) return false;
        for (uint32_t k = 0, at = 0; k < nst; k++) {
            m_opnd mo = mem_at(x, M_NONE, M_NONE, x->in, (int32_t)(cv(x)->shadow + 8 * at));
            at += places_n(sty[k]) == 2 && in_xmm(sty[k]) ? 2 : 1; /* an i128's halves stand apart here */
            if (in_xmm(sty[k])) emit(x, T_X64_FMOV, (unsigned)bytes_of(sty[k]), 0, (const m_opnd[]){D(stk[k]), mo}, 2);
            else emit(x, T_X64_MOV, 8, 0, (const m_opnd[]){D(stk[k]), mo}, 2);
        }
    }
    return l_region(x, si->body) && !failed(x);
}

const char *l_x64_unlowered(unsigned op) { return op < G_OP_COUNT ? nullptr : "not an operation"; }

/* Flags fl from comparing the value of type st in s (and sh, an i128's high half) with constant c. */
static void is_case(L *x, g_ty st, uint32_t s, uint32_t sh, const g_const *c, uint32_t fl) {
    if (is_wide(st)) { /* both halves equal */
        uint32_t dl = two(x, T_X64_XOR, 8, s, kreg(x, 8, c->lo), 8), dh = two(x, T_X64_XOR, 8, sh, kreg(x, 8, c->hi), 8);
        uint32_t d = two(x, T_X64_OR, 8, dl, dh, 8);
        E(x, TEST, 8, 0, U(d), U(d), m_flags_def(fl));
    } else {
        int64_t cv = (int64_t)(bytes_of(st) == 8 ? c->lo : c->lo & ((1ull << bits_of(st)) - 1));
        if (x->isel && (opw(st) == 4 || (cv >= INT32_MIN && cv <= INT32_MAX))) {
            E(x, CMP, opw(st), 0, U(s), m_imm(imm_at(cv, opw(st))), m_flags_def(fl));
        } else {
            uint32_t cr = constant(x, st, c->lo);
            E(x, CMP, opw(st), 0, U(s), U(cr), m_flags_def(fl));
        }
    }
}

/* A tail call: a jump after the frame is gone. */
static bool tailcall(L *x, uint32_t n, const g_nodeinfo *ni) { return lower_call(x, n, ni, true); }

const l_lowering *l_x64_lowering(void) {
    static const l_lowering t = {
        .target = t_x64_target, .jump = T_X64_JMP, .branch = T_X64_JCC, .equal = T_CC_E,
        .mark_lazy = mark_lazy, .force = force, .func = lower_func, .finish = l_x64_two, .plain = lower_plain, .cond = cond,
        .is_case = is_case, .ret = emit_return, .tailcall = tailcall, .trap = trap_body, .abi = &sysv,
    };
    return &t;
}

const l_lowering *l_x64w_lowering(void) {
    static const l_lowering t = {
        .target = t_x64w_target, .jump = T_X64_JMP, .branch = T_X64_JCC, .equal = T_CC_E,
        .mark_lazy = mark_lazy, .force = force, .func = lower_func, .finish = l_x64_two, .plain = lower_plain, .cond = cond,
        .is_case = is_case, .ret = emit_return, .tailcall = tailcall, .trap = trap_body, .abi = &win64,
    };
    return &t;
}

g_err l_x64_lower_ex(const g_mod *g, m_mod *m, const bool *exported, uint32_t flags, g_arena *a, l_out *out) {
    return l_lower(l_x64_lowering(), g, m, exported, flags, a, out);
}

g_err l_x64_lower(const g_mod *g, m_mod *m, g_arena *a, l_out *out) {
    return l_x64_lower_ex(g, m, nullptr, 0, a, out);
}
