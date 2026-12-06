// low_par.c — RFC-0163: 부르는 쪽이 고르는 나눔 `parallel <op> <인자>. .` (2026-12-01 · W-20261201-2000)
//
// ★ 새 기계를 짓지 않는다(low_dyn.c 와 같은 길). 나누어 불리는 op 마다 감싸개 하나를 짓고, 부름을 그 감싸개의 보통 부름으로 옮겨 적는다:
//     [export] proc <op>::parallel <op 의 입력 · 출력 · requires> effects concurrent [atomic] . do return <op> <입력>… . end .
//   그래서 타입 · 효과 · 권한 · 등급의 검사와 VM 은 아무것도 새로 배우지 않는다. VM 은 감싸개를 그대로 돈다(순차 — 올바른 구현이다, DET-1).
//   나누는 것은 C 백엔드뿐이다: 감싸개의 몸 안에서 <op> 을 부르는 자리를 조각의 부름으로 바꾼다(low_cbe.c `lw_spar_*`).
#include "low_mem.h"
#include "low_cst.h"
#include "low_cst_priv.h"
#include <string.h>

typedef struct {
    low_parser_t p; proven_allocator_t nodes; low_parse_result_t *pr;
    bool *want;                                  // 폼 자리 → 감싸개를 짓는다
} pa_t;
static bool pa_atom(const low_cst_t *n) { return n && n->kind == LOW_CST_ATOM; }
static bool pa_is(const low_cst_t *n, const char *s) { return pa_atom(n) && n->tok.kind == LOW_TOK_IDENT && low_view_eq_cstr(n->tok.lex, s); }
static bool pa_opform(const low_cst_t *f) {
    return f && f->kind == LOW_CST_FORM && f->nkids >= 3 && pa_atom(f->kids[0]) && pa_atom(f->kids[1]) &&
           (f->kids[0]->tok.kw == LOW_KW_FN || f->kids[0]->tok.kw == LOW_KW_PROC);
}
static bool pa_has_clause(const low_cst_t *f) {
    for (proven_size_t i = 2; i < f->nkids; i++) if (pa_is(f->kids[i], "parallel")) return true;
    return false;
}
static low_cst_t *pa_clone(pa_t *c, const low_cst_t *n) {
    low_cst_t *m = low_node(&c->p, n->kind, n->tok);
    if (!m) return NULL;
    low_cst_t keep = *n; keep.kids = NULL; keep.nkids = 0; *m = keep;
    if (n->nkids) {
        m->kids = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *) * n->nkids, alignof(low_cst_t *)).value.ptr;
        if (!m->kids) return NULL;
        for (proven_size_t i = 0; i < n->nkids; i++) if (!(m->kids[i] = pa_clone(c, n->kids[i]))) return NULL;
        m->nkids = n->nkids;
    }
    return m;
}
static proven_u8str_view_t pa_suffix(pa_t *c, proven_u8str_view_t a) {
    proven_u8 *b = (proven_u8 *)c->nodes.alloc_fn(c->nodes.ctx, a.size + 10, 1).value.ptr;
    if (!b) return a;
    memcpy(b, a.ptr, a.size); memcpy(b + a.size, "::parallel", 10);
    return (proven_u8str_view_t){ .ptr = b, .size = a.size + 10 };
}
static low_cst_t *pa_word(pa_t *c, const low_cst_t *model, const char *w, low_kw_t kw) {
    low_token_t t = model->tok;
    t.kind = LOW_TOK_IDENT; t.kw = kw; t.lex = proven_u8str_view_from_cstr(w); t.aux = (proven_u8str_view_t){ 0 };
    return low_node(&c->p, LOW_CST_ATOM, t);
}
// 몸을 걸으며 `parallel <이름>` 을 `<이름>::parallel` 로 옮겨 적는다
static void pa_walk(pa_t *c, low_cst_t *n) {
    if (!n) return;
    for (proven_size_t i = 0; n->kind != LOW_CST_BLOCK && i + 1 < n->nkids; i++) {
        low_cst_t *k = n->kids[i], *o = n->kids[i + 1];
        if (!pa_is(k, "parallel") || !pa_atom(o) || o->tok.kind != LOW_TOK_IDENT) continue;
        // `let parallel u8 …` — 이름 자리는 부름이 아니다
        if (i && pa_atom(n->kids[i - 1]) && (n->kids[i - 1]->tok.kw == LOW_KW_LET || n->kids[i - 1]->tok.kw == LOW_KW_VAR)) continue;
        // `parallel bulk <src> [min N] do … end` 는 분할 일괄 파이프다 (RFC-0165)
        if (pa_is(o, "bulk")) continue;
        proven_u8str_view_t last = low_view_after_last(o->tok.lex, '.');
        bool hit = false;
        for (proven_size_t q = 0; q < c->pr->nforms; q++) {
            const low_cst_t *f = c->pr->forms[q];
            if (pa_opform(f) && proven_u8str_view_eq(f->kids[1]->tok.lex, last) && pa_has_clause(f)) { c->want[q] = true; hit = true; }
        }
        if (!hit) {
            low_pdiag(&c->p, "E-PAR-CALL", "`parallel <op> <arguments>. .` splits a call — the op must carry a `parallel <slice> split .` clause "
                      "(RFC-0163). Call it without `parallel`, or add the clause to the op", k->tok.line, k->tok.col);
            continue;
        }
        o->tok.lex = pa_suffix(c, o->tok.lex);
        for (proven_size_t z = i; z + 1 < n->nkids; z++) n->kids[z] = n->kids[z + 1];
        n->nkids--;
        if (i == 0) n->tok = n->kids[0]->tok;
    }
    for (proven_size_t i = 0; i < n->nkids; i++) pa_walk(c, n->kids[i]);
}
static const low_cst_t *pa_unwrap(const low_cst_t *n) {
    while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
    return n;
}
static bool pa_bulk_body(const low_cst_t *blk, const low_cst_t **out_bulk, bool *out_ret) {
    if (!blk || blk->kind != LOW_CST_BLOCK || blk->nkids < 1 || blk->nkids > 2) return false;
    const low_cst_t *s0 = pa_unwrap(blk->kids[0]);
    if (!s0 || s0->kind != LOW_CST_FORM || s0->nkids < 3) return false;
    if (blk->nkids == 1 && pa_is(s0->kids[0], "bulk")) { *out_bulk = s0; *out_ret = false; return true; }
    if (blk->nkids == 1 && pa_atom(s0->kids[0]) && s0->kids[0]->tok.kw == LOW_KW_RETURN && s0->nkids == 2) {
        const low_cst_t *b = pa_unwrap(s0->kids[1]);
        if (b && b->kind == LOW_CST_FORM && b->nkids >= 3 && pa_is(b->kids[0], "bulk")) {
            *out_bulk = b; *out_ret = true; return true;
        }
    }
    if (blk->nkids == 2 && pa_is(s0->kids[0], "bulk")) {
        const low_cst_t *s1 = blk->kids[1];
        if (s1 && s1->kind == LOW_CST_FORM && s1->nkids == 1 && pa_atom(s1->kids[0]) && s1->kids[0]->tok.kw == LOW_KW_RETURN) {
            *out_bulk = s0; *out_ret = false; return true;
        }
    }
    return false;
}
static low_cst_t *pa_build(pa_t *c, const low_cst_t *f) {
    proven_size_t cap = f->nkids * 2 + 8, nk = 0;
    low_cst_t **k = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *) * cap, alignof(low_cst_t *)).value.ptr;
    low_cst_t **r = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *) * cap, alignof(low_cst_t *)).value.ptr;
    if (!k || !r) return NULL;
    proven_size_t nr = 0;
    const low_cst_t *min_tok = NULL;
    k[nk++] = pa_word(c, f->kids[0], "proc", LOW_KW_PROC);
    k[nk] = pa_clone(c, f->kids[1]); if (!k[nk]) return NULL;
    k[nk]->tok.lex = pa_suffix(c, f->kids[1]->tok.lex); nk++;
    r[nr++] = pa_word(c, f->kids[0], "return", LOW_KW_RETURN);
    r[nr] = pa_clone(c, f->kids[1]); if (!r[nr]) return NULL;
    nr++;
    bool atomic = false, put = false;
    for (proven_size_t i = 2; i + 1 < f->nkids; ) {
        proven_size_t e = i + 1;
        while (e + 1 < f->nkids && !(pa_atom(f->kids[e]) && low_is_clause_word(f->kids[e]->tok.lex) && f->kids[e]->tok.kind == LOW_TOK_IDENT)) e++;
        // 이름 자리의 절 낱말은 없다(E-NAME-CLAUSE)
        bool eff = pa_is(f->kids[i], "effects"), drop = eff || pa_is(f->kids[i], "parallel") || pa_is(f->kids[i], "reduce") ||
             pa_is(f->kids[i], "tests") || pa_is(f->kids[i], "lowdoc") || pa_is(f->kids[i], "satisfies") || pa_is(f->kids[i], "schedule");
        if (pa_is(f->kids[i], "parallel")) {
            for (proven_size_t q = i + 1; q + 1 < e; q++)
                if (pa_is(f->kids[q], "min")) { min_tok = f->kids[q + 1]; break; }
        }
        if (eff) for (proven_size_t q = i + 1; q < e; q++) if (pa_is(f->kids[q], "atomic")) atomic = true;
        if (pa_is(f->kids[i], "input")) {
            proven_size_t q = i + 1;
            while (q < e && pa_is(f->kids[q], "comptime")) q++;
            if (q < e) { if (!(r[nr] = pa_clone(c, f->kids[q]))) return NULL; nr++; }
        }
        // 효과는 출력 바로 뒤다(머리의 차례, 정본 §6.4.1)
        if (!drop) for (proven_size_t q = i; q < e; q++) { if (!(k[nk] = pa_clone(c, f->kids[q]))) return NULL; nk++; }
        if (pa_is(f->kids[i], "output") && !put) {
            put = true;
            k[nk++] = pa_word(c, f->kids[0], "effects", LOW_KW_NONE);
            k[nk++] = pa_word(c, f->kids[0], "concurrent", LOW_KW_NONE);
            for (proven_size_t q = 2; q < f->nkids; q++) if (pa_is(f->kids[q], "effects"))
                for (proven_size_t z = q + 1; z < f->nkids && !(pa_atom(f->kids[z]) && low_is_clause_word(f->kids[z]->tok.lex)); z++) if (pa_is(f->kids[z], "atomic")) atomic = true;
            if (atomic) k[nk++] = pa_word(c, f->kids[0], "atomic", LOW_KW_NONE);
        }
        i = e;
    }
    low_cst_t *blk = low_node(&c->p, LOW_CST_BLOCK, f->kids[f->nkids - 1]->tok);
    low_cst_t *op = low_node(&c->p, LOW_CST_FORM, k[0]->tok);
    if (!blk || !op) return NULL;
    blk->kids = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *) * 2, alignof(low_cst_t *)).value.ptr;
    if (!blk->kids) return NULL;
    const low_cst_t *src_bulk = NULL; bool bulk_ret = false;
    bool is_void = false;
    for (proven_size_t i = 2; i + 1 < f->nkids; i++)
        if (pa_is(f->kids[i], "output") && pa_is(f->kids[i + 1], "void")) { is_void = true; break; }
    if (pa_bulk_body(f->kids[f->nkids - 1], &src_bulk, &bulk_ret)) {
        // ★ RFC-0165 D6 ⓑ — `parallel <slice> split` 몸이 `bulk` 면 감싸개는 `parallel bulk` 로 직접 짠다
        proven_size_t pbcap = src_bulk->nkids + (min_tok ? 3 : 1);
        low_cst_t **pbk = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *) * pbcap, alignof(low_cst_t *)).value.ptr;
        low_cst_t *pbf = low_node(&c->p, LOW_CST_FORM, src_bulk->tok);
        if (!pbk || !pbf) return NULL;
        proven_size_t pbn = 0;
        pbk[pbn++] = pa_word(c, src_bulk->kids[0], "parallel", LOW_KW_NONE);
        for (proven_size_t q = 0; q + 1 < src_bulk->nkids; q++) {
            if (!(pbk[pbn++] = pa_clone(c, src_bulk->kids[q]))) return NULL;
        }
        if (min_tok) {
            pbk[pbn++] = pa_word(c, src_bulk->kids[0], "min", LOW_KW_NONE);
            if (!(pbk[pbn++] = pa_clone(c, min_tok))) return NULL;
        }
        if (!(pbk[pbn++] = pa_clone(c, src_bulk->kids[src_bulk->nkids - 1]))) return NULL;
        pbf->kids = pbk; pbf->nkids = pbn; pbf->closer = LOW_TOK_EOF;
        pbf->tok = pbk[0]->tok; pbf->line = src_bulk->line; pbf->col = src_bulk->col;
        if (bulk_ret) {
            low_cst_t **rk = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *) * 2, alignof(low_cst_t *)).value.ptr;
            low_cst_t *ret = low_node(&c->p, LOW_CST_FORM, r[0]->tok);
            if (!rk || !ret) return NULL;
            rk[0] = r[0]; rk[1] = pbf;
            ret->kids = rk; ret->nkids = 2; ret->closer = LOW_TOK_DOT; ret->line = f->line; ret->col = f->col + 2;
            blk->kids[0] = ret; blk->nkids = 1; blk->line = f->line;
        } else {
            blk->kids[0] = pbf; blk->nkids = 1; blk->line = f->line;
            if (is_void) {
                low_cst_t *fin = low_node(&c->p, LOW_CST_FORM, r[0]->tok);
                low_cst_t **one = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
                if (!fin || !one) return NULL;
                one[0] = r[0]; fin->kids = one; fin->nkids = 1; fin->closer = LOW_TOK_DOT; fin->line = f->line; fin->col = f->col + 2;
                blk->kids[1] = fin; blk->nkids = 2;
            }
        }
    } else {
        low_cst_t *ret = low_node(&c->p, LOW_CST_FORM, r[0]->tok);
        if (!ret) return NULL;
        ret->kids = r; ret->nkids = nr; ret->closer = LOW_TOK_DOT; ret->line = f->line; ret->col = f->col + 2;
        blk->kids[0] = ret; blk->nkids = 1; blk->line = f->line;
        if (is_void) {
            low_cst_t *fin = low_node(&c->p, LOW_CST_FORM, r[0]->tok);
            low_cst_t **one = (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *), alignof(low_cst_t *)).value.ptr;
            if (!fin || !one) return NULL;
            one[0] = r[0]; fin->kids = one; fin->nkids = 1; fin->closer = LOW_TOK_DOT; fin->line = f->line; fin->col = f->col + 2;
            ret->kids = r + 1; ret->nkids = nr - 1; ret->tok = r[1]->tok;
            blk->kids[1] = fin; blk->nkids = 2;
        }
    }
    k[nk++] = blk;
    low_cst_t keep = *f; keep.kids = k; keep.nkids = nk; keep.tok = k[0]->tok; *op = keep;
    return op;
}
void low_par_calls(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, proven_size_t *nforms0) {
    pa_t c = { .p = { .node_alloc = node_alloc, .work = work, .out = pr }, .nodes = node_alloc, .pr = pr };
    c.want = (bool *)work.alloc_fn(work.ctx, pr->nforms + 1, 1).value.ptr;
    if (!c.want) return;
    memset(c.want, 0, pr->nforms + 1);
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2) continue;
        if (pa_opform(f) && pa_is(f->kids[1], "parallel"))
            low_pdiag(&c.p, "E-NAME-CLAUSE", "an op may not be named `parallel` — `parallel <op> <arguments>. .` is a split call (RFC-0163)", f->kids[1]->tok.line, f->kids[1]->tok.col);
        if (pa_opform(f) && pa_is(f->kids[1], "bulk"))
            low_pdiag(&c.p, "E-NAME-CLAUSE", "an op may not be named `bulk` — `bulk <source> do … end` is a bulk pipeline (RFC-0165)", f->kids[1]->tok.line, f->kids[1]->tok.col);
        low_cst_t *b = f->kids[f->nkids - 1];
        if (b && b->kind == LOW_CST_BLOCK) pa_walk(&c, b);
    }
    bool any = false;
    for (proven_size_t i = 0; i < pr->nforms; i++) if (c.want[i]) any = true;
    if (any) {
        proven_array_t nf = PROVEN_ARRAY_INIT(work, low_cst_t *, pr->nforms + 16).value;
        proven_size_t n0 = nforms0 ? *nforms0 : 0, add0 = 0;
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            (void)PROVEN_ARRAY_PUSH(&nf, low_cst_t *, pr->forms[i]);
            if (!c.want[i]) continue;
            low_cst_t *w = pa_build(&c, pr->forms[i]);
            if (w) { (void)PROVEN_ARRAY_PUSH(&nf, low_cst_t *, w); if (i < n0) add0++; }
        }
        pr->forms = (low_cst_t **)nf.data; pr->nforms = nf.len;
        if (nforms0) *nforms0 += add0;
    }
    work.free_fn(work.ctx, c.want);
}

// ══ ★★★ RFC-0171 — `parallel do <문장>* end .` (DET-2 · 2026-12-06 W-20261206-2240) ═══════════════════════════════════
//   블록을 펴서 바깥 블록의 문장으로 둔다. 그래서 갈래의 `let` 은 `end` 뒤에서도 보이고, 이름의 자리를 다루는 걸음(타입 ·
//   소유 · 하강)은 아무것도 새로 배우지 않는다. 갈래라는 것은 `let` 원자의 표시(tok.aux)로만 남는다 — 하강이 그 표시를 읽어
//   갈래의 부름에 비트를 달고(low_ir.h IR_CALL_PD*), 효과 검사가 그 자리를 `concurrent` 로 센다.
//   ★ 여기서 거절하는 것은 글자만으로 정해지는 것뿐이다:
//     · 갈래가 블록 밖으로 나가는 낱말(`return` · `break` · `continue` · `try`) — E-PARDO-ESCAPE
//     · 갈래가 `let` 이 아니다 — E-PARDO-CONFLICT (처리기가 겹치지 않음을 보일 수 없는 모양 — 정본 §6.5.10.1 (4))
//   부름의 모양 · 읽고 쓰는 자리 · 무트랩은 하강과 그 뒤가 본다(모드 — 나무 · `--flat` — 에 기대지 않는 자리).
#define PD_MAXBR 64
static bool pd_is_pardo(const low_cst_t *f) {
    return f && f->kind == LOW_CST_FORM && f->nkids == 2 && pa_is(f->kids[0], "parallel") && f->kids[0]->tok.kw == LOW_KW_NONE &&
           f->kids[1] && f->kids[1]->kind == LOW_CST_BLOCK;
}
static const low_cst_t *pd_escape(const low_cst_t *n) {
    if (!n) return NULL;
    if (n->kind == LOW_CST_ATOM) {
        if (n->tok.kind != LOW_TOK_IDENT) return NULL;
        if (n->tok.kw == LOW_KW_RETURN || n->tok.kw == LOW_KW_BREAK || n->tok.kw == LOW_KW_CONTINUE) return n;
        if (low_view_eq_cstr(n->tok.lex, "try") || low_view_eq_cstr(n->tok.lex, "return") ||
            low_view_eq_cstr(n->tok.lex, "break") || low_view_eq_cstr(n->tok.lex, "continue")) return n;
        return NULL;
    }
    for (proven_size_t i = 0; i < n->nkids; i++) { const low_cst_t *e = pd_escape(n->kids[i]); if (e) return e; }
    return NULL;
}
static void pd_walk(pa_t *c, low_cst_t *n);
static void pd_block(pa_t *c, low_cst_t *b) {
    bool any = false;
    for (proven_size_t i = 0; i < b->nkids; i++) if (pd_is_pardo(b->kids[i])) { any = true; break; }
    if (any) {
        proven_size_t cap = 0;
        for (proven_size_t i = 0; i < b->nkids; i++) cap += pd_is_pardo(b->kids[i]) ? b->kids[i]->kids[1]->nkids : 1;
        low_cst_t **nk = cap ? (low_cst_t **)c->nodes.alloc_fn(c->nodes.ctx, sizeof(low_cst_t *) * cap, alignof(low_cst_t *)).value.ptr : NULL;
        if (cap && !nk) return;
        proven_size_t o = 0;
        for (proven_size_t i = 0; i < b->nkids; i++) {
            low_cst_t *f = b->kids[i];
            if (!pd_is_pardo(f)) { nk[o++] = f; continue; }
            const low_cst_t *blk = f->kids[1];
            const low_token_t *ht = &f->kids[0]->tok;
            bool bad = false;
            const low_cst_t *esc = pd_escape(blk);
            if (esc) {
                low_pdiag(&c->p, "E-PARDO-ESCAPE",
                          "a `parallel do` branch may not leave the block (`return`, `break`, `continue`, `try`) — when one branch "
                          "leaves early, the moment its siblings finish would depend on the schedule. Compute the value in the "
                          "branch and decide after `end` (RFC-0171)", esc->tok.line, esc->tok.col);
                bad = true;
            }
            for (proven_size_t j = 0; !bad && j < blk->nkids; j++) {
                const low_cst_t *s = blk->kids[j];
                if (!(s && s->kind == LOW_CST_FORM && s->nkids && pa_atom(s->kids[0]) && s->kids[0]->tok.kw == LOW_KW_LET)) {
                    low_pdiag(&c->p, "E-PARDO-CONFLICT",
                              "this `parallel do` branch is not a `let` — the compiler cannot show that it stays out of its "
                              "siblings' way, so it does not run it beside them. A branch is `let <name> <type> <fn> <names or "
                              "literals> .` (RFC-0171)", s ? s->tok.line : ht->line, s ? s->tok.col : ht->col);
                    bad = true;
                }
            }
            if (!bad && blk->nkids > PD_MAXBR) {
                low_pdiag(&c->p, "E-PARDO-CONFLICT", "a `parallel do` block holds at most 64 branches (RFC-0171)", ht->line, ht->col);
                bad = true;
            }
            if (bad && blk->nkids) {   // 거절한 블록도 `concurrent` 를 낸 자리로 센다(뒤따르는 «선언만 했다» 경고가 헛말이 되지 않게) — 하강은 이 표시를 안 읽는다
                low_cst_t *s0 = blk->kids[0];
                if (s0 && s0->kind == LOW_CST_FORM && s0->nkids && pa_atom(s0->kids[0]) && !s0->kids[0]->tok.aux.size)
                    s0->kids[0]->tok.aux = proven_u8str_view_from_cstr("pdx");
            }
            for (proven_size_t j = 0; j < blk->nkids; j++) {
                low_cst_t *s = blk->kids[j];
                if (!bad) {
                    const char *m = blk->nkids == 1 ? "pd{}" : j == 0 ? "pd{" : j + 1 == blk->nkids ? "pd}" : "pd|";
                    s->kids[0]->tok.aux = proven_u8str_view_from_cstr(m);
                }
                nk[o++] = s;
            }
        }
        b->kids = nk; b->nkids = o;
    }
    for (proven_size_t i = 0; i < b->nkids; i++) pd_walk(c, b->kids[i]);
}
static void pd_walk(pa_t *c, low_cst_t *n) {
    if (!n) return;
    if (n->kind == LOW_CST_BLOCK) { pd_block(c, n); return; }
    for (proven_size_t i = 0; i < n->nkids; i++) pd_walk(c, n->kids[i]);
}
void low_pardo_flatten(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work) {
    pa_t c = { .p = { .node_alloc = node_alloc, .work = work, .out = pr }, .nodes = node_alloc, .pr = pr };
    for (proven_size_t i = 0; i < pr->nforms; i++) pd_walk(&c, pr->forms[i]);
}
bool low_pardo_effect(const low_token_t *t) {   // 블록의 첫 문장인가(거절된 블록도) — 효과 검사가 `concurrent` 로 센다
    bool o = false;
    if (low_pardo_mark(t, &o, NULL)) return o;
    return t && t->aux.size == 3 && memcmp(t->aux.ptr, "pdx", 3) == 0;
}
bool low_pardo_mark(const low_token_t *t, bool *open, bool *close) {
    if (!t || t->kind != LOW_TOK_IDENT || t->kw != LOW_KW_LET || t->aux.size < 3 || memcmp(t->aux.ptr, "pd", 2) != 0) return false;
    const proven_u8 *a = (const proven_u8 *)t->aux.ptr;
    if (a[2] != '{' && a[2] != '|' && a[2] != '}') return false;   // "pdx" — 거절된 블록(효과만 센다)
    if (open)  *open  = a[2] == '{';
    if (close) *close = a[t->aux.size - 1] == '}';
    return true;
}
