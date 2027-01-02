#ifndef LOW_IR_PRIV_H
#define LOW_IR_PRIV_H
/* low_ir_priv.h — `low_ir.c` · `low_vm.c` · `low_iv.c` 가 **나눠 갖는 것만** 적는다
 * (WO-0163 · WO-0164 · X-0011).
 *
 * ★ 공개 표면이 아니다. 밖에서 include 하지 말 것 — 여기 있는 것은 *"한 파일이었을 때
 *   그냥 보이던 것"* 이고, 쪼개면서 **이름을 붙여 준 것**뿐이다.
 *
 * ★★ 쪼개는 선은 줄 수가 아니라 **넘나드는 심볼 수**가 정했다(실측 2026-08-31):
 *       VM       4,101 줄 · 나가는 1 · 들여오는 11   ← 첫 조각(WO-0163)
 *       구간분석  4,809 줄 · 나가는 0 · 들여오는 43   ← 둘째 조각(WO-0164)
 *       하강      6,101 줄 · 나가는 44
 *   ☞ *가르는 선은 크기가 아니라 얼마나 적게 이야기하는가다.*
 *
 * ★★★ **그런데 「적게」의 뜻을 둘째 조각이 정교하게 했다.** 들여오는 43 을 뜯어 보니
 *   두 종류였다:
 *     · **공용 어휘** — `veq` 106 회 · `is_atom` 109 회 · `ir_fail` 24 회 …
 *       어느 조각을 떼든 따라온다. 이것이 길어지는 것은 **선이 나쁜 것이 아니다.**
 *     · **진짜 결합** — op 표(`g_opt`·`g_cfg`) · 계약 진입 · 하강 진입.
 *       **이것이 길어지면 선이 잘못된 것이다.**
 *   그래서 아래를 두 절로 나누어 적는다. 늘리기 전에 어느 절인지부터 묻는다.
 */
#include "low_ir.h"
#include "low_smt.h"   /* ★ smt_emit_query 가 이 타입을 받는다 */

/* ★ 지역 칸 수 — 하강이 세고 VM 이 그만큼 잡는다. **한 수가 두 파일에 걸리는 자리**라
 *   여기에 둔다(양쪽에 따로 적으면 갈린다 — 이 저장소가 여러 번 앓은 병이다). */
#define IR_MAXLOCALS 64



/* ── 나눠 갖는 상한 (WO-0164) — 맥락 구조체의 칸 수를 정한다 ────────────────
 * ★ 이 수들은 `ir_ctx_t` 의 배열 크기라 **타입과 함께 살아야** 한다. */
#define IR_INIT_ALIAS  32   /* ★ W-20261209-2214 — 이제 **처음 크기의 바닥**이다. 모듈 표는 CST 의 꼴 수로 잡는다(low_ir_build_impl) */
#define IR_CTFE_MAXCALL 128      /* 한 단위의 `comptime` 자리 `fn` 부르기 — 넘으면 그 뒤의 자리는 접지 않는다(E-COMPTIME-NONCONST, 까닭을 적는다) */
#define IR_CTFE_STEPS   1000000  /* 그 `fn` 하나를 번역 때 돌리는 VM 걸음 예산(RFC-0015 §6.2 연료) — 넘으면 E-COMPTIME-NONCONST */
#define IR_CTFE_MAXBYTES 65536  /* 번역 때 돈 `fn` 의 배열 답 하나의 바이트 한도(RFC-0015 §6.3 — 읽기 전용 상수 풀에 든다) */
#define IR_CTFE_MAXREL  256    /* 번역 때 돈 `fn` 의 답 하나가 품는 주소 자리(슬라이스 칸)의 수 — RFC-0015 §6.3 */
#define IR_CTFE_ROUNDS  8        /* 미리 짓기의 바퀴 — `fn` 안의 `comptime` 이 다른 `fn` 의 답을 기다리면 다음 바퀴에 풀린다 */
#define IR_MAXCINT   64   /* 한 op 안의 접힌 지역 `let` — 넘으면 그 뒤의 것은 접히지 않는다(`comptime` 이 읽으면 E-COMPTIME-NONCONST) */
#define IR_MAXENUMPF 255   // max payload fields per enum variant (RFC-0080) — ★ W-20261210-0931: 4 → 255(갈래의 칸 수 `enum_np` 가 u8). 칸 표는 단위에 맞춰 잡는다
#define IR_INIT_ENUMV  64   /* ★ 같다 — 갈래 표는 enum 꼴의 갈래 수로 잡는다 */
#define IR_INIT_ERRS   64   /* ★ 처음 크기 — 오류·필드 이름 표는 자란다(ir_room_errs · ir_room_fields) */
#define IR_MAXLOOP   16
#define IR_INIT_MAKES  64   /* ★ 처음 크기 — make 자리 표는 자란다(ir_room_makes) */
/* ★ IR_MAXOPS 는 low_ir.h 로 옮겼다(B1-5, 2026-12-09) — C 뒤끝(low_cbe.c · low_kind.c)이 같은 한 수를 읽는다. */
#define IR_INIT_STRS   256  /* ★ 처음 크기 — 리터럴 표는 자란다(ir_room_strs) */
#define IR_PANIC_NOMSG 256   /* 메시지 없는 `panic` 의 자리표 — 아무도 문자열 번호로 읽지 않는다(VM·C 뒤끝은 고정 문구를 낸다) */
#define IR_STRBUF    (256 * 1024)   // ★ 한 단위의 리터럴 **값** 총량(디코드 후). 넘으면 거절한다.











#define IR_CERT_EXT_MAX 65535
#define IV_MAXFACT 8

#define IR_COND_MAXBRZ 8

#define IR_CTFE_FUEL 4096

#define IR_MAXCOND   32

#define IR_MAXREGION 8

/* ── 나눠 갖는 타입 (WO-0164) ─────────────────────────────────────────────
 * 구간분석(`low_iv.c`)이 맥락과 op 표를 본다. 셋뿐이고, 셋 다 **읽기 위해** 필요하다.
 * ★ `ir_ctx_t` 는 115 줄이지만 구간분석의 `c->` 접근은 **32 회**뿐이다 —
 *   맥락이 크다고 결합이 큰 것은 아니다. */
typedef enum { IR_BM_DEBUG = 0, IR_BM_TEST, IR_BM_RELEASE_SAFE, IR_BM_RELEASE_FAST, IR_BM_AUDIT } ir_bmode_t;

typedef struct {
    proven_u8str_view_t def;      // 어느 op 인가
    proven_u32          pc;       // 그 op 안의 명령 위치
    low_irw_t           w;        // 어떤 옵코드의 검사를 지웠나
    const char         *rule;     // 규칙 id — 검증기가 이것으로 분기한다
    proven_i64          f[6];     // 그 규칙이 **실제로 쓴 수**
    proven_u8           nf;
    // ★★★ **가변 길이 증명서** (후속 M). SMT 규칙의 근거는 *수 여섯 개*로 안 담긴다 —
    //   **계 전체**(제약들의 계수와 상수)와 **Farkas 계수**를 다 실어야 검증기가 곱해 더해
    //   재현할 수 있다. ☞ 안 실으면 그 줄은 *"솔버가 그렇다더라"* 가 되고, 그것이 정확히
    //   이 저장소가 SMT 를 망설였던 이유다(네 번째 권위).
    proven_u16          ext_at, ext_n;      // g_cert_ext 안의 위치·길이
} ir_cert_t;

typedef struct { char name[48], val[48]; } ir_cfg_t;

// `gen` — 정해진 모양이 아니라 보통 식으로 내리는 절(RFC-0187 M2). `ws`·`we` 는 그 식의 낱말 구간.
typedef struct { proven_u8str_view_t name; proven_size_t ws, we; } ir_ewhen_t;   // `errors <name> <조건> .` — 조건은 op 폼의 [ws, we)
typedef struct { low_irw_t w; proven_i64 n; proven_u8str_view_t rhs; bool is_lit; bool gen; proven_size_t ws, we; const low_cst_t *src; } ir_ens_t;   // src = 절이 든 폼(NULL = op 자신 · 아니면 이름 붙인 계약의 절)

typedef struct {
    bool known; proven_u8 bits; bool sign; bool flt;
    bool has_rng; proven_i64 rlo, rhi;   // RFC-0055: 선언된 **범위**(타입이 곧 계약)
} ityp_t;

// ★★★★ `elem` — **슬라이스 원소의 타입** (2026-09-09, REQ-0013).
//   슬라이스 자체는 스칼라가 아니라 `ty` 가 «미상» 이다. 그런데 `index s i` 의 **결과**는
//   스칼라이고, 그 부호를 모르면 순서 비교가 **부호 있는 비교**로 내려간다 —
//   그래서 `lt (index s 0) (index s 1)` 이 u64 의 큰 값을 음수처럼 다뤄
//   **VM 과 네이티브가 사이좋게 틀린 답**을 냈다(둘 다 틀리니 차등 훑기도 못 잡는다).
//   ⇒ 원소의 타입을 따로 들고, `index` 가 그것을 결과로 민다.
typedef struct { proven_u8str_view_t name; ityp_t ty; proven_u8str_view_t tyname; proven_u8 bset_w;
                 proven_u8str_view_t narrowed; ityp_t elem;
                 proven_u8str_view_t cname;   // ★ RFC-0148 S2 — 알맹이 타입 낱말(그릇을 벗긴 것) — 칸을 읽을 때 묶음을 찾는다
                 bool isview;                 // ★ RFC-0150 §8-32 — `view T` · `mut view T` 로 묶은 창(다른 이름에 묶어도 베끼지 않는다)
                 proven_u8str_view_t tymod;   // ★ RFC-0152 (2026-10-24) — 타입 낱말이 가리킨 **모듈**(`bigint64.limb` 의 `bigint64`). 비면 모른다.
                                              //   `method x. op.` 이 `<타입>.<op>` 을 그 모듈에서 찾는다 — 세 모듈이 `limb` 를 두면 이름만으로는 첫 것이다.
                 bool made;                   // `let` 이 묶은 값이 그 자리에서 지은 구조체다 — 그 칸의 범위는 이미 쟀다
                 low_ir_rg_t rg;              // ★ 정본 §6.2.14 (2b) — 이 이름에 담는 값의 범위(`STORE` 가 확인한다)
               } ir_local_t;

typedef struct { proven_size_t *at, n, cap; } ir_patch_t;   // 나중에 목적지를 채울 갈래들
typedef struct {
    ir_patch_t brk;                                        // break → loop end
    ir_patch_t cnt;                                        // continue → cond (while) / step (for)
    proven_size_t rgdepth;                                 // ★ 루프에 들어설 때 열려 있던 영역 수(RFC-0112 D5(5))
    proven_size_t reldepth;                                // ★ 루프에 들어설 때 걸려 있던 돌려주기 수(RFC-0135 S2)
} ir_loop_t;

typedef struct {
    proven_u8           *dropped_out;   // ★ 이 def 에서 모드가 지운 검사 수를 적는 자리
    proven_u64          *mtmp_out;      // ★ 2026-11-04 — 이 def 의 `match` 숨은 지역 비트(low_ir_def_t.mtmp)
    proven_allocator_t   work;
    low_ir_t            *out;
    // module-level knowledge
    proven_u8str_view_t *enumv;                   // all enum variant names (★ W-20261209-2214 — 모듈 표는 이제 cap_* 칸의 힙 배열이다)
    proven_size_t        cap_enumv, cap_let, cap_type;
    proven_size_t        nenumv;
    // ★ 선언된 모듈 이름들 (RFC-0011 한정 정규화) — 타입 자리의 `M.Type` 를 bare `Type` 로 좁힐 때 쓴다.
    //   타입 이름은 빌트인과 안 겹치므로 좁혀도 안전(op 이름은 ir_modqual_tail 로 별도 처리 — get/len 충돌 회피).
    proven_u8str_view_t *modnames;      // ★ W-20261210-0931 — 단위의 `module` 꼴 수만큼(전엔 256 칸)
    proven_size_t        nmodnames, cap_modnames;
    // ★★★ **별칭 → 모듈** (RFC-0060 재개 · 단계 U 슬라이스 ②). `use X from "…" .` 는 이름 X 를
    //   묶고, `use X … as Y .` 는 Y 를 묶는다. 한정 참조 `Y.op` 를 풀려면 **묶인 이름이 어느
    //   모듈인지**를 IR 이 알아야 한다 — 여태 IR 은 `use` 를 아예 안 읽었고, 그래서 한정자를
    //   떼고 맨이름으로 찾았다(한정자가 장식이었다).
    proven_u8str_view_t *usebind;        // 묶인 이름(별칭이 있으면 별칭) — ★ W-20261210-0931 단위의 `use` 꼴 수만큼(전엔 256 칸)
    proven_u8str_view_t *usemod;         // 그 이름이 가리키는 모듈
    proven_size_t        nusebind, cap_use;
    // ★★★ **페이로드 enum(합타입)** (RFC-0080) — 각 변형이 페이로드 필드를 가질 수 있다.
    //   현행 페이로드 없는 enum = 특수형(np==0)이라 뒤로 호환. option/result 를 사용자 선언으로
    //   여는 일반화(§2). 재귀는 간접 강제(owned 또는 인덱스, §4.2) — 직접 자기포함은 무한 크기.
    proven_u8str_view_t *enum_owner;              // 이 변형이 속한 enum 타입 이름
    proven_u8           *enum_np;                 // 페이로드 필드 수 (0 = 페이로드 없음)
    proven_i64          *enum_num;                // ★ 갈래의 번호(정본 §6.2.7 (2c)) — 적지 않으면 앞 + 1, 첫 갈래 1. `cast` 가 읽고 쓴다
    // ★ W-20261210-0931 — 갈래마다 제 칸 수만큼(전엔 [4] 고정이라 다섯째 칸부터 말없이 버렸고, 그 뒤 `case` 가 프로그램을 탓했다).
    //   enum_pname[vi] · enum_pty[vi] 는 납작한 두 표(enum_pfn · enum_pft, 단위의 칸 쌍 수만큼)의 한 구간을 가리킨다.
    proven_u8str_view_t **enum_pname;             // 페이로드 필드 이름
    proven_u8str_view_t **enum_pty;               // 페이로드 필드 타입 이름
    proven_u8str_view_t *enum_pfn, *enum_pft;     // 그 납작한 표
    proven_size_t        cap_enumpf, nenumpf;
    // ★★★ **모듈 수준 `let` = 이름 붙은 상수** (2026-07-14).
    //   명세는 내내 이것을 요구했다(SPEC-002 §276: "읽기전용 지역 상수는 모듈 const").
    //   **그런데 `const` 는 어휘에도 구현에도 없었다.** 그래서 실제 코드가 **같은 숫자를 반복했다**:
    //       errors too_short lt (len data) 4 .     ← 4
    //       guard ge (len data) 4 . else …         ← 4    **같은 사실, 두 번**
    //   새 낱말은 필요 없다 — **`let` 이 이미 "불변" 이다.** 모듈 수준에서 되게 하면 그만이다
    //   (`const` 를 더하면 `let` 의 **동의어**가 된다 — §2.5 위반).
    //   초기값은 **comptime 이어야** 한다 ⇒ 값이 **그 자리에 박힌다**(상수 접기).
    proven_u8str_view_t *mconst;
    proven_i64          *mconstv;
    ityp_t              *mconstt;
    // ★ RFC-0015 §6.3 — 배열 모듈 상수 `let X array N T comptime f … .`: 이름과 그 `comptime` 자리(답의 바이트는 call 표에 있다)
    proven_u8str_view_t *mdata;
    const low_cst_t    **mdatand;
    proven_size_t        nmdata;
    proven_size_t        nmconst;
    proven_u8str_view_t *slice_alias;             // `type N slice/array …`
    // ★ 별칭의 **원소 폭**. 없으면 백엔드가 "모른다" 로 떨어져 **별칭을 쓴 op 은 전부**
    //   느린 경로에 남는다 — 그리고 별칭은 이 언어에서 **권장되는 모양**이다.
    proven_u8          *alias_ebits;
    // `type N bool .` · `type N slice bool .` 의 이름 — 1 = 낱개 · 2 = 그 나열. 프로그램 입구가 0 · 1 을 재려면 알아야 한다.
    proven_u8str_view_t *bool_alias;
    proven_u8          *bool_akind;
    proven_size_t       nbool_alias;
    // ★★ **스칼라 타입 별칭** — 이게 없었다. IR 은 **슬라이스 별칭만** 등록했다.
    //   그래서 `type h u8 .` 뒤의 `input a h .` 는 타입이 **미상**이 됐고, 미상이면 **검사가
    //   하나도 안 붙는다.** 실측: `output u8` 인 op 이 **400 을 반환했다.** 조용히 틀린 답이다.
    //   그리고 `type h range 0 10 .` 은 range 계약이 **증발했다**(직접 쓰면 경계에서 트랩한다).
    proven_u8str_view_t *ty_alias;
    ityp_t              *ty_alias_ty;
    proven_size_t        nty_alias;
    proven_size_t        nalias;
    // ★★★ **생 포인터 newtype 의 이름들** (RFC-0068 S4) — `newtype cstr unsafe_ptr u8` 처럼 선언된
    //   이름. extern 의 `output <이 이름>` 은 C 의 `char*` 를 돌려주므로 프로토타입이 `const char *`
    //   로 나가야 한다(out_ptr). 표현은 ty_alias 로 u64(위)지만, "포인터다" 는 사실은 별도로 든다.
    proven_u8str_view_t *ptr_alias;
    proven_size_t        nptr_alias;
    // ★ level 2 — 지금 낮추는 것이 **actor 핸들러**라면, 상태 필드 이름들이 여기 있다.
    //   상태는 **레코드**다(슬롯 0 = 그 인스턴스). 맨 이름이 상태 필드면 `field self N` 이다.
    //   ⇒ 한 번에 한 메시지만 처리하므로(그것이 actor 모델이다) 이 접근은 **격리**돼 있다.
    //     LowentDRF.v: 소유가 격리되고 이전이 메시지로만 일어나면 **경합이 없다**(Qed).
    //   ★ W-20261210-0931 — 이름을 베낀 16 칸 표(sfield · sfcap)가 아니라 그 상태 구조체를 가리킨다(칸 이름 · 권한 종류 capkind — RFC-0112 D6).
    const low_ir_struct_t *sfst;
    proven_size_t        nsfield;
    // per-def state
    proven_array_t       code;              // of low_ir_ins_t
    proven_array_t       xpairs;            // of low_ir_xpair_t — ★ W-20261104-1345 입구 겹침 검사 짝(ir_excl_entry)
    proven_array_t       xsites;            // of low_ir_xsite_t — ★ 그 부름 자리의 슬라이스 인자(ir_xsite_note)
    // ★ W-20261105-2304 — 칸마다 `let` 별칭(`let X slice u64 subslice pt. 0 16 .`)이 무엇을 가리키는지(xal_ok 의 비트가 선 칸만)
    low_ir_xarg_t        xal[IR_MAXLOCALS];
    proven_u64           mutref;    // B3-2 — `mut_ref` 로 선언한 지역의 비트 (d->mutref_locals)
    proven_u64           isref;     // W-20261227-1943 — 그 자체가 참조인 지역(타입의 맨 앞이 `ref`·`mut_ref`)의 비트
    proven_u64           xal_ok;
    ir_local_t           locals[IR_MAXLOCALS];
    proven_size_t        nlocals;
    ir_loop_t            loops[IR_MAXLOOP];
    proven_size_t        nloops;
    ityp_t               tstk[64];          // 로워링 시점의 타입 그림자 스택
    proven_u8str_view_t  tnam[64];          // ★ RFC-0148 S2 — 그 칸의 **알맹이 타입 낱말**(묶음이면 묶음의 이름) — `field` 가 칸의 타입을 여기서 찾는다
    proven_size_t        tsp;
    bool                 tstk_bad;          // 스택이 어긋나면 추적을 포기한다(보수적)
    proven_u8            vec_lanes, vec_esz;   // comptime vector context (binding type)
    // ★ **비트셋 폭 컨텍스트** — `var c be bitset 8 complement a .` 의 8. 여집합은 폭이 있어야
    //   옳다(bitset 8 의 여집합이 상위 56 비트를 켜면 안 된다). 폭을 **하강 시점에 박아** 두 백엔드가
    //   같은 마스크를 쓰게 한다 — 그러지 않으면 VM(폭을 든다)과 네이티브(폭 없는 워드)가 갈린다.
    proven_u8            bset_w;
    bool                 vec_flt;
    bool                 vec_sign;   // ★ 벡터 레인이 **부호형**인가 (vec iN) — 레인 의미가 달라진다
    bool                 failed;
    // ★ 섬 안인가 — 단항 진단(E-EXPR-UNARY)은 섬에서만 참말이다. 섬 밖의
    //   맨 `- 5` 는 리터럴이 안 붙은 것이지 "섬에 단항이 없다" 가 아니다.
    proven_size_t        island;
    // ★ ensures — 출구 계약. 반환값을 담을 숨은 지역과 술어들.
    ir_ens_t             ens[8];
    bool                 gct;          // 지금 일반 식 계약을 내리는 중(명령에 표시한다)
    proven_u16          *ctcall_out;   // 부름이 든 계약 절의 수(def)
    proven_u8            nens;
    proven_size_t        rg_mref[8]; proven_u8 nrg_mref; bool rg_call;   // `mut_ref` 로 넘긴 `range` 이름 — 부름 뒤에 다시 잰다
    bool                 rg_busy;    // 범위 검사를 내는 중 — 그 안의 `STORE` 는 다시 확인하지 않는다
    proven_size_t        ret_slot;
    // ★ errors … when — 오류를 낼 때 **그 조건이 실제로 참인지** 검사한다.
    //   지금까지 when 조건은 **한 번도 평가되지 않았다** — 본문과 정반대로 적어도 통과했다.
    //   선언은 검사되지 않으면 거짓말이 된다(PRINCIPLES.md §0).
    const low_cst_t     *def_form;                  // 계약 절을 담은 op form
    proven_u32           contract_line;             // ★ 2026-11-13 (RFC-0157 §8-16) — 마지막으로 낮춘 계약 절의 줄(계약 검사 명령의 자리)
    const low_parse_result_t *pr;                   // ★ 단형화 유래(사용 자리)를 읽으려고
    proven_u8str_view_t  def_name;                  // 지금 낮추는 def 이름(인스턴스면 `#` 를 담는다)
    // ★★★★★ 지금 낮추는 def 의 **소유 모듈**. 맨이름 해소가 이것을 먼저 본다 —
    //   같은 모듈의 정의가 있으면 그것이 답이고, 없을 때만 다른 모듈로 넘어간다.
    //   ☞ 없을 때 무슨 일이 났는지: `utf8` 과 `utf16` 이 둘 다 `next` 를 export 하는데
    //     `utf16.count_chars` 가 자기 `next` 를 맨이름으로 부르면 **먼저 선언된 모듈의**
    //     `next` 에 묶였다. **선언 순서가 답을 바꿨다**(실측 106 ↔ 107).
    proven_u8str_view_t  def_owner;
    ir_ewhen_t           *ewhen;      // `errors e <조건> .` 마다 한 칸 — op 하나를 내리는 동안만 산다(ir_op_bodies)
    proven_size_t        newhen;
    bool                 in_tgroup;   // ★★★ task_group 본문 안인가 — `spawn <op>`=태스크(SC1, RFC-0009 D3-b)
    bool                 cur_cancel;  // ★★★ 지금 **취소 스코프** 안인가(cancel_on_error) — 중첩 save/restore 용
    // ★★★★★ **comptime 로 접힌 `let` 정수 바인딩** (2026-08-18, RFC-0040 D5 · RFC-0021).
    //   `vec u32 (native_lanes u32)` 는 됐지만 `let L be native_lanes u32 . … vec u32 L` 은 안 됐다.
    //   그래서 이식 가능한 커널이 폭을 **이름 하나로** 못 적고 같은 식을 자리마다 되풀이했다
    //   (D5 가 약속한 것이 정확히 그 반대다).
    //   ★ **`let` 만** 담는다 — `var` 는 나중에 `set` 으로 바뀔 수 있고, 그러면 타입 자리에
    //     실린 상수가 낡는다. 불변인 것만 타입이 될 수 있다.
    struct { proven_u8str_view_t name; proven_i64 val; } cint[IR_MAXCINT];   /* 접힌 지역 let — 16 이었다; RFC-0154 §8-19 (가) 가 리터럴 let 도 담으므로 늘렸다 */
    proven_size_t        ncint;

    // ★ 이전 기간 동안만 켠다(`LOWENT_ALLOW_GLUED_FIELD=1`). 코퍼스를 다 옮기면 없앤다.
    bool allow_glued_field;
    // ★ 지금 낮추고 있는 form — **수리 id 를 원인별로 고르려고** 든다(2026-08-26).
    //   `in_tgroup`·`cur_cancel` 과 같은 자리다: 문맥은 여기 담는다.
    const low_cst_t     *cur_form;
    // ★ RFC-0132 T2b-2 — 틀 안 나열 자리(§13.2 ⓐ·ⓒ): 이 op 이 지금까지 쓴 틀 바이트, 그리고 «다음 나열은 틀 안에»
    //   (쓸 수 있는 `var` 에 묶거나 `mut` 매개변수로 넘길 때 부르는 쪽이 켠다).
    proven_size_t        lbuf_off;
    bool                 lit_frame;
    bool                 lit_into;   // ★ RFC-0132 §13.7 — 채울 바이트 슬라이스가 이미 스택에 있다(할당자에서 받음)
    // ★ RFC-0132 P1 — `for x mut buf`: 몸 안의 `x` 는 `buf` 의 그 칸이다(읽기 = INDEX, `set x` = ISTORE). 중첩되므로 쌓는다.
    proven_u8str_view_t  mel_name[8];
    proven_size_t        mel_buf[8], mel_idx[8];
    proven_size_t        nmel;
    // ★ RFC-0171 — 지금 내리는 `parallel do` 갈래들이 묶은 지역 칸(뒤 갈래가 앞 갈래의 `let` 을 읽으면 겹친다)
    proven_i64           pd_slot[64];
    proven_size_t        npd_slot;
} ir_ctx_t;

typedef struct {
    char        name[48];
    int         kind;          // 0 = bool · 1 = int · 2 = choice
    proven_i64  val;           // 해결된 값 (bool: 0/1)
    proven_i64  ch[64];
    proven_size_t nch;
    char        dep[48];       // depends <opt> — 그것이 꺼져 있으면 이것도 못 켠다
    bool        has_dep;
    bool        from_cfg;      // ★ 해결본(lowent.config)이 이 값을 **직접 골랐는가**
    proven_u32  line;
} ir_opt_t;

typedef struct { proven_u64 eid, deps; bool truth; proven_size_t ifrom, ito; } iv_fact_t;

typedef struct { proven_i64 lo, hi; proven_u8 wide; } iv_t;

typedef struct {
    iv_t loc[IR_MAXLOCALS];
    proven_i32 lenlt[IR_MAXLOCALS];
    proven_u8  lenstr[IR_MAXLOCALS];   // 1 = k < len(s) · 0 = k ≤ len(s) (약함) — 위 ivs_t 주석 참조

    // ★★★ **`let n be len s` 는 아주 흔한 관용구인데, 그 사실이 저장에서 죽었다** (2026-07-29).
    //   `lenof` 는 **스택 값**의 속성이라 지역에 담는 순간 사라졌고, 그래서 `while lt i n` 이
    //   `i < len(s)` 임을 못 봤다 — 경계 검사 제거(RFC-0055 D5)가 **길이를 직접 쓴 루프에만**
    //   먹었다. 표준적인 코드가 검사를 지고 돌았다는 뜻이다.
    //   ⇒ 지역에도 그 사실을 싣는다: lenofloc[k] = "지역 k 는 len(지역 s) 다".
    //   무효화·병합 규율은 `lenlt` 와 **똑같다**(따로 만들면 갈린다).
    proven_i32 lenofloc[IR_MAXLOCALS];
    // ★ `len(지역 s) ≥ 지역 p · 지역 q` — 진입 requires 에서만 심는다(위 §행우선 참조).
    proven_i32 lenge_p[IR_MAXLOCALS], lenge_q[IR_MAXLOCALS];
    // ★★★★★ **길이끼리의 관계** (2026-09-10, RFC-0111 §8-17 · WO-0194):
    //   `slenle_t[t] = s` 는 «len(s) ≤ len(t)», `slenle_str[t]` 가 1 이면 «<» 다.
    //   ★ 관계를 **긴 쪽(색인 대상)에 건다.** 짧은 쪽에 걸었더니 `requires lt (len b) (len prev)`
    //     와 `requires lt (len b) (len cur)` 가 **서로를 덮어썼다**(슬롯당 관계는 하나다).
    //     쓰는 자리는 언제나 «이 슬라이스를 색인해도 되나» 이므로, 그 슬라이스가 주인이어야 한다.
    //   진입 `requires` 에서만 심는다(`lenge_p` 와 같은 규율) — 본문에서 만들지 않으므로
    //   합류에서 약해질 것이 없고, 슬라이스를 몸통에서 재대입하면 그 자리에서 죽는다.
    //   왜 필요한가: 두 배열을 나란히 쓰는 코드가 `requires le (len b) (len prev)` 라고
    //   적는데, 그 절이 **아무 사실도 안 남겨** 색인 검사가 남았다(RFC-0111 §8-15 는 그래서
    //   크기를 리터럴로 박아야 했다).
    proven_i32 slenle_t[IR_MAXLOCALS]; proven_u8 slenle_str[IR_MAXLOCALS];
    // ★ 나눗셈 출처도 **지역을 타고 흘러야** 한다: 실제 코드는 `let q be div x 6 .` 로 담아
    //   놓고 나중에 쓴다(`bench_lru`). 값에만 실으면 store/load 한 번에 사라진다 —
    //   `lenlt`·`aff_s` 가 이미 같은 이유로 슬롯 배열을 갖는다.
    proven_i32 divofloc_s[IR_MAXLOCALS]; proven_i64 divofloc_c[IR_MAXLOCALS];
    proven_i32 hdiffloc_l[IR_MAXLOCALS], hdiffloc_r[IR_MAXLOCALS]; proven_i64 hdiffloc_c[IR_MAXLOCALS];
    proven_i32 prodloc_l[IR_MAXLOCALS], prodloc_r[IR_MAXLOCALS];
    proven_i32 affloc_s[IR_MAXLOCALS]; proven_i64 affloc_c[IR_MAXLOCALS];   // ★ 이 지역은 `지역 s + c` 다(트랩 덧셈, c ≠ 0) — 아니면 -1 (2026-10-04)   // ★ 이 지역은 `지역 l * 지역 r` 이다(트랩 곱) — 아니면 -1 (2026-10-04)
    iv_t lenv[IR_MAXLOCALS];
    // ★★★ **배열 내용 도메인** (R5 잔여): elemv[k] = 슬라이스 지역 k 의 **모든 원소**가 드는 구간.
    //   `requires elem_lt s N` 이 심고, `index s i` 가 ⊤ 대신 이 구간을 낸다. 슬라이스에 쓰면
    //   (istore) 그 값이 이 구간 안임이 증명 안 되면 ⊤ 로 넓힌다(건전성).
    iv_t elemv[IR_MAXLOCALS];
    // ★★ R5 — **차분 제약(difference constraint)**: `lerel[k] = j` 는 loc[k] ≤ loc[j] 를 뜻한다
    //   (lestr[k] 면 **강한** 부등호 <). 구간 하나로는 절대 표현할 수 없는 사실이다.
    //   이것 하나로 `requires le a b . ⇒ sub b a ≥ 0` 이 증명된다 — 그전엔 런타임 검사가 남았다.
    proven_i32 lerel[IR_MAXLOCALS];
    proven_u8  lestr[IR_MAXLOCALS];
    // ★ RFC-0150 §8-47 ① (2026-11-19) — **둘째 관계 칸**: 합류가 구간에 기대어 받은 `loc[k] + leoff2[k] ≤ loc[lerel2[k]]`(비엄격).
    //   첫 칸(lerel)은 하나뿐이라, 받은 관계를 거기 담으면 뒤에 올 더 쓸모 있는 관계(복사가 심는 것)의 자리를 빼앗았다.
    proven_i32 lerel2[IR_MAXLOCALS];
    proven_i64 leoff2[IR_MAXLOCALS];
    // ★★★★★ **차분 제약의 여백** (2026-08-16, WO-0056 P2) — 길이 쪽(`lenoff`)과 같은 이유·같은 모양:
    //     사실은 언제나 **loc[k] + leoff[k] (<|≤) loc[lerel[k]]** 이고,
    //     여백 `lemargin(k) = leoff[k] + (lestr[k] ? 1 : 0)` 하나만 본다.
    //   ☞ **길이 쪽만 고쳐서는 안 닿는다**: 슬라이스 파라미터는 진입 프롤로그가 자기-재대입
    //     (`load 0 · view.array · store 0`)을 내므로 `len a ≥ n` 이 `lenlt` 로만 남으면
    //     그 store 가 **죽인다**. 살아남는 것은 `lenge_p`(용량 형태)이고, 그것과 맞물리는
    //     사실은 길이가 아니라 **지역 사이의** 차분(`i + 4 ≤ n`)이다. 그래서 여백이 둘 다 필요하다.
    proven_i64 leoff[IR_MAXLOCALS];
    // ★★★ **레인 수도 지역을 건너야 한다** (2026-08-17, SIMD-0001).
    //   스택 값에만 실었더니 `var v be vec u32 4 load a i .` 한 줄에서 사라졌다 —
    //   그 문장은 STORE 로 지역에 넣고 나중에 LOAD 로 꺼내므로, 값에만 붙은 것은 죽는다.
    //   실측으로 그 자리를 봤다(디버그: 저장 시점 L=0). `lenofloc` 이 `lenof` 에 대해
    //   하는 일과 **똑같다** — 흔한 관용구가 사실을 죽이면 그 사실은 없는 것과 같다.
    proven_u8 vlanesloc[IR_MAXLOCALS];
    // ★★★★★ **여백(margin)** — `lenlt`/`lenstr` 의 세 번째 칸 (2026-08-16, WO-0056 P2).
    //   전에는 길이 사실이 두 모양뿐이었다: `k < len(s)` 와 `k ≤ len(s)`. 그런데 **벡터 로드**가
    //   묻는 것은 `i + 4 ≤ len(s)` 다 — 담을 자리가 없어서 그 사실은 **어디에서도 학습되지
    //   않았고**, 그래서 `while le (add i 4) n` 이라는 표준적인 벡터 루프가 반복마다 경계를
    //   다시 쟀다(실측: simd 내적 시간의 **절반**).
    //   ⇒ 칸을 하나 더 두는 대신 **셋을 하나로 읽는다**: 사실은 언제나
    //        **loc[k] + lenoff[k] (<|≤) len(lenlt[k])**
    //     이고, 쓰는 쪽은 **여백** `margin(k) = lenoff[k] + (lenstr[k] ? 1 : 0)` 하나만 본다:
    //        `loc[k] + margin ≤ len(s)`  — 즉 **k 에서 시작해 margin 칸까지 읽어도 안전하다.**
    //     · 스칼라 `index s k` 는 margin ≥ 1 을 요구한다(옛 규칙 `lenstr` = margin 1 그대로다).
    //     · 레인 L 짜리 벡터 로드는 margin ≥ L 을 요구한다.
    //   ★ 건전성 방향: 미지 = 0 = **가장 약함**. 실수로 안 실으면 검사가 되살아날 뿐이다.
    //     위험한 실수는 *덮어쓰기* 뿐이라 — `lenlt` 를 쓰는 자리를 전부 `iv_put_lenlt()` 한
    //     함수로 몰았다(이 저장소가 두 번 당한 *"목록에서 한 줄 빠뜨림"* 을 구조로 막는다).
    proven_i64 lenoff[IR_MAXLOCALS];
    iv_fact_t facts[IV_MAXFACT];   // ★ 이 경로에서 참/거짓임이 **밝혀진** 식들
    proven_u8  nfacts;
} ivstate_t;































/* ── low_ir.c 가 내주는 것 (VM 이 쓴다) ─────────────────────────────────── */
proven_i64  ity_lo(proven_u8 bits, bool sign);
proven_i64  ity_hi(proven_u8 bits, bool sign);
proven_size_t ir_def_find(const low_ir_t *ir, proven_u8str_view_t name, bool *found);
double      ir_bits_to_f(proven_u64 bits, proven_u8 size);
proven_u64  ir_f_to_bits(double d, proven_u8 size);

/* ★ 스케줄러의 지시(RFC-0009 D5 · 결정론 시험). 계약 검사 쪽이 세우고 VM 이 읽는다 —
 *   *한 뜻이 두 파일에 걸린 유일한 자리*이므로 여기 이름을 붙여 눈에 띄게 둔다. */
#define SCHED_MAXSTEP 64
extern bool          g_cancel_scope;
extern proven_u16    g_sched_plan[SCHED_MAXSTEP];
extern proven_size_t g_sched_plan_len;
extern proven_u16    g_sched_sizes[SCHED_MAXSTEP];
extern proven_size_t g_sched_step;

/* ── low_vm.c 가 내주는 것 — **없다.** ──────────────────────────────────────
 * ★ 처음 셀 때 `vm_through` 가 나간다고 봤는데, 실제로는 **주석에만** 나왔다.
 *   ☞ *이름을 세는 도구는 주석을 코드로 읽는다 — 세고 나서 한 번은 눈으로 본다.*
 *   그래서 이 방향은 **비어 있다**: `low_ir.c` 는 VM 을 하나도 안 부른다. */


/* ── 공용 어휘 — 어느 조각을 떼든 따라오는 낱말 ─────────────────────────────
 * ★ 이 목록이 길어지는 것은 **선이 나쁜 것이 아니다**. 파일의 낱말이 는 것이다.
 *   짧아야 하는 것은 아래 「진짜 결합」이다. (WO-0164 에서 규칙을 이렇게 갈랐다.) */
bool veq(proven_u8str_view_t v, const char *s);
bool is_atom(const low_cst_t *n);                                              /* 127회 */
void ir_fail(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line); /* 25회 */
// ★ W-20261210-0931 — make 자리에 칸 이름 하나. 칸 255 개(IR_MAXFIELDS)를 넘거나 메모리가 없으면 그 자리에서 멈춘다(E-IR-LIMIT).
//   칸이 255 개를 넘는 구조체 선언은 그 전에 타입 검사(E-TYPE-LIMIT)가 선언 자리에서 거절한다 — 여기 닿는 것은 메모리 부족뿐이다.
#define IR_MKADD(c, mk, e) ((void)(ir_mk_add((c)->out, &(mk), (e)) || \
    (ir_fail((c), "E-IR-LIMIT", "a struct literal has more than 255 fields, or the tool ran out of memory building it", 0), 0)))
/* ★ 저자에게만 보이는 알림 — (파일·줄)이 같은 것은 한 번만 낸다. 문 하강의 `ensures` 도 쓴다. */
void ir_warn_at(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line, const char *file);
bool ir_int_lit(proven_u8str_view_t v, proven_i64 *out);                       /* 20회 */
proven_size_t ir_local_find(ir_ctx_t *c, proven_u8str_view_t name, bool *found); /* 16회 */
void ir_xsite_note(ir_ctx_t *c, const low_cst_t *const *k, const proven_size_t *from, const proven_size_t *to, proven_size_t nargs, proven_size_t first);
low_ir_xarg_t ir_xarg_alias(ir_ctx_t *c, const low_cst_t *const *k, proven_size_t from, proven_size_t to);   /* ★ W-20261105-2304 */
proven_size_t ir_emit(ir_ctx_t *c, low_irw_t w, proven_i64 a);                 /* 11회 */

/* ── 진짜 결합 — 구간분석이 **하강·계약·op 표**에 기대는 자리 ───────────────
 * ★★ **이 목록이 늘면 선이 잘못된 것이다.** 늘리기 전에 「왜 저쪽이 이것을 알아야
 *   하는가」를 먼저 묻는다. */
proven_size_t ir_struct_find(const low_ir_t *ir, proven_u8str_view_t name, bool *found); /* 7회 */
extern ir_opt_t *g_opt; extern proven_size_t g_opt_cap;                                              /* 6회 */
proven_u8 ir_field_size(proven_u8str_view_t w);                                /* 6회 */
extern proven_size_t g_nopt;                                                   /* 5회 */
bool ir_requires_at(const low_cst_t *f, proven_size_t i, proven_size_t *k, bool *is_assume, bool *is_debug); /* 5회 */
bool ir_requires_fact_ok(const low_cst_t *f, proven_size_t i);
bool ir_named_fact_ok(void);   /* 분석이 사실로 써도 되는가 — 모드가 지운 계약은 아니다 */
bool ir_is_float_ty(proven_u8str_view_t w);
ityp_t ity_of_decl_c(const void *cv, const low_cst_t *f, proven_size_t start, proven_size_t end); /* 4회 */
extern bool g_smt_on;                                                          /* 3회 */
bool ir_field_boxself(const low_cst_t *fld, proven_u8str_view_t sname);                 /* RFC-0150 §8-12 */
proven_size_t ir_field_tywords(const low_cst_t *fld);                          /* 3회 */
proven_size_t ir_local_declare(ir_ctx_t *c, proven_u8str_view_t name, proven_u32 line); /* 3회 */
proven_size_t ir_local_declare_ty(ir_ctx_t *c, proven_u8str_view_t name, proven_u8str_view_t tyword, proven_u32 line);
bool ir_opt_num(proven_u8str_view_t v, proven_i64 *out);                       /* 3회 */
bool ir_type_is_slice(const ir_ctx_t *c, proven_u8str_view_t w);               /* 3회 */
void smt_emit_query(const low_ir_def_t *d, proven_size_t pc, const low_smt_sys_t *s); /* 3회 */
extern const ityp_t ITY_UNK;                                                   /* 2회 */
extern ir_cfg_t *g_cfg; extern proven_size_t g_cfg_cap;                                              /* 2회 */
low_irw_t ir_cmp_word(proven_u8str_view_t op);                                 /* 2회 */
void ir_diag(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line); /* 2회 */
void ir_iface_hash(proven_allocator_t work, const low_parse_result_t *pr, const low_cst_t *f, low_ir_def_t *d); /* 2회 */
ir_opt_t *ir_opt_find(proven_u8str_view_t n);                                  /* 2회 */
bool ir_opt_wide(const low_ir_t *ir, const low_parse_result_t *pr, const low_cst_t *f, proven_size_t from, proven_size_t to);   // low_ir_contract.c
proven_u32 ir_slice_esz_ex(const low_ir_t *ir, const low_parse_result_t *pr, const low_cst_t *f, proven_size_t from, proven_size_t to, bool *eflt, int *sidx, bool *esgn); /* 2회 */
extern ir_bmode_t g_bmode;
extern proven_size_t g_bdropped;                                               /* 1회 */
extern ir_bmode_t g_bmode;                                                     /* 1회 */
extern proven_u64 g_iv_stack_full;                                             /* 1회 */
extern proven_size_t g_ncfg;                                                   /* 1회 */
void ir_block(ir_ctx_t *c, const low_cst_t *blk);                              /* 1회 */
void ir_bulk(ir_ctx_t *c, const low_cst_t *f, bool is_par, bool as_value);     /* RFC-0165 (`bulk` · `parallel bulk`) */
void ir_bset_context(ir_ctx_t *c, const low_cst_t *f, proven_size_t start, proven_size_t end); /* 1회 */
void ir_contract_entry(ir_ctx_t *c, const low_cst_t *f);                       /* 1회 */
void ir_def_hashes(proven_allocator_t work, low_ir_t *ir);                     /* 1회 */
bool ir_ensures_at(const low_cst_t *f, proven_size_t i, proven_size_t *k);     /* 1회 */
void ir_contract_calls(low_ir_t *ir);
void ir_named_ensures(ir_ctx_t *c, const low_parse_result_t *pr, const low_cst_t *f);
void ir_static_collect(const low_parse_result_t *pr, const low_cst_t *f, low_ir_def_t *d);
void ir_static_check(low_ir_t *ir);
proven_size_t ir_clause_end(const low_cst_t *f, proven_size_t i);
proven_size_t ir_clause_expr(const low_cst_t *f, proven_size_t i);
void ir_contract_general(ir_ctx_t *c, low_cst_t *const *k, proven_size_t s, proven_size_t e, proven_i64 kind, proven_u32 line);
proven_i64 ir_machine(proven_u8str_view_t v, bool *found);                     /* 1회 */
void ir_named_contracts(ir_ctx_t *c, const low_parse_result_t *pr, const low_cst_t *f); /* 1회 */
proven_u8str_view_t ir_content_word(const low_cst_t *f, proven_size_t s, proven_size_t e);   /* RFC-0148 S2 */
ityp_t ity_of_word_c(ir_ctx_t *c, proven_u8str_view_t w);
void ir_tset_top(ir_ctx_t *c, proven_u8str_view_t cname);                                    /* RFC-0148 S2 */
proven_u8str_view_t ir_strip_mod(ir_ctx_t *c, proven_u8str_view_t v);          /* 1회 */
proven_size_t ir_hidden_local(ir_ctx_t *c, proven_u32 line);                    /* RFC-0150 §6.0.6 */
proven_i32 ir_alloc_shadow(low_ir_t *ir, proven_size_t si);
proven_i32 ir_canon_shadow(low_ir_t *ir, proven_size_t si, int depth);
proven_u8str_view_t ir_type_mod(ir_ctx_t *c, const low_cst_t *a);                /* RFC-0152 — 타입 낱말의 모듈 */
proven_size_t ir_def_find_mod(ir_ctx_t *c, proven_u8str_view_t name, proven_u8str_view_t mod, bool *found);
void ir_struct_layout(const low_ir_t *ir, low_ir_struct_t *s);                 /* 1회 */
int ir_word_arity(const low_ir_t *ir, low_irw_t w, proven_i64 a);              /* 1회 */
bool is_clause_word(proven_u8str_view_t v);


/* ── low_iv.c 가 내주는 것 — 계약→시험 절이 구간 추론을 읽는다 ────────────── */
void cert_reset(void);
void ir_cert_emit(const low_ir_def_t *d, proven_size_t pc, low_irw_t w, const char *rule, int nf, ...);
bool ir_cert_emit_smt(const low_ir_def_t *d, proven_size_t pc, low_irw_t w, const char *rule,
                      const void *smt_sys, const proven_i64 *lam);
void ir_interval(ir_ctx_t *c, const low_cst_t *f, low_ir_def_t *d, proven_size_t *proven, proven_size_t *total);
void iv_apply_named(ir_ctx_t *c, const low_parse_result_t *pr, const low_cst_t *f, iv_t *sig);
void iv_apply_rel_requires(ir_ctx_t *c, const low_cst_t *f, ivstate_t *e0);
extern bool g_rng_on;   // low_ir_set_ranges
void iv_state_blank(ivstate_t *st);   // 아무 사실도 모르는 상태(low_iv.c)
void iv_apply_requires(ir_ctx_t *c, const low_cst_t *f, iv_t *sig);
iv_t iv_ty(ityp_t t);
extern const iv_t IV_TOP;
extern ir_cert_t *g_cert;   // 검사 자리마다 하나 — 한도 없이 자란다(전엔 4096 칸: 넘치면 검사는 지워지고 증명서만 빠졌다)
extern proven_size_t g_cert_drop;
extern proven_i64 g_cert_ext[IR_CERT_EXT_MAX];
extern proven_size_t g_ncert;



/* (WO-0165) 공용 어휘 — 문 하강도 같은 낱말을 쓴다 */
low_ir_ins_t *ir_at(ir_ctx_t *c, proven_size_t i);
void ir_emit_sinkfull_guard(ir_ctx_t *c, proven_size_t out_local, proven_size_t idx_local);
proven_size_t ir_field_intern(ir_ctx_t *c, proven_u8str_view_t name);
void ir_run(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n);

/* (WO-0165) 진짜 결합 — 문 하강이 **식 하강·맥락**에 기대는 자리 */
bool ir_comptime_cond(ir_ctx_t *c, const low_cst_t *f, proven_size_t start, proven_size_t end, proven_i64 *val);
proven_size_t ir_cond_brz(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n, proven_size_t *sites);
bool ir_contract_operand(ir_ctx_t *c, proven_u8str_view_t v, proven_u32 line);
bool ir_ctfe_fold(const low_cst_t *nd, const low_ctfe_names_t *nm, proven_i64 *out, int fuel);
/* RFC-0015 §6.3 — 구조체 답의 마디: 1 정수 · 2 부동(v 에 비트) · 3 바이트(b, malloc) · 4 구조체(tname · 칸은 tn[first .. first+nk), 칸 이름은 fname)
   · 6 128 비트 정수(v 아래 · vhi 위 64 비트) */
typedef struct {
    proven_u8        kind;
    proven_i64       v, vhi;
    proven_u8       *b;
    proven_size_t    n;
    proven_u8str_view_t tname;
    proven_u8str_view_t *fname;         // ★ mk->fields 의 사본(임시 IR 이 사라진 뒤에도 산다 · ctfe_clear 가 푼다)
    proven_u8        first, nk;
} ctfe_node_t;
/* RFC-0015 §4.1 B — `comptime` 자리의 `fn` 부르기(low_ir.c 가 접고 low_ir_stmt.c 가 미리 짓는다) */
typedef struct {
    const low_cst_t *nd;          /* 부르는 마디 `<fn> <인자…>` */
    const low_cst_t *callee;      /* 그 `fn` 의 폼 */
    proven_i64       args[LOW_HDR_MAXP];
    proven_size_t    nargs;
    bool             hasargs, ok, uns;
    proven_i64       v;
    char             why[400];    /* 접지 못한 까닭(비면 아직 모른다) */
    /* RFC-0015 §6.3 — 답이 배열인 `fn`(P4b 가 마지막 입력을 결과 자리 `mut slice T` 로 바꿔 적은 것): 자리를 주고 돌려 그 바이트를 든다 */
    bool             arr;         /* 답이 `array N T` 다 */
    proven_u8str_view_t elem;     /* 원소 낱말 T */
    proven_size_t    nelem;       /* N */
    const low_cst_t *rowty;       /* 원소가 줄이면(`array N array M T`) 그 줄 타입 마디(괄호) — elem 은 비어 있다 */
    bool             selem;       /* 원소가 구조체다(elem = 그 이름) — 바이트 배치가 있는 구조체나, 슬라이스 칸을 (주소, 길이) 로 두는 그림자 배치 */
    bool             shadow;      /* 원소가 그림자 배치다 — 슬라이스 칸의 주소는 rel[] 이 든다(bytes 의 주소 자리는 0) */
    proven_size_t    nrel;
    struct { proven_u32 off; proven_u8 *b; proven_size_t n; } rel[IR_CTFE_MAXREL];   /* 주소 자리 off 가 가리키던 바이트(malloc) */
    proven_u64       emit_gen;    /* 이 답을 이미 낸 짓기의 번호(g_ir_build_gen — 같은 짓기 안에서 같은 한 자리를 다시 쓴다) · 그 항목.
                                     ★ 전에는 IR 의 주소로 가렸다 — 미리 짓기 바퀴마다 IR 이 같은 스택 주소에 서서 다른 IR 의 번호를 다시 썼다(2026-10-31) */
    proven_size_t    emit_si;
    proven_u8       *bytes;       /* 돌린 뒤의 바이트(작은 끝, malloc — 표를 다시 채울 때 놓는다) */
    proven_size_t    nbytes;
    /* RFC-0015 §6.3 (2026-10-31 · W-20261031-0048) — 답이 슬라이스(`output slice T`)거나 구조체(`output S`)인 `fn` */
    bool             sl;          /* 답이 `slice T` 다 — 돌린 뒤 답의 바이트를 베껴 든다(elem = T) */
    bool             st;          /* 답이 구조체다 — 마디 나무로 든다(tn[0] 이 답 · 칸이 구조체면 그 아래로) */
    proven_u8str_view_t sname;    /* 그 구조체 이름 */
    ctfe_node_t      tn[LOW_CAP_NODES];
    proven_size_t    ntn;
    /* 슬라이스 입력(문자열 · `text` · 상수 나열 · 배열 모듈 상수) — 인자 자리마다 */
    proven_u8str_view_t sty[LOW_HDR_MAXP];   /* 입력 j 가 구조체면 그 이름(argb 가 그 바이트 배치) — RFC-0015 §6.4 */
    bool             stsl[LOW_HDR_MAXP];
    bool             argaddr;     /* 입력 바이트에 처리기의 주소가 들었다(주소를 다시 적은 답을 건넸다) — 그 바이트는 답 간직의 열쇠가 못 된다 */      /* 입력 j 가 그 구조체의 슬라이스다(`slice S` — 원소마다 그 배치, 슬라이스 칸은 주소 + 길이) */
    proven_size_t    nsty;
    bool             argsl[LOW_HDR_MAXP];
    proven_u8       *argb[LOW_HDR_MAXP];    /* malloc */
    proven_size_t    argn[LOW_HDR_MAXP];
} ctfe_call_t;
extern ctfe_call_t g_cc[IR_CTFE_MAXCALL];
extern proven_u64 g_ir_build_gen;   /* low_ir_build_impl 이 짓기마다 하나씩 올린다(0 은 «아직 안 냈다») */
void ir_ctfe_record(ir_ctx_t *c, const low_cst_t *ce);   /* 미리 짓는 동안 자리의 인자(정수 · 바이트)를 적는다 */
extern proven_size_t g_ncc;
extern bool g_cc_prepass;
low_ctfe_names_t ir_ctfe_names(ir_ctx_t *c);   /* RFC-0154 §8-19 (가) — 번역층의 이름 표(접힌 지역 let · 모듈 상수) */
bool ir_row_shape(low_ir_t *o, const low_cst_t *rt, proven_u8str_view_t *leaf, proven_u64 *rb, proven_u8 *sub);   /* RFC-0155 §8-6 줄 꼴 */
proven_i64 ir_row_meta(proven_u8str_view_t leaf, proven_u64 rb, proven_u8 sub);
proven_size_t ir_def_find_in(ir_ctx_t *c, proven_u8str_view_t name, bool *found);
bool ir_enum_is_payload(const ir_ctx_t *c, proven_i64 vi);
proven_u8str_view_t ir_enum_other2(const ir_ctx_t *c, proven_u8str_view_t ename, proven_u8str_view_t v);
bool ir_enum_variant_of(const ir_ctx_t *c, proven_u8str_view_t ehead, proven_u8str_view_t vseg, proven_size_t *out_vi);
bool ir_fold_lane_expr(const ir_ctx_t *c, const low_cst_t *nd, proven_i64 *out);
bool ir_glued_place(ir_ctx_t *c, proven_u8str_view_t v, proven_u32 line, bool *is_index, proven_i64 *fid);
bool ir_head_named(const low_cst_t *nd, const char *s2);
bool ir_is_sfield(const ir_ctx_t *c, proven_u8str_view_t name);
void ir_mmio_plain_check(ir_ctx_t *c, proven_u8str_view_t base, proven_u32 line);
proven_i64 ir_native_lanes_of(proven_u8 esz);
void ir_value(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end);
proven_i64 ir_variant_index(const ir_ctx_t *c, proven_u8str_view_t name);
proven_i64 ir_variant_tag(const ir_ctx_t *c, proven_i64 vi);                                         // D7 — 인스턴스는 틀의 첫 자리
proven_i64 ir_variant_index_ty(const ir_ctx_t *c, proven_u8str_view_t ety, proven_u8str_view_t name);   // D7 — 그 타입의 갈래
proven_u8str_view_t ir_variant_owner(const ir_ctx_t *c, proven_u8str_view_t v);
void ir_vec_context(ir_ctx_t *c, const low_cst_t *f, proven_size_t start, proven_size_t end);
extern const proven_byte_t IR_ENUM_TAGF[2];
extern proven_size_t g_nrg;
extern proven_u8str_view_t g_rgnames[IR_MAXREGION];
// ★ RFC-0112 D3 — 그 영역이 **어느 뿌리**에서 깎는가(1 = 힙, 0 = 고정 창). 이름과 같은 자리.
extern proven_u8 g_rgroot[IR_MAXREGION];
extern proven_size_t g_rgslot[IR_MAXREGION];   // 그 깊이의 표식이 사는 지역 슬롯
// ★★ RFC-0135 S2 (D11) — 블록을 나갈 때 돌려줄 할당기 바이트(바인딩 슬롯 + `send <출처> release (some_value <이름>)`)
#define IR_MAXREL 64
extern const low_cst_t *g_relform[IR_MAXREL];
extern proven_size_t    g_relslot[IR_MAXREL];
extern proven_size_t    g_nrel;
extern proven_u8str_view_t g_relname[IR_MAXREL];   // 숨은 임시의 이름(`$t`) — `drop t` 가 찾는다
// 돌려줄 것은 **받은 그대로의 바이트**(reserve 의 답)다 — 바인딩의 타입 붙은 보기가 아니다(길이가 원소 수라 release 가 거절한다).
//   값 하강이 그 답을 담은 숨은 슬롯을 g_using_ov 에 남기고, 돌려주기를 넣는 동안 g_relsub_atom(폼 안의 이름 원자)을 그 슬롯으로 읽는다.
extern proven_size_t    g_using_ov;
extern const low_cst_t *g_relsub_atom;
extern proven_size_t    g_relsub_slot;


/* (WO-0165) 진짜 결합 — 문 하강이 **식 하강·맥락**에 기대는 자리 */
void ir_island_climb(ir_ctx_t *c, low_cst_t *const *k, proven_size_t n, proven_size_t *pos, int minp);
void ir_node(ir_ctx_t *c, const low_cst_t *nd);
void ir_pipe(ir_ctx_t *c, const low_cst_t *f, proven_size_t first, bool as_value);
void ir_run_ex(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n, bool allow_infix);
ityp_t ity_alias_lookup(const void *cv, proven_u8str_view_t w);

bool low_ir_author_warnings(void);   /* low_ir.c — `--check` 가 켠 저자 경고 */

/* ── Shared internals for low_ir.c / low_ir_ctfe.c / low_ir_expr.c /
 *    low_ir_hash.c / low_ir_contract.c / low_ir_stmt.c / low_ir_build.c ── */
typedef struct { ityp_t t[64]; proven_u8str_view_t n[64]; low_irw_t src[64]; proven_size_t sp; bool bad; } ir_tsave_t;
typedef struct { const char *name; low_irw_t w; proven_size_t arity; } ir_builtin_t;

/* low_ir.c */
#define IR_MAXDEFS IR_MAXOPS
proven_u64 low_oracle_budget(void);
int ir_int_lit128(proven_u8str_view_t v, proven_u64 *lo, proven_u64 *hi);
ityp_t ity_of_word(proven_u8str_view_t v);
void ir_tsave(const ir_ctx_t *c, ir_tsave_t *sv);
void ir_trestore(ir_ctx_t *c, const ir_tsave_t *sv, ityp_t top, proven_u8str_view_t topn);
void ir_fail_r(ir_ctx_t *c, const char *code, const char *msg, const char *repair, proven_u32 line);
bool ir_capacity_mark(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, proven_u32 line);
void ir_fail_buf(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line);
bool ir_cast_is_identity(ir_ctx_t *c, proven_i64 meta);
bool ir_cast_target(ir_ctx_t *c, proven_u8str_view_t w, proven_i64 *meta);
bool ir_is_region_name(ir_ctx_t *c, proven_u8str_view_t n);
proven_u8 ir_region_root(proven_u8str_view_t n);
const ir_builtin_t *ir_builtin(proven_u8str_view_t name);
const ir_builtin_t *ir_call_builtin(proven_u8str_view_t name);
proven_u8str_view_t ir_capname_of(const low_cst_t *def_form, const char *kind);
bool ir_names_cap(const low_cst_t *def_form, proven_u8str_view_t name, const char *kind);
bool ir_local_cap_kind(const low_cst_t *nd, proven_u8str_view_t name, proven_u8str_view_t *kind);
bool ir_param_cap_kind(const low_cst_t *def_form, proven_u8str_view_t name, proven_u8str_view_t *kind);
bool ir_cap_cause(ir_ctx_t *c, const char *kind, low_cst_t *const *k, const proven_size_t *pos, proven_size_t end, proven_u32 line);
proven_u8str_view_t ir_argscap_of(const low_cst_t *f);
bool ir_unescape(ir_ctx_t *c, proven_u8str_view_t raw, proven_u32 line, proven_u8str_view_t *out);
proven_i32 ir_str_prefix_width(proven_u8str_view_t p);
bool ir_widen_units(ir_ctx_t *c, proven_u8str_view_t utf8, proven_i32 w, proven_u32 line, proven_u8str_view_t *out);
proven_size_t ir_def_find_q(ir_ctx_t *c, const low_cst_t *nd, bool *found);
proven_size_t ir_modqual_find(ir_ctx_t *c, proven_u8str_view_t v, bool *found);
void ir_fail_undef(ir_ctx_t *c, const low_cst_t *nd);
bool ir_is_enum_variant(const ir_ctx_t *c, proven_u8str_view_t name);
proven_size_t ir_err_intern(ir_ctx_t *c, proven_u8str_view_t name);
bool ir_is_postmvp_word(proven_u8str_view_t w);
bool ir_glued_local(ir_ctx_t *c, proven_u8str_view_t v, proven_u32 line);
proven_u8 ir_operand_bset_w(ir_ctx_t *c, const low_cst_t *node);
proven_u8str_view_t ir_operand_kindword(ir_ctx_t *c, const low_cst_t *node);
void ir_make(ir_ctx_t *c, const low_cst_t *arg, proven_u32 line);

/* low_ir_ctfe.c */
bool ir_lit_const_bits(const low_cst_t *e, bool flt, proven_u8 esz, proven_u64 *bits);
bool ir_intern_bytes(ir_ctx_t *c, const proven_u8 *src, proven_size_t len, proven_size_t *si_out, proven_u32 line);
bool ir_ctfe_answer_emit(ir_ctx_t *c, const low_cst_t *ce, proven_u32 line);

/* low_ir_expr.c */
void ir_lit_struct_into(ir_ctx_t *c, const low_cst_t *arg, proven_u32 line);

/* low_ir_stmt.c (used by low_ir_build.c) */
bool ir_asm_lower(ir_ctx_t *c, const low_cst_t *f, const low_cst_t *body, low_ir_t *ir);
bool ir_unit_mentions(const low_parse_result_t *pr, const char *w);
bool ir_sret_ok(const low_ir_t *ir, proven_size_t si, int depth);
bool ir_sret_make(low_ir_t *ir, proven_size_t si, int depth);
bool ir_param_written(const low_cst_t *nd, proven_u8str_view_t nm, const low_ir_struct_t *sd);
ityp_t ir_scan_scalar_alias(const low_parse_result_t *pr, proven_u8str_view_t w);
low_ir_rg_t ir_rg_of(const low_parse_result_t *pr, const low_cst_t *f, proven_size_t s, proven_size_t e);
void ir_rg_guard(ir_ctx_t *c, const low_ir_rg_t *g, proven_u32 line);
void ir_excl_entry(ir_ctx_t *c, const low_cst_t *f);

#endif /* LOW_IR_PRIV_H */
