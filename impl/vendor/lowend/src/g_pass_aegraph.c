/* g_pass_aegraph.c - acyclic e-graph pass over G-IR regions.
 *
 * Combines hash-consed pure value numbering, greedy algebraic/constant rewriting across
 * i1..i128, constant `if` folding, scoped LCA placement with loop-invariant hoisting, and
 * dead pure-node elimination in a single rebuild-and-swap pass. A sum, difference or product that
 * tells whether it overflowed is written as the plain one when nobody asks for that, and not made
 * again where the same one was made on every way there.
 *
 * `.nt` operations (div.nt, rem.nt, fcvt.nt) are pinned to their defining region and are
 * never hoisted across guards. Side-effecting nodes (G_OPF_STATE) keep their exact order.
 */
#include "g_pass.h"

#include <string.h>

/* ---- portable 128-bit integer helpers (strict C23, no extensions) ----------------------- */

typedef struct { uint64_t lo, hi; } u128;

static u128 u128_mask(unsigned bits) {
    if (bits == 0) return (u128){0, 0};
    if (bits < 64) return (u128){(1ull << bits) - 1ull, 0};
    if (bits == 64) return (u128){~0ull, 0};
    if (bits < 128) return (u128){~0ull, (1ull << (bits - 64)) - 1ull};
    return (u128){~0ull, ~0ull};
}

static u128 u128_norm(u128 x, unsigned bits) {
    u128 m = u128_mask(bits);
    return (u128){x.lo & m.lo, x.hi & m.hi};
}

static bool u128_eq(u128 a, u128 b) { return a.lo == b.lo && a.hi == b.hi; }
static bool u128_is_zero(u128 a) { return a.lo == 0 && a.hi == 0; }
static bool u128_is_one(u128 a) { return a.lo == 1 && a.hi == 0; }
static bool u128_is_all_ones(u128 a, unsigned bits) { return u128_eq(a, u128_mask(bits)); }

static bool u128_signbit(u128 a, unsigned bits) {
    if (bits <= 64) return ((a.lo >> (bits - 1)) & 1ull) != 0;
    return ((a.hi >> (bits - 65)) & 1ull) != 0;
}

static u128 u128_add(u128 a, u128 b, unsigned bits) {
    uint64_t lo = a.lo + b.lo;
    uint64_t c = lo < a.lo ? 1ull : 0ull;
    uint64_t hi = a.hi + b.hi + c;
    return u128_norm((u128){lo, hi}, bits);
}

static u128 u128_sub(u128 a, u128 b, unsigned bits) {
    uint64_t lo = a.lo - b.lo;
    uint64_t br = a.lo < b.lo ? 1ull : 0ull;
    uint64_t hi = a.hi - b.hi - br;
    return u128_norm((u128){lo, hi}, bits);
}

/* Full 128x128 -> 256-bit unsigned product in 4 x 64-bit limbs. */
static void mul64x64(uint64_t a, uint64_t b, uint64_t *lo, uint64_t *hi) {
    uint64_t a0 = a & 0xffffffffull, a1 = a >> 32;
    uint64_t b0 = b & 0xffffffffull, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & 0xffffffffull) + (p10 & 0xffffffffull);
    *lo = (p00 & 0xffffffffull) | (mid << 32);
    *hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

static void u128_mul256(u128 a, u128 b, uint64_t out[4]) {
    uint64_t p0l, p0h, p1l, p1h, p2l, p2h, p3l, p3h;
    mul64x64(a.lo, b.lo, &p0l, &p0h);
    mul64x64(a.lo, b.hi, &p1l, &p1h);
    mul64x64(a.hi, b.lo, &p2l, &p2h);
    mul64x64(a.hi, b.hi, &p3l, &p3h);
    out[0] = p0l;
    uint64_t s = p0h + p1l;
    uint64_t c1 = s < p0h ? 1ull : 0ull;
    uint64_t s2 = s + p2l;
    c1 += s2 < s ? 1ull : 0ull;
    out[1] = s2;
    uint64_t t = p1h + p2h;
    uint64_t c2 = t < p1h ? 1ull : 0ull;
    uint64_t t2 = t + p3l;
    c2 += t2 < t ? 1ull : 0ull;
    uint64_t t3 = t2 + c1;
    c2 += t3 < t2 ? 1ull : 0ull;
    out[2] = t3;
    out[3] = p3h + c2;
}

static u128 u128_mul(u128 a, u128 b, unsigned bits) {
    uint64_t p[4];
    u128_mul256(a, b, p);
    return u128_norm((u128){p[0], p[1]}, bits);
}

static u128 u128_shl(u128 a, unsigned k, unsigned bits) {
    k &= (bits - 1u);
    if (k == 0) return u128_norm(a, bits);
    if (k < 64) return u128_norm((u128){a.lo << k, (a.hi << k) | (a.lo >> (64 - k))}, bits);
    return u128_norm((u128){0, a.lo << (k - 64)}, bits);
}

static u128 u128_shr_u(u128 a, unsigned k, unsigned bits) {
    k &= (bits - 1u);
    a = u128_norm(a, bits);
    if (k == 0) return a;
    if (k < 64) return (u128){(a.lo >> k) | (a.hi << (64 - k)), a.hi >> k};
    return (u128){a.hi >> (k - 64), 0};
}

static u128 u128_sext(u128 a, unsigned from_bits, unsigned to_bits) {
    a = u128_norm(a, from_bits);
    if (u128_signbit(a, from_bits)) {
        u128 fm = u128_mask(from_bits);
        u128 tm = u128_mask(to_bits);
        a.lo |= (~fm.lo) & tm.lo;
        a.hi |= (~fm.hi) & tm.hi;
    }
    return a;
}

static u128 u128_shr_s(u128 a, unsigned k, unsigned bits) {
    k &= (bits - 1u);
    u128 sa = u128_sext(a, bits, 128);
    if (k == 0) return u128_norm(sa, bits);
    if (k < 64) return u128_norm((u128){(sa.lo >> k) | (sa.hi << (64 - k)), (uint64_t)((int64_t)sa.hi >> k)}, bits);
    return u128_norm((u128){(uint64_t)((int64_t)sa.hi >> (k - 64)), u128_signbit(sa, 128) ? ~0ull : 0ull}, bits);
}

static u128 u128_rotl(u128 a, unsigned k, unsigned bits) {
    k &= (bits - 1u);
    if (k == 0) return u128_norm(a, bits);
    u128 l = u128_shl(a, k, bits);
    u128 r = u128_shr_u(a, bits - k, bits);
    return u128_norm((u128){l.lo | r.lo, l.hi | r.hi}, bits);
}

static u128 u128_mulhi_u(u128 a, u128 b, unsigned bits) {
    uint64_t p[4];
    u128_mul256(u128_norm(a, bits), u128_norm(b, bits), p);
    if (bits <= 64) {
        u128 x = {p[0], p[1]};
        if (bits == 64) return (u128){p[1], 0};
        return u128_norm((u128){x.lo >> bits | (x.hi << (64 - bits)), 0}, bits);
    }
    return (u128){p[2], p[3]};
}

static u128 u128_mulhi_s(u128 a, u128 b, unsigned bits) {
    u128 hi = u128_mulhi_u(a, b, bits);
    if (u128_signbit(a, bits)) hi = u128_sub(hi, b, bits);
    if (u128_signbit(b, bits)) hi = u128_sub(hi, a, bits);
    return u128_norm(hi, bits);
}

static unsigned u128_clz(u128 a, unsigned bits) {
    a = u128_norm(a, bits);
    for (unsigned k = bits; k > 0; k--) {
        unsigned b = k - 1;
        uint64_t bit = b < 64 ? (a.lo >> b) & 1ull : (a.hi >> (b - 64)) & 1ull;
        if (bit) return bits - k;
    }
    return bits;
}

static unsigned u128_ctz(u128 a, unsigned bits) {
    a = u128_norm(a, bits);
    for (unsigned k = 0; k < bits; k++) {
        uint64_t bit = k < 64 ? (a.lo >> k) & 1ull : (a.hi >> (k - 64)) & 1ull;
        if (bit) return k;
    }
    return bits;
}

static unsigned u128_popcnt(u128 a, unsigned bits) {
    a = u128_norm(a, bits);
    unsigned c = 0;
    for (uint64_t x = a.lo; x; x &= x - 1) c++;
    for (uint64_t x = a.hi; x; x &= x - 1) c++;
    return c;
}

static u128 u128_bswap(u128 a, unsigned bits) {
    if (bits <= 8) return u128_norm(a, bits);
    unsigned nb = bits / 8;
    u128 out = {0, 0};
    for (unsigned i = 0; i < nb; i++) {
        uint64_t byte = i < 8 ? (a.lo >> (8 * i)) & 0xffull : (a.hi >> (8 * (i - 8))) & 0xffull;
        unsigned j = nb - 1 - i;
        if (j < 8) out.lo |= byte << (8 * j);
        else out.hi |= byte << (8 * (j - 8));
    }
    return out;
}

static bool u128_icmp(g_icmp pred, u128 a, u128 b, unsigned bits) {
    a = u128_norm(a, bits);
    b = u128_norm(b, bits);
    bool sa = u128_signbit(a, bits), sb = u128_signbit(b, bits);
    bool ult = a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo);
    bool slt = (sa != sb) ? sa : ult;
    bool eq = u128_eq(a, b);
    switch (pred) {
    case G_ICMP_EQ:  return eq;
    case G_ICMP_NE:  return !eq;
    case G_ICMP_SLT: return slt;
    case G_ICMP_SLE: return slt || eq;
    case G_ICMP_SGT: return !slt && !eq;
    case G_ICMP_SGE: return !slt;
    case G_ICMP_ULT: return ult;
    case G_ICMP_ULE: return ult || eq;
    case G_ICMP_UGT: return !ult && !eq;
    case G_ICMP_UGE: return !ult;
    default: return false;
    }
}

static int u128_pow2_k(u128 a, unsigned bits) {
    if (bits < 2) return -1;
    a = u128_norm(a, bits);
    if (u128_popcnt(a, bits) != 1) return -1;
    int k = (int)u128_ctz(a, bits);
    return (k >= 1 && (unsigned)k < bits) ? k : -1;
}

static g_icmp icmp_inv(g_icmp p) {
    switch (p) {
    case G_ICMP_EQ:  return G_ICMP_NE;
    case G_ICMP_NE:  return G_ICMP_EQ;
    case G_ICMP_SLT: return G_ICMP_SGE;
    case G_ICMP_SLE: return G_ICMP_SGT;
    case G_ICMP_SGT: return G_ICMP_SLE;
    case G_ICMP_SGE: return G_ICMP_SLT;
    case G_ICMP_ULT: return G_ICMP_UGE;
    case G_ICMP_ULE: return G_ICMP_UGT;
    case G_ICMP_UGT: return G_ICMP_ULE;
    case G_ICMP_UGE: return G_ICMP_ULT;
    default: return p;
    }
}

/* ---- e-graph & skeleton data structures ------------------------------------------------- */

typedef enum { AE_OPAQUE, AE_CONST, AE_SYMADDR, AE_PURE } ae_kind;

typedef struct {
    uint8_t kind;     /* ae_kind */
    uint8_t op;       /* g_op (AE_PURE) */
    uint8_t sub;      /* g_icmp etc. */
    uint8_t ty;       /* g_ty */
    uint8_t flags;    /* G_NF_* */
    uint8_t pinned;   /* true for AE_OPAQUE and .nt ops */
    uint32_t nargs;   /* 0..3 for AE_PURE */
    uint32_t args[3]; /* e-node IDs */
    uint64_t c_lo, c_hi;
    uint32_t aux;     /* symbol for AE_SYMADDR */
    uint32_t def_rgn; /* skeleton region ID where defined / pinned */
    uint32_t loc;
    uint32_t orig_v;  /* AE_OPAQUE: source g_val */
    uint32_t min_rgn; /* skeleton region ID of deepest operand definition */
    uint32_t place_rgn;
    uint32_t emitted_v; /* G_NONE until emitted in dst */
    uint32_t first_slot;
    uint32_t mark_rgn, mark_slot; /* the last walk of mark_slot_needs that came here */
    bool leaves_out;     /* the constants below it are written */
} ae_node;

enum : uint32_t { GIVEN_MANY = G_NONE - 1 };

typedef struct { uint32_t hash, idx; } h_entry; /* idx = e-node id + 1, 0 = empty */

typedef enum { SK_OP, SK_IF, SK_SWITCH, SK_BLOCK, SK_LOOP, SK_TERM } sk_kind;

typedef struct {
    uint8_t kind;
    uint32_t src_node;
    uint32_t nargs;
    uint32_t args_off; /* index into ae.sk_args (e-node IDs) */
    uint32_t nres;
    uint32_t res_en_off; /* index into ae.sk_res (e-node IDs) */
    uint32_t sub_off;    /* first skeleton region index */
    uint32_t nsub;
    uint32_t exit_shift; /* for folded enclosing `if`s */
} sk_item;

typedef struct {
    uint8_t rkind;       /* g_rkind */
    uint32_t parent_rgn; /* skeleton region index, G_NONE for func body */
    uint32_t depth;
    uint32_t nparams;
    uint32_t param_en_off; /* e-node IDs for params */
    uint32_t items_off;    /* temporary linked list head via next */
    g_vec items;           /* sk_item */
    g_region dst_rgn;
} sk_rgn;

typedef struct {
    const g_mod *src;
    g_mod *dst;
    uint32_t sym; /* the function */
    g_arena a;
    g_err err;
    uint32_t ptr_bits;
    g_ty ptr_int_ty;
    g_vec nodes;    /* ae_node */
    h_entry *ht;
    uint32_t ht_cap;
    uint32_t *val_en; /* by src g_val */
    uint32_t *given;  /* by result of a region in src: the e-node every exit so far gave, G_NONE, GIVEN_MANY */
    const bool *asked; /* by src g_val: whether any node asks for it */
    uint32_t *st_alias; /* by src g_val: resolved state token value after constant `if` folding */
    g_vec rgns;     /* sk_rgn */
    g_vec sk_args;  /* uint32_t e-node IDs */
    g_vec sk_res;   /* uint32_t e-node IDs */
    g_vec sk_params; /* uint32_t e-node IDs */
    g_vec order;      /* the nodes of the regions being written, as they are first asked for */
    g_vec *rgn_placed; /* allocated per sk_rgn during emission */
    uint32_t body_rgn;
} ae;

static uint32_t fnv_u32(uint32_t h, uint32_t v) {
    h ^= v;
    h *= 16777619u;
    return h;
}

static uint32_t fnv_u64(uint32_t h, uint64_t v) {
    h = fnv_u32(h, (uint32_t)v);
    return fnv_u32(h, (uint32_t)(v >> 32));
}

static uint32_t ae_hash(const ae_node *n) {
    uint32_t h = 2166136261u;
    h = fnv_u32(h, n->kind);
    h = fnv_u32(h, n->op);
    h = fnv_u32(h, n->sub);
    h = fnv_u32(h, n->ty);
    h = fnv_u32(h, n->flags);
    h = fnv_u32(h, n->pinned);
    if (n->pinned) h = fnv_u32(h, n->def_rgn);
    h = fnv_u32(h, n->nargs);
    for (uint32_t k = 0; k < n->nargs; k++) h = fnv_u32(h, n->args[k]);
    h = fnv_u64(h, n->c_lo);
    h = fnv_u64(h, n->c_hi);
    h = fnv_u32(h, n->aux);
    /* xor and multiplication carry nothing downwards, and the slot is taken from the low bits:
     * without this, constants that differ only in their high bits would share one slot */
    return h ^ (h >> 16);
}

static bool ae_same(const ae_node *a, const ae_node *b) {
    if (a->kind != b->kind || a->op != b->op || a->sub != b->sub || a->ty != b->ty ||
        a->flags != b->flags || a->pinned != b->pinned || a->nargs != b->nargs ||
        a->c_lo != b->c_lo || a->c_hi != b->c_hi || a->aux != b->aux)
        return false;
    if (a->pinned && a->def_rgn != b->def_rgn) return false;
    for (uint32_t k = 0; k < a->nargs; k++)
        if (a->args[k] != b->args[k]) return false;
    return true;
}

static ae_node *en_at(const ae *x, uint32_t id) { return g_vec_at(&x->nodes, id); }
static sk_rgn *rg_at(const ae *x, uint32_t id) { return g_vec_at(&x->rgns, id); }

static bool ht_grow(ae *x) {
    uint32_t ncap = x->ht_cap ? x->ht_cap * 2 : 256;
    void *p;
    if (g_arena_alloc(&x->a, (size_t)ncap * sizeof(h_entry), alignof(h_entry), &p) != G_OK) {
        x->err = G_ERR_NOMEM;
        return false;
    }
    h_entry *nt = p;
    memset(nt, 0, (size_t)ncap * sizeof(h_entry));
    uint32_t mask = ncap - 1;
    for (uint32_t i = 0; i < x->ht_cap; i++) {
        if (!x->ht[i].idx) continue;
        uint32_t slot = x->ht[i].hash & mask;
        while (nt[slot].idx) slot = (slot + 1) & mask;
        nt[slot] = x->ht[i];
    }
    x->ht = nt;
    x->ht_cap = ncap;
    return true;
}

/* The region of what n needs that lies deepest: no place outside it can compute n. */
static uint32_t deepest(const ae *x, const ae_node *n) {
    if (n->kind == AE_CONST || n->kind == AE_SYMADDR) return x->body_rgn;
    if (n->kind == AE_OPAQUE || n->pinned) return n->def_rgn;
    uint32_t r = x->body_rgn;
    for (uint32_t k = 0; k < n->nargs; k++) {
        uint32_t a = en_at(x, n->args[k])->min_rgn;
        if (rg_at(x, a)->depth > rg_at(x, r)->depth) r = a;
    }
    return r;
}

/* The node like key, whose hash is h, or G_NONE. */
static uint32_t ae_find(const ae *x, const ae_node *key, uint32_t h) {
    if (!x->ht_cap) return G_NONE;
    for (uint32_t slot = h & (x->ht_cap - 1); x->ht[slot].idx; slot = (slot + 1) & (x->ht_cap - 1)) {
        const uint32_t id = x->ht[slot].idx - 1;
        if (x->ht[slot].hash == h && ae_same(en_at(x, id), key)) return id;
    }
    return G_NONE;
}

static uint32_t ae_intern(ae *x, const ae_node *key) {
    if (x->err != G_OK) return 0;
    if (key->kind != AE_OPAQUE) {
        if (x->nodes.len * 2 >= x->ht_cap && !ht_grow(x)) return 0;
        uint32_t h = ae_hash(key);
        const uint32_t old = ae_find(x, key, h), mask = x->ht_cap - 1;
        if (old != G_NONE) return old;
        uint32_t slot = h & mask;
        while (x->ht[slot].idx) slot = (slot + 1) & mask;
        ae_node n = *key;
        n.min_rgn = deepest(x, key);
        n.place_rgn = G_NONE;
        n.emitted_v = G_NONE;
        n.first_slot = UINT32_MAX;
        n.mark_rgn = G_NONE;
        uint32_t id = 0;
        if ((x->err = g_vec_push(&x->nodes, &x->a, &n, &id)) != G_OK) return 0;
        x->ht[slot] = (h_entry){h, id + 1};
        return id;
    }
    ae_node n = *key;
    n.min_rgn = deepest(x, key);
    n.place_rgn = G_NONE;
    n.emitted_v = G_NONE;
    n.first_slot = UINT32_MAX;
    n.mark_rgn = G_NONE;
    uint32_t id = 0;
    if ((x->err = g_vec_push(&x->nodes, &x->a, &n, &id)) != G_OK) return 0;
    return id;
}

static uint32_t ae_const_int(ae *x, g_ty ty, u128 val, uint32_t loc) {
    unsigned bits = g_ty_bits(ty, x->ptr_bits);
    val = u128_norm(val, bits);
    ae_node k = {.kind = AE_CONST, .ty = (uint8_t)ty, .c_lo = val.lo, .c_hi = val.hi, .loc = loc};
    return ae_intern(x, &k);
}

static uint32_t ae_const_flt(ae *x, g_ty ty, uint64_t bits, uint32_t loc) {
    ae_node k = {.kind = AE_CONST, .ty = (uint8_t)ty, .c_lo = bits, .c_hi = 0, .loc = loc};
    return ae_intern(x, &k);
}

static uint32_t ae_symaddr(ae *x, uint32_t sym, uint32_t loc) {
    ae_node k = {.kind = AE_SYMADDR, .ty = G_TY_PTR, .aux = sym, .loc = loc};
    return ae_intern(x, &k);
}

static uint32_t ae_opaque(ae *x, uint32_t orig_v, g_ty ty, uint32_t def_rgn) {
    ae_node k = {.kind = AE_OPAQUE, .ty = (uint8_t)ty, .pinned = 1, .def_rgn = def_rgn, .orig_v = orig_v};
    return ae_intern(x, &k);
}

static bool is_comm(g_op op, unsigned sub) {
    return op == G_ADD || op == G_MUL || op == G_AND || op == G_OR || op == G_XOR ||
           (op == G_ICMP && (sub == G_ICMP_EQ || sub == G_ICMP_NE));
}

static bool is_int_const(const ae *x, uint32_t id, u128 *out) {
    const ae_node *n = en_at(x, id);
    if (n->kind == AE_CONST && g_ty_is_int((g_ty)n->ty)) {
        if (out) *out = (u128){n->c_lo, n->c_hi};
        return true;
    }
    return false;
}

static uint32_t ae_make_pure(ae *x, g_op op, unsigned sub, unsigned flags, g_ty ty,
                             const uint32_t *args, uint32_t nargs, uint32_t def_rgn, uint32_t loc);

/* Node id when it is a pure node of op, whose second operand is the constant *c when c is not null. */
static const ae_node *is_pure(const ae *x, uint32_t id, g_op op, u128 *c) {
    const ae_node *n = en_at(x, id);
    if (n->kind != AE_PURE || n->op != op || n->pinned || (c && !is_int_const(x, n->args[1], c))) return nullptr;
    return n;
}

/* Whether id is v - ((v + b) & -2^k) with 0 <= b < 2^k, as g_pass_div.c writes the signed remainder of v
 * by 2^k. Whatever b is, that is 0 exactly when the low k bits of v are. */
static bool is_rem_pow2(const ae *x, uint32_t id, unsigned bits, uint32_t *v, unsigned *k) {
    u128 c;
    const ae_node *sub = is_pure(x, id, G_SUB, nullptr);
    const ae_node *and = sub ? is_pure(x, sub->args[1], G_AND, &c) : nullptr;
    if (!and) return false;
    int pk = u128_pow2_k(u128_sub((u128){0, 0}, c, bits), bits);
    const ae_node *add = pk >= 1 && (unsigned)pk < bits ? is_pure(x, and->args[0], G_ADD, nullptr) : nullptr;
    if (!add) return false;
    *v = sub->args[0];
    *k = (unsigned)pk;
    for (unsigned j = 0; j < 2; j++) /* the operands of an add stand in either order */
        if (add->args[j] == *v && is_pure(x, add->args[1 - j], G_SHR_U, &c) && c.hi == 0 && c.lo == bits - *k) return true;
    return false;
}

static uint32_t ae_fold_or_simplify(ae *x, g_op op, unsigned sub, unsigned flags, g_ty ty,
                                    uint32_t *args, uint32_t nargs, uint32_t def_rgn, uint32_t loc) {
    bool pinned = (flags & G_NF_NT) != 0;
    if (pinned) {
        /* .nt operations may not be rewritten or hoisted out of their guard. */
        ae_node k = {.kind = AE_PURE, .op = (uint8_t)op, .sub = (uint8_t)sub, .ty = (uint8_t)ty,
                     .flags = (uint8_t)flags, .pinned = 1, .nargs = nargs, .def_rgn = def_rgn, .loc = loc};
        for (uint32_t i = 0; i < nargs; i++) k.args[i] = args[i];
        return ae_intern(x, &k);
    }

    if (is_comm(op, sub) && nargs == 2) {
        bool c0 = is_int_const(x, args[0], nullptr);
        bool c1 = is_int_const(x, args[1], nullptr);
        if (c0 && !c1) { uint32_t t = args[0]; args[0] = args[1]; args[1] = t; }
        else if (!c0 && !c1 && args[0] > args[1]) { uint32_t t = args[0]; args[0] = args[1]; args[1] = t; }
    }

    u128 c0 = {0, 0}, c1 = {0, 0}, c2 = {0, 0};
    bool h0 = nargs >= 1 && is_int_const(x, args[0], &c0);
    bool h1 = nargs >= 2 && is_int_const(x, args[1], &c1);
    bool h2 = nargs >= 3 && is_int_const(x, args[2], &c2);
    unsigned bits = g_ty_bits(ty, x->ptr_bits);

    /* The rules below are about one number: lanes are only shared (select may still fold). */
    bool lanes = g_ty_is_lane(ty) || (nargs && g_ty_is_lane((g_ty)en_at(x, args[0])->ty));
    if (lanes && op != G_SELECT) goto make;

    /* Constant folding for pure integer operations (i1..i128). */
    switch (op) {
    case G_ADD:
        if (h0 && h1) return ae_const_int(x, ty, u128_add(c0, c1, bits), loc);
        if (h1 && u128_is_zero(c1)) return args[0];
        break;
    case G_SUB:
        if (h0 && h1) return ae_const_int(x, ty, u128_sub(c0, c1, bits), loc);
        if (h1 && u128_is_zero(c1)) return args[0];
        if (args[0] == args[1]) return ae_const_int(x, ty, (u128){0, 0}, loc);
        break;
    case G_MUL:
        if (h0 && h1) return ae_const_int(x, ty, u128_mul(c0, c1, bits), loc);
        if (h1 && u128_is_zero(c1)) return ae_const_int(x, ty, (u128){0, 0}, loc);
        if (h1 && u128_is_one(c1)) return args[0];
        if (h1 && bits >= 2) {
            int pk = u128_pow2_k(c1, bits);
            if (pk >= 1 && (unsigned)pk < bits) {
                uint32_t sh = ae_const_int(x, ty, (u128){(uint64_t)pk, 0}, loc);
                uint32_t na[2] = {args[0], sh};
                return ae_make_pure(x, G_SHL, 0, 0, ty, na, 2, def_rgn, loc);
            }
        }
        break;
    case G_MULHI_U:
        if (h0 && h1) return ae_const_int(x, ty, u128_mulhi_u(c0, c1, bits), loc);
        break;
    case G_MULHI_S:
        if (h0 && h1) return ae_const_int(x, ty, u128_mulhi_s(c0, c1, bits), loc);
        break;
    case G_AND:
        if (h0 && h1) return ae_const_int(x, ty, u128_norm((u128){c0.lo & c1.lo, c0.hi & c1.hi}, bits), loc);
        if (h1 && u128_is_zero(c1)) return ae_const_int(x, ty, (u128){0, 0}, loc);
        if (h1 && u128_is_all_ones(c1, bits)) return args[0];
        if (args[0] == args[1]) return args[0];
        break;
    case G_OR:
        if (h0 && h1) return ae_const_int(x, ty, u128_norm((u128){c0.lo | c1.lo, c0.hi | c1.hi}, bits), loc);
        if (h1 && u128_is_zero(c1)) return args[0];
        if (h1 && u128_is_all_ones(c1, bits)) return args[1];
        if (args[0] == args[1]) return args[0];
        break;
    case G_XOR:
        if (h0 && h1) return ae_const_int(x, ty, u128_norm((u128){c0.lo ^ c1.lo, c0.hi ^ c1.hi}, bits), loc);
        if (h1 && u128_is_zero(c1)) return args[0];
        if (args[0] == args[1]) return ae_const_int(x, ty, (u128){0, 0}, loc);
        break;
    case G_SHL:
        if (h0 && h1) return ae_const_int(x, ty, u128_shl(c0, (unsigned)(c1.lo & (bits - 1u)), bits), loc);
        if (h1 && (c1.lo & (bits - 1u)) == 0) return args[0];
        if (h0 && u128_is_zero(c0)) return ae_const_int(x, ty, (u128){0, 0}, loc);
        break;
    case G_SHR_U:
        if (h0 && h1) return ae_const_int(x, ty, u128_shr_u(c0, (unsigned)(c1.lo & (bits - 1u)), bits), loc);
        if (h1 && (c1.lo & (bits - 1u)) == 0) return args[0];
        if (h0 && u128_is_zero(c0)) return ae_const_int(x, ty, (u128){0, 0}, loc);
        if (h1 && (c1.lo & (bits - 1u)) == bits - 1u) { /* the sign bit, which shr.s keeps in its place */
            const ae_node *in = is_pure(x, args[0], G_SHR_S, nullptr);
            if (in) return ae_make_pure(x, G_SHR_U, 0, 0, ty, (uint32_t[]){in->args[0], args[1]}, 2, def_rgn, loc);
        }
        break;
    case G_SHR_S:
        if (h0 && h1) return ae_const_int(x, ty, u128_shr_s(c0, (unsigned)(c1.lo & (bits - 1u)), bits), loc);
        if (h1 && (c1.lo & (bits - 1u)) == 0) return args[0];
        if (h0 && u128_is_zero(c0)) return ae_const_int(x, ty, (u128){0, 0}, loc);
        break;
    case G_ROTL:
        if (h0 && h1) return ae_const_int(x, ty, u128_rotl(c0, (unsigned)(c1.lo & (bits - 1u)), bits), loc);
        if (h1 && (c1.lo & (bits - 1u)) == 0) return args[0];
        if (h0 && u128_is_zero(c0)) return ae_const_int(x, ty, (u128){0, 0}, loc);
        break;
    case G_CLZ:
        if (h0) return ae_const_int(x, ty, (u128){u128_clz(c0, bits), 0}, loc);
        break;
    case G_CTZ:
        if (h0) return ae_const_int(x, ty, (u128){u128_ctz(c0, bits), 0}, loc);
        break;
    case G_POPCNT:
        if (h0) return ae_const_int(x, ty, (u128){u128_popcnt(c0, bits), 0}, loc);
        break;
    case G_BSWAP:
        if (h0) return ae_const_int(x, ty, u128_bswap(c0, bits), loc);
        if (bits <= 8) return args[0];
        break;
    case G_ICMP: {
        g_ty aty = (g_ty)en_at(x, args[0])->ty;
        unsigned ab = g_ty_bits(aty, x->ptr_bits);
        if (g_ty_is_int(aty) && h0 && h1)
            return ae_const_int(x, G_TY_I1, (u128){u128_icmp((g_icmp)sub, c0, c1, ab) ? 1ull : 0ull, 0}, loc);
        if (args[0] == args[1]) {
            bool res = sub == G_ICMP_EQ || sub == G_ICMP_SLE || sub == G_ICMP_SGE ||
                       sub == G_ICMP_ULE || sub == G_ICMP_UGE;
            return ae_const_int(x, G_TY_I1, (u128){res ? 1ull : 0ull, 0}, loc);
        }
        /* icmp.{ne,eq}(zext(b: i1), 0) -> b / !b (or inverted icmp) */
        if (g_ty_is_int(aty) && h1 && u128_is_zero(c1) && (sub == G_ICMP_NE || sub == G_ICMP_EQ)) {
            const ae_node *lhs = en_at(x, args[0]);
            if (lhs->kind == AE_PURE && lhs->op == G_ZEXT && en_at(x, lhs->args[0])->ty == G_TY_I1) {
                uint32_t b = lhs->args[0];
                if (sub == G_ICMP_NE) return b;
                const ae_node *bn = en_at(x, b);
                if (bn->kind == AE_PURE && bn->op == G_ICMP) {
                    uint32_t ia[2] = {bn->args[0], bn->args[1]};
                    return ae_make_pure(x, G_ICMP, icmp_inv((g_icmp)bn->sub), 0, G_TY_I1, ia, 2, def_rgn, loc);
                }
                uint32_t one = ae_const_int(x, G_TY_I1, (u128){1, 0}, loc);
                uint32_t xa[2] = {b, one};
                return ae_make_pure(x, G_XOR, 0, 0, G_TY_I1, xa, 2, def_rgn, loc);
            }
            uint32_t v;
            unsigned k;
            if (is_rem_pow2(x, args[0], ab, &v, &k)) {
                uint32_t low = ae_const_int(x, aty, u128_sub(u128_shl((u128){1, 0}, k, ab), (u128){1, 0}, ab), loc);
                uint32_t ra[2] = {ae_make_pure(x, G_AND, 0, 0, aty, (uint32_t[]){v, low}, 2, def_rgn, loc), args[1]};
                return ae_make_pure(x, G_ICMP, sub, 0, G_TY_I1, ra, 2, def_rgn, loc);
            }
            if ((lhs = is_pure(x, args[0], G_SUB, nullptr))) /* a - b is 0 when a is b */
                return ae_make_pure(x, G_ICMP, sub, 0, G_TY_I1, (uint32_t[]){lhs->args[0], lhs->args[1]}, 2, def_rgn, loc);
        }
        if (g_ty_is_int(aty) && h1 && (sub == G_ICMP_NE || sub == G_ICMP_EQ)) { /* v + c is d when v is d - c */
            u128 c;
            const ae_node *n = is_pure(x, args[0], G_ADD, &c);
            bool plus = n != nullptr;
            if (n || (n = is_pure(x, args[0], G_SUB, &c))) {
                uint32_t v = n->args[0], d = ae_const_int(x, aty, plus ? u128_sub(c1, c, ab) : u128_add(c1, c, ab), loc);
                return ae_make_pure(x, G_ICMP, sub, 0, G_TY_I1, (uint32_t[]){v, d}, 2, def_rgn, loc);
            }
        }
        break;
    }
    case G_SELECT:
        if (h0) return u128_is_zero(c0) ? args[2] : args[1];
        if (args[1] == args[2]) return args[1];
        (void)h2;
        (void)c2;
        break;
    case G_ZEXT: {
        unsigned ab = g_ty_bits((g_ty)en_at(x, args[0])->ty, x->ptr_bits);
        if (h0) return ae_const_int(x, ty, u128_norm(c0, ab), loc);
        break;
    }
    case G_SEXT: {
        unsigned ab = g_ty_bits((g_ty)en_at(x, args[0])->ty, x->ptr_bits);
        if (h0) return ae_const_int(x, ty, u128_sext(c0, ab, bits), loc);
        break;
    }
    case G_TRUNC: {
        if (h0) return ae_const_int(x, ty, u128_norm(c0, bits), loc);
        const ae_node *inner = en_at(x, args[0]);
        if (inner->kind == AE_PURE && (inner->op == G_ZEXT || inner->op == G_SEXT) &&
            (g_ty)en_at(x, inner->args[0])->ty == ty)
            return inner->args[0];
        break;
    }
    case G_PTRADD: {
        if (h1 && u128_is_zero(c1)) return args[0];
        const ae_node *base = en_at(x, args[0]);
        if (h1 && base->kind == AE_PURE && base->op == G_PTRADD) {
            u128 bc;
            if (is_int_const(x, base->args[1], &bc)) {
                if (en_at(x, base->args[1])->ty == en_at(x, args[1])->ty) {
                    u128 sum = u128_add(bc, c1, x->ptr_bits);
                    uint32_t off = ae_const_int(x, (g_ty)en_at(x, args[1])->ty, sum, loc);
                    uint32_t na[2] = {base->args[0], off};
                    return ae_make_pure(x, G_PTRADD, 0, 0, G_TY_PTR, na, 2, def_rgn, loc);
                }
            }
        }
        break;
    }
    default:
        break;
    }

make:;
    ae_node k = {.kind = AE_PURE, .op = (uint8_t)op, .sub = (uint8_t)sub, .ty = (uint8_t)ty,
                 .flags = (uint8_t)flags, .pinned = 0, .nargs = nargs, .def_rgn = def_rgn, .loc = loc};
    for (uint32_t i = 0; i < nargs; i++) k.args[i] = args[i];
    return ae_intern(x, &k);
}

static uint32_t ae_make_pure(ae *x, g_op op, unsigned sub, unsigned flags, g_ty ty,
                             const uint32_t *args, uint32_t nargs, uint32_t def_rgn, uint32_t loc) {
    uint32_t buf[3] = {0, 0, 0};
    for (uint32_t i = 0; i < nargs && i < 3; i++) buf[i] = args[i];
    return ae_fold_or_simplify(x, op, sub, flags, ty, buf, nargs, def_rgn, loc);
}

/* ---- skeleton construction & constant `if` folding -------------------------------------- */

static uint32_t new_sk_rgn(ae *x, g_rkind kind, uint32_t parent_rgn, uint32_t depth) {
    sk_rgn r = {.rkind = (uint8_t)kind, .parent_rgn = parent_rgn, .depth = depth, .dst_rgn = {G_NONE}};
    g_vec_init(&r.items, sizeof(sk_item), alignof(sk_item));
    uint32_t id = 0;
    if ((x->err = g_vec_push(&x->rgns, &x->a, &r, &id)) != G_OK) return 0;
    return id;
}

static bool rgn_is_ancestor(const ae *x, uint32_t anc, uint32_t dec) {
    while (dec != G_NONE) {
        if (dec == anc) return true;
        dec = rg_at(x, dec)->parent_rgn;
    }
    return false;
}

static bool has_any_non_yield_exit(const g_mod *m, uint32_t rg, uint32_t depth_from_arm) {
    const g_regioninfo *ri = g_mod_rgn(m, (g_region){rg});
    for (uint32_t n = ri->first; n != G_NONE; n = g_mod_node(m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        if (ni->op == G_EXIT && ni->aux >= depth_from_arm) return true;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (has_any_non_yield_exit(m, ni->sub_rgn + k, depth_from_arm + 1)) return true;
    }
    return false;
}

static bool arm_is_foldable_yield(const g_mod *m, uint32_t arm_rgn) {
    const g_regioninfo *ri = g_mod_rgn(m, (g_region){arm_rgn});
    if (ri->last == G_NONE) return false;
    const g_nodeinfo *last = g_mod_node(m, (g_node){ri->last});
    if (last->op != G_EXIT || last->aux != 0) return false;
    /* No earlier node or nested node may exit to this `if` or an outer region. */
    for (uint32_t n = ri->first; n != ri->last; n = g_mod_node(m, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        if (ni->op == G_EXIT) return false;
        for (uint32_t k = 0; k < ni->nsub; k++)
            if (has_any_non_yield_exit(m, ni->sub_rgn + k, 1)) return false;
    }
    return true;
}

static void push_sk_args(ae *x, const uint32_t *args, uint32_t n, uint32_t *off) {
    *off = x->sk_args.len;
    for (uint32_t i = 0; i < n; i++)
        if ((x->err = g_vec_push(&x->sk_args, &x->a, &args[i], nullptr)) != G_OK) return;
}

static void push_sk_res(ae *x, const uint32_t *res, uint32_t n, uint32_t *off) {
    *off = x->sk_res.len;
    for (uint32_t i = 0; i < n; i++)
        if ((x->err = g_vec_push(&x->sk_res, &x->a, &res[i], nullptr)) != G_OK) return;
}

/* Records the checks of an arm that is left out whole. */
static void drop_arm(ae *x, uint32_t rg, uint32_t if_loc) {
    for (uint32_t n = g_mod_rgn(x->src, (g_region){rg})->first; n != G_NONE && x->err == G_OK;
         n = g_mod_node(x->src, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->src, (g_node){n});
        if (ni->op == G_TRAPIF) {
            g_dropinfo d = {.sym = x->sym, .trap = ni->aux, .loc = ni->loc, .by_loc = if_loc, .why = G_DROP_DEAD};
            x->err = g_mod_drop(x->dst, &d);
        }
        for (uint32_t k = 0; k < ni->nsub; k++) drop_arm(x, ni->sub_rgn + k, if_loc);
    }
}

/* The plain operation of one that tells of its overflow, or G_OP_COUNT. */
static g_op without_overflow(g_op op) {
    switch (op) {
    case G_ADDO_S: case G_ADDO_U: return G_ADD;
    case G_SUBO_S: case G_SUBO_U: return G_SUB;
    case G_MULO_S: case G_MULO_U: return G_MUL;
    default: return G_OP_COUNT;
    }
}

/* The first result of the same operation as ni, with overflow told, made earlier in region sk_id or in one
 * around it, so on every way here; G_NONE when there is none, and ni is then what later ones find. It is kept
 * as a node of its own that nothing asks for, pinned to the region it stands in. */
static uint32_t made_before(ae *x, const g_nodeinfo *ni, uint32_t sk_id) {
    ae_node k = {.kind = AE_PURE, .op = ni->op, .sub = ni->sub, .flags = ni->flags, .pinned = 1, .nargs = 2, .orig_v = ni->res,
                 .ty = g_mod_val(x->src, (g_val){ni->res})->ty,
                 .args = {x->val_en[g_mod_arg(x->src, ni, 0)], x->val_en[g_mod_arg(x->src, ni, 1)]}};
    if (without_overflow((g_op)ni->op) != G_SUB && k.args[0] > k.args[1]) { /* either order is the same */
        const uint32_t t = k.args[0];
        k.args[0] = k.args[1], k.args[1] = t;
    }
    for (uint32_t r = sk_id; r != G_NONE; r = rg_at(x, r)->parent_rgn) {
        k.def_rgn = r;
        const uint32_t id = ae_find(x, &k, ae_hash(&k));
        if (id != G_NONE) return en_at(x, id)->orig_v;
    }
    k.def_rgn = sk_id;
    (void)ae_intern(x, &k);
    return G_NONE;
}

static void build_rgn(ae *x, uint32_t src_rg, uint32_t sk_id, uint32_t exit_shift, bool is_inlined_arm,
                      const g_nodeinfo *folded_if) {
    const g_regioninfo *ri = g_mod_rgn(x->src, (g_region){src_rg});
    for (uint32_t n = ri->first; n != G_NONE && x->err == G_OK; n = g_mod_node(x->src, (g_node){n})->next) {
        const g_nodeinfo *ni = g_mod_node(x->src, (g_node){n});
        g_op op = (g_op)ni->op;
        g_opkind kind = g_op_kind(op);

        /* Skip the trailing yield of a folded `if` arm and bind the `if`'s results instead. */
        if (is_inlined_arm && n == ri->last && op == G_EXIT && ni->aux == 0) {
            for (uint32_t k = 0; k < folded_if->nres; k++) {
                uint32_t rv = folded_if->res + k;
                uint32_t av = g_mod_arg(x->src, ni, k);
                if (g_mod_val(x->src, (g_val){rv})->ty == G_TY_ST) {
                    uint32_t root = av;
                    while (x->st_alias[root] != root) root = x->st_alias[root];
                    x->st_alias[rv] = root;
                } else {
                    x->val_en[rv] = x->val_en[av];
                }
            }
            return;
        }

        if (kind == G_OPK_PLAIN && (g_op_flags(op) & G_OPF_PURE) && ni->nres == 1 && ni->nargs <= 3) {
            if (op == G_CONST) {
                g_ty ty = (g_ty)ni->ty;
                const g_const *c = g_mod_const(x->src, ni->aux);
                uint32_t eid = g_ty_is_float(ty) ? ae_const_flt(x, ty, c->lo, ni->loc)
                                                 : ae_const_int(x, ty, (u128){c->lo, c->hi}, ni->loc);
                x->val_en[ni->res] = eid;
            } else if (op == G_SYMADDR) {
                x->val_en[ni->res] = ae_symaddr(x, ni->aux, ni->loc);
            } else {
                uint32_t a[3] = {0, 0, 0};
                for (uint32_t k = 0; k < ni->nargs; k++) a[k] = x->val_en[g_mod_arg(x->src, ni, k)];
                x->val_en[ni->res] =
                    ae_make_pure(x, op, ni->sub, ni->flags, (g_ty)ni->ty, a, ni->nargs, sk_id, ni->loc);
            }
            continue;
        }

        if (kind == G_OPK_PLAIN && op != G_CONST && (ni->flags & G_NF_NT) && ni->nres == 1 && ni->nargs <= 3) {
            uint32_t a[3] = {0, 0, 0};
            for (uint32_t k = 0; k < ni->nargs; k++) a[k] = x->val_en[g_mod_arg(x->src, ni, k)];
            x->val_en[ni->res] =
                ae_make_pure(x, op, ni->sub, ni->flags, (g_ty)ni->ty, a, ni->nargs, sk_id, ni->loc);
            continue;
        }

        const g_op plain = without_overflow(op);
        if (plain != G_OP_COUNT) {
            const uint32_t a[2] = {x->val_en[g_mod_arg(x->src, ni, 0)], x->val_en[g_mod_arg(x->src, ni, 1)]};
            if (!x->asked[ni->res + 1]) {
                x->val_en[ni->res] = ae_make_pure(x, plain, 0, 0, (g_ty)g_mod_val(x->src, (g_val){ni->res})->ty, a, 2, sk_id, ni->loc);
                continue;
            }
            const uint32_t before = made_before(x, ni, sk_id);
            if (before != G_NONE) {
                x->val_en[ni->res] = x->val_en[before];
                x->val_en[ni->res + 1] = x->val_en[before + 1];
                continue;
            }
        }

        /* Constant `if` folding. */
        if (op == G_IF) {
            uint32_t ce = x->val_en[g_mod_arg(x->src, ni, 0)];
            u128 cv;
            if (is_int_const(x, ce, &cv)) {
                uint32_t arm = u128_is_zero(cv) ? ni->sub_rgn + 1 : ni->sub_rgn;
                if (arm_is_foldable_yield(x->src, arm)) {
                    drop_arm(x, 2 * ni->sub_rgn + 1 - arm, ni->loc);
                    build_rgn(x, arm, sk_id, exit_shift + 1, true, ni);
                    continue;
                }
            }
        }

        /* Skeleton item (side-effect, multi-res pure, region, or terminator). */
        uint32_t arg_buf[64], res_buf[64];
        uint32_t *ab = ni->nargs <= 64 ? arg_buf : nullptr;
        uint32_t *rb = ni->nres <= 64 ? res_buf : nullptr;
        void *tmp;
        if (ni->nargs > 64) {
            if ((x->err = g_arena_alloc(&x->a, (size_t)ni->nargs * sizeof(uint32_t), alignof(uint32_t), &tmp)) != G_OK)
                return;
            ab = tmp;
        }
        if (ni->nres > 64) {
            if ((x->err = g_arena_alloc(&x->a, (size_t)ni->nres * sizeof(uint32_t), alignof(uint32_t), &tmp)) != G_OK)
                return;
            rb = tmp;
        }
        for (uint32_t k = 0; k < ni->nargs; k++) {
            uint32_t av = g_mod_arg(x->src, ni, k);
            ab[k] = g_mod_val(x->src, (g_val){av})->ty == G_TY_ST ? G_NONE : x->val_en[av];
        }

        if (op == G_EXIT) {
            const uint32_t to = g_pass_given_to(x->src, n);
            for (uint32_t k = 0; k < ni->nargs; k++) {
                uint32_t *one = &x->given[to + k];
                *one = *one == G_NONE || *one == ab[k] ? ab[k] : GIVEN_MANY;
            }
        }

        sk_item it = {.src_node = n, .nargs = ni->nargs, .nres = ni->nres, .exit_shift = exit_shift};
        push_sk_args(x, ab, ni->nargs, &it.args_off);
        if (x->err != G_OK) return;

        if (kind == G_OPK_REGION) {
            it.kind = op == G_IF ? SK_IF : op == G_SWITCH ? SK_SWITCH : op == G_BLOCK ? SK_BLOCK : SK_LOOP;
            it.nsub = ni->nsub;
            uint32_t d = rg_at(x, sk_id)->depth + 1;
            /* Allocate sub-regions contiguously. */
            it.sub_off = x->rgns.len;
            for (uint32_t k = 0; k < ni->nsub; k++) {
                const g_regioninfo *sri = g_mod_rgn(x->src, (g_region){ni->sub_rgn + k});
                uint32_t srid = new_sk_rgn(x, (g_rkind)sri->kind, sk_id, d);
                if (x->err != G_OK) return;
                sk_rgn *sr = rg_at(x, srid);
                sr->nparams = sri->nparams;
                sr->param_en_off = x->sk_params.len;
                for (uint32_t p = 0; p < sri->nparams; p++) {
                    uint32_t pv = sri->params + p;
                    g_ty pt = (g_ty)g_mod_val(x->src, (g_val){pv})->ty;
                    uint32_t eid = pt == G_TY_ST ? G_NONE : ae_opaque(x, pv, pt, srid);
                    x->val_en[pv] = eid;
                    if ((x->err = g_vec_push(&x->sk_params, &x->a, &eid, nullptr)) != G_OK) return;
                }
            }
            for (uint32_t k = 0; k < ni->nsub; k++)
                build_rgn(x, ni->sub_rgn + k, it.sub_off + k, 0, false, nullptr);
        } else {
            it.kind = kind == G_OPK_TERM ? SK_TERM : SK_OP;
        }

        for (uint32_t k = 0; k < ni->nres; k++) {
            uint32_t rv = ni->res + k;
            g_ty rt = (g_ty)g_mod_val(x->src, (g_val){rv})->ty;
            uint32_t eid = rt == G_TY_ST ? G_NONE : ae_opaque(x, rv, rt, sk_id);
            /* What every way out gives, if it can be had out here, is the result; g_pass_merge then
             * leaves the result out. */
            const uint32_t one = x->given[rv];
            const bool same = rt != G_TY_ST && kind == G_OPK_REGION && one < GIVEN_MANY && rgn_is_ancestor(x, en_at(x, one)->min_rgn, sk_id);
            x->val_en[rv] = same ? one : eid;
            rb[k] = eid;
        }
        push_sk_res(x, rb, ni->nres, &it.res_en_off);
        if (x->err != G_OK) return;
        if ((x->err = g_vec_push(&rg_at(x, sk_id)->items, &x->a, &it, nullptr)) != G_OK) return;
    }
}

/* ---- LCA placement, loop-invariant hoisting & DCE --------------------------------------- */

static uint32_t rgn_lca(const ae *x, uint32_t a, uint32_t b) {
    if (a == G_NONE) return b;
    if (b == G_NONE) return a;
    while (rg_at(x, a)->depth > rg_at(x, b)->depth) a = rg_at(x, a)->parent_rgn;
    while (rg_at(x, b)->depth > rg_at(x, a)->depth) b = rg_at(x, b)->parent_rgn;
    while (a != b) {
        a = rg_at(x, a)->parent_rgn;
        b = rg_at(x, b)->parent_rgn;
    }
    return a;
}

static void require_en(ae *x, uint32_t eid, uint32_t rgn) {
    if (eid == G_NONE) return;
    ae_node *n = en_at(x, eid);
    if (n->kind == AE_OPAQUE) return;
    if (n->pinned) {
        n->place_rgn = n->def_rgn;
        return;
    }
    n->place_rgn = rgn_lca(x, n->place_rgn, rgn);
}

static uint32_t hoist_out_of_loops(const ae *x, uint32_t r, uint32_t min_r) {
    if (r == G_NONE || min_r == G_NONE) return r;
    if (!rgn_is_ancestor(x, min_r, r)) return min_r;
    uint32_t cur = r, best = r;
    while (cur != min_r && cur != G_NONE) {
        if (rg_at(x, cur)->rkind == G_RK_LOOP && rg_at(x, cur)->parent_rgn != G_NONE)
            best = rg_at(x, cur)->parent_rgn;
        cur = rg_at(x, cur)->parent_rgn;
    }
    return best;
}

static void compute_placement(ae *x) {
    uint32_t ne = x->nodes.len;
    /* 1. Seed demand from all skeleton items in all regions. */
    for (uint32_t r = 0; r < x->rgns.len; r++) {
        const sk_rgn *rg = rg_at(x, r);
        for (uint32_t i = 0; i < rg->items.len; i++) {
            const sk_item *it = g_vec_at(&rg->items, i);
            for (uint32_t k = 0; k < it->nargs; k++) {
                uint32_t eid = *(const uint32_t *)g_vec_at(&x->sk_args, it->args_off + k);
                require_en(x, eid, r);
            }
        }
    }

    /* 2. Walk descending ID: hoist pure nodes out of loops and propagate demand to operands. */
    for (uint32_t idx = ne; idx > 0; idx--) {
        uint32_t id = idx - 1;
        ae_node *n = en_at(x, id);
        if (n->kind == AE_OPAQUE || n->place_rgn == G_NONE) continue;
        if (n->kind == AE_CONST || n->kind == AE_SYMADDR) {
            n->place_rgn = x->body_rgn;
            continue;
        }
        uint32_t pr = n->pinned ? n->def_rgn : hoist_out_of_loops(x, n->place_rgn, n->min_rgn);
        n->place_rgn = pr;
        for (uint32_t k = 0; k < n->nargs; k++) require_en(x, n->args[k], pr);
    }
}

/* ---- emission back to dst --------------------------------------------------------------- */

static g_val emit_en(ae *x, uint32_t eid, uint32_t cur_sk_rgn) {
    ae_node *n = en_at(x, eid);
    if (n->emitted_v != G_NONE) return (g_val){n->emitted_v};
    g_b b;
    g_b_init(&b, x->dst, rg_at(x, n->place_rgn != G_NONE ? n->place_rgn : cur_sk_rgn)->dst_rgn);
    b.loc = n->loc;
    g_val out = {G_NONE};
    if (n->kind == AE_CONST) {
        g_ty ty = (g_ty)n->ty;
        if (g_ty_is_float(ty)) x->err = g_b_fconst(&b, ty, n->c_lo, &out);
        else x->err = g_b_iconst(&b, ty, n->c_lo, n->c_hi, &out);
    } else if (n->kind == AE_SYMADDR) {
        x->err = g_b_symaddr(&b, (g_sym){n->aux}, &out);
    } else if (n->kind == AE_PURE) {
        g_val av[3] = {{G_NONE}, {G_NONE}, {G_NONE}};
        for (uint32_t k = 0; k < n->nargs; k++) av[k] = emit_en(x, n->args[k], cur_sk_rgn);
        if (x->err != G_OK) return out;
        g_ty rt = (g_ty)n->ty;
        g_node nd;
        x->err = g_b_op(&b, (g_op)n->op, n->sub, n->flags, av, n->nargs, &rt, 1, 0, &nd);
        if (x->err == G_OK) out = g_node_result(x->dst, nd, 0);
    }
    n->emitted_v = out.i;
    return out;
}

static void mark_slot_needs(ae *x, uint32_t eid, uint32_t target_rgn, uint32_t slot) {
    if (eid == G_NONE) return;
    ae_node *n = en_at(x, eid);
    if (n->kind == AE_OPAQUE || n->kind == AE_CONST || n->kind == AE_SYMADDR) return;
    if (n->mark_rgn == target_rgn && n->mark_slot <= slot) return; /* all below it holds already */
    n->mark_rgn = target_rgn;
    n->mark_slot = slot;
    for (uint32_t k = 0; k < n->nargs; k++) mark_slot_needs(x, n->args[k], target_rgn, slot);
    if (n->place_rgn == target_rgn && n->first_slot == G_NONE && x->err == G_OK) {
        n->first_slot = slot;
        x->err = g_vec_push(&x->order, &x->a, &eid, nullptr);
    }
}

static void mark_rgn_needs(ae *x, uint32_t src_rgn, uint32_t anc_rgn, uint32_t anc_slot) {
    const sk_rgn *rg = rg_at(x, src_rgn);
    for (uint32_t i = 0; i < rg->items.len; i++) {
        const sk_item *it = g_vec_at(&rg->items, i);
        for (uint32_t k = 0; k < it->nargs; k++) {
            uint32_t eid = *(const uint32_t *)g_vec_at(&x->sk_args, it->args_off + k);
            mark_slot_needs(x, eid, anc_rgn, anc_slot);
        }
        for (uint32_t s = 0; s < it->nsub; s++)
            mark_rgn_needs(x, it->sub_off + s, anc_rgn, anc_slot);
    }
}

/* Whether operand k of a `next` is made of parameter k and constants alone, as i + 1 is. */
static bool steps_param(const ae *x, const sk_item *it, uint32_t k, uint32_t eid) {
    const g_nodeinfo *ni = g_mod_node(x->src, (g_node){it->src_node});
    if (ni->op != G_NEXT || eid == G_NONE || en_at(x, eid)->kind != AE_PURE) return false;
    const uint32_t own = x->val_en[g_mod_rgn(x->src, (g_region){ni->rgn})->params + k];
    const ae_node *n = en_at(x, eid);
    bool has = false;
    for (uint32_t j = 0; j < n->nargs; j++) {
        if (n->args[j] == own) has = true;
        else if (en_at(x, n->args[j])->kind != AE_CONST) return false;
    }
    return has;
}

static void emit_leaf_args(ae *x, uint32_t eid) {
    ae_node *n = en_at(x, eid);
    if (n->kind == AE_OPAQUE || n->leaves_out || x->err != G_OK) return;
    n->leaves_out = true;
    if (n->kind == AE_CONST || n->kind == AE_SYMADDR) (void)emit_en(x, eid, x->body_rgn);
    for (uint32_t k = 0; k < n->nargs; k++) emit_leaf_args(x, n->args[k]);
}

static void emit_leaves(ae *x, uint32_t src_rgn) {
    const sk_rgn *rg = rg_at(x, src_rgn);
    for (uint32_t i = 0; i < rg->items.len; i++) {
        const sk_item *it = g_vec_at(&rg->items, i);
        for (uint32_t k = 0; k < it->nargs; k++) {
            uint32_t eid = *(const uint32_t *)g_vec_at(&x->sk_args, it->args_off + k);
            if (eid != G_NONE) emit_leaf_args(x, eid);
        }
        for (uint32_t s = 0; s < it->nsub; s++) emit_leaves(x, it->sub_off + s);
    }
}

static void emit_rgn(ae *x, uint32_t sk_id, g_val *st_map) {
    sk_rgn *rg = rg_at(x, sk_id);
    /* The nodes placed in this region, in the order they are first asked for: that depends on the
     * program alone, not on which pass brought a node here first. */
    uint32_t next = x->order.len;
    for (uint32_t i = 0; i < rg->items.len; i++) {
        const sk_item *it = g_vec_at(&rg->items, i);
        /* What only steps a parameter of the loop comes last: before the others it would keep the old
         * value and the new one alive together. */
        for (int last = 0; last < 2; last++)
            for (uint32_t k = 0; k < it->nargs; k++) {
                uint32_t eid = *(const uint32_t *)g_vec_at(&x->sk_args, it->args_off + k);
                if (steps_param(x, it, k, eid) == (last == 1)) mark_slot_needs(x, eid, sk_id, i);
            }
        for (uint32_t s = 0; s < it->nsub; s++) mark_rgn_needs(x, it->sub_off + s, sk_id, i);
    }

    const uint32_t end = x->order.len;

    /* Constants and symaddrs, all placed in the function body, first and in such an order too. */
    if (sk_id == x->body_rgn) emit_leaves(x, sk_id);

    for (uint32_t i = 0; i < rg->items.len && x->err == G_OK; i++) {
        const sk_item *it = g_vec_at(&rg->items, i);
        /* Emit pure e-nodes placed in this region whose first consumer is item i. */
        for (; next < end && x->err == G_OK; next++) {
            uint32_t id = *(const uint32_t *)g_vec_at(&x->order, next);
            if (en_at(x, id)->first_slot != i) break;
            (void)emit_en(x, id, sk_id);
        }

        const g_nodeinfo *ni = g_mod_node(x->src, (g_node){it->src_node});
        g_b b;
        g_b_init(&b, x->dst, rg->dst_rgn);
        b.loc = ni->loc;

        g_val abuf[64];
        g_ty rbuf[64];
        g_val *av = ni->nargs <= 64 ? abuf : nullptr;
        g_ty *rt = ni->nres <= 64 ? rbuf : nullptr;
        void *tmp;
        if (ni->nargs > 64) {
            if ((x->err = g_arena_alloc(&x->a, (size_t)ni->nargs * sizeof(g_val), alignof(g_val), &tmp)) != G_OK)
                return;
            av = tmp;
        }
        if (ni->nres > 64) {
            if ((x->err = g_arena_alloc(&x->a, (size_t)ni->nres * sizeof(g_ty), alignof(g_ty), &tmp)) != G_OK)
                return;
            rt = tmp;
        }
        for (uint32_t k = 0; k < ni->nargs; k++) {
            uint32_t src_v = g_mod_arg(x->src, ni, k);
            if (g_mod_val(x->src, (g_val){src_v})->ty == G_TY_ST) {
                uint32_t sv = src_v;
                while (x->st_alias[sv] != sv) sv = x->st_alias[sv];
                av[k] = st_map[sv];
            } else {
                uint32_t eid = *(const uint32_t *)g_vec_at(&x->sk_args, it->args_off + k);
                av[k] = emit_en(x, eid, sk_id);
            }
        }
        for (uint32_t k = 0; k < ni->nres; k++) rt[k] = (g_ty)g_mod_val(x->src, (g_val){ni->res + k})->ty;

        g_node out_n = {G_NONE};
        if (it->kind == SK_IF) {
            g_region tr, er;
            x->err = g_b_if(&b, av[0], rt, ni->nres, &out_n, &tr, &er);
            if (x->err != G_OK) return;
            rg_at(x, it->sub_off)->dst_rgn = tr;
            rg_at(x, it->sub_off + 1)->dst_rgn = er;
            emit_rgn(x, it->sub_off, st_map);
            emit_rgn(x, it->sub_off + 1, st_map);
        } else if (it->kind == SK_SWITCH) {
            uint32_t nc = ni->nsub - 1;
            uint64_t cbuf[64];
            uint64_t *cs = nc <= 64 ? cbuf : nullptr;
            if (nc > 64) {
                if ((x->err = g_arena_alloc(&x->a, (size_t)nc * sizeof(uint64_t), alignof(uint64_t), &tmp)) != G_OK)
                    return;
                cs = tmp;
            }
            for (uint32_t k = 0; k < nc; k++) cs[k] = g_mod_const(x->src, ni->aux + k)->lo;
            g_region first_r;
            x->err = g_b_switch(&b, av[0], cs, nc, rt, ni->nres, &out_n, &first_r);
            if (x->err != G_OK) return;
            for (uint32_t k = 0; k < ni->nsub; k++) {
                rg_at(x, it->sub_off + k)->dst_rgn = (g_region){first_r.i + k};
                emit_rgn(x, it->sub_off + k, st_map);
            }
        } else if (it->kind == SK_BLOCK) {
            g_region br;
            x->err = g_b_block(&b, rt, ni->nres, &out_n, &br);
            if (x->err != G_OK) return;
            rg_at(x, it->sub_off)->dst_rgn = br;
            emit_rgn(x, it->sub_off, st_map);
        } else if (it->kind == SK_LOOP) {
            g_region lr;
            x->err = g_b_loop(&b, av, ni->nargs, rt, ni->nres, &out_n, &lr);
            if (x->err != G_OK) return;
            sk_rgn *lrg = rg_at(x, it->sub_off);
            lrg->dst_rgn = lr;
            const g_regioninfo *src_lr = g_mod_rgn(x->src, (g_region){ni->sub_rgn});
            for (uint32_t p = 0; p < src_lr->nparams; p++) {
                uint32_t pv = src_lr->params + p;
                g_val dp = g_region_param(x->dst, lr, p);
                if (g_mod_val(x->src, (g_val){pv})->ty == G_TY_ST) {
                    st_map[pv] = dp;
                } else {
                    uint32_t pe = *(const uint32_t *)g_vec_at(&x->sk_params, lrg->param_en_off + p);
                    en_at(x, pe)->emitted_v = dp.i;
                }
            }
            emit_rgn(x, it->sub_off, st_map);
        } else {
            uint32_t aux = ni->aux;
            if ((g_op)ni->op == G_CONST) {
                const g_const *c = g_mod_const(x->src, ni->aux);
                g_const nc = *c;
                if ((x->err = g_vec_push(&x->dst->consts, &x->dst->arena, &nc, &aux)) != G_OK) return;
            } else if ((g_op)ni->op == G_SLOT) {
                const g_const *c = g_mod_const(x->src, ni->aux);
                g_const nc = *c;
                if ((x->err = g_vec_push(&x->dst->consts, &x->dst->arena, &nc, &aux)) != G_OK) return;
            } else if ((g_op)ni->op == G_EXIT && aux > 0) {
                /* Only exits targeting regions outside a folded `if` decrease depth. */
                aux -= it->exit_shift;
            }
            x->err = g_b_op(&b, (g_op)ni->op, ni->sub, ni->flags, av, ni->nargs, rt, ni->nres, aux, &out_n);
        }
        if (x->err != G_OK) return;

        for (uint32_t k = 0; k < ni->nres; k++) {
            uint32_t rv = ni->res + k;
            g_val dr = g_node_result(x->dst, out_n, k);
            if (rt[k] == G_TY_ST) {
                st_map[rv] = dr;
            } else {
                uint32_t re = *(const uint32_t *)g_vec_at(&x->sk_res, it->res_en_off + k);
                en_at(x, re)->emitted_v = dr.i;
            }
        }
    }
}

static g_err opt_func(const g_mod *src, g_mod *dst, uint32_t sym_idx, const bool *asked) {
    const g_syminfo *ssi = g_mod_sym(src, (g_sym){sym_idx});
    const g_syminfo *dsi = g_mod_sym(dst, (g_sym){sym_idx});
    ae x = {.src = src, .dst = dst, .sym = sym_idx, .asked = asked, .ptr_bits = src->ptr_bits,
            .ptr_int_ty = src->ptr_bits == 32 ? G_TY_I32 : G_TY_I64};
    g_arena_init(&x.a, 0);
    g_vec_init(&x.nodes, sizeof(ae_node), alignof(ae_node));
    g_vec_init(&x.rgns, sizeof(sk_rgn), alignof(sk_rgn));
    g_vec_init(&x.order, sizeof(uint32_t), alignof(uint32_t));
    g_vec_init(&x.sk_args, sizeof(uint32_t), alignof(uint32_t));
    g_vec_init(&x.sk_res, sizeof(uint32_t), alignof(uint32_t));
    g_vec_init(&x.sk_params, sizeof(uint32_t), alignof(uint32_t));

    void *p1, *p2, *p3, *p4;
    size_t nvals = (size_t)src->vals.len + 1;
    if ((x.err = g_arena_alloc(&x.a, nvals * sizeof(uint32_t), alignof(uint32_t), &p1)) != G_OK ||
        (x.err = g_arena_alloc(&x.a, nvals * sizeof(g_val), alignof(g_val), &p2)) != G_OK ||
        (x.err = g_arena_alloc(&x.a, nvals * sizeof(uint32_t), alignof(uint32_t), &p3)) != G_OK ||
        (x.err = g_arena_alloc(&x.a, nvals * sizeof(uint32_t), alignof(uint32_t), &p4)) != G_OK) {
        g_arena_free(&x.a);
        return x.err;
    }
    x.val_en = p1;
    g_val *st_map = p2;
    x.st_alias = p3;
    x.given = p4;
    memset(x.given, 0xff, nvals * sizeof(uint32_t));
    memset(x.val_en, 0xff, nvals * sizeof(uint32_t));
    memset(st_map, 0xff, nvals * sizeof(g_val));
    for (size_t i = 0; i < nvals; i++) x.st_alias[i] = (uint32_t)i;

    x.body_rgn = new_sk_rgn(&x, G_RK_FUNC, G_NONE, 0);
    rg_at(&x, x.body_rgn)->dst_rgn = (g_region){dsi->body};
    const g_regioninfo *sbody = g_mod_rgn(src, (g_region){ssi->body});
    for (uint32_t k = 0; k < sbody->nparams; k++) {
        uint32_t pv = sbody->params + k;
        g_ty pt = (g_ty)g_mod_val(src, (g_val){pv})->ty;
        g_val dp = g_region_param(dst, (g_region){dsi->body}, k);
        if (pt == G_TY_ST) {
            st_map[pv] = dp;
        } else {
            uint32_t eid = ae_opaque(&x, pv, pt, x.body_rgn);
            x.val_en[pv] = eid;
            en_at(&x, eid)->emitted_v = dp.i;
        }
    }
    build_rgn(&x, ssi->body, x.body_rgn, 0, false, nullptr);
    if (x.err == G_OK) compute_placement(&x);
    if (x.err == G_OK) emit_rgn(&x, x.body_rgn, st_map);
    g_err e = x.err;
    g_arena_free(&x.a);
    return e;
}

g_err g_pass_aegraph(g_mod *m, bool *changed) {
    if (!m || !changed) return G_ERR_INVALID_ARG;
    g_mod dst;
    g_err e = g_pass_clone_decls(m, &dst);
    if (e != G_OK) return e;
    g_arena a;
    g_arena_init(&a, 0);
    void *p;
    if ((e = g_arena_alloc(&a, (size_t)m->vals.len + 1, 1, &p)) == G_OK) {
        bool *asked = p;
        memset(asked, 0, (size_t)m->vals.len + 1);
        for (uint32_t n = 0; n < m->nodes.len; n++) {
            const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
            for (uint32_t k = 0; k < ni->nargs; k++) asked[g_mod_arg(m, ni, k)] = true;
        }
        for (uint32_t s = 0; s < m->syms.len && e == G_OK; s++)
            if (g_mod_sym(m, (g_sym){s})->kind == G_SK_FUNC) e = opt_func(m, &dst, s, asked);
    }
    g_arena_free(&a);
    if (e != G_OK) {
        g_mod_free(&dst);
        return e;
    }
    return g_pass_commit_if_changed(m, &dst, changed);
}
