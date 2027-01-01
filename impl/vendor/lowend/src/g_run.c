/* g_run.c - the G-IR interpreter (see g_run.h).
 *
 * One loop runs one node at a time. Where control goes next is kept in three stacks of
 * its own: calls (the function, where its frame of values starts, where its region nodes
 * start on the region stack, and the call node to come back to), region nodes entered and
 * not yet left, and values. A region node pushes itself and starts the region it picks;
 * `exit k` pops k region nodes and gives its values to the node then on top; `next` gives
 * them to the parameters of the loop body on top; `return` pops the call. Values a
 * terminator passes are copied out before any is written, so `next %b, %a` swaps.
 *
 * Integers are computed in 128 bits (256 for the high half of a product and for overflow)
 * and cut to the type's width. Floats are computed by the host in its own type of that
 * width, one operation per statement so nothing is fused, except where the host's answer
 * is not fixed: the square root, conversions between floats and integers, min and max are
 * worked out here bit by bit. The meanings are those written beside each operation in
 * g_ops.inc. The value shapes are switched over with no default (see g_ops.h).
 *
 * Memory (see g_run.h) is a stack of objects with a stack of their bytes beside it, and a
 * shadow byte per byte that says whether it was written. A call's slots sit above the
 * objects of the calls that made it, so returning pops them all; a slot that dies in the
 * middle (its node runs again) is taken out at once, and the objects above it, all of the
 * same call, move down. Pointers name an object by id and address, never by its place.
 */
#include "g_run.h"

#include <float.h>
#include <string.h>

/* No fusing: gcc does not fuse in ISO C mode (-std=c23); clang needs to be told. */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif
static_assert(FLT_EVAL_METHOD == 0, "float and double operations must round to their own width");

typedef unsigned _BitInt(128) u128;
typedef signed _BitInt(128) s128;
typedef unsigned _BitInt(256) u256;
typedef signed _BitInt(256) s256;

#define G_RUN_END_NAME_(id, s) s,
static const char *const g_run_end_names[G_RUN_END_COUNT] = {G_RUN_ENDS(G_RUN_END_NAME_)};
#undef G_RUN_END_NAME_

const char *g_run_end_name(g_run_end e) { return (unsigned)e < G_RUN_END_COUNT ? g_run_end_names[e] : "?"; }

#define G_RUN_WHY_TEXT_(id, s) s,
static const char *const g_run_why_texts[G_RUN_WHY_COUNT] = {G_RUN_WHYS(G_RUN_WHY_TEXT_)};
#undef G_RUN_WHY_TEXT_

const char *g_run_why_text(g_run_why w) { return (unsigned)w < G_RUN_WHY_COUNT ? g_run_why_texts[w] : "?"; }

void g_trap_why(const g_mod *m, uint32_t trap, uint32_t node, g_sink *s) {
    bool has_node = node != G_NONE && node < m->nodes.len;
    if (trap != G_NONE) {
        const g_trapinfo *ti = g_mod_trapinfo(m, (g_trap){trap});
        g_put(s, "trap ");
        g_put_u64(s, ti->code);
        g_put(s, ": ");
        g_putn(s, ti->msg, ti->msglen);
    } else {
        g_put(s, "'");
        if (has_node) g_put(s, g_op_name((g_op)g_mod_node(m, (g_node){node})->op));
        g_put(s, "' trapped (no trap code)");
    }
}

void g_trap_text(const g_mod *m, uint32_t trap, uint32_t node, g_sink *s) {
    g_trap_why(m, trap, node, s);
    if (node != G_NONE && node < m->nodes.len) g_put_loc(m, g_mod_node(m, (g_node){node})->loc, s);
}

typedef struct {
    uint32_t fn;   /* symbol */
    uint32_t base; /* first value slot */
    uint32_t ctl;  /* region stack height at the call */
    uint32_t ret;  /* the call node to go on after, G_NONE for the outermost call */
    uint32_t obj;  /* object stack height at the call */
} frame;

enum { FIRST_ADDR = 0x10000, GAP = 16 }; /* objects never touch: one past the end is no other's */

/* ---- stacks ----------------------------------------------------------------------------- */

/* Makes room for `need` items of `size` bytes in the stack at *buf, copying the `used`
 * ones when it moves. The old block stays in the arena: doubling bounds the waste. */
static g_err grow(g_runner *r, void **buf, uint32_t *cap, uint64_t need, uint32_t used, size_t size) {
    if (need <= *cap) return G_OK;
    if (need > UINT32_MAX / 2) return G_ERR_NOMEM;
    uint32_t c = *cap ? *cap : 64;
    while (c < need) c *= 2;
    void *p;
    g_err e = g_arena_alloc(&r->arena, (size_t)c * size, 16, &p);
    if (e != G_OK) return e == G_ERR_OVERFLOW ? G_ERR_NOMEM : e;
    if (used) memcpy(p, *buf, (size_t)used * size);
    *buf = p;
    *cap = c;
    return G_OK;
}

/* ---- objects ---------------------------------------------------------------------------- */

static uint64_t addr_mask(const g_runner *r) { return r->m->ptr_bits >= 64 ? UINT64_MAX : (1ull << r->m->ptr_bits) - 1; }

/* Pushes a new object; *made is false when it would pass max_bytes or the address space
 * (nothing changes then). Slot bytes start unwritten, the others written. */
static g_err new_obj(g_runner *r, uint64_t size, uint64_t align, g_run_objkind kind, uint32_t node, uint32_t call,
                     uint64_t max_bytes, bool *made) {
    *made = false;
    if (size > max_bytes || r->live_bytes > max_bytes - size) return G_OK;
    uint64_t a = align > GAP ? align : GAP;
    uint64_t lim = addr_mask(r);
    if (r->next_addr > lim - (a - 1)) return G_OK;
    uint64_t addr = (r->next_addr + a - 1) & ~(a - 1);
    if (addr > lim || size > lim - addr || lim - addr - size < GAP) return G_OK;
    if ((uint64_t)r->nbytes + size > UINT32_MAX / 2) return G_OK;
    uint32_t c1 = r->bcap, c2 = r->bcap;
    void *pb = r->bytes, *ps = r->shadow, *po = r->objs;
    g_err e = grow(r, &pb, &c1, (uint64_t)r->nbytes + size, r->nbytes, 1);
    if (e == G_OK) e = grow(r, &ps, &c2, (uint64_t)r->nbytes + size, r->nbytes, 1);
    if (e != G_OK) return e;
    if (r->ncls) {
        void *pm = r->marks;
        if ((e = grow(r, &pm, &r->mcap, (uint64_t)r->nbytes + size, r->nbytes, 2 * (size_t)r->clsw)) != G_OK) return e;
        r->marks = pm;
        if (size) memset(r->marks + (size_t)r->nbytes * 2 * r->clsw, 0, (size_t)size * 2 * r->clsw);
    }
    r->bytes = pb;
    r->shadow = ps;
    r->bcap = c1;
    if ((e = grow(r, &po, &r->ocap, (uint64_t)r->nobj + 1, r->nobj, sizeof(g_run_obj))) != G_OK) return e;
    r->objs = po;
    if (size) {
        memset(r->bytes + r->nbytes, 0, (size_t)size);
        memset(r->shadow + r->nbytes, kind == G_RUN_OBJ_SLOT ? 0 : 1, (size_t)size);
    }
    r->objs[r->nobj++] = (g_run_obj){.id = ++r->next_id, .addr = addr, .size = size, .at = r->nbytes,
                                     .node = node, .call = call, .ctx = r->cur, .kind = (uint8_t)kind};
    r->nbytes += (uint32_t)size;
    r->next_addr = addr + size + GAP;
    r->live_bytes += size;
    *made = true;
    return G_OK;
}

/* Pops objects down to n left. */
static void pop_to(g_runner *r, uint32_t n) {
    if (n >= r->nobj) return;
    for (uint32_t k = n; k < r->nobj; k++) r->live_bytes -= r->objs[k].size;
    r->nbytes = (uint32_t)r->objs[n].at;
    r->nobj = n;
}

/* Takes object k out; the objects above it and their bytes move down. */
static void remove_obj(g_runner *r, uint32_t k) {
    uint64_t size = r->objs[k].size, at = r->objs[k].at, tail = r->nbytes - (at + size);
    if (tail) {
        memmove(r->bytes + at, r->bytes + at + size, (size_t)tail);
        memmove(r->shadow + at, r->shadow + at + size, (size_t)tail);
        if (r->ncls) {
            size_t w = 2 * (size_t)r->clsw;
            memmove(r->marks + at * w, r->marks + (at + size) * w, (size_t)tail * w);
        }
    }
    for (uint32_t j = k + 1; j < r->nobj; j++) {
        r->objs[j - 1] = r->objs[j];
        r->objs[j - 1].at -= size;
    }
    r->nobj--;
    r->nbytes -= (uint32_t)size;
    r->live_bytes -= size;
}

/* Takes out the slots that calls of c from this depth on made. */
static void drop_slots(g_runner *r, uint32_t c, uint32_t depth) {
    for (uint32_t k = r->nobj; k-- > r->nkeep;)
        if (r->objs[k].kind == G_RUN_OBJ_SLOT && r->objs[k].ctx == c && r->objs[k].call >= depth) remove_obj(r, k);
}

/* The object with this id, or -1 when it died (or was never made). */
static int64_t find_id(const g_runner *r, uint64_t id) {
    uint32_t lo = 0, hi = r->nobj;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (r->objs[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < r->nobj && r->objs[lo].id == id ? (int64_t)lo : -1;
}

static void end_ctx(g_runner *r, uint32_t c) {
    r->ctxs[c].live = false;
    r->ctxs[c].place = 0;
    drop_slots(r, c, 0);
}

/* Ends all whose stack is gone, then those whose stack was a slot of these. */
static void end_stackless(g_runner *r) {
    for (bool more = true; more;) {
        more = false;
        for (uint32_t c = 1; c < r->nctx; c++)
            if (r->ctxs[c].live && find_id(r, r->ctxs[c].stack) < 0) {
                end_ctx(r, c);
                more = true;
            }
    }
}

/* The id of the live object whose [addr, addr + size] holds a; 0 for none. */
static uint64_t find_addr(const g_runner *r, uint64_t a) {
    uint32_t lo = 0, hi = r->nobj;
    while (lo < hi) { /* the first object above a */
        uint32_t mid = lo + (hi - lo) / 2;
        if (r->objs[mid].addr <= a) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) return 0;
    const g_run_obj *o = &r->objs[lo - 1];
    return a - o->addr <= o->size ? o->id : 0;
}

/* ---- setup ------------------------------------------------------------------------------ */

static void number_region(g_runner *r, uint32_t rg, uint32_t *next) {
    const g_regioninfo *ri = g_mod_rgn(r->m, (g_region){rg});
    for (uint32_t k = 0; k < ri->nparams; k++) r->loc[ri->params + k] = (*next)++;
    for (uint32_t n = ri->first; n != G_NONE;) {
        const g_nodeinfo *ni = g_mod_node(r->m, (g_node){n});
        for (uint32_t k = 0; k < ni->nres; k++) r->loc[ni->res + k] = (*next)++;
        for (uint32_t k = 0; k < ni->nsub; k++) number_region(r, ni->sub_rgn + k, next);
        n = ni->next;
    }
}

/* Numbers the classes the module's statements name and gathers what each is disjoint from. */
static g_err init_classes(g_runner *r, const g_mod *m) {
    if (m->disjoints.len == 0) return G_OK;
    g_classmap map;
    g_mod_classmap(m, &map);
    uint8_t named[256];
    for (uint32_t c = 1; c < 256; c++) {
        bool any = false;
        for (uint32_t k = 0; k < 32; k++) any |= map.bit[c][k] != 0;
        if (!any) continue;
        named[r->ncls++] = (uint8_t)c;
        r->clsix[c] = (uint8_t)r->ncls;
    }
    r->clsw = (r->ncls + 7) / 8;
    void *p;
    g_err e = g_arena_alloc(&r->arena, (size_t)r->ncls * r->clsw, 1, &p);
    if (e != G_OK) return e;
    r->clsfoe = p;
    memset(r->clsfoe, 0, (size_t)r->ncls * r->clsw);
    for (uint32_t i = 0; i < r->ncls; i++)
        for (uint32_t j = 0; j < r->ncls; j++)
            if (g_classes_disjoint(&map, named[i], named[j])) r->clsfoe[i * r->clsw + j / 8] |= (uint8_t)(1u << (j % 8));
    return G_OK;
}

g_err g_run_init(g_runner *r, const g_mod *m) { return g_run_init_at(r, m, FIRST_ADDR); }

g_err g_run_init_at(g_runner *r, const g_mod *m, uint64_t first) {
    if (r == nullptr || m == nullptr) return G_ERR_INVALID_ARG;
    if (first != FIRST_ADDR && (first == 0 || (first & ((1ull << 30) - 1)) || first >= (1ull << 62)))
        return G_ERR_INVALID_ARG;
    memset(r, 0, sizeof *r);
    g_err e = g_verify(m, nullptr, nullptr);
    if (e != G_OK) return e;
    r->m = m;
    r->next_addr = first;
    g_arena_init(&r->arena, 0);
    void *p;
    if ((e = g_arena_alloc(&r->arena, ((size_t)m->vals.len + 1) * sizeof(uint32_t), 8, &p)) != G_OK) goto fail;
    r->loc = p;
    if ((e = g_arena_alloc(&r->arena, ((size_t)m->syms.len + 1) * sizeof(uint32_t), 8, &p)) != G_OK) goto fail;
    r->nloc = p;
    if ((e = init_classes(r, m)) != G_OK) goto fail;
    /* object k is symbol k's */
    for (uint32_t s = 0; s < m->syms.len; s++) {
        const g_syminfo *si = g_mod_sym(m, (g_sym){s});
        uint32_t next = 0;
        if (si->kind == G_SK_FUNC) number_region(r, si->body, &next); /* nesting is bounded: verified */
        r->nloc[s] = next;
        bool data = si->kind == G_SK_DATA, made;
        e = new_obj(r, data ? si->nbytes : 0, data && si->align ? si->align : 1,
                    data ? G_RUN_OBJ_DATA : G_RUN_OBJ_FUNC, s, 0, UINT64_MAX, &made);
        if (e == G_OK && !made) e = G_ERR_NOMEM;
        if (e != G_OK) goto fail;
        if (data && si->nbytes) memcpy(r->bytes + r->objs[s].at, si->bytes, si->nbytes);
    }
    r->nkeep = r->nobj;
    return G_OK;
fail:
    g_arena_free(&r->arena);
    memset(r, 0, sizeof *r);
    return e;
}

void g_run_free(g_runner *r) {
    if (r == nullptr) return;
    g_arena_free(&r->arena);
    memset(r, 0, sizeof *r);
}

static g_word ptr_word(uint64_t addr, uint64_t id) { return (g_word){addr, id}; }

g_err g_run_alloc(g_runner *r, uint64_t size, uint32_t align, g_word *p) {
    if (r == nullptr || r->m == nullptr || p == nullptr || size == 0 || align == 0 || (align & (align - 1)) ||
        align > (1u << 30))
        return G_ERR_INVALID_ARG;
    pop_to(r, r->nkeep);
    bool made;
    g_err e = new_obj(r, size, align, G_RUN_OBJ_HOST, G_NONE, 0, UINT64_MAX, &made);
    if (e != G_OK) return e;
    if (!made) return G_ERR_NOMEM;
    r->nkeep = r->nobj;
    const g_run_obj *o = &r->objs[r->nobj - 1];
    *p = ptr_word(o->addr, o->id);
    return G_OK;
}

g_err g_run_symaddr(const g_runner *r, g_sym s, g_word *p) {
    if (r == nullptr || r->m == nullptr || p == nullptr || s.i >= r->m->syms.len) return G_ERR_INVALID_ARG;
    *p = ptr_word(r->objs[s.i].addr, r->objs[s.i].id);
    return G_OK;
}

g_err g_run_bytes(g_runner *r, g_word p, uint64_t n, unsigned char **out) {
    if (r == nullptr || r->m == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    pop_to(r, r->nkeep);
    int64_t k = find_id(r, p.hi);
    if (k < 0) return G_ERR_INVALID_ARG;
    const g_run_obj *o = &r->objs[k];
    if (o->kind == G_RUN_OBJ_FUNC || p.lo < o->addr || p.lo - o->addr > o->size ||
        n > o->size - (p.lo - o->addr))
        return G_ERR_INVALID_ARG;
    *out = r->bytes + o->at + (p.lo - o->addr);
    return G_OK;
}

const g_run_zero *g_run_zero_reads(const g_runner *r, uint32_t *n) {
    if (n) *n = r ? r->nzero : 0;
    return r ? r->zero : nullptr;
}

/* ---- integers --------------------------------------------------------------------------- */

static u128 mask(unsigned w) { return w >= 128 ? ~(u128)0 : ((u128)1 << w) - 1; }

/* x (w bits) read as signed */
static s128 sx(u128 x, unsigned w) {
    if (w < 128 && ((x >> (w - 1)) & 1)) x |= ~mask(w);
    return (s128)x;
}

static s128 smin(unsigned w) { return sx((u128)1 << (w - 1), w); }
static s128 smax(unsigned w) { return (s128)(mask(w) >> 1); }

static unsigned bitlen(u256 x) {
    unsigned n = 0;
    for (; x; x >>= 1) n++;
    return n;
}

static unsigned clz_w(u128 x, unsigned w) {
    unsigned n = 0;
    for (int b = (int)w - 1; b >= 0 && !((x >> b) & 1); b--) n++;
    return n;
}
static unsigned ctz_w(u128 x, unsigned w) {
    unsigned n = 0;
    for (unsigned b = 0; b < w && !((x >> b) & 1); b++) n++;
    return n;
}
static unsigned popcnt_w(u128 x) {
    unsigned n = 0;
    for (; x; x &= x - 1) n++;
    return n;
}
static u128 bswap_w(u128 x, unsigned w) {
    if (w < 8) return x; /* i1: no whole byte to move */
    u128 y = 0;
    for (unsigned b = 0; b < w / 8; b++) y = (y << 8) | ((x >> (8 * b)) & 0xff);
    return y;
}

typedef enum { I_OK, I_TRAP, I_NT_FALSE } iresult;

/* add .. rotl; div and rem trap (or, as .nt, meet their false proof) on 0 and MIN / -1 */
static iresult int_bin(g_op op, bool nt, u128 a, u128 b, unsigned w, u128 *out) {
    u128 m = mask(w);
    s128 sa = sx(a, w), sb = sx(b, w);
    unsigned s = (unsigned)(b % w);
    switch (op) {
    case G_ADD: *out = (a + b) & m; return I_OK;
    case G_SUB: *out = (a - b) & m; return I_OK;
    case G_MUL: *out = (a * b) & m; return I_OK;
    case G_MULHI_U: *out = (u128)(((u256)a * (u256)b) >> w) & m; return I_OK;
    case G_MULHI_S: *out = (u128)(u256)(((s256)sa * (s256)sb) >> w) & m; return I_OK;
    case G_DIV_U:
    case G_REM_U:
        if (b == 0) return nt ? I_NT_FALSE : I_TRAP;
        *out = op == G_DIV_U ? a / b : a % b;
        return I_OK;
    case G_DIV_S:
    case G_REM_S:
        if (b == 0 || (sa == smin(w) && sb == -1)) return nt ? I_NT_FALSE : I_TRAP;
        *out = (u128)(op == G_DIV_S ? sa / sb : sa % sb) & m;
        return I_OK;
    case G_AND: *out = a & b; return I_OK;
    case G_OR: *out = a | b; return I_OK;
    case G_XOR: *out = a ^ b; return I_OK;
    case G_SHL: *out = (a << s) & m; return I_OK;
    case G_SHR_U: *out = a >> s; return I_OK;
    case G_SHR_S: *out = (u128)(sa >> s) & m; return I_OK;
    case G_ROTL: *out = s == 0 ? a : ((a << s) | (a >> (w - s))) & m; return I_OK;
    default: return I_TRAP; /* not an operation of this shape: the verifier refused it */
    }
}

/* (value, overflowed) */
static void int_ovf(g_op op, u128 a, u128 b, unsigned w, u128 *out, bool *ovf) {
    u128 m = mask(w);
    s256 sa = sx(a, w), sb = sx(b, w), sr = 0;
    u256 ua = a, ub = b;
    switch (op) {
    case G_ADDO_U: *ovf = ua + ub > m; break;
    case G_SUBO_U: *ovf = a < b; break;
    case G_MULO_U: *ovf = ua * ub > m; break;
    case G_ADDO_S: sr = sa + sb; *ovf = sr < smin(w) || sr > smax(w); break;
    case G_SUBO_S: sr = sa - sb; *ovf = sr < smin(w) || sr > smax(w); break;
    case G_MULO_S: sr = sa * sb; *ovf = sr < smin(w) || sr > smax(w); break;
    default: *ovf = false; break;
    }
    switch (op) {
    case G_ADDO_U: case G_ADDO_S: *out = (a + b) & m; break;
    case G_SUBO_U: case G_SUBO_S: *out = (a - b) & m; break;
    default: *out = (a * b) & m; break;
    }
}

static bool icmp(unsigned pred, u128 a, u128 b, unsigned w) {
    s128 sa = sx(a, w), sb = sx(b, w);
    switch ((g_icmp)pred) {
    case G_ICMP_EQ: return a == b;
    case G_ICMP_NE: return a != b;
    case G_ICMP_SLT: return sa < sb;
    case G_ICMP_SLE: return sa <= sb;
    case G_ICMP_SGT: return sa > sb;
    case G_ICMP_SGE: return sa >= sb;
    case G_ICMP_ULT: return a < b;
    case G_ICMP_ULE: return a <= b;
    case G_ICMP_UGT: return a > b;
    case G_ICMP_UGE: return a >= b;
    case G_ICMP_COUNT: break;
    }
    return false;
}

/* ---- floats ----------------------------------------------------------------------------- */

/* The layout of a float of w (32 or 64) bits: p significand bits with the hidden one. */
typedef struct {
    unsigned p, ebits;
    int bias;
} fmt;

static fmt fmt_of(unsigned w) { return w == 32 ? (fmt){24, 8, 127} : (fmt){53, 11, 1023}; }

static u128 sign_bit(unsigned w) { return (u128)1 << (w - 1); }
static u128 qnan(unsigned w) { return w == 32 ? 0x7fc00000u : 0x7ff8000000000000ull; }
static bool is_nan(u128 x, unsigned w) {
    fmt f = fmt_of(w);
    u128 e = (x >> (f.p - 1)) & mask(f.ebits), frac = x & mask(f.p - 1);
    return e == mask(f.ebits) && frac != 0;
}
static double as_double(u128 x, unsigned w) { /* exact for both widths */
    if (w == 32) {
        uint32_t u = (uint32_t)x;
        float v;
        memcpy(&v, &u, sizeof v);
        return v;
    }
    uint64_t u = (uint64_t)x;
    double v;
    memcpy(&v, &u, sizeof v);
    return v;
}
static float as_float(u128 x) {
    uint32_t u = (uint32_t)x;
    float v;
    memcpy(&v, &u, sizeof v);
    return v;
}
static u128 bits_of_float(float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof u);
    return u;
}
static u128 bits_of_double(double v) {
    uint64_t u;
    memcpy(&u, &v, sizeof u);
    return u;
}

/* The finite x as (-1)^neg * m * 2^e with m an integer; false for NaN and infinity. */
static bool decode(u128 x, unsigned w, bool *neg, u128 *m, int *e) {
    fmt f = fmt_of(w);
    *neg = (x & sign_bit(w)) != 0;
    u128 be = (x >> (f.p - 1)) & mask(f.ebits), frac = x & mask(f.p - 1);
    if (be == mask(f.ebits)) return false;
    int emin = 1 - f.bias - (int)(f.p - 1);
    *m = be ? frac | ((u128)1 << (f.p - 1)) : frac;
    *e = be ? (int)be + emin - 1 : emin;
    return true;
}

/* (m, plus a bit below it when sticky) * 2^e rounded to nearest, ties to even, into a float
 * of w bits with the sign neg; m is not 0. */
static u128 encode(bool neg, u128 m, int e, bool sticky, unsigned w) {
    fmt f = fmt_of(w);
    int emin = 1 - f.bias;              /* of the smallest normal */
    int top = e + (int)bitlen(m) - 1;   /* exponent of the leading bit */
    int q = top - (int)(f.p - 1);       /* exponent of the last bit kept */
    if (q < emin - (int)(f.p - 1)) q = emin - (int)(f.p - 1);
    int shift = q - e;
    u128 k;
    if (shift <= 0) {
        k = m << -shift; /* exact, at most p bits; a sticky bit far below rounds down */
    } else if (shift > 128) {
        k = 0;           /* below half of the smallest step */
    } else {
        k = shift == 128 ? 0 : m >> shift;
        u128 rest = shift == 128 ? m : m & mask((unsigned)shift), half = (u128)1 << (shift - 1);
        if (rest > half || (rest == half && (sticky || (k & 1)))) k++;
    }
    if (k >> f.p) { /* rounding carried into a new bit */
        k >>= 1;
        q++;
    }
    u128 s = neg ? sign_bit(w) : 0;
    if (k == 0) return s;
    if (k >> (f.p - 1)) {
        int be = q + (int)(f.p - 1) + f.bias;
        if (be >= (int)mask(f.ebits)) return s | (mask(f.ebits) << (f.p - 1)); /* infinity */
        return s | (u128)be << (f.p - 1) | (k & mask(f.p - 1));
    }
    return s | k; /* subnormal */
}

static u128 isqrt(u128 x, bool *exact) {
    u128 res = 0, bit = (u128)1 << 126;
    while (bit > x) bit >>= 2;
    while (bit) {
        if (x >= res + bit) {
            x -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    *exact = x == 0;
    return res;
}

static u128 fsqrt_w(u128 x, unsigned w) {
    bool neg;
    u128 m;
    int e;
    if (!decode(x, w, &neg, &m, &e)) return is_nan(x, w) || (x & sign_bit(w)) ? qnan(w) : x; /* NaN, -inf, +inf */
    if (m == 0) return x; /* +0, -0 */
    if (neg) return qnan(w);
    fmt f = fmt_of(w);
    int k = 2 * (int)f.p + 4 - (int)bitlen(m); /* the root gets p + 2 bits or more */
    if (k < 0) k = 0;
    if ((e - k) & 1) k++;
    bool exact;
    u128 root = isqrt(m << k, &exact);
    return encode(false, root, (e - k) / 2, !exact, w);
}

/* min and max: NaN if either is; -0 is below +0 */
static u128 fminmax(bool max, u128 a, u128 b, unsigned w) {
    if (is_nan(a, w) || is_nan(b, w)) return qnan(w);
    double x = as_double(a, w), y = as_double(b, w);
    if (x == y) { /* equal, or zeros of either sign */
        bool an = (a & sign_bit(w)) != 0;
        return max ? (an ? b : a) : (an ? a : b);
    }
    return (x < y) != max ? a : b;
}

static bool fcmp(unsigned pred, u128 a, u128 b, unsigned w) {
    double x = as_double(a, w), y = as_double(b, w);
    bool uno = is_nan(a, w) || is_nan(b, w);
    switch ((g_fcmp)pred) {
    case G_FCMP_OEQ: return !uno && x == y;
    case G_FCMP_ONE: return !uno && x != y;
    case G_FCMP_OLT: return !uno && x < y;
    case G_FCMP_OLE: return !uno && x <= y;
    case G_FCMP_OGT: return !uno && x > y;
    case G_FCMP_OGE: return !uno && x >= y;
    case G_FCMP_ORD: return !uno;
    case G_FCMP_UEQ: return uno || x == y;
    case G_FCMP_UNE: return uno || x != y;
    case G_FCMP_ULT: return uno || x < y;
    case G_FCMP_ULE: return uno || x <= y;
    case G_FCMP_UGT: return uno || x > y;
    case G_FCMP_UGE: return uno || x >= y;
    case G_FCMP_UNO: return uno;
    case G_FCMP_COUNT: break;
    }
    return false;
}

static u128 flt_bin(g_op op, u128 a, u128 b, unsigned w) {
    if (op == G_FMIN || op == G_FMAX) return fminmax(op == G_FMAX, a, b, w);
    if (w == 32) {
        float x = as_float(a), y = as_float(b), z;
        switch (op) {
        case G_FADD: z = x + y; break;
        case G_FSUB: z = x - y; break;
        case G_FMUL: z = x * y; break;
        default: z = x / y; break;
        }
        return bits_of_float(z);
    }
    double x = as_double(a, 64), y = as_double(b, 64), z;
    switch (op) {
    case G_FADD: z = x + y; break;
    case G_FSUB: z = x - y; break;
    case G_FMUL: z = x * y; break;
    default: z = x / y; break;
    }
    return bits_of_double(z);
}

/* float to integer, toward zero; false when it is NaN, infinite or out of range */
static bool fcvt(u128 x, unsigned fw, bool sgn, unsigned w, u128 *out) {
    bool neg;
    u128 m;
    int e;
    if (!decode(x, fw, &neg, &m, &e)) return false;
    u256 mag;
    if (e >= 0) {
        if ((int)bitlen(m) + e > 129) return false;
        mag = (u256)m << e;
    } else {
        mag = -e >= 128 ? 0 : (u256)(m >> -e);
    }
    u256 lim = sgn ? (u256)1 << (w - 1) : ((u256)1 << w) - 1; /* the largest magnitude */
    if (neg ? (sgn ? mag > lim : mag != 0) : mag > (sgn ? lim - 1 : lim)) return false;
    *out = (u128)(neg ? -mag : mag) & mask(w);
    return true;
}

static u128 itof(u128 a, unsigned w, bool sgn, unsigned fw) {
    bool neg = sgn && ((a >> (w - 1)) & 1);
    u128 mag = neg ? (-a) & mask(w) : a; /* MIN keeps its magnitude 2^(w-1) */
    return mag ? encode(neg, mag, 0, false, fw) : 0;
}

/* ---- the run ---------------------------------------------------------------------------- */

typedef struct {
    g_runner *r;
    const g_mod *m;
    u128 *v;        /* the value stack, r->vals */
    frame *f;       /* r->frames */
    uint32_t nf;    /* calls on the stack */
    uint32_t nctl;  /* region nodes on the stack */
    uint32_t vtop;  /* value slots in use */
    uint64_t max_bytes;
    g_run_out *out;
} run;

static unsigned width(const run *x, uint32_t val) {
    return g_ty_bits((g_ty)g_mod_val(x->m, (g_val){val})->ty, x->m->ptr_bits);
}
static g_ty vty(const run *x, uint32_t val) { return (g_ty)g_mod_val(x->m, (g_val){val})->ty; }
static u128 *slot(run *x, uint32_t val) { return &x->v[x->f[x->nf - 1].base + x->r->loc[val]]; }
static u128 get(run *x, const g_nodeinfo *ni, uint32_t k) { return *slot(x, g_mod_arg(x->m, ni, k)); }

/* Copies the node's operands from `from` on into r->tmp, then the caller places them. */
static g_err take(run *x, const g_nodeinfo *ni, uint32_t from, uint32_t *n) {
    *n = ni->nargs - from;
    g_err e = grow(x->r, &x->r->tmp, &x->r->tcap, *n, 0, sizeof(u128));
    if (e != G_OK) return e;
    u128 *t = x->r->tmp;
    for (uint32_t k = 0; k < *n; k++) t[k] = get(x, ni, from + k);
    return G_OK;
}

static g_run_why access(run *x, u128 p, uint64_t n, uint64_t align, uint64_t *at, uint32_t *obj);
static g_err count_zero(run *x, uint32_t obj, uint64_t at, uint64_t nbytes, uint32_t node);
static bool stop(run *x, g_run_end end, uint32_t n);
static bool mem_stop(run *x, g_run_why why, uint32_t n);

/* Pops the call on top; its slots die with it. */
static void leave(run *x);

/* Pushes a frame for fn (a function); its parameters get r->tmp. For byval parameters, copies
 * the bytes into a fresh callee-owned slot; checks bounds/alignment of byval and sret. */
static g_err enter(run *x, uint32_t fn, uint32_t ret, uint32_t call_node, bool *stopped) {
    *stopped = false;
    g_runner *r = x->r;
    g_err e = grow(r, &r->frames, &r->fcap, (uint64_t)x->nf + 1, x->nf, sizeof(frame));
    if (e != G_OK) return e;
    x->f = r->frames;
    uint32_t need = r->nloc[fn];
    if ((uint64_t)x->vtop + need > UINT32_MAX / 2) return G_ERR_NOMEM;
    if ((e = grow(r, &r->vals, &r->vcap, (uint64_t)x->vtop + need, x->vtop, sizeof(u128))) != G_OK) return e;
    x->v = r->vals;
    if (need) memset(&x->v[x->vtop], 0, (size_t)need * sizeof(u128));
    x->f[x->nf++] = (frame){fn, x->vtop, x->nctl, ret, r->nobj};
    x->vtop += need;
    const g_syminfo *si = g_mod_sym(x->m, (g_sym){fn});
    const g_regioninfo *body = g_mod_rgn(x->m, (g_region){si->body});
    const u128 *t = r->tmp;
    for (uint32_t k = 0; k < body->nparams; k++) {
        u128 val = t[k];
        if (si->pabi && si->pabi[k].kind != G_PABI_NONE) {
            const g_structinfo *st = g_mod_structinfo(x->m, (g_struct){si->pabi[k].st});
            uint64_t at = 0;
            uint32_t obj = 0;
            g_run_why why = access(x, val, st->size, st->align, &at, &obj);
            if (why != G_RUN_WHY_NONE) {
                leave(x);
                mem_stop(x, why, call_node);
                *stopped = true;
                return G_OK;
            }
            if (si->pabi[k].kind == G_PABI_BYVAL) {
                if ((e = count_zero(x, obj, at, st->size, call_node)) != G_OK) {
                    leave(x);
                    return e;
                }
                uint64_t off_in_obj = (uint64_t)val - r->objs[obj].addr;
                bool made = false;
                if ((e = new_obj(r, st->size, st->align, G_RUN_OBJ_SLOT, call_node, x->nf - 1, x->max_bytes, &made)) != G_OK) {
                    leave(x);
                    return e;
                }
                if (!made) {
                    leave(x);
                    stop(x, G_RUN_BYTES, call_node);
                    *stopped = true;
                    return G_OK;
                }
                uint64_t src_at = r->objs[obj].at + off_in_obj;
                const g_run_obj *dst = &r->objs[r->nobj - 1];
                if (st->size) {
                    memcpy(r->bytes + dst->at, r->bytes + src_at, (size_t)st->size);
                    memset(r->shadow + dst->at, 1, (size_t)st->size);
                }
                val = (u128)dst->id << 64 | dst->addr;
            }
        }
        *slot(x, body->params + k) = val;
    }
    return G_OK;
}

/* Pops the call on top; its slots die with it. */
static void leave(run *x) {
    frame *fr = &x->f[--x->nf];
    x->vtop = fr->base;
    x->nctl = fr->ctl;
    if (x->r->nctx == 0) {
        pop_to(x->r, fr->obj);
        return;
    }
    drop_slots(x->r, x->r->cur, x->nf); /* those of others lie among them */
    end_stackless(x->r);
}

static bool stop(run *x, g_run_end end, uint32_t n) {
    x->out->end = end;
    x->out->node = n;
    return false;
}

static bool mem_stop(run *x, g_run_why why, uint32_t n) {
    x->out->why = why;
    return stop(x, G_RUN_MEMORY, n);
}

/* Region node n chooses its region and starts it; *next gets its first node. */
static g_err open_region(run *x, uint32_t n, const g_nodeinfo *ni, uint32_t *next) {
    g_runner *r = x->r;
    void *p = r->ctl;
    g_err e = grow(r, &p, &r->ccap, (uint64_t)x->nctl + 1, x->nctl, sizeof(uint32_t));
    if (e != G_OK) return e;
    r->ctl = p;
    uint32_t rg = ni->sub_rgn;
    if (ni->op == G_IF) {
        rg += (get(x, ni, 0) & 1) ? 0 : 1;
    } else if (ni->op == G_SWITCH) {
        u128 sel = get(x, ni, 0);
        u128 m = mask(width(x, g_mod_arg(x->m, ni, 0)));
        uint32_t ncase = ni->nsub - 1, k = 0;
        for (; k < ncase; k++) {
            const g_const *c = g_mod_const(x->m, ni->aux + k);
            if ((((u128)c->hi << 64 | c->lo) & m) == sel) break;
        }
        rg += k;
    } else if (ni->op == G_LOOP) {
        const g_regioninfo *body = g_mod_rgn(x->m, (g_region){rg});
        for (uint32_t k = 0; k < body->nparams; k++) *slot(x, body->params + k) = get(x, ni, k);
    }
    r->ctl[x->nctl++] = n;
    *next = g_mod_rgn(x->m, (g_region){rg})->first;
    return G_OK;
}

/* ---- memory ----------------------------------------------------------------------------- */

/* Checks that the n bytes at pointer p lie in one live data object, at an address that is
 * a multiple of align; *at gets their place in r->bytes and *obj the object. */
static g_run_why access(run *x, u128 p, uint64_t n, uint64_t align, uint64_t *at, uint32_t *obj) {
    g_runner *r = x->r;
    uint64_t id = (uint64_t)(p >> 64), a = (uint64_t)p;
    if (id == 0) return G_RUN_WHY_NO_OBJECT;
    int64_t k = find_id(r, id);
    if (k < 0) return G_RUN_WHY_DEAD;
    const g_run_obj *o = &r->objs[k];
    if (o->kind == G_RUN_OBJ_FUNC) return G_RUN_WHY_NOT_DATA;
    if (a < o->addr || a - o->addr > o->size || n > o->size - (a - o->addr)) return G_RUN_WHY_BOUNDS;
    if (a % align) return G_RUN_WHY_ALIGN;
    *at = o->at + (a - o->addr);
    *obj = (uint32_t)k;
    return G_RUN_WHY_NONE;
}

/* Counts the unwritten bytes among n at `at` of object obj, read by node n. */
static g_err count_zero(run *x, uint32_t obj, uint64_t at, uint64_t nbytes, uint32_t node) {
    g_runner *r = x->r;
    if (r->objs[obj].kind != G_RUN_OBJ_SLOT) return G_OK;
    uint64_t z = 0;
    for (uint64_t k = 0; k < nbytes; k++) z += r->shadow[at + k] == 0;
    if (z == 0) return G_OK;
    uint32_t sn = r->objs[obj].node;
    for (uint32_t k = 0; k < r->nzero; k++) {
        if (r->zero[k].slot == sn && r->zero[k].node == node) {
            r->zero[k].bytes += z;
            r->zero[k].times++;
            return G_OK;
        }
    }
    void *p = r->zero;
    g_err e = grow(r, &p, &r->zcap, (uint64_t)r->nzero + 1, r->nzero, sizeof(g_run_zero));
    if (e != G_OK) return e;
    r->zero = p;
    r->zero[r->nzero++] = (g_run_zero){sn, node, z, 1};
    return G_OK;
}

/* Bytes in memory of a value of type t: little-endian; a ptr keeps only its address. */
static unsigned mem_size(const run *x, g_ty t) { return (g_ty_bits(t, x->m->ptr_bits) + 7) / 8; }

static u128 read_mem(run *x, g_ty t, uint64_t at) {
    unsigned n = mem_size(x, t);
    u128 v = 0;
    for (unsigned k = n; k-- > 0;) v = v << 8 | x->r->bytes[at + k];
    if (t == G_TY_PTR) v |= (u128)find_addr(x->r, (uint64_t)v) << 64;
    return v;
}

static void write_mem(run *x, g_ty t, uint64_t at, u128 v) {
    unsigned n = mem_size(x, t);
    for (unsigned k = 0; k < n; k++) {
        x->r->bytes[at + k] = (unsigned char)(v >> (8 * k));
        x->r->shadow[at + k] = 1;
    }
}

/* Notes that n bytes at `at` are touched under class c; false when a statement forbids it. */
static bool touch(g_runner *r, uint8_t c, bool writes, uint64_t at, unsigned n) {
    if (r->ncls == 0 || r->clsix[c] == 0) return true;
    uint32_t i = r->clsix[c] - 1u, w = r->clsw;
    const unsigned char *foe = r->clsfoe + (size_t)i * w;
    for (unsigned k = 0; k < n; k++) {
        unsigned char *rd = r->marks + (size_t)(at + k) * 2 * w, *wr = rd + w;
        for (uint32_t j = 0; j < w; j++)
            if (foe[j] & (wr[j] | (writes ? rd[j] : 0))) return false;
        (writes ? wr : rd)[i / 8] |= (unsigned char)(1u << (i % 8));
    }
    return true;
}

/* the address a ptr value holds, for comparing */
static u128 addr_of(const run *x, u128 p) { return p & mask(x->m->ptr_bits); }

/* ---- stacks ------------------------------------------------------------------------------ */

enum { PLACE = 64, STACK_MIN = 1024 };

/* The place kept at p, which is n's: 64 bytes, a multiple of 16. */
static bool place_at(run *x, u128 p, uint32_t n, uint64_t *at) {
    uint32_t obj;
    const g_run_why why = access(x, p, PLACE, 16, at, &obj);
    return why == G_RUN_WHY_NONE || mem_stop(x, why, n);
}

/* Keeps at p a place for ctxs + c. Its number is not given twice, so one that was copied or used is told apart. */
static void keep_place(run *x, uint32_t c, u128 p, uint64_t at) {
    g_runner *r = x->r;
    g_run_ctx *to = &r->ctxs[c];
    to->place = ++r->next_place;
    to->at = (uint64_t)p;
    memset(r->bytes + at, 0xa5, PLACE);
    memset(r->shadow + at, 1, PLACE);
    for (unsigned k = 0; k < 8; k++) r->bytes[at + k] = (unsigned char)(to->place >> (8 * k));
}

static g_err push_ctx(g_runner *r, uint32_t *c) {
    for (*c = 1; *c < r->nctx && r->ctxs[*c].live;) ++*c;
    if (*c < r->nctx) return G_OK; /* its stacks serve again */
    void *p = r->ctxs;
    const g_err e = grow(r, &p, &r->xcap, (uint64_t)r->nctx + 1, r->nctx, sizeof(g_run_ctx));
    if (e != G_OK) return e;
    r->ctxs = p;
    r->ctxs[r->nctx++] = (g_run_ctx){0};
    return G_OK;
}

static bool new_ctx(run *x, uint32_t n, const g_nodeinfo *ni, g_err *err) {
    g_runner *r = x->r;
    const g_mod *m = x->m;
    const u128 p = get(x, ni, 0), stack = get(x, ni, 1), fn = get(x, ni, 3), arg = get(x, ni, 4);
    const uint64_t size = (uint64_t)get(x, ni, 2), lo = (uint64_t)stack;
    uint64_t at, sat;
    uint32_t obj;
    if (!place_at(x, p, n, &at)) return false;
    const g_run_why why = access(x, stack, size, 1, &sat, &obj);
    if (why != G_RUN_WHY_NONE) return mem_stop(x, why, n);
    if (size < STACK_MIN) return mem_stop(x, G_RUN_WHY_STACK, n);
    if (at < sat + size && sat < at + PLACE) return mem_stop(x, G_RUN_WHY_OVERLAP, n);
    const int64_t f = find_id(r, (uint64_t)(fn >> 64));
    if (f < 0 || r->objs[f].kind != G_RUN_OBJ_FUNC || (uint64_t)fn != r->objs[f].addr) return mem_stop(x, G_RUN_WHY_START, n);
    const uint32_t sym = r->objs[f].node;
    const g_syminfo *si = g_mod_sym(m, (g_sym){sym});
    const g_ftypeinfo *ft = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
    if (!(si->kind == G_SK_EXTERN || g_sym_is_cabi(si)) || ft->nparams != 2 || ft->nres != 1 || g_mod_ftype_param(m, ft, 0) != G_TY_PTR ||
        g_mod_ftype_param(m, ft, 1) != G_TY_ST || g_mod_ftype_result(m, ft, 0) != G_TY_ST || (si->pabi && si->pabi[0].kind != G_PABI_NONE))
        return mem_stop(x, G_RUN_WHY_START, n);
    if (si->kind != G_SK_FUNC) return stop(x, G_RUN_UNSUPPORTED, n);
    uint32_t c;
    if (r->nctx == 0) {
        if ((*err = push_ctx(r, &c)) != G_OK) return false;
        r->ctxs[0].live = true;
    }
    for (uint32_t k = 1; k < r->nctx; k++) /* what ran on these bytes is gone */
        if (r->ctxs[k].live && r->ctxs[k].stack == r->objs[obj].id && r->ctxs[k].lo < lo + size && lo < r->ctxs[k].hi) end_ctx(r, k);
    end_stackless(r);
    if (!r->ctxs[r->cur].live) return mem_stop(x, G_RUN_WHY_STACK, n);
    if ((*err = push_ctx(r, &c)) != G_OK) return false;
    if (!place_at(x, p, n, &at)) return false; /* objects moved */
    g_run_ctx *to = &r->ctxs[c];
    to->nf = to->nctl = to->vtop = 0;
    to->stack = (uint64_t)(stack >> 64);
    to->lo = lo;
    to->hi = lo + size;
    to->arg = (uint64_t)arg;
    to->arg_obj = (uint64_t)(arg >> 64);
    to->node = G_NONE;
    to->fn = sym;
    to->live = true;
    keep_place(x, c, p, at);
    return true;
}

/* Keeps this place and goes over to the other; when that one starts, r->tmp holds what its function gets. */
static bool swap_ctx(run *x, uint32_t n, const g_nodeinfo *ni, g_err *err) {
    g_runner *r = x->r;
    const u128 from = get(x, ni, 0), to = get(x, ni, 1);
    uint64_t at, tat, num = 0;
    uint32_t c = 0;
    if (!place_at(x, from, n, &at) || !place_at(x, to, n, &tat)) return false;
    if (at != tat && at < tat + PLACE && tat < at + PLACE) return mem_stop(x, G_RUN_WHY_OVERLAP, n);
    if (r->nctx == 0) {
        if ((*err = push_ctx(r, &c)) != G_OK) return false;
        r->ctxs[0].live = true;
    }
    keep_place(x, r->cur, from, at);
    for (unsigned k = 8; k-- > 0;) num = num << 8 | r->bytes[tat + k];
    for (c = 0; c < r->nctx; c++)
        if (r->ctxs[c].live && num && r->ctxs[c].place == num && r->ctxs[c].at == (uint64_t)to) break;
    if (c == r->nctx) return mem_stop(x, G_RUN_WHY_PLACE, n);
    g_run_ctx *was = &r->ctxs[r->cur], *now = &r->ctxs[c];
    was->node = n;
    was->vals = r->vals, was->frames = r->frames, was->ctl = r->ctl;
    was->vcap = r->vcap, was->fcap = r->fcap, was->ccap = r->ccap;
    was->nf = x->nf, was->nctl = x->nctl, was->vtop = x->vtop;
    r->vals = now->vals, r->frames = now->frames, r->ctl = now->ctl;
    r->vcap = now->vcap, r->fcap = now->fcap, r->ccap = now->ccap;
    x->nf = now->nf, x->nctl = now->nctl, x->vtop = now->vtop;
    x->v = r->vals, x->f = r->frames;
    r->cur = c;
    if ((*err = grow(r, &r->tmp, &r->tcap, 2, 0, sizeof(u128))) != G_OK) return false;
    ((u128 *)r->tmp)[0] = (u128)now->arg_obj << 64 | now->arg;
    ((u128 *)r->tmp)[1] = 0;
    return true;
}

/* Runs a memory or atomic node; false when the run stops there. */
static bool memory(run *x, uint32_t n, const g_nodeinfo *ni, g_err *err) {
    g_runner *r = x->r;
    g_op op = (g_op)ni->op;
    bool atomic = g_op_subk(op) == G_SUBK_ORDER || g_op_subk(op) == G_SUBK_RMW;
    uint64_t at, at2;
    uint32_t obj, obj2;
    g_run_why why;
    switch (op) {
    case G_LOAD:
    case G_ALOAD: {
        g_ty t = vty(x, ni->res);
        unsigned size = mem_size(x, t);
        if ((why = access(x, get(x, ni, 0), size, atomic ? size : ni->aux, &at, &obj))) return mem_stop(x, why, n);
        if (!atomic && !touch(r, ni->sub, false, at, size)) return mem_stop(x, G_RUN_WHY_CLASS, n);
        if ((*err = count_zero(x, obj, at, size, n)) != G_OK) return false;
        *slot(x, ni->res) = read_mem(x, t, at);
        return true;
    }
    case G_STORE:
    case G_ASTORE: {
        g_ty t = vty(x, g_mod_arg(x->m, ni, 1));
        unsigned size = mem_size(x, t);
        if ((why = access(x, get(x, ni, 0), size, atomic ? size : ni->aux, &at, &obj))) return mem_stop(x, why, n);
        if (!atomic && !touch(r, ni->sub, true, at, size)) return mem_stop(x, G_RUN_WHY_CLASS, n);
        write_mem(x, t, at, get(x, ni, 1));
        return true;
    }
    case G_ARMW:
    case G_ACAS: {
        g_ty t = vty(x, g_mod_arg(x->m, ni, 1));
        unsigned size = mem_size(x, t), w = g_ty_bits(t, x->m->ptr_bits);
        if ((why = access(x, get(x, ni, 0), size, size, &at, &obj))) return mem_stop(x, why, n);
        if ((*err = count_zero(x, obj, at, size, n)) != G_OK) return false;
        u128 old = read_mem(x, t, at), v = get(x, ni, 1), m = mask(w), nv;
        if (op == G_ACAS) {
            bool same = t == G_TY_PTR ? addr_of(x, old) == addr_of(x, v) : old == v;
            if (same) write_mem(x, t, at, get(x, ni, 2));
            *slot(x, ni->res) = old;
            *slot(x, ni->res + 1) = same;
            return true;
        }
        switch (g_rmw_sub_op(ni->sub)) {
        case G_RMW_ADD: nv = (old + v) & m; break;
        case G_RMW_SUB: nv = (old - v) & m; break;
        case G_RMW_AND: nv = old & v; break;
        case G_RMW_OR: nv = old | v; break;
        case G_RMW_XOR: nv = old ^ v; break;
        default: nv = v; break; /* xchg */
        }
        write_mem(x, t, at, nv);
        *slot(x, ni->res) = old;
        return true;
    }
    case G_FENCE:
        return true; /* one thread: nothing to order */
    case G_NEWCTX:
        return new_ctx(x, n, ni, err);
    case G_MEMCPY:
    case G_MEMSET: {
        u128 len = get(x, ni, 2);
        if ((why = access(x, get(x, ni, 0), (uint64_t)len, 1, &at, &obj))) return mem_stop(x, why, n);
        if (op == G_MEMSET) {
            memset(r->bytes + at, (int)(get(x, ni, 1) & 0xff), (size_t)len);
            memset(r->shadow + at, 1, (size_t)len);
            return true;
        }
        if ((why = access(x, get(x, ni, 1), (uint64_t)len, 1, &at2, &obj2))) return mem_stop(x, why, n);
        if (len && obj == obj2 && at < at2 + len && at2 < at + len) return mem_stop(x, G_RUN_WHY_OVERLAP, n);
        if ((*err = count_zero(x, obj2, at2, (uint64_t)len, n)) != G_OK) return false;
        memcpy(r->bytes + at, r->bytes + at2, (size_t)len);
        memset(r->shadow + at, 1, (size_t)len);
        return true;
    }
    case G_SLOT: {
        const g_const *c = g_mod_const(x->m, ni->aux);
        u128 *res = slot(x, ni->res);
        int64_t k = find_id(r, (uint64_t)(*res >> 64)); /* this node's slot from the last time round */
        if (k >= 0 && r->objs[k].kind == G_RUN_OBJ_SLOT && r->objs[k].node == n && r->objs[k].call == x->nf - 1 && r->objs[k].ctx == r->cur) {
            remove_obj(r, (uint32_t)k);
            if (r->nctx) {
                end_stackless(r);
                if (!r->ctxs[r->cur].live) return mem_stop(x, G_RUN_WHY_STACK, n);
            }
        }
        bool made;
        if ((*err = new_obj(r, c->lo, c->hi, G_RUN_OBJ_SLOT, n, x->nf - 1, x->max_bytes, &made)) != G_OK) return false;
        if (!made) return stop(x, G_RUN_BYTES, n);
        *res = (u128)r->objs[r->nobj - 1].id << 64 | r->objs[r->nobj - 1].addr;
        return true;
    }
    default:
        return stop(x, G_RUN_UNSUPPORTED, n);
    }
}

/* ---- lanes ------------------------------------------------------------------------------ */

static u128 lane_at(u128 v, unsigned k, unsigned w) { return (v >> (k * w)) & mask(w); }

/* A lane operation on (a, b, c), whose operands' lanes are of type e (w bits, n of them). */
static u128 lanes(const g_nodeinfo *ni, u128 a, u128 b, u128 c, g_ty e, unsigned w, unsigned n) {
    g_op op = (g_op)ni->op;
    u128 r = 0;
    if (op == G_VSEL) return (a & b) | (~a & c);
    for (unsigned k = 0; k < n; k++) {
        u128 x = lane_at(a, k, w), y = lane_at(b, k, w), z = 0;
        switch (op) {
        case G_ADD:
        case G_SUB:
        case G_MUL:
        case G_AND:
        case G_OR:
        case G_XOR: (void)int_bin(op, false, x, y, w, &z); break; /* none of them traps */
        case G_FSQRT: z = fsqrt_w(x, w); break;
        case G_FNEG: z = x ^ sign_bit(w); break;
        case G_FABS: z = x & ~sign_bit(w); break;
        case G_VICMP: z = icmp(ni->sub, x, y, w) ? mask(w) : 0; break;
        case G_VFCMP: z = fcmp(ni->sub, x, y, w) ? mask(w) : 0; break;
        case G_SPLAT: z = a; break;
        case G_INSERT: z = k == ni->sub ? b : x; break;
        case G_SHUFFLE: z = y < 16 ? lane_at(a, (unsigned)y, 8) : 0; break;
        default: z = g_ty_is_float(e) ? flt_bin(op, x, y, w) : 0; break;
        }
        r |= z << (k * w);
    }
    return r;
}

/* Runs one plain node; false when the run stops there (or *err is set). */
static bool plain(run *x, uint32_t n, const g_nodeinfo *ni, g_err *err) {
    const g_mod *m = x->m;
    g_op op = (g_op)ni->op;
    bool nt = (ni->flags & G_NF_NT) != 0;
    unsigned w = ni->nres ? width(x, ni->res) : 0;
    u128 *res = ni->nres ? slot(x, ni->res) : nullptr;
    if (op == G_EXTRACT) {
        *res = lane_at(get(x, ni, 0), ni->sub, w);
        return true;
    }
    if (ni->nres == 1 && ni->nargs <= 3 && (g_op_flags(op) & G_OPF_PURE) && g_ty_is_lane(vty(x, ni->res)) && op != G_BITCAST && op != G_SELECT) {
        /* the lanes of the operands: a comparison's result has others only in name */
        g_ty t = vty(x, op == G_SPLAT ? ni->res : g_mod_arg(m, ni, op == G_VSEL ? 1 : 0)), e = g_ty_elem(t);
        u128 a = get(x, ni, 0), b = ni->nargs > 1 ? get(x, ni, 1) : 0, c = ni->nargs > 2 ? get(x, ni, 2) : 0;
        *res = lanes(ni, a, b, c, e, g_ty_bits(e, m->ptr_bits), g_ty_lanes(t));
        return true;
    }
    switch (g_op_sig(op)) {
    case G_SIG_CONST: {
        const g_const *c = g_mod_const(m, ni->aux);
        *res = ((u128)c->hi << 64 | c->lo) & mask(w);
        return true;
    }
    case G_SIG_INT_BIN: {
        iresult ir = int_bin(op, nt, get(x, ni, 0), get(x, ni, 1), w, res);
        if (ir == I_TRAP) {
            x->out->trap = G_NONE;
            return stop(x, G_RUN_TRAPPED, n);
        }
        if (ir == I_NT_FALSE) return stop(x, G_RUN_NT_FALSE, n);
        return true;
    }
    case G_SIG_INT_OVF: {
        bool o;
        int_ovf(op, get(x, ni, 0), get(x, ni, 1), w, res, &o);
        *slot(x, ni->res + 1) = o;
        return true;
    }
    case G_SIG_INT_UN: {
        u128 a = get(x, ni, 0);
        *res = op == G_CLZ ? clz_w(a, w) : op == G_CTZ ? ctz_w(a, w) : op == G_POPCNT ? popcnt_w(a) : bswap_w(a, w);
        return true;
    }
    case G_SIG_ICMP: {
        uint32_t a0 = g_mod_arg(m, ni, 0);
        u128 a = get(x, ni, 0), b = get(x, ni, 1);
        if (vty(x, a0) == G_TY_PTR) { /* addresses only */
            a = addr_of(x, a);
            b = addr_of(x, b);
        }
        *res = icmp(ni->sub, a, b, width(x, a0));
        return true;
    }
    case G_SIG_SELECT:
        *res = (get(x, ni, 0) & 1) ? get(x, ni, 1) : get(x, ni, 2);
        return true;
    case G_SIG_EXT: {
        u128 a = get(x, ni, 0);
        *res = op == G_SEXT ? (u128)sx(a, width(x, g_mod_arg(m, ni, 0))) & mask(w) : a;
        return true;
    }
    case G_SIG_TRUNC:
        *res = get(x, ni, 0) & mask(w);
        return true;
    case G_SIG_BITCAST:
        *res = get(x, ni, 0);
        return true;
    case G_SIG_FLT_BIN:
        *res = flt_bin(op, get(x, ni, 0), get(x, ni, 1), w);
        return true;
    case G_SIG_FLT_UN: {
        u128 a = get(x, ni, 0);
        *res = op == G_FSQRT ? fsqrt_w(a, w) : op == G_FNEG ? a ^ sign_bit(w) : a & ~sign_bit(w);
        return true;
    }
    case G_SIG_FCMP: {
        uint32_t a0 = g_mod_arg(m, ni, 0);
        *res = fcmp(ni->sub, get(x, ni, 0), get(x, ni, 1), width(x, a0));
        return true;
    }
    case G_SIG_FTOI:
        if (!fcvt(get(x, ni, 0), width(x, g_mod_arg(m, ni, 0)), op == G_FCVT_S, w, res)) {
            if (nt) return stop(x, G_RUN_NT_FALSE, n);
            x->out->trap = G_NONE;
            return stop(x, G_RUN_TRAPPED, n);
        }
        return true;
    case G_SIG_ITOF:
        *res = itof(get(x, ni, 0), width(x, g_mod_arg(m, ni, 0)), op == G_ITOF_S, w);
        return true;
    case G_SIG_FRESIZE:
        *res = op == G_FEXT ? bits_of_double((double)as_float(get(x, ni, 0)))
                            : bits_of_float((float)as_double(get(x, ni, 0), 64));
        return true;
    case G_SIG_SYMADDR: {
        const g_run_obj *o = &x->r->objs[ni->aux];
        *res = (u128)o->id << 64 | o->addr;
        return true;
    }
    case G_SIG_PTRADD: {
        u128 p = get(x, ni, 0);
        *res = (p >> 64) << 64 | ((p + get(x, ni, 1)) & mask(m->ptr_bits));
        return true;
    }
    case G_SIG_TRAPIF:
        if (get(x, ni, 0) & 1) {
            x->out->trap = ni->aux;
            return stop(x, G_RUN_TRAPPED, n);
        }
        return true;
    case G_SIG_FACT: {
        const g_factinfo *f = g_vec_at(&m->facts, ni->aux);
        u128 all = mask(width(x, g_mod_arg(m, ni, 0)));
        if (((get(x, ni, 0) - f->lo) & all) > (((u128)f->hi - f->lo) & all)) return stop(x, G_RUN_FACT, n);
        return true;
    }
    case G_SIG_READABLE: {
        const uint64_t len = (uint64_t)get(x, ni, 1);
        uint64_t at;
        uint32_t obj;
        const g_run_why why = len ? access(x, get(x, ni, 0), len, 1, &at, &obj) : G_RUN_WHY_NONE;
        return why == G_RUN_WHY_NONE || mem_stop(x, why, n);
    }
    case G_SIG_LOAD:
    case G_SIG_STORE:
    case G_SIG_MEMCPY:
    case G_SIG_MEMSET:
    case G_SIG_SLOT:
    case G_SIG_ARMW:
    case G_SIG_ACAS:
    case G_SIG_FENCE:
    case G_SIG_NEWCTX:
        return memory(x, n, ni, err);
    case G_SIG_LICMP:
    case G_SIG_LFCMP:
    case G_SIG_VSEL:
    case G_SIG_SPLAT:
    case G_SIG_EXTRACT:
    case G_SIG_INSERT:
    case G_SIG_SHUFFLE: /* run above */
    case G_SIG_SWAPCTX:
    case G_SIG_CALL:
    case G_SIG_CALLI:
    case G_SIG_IF:
    case G_SIG_SWITCH:
    case G_SIG_LOOP:
    case G_SIG_BLOCK:
    case G_SIG_VALS:
    case G_SIG_TRAP:
    case G_SIG_TAILCALL:
    case G_SIG_COUNT:
        break; /* not plain: the loop in g_run_call runs these */
    }
    return stop(x, G_RUN_UNSUPPORTED, n);
}

/* The function a calli at node ni calls, or G_NONE after stopping the run. */
static uint32_t calli_target(run *x, uint32_t n, const g_nodeinfo *ni) {
    const g_mod *m = x->m;
    u128 p = get(x, ni, 0);
    int64_t k = find_id(x->r, (uint64_t)(p >> 64));
    const g_run_obj *o = k >= 0 ? &x->r->objs[k] : nullptr;
    if (o == nullptr || o->kind != G_RUN_OBJ_FUNC || (uint64_t)p != o->addr) {
        mem_stop(x, G_RUN_WHY_CALLEE, n);
        return G_NONE;
    }
    const g_syminfo *si = g_mod_sym(m, (g_sym){o->node});
    const g_ftypeinfo *want = g_mod_ftypeinfo(m, (g_ftype){ni->aux}), *have = g_mod_ftypeinfo(m, (g_ftype){si->ftype});
    bool same = want->nparams == have->nparams && want->nres == have->nres;
    for (uint32_t j = 0; same && j < want->nparams; j++)
        same = g_mod_ftype_param(m, want, j) == g_mod_ftype_param(m, have, j);
    for (uint32_t j = 0; same && j < want->nres; j++)
        same = g_mod_ftype_result(m, want, j) == g_mod_ftype_result(m, have, j);
    if (!same) {
        mem_stop(x, G_RUN_WHY_CALLEE, n);
        return G_NONE;
    }
    if (si->kind != G_SK_FUNC) {
        stop(x, G_RUN_UNSUPPORTED, n);
        return G_NONE;
    }
    bool cabi = (ni->flags & G_NF_CABI) != 0;
    if (cabi != g_sym_is_cabi(si)) {
        mem_stop(x, G_RUN_WHY_CALLEE, n);
        return G_NONE;
    }
    if (cabi) {
        for (uint32_t j = 0; j < want->nparams; j++) {
            uint8_t wk = want->pabi ? want->pabi[j].kind : G_PABI_NONE;
            uint32_t ws = want->pabi ? want->pabi[j].st : G_NONE;
            uint8_t hk = si->pabi ? si->pabi[j].kind : G_PABI_NONE;
            uint32_t hs = si->pabi ? si->pabi[j].st : G_NONE;
            if (wk != hk || (wk != G_PABI_NONE && ws != hs)) {
                mem_stop(x, G_RUN_WHY_CALLEE, n);
                return G_NONE;
            }
        }
    }
    return o->node;
}

static g_err run_body(run *x, uint32_t fn, g_word *res, uint32_t nres, uint64_t max_steps, uint32_t max_calls) {
    g_runner *r = x->r;
    const g_mod *m = x->m;
    g_run_out *out = x->out;
    uint32_t n = g_mod_rgn(m, (g_region){g_mod_sym(m, (g_sym){fn})->body})->first;
    g_err e;
    for (;;) {
        if (max_steps && out->steps >= max_steps) {
            stop(x, G_RUN_STEPS, G_NONE);
            break;
        }
        out->steps++;
        const g_nodeinfo *ni = g_mod_node(m, (g_node){n});
        g_op op = (g_op)ni->op;
        uint32_t cnt;
        if (g_op_kind(op) == G_OPK_REGION) {
            if ((e = open_region(x, n, ni, &n)) != G_OK) return e;
            continue;
        }
        if (op == G_CALL || op == G_CALLI) {
            uint32_t callee = ni->aux;
            if (op == G_CALLI && (callee = calli_target(x, n, ni)) == G_NONE) break;
            if (g_mod_sym(m, (g_sym){callee})->kind != G_SK_FUNC) {
                stop(x, G_RUN_UNSUPPORTED, n);
                break;
            }
            if (max_calls && x->nf >= max_calls) {
                stop(x, G_RUN_CALLS, n);
                break;
            }
            bool stopped = false;
            if ((e = take(x, ni, op == G_CALLI ? 1 : 0, &cnt)) != G_OK || (e = enter(x, callee, n, n, &stopped)) != G_OK) return e;
            if (stopped) break;
            n = g_mod_rgn(m, (g_region){g_mod_sym(m, (g_sym){callee})->body})->first;
            continue;
        }
        if (op == G_SWAPCTX) {
            e = G_OK;
            if (!swap_ctx(x, n, ni, &e)) {
                if (e != G_OK) return e;
                break;
            }
            const g_run_ctx *c = &r->ctxs[r->cur];
            if (c->node != G_NONE) {
                n = g_mod_node(m, (g_node){c->node})->next;
                continue;
            }
            bool stopped = false;
            const uint32_t starts = c->fn;
            if ((e = enter(x, starts, G_NONE, n, &stopped)) != G_OK) return e;
            n = g_mod_rgn(m, (g_region){g_mod_sym(m, (g_sym){starts})->body})->first;
            continue;
        }
        if (op == G_TAILCALL) {
            const g_syminfo *callee = g_mod_sym(m, (g_sym){ni->aux});
            if (callee->kind != G_SK_FUNC) {
                stop(x, G_RUN_UNSUPPORTED, n);
                break;
            }
            uint32_t ret = x->f[x->nf - 1].ret;
            bool stopped = false;
            if ((e = take(x, ni, 0, &cnt)) != G_OK) return e;
            leave(x);
            if ((e = enter(x, ni->aux, ret, n, &stopped)) != G_OK) return e;
            if (stopped) break;
            n = g_mod_rgn(m, (g_region){callee->body})->first;
            continue;
        }
        if (op == G_TRAP) {
            out->trap = ni->aux;
            stop(x, G_RUN_TRAPPED, n);
            break;
        }
        if (op == G_EXIT) {
            x->nctl -= ni->aux;
            uint32_t to = r->ctl[--x->nctl];
            const g_nodeinfo *ti = g_mod_node(m, (g_node){to});
            if ((e = take(x, ni, 0, &cnt)) != G_OK) return e;
            for (uint32_t k = 0; k < cnt; k++) *slot(x, ti->res + k) = ((u128 *)r->tmp)[k];
            n = ti->next;
            continue;
        }
        if (op == G_NEXT) {
            const g_nodeinfo *loop = g_mod_node(m, (g_node){r->ctl[x->nctl - 1]});
            const g_regioninfo *body = g_mod_rgn(m, (g_region){loop->sub_rgn});
            if ((e = take(x, ni, 0, &cnt)) != G_OK) return e;
            for (uint32_t k = 0; k < cnt; k++) *slot(x, body->params + k) = ((u128 *)r->tmp)[k];
            n = body->first;
            continue;
        }
        if (op == G_RETURN) {
            if ((e = take(x, ni, 0, &cnt)) != G_OK) return e;
            uint32_t ret = x->f[x->nf - 1].ret;
            if (ret == G_NONE && r->cur) {
                mem_stop(x, G_RUN_WHY_ENDED, n);
                break;
            }
            leave(x);
            const u128 *t = r->tmp;
            if (ret == G_NONE) {
                for (uint32_t k = 0; k < cnt && k < nres; k++) res[k] = (g_word){(uint64_t)t[k], (uint64_t)(t[k] >> 64)};
                break;
            }
            const g_nodeinfo *call = g_mod_node(m, (g_node){ret});
            for (uint32_t k = 0; k < cnt; k++) *slot(x, call->res + k) = t[k];
            n = call->next;
            continue;
        }
        e = G_OK;
        if (!plain(x, n, ni, &e)) {
            if (e != G_OK) return e;
            break;
        }
        n = ni->next;
    }
    return G_OK;
}

g_err g_run_call(g_runner *r, g_sym fn, const g_word *args, uint32_t nargs, g_word *res, uint32_t nres,
                 const g_run_limits *lim, g_run_out *out) {
    if (r == nullptr || r->m == nullptr || out == nullptr || (nargs && args == nullptr) || (nres && res == nullptr))
        return G_ERR_INVALID_ARG;
    const g_mod *m = r->m;
    if (fn.i >= m->syms.len || g_mod_sym(m, fn)->kind != G_SK_FUNC) return G_ERR_INVALID_ARG;
    const g_ftypeinfo *ft = g_mod_ftypeinfo(m, (g_ftype){g_mod_sym(m, fn)->ftype});
    if (nargs != ft->nparams || nres != ft->nres) return G_ERR_INVALID_ARG;
    for (uint32_t k = 0; k < nargs; k++) {
        g_ty t = g_mod_ftype_param(m, ft, k);
        if (t == G_TY_PTR) {
            if (args[k].lo > addr_mask(r) || args[k].hi > r->next_id) return G_ERR_INVALID_ARG;
            continue;
        }
        u128 a = (u128)args[k].hi << 64 | args[k].lo;
        if (a & ~mask(g_ty_bits(t, m->ptr_bits))) return G_ERR_INVALID_ARG;
    }
    *out = (g_run_out){.end = G_RUN_RETURNED, .node = G_NONE, .trap = G_NONE, .why = G_RUN_WHY_NONE};
    pop_to(r, r->nkeep);
    r->nctx = r->cur = 0;
    run x = {.r = r, .m = m, .out = out};
    x.max_bytes = lim && lim->max_bytes ? lim->max_bytes : G_RUN_MAX_BYTES;
    uint64_t max_steps = lim ? lim->max_steps : 0;
    uint32_t max_calls = lim && lim->max_calls ? lim->max_calls : G_RUN_MAX_CALLS;

    g_err e = grow(r, &r->tmp, &r->tcap, nargs, 0, sizeof(u128));
    bool stopped = false;
    if (e == G_OK) {
        for (uint32_t k = 0; k < nargs; k++) ((u128 *)r->tmp)[k] = (u128)args[k].hi << 64 | args[k].lo;
        e = enter(&x, fn.i, G_NONE, G_NONE, &stopped);
    }
    if (e == G_OK && !stopped) e = run_body(&x, fn.i, res, nres, max_steps, max_calls);
    pop_to(r, r->nkeep); /* the slots of a run that stopped inside calls */
    return e;
}
