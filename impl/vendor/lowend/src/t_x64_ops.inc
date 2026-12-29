/* t_x64_ops.inc - the x86-64 instruction table. The one source of every fact about an
 * x86-64 instruction lowend writes: what M-IR sees (operands, constraints, widths, flags,
 * clobbers) and how its AT&T text is spelled.
 *
 *   T_OP(ID, "mnemonic", TEXT, SRCW, WIDTHS, IFLAGS, FLAGFX, FDEFS, FREADS, OPS, CLOBBERS)
 *
 *   TEXT     how the line is written (t_text in t_x64.c)
 *   SRCW     the width of the source of a widening move (movzx, movsx); for a conversion
 *            between an integer and a float, the float's width (cvtsi2sd: 8); else 0
 *   WIDTHS   allowed operation widths: W1 W2 W4 W8 W16 (bytes), or 0 for none. A scalar SSE
 *            row's width is its float's (4: ss, 8: sd); a conversion's is its integer's
 *   IFLAGS   M_IF_* (m_ir.h)
 *   FLAGFX   m_flagfx; FDEFS the flag bits a write defines (the others become undefined),
 *            FREADS the bits a read without a condition code needs
 *   OPS      the operand shape: a static m_opdesc array in t_x64.c, M-IR order (defs first)
 *   CLOBBERS registers destroyed beyond the operands (calls)
 *
 * Flag facts follow the Intel SDM, volume 2 (each instruction's "Flags Affected"): for
 * example imul defines only CF and OF, bsf/bsr only ZF, and a shift leaves the flags
 * unchanged when its count is 0, so a shift counts as clobbering them.
 * SSE rows are scalar (SSE2, in x86-64-v1): they read and write the low 32 or 64 bits of an
 * xmm register and leave the rest of it (a load from memory clears it); the packed logical
 * rows (andp, andnp, orp, xorp) work on the whole register and take registers only, since
 * their memory operand must be 16-byte aligned. ucomis defines ZF, PF and CF and clears OF,
 * SF and AF. cmps writes a mask: all ones where its predicate (imm 0 - 7: eq lt le unord neq
 * nlt nle ord) holds.
 * Packed rows (SSE2 again) have width 16: the whole xmm register, as lanes the mnemonic names.
 * They take registers only, for the same alignment; movs at width 16 is movups, which takes any
 * address. vzero and vones read nothing: a register xored, or compared equal, with itself.
 * xchg with memory is locked by itself; xadd and cmpxchg are always written with lock (they
 * serve only atomics). cmpxchg: equal to rax, the memory takes the new value and ZF is set;
 * else rax takes the memory's value (the memory is written back unchanged). Its flags are
 * cmp rax, mem's.
 * shld and shrd serve 128-bit shifts only, so only at 64 bits: at 16 a count past 16 leaves
 * the result undefined.
 * Not here yet: popcnt, lzcnt, tzcnt (x86-64-v1 lacks them).
 */

/*    ID        mnemonic  text        srcw widths            iflags                    flagfx              fdefs     freads ops          clobbers */
T_OP(MOV,      "mov",    TX_MOV,     0, W1 | W2 | W4 | W8, M_IF_MOVE,                M_FL_NONE,          0,        0,     o_mov,       0)
T_OP(MOVABS,   "movabs", TX_MOV,     0, W8,                0,                        M_FL_NONE,          0,        0,     o_movabs,    0)
T_OP(MOVZB,    "movzb",  TX_MOVX,    1, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_movx,      0)
T_OP(MOVZW,    "movzw",  TX_MOVX,    2, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_movx,      0)
T_OP(MOVSB,    "movsb",  TX_MOVX,    1, W2 | W4 | W8,      0,                        M_FL_NONE,          0,        0,     o_movx,      0)
T_OP(MOVSW,    "movsw",  TX_MOVX,    2, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_movx,      0)
T_OP(MOVSL,    "movsl",  TX_MOVX,    4, W8,                0,                        M_FL_NONE,          0,        0,     o_movx,      0)
T_OP(LEA,      "lea",    TX_MOV,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_lea,       0)
T_OP(ADD,      "add",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_ARITH,  0,     o_alu,       0)
T_OP(SUB,      "sub",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_ARITH,  0,     o_alu,       0)
T_OP(ADC,      "adc",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_READS_WRITES,  F_ARITH,  F_CF,  o_alu,       0)
T_OP(SBB,      "sbb",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_READS_WRITES,  F_ARITH,  F_CF,  o_alu,       0)
T_OP(AND,      "and",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_LOGIC,  0,     o_alu,       0)
T_OP(OR,       "or",     TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_LOGIC,  0,     o_alu,       0)
T_OP(XOR,      "xor",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_LOGIC,  0,     o_alu,       0)
T_OP(CMP,      "cmp",    TX_CMP,     0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_ARITH,  0,     o_cmp,       0)
T_OP(TEST,     "test",   TX_CMP,     0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_LOGIC,  0,     o_test,      0)
T_OP(NEG,      "neg",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_ARITH,  0,     o_un,        0)
T_OP(NOT,      "not",    TX_2ADDR,   0, W1 | W2 | W4 | W8, 0,                        M_FL_NONE,          0,        0,     o_un,        0)
T_OP(IMUL,     "imul",   TX_2ADDR,   0, W2 | W4 | W8,      0,                        M_FL_WRITES,        F_CF | F_OF, 0,  o_imul,      0)
T_OP(IMUL3,    "imul",   TX_IMUL3,   0, W2 | W4 | W8,      0,                        M_FL_WRITES,        F_CF | F_OF, 0,  o_imul3,     0)
T_OP(MUL1,     "mul",    TX_ONE,     0, W2 | W4 | W8,      0,                        M_FL_WRITES,        F_CF | F_OF, 0,  o_mul1,      0)
T_OP(IMUL1,    "imul",   TX_ONE,     0, W2 | W4 | W8,      0,                        M_FL_WRITES,        F_CF | F_OF, 0,  o_mul1,      0)
T_OP(DIV,      "div",    TX_ONE,     0, W2 | W4 | W8,      0,                        M_FL_CLOBBERS,      0,        0,     o_div,       0)
T_OP(IDIV,     "idiv",   TX_ONE,     0, W2 | W4 | W8,      0,                        M_FL_CLOBBERS,      0,        0,     o_div,       0)
T_OP(CXX,      "",       TX_CXX,     0, W2 | W4 | W8,      0,                        M_FL_NONE,          0,        0,     o_cxx,       0)
T_OP(SHL,      "shl",    TX_SHIFT,   0, W1 | W2 | W4 | W8, 0,                        M_FL_CLOBBERS,      0,        0,     o_shift,     0)
T_OP(SHR,      "shr",    TX_SHIFT,   0, W1 | W2 | W4 | W8, 0,                        M_FL_CLOBBERS,      0,        0,     o_shift,     0)
T_OP(SAR,      "sar",    TX_SHIFT,   0, W1 | W2 | W4 | W8, 0,                        M_FL_CLOBBERS,      0,        0,     o_shift,     0)
T_OP(ROL,      "rol",    TX_SHIFT,   0, W1 | W2 | W4 | W8, 0,                        M_FL_CLOBBERS,      0,        0,     o_shift,     0)
T_OP(ROR,      "ror",    TX_SHIFT,   0, W1 | W2 | W4 | W8, 0,                        M_FL_CLOBBERS,      0,        0,     o_shift,     0)
T_OP(SHLD,     "shld",   TX_SHD,     0, W8,                0,                        M_FL_CLOBBERS,      0,        0,     o_shd,       0)
T_OP(SHRD,     "shrd",   TX_SHD,     0, W8,                0,                        M_FL_CLOBBERS,      0,        0,     o_shd,       0)
T_OP(BSF,      "bsf",    TX_MOV,     0, W2 | W4 | W8,      0,                        M_FL_WRITES,        F_ZF,     0,     o_bsx,       0)
T_OP(BSR,      "bsr",    TX_MOV,     0, W2 | W4 | W8,      0,                        M_FL_WRITES,        F_ZF,     0,     o_bsx,       0)
T_OP(BSWAP,    "bswap",  TX_2ADDR,   0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_bswap,     0)
T_OP(SETCC,    "set",    TX_SETCC,   0, W1,                M_IF_CC,                  M_FL_READS,         0,        0,     o_setcc,     0)
T_OP(CMOVCC,   "cmov",   TX_CMOV,    0, W2 | W4 | W8,      M_IF_CC,                  M_FL_READS,         0,        0,     o_cmov,      0)
T_OP(XCHG,     "xchg",   TX_XCHG,    0, W1 | W2 | W4 | W8, M_IF_SWAP,                M_FL_NONE,          0,        0,     o_xchg,      0)
/* atomics: x86 is TSO, so plain moves serve loads and most stores */
T_OP(XCHGM,    "xchg",   TX_RMWM,    0, W1 | W2 | W4 | W8, 0,                        M_FL_NONE,          0,        0,     o_rmwm,      0)
T_OP(XADD,     "xadd",   TX_RMWM,    0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_ARITH,  0,     o_rmwm,      0)
T_OP(CMPXCHG,  "cmpxchg", TX_RMWM,   0, W1 | W2 | W4 | W8, 0,                        M_FL_WRITES,        F_ARITH,  0,     o_cmpxchg,   0)
T_OP(MFENCE,   "mfence", TX_BARE,    0, 0,                 0,                        M_FL_NONE,          0,        0,     o_none,      0)
T_OP(PUSH,     "push",   TX_ONE,     0, W8,                0,                        M_FL_NONE,          0,        0,     o_push,      0)
T_OP(POP,      "pop",    TX_ONE,     0, W8,                0,                        M_FL_NONE,          0,        0,     o_pop,       0)
/* scalar SSE: floats in xmm registers */
T_OP(FMOV,     "movs",   TX_SSE,     0, W4 | W8 | W16,     M_IF_MOVE,                M_FL_NONE,          0,        0,     o_fmov,      0)
T_OP(MOVGX,    "mov",    TX_MOVGX,   0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_movgx,     0)
T_OP(MOVXG,    "mov",    TX_MOVGX,   0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_movxg,     0)
T_OP(FADD,     "adds",   TX_SSE,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fbin,      0)
T_OP(FSUB,     "subs",   TX_SSE,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fbin,      0)
T_OP(FMUL,     "muls",   TX_SSE,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fbin,      0)
T_OP(FDIV,     "divs",   TX_SSE,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fbin,      0)
T_OP(FMIN,     "mins",   TX_SSE,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fbin,      0)
T_OP(FMAX,     "maxs",   TX_SSE,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fbin,      0)
T_OP(FSQRT,    "sqrts",  TX_SSE,     0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fun,       0)
T_OP(UCOMIS,   "ucomis", TX_SSE,     0, W4 | W8,           0,                        M_FL_WRITES,        F_ARITH,  0,     o_fcmp,      0)
T_OP(CMPS,     "cmps",   TX_CMPS,    0, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_fcmps,     0)
T_OP(ANDP,     "andp",   TX_SSEP,    0, W4 | W8 | W16,     0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(ANDNP,    "andnp",  TX_SSEP,    0, W4 | W8 | W16,     0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(ORP,      "orp",    TX_SSEP,    0, W4 | W8 | W16,     0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(XORP,     "xorp",   TX_SSEP,    0, W4 | W8 | W16,     0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(CVTTSS2SI, "cvttss2si", TX_CVT, 4, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_cvtf2i,    0)
T_OP(CVTTSD2SI, "cvttsd2si", TX_CVT, 8, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_cvtf2i,    0)
T_OP(CVTSI2SS, "cvtsi2ss", TX_CVT,   4, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_cvti2f,    0)
T_OP(CVTSI2SD, "cvtsi2sd", TX_CVT,   8, W4 | W8,           0,                        M_FL_NONE,          0,        0,     o_cvti2f,    0)
T_OP(CVTSS2SD, "cvtss2sd", TX_FCVT,  4, W8,                0,                        M_FL_NONE,          0,        0,     o_fun,       0)
T_OP(CVTSD2SS, "cvtsd2ss", TX_FCVT,  8, W4,                0,                        M_FL_NONE,          0,        0,     o_fun,       0)
/* packed SSE: lanes in xmm registers */
T_OP(PADDB,     "paddb",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PADDW,     "paddw",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PADDD,     "paddd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PADDQ,     "paddq",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PSUBB,     "psubb",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PSUBW,     "psubw",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PSUBD,     "psubd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PSUBQ,     "psubq",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PMULLW,    "pmullw",    TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PMULUDQ,   "pmuludq",   TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PMINUB,    "pminub",    TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PCMPEQB,   "pcmpeqb",   TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PCMPEQW,   "pcmpeqw",   TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PCMPEQD,   "pcmpeqd",   TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PCMPGTB,   "pcmpgtb",   TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PCMPGTW,   "pcmpgtw",   TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PCMPGTD,   "pcmpgtd",   TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PAND,      "pand",      TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PANDN,     "pandn",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(POR,       "por",       TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PXOR,      "pxor",      TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PUNPCKLBW, "punpcklbw", TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PUNPCKLWD, "punpcklwd", TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PUNPCKLDQ, "punpckldq", TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PUNPCKLQDQ, "punpcklqdq", TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(PSRLW,     "psrlw",     TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pshift,    0)
T_OP(PSRLQ,     "psrlq",     TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pshift,    0)
T_OP(PSLLQ,     "psllq",     TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pshift,    0)
T_OP(PSRLDQ,    "psrldq",    TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pshift,    0)
T_OP(PSLLDQ,    "pslldq",    TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pshift,    0)
T_OP(PSHUFD,    "pshufd",    TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pshuf,     0)
T_OP(PEXTRW,    "pextrw",    TX_PACKK, 0, W4,                0,                        M_FL_NONE,          0,        0,     o_pextr,     0)
T_OP(PINSRW,    "pinsrw",    TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pinsr,     0)
T_OP(VZERO,     "pxor",      TX_SELF,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_fdef,      0)
T_OP(VONES,     "pcmpeqd",   TX_SELF,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_fdef,      0)
T_OP(ADDPS,     "addps",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(SUBPS,     "subps",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(MULPS,     "mulps",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(DIVPS,     "divps",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(MINPS,     "minps",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(MAXPS,     "maxps",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(SQRTPS,    "sqrtps",    TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_pun,       0)
T_OP(CMPPS,     "cmpps",     TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pcmps,     0)
T_OP(ADDPD,     "addpd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(SUBPD,     "subpd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(MULPD,     "mulpd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(DIVPD,     "divpd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(MINPD,     "minpd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(MAXPD,     "maxpd",     TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_flogic,    0)
T_OP(SQRTPD,    "sqrtpd",    TX_PACK,  0, W16,               0,                        M_FL_NONE,          0,        0,     o_pun,       0)
T_OP(CMPPD,     "cmppd",     TX_PACKK, 0, W16,               0,                        M_FL_NONE,          0,        0,     o_pcmps,     0)
T_OP(JCC,      "j",      TX_JCC,     0, 0,                 M_IF_COND | M_IF_CC,      M_FL_READS,         0,        0,     o_block,     0)
T_OP(JMP,      "jmp",    TX_JMP,     0, 0,                 M_IF_TERM | M_IF_JUMP,    M_FL_NONE,          0,        0,     o_block,     0)
T_OP(CALL,     "call",   TX_CALL,    0, 0,                 M_IF_CALL,                M_FL_CLOBBERS,      0,        0,     o_sym,       CALLER_SAVED)
T_OP(CALLR,    "call",   TX_CALLR,   0, 0,                 M_IF_CALL,                M_FL_CLOBBERS,      0,        0,     o_callr,     CALLER_SAVED)
T_OP(CALL_PN,  "call",   TX_CALL,    0, 0,                 M_IF_CALL,                M_FL_CLOBBERS,      0,        0,     o_sym,       CALLER_SAVED_PN)
T_OP(RET,      "ret",    TX_BARE,    0, 0,                 M_IF_TERM | M_IF_RET,     M_FL_NONE,          0,        0,     o_none,      0)
T_OP(TAILJMP,  "jmp",    TX_TAILJMP, 0, 0,                 M_IF_TERM | M_IF_RET,     M_FL_NONE,          0,        0,     o_sym,       0)
T_OP(UD2,      "ud2",    TX_BARE,    0, 0,                 M_IF_TERM,                M_FL_NONE,          0,        0,     o_none,      0)
