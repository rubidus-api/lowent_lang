/* l_x64_frame.h - the x86-64 stack frame, laid out after register allocation.
 *
 * Internal header. l_x64_frame takes an allocated function (every register physical, values
 * and stack slots still named as slots) and gives a copy in which:
 *   - the slots have places in the frame: those aligned to 16 or less below rbp, the more
 *     aligned ones above rbx, which the prologue aligns; the incoming argument area at
 *     rbp + 16, where the caller stored it; the outgoing one at the bottom of the frame, at
 *     rsp (below the aligned slots when there are any); no memory operand names a slot;
 *   - the entry block, right after `args`, runs the prologue: push rbp, mov rsp to rbp, drop
 *     rsp by the frame size (a multiple of 16, so rsp is 16-aligned in the body, as a call
 *     needs), and store each callee-saved register the function writes, rbx too when it is
 *     the base of the aligned slots;
 *   - a frame of more than 2 KiB, or one with aligned slots, is dropped a page at a time, with
 *     a store to each page, so the stack's guard page is never stepped over;
 *   - before each `ret`, the epilogue loads those registers back, moves rbp to rsp and pops
 *     rbp;
 *   - frame notes (M_OP_CFI) say where the frame address and the saved registers are: after
 *     the prologue the frame address is rbp + 16. The notes of an epilogue are kept apart by
 *     M_CFI_REMEMBER, so the blocks written after it start from the body's notes.
 * For Windows (a module of t_x64w_target) the registers are pushed after rbp and before rbp is set, so
 * the incoming area is further up by them; rsi and rdi are among them; the epilogue is the one shape
 * the system's unwinder knows (lea to rsp, the pops, ret or jmp); the notes are M_CFI_SEH_*.
 *
 * The blocks l_late (l_late.h) marked bare run before the prologue, which then stands where
 * l_late_plan says; such a function has more than one, and a return of a bare block only returns.
 *
 * Only the prologue writes flags, at the top of a block or before a jump, where none are live.
 *
 * What it does not do is refused with a reason: slots aligned to more than 4096 bytes, a
 * frame over 256 KiB, a function that names rbp or rsp itself or uses rbx while its aligned
 * slots need it, a slot reference that also has a base register.
 */
#ifndef L_X64_FRAME_H
#define L_X64_FRAME_H

#include "l_common.h"

/* r12..r15: the registers an internal callee (L_F_PRESERVE_NONE) need not give back. */
#define L_X64_PN_FREE (0xfull << 12)

/* f2: an allocated function of m (as m_verify_func with allocated takes it). Arrays live in
 * arena a. flags may include L_F_PRESERVE_NONE to omit saving r12..r15 in internal callees.
 * G_OK (refused or not), G_ERR_INVALID_ARG, G_ERR_NOMEM. */
[[nodiscard]] g_err l_x64_frame_ex(m_mod *m, const m_func *f2, uint32_t flags, g_arena *a, l_frame_out *out);
[[nodiscard]] g_err l_x64_frame(m_mod *m, const m_func *f2, g_arena *a, l_frame_out *out);

#endif /* L_X64_FRAME_H */
