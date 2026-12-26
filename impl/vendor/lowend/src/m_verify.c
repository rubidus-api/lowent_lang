/* m_verify.c - the M-IR verifier (rules in m_ir.h, M_VRULES).
 *
 * Reports read `@f: bB.I 'name': reason`, B the block and I the instruction's place in it
 * (from 0), or `@f: bB: reason` for a block. Every index is range-checked before use, so a
 * broken function is reported, never followed off its arrays.
 */
#include "m_ir.h"

#include <stdalign.h>
#include <stdarg.h>
#include <string.h>

#define M_VERIFY_MAX_REPORTS 50u

typedef struct {
    uint32_t block, pos; /* where an instruction stands; block M_NONE when in none */
} place;

typedef struct {
    const m_mod *m;
    const m_func *f;
    const m_target *t;
    bool alloc;
    g_sink *diag;
    unsigned nerr;
    m_vrule first;
    g_arena a;
    bool nomem;
    place *at;          /* per instruction */
    uint32_t *nsucc;    /* per block: its successors, at most 2 */
    uint32_t (*succ)[2];
    bool *reached;      /* per block */
} vf;

const char *m_vrule_name(m_vrule r) {
#define M_NAME_(id, s) #id,
    static const char *const names[] = {M_VRULES(M_NAME_)};
#undef M_NAME_
    return r < M_VR_COUNT ? names[r] : "?";
}

const char *m_vrule_text(m_vrule r) {
#define M_TEXT_(id, s) s,
    static const char *const texts[] = {M_VRULES(M_TEXT_)};
#undef M_TEXT_
    return r < M_VR_COUNT ? texts[r] : "?";
}

static const char *op_name(const vf *v, unsigned op) {
    if (op == M_OP_ARGS) return "args";
    if (op == M_OP_CFI) return "cfi";
    const m_instdesc *d = m_desc(v->t, op);
    return d ? d->name : "?";
}

/* bad(v, rule, block, inst, fmt, ...): %u unsigned, %s string. inst M_NONE for a block, block
 * M_NONE for the function. */
static void bad(vf *v, m_vrule rule, uint32_t block, uint32_t inst, const char *fmt, ...) {
#ifdef M_VERIFY_OFF
    if (rule == M_VERIFY_OFF) return;
#endif
    if (v->nerr++ == 0) v->first = rule;
    if (v->diag == nullptr || v->nerr > M_VERIFY_MAX_REPORTS) return;
    g_sink *d = v->diag;
    g_put(d, "@");
    g_put(d, v->f->sym < v->m->syms.len ? m_mod_symbol(v->m, v->f->sym)->name : "?");
    if (block != M_NONE) {
        g_put(d, ": b");
        g_put_u64(d, block);
        if (inst != M_NONE) {
            g_put(d, ".");
            g_put_u64(d, v->at[inst].pos);
            g_put(d, " '");
            g_put(d, op_name(v, m_func_inst(v->f, inst)->op));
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
    g_put(d, m_vrule_name(rule));
    g_put(d, "]\n");
    if (v->nerr == M_VERIFY_MAX_REPORTS) g_put(d, "too many errors; stopping the report\n");
}

static void *alloc(vf *v, size_t n, size_t size, size_t align) {
    if (v->nomem) return nullptr;
    void *p = nullptr;
    if (n == 0) n = 1;
    if (n > G_ALLOC_LIMIT / size || g_arena_alloc(&v->a, n * size, align, &p) != G_OK) {
        v->nomem = true;
        return nullptr;
    }
    return p;
}

static const char *cls_name(unsigned c) {
    return c == M_RC_INT ? "int" : c == M_RC_FLOAT ? "float" : c == M_RC_FLAGS ? "flags" : "?";
}

/* The class of a register operand, or M_RC_COUNT when it names nothing. */
static unsigned reg_cls(const vf *v, uint32_t r, bool phys) {
    if (phys) return r < v->t->npregs ? v->t->pregs[r].cls : M_RC_COUNT;
    return r < v->f->vregs.len ? m_func_vreg(v->f, r)->cls : M_RC_COUNT;
}

/* ---- structure: which block holds each instruction ------------------------------------ */

static bool structure(vf *v) {
    const m_func *f = v->f;
    for (uint32_t i = 0; i < f->insts.len; i++) v->at[i] = (place){M_NONE, 0};
    bool ok = true;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
        const m_block *bk = m_func_block(f, b);
        uint32_t n = 0, last = M_NONE;
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            if (i >= f->insts.len) {
                bad(v, M_VR_TERM, b, M_NONE, "its instructions run to number %u, past the function", i);
                ok = false;
                break;
            }
            if (v->at[i].block != M_NONE) {
                bad(v, M_VR_TERM, b, M_NONE, "instruction %u is already in b%u", i, v->at[i].block);
                ok = false;
                break;
            }
            v->at[i] = (place){b, n++};
            last = i;
            const m_inst *in = m_func_inst(f, i);
            if (in->nops > f->opnds.len || in->ops > f->opnds.len - in->nops) {
                bad(v, M_VR_OPS, b, i, "its operands run past the function");
                ok = false;
            }
        }
        if (ok && (n != bk->ninsts || last != bk->last)) {
            bad(v, M_VR_TERM, b, M_NONE, "its instruction count or last instruction is out of step");
            ok = false;
        }
        if (bk->nparams > 0 && (bk->nparams > f->pool.len || bk->params > f->pool.len - bk->nparams)) {
            bad(v, M_VR_EDGE, b, M_NONE, "its parameters run past the function");
            ok = false;
        }
    }
    return ok;
}

/* ---- per instruction: table, kinds, constraints ---------------------------------------- */

static const m_opnd *opnd(const vf *v, const m_inst *in, uint32_t k) { return m_func_opnd(v->f, in->ops + k); }

static void check_mem(vf *v, uint32_t b, uint32_t i, uint32_t mi) {
    const m_func *f = v->f;
    if (mi >= f->mems.len) {
        bad(v, M_VR_MEM, b, i, "memory reference %u does not exist", mi);
        return;
    }
    const m_mem *x = m_func_mem(f, mi);
    if (x->scale != 1 && x->scale != 2 && x->scale != 4 && x->scale != 8)
        bad(v, M_VR_MEM, b, i, "scale %u is not 1, 2, 4 or 8", x->scale);
    uint32_t regs[2] = {x->base, x->index};
    bool phys[2] = {x->base_phys != 0, x->index_phys != 0};
    for (int k = 0; k < 2; k++) {
        if (regs[k] == M_NONE) continue;
        unsigned c = reg_cls(v, regs[k], phys[k]);
        if (c != M_RC_INT) bad(v, M_VR_MEM, b, i, "its %s is %s, not an integer register", k ? "index" : "base", cls_name(c));
    }
    if (x->sym != M_NONE && x->sym >= v->m->syms.len) bad(v, M_VR_MEM, b, i, "symbol %u does not exist", x->sym);
    if (x->slot != M_NONE && x->slot >= f->slots.len) bad(v, M_VR_MEM, b, i, "slot %u does not exist", x->slot);
    if (x->sym != M_NONE && (x->base != M_NONE || x->index != M_NONE || x->slot != M_NONE))
        bad(v, M_VR_MEM, b, i, "a pc-relative reference takes no register or slot");
    if (x->slot != M_NONE && x->base != M_NONE) bad(v, M_VR_MEM, b, i, "a slot reference takes no base register");
}

static void check_inst(vf *v, uint32_t b, uint32_t i) {
    const m_func *f = v->f;
    const m_target *t = v->t;
    const m_inst *in = m_func_inst(f, i);
    const m_instdesc *d = m_desc(t, in->op);
    bool args = in->op == M_OP_ARGS;
    if (in->op == M_OP_CFI) { /* a note: its kind, and that many immediates */
        if (in->width != 0 || in->cc == M_CFI_NONE || in->cc >= M_CFI_COUNT)
            bad(v, M_VR_OPS, b, i, "a frame note takes no width and one of the note kinds");
        else if (in->nops != m_cfi_nops(in->cc))
            bad(v, M_VR_OPS, b, i, "a frame note of this kind takes %u numbers", m_cfi_nops(in->cc));
        for (uint32_t k = 0; k < in->nops && in->ops + k < f->opnds.len; k++)
            if (opnd(v, in, k)->kind != M_OK_IMM) bad(v, M_VR_KIND, b, i, "operand %u of a frame note is not a number", k);
        if (m_cfi_reg0(in->cc) && in->nops > 0 &&
            in->ops < f->opnds.len && (uint64_t)opnd(v, in, 0)->imm >= t->npregs)
            bad(v, M_VR_KIND, b, i, "a frame note names no register of the target");
        return;
    }
    if (!args && d == nullptr) {
        bad(v, M_VR_OPS, b, i, "op %u is in no table row", in->op);
        return;
    }
    if (args) {
        if (in->width != 0 || in->cc != 0) bad(v, M_VR_OPS, b, i, "args takes no width or condition code");
    } else {
        unsigned lg = in->width == 1 ? 0 : in->width == 2 ? 1 : in->width == 4 ? 2 : in->width == 8 ? 3 : in->width == 16 ? 4 : 8;
        bool wok = d->widths == 0 ? in->width == 0 : lg < 8 && (d->widths & (1u << lg));
        if (!wok) bad(v, M_VR_OPS, b, i, "width %u is not one the row allows", (unsigned)in->width * 8);
        if ((d->flags & M_IF_CC) ? in->cc >= t->ncc : in->cc != 0)
            bad(v, M_VR_OPS, b, i, "condition code %u does not fit", in->cc);
        uint32_t nflags = 0, fdefs = 0, fuses = 0;
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = opnd(v, in, k);
            if (o->kind == M_OK_FLAGS) nflags++, fdefs += o->role == M_DEF, fuses += o->role == M_USE;
        }
        uint32_t n = in->nops - nflags;
        bool more = d->flags & (M_IF_CALL | M_IF_RET);
        bool nok = more ? n >= d->nops : n == d->nops;
        if (!nok) bad(v, M_VR_OPS, b, i, "%u operands, the row takes %u%s", n, d->nops, more ? " or more" : "");
        /* operands that are, or may be left, in memory */
        uint32_t nmem = 0, first = 0;
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = opnd(v, in, k);
            bool mem = o->kind == M_OK_MEM || (o->kind == M_OK_REG && !o->phys && (o->cons == M_C_ANY || o->cons == M_C_STACK));
            if (mem && nmem++ == 0) first = k;
            if (mem && t->maxmem && nmem == t->maxmem + 1)
                bad(v, M_VR_CONS, b, i, "operands %u and %u may both be in memory, but the target takes at most %u", first, k,
                    t->maxmem);
        }
        if (fdefs > 1 || fuses > 1) bad(v, M_VR_OPS, b, i, "more than one flags def or flags use");
        bool reads = d->flagfx == M_FL_READS || d->flagfx == M_FL_READS_WRITES;
        if (reads && fuses == 0) bad(v, M_VR_OPS, b, i, "the row reads flags, but no flags value is given");
    }
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = opnd(v, in, k);
        bool reg = o->kind == M_OK_REG || o->kind == M_OK_FLAGS;
        const m_opdesc *pd = !args && k < d->nops ? &d->ops[k] : nullptr;
        /* kind and role */
        if (o->kind >= M_OK_COUNT) {
            bad(v, M_VR_KIND, b, i, "operand %u has no kind", k);
            continue;
        }
        if (args && !(o->kind == M_OK_REG && o->role == M_DEF)) bad(v, M_VR_KIND, b, i, "operand %u of args is not a register def", k);
        if (pd && !(pd->kinds & (1u << o->kind))) bad(v, M_VR_KIND, b, i, "operand %u is of a kind the row does not take here", k);
        if (!args && !pd && o->kind != M_OK_REG && o->kind != M_OK_FLAGS)
            bad(v, M_VR_KIND, b, i, "operand %u past the row is neither a register nor flags", k);
        if (!args && !pd && o->kind == M_OK_REG && !(d->flags & (M_IF_CALL | M_IF_RET)))
            bad(v, M_VR_KIND, b, i, "operand %u is past the row, which only a call or a return allows", k);
        if (!args && !pd && o->kind == M_OK_REG && (d->flags & M_IF_RET) && o->role != M_USE)
            bad(v, M_VR_KIND, b, i, "operand %u past the row of a return is not a use", k);
        if (!reg && o->role != M_USE) bad(v, M_VR_KIND, b, i, "operand %u is a def but holds no register", k);
        if (reg && pd && o->kind == M_OK_REG && o->role != pd->role)
            bad(v, M_VR_KIND, b, i, "operand %u is a %s, the row wants a %s", k, o->role == M_DEF ? "def" : "use",
                pd->role == M_DEF ? "def" : "use");
        if (o->kind == M_OK_FLAGS && !args) {
            bool w = d->flagfx == M_FL_WRITES || d->flagfx == M_FL_READS_WRITES;
            bool r = d->flagfx == M_FL_READS || d->flagfx == M_FL_READS_WRITES;
            if (o->role == M_DEF ? !w : !r)
                bad(v, M_VR_KIND, b, i, "operand %u %s flags, which the row does not", k, o->role == M_DEF ? "defines" : "reads");
        }
        if (reg) {
            unsigned c = reg_cls(v, o->reg, o->kind == M_OK_REG && o->phys);
            if (c == M_RC_COUNT) {
                bad(v, M_VR_KIND, b, i, "operand %u names register %u, which does not exist", k, o->reg);
                continue;
            }
            if (o->kind == M_OK_FLAGS ? c != M_RC_FLAGS : c == M_RC_FLAGS)
                bad(v, M_VR_KIND, b, i, "operand %u is a %s register in a %s place", k, cls_name(c),
                    o->kind == M_OK_FLAGS ? "flags" : "value");
            else if (pd && o->kind == M_OK_REG && c != pd->cls)
                bad(v, M_VR_KIND, b, i, "operand %u is %s, the row wants %s", k, cls_name(c), cls_name(pd->cls));
        }
        if (o->kind == M_OK_SYM && o->reg >= v->m->syms.len) bad(v, M_VR_KIND, b, i, "symbol %u does not exist", o->reg);
        if (o->kind == M_OK_MEM) check_mem(v, b, i, o->reg);
        /* constraints */
        if (o->kind != M_OK_REG) continue;
        unsigned c = reg_cls(v, o->reg, o->phys);
        if (o->cons >= M_C_COUNT) {
            bad(v, M_VR_CONS, b, i, "operand %u has no constraint", k);
            continue;
        }
        if (o->cons == M_C_FIXED) {
            if (o->fixed >= t->npregs || t->pregs[o->fixed].cls != c)
                bad(v, M_VR_CONS, b, i, "operand %u is fixed to a register that is not of its class", k);
        }
        if (o->phys && !(o->cons == M_C_FIXED && o->fixed == o->reg))
            bad(v, M_VR_CONS, b, i, "operand %u names a physical register without being fixed to it", k);
        if (pd == nullptr && o->cons != M_C_FIXED)
            bad(v, M_VR_CONS, b, i, "operand %u must be fixed to its register", k);
        if (pd && pd->fixed != M_P_NONE && !(o->cons == M_C_FIXED && o->fixed == pd->fixed))
            bad(v, M_VR_CONS, b, i, "operand %u must be fixed to %s", k, pd->fixed < t->npregs ? t->pregs[pd->fixed].name : "?");
        bool takes_mem = pd && (pd->kinds & (1u << M_OK_MEM));
        if ((o->cons == M_C_ANY || o->cons == M_C_STACK) && !takes_mem)
            bad(v, M_VR_CONS, b, i, "operand %u may be left in memory (%s), but the row takes a register here", k,
                o->cons == M_C_ANY ? "any" : "stack");
        if (pd && pd->reuse != M_P_NONE && !v->alloc && !(o->cons == M_C_REUSE && o->reuse == pd->reuse))
            bad(v, M_VR_CONS, b, i, "operand %u must reuse operand %u", k, pd->reuse);
        if (pd && pd->reuse != M_P_NONE && v->alloc && pd->reuse < in->nops) {
            const m_opnd *u = opnd(v, in, pd->reuse);
            if (!(o->phys && u->kind == M_OK_REG && u->phys && u->reg == o->reg))
                bad(v, M_VR_PHYS, b, i, "operand %u is not the register of operand %u, which it reuses", k, pd->reuse);
        }
        if (o->cons == M_C_REUSE) {
            const m_opnd *u = o->reuse < in->nops ? opnd(v, in, o->reuse) : nullptr;
            if (o->role != M_DEF || u == nullptr || u->kind != M_OK_REG || u->role != M_USE ||
                reg_cls(v, u->reg, u->phys) != c || o->when != M_LATE)
                bad(v, M_VR_CONS, b, i, "operand %u reuses operand %u, which is not a use of its class", k, o->reuse);
        }
    }
}

/* ---- blocks: terminators, edges, entry, reach ------------------------------------------ */

static void add_succ(vf *v, uint32_t b, uint32_t i, uint32_t s) {
    if (v->nsucc[b] == 2) {
        bad(v, M_VR_EDGE, b, i, "the block has more than two successors");
        return;
    }
    v->succ[b][v->nsucc[b]++] = s;
}

static void check_block(vf *v, uint32_t b) {
    const m_func *f = v->f;
    const m_block *bk = m_func_block(f, b);
    if (bk->ninsts == 0) {
        bad(v, M_VR_TERM, b, M_NONE, "it is empty, with no terminator");
        return;
    }
    bool cond_seen = false;
    for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
        const m_inst *in = m_func_inst(f, i);
        const m_instdesc *d = m_desc(v->t, in->op);
        uint32_t pos = v->at[i].pos;
        bool last = pos + 1 == bk->ninsts;
        unsigned fl = d ? d->flags : 0;
        if ((fl & M_IF_TERM) && !last) bad(v, M_VR_TERM, b, i, "a terminator stands before the end of its block");
        if (last && !(fl & M_IF_TERM)) bad(v, M_VR_TERM, b, i, "the block ends without a terminator");
        if ((fl & M_IF_COND) && pos + 2 != bk->ninsts)
            bad(v, M_VR_TERM, b, i, "a conditional branch stands elsewhere than right before the terminator");
        if ((fl & M_IF_COND) && pos + 2 == bk->ninsts) {
            const m_inst *nx = m_func_inst(f, in->next);
            const m_instdesc *nd = m_desc(v->t, nx->op);
            if (!nd || !(nd->flags & M_IF_JUMP)) bad(v, M_VR_TERM, b, i, "a conditional branch is not followed by a jump");
            cond_seen = true;
        }
        if (in->op == M_OP_ARGS && !(b == f->entry && pos == 0))
            bad(v, M_VR_ENTRY, b, i, "args stands elsewhere than first in the entry block");
        for (uint32_t k = 0; k < in->nops && in->ops + k < f->opnds.len; k++) {
            const m_opnd *o = opnd(v, in, k);
            if (o->kind != M_OK_BLOCK) continue;
            if (o->reg >= f->blocks.len) {
                bad(v, M_VR_EDGE, b, i, "it branches to block %u, which does not exist", o->reg);
                continue;
            }
            add_succ(v, b, i, o->reg);
            if (o->reg == f->entry) bad(v, M_VR_ENTRY, b, i, "it branches to the entry block");
            const m_block *tb = m_func_block(f, o->reg);
            bool jump = d && (d->flags & M_IF_JUMP);
            if (!jump || cond_seen) {
                if (o->nargs != 0 || tb->nparams != 0)
                    bad(v, M_VR_EDGE, b, i, "a branch out of a block with two ways passes values (to b%u)", o->reg);
                continue;
            }
            if (o->nargs != tb->nparams) {
                bad(v, M_VR_EDGE, b, i, "it passes %u values to b%u, which takes %u", o->nargs, o->reg, tb->nparams);
                continue;
            }
            if (o->nargs > 0 && (o->nargs > f->pool.len || o->args > f->pool.len - o->nargs)) {
                bad(v, M_VR_EDGE, b, i, "its passed values run past the function");
                continue;
            }
            for (uint32_t a = 0; a < o->nargs; a++) {
                uint32_t src = m_func_pool(f, o->args + a), dst = m_func_pool(f, tb->params + a);
                unsigned cs = reg_cls(v, src, false), cd = reg_cls(v, dst, false);
                if (cs == M_RC_COUNT || cd == M_RC_COUNT || cs != cd ||
                    m_func_vreg(f, src)->width != m_func_vreg(f, dst)->width)
                    bad(v, M_VR_EDGE, b, i, "value %u passed to b%u differs in class or width from the parameter", a, o->reg);
                else if (cs == M_RC_FLAGS)
                    bad(v, M_VR_FLAGS, b, i, "value %u passed to b%u is a flags value", a, o->reg);
            }
        }
    }
}

static void reach(vf *v) {
    const m_func *f = v->f;
    uint32_t *stack = alloc(v, f->blocks.len, sizeof(uint32_t), alignof(uint32_t));
    if (!stack) return;
    uint32_t sp = 0;
    v->reached[f->entry] = true;
    stack[sp++] = f->entry;
    while (sp) {
        uint32_t b = stack[--sp];
        for (uint32_t k = 0; k < v->nsucc[b]; k++) {
            uint32_t s = v->succ[b][k];
            if (!v->reached[s]) {
                v->reached[s] = true;
                stack[sp++] = s;
            }
        }
    }
    for (uint32_t b = 0; b < f->blocks.len; b++)
        if (!v->reached[b]) bad(v, M_VR_REACH, b, M_NONE, "it cannot be reached from the entry");
}

/* ---- flags: one pass per block ---------------------------------------------------------- */

static void check_flags(vf *v, uint32_t b) {
    const m_func *f = v->f;
    const m_block *bk = m_func_block(f, b);
    for (uint32_t p = 0; p < bk->nparams; p++)
        if (reg_cls(v, m_func_pool(f, bk->params + p), false) == M_RC_FLAGS)
            bad(v, M_VR_FLAGS, b, M_NONE, "parameter %u is a flags value", p);
    uint32_t live = M_NONE; /* the flags vreg the flags register holds now */
    unsigned defined = 0;   /* and the bits its writer defined */
    for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
        const m_inst *in = m_func_inst(f, i);
        const m_instdesc *d = m_desc(v->t, in->op);
        unsigned fx = d ? d->flagfx : M_FL_NONE;
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = opnd(v, in, k);
            if (o->kind != M_OK_FLAGS || o->role != M_USE) continue;
            if (o->reg != live) {
                bad(v, M_VR_FLAGS, b, i, "it reads flags v%u, which the flags register no longer holds here", o->reg);
                continue;
            }
            unsigned need = d == nullptr ? 0
                            : (d->flags & M_IF_CC) ? (in->cc < v->t->ncc && v->t->ccreads ? v->t->ccreads[in->cc] : 0)
                                                   : d->freads;
            if (need & ~defined) bad(v, M_VR_FLAGS, b, i, "it reads flag bits the writer of v%u leaves undefined", o->reg);
        }
        if (fx == M_FL_WRITES || fx == M_FL_READS_WRITES || fx == M_FL_CLOBBERS) {
            live = M_NONE;
            defined = 0;
            if (fx != M_FL_CLOBBERS)
                for (uint32_t k = 0; k < in->nops; k++) {
                    const m_opnd *o = opnd(v, in, k);
                    if (o->kind == M_OK_FLAGS && o->role == M_DEF) live = o->reg, defined = d->fdefs;
                }
        }
    }
}

/* ---- SSA and dominance ------------------------------------------------------------------ */

typedef struct {
    uint32_t block, pos; /* pos M_NONE: a block parameter */
    uint32_t ndefs;
} defsite;

static void note_def(defsite *ds, uint32_t r, uint32_t nv, uint32_t block, uint32_t pos) {
    if (r >= nv) return;
    if (ds[r].ndefs++ == 0) {
        ds[r].block = block;
        ds[r].pos = pos;
    }
}

/* Immediate dominators by the iterative method over a reverse postorder. */
static uint32_t *dominators(vf *v, uint32_t **rpo_num) {
    const m_func *f = v->f;
    uint32_t nb = f->blocks.len;
    uint32_t *order = alloc(v, nb, sizeof(uint32_t), alignof(uint32_t));
    uint32_t *num = alloc(v, nb, sizeof(uint32_t), alignof(uint32_t));
    uint32_t *idom = alloc(v, nb, sizeof(uint32_t), alignof(uint32_t));
    uint32_t *stack = alloc(v, nb, sizeof(uint32_t), alignof(uint32_t));
    uint8_t *state = alloc(v, nb, 1, 1);
    if (!order || !num || !idom || !stack || !state) return nullptr;
    /* iterative postorder */
    uint32_t sp = 0, n = 0;
    uint32_t *child = alloc(v, nb, sizeof(uint32_t), alignof(uint32_t));
    if (!child) return nullptr;
    stack[sp++] = f->entry;
    state[f->entry] = 1;
    while (sp) {
        uint32_t b = stack[sp - 1];
        if (child[b] < v->nsucc[b]) {
            uint32_t s = v->succ[b][child[b]++];
            if (!state[s]) {
                state[s] = 1;
                stack[sp++] = s;
            }
        } else {
            sp--;
            order[n++] = b;
        }
    }
    for (uint32_t b = 0; b < nb; b++) num[b] = M_NONE, idom[b] = M_NONE;
    for (uint32_t k = 0; k < n; k++) num[order[k]] = n - 1 - k; /* reverse postorder number */
    idom[f->entry] = f->entry;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t k = n; k-- > 0;) { /* blocks in reverse postorder */
            uint32_t b = order[k];
            if (b == f->entry) continue;
            uint32_t best = M_NONE;
            for (uint32_t p = 0; p < nb; p++) { /* predecessors: blocks with b as a successor */
                if (idom[p] == M_NONE) continue;
                bool pred = false;
                for (uint32_t s = 0; s < v->nsucc[p]; s++) pred |= v->succ[p][s] == b;
                if (!pred) continue;
                if (best == M_NONE) {
                    best = p;
                    continue;
                }
                uint32_t x = p, y = best;
                while (x != y) {
                    while (num[x] > num[y]) x = idom[x];
                    while (num[y] > num[x]) y = idom[y];
                }
                best = x;
            }
            if (best != M_NONE && idom[b] != best) {
                idom[b] = best;
                changed = true;
            }
        }
    }
    *rpo_num = num;
    return idom;
}

static bool dominates(const vf *v, const uint32_t *idom, uint32_t a, uint32_t b) {
    for (uint32_t n = 0; n <= v->f->blocks.len; n++) {
        if (b == a) return true;
        if (b == M_NONE || idom[b] == b || idom[b] == M_NONE) return false;
        b = idom[b];
    }
    return false;
}

static void check_use(vf *v, const defsite *ds, const uint32_t *idom, uint32_t b, uint32_t i, uint32_t r, const char *what) {
    if (r >= v->f->vregs.len || ds[r].ndefs != 1) return; /* SSA reports it */
    const defsite *d = &ds[r];
    bool ok = d->block == b ? (d->pos == M_NONE || d->pos < v->at[i].pos) : dominates(v, idom, d->block, b);
    if (!ok) bad(v, M_VR_DOM, b, i, "%s v%u is used where its definition does not dominate", what, r);
}

static void check_ssa(vf *v) {
    const m_func *f = v->f;
    uint32_t nv = f->vregs.len;
    defsite *ds = alloc(v, nv, sizeof(defsite), alignof(defsite));
    if (!ds) return;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t p = 0; p < bk->nparams; p++) note_def(ds, m_func_pool(f, bk->params + p), nv, b, M_NONE);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = opnd(v, in, k);
                if ((o->kind == M_OK_REG && !o->phys) || o->kind == M_OK_FLAGS)
                    if (o->role == M_DEF) note_def(ds, o->reg, nv, b, v->at[i].pos);
            }
        }
    }
    for (uint32_t r = 0; r < nv; r++)
        if (ds[r].ndefs != 1) bad(v, M_VR_SSA, M_NONE, M_NONE, "v%u is defined %u times", r, ds[r].ndefs);
    uint32_t *num = nullptr;
    uint32_t *idom = dominators(v, &num);
    if (!idom) return;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
        if (!v->reached[b]) continue;
        const m_block *bk = m_func_block(f, b);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = opnd(v, in, k);
                if (o->kind == M_OK_REG && !o->phys && o->role == M_USE) check_use(v, ds, idom, b, i, o->reg, "register");
                if (o->kind == M_OK_MEM && o->reg < f->mems.len) {
                    const m_mem *x = m_func_mem(f, o->reg);
                    if (x->base != M_NONE && !x->base_phys) check_use(v, ds, idom, b, i, x->base, "base");
                    if (x->index != M_NONE && !x->index_phys) check_use(v, ds, idom, b, i, x->index, "index");
                }
                if (o->kind == M_OK_BLOCK && o->nargs && o->args <= f->pool.len && o->nargs <= f->pool.len - o->args)
                    for (uint32_t a = 0; a < o->nargs; a++) check_use(v, ds, idom, b, i, m_func_pool(f, o->args + a), "passed value");
            }
        }
    }
}

/* ---- allocated form ---------------------------------------------------------------------- */

static void check_phys(vf *v) {
    const m_func *f = v->f;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
        const m_block *bk = m_func_block(f, b);
        if (bk->nparams) bad(v, M_VR_PHYS, b, M_NONE, "an allocated block still takes parameters");
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = opnd(v, in, k);
                if (o->kind == M_OK_REG && !o->phys) bad(v, M_VR_PHYS, b, i, "operand %u is still virtual", k);
                if (o->kind == M_OK_BLOCK && o->nargs) bad(v, M_VR_PHYS, b, i, "an allocated branch still passes values");
                if (o->kind == M_OK_MEM && o->reg < f->mems.len) {
                    const m_mem *x = m_func_mem(f, o->reg);
                    if ((x->base != M_NONE && !x->base_phys) || (x->index != M_NONE && !x->index_phys))
                        bad(v, M_VR_PHYS, b, i, "operand %u addresses through a virtual register", k);
                }
            }
        }
    }
}

g_err m_verify_func(const m_mod *m, const m_func *f, bool allocated, g_sink *diag, m_vrule *first) {
    if (first) *first = M_VR_COUNT;
    if (m == nullptr || f == nullptr || m->target == nullptr) return G_ERR_INVALID_ARG;
    vf v = {.m = m, .f = f, .t = m->target, .alloc = allocated, .diag = diag, .first = M_VR_COUNT};
    g_arena_init(&v.a, 0);
    uint32_t nb = f->blocks.len;
    v.at = alloc(&v, f->insts.len, sizeof(place), alignof(place));
    v.nsucc = alloc(&v, nb, sizeof(uint32_t), alignof(uint32_t));
    v.succ = alloc(&v, nb, sizeof(uint32_t[2]), alignof(uint32_t));
    v.reached = alloc(&v, nb, sizeof(bool), alignof(bool));
    if (!v.nomem) {
        if (nb == 0 || f->entry >= nb) {
            bad(&v, M_VR_ENTRY, M_NONE, M_NONE, "the function has no entry block");
        } else if (structure(&v)) {
            const m_block *eb = m_func_block(f, f->entry);
            if (eb->nparams) bad(&v, M_VR_ENTRY, f->entry, M_NONE, "the entry block takes parameters");
            for (uint32_t b = 0; b < nb; b++) {
                const m_block *bk = m_func_block(f, b);
                for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) check_inst(&v, b, i);
            }
            uint32_t nkind[M_SLOT_COUNT] = {0};
            for (uint32_t s = 0; s < f->slots.len; s++) {
                const m_slot *sl = m_func_slot(f, s);
                uint32_t al = sl->align;
                if (al == 0 || (al & (al - 1)) != 0) bad(&v, M_VR_MEM, M_NONE, M_NONE, "slot %u has alignment %u, not a power of two", s, al);
                if (sl->kind >= M_SLOT_COUNT) {
                    bad(&v, M_VR_MEM, M_NONE, M_NONE, "slot %u is of no kind", s);
                    continue;
                }
                if (sl->kind != M_SLOT_LOCAL && ++nkind[sl->kind] == 2)
                    bad(&v, M_VR_MEM, M_NONE, M_NONE, "slot %u is a second argument area of its kind", s);
                if (sl->kind != M_SLOT_LOCAL && (al != 8 || sl->size % 8 != 0))
                    bad(&v, M_VR_MEM, M_NONE, M_NONE, "slot %u, an argument area, is not 8-aligned whole words", s);
            }
            for (uint32_t b = 0; b < nb; b++) check_block(&v, b);
            reach(&v);
            for (uint32_t b = 0; b < nb; b++) check_flags(&v, b);
            if (allocated) check_phys(&v);
            else check_ssa(&v);
        }
    }
    bool nomem = v.nomem;
    unsigned nerr = v.nerr;
    if (first) *first = v.first;
    g_arena_free(&v.a);
    if (nomem) return G_ERR_NOMEM;
    return nerr ? G_ERR_VERIFY : G_OK;
}
