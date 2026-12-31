/* l_a64_frame.h - the aarch64 stack frame, laid out after register allocation.
 *
 * Internal header. l_a64_frame takes an allocated function (every register physical, values and
 * stack slots still named as slots) and gives a copy in which:
 *   - the entry block, right after `args`, runs the prologue: store x29 and x30 below sp, move sp
 *     to x29, keep each callee-saved register the function writes right below x29, and drop sp by
 *     the rest of the frame (a multiple of 16, as sp must always be);
 *   - every slot has its place above sp: the outgoing argument area at the bottom, then the
 *     locals, the most aligned first; when one is aligned past 16, sp itself is aligned down to
 *     that. The incoming argument area is at x29 + 16, where the caller stored it. No memory
 *     operand names a slot;
 *   - an instruction whose offset does not hold the place takes it from x17, made right before
 *     it; the flags are left alone;
 *   - a frame of more than 2 KiB, or one with aligned slots, is dropped 4 KiB at a time, with a
 *     store to each part, so the stack's guard page is never stepped over;
 *   - before each return, the epilogue loads the registers back, moves x29 to sp and pops x29
 *     and x30;
 *   - the blocks l_late (l_late.h) marked bare run before all that, and the prologue stands where
 *     l_late_plan says; a return of a bare block only returns;
 *   - frame notes (M_OP_CFI) say where the frame address and the saved registers are: after the
 *     prologue the frame address is x29 + 16. An epilogue's are kept apart by M_CFI_REMEMBER.
 *
 * What it does not do is refused with a reason: slots aligned to more than 4096 bytes, a frame
 * over 256 KiB, a function that names x17, x29, x30 or sp itself, a slot reference that also has
 * a register.
 */
#ifndef L_A64_FRAME_H
#define L_A64_FRAME_H

#include "l_common.h"

/* f2: an allocated function of m (as m_verify_func with allocated takes it). Arrays live in
 * arena a. With L_F_ISEL a function that calls nothing and keeps nothing on the stack gets no frame: x29 and x30
 * stay as they are, the frame address is sp, and the incoming area begins there; and sp is not set back where it did
 * not move. No other flag changes anything. G_OK (refused or not), G_ERR_INVALID_ARG, G_ERR_NOMEM. */
[[nodiscard]] g_err l_a64_frame(m_mod *m, const m_func *f2, uint32_t flags, g_arena *a, l_frame_out *out);

#endif /* L_A64_FRAME_H */
