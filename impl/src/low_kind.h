// low_kind.h — 종류 실행(스택 IR 위의 종류 추론)과 빠른 길 자격 판정의 머리글.
//
// ★ B1 (뒤끝 분리 계획 §6.4 «B1 — 종류 실행 떼기» · 2026-12-08 · W-20261208-1335).
//   B1-2: `kstack_t` · `cbe_kind_run` · `cbe_kind_ok` · 자격 판정(`cbe_fast_word` · `cbe_rec_*` · `cbe_view_*`)과
//   그것들이 부르는 도우미를 `low_cbe.c` 에서 `low_kind.c` 로 **글자 그대로** 옮겼다. 몸은 한 글자도 바꾸지 않았고,
//   서명 앞의 `static` · `inline` 만 뺐다(다른 번역 단위에서 부르려고). 방출물은 바이트 단위로 같다(`check-emit-identical.py`).
//   두 파일이 함께 쓰는 전역은 아직 낱낱이 `extern` 이다 — `low_kind_ctx` 하나로 묶는 것은 다음 걸음이다.
// ★ B1-1: 아래 `low_kind_ins` · `low_kind_slot` · `low_kind_def` 는 **자료의 꼴**이다(RFC-0002 §6.4 «자료의 꼴» 그대로).
//   아직 만드는 이가 없다 — B1-3 이 종류 실행의 결과를 이 꼴로 내고, 방출기의 제 `ks` 와 모든 명령에서 맞댄다.
//   B1-6 의 `--emit-kinds` 가 이것을 글로 내고 새 뒤끝이 읽는다(그래서 두 쪽의 접점이다 — 바꿀 때는 그쪽에 알린다).
#ifndef LOW_KIND_H
#define LOW_KIND_H

#include <stdbool.h>
#include <stdint.h>
#include "low_ir.h"
#include "low_out.h"

// ★ W-20261210-0931 (O8) — 종류는 32 비트다(아래 kstack_t 의 주석).
typedef uint32_t kind_t;
#define K_NONE 0xffffffffu   // «아직 모른다» — 어느 갈래에도 들지 않는 값(전엔 바이트의 0xff)

// ── B1-1 자료의 꼴(만드는 이 없음 — B1-3 에서) ───────────────────────────────────────
typedef struct {            // 명령 하나의 앞에서의 스택 — 위에서 몇 칸까지
    uint32_t stack_at;      // 칸 풀의 시작
    uint16_t depth;
    bool     reachable;
} low_kind_ins;
typedef struct {            // 칸 하나
    kind_t   k;             // 종류의 바탕: K_INT … K_W128(0–14) 또는 K_REC · K_VIEW · K_SVIEW(구조체 번호는 sidx 로 뗐다)
    uint32_t ebytes;        // kstack_t.ve — 원소 폭, 또는 option 이 싼 구조체 번호+1 (★ W-20261210-2240 — uint8 → uint32)
    uint8_t  lanes, flt, sgn;   // kstack_t.vn · .fl 의 CBE_FL_FLT 비트 · CBE_FL_SGN 비트
    uint8_t  marks;         // ★ B1-3 에서 더한 칸 — kstack_t.fl 의 나머지 비트(CBE_FL_NOID · K_ROWS 의 CBE_FL_RSUB 등)
    int32_t  sidx;          // 구조체 번호(REC · VIEW · SVIEW) — 없으면 -1 (★ W-20261209-2214 — int16 → int32)
    int16_t  from_local;    // 이 레코드가 실려 온 지역(kstack_t.o, 없으면 -1) — 태그 길의 레코드는 참조라 쓰기가 원래 지역에 보여야 한다
} low_kind_slot;
//   ★ 칸의 수가 무엇을 뜻하는지는 종류마다 다르다(B1-3 에서 잰 것): K_OPT 에서 ebytes 는 싼 레코드의 sidx+1 이고,
//     K_OPTSL 에서 lanes 는 슬라이스의 원소 폭이다. kstack_t 와 이 꼴은 서로 **잃는 것 없이** 바뀐다(low_kind_slot_from · _to).
typedef struct {            // op 하나
    bool lowered; const char *why; uint32_t why_at;
    low_kind_slot ret; low_kind_slot *locals; low_kind_ins *ins;
    low_kind_slot *stack; uint32_t nstack;   // ★ B1-3 에서 더한 칸 — ins[].stack_at 이 가리키는 칸 풀
    bool needs_depth, may_upanic, mut_params_escape;
} low_kind_def;

// ── 종류 실행의 상수와 자리표 — low_cbe.c 에서 글자 그대로 옮겼다 ──────────────────────
// ── **슬롯의 종류를 IR 위에서 추론한다** ────────────────────────────────────────
//   IR 은 스택 머신이고 낱말마다 arity 가 정해져 있다 ⇒ **정적으로 시뮬레이션**하면
//   각 슬롯이 정수인지 바이트 슬라이스인지 알 수 있다. 모르면 **빠른 경로를 안 쓴다.**
//   (★ 조용히 틀린 표현으로 내리느니 **안 내리는 게 낫다** — 나무를 세울 때와 같은 규율.)
#define K_INT 0
#define K_SL  1
#define K_BAD 2
#define K_OPT 3          /* option·result — (태그, 값) 쌍 */
#define K_FLT 4          /* f64 — double. 태그도 박스도 없다. */
// ★★★★ **바이트 슬라이스를 감싼 option** (RFC-0112 §8-11 · WO-0222). `alloc_bytes` 의 답과 얼로케이터 `reserve` 의
//   반환이 이 모양이다. 태그 경로에서는 `some` 이 **박스 풀 칸**을 먹고, 그 칸 때문에 루프 뒷분기마다 풀 GC 가 돌았다
//   (실측: 할당 한 번 ≈37–247 ns 중 GC 가 절반). 값은 `lw_r` 의 `.s` 칸 하나에 담긴다 — `try_view` 가 이미 쓰는 칸이다.
//   ★ WO-0158 이 닫은 관문(슬라이스 칸을 든 **레코드**를 감싼 option)과는 다른 길이다: 여기엔 평행 칸이 없다.
//   ★ 이 종류는 option **파라미터·인자로 건너가지 않는다**(K_OPT 와 다른 종류라 인자 대조가 거절한다) — 받는 쪽이
//     안쪽 종류를 모르기 때문이다. 반환과 지역만 나른다.
#define K_OPTSL 10
// ★★ **줄의 배열** (2026-10-31 · W-20261031-1421 · 소유자 «다른 것들 다 진행») — `slice (array M T)`: 바이트 위의 줄 보기.
//   ss[] 에 (포인터, **줄 수**)로 살고, 슬롯의 ve = 줄 안 원소 폭 · vn = 줄 하나의 바이트(≤ 255) · fl = 원소 표식이다. `index` 는 그 줄을 보는
//   보통 슬라이스(K_SL)를 낸다. ★ 2026-11-02 (W-20261102-0024 O4) — 세 겹 이상: 줄이 다시 줄의 나열이면(IR 의 줄 꼴 표 `rowsh_*`) 그 표의 칸을
//   fl 의 위 비트에 싣는다(`CBE_FL_RSUB` · 칸 ≤ 63). `index` 는 그 칸의 아래 줄의 나열(K_ROWS)을 낸다. **종류를 따로 둔 까닭**: 슬라이스(K_SL)에 표식만
//   달면 그 표식을 모르는 자리(색인 · 쓰기 · 해시 · 부름 인자)가 줄을 바이트로 읽는다. 따로 두면 모르는 자리는 스스로 거절한다.
#define K_ROWS 11
#define CBE_FL_MARK 3                               // fl 의 아래 두 비트 = 원소 표식(CBE_FL_FLT · CBE_FL_SGN)
#define CBE_FL_RSUB(f) ((unsigned)(f) >> 2)          // K_ROWS 의 fl 위 비트 = 아래 줄 꼴의 칸(0 = 줄 안이 수)
/* ★ 2026-10-31 (W-20261031-2053) — **option · result 안의 option · result**(`result (option usize) e` — 파일 읽기의 모양).
   (바깥 태그, 안 태그 `t2`, 수) 셋이다. 안이 수를 싼 것일 때만(ve 0 · fl 0). 둘이 같은 칸 `lw_r` 에 산다. */
#define K_OPT2 12
/* ★★ 2026-11-01 (W-20261101-1150) — **액터를 가리키는 값**(컨테이너가 든 할당기 칸을 읽은 것). 슬라이스 스택 `ss[]` · 지역 `sloc[]` 에
   lw_sl 하나로 산다(lw_aref_in — 태그 쪽 레코드의 자리). ve = 그 액터 상태 구조체의 sidx + 1. */
#define K_AREF 13
// ★★ W-20261105-2304 (소유자 «128비트도 하기») — **128 비트 정수도 빠른 경로의 값이다.** 칸은 `lw_u128` 하나(`lw_hs` 스택 · `lw_hloc` 지역).
//   부름을 건널 때는 정수 칸 둘(아래 64 · 위 64 비트 — `ai` / `ci`)로, 돌려줄 때는 `lw_r` 의 바이트 칸(`r_.r`, tag 11)으로 간다.
//   셈의 규칙은 프렐류드의 한 몸(`lw_wc_*`)이다 — 태그 경로의 `lw_w_*` 도 그것을 부른다.
#define K_W128 14
// ★★★ **비트셋은 64비트 마스크다 — 박스가 아니다.**
//   태그 경로는 그것을 **8칸짜리 풀**에 넣는다 ⇒ **루프에서 아홉 번째를 만들면 죽는다**
//   (레코드가 64칸에서 죽던 것과 **같은 병**). 마스크는 그냥 `long long` 이다.
//   ★ 그리고 `add b k` 는 **b 를 바꾼다**(비트를 세우고 0 을 돌려준다) — 참조 의미다.
//     그래서 **출신 지역**을 알아야 한다. 모르면 안 내린다(레코드와 같은 규율).
#define K_BSET 5
// ★★★ **스택 컨테이너도 값이다** — 배열 하나와 길이 하나다.
//   태그 경로는 그것을 **8칸짜리 풀**에 넣는다(용량 128). 레코드·비트셋과 **같은 병**이다.
//   `push`/`pop` 은 **박스를 바꾼다** ⇒ **집(홈 지역)** 을 알아야 한다. 모르면 안 내린다.
#define K_STK 6
// ★★★ **참조는 프레임의 지역을 가리킨다** — 그리고 그 지역이 **누구인지 컴파일 시점에 안다.**
//   그러면 포인터가 **필요 없다**: `deref r` 은 그냥 `loc[대상]` 이다.
//   (프레임 밖으로 나가면 이야기가 다르다 — 호출로 넘기면 **안 내린다.**)
#define K_REF 7
// ★★★ **벡터는 레인의 배열이다** — 그리고 그것이 **여섯 번째 유한 풀**이었다(lw_vecs[32]).
//   마스크는 **비트마스크**다. 레인 수·원소 폭은 **컴파일 시점에 안다**(meta 가 싣는다).
//   ★ 부동 레인은 아직 안 내린다 — 모르면 안 내린다.
#define K_VEC 8
// ★★★ **구조체 슬라이스** (`slice pt`) — 바이트 위의 **구조체 배열 뷰**. 시스템 코드의 기본 모양.
//   sidx 를 **종류에 담는다**(128 + sidx) — 스트라이드는 레이아웃(`total`)에서 계산한다.
//   ss[] 에 (포인터, **원소 수**) 로 산다. `index` 는 `total` 스트라이드로 **구조체 뷰**를 낸다.
#define K_SVIEW (2 << 17)   /* ★ O8 2단계 — 갈래 바탕을 떼어 놓았다(전엔 128) · ★ W-20261210-2240 — 번호 65535 까지 들게 2 << 17 */
#define K_MASK 9
#define K_STK_CAP 128
// ★★★ **구조체는 값이다 — 박스가 아니다.**
//   태그 경로에서 `make` 는 **64개짜리 고정 박스 풀**에서 할당하고(루프에서 구조체를 만들면
//   **고갈된다**), `field` 는 **런타임 `strcmp` 루프**로 필드를 찾는다. 필드 접근이 **문자열
//   비교**다. 우리는 그 이름을 **컴파일 시점에 안다.**
//   ⇒ 레코드 값 = **필드가 곧 슬롯**인 작은 배열. 이름은 방출 때 **슬롯 번호로 사라진다.**
#define K_REC 16          /* K_REC  + <구조체 인덱스> — `make` 로 만든 **값** */
#define K_VIEW (1 << 17)  /* K_VIEW + <구조체 인덱스> — 바이트 위의 **무복사 뷰** (★ O8 2단계 — 전엔 64 · ★ W-20261210-2240 — 1 << 17: K_REC + 65535 가 겹치지 않게) */
/* ★★★★ **상한은 이제 "칸에 들어가는가" 다** (RFC-0039 §9-5, 2026-08-03).
 *   그전에는 레코드가 `long long [8]` 슬롯이라 **필드 8개**가 상한이었다 — 그런데 IR 은 16 을
 *   허용했고(`IR_MAKE_MAXF`), 이 매크로의 옛 주석은 **둘이 같다고 적어 두었다**(안 같았다).
 *   바이트로 합친 지금은 슬롯이 없다: 상한은 **바이트 폭**(칸 64)과 IR 의 필드 수뿐이다.
 *   ☞ 뷰에는 처음부터 이 상한이 없었다(오프셋으로 읽으니까) — 레코드가 그 자유를 얻었다. */
/* ★ W-20261210-0931 — IR 의 칸 한도는 255(IR_MAXFIELDS)로 올랐고, 빠른 틀의 레코드 칸은 16 그대로 둔다(`rsl[파라미터 * K_REC_MAX + 칸]` ·
 *   `rsb[16]` 이 이 수로 잡힌다). 칸이 16 개를 넘는 구조체는 태그 길로 간다 — `--why-slow` 가 «more fields than the fast frame carries». */
#define K_REC_MAX  16
#define K_REC_BYTES 64

// ★ 슬롯의 **출신**도 따라간다: 이 레코드가 어느 **지역**에서 실려 왔는가.
//   태그 경로의 레코드는 **박스(참조)** 다 — `set (field q x) v .` 가 지역 `q` 에 **보인다**.
//   값 복사본에 쓰면 그 쓰기가 **사라진다**(그리고 차등 스윕이 그것을 즉시 고발했다).
//   ⇒ 출신 지역을 알면 **거기에 직접 쓴다**. 모르면 **안 내린다.**
// ★★★ **원소 폭은 슬롯의 성질이지 def 의 성질이 아니었다.**
//   `view_array u32 b` 는 **바이트 슬라이스를 u32 배열로** 본다 — 한 op 안에서 폭이 **둘**이다.
//   def 하나에 폭 하나를 강요했더니 그런 op 이 **통째로** 느린 경로에 남았다(SIMD 가 다 그렇다).
//   ⇒ `ve[]` 가 **슬롯의 원소 폭**을 든다(벡터의 레인 폭도 같은 자리다).
// ★ W-20261210-0931 (O8) — 종류는 바이트가 아니다: 구조체 번호를 싣는 갈래(K_REC · K_VIEW · K_SVIEW)가 번호 48 에서 막혔다.
//   kind_t 는 32 비트다. 종류를 바이트에 담는 자리(옛 unsigned char)는 이 꼴로 옮긴다 — 담는 자리가 하나라도 남으면 넓힌 번호가 잘린다.
// ★ W-20261210-2240 — 번호+1 을 싣는 칸(ve · lez · retopt · retnode · retve)도 32 비트다(kx_t). 바이트이던 동안 번호 253 이 끝이었다.
typedef uint32_t kx_t;
typedef struct { kind_t k[64]; signed char o[64];
                 unsigned char vn[64]; kx_t ve[64];   // 벡터: 레인 수 · 원소 폭 / 슬라이스: 원소 폭 / option · 액터 칸: 구조체 번호+1
                 unsigned char fl[64];           // ★ 부동 원소/레인 표식(슬라이스·벡터가 f32/f64 인가)
                 int n; bool set; } kstack_t;

// ★★★ **빠른 경로의 «크기» 한도는 판단이 아니라 이 배열들의 크기였다** (X-0028 · WO-0205, 2026-09-12).
//   전에는 `nlocals <= 32 && ncode < 4096` 이 빠른 프레임의 입장 조건에 **섞여** 있었다. 그런데
//   그 수들은 «이 op 은 자연 C 로 못 낸다» 는 말이 아니라 **여기 잡아 둔 배열이 그만큼**이라는
//   말이었다(`lk/slot/rmap/…[32]` · `kstack_t at[4096]`). 소유자가 물었다: *"단지 파라미터 갯수가
//   많다는 이유로 태그 경로로 가야 되는 이유가 있나."* — 없다.
//   ⇒ 배열을 **필요한 만큼 잡는다.** 그러면 빠른/태그 판정에 남는 기준은 하나다:
//     *모든 값의 종류를 방출 시점에 못 박을 수 있는가.*
//   ☞ 새 상수를 만들지 않는다 — 상수를 만들면 그것이 다음 번의 «낡은 한 곳» 이 된다(교훈 7).
//   ★ 한 번 잡으면 컴파일이 끝날 때까지 **다시 쓴다**(줄이지 않는다). 컴파일러의 수명이
//     한 번의 실행이므로 이것이 arena 와 같은 값을 한다.
typedef struct { kind_t *lk, *slot; kx_t *lez; unsigned char *rmap, *lln, *lfl; int *smap; proven_size_t cap; } cbe_lbuf_t;   // ★ O8 — lk · slot(종류)은 제 할당(바이트 버퍼와 나눠 쓰지 않는다)

// ── 종류 실행이 쓰는 표식 · 한도 — low_cbe.c 의 여러 자리에서 글자 그대로 옮겼다 ──
// ★ 슬롯의 `fl` 값 — 0 = 무부호 정수 원소 · 1 = 부동 원소 · 2 = 부호 있는 정수 원소(8 바이트 미만, 읽을 때 부호를 늘린다).
#define CBE_FL_FLT 1
#define CBE_FL_SGN 2
// ★★ 2026-11-03 (W-20261103-1143) — **마디를 가리키는 레코드 칸** `root option (owned node) .`(`tree.head`). 그 마디가 이 유닛에서
//   늘 할당기 바이트 위의 뷰라면(cbe_nodeview) 칸의 값은 주소 하나다 — 빠른 레코드는 그 칸의 바이트 자리(태그 값 칸이라 8 바이트)에
//   주소를 둔다(0 = none, 마디 칸과 같은 모양). 읽으면 option(마디의 뷰), 쓰면 그 주소 · 경계에서 태그 값 option ↔ 주소. 답: 그림자 번호, 아니면 -1.
// ★★ 2026-11-01 (W-20261101-1150) — **소유한 값 구조체 칸**(`a owned h .` — `net.pair` 의 두 끝). VM 은 이 칸에 그 구조체의 박스를 두고
//   `make` 때 베낀다(값이다) — 그 뒤로는 옮길 뿐이다(소유 검사가 옮긴 칸을 다시 못 읽게 한다). 빠른 레코드도 액터 칸처럼 평행 칸에 태그 쪽
//   레코드의 자리를 담는다: 읽으면 그 레코드를 빠른 레코드로 **베껴** 내고(옮겨 내는 것이라 되쓸 것이 없다), `make` 는 빠른 레코드로 태그
//   쪽 레코드를 새로 짓는다(VM 의 베끼기와 같다). 안의 구조체는 수 칸만 가진 것만(그 모양을 지을 `make` 가 이 유닛에 있어야 한다).
// ★ 액터 상태 레코드의 **제 자리**(태그 쪽 레코드)는 평행 칸의 마지막 칸에 산다 — 경계가 들어올 때 채운다. 이 자리가 있어야
//   `make` 가 그 액터를 컨테이너의 칸에 담을 수 있다(`open` 이 받은 할당기를 `vec` 에 넣는다). 갓 띄운 액터(빠른 경로의 `spawn`)는
//   제 자리가 없다 — 그 값은 종류 표식 CBE_FL_NOID 를 달고, 그것을 칸에 담거나 담을 수 있는 op 에 넘기면 거절한다.
#define CBE_AID 15
#define CBE_FL_NOID 0x40
// 코드를 **정적으로 돌려** 슬롯 종류를 정한다. 라벨에서 종류가 안 맞으면 **포기**한다.
// ★ 지역 번호가 빠른 프레임의 32 칸을 넘었다 — **까닭을 말하고** 거절한다 (X-0050, 2026-09-23).
//   전에는 그냥 `false` 였고, `--why-slow` 는 «`store.local` at 238» 이라고만 했다. 그 수는
//   IR 안의 자리이지 까닭이 아니어서, 읽는 사람이 «지역이 너무 많다» 를 스스로 알아내야 했다
//   (실측: `x25519.scalarmult` 이 그래서 태그 경로에 있는 줄 아무도 몰랐다).
// ★ 2026-10-31 (W-20261031-2053) — 32 → 64. 프레임의 칸 배열은 op 마다 필요한 만큼 잡는다(위 cbe_lbuf_ensure · 방출의 loc[n]);
//   남은 한도는 «이미 읽었나» 를 적는 64 비트 표 하나(`loaded_`)와 폭 좁히기 표(`g_fitn[64]`)다 — 둘 다 64 칸이다.
#define CBE_LOCMAX 64
// 바이트 슬라이스인가 — 원소 폭 1(또는 아직 안 적힌 0) · 부동 아님. 호스트 잎은 바이트만 읽고 쓴다.
#define CBE_BYTES(st_, i_) ((st_).k[(i_)] == K_SL && (st_).ve[(i_)] <= 1 && !(st_).fl[(i_)])

// ── 종류 실행과 방출기가 함께 쓰는 상태(B1-2) ─────────────────────────────────────────────
//   전에는 low_cbe.c 의 전역 스무여 개였다(`g_kc.retk` · `g_kc.sub` · …). 이름에서 `g_` 를 떼고 한 구조체에 모았다 —
//   필드의 차례와 주석은 옛 정의의 것 그대로다. 하나뿐인 인스턴스 `g_kc` 는 low_kind.c 에 산다.
typedef struct {
    bool no_elemsl;
    cbe_lbuf_t lb;
    // ★ W-20261209-1712 — op 마다의 칸은 포인터다(전엔 [IR_MAXOPS]). 크기는 g_optab_n · low_optabs_fit 이 맞춘다.
    kind_t *retk;
    kx_t *retopt;   // ★ K_OPT 반환이 **레코드**를 감쌌으면 그 sidx+1 (0=스칼라)
    kx_t ret_optrec;   // cbe_kind_run 이 RET 에서 채운다 → cbe_kind_ok 가 retopt 로
    kx_t *retnode, ret_optnode;
    kx_t *retve; unsigned char *retfl;
    kx_t ret_ve; unsigned char ret_fl; bool ret_veset;
    unsigned char *retrb, ret_rb;   // ★ 2026-11-01 — 줄의 나열을 돌려주면 그 줄 바이트(K_ROWS · 원소 폭은 retve)
    int kj, kw;   // 종류 추론이 **어디서** 멈췄나
    char sub[64];   // …그리고 **왜**
    const low_ir_t *kir;   // ★ O8 — cbe_kind_ok 가 채운다
    bool kind_over;   // ★ W-20261209-2214 — 이 op 의 종류에 실을 구조체 번호가 종류 바이트를 넘었다(kc_sx) — 그러면 빠른 경로를 사양한다
    const low_ir_t *pmut_ir;
    bool pmut_ready;
    bool *pmut;
    // ★ W-20261210-2240 — 액터 표는 유닛의 크기만큼 자란다(전엔 aid_need[64] 와 op 마다 64 비트 하나 — 액터 상태 번호 64 부터 빠른 길을 사양했다).
    //   비트는 구조체 번호가 아니라 **액터 서수**(aord — 액터 상태 구조체만 센 차례)다: 구조체가 65535 개라도 액터가 몇이면 op 마다 낱말 하나.
    bool *aid_need; proven_size_t aid_cap;   // 이 유닛의 어떤 `make` 가 이 액터 상태를 칸에 담는가(구조체 번호 칸 — naid 개)
    int *aord; proven_size_t aord_cap;       // 구조체 번호 → 액터 서수(액터 상태가 아니면 -1)
    proven_size_t naid, aw, aops;            // naid = 구조체 수 · aw = op 하나의 낱말 수 · aops = 표가 잡힌 op 수(cbe_mark_aref 가 채운다)
    unsigned long long *acap; proven_size_t acap_cap;   // op × aw 낱말 — 액터 서수의 비트: 담을 수 있다
    unsigned long long *faloc;
    bool *qthunk;
    bool conc_t0;   // --conc-t0 (low_cbe_set_conc_t0 가 채운다)
    // 명령마다 하나 — 종류 시뮬레이터의 자리표(`at`·`at2` 둘이 각각 쓴다)
    kstack_t *at[2]; proven_size_t atcap[2];
    // ★ B1-3 — 명령마다의 종류(그 명령 **앞**의 스택). snap_on 일 때 cbe_kind_run 이 채운다(LOW_KIND_CHECK 판만).
    kstack_t *snap; bool *snap_live; proven_size_t snapcap; bool snap_on;
} low_kind_ctx;
extern low_kind_ctx g_kc;
// ★★ 2026-12-09 (W-20261209-2214 · 소유자 «구조체 한도도 가변이 되어야») — **종류 바이트는 구조체 번호를 다 못 싣는다.**
//   (그때 — 종류가 바이트이던 동안) 레코드는 K_REC(16)+번호로 48 개 · 뷰는 K_VIEW(64)+번호로 64 개 · 구조체 슬라이스는 K_SVIEW(128)+번호로 128 개 · 칸 수 표식(ve)은
//   번호+1 로 255 개. 구조체 표가 32 칸이던 동안은 넘을 수 없었다. 표가 자라자 49 번째 구조체 레코드가 뷰 종류로 읽힐 수 있다 —
//   조용히 틀린 C 다. ⇒ 번호를 종류에 싣는 자리는 모두 kc_sx 를 거친다: 가장 좁은 범위(48)를 넘으면 이 op 은 빠른 경로를
//   사양하고(태그 경로 — 느리지만 맞다 · `--why-slow` 가 까닭을 말한다) 종류 바이트를 넓히는 일은 다음 작업이다. ☞ 아래 O8 이 넓혔다.
// ★ O8 (W-20261210-0931) — 종류는 32 비트가 되어 번호를 다 싣는다. 이제 끝은 **번호+1 을 싣는 바이트 칸**이다: option 이 싼 레코드 ·
//   뷰, 칸이 가리키는 액터(K_AREF)의 번호+1 을 kstack_t.ve · lez · retopt · retnode 가 바이트로 든다 ⇒ 번호 253 까지(254 부터 사양).
//   그리고 **액터 상태**는 64 미만이다: 액터의 자리표(aid_need[64] · acap/faloc 의 64 비트)가 그 번호를 비트로 든다 — 넘는 번호는
//   그 표의 거절 검사(`< 64 &&`)를 조용히 건너뛰었을 것이다. 그래서 그 둘을 여기서 함께 막는다(`--why-slow` 가 까닭을 말한다).
// ★ W-20261210-2240 (소유자 «빠른길 더 넓히고») — 번호+1 칸도 32 비트(kx_t)가 되었고 갈래 바탕을 1 << 17 간격으로 벌렸다 ⇒ 구조체 번호의
//   끝은 IR 의 끝(IR_MAXSTRUCTS)과 같다. kc_sx 는 그대로 한 길목으로 남는다(음수 · 표 밖 번호를 막는다) — 아래 단언이 구간이 겹치지 않음을 본다.
#define K_SX_FAST (IR_MAXSTRUCTS + 1)
_Static_assert(K_REC + IR_MAXSTRUCTS < K_VIEW && K_VIEW + IR_MAXSTRUCTS < K_SVIEW && (unsigned long long)K_SVIEW + IR_MAXSTRUCTS < K_NONE,
               "struct-number kind classes overlap: widen K_VIEW / K_SVIEW");
_Static_assert((unsigned long long)IR_MAXSTRUCTS + 1 <= UINT32_MAX, "kx_t carries a struct number + 1");
// ★ W-20261210-2240 — 액터 상태의 끝(전엔 K_SX_ACTOR 64)은 없어졌다: 아래 kc_aid · kc_abit 가 자라는 표를 읽는다.
static inline int kc_sx(long sx) {
    if (sx < 0 || sx >= K_SX_FAST) { g_kc.kind_over = true; return 0; }
    return (int)sx;
}
static inline bool kc_aid(long sx) { return sx >= 0 && (proven_size_t)sx < g_kc.naid && g_kc.aid_need[sx]; }
static inline bool kc_abit(const unsigned long long *t, proven_size_t op, long sx) {
    if (!t || op >= g_kc.aops || sx < 0 || (proven_size_t)sx >= g_kc.naid || g_kc.aord[sx] < 0) return false;
    const proven_size_t o_ = (proven_size_t)g_kc.aord[sx];
    return (t[op * g_kc.aw + o_ / 64] >> (o_ % 64)) & 1u;
}
static inline void kc_abit_set(unsigned long long *t, proven_size_t op, long sx) {
    if (!t || op >= g_kc.aops || sx < 0 || (proven_size_t)sx >= g_kc.naid || g_kc.aord[sx] < 0) return;
    const proven_size_t o_ = (proven_size_t)g_kc.aord[sx];
    t[op * g_kc.aw + o_ / 64] |= 1ull << (o_ % 64);
}
//   방출 쪽: 판정에서 통과한 op 이므로 넘을 수 없다 — 넘으면 처리기의 결함이고, 그렇게 말한다.
int kc_sx_emit(long sx);
// ★ W-20261209-1712 — op 마다의 표(g_kc 의 ret*/pmut/acap/faloc/qthunk · low_cbe.c 의 g_* 표) **모두의 칸 수**. 표는 함께 자란다.
//   `i < g_optab_n` 이 옛 `i < IR_MAXOPS` 자리다. low_optabs_fit(n) 이 n 칸 이상으로 늘린다(새 칸은 0 · 못 늘리면 멈춘다).
extern proven_size_t g_optab_n;
void low_optabs_fit(proven_size_t n);          // low_cbe.c — 방출의 입구마다 부른다
void low_kind_optabs_grow(proven_size_t nc);   // low_kind.c — low_optabs_fit 이 부른다(g_kc 와 이 파일의 표)

// ── low_kind.c 의 함수(옮긴 차례대로) ──────────────────────────────────────────────
int cbe_ebits_w(proven_u8 eb);
int cbe_pslice_w(const low_ir_def_t *d, proven_size_t q);
unsigned char cbe_sf_fl(const low_ir_sfield_t *f);
bool cbe_lbuf_ensure(proven_size_t n);
kstack_t *cbe_at_ensure(int which, proven_size_t n);
bool cbe_is_w128(const low_ir_ins_t *in);
bool cbe_out_w128(const low_ir_def_t *d);
bool cbe_pmut_direct(const low_ir_def_t *d);
bool cbe_pmut(const low_ir_def_t *d);
int cbe_rec_slot(const low_ir_t *ir, int sidx, proven_i64 fi);
int cbe_aref_sidx(const low_ir_t *ir, const low_ir_sfield_t *f);
int cbe_f_nopt(const low_ir_t *ir, const low_ir_sfield_t *f);
bool cbe_obox_inner2_ok(const low_ir_t *ir, int sidx);
int cbe_obox_sidx(const low_ir_t *ir, const low_ir_sfield_t *f);
int cbe_obox_sidx1(const low_ir_t *ir, const low_ir_sfield_t *f, bool deep);
bool cbe_struct_same(const low_ir_t *ir, int a, int b);
bool cbe_f_slot(const low_ir_t *ir, const low_ir_sfield_t *f);
bool cbe_f_place(const low_ir_t *ir, const low_ir_sfield_t *f);
int cbe_make_sidx(const low_ir_t *ir, proven_i64 mk);
int cbe_make_for_struct(const low_ir_t *ir, int sidx);
int cbe_penum_mk(const low_ir_t *ir, int sidx, unsigned v);
bool cbe_penum_ok(const low_ir_t *ir, int sidx);
bool cbe_rec_ok_f(const low_ir_t *ir, int sidx, bool allow_flt);
int cbe_canon_src(const low_ir_t *ir, int sx);
bool cbe_rec_ok(const low_ir_t *ir, int sidx);
unsigned cbe_arr_rb(const low_ir_sfield_t *f);
unsigned cbe_arr_rsub(const low_ir_sfield_t *f);
bool cbe_f_arr(const low_ir_sfield_t *f);
unsigned char cbe_arr_fl(const low_ir_sfield_t *f);
kind_t cbe_arr_k(const low_ir_sfield_t *f);
bool cbe_rec_arr_ok(const low_ir_t *ir, int sidx);
bool cbe_rec_slice_ok(const low_ir_t *ir, int sidx);
bool cbe_rec_nested_ok(const low_ir_t *ir, int sidx, int depth);
const char *cbe_rec_why(const low_ir_t *ir, int sidx);
bool cbe_rec_nest_ok(const low_ir_t *ir, int sidx);
bool cbe_view_ok(const low_ir_t *ir, int sidx);
int cbe_nodeview(const low_ir_t *ir, int sidx);
void cbe_nodeview_seed(const low_ir_t *ir, const low_ir_def_t *d, kind_t *lk, kx_t *lez, unsigned char *lfl, proven_size_t n);
int cbe_pnode(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t q);
int cbe_pnodeopt(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t q);
int cbe_view_slot(const low_ir_t *ir, int sidx, proven_i64 fi);
int cbe_slot_by_name(const low_ir_t *ir, int sidx, proven_u8str_view_t nm);
bool cbe_fast_word(const low_ir_ins_t *in);
const char *lw_vmem(unsigned ez);
bool lw_v_ok(unsigned ln, unsigned ez);
bool cbe_def_arrpar(const low_ir_t *ir, const low_ir_def_t *d);
bool cbe_fa_hok(const low_ir_t *ir, proven_size_t c, const bool *sc, char *why, size_t wn);
void cbe_local_kinds(const low_ir_def_t *d, kind_t *lk, proven_size_t n);
bool cbe_locals_over(unsigned idx);
bool cbe_make_zero(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t j, int sx, proven_size_t nf);
bool cbe_abox(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t j, int sx, proven_size_t nf);
bool cbe_struct_has_sl(const low_ir_t *ir, int sx);
const char *cbe_w128_pop(kind_t k);
int cbe_w128_step(kstack_t *st, const low_ir_ins_t *in, low_out_t *out);
bool cbe_kind_run(const low_ir_t *ir, const low_ir_def_t *d, const bool *sc, kstack_t *at, kind_t *lk, kind_t *slot, kind_t *retk, unsigned char *rmap, kx_t *lez, unsigned char *lln, unsigned char *lfl);
bool cbe_kind_ok(const low_ir_t *ir, const low_ir_def_t *d, const bool *sc);
bool cbe_ret_flt(const low_ir_def_t *d);
bool cbe_sty_ok(const low_ir_t *ir, proven_size_t s);
long long cbe_restart_max(const low_ir_t *ir, const low_ir_def_t *h);
bool cbe_may_suspend(const low_ir_t *ir, proven_size_t d, int depth);

// ── B1-3 — 명령마다의 결과 ──────────────────────────────────────────────────────────
bool low_kind_snap_ensure(proven_size_t n);   // snap · snap_live 를 n 칸 이상으로, snap_live 는 거짓으로
void low_kind_slot_from(low_kind_slot *out, const kstack_t *st, int q);   // kstack_t 의 q 번 칸 → 꼴
void low_kind_slot_to(kstack_t *st, int q, const low_kind_slot *in);      // 꼴 → kstack_t 의 q 번 칸
const char *low_kind_cmp(const kstack_t *a, const kstack_t *b, int *q);   // 처음 다른 칸의 이름(같으면 NULL)

// ── B1-6 — `--emit-kinds`: 종류의 자료를 글로 낸다(새 뒤끝과 그 시험이 읽는다) ────────────────
//   꼴(판 1 — 다듬는 중이다, 바꾸면 새 뒤끝 쪽에 알린다):
//     lowent-kinds 1
//     op <번호> <이름> lowered ret=<칸> locals=<칸>,<칸>…        (빠른 길로 내려간 op)
//       i <명령 번호> <낱말> [<칸> <칸> …]                       (그 명령 **앞**의 스택, 바닥 → 꼭대기 · 닿는 명령만)
//     op <번호> <이름> tagged why=<까닭>                         (태그 길에 남은 op)
//     end ops=<op 수> lowered=<수> tagged=<수>
//   <칸> = <종류>[/e<ebytes>][/n<lanes>][/f][/s][/m<marks>][#<sidx>][@<from_local>]
//   <종류> = int sl bad opt flt bset stk ref vec mask optsl rows opt2 aref w128 rec view sview (K_* 와 같은 차례)
void low_kind_dump_begin(low_out_t *out);   // 이 뒤의 방출은 op 마다 한 번 자료를 out 에 낸다
void low_kind_dump_def(const low_ir_t *ir, const low_ir_def_t *d, const kind_t *lk, const kx_t *lez,
                       const unsigned char *lln, const unsigned char *lfl, proven_size_t nloc);
void low_kind_dump_end(const low_ir_t *ir, const char *(*why_of)(proven_size_t));   // 태그 길의 op 과 끝줄
#endif
