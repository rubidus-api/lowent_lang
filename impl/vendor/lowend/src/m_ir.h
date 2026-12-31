/* m_ir.h - M-IR: a target's instructions on virtual registers, in basic blocks.
 *
 * Internal header. A function is a list of blocks; a block is a list of instructions ending
 * in one terminator. Values are virtual registers (vregs) in SSA form: each is defined once,
 * by an instruction, by the entry's `args`, or as a block parameter; a jump passes values to
 * the parameters of the block it goes to.
 *
 * Every operand carries its own constraint, in the model register allocators share:
 *   role  use or def;  when  early or late (a late use is read after the early defs are
 *   written; an early def is written before the late uses are read);
 *   cons  any (register or stack), reg (a register), fixed (one named register), reuse k
 *         (a def that must take the register of use operand k), stack (a stack slot).
 * The target's table (m_target) says which kinds, roles, classes, widths and fixed registers
 * each instruction allows; m_verify checks every instruction against it. M-IR itself knows
 * no target: the target is a description handed in, never a header included here.
 *
 * Flags are values too. An instruction the table marks as writing flags may define one
 * flags vreg (class M_RC_FLAGS); one that reads flags uses one. Flags operands come after
 * the table's operands (and are not counted among them), at most one def and one use. A flags value lives inside
 * its block, and nothing between its definition and a use may write or clobber the flags:
 * that is how an instruction slipped in between `cmp` and `jcc` is caught.
 *
 * Shape rules (checked by m_verify):
 *   - a block ends in one terminator; a conditional branch may stand only right before it;
 *   - a block has at most two successors; only an unconditional jump passes values, and a
 *     block with two successors passes none, so the moves for block parameters always have
 *     one block (the jumping one) to live in;
 *   - the entry block has no parameters; the function's arguments come from `args`.
 *
 * Like G-IR, everything is reached by 32-bit numbers inside its function, so the same input
 * gives the same text.
 */
#ifndef M_IR_H
#define M_IR_H

#include "g_base.h"

#include <stddef.h>
#include <stdint.h>

#define M_NONE UINT32_MAX

/* ---- the target description ----------------------------------------------------------- */

typedef enum { M_RC_INT, M_RC_FLOAT, M_RC_FLAGS, M_RC_COUNT } m_rclass;

/* m_pregdesc.flags. M_PR_SCRATCH: a reserved integer register allocators may use between
 * instructions (moves between slots), never holding a value across one. */
enum { M_PR_CALLEE_SAVED = 1u << 0, M_PR_RESERVED = 1u << 1, M_PR_SCRATCH = 1u << 2 };

typedef struct {
    const char *name; /* "rax" */
    uint8_t cls;      /* m_rclass, never M_RC_FLAGS */
    uint8_t flags;    /* M_PR_* */
} m_pregdesc;

/* Operand kinds; an m_opdesc allows a set of them (1u << kind). */
typedef enum {
    M_OK_REG,   /* a vreg (before allocation) or a preg (after) */
    M_OK_FLAGS, /* a flags vreg */
    M_OK_IMM,   /* an immediate */
    M_OK_MEM,   /* a memory reference: m_mem */
    M_OK_BLOCK, /* a branch target, with the values passed when the branch is a jump */
    M_OK_SYM,   /* a symbol of the module */
    M_OK_COUNT
} m_okind;

typedef enum { M_USE, M_DEF } m_role;
typedef enum { M_EARLY, M_LATE } m_when;
typedef enum { M_C_ANY, M_C_REG, M_C_FIXED, M_C_REUSE, M_C_STACK, M_C_COUNT } m_cons;

#define M_P_NONE 0xffu /* no fixed register */

/* One operand position in the table. A register operand may be constrained `any` or `stack`
 * only where the position also takes memory (the allocator may then leave it in a slot). */
typedef struct {
    uint8_t kinds;  /* 1u << m_okind, the kinds allowed here */
    uint8_t role;   /* m_role; for kinds without a register (imm, mem, block, sym) it is M_USE */
    uint8_t cls;    /* m_rclass of a register operand */
    uint8_t fixed;  /* the register this position must be, M_P_NONE when free */
    uint8_t reuse;  /* a def that must take the register of use operand k (two-address
                     * instructions), M_P_NONE when not */
} m_opdesc;

/* Instruction flags (m_instdesc.flags). */
enum {
    M_IF_TERM = 1u << 0,   /* ends a block: jump, return, trap */
    M_IF_COND = 1u << 1,   /* a conditional branch: only right before the terminator */
    M_IF_JUMP = 1u << 2,   /* an unconditional jump: its one block operand may pass values */
    M_IF_CALL = 1u << 3,   /* a call: takes any number of further register operands */
    M_IF_CC = 1u << 4,     /* takes a condition code (m_inst.cc < m_target.ncc) */
    M_IF_MOVE = 1u << 5,   /* copies its one use to its one def; keeps the flags */
    M_IF_RET = 1u << 6,    /* a return: takes any number of further register uses (the results) */
    M_IF_SWAP = 1u << 7,   /* swaps two registers: defs 0 and 1 take the values of uses 3 and 2;
                            * keeps the flags */
};

/* What an instruction does to the flags. A writer defines the flag bits in m_instdesc.fdefs
 * and leaves the others undefined; a reader needs the bits its condition code reads
 * (m_target.ccreads) or, without one, m_instdesc.freads. The bits are the target's. */
typedef enum { M_FL_NONE, M_FL_WRITES, M_FL_CLOBBERS, M_FL_READS, M_FL_READS_WRITES } m_flagfx;

typedef struct {
    const char *name;     /* "add" */
    uint8_t nops;         /* operands in the table; a call may add more after them */
    uint8_t widths;       /* allowed widths, 1u << log2(bytes): 1, 2, 4, 8, 16; 0 = none */
    uint8_t flags;        /* M_IF_* */
    uint8_t flagfx;       /* m_flagfx */
    uint8_t fdefs;        /* the flag bits a write defines */
    uint8_t freads;       /* the flag bits a read without a condition code needs */
    const m_opdesc *ops;  /* nops entries */
    uint64_t clobbers;    /* pregs the instruction destroys (bit k = preg k) */
} m_instdesc;

/* A target as M-IR sees it. Instruction k of the table is op M_OP_TARGET + k. */
typedef struct {
    const char *name;
    uint32_t npregs;            /* at most 64 */
    const m_pregdesc *pregs;
    uint32_t ninsts;
    const m_instdesc *insts;
    uint32_t ncc;
    const char *const *ccnames; /* "e", "ne", ... */
    const uint8_t *ccreads;     /* the flag bits each condition code reads */
    uint32_t maxmem;            /* the most operands of one instruction that may be in memory; 0: no limit */
    uint8_t cceq;               /* the condition "equal"; "not equal" is beside it */
} m_target;

/* Ops below M_OP_TARGET belong to M-IR and mean the same on every target. */
enum {
    M_OP_ARGS = 0,   /* defines the function's arguments, each fixed to its register; first
                      * in the entry block, defs only, any number */
    M_OP_CFI = 1,    /* a call frame note for the unwinder, about the instruction before it;
                      * emits no code. Its kind is m_inst.cc (m_cfi), its numbers immediates. */
    M_OP_TARGET = 16,
};

/* Call frame notes (M_OP_CFI), as the assembler's .cfi_* or .seh_* directives. Registers are pregs;
 * offsets are bytes. */
typedef enum {
    M_CFI_NONE,
    M_CFI_DEF_CFA,          /* reg, offset: the frame address is reg + offset */
    M_CFI_DEF_CFA_OFFSET,   /* offset: the same register, a new offset */
    M_CFI_DEF_CFA_REGISTER, /* reg: a new register, the same offset */
    M_CFI_OFFSET,           /* reg, offset: reg's caller value is saved at frame address + offset */
    M_CFI_REMEMBER,         /* the state is kept here and comes back right after this block's
                             * terminator (.cfi_remember_state, then .cfi_restore_state there) */
    M_CFI_SEH_PUSH,         /* reg: pushed (the notes from here on are Windows', as .seh_* directives) */
    M_CFI_SEH_ALLOC,        /* bytes: the stack pointer went down by them */
    M_CFI_SEH_FRAME,        /* reg: the frame register, holding the stack pointer of here */
    M_CFI_SEH_END,          /* the prologue ends */
    M_CFI_COUNT
} m_cfi;

/* How many immediates a note of each kind takes. */
static inline unsigned m_cfi_nops(unsigned kind) {
    return kind == M_CFI_DEF_CFA || kind == M_CFI_OFFSET ? 2 : kind == M_CFI_REMEMBER || kind == M_CFI_SEH_END ? 0 : kind == M_CFI_NONE || kind >= M_CFI_COUNT ? 0 : 1;
}
/* Whether the first number of a note of this kind is a register. */
static inline bool m_cfi_reg0(unsigned kind) {
    return kind == M_CFI_DEF_CFA || kind == M_CFI_OFFSET || kind == M_CFI_DEF_CFA_REGISTER || kind == M_CFI_SEH_PUSH || kind == M_CFI_SEH_FRAME;
}

/* ---- functions ------------------------------------------------------------------------- */

typedef struct {
    uint8_t kind;   /* m_okind */
    uint8_t role;   /* m_role */
    uint8_t when;   /* m_when */
    uint8_t cons;   /* m_cons */
    uint8_t fixed;  /* M_C_FIXED: the preg */
    uint8_t reuse;  /* M_C_REUSE: the operand index of the use */
    uint8_t phys;   /* M_OK_REG: 1 when `reg` is a preg, 0 when a vreg */
    uint8_t pad_;
    uint32_t reg;   /* M_OK_REG, M_OK_FLAGS: the register; M_OK_MEM: the m_mem; M_OK_BLOCK:
                     * the block; M_OK_SYM: the symbol */
    uint32_t args;  /* M_OK_BLOCK: first passed value in m_func.pool */
    uint32_t nargs;
    int64_t imm;    /* M_OK_IMM */
} m_opnd;

/* A memory reference: [base + index * scale + disp], or [sym + disp] (pc-relative), or
 * [slot + index * scale + disp] (a stack slot of the function; the frame gives its base). base and index are vregs (or pregs after
 * allocation); M_NONE when absent. */
typedef struct {
    uint32_t base, index;
    uint8_t base_phys, index_phys;
    uint8_t scale;  /* 1, 2, 4 or 8 */
    uint8_t pad_;
    int32_t disp;
    uint32_t sym;   /* M_NONE or a symbol */
    uint32_t slot;  /* M_NONE or a slot */
} m_mem;

typedef struct {
    uint16_t op;    /* M_OP_* */
    uint8_t width;  /* bytes: 1, 2, 4, 8, 16; 0 when the instruction has none */
    uint8_t cc;     /* condition code when the table says M_IF_CC */
    uint32_t ops, nops; /* in m_func.opnds */
    uint32_t next;  /* the next instruction of the block, M_NONE at the end */
    uint32_t loc;   /* M_NONE or the caller's location number */
} m_inst;

typedef struct {
    uint32_t params, nparams; /* vregs, in m_func.pool */
    uint32_t first, last;     /* instructions, M_NONE when empty */
    uint32_t ninsts;
    bool cold;                /* rarely run (a trap's call): written after the others */
    bool bare;                /* entered without a frame (l_late.h) */
    bool makes;               /* bare, and makes the frame before its jump */
} m_block;

typedef struct {
    uint8_t cls;    /* m_rclass */
    uint8_t width;  /* bytes of the value it holds: 1, 2, 4, 8, 16 (0 for flags) */
} m_vreg;

/* What a slot is (m_slot.kind). The two argument areas hold the integer arguments past the
 * registers, 8 bytes each: the ones this function was given, and the ones it gives the
 * functions it calls; the frame puts them where the convention says. */
typedef enum { M_SLOT_LOCAL, M_SLOT_ARGS_IN, M_SLOT_ARGS_OUT, M_SLOT_COUNT } m_slotkind;

typedef struct {
    uint64_t size;
    uint32_t align; /* a power of two */
    uint8_t kind;   /* m_slotkind */
} m_slot;

typedef struct {
    uint32_t sym;    /* the function's own symbol */
    uint32_t entry;  /* the entry block */
    g_vec blocks;    /* m_block */
    g_vec insts;     /* m_inst */
    g_vec opnds;     /* m_opnd */
    g_vec vregs;     /* m_vreg */
    g_vec mems;      /* m_mem */
    g_vec slots;     /* m_slot */
    g_vec pool;      /* uint32_t: block parameters and passed values */
} m_func;

typedef enum { M_SK_FUNC, M_SK_DATA, M_SK_EXTERN } m_symkind;

/* Four bytes of data that hold how far symbol to lies from the start of that data, signed. */
typedef struct {
    uint32_t at, to;
} m_dist;

typedef struct {
    const char *name; /* in the module arena, NUL-ended */
    uint32_t len;
    uint8_t kind;     /* m_symkind */
    bool local;       /* M_SK_DATA made here (m_mod_data): read-only, seen only in this module */
    const uint8_t *bytes; /* such data's bytes, in the module arena */
    uint32_t nbytes, align;
    const m_dist *dist;   /* its distances, by at; the bytes there are zero */
    uint32_t ndist;
} m_sym;

typedef struct {
    g_arena arena;
    const m_target *target;
    g_vec syms;  /* m_sym */
    g_vec funcs; /* m_func *, in the arena */
} m_mod;

[[nodiscard]] g_err m_mod_init(m_mod *m, const m_target *t);
void m_mod_free(m_mod *m);

/* Adds a symbol; names need not be unique here (the source module already checked them). */
[[nodiscard]] g_err m_mod_sym(m_mod *m, const char *name, size_t len, m_symkind kind, uint32_t *out);
/* Adds read-only data local to the module (a trap record): a copy of n bytes, aligned to
 * align (a power of two). */
[[nodiscard]] g_err m_mod_data(m_mod *m, const char *name, size_t len, const void *bytes, uint32_t n, uint32_t align,
                               uint32_t *out);
/* Has such data hold n distances to other such data, made before it: at a multiple of 4, rising. */
[[nodiscard]] g_err m_mod_dist(m_mod *m, uint32_t sym, const m_dist *d, uint32_t n);
/* Starts a function for symbol sym, with an empty entry block. */
[[nodiscard]] g_err m_func_new(m_mod *m, uint32_t sym, m_func **out);

[[nodiscard]] g_err m_vreg_new(m_mod *m, m_func *f, m_rclass cls, unsigned width, uint32_t *out);
[[nodiscard]] g_err m_block_new(m_mod *m, m_func *f, uint32_t *out);
[[nodiscard]] g_err m_block_param(m_mod *m, m_func *f, uint32_t block, uint32_t vreg);
[[nodiscard]] g_err m_slot_new(m_mod *m, m_func *f, uint64_t size, uint32_t align, uint32_t *out);
/* An argument area (M_SLOT_ARGS_IN or M_SLOT_ARGS_OUT) of size bytes, aligned to 8. */
[[nodiscard]] g_err m_slot_args(m_mod *m, m_func *f, m_slotkind kind, uint64_t size, uint32_t *out);
[[nodiscard]] g_err m_mem_new(m_mod *m, m_func *f, const m_mem *mem, uint32_t *out);
/* Copies n values into the pool; *first gets the index for m_opnd.args. */
[[nodiscard]] g_err m_values(m_mod *m, m_func *f, const uint32_t *vregs, uint32_t n, uint32_t *first);
/* Appends an instruction to the end of block. Only numbers in range are checked here;
 * shapes and constraints are the verifier's job. */
[[nodiscard]] g_err m_emit(m_mod *m, m_func *f, uint32_t block, unsigned op, unsigned width, unsigned cc,
                           const m_opnd *ops, uint32_t nops, uint32_t loc, uint32_t *out);

static inline m_block *m_func_block(const m_func *f, uint32_t i) { return g_vec_at(&f->blocks, i); }
static inline m_inst *m_func_inst(const m_func *f, uint32_t i) { return g_vec_at(&f->insts, i); }
static inline m_opnd *m_func_opnd(const m_func *f, uint32_t i) { return g_vec_at(&f->opnds, i); }
static inline m_vreg *m_func_vreg(const m_func *f, uint32_t i) { return g_vec_at(&f->vregs, i); }
static inline m_mem *m_func_mem(const m_func *f, uint32_t i) { return g_vec_at(&f->mems, i); }
static inline m_slot *m_func_slot(const m_func *f, uint32_t i) { return g_vec_at(&f->slots, i); }
static inline uint32_t m_func_pool(const m_func *f, uint32_t i) { return *(uint32_t *)g_vec_at(&f->pool, i); }
static inline m_func *m_mod_func(const m_mod *m, uint32_t i) { return *(m_func **)g_vec_at(&m->funcs, i); }
static inline m_sym *m_mod_symbol(const m_mod *m, uint32_t i) { return g_vec_at(&m->syms, i); }
/* The table row of a target op, or nullptr for an M-IR op or one past the table. */
static inline const m_instdesc *m_desc(const m_target *t, unsigned op) {
    return op >= M_OP_TARGET && op - M_OP_TARGET < t->ninsts ? &t->insts[op - M_OP_TARGET] : nullptr;
}

/* Operand constructors. */
static inline m_opnd m_use(uint32_t vreg, m_cons cons) {
    return (m_opnd){.kind = M_OK_REG, .role = M_USE, .when = M_EARLY, .cons = (uint8_t)cons, .fixed = M_P_NONE,
                    .reg = vreg, .args = M_NONE};
}
static inline m_opnd m_def(uint32_t vreg, m_cons cons) {
    return (m_opnd){.kind = M_OK_REG, .role = M_DEF, .when = M_LATE, .cons = (uint8_t)cons, .fixed = M_P_NONE,
                    .reg = vreg, .args = M_NONE};
}
static inline m_opnd m_fixed(m_opnd o, unsigned preg) {
    o.cons = M_C_FIXED;
    o.fixed = (uint8_t)preg;
    return o;
}
static inline m_opnd m_reuse(m_opnd o, unsigned k) {
    o.cons = M_C_REUSE;
    o.reuse = (uint8_t)k;
    return o;
}
static inline m_opnd m_preg(uint32_t preg, m_role role) {
    return (m_opnd){.kind = M_OK_REG, .role = (uint8_t)role, .when = role == M_DEF ? M_LATE : M_EARLY,
                    .cons = M_C_FIXED, .fixed = (uint8_t)preg, .phys = 1, .reg = preg, .args = M_NONE};
}
static inline m_opnd m_flags_def(uint32_t vreg) {
    return (m_opnd){.kind = M_OK_FLAGS, .role = M_DEF, .when = M_LATE, .fixed = M_P_NONE, .reg = vreg, .args = M_NONE};
}
static inline m_opnd m_flags_use(uint32_t vreg) {
    return (m_opnd){.kind = M_OK_FLAGS, .role = M_USE, .when = M_EARLY, .fixed = M_P_NONE, .reg = vreg, .args = M_NONE};
}
static inline m_opnd m_imm(int64_t v) {
    return (m_opnd){.kind = M_OK_IMM, .role = M_USE, .fixed = M_P_NONE, .reg = M_NONE, .args = M_NONE, .imm = v};
}
static inline m_opnd m_memop(uint32_t mem) {
    return (m_opnd){.kind = M_OK_MEM, .role = M_USE, .fixed = M_P_NONE, .reg = mem, .args = M_NONE};
}
static inline m_opnd m_symop(uint32_t sym) {
    return (m_opnd){.kind = M_OK_SYM, .role = M_USE, .fixed = M_P_NONE, .reg = sym, .args = M_NONE};
}
/* A branch target; args/nargs from m_values (M_NONE, 0 for none). */
static inline m_opnd m_blockop(uint32_t block, uint32_t args, uint32_t nargs) {
    return (m_opnd){.kind = M_OK_BLOCK, .role = M_USE, .fixed = M_P_NONE, .reg = block, .args = args, .nargs = nargs};
}

/* ---- text ------------------------------------------------------------------------------ */

/* Writes the module's functions as text, for people and golden files. There is no reader. */
[[nodiscard]] g_err m_print_mod(const m_mod *m, g_sink *out);
[[nodiscard]] g_err m_print_func(const m_mod *m, const m_func *f, g_sink *out);

/* ---- verifier --------------------------------------------------------------------------- */

#define M_VRULES(X)                                                                         \
    X(OPS,       "an instruction's op, width, condition code and operand count fit its table row; a row that reads flags is given a flags value") \
    X(KIND,      "each operand is of a kind, role and class its table position allows")       \
    X(CONS,      "a constraint fits its operand and row: fixed names a register of its class, reuse the use the row names, any and stack only where the row takes memory, and no more operands in memory than the target takes") \
    X(TERM,      "a block ends in one terminator, with a conditional branch only right before it") \
    X(EDGE,      "a block has at most two successors, and passes values only by a jump, as many as the target takes, of their classes") \
    X(ENTRY,     "the entry block has no parameters and is no branch's target; args stands first in it") \
    X(REACH,     "every block can be reached from the entry")                                   \
    X(SSA,       "every vreg is defined exactly once")                                          \
    X(DOM,       "a vreg is used only where its definition dominates")                          \
    X(FLAGS,     "a flags value is used in its own block, with nothing between that writes or clobbers the flags, and only for bits its writer defines") \
    X(MEM,       "a memory reference has a valid scale, integer registers, and a symbol or slot of the function; a slot has a power-of-two alignment, and an argument area is the only one of its kind, 8-aligned, of whole 8-byte words") \
    X(PHYS,      "an allocated function names physical registers only, passes no values, and keeps each reused register")

#define M_ENUM_VR_(id, s) M_VR_##id,
typedef enum { M_VRULES(M_ENUM_VR_) M_VR_COUNT } m_vrule;
#undef M_ENUM_VR_

[[nodiscard]] const char *m_vrule_name(m_vrule r);
[[nodiscard]] const char *m_vrule_text(m_vrule r);

/* Checks f. allocated: true for a function after register allocation (PHYS applies, SSA and
 * DOM do not: a preg is written many times). Reports go to diag (may be null), one line
 * each, at most 50; *first (may be null) gets the first rule broken, M_VR_COUNT when none.
 * G_OK, G_ERR_VERIFY, or G_ERR_NOMEM. Any function is safe to give, however broken. */
[[nodiscard]] g_err m_verify_func(const m_mod *m, const m_func *f, bool allocated, g_sink *diag, m_vrule *first);

#endif /* M_IR_H */
