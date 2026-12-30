/* t_x64.c - the x86-64 target (see t_x64.h and t_x64_ops.inc). */
#include "t_x64.h"

/* ---- registers and condition codes ------------------------------------------------------ */

static const m_pregdesc pregs[T_NPREGS] = {
    {"rax", M_RC_INT, 0}, {"rcx", M_RC_INT, 0}, {"rdx", M_RC_INT, 0}, {"rbx", M_RC_INT, M_PR_CALLEE_SAVED},
    {"rsp", M_RC_INT, M_PR_RESERVED}, {"rbp", M_RC_INT, M_PR_CALLEE_SAVED | M_PR_RESERVED},
    {"rsi", M_RC_INT, 0}, {"rdi", M_RC_INT, 0}, {"r8", M_RC_INT, 0}, {"r9", M_RC_INT, 0}, {"r10", M_RC_INT, 0},
    {"r11", M_RC_INT, M_PR_RESERVED | M_PR_SCRATCH}, {"r12", M_RC_INT, M_PR_CALLEE_SAVED}, {"r13", M_RC_INT, M_PR_CALLEE_SAVED},
    {"r14", M_RC_INT, M_PR_CALLEE_SAVED}, {"r15", M_RC_INT, M_PR_CALLEE_SAVED},
    {"xmm0", M_RC_FLOAT, 0}, {"xmm1", M_RC_FLOAT, 0}, {"xmm2", M_RC_FLOAT, 0}, {"xmm3", M_RC_FLOAT, 0},
    {"xmm4", M_RC_FLOAT, 0}, {"xmm5", M_RC_FLOAT, 0}, {"xmm6", M_RC_FLOAT, 0}, {"xmm7", M_RC_FLOAT, 0},
    {"xmm8", M_RC_FLOAT, 0}, {"xmm9", M_RC_FLOAT, 0}, {"xmm10", M_RC_FLOAT, 0}, {"xmm11", M_RC_FLOAT, 0},
    {"xmm12", M_RC_FLOAT, 0}, {"xmm13", M_RC_FLOAT, 0}, {"xmm14", M_RC_FLOAT, 0}, {"xmm15", M_RC_FLOAT, 0},
};

/* Names by width: 1, 2, 4, 8 bytes. */
static const char *const int_names[16][4] = {
    {"al", "ax", "eax", "rax"},     {"cl", "cx", "ecx", "rcx"},     {"dl", "dx", "edx", "rdx"},
    {"bl", "bx", "ebx", "rbx"},     {"spl", "sp", "esp", "rsp"},    {"bpl", "bp", "ebp", "rbp"},
    {"sil", "si", "esi", "rsi"},    {"dil", "di", "edi", "rdi"},    {"r8b", "r8w", "r8d", "r8"},
    {"r9b", "r9w", "r9d", "r9"},    {"r10b", "r10w", "r10d", "r10"}, {"r11b", "r11w", "r11d", "r11"},
    {"r12b", "r12w", "r12d", "r12"}, {"r13b", "r13w", "r13d", "r13"}, {"r14b", "r14w", "r14d", "r14"},
    {"r15b", "r15w", "r15d", "r15"},
};

static const char *const ccnames[T_NCC] = {"o", "no", "b", "ae", "e", "ne", "be", "a",
                                           "s", "ns", "p", "np", "l", "ge", "le", "g"};
static const uint8_t ccreads[T_NCC] = {
    T_OF, T_OF, T_CF, T_CF, T_ZF, T_ZF, T_CF | T_ZF, T_CF | T_ZF,
    T_SF, T_SF, T_PF, T_PF, T_SF | T_OF, T_SF | T_OF, T_ZF | T_SF | T_OF, T_ZF | T_SF | T_OF,
};

/* ---- operand shapes ---------------------------------------------------------------------- */

#define K(k) (1u << M_OK_##k)
#define NOFIX M_P_NONE
#define DEF_(kinds, fix, reuse) {kinds, M_DEF, M_RC_INT, fix, reuse}
#define USE_(kinds, fix) {kinds, M_USE, M_RC_INT, fix, NOFIX}
#define FDEF_(kinds, reuse) {kinds, M_DEF, M_RC_FLOAT, NOFIX, reuse}
#define FUSE_(kinds) {kinds, M_USE, M_RC_FLOAT, NOFIX, NOFIX}

static const m_opdesc o_mov[] = {DEF_(K(REG) | K(MEM), NOFIX, NOFIX), USE_(K(REG) | K(IMM) | K(MEM), NOFIX)};
static const m_opdesc o_movabs[] = {DEF_(K(REG), NOFIX, NOFIX), USE_(K(IMM), NOFIX)};
static const m_opdesc o_movx[] = {DEF_(K(REG), NOFIX, NOFIX), USE_(K(REG) | K(MEM), NOFIX)};
static const m_opdesc o_lea[] = {DEF_(K(REG), NOFIX, NOFIX), USE_(K(MEM), NOFIX)};
static const m_opdesc o_alu[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX), USE_(K(REG) | K(IMM) | K(MEM), NOFIX)};
static const m_opdesc o_cmp[] = {USE_(K(REG) | K(MEM), NOFIX), USE_(K(REG) | K(IMM) | K(MEM), NOFIX)};
static const m_opdesc o_test[] = {USE_(K(REG) | K(MEM), NOFIX), USE_(K(REG) | K(IMM), NOFIX)};
static const m_opdesc o_un[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX)};
static const m_opdesc o_imul[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX), USE_(K(REG) | K(MEM), NOFIX)};
static const m_opdesc o_imul3[] = {DEF_(K(REG), NOFIX, NOFIX), USE_(K(REG) | K(MEM), NOFIX), USE_(K(IMM), NOFIX)};
static const m_opdesc o_mul1[] = {DEF_(K(REG), T_RAX, NOFIX), DEF_(K(REG), T_RDX, NOFIX), USE_(K(REG), T_RAX),
                                  USE_(K(REG) | K(MEM), NOFIX)};
static const m_opdesc o_div[] = {DEF_(K(REG), T_RAX, NOFIX), DEF_(K(REG), T_RDX, NOFIX), USE_(K(REG), T_RAX),
                                 USE_(K(REG), T_RDX), USE_(K(REG) | K(MEM), NOFIX)};
static const m_opdesc o_cxx[] = {DEF_(K(REG), T_RDX, NOFIX), USE_(K(REG), T_RAX)};
static const m_opdesc o_shift[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX), USE_(K(REG) | K(IMM), T_RCX)};
/* shld dst, src, count: dst's bits move up and src's top bits fill in (shrd: down, bottom) */
static const m_opdesc o_shd[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX), USE_(K(REG), NOFIX),
                                 USE_(K(REG) | K(IMM), T_RCX)};
static const m_opdesc o_bsx[] = {DEF_(K(REG), NOFIX, NOFIX), USE_(K(REG) | K(MEM), NOFIX)};
static const m_opdesc o_bswap[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX)};
static const m_opdesc o_setcc[] = {DEF_(K(REG), NOFIX, NOFIX)};
static const m_opdesc o_cmov[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX), USE_(K(REG) | K(MEM), NOFIX)};
static const m_opdesc o_xchg[] = {DEF_(K(REG), NOFIX, 2), DEF_(K(REG), NOFIX, 3), USE_(K(REG), NOFIX),
                                  USE_(K(REG), NOFIX)};
/* xchg reg, mem and lock xadd reg, mem: the register gets the memory's old value */
static const m_opdesc o_rmwm[] = {DEF_(K(REG), NOFIX, 1), USE_(K(REG), NOFIX), USE_(K(MEM), NOFIX)};
/* lock cmpxchg new, mem: rax holds the expected value and gets the memory's old one (written
 * at the operation's width only when they differ) */
static const m_opdesc o_cmpxchg[] = {DEF_(K(REG), T_RAX, NOFIX), USE_(K(REG), NOFIX), USE_(K(REG), T_RAX), USE_(K(MEM), NOFIX)};
static const m_opdesc o_push[] = {USE_(K(REG) | K(IMM) | K(MEM), NOFIX)};
static const m_opdesc o_pop[] = {DEF_(K(REG) | K(MEM), NOFIX, NOFIX)};
static const m_opdesc o_block[] = {USE_(K(BLOCK), NOFIX)};
static const m_opdesc o_sym[] = {USE_(K(SYM), NOFIX)};
static const m_opdesc o_callr[] = {USE_(K(REG), NOFIX)};
static const m_opdesc o_fmov[] = {FDEF_(K(REG) | K(MEM), NOFIX), FUSE_(K(REG) | K(MEM))};
static const m_opdesc o_movgx[] = {FDEF_(K(REG), NOFIX), USE_(K(REG), NOFIX)};
static const m_opdesc o_movxg[] = {DEF_(K(REG), NOFIX, NOFIX), FUSE_(K(REG))};
static const m_opdesc o_fbin[] = {FDEF_(K(REG), 1), FUSE_(K(REG)), FUSE_(K(REG) | K(MEM))};
static const m_opdesc o_fun[] = {FDEF_(K(REG), NOFIX), FUSE_(K(REG) | K(MEM))};
static const m_opdesc o_fcmp[] = {FUSE_(K(REG)), FUSE_(K(REG) | K(MEM))};
static const m_opdesc o_fcmps[] = {FDEF_(K(REG), 1), FUSE_(K(REG)), FUSE_(K(REG) | K(MEM)), USE_(K(IMM), NOFIX)};
static const m_opdesc o_flogic[] = {FDEF_(K(REG), 1), FUSE_(K(REG)), FUSE_(K(REG))};
static const m_opdesc o_pun[] = {FDEF_(K(REG), NOFIX), FUSE_(K(REG))};
static const m_opdesc o_pshift[] = {FDEF_(K(REG), 1), FUSE_(K(REG)), USE_(K(IMM), NOFIX)};
static const m_opdesc o_pshuf[] = {FDEF_(K(REG), NOFIX), FUSE_(K(REG)), USE_(K(IMM), NOFIX)};
static const m_opdesc o_pextr[] = {DEF_(K(REG), NOFIX, NOFIX), FUSE_(K(REG)), USE_(K(IMM), NOFIX)};
static const m_opdesc o_pinsr[] = {FDEF_(K(REG), 1), FUSE_(K(REG)), USE_(K(REG), NOFIX), USE_(K(IMM), NOFIX)};
static const m_opdesc o_pcmps[] = {FDEF_(K(REG), 1), FUSE_(K(REG)), FUSE_(K(REG)), USE_(K(IMM), NOFIX)};
static const m_opdesc o_fdef[] = {FDEF_(K(REG), NOFIX)};
static const m_opdesc o_cvtf2i[] = {DEF_(K(REG), NOFIX, NOFIX), FUSE_(K(REG) | K(MEM))};
static const m_opdesc o_cvti2f[] = {FDEF_(K(REG), NOFIX), USE_(K(REG) | K(MEM), NOFIX)};

/* ---- the table --------------------------------------------------------------------------- */

typedef enum { TX_MOV, TX_MOVX, TX_2ADDR, TX_CMP, TX_IMUL3, TX_ONE, TX_CXX, TX_SHIFT, TX_SETCC, TX_CMOV, TX_XCHG,
               TX_JCC, TX_JMP, TX_CALL, TX_TAILJMP, TX_CALLR, TX_BARE, TX_SSE, TX_SSEP, TX_CMPS, TX_MOVGX, TX_CVT,
               TX_FCVT, TX_RMWM, TX_SHD, TX_PACK, TX_PACKK, TX_SELF } t_text;

#define W1 (1u << 0)
#define W2 (1u << 1)
#define W4 (1u << 2)
#define W8 (1u << 3)
#define W16 (1u << 4)
#define F_CF T_CF
#define F_OF T_OF
#define F_ZF T_ZF
#define F_ARITH (T_CF | T_PF | T_AF | T_ZF | T_SF | T_OF)
#define F_LOGIC (T_CF | T_PF | T_ZF | T_SF | T_OF)
/* rax rcx rdx rsi rdi r8 - r11 and every xmm register */
#define CALLER_SAVED                                                                        \
    ((1ull << T_RAX) | (1ull << T_RCX) | (1ull << T_RDX) | (1ull << T_RSI) | (1ull << T_RDI) | \
     (1ull << T_R8) | (1ull << T_R9) | (1ull << T_R10) | (1ull << T_R11) | (0xffffull << T_XMM0))
/* preserve_none internal call: callee may overwrite r12 - r15 as well */
#define CALLER_SAVED_PN                                                                     \
    (CALLER_SAVED | (1ull << T_R12) | (1ull << T_R13) | (1ull << T_R14) | (1ull << T_R15))
/* RET and UD2 take no operands: o_none is of another type, so the table can tell it apart. */
typedef struct { char unused; } no_ops;
static const no_ops o_none[1];
#define NOPS_(ops) ((uint8_t)_Generic(&(ops), const no_ops(*)[1]: 0u, default: sizeof(ops) / sizeof((ops)[0])))
#define OPS_(ops) _Generic(&(ops), const no_ops(*)[1]: (const m_opdesc *)nullptr, default: (ops))

#define T_OP(id, mn, text, srcw, widths, iflags, flagfx, fdefs, freads, ops, clob)          \
    {mn, NOPS_(ops), widths, iflags, flagfx, fdefs, freads, OPS_(ops), clob},
static const m_instdesc insts[] = {
#include "t_x64_ops.inc"
};
#undef T_OP

/* What only the text needs: the spelling of each row and the source width of widening moves. */
typedef struct {
    uint8_t text; /* t_text */
    uint8_t srcw;
} t_row;
#define T_OP(id, mn, text, srcw, ...) {text, srcw},
static const t_row rows[] = {
#include "t_x64_ops.inc"
};
#undef T_OP

/* Windows: rsi and rdi are kept across calls too, and so are xmm6 - xmm15, which are not used at all. */
static const m_pregdesc wpregs[T_NPREGS] = {
    {"rax", M_RC_INT, 0}, {"rcx", M_RC_INT, 0}, {"rdx", M_RC_INT, 0}, {"rbx", M_RC_INT, M_PR_CALLEE_SAVED},
    {"rsp", M_RC_INT, M_PR_RESERVED}, {"rbp", M_RC_INT, M_PR_CALLEE_SAVED | M_PR_RESERVED},
    {"rsi", M_RC_INT, M_PR_CALLEE_SAVED}, {"rdi", M_RC_INT, M_PR_CALLEE_SAVED}, {"r8", M_RC_INT, 0}, {"r9", M_RC_INT, 0},
    {"r10", M_RC_INT, 0}, {"r11", M_RC_INT, M_PR_RESERVED | M_PR_SCRATCH}, {"r12", M_RC_INT, M_PR_CALLEE_SAVED},
    {"r13", M_RC_INT, M_PR_CALLEE_SAVED}, {"r14", M_RC_INT, M_PR_CALLEE_SAVED}, {"r15", M_RC_INT, M_PR_CALLEE_SAVED},
    {"xmm0", M_RC_FLOAT, 0}, {"xmm1", M_RC_FLOAT, 0}, {"xmm2", M_RC_FLOAT, 0}, {"xmm3", M_RC_FLOAT, 0},
    {"xmm4", M_RC_FLOAT, 0}, {"xmm5", M_RC_FLOAT, 0},
#define KEPT (M_PR_CALLEE_SAVED | M_PR_RESERVED)
    {"xmm6", M_RC_FLOAT, KEPT}, {"xmm7", M_RC_FLOAT, KEPT}, {"xmm8", M_RC_FLOAT, KEPT}, {"xmm9", M_RC_FLOAT, KEPT},
    {"xmm10", M_RC_FLOAT, KEPT}, {"xmm11", M_RC_FLOAT, KEPT}, {"xmm12", M_RC_FLOAT, KEPT}, {"xmm13", M_RC_FLOAT, KEPT},
    {"xmm14", M_RC_FLOAT, KEPT}, {"xmm15", M_RC_FLOAT, KEPT},
#undef KEPT
};
#undef CALLER_SAVED
#undef CALLER_SAVED_PN
#define CALLER_SAVED                                                                        \
    ((1ull << T_RAX) | (1ull << T_RCX) | (1ull << T_RDX) | (1ull << T_R8) | (1ull << T_R9) | \
     (1ull << T_R10) | (1ull << T_R11) | (0x3full << T_XMM0))
#define CALLER_SAVED_PN CALLER_SAVED /* there is no such convention here: a call as any other */
#define T_OP(id, mn, text, srcw, widths, iflags, flagfx, fdefs, freads, ops, clob)          \
    {mn, NOPS_(ops), widths, iflags, flagfx, fdefs, freads, OPS_(ops), clob},
static const m_instdesc winsts[] = {
#include "t_x64_ops.inc"
};
#undef T_OP

static const m_target wtarget = {"x86-64-windows", T_NPREGS, wpregs, sizeof winsts / sizeof winsts[0], winsts, T_NCC, ccnames, ccreads, 1, T_CC_E};
const m_target *t_x64w_target(void) { return &wtarget; }

static const m_target target = {"x86-64", T_NPREGS, pregs, sizeof insts / sizeof insts[0], insts, T_NCC, ccnames, ccreads, 1, T_CC_E};

const m_target *t_x64_target(void) { return &target; }

/* ---- text -------------------------------------------------------------------------------- */

static unsigned wix(unsigned w) { return w == 1 ? 0 : w == 2 ? 1 : w == 4 ? 2 : 3; }
static const char *suffix(unsigned w) { return w == 1 ? "b" : w == 2 ? "w" : w == 4 ? "l" : "q"; }

typedef struct {
    const m_mod *m;
    const m_func *f;
    const m_instdesc *d;
    uint32_t fidx;
    g_sink *o;
    bool got; /* this operand may read an extern's address from the GOT (an 8-byte mov load) */
    bool bad;
} tw;

static void put_reg(tw *w, uint32_t r, unsigned width) {
    if (r < 16) {
        g_put(w->o, "%");
        g_put(w->o, int_names[r][wix(width)]);
    } else if (r < T_NPREGS) {
        g_put(w->o, "%");
        g_put(w->o, pregs[r].name);
    } else {
        w->bad = true;
    }
}

static void put_sym(tw *w, uint32_t s) {
    const m_sym *ms = s < w->m->syms.len ? m_mod_symbol(w->m, s) : nullptr;
    /* a name of the module must be one the assemblers read alike; lowend's own local data
     * (trap records) is named .L... on purpose */
    if (!ms || (!t_sym_ok(ms->name, ms->len) && !(ms->local && ms->len > 2 && ms->name[0] == '.' && ms->name[1] == 'L'))) {
        w->bad = true;
        return;
    }
    if (ms->local) g_putn(w->o, ms->name, ms->len);
    else t_put_sym(w->o, ms->name, ms->len);
}

static bool extern_sym(const tw *w, uint32_t s) {
    return s < w->m->syms.len && m_mod_symbol(w->m, s)->kind == M_SK_EXTERN;
}

static bool windows(const tw *w) { return w->m->target == &wtarget; }

static void put_mem(tw *w, uint32_t mi) {
    if (mi >= w->f->mems.len) {
        w->bad = true;
        return;
    }
    const m_mem *x = m_func_mem(w->f, mi);
    if (x->slot != M_NONE || (x->base != M_NONE && !x->base_phys) || (x->index != M_NONE && !x->index_phys)) {
        w->bad = true;
        return;
    }
    /* rsp cannot be an index; a pc-relative symbol takes no registers; an extern is reached
     * only by loading its address from the GOT, which has no displacement */
    if ((x->index != M_NONE && (x->index == T_RSP || x->index >= 16)) || (x->base != M_NONE && x->base >= 16) ||
        (x->index != M_NONE && x->scale != 1 && x->scale != 2 && x->scale != 4 && x->scale != 8) ||
        (x->sym != M_NONE && (x->base != M_NONE || x->index != M_NONE)) ||
        (extern_sym(w, x->sym) && (!w->got || x->disp))) {
        w->bad = true;
        return;
    }
    if (x->sym != M_NONE) {
        if (extern_sym(w, x->sym) && windows(w)) { /* from the word l_asm writes for it */
            g_put(w->o, T_REF_PREFIX);
            g_put_u64(w->o, x->sym);
            g_put(w->o, "(%rip)");
            return;
        }
        put_sym(w, x->sym);
        if (extern_sym(w, x->sym)) g_put(w->o, "@GOTPCREL");
        else if (x->disp) {
            if (x->disp > 0) g_put(w->o, "+");
            g_put_i64(w->o, x->disp);
        }
        g_put(w->o, "(%rip)");
        return;
    }
    if (x->disp || (x->base == M_NONE && x->index == M_NONE)) g_put_i64(w->o, x->disp);
    if (x->base == M_NONE && x->index == M_NONE) return;
    g_put(w->o, "(");
    if (x->base != M_NONE) put_reg(w, x->base, 8);
    if (x->index != M_NONE) {
        g_put(w->o, ",");
        put_reg(w, x->index, 8);
        g_put(w->o, ",");
        g_put_u64(w->o, x->scale);
    }
    g_put(w->o, ")");
}

/* Operand k at the given width. */
static void put_op(tw *w, const m_inst *in, uint32_t k, unsigned width) {
    if (k >= in->nops) {
        w->bad = true;
        return;
    }
    const m_opnd *x = m_func_opnd(w->f, in->ops + k);
    switch (x->kind) {
    case M_OK_REG: {
        /* the register must be of the class the row's position names */
        bool want_int = k >= w->d->nops || w->d->ops[k].cls == M_RC_INT;
        if (!x->phys || want_int != (x->reg < 16)) w->bad = true;
        else put_reg(w, x->reg, width);
        break;
    }
    case M_OK_IMM:
        g_put(w->o, "$");
        g_put_i64(w->o, x->imm);
        break;
    case M_OK_MEM: put_mem(w, x->reg); break;
    case M_OK_BLOCK: t_label(w->o, w->fidx, x->reg); break;
    case M_OK_SYM:
        put_sym(w, x->reg);
        if (!windows(w) && extern_sym(w, x->reg)) g_put(w->o, "@PLT");
        break;
    default: w->bad = true; break;
    }
}

static void two(tw *w, const m_inst *in, uint32_t src, uint32_t dst, unsigned sw, unsigned dw) {
    put_op(w, in, src, sw);
    g_put(w->o, ", ");
    put_op(w, in, dst, dw);
}

/* The number of operands before the flags ones. */
static uint32_t plain_ops(const m_func *f, const m_inst *in) {
    uint32_t n = 0;
    for (uint32_t k = 0; k < in->nops; k++)
        if (m_func_opnd(f, in->ops + k)->kind != M_OK_FLAGS) n++;
    return n;
}

g_err t_x64_inst_text(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *in, g_sink *o) {
    if (m == nullptr || f == nullptr || in == nullptr || o == nullptr) return G_ERR_INVALID_ARG;
    const m_instdesc *d = m_desc(&target, in->op);
    if (d == nullptr || in->nops > f->opnds.len || in->ops > f->opnds.len - in->nops) return G_ERR_INVALID_ARG;
    const t_row *r = &rows[in->op - M_OP_TARGET];
    tw w = {m, f, d, fidx, o, false, false};
    /* x86 takes at most one memory operand; only an 8-byte mov loads an extern's address, and
     * an 8-byte lea of an extern (its address, as M-IR means it) is spelled as that load: a
     * PIE reaches an extern through the GOT */
    uint32_t nmem = 0;
    bool lea_got = false;
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *x = m_func_opnd(f, in->ops + k);
        if (x->kind != M_OK_MEM) continue;
        nmem++;
        if ((in->op == T_X64_MOV || in->op == T_X64_LEA) && in->width == 8 && k == 1) w.got = true;
        if (in->op == T_X64_LEA && x->reg < f->mems.len && extern_sym(&w, m_func_mem(f, x->reg)->sym)) lea_got = true;
    }
    if (nmem > 1) return G_ERR_INVALID_ARG;
    if (lea_got) { /* movq sym@GOTPCREL(%rip), reg */
        g_put(o, "movq ");
        two(&w, in, 1, 0, 8, 8);
        return w.bad ? G_ERR_INVALID_ARG : G_OK;
    }
    unsigned wd = in->width ? in->width : 8;
    const char *sfx = suffix(wd);
    switch ((t_text)r->text) {
    case TX_MOV:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 1, 0, wd, wd);
        break;
    case TX_MOVX:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 1, 0, r->srcw, wd);
        break;
    case TX_2ADDR:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        if (plain_ops(f, in) == 2) put_op(&w, in, 0, wd);
        else two(&w, in, 2, 0, wd, wd);
        break;
    case TX_CMP:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 1, 0, wd, wd);
        break;
    case TX_IMUL3:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        put_op(&w, in, 2, wd);
        g_put(o, ", ");
        two(&w, in, 1, 0, wd, wd);
        break;
    case TX_ONE:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        put_op(&w, in, in->op == T_X64_POP ? 0 : plain_ops(f, in) - 1, wd);
        break;
    case TX_CXX: g_put(o, wd == 2 ? "cwtd" : wd == 4 ? "cltd" : "cqto"); break;
    case TX_SHIFT:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 2, 0, 1, wd);
        break;
    case TX_SETCC:
        g_put(o, d->name);
        g_put(o, in->cc < T_NCC ? ccnames[in->cc] : "?");
        g_put(o, " ");
        put_op(&w, in, 0, 1);
        break;
    case TX_CMOV:
        g_put(o, d->name);
        g_put(o, in->cc < T_NCC ? ccnames[in->cc] : "?");
        g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 2, 0, wd, wd);
        break;
    case TX_XCHG:
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 3, 2, wd, wd);
        break;
    case TX_SHD: /* shldq %cl, %src, %dst */
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        put_op(&w, in, 3, 1);
        g_put(o, ", ");
        two(&w, in, 2, 0, wd, wd);
        break;
    case TX_RMWM: /* lock xaddl %ecx, (%rdx); xchg locks itself */
        if (in->op != T_X64_XCHGM) g_put(o, "lock ");
        g_put(o, d->name);
        g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 1, plain_ops(f, in) - 1, wd, wd);
        break;
    case TX_JCC:
        g_put(o, d->name);
        g_put(o, in->cc < T_NCC ? ccnames[in->cc] : "?");
        g_put(o, " ");
        put_op(&w, in, 0, 8);
        break;
    case TX_JMP:
    case TX_CALL:
        g_put(o, d->name);
        g_put(o, " ");
        put_op(&w, in, 0, 8);
        break;
    case TX_TAILJMP: /* through the PLT as a call is: GNU as would bind a bare jmp to the module's own copy */
        g_put(o, "jmp ");
        put_op(&w, in, 0, 8);
        if (!windows(&w) && (in->nops < 1 || !extern_sym(&w, m_func_opnd(f, in->ops)->reg))) g_put(o, "@PLT");
        break;
    case TX_CALLR:
        g_put(o, "call *");
        put_op(&w, in, 0, 8);
        break;
    case TX_BARE: g_put(o, d->name); break;
    case TX_SSE:   /* addsd src, dst; movss src, dst; sqrtsd src, dst; ucomisd op1, op0 */
    case TX_SSEP:  /* andpd src, dst */
    case TX_CMPS: { /* cmpsd $pred, src, dst */
        uint32_t np = plain_ops(f, in);
        if (in->op == T_X64_FMOV && wd == 16) { /* movups src, dst: any address */
            g_put(o, "movups ");
            two(&w, in, 1, 0, wd, wd);
            break;
        }
        g_put(o, d->name); /* "adds" + s / d, "andp" + s / d */
        g_put(o, wd == 4 || wd == 16 ? "s " : "d ");
        if (r->text == TX_CMPS) {
            put_op(&w, in, 3, 1);
            g_put(o, ", ");
            two(&w, in, 2, 0, wd, wd);
        } else if (np == 3) two(&w, in, 2, 0, wd, wd);
        else two(&w, in, 1, 0, wd, wd);
        break;
    }
    case TX_PACK: /* paddd src, dst; sqrtps src, dst */
        g_put(o, d->name);
        g_put(o, " ");
        two(&w, in, d->nops - 1u, 0, wd, wd);
        break;
    case TX_PACKK: /* pshufd $k, src, dst; psrlq $k, dst; pinsrw $k, %eax, dst */
        g_put(o, d->name);
        g_put(o, " ");
        put_op(&w, in, d->nops - 1u, 1);
        g_put(o, ", ");
        if (d->nops == 3 && d->ops[0].reuse == 1) put_op(&w, in, 0, wd);
        else two(&w, in, d->nops - 2u, 0, 4, wd);
        break;
    case TX_SELF: /* pxor dst, dst */
        g_put(o, d->name);
        g_put(o, " ");
        two(&w, in, 0, 0, wd, wd);
        break;
    case TX_MOVGX: /* movd / movq: the integer register at the operation's width */
        g_put(o, wd == 4 ? "movd " : "movq ");
        two(&w, in, 1, 0, wd, wd);
        break;
    case TX_CVT: /* cvttsd2siq src, dst; cvtsi2sdl src, dst: the suffix is the integer's */
    case TX_FCVT:
        g_put(o, d->name);
        if (r->text == TX_CVT) g_put(o, sfx);
        g_put(o, " ");
        two(&w, in, 1, 0, wd, wd);
        break;
    }
    if (w.bad) return G_ERR_INVALID_ARG;
    return g_sink_err(o);
}
