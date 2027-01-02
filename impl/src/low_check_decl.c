// low_check_decl.c — scope, returns, clauses, traits, visibility, entry, unsafe, comptime, concurrency checks (see low_check_priv.h).
#include "low_check_priv.h"

// ★ 지역 바인더(var/let/for)가 최상위 이름을 가리는가.
static void ck_no_shadow(low_check_result_t *out, const low_cst_t *nd,
                         const proven_u8str_view_t *top, proven_size_t ntop) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[1]->kind == LOW_CST_ATOM) {
        proven_u8str_view_t h = nd->kids[0]->tok.lex;
        if (veq(h, "var") || veq(h, "let") || veq(h, "for")) {
            proven_u8str_view_t nm = nd->kids[1]->tok.lex;
            ck_plain_name(out, nm, "local", nd->kids[1]->tok.line);   // ★ 지역도 맨 이름이다
            // ★★★ **지역이 빌트인을 가리는 것은 아무도 안 막고 있었다.**
            //   `E-NAME-BUILTIN` 은 **최상위 선언만** 지켰다. 그래서 `var len be u8 3 .` 이
            //   `== check: ok ==` 였다. 그런데 이것이 바로 RFC-0046 이 **P1(무음 재괄호)** 로
            //   지목한 그 자리다:
            //       f len data      ← len 이 프렐류드(arity 1) 냐 지역(arity 0) 이냐로
            //                         **같은 글자가 두 개의 다른 나무**가 된다
            //   ★ 최상위 이름은 E-NAME-SHADOW 가 막고 있었는데(그래서 op 가림은 안전했다),
            //     **빌트인만 구멍이었다.** 하류의 타입 검사가 우연히 잡아 준 것뿐이다.
            //   ⇒ 머리/원자 비트를 **전역적으로 유일하게** 만든다. 그러면 구조가 Γ 에
            //     흔들리지 않는다 — 문법을 안 바꾸고 P1 의 마지막 조각을 닫는다.
            if (low_ir_is_builtin_name(nm) || ck_effect_word(nm))
                emit(out, "E-NAME-BUILTIN",
                     "a local takes the name of a CORE OP. The namespace is FLAT (no shadowing), "
                     "so this name now means two things — and which one it means decides how the "
                     "SENTENCE IS BRACKETED: `f len data` reads as `f(len(data), …)` if `len` is the "
                     "builtin (arity 1) and as `f(len, data)` if it is your local (arity 0). Same "
                     "letters, different tree, no error. That is RFC-0046 P1. Rename the local",
                     nd->kids[1]->tok.line);
            for (proven_size_t i = 0; i < ntop; i++)
                if (proven_u8str_view_eq(top[i], nm)) {
                    emit(out, "E-NAME-SHADOW",
                         "a local binding takes the name of a top-level declaration — the namespace "
                         "is FLAT (SPEC: no shadowing), so this does not shadow it cleanly: the "
                         "resolver silently picks one of the two. Rename the local",
                         nd->kids[1]->tok.line);
                    break;
                }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_no_shadow(out, nd->kids[i], top, ntop);
}

// ═══ **가림 전면 금지** · **낱말은 이름이 아니다** (SPEC-002 §2.10 · 부록 K · WO-0074) ═══
//
// ★★★ 정본은 *"겹치는 scope 에서 동명 재바인딩 금지 → 한 이름이 한 scope 에서 정확히 한 대상"*
//   이라 적었는데, 도구는 **둘만** 막고 있었다(모듈 이름 · 내장 op 이름). 매개변수를 가리는 것,
//   같은 블록에서 같은 이름을 두 번 묶는 것, 안쪽 블록이 바깥 지역을 가리는 것은 **통과했다.**
//   ⇒ 정본이 도구보다 넓게 말하는 상태였고, 그것이 이 저장소가 가장 싫어하는 모양이다
//     (**검사되지 않는 중복**). 소유자 결정(2026-08-24): **도구를 정본에 맞춘다.**
//
// ★★ `ck_no_shadow` 는 나무를 **평평하게** 훑는다 — 그래서 범위를 물을 수가 없었다.
//   여기서는 **블록 깊이를 들고** 훑는다: `do … end` 에 들어갈 때 깊이가 늘고, 나올 때
//   그 깊이에서 묶인 이름들을 **버린다**. 그래야 *"바깥을 가렸다"* 와 *"같은 블록에서 두 번"* 을
//   갈라 말할 수 있다 — 사람에게 그 둘은 다른 실수다.
//
// ★ **낱말**(`match` · `return` · `while` …)을 이름으로 **선언하는 것**도 여기서 막는다.
//   전에는 선언이 통과하고 **쓸 때** `E-IR-UNSUP`("S5 코어 밖의 원자")로 막혔는데, 그 말은
//   *"낱말을 이름으로 썼다"* 를 **말하지 않는다**. 원인을 짚지 않는 진단은 진단이 아니다.
//   (같은 부류를 이미 `E-NAME-BUILTIN` 이 제대로 하고 있다 — 낱말도 같은 대접을 받는다.)
#define CK_MAXBIND 256
typedef struct { proven_u8str_view_t nm; proven_size_t depth; proven_u32 line; } ck_scb_t;

static void ck_name_decl(low_check_result_t *out, const low_cst_t *na,
                         ck_scb_t *b, proven_size_t *n, proven_size_t depth,
                         const proven_u8str_view_t *params, proven_size_t nparams) {
    proven_u8str_view_t nm = na->tok.lex;
    if (na->tok.kw != LOW_KW_NONE) {
        emit(out, "E-NAME-KEYWORD",
             "a KEYWORD is used as a name. The reserved words (annex A.1) are not identifiers: they are "
             "how the reader tells structure from data at a glance. Declaring `let match … .` "
             "used to be accepted here and to fail only where the name was USED, with a message "
             "that never said why. Rename the binding",
             na->tok.line);
        return;   // 낱말이면 여기까지 — 가림까지 겹쳐 말하면 소음이다
    }
    for (proven_size_t i = 0; i < nparams; i++)
        if (proven_u8str_view_eq(params[i], nm)) {
            emit(out, "E-NAME-SHADOW",
                 "a local binding takes the name of a PARAMETER of the same op. The namespace is "
                 "FLAT (no shadowing) — from here on the same letters mean the new "
                 "binding, and a reader who saw the signature will read the wrong value. "
                 "Rename the local",
                 na->tok.line);
            return;
        }
    for (proven_size_t i = *n; i > 0; i--)
        if (proven_u8str_view_eq(b[i - 1].nm, nm)) {
            if (b[i - 1].depth == depth)
                emit(out, "E-NAME-SHADOW",
                     "the same name is bound TWICE in the same block. One name means exactly one "
                     "thing in one scope — a second binding does not replace the "
                     "first, it makes the letters ambiguous to the reader. Rename one of them",
                     na->tok.line);
            else
                emit(out, "E-NAME-SHADOW",
                     "an inner block binds a name that is already bound OUTSIDE it. The namespace "
                     "is FLAT (no shadowing) — the outer value is still alive and "
                     "the same letters now point at a different one. Rename the inner binding",
                     na->tok.line);
            return;
        }
    if (*n < CK_MAXBIND) { b[*n].nm = nm; b[*n].depth = depth; b[*n].line = na->tok.line; (*n)++; }
}

bool ck_atom(const low_cst_t *n);   // ★ 아래 정의를 앞당겨 쓴다

// ★★★★★ **붙은 점 필드 접근을 여기서도 문다** (2026-08-25 · 소유자 결정).
//   하강(`ir_glued_local`)에도 같은 판정이 있는데, 거기는 **제네릭 op 안을 못 본다** —
//   `comptime` op 은 쓰이는 자리에서만 실체화되므로 라이브러리를 홀로 검사하면 그 몸이
//   낮아지지 않는다(실측: `lib/mapgen.low` 의 자리들이 안 보였다).
//   ⇒ 검사층은 **모든 op 의 몸을 한 번은 훑는다.** 그래서 여기 두면 제네릭도 걸린다.
//   ★ 판정 기준은 하강과 **같다**: 첫 마디가 **지역/파라미터**면 필드 접근이다.
//     모듈 한정·변형 이름·선언 이름은 지역이 아니므로 여기 안 걸린다.
static bool ck_is_bound(const ck_scb_t *b, proven_size_t n, proven_u8str_view_t nm,
                        const proven_u8str_view_t *params, proven_size_t nparams) {
    for (proven_size_t i = 0; i < nparams; i++)
        if (proven_u8str_view_eq(params[i], nm)) return true;
    for (proven_size_t i = 0; i < n; i++)
        if (proven_u8str_view_eq(b[i].nm, nm)) return true;
    return false;
}

static void ck_glued_field(low_check_result_t *out, const low_cst_t *nd,
                           const ck_scb_t *b, proven_size_t n,
                           const proven_u8str_view_t *params, proven_size_t nparams) {
    if (!ck_atom(nd) || nd->tok.kind != LOW_TOK_IDENT) return;
    proven_u8str_view_t v = nd->tok.lex;
    proven_size_t dot = 0;
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == '.') { dot = i; break; }
    if (!dot || dot + 1 >= v.size) return;
    proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
    if (!ck_is_bound(b, n, head, params, nparams)) return;   // 모듈·변형·선언 이름이다
    char nb[160]; proven_size_t nn = low_bcopy(nb, sizeof nb, v.ptr, v.size);
    char sp[160]; proven_size_t sn = low_bcopy(sp, sizeof sp, nb, nn);
    for (proven_size_t z = 0; z < sn; z++) if (sp[z] == '.') sp[z] = ' ';
    if (getenv("LOW_LIST_GLUED2")) { low_fpf(low_stderr(), "GLUED2\t{}\t{}\t(field {})\n",
                                            PROVEN_ARG((unsigned)((unsigned)nd->tok.line)), proven_arg_cstr(nb), proven_arg_cstr(sp)); return; }
    if (getenv("LOWENT_ALLOW_GLUED_FIELD")) return;   // ★ 되돌릴 문 (기본은 거절)
    emit_at(out, "E-FIELD-GLUED",
            "glued-dot field access is gone — write `(field <value> <name>…)` instead. One "
            "meaning gets one spelling: the dot still means module qualification (`mod.name`), "
            "a variant name (`err.too_short`) and a type-associated declaration (`fn pt.twice`), "
            "so a fourth meaning made the same letters mean four things. `field` chains: "
            "`(field o i z)`", nd);
    {   // ★ 그 이름을 **detail 에 복사**해 둔다 — 진단이 어느 것인지 스스로 말하게.
        low_diag_t *last = (low_diag_t *)out->diags.data + (out->diags.len - 1);
        low_bfmt(last->detail, sizeof last->detail, "`{}` → `(field {})`", proven_arg_cstr(nb), proven_arg_cstr(sp));
    }
}

static void ck_scope_walk(low_check_result_t *out, const low_cst_t *nd,
                          ck_scb_t *b, proven_size_t *n, proven_size_t depth,
                          const proven_u8str_view_t *params, proven_size_t nparams) {
    if (!nd) return;
    ck_glued_field(out, nd, b, *n, params, nparams);
    // ★★ `for` 의 이름은 **그 루프 안에서만** 산다(정본 §6.5.4 (5)) — 루프를 다 훑으면 내려놓는다 (2026-10-03).
    //   전에는 바깥 블록 깊이에 올려 두고 그 블록이 끝날 때까지 들고 있어서, 앞 루프가 끝난 뒤 같은 이름으로 새 루프를
    //   여는 것(`for x mut a do … end` 다음 `for x mut b do … end`)을 «바깥 이름을 가렸다» 로 거절했다. 몸 안에서 같은
    //   이름을 다시 묶는 것은 여전히 가림이다 — 이름은 몸을 훑는 동안 살아 있다.
    proven_size_t before_for = *n;
    bool is_for = false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[1]->kind == LOW_CST_ATOM) {
        proven_u8str_view_t h = nd->kids[0]->tok.lex;
        is_for = veq(h, "for");
        if (veq(h, "var") || veq(h, "let") || is_for)
            ck_name_decl(out, nd->kids[1], b, n, depth, params, nparams);
    }
    proven_size_t d = depth + (nd->kind == LOW_CST_BLOCK ? 1 : 0);
    proven_size_t mark = *n;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_scope_walk(out, nd->kids[i], b, n, d, params, nparams);
    if (nd->kind == LOW_CST_BLOCK) *n = mark;   // 블록을 나가면 그 안의 이름은 사라진다
    if (is_for) *n = before_for;                // 루프를 나가면 그 셈·원소 이름도 사라진다
}

// ═══ **모든 길이 값을 돌려주는가** (RFC-0019 G-TOTAL · WO-0074) ═══════════════
//
// ★★★ 값을 낸다고 적어 놓고 어떤 길에 `return` 이 없으면, 도구가 **0 을 채워 넣었다** —
//   그리고 그 0 은 **소스 어디에도 없다**. 이 언어는 미정의 동작을 없앴다고 말하는데,
//   여기서는 저자가 안 쓴 값을 조용히 내보내고 있었다(PRINCIPLES.md §0 의 의미 엔트로피).
//
// ★★ 검사는 **갈래를 빠짐없이 적은 `match`** 를 값을 내는 것으로 인정해야 한다. 안 그러면
//   옳은 프로그램이 깨진다(실측: 코퍼스의 세 자리가 전부 그 모양이었다). `match` 가
//   빠짐없다는 것은 이미 `E-MATCH-INEXHAUSTIVE` 가 따로 지키므로, 여기서는 **모든 갈래가
//   값을 내는가**만 물으면 된다.
//
// ★ 여기서 세는 것은 **문장의 모양**이지 값이 아니다 — 조건이 참인지 거짓인지는 안 본다.
//   그래서 이 검사는 **보수적이다**: 통과시키면 확실히 안전하고, 막을 때 사람이 `return` 을
//   한 줄 더 적으면 된다. 조건을 따져 "여기는 못 온다"고 우기는 쪽이 위험하다.
static bool ck_blk_returns(const low_cst_t *blk);

// `break` 가 `depth` 겹의 되풀이를 벗어나는가 — `break` 는 한 겹, `break N` 은 N 겹이다.
static bool ck_breaks_out(const low_cst_t *nd, proven_size_t depth) {
    if (!nd || nd->kind == LOW_CST_ATOM) return nd && nd->tok.kw == LOW_KW_BREAK && depth == 1;
    if (nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0])) {
        low_kw_t k = nd->kids[0]->tok.kw;
        if (k == LOW_KW_BREAK) {
            proven_size_t n = 1;
            if (nd->nkids > 1) {
                if (!ck_atom(nd->kids[1]) || nd->kids[1]->tok.kind != LOW_TOK_NUMBER) return true;   // 모르는 꼴이면 벗어난다고 본다
                n = 0;
                for (proven_size_t q = 0; q < nd->kids[1]->tok.lex.size; q++) {
                    proven_u8 d = nd->kids[1]->tok.lex.ptr[q];
                    if (d < '0' || d > '9' || n > 1000) return true;
                    n = n * 10 + (proven_size_t)(d - '0');
                }
            }
            return n >= depth;
        }
        if (k == LOW_KW_WHILE || k == LOW_KW_FOR) depth++;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_breaks_out(nd->kids[i], depth)) return true;
    return false;
}

static bool ck_stmt_returns(const low_cst_t *f) {
    if (!f) return false;
    if (f->kind == LOW_CST_BLOCK) return ck_blk_returns(f);
    // ★ 묶음(`( … )`)과 합성 묶음은 **속을 그대로 본다** — 파서가 머리 표시·메서드를 위해
    //   만든 GROUP 이 그 안에 옮겨진 문장을 품고 있을 수 있다(아래 ★★★★ 참조).
    if (f->kind == LOW_CST_GROUP) {
        for (proven_size_t i = 0; i < f->nkids; i++)
            if (ck_stmt_returns(f->kids[i])) return true;
        return false;
    }
    if (f->kind != LOW_CST_FORM || !f->nkids || !ck_atom(f->kids[0])) return false;
    low_kw_t k = f->kids[0]->tok.kw;
    if (k == LOW_KW_RETURN) return true;
    // ★ `while true do … end .` 에 그 되풀이를 벗어나는 `break` 가 없으면 뒤에 닿는 길이 없다(정본 §6.5.11 (1a) · 2026-12-29 소유자 «4가»).
    //   조건은 글자 그대로의 `true` 만 본다 — 셈해야 참인 조건은 아니다. 값을 내는 길은 몸 안의 `return` 이고, 그것은 저마다 검사된다.
    if (k == LOW_KW_WHILE && f->nkids == 3 && f->kids[2]->kind == LOW_CST_BLOCK) {
        const low_cst_t *c = f->kids[1];
        while (c->kind != LOW_CST_ATOM && c->nkids == 1) c = c->kids[0];
        if (ck_atom(c) && c->tok.kw == LOW_KW_TRUE) return !ck_breaks_out(f->kids[2], 1);
    }
    if (k == LOW_KW_MATCH) {
        const low_cst_t *arms = f->kids[f->nkids - 1];
        if (arms->kind != LOW_CST_BLOCK || !arms->nkids) return false;
        bool any = false;
        for (proven_size_t q = 0; q < arms->nkids; q++) {
            const low_cst_t *arm = arms->kids[q];
            if (arm->kind != LOW_CST_FORM || !arm->nkids || !ck_atom(arm->kids[0]) ||
                arm->kids[0]->tok.kw != LOW_KW_CASE) continue;
            any = true;
            if (!ck_stmt_returns(arm->kids[arm->nkids - 1])) return false;   // 한 갈래라도 안 내면 아니다
        }
        return any;
    }
    if (k == LOW_KW_IF) {
        proven_size_t b = f->nkids;
        for (proven_size_t z = 1; z < f->nkids; z++)
            if (f->kids[z]->kind == LOW_CST_BLOCK) { b = z; break; }
        if (b == f->nkids || b + 1 >= f->nkids) return false;   // else 가 없으면 빠져나가는 길이 있다
        return ck_stmt_returns(f->kids[b]) && ck_stmt_returns(f->kids[b + 1]);
    }
    // `unsafe do … end` · `region … do … end` · `borrow … do … end` · `task_group … do … end` 처럼 **꼭 한 번 도는** 몸은 그 몸을 따른다.
    //   그 블록이 어디 달려 오는지는 폼마다 다르므로 찾아서 본다.
    if (k == LOW_KW_UNSAFE || (k == LOW_KW_NONE && (veq(f->kids[0]->tok.lex, "region") || veq(f->kids[0]->tok.lex, "borrow") ||
                                                    veq(f->kids[0]->tok.lex, "task_group")))) {
        for (proven_size_t z = 1; z < f->nkids; z++) {
            const low_cst_t *c = f->kids[z];
            if (c->kind == LOW_CST_BLOCK && ck_blk_returns(c)) return true;
            if (c->kind == LOW_CST_FORM)                        // `region r (frame do … end)` — 블록이 이름의 폼에 달려 온다
                for (proven_size_t y = 1; y < c->nkids; y++)
                    if (c->kids[y]->kind == LOW_CST_BLOCK && ck_blk_returns(c->kids[y])) return true;
        }
        return false;
    }
    // ★★★ 2026-12-29 (W-20261229-1504) — 여기서 모든 문장의 자식으로 내려가 `return` 을 찾고 있었다(점을 먹는 합성 머리 `.f` 를 위해 2026-08-25 에 둔 것).
    //   그래서 `while c do return 1 . end` 만 있는 op 이 통과했고, 한 바퀴도 안 돌면 **적은 적 없는 0** 이 나갔다. 그 머리는 없어졌으므로(RFC-0113 R3) 내려가지 않는다.
    return false;   // while · guard · 그 밖의 문장은 빠져나가는 길이 있다
}

static bool ck_blk_returns(const low_cst_t *blk) {
    if (!blk) return false;
    for (proven_size_t i = 0; i < blk->nkids; i++)
        if (ck_stmt_returns(blk->kids[i])) return true;   // 뒤는 죽은 코드다
    return false;
}

// 이 op 이 **값을 낸다고 적었는가** — `output <타입>` 이 있고 그 타입이 `void` 가 아닌가.
//   ★ 인라인 asm op 은 빼 준다: 몸이 **기계 명령**이고 값은 `out reg r` 이 낸다 —
//     `return` 문장이 없는 것이 정상이다(RFC-0041). 실측으로 걸려서 알았다.
static bool ck_op_yields_value(const low_cst_t *f) {
    for (proven_size_t j = 1; j < f->nkids; j++)
        if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "asm")) return false;
    for (proven_size_t j = 1; j + 1 < f->nkids; j++)
        if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "output")) {
            const low_cst_t *t = f->kids[j + 1];
            if (ck_atom(t) && veq(t->tok.lex, "void")) return false;
            return true;
        }
    return false;
}

// ★ W-20261227-1943 — 값을 내는 op 의 몸이 **`match` 로 끝나는가**(`if … else` 의 갈래 끝도 본다). 그런 op 은 모든 갈래가 이미 돌려줬으므로
//   (`E-RETURN-PARTIAL`) 몸의 끝에 닿지 않는다. 하강이 그 자리에 «0 을 돌려준다» 를 내면 뒤끝은 종류가 다른 돌려주기로 읽고 느린 경로로 보낸다.
static bool ck_tail_match(const low_cst_t *f) {
    if (!f || !f->nkids) return false;
    if (f->kind == LOW_CST_BLOCK) return ck_tail_match(f->kids[f->nkids - 1]);
    if (f->kind != LOW_CST_FORM || !ck_atom(f->kids[0])) return false;
    if (f->kids[0]->tok.kw == LOW_KW_MATCH || f->kids[0]->tok.kw == LOW_KW_WHILE) return true;   // `while` 은 `ck_blk_returns` 가 받은 끝나지 않는 것뿐이다
    if (f->kids[0]->tok.kw != LOW_KW_IF) return false;
    for (proven_size_t i = 1; i < f->nkids; i++)
        if (f->kids[i]->kind != LOW_CST_ATOM && ck_tail_match(f->kids[i])) return true;
    return false;
}
bool low_op_ends_in_match(const low_cst_t *f, const low_cst_t *body) {
    return body && ck_op_yields_value(f) && ck_tail_match(body) && ck_blk_returns(body);
}

// ★★★ **한 op 의 이름들을 본다** — 최상위 op 만 보던 것을 함수로 뽑아 **액터 안까지** 부른다.
//   ☞ 실측(2026-08-24, WO-0074): `actor` 안의 `fn`/`proc` 은 이 검사들이 **아예 안 보고 있었다**
//     — 새로 넣은 가림 검사도, 원래 있던 `E-NAME-BUILTIN`·`E-NAME-SHADOW` 도 그랬다.
//     최상위 폼만 훑었기 때문이다. **안 보는 자리는 통과하는 자리와 구별되지 않는다.**
static void ck_op_names(low_check_result_t *out, const low_cst_t *f,
                        const proven_u8str_view_t *mine, proven_size_t nmine) {
    const low_cst_t *blk = NULL;
    for (proven_size_t z = f->nkids; z > 0; z--)
        if (f->kids[z - 1]->kind == LOW_CST_BLOCK) { blk = f->kids[z - 1]; break; }
    if (!blk) return;
    ck_no_shadow(out, blk, mine, nmine);
    // ★ 범위를 따지는 한 벌 더 — 매개변수를 모아서 준다(WO-0074).
    //   ☞ 매개변수 이름 자체도 낱말이면 안 된다: 여기서 함께 본다.
    proven_u8str_view_t ps[LOW_MAX_PARAMS];
    proven_size_t np = 0;
    for (proven_size_t j = 1; j + 1 < f->nkids; j++)
        if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "input")) {
            proven_size_t k = j + 1;
            while (k + 1 < f->nkids && ck_atom(f->kids[k]) &&
                   (veq(f->kids[k]->tok.lex, "comptime") || veq(f->kids[k]->tok.lex, "mut"))) k++;
            if (!ck_atom(f->kids[k])) continue;
            if (f->kids[k]->tok.kw != LOW_KW_NONE)
                emit(out, "E-NAME-KEYWORD",
                     "a KEYWORD is used as a PARAMETER name. The reserved words (annex A.1) are not "
                     "identifiers — rename the parameter",
                     f->kids[k]->tok.line);
            else if (np < LOW_MAX_PARAMS) { ps[np++] = f->kids[k]->tok.lex; LOW_HWM("check:params", np, LOW_MAX_PARAMS); }
        }
    ck_scb_t binds[CK_MAXBIND];
    proven_size_t nb = 0;
    ck_scope_walk(out, blk, binds, &nb, 0, ps, np);
    if (ck_op_yields_value(f) && !ck_blk_returns(blk)) {
        ck_cur_form = f;   // ★ 진단에 **파일 이름**을 싣는다(결함 노트 #48)
        emit(out, "E-RETURN-PARTIAL",
             "this op says it OUTPUTS a value, but some path through its body reaches the end "
             "without a `return`. Until now the tool quietly returned 0 there — a value that "
             "appears NOWHERE in your source (RFC-0019 G-TOTAL). Give every path a `return`, or "
             "say `output void` if it really produces nothing. An exhaustive `match` whose every "
             "arm returns counts as returning",
             f->line);
    }
}

// ★ 액터·트레이트 몸 안의 op 까지 내려가며 위를 부른다.
void ck_op_names_deep(low_check_result_t *out, const low_cst_t *nd,
                             const proven_u8str_view_t *mine, proven_size_t nmine) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0])) {
        low_kw_t k = nd->kids[0]->tok.kw;
        if (k == LOW_KW_FN || k == LOW_KW_PROC) { ck_op_names(out, nd, mine, nmine); return; }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_op_names_deep(out, nd->kids[i], mine, nmine);
}

// ── 계약 절의 **이름은 무언가를 가리켜야 한다** (PRINCIPLES.md §0) ────────────────
// `tests`·`access`·`parallel` 은 이름을 적는다. 그런데 그 이름이 아무것도 가리키지 않아도
// 조용히 통과했다 — 존재하지 않는 op, 존재하지 않는 파라미터를 적어도 됐다.
// **선언된 중복인데 아무도 교차 검사하지 않는다.** 그것이 곧 엔트로피다.
static bool ck_is_param(const low_cst_t *f, proven_u8str_view_t name) {
    for (proven_size_t j = 2; j + 1 < f->nkids; j++)
        if (f->kids[j]->kind == LOW_CST_ATOM && veq(f->kids[j]->tok.lex, "input") &&
            f->kids[j + 1]->kind == LOW_CST_ATOM &&
            proven_u8str_view_eq(f->kids[j + 1]->tok.lex, name)) return true;
    return false;
}
bool ck_is_op(const low_opinfo_t *tab, proven_size_t n, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < n; i++)
        if (proven_u8str_view_eq(tab[i].name, name)) return true;
    return false;
}
static bool ck_access_mode(proven_u8str_view_t v) {   // SPEC-002 §부록 K 의 7가지
    return veq(v, "sequential") || veq(v, "random") || veq(v, "streaming") || veq(v, "tiled") ||
           veq(v, "read_mostly") || veq(v, "write_only") || veq(v, "shared_read");
}
bool ck_clause_word(proven_u8str_view_t v) { return low_is_clause_word(v); }  // ★ 하나의 어휘

// ★ `access` 의 두 모드는 **스케줄링 힌트가 아니라 읽기/쓰기 규율**이다:
//     shared_read — 이 op 은 그 자리에 **쓰면 안 된다**(공유해서 읽는다는 뜻이니까)
//     write_only  — 이 op 은 그 자리를 **읽으면 안 된다**
//   나머지(sequential/random/streaming/tiled/read_mostly)는 커널 스케줄 힌트라 아직 의미가 없다.
//   ⇒ **지금 강제할 수 있는 것은 지금 강제한다.** 못 하는 것만 W-NOT-YET 로 말한다.
//     (그 둘을 한 덩어리로 "아직" 이라고 하면, 잡을 수 있는 거짓말을 놓친다.)
// ★★ **호출자 저장소에 쓰면 `state` 다** (결함 노트 #4 · #16 · #63, 2026-09-16).
//   `mut`/`mut_ref` 매개변수와 `collect into <매개변수>` 는 **부르는 쪽이 보는 자리**에 쓴다.
//   순수성 쪽(E-EFFECT-PURITY)은 그것을 이미 그렇게 판정하는데 효과 계수는 안 세어,
//   같은 몸을 `proc … effects state .` 로 적으면 «선언했는데 안 한다»(W-EFFECT-OVER)가 났다.
//   요구와 경고가 서로를 부정하면 둘 중 하나는 거짓말이다 — 한 판정으로 모은다.
bool ck_writes_place(const low_cst_t *nd, proven_u8str_view_t name);
bool ck_writes_name(const low_cst_t *nd, proven_u8str_view_t name);
bool ck_writes_caller_storage(const low_cst_t *f) {
    if (!f) return false;
    low_op_header_t h = low_op_header(f);
    if (!h.body) return false;
    for (proven_size_t q = 0; q < h.np; q++) {
        bool mut_like = h.p[q].is_mut;
        for (proven_size_t k2 = h.p[q].ts; k2 < h.p[q].te && k2 < f->nkids; k2++)
            if (f->kids[k2]->kind == LOW_CST_ATOM &&
                (veq(f->kids[k2]->tok.lex, "mut_ref") || veq(f->kids[k2]->tok.lex, "mut")))
                mut_like = true;
        if (!mut_like) continue;
        if (ck_writes_place(h.body, h.p[q].name) || ck_writes_name(h.body, h.p[q].name)) return true;
    }
    return false;
}

// ★ **이름에 직접 쓰는가** — `set v expr v + 1 . .`
//   `ck_writes_place` 는 `set (index X …)` 처럼 **장소를 거친** 쓰기만 본다(`mut` 파라미터가
//   그 모양이다). 그런데 **액터 상태는 이름에 바로 쓴다.** 그 서술어가 없어서 상태 쓰기가
//   순수성 검사에 **보이지 않았다** — `on` 이 1비트를 우회한 것과 겹쳐 **두 겹으로 안 보였다.**
bool ck_writes_name(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_SET && nd->kids[1]->kind == LOW_CST_ATOM &&
        proven_u8str_view_eq(nd->kids[1]->tok.lex, name)) return true;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_writes_name(nd->kids[i], name)) return true;
    return false;
}
bool ck_writes_place(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_SET && nd->kids[1]->kind == LOW_CST_GROUP &&
        nd->kids[1]->nkids == 1) {
        const low_cst_t *pl = nd->kids[1]->kids[0];
        if (pl->kind == LOW_CST_FORM && pl->nkids >= 2 && pl->kids[0]->kind == LOW_CST_ATOM &&
            pl->kids[1]->kind == LOW_CST_ATOM &&
            (veq(pl->kids[0]->tok.lex, "idx") || veq(pl->kids[0]->tok.lex, "field")) &&
            proven_u8str_view_eq(pl->kids[1]->tok.lex, name)) return true;
    }
    // ★★★ `collect into <자리>` 도 그 자리에 **쓴다** (결함 노트 #16, 2026-09-16). 호출자 저장소
    //   쓰기의 효과 판정이 세 갈래로 갈려 있었다: `mut slice` 원소 쓰기는 `state` 를 요구하고,
    //   `collect into` 는 세지 않으며(`effects state` 면 «선언했는데 안 한다»), `mut_ref` 는
    //   이름으로 쓰므로 아무도 안 봤다. 한 규칙으로 센다 — 쓰는 자리는 다 쓰는 것이다.
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "collect") && nd->kids[1]->kind == LOW_CST_ATOM &&
        veq(nd->kids[1]->tok.lex, "into") && nd->kids[2]->kind == LOW_CST_ATOM &&
        proven_u8str_view_eq(nd->kids[2]->tok.lex, name)) return true;
    // ★ RFC-0132 P3 — `copy <받는 쪽> <주는 쪽> .` 도 받는 쪽(이름 또는 `(subslice <이름> …)`)에 **쓴다**
    if (nd->kind == LOW_CST_FORM && nd->nkids == 3 && nd->kids[0]->kind == LOW_CST_ATOM && veq(nd->kids[0]->tok.lex, "copy")) {
        const low_cst_t *d = nd->kids[1];
        while (d->kind == LOW_CST_GROUP && d->nkids == 1) d = d->kids[0];
        if (d->kind == LOW_CST_FORM && d->nkids >= 2 && ck_atom(d->kids[0]) && veq(d->kids[0]->tok.lex, "subslice")) d = d->kids[1];
        if (ck_atom(d) && proven_u8str_view_eq(d->tok.lex, name)) return true;
    }
    // ★ `store <dst> <idx> <vec>`·`store_masked <dst> <idx> <vec> <mask>` (RFC-0040) 도 dst(첫 인자)에 **쓴다**
    //   — 관측적 순수성이 봐야 한다(fn 금지). masked store 는 켜진 lane 만 쓰지만 여전히 메모리 쓰기다.
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        (veq(nd->kids[0]->tok.lex, "store") || veq(nd->kids[0]->tok.lex, "store_masked")) &&
        nd->kids[1]->kind == LOW_CST_ATOM && proven_u8str_view_eq(nd->kids[1]->tok.lex, name)) return true;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_writes_place(nd->kids[i], name)) return true;
    return false;
}
// 읽기 — 쓰기의 **장소**(set 의 괄호 그룹) 안이 아닌 곳에 그 이름이 나오면 읽은 것이다.
static bool ck_reads_name(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) return proven_u8str_view_eq(nd->tok.lex, name);
    bool is_set_place = (nd->kind == LOW_CST_FORM && nd->nkids >= 3 &&
                         nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_SET);
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        if (is_set_place && i == 1) {
            // 장소 그룹: `(index s i)` — s 는 쓰기 대상이지만 **인덱스는 읽기**다.
            const low_cst_t *g = nd->kids[1];
            if (g->kind == LOW_CST_GROUP && g->nkids == 1) {
                const low_cst_t *pl = g->kids[0];
                for (proven_size_t q = 2; q < pl->nkids; q++)
                    if (ck_reads_name(pl->kids[q], name)) return true;
                continue;
            }
        }
        if (ck_reads_name(nd->kids[i], name)) return true;
    }
    return false;
}
// ★ RFC-0009 DET-3 — **결합적인 연산만 트리를 자유롭게 고를 수 있다.**
//   ★ assoc_shape_free (Qed): 결합적이면 트리 모양이 결과를 안 바꾼다.
//   ★ nonassoc_shape_matters (Qed): 결합적이지 않으면 **모양이 결과를 바꾼다.**
//   부동소수 덧셈은 결합적이지 않다 ⇒ 쪼개면 결과가 스케줄에 의존한다 ⇒ **거부한다.**
bool ck_assoc_op(proven_u8str_view_t v) {
    // ★ 2026-12-01 (결함 노트 parallel-split-answer-differs · RFC-0163-A · RFC-0165) — `mul` 을 뺐다: 멈추는 곱은 묶는 차례에 따라 멈추기도 하고
    //   0 이 되기도 한다((2^40 · 2^40) · 0 은 멈추고 2^40 · (2^40 · 0) 은 0). 부호 없는 `add` 와 돌아가는 `wrap_add`/`wrap_mul` 은 결합적이다.
    return veq(v, "add") || veq(v, "wrap_add") || veq(v, "wrap_mul") ||
           veq(v, "min") || veq(v, "max") ||
           veq(v, "bit_and") || veq(v, "bit_or") || veq(v, "bit_xor");
}

static void ck_collect_group_atoms(const low_cst_t *nd, proven_u8str_view_t *out,
                                   proven_size_t *n, proven_size_t max) {
    if (!nd || *n >= max) return;
    if (nd->kind == LOW_CST_ATOM) {
        if (nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE) out[(*n)++] = nd->tok.lex;
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_collect_group_atoms(nd->kids[i], out, n, max);
}
int ck_param_idx_of(const low_op_header_t *h, proven_u8str_view_t name) {
    for (proven_size_t q = 0; q < h->np; q++)
        if (proven_u8str_view_eq(h->p[q].name, name)) return (int)q;
    return -1;
}
static bool ck_param_is_scalar_only(const low_cst_t *f, proven_u8str_view_t name) {
    low_op_header_t h = low_op_header(f);
    int q = ck_param_idx_of(&h, name);
    if (q < 0) return false;
    const low_param_t *p = &h.p[q];
    if (p->is_view || p->is_mut || p->is_uptr || p->core >= f->nkids || !ck_atom(f->kids[p->core])) return false;
    return p->core + 1 == p->te && ck_type_word_scalar(f->kids[p->core]->tok.lex) &&
           !veq(f->kids[p->core]->tok.lex, "self");
}
static bool ck_output_is_scalar_or_void(const low_cst_t *f) {
    low_op_header_t h = low_op_header(f);
    if (h.out_s >= h.out_e) return true;
    proven_size_t s = h.out_s;
    if (s + 1 < h.out_e && ck_atom(f->kids[s]) && ck_atom(f->kids[s + 1]) &&
        !veq(f->kids[s]->tok.lex, "slice") && !veq(f->kids[s]->tok.lex, "option") &&
        !veq(f->kids[s]->tok.lex, "result") && !veq(f->kids[s]->tok.lex, "mut") &&
        !veq(f->kids[s]->tok.lex, "owned") && !veq(f->kids[s]->tok.lex, "view") &&
        !veq(f->kids[s]->tok.lex, "ref") && !veq(f->kids[s]->tok.lex, "mut_ref") &&
        !veq(f->kids[s]->tok.lex, "array") && !veq(f->kids[s]->tok.lex, "vec"))
        s++;   // named output <name> <type>
    if (s + 1 == h.out_e && ck_atom(f->kids[s])) {
        proven_u8str_view_t t = f->kids[s]->tok.lex;
        return veq(t, "void") || (ck_type_word_scalar(t) && !veq(t, "self"));
    }
    return false;
}
bool ck_has_disjoint(const low_cst_t *form, proven_u8str_view_t a, proven_u8str_view_t b) {
    if (!form) return false;
    for (proven_size_t i = 2; i < form->nkids; i++) {
        if (form->kids[i]->kind == LOW_CST_BLOCK) break;
        if (!ck_atom(form->kids[i]) || !veq(form->kids[i]->tok.lex, "disjoint")) continue;
        if (i + 2 < form->nkids && ck_atom(form->kids[i + 1]) && ck_atom(form->kids[i + 2]) &&
            !ck_clause_word(form->kids[i + 1]->tok.lex) && !ck_clause_word(form->kids[i + 2]->tok.lex)) {
            proven_u8str_view_t x = form->kids[i + 1]->tok.lex, y = form->kids[i + 2]->tok.lex;
            if ((proven_u8str_view_eq(x, a) && proven_u8str_view_eq(y, b)) ||
                (proven_u8str_view_eq(x, b) && proven_u8str_view_eq(y, a)))
                return true;
        }
    }
    return false;
}
void ck_parse_origin_mask(const low_cst_t *f, const low_op_header_t *h,
                                 unsigned long long *mask_out, bool *has_origin) {
    *mask_out = 0; *has_origin = false;
    if (!f || !h) return;
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (f->kids[i]->kind == LOW_CST_BLOCK) break;
        if (!ck_atom(f->kids[i]) || !veq(f->kids[i]->tok.lex, "origin")) continue;
        *has_origin = true;
        for (proven_size_t j = i + 1; j < f->nkids; j++) {
            if (f->kids[j]->kind != LOW_CST_ATOM || ck_clause_word(f->kids[j]->tok.lex)) break;
            int idx = ck_param_idx_of(h, f->kids[j]->tok.lex);
            if (idx >= 0 && idx < 63) *mask_out |= (1ull << (unsigned)idx);
        }
    }
}
void ck_parse_scoped_eff(const low_cst_t *f, const low_op_header_t *h,
                                unsigned long long *alloc_mask, bool *has_unscoped_alloc,
                                unsigned long long *state_mask, bool *has_unscoped_state) {
    *alloc_mask = 0; *has_unscoped_alloc = false;
    *state_mask = 0; *has_unscoped_state = false;
    if (!f || !h) return;
    for (proven_size_t i = h->eff_s; i < h->eff_e && i < f->nkids; i++) {
        if (!ck_atom(f->kids[i])) continue;
        proven_u8str_view_t a = f->kids[i]->tok.lex;
        bool is_al = veq(a, "alloc"), is_st = veq(a, "state");
        if (!is_al && !is_st) continue;
        if (i + 1 < h->eff_e && f->kids[i + 1]->kind == LOW_CST_GROUP) {
            proven_u8str_view_t ps[16]; proven_size_t np = 0;
            ck_collect_group_atoms(f->kids[i + 1], ps, &np, 16);
            for (proven_size_t q = 0; q < np; q++) {
                int idx = ck_param_idx_of(h, ps[q]);
                if (idx >= 0 && idx < 63) {
                    if (is_al) *alloc_mask |= (1ull << (unsigned)idx);
                    else *state_mask |= (1ull << (unsigned)idx);
                }
            }
            i++;
        } else {
            if (is_al) *has_unscoped_alloc = true;
            else *has_unscoped_state = true;
        }
    }
}
void ck_clause_names(low_check_result_t *out, const low_cst_t *f,
                            const low_opinfo_t *tab, proven_size_t nops,
                            proven_u8str_view_t modname) {
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (f->kids[i]->kind != LOW_CST_ATOM) continue;
        proven_u8str_view_t w = f->kids[i]->tok.lex;

        if (veq(w, "tests")) {                    // tests N* — 각 N 은 **존재하는 op** 여야 한다
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind != LOW_CST_ATOM) break;
                if (ck_clause_word(f->kids[j]->tok.lex)) break;
                if (!ck_is_op(tab, nops, f->kids[j]->tok.lex))
                    emit(out, "E-CONTRACT-UNDEF",
                         "the `tests` clause names an op that does not exist", f->line);
            }
        } else if (veq(w, "using")) {
            // ★★★★ RFC-0112 D8 — `using` 절은 **단형화 앞에서** 첫 실행 입력으로 바꿔 적힌다(`low_using.c`). 검사기에
            //   절이 남아 있다면 그 패스가 돌지 않은 것이다 — 나무를 끄는 대조 스위치(`--flat`)가 그렇다. 조용히
            //   «입력 하나 모자란 op» 로 검사하면 엉뚱한 진단이 나므로 여기서 말한다.
            emit(out, "E-USING-UNRESOLVED",
                 "this op still carries a `use` clause at check time, so the allocator was never threaded in. "
                 "`use` is resolved on the TREE, before monomorphisation; the `--flat` contrast switch does not "
                 "build the tree. Check without `--flat` (RFC-0112 D8)", f->line);
        } else if (veq(w, "effects")) {          // ★ effect 어휘는 닫혀 있다
            // ★★ **effect 절 위생** (RFC-0057 E2·E3, DECISION-0009) — 형제 E1(UNDEF)·E4·E5 는 이미 섰다.
            //   effect 행은 **리스트가 아니라 집합**이다: 중복 원자(io io)도, `none` 과 실효과의 혼재
            //   (none io)도 조용히 통과하면 안 된다. 둘 다 독자가 "무시해도 되나?" 를 스스로 판단하게 만든다.
            proven_u8str_view_t eff[16]; proven_size_t neff = 0;
            bool has_none = false, has_real = false, dup_done = false;
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind == LOW_CST_GROUP) {
                    if (j == i + 1 || f->kids[j - 1]->kind != LOW_CST_ATOM ||
                        (!veq(f->kids[j - 1]->tok.lex, "alloc") && !veq(f->kids[j - 1]->tok.lex, "state"))) {
                        emit(out, "E-CONTRACT-UNDEF",
                             "parenthesized scope `(p)` in `effects` is only allowed after `alloc` or `state`", f->line);
                        continue;
                    }
                    proven_u8str_view_t ps[16]; proven_size_t np = 0;
                    ck_collect_group_atoms(f->kids[j], ps, &np, 16);
                    if (np == 0)
                        emit(out, "E-CONTRACT-UNDEF",
                             "`alloc(...)`/`state(...)` requires at least one parameter name", f->line);
                    for (proven_size_t q = 0; q < np; q++)
                        if (!ck_is_param_name(f, ps[q]))
                            emit(out, "E-CONTRACT-UNDEF",
                                 "`alloc(...)`/`state(...)` names something that is not a parameter of this op", f->line);
                    continue;
                }
                if (f->kids[j]->kind != LOW_CST_ATOM) break;
                proven_u8str_view_t a = f->kids[j]->tok.lex;
                if (ck_clause_word(a)) break;
                if (veq(a, "via")) { j++; continue; }        // ★ RFC-0112 D7 — `via <타입>` 은 원자가 아니다
                if (!effect_word_known(a))
                    emit(out, "E-EFFECT-UNDEF",
                         "unknown effect (the vocabulary is closed: none/alloc/heap/io/wait/concurrent/lock/"
                         "atomic/unsafe/device/page_fault/blocking/cancel/detach/panic/state) — "
                         "a typo here silently declares the op PURE", f->line);
                if (veq(a, "none")) has_none = true; else has_real = true;
                bool scoped_atom = (veq(a, "alloc") || veq(a, "state")) &&
                                   j + 1 < f->nkids && f->kids[j + 1]->kind == LOW_CST_GROUP;
                if (!scoped_atom) {
                    for (proven_size_t k = 0; k < neff && !dup_done; k++)
                        if (proven_u8str_view_eq(eff[k], a)) {
                            emit(out, "E-EFFECT-DUP",
                                 "an effect atom appears more than once in the `effects` clause — the row "
                                 "is a SET, not a list. A repeat says nothing the first one didn't, and "
                                 "the reader has to decide it's noise (RFC-0057 E3)", f->line);
                            const low_token_t dt = f->kids[j]->tok;
                            if (dt.line > 0 && dt.col > 0 && dt.lex.size > 0)
                                ck_last_set_edit(out, LOW_EDIT_CERTAIN, dt.line, dt.col,
                                                 dt.line, dt.col + (proven_u32)dt.lex.size, "");
                            dup_done = true;
                        }
                    if (neff < 16) eff[neff++] = a;
                }
            }
            if (has_none && has_real)
                emit(out, "E-EFFECT-NONE-MIX",
                     "`none` sits in the `effects` clause ALONGSIDE a real effect — `none` means this "
                     "op performs no effects, so it cannot co-occur with one. Say the effects, or say "
                     "none; not both (RFC-0057 E2)", f->line);
        } else if (veq(w, "invalidates")) {
            // ★★★★ RFC-0116 D4 I (소유자 결정, 2026-09-22) — `invalidates <입력> .` : «이 op 은 그 입력에서 나온 뷰를
            //   무효로 만든다»(블록을 돌려준다 · 자라며 옮긴다 · 되감는다). 이름 **하나**, 이 op 의 입력이어야 한다.
            proven_size_t n = 0; proven_u8str_view_t nm1 = { 0 }; bool bad = false;
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind != LOW_CST_ATOM || ck_clause_word(f->kids[j]->tok.lex)) break;
                if (f->kids[j]->tok.kind != LOW_TOK_IDENT) { bad = true; break; }
                if (n == 0) nm1 = f->kids[j]->tok.lex;
                n++;
            }
            if (bad || n != 1 || !ck_is_param_name(f, nm1))
                emit(out, "E-INVALIDATES-FORM",
                     "an `invalidates` clause names exactly ONE input of this op — the storage whose views the op "
                     "makes invalid (releases a block, grows and moves, rewinds): `invalidates p .` (RFC-0116 D4)", f->line);
        } else if (veq(w, "absorbs")) {
            // ★★★★★ RFC-0120 (소유자 결정 2026-09-23) — `absorbs machine <이름> .` : «처리기가 못 보는 일을
            //   **여기서 멈춘다**». 그 op 은 `unsafe` 를 시그니처에 싣지 않고, 몸 안에서 <이름> 이 `cap machine` 이 된다.
            //   ☞ 번짐 자체는 옳다(정본 §7.2.1(4)). 문제는 **멈추는 자리가 없다**는 것이었고, 그래서 `lib/` 의 asm 사용이 0 이었다.
            //   ★ 값으로 치르는 대가가 이 검사들이다 — 하나라도 빠지면 흡수는 성립하지 않는다.
            proven_size_t n = 0; proven_u8str_view_t kindw = { 0 }; bool bad = false;
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind != LOW_CST_ATOM || ck_clause_word(f->kids[j]->tok.lex)) break;
                if (f->kids[j]->tok.kind != LOW_TOK_IDENT) { bad = true; break; }
                if (n == 0) kindw = f->kids[j]->tok.lex;
                n++;
            }
            // ① 범위 — `machine` 하나뿐이다. 세상에 닿는 권한은 흡수하지 못한다(RFC-0120 §5.2-1).
            if (bad || n != 2 || !veq(kindw, "machine"))
                emit(out, "E-ABSORB-SCOPE",
                     "an `absorbs` clause reads `absorbs machine <name> .` — and `machine` is the ONLY thing that may be "
                     "absorbed. A capability that touches the world (`c`, `io`, `net`, `file_system`, `heap`, `mmio`, "
                     "`clock`, `random`) is never absorbed: absorbing it would MINT authority the caller cannot see. "
                     "The name is bound inside the body as the `cap machine` this op vouches for (RFC-0120 §5.2)", f->line);
            else {
                low_op_header_t ah = low_op_header(f);
                // ② 순수 — 흡수 뒤 효과 줄은 비어 있어야 한다.
                bool any_eff = false, none_eff = false;
                for (proven_size_t j = ah.eff_s; j < ah.eff_e; j++) {
                    if (!ck_atom(f->kids[j])) continue;
                    if (veq(f->kids[j]->tok.lex, "none")) none_eff = true;
                    else if (!veq(f->kids[j]->tok.lex, "effects")) any_eff = true;
                }
                if (any_eff || !none_eff)
                    emit(out, "E-ABSORB-IMPURE",
                         "an op that absorbs `machine` must end up PURE — `effects none .`. Absorption stops the "
                         "`unsafe` mark, not the rest: if this op also does io, allocates or touches state, the caller "
                         "still has to know, and mixing the two makes the boundary unreadable (RFC-0120 §5.2-2)", f->line);
                // ③ 참조 구현 · ④ 계약 · ⑤ 근거 — 셋 다 있어야 한다.
                bool has_ref = false, has_why = false, has_req = false, why_empty = false;
                for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
                    if (!ck_atom(f->kids[j])) continue;
                    if (veq(f->kids[j]->tok.lex, "reference") && ck_atom(f->kids[j + 1])) has_ref = true;
                    if (veq(f->kids[j]->tok.lex, "requires")) has_req = true;
                    if (veq(f->kids[j]->tok.lex, "why")) {
                        has_why = true;
                        if (f->kids[j + 1]->kind == LOW_CST_ATOM &&
                            f->kids[j + 1]->tok.kind == LOW_TOK_STRING && low_tok_body(&f->kids[j + 1]->tok).size == 0)
                            why_empty = true;
                    }
                }
                if (!has_ref)
                    emit(out, "E-ABSORB-NOREF",
                         "an absorbing op must name a PURE-LOWENT reference implementation — `reference <op> .`. "
                         "Without it there is no second place that computes the same answer, and then nothing can tell "
                         "«right» from «consistently wrong»: a wrong GHASH reduction once passed a seal→open round-trip "
                         "for exactly that reason (RFC-0120 §5.2-3)", f->line);
                if (!has_req)
                    emit(out, "E-ABSORB-NOCONTRACT",
                         "an absorbing op must state what it assumes at the boundary — at least one `requires` clause "
                         "(lengths, alignment, ranges). Inside, the tool cannot see; at the door, it can and does "
                         "(RFC-0120 §5.2-4)", f->line);
                // ⑩ 자리 제한 — 매니페스트가 이름을 적은 모듈만 흡수할 수 있다(RFC-0120 §5.2-10).
                {
                    proven_u8str_view_t mod = modname;
                    if (!ck_absorb_place_ok(mod)) {
                        // ★ 진단은 문구를 **가리킨다** — 스택 버퍼를 주면 그 자리가 사라진 뒤 빈 줄이 찍힌다(실측).
                        static char pbuf[8][460]; static int pbn;
                        char *pb = pbuf[pbn++ & 7];
                        low_bfmt(pb, 460,
                                 "this op absorbs `machine`, but the manifest does not allow module `{}` to. "
                                 "Absorption says a HUMAN vouches for what the tool cannot see, so WHO may vouch "
                                 "is decided by the project's identity file, not by the source that wants the "
                                 "right: add `build absorb {} .` to pkg.low (and sign the row in the absorb "
                                 "registry). With no manifest at all, nobody may absorb (RFC-0120 §5.2-10)",
                                 low_sv(mod.size ? (const char *)mod.ptr : "", (int)mod.size),
                                 low_sv(mod.size ? (const char *)mod.ptr : "", (int)mod.size));
                        emit(out, "E-ABSORB-PLACE", pb, f->line);
                    }
                }
                if (!has_why || why_empty)
                    emit(out, "E-ABSORB-NOWHY",
                         "an absorbing op must write down WHY the absorbed code is safe — `why \"…\" .`, not empty. "
                         "This sentence is what a reviewer signs in `docs/operations/absorb-registry.md`; a promise "
                         "nobody wrote down is one nobody can check (RFC-0120 §5.2-5)", f->line);
            }
        } else if (veq(w, "inplace")) {
            // ★★★★ RFC-0116 D2 B1 (소유자 결정 ⓑ, 2026-09-22) — `inplace <쓰기 입력> <읽기 입력> .`
            //   «이 둘이 같은 저장소여도 된다» 는 선언이다. 모양: 이름 **둘**, 둘 다 이 op 의 입력, 앞의 것은
            //   `mut`, 둘은 다르다. 선언이 **참인지**(몸이 읽기를 다 마친 뒤에만 쓰는지)는 이 판이 재지 않는다 —
            //   지은 이의 의무다(정본 §8.12(7)). 재는 일은 B2.
            proven_size_t n = 0; proven_u8str_view_t nm2[2] = { { 0 }, { 0 } }; bool bad = false;
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind != LOW_CST_ATOM || ck_clause_word(f->kids[j]->tok.lex)) break;
                if (f->kids[j]->tok.kind != LOW_TOK_IDENT) { bad = true; break; }
                if (n < 2) nm2[n] = f->kids[j]->tok.lex;
                n++;
            }
            bool wmut = false;
            if (n == 2 && !bad) {
                low_op_header_t hh = low_op_header(f);
                for (proven_size_t q = 0; q < hh.np; q++)
                    if (proven_u8str_view_eq(hh.p[q].name, nm2[0])) { wmut = hh.p[q].is_mut; break; }
            }
            if (bad || n != 2 || !ck_is_param_name(f, nm2[0]) || !ck_is_param_name(f, nm2[1]) ||
                proven_u8str_view_eq(nm2[0], nm2[1]) || !wmut)
                emit(out, "E-INPLACE-FORM",
                     "an `inplace` clause names exactly TWO inputs of this op: first the `mut` input it writes, then "
                     "the input it reads — `inplace out a .` says «`out` and `a` may be the same storage». One pair "
                     "per clause; the two must differ (RFC-0116 D2 · §8.12(7))", f->line);
        } else if (veq(w, "access") && i + 1 < f->nkids && f->kids[i + 1]->kind == LOW_CST_ATOM) {
            if (!ck_is_param(f, f->kids[i + 1]->tok.lex))
                emit(out, "E-CONTRACT-UNDEF",
                     "the `access` clause names something that is not a parameter of this op", f->line);
            if (i + 2 < f->nkids && f->kids[i + 2]->kind == LOW_CST_ATOM &&
                !ck_clause_word(f->kids[i + 2]->tok.lex) &&
                !ck_access_mode(f->kids[i + 2]->tok.lex))
                emit(out, "E-CONTRACT-MODE",
                     "unknown access mode (sequential/random/streaming/tiled/read_mostly/"
                     "write_only/shared_read)", f->line);
            // ★★ 지금 강제할 수 있는 것은 **지금 강제한다.**
            if (i + 2 < f->nkids && f->kids[i + 2]->kind == LOW_CST_ATOM) {
                proven_u8str_view_t nm = f->kids[i + 1]->tok.lex, md = f->kids[i + 2]->tok.lex;
                const low_cst_t *bd = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK)
                                        ? f->kids[f->nkids - 1] : NULL;
                if (bd && veq(md, "shared_read") && ck_writes_place(bd, nm))
                    emit(out, "E-ACCESS-MODE",
                         "`access <p> shared_read` says this op only READS that place — but it "
                         "WRITES it. shared_read is what lets several tasks hold it at once "
                         "(LowentDRF.v: no write ⇒ no race); a write here breaks exactly that",
                         f->line);
                if (bd && veq(md, "write_only") && ck_reads_name(bd, nm))
                    emit(out, "E-ACCESS-MODE",
                         "`access <p> write_only` says this op never READS that place — but it "
                         "does. A write_only place may be uninitialised: reading it is reading "
                         "garbage, and the declaration is what told the caller it was safe",
                         f->line);
                // 나머지 모드(sequential/random/streaming/tiled/read_mostly)는 **스케줄 힌트**다.
                if (!veq(md, "shared_read") && !veq(md, "write_only"))
                    warn(out, "W-NOT-YET",
                         "this `access` mode is a kernel SCHEDULING hint and is not implemented yet "
                         "(kernel ops are post-MVP) — it constrains nothing today. "
                         "(`shared_read` and `write_only` ARE enforced: they are read/write "
                         "discipline, not scheduling)", f->line);
            }
        } else if (veq(w, "disjoint")) {
            proven_size_t n = 0; proven_u8str_view_t nm2[2] = { { 0 }, { 0 } }; bool bad = false;
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind == LOW_CST_BLOCK) break;
                if (f->kids[j]->kind != LOW_CST_ATOM) { bad = true; break; }
                if (ck_clause_word(f->kids[j]->tok.lex)) break;
                if (f->kids[j]->tok.kind != LOW_TOK_IDENT) { bad = true; break; }
                if (n < 2) nm2[n] = f->kids[j]->tok.lex;
                n++;
            }
            if (bad || n != 2 || !ck_is_param_name(f, nm2[0]) || !ck_is_param_name(f, nm2[1]) ||
                proven_u8str_view_eq(nm2[0], nm2[1]) ||
                ck_param_is_scalar_only(f, nm2[0]) || ck_param_is_scalar_only(f, nm2[1]))
                emit(out, "E-REG-DISJOINT",
                     "a `disjoint` clause names two distinct non-scalar storage parameters (`disjoint a b .`) (RFC-0170)", f->line);
        } else if (veq(w, "origin")) {
            proven_size_t n = 0; bool bad = false;
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind == LOW_CST_BLOCK) break;
                if (f->kids[j]->kind != LOW_CST_ATOM) { bad = true; break; }
                if (ck_clause_word(f->kids[j]->tok.lex)) break;
                if (f->kids[j]->tok.kind != LOW_TOK_IDENT || !ck_is_param_name(f, f->kids[j]->tok.lex) ||
                    ck_param_is_scalar_only(f, f->kids[j]->tok.lex)) { bad = true; break; }
                n++;
            }
            if (bad || n == 0 || ck_output_is_scalar_or_void(f))
                emit(out, "E-REG-ORIGIN",
                     "an `origin` clause requires a slice/view/aggregate output and at least one non-scalar input parameter (`origin p .`) (RFC-0170)", f->line);
        } else if (veq(w, "parallel") && i + 1 < f->nkids && f->kids[i + 1]->kind == LOW_CST_ATOM) {
            if (!ck_is_param(f, f->kids[i + 1]->tok.lex))
                emit(out, "E-CONTRACT-UNDEF",
                     "the `parallel` clause names something that is not a parameter of this op", f->line);

        }
    }
}

// ── ★ RFC-0009 DET-1 — `parallel <s> split .` 의 **Bernstein 조건을 검사한다** ────
//
// LowentPar.v 가 증명한 것: 태스크들이 서로의 읽기/쓰기 집합을 건드리지 않으면
// **병렬 결과는 순차와 비트 동일하다**(det1_par_eq_seq, Qed). 그리고 겹치면 순서가 결과를
// 바꾼다(overlap_is_nondeterministic, Qed). 그러니 컴파일러가 할 일은 하나다 —
// **그 조건이 성립하는지 검사하는 것.**
//
// 여기서 검사하는 형태(보수적·구문적):
//     while lt <i> (len <s>) . do  … end        ← s 는 parallel 절이 지목한 슬라이스
//   반복 i 는:
//     · `set (index s i) …` 로 **자기 원소만** 쓴다        (쓰기-쓰기 분리)
//     · `index s <X>` 를 읽되 X 는 **i 뿐**이다             (읽기-쓰기 분리)
//     · 반복 밖에 사는 지역에 **쓰지 않는다**               (루프 운반 의존 없음)
//   하나라도 어기면 거부한다. 증명 못 하면 거부한다 — 보수적이 안전한 쪽이다.
//
// ★ DET-1 덕분에 **순차 실행이 곧 올바른 구현**이다(병렬 ≡ 순차). 그래서 지금은 검사만
//   넣고 실행은 나중에 붙여도 **의미가 바뀌지 않는다.** 그것이 증명이 사 준 자유다.

bool ck_atom_is(const low_cst_t *n, const char *s2) {
    return n && n->kind == LOW_CST_ATOM && veq(n->tok.lex, s2);
}
// 이 노드(하위 전체)에서 `index <s> <X>` 읽기를 찾아, X 가 루프변수가 아니면 참.
static bool ck_bad_read(const low_cst_t *nd, proven_u8str_view_t s2, proven_u8str_view_t iv) {
    if (!nd) return false;
    for (proven_size_t j = 0; j + 2 < nd->nkids; j++) {
        if (!ck_atom_is(nd->kids[j], "idx")) continue;
        if (nd->kids[j + 1]->kind != LOW_CST_ATOM ||
            !proven_u8str_view_eq(nd->kids[j + 1]->tok.lex, s2)) continue;
        const low_cst_t *ix = nd->kids[j + 2];
        if (ix->kind != LOW_CST_ATOM || !proven_u8str_view_eq(ix->tok.lex, iv)) return true;
    }
    for (proven_size_t j = 0; j < nd->nkids; j++)
        if (ck_bad_read(nd->kids[j], s2, iv)) return true;
    return false;
}
// ★★★ 조건을 **모양과 무관하게** 읽는다.
//
//   전엔 `while lt <i> (len <s>)` 를 **평평한 kids 로만** 알아봤다. 그런데 arity 단일화가
//   나무를 세우자 그것이 `while (lt <i> (len <s>))` 가 되었고 — **판별기가 못 알아보고
//   분석 자체를 포기했다**(W-NOT-YET). 즉 **거짓말하는 `parallel` 을 정적으로 못 잡게 됐다.**
//   (다행히 런타임 분할 대조가 여전히 잡았다 — 이중 검사가 살렸다.)
//
//   ★ 이것이 "구조를 이해하지 않고 **모양을 외운**" 코드의 값이다: 모양이 바뀌면 **조용히
//     죽는다.** 오류도 안 낸다. 그래서 arity 단일화가 필요한 것이고, 그 첫 증거가 이것이다.
bool ck_while_lt_iv(const low_cst_t *st, proven_u8str_view_t *iv) {
    if (st->nkids >= 3 && ck_atom_is(st->kids[1], "lt") && st->kids[2]->kind == LOW_CST_ATOM) {
        *iv = st->kids[2]->tok.lex; return true;                       // 평평
    }
    const low_cst_t *g = st->nkids >= 2 ? st->kids[1] : NULL;          // 나무
    if (g && g->kind == LOW_CST_GROUP && g->nkids == 1 && g->kids[0]->kind == LOW_CST_FORM) {
        const low_cst_t *c = g->kids[0];
        if (c->nkids >= 3 && ck_atom_is(c->kids[0], "lt") && c->kids[1]->kind == LOW_CST_ATOM) {
            *iv = c->kids[1]->tok.lex; return true;
        }
    }
    return false;
}

// 루프 본문의 문장들을 본다.

bool ck_is_reduction(const ck_red_t *r, proven_size_t n, proven_u8str_view_t nm,
                            proven_u8str_view_t *op) {
    for (proven_size_t i = 0; i < n; i++)
        if (proven_u8str_view_eq(r[i].acc, nm)) { *op = r[i].op; return true; }
    return false;
}
// ★★★★ **한계를 없앤다** (RFC-0077 P1-5 감사, 2026-08-14 소유자 결정: *"없앨 수 있으면 없앤다"*).
//   전엔 루프 **앞에 선언된 지역**을 `outer[32]` 에 모아 왔다. 33 번째부터는 조용히 안 모였고,
//   그러면 그 이름에 대한 **루프 반송 의존을 못 본다** — 쪼개면 안 되는 루프가 쪼개진다.
//   *덜 검사하는* 정도가 아니라 **틀린 병렬화**로 이어지는 자리였다.
//   ⇒ 모으지 않는다: 필요할 때 **그 자리 앞을 훑는다**(상한이 사라진다). 몸이 작아 값이 싸다.
static bool ck_declared_before(const low_cst_t *encl, proven_size_t upto, proven_u8str_view_t nm) {
    if (!encl) return false;
    if (upto > encl->nkids) upto = encl->nkids;
    for (proven_size_t i = 0; i < upto; i++) {
        const low_cst_t *st = encl->kids[i];
        if (st->kind != LOW_CST_FORM || st->nkids < 2 || st->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = st->kids[0]->tok.kw;
        if ((kw == LOW_KW_VAR || kw == LOW_KW_LET) && st->kids[1]->kind == LOW_CST_ATOM &&
            proven_u8str_view_eq(st->kids[1]->tok.lex, nm)) return true;
    }
    return false;
}
void ck_par_body(low_check_result_t *out, const low_cst_t *blk,
                        proven_u8str_view_t s2, proven_u8str_view_t iv,
                        const low_cst_t *encl, proven_size_t upto,
                        const ck_red_t *reds, proven_size_t nreds) {
    if (!blk) return;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *f = blk->kids[i];
        if (f->kind != LOW_CST_FORM || f->nkids == 0 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_SET && f->nkids >= 3 && f->kids[1]->kind == LOW_CST_GROUP) {
            // `set (index s X) v .` — X 는 루프변수여야 하고, s 는 지목된 슬라이스여야 한다
            const low_cst_t *g = f->kids[1];
            if (g->nkids == 1 && g->kids[0]->kind == LOW_CST_FORM && g->kids[0]->nkids == 3 &&
                ck_atom_is(g->kids[0]->kids[0], "idx")) {
                const low_cst_t *sn = g->kids[0]->kids[1], *ix = g->kids[0]->kids[2];
                bool same_s = sn->kind == LOW_CST_ATOM && proven_u8str_view_eq(sn->tok.lex, s2);
                bool same_i = ix->kind == LOW_CST_ATOM && proven_u8str_view_eq(ix->tok.lex, iv);
                if (!same_s || !same_i)
                    emit(out, "E-PAR-WRITE",
                         "a splittable loop may only write its OWN element `index <s> <i>` — "
                         "this write can collide with another iteration (Bernstein: wr ∩ wr = ∅)",
                         f->line);
            }
        } else if (kw == LOW_KW_SET && f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM) {
            // 반복 밖에 사는 지역에 쓰는가 → 루프 운반 의존
            proven_u8str_view_t nm = f->kids[1]->tok.lex;
            proven_u8str_view_t rop;
            if (ck_is_reduction(reds, nreds, nm, &rop)) continue;   // ★ 선언된 리덕션은 허용
            if (!proven_u8str_view_eq(nm, iv) && ck_declared_before(encl, upto, nm))
                emit(out, "E-PAR-CARRY",
                     "a splittable loop may not write a local that lives across iterations "
                     "(a loop-carried dependence) — declare it: `reduce <acc> <op> .`",
                     f->line);
        }
        // 어느 문장에서든, 지목된 슬라이스를 **자기 인덱스가 아닌 곳**에서 읽으면 안 된다
        if (ck_bad_read(f, s2, iv))
            emit(out, "E-PAR-READ",
                 "a splittable loop may only read its OWN element of the split slice — reading "
                 "another index creates a cross-iteration dependence (Bernstein: rd ∩ wr = ∅)",
                 f->line);
        // 중첩 블록도 훑는다
        for (proven_size_t j = 0; j < f->nkids; j++)
            if (f->kids[j]->kind == LOW_CST_BLOCK)
                ck_par_body(out, f->kids[j], s2, iv, encl, upto, reds, nreds);
    }
}
// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **trait 의 구조적 충족을 실제로 검사한다** (RFC-0026 §9 의 W-NOT-YET 를 갚는다)
//
//   지금까지 `satisfies` 는 **이름만** 확인했다. 도구가 스스로 그렇게 말했다:
//     *"the trait is declared and the name resolves, but STRUCTURAL satisfaction … is not
//       checked yet."* — **정직했지만, 자백은 해결이 아니다.**
//
//   ★ 그리고 이것은 **제네릭(RFC-0021)과 동적 디스패치의 선행 조건**이다:
//     트레이트가 **계약을 나르지 못하면** 경계(bound)도 vtable 도 **아무것도 보장하지 못한다.**
//
//   문법 (새 낱말 0 — 있는 것만 쓴다):
//
//       trait shape
//         area   input s self . output u64 . effects none .
//         scaled input s self . input k u8 . output u64 . effects none .
//       end
//
//       struct rect
//         satisfies shape .            ← **타입**이 충족한다(op 이 아니라). RFC-0062 와 맞물린다
//         w u8 .
//         h u8 .
//       end
//
//       fn rect.area   input s rect . output u64 . effects none . do … end
//       fn rect.scaled input s rect . input k u8 . output u64 . effects none . do … end
//
//   `self` 는 **그 타입 자신**으로 읽힌다. 검사하는 것:
//     · 요구된 op 이 `<Type>.<name>` 으로 **있는가**        → E-TRAIT-MISSING
//     · 파라미터 수와 **타입 낱말**이 같은가 · 출력이 같은가 → E-TRAIT-SIG
//     · 구현의 효과가 트레이트가 선언한 효과의 **부분집합**인가 → E-TRAIT-EFFECT
//       (구현이 트레이트보다 **더 많은 일**을 하면 호출자의 추론이 무너진다.)
// ★★★ 2026-09-15 — **요구 수와 절 수에 한도가 없다.** 전엔 요구 16 개·서명마다 뒤따르는 절 form 8 개를 배열에 담았고,
//   넘치면 **소리 없이** 앞 요구에 붙이거나 버렸다: 요구가 17 개인 trait, 입력이 8 개를 넘는 서명은 올바른 구현에도
//   `E-TRAIT-SIG`(파라미터 수가 다르다)를 받았다(실측). 이제 절은 trait 블록의 자리를 **가리키기만** 하고, 요구는 하나씩 푼다.
typedef struct {
    proven_u8str_view_t name;
    const low_cst_t    *head;                 // 요구의 첫 form (이름 + 첫 절)
    const low_cst_t *const *clauses;          // 뒤따르는 절 form 들 — trait 블록 kids 의 한 조각
    proven_size_t       nclauses;
} ck_treq_t;

bool ck_atom(const low_cst_t *n) { return n && n->kind == LOW_CST_ATOM; }

// ★ 본문 어딘가에 어휘 region 블록이 있나 — 그것이 곧 할당 권한이다.
// ★ 종류로 가른 영역 블록 — `want_heap` 이면 `heap` 블록, 아니면 그 밖의 일곱 종류(고정 창).
bool ck_has_region_kind(const low_cst_t *nd, bool want_heap) {
    if (!nd || nd->kind == LOW_CST_ATOM) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        veq(nd->kids[0]->tok.lex, "region")) {
        const low_cst_t *k = nd->kids[2];
        if (k->kind == LOW_CST_FORM && k->nkids && ck_atom(k->kids[0])) k = k->kids[0];
        if (ck_atom(k) && veq(k->tok.lex, "heap") == want_heap) return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_has_region_kind(nd->kids[i], want_heap)) return true;
    return false;
}

// 절 낱말로 시작하는 form 인가 (op 헤더와 **같은 규칙**으로 이어 붙인다)
static bool ck_form_is_clause(const low_cst_t *f) {
    return f && f->kind == LOW_CST_FORM && f->nkids && f->kids[0]->kind == LOW_CST_ATOM &&
           low_is_clause_word(f->kids[0]->tok.lex);
}

// 이 요구/구현에서 낱말 `w` 로 시작하는 절의 **뒤 낱말들**을 모은다.
// 요구 하나(머리와 절들)에 들 수 있는 낱말 수의 위 끝 — 표는 이만큼 잡는다.
static proven_size_t ck_req_words(const low_cst_t *head, const low_cst_t *const *cl, proven_size_t ncl) {
    proven_size_t n = head->nkids;
    for (proven_size_t c = 0; c < ncl; c++) n += cl[c]->nkids;
    return n;
}
static proven_size_t ck_clause_words(const low_cst_t *head, const low_cst_t *const *cl,
                                     proven_size_t ncl, const char *w,
                                     proven_u8str_view_t *out, proven_size_t max) {
    proven_size_t n = 0;
    for (proven_size_t i = 1; i + 0 < head->nkids && n < max; i++)
        if (ck_atom(head->kids[i]) && veq(head->kids[i]->tok.lex, w))
            for (proven_size_t j = i + 1; j < head->nkids && n < max; j++) {
                if (head->kids[j]->kind == LOW_CST_GROUP) continue;
                if (!ck_atom(head->kids[j]) || low_is_clause_word(head->kids[j]->tok.lex)) break;
                out[n++] = head->kids[j]->tok.lex;
            }
    for (proven_size_t c = 0; c < ncl && n < max; c++) {
        const low_cst_t *f = cl[c];
        if (!f->nkids || !ck_atom(f->kids[0]) || !veq(f->kids[0]->tok.lex, w)) continue;
        for (proven_size_t j = 1; j < f->nkids && n < max; j++) {
            if (f->kids[j]->kind == LOW_CST_GROUP) continue;
            if (!ck_atom(f->kids[j])) break;
            out[n++] = f->kids[j]->tok.lex;
        }
    }
    return n;
}

// ★★★ **trait 요구의 파라미터를 *구현과 같은 규칙으로* 센다** (2026-07-19, lib/alloc.low 이 찾았다).
//
//   전에는 낱말을 평평하게 뽑아 **짝수로 잘랐다**: `input <이름> <타입>` 이 낱말 **둘**이라고
//   가정한 것이다. 그래서 타입이 한 낱말보다 길면 — `input backing mut slice u8 . .` —
//   낱말 넷이 **파라미터 둘**로 세어졌다:
//       세어진 것:  (backing:mut) (slice:u8)      실제:  backing : mut slice u8
//   ⇒ 멀쩡한 구현이 E-TRAIT-SIG 로 **거짓 거절**되고, 반대로 어긋난 타입이 우연히 줄을
//     맞추면 **거짓 통과**한다. 계약을 지키라는 검사가 계약을 **틀리게 읽고 있었다.**
//
//   ★ 그리고 주석이 *"타입만 뽑는다"* 고 **단언하고 있었다** — 검사되지 않은 단언이다(§0).
//     trait 파라미터에 여러 낱말짜리 타입을 쓴 픽스처가 저장소에 하나도 없어서 여태 안 보였다.
//     (`vm_alloc.low` 의 trait 은 전부 `u64`·`self`·`option u64` — 출력만 두 낱말이었고,
//      출력 비교는 낱말 **목록**을 통째로 대조해서 멀쩡했다. **파라미터 쪽만 썩어 있었다.**)
//
//   ⇒ 이제 `low_op_header` 와 **같은 규칙**으로 판다: 이름을 떼고(`comptime` 은 앞뒤 모두),
//     `mut`/`owned`/`unsafe_ptr` 를 벗긴 **알맹이 낱말**이 그 파라미터의 타입이다.
//   ★★ 그리고 **알맹이 낱말 하나만 대조하면 부족하다**: `slice u8` 과 `slice u64` 는 알맹이가
//     둘 다 `slice` 라 그냥 통과했다 — 원소 타입이 달라도. 진단은 *"정확히 일치"* 를 요구한다고
//     **말하고 있었으므로**, 알맹이부터 절 끝까지의 낱말을 **전부** 대조한다.
//     ☞ 아직 안 보는 것(정직히): `mut`/`owned` 같은 **접근 한정자**. 그것을 계약에 넣을지는
//       별개 질문이고(구현이 trait 보다 덜 빌려주는 것은 안전할 수 있다), 여기서 답하지 않는다.
#define CK_TP_MAXW 24
typedef struct { proven_u8str_view_t w[CK_TP_MAXW]; proven_size_t nw; } ck_tparam_t;
static proven_size_t ck_trait_params(const low_cst_t *head, const low_cst_t *const *cl,
                                     proven_size_t ncl,
                                     ck_tparam_t *out, proven_size_t max) {
    proven_size_t n = 0;
    // 한 `input` 절(kids[s..e))에서 알맹이부터 끝까지의 타입 낱말들을 뽑는다.
    #define CK_TP_ONE(F, S, E)                                                              \
        do {                                                                                \
            proven_size_t j_ = (S);                                                         \
            while (j_ < (E) && ck_atom((F)->kids[j_]) && veq((F)->kids[j_]->tok.lex, "comptime")) j_++; \
            if (j_ >= (E) || !ck_atom((F)->kids[j_])) break;                                 \
            j_++;                       /* 이름 */                                          \
            while (j_ < (E) && ck_atom((F)->kids[j_]) && veq((F)->kids[j_]->tok.lex, "comptime")) j_++; \
            while (j_ < (E) && ck_atom((F)->kids[j_]) &&                                     \
                   (veq((F)->kids[j_]->tok.lex, "mut") || veq((F)->kids[j_]->tok.lex, "owned") || \
                    veq((F)->kids[j_]->tok.lex, "unsafe_ptr"))) j_++;                        \
            if (j_ >= (E) || !ck_atom((F)->kids[j_]) || n >= max) break;                     \
            out[n].nw = 0;                                                                   \
            for (; j_ < (E) && ck_atom((F)->kids[j_]) && out[n].nw < CK_TP_MAXW; j_++)        \
                out[n].w[out[n].nw++] = (F)->kids[j_]->tok.lex;                              \
            n++;                                                                             \
        } while (0)

    for (proven_size_t i = 1; i < head->nkids && n < max; i++) {
        if (!ck_atom(head->kids[i]) || !veq(head->kids[i]->tok.lex, "input")) continue;
        proven_size_t e = i + 1;
        while (e < head->nkids && ck_atom(head->kids[e]) &&
               !low_is_clause_word(head->kids[e]->tok.lex)) e++;
        CK_TP_ONE(head, i + 1, e);
        i = e - 1;
    }
    for (proven_size_t c = 0; c < ncl && n < max; c++) {
        const low_cst_t *f = cl[c];
        if (!f->nkids || !ck_atom(f->kids[0]) || !veq(f->kids[0]->tok.lex, "input")) continue;
        proven_size_t e = 1;
        while (e < f->nkids && ck_atom(f->kids[e])) e++;
        CK_TP_ONE(f, 1, e);
    }
    #undef CK_TP_ONE
    return n;
}

// ★ 이 이름이 **선언된 타입**인가 (struct · enum · type). `Type.op` 의 앞마디가 그것이어야 한다.
bool ck_is_type_name(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_STRUCT && kw != LOW_KW_ENUM && kw != LOW_KW_TYPE && kw != LOW_KW_NEWTYPE && kw != LOW_KW_ACTOR) continue;
        if (f->kids[1]->kind == LOW_CST_ATOM && proven_u8str_view_eq(f->kids[1]->tok.lex, name))
            return true;
    }
    return false;
}
// ★★★ trait 충족 검사 본체.
void ck_trait_satisfy(low_check_result_t *out, const low_parse_result_t *pr) {
    proven_u8str_view_t smod = { 0 };                               // 지금 보는 타입이 사는 모듈
    for (proven_size_t si = 0; si < pr->nforms; si++) {
        const low_cst_t *sf = pr->forms[si];
        if (sf->kind != LOW_CST_FORM || sf->nkids < 2 || !ck_atom(sf->kids[0])) continue;
        if (sf->kids[0]->tok.kw == LOW_KW_MODULE && ck_atom(sf->kids[1])) { smod = sf->kids[1]->tok.lex; continue; }
        // ★★★ **액터도 타입이다** — 그리고 `satisfies` 를 적을 수 있다.
        //   그런데 검사기가 **`struct` 만** 봤다 ⇒ **액터의 주장은 아무도 확인하지 않았다.**
        //   *"없는 op 을 충족한다"* 고 적어도 **조용히 통과**했다 — 정확히 이 언어가
        //   없애려는 그 결함(검사되지 않는 주장)이다.
        //   ★ 액터의 op 은 **핸들러**다(수신자는 암묵적 — 슬롯 0 이 인스턴스다).
        bool is_actor = (sf->kids[0]->tok.kw == LOW_KW_ACTOR);
        if ((sf->kids[0]->tok.kw != LOW_KW_STRUCT && !is_actor) || !ck_atom(sf->kids[1])) continue;
        proven_u8str_view_t tyname = sf->kids[1]->tok.lex;
        const low_cst_t *sblk = sf->kids[sf->nkids - 1];
        if (sblk->kind != LOW_CST_BLOCK) continue;

        for (proven_size_t q = 0; q < sblk->nkids; q++) {           // `satisfies T .` 절을 찾는다
            const low_cst_t *cf = sblk->kids[q];
            if (cf->kind != LOW_CST_FORM || cf->nkids < 2 || !ck_atom(cf->kids[0])) continue;
            if (cf->kids[0]->tok.kw != LOW_KW_SATISFIES || !ck_atom(cf->kids[1])) continue;
            proven_u8str_view_t tn = cf->kids[1]->tok.lex;
            proven_u32 line = cf->kids[1]->tok.line;

            // 그 trait 을 찾는다
            // ★★ 2026-10-23 (RFC-0152) — **그 이름이 가리키는 모듈의 trait 을 고른다.** 전에는 같은 짧은 이름의 trait 가운데
            //   **마지막 것**을 집었다. 한정(`satisfies bigwidth.width .`)은 이 검사 전에 짧은 이름으로 좁혀지고(가리킨 모듈은
            //   `qual_mod` 에 남는다), 한정하지 않은 이름은 그 타입의 모듈 것이다. 그래서 제 모듈에 `trait width` 를 둔 프로그램이
            //   `bigint64`(→ `bigwidth.width`)를 쓰자 제 타입이 남의 trait 으로 재어져 E-TRAIT-MISSING 을 받았다(vm_method_names).
            //   그 모듈에 그 이름의 trait 이 없을 때만 옛 규칙(같은 이름의 마지막 것)으로 돌아간다.
            proven_u8str_view_t want = cf->kids[1]->qual_mod.size ? cf->kids[1]->qual_mod : smod;
            const low_cst_t *tblk = NULL, *tany = NULL;
            proven_u8str_view_t tmod = { 0 };
            for (proven_size_t ti = 0; ti < pr->nforms; ti++) {
                const low_cst_t *tf = pr->forms[ti];
                if (tf->kind != LOW_CST_FORM || tf->nkids < 2 || !ck_atom(tf->kids[0])) continue;
                if (tf->kids[0]->tok.kw == LOW_KW_MODULE && ck_atom(tf->kids[1])) { tmod = tf->kids[1]->tok.lex; continue; }
                if (tf->kids[0]->tok.kw != LOW_KW_TRAIT || !ck_atom(tf->kids[1])) continue;
                if (!proven_u8str_view_eq(tf->kids[1]->tok.lex, tn)) continue;
                if (tf->kids[tf->nkids - 1]->kind != LOW_CST_BLOCK) continue;
                tany = tf->kids[tf->nkids - 1];
                if (want.size && proven_u8str_view_eq(tmod, want)) tblk = tany;
            }
            if (!tblk) tblk = tany;
            if (!tblk) {
                emit(out, "E-TRAIT-UNDEF",
                     "`satisfies` names a trait that is not declared — a claim that points at "
                     "nothing checks nothing", line);
                continue;
            }

            // trait 의 요구를 하나씩 푼다 (절 낱말 form 은 앞의 요구에 붙는다 — op 헤더와 같은 규칙).
            //   각 요구에 대해 `<Type>.<name>` op 을 찾아 **시그니처를 대조**한다.
            for (proven_size_t k0 = 0; k0 < tblk->nkids; k0++) {
                const low_cst_t *rf = tblk->kids[k0];
                if (rf->kind != LOW_CST_FORM || !rf->nkids || !ck_atom(rf->kids[0]) || ck_form_is_clause(rf)) continue;
                proven_size_t k1 = k0 + 1;
                while (k1 < tblk->nkids && tblk->kids[k1]->kind == LOW_CST_FORM && tblk->kids[k1]->nkids &&
                       ck_atom(tblk->kids[k1]->kids[0]) && ck_form_is_clause(tblk->kids[k1])) k1++;
                ck_treq_t req[1] = { { .name = rf->kids[0]->tok.lex, .head = rf,
                                       .clauses = (const low_cst_t *const *)&tblk->kids[k0 + 1], .nclauses = k1 - (k0 + 1) } };
                const proven_size_t r = 0;
                proven_u8 qbuf[128 + 1];   // ★ +1 = proven 의 NUL 몫(이름의 한도 128 은 그대로)
                proven_u8str_view_t qn;
                if (!low_qname(qbuf, sizeof qbuf, tyname, req[r].name, &qn)) continue;

                const low_cst_t *impl = NULL;
                bool recv_implicit = false;
                if (is_actor) {
                    // ★ 액터의 op = **블록 안의 핸들러**. 이름은 자격 없이 맨 이름이고,
                    //   수신자(인스턴스)는 **암묵적**이다 ⇒ trait 의 `self` 파라미터는 건너뛴다.
                    for (proven_size_t q2 = 0; q2 < sblk->nkids && !impl; q2++) {
                        const low_cst_t *hf = sblk->kids[q2];
                        if (hf->kind != LOW_CST_FORM || hf->nkids < 2 || !ck_atom(hf->kids[0])) continue;
                        low_kw_t hk = hf->kids[0]->tok.kw;
                        if ((hk != LOW_KW_FN && hk != LOW_KW_PROC) || !ck_atom(hf->kids[1])) continue;
                        if (proven_u8str_view_eq(hf->kids[1]->tok.lex, req[r].name)) impl = hf;
                    }
                    recv_implicit = true;
                } else {
                    for (proven_size_t oi = 0; oi < pr->nforms; oi++) {
                        const low_cst_t *of = pr->forms[oi];
                        if (of->kind != LOW_CST_FORM || of->nkids < 2 || !ck_atom(of->kids[0])) continue;
                        low_kw_t k = of->kids[0]->tok.kw;
                        if ((k != LOW_KW_FN && k != LOW_KW_PROC) || !ck_atom(of->kids[1])) continue;
                        if (proven_u8str_view_eq(of->kids[1]->tok.lex, qn)) impl = of;
                    }
                }
                if (!impl) {
                    emit(out, "E-TRAIT-MISSING",
                         "this type claims to satisfy a trait, but the trait REQUIRES an op that the "
                         "type does not have. Declare it as `fn <Type>.<name> …` (RFC-0062). "
                         "A claim that is not checked is the defect this language exists to remove",
                         line);
                    continue;
                }

                // ── 파라미터: 개수와 **타입 낱말** (`self` = 이 타입)
                ck_tparam_t rp[LOW_HDR_MAXP]; proven_size_t nrp = 0;
                // ★ 구현과 **같은 규칙**으로 판다(ck_trait_params) — 짝수 자르기는 타입이
                //   한 낱말일 때만 맞았고, `mut slice u8` 에서 소리 없이 틀렸다.
                nrp = ck_trait_params(req[r].head, req[r].clauses, req[r].nclauses,
                                      rp, LOW_HDR_MAXP);
                // ★ 액터의 핸들러는 **수신자를 안 적는다**(슬롯 0 이 인스턴스다) ⇒ `self` 를 뺀다.
                if (recv_implicit && nrp > 0 && rp[0].nw == 1 && veq(rp[0].w[0], "self")) {
                    for (proven_size_t z = 1; z < nrp; z++) rp[z-1] = rp[z];
                    nrp--;
                }
                low_op_header_t ih = low_op_header(impl);
                if (ih.np != nrp) {
                    emit(out, "E-TRAIT-SIG",
                         "the op exists but its PARAMETER COUNT does not match what the trait "
                         "requires — a trait that is not matched exactly cannot carry a contract, "
                         "and a bound that carries no contract guarantees nothing", line);
                    continue;
                }
                bool sigbad = false;
                for (proven_size_t i = 0; i < nrp; i++) {
                    // ★ 알맹이부터 절 끝까지의 낱말을 **전부** 대조한다 — 알맹이 하나만 보면
                    //   `slice u8` 과 `slice u64` 가 둘 다 `slice` 라 그냥 통과했다.
                    proven_size_t got = 0;
                    for (proven_size_t z = ih.p[i].core; z < ih.p[i].te && z < impl->nkids; z++) {
                        if (!ck_atom(impl->kids[z])) break;
                        proven_u8str_view_t want_p = (got < rp[i].nw) ? rp[i].w[got]
                                                                      : proven_u8str_view_from_cstr("");
                        if (veq(want_p, "self")) want_p = tyname;           // ★ `self` = 이 타입
                        if (got >= rp[i].nw ||
                            !proven_u8str_view_eq(impl->kids[z]->tok.lex, want_p)) { sigbad = true; break; }
                        got++;
                    }
                    if (sigbad || got != rp[i].nw) { sigbad = true; break; }
                }
                if (sigbad) {
                    emit(out, "E-TRAIT-SIG",
                         "the op exists but a PARAMETER TYPE does not match what the trait requires "
                         "(`self` means THIS type). The bound is only worth what it checks", line);
                    continue;
                }

                // ── 출력
                const proven_size_t rwn = ck_req_words(req[r].head, req[r].clauses, req[r].nclauses);
                LOW_TABLE(proven_u8str_view_t, ro, rwn); LOW_TABLE(proven_u8str_view_t, io_, impl->nkids);
                proven_size_t nro = ck_clause_words(req[r].head, req[r].clauses, req[r].nclauses,
                                                    "output", ro, rwn);
                proven_size_t nio = 0;
                for (proven_size_t i = ih.out_s; i < ih.out_e; i++)
                    if (ck_atom(impl->kids[i])) io_[nio++] = impl->kids[i]->tok.lex;
                bool outbad = (nro != nio);
                for (proven_size_t i = 0; !outbad && i < nro; i++) {
                    proven_u8str_view_t want_r = ro[i];
                    if (veq(want_r, "self")) want_r = tyname;
                    if (!proven_u8str_view_eq(io_[i], want_r)) outbad = true;
                }
                if (outbad) {
                    emit(out, "E-TRAIT-SIG",
                         "the op exists but its OUTPUT does not match what the trait requires", line);
                    continue;
                }

                // ── 효과: 구현 ⊆ 트레이트. 더 많은 일을 하면 호출자의 추론이 무너진다.
                LOW_TABLE(proven_u8str_view_t, re, rwn); LOW_TABLE(proven_u8str_view_t, ie, impl->nkids);
                proven_size_t nre = ck_clause_words(req[r].head, req[r].clauses, req[r].nclauses,
                                                    "effects", re, rwn);
                proven_size_t nie = 0;
                for (proven_size_t i = ih.eff_s; i < ih.eff_e; i++)
                    if (ck_atom(impl->kids[i])) ie[nie++] = impl->kids[i]->tok.lex;
                // ★★★★ RFC-0112 D7 — 트레이트가 `via self` 를 적었으면 구현은 **할당 계열 효과**를 더 적을 수 있다.
                //   (뿌리를 딛는 얼로케이터는 `reserve` 가 `alloc`/`heap` 을 한다 — 그것을 막으면 기본 얼로케이터가
                //   사용자 얼로케이터와 같은 자리에 못 선다.) 제네릭 op 이 `via a` 로 그것을 부르는 쪽까지 나른다.
                bool via_self = false;
                for (proven_size_t j = 0; j + 1 < nre; j++)
                    if (veq(re[j], "via") && veq(re[j + 1], "self")) via_self = true;
                // ★★★ 2026-09-15 — **효과 절이 없는 `proc` 은 «무엇이든 한다» 이다**(본문 검사가 그렇게 읽는다). 그런데 이 대조는
                //   구현이 **적은 낱말**만 봐서, 절이 없으면 빈 목록이라 `effects none` 요구를 그대로 통과했다(실측: 그 구현을 부른
                //   `fn` 만 E-EFFECT-CALC 로 걸렸다). 트레이트가 무언가를 적었다면, 적지 않은 구현은 그보다 많은 일을 할 수 있다.
                if (!ih.is_calc && ih.eff_s == ih.eff_e && !recv_implicit) {
                    emit(out, "E-TRAIT-EFFECT",
                         "the implementation is a `proc` with NO `effects` clause, so it may do anything — more than the trait "
                         "declares. Write the same `effects` line the trait has (or fewer), or make it a `fn` if it is pure", line);
                    continue;
                }
                for (proven_size_t i = 0; i < nie; i++) {
                    if (veq(ie[i], "none")) continue;
                    bool found = false;
                    for (proven_size_t j = 0; j < nre; j++)
                        if (proven_u8str_view_eq(re[j], ie[i])) found = true;
                    if (via_self && (veq(ie[i], "alloc") || veq(ie[i], "heap") || veq(ie[i], "lock") || veq(ie[i], "atomic")))
                        found = true;
                    if (!found) {
                        emit(out, "E-TRAIT-EFFECT",
                             "the implementation has an EFFECT the trait does not declare. A caller "
                             "reasons against the TRAIT's contract — if the implementation does more, "
                             "that reasoning is a lie (this is exactly what makes dynamic dispatch "
                             "safe or unsafe)", line);
                        break;
                    }
                }
                // ── RFC-0170: `origin` · `disjoint` · 영역 한정 `effects` 서브타이핑 ──
                {
                    proven_u8str_view_t tpn[LOW_HDR_MAXP]; proven_size_t ntpn = 0;
                    LOW_TABLE(const low_cst_t *, hs, req[r].nclauses + 1); hs[0] = req[r].head;
                    for (proven_size_t c = 0; c < req[r].nclauses; c++) hs[c + 1] = req[r].clauses[c];
                    const proven_size_t nhs = 1 + req[r].nclauses;
                    for (proven_size_t tcf = 0; tcf < nhs; tcf++) {
                        const low_cst_t *f_ = hs[tcf];
                        proven_size_t st_ = (tcf == 0) ? 1 : 0;
                        for (proven_size_t i = st_; i < f_->nkids && ntpn < LOW_HDR_MAXP; i++) {
                            if (!ck_atom(f_->kids[i]) || !veq(f_->kids[i]->tok.lex, "input")) continue;
                            proven_size_t j = i + 1;
                            while (j < f_->nkids && ck_atom(f_->kids[j]) && veq(f_->kids[j]->tok.lex, "comptime")) j++;
                            if (j < f_->nkids && ck_atom(f_->kids[j])) tpn[ntpn++] = f_->kids[j]->tok.lex;
                        }
                    }
                    bool shifted = (recv_implicit && ntpn > 0 && ih.np + 1 == ntpn);
                    // 1) origin: trait 이 제한하면 impl 은 더 넓거나 생략 불가
                    LOW_TABLE(proven_u8str_view_t, to, rwn);
                    proven_size_t nto = ck_clause_words(req[r].head, req[r].clauses, req[r].nclauses, "origin", to, rwn);
                    if (nto > 0) {
                        unsigned long long tmask = 0, imask = 0; bool ihas = false;
                        for (proven_size_t oq = 0; oq < nto; oq++)
                            for (proven_size_t k = 0; k < ntpn; k++)
                                if (proven_u8str_view_eq(tpn[k], to[oq])) {
                                    proven_size_t adj = shifted ? (k ? k - 1 : 63) : k;
                                    if (adj < 63) tmask |= (1ull << adj);
                                }
                        ck_parse_origin_mask(impl, &ih, &imask, &ihas);
                        if (!ihas || (imask & ~tmask) != 0)
                            emit(out, "E-TRAIT-SIG",
                                 "the implementation's `origin` is absent or wider than what the trait declares (RFC-0170)", line);
                    }
                    // 2) disjoint: impl 이 trait 에 없는 `disjoint` 전제를 추가 요구 불가
                    LOW_TABLE(proven_u8str_view_t, td, rwn);
                    proven_size_t ntd = ck_clause_words(req[r].head, req[r].clauses, req[r].nclauses, "disjoint", td, rwn);
                    for (proven_size_t i = 2; i < impl->nkids; i++) {
                        if (impl->kids[i]->kind == LOW_CST_BLOCK) break;
                        if (!ck_atom(impl->kids[i]) || !veq(impl->kids[i]->tok.lex, "disjoint")) continue;
                        if (i + 2 >= impl->nkids || !ck_atom(impl->kids[i + 1]) || !ck_atom(impl->kids[i + 2])) continue;
                        int ia = ck_param_idx_of(&ih, impl->kids[i + 1]->tok.lex);
                        int ib = ck_param_idx_of(&ih, impl->kids[i + 2]->tok.lex);
                        if (ia < 0 || ib < 0) continue;
                        proven_size_t ta = (proven_size_t)ia + (shifted ? 1u : 0u);
                        proven_size_t tb = (proven_size_t)ib + (shifted ? 1u : 0u);
                        bool t_has = false;
                        if (ta < ntpn && tb < ntpn)
                            for (proven_size_t dq = 0; dq + 1 < ntd; dq += 2)
                                if ((proven_u8str_view_eq(td[dq], tpn[ta]) && proven_u8str_view_eq(td[dq + 1], tpn[tb])) ||
                                    (proven_u8str_view_eq(td[dq], tpn[tb]) && proven_u8str_view_eq(td[dq + 1], tpn[ta])))
                                    t_has = true;
                        if (!t_has)
                            emit(out, "E-TRAIT-SIG",
                                 "the implementation requires a `disjoint` constraint that the trait does not declare (RFC-0170)", line);
                    }
                    // 3) scoped effects alloc(r)
                    unsigned long long ta_m = 0, ia_m = 0, ts_m = 0, is_m = 0;
                    bool tu_a = false, iu_a = false, tu_s = false, iu_s = false;
                    for (proven_size_t ecf = 0; ecf < nhs; ecf++) {
                        const low_cst_t *f_ = hs[ecf];
                        proven_size_t st_ = (ecf == 0) ? 1 : 0;
                        for (proven_size_t i = st_; i < f_->nkids; i++) {
                            if (!ck_atom(f_->kids[i]) || !veq(f_->kids[i]->tok.lex, "effects")) continue;
                            for (proven_size_t j = i + 1; j < f_->nkids; j++) {
                                if (f_->kids[j]->kind != LOW_CST_ATOM) break;
                                if (low_is_clause_word(f_->kids[j]->tok.lex)) break;
                                bool is_al = veq(f_->kids[j]->tok.lex, "alloc"), is_st = veq(f_->kids[j]->tok.lex, "state");
                                if (!is_al && !is_st) continue;
                                if (j + 1 < f_->nkids && f_->kids[j + 1]->kind == LOW_CST_GROUP) {
                                    proven_u8str_view_t ps[16]; proven_size_t np = 0;
                                    ck_collect_group_atoms(f_->kids[j + 1], ps, &np, 16);
                                    for (proven_size_t pq = 0; pq < np; pq++)
                                        for (proven_size_t k = 0; k < ntpn; k++)
                                            if (proven_u8str_view_eq(tpn[k], ps[pq])) {
                                                proven_size_t adj = shifted ? (k ? k - 1 : 63) : k;
                                                if (adj < 63) {
                                                    if (is_al) ta_m |= (1ull << adj);
                                                    else ts_m |= (1ull << adj);
                                                }
                                            }
                                    j++;
                                } else if (is_al) tu_a = true;
                                else tu_s = true;
                            }
                        }
                    }
                    ck_parse_scoped_eff(impl, &ih, &ia_m, &iu_a, &is_m, &iu_s);
                    if (!tu_a && ta_m != 0 && (iu_a || (ia_m & ~ta_m) != 0))
                        emit(out, "E-TRAIT-EFFECT",
                             "the implementation allocates outside the trait's scoped `alloc(...)` parameter(s) (RFC-0170)", line);
                    if (!tu_s && ts_m != 0 && (iu_s || (is_m & ~ts_m) != 0))
                        emit(out, "E-TRAIT-EFFECT",
                             "the implementation mutates outside the trait's scoped `state(...)` parameter(s) (RFC-0170)", line);
                }
            }
        }
    }
}

// ★★★ **제네릭의 경계(bound)를 강제한다** — `requires <trait> <type> .` (RFC-0021 §6.3)
//
//   이것은 **런타임 술어가 아니다.** *"이 타입은 그 trait 을 충족해야 한다"* 는 **컴파일타임
//   요구**다. 그리고 단형화가 끝난 뒤에는 `<type>` 이 **구체 타입**이므로 검사할 수 있다.
//
//   ★ 오늘 아침까지 이것은 **불가능했다**: trait 충족이 검사되지 않았으니(W-NOT-YET)
//     경계도 **아무것도 보장할 수 없었다.** 그래서 그것이 이것의 **선행 조건**이었다.

//   없으면 같은 이름의 마지막 trait 의 모듈(옛 규칙 — 충족 검사 `ck_trait_satisfy` 와 같은 되돌이).
static proven_u8str_view_t ck_trait_home(const low_parse_result_t *pr, proven_u8str_view_t nm,
                                         proven_u8str_view_t prefer) {
    proven_u8str_view_t last = { 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_TRAIT ||
            !ck_atom(f->kids[1]) || !proven_u8str_view_eq(f->kids[1]->tok.lex, nm)) continue;
        proven_u8str_view_t m = ck_module_of_file(pr, f->file);
        if (prefer.size && proven_u8str_view_eq(m, prefer)) return m;
        last = m;
    }
    return last;
}
// ★★ RFC-0152 §8-9 — 경계도 trait 을 **모듈까지** 견준다. 전엔 짧은 이름만 보아, 두 모듈이 같은 이름의 trait 을 두고 한 타입이
//   한쪽만 갖추면 다른 쪽을 요구하는 경계를 통과했다. `want` 는 경계가 가리킨 trait 의 모듈이다.
static bool ck_type_satisfies(const low_parse_result_t *pr, proven_u8str_view_t ty,
                              proven_u8str_view_t tr, proven_u8str_view_t want) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        // ★★★ **액터도 타입이다** — 경계 검사도 그것을 봐야 한다.
        //   충족 검사(ck_trait_satisfy)는 오늘 고쳤는데 **경계 검사는 안 고쳤다.**
        //   **같은 규칙이 두 곳에 있고 한 곳만 옳았다** — 오늘만 세 번째다(교훈 7).
        if ((f->kids[0]->tok.kw != LOW_KW_STRUCT && f->kids[0]->tok.kw != LOW_KW_ACTOR) ||
            !ck_atom(f->kids[1])) continue;
        if (!proven_u8str_view_eq(f->kids[1]->tok.lex, ty)) continue;
        const low_cst_t *b = f->kids[f->nkids - 1];
        if (b->kind != LOW_CST_BLOCK) return false;
        for (proven_size_t q = 0; q < b->nkids; q++) {
            const low_cst_t *cf = b->kids[q];
            if (cf->kind != LOW_CST_FORM || cf->nkids < 2 || !ck_atom(cf->kids[0])) continue;
            if (cf->kids[0]->tok.kw == LOW_KW_SATISFIES && ck_atom(cf->kids[1]) &&
                proven_u8str_view_eq(cf->kids[1]->tok.lex, tr)) {
                const low_cst_t *sa = cf->kids[1];
                proven_u8str_view_t home = ck_trait_home(pr, tr, sa->qual_mod.size ? sa->qual_mod : ck_module_of_file(pr, f->file));
                if (!want.size || !home.size || proven_u8str_view_eq(home, want)) return true;
            }
        }
    }
    return false;
}
static bool ck_is_trait_name(const low_parse_result_t *pr, proven_u8str_view_t nm) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw == LOW_KW_TRAIT && ck_atom(f->kids[1]) &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, nm)) return true;
    }
    return false;
}

// ★★ **함께 참일 수 없는 전제는 모든 부름을 입구에서 막는다** (결함 노트 #47, 2026-09-16).
//   `requires le a 100 .` 과 `requires ge a 200 .` 을 나란히 적으면 어떤 인자로 불러도 진입에서
//   멈춘다 — 그런데 `--check` 는 조용했다. 일어날 수 없는 **오류 선언**은 이미 물면서
//   (`E-CONTRACT-DEAD`) 일어날 수 없는 **전제**는 안 봤다. 대개 고치다 옛 줄을 안 지운 자리다.
//   ★ 좁게 문다: 같은 이름에 대한 `le`/`lt`/`ge`/`gt`/`eq` 와 **수 리터럴**만 본다.
void ck_requires_unsat(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        typedef struct { proven_u8str_view_t nm; proven_u64 lo, hi; proven_u32 line; } iv_t; LOW_TABLE(iv_t, iv, f->nkids);
        proven_size_t niv = 0;
        for (proven_size_t j = 2; j + 3 < f->nkids; j++) {
            if (!ck_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "requires")) continue;
            const low_cst_t *c = f->kids[j + 1], *n = f->kids[j + 2], *v = f->kids[j + 3];
            if (!ck_atom(c) || !ck_atom(n) || n->tok.kind != LOW_TOK_IDENT) continue;
            proven_u64 k = 0;
            if (!ck_uint_literal(v, &k)) continue;
            proven_u64 lo = 0, hi = ~(proven_u64)0;
            proven_u8str_view_t w = c->tok.lex;
            if      (veq(w, "le")) hi = k;
            else if (veq(w, "lt")) { if (!k) continue; hi = k - 1; }
            else if (veq(w, "ge")) lo = k;
            else if (veq(w, "gt")) { if (k == ~(proven_u64)0) continue; lo = k + 1; }
            else if (veq(w, "eq")) { lo = k; hi = k; }
            else continue;
            proven_size_t z = niv;
            for (proven_size_t q = 0; q < niv; q++)
                if (proven_u8str_view_eq(iv[q].nm, n->tok.lex)) z = q;
            if (z == niv) {
                iv[niv].nm = n->tok.lex; iv[niv].lo = 0; iv[niv].hi = ~(proven_u64)0;
                iv[niv].line = f->kids[j]->tok.line; niv++;
            }
            if (lo > iv[z].lo) iv[z].lo = lo;
            if (hi < iv[z].hi) iv[z].hi = hi;
            if (iv[z].lo > iv[z].hi) {
                emit(out, "E-CONTRACT-UNSAT",
                     "two preconditions on the same input cannot both hold, so EVERY call stops at "
                     "the door and the body never runs. A contract that no argument satisfies is not "
                     "a strong contract, it is a dead op — usually one line left behind when the "
                     "other was edited. Keep the one you meant",
                     f->kids[j]->tok.line);
                break;
            }
        }
    }
}

void ck_trait_bound(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        for (proven_size_t j = 2; j + 2 < f->nkids; j++) {
            if (!ck_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "requires")) continue;
            if (!ck_atom(f->kids[j+1]) || !ck_atom(f->kids[j+2])) continue;
            proven_u8str_view_t tr = f->kids[j+1]->tok.lex, ty = f->kids[j+2]->tok.lex;
            if (!ck_is_trait_name(pr, tr)) continue;               // 경계가 아니라 술어다
            const low_cst_t *ta = f->kids[j+1];
            proven_u8str_view_t want = ck_trait_home(pr, tr, ta->qual_mod.size ? ta->qual_mod : ck_module_of_file(pr, f->file));
            if (!ck_type_satisfies(pr, ty, tr, want))
                emit(out, "E-BOUND-UNSAT",
                     "this generic was instantiated with a type that does NOT satisfy the required "
                     "trait. A bound is a PROMISE the callee relies on — instantiating past it would "
                     "make the callee's contract a lie (RFC-0021 §6.3). Add `satisfies <trait> .` to "
                     "the struct, and the required ops as `fn <Type>.<name>`",
                     f->kids[j+2]->tok.line ? f->kids[j+2]->tok.line : f->line);
        }
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **가시성을 강제한다** — `export` 는 이제 뜻이 있다 (RFC-0011 §6.2 · RFC-0028 §5-4)
//
//   지금까지 `export`/`local` 은 **파싱만** 됐다. 도구가 스스로 그렇게 말했다:
//     *"the modifier's MEANING (visibility …) is not yet enforced."*
//   ★ 그리고 **그럴 수밖에 없었다** — 파서가 수식자 껍질을 **통째로 버려서** 소비자가
//     그것을 **볼 수 없었다.** `comptime` 과 **똑같은 병**이다:
//     **지어질 수 없게 만들어 놓고 "아직 못 한다" 고 말했다.**
//
//   규칙:
//     · 최상위 선언은 **자기 앞의 `module` 선언**에 속한다(파일 순서대로 이어진다).
//     · 다른 모듈의 이름은 **`export` 된 것만** 부를 수 있고, **`use` 로 들여와야** 한다.
//     · 그렇지 않으면 **E-VISIBILITY**.
//
//   ★ 한계(정직하게): **한정 경로가 없으므로 이름은 여전히 전역적으로 유일해야 한다**
//     (사용자 결정 — RFC-0060 §7). 가시성은 **접근**을 막지, 이름의 **재사용**을 열지 않는다.
// ★ W-20261209-1712 — 이 표들(최상위 이름 · import 바인딩 · 선언)은 **폼의 수만큼** 잡는다. 전엔 CK_VIS_MAX(512) 칸이었고
//   차면 **말없이 그만 모았다** — 513 번째 이름부터는 가시성 검사도, 이름 충돌 검사도 받지 않았다. 항목 하나는 폼 하나에서 오므로
//   폼의 수가 넉넉한 상한이다.
typedef struct {
    proven_u8str_view_t name, mod;
    bool exported;
} ck_vis_t;

// ★★★★★ **이 검사기는 지역 바인딩을 몰랐다** (RFC-0093 후속, 2026-08-11).
//   6 줄로 재현된다 — 남의 모듈이 `slot` 을 export 하기만 하면:
//       use m1 from "…" .          rem m1 이 slot 을 export 한다
//       fn f … do  var slot be u64 7 .  return slot .  end   → **E-VISIBILITY**
//   `use` 를 빼면 초록이다. 즉 **내 지역 변수의 합법성이 남의 모듈에 달려 있었다.**
//   SPEC-002 는 해상 순서를 **지역 → 모듈 → import** 라고 **이미 적어 뒀다**(§4단 중첩).
//   틀린 것은 명세가 아니라 이 검사기다 — 이 자리는 자기 모듈 우선까지는 배웠는데
//   (아래 ★ 주석) **지역은 아예 세지 않았다.**
//   ☞ 값이 큰 이유: 조합 게이트의 아픈 쌍 상당수가 이것이다. `hashmap` 의 `var slot`,
//     `growvec`·`strbuf` … 라이브러리가 **평범한 지역 이름을 쓸 수 없었다.**
//   ★ 근사는 **op 단위 과대근사**다: 이 op 어딘가에서 묶인 이름이면 이 op 안의 맨이름
//     사용은 지역 참조로 본다. 바인딩 **앞**에서 쓰는 경우를 놓치지만 그것은 미정의
//     이름 오류로 **다른 검사가 잡는다** — 여기서 두 번 잡을 일이 아니다.
typedef struct { proven_u8str_view_t *n; proven_size_t c, cap; } ck_locset_t;
static ck_locset_t g_ck_loc;   // 이 파일의 다른 표들과 같은 규율(단일 스레드 검사기)
static void ck_loc_add(proven_u8str_view_t n) {
    if (!n.size) return;
    for (proven_size_t i = 0; i < g_ck_loc.c; i++)
        if (proven_u8str_view_eq(g_ck_loc.n[i], n)) return;
    LOW_FIT(g_ck_loc.n, g_ck_loc.cap, g_ck_loc.c + 1);
    g_ck_loc.n[g_ck_loc.c++] = n;
}
static bool ck_loc_has(proven_u8str_view_t n) {
    for (proven_size_t i = 0; i < g_ck_loc.c; i++)
        if (proven_u8str_view_eq(g_ck_loc.n[i], n)) return true;
    return false;
}
// op 하나가 묶는 이름을 전부 모은다: 매개변수(`input <이름> …`) · `let`/`var` · `for <이름>`.
static void ck_loc_collect(const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && ck_atom(nd->kids[1])) {
        low_kw_t k = nd->kids[0]->tok.kw;
        if (k == LOW_KW_LET || k == LOW_KW_VAR || k == LOW_KW_FOR) ck_loc_add(nd->kids[1]->tok.lex);
    }
    for (proven_size_t i = 0; i + 1 < nd->nkids; i++)
        if (ck_atom(nd->kids[i]) && veq(nd->kids[i]->tok.lex, "input") && ck_atom(nd->kids[i + 1]))
            ck_loc_add(nd->kids[i + 1]->tok.lex);
    // ★ W-20261227-1943 — **액터의 상태 칸**도 그 액터 안에서는 제 이름이다(`state do got usize . end`). 전엔 빠져 있어, 한 단위의 다른
    //   모듈이 같은 이름의 op 을 내보내면(`io.got`) 제 상태를 읽는 자리가 «남의 것을 맨이름으로 불렀다» 로 거절됐다.
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "state") &&
        nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) {
        const low_cst_t *b = nd->kids[nd->nkids - 1];
        for (proven_size_t i = 0; i < b->nkids; i++)
            if (b->kids[i]->kind == LOW_CST_FORM && b->kids[i]->nkids >= 2 && ck_atom(b->kids[i]->kids[0])) ck_loc_add(b->kids[i]->kids[0]->tok.lex);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_loc_collect(nd->kids[i]);
}
// ★★★ 2026-10-23 — **`method <받는 값> <마디>* <op 이름>.` 의 마디와 op 이름은 모듈 이름공간의 것이 아니다** (결함 method-name-bare-op).
//   그 낱말들은 받는 값의 타입을 따라 찾는다(칸 이름, `<타입>.<이름>`). 이 걸음은 그것도 참조로 읽어, 한 단위에 같은 철자를
//   내보내는 모듈이 오면(`other.pw` · `bigint64.mod_exp`) «남의 export 를 맨이름으로 불렀다» 고 고발했다. `send` 의 메시지 자리와 같다.
//   내림이 op 이름 토큰에 점을 표시해 둔다(aux = ".") — 거기까지가 낱말이다. 받는 값은 본다.
//   돌려주는 값: 건너뛸 마지막 자식의 자리(없으면 i 그대로 — `method` 가 아니다).
static proven_size_t ck_vis_method_words(const low_cst_t *nd, proven_size_t i) {
    if (nd->kids[i]->kind != LOW_CST_ATOM || nd->kids[i]->tok.kw != LOW_KW_NONE ||
        !veq(nd->kids[i]->tok.lex, "method") || i + 2 >= nd->nkids) return i;
    for (proven_size_t j = i + 2; j < nd->nkids; j++) {
        const low_cst_t *a = nd->kids[j];
        if (a->kind != LOW_CST_ATOM || a->tok.kind != LOW_TOK_IDENT) return i;
        if (a->tok.aux.size == 1 && a->tok.aux.ptr[0] == (proven_u8)'.') return j;
    }
    return i;
}
static void ck_vis_walk(low_check_result_t *out, const low_cst_t *nd, const ck_vis_t *v,
                        proven_size_t nv, proven_u8str_view_t cur);
// ★★★ 2026-10-23 — **칸 이름은 그 구조체의 것이다** (결함 field-name-bare-export, 소유자 «칸 이름 결함은 고칩시다»).
//   구조체 몸의 칸 선언(`limbs u64 .`) · 리터럴의 칸 자리(`lit box do limbs v. . end`)의 첫 낱말은 칸 이름이고, 모듈 이름공간에서
//   찾는 이름이 아니다. 이 걸음은 그것을 참조로 읽어, 한 단위의 다른 모듈이 같은 철자를 내보내면(`bigint64.limbs`) E-VISIBILITY 를 냈다.
//   나무를 세우는 층은 이미 칸 이름을 잎으로 읽는다(`nest_collect_fields`, 2026-08-30). 칸의 타입 · 값은 그대로 본다.
static void ck_vis_fields(low_check_result_t *out, const low_cst_t *blk, const ck_vis_t *v,
                          proven_size_t nv, proven_u8str_view_t cur) {
    for (proven_size_t q = 0; q < blk->nkids; q++) {
        const low_cst_t *f = blk->kids[q];
        if (f->kind == LOW_CST_FORM && f->nkids >= 1 && ck_atom(f->kids[0]) && f->kids[0]->tok.kind == LOW_TOK_IDENT &&
            f->kids[0]->tok.kw == LOW_KW_NONE) {
            for (proven_size_t i = 1; i < f->nkids; i++) ck_vis_walk(out, f->kids[i], v, nv, cur);
        } else ck_vis_walk(out, f, v, nv, cur);
    }
}
static void ck_vis_walk(low_check_result_t *out, const low_cst_t *nd, const ck_vis_t *v,
                        proven_size_t nv, proven_u8str_view_t cur) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0])) {
        // `field <값> <칸>… .` — 값은 보고 칸 이름은 건너뛴다(칸 읽기 · `set field …` 의 자리 둘 다)
        if (nd->kids[0]->tok.kw == LOW_KW_NONE && veq(nd->kids[0]->tok.lex, "field")) {
            ck_vis_walk(out, nd->kids[1], v, nv, cur);
            for (proven_size_t i = 2; i < nd->nkids; i++) if (!ck_atom(nd->kids[i])) ck_vis_walk(out, nd->kids[i], v, nv, cur);
            return;
        }
        // `lit <타입 낱말…> do <칸> <값> . … end` — 타입은 보고 블록은 칸 자리로 읽는다
        if (nd->kids[0]->tok.kw == LOW_KW_LIT && nd->kids[1]->kind == LOW_CST_FORM) {
            const low_cst_t *tf = nd->kids[1];
            for (proven_size_t i = 0; i < tf->nkids; i++) {
                if (tf->kids[i]->kind == LOW_CST_BLOCK) ck_vis_fields(out, tf->kids[i], v, nv, cur);
                else ck_vis_walk(out, tf->kids[i], v, nv, cur);
            }
            for (proven_size_t i = 2; i < nd->nkids; i++) ck_vis_walk(out, nd->kids[i], v, nv, cur);
            return;
        }
    }
    if (nd->kind == LOW_CST_ATOM && nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t lx = nd->tok.lex;
        // ★ mono 인스턴스 이름(`op#type`)은 기계가 만든 것 — 한정 표면이 없다. 면제.
        bool inst = false;
        for (proven_size_t z = 0; z < lx.size; z++) if (lx.ptr[z] == (proven_u8)'#') { inst = true; break; }
        if (inst) goto kids;
        // ★ **지역이 먼저다** — 이 op 이 묶은 이름이면 남의 모듈을 볼 일이 없다(위 주석).
        if (ck_loc_has(lx)) goto kids;
        // 점 하나 = 한정 `M.member` 후보 — 이 검사는 narrow **전에** 돌므로 한정이 그대로 보인다.
        proven_size_t dot = lx.size, ndot = 0;
        for (proven_size_t z = 0; z < lx.size; z++)
            if (lx.ptr[z] == (proven_u8)'.') { if (dot == lx.size) dot = z; ndot++; }
        if (ndot == 1 && dot > 0 && dot + 1 < lx.size) {
            // 한정 참조: 비공개면 한정으로도 못 들어간다. (M 이 모듈이 아니면 필드 접근 — 침묵.)
            proven_u8str_view_t head = { .ptr = lx.ptr, .size = dot };
            proven_u8str_view_t tail = { .ptr = lx.ptr + dot + 1, .size = lx.size - dot - 1 };
            for (proven_size_t i = 0; i < nv; i++) {
                if (!proven_u8str_view_eq(v[i].name, tail) || !proven_u8str_view_eq(v[i].mod, head)) continue;
                if (proven_u8str_view_eq(v[i].mod, cur)) break;      // 제 모듈 — 자유롭다
                if (v[i].exported) break;                            // 내보낸 것 — 한정으로 자유롭다
                emit(out, "E-VISIBILITY",
                     "this name belongs to ANOTHER module and is not `export`ed — qualifying it does "
                     "not open the door. A module that cannot keep anything private is not a module, "
                     "it is a prefix. Mark it `export`, or stop reaching in (RFC-0011 §6.2)",
                     nd->tok.line);
                break;
            }
        } else if (ndot == 0) {
            // ★★★★★ **자기 모듈을 먼저 본다** (2026-08-07).
            //   전엔 이름이 같은 **첫** 항목을 집고, 그것이 남의 모듈이면 그 자리에서 거절했다 —
            //   **뒤에 자기 모듈의 같은 이름이 있어도 보지 않았다.**
            //   ⇒ `utf8` 과 `utf16` 처럼 **둘 다 `decode`·`next`·`count_chars` 를 export 하는**
            //     두 모듈이 한 단위에 오면, 자기 export 를 맨이름으로 부르는 자리마다
            //     E-VISIBILITY 가 났다. **순서를 뒤집으면 우는 쪽이 바뀐다**(실측) — 그것이
            //     이 결함의 서명이다: 판정이 **선언 순서**에 달려 있으면 그것은 규칙이 아니다.
            //   ☞ 규칙 자체는 옳았다(맨이름으로 남의 모듈을 넘지 못한다). **틀린 것은 탐색
            //     순서**였고, 그래서 "평평한 이름의 한계" 로 오래 기록돼 있었다.
            //     제 모듈 안에서 제 이름은 언제나 제 것이다.
            bool mine = false;
            for (proven_size_t i = 0; i < nv; i++)
                if (proven_u8str_view_eq(v[i].name, lx) &&
                    proven_u8str_view_eq(v[i].mod, cur)) { mine = true; break; }
            for (proven_size_t i = 0; !mine && i < nv; i++) {
                if (!proven_u8str_view_eq(v[i].name, lx)) continue;
                if (proven_u8str_view_eq(v[i].mod, cur)) break;      // 같은 모듈 — 자유롭다
                if (v[i].exported) {
                    // ★★★ 강제 플립(RFC-0011 §6.3): 내보냈어도 **bare 로는 못 넘는다** — 남의
                    //   모듈 이름은 **한정**으로 부른다. bare import(글롭)는 이 언어에 없다.
                    emit(out, "E-VISIBILITY",
                         "this name is another module's export, reached BARE — a cross-module name "
                         "must be QUALIFIED: write `<module>.<name>` (RFC-0011 qualified-by-default; "
                         "there is no glob import)",
                         nd->tok.line);
                    break;
                }
                emit(out, "E-VISIBILITY",
                     "this name belongs to ANOTHER module and is not `export`ed — a module that cannot "
                     "keep anything private is not a module, it is a prefix. Mark it `export`, or stop "
                     "reaching into another module's insides (RFC-0011 §6.2)",
                     nd->tok.line);
                break;
            }
        }
    }
kids:
    // ★★★ **선언되는 이름은 참조가 아니다.** `proc open …` 의 `open` 은 이 자리에서 *만들어지는*
    //   이름이지 남을 가리키는 이름이 아니다 — 그런데 액터 핸들러처럼 최상위 표에 없는 선언은
    //   남의 모듈이 우연히 같은 이름을 export 하면 **자기 선언이 침입으로 고발됐다**
    //   (io 의 핸들러 `open` 이 files 의 export `open` 때문에). 이름을 짓는 자리는 면제한다.
    {
        low_kw_t hk = (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM)
                        ? nd->kids[0]->tok.kw : LOW_KW_NONE;
        if (hk == LOW_KW_STRUCT) {                    // 칸 선언의 이름은 참조가 아니다(위 ck_vis_fields)
            for (proven_size_t i = 2; i < nd->nkids; i++) {
                if (nd->kids[i]->kind == LOW_CST_BLOCK) ck_vis_fields(out, nd->kids[i], v, nv, cur);
                else ck_vis_walk(out, nd->kids[i], v, nv, cur);
            }
            return;
        }
        if (hk == LOW_KW_FN || hk == LOW_KW_PROC || hk == LOW_KW_STRUCT || hk == LOW_KW_ACTOR ||
            hk == LOW_KW_TRAIT || hk == LOW_KW_ENUM || hk == LOW_KW_TYPE || hk == LOW_KW_NEWTYPE) {
            ck_vis_walk(out, nd->kids[0], v, nv, cur);
            for (proven_size_t i = 2; i < nd->nkids; i++) {
                if (nd->kids[i]->kind == LOW_CST_ATOM && veq(nd->kids[i]->tok.lex, "tests") &&
                    i + 1 < nd->nkids) { i++; continue; }
                // ★★★ 2026-09-25 — **머리의 절 낱말도 참조가 아니다** (결함 link-clause-false-visibility).
                //   절 낱말은 키워드가 아니라 맨 IDENT 라(low_is_clause_word), `link "…"` 의 `link` 를
                //   이름 참조로 읽었다. 그래서 **부르는 쪽 모듈이 `link` 라는 op 을 가지면**, 그것을 부른 적도
                //   없는 남의 모듈 머리가 «비공개 이름에 손댄다» 로 고발됐다(certverify 의 `proc link`).
                //   최소 재현이 오래 안 만들어진 까닭이 그것이다 — 겹치는 이름이 **소비자 쪽**에 있어야 했다.
                if (nd->kids[i]->kind == LOW_CST_ATOM && low_is_clause_word(nd->kids[i]->tok.lex)) continue;
                // ★★★ 2026-10-10 — **`call_builtin <이름>` 의 이름은 모듈 이름공간의 것이 아니다** (결함 call-builtin-false-visibility).
                //   빌트인 연산은 제 이름공간을 갖고 그 자리에서만 선다(RFC-0125 · RFC-0127 ⓒ). 그런데 이 걸음은 그 이름도 참조로 읽어,
                //   한 단위에 `hash`(export `sha256`)와 `call_builtin sha256 …` 을 쓰는 모듈(`hmac` · `rsa` · `tls13` …)이 함께 오면
                //   «남의 export 를 맨이름으로 불렀다» 로 고발했다 — 아홉 쌍이 그래서 한 프로그램에 못 들어갔다(1.7.0 에도 있었다).
                if (nd->kids[i]->kind == LOW_CST_ATOM && veq(nd->kids[i]->tok.lex, "call_builtin") &&
                    i + 1 < nd->nkids && nd->kids[i + 1]->kind == LOW_CST_ATOM) { i++; continue; }
                if (nd->kids[i]->kind == LOW_CST_ATOM && nd->kids[i]->tok.kw == LOW_KW_SEND &&
                    i + 2 < nd->nkids) {
                    ck_vis_walk(out, nd->kids[i + 1], v, nv, cur);
                    i += 2;
                    continue;
                }
                { proven_size_t mw = ck_vis_method_words(nd, i);
                  if (mw != i) { ck_vis_walk(out, nd->kids[i + 1], v, nv, cur); i = mw; continue; } }
                ck_vis_walk(out, nd->kids[i], v, nv, cur);
            }
            return;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        // ★ op 선언의 `tests <이름> .` 절은 **비계 연결**이다 — 검증 op 은 어느 모듈에서든
        //   이름으로 건다(모듈 링크의 존재 이유). 다음 원자(이름)를 면제한다.
        if (nd->kids[i]->kind == LOW_CST_ATOM && veq(nd->kids[i]->tok.lex, "tests") &&
            i + 1 < nd->nkids) { i++; continue; }
        // ★★★ 2026-10-10 — **`call_builtin <이름>` 의 이름은 모듈 이름공간의 것이 아니다** (결함 call-builtin-false-visibility).
        //   빌트인 연산은 제 이름공간을 갖고 그 자리에서만 선다(RFC-0125 · RFC-0127 ⓒ). 그런데 이 걸음은 그 이름도 참조로 읽어,
        //   한 단위에 `hash`(export `sha256`)와 `call_builtin sha256 …` 을 쓰는 모듈(`hmac` · `rsa` · `tls13` …)이 함께 오면
        //   «남의 export 를 맨이름으로 불렀다» 로 고발했다 — 아홉 쌍이 그래서 한 프로그램에 못 들어갔다(1.7.0 에도 있었다).
        if (nd->kids[i]->kind == LOW_CST_ATOM && veq(nd->kids[i]->tok.lex, "call_builtin") &&
            i + 1 < nd->nkids && nd->kids[i + 1]->kind == LOW_CST_ATOM) { i++; continue; }
        // ★★ `send <액터> <메시지> …` 의 **메시지 슬롯**도 면제한다 — 그 이름은 모듈
        //   이름공간에서 찾는 것이 아니라 **그 액터의 핸들러**에서 찾는다(수신자가 정한다).
        //   면제하지 않으면 남의 모듈이 우연히 같은 이름을 export 했다는 이유만으로
        //   내 액터에게 메시지를 못 보낸다 — 이름 지형이 남의 export 에 흔들리는 것이다.
        if (nd->kids[i]->kind == LOW_CST_ATOM && nd->kids[i]->tok.kw == LOW_KW_SEND &&
            i + 2 < nd->nkids) {
            ck_vis_walk(out, nd->kids[i + 1], v, nv, cur);   // 액터는 본다
            i += 2;                                          // 메시지 이름만 건너뛴다
            continue;
        }
        {   // `method` 의 마디와 op 이름(위 ck_vis_method_words) — 받는 값은 본다
            proven_size_t mw = ck_vis_method_words(nd, i);
            if (mw != i) { ck_vis_walk(out, nd->kids[i + 1], v, nv, cur); i = mw; continue; }
        }
        ck_vis_walk(out, nd->kids[i], v, nv, cur);
    }
}

// ★ 모듈 한정 정규화 (RFC-0011, 2026-07-25) — `M.member`(M=선언 모듈, 점 하나)를 bare `member` 로 좁힌다.
//   이래야 모든 이름-검증기(타입·트레이트·requires·qualifier·comptime)가 bare 를 보고 통과한다. IR 도 같은
//   CST 를 쓰므로 bare 로 해소(실 lib op 은 접두어라 빌트인과 안 겹침). additive: 한정 이름을 돕고 bare 는 불변.
static void ck_narrow_walk(const low_cst_t *nd, const proven_u8str_view_t *mods, proven_size_t nmods) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM && nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t v = nd->tok.lex;
        proven_size_t dot = v.size, ndot = 0;
        for (proven_size_t i = 0; i < v.size; i++)
            if (v.ptr[i] == (proven_u8)'.') { if (dot == v.size) dot = i; ndot++; }
        if (ndot == 1 && dot > 0 && dot + 1 < v.size) {
            proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
            for (proven_size_t m = 0; m < nmods; m++)
                if (proven_u8str_view_eq(head, mods[m])) {
                    low_cst_t *mut = (low_cst_t *)nd;
                    mut->tok.lex.ptr = v.ptr + dot + 1;
                    mut->tok.lex.size = v.size - dot - 1;
                    mut->qual_mod = head;   // ★ 가리킨 모듈을 남긴다(위 low_cst.h 의 주석)
                    break;
                }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_narrow_walk(nd->kids[i], mods, nmods);
}
// ★★★★ **별칭은 덧이름이 아니라 바꿔 부르기다** (RFC-0115 §8-24 · 정본 §6.10.2(4b), 2026-09-17).
//
//   `use files as f .` 를 적고 나면 그 모듈을 부를 이름은 **`f` 하나**다. 앞선 판은 `files.open` 도
//   함께 받았다(실측) — 그러면 같은 모듈을 두 이름으로 부르는 코드가 생기고, 읽는 사람이 둘이
//   같은 것인지 확인해야 한다. 별칭을 적은 까닭은 원래 이름이 불편해서인데, 그 이름이 계속 서 있으면
//   별칭이 한 일이 없다. 「한 뜻에 한 철자」.
static void ck_alias_walk(low_check_result_t *out, const low_cst_t *nd,
                          const proven_u8str_view_t *old, const proven_u8str_view_t *nw,
                          proven_size_t n) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM && nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t v = nd->tok.lex;
        proven_size_t dot = v.size;
        for (proven_size_t i = 0; i < v.size; i++)
            if (v.ptr[i] == (proven_u8)'.') { dot = i; break; }
        if (dot > 0 && dot + 1 < v.size) {
            proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
            for (proven_size_t m = 0; m < n; m++)
                if (proven_u8str_view_eq(head, old[m])) {
                    // ★ 진단은 문구를 **가리킨다**(복사하지 않는다). 그래서 문구에 **그 자리에서만
                    //   달라지는 것**(멤버 이름)을 넣으면, 같은 별칭의 두 번째 자리가 첫 번째의 문구를
                    //   덮는다 — 실측으로 확인했다(E-CLAUSE-ORDER 가 같은 함정을 적어 두었다).
                    //   ⇒ 별칭마다 한 칸을 두고, 문구에는 **별칭만** 넣는다.
                    static char abuf[64][288];
                    char *buf = abuf[m < 64 ? m : 63];
                    low_bfmt(buf, sizeof abuf[0],
                             "this unit renamed that module with `as`, so its name here is `{}` — "
                             "the original name no longer stands. One thing, one spelling: if both "
                             "names worked, a reader would have to check that they mean the same "
                             "module. Write the member under `{}.`",
                             low_sv((const char *)nw[m].ptr, (int)nw[m].size),
                             low_sv((const char *)nw[m].ptr, (int)nw[m].size));
                    emit_at(out, "E-USE-ALIASED", buf, nd);
                    break;
                }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_alias_walk(out, nd->kids[i], old, nw, n);
}
void ck_use_aliased(low_check_result_t *out, const low_parse_result_t *pr) {
    LOW_TABLE(proven_u8str_view_t, old, pr->nforms); LOW_TABLE(proven_u8str_view_t, nw, pr->nforms); proven_size_t n = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw != LOW_KW_USE || !ck_atom(f->kids[1])) continue;
        for (proven_size_t j = 2; j + 1 < f->nkids; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "as") && ck_atom(f->kids[j + 1])) {
                old[n] = f->kids[1]->tok.lex; nw[n] = f->kids[j + 1]->tok.lex; n++; break;
            }
    }
    if (!n) return;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) &&
            f->kids[0]->tok.kw == LOW_KW_USE) continue;          // `use` 줄 자신은 원래 이름을 적는 자리다
        ck_alias_walk(out, f, old, nw, n);
    }
}
// ★ W-20261227-1943 — **제 모듈의 op 을 부르는 맨이름에도 모듈을 적어 둔다.** 맨이름은 늘 제 모듈을 가리킨다(남의 것은 한정해야 닿는다).
//   그런데 이름만으로 찾는 검사들은 단위의 첫 일치를 집어, `io.verdict` 의 부름을 앱의 `verdict` 로 읽고 «`errors` 를 내지 않는다» 고 알렸다.
//   같은 이름의 op 이 **다른 모듈에도 있을 때만** 적는다 — 그 밖의 나무는 한 글자도 바뀌지 않는다.
static void ck_own_walk(const low_cst_t *nd, const low_nidx_t *ix, const proven_u8str_view_t *omod, proven_u8str_view_t cur) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kind == LOW_TOK_IDENT &&
        nd->kids[0]->tok.kw == LOW_KW_NONE && !nd->kids[0]->qual_mod.size) {
        bool mine = false, other = false;
        for (int64_t i = low_nidx_first(ix, nd->kids[0]->tok.lex); i >= 0; i = low_nidx_next(ix, i)) {
            if (proven_u8str_view_eq(omod[i], cur)) mine = true; else other = true;
        }
        if (mine && other) ((low_cst_t *)nd->kids[0])->qual_mod = cur;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_own_walk(nd->kids[i], ix, omod, cur);
}
static void ck_own_names(const low_parse_result_t *pr) {
    proven_u8str_view_t *omod = low_zalloc(pr->nforms ? pr->nforms : 1, sizeof *omod);
    if (!omod) return;
    low_nidx_t ix = { 0 };
    proven_u8str_view_t cur = { 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0]) || !ck_atom(f->kids[1])) continue;
        const low_kw_t k = f->kids[0]->tok.kw;
        if (k == LOW_KW_MODULE) { cur = f->kids[1]->tok.lex; continue; }
        if (k != LOW_KW_FN && k != LOW_KW_PROC) continue;
        omod[i] = cur; (void)low_nidx_add(&ix, f->kids[1]->tok.lex, (uint32_t)i);
    }
    if (low_nidx_usable(&ix)) {
        cur = (proven_u8str_view_t){ 0 };
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
            if (f->kids[0]->tok.kw == LOW_KW_MODULE && ck_atom(f->kids[1])) { cur = f->kids[1]->tok.lex; continue; }
            if (cur.size && f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK && (f->kids[0]->tok.kw == LOW_KW_FN || f->kids[0]->tok.kw == LOW_KW_PROC))
                ck_own_walk(f->kids[f->nkids - 1], &ix, omod, cur);
        }
    }
    low_nidx_free(&ix);
    low_free(omod);
}
proven_size_t ck_unit_names(const low_parse_result_t *pr) {
    proven_size_t n = pr->nforms;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        const low_cst_t *b = f->nkids ? f->kids[f->nkids - 1] : NULL;
        if (b && b->kind == LOW_CST_BLOCK) n += b->nkids;
    }
    return n;
}
void ck_narrow_qual(const low_parse_result_t *pr) {
    LOW_TABLE(proven_u8str_view_t, mods, pr->nforms); proven_size_t nmods = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) &&
            f->kids[0]->tok.kw == LOW_KW_MODULE && ck_atom(f->kids[1]))
            mods[nmods++] = f->kids[1]->tok.lex;
    }
    if (nmods) for (proven_size_t i = 0; i < pr->nforms; i++) ck_narrow_walk(pr->forms[i], mods, nmods);
    if (nmods > 1) ck_own_names(pr);
}

// ★★★★★ **좁히기는 검사기만의 일이 아니다** (결함 노트 #77, 2026-09-16).
//   `M.member` → bare 좁히기가 `low_check` 안에서만 돌아서, `--run`·`--emit-c` 는 좁혀지지 않은
//   나무를 봤다: 하강은 `case sizes.small` 을 갈래로 못 알아보고 «이름 하나 묶기»로 읽어 그 갈래가
//   **모든 값을 잡았다**(500=`big` 이 첫 갈래를 돌아 1). 한 나무를 두 층이 다르게 읽으면 틀린다.
void low_narrow_qualified(const low_parse_result_t *pr) { ck_narrow_qual(pr); }

// ★ import 는 이름을 덮어쓰지 않는다 (RFC-0011, 2026-07-25) — 바인딩 이름(별칭 Y, 또는 모듈 X)이
//   다른 import 바인딩이나 최상위 선언과 겹치면 `E-NAME-COLLISION`. glob 이 없으므로 충돌면은 낱말 하나뿐.
void ck_import_noshadow(low_check_result_t *out, const low_parse_result_t *pr) {
    // ★ import 스코프는 **모듈**이다 — 유닛이 아니다. 여러 파일이 한 유닛으로 이어져도
    //   `module vecs` 의 `use allocs` 와 `module vecgrow` 의 `use allocs` 는 **다른 스코프**다.
    //   유닛 전역으로 세면 두 파일이 같은 의존을 갖는 것만으로 거짓 E-NAME-COLLISION 이 났다.
    proven_size_t vcap = pr->nforms ? pr->nforms : 1;
    proven_u8str_view_t *bind = low_need(vcap, sizeof *bind), *decl = low_need(vcap, sizeof *decl);
    proven_u32 *bl = low_need(vcap, sizeof *bl);
    proven_size_t nb = 0, ndc = 0;
    proven_u8str_view_t modname = { 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_MODULE && ck_atom(f->kids[1])) {
            modname = f->kids[1]->tok.lex; nb = 0; ndc = 0;      // 새 모듈 = 새 import 스코프
            continue;
        }
        if (kw == LOW_KW_USE && ck_atom(f->kids[1])) {
            // 바인딩 = `as <alias>` 가 있으면 alias, 없으면 모듈 이름(kids[1]).
            proven_u8str_view_t nm = f->kids[1]->tok.lex; proven_u32 ln = f->kids[1]->tok.line;
            for (proven_size_t j = 2; j + 1 < f->nkids; j++)
                if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "as") && ck_atom(f->kids[j + 1])) {
                    nm = f->kids[j + 1]->tok.lex; ln = f->kids[j + 1]->tok.line; break;
                }
            for (proven_size_t k = 0; k < nb; k++)
                if (proven_u8str_view_eq(bind[k], nm))
                    emit(out, "E-NAME-COLLISION",
                         "two imports bind the SAME name — an import may never overwrite a name that is "
                         "already in scope. Give one an `as <alias>` so both are visible (RFC-0011)", ln);
            for (proven_size_t k = 0; k < ndc; k++)
                if (proven_u8str_view_eq(decl[k], nm) && !proven_u8str_view_eq(nm, modname))
                    emit(out, "E-NAME-COLLISION",
                         "an import binds a name that a top-level declaration already uses — an import may "
                         "never overwrite a name in scope. Rename one, or `use … as <alias>` (RFC-0011)", ln);
            if (nb < vcap) { bind[nb] = nm; bl[nb] = ln; nb++; }
            continue;
        }
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC && kw != LOW_KW_STRUCT && kw != LOW_KW_ENUM &&
            kw != LOW_KW_TYPE && kw != LOW_KW_NEWTYPE && kw != LOW_KW_ACTOR && kw != LOW_KW_TRAIT) continue;
        if (!ck_atom(f->kids[1])) continue;
        proven_u8str_view_t dn = f->kids[1]->tok.lex;
        for (proven_size_t k = 0; k < nb; k++)
            if (proven_u8str_view_eq(bind[k], dn) && !proven_u8str_view_eq(dn, modname))
                emit(out, "E-NAME-COLLISION",
                     "an import binds a name that a top-level declaration already uses — an import may "
                     "never overwrite a name in scope. Rename one, or `use … as <alias>` (RFC-0011)", bl[k]);
        if (ndc < vcap) { decl[ndc++] = dn; LOW_HWM("check:vis-decls", ndc, vcap); }
    }
    low_free(bind); low_free(decl); low_free(bl);
}

void ck_visibility(low_check_result_t *out, const low_parse_result_t *pr) {
    proven_size_t vcap = pr->nforms ? pr->nforms : 1;
    ck_vis_t *v = low_need(vcap, sizeof *v);
    proven_size_t nv = 0;
    proven_u8str_view_t cur = { 0 };
    bool multi = false;

    // ① 최상위 이름 → 소유 모듈 · export 여부
    for (proven_size_t i = 0; i < pr->nforms && nv < vcap; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_MODULE && f->nkids >= 2 && ck_atom(f->kids[1])) {
            if (cur.size) multi = true;
            cur = f->kids[1]->tok.lex;
            continue;
        }
        // ★★★ **trait · contract · actor 도 최상위 이름이다** — 그런데 이 표에 없었다.
        //   ⇒ **비공개 trait 를 남의 모듈이 그냥 썼다**(충족까지 했다). 아무도 안 물었다.
        //   *"모듈이 아무것도 감출 수 없으면 그것은 모듈이 아니라 접두사다"* — 절반만 지켰다.
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC && kw != LOW_KW_STRUCT &&
            kw != LOW_KW_ENUM && kw != LOW_KW_TYPE && kw != LOW_KW_LET &&
            kw != LOW_KW_TRAIT && kw != LOW_KW_CONTRACT && kw != LOW_KW_ACTOR) continue;
        if (f->nkids < 2 || !ck_atom(f->kids[1])) continue;
        v[nv].name = f->kids[1]->tok.lex; v[nv].mod = cur;
        v[nv].exported = f->is_export;
        nv++;
    }
    if (!multi) { low_free(v); return; }      // 모듈이 하나면 가릴 것이 없다

    // ② 각 op 의 본문에서 **다른 모듈의 비공개 이름**을 쓰는가
    cur = (proven_u8str_view_t){ 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_MODULE && f->nkids >= 2 && ck_atom(f->kids[1])) { cur = f->kids[1]->tok.lex; continue; }
        // ★ op 의 **본문**만 보면 안 된다 — `satisfies T .`(struct) · `requires <trait> t .`(경계)
        //   같은 **선언 자리**에서도 남의 모듈 이름을 쓴다. **선언 전체**를 훑는다.
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC && kw != LOW_KW_STRUCT &&
            kw != LOW_KW_ACTOR) continue;
        // ★★★ **단형화 인스턴스의 본문은 저자의 코드가 아니다** (2026-07-26).
        //   `a.use_t s x` 를 부르면 인스턴스 `use_t#s` 가 **틀이 있던 자리**(= 틀의 모듈)에
        //   놓이는데, 그 본문은 **호출자의 타입** `s` 를 참조한다 ⇒ "남의 모듈의 비공개 이름"
        //   으로 고발됐다. 저자가 쓴 것은 호출 한 줄이고 그것은 이미 검사됐다(제 모듈의 `s`,
        //   한정된 `a.use_t`). 기계가 만든 몸을 저자에게 청구하면 **제네릭이 모듈을 못 넘는다.**
        if (f->nkids >= 2 && ck_atom(f->kids[1])) {
            proven_u8str_view_t dn = f->kids[1]->tok.lex;
            bool inst = false;
            for (proven_size_t z = 0; z < dn.size; z++)
                if (dn.ptr[z] == (proven_u8)'#') { inst = true; break; }
            if (inst) continue;
        }
        // ★ 이 최상위 form(대개 op 하나)이 묶는 이름을 먼저 모은다 — 지역이 먼저이므로.
        g_ck_loc.c = 0;
        ck_loc_collect(f);
        ck_vis_walk(out, f, v, nv, cur);
    }
    low_free(v);
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **엔트리 포인트** — 이 언어로 **실행 파일을 만들 수 있게 한다** (RFC-0030)
//
//   RFC-0030 은 **채택**됐고 **구현이 0** 이었다. `entry` 도 `main` 도 종료 상태도 **문자열조차
//   없었다.** 즉 **이 언어로 프로그램을 만들 수 없었다** — 라이브러리만 만들 수 있었다.
//
//   D1: 엔트리는 **특별한 폼이 아니라 지정된 보통 op** 이다. 관례 이름 **`main`**.
//       보일러플레이트 0 (`public static void main(String[])` 류 의례 없음).
//   D3: **종료 상태는 엔트리의 출력이 정한다** — 수동 `exit()` 불요.
//         output void .   → 언제나 정상 종료(0)
//         output u8 .     → **그 값이 곧 OS 종료 코드**
//
//   ★ v1 의 한계(정직하게): **엔트리는 인자를 받지 않는다.** RFC-0030 D2 는 args/env 를
//     **capability 입력**으로 받으라고 한다(argv 매직 아님) — 그런데 **capability(RFC-0011)가
//     아직 안 지어졌다.** 그래서 **못 한다고 말한다**: 인자를 선언하면 E-ENTRY-PARAMS.
//     **argv 매직 파라미터를 임시로 넣지 않는다** — 그것은 RFC 가 명시적으로 거부한 것이다.
void ck_entry(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        if (!ck_atom(f->kids[1]) || !veq(f->kids[1]->tok.lex, "main")) continue;

        low_op_header_t h = low_op_header(f);
        // ★ RFC-0030 D2′ — 엔트리 파라미터는 **전부 capability** 여야 한다. 데이터 파라미터는
        //   곧 매직 argv 라서 D2 가 명시적으로 거부한 것이고, cap 이라도 **줄 수 없는 권한**
        //   (env·io — 아직 실체가 없다)을 받는 척하면 그것이 장식이다(§0). 지금 줄 수 있는
        //   것은 `cap args` 하나 — 목록은 실체가 생길 때마다 자란다.
        for (proven_size_t q = 0; q < h.np; q++) {
            proven_size_t capw = 0; bool is_cap = false;
            for (proven_size_t w = h.p[q].ts; w < h.p[q].te && w < f->nkids; w++)
                if (ck_atom(f->kids[w]) && veq(f->kids[w]->tok.lex, "cap")) { is_cap = true; capw = w; break; }
            if (!is_cap) {
                emit(out, "E-ENTRY-PARAMS",
                     "the entry point takes CAPABILITY inputs only (`input a cap args .`). A data "
                     "parameter here would be a magic argv — RFC-0030 D2 rejects that: arguments "
                     "are a RIGHT the runtime hands you, queried via `count`/`arg` on the cap",
                     f->kids[1]->tok.line);
                continue;
            }
            // ★ 줄 수 있는 cap 만 받는다. 목록은 **실체가 생길 때마다 자란다** —
            //   args(2026-07-19) → + env(같은 날). io 는 RFC-0069 의 실체가 먼저다.
            bool givable = false;
            if (capw + 1 < h.p[q].te && capw + 1 < f->nkids && ck_atom(f->kids[capw + 1])) {
                proven_u8str_view_t kd = f->kids[capw + 1]->tok.lex;
                givable = veq(kd, "args") || veq(kd, "env") || veq(kd, "io") ||
                          veq(kd, "allocator") ||   // ★ A3 — RFC-0043 의 할당 권한
                          // ★★★★ **자라는 뿌리 — cap heap** (RFC-0112 D2(2) · WO-0211). 호스티드에서만 줄 수 있다 —
                          //   프리스탠딩은 `ck_alloc_cap` 이 `E-HEAP-NOHOST` 로 먼저 거절한다.
                          veq(kd, "heap") ||
                          veq(kd, "file_system") ||  // ★ A4 — RFC-0069 §6 의 파일 권한
                          veq(kd, "net") ||          // ★ 소켓 — cap net (socketpair loopback)
                          veq(kd, "process") ||      // ★ 프로그램 띄우기 — cap process (RFC-0136)
                          veq(kd, "tty") ||          // ★ 터미널 — cap tty (raw·키·크기)
                          // ★★★★★ **원자 연산 — cap atomic** (2026-08-07, 소유자 결정).
                          //   이것이 없어서 `lib/spsc.low` 을 **어떤 실물 프로그램도 부를 수
                          //   없었다**: 그 모듈의 모든 op 이 `cap atomic` 을 받는데 진입점이
                          //   그 권한을 못 받으니 사슬이 시작될 수가 없었다. 원장은 그것을
                          //   *"안 쓰는 모듈"* 로 셌지만 실은 **쓸 수 없는** 모듈이었다.
                          //   ☞ 다른 여섯과 달리 atomic 은 **OS 자원이 아니다** — 런타임이
                          //     건네줄 실체가 없고, 이 언어에서 cap 은 애초에 **값이 아니라
                          //     권리**다(`param_cap`). 그래서 목록에 넣는 것이 곧 실체다:
                          //     뜻은 *"이 코드가 원자 연산을 쓴다"* 는 표시이고, `effects
                          //     atomic` 과 짝을 이뤄 호출자에게 그 비용을 보이게 한다.
                          veq(kd, "atomic") ||
                          // ★★★ **시계 — cap clock** (RFC-0090 N1, 2026-08-07).
                          //   atomic 과 달리 이것은 **결정성을 깬다**: 같은 입력에 다른 답이다.
                          //   그래서 권한이 더 무겁고, 시그니처에 보이는 값도 더 크다.
                          veq(kd, "clock") ||
                          // ★★★ **난수 — cap random** (RFC-0090 N3b, 2026-08-11).
                          //   시계와 **같은 이유**로 권한이다: 결정성을 깬다 — 같은 입력에 다른 답.
                          //   ☞ 그런데 시계보다 무겁다. 시계는 *언제인가*를 새게 하고, 난수는
                          //     **키·토큰·주소 무작위화**의 재료다. 그 재료가 어디서 왔는지
                          //     시그니처에 안 적히면 그것을 쓴 코드는 감사할 수 없다.
                          //   ★ 재현 가능한 rng(`rng_seed`/`rng_next`)는 **권한이 없다** —
                          //     시드를 호출자가 주므로 순수 계산이다. 권한이 필요한 것은
                          //     **OS 에게 엔트로피를 달라고 하는 자리** 하나뿐이다.
                          veq(kd, "random") ||
                          // ★★ **씨로 들어가는 문 — cap c_abi** (2026-12-26, 소유자 결정 W-20261226-1534).
                          //   전엔 줄 수 없었고, 그래서 `main` 에서 시작하는 어떤 프로그램도 `extern` 을 부를 수 없었다.
                          veq(kd, "c_abi");
            }
            if (!givable)
                emit(out, "E-ENTRY-CAP",
                     "the entry asked for a capability the runtime cannot hand it yet — only "
                     "`cap args`, `cap env`, `cap io`, `cap allocator`, `cap heap`, `cap file_system`, `cap net`, `cap process`, `cap tty`, `cap atomic`, `cap random`, `cap clock` and `cap c_abi` are provided "
                     "(RFC-0030 D2\u2032). Declaring a right "
                     "nobody can grant would be decoration, and decoration is a lie. (The right to call C was "
                     "spelled `c` before language 1.43; it is `c_abi` now)",
                     f->kids[1]->tok.line);
        }

        // 종료 상태 = 출력 (D3). `void`/작은 정수 → 그 값. 또는 `result<T>E` → ok=0·error=code(RFC-0030 결정).
        bool ok = false;
        proven_size_t nw = 0;
        proven_u8str_view_t w0 = { 0 };
        for (proven_size_t j = h.out_s; j < h.out_e; j++)
            if (ck_atom(f->kids[j])) { if (nw == 0) w0 = f->kids[j]->tok.lex; nw++; }
        if (nw == 1 && (veq(w0, "void") || veq(w0, "u8") || veq(w0, "i32") || veq(w0, "u32"))) ok = true;
        else if (veq(w0, "result")) ok = true;   // ★ result<T>E — ok→종료 0·error→code(e) (RFC-0030 D3, 2026-07-17)
        if (!ok)
            emit(out, "E-ENTRY-OUTPUT",
                 "the entry point's OUTPUT is its EXIT STATUS (RFC-0030 D3) — no manual `exit()`. "
                 "It accepts `output void .` (always 0), `output u8 .` (that value IS the OS exit "
                 "code), or `output result <T> <E> .` (ok → 0, error → a nonzero code from the error "
                 "variant, printed to stderr)",
                 f->kids[1]->tok.line);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **`unsafe` 규율을 강제한다** — 수식자가 **장식**이었다 (RFC-0011 · SPEC-003 §21)
//
//   `effects unsafe .` 를 선언한 op 이 **`unsafe` 수식자 없이 통과했다.** 즉:
//     · 안전하지 않은 일을 하겠다고 **선언해 놓고**
//     · 그 자격을 **아무도 묻지 않았다.**
//   그리고 도구는 *"unsafe discipline is not enforced"* 라고 **자백만** 했다.
//
//   ⇒ 두 방향 다 검사한다:
//     · `effects unsafe` 인데 수식자가 없다      → **E-UNSAFE-UNDECLARED**
//     · `unsafe` 라고 붙였는데 unsafe 효과가 없다 → **E-UNSAFE-UNUSED**
//       (쓰지 않는 `unsafe` 는 **거짓 경보**다 — 진짜 unsafe 를 못 보게 만든다.)
void ck_unsafe(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        low_op_header_t h = low_op_header(f);
        bool decl_unsafe = false;
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++)
            if (ck_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "unsafe")) decl_unsafe = true;
        if (decl_unsafe && !f->is_unsafe)
            emit(out, "E-UNSAFE-UNDECLARED",
                 "this op declares the `unsafe` EFFECT but is not marked `unsafe`. The effect says "
                 "WHAT it does; the modifier says WHO takes responsibility. Write `unsafe proc …` "
                 "— an unsafe op that nobody signed for is exactly the hole the discipline exists "
                 "to close",
                 f->kids[1]->tok.line);
        if (!decl_unsafe && f->is_unsafe)
            emit(out, "E-UNSAFE-UNUSED",
                 "this op is marked `unsafe` but declares no `unsafe` effect. An `unsafe` that buys "
                 "nothing is a FALSE ALARM — and false alarms are how real ones stop being read. "
                 "Drop the modifier",
                 f->kids[1]->tok.line);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **`comptime` 값 파라미터를 강제한다** — 안 그러면 그 낱말이 **거짓말**이다
//
//   `input comptime n u8 .` 은 *"이 인자는 **컴파일타임 상수**다"* 라는 **선언**이다.
//   그런데 **런타임 값을 넘겨도 조용히 통과**했다:
//
//       fn g input comptime n u8 . input a u8 . …
//       fn f input x u8 . … do  return g x 1 .  end     →  ok · f(5) = 6
//
//   ★★ 그리고 이 자리는 원래 **W-NOT-YET 로 자백**하고 있었다. 제네릭을 지으면서
//     `comptime` 표식을 **살렸고**, 그때 **자백도 같이 지웠다.** 그러면 남는 것은
//     **조용한 거짓말**이고, **그것이 자백보다 나쁘다.**
//   ⇒ 이제 **강제한다**: comptime 자리의 인자는 **정수 리터럴** 또는 **모듈 상수**여야 한다.
//     (타입 파라미터는 단형화가 이미 강제한다 — 타입 이름이 아니면 인스턴스가 안 선다.)
bool ck_is_int_lit(proven_u8str_view_t v) {
    if (!v.size) return false;
    for (proven_size_t i = 0; i < v.size; i++) {
        proven_u8 ch = v.ptr[i];
        if (i == 0 && (ch == '-' || ch == '+') && v.size > 1) continue;
        if (!(ch >= '0' && ch <= '9') && ch != '_' && ch != 'x' && ch != 'X' &&
            !(ch >= 'a' && ch <= 'f') && !(ch >= 'A' && ch <= 'F')) return false;
    }
    return (v.ptr[0] >= '0' && v.ptr[0] <= '9') || v.ptr[0] == '-' || v.ptr[0] == '+';
}
// ★ MM4 — 정수 리터럴의 **값**(십진·0x16진·밑줄 허용). 실패면 false.
bool ck_int_val(proven_u8str_view_t v, proven_i64 *out) {
    if (!v.size) return false;
    proven_size_t i = 0; bool neg = false;
    if (v.ptr[0] == '-' || v.ptr[0] == '+') { neg = (v.ptr[0] == '-'); i = 1; if (v.size < 2) return false; }
    proven_u64 acc = 0; int base = 10;
    if (v.size - i >= 2 && v.ptr[i] == '0' && (v.ptr[i+1] == 'x' || v.ptr[i+1] == 'X')) { base = 16; i += 2; if (i >= v.size) return false; }
    bool any = false;
    for (; i < v.size; i++) {
        proven_u8 ch = v.ptr[i];
        if (ch == '_') continue;
        int d;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (base == 16 && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (base == 16 && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        else return false;
        if (d >= base) return false;
        acc = acc * (proven_u64)base + (proven_u64)d; any = true;
    }
    if (!any) return false;
    *out = neg ? (acc ? -(proven_i64)(acc - 1) - 1 : 0) : (proven_i64)acc;   // ★ 2026-11-26 — 2^63 을 뒤집어도 정의된 동작이게(low_ir.c 의 ir_int_lit 과 같다)
    return true;
}
// ★ MM4 — scrutinee 이름이 **부호 없는 정수 타입**(u8/u16/u32/u64)의 파라미터/지역이면 그 폭(비트)을
//   돌려준다(아니면 0). op 의 `input <name> <ty>` 와 본문의 `let/var <name> <ty>` 를 훑는다.
proven_u8 ck_uint_width_of(const low_cst_t *op, proven_u8str_view_t name) {
    if (!op || op->kind != LOW_CST_FORM) return 0;
    proven_u8str_view_t ty = { 0 };
    // 입력 절: `input <name> <ty> .` — op FORM 의 평평한 자식들에서 input 다음다음이 타입.
    for (proven_size_t i = 0; i + 2 < op->nkids; i++) {
        if (!ck_atom(op->kids[i]) || !veq(op->kids[i]->tok.lex, "input")) continue;
        if (ck_atom(op->kids[i+1]) && proven_u8str_view_eq(op->kids[i+1]->tok.lex, name) && ck_atom(op->kids[i+2]))
            ty = op->kids[i+2]->tok.lex;
    }
    // 본문 let/var: `let <name> <ty> …`
    const low_cst_t *bd = (op->nkids && op->kids[op->nkids-1]->kind == LOW_CST_BLOCK) ? op->kids[op->nkids-1] : NULL;
    if (bd) for (proven_size_t q = 0; q < bd->nkids; q++) {
        const low_cst_t *s = bd->kids[q];
        if (s->kind != LOW_CST_FORM || s->nkids < 3 || !ck_atom(s->kids[0])) continue;
        if ((s->kids[0]->tok.kw == LOW_KW_LET || s->kids[0]->tok.kw == LOW_KW_VAR) &&
            ck_atom(s->kids[1]) && proven_u8str_view_eq(s->kids[1]->tok.lex, name) && ck_atom(s->kids[2]))
            ty = s->kids[2]->tok.lex;
    }
    if (!ty.size) return 0;
    if (veq(ty, "u8")) return 8;
    if (veq(ty, "u16")) return 16;
    if (veq(ty, "u32")) return 32;
    if (veq(ty, "u64")) return 64;
    return 0;
}
static bool ck_is_module_const(const low_parse_result_t *pr, proven_u8str_view_t nm) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        if (f->kids[0]->tok.kw == LOW_KW_LET && ck_atom(f->kids[1]) &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, nm)) return true;
    }
    return false;
}
typedef struct { proven_u8str_view_t name; proven_u32 mask; proven_u32 lane; } ck_cts_t;   // comptime **값** 파라미터 비트 · 그 가운데 레인 수로 쓰이는 것

// ★★ RFC-0154 §8-19 (라) (2026-10-31 · 소유자 «다음 진행» · W-20261031-1610) — `comptime` 입력 자리가 받는 것을 넓힌다: 리터럴 · 모듈 상수에 더해
//   **같은 op 안의 지역 `let` 으로 값이 번역 시점에 접히는 것**(`let k u8 comptime add 2 3 . . .` · `let k u8 5 .`)과 `comptime <식>` 자체. 값은 상수이고
//   전처럼 실행 때 건네진다(실물 하나 — RFC-0021). 단 그 매개변수가 **레인 수**(`vec t n`)로 쓰이면 단형화가 값을 글에서 읽으므로 리터럴 ·
//   모듈 상수만 받는다(그대로). 접기는 이름 표 없이 한다 — 다른 모듈 상수를 읽는 지역 `let` 은 아직 받지 않는다.
static const low_cst_t *ck_find_let(const low_cst_t *nd, proven_u8str_view_t nm) {
    if (!nd || nd->kind == LOW_CST_ATOM) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) &&
        ck_atom(nd->kids[1]) && proven_u8str_view_eq(nd->kids[1]->tok.lex, nm)) return nd;
    for (proven_size_t i = 0; i < nd->nkids; i++) { const low_cst_t *r = ck_find_let(nd->kids[i], nm); if (r) return r; }
    return NULL;
}
static bool ck_folds(const low_cst_t *a, const low_cst_t *opf) {
    proven_i64 v; bool u;
    while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
    if (!a) return false;
    if (a->kind == LOW_CST_FORM && a->nkids == 2 && ck_atom(a->kids[0]) && veq(a->kids[0]->tok.lex, "comptime"))
        return low_ctfe_value(a->kids[1], NULL, &v, &u);
    if (!ck_atom(a) || a->tok.kind != LOW_TOK_IDENT || !opf) return false;
    const low_cst_t *lf = ck_find_let(opf, a->tok.lex);
    if (!lf || lf->kids[0]->tok.kw != LOW_KW_LET) return false;          // `var` 는 바뀔 수 있다
    low_cst_t *const *k = lf->kids;
    return low_ctfe_let_value(k + lf->nkids - 1, 1, NULL, &v, &u) || (lf->nkids >= 4 && low_ctfe_let_value(k + lf->nkids - 2, 2, NULL, &v, &u));
}
static const low_cst_t *ck_ct_opf;
static void ck_comptime_walk(low_check_result_t *out, const low_parse_result_t *pr,
                             const low_cst_t *nd, const ck_cts_t *tab, proven_size_t nt) {
    if (!nd) return;
    const low_cst_t *save_opf = ck_ct_opf;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) && (nd->kids[0]->tok.kw == LOW_KW_FN || nd->kids[0]->tok.kw == LOW_KW_PROC))
        ck_ct_opf = nd;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]))
        for (proven_size_t i = 0; i < nt; i++) {
            if (!tab[i].mask) continue;
            if (!proven_u8str_view_eq(nd->kids[0]->tok.lex, tab[i].name)) continue;
            for (proven_size_t p = 0; p < 16 && 1 + p < nd->nkids; p++) {
                if (!((tab[i].mask >> p) & 1u)) continue;
                const low_cst_t *a = nd->kids[1 + p];
                bool ok = ck_atom(a) && (ck_is_int_lit(a->tok.lex) ||
                                          ck_is_module_const(pr, a->tok.lex));
                const bool lane = (tab[i].lane >> p) & 1u;
                if (!ok && !lane && ck_folds(a, ck_ct_opf)) ok = true;   // §8-19 (라) — 번역 시점에 접히는 지역 `let` · `comptime <식>`
                if (!ok)
                    emit(out, "E-COMPTIME-ARG",
                         lane ? "this argument sits in a `comptime` parameter that is a LANE COUNT (`vec <t> <n>`), so it must be "
                                "an integer literal or a module `let` — the instance is named after the value written here"
                              : "this argument sits in a `comptime` parameter, so it must be a "
                                "COMPILE-TIME CONSTANT (an integer literal, a module `let`, a local `let` whose value folds when translating, "
                                "or `comptime <expr>`). A runtime value there makes the word `comptime` a lie — and the analysis, the "
                                "folding and the monomorphisation all believe it",
                         a->line ? a->line : nd->line);
            }
        }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_comptime_walk(out, pr, nd->kids[i], tab, nt);
    ck_ct_opf = save_opf;
}

void ck_comptime(low_check_result_t *out, const low_parse_result_t *pr) {
    LOW_TABLE(ck_cts_t, tab, pr->nforms); proven_size_t nt = 0;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        low_op_header_t h = low_op_header(f);
        proven_u32 m = 0;
        for (proven_size_t q = 0; q < h.np && q < 16; q++)
            if (h.p[q].is_comptime && h.p[q].core < f->nkids && ck_atom(f->kids[h.p[q].core]) &&
                !veq(f->kids[h.p[q].core]->tok.lex, "type"))     // 타입 파라미터는 단형화가 본다
                m |= 1u << q;
        if (!m) continue;
        proven_u32 lm = 0;
        for (proven_size_t q = 0; q < h.np && q < 16; q++) if (((m >> q) & 1u) && low_param_used_as_lane(f, h.p[q].name)) lm |= 1u << q;
        tab[nt].name = h.name; tab[nt].mask = m; tab[nt].lane = lm; nt++;
    }
    if (!nt) return;
    for (proven_size_t i = 0; i < pr->nforms; i++) ck_comptime_walk(out, pr, pr->forms[i], tab, nt);
}

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **계층 × 효과 게이팅** (RFC-0039 D4) — *"ATtiny 에 thread pool" = 컴파일 거부*
//
//   RFC-0039 의 D1 이 못박은 것: **동시성 *안전*은 코어이고, *런타임*은 라이브러리다.**
//   그러면 언어가 줄 것은 **런타임이 아니라 게이트**다:
//
//     · 하드웨어 규모(tier)가 **어떤 효과를 감당할 수 있는지** 선언한다.
//     · 그 규모가 못 감당하는 효과를 쓰는 op 은 **컴파일이 거부된다.**
//     · 그리고 **효과는 호출 사슬을 타고 전파되므로**, thread pool 을 부르는 코드는
//       **부르는 자리에서** 거부된다 — 링크 시간이 아니라 **컴파일 시간**에.
//
//   ⇒ **규모-기능 불일치를 정적으로 차단한다**(RFC-0039 D4). 그것이 이 RFC 의 약속이다.
//
//        t0  협력 floor (ATtiny·bare)   none unsafe panic state wait cancel
//        t1  small     (Cortex-M)       + io device
//        t2  rtos                       + alloc lock atomic blocking
//        t3  hosted    (OS·멀티코어)     전부 (page_fault detach 포함)
//
//   ★ 기본은 **t3**(호스트) — 아무것도 안 적으면 아무것도 안 막는다. 게이트는 **선언해야** 문다.

// ★★★ **`package` 매니페스트 — 지금까지 아무도 안 봤다** (RFC-0031 §6.1, 2026-07-20).
//
//   ☞ 실측: `package … end` 는 **무엇을 적든 통과**했다 — 모르는 열쇠말도, 빈 채로도,
//     **두 번 써도** `check: ok`. 프로젝트의 **정체를 말하는 파일**이 검사되지 않는 선언이었다.
//     RFC-0031 이 이 파일을 고정 이름으로 둔 근거가 *"도구·AI 가 소스 전체를 안 읽고 이것
//     하나만 읽어 정체를 싸게 파악한다"* 인데, **읽어서 믿을 수 없으면 그 값이 통째로 없다.**
//
//   ★★★ **형태를 RFC 와 다르게 정했다 — 어휘 비용 0 때문이다.**
//     RFC §6.1 은 `package … end` **블록**으로 그렸는데, 블록 머리는 파서가 `LOW_KW_*` 로
//     가르므로 **새 키워드가 필요하다**(43 → 44). 그런데 `build tier t0 .` 이 **이미 평평한
//     `<머리> <열쇠말> <값> .`** 으로 같은 일을 하고 있다.
//     ⇒ **`package <열쇠말> <값> .`** 로 간다. 새 키워드 **0**, 그리고 빌드 선언과 **같은
//       관용구**다 — 관용구가 둘이면 그것도 두 번째 표현이다(교훈 7).
//
//   ★ 지금 잰다: 열쇠말이 닫힌 집합인가 · `name` 과 `version` 이 있는가 · semver 인가 ·
//     같은 열쇠말이 두 번 오지 않는가.
//   ☞ 안 지은 것(정직히): deps(레지스트리) · feature · config · 엔트리 발견 · `use` 이행폐포.
//     **소비자가 생길 때** 짓는다(RFC-0031 은 P2 다).
bool ck_semver(proven_u8str_view_t v) {
    proven_size_t s = 0, e = v.size;
    if (e >= 2 && v.ptr[0] == '"' && v.ptr[e - 1] == '"') { s = 1; e--; }
    if (s >= e) return false;
    int dots = 0; bool digit = false;
    for (proven_size_t i = s; i < e; i++) {
        proven_byte_t c = v.ptr[i];
        if (c == '.') { if (!digit) return false; dots++; digit = false; }
        else if (c >= '0' && c <= '9') digit = true;
        else return false;
    }
    return dots == 2 && digit;
}

// ★★★ **멤버가 하나뿐인 `task_group` 이 `concurrent` 를 요구하면 증명 가능한 데드락**
//   (RFC-0022 D-A 트리거 (b) · RFC-0071 A5, 2026-07-20).
//
//   `concurrent` 는 *"동료가 돌아야 완결된다"* 는 뜻이다. 그룹의 멤버가 **하나뿐인데**
//   그 하나가 그것을 요구하면, **동료가 존재할 수 없다** — 부모는 그룹에서 기다리고 있다.
//   ⇒ 이것은 "느릴 수 있다" 가 아니라 **어떤 인터리빙으로도 안 끝난다**. 컴파일 시점에 안다.
//
//   ☞ 전엔 **런타임에만** 죽었다(E-VM-DEADLOCK / `panic: deadlock`). 실측 2026-07-20:
//     `check: ok` 인데 양 백엔드가 데드락으로 죽었다 — **도구가 아는 것을 안 말하고 있었다.**
//   ★ 이것이 RFC-0022 D-A 가 어휘 등재의 조건으로 요구한 **"무는 검사"** 다.
//     검사 없이 낱말만 넣으면 그것이 장식이고, §0 이 거절하는 그것이다.
void ck_lone_concurrent(low_check_result_t *out, const low_cst_t *nd,
                               const low_opinfo_t *tab, proven_size_t n) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "task_group")) {
        if (ck_group_members(nd) == 1) {
            unsigned e = EFF_NONE;
            for (proven_size_t i = 0; i < nd->nkids; i++) e |= walk_effects(nd->kids[i], tab, n);
            if (e & EFF_CONCURRENT)
                emit(out, "E-CONC-ALONE",
                     "this `task_group` spawns exactly ONE task, and that task needs a PEER to "
                     "finish (`concurrent` — a `chrecv` on an empty channel, or a `chsend` on a "
                     "full one). There is no peer: the parent is waiting on the group. This is not "
                     "\"might be slow\" — NO interleaving completes, so it is a provable deadlock, "
                     "and the compiler can see it here instead of letting it die at runtime. "
                     "Spawn the other side in the same group, or use `wait` I/O, which the KERNEL "
                     "wakes and which needs no peer (RFC-0022 D-A)",
                     nd->line);
        }
        return;   // 안쪽 그룹은 이 그룹이 답했다고 본다(중첩은 A5 밖 — 후속)
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_lone_concurrent(out, nd->kids[i], tab, n);
}

// 한 subtree 안에 `word` 원자가 있는가(비이행 — **직접** 나타나는 것만).
bool ck_subtree_has_atom(const low_cst_t *nd, const char *word) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) return veq(nd->tok.lex, word);
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_subtree_has_atom(nd->kids[i], word)) return true;
    return false;
}

// subtree 에서 `word` 원자에 닿는가 — **파일 내 op 을 따라 이행적으로**(호출 이름 원자 → 그 op
// 본체로 내려간다). 못 보는 op(외부/본체 없음)은 **따라가지 않는다** — 놓치면 그저 거부를 덜
// 할 뿐이라 안전한 방향이다. `seen` 은 재귀(op 이 자기·서로를 부름) 사이클 차단.
static bool ck_reaches_atom(const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t n,
                            const char *word, const low_opinfo_t **seen, proven_size_t *nseen,
                            proven_size_t cap) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) {
        if (veq(nd->tok.lex, word)) return true;
        // 이 원자가 **파일 내 op 의 이름**이면 그 op 의 본체로 이행한다(이름공간은 평면 —
        // op 이름과 같은 원자는 그 op 를 가리킨다: E-NAME-DUP 이 지역 가림을 이미 막는다).
        for (proven_size_t i = 0; i < n; i++) {
            if (!proven_u8str_view_eq(tab[i].name, nd->tok.lex) || !tab[i].body) continue;
            for (proven_size_t s = 0; s < *nseen; s++) if (seen[s] == &tab[i]) return false;
            if (*nseen < cap) seen[(*nseen)++] = &tab[i];
            return ck_reaches_atom(tab[i].body, tab, n, word, seen, nseen, cap);
        }
        return false;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_reaches_atom(nd->kids[i], tab, n, word, seen, nseen, cap)) return true;
    return false;
}

// ★★★ **≥2 멤버 `task_group` 인데 전원이 소비자면 증명 가능한 데드락**
//   (E-CONC-DEADLOCK — RFC-0022 D-A 트리거 (b) 의 다중 멤버판, 2026-07-22).
//
//   `E-CONC-ALONE` 은 멤버가 **하나**뿐인 그룹을 잡는다. 그런데 멤버가 **둘 이상**이어도
//   그 전부가 **받기만**(chrecv) 하고 **아무도 보내지 않으면**(chsend 부재) 똑같이 데드락이다:
//   빈 채널에서 모두가 막히고, 부모는 그룹 join 에서 기다린다 — 어떤 인터리빙도 안 끝난다.
//   ☞ 전엔 `task_group` 이 멤버 ≥2 면 `concurrent` 를 **무조건 흡수**했다(walk_effects) — 동료가
//     정말 **맞는 짝**(sender)인지 안 보고. 그래서 소비자 둘짜리 그룹이 `check: ok` 였고 런타임
//     에서만 E-VM-DEADLOCK 으로 죽었다(실측 2026-07-22). 도구가 아는 것을 안 말하고 있었다.
//
//   ★★★ **건전성(soundness)이 전부다 — 합법 프로그램을 절대 오거부하지 않는다.**
//     채널은 **분석한 op 밖**에서 먹여질 수 있다(파라미터로 받은 채널 · 다른 모듈의 sender ·
//     밖으로 새는 채널). 그래서 **송신이 존재할 여지가 조금이라도 있으면 거부하지 않는다.**
//     오직 다음이 **전부** 성립할 때만 거부한다 — 이때 송신은 **어디에도 존재할 수 없다**:
//       (1) 파일에 `use`(수입) 가 **없다** — 프로그램이 자기완결적이다(외부 코드/sender 불가).
//       (2) 파일 전체에 `chsend` 원자가 **하나도 없다** — 어떤 채널도 먹여지지 않는다.
//       (3) 그룹을 담은 op 가 **파라미터가 없다** — 채널이 지역 생성이라 호출자가 못 먹인다
//           (이 op 이 export 되어 다른 파일이 채널을 넘겨 보낼 여지도 없앤다).
//       (4) 그룹이 (파일 내 op 을 따라 이행적으로) **chrecv 에 닿는다** — 진짜 막히는 수신자다.
//     (1)+(2) 로 이 프로그램 어디에도 송신이 없고, (3) 으로 채널이 밖에서 안 들어오며, join 동안
//     도는 것은 그룹의 태스크뿐이다(부모는 join 에서 막혀 채널을 밖으로 내보내지도 못한다) —
//     그 태스크 전부가 받기만 한다. ⇒ **어떤 인터리빙도 안 끝나는, 증명된 데드락.**
//   ☞ (1)(2)(3) 은 **호출부**(driver)가 판정해 참일 때만 이 워커를 부른다. 여기선 (4) 만 본다.
//   ☞ 보수적으로 흘려보내는 것(잔여, 정직히): `use` 있는 파일 · chsend 가 하나라도 있는 파일 ·
//     채널을 파라미터로 받는 op. 이들은 런타임 데드락 검출기(E-VM-DEADLOCK)가 여전히 잡는다 —
//     좁고 건전한 검사가 넓고 불건전한 검사보다 낫다(합법 거부는 0 이어야 한다).
void ck_group_deadlock(low_check_result_t *out, const low_cst_t *nd,
                              const low_opinfo_t *tab, proven_size_t n) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "task_group")) {
        if (ck_group_members(nd) >= 2) {
            LOW_TABLE(const low_opinfo_t *, seen, n); proven_size_t nseen = 0;
            if (ck_reaches_atom(nd, tab, n, "chrecv", seen, &nseen, seen_cap))
                emit(out, "E-CONC-DEADLOCK",
                     "this `task_group`'s tasks wait to RECEIVE (`chrecv`) but NOTHING sends. There "
                     "is no `chsend` anywhere in this self-contained module (no `use` imports), and "
                     "the channels are created locally — the enclosing op takes no parameters, so no "
                     "caller can feed them either. Every task blocks on an empty channel while the "
                     "parent waits on the group: NO interleaving completes, so it is a PROVABLE "
                     "deadlock the compiler names here instead of letting it die at runtime "
                     "(E-VM-DEADLOCK). Add a producer (`chsend`), or a task that sends, in the same "
                     "group (RFC-0022 D-A — the multi-member sibling of E-CONC-ALONE)",
                     nd->line);
        }
        return;   // 안쪽 그룹은 이 그룹이 답했다고 본다(E-CONC-ALONE 과 같은 규율)
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_group_deadlock(out, nd->kids[i], tab, n);
}

// ★★★ **불일치 채널 데드락 — chsend 가 있어도, 그것이 *다른* 채널이면** (E-CONC-DEADLOCK 확장,
//   2026-07-22). `ck_group_deadlock`(위)은 모듈에 `chsend` 가 **하나라도** 있으면 통째로 손을
//   뗀다 — 채널이 불투명한 u64 라 "이 chsend 가 저 chrecv 의 짝인가"를 안 봤기 때문이다. 여기서는
//   **지역 채널의 정체(identity)를 추적**해 그 구멍을 좁힌다: 그룹의 한 태스크가 받는 채널에
//   **어떤 chsend 도 닿을 수 없음**을 증명하면, 다른 채널에 chsend 가 있어도 데드락이다.
//
//   ☞ 실측(2026-07-22): 아래 프로그램은 `check: ok` 인데 양 백엔드가 E-VM-DEADLOCK 으로 죽었다 —
//       proc cons input ch u64 . … chrecv ch …            (a 에서 받는다)
//       proc prod input ch u64 . … chsend ch 7 …          (b 를 쓰지만 **spawn 되지 않는다**)
//       proc drv … var a … channel . var b … channel .
//         task_group do  spawn cons a .  spawn cons a .  end (a 를 아무도 안 먹인다)
//     chsend 가 모듈에 **있으므로** ck_group_deadlock 은 안 돌았다. a 의 정체를 좇으면 송신자가
//     없음이 증명되고, 이제 컴파일 시점에 잡는다.
//
//   ★★★ **건전성이 전부다.** 채널 값이 **추적 못 하는 곳으로 새면**(별칭 `var d be c` · 비-spawn
//     호출 인자 · 반환 · 다른 채널로 send · 괄호/식 안 · set 재대입 · 빌트인에 전달) 곧바로
//     `untracked` 로 **보수 판정**하고 **절대 거부하지 않는다**. 태스크는 **인자로만** 값을 받으므로
//     (vm_tgroup: box=-1, 스케줄러가 인자만으로 부른다 — 암묵 캡처 없음), 지역 채널 c 를 가질 수
//     있는 코드는 **오직** 우리가 좇는 명시적 spawn-인자 사슬뿐이다. 그 사슬 전체에 chsend 가 없고
//     (=send 미설정) 새는 곳이 없으면(=untracked 미설정), c 에는 **송신자가 존재할 수 없다**.
//   ★ 전제(호출부 판정): 모듈에 `use` 없음 + 담은 op 이 **파라미터 없음**(c 가 밖에서 안 들어온다).
static const low_cst_t *cd_find_chan_decl(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        (nd->kids[0]->tok.kw == LOW_KW_VAR || nd->kids[0]->tok.kw == LOW_KW_LET) &&
        nd->kids[1]->kind == LOW_CST_ATOM && proven_u8str_view_eq(nd->kids[1]->tok.lex, name)) {
        for (proven_size_t i = 2; i + 1 < nd->nkids; i++)
            if (nd->kids[i]->kind == LOW_CST_ATOM && nd->kids[i]->tok.kw == LOW_KW_BE &&
                nd->kids[i + 1]->kind == LOW_CST_ATOM && veq(nd->kids[i + 1]->tok.lex, "channel"))
                return nd;   // `var/let NAME be … channel …` — 지역 채널 생성
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *r = cd_find_chan_decl(nd->kids[i], name);
        if (r) return r;
    }
    return NULL;
}

typedef struct { bool send, recv, untracked; } cd_flow_t;
typedef struct { const low_cst_t *form; proven_size_t pidx; } cd_visit_t;

// 채널 값(이름 `name`)의 **전 흐름**을 좇는다 — 이 몸체 `nd` 안의 모든 등장을 분류한다.
//   · chsend 의 채널 자리  → send   (누군가 이 채널에 보낸다)
//   · chrecv 의 채널 자리  → recv    (누군가 이 채널에서 받는다 — 짝 없으면 영영 막힌다)
//   · spawn P … name …    → P 의 그 파라미터로 **이행**해 계속 좇는다
//   · 그 밖의 자리         → untracked (별칭/반환/식/빌트인/재대입 등 — 좇을 수 없다 → 보수)
//   `decl` 은 `name` 을 **선언**하는 var/let form(있으면). 그 선언 자리(kids[1])는 사용이 아니다.
static void cd_flow(const low_cst_t *nd, proven_u8str_view_t name, const low_cst_t *decl,
                    const low_opinfo_t *tab, proven_size_t n,
                    cd_visit_t *vis, proven_size_t *nvis, proven_size_t vcap, cd_flow_t *fl) {
    if (!nd) return;
    if (nd->kind != LOW_CST_FORM && nd->kind != LOW_CST_BLOCK && nd->kind != LOW_CST_GROUP) return;
    bool is_spawn = nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
                    veq(nd->kids[0]->tok.lex, "spawn");
    bool is_bind  = nd->kind == LOW_CST_FORM && nd->nkids > 1 && nd->kids[0]->kind == LOW_CST_ATOM &&
                    (nd->kids[0]->tok.kw == LOW_KW_VAR || nd->kids[0]->tok.kw == LOW_KW_LET);
    // 이 form 의 **직속 원자 자식**을 그 자리(부모 문맥)에서 분류한다.
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (k->kind != LOW_CST_ATOM || !proven_u8str_view_eq(k->tok.lex, name)) continue;
        if (is_bind && i == 1) {                       // 이 form 이 name 을 **바인딩**한다
            if (nd == decl) continue;                  //   원 선언이면 — 사용 아님, 건너뜀
            fl->untracked = true; continue;            //   그 밖의 재바인딩/가림 → 보수
        }
        const low_cst_t *prev = (i >= 1) ? nd->kids[i - 1] : NULL;
        if (prev && prev->kind == LOW_CST_ATOM && veq(prev->tok.lex, "chsend")) { fl->send = true; continue; }
        if (prev && prev->kind == LOW_CST_ATOM && veq(prev->tok.lex, "chrecv")) { fl->recv = true; continue; }
        if (is_spawn && i >= 2 && nd->kids[1]->kind == LOW_CST_ATOM) {
            proven_size_t argk = i - 2;                // spawn P a0 a1 … → 인자 자리
            const low_opinfo_t *P = NULL;
            for (proven_size_t t = 0; t < n; t++)
                if (proven_u8str_view_eq(tab[t].name, nd->kids[1]->tok.lex)) { P = &tab[t]; break; }
            if (!P || !P->body || !P->form) { fl->untracked = true; continue; }
            low_op_header_t hh = low_op_header(P->form);
            if (hh.too_many || argk >= hh.np) { fl->untracked = true; continue; }
            bool seen = false;
            for (proven_size_t v = 0; v < *nvis; v++)
                if (vis[v].form == P->form && vis[v].pidx == argk) { seen = true; break; }
            if (seen) continue;                        // 그 (op,파라미터)는 이미 다 좇았다
            if (*nvis < vcap) vis[(*nvis)++] = (cd_visit_t){ P->form, argk };
            else { fl->untracked = true; continue; }   // 깊이 한계 → 보수
            cd_flow(P->body, hh.p[argk].name, NULL, tab, n, vis, nvis, vcap, fl);
            continue;
        }
        fl->untracked = true;                          // 그 밖의 자리 → 좇을 수 없다
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        cd_flow(nd->kids[i], name, decl, tab, n, vis, nvis, vcap, fl);
}

// 지역 채널 c(`ebody` 안, 선언 `decl`)가 **증명 가능하게 송신자가 없는가** — 흐름이 전부
//   추적되고(untracked 미설정) chsend 가 하나도 안 닿으면(send 미설정) 참.
static bool cd_chan_provably_unfed(const low_cst_t *ebody, proven_u8str_view_t cname,
                                   const low_cst_t *decl, const low_opinfo_t *tab, proven_size_t n) {
    LOW_TABLE(cd_visit_t, vis, n * LOW_HDR_MAXP); proven_size_t nvis = 0; cd_flow_t fl = { 0 };
    cd_flow(ebody, cname, decl, tab, n, vis, &nvis, vis_cap, &fl);
    return !fl.untracked && !fl.send;
}

// op P 가 자기 파라미터 k 에서 (이행적으로) **받는가**(chrecv) — 흐름이 추적되는 한.
static bool cd_param_recvs(const low_opinfo_t *P, proven_size_t k,
                           const low_opinfo_t *tab, proven_size_t n) {
    if (!P || !P->body || !P->form) return false;
    low_op_header_t h = low_op_header(P->form);
    if (h.too_many || k >= h.np) return false;
    LOW_TABLE(cd_visit_t, vis, n * LOW_HDR_MAXP); proven_size_t nvis = 0; cd_flow_t fl = { 0 };
    vis[nvis++] = (cd_visit_t){ P->form, k };
    cd_flow(P->body, h.p[k].name, NULL, tab, n, vis, &nvis, vis_cap, &fl);
    return fl.recv && !fl.untracked;
}

// 그룹의 spawn 멤버들을 훑어(중첩 그룹 경계는 넘지 않는다) 지역 채널의 죽은 수신자를 찾는다.
static void cd_group_scan(const low_cst_t *nd, const low_cst_t *group, const low_cst_t *ebody,
                          const low_opinfo_t *tab, proven_size_t n, bool *dead, proven_u32 *line) {
    if (!nd || *dead) return;
    if (nd != group && nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "task_group"))
        return;                                        // 중첩 그룹 — 그쪽 멤버는 그 그룹 소관
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "spawn") && nd->kids[1]->kind == LOW_CST_ATOM) {
        const low_opinfo_t *P = NULL;
        for (proven_size_t t = 0; t < n; t++)
            if (proven_u8str_view_eq(tab[t].name, nd->kids[1]->tok.lex)) { P = &tab[t]; break; }
        if (P)
            for (proven_size_t a = 2; a < nd->nkids; a++) {
                if (nd->kids[a]->kind != LOW_CST_ATOM) continue;
                proven_u8str_view_t arg = nd->kids[a]->tok.lex;
                const low_cst_t *decl = cd_find_chan_decl(ebody, arg);
                if (!decl) continue;                   // 지역 채널이 아니다 — 무시
                if (cd_param_recvs(P, a - 2, tab, n) &&
                    cd_chan_provably_unfed(ebody, arg, decl, tab, n)) {
                    *dead = true; *line = group->line; return;
                }
            }
    }
    for (proven_size_t i = 0; i < nd->nkids && !*dead; i++)
        cd_group_scan(nd->kids[i], group, ebody, tab, n, dead, line);
}

void ck_group_mismatch(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *ebody,
                              const low_opinfo_t *tab, proven_size_t n) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "task_group")) {
        if (ck_group_members(nd) >= 2) {
            bool dead = false; proven_u32 line = nd->line;
            cd_group_scan(nd, nd, ebody, tab, n, &dead, &line);
            if (dead)
                emit(out, "E-CONC-DEADLOCK",
                     "this `task_group` has a task that waits to RECEIVE (`chrecv`) on a LOCAL "
                     "channel that NOTHING can send to. Tracking that channel's identity through "
                     "every place it flows (spawn arguments only — it never escapes to an alias, a "
                     "call, a return, or another channel), no `chsend` reaches it — even though this "
                     "module DOES send on a DIFFERENT channel. The receiving task blocks forever "
                     "while the parent waits on the group: NO interleaving completes, so it is a "
                     "PROVABLE deadlock the compiler names here instead of letting it die at runtime "
                     "(E-VM-DEADLOCK). Feed that channel with a `chsend`, or receive on the channel "
                     "your producer actually sends to (RFC-0022 D-A — mismatched-channel sibling)",
                     line);
        }
        // ★ 중첩 그룹도 **내려가서** 본다 — 여기선 건전하다. `cd_chan_provably_unfed` 는 채널을
        //   op **전 몸체**에 걸쳐 추적하므로, 안쪽 그룹의 수신 채널을 **바깥 형제**가 먹이면
        //   그 chsend 가 보이고(=fed) 절대 거부하지 않는다. 안쪽 그룹의 죽은 수신자는 바깥
        //   join 을 통해 온 프로그램을 막으므로 — 그 자리(안쪽 그룹 줄)에서 이름 붙인다.
        //   (`cd_group_scan` 은 각 그룹의 **직속** 멤버만 셈해 중첩 경계에서 멈춘다.)
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_group_mismatch(out, nd->kids[i], ebody, tab, n);
}

// ★★★ **톱레벨 form 은 선언 머리로 시작해야 한다** (2026-07-20, RFC-0044 감사에서 나옴).
//
//   ☞ 실측: `zzz_nonsense foo bar .` 같은 **아무 톱레벨 form 이나 조용히 통과**했다.
//     그리고 그 구멍으로 `drop res input r res . do…end` — RFC-0026 소멸자처럼 **보이는** 선언 —
//     이 아무것으로도 등록 안 된 채 삼켜졌다(같은 타입에 `drop` 을 **두 번** 선언해도 통과).
//   ★★★ 이것이 §0 그 자체다: 도구가 명세에 있는 형태를 **받는 척도 거절도 안 하고 삼킨다.**
//     읽는 사람은 소멸자를 정의했다고 믿는데, 아무 일도 안 일어난다 — 조용히 틀린 것이다.
//
//   ★ 톱레벨 머리는 **닫힌 집합**이다(선언 키워드 + 문맥 낱말 `build`/`package`). modifier
//     (`export`/`unsafe`/`extern`)는 CST 머리에 안 나타난다 — 파서가 `export fn` 을
//     `FORM[fn …]` 로 정규화하므로, 첫 원자는 **언제나 선언 키워드 자체**다(실측).
// ★★★ **struct/state 필드는 이름 + 타입이어야 한다** (2026-07-20, 톱레벨 구멍의 형제).
//
//   ☞ 실측: `struct s  a u64 .  bad .  end` 가 **check: ok** 였다 — `bad`(타입 없는 필드)와
//     빈 필드(`.`)를 IR 하강이 `nkids < 2` 로 **조용히 건너뛰었다.** 유령 필드가 되어
//     레이아웃에서 사라지고(실측 VM=16, `bad` 무시), 아무도 안 봤다.
//   ★ 톱레벨 구멍과 **같은 부류**다: 명세 형태를 받는 척도 거절도 안 하고 삼킨다(§0).
//     ⇒ 필드는 **원자 이름 + 최소 한 낱말 타입**이어야 한다. 아니면 거절한다.
//   ☞ `E-FIELD-MARK`(모르는 표지)는 하강이 이미 잡는다 — 여기서 잡는 것은 그 **앞 단계**,
//     즉 필드가 form 도 아니거나 이름/타입 자체가 없는 경우다.
void ck_struct_fields(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        // ★ struct 와 state 블록만 본다 — 그 둘의 자식이 **필드**다. actor 블록의 자식은
        //   state/핸들러 form 이라 여기서 안 본다(state 는 위에서 따로 걸린다).
        if (kw != LOW_KW_STRUCT && kw != LOW_KW_STATE) continue;
        // 필드 블록은 마지막 자식(무두 블록)이다.
        const low_cst_t *blk = NULL;
        for (proven_size_t z = 0; z < f->nkids; z++)
            if (f->kids[z]->kind == LOW_CST_BLOCK) blk = f->kids[z];
        if (!blk) continue;
        for (proven_size_t q = 0; q < blk->nkids; q++) {
            const low_cst_t *fld = blk->kids[q];
            if (fld->kind != LOW_CST_FORM || fld->nkids < 2 ||
                fld->kids[0]->kind != LOW_CST_ATOM || fld->kids[1]->kind != LOW_CST_ATOM)
                emit(out, "E-FIELD-FORM",
                     "a struct field must be a NAME followed by a TYPE (`x u64 .`). This field has "
                     "one or the other missing — and the lowerer would SILENTLY SKIP it, so the "
                     "field vanishes from the layout with no error while a reader believes it is "
                     "there. A form the spec neither accepts nor rejects is the PRINCIPLES.md §0 lie",
                     fld->kind == LOW_CST_FORM && fld->nkids && fld->kids[0]->kind == LOW_CST_ATOM
                       ? fld->kids[0]->tok.line : (blk->nkids ? f->line : f->line));
        }
    }
}

