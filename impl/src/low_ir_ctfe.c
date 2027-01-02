// low_ir_ctfe.c — compile-time constant folding and include_bytes (see low_ir_priv.h).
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

// ★★★ **comptime 스칼라 CTFE 접기** (RFC-0015 §6.1). `comptime <expr>` 의 <expr> 이
//   **순수 정수식**(리터럴 + 순수 스칼라 빌트인 + machine.* + native_lanes + config + 모듈 상수 ·
//   접힌 지역 let + 중첩 comptime — 이름은 2026-10-30 부터, RFC-0154 §8-19 (가))이면 컴파일
//   시점에 접어 하나의 상수로 만든다 — 뒷단은 IRW_CONST 하나만 본다(VM·C 가 같은 값 ⇒
//   오라클 안전). 재귀 fuel 로 종료를 보장한다(§6.2). 순수 정수 부분집합만 지원:
//   슬라이스/alloc/op-call/데이터 임베딩(text→table, arena→static region)은 §8 후속이다.
//   접지 못하면 false 를 돌려주고 **호출자**가 E-COMPTIME-NONCONST/FUEL 을 낸다.
/* IR_CTFE_FUEL — low_ir_priv.h */
 // ★★★ RFC-0151 §8-10 (2026-10-26 · 소유자 «comptime 결함을 지금 고쳐주세요» · W-20261026-2325) — **부호 없는 값은 부호 없이 접는다.**
//   이 접기는 타입을 모른 채 부호 있는 64 비트 칸에서 셈했다. 그래서 2^63 이상의 리터럴이 음수로 셈됐다:
//   `comptime max 18446744073709551615 10` = 10 · `comptime div 18446744073709551615 2` = 0 · `comptime gt 18446744073709551615 10` = 거짓.
//   ⇒ 값마다 «부호 없는 값이어야 한다»(`uns`)를 함께 나른다. 빼기표 없이 적은 2^63 이상의 리터럴은 `u64` 일 수밖에 없으므로 켠다.
//     한쪽이라도 켜진 셈은 부호 없이 한다(비교 · `min` · `max` · `div` · `mod` · `shr` 와 넘침). 정직하게 접을 수 없는 것 —
//     넘침 · 0 밑으로 빼기 · 음수와 섞기 · 부호 없는 값의 `neg` — 은 접지 않는다(호출자가 E-COMPTIME-NONCONST 로 까닭을 댄다).
//     켜진 쪽이 없으면 전과 똑같다.
static bool ctfe_lit(proven_u8str_view_t v, proven_i64 *out, bool *uns) {
    if (!ir_int_lit(v, out)) return false;
    *uns = v.size > 0 && v.ptr[0] != '-' && *out < 0;    // 빼기표 없이 INT64_MAX 를 넘는 수 — u64 의 위쪽 절반
    return true;
}
static bool ctfe_u(const low_cst_t *nd, const low_ctfe_names_t *nm, proven_i64 *out, bool *uns, int fuel);
// ★★★ RFC-0015 §4.1 B (2026-10-30 · 소유자 «둘다 지금 진행 … 추천대로» · W-20261030-1634) — **`comptime` 자리의 `fn` 부르기 표.**
//   자리마다(부르는 마디 하나) 부르는 `fn` · 인자의 값 · 답을 든다. 미리 짓기(low_ir_stmt.c `low_ctfe_calls_prepare`)가 채우고,
//   접기(ctfe_u)는 답이 있으면 그 답을, 없으면 미리 짓는 중일 때 인자의 값만 적는다(그 바퀴의 끝에 VM 이 돌린다).
ctfe_call_t g_cc[IR_CTFE_MAXCALL];
proven_size_t g_ncc;
bool g_cc_prepass;
static ctfe_call_t *ctfe_call_find(const low_cst_t *nd) {
    for (proven_size_t i = 0; i < g_ncc; i++) if (g_cc[i].nd == nd) return &g_cc[i];
    return NULL;
}
static bool ctfe_call_sub(const low_cst_t *nd, const ctfe_call_t *c) {
    if (!nd) return false;
    if (nd == c->nd) return true;
    if (nd->kind == LOW_CST_ATOM) return false;
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ctfe_call_sub(nd->kids[i], c)) return true;
    return false;
}
bool low_ctfe_call_array(const low_cst_t *nd, proven_u8str_view_t *elem, proven_size_t *nelem, bool *done) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    const ctfe_call_t *cc = ctfe_call_find(nd);
    if (!cc || !(cc->arr || cc->sl || cc->st)) return false;   // 수가 아닌 답(배열 · 슬라이스 · 구조체) — 모듈 상수면 이름이 그 자리를 가리킨다
    *elem = cc->elem; *nelem = cc->nelem; *done = cc->ok;
    return true;
}
const char *low_ctfe_call_why(const low_cst_t *nd) {
    for (proven_size_t i = 0; i < g_ncc; i++)
        if (!g_cc[i].ok && g_cc[i].why[0] && ctfe_call_sub(nd, &g_cc[i])) return g_cc[i].why;
    return NULL;
}
static bool ctfe_pair(const low_cst_t *x, const low_cst_t *y, const low_ctfe_names_t *nm, proven_i64 *a, proven_i64 *b, bool *u, int fuel) {
    bool ua = false, ub = false;
    if (!ctfe_u(x, nm, a, &ua, fuel - 1) || !ctfe_u(y, nm, b, &ub, fuel - 1)) return false;
    *u = ua || ub;
    if (*u && ((!ua && *a < 0) || (!ub && *b < 0))) return false;   // 음수와 부호 없는 값을 섞었다 — 접지 않는다
    return true;
}
// 부호 없는 두 값의 셈 — 넘치면 false.
static bool ctfe_ubin(char op, proven_u64 x, proven_u64 y, proven_u64 *r) {
    switch (op) {
        case '+': return !__builtin_add_overflow(x, y, r);
        case '-': return !__builtin_sub_overflow(x, y, r);
        case '*': return !__builtin_mul_overflow(x, y, r);
        case '/': if (y == 0) return false; *r = x / y; return true;
        case '%': if (y == 0) return false; *r = x % y; return true;
        default:  return false;
    }
}
 bool ir_ctfe_fold(const low_cst_t *nd, const low_ctfe_names_t *nm, proven_i64 *out, int fuel) {
    bool uns = false;
    return ctfe_u(nd, nm, out, &uns, fuel);
}
// ★★★ RFC-0154 §8-20 (2026-10-30 · W-20261030-1054) — 타입 검사층이 **접은 값**으로 폭을 잰다. 접은 상수는 IRW_CONST 하나로 내려가
//   리터럴의 폭 검사도 셈의 넘침 검사도 거치지 않았다: `u8` 을 내는 op 에서 `return comptime add 200 100 . . .` 이 300 을 냈다.
//   검사층은 `comptime <식>` 의 타입을 무타입 리터럴로 읽으므로, 여기서 값을 알려 주면 `return 300 .` 과 같은 길(E-TYPE-WIDTH)로 간다.
bool low_ctfe_value(const low_cst_t *nd, const low_ctfe_names_t *nm, proven_i64 *out, bool *uns) {
    *uns = false;
    return ctfe_u(nd, nm, out, uns, IR_CTFE_FUEL);
}
bool low_ctfe_let_value(low_cst_t *const *k, proven_size_t n, const low_ctfe_names_t *nm, proven_i64 *out, bool *uns) {
    *uns = false;
    if (n == 1) return ctfe_u(k[0], nm, out, uns, IR_CTFE_FUEL);
    if (n == 2 && is_atom(k[0]) && is_atom(k[1]) && veq(k[0]->tok.lex, "native_lanes")) {
        proven_u8 esz = ir_field_size(k[1]->tok.lex);
        if (!esz) return false;
        *out = ir_native_lanes_of(esz); return true;
    }
    if (n == 2 && is_atom(k[0]) && veq(k[0]->tok.lex, "comptime")) return ctfe_u(k[1], nm, out, uns, IR_CTFE_FUEL);
    return false;
}
static bool ctfe_u(const low_cst_t *nd, const low_ctfe_names_t *nm, proven_i64 *out, bool *uns, int fuel) {
    *uns = false;
    if (!nd || fuel <= 0) return false;
    while (nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];   // 괄호 겹 벗기기
    if (nd->kind == LOW_CST_ATOM) {
        // ★ RFC-0015 §4.1 B — 입력이 없는 `fn` 은 부르는 마디가 낱말 하나다(`comptime crc_table .`). 인자를 기다릴 것이 없다.
        {
            ctfe_call_t *cc = ctfe_call_find(nd);
            if (cc) {
                if (cc->ok && !cc->arr) { *out = cc->v; *uns = cc->uns; return true; }
                if (g_cc_prepass && !cc->hasargs && !cc->why[0]) { cc->nargs = 0; cc->hasargs = true; }
                return false;
            }
        }
        if (ctfe_lit(nd->tok.lex, out, uns)) return true;
        // ★★★ RFC-0154 §8-19 (가) (2026-10-30 · W-20261030-1440) — **이름을 접는다.** 머리 주석은 `machine.*` 를 접는다고 적었는데 그 길이 없었다
        //   (견준 표 §5): `comptime add 1 machine.addr_bits.` 도 `comptime mul K. 2` 도 E-COMPTIME-NONCONST 였다. 대상 질의는 여기서 바로 읽고,
        //   모듈 상수 · 접힌 지역 `let` 은 부르는 층이 찾아 준다(`nm`). 모르는 이름은 전처럼 접지 않는다 — 실행 값을 상수로 꾸미지 않는다.
        if (nd->tok.lex.size > 8 && memcmp(nd->tok.lex.ptr, "machine.", 8) == 0) {
            bool found; proven_i64 mv = ir_machine(nd->tok.lex, &found);
            if (!found) return false;
            *out = mv; return true;
        }
        if (nm && nm->find && nd->tok.kind == LOW_TOK_IDENT) return nm->find(nm, nd->tok.lex, out, uns);
        return false;
    }
    if (nd->kind != LOW_CST_FORM || nd->nkids < 1 || !is_atom(nd->kids[0])) return false;
    proven_u8str_view_t head = nd->kids[0]->tok.lex;
    proven_size_t nargs = nd->nkids - 1;
    // ★ RFC-0015 §4.1 B — 이 마디가 `fn` 부르기 자리면 표의 답이다. 답이 아직 없으면(미리 짓는 중) 인자의 값만 적고 접지 않는다.
    {
        ctfe_call_t *cc = ctfe_call_find(nd);
        if (cc) {
            if (cc->ok && !cc->arr) { *out = cc->v; *uns = cc->uns; return true; }   // 배열 답은 수가 아니다 — 하강층이 상수 풀에 넣는다
            if (g_cc_prepass && !cc->hasargs && !cc->why[0] && nargs <= LOW_HDR_MAXP) {
                bool all = true;
                for (proven_size_t j = 0; j < nargs && all; j++) { bool u2; all = ctfe_u(nd->kids[j + 1], nm, &cc->args[j], &u2, fuel - 1); }
                if (all) { cc->nargs = nargs; cc->hasargs = true; }
            }
            return false;
        }
    }
    // 중첩 `comptime <expr>` — 이미 컴파일타임이므로 사실상 항등(RFC-0015 §6.1).
    if (veq(head, "comptime") && nargs == 1) return ctfe_u(nd->kids[1], nm, out, uns, fuel - 1);
    // ★ RFC-0154 §8-19 (가) — `native_lanes <t>` 은 대상에게 묻는 번역 시점 상수다(타입의 레인 자리와 같은 답 — ir_native_lanes_of).
    if (veq(head, "native_lanes") && nargs == 1 && is_atom(nd->kids[1])) {
        proven_u8 esz = ir_field_size(nd->kids[1]->tok.lex);
        if (!esz) return false;
        *out = ir_native_lanes_of(esz); return true;
    }
    // ★ `config <opt>` — 구성 값은 comptime 상수다(RFC-0036 D5). CTFE·match scrutinee 접기가 읽는다.
    if (veq(head, "config") && nargs == 1 && is_atom(nd->kids[1])) {
        ir_opt_t *o = ir_opt_find(nd->kids[1]->tok.lex);
        if (o) { *out = o->val; return true; }
        return false;
    }
    // 연산자 원자(`+ - * /`) 는 2-항.
    if (nd->kids[0]->tok.kind == LOW_TOK_OP && nargs == 2) {
        proven_i64 a, b; bool u;
        if (!ctfe_pair(nd->kids[1], nd->kids[2], nm, &a, &b, &u, fuel)) return false;
        char op = (char)head.ptr[0];
        if (u) {
            proven_u64 r;
            if ((op != '+' && op != '-' && op != '*' && op != '/') || !ctfe_ubin(op, (proven_u64)a, (proven_u64)b, &r)) return false;
            *out = (proven_i64)r; *uns = true; return true;
        }
        // ★ 2026-10-31 (W-20261031-0048) — 부호 있는 셈도 넘치면 접지 않는다(부호 없는 쪽과 같다). 전에는 `comptime add 9223372036854775807 1`
        //   이 −9223372036854775808 을 말없이 냈다 — 실행 때라면 E-VM-OVERFLOW 로 멈출 식이다.
        switch (op) {
            case '+': return !__builtin_add_overflow(a, b, out);
            case '-': return !__builtin_sub_overflow(a, b, out);
            case '*': return !__builtin_mul_overflow(a, b, out);
            case '/': if (b == 0 || (a == INT64_MIN && b == -1)) return false; *out = a / b; return true;
            default:  return false;
        }
    }
    // 이름 있는 순수 스칼라 빌트인. min/max 는 IR_BUILTINS 밖(수치 표)이라 따로 본다.
    if ((veq(head, "min") || veq(head, "max")) && nargs == 2) {
        proven_i64 a, b; bool u;
        if (!ctfe_pair(nd->kids[1], nd->kids[2], nm, &a, &b, &u, fuel)) return false;
        const bool lt_ = u ? (proven_u64)a < (proven_u64)b : a < b;
        *out = veq(head, "min") ? (lt_ ? a : b) : (lt_ ? b : a); *uns = u; return true;
    }
    const ir_builtin_t *bt = ir_builtin(head);
    if (!bt || bt->arity != nargs) return false;
    if (nargs == 1) {
        proven_i64 a; bool u = false;
        if (!ctfe_u(nd->kids[1], nm, &a, &u, fuel - 1)) return false;
        switch (bt->w) {
            case IRW_NEG:  if (u || a == INT64_MIN) return false; *out = -a; return true;   // 부호 없는 값의 neg 는 접지 않는다(정본 §6.3.3 (8a) — 거부) · 넘치면 접지 않는다
            case IRW_NOT:  *out = a ? 0 : 1; return true;   // 논리 not
            default: return false;                          // 폭 의존(bit_not/clz/…)·비스칼라는 미지원
        }
    }
    if (nargs == 2) {
        proven_i64 a, b; bool u;
        if (!ctfe_pair(nd->kids[1], nd->kids[2], nm, &a, &b, &u, fuel)) return false;
        const proven_u64 x = (proven_u64)a, y = (proven_u64)b;
        if (u) {   // 부호 없는 셈 — 위 주석
            proven_u64 r;
            switch (bt->w) {
                case IRW_ADD: if (!ctfe_ubin('+', x, y, &r)) return false; *out = (proven_i64)r; *uns = true; return true;
                case IRW_SUB: if (!ctfe_ubin('-', x, y, &r)) return false; *out = (proven_i64)r; *uns = true; return true;
                case IRW_MUL: if (!ctfe_ubin('*', x, y, &r)) return false; *out = (proven_i64)r; *uns = true; return true;
                case IRW_DIV: if (!ctfe_ubin('/', x, y, &r)) return false; *out = (proven_i64)r; *uns = true; return true;
                case IRW_MOD: if (!ctfe_ubin('%', x, y, &r)) return false; *out = (proven_i64)r; *uns = true; return true;
                case IRW_BAND: *out = (proven_i64)(x & y); *uns = true; return true;
                case IRW_BOR:  *out = (proven_i64)(x | y); *uns = true; return true;
                case IRW_BXOR: *out = (proven_i64)(x ^ y); *uns = true; return true;
                case IRW_SHR: if (b < 0 || y >= 64) return false; *out = (proven_i64)(x >> y); *uns = true; return true;
                case IRW_SHL: if (b < 0 || y >= 64) return false; *out = (proven_i64)(x << y); *uns = true; return true;
                case IRW_EQ:  *out = x == y; return true;
                case IRW_NE:  *out = x != y; return true;
                case IRW_LT:  *out = x <  y; return true;
                case IRW_LE:  *out = x <= y; return true;
                case IRW_GT:  *out = x >  y; return true;
                case IRW_GE:  *out = x >= y; return true;
                case IRW_AND: *out = (a && b) ? 1 : 0; return true;
                case IRW_OR:  *out = (a || b) ? 1 : 0; return true;
                case IRW_CLMULLO: case IRW_CLMULHI: case IRW_MULHI: break;   // 비트로 셈한다 — 아래 같은 식
                default: return false;
            }
        }
        switch (bt->w) {
            case IRW_ADD: return !__builtin_add_overflow(a, b, out);   // ★ 2026-10-31 — 넘치면 접지 않는다(위 연산자 갈래와 같다)
            case IRW_SUB: return !__builtin_sub_overflow(a, b, out);
            case IRW_MUL: return !__builtin_mul_overflow(a, b, out);
            case IRW_DIV: if (b == 0 || (a == INT64_MIN && b == -1)) return false; *out = a / b; return true;
            // ★ comptime 접기도 **제수 부호**여야 한다 — 여기만 남으면 같은 식이 상수일 때와
            //   아닐 때 다른 답을 낸다(SPEC-004 · RFC-0052 D7, 2026-08-02).
            case IRW_MOD: if (b == 0 || (a == INT64_MIN && b == -1)) return false;
                          { proven_i64 r = a % b; if (r && ((r < 0) != (b < 0))) r += b; *out = r; }
                          return true;
            case IRW_AND: *out = (a && b) ? 1 : 0; return true;   // 논리 and/or
            case IRW_OR:  *out = (a || b) ? 1 : 0; return true;
            case IRW_BAND: *out = a & b; return true;             // 비트 and/or/xor (폭 무관)
            case IRW_BOR:  *out = a | b; return true;
            case IRW_BXOR: *out = a ^ b; return true;
            case IRW_CLMULLO: case IRW_CLMULHI: {   // 캐리 없는 곱셈 — 상수도 접는다
                unsigned long long xx = (unsigned long long)a, yy = (unsigned long long)b, lo = 0, hi = 0;
                for (int i = 0; i < 64; i++) if ((yy >> i) & 1ull) { lo ^= xx << i; if (i) hi ^= xx >> (64 - i); }
                *out = (proven_i64)(bt->w == IRW_CLMULLO ? lo : hi); *uns = u; return true; }
            case IRW_MULHI: *out = (proven_i64)low_mulhi64((proven_u64)a, (proven_u64)b); *uns = u; return true;   // ★ RFC-0151 — 상수도 접는다(VM 과 같은 식)
            case IRW_SHL: if (b < 0 || b >= 64) return false; *out = a << b; return true;
            case IRW_SHR: if (b < 0 || b >= 64) return false; *out = a >> b; return true;
            case IRW_EQ:  *out = (a == b) ? 1 : 0; return true;
            case IRW_NE:  *out = (a != b) ? 1 : 0; return true;
            case IRW_LT:  *out = (a <  b) ? 1 : 0; return true;
            case IRW_LE:  *out = (a <= b) ? 1 : 0; return true;
            case IRW_GT:  *out = (a >  b) ? 1 : 0; return true;
            case IRW_GE:  *out = (a >= b) ? 1 : 0; return true;
            default: return false;
        }
    }
    return false;
}
// ★★★ RFC-0154 §8-19 (가) (2026-10-30 · W-20261030-1440) — **번역층의 이름 표.** 접힌 지역 `let`(c->cint — 지금 보이는 지역일 때만)을
//   먼저, 그다음 모듈 상수다. `var` · 입력(번역 시점 입력도 — 실물 하나에 값이 런타임 인자로 간다)은 표에 없으므로 접지 않는다.
static bool ir_ctfe_find(const low_ctfe_names_t *nm, proven_u8str_view_t name, proven_i64 *out, bool *uns) {
    ir_ctx_t *c = (ir_ctx_t *)nm->ud;
    bool f; proven_size_t sl = ir_local_find(c, name, &f);
    if (f) {
        for (proven_size_t q = c->ncint; q > 0; q--)
            if (proven_u8str_view_eq(c->cint[q - 1].name, name)) {
                const ityp_t t = c->locals[sl].ty;
                *out = c->cint[q - 1].val; *uns = t.known && !t.sign && !t.flt; return true;
            }
        return false;                                   // 보이는 지역이 접히지 않은 것 — 모듈 상수가 같은 이름이어도 지역이 이긴다
    }
    for (proven_size_t mi = 0; mi < c->nmconst; mi++)
        if (proven_u8str_view_eq(c->mconst[mi], name)) {
            const ityp_t t = c->mconstt[mi];
            *out = c->mconstv[mi]; *uns = t.known && !t.sign && !t.flt; return true;
        }
    return false;
}
low_ctfe_names_t ir_ctfe_names(ir_ctx_t *c) { return (low_ctfe_names_t){ .find = ir_ctfe_find, .ud = c }; }
bool ir_lit_const_bits(const low_cst_t *e, bool flt, proven_u8 esz, proven_u64 *bits) {
    if (!is_atom(e)) return false;
    if (e->tok.kw == LOW_KW_TRUE) { *bits = 1; return true; }
    if (e->tok.kw == LOW_KW_FALSE) { *bits = 0; return true; }
    if (e->tok.kind != LOW_TOK_NUMBER) return false;
    if (flt) {
        double dv = low_num_to_double(e->tok.lex);
        if (esz == 4) { float fv = (float)dv; proven_u32 b32; memcpy(&b32, &fv, 4); *bits = b32; }
        else memcpy(bits, &dv, 8);
        return true;
    }
    proven_i64 v;
    if (!ir_int_lit(e->tok.lex, &v)) return false;
    *bits = (proven_u64)v;
    return true;
}
// ★ 바이트 줄을 상수 풀에 넣는다 — 같은 바이트면 한 자리(L4, §13.3: 합치는 곳은 이 풀 한 곳).
bool ir_intern_bytes(ir_ctx_t *c, const proven_u8 *src, proven_size_t len, proven_size_t *si_out, proven_u32 line) {
    low_ir_t *ir = c->out;
    for (proven_size_t i2 = 0; i2 < ir->nstrs; i2++)
        if (ir->strew[i2] == 1 && !ir->strrel[i2] && ir->strs[i2].size == len && (len == 0 || memcmp(ir->strs[i2].ptr, src, len) == 0)) { *si_out = i2; return true; }
    if (!ir_strbuf_room(ir, len)) { ir_fail(c, "E-IR-UNSUP", "out of memory for literal data", line); return false; }
    if (!ir_room_strs(ir)) { ir_fail(c, "E-IR-UNSUP", "too many string literals", line); return false; }
    proven_u8 *dst = ir->strbuf + ir->strbuf_len;
    if (len) memmove(dst, src, len);
    ir->strbuf_len += len;
    ir->strew[ir->nstrs] = 1;
    ir->strs[ir->nstrs] = (proven_u8str_view_t){ .ptr = dst, .size = len };
    *si_out = ir->nstrs++;
    return true;
}
// ★★ RFC-0015 §6.3 (2026-10-30 · W-20261030-2243 · 2026-10-31 W-20261031-0048 에 넓힘) — 번역 때 돈 `fn` 의 답이 수가 아니면 여기서 낸다.
//   배열 · 슬라이스 답: 그 바이트를 읽기 전용 상수 풀에 넣고 `lit array N T …` 의 상수 꼴(ⓑ)과 같은 명령(IRW_STR + 타입 보기)을 낸다 —
//   두 뒤끝이 이미 아는 자리다. 같은 바이트면 한 자리다(FC-0003). 구조체 답: 칸마다 상수를 싣고 `make` 한다 — `lit S do … end` 를 상수
//   칸으로 적은 것과 같다(값은 구조체 `S` 다 — 창 `view S` 가 아니다). 슬라이스 · 배열 칸은 그 바이트를 풀에 넣고 가리킨다.
//   그런 자리가 아니거나 아직 돌지 않았으면 false(아무것도 내지 않는다).
static void ir_ctfe_bytes(ir_ctx_t *c, const proven_u8 *b, proven_size_t n, proven_i64 meta, proven_u32 line) {
    proven_size_t si;
    if (!ir_intern_bytes(c, b, n, &si, line)) return;
    ir_emit(c, IRW_STR, (proven_i64)si);
    if ((meta & 0xff) > 1 || (meta & ~(proven_i64)0xff)) ir_emit(c, IRW_VARRAY, meta);
}
static proven_i64 ir_elem_meta(proven_u8str_view_t w) {
    proven_u8 esz = ir_field_size(w);
    bool flt = ir_is_float_ty(w), sgn = ity_of_word(w).sign;
    return (proven_i64)esz | (flt ? IR_FLT_BIT : 0) | (sgn ? IR_SGN_BIT : 0) | (veq(w, "bool") ? 0 : 0);
}
// 구조체 답의 마디 하나를 낸다 — 칸마다 상수(구조체 칸이면 그 아래로) 뒤 `make`.
static void ir_ctfe_struct_emit(ir_ctx_t *c, const ctfe_call_t *ac, proven_size_t at, proven_u32 line) {
    const ctfe_node_t *nd = &ac->tn[at];
    bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, nd->tname), &sf);
    if (!sf) { ir_fail(c, "E-COMPTIME-NONCONST", "the struct of this compile-time answer is not known here", line); return; }
    if (!ir_room_makes(c->out)) { ir_fail(c, "E-IR-UNSUP", "too many make sites", line); return; }
    const low_ir_struct_t *sd = &c->out->structs[si];
    proven_size_t my = c->out->nmakes++;   // 먼저 잡는다 — 칸의 구조체가 제 자리를 잡는다
    low_ir_make_t mk = { .type_name = sd->name, .nfields = 0 };
    for (proven_size_t q = 0; q < nd->nk; q++) {
        const ctfe_node_t *ch = &ac->tn[nd->first + q];
        IR_MKADD(c, mk, nd->fname[q]);
        if (ch->kind == 1) ir_emit(c, IRW_CONST, ch->v);
        else if (ch->kind == 6) { ir_emit(c, IRW_CONST, ch->v); ir_emit(c, IRW_MK128, ch->vhi); }   // 128 비트 칸 — 아래 절반 위에 위 절반을 얹는다(128 비트 상수와 같은 명령)
        else if (ch->kind == 2) ir_emit(c, IRW_FCONST, ch->v);
        else if (ch->kind == 4) ir_ctfe_struct_emit(c, ac, nd->first + q, line);
        else {
            proven_i64 meta = 1;
            for (proven_size_t z = 0; z < sd->nf; z++)
                if (proven_u8str_view_eq(sd->f[z].name, nd->fname[q])) meta = sd->f[z].arrn ? sd->f[z].arrmeta : sd->f[z].slmeta ? sd->f[z].slmeta : 1;
            ir_ctfe_bytes(c, ch->b, ch->n, meta, line);
        }
        if (c->failed) return;
    }
    c->out->makes[my] = mk;
    ir_emit(c, IRW_MAKE, (proven_i64)my);
}
bool ir_ctfe_answer_emit(ir_ctx_t *c, const low_cst_t *ce, proven_u32 line) {
    while (ce && ce->kind == LOW_CST_GROUP && ce->nkids == 1) ce = ce->kids[0];
    ctfe_call_t *ac = ctfe_call_find(ce);
    if (!ac || !ac->ok || (!ac->arr && !ac->sl && !ac->st)) return false;
    if (ac->arr && ac->rowty) {   // 줄의 배열 — 상수 `lit slice array M T <줄>…` 과 같은 보기(줄 꼴 표)
        proven_u8str_view_t lf; proven_u64 rb = 0; proven_u8 sub = 0;
        if (!ir_row_shape(c->out, ac->rowty, &lf, &rb, &sub)) { ir_fail(c, "E-COMPTIME-NONCONST", "the rows of this compile-time answer are not laid out", line); return true; }
        proven_size_t si;
        if (!ir_intern_bytes(c, ac->bytes, ac->nbytes, &si, line)) return true;
        ir_emit(c, IRW_STR, (proven_i64)si);
        ir_emit(c, IRW_VARRAY, ir_row_meta(lf, rb, sub));
        return true;
    }
    if ((ac->arr || ac->sl) && ac->selem && ac->shadow) {   // ★ 슬라이스 칸이 있는 구조체의 배열 · 슬라이스 — 주소를 품은 상수(low_ir_t.srel)
        bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, ac->elem), &sf);
        proven_i32 sh = sf ? ir_alloc_shadow(c->out, si) : -1;
        if (sh < 0) { ir_fail(c, "E-COMPTIME-NONCONST", "the struct elements of this compile-time answer cannot be laid out here", line); return true; }
        low_ir_t *o = c->out;
        if (ac->emit_gen != g_ir_build_gen) {
            if (!ir_room_strs(o) || !ir_room_srel(o, ac->nrel)) {
                ir_fail(c, "E-IR-UNSUP", "too many bytes or addresses of constant data in one unit", line); return true;
            }
            proven_u32 tsi[IR_CTFE_MAXREL];
            for (proven_size_t q = 0; q < ac->nrel; q++) {   // 가리키던 바이트를 먼저 풀에 넣는다(같은 내용이면 한 자리)
                proven_size_t t2;
                if (!ir_intern_bytes(c, ac->rel[q].b, ac->rel[q].n, &t2, line)) return true;
                tsi[q] = (proven_u32)t2;
            }
            if (!ir_strbuf_room(o, ac->nbytes) || !ir_room_strs(o)) {   // ★ 위의 intern 이 덩이를 바꿨을 수 있다 — 여기서 잰다
                ir_fail(c, "E-IR-UNSUP", "out of memory for constant data", line); return true;
            }
            proven_u8 *dst = o->strbuf + o->strbuf_len;
            if (ac->nbytes) memcpy(dst, ac->bytes, ac->nbytes);
            o->strbuf_len += ac->nbytes;
            if (!ir_room_strs(o)) { ir_fail(c, "E-IR-LIMIT", "out of memory for the literal table", line); return true; }
            const proven_size_t me = o->nstrs++;
            o->strs[me] = (proven_u8str_view_t){ .ptr = dst, .size = ac->nbytes };
            o->strew[me] = 1; o->strrel[me] = 1;
            for (proven_size_t q = 0; q < ac->nrel; q++) o->srel[o->nsrel++] = (struct low_ir_srel){ (proven_u32)me, ac->rel[q].off, tsi[q] };
            ac->emit_gen = g_ir_build_gen; ac->emit_si = me;
        }
        ir_emit(c, IRW_STR, (proven_i64)ac->emit_si);
        ir_emit(c, IRW_VARRAY, IR_SMETA_SZ(o->structs[sh].total) | IR_STRUCT_BIT | ((proven_i64)sh << 20));
        return true;
    }
    if ((ac->arr || ac->sl) && ac->selem) {   // 구조체 원소 — 상수 `lit array N S …` 과 같은 보기(구조체 표시 · 배치 번호)
        bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, ac->elem), &sf);
        if (!sf || !c->out->structs[si].viewable) { ir_fail(c, "E-COMPTIME-NONCONST", "the struct elements of this compile-time answer have no byte layout here", line); return true; }
        ir_ctfe_bytes(c, ac->bytes, ac->nbytes, (proven_i64)c->out->structs[si].total | IR_STRUCT_BIT | ((proven_i64)si << 20), line);
        return true;
    }
    if (ac->arr || ac->sl) {
        proven_i64 meta = ir_elem_meta(ac->elem);
        if (veq(ac->elem, "bool")) meta = 1;   // `bool` 원소는 한 바이트 0/1 — 타입 보기 없이 바이트 슬라이스다(상수 `lit array N bool` 과 같다)
        ir_ctfe_bytes(c, ac->bytes, ac->nbytes, meta, line);
        return true;
    }
    ir_ctfe_struct_emit(c, ac, 0, line);
    return true;
}
// ★★ RFC-0015 §6.4 (2026-10-31) — 슬라이스 입력: 번역 때 바이트가 정해진 인자를 바이트로 읽는다 — 따옴표 문자열 · `text` 리터럴(원문 그대로) ·
//   원소가 모두 상수인 `lit array` / `lit slice` · 배열 · 슬라이스 모듈 상수 · 이미 돈 다른 자리의 배열 · 슬라이스 답. 못 읽으면 false.
// ★★ RFC-0015 §6.4 (2026-10-31 · W-20261031-1118 · 소유자 «넷 다 자연스런 구현순서로») — **구조체 입력**. 번역 때 도는 `fn` 은 구조체 입력을
//   경계에서처럼 바이트 위의 창으로 받는다(VM 의 `param_struct` — 바이트 배치가 있는 구조체만). 그래서 여기서는 그 바이트를 짓는다:
//   칸마다 상수로 적은 `lit S do <칸> <값> . … end`(안의 구조체도 그렇게), 또는 번역 때 돈 `fn` 이 낸 구조체 답(모듈 상수 · 그 자리의 부름).
//   칸 하나라도 상수가 아니거나, 바이트 배치가 없거나(슬라이스 · 배열 · 열거 칸), 칸이 빠지면 false — 그 자리는 까닭과 함께 거절된다.
static void ir_ctfe_put(proven_u8 *b, const low_ir_sfield_t *f, proven_u64 lo, proven_u64 hi) {
    for (proven_u8 k = 0; k < f->size; k++) {
        proven_u8 v = (proven_u8)(k < 8 ? lo >> (8 * k) : hi >> (8 * (k - 8)));
        b[f->off + (f->be ? f->size - 1 - k : k)] = v;
    }
}
static bool ir_ctfe_tn_bytes(ir_ctx_t *c, const ctfe_call_t *ac, proven_size_t at, proven_size_t si, proven_u8 *b);
static bool ir_ctfe_make_bytes(ir_ctx_t *c, const low_cst_t *form, proven_size_t si, proven_u8 *b);
static bool ir_ctfe_lit_bytes(ir_ctx_t *c, const low_cst_t *a, proven_size_t si, proven_u8 *b) {
    while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
    if (!a) return false;
    const low_ir_struct_t *st = &c->out->structs[si];
    if (!st->viewable || st->is_shadow) return false;
    const ctfe_call_t *oc = ctfe_call_find(a);
    if (!oc && is_atom(a) && a->tok.kind == LOW_TOK_IDENT)   // 구조체 답인 모듈 상수
        for (proven_size_t mi = 0; mi < c->nmdata && !oc; mi++)
            if (proven_u8str_view_eq(c->mdata[mi], a->tok.lex)) {
                const low_cst_t *g = c->mdatand[mi];
                while (g && g->kind == LOW_CST_GROUP && g->nkids == 1) g = g->kids[0];
                oc = ctfe_call_find(g);
            }
    if (oc) return oc->ok && oc->st && oc->ntn && ir_ctfe_tn_bytes(c, oc, 0, si, b);
    // `lit S do … end` 는 FORM(lit, FORM(S, BLOCK)) 이다(ir_make 와 같은 모양)
    if (a->kind != LOW_CST_FORM || a->nkids != 2 || !is_atom(a->kids[0]) || a->kids[0]->tok.kw != LOW_KW_LIT) return false;
    return ir_ctfe_make_bytes(c, a->kids[1], si, b);
}
static bool ir_ctfe_make_bytes(ir_ctx_t *c, const low_cst_t *form, proven_size_t si, proven_u8 *b) {
    while (form && form->kind == LOW_CST_GROUP && form->nkids == 1) form = form->kids[0];
    if (!form || form->kind != LOW_CST_FORM || form->nkids != 2 || !is_atom(form->kids[0]) || form->kids[1]->kind != LOW_CST_BLOCK) return false;
    const low_ir_struct_t *st = &c->out->structs[si];
    bool sf; proven_size_t li = ir_struct_find(c->out, ir_strip_mod(c, form->kids[0]->tok.lex), &sf);
    if (!sf || li != si) return false;
    const low_cst_t *blk = form->kids[1];
    if (blk->nkids != st->nf) return false;                   // 칸마다 하나씩(빠진 칸 · 같은 칸 두 번은 검사층이 따로 말한다)
    const low_ctfe_names_t nm = ir_ctfe_names(c);
    for (proven_size_t q = 0; q < blk->nkids; q++) {
        const low_cst_t *cf = blk->kids[q];
        if (cf->kind != LOW_CST_FORM || cf->nkids < 2 || !is_atom(cf->kids[0])) return false;
        const low_ir_sfield_t *f = NULL;
        for (proven_size_t z = 0; z < st->nf && !f; z++) if (proven_u8str_view_eq(st->f[z].name, cf->kids[0]->tok.lex)) f = &st->f[z];
        if (!f || f->ename.size) return false;
        if (f->sidx >= 0) {   // 안의 구조체 — `<칸> lit T do … end` (칸 폼의 나머지가 그 리터럴이다)
            if (cf->nkids == 3 && is_atom(cf->kids[1]) && cf->kids[1]->tok.kw == LOW_KW_LIT) {
                if (!ir_ctfe_make_bytes(c, cf->kids[2], (proven_size_t)f->sidx, b + f->off)) return false;
            } else if (cf->nkids != 2 || !ir_ctfe_lit_bytes(c, cf->kids[1], (proven_size_t)f->sidx, b + f->off)) return false;
            continue;
        }
        if (cf->nkids != 2) return false;
        proven_u64 bits;
        if (f->flt) { if (!ir_lit_const_bits(cf->kids[1], true, f->size, &bits)) return false; ir_ctfe_put(b, f, bits, 0); continue; }
        proven_i64 v; bool u2;
        if (f->size >= 16) {   // 128 비트 칸 — 접기는 64 비트까지라 수 낱말 하나만 받는다(셈한 값은 위 절반을 잃을 수 있다) · 128 비트까지 읽는다
            proven_u64 lo = 0, hi = 0;
            if (!is_atom(cf->kids[1]) || cf->kids[1]->tok.kind != LOW_TOK_NUMBER || ir_int_lit128(cf->kids[1]->tok.lex, &lo, &hi) < 0) return false;
            ir_ctfe_put(b, f, lo, hi);
            continue;
        }
        if (is_atom(cf->kids[1]) && (cf->kids[1]->tok.kw == LOW_KW_TRUE || cf->kids[1]->tok.kw == LOW_KW_FALSE)) v = cf->kids[1]->tok.kw == LOW_KW_TRUE;
        else if (!low_ctfe_value(cf->kids[1], &nm, &v, &u2)) return false;
        ir_ctfe_put(b, f, (proven_u64)v, 0);
    }
    return true;
}
static bool ir_ctfe_tn_bytes(ir_ctx_t *c, const ctfe_call_t *ac, proven_size_t at, proven_size_t si, proven_u8 *b) {
    const ctfe_node_t *nd = &ac->tn[at];
    const low_ir_struct_t *st = &c->out->structs[si];
    if (nd->kind != 4 || !st->viewable || st->is_shadow || nd->nk != st->nf) return false;
    for (proven_size_t q = 0; q < nd->nk; q++) {
        const ctfe_node_t *ch = &ac->tn[nd->first + q];
        const low_ir_sfield_t *f = NULL;
        for (proven_size_t z = 0; z < st->nf && !f; z++) if (proven_u8str_view_eq(st->f[z].name, nd->fname[q])) f = &st->f[z];
        if (!f || f->ename.size) return false;
        if (f->sidx >= 0) { if (!ir_ctfe_tn_bytes(c, ac, nd->first + q, (proven_size_t)f->sidx, b + f->off)) return false; continue; }
        if (ch->kind == 2) {   // 부동소수 — 값은 f64 의 비트다(f32 칸이면 좁힌다)
            proven_u64 bits = (proven_u64)ch->v;
            if (f->size == 4) { double dv; memcpy(&dv, &bits, 8); float fv = (float)dv; proven_u32 b32; memcpy(&b32, &fv, 4); bits = b32; }
            ir_ctfe_put(b, f, bits, 0);
        } else if (ch->kind == 1) ir_ctfe_put(b, f, (proven_u64)ch->v, ch->v < 0 ? ~0ull : 0);
        else if (ch->kind == 6) ir_ctfe_put(b, f, (proven_u64)ch->v, (proven_u64)ch->vhi);
        else return false;
    }
    return true;
}
// ★ 구조체의 슬라이스 입력(`slice S` · 2026-10-31 · W-20261031-1118) — 원소마다 그 배치로 잇는다. 원천: 상수 칸의 `lit slice S lit S do … end …`
//   (바이트 배치가 있는 구조체), 또는 번역 때 돈 `fn` 의 구조체 배열 · 슬라이스 답(모듈 상수 · 그 자리의 부름). 그 답이 슬라이스 칸을 품었으면
//   (그림자 배치) 주소 자리에 그 답이 간직한 바이트의 주소를 다시 적는다 — `fn` 이 그 칸을 읽을 수 있어야 하고, 답이 그 안을 가리키면
//   ctfe_take_relocs 가 그 바이트를 알아본다.
static bool g_ctfe_arg_addr;
static bool ir_ctfe_sslice_arg(ir_ctx_t *c, proven_u8str_view_t sname, const low_cst_t *a, proven_u8 **out, proven_size_t *n) {
    while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
    if (!a) return false;
    bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, sname), &sf);
    if (!sf) return false;
    const ctfe_call_t *oc = ctfe_call_find(a);
    if (!oc && is_atom(a) && a->tok.kind == LOW_TOK_IDENT)
        for (proven_size_t mi = 0; mi < c->nmdata && !oc; mi++)
            if (proven_u8str_view_eq(c->mdata[mi], a->tok.lex)) {
                const low_cst_t *g = c->mdatand[mi];
                while (g && g->kind == LOW_CST_GROUP && g->nkids == 1) g = g->kids[0];
                oc = ctfe_call_find(g);
            }
    if (oc) {
        if (!oc->ok || !(oc->arr || oc->sl) || !oc->selem) return false;
        bool sf2; proven_size_t s2 = ir_struct_find(c->out, ir_strip_mod(c, oc->elem), &sf2);
        if (!sf2 || s2 != si) return false;
        proven_u8 *b = low_alloc(oc->nbytes ? oc->nbytes : 1);
        if (!b) return false;
        if (oc->nbytes) memcpy(b, oc->bytes, oc->nbytes);
        if (oc->nrel) g_ctfe_arg_addr = true;   // 이 입력의 바이트에는 주소가 든다 — 같은 주소가 다른 내용을 가리킬 수 있으니 간직하지 않는다
        for (proven_size_t q = 0; q < oc->nrel; q++) {   // 주소 자리(0 으로 둔 것)에 간직한 바이트의 주소를
            const proven_u8 *pp = oc->rel[q].b;
            if (oc->rel[q].off + sizeof pp <= oc->nbytes) memcpy(b + oc->rel[q].off, &pp, sizeof pp);
        }
        *out = b; *n = oc->nbytes;
        return true;
    }
    // `lit slice S <원소>…` — 원소는 `lit S do … end` (나란히 적은 lit 과 그 폼, 또는 한 폼)
    if (a->kind != LOW_CST_FORM || a->nkids < 3 || !is_atom(a->kids[0]) || a->kids[0]->tok.kw != LOW_KW_LIT || !is_atom(a->kids[1]) ||
        !veq(a->kids[1]->tok.lex, "slice") || !is_atom(a->kids[2]))
        return false;
    bool sf3; proven_size_t s3 = ir_struct_find(c->out, ir_strip_mod(c, a->kids[2]->tok.lex), &sf3);
    const low_ir_struct_t *st = &c->out->structs[si];
    if (!sf3 || s3 != si || !st->viewable || !st->total) return false;
    proven_size_t cnt = 0;
    for (proven_size_t q = 3; q < a->nkids; q++) if (!(is_atom(a->kids[q]) && a->kids[q]->tok.kw == LOW_KW_LIT)) cnt++;
    if ((proven_size_t)cnt * st->total > IR_CTFE_MAXBYTES) return false;
    proven_u8 *b = low_zalloc(cnt ? cnt * st->total : 1, 1);
    if (!b) return false;
    proven_size_t m = 0;
    for (proven_size_t q = 3; q < a->nkids; q++) {
        const low_cst_t *e = a->kids[q];
        bool ok;
        if (is_atom(e) && e->tok.kw == LOW_KW_LIT) { if (q + 1 >= a->nkids) { low_free(b); return false; } ok = ir_ctfe_make_bytes(c, a->kids[++q], si, b + m * st->total); }
        else ok = ir_ctfe_lit_bytes(c, e, si, b + m * st->total);
        if (!ok) { low_free(b); return false; }
        m++;
    }
    *out = b; *n = m * st->total;
    return true;
}
// 이 인자가 구조체 `sname` 의 입력이면 그 바이트를 짓는다(malloc · 부른 쪽이 놓는다)
static bool ir_ctfe_struct_arg(ir_ctx_t *c, proven_u8str_view_t sname, const low_cst_t *a, proven_u8 **out, proven_size_t *n) {
    bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, sname), &sf);
    if (!sf || !c->out->structs[si].viewable || !c->out->structs[si].total) return false;
    // ★ 2026-10-31 (W-20261031-1421) — 정렬 계약(`align n`)을 지킨다: VM 은 경계에서처럼 바이트의 정렬을 본다(E-VM-ALIGN). malloc 의 16 을 넘는
    //   정렬은 그만큼 맞춰 잡는다(전에는 `align 64` 구조체를 넘기면 번역 때 알 수 없는 E-VM-ALIGN 으로 멈췄다).
    const proven_size_t al = c->out->structs[si].align > 16 ? c->out->structs[si].align : 16;
    const proven_size_t sz = ((proven_size_t)c->out->structs[si].total + al - 1) / al * al;
    proven_u8 *b = low_alloc_aligned(sz, al);   // ★ W-20261112-0207 — proven 힙(정렬 지정) · 짝은 ctfe_clear 의 low_free
    if (!b) return false;
    memset(b, 0, sz);
    if (!ir_ctfe_lit_bytes(c, a, si, b)) { low_free(b); return false; }
    *out = b; *n = c->out->structs[si].total;
    return true;
}
// ★★ RFC-0015 §6.4 (2026-10-31 · W-20261031-1118 · 소유자 «넷 다 자연스런 구현순서로») — `include_text "<경로>"`: 번역 때 파일을 읽어
//   그 바이트를 입력으로 건넨다. 경로는 이 글이 든 소스 파일의 폴더에서 본다(작업 폴더가 아니다 — 어디서 지어도 같은 파일). 절대 경로와 `..` 는
//   거절한다(그 폴더 밖을 읽는 빌드는 옮기면 달라진다). 바이트는 답 간직의 열쇠(입력 바이트)에 들므로 파일이 바뀌면 다시 돈다.
//   못 읽으면 g_ctfe_inc_why 에 까닭을 적는다(ir_ctfe_record 가 그 자리의 까닭으로 옮긴다).
#define IR_INCLUDE_MAX (1024u * 1024u)
static char g_ctfe_inc_why[300];
static low_include_reader_t g_include_reader;
void low_ir_set_include_reader(low_include_reader_t f) { g_include_reader = f; }
static bool ir_ctfe_include(const low_cst_t *a, proven_u8 **out, proven_size_t *n) {
    const low_cst_t *pa = a->kids[1];
    while (pa && pa->kind == LOW_CST_GROUP && pa->nkids == 1) pa = pa->kids[0];
    if (!is_atom(pa) || pa->tok.kind != LOW_TOK_STRING || pa->tok.aux.size) {
        low_bfmt(g_ctfe_inc_why, sizeof g_ctfe_inc_why, "`include_text` takes a path written as a plain string: `include_text \"data.txt\" .`");
        return false;
    }
    const proven_u8str_view_t pv = low_tok_body(&pa->tok);
    bool bad = pv.size == 0 || pv.size > 400 || pv.ptr[0] == '/' || pv.ptr[0] == '\\' || (pv.size > 1 && pv.ptr[1] == ':');
    for (proven_size_t i = 0; i < pv.size && !bad; i++) {
        if (pv.ptr[i] == '\\' || pv.ptr[i] == 0) bad = true;
        const bool seg0 = i == 0 || pv.ptr[i - 1] == '/';
        if (seg0 && i + 1 < pv.size && pv.ptr[i] == '.' && pv.ptr[i + 1] == '.' && (i + 2 == pv.size || pv.ptr[i + 2] == '/')) bad = true;
    }
    if (bad) {
        low_bfmt(g_ctfe_inc_why, sizeof g_ctfe_inc_why, "`include_text \"{}\"`: the path is read from the folder of this source file and stays inside it — "
                 "no absolute path, no `..`, `/` between folders (RFC-0015 §6.4)", low_sv((const char *)pv.ptr, (int)(pv.size > 120 ? 120 : pv.size)));
        return false;
    }
    const char *sf = a->file ? a->file : (pa->file ? pa->file : NULL);
    if (g_include_reader) {
        char rel[402];
        low_bfmt(rel, sizeof rel, "{}", low_sv((const char *)pv.ptr, (int)pv.size));
        return g_include_reader(sf, rel, out, n, g_ctfe_inc_why, sizeof g_ctfe_inc_why);
    }
    char path[1024];
    const char *sl = sf ? strrchr(sf, '/') : NULL;
    if (sl) low_bfmt(path, sizeof path, "{}/{}", low_sv(sf, (int)(sl - sf)), low_sv((const char *)pv.ptr, (int)pv.size));
    else low_bfmt(path, sizeof path, "{}", low_sv((const char *)pv.ptr, (int)pv.size));
    proven_u8 *b = NULL; proven_size_t got = 0; bool err = false;   // ★ W-20261113-1122 — proven 의 파일 읽기
    if (low_read_file(path, IR_INCLUDE_MAX + 1, &b, &got, &err) != 0) { low_bfmt(g_ctfe_inc_why, sizeof g_ctfe_inc_why, "`include_text`: cannot read `{:.200}` (read from the folder of this source file)", proven_arg_cstr(path)); return false; }
    if (err || got > IR_INCLUDE_MAX) {
        low_free(b);
        low_bfmt(g_ctfe_inc_why, sizeof g_ctfe_inc_why, err ? "`include_text`: reading `{:.200}` failed" : "`include_text`: `{:.200}` is larger than 1 MiB — a file read when translating holds at most that", proven_arg_cstr(path));
        return false;
    }
    *out = b; *n = got;
    return true;
}
static bool ir_ctfe_slice_arg(ir_ctx_t *c, const low_cst_t *a, proven_u8 **out, proven_size_t *n) {
    while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
    if (!a) return false;
    const proven_u8 *src = NULL; proven_size_t len = 0; proven_u8 *own = NULL;
    if (is_atom(a) && (a->tok.kind == LOW_TOK_STRING || a->tok.kind == LOW_TOK_TEXTLIT)) {
        if (ir_str_prefix_width(a->tok.aux) != 1) return false;   // `u"…"` · `U"…"` 는 넓은 원소다 — 바이트 입력이 아니다
        proven_u8str_view_t val = low_tok_body(&a->tok);
        if (a->tok.kind == LOW_TOK_STRING && !veq(a->tok.aux, "r") && !ir_unescape(c, val, a->line, &val)) return false;
        src = val.ptr; len = val.size;
    } else if (a->kind == LOW_CST_FORM && a->nkids == 2 && is_atom(a->kids[0]) && veq(a->kids[0]->tok.lex, "include_text")) {
        return ir_ctfe_include(a, out, n);
    } else if (is_atom(a) && a->tok.kind == LOW_TOK_IDENT) {
        for (proven_size_t mi = 0; mi < c->nmdata && !src; mi++)
            if (proven_u8str_view_eq(c->mdata[mi], a->tok.lex)) {
                const ctfe_call_t *mc = ctfe_call_find(c->mdatand[mi]);
                if (!mc) { const low_cst_t *g = c->mdatand[mi]; while (g && g->kind == LOW_CST_GROUP && g->nkids == 1) g = g->kids[0]; mc = ctfe_call_find(g); }
                if (!mc || !mc->ok || !(mc->arr || mc->sl)) return false;
                src = mc->bytes; len = mc->nbytes;
            }
        if (!src) return false;
    } else if (a->kind == LOW_CST_FORM && a->nkids >= 3 && is_atom(a->kids[0]) && a->kids[0]->tok.kw == LOW_KW_LIT && is_atom(a->kids[1]) &&
               is_atom(a->kids[2]) && (veq(a->kids[1]->tok.lex, "array") || veq(a->kids[1]->tok.lex, "slice"))) {
        const bool arr = veq(a->kids[1]->tok.lex, "array");
        proven_u8str_view_t ty = a->kids[2]->tok.lex;
        proven_u8 esz = ir_field_size(ty);
        bool flt = ir_is_float_ty(ty);
        proven_i64 cnt = -1; proven_size_t e0 = 3;
        if (!esz) return false;
        if (arr) { if (a->nkids < 4 || !is_atom(a->kids[3]) || !ir_int_lit(a->kids[3]->tok.lex, &cnt) || cnt < 0) return false; e0 = 4; }
        proven_size_t cap = arr ? (proven_size_t)cnt : a->nkids - e0;
        own = low_zalloc(cap ? cap : 1, esz);
        if (!own) return false;
        proven_size_t m = 0;
        for (proven_size_t q = e0; q < a->nkids; q++) {
            const low_cst_t *e = a->kids[q];
            if (is_atom(e) && e->tok.kind == LOW_TOK_IDENT && veq(e->tok.lex, "_")) { m = cap; break; }
            proven_u64 bits;
            if (m >= cap || !ir_lit_const_bits(e, flt, esz, &bits)) { low_free(own); return false; }
            for (proven_u8 b = 0; b < esz; b++) own[m * esz + b] = (proven_u8)(bits >> (8 * b));
            m++;
        }
        if (m != cap) { low_free(own); return false; }
        *out = own; *n = cap * esz;
        return true;
    } else {
        const ctfe_call_t *oc = ctfe_call_find(a);
        if (!oc || !oc->ok || !(oc->arr || oc->sl)) return false;
        src = oc->bytes; len = oc->nbytes;
    }
    own = low_alloc(len ? len : 1);
    if (!own) return false;
    if (len) memcpy(own, src, len);
    *out = own; *n = len;
    return true;
}
// 미리 짓는 동안 이 자리의 인자를 적는다 — 정수는 접기로, 그 밖은 바이트로(위). 하나라도 못 읽으면 적지 않는다(그 자리는 돌지 않는다).
void ir_ctfe_record(ir_ctx_t *c, const low_cst_t *ce) {
    if (!g_cc_prepass) return;
    while (ce && ce->kind == LOW_CST_GROUP && ce->nkids == 1) ce = ce->kids[0];
    ctfe_call_t *cc = ctfe_call_find(ce);
    if (!cc || cc->hasargs || cc->why[0] || cc->ok) return;
    const low_ctfe_names_t nm = ir_ctfe_names(c);
    if (ce->kind == LOW_CST_ATOM) { cc->nargs = 0; cc->hasargs = true; return; }
    proven_size_t na = ce->nkids - 1;
    if (na > LOW_HDR_MAXP) return;
    bool all = true;
    for (proven_size_t j = 0; j < na && all; j++) {
        bool u2;
        low_free(cc->argb[j]); cc->argb[j] = NULL; cc->argsl[j] = false;
        if (j < cc->nsty && cc->sty[j].size) {   // 구조체 입력 — 그 구조체의 바이트로(슬라이스면 원소마다)
            g_ctfe_arg_addr = false;
            if (cc->stsl[j] ? ir_ctfe_sslice_arg(c, cc->sty[j], ce->kids[j + 1], &cc->argb[j], &cc->argn[j])
                            : ir_ctfe_struct_arg(c, cc->sty[j], ce->kids[j + 1], &cc->argb[j], &cc->argn[j])) {
                cc->argsl[j] = true; if (g_ctfe_arg_addr) cc->argaddr = true; continue;
            }
            all = false; continue;
        }
        if (low_ctfe_value(ce->kids[j + 1], &nm, &cc->args[j], &u2)) continue;
        g_ctfe_inc_why[0] = 0;
        if (ir_ctfe_slice_arg(c, ce->kids[j + 1], &cc->argb[j], &cc->argn[j])) { cc->argsl[j] = true; continue; }
        if (g_ctfe_inc_why[0]) { low_bfmt(cc->why, sizeof cc->why, "{}", proven_arg_cstr(g_ctfe_inc_why)); return; }   // 파일을 못 읽었다 — 그 까닭이 이 자리의 까닭이다
        all = false;
    }
    if (all) { cc->nargs = na; cc->hasargs = true; }
}
