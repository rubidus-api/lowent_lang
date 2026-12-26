/* m_check.c - the register allocation checker (see m_check.h). */
#include "m_check.h"

#include <stdarg.h>
#include <string.h>

#define MAX_REPORTS 50
#define TOP UINT32_MAX       /* a location of a block not reached yet */
#define UNK (UINT32_MAX - 1) /* a location holding nothing known */
#define K(kind) (1u << (kind))

#define M_NAME_CR_(id, s) #id,
#define M_TEXT_CR_(id, s) s,
static const char *const rule_names[] = {M_CRULES(M_NAME_CR_)};
static const char *const rule_texts[] = {M_CRULES(M_TEXT_CR_)};
#undef M_NAME_CR_
#undef M_TEXT_CR_

const char *m_crule_name(m_crule r) { return (unsigned)r < M_CR_COUNT ? rule_names[r] : "?"; }
const char *m_crule_text(m_crule r) { return (unsigned)r < M_CR_COUNT ? rule_texts[r] : "?"; }

typedef struct {
    bool ok;
    uint16_t op;
    uint8_t width;
    int64_t imm;
} kinfo;

typedef struct {
    const m_mod *m;
    const m_target *t;
    const m_func *f, *f2;
    const uint32_t *origin;
    const m_loc *param_loc;
    g_sink *diag;
    uint32_t broken;
    unsigned nerr;
    bool report; /* only the last pass reports what it finds */
    bool nomem;
    g_arena a;
    uint32_t nb, npregs, nlocs, flags_loc;
    uint32_t nv, vwords;
    uint64_t *wide;   /* the vregs of f that hold 16 bytes, a bitset */
    kinfo *kval;      /* by vreg of f: single-def immediate constant info */
    uint32_t *ploc;   /* by pool entry of f: a block parameter's location index, M_NONE */
    uint64_t *entry;  /* by block: nlocs * vwords bitsets at its entry */
    uint32_t *entry_fl; /* by block: flags vreg or UNK/TOP at its entry */
    bool *reached;
    uint64_t *cur, *tmp;
    uint32_t cur_fl, tmp_fl;
    uint32_t *nsucc, (*succ)[2];
    bool *passes; /* by block: its one successor takes values from its jump */
} ck;

static void bad(ck *c, m_crule rule, uint32_t block, uint32_t inst2, const char *fmt, ...) {
    if (!c->report) return;
    c->broken |= 1u << rule;
    if (c->nerr++ >= MAX_REPORTS || c->diag == nullptr) return;
    g_sink *d = c->diag;
    g_put(d, "@");
    g_put(d, c->f->sym < c->m->syms.len ? m_mod_symbol(c->m, c->f->sym)->name : "?");
    if (block != M_NONE) {
        g_put(d, ": b");
        g_put_u64(d, block);
        if (inst2 != M_NONE) {
            g_put(d, " i");
            g_put_u64(d, inst2);
            const m_instdesc *id = m_desc(c->t, m_func_inst(c->f2, inst2)->op);
            g_put(d, " '");
            g_put(d, id ? id->name : "args");
            g_put(d, "'");
        }
    }
    g_put(d, ": ");
    va_list ap;
    va_start(ap, fmt);
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            g_putn(d, p, 1);
            continue;
        }
        switch (*++p) {
        case 'u': g_put_u64(d, va_arg(ap, unsigned)); break;
        case 's': g_put(d, va_arg(ap, const char *)); break;
        default: g_putn(d, p, 1); break;
        }
    }
    va_end(ap);
    g_put(d, " [");
    g_put(d, m_crule_name(rule));
    g_put(d, "]\n");
    if (c->nerr == MAX_REPORTS) g_put(d, "too many errors; stopping the report\n");
}

static void *alloc(ck *c, size_t n, size_t size) {
    void *p = nullptr;
    if (c->nomem) return nullptr;
    if (n == 0) n = 1;
    if (n > G_ALLOC_LIMIT / size || g_arena_alloc(&c->a, n * size, 8, &p) != G_OK) {
        c->nomem = true;
        return nullptr;
    }
    return p;
}

static const m_opnd *op1(const ck *c, const m_inst *in, uint32_t k) { return m_func_opnd(c->f, in->ops + k); }
static const m_opnd *op2(const ck *c, const m_inst *in, uint32_t k) { return m_func_opnd(c->f2, in->ops + k); }

/* ---- locations ---------------------------------------------------------------------------- */

static bool is_spill(const ck *c, uint32_t slot) {
    return slot >= c->f->slots.len && slot < c->f2->slots.len && m_func_slot(c->f2, slot)->size >= 8;
}

/* The location index an operand of f2 names, or M_NONE: a preg, or a spill slot named whole. */
static uint32_t loc_of(const ck *c, const m_opnd *o) {
    if (o->kind == M_OK_REG && o->phys) return o->reg < c->npregs ? o->reg : M_NONE;
    if (o->kind == M_OK_MEM && o->reg < c->f2->mems.len) {
        const m_mem *mm = m_func_mem(c->f2, o->reg);
        if (mm->base == M_NONE && mm->index == M_NONE && mm->sym == M_NONE && mm->disp == 0 && mm->slot != M_NONE &&
            is_spill(c, mm->slot))
            return c->flags_loc + 1 + mm->slot;
    }
    return M_NONE;
}

/* The bytes vreg v of f needs of a spill slot. */
static unsigned vbytes(const ck *c, uint32_t v) { return v < c->nv && m_func_vreg(c->f, v)->width == 16 ? 16 : 8; }

static bool loc_is_reg(const ck *c, uint32_t l) { return l < c->npregs; }

/* Whether position k of instruction desc d takes a register (a spill slot may stand in for
 * one there). Operands past the table (a call's, a return's) are registers. */
static unsigned pos_kinds(const m_instdesc *d, uint32_t k) { return d && k < d->nops ? d->ops[k].kinds : K(M_OK_REG); }

/* ---- shape: f2 is f with locations, and some instructions inserted --------------------------- */

static bool same_mem(const ck *c, uint32_t b, uint32_t i2, const m_mem *x, const m_mem *y) {
    bool ok = x->scale == y->scale && x->disp == y->disp && x->sym == y->sym && x->slot == y->slot &&
              (x->base == M_NONE) == (y->base == M_NONE) && (x->index == M_NONE) == (y->index == M_NONE);
    if (ok && x->base != M_NONE) ok = y->base_phys && (!x->base_phys || y->base == x->base); /* a register, after */
    if (ok && x->index != M_NONE) ok = y->index_phys && (!x->index_phys || y->index == x->index);
    if (!ok) bad((ck *)c, M_CR_SHAPE, b, i2, "a memory reference differs from the original's");
    return ok;
}

static void shape_inst(ck *c, uint32_t b, uint32_t i, uint32_t i2) {
    const m_inst *in = m_func_inst(c->f, i), *in2 = m_func_inst(c->f2, i2);
    if (in->op != in2->op || in->width != in2->width || in->cc != in2->cc || in->nops != in2->nops) {
        bad(c, M_CR_SHAPE, b, i2, "the instruction differs from the original's");
        return;
    }
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = op1(c, in, k), *p = op2(c, in2, k);
        bool ok = true;
        switch (o->kind) {
        case M_OK_REG:
            if (o->phys) ok = p->kind == M_OK_REG && p->phys && p->reg == o->reg;
            else ok = (p->kind == M_OK_REG && p->phys) || p->kind == M_OK_MEM;
            break;
        case M_OK_FLAGS: ok = p->kind == M_OK_FLAGS && p->reg == o->reg; break;
        case M_OK_IMM: ok = p->kind == M_OK_IMM && p->imm == o->imm; break;
        case M_OK_SYM: ok = p->kind == M_OK_SYM && p->reg == o->reg; break;
        case M_OK_BLOCK: ok = p->kind == M_OK_BLOCK && p->reg == o->reg; break;
        case M_OK_MEM:
            ok = p->kind == M_OK_MEM && o->reg < c->f->mems.len && p->reg < c->f2->mems.len;
            if (ok && !same_mem(c, b, i2, m_func_mem(c->f, o->reg), m_func_mem(c->f2, p->reg))) return;
            break;
        default: ok = false; break;
        }
        if (!ok) bad(c, M_CR_SHAPE, b, i2, "operand %u is not the original's", k);
    }
}

static void shape(ck *c) {
    const m_func *f = c->f, *f2 = c->f2;
    if (f2->blocks.len != f->blocks.len || f2->entry != f->entry) {
        bad(c, M_CR_SHAPE, M_NONE, M_NONE, "the allocated function has other blocks than the original");
        return;
    }
    if (f2->slots.len < f->slots.len) bad(c, M_CR_SHAPE, M_NONE, M_NONE, "the allocated function lost slots");
    for (uint32_t s = 0; s < f->slots.len && s < f2->slots.len; s++)
        if (m_func_slot(f, s)->size != m_func_slot(f2, s)->size || m_func_slot(f, s)->align != m_func_slot(f2, s)->align)
            bad(c, M_CR_SHAPE, M_NONE, M_NONE, "slot %u differs from the original's", s);
    if (f2->vregs.len < f->vregs.len) bad(c, M_CR_SHAPE, M_NONE, M_NONE, "the allocated function lost the flags values");
    bool *seen = alloc(c, f->insts.len, sizeof *seen);
    if (c->nomem) return;
    for (uint32_t b = 0; b < c->nb; b++) {
        uint32_t want = m_func_block(f, b)->first;
        bool after_cond = false;
        for (uint32_t i2 = m_func_block(f2, b)->first; i2 != M_NONE; i2 = m_func_inst(f2, i2)->next) {
            uint32_t o = c->origin[i2];
            const m_instdesc *d = m_desc(c->t, m_func_inst(f2, i2)->op);
            if (o == M_NONE) {
                if (!d || (d->flags & (M_IF_TERM | M_IF_COND | M_IF_JUMP | M_IF_CALL | M_IF_RET)))
                    bad(c, M_CR_SHAPE, b, i2, "an inserted instruction branches, calls, returns or is not the target's");
                if (after_cond) /* it would run on one edge only, but count for both */
                    bad(c, M_CR_SHAPE, b, i2, "an instruction is inserted after a conditional branch");
                continue;
            }
            after_cond = d && (d->flags & M_IF_COND);
            if (o >= f->insts.len || o != want || seen[o]) {
                bad(c, M_CR_SHAPE, b, i2, "instruction %u of the original is out of place", o);
                continue;
            }
            seen[o] = true;
            shape_inst(c, b, o, i2);
            want = m_func_inst(f, o)->next;
        }
        if (want != M_NONE) bad(c, M_CR_SHAPE, b, M_NONE, "the block lost instructions of the original");
    }
    /* spill slots are named only whole, and only where a register could stand */
    for (uint32_t i2 = 0; i2 < f2->insts.len; i2++) {
        const m_inst *in2 = m_func_inst(f2, i2);
        const m_instdesc *d = m_desc(c->t, in2->op);
        for (uint32_t k = 0; k < in2->nops; k++) {
            const m_opnd *p = op2(c, in2, k);
            if (p->kind != M_OK_MEM || p->reg >= f2->mems.len) continue;
            const m_mem *mm = m_func_mem(f2, p->reg);
            if (mm->slot == M_NONE || mm->slot < f->slots.len) continue;
            if (loc_of(c, p) == M_NONE || !(pos_kinds(d, k) & K(M_OK_REG)))
                bad(c, M_CR_LOC, M_NONE, M_NONE,
                    "instruction %u names spill slot %u where it is no location (smaller than 8 bytes, not named whole, or where no register could stand)",
                    i2, mm->slot);
        }
    }
}

/* ---- block parameters ------------------------------------------------------------------------ */

static bool reg_fits(const ck *c, uint32_t p, uint32_t cls, bool fixed_here) {
    return p < c->npregs && c->t->pregs[p].cls == cls && (fixed_here || !(c->t->pregs[p].flags & M_PR_RESERVED));
}

static void params(ck *c) {
    const m_func *f = c->f;
    c->ploc = alloc(c, f->pool.len, sizeof *c->ploc);
    if (c->nomem) return;
    for (uint32_t k = 0; k < f->pool.len; k++) c->ploc[k] = M_NONE;
    for (uint32_t b = 0; b < c->nb; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t j = 0; j < bk->nparams; j++) {
            uint32_t at = bk->params + j, v = m_func_pool(f, at);
            m_loc l = c->param_loc[at];
            uint32_t cls = v < f->vregs.len ? m_func_vreg(f, v)->cls : M_RC_INT;
            uint32_t li = M_NONE;
            if (l.kind == M_LOC_REG && reg_fits(c, l.index, cls, false)) li = l.index;
            else if (l.kind == M_LOC_SLOT && is_spill(c, l.index) && m_func_slot(c->f2, l.index)->size >= vbytes(c, v)) li = c->flags_loc + 1 + l.index;
            if (li == M_NONE) {
                bad(c, M_CR_LOC, b, M_NONE, "parameter %u has no location of its own", j);
                continue;
            }
            for (uint32_t q = 0; q < j; q++)
                if (c->ploc[bk->params + q] == li) bad(c, M_CR_LOC, b, M_NONE, "parameters %u and %u share a location", q, j);
            c->ploc[at] = li;
        }
    }
}

/* ---- the dataflow -------------------------------------------------------------------------- */

static uint64_t *loc_ptr(const ck *c, uint64_t *st, uint32_t l) {
    return st + (size_t)l * c->vwords;
}

static bool loc_has(const ck *c, const uint64_t *st, uint32_t l, uint32_t v) {
    if (v >= c->nv) return false;
    return (st[(size_t)l * c->vwords + v / 64] >> (v % 64)) & 1ull;
}

static void loc_clear(const ck *c, uint64_t *st, uint32_t l) {
    memset(loc_ptr(c, st, l), 0, (size_t)c->vwords * sizeof(uint64_t));
}

static void loc_set(const ck *c, uint64_t *st, uint32_t l, uint32_t v) {
    if (v >= c->nv) return;
    st[(size_t)l * c->vwords + v / 64] |= 1ull << (v % 64);
}

/* A copy of `width` bytes: 8 do not carry a value of 16. */
static void loc_copy(const ck *c, uint64_t *st, uint32_t dst, uint32_t src, unsigned width) {
    if (dst != src) memcpy(loc_ptr(c, st, dst), loc_ptr(c, st, src), (size_t)c->vwords * sizeof(uint64_t));
    for (uint32_t w = 0; width < 16 && w < c->vwords; w++) loc_ptr(c, st, dst)[w] &= ~c->wide[w];
}

static void loc_swap(const ck *c, uint64_t *st, uint32_t a, uint32_t b) {
    if (a == b) return;
    uint64_t *pa = loc_ptr(c, st, a), *pb = loc_ptr(c, st, b);
    for (uint32_t w = 0; w < c->vwords; w++) {
        uint64_t t = pa[w];
        pa[w] = pb[w];
        pb[w] = t;
    }
}

static void clear_vreg_all(const ck *c, uint64_t *st, uint32_t v) {
    if (v >= c->nv) return;
    uint32_t wi = v / 64;
    uint64_t mask = ~(1ull << (v % 64));
    for (uint32_t x = 0; x < c->nlocs; x++) {
        if (x == c->flags_loc) continue;
        st[(size_t)x * c->vwords + wi] &= mask;
    }
}

static void build_kinfo(ck *c) {
    const m_func *f = c->f;
    c->kval = alloc(c, c->nv, sizeof *c->kval);
    uint32_t *defs = alloc(c, c->nv, sizeof *defs);
    uint32_t *def_i = alloc(c, c->nv, sizeof *def_i);
    if (c->nomem) return;
    memset(c->kval, 0, (size_t)c->nv * sizeof *c->kval);
    memset(defs, 0, (size_t)c->nv * sizeof *defs);
    for (uint32_t v = 0; v < c->nv; v++) def_i[v] = M_NONE;
    for (uint32_t b = 0; b < c->nb; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t j = 0; j < bk->nparams; j++) {
            uint32_t v = m_func_pool(f, bk->params + j);
            if (v < c->nv) defs[v]++;
        }
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = op1(c, in, k);
                if (o->kind == M_OK_REG && !o->phys && o->role == M_DEF && o->reg < c->nv) {
                    defs[o->reg]++;
                    def_i[o->reg] = i;
                }
            }
        }
    }
    for (uint32_t v = 0; v < c->nv; v++) {
        if (defs[v] != 1 || def_i[v] == M_NONE) continue;
        if (m_func_vreg(f, v)->cls == M_RC_FLAGS) continue;
        const m_inst *in = m_func_inst(f, def_i[v]);
        const m_instdesc *d = m_desc(c->t, in->op);
        if (!d || in->nops != 2) continue;
        if (d->flagfx != M_FL_NONE || d->clobbers != 0) continue;
        if (d->flags & (M_IF_TERM | M_IF_COND | M_IF_JUMP | M_IF_CALL | M_IF_RET)) continue;
        const m_opnd *o0 = op1(c, in, 0), *o1 = op1(c, in, 1);
        if (o0->kind == M_OK_REG && !o0->phys && o0->role == M_DEF && o0->reg == v && o1->kind == M_OK_IMM) {
            c->kval[v] = (kinfo){.ok = true, .op = in->op, .width = in->width, .imm = o1->imm};
        }
    }
}

static void def(ck *c, uint32_t v, uint32_t l) {
    clear_vreg_all(c, c->cur, v);
    if (l != M_NONE) {
        loc_clear(c, c->cur, l);
        loc_set(c, c->cur, l, v);
    }
}

static void read(ck *c, m_crule rule, uint32_t b, uint32_t i2, uint32_t v, uint32_t l, const char *what) {
    if (l == M_NONE) return; /* the location is reported already */
    bool ok = (l == c->flags_loc) ? (c->cur_fl == v) : loc_has(c, c->cur, l, v);
    if (!ok) bad(c, rule, b, i2, "%s v%u is not where it is read", what, v);
}

/* The location of operand k (a vreg of f), checking it against its constraint and class. */
static uint32_t place(ck *c, uint32_t b, uint32_t i2, const m_inst *in, const m_inst *in2, uint32_t k) {
    const m_opnd *o = op1(c, in, k), *p = op2(c, in2, k);
    const m_instdesc *d = m_desc(c->t, in->op);
    uint32_t l = loc_of(c, p);
    uint32_t cls = o->reg < c->f->vregs.len ? m_func_vreg(c->f, o->reg)->cls : M_RC_INT;
    bool fixed_here = o->cons == M_C_FIXED && p->kind == M_OK_REG && p->reg == o->fixed;
    if (l == M_NONE) {
        bad(c, M_CR_LOC, b, i2, "operand %u (v%u) has no location", k, o->reg);
        return M_NONE;
    }
    if (loc_is_reg(c, l) ? !reg_fits(c, l, cls, fixed_here) : !(pos_kinds(d, k) & K(M_OK_REG)))
        bad(c, M_CR_LOC, b, i2, "operand %u (v%u) is in a location not fit for it", k, o->reg);
    if (!loc_is_reg(c, l) && l > c->flags_loc && m_func_slot(c->f2, l - c->flags_loc - 1)->size < vbytes(c, o->reg))
        bad(c, M_CR_LOC, b, i2, "operand %u (v%u) is in a slot smaller than its value", k, o->reg);
    switch (o->cons) {
    case M_C_FIXED:
        if (l != o->fixed) bad(c, M_CR_CONS, b, i2, "operand %u is not in its fixed register", k);
        break;
    case M_C_REG:
        if (!loc_is_reg(c, l)) bad(c, M_CR_CONS, b, i2, "operand %u is not in a register", k);
        break;
    case M_C_STACK:
        if (loc_is_reg(c, l)) bad(c, M_CR_CONS, b, i2, "operand %u is not on the stack", k);
        break;
    case M_C_ANY:
        if (!loc_is_reg(c, l) && !(pos_kinds(d, k) & K(M_OK_MEM))) bad(c, M_CR_CONS, b, i2, "operand %u is in memory where the row takes none", k);
        break;
    case M_C_REUSE:
        if (o->reuse >= in->nops || loc_of(c, op2(c, in2, o->reuse)) != l)
            bad(c, M_CR_CONS, b, i2, "operand %u is not in the location of operand %u, which it reuses", k, o->reuse);
        break;
    default: break;
    }
    return l;
}

static void original(ck *c, uint32_t b, uint32_t i, uint32_t i2) {
    const m_inst *in = m_func_inst(c->f, i), *in2 = m_func_inst(c->f2, i2);
    const m_instdesc *d = m_desc(c->t, in->op);
    uint32_t loc[64];
    uint32_t n = in->nops < 64 ? in->nops : 64;
    if (in->nops > 64) bad(c, M_CR_SHAPE, b, i2, "the instruction has more operands than the checker follows");
    for (uint32_t k = 0; k < n; k++) {
        const m_opnd *o = op1(c, in, k);
        loc[k] = o->kind == M_OK_REG && !o->phys ? place(c, b, i2, in, in2, k) : M_NONE;
    }
    bool orig_copy = d && (d->flags & M_IF_MOVE) && (in->width == 8 || in->width == 16) && n == 2 &&
                     op1(c, in, 0)->kind == M_OK_REG && !op1(c, in, 0)->phys && op1(c, in, 0)->role == M_DEF &&
                     op1(c, in, 1)->kind == M_OK_REG && !op1(c, in, 1)->phys && op1(c, in, 1)->role == M_USE &&
                     !(op1(c, in, 0)->when == M_EARLY && op1(c, in, 1)->when == M_LATE) &&
                     loc[0] != M_NONE && loc[1] != M_NONE;
    bool flags_def = false;
    for (unsigned phase = 0; phase < 5; phase++) {
        if (phase == 3) { /* clobbers, and flags written with no value to show for it */
            uint64_t cl = d ? d->clobbers : 0;
            for (uint32_t p = 0; p < c->npregs; p++)
                if ((cl >> p) & 1) loc_clear(c, c->cur, p);
            for (uint32_t k = 0; k < n; k++) flags_def |= op1(c, in, k)->kind == M_OK_FLAGS && op1(c, in, k)->role == M_DEF;
            if (d && (d->flagfx == M_FL_CLOBBERS || ((d->flagfx == M_FL_WRITES || d->flagfx == M_FL_READS_WRITES) && !flags_def)))
                c->cur_fl = UNK;
            continue;
        }
        bool uses = phase == 0 || phase == 2, early = phase < 2;
        for (uint32_t k = 0; k < n; k++) {
            const m_opnd *o = op1(c, in, k), *p = op2(c, in2, k);
            if (o->kind == M_OK_MEM) {
                if (phase != 0 || o->reg >= c->f->mems.len || p->reg >= c->f2->mems.len) continue;
                const m_mem *x = m_func_mem(c->f, o->reg), *y = m_func_mem(c->f2, p->reg);
                if (x->base != M_NONE && !x->base_phys)
                    read(c, M_CR_VALUE, b, i2, x->base, reg_fits(c, y->base, M_RC_INT, false) ? y->base : M_NONE, "base");
                if (x->index != M_NONE && !x->index_phys)
                    read(c, M_CR_VALUE, b, i2, x->index, reg_fits(c, y->index, M_RC_INT, false) ? y->index : M_NONE, "index");
                if ((x->base != M_NONE && !x->base_phys && !reg_fits(c, y->base, M_RC_INT, false)) ||
                    (x->index != M_NONE && !x->index_phys && !reg_fits(c, y->index, M_RC_INT, false)))
                    bad(c, M_CR_LOC, b, i2, "operand %u addresses through a register not fit for it", k);
                continue;
            }
            if (o->kind == M_OK_BLOCK) {
                if (phase != 0 || o->nargs == 0 || o->reg >= c->nb) continue;
                const m_block *t = m_func_block(c->f, o->reg);
                for (uint32_t j = 0; j < o->nargs && j < t->nparams; j++)
                    read(c, M_CR_PARAM, b, i2, m_func_pool(c->f, o->args + j), c->ploc[t->params + j], "the value passed");
                continue;
            }
            if (o->kind != M_OK_REG && o->kind != M_OK_FLAGS) continue;
            if ((o->role == M_USE) != uses || (o->when == M_EARLY) != early) continue;
            if (o->kind == M_OK_FLAGS) {
                if (uses) read(c, M_CR_FLAGS, b, i2, o->reg, c->flags_loc, "flags");
                else c->cur_fl = o->reg;
            } else if (o->phys) {
                if (!uses && o->reg < c->npregs) loc_clear(c, c->cur, o->reg);
            } else if (uses) {
                read(c, M_CR_VALUE, b, i2, o->reg, loc[k], "the value");
            } else if (orig_copy && k == 0) {
                loc_copy(c, c->cur, loc[0], loc[1], in->width);
                clear_vreg_all(c, c->cur, o->reg);
                loc_set(c, c->cur, loc[0], o->reg);
            } else {
                def(c, o->reg, loc[k]);
            }
        }
    }
}

static void inserted(ck *c, uint32_t b, uint32_t i2) {
    const m_inst *in2 = m_func_inst(c->f2, i2);
    const m_instdesc *d = m_desc(c->t, in2->op);
    if (!d) return; /* reported by shape */
    uint32_t l[4] = {M_NONE, M_NONE, M_NONE, M_NONE};
    if (in2->nops > 4) bad(c, M_CR_SHAPE, b, i2, "an inserted instruction has more operands than the checker follows");
    for (uint32_t k = 0; k < in2->nops && k < 4; k++) l[k] = loc_of(c, op2(c, in2, k));
    /* an inserted instruction writes registers and spill slots only */
    for (uint32_t k = 0; k < in2->nops && k < d->nops; k++) {
        const m_opnd *p = op2(c, in2, k);
        if (d->ops[k].role == M_DEF && p->kind == M_OK_MEM && (k >= 4 || l[k] == M_NONE))
            bad(c, M_CR_LOC, b, i2, "an inserted instruction writes memory that is no spill slot");
    }
    /* each register of the class its position takes: a float move names no integer register */
    for (uint32_t k = 0; k < in2->nops && k < d->nops; k++) {
        const m_opnd *p = op2(c, in2, k);
        if (p->kind == M_OK_REG && p->phys && p->reg < c->npregs && c->t->pregs[p->reg].cls != d->ops[k].cls)
            bad(c, M_CR_LOC, b, i2, "an inserted instruction names a register of the wrong class at operand %u", k);
    }
    /* constant rematerialisation: an inserted imm-load into a physical register establishes all
     * single-def vregs whose sole defining instruction matches op, width, imm, and class. */
    if (in2->nops == 2 && op2(c, in2, 0)->kind == M_OK_REG && op2(c, in2, 0)->phys &&
        op2(c, in2, 1)->kind == M_OK_IMM && l[0] < c->npregs &&
        d->flagfx == M_FL_NONE && d->clobbers == 0 &&
        !(d->flags & (M_IF_TERM | M_IF_COND | M_IF_JUMP | M_IF_CALL | M_IF_RET))) {
        int64_t imm2 = op2(c, in2, 1)->imm;
        loc_clear(c, c->cur, l[0]);
        for (uint32_t v = 0; v < c->nv; v++) {
            const kinfo *ki = &c->kval[v];
            if (ki->ok && ki->op == in2->op && ki->width == in2->width && ki->imm == imm2 &&
                c->t->pregs[l[0]].cls == m_func_vreg(c->f, v)->cls)
                loc_set(c, c->cur, l[0], v);
        }
        return;
    }
    /* no spill slot is touched past its end */
    for (uint32_t k = 0; k < in2->nops && k < 4; k++)
        if (l[k] != M_NONE && l[k] > c->flags_loc && m_func_slot(c->f2, l[k] - c->flags_loc - 1)->size < in2->width)
            bad(c, M_CR_LOC, b, i2, "an inserted instruction of %u bytes at a smaller spill slot", (unsigned)in2->width);
    /* a copy only when whole: a narrower register move leaves or clears the upper bits */
    if ((d->flags & M_IF_MOVE) && in2->nops == 2 && (in2->width == 8 || in2->width == 16)) {
        if (l[0] != M_NONE) {
            if (l[1] != M_NONE) loc_copy(c, c->cur, l[0], l[1], in2->width);
            else loc_clear(c, c->cur, l[0]);
        }
    } else if ((d->flags & M_IF_SWAP) && in2->nops == 4 && in2->width == 8) {
        /* a swap only when it writes the two registers it reads (defs 0 and 1, uses 2 and 3) */
        if (l[2] != l[0] || l[3] != l[1]) bad(c, M_CR_CONS, b, i2, "an inserted swap writes other registers than it reads");
        if (l[0] != M_NONE && l[1] != M_NONE) {
            loc_swap(c, c->cur, l[0], l[1]);
        } else {
            if (l[0] != M_NONE) loc_clear(c, c->cur, l[0]);
            if (l[1] != M_NONE) loc_clear(c, c->cur, l[1]);
        }
    } else {
        for (uint32_t k = 0; k < in2->nops && k < d->nops && k < 4; k++)
            if (d->ops[k].role == M_DEF && l[k] != M_NONE) loc_clear(c, c->cur, l[k]);
    }
    for (uint32_t p = 0; p < c->npregs; p++)
        if ((d->clobbers >> p) & 1) loc_clear(c, c->cur, p);
    if (d->flagfx == M_FL_WRITES || d->flagfx == M_FL_CLOBBERS || d->flagfx == M_FL_READS_WRITES) c->cur_fl = UNK;
}

static bool run_block(ck *c, uint32_t b) {
    size_t row = (size_t)c->nlocs * c->vwords;
    memcpy(c->cur, c->entry + (size_t)b * row, row * sizeof(uint64_t));
    c->cur_fl = c->entry_fl[b];
    for (uint32_t i2 = m_func_block(c->f2, b)->first; i2 != M_NONE; i2 = m_func_inst(c->f2, i2)->next) {
        if (c->origin[i2] == M_NONE) inserted(c, b, i2);
        else original(c, b, c->origin[i2], i2);
    }
    bool changed = false;
    for (uint32_t s = 0; s < c->nsucc[b]; s++) {
        uint32_t t = c->succ[b][s];
        memcpy(c->tmp, c->cur, row * sizeof(uint64_t));
        c->tmp_fl = c->cur_fl;
        if (c->passes[b]) { /* the parameters take their values all at once, preserving aliases */
            const m_block *tb = m_func_block(c->f, t);
            for (uint32_t j = 0; j < tb->nparams; j++) {
                uint32_t v = m_func_pool(c->f, tb->params + j);
                clear_vreg_all(c, c->tmp, v);
            }
            for (uint32_t j = 0; j < tb->nparams; j++)
                if (c->ploc[tb->params + j] != M_NONE) loc_set(c, c->tmp, c->ploc[tb->params + j], m_func_pool(c->f, tb->params + j));
        }
        uint64_t *e = c->entry + (size_t)t * row;
        if (!c->reached[t]) {
            memcpy(e, c->tmp, row * sizeof(uint64_t));
            c->entry_fl[t] = c->tmp_fl;
            c->reached[t] = true;
            changed = true;
            continue;
        }
        for (size_t x = 0; x < row; x++) {
            uint64_t nw = e[x] & c->tmp[x];
            if (nw != e[x]) {
                e[x] = nw;
                changed = true;
            }
        }
        if (c->entry_fl[t] != c->tmp_fl && c->entry_fl[t] != UNK) {
            c->entry_fl[t] = UNK;
            changed = true;
        }
    }
    return changed;
}

static void successors(ck *c) {
    for (uint32_t b = 0; b < c->nb; b++) {
        const m_block *bk = m_func_block(c->f, b);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(c->f, i)->next) {
            const m_inst *in = m_func_inst(c->f, i);
            const m_instdesc *d = m_desc(c->t, in->op);
            if (!d || !(d->flags & (M_IF_COND | M_IF_JUMP))) continue;
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = op1(c, in, k);
                if (o->kind != M_OK_BLOCK || o->reg >= c->nb || c->nsucc[b] == 2) continue;
                c->succ[b][c->nsucc[b]++] = o->reg;
                if (o->nargs) c->passes[b] = true;
            }
        }
        if (c->nsucc[b] != 1) c->passes[b] = false;
    }
}

g_err m_check(const m_mod *m, const m_func *f, const m_func *f2, const uint32_t *origin, const m_loc *param_loc, g_sink *diag,
              uint32_t *broken) {
    if (broken) *broken = 0;
    if (m == nullptr || f == nullptr || f2 == nullptr || origin == nullptr || param_loc == nullptr || m->target == nullptr)
        return G_ERR_INVALID_ARG;
    ck c = {.m = m, .t = m->target, .f = f, .f2 = f2, .origin = origin, .param_loc = param_loc, .diag = diag, .report = true};
    g_arena_init(&c.a, 0);
    c.nb = f->blocks.len;
    c.npregs = c.t->npregs;
    c.flags_loc = c.npregs;
    c.nlocs = c.npregs + 1 + f2->slots.len;
    c.nv = f->vregs.len;
    c.vwords = c.nv ? (c.nv + 63) / 64 : 1;
    shape(&c);
    if (!c.nomem && c.broken == 0) params(&c);
    if (!c.nomem && c.broken == 0) {
        build_kinfo(&c);
        size_t row = (size_t)c.nlocs * c.vwords;
        c.entry = alloc(&c, (size_t)c.nb * row, sizeof *c.entry);
        c.entry_fl = alloc(&c, c.nb, sizeof *c.entry_fl);
        c.reached = alloc(&c, c.nb, sizeof *c.reached);
        c.cur = alloc(&c, row, sizeof *c.cur);
        c.tmp = alloc(&c, row, sizeof *c.tmp);
        c.nsucc = alloc(&c, c.nb, sizeof *c.nsucc);
        c.succ = alloc(&c, c.nb, sizeof *c.succ);
        c.passes = alloc(&c, c.nb, sizeof *c.passes);
        c.wide = alloc(&c, c.vwords, sizeof *c.wide);
        for (uint32_t v = 0; !c.nomem && v < c.vwords; v++) c.wide[v] = 0;
        for (uint32_t v = 0; !c.nomem && v < c.nv; v++)
            if (vbytes(&c, v) == 16) c.wide[v / 64] |= 1ull << (v % 64);
    }
    if (!c.nomem && c.broken == 0) {
        size_t row = (size_t)c.nlocs * c.vwords;
        successors(&c);
        memset(c.entry, 0, (size_t)c.nb * row * sizeof(uint64_t));
        for (uint32_t b = 0; b < c.nb; b++) c.entry_fl[b] = TOP;
        c.entry_fl[f->entry] = UNK;
        c.reached[f->entry] = true;
        c.report = false;
        for (bool changed = true; changed;) {
            changed = false;
            for (uint32_t b = 0; b < c.nb; b++)
                if (c.reached[b] && run_block(&c, b)) changed = true;
        }
        c.report = true; /* the fixed point: one pass that reports */
        for (uint32_t b = 0; b < c.nb; b++)
            if (c.reached[b]) (void)run_block(&c, b);
    }
    bool nomem = c.nomem;
    g_arena_free(&c.a);
    if (broken) *broken = c.broken;
    if (nomem) return G_ERR_NOMEM;
    return c.broken ? G_ERR_VERIFY : G_OK;
}
