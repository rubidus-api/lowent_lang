/* m_moves.h - parallel moves: several copies that happen at once, laid out one after another.
 *
 * Internal header; no target is named here. The target's table gives the instructions: its
 * move row (M_IF_MOVE, taking memory at both positions) and its swap row (M_IF_SWAP).
 */
#ifndef M_MOVES_H
#define M_MOVES_H

#include "m_check.h"

typedef struct {
    m_loc dst, src; /* a register, or a slot of the function (named whole) */
    bool wide;      /* 16 bytes (a float-class register, or a slot of 16) instead of 8 */
} m_move;

/* Appends to block b of allocated function f instructions that do the n moves at once: each
 * dst ends with the value its src held before any of them, at 8 bytes (16 when wide). Destinations must be
 * apart; one src may go to many; a move to itself is dropped. A move between two slots goes
 * through scratch[0]; a cycle is broken by keeping one value in scratch[1], or, when all of a
 * cycle is registers, by swaps. Every register named is of the integer class (a slot holds any
 * value's 8 bytes). A wide move between two slots goes through scratch[2] and a wide cycle's
 * value is kept in scratch[3], registers of the float class, read only when some move is wide.
 * No scratch register may be a src or dst. tmp holds the work lists. G_ERR_INVALID_ARG for a bad argument or a target without the rows; G_ERR_NOMEM. */
[[nodiscard]] g_err m_moves_emit(m_mod *m, m_func *f, uint32_t b, const m_move *mv, uint32_t n, const unsigned *scratch,
                                 g_arena *tmp);

/* The same, for registers of any class: a move between two registers is within one class; a
 * cycle that is not all integer registers is broken by keeping one value in park (a slot, or a
 * register of that cycle's class; M_LOC_NONE when there is none, and a cycle is then
 * G_ERR_INVALID_ARG). A move between two slots goes through scratch, an integer register, a
 * wide one through wscratch, a register of the float class (M_P_NONE when no move is wide);
 * the park must hold 16 bytes when some move is wide. None of them may be a src or dst. */
[[nodiscard]] g_err m_moves_park(m_mod *m, m_func *f, uint32_t b, const m_move *mv, uint32_t n, unsigned scratch,
                                 unsigned wscratch, m_loc park, g_arena *tmp);
/* Whether m_moves_park would need its park for these moves (*parks); emits nothing. */
[[nodiscard]] g_err m_moves_parks(m_mod *m, m_func *f, uint32_t b, const m_move *mv, uint32_t n, unsigned scratch, g_arena *tmp,
                                  bool *parks);
/* The target's move and swap ops (M_OP_TARGET + row), or M_NONE: the integer move, the
 * move of width bytes whose registers are of class cls, the swap (of integer registers). */
[[nodiscard]] uint32_t m_move_op(const m_target *t);
[[nodiscard]] uint32_t m_move_op_cls(const m_target *t, unsigned cls, unsigned width);
[[nodiscard]] uint32_t m_swap_op(const m_target *t);

/* Appends a whole move dst <- src of width bytes (8, or 16) to block b of allocated function f,
 * by the move row of the register side's class (integer between two slots). G_ERR_INVALID_ARG for two
 * registers of different classes. */
[[nodiscard]] g_err m_move_emit(m_mod *m, m_func *f, uint32_t b, m_loc dst, m_loc src, unsigned width);

#endif /* M_MOVES_H */
