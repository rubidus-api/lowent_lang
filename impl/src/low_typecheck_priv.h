#ifndef LOW_TYPECHECK_PRIV_H
#define LOW_TYPECHECK_PRIV_H
/* low_typecheck_priv.h — shared internals for low_typecheck.c and low_typecheck_infer.c. */
#include "low_mem.h"
#include "low_fmt.h"
#include "low_hwm.h"
#include "low_typecheck.h"
#include "low_nidx.h"
#include "low_token.h"
#include "low_diag.h"
#include "low_ir.h"
#include "low_arity.h"
#include "low_refs.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

bool low_ir_is_builtin_op(proven_u8str_view_t name);

typedef enum { TK_UNKNOWN, TK_BOOL, TK_INT, TK_FLOAT, TK_SLICE, TK_NAMED, TK_UNIT,
               TK_WRAPPED, TK_VEC, TK_MASK } tk_t;

// bits==0 → width unknown (mixed expr / untyped). Integer literals carry their
// value (lit/val/neg) so declared-width fit is checked exactly; a literal's own
// width stays free (5 fits u8 and u64 alike).
typedef struct {
    tk_t        k;      // core kind (through the ref, when rk != 0)
    proven_u8   bits;
    bool        sign;
    bool        lit;
    proven_u64  val;
    bool        neg;
    proven_u64  valhi;  // ★ RFC-0151 Q3 ⓧ — 정수 리터럴의 위 64 비트(값이 `u64` 를 넘을 때만 0 이 아니다 · 128 비트 자리만 받는다)
    proven_u8   rk;     // reference kind: 0 = value, 1 = ref (shared), 2 = mut_ref
    proven_u32  nominal;// 0 = plain uN/iN · 1 = usize/idiff (RFC-0052 D11 — 구분 타입) · ≥2 = newtype. ★ 2026-12-09 u8 → u32: 255 번째 newtype 이 0(평범한 정수)으로 돌았다
    double      fval;   // float literal 의 값 (lit && k == TK_FLOAT 일 때)
    bool        has_rng;// RFC-0055 D7: 선언된 **범위**를 가진 정수 (range [τ] lo hi)
    proven_i64  rlo, rhi;
    bool        is_mut; // ★ `mut` 로 선언됐는가 — 슬라이스 원소 쓰기의 전제
    proven_u8   lanes;  // TK_VEC / TK_MASK: 레인 수
    proven_u8   vflt;   // TK_VEC: 원소가 부동인가
    proven_u8   ebits;  // TK_SLICE: 원소 폭(비트). 0 = 미상
    proven_u8   enom;   // TK_SLICE: 원소의 명목(1 = `usize` · `idiff`) — `slice usize` 와 `slice u64` 는 다른 타입이다(32 비트 대상에서는 원소의 크기도 다르다). RFC-0149 L4
    bool        esign;  // TK_SLICE: 원소 부호
    bool        eflt;   // TK_SLICE: 원소가 부동인가
    proven_u8   erow;   // TK_SLICE: 원소가 **줄**(`slice (array T M)`, RFC-0132 §13.10) — ebits 등은 줄 안 원소의 것. ★ RFC-0155 §8-6 — 수는 겹의 깊이:
                        //   1 = 줄 안이 원소 · 2 = 줄이 다시 줄의 배열 … `idx` · `for` 는 하나씩 줄인다(0 이 되면 원소의 슬라이스)
    proven_u32  erowh;  // TK_SLICE: 줄의 모양(겹마다의 길이) — 0 = 모름. 한 겹 벗기면 모름이 된다(2026-12-01)
    // ★★★ **틀 인자는 타입의 일부다** (X-0009 · 2026-08-15). `gv u32 …` 와 `gv u8 …` 은
    //   지금까지 **둘 다 그냥 TK_NAMED** 였다 — 머리 이름도, 인자도 안 실려서 바인딩에서
    //   서로 통과했고, 같은 저장소를 다른 원소폭으로 읽으며 **조용히 틀린 값**을 냈다.
    //   ☞ 좁게 싣는다: 머리 이름(`nname`)과 **나머지 낱말의 해시**(`targ`). 비교는
    //     *머리가 같은데 인자가 다를 때*만 문다 — 투명 별칭(머리가 아예 다른 이름)은
    //     여전히 안 건드린다(SPEC-004 §89 가 *같은 타입*이라 했다).
    // ★★★★ **`option` 과 `result` 는 다른 것이다** (2026-08-15, RFC-0075 Stage 4 Task 2).
    //   둘 다 그냥 `TK_WRAPPED` 라, 검사기는 `option handle` 자리에 `result handle` 을 넣어도
    //   아무 말도 안 했다. 그 상태에서 라이브러리를 두 자리 → 세 자리로 옮기면 **컴파일러가
    //   길을 안내하지 못한다** — 손으로 옮기고 손으로 맞기를 바라는 셈이다.
    //   ⇒ 감싸개의 **종류**를 싣는다. 0 = 미상 · 1 = option · 2 = result.
    //   ★ 0(미상)은 늘 호환이다: 추론이 payload 를 아직 안 나르는 자리가 많고,
    //     모르면 안 무는 쪽이 옳다(거짓음성 < 거짓양성).
    proven_u8   wrap;
    // ★ X-0085 — 감싸개의 **알맹이 종류**(tk_t: 정수·부동·bool·슬라이스만, 0 = 미상). `option u64` 자리에 `option slice u8`
    //   이 들어가도 말이 없었다. 좁게 싣는다: 선언에 한 낱말로 적힌 알맹이만. 둘 다 알 때만 문다.
    proven_u8   pk;
    // ★★★ RFC-0149 L4 (2026-10-13 소유자 «깨져도 되니까 다 제대로») — 알맹이가 **정수 · 부동**이면 그 폭 · 부호 · 명목도 싣는다.
    //   `output option u64` 인 op 이 `usize` 를 `some` 으로 내도 서고, `some_value` 는 «모름» 을 내서 받는 쪽도 검사받지 않았다 —
    //   `usize` 와 `u64` 가 감싸개 속에서는 섞였다. pbits 0 = 미상(리터럴을 감쌌거나 선언이 한 낱말이 아니다) — 모르면 물지 않는다.
    proven_u8   pbits; bool psign; proven_u32 pnom;
    proven_u8str_view_t ename;  // ★ RFC-0148 S5 — `result T E` 의 오류 타입 이름(`error_value` 가 꺼낸다)
    proven_u8str_view_t pname;  // ★ RFC-0148 S5 — 알맹이의 이름(구조체 · 열거형). **꺼낼 때만** 쓴다 — 대조에는 쓰지 않는다(X-0085 의 «넓게 실었더니 빨개졌다»)
    proven_u8   pwrap, ipk;     // ★ RFC-0148 S5 — 알맹이가 또 감싼 것(pk == TK_WRAPPED)이면 그 감싸개의 종류와 **안쪽** 알맹이의 종류(폭은 pbits · psign · pnom 에)
    bool        bydecl;         // ★ RFC-0148 S5 — 모름이어도 S5 가 거절하지 않는다: 값의 타입이 **구성상** 받는 자리의 선언이다(`using` 패스가 선언대로 짓는 값)
                                //   이거나, 이 식이 이미 다른 진단으로 거절됐다(같은 자리를 두 번 말하지 않는다)
    proven_u8str_view_t nname;  // TK_NAMED: 머리 타입 이름
    proven_u32  targ;           // TK_NAMED: 틀 인자 낱말들의 해시(0 = 인자 없음/미상)
    proven_u8   sbits;          // 그 문자열의 코드 단위 폭 — `"…"` 는 8 · `u"…"` 는 16 · `U"…"` 는 32
    bool        slit;           // ★ 직접 적은 문자열 · 텍스트 리터럴(TK_NAMED 로 나온다) — 수 · bool 자리에는 들지 않는다(2026-10-24)
    // ★ RFC-0154 §8-19 (가) — 환경의 **접힌 지역 `let`** 이 지닌 번역 시점 값(cfold 일 때만). 환경 칸에만 산다: env_find 가 지워서 돌려주므로
    //   식의 타입으로 번지지 않는다(번지면 `let m u64 add n. 1 .` 의 m 이 n 의 값을 지닌 것처럼 보인다).
    bool        cfold, cfu;
    proven_i64  cfv;
    // ★★ 2026-11-11 (W-20261111-0940 O2 · RFC-0052 D6 · 정본 §6.3.6 (2)(2a)) — **0 이 아님이 보장된 값.** `pnz` = 감싼 것의 알맹이가
    //   `nonzero`(`nonzero_of` 가 낸 option · `option nonzero T` 로 적은 것) · `nz` = 그것을 `some_value` 로 꺼낸 값 · 그 값으로 묶은 `let`.
    //   `div_nz` 의 제수만 이것을 읽는다 — 그 자리에서 **낱말의 꼴로** 다시 본다(셈의 결과로 번지는 것은 읽지 않는다).
    bool        nz, pnz;
    bool        undecl;         // ★ 2026-11-12 (E3) — 선언되지 않은 이름에서 온 모름(하강층이 E-IR-UNDEF 로 짚는다)
} ty_t;

// ★★★★ **용량이 조용히 검사를 멈추게 했다** (2026-09-09 · REQ-0010 · REQ-0011).
//   두 수가 «표가 차면 그만» 이었고, 그 뒤의 프로그램은 **검사를 아예 안 받았다**:
//     · `TC_MAXP` 가 8 이라 **아홉 번째 파라미터부터** 타입이 안 실렸다 ⇒ 그 이름을 쓰는
//       본문이 검사되지 않았다(`bool` 을 낸다고 적고 아홉 번째 u64 를 돌려줘도 초록).
//     · `TC_MAXSIG` 가 128 이라 op 이 129 개인 단위에서 **129 번째부터 몸통이 안 걸렸다**
//       (틀린 반환이 그대로 통과했다).
//   ⇒ 두 가지를 함께 고친다: **한계를 IR 과 맞추고**(파라미터 16 = `LOW_MAX_PARAMS`),
//     그래도 넘치면 **시끄럽게 거절한다**(`E-TYPE-LIMIT`).
//   ☞ *한계는 있어도 된다. 그러나 한계에 닿았을 때 «검사했다» 고 말하면 그것은 거짓말이다.*
//     (바로 아래 순환 탐지기가 같은 규율을 이미 적어 두었다: 거절이 정직한 답이다.)
#define TC_MAXP LOW_HDR_MAXP   /* ★ 수를 베끼지 않는다 — 원본은 low_cst.h 하나다(WO-0204). 그 위는 IR 이 arity 로 거절한다 */
/* ★ 256 → 512 (2026-09-18, X-0032). `lowget` 이 TLS·암호·인증서·신뢰 저장소를 한 단위로
 *   묶으면서 op 이 256 을 넘었다 — 진단이 그 자리에서 **거절**했고(초록이 아니라), 그것이
 *   이 수가 있는 까닭이다. 올리는 근거: 이 표는 `tc_sig_t`·`tc_struct_t`·`tnames` 셋을
 *   같은 수로 잡으므로 512 면 세 배열이 커지지만 전부 컴파일러 안의 자리이고, 프로그램이
 *   쓰는 메모리와는 무관하다. ☞ 한계는 있어도 된다. 닿았을 때 「검사했다」고 말하지만 않으면. */
// ★ 2026-12-09 (W-20261209-1712) — op 한도는 **하나의 수**다: IR_MAXOPS(65536, low_ir.h). 서명 표는 op 수만큼 잡는다.
#ifndef TC_MAXSIG
#define TC_MAXSIG IR_MAXOPS
#endif
// ★ W-20261209-1712 — **타입 쪽 표의 한도는 op 한도와 따로다**(소유자 결정: op 한도만 올리고 구조체 쪽은 이번에 안 건드린다).
//   struct · 타입 이름 · 별칭 · newtype · 브랜드 · 순환 탐지 스택이 이 수를 본다. 전엔 TC_MAXSIG 하나가 둘 다였다.
//   op 쪽(서명 표 `sigs` · 액터 proc 서명 `g_asig`)은 실제 개수만큼 잡는다 — 한도는 TC_MAXSIG 가 거절로 지킨다.
// ★ W-20261209-2214 (소유자 «구조체 한도도 가변이 되어야») — 그 타입 쪽 한도(TC_MAXTYPES 512)도 없앴다: 구조체 · 타입 이름 · 별칭 ·
//   newtype · 브랜드 · 열거 갈래 · 모듈 상수 표는 단위 크기만큼 자라고(LOW_FIT), 이름 찾기는 색인(low_nidx)으로 한다.
#define TC_MAXENV 128

typedef struct {
    proven_u8str_view_t name;
    ty_t                params[TC_MAXP];
    proven_size_t       nparams;
    ty_t                ret;
    const low_cst_t    *body;
    // ★★★★★ **그리고 본문은 제 폼에서 파라미터 이름을 받아야 한다** (X-0008 · 2026-08-15).
    //   pass 2 가 폼을 **이름으로 다시 찾고 있었다** — 단위 안 **첫 일치**를. 그래서
    //   `hashmap.put` 의 파라미터 이름·개수가 `strmap.put` 의 타입에 붙어, 본문의
    //   `sm_write slots keys …` 가 **남의 시그니처로** 검사되며 E-TYPE-ARG 를 냈다.
    //   ⇒ **찾지 않는다.** pass 1 이 이미 그 폼을 손에 들고 있으니 그대로 들고 온다
    //   (조회를 고치는 것보다 조회를 **없애는** 것이 낫다 — 틀릴 자리가 사라진다).
    const low_cst_t    *form;
    // ★★★★ **같은 이름의 시그니처가 둘일 수 있다** (2026-08-15). `hashmap` 과 `strmap` 은
    //   `lookup`·`put`·`del`… 일곱을 겹치고 시그니처가 다르다. 이름만 보면 **남의 시그니처**로
    //   인자를 검사해 `E-TYPE-ARG` 가 났다 — 두 모듈이 한 단위에 공존할 수 없었다.
    //   ⇒ 같은 규율을 여기도: **한정이면 그 모듈, 아니면 제 모듈, 그래도 없으면 첫 일치.**
    proven_u8str_view_t mod;
} tc_sig_t;

typedef struct { proven_u8str_view_t name; ty_t ty; } tc_var_t;

// ★ 구조체 선언 — 타입체커가 이것을 **아예 몰랐다.** 그래서 `make` 리터럴이
//   필드 타입도, 누락도, 없는 필드도 검사받지 않았다:
//     struct p  x u8 . y u8 . end
//     make p do x 1 . end          → {x 1}          y 가 **아예 없다**
//     make p do x 1 . ghost 2 . end→ {x 1, ghost 2} 선언에 없는 필드가 들어간다
//     make p do x <i32> . … end    → {x -1}         u8 인데 -1
//   구조체 선언이 아무것도 강제하지 않았다. 선언은 검사되지 않으면 거짓말이 된다.
// ★ W-20261210-0931 — 16 → 255(IR 의 IR_MAXFIELDS 와 같다). 세 목록은 선언마다 칸 수만큼 잡는다(low_typecheck 끝에서 푼다).
#define TC_MAXF 255
typedef struct {
    proven_u8str_view_t name;
    proven_u8str_view_t *fname;
    ty_t               *fty;
    // ★ 필드 선언 원문 — 타입 **낱말들**을 다시 읽으려고 든다(재귀 검사, 아래 pass 0b).
    //   `fty` 는 이미 해석된 타입이라 *"어느 struct 를 가리키는가"* 를 되물을 수 없다.
    const low_cst_t   **fform;
    proven_size_t       nf;
    proven_u8str_view_t mod;   // ★ RFC-0148 S4 — 선언한 모듈. 같은 이름의 구조체가 여러 모듈에 선다(`file.handle` · `pool.handle`)
} tc_struct_t;

typedef struct {
    tc_sig_t       *sigs;             // ★ W-20261209-1712 — fn/proc 폼의 수만큼(low_typecheck 첫머리에서 센다)
    proven_size_t   nsigs, sigcap;
    low_nidx_t      sigix;            // ★ W-20261209-1712 — 이름 → 서명 번호들(sig_find 가 N² 로 훑지 않게)
    low_nidx_t      formix;           // ★ W-20261209-1712 — 폼의 주소 → 서명 번호(tc_brand_walk 가 폼마다 서명 표를 훑지 않게)
    bool            cycle_overflow;   // ★ 순환 탐지 스택이 넘쳤다 — 그러면 판정을 안 낸다
    tc_struct_t    *strs;             // ★ W-20261209-2214 — 구조체 폼의 수만큼(pass 0 앞에서 센다)
    proven_size_t   nstrs, strs_cap;
    low_nidx_t      strix;            //   이름 → 구조체 번호들
    // ★ 선언된 타입 이름들 — `type N is …` · `struct N` · `enum N`.
    //   이것이 없어서 **존재하지 않는 타입을 써도 통과했다.**
    //   (SPEC-MVP §8 예제 B 가 실제로 graph·node_id·bytes 를 선언 없이 썼다.)
    proven_u8str_view_t *tnames;      // ★ W-20261209-2214 — 자란다 · 이름 색인
    proven_size_t   ntnames, tnames_cap;
    low_nidx_t      tnix;
    proven_array_t *diags;   // → out.diags (so pushes reach the returned array)
    bool           *ok;
    // ★★★★ **묻기만 하고 고발하지는 않는 추론** (RFC-0092, 2026-08-10).
    //   조건 자리(`if`/`guard`/`while`)의 타입을 알려고 `tc_infer_run` 을 불렀더니,
    //   그것이 **부수로 다른 진단까지 냈다** — 조건식은 그전까지 **한 번도 타입검사를
    //   받은 적이 없어서**, 갑자기 검사되자 잠자던 불평이 셋 튀어나왔다
    //   (`mvp.low` 의 `lt i (len xs)` 가 usize 대 u64 로 E-TYPE-NOMINAL).
    //   내 관심은 **"조건이 수인가"** 하나인데 검사 범위를 조용히 넓힌 것이다.
    //   ⇒ 추론하는 동안은 **입을 막고**, 내가 낼 진단만 낸다. 조건식 전반의 타입검사는
    //     그 자체로 별개 결정이고, 하려면 저장소 영향을 재고 따로 해야 한다.
    int             quiet;
    proven_u8str_view_t curmod;   // ★ 지금 검사 중인 op 이 속한 모듈(RFC-0075 S2)
    const low_cst_t    *curform;  // ★ 2026-09-14 — 지금 검사 중인 폼(진단에 그 파일을 싣는다)
} tc_ctx_t;

static inline bool veq(proven_u8str_view_t v, const char *s) { return proven_u8str_view_eq(v, proven_u8str_view_from_cstr(s)); }
static inline ty_t tk(tk_t k) { return (ty_t){ .k = k }; }
static inline ty_t tk_int(proven_u8 bits, bool sign) { return (ty_t){ .k = TK_INT, .bits = bits, .sign = sign }; }
static inline const low_cst_t *tc_view_root(const low_cst_t *r) {
    for (int hops = 0; r && hops < 64; hops++) {
        while (r && r->kind == LOW_CST_GROUP && r->nkids == 1) r = r->kids[0];
        if (!r || r->kind != LOW_CST_FORM || r->nkids < 3 || r->kids[0]->kind != LOW_CST_ATOM) break;
        if (veq(r->kids[0]->tok.lex, "subslice")) r = r->kids[1];
        else if (veq(r->kids[0]->tok.lex, "view_array")) r = r->kids[2];
        else break;
    }
    return r;
}

int64_t tc_x_first(const low_nidx_t *ix, const void *base, size_t stride, size_t off, proven_size_t n, proven_u8str_view_t v);
int64_t tc_x_next(const low_nidx_t *ix, const void *base, size_t stride, size_t off, proven_size_t n, int64_t i, proven_u8str_view_t v);
#define TCX_FIRST(ix, arr, n, fld, v)     tc_x_first(&(ix), (arr), sizeof *(arr), offsetof(typeof(*(arr)), fld), (n), (v))
#define TCX_NEXT(ix, arr, n, fld, i, v)   tc_x_next(&(ix), (arr), sizeof *(arr), offsetof(typeof(*(arr)), fld), (n), (i), (v))
#define TCX_EACH(j, ix, arr, n, fld, v)   for (int64_t j = TCX_FIRST(ix, arr, n, fld, v); j >= 0; j = TCX_NEXT(ix, arr, n, fld, j, v))
#define TCX_FIRSTV(ix, arr, n, v)         tc_x_first(&(ix), (arr), sizeof *(arr), 0, (n), (v))
#define TCX_PUT(ix, i, v)                 ((void)low_nidx_add(&(ix), (v), (uint32_t)(i)))

typedef struct { proven_u8str_view_t name, target, direct; proven_u32 nominal; bool isstruct; } tc_nts_t;   // target = 끝까지 푼 핵 · direct = 선언에 적힌 낱말
typedef enum { TC_OK, TC_KIND, TC_WIDTH, TC_SIGN, TC_NOMINAL, TC_RANGE, TC_LANES,
               TC_INSTANCE, TC_STRUCT, TC_WRAP, TC_PAYLOAD, TC_UNKNOWN, TC_W128, TC_LITRANGE, TC_ELEM } tc_reason_t;   // TC_WRAP: option ↔ result   // TC_STRUCT: 서로 다른 명명 타입(X-0010)   // ★ TC_INSTANCE: 같은 틀의 **다른 인스턴스**(X-0009)
typedef struct { proven_u8str_view_t en, vn; ty_t *pt; proven_u8 np; } tc_variant_t;
typedef struct { proven_size_t vi; proven_u8str_view_t fname; proven_u8 idx; } tc_varf_t;   // vi = g_var 의 번호(표가 옮겨 가도 맞다)
typedef struct { proven_u8str_view_t name, mod; ty_t ty;   // 모듈 맨 위의 `let` · `var` — 몸에서 이름으로 읽힌다
                 bool known, uns; proven_i64 v; low_cst_t *const *vk; proven_size_t vn; } tc_mconst_t;   // known: 번역 시점 값(RFC-0154 §8-19 (나))
typedef struct { const tc_var_t *env; proven_size_t nenv; proven_u8str_view_t curmod; } tc_ctfe_ud_t;
typedef struct { proven_u8str_view_t name; bool isbool; } tc_opt_t;
typedef struct {
    proven_u8str_view_t actor, mod, proc;
    ty_t                params[TC_MAXP];
    proven_size_t       nparams;
    ty_t                ret;
} tc_asig_t;

/* Shared globals */
extern tc_nts_t *g_nts;
extern proven_size_t g_nts_cap, g_nnts;
extern low_nidx_t g_ntsix;
extern tc_variant_t *g_var;
extern proven_size_t g_var_cap, g_nvar;
extern tc_varf_t *g_varf;
extern proven_size_t g_varf_cap, g_nvarf;
extern low_nidx_t g_varfix;
extern tc_mconst_t *g_mc;
extern proven_size_t g_mc_cap, g_nmc;
extern low_nidx_t g_mcix;
extern tc_opt_t *g_tc_opt;
extern proven_size_t g_tc_opt_cap, g_tc_nopt;
extern bool g_cmp_eq, g_cmp_ctx;
extern tc_asig_t *g_asig;
extern proven_size_t g_nasig, g_asigcap;

/* low_typecheck.c */
ty_t ty_of_word(proven_u8str_view_t v);
ty_t tc_word_ty(proven_u8str_view_t w);   // 별칭을 풀어 수 · 참거짓을 읽는다
ty_t tc_elem_int(proven_u8 bits, bool sign);
bool tc_int_lit(proven_u8str_view_t v, proven_i64 *out);
proven_u8 tc_row_depth(const low_cst_t *rt, proven_u8str_view_t *leaf);
proven_u32 tc_row_shape(const low_cst_t *rt);
ty_t ty_of_number(proven_u8str_view_t v);
bool tc_lit_fits(ty_t lit, ty_t decl);
proven_u8str_view_t tc_canon_name(proven_u8str_view_t v);
tc_reason_t tc_compat(ty_t decl, ty_t actual);
bool tc_is_enum_name(proven_u8str_view_t v);
bool tc_is_tc(ty_t t);
void tc_emit(tc_ctx_t *c, const char *code, const char *msg, proven_u32 line);
void tc_emitf_(tc_ctx_t *c, const char *code, proven_u32 line, const char *fmt, const proven_arg_t *args, proven_size_t nargs);
#define tc_emitf(c, code, line, fmt, ...) tc_emitf_(c, code, line, fmt, LOW_FMT_ARGS(__VA_ARGS__))
bool tc_param_cap_kind(const low_cst_t *def, proven_u8str_view_t name, proven_u8str_view_t *kind);
void tc_flag(tc_ctx_t *c, tc_reason_t r, const char *code, const char *msg, proven_u32 line);
const tc_sig_t *tc_sig_find(tc_ctx_t *c, proven_u8str_view_t name);
bool tc_enum_has_payload(proven_u8str_view_t en);
const tc_variant_t *tc_variant_find(proven_u8str_view_t en, proven_u8str_view_t vn);
const tc_sig_t *tc_sig_find_at(tc_ctx_t *c, const low_cst_t *at);
ty_t tc_env_find(const tc_var_t *env, proven_size_t n, proven_u8str_view_t name, bool *found);
bool tc_nz_given(const low_cst_t *dv, ty_t t);
void tc_wrap_payload(ty_t *w, ty_t pv);
bool tc_enum_as_num(tc_ctx_t *c, ty_t t, const char *code, proven_u32 line);
ty_t tc_binop(tc_ctx_t *c, ty_t a, ty_t b, bool is_cmp, proven_u32 line);
void tc_logic_operand(tc_ctx_t *c, ty_t o, proven_u32 line);
ty_t tc_slice_of_elem(ty_t e);
void tc_view_operand(tc_ctx_t *c, ty_t sx, ty_t e, proven_u8str_view_t ename, proven_u32 line);
ty_t tc_infer_expr(tc_ctx_t *c, low_cst_t *const *k, proven_size_t n, const tc_var_t *env, proven_size_t nenv);
void tc_cast_enum_note(const void *nd, proven_u8str_view_t en);
void tc_unk_mark(const low_cst_t *nd);
void tc_push_ctx(low_cst_t *const *k, proven_size_t start, proven_size_t n, ty_t decl, ty_t actual);
bool tc_slice_ro(tc_ctx_t *c, const low_cst_t *place, const tc_var_t *env, proven_size_t nenv);
ty_t tc_infer(tc_ctx_t *c, const low_cst_t *nd, const tc_var_t *env, proven_size_t nenv);
const tc_struct_t *tc_struct_find(tc_ctx_t *c, proven_u8str_view_t name);
bool tc_ctfe_find(const low_ctfe_names_t *nm, proven_u8str_view_t name, proven_i64 *out, bool *uns);

static inline bool lit_fits(ty_t lit, ty_t decl) { return tc_lit_fits(lit, decl); }
static inline tc_reason_t compat(ty_t decl, ty_t actual) { return tc_compat(decl, actual); }
static inline const tc_sig_t *sig_find(tc_ctx_t *c, proven_u8str_view_t name) { return tc_sig_find(c, name); }
static inline const tc_variant_t *variant_find(proven_u8str_view_t en, proven_u8str_view_t vn) { return tc_variant_find(en, vn); }
static inline const tc_sig_t *sig_find_at(tc_ctx_t *c, const low_cst_t *at) { return tc_sig_find_at(c, at); }
static inline ty_t env_find(const tc_var_t *env, proven_size_t n, proven_u8str_view_t name, bool *found) { return tc_env_find(env, n, name, found); }
static inline const tc_struct_t *struct_find(tc_ctx_t *c, proven_u8str_view_t name) { return tc_struct_find(c, name); }

/* low_typecheck_infer.c */
proven_u8str_view_t tc_base_name(proven_u8str_view_t v, proven_u8str_view_t *pre);
ty_t tc_payload_of(ty_t w);
ty_t tc_infer_run(tc_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n, const tc_var_t *env, proven_size_t nenv);
ty_t tc_infer_impl(tc_ctx_t *c, const low_cst_t *nd, const tc_var_t *env, proven_size_t nenv);

#endif /* LOW_TYPECHECK_PRIV_H */
