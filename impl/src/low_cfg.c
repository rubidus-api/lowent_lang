/* low_cfg — 머리 주석은 low_cfg.h. */
#include <string.h>
#include "low_cfg.h"
#include "low_mem.h"
#include "low_fmt.h"

static bool cfg_fail(low_cfgraph_t *g, const char *why) { g->error = why; return false; }

/* pc 의 다음에 갈 수 있는 명령들. 끝을 지나는 목표는 넣지 않는다. */
static uint32_t cfg_nexts(const low_ir_ins_t *code, uint32_t n, uint32_t pc) {
    switch (code[pc].w) {
    case IRW_BR:     return (uint32_t)code[pc].a < n ? 1u : 0u;
    case IRW_BRZ:    return ((uint32_t)code[pc].a < n ? 1u : 0u) + (pc + 1 < n ? 1u : 0u);
    case IRW_SWITCH: return (uint32_t)code[pc].a + 1u;
    case IRW_RET: case IRW_PANIC: return 0;
    default:         return pc + 1 < n ? 1u : 0u;
    }
}
static uint32_t cfg_next(const low_ir_ins_t *code, uint32_t n, uint32_t pc, uint32_t i) {
    switch (code[pc].w) {
    case IRW_BR:     return (uint32_t)code[pc].a;
    case IRW_BRZ:    return i == 0 && (uint32_t)code[pc].a < n ? (uint32_t)code[pc].a : pc + 1;
    case IRW_SWITCH: return pc + 1 + i;
    default:         return pc + 1;
    }
}
static bool cfg_ends_block(low_irw_t w) {
    return w == IRW_BR || w == IRW_BRZ || w == IRW_SWITCH || w == IRW_RET || w == IRW_PANIC;
}

/* 지배자 a 가 b 를 지배하는가 — 지배 나무를 거슬러 오른다(rpo 가 작아지는 쪽). */
static bool cfg_dominates(const low_cfgraph_t *g, uint32_t a, uint32_t b) {
    while (b != LOW_CFG_NONE && g->blocks[b].rpo > g->blocks[a].rpo) b = g->blocks[b].idom;
    return a == b;
}
static uint32_t cfg_meet(const low_cfgraph_t *g, uint32_t a, uint32_t b) {
    while (a != b) {
        while (g->blocks[a].rpo > g->blocks[b].rpo) a = g->blocks[a].idom;
        while (g->blocks[b].rpo > g->blocks[a].rpo) b = g->blocks[b].idom;
    }
    return a;
}

bool low_cfg_build(const low_ir_ins_t *code, proven_size_t ncode, low_cfgraph_t *g) {
    memset(g, 0, sizeof *g);
    g->reducible = true;
    if (!ncode) return true;
    if (ncode >= LOW_CFG_NONE / 2) return cfg_fail(g, "too many instructions");
    uint32_t n = (uint32_t)ncode;

    for (uint32_t pc = 0; pc < n; pc++) {
        low_irw_t w = code[pc].w;
        if ((w == IRW_BR || w == IRW_BRZ) && (code[pc].a < 0 || code[pc].a > (proven_i64)n))
            return cfg_fail(g, "a branch target outside the code");
        if (w == IRW_SWITCH) {
            if (code[pc].a < 0 || code[pc].a >= (proven_i64)(n - pc - 1))
                return cfg_fail(g, "a switch table that runs past the code");
            for (uint32_t i = 1; i <= (uint32_t)code[pc].a + 1u; i++)
                if (code[pc + i].w != IRW_BR) return cfg_fail(g, "a switch table entry that is not br");
        }
    }

    /* 일할 자리 셋: 닿는 명령 · 블록 머리 · 명령→블록. 쌓기는 뒤의 것도 함께 쓴다. */
    uint8_t  *seen = (uint8_t *)low_zalloc(n, 1), *lead = (uint8_t *)low_zalloc(n, 1);
    uint32_t *of = (uint32_t *)low_alloc((size_t)n * sizeof *of);
    uint32_t *stk = (uint32_t *)low_alloc((size_t)n * sizeof *stk);
    uint32_t *it = NULL;
    uint8_t  *color = NULL;
    bool ok = seen && lead && of && stk;
    if (!ok) { g->error = "out of memory"; goto done; }

    /* ① 닿는 명령과 블록 머리 */
    {
        uint32_t sp = 0;
        seen[0] = 1; lead[0] = 1; stk[sp++] = 0;
        while (sp) {
            uint32_t pc = stk[--sp], k = cfg_nexts(code, n, pc);
            bool ends = cfg_ends_block(code[pc].w);
            for (uint32_t i = 0; i < k; i++) {
                uint32_t t = cfg_next(code, n, pc, i);
                if (ends) lead[t] = 1;
                if (!seen[t]) { seen[t] = 1; stk[sp++] = t; }
            }
        }
    }
    /* ② 블록 · 변의 수 */
    for (uint32_t pc = 0; pc < n; pc++) {
        if (!seen[pc]) { g->unreachable++; continue; }
        if (lead[pc]) g->nblocks++;
        if (pc + 1 >= n || cfg_ends_block(code[pc].w) || lead[pc + 1]) g->nedges += cfg_nexts(code, n, pc);
    }
    {
        size_t ne = g->nedges ? g->nedges : 1, nb = g->nblocks;
        g->blocks = (low_cfg_block *)low_zalloc(nb, sizeof *g->blocks);
        g->succ = (uint32_t *)low_alloc(ne * sizeof *g->succ);
        g->pred = (uint32_t *)low_alloc(ne * sizeof *g->pred);
        g->order = (uint32_t *)low_alloc(nb * sizeof *g->order);
        it = (uint32_t *)low_zalloc(nb, sizeof *it);
        color = (uint8_t *)low_zalloc(nb, 1);
        ok = g->blocks && g->succ && g->pred && g->order && it && color;
        if (!ok) { g->error = "out of memory"; goto done; }
    }
    {
        uint32_t b = 0;
        for (uint32_t pc = 0; pc < n; pc++) {
            if (!seen[pc]) continue;
            if (lead[pc]) { g->blocks[b].first = pc; b++; }
            of[pc] = b - 1;
            g->blocks[b - 1].end = pc + 1;
        }
    }
    /* ③ 뒤 변 · 앞 변 */
    {
        uint32_t at = 0;
        for (uint32_t b = 0; b < g->nblocks; b++) {
            uint32_t last = g->blocks[b].end - 1, k = cfg_nexts(code, n, last);
            g->blocks[b].succ_at = at; g->blocks[b].nsucc = k;
            for (uint32_t i = 0; i < k; i++) {
                uint32_t t = of[cfg_next(code, n, last, i)];
                g->succ[at++] = t;
                g->blocks[t].npred++;
            }
        }
        at = 0;
        for (uint32_t b = 0; b < g->nblocks; b++) { g->blocks[b].pred_at = at; at += g->blocks[b].npred; g->blocks[b].npred = 0; }
        for (uint32_t b = 0; b < g->nblocks; b++)
            for (uint32_t i = 0; i < g->blocks[b].nsucc; i++) {
                low_cfg_block *t = &g->blocks[g->succ[g->blocks[b].succ_at + i]];
                g->pred[t->pred_at + t->npred++] = b;
            }
    }
    /* ④ 역후위 차례 (재귀 없는 깊이 우선) */
    {
        uint32_t sp = 0, left = g->nblocks;
        stk[sp++] = 0; color[0] = 1;
        while (sp) {
            uint32_t v = stk[sp - 1];
            if (it[v] < g->blocks[v].nsucc) {
                uint32_t t = g->succ[g->blocks[v].succ_at + it[v]++];
                if (!color[t]) { color[t] = 1; stk[sp++] = t; }
            } else {
                sp--;
                g->order[--left] = v;
                g->blocks[v].rpo = left;
            }
        }
    }
    /* ⑤ 지배 나무 (Cooper · Harvey · Kennedy) */
    for (uint32_t b = 0; b < g->nblocks; b++) g->blocks[b].idom = LOW_CFG_NONE;
    for (bool changed = true; changed; ) {
        changed = false;
        for (uint32_t k = 1; k < g->nblocks; k++) {
            uint32_t v = g->order[k], d = LOW_CFG_NONE;
            const low_cfg_block *bv = &g->blocks[v];
            for (uint32_t i = 0; i < bv->npred; i++) {
                uint32_t p = g->pred[bv->pred_at + i];
                if (p != 0 && g->blocks[p].idom == LOW_CFG_NONE) continue;   /* 아직 셈하지 않은 앞 */
                d = d == LOW_CFG_NONE ? p : cfg_meet(g, p, d);
            }
            if (d != g->blocks[v].idom) { g->blocks[v].idom = d; changed = true; }
        }
    }
    /* ⑥ 루프 머리 · 가약 — 역후위 차례에서 되돌아가는 변(제자리 포함)만 본다 */
    for (uint32_t b = 0; b < g->nblocks; b++)
        for (uint32_t i = 0; i < g->blocks[b].nsucc; i++) {
            uint32_t t = g->succ[g->blocks[b].succ_at + i];
            if (g->blocks[t].rpo > g->blocks[b].rpo) continue;
            if (!cfg_dominates(g, t, b)) g->reducible = false;
            else if (!g->blocks[t].loop_head) { g->blocks[t].loop_head = true; g->nloops++; }
        }
done:
    low_free(seen); low_free(lead); low_free(of); low_free(stk); low_free(it); low_free(color);
    return ok;
}

void low_cfg_free(low_cfgraph_t *g) {
    low_free(g->blocks); low_free(g->succ); low_free(g->pred); low_free(g->order);
    g->blocks = NULL; g->succ = g->pred = g->order = NULL;
    g->nblocks = g->nedges = 0;
}

bool low_cfg_dump(const low_ir_t *ir, low_out_t *out) {
    bool all = true;
    low_puts(out, "cfg 1\n");
    for (proven_size_t q = 0; q < ir->ndefs; q++) {
        const low_ir_def_t *d = &ir->defs[q];
        if (!d->lowered) continue;
        low_puts(out, "func ");
        low_write(out, d->name.ptr, d->name.size);
        low_fpf(out, "/{}", PROVEN_ARG((size_t)d->nparams));
        low_cfgraph_t g;
        if (!low_cfg_build(d->code, d->ncode, &g)) {
            low_fpf(out, " error: {}\n", proven_arg_cstr(g.error));
            all = false;
            low_cfg_free(&g);
            continue;
        }
        low_fpf(out, " blocks {} unreachable {} loops {} reducible {}\n", PROVEN_ARG((unsigned)g.nblocks),
                PROVEN_ARG((unsigned)g.unreachable), PROVEN_ARG((unsigned)g.nloops), proven_arg_cstr(g.reducible ? "yes" : "no"));
        for (uint32_t b = 0; b < g.nblocks; b++) {
            const low_cfg_block *k = &g.blocks[b];
            low_fpf(out, "  b{} [{},{}) rpo {} idom ", PROVEN_ARG((unsigned)b), PROVEN_ARG((unsigned)k->first),
                    PROVEN_ARG((unsigned)k->end), PROVEN_ARG((unsigned)k->rpo));
            if (k->idom == LOW_CFG_NONE) low_putc(out, '-');
            else low_fpf(out, "b{}", PROVEN_ARG((unsigned)k->idom));
            if (k->loop_head) low_puts(out, " loop");
            low_puts(out, " ->");
            for (uint32_t i = 0; i < k->nsucc; i++) low_fpf(out, " b{}", PROVEN_ARG((unsigned)g.succ[k->succ_at + i]));
            low_putc(out, '\n');
        }
        low_cfg_free(&g);
    }
    return all;
}
