/* l_ctx.h - what the lowerings of G-IR to M-IR share, whatever the target.
 *
 * Internal header, included by the lowerings only (l_common.c, l_x64.c, l_a64.c). Shared: the walk over
 * regions (blocks and their parameters for if, switch, loop, block, exit, next), the registers
 * of G-IR values, the trap records and the cold blocks that use them, which functions are unused
 * or may use the internal convention, and the loop over the functions (l_lower). A target gives
 * an l_lowering: its jump and branch, and the functions that select instructions.
 */
#ifndef L_CTX_H
#define L_CTX_H

#include "l_common.h"

/* An enclosing region node: where `exit` goes (join) and where `next` goes (head). */
typedef struct {
    uint32_t node;
    uint32_t join; /* the block after the node, whose parameters are the node's results: made
                    * by the first exit to it, so a node no exit leaves has none (the code after
                    * it cannot run, and M-IR takes no block it cannot reach) */
    uint32_t head; /* loops: the block of the body's first node; M_NONE otherwise */
} l_ctl;

/* A trap record made (or a reason or a name, which stand in the same table), and the cold block that traps with it in the function being lowered. */
typedef struct {
    uint32_t sym;  /* its M-IR data symbol */
    uint32_t hash; /* of its bytes and distances */
    uint32_t func; /* the function (its symbol) that cold belongs to */
    uint32_t cold;
} trap_rec;

typedef struct {
    g_vec all;    /* trap_rec, in the order made */
    uint32_t *at; /* a table by hash with open addressing: a record's index + 1, or 0 */
    uint32_t cap; /* a power of two, or 0 */
} trap_recs;

/* What isel leaves out at a value's definition. Any of them can still be asked for in a
 * register (force), so marking a value lazy never decides whether code is right. */
typedef enum {
    LZ_NO,
    LZ_CONST, /* an integer constant an instruction can hold */
    LZ_ADDR,  /* part of an address: ptradd, or the add, shl or mul under its offset */
    LZ_CMP,   /* an icmp, or an fcmp one condition code tells, whose one use is a condition */
    LZ_SLOT,  /* a slot's address, used only inside addresses */
    LZ_MUL,   /* a product its one use adds or subtracts */
    LZ_SHL,   /* a shift by a constant its one use adds or subtracts */
    LZ_TST,   /* an and whose one use compares it with 0 */
    LZ_BIT,   /* a comparison's bit widened, whose one use adds or subtracts it: the carry */
    LZ_FIELD, /* a shift right by a constant whose one use keeps its low bits */
    LZ_LANES, /* the i128 constant under lanes, or lanes only a shuffle reads as its order */
} lazy_kind;

/* A function being lowered. */
typedef struct {
    const l_lowering *t;
    const g_mod *g;
    m_mod *m;
    m_func *f;
    uint32_t sym;
    uint32_t trap_sym, memcpy_sym, memset_sym; /* the routines this code calls */
    uint32_t ctx_sym; /* the first of three: L_CTX_STACK, L_CTX_START, L_CTX_SWAP; M_NONE when no node asks for one */
    uint32_t *vmap; /* G-IR value -> vreg, M_NONE until made; an i128's low half */
    uint32_t *vhi;  /* an i128's high half */
    uint32_t b;     /* the block being filled; M_NONE when the code here cannot run */
    l_ctl ctls[G_MAX_DEPTH + 2];
    uint32_t nctl;
    const char *why; /* the first refusal */
    uint32_t why_node;
    uint32_t loc;   /* the source location of the node being lowered, M_NONE for none */
    uint32_t out;   /* the slot of the arguments it passes on the stack, M_NONE until needed */
    uint32_t in;    /* the slot of the arguments it takes on the stack, M_NONE until needed */
    bool is_cabi;
    const bool *pn;          /* by G-IR symbol: true for preserve_none internal functions, or nullptr */
    uint32_t cabi_sret;      /* g_struct index when sret, else G_NONE */
    uint32_t cabi_sret_reg;  /* the vreg of the hidden pointer, when the struct goes back through memory */
    uint32_t cabi_sret_slot; /* the slot it is built in, when it goes back in registers */
    void *abi;       /* what the target keeps of its C ABI for the function */
    g_arena *a;     /* scratch for the records' text and the tables below */
    trap_recs *recs; /* the module's trap records, made once each */
    bool isel;      /* L_F_ISEL: fold constants, addresses and comparisons into their users */
    uint8_t *lazy;  /* by G-IR value, with isel: a lazy_kind; the value is made where it is needed */
    uint32_t *kb;   /* by G-IR value: the block vmap's register of a lazy constant was made in */
    uint32_t *slotk; /* by G-IR value: the slot whose address it is, M_NONE otherwise */
    uint32_t *uses, *folds; /* by G-IR value: its uses, and those that can fold it */
    uint32_t of_val, of_fl; /* an overflow bit left in flags for the node after it, and the flags */
    unsigned of_cc;
    g_err err;
} l_ctx;

/* A target's part of the lowering. */
struct l_lowering {
    const m_target *(*target)(void);
    unsigned jump, branch; /* the instructions: to a block; to a block when a condition code holds */
    unsigned equal;        /* the condition code of equality */
    bool (*mark_lazy)(l_ctx *x, uint32_t body); /* with isel: which values wait for their uses */
    uint32_t (*force)(l_ctx *x, uint32_t v);    /* the register of a lazy value, made here */
    bool (*func)(l_ctx *x, uint32_t s);         /* makes x->f, takes the arguments, l_region */
    g_err (*finish)(m_mod *m, m_func *f);       /* with isel: looks over the whole function; may be nullptr */
    bool (*plain)(l_ctx *x, uint32_t n, const g_nodeinfo *ni); /* a node without regions */
    unsigned (*cond)(l_ctx *x, uint32_t c, uint32_t node, uint32_t *fl); /* i1 value c as flags; its code */
    void (*is_case)(l_ctx *x, g_ty t, uint32_t s, uint32_t sh, const g_const *c, uint32_t fl); /* s == c, into fl */
    bool (*ret)(l_ctx *x, uint32_t node, const g_ty *ty, uint32_t n, const uint32_t *v);
    bool (*tailcall)(l_ctx *x, uint32_t n, const g_nodeinfo *ni);
    void (*trap)(l_ctx *x, uint32_t rec); /* calls the trap routine with record rec; ends the block */
    const void *abi; /* the target's calling convention, as it keeps it */
};

/* The registers of values. An i128 lives in two 8-byte integer vregs, its low and its high half;
 * l_reg refuses it, so only the code that knows the pair takes one. */
bool l_pair(l_ctx *x, uint32_t v, uint32_t *lo, uint32_t *hi);
/* The vreg of G-IR value v (made on first use); M_NONE for the state token or after a refusal. */
uint32_t l_reg(l_ctx *x, uint32_t v, uint32_t node);
/* The non-state values among G-IR values vals[0..n): their vregs into out (an i128's two, low
 * first; out holds 2n); the count. */
uint32_t l_regs_of(l_ctx *x, const uint32_t *vals, uint32_t n, uint32_t node, uint32_t *out);

/* The record of a trap (a g_trap, or G_NONE for div and rem) at node: its index in x->recs, one
 * for all equal records of the module. */
uint32_t l_trap_record(l_ctx *x, uint32_t trap, uint32_t node);
/* Its symbol. */
uint32_t l_trap_sym(const l_ctx *x, uint32_t rec);
/* Ends the block with a jump to the cold block that traps with trap at node when condition cc
 * of fl holds, and goes on in a new block otherwise. Traps with the same record share one
 * cold block in a function. */
void l_trap_when(l_ctx *x, unsigned cc, uint32_t fl, uint32_t trap, uint32_t node);

/* The nodes of region rg and the regions in it, in order, onto out (of uint32_t). */
bool l_walk(l_ctx *x, uint32_t rg, g_vec *out);
/* Whether value o of node ni is used once, as the condition of the next node that emits
 * anything: its flags are still there. */
bool l_next_tests(const l_ctx *x, const g_nodeinfo *ni, uint32_t o);
/* Whether the slot of a node, of size bytes, is written whole before anything can read it. */
bool l_slot_overwritten(const g_mod *g, uint32_t slot_node, uint64_t size);
/* Lowers region rg from block x->b on. */
bool l_region(l_ctx *x, uint32_t rg);

/* ---- small helpers, for the lowerings alone ----------------------------------------------- */

static inline bool ok(l_ctx *x, g_err e) {
    if (e != G_OK && x->err == G_OK) x->err = e;
    return e == G_OK;
}

static inline bool refuse(l_ctx *x, uint32_t node, const char *why) {
    if (!x->why) {
        x->why = why;
        x->why_node = node;
    }
    return false;
}

static inline bool failed(const l_ctx *x) { return x->err != G_OK || x->why != nullptr; }

/* Bytes of a value of type t in a register, 0 for the state token, -1 for an i128. */
static inline int bytes_of(g_ty t) {
    switch (t) {
    case G_TY_I1:
    case G_TY_I8: return 1;
    case G_TY_I16: return 2;
    case G_TY_I32: return 4;
    case G_TY_I64:
    case G_TY_PTR: return 8;
    case G_TY_F32: return 4;
    case G_TY_F64: return 8;
    case G_TY_V16I8:
    case G_TY_V8I16:
    case G_TY_V4I32:
    case G_TY_V2I64:
    case G_TY_V4F32:
    case G_TY_V2F64: return 16;
    case G_TY_ST: return 0;
    default: return -1;
    }
}

/* The width of an operation on t: narrow integers are worked at 32 bits. */
static inline unsigned opw(g_ty t) { return bytes_of(t) == 8 ? 8 : 4; }

static inline g_ty ty_of(const l_ctx *x, uint32_t v) { return (g_ty)g_mod_val(x->g, (g_val){v})->ty; }

static inline uint32_t newreg(l_ctx *x, unsigned width, m_rclass cls) {
    uint32_t r = M_NONE;
    ok(x, m_vreg_new(x->m, x->f, cls, width, &r));
    return r;
}

/* Why values of type t are not lowered where they were met: no G-IR the verifier passes gets
 * there (every type is lowered). */
static inline const char *type_why(g_ty t) {
    (void)t;
    return "a value of a type the lowering does not take here (a bug)";
}

/* Whether a value of type t lives in one float register: a float, or lanes (all 16 bytes). */
static inline bool in_xmm(g_ty t) { return t == G_TY_F32 || t == G_TY_F64 || g_ty_is_lane(t); }

static inline bool is_wide(g_ty t) { return t == G_TY_I128; }

static inline void emit(l_ctx *x, unsigned op, unsigned w, unsigned cc, const m_opnd *ops, uint32_t n) {
    if (failed(x)) return;
    ok(x, m_emit(x->m, x->f, x->b, op, w, cc, ops, n, x->loc, nullptr));
}

static inline uint32_t newblock(l_ctx *x) {
    uint32_t b = M_NONE;
    ok(x, m_block_new(x->m, x->f, &b));
    return b;
}

static inline m_opnd to_block(l_ctx *x, uint32_t b, const uint32_t *vals, uint32_t n) {
    uint32_t first = M_NONE;
    if (n) ok(x, m_values(x->m, x->f, vals, n, &first));
    return m_blockop(b, n ? first : M_NONE, n);
}

/* Gives G-IR value v the register r (a result computed into a register of its own). */
static inline void bind(l_ctx *x, uint32_t v, uint32_t r) { x->vmap[v] = r; }

static inline void bind2(l_ctx *x, uint32_t v, uint32_t lo, uint32_t hi) {
    x->vmap[v] = lo;
    x->vhi[v] = hi;
}

static inline unsigned bits_of(g_ty t) { return t == G_TY_I1 ? 1 : 8 * (unsigned)bytes_of(t); }

/* A memory operand: base register (or M_NONE), symbol, slot, displacement. */
static inline m_opnd mem_at(l_ctx *x, uint32_t base, uint32_t sym, uint32_t slot, int32_t disp) {
    m_mem mm = {.base = base, .index = M_NONE, .scale = 1, .disp = disp, .sym = sym, .slot = slot};
    uint32_t k = M_NONE;
    ok(x, m_mem_new(x->m, x->f, &mm, &k));
    return m_memop(k);
}

static inline const g_nodeinfo *def_of(const l_ctx *x, uint32_t v) {
    const g_valinfo *vi = g_mod_val(x->g, (g_val){v});
    return vi->def == G_VD_RESULT ? g_mod_node(x->g, (g_node){vi->at}) : nullptr;
}

/* The register of argument k of a node. */
static inline uint32_t arg(l_ctx *x, const g_nodeinfo *ni, uint32_t k, uint32_t node) {
    return l_reg(x, g_mod_arg(x->g, ni, k), node);
}

#endif /* L_CTX_H */
