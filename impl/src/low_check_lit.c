// low_check_lit.c — parallel-split, match, arrays, literals, link names, lifetimes, frames, stack bound (see low_check_priv.h).
#include "low_check_priv.h"

// ── ★★★★★ **나눌 수 있는 글의 꼴 — 허용 목록** (2026-12-01 · 결함 노트 parallel-split-answer-differs) ───────────
//
//   앞의 검사(`ck_par_body`)는 **나쁜 것을 찾는다.** 못 찾은 것이 곧 통과였고, 그래서 나눈 답이 순차와 다른 글이
//   열일곱 넘게 지나갔다(첨자 · 길이를 값으로 · 모은 뒤의 셈 · 상수 상한 · 중간에 읽는 누적 · ensures …).
//   DET-1 의 전제는 «걸음이 제 원소만 본다» 하나이므로, **그 전제가 글에서 바로 보이는 꼴만** 받는다. 나머지는 거절한다.
//   ☞ 모르는 꼴이 새로 생기면 조용히 지나가는 것이 아니라 거절된다 — 허용 목록의 뜻이 그것이다.
typedef struct {
    proven_u8str_view_t s2, iv, acc, rop;     // 나누는 슬라이스 · 첨자 · 누적 · reduce 연산(없으면 size 0)
    bool atomic;                              // effects atomic 인 op 인가
    const low_cst_t *const *ops; proven_size_t nops;
    const low_cst_t *loop;                    // 되풀이의 몸(그 안에서 묶은 이름만 `set` 한다)
} ck_pf_t;
static bool pf_is(const low_cst_t *n, proven_u8str_view_t v) {
    return n && n->kind == LOW_CST_ATOM && v.size && proven_u8str_view_eq(n->tok.lex, v);
}
static const low_cst_t *pf_form(const low_cst_t *n) {      // GROUP 을 벗겨 FORM 을 얻는다
    while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
    return n && n->kind == LOW_CST_FORM ? n : NULL;
}
static bool pf_expr(const ck_pf_t *c, const low_cst_t *n) {
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM) {
        proven_u8str_view_t v = n->tok.lex;
        if (pf_is(n, c->s2) || pf_is(n, c->iv) || pf_is(n, c->acc)) return false;
        if (n->tok.kind == LOW_TOK_NUMBER || n->tok.kind == LOW_TOK_STRING) return true;
        if (v.size >= 7 && memcmp(v.ptr, "atomic_", 7) == 0) return false;
        for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == '.') return false;   // 다른 모듈의 op — 순수한지 여기서 모른다
        for (proven_size_t i = 0; i < c->nops; i++)                                       // 순수하지 않은 op 을 부른다
            if (c->ops[i]->nkids >= 2 && c->ops[i]->kids[0]->tok.kw == LOW_KW_PROC && pf_is(c->ops[i]->kids[1], v)) return false;
        return true;
    }
    if (n->kind == LOW_CST_FORM && n->nkids == 3 && ck_atom_is(n->kids[0], "idx") &&
        pf_is(n->kids[1], c->s2) && pf_is(n->kids[2], c->iv)) return true;               // 제 원소
    if (n->kind != LOW_CST_FORM && n->kind != LOW_CST_GROUP) return false;               // 블록 · 접근 사슬은 받지 않는다
    for (proven_size_t i = 0; i < n->nkids; i++) if (!pf_expr(c, n->kids[i])) return false;
    return true;
}
static bool pf_exprs(const ck_pf_t *c, const low_cst_t *f, proven_size_t from) {
    if (from >= f->nkids) return false;
    for (proven_size_t i = from; i < f->nkids; i++) if (!pf_expr(c, f->kids[i])) return false;
    return true;
}
static bool pf_bound_in(const low_cst_t *n, proven_u8str_view_t nm) {     // 이 나무 안에서 let/var 로 묶였는가
    if (!n) return false;
    if (n->kind == LOW_CST_FORM && n->nkids >= 2 && n->kids[0]->kind == LOW_CST_ATOM &&
        (n->kids[0]->tok.kw == LOW_KW_VAR || n->kids[0]->tok.kw == LOW_KW_LET) && pf_is(n->kids[1], nm)) return true;
    for (proven_size_t i = 0; i < n->nkids; i++) if (pf_bound_in(n->kids[i], nm)) return true;
    return false;
}
static bool pf_mentions(const low_cst_t *n, proven_u8str_view_t nm) {
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM) return pf_is(n, nm);
    for (proven_size_t i = 0; i < n->nkids; i++) if (pf_mentions(n->kids[i], nm)) return true;
    return false;
}
// `add i 1` · `expr i + 1`
static bool pf_step(const ck_pf_t *c, const low_cst_t *st) {
    if (st->kind != LOW_CST_FORM || st->nkids != 3 || st->kids[0]->kind != LOW_CST_ATOM ||
        st->kids[0]->tok.kw != LOW_KW_SET || !pf_is(st->kids[1], c->iv)) return false;
    const low_cst_t *g = pf_form(st->kids[2]);
    if (!g) return false;
    if (g->nkids == 3) return ck_atom_is(g->kids[0], "add") && pf_is(g->kids[1], c->iv) && ck_atom_is(g->kids[2], "1");
    return g->nkids == 4 && ck_atom_is(g->kids[0], "expr") && pf_is(g->kids[1], c->iv) &&
           ck_atom_is(g->kids[2], "+") && ck_atom_is(g->kids[3], "1");
}
static bool pf_stmts(const ck_pf_t *c, const low_cst_t *blk, proven_size_t n);
static bool pf_stmt(const ck_pf_t *c, const low_cst_t *st) {
    if (st->kind != LOW_CST_FORM || st->nkids == 0 || st->kids[0]->kind != LOW_CST_ATOM) return false;
    low_kw_t kw = st->kids[0]->tok.kw;
    if (kw == LOW_KW_VAR || kw == LOW_KW_LET) return st->nkids >= 4 && pf_exprs(c, st, 2);
    if (kw == LOW_KW_SET) {
        if (st->nkids != 3) return false;
        const low_cst_t *t = pf_form(st->kids[1]);
        if (t) return t->nkids == 3 && ck_atom_is(t->kids[0], "idx") && pf_is(t->kids[1], c->s2) &&
                      pf_is(t->kids[2], c->iv) && pf_expr(c, st->kids[2]);
        if (st->kids[1]->kind != LOW_CST_ATOM) return false;
        if (c->acc.size && pf_is(st->kids[1], c->acc)) {
            const low_cst_t *g = pf_form(st->kids[2]);
            if (!g || g->nkids < 3) return false;
            if (g->nkids == 3 && pf_is(g->kids[0], c->rop) && pf_is(g->kids[1], c->acc)) return pf_expr(c, g->kids[2]);
            return g->nkids == 4 && veq(c->rop, "add") && ck_atom_is(g->kids[0], "expr") && pf_is(g->kids[1], c->acc) &&
                   ck_atom_is(g->kids[2], "+") && pf_expr(c, g->kids[3]);
        }
        return pf_bound_in(c->loop, st->kids[1]->tok.lex) && pf_expr(c, st->kids[2]);
    }
    if (kw == LOW_KW_IF || kw == LOW_KW_WHILE) {
        bool any = false;
        for (proven_size_t i = 1; i < st->nkids; i++) {
            if (st->kids[i]->kind == LOW_CST_BLOCK) { any = true; if (!pf_stmts(c, st->kids[i], st->kids[i]->nkids)) return false; }
            else if (!pf_expr(c, st->kids[i])) return false;
        }
        return any;
    }
    // 더하기만 하는 원자 연산은 차례가 답을 바꾸지 않는다(읽은 값을 쓰지 않는다 — 식 자리의 `atomic_*` 는 pf_expr 이 거절한다)
    if (c->atomic && ck_atom_is(st->kids[0], "atomic_add")) return pf_exprs(c, st, 1);
    return false;
}
static bool pf_stmts(const ck_pf_t *c, const low_cst_t *blk, proven_size_t n) {
    for (proven_size_t i = 0; i < n; i++) if (!pf_stmt(c, blk->kids[i])) return false;
    return true;
}
static bool ck_flat_mode = false;
void low_check_set_flat(bool on) { ck_flat_mode = on; }
static const char *pf_why(const low_cst_t *f, const low_cst_t *body, proven_u8str_view_t s2, const ck_red_t *reds, proven_size_t nreds,
                          const low_cst_t *const *ops, proven_size_t nops, int *line) {
    ck_pf_t c = { 0 }; c.s2 = s2; c.ops = ops; c.nops = nops;
    *line = f->line;
    for (proven_size_t i = 2; i + 1 < f->nkids; i++) {       // RFC-0163 — `parallel <s> split [min <n>] .`
        if (!ck_atom_is(f->kids[i], "parallel")) continue;
        if (i + 2 >= f->nkids || !ck_atom_is(f->kids[i + 2], "split")) return "the clause is `parallel <slice> split .` or `parallel <slice> split min <count> .`";
        const low_cst_t *a = i + 3 < f->nkids ? f->kids[i + 3] : NULL;
        if (!a || a->kind != LOW_CST_ATOM || low_is_clause_word(a->tok.lex)) break;
        const low_cst_t *n = i + 4 < f->nkids ? f->kids[i + 4] : NULL, *z = i + 5 < f->nkids ? f->kids[i + 5] : NULL;
        bool num = n && n->kind == LOW_CST_ATOM && n->tok.kind == LOW_TOK_NUMBER && n->tok.lex.size <= 18;
        for (proven_size_t q = 0; num && q < n->tok.lex.size; q++) if (n->tok.lex.ptr[q] < '0' || n->tok.lex.ptr[q] > '9') num = false;
        if (num && n->tok.lex.ptr[0] == '0') num = false;
        if (!ck_atom_is(a, "min") || !num || (z && z->kind == LOW_CST_ATOM && !low_is_clause_word(z->tok.lex)))
            return "`min` takes one count, a plain decimal number of elements above zero — `parallel <slice> split min 50000 .`";
        break;
    }
    if (nreds > 1) return "one `reduce` at most";
    if (nreds) { c.acc = reds[0].acc; c.rop = reds[0].op; }
    // ── 머리
    const low_cst_t *outty = NULL; bool sl = false;
    for (proven_size_t i = 2; i + 1 < f->nkids; i++) {
        const low_cst_t *k = f->kids[i];
        if (k->kind == LOW_CST_GROUP || k->kind == LOW_CST_FORM) {
            if (pf_mentions(k, s2)) return "a contract that looks at the split slice would be checked on each piece instead of the whole";
            continue;
        }
        if (k->kind != LOW_CST_ATOM) continue;
        if (ck_atom_is(k, "ensures")) return "an `ensures` would be checked on each piece instead of the whole";
        if (ck_atom_is(k, "output")) outty = f->kids[i + 1];
        if (ck_atom_is(k, "effects"))
            for (proven_size_t j = i + 1; j < f->nkids && f->kids[j]->kind == LOW_CST_ATOM; j++) {
                if (ck_atom_is(f->kids[j], "atomic")) c.atomic = true;
                else if (ck_atom_is(f->kids[j], "none")) continue;
                else if (ck_atom_is(f->kids[j], "parallel") || ck_atom_is(f->kids[j], "reduce") || ck_atom_is(f->kids[j], "requires") ||
                         ck_atom_is(f->kids[j], "access") || ck_atom_is(f->kids[j], "inplace") || ck_atom_is(f->kids[j], "why")) break;
                else return "an op that is split may have no effect but `atomic` — each piece would perform it";
            }
        if (ck_atom_is(k, "input") && pf_is(f->kids[i + 1], s2)) {
            proven_size_t j = i + 2;
            if (j < f->nkids && ck_atom_is(f->kids[j], "mut")) j++;
            sl = j < f->nkids && ck_atom_is(f->kids[j], "slice");
        }
    }
    if (!sl) return "the split input must be a `slice` — a fixed length would be checked on each piece";
    if (!outty || outty->kind != LOW_CST_ATOM) return "the output must be the accumulator's type, `usize` (the length) or `void`";
    // ── 몸: 묶기들 · 되풀이 하나 · return
    proven_size_t li = body->nkids;
    for (proven_size_t i = 0; i < body->nkids; i++) {
        const low_cst_t *st = body->kids[i];
        if (st->kind == LOW_CST_FORM && st->nkids && st->kids[0]->kind == LOW_CST_ATOM && st->kids[0]->tok.kw == LOW_KW_WHILE) { li = i; break; }
    }
    if (li == body->nkids) return "no `while` loop to split";
    const low_cst_t *lp = body->kids[li], *blk = lp->kids[lp->nkids - 1];
    *line = lp->line;
    const low_cst_t *cond = lp->nkids == 3 ? pf_form(lp->kids[1]) : NULL, *len = cond && cond->nkids == 3 ? pf_form(cond->kids[2]) : NULL;
    if (!cond || cond->nkids != 3 || !ck_atom_is(cond->kids[0], "lt") || cond->kids[1]->kind != LOW_CST_ATOM || !len || len->nkids != 2 ||
        !ck_atom_is(len->kids[0], "len") || !pf_is(len->kids[1], s2) || blk->kind != LOW_CST_BLOCK)
        return "the loop must run exactly `while lt <i>. len <slice>. . . do`";
    c.iv = cond->kids[1]->tok.lex; c.loop = blk;
    bool iv0 = false, acc0 = !nreds; const low_cst_t *accty = NULL;
    for (proven_size_t i = 0; i < li; i++) {
        const low_cst_t *st = body->kids[i];
        *line = st->line;
        if (st->kind != LOW_CST_FORM || st->nkids < 4 || st->kids[0]->kind != LOW_CST_ATOM ||
            (st->kids[0]->tok.kw != LOW_KW_VAR && st->kids[0]->tok.kw != LOW_KW_LET))
            return "only `var` and `let` may stand before the loop — anything else would run once per piece";
        const low_cst_t *init = st->kids[st->nkids - 1];
        if (pf_is(st->kids[1], c.iv)) {
            if (st->nkids > 5 || !ck_atom_is(st->kids[2], "usize") || !ck_atom_is(init, "0")) return "the index must start `var <i> usize 0 .`";
            iv0 = true;
        } else if (nreds && pf_is(st->kids[1], c.acc)) {
            if (st->nkids > 5 || init->kind != LOW_CST_ATOM || init->tok.kind != LOW_TOK_NUMBER) return "the accumulator must start from a literal";
            accty = st->kids[2]; acc0 = true;
        } else if (!pf_exprs(&c, st, 2)) return "a binding before the loop may not look at the split slice, its length, the index or the accumulator, nor call a `proc` or another module's op";
    }
    *line = lp->line;
    if (!iv0) return "the index must start `var <i> usize 0 .`";
    if (!acc0) return "the accumulator must be bound before the loop";
    if (nreds) {
        bool u = ck_atom_is(accty, "u8") || ck_atom_is(accty, "u16") || ck_atom_is(accty, "u32") || ck_atom_is(accty, "u64") || ck_atom_is(accty, "usize");
        bool sg = ck_atom_is(accty, "i8") || ck_atom_is(accty, "i16") || ck_atom_is(accty, "i32") || ck_atom_is(accty, "i64");
        if (accty->kind != LOW_CST_ATOM || !pf_is(outty, accty->tok.lex)) return "the accumulator and the output must be the same type";
        if (!u && !(sg && (veq(c.rop, "min") || veq(c.rop, "max") || veq(c.rop, "wrap_add") || veq(c.rop, "wrap_mul"))))
            return "the accumulator must be an unsigned integer up to 64 bits (a signed one only for `min`, `max`, `wrap_add`, and `wrap_mul`) — a signed trapping sum can overflow in one grouping and not in another";
    }
    if (blk->nkids == 0 || !pf_step(&c, blk->kids[blk->nkids - 1])) return "the last statement of the loop must step the index by one, and nothing else may touch it";
    for (proven_size_t i = 0; i + 1 < blk->nkids; i++)
        if (!pf_stmt(&c, blk->kids[i])) {
            *line = blk->kids[i]->line;
            return "a step may read and write only its own element `idx <slice>. <i>.` and names bound inside the loop, gather only with "
                   "`set <acc> <op> <acc>. … .` in the declared operator, and may not leave the loop, use the index or the length as a value, "
                   "read the accumulator, or call a `proc` or another module's op";
        }
    if (li + 2 < body->nkids) { *line = body->kids[li + 1]->line; return "nothing but one `return` may follow the loop — it would run once per piece"; }
    const low_cst_t *rt = li + 1 < body->nkids ? body->kids[li + 1] : NULL;
    if (rt) {
        *line = rt->line;
        if (rt->kind != LOW_CST_FORM || rt->kids[0]->kind != LOW_CST_ATOM || rt->kids[0]->tok.kw != LOW_KW_RETURN) return "nothing but one `return` may follow the loop — it would run once per piece";
        if (nreds) { if (rt->nkids == 2 && pf_is(rt->kids[1], c.acc)) return NULL; return "an op with `reduce` must return the accumulator as it is"; }
        if (rt->nkids == 1 && ck_atom_is(outty, "void")) return NULL;
        const low_cst_t *r = rt->nkids == 2 ? pf_form(rt->kids[1]) : NULL;
        if (r && r->nkids == 2 && ck_atom_is(r->kids[0], "len") && pf_is(r->kids[1], s2) && ck_atom_is(outty, "usize")) return NULL;
        return "without `reduce` the op may return only `len <slice>.` as `usize`, or nothing — each piece's answer is added up";
    }
    return (!nreds && ck_atom_is(outty, "void")) ? NULL : "the op must end with its `return`";
}

void ck_parallel(low_check_result_t *out, const low_cst_t *f, const low_cst_t *const *ops, proven_size_t nops) {
    // parallel 절이 지목한 슬라이스
    proven_u8str_view_t s2 = { 0 }; bool have = false;
    for (proven_size_t i = 2; i + 1 < f->nkids; i++)
        if (f->kids[i]->kind == LOW_CST_ATOM && veq(f->kids[i]->tok.lex, "parallel") &&
            f->kids[i + 1]->kind == LOW_CST_ATOM) { s2 = f->kids[i + 1]->tok.lex; have = true; break; }
    if (!have) return;
    const low_cst_t *body = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) ? f->kids[f->nkids - 1] : NULL;
    if (!body) return;

    // 본문에서 `while lt <i> (len <s>) . do … end` 를 찾는다. 그 밖의 지역은 '바깥' 이다.
    // ★ `reduce <acc> <op> .` 절 — 리덕션 선언. DET-3 가 여기에 걸린다.
    LOW_TABLE(ck_red_t, reds, f->nkids); proven_size_t nreds = 0;
    for (proven_size_t i = 2; i + 2 < f->nkids; i++) {
        if (f->kids[i]->kind != LOW_CST_ATOM || !veq(f->kids[i]->tok.lex, "reduce")) continue;
        if (f->kids[i + 1]->kind != LOW_CST_ATOM || f->kids[i + 2]->kind != LOW_CST_ATOM) continue;
        reds[nreds].acc = f->kids[i + 1]->tok.lex;
        reds[nreds].op  = f->kids[i + 2]->tok.lex;
        // ★★ DET-3: 결합적이지 않은 연산은 **트리를 고정해야** 한다 ⇒ 쪼갤 수 없다.
        if (!ck_assoc_op(reds[nreds].op))
            emit(out, "E-PAR-ASSOC",
                 "this reduction operator is not associative, so the shape of the reduction tree "
                 "changes the result — a split tree is not deterministic "
                 "(★ nonassoc_shape_matters, Qed — docs/proofs/coq/LowentPar.v)", f->line);
        nreds++;
    }

    // ★★★★★ **시작값이 항등원이 아니면 나눈 답이 순차와 다르다** (DET-1 · 결함 노트 #64, 2026-09-16).
    //   조각마다 그 시작값에서 다시 시작하므로 조각 수만큼 더해진다(실측: 순차 121 · 네이티브 621).
    //   결합성은 *모양*을, 항등원은 *시작*을 지킨다 — 둘 다 있어야 한 답이다.
    for (proven_size_t q = 0; q < nreds; q++) {
        const char *want = NULL;
        if (veq(reds[q].op, "add") || veq(reds[q].op, "wrap_add") || veq(reds[q].op, "bit_or") || veq(reds[q].op, "bit_xor")) want = "0";
        else if (veq(reds[q].op, "wrap_mul")) want = "1";
        else if (veq(reds[q].op, "max")) want = "0";
        if (!want) continue;                 // min · bit_and 의 항등원은 폭의 최댓값 — 여기서는 안 본다
        for (proven_size_t i = 0; i < body->nkids; i++) {
            const low_cst_t *st = body->kids[i];
            if (st->kind != LOW_CST_FORM || st->nkids < 5 || st->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw2 = st->kids[0]->tok.kw;
            if (kw2 != LOW_KW_VAR && kw2 != LOW_KW_LET) continue;
            if (st->kids[1]->kind != LOW_CST_ATOM ||
                !proven_u8str_view_eq(st->kids[1]->tok.lex, reds[q].acc)) continue;
            if (veq(reds[q].op, "max") && st->kids[2]->kind == LOW_CST_ATOM &&
                st->kids[2]->tok.lex.size && st->kids[2]->tok.lex.ptr[0] != (proven_u8)0x75) break;
            const low_cst_t *init = st->kids[st->nkids - 1];
            if (init->kind != LOW_CST_ATOM || init->tok.kind != LOW_TOK_NUMBER) break;
            if (!veq(init->tok.lex, want))
                emit(out, "E-PAR-IDENTITY",
                     "the accumulator this reduction starts from is not the IDENTITY of its "
                     "operator, so a split answer is not the sequential one: every piece starts "
                     "again from that value and it is counted once per piece (measured: sequential "
                     "121, native split 621). DET-1 promises a split is bit-identical — that holds "
                     "only from the identity (`add`/`wrap_add`/`bit_or`/`bit_xor` → 0, `wrap_mul` → 1, `max` → 0 on an unsigned "
                     "width). Start from the identity and add the offset once, in the op that calls "
                     "this one", st->line);
            break;
        }
    }

    // ★ RFC-0165 D6 ⓑ — `parallel <slice> split` 몸이 `bulk <slice> do … end` 한 번이면 `while` 없이도 적법하다
    {
        const low_cst_t *bf = NULL;
        if (body->nkids == 1 || (body->nkids == 2 && body->kids[1]->kind == LOW_CST_FORM && body->kids[1]->nkids == 1 &&
                                 ck_atom(body->kids[1]->kids[0]) && body->kids[1]->kids[0]->tok.kw == LOW_KW_RETURN)) {
            const low_cst_t *s0 = body->kids[0];
            while (s0 && s0->kind == LOW_CST_GROUP && s0->nkids == 1) s0 = s0->kids[0];
            if (s0 && s0->kind == LOW_CST_FORM && s0->nkids >= 2 && ck_atom(s0->kids[0]) &&
                s0->kids[0]->tok.kw == LOW_KW_RETURN) {
                s0 = s0->kids[1];
                while (s0 && s0->kind == LOW_CST_GROUP && s0->nkids == 1) s0 = s0->kids[0];
            }
            if (s0 && s0->kind == LOW_CST_FORM && s0->nkids >= 3 && ck_atom(s0->kids[0]) &&
                veq(s0->kids[0]->tok.lex, "bulk") && ck_atom(s0->kids[1]) &&
                proven_u8str_view_eq(s0->kids[1]->tok.lex, s2))
                bf = s0;
        }
        if (bf) {
            warn(out, "W-PAR-OK",
                 "this `bulk` body satisfies the Bernstein conditions and may be split "
                 "(DET-1 proves the parallel result is bit-identical to the sequential one — "
                 "docs/proofs/coq/LowentPar.v). An ordinary call runs it sequentially, which is a VALID "
                 "implementation precisely because of that theorem; `parallel <op> <arguments>. .` splits the call (RFC-0163 · RFC-0165)", f->line);
            return;
        }
    }

    bool found_loop = false, any_err = false;
    proven_size_t before = 0;
    for (proven_size_t i = 0; i < body->nkids; i++) {
        const low_cst_t *st = body->kids[i];
        if (st->kind != LOW_CST_FORM || st->nkids == 0 || st->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = st->kids[0]->tok.kw;
        if ((kw == LOW_KW_VAR || kw == LOW_KW_LET) && st->nkids >= 2 &&
            st->kids[1]->kind == LOW_CST_ATOM) {
            // ★★ DET-3: **부동소수 누산기는 쪼갤 수 없다.** 부동 덧셈은 결합적이지 않다 —
            //   쪼개면 트리 모양이 바뀌고, 결과가 **스케줄에 의존한다.**
            //   (RFC-0053 의 `sum`(Neumaier) 이 순차·결정론적 선택지다.)
            if (st->nkids >= 3 && st->kids[2]->kind == LOW_CST_ATOM) {
                proven_u8str_view_t tw = st->kids[2]->tok.lex;
                if ((veq(tw, "f32") || veq(tw, "f64"))) {
                    proven_u8str_view_t dummy;
                    if (ck_is_reduction(reds, nreds, st->kids[1]->tok.lex, &dummy))
                        emit(out, "E-PAR-FLOAT",
                             "a FLOAT reduction cannot be split: float addition is not associative, "
                             "so the tree shape changes the result and the answer would depend on "
                             "the schedule (★ nonassoc_shape_matters, Qed). Use the sequential "
                             "`sum` (Neumaier) — determinism is part of the meaning, not a detail",
                             st->line);
                }
            }
        }
        if (kw != LOW_KW_WHILE || st->nkids < 3) continue;
        proven_u8str_view_t iv;
        if (!ck_while_lt_iv(st, &iv)) continue;             // 조건: lt <i> (len <s>) — 평평하든 나무든
        const low_cst_t *blk = NULL;
        for (proven_size_t j = 0; j < st->nkids; j++)
            if (st->kids[j]->kind == LOW_CST_BLOCK) blk = st->kids[j];
        if (!blk) continue;
        found_loop = true;
        before = out->diags.len;
        ck_par_body(out, blk, s2, iv, body, i, reds, nreds);
        if (out->diags.len != before) any_err = true;   // ★ 위반이 있으면 OK 라고 말하면 안 된다
    }
    if (any_err) return;
    if (!found_loop)
        // ★★★ **거절한다 — 경고가 아니다** (2026-07-20).
        //
        //   `parallel s split .` 은 *"이 루프를 쪼개도 답이 같다"* 는 **주장**이고, DET-1 이
        //   그것을 증명해 주는 것은 **쪼갤 루프가 실제로 있을 때뿐**이다. 루프를 못 찾으면
        //   도구는 **아무것도 검증하지 않는다** — 그런데 절은 소스에 남아, 읽는 사람에게는
        //   *"검사받았다"* 로 보인다. ⇒ **검사되지 않는 약속이고, 그것이 §0 이 말하는 거짓말이다.**
        //
        //   ★★ 이 저장소는 같은 판단을 이미 두 번 했다: `mailbox unbounded`(진짜로 못 자라는
        //     것을 무한이라 부르지 않는다) · `bounded 0`(닿을 수 없는 약속은 거짓말이다).
        //     **여기만 경고로 남아 있었다.**
        //   ★★★ 그리고 이 경로는 **실제로 물린 적이 있다**: 나무 파싱이 서자 판별기가
        //     `while lt i (len s)` 를 못 알아보고 이 자리로 떨어졌고, 그래서 **거짓말하는
        //     `parallel` 을 정적으로 놓쳤다**(런타임 분할 대조가 잡았다 — golden.sh 가 적어 뒀다).
        //     경고였기 때문에 초록이었고, 초록이었기 때문에 아무도 안 봤다.
        //   ⇒ 쪼갤 루프가 없으면 **절을 지우라**고 말한다. 지우면 잃는 것이 없다 —
        //     검사되지 않던 절이니 뜻이 없었다.
        emit(out, "E-PAR-NOLOOP",
            "the `parallel` clause names a slice, but no `while lt <i> (len <slice>) do … end` "
            "loop was found to split. That clause is a CLAIM — DET-1 proves a split is "
            "bit-identical only when there IS a loop to split — so with no loop the compiler "
            "verifies NOTHING while the annotation still tells every reader it was checked. "
            "An unchecked promise is the lie PRINCIPLES.md §0 is about; the same judgement already "
            "refused `mailbox unbounded` and `bounded 0`. Delete the clause (it means nothing "
            "here) or write the loop it describes", f->line);
    else {
        int line = 0;
        const char *why = ck_flat_mode ? NULL : pf_why(f, body, s2, reds, nreds, ops, nops, &line);
        if (why) { emit(out, "E-PAR-FORM", why, line); return; }
        warn(out, "W-PAR-OK",
             "this loop satisfies the Bernstein conditions and may be split "
             "(DET-1 proves the parallel result is bit-identical to the sequential one — "
             "docs/proofs/coq/LowentPar.v). An ordinary call runs it sequentially, which is a VALID "
             "implementation precisely because of that theorem; `parallel <op> <arguments>. .` splits the call (RFC-0163)", f->line);
    }
}

// ★★ `match` 의 **완전성** — 모든 변형이 다뤄져야 한다.
//   이것이 match 의 값어치다: 나중에 enum 에 변형을 추가하면 **컴파일러가 빠진 곳을 전부
//   찾아 준다.** 그것이 없으면 match 는 그냥 if 사슬이다.
//   (그리고 없는 변형을 case 로 걸면 그것도 잡는다 — 이름이 아무것도 안 가리킨다.)
// ★ MM6 — 이 이름이 **선언된 enum 변형**인가(아니면 P-BIND 후보). pr 의 모든 enum 을 훑는다.
static bool ck_name_is_variant(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t q = 0; q < pr->nforms; q++) {
        const low_cst_t *e = pr->forms[q];
        if (e->kind != LOW_CST_FORM || e->nkids < 3 || e->kids[0]->kind != LOW_CST_ATOM) continue;
        if (e->kids[0]->tok.kw != LOW_KW_ENUM) continue;
        const low_cst_t *b2 = e->kids[e->nkids - 1];
        if (b2->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t v = 0; v < b2->nkids; v++) {
            const low_cst_t *vn = b2->kids[v];
            proven_u8str_view_t nm = (vn->kind == LOW_CST_ATOM) ? vn->tok.lex
                : (vn->kind == LOW_CST_FORM && vn->nkids && vn->kids[0]->kind == LOW_CST_ATOM)
                    ? vn->kids[0]->tok.lex : (proven_u8str_view_t){ 0 };
            if (nm.size && proven_u8str_view_eq(nm, name)) return true;
        }
    }
    return false;
}
// ★ W-20261209-2214 — match 하나의 갈래 이름 · 리터럴 · 구간 표. 전엔 32 · 32 · 64 칸의 스택 배열이었고, 차면 **말없이** 모으기를
//   멈췄다 — 33 번째 `case` 부터 안 보여 «모든 갈래를 다루지 않는다»(E-MATCH-INEXHAUSTIVE)고 프로그램을 탓했다. 이제 그 match 의
//   패턴 수만큼 늘린다(LOW_FIT). 한 번에 한 match 만 쓴다 — 안쪽 블록으로 내려가는 재귀는 이 표를 쓰기 **전에** 끝난다.
typedef struct { proven_i64 lo, hi; } ck_iv_t;
static proven_u8str_view_t *g_ckm_seen, *g_ckm_lit, *g_ckm_nst; static ck_iv_t *g_ckm_iv;
static proven_size_t g_ckm_seen_cap, g_ckm_lit_cap, g_ckm_iv_cap, g_ckm_nst_cap;
// ★ W-20261227-1943 — **적힌 갈래들의 enum 을 고른다.** 전엔 첫 갈래의 이름을 가진 첫 enum 을 집었다: 두 모듈의 오류 enum 이 변형 이름을
//   나누면(`io.io_error` · `files.open_error` 의 `failed`) 남의 변형까지 적으라고 요구하거나, 빠진 갈래를 못 봤다. 이제 적힌 이름을 모두 가진
//   enum 만 후보이고, 여럿이면 `match` 가 보는 값의 타입(부른 op 의 `output`, 이름의 선언)에 적힌 것을 고른다.
static bool ck_enum_has(const low_cst_t *b, proven_u8str_view_t name) {
    for (proven_size_t v = 0; v < b->nkids; v++) {
        const low_cst_t *vn = b->kids[v];
        if (vn->kind == LOW_CST_FORM && vn->nkids) vn = vn->kids[0];
        if (vn->kind == LOW_CST_ATOM && proven_u8str_view_eq(vn->tok.lex, name)) return true;
    }
    return false;
}
static bool ck_says_type(const low_cst_t *f, proven_u8str_view_t ty, proven_u8str_view_t mod) {   // 머리(블록 밖)에 이 타입 이름이 있나
    if (!f || f->kind == LOW_CST_BLOCK) return false;
    if (f->kind == LOW_CST_ATOM) return proven_u8str_view_eq(f->tok.lex, ty) && (!f->qual_mod.size || proven_u8str_view_eq(f->qual_mod, mod));
    for (proven_size_t i = 0; i < f->nkids; i++) if (ck_says_type(f->kids[i], ty, mod)) return true;
    return false;
}
static const low_cst_t *ck_binding_of(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd || nd->kind == LOW_CST_ATOM) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && ck_atom(nd->kids[1]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) && proven_u8str_view_eq(nd->kids[1]->tok.lex, name)) return nd;
    for (proven_size_t i = 0; i < nd->nkids; i++) { const low_cst_t *r = ck_binding_of(nd->kids[i], name); if (r) return r; }
    return NULL;
}
// 적은 변형을 모두 가진 `nth` 번째 enum 선언과 그 모듈(없으면 NULL). `names` 하나만 가진 것도 찾으려면 n = 1.
static const low_cst_t *ck_enum_nth(const low_parse_result_t *pr, const proven_u8str_view_t *names, proven_size_t n, proven_size_t nth, proven_u8str_view_t *mod) {
    *mod = (proven_u8str_view_t){ 0 };
    for (proven_size_t q = 0; q < pr->nforms; q++) {
        const low_cst_t *e = pr->forms[q];
        if (e->kind != LOW_CST_FORM || e->nkids < 2 || !ck_atom(e->kids[0]) || !ck_atom(e->kids[1])) continue;
        if (e->kids[0]->tok.kw == LOW_KW_MODULE) { *mod = e->kids[1]->tok.lex; continue; }
        const low_cst_t *b = e->kids[e->nkids - 1];
        if (e->kids[0]->tok.kw != LOW_KW_ENUM || b->kind != LOW_CST_BLOCK) continue;
        bool all = true;
        for (proven_size_t k = 0; k < n && all; k++) all = ck_enum_has(b, names[k]);
        if (all && nth-- == 0) return e;
    }
    return NULL;
}
static const low_cst_t *ck_enum_of_arms(const low_parse_result_t *pr, const proven_u8str_view_t *names, proven_size_t n,
                                        const low_cst_t *m, const low_cst_t *op) {
    proven_u8str_view_t cm;
    const low_cst_t *e0 = ck_enum_nth(pr, names, n, 0, &cm);
    if (!e0) e0 = ck_enum_nth(pr, names, 1, 0, &cm);
    const low_cst_t *cand0 = e0 ? e0->kids[e0->nkids - 1] : NULL;
    if (!ck_enum_nth(pr, names, n, 1, &cm)) return cand0;      // 하나뿐이면 볼 것이 없다
    const low_cst_t *v = m->kids[1];
    while (v && v->kind == LOW_CST_GROUP && v->nkids == 1) v = v->kids[0];
    const low_cst_t *h = v && v->kind == LOW_CST_FORM && v->nkids ? v->kids[0] : v;
    if (!h || !ck_atom(h)) return cand0;
    const low_cst_t *b0 = h == v ? ck_binding_of(op, h->tok.lex) : NULL;
    const low_cst_t *e;
    for (proven_size_t c = 0; (e = ck_enum_nth(pr, names, n, c, &cm)) != NULL; c++) {
        const proven_u8str_view_t ty = e->kids[1]->tok.lex;
        if (b0) { if (ck_says_type(b0, ty, cm)) return e->kids[e->nkids - 1]; continue; }
        proven_u8str_view_t fm = { 0 };
        for (proven_size_t q = 0; q < pr->nforms; q++) {
            const low_cst_t *g = pr->forms[q];
            if (g->kind != LOW_CST_FORM || g->nkids < 2 || !ck_atom(g->kids[0]) || !ck_atom(g->kids[1])) continue;
            const low_kw_t k = g->kids[0]->tok.kw;
            if (k == LOW_KW_MODULE) { fm = g->kids[1]->tok.lex; continue; }
            if ((k != LOW_KW_FN && k != LOW_KW_PROC) || !proven_u8str_view_eq(g->kids[1]->tok.lex, h->tok.lex)) continue;
            if (h->qual_mod.size && !proven_u8str_view_eq(h->qual_mod, fm)) continue;
            // 그 op 이 적은 이름은 그 op 의 모듈에서 읽는다 — 한정이 없으면 제 모듈의 enum 이어야 한다
            if (ck_says_type(g, ty, cm) && proven_u8str_view_eq(fm, cm)) return e->kids[e->nkids - 1];
        }
    }
    return cand0;
}
void ck_match(low_check_result_t *out, const low_parse_result_t *pr,
                     const low_cst_t *blk, const low_cst_t *op) {
    if (!blk) return;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *m = blk->kids[i];
        // 중첩 블록도 훑는다
        if (m->kind == LOW_CST_FORM)
            for (proven_size_t q = 0; q < m->nkids; q++)
                if (m->kids[q]->kind == LOW_CST_BLOCK) ck_match(out, pr, m->kids[q], op);
        if (m->kind != LOW_CST_FORM || m->nkids < 2 || m->kids[0]->kind != LOW_CST_ATOM) continue;
        if (m->kids[0]->tok.kw != LOW_KW_MATCH) continue;

        // ★ 명세형: `match <x> do  case <v> . do … end  …  end` — case 들이 **블록 안**에 있다.
        //   (do 를 빠뜨린 모양은 IR 이 거부한다 — 그 경우 case 들이 형제가 되고 뒤의 `end` 가
        //    바깥 블록을 조용히 닫는다. 진짜 프로그램을 쓰자마자 무한 루프로 드러났다.)
        proven_size_t ck_cap = 1;   // 이 match 의 패턴 수의 위 끝(arm 마다 자식 수의 합)
        if (m->kids[m->nkids - 1]->kind == LOW_CST_BLOCK)
            for (proven_size_t q = 0; q < m->kids[m->nkids - 1]->nkids; q++) ck_cap += m->kids[m->nkids - 1]->kids[q]->nkids;
        LOW_FIT(g_ckm_seen, g_ckm_seen_cap, ck_cap); LOW_FIT(g_ckm_lit, g_ckm_lit_cap, ck_cap); LOW_FIT(g_ckm_iv, g_ckm_iv_cap, ck_cap); LOW_FIT(g_ckm_nst, g_ckm_nst_cap, 4 * ck_cap);
        proven_u8str_view_t *seen = g_ckm_seen; proven_size_t nseen = 0;
        bool has_wild = false; proven_i64 wild_line = 0;   // ★ MM1: 와일드카드 `_` catch-all
        // ★ MM2: 리터럴 패턴 (정수/bool). enum 변형과 **도메인이 다르다**(무한 int vs 유한 bool/enum).
        proven_u8str_view_t *litseen = g_ckm_lit; proven_size_t nlit = 0;
        bool lit_int = false, lit_bool = false, bt = false, bf = false;
        // ★ MM3b: option/result 패턴 도메인(유한 2-변형). some/none · ok/error.
        bool opt_dom = false, has_some = false, has_none = false, has_ok = false, has_err = false;
        // ★ MM7b — 바깥 꼬리표(ok · error · some · none)마다 **안쪽 패턴**을 모은다.
        struct { bool some, none, wild; proven_u8str_view_t *var; proven_size_t nvar; } nst[4];   // ★ var 는 전엔 16 칸(같은 병 — W-20261209-2214)
        memset(nst, 0, sizeof nst);
        for (int t_ = 0; t_ < 4; t_++) nst[t_].var = g_ckm_nst + (proven_size_t)t_ * ck_cap;
        bool saw_case = false;   // ★ MM6 — 이 match 에 case arm 이 하나라도 있었나(가드-only 미망라 판정용)
        ck_iv_t *iv = g_ckm_iv; proven_size_t niv = 0;   // ★ MM4 — 정수 리터럴·범위 구간
        const low_cst_t *arms = m->kids[m->nkids - 1];
        if (arms->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t q = 0; q < arms->nkids && nseen < ck_cap; q++) {
            const low_cst_t *a2 = arms->kids[q];
            if (a2->kind != LOW_CST_FORM || a2->nkids < 1) continue;
            // ★ `else` 가지는 **한 겹 더 싸여 온다**(`FORM[end] > FORM[end] > ATOM else`) —
            //   앞선 `case` 가 닫히는 자리에 붙기 때문이다. 벗겨 내고 본다.
            if (a2->kids[0]->kind == LOW_CST_FORM && a2->kids[0]->nkids >= 1 &&
                a2->kids[0]->kids[0]->kind == LOW_CST_ATOM &&
                a2->kids[0]->kids[0]->tok.kw == LOW_KW_ELSE)
                a2 = a2->kids[0];
            if (a2->nkids < 2 || a2->kids[0]->kind != LOW_CST_ATOM) continue;
            // ★★ **`match` 안의 `else` 는 나머지를 받는 자리다**(정본 A.7 문법 · §6.5.4(6) · 결함 #81).
            //   부록 A.7 의 문법과 미망라 진단문이 둘 다 `else` 를 권하는데 이 층이 그것을 세지
            //   않아, 권하는 대로 쓴 글이 같은 진단을 다시 받았다. 문법이 받는 것을 검사가
            //   모르면 그 문법은 없는 것이다.
            if (a2->kids[0]->tok.kw == LOW_KW_ELSE) {
                if (has_wild)
                    emit(out, "E-MATCH-REDUNDANT",
                         "this `else` comes after an arm that already matches everything — it is DEAD "
                         "CODE (RFC-0020 §6.4). A `match` has one catch-all", a2->kids[0]->tok.line);
                else { has_wild = true; wild_line = a2->kids[0]->tok.line; }
                continue;
            }
            if (a2->kids[0]->tok.kw != LOW_KW_CASE) continue;
            saw_case = true;
            // ★★ **MM6: 가드 `when`** — 가드가 있는 arm 은 망라에 **기여하지 않는다**(가드가 거짓일 수
            //   있으므로 그 변형/값을 덮는다고 보증 못 한다, RFC-0020 §6.4). seen 에 더하지 않고 넘어간다
            //   — 그래서 가드만 있는 match 는 여전히 `_`/else 를 요구한다(보수적·건전).
            {
                bool arm_guarded = false;
                for (proven_size_t j = 2; j + 1 < a2->nkids; j++)
                    if (a2->kids[j]->kind == LOW_CST_ATOM && veq(a2->kids[j]->tok.lex, "when")) { arm_guarded = true; break; }
                if (arm_guarded) continue;
            }
            // ★★ **MM5: or-패턴** `case a or b or c .` — 각 서브패턴을 도메인에 더한다. 안 그러면
            //   `case red or green` 이 green 을 안 세어 **거짓 미망라**가 난다.
            {
                bool arm_is_or = false;
                for (proven_size_t j = 2; j + 1 < a2->nkids; j++)
                    if (a2->kids[j]->kind == LOW_CST_ATOM && veq(a2->kids[j]->tok.lex, "or")) { arm_is_or = true; break; }
                if (arm_is_or) {
                    if (has_wild) {
                        emit(out, "E-MATCH-REDUNDANT",
                             "this `case` comes AFTER a `_` (wildcard) arm — it can never run (RFC-0020 §6.4)",
                             a2->kids[1]->tok.line);
                        continue;
                    }
                    // ★ MM5 — 각 브랜치의 **헤드만** 도메인에 센다(뒤 원자는 페이로드 바인딩이라 건너뛴다).
                    bool head = true;
                    for (proven_size_t j = 1; j + 1 < a2->nkids && nseen < ck_cap; j++) {
                        if (a2->kids[j]->kind != LOW_CST_ATOM) { head = false; continue; }
                        proven_u8str_view_t sp = a2->kids[j]->tok.lex;
                        if (veq(sp, "or")) { head = true; continue; }
                        if (!head) continue;   // 바인딩 이름 — 건너뛴다
                        head = false;          // 이 원자가 헤드; 다음 `or` 까지는 바인딩
                        if (ck_is_int_lit(sp)) { lit_int = true; continue; }
                        if (veq(sp, "true")) { bt = true; lit_bool = true; continue; }
                        if (veq(sp, "false")) { bf = true; lit_bool = true; continue; }
                        // 변형: 중복 검사 후 seen 에 더한다.
                        bool dup = false;
                        for (proven_size_t s = 0; s < nseen; s++)
                            if (proven_u8str_view_eq(seen[s], sp)) { dup = true; break; }
                        if (dup)
                            emit(out, "E-MATCH-REDUNDANT",
                                 "an or-pattern branch names a variant an earlier arm already handles — "
                                 "DEAD CODE (RFC-0020 §6.4)", a2->kids[j]->tok.line);
                        else seen[nseen++] = sp;
                    }
                    continue;
                }
            }
            if (a2->kids[1]->kind == LOW_CST_ATOM) {
                proven_u8str_view_t v2 = a2->kids[1]->tok.lex;
                // ★★ **와일드카드 `_`** (RFC-0020 P-WILD · RFC-0081 MM1) = catch-all: 나머지를 전부 덮어
                //   망라를 채운다. 그러나 catch-all **뒤의 arm 은 죽은 코드**다(앞의 `_` 가 늘 이긴다) —
                //   중복=에러 규율(§6.4)을 그대로 적용한다.
                if (veq(v2, "_")) {
                    if (has_wild)
                        emit(out, "E-MATCH-REDUNDANT",
                             "a second `_` (wildcard) arm — the first `_` already matches everything, so "
                             "this one is DEAD CODE (RFC-0020 §6.4)", a2->kids[1]->tok.line);
                    else { has_wild = true; wild_line = a2->kids[1]->tok.line; }
                    continue;
                }
                // ★ catch-all 뒤의 어떤 arm 도 도달불가다.
                if (has_wild) {
                    emit(out, "E-MATCH-REDUNDANT",
                         "this `case` comes AFTER a `_` (wildcard) arm — the wildcard already matched, so "
                         "this arm can never run. A dead arm is an error here, not a warning (RFC-0020 §6.4)",
                         a2->kids[1]->tok.line);
                    continue;
                }
                // ★★ **MM4: 범위 패턴** `case lo to hi .` — 정수 도메인에 기여. 구간 [lo,hi] 를 기록해
                //   타입 전 도메인을 타일하면 `_` 없이 망라(아래 타일 검사).
                if (a2->nkids >= 4 && a2->kids[2]->kind == LOW_CST_ATOM && veq(a2->kids[2]->tok.lex, "to")) {
                    lit_int = true;
                    proven_i64 lo, hi;
                    if (ck_int_val(a2->kids[1]->tok.lex, &lo) && ck_int_val(a2->kids[3]->tok.lex, &hi) && lo <= hi && niv < ck_cap)
                        { iv[niv].lo = lo; iv[niv].hi = hi; niv++; }
                    continue;
                }
                // ★★ **MM2: 정수 리터럴 패턴** — enum 변형이 아니라 값 비교. 같은 리터럴 재등장 = 죽은 코드.
                if (ck_is_int_lit(v2)) {
                    lit_int = true;
                    bool dup = false;
                    for (proven_size_t s = 0; s < nlit; s++)
                        if (proven_u8str_view_eq(litseen[s], v2)) { dup = true; break; }
                    if (dup)
                        emit(out, "E-MATCH-REDUNDANT",
                             "this `case` matches an integer literal an earlier arm already handles — "
                             "DEAD CODE (the first arm wins). A redundant arm is an error, not a warning "
                             "(RFC-0020 §6.4)", a2->kids[1]->tok.line);
                    else if (nlit < ck_cap) litseen[nlit++] = v2;
                    proven_i64 lv;
                    if (ck_int_val(v2, &lv) && niv < ck_cap) { iv[niv].lo = lv; iv[niv].hi = lv; niv++; }
                    continue;
                }
                // ★★ **MM2: bool 리터럴 패턴** — 유한 도메인 {true,false}.
                if (veq(v2, "true") || veq(v2, "false")) {
                    lit_bool = true;
                    bool istrue = veq(v2, "true");
                    if ((istrue && bt) || (!istrue && bf))
                        emit(out, "E-MATCH-REDUNDANT",
                             "this `case` matches a bool literal an earlier arm already handles — DEAD "
                             "CODE (RFC-0020 §6.4)", a2->kids[1]->tok.line);
                    else if (istrue) bt = true; else bf = true;
                    continue;
                }
                // ★★ **MM3b: option/result 패턴** — some/none/ok/error 는 내장 2-변형이다(P-BIND 아님).
                if (veq(v2, "some") || veq(v2, "none") || veq(v2, "ok") || veq(v2, "error")) {
                    // ★ MM7 — **중첩** arm(`case ok (some x)`·`case ok none`)은 내부 패턴이 있어 단순
                    //   opt_dom 추적으로 망라·중복을 표현할 수 없다. 보수적으로 **기여 안 함**(가드 arm 처럼) —
                    //   그래서 중첩 match 는 `_`/명시 덮기를 요구한다(건전·과대근사). 중첩 = kids[2]가
                    //   GROUP 이거나 내부가 option/result 원자.
                    bool nested = false;
                    if (a2->nkids >= 4) {
                        const low_cst_t *sub = a2->kids[2];
                        if (sub->kind == LOW_CST_GROUP) nested = true;
                        else if (sub->kind == LOW_CST_ATOM) {
                            proven_u8str_view_t s2 = sub->tok.lex;
                            if (veq(s2, "some") || veq(s2, "none") || veq(s2, "ok") || veq(s2, "error")) nested = true;
                            // ★ `case error <갈래>` 의 이름이 **선언된 갈래**면 그것은 묶음이
                            //   아니라 안쪽 패턴이다(결함 노트 #52) — 망라도 그렇게 센다.
                            else if (ck_name_is_variant(pr, s2)) nested = true;
                        }
                    }
                    // ★★ **MM7b — 중첩도 센다**(결함 노트 #42, 2026-09-16). 전에는 중첩 arm 을
                    //   통째로 건너뛰어, `case ok (some x)` · `case ok none` · `case error bad` 처럼
                    //   **빠짐없이 가른 match** 가 `_` 를 요구받았다. 쓸모없는 `_` 는 나중에 갈래가
                    //   늘어도 아무 말을 안 하므로, 그것을 강요하는 것은 망라 검사를 **끄게 만든다.**
                    //   ⇒ 바깥 꼬리표마다 안쪽 패턴을 모아, 그 안쪽이 스스로 망라면 바깥을 덮은 것으로 센다.
                    if (nested) {
                        proven_size_t oi = veq(v2, "ok") ? 0 : veq(v2, "error") ? 1
                                         : veq(v2, "some") ? 2 : 3;
                        const low_cst_t *sub = a2->kids[2];
                        // ★ 묶음은 한 겹 더 싸여 온다 — `GROUP > FORM > ATOM <머리>`.
                        const low_cst_t *ih = NULL;
                        if (sub->kind == LOW_CST_ATOM) ih = sub;
                        else if (sub->kind == LOW_CST_GROUP && sub->nkids) {
                            const low_cst_t *g = sub->kids[0];
                            if (g->kind == LOW_CST_ATOM) ih = g;
                            else if (g->kind == LOW_CST_FORM && g->nkids &&
                                     g->kids[0]->kind == LOW_CST_ATOM) ih = g->kids[0];
                        }
                        if (ih) {
                            proven_u8str_view_t iv2 = ih->tok.lex;
                            opt_dom = true;
                            if (veq(iv2, "_")) nst[oi].wild = true;
                            else if (veq(iv2, "some")) nst[oi].some = true;
                            else if (veq(iv2, "none")) nst[oi].none = true;
                            else if (ck_name_is_variant(pr, iv2)) {
                                if (nst[oi].nvar < ck_cap) nst[oi].var[nst[oi].nvar++] = iv2;
                            } else nst[oi].wild = true;   // 맨 이름 = 묶음 ⇒ 나머지를 다 받는다
                        }
                        continue;
                    }
                    opt_dom = true;
                    bool *slot = veq(v2, "some") ? &has_some : veq(v2, "none") ? &has_none
                              : veq(v2, "ok") ? &has_ok : &has_err;
                    if (*slot)
                        emit(out, "E-MATCH-REDUNDANT",
                             "this option/result case is already handled by an earlier arm — DEAD CODE "
                             "(RFC-0020 §6.4)", a2->kids[1]->tok.line);
                    else *slot = true;
                    continue;
                }
                /* ★★★★★ **맨 이름은 언제나 갈래다** (2026-09-03, 소유자 결정 A).
                 *
                 *   그전에는 여기가 MM6: P-BIND 였다 — 갈래도 리터럴도 아닌 한 이름을
                 *   **전체를 잡는 묶음**으로 읽었다. 그래서 갈래 이름을 오타 내면
                 *   「이름이 틀렸다」가 아니라 **모든 것을 잡는 갈래**가 됐고,
                 *   `match` 의 가장 값진 성질인 **빠짐 검사까지 만족**시켰다.
                 *   나중에 갈래를 하나 더 늘려도 아무 말이 없었다 — 그 오타 갈래가
                 *   새 갈래까지 삼키기 때문이다.
                 *
                 *   ⇒ 맨 이름이 선언된 갈래가 아니면 **거절한다.** 무엇이든 잡으려면
                 *     `_` 를 쓴다(그 철자는 이미 「아무거나」로 정해져 있다 — §6.4.11).
                 *   실측(2026-09-03): 저장소 전체에서 갈래가 아닌 맨 이름을 `case` 에
                 *     쓴 자리는 **0** — 이 조임의 비용은 0 이다.
                 *   ☞ *컴파일러가 가장 쉽게 잡을 수 있는 잘못을 잡지 못하는 자리가
                 *     있으면, 그 자리는 규칙이 아니라 구멍이다.* */
                /* ★ **`true`·`false` 는 갈래가 아니지만 값이다** — 참거짓은 유한
                 *   도메인이므로 둘을 다 적으면 `_` 없이도 망라가 된다(골든이 그것을
                 *   지킨다). 맨 이름을 조이며 이 정당한 자리를 물었고, 골든이 잡았다.
                 *   ☞ *조일 때는 조이는 것이 무엇을 함께 잡는지 본다 — 그것을 보는
                 *     눈이 시험이다.* */
                if (veq(v2, "true") || veq(v2, "false")) {
                    lit_int = true;
                    continue;
                }
                /* ★ **뒤에 이름이 더 오면 그것은 해체다** — `case point x a y b .` 는
                 *   짜임 `point` 를 풀어 칸을 묶는 자리이고(MM8), `case val x .` 는 값을
                 *   지닌 갈래를 푸는 자리다(MM3).
                 *   ★★ 처음에는 여기서 `continue` 했는데, 그러면 **정상 갈래까지 세지
                 *     못해** 망라 검사가 무너졌다(정본 §6.6 의 예제가 곧바로 빨개졌다).
                 *     예외는 「이 조임을 건너뛴다」이지 「이 arm 을 없는 셈 친다」가 아니다.
                 *   ☞ *조일 때는 조이는 것이 무엇을 함께 잡는지 본다 — 골든과 정본이
                 *     그것을 세 번 알려 줬다(참거짓 · 해체 · 망라).* */
                /* ★ 해체는 **이름 뒤에 또 이름이 오는가**로 가른다. `nkids` 로 세면
                 *   몸(do…end)이 함께 세어져 보통 갈래도 3 이 된다 — 처음에 그렇게
                 *   써서 망라 검사를 무너뜨렸다(정본 예제가 잡았다).
                 *   ☞ *셈으로 가르기 전에 그 셈이 무엇을 포함하는지 본다.* */
                bool destructuring = (a2->nkids > 2 && a2->kids[2]->kind == LOW_CST_ATOM);
                if (!destructuring && !ck_name_is_variant(pr, v2)) {
                    emit(out, "E-MATCH-UNDEF",
                         "this `case` names something that is not a declared enum variant. A bare "
                         "name here is a VARIANT, not a binding — if you meant \"anything\", write "
                         "`_`. (Before 2026-09-03 a typo here silently became a catch-all and "
                         "satisfied the exhaustiveness check, which is exactly the kind of quiet "
                         "wrongness this language exists to refuse.)",
                         a2->kids[1]->tok.line);
                    continue;
                }
                // ★★ **중복 arm 은 도달불가 = 에러** (RFC-0020 §4 D3·§6.4 RED — Rust 의 warning 보다 엄격).
                //   같은 변형을 두 번 다루면 뒤 arm 은 **죽은 코드**다(앞 arm 이 늘 이긴다). 망라·미정의
                //   변형은 이미 잡는데, 도달불가만 조용히 통과했다. `case red … case red` 를 거절한다.
                bool dup = false;
                for (proven_size_t s = 0; s < nseen; s++)
                    if (proven_u8str_view_eq(seen[s], v2)) { dup = true; break; }
                if (dup)
                    emit(out, "E-MATCH-REDUNDANT",
                         "this `case` names a variant an earlier arm already handles — it is DEAD "
                         "CODE (the first arm always wins). A redundant arm is an ERROR here, not a "
                         "warning: a match you cannot read top-to-bottom as 'each variant once' hides "
                         "a bug (RFC-0020 §6.4). Remove it — or one of the two is a typo for another "
                         "variant", a2->kids[1]->tok.line);
                else
                    seen[nseen++] = v2;
            }
        }
        // ★ MM7b — 안쪽이 스스로 망라면 바깥 꼬리표를 덮은 것으로 센다.
        for (proven_size_t oi = 0; oi < 4; oi++) {
            bool full = nst[oi].wild || (nst[oi].some && nst[oi].none);
            if (!full && nst[oi].nvar) {
                // 갈래들이 속한 열거를 찾아 **그 갈래를 다 적었는가** 를 본다.
                const low_cst_t *eb2 = ck_enum_of_arms(pr, nst[oi].var, nst[oi].nvar, m, op);
                if (eb2) {
                    bool all = true;
                    for (proven_size_t v = 0; v < eb2->nkids && all; v++) {
                        const low_cst_t *vn = eb2->kids[v];
                        proven_u8str_view_t nm = (vn->kind == LOW_CST_ATOM) ? vn->tok.lex
                            : (vn->kind == LOW_CST_FORM && vn->nkids && vn->kids[0]->kind == LOW_CST_ATOM)
                                ? vn->kids[0]->tok.lex : (proven_u8str_view_t){ 0 };
                        if (!nm.size) continue;
                        bool got = false;
                        for (proven_size_t z = 0; z < nst[oi].nvar; z++)
                            if (proven_u8str_view_eq(nst[oi].var[z], nm)) { got = true; break; }
                        if (!got) all = false;
                    }
                    full = all;
                }
            }
            if (!full) continue;
            if (oi == 0) has_ok = true; else if (oi == 1) has_err = true;
            else if (oi == 2) has_some = true; else has_none = true;
        }
        // ★★ **MM3b: option/result 도메인 망라** (유한 2-변형: some&none · ok&error, 아니면 `_`).
        if (opt_dom) {
            bool full = (has_some && has_none) || (has_ok && has_err);
            if (full) {
                if (has_wild)
                    emit(out, "E-MATCH-REDUNDANT",
                         "this `_` is unreachable — both cases of the option/result are already handled "
                         "(RFC-0020 §6.4)", wild_line);
            } else if (!has_wild)
                emit(out, "E-MATCH-INEXHAUSTIVE",
                     "this `match` on an option/result does not handle every case — add the missing "
                     "`case some`/`case none` (option) or `case ok`/`case error` (result), or a `_` wildcard",
                     m->line);
            continue;
        }
        // ★★ **MM2: 리터럴 도메인 망라** (변형과 섞이지 않은 순수 리터럴 match).
        if (lit_int || lit_bool) {
            if (lit_bool && !lit_int) {
                // bool = 유한 {true,false}: 둘 다 or `_` 여야 망라.
                if (bt && bf) {
                    if (has_wild)
                        emit(out, "E-MATCH-REDUNDANT",
                             "this `_` (wildcard) is unreachable — both `true` and `false` are already "
                             "handled, so the wildcard covers nothing (RFC-0020 §6.4)", wild_line);
                } else if (!has_wild)
                    emit(out, "E-MATCH-INEXHAUSTIVE",
                         "this `match` on a bool does not handle every case — add the missing "
                         "`case true` / `case false`, or a `case _ .` wildcard", m->line);
            } else {
                // ★★ **MM4 타일 망라**: scrutinee 가 부호없는 정수 타입이고, 구간들이 **전 도메인을
                //   타일**하면(빈틈 0) `_` 없이도 망라다. 겹치면 죽은 코드(REDUNDANT). 타입을 못 읽거나
                //   빈틈이 있으면 `_` 필수(보수적).
                bool tiled = false;
                proven_u8 w = 0;
                if (m->nkids == 3 && ck_atom(m->kids[1])) w = ck_uint_width_of(op, m->kids[1]->tok.lex);
                if (w && niv > 0) {
                    // 구간 정렬(삽입정렬 — 최대 64, 필드별 이동)
                    for (proven_size_t a = 1; a < niv; a++) {
                        proven_i64 klo = iv[a].lo, khi = iv[a].hi; proven_size_t b = a;
                        while (b > 0 && iv[b-1].lo > klo) { iv[b].lo = iv[b-1].lo; iv[b].hi = iv[b-1].hi; b--; }
                        iv[b].lo = klo; iv[b].hi = khi;
                    }
                    proven_u64 domainmax = (w >= 64) ? ~0ull : ((1ull << w) - 1);
                    proven_i64 expect = 0; bool overlap = false, gap = false;
                    for (proven_size_t a = 0; a < niv; a++) {
                        if ((proven_u64)iv[a].lo > (proven_u64)expect) { gap = true; break; }      // 빈틈
                        if (iv[a].lo < expect) overlap = true;                                     // 겹침
                        if ((proven_u64)iv[a].hi >= (proven_u64)expect) expect = (proven_i64)((proven_u64)iv[a].hi + 1);
                    }
                    if (!gap && (proven_u64)(expect - 1) >= domainmax) tiled = true;
                    if (overlap)
                        emit(out, "E-MATCH-REDUNDANT",
                             "two arms of this `match` cover overlapping integer ranges — the later "
                             "overlap is partly DEAD CODE (RFC-0020 §6.4). Make the ranges disjoint", m->line);
                }
                if (!has_wild && !tiled)
                    emit(out, "E-MATCH-INEXHAUSTIVE",
                         "this `match` on an integer is not exhaustive — the literals/ranges leave a gap, "
                         "so a `case _ .` wildcard (or `else`) is required, OR the ranges must TILE the "
                         "whole domain of the scrutinee's type (e.g. `0 to 127` + `128 to 255` on a u8) "
                         "(RFC-0020 §6.4; MM4 tiling)", m->line);
                else if (has_wild && tiled)
                    emit(out, "E-MATCH-REDUNDANT",
                         "this `_` (wildcard) is unreachable — the ranges already TILE the whole domain "
                         "of the scrutinee's type, so nothing is left (RFC-0081 MM4)", wild_line);
            }
            continue;   // 리터럴 도메인은 enum 검사를 건너뛴다
        }
        // ★★ **MM6: 가드-only match 미망라** — case arm 이 있었으나 **모두 가드**여서 아무 도메인도
        //   덮지 않고, catch-all 도 없으면 → 매칭이 없을 때 조용히 fall-through 한다. RFC-0020 은
        //   match 를 **항상 망라**로 규정하므로 `_`/else 를 요구한다.
        if (saw_case && !has_wild && nseen == 0 && !lit_int && !lit_bool && !opt_dom) {
            emit(out, "E-MATCH-INEXHAUSTIVE",
                 "every arm of this `match` is guarded (`when …`), so none is guaranteed to run — a "
                 "`match` is always exhaustive (RFC-0020 §6.4), add a `case _ .` (or an unguarded arm) "
                 "to cover the case where every guard is false", m->line);
            continue;
        }
        if (!nseen) continue;   // 순수 `_`(변형 없음) = 무엇에나 붙는 망라 catch-all — 검사할 enum 없음

        // 그 변형들이 속한 enum 을 찾는다
        const low_cst_t *eb = ck_enum_of_arms(pr, seen, nseen, m, op);
        if (!eb) {
            /* ★ 첫 갈래 이름으로 **열거를 못 찾았다.** 그것이 오타일 수도 있고,
             *   짜임 해체(`case point x a y b .`)일 수도 있다 — 뒤엣것은 열거가 아니므로
             *   여기서 못 찾는 것이 정상이다. 위쪽 arm 고리가 이미 오타를 잡으므로
             *   (2026-09-03 소유자 결정 A), 여기서는 **조용히 넘어간다.**
             *   ☞ *같은 잘못을 두 자리에서 물면, 그중 하나는 엉뚱한 것을 문다.* */
            continue;
        }
        // ★ 모든 변형이 다뤄졌는가. `_` 가 있으면 나머지를 catch-all 이 덮으니 미망라를 묻지 않는다.
        proven_size_t total = 0, covered = 0;
        for (proven_size_t v = 0; v < eb->nkids; v++) {
            const low_cst_t *vn = eb->kids[v];
            proven_u8str_view_t nm = (vn->kind == LOW_CST_ATOM) ? vn->tok.lex
                : (vn->kind == LOW_CST_FORM && vn->nkids && vn->kids[0]->kind == LOW_CST_ATOM)
                    ? vn->kids[0]->tok.lex : (proven_u8str_view_t){ 0 };
            if (!nm.size) continue;
            total++;
            bool got = false;
            for (proven_size_t q = 0; q < nseen; q++)
                if (proven_u8str_view_eq(seen[q], nm)) { got = true; break; }
            if (got) covered++;
            else if (!has_wild)
                emit(out, "E-MATCH-INEXHAUSTIVE",
                     "this `match` does not handle every variant of the enum — add the missing "
                     "`case` (that exhaustiveness is what a `match` buys you over an if-chain: "
                     "add a variant later and the compiler finds every place that must change), "
                     "or add a `case _ .` wildcard to cover the rest", m->line);
        }
        // ★ `_` 가 **덮을 게 없으면**(모든 변형이 이미 명시로 다뤄짐) 그 와일드카드는 죽은 코드다.
        //   중복=에러 규율: 아무것도 안 하는 catch-all 은 결정이 아니라 실수다(Rust 도 unreachable 경고).
        if (has_wild && total > 0 && covered == total)
            emit(out, "E-MATCH-REDUNDANT",
                 "this `_` (wildcard) arm is unreachable — every variant of the enum is already "
                 "handled by an explicit `case`, so the wildcard covers nothing. Remove it (RFC-0020 §6.4)",
                 wild_line);
        // ★ 그리고 case 가 그 enum 에 **없는** 변형을 걸면 잡는다
        for (proven_size_t q = 0; q < nseen; q++) {
            bool in_enum = false;
            for (proven_size_t v = 0; v < eb->nkids; v++) {
                const low_cst_t *vn = eb->kids[v];
                proven_u8str_view_t nm = (vn->kind == LOW_CST_ATOM) ? vn->tok.lex
                    : (vn->kind == LOW_CST_FORM && vn->nkids && vn->kids[0]->kind == LOW_CST_ATOM)
                        ? vn->kids[0]->tok.lex : (proven_u8str_view_t){ 0 };
                if (nm.size && proven_u8str_view_eq(nm, seen[q])) { in_enum = true; break; }
            }
            if (!in_enum)
                emit(out, "E-MATCH-UNDEF",
                     "this `case` names a variant that the enum does not contain", m->line);
        }
    }
}

// ★ `stack_new <region> capacity <n>` — region 이름은 **선언된 region 파라미터**여야 한다.
//   IR 은 그 이름을 **지운다**(VM 풀이 아레나를 대신한다). 그래서 아무것도 안 가리켜도
//   조용히 통과했다 — 선언된 이름인데 아무도 확인하지 않았다.
//   지운다는 것이 **검사하지 않아도 된다**는 뜻은 아니다.
bool ck_is_region_param(const low_cst_t *f, proven_u8str_view_t name) {
    for (proven_size_t j = 2; j + 2 < f->nkids; j++) {
        if (f->kids[j]->kind != LOW_CST_ATOM || !veq(f->kids[j]->tok.lex, "input")) continue;
        if (f->kids[j + 1]->kind != LOW_CST_ATOM ||
            !proven_u8str_view_eq(f->kids[j + 1]->tok.lex, name)) continue;
        // 타입 낱말에 `region` 이 있어야 한다
        for (proven_size_t q = j + 2; q < f->nkids && f->kids[q]->kind == LOW_CST_ATOM; q++) {
            if (ck_clause_word(f->kids[q]->tok.lex)) break;
            if (veq(f->kids[q]->tok.lex, "region")) return true;
        }
        return false;
    }
    return false;
}
// ★★★★★ **슬라이스로의 배타 수정 참조는 서술자 갈아끼우기 말고 아무것도 더 주지 않는다**
//   (2026-08-13, 소유자 결정 D0(c)). `mut slice` 를 그냥 넘기면 **원소는 이미 쓸 수 있다**
//   (서술자는 값으로 복사되지만 가리키는 바이트는 같다). 그러니 `mut ref slice` 가 더 주는
//   능력은 **호출자의 서술자 자체를 바꾸는 것** 하나뿐이고, 그것이 곧 창이다:
//     proc shrink input p mut ref slice u8 . do set p (subslice p 0 0) . end
//   호출자 본문에는 대입이 없는데 길이가 바뀐다 — 분석은 그것을 못 보고 색인 검사를 지웠다
//   (VM 이 E-VM-ANALYSIS 로 고발, 네이티브는 침묵). D0(a) 가 사실을 죽여 **건전성은 회복**했고,
//   이 검사는 그 **창 자체를 닫는다**: 길이가 달라지는 것은 **반환값으로** 말한다.
//   ★ 막는 것은 `mut ref` 도 아니고 `mut slice` 도 아니다 — **둘의 조합**뿐이다.
//   ☞ 저장소 전체(lib · tests)에 이 조합은 **한 번도 없었다** — 능력을 뺏는 것이 아니라
//     쓰이지 않는 위험한 자리를 닫는 것이다.
void ck_mref_slice(low_check_result_t *out, const low_cst_t *f) {
    for (proven_size_t j = 0; j + 1 < f->nkids; j++) {
        if (f->kids[j]->kind != LOW_CST_ATOM) continue;
        // ★ 철자가 **둘**이다: 선언에서는 `mut ref slice …`, 식에서는 `mut_ref …`.
        //   한쪽만 보면 반쪽만 막힌다 — 실제로 첫 판이 그랬다(선언형을 못 봤다).
        proven_size_t tw = 0;
        if (veq(f->kids[j]->tok.lex, "mut_ref")) tw = j + 1;
        else if (veq(f->kids[j]->tok.lex, "mut") && j + 2 < f->nkids &&
                 f->kids[j + 1]->kind == LOW_CST_ATOM && veq(f->kids[j + 1]->tok.lex, "ref"))
            tw = j + 2;
        else continue;
        const low_cst_t *nx = f->kids[tw];
        if (nx->kind == LOW_CST_ATOM && veq(nx->tok.lex, "slice"))
            emit(out, "E-MREF-SLICE",
                 "`mut ref slice` gives nothing that `mut slice` does not — the elements are "
                 "already writable through a plain `mut slice` (the descriptor is copied, the "
                 "bytes are shared). The ONLY thing it adds is replacing the caller's descriptor, "
                 "which silently changes the length behind the caller's back. Say the new slice "
                 "with a RETURN VALUE instead (the windows through which someone "
                 "else can change your local are listed, and this one is closed)",
                 f->kids[j]->tok.line);
    }
}

// ★★★ **남은 `array` 는 거절이다** (정본 §6.2.6 (1) · 2026-09-14). 입력 자리의 `array N T` 는 `using` 패스가
//   `slice T` + `requires eq (len x) N .` 으로 바꿔 적었다(`low_using.c`). 여기까지 남은 `array` 는 둘 중 하나다:
//   ① 차례가 틀렸다(`array 4 u64` — 정본은 `array <타입> <개수>`, RFC-0132 C12) · ② 입력이 아닌 자리(출력·지역·칸·별칭)라
//   **길이를 지킬 곳이 없다**. 전엔 둘 다 `slice` 로 조용히 읽혔다 — 길이를 버린 채로.
static bool ck_elem_sized(proven_u8str_view_t t) {
    return veq(t, "u8") || veq(t, "i8") || veq(t, "u16") || veq(t, "i16") || veq(t, "u32") || veq(t, "i32") || veq(t, "u64") ||
           veq(t, "i64") || veq(t, "usize") || veq(t, "idiff") || veq(t, "f32") || veq(t, "f64") || veq(t, "bool") ||
           veq(t, "u128") || veq(t, "i128");   // ★ RFC-0151 §9.4.1 — 16 바이트(대상이 갖는지는 ck_int128 이 본다)
}
static unsigned ck_elem_bytes(proven_u8str_view_t t) {
    return veq(t, "u16") || veq(t, "i16") ? 2 : veq(t, "u32") || veq(t, "i32") || veq(t, "f32") ? 4 :
           veq(t, "usize") || veq(t, "idiff") ? (unsigned)(low_ir_target()->addr_bits / 8) :   // RFC-0149 L5
           veq(t, "u64") || veq(t, "i64") || veq(t, "f64") ? 8 : veq(t, "u128") || veq(t, "i128") ? 16 : 1;
}
// ★★ RFC-0132 T2b-3b (C5 · N1 · N2) — **구조체의 배열 칸** `body array u8 16 .` 은 받는다: 길이가 타입에 있으니 칸이 제
//   바이트를 가진다(구조체를 값으로 베끼면 그 바이트도 베껴진다). 원소는 크기 있는 수·`bool`. 원소가 구조체이거나 배열인 칸은
//   아직 짓지 않았다(`E-LIT-UNBUILT`). 한 구조체의 배열 칸 바이트 합은 틀 한도와 같은 규칙(N2 — `E-FRAME-SIZE`).
static bool ck_struct_array_field(low_check_result_t *out, const low_cst_t *fld, unsigned long long *bytes) {
    if (!(fld->kind == LOW_CST_FORM && fld->nkids >= 2 && ck_atom(fld->kids[0]) && ck_atom(fld->kids[1]) && veq(fld->kids[1]->tok.lex, "array")))
        return false;
    const low_cst_t *t = fld->nkids > 2 ? fld->kids[2] : NULL, *n = fld->nkids > 3 ? fld->kids[3] : NULL;
    // ★ RFC-0155 §8-3 — 배열 안의 배열 칸 `g array 2 array 3 u8 .`(안쪽 꼴 `array (array u8 3) 2`): 원소가 크기 있는 수 · bool 인 줄이다
    //   ★ RFC-0155 §8-6 (2026-10-30) — 줄이 다시 줄이어도 된다(`g array 2 array 3 array 4 u8 .`): 겹마다 크기를 곱한다.
    if (t && n && t->kind == LOW_CST_GROUP && t->nkids == 1 && ck_atom(n) && n->tok.kind == LOW_TOK_NUMBER) {
        unsigned long long cn = strtoull((const char *)n->tok.lex.ptr, NULL, 0), per = 1;
        bool zero = false;
        const low_cst_t *rf = t;
        for (;;) {
            while (rf->kind == LOW_CST_GROUP && rf->nkids == 1) rf = rf->kids[0];
            if (!(rf->kind == LOW_CST_FORM && rf->nkids == 3 && ck_atom(rf->kids[0]) && veq(rf->kids[0]->tok.lex, "array") &&
                  ck_atom(rf->kids[2]) && rf->kids[2]->tok.kind == LOW_TOK_NUMBER)) { rf = NULL; break; }
            unsigned long long cm = strtoull((const char *)rf->kids[2]->tok.lex.ptr, NULL, 0);
            if (!cm) zero = true;
            per *= cm ? cm : 1;
            if (ck_atom(rf->kids[1])) { if (!ck_elem_sized(rf->kids[1]->tok.lex)) rf = NULL; break; }
            rf = rf->kids[1];
        }
        if (!rf) {
            emit(out, "E-LIT-UNBUILT", "an array field holds sized numbers, `bool` or rows of them (`array 2 array 3 u8` · `array 2 array 3 array 4 u8`) — "
                 "an array of structs is not built yet", fld->kids[1]->tok.line);
            return true;
        }
        if (!cn || zero) { emit(out, "E-TYPE-ARRAY", "an array field holds at least one element — `array 0 <type>` has nothing to keep", fld->kids[1]->tok.line); return true; }
        *bytes += cn * per * ck_elem_bytes(rf->kids[1]->tok.lex);
        return true;
    }
    if (t && n && ck_atom(t) && ck_atom(n) && n->tok.kind == LOW_TOK_NUMBER && t->tok.kind == LOW_TOK_IDENT && !ck_elem_sized(t->tok.lex)) {
        emit(out, "E-LIT-UNBUILT", "an array field whose elements are structs is not built yet (RFC-0132 T2b-3) — "
             "today the elements are sized numbers, `bool` or rows of them (`array 2 array 3 u8`)", fld->kids[1]->tok.line);
        return true;
    }
    if (!(t && n && ck_atom(t) && ck_atom(n) && n->tok.kind == LOW_TOK_NUMBER)) return false;   // 모양이 틀리면 아래의 거절이 말한다
    unsigned long long cnt = strtoull((const char *)n->tok.lex.ptr, NULL, 0);
    if (cnt == 0) {
        emit(out, "E-TYPE-ARRAY", "an array field holds at least one element — `array 0 <type>` has nothing to keep", fld->kids[1]->tok.line);
        return true;
    }
    *bytes += cnt * ck_elem_bytes(t->tok.lex);
    return true;
}
// 두 타입 마디가 같은 타입을 적는가(괄호 한 겹은 벗긴다 · 낱말은 글자로).
static bool ck_same_ty(const low_cst_t *a, const low_cst_t *b) {
    while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
    while (b && b->kind == LOW_CST_GROUP && b->nkids == 1) b = b->kids[0];
    if (!a || !b || a->kind != b->kind || a->nkids != b->nkids) return false;
    if (a->kind == LOW_CST_ATOM) return proven_u8str_view_eq(a->tok.lex, b->tok.lex);
    for (proven_size_t i = 0; i < a->nkids; i++) if (!ck_same_ty(a->kids[i], b->kids[i])) return false;
    return true;
}
// 줄 타입 `array <원소> <m>`(괄호는 벗겨도 안 벗겨도) — 원소는 크기 있는 수 · bool, 또는 다시 줄(RFC-0155 §8-6 · 세 겹 이상).
static bool ck_row_type(const low_cst_t *rt) {
    while (rt && rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
    if (!(rt && rt->kind == LOW_CST_FORM && rt->nkids == 3 && ck_atom(rt->kids[0]) && veq(rt->kids[0]->tok.lex, "array") &&
          ck_atom(rt->kids[2]) && rt->kids[2]->tok.kind == LOW_TOK_NUMBER)) return false;
    return ck_atom(rt->kids[1]) ? ck_elem_sized(rt->kids[1]->tok.lex) : ck_row_type(rt->kids[1]);
}
bool ck_array_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_STRUCT &&
        nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) {
        const low_cst_t *blk = nd->kids[nd->nkids - 1];
        unsigned long long bytes = 0;
        bool hit = false;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            if (ck_struct_array_field(out, blk->kids[j], &bytes)) continue;
            if (blk->kids[j]->kind != LOW_CST_ATOM && ck_array_walk(out, blk->kids[j])) hit = true;
        }
        if (bytes > low_lbuf_max())
            emit(out, "E-FRAME-SIZE", "this struct's array fields hold more bytes than one value may (RFC-0132 N2 — the same "
                 "rule as a frame): copying the struct copies them all. Keep a large table outside and hold a slice to it", nd->line);
        return hit;
    }
    for (proven_size_t j = 0; j < nd->nkids; j++) {
        const low_cst_t *k = nd->kids[j];
        if (k->kind == LOW_CST_ATOM && k->tok.kind == LOW_TOK_IDENT && veq(k->tok.lex, "array")) {
            const low_cst_t *nx = (j + 1 < nd->nkids) ? nd->kids[j + 1] : NULL;
            bool lit_next = nx && nx->kind == LOW_CST_ATOM && nx->tok.kind == LOW_TOK_NUMBER;
            emit(out, "E-TYPE-ARRAY",
                 !lit_next
                   ? "a fixed-length `array <count> <type>` is accepted as an op INPUT (its length is checked at entry) and "
                     "as a STRUCT FIELD (the record keeps the bytes). In an output, a local type or an alias the length "
                     "would have nowhere to be kept (it used to be dropped silently). Take `slice <type>` and "
                     "state the length in a contract (`requires eq (len x) N .`), or build a local with `var buf lit array …`"
                   : "`array` is written `array <count> <type>` — the length as a literal first, then the element type "
                     "(`array 4 u64`, the same order as `vec 4 u32`; RFC-0155 §8-2, 2026-10-29). `array u64 4` is the old order",
                 k->tok.line ? k->tok.line : nd->line);
            return true;
        }
        // ★ 원소 나열 리터럴(`lit array T N …`)의 `array` 는 **값의 타입**이다 — 길이를 리터럴이 쥔다(RFC-0132 T2b-1).
        if (k->kind == LOW_CST_FORM && k->nkids && k->kids[0]->kind == LOW_CST_ATOM && k->kids[0]->tok.kw == LOW_KW_LIT) continue;
        // ★ RFC-0155 §5.3 — `view_array (array T M) b` 의 `(array T M)` 은 **줄의 타입**이다(결과는 `slice (array T M)`) — 값 자리만 본다.
        if (k->kind == LOW_CST_FORM && k->nkids == 3 && ck_atom(k->kids[0]) && veq(k->kids[0]->tok.lex, "view_array") && k->kids[1]->kind != LOW_CST_ATOM) {
            if (k->kids[2]->kind != LOW_CST_ATOM && ck_array_walk(out, k->kids[2])) return true;
            continue;
        }
        if (k->kind == LOW_CST_ATOM && veq(k->tok.lex, "view_array") && j + 1 < nd->nkids && nd->kids[j + 1]->kind != LOW_CST_ATOM) { j++; continue; }   // 평평한 꼴
        // ★ RFC-0132 §13.10 — `slice (array T M)` 는 줄의 슬라이스다(줄 길이를 타입이 쥔다 — 소유자 결정 «줄 보기»).
        if (k->kind == LOW_CST_ATOM && veq(k->tok.lex, "slice") && j + 1 < nd->nkids && nd->kids[j + 1]->kind != LOW_CST_ATOM) {
            const low_cst_t *rt = nd->kids[j + 1];
            while (rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
            if (ck_row_type(rt)) { j++; continue; }
        }
        if (k->kind != LOW_CST_ATOM && ck_array_walk(out, k)) return true;
    }
    return false;
}

// ★★ RFC-0132 T2b-1 — **원소 나열 리터럴을 번역 시점에 가린다**: `lit array T N v… [_] .` · `lit slice T v… .`.
//   · 개수(E-LIT-COUNT): 배열은 원소 수가 N 과 같거나, 모자라면 끝이 `_`(나머지 칸 0) 여야 한다. 넘치면 거절.
//     `_` 는 끝에만, 슬라이스에는 없다(슬라이스의 길이는 원소 수다). 길이 N 은 정수 리터럴이다.
//   · 폭(E-TYPE-WIDTH): 원소가 T 에 들어가야 한다 — 부호 없는 T 에 음수도 안 된다(X-0074 의 교훈: 폭 검사를
//     빠져나가는 리터럴이 없어야 한다). bool 원소는 `true`/`false` 만.
//   · 아직 없는 것(E-LIT-UNBUILT): 칸 골라 채우기(`do … end`) · `lit vec` · 크기 없는 원소 타입 — T2b-3 에서 짓는다.
//     정직하게 거절하고 무엇이 아직인지 말한다. 실행 중 원소는 T2b-2 에서 지었다(틀 안 자리, `ck_lit_frames`).
static bool ck_lit_elem_fits(proven_u8str_view_t ty, proven_u8str_view_t num) {
    bool neg = num.size && num.ptr[0] == '-';
    proven_u8str_view_t mag = neg ? (proven_u8str_view_t){ .ptr = num.ptr + 1, .size = num.size - 1 } : num;
    for (proven_size_t i = 0; i < mag.size; i++) if (mag.ptr[i] == '.' || mag.ptr[i] == 'e' || mag.ptr[i] == 'E') {
        if (!(mag.size > 1 && mag.ptr[0] == '0' && (mag.ptr[1] == 'x' || mag.ptr[1] == 'X'))) return false;   // 소수는 정수 원소가 아니다
    }
    // 크기를 unsigned 128 없이 잰다: 부호 없는 64 비트로 읽고, 넘치면 맞지 않는다.
    unsigned long long v = 0; int base = 10; proven_size_t i = 0;
    if (mag.size > 2 && mag.ptr[0] == '0' && (mag.ptr[1] == 'x' || mag.ptr[1] == 'X')) { base = 16; i = 2; }
    else if (mag.size > 2 && mag.ptr[0] == '0' && (mag.ptr[1] == 'b' || mag.ptr[1] == 'B')) { base = 2; i = 2; }
    for (; i < mag.size; i++) {
        char ch = (char)mag.ptr[i]; if (ch == '_') continue;
        int d = (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : 99;
        if (d >= base) return false;
        if (v > (~0ull - (unsigned long long)d) / (unsigned long long)base) return false;
        v = v * (unsigned long long)base + (unsigned long long)d;
    }
    int bits = veq(ty, "u8") || veq(ty, "i8") ? 8 : veq(ty, "u16") || veq(ty, "i16") ? 16 :
               veq(ty, "u32") || veq(ty, "i32") ? 32 : 64;
    bool sgn = ty.size && ty.ptr[0] == 'i';
    if (!sgn) return !neg && (bits == 64 || v < (1ull << bits));
    unsigned long long lim = 1ull << (bits - 1);                      // 음수는 lim 까지, 양수는 lim-1 까지
    return neg ? v <= lim : v < lim;
}
bool tc_int_lit(proven_u8str_view_t v, proven_i64 *out);
static bool ck_lit_in_range(const low_ir_rg_t *g, proven_u8str_view_t num) {
    proven_i64 v;
    if (!tc_int_lit(num, &v)) return false;      // 부호 없는 64 비트의 위쪽 — 범위의 끝은 그보다 작다
    return v >= g->lo && v <= g->hi;
}
static bool ck_struct_layout(proven_u8str_view_t ty, unsigned *bytes, unsigned *align, int depth);
bool ck_struct_exists(proven_u8str_view_t ty);
static bool ck_struct_sliceable(proven_u8str_view_t ty);
void ck_lit_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_LIT && nd->kids[1]->kind == LOW_CST_ATOM &&
        (veq(nd->kids[1]->tok.lex, "array") || veq(nd->kids[1]->tok.lex, "slice") || veq(nd->kids[1]->tok.lex, "vec")) &&
        !(veq(nd->kids[1]->tok.lex, "vec") && nd->kids[nd->nkids - 1]->kind != LOW_CST_ATOM)) {   // `lit vec t a do … end` 는 구조체 값
        proven_u32 ln = nd->kids[0]->tok.line;
        bool is_array = veq(nd->kids[1]->tok.lex, "array");
        // ★ RFC-0132 T2b-3 — `lit vec T N v… [_] .` 은 SIMD 값이다. 원소 규칙은 배열과 같고(개수 · `_` · 폭), 더해 레인 수
        //   N 은 1~16 의 2 의 거듭제곱, 원소는 크기 있는 수(`bool` 아님)다 — `vec T N` 타입과 같은 규칙.
        if (veq(nd->kids[1]->tok.lex, "vec")) {
            const low_cst_t *vt = nd->nkids > 2 ? nd->kids[2] : NULL, *vn = nd->nkids > 3 ? nd->kids[3] : NULL;
            bool num = vt && ck_atom(vt) && !veq(vt->tok.lex, "bool") &&
                       (veq(vt->tok.lex, "f32") || veq(vt->tok.lex, "f64") || veq(vt->tok.lex, "u8") || veq(vt->tok.lex, "i8") ||
                        veq(vt->tok.lex, "u16") || veq(vt->tok.lex, "i16") || veq(vt->tok.lex, "u32") || veq(vt->tok.lex, "i32") ||
                        veq(vt->tok.lex, "u64") || veq(vt->tok.lex, "i64"));
            long long lanes = vn && ck_atom(vn) && vn->tok.kind == LOW_TOK_NUMBER ? strtoll((const char *)vn->tok.lex.ptr, NULL, 0) : 0;
            if (!num || lanes < 1 || lanes > 16 || (lanes & (lanes - 1))) {
                emit(out, "E-LIT-COUNT", "`lit vec <lanes> <type> …` — the element type is a sized number and the lane count a "
                     "power of two from 1 to 16, the same rules as the type `vec <lanes> <type>`", ln);
                return;
            }
            is_array = true;                                     // 개수 · `_` · 폭은 배열과 같다
        }
        if (nd->nkids >= 3 && nd->kids[2]->kind != LOW_CST_ATOM) {   // ★ §13.10 — 원소가 줄 `(array T M)`
            const low_cst_t *rt = nd->kids[2];
            while (rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
            if (ck_row_type(rt) &&   // ★ RFC-0155 §8-6 — 줄이 다시 줄이어도 된다
                ck_lit_elem_fits(PROVEN_LIT("u32"), rt->kids[2]->tok.lex) && strtoll((const char *)rt->kids[2]->tok.lex.ptr, NULL, 0) > 0) {
                bool ra = veq(nd->kids[1]->tok.lex, "array");
                if (veq(nd->kids[1]->tok.lex, "vec")) { emit(out, "E-LIT-UNBUILT", "a SIMD value holds numbers, not rows", ln); return; }
                if (nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) { emit(out, "E-LIT-UNBUILT", "filling chosen rows (`do … end`) is not built yet — list the rows (RFC-0132 §13.10)", ln); return; }
                long long rn = -1; proven_size_t e0 = 3;
                if (ra) {
                    const low_cst_t *nn = nd->nkids > 3 ? nd->kids[3] : NULL;
                    if (!nn || !ck_atom(nn) || nn->tok.kind != LOW_TOK_NUMBER || !ck_lit_elem_fits(PROVEN_LIT("u32"), nn->tok.lex)) {
                        emit(out, "E-LIT-COUNT", "a list of rows `lit slice array <m> <type> <row>… .` counts its rows itself — this inner form needs the row count as a plain integer literal", ln); return;
                    }
                    rn = strtoll((const char *)nn->tok.lex.ptr, NULL, 0); e0 = 4;
                }
                long long got = 0; bool tail = false;
                for (proven_size_t q = e0; q < nd->nkids; q++) {
                    const low_cst_t *e = nd->kids[q];
                    if (ck_atom(e) && veq(e->tok.lex, "_")) {
                        if (!ra || q + 1 != nd->nkids) { emit(out, "E-LIT-COUNT", "`_` stands only at the END of a list of rows — «the remaining rows are zero»", ln); return; }
                        tail = true; continue;
                    }
                    if (ck_atom(e) && (e->tok.kind == LOW_TOK_NUMBER || e->tok.kw == LOW_KW_TRUE || e->tok.kw == LOW_KW_FALSE)) {
                        emit(out, "E-TYPE-WIDTH", "a list of rows holds rows — write `lit array <m> <type> … .` or a name, not a number", ln); return;
                    }
                    {   // 줄 리터럴이면 길이와 원소 타입이 줄과 같아야 한다
                        const low_cst_t *rl = e;
                        while (rl->kind == LOW_CST_GROUP && rl->nkids == 1) rl = rl->kids[0];
                        if (rl->kind == LOW_CST_FORM && rl->nkids >= 4 && ck_atom(rl->kids[0]) && rl->kids[0]->tok.kw == LOW_KW_LIT &&
                            ck_atom(rl->kids[1]) && veq(rl->kids[1]->tok.lex, "array") && ck_atom(rl->kids[3]) &&
                            (!ck_same_ty(rl->kids[2], rt->kids[1]) || !proven_u8str_view_eq(rl->kids[3]->tok.lex, rt->kids[2]->tok.lex))) {
                            emit(out, "E-LIT-COUNT", "this row is not the rows' shape — each row is `array <m> <type>` exactly as the list's element type says", ln);
                            return;
                        }
                    }
                    got++;
                }
                if (ra && got > rn) { emit(out, "E-LIT-COUNT", "more rows than the length", ln); return; }
                if (ra && got < rn && !tail) { emit(out, "E-LIT-COUNT", "fewer rows than the length — end with `_` for rows of zeros", ln); return; }
                for (proven_size_t q = e0; q < nd->nkids; q++) ck_lit_walk(out, nd->kids[q]);
                return;
            }
        }
        if (nd->nkids < 3 || nd->kids[2]->kind != LOW_CST_ATOM) { emit(out, "E-LIT-UNBUILT", "a list literal needs its element type: `lit array 4 u8 1 2 3 4 .`", ln); return; }
        proven_u8str_view_t ty = nd->kids[2]->tok.lex;
        bool flt = veq(ty, "f32") || veq(ty, "f64"), isbool = veq(ty, "bool");
        bool sized = flt || isbool || veq(ty, "u8") || veq(ty, "i8") || veq(ty, "u16") || veq(ty, "i16") || veq(ty, "u32") ||
                     veq(ty, "i32") || veq(ty, "u64") || veq(ty, "i64") || veq(ty, "usize") || veq(ty, "idiff") ||
                     veq(ty, "u128") || veq(ty, "i128");
        unsigned sbytes = 0, salign = 0;
        bool is_struct = !sized && !veq(nd->kids[1]->tok.lex, "vec") && ck_struct_layout(ty, &sbytes, &salign, 0);
        // 슬라이스 칸이 있는 구조체(그림자 배치) — 칸의 값은 실행 때 쓴다. 크기는 하강층이 그 배치로 잰다(검사층은 틀 크기 셈에 넣지 않는다)
        if (!sized && !is_struct && !veq(nd->kids[1]->tok.lex, "vec") && ck_struct_sliceable(ty)) is_struct = true;
        if (!sized && !is_struct) {
            emit(out, "E-LIT-UNBUILT", ck_struct_exists(ty)
                 ? "the elements of a list literal must have a byte layout — this struct has a slice, `owned` or enum field, so it "
                   "cannot be laid out in a list (RFC-0132 T2b-3d; an element left `_` would hold 0, which is no variant)"
                 : "the element type of a list literal must be a sized scalar (an integer, `f32`/`f64` or `bool`) or a struct "
                   "whose fields all are (RFC-0132 T2b-3d)", ln);
            return;
        }
        proven_size_t i = 3; long long n = -1;
        if (is_array) {
            const low_cst_t *nn = nd->nkids > 3 ? nd->kids[3] : NULL;
            if (!nn || nn->kind != LOW_CST_ATOM || nn->tok.kind != LOW_TOK_NUMBER || !ck_lit_elem_fits(PROVEN_LIT("u32"), nn->tok.lex)) {
                emit(out, "E-LIT-COUNT", "`lit array <length> <type> …` — the length is a plain integer literal, the same one the "
                     "type `array <length> <type>` would carry", ln);
                return;
            }
            n = strtoll((const char *)nn->tok.lex.ptr, NULL, 0);
            i = 4;
        }
        proven_size_t cnt = 0; bool tail_fill = false;
        const low_ir_rg_t rg = ir_rg_of_word(g_ck_pr, nd->kids[2]->tok.aux);   // 원소 타입이 `range` 의 이름이었다(정본 §6.2.6 (6e))
        // ★ RFC-0132 T2b-3 §5.3 — **칸 골라 채우기** `lit array T N do <번호> <값> . … [_ <값> .] end`. 번호는 정수
        //   리터럴이고 길이 안이며 한 번씩만, `_ <값> .` 은 끝에서 «나머지 칸 모두». 모든 칸이 정해져야 한다 —
        //   남는 칸이 있는데 `_` 가 없으면 거절한다(말없이 0 으로 채우지 않는다). 원소 나열과 섞지 않는다.
        if (nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) {
            const low_cst_t *blk = nd->kids[nd->nkids - 1];
            if (!is_array) { emit(out, "E-LIT-COUNT", "filling chosen cells needs a length — a slice literal has none. Write `lit array <length> <type> do … end`", ln); return; }
            if (i != nd->nkids - 1) { emit(out, "E-LIT-COUNT", "a list literal either lists its elements or fills chosen cells (`do … end`) — not both", ln); return; }
            if (n > (1LL << 24)) { emit(out, "E-LIT-COUNT", "this array is too long to fill cell by cell", ln); return; }
            proven_size_t nb = ((proven_size_t)n + 7u) / 8u;
            unsigned char *seen = nb ? low_zalloc(nb, 1) : NULL;
            if (nb && !seen) return;
            long long got = 0; bool rest = false;
            for (proven_size_t q = 0; q < blk->nkids; q++) {
                const low_cst_t *c = blk->kids[q];
                proven_u32 cl = c->kind == LOW_CST_FORM && c->nkids ? c->kids[0]->tok.line : ln;
                if (c->kind != LOW_CST_FORM || c->nkids < 2 || c->kids[0]->kind != LOW_CST_ATOM) {
                    emit(out, "E-LIT-INDEX", "each line of a cell fill is `<index> <value> .` (or `_ <value> .` for the rest)", cl); low_free(seen); return;
                }
                const low_cst_t *ix = c->kids[0];
                if (ix->tok.kind == LOW_TOK_IDENT && veq(ix->tok.lex, "_")) {
                    if (q + 1 != blk->nkids) { emit(out, "E-LIT-INDEX", "`_ <value> .` («every remaining cell») comes LAST in a cell fill", cl); low_free(seen); return; }
                    rest = true;
                } else {
                    if (ix->tok.kind != LOW_TOK_NUMBER || !ck_lit_elem_fits(PROVEN_LIT("u32"), ix->tok.lex)) {
                        emit(out, "E-LIT-INDEX", "a cell index is a plain non-negative integer literal — which cells a literal fills is "
                             "known when the program is translated", cl); low_free(seen); return;
                    }
                    long long k = strtoll((const char *)ix->tok.lex.ptr, NULL, 0);
                    if (k >= n) { emit(out, "E-LIT-INDEX", "this cell index is outside the array — indices run from 0 to length − 1", cl); low_free(seen); return; }
                    if (seen[k / 8] & (1u << (k % 8))) { emit(out, "E-LIT-INDEX", "this cell is filled twice — each index appears once", cl); low_free(seen); return; }
                    seen[k / 8] |= (unsigned char)(1u << (k % 8)); got++;
                }
                if (is_struct && c->nkids == 2 && c->kids[1]->kind == LOW_CST_ATOM &&
                    (c->kids[1]->tok.kind == LOW_TOK_NUMBER || c->kids[1]->tok.kw == LOW_KW_TRUE || c->kids[1]->tok.kw == LOW_KW_FALSE)) {
                    emit(out, "E-TYPE-FIELD", "a list of structs holds struct values — write `lit <struct> do … end` or a name", cl); low_free(seen); return;
                }
                if (!is_struct && c->nkids == 2 && c->kids[1]->kind == LOW_CST_ATOM) {
                    const low_cst_t *e = c->kids[1];
                    bool tf = e->tok.kw == LOW_KW_TRUE || e->tok.kw == LOW_KW_FALSE;
                    if (tf && !isbool) { emit(out, "E-TYPE-WIDTH", "a `bool` value in a list of numbers — write the number", cl); low_free(seen); return; }
                    if (e->tok.kind == LOW_TOK_NUMBER && isbool) { emit(out, "E-TYPE-WIDTH", "a `bool` list holds `true`/`false` — a number is not a truth value", cl); low_free(seen); return; }
                    if (e->tok.kind == LOW_TOK_NUMBER && rg.has && ck_lit_elem_fits(ty, e->tok.lex) && !ck_lit_in_range(&rg, e->tok.lex)) {
                        emit(out, "E-TYPE-RANGE", "this value is outside the range the list's element type declares", cl); low_free(seen); return;
                    }
                    if (e->tok.kind == LOW_TOK_NUMBER && !flt && !ck_lit_elem_fits(ty, e->tok.lex)) {
                        emit(out, "E-TYPE-WIDTH", "this value does not fit the list's element type (a negative number never fits an unsigned type)", cl); low_free(seen); return;
                    }
                }
            }
            low_free(seen);
            if (got < n && !rest)
                emit(out, "E-LIT-COUNT", "some cells are not filled — end the fill with `_ <value> .` to say what every remaining cell "
                     "holds; cells are never filled silently", ln);
            if (rest && got == n)
                emit(out, "E-LIT-COUNT", "`_ <value> .` fills no cell here — every cell is already named. Drop it", ln);
            return;
        }
        for (; i < nd->nkids; i++) {
            const low_cst_t *e = nd->kids[i];
            if (e->kind == LOW_CST_ATOM && e->tok.kind == LOW_TOK_IDENT && veq(e->tok.lex, "_")) {
                if (!is_array || i + 1 != nd->nkids) {
                    emit(out, "E-LIT-COUNT", !is_array
                         ? "`_` («the rest are zero») has no meaning in a SLICE literal — its length IS the number of elements"
                         : "`_` stands only at the END of the list — it means «the remaining cells are zero»", ln);
                    return;
                }
                tail_fill = true; continue;
            }
            if (is_struct && e->kind == LOW_CST_ATOM && (e->tok.kind == LOW_TOK_NUMBER || e->tok.kw == LOW_KW_TRUE || e->tok.kw == LOW_KW_FALSE)) {
                emit(out, "E-TYPE-FIELD", "a list of structs holds struct values — write `lit <struct> do … end` or a name", ln);
                return;
            }
            if (e->kind == LOW_CST_ATOM && (e->tok.kw == LOW_KW_TRUE || e->tok.kw == LOW_KW_FALSE)) {
                if (!isbool) { emit(out, "E-TYPE-WIDTH", "a `bool` element in a list of numbers — write the number", ln); return; }
                cnt++; continue;
            }
            if (e->kind == LOW_CST_ATOM && e->tok.kind == LOW_TOK_NUMBER) {
                if (isbool) { emit(out, "E-TYPE-WIDTH", "a `bool` list holds `true`/`false` — a number is not a truth value", ln); return; }
                // ★★ 2026-11-11 (W-20261111-0940 O5) — 부동 원소도 잰다(정본 §6.1.4 (8)(9)): 정수 리터럴은 부동 칸에 들지 않고, `f32` 칸의 부동
                //   리터럴은 `f32` 범위 안이어야 한다. 전엔 `flt` 이면 건너뛰어 `lit vec 2 f32 1e300 1.5` 가 inf 로 지났고(`let x f32 1e300` 은
                //   E-TYPE-WIDTH) `lit array 2 f64 3 1.5` 가 지났다(`let x f64 3` 은 E-TYPE-LET).
                if (flt && !low_num_is_float(e->tok.lex)) {
                    emit(out, "E-TYPE-LET", "an integer literal in a list of floating-point numbers — write `3.0`, not `3` (canon §6.1.4 (9))", ln);
                    return;
                }
                if (flt && veq(ty, "f32")) {
                    double dv_ = low_num_to_double(e->tok.lex);
                    if (isfinite(dv_) && !isfinite((double)(float)dv_)) {
                        emit(out, "E-TYPE-WIDTH", "this element does not fit `f32` — it would become infinity (canon §6.1.4 (8))", ln);
                        return;
                    }
                }
                if (!flt && !ck_lit_elem_fits(ty, e->tok.lex)) {
                    emit(out, "E-TYPE-WIDTH", "this element does not fit the list's element type — every element is checked "
                         "against the type written after `lit array`/`lit slice` (a negative number never fits an unsigned type)", ln);
                    return;
                }
                if (rg.has && !ck_lit_in_range(&rg, e->tok.lex)) {
                    emit(out, "E-TYPE-RANGE", "this element is outside the range the list's element type declares", ln); return;
                }
                cnt++; continue;
            }
            // ★ RFC-0132 T2b-2 — 실행 중에 계산되는 원소도 된다(틀 안 자리 ⓐ·ⓒ). 그 타입은 타입 검사층이 원소 타입에 댄다.
            cnt++;
        }
        if (tail_fill && (long long)cnt < n && rg.has && (rg.lo > 0 || rg.hi < 0)) {
            emit(out, "E-TYPE-RANGE", "`_` fills the remaining cells with 0, and 0 is outside the range the element type declares — list the values, or "
                 "say what the rest hold: `lit array <length> <type> do _ <value> . end .`", ln);
            return;
        }
        if (is_array && ((long long)cnt > n || ((long long)cnt < n && !tail_fill))) {
            emit(out, "E-LIT-COUNT", (long long)cnt > n
                 ? "more elements than the array's length — the length is a promise the list must keep"
                 : "fewer elements than the array's length — end the list with `_` to say «the rest are zero»; "
                   "cells are never filled silently", ln);
        }
        // ★ 2026-11-20 (W-20261120-1549 · 소유자 «빈 슬라이스는 시작점만을 찍고 길이를 0으로») — `lit slice t .` 는 빈 조각이다(길이 0). 전엔 E-LIT-COUNT.
        return;
    }
    for (proven_size_t j = 0; j < nd->nkids; j++) ck_lit_walk(out, nd->kids[j]);
}

// ★★ RFC-0134 N3 (2026-09-29) — **`export` 의 `link "<C 이름>"` 은 그대로 C 이름이 된다** — 그러니 C 가 받을 수 있는
//   이름인지 번역 시점에 가린다(`E-LINK-NAME`). 기본 이름(`lw_<길이><마디>…`)은 부딪칠 수 없고, `link` 는 저자가
//   고른 약속이다. 방출 C 가 불러오는 헤더의 이름과 부딪치는지는 여기서 보지 않는다 — 그 목록은 대상 기계마다
//   다르고 닫혀 있지 않다(RFC-0134 N3). `extern`(C 를 부르는 쪽)의 `link` 는 남의 이름이라 가리지 않는다.
static const char *const CK_C_RESERVED[] = {
    // C23
    "auto","break","case","char","const","continue","default","do","double","else","enum","extern","float","for",
    "goto","if","inline","int","long","register","restrict","return","short","signed","sizeof","static","struct",
    "switch","typedef","union","unsigned","void","volatile","while","alignas","alignof","bool","constexpr","false",
    "nullptr","static_assert","thread_local","true","typeof","typeof_unqual",
    // C++ (헤더가 `extern "C"` 로 C++ 에서도 쓰인다)
    "and","and_eq","asm","bitand","bitor","catch","char8_t","char16_t","char32_t","class","compl","concept",
    "const_cast","consteval","constinit","co_await","co_return","co_yield","decltype","delete","dynamic_cast",
    "explicit","export","friend","mutable","namespace","new","noexcept","not","not_eq","operator","or","or_eq",
    "private","protected","public","reinterpret_cast","requires","static_cast","template","this","throw","try",
    "typeid","typename","using","virtual","wchar_t","xor","xor_eq", NULL };
void ck_link_names(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || !(f->is_export || f->is_extern) || f->nkids < 3) continue;
        const bool ours = f->is_export;   // 우리가 내는 이름 — C 의 예약 이름도 피한다. `extern` 은 남의 이름이라(`__errno_location`) 글자만 본다.
        for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
            const low_cst_t *a = f->kids[j];
            if (a->kind != LOW_CST_ATOM || !veq(a->tok.lex, "link") || f->kids[j + 1]->kind != LOW_CST_ATOM) continue;
            proven_u8str_view_t n = low_tok_body(&f->kids[j + 1]->tok);
            const char *why = NULL;
            bool ident = n.size > 0 && !(n.ptr[0] >= '0' && n.ptr[0] <= '9');
            for (proven_size_t q = 0; q < n.size && ident; q++) {
                proven_u8 c = n.ptr[q];
                ident = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
            }
            if (!ident) why = "a C name is ASCII letters, digits and `_`, and does not start with a digit";
            else {
                for (proven_size_t k = 0; CK_C_RESERVED[k] && !why; k++)
                    if (veq(n, CK_C_RESERVED[k])) why = "that is a C or C++ keyword — the header is meant for both";
                if (!why && ours && n.size >= 3 && n.ptr[0] == 'l' && n.ptr[1] == 'w' && n.ptr[2] == '_')
                    why = "`lw_` names belong to Lowent itself — the default C names (`lw_<length><name>…`) and the runtime";
                if (!why && ours && n.size >= 2 && n.ptr[0] == '_' && (n.ptr[1] == '_' || (n.ptr[1] >= 'A' && n.ptr[1] <= 'Z')))
                    why = "C keeps names beginning with `__` or `_` + a capital letter for the implementation";
            }
            if (why) {
                static char lbuf[8][400]; static int li = 0;
                char *b = lbuf[li++ & 7];
                low_bfmt(b, sizeof lbuf[0], "`link \"{}\"` cannot be a C name: {}.{}",
                         low_sv((const char *)n.ptr, (int)n.size), proven_arg_cstr(why),
                         proven_arg_cstr(ours ? " Without `link` the export gets the default name `lw_<length><module>_<length><name>` (RFC-0134), which never collides" : ""));
                emit(out, "E-LINK-NAME", b, a->tok.line);
            }
            // ★ RFC-0197 P2-2 — 라이브러리의 이름은 링커의 낱말(`-l<이름>`)이 된다
            const low_cst_t *lib = j + 3 < f->nkids && ck_atom(f->kids[j + 2]) && veq(f->kids[j + 2]->tok.lex, "from") && ck_atom(f->kids[j + 3]) ? f->kids[j + 3] : NULL;
            const proven_u8str_view_t lv = lib ? low_tok_body(&lib->tok) : (proven_u8str_view_t){ 0 };
            bool lok = !lib || (lv.size > 0 && lv.ptr[0] != '-');
            for (proven_size_t q = 0; lib && lok && q < lv.size; q++) {
                const proven_u8 c = lv.ptr[q];
                lok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '+' || c == '.';
            }
            if (!lok)
                emit(out, "E-LINK-NAME", "a library in `link <name> from <library>` is the word the linker takes (`m`, `ssl`, `stdc++`) — ASCII letters, "
                     "digits and `_` `-` `+` `.`, not starting with `-`", a->tok.line);
            break;
        }
    }
}

// ★★★ RFC-0132 T2b-2 (2026-09-29) — **틀 안 나열 자리의 수명**(§13.2 ⓐ·ⓒ).
//   ⓐ `var` 에 묶은 나열 · 실행 중 원소가 든 `let` 나열은 op 의 틀에 선언 자리마다 한 칸이다 — 그 **선언이 든 블록**이
//     끝나면(또는 반복이 그 선언을 다시 돌면) 그 칸은 다른 값이 된다. ⓒ 받을 자리 없이 쓰인 틀 안 나열(실행 중 원소 ·
//     `mut` 매개변수로 넘긴 것)은 **그 문장이 끝날 때까지**만 산다.
//   ⇒ 그 자리를 보는 값이 **더 바깥 블록의 이름**(매개변수 · 모듈 이름 포함, 그 칸이나 원소)에 담기거나, `return` 되거나,
//     actor 에게 보내지면 거부한다(`E-LIT-ESCAPE`). 문장 임시를 이름에 담는 것도 거부한다. 영역 검사(`ck_region_walk`)와
//     같은 모양이다 — 영역 대신 **선언 블록**이 수명이다. 흐름은 op 호출 요약(R1)을 따라간다.
//   ⇒ `var` 배열 이름은 다시 묶을 수 없다(`E-ARRAY-SET`) — 칸은 `set (index buf i) v` 로 쓴다(§6).
//   ⇒ 한 op 의 틀 안 나열 바이트가 한도를 넘으면 거부한다(`E-FRAME-SIZE`, LOW_LBUF_MAX).

#define LC_INF 1000000
#define LC_TEMPF (LC_INF + 1)   // ★ RFC-0150 재검토 §8-41 — 이름 없는 임시 구조체의 배열 칸(그 문장에서 죽는다)
#define LC_MAX 1024
typedef struct {
    struct { proven_u8str_view_t name; int depth; } t[LC_MAX]; proven_size_t nt;        // 이름 → 그것이 보는 틀 자리의 블록 깊이
    struct { proven_u8str_view_t name; int depth; bool scalar; proven_u8str_view_t ty; } d[LC_MAX]; proven_size_t nd;  // 선언된 이름 → 블록 깊이 · 적힌 타입 낱말
    proven_u8str_view_t arr[LC_MAX]; proven_size_t narr;                                  // `var` 배열 이름
    proven_u8str_view_t vel[LC_MAX]; proven_size_t nvel;                                  // 원소가 **보기**인 나열 이름(줄 · 구조체) — `index` 가 자리를 싣는다
    proven_size_t bytes;                                                                  // 이 op 의 틀 안 나열 바이트
    bool told, over;                                                                      // over = 표가 찼다(부분 검사 대신 거절)
    bool autorel;                                                                         // 블록 끝에 돌려줄 할당기 바이트가 있다(RFC-0135 S2)
    bool scalar_out;                                                                      // op 의 출력이 스칼라 한 낱말 — `return` 이 자리를 싣지 못한다
    bool sarr;                                                                            // 배열 칸을 가진 구조체를 지역으로 선언한다(RFC-0150 D5)
} lc_t;
const low_cst_t *ck_lc_list(const low_cst_t *nd) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    if (nd && nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_LIT &&
        ck_atom(nd->kids[1]) && (veq(nd->kids[1]->tok.lex, "array") || veq(nd->kids[1]->tok.lex, "slice")))
        return nd;
    return NULL;
}
static bool lc_const_atom(const low_cst_t *e) {
    return ck_atom(e) && (e->tok.kind == LOW_TOK_NUMBER || e->tok.kw == LOW_KW_TRUE || e->tok.kw == LOW_KW_FALSE || veq(e->tok.lex, "_"));
}
static bool lc_const(const low_cst_t *l) {
    proven_size_t e0 = veq(l->kids[1]->tok.lex, "array") ? 4 : 3;
    for (proven_size_t q = e0; q < l->nkids; q++) {
        const low_cst_t *e = l->kids[q];
        if (e->kind == LOW_CST_BLOCK) {                           // 칸 골라 채우기 — 값이 모두 상수여야 ⓑ
            for (proven_size_t r = 0; r < e->nkids; r++) {
                const low_cst_t *cf = e->kids[r];
                if (!(cf->kind == LOW_CST_FORM && cf->nkids == 2 && lc_const_atom(cf->kids[1]))) return false;
            }
            continue;
        }
        if (!(ck_atom(e) && (e->tok.kind == LOW_TOK_NUMBER || e->tok.kw == LOW_KW_TRUE || e->tok.kw == LOW_KW_FALSE ||
                             veq(e->tok.lex, "_")))) return false;
    }
    return true;
}
static proven_size_t lc_bytes(const low_cst_t *l) {
    proven_size_t esz = ck_atom(l->kids[2]) ? (veq(l->kids[2]->tok.lex, "u16") || veq(l->kids[2]->tok.lex, "i16") ? 2 :
                        veq(l->kids[2]->tok.lex, "u32") || veq(l->kids[2]->tok.lex, "i32") || veq(l->kids[2]->tok.lex, "f32") ? 4 :
                        veq(l->kids[2]->tok.lex, "usize") || veq(l->kids[2]->tok.lex, "idiff") ? (proven_size_t)(low_ir_target()->addr_bits / 8) :
                        veq(l->kids[2]->tok.lex, "u64") || veq(l->kids[2]->tok.lex, "i64") || veq(l->kids[2]->tok.lex, "f64") ? 8 :
                        veq(l->kids[2]->tok.lex, "u128") || veq(l->kids[2]->tok.lex, "i128") ? 16 : 1) : 1;
    { unsigned sb, sa; if (ck_atom(l->kids[2]) && !ck_elem_sized(l->kids[2]->tok.lex) && ck_struct_layout(l->kids[2]->tok.lex, &sb, &sa, 0)) esz = sb; }
    if (!ck_atom(l->kids[2])) {                                  // §13.10 — 줄: 원소 크기 = m × |T|
        const low_cst_t *rt = l->kids[2];
        while (rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
        if (rt->kind == LOW_CST_FORM && rt->nkids == 3 && ck_atom(rt->kids[1]) && ck_atom(rt->kids[2]))
            esz = (proven_size_t)ck_elem_bytes(rt->kids[1]->tok.lex) * (proven_size_t)strtoull((const char *)rt->kids[2]->tok.lex.ptr, NULL, 0);
    }
    proven_size_t n = 0;
    if (veq(l->kids[1]->tok.lex, "array") && l->nkids > 3 && ck_atom(l->kids[3]) && l->kids[3]->tok.kind == LOW_TOK_NUMBER)
        n = (proven_size_t)strtoull((const char *)l->kids[3]->tok.lex.ptr, NULL, 0);
    else for (proven_size_t q = 3; q < l->nkids; q++) if (!(ck_atom(l->kids[q]) && veq(l->kids[q]->tok.lex, "_"))) n++;
    return ((n * esz) + 7u) & ~(proven_size_t)7u;
}
static int lc_taint(const lc_t *x, proven_u8str_view_t n) {
    for (proven_size_t i = x->nt; i-- > 0; ) if (proven_u8str_view_eq(x->t[i].name, n)) return x->t[i].depth;
    return 0;
}
static int lc_decl(const lc_t *x, proven_u8str_view_t n, bool *scalar) {
    for (proven_size_t i = x->nd; i-- > 0; ) if (proven_u8str_view_eq(x->d[i].name, n)) { if (scalar) *scalar = x->d[i].scalar; return x->d[i].depth; }
    if (scalar) *scalar = false;
    return 0;                                                    // 매개변수 · 모듈 이름 — op 보다 오래 산다
}
// 선언된 지역 이름의 적힌 타입 낱말(없으면 빈 것) — 지역 구조체의 배열 칸을 가리기 위해(RFC-0150 D5)
static proven_u8str_view_t lc_decl_ty(const lc_t *x, proven_u8str_view_t n) {
    for (proven_size_t i = x->nd; i-- > 0; ) if (proven_u8str_view_eq(x->d[i].name, n)) return x->d[i].ty;
    return (proven_u8str_view_t){ 0 };
}
bool ck_is_array_field(proven_u8str_view_t ty, proven_u8str_view_t fname);   // 아래에 정의
static void lc_set_taint(lc_t *x, proven_u8str_view_t n, int depth) {
    for (proven_size_t i = 0; i < x->nt; i++) if (proven_u8str_view_eq(x->t[i].name, n)) { if (depth > x->t[i].depth) x->t[i].depth = depth; return; }
    if (x->nt < LC_MAX) { x->t[x->nt].name = n; x->t[x->nt].depth = depth; x->nt++; } else x->over = true;
}
static int lc_call(const lc_t *x, low_cst_t *const *k, proven_size_t n);
// 이 값이 보는 틀 자리의 가장 깊은 블록(0 = 없음 · LC_INF = 문장 임시)
static bool lc_is_into(const low_cst_t *nd) {             // §13.7 — [using, (send …), <나열>]: 바이트는 할당자의 것
    return nd && nd->kind == LOW_CST_FORM && (nd->nkids == 3 || nd->nkids == 4) && ck_atom(nd->kids[0]) && nd->kids[0]->synth &&
           veq(nd->kids[0]->tok.lex, "using");   // 넷째 자식 = 블록 끝의 돌려주기(RFC-0135 S2)
}
// 구조체 `ty` 의 칸 `fname` 이 배열 칸(`array T N`)인가 — 그 칸에 주는 값은 바이트로 **베껴진다**(T2b-3b).
bool ck_is_array_field(proven_u8str_view_t ty, proven_u8str_view_t fname) {
    if (!g_ck_pr) return false;
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_STRUCT ||
            !ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) return false;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind == LOW_CST_FORM && fl->nkids >= 2 && ck_atom(fl->kids[0]) && ck_atom(fl->kids[1]) &&
                proven_u8str_view_eq(fl->kids[0]->tok.lex, fname)) return veq(fl->kids[1]->tok.lex, "array");
        }
        return false;
    }
    return false;
}
// ★ RFC-0132 T2b-3d — 구조체의 **바이트 배치**(처리기 ir_struct_layout 과 같은 셈): 칸이 모두 크기 있는 수(또는 그런 구조체)면
//   참이고 크기를 준다 — 자연 정렬 · `layout packed` · `align n`. 슬라이스 · owned · 배열 칸 · 모르는 타입이면 거짓.
static bool ck_struct_layout(proven_u8str_view_t ty, unsigned *bytes, unsigned *align, int depth) {
    if (!g_ck_pr || depth > 8) return false;
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (!(f->kind == LOW_CST_FORM && f->nkids >= 3 && ck_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_STRUCT &&
              ck_atom(f->kids[1]) && proven_u8str_view_eq(f->kids[1]->tok.lex, ty))) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) return false;
        unsigned off = 0, maxal = 1, decl_al = 0, nf = 0; bool packed = false;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 2 || !ck_atom(fl->kids[0]) || !ck_atom(fl->kids[1])) return false;
            proven_u8str_view_t w0 = fl->kids[0]->tok.lex, w1 = fl->kids[1]->tok.lex;
            // ★ 2026-11-20 (W-20261120-1030) — `satisfies <트레이트> .` 는 칸이 아니다. 칸으로 읽어 «배치 없음» 이라 했다 —
            //   트레이트를 갖춘 구조체는 나열의 원소가 되지 못했다(`lit slice rect …` 가 E-LIT-UNBUILT). RFC-0159 벤치가 밟았다.
            if (fl->kids[0]->tok.kw == LOW_KW_SATISFIES) continue;
            if (veq(w0, "layout")) { packed = veq(w1, "packed"); continue; }
            if (veq(w0, "align")) { decl_al = (unsigned)strtoul((const char *)w1.ptr, NULL, 0); continue; }
            if (veq(w0, "mmio") || veq(w0, "storage") || veq(w0, "input")) return false;
            unsigned sz, al;
            if (veq(w1, "array") && fl->nkids >= 4 && ck_atom(fl->kids[2]) && ck_elem_sized(fl->kids[2]->tok.lex) &&
                ck_atom(fl->kids[3]) && fl->kids[3]->tok.kind == LOW_TOK_NUMBER) {   // ★ T2b-3d ⓓ — 배열 칸은 바이트 안에(C 와 같이)
                al = ck_elem_bytes(fl->kids[2]->tok.lex);
                sz = al * (unsigned)strtoul((const char *)fl->kids[3]->tok.lex.ptr, NULL, 0);
            }
            else if (ck_elem_sized(w1)) { sz = ck_elem_bytes(w1); al = sz; }
            else if (!ck_struct_layout(w1, &sz, &al, depth + 1)) return false;
            else if (fl->nkids > 2 && ck_atom(fl->kids[2]) && fl->kids[2]->tok.kind == LOW_TOK_NUMBER) return false;
            if (!packed) { if (al && off % al) off += al - off % al; if (al > maxal) maxal = al; }
            off += sz; nf++;
        }
        if (!nf) return false;
        if (decl_al > maxal) maxal = decl_al;
        if (packed) maxal = decl_al ? decl_al : 1;
        if (maxal > 1 && off % maxal) off += maxal - off % maxal;
        *bytes = off; *align = maxal;
        return true;
    }
    return false;
}
// 구조체 `ty` 에 배열 칸(`array T N`)이 하나라도 있는가 (RFC-0150 D5)
static bool ck_struct_has_array(proven_u8str_view_t ty) {
    if (!g_ck_pr) return false;
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_STRUCT ||
            !ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) return false;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind == LOW_CST_FORM && fl->nkids >= 2 && ck_atom(fl->kids[1]) && veq(fl->kids[1]->tok.lex, "array")) return true;
        }
        return false;
    }
    return false;
}
// ★ 2026-10-31 (W-20261031-0342 · 소유자 «추천대로») — 칸이 크기 있는 수 · `bool` 이거나 **수의 슬라이스**뿐인 구조체인가. 그런 구조체는
//   슬라이스 칸을 (주소, 길이) 두 낱말로 두는 배치(RFC-0135 D13 의 그림자)로 나열의 원소가 된다. `owned` · 열거 · 안쪽 구조체 · 배열 칸은 아니다.
static bool ck_struct_sliceable(proven_u8str_view_t ty) {
    if (!g_ck_pr) return false;
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (!(f->kind == LOW_CST_FORM && f->nkids >= 3 && ck_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_STRUCT &&
              ck_atom(f->kids[1]) && proven_u8str_view_eq(f->kids[1]->tok.lex, ty))) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) return false;
        unsigned nf = 0, nsl = 0;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind != LOW_CST_FORM || fl->nkids < 2 || !ck_atom(fl->kids[0]) || !ck_atom(fl->kids[1])) return false;
            proven_u8str_view_t w1 = fl->kids[1]->tok.lex;
            if (fl->kids[0]->tok.kw == LOW_KW_SATISFIES) continue;   // 칸이 아니다(위 ck_struct_layout 와 같다)
            if (veq(fl->kids[0]->tok.lex, "layout") || veq(fl->kids[0]->tok.lex, "align") || veq(fl->kids[0]->tok.lex, "mmio")) return false;
            if (veq(w1, "slice") && fl->nkids >= 3 && ck_atom(fl->kids[2]) && ck_elem_sized(fl->kids[2]->tok.lex)) { nf++; nsl++; continue; }
            if (ck_elem_sized(w1) && fl->nkids == 2) { nf++; continue; }
            return false;
        }
        return nf > 0 && nsl > 0;
    }
    return false;
}
bool ck_struct_exists(proven_u8str_view_t ty) {
    if (!g_ck_pr) return false;
    ty = low_view_after_last(ty, '.');
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f->kind == LOW_CST_FORM && f->nkids >= 3 && ck_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_STRUCT &&
            ck_atom(f->kids[1]) && proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) return true;
    }
    return false;
}
static bool ck_enum_exists(proven_u8str_view_t ty) {   // 열거의 변형이 드는 값은 낱말 하나짜리 타입뿐이다(조각을 못 든다)
    if (!g_ck_pr) return false;
    ty = low_view_after_last(ty, '.');
    bool found = false;
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0]) || !ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) continue;
        if (f->kids[0]->tok.kw == LOW_KW_STRUCT || f->kids[0]->tok.kw == LOW_KW_TYPE) return false;   // 같은 이름의 구조체도 있다 — 모른다
        if (f->kids[0]->tok.kw == LOW_KW_ENUM) found = true;
    }
    return found;
}
// ★ W-20261227-1943 — 이 타입이 **바이트를 들 수 없는가**: 수 · 열거 · `void`, 그리고 그것만 담은 `result` · `option`. 그런 값은 버퍼를
//   따라가지 않는다 — `return why error_value o. . . .` 의 답은 `o` 의 버퍼와 무관하고, `io.finish` 의 답도 `w` 의 버퍼와 무관하다.
static bool ck_words_plain(const low_cst_t *f, proven_size_t a, proven_size_t b) {
    if (a >= b) return false;
    for (proven_size_t i = a; i < b && i < f->nkids; i++) {
        const low_cst_t *k = f->kids[i];
        if (!ck_atom(k)) { if (!ck_words_plain(k, 0, k->nkids)) return false; continue; }
        if (!(veq(k->tok.lex, "result") || veq(k->tok.lex, "option") || veq(k->tok.lex, "void") ||
              ck_type_word_scalar(k->tok.lex) || ck_enum_exists(k->tok.lex))) return false;
    }
    return true;
}
static int lc_carry(const lc_t *x, const low_cst_t *nd) {
    if (!nd) return 0;
    // 구조체 값 `lit T do <칸> <값> . … end` — 배열 칸에 주는 값은 레코드의 바이트로 베껴지므로 아무것도 들고 가지 않는다
    while (nd->kind == LOW_CST_GROUP && nd->nkids == 1 && nd->kids[0]->kind == LOW_CST_FORM && nd->kids[0]->nkids == 2 &&
           ck_atom(nd->kids[0]->kids[0]) && nd->kids[0]->kids[0]->tok.kw == LOW_KW_LIT) nd = nd->kids[0];
    const low_cst_t *sf = NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids == 2 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_LIT &&
        nd->kids[1]->kind == LOW_CST_FORM && nd->kids[1]->nkids >= 2 && ck_atom(nd->kids[1]->kids[0]) &&
        nd->kids[1]->kids[nd->kids[1]->nkids - 1]->kind == LOW_CST_BLOCK) sf = nd->kids[1];
    else if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_NONE &&
             nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK && ck_struct_exists(nd->kids[0]->tok.lex)) sf = nd;   // `--flat`: [lit] [T do … end]
    if (sf) {
        const low_cst_t *blk = sf->kids[sf->nkids - 1];
        int r = 0;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *fl = blk->kids[j];
            if (fl->kind == LOW_CST_FORM && fl->nkids >= 2 && ck_atom(fl->kids[0]) &&
                ck_is_array_field(sf->kids[0]->tok.lex, fl->kids[0]->tok.lex)) continue;
            int d = lc_carry(x, fl);
            if (d > r) r = d;
        }
        return r;
    }
    if (lc_is_into(nd)) {                                       // 받은 바이트는 할당자의 것 — 할당자가 틀을 보면 그것도 본다
        int r = lc_carry(x, nd->kids[1]);
        // ★ RFC-0135 D13 — 구조체를 지으면 슬라이스 칸은 (주소, 길이) 로 바이트에 남는다: 그 칸에 준 값이 보는 틀 자리를 함께 든다.
        //   나열(`lit array …`)의 원소는 바이트로 베껴지므로 아무것도 들고 가지 않는다(배열 칸도 위 가름으로 빠진다).
        const low_cst_t *lt = nd->kids[2];
        while (lt && lt->kind == LOW_CST_GROUP && lt->nkids == 1) lt = lt->kids[0];
        if (lt && !ck_lc_list(lt)) { int d = lc_carry(x, lt); if (d > r && d < LC_INF) r = d; }
        return r;
    }
    if (nd->kind == LOW_CST_ATOM) return nd->tok.kind == LOW_TOK_IDENT ? lc_taint(x, nd->tok.lex) : 0;
    const low_cst_t *l = ck_lc_list(nd);
    if (l) return lc_const(l) ? 0 : LC_INF;                     // 실행 중 원소가 든 나열 = 문장 임시(ⓒ)
    while (nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_NONE)
        return lc_call(x, nd->kids, nd->nkids);
    int r = 0;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        if (i > 0 && ck_atom(nd->kids[i]) && ck_atom(nd->kids[i - 1]) && ck_scalar_head(nd->kids[i - 1]->tok.lex)) continue;
        int di = lc_carry(x, nd->kids[i]);
        if (di > r) r = di;
    }
    return r;
}
// 머리 + 인자 줄(중첩된 FORM 이든, `--flat` 의 납작한 문장 꼬리든 같은 가름).
static bool lc_is_vel(const lc_t *x, proven_u8str_view_t n) {
    for (proven_size_t i = x->nvel; i-- > 0; ) if (proven_u8str_view_eq(x->vel[i], n)) return true;
    return false;
}
// ★ RFC-0150 재검토 §8-41 (2026-10-25 소유자 «추천대로») — 이름 없는 값의 구조체 타입: `lit T …` 또는 구조체를 돌려주는 op 의 부름.
static proven_u8str_view_t lc_expr_sty(const low_cst_t *e) {
    proven_u8str_view_t none = { 0 };
    while (e && e->kind == LOW_CST_GROUP && e->nkids == 1) e = e->kids[0];
    if (!e || e->kind != LOW_CST_FORM || e->nkids < 1 || !ck_atom(e->kids[0])) return none;
    if (veq(e->kids[0]->tok.lex, "lit")) return (e->nkids >= 2 && ck_atom(e->kids[1])) ? e->kids[1]->tok.lex : none;
    const low_opinfo_t *op = ck_r1_tab ? ck_find_callee_at(ck_r1_tab, ck_r1_nt, e->kids[0]) : NULL;
    if (!op || !op->form) return none;
    low_op_header_t h = low_op_header(op->form);
    for (proven_size_t z = h.out_s; z < h.out_e && z < op->form->nkids; z++) {
        const low_cst_t *w = op->form->kids[z];
        if (!ck_atom(w) || w->tok.kind != LOW_TOK_IDENT || veq(w->tok.lex, "output") || veq(w->tok.lex, "mut") || veq(w->tok.lex, "owned")) continue;
        return w->tok.lex;
    }
    return none;
}
static int lc_call(const lc_t *x, low_cst_t *const *k, proven_size_t n) {
    {
        // ★★ RFC-0150 재검토 §8-41 — **이름 없는 임시 구조체의 배열 칸**은 그 문장의 것이다(`field mkbag 1 2 . buf`). 전엔 이것을 세지 않아
        //   그 칸을 보는 뷰를 이름에 묶으면 `check: ok` 였고, 뒤의 루프가 만든 레코드가 그 바이트를 다시 써 세 길이 같은 틀린 답을 냈다.
        if (veq(k[0]->tok.lex, "field") && n >= 3 && !ck_atom(k[1]) && ck_atom(k[2])) {
            proven_u8str_view_t ty = lc_expr_sty(k[1]);
            if (ty.size && ck_is_array_field(ty, k[2]->tok.lex)) return LC_TEMPF;
        }
        // ★★★★ 2026-10-15 (RFC-0150 D5) — **지역 구조체의 배열 칸은 그 op 의 자리다.** 구조체는 op 의 레코드 풀에 살고(정본 §8.1 (3a):
        //   «이 풀은 그 op 의 암묵 frame 이다»), 배열 칸은 그 바이트 안에 있다. 그런데 이 검사는 따로 선언한 지역 배열의 보기만 세고
        //   구조체의 배열 칸은 세지 않았다 — `return subslice field p. buf . 0 2 .` 가 `check: ok` 였다. 오늘 맞는 답이 나온 것은
        //   op 이 돌아갈 때 풀을 되감지 않기 때문이다(구현의 우연). RFC-0135 S4 가 구조체를 틀로 옮기면 끝난 틀을 읽는다.
        //   ⇒ 이 op 에서 선언한 구조체(깊이 > 0)의 배열 칸을 읽은 값은 그 선언 블록의 자리를 본다. 매개변수의 구조체(깊이 0)는
        //     부른 쪽의 것이라 세지 않는다.
        if (veq(k[0]->tok.lex, "field") && n >= 3 && ck_atom(k[1]) && k[1]->tok.kind == LOW_TOK_IDENT && ck_atom(k[2])) {
            int dd = lc_decl(x, k[1]->tok.lex, NULL);
            proven_u8str_view_t ty = lc_decl_ty(x, k[1]->tok.lex);
            if (dd > 0 && ty.size && ck_is_array_field(ty, k[2]->tok.lex)) {
                int t = lc_taint(x, k[1]->tok.lex);
                return t > dd ? t : dd;
            }
        }
        // ★ RFC-0132 T2b-3d · §13.10 — 원소가 줄이나 구조체인 틀 안 나열의 `index` 는 수가 아니라 **그 바이트를 보는 보기**다
        if (veq(k[0]->tok.lex, "idx") && n >= 2 && ck_atom(k[1]) && lc_is_vel(x, k[1]->tok.lex)) return lc_taint(x, k[1]->tok.lex);
        if (veq(k[0]->tok.lex, "field") && n >= 4 && ck_atom(k[1]) && lc_is_vel(x, k[1]->tok.lex) && ck_atom(k[2]) &&
            k[2]->tok.kind == LOW_TOK_NUMBER && n == 3) return lc_taint(x, k[1]->tok.lex);
        if (ck_scalar_head(k[0]->tok.lex)) return 0;
        const low_opinfo_t *op = ck_r1_tab ? ck_find_callee_at(ck_r1_tab, ck_r1_nt, k[0]) : NULL;
        if (op) {
            low_op_header_t hc = op->form ? low_op_header(op->form) : (low_op_header_t){ 0 };
            // 스칼라를 돌려주는 op 은 바이트를 들고 나갈 수 없다(영역 검사와 같은 가름)
            if (op->form && hc.out_e == hc.out_s + 1 && hc.out_s < op->form->nkids && ck_atom(op->form->kids[hc.out_s]) &&
                ck_type_word_scalar(op->form->kids[hc.out_s]->tok.lex)) return 0;
            if (op->form && ck_words_plain(op->form, hc.out_s, hc.out_e)) return 0;
            unsigned long long all = ~0ull;
            bool sum = ck_r1_flow_mask(op, &all);
            int r = 0;
            for (proven_size_t q = 1; q < n; q++) {
                if (op->form && q - 1 < hc.np && ck_words_plain(op->form, hc.p[q - 1].ts, hc.p[q - 1].te)) continue;
                int dq = lc_carry(x, k[q]);
                const low_cst_t *lq = ck_lc_list(k[q]);
                if (lq && op->form && q - 1 < hc.np && ck_param_mutq(op->form, &hc, q - 1)) dq = LC_INF;   // `mut` 에 넘긴 나열 = ⓒ
                if (sum && q - 1 < 64 && !((all >> (q - 1)) & 1ull)) continue;                             // 결과로 안 흐른다
                if (op->form && ck_noflow_by_type(g_ck_pr, op->form, &hc, q - 1)) continue;                // 타입이 막는다
                if (dq > r) r = dq;
            }
            return r;
        }
    }
    int r = 0;
    for (proven_size_t i = 1; i < n; i++) { int di = lc_carry(x, k[i]); if (di > r) r = di; }
    return r;
}
// 문장의 값 꼬리 kids[from..] — 납작하면(`return bump lit … .`) 첫 낱말이 머리다.
static int lc_tail(const lc_t *x, const low_cst_t *nd, proven_size_t from) {
    if (from + 1 < nd->nkids && ck_atom(nd->kids[from]) && nd->kids[from]->tok.kind == LOW_TOK_IDENT &&
        nd->kids[from]->tok.kw == LOW_KW_NONE)
        return lc_call(x, nd->kids + from, nd->nkids - from);
    int r = 0;
    for (proven_size_t q = from; q < nd->nkids; q++) { int d = lc_carry(x, nd->kids[q]); if (d > r) r = d; }
    return r;
}
static void lc_escape(low_check_result_t *out, lc_t *x, proven_u32 line, int temp) {
    if (x->told) return;
    x->told = true;
    if (temp == 2) {   // ★ RFC-0150 재검토 §8-41
        emit(out, "E-VIEW-TEMP", "this keeps a view of an array field of a struct value that has no name — a call's result or a `lit` — "
             "and that value lives only until the end of its statement: after it, the bytes belong to the next value made there. "
             "Name the struct first (`let b T … .`) and view `field b. <name> .`", line);
        return;
    }
    emit(out, "E-LIT-ESCAPE", temp
         ? "a list literal with no receiving place lives only until the end of its statement (RFC-0132 §13.2 ⓒ) — here "
           "its bytes are being kept in a name. Bind the list itself (`var buf lit array … .`) and use that name"
         : "this carries a view of a list literal's frame storage — or of bytes an allocator gets back at the end of the block (RFC-0135 D11) — OUT of the block that declared it (a `return`, a name "
           "declared further out, a parameter's field or element, or an actor). That storage belongs to the declaring "
           "block (RFC-0132 §13.2 ⓐ): after the block — or on the next pass of a loop — the bytes are something else. "
           "Copy what you need into storage that outlives the block, or declare the list further out", line);
}
static void lc_walk(low_check_result_t *out, lc_t *x, const low_cst_t *nd, int depth) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (lc_is_into(nd) && nd->nkids == 4) {                    // ★ RFC-0135 S2 — 넷째 자식(블록 끝의 돌려주기)은 처리기가 넣은 것이다
        for (proven_size_t i = 0; i < 3; i++) lc_walk(out, x, nd->kids[i], depth);
        return;
    }
    if (nd->kind == LOW_CST_BLOCK) {
        proven_size_t nt0 = x->nt, nd0 = x->nd, na0 = x->narr, nv0 = x->nvel;
        for (proven_size_t i = 0; i < nd->nkids; i++) lc_walk(out, x, nd->kids[i], depth + 1);
        x->nt = nt0; x->nd = nd0; x->narr = na0; x->nvel = nv0;  // 블록을 나가면 그 안의 이름은 없다
        return;
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0])) {
        low_kw_t kw = nd->kids[0]->tok.kw;
        if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && ck_atom(nd->kids[1])) {
            proven_size_t be = nd->nkids;
            for (proven_size_t q = 2; q < nd->nkids; q++) if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
            bool scalar = be >= 2 && ck_lc_value_words((const low_cst_t *const *)(nd->kids + 2), be - 2);
            const low_cst_t *l = (be + 2 == nd->nkids) ? ck_lc_list(nd->kids[be + 1]) : NULL;
            if (l) {
                if (!ck_atom(l->kids[2]) || !ck_elem_sized(l->kids[2]->tok.lex)) {   // 원소가 줄·구조체 — `index` 가 보기를 낸다
                    if (x->nvel < LC_MAX) x->vel[x->nvel++] = nd->kids[1]->tok.lex; else x->over = true;
                }
                if (kw == LOW_KW_VAR || !lc_const(l)) {         // ⓐ 이 블록의 틀 안 자리
                    lc_set_taint(x, nd->kids[1]->tok.lex, depth);
                    if (kw == LOW_KW_VAR) { if (x->narr < LC_MAX) x->arr[x->narr++] = nd->kids[1]->tok.lex; else x->over = true; }
                }
                bool rows = !ck_atom(l->kids[2]);                  // §13.10 — 줄의 나열: 줄 값(나열)은 칸마다 **베껴진다**
                for (proven_size_t q = 3; q < l->nkids; q++) {   // 원소 속의 흐름(원소는 칸에 복사된다 — 원소 자체가 나열이면 안 된다)
                    if (rows && ck_lc_list(l->kids[q])) continue;
                    { int cq = lc_carry(x, l->kids[q]); if (cq >= LC_INF) lc_escape(out, x, nd->kids[0]->tok.line, cq >= LC_TEMPF ? 2 : 1); }
                }
            } else if (!scalar) {
                // ★ RFC-0135 S2 (D11) — 블록 끝에서 돌려줄 할당기 바이트는 이 블록의 것이다(밖으로 나가면 돌려준 뒤를 본다)
                const low_cst_t *uv = be + 2 == nd->nkids ? nd->kids[be + 1] : NULL;
                while (uv && uv->kind == LOW_CST_GROUP && uv->nkids == 1) uv = uv->kids[0];
                if (lc_is_into(uv) && uv->nkids == 4) lc_set_taint(x, nd->kids[1]->tok.lex, depth);
                int dv = lc_tail(x, nd, be + 1);
                if (dv >= LC_INF) lc_escape(out, x, nd->kids[0]->tok.line, dv >= LC_TEMPF ? 2 : 1);
                else if (dv > 0) lc_set_taint(x, nd->kids[1]->tok.lex, dv);
            }
            if (x->nd < LC_MAX) {
                x->d[x->nd].name = nd->kids[1]->tok.lex; x->d[x->nd].depth = depth; x->d[x->nd].scalar = scalar;
                x->d[x->nd].ty = nd->nkids >= 4 && ck_atom(nd->kids[2]) ? nd->kids[2]->tok.lex : (proven_u8str_view_t){ 0 };
                x->nd++;
            }
            else x->over = true;
        } else if (kw == LOW_KW_SET && nd->nkids >= 3) {
            const low_cst_t *tg = nd->kids[1];
            bool bare = ck_atom(tg);
            for (int hop = 0; tg && hop < 16; hop++) {
                if (tg->kind == LOW_CST_GROUP) tg = tg->nkids ? tg->kids[0] : NULL;
                else if (tg->kind == LOW_CST_FORM && tg->nkids >= 2) tg = tg->kids[1];
                else break;
            }
            if (tg && ck_atom(tg)) {
                proven_u8str_view_t base = tg->tok.lex;
                if (bare) for (proven_size_t i = 0; i < x->narr; i++)
                    if (proven_u8str_view_eq(x->arr[i], base)) {
                        emit(out, "E-ARRAY-SET", "an array's storage cannot be re-pointed: `set <array> …` would leave its cells "
                             "behind. Write the cells — `set (idx buf i) v .` — or copy a whole list in with `copy buf <other> .` (RFC-0132 §6)", nd->kids[0]->tok.line);
                        break;
                    }
                bool bscalar = false; int bd = lc_decl(x, base, &bscalar);
                if (!(bare && bscalar)) {
                    int dv = lc_tail(x, nd, 2);
                    if (dv >= LC_INF) lc_escape(out, x, nd->kids[0]->tok.line, dv >= LC_TEMPF ? 2 : 1);
                    else if (dv > bd) lc_escape(out, x, nd->kids[0]->tok.line, 0);
                    else if (dv > 0 && bare) lc_set_taint(x, base, dv);
                    else if (dv > 0 && bd > 0) {
                        // ★★★ RFC-0150 D5 — 지역 구조체의 칸(슬라이스 칸 등)에 틀 자리를 보는 값을 넣으면 그 구조체도 그 자리를 본다.
                        //   전에는 `bare` 가 아니면 아무것도 적지 않아, 제 배열 칸을 보는 뷰를 슬라이스 칸에 담은 구조체를
                        //   돌려주는 것이 통과했다. 배열 칸에 주는 값은 바이트로 베껴지므로(T2b-3b) 그 자리는 빼고 적는다.
                        const low_cst_t *ft = nd->kids[1];
                        while (ft && ft->kind == LOW_CST_GROUP && ft->nkids == 1) ft = ft->kids[0];
                        bool arr_field = ft && ft->kind == LOW_CST_FORM && ft->nkids >= 3 && ck_atom(ft->kids[0]) &&
                                         veq(ft->kids[0]->tok.lex, "field") && ck_atom(ft->kids[1]) && ck_atom(ft->kids[2]) &&
                                         proven_u8str_view_eq(ft->kids[1]->tok.lex, base) &&
                                         lc_decl_ty(x, base).size && ck_is_array_field(lc_decl_ty(x, base), ft->kids[2]->tok.lex);
                        if (!arr_field) lc_set_taint(x, base, dv);
                    }
                }
            }
        } else if (kw == LOW_KW_RETURN && !x->scalar_out) {   // 스칼라를 돌려주면 바이트 자리는 따라 나가지 못한다(X-0086)
            int dv = lc_tail(x, nd, 1);
            if (dv > 0) lc_escape(out, x, nd->kids[0]->tok.line, dv >= LC_TEMPF ? 2 : dv >= LC_INF ? 1 : 0);
        }
        for (proven_size_t j = 0; j + 1 < nd->nkids; j++) {   // actor 에게 건넨다 — actor 가 그 자리보다 오래 살 수 있다
            if (!ck_atom(nd->kids[j]) || !veq(nd->kids[j]->tok.lex, "send")) continue;
            // ★ 받는 actor 가 **같은 블록이나 더 안쪽**에 선언된 지역이면 나열보다 오래 살지 못한다 — 건네도 된다
            //   (틀 안 배열을 뒤받침으로 준 범프 할당자 `send bb init buf`). 매개변수 · 칸 · 모듈 이름은 깊이 0 이다.
            const low_cst_t *tg = nd->kids[j + 1];
            int ad = ck_atom(tg) && tg->tok.kind == LOW_TOK_IDENT ? lc_decl(x, tg->tok.lex, NULL) : 0;
            for (proven_size_t q = j + 2; q < nd->nkids; q++) {
                int dq = lc_carry(x, nd->kids[q]);
                if (dq > 0 && (dq >= LC_INF || ad < dq)) { lc_escape(out, x, nd->kids[j]->tok.line, dq >= LC_TEMPF ? 2 : 0); break; }
                if (dq > 0 && ck_atom(tg)) lc_set_taint(x, tg->tok.lex, dq);   // 이제 그 actor 가 주는 것도 이 틀을 본다
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) lc_walk(out, x, nd->kids[i], depth);
}
// 틀 안 나열 바이트를 센다 — `var` 에 묶은 것 · 실행 중 원소가 든 것 · `mut` 매개변수로 넘긴 것(IR 과 같은 가름).
static bool ck_struct_has_array(proven_u8str_view_t ty);   // 아래에 정의
static void lc_count(lc_t *x, const low_cst_t *nd, bool forced) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    // ★ RFC-0150 D5 — 바이트를 세지 않아도 볼 수명이 있다: 지역 구조체의 배열 칸(op 의 레코드 풀 = 그 op 의 틀)
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) && ck_atom(nd->kids[2]) &&
        ck_struct_has_array(nd->kids[2]->tok.lex)) x->sarr = true;
    if (lc_is_into(nd)) {                                        // 틀을 쓰지 않는다 — 원소 속만 센다
        if (nd->nkids == 4) x->autorel = true;                   // 그래도 그 바이트의 수명은 본다(블록 끝에 돌려준다)
        lc_count(x, nd->kids[1], false);
        const low_cst_t *l = ck_lc_list(nd->kids[2]);
        if (l) for (proven_size_t q = 3; q < l->nkids; q++) lc_count(x, l->kids[q], false);
        return;
    }
    const low_cst_t *l = ck_lc_list(nd);
    if (l) {
        if (forced || !lc_const(l)) x->bytes += lc_bytes(l);
        for (proven_size_t q = 3; q < l->nkids; q++) lc_count(x, l->kids[q], false);
        return;
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_VAR) {
        proven_size_t be = nd->nkids;
        for (proven_size_t q = 2; q < nd->nkids; q++) if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
        for (proven_size_t q = 0; q < nd->nkids; q++) lc_count(x, nd->kids[q], q == be + 1 && be + 2 == nd->nkids);
        return;
    }
    // 머리는 첫 자리(중첩) 또는 문장 꼬리의 첫 낱말(`--flat`) — 그 뒤가 인자다.
    const low_opinfo_t *op = NULL; low_op_header_t hc = { 0 }; proven_size_t h0 = 0;
    if (nd->kind == LOW_CST_FORM && ck_r1_tab)
        for (proven_size_t j = 0; j + 1 < nd->nkids && !op; j++)
            if (ck_atom(nd->kids[j]) && nd->kids[j]->tok.kind == LOW_TOK_IDENT && nd->kids[j]->tok.kw == LOW_KW_NONE) {
                op = ck_find_callee_at(ck_r1_tab, ck_r1_nt, nd->kids[j]);
                h0 = j;
                if (op && op->form) hc = low_op_header(op->form);
                if (!op) break;
            }
    for (proven_size_t q = 0; q < nd->nkids; q++)
        lc_count(x, nd->kids[q], op && op->form && q > h0 && q - h0 - 1 < hc.np && ck_param_mutq(op->form, &hc, q - h0 - 1));
}
// 이 몸에서 부르는 op 을 따라가 `target` 에 닿는가(재귀 고리) — 한 번 본 op 은 다시 안 본다.
static bool lc_reaches(const low_cst_t *nd, const low_cst_t *target, unsigned char *seen, int depth) {
    if (!nd) return false;
    if (depth > 4000) return true;                            // 이만큼 깊은 부름 사슬은 다 못 본다 — 놓치느니 «되돌아올 수 있다» 쪽
    if (nd->kind == LOW_CST_ATOM) {
        if (nd->tok.kind != LOW_TOK_IDENT || nd->tok.kw != LOW_KW_NONE || !ck_r1_tab) return false;
        const low_opinfo_t *op = ck_find_callee_at(ck_r1_tab, ck_r1_nt, nd);
        if (!op || !op->form) return false;
        if (op->form == target) return true;
        proven_size_t oi = (proven_size_t)(op - ck_r1_tab);
        if (seen[oi]) return false;
        seen[oi] = 1;
        return lc_reaches(op->body, target, seen, depth + 1);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) if (lc_reaches(nd->kids[i], target, seen, depth)) return true;
    return false;
}
// ★★ RFC-0132 T2b-3 §13.3 (L4) — 같은 내용의 읽기 전용 리터럴(ⓑ) 둘이 **같은 자리인지는 정하지 않는다**. 그러니
//   두 쪽이 모두 ⓑ 리터럴에서 왔다는 것이 번역 시점에 보이는 «같은 자리인가» 물음(`same_slice`)은 거절한다
//   (`E-LIT-IDENTITY`) — 답이 처리기·최적화·뒤끝(VM/네이티브)마다 다를 수 있다. 보이는 것만 본다: 문자열
//   리터럴 · 상수 나열 · 그런 값에 `let` 으로 묶은 이름 · 그것의 `subslice`. op 경계를 건넌 뒤는 못 본다(정본이
//   «그 답에 기대는 프로그램은 적합하지 아니하다» 로 적는다).
#define LI_MAX 256
typedef struct { proven_u8str_view_t n[LI_MAX]; proven_size_t nn; } li_t;
static bool li_ro(const li_t *x, const low_cst_t *e) {
    while (e && e->kind == LOW_CST_GROUP && e->nkids == 1) e = e->kids[0];
    if (!e) return false;
    if (e->kind == LOW_CST_ATOM) {
        if (e->tok.kind == LOW_TOK_STRING) return true;
        if (e->tok.kind == LOW_TOK_IDENT)
            for (proven_size_t i = 0; i < x->nn; i++) if (proven_u8str_view_eq(x->n[i], e->tok.lex)) return true;
        return false;
    }
    const low_cst_t *l = ck_lc_list(e);
    if (l) return lc_const(l);
    if (e->kind == LOW_CST_FORM && e->nkids >= 2 && ck_atom(e->kids[0]) && veq(e->kids[0]->tok.lex, "subslice"))
        return li_ro(x, e->kids[1]);
    return false;
}
static void li_walk(low_check_result_t *out, li_t *x, const low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_LET && ck_atom(nd->kids[1])) {
        proven_size_t be = nd->nkids;
        for (proven_size_t q = 2; q < nd->nkids; q++) if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
        proven_size_t nt = nd->nkids - (be + 1);
        bool ro = (nt == 1 && li_ro(x, nd->kids[be + 1])) ||
                  (nt == 3 && ck_atom(nd->kids[be + 1]) && veq(nd->kids[be + 1]->tok.lex, "slice") && ck_atom(nd->kids[be + 3]) &&
                   nd->kids[be + 3]->tok.kind == LOW_TOK_STRING);
        if (ro && x->nn < LI_MAX) x->n[x->nn++] = nd->kids[1]->tok.lex;
    }
    for (proven_size_t j = 0; j + 2 < nd->nkids; j++) {
        if (!ck_atom(nd->kids[j]) || !(veq(nd->kids[j]->tok.lex, "same_slice") || veq(nd->kids[j]->tok.lex, "offset_in"))) continue;
        if (li_ro(x, nd->kids[j + 1]) && li_ro(x, nd->kids[j + 2]))
            emit(out, "E-LIT-IDENTITY", "both sides of this place question (`same_slice` · `offset_in`) come from read-only literals — whether two equal "
                 "literals share one place is deliberately left open (RFC-0132 §13.3), so the answer could differ between "
                 "translators, optimisation levels and the VM and native builds. Compare the CONTENTS instead", nd->kids[j]->tok.line);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) li_walk(out, x, nd->kids[i]);
}
void ck_lit_identity(low_check_result_t *out, const low_cst_t *f) {
    static li_t x;
    x.nn = 0;
    li_walk(out, &x, f);
}
// ★★ RFC-0135 S2 — 블록 끝에 돌려줄 할당기 바이트를 **일찍** `drop t .` 으로 돌려준다. 하강은 그 자리에서 `release` 를 넣고
//   블록 끝에서는 넣지 않는다. 그 뒤로 t 를 쓰면 돌려준 바이트를 보는 것이다(`E-OWN-MOVED`). 선언한 블록이 아닌 안쪽
//   블록에서 `drop` 하면 갈래마다 돌려줬는지가 달라진다(`E-OWN-JOIN`) — 선언한 블록에서만 받는다.
//   바인딩 else 펼치기가 만든 숨은 임시 `$t` 의 값이 돌려주기가 붙은 할당기 폼이면 t 가 그런 이름이다.
static bool ar_mentions(const low_cst_t *nd, proven_u8str_view_t n) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) return nd->tok.kind == LOW_TOK_IDENT && proven_u8str_view_eq(nd->tok.lex, n);
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ar_mentions(nd->kids[i], n)) return true;
    return false;
}
static bool ar_temp_of(const low_cst_t *st, proven_u8str_view_t *name) {   // [let, $n, …, be, (using … 4 kids)]
    if (st->kind != LOW_CST_FORM || st->nkids < 4 || !ck_atom(st->kids[0]) || st->kids[0]->tok.kw != LOW_KW_LET ||
        !ck_atom(st->kids[1]) || st->kids[1]->tok.lex.size < 2 || st->kids[1]->tok.lex.ptr[0] != '$') return false;
    const low_cst_t *v = st->kids[st->nkids - 1];
    while (v && v->kind == LOW_CST_GROUP && v->nkids == 1) v = v->kids[0];
    if (!lc_is_into(v) || v->nkids != 4) return false;
    *name = (proven_u8str_view_t){ .ptr = st->kids[1]->tok.lex.ptr + 1, .size = st->kids[1]->tok.lex.size - 1 };
    return true;
}
void ck_ar_walk(low_check_result_t *out, const low_cst_t *nd, const proven_u8str_view_t *outer, proven_size_t nouter) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind != LOW_CST_BLOCK) { for (proven_size_t i = 0; i < nd->nkids; i++) ck_ar_walk(out, nd->kids[i], outer, nouter); return; }
    enum { AR_MAX = 128 };
    proven_u8str_view_t mine[AR_MAX]; proven_size_t nm = 0;
    proven_u8str_view_t all[AR_MAX]; proven_size_t na = 0;
    if (nouter > AR_MAX) nouter = AR_MAX;                        // 바깥에서 이미 넘침을 말했다(아래)
    for (proven_size_t i = 0; i < nouter; i++) all[na++] = outer[i];
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *st = nd->kids[i];
        proven_u8str_view_t tn;
        if (ar_temp_of(st, &tn)) {
            if (nm >= AR_MAX || na >= AR_MAX) {
                emit(out, "E-IR-LIMIT", "too many allocator bindings in nested blocks for the early-`drop` checker's table — "
                     "refused rather than checked partly. Split the op", st->line);
                return;
            }
            mine[nm++] = tn; all[na++] = tn;
        }
        if (st->kind == LOW_CST_FORM && st->nkids == 2 && ck_atom(st->kids[0]) && st->kids[0]->tok.kw == LOW_KW_DROP && ck_atom(st->kids[1])) {
            proven_u8str_view_t dn = st->kids[1]->tok.lex;
            bool here = false, outside = false;
            for (proven_size_t q = 0; q < nm; q++) if (proven_u8str_view_eq(mine[q], dn)) here = true;
            if (!here) for (proven_size_t q = 0; q < nouter; q++) if (proven_u8str_view_eq(outer[q], dn)) outside = true;
            if (outside)
                emit(out, "E-OWN-JOIN", "these bytes are given back at the end of the block that declared them — a `drop` in an "
                     "inner block gives them back on one path only, and the name is still there on the others. `drop` them in "
                     "the block that declared them (RFC-0135 S2)", st->kids[0]->tok.line);
            if (here)
                for (proven_size_t j = i + 1; j < nd->nkids; j++)
                    if (ar_mentions(nd->kids[j], dn)) {
                        emit(out, "E-OWN-MOVED", "this name's bytes were given back to their allocator by the `drop` above — "
                             "after that they belong to whatever the allocator hands out next (RFC-0135 S2)", nd->kids[j]->line);
                        break;
                    }
        }
        ck_ar_walk(out, st, all, na);
    }
}
// ★★ RFC-0132 P1 (§8.1) — `for` 머리가 읽은 것은 루프 동안 얼린다. 그래서 몸 안에서
//   · 셈의 이름(`for i count …` · `for i range …` 의 i)과 머리가 읽은 이름(`n` · `a` · `b` · `step` 의 값)을 `set` 하면 거절 —
//     `for i count u64 (len xs) .` 안에서 `set xs …` 로 줄이면 몸이 얻은 «i < len xs» 가 거짓이 된다(칸 내용 쓰기는 된다).
//   · `for x mut buf` 는 루프 동안 `buf` 전체의 배타적 빌림이다 — 몸이 `buf` 를 읽거나 쓰면 같은 칸에 두 번째 길이 열린다.
//   기존 원천(`for x xs`)은 이 규칙을 받지 않는다(옛 코드를 바꾸지 않는다).
typedef struct { proven_u8str_view_t nm[32]; proven_size_t nn; bool over; } fh_names_t;
static void fh_collect(fh_names_t *h, const low_cst_t *e) {   // 머리 낱말 안의 이름(타입 낱말 · `step` · 수 · 내장 머리는 빼고)
    if (!e) return;
    if (e->kind == LOW_CST_ATOM) {
        if (e->tok.kind == LOW_TOK_IDENT && e->tok.kw == LOW_KW_NONE && !veq(e->tok.lex, "step") && !ck_scalar_head(e->tok.lex) &&
            !low_ir_is_builtin_name(e->tok.lex)) {
            if (h->nn < 32) h->nm[h->nn++] = e->tok.lex; else h->over = true;
        }
        return;
    }
    for (proven_size_t q = 0; q < e->nkids; q++) fh_collect(h, e->kids[q]);
}
static const low_cst_t *fh_set_of(const low_cst_t *e, const fh_names_t *h, proven_size_t *which) {   // 몸 안에서 그 이름을 `set` 하는 자리
    if (!e || e->kind == LOW_CST_ATOM) return NULL;
    if (e->kind == LOW_CST_FORM && e->nkids >= 2 && ck_atom(e->kids[0]) && e->kids[0]->tok.kw == LOW_KW_SET && ck_atom(e->kids[1]))
        for (proven_size_t q = 0; q < h->nn; q++)
            if (proven_u8str_view_eq(e->kids[1]->tok.lex, h->nm[q])) { *which = q; return e; }
    for (proven_size_t q = 0; q < e->nkids; q++) { const low_cst_t *r = fh_set_of(e->kids[q], h, which); if (r) return r; }
    return NULL;
}
void ck_fh_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    bool recur_ = nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_FOR &&
                  ck_atom(nd->kids[1]) && ck_atom(nd->kids[2]) && nd->kids[2]->tok.kw == LOW_KW_BE;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_FOR && ck_atom(nd->kids[1]) &&
        ck_atom(nd->kids[2]) && (recur_ || (nd->kids[2]->tok.kw == LOW_KW_NONE &&
        // ★ RFC-0150 §8-29 — `count` 는 이제 저자의 이름일 수 있다. 세는 꼴은 뒤에 타입 낱말이 온다(`for i count u64 n`);
        //   `for x count. do` 는 원천 이름 `count` 를 도는 꼴이라 아래 «사본에 set» 갈래로 가야 한다(low_ir_stmt.c `count_shape` 와 같은 판정).
        ((veq(nd->kids[2]->tok.lex, "count") && nd->nkids >= 5 && ck_atom(nd->kids[3]) && nd->kids[3]->tok.kw == LOW_KW_NONE &&
          !veq(nd->kids[3]->tok.lex, "where")) || veq(nd->kids[2]->tok.lex, "range") || veq(nd->kids[2]->tok.lex, "mut"))))) {
        proven_size_t b = nd->nkids;
        for (proven_size_t q = 3; q < nd->nkids; q++) if (nd->kids[q]->kind == LOW_CST_BLOCK) { b = q; break; }
        proven_size_t wi = b;                                       // `where` 의 조건은 바퀴마다 다시 잰다 — 얼리지 않는다
        for (proven_size_t q = 3; q < b; q++) if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_NONE && veq(nd->kids[q]->tok.lex, "where")) { wi = q; break; }
        bool is_mut = !recur_ && veq(nd->kids[2]->tok.lex, "mut");
        static fh_names_t h;
        h.nn = 0; h.over = false;
        if (!is_mut) h.nm[h.nn++] = nd->kids[1]->tok.lex;
        if (!recur_) for (proven_size_t q = is_mut ? 3 : 4; q < wi; q++) fh_collect(&h, nd->kids[q]);   // 점화식은 셈 이름만 지킨다
        if (h.over)
            emit(out, "E-IR-LIMIT", "this loop head names too many things for the frozen-head checker's table — refused rather "
                 "than checked partly. Bind the bounds to a few names first", nd->kids[0]->tok.line);
        const low_cst_t *body = b < nd->nkids ? nd->kids[b] : NULL;
        if (body && is_mut) {
            for (proven_size_t q = 0; q < h.nn; q++)
                if (ar_mentions(body, h.nm[q])) {
                    emit(out, "E-FOR-HEAD", "`for x mut <slice>` borrows the whole slice for the loop — inside the body touch the "
                         "elements only through the loop name; reading or writing the slice itself opens a second path to the same "
                         "cell (RFC-0132 §8.1)", nd->kids[0]->tok.line);
                    break;
                }
        } else if (body) {
            proven_size_t which = 0;
            const low_cst_t *hit = fh_set_of(body, &h, &which);
            if (hit)
                emit(out, "E-FOR-HEAD", which == 0
                     ? "the loop's counting name is set by the loop itself — it cannot be changed inside the body (RFC-0132 §8.1)"
                     : "a name the loop head read is frozen for the loop — changing it inside the body would make the head's "
                       "facts (like «i < len xs») false. Change the cells' contents if you must, not the name (RFC-0132 §8.1)",
                     hit->kids[0]->tok.line);
        }
    }
    // ★★★ **`mut` 없는 원소 이름에는 쓸 수 없다** (모호 M-0005 · 2026-10-08 소유자 «권고대로»).
    //   `for x xs do set x 1 . end` 가 통과했고 **아무것도 바꾸지 않았다** — `x` 는 그 바퀴의 사본이라 `xs` 는 그대로다.
    //   아무것도 못 바꾸는 `set` 은 읽는 사람을 속인다. 칸을 바꾸려면 `for x mut xs` 라고 적는다.
    //   ☞ 원천 이름(`xs`)을 몸에서 `set` 하는 것은 그대로 둔다 — RFC-0132 §13.12 가 옛 코드를 안 바꾸기로 했다.
    else if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_FOR &&
             ck_atom(nd->kids[1]) && nd->kids[1]->tok.kind == LOW_TOK_IDENT) {
        static fh_names_t e;
        e.nn = 0; e.over = false;
        e.nm[e.nn++] = nd->kids[1]->tok.lex;
        proven_size_t which = 0;
        for (proven_size_t q = 2; q < nd->nkids; q++)
            if (nd->kids[q]->kind == LOW_CST_BLOCK) {
                const low_cst_t *hit = fh_set_of(nd->kids[q], &e, &which);
                if (hit)
                    emit(out, "E-FOR-HEAD", "this loop name is a COPY of the element — `set` on it changes nothing in the slice. "
                         "To write the cells, say so in the head: `for x mut <slice> do … end`. To keep a running value, use "
                         "another name", hit->kids[0]->tok.line);
                break;
            }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_fh_walk(out, nd->kids[i]);
}
// ★ RFC-0132 P3 — `copy` 의 두 길이가 번역 시점에 알려져 있으면(둘 다 이 op 의 `lit array T N` 이름) 같아야 한다(E-COPY-LEN).

static void cl_walk(low_check_result_t *out, const low_cst_t *nd, cl_ent_t **tp, proven_size_t *cap, proven_size_t *nt) {
    cl_ent_t *t = *tp;
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) && (nd->kids[0]->tok.kw == LOW_KW_VAR || nd->kids[0]->tok.kw == LOW_KW_LET) &&
        ck_atom(nd->kids[1])) {
        const low_cst_t *l = ck_lc_list(nd->kids[nd->nkids - 1]);
        if (l && veq(l->kids[1]->tok.lex, "array") && l->nkids > 3 && ck_atom(l->kids[3]) && l->kids[3]->tok.kind == LOW_TOK_NUMBER) {
            LOW_FIT(*tp, *cap, *nt + 1); t = *tp;
            t[*nt].n = nd->kids[1]->tok.lex; t[*nt].len = strtoll((const char *)l->kids[3]->tok.lex.ptr, NULL, 0); (*nt)++;
        }
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids == 3 && ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "copy") &&
        ck_atom(nd->kids[1]) && ck_atom(nd->kids[2])) {
        long long a = -1, b = -1;
        for (proven_size_t q = *nt; q-- > 0; ) {
            if (a < 0 && proven_u8str_view_eq(t[q].n, nd->kids[1]->tok.lex)) a = t[q].len;
            if (b < 0 && proven_u8str_view_eq(t[q].n, nd->kids[2]->tok.lex)) b = t[q].len;
        }
        if (a >= 0 && b >= 0 && a != b)
            emit(out, "E-COPY-LEN", "`copy` needs the two slices to have the same length — these two lists are declared with "
                 "different lengths, so the copy could never succeed (RFC-0132 §6)", nd->kids[0]->tok.line);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) cl_walk(out, nd->kids[i], tp, cap, nt);
}
void ck_cl_walk(low_check_result_t *out, const low_cst_t *nd) {
    cl_ent_t *t = NULL; proven_size_t cap = 0, nt = 0;
    cl_walk(out, nd, &t, &cap, &nt);
    low_free(t);
}
void ck_lit_frames(low_check_result_t *out, const low_cst_t *f) {
    static lc_t x;
    memset(&x, 0, sizeof x);
    lc_count(&x, f, false);
    if (!x.bytes && !x.autorel && !x.sarr) return;               // 틀 안 나열도 돌려줄 바이트도 지역 구조체의 배열 칸도 없으면 볼 수명이 없다
    {
        low_op_header_t h = low_op_header(f);
        const low_cst_t *ow[4]; proven_size_t nw = 0; bool flat = true;
        for (proven_size_t j = h.out_s; j < h.out_e; j++) {
            if (!ck_atom(f->kids[j])) { flat = false; continue; }
            if (veq(f->kids[j]->tok.lex, "output") || veq(f->kids[j]->tok.lex, ".")) continue;
            if (nw < 4) ow[nw] = f->kids[j];
            nw++;
        }
        x.scalar_out = flat && nw <= 4 && ck_lc_value_words((const low_cst_t *const *)ow, nw);
    }
    lc_walk(out, &x, f, 0);
    if (x.over)
        emit(out, "E-IR-LIMIT", "too many names in this op for the list-literal lifetime checker's table — refused rather "
             "than checked partly. Split the op", f->line);
    if (x.bytes > low_lbuf_max()) {
        static char fb[320];
        low_bfmt(fb, sizeof fb, "this op's list literals need {} bytes of frame storage — more than one op may hold on this "
                 "machine ({}). A frame this large is a stack overflow waiting for a deep call; keep big tables constant (`let`, "
                 "read-only) or take them from an allocator (`use`, RFC-0135)", PROVEN_ARG((size_t)((size_t)x.bytes)), PROVEN_ARG((unsigned)(low_lbuf_max())));
        emit(out, "E-FRAME-SIZE", fb, f->line);
    } else if (x.bytes && ck_r1_tab) {
        // ★★ RFC-0135 S3 (D7) — 재귀는 깊이만큼 틀을 곱하고, 그 깊이는 번역 시점에 모른다. 그러면 스택이 넘치지 않음을
        //   빌드가 보일 수 없다 — 알림이 아니라 **거절**이다(전엔 W-FRAME-RECURSIVE; X-0084 가 실제로 넘쳤다).
        LOW_TABLE(unsigned char, seen, ck_r1_nt);
        const low_cst_t *body = f->kids[f->nkids - 1];
        if (body && body->kind == LOW_CST_BLOCK && lc_reaches(body, f, seen, 0)) {
            static char wb[360];
            low_bfmt(wb, sizeof wb, "this op holds {} bytes of list-literal frame storage and can call ITSELF (directly or "
                     "through other ops) — every level of the recursion holds its own copy and the depth is not known when "
                     "the program is translated, so the build cannot show the stack is enough. Take the list from an "
                     "allocator inside the recursion (`var buf use al … . else …`), or make the op not recursive "
                     "(RFC-0135 D7)", PROVEN_ARG((size_t)((size_t)x.bytes)));
            emit(out, "E-FRAME-RECURSIVE", wb, f->line);
        }
    }
}

// ★★ RFC-0135 S3 — **진입 op 마다 스택의 틀 안 나열 최대**. 부르는 관계를 따라 가장 깊은 길의 틀 안 나열 바이트 합을
//   재어, 실행 중 예산(S0 · LOW_SBUDGET_*)을 넘으면 **번역 시점에** 거절한다 — 재귀하는 op 은 틀 안 나열을 가질 수 없으므로
//   (E-FRAME-RECURSIVE) 순환이 있어도 그 길의 합은 정해진다. 실행 중 검사(S0)는 그대로 둔다(그린스레드 · 검사 밖 경로의 안전망).
static proven_size_t ck_op_lbytes(const low_cst_t *f) {
    static lc_t x;
    memset(&x, 0, sizeof x);
    lc_count(&x, f, false);
    return x.bytes;
}
static void sb_callees(const low_cst_t *nd, proven_size_t *out, proven_size_t *n, proven_size_t cap) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) {
        if (nd->tok.kind != LOW_TOK_IDENT || nd->tok.kw != LOW_KW_NONE || !ck_r1_tab) return;
        const low_opinfo_t *op = ck_find_callee_at(ck_r1_tab, ck_r1_nt, nd);
        if (!op) return;
        proven_size_t oi = (proven_size_t)(op - ck_r1_tab);
        for (proven_size_t i = 0; i < *n; i++) if (out[i] == oi) return;
        if (*n < cap) out[(*n)++] = oi;
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) sb_callees(nd->kids[i], out, n, cap);
}
static unsigned long long sb_path(proven_size_t oi, unsigned long long *memo, unsigned char *state, const proven_size_t *own, int depth) {
    if (state[oi] == 2) return memo[oi];
    if (state[oi] == 1 || depth > 4000) return 0;               // 순환 — 재귀하는 op 은 틀 안 나열이 없다(E-FRAME-RECURSIVE)
    state[oi] = 1;
    LOW_TABLE(proven_size_t, local, ck_r1_nt); proven_size_t nl = 0;
    sb_callees(ck_r1_tab[oi].body, local, &nl, local_cap);
    unsigned long long best = 0;
    for (proven_size_t i = 0; i < nl; i++) { unsigned long long p = sb_path(local[i], memo, state, own, depth + 1); if (p > best) best = p; }
    memo[oi] = own[oi] + best; state[oi] = 2;
    return memo[oi];
}
static bool g_stack_report;
void low_check_set_stack_report(bool on) { g_stack_report = on; }
// 그린스레드에서 도는 op — `spawn <op>`(태스크) · `spawn send <actor> <메시지>`(비동기 처리기). 그 길은 그린스레드 예산을 받는다.
static void sb_spawned(const low_cst_t *nd, unsigned char *gt) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t j = 0; j + 1 < nd->nkids; j++) {
        const low_cst_t *a = nd->kids[j];
        if (!ck_atom(a) || a->tok.kw != LOW_KW_SPAWN) continue;
        const low_cst_t *b = nd->kids[j + 1], *m = NULL;
        if (ck_atom(b) && b->tok.kw == LOW_KW_SEND) m = j + 3 < nd->nkids ? nd->kids[j + 3] : NULL;
        else if (ck_atom(b) && b->tok.kw != LOW_KW_ACTOR) m = b;
        if (m && ck_atom(m)) {
            const low_opinfo_t *op = ck_find_callee_at(ck_r1_tab, ck_r1_nt, m);
            if (op) gt[op - ck_r1_tab] = 1;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) sb_spawned(nd->kids[i], gt);
}
void ck_stack_bound(low_check_result_t *out) {
    if (!ck_r1_tab || !ck_r1_nt) return;
    proven_size_t n = ck_r1_nt;
    // ★ W-20261112-0207 — 이 패스의 작업 배열 다섯은 한 아레나에서(끝에서 한 번에 돌려준다)
    low_scratch_t sk_;
    (void)low_scratch_open(&sk_, low_scratch_need(n, sizeof(unsigned long long)) + 3 * low_scratch_need(n, 1) + low_scratch_need(n, sizeof(proven_size_t)));
    unsigned long long *memo = low_scratch_zalloc(&sk_, n, sizeof *memo);
    unsigned char *state = low_scratch_zalloc(&sk_, n, 1), *called = low_scratch_zalloc(&sk_, n, 1), *gt = low_scratch_zalloc(&sk_, n, 1);
    proven_size_t *own = low_scratch_zalloc(&sk_, n, sizeof *own);
    if (!memo || !state || !called || !own || !gt) { low_scratch_close(&sk_); return; }
    bool any = false;
    for (proven_size_t i = 0; i < n; i++) {
        own[i] = ck_r1_tab[i].form ? ck_op_lbytes(ck_r1_tab[i].form) : 0;
        if (own[i]) any = true;
    }
    if (any || g_stack_report) {
        for (proven_size_t i = 0; i < n; i++) sb_spawned(ck_r1_tab[i].body, gt);
        for (proven_size_t i = 0; i < n; i++) {
            LOW_TABLE(proven_size_t, local, ck_r1_nt); proven_size_t nl = 0;
            sb_callees(ck_r1_tab[i].body, local, &nl, local_cap);
            for (proven_size_t k = 0; k < nl; k++) if (local[k] != i) called[local[k]] = 1;
        }
        long budget = low_ir_target()->no_heap ? LOW_SBUDGET_FREE : LOW_SBUDGET_HOST;
        if (g_stack_report) low_pf("stack-report: op · deepest path's list-literal bytes / budget (RFC-0135 S3)\n");
        for (proven_size_t i = 0; i < n; i++) {
            if (!ck_r1_tab[i].form) continue;
            // ★ 그린스레드에서 도는 op(태스크 · 비동기 처리기)은 부르는 쪽이 있어도 제 길을 그린스레드 예산으로 잰다
            if (gt[i] && !low_ir_target()->no_heap) {
                unsigned long long p = sb_path(i, memo, state, own, 0);
                if (g_stack_report)
                    low_pf("  {:<32} {:8} / {}  task{}\n", low_sv((const char *)ck_r1_tab[i].name.ptr, (int)ck_r1_tab[i].name.size),
                           PROVEN_ARG((unsigned long long)(p)), PROVEN_ARG((long long)((long)LOW_SBUDGET_GT)), proven_arg_cstr(p > (unsigned long long)LOW_SBUDGET_GT ? "  ★ over" : ""));
                if (p > (unsigned long long)LOW_SBUDGET_GT) {
                    static char gbuf[360];
                    low_bfmt(gbuf, sizeof gbuf, "this op runs as a task (a green thread, `spawn`), and the deepest call path from it "
                             "keeps {} bytes of list literals on the stack at once — more than a green thread's stack budget ({}). "
                             "Take the big lists from an allocator (`use`), or split the path (RFC-0135 S3)", PROVEN_ARG((unsigned long long)(p)), PROVEN_ARG((long long)((long)LOW_SBUDGET_GT)));
                    emit(out, "E-STACK-BUDGET", gbuf, ck_r1_tab[i].form->line);
                }
            }
            if (called[i]) continue;                                // 진입(아무도 부르지 않는 op)만 — 길은 거기서 시작한다
            unsigned long long p = sb_path(i, memo, state, own, 0);
            if (g_stack_report)
                low_pf("  {:<32} {:8} / {}  entry{}\n", low_sv((const char *)ck_r1_tab[i].name.ptr, (int)ck_r1_tab[i].name.size),
                       PROVEN_ARG((unsigned long long)(p)), PROVEN_ARG((long long)(budget)), proven_arg_cstr(p > (unsigned long long)budget ? "  ★ over" : ""));
            if (p > (unsigned long long)budget) {
                static char sbuf[360];
                low_bfmt(sbuf, sizeof sbuf, "the deepest call path from this op keeps {} bytes of list literals on the stack at "
                         "once — more than the stack budget on this machine ({}). The program would stop there at run time; "
                         "take the big lists from an allocator (`use`), or split the path (RFC-0135 S3)", PROVEN_ARG((unsigned long long)(p)), PROVEN_ARG((long long)(budget)));
                emit(out, "E-STACK-BUDGET", sbuf, ck_r1_tab[i].form->line);
            }
        }
    }
    low_scratch_close(&sk_);
}

void ck_regions(low_check_result_t *out, const low_cst_t *f, const low_cst_t *nd) {
    if (!nd) return;
    for (proven_size_t j = 0; j + 1 < nd->nkids; j++) {
        if (nd->kids[j]->kind != LOW_CST_ATOM || !veq(nd->kids[j]->tok.lex, "stack_new")) continue;
        const low_cst_t *rn = nd->kids[j + 1];
        if (rn->kind != LOW_CST_ATOM) continue;
        if (veq(rn->tok.lex, "capacity")) continue;        // region 을 생략한 형태
        if (!ck_is_region_param(f, rn->tok.lex))
            emit(out, "E-REGION-UNDEF",
                 "`stack_new` names something that is not a `region` parameter of this op "
                 "(the lowering ERASES this name — that does not mean it need not be checked)",
                 nd->line);
    }
    for (proven_size_t j = 0; j < nd->nkids; j++) ck_regions(out, f, nd->kids[j]);
}


