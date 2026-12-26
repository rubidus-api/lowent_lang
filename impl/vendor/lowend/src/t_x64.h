/* t_x64.h - the x86-64 target: registers, condition codes, the instruction table
 * (t_x64_ops.inc) and the AT&T text of one instruction.
 *
 * Internal header. M-IR reaches the target only through the m_target it describes
 * (t_x64_target()); this header is for code that knows it is lowering to x86-64.
 *
 * Registers are numbered as the hardware encodes them: rax 0, rcx 1, rdx 2, rbx 3, rsp 4,
 * rbp 5, rsi 6, rdi 7, r8 - r15 8 - 15; xmm0 - xmm15 are 16 - 31. rbx, rbp, r12 - r15 are
 * kept across calls (SysV and lowend's own convention alike). rsp, rbp (the frame, in this
 * first version) and r11 (scratch for moves) are reserved: no allocator hands them out.
 */
#ifndef T_X64_H
#define T_X64_H

#include "m_ir.h"
#include "t_text.h"

enum {
    T_RAX, T_RCX, T_RDX, T_RBX, T_RSP, T_RBP, T_RSI, T_RDI,
    T_R8, T_R9, T_R10, T_R11, T_R12, T_R13, T_R14, T_R15,
    T_XMM0, T_XMM15 = T_XMM0 + 15,
    T_NPREGS
};

/* Condition codes, in the hardware's order. */
enum { T_CC_O, T_CC_NO, T_CC_B, T_CC_AE, T_CC_E, T_CC_NE, T_CC_BE, T_CC_A,
       T_CC_S, T_CC_NS, T_CC_P, T_CC_NP, T_CC_L, T_CC_GE, T_CC_LE, T_CC_G, T_NCC };

/* Flag bits as m_instdesc.fdefs and m_target.ccreads count them. */
enum { T_CF = 1, T_PF = 2, T_AF = 4, T_ZF = 8, T_SF = 16, T_OF = 32 };

#define T_OP(id, ...) T_X64_##id,
enum { T_X64_FIRST_ = M_OP_TARGET - 1,
#include "t_x64_ops.inc"
       T_X64_END };
#undef T_OP

/* The target description M-IR reads. */
[[nodiscard]] const m_target *t_x64_target(void);

/* The same machine under Windows: other registers are kept across calls (rsi and rdi too), and
 * xmm6 - xmm15, which C keeps there, are left alone. */
[[nodiscard]] const m_target *t_x64w_target(void);

/* Windows has no GOT: the address of extern symbol N of the M-IR module is read from an 8-byte word
 * under this name and N, which l_asm writes. */
#define T_REF_PREFIX ".Llw_ref."

/* Writes one instruction of an allocated function as AT&T text, without indentation or a
 * newline. Symbols of kind M_SK_EXTERN are reached through @PLT (calls) and @GOTPCREL
 * (addresses: an 8-byte lea of an extern, its address, is written as the load
 * `movq sym@GOTPCREL(%rip), reg`). G_ERR_INVALID_ARG for an instruction it cannot spell: a
 * virtual register, a slot (slots become frame offsets first), an extern with a
 * displacement or registers, or an M-IR op. */
[[nodiscard]] g_err t_x64_inst_text(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *in, g_sink *out);

#endif /* T_X64_H */
