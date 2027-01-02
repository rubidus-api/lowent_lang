// low_cst.h — L1 point-closure CST (concrete syntax tree).
//
// The implementation commits to ONE concrete resolution of the rev.d point-closure
// surface (the residual §3.2 ambiguity is settled here, in code, per DECISION-0005):
//
//   module  = form*
//   form    = operand+ closer                 (head = first operand; rest = args, flat)
//   closer  = "."  |  ","  |  <trailing do…end supplies its own "end">
//   operand = access
//   access  = primary ( ("to"|"in") primary )*        (tight; forward/reverse, §12.D)
//   primary = ATOM | "(" form ")" | headed-block | bare-block
//   headed-block = ATOM "do" form* "end"      (ATOM heads a block form, end closes it)
//   bare-block   = "do" form* "end"
//   ATOM    = IDENT | NUMBER | STRING | TEXTLIT | true|false|none|unit
//
// Nesting is EXPLICIT — via parens or do…end (no bare-dot arity bracketing; that is
// the middle-ground/full front-end, not the mini pure reader). A statement therefore
// carries exactly one closer (tail-merge): `let x add a b .` = let(x, add(a,b)), one
// dot; nested calls use parens: `let x add a (mul b c) .`. Flat operand runs are kept
// flat here; the evaluator (S1) interprets head+args with the vocabulary Γ.
#ifndef LOW_CST_H
#define LOW_CST_H

#include "proven/types.h"
#include <string.h>
#include "proven/array.h"
#include "proven/u8str.h"
#include "low_token.h"
#include "low_diag.h"

// ★ 2026-10-02 (proven v0.6.0) — 이름의 **마지막 `sep` 자리**(없으면 PROVEN_INDEX_NOT_FOUND)와 그 뒤 꼬리(없으면 통째).
//   `m.x` 의 `x`, `vec#u32#allocs.heap_bytes` 의 마지막 `#` 뒤 — 같은 거꾸로 훑기가 열두 군데에 따로 적혀 있던 것을 모았다.
static inline proven_size_t low_view_last(proven_u8str_view_t v, char sep) {
    return proven_u8str_view_find_last(v, (proven_u8str_view_t){ .ptr = (const proven_byte_t *)&sep, .size = 1 });
}
static inline proven_u8str_view_t low_view_after_last(proven_u8str_view_t v, char sep) {
    proven_size_t i = low_view_last(v, sep);
    return i == PROVEN_INDEX_NOT_FOUND ? v : (proven_u8str_view_t){ .ptr = v.ptr + i + 1, .size = v.size - i - 1 };
}

typedef enum {
    LOW_CST_ATOM,    // leaf: .tok is the atom token
    LOW_CST_FORM,    // head + args: .tok = head token, kids = args, .closer set
    LOW_CST_BLOCK,   // do … end: kids = inner forms
    LOW_CST_GROUP,   // ( form ): kids[0] = the wrapped form
    LOW_CST_ACCESS,  // a to b in c …: kids = primaries, .ops = link operators (to/in)
    LOW_CST_ERROR,   // malformed span
} low_cst_kind_t;

typedef struct low_cst low_cst_t;
struct low_cst {
    low_cst_kind_t kind;
    low_token_t    tok;      // ATOM: the atom; FORM: head token; ACCESS/BLOCK/GROUP: first token
    low_cst_t    **kids;
    proven_size_t  nkids;
    low_kw_t      *ops;      // ACCESS only: nkids-1 link operators (LOW_KW_TO / LOW_KW_IN)
    low_tok_kind_t closer;   // FORM only: LOW_TOK_DOT | LOW_TOK_EOF(=end/implicit)
    // ★★★ 수식자는 **껍질을 벗기되 표시는 남긴다.** 전엔 껍질을 통째로 버려서 소비자가
    //   `export` 를 **볼 수 없었고**, 그래서 가시성이 **강제될 수 없었다** — `comptime` 과
    //   똑같은 병이다: **지어질 수 없게 만들어 놓고 "아직 못 한다" 고 말했다.**
    // ★★★★ **한정을 지우면서 어디를 가리켰는지도 지웠다** (알려진 결함 qualifier-erased-flat-lookup,
    //   2026-08-11 발견 → 2026-08-14 고침). `ck_narrow_qual` 이 `M.member` 를 bare `member` 로
    //   좁히는데(RFC-0011 — 뒤의 검증기들이 bare 를 본다), 그러면 **어느 모듈의 member 였는지**가
    //   사라진다. 이름이 겹치는 두 모듈이 한 단위에 있으면 뒤끝의 평평한 조회가 **남의 시그니처**를
    //   집었고, 그래서 **파일 순서만 바꿔도 같은 프로그램이 초록/빨강으로 갈렸다**(실측).
    //   ⇒ 좁히되 **가리킨 모듈을 여기 남긴다.** 비어 있으면 bare 호출이다(전과 같다).
    proven_u8str_view_t qual_mod;
    bool           is_export;   // `export <op>` 였는가 (모듈 밖에서 보인다)
    bool           is_unsafe;   // `unsafe <op>` 였는가 (unsafe 효과를 쓸 자격)
    // ★★★ **`extern` = 몸이 C 에 있다** (RFC-0063). 본문이 있으면 오류다 — 몸이 둘일 수는 없다.
    bool           is_extern;
    // ★ RFC-0135 D12 — 바인딩의 `using <할당기> keep` : 블록 끝에 돌려주지 않는다. 펼치기 패스가 `keep` 낱말을 빼고
    //   `using` 원자에 이 표시를 남긴다(뒤의 소비자는 늘 `using <이름> be` 두 낱말만 본다).
    bool           is_keep;
    // ★★★ **`unsafe target <iset>`** (RFC-0040 D5) — target 전용 intrinsic 격리 블록. iset 이 비어 있지
    //   않으면 이 op 은 target-게이트다: 그 명령셋을 주는 target 에서만 컴파일된다(아니면 E-TARGET-INTRIN).
    //   `target` 은 **문맥 낱말**(task_group 처럼 — 어휘 0 증가). intrinsic 몸통은 아직 없다(스캐폴드·격리만).
    proven_u8str_view_t target_iset;
    bool           synth;    // ★ 정규화가 **만든** 괄호인가 (저자가 쓴 괄호와 구별한다).
    bool           regen;    // ★ 처리기가 **다시 지은** 문장인가(배열 결과의 숨은 묶기 · 자리를 넘기는 return). 그 문장을 묶는 괄호는
                             //   «원문에 구조가 없다» 는 셈(`--nest`)에 넣지 않는다 — 원문에 없던 문장이다.
                             //   이것이 있어야 `low_flat_kids` 가 **평평한 입력에 항등**임을
                             //   보장할 수 있다 — 저자의 괄호는 건드리지 않는다.
    bool           tyarg;    // ★ 단형화가 나르는 **낱말 여럿인 타입 인자**(`slice u8`)를 담은 괄호 — 접기가 끝나면 타입 자리에서 펼친다(low_mono.c · 정본 §6.2.26)
    bool           madefix;    // 단형화기가 `lit <제네릭> … do` 로 봉합한 자리 — 다시 봉합하지 않는다
    proven_u32     line, col;
    // ★★★ **어느 파일에서 왔는가** (2026-08-06 · 단계 V).
    //
    //   한 컴파일 단위는 여러 파일이다(`use … from "…"` 가 딸려 온다). 그런데 각 파일은
    //   **따로 렉스·파싱되고 폼만 이어 붙는다** — 즉 **줄 번호가 파일마다 1 부터 다시 시작**
    //   하는데 진단은 줄만 실었다. 그래서 *"5:0 E-…"* 가 **어느 파일의 5 번 줄인지 알 수 없었다.**
    //   ⇒ 이 부족이 조사를 세 번 늦췄다(utf8/utf16 충돌 · pool/spsc · 단계 U 슬라이스 ③).
    //   ★ 정적 문자열(argv 의 경로)을 그대로 가리킨다 — 복사도 소유도 없다. NULL = 모름.
    const char    *file;
};

// ★★ **인스턴스가 어디서 만들어졌는가** (RFC-0084 §2.3) — 단형화의 오래된 병은 진단이
//   *"네가 쓰지도 않은 코드의 줄"* 을 가리키는 것이다(C++ 템플릿 오류가 악명 높은 이유).
//   틀의 줄은 여전히 옳다 — **모자란 것은 사용 자리**다. 그래서 둘 다 말한다.
#define LOW_MONO_MAXSITE 64
typedef struct {
    proven_u8str_view_t name;   // `vec#u32` 같은 인스턴스 이름
    proven_u32          line;   // 그것을 **부른/쓴** 줄
} low_mono_site_t;

typedef struct {
    low_cst_t   **forms;   // top-level forms
    proven_size_t nforms;
    proven_array_t diags;  // of low_diag_t
    bool ok;
    low_mono_site_t sites[LOW_MONO_MAXSITE];   // 단형화 유래(이름 → 사용 자리)
    proven_size_t   nsites;
    // ★★★★★ **버려진 틀** — 단형화는 *"틀 자신은 빠진다"* 로 폼 목록을 다시 쓴다.
    //   인스턴스가 하나라도 있으면 그 자리에 인스턴스가 들어가지만, **아무도
    //   부르지 않은 제네릭**은 아무것도 안 들어가 폼이 통째로 사라진다 — 그리고
    //   사라진 폼은 **검사도 안 받는다**(가림·이름·접근 규칙 전부). 안 보는 자리는
    //   통과하는 자리와 구별되지 않는다(2026-08-14 교훈의 재발).
    //   ⇒ 버린 틀을 여기 남겨, **타입을 몰라도 되는 검사**만 이것도 훑는다.
    //     (타입검사·IR 은 그대로 단형화된 목록만 본다 — 틀의 몸에는 `t` 처럼
    //      존재하지 않는 타입이 있어서, 그것들을 태우면 거짓 진단이 난다.)
    low_cst_t   **gforms;
    proven_size_t ngforms;
} low_parse_result_t;

// Parse the token stream into a CST. `node_alloc` should be arena-backed (nodes are
// bulk-freed); `work` (heap) backs growable temporaries, the diag array, and the
// top-level form list. Token views must outlive the result.
[[nodiscard]] low_parse_result_t low_parse(proven_allocator_t node_alloc,
                                           proven_allocator_t work,
                                           const proven_array_t *tokens);

// ★ RFC-0141 — 옛 철자(`let n be …` · `if c . do` · `for i count …` · `using al keep`)를 만난 자리마다 «고칠 글자» 를 적어 둔다.
//   `--migrate` 가 그것을 원문에 적용해 새 철자로 옮긴다(나머지 글자 · 줄바꿈 · 주석은 그대로). 너그러운 모드(`--fmt` · `--migrate`)에서는
//   옛 철자의 진단을 내지 않는다 — 나무는 어느 쪽이든 새 꼴로 선다.
typedef struct { proven_u32 line, col, del; const char *ins; } low_fix_t;
void low_parse_lenient(bool on);
const low_fix_t *low_parse_fixes(proven_size_t *n);
void low_surface_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);   /* RFC-0141: 새 표면 → 안쪽 나무 */
/* RFC-0159 — `object <트레이트>` · `dyn`: ⓐ 열거와 고르는 op 을 짓는다(표면을 내린 직후) · ⓑ 저자의 글을 옮겨 적는다(선언 차례 패스 뒤) */
bool low_dyn_generate(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, proven_size_t *nforms0);
bool low_dyn_rewrite(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);

// Print the CST as an indented tree (debug).
void low_cst_dump(const low_parse_result_t *pr);

// Re-emit the CST as canonical source (naked↔paren round-trip formatter).
void low_cst_fmt(const low_parse_result_t *pr);

// ★★★ **절(clause) 어휘는 하나다.** (RFC-0057 의 교훈을 어휘로 확장)
//
//   네 파일이 각자 목록을 갖고 있었고 — **갈렸다**:
//     low_check 12개 · low_typecheck 11 · low_contract 11 · low_ir 10
//   `satisfies` 를 셋이 몰랐다. 그래서 **앞 절의 스캔이 그것을 삼켰다**:
//
//       fn f … requires ge a 1 . satisfies t .   →   **E-REQ-UNDEF** (거짓 양성)
//       fn f satisfies t . … requires ge a 1 .   →   ok
//
//   ★ **절의 순서가 진단을 바꿨다.** 절은 **무순서**여야 한다(RFC-0008: spec = 무순서 요구사항 집합).
//   ⇒ 하나의 뜻에 네 개의 표현이 있으면, 그 넷은 **반드시 갈린다.** 하나로 둔다.
bool low_is_clause_word(proven_u8str_view_t v);

// ══ 정규화된 op 헤더 (DECISION-0015, 두 번째 조각) ═══════════════════════════
//
// ★★★ **op 의 머리를 읽는 코드가 여섯 벌 있었다.** low_check(15) · low_ir(17) ·
//   low_typecheck(4) · low_contract(4) — 각자 `input` 절을 자르고, 각자 한정자를 건너뛰고,
//   각자 타입 낱말의 범위를 정했다. **그리고 각자 조금씩 다르게 틀렸다:**
//     · actor 핸들러의 `input` 절이 **통째로 버려졌다** — `--check` 는 초록불이었고,
//       실행하면 **산술을 탓했다**(교훈 5: 오진).
//     · 관계형 `requires` 를 **강제·구간사실·오라클 세 곳이 서로 다르게** 읽었다.
//     · `input a mut slice u8 .` 의 `mut` 을 어떤 스캐너는 건너뛰고 어떤 스캐너는 안 건너뛰었다.
//
//   ⇒ **한 번만 읽는다.** 아래 구조체가 op 의 머리에 대한 **유일한 답**이다.
//   (`low_op_summary()` 가 효과에 대해 한 것 · `low_is_clause_word()` 가 절 어휘에 대해 한 것 —
//    같은 처방의 일반화다.)
typedef struct {
    proven_u8str_view_t name;      // 파라미터 이름
    // ★ **타입의 경계는 어디인가** — 이것을 소비자마다 다르게 정하고 있었다.
    //   `mut` 은 **타입의 일부다**(SPEC-002: 접근 한정자, type-core 에만). `owned T` 도 타입이다.
    //   `comptime` 은 **타입 밖이다** — 파라미터의 속성이지 타입이 아니다.
    //   ★ low_typecheck 는 이름 **한 낱말만** 건너뛰어서 `comptime` 을 타입에 섞었고,
    //     low_ir 은 벗겼다. **같은 절을 두고 두 소비자가 다른 타입을 봤다.**
    proven_size_t       ts, te;    // 타입 낱말 [ts, te) — **`mut`/`owned` 포함**, `comptime` 제외
    proven_size_t       core;      // 타입 **알맹이**의 시작 — `mut`/`owned` 도 벗긴 자리
    bool                is_comptime;
    bool                is_mut;
    bool                is_owned;
    bool                is_uptr;   // ★ `unsafe_ptr T` — C 로 넘길 **생 포인터**(RFC-0066 가족). unsafe.
    bool                is_view;   // ★ RFC-0150 §8-32 — `view T` · `mut view T`: 바이트 위의 창(알맹이 T 앞의 한정어)
} low_param_t;

// ★★★ **파라미터 한도의 원본은 여기 하나다** (WO-0204, 2026-09-12). CST 가 가장 이른 층이라
//   여기서 정하고, IR(`LOW_MAX_PARAMS`)·타입검사(`TC_MAXP`)·방출 C(`LW_MAXP`)가 **이 수를 가리킨다**.
//   전에는 같은 16 이 네 곳에 따로 살았다 — 한 곳만 낡으면 나머지는 낡은 줄도 모른다(교훈 7).
//   8 → 16 → 32. 32 가 천장인 이유는 파라미터 종류표가 32 비트 마스크이기 때문이다(low_ir.h 참조).
#define LOW_HDR_MAXP 32

// ★★ RFC-0132 T2b-2 — **한 op 의 틀 안 나열 자리의 한도**(바이트, 구현 정의 — §5.3 «틀 크기 한도»). 넘으면 거부한다
//   (`E-FRAME-SIZE`) — 조용히 힙으로 옮기지 않는다. 검사층(`ck_lit_walk`)과 IR 이 **이 수 하나**를 본다.
#define LOW_LBUF_MAX 65536u
// ★ RFC-0135 S3 (D5) — 대상 기계마다 다른 한도: 운영체제가 없는 기계는 스택이 작다. 검사층과 IR 이 이 함수 하나를 본다.
#define LOW_LBUF_MAX_FREE 4096u
unsigned low_lbuf_max(void);

typedef struct {
    const low_cst_t    *form;      // op form 자신
    proven_u8str_view_t name;      // op 이름
    bool                is_calc;   // fn → 순수를 선언한다
    low_param_t         p[LOW_HDR_MAXP];
    proven_size_t       np;
    bool                too_many;  // ★ 넘치면 **말한다**. 조용히 자르지 않는다.
    proven_size_t       out_s, out_e;   // `output` 절의 낱말 범위 (없으면 0,0)
    proven_size_t       eff_s, eff_e;   // `effects` 절의 낱말 범위 (없으면 0,0)
    bool                is_variadic; // ★ `variadic` 절 — 씨의 가변인자 함수 호출(RFC-0063 §5)
    // ★★★★ RFC-0112 D8 — `using <이름> <타입> .` (없으면 비어 있다). `low_using()` 이 단형화 앞에서 이 절을
    //   첫 실행 입력으로 바꿔 적으므로, 그 뒤의 소비자는 이것을 보지 않는다.
    proven_u8str_view_t using_name, using_type;
    proven_size_t       np_call;   // 부르는 쪽이 **적는** 인자 수(`using` 이 대신 채우는 것을 뺀다)
    const low_cst_t    *body;      // `do … end` 본체 (없으면 NULL)
} low_op_header_t;

// op form 하나에서 헤더를 읽는다. **여기가 유일한 답이다.**
low_op_header_t low_op_header(const low_cst_t *opform);
// ★★★★ WO-0217 — 머리 절의 차례. 입력이 아닌 절은 `low_clause_rank`, 입력은 `low_input_rank`(절의 [at, end)).
int low_clause_rank(proven_u8str_view_t word);
int low_input_rank(const low_cst_t *opform, proven_size_t at, proven_size_t end);
proven_size_t low_hdr_clause_order(const low_cst_t *f, proven_size_t from, proven_size_t to,
                                   proven_size_t *starts, proven_size_t *ends, int *ranks,
                                   proven_size_t max_spans, proven_size_t *order_out,
                                   bool *inputs_ordered_out);

// ★★★★ RFC-0112 D8 — `using` 을 푼다: 부르는 자리에 얼로케이터 인자를 끼우고, 받는 쪽 절을 입력으로 바꾼다.
//   나무(`low_nest`) **뒤**, 단형화(`low_mono`) **앞**에 한 번 돈다.
void low_using(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);
void low_using_arrays(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);
// RFC-0150 §8-31 — 열거의 `layout uN .` 줄을 떼어 폭을 적어 둔다(main.c 의 서식 아닌 길에서 한 번). 폭 = 바이트 수, 없으면 0.
void low_enum_layout(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);
proven_u8 low_enum_layout_width(proven_u8str_view_t name);   // 그 가운데 입력 배열 걸음만(`--flat`)
// ★ RFC-0144 §6-2 — `matrix` 를 나무 위에서 `array` · `subslice` 로 옮겨 적는다(low_matrix.c). 선언 차례 패스 앞에서 한 번 돈다.
//   거절했으면 false — 진단은 `pr->diags` 에 있다.
bool low_matrix_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);
/* 줄의 나열: `lit slice (array t m) <줄>… .` → 안쪽 꼴. 줄 수를 적은 `lit array (array t m) n <줄>… [_]` 은 배열 안의 배열(RFC-0155 §8-3) — `_` 를 펼친다. migrate(--fmt) 면 그대로 둔다 */
// 나열 리터럴의 원소가 수의 별칭이면 그 수로 옮겨 적는다. `range` 면 원자의 tok.aux 에 이름을 남긴다(low_ir_range.c).
void low_lit_elem_alias(low_parse_result_t *pr);
bool low_rows_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, bool migrate);
// RFC-0155 §8-2 — 사람의 차례(개수가 먼저)를 안쪽 차례(원소가 먼저)로. mode 0 번역 · 1 서식(옛 차례를 받는다) · 2 거꾸로(서식기가 찍기 전)
bool low_order_lower(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, int mode);
void *low_tyctx_open(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);
void low_tyctx_form(void *ctx, const low_cst_t *topform);
proven_size_t low_tyctx_enter(void *ctx, const low_cst_t *opform);
void low_tyctx_leave(void *ctx, proven_size_t mark);
proven_size_t low_tyctx_type_end(void *ctx, low_cst_t *const *kids, proven_size_t i, proven_size_t end);
void low_bind_else_expand(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);   /* RFC-0135 S1 */
void low_bind_else(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);          /* RFC-0135 S1 */
void low_decl_order(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, bool strict);   /* RFC-0132 T1 */
// RFC-0163 — 지은 감싸개의 이름인가(`<op>::parallel`, 단형화한 것은 그 뒤에 `#…` 가 붙는다)
static inline bool low_is_par_wrap(proven_u8str_view_t n) {
    for (proven_size_t i = 1; i + 10 <= n.size; i++)
        if (memcmp(n.ptr + i, "::parallel", 10) == 0 && (i + 10 == n.size || n.ptr[i + 10] == (proven_byte_t)'#')) return true;
    return false;
}
// RFC-0163 — `parallel <op> <인자>. .` 을 감싸개의 보통 부름으로(low_par.c)
void low_par_calls(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, proven_size_t *nforms0);
// ★ RFC-0171 — `parallel do <let>* end .` 를 펴서 바깥 블록의 문장으로 둔다(그 `let` 은 `end` 뒤에서도 보인다).
//   갈래의 `let` 원자에 표시를 남긴다(tok.aux): 첫 갈래 "pd{" · 사이 "pd|" · 끝 "pd}" · 하나뿐이면 "pd{}". 하강(low_ir_stmt.c)이 그것을 읽는다.
void low_pardo_flatten(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);
bool low_pardo_mark(const low_token_t *t, bool *open, bool *close);
bool low_pardo_effect(const low_token_t *t);
void low_local_lift(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work, proven_size_t *nforms0);  /* RFC-0121: 로컬 op 끌어올리기 */
void low_call_host_strip(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);         /* RFC-0127 ⓒ: 권한 잎의 `call_builtin` 벗기기 */
void low_def_require(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);             /* RFC-0147 §7: 줄 타입에 이름을 붙인 선언 거절 */
void low_decl_migrate(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work);            /* --fmt: 옛 선언 → 새 모양 */

// ★★★ arity 단일화 — 평평한 원자 열에 괄호를 박아 **진짜 나무**를 세운다(CST → CST).
//   파서는 무지한 채로 둔다(구조=문자열). 나무는 파스 **다음에** 선다.
//   불규칙한 머리를 만나면 **그 자리는 평평하게 남긴다** — 틀린 나무보다 없는 나무가 낫다.
//   `nested`/`gave_up` 으로 **얼마나 세웠고 얼마나 포기했는지** 정직하게 돌려준다.
// ★ 나무를 **원래의 평평한 열**로 되편다. 평평한 입력에는 **항등**이다.
//   나무 이전의 눈을 가진 스캐너를 위한 **단 하나의 창** — 다리이지 목적지가 아니다.
//   (이 창을 쓰는 자리 수가 곧 남은 빚이다.)
proven_size_t low_flat_kids(const low_cst_t *f, const low_cst_t **out, proven_size_t max);
proven_size_t low_flat_bound(const low_cst_t *f);   // 아래 두 창이 낼 수 있는 가장 많은 수
// ★ 저자의 괄호까지 펴는 판 — 빌림 스캐너(E-EXCL)처럼 괄호에 뜻이 없는 소비자만 쓴다.
proven_size_t low_flat_kids_deep(const low_cst_t *f, const low_cst_t **out, proven_size_t max);

// ★ 마지막 정규화가 **무엇 때문에 포기했는지** — 이름과 횟수. 줄이려면 알아야 한다.
void low_nest_report(char *buf, proven_size_t cap);
// ★ 보고는 **파일**에 대해 한다 — 링크된 의존의 폼은 세지 않는다(나무는 단위 전체에 선다).
void low_nest_set_report_limit(proven_size_t n);

// ★★★ **제네릭 = comptime 타입 파라미터 + 단형화** (RFC-0021).
//   호출 자리마다 구체 op(`pick#rect`)을 만들고 본문의 타입 파라미터를 치환한다(CST → CST).
//   그러면 뒷단(검사·타입·IR)은 **제네릭을 아예 모른다** — 간접 호출 0, 계약 그대로 전파.
// ★ 이 op 이 **제네릭 틀**인가 (comptime 타입 파라미터, 또는 타입 자리에 쓰인 comptime 값 파라미터).
//   틀은 IR 로 낮추지 않는다 — 호출은 전부 인스턴스로 재작성되고, 틀의 몸은 지워진 파라미터를 참조한다.
bool low_is_generic_template(const low_cst_t *f);
// ★ 2026-10-31 — 이 op 의 `comptime` 값 매개변수가 타입의 레인 자리(`vec <t> <name>`)에 쓰이는가(그러면 단형화가 값을 글에서 읽는다)
bool low_param_used_as_lane(const low_cst_t *f, proven_u8str_view_t name);
// ★ RFC-0152 §8-10 — `--flat` 에서 부르지 않는 제네릭 틀을 뺀다(나무 모드는 단형화가 뺀다).
void low_flat_drop_uncalled(low_parse_result_t *pr);

void low_mono(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work,
              proven_size_t *ninst, proven_size_t *nsub);

void low_nest(low_parse_result_t *pr, proven_allocator_t node_alloc, proven_allocator_t work,
              proven_size_t *nested, proven_size_t *gave_up);

// ★ 2026-09-14 — 폼이 덮는 마지막 줄(진단에 파일을 실을 때, 그 줄이 이 폼 안인지 본다)
static inline proven_u32 low_cst_last_line(const low_cst_t *n) {
    proven_u32 m = n ? n->line : 0;
    while (n) {
        if (n->line > m) m = n->line;
        if (n->kind == LOW_CST_ATOM || n->nkids == 0) { if (n->tok.line > m) m = n->tok.line; break; }
        n = n->kids[n->nkids - 1];
    }
    return m;
}
// 줄이 이 폼 안이면 그 폼의 파일, 아니면 NULL — **짐작해서 붙이지 않는다**
static inline const char *low_cst_file_for_line(const low_cst_t *f, proven_u32 line) {
    if (!f || !f->file || !line) return NULL;
    return (line >= f->line && line <= low_cst_last_line(f)) ? f->file : NULL;
}

#endif // LOW_CST_H
