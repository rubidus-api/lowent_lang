/* l_x64_two.h - which operand of a two-address instruction is overwritten (x86-64, before allocation).
 *
 * `add r = a, b` writes its result over a's register, so a value that lives on past it has to be copied
 * first. With liveness known the copy can often be left out: when b ends here and a does not, a commuting
 * instruction takes them the other way round, and when neither ends, an add whose flags nobody reads
 * becomes a lea, which writes a third register. When both end, a block's parameter is overwritten, for its
 * next value goes back to the same register. Only the choice of instructions changes: any choice is right.
 */
#ifndef L_X64_TWO_H
#define L_X64_TWO_H

#include "m_ir.h"

/* Rewrites f, a whole function of m before allocation, in place. G_OK, or G_ERR_NOMEM. */
[[nodiscard]] g_err l_x64_two(m_mod *m, m_func *f);

#endif /* L_X64_TWO_H */
