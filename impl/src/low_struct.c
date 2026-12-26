/* low_struct — 머리 주석은 low_struct.h. 깊이 겹친 몸에서 C 의 스택을 지키려 되부름 대신 작업 목록을 든다. */
#include <string.h>
#include "low_struct.h"
#include "low_mem.h"
#include "low_fmt.h"

/* 할 일 — 뒤에 넣은 것을 먼저 한다. */
typedef enum { A_TREE, A_BODY, A_TERM, A_BRANCH, A_TOKEN, A_OPEN, A_CLOSE } act_kind;
typedef struct { uint8_t kind, tok; uint32_t a, b; } act;

/* 글 안의 자리: 여는 영역 하나 */
typedef enum { C_FORWARD, C_BACK, C_ARM } ctx_kind;
typedef struct { uint8_t kind; uint32_t target; } ctx;

typedef struct {
    const low_ir_ins_t  *code;
    const low_cfgraph_t *g;
    low_struct_t        *s;
    act    *todo; uint32_t ntodo, captodo;
    ctx    *cx;   uint32_t ncx, capcx;
    /* 블록마다: 뒤에 둘 것(merge) · 루프 뒤에 둘 것(after)의 연결 목록(rpo 오름차순) */
    uint32_t *merge_head, *after_head, *merge_next, *after_next;
    bool failed;
} build;

static bool grow(void **p, uint32_t *cap, uint32_t need, size_t sz) {
    if (need <= *cap) return true;
    uint32_t nc = *cap ? *cap * 2 : 64;
    while (nc < need) nc *= 2;
    void *q = low_realloc(*p, (size_t)*cap * sz, (size_t)nc * sz);
    if (!q) return false;
    *p = q; *cap = nc;
    return true;
}
static void push(build *b, act_kind k, uint8_t tok, uint32_t a, uint32_t c) {
    if (!grow((void **)&b->todo, &b->captodo, b->ntodo + 1, sizeof *b->todo)) { b->failed = true; return; }
    b->todo[b->ntodo++] = (act){ (uint8_t)k, tok, a, c };
}
static void emit(build *b, low_stok_kind k, uint32_t a, uint32_t c) {
    low_struct_t *s = b->s;
    if (!grow((void **)&s->tok, &s->cap, s->n + 1, sizeof *s->tok)) { b->failed = true; return; }
    s->tok[s->n++] = (low_stok){ (uint8_t)k, a, c };
}
static void open_ctx(build *b, ctx_kind k, uint32_t target) {
    if (!grow((void **)&b->cx, &b->capcx, b->ncx + 1, sizeof *b->cx)) { b->failed = true; return; }
    b->cx[b->ncx++] = (ctx){ (uint8_t)k, target };
}

static bool dominates(const low_cfgraph_t *g, uint32_t a, uint32_t x) {
    while (x != LOW_CFG_NONE && g->blocks[x].rpo > g->blocks[a].rpo) x = g->blocks[x].idom;
    return a == x;
}

/* 목록의 것을 «마지막(rpo 큰) 것이 가장 바깥 블록» 이 되게 편다:
 *   BLOCK yk … BLOCK y1 · (안) · END TREE y1 · … · END TREE yk
 * 뒤에 넣은 것을 먼저 하므로 여기서는 뒤의 것부터 넣는다. first 는 감싸지 않고 건너뛴다. */
static void close_list(build *b, const uint32_t *next, uint32_t first) {
    uint32_t n = 0;
    for (uint32_t y = first; y != LOW_CFG_NONE; y = next[y]) n++;
    for (uint32_t i = n; i-- > 0; ) {
        uint32_t y = first;
        for (uint32_t j = 0; j < i; j++) y = next[y];
        push(b, A_TREE, 0, y, 0);
        push(b, A_CLOSE, 0, 0, 0);
    }
}
static void open_list(build *b, const uint32_t *next, uint32_t first) {
    /* 가장 바깥(마지막)이 먼저 열려야 한다 — 뒤에 넣은 것을 먼저 하므로 앞의 것부터 넣는다 */
    for (uint32_t y = first; y != LOW_CFG_NONE; y = next[y]) push(b, A_OPEN, LOW_S_BLOCK, y, 0);
}

static void do_tree(build *b, uint32_t x) {
    if (!b->g->blocks[x].loop_head) { push(b, A_BODY, 0, x, 0); return; }
    uint32_t y0 = b->after_head[x];
    uint32_t rest = y0 == LOW_CFG_NONE ? LOW_CFG_NONE : b->after_next[y0];
    close_list(b, b->after_next, rest);
    if (y0 == LOW_CFG_NONE) push(b, A_TOKEN, LOW_S_UNREACHABLE, 0, 0);
    else push(b, A_TREE, 0, y0, 0);
    push(b, A_CLOSE, 0, 0, 0);                 /* loop */
    push(b, A_TOKEN, LOW_S_NEXT, x, 0);
    push(b, A_CLOSE, 0, 0, 0);                 /* cont */
    push(b, A_BODY, 0, x, 0);
    push(b, A_OPEN, LOW_S_CONT, x, 0);
    push(b, A_OPEN, LOW_S_LOOP, x, y0);
    open_list(b, b->after_next, rest);
}

static void do_body(build *b, uint32_t x) {
    close_list(b, b->merge_next, b->merge_head[x]);
    push(b, A_TERM, 0, x, 0);
    push(b, A_TOKEN, LOW_S_CODE, x, 0);
    open_list(b, b->merge_next, b->merge_head[x]);
}

static void do_term(build *b, uint32_t x) {
    const low_cfg_block *k = &b->g->blocks[x];
    const uint32_t *succ = b->g->succ + k->succ_at;
    const low_ir_ins_t *last = &b->code[k->end - 1];
    switch (last->w) {
    case IRW_RET:   emit(b, LOW_S_RETURN, x, 0); break;
    case IRW_PANIC: emit(b, LOW_S_HALT, x, 0); break;
    case IRW_BRZ:
        if (k->nsucc != 2) { b->s->error = "a brz that runs off the code"; b->failed = true; break; }
        push(b, A_BRANCH, 0, x, succ[0]);      /* if 뒤 — 0 의 목표 */
        push(b, A_CLOSE, 0, 0, 0);
        push(b, A_TOKEN, LOW_S_YIELD, x, 0);
        push(b, A_TOKEN, LOW_S_ELSE, x, 0);
        push(b, A_BRANCH, 0, x, succ[1]);
        push(b, A_OPEN, LOW_S_IF, x, 0);
        break;
    case IRW_SWITCH: {
        uint32_t n = (uint32_t)last->a;
        push(b, A_BRANCH, 0, x, succ[n]);      /* switch 뒤 — 기본 */
        push(b, A_CLOSE, 0, 1, 0);             /* switch — 겹이 아니다 */
        push(b, A_CLOSE, 0, 0, 0);             /* default */
        push(b, A_TOKEN, LOW_S_YIELD, x, 0);
        push(b, A_OPEN, LOW_S_DEFAULT, x, 0);
        for (uint32_t i = n; i-- > 0; ) {
            push(b, A_CLOSE, 0, 0, 0);
            push(b, A_BRANCH, 0, x, succ[i]);
            push(b, A_OPEN, LOW_S_CASE, i, 0);
        }
        push(b, A_OPEN, LOW_S_SWITCH, x, n);
        break;
    }
    default:
        if (k->nsucc != 1) { emit(b, LOW_S_HALT, x, 0); break; }   /* 끝을 지남 */
        push(b, A_BRANCH, 0, x, succ[0]);
    }
}

static void do_branch(build *b, uint32_t from, uint32_t to) {
    const ctx_kind want = dominates(b->g, to, from) ? C_BACK : C_FORWARD;   /* 뒤 변 — 목표가 출발을 지배한다 */
    for (uint32_t k = 0; k < b->ncx; k++) {
        const ctx *c = &b->cx[b->ncx - 1 - k];
        if (c->kind == want && c->target == to) { emit(b, LOW_S_EXIT, to, k); return; }
    }
    if (want == C_BACK) { b->s->error = "a back edge with no enclosing loop"; b->failed = true; return; }
    push(b, A_TREE, 0, to, 0);
}

/* 자연 루프로 «루프 뒤에 둘 것» 을, 앞 변의 수로 «블록 뒤에 둘 것» 을 고른다. */
static bool place(build *b) {
    const low_cfgraph_t *g = b->g;
    uint32_t nb = g->nblocks, nl = g->nloops, W = (nl + 63) / 64;
    uint32_t *heads = (uint32_t *)low_alloc((size_t)(nl ? nl : 1) * sizeof *heads);
    uint64_t *in = (uint64_t *)low_zalloc((size_t)nb * (W ? W : 1), sizeof *in);   /* 블록 → 든 루프들 */
    uint32_t *work = (uint32_t *)low_alloc((size_t)nb * sizeof *work);
    bool ok = heads && in && work;
    if (!ok) goto done;
    {
        uint32_t li = 0;
        for (uint32_t k = 0; k < nb; k++) {            /* rpo 차례 — 바깥 루프가 앞 번호 */
            uint32_t h = g->order[k];
            if (!g->blocks[h].loop_head) continue;
            heads[li] = h;
            const uint64_t bit = (uint64_t)1 << (li % 64);
            const uint32_t w = li / 64;
            uint32_t n = 0;
            in[(size_t)h * W + w] |= bit;
            for (uint32_t i = 0; i < g->blocks[h].npred; i++) {
                uint32_t p = g->pred[g->blocks[h].pred_at + i];
                if (dominates(g, h, p) && !(in[(size_t)p * W + w] & bit)) { in[(size_t)p * W + w] |= bit; work[n++] = p; }
            }
            while (n) {
                uint32_t x = work[--n];
                for (uint32_t i = 0; i < g->blocks[x].npred; i++) {
                    uint32_t p = g->pred[g->blocks[x].pred_at + i];
                    if (!(in[(size_t)p * W + w] & bit)) { in[(size_t)p * W + w] |= bit; work[n++] = p; }
                }
            }
            li++;
        }
    }
    /* rpo 내림차순으로 앞에 붙이면 목록이 오름차순이 된다 */
    for (uint32_t k = nb; k-- > 1; ) {
        uint32_t c = g->order[k], p = g->blocks[c].idom, outer = LOW_CFG_NONE;
        for (uint32_t li = 0; li < nl; li++) {
            const uint64_t bit = (uint64_t)1 << (li % 64);
            if ((in[(size_t)p * W + li / 64] & bit) && !(in[(size_t)c * W + li / 64] & bit)) { outer = heads[li]; break; }
        }
        if (outer != LOW_CFG_NONE) { b->after_next[c] = b->after_head[outer]; b->after_head[outer] = c; continue; }
        uint32_t fwd = 0;
        for (uint32_t i = 0; i < g->blocks[c].npred; i++)
            if (!dominates(g, c, g->pred[g->blocks[c].pred_at + i])) fwd++;
        if (fwd >= 2) { b->merge_next[c] = b->merge_head[p]; b->merge_head[p] = c; }
    }
done:
    low_free(heads); low_free(in); low_free(work);
    return ok;
}

bool low_struct_build(const low_ir_ins_t *code, const low_cfgraph_t *g, low_struct_t *s) {
    memset(s, 0, sizeof *s);
    uint32_t nb = g->nblocks;
    if (!nb) return true;
    if (!g->reducible) { s->error = "an irreducible graph"; return false; }
    build b = { .code = code, .g = g, .s = s };
    uint32_t *lists = (uint32_t *)low_alloc((size_t)nb * 4 * sizeof *lists);
    if (!lists) { s->error = "out of memory"; return false; }
    b.merge_head = lists; b.after_head = lists + nb; b.merge_next = lists + 2 * (size_t)nb; b.after_next = lists + 3 * (size_t)nb;
    for (size_t i = 0; i < (size_t)nb * 4; i++) lists[i] = LOW_CFG_NONE;
    if (!place(&b)) b.failed = true;
    else push(&b, A_TREE, 0, 0, 0);
    while (b.ntodo && !b.failed) {
        act a = b.todo[--b.ntodo];
        switch ((act_kind)a.kind) {
        case A_TREE:   do_tree(&b, a.a); break;
        case A_BODY:   do_body(&b, a.a); break;
        case A_TERM:   do_term(&b, a.a); break;
        case A_BRANCH: do_branch(&b, a.a, a.b); break;
        case A_TOKEN:  emit(&b, (low_stok_kind)a.tok, a.a, a.b); break;
        case A_OPEN: {
            const low_stok_kind k = (low_stok_kind)a.tok;
            emit(&b, k, a.a, a.b);
            if (k == LOW_S_BLOCK) open_ctx(&b, C_FORWARD, a.a);
            else if (k == LOW_S_LOOP) open_ctx(&b, C_FORWARD, a.b);
            else if (k == LOW_S_CONT) open_ctx(&b, C_BACK, a.a);
            else if (k != LOW_S_SWITCH) open_ctx(&b, C_ARM, LOW_CFG_NONE);   /* 갈래(if · case · default)도 `exit` 가 세는 겹 — switch 자체는 영역이 아니다 */
            break;
        }
        case A_CLOSE: emit(&b, LOW_S_END, 0, 0); if (!a.a) b.ncx--; break;
        }
    }
    low_free(b.todo); low_free(b.cx); low_free(lists);
    if (b.failed && !s->error) s->error = "out of memory";
    return !b.failed;
}

void low_struct_free(low_struct_t *s) {
    low_free(s->tok);
    s->tok = NULL; s->n = s->cap = 0;
}

bool low_struct_dump(const low_ir_t *ir, low_out_t *out) {
    bool all = true;
    low_puts(out, "struct 1\n");
    for (proven_size_t q = 0; q < ir->ndefs; q++) {
        const low_ir_def_t *d = &ir->defs[q];
        if (!d->lowered) continue;
        low_puts(out, "func ");
        low_write(out, d->name.ptr, d->name.size);
        low_fpf(out, "/{}", PROVEN_ARG((size_t)d->nparams));
        low_cfgraph_t g;
        low_struct_t s = { 0 };
        if (!low_cfg_build(d->code, d->ncode, &g) || !low_struct_build(d->code, &g, &s)) {
            low_fpf(out, " error: {}\n", proven_arg_cstr(g.error ? g.error : s.error));
            all = false;
        } else {
            low_putc(out, '\n');
            unsigned depth = 1;
            static const char *const word[] = { "block", "loop", "cont", "code", "if", "else", "switch", "case", "default",
                                                "end", "exit", "yield", "next", "return", "halt", "unreachable" };
            for (uint32_t i = 0; i < s.n; i++) {
                const low_stok *t = &s.tok[i];
                if (t->kind == LOW_S_END && depth > 1) depth--;
                low_fpf(out, "{} {}", PROVEN_ARG((unsigned)depth), proven_arg_cstr(word[t->kind]));
                if (t->kind == LOW_S_LOOP) {
                    low_fpf(out, " b{}", PROVEN_ARG((unsigned)t->a));
                    if (t->b != LOW_CFG_NONE) low_fpf(out, " b{}", PROVEN_ARG((unsigned)t->b));
                } else if (t->kind == LOW_S_EXIT) low_fpf(out, " {} b{}", PROVEN_ARG((unsigned)t->b), PROVEN_ARG((unsigned)t->a));
                else if (t->kind == LOW_S_CASE) low_fpf(out, " {}", PROVEN_ARG((unsigned)t->a));
                else if (t->kind == LOW_S_BLOCK || t->kind == LOW_S_CONT || t->kind == LOW_S_CODE) low_fpf(out, " b{}", PROVEN_ARG((unsigned)t->a));
                else if (t->kind == LOW_S_SWITCH) low_fpf(out, " {}", PROVEN_ARG((unsigned)t->b));
                low_putc(out, '\n');
                if (t->kind == LOW_S_BLOCK || t->kind == LOW_S_LOOP || t->kind == LOW_S_CONT || t->kind == LOW_S_IF ||
                    t->kind == LOW_S_SWITCH || t->kind == LOW_S_CASE || t->kind == LOW_S_DEFAULT) depth++;
            }
        }
        low_struct_free(&s);
        low_cfg_free(&g);
    }
    return all;
}
