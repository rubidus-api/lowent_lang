/* l_x64.h - lowering G-IR to x86-64 M-IR: regions flattened into blocks, operations selected
 * as instructions on virtual registers.
 *
 * Internal header. The M-IR module gets one symbol per G-IR symbol, in the same order, so a
 * G-IR symbol number is the M-IR one. Each G-IR function becomes an M-IR function that the
 * M-IR verifier accepts before allocation, or is refused with the node and the reason: what
 * this version does not lower yet is refused, never lowered wrongly.
 *
 * What the code means:
 *   - integers up to 64 bits and pointers live in one register each; a narrow integer is kept
 *     zero-extended to 64 bits, so every read may use the whole register;
 *   - the state token has no register: effects keep the order of the nodes in their region;
 *   - a float lives in an xmm register; an f32's register holds nothing defined above its 32
 *     bits, and its 8-byte spill slot nothing above its 4 bytes;
 *   - calls between functions of the module use lowend's own convention: integer arguments
 *     in rdi rsi rdx rcx r8 r9, float arguments in xmm0 - xmm7, the rest on the stack, 8
 *     bytes each in the order of the arguments, in the argument areas (M_SLOT_ARGS_IN,
 *     M_SLOT_ARGS_OUT); integer results in rax rdx rcx rsi rdi r8 (six at most here), float
 *     results in xmm0 - xmm3 (four at most); every xmm register is caller-saved;
 *   - a trap calls __lw_trap with the address of its record in rdi and does not come back; the
 *     check before a trap jumps to a cold block (m_block.cold) that does so, one in a function
 *     for each record, so several branches may enter it: the only edges from a block with two
 *     ways into a block with more than one way in go to such a block, which takes no
 *     parameters and reads no register it does not write, so no move is ever needed on them;
 *   - a tail call is, for now, a call and a return (it grows the stack);
 *   - a register holds a narrow value's whole 64 bits, zero-extended, whatever its vreg's width;
 *   - each instruction carries the source location of the node it comes from.
 *
 * A refused function leaves a partly built m_func in m->funcs: only the functions named in
 * l_out.funcs are whole, and only they may be verified, printed or allocated. A function that
 * calls a refused one is still lowered; its call names a symbol without a body.
 */
#ifndef L_X64_H
#define L_X64_H

#include "l_common.h"

/* Why this version lowers no node of G-IR operation op, or nullptr when it lowers them. */
[[nodiscard]] const char *l_x64_unlowered(unsigned op);

/* The target's part, for l_lower. */
const l_lowering *l_x64_lowering(void);

/* The same for Windows (t_x64w_target). Its C convention, and lowend's own beside it: the k-th
 * argument goes in the k-th of rcx rdx r8 r9 or of xmm0 - xmm3, the rest on the stack above 32 bytes
 * that every call leaves its callee; own results in rax rdx rcx r8 r9 r10. An i128 takes two integer
 * registers between lowend's functions; C takes and gives it as gcc and clang do (by address, in xmm0). */
const l_lowering *l_x64w_lowering(void);

/* l_lower for x86-64, and the same with every flag off. */
[[nodiscard]] g_err l_x64_lower_ex(const g_mod *g, m_mod *m, const bool *exported, uint32_t flags, g_arena *a,
                                   l_out *out);
[[nodiscard]] g_err l_x64_lower(const g_mod *g, m_mod *m, g_arena *a, l_out *out);

#endif /* L_X64_H */
