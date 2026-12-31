// low_ir_range.c — `range` 의 범위를 값이 **들어가는 자리마다** 확인한다 (정본 §6.2.14 (2b) · RFC-0154 §8-46 · 소유자 2026-12-31 «가»).
//
//   전에는 매개변수만 확인했다. `output r` · `let q r y. .` · 구조체의 칸 · `cast r y.` 는 폭이 같으면 범위 밖의 값을 말없이 받았다.
//   ⇒ 하강이 그 자리에서 꼭대기의 값을 두 끝과 견주고 벗어나면 멈춘다. 새 낱말은 없다: `ge` · `le` · `ASSERT`(a = IR_ASSERT_RANGE)로 짜므로
//     VM · C 의 두 길 · lowend 가 이미 아는 것이고, 구간 분석은 출구 검사(a & 1)처럼 증명되면 지운다.
#include "low_ir_priv.h"

static const low_cst_t *rg_type_form(const low_parse_result_t *pr, proven_u8str_view_t w) {
    for (proven_size_t i = 0; pr && i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && is_atom(f->kids[0]) && is_atom(f->kids[1]) &&
            (f->kids[0]->tok.kw == LOW_KW_TYPE || f->kids[0]->tok.kw == LOW_KW_NEWTYPE) && proven_u8str_view_eq(f->kids[1]->tok.lex, w)) return f;
    }
    return NULL;
}
static proven_u8str_view_t rg_bare(proven_u8str_view_t w) {   // `mod.name` → `name`
    for (proven_size_t i = w.size; i-- > 0; ) if (w.ptr[i] == '.') return (proven_u8str_view_t){ w.ptr + i + 1, w.size - i - 1 };
    return w;
}
static bool rg_walk(const low_parse_result_t *pr, const low_cst_t *f, proven_size_t s, proven_size_t e, low_ir_rg_t *g, int depth) {
    if (depth > 24) return false;
    for (proven_size_t i = s; i < e && i < f->nkids; i++) {
        const low_cst_t *n = f->kids[i];
        while (n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
        if (n->kind == LOW_CST_FORM) return rg_walk(pr, n, 0, n->nkids, g, depth + 1);
        if (!is_atom(n)) return false;
        const proven_u8str_view_t w = n->tok.lex;
        if (veq(w, "mut") || veq(w, "owned")) continue;
        if (veq(w, "option") || veq(w, "result")) {
            if (g->nw >= sizeof g->w) return false;
            g->w[g->nw++] = veq(w, "option") ? 1 : 2;
            continue;
        }
        if (veq(w, "range")) {
            const ityp_t t = f->kids[i] == n ? ity_of_decl_c(NULL, f, i, e) : ITY_UNK;
            if (!t.has_rng) return false;
            g->has = true; g->bits = t.bits; g->sign = t.sign; g->lo = t.rlo; g->hi = t.rhi;
            return true;
        }
        if (ity_of_word(w).known) return false;
        const low_cst_t *d = rg_type_form(pr, w);
        if (!d) d = rg_type_form(pr, rg_bare(w));
        return d && rg_walk(pr, d, 2, d->nkids, g, depth + 1);
    }
    return false;
}
low_ir_rg_t ir_rg_of(const low_parse_result_t *pr, const low_cst_t *f, proven_size_t s, proven_size_t e) {
    low_ir_rg_t g = { 0 };
    if (!f || !rg_walk(pr, f, s, e, &g, 0)) g = (low_ir_rg_t){ 0 };
    return g;
}
low_ir_rg_t ir_rg_of_word(const low_parse_result_t *pr, proven_u8str_view_t w) {
    const low_cst_t *d = w.size && !ity_of_word(w).known ? rg_type_form(pr, w) : NULL;
    if (!d && w.size) d = rg_type_form(pr, rg_bare(w));
    return d ? ir_rg_of(pr, d, 2, d->nkids) : (low_ir_rg_t){ 0 };
}

static ityp_t rg_ity(const low_ir_rg_t *g) { return (ityp_t){ true, g->bits, g->sign, false, false, 0, 0 }; }

static void rg_scalar(ir_ctx_t *c, const low_ir_rg_t *g, proven_u32 line) {
    const bool lo = !(g->lo == 0 && !g->sign), hi = !(g->bits < 64 && !g->sign && g->hi == (proven_i64)((1ull << g->bits) - 1));
    if (!lo && !hi) return;
    const proven_size_t t = ir_hidden_local(c, line);
    if (c->failed) return;
    c->locals[t].ty = rg_ity(g);
    ir_emit(c, IRW_STORE, (proven_i64)t);
    if (lo) { ir_emit(c, IRW_LOAD, (proven_i64)t); ir_emit(c, IRW_CONST, g->lo); ir_emit(c, IRW_GE, 0); ir_emit(c, IRW_ASSERT, IR_ASSERT_RANGE); }
    if (hi) { ir_emit(c, IRW_LOAD, (proven_i64)t); ir_emit(c, IRW_CONST, g->hi); ir_emit(c, IRW_LE, 0); ir_emit(c, IRW_ASSERT, IR_ASSERT_RANGE); }
    ir_emit(c, IRW_LOAD, (proven_i64)t);
}
static void rg_at(ir_ctx_t *c, const low_ir_rg_t *g, proven_u8 lvl, proven_u32 line) {
    if (c->failed) return;
    if (lvl >= g->nw) { rg_scalar(c, g, line); return; }
    const proven_size_t t = ir_hidden_local(c, line);
    if (c->failed) return;
    c->locals[t].elem = rg_ity(g);
    ir_emit(c, IRW_STORE, (proven_i64)t);
    ir_emit(c, IRW_LOAD, (proven_i64)t); ir_emit(c, g->w[lvl] == 1 ? IRW_ISSOME : IRW_ISOK, 0);
    const proven_size_t skip = ir_emit(c, IRW_BRZ, 0);
    ir_emit(c, IRW_LOAD, (proven_i64)t); ir_emit(c, g->w[lvl] == 1 ? IRW_SOMEVAL : IRW_OKVAL, 0);
    rg_at(c, g, (proven_u8)(lvl + 1), line);
    if (c->failed) return;
    ir_emit(c, IRW_DROP, 0);
    ir_at(c, skip)->a = (proven_i64)c->code.len;
    ir_emit(c, IRW_LOAD, (proven_i64)t);
}
// 스택 꼭대기의 값이 그 타입의 자리에 들어간다 — 범위를 벗어나면 멈추고, 아니면 값은 꼭대기에 그대로다.
void ir_rg_guard(ir_ctx_t *c, const low_ir_rg_t *g, proven_u32 line) {
    if (!g->has || c->failed || c->rg_busy) return;
    const proven_u8str_view_t nm = (c->tsp && c->tsp <= 64 && !c->tstk_bad) ? c->tnam[c->tsp - 1] : (proven_u8str_view_t){ 0 };
    c->rg_busy = true;
    rg_at(c, g, 0, line);
    c->rg_busy = false;
    if (c->tsp && c->tsp <= 64 && !c->tstk_bad) c->tnam[c->tsp - 1] = nm;
}

// ── 나열 리터럴의 원소 이름 (정본 §6.2.6 (6e)) ─────────────────────────────────
//   `lit array 4 r …` 의 `r` 이 수의 별칭이면 그 수로 옮겨 적는다 — 뒤의 걸음(크기 셈 · 틀 · 상수 풀 · 타입)은 수의 이름만 안다. `r` 이 `range` 면
//   원자의 `tok.aux` 에 그 이름을 남긴다: 검사층이 상수를, 하강이 실행 중의 원소를 그 범위로 잰다. `newtype` 은 풀지 않는다(다른 타입이다).
static proven_u8str_view_t rg_int_word(proven_u8 bits, bool sign) {
    static const char *const u[] = { "u8", "u16", "u32", "u64" }, *const s[] = { "i8", "i16", "i32", "i64" };
    const int k = bits == 8 ? 0 : bits == 16 ? 1 : bits == 32 ? 2 : 3;
    return proven_u8str_view_from_cstr(sign ? s[k] : u[k]);
}
static void rg_lit_walk(const low_parse_result_t *pr, low_cst_t *nd, const low_cst_t *op) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && is_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_LIT && is_atom(nd->kids[1]) &&
        is_atom(nd->kids[2]) && nd->kids[2]->tok.kind == LOW_TOK_IDENT && !nd->kids[2]->tok.aux.size) {
        const bool vec = veq(nd->kids[1]->tok.lex, "vec");
        if ((vec && nd->kids[nd->nkids - 1]->kind != LOW_CST_BLOCK) || veq(nd->kids[1]->tok.lex, "array") || veq(nd->kids[1]->tok.lex, "slice")) {
            const proven_u8str_view_t w0 = nd->kids[2]->tok.lex;
            proven_u8str_view_t w = w0;
            bool shadowed = false;                          // 틀의 타입 인자 이름이면 별칭이 아니다
            for (proven_size_t i = 0; op && i < op->nkids; i++) {
                const low_cst_t *in = op->kids[i];
                if (in->kind == LOW_CST_FORM && in->nkids >= 3 && is_atom(in->kids[0]) && veq(in->kids[0]->tok.lex, "input") && is_atom(in->kids[1]) &&
                    veq(in->kids[1]->tok.lex, "comptime") && is_atom(in->kids[2]) && proven_u8str_view_eq(in->kids[2]->tok.lex, w0)) shadowed = true;
            }
            for (int hop = 0; hop < 24 && !shadowed; hop++) {
                if (ir_field_size(w)) { if (hop) nd->kids[2]->tok.lex = w; break; }
                const low_cst_t *d = rg_type_form(pr, w);
                if (!d) d = rg_type_form(pr, rg_bare(w));
                if (!d || d->kids[0]->tok.kw != LOW_KW_TYPE) break;
                if (d->nkids == 3 && is_atom(d->kids[2])) { w = d->kids[2]->tok.lex; continue; }
                const low_ir_rg_t g = ir_rg_of(pr, d, 2, d->nkids);
                if (g.has && !g.nw && !vec && is_atom(d->kids[2]) && veq(d->kids[2]->tok.lex, "range")) {
                    nd->kids[2]->tok.lex = rg_int_word(g.bits, g.sign);
                    nd->kids[2]->tok.aux = w0;
                }
                break;
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) rg_lit_walk(pr, nd->kids[i], op);
}
void low_lit_elem_alias(low_parse_result_t *pr) {
    bool any = false;
    for (proven_size_t i = 0; pr && i < pr->nforms && !any; i++) {
        const low_cst_t *f = pr->forms[i];
        any = f && f->kind == LOW_CST_FORM && f->nkids >= 3 && is_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_TYPE;
    }
    if (any) for (proven_size_t i = 0; i < pr->nforms; i++) rg_lit_walk(pr, pr->forms[i], pr->forms[i]);
}
