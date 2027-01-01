/* l_common.h - lowering G-IR to M-IR, as seen from outside, whatever the target.
 *
 * Internal header. l_lower walks the module and its regions; a target's l_lowering (l_ctx.h)
 * selects the instructions.
 */
#ifndef L_COMMON_H
#define L_COMMON_H

#include "g_ir.h"
#include "m_ir.h"

/* Why a function was not lowered. */
typedef struct {
    uint32_t sym;    /* the function */
    uint32_t node;   /* the node, or G_NONE for the signature */
    const char *why; /* a static string */
} l_refusal;

typedef struct {
    m_func **funcs;      /* by symbol: the lowered function, or nullptr (refused, or no function) */
    bool *pn;            /* by symbol: true if lowered with preserve_none, or nullptr when disabled */
    l_refusal *refused;  /* one per refused function */
    uint32_t nrefused;
    bool *dropped;       /* by symbol: true for a function left out (L_F_UNUSED), or nullptr */
} l_out;

/* A refusal's reason is a limit of the lowering (more than 64 values past the registers, a
 * call to C it does not make, an export of a type C does not pass in registers, and so on). */

/* The one reason a generated module may be refused for: a tail call is a jump, and the
 * function's incoming area (as many places as its stack arguments or results) must hold the
 * callee's stack arguments. */
#define L_WHY_TAIL_ROOM "a tail call passing more on the stack than the function was given (a tail call must not grow the stack)"
#define L_WHY_BYVAL_ALIGN "a byval parameter aligned to more than 16 bytes (this version)"

/* The trap routine's symbol name. */
#define L_TRAP_NAME "__lw_trap"
#define L_CTX_STACK ".Llw_ctx_stack" /* l_context.c */
#define L_CTX_START ".Llw_ctx_start"
#define L_CTX_SWAP ".Llw_ctx_swap"

/* A trap record, read-only data local to the module, one for each distinct (trap, place): four
 * 32-bit little-endian numbers, aligned to 4,
 *     how far the reason is from the record (signed),
 *     how far the file's name is, or 0 for a trap without a place,
 *     the line,
 *     how far the function's name is, or 0 when the place names none.
 * A reason is the trap's code (0xffffffff for a trap without one: div, rem), its exit value
 * (G_RUN_EXIT_NOCODE without a code), the text's length, 32 bits each, then the text,
 * g_trap_why's. A name is its length, 32 bits, then its bytes. The module has each reason and
 * each name once, in the section of the records. The trap routine writes what g_trap_text
 * writes and exits with the value. The symbols are named by these and a number. */
#define L_TRAP_RECORD_PREFIX ".Llw_trap."
#define L_TRAP_WHY_PREFIX ".Llw_why."
#define L_TRAP_NAME_PREFIX ".Llw_name."

/* Lowering flags. L_F_PRESERVE_NONE uses the internal preserve_none convention (10 integer
 * argument registers including r12..r15; internal callees do not save r12..r15) for non-exported,
 * non-cabi functions; C boundaries keep SysV unchanged. */
#define L_F_PRESERVE_NONE 1u

/* L_F_ISEL folds values into the instructions that use them: constants as immediates,
 * ptradd with its scaled and displaced offset as an address, a slot's address as a place in
 * the frame, and a comparison or an overflow into the branch, trap or select it decides. */
#define L_F_ISEL 2u

/* L_F_LAYOUT has l_compile place the blocks by l_layout_func. Lowering ignores it. */
#define L_F_LAYOUT 4u

/* L_F_UNUSED leaves out every function that nothing visible outside the module reaches: from
 * the functions `exported` names (null: those marked export) through calls, tail calls and
 * symaddr. A module that shows no function keeps them all, for it does not say what is used. */
#define L_F_UNUSED 8u

typedef struct l_lowering l_lowering;

/* Lowers every function of g into m (initialised for t's target, empty). The tables of *out
 * live in arena a. exported: by symbol, or null for those marked export. G_ERR_INVALID_ARG for a
 * module whose pointers are not 64 bits; G_ERR_NOMEM when memory runs out. A refusal is not an
 * error. */
[[nodiscard]] g_err l_lower(const l_lowering *t, const g_mod *g, m_mod *m, const bool *exported, uint32_t flags,
                            g_arena *a, l_out *out);

/* A function with its frame, as a target's frame pass gives it. */
typedef struct {
    m_func *f3;          /* the function with its frame (a new function of m) */
    const char *refused; /* nullptr, or why there is no frame (f3 is then partial or null) */
    uint64_t size;       /* bytes of the frame below its base, aligned slots and their alignment included */
    const int64_t *slot_off;    /* by slot of f2: its place from its base */
    const uint8_t *slot_base;   /* by slot of f2: the base register (see the target's frame) */
    uint64_t save_area;  /* bytes that keep the callee-saved registers */
    uint64_t below;      /* bytes from the frame's base down to the stack pointer in the body, when
                          * no slot is aligned past 16 (with one, it is aligned at run time) */
    uint64_t out;        /* bytes of the outgoing argument area, from the stack pointer up */
} l_frame_out;

#endif /* L_COMMON_H */
