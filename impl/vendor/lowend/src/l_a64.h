/* l_a64.h - lowering G-IR to aarch64 M-IR.
 *
 * Internal header. As l_x64.h, but for what the machine makes different:
 *   - integers up to 64 bits and pointers live in one register each, a narrow one zero-extended
 *     to all 64 bits, so every read may use the whole register;
 *   - calls between functions of the module: integer arguments and results in x0 - x7, the rest
 *     on the stack, 8 bytes each in the order of the values, in the argument areas
 *     (M_SLOT_ARGS_IN, M_SLOT_ARGS_OUT);
 *   - a trap calls __lw_trap with the address of its record in x0;
 *   - division does not trap in the machine: 0 and MIN / -1 are always looked for, unless the
 *     node is `.nt`.
 *
 * Calls to and from C (extern, export, cabi, calli.c) go by AAPCS64, structs by value and by
 * result as well (l_a64.c says how).
 *
 * A read-modify-write is one instruction of M-IR and a loop in the text (t_a64_ops.inc).
 * L_F_PRESERVE_NONE changes nothing yet.
 */
#ifndef L_A64_H
#define L_A64_H

#include "l_common.h"

/* The target's part, for l_lower. */
const l_lowering *l_a64_lowering(void);

#endif /* L_A64_H */
