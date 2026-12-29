/* l_layout.h - where the blocks of a framed function go.
 *
 * Internal header. l_layout_func takes a function a frame pass made and
 *   - sends each branch to a block that only jumps on to where that jump goes, so such a block
 *     is reached by nothing and is not written;
 *   - puts the blocks in an order in which the edges run most often fall through: a loop that
 *     tests at its top is turned, its test written after its body, so an iteration takes one
 *     branch and not two;
 *   - turns a conditional branch round when the block it goes to is the next one, so that the
 *     jump after it is the one that is not needed.
 * How often a block runs is a guess from the loops around it; it decides speed, never meaning.
 * The function still says every branch (the writer drops a jump to the next block), so it means
 * the same in any order. A block jumped past stays in it, reached by nothing and not in order:
 * the one rule of m_verify_func (REACH) it may then break.
 */
#ifndef L_LAYOUT_H
#define L_LAYOUT_H

#include "m_ir.h"

typedef struct {
    uint32_t *order; /* the blocks to write, the entry first, the cold ones last */
    uint32_t n;      /* how many: those the entry reaches */
} l_layout;

/* Lays out f, a framed function of m, changing its branches in place. The arrays live in arena
 * a. G_ERR_INVALID_ARG for a null argument, G_ERR_NOMEM (f may then be half changed, but means
 * the same). */
[[nodiscard]] g_err l_layout_func(const m_mod *m, m_func *f, g_arena *a, l_layout *out);

/* Whether in is a whole move of a register to itself, which the writer leaves out. */
[[nodiscard]] bool l_noop_move(const m_target *t, const m_func *f, const m_inst *in);

#endif /* L_LAYOUT_H */
