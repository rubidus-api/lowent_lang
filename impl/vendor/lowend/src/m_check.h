/* m_check.h - the register allocation checker.
 *
 * Internal header; no target is named here.
 *
 * An allocation of a function f (M-IR on vregs) is given as
 *   f2         the allocated function: physical registers only, no block parameters, jumps
 *              passing nothing; the same blocks (by number), the same slots first, and each
 *              of f's instructions once, in its block and order, with the same op, width,
 *              condition code and operands, a vreg turned into its location: a register, or
 *              a spill slot (a slot f does not have, of 8 bytes or more, named only whole: a
 *              memory reference to it alone, without base, index, symbol or displacement).
 *              Any other instruction is inserted (moves, swaps, loads and stores of spills);
 *              no inserted one branches, calls or returns, or stands after a conditional
 *              branch; a move or swap counts as a copy only at 8 bytes.
 *   origin     by instruction of f2: the instruction of f it is, or M_NONE when inserted;
 *   param_loc  by entry of f's pool that is a block parameter: that parameter's location.
 *
 * The checker reads use or def, early or late and the constraint from f's operands, and the
 * location from f2's at the same place. It does not use m_live: it runs its own forward
 * dataflow over what each location holds (one vreg, or nothing known), meeting at block
 * entries, then reports, in one pass over the fixed point, every rule broken:
 */
#ifndef M_CHECK_H
#define M_CHECK_H

#include "m_ir.h"

#define M_CRULES(X)                                                                         \
    X(SHAPE, "the allocated function keeps the original's blocks, slots, instructions and operands, in order, and inserts no branch, call or return") \
    X(LOC,   "each location is a register of its value's class (an inserted instruction's, of its position's), not reserved unless fixed there, or a spill slot of its own; a block's parameters have locations apart") \
    X(CONS,  "each location meets its operand's constraint: fixed, reg, stack, any, reuse") \
    X(VALUE, "each use reads a location that holds its value")                              \
    X(FLAGS, "each flags use reads the flags its value set")                                \
    X(PARAM, "a jump leaves each value it passes in the location of the parameter it goes to")

#define M_ENUM_CR_(id, s) M_CR_##id,
typedef enum { M_CRULES(M_ENUM_CR_) M_CR_COUNT } m_crule;
#undef M_ENUM_CR_

[[nodiscard]] const char *m_crule_name(m_crule r);
[[nodiscard]] const char *m_crule_text(m_crule r);

typedef enum { M_LOC_NONE, M_LOC_REG, M_LOC_SLOT } m_lockind;

typedef struct {
    uint8_t kind;   /* m_lockind */
    uint32_t index; /* the preg, or the slot of f2 */
} m_loc;

/* Checks the allocation (f2, origin, param_loc) of f, both functions of m. Reports go to
 * diag (may be null), one line each, at most 50; *broken (may be null) gets a bit 1u << rule
 * for each rule broken. G_OK, G_ERR_VERIFY, G_ERR_NOMEM, or G_ERR_INVALID_ARG for a null
 * argument. f should pass m_verify_func and f2 m_verify_func as allocated; any f2 is safe. */
[[nodiscard]] g_err m_check(const m_mod *m, const m_func *f, const m_func *f2, const uint32_t *origin,
                            const m_loc *param_loc, g_sink *diag, uint32_t *broken);

#endif /* M_CHECK_H */
