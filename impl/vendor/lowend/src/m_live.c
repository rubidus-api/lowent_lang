/* m_live.c - block order, liveness and live intervals (see m_live.h). */
#include "m_live.h"

#include <string.h>

typedef struct {
    uint32_t v, start, end, next; /* next: the range of v emitted before this one, M_NONE */
} emitted;

typedef struct {
    const m_mod *m;
    const m_func *f;
    g_arena *a;
    m_live *l;
    uint32_t nb;
    uint32_t *nsucc, (*succ)[2];
    g_vec out;     /* emitted */
    uint32_t *head; /* by vreg: its last emitted range */
    uint32_t *end;  /* by vreg: during a block's walk, where it is live to, or M_NONE */
    g_err err;
} lv;

static void *alloc(lv *x, size_t n, size_t size) {
    void *p = nullptr;
    if (x->err == G_OK && g_arena_alloc(x->a, (n ? n : 1) * size, 8, &p) != G_OK) x->err = G_ERR_NOMEM;
    return p;
}

static unsigned flags_of(const lv *x, const m_inst *in) {
    const m_instdesc *d = m_desc(x->m->target, in->op);
    return d ? d->flags : 0;
}

/* ---- order -------------------------------------------------------------------------------- */

static void successors(lv *x) {
    for (uint32_t b = 0; b < x->nb; b++) {
        const m_block *bk = m_func_block(x->f, b);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(x->f, i)->next) {
            const m_inst *in = m_func_inst(x->f, i);
            if (!(flags_of(x, in) & (M_IF_COND | M_IF_JUMP))) continue;
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(x->f, in->ops + k);
                if (o->kind == M_OK_BLOCK && o->reg < x->nb && x->nsucc[b] < 2) x->succ[b][x->nsucc[b]++] = o->reg;
            }
        }
    }
}

/* Reverse postorder from the entry; the rest after it. */
static void order(lv *x) {
    m_live *l = x->l;
    uint32_t *post = alloc(x, x->nb, sizeof *post), *stack = alloc(x, x->nb, sizeof *stack),
             *next = alloc(x, x->nb, sizeof *next);
    bool *seen = alloc(x, x->nb, sizeof *seen);
    if (x->err != G_OK) return;
    uint32_t np = 0, sp = 0;
    stack[sp++] = x->f->entry;
    seen[x->f->entry] = true;
    while (sp) {
        uint32_t b = stack[sp - 1];
        if (next[b] < x->nsucc[b]) {
            uint32_t s = x->succ[b][next[b]++];
            if (!seen[s]) {
                seen[s] = true;
                stack[sp++] = s;
            }
        } else {
            post[np++] = b;
            sp--;
        }
    }
    l->norder = 0;
    for (uint32_t k = np; k-- > 0;) l->order[l->norder++] = post[k];
    for (uint32_t b = 0; b < x->nb; b++)
        if (!seen[b]) l->order[l->norder++] = b;
}

static void number(lv *x) {
    m_live *l = x->l;
    uint32_t slot = 0;
    for (uint32_t k = 0; k < l->norder; k++) {
        uint32_t b = l->order[k];
        l->block_from[b] = m_pos(slot++, 0); /* the entry slot */
        const m_block *bk = m_func_block(x->f, b);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(x->f, i)->next) l->inst_slot[i] = slot++;
        l->block_to[b] = m_pos(slot, 0);
    }
    l->npos = m_pos(slot, 0);
}

/* ---- the operands of an instruction, as (vreg, position, def) -------------------------------- */

typedef void (*visit_fn)(lv *x, uint32_t b, uint32_t v, uint32_t pos, bool def, void *ctx);

static void mem_uses(lv *x, uint32_t b, uint32_t mem, uint32_t pos, visit_fn fn, void *ctx) {
    if (mem >= x->f->mems.len) return;
    const m_mem *mm = m_func_mem(x->f, mem);
    if (mm->base != M_NONE && !mm->base_phys) fn(x, b, mm->base, pos, false, ctx);
    if (mm->index != M_NONE && !mm->index_phys) fn(x, b, mm->index, pos, false, ctx);
}

/* Calls fn for every value operand of instruction i (in block b, at slot s). */
static void operands(lv *x, uint32_t b, uint32_t i, uint32_t s, visit_fn fn, void *ctx) {
    const m_inst *in = m_func_inst(x->f, i);
    for (uint32_t k = 0; k < in->nops; k++) {
        const m_opnd *o = m_func_opnd(x->f, in->ops + k);
        bool early = o->when == M_EARLY;
        switch (o->kind) {
        case M_OK_REG:
        case M_OK_FLAGS:
            if (o->kind == M_OK_REG && o->phys) break;
            if (o->reg >= x->l->nvregs) break;
            if (o->role == M_DEF) fn(x, b, o->reg, m_pos(s, early ? 1 : 3), true, ctx);
            else fn(x, b, o->reg, m_pos(s, early ? 0 : 2), false, ctx);
            break;
        case M_OK_MEM: mem_uses(x, b, o->reg, m_pos(s, 0), fn, ctx); break;
        case M_OK_BLOCK:
            for (uint32_t j = 0; j < o->nargs; j++) {
                uint32_t v = m_func_pool(x->f, o->args + j);
                if (v < x->l->nvregs) fn(x, b, v, m_pos(s, 0), false, ctx);
            }
            break;
        default: break;
        }
    }
}

/* ---- liveness: per block sets, to a fixed point ------------------------------------------------ */

typedef struct {
    uint64_t *gen, *kill; /* by block */
} sets;

static void gen_kill(lv *x, uint32_t b, uint32_t v, uint32_t pos, bool def, void *ctx) {
    (void)pos;
    sets *st = ctx;
    size_t w = (size_t)b * x->l->words + v / 64;
    uint64_t bit = 1ull << (v % 64);
    if (def) st->kill[w] |= bit;
    else if (!(st->kill[w] & bit)) st->gen[w] |= bit; /* used before its def in the block */
}

static void liveness(lv *x) {
    m_live *l = x->l;
    size_t n = (size_t)x->nb * l->words;
    sets st = {alloc(x, n, sizeof(uint64_t)), alloc(x, n, sizeof(uint64_t))};
    if (x->err != G_OK) return;
    for (uint32_t b = 0; b < x->nb; b++) {
        const m_block *bk = m_func_block(x->f, b);
        for (uint32_t j = 0; j < bk->nparams; j++) { /* parameters: defined first */
            uint32_t v = m_func_pool(x->f, bk->params + j);
            if (v < l->nvregs) gen_kill(x, b, v, 0, true, &st);
        }
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(x->f, i)->next) {
            /* within an instruction, uses come before defs except a late use after an early def */
            const m_inst *in = m_func_inst(x->f, i);
            for (unsigned phase = 0; phase < 4; phase++)
                for (uint32_t k = 0; k < in->nops; k++) {
                    const m_opnd *o = m_func_opnd(x->f, in->ops + k);
                    unsigned at = o->kind == M_OK_MEM || o->kind == M_OK_BLOCK ? 0
                                  : o->role == M_DEF                         ? (o->when == M_EARLY ? 1 : 3)
                                                                             : (o->when == M_EARLY ? 0 : 2);
                    if (at != phase) continue;
                    if (o->kind == M_OK_REG || o->kind == M_OK_FLAGS) {
                        if ((o->kind == M_OK_REG && o->phys) || o->reg >= l->nvregs) continue;
                        gen_kill(x, b, o->reg, 0, o->role == M_DEF, &st);
                    } else if (o->kind == M_OK_MEM) {
                        mem_uses(x, b, o->reg, 0, gen_kill, &st);
                    } else if (o->kind == M_OK_BLOCK) {
                        for (uint32_t j = 0; j < o->nargs; j++) {
                            uint32_t v = m_func_pool(x->f, o->args + j);
                            if (v < l->nvregs) gen_kill(x, b, v, 0, false, &st);
                        }
                    }
                }
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t k = l->norder; k-- > 0;) {
            uint32_t b = l->order[k];
            uint64_t *out = l->live_out + (size_t)b * l->words, *in = l->live_in + (size_t)b * l->words;
            for (uint32_t s = 0; s < x->nsucc[b]; s++) {
                const uint64_t *sin = l->live_in + (size_t)x->succ[b][s] * l->words;
                for (uint32_t w = 0; w < l->words; w++) out[w] |= sin[w];
            }
            for (uint32_t w = 0; w < l->words; w++) {
                size_t at = (size_t)b * l->words + w;
                uint64_t nin = st.gen[at] | (out[w] & ~st.kill[at]);
                if (nin != in[w]) {
                    in[w] = nin;
                    changed = true;
                }
            }
        }
    }
}

/* ---- intervals: each block walked backward ------------------------------------------------- */

static void emit_range(lv *x, uint32_t v, uint32_t start, uint32_t end) {
    emitted e = {v, start, end, x->head[v]};
    uint32_t at;
    if (x->err == G_OK && g_vec_push(&x->out, x->a, &e, &at) != G_OK) x->err = G_ERR_NOMEM;
    else if (x->err == G_OK) x->head[v] = at;
}

static void walk(lv *x, uint32_t b, uint32_t v, uint32_t pos, bool def, void *ctx) {
    (void)b;
    (void)ctx;
    if (def) {
        emit_range(x, v, pos, x->end[v] != M_NONE ? x->end[v] : pos + 1);
        x->end[v] = M_NONE;
    } else if (x->end[v] == M_NONE) {
        x->end[v] = pos + 1;
    }
}

typedef struct {
    uint32_t v, pos;
    bool def;
} event;

typedef struct {
    event *ev;
    uint32_t n;
} events;

static void collect(lv *x, uint32_t b, uint32_t v, uint32_t pos, bool def, void *ctx) {
    (void)x;
    (void)b;
    events *es = ctx;
    es->ev[es->n++] = (event){v, pos, def};
}

static uint32_t max_ops(const lv *x) {
    uint32_t most = 1;
    for (uint32_t i = 0; i < x->f->insts.len; i++) {
        const m_inst *in = m_func_inst(x->f, i);
        uint32_t n = 0;
        for (uint32_t k = 0; k < in->nops; k++) {
            const m_opnd *o = m_func_opnd(x->f, in->ops + k);
            n += o->kind == M_OK_BLOCK ? o->nargs : o->kind == M_OK_MEM ? 2 : 1;
        }
        if (n > most) most = n;
    }
    return most;
}

static void intervals(lv *x) {
    m_live *l = x->l;
    events es = {alloc(x, max_ops(x), sizeof(event)), 0};
    uint32_t *seq = alloc(x, x->f->insts.len, sizeof *seq); /* a block's instructions, in order */
    if (x->err != G_OK) return;
    for (uint32_t v = 0; v < l->nvregs; v++) x->head[v] = x->end[v] = M_NONE;
    for (uint32_t k = l->norder; k-- > 0;) {
        uint32_t b = l->order[k];
        for (uint32_t v = 0; v < l->nvregs; v++)
            if (m_live_out(l, b, v)) x->end[v] = l->block_to[b];
        const m_block *bk = m_func_block(x->f, b);
        uint32_t n = 0;
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(x->f, i)->next) seq[n++] = i;
        while (n-- > 0) {
            uint32_t i = seq[n];
            es.n = 0;
            operands(x, b, i, l->inst_slot[i], collect, &es);
            for (unsigned at = 4; at-- > 0;) /* latest position first */
                for (uint32_t e = 0; e < es.n; e++)
                    if (es.ev[e].pos % 4 == at) walk(x, b, es.ev[e].v, es.ev[e].pos, es.ev[e].def, nullptr);
        }
        for (uint32_t j = 0; j < bk->nparams; j++) {
            uint32_t v = m_func_pool(x->f, bk->params + j);
            if (v < l->nvregs) walk(x, b, v, l->block_from[b] + 3, true, nullptr);
        }
        for (uint32_t v = 0; v < l->nvregs; v++)
            if (x->end[v] != M_NONE) {
                emit_range(x, v, l->block_from[b], x->end[v]);
                x->end[v] = M_NONE;
            }
    }
    if (x->err != G_OK) return;
    /* per vreg, ranges came out last first: reverse, and join those that touch */
    uint32_t total = x->out.len;
    l->ranges = alloc(x, total, sizeof(m_range));
    if (x->err != G_OK) return;
    uint32_t nr = 0;
    for (uint32_t v = 0; v < l->nvregs; v++) {
        l->rfirst[v] = nr;
        for (uint32_t e = x->head[v]; e != M_NONE;) {
            const emitted *em = g_vec_at(&x->out, e);
            if (nr > l->rfirst[v] && em->start <= l->ranges[nr - 1].end) {
                if (em->end > l->ranges[nr - 1].end) l->ranges[nr - 1].end = em->end;
            } else {
                l->ranges[nr++] = (m_range){em->start, em->end};
            }
            e = em->next;
        }
        l->rcount[v] = nr - l->rfirst[v];
    }
}

/* ---- uses and calls ---------------------------------------------------------------------- */

typedef struct {
    uint32_t *count;
    uint32_t *fill; /* null on the counting pass */
} uselist;

static void note_use(lv *x, uint32_t b, uint32_t v, uint32_t pos, bool def, void *ctx) {
    (void)b;
    uselist *u = ctx;
    if (def) return;
    if (u->fill) x->l->uses[x->l->ufirst[v] + u->fill[v]++] = pos;
    else u->count[v]++;
}

static void uses_and_calls(lv *x) {
    m_live *l = x->l;
    uint32_t *fill = alloc(x, l->nvregs, sizeof *fill);
    if (x->err != G_OK) return;
    uselist u = {l->ucount, nullptr};
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t k = 0; k < l->norder; k++) {
            uint32_t b = l->order[k];
            const m_block *bk = m_func_block(x->f, b);
            for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(x->f, i)->next)
                operands(x, b, i, l->inst_slot[i], note_use, &u);
        }
        if (pass == 0) {
            uint32_t total = 0;
            for (uint32_t v = 0; v < l->nvregs; v++) {
                l->ufirst[v] = total;
                total += l->ucount[v];
            }
            l->uses = alloc(x, total, sizeof(uint32_t));
            if (x->err != G_OK) return;
            u.fill = fill;
        }
    }
    /* positions within one instruction come in operand order: sort each list (they are short) */
    for (uint32_t v = 0; v < l->nvregs; v++) {
        uint32_t *p = l->uses + l->ufirst[v];
        for (uint32_t i = 1; i < l->ucount[v]; i++)
            for (uint32_t j = i; j > 0 && p[j - 1] > p[j]; j--) {
                uint32_t t = p[j];
                p[j] = p[j - 1];
                p[j - 1] = t;
            }
    }
    for (uint32_t i = 0; i < x->f->insts.len; i++) {
        if (!(flags_of(x, m_func_inst(x->f, i)) & M_IF_CALL)) continue;
        uint32_t s = l->inst_slot[i];
        for (uint32_t v = 0; v < l->nvregs; v++)
            if (!l->crosses_call[v] && m_live_at(l, v, m_pos(s, 1)) && m_live_at(l, v, m_pos(s, 3))) l->crosses_call[v] = true;
    }
}

/* ---- the whole --------------------------------------------------------------------------- */

g_err m_live_build(const m_mod *m, const m_func *f, g_arena *a, m_live *out) {
    if (m == nullptr || f == nullptr || a == nullptr || out == nullptr || m->target == nullptr) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    lv x = {.m = m, .f = f, .a = a, .l = out, .nb = f->blocks.len};
    m_live *l = out;
    l->nvregs = f->vregs.len;
    l->words = (l->nvregs + 63) / 64;
    if (l->words == 0) l->words = 1;
    x.nsucc = alloc(&x, x.nb, sizeof *x.nsucc);
    x.succ = alloc(&x, x.nb, sizeof *x.succ);
    x.head = alloc(&x, l->nvregs, sizeof *x.head);
    x.end = alloc(&x, l->nvregs, sizeof *x.end);
    l->order = alloc(&x, x.nb, sizeof *l->order);
    l->block_from = alloc(&x, x.nb, sizeof *l->block_from);
    l->block_to = alloc(&x, x.nb, sizeof *l->block_to);
    l->inst_slot = alloc(&x, f->insts.len, sizeof *l->inst_slot);
    l->rfirst = alloc(&x, l->nvregs, sizeof *l->rfirst);
    l->rcount = alloc(&x, l->nvregs, sizeof *l->rcount);
    l->ufirst = alloc(&x, l->nvregs, sizeof *l->ufirst);
    l->ucount = alloc(&x, l->nvregs, sizeof *l->ucount);
    l->crosses_call = alloc(&x, l->nvregs, sizeof *l->crosses_call);
    l->live_in = alloc(&x, (size_t)x.nb * l->words, sizeof(uint64_t));
    l->live_out = alloc(&x, (size_t)x.nb * l->words, sizeof(uint64_t));
    g_vec_init(&x.out, sizeof(emitted), alignof(emitted));
    if (x.err != G_OK) return x.err;
    successors(&x);
    order(&x);
    if (x.err == G_OK) number(&x);
    if (x.err == G_OK) liveness(&x);
    if (x.err == G_OK) intervals(&x);
    if (x.err == G_OK) uses_and_calls(&x);
    return x.err;
}

bool m_live_at(const m_live *l, uint32_t v, uint32_t p) {
    if (v >= l->nvregs) return false;
    const m_range *r = l->ranges + l->rfirst[v];
    uint32_t lo = 0, hi = l->rcount[v];
    while (lo < hi) { /* the first range ending after p */
        uint32_t mid = lo + (hi - lo) / 2;
        if (r[mid].end <= p) lo = mid + 1;
        else hi = mid;
    }
    return lo < l->rcount[v] && r[lo].start <= p;
}
