/* t_a64.h - the aarch64 target: registers, condition codes, instruction table, assembly text.
 *
 * Internal header. t_a64_target gives M-IR its description; t_a64_inst_text writes one
 * instruction in the syntax the GNU and the LLVM assembler both read. The table itself is
 * t_a64_ops.inc.
 *
 * Reserved: x16 (moves between slots), x17 (addresses out of an instruction's reach, made by the
 * frame; an atomic loop uses both), x18 (the platform's), x29 (the frame), x30 (the return address), sp, and v8 - v15,
 * whose low halves a C function must keep: lowend leaves them alone.
 */
#ifndef T_A64_H
#define T_A64_H

#include "m_ir.h"
#include "t_text.h"

/* Physical registers: x0 - x30, sp, v0 - v31. */
enum { A_X0, A_X8 = 8, A_X16 = 16, A_X17, A_X18, A_X19, A_X28 = 28, A_X29, A_X30, A_SP,
       A_V0 = 32, A_V8 = 40, A_V15 = 47, A_V16, A_V31 = 63, A_NPREGS };

/* Condition codes, in the hardware's order: each beside its opposite. */
enum { A_CC_EQ, A_CC_NE, A_CC_HS, A_CC_LO, A_CC_MI, A_CC_PL, A_CC_VS, A_CC_VC,
       A_CC_HI, A_CC_LS, A_CC_GE, A_CC_LT, A_CC_GT, A_CC_LE, A_NCC };

/* Flag bits as m_instdesc.fdefs and m_target.ccreads count them. */
enum { A_FN = 1, A_FZ = 2, A_FC = 4, A_FV = 8 };

#define A_OP(id, ...) T_A64_##id,
enum { T_A64_FIRST_ = M_OP_TARGET - 1,
#include "t_a64_ops.inc"
       T_A64_END };
#undef A_OP

[[nodiscard]] const m_target *t_a64_target(void);

/* Whether add, sub, cmp and cmn hold v: 12 bits, or 12 bits shifted up by 12. */
[[nodiscard]] bool t_a64_arith_imm(uint64_t v);
/* Whether and, orr, eor and tst at w bytes (4 or 8) hold v: a run of ones, turned round, repeated
 * in elements of 2, 4, ..., 64 bits; never all zeros or all ones. */
[[nodiscard]] bool t_a64_logic_imm(uint64_t v, unsigned w);
/* Whether a load or store of size bytes reaches a base plus d. */
[[nodiscard]] bool t_a64_reach(int64_t d, unsigned size);
/* The bytes in's memory operand reads or writes; 0 for lea and for one that takes no memory. */
[[nodiscard]] unsigned t_a64_mem_size(const m_inst *in);

/* Writes a symbol's name: quoted too when it is a register's, which llvm-mc would read as one. */
void t_a64_put_sym(g_sink *out, const char *name, uint32_t len);

/* Writes one instruction of an allocated function, without indentation before the first line or a
 * newline after the last (movi, a symbol's lea and an atomic loop may take several). G_ERR_INVALID_ARG for an
 * instruction it cannot spell: a virtual register, a slot, an immediate or an address the
 * instruction does not hold, or an M-IR op. */
[[nodiscard]] g_err t_a64_inst_text(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *in, g_sink *out);

/* Writes a and b, which follow each other in f, as one instruction when there is one that does what both do:
 *   - two loads or two stores of 4, 8 or 16 bytes next to each other: ldp, stp;
 *   - a comparison with 0 and the branch on it: cbz, cbnz, or on the sign tbz, tbnz; a tst of one bit and the
 *     branch: tbz, tbnz. The flags are then not set: b is their one reader, as a jump follows every conditional
 *     branch and flags stay inside their block.
 * near: every label of f is within the 32 KiB that tbz reaches. *one says whether it wrote; if not, nothing is
 * written and each is to be written alone. */
[[nodiscard]] g_err t_a64_pair_text(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *a, const m_inst *b, bool near,
                                    g_sink *out, bool *one);

#endif /* T_A64_H */
