/* l_layout.c - see l_layout.h. */
#include "l_layout.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t w;         /* how often the edge runs, by guess; more when falling through saves more */
    uint32_t from, to;
} edge;

typedef struct {
    const m_target *t;
    m_func *f;
    g_arena *a;
    uint32_t nb;
    uint32_t *succ;     /* by block: two successors, M_NONE when absent; the first a jcc's */
    uint32_t *rpo, *post, npost; /* by block: its number in reverse postorder, M_NONE unreached; the postorder */
    uint32_t *poff, *preds;      /* by block: its predecessors among the reached */
    uint32_t *depth;    /* by block: loops around it */
    g_err err;
} lay;

static void *alloc(lay *x, size_t n, size_t size) {
    void *p = nullptr;
    if (x->err != G_OK) return nullptr;
    if (n == 0) n = 1;
    if (n > G_ALLOC_LIMIT / size || g_arena_alloc(x->a, n * size, 8, &p) != G_OK) {
        x->err = G_ERR_NOMEM;
        return nullptr;
    }
    memset(p, 0, n * size);
    return p;
}

bool l_noop_move(const m_target *t, const m_func *f, const m_inst *in) {
    const m_instdesc *d = m_desc(t, in->op);
    if (!d || !(d->flags & M_IF_MOVE) || in->nops != 2) return false;
    const m_opnd *to = m_func_opnd(f, in->ops), *from = m_func_opnd(f, in->ops + 1);
    if (to->kind != M_OK_REG || !to->phys || from->kind != M_OK_REG || !from->phys || to->reg != from->reg) return false;
    /* a narrower move of an integer register clears the bits above it; nothing reads a float
     * register above its value */
    return in->width == 8 || t->pregs[to->reg].cls == M_RC_FLOAT;
}

/* The block operand of a jump or conditional branch, or null. */
static m_opnd *target(const m_target *t, const m_func *f, const m_inst *in) {
    const m_instdesc *d = m_desc(t, in->op);
    if (!d || !(d->flags & (M_IF_JUMP | M_IF_COND)) || in->nops == 0) return nullptr;
    m_opnd *o = m_func_opnd(f, in->ops);
    return o->kind == M_OK_BLOCK ? o : nullptr;
}

static bool has_flag(const m_target *t, const m_inst *in, unsigned flag) {
    const m_instdesc *d = m_desc(t, in->op);
    return d && (d->flags & flag);
}

/* Where block b sends whoever enters it, when it does nothing else; else b itself. */
static uint32_t past(const m_target *mt, const m_func *f, uint32_t b) {
    uint32_t i = m_func_block(f, b)->first;
    while (i != M_NONE && l_noop_move(mt, f, m_func_inst(f, i))) i = m_func_inst(f, i)->next;
    if (i == M_NONE || !has_flag(mt, m_func_inst(f, i), M_IF_JUMP)) return b;
    const m_opnd *o = target(mt, f, m_func_inst(f, i));
    return o && o->nargs == 0 ? o->reg : b;
}

static void thread(lay *x) {
    const m_func *f = x->f;
    for (uint32_t b = 0; b < x->nb; b++)
        for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            m_opnd *o = target(x->t, f, m_func_inst(f, i));
            if (!o || o->nargs) continue;
            uint32_t t = o->reg, steps = 0;
            for (uint32_t u; steps <= x->nb && (u = past(x->t, f, t)) != t; steps++) t = u;
            if (steps <= x->nb) o->reg = t; /* else a ring of empty blocks: an endless loop, kept */
        }
}

/* Successors, the blocks reached in postorder, and their predecessors. */
static void graph(lay *x) {
    const m_func *f = x->f;
    x->succ = alloc(x, x->nb, 2 * sizeof *x->succ);
    x->rpo = alloc(x, x->nb, sizeof *x->rpo);
    x->post = alloc(x, x->nb, sizeof *x->post);
    x->poff = alloc(x, (size_t)x->nb + 2, sizeof *x->poff);
    x->preds = alloc(x, x->nb, 2 * sizeof *x->preds);
    uint32_t *stack = alloc(x, x->nb, sizeof *stack);
    uint8_t *seen = alloc(x, x->nb, 1); /* 0 new, 1 + the successors walked */
    if (x->err != G_OK) return;
    for (uint32_t b = 0; b < x->nb; b++) {
        uint32_t n = 0;
        x->rpo[b] = x->succ[2 * b] = x->succ[2 * b + 1] = M_NONE;
        for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_opnd *o = target(x->t, f, m_func_inst(f, i));
            if (o && n < 2) x->succ[2 * b + n++] = o->reg;
        }
    }
    uint32_t sp = 0;
    stack[sp++] = f->entry;
    seen[f->entry] = 1;
    while (sp) {
        uint32_t b = stack[sp - 1];
        if (seen[b] == 3) {
            x->post[x->npost++] = b;
            sp--;
            continue;
        }
        uint32_t t = x->succ[2 * b + seen[b]++ - 1];
        if (t != M_NONE && !seen[t]) seen[t] = 1, stack[sp++] = t;
    }
    for (uint32_t k = 0; k < x->npost; k++) x->rpo[x->post[k]] = x->npost - 1 - k;
    for (uint32_t k = 0; k < x->npost; k++)
        for (unsigned j = 0; j < 2; j++)
            if (x->succ[2 * x->post[k] + j] != M_NONE) x->poff[x->succ[2 * x->post[k] + j] + 2]++;
    for (uint32_t b = 0; b < x->nb; b++) x->poff[b + 2] += x->poff[b + 1];
    for (uint32_t k = 0; k < x->npost; k++)
        for (unsigned j = 0; j < 2; j++)
            if (x->succ[2 * x->post[k] + j] != M_NONE) x->preds[x->poff[x->succ[2 * x->post[k] + j] + 1]++] = x->post[k];
}

/* The loops: for each block some edge comes back to, the blocks that reach that edge without
 * passing it. */
static void loops(lay *x) {
    x->depth = alloc(x, x->nb, sizeof *x->depth);
    uint32_t *stack = alloc(x, x->nb, sizeof *stack), *in = alloc(x, x->nb, sizeof *in);
    if (x->err != G_OK) return;
    for (uint32_t b = 0; b < x->nb; b++) in[b] = M_NONE;
    for (uint32_t k = x->npost; k-- > 0;) {
        uint32_t h = x->post[k], sp = 0;
        for (uint32_t e = x->poff[h]; e < x->poff[h + 1]; e++) {
            uint32_t p = x->preds[e];
            if (x->rpo[p] < x->rpo[h]) continue;
            if (in[h] != h) in[h] = h, x->depth[h]++;
            if (in[p] != h) in[p] = h, x->depth[p]++, stack[sp++] = p;
        }
        while (sp) {
            uint32_t b = stack[--sp];
            for (uint32_t e = x->poff[b]; e < x->poff[b + 1]; e++) {
                uint32_t p = x->preds[e];
                if (in[p] == h || x->rpo[p] < x->rpo[h]) continue;
                in[p] = h, x->depth[p]++, stack[sp++] = p;
            }
        }
    }
}

/* Whether block b goes to the end of the function with no branch on the way. */
static bool ends(const lay *x, uint32_t b) {
    for (uint32_t k = 0; k < 8; k++) {
        if (x->succ[2 * b] == M_NONE) return true;
        if (x->succ[2 * b + 1] != M_NONE) return false;
        b = x->succ[2 * b];
    }
    return false;
}

/* The condition of the branch b ends in, which has two successors. */
static unsigned asks(const lay *x, uint32_t b) {
    uint32_t i = m_func_block(x->f, b)->first;
    while (!has_flag(x->t, m_func_inst(x->f, i), M_IF_COND)) i = m_func_inst(x->f, i)->next;
    return m_func_inst(x->f, i)->cc;
}

/* An edge's weight: a block runs ten times for each loop around it; a branch leaves its loop one
 * time in eight, takes a cold way never, and one that only ends the function one time in eight; two
 * values are equal three times in eight; and else it goes either way alike. A jump falling through
 * saves an instruction, a branch falling through only its taking: a jump weighs a little more. */
static uint64_t weight(const lay *x, uint32_t b, unsigned j) {
    static const uint32_t ten[6] = {1, 10, 100, 1000, 10000, 100000};
    uint64_t w = 16ull * ten[x->depth[b] > 5 ? 5 : x->depth[b]];
    uint32_t t = x->succ[2 * b + j], o = x->succ[2 * b + 1 - j];
    if (o == M_NONE) return w;
    if (m_func_block(x->f, t)->cold) return 0;
    if (m_func_block(x->f, o)->cold) return w - 1;
    if (x->depth[t] == x->depth[o]) {
        const bool et = ends(x, t);
        if (et != ends(x, o)) return et ? w / 8 : w * 7 / 8;
        const unsigned cc = asks(x, b);
        if ((cc & ~1u) != (x->t->cceq & ~1u)) return w / 2;
        return (cc == x->t->cceq) == (j == 0) ? w * 3 / 8 : w * 5 / 8;
    }
    return x->depth[t] < x->depth[o] ? w / 8 : w * 7 / 8;
}

static int by_weight(const void *p, const void *q) {
    const edge *a = p, *b = q;
    if (a->w != b->w) return a->w > b->w ? -1 : 1;
    if (a->from != b->from) return a->from < b->from ? -1 : 1;
    return a->to < b->to ? -1 : a->to > b->to;
}

/* Chains of blocks grown from the heaviest edge down, then written in the order of the lowest
 * block number in each, the entry's first and the cold blocks last. */
static void place(lay *x, l_layout *out) {
    const m_func *f = x->f;
    edge *es = alloc(x, x->nb, 2 * sizeof *es);
    uint32_t *next = alloc(x, x->nb, sizeof *next), *prev = alloc(x, x->nb, sizeof *prev);
    uint32_t *head = alloc(x, x->nb, sizeof *head); /* by block: its chain, a disjoint set */
    bool *done = alloc(x, x->nb, sizeof *done);
    out->order = alloc(x, x->nb, sizeof *out->order);
    if (x->err != G_OK) return;
    uint32_t ne = 0;
    for (uint32_t b = 0; b < x->nb; b++) {
        next[b] = prev[b] = M_NONE;
        head[b] = b;
        if (x->rpo[b] == M_NONE || m_func_block(f, b)->cold) continue;
        for (unsigned j = 0; j < 2; j++) {
            uint32_t t = x->succ[2 * b + j];
            if (t != M_NONE && t != f->entry && !m_func_block(f, t)->cold) es[ne++] = (edge){weight(x, b, j), b, t};
        }
    }
    qsort(es, ne, sizeof *es, by_weight);
    for (uint32_t k = 0; k < ne; k++) {
        uint32_t b = es[k].from, t = es[k].to, hb = b, ht = t;
        if (next[b] != M_NONE || prev[t] != M_NONE) continue;
        while (head[hb] != hb) hb = head[hb] = head[head[hb]];
        while (head[ht] != ht) ht = head[ht] = head[head[ht]];
        if (hb == ht) continue;
        next[b] = t;
        prev[t] = b;
        head[ht] = hb;
    }
    for (int pass = 0; pass < 3; pass++) /* the entry's chain, the others, the cold blocks */
        for (uint32_t k = 0; k < x->nb; k++) {
            uint32_t b = pass == 0 ? f->entry : k;
            if (pass == 0 && k) break;
            if (done[b] || x->rpo[b] == M_NONE || (pass && m_func_block(f, b)->cold != (pass == 2))) continue;
            while (prev[b] != M_NONE) b = prev[b];
            for (; b != M_NONE; b = next[b]) done[b] = true, out->order[out->n++] = b;
        }
}

/* The branches to suit the order. */
static void turn(lay *x, const l_layout *out) {
    const m_func *f = x->f;
    for (uint32_t k = 0; k < out->n; k++) {
        uint32_t b = out->order[k], nx = k + 1 < out->n ? out->order[k + 1] : M_NONE;
        for (uint32_t i = m_func_block(f, b)->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            m_inst *in = m_func_inst(f, i);
            m_opnd *t = target(x->t, f, in), *u;
            if (!t || !has_flag(x->t, in, M_IF_COND)) continue;
            if (in->next == M_NONE || !(u = target(x->t, f, m_func_inst(f, in->next))) || t->nargs || u->nargs) continue;
            if (t->reg != nx && (u->reg == nx || weight(x, b, 0) >= weight(x, b, 1))) continue;
            uint32_t r = t->reg;
            t->reg = u->reg;
            u->reg = r;
            in->cc ^= 1; /* each condition is beside its opposite, in every target */
        }
    }
}

g_err l_layout_func(const m_mod *m, m_func *f, g_arena *a, l_layout *out) {
    if (m == nullptr || f == nullptr || a == nullptr || out == nullptr) return G_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    lay x = {.t = m->target, .f = f, .a = a, .nb = f->blocks.len};
    thread(&x);
    graph(&x);
    if (x.err == G_OK) loops(&x);
    if (x.err == G_OK) place(&x, out);
    if (x.err == G_OK) turn(&x, out);
    return x.err;
}
