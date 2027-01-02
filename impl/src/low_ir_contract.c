// low_ir_contract.c — build modes, contract entry checks, contract test oracle, notrap marking (see low_ir_priv.h).
#include "low_mem.h"
#include "low_fmt.h"
#include "low_hwm.h"
#include "low_ir.h"
#include "low_typecheck.h"
#include "low_ir_priv.h"
#include "low_arity.h"
#include "low_token.h"
#include "low_diag.h"
#include "low_smt.h"
#include "low_blake3.h"
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

// ── build / dump / free ───────────────────────────────────────────────────────

// ★ `slice <T>` 의 원소 크기/부동 여부. T 를 못 읽으면 0(= u8 바이트 슬라이스).
//   지금까지 이것을 아무도 안 봤다: `slice u32` 가 **조용히 바이트로 취급**됐다 —
//   len 이 원소 수가 아니라 **바이트 수**를 내고, index 가 **바이트**를 냈다.
//   컴파일되고, 실행되고, **틀린 값을 냈다.** 미구현보다 나쁘다.
// ★ 원소 크기. 스칼라면 폭, **구조체면 레이아웃 크기**(sidx 로 그 구조체를 알려 준다).
 proven_u32 ir_slice_esz_ex(const low_ir_t *ir, const low_parse_result_t *pr, const low_cst_t *f, proven_size_t from,
                                 proven_size_t to, bool *eflt, int *sidx, bool *esgn) {
    *eflt = false; if (sidx) *sidx = -1; if (esgn) *esgn = false;
    for (proven_size_t i = from; i < to && i < f->nkids; i++) {
        if (!is_atom(f->kids[i])) continue;
        if (!veq(f->kids[i]->tok.lex, "slice") && !veq(f->kids[i]->tok.lex, "array")) continue;
        if (i + 1 >= to || i + 1 >= f->nkids || !is_atom(f->kids[i + 1])) return 0;
        const proven_u8str_view_t ew = ir_base_word(pr, f->kids[i + 1]->tok.lex);   // 별칭은 바탕 타입으로
        ityp_t e = ity_of_word(ew);
        if (e.known && e.bits) { *eflt = e.flt; if (esgn) *esgn = e.sign; return (proven_u8)(e.bits / 8); }
        if (ir) {   // ★ 구조체 원소
            bool sf; proven_size_t si = ir_struct_find(ir, ew, &sf);
            if (sf && ir->structs[si].viewable && ir->structs[si].total) {
                if (sidx) *sidx = (int)si;
                return ir->structs[si].total;
            }
        }
        return 0;
    }
    return 0;
}

// option · result 가 싼 타입(들)에 빠른 경로의 정수 칸이 못 담는 것이 있는가.
bool ir_opt_wide(const low_ir_t *ir, const low_parse_result_t *pr, const low_cst_t *f, proven_size_t from, proven_size_t to) {
    static const char *const no[] = { "f32", "f64", "u128", "i128", "slice", "array", "vec", "mask", "option", "result", "ref", "mut_ref", "owned" };
    for (proven_size_t i = from; i < to && i < f->nkids; i++) {
        const low_cst_t *k = f->kids[i];
        if (!is_atom(k)) { if (ir_opt_wide(ir, pr, k, 0, k->nkids)) return true; continue; }
        const proven_u8str_view_t w = ir_base_word(pr, k->tok.lex);
        for (proven_size_t j = 0; j < sizeof no / sizeof *no; j++) if (veq(w, no[j])) return true;
        bool sf; ir_struct_find(ir, w, &sf);
        if (sf) return true;
    }
    return false;
}

 bool ir_type_is_slice(const ir_ctx_t *c, proven_u8str_view_t w) {
    if (veq(w, "slice") || veq(w, "array")) return true;
    for (proven_size_t i = 0; i < c->nalias; i++)
        if (proven_u8str_view_eq(c->slice_alias[i], w)) return true;
    return false;
}

/* ity_lo · ity_hi — low_ir_priv.h */

// ── 계약 진입 검사 (RFC-0008 · RFC-0053 §8-7) ────────────────────────────────
// `requires <cmp> <name> <lit>` 를 op 진입에서 **강제**한다. 위반이면 E-VM-CONTRACT.
//
// 왜 필요한가: 구간 분석이 requires 를 *사실*로 써서 런타임 검사를 제거하는데,
// 그 계약이 아무 데서도 강제되지 않으면 **거짓 사실 위에 최적화가 선다**.
// (실측: requires le a 200 인 u8 op 가 a=255 에서 256 을 반환했다.)
// PRINCIPLES.md §0 의 규칙 그대로 — **검사되지 않는 중복은 거짓말로 썩는다.**
//
// `assume` 등급은 정의상 검사하지 않는다(SPEC-005 §6.2: "검사 안 함, 최적화·문서 전제").
// 따라서 **분석도 그것을 사실로 쓰지 않는다** — 검사 없는 전제로 검사를 제거하면
// UB 를 재도입하는 셈이고, 그것은 P1(UB 없음)의 정면 위반이다.
// ★★★ **빌드 모드 × 등급 처리표** (RFC-0008 §6.5 — *"이 RFC 의 심장"*)
//
//   `build <mode> .` 는 **파싱만 됐고 아무 데서도 강제되지 않았다.** 도구가 그렇게 자백했다:
//     *"a `build` declaration is parsed but enforced NOWHERE."*
//   즉 **모드를 적으면 무언가 달라진다고 믿게 두고, 아무것도 안 했다.**
//
//   등급(RFC-0008 §6.1)은 이미 있다: `static`(기본) · `debug` · `assume`.
//   ⇒ 모드가 **어떤 검사를 남기는지**를 실제로 정한다:
//
//        등급 \ 모드   debug   test   release_safe   release_fast   audit
//        static        CHECK   CHECK  TRAP           **DROP**       CHECK+REPORT
//        debug         CHECK   CHECK  **DROP**       **DROP**       CHECK+REPORT
//        assume        —       —      —              —              —      (언제나 무검사)
//
//   ★ 그리고 **무엇을 지웠는지 반드시 말한다**(`--ir`). 모드가 **조용히** 검사를 지우면
//     그것은 최적화가 아니라 **보증의 소멸**이고, 아무도 못 본다.
/* ir_bmode_t — low_ir_priv.h */

 ir_bmode_t g_bmode = IR_BM_DEBUG;
// ★★★ RFC-0009 D6 — interleaving 오라클의 **스케줄 계획**. `schedule` 이 메시지를 고를 때마다 한
//   **선택**을 한다(그 시점 ready 메시지 중 몇 번째). 계획은 그 선택들의 열이다. 오라클이 이 계획을
//   **DFS 로 체계적으로 열거**한다(B — A 의 K-정준 표본을 대체). 평소·네이티브는 계획이 비어 FIFO.
//     · g_sched_plan[step] = 그 단계에서 고를 인덱스(prefix 만 지시, 나머지는 0=front)
//     · g_sched_sizes[step] = 그 단계의 ready 크기(VM 이 채운다 — DFS 가 backtrack 에 쓴다)
//     · g_sched_step = 실행 중 단계 카운터(매 실행 0 리셋) → 끝나면 그 실행의 총 선택 수
/* SCHED_MAXSTEP — low_ir_priv.h */
bool         g_cancel_scope;   // ★ cancel_on_error 스코프 안인가(자식 오류 → 형제 취소)
proven_u16   g_sched_plan[SCHED_MAXSTEP];
proven_size_t g_sched_plan_len;   // 지시된 prefix 길이(그 뒤는 front)
proven_u16   g_sched_sizes[SCHED_MAXSTEP];
proven_size_t g_sched_step;
 proven_size_t g_bdropped = 0;

proven_size_t low_ir_build_dropped(void) { return g_bdropped; }
bool low_ir_mode_names_contracts(void) { return g_bmode == IR_BM_DEBUG || g_bmode == IR_BM_TEST || g_bmode == IR_BM_AUDIT; }
bool low_ir_mode_places_traps(void) { return g_bmode == IR_BM_DEBUG || g_bmode == IR_BM_TEST; }
bool low_ir_set_build_mode(proven_u8str_view_t m) {
    if      (veq(m, "debug"))         g_bmode = IR_BM_DEBUG;
    else if (veq(m, "test"))          g_bmode = IR_BM_TEST;
    else if (veq(m, "release_safe"))  g_bmode = IR_BM_RELEASE_SAFE;
    else if (veq(m, "release_fast"))  g_bmode = IR_BM_RELEASE_FAST;
    else if (veq(m, "audit"))         g_bmode = IR_BM_AUDIT;
    else return false;
    return true;
}
// 이 등급의 검사를 이 모드에서 **남기는가**.
static bool ir_grade_kept(bool is_debug_grade) {
    if (g_bmode == IR_BM_RELEASE_FAST) return false;                 // 전부 지운다
    if (g_bmode == IR_BM_RELEASE_SAFE) return !is_debug_grade;       // debug 등급만 지운다
    return true;                                                     // debug/test/audit — 남긴다
}

 bool ir_requires_at(const low_cst_t *f, proven_size_t i, proven_size_t *k, bool *is_assume,
                           bool *is_debug) {
    if (!is_atom(f->kids[i]) || !veq(f->kids[i]->tok.lex, "requires")) return false;
    proven_size_t j = i + 1;
    *is_assume = false;
    if (is_debug) *is_debug = false;
    while (j < f->nkids && is_atom(f->kids[j]) &&
           (veq(f->kids[j]->tok.lex, "static") || veq(f->kids[j]->tok.lex, "debug") ||
            veq(f->kids[j]->tok.lex, "assume"))) {
        if (veq(f->kids[j]->tok.lex, "assume")) *is_assume = true;
        if (is_debug && veq(f->kids[j]->tok.lex, "debug")) *is_debug = true;
        j++;
    }
    // ★★★ **피연산자가 원자여야 한다고 못박고 있었다** (2026-07-30).
    //   그래서 `requires ge (len a) (mul n n) .` 은 **여기서 이미 버려졌다** — 술어 낱말(`ge`)까지
    //   읽고도 피연산자가 form 이라는 이유로 "requires 가 아니다" 라고 답했다. 그 결과 도구가
    //   *"requires 로 경계를 닫아 보라"* 고 조언하면서 정작 **그 모양을 읽지 않았다.**
    //   ⇒ 술어 낱말만 원자를 요구한다. 피연산자의 모양은 **읽는 쪽**이 판단한다
    //     (원자만 쓰는 기존 경로는 자기가 다시 확인한다 — 아래 두 호출자 모두 그렇게 고쳤다).
    if (j + 2 >= f->nkids || !is_atom(f->kids[j])) return false;
    *k = j;
    return true;
}
// ★★★ **모드가 지운 계약은 사실이 아니다** (2026-11-08 · RFC-0156 §10 · BTS 08 §1.2).
//   `release_fast` 는 `requires` 검사를 지우고, `release_safe` 는 `requires debug` 검사를 지운다.
//   그런데 분석은 그 계약을 **여전히 사실로 읽어** 다른 검사(넘침 · 첨자)를 지웠다 — 계약도 검사도
//   없이 `u8` op 이 256 을 냈다(네이티브). VM 은 지운 검사를 지켜보다 E-VM-ANALYSIS 로 멈췄다.
//   ⇒ 사실로 쓰는 쪽은 **이 판정 하나**를 묻는다: 검사가 남는 계약만 사실이다(`assume` 과 같은 까닭).
bool ir_named_fact_ok(void) { return ir_grade_kept(false); }   // 명명 계약(등급 없음 = static)
bool ir_requires_fact_ok(const low_cst_t *f, proven_size_t i) {
    proven_size_t k; bool is_assume = false, is_debug = false;
    if (!ir_requires_at(f, i, &k, &is_assume, &is_debug)) return false;
    return !is_assume && ir_grade_kept(is_debug);
}
// `ensures [static|debug] <cmp> ret <N>` — requires 와 같은 모양, 좌변이 `ret` 이다.
 bool ir_ensures_at(const low_cst_t *f, proven_size_t i, proven_size_t *k) {
    if (!is_atom(f->kids[i]) || !veq(f->kids[i]->tok.lex, "ensures")) return false;
    proven_size_t j = i + 1;
    while (j < f->nkids && is_atom(f->kids[j]) &&
           (veq(f->kids[j]->tok.lex, "static") || veq(f->kids[j]->tok.lex, "debug"))) j++;
    if (j + 2 >= f->nkids || !is_atom(f->kids[j]) || !is_atom(f->kids[j + 1]) ||
        !is_atom(f->kids[j + 2])) return false;
    if (!veq(f->kids[j + 1]->tok.lex, "ret")) return false;   // 좌변은 반환값이어야 한다
    *k = j;
    return true;
}
// ★★★ **계약 피연산자를 싣는 유일한 답.**
//
//   같은 규칙이 **세 곳**에 있었다(`ir_contract_entry` · `ir_req_emit` · errors 조건) —
//   그리고 **갈렸다**:
//     · `errors bad gt s.w 10 .`   → **강제됐다** (필드 경로를 읽는다)
//     · `requires ge s.w 1 .`      → *"정의되지 않은 이름"* (**오진**)
//     · `requires le s.w k .`      → **조용히 아무 일도 안 했다** (v1 이 리터럴 우변만 봤다)
//   ⇒ **하나로 만든다.** 리터럴 · 지역/파라미터 · **필드 경로** 를 전부 싣는다.
//     못 실으면 **거짓을 반환**하고, 호출자는 **시끄럽게** 거절한다 — 조용히 넘기지 않는다.
 bool ir_contract_operand(ir_ctx_t *c, proven_u8str_view_t v, proven_u32 line) {
    if (line) c->contract_line = line;   // ★ RFC-0157 §8-16 — 이 절의 자리를 계약 검사 명령이 싣는다
    proven_i64 n;
    if (ir_int_lit(v, &n)) { ir_emit(c, IRW_CONST, n); return true; }
    bool glued = false;
    for (proven_size_t z = 0; z < v.size; z++) if (v.ptr[z] == '.') glued = true;
    if (glued) return ir_glued_local(c, v, line);
    bool f2; proven_size_t sl = ir_local_find(c, v, &f2);
    if (!f2) return false;
    ir_emit(c, IRW_LOAD, (proven_i64)sl);
    return true;
}

// ★★★★★ **계약도 `field` 폼을 읽어야 한다** (2026-08-25 — 전위화의 뒤끝).
//   계약 하강은 피연산자를 **낱말**로만 받았다(`ir_contract_operand`). 붙임점
//   시절엔 `s.w` 가 낱말 하나였으니 그것으로 충분했는데, 접근이 **폼**이 되자
//   `requires ge (field s w) 1 .` 이 어느 모양에도 안 맞아 **조용히 건너뛰어졌다** —
//   검사는 초록이고 계약은 없는 상태. ★ 계약이 조용히 사라지는 것은 이 언어가
//   없애려는 바로 그 결함이다(교훈 1). ⇒ 노드를 받는 짝을 둔다.
static bool ir_field_form(const low_cst_t *nd) {
    return nd && nd->kind == LOW_CST_FORM && nd->nkids >= 3 && is_atom(nd->kids[0]) &&
           veq(nd->kids[0]->tok.lex, "field") && is_atom(nd->kids[1]);
}
static const low_cst_t *ir_peel(const low_cst_t *nd) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    return nd;
}
// 실을 수 있는가 — **emit 하기 전에** 묻는다(실패한 뒤엔 스택이 이미 더럽다).
static bool ir_contract_loadable(ir_ctx_t *c, const low_cst_t *nd) {
    nd = ir_peel(nd);
    if (!nd) return false;
    if (is_atom(nd)) {
        proven_i64 n;
        if (ir_int_lit(nd->tok.lex, &n)) return true;
        bool f2; (void)ir_local_find(c, nd->tok.lex, &f2);
        return f2;
    }
    if (!ir_field_form(nd)) return false;
    bool f2; (void)ir_local_find(c, nd->kids[1]->tok.lex, &f2);
    if (!f2) return false;
    for (proven_size_t m = 2; m < nd->nkids; m++)
        if (!is_atom(nd->kids[m])) return false;
    return true;
}
static bool ir_contract_node(ir_ctx_t *c, const low_cst_t *nd, proven_u32 line) {
    nd = ir_peel(nd);
    if (!nd) return false;
    if (is_atom(nd)) return ir_contract_operand(c, nd->tok.lex, line);
    if (!ir_field_form(nd)) return false;
    bool f2; proven_size_t sl = ir_local_find(c, nd->kids[1]->tok.lex, &f2);
    if (!f2) return false;
    ir_emit(c, IRW_LOAD, (proven_i64)sl);
    for (proven_size_t m = 2; m < nd->nkids; m++) {
        if (!is_atom(nd->kids[m])) return false;
        proven_i64 ix;
        if (ir_int_lit(nd->kids[m]->tok.lex, &ix))
            { ir_emit(c, IRW_CONST, ix); ir_emit(c, IRW_INDEX, 0); }
        else
            ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, nd->kids[m]->tok.lex));
    }
    return true;
}
 low_irw_t ir_cmp_word(proven_u8str_view_t op) {
    return veq(op, "lt") ? IRW_LT : veq(op, "le") ? IRW_LE
         : veq(op, "gt") ? IRW_GT : veq(op, "ge") ? IRW_GE
         : veq(op, "eq") ? IRW_EQ : veq(op, "ne") ? IRW_NE : IRW_NOT;
}
// ★★ **명명 계약**(SPEC-002 §267: "contract = 명명 계약 · satisfies = 충족 확인").
//   `contract N do requires … end` 이 선언되고 op 이 `satisfies N .` 이라 적으면 —
//   그 계약은 **이 op 의 계약이다.** 지금까지는 **아무 데서도 강제되지 않았다**:
//   선언하고, 충족한다고 적고, **아무 일도 일어나지 않았다.** 그것이 곧 엔트로피다.
//   (그리고 진입 requires 는 구간 분석이 **사실로 심는다** — 강제하지 않으면 그 사실은
//    아무것도 뒷받침하지 않는다. 교훈 1 그대로다.)
static bool ir_names_trait(const low_parse_result_t *pr, proven_u8str_view_t w);
static void ir_req_emit(ir_ctx_t *c, const low_cst_t *const *k, proven_size_t kk) {
    // ★★★ **네 번째 복사본이었다.** 명명 계약(`satisfies N`)의 진입 검사도 **리터럴 우변과
    //   맨 지역만** 실었다 ⇒ 필드 경로(`s.w`)도 관계형(`le a b`)도 **조용히 무시**됐다.
    //   그런데 명명 계약은 **강제되라고** 만든 기능이다. 선언하고, 충족한다고 적고,
    //   **아무 일도 일어나지 않았다** — 정확히 이 언어가 없애려는 그 결함이다.
    //   ⇒ 하나의 낮춤기(`ir_contract_operand`)로 통일한다. 못 실으면 **시끄럽게** 거절한다.
    low_irw_t w = ir_cmp_word(k[kk]->tok.lex);
    if (w == IRW_NOT) return;
    if (!ir_contract_loadable(c, k[kk + 1]) || !ir_contract_loadable(c, k[kk + 2]) ||
        !ir_contract_node(c, k[kk + 1], k[kk + 1]->tok.line) ||
        !ir_contract_node(c, k[kk + 2], k[kk + 2]->tok.line)) {
        ir_fail(c, "E-REQ-UNSUP",
                "this named contract's `requires` names something the tool cannot load here "
                "(an integer literal, a parameter/local, or a field path like `s.w`). It used to be "
                "SKIPPED SILENTLY — and a named contract exists precisely to BE ENFORCED",
                k[kk + 1]->tok.line);
        return;
    }
    ir_emit(c, w, 0);
    ir_emit(c, IRW_ASSERT, 0);
}
// `contract N do … end .` 의 몸(없으면 NULL).
static const low_cst_t *ir_contract_block(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t q = 0; pr && q < pr->nforms; q++) {
        const low_cst_t *ct = pr->forms[q];
        if (ct->kind != LOW_CST_FORM || ct->nkids < 3 || !is_atom(ct->kids[0]) || !veq(ct->kids[0]->tok.lex, "contract") ||
            !is_atom(ct->kids[1]) || !proven_u8str_view_eq(ct->kids[1]->tok.lex, name)) continue;
        const low_cst_t *blk = ct->kids[ct->nkids - 1];
        if (blk->kind == LOW_CST_BLOCK) return blk;
    }
    return NULL;
}
// op 이 `satisfies N` 이라 적은 **명명 계약**의 requires 들을 이 op 의 진입 검사로 낸다.
 void ir_named_contracts(ir_ctx_t *c, const low_parse_result_t *pr, const low_cst_t *f) {
    for (proven_size_t i = 0; i + 1 < f->nkids; i++) {
        if (!is_atom(f->kids[i]) || f->kids[i]->tok.kw != LOW_KW_SATISFIES) continue;
        for (proven_size_t r = i + 1; r < f->nkids && is_atom(f->kids[r]) &&
             f->kids[r]->tok.kw == LOW_KW_NONE; r++) {
            proven_u8str_view_t want = f->kids[r]->tok.lex;
            for (proven_size_t q = 0; q < pr->nforms; q++) {
                const low_cst_t *ct = pr->forms[q];
                if (ct->kind != LOW_CST_FORM || ct->nkids < 3 || !is_atom(ct->kids[0])) continue;
                if (!veq(ct->kids[0]->tok.lex, "contract") || !is_atom(ct->kids[1])) continue;
                if (!proven_u8str_view_eq(ct->kids[1]->tok.lex, want)) continue;
                const low_cst_t *blk = ct->kids[ct->nkids - 1];
                if (blk->kind != LOW_CST_BLOCK) continue;
                for (proven_size_t s = 0; s < blk->nkids; s++) {
                    const low_cst_t *rq = blk->kids[s];
                    if (rq->kind != LOW_CST_FORM || rq->nkids < 2 || !is_atom(rq->kids[0])) continue;
                    if (!veq(rq->kids[0]->tok.lex, "requires")) continue;
                    proven_size_t x = ir_clause_expr(rq, 0);
                    if (x >= rq->nkids || (x > 1 && veq(rq->kids[x - 1]->tok.lex, "assume"))) continue;
                    if (is_atom(rq->kids[x]) && c->pr && ir_names_trait(c->pr, rq->kids[x]->tok.lex)) continue;
                    // ★ 명명 계약도 계약이다 — 모드가 지우면 같이 지운다(2026-11-08 · 정본 §6.4.7 (4)).
                    //   전에는 `release_fast` 에서도 이 검사만 남았다: op 에 적은 `requires` 는 지우고
                    //   `satisfies` 로 들인 같은 모양은 안 지웠다. 등급 낱말이 없으니 `static` 이다.
                    if (!ir_grade_kept(false)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    if (x == 1 && rq->nkids >= 4 && is_atom(rq->kids[1]) && ir_cmp_word(rq->kids[1]->tok.lex) != IRW_NOT &&
                        ir_contract_loadable(c, rq->kids[2]) && ir_contract_loadable(c, rq->kids[3]))
                        ir_req_emit(c, (const low_cst_t *const *)rq->kids, 1);
                    else ir_contract_general(c, rq->kids, x, ir_clause_end(rq, 0), 0, rq->kids[x]->tok.line);
                }
            }
        }
    }
}
// 이름 붙인 계약의 `ensures` 를 이 op 의 출구 검사 목록에 더한다. 부른 쪽에 넘기는 사실(`eret`)에는 넣지 않는다.
void ir_named_ensures(ir_ctx_t *c, const low_parse_result_t *pr, const low_cst_t *f) {
    for (proven_size_t i = 0; i + 1 < f->nkids; i++) {
        if (!is_atom(f->kids[i]) || f->kids[i]->tok.kw != LOW_KW_SATISFIES) continue;
        for (proven_size_t r = i + 1; r < f->nkids && is_atom(f->kids[r]) && f->kids[r]->tok.kw == LOW_KW_NONE; r++) {
            const low_cst_t *blk = ir_contract_block(pr, f->kids[r]->tok.lex);
            for (proven_size_t s = 0; blk && s < blk->nkids; s++) {
                const low_cst_t *cl = blk->kids[s];
                if (cl->kind != LOW_CST_FORM || cl->nkids < 2 || !is_atom(cl->kids[0]) || !veq(cl->kids[0]->tok.lex, "ensures")) continue;
                if (c->nens >= 8) {
                    ir_fail(c, "E-ENS-UNSUP", "an op carries at most 8 `ensures` clauses, counting those of its named contracts — join "
                            "some with `and` (refused rather than silently left unchecked)", cl->kids[0]->tok.line);
                    return;
                }
                proven_size_t k; low_irw_t w = IRW_NOT;
                if (ir_ensures_at(cl, 0, &k) && (w = ir_cmp_word(cl->kids[k]->tok.lex)) != IRW_NOT) {
                    proven_i64 nv = 0;
                    const bool lit = ir_int_lit(cl->kids[k + 2]->tok.lex, &nv);
                    c->ens[c->nens++] = (ir_ens_t){ .w = w, .n = lit ? nv : 0, .rhs = cl->kids[k + 2]->tok.lex, .is_lit = lit, .src = cl };
                } else
                    c->ens[c->nens++] = (ir_ens_t){ .w = IRW_NOT, .gen = true, .ws = ir_clause_expr(cl, 0), .we = ir_clause_end(cl, 0), .src = cl };
            }
        }
    }
}
// ── `static` 등급 (정본 §6.4) — **부르는 자리(`requires`) · 나가는 자리(`ensures`)에서 증명하지 못하면 번역이 실패한다.**
//   증명기는 구간 분석이다(low_iv.c). 여기서는 증명할 조건을 def 에 적어 두기만 한다. 증명기가 못 읽는 모양은 `*_other` 로
//   적는다 — 못 읽는 것은 증명하지 못한 것이다. 진입 · 출구의 실행 검사는 그대로 남는다.
static void ir_static_one(const low_parse_result_t *pr, const low_cst_t *f, proven_size_t i, const low_op_header_t *h, low_ir_def_t *d) {
    const bool req = veq(f->kids[i]->tok.lex, "requires");
    bool st = false, as = false;
    for (proven_size_t j = i + 1; j < f->nkids && is_atom(f->kids[j]); j++) {
        if (veq(f->kids[j]->tok.lex, "static")) st = true;
        else if (veq(f->kids[j]->tok.lex, "assume")) as = true;
        else if (!veq(f->kids[j]->tok.lex, "debug")) break;
    }
    if (!st || as) return;
    const proven_size_t s = ir_clause_expr(f, i), e = ir_clause_end(f, i);
    if (req && s < e && is_atom(f->kids[s]) && pr && ir_names_trait(pr, f->kids[s]->tok.lex)) return;   // 타입 경계는 타입 검사기의 일
    bool *other = req ? &d->sreq_other : &d->sens_other;
    proven_u8 *n = req ? &d->nsreq : &d->nsens;
    low_ir_stat_t x = { .p = -1, .q = -1 };
    if (e != s + 3 || !is_atom(f->kids[s]) || *n >= 4) { *other = true; return; }
    x.cmp = (proven_u16)ir_cmp_word(f->kids[s]->tok.lex);
    if (x.cmp == (proven_u16)IRW_NOT) { *other = true; return; }
    const low_cst_t *L = f->kids[s + 1], *R = f->kids[s + 2];
    while (L->kind == LOW_CST_GROUP && L->nkids == 1) L = L->kids[0];
    while (R->kind == LOW_CST_GROUP && R->nkids == 1) R = R->kids[0];
    if (req && L->kind == LOW_CST_FORM && L->nkids == 2 && is_atom(L->kids[0]) && veq(L->kids[0]->tok.lex, "len")) { x.len = true; L = L->kids[1]; }
    if (!is_atom(L) || !is_atom(R)) { *other = true; return; }
    if (req) { for (proven_size_t q = 0; q < h->np && q < 64; q++) if (proven_u8str_view_eq(h->p[q].name, L->tok.lex)) x.p = (proven_i16)q; }
    else if (veq(L->tok.lex, "ret")) x.p = 0;
    if (x.p < 0) { *other = true; return; }
    if (!ir_int_lit(R->tok.lex, &x.n)) {
        for (proven_size_t q = 0; req && q < h->np && q < 64; q++) if (proven_u8str_view_eq(h->p[q].name, R->tok.lex)) x.q = (proven_i16)q;
        if (x.q < 0) { *other = true; return; }
    }
    (req ? d->sreq : d->sens)[(*n)++] = x;
}
void ir_static_collect(const low_parse_result_t *pr, const low_cst_t *f, low_ir_def_t *d) {
    const low_op_header_t hh = low_op_header(f), *h = &hh;
    for (proven_size_t i = 2; i + 1 < f->nkids; i++) {
        if (!is_atom(f->kids[i])) continue;
        if (veq(f->kids[i]->tok.lex, "requires") || veq(f->kids[i]->tok.lex, "ensures")) ir_static_one(pr, f, i, h, d);
        if (f->kids[i]->tok.kw != LOW_KW_SATISFIES) continue;
        for (proven_size_t r = i + 1; r < f->nkids && is_atom(f->kids[r]) && f->kids[r]->tok.kw == LOW_KW_NONE; r++) {
            const low_cst_t *blk = ir_contract_block(pr, f->kids[r]->tok.lex);
            for (proven_size_t s = 0; blk && s < blk->nkids; s++) {
                const low_cst_t *cl = blk->kids[s];
                if (cl->kind == LOW_CST_FORM && cl->nkids >= 2 && is_atom(cl->kids[0]) &&
                    (veq(cl->kids[0]->tok.lex, "requires") || veq(cl->kids[0]->tok.lex, "ensures")))
                    ir_static_one(pr, cl, 0, h, d);
            }
        }
    }
}
static void ir_contract_diag(low_ir_t *ir, const low_ir_ins_t *in, const char *code, const char *msg) {
    low_diag_t hd = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = in->line, .col = 0 };
    if (in->fileid && (proven_size_t)in->fileid < ir->nfiles) hd.file = ir->files[in->fileid];
    (void)proven_array_push(&ir->diags, &hd);
    ir->ok = false;
}
void ir_static_check(low_ir_t *ir) {
    for (proven_size_t x = 0; x < ir->ndefs; x++) {
        low_ir_def_t *d = &ir->defs[x];
        if (!d->lowered) continue;
        bool ens_bad = d->sens_other;
        for (proven_size_t i = 0; i < d->ncode; i++) {
            const low_ir_ins_t *in = &d->code[i];
            if (d->nsens && ((in->st == IR_ST_BAD) || (in->st == IR_ST_RET && !d->iv_seen))) ens_bad = true;
            if (in->w != IRW_CALL || IR_CALL_IDX(in->a) >= ir->ndefs) continue;
            const low_ir_def_t *t = &ir->defs[IR_CALL_IDX(in->a)];
            if (!t->nsreq && !t->sreq_other) continue;
            if (t->sreq_other || !d->iv_seen || in->st == IR_ST_BAD)
                ir_contract_diag(ir, in, "E-CONTRACT-STATIC", "this call is not PROVEN to satisfy the callee's `requires static` — `static` means "
                                 "the translator proves it here or refuses the program (canon 6.4). Make the argument's range known (a literal, "
                                 "a `guard` before the call, your own `requires`), or drop `static` and keep the run-time check");
        }
        if (ens_bad && d->ncode)
            ir_contract_diag(ir, &d->code[0], "E-CONTRACT-STATIC", "an `ensures static` of this op is not PROVEN on every return — `static` means "
                             "the translator proves it or refuses the program (canon 6.4). Make the returned value's range known, or drop "
                             "`static` and keep the run-time check");
    }
}
// ★★★ **`add` 사슬은 진입에서 셀 수 있다** (2026-09-07 — 130 자리를 가른 결과).
//   `requires le (add (add slot_bits shard_bits) gen_bits) 64 .`(`lib/budget.low`)는 지금까지
//   **적혀 있고 강제되지 않았다**: 인자가 전부 상수면 부르는 자리의 상수 검사가 잡지만,
//   실행 시각 값으로 들어오면 아무도 안 막았다. 그런데 이 모양은 **셀 수 있다** —
//   피연산자가 지역이거나 리터럴이고, 연산이 덧셈뿐이면 진입에서 그대로 계산하면 된다.
//   ★ 넘침은 **트랩 덧셈**이 잡는다(`IR_TY_KNOWN|64`) — 계약을 세느라 조용히 감싸지 않는다.
//   ☞ *«못 세운다» 와 «안 세웠다» 는 다르다. 가른 뒤에야 그 둘이 갈린다.*
// ★ **먼저 묻고, 그 다음에 낸다.** IR 낱말은 되돌릴 수 없으므로 «실을 수 있나» 를 순수하게
//   판정하는 짝이 필요하다 — 반쯤 낸 채로 실패하면 그 op 의 진입 코드가 망가진다.
static bool ir_addchain_ok(ir_ctx_t *c, const low_cst_t *n, int depth) {
    if (!n || depth > 4) return false;
    while (n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
    if (is_atom(n)) {
        proven_i64 lit; bool fs;
        if (ir_int_lit(n->tok.lex, &lit)) return true;
        (void)ir_local_find(c, n->tok.lex, &fs);
        return fs;
    }
    if (n->kind == LOW_CST_FORM && n->nkids == 3 && is_atom(n->kids[0]) &&
        veq(n->kids[0]->tok.lex, "add"))
        return ir_addchain_ok(c, n->kids[1], depth + 1) && ir_addchain_ok(c, n->kids[2], depth + 1);
    return false;
}

static bool ir_contract_addchain(ir_ctx_t *c, const low_cst_t *n, proven_u32 line, int depth) {
    if (!n || depth > 4) return false;
    while (n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
    if (is_atom(n)) return ir_contract_operand(c, n->tok.lex, line);
    if (n->kind == LOW_CST_FORM && n->nkids == 3 && is_atom(n->kids[0]) &&
        veq(n->kids[0]->tok.lex, "add")) {
        if (!ir_contract_addchain(c, n->kids[1], line, depth + 1)) return false;
        if (!ir_contract_addchain(c, n->kids[2], line, depth + 1)) return false;
        ir_emit(c, IRW_ADD, (proven_i64)IR_TY_KNOWN | IR_ENTRY_CHECK | 64);   // 넘치면 트랩한다
        return true;
    }
    return false;
}

// ★ 술어 낱말이 **트레이트 이름**인가 — `requires <트레이트> <타입>` 은 비교가 아니라
//   **경계**이고, 타입/트레이트 검사기가 부르는 자리에서 정적으로 강제한다.
//   자격 이름(`allocs.byte_allocator`)으로도 적히므로 **점 뒤만** 떼어 견준다.
static bool ir_names_trait(const low_parse_result_t *pr, proven_u8str_view_t w) {
    proven_u8str_view_t tail = w;
    for (proven_size_t i = 0; i < w.size; i++)
        if (w.ptr[i] == (proven_u8)'.') { tail.ptr = w.ptr + i + 1; tail.size = w.size - i - 1; }
    for (proven_size_t q = 0; q < pr->nforms; q++) {
        const low_cst_t *ct = pr->forms[q];
        if (ct->kind != LOW_CST_FORM || ct->nkids < 2 || !is_atom(ct->kids[0]) ||
            !is_atom(ct->kids[1])) continue;
        if (ct->kids[0]->tok.kw != LOW_KW_TRAIT) continue;
        if (proven_u8str_view_eq(ct->kids[1]->tok.lex, tail)) return true;
    }
    return false;
}

// ── RFC-0187 M2 — **보통 식 계약** ────────────────────────────────────────────────
//   정해진 모양(비교 · `len` · 덧셈 사슬 …)에 안 맞는 절은 보통 식 하강으로 보내고 `IRW_ASSERT` 를 붙인다. 정해진 모양은
//   위의 길 그대로다(명령 · 증명서 · 생성 C 가 바뀌지 않는다). 여기서 낸 명령은 `gct` 를 달고, 분석은 그 검사를 지우지 않고
//   그 절을 사실로 심지도 않는다(`iv_apply_requires` 는 정해진 모양만 읽는다).
proven_size_t ir_clause_end(const low_cst_t *f, proven_size_t i) {
    proven_size_t e = i + 1;
    while (e < f->nkids && f->kids[e]->kind != LOW_CST_BLOCK &&
           !(is_atom(f->kids[e]) && is_clause_word(f->kids[e]->tok.lex))) e++;
    return e;
}
proven_size_t ir_clause_expr(const low_cst_t *f, proven_size_t i) {   // 절 낱말·등급 낱말 뒤 — 식이 시작하는 자리
    proven_size_t j = i + 1;
    while (j < f->nkids && is_atom(f->kids[j]) &&
           (veq(f->kids[j]->tok.lex, "static") || veq(f->kids[j]->tok.lex, "debug") ||
            veq(f->kids[j]->tok.lex, "assume"))) j++;
    return j;
}
// 계약이 쓸 수 있는 낱말: 값을 읽고 셈하는 것과 `fn` 부름뿐이다. 쓰기 · 할당 · 권한 · 입출력은 없다(부름의 상대가 `fn` 인지는
//   모든 op 를 내린 뒤에 본다 — `ir_contract_calls`).
static bool ir_contract_word_ok(const low_ir_ins_t *in, proven_size_t first_hidden) {
    switch (in->w) {
        case IRW_CONST: case IRW_FCONST: case IRW_LOAD: case IRW_DROP: case IRW_STR:
        case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_MOD: case IRW_NEG: case IRW_UNM: case IRW_BINM:
        case IRW_AND: case IRW_OR: case IRW_NOT: case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        case IRW_BR: case IRW_BRZ: case IRW_SWITCH: case IRW_CALL: case IRW_SELECT: case IRW_CAST: case IRW_BITCAST:
        case IRW_LEN: case IRW_INDEX: case IRW_SUBSLICE: case IRW_FIELD: case IRW_DEREF: case IRW_REF: case IRW_VIEW:
        case IRW_TRYVIEW: case IRW_ISSOME: case IRW_SOMEVAL: case IRW_ISOK: case IRW_ISERR: case IRW_OKVAL: case IRW_ERRVAL:
        case IRW_ELSE_NONE: case IRW_ELSE_ERR: case IRW_HASVAL: case IRW_SAMESL:
        case IRW_WRAP_OK: case IRW_WRAP_SOME: case IRW_WRAP_NONE: case IRW_WRAP_ERR:
        case IRW_CONTAINS: case IRW_BEMPTY: case IRW_BSUBSET: case IRW_BUNION: case IRW_BINTER: case IRW_BDIFF:
        case IRW_BCOMPL: case IRW_COUNT:
        case IRW_BAND: case IRW_BOR: case IRW_BXOR: case IRW_BNOT: case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
        case IRW_ROTL: case IRW_ROTR: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ: case IRW_BSWAP: case IRW_MULHI:
            return true;
        case IRW_STORE: return (proven_size_t)in->a >= first_hidden;   // 식이 스스로 만든 숨은 지역(`and`·`or`)
        default: return false;
    }
}
// 모든 op 를 내린 뒤 — 계약 식의 부름은 순수한 `fn` 만이고, 부른 것을 따라가 **자기 자신에게 돌아오면** 안 된다(그 계약을 셈하려면
//   그 계약을 또 셈한다). `fn` 의 계약도 그 `fn` 의 코드 안에 있으므로 부름만 따라가면 계약끼리의 고리도 같이 걸린다.
static bool ir_calls_back(const low_ir_t *ir, proven_size_t from, proven_size_t target, proven_size_t *todo, bool *seen) {
    memset(seen, 0, ir->ndefs * sizeof *seen);
    proven_size_t n = 0;
    todo[n++] = from; seen[from] = true;
    while (n) {
        const proven_size_t x = todo[--n];
        if (x == target) return true;
        const low_ir_def_t *d = &ir->defs[x];
        for (proven_size_t i = 0; i < d->ncode; i++) {
            if (d->code[i].w != IRW_CALL) continue;
            const proven_size_t t = IR_CALL_IDX(d->code[i].a);
            if (t < ir->ndefs && !seen[t]) { seen[t] = true; todo[n++] = t; }
        }
    }
    return false;
}
void ir_contract_calls(low_ir_t *ir) {
    proven_size_t *todo = NULL; bool *seen = NULL;
    for (proven_size_t x = 0; x < ir->ndefs; x++) {
        const low_ir_def_t *d = &ir->defs[x];
        for (proven_size_t i = 0; i < d->ncode; i++) {
            const low_ir_ins_t *in = &d->code[i];
            if (!in->gct || in->w != IRW_CALL) continue;
            const proven_size_t t = IR_CALL_IDX(in->a);
            if (t >= ir->ndefs) continue;
            if (!ir->defs[t].is_calc || ir->defs[t].is_extern || (in->a & IR_CALL_TRY)) {
                ir_contract_diag(ir, in, "E-CONTRACT-EXPR", "a contract calls only a pure `fn` written in Lowent — not a `proc`, "
                                 "an `extern` or a `send`: checking a contract must change nothing");
                continue;
            }
            if (!todo) {
                todo = (proven_size_t *)low_alloc(ir->ndefs * sizeof *todo);
                seen = (bool *)low_alloc(ir->ndefs * sizeof *seen);
                if (!todo || !seen) { ir_contract_diag(ir, in, "E-CONTRACT-CYCLE", "out of memory while looking for contracts that call each other — refused, not skipped"); break; }
            }
            if (ir_calls_back(ir, t, x, todo, seen))
                ir_contract_diag(ir, in, "E-CONTRACT-CYCLE", "this contract calls a `fn` that calls back into this op — checking the "
                                 "contract would check the contract again, forever. Say the condition without that call");
        }
    }
    low_free(todo); low_free(seen);
}

// `k[s..e)` 를 계약 식으로 내리고 검사를 붙인다. `kind` 는 ASSERT 의 a(0 진입 · 1 출구).
void ir_contract_general(ir_ctx_t *c, low_cst_t *const *k, proven_size_t s, proven_size_t e, proven_i64 kind, proven_u32 line) {
    if (c->failed) return;
    if (s >= e) { ir_fail(c, "E-CONTRACT-EXPR", "this contract clause has no expression", line); return; }
    c->contract_line = line;
    const proven_size_t from = c->code.len, hidden = c->nlocals;
    c->gct = true;
    if (is_atom(k[s]) && k[s]->tok.kw == LOW_KW_EXPR) ir_run(c, k, s, e - s);
    else {
        proven_size_t pos = s;
        ir_value(c, k, &pos, e);
        if (!c->failed && pos != e)
            ir_fail(c, "E-CONTRACT-EXPR", "this contract clause has words left over after its expression — a clause is ONE "
                    "expression that answers `bool`", line);
    }
    bool calls = false;
    for (proven_size_t i = from; !c->failed && i < c->code.len; i++) {
        low_ir_ins_t *in = ir_at(c, i);
        if (!in->line) in->line = line;   // 진단과 멈춤이 절의 줄을 말하게
        if (in->w == IRW_CALL) calls = true;
        if (!ir_contract_word_ok(in, hidden))
            ir_fail(c, "E-CONTRACT-EXPR", "a contract only READS and computes: primitive operations and calls of a pure `fn`. "
                    "This one writes, allocates, uses a capability, starts a task or leaves early (`try`) — do that in the "
                    "body and check its answer", line);
    }
    if (!c->failed) ir_emit(c, IRW_ASSERT, kind);
    c->gct = false;
    if (calls && c->ctcall_out) (*c->ctcall_out)++;
}

 void ir_contract_entry(ir_ctx_t *c, const low_cst_t *f) {
    // ★★★★★ **`range` 매개변수도 진입에서 선다** (결함 노트 #10, 2026-09-16).
    //
    //   `input p (range u8 0 100) .` 을 `pct 200` 으로 불러도, `pct x`(증명 없는 u8)로 불러도
    //   `--check` 는 통과했고 **실행도 200 을 그대로 돌려줬다.** 그런데 구간 분석은 그 범위를
    //   **사실로 심는다** — 아무도 지키지 않는 것을 사실로 쓰는 것이 정본 교훈 1 이 말하는
    //   바로 그 자리다(경계 검사가 그 «사실» 위에서 지워진다). 폭이 다른 경우는 `E-TYPE-WIDTH`
    //   가 정적으로 잡지만, **폭이 같은 값**(u8 → range u8 0 100)은 아무 층도 보지 않았다.
    //   ⇒ `requires ge p <lo> . requires le p <hi> .` 를 적은 것과 **같은 검사**를 진입에서 낸다.
    {
        low_op_header_t oh = low_op_header(f);
        for (proven_size_t pi = 0; pi < oh.np; pi++) {
            const low_cst_t *tn = (oh.p[pi].core < f->nkids) ? f->kids[oh.p[pi].core] : NULL;
            low_cst_t *const *tk = NULL; proven_size_t tn_n = 0;
            if (tn && tn->kind == LOW_CST_GROUP && tn->nkids == 1 &&
                tn->kids[0]->kind == LOW_CST_FORM) { tk = tn->kids[0]->kids; tn_n = tn->kids[0]->nkids; }
            else { tk = &f->kids[oh.p[pi].core];
                   tn_n = (oh.p[pi].te > oh.p[pi].core) ? oh.p[pi].te - oh.p[pi].core : 0; }
            proven_i64 lo = 0, hi = 0; bool got = false;
            for (proven_size_t w = 0; w + 2 < tn_n; w++) {
                if (!is_atom(tk[w]) || !veq(tk[w]->tok.lex, "range")) continue;
                // `range <lo> <hi>` 또는 `range <바탕타입> <lo> <hi>` — 뒤의 정수 둘이 경계다.
                proven_i64 a, b;
                if (is_atom(tk[w + 1]) && is_atom(tk[w + 2]) &&
                    ir_int_lit(tk[w + 1]->tok.lex, &a) && ir_int_lit(tk[w + 2]->tok.lex, &b)) { lo = a; hi = b; got = true; }
                else if (w + 3 < tn_n && is_atom(tk[w + 2]) && is_atom(tk[w + 3]) &&
                         ir_int_lit(tk[w + 2]->tok.lex, &a) && ir_int_lit(tk[w + 3]->tok.lex, &b)) { lo = a; hi = b; got = true; }
                break;
            }
            if (!got || hi < lo) continue;
            if (!ir_contract_operand(c, oh.p[pi].name, f->line)) continue;
            ir_emit(c, IRW_CONST, lo); ir_emit(c, IRW_GE, 0); ir_emit(c, IRW_ASSERT, 0);
            if (!ir_contract_operand(c, oh.p[pi].name, f->line)) continue;
            ir_emit(c, IRW_CONST, hi); ir_emit(c, IRW_LE, 0); ir_emit(c, IRW_ASSERT, 0);
        }
    }
    for (proven_size_t i = 0; i + 1 < f->nkids; i++) {
        proven_size_t k; bool is_assume, is_debug;
        if (!ir_requires_at(f, i, &k, &is_assume, &is_debug)) {
            // 낱말 하나짜리 절(`requires ok. .`)은 모양 판정에 안 들어온다 — 전에는 말없이 사라졌다.
            if (!is_atom(f->kids[i]) || !veq(f->kids[i]->tok.lex, "requires")) continue;
            const proven_size_t s = ir_clause_expr(f, i), e = ir_clause_end(f, i);
            if (s >= e || is_assume) continue;
            if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
            ir_contract_general(c, f->kids, s, e, 0, f->kids[i]->tok.line);
            continue;
        }
        if (is_assume) continue;                     // assume = 검사 없음(선언 전용)
        // ★★★ **트레이트 경계는 이 자리의 일이 아니다** (2026-09-07 — 130 자리를 가르다 드러남).
        //   `requires allocs.byte_allocator a .` 는 비교가 아니라 **경계**이고,
        //   타입/트레이트 검사기가 부르는 자리에서 **정적으로** 강제한다. 그것을
        //   «강제되지 않는다» 고 경고하면 멀쩡한 계약을 고발하는 것이다 — 첫 판이 그랬고,
        //   코퍼스 130 중 **101** 이 이 부류였다(그리고 단형화가 인스턴스마다 복제했다).
        //   ☞ *경고를 새로 낼 때는 «이미 다른 층이 지키는 것» 을 먼저 빼야 한다.*
        if (c->pr && ir_names_trait(c->pr, f->kids[k]->tok.lex)) continue;
        // ★★★ **`requires ge (len s) (mul p q) .` 의 검사를 실제로 낸다** (2026-07-30).
        //   이 모양은 여기서 조용히 건너뛰어졌다 — 즉 **계약이 문서였고 검사는 없었다.**
        //   그 상태에서 행우선 규칙이 그 계약을 **믿기 시작하면** 곧 메모리 안전 구멍이다:
        //   실제로 VM 의 자기검사(`E-VM-ANALYSIS`)가 그것을 잡아냈다 — 계약을 어긴 호출에서
        //   제거된 경계 검사가 범위 밖을 읽었다. **믿을 것은 검사되는 것뿐이다.**
        //   ⇒ 여기서 `len s` 와 `p*q` 를 실제로 계산해 비교하고 ASSERT 를 낸다.
        if (!is_atom(f->kids[k + 1]) || !is_atom(f->kids[k + 2])) {
            const low_cst_t *L = f->kids[k + 1], *R = f->kids[k + 2];
            while (L && L->kind == LOW_CST_GROUP && L->nkids == 1) L = L->kids[0];
            while (R && R->kind == LOW_CST_GROUP && R->nkids == 1) R = R->kids[0];
            proven_u8str_view_t opw = f->kids[k]->tok.lex;
            // ★ **`field` 폼이 낀 비교는 여기서 곧장 선다** — 아래 특수 모양들은
            //   `len`·`mul` 을 위한 것이라 `field` 는 어디에도 안 맞아 조용히 빠졌다.
            {
                low_irw_t cw = ir_cmp_word(opw);
                if (cw != IRW_NOT && (ir_field_form(ir_peel(L)) || ir_field_form(ir_peel(R))) &&
                    ir_contract_loadable(c, L) && ir_contract_loadable(c, R)) {
                    if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    (void)ir_contract_node(c, L, f->kids[k]->tok.line);
                    (void)ir_contract_node(c, R, f->kids[k]->tok.line);
                    ir_emit(c, cw, 0);
                    ir_emit(c, IRW_ASSERT, 0);   // 진입 계약 — 절대 제거하지 않는다
                    continue;
                }
            }
            bool len_form_l = L && L->kind == LOW_CST_FORM && L->nkids == 2 &&
                              is_atom(L->kids[0]) && veq(L->kids[0]->tok.lex, "len") && is_atom(L->kids[1]);
            bool len_lhs = veq(opw, "ge") && len_form_l;
            // ★★★★★ **길이끼리 견주는 절도 세운다** (2026-09-10, RFC-0111 §8-17 · WO-0194).
            //   `requires le (len b) (len prev) .` 는 **사람이 실제로 적는 모양**이다 — 두 배열을
            //   나란히 쓰는 코드(편집 거리의 두 줄, 복사, 병합)가 전부 이렇게 말한다. 그런데
            //   진입 검사가 이 모양을 못 세워 **조용히 버려졌다**(`W-CONTRACT-IGNORED` 갈래 B).
            //   그래서 RFC-0111 §8-15 의 찌르기는 같은 사실을 **리터럴 1500/1501 로 박아야** 했고,
            //   그 판은 픽스처 크기에 매여 실을 수가 없었다.
            //   ☞ *사람이 적는 모양을 도구가 못 받으면, 사람은 도구가 받는 모양으로 거짓말을
            //     적게 된다 — 그리고 그 거짓말은 크기가 바뀌는 날 깨진다.*
            //   ★ 값은 비교 하나다: 양쪽 길이를 밀고 견준다. 순서가 뜻이다(좌, 우).
            {
                bool len_form_r = R && R->kind == LOW_CST_FORM && R->nkids == 2 &&
                                  is_atom(R->kids[0]) && veq(R->kids[0]->tok.lex, "len") &&
                                  is_atom(R->kids[1]);
                low_irw_t cw2 = ir_cmp_word(opw);
                if (len_form_l && len_form_r && cw2 != IRW_NOT) {
                    if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    bool f1, f2;
                    proven_size_t s1 = ir_local_find(c, L->kids[1]->tok.lex, &f1);
                    proven_size_t s2 = ir_local_find(c, R->kids[1]->tok.lex, &f2);
                    if (f1 && f2) {
                        ir_emit(c, IRW_LOAD, (proven_i64)s1);
                        ir_emit(c, IRW_LEN, 0);
                        ir_emit(c, IRW_LOAD, (proven_i64)s2);
                        ir_emit(c, IRW_LEN, 0);
                        ir_emit(c, cw2, 0);
                        ir_emit(c, IRW_ASSERT, 0);   // 진입 계약 — 절대 제거하지 않는다
                        continue;
                    }
                }
            }
            // ★★★★★★ **길이의 상계도 검사한다** (2026-09-05, 교훈 1).
            //
            //   여기 있던 규칙들은 길이의 **하계**만 냈다(`ge (len s) N` · `gt (len s) i` ·
            //   `lt i (len s)`). 그런데 구간 분석은 **상계도 사실로 심는다**
            //   (`iv_apply_len_requires`: `lt`/`le` 는 `v->hi` 를 좁히고 `wide = 0` 까지 켠다 —
            //   *"이 상계는 진짜다"*). 그래서 이런 프로그램이 있었다:
            //
            //       fn f input s slice u8 . requires le (len s) 4 . output u8 . do
            //         let n be u8 cast u8 (len s) . .  return mul n 60 .   rem 4*60=240 ≤ 255
            //
            //   분석이 «길이 ≤ 4» 를 믿고 u8 넘침 검사를 지웠는데 **아무도 그 계약을 강제하지
            //   않았다** ⇒ 5 칸짜리를 넣으면 VM 은 `E-VM-ANALYSIS`(자기 분석이 틀렸다고 신고),
            //   **네이티브는 `u8` 자리에 300 을 조용히 냈다.**
            //   ☞ *믿는 코드와 강제하지 않는 코드가 만나면, 심은 사실은 아무것도 뒷받침하지
            //     않고 지운 검사는 되돌아오지 않는다*(PRINCIPLES.md §0 교훈 1).
            //   ⇒ 하계와 **같은 자리에서** 상계도 낸다. 값은 길이 비교 하나다.
            //   (발견: `check-contract-enforced` 를 지은 첫 실행 ·
            //    `docs/known-defects/len-upper-bound-unenforced.md`)
            {
                low_irw_t lw = IRW_NOT;
                const low_cst_t *lenf = NULL, *other = NULL;
                bool len_first = true;
                if (len_form_l && R && is_atom(R) &&
                    (veq(opw, "lt") || veq(opw, "le"))) {           // len s < N · len s ≤ N
                    lenf = L; other = R; len_first = true;
                    lw = veq(opw, "lt") ? IRW_LT : IRW_LE;
                } else if (R && R->kind == LOW_CST_FORM && R->nkids == 2 && is_atom(R->kids[0]) &&
                           veq(R->kids[0]->tok.lex, "len") && is_atom(R->kids[1]) && L && is_atom(L) &&
                           (veq(opw, "gt") || veq(opw, "ge"))) {    // N > len s · N ≥ len s
                    lenf = R; other = L; len_first = false;
                    lw = veq(opw, "gt") ? IRW_GT : IRW_GE;
                }
                if (lw != IRW_NOT) {
                    if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    bool fs; proven_size_t s = ir_local_find(c, lenf->kids[1]->tok.lex, &fs);
                    if (fs) {
                        // 순서가 뜻이다 — 비교는 (좌, 우) 를 이 순서로 먹는다.
                        if (len_first) {
                            ir_emit(c, IRW_LOAD, (proven_i64)s);
                            ir_emit(c, IRW_LEN, 0);
                        }
                        if (!ir_contract_operand(c, other->tok.lex, other->tok.line)) {
                            ir_fail(c, "E-REQ-UNSUP", "this length contract names something the tool "
                                    "cannot load here (a parameter/local or an integer literal)",
                                    f->kids[k]->tok.line);
                            continue;
                        }
                        if (!len_first) {
                            ir_emit(c, IRW_LOAD, (proven_i64)s);
                            ir_emit(c, IRW_LEN, 0);
                        }
                        ir_emit(c, lw, 0);
                        ir_emit(c, IRW_ASSERT, 0);   // 진입 계약 — 절대 제거하지 않는다
                        continue;
                    }
                }
            }
            // ★★★★★ **`requires lt i (len s) .` 를 진입에서 검사한다** (RFC-0093, 2026-08-10).
            //   이 검사가 **먼저** 있어야 같은 모양을 사실로 심을 수 있다(iv_apply_rel_requires).
            //   순서를 뒤집어 봤기에 안다: 사실만 심고 검사를 안 뒀더니 **네이티브가 범위 밖을
            //   조용히 읽고 0 을 돌려줬다**(VM 은 E-VM-ANALYSIS 로 자기를 고발했다).
            //   위 주석이 이미 같은 말을 하고 있다 — **믿을 것은 검사되는 것뿐이다.**
            //   ☞ 거울 `gt (len s) i` 도 같은 사실이므로 같이 받는다.
            {
                // ★★ **`le` 도 같은 사실이다** (2026-09-07 — 130 자리를 가르다 나온 둘).
                //   `requires le hi (len a) .` 는 «hi 는 길이를 넘지 않는다» 이고, `lt` 와 **같은
                //   기제**로 선다(비교 낱말 하나만 다르다). 그런데 여기가 `lt`/`gt` 만 받아서
                //   그 절은 **적혀 있고 강제되지 않았다**(vm_chainbound · vm_relchain).
                //   ☞ *한 기제가 두 비교를 다 다룰 수 있으면, 하나만 받는 것은 규율이 아니라 구멍이다.*
                const low_cst_t *nm = NULL, *ln = NULL;
                low_irw_t nw = IRW_LT;
                if (veq(opw, "lt") && is_atom(L) && R && R->kind == LOW_CST_FORM) { nm = L; ln = R; nw = IRW_LT; }
                else if (veq(opw, "le") && is_atom(L) && R && R->kind == LOW_CST_FORM) { nm = L; ln = R; nw = IRW_LE; }
                else if (veq(opw, "gt") && is_atom(R) && L && L->kind == LOW_CST_FORM) { nm = R; ln = L; nw = IRW_LT; }
                else if (veq(opw, "ge") && is_atom(R) && L && L->kind == LOW_CST_FORM) { nm = R; ln = L; nw = IRW_LE; }
                if (nm && ln && ln->nkids == 2 && is_atom(ln->kids[0]) &&
                    veq(ln->kids[0]->tok.lex, "len") && is_atom(ln->kids[1])) {
                    if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    bool fs; proven_size_t s = ir_local_find(c, ln->kids[1]->tok.lex, &fs);
                    if (fs) {
                        // 순서가 뜻이다: LT 는 (좌, 우) 를 이 순서로 먹는다 — i < len s.
                        if (!ir_contract_operand(c, nm->tok.lex, nm->tok.line)) {
                            ir_fail(c, "E-REQ-UNSUP", "this `requires lt i (len s)` names something "
                                    "the tool cannot load here", f->kids[k]->tok.line);
                            continue;
                        }
                        ir_emit(c, IRW_LOAD, (proven_i64)s);
                        ir_emit(c, IRW_LEN, 0);
                        ir_emit(c, nw, 0);
                        ir_emit(c, IRW_ASSERT, 0);    // 진입 계약 — 절대 제거하지 않는다
                        continue;
                    }
                }
            }
            // ★★★ **`requires eq (len s) N .` 도 진입에서 세운다** (2026-09-14). 전엔 `ge` 만 받아서
            //   `eq`·`le`·`lt`·`gt`·`ne` 를 적은 절이 **`W-CONTRACT-IGNORED` 로 버려졌다** — 고정 길이 입력
            //   (`array n t`, 정본 §6.2.6)의 «길이는 타입의 일부» 가 바로 이 절로 선다. 거울(`eq N (len s)`)도 받는다.
            {
                low_irw_t cw3 = ir_cmp_word(opw);
                bool len_form_r3 = R && R->kind == LOW_CST_FORM && R->nkids == 2 && is_atom(R->kids[0]) &&
                                   veq(R->kids[0]->tok.lex, "len") && is_atom(R->kids[1]);
                const low_cst_t *LF = NULL, *AT = NULL;
                if (!veq(opw, "ge") && len_form_l && R && is_atom(R)) { LF = L; AT = R; }
                else if ((veq(opw, "eq") || veq(opw, "ne")) && len_form_r3 && L && is_atom(L)) { LF = R; AT = L; }
                if (LF && cw3 != IRW_NOT) {
                    if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    bool fs; proven_size_t s = ir_local_find(c, LF->kids[1]->tok.lex, &fs);
                    if (fs) {
                        ir_emit(c, IRW_LOAD, (proven_i64)s);
                        ir_emit(c, IRW_LEN, 0);                            // 좌: len s
                        if (!ir_contract_operand(c, AT->tok.lex, AT->tok.line)) {
                            ir_fail(c, "E-REQ-UNSUP", "this `requires <cmp> (len s) X` names something the "
                                    "tool cannot load here", f->kids[k]->tok.line);
                            continue;
                        }
                        ir_emit(c, cw3, 0);
                        ir_emit(c, IRW_ASSERT, 0);      // 진입 계약 — 절대 제거하지 않는다
                        continue;
                    }
                }
            }
            // ★ **용량 형태**: `requires ge (len s) cap` — 곱이 아니라 지역 하나다.
            //   lru·sched 같은 코드가 정확히 이 모양이다(`j < cap` 로 도는 루프).
            if (len_lhs && R && is_atom(R)) {
                if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                bool fs; proven_size_t s = ir_local_find(c, L->kids[1]->tok.lex, &fs);
                if (fs) {
                    ir_emit(c, IRW_LOAD, (proven_i64)s);
                    ir_emit(c, IRW_LEN, 0);                            // 좌: len s
                    if (!ir_contract_operand(c, R->tok.lex, R->tok.line)) {
                        ir_fail(c, "E-REQ-UNSUP", "this `requires ge (len s) X` names something the "
                                "tool cannot load here", f->kids[k]->tok.line);
                        continue;
                    }
                    ir_emit(c, IRW_GE, 0);
                    ir_emit(c, IRW_ASSERT, 0);      // 진입 계약 — 절대 제거하지 않는다
                    continue;
                }
            }
            {
                const low_cst_t *lf_m = NULL, *mf_m = NULL;
                low_irw_t cmp_m = IRW_GE;
                if ((veq(opw, "ge") || veq(opw, "eq")) && len_form_l && R && R->kind == LOW_CST_FORM &&
                    R->nkids == 3 && is_atom(R->kids[0]) && veq(R->kids[0]->tok.lex, "mul") &&
                    is_atom(R->kids[1]) && is_atom(R->kids[2])) {
                    lf_m = L; mf_m = R; cmp_m = veq(opw, "eq") ? IRW_EQ : IRW_GE;
                } else if (veq(opw, "eq") && L && L->kind == LOW_CST_FORM && L->nkids == 3 &&
                           is_atom(L->kids[0]) && veq(L->kids[0]->tok.lex, "mul") &&
                           is_atom(L->kids[1]) && is_atom(L->kids[2]) &&
                           R && R->kind == LOW_CST_FORM && R->nkids == 2 &&
                           is_atom(R->kids[0]) && veq(R->kids[0]->tok.lex, "len") && is_atom(R->kids[1])) {
                    lf_m = R; mf_m = L; cmp_m = IRW_EQ;
                }
                if (lf_m && mf_m) {
                    if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    bool fs; proven_size_t s = ir_local_find(c, lf_m->kids[1]->tok.lex, &fs);
                    if (fs) {
                        // ★ 순서가 뜻이다: `ge`/`eq` 는 (좌, 우) 를 이 순서로 먹는다.
                        ir_emit(c, IRW_LOAD, (proven_i64)s);
                        ir_emit(c, IRW_LEN, 0);                              // 좌: len s
                        if (!ir_contract_operand(c, mf_m->kids[1]->tok.lex, mf_m->kids[1]->tok.line) ||
                            !ir_contract_operand(c, mf_m->kids[2]->tok.lex, mf_m->kids[2]->tok.line)) {
                            ir_fail(c, "E-REQ-UNSUP", "this `requires <cmp> (len s) (mul p q)` names "
                                    "something the tool cannot load here", f->kids[k]->tok.line);
                            continue;
                        }
                        ir_emit(c, IRW_MUL, (proven_i64)IR_TY_KNOWN | IR_ENTRY_CHECK | 64);   // 우: p*q — **트랩 곱**이다
                        ir_emit(c, cmp_m, 0);          // len s >= p*q 또는 len s == p*q
                        ir_emit(c, IRW_ASSERT, 0);     // 진입 계약 — 절대 제거하지 않는다
                        continue;
                    }
                    ir_fail(c, "E-REQ-UNSUP", "this `requires <cmp> (len s) (mul p q)` names something the "
                            "tool cannot load here (v1: a parameter/local for s, p, q)",
                            f->kids[k]->tok.line);
                    continue;
                }
            }
            // ★ **덧셈 사슬 비교** — `cmp (add …) <이름|리터럴>` 과 그 거울. 셀 수 있으면 센다.
            {
                low_irw_t cw = ir_cmp_word(opw);
                bool l_add = L && L->kind == LOW_CST_FORM && L->nkids == 3 && is_atom(L->kids[0]) &&
                             veq(L->kids[0]->tok.lex, "add");
                bool r_add = R && R->kind == LOW_CST_FORM && R->nkids == 3 && is_atom(R->kids[0]) &&
                             veq(R->kids[0]->tok.lex, "add");
                if (cw != IRW_NOT && (l_add || r_add) &&
                    ir_addchain_ok(c, L, 0) && ir_addchain_ok(c, R, 0)) {
                    if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
                    (void)ir_contract_addchain(c, L, f->kids[k]->tok.line, 0);
                    (void)ir_contract_addchain(c, R, f->kids[k]->tok.line, 0);
                    ir_emit(c, cw, 0);
                    ir_emit(c, IRW_ASSERT, 0);       // 진입 계약 — 절대 제거하지 않는다
                    continue;
                }
            }
            // ★ **그 밖의 모양** — 보통 식으로 내린다(RFC-0187 M2). 전에는 진입 검사 없이 `W-CONTRACT-IGNORED` 만 냈다.
            if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
            ir_contract_general(c, f->kids, k, ir_clause_end(f, i), 0, f->kids[k]->tok.line);
            continue;
        }
        // ★★★ **처리표** — 모드가 이 등급을 지우면, **지웠다고 센다**(조용히 지우지 않는다).
        if (!ir_grade_kept(is_debug)) { g_bdropped++; if (c->dropped_out) (*c->dropped_out)++; continue; }
        proven_u8str_view_t op = f->kids[k]->tok.lex;
        // ★★★ **배열 내용 술어** — `requires elem_lt s N`(모든 원소 < N). 진입에서 슬라이스를
        //   훑어 검사한다(ELEMCK). 분석은 이걸로 원소 구간을 심는다(iv_apply_requires 참조).
        {
            proven_i64 ecmp = veq(op, "elem_lt") ? 0 : veq(op, "elem_le") ? 1
                            : veq(op, "elem_gt") ? 2 : veq(op, "elem_ge") ? 3 : -1;
            if (ecmp >= 0) {
                if (!ir_contract_operand(c, f->kids[k + 1]->tok.lex, f->kids[k + 1]->tok.line) ||
                    !ir_contract_operand(c, f->kids[k + 2]->tok.lex, f->kids[k + 2]->tok.line)) {
                    ir_fail(c, "E-REQ-UNSUP", "this `requires elem_*` needs a slice parameter and an "
                            "integer literal bound", f->kids[k + 1]->tok.line);
                    continue;
                }
                ir_emit(c, IRW_ELEMCK, ecmp);
                ir_emit(c, IRW_ASSERT, 0);
                continue;
            }
        }
        low_irw_t w = veq(op, "lt") ? IRW_LT : veq(op, "le") ? IRW_LE
                    : veq(op, "gt") ? IRW_GT : veq(op, "ge") ? IRW_GE
                    : veq(op, "eq") ? IRW_EQ : veq(op, "ne") ? IRW_NE : IRW_NOT;
        // ★★★ **트레이트 경계는 이 자리의 일이 아니다** (2026-09-07, 130 자리를 가르다 드러남).
        //   `requires allocs.byte_allocator a .` 는 **피연산자가 하나**인 절 — 비교가 아니라
        //   트레이트 경계이고, **타입/트레이트 검사기가 부르는 자리에서 정적으로** 강제한다.
        //   그것을 «강제되지 않는다» 고 경고하면 **멀쩡한 계약을 고발하는 것**이다.
        //   실제로 첫 판이 그랬다: 130 중 101 이 이 부류(그리고 단형화가 인스턴스마다 복제)였다.
        //   ⇒ 세 번째 자리가 절의 끝(절 낱말이거나 `do`)이면 **피연산자가 하나**다 — 넘어간다.
        //   ☞ *경고를 새로 낼 때는 «이미 다른 층이 지키는 것» 을 먼저 빼야 한다.*
        if (w == IRW_NOT) {                          // 비교가 아닌 머리(`even n.` · `or …`) — 보통 식이다
            ir_contract_general(c, f->kids, k, ir_clause_end(f, i), 0, f->kids[k]->tok.line);
            continue;
        }
        // ★★★ **피연산자는 하나의 낮춤기로 싣는다** (ir_contract_operand).
        //   같은 규칙이 세 곳에 있었고 **갈렸다**: `errors` 는 필드를 읽었고,
        //   `requires` 는 필드를 **오진**했고, `requires <필드> <변수>` 는 **조용히 죽었다.**
        //   ⇒ 못 실으면 **시끄럽게** 거절한다. **조용히 넘기지 않는다.**
        if (!ir_contract_operand(c, f->kids[k + 1]->tok.lex, f->kids[k + 1]->tok.line) ||
            !ir_contract_operand(c, f->kids[k + 2]->tok.lex, f->kids[k + 2]->tok.line)) {
            ir_fail(c, "E-REQ-UNSUP",
                    "this `requires` names something the tool cannot load here (v1: an integer "
                    "literal, a parameter/local, or a field path like `s.w`). It used to be SKIPPED "
                    "SILENTLY — the clause was there, the check was not, and the interval analysis "
                    "believed it anyway",
                    f->kids[k + 1]->tok.line);
            continue;
        }
        ir_emit(c, w, 0);
        ir_emit(c, IRW_ASSERT, 0);           // 진입 계약 — 절대 제거하지 않는다
    }
}




// ── RFC-0008 §6.4 (미해결 Q6) — 계약에서 테스트를 뽑는다 ─────────────────────
// "requires ge length 2 → 0 1 2 3 을 어떤 알고리즘이 만드는가?"  답: **경계값**이다.
//
// 버그는 가운데가 아니라 **가장자리**에 산다. 그리고 우리 구간 분석이 검사를 제거한
// 근거도 정확히 그 가장자리에 걸려 있다(v.hi ≤ r.lo 같은 부등식). 그러니 계약의 경계를
// 치는 것이 곧 **분석의 주장을 치는 것**이다 — 그래서 이 테스트는 분석의 검증기이기도 하다.
//
// ★ 그리고 계약은 **오라클도 공짜로 준다.** 기대 출력을 적을 필요가 없다:
//     구간 안의 값 → 계약 위반으로 트랩하면 **안 된다**(제 계약이 허용한 입력을 거부한 것)
//     구간 밖의 값 → 계약 위반으로 **반드시** 트랩해야 한다(안 하면 검사가 잘못 제거됐다)
//   ⇒ 생성기가 **자기 검증**된다. 이것이 PRINCIPLES.md §0 의 규칙 그대로다:
//     "의도적 중복(계약)은 기계가 교차 검사해야 한다."

#define CT_MAXV 8
// 구간 [lo,hi] 의 경계값. 안쪽 3개(lo, mid, hi) + 바깥 2개(lo-1, hi+1).
static proven_size_t ct_values(proven_i64 lo, proven_i64 hi, proven_i64 *out) {
    proven_size_t n = 0;
    if (lo > INT64_MIN) out[n++] = lo - 1;                       // ★ 바깥 — 반드시 트랩
    out[n++] = lo;                                               // 안쪽 경계
    if (lo + 1 <= hi) out[n++] = lo + 1;
    if (hi - 1 > lo + 1) out[n++] = hi - 1;
    if (hi > lo) out[n++] = hi;                                  // 안쪽 경계
    if (hi < INT64_MAX) out[n++] = hi + 1;                       // ★ 바깥 — 반드시 트랩
    return n;
}

static bool ct_diag_has(const proven_array_t *diags, proven_size_t from, const char *code) {
    for (proven_size_t i = from; i < diags->len; i++)
        if (strcmp(PROVEN_ARRAY_GET(diags, low_diag_t, i)->code, code) == 0) return true;
    return false;
}
// ★★ **누구의 계약인가**를 가려야 한다.
//   오라클의 규칙("계약이 거부한 입력은 트랩해야 하고, 허용한 입력은 트랩하면 안 된다")은
//   **이 op 자신의 진입 계약**에 대한 것이다. 그런데 본문 안에서도 계약 트랩이 난다:
//     · 피호출자의 진입 검사 — 증명 못 한 값을 넘긴 것(RFC-0055 D3: **정상 프로그램**이다)
//     · ensures · errors…when
//   그것들을 "내 계약이 스스로 모순" 이라고 세면 **정상 프로그램이 실패로 잡힌다.**
//   ⇒ **진입 계약의 진단만** 본다(경계 검사 · requires 진입 검사).
static bool ct_entry_contract_trap(const proven_array_t *diags, proven_size_t from) {
    for (proven_size_t i = from; i < diags->len; i++) {
        const low_diag_t *d = PROVEN_ARRAY_GET(diags, low_diag_t, i);
        if (strcmp(d->code, "E-VM-CONTRACT") != 0) continue;
        if (strstr(low_diag_text(d), "at the program boundary") || strstr(low_diag_text(d), "violated at entry"))
            return true;
    }
    return false;
}

// ★★ X-0041 ⓐ — 이 op 이 망·파일 잎에 **닿는가**(직접, 또는 부르는·띄우는 op 을 거쳐).
//   memo: 0 모름 · 1 보는 중(되부름 고리 — 닿지 않는 쪽으로 친다, 고리의 다른 자리가 답한다) · 2 아니다 · 3 닿는다.
static bool ct_irw_touches_world(low_irw_t w) {
    switch (w) {
    case IRW_FOPEN: case IRW_FREAD: case IRW_FWRITE: case IRW_FCLOSE: case IRW_FSEEK:
    case IRW_DOPEN: case IRW_DREAD: case IRW_DCLOSE: case IRW_FTYPE: case IRW_LTYPE:
    case IRW_DMAKE: case IRW_PREMOVE: case IRW_PRENAME:
    case IRW_NPAIR: case IRW_NSEND: case IRW_NRECV: case IRW_NCLOSE: case IRW_NLISTEN:
    case IRW_NPORT: case IRW_NCONNECT: case IRW_NACCEPT: case IRW_NRESOLVE:
    case IRW_PSPAWN: case IRW_PREAD: case IRW_PPOLL: case IRW_PWAIT: case IRW_PWAITANY: case IRW_PKILL:   // ★ 프로그램을 띄운다(RFC-0136)
        return true;
    default:
        return false;
    }
}
static bool ct_reaches_world(const low_ir_t *ir, proven_size_t di, proven_u8 *memo) {
    if (di >= ir->ndefs) return false;
    if (memo[di] >= 2) return memo[di] == 3;
    if (memo[di] == 1) return false;
    memo[di] = 1;
    bool hit = false;
    const low_ir_def_t *d = &ir->defs[di];
    for (proven_size_t k = 0; k < d->ncode && !hit; k++) {
        const low_ir_ins_t *in = &d->code[k];
        if (ct_irw_touches_world(in->w)) hit = true;
        else if (in->w == IRW_CALL) hit = ct_reaches_world(ir, IR_CALL_IDX(in->a), memo);
        else if (in->w == IRW_ASEND || in->w == IRW_TSPAWN) hit = ct_reaches_world(ir, (proven_size_t)in->a, memo);
    }
    memo[di] = hit ? 3 : 2;
    return hit;
}

low_ir_ctest_t low_ir_contract_tests(const low_ir_t *ir, proven_allocator_t work, bool verbose) {
    // ★★★ **오라클은 멈춰야 한다.** 반복 횟수가 입력인 op 에 경계값을 먹이면 그 실행은 끝나지
    //   않는다(실측: `--ir` 가 60초를 넘겨도 안 끝났다 — `--check` 는 정상). 도구가 멈추면
    //   그것은 도구의 결함이다. ⇒ 예산을 켜고, 걸린 케이스는 **건너뛰며 센다**.
    //   ★★★★ **2천만 → 2백만** (2026-08-14, 실측). 예산은 *"정직한 케이스가 끝나는 자리"* 여야
    //   하는데, 값이 크면 **끝나지 않을 케이스를 끝까지 태우는 값**이 된다: `vm_soak.low` 하나가
    //   그렇게 **15.7 초**를 썼다(반복 횟수가 입력인 op 14 개 × 2천만 걸음). 그리고 그 시간은
    //   전부 *"이건 안 끝난다"* 를 알아내는 데만 쓰인다.
    //   ⇒ 픽스처 **235 개 전부**에 대고 20M · 5M · 2M · 1M · 500k 를 재 봤다: 건너뛴 수 ·
    //     본문 트랩 · 오라클 실패 · 케이스 수가 **한 자리도 안 바뀐다**(주장 손실 0).
    //     500k 까지 안전한 것을 확인하고 **4 배 여유**를 둬 2M 을 쓴다. 픽스처 훑기 35 → 7 초.
    //   ★ 그리고 이 여유는 **게이트가 지킨다**: 정직한 케이스가 실제로 쓴 최대 걸음을 세어
    //     예산에 너무 가까워지면(= 조용히 건너뛸 참이면) 골든이 운다.
    low_ir_set_run_budget(low_oracle_budget());
    low_ir_mute_output(true);
    low_ir_reset_steps_max_ok();
    proven_u64 budget_hits0 = low_ir_run_budget_hits();
    low_ir_ctest_t r = { 0 };
    proven_array_t diags = PROVEN_ARRAY_INIT(work, low_diag_t, 8).value;
    // ★ X-0041 ⓐ — 바깥 세계에 닿는 op 을 먼저 가려 둔다(아래 세 갈래가 모두 건너뛴다).
    proven_u8 *world = NULL;
    proven_array_t wra = { 0 };
    if (ir->ndefs) {
        proven_result_array_t wr = PROVEN_ARRAY_INIT(work, proven_u8, ir->ndefs);
        if (wr.err == PROVEN_OK) {
            wra = wr.value;
            if (wra.cap >= ir->ndefs) {
                world = (proven_u8 *)wra.data;
                memset(world, 0, ir->ndefs);
                for (proven_size_t q = 0; q < ir->ndefs; q++) (void)ct_reaches_world(ir, q, world);
                for (proven_size_t q = 0; q < ir->ndefs; q++)
                    if (world[q] == 3 && ir->defs[q].lowered && !ir->defs[q].is_test) r.world_skips++;
            }
        }
    }
#define CT_SKIP_WORLD(di_) (world && world[(di_)] == 3)

    // ── (A) 슬라이스를 받는 op — 계약이 말하는 **길이**를 흔든다 ──────────────
    // `errors E when lt (len data) 4` 는 길이 4 를 경계로 지목한다. 그러면 3·4·5 를 친다.
    // ★ 오라클은 **when 조건 그 자체**다: 그 길이에서 op 이 그 오류를 내는가?
    //   그리고 어떤 길이에서든 **E-VM-CONTRACT / E-VM-ANALYSIS 가 나오면 안 된다** —
    //   나온다면 errors 절이 거짓말을 했거나(선언 ≠ 본문), 분석이 잘못 제거한 것이다.
    for (proven_size_t di = 0; di < ir->ndefs; di++) {
        const low_ir_def_t *d = &ir->defs[di];
        if (!d->lowered) continue;
        if (CT_SKIP_WORLD(di)) continue;
        if (d->nparams != 1 || d->param_slice != 1u) continue;   // 슬라이스 하나짜리 op
        // ★★★ 예전엔 계약이 `len …` 으로 **상수를 언급한** op 만 뽑았다(nlenk > 0).
        //   그러면 슬라이스를 받는 대부분의 op 이 **길이를 한 번도 흔들어 보지 못한다.**
        //   그런데 **빈 슬라이스**야말로 경계다 — 그리고 관계 분석(`i < len(s)`)이 경계 검사를
        //   지우는 자리이기도 하다. 지운 검사가 틀리면 **VM 이 스스로를 고발한다**(E-VM-ANALYSIS).
        //   ⇒ 계약이 말한 길이 **더하기** 0·1·2·3·4·8 을 **언제나** 흔든다.
        //     (길이는 계약이 말해 주지 않아도 **타입이 말한다**: 슬라이스는 0 부터다.)
        // ★★★ **원소 크기를 맞춘다** (2026-07-31). 길이는 **바이트 수**로 주는데, 원소가
        //   u8 이 아니면(예: `slice u64`) 바이트 길이가 원소 크기의 배수여야 슬라이스가 선다.
        //   안 맞으면 `view_array` 가 트랩하고 — 그것은 **계약이 거절한 것이 아니다.**
        //   ⇒ 그때 오라클은 *"거부해야 하는데 통과했다"* 로 세고 **맞는 프로그램을 고발했다.**
        //   실제로 그렇게 됐다: `lib/spsc.low` 의 `spsc_capacity`(slice u64 + `requires ge (len buf) 2`)가
        //   길이 1·3 에서 2 건 실패로 잡혔다. **오라클이 틀렸고 프로그램은 옳았다.**
        //   ★ 이런 결함은 조합이 있어야 드러난다: `slice u64` **와** 길이 `requires` 가 함께 있어야
        //     한다(둘 중 하나만이면 이 갈래를 안 탄다). 그래서 오늘까지 안 보였다.
        //   ⇒ 원소 폭을 알면 그 **배수**로 흔든다. 모르면(255) 예전대로 둔다.
        proven_i64 esz = 1;
        // ★ RFC-0154 §8-22 (2026-10-31) — 폭은 원소의 바이트 수다. `param_ebits / 8` 은 부호 있는 원소(100+비트)와 부동소수(255)에서 틀렸다.
        // ★ W-20261227-1943 — 줄의 나열은 줄 바이트의 배수다(계약의 `len` 은 줄 수를 말한다)
        if (d->nparams >= 1 && d->param_rowlen[0]) esz = (proven_i64)d->param_rowlen[0];
        else if (d->nparams >= 1 && d->param_esz[0]) esz = (proven_i64)d->param_esz[0];
        else if (d->nparams >= 1 && d->param_ebits[0] != 255 && d->param_ebits[0] >= 8)
            esz = (proven_i64)(d->param_ebits[0] / 8);
        if (esz < 1) esz = 1;
        // ★★ **자르면 세어 말한다** (RFC-0077 P1-5 감사, 2026-08-14). 넘친 길이 케이스는 그냥
        //   안 만들어졌다 — 그러면 **덜 검사하고도 조용하다**. 예산 초과는 이미 세어 말하는데
        //   이쪽만 침묵하는 것은 같은 오라클 안의 두 규율이다. ⇒ 센다(요약이 말한다).
        proven_i64 lens[32]; proven_size_t nlen = 0; proven_size_t lens_dropped = 0;
        static const proven_i64 BASE[] = { 0, 1, 2, 3, 4, 8 };
        for (proven_size_t q = 0; q < sizeof BASE / sizeof BASE[0]; q++) {
            if (nlen < 32) lens[nlen++] = BASE[q] * esz; else lens_dropped++;
        }
        for (proven_u8 ki = 0; ki < d->nlenk; ki++)
            for (proven_i64 delta = -1; delta <= 1; delta++) {
                if (nlen >= 32) { lens_dropped++; continue; }
                proven_i64 L = (d->lenk[ki] + delta) * esz;
                bool dup = false;
                for (proven_size_t q = 0; q < nlen; q++) if (lens[q] == L) dup = true;
                if (!dup && L >= 0 && L <= 64) { if (nlen < 32) lens[nlen++] = L; else lens_dropped++; }
            }
        r.len_dropped += lens_dropped;   // ★ 표가 차서 못 만든 케이스를 **센다**(조용하지 않게)
        r.ops++;
        proven_size_t op_cases = 0, op_fail = 0;
        {
            for (proven_size_t li = 0; li < nlen; li++) {
                proven_i64 len = lens[li];
                if (len < 0 || len > 64) continue;
                proven_i64 args[64];
                // ★ 내용은 `1+q`(version 1 등 정상값). 단, `requires elem_lt s N` 처럼 원소 구간이
                //   좁혀진 슬라이스면 **그 구간 안으로 클램프**한다 — 안 그러면 도구가 계약을
                //   어기는 바이트를 먹여 놓고 트랩을 프로그램 탓으로 고발한다(PRINCIPLES.md §0).
                bool erng = (d->param_elem_rng >> 0) & 1u;
                proven_i64 elo = erng ? d->param_elo[0] : 0, ehi = erng ? d->param_ehi[0] : 0;
                for (proven_i64 q = 0; q < len; q++) {
                    proven_i64 v = 1 + q;
                    if (erng) { if (v < elo) v = elo; if (v > ehi) v = ehi; }
                    // ★ `bool` 자리의 바이트는 0 · 1 이어야 입구를 지난다(`slice bool` · 구조체 나열의 `bool` 칸).
                    if (d->param_boolel & 1u) v &= 1;
                    if ((d->param_slice & 1u) && d->param_selem[0]) {
                        const proven_size_t si_ = (proven_size_t)d->param_selem[0] - 1;
                        LOW_CFIELDS(cf_, nc_, ir, si_); const proven_size_t tot_ = ir->structs[si_].total;
                        for (proven_size_t k_ = 0; k_ < nc_ && tot_; k_++) if (cf_[k_].isbool && (proven_size_t)q % tot_ == cf_[k_].off) v &= 1;
                    }
                    args[q] = v;
                }
                proven_size_t base = diags.len;
                (void)low_ir_run(ir, d->name, args, (proven_size_t)len, work, &diags);
                op_cases++; r.cases++; r.len_cases++;
                // ★ 계약 위반이나 분석 오류가 나오면 **실패**다. 정직한 op 은 어떤 길이에서도
                //   자기 선언을 어기지 않는다 — 짧으면 선언한 오류를 낼 뿐이다.
                bool ctrap = ct_diag_has(&diags, base, "E-VM-CONTRACT");
                bool abug   = ct_diag_has(&diags, base, "E-VM-ANALYSIS");
                // ★ 계약은 **원소 수**로 말하고 `len` 은 **바이트 수**다 — 나눠서 견준다.
                //   (원소 폭을 반영하고도 이 줄을 안 고쳐 `slice u64` 에서 1 건이 남았다.
                //    한 자리를 고치면 **짝이 되는 자리**가 있는지 늘 물어야 한다.)
                // ★ 계약이 허용하는 길이인가 — **하한과 상한 둘 다**(상한 0 = 없음).
                bool admitted_len = (len / esz) >= d->minlen &&
                                    (d->maxlen == 0 || (len / esz) <= d->maxlen);
                if (abug) { op_fail++; r.failures++; }                    // 분석 오류는 언제나 실패
                else if (admitted_len && ctrap) { op_fail++; r.failures++; }   // 허용했는데 제 검사가 거부
                else if (!admitted_len && !ctrap) { op_fail++; r.failures++; } // 거부해야 하는데 통과

            }
        }
        if (verbose && op_cases)
            low_pf("   {:<16} {:3} length case(s){}\n", low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((size_t)(op_cases)),
                   proven_arg_cstr(op_fail ? "   ★ ORACLE FAILURE" : "   all oracles hold"));
    }

    // ── (B) 정수 파라미터 — 계약이 말하는 **값의 경계**를 흔든다 ────────────────
    for (proven_size_t di = 0; di < ir->ndefs; di++) {
        const low_ir_def_t *d = &ir->defs[di];
        if (!d->lowered || d->nparams == 0 || d->nparams > 3 || d->param_slice) continue;
        if (CT_SKIP_WORLD(di)) continue;

        // ★★★ 예전엔 계약이 **타입보다 좁아야만** 뽑았다. "타입만 있는 파라미터는 바깥이
        //   뭔지 계약이 말해 주지 않는다" 고 적어 두고 건너뛰었다.
        //   **그것이 틀렸다.** 방금 확인했다(차등 퍼저가 `wide(-1)` 로 찾았다):
        //   **타입의 범위도 계약이다.** `u8` 은 [0,255] 라고 말하고, 구간 분석은 그것을
        //   **사실로 믿고 검사를 지운다.** 그러니 `u8` 의 바깥은 **−1 과 256** 이다 —
        //   계약이 분명히 말해 준다.
        //   ⇒ **정수 파라미터가 있는 모든 op** 에서 경계값을 뽑는다. 오라클은 그대로다:
        //     **안이면 트랩하면 안 되고, 밖이면 트랩해야 한다.**
        // ★ **actor 핸들러는 인스턴스 없이 부를 수 없다.** 그 인스턴스는 오라클이 만들 수 있는
        //   값이 아니다(spawn 해야 나온다). 그래서 **건너뛴다** — 그리고 `skipped` 에 **센다.**
        //   조용히 넘기면 "62 op 을 다 쟀다" 는 말이 거짓말이 된다(도구는 자기가 확인한 것만
        //   주장한다). 메시지가 인자를 싣게 되자마자 오라클이 이 핸들러들을 **인스턴스 자리에
        //   아무 값이나 넣고** 부르기 시작했고, 6 건을 고발했다 — 오라클이 옳았다.
        if (d->is_actor) { r.skipped++; continue; }
        // ★★★ **VM 은 C 를 못 부른다** ⇒ 계약 오라클도 이 op 을 못 돌린다.
        //   그리고 그것은 **전파된다**: extern 을 부르는 op 도 VM 에서는 거기서 멈춘다.
        //   조용히 빼지 않는다: **센다.** (계약은 여전히 **네이티브 경계에서** 검사된다 —
        //   그것이 RFC-0063 D5 의 요점이다.)
        {
            bool reaches_c = d->is_extern;
            for (proven_size_t k = 0; k < d->ncode && !reaches_c; k++) {
                if (d->code[k].w != IRW_CALL) continue;
                proven_size_t cc = IR_CALL_IDX(d->code[k].a);
                if (cc < ir->ndefs && ir->defs[cc].is_extern) reaches_c = true;
            }
            if (reaches_c) { r.skipped++; continue; }
        }
        bool derivable = false;
        for (proven_size_t p = 0; p < d->nparams && p < LOW_MAX_PARAMS; p++)
            if (d->ptest[p].has_rng || d->ptype[p].has_rng) derivable = true;
        for (proven_size_t p = 0; p < d->nparams && p < LOW_MAX_PARAMS; p++)
            if ((d->param_struct >> p) & 1u) derivable = true;   // ★ 구조체도 흔들 축이 있다
        if (!derivable) { r.skipped++; continue; }
        // ★★★ **못 만드는 인자가 있으면 건너뛴다 — 그리고 그렇게 말한다.**
        //
        //   값 축은 **스칼라(proven_i64)만** 만든다. 구조체·슬라이스 파라미터에는 `0`/`1` 을
        //   넣고 있었고 — VM 은 그것을 **쓰레기 핸들**로 읽고 트랩했다. 그러면 오라클이
        //   *"계약이 감당 못 할 입력을 허용한다"* 고 **프로그램을 고발했다.** **오진이다.**
        //
        //   ★ 왜 이제야 나왔나: **구조체 + 스칼라를 함께 받는 op 이 하나도 없었다**
        //     (`rect.scaled_area input s rect . input k u8 .` 가 처음이다). 교훈 6 —
        //     **픽스처에 없는 모양은 아무도 검사하지 않는다.** 그리고 그 자리에서 나온 결함은
        //     이번에도 **조용히 틀린 답**(오진)이었다.
        //
        //   ⇒ **도구가 못 하는 것을 프로그램의 죄로 돌리지 않는다**(PRINCIPLES.md §0).
        //   (도구는 파라미터의 **모양**을 이미 안다 — `--ops` 가 t/s/f/i 로 찍는다.)
        // ★★★ **구조체 인자를 이제 만든다** (2026-07-14).
        //   전엔 스칼라만 만들 수 있어서 구조체를 받는 op 을 **통째로 건너뛰었다** —
        //   즉 **그 자리의 계약은 아무도 검증하지 않았다.** 도구는 `param_sidx` 와
        //   구조체의 `total`(바이트 크기)를 **이미 알고 있었다.** 쓰기만 하면 됐다.
        //   경계 바이트를 흔든다: **0 · 최대(0xFF) · 중간**. (슬라이스는 **길이 축**이 따로 있다.)
        bool constructible = true;
        for (proven_size_t p = 0; p < d->nparams && p < LOW_MAX_PARAMS; p++)
            if ((d->param_slice >> p) & 1u) constructible = false;
        // ★★★ **레이아웃이 없는 구조체 파라미터도 못 만든다** (2026-07-20).
        //
        //   구조체 인자는 경계에서 **바이트를 view 해서** 만든다(위 vm_call 참조 —
        //   `!st->viewable` 이면 E-VM-VIEW). 그런데 구조체 필드가 이제 **슬라이스를 담을 수
        //   있게 되면서**(같은 날), 그런 구조체는 **바이트 레이아웃이 아예 없다.**
        //   ⇒ 오라클이 그것을 만들려다 정당하게 트랩했고, 그 트랩을
        //     *"계약이 감당 못 할 입력을 허용한다"* 로 세어 **프로그램을 고발했다. 오진이다.**
        //
        //   ★ 바로 위 주석이 **같은 오진을 한 번 겪고 적어 둔 것**이다(2026-07-14, 구조체+스칼라).
        //     같은 함정을 같은 자리에서 두 번째로 밟았다 — 새 능력이 늘 때마다
        //     *"이 인자를 만들 수 있는가"* 를 **다시 물어야** 한다는 뜻이다.
        //   ⇒ **도구가 못 하는 것을 프로그램의 죄로 돌리지 않는다**(PRINCIPLES.md §0).
        for (proven_size_t p = 0; p < d->nparams && p < LOW_MAX_PARAMS; p++)
            if (((d->param_struct >> p) & 1u) && (proven_size_t)d->param_sidx[p] < ir->nstructs &&
                !ir->structs[d->param_sidx[p]].viewable) constructible = false;
        if (!constructible) { r.unbuildable++; continue; }   // ★ **다른 이유다. 다르게 센다.**
        // ★★★ **빌드 모드가 이 op 의 검사를 지웠다** — 그러면 오라클은 그것을 **검증할 수 없다.**
        //   그리고 그것은 **프로그램의 죄가 아니다**: 모드가 그렇게 하라고 했다.
        //   오라클은 **계약**을 검증하지 **빌드**를 검증하지 않는다.
        //   ⇒ **고발하지 않는다. 못 한다고 말한다.** (교훈 5 — 오진이 최악이다.)
        if (d->ndropped) { r.mode_dropped++; continue; }
        r.ops++;

        proven_i64 vals[3][CT_MAXV];
        proven_size_t nv[3];
        for (proven_size_t p = 0; p < d->nparams; p++) {
            if ((d->param_struct >> p) & 1u) {          // ★ 구조체 — 경계 **바이트**를 흔든다
                vals[p][0] = 0x00; vals[p][1] = 0xFF; vals[p][2] = 0x01; nv[p] = 3;
                continue;
            }
            // 계약이 좁히면 그 경계를, 아니면 **타입의 경계**를 쓴다(둘 다 계약이다).
            if (d->ptest[p].has_rng) nv[p] = ct_values(d->ptest[p].rlo, d->ptest[p].rhi, vals[p]);
            else if (d->ptype[p].has_rng) nv[p] = ct_values(d->ptype[p].rlo, d->ptype[p].rhi, vals[p]);
            else { vals[p][0] = 0; vals[p][1] = 1; nv[p] = 2; }
        }

        proven_size_t op_cases = 0, op_fail = 0;
        proven_size_t i0 = 0, i1 = 0, i2 = 0;
        do { do { do {
            proven_i64 args[3];
            proven_size_t idx[3] = { i0, i1, i2 };
            bool admitted = true;
            for (proven_size_t p = 0; p < d->nparams; p++) {
                args[p] = vals[p][idx[p]];
                if (d->ptest[p].has_rng &&
                    (args[p] < d->ptest[p].rlo || args[p] > d->ptest[p].rhi)) admitted = false;
            }
            // ★ 관계형 계약도 **인정 조건**이다 — `requires le a b .` 를 어기는 입력은 적법하지 않다.
            // ★★★★★ **구조체가 낀 관계는 못 센다** (2026-08-30, WO-0151 — known-defect
            //   `oracle-cross-struct-relation`). `args[p]` 는 구조체를 **채운 씨앗 바이트**이지
            //   `field a id` 가 아니다. 그 둘을 비교하면 **엉뚱한 양**을 비교하는 것이고,
            //   그러면 인정/거절 판정이 어긋나 멀쩡한 계약이 실패로 셈된다.
            //   ⇒ 그런 절은 **판정에서 빼고**, 그 op 의 어긋남은 실패가 아니라 못 잰 것이다.
            //   ☞ 손해는 이미 났다: `lib/shard.low` 의 `rejoin` 이 이 고발 때문에 두 계약을
            //     **지웠다**(2026-08-28 주석이 그렇게 적는다). 도구가 프로그램을 바꿨다.
            // ★★★ **금지된 점을 «허용» 에서 뺀다** (2026-09-07). `requires ne m 0 .` 은 구간에
            //   못 실리므로 여기서 따로 본다 — 안 그러면 0 이 «허용된 입력» 으로 들어가고,
            //   진입 계약이 그것을 무는 것을 이 오라클이 **실패로 고발한다**(강제는 옳은데
            //   분류가 틀린 것이다. 실제로 `wire` 를 지을 때 그 고발을 받았다).
            for (proven_u8 q = 0; q < d->npne; q++) {
                proven_size_t pp = (proven_size_t)d->pne[q].p;
                if (pp >= d->nparams || ((d->param_struct >> pp) & 1u)) continue;
                if (args[pp] == d->pne[q].v) admitted = false;
            }
            // ★★★ **덧셈 사슬 계약을 허용 판정에 넣는다** — 강제와 같은 사실이어야 한다.
            for (proven_u8 q = 0; q < d->npsum; q++) {
                // ★★★ **넘침도 거절이다** (2026-09-07, 첫 판이 여기서 걸렸다).
                //   진입 검사의 덧셈은 **트랩 덧셈**이다 — `slot_bits + shard_bits` 가 넘치면
                //   그 자리에서 멈춘다. 오라클이 그것을 모르고 «합이 작다» 고 계산하면
                //   (넘쳐서 작아 보인다) 그 입력을 «허용» 이라 부르고, op 이 옳게 멈추는 것을
                //   **결함으로 고발한다**(실제로 `gen_of` 에서 그렇게 났다).
                //   ☞ *계약을 흉내 낼 때는 그 계약이 **어떻게 계산하는지**까지 흉내 내야 한다.*
                proven_u64 sum = (proven_u64)d->psum[q].k;
                bool usable = true, over = false;
                for (proven_u8 z = 0; z < d->psum[q].n; z++) {
                    proven_size_t pp = (proven_size_t)d->psum[q].p[z];
                    if (pp >= d->nparams || ((d->param_struct >> pp) & 1u)) { usable = false; break; }
                    proven_u64 add = (proven_u64)args[pp];
                    if (sum + add < sum) over = true;
                    sum += add;
                }
                if (!usable) continue;
                if (over) { admitted = false; continue; }      // 넘치는 입력은 계약 밖이다
                proven_u64 b = (proven_u64)d->psum[q].bound;
                bool holds = d->psum[q].cmp == 0 ? sum <  b : d->psum[q].cmp == 1 ? sum <= b
                           : d->psum[q].cmp == 2 ? sum >  b : d->psum[q].cmp == 3 ? sum >= b
                           : d->psum[q].cmp == 4 ? sum == b : sum != b;
                if (!holds) admitted = false;
            }
            bool rel_unmodelled = false;
            for (proven_u8 q = 0; q < d->nprel; q++) {
                proven_size_t pa = (proven_size_t)d->prel[q].a, pb = (proven_size_t)d->prel[q].b;
                if (pa >= d->nparams || pb >= d->nparams) continue;
                if (((d->param_struct >> pa) & 1u) || ((d->param_struct >> pb) & 1u)) {
                    rel_unmodelled = true; continue;      // 씨앗 값은 필드가 아니다
                }
                if (d->prel[q].strict ? !(args[pa] <  args[pb])
                                      : !(args[pa] <= args[pb])) admitted = false;
            }
            proven_size_t base = diags.len;
            // ★ 구조체 파라미터는 **바이트 슬라이스**로 넘긴다(호출자 소유). 나머지는 스칼라.
            low_ir_arg_t sa[LOW_MAX_PARAMS];
            static proven_u8 sbuf[LOW_MAX_PARAMS][64];
            for (proven_size_t p = 0; p < d->nparams && p < LOW_MAX_PARAMS; p++) {
                if ((d->param_struct >> p) & 1u) {
                    proven_size_t si = d->param_sidx[p];
                    proven_size_t n = (si < ir->nstructs) ? ir->structs[si].total : 1;
                    if (n == 0 || n > 64) n = 1;
                    for (proven_size_t b = 0; b < n; b++) sbuf[p][b] = (proven_u8)args[p];
                    sa[p] = (low_ir_arg_t){ .is_slice = true, .bytes = sbuf[p], .n = n };
                } else {
                    sa[p] = (low_ir_arg_t){ .is_slice = false, .v = args[p] };
                }
            }
            low_ir_run_result_t res = low_ir_run_def(ir, di, sa, d->nparams, work, &diags, NULL, 0);
            (void)res;
            op_cases++; r.cases++;
            if (admitted) r.admitted++; else r.rejected++;

            bool contract_trap = ct_entry_contract_trap(&diags, base);   // ★ **내** 진입 계약만
            bool analysis_bug  = ct_diag_has(&diags, base, "E-VM-ANALYSIS");

            if (analysis_bug) {                    // 언제나 실패 — 분석이 거짓 제거를 했다
                op_fail++; r.failures++;
            } else if (rel_unmodelled && (contract_trap != admitted)) {
                // ★ 관계 절을 못 세운 op — 인정과 트랩이 어긋나도 그것은 **오라클의 무지**다.
                r.unmodelled++;
            } else if (admitted && contract_trap && d->param_struct) {
                // ★ 구조체 인자는 **모든 바이트가 같은 값**이다 — 필드별로 못 흔든다.
                //   그런 입력을 op 의 계약이 거절하는 것은 **오라클의 한계**이지
                //   프로그램의 잘못이 아니다. 실패가 아니라 **못 잰 것**으로 센다.
                r.unmodelled++;
            } else if (admitted && contract_trap) {
                // 제 계약이 허용한 입력을 제 계약 검사가 거부했다 — 계약이 스스로 모순이다
                op_fail++; r.failures++;
            } else if (!admitted && !contract_trap) {
                // ★ 계약이 거부해야 할 입력이 그냥 통과했다 — **검사가 잘못 제거됐다**
                op_fail++; r.failures++;
            } else if (admitted && !res.ok) {
                r.admitted_traps++;                // 경고: 계약은 허용하는데 본문이 못 견딘다
            }
        } while (d->nparams > 2 && ++i2 < nv[2]);
           i2 = 0;
        } while (d->nparams > 1 && ++i1 < nv[1]);
           i1 = 0;
        } while (++i0 < nv[0]);

        if (verbose) {
            low_pf("   {:<16} {:3} cases", low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((size_t)(op_cases)));
            if (op_fail) low_pf("   ★ {} ORACLE FAILURE(S)", PROVEN_ARG((size_t)(op_fail)));
            else         low_pf("   all oracles hold");
            low_pf("\n");
        }
    }
    proven_array_destroy(&diags);

    // ★★★ **모양 축** — 파라미터를 **하나씩** 경계로 흔든다(나머지는 기준값).
    //   값 축(슬라이스 없는 op)과 길이 축(슬라이스 하나)이 못 덮는 모양을 덮는다:
    //   **슬라이스 둘**(쓰기 op) · 정수+슬라이스 혼합 · 구조체 파라미터.
    //   오라클은 둘이다:
    //     · **E-VM-ANALYSIS 가 나오면 언제나 실패다** — 제거된 검사가 틀렸다는 뜻이고,
    //       네이티브는 그것을 **진짜로 지운다**(거기선 아무도 못 잡는 UB).
    //     · **진입 계약 트랩은 계약 밖 입력에서만** 나야 한다.
    {
        static const proven_i64 SH_INT[] = { 0, 1, 255, 256, -1, 127, 128, 65535 };
        static const proven_size_t SH_LEN[] = { 0, 1, 2, 3, 4, 8 };
        alignas(64) static proven_u8 sbuf[4][64];
        for (proven_size_t di = 0; di < ir->ndefs; di++) {
            const low_ir_def_t *d = &ir->defs[di];
            if (!d->lowered || d->is_test || d->nparams == 0 || d->nparams > 4) continue;
            if (CT_SKIP_WORLD(di)) continue;
            proven_u32 nslice = 0;
            for (proven_size_t p = 0; p < d->nparams; p++)
                if (((d->param_slice | d->param_struct) >> p) & 1u) nslice++;
            if (nslice < 2) continue;      // 값 축·길이 축이 이미 덮는다
            r.ops++;
            proven_size_t op_fail = 0, op_cases = 0;
            for (proven_size_t vary = 0; vary < d->nparams; vary++) {
                proven_size_t nsteps = (((d->param_slice | d->param_struct) >> vary) & 1u)
                                         ? sizeof SH_LEN / sizeof SH_LEN[0]
                                         : sizeof SH_INT / sizeof SH_INT[0];
                for (proven_size_t step = 0; step < nsteps; step++) {
                    low_ir_arg_t a[LOW_MAX_PARAMS]; proven_size_t sb = 0;
                    bool bad_arg = false;
                    for (proven_size_t p = 0; p < d->nparams; p++) {
                        bool is_s = ((d->param_slice | d->param_struct) >> p) & 1u;
                        if (is_s) {
                            proven_size_t len = (p == vary) ? SH_LEN[step] : 8;
                            if (sb >= 4) { bad_arg = true; break; }
                            for (proven_size_t q = 0; q < len && q < 64; q++)
                                sbuf[sb][q] = (proven_u8)(1 + q);
                            a[p] = (low_ir_arg_t){ .is_slice = true, .bytes = sbuf[sb], .n = len };
                            sb++;
                        } else if ((d->param_flt >> p) & 1u) {
                            a[p] = (low_ir_arg_t){ .is_flt = true, .v = 0 };   // 0.0 의 비트
                        } else {
                            proven_i64 v = (p == vary) ? SH_INT[step] : 1;
                            a[p] = (low_ir_arg_t){ .v = v };
                        }
                    }
                    if (bad_arg) continue;
                    proven_size_t base = diags.len;
                    (void)low_ir_run_def(ir, di, a, d->nparams, work, &diags, NULL, 0);
                    op_cases++; r.cases++; r.shape_cases++;
                    if (ct_diag_has(&diags, base, "E-VM-ANALYSIS")) { op_fail++; r.failures++; }
                }
            }
            if (verbose && op_cases)
                low_pf("   {}: {} shape case(s){}\n", low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((size_t)(op_cases)),
                       proven_arg_cstr(op_fail ? "   ★ ORACLE FAILURE" : "   all oracles hold"));
        }
    }

    r.budget_skips = (proven_size_t)(low_ir_run_budget_hits() - budget_hits0);
    r.steps_max_ok = low_ir_run_steps_max_ok();
    r.step_budget  = low_oracle_budget();
    low_ir_mute_output(false);
    low_ir_set_run_budget(0);          // ★ 사용자 실행은 다시 무한이다
#undef CT_SKIP_WORLD
    proven_array_destroy(&wra);
    proven_array_destroy(&diags);
    return r;
}

// low_ir.h 의 ★ — 찍을 때의 부호(W-20261113-1253).
static bool ir_name_eq_tail(proven_u8str_view_t a, proven_u8str_view_t b) {   // `intops.carry_u8` 과 `carry_u8` 을 같게 본다
    if (proven_u8str_view_eq(a, b)) return true;
    for (proven_size_t i = a.size; i-- > 0; ) if (a.ptr[i] == '.') { a = (proven_u8str_view_t){ a.ptr + i + 1, a.size - i - 1 }; break; }
    for (proven_size_t i = b.size; i-- > 0; ) if (b.ptr[i] == '.') { b = (proven_u8str_view_t){ b.ptr + i + 1, b.size - i - 1 }; break; }
    return proven_u8str_view_eq(a, b);
}
bool low_ir_make_field_unsigned(const low_ir_t *ir, proven_size_t m, proven_size_t f) {
    if (!ir || m >= ir->nmakes || f >= ir->makes[m].nfields) return false;
    const low_ir_make_t *mk = &ir->makes[m];
    for (proven_size_t s = 0; s < ir->nstructs; s++) {
        if (!ir_name_eq_tail(ir->structs[s].name, mk->type_name)) continue;
        for (proven_size_t k = 0; k < ir->structs[s].nf; k++) {
            const low_ir_sfield_t *sf = &ir->structs[s].f[k];
            if (proven_u8str_view_eq(sf->name, mk->fields[f]))
                return !sf->flt && sf->cname.size && sf->cname.ptr[0] == (proven_u8)'u' && sf->size < 16;
        }
    }
    return false;
}
int low_ir_out_payload_w128(const low_ir_def_t *d) {
    if (!d || d->out_cname.size != 4 || memcmp(d->out_cname.ptr + 1, "128", 3) != 0) return 0;
    if (!proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr("option")) && !proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr("result"))) return 0;
    return d->out_cname.ptr[0] == (proven_u8)'u' ? 1 : d->out_cname.ptr[0] == (proven_u8)'i' ? 2 : 0;
}
bool low_ir_out_payload_unsigned(const low_ir_def_t *d) {
    if (!d || !d->out_cname.size || d->out_cname.ptr[0] != (proven_u8)'u') return false;
    return proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr("option")) ||
           proven_u8str_view_eq(d->out_tyname, proven_u8str_view_from_cstr("result"));
}

// ── ★★★ RFC-0164 · RFC-0165 — 공유 무트랩 판정 고정점 (`LOW_IR_OPINFO` 단일 메타표) ──
bool low_ir_word_safe(const low_ir_ins_t *in) {
    if (!in) return false;
    const low_ir_opinfo_t *info = low_ir_opinfo(in->w);
    if (!info) return false;
    switch (info->trap) {
        case IR_TRAP_NEVER:  return true;
        case IR_TRAP_ARITH:  return (in->a & (IR_POL_PROVEN | IR_POL_WRAP | IR_POL_SAT | IR_TY_FLT)) != 0;
        case IR_TRAP_PROVEN: return (in->a & IR_POL_PROVEN) != 0;
        case IR_TRAP_CAST:   return (in->a & (IR_POL_PROVEN | IR_POL_WRAP | IR_POL_SAT)) != 0;
        case IR_TRAP_MAY:    return false;
    }
    return false;
}
static bool ir_notrap_dfs(const low_ir_t *ir, proven_size_t i, const bool *loc_ok,
                          proven_u8 *vis, bool *memo) {
    if (i >= ir->ndefs) return false;
    if (!loc_ok[i]) { vis[i] = 2; memo[i] = false; return false; }
    if (vis[i] == 2) return memo[i];
    if (vis[i] == 1) return false;   // 재귀 순환 — 종료 보장이 없다
    vis[i] = 1;
    const low_ir_def_t *d = &ir->defs[i];
    bool ok = true;
    for (proven_size_t k = 0; k < d->ncode; k++) {
        if (d->code[k].w != IRW_CALL) continue;
        proven_size_t c = IR_CALL_IDX(d->code[k].a);
        if (!ir_notrap_dfs(ir, c, loc_ok, vis, memo)) { ok = false; break; }
    }
    vis[i] = 2;
    memo[i] = ok;
    return ok;
}

// ★ RFC-0171 — VM 의 IRW_CAST(low_vm.c)가 멈추는 길은 «정수 대상에 값이 안 든다» 와 «`narrow f32` 가 무한대가 된다» 둘이다. 그 둘이 없음이
//   명령의 비트만으로 보이는 것: ⓐ 부동 대상(`narrow` 표시가 없는 것) ⓑ 원천의 부호를 아는 8 바이트 정수 대상 — 부호 없는 원천 → 부호 없는
//   대상, 부호 있는 원천 → 부호 있는 대상(어떤 값도 든다). 8 바이트보다 좁은 대상은 원천의 폭이 명령에 없어서(`widen u32` 와 `narrow u32` 가
//   같은 비트다) 보이지 않는다 — 그런 자리는 구간 분석이 범위를 증명했을 때(IR_POL_PROVEN)만 안전이다(low_ir_word_safe).
bool low_ir_cast_never_traps(const low_ir_ins_t *in) {
    if (!in || in->w != IRW_CAST) return false;
    if (in->a & (IR_POL_PROVEN | IR_POL_WRAP | IR_POL_SAT)) return true;
    if (in->a & (IR_POL_CHK | IR_SRC_W128)) return false;
    if ((in->a & 0xff) == 0) return !(in->a & IR_CAST_NARROW);
    if ((in->a & 0xff) != 8 || low_cast_bits(in->a) != 64) return false;
    const bool tsgn = (in->a & IR_SGN_BIT) != 0;
    return tsgn ? (in->a & IR_SRC_SGN) != 0 : (in->a & IR_SRC_UNS) != 0;
}
void low_ir_mark_notrap_pardo(const low_ir_t *ir, bool *notrap) {
    if (!ir || !notrap) return;
    static bool *loc_ok; static proven_u8 *vis; static proven_size_t lcap, vcap;   // ★ W-20261209-1712 — op 수만큼
    LOW_FIT(loc_ok, lcap, ir->ndefs); LOW_FIT(vis, vcap, ir->ndefs);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        bool ok = d->lowered && d->is_calc && !d->is_test && !d->is_actor && !d->is_extern && !d->par_wrap && d->bulk_id < 0;
        for (proven_size_t k = 0; ok && k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if (in->w == IRW_CALL) {   // 부름의 매개변수 범위 검사(RFC-0055) — 부르는 자리에서 증명되지 않았으면 멈출 수 있다
                const proven_size_t ci = IR_CALL_IDX(in->a);
                if (ci >= ir->ndefs) { ok = false; break; }
                if (!(in->a & IR_POL_PROVEN))
                    for (proven_size_t q = 0; q < ir->defs[ci].nparams && q < LOW_MAX_PARAMS; q++)
                        if (ir->defs[ci].prng[q].has_rng) { ok = false; break; }
                continue;
            }
            if (!low_ir_word_safe(in) && !low_ir_cast_never_traps(in)) ok = false;
        }
        loc_ok[i] = ok;
        vis[i] = 0;
        notrap[i] = false;
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        notrap[i] = ir_notrap_dfs(ir, i, loc_ok, vis, notrap);
}
void low_ir_mark_notrap(const low_ir_t *ir, bool *notrap) {
    if (!ir || !notrap) return;
    static bool *loc_ok; static proven_u8 *vis; static proven_size_t lcap, vcap;   // ★ W-20261209-1712 — op 수만큼
    LOW_FIT(loc_ok, lcap, ir->ndefs); LOW_FIT(vis, vcap, ir->ndefs);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        bool ok = d->lowered && d->is_calc && !d->is_test && !d->is_actor && !d->is_extern;
        for (proven_size_t k = 0; ok && k < d->ncode; k++) {
            const low_ir_ins_t *in = &d->code[k];
            if ((in->w == IRW_BR || in->w == IRW_BRZ) && in->a <= (proven_i64)k) ok = false;   // 역방향 분기(루프) 배제
            else if (in->w != IRW_CALL && !low_ir_word_safe(in)) ok = false;
        }
        loc_ok[i] = ok;
        vis[i] = 0;
        notrap[i] = false;
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        notrap[i] = ir_notrap_dfs(ir, i, loc_ok, vis, notrap);
}
