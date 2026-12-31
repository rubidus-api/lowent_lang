/* t_a64.c - the aarch64 target (see t_a64.h and t_a64_ops.inc). */
#include "t_a64.h"

/* ---- registers and condition codes ------------------------------------------------------ */

#define CS M_PR_CALLEE_SAVED
#define RV M_PR_RESERVED
static const m_pregdesc pregs[A_NPREGS] = {
    {"x0", M_RC_INT, 0}, {"x1", M_RC_INT, 0}, {"x2", M_RC_INT, 0}, {"x3", M_RC_INT, 0},
    {"x4", M_RC_INT, 0}, {"x5", M_RC_INT, 0}, {"x6", M_RC_INT, 0}, {"x7", M_RC_INT, 0},
    {"x8", M_RC_INT, 0}, {"x9", M_RC_INT, 0}, {"x10", M_RC_INT, 0}, {"x11", M_RC_INT, 0},
    {"x12", M_RC_INT, 0}, {"x13", M_RC_INT, 0}, {"x14", M_RC_INT, 0}, {"x15", M_RC_INT, 0},
    {"x16", M_RC_INT, RV | M_PR_SCRATCH}, {"x17", M_RC_INT, RV}, {"x18", M_RC_INT, RV}, {"x19", M_RC_INT, CS},
    {"x20", M_RC_INT, CS}, {"x21", M_RC_INT, CS}, {"x22", M_RC_INT, CS}, {"x23", M_RC_INT, CS},
    {"x24", M_RC_INT, CS}, {"x25", M_RC_INT, CS}, {"x26", M_RC_INT, CS}, {"x27", M_RC_INT, CS},
    {"x28", M_RC_INT, CS}, {"x29", M_RC_INT, CS | RV}, {"x30", M_RC_INT, RV}, {"sp", M_RC_INT, RV},
    {"v0", M_RC_FLOAT, 0}, {"v1", M_RC_FLOAT, 0}, {"v2", M_RC_FLOAT, 0}, {"v3", M_RC_FLOAT, 0},
    {"v4", M_RC_FLOAT, 0}, {"v5", M_RC_FLOAT, 0}, {"v6", M_RC_FLOAT, 0}, {"v7", M_RC_FLOAT, 0},
    {"v8", M_RC_FLOAT, RV}, {"v9", M_RC_FLOAT, RV}, {"v10", M_RC_FLOAT, RV}, {"v11", M_RC_FLOAT, RV},
    {"v12", M_RC_FLOAT, RV}, {"v13", M_RC_FLOAT, RV}, {"v14", M_RC_FLOAT, RV}, {"v15", M_RC_FLOAT, RV},
    {"v16", M_RC_FLOAT, 0}, {"v17", M_RC_FLOAT, 0}, {"v18", M_RC_FLOAT, 0}, {"v19", M_RC_FLOAT, 0},
    {"v20", M_RC_FLOAT, 0}, {"v21", M_RC_FLOAT, 0}, {"v22", M_RC_FLOAT, 0}, {"v23", M_RC_FLOAT, 0},
    {"v24", M_RC_FLOAT, 0}, {"v25", M_RC_FLOAT, 0}, {"v26", M_RC_FLOAT, 0}, {"v27", M_RC_FLOAT, 0},
    {"v28", M_RC_FLOAT, 0}, {"v29", M_RC_FLOAT, 0}, {"v30", M_RC_FLOAT, 0}, {"v31", M_RC_FLOAT, 0},
};

static const char *const ccnames[A_NCC] = {"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"};
static const uint8_t ccreads[A_NCC] = {
    A_FZ, A_FZ, A_FC, A_FC, A_FN, A_FN, A_FV, A_FV, A_FC | A_FZ, A_FC | A_FZ,
    A_FN | A_FV, A_FN | A_FV, A_FN | A_FZ | A_FV, A_FN | A_FZ | A_FV,
};

/* ---- operand shapes ---------------------------------------------------------------------- */

#define K(k) (1u << M_OK_##k)
#define D_(kinds, cls) {kinds, M_DEF, cls, M_P_NONE, M_P_NONE}
#define U_(kinds, cls) {kinds, M_USE, cls, M_P_NONE, M_P_NONE}
#define I M_RC_INT
#define F M_RC_FLOAT

static const m_opdesc o_mov[] = {D_(K(REG) | K(MEM), I), U_(K(REG) | K(MEM), I)};
static const m_opdesc o_movi[] = {D_(K(REG), I), U_(K(IMM), I)};
static const m_opdesc o_lea[] = {D_(K(REG), I), U_(K(MEM), I)};
static const m_opdesc o_ld[] = {D_(K(REG), I), U_(K(MEM), I)};
static const m_opdesc o_mem[] = {U_(K(MEM), I)};
static const m_opdesc o_un[] = {D_(K(REG), I), U_(K(REG), I)};
static const m_opdesc o_bin[] = {D_(K(REG), I), U_(K(REG), I), U_(K(REG), I)};
static const m_opdesc o_bini[] = {D_(K(REG), I), U_(K(REG), I), U_(K(REG) | K(IMM), I)};
static const m_opdesc o_cmp[] = {U_(K(REG), I), U_(K(REG) | K(IMM), I)};
static const m_opdesc o_use2[] = {U_(K(REG), I), U_(K(REG), I)};
static const m_opdesc o_rmw[] = {D_(K(REG), I), U_(K(REG), I), U_(K(REG), I), U_(K(IMM), I)}; /* old, address, value */
static const m_opdesc o_cas[] = {D_(K(REG), I), U_(K(REG), I), U_(K(REG), I), U_(K(REG), I), U_(K(IMM), I)}; /* old, address, expected, new */
static const m_opdesc o_tri[] = {D_(K(REG), I), U_(K(REG), I), U_(K(REG), I), U_(K(REG), I)};
static const m_opdesc o_extr[] = {D_(K(REG), I), U_(K(REG), I), U_(K(REG), I), U_(K(IMM), I)};
static const m_opdesc o_field[] = {D_(K(REG), I), U_(K(REG), I), U_(K(IMM), I), U_(K(IMM), I)}; /* the lowest bit, how many */
static const m_opdesc o_def[] = {D_(K(REG), I)};
static const m_opdesc o_reg[] = {U_(K(REG), I)};
static const m_opdesc o_block[] = {U_(K(BLOCK), I)};
static const m_opdesc o_sym[] = {U_(K(SYM), I)};
static const m_opdesc o_fmov[] = {D_(K(REG) | K(MEM), F), U_(K(REG) | K(MEM), F)};
static const m_opdesc o_gx[] = {D_(K(REG), F), U_(K(REG), I)};
static const m_opdesc o_xg[] = {D_(K(REG), I), U_(K(REG), F)};
static const m_opdesc o_fun[] = {D_(K(REG), F), U_(K(REG), F)};
static const m_opdesc o_fbin[] = {D_(K(REG), F), U_(K(REG), F), U_(K(REG), F)};
static const m_opdesc o_fk[] = {D_(K(REG), F), U_(K(REG), F), U_(K(IMM), I)};
static const m_opdesc o_xgk[] = {D_(K(REG), I), U_(K(REG), F), U_(K(IMM), I)};
/* the def takes the register of the operand after it */
static const m_opdesc o_bsl[] = {{K(REG), M_DEF, F, M_P_NONE, 1}, U_(K(REG), F), U_(K(REG), F), U_(K(REG), F)};
static const m_opdesc o_insx[] = {{K(REG), M_DEF, F, M_P_NONE, 1}, U_(K(REG), F), U_(K(REG), I), U_(K(IMM), I)};
static const m_opdesc o_insv[] = {{K(REG), M_DEF, F, M_P_NONE, 1}, U_(K(REG), F), U_(K(REG), F), U_(K(IMM), I)};
static const m_opdesc o_fcmp[] = {U_(K(REG), F), U_(K(REG), F)};
#undef I
#undef F

/* ---- the table --------------------------------------------------------------------------- */

typedef enum { AX_MOV, AX_MOVI, AX_LEA, AX_LDS, AX_EXT, AX_ARITH, AX_LOGIC, AX_REGS, AX_MULL, AX_SHIFT, AX_COND, AX_PUSH,
               AX_POP, AX_FMOV, AX_FGPR, AX_FCVT, AX_BCC, AX_ONE, AX_BARE,
               AX_VEC, AX_TBL, AX_DUP, AX_DUPV, AX_UMOV, AX_LANE, AX_INS,
               AX_ACQREL, AX_RMW, AX_CAS, AX_STZ, AX_SHIFTED, AX_FIELD } a_text;

#define W1 (1u << 0)
#define W2 (1u << 1)
#define W4 (1u << 2)
#define W8 (1u << 3)
#define W16 (1u << 4)
#define F_ALL (A_FN | A_FZ | A_FC | A_FV)
/* x0 - x17, x30 and every v register lowend uses (v8 - v15 are reserved) */
#define A_CALLER_SAVED (0x3ffffull | (1ull << A_X30) | (0xffull << A_V0) | (0xffffull << A_V16))
#define A_LOOP ((1ull << A_X16) | (1ull << A_X17)) /* what an atomic loop works in */
/* Rows without operands: o_none is of another type, so the table can tell it apart. */
typedef struct { char unused; } no_ops;
static const no_ops o_none[1];
#define NOPS_(ops) ((uint8_t)_Generic(&(ops), const no_ops(*)[1]: 0u, default: sizeof(ops) / sizeof((ops)[0])))
#define OPS_(ops) _Generic(&(ops), const no_ops(*)[1]: (const m_opdesc *)nullptr, default: (ops))
/* a reader without a condition code reads the carry */
#define FREADS_(iflags, fx) (((fx) == M_FL_READS || (fx) == M_FL_READS_WRITES) && !((iflags) & M_IF_CC) ? A_FC : 0)

#define A_OP(id, mn, text, srcw, widths, iflags, flagfx, fdefs, ops, clob)                  \
    {mn, NOPS_(ops), widths, iflags, flagfx, fdefs, FREADS_(iflags, flagfx), OPS_(ops), clob},
static const m_instdesc insts[] = {
#include "t_a64_ops.inc"
};
#undef A_OP

typedef struct {
    uint8_t text; /* a_text */
    uint8_t srcw;
} a_row;
#define A_OP(id, mn, text, srcw, ...) {text, srcw},
static const a_row rows[] = {
#include "t_a64_ops.inc"
};
#undef A_OP

static const m_target target = {"aarch64", A_NPREGS, pregs, sizeof insts / sizeof insts[0], insts, A_NCC, ccnames, ccreads, 1, A_CC_EQ};

const m_target *t_a64_target(void) { return &target; }

/* ---- immediates -------------------------------------------------------------------------- */

bool t_a64_arith_imm(uint64_t v) { return v < 4096 || ((v & 4095) == 0 && v < (4096ull << 12)); }

bool t_a64_logic_imm(uint64_t v, unsigned w) {
    if (w == 4) {
        v &= 0xffffffffu;
        v |= v << 32;
    }
    if (v == 0 || v == ~0ull) return false;
    unsigned e = 64; /* the smallest element it repeats */
    while (e > 2) {
        unsigned h = e / 2;
        uint64_t m = (1ull << h) - 1;
        if ((v & m) != ((v >> h) & m)) break;
        e = h;
    }
    uint64_t m = e == 64 ? ~0ull : (1ull << e) - 1, x = v & m;
    /* one run of ones, turned round: exactly one place where a 1 follows a 0 */
    uint64_t turned = ((x << 1) | (x >> (e - 1))) & m, starts = x & ~turned;
    return (starts & (starts - 1)) == 0;
}

bool t_a64_reach(int64_t d, unsigned size) {
    return (d >= -256 && d < 256) || (d >= 0 && d % size == 0 && d / size < 4096);
}

unsigned t_a64_mem_size(const m_inst *in) {
    if (!m_desc(&target, in->op)) return 0;
    const a_row *r = &rows[in->op - M_OP_TARGET];
    return r->text == AX_LDS ? r->srcw : r->text == AX_MOV || r->text == AX_FMOV || r->text == AX_STZ ? in->width : 0;
}

/* ---- text -------------------------------------------------------------------------------- */

/* Whether the name is a register's to an assembler, which reads capitals alike. */
static bool reg_name(const char *s, uint32_t n) {
    char b[5] = {0};
    if (n < 2 || n > 4) return false;
    for (uint32_t k = 0; k < n; k++) b[k] = s[k] >= 'A' && s[k] <= 'Z' ? (char)(s[k] + 32) : s[k];
    static const char *const named[] = {"sp", "wsp", "fp", "lr", "ip0", "ip1", "xzr", "wzr"};
    for (size_t k = 0; k < sizeof named / sizeof named[0]; k++) {
        const char *p = named[k];
        uint32_t i = 0;
        while (i < n && p[i] == b[i]) i++;
        if (i == n && !p[n]) return true;
    }
    bool file = false;
    for (const char *p = "xwvqdshbzp"; *p; p++) file |= b[0] == *p;
    for (uint32_t k = 1; k < n; k++) file &= b[k] >= '0' && b[k] <= '9';
    return file;
}

void t_a64_put_sym(g_sink *o, const char *name, uint32_t len) {
    if (!reg_name(name, len)) {
        t_put_sym(o, name, len);
        return;
    }
    g_put(o, "\"");
    g_putn(o, name, len);
    g_put(o, "\"");
}

typedef struct {
    const m_mod *m;
    const m_func *f;
    const m_instdesc *d;
    uint32_t fidx;
    g_sink *o;
    bool bad;
} tw;

static void put_reg(tw *w, uint32_t r, unsigned width) {
    if (r == A_SP) {
        g_put(w->o, width == 8 ? "sp" : "wsp");
    } else if (r < A_SP) {
        g_put(w->o, width == 8 ? "x" : "w");
        g_put_u64(w->o, r);
    } else if (r < A_NPREGS) {
        g_put(w->o, width == 4 ? "s" : width == 8 ? "d" : "q");
        g_put_u64(w->o, r - A_V0);
    } else {
        w->bad = true;
    }
}

static const m_opnd *op_at(tw *w, const m_inst *in, uint32_t k) {
    if (k < in->nops) return m_func_opnd(w->f, in->ops + k);
    w->bad = true;
    return nullptr;
}

/* Operand k, a register of the class its position names, at the given width. */
static void reg(tw *w, const m_inst *in, uint32_t k, unsigned width) {
    const m_opnd *x = op_at(w, in, k);
    if (!x) return;
    bool want_int = k >= w->d->nops || w->d->ops[k].cls == M_RC_INT;
    if (x->kind != M_OK_REG || !x->phys || want_int != (x->reg <= A_SP)) w->bad = true;
    else put_reg(w, x->reg, width);
}

static void comma(tw *w) { g_put(w->o, ", "); }
static void name(tw *w, const char *s) {
    g_put(w->o, s);
    g_put(w->o, " ");
}

static void imm(tw *w, int64_t v) {
    g_put(w->o, "#");
    g_put_i64(w->o, v);
}

static void sym(tw *w, uint32_t s) {
    const m_sym *ms = s < w->m->syms.len ? m_mod_symbol(w->m, s) : nullptr;
    if (!ms || (!t_sym_ok(ms->name, ms->len) && !ms->local)) {
        w->bad = true;
        return;
    }
    if (ms->local) g_putn(w->o, ms->name, ms->len); /* lowend's own: .L... */
    else t_a64_put_sym(w->o, ms->name, ms->len);
}

/* The memory reference at operand k, its registers physical; null and bad otherwise. */
static const m_mem *mem_at(tw *w, const m_inst *in, uint32_t k) {
    const m_opnd *o = op_at(w, in, k);
    if (!o || o->kind != M_OK_MEM || o->reg >= w->f->mems.len) return w->bad = true, nullptr;
    const m_mem *x = m_func_mem(w->f, o->reg);
    if (x->slot != M_NONE || (x->base != M_NONE && (!x->base_phys || x->base > A_SP)) ||
        (x->index != M_NONE && (!x->index_phys || x->index >= A_SP)))
        return w->bad = true, nullptr;
    return x;
}

static unsigned log2u(unsigned v) {
    unsigned k = 0;
    while (v > 1) v >>= 1, k++;
    return k;
}

#define NO_REG 0xffffu /* a store of zero */

/* A load or store of size bytes: op ("ldr", "str", "ldrsw", ...), register k at width rw, the
 * memory operand mk. Its unscaled form has the name with u: ldur, stur, ldursw. */
static void ldst(tw *w, const m_inst *in, const char *op, const char *tail, uint32_t k, unsigned rw, uint32_t mk, unsigned size) {
    const m_mem *x = mem_at(w, in, mk);
    if (!x) return;
    bool scaled = x->disp >= 0 && (unsigned)x->disp % size == 0 && (unsigned)x->disp / size < 4096;
    if (x->base == M_NONE || x->sym != M_NONE || (x->index != M_NONE && (x->disp || (x->scale != 1 && x->scale != size))) ||
        (x->index == M_NONE && !t_a64_reach(x->disp, size))) {
        w->bad = true;
        return;
    }
    g_putn(w->o, op, 2);
    g_put(w->o, x->index == M_NONE && !scaled ? "ur" : "r");
    g_put(w->o, tail);
    g_put(w->o, " ");
    if (k == NO_REG) g_put(w->o, rw == 8 ? "xzr" : "wzr");
    else reg(w, in, k, rw);
    g_put(w->o, ", [");
    put_reg(w, x->base, 8);
    if (x->index != M_NONE) {
        comma(w);
        put_reg(w, x->index, 8);
        if (x->scale != 1) {
            g_put(w->o, ", lsl ");
            imm(w, log2u(x->scale));
        }
    } else if (x->disp) {
        comma(w);
        imm(w, x->disp);
    }
    g_put(w->o, "]");
}

/* mov or fmov: register to register, load, store. */
static void move(tw *w, const m_inst *in, unsigned wd) {
    const m_opnd *d = op_at(w, in, 0), *s = op_at(w, in, 1);
    if (!d || !s) return;
    bool fl = w->d->ops[0].cls == M_RC_FLOAT;
    const char *tail = fl ? "" : wd == 1 ? "b" : wd == 2 ? "h" : "";
    unsigned rw = fl || wd == 8 ? wd : 4;
    if (d->kind == M_OK_MEM) {
        ldst(w, in, "str", tail, 1, rw, 0, wd);
    } else if (s->kind == M_OK_MEM) {
        ldst(w, in, "ldr", tail, 0, rw, 1, wd);
    } else if (wd == 16) {
        if (d->kind != M_OK_REG || s->kind != M_OK_REG || !d->phys || !s->phys || d->reg < A_V0 || s->reg < A_V0) {
            w->bad = true;
            return;
        }
        g_put(w->o, "mov v");
        g_put_u64(w->o, d->reg - A_V0);
        g_put(w->o, ".16b, v");
        g_put_u64(w->o, s->reg - A_V0);
        g_put(w->o, ".16b");
    } else {
        name(w, w->d->name);
        reg(w, in, 0, rw);
        comma(w);
        reg(w, in, 1, rw);
    }
}

/* Any constant into register operand 0: movz or movn, whichever leaves fewer movk. */
static void constant(tw *w, const m_inst *in, unsigned wd) {
    const m_opnd *o = op_at(w, in, 1);
    if (!o || o->kind != M_OK_IMM) {
        w->bad = true;
        return;
    }
    unsigned parts = wd / 2, zeros = 0, ones = 0;
    uint64_t v = wd == 4 ? (uint32_t)o->imm : (uint64_t)o->imm;
    for (unsigned k = 0; k < parts; k++) {
        unsigned p = (v >> (16 * k)) & 0xffff;
        zeros += p == 0;
        ones += p == 0xffff;
    }
    bool neg = ones > zeros, first = true;
    unsigned fill = neg ? 0xffff : 0;
    for (unsigned k = 0; k < parts; k++) {
        unsigned p = (v >> (16 * k)) & 0xffff;
        if (p == fill && (zeros < parts && ones < parts)) continue;
        if (!first) g_put(w->o, "\n\t");
        name(w, !first ? "movk" : neg ? "movn" : "movz");
        reg(w, in, 0, wd);
        comma(w);
        imm(w, first && neg ? 0xffff ^ p : p);
        if (k) {
            g_put(w->o, ", lsl ");
            imm(w, 16 * k);
        }
        first = false;
        if (zeros == parts || ones == parts) break; /* 0 or -1: one instruction */
    }
}

static void lea(tw *w, const m_inst *in) {
    const m_mem *x = mem_at(w, in, 1);
    if (!x) return;
    if (x->sym != M_NONE) {
        bool ext = x->sym < w->m->syms.len && m_mod_symbol(w->m, x->sym)->kind == M_SK_EXTERN;
        if (x->base != M_NONE || x->index != M_NONE || (ext && x->disp)) {
            w->bad = true;
            return;
        }
        for (int half = 0; half < 2; half++) {
            name(w, half == 0 ? "adrp" : ext ? "ldr" : "add");
            reg(w, in, 0, 8);
            comma(w);
            if (half) {
                if (ext) g_put(w->o, "[");
                reg(w, in, 0, 8);
                comma(w);
            }
            if (ext) g_put(w->o, half ? ":got_lo12:" : ":got:");
            else if (half) g_put(w->o, ":lo12:");
            sym(w, x->sym);
            if (x->disp > 0) g_put(w->o, "+");
            if (x->disp) g_put_i64(w->o, x->disp);
            if (half && ext) g_put(w->o, "]");
            if (!half) g_put(w->o, "\n\t");
        }
        return;
    }
    bool minus = x->disp < 0;
    uint64_t mag = minus ? 0 - (uint64_t)(int64_t)x->disp : (uint64_t)x->disp;
    if (x->base == M_NONE || (x->index != M_NONE && x->disp) || !t_a64_arith_imm(mag) ||
        (x->index != M_NONE && x->scale != 1 && x->base == A_SP)) {
        w->bad = true;
        return;
    }
    name(w, minus ? "sub" : "add");
    reg(w, in, 0, 8);
    comma(w);
    put_reg(w, x->base, 8);
    comma(w);
    if (x->index == M_NONE) {
        imm(w, (int64_t)mag);
        return;
    }
    put_reg(w, x->index, 8);
    if (x->scale != 1) {
        g_put(w->o, ", lsl ");
        imm(w, log2u(x->scale));
    }
}

/* The table's operands, registers at width wd, an immediate one last. */
static void list(tw *w, const m_inst *in, unsigned wd, bool (*holds)(uint64_t v, unsigned w)) {
    for (uint32_t k = 0; k < w->d->nops; k++) {
        if (k) comma(w);
        const m_opnd *o = op_at(w, in, k);
        if (o && o->kind == M_OK_IMM) {
            uint64_t v = wd == 4 ? (uint32_t)o->imm : (uint64_t)o->imm;
            if (!holds || !holds(v, wd)) w->bad = true;
            imm(w, (int64_t)v);
        } else {
            reg(w, in, k, wd);
        }
    }
}

/* Operand k as a whole vector of elements of n bytes (v1.8h), or its lane i (v1.h[3]). */
static void vreg(tw *w, const m_inst *in, uint32_t k, unsigned n, bool whole, int64_t i) {
    const m_opnd *x = op_at(w, in, k);
    if (!x) return;
    if (x->kind != M_OK_REG || !x->phys || x->reg < A_V0 || x->reg >= A_NPREGS || (!whole && (i < 0 || i >= 16 / n))) {
        w->bad = true;
        return;
    }
    g_put(w->o, "v");
    g_put_u64(w->o, x->reg - A_V0);
    g_put(w->o, ".");
    if (whole) g_put_u64(w->o, 16 / n);
    g_put(w->o, n == 1 ? "b" : n == 2 ? "h" : n == 4 ? "s" : "d");
    if (whole) return;
    g_put(w->o, "[");
    g_put_i64(w->o, i);
    g_put(w->o, "]");
}

/* An instruction on lanes of n bytes. */
static void vector(tw *w, const m_inst *in, unsigned text, unsigned n) {
    const m_opdesc *d = w->d->ops;
    bool tied = d[0].reuse != M_P_NONE;
    const m_opnd *a = op_at(w, in, 0), *b = tied ? op_at(w, in, 1) : a, *k = op_at(w, in, w->d->nops - 1);
    if (!a || !b || !k) return;
    if (tied && (b->kind != M_OK_REG || a->kind != M_OK_REG || a->reg != b->reg)) w->bad = true;
    int64_t lane = 0;
    if (d[w->d->nops - 1].kinds == K(IMM)) {
        if (k->kind != M_OK_IMM) w->bad = true;
        else lane = k->imm;
    }
    unsigned gw = n == 8 ? 8 : 4;
    name(w, w->d->name);
    switch (text) {
    case AX_VEC:
    case AX_TBL:
        for (uint32_t i = 0; i < w->d->nops; i++) {
            if (i == 1 && tied) continue;
            if (i) comma(w);
            if (text == AX_TBL && i == 1) g_put(w->o, "{");
            vreg(w, in, i, n, true, 0);
            if (text == AX_TBL && i == 1) g_put(w->o, "}");
        }
        break;
    case AX_DUP: vreg(w, in, 0, n, true, 0), comma(w), reg(w, in, 1, gw); break;
    case AX_DUPV: vreg(w, in, 0, n, true, 0), comma(w), vreg(w, in, 1, n, false, lane); break;
    case AX_UMOV: reg(w, in, 0, gw), comma(w), vreg(w, in, 1, n, false, lane); break;
    case AX_LANE: reg(w, in, 0, n), comma(w), vreg(w, in, 1, n, false, lane); break;
    default: /* AX_INS */
        vreg(w, in, 0, n, false, lane), comma(w);
        if (d[2].cls == M_RC_INT) reg(w, in, 2, gw);
        else vreg(w, in, 2, n, false, 0);
        break;
    }
}

/* [xN], operand k. */
static void at_reg(tw *w, const m_inst *in, uint32_t k) {
    g_put(w->o, "["), reg(w, in, k, 8), g_put(w->o, "]");
}

/* The next line of an instruction that takes several, begun with a mnemonic for wd bytes. */
static void line(tw *w, const char *s, unsigned wd) {
    g_put(w->o, "\n\t");
    g_put(w->o, s);
    g_put(w->o, wd == 1 ? "b " : wd == 2 ? "h " : " ");
}

/* A read-modify-write or a compare-and-swap of wd bytes. */
static void atomic_loop(tw *w, const m_inst *in, bool cas, unsigned wd) {
    uint32_t n = cas ? 4 : 3;
    const m_opnd *old = op_at(w, in, 0), *ord = op_at(w, in, n);
    if (!old || !ord || ord->kind != M_OK_IMM || ord->imm < 0 || ord->imm > 3) {
        w->bad = true;
        return;
    }
    for (uint32_t k = 0; k < n; k++) {
        const m_opnd *x = op_at(w, in, k);
        if (x->kind != M_OK_REG || x->reg == A_X16 || x->reg == A_X17 || (k && x->reg == old->reg)) w->bad = true;
    }
    unsigned rw = wd == 8 ? 8 : 4;
    bool swp = !cas && in->op == T_A64_RMW_XCHG;
    g_put(w->o, ord->imm & 1 ? "ldaxr" : "ldxr");
    g_put(w->o, wd == 1 ? "b " : wd == 2 ? "h " : " ");
    reg(w, in, 0, rw), comma(w), at_reg(w, in, 1);
    if (cas) {
        line(w, "cmp", 8), reg(w, in, 0, rw), comma(w), reg(w, in, 2, rw);
        g_put(w->o, "\n\tb.ne .+12"); /* past the loop */
    } else if (!swp) {
        line(w, w->d->name, 8), put_reg(w, A_X16, rw), comma(w), reg(w, in, 0, rw), comma(w), reg(w, in, 2, rw);
    }
    line(w, ord->imm & 2 ? "stlxr" : "stxr", wd), put_reg(w, A_X17, 4), comma(w);
    if (cas || swp) reg(w, in, cas ? 3 : 2, rw);
    else put_reg(w, A_X16, rw);
    comma(w), at_reg(w, in, 1);
    line(w, "cbnz", 8), put_reg(w, A_X17, 4);
    g_put(w->o, cas ? ", .-16" : swp ? ", .-8" : ", .-12");
}

static bool holds_arith(uint64_t v, unsigned w) { return (void)w, t_a64_arith_imm(v); }
static bool holds_shift(uint64_t v, unsigned w) { return v < 8 * w; }

g_err t_a64_inst_text(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *in, g_sink *o) {
    if (m == nullptr || f == nullptr || in == nullptr || o == nullptr) return G_ERR_INVALID_ARG;
    const m_instdesc *d = m_desc(&target, in->op);
    if (d == nullptr || in->nops > f->opnds.len || in->ops > f->opnds.len - in->nops) return G_ERR_INVALID_ARG;
    const a_row *r = &rows[in->op - M_OP_TARGET];
    tw w = {m, f, d, fidx, o, false};
    unsigned wd = in->width ? in->width : 8;
    switch ((a_text)r->text) {
    case AX_MOV:
    case AX_FMOV: move(&w, in, wd); break;
    case AX_MOVI: constant(&w, in, wd); break;
    case AX_LEA: lea(&w, in); break;
    case AX_LDS: ldst(&w, in, "ldr", d->name + 3, 0, wd, 1, r->srcw); break;
    case AX_EXT: /* sxtw x0, w1 */
    case AX_MULL: /* umull x0, w1, w2 */
        name(&w, d->name);
        for (uint32_t k = 0; k < d->nops; k++) {
            if (k) comma(&w);
            reg(&w, in, k, k ? 4 : wd);
        }
        break;
    case AX_ARITH: name(&w, d->name), list(&w, in, wd, holds_arith); break;
    case AX_LOGIC: name(&w, d->name), list(&w, in, wd, t_a64_logic_imm); break;
    case AX_SHIFT: name(&w, d->name), list(&w, in, wd, holds_shift); break;
    case AX_REGS: name(&w, d->name), list(&w, in, wd, nullptr); break;
    case AX_COND:
        name(&w, d->name), list(&w, in, wd, nullptr), comma(&w);
        g_put(o, in->cc < A_NCC ? ccnames[in->cc] : "?");
        break;
    case AX_PUSH: g_put(o, "stp x29, x30, [sp, #-16]!"); break;
    case AX_POP: g_put(o, "ldp x29, x30, [sp], #16"); break;
    case AX_FGPR: /* the float's width is the row's, or the integer's for fmov */
        name(&w, d->name);
        for (uint32_t k = 0; k < 2; k++) {
            if (k) comma(&w);
            reg(&w, in, k, d->ops[k].cls == M_RC_FLOAT && r->srcw ? r->srcw : wd);
        }
        break;
    case AX_FCVT: /* to width wd, from the other */
        name(&w, d->name), reg(&w, in, 0, wd), comma(&w), reg(&w, in, 1, wd == 4 ? 8 : 4);
        break;
    case AX_BCC:
        g_put(o, d->name);
        name(&w, in->cc < A_NCC ? ccnames[in->cc] : "?");
        [[fallthrough]];
    case AX_ONE: {
        if (r->text == AX_ONE) name(&w, d->name);
        const m_opnd *x = op_at(&w, in, 0);
        if (!x) break;
        if (x->kind == M_OK_BLOCK) t_label(o, fidx, x->reg);
        else if (x->kind == M_OK_SYM) sym(&w, x->reg);
        else reg(&w, in, 0, 8);
        break;
    }
    case AX_BARE: g_put(o, d->name); break;
    case AX_STZ: ldst(&w, in, "str", wd == 1 ? "b" : wd == 2 ? "h" : "", NO_REG, wd == 8 ? 8 : 4, 0, wd); break;
    case AX_SHIFTED: {
        const m_opnd *k = op_at(&w, in, 3);
        if (!k || k->kind != M_OK_IMM || !holds_shift((uint64_t)k->imm, wd)) {
            w.bad = true;
            break;
        }
        name(&w, d->name), reg(&w, in, 0, wd), comma(&w), reg(&w, in, 1, wd), comma(&w), reg(&w, in, 2, wd);
        g_put(o, ", lsl "), imm(&w, k->imm);
        break;
    }
    case AX_FIELD: {
        const m_opnd *lo = op_at(&w, in, 2), *n = op_at(&w, in, 3);
        if (!lo || !n || lo->kind != M_OK_IMM || n->kind != M_OK_IMM || lo->imm < 0 || n->imm < 1 || lo->imm >= 8 * wd || n->imm > 8 * wd - lo->imm) {
            w.bad = true;
            break;
        }
        name(&w, d->name), reg(&w, in, 0, wd), comma(&w), reg(&w, in, 1, wd), comma(&w), imm(&w, lo->imm), comma(&w), imm(&w, n->imm);
        break;
    }
    case AX_ACQREL:
        g_put(o, d->name);
        g_put(o, wd == 1 ? "b " : wd == 2 ? "h " : " ");
        reg(&w, in, 0, wd == 8 ? 8 : 4), comma(&w), at_reg(&w, in, 1);
        break;
    case AX_RMW: atomic_loop(&w, in, false, wd); break;
    case AX_CAS: atomic_loop(&w, in, true, wd); break;
    default: vector(&w, in, r->text, r->srcw); break;
    }
    if (d->flags & M_IF_CC && in->cc >= A_NCC) w.bad = true;
    return w.bad ? G_ERR_INVALID_ARG : g_sink_err(o);
}

/* A plain load or store with a base and a displacement alone. */
typedef struct {
    bool load, fl;
    uint32_t reg; /* NO_REG: a store of zero */
    uint32_t base;
    int64_t disp;
    unsigned size;
} access;

static bool access_of(const m_func *f, const m_inst *in, access *x) {
    unsigned op = in->op;
    if (op != T_A64_MOV && op != T_A64_FMOV && op != T_A64_STZ) return false;
    const m_opnd *d = m_func_opnd(f, in->ops), *s = op == T_A64_STZ ? nullptr : m_func_opnd(f, in->ops + 1);
    bool load = d->kind != M_OK_MEM;
    if (load && (!s || s->kind != M_OK_MEM)) return false;
    const m_opnd *r = load ? d : s, *mo = load ? s : d;
    const m_mem *mm = m_func_mem(f, mo->reg);
    if ((r && (r->kind != M_OK_REG || !r->phys)) || mm->base == M_NONE || !mm->base_phys || mm->index != M_NONE || mm->sym != M_NONE || mm->slot != M_NONE)
        return false;
    *x = (access){load, op == T_A64_FMOV, r ? r->reg : NO_REG, mm->base, mm->disp, in->width};
    return x->size >= 4;
}

static void put_access_reg(tw *w, const access *x) {
    if (x->reg == NO_REG) g_put(w->o, x->size == 8 ? "xzr" : "wzr");
    else put_reg(w, x->reg, x->size);
}

static bool two_accesses(tw *w, const m_inst *a, const m_inst *b) {
    access x, y;
    if (!access_of(w->f, a, &x) || !access_of(w->f, b, &y)) return false;
    if (x.load != y.load || x.fl != y.fl || x.size != y.size || x.base != y.base) return false;
    if (x.load && (x.reg == y.reg || x.reg == x.base)) return false; /* the second reads what the first changed */
    int64_t size = x.size;
    if (y.disp - x.disp != size && x.disp - y.disp != size) return false;
    const access *lo = x.disp < y.disp ? &x : &y, *hi = lo == &x ? &y : &x;
    if (lo->disp % size != 0 || lo->disp < -64 * size || lo->disp > 63 * size) return false;
    name(w, x.load ? "ldp" : "stp");
    put_access_reg(w, lo), comma(w), put_access_reg(w, hi);
    g_put(w->o, ", ["), put_reg(w, x.base, 8);
    if (lo->disp) comma(w), imm(w, lo->disp);
    g_put(w->o, "]");
    return true;
}

static bool test_and_branch(tw *w, const m_inst *a, const m_inst *b, bool near) {
    if (b->op != T_A64_BCC || (a->op != T_A64_CMP && a->op != T_A64_TST)) return false;
    const m_opnd *r = m_func_opnd(w->f, a->ops), *k = m_func_opnd(w->f, a->ops + 1), *to = m_func_opnd(w->f, b->ops);
    if (r->kind != M_OK_REG || !r->phys || k->kind != M_OK_IMM || to->kind != M_OK_BLOCK) return false;
    unsigned bits = 8 * a->width, bit, cc = b->cc;
    bool set; /* branch when it is not zero */
    if (a->op == T_A64_CMP) {
        if (k->imm != 0) return false;
        if (cc == A_CC_EQ || cc == A_CC_NE || cc == A_CC_HI || cc == A_CC_LS) { /* above 0: not 0 */
            name(w, cc == A_CC_NE || cc == A_CC_HI ? "cbnz" : "cbz");
            put_reg(w, r->reg, a->width), comma(w), t_label(w->o, w->fidx, to->reg);
            return true;
        }
        if (cc != A_CC_LT && cc != A_CC_GE && cc != A_CC_MI && cc != A_CC_PL) return false;
        bit = bits - 1;
        set = cc == A_CC_LT || cc == A_CC_MI;
    } else {
        uint64_t v = a->width == 4 ? (uint32_t)k->imm : (uint64_t)k->imm;
        if (v == 0 || (v & (v - 1)) != 0 || (cc != A_CC_EQ && cc != A_CC_NE)) return false;
        for (bit = 0; !(v >> bit & 1);) bit++;
        set = cc == A_CC_NE;
    }
    if (!near) return false;
    name(w, set ? "tbnz" : "tbz");
    put_reg(w, r->reg, bit < 32 ? 4 : 8), comma(w), imm(w, bit), comma(w), t_label(w->o, w->fidx, to->reg);
    return true;
}

g_err t_a64_pair_text(const m_mod *m, const m_func *f, uint32_t fidx, const m_inst *a, const m_inst *b, bool near, g_sink *o, bool *one) {
    if (m == nullptr || f == nullptr || a == nullptr || b == nullptr || o == nullptr || one == nullptr) return G_ERR_INVALID_ARG;
    tw w = {m, f, nullptr, fidx, o, false};
    *one = two_accesses(&w, a, b) || test_and_branch(&w, a, b, near);
    return w.bad ? G_ERR_INVALID_ARG : g_sink_err(o);
}
