// low_check.c — core effect engine, tiers, removed words, and low_check() driver (see low_check_priv.h).
#include "low_check_priv.h"

// Effect atoms (MVP subset of the RFC-0006 lattice).
// ★★★ RFC-0057 (채택 2026-07-13, DECISION-0009) — **의미 없는 효과 낱말은 거짓 보증이다.**
//   어휘는 13종을 받는데 **비트는 셋뿐**이었고, 그나마 **추론되는 것은 io 하나**였다:
//   `alloc`·`state` 는 비트만 있고 **아무것도 그것을 추론하지 않았다.**
//   ⇒ `effects none` 인데 `panic` 을 해도, `stack_new` 로 할당해도 **아무도 못 잡았다.**
//     선언은 있고 강제는 없다 — 교훈 1 그대로다.
//   이제 **원시어가 있는 효과는 전부 추론된다.** (원시어가 아직 없는 효과 —
//    wait·lock·atomic·device 등 — 는 위반할 방법이 없으므로 선언만 받는다.)

// ★★★ **폐포 연산자** close(S) = S ∪ {wait | concurrent ∈ S} (RFC-0083 §5·§1.4).
//   확대(S⊆close(S))·멱등·단조를 만족하는 closure operator. concurrent 를 가지면 wait 을 파생한다 —
//   포함관계를 **한 곳에서만** 강제(평평한 원자 표는 그대로). join 뒤·비교 전에 적용한다.
static unsigned eff_close(unsigned e) {
    if (e & EFF_CONCURRENT) e |= EFF_WAIT;
    return e;
}



// ★★★ **인자 자리라고 다 이동이 아니다 — 파라미터의 타입이 정한다** (2026-07-19).
//   SPEC-004 §4.8: *"copy/move 는 타입+access 로 자동 분류: `ref`·read slice·원시값=copy,
//   `owned`·`mut_ref`·mut slice=move-only."* 그런데 검사기는 **인자 자리이기만 하면 이동**이라
//   했다 ⇒ 비소유 파라미터로 **읽기만** 넘겨도 E-OWN-MOVED 였다(과엄격).
//   ★ 그래서 파일 핸들처럼 *"여러 번 읽고 마지막에 닫는다"* 는 가장 흔한 모양이
//     표현 불가능했다 — A6 에서 라이터가 겪은 것과 **같은 벽**이다.
//   ⇒ 피호출자의 그 파라미터가 `owned`(또는 `mut`/`mut_ref` — 배타 접근)일 때만 이동이다.
static proven_u8str_view_t g_ck_own_mod;   // 소유 검사가 지금 보는 op 의 모듈(그 고리 안에서만 선다)

bool ck_param_moves(const low_opinfo_t *tab, proven_size_t nt,
                           const low_cst_t *at, proven_size_t argi) {
    proven_u8str_view_t opname = at->tok.lex;
    // ★ X-0076 — 좁혀진 자격 부름은 그 모듈의 op 을, 맨이름은 **부르는 쪽 모듈**의 op 을 먼저 본다(맨이름은 늘 제
    //   모듈을 가리킨다 — 남의 것은 자격을 붙여야 닿는다). 같은 이름의 남의 op 은 소유를 안 옮길 수 있다(math.close).
    proven_u8str_view_t want = at->qual_mod.size ? at->qual_mod : g_ck_own_mod;
    proven_size_t first = 0;
    if (want.size)
        for (proven_size_t i = 0; i < nt; i++)
            if (proven_u8str_view_eq(tab[i].name, opname) && proven_u8str_view_eq(tab[i].mod, want)) { first = i; break; }
    for (proven_size_t i = first; i < nt; i++) {
        if (!proven_u8str_view_eq(tab[i].name, opname)) continue;
        if (!tab[i].form) return true;              // 모르면 **보수적으로** 이동이라 본다
        low_op_header_t h = low_op_header(tab[i].form);
        if (argi >= h.np) return true;              // 자리를 못 세면 보수적으로
        if (h.p[argi].is_owned || h.p[argi].is_mut) return true;
        // ★ RFC-0150 §6.0.6 — `input t option (owned node) .`: 괄호 안의 `owned` 도 소유를 받는다(머리 읽개는 괄호에서 멈춘다)
        for (proven_size_t z = h.p[argi].ts; z < tab[i].form->nkids; z++) {
            const low_cst_t *k = tab[i].form->kids[z];
            if (k->kind == LOW_CST_ATOM) { if (z > h.p[argi].ts && low_is_clause_word(k->tok.lex)) break; continue; }
            if (ck_has_word(k, "owned")) return true;
        }
        return false;
    }
    return true;                                    // 표에 없으면 보수적으로
}



// ★ 지금 검사하는 단위 — `via <타입>` 이 그 타입의 op 들을 찾고, actor 의 권한 칸을 찾는 데 쓴다.
const low_parse_result_t *g_ck_pr;

static unsigned ck_via_effects(proven_u8str_view_t ty);
static unsigned effect_of_word(proven_u8str_view_t v) {
    if (veq(v, "io")) return EFF_IO;
    if (veq(v, "concurrent")) return EFF_CONCURRENT;
    if (veq(v, "alloc")) return EFF_ALLOC;
    if (veq(v, "heap")) return EFF_HEAP;
    if (veq(v, "state")) return EFF_STATE;
    if (veq(v, "panic")) return EFF_PANIC;
    if (veq(v, "unsafe")) return EFF_UNSAFE;
    if (veq(v, "atomic")) return EFF_ATOMIC;   // ★ 이제 원시어가 있다(atomic_* op, RFC-0018)
    if (veq(v, "wait")) return EFF_WAIT;        // ★ RFC-0083 L1 — wait 도 이제 격자 일급 원자(폐포 대상)
    // 나머지 어휘(lock·device·page_fault·blocking·cancel·detach)는
    // **아직 원시어가 없다** — 위반할 방법이 없으므로 선언만 받는다(과대근사는 안전하다).
    // ★ 원시어가 없는 여섯도 **자리를 갖는다**(EFF_NOPRIM) — 추론은 못 해도 전파는 한다.
    if (veq(v, "lock")) return EFF_LOCK;
    if (veq(v, "device")) return EFF_DEVICE;
    if (veq(v, "page_fault")) return EFF_PAGEFAULT;
    if (veq(v, "blocking")) return EFF_BLOCKING;
    if (veq(v, "cancel")) return EFF_CANCEL;
    if (veq(v, "detach")) return EFF_DETACH;
    if (veq(v, "dyn")) return EFF_DYN;   // ★ RFC-0159
    return EFF_NONE;  // "none" or an effect with no primitive yet
}
// ★ effect 어휘는 **닫혀 있다**(SPEC-002 §부록 K — 13 평면 atom + 바닥 `none`).
//   그런데 effect_of_word 는 **모르는 낱말을 조용히 none 으로 삼켰다.**
//   `effects io` 를 `effects lo` 로 오타 내면 op 이 **순수로 선언된다** —
//   선언이 조용히 뜻을 바꾼다. 이름이 아무것도 안 가리키는데 아무도 안 봤다.
/* ★★★★★ **효과 낱말과 등급표를 한 자리에서 낸다** (2026-09-03, 소유자 결정 A).
 *
 *   그전에는 같은 집합이 **두 번** 적혀 있었다: 여기가 열다섯을 알고 아래 `CK_T*` 가
 *   열넷을 담았다 — `concurrent` 가 빠져 있었다. 그래서 `effects concurrent` 를 쓰는
 *   op 은 **등급을 선언하지 않았을 때만** 섰고, 가장 넉넉한 `t3` 에서도 거절됐다.
 *   정본 §10.8 이 t3 를 *"곧 전부"* 라 부른 것이 **참이 아니었다.**
 *
 *   ⇒ 낱말을 X 매크로 하나로 모으고 등급표는 **그 목록에서 골라 만든다.** 낱말이
 *     늘면 어느 등급이 감당하는지 **여기서 정해야** 하므로 한쪽만 자라지 못한다.
 *   ☞ *두 곳에 적힌 같은 집합은 언젠가 갈린다 — 갈리지 않게 하는 유일한 길은
 *     한 곳에서 내는 것이다.*
 *
 *   뒤의 수는 **그것을 감당하는 가장 낮은 등급**이다. `concurrent` 가 2 인 까닭:
 *   「완결이 다른 흐름의 진행에 달린다」는 성질은 `blocking`·`lock` 과 같은 자리다. */
#define LOW_EFFECT_WORDS(X)                                                   \
    X("none", 0)  X("unsafe", 0)  X("panic", 0)  X("state", 0)                \
    X("wait", 0)  X("cancel", 0)                                              \
    X("io", 1)    X("device", 1)                                              \
    X("alloc", 2) X("lock", 2)    X("atomic", 2)  X("blocking", 2)            \
    X("heap", 3)                                                              \
    X("concurrent", 2)                                                        \
    X("page_fault", 3) X("detach", 3)                                    \
    X("dyn", 0)

bool ck_effect_word_known(proven_u8str_view_t v) {
#define LOW_EFF_CHECK(w, tier) if (veq(v, w)) return true;
    LOW_EFFECT_WORDS(LOW_EFF_CHECK)
#undef LOW_EFF_CHECK
    return false;
}
// io-performing prelude/builtin names
static unsigned builtin_effect(proven_u8str_view_t v) {
    if (veq(v, "@write_out"))                              return EFF_IO;   // ★ RFC-0069 A2 — 실제 출력
    if (veq(v, "@read_in"))                                return EFF_IO;   // ★ A5 — 표준입력
    // ★★★★ **reactor 세 리프도 io 다** (2026-08-22, N4 단계1 에서 드러났다).
    //   `r_write` 를 넣고 `--check` 를 돌리자 **W-EFFECT-OVER** 가 났다: *"io 를 선언했는데
    //   안 한다"*. 그런데 그 프로그램은 stdout 에 쓴다 — **표가 낡았던 것**이고,
    //   `reactor_new`·`r_read` 도 **처음부터 빠져 있었다.**
    //   ☞ 효과가 안 세어지면 **순수 op 이 reactor 를 돌릴 수 있다** — effect 절이 거짓말이 된다.
    //     새 리프가 옛 구멍을 드러낸 자리다(RFC-0007: 선언과 행동이 어긋나면 둘 다 거짓).
    if (veq(v, "@reactor_new") || veq(v, "@r_read") || veq(v, "@r_write"))
        return EFF_IO;
    if (veq(v, "@io_open") || veq(v, "@io_read") ||                          // ★ §6 스트림 리프
        veq(v, "@io_write") || veq(v, "@io_close") ||
        veq(v, "@io_seek") ||                                             // ★ §4 랜덤 접근
        veq(v, "@dir_open") || veq(v, "@dir_read") || veq(v, "@dir_close") || // ★ §6 디렉터리 순회
        veq(v, "@file_type") || veq(v, "@link_type") ||                       // ★ §6 파일 타입 질의(뒤엣것은 lstat)
        veq(v, "@dir_make") || veq(v, "@path_remove") || veq(v, "@path_rename")) // ★ §6 파일시스템 변경
        return EFF_IO;
    // ★★★★ **여기 일곱 이름이 있었고 그 일곱은 존재하지 않았다** (2026-08-31, 소유자 결정).
    //   `print` · `run` · `write_file` · `capture` · `read_line` · `env` · `exit` —
    //   전부 `E-IR-UNDEF` 다. arity 표에도 부록 D 에도 없다. 2026-07-03 의 첫 효과 규율이
    //   그때 쓰던 이름을 적었고, op 들이 `write_out`·`io_write`·`env_get` 으로 자리를 잡는
    //   동안 이 줄만 남았다.
    //
    //   ★ **두 단계가 같은 이름에 다른 답을 했다**: 검사는 `E-EFFECT`(*"io 를 내는데 선언
    //     안 했다"*), 하강은 `E-IR-UNDEF`(*"그런 이름이 없다"*). 뒤쪽이 옳다.
    //   ★★ 실측으로 이 표가 **실제로 하는 일**을 쟀더니 하나뿐이었다 — **없는 이름 `print`
    //     를 예약하는 것.** 실재 io op(`write_out`·`io_write`·`env_get`·`alloc_bytes`·
    //     `panic`)은 **전부 다른 경로**가 이미 예약한다(`E-NAME-BUILTIN`, 지운 뒤에도 그대로).
    //     곧 이 표는 언어에 없는 낱말 하나를 지역 이름으로 못 쓰게 막고 있었다.
    //   ⇒ 지웠다. 이제 `print a .` 는 한 목소리로 «그런 이름이 없다» 이고, `var print u64` 는
    //     쓸 수 있다.
    //   ☞ *죽은 표는 틀린 표보다 낫지 않다. 틀린 표는 언젠가 물리지만, 죽은 표는 조용히
    //     사람에게 없는 규칙을 지키게 한다.*
    if (veq(v, "@net_pair") || veq(v, "@net_send") ||                        // ★ 소켓 리프 (cap net)
        veq(v, "@net_recv") || veq(v, "@net_close") ||
        veq(v, "@net_listen") || veq(v, "@net_port") ||                      // ★ 네트워크 면
        veq(v, "@net_connect") || veq(v, "@net_accept") ||
        veq(v, "@net_resolve") ||  // ★ 이름 해석도 바깥에 닿는다 (X-0032)
        veq(v, "@proc_spawn") || veq(v, "@proc_read") || veq(v, "@proc_poll") ||   // ★ 프로세스 (RFC-0136)
        veq(v, "@proc_wait") || veq(v, "@proc_kill"))
        return EFF_IO;
    // ★ RFC-0057 — 원시어가 있는 효과는 **전부** 추론한다. 안 하면 선언이 장식이다.
    if (veq(v, "stack_new") || veq(v, "alloc_bytes") || veq(v, "@grow_bytes")) return EFF_ALLOC;   // ★ A3 — 바이트를 얻는다
    if (veq(v, "panic"))                                  return EFF_PANIC;
    if (veq(v, "raw") || veq(v, "addr") || veq(v, "mmio")) return EFF_UNSAFE;
    // ★★★ **cstr → str 는 생 포인터를 읽는다** (RFC-0068 S4) — 세상에 닿지는 않지만(syscall 아님)
    //   C 가 준 포인터를 역참조하므로 unsafe 다. cstr 를 얻으려면 이미 `cap c_abi` 를 거쳤고(extern),
    //   스캔 자체는 그 위의 O(n) 비용이다 — 그래서 마킹(unsafe)이 정직한 최소다(mmio 와 같은 규율).
    if (veq(v, "str_from_cstr"))                          return EFF_UNSAFE;
    // ★★★ **str_buf → cstr 도 unsafe** (RFC-0068 S4 · C4 · D4) — 널종단을 **호출자가 보증**한다.
    //   이것이 D4 "str 뷰 → cstr 거절"의 기계적 강제다: 순수 fn 은 이 효과를 못 내므로
    //   **안전한 str→cstr 은 아예 없다**(E-EFFECT-CALC). 봉인하는 유일한 경로는 str_buf 다.
    if (veq(v, "cstr_of"))                                return EFF_UNSAFE;
    if (veq(v, "spawn") || veq(v, "send"))                return EFF_STATE;   // actor 상태를 만진다
    // ★★★ **채널은 동료를 요구한다** — 그것이 `concurrent` 의 정의다(RFC-0022 D-A).
    //   빈 채널의 `chrecv` 는 **누군가 보내야** 풀리고, 찬 채널의 `chsend` 는 **누군가 받아야** 풀린다.
    //   ⇒ 커널이 깨워 주는 `wait` 와 **다른 요구**이고, 그래서 다른 낱말이다.
    if (veq(v, "chrecv") || veq(v, "chsend"))             return EFF_CONCURRENT;
    // ★★★★ **자는 것은 기다리는 것이다** (2026-09-06, 소유자 결정 ②).
    //   `time_sleep` 은 정본 §7.1 의 `wait`("기다린다. 다른 누구의 도움 없이도 언젠가
    //   깨어난다")에 정확히 들어맞는다. 여태 이 잎은 아무 효과도 안 냈고, `clock.sleep_ms`
    //   가 그 자리를 `io` 로 적고 있었다 — 그런데 `io` 는 *"바깥과 자료를 주고받는다"* 이고
    //   자는 것은 자료를 주고받지 않는다. ⇒ 잎이 **맞는 원자**를 낸다.
    //   ☞ *어떤 효과인지 모를 때 가장 가까운 큰 것을 적으면, 그 계약은 부르는 쪽에게
    //     없는 비용을 물린다 — 순수한 호출자가 시계를 못 쓰게 된다.*
    if (veq(v, "@time_sleep"))                             return EFF_WAIT;
    // ★★★ **level-3 atomic** (RFC-0018 G1) — atomic op 은 `atomic` 효과를 방출한다.
    //   방출하는데 선언 안 하면 오류다(효과가 장식이 아니려면). op 이름이 `atomic_` 로 시작한다.
    if (v.size >= 7 && memcmp(v.ptr, "atomic_", 7) == 0) return EFF_ATOMIC;
    return EFF_NONE;
}
// ★★★ **효과를 내는 이름도 예약된 이름이다** (2026-07-19, 여섯 번째 진짜 프로그램이 찾았다).
//   `low_ir_is_builtin_name` 은 arity 표 + IR 예약 목록만 본다. 그런데 위 `builtin_effect` 의
//   낱말들(raw·addr·mmio·print·run·env·exit …)은 **op 표에 없으면서 효과를 낸다**. 그래서
//   그 이름을 파라미터나 지역으로 쓰면 **효과 추론이 조용히 오염**됐다:
//
//       fn f input raw u64 . output u64 . effects none . do return add raw 1 . end
//         → E-EFFECT-CALC: "fn performs an effect (declared pure)"
//
//   ★ 이것이 **오진**이다(교훈 5 — 오진이 최악이다): 진짜 이유는 순수성이 아니라 *이름이 두
//     뜻을 갖는다* 인데, 진단은 엉뚱한 곳을 가리켜 프로그래머를 순수성 문제로 몰고 간다.
//     `max` 는 arity 표에 있어 E-NAME-BUILTIN 으로 정확히 잡히는데 `raw` 는 빠져나갔다 —
//     **같은 죄에 두 개의 진단**이었고 그중 하나가 거짓말이었다.
bool ck_effect_word(proven_u8str_view_t v) { return builtin_effect(v) != EFF_NONE; }
const char *low_effect_bit_name(unsigned bit);
// ★★ **비트마다 이름이 있어야 한다** (2026-09-06). 이 함수가 아는 여섯 밖의 비트
//   (`concurrent`·`wait`)는 «none» 으로 떨어졌다 — 그리고 그 «none» 이 경고 문장에 실리자
//   *"선언했는데 안 하는 효과는 none 이다"* 라는 **뜻 없는 말**이 나왔다(코퍼스 4 건).
//   ☞ *이름을 모르는 자리는 «없다» 가 아니라 «모른다» 라고 말해야 한다.*
static const char *effect_name(unsigned e) {
    if (e & EFF_ATOMIC) return "atomic";
    if (e & EFF_IO) return "io";
    if (e & EFF_ALLOC) return "alloc";
    if (e & EFF_HEAP) return "heap";
    if (e & EFF_STATE) return "state";
    if (e & EFF_PANIC) return "panic";
    if (e & EFF_UNSAFE) return "unsafe";
    if (e & EFF_CONCURRENT) return "concurrent";
    if (e & EFF_WAIT) return "wait";
    if (e & EFF_DEVICE) return "device";
    // ★ 2026-11-20 (W-20261120-1030) — 위 열 줄 밖의 비트(`lock` · `page_fault` · `blocking` · `cancel` · `detach` · `dyn`)는 «이름 없는 효과 비트» 로
    //   떨어졌다. 이름의 원천은 아래 `low_effect_bit_name` 하나다 — 위의 차례(둘 이상일 때 무엇을 먼저 말하나)만 여기 둔다.
    for (unsigned bit = 1; bit && bit <= e; bit <<= 1)
        if ((e & bit) && strcmp(low_effect_bit_name(bit), "none") != 0) return low_effect_bit_name(bit);
    return e ? "(이름 없는 효과 비트)" : "none";
}

// Declared effect from an op's flat clauses: scan for an `effects <word>` pair.
// *found is set false if there is no effects clause (declaration absent).
// ★★★ RFC-0057 — `effects` 절은 **원자의 목록**이다(SPEC-006: `effects 원자* .`).
//   그런데 **첫 낱말 하나만** 읽고 있었다: `effects io alloc` 이 **io 로만** 등록됐다.
//   ⇒ 두 번째 원자부터는 **선언해도 없는 것과 같았다** — 그러면 그 op 이 alloc 을 해도
//     "선언 안 한 효과" 로 잡힌다(거짓 양성)거나, 반대로 놓친다. **절 전체를 읽는다.**
unsigned ck_decl_effect(const low_cst_t *op, bool *found) {
    unsigned e = EFF_NONE;
    *found = false;
    for (proven_size_t i = 1; i + 1 < op->nkids; i++) {
        if (op->kids[i]->kind != LOW_CST_ATOM || !veq(op->kids[i]->tok.lex, "effects")) continue;
        *found = true;
        for (proven_size_t j = i + 1; j < op->nkids; j++) {
            if (op->kids[j]->kind == LOW_CST_GROUP) continue;
            if (op->kids[j]->kind != LOW_CST_ATOM) break;
            if (ck_clause_word(op->kids[j]->tok.lex)) break;      // 다음 절
            // ★★★★ RFC-0112 D7 — `via <타입>`: 그 타입이 **할당 계열 효과**를 더 적었으면 그것까지 선언이다.
            if (veq(op->kids[j]->tok.lex, "via") && j + 1 < op->nkids && op->kids[j + 1]->kind == LOW_CST_ATOM) {
                e |= ck_via_effects(op->kids[j + 1]->tok.lex);
                j++;
                continue;
            }
            e |= effect_of_word(op->kids[j]->tok.lex);
        }
        return e;
    }
    return EFF_NONE;
}

// ★ 한정된 호출이면 그 모듈의 항목만 읽는다(위 ck_launder_walk 와 같은 규율). `qmod.size == 0`
//   이면 bare 호출이므로 전과 같이 첫 일치를 쓴다.
// ★★★★★ **맨이름은 제 모듈부터 찾는다** — 하강이 2026-08-07 에 배운 것을(`ir_def_find_in`)
//   검사층도 배운다(2026-08-14). 전엔 이름만 맞춰 **첫 정의**를 집었고, 그래서 두 모듈이 같은
//   이름을 export 하면 **남의 효과**를 읽었다: `file.open`(effects io)과 `growvec.open`
//   (effects state)이 한 단위에 있으면, growvec 안의 맨이름 `open` 호출이 io 를 물고 와
//   **E-EFFECT** 로 거절됐다 — 두 모듈이 공존할 수 없었다(원장의 *아픈 쌍*).
//   ⇒ 규칙은 한 줄이다: **한정이 있으면 그 모듈, 없으면 제 모듈, 그래도 없으면 첫 일치.**
static unsigned op_declared_q(const low_opinfo_t *tab, proven_size_t n, proven_u8str_view_t name,
                              proven_u8str_view_t qmod, proven_u8str_view_t own) {
    if (qmod.size) {
        for (proven_size_t i = 0; i < n; i++)
            if (proven_u8str_view_eq(tab[i].name, name) && tab[i].mod.size &&
                proven_u8str_view_eq(tab[i].mod, qmod)) return tab[i].declared;
    }
    if (own.size) {
        for (proven_size_t i = 0; i < n; i++)
            if (proven_u8str_view_eq(tab[i].name, name) && tab[i].mod.size &&
                proven_u8str_view_eq(tab[i].mod, own)) return tab[i].declared;
    }
    // ★★★★★ **여기 있던 되짚기를 없앴다** (2026-08-30, WO-0149 — 실물 프로그램이 찾았다).
    //   전엔 *"제 모듈에도 없고 한정도 아니면 **아무 모듈의 동명 op**"* 이었다. 그런데
    //   맨이름으로 남의 모듈 op 을 부르는 길은 이 언어에 **없다**(E-VISIBILITY) — 그러니
    //   그 되짚기는 얻는 것 없이 **남의 이름을 훔치기만** 했다:
    //     `segarena` 의 `struct arena` 필드 `used` ↔ `alloc` 의 `proc used`(effects state)
    //   ⇒ 순수한 `fn open` 이 *"효과를 수행한다"*(E-EFFECT-CALC) 고 거절됐다.
    //     **엉뚱한 모듈, 엉뚱한 이유** — 그리고 두 라이브러리가 한 단위에 못 섰다.
    //   ☞ 파서 arity 표에서 같은 되짚기를 없앤 것과 **같은 처방**이다(2026-08-29, spill 30).
    //     같은 뿌리를 고친 여섯 번째 자리다.
    //   ★ 모듈이 **없는** op(단위에 `module` 선언이 없는 옛 파일 · 단형화 인스턴스)은
    //     여전히 이름으로 찾는다 — 그것들에겐 소속이라는 축 자체가 없다.
    for (proven_size_t i = 0; i < n; i++)
        if (proven_u8str_view_eq(tab[i].name, name) && !tab[i].mod.size) return tab[i].declared;
    // ★★★★★★ **단형화 인스턴스는 이름만으로 찾는다** (2026-09-06).
    //
    //   2026-08-30 에 «맨이름 되짚기» 를 없앤 것은 옳았다 — 맨이름으로 남의 모듈 op 을 부르는
    //   길은 없으니 그 되짚기는 남의 이름을 훔치기만 했다. 그런데 그 자리에 **하나가 딸려
    //   죽었다**: 단형화가 만든 인스턴스는 호출 자리에서 **한정자가 벗겨진다**
    //   (`mono_strip_mod` — mono 는 파서 단계라 좁히기 전에 돈다). 그래서
    //       genlib:  export proc gopen … effects state      (제네릭)
    //       wrap:    return genlib.gopen u64 x .            → 호출 자리는 `gopen#u64`(한정 없음)
    //   이 조회가 **아무것도 못 찾고 0 을 냈다** ⇒ 효과가 **제네릭 호출을 못 건넜다**.
    //   코퍼스에서 그 값: *"선언했는데 안 한다"* 경고 146 건 중 **77 건**이 이 뿌리였다
    //   (`growvec`·`vecgen` 계열이 대표 — 컨테이너를 얇게 감싼 자리마다 났다).
    //
    //   ★ 이름에 `#` 이 든 것은 **도구가 지은 이름**이다(`mono_iname`: `<name>#<타입>…`).
    //     사용자 이름은 `#` 을 가질 수 없으므로, 이 되짚기는 **훔칠 이름이 없다** —
    //     없앤 그 되짚기와 모양은 같아도 **닿는 집합이 다르다**.
    //   ☞ *규칙을 없앨 때는 그 규칙이 **누구를 태우고 있었는지** 본다. 한 배에 둘이 타고
    //     있으면, 한 명을 내리게 하려다 다른 한 명까지 내리게 된다.*
    for (proven_size_t z = 0; z < name.size; z++)
        if (name.ptr[z] == (proven_u8)'#') {
            for (proven_size_t i = 0; i < n; i++)
                if (proven_u8str_view_eq(tab[i].name, name)) return tab[i].declared;
            break;
        }
    if (!own.size)
        for (proven_size_t i = 0; i < n; i++)
            if (proven_u8str_view_eq(tab[i].name, name)) return tab[i].declared;
    return 0;
}

// Accumulate effects performed in a subtree: effectful builtins + declared effects of
// called ops (one level of declared-effect summary; sufficient since callees' declared
// effects already summarise their bodies — the classic effect-summary fixpoint).

// ★★ 효과는 **호출을 통해 전파된다** (SPEC-006 §36: "이 한 검사가 **호출 지점 검사도 포함한다**").
//
//   그런데 이 함수는 **form 의 머리만** 봤다. 이 문법에서 호출은 **괄호로 싸지 않는다** —
//   `return writer 1 .` 의 form 은 (return writer 1) 이고, 호출 이름 `writer` 는 **머리가 아니다.**
//   인자 없는 호출은 아예 **그냥 원자**다(`return writer .`).
//   ⇒ 즉 **효과가 호출을 통해 전파된 적이 없다.** `effects` 절은 직접 쓴 빌트인에만 걸렸고,
//     나머지는 장식이었다. `effects none` 인 fn 이 `effects io` 인 proc 을 불러도 초록불.
//     **순수성 보증이 통째로 새고 있었다** — 그리고 SPEC-003 §27 은 "호출자가 의존하는 보증" 이라 적었다.
//
//   이제 **모든 원자**를 op 표와 대조한다. IR 이 호출을 낮추는 방식과 같다(원자 이름 → call).
//   이름공간이 **평면**이므로(E-NAME-DUP) op 이름과 같은 원자는 그 op 를 가리킨다.
// ★ 이 form 이 `task_group` 이면 **띄운 멤버 수**를 센다(spawn 의 개수).
proven_size_t ck_group_members(const low_cst_t *nd) {
    proven_size_t k = 0;
    if (!nd) return 0;
    if (nd->kind == LOW_CST_ATOM) return veq(nd->tok.lex, "spawn") ? 1 : 0;
    for (proven_size_t i = 0; i < nd->nkids; i++) k += ck_group_members(nd->kids[i]);
    return k;
}


// ★★★ **파라미터 이름은 호출이 아니다** (X-0008 · 2026-08-15).
//
//   아래 워크는 *"op 표에 있는 이름의 ATOM 을 보면 그 op 의 효과를 합친다"* 로 도는데,
//   **제 파라미터 이름**도 그냥 ATOM 이다. 그래서 남의 모듈이 같은 이름의 op 을 갖고 있으면
//   파라미터를 읽는 자리가 **호출로 세어졌다**:
//
//       lib/file.low   export proc write … input bytes slice u8 . effects io .
//                      do  return io_write fs (field h fd) bytes .        ← `bytes` = 파라미터
//       lib/pool.low   export actor block_pool …  proc bytes … effects state .
//       ⇒ `use file` + `use pool` 두 줄이면 **E-EFFECT**(state 가 io 를 넘는다).
//
//   ★ 후보 치환이 못박았다: `pool` 의 `bytes` 이름만 바꾸면 오류 1 → 0.
//   ☞ walk_effects_in 주석이 이미 적어 둔 **같은 병의 세 번째 얼굴**이다 — 첫째는 효과 낱말이
//     사용자 op 이름과 겹치는 경우, 둘째는 `order release` 의 **문법 자리**, 셋째가 이것:
//     **지역 이름**. 셋 다 *"이 ATOM 은 정말 호출인가"* 를 안 묻고 이름만 본 탓이다.
bool ck_is_param_name(const low_cst_t *form, proven_u8str_view_t name) {
    if (!form) return false;
    for (proven_size_t i = 0; i + 1 < form->nkids; i++) {
        if (form->kids[i]->kind != LOW_CST_ATOM || !veq(form->kids[i]->tok.lex, "input")) continue;
        const low_cst_t *nm = form->kids[i + 1];
        if (nm->kind == LOW_CST_ATOM && proven_u8str_view_eq(nm->tok.lex, name)) return true;
    }
    return false;
}

// ★★★★ **`alloc_bytes` 의 효과는 뿌리 피연산자의 종류가 정한다** (RFC-0112 D2(5) · WO-0211).
//   `cap heap` 이거나 `region <이름> heap` 블록이면 `heap`(자라는 뿌리), 그 밖은 `alloc`(고정 창).
//   이름 휴리스틱(`builtin_effect`)은 인자를 못 보므로 여기서 한 번 더 가른다.
// ★★★★★ RFC-0120 §5.2-10 — 매니페스트가 허락한 모듈 목록(`build absorb <모듈> .`).
//   비어 있으면 **아무도 못 한다** — 그것이 기본값이다.
static char ck_absorb_allow[16][64];
static int  ck_absorb_nallow;
void low_check_set_absorb_allow(const char *const *names, int n) {
    ck_absorb_nallow = 0;
    for (int i = 0; i < n && i < 16; i++) {
        low_bfmt(ck_absorb_allow[ck_absorb_nallow], 64, "{}", proven_arg_cstr(names[i]));
        ck_absorb_nallow++;
    }
}
// ★★ RFC-0140 §8-1 ⓑ (2026-10-22 · 소유자 «추천대로») — **응용은 라이브러리를 쓴다** 를 경고로 지킨다.
//   빌트인 연산은 표준 라이브러리를 짓는 데 쓰는 것이다(§5). 라이브러리 폴더 밖의 글이 `call_builtin` 을 적으면
//   한 자리에 한 줄 알린다 — 거절하지 않는다. 몇 자리가 감싸개가 없어서인지를 이 경고로 센 뒤 규칙(ⓒ · ⓓ)을 정한다.
void ck_warn_at(low_check_result_t *out, const char *code, const char *msg, const low_cst_t *nd);
// 표를 베끼지 않는다 — 부르는 쪽(main.c)의 배열은 단위의 파일 수만큼이고 검사가 끝날 때까지 산다. 자르는 표가 없다.
static const char *const *ck_lib_files;
static int ck_nlib_files;
void low_check_set_library_files(const char *const *paths, int n) {
    ck_lib_files = paths;
    ck_nlib_files = n;
}
static bool ck_is_library_file(const char *file) {
    for (int i = 0; i < ck_nlib_files; i++) if (ck_lib_files[i] == file) return true;
    return false;
}
static void ck_builtin_app_hit(low_check_result_t *out, const low_cst_t *at, proven_u8str_view_t name) {
    warn_at(out, "W-BUILTIN-APP", NULL, at);
    low_diag_t *last = (low_diag_t *)out->diags.data + (out->diags.len - 1);
    const char *wr = name.size ? low_builtin_wrapper(name) : NULL;
    if (wr) {
        const char *dot = strchr(wr, '.');
        low_bfmt(last->detail, sizeof last->detail,
                 "`call_builtin {}` outside the standard library — builtin ops are for building the library, and a "
                 "program calls the library (RFC-0140 §5): `use {} .` and call `{}`",
                 low_sv((const char *)name.ptr, (int)name.size), low_sv(wr, (int)(dot ? dot - wr : 0)), proven_arg_cstr(wr));
    } else
        low_bfmt(last->detail, sizeof last->detail,
                 "`call_builtin {}` outside the standard library — builtin ops are for building the library, and a "
                 "program calls the library (RFC-0140 §5). No library op wraps this one yet — that is a gap worth reporting",
                 low_sv((const char *)name.ptr, (int)name.size));
    last->msg = NULL;
}
static void ck_builtin_app_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (k && k->kind == LOW_CST_ATOM && !ck_is_library_file(k->file)) {
            // `call_builtin <이름>`, 또는 그것을 벗기고 남은 안쪽 철자 `@이름`(권한 잎 — low_using.c `ch_walk`). 저자는 `@` 를 못 적는다.
            if (veq(k->tok.lex, "call_builtin")) {
                proven_u8str_view_t nm = { 0 };
                if (i + 1 < nd->nkids && nd->kids[i + 1]->kind == LOW_CST_ATOM) nm = nd->kids[i + 1]->tok.lex;
                ck_builtin_app_hit(out, k, nm);
            } else if (k->tok.lex.size > 1 && k->tok.lex.ptr[0] == (proven_u8)'@') {
                ck_builtin_app_hit(out, k, (proven_u8str_view_t){ .ptr = k->tok.lex.ptr + 1, .size = k->tok.lex.size - 1 });
            }
        }
        ck_builtin_app_walk(out, k);
    }
}
static void ck_builtin_app(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) ck_builtin_app_walk(out, pr->forms[i]);
}
// ★ 이 번역 단위의 모듈 이름 — `module <이름> .` 한 폼에서 읽는다.
static proven_u8str_view_t ck_module_name(const low_parse_result_t *pr) {
    proven_u8str_view_t none = { 0 };
    if (!pr) return none;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2) continue;
        if (ck_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_MODULE && ck_atom(f->kids[1]))
            return f->kids[1]->tok.lex;
    }
    return none;
}
bool ck_absorb_place_ok(proven_u8str_view_t mod) {
    for (int i = 0; i < ck_absorb_nallow; i++) {
        proven_size_t n = strlen(ck_absorb_allow[i]);
        if (n == mod.size && memcmp(ck_absorb_allow[i], mod.ptr, n) == 0) return true;
    }
    return false;
}

// ★★★★★ RFC-0120 — 이 op 이 `absorbs machine <이름> .` 을 적었나. 적었으면 묶는 이름을 낸다.
//   흡수는 **효과 줄에서 `unsafe` 를 멈추고**, 몸 안에서 그 이름을 `cap machine` 으로 만든다.
//   그 대가는 §5.2 의 사전요건 다섯이고, 장부(`check-absorb.py`)가 서명·해시를 센다.
static bool ck_absorbs_machine(const low_cst_t *form, proven_u8str_view_t *bound) {
    if (!form) return false;
    for (proven_size_t i = 2; i + 2 < form->nkids; i++) {
        if (!ck_atom(form->kids[i]) || !veq(form->kids[i]->tok.lex, "absorbs")) continue;
        if (!ck_atom(form->kids[i + 1]) || !veq(form->kids[i + 1]->tok.lex, "machine")) continue;
        if (!ck_atom(form->kids[i + 2])) continue;
        if (bound) *bound = form->kids[i + 2]->tok.lex;
        return true;
    }
    return false;
}

bool ck_param_cap_kind(const low_cst_t *form, proven_u8str_view_t name, const char *kind) {
    if (!form) return false;
    // ★ 흡수가 묶은 이름은 그 op 의 몸 안에서 `cap machine` 이다(RFC-0120 §8-1: «만들어 낼 수 있다,
    //   단 machine 에 한해서만»). 오늘 `cap machine` 은 **어디에서도 얻을 수 없었다** — 시작점이
    //   받는 권한 목록(정본 §7.2.2)에 없기 때문이다. 흡수가 그 자리를 연다.
    if (kind && strcmp(kind, "machine") == 0) {
        proven_u8str_view_t bound = { 0 };
        if (ck_absorbs_machine(form, &bound) && proven_u8str_view_eq(bound, name)) return true;
    }
    for (proven_size_t i = 0; i + 3 < form->nkids; i++) {
        if (form->kids[i]->kind != LOW_CST_ATOM || !veq(form->kids[i]->tok.lex, "input")) continue;
        const low_cst_t *nm = form->kids[i + 1], *c = form->kids[i + 2], *k = form->kids[i + 3];
        if (nm->kind == LOW_CST_ATOM && proven_u8str_view_eq(nm->tok.lex, name) &&
            c->kind == LOW_CST_ATOM && veq(c->tok.lex, "cap") &&
            k->kind == LOW_CST_ATOM && veq(k->tok.lex, kind)) return true;
    }
    return false;
}
// 이 나무 안에서 이름 `name` 으로 연 `region` 블록의 **종류 낱말**(없으면 NULL).
static const low_cst_t *ck_region_kind_of(const low_cst_t *nd, proven_u8str_view_t name) {
    if (!nd || nd->kind == LOW_CST_ATOM) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "region") && nd->kids[1]->kind == LOW_CST_ATOM &&
        proven_u8str_view_eq(nd->kids[1]->tok.lex, name)) {
        // ★ 두 모양: `[region, r, arena, BLOCK]` 또는 `[region, r, FORM(arena, BLOCK)]`(블록이 앞 낱말에 붙는다)
        if (nd->kids[2]->kind == LOW_CST_ATOM) return nd->kids[2];
        const low_cst_t *lf = nd->kids[2];
        if (lf->kind == LOW_CST_FORM && lf->nkids && lf->kids[0]->kind == LOW_CST_ATOM) return lf->kids[0];
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *r = ck_region_kind_of(nd->kids[i], name);
        if (r) return r;
    }
    return NULL;
}
// ★ `root` 는 `alloc_bytes` 바로 뒤의 피연산자다 — 평평한 CST 에서도, 나무에서도 같은 자리.
// ★★★★ RFC-0112 D6 — actor 와 그 상태의 권한 칸.
proven_u8str_view_t ck_bare_name(proven_u8str_view_t v) { return low_view_after_last(v, '.'); }
static low_formidx_t g_ck_fx;   // ★ W-20261209-1712 — 이름 → 폼 번호들(low_check 가 끝에서 푼다)
const low_cst_t *ck_actor_named(proven_u8str_view_t name) {
    if (!g_ck_pr) return NULL;
    proven_u8str_view_t b = ck_bare_name(name);
    // ★ 색인이 있으면 같은 이름의 폼만 차례로 본다(답은 훑기와 같다 — 아래 조건을 그대로 건다)
    const low_nidx_t *ix = b.size ? low_formidx(&g_ck_fx, (low_cst_t *const *)g_ck_pr->forms, g_ck_pr->nforms) : NULL;
    for (int64_t i = ix ? low_nidx_first(ix, b) : 0; ix ? i >= 0 : (proven_size_t)i < g_ck_pr->nforms;
         i = ix ? low_nidx_next(ix, i) : i + 1) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && f->kids[0]->kind == LOW_CST_ATOM &&
            f->kids[0]->tok.kw == LOW_KW_ACTOR && f->kids[1]->kind == LOW_CST_ATOM &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, b)) return f;
    }
    return NULL;
}
const low_cst_t *ck_enclosing_actor(const low_cst_t *op) {
    if (!g_ck_pr || !op) return NULL;
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || f->kids[0]->kind != LOW_CST_ATOM ||
            f->kids[0]->tok.kw != LOW_KW_ACTOR) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t j = 0; j < blk->nkids; j++) if (blk->kids[j] == op) return f;
    }
    return NULL;
}
// 그 actor 상태에서 이름 `nm` 인 칸의 권한 종류: 1 = cap heap · 0 = cap allocator · -1 = 아님.
// `nm` 을 비워 두면(size 0) **어떤 권한 칸이든** 첫 것을 답한다 — 대신 `want` 종류가 있는지 묻는다.
static int ck_actor_capfield(const low_cst_t *actor, proven_u8str_view_t nm) {
    if (!actor) return -1;
    const low_cst_t *blk = actor->kids[actor->nkids - 1];
    if (blk->kind != LOW_CST_BLOCK) return -1;
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *st = blk->kids[j];
        if (st->kind != LOW_CST_FORM || st->nkids < 2 || st->kids[0]->kind != LOW_CST_ATOM ||
            st->kids[0]->tok.kw != LOW_KW_STATE) continue;
        const low_cst_t *sb = st->kids[st->nkids - 1];
        if (sb->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t q = 0; q < sb->nkids; q++) {
            const low_cst_t *fld = sb->kids[q];
            if (fld->kind != LOW_CST_FORM || fld->nkids < 3 || !ck_atom(fld->kids[0]) ||
                !ck_atom(fld->kids[1]) || !ck_atom(fld->kids[2]) || !veq(fld->kids[1]->tok.lex, "cap")) continue;
            if (!proven_u8str_view_eq(fld->kids[0]->tok.lex, nm)) continue;
            if (veq(fld->kids[2]->tok.lex, "heap")) return 1;
            if (veq(fld->kids[2]->tok.lex, "allocator")) return 0;
        }
    }
    return -1;
}
bool ck_actor_has_capkind(const low_cst_t *actor, const char *kind) {
    if (!actor) return false;
    const low_cst_t *blk = actor->kids[actor->nkids - 1];
    if (blk->kind != LOW_CST_BLOCK) return false;
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *st = blk->kids[j];
        if (st->kind != LOW_CST_FORM || st->nkids < 2 || st->kids[0]->kind != LOW_CST_ATOM ||
            st->kids[0]->tok.kw != LOW_KW_STATE) continue;
        const low_cst_t *sb = st->kids[st->nkids - 1];
        if (sb->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t q = 0; q < sb->nkids; q++) {
            const low_cst_t *fld = sb->kids[q];
            if (fld->kind == LOW_CST_FORM && fld->nkids >= 3 && ck_atom(fld->kids[1]) && ck_atom(fld->kids[2]) &&
                veq(fld->kids[1]->tok.lex, "cap") && veq(fld->kids[2]->tok.lex, kind)) return true;
        }
    }
    return false;
}
// ★★★★ RFC-0112 D7 — `via <타입>` 의 뜻: 그 타입(actor)의 op 들이 적은 효과 가운데 **할당 계열**
//   (`alloc` · `heap` · `atomic`)의 합. `self`(트레이트 안)는 아무것도 더하지 않는다 — 구현이 정한다.
static unsigned ck_via_effects(proven_u8str_view_t ty) {
    if (veq(ty, "self")) return EFF_NONE;
    const low_cst_t *a = ck_actor_named(ty);
    if (!a) return EFF_NONE;
    const low_cst_t *blk = a->kids[a->nkids - 1];
    if (blk->kind != LOW_CST_BLOCK) return EFF_NONE;
    unsigned e = EFF_NONE;
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *op = blk->kids[j];
        if (op->kind != LOW_CST_FORM || op->nkids < 2 || op->kids[0]->kind != LOW_CST_ATOM) continue;
        if (op->kids[0]->tok.kw != LOW_KW_PROC && op->kids[0]->tok.kw != LOW_KW_FN) continue;
        bool f = false;
        e |= decl_effect(op, &f) & (EFF_ALLOC | EFF_HEAP | EFF_ATOMIC);
    }
    return e;
}

// 이 actor 의 op 가운데 이름이 `m` 인 것
const low_cst_t *ck_actor_proc(const low_cst_t *actor, proven_u8str_view_t m) {
    if (!actor) return NULL;
    const low_cst_t *blk = actor->kids[actor->nkids - 1];
    if (blk->kind != LOW_CST_BLOCK) return NULL;
    for (proven_size_t j = 0; j < blk->nkids; j++) {
        const low_cst_t *op = blk->kids[j];
        if (op->kind == LOW_CST_FORM && op->nkids >= 2 && op->kids[0]->kind == LOW_CST_ATOM &&
            (op->kids[0]->tok.kw == LOW_KW_PROC || op->kids[0]->tok.kw == LOW_KW_FN) &&
            op->kids[1]->kind == LOW_CST_ATOM && proven_u8str_view_eq(op->kids[1]->tok.lex, m)) return op;
    }
    return NULL;
}
// 이 op 의 입력·지역 이름 `nm` 의 **타입 첫 낱말**(한정자 mut/owned 는 건너뛴다)
proven_u8str_view_t ck_name_type_word(const low_cst_t *nd, proven_u8str_view_t nm) {
    proven_u8str_view_t none = { 0 };
    if (!nd || nd->kind == LOW_CST_ATOM) return none;
    for (proven_size_t i = 0; i + 2 < nd->nkids; i++) {
        const low_cst_t *k0 = nd->kids[i];
        bool binder = k0->kind == LOW_CST_ATOM &&
                      (veq(k0->tok.lex, "input") || k0->tok.kw == LOW_KW_LET || k0->tok.kw == LOW_KW_VAR);
        if (!binder || nd->kids[i + 1]->kind != LOW_CST_ATOM || !proven_u8str_view_eq(nd->kids[i + 1]->tok.lex, nm)) continue;
        for (proven_size_t q = i + 2; q < nd->nkids && nd->kids[q]->kind == LOW_CST_ATOM; q++) {
            proven_u8str_view_t w = nd->kids[q]->tok.lex;
            if (veq(w, "mut") || veq(w, "owned") || veq(w, "comptime")) continue;
            return w;
        }
        return none;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        proven_u8str_view_t w = ck_name_type_word(nd->kids[i], nm);
        if (w.size) return w;
    }
    return none;
}
static const low_cst_t *ck_struct_named(proven_u8str_view_t name) {
    if (!g_ck_pr) return NULL;
    for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && f->kids[0]->kind == LOW_CST_ATOM &&
            f->kids[0]->tok.kw == LOW_KW_STRUCT && f->kids[1]->kind == LOW_CST_ATOM &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, name)) return f;
    }
    return NULL;
}
// `send` 의 받는 쪽이 어느 actor 인가 — 이름(입력·지역) 또는 `field <이름> <칸>`(묶음의 칸)
static const low_cst_t *ck_send_target_actor(const low_cst_t *tgt, const low_cst_t *selfform) {
    if (!tgt) return NULL;
    if (tgt->kind == LOW_CST_GROUP && tgt->nkids) tgt = tgt->kids[0];
    if (tgt->kind == LOW_CST_ATOM) {
        proven_u8str_view_t tw = ck_name_type_word(selfform, tgt->tok.lex);
        return tw.size ? ck_actor_named(tw) : NULL;
    }
    if (tgt->kind == LOW_CST_FORM && tgt->nkids == 3 && tgt->kids[0]->kind == LOW_CST_ATOM &&
        veq(tgt->kids[0]->tok.lex, "field") && tgt->kids[1]->kind == LOW_CST_ATOM && tgt->kids[2]->kind == LOW_CST_ATOM) {
        proven_u8str_view_t sw = ck_name_type_word(selfform, tgt->kids[1]->tok.lex);
        const low_cst_t *st = sw.size ? ck_struct_named(sw) : NULL;
        if (!st) return NULL;
        for (proven_size_t i = 0; i + 1 < st->nkids; i++) {
            const low_cst_t *fl = st->kids[i];
            if (fl->kind == LOW_CST_FORM && fl->nkids >= 2 && fl->kids[0]->kind == LOW_CST_ATOM &&
                proven_u8str_view_eq(fl->kids[0]->tok.lex, tgt->kids[2]->tok.lex) && fl->kids[1]->kind == LOW_CST_ATOM)
                return ck_actor_named(fl->kids[1]->tok.lex);
        }
        // 평평한 struct(`struct n . a t . b u . end`)는 칸이 폼이 아닐 수 있다 — 낱말 열에서 찾는다
        for (proven_size_t i = 2; i + 1 < st->nkids; i++)
            if (st->kids[i]->kind == LOW_CST_ATOM && proven_u8str_view_eq(st->kids[i]->tok.lex, tgt->kids[2]->tok.lex) &&
                st->kids[i + 1]->kind == LOW_CST_ATOM)
                return ck_actor_named(st->kids[i + 1]->tok.lex);
    }
    return NULL;
}

static bool ck_alloc_root_is_heap(const low_cst_t *root, const low_cst_t *selfform) {
    if (!root || root->kind != LOW_CST_ATOM) return false;
    proven_u8str_view_t nm = root->tok.lex;
    if (ck_actor_capfield(ck_enclosing_actor(selfform), nm) == 1) return true;
    if (ck_param_cap_kind(selfform, nm, "heap")) return true;
    const low_cst_t *k = ck_region_kind_of(selfform, nm);
    return k && veq(k->tok.lex, "heap");
}

static unsigned walk_effects_in(const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t n,
                                proven_u8str_view_t own, const low_cst_t *selfform) {
    if (!nd) return EFF_NONE;
    unsigned e = EFF_NONE;
    // ★★★ **`method` 로 부른 op 의 효과도 부르는 쪽의 것이다** (정본 §7.1 · §6.11.3 · 결함 노트 #15).
    //   `method s boom` 은 `rect.boom s` 를 부르는 폼인데, 이 워크는 원자 `boom` 만 보았고 표에
    //   있는 이름은 `rect.boom` 이라 **아무것도 못 찾았다** — 순수한 `fn` 이 `panic` 하는 메서드를
    //   불러도 통과했다(직접 부르면 `E-EFFECT-CALC`). 같은 부름이 철자에 따라 다르게 판정됐다.
    //   ★ 수신자의 타입을 알면 `<타입>.<이름>` 하나를 고르고, 모르면 **그 이름의 메서드가 단위에
    //     딱 하나일 때만** 센다 — 지어내지 않는다(여럿이면 어느 것인지 이 층은 모른다).
    //   ☞ CST 는 **평평하다** — `return method s boom .` 은 한 폼이라 `method` 가 머리가 아니다.
    //     그래서 자리를 가리지 않고 훑는다(`ck_capkind_walk` 가 같은 이유로 그렇게 돈다).
    //   ★★ RFC-0152 §8-2 (2026-10-23): «하나일 때만» 은 여럿이면 **아무것도 세지 않았다** — 두 타입이 같은 이름의
    //     메서드를 두면(`pa.boom` 순수 · `pb.boom` panic) 순수한 `fn` 이 panic 하는 쪽을 불러도 통과했다. 이제
    //     수신자 이름의 타입 낱말을 알면 그 타입의 것을, 모르면(타입 매개변수 · 식) **같은 이름 모두의 합**을 센다 —
    //     인스턴스가 고르는 것은 그 합 안에 있으므로 놓치지 않는다(많게 세는 쪽).
    //   ☞ 자리마다 `method <수신자> <이름>` 을 본다. 전엔 첫 `method` 뒤의 낱말을 모두 이름으로 보아, 인자 이름이
    //     메서드 이름과 같으면 그 메서드를 센 것으로 쳤다.
    if (nd->kind == LOW_CST_FORM)
        for (proven_size_t z = 0; z + 2 < nd->nkids; z++) {
            if (nd->kids[z]->kind != LOW_CST_ATOM || nd->kids[z]->tok.kw != LOW_KW_NONE ||
                !veq(nd->kids[z]->tok.lex, "method")) continue;
            const low_cst_t *rv = nd->kids[z + 1], *mk = nd->kids[z + 2];
            if (mk->kind != LOW_CST_ATOM || mk->tok.kw != LOW_KW_NONE) continue;
            proven_u8str_view_t mn = mk->tok.lex;
            proven_u8str_view_t rtw = { 0 };
            if (rv->kind == LOW_CST_ATOM) rtw = ck_name_type_word(selfform, rv->tok.lex);
            unsigned all = EFF_NONE, typed = EFF_NONE;
            proven_size_t ntyped = 0;
            for (proven_size_t i = 0; i < n; i++) {
                proven_u8str_view_t tn = tab[i].name;
                proven_size_t dot = low_view_last(tn, '.');
                if (dot == PROVEN_INDEX_NOT_FOUND) continue;
                proven_u8str_view_t suf = { .ptr = tn.ptr + dot + 1, .size = tn.size - dot - 1 };
                if (!proven_u8str_view_eq(suf, mn)) continue;
                // ★ 2026-11-20 (W-20261120-1030 · RFC-0159) — 처리기가 지은 고르는 op(`<트레이트>__object.<이름>`)은 `method` 로 닿지 않는다:
                //   `object T` 는 타입 인자로 적을 수 없고 지은 구조체는 `satisfies` 를 적지 않아 경계가 거절한다(E-BOUND-UNSAT). 합에 넣으면
                //   트레이트 경계로 부르는 순수한 `fn` 이 `dyn` 을 한다고 거절됐다(E-EFFECT-CALC) — `object` 를 쓰는 단위에서만.
                { bool gen_ = false;
                  for (proven_size_t q = 0; q + 9 <= dot + 1; q++) if (memcmp(tn.ptr + q, "__object.", 9) == 0) { gen_ = true; break; }
                  if (gen_) continue; }
                all |= tab[i].declared;
                // 타입 낱말이 `limb` 이면 `limb.x` · `bigint16.limb.x` 가 맞고 `xlimb.x` 는 아니다 — 낱말 경계로 견준다
                if (rtw.size && dot >= rtw.size && memcmp(tn.ptr + dot - rtw.size, rtw.ptr, rtw.size) == 0 &&
                    (dot == rtw.size || tn.ptr[dot - rtw.size - 1] == '.')) { typed |= tab[i].declared; ntyped++; }
            }
            e |= ntyped ? typed : all;
            z += 2;
        }
    // ★★★ **`task_group` 이 `concurrent` 를 흡수한다 — 멤버가 둘 이상일 때만** (RFC-0071 A5).
    //
    //   `concurrent` 는 *"동료가 돌아야 완결된다"* 는 요구다. 멤버가 **둘 이상인** 그룹은
    //   그 동료를 **자기 안에** 갖고 있으므로 요구가 **그 자리에서 만족된다** — 밖으로 안 샌다.
    //   ⇒ `vm_chan.low` 의 `drive` 는 consumer 와 producer 를 함께 띄우므로 `concurrent` 를
    //     선언할 필요가 없다. **그룹이 답했다.**
    //
    //   ★★★ 그리고 그것이 곧 **멤버가 하나면 데드락**인 이유다 — 아래 `ck_lone_concurrent`.
    //     RFC-0022 D-A 가 어휘 등재의 조건으로 요구한 *"무는 검사"* 가 이것이다.
    if (nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
        veq(nd->kids[0]->tok.lex, "task_group")) {
        for (proven_size_t i = 0; i < nd->nkids; i++) e |= walk_effects_in(nd->kids[i], tab, n, own, selfform);
        if (ck_group_members(nd) >= 2) e &= ~(unsigned)EFF_CONCURRENT;
        return e;
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_NONE && veq(nd->kids[0]->tok.lex, "parallel") &&
        nd->kids[1]->kind == LOW_CST_ATOM && veq(nd->kids[1]->tok.lex, "bulk"))
        e |= EFF_CONCURRENT;
    // ★ RFC-0171 — `parallel do` 의 첫 갈래(펴진 `let` 의 표시, low_par.c)가 그 블록 자리다: 모든 갈래가 끝나야 돌아온다(§10.9 (1))
    if (nd->kind == LOW_CST_FORM && nd->nkids && nd->kids[0]->kind == LOW_CST_ATOM && low_pardo_effect(&nd->kids[0]->tok)) e |= EFF_CONCURRENT;
    // ★★★ **빌트인의 효과를 머리 자리에서만 세고 있었다.**
    //
    //   `if (FORM) e |= builtin_effect(kids[0])` — 즉 **문장의 머리일 때만.**
    //   그래서 식 **안에 중첩된** 효과 있는 빌트인은 **보이지 않았다**:
    //
    //       let work be stack node_id stack_new temp capacity n . . .
    //       effects none .                    ← **거짓말이었다.** stack_new 은 alloc 이다.
    //
    //   그리고 `--check` 는 **초록불**이었다. 효과 계약이 **강제되지 않는 자리**가 있었다.
    //
    //   ★ 이것을 **arity 단일화가 찾았다**: 나무를 세우자 `stack_new` 이 자기 form 의 머리가
    //     되면서 검사에 걸렸고, "평평 vs 나무 진단 동일성" 오라클이 **불일치를 고발했다.**
    //     ⇒ **나무가 옳고 평평한 쪽이 틀렸다.** 이제 **어느 자리에 있든** 센다.
    // ★★★ **효과 낱말이 사용자 op 이름이면, 그 op 의 선언 효과가 진실이다** (거짓양성 방지).
    //   builtin_effect 는 정의 없는 **프리미티브**(print/run/env … 네이티브 내장)를 위한 이름
    //   휴리스틱이다. 그런데 사용자가 `fn run … effects none` 을 정의해도 **호출자에게 IO 를
    //   물렸다**: op 이름 `run` 이 효과 낱말과 겹친다는 이유만으로. `run`·`send` 는 흔한 메서드
    //   이름이라 이 오진은 정당한 프로그램을 막았다. ⇒ 이름이 **op 표에 있으면**(사용자가 정의했으면)
    //   builtin_effect 를 생략한다 — 그 op 의 진짜 효과는 **자기 본문 워크**가 이미 잡는다.
    if (nd->kind == LOW_CST_ATOM && !ck_is_param_name(selfform, nd->tok.lex)) {
        e |= op_declared_q(tab, n, nd->tok.lex, nd->qual_mod, own);
        if (!ck_is_op(tab, n, nd->tok.lex)) e |= builtin_effect(nd->tok.lex);
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
        !ck_is_op(tab, n, nd->kids[0]->tok.lex)) {
        if ((veq(nd->kids[0]->tok.lex, "alloc_bytes") || veq(nd->kids[0]->tok.lex, "@grow_bytes")) && nd->nkids >= 2 &&
            ck_alloc_root_is_heap(nd->kids[1], selfform)) {
            e |= EFF_HEAP;                              // ★ RFC-0112 D2(5) — 자라는 뿌리
            // 머리 원자를 아래 되풀이가 다시 보면 이름 휴리스틱이 `alloc` 을 더한다 — 건너뛴다.
            for (proven_size_t i = 1; i < nd->nkids; i++) e |= walk_effects_in(nd->kids[i], tab, n, own, selfform);
            return e;
        } else
            e |= builtin_effect(nd->kids[0]->tok.lex);
    }
    // ★★★ **asm 문장은 `unsafe` 를 한다** (RFC-0042 D11) — 안 세면 도구가 **자기 자신과 모순**한다:
    //   `ck_asm` 은 `effects unsafe` 를 **요구**하는데(E-ASM-NOEFFECT) 여기서 안 세면 같은 줄이
    //   *"선언했는데 안 한다"*(W-EFFECT-OVER)로 경고된다. 둘 중 하나는 반드시 거짓말이다.
    if (nd->kind == LOW_CST_FORM && nd->nkids > 0 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_NONE && veq(nd->kids[0]->tok.lex, "asm"))
        e |= EFF_UNSAFE;
    // ★★★ **`order release` 의 `release` 는 호출이 아니다 — 메모리 순서 낱말이다.**
    //
    //   이 함수는 *"op 표에 있는 이름의 ATOM 을 보면 그 op 의 선언 효과를 합친다"* 로 도는데
    //   (위 250~253), 원자 연산의 순서 낱말(`relaxed`·`acquire`·`release`·`acq_rel`·`seq_cst`)도
    //   그냥 ATOM 이다. 그래서 **`release` 라는 이름의 op 이 단위 안에 있으면**
    //   `atomic_store … order release .` 이 그 op 을 부른 것으로 세어졌다:
    //
    //       lib/pool.low   export proc release … effects state .
    //       lib/spsc.low   … effects atomic .  do  atomic_store ctl 1 nx order release .
    //       ⇒ `use pool` + `use spsc` 두 줄이면 **E-EFFECT**(state 가 atomic 을 넘는다).
    //
    //   ★ 그리고 **코드젠은 옳았다** — 방출된 C 는 여전히 `memory_order_release` 다(실측).
    //     즉 도구의 두 반쪽이 같은 토큰을 **다르게** 읽고 있었고, 검사기 쪽만 틀렸다:
    //     **초록이어야 할 프로그램에 빨간불**(거짓양성). 그래서 두 모듈이 공존 못 했다.
    //   ☞ 이것은 위 244 의 교훈과 **같은 병의 두 번째 얼굴**이다(효과 낱말이 사용자 op 이름과
    //     겹치는 경우). 거기서는 빌트인 휴리스틱을 껐고, 여기서는 **문법 자리**를 존중한다.
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        if (i + 1 < nd->nkids && nd->kids[i]->kind == LOW_CST_ATOM && nd->kids[i]->tok.kw == LOW_KW_NONE &&
            veq(nd->kids[i]->tok.lex, "parallel") && nd->kids[i + 1]->kind == LOW_CST_ATOM &&
            veq(nd->kids[i + 1]->tok.lex, "bulk"))
            e |= EFF_CONCURRENT;
        if (i + 1 < nd->nkids && nd->kids[i]->kind == LOW_CST_ATOM &&
            nd->kids[i]->tok.kw == LOW_KW_NONE && veq(nd->kids[i]->tok.lex, "order") &&
            nd->kids[i + 1]->kind == LOW_CST_ATOM) {
            i++;                 // 순서 낱말을 건너뛴다 — 이름이 아니라 **문법 자리**다
            continue;
        }
        // ★★★★ WO-0213 — `send <받는 쪽> <메시지>`: 받는 쪽의 **타입**으로 처리기를 찾아 그 효과를 싣는다.
        //   전엔 메시지 이름을 op 표에서 **이름으로** 찾아 첫 일치를 썼다 — 한 모듈에 `reserve` 를 가진 actor 가
        //   여럿이면(범프 · 힙) 남의 효과를 읽었고, 힙 얼로케이터로 단형화한 인스턴스가 `heap` 을 «안 한다» 고 했다.
        if (i + 2 < nd->nkids && nd->kids[i]->kind == LOW_CST_ATOM && nd->kids[i]->tok.kw == LOW_KW_SEND &&
            nd->kids[i + 2]->kind == LOW_CST_ATOM) {
            const low_cst_t *act = ck_send_target_actor(nd->kids[i + 1], selfform);
            const low_cst_t *h = act ? ck_actor_proc(act, nd->kids[i + 2]->tok.lex) : NULL;
            if (h) {
                bool fd = false;
                e |= EFF_STATE | decl_effect(h, &fd);
                e |= walk_effects_in(nd->kids[i + 1], tab, n, own, selfform);
                i += 2;
                continue;
            }
        }
        // ★ RFC-0112 D2(5) — 평평한 자리의 `alloc_bytes <뿌리>`: 뿌리가 힙이면 `alloc` 이 아니라 `heap` 이다.
        if (i + 1 < nd->nkids && nd->kids[i]->kind == LOW_CST_ATOM && (veq(nd->kids[i]->tok.lex, "alloc_bytes") || veq(nd->kids[i]->tok.lex, "@grow_bytes")) &&
            !ck_is_op(tab, n, nd->kids[i]->tok.lex) && ck_alloc_root_is_heap(nd->kids[i + 1], selfform)) {
            e |= EFF_HEAP;
            continue;
        }
        e |= walk_effects_in(nd->kids[i], tab, n, own, selfform);
    }
    return e;
}

unsigned ck_walk_effects(const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t n) {
    proven_u8str_view_t none = { 0 };
    return walk_effects_in(nd, tab, n, none, NULL);   // 문맥이 없는 자리 — 전과 같이 첫 일치
}


// ★★★ **핸들러가 자기 actor 의 상태 필드를 쓰는가** (EFF_STATE 판별용). actor 의 BLOCK 에서 상태
//   필드 이름들을 모으고, body 에 `set <그 이름> …` 또는 `set (index <그 이름> …) …` 가 있으면 참.
bool ck_name_is_state_field(const low_cst_t *actor_blk, proven_u8str_view_t nm) {
    if (!actor_blk) return false;
    for (proven_size_t i = 0; i < actor_blk->nkids; i++) {
        const low_cst_t *sf = actor_blk->kids[i];
        if (sf->kind != LOW_CST_FORM || !sf->nkids || sf->kids[0]->kind != LOW_CST_ATOM) continue;
        if (sf->kids[0]->tok.kw != LOW_KW_STATE) continue;
        const low_cst_t *sb = (sf->kids[sf->nkids-1]->kind == LOW_CST_BLOCK) ? sf->kids[sf->nkids-1] : NULL;
        if (!sb) continue;
        for (proven_size_t q = 0; q < sb->nkids; q++) {
            const low_cst_t *fl = sb->kids[q];
            if (fl->kind == LOW_CST_FORM && fl->nkids && fl->kids[0]->kind == LOW_CST_ATOM &&
                proven_u8str_view_eq(fl->kids[0]->tok.lex, nm)) return true;
        }
    }
    return false;
}
static const low_cst_t *ck_place_root(const low_cst_t *a) {   // `field b x` · `subslice m …` · `idx m i` → b · m
    while (a && a->kind != LOW_CST_ATOM) {
        if (a->nkids == 1) a = a->kids[0];
        else if (a->kind == LOW_CST_FORM && a->nkids >= 2 && a->kids[0]->kind == LOW_CST_ATOM &&
                 (veq(a->kids[0]->tok.lex, "field") || veq(a->kids[0]->tok.lex, "subslice") || veq(a->kids[0]->tok.lex, "idx") ||
                  veq(a->kids[0]->tok.lex, "index") || veq(a->kids[0]->tok.lex, "mut_ref"))) a = a->kids[1];
        else return NULL;
    }
    return a;
}
static bool ck_handler_writes_state(const low_cst_t *nd, const low_cst_t *actor_blk, const low_opinfo_t *tab, proven_size_t n) {
    if (!nd) return false;
    // ★ 2026-12-28 — 상태 칸을 다른 op 의 `mut` 입력에 넘기는 것도 쓰기다. 전에는 세지 않아서, 그렇게 상태를 바꾸는 처리기가
    //   `effects none` 으로 통과했고 `effects state` 라고 바로 적으면 도리어 경고를 받았다.
    for (proven_size_t z = 0; nd->kind == LOW_CST_FORM && z + 1 < nd->nkids; z++) {
        if (nd->kids[z]->kind != LOW_CST_ATOM) continue;
        const low_opinfo_t *ce = ck_find_callee_at(tab, n, nd->kids[z]);
        if (!ce || !ce->form || ce->is_handler) continue;
        const low_op_header_t h = low_op_header(ce->form);
        for (proven_size_t q = 0; q < h.np && z + 1 + q < nd->nkids; q++) {
            if (!ck_param_mutq(ce->form, &h, q)) continue;
            const low_cst_t *r = ck_place_root(nd->kids[z + 1 + q]);
            if (r && ck_name_is_state_field(actor_blk, r->tok.lex)) return true;
        }
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_SET) {
        const low_cst_t *tgt = nd->kids[1];
        while (tgt && (tgt->kind == LOW_CST_GROUP || tgt->kind == LOW_CST_FORM) && tgt->nkids == 1) tgt = tgt->kids[0];
        // `set <name> …`
        if (tgt && tgt->kind == LOW_CST_ATOM && ck_name_is_state_field(actor_blk, tgt->tok.lex)) return true;
        // `set (index <name> i) …` / `set (field <name> f) …`
        if (tgt && tgt->kind == LOW_CST_FORM && tgt->nkids >= 2 && tgt->kids[1]->kind == LOW_CST_ATOM &&
            ck_name_is_state_field(actor_blk, tgt->kids[1]->tok.lex)) return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_handler_writes_state(nd->kids[i], actor_blk, tab, n)) return true;
    return false;
}

// ★ 2026-09-14 — 지금 검사 중인 최상위 폼. 노드를 모르는 `emit()` 도 그 줄이 이 폼 안이면 **파일을 싣는다**.
const low_cst_t *ck_cur_form;
void ck_emit(low_check_result_t *out, const char *code, const char *msg, proven_u32 line) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = line, .col = 0,
                     .file = low_cst_file_for_line(ck_cur_form, line) };
    (void)proven_array_push(&out->diags, &d);
    out->ok = false;
}
// ★★★ **자리를 아는 진단은 파일도 말한다** (단계 V). 한 단위가 여러 파일이고 줄은 파일마다
//   1 부터 다시 시작하므로, 노드를 손에 쥔 자리에서는 그 노드의 파일을 함께 싣는다.
//   ☞ 노드를 모르는 자리는 여태처럼 `emit()` 을 쓴다 — **없는 것을 지어내지 않는다.**
void ck_emit_at(low_check_result_t *out, const char *code, const char *msg,
                    const low_cst_t *nd) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg,
                     .line = nd ? nd->line : 0, .col = nd ? nd->col : 0,
                     .file = nd ? nd->file : NULL };
    // ★ 같은 코드가 **같은 자리**에 바로 앞에 이미 있으면 다시 내지 않는다(2026-09-29). `be lit <T> …` 는
    //   선언 타입으로 리터럴의 타입 노드를 **복사**해 쓰므로(RFC-0132 §13.1), 그 낱말을 보는 검사가 같은 자리를
    //   두 번 짚었다(실측: E-USE-ALIASED 가 9:16 에 둘).
    if (out->diags.len && nd) {
        const low_diag_t *pv = (const low_diag_t *)out->diags.data + out->diags.len - 1;
        if (pv->code == code && pv->line == d.line && pv->col == d.col && pv->file == d.file) { out->ok = false; return; }
    }
    (void)proven_array_push(&out->diags, &d);
    out->ok = false;
}
// ★ same as emit(), plus a STABLE repair id (REQ-0003). Use only where the fix is unambiguous
//   from the emit site's context — the id is a machine contract, not a hint that might be wrong.
void ck_emit_r(low_check_result_t *out, const char *code, const char *msg,
                   const char *repair, proven_u32 line) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = line, .col = 0,
                     .repair = repair, .file = low_cst_file_for_line(ck_cur_form, line) };
    (void)proven_array_push(&out->diags, &d);
    out->ok = false;
}
// 경고는 ok 를 깨지 않는다 — 그러나 **보인다.** 조용히 무시하는 것이 죄다.
void ck_warn(low_check_result_t *out, const char *code, const char *msg, proven_u32 line) {
    low_diag_t d = { .sev = LOW_SEV_WARNING, .code = code, .msg = msg, .line = line, .col = 0,
                     .file = low_cst_file_for_line(ck_cur_form, line) };
    (void)proven_array_push(&out->diags, &d);
}
// ★★★★ **경고도 파일을 말한다** (2026-09-06). `emit_at` 이 오류에 대해 하던 일을 경고에도.
//   한 단위는 `use` 로 딸려 온 파일을 함께 검사하고 **줄 번호는 파일마다 1 부터** 다시 센다.
//   그래서 «75 번 줄» 이라는 경고가 **어느 파일의 75 번 줄인지** 알 수 없었고, 분류 도구가
//   *"가장 가까운 앞선 머리"* 로 짐작해야 했다(그리고 틀릴 수 있었다).
//   ☞ *줄만 있는 자리는 파일이 하나일 때만 자리다. 단위가 여럿이면 그것은 자리가 아니라 힌트다.*
void ck_warn_at(low_check_result_t *out, const char *code, const char *msg,
                    const low_cst_t *nd) {
    low_diag_t d = { .sev = LOW_SEV_WARNING, .code = code, .msg = msg,
                     .line = nd ? nd->line : 0, .col = nd ? nd->col : 0,
                     .file = nd ? nd->file : NULL };
    (void)proven_array_push(&out->diags, &d);
}

// ★★★ **`.head` 는 검사되는 주장이다.**
//
//   `.name` 은 *"이 이름은 머리다(적용이다)"* 라고 **말한다.** 말했으면 **확인해야 한다** —
//   확인하지 않는 주장은 이 저장소가 평생 쫓는 바로 그것(검사되지 않는 중복)이다.
//
//   전엔 거짓 표시가 **오진**을 냈다: `.a 5`(a 는 지역) → **"extra operands"**.
//   진짜 이유는 *"a 를 머리라 했는데 a 는 op 이 아니다"* 다. (교훈 5 — 오진이 최악이다.)
static void ck_head_claims(low_check_result_t *out, const low_cst_t *nd,
                           const low_opinfo_t *tab, proven_size_t nops) {
    if (!nd) return;
    // ★ **저자가 `.head` 라고 주장한 것만** 검사한다. 정규화가 만든 괄호는 이미 아는 머리다.
    if (nd->kind == LOW_CST_GROUP && nd->synth && nd->tok.kind == LOW_TOK_HEAD &&
        nd->nkids == 1 &&
        nd->kids[0]->kind == LOW_CST_FORM && nd->kids[0]->nkids &&
        nd->kids[0]->kids[0]->kind == LOW_CST_ATOM) {
        proven_u8str_view_t h = nd->kids[0]->kids[0]->tok.lex;
        bool known = low_ir_is_builtin_name(h);
        for (proven_size_t i = 0; i < nops && !known; i++)
            if (proven_u8str_view_eq(tab[i].name, h)) known = true;
        if (!known && !low_is_clause_word(h))
            emit(out, "E-HEAD-NOT-AN-OP",
                 "`.name` says THIS NAME IS A HEAD (an application) — but this name is not an op "
                 "and not a builtin. A head marker is a CLAIM, and a claim that is not checked is "
                 "the defect this language exists to remove. (If you meant the value, drop the dot.)",
                 nd->kids[0]->kids[0]->tok.line);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_head_claims(out, nd->kids[i], tab, nops);
}

// ★★★ **이름은 맨 식별자다** (사용자 결정, 2026-07-14).
//
//   *"모듈 이름, 구조체 이름 모두 변수랑 똑같은 제한조건을 걸어요.
//     타 언어처럼 http.java.module.subsystem 이런거 안 씁니다.
//     쓸려면 http_java_module_subsystem 이렇게 쓰라고 합시다."*
//
//   ★ 그리고 이것이 **모든 모호함을 한 번에 없앤다.**
//     다단계 경로가 없으면 `a.b.c` 가 무엇인지 물을 일이 **아예 없다.**
//     붙임 점의 뜻이 **정확히 둘**로 닫힌다:
//
//         value.field     **필드 접근**  (왼쪽이 값)
//         Type.op         **연관 op**    (왼쪽이 타입)   ← **딱 한 겹**
//
//   ⇒ 선언되는 이름은 **전부 맨 식별자**다. 유일한 예외가 op 의 `Type.op` 이고,
//     그 `Type` 은 **선언된 타입이어야** 한다. 그것 말고는 점이 든 이름이 없다.
static bool ck_has_dot(proven_u8str_view_t v) {
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == (proven_u8)'.') return true;
    return false;
}
static proven_u8str_view_t ck_before_dot(proven_u8str_view_t v) {
    for (proven_size_t i = 0; i < v.size; i++)
        if (v.ptr[i] == (proven_u8)'.') return (proven_u8str_view_t){ .ptr = v.ptr, .size = i };
    return v;
}
static proven_size_t ck_ndots(proven_u8str_view_t v) {
    proven_size_t n = 0;
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == (proven_u8)'.') n++;
    return n;
}
// ★ 식별자 규칙 (RFC-0011, 2026-07-25) — 모든 선언 이름 공통.
static void ck_ident_rules(low_check_result_t *out, proven_u8str_view_t nm, proven_u32 line) {
    // 홑 `_` = match wildcard 예약 → 선언 이름 금지 (§2.5).
    if (nm.size == 1 && nm.ptr[0] == (proven_u8)'_') {
        emit(out, "E-NAME-WILDCARD",
             "a lone `_` is the match WILDCARD, not a name — it cannot be declared. Give it a real "
             "name (a single leading `_` like `_x` is fine; a bare `_` is only for `case _`) (RFC-0011)",
             line);
        return;
    }
    // `__` 접두 = 컴파일러/벤더 예약 → 사용자 선언 하드거부 (위장 방지·미래충돌 없음, C `__` 관례 동형).
    if (nm.size >= 2 && nm.ptr[0] == (proven_u8)'_' && nm.ptr[1] == (proven_u8)'_') {
        emit(out, "E-NAME-VENDOR-RESERVED",
             "a name beginning with `__` is RESERVED for the compiler and library vendors — user code "
             "may not declare it. This is a guarantee, not a convention: `__x` always means internal, so "
             "nothing can masquerade as a builtin. Use a single leading `_` or none (RFC-0011)",
             line);
    }
}

void ck_plain_name(low_check_result_t *out, proven_u8str_view_t nm, const char *what,
                          proven_u32 line) {
    ck_ident_rules(out, nm, line);
    if (!ck_has_dot(nm)) return;
    emit(out, "E-NAME-DOTTED",
         "a declared name must be a PLAIN identifier — no dots. There are no multi-level "
         "namespaces in this language: if you want a hierarchy in the name, write it with "
         "underscores (`http_java_module_subsystem`), not dots. The glued dot means exactly "
         "TWO things and nothing else: `value.field` (access) and `Type.op` (a type's op)",
         line);
    (void)what;
}


typedef struct { const char *name; const char *const *eff; proven_size_t n; } ck_tier_t;
/* ★ 등급표는 위 `LOW_EFFECT_WORDS` 에서 **골라 만든다** — 손으로 두 번 적지 않는다.
 *   각 표는 「그 등급 이하가 감당하는 낱말」이다(누적). 낱말 하나를 늘리면 이 넷이
 *   저절로 따라오므로, 한쪽만 자라 갈리는 일이 없다. */
#define LOW_EFF_AT0_0(w) w,
#define LOW_EFF_AT0_1(w)
#define LOW_EFF_AT0_2(w)
#define LOW_EFF_AT0_3(w)
#define LOW_EFF_AT1_0(w) w,
#define LOW_EFF_AT1_1(w) w,
#define LOW_EFF_AT1_2(w)
#define LOW_EFF_AT1_3(w)
#define LOW_EFF_AT2_0(w) w,
#define LOW_EFF_AT2_1(w) w,
#define LOW_EFF_AT2_2(w) w,
#define LOW_EFF_AT2_3(w)
#define LOW_EFF_PICK0(w, t) LOW_EFF_AT0_##t(w)
#define LOW_EFF_PICK1(w, t) LOW_EFF_AT1_##t(w)
#define LOW_EFF_PICK2(w, t) LOW_EFF_AT2_##t(w)
#define LOW_EFF_PICK3(w, t) w,
static const char *const CK_T0[] = { LOW_EFFECT_WORDS(LOW_EFF_PICK0) };
static const char *const CK_T1[] = { LOW_EFFECT_WORDS(LOW_EFF_PICK1) };
static const char *const CK_T2[] = { LOW_EFFECT_WORDS(LOW_EFF_PICK2) };
static const char *const CK_T3[] = { LOW_EFFECT_WORDS(LOW_EFF_PICK3) };
static const ck_tier_t CK_TIERS[] = {
    { "t0", CK_T0, sizeof CK_T0 / sizeof *CK_T0 },
    { "t1", CK_T1, sizeof CK_T1 / sizeof *CK_T1 },
    { "t2", CK_T2, sizeof CK_T2 / sizeof *CK_T2 },
    { "t3", CK_T3, sizeof CK_T3 / sizeof *CK_T3 },
};


static void ck_tier(low_check_result_t *out, const low_parse_result_t *pr) {
    const ck_tier_t *t = NULL;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0])) continue;
        if (!veq(f->kids[0]->tok.lex, "build") || !ck_atom(f->kids[1])) continue;
        if (!veq(f->kids[1]->tok.lex, "tier") || !ck_atom(f->kids[2])) continue;
        for (proven_size_t q = 0; q < sizeof CK_TIERS / sizeof *CK_TIERS; q++)
            if (veq(f->kids[2]->tok.lex, CK_TIERS[q].name)) t = &CK_TIERS[q];
        if (!t)
            emit(out, "E-BUILD-TIER",
                 "the concurrency TIER is a closed set: t0 (cooperative floor · ATtiny · bare) · "
                 "t1 (small · Cortex-M) · t2 (rtos) · t3 (hosted · OS). The tier says what the "
                 "HARDWARE CAN CARRY, and effects the tier cannot carry are REFUSED (RFC-0039 D4)",
                 f->line);
    }
    if (!t) return;              // 선언 안 하면 아무것도 안 막는다 (기본 = 호스트)

    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        low_op_header_t h = low_op_header(f);
        for (proven_size_t j = h.eff_s; j < h.eff_e; j++) {
            if (!ck_atom(f->kids[j])) continue;
            proven_u8str_view_t e = f->kids[j]->tok.lex;
            if (!effect_word_known(e)) continue;                 // E-EFFECT-UNDEF 가 따로 잡는다
            bool ok = false;
            for (proven_size_t q = 0; q < t->n; q++) if (veq(e, t->eff[q])) ok = true;
            if (!ok)
                emit(out, "E-TIER-EFFECT",
                     "this effect is not available at the declared concurrency TIER. The tier says "
                     "what the HARDWARE CAN CARRY — a thread pool on an ATtiny is not a runtime "
                     "problem, it is a COMPILE ERROR (RFC-0039 D4). And because effects PROPAGATE "
                     "along the call chain, the refusal lands where you CALL it, not at link time",
                     f->kids[j]->tok.line ? f->kids[j]->tok.line : f->line);
        }
    }
}

// ★★★ RFC-0057 — **하나의 정규화된 의미 요약.** 검사기·문서·감사가 이것만 부른다.
//   (효과 추론이 세 곳에 흩어져 각자 다른 낱말을 알았다. 문서는 `print` 둘만 알아서,
//    검사기가 거절하는 op 을 **"효과 없음"** 이라 적었다. 경로가 갈리면 하나는 반드시 썩는다.)
const char *low_effect_bit_name(unsigned bit) {
    switch (bit) {
        case EFF_IO:     return "io";
        case EFF_ALLOC:  return "alloc";
        case EFF_HEAP:   return "heap";
        case EFF_STATE:  return "state";
        case EFF_PANIC:  return "panic";
        case EFF_UNSAFE: return "unsafe";
        case EFF_ATOMIC: return "atomic";
        case EFF_CONCURRENT: return "concurrent";
        case EFF_WAIT:   return "wait";
        case EFF_LOCK:   return "lock";
        case EFF_DEVICE: return "device";
        case EFF_PAGEFAULT: return "page_fault";
        case EFF_BLOCKING:  return "blocking";
        case EFF_CANCEL: return "cancel";
        case EFF_DETACH: return "detach";
        case EFF_DYN:    return "dyn";
        default:         return "none";
    }
}
low_op_summary_t low_op_summary(const low_parse_result_t *pr, const low_cst_t *f) {
    low_op_summary_t s = { 0 };
    if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM)
        return s;
    low_kw_t kw = f->kids[0]->tok.kw;
    if (kw != LOW_KW_FN && kw != LOW_KW_PROC) return s;
    s.is_calc = (kw == LOW_KW_FN);

    bool found = false;
    unsigned de = decl_effect(f, &found);
    s.declared = s.is_calc ? EFF_NONE
               : (found ? de : (EFF_IO | EFF_ALLOC | EFF_STATE | EFF_PANIC | EFF_UNSAFE));
    if (s.is_calc && found) s.declared = de;   // fn 의 선언은 그대로 보고한다(위반은 따로 잡는다)

    // 호출을 타고 전파되는 실제 효과 — op 표가 필요하다(같은 규칙, 같은 코드).
    const low_cst_t *body = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK)
                              ? f->kids[f->nkids - 1] : NULL;
    if (pr && body) {
        low_opinfo_t tab[256]; proven_size_t n = 0;
        for (proven_size_t i = 0; i < pr->nforms && n < 256; i++) {
            const low_cst_t *g = pr->forms[i];
            if (g->kind != LOW_CST_FORM || g->nkids < 2 || g->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t k2 = g->kids[0]->tok.kw;
            if (k2 != LOW_KW_FN && k2 != LOW_KW_PROC) continue;
            bool f2 = false; unsigned d2 = decl_effect(g, &f2);
            bool c2 = (k2 == LOW_KW_FN);
            tab[n].name = g->kids[1]->tok.lex;
            tab[n].is_calc = c2;
            tab[n].declared = c2 ? EFF_NONE
                                 : (f2 ? d2 : (EFF_IO | EFF_ALLOC | EFF_STATE | EFF_PANIC | EFF_UNSAFE));
            tab[n].form = g;
            tab[n].body = (g->kids[g->nkids - 1]->kind == LOW_CST_BLOCK)
                            ? g->kids[g->nkids - 1] : NULL;
            n++;
        }
        s.actual = walk_effects(body, tab, n);

        // ★ 호출자에게 보이는 쓰기 — `mut` 파라미터에 쓰는가(관측적 순수성의 가르는 선).
        for (proven_size_t j = 2; j + 2 < f->nkids && !s.writes_caller; j++) {
            if (f->kids[j]->kind != LOW_CST_ATOM || !veq(f->kids[j]->tok.lex, "input")) continue;
            if (f->kids[j + 1]->kind != LOW_CST_ATOM) continue;
            bool is_mut = false;
            for (proven_size_t q = j + 2; q < f->nkids && f->kids[q]->kind == LOW_CST_ATOM; q++) {
                proven_u8str_view_t w = f->kids[q]->tok.lex;
                if (low_is_clause_word(w)) break;       // ★ 2026-09-15 — `output` 이 앞으로 가서 뒤따르는 절이 무엇이든 멈춘다
                if (veq(w, "mut") || veq(w, "mut_ref")) { is_mut = true; break; }
            }
            if (is_mut && ck_writes_place(body, f->kids[j + 1]->tok.lex)) s.writes_caller = true;
        }
    }
    return s;
}

// ★★ 2026-07-13 에 없앤 여섯 낱말 — 그리고 **왜** 없앴는지, **무엇으로 바꿔 쓰는지.**
static const struct { const char *word; const char *why; } CK_REMOVED[] = {
    // ★ RFC-0132 L1 (2026-09-29, 소유자 «make 보다는 lit 가 낫겠어요»): 값 리터럴의 머리는 `lit` 하나다.
    { "index", "`index` is now `idx` (RFC-0132 §6): read `idx a 3`, write `set (idx a 3) v .`. Copying the contents "
              "of one slice into another is `copy <to> <from> .` — `lowentc --fmt` rewrites the old spelling" },
    { "make", "`make` is now `lit` (RFC-0132): one head for every literal value — `lit point do x 1 . y 2 . end`. "
              "Write `lit`" },
    // ★★★ `fn`/`proc` → `fn`/`proc` (RFC-0082). "op" 은 **원시 연산**(add/len, RFC-0016)을
    //   가리키던 낱말인데 정의 키워드도 "op" 이라 **한 낱말에 두 뜻**이었다(§2.5 위반). 또 proc 은
    //   함수가 아니다(효과) — `proc` 이 그것을 정직히 말한다. 순수/효과 1비트는 fn/proc 로 유지.
    { "calcop", "`calcop` is now `fn` (RFC-0082). A pure calculation IS a function, so it is called what "
                "it is — and 'op' now means only a primitive operation (add/len). Write `fn`." },
    { "procop", "`procop` is now `proc` (RFC-0082). A procedure with effects is NOT a mathematical "
                "function, so it is not called `fn`; it is `proc`. The pure/effect bit stays in the name. "
                "Write `proc`." },
    // ★★★ `local` 은 **"기본값" 의 동의어**였다 (2026-07-14, 사용자 결정).
    //   가시성이 강제되기 전에는 아무 뜻도 없었고, 강제한 **뒤에도** 아무 뜻이 없었다:
    //   **`export` 가 아닌 모든 것이 이미 비공개**다. `local` 은 그것을 **한 번 더 말할 뿐**이다.
    //   §2.5 는 동의어를 금지한다 — `give`(=return) · `;`(=.) · `\`(=줄잇기) 를 지운 그 이유다.
    { "local", "`local` said what the DEFAULT already says: everything that is not `export`ed is "
               "private. It bought nothing — and a word that buys nothing still costs the spelling "
               "in every namespace (P1: keep the vocabulary small and orthogonal). Just drop it" },
    { "is",   "`is` was DECORATION — nothing ever read it (`type h zzz u8 .` used to check clean). "
              "Write `type <name> <type> .`" },
    { "as",   "`as` carried no weight anywhere it appeared: `use M as N` was never enforced, and a "
              "block label `do as <name>` was parsed and THROWN AWAY. Write `use <module> .`" },
    { "give", "`give` was an exact SYNONYM of `return` — both returned the same value — and "
              "Lowent forbids synonyms. (The spec meant it as a block's tail VALUE, but "
              "blocks are not values yet. When expression-oriented blocks land, it comes back.) "
              "Write `return`" },
    { "fail", "`fail` is not in the spec's vocabulary AT ALL — it only survived inside the old "
              "tree-walking interpreter, which is gone. Write `return error <variant>` or `panic`" },
    { "unit", "the spec calls it `void`, the tool called it `unit` — one meaning, two spellings. "
              "Write `void`" },
    // ★★ 2026-07-13 (2차)
    { "to",   "infix access is gone. `a to b` meant EXACTLY what `field a b` means — access had "
              "FOUR spellings for one meaning (prefix · `to` · `in` · the glued dot), and they had "
              "already DIVERGED: the glued dot could not index. Write `field a b` / `idx a i` — the glued "
              "dot (`a.b`) is refused too (`E-FIELD-GLUED`). (`send` now reads `send <actor> <message> [args…]` — "
              "the actor comes FIRST, because a message IS an op call and the instance IS its first "
              "parameter)" },
    { "in",   "`in` is gone. In a loop write `for <name> <slice> do` — the slice follows the name and "
              "`do` marks the body, so `in` carried nothing. As access, `b in a` was a reverse spelling "
              "of `field a b`: write `field a b` / `idx a i` (the glued dot `a.b` is refused too, "
              "`E-FIELD-GLUED`)" },
    { "loop", "`loop` was an exact SYNONYM of `while true .` — Lowent forbids synonyms. "
              "Write `while true do … end`" },
    { "when", "`when` is gone. The `errors` clause now takes ONE error per clause — "
              "`errors <variant> [<condition>] .` — so its arity is FIXED (1 or 2) and no marker is "
              "needed. `when` only existed because the clause was VARIADIC: `errors a b .` already "
              "meant TWO variants, so `errors a <condition>` could not be told apart from it by "
              "arity alone. (Parentheses could not settle it either: in this language parens are "
              "DECORATION — the formatter adds and removes them — and decoration cannot carry "
              "meaning.) Write `errors too_short lt (len data) 4 .` and put each error on its own "
              "clause" },
    { "on",   "`on` is gone. Being INSIDE an actor block already means \"this is a message "
              "handler\" — so `on` said nothing that the block did not. And it did REAL harm: it "
              "bypassed the pure/procedural bit. The IR decides purity by `kw != proc`, so an "
              "`on` handler counted as PURE — a handler that MUTATES the actor's state could "
              "declare `effects none` and nobody objected (a `fn` writing a caller's buffer is "
              "caught by E-EFFECT-PURITY; this was not). RFC-0046 removed the bare-`op` default "
              "precisely so the 1 bit is ALWAYS stated. Write `proc` (it mutates state) or "
              "`fn` (it only reads)" },
};

// ★ RFC-0142 — 표면을 내리는 단계(`low_closer.c`)도 버린 낱말을 같은 말로 거절한다. 표는 여기 하나다.
const char *low_removed_word_why(proven_u8str_view_t w) {
    for (proven_size_t i = 0; i < sizeof CK_REMOVED / sizeof CK_REMOVED[0]; i++) {
        proven_size_t n = strlen(CK_REMOVED[i].word);
        if (w.size == n && memcmp(w.ptr, CK_REMOVED[i].word, n) == 0) return CK_REMOVED[i].why;
    }
    return NULL;
}
static void ck_removed_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) {
        // ★★ **이름 자리에서만 본다.** 이 검사는 낱말이 **어휘로 쓰였는가**를 묻는데,
        //   전엔 토큰 **종류를 안 보고 렉심만** 비교했다 ⇒ 문자열 리터럴 `"on"`·`"give"` 가
        //   제거된 키워드 사용으로 **오탐**됐다(2026-07-19 실측: `return len "on" .` 이 거절됨).
        //   `rem[^\n]*` 가 낱말 경계를 안 봐서 `remove` 를 주석으로 삼킨 것과 **같은 부류**다:
        //   *무엇에 대한 텍스트인지 안 보고 텍스트만 보는 검사.*
        //   ★ 문자열을 실제로 쓰는 픽스처가 없어서 여태 **닿지 않았다** — 픽스처의 모양이
        //     감사의 시야다(교훈 6). 이스케이프·텍스트 리터럴을 닫고 나서야 드러났다.
        if (nd->tok.kind != LOW_TOK_IDENT) return;
        for (proven_size_t i = 0; i < sizeof CK_REMOVED / sizeof CK_REMOVED[0]; i++)
            if (veq(nd->tok.lex, CK_REMOVED[i].word))
                emit(out, "E-VOCAB-REMOVED", CK_REMOVED[i].why, nd->tok.line);
        return;
    }
    bool in_case = (nd->kind == LOW_CST_FORM && nd->nkids >= 1 &&
                    nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_CASE);
    // ★ import 별칭 `use X from "path" as Y .` 의 `as` 는 **제거된 낱말이 아니라 별칭 표식**이다
    //   (RFC-0011, 2026-07-25). `as` 는 어휘에서 다른 뜻이 없으므로(§2.5 위반 아님) `use` 폼 안에서만
    //   재사용한다 — `to`/`when` 이 케이스 arm 에서 재사용되는 것과 같은 규율.
    bool in_use = (nd->kind == LOW_CST_FORM && nd->nkids >= 1 &&
                   nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_USE);
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        if (in_use && nd->kids[i]->kind == LOW_CST_ATOM && veq(nd->kids[i]->tok.lex, "as"))
            continue;
        // ★ MM4 — 범위 패턴 `case lo to hi .` 의 `to` 는 **제거된 infix-access 가 아니라 범위
        //   표식**이다. `to` 는 지금 어휘에서 다른 뜻이 없으므로(§2.5 위반 아님) 범위에 재사용한다 —
        //   그러나 그 자리(케이스 arm 의 kids[2], 양옆이 정수 리터럴)에서만 어휘 검사를 면제한다.
        if (in_case && i == 2 && nd->nkids >= 4 &&
            nd->kids[2]->kind == LOW_CST_ATOM && veq(nd->kids[2]->tok.lex, "to") &&
            nd->kids[1]->kind == LOW_CST_ATOM && nd->kids[3]->kind == LOW_CST_ATOM &&
            ck_is_int_lit(nd->kids[1]->tok.lex) && ck_is_int_lit(nd->kids[3]->tok.lex))
            continue;
        // ★ MM6 — 가드 `case p when c .` 의 `when` 은 **제거된 errors-절 낱말이 아니라 가드 표식**이다.
        //   `when` 도 어휘에서 다른 뜻이 없으므로 가드에 재사용하되 **케이스 arm 의 구분자 자리**에서만
        //   면제한다(가드 식 `c` 안의 다른 제거 낱말은 그대로 검사된다 — 구분자 원자 하나만 건너뛴다).
        if (in_case && nd->kids[i]->kind == LOW_CST_ATOM && veq(nd->kids[i]->tok.lex, "when"))
            continue;
        // ★★ RFC-0113 O5 (소유자 2026-10-02) — `not is_some x` 와 `is_none x` 는 한 뜻 두 철자였다. `is_none` 하나로.
        if (nd->kids[i]->kind == LOW_CST_ATOM && veq(nd->kids[i]->tok.lex, "not") && i + 1 < nd->nkids) {
            const low_cst_t *q = nd->kids[i + 1];
            while (q && q->kind == LOW_CST_GROUP && q->nkids == 1) q = q->kids[0];
            if (q && q->kind == LOW_CST_FORM && q->nkids >= 1) q = q->kids[0];
            if (q && q->kind == LOW_CST_ATOM && veq(q->tok.lex, "is_some"))
                emit(out, "E-NOT-IS-SOME", "`not is_some x` is spelled `is_none x` — one meaning, one spelling (RFC-0113 O5)",
                     nd->kids[i]->tok.line);
        }
        ck_removed_walk(out, nd->kids[i]);
    }
}
static void ck_removed_words(low_check_result_t *out, const low_parse_result_t *pr) {
    for (proven_size_t i = 0; i < pr->nforms; i++) ck_removed_walk(out, pr->forms[i]);
}


low_check_result_t low_check(proven_allocator_t work, const low_parse_result_t *pr) {
    g_ck_pr = pr;   // ★ RFC-0112 D6·D7 — `via` 와 권한 칸이 단위를 찾는다
    // ★ 2026-10-01 — 지난 실행의 폼을 가리킨 채 남아 있으면 `emit()` 이 풀린 노드를 따라간다(단위 시험의 퍼저가 아레나를 비운 뒤
    //   이 낱말 검사가 맨 앞 폼보다 먼저 말해 터졌다). 실행마다 비운다.
    ck_cur_form = NULL;
    low_check_result_t out = { .ok = true };
    proven_result_array_t da = PROVEN_ARRAY_INIT(work, low_diag_t, 8);
    proven_result_array_t oa = PROVEN_ARRAY_INIT(work, low_opinfo_t, 16);
    if (da.err != PROVEN_OK || oa.err != PROVEN_OK) { out.ok = false; return out; }
    out.diags = da.value;
    proven_array_t ops = oa.value;

    // ★★ **없앤 낱말** — 조용히 IDENT 로 재해석되게 두면 안 된다.
    //   `type h is u8 .` 의 `is` 가 타입 이름으로 읽히면 **조용히 틀린 답**이 된다.
    //   그래서 **거절하고, 무엇으로 바꿔 쓰라고 말한다.** (어휘 축소의 값은 여기서 결정된다:
    //   낱말을 빼면서 그 자리를 침묵으로 채우면, 줄인 게 아니라 **숨긴 것**이다.)
    ck_removed_words(&out, pr);
    // ★★★ 가시성·no-shadow 는 **narrow 전에** 돈다 — 한정(`M.x`)과 bare 를 **구별해야** 강제할
    //   수 있다(RFC-0011 §6.3 qualified-by-default). narrow 가 먼저 벗기면 그 구별이 사라진다.
    ck_visibility(&out, pr);      // ★★★ **가시성** — export 도 bare 로는 못 넘는다(한정 강제)
    ck_import_noshadow(&out, pr); // ★★★ **import 는 이름을 덮어쓰지 않는다** (E-NAME-COLLISION)
    ck_use_aliased(&out, pr);   // ★ 별칭을 적었으면 원래 이름은 서지 않는다 (#24)
    ck_narrow_qual(pr);   // ★ `M.member` → bare (뒤 검증기·IR 이 bare 로 본다, RFC-0011). additive.
    ck_package(&out, pr);
    ck_toplevel(&out, pr);
    ck_struct_fields(&out, pr);
    // ★ region 탈출 검사는 op 표가 선 **뒤로** 옮겼다(후속 ③ R1 — 부름의 요약을 읽는다). 아래 «op 표» 다음.
    ck_immutable(&out, pr);       // ★ `let` 은 **불변**이다 — 아니면 `var` 의 동의어일 뿐이다
    ck_guard_diverges(&out, pr);  // ★ `guard` 의 else 는 **발산**해야 한다 — 아니면 `if not` 이다

    // pass 1: collect fn/proc declarations.
    // ★★★ **actor 핸들러도 모은다**(2026-07-23). 전엔 top-level `pr->forms` 만 봐서 actor 폼 안에
    //   중첩된 핸들러가 **테이블에 안 들어갔고**, 그래서 pass2 효과 초과 검사도, 순수성 검사도
    //   통째로 건너뛰었다 — `fn 핸들러 effects none` 이 다른 actor 에 **변이 메시지를 send**
    //   해도 통과했다(효과 세탁). ⇒ actor 의 BLOCK 을 열어 그 안의 fn/proc 도 같은 op 으로 본다.
    //   ★ atomic_* 같은 **이름 기반** 효과는 CST 검사가 이미 잡았지만 send(호출) 는 안 잡혔다.
    const low_cst_t *op_forms[512]; const low_cst_t *op_actor[512]; proven_size_t nop_forms = 0;
    proven_u8str_view_t op_mod[512]; proven_u8str_view_t curmod = { 0 };
    for (proven_size_t i = 0; i < pr->nforms && nop_forms < 512; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 1 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t k0 = f->kids[0]->tok.kw;
        // ★ 선언 모듈을 따라간다 — 한정된 호출이 **어느 표 항목**을 뜻했는지 가리려면 필요하다.
        if (k0 == LOW_KW_MODULE && f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM) {
            curmod = f->kids[1]->tok.lex; continue;
        }
        if (k0 == LOW_KW_FN || k0 == LOW_KW_PROC) { op_actor[nop_forms] = NULL; op_mod[nop_forms] = curmod; op_forms[nop_forms++] = f; }
        else if (k0 == LOW_KW_ACTOR) {
            const low_cst_t *blk = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) ? f->kids[f->nkids - 1] : NULL;
            if (blk)
                for (proven_size_t q = 0; q < blk->nkids && nop_forms < 512; q++) {
                    const low_cst_t *h = blk->kids[q];
                    if (h->kind == LOW_CST_FORM && h->nkids >= 2 && h->kids[0]->kind == LOW_CST_ATOM &&
                        (h->kids[0]->tok.kw == LOW_KW_FN || h->kids[0]->tok.kw == LOW_KW_PROC))
                        { op_actor[nop_forms] = blk; op_mod[nop_forms] = curmod; op_forms[nop_forms++] = h; }
                }
        }
    }
    for (proven_size_t fi = 0; fi < nop_forms; fi++) {
        const low_cst_t *f = op_forms[fi];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        const low_cst_t *body = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK) ? f->kids[f->nkids - 1] : NULL;
        bool found = false;
        unsigned de = decl_effect(f, &found);
        bool is_calc = (kw == LOW_KW_FN);
        // fn: pure by default (no clause = none). proc: unrestricted unless it
        // narrows itself with an explicit effects clause (so mini procops aren't flagged).
        // ★★ SPEC-003 §33: "`fn + effects io` 는 **구조적으로 거부된다**."
        //   §27: "`fn` = **강제된 순수 계약**(effects none) — 호출자가 의존하는 보증."
        //   그런데 `fn c . effects io .` 가 조용히 통과했다. 그러면 fn/proc 의
        //   **1비트가 아무것도 뜻하지 않는다** — 순수/절차를 항상 명시하라는 규칙이 장식이 된다.
        if (is_calc && found && de != EFF_NONE)
            emit_r(&out, "E-EFFECT-CALC",
                 "a fn is an ENFORCED purity contract — it cannot declare an "
                 "effect. `fn + effects io` is structurally rejected (§33): the pure/procedural "
                 "bit is what callers depend on. Declare it a `proc` instead",
                 "R-CALC-TO-PROC",   // the fix is unambiguous: this op declares effects → it is a proc
                 f->line);
        // ★★★★★ **`fn` 에 `effects none` 은 에러다** (2026-08-26 · 소유자 결정).
        //   `fn` 은 **강제된 순수 계약**이라 효과 집합이 이미 `none` 으로 정해져 있다
        //   (바로 위 `E-EFFECT-CALC` 가 다른 값을 구조적으로 거절한다). 그러면
        //   `effects none .` 은 **아무것도 말하지 않으면서 모든 선언에 한 줄을 더한다.**
        //
        //   ★★ **이 자리는 하루 만에 뒤집혔다 — 뒤집힌 이유를 지우지 않는다.**
        //   2026-08-25 에는 **경고**였고, 근거는 이랬다: *"뜻이 틀린 게 아니라 없어도 같다.
        //   틀린 것은 막고 남는 것은 알린다 — 둘을 같은 세기로 다루면 둘 다 무뎌진다."*
        //   2026-08-26 소유자가 승격했다. 다른 규율을 택한 것이다: **동의어를 남기지 않는다**
        //   (SPEC-002 §2.5 "동의어 금지" 와 같은 선). 같은 뜻에 두 표기가 공존하면 코퍼스가
        //   갈리고, 그러면 문법 카드도 두 가지를 가르쳐야 한다.
        //   ⇒ 지금은 **하나만 옳다**: `fn` 헤더에 `effects` 절은 없다. `effects` 는 `proc` 전용이다.
        //   ☞ 수리는 여전히 명확하다(절을 지운다) — 그래서 repair id `R-DROP-EFFECT` 를 그대로 나른다.
        if (is_calc && found && de == EFF_NONE) {
            emit_r(&out, "E-EFFECT-REDUNDANT",
                 "a `fn` is pure by contract, so `effects none .` says nothing that the `fn` "
                 "did not already say — DROP the clause. One meaning must have one spelling "
                 "(one way to say a thing). (Keep writing `effects` on `proc`: there it NARROWS, and "
                 "omitting it means unrestricted.)",
                 "R-DROP-EFFECT",
                 f->line);
            // Attach a certain deletion edit only for an exact single-atom `effects none .` clause.
            proven_size_t limit_k = f->nkids;
            if (limit_k > 0 && f->kids[limit_k - 1]->kind == LOW_CST_BLOCK) limit_k--;
            for (proven_size_t ei = 2; ei < limit_k; ei++) {
                if (f->kids[ei]->kind != LOW_CST_ATOM || !veq(f->kids[ei]->tok.lex, "effects")) continue;
                proven_size_t ee = ei + 1;
                while (ee < limit_k && (f->kids[ee]->kind == LOW_CST_GROUP ||
                       (f->kids[ee]->kind == LOW_CST_ATOM && !low_is_clause_word(f->kids[ee]->tok.lex)))) ee++;
                if (ee == ei + 2 && f->kids[ei + 1]->kind == LOW_CST_ATOM && veq(f->kids[ei + 1]->tok.lex, "none")) {
                    const low_token_t et = f->kids[ei]->tok;
                    const low_token_t nt = f->kids[ei + 1]->tok;
                    if (et.line > 0 && et.col > 0 && nt.line > 0 && nt.col > 0 && et.lex.ptr && nt.lex.ptr) {
                        const char *p = (const char *)nt.lex.ptr + nt.lex.size;
                        const char *bound = p + 64;
                        if (ee < f->nkids && f->kids[ee]->tok.lex.ptr) {
                            uintptr_t np_ = (uintptr_t)f->kids[ee]->tok.lex.ptr;
                            if (np_ > (uintptr_t)p && np_ < (uintptr_t)bound) bound = (const char *)np_;
                        }
                        proven_u32 tl = nt.line, tc = nt.col + (proven_u32)nt.lex.size;
                        while (p < bound && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
                            if (*p == '\n') { tl++; tc = 1; } else { tc++; }
                            p++;
                        }
                        if (p < bound && *p == '.') {
                            ck_last_set_edit(&out, LOW_EDIT_CERTAIN, et.line, et.col, tl, tc + 1, "");
                        }
                    }
                }
                break;
            }
        }
        // ★★★★★ RFC-0113 R1 (소유자 2026-10-02 «필수로») — `proc` 는 `effects` 절을 **꼭** 적는다. 절이 없을 때의 뜻이 세 곳에서
        //   달랐다: `--doc` 은 «다섯 효과 전부», 이 검사기는 아래 기본값(io·alloc·state — panic 은 빠진다), 정본 §7.1 (7) 은
        //   «좁히지 않은 것». 한 뜻에 세 해석이면 반드시 갈린다(교훈 7). 수리는 몸에서 추론한 집합을 넣는 것이다(`--doc` 의 inferred).
        if (!is_calc && !found)
            emit_r(&out, "E-EFFECT-MISSING",
                 "a `proc` states its effects — add `effects <atoms> .` (or `effects none .`) to the head. Omitting it "
                 "used to mean three different things (the checker, `--doc` and the spec disagreed). `lowentc --doc` "
                 "prints the effects the body actually performs (`inferred:`) — that is the clause to write (RFC-0113 R1)",
                 "R-INSERT-INFERRED-EFFECTS",
                 f->line);
        unsigned declared = is_calc ? EFF_NONE
                                    : (found ? de : (EFF_IO | EFF_ALLOC | EFF_STATE));
        low_opinfo_t info = { .name = f->kids[1]->tok.lex, .is_calc = is_calc, .form = f,
                              .explicit_eff = (!is_calc && found), .declared = declared, .body = body,
                              .is_handler = (op_actor[fi] != NULL), .actor_blk = op_actor[fi],
                              .mod = op_mod[fi] };
        // ★ 핸들러가 `effects state` 를 선언하면 panic 도 함의한다 — 오염된 상태는 panic 으로
        //   드러나고(vm_restart 의 restart 패턴), state 권리와 한 묶음이다(RFC-0007 핸들러 규율).
        info.self_declared = declared;
        if (op_actor[fi] && (declared & EFF_STATE)) info.self_declared |= EFF_PANIC;   // 자기검사만
        (void)PROVEN_ARRAY_PUSH(&ops, low_opinfo_t, info);
    }

    // ★ region 탈출 검사 — op 본문마다. (op 표를 읽는다 — 후속 ③ R1 요약)
    ck_r1_tab = (const low_opinfo_t *)ops.data; ck_r1_nt = ops.len;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0])) continue;
        low_kw_t k0 = f->kids[0]->tok.kw;
        if (k0 != LOW_KW_FN && k0 != LOW_KW_PROC) continue;
        ck_rgctx_t rc = { .nrgn = 0, .opform = f };
        proven_u8str_view_t inn[CK_RG_NAMES], tnt[CK_RG_NAMES]; proven_size_t nin = 0, ntn = 0;
        ck_ft_n = 0; ck_ft_full = false;
        ck_region_walk(&out, f, &rc, inn, &nin, tnt, &ntn, false);
        ck_lit_frames(&out, f);   // ★ RFC-0132 T2b-2 — 틀 안 나열 자리의 수명 · 한도
        ck_ar_walk(&out, f, NULL, 0);   // ★ RFC-0135 S2 — 블록 끝 돌려주기의 이른 `drop`
        ck_fh_walk(&out, f);            // ★ RFC-0132 P1 — `for` 머리가 읽은 것은 얼린다
        { static cl_ent_t clt[64]; proven_size_t cln = 0; ck_cl_walk(&out, f, clt, &cln); }   // ★ RFC-0132 P3 — copy 길이
        ck_lit_identity(&out, f); // ★ RFC-0132 T2b-3 — ⓑ 둘의 «같은 자리인가» 물음 거절(§13.3)
        ck_record_writes(&out, f); // ★ X-0082 — 쓸 수 없는 레코드의 칸·배열 칸에 쓰기 거절
        if (ck_ft_full)
            emit(&out, "E-IR-LIMIT", "this op holds more field-level taints than the region checker's table — refused "
                 "rather than checked partly (RFC-0116 R1)", f->line);
        ck_ft_n = 0;
        proven_u8str_view_t z = { 0 };
        ck_borrow_walk(&out, f, z, z, false, false);
    }
    ck_stack_bound(&out);   // ★ RFC-0135 S3 — 진입 op 마다 스택의 틀 안 나열 최대
    ck_narrower_decls(&out, pr, (const low_opinfo_t *)ops.data, ops.len);   // ★ RFC-0113 O3 · O4 — 더 좁게 적을 수 있다
    ck_r1_tab = NULL; ck_r1_nt = 0;

    // ★ 액터 상태 칸에 빌림을 두는 것 (§8.4.1 · 결함 노트 #74) · 상태를 읽는 오류 조건 (#62)
    // ★★★ **모듈 수준 `var` 를 먼저 모은다** (결함 노트 #62 의 넓힘, 2026-09-17).
    //   `errors` 조건은 **들어올 때 값**으로 읽는다(정본 §6.4.2). 그러므로 조건에 설 수 있는
    //   이름은 들어올 때와 나갈 때가 **같은 것**뿐이다 — 모듈 `var` 는 몸통이 바꿀 수 있다.
    ck_mutset_t ck_modvars = { 0 };
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *mf = pr->forms[i];
        if (mf && mf->kind == LOW_CST_FORM && mf->nkids >= 2 && ck_atom(mf->kids[0]) &&
            mf->kids[0]->tok.kw == LOW_KW_VAR && ck_atom(mf->kids[1]))
            ck_mutset_add(&ck_modvars, mf->kids[1]->tok.lex);
    }
    // ★ 액터 밖의 op 도 같은 규율을 받는다 — 액터만 보던 것이 결함 노트 #62 의 좁음이었다.
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *tf = pr->forms[i];
        if (tf && tf->kind == LOW_CST_FORM && tf->nkids >= 2 && ck_atom(tf->kids[0]) &&
            (tf->kids[0]->tok.kw == LOW_KW_FN || tf->kids[0]->tok.kw == LOW_KW_PROC))
            ck_errors_on_state(&out, tf, NULL, &ck_modvars);
    }
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *af = pr->forms[i];
        if (!(af->kind == LOW_CST_FORM && af->nkids >= 2 && ck_atom(af->kids[0]) &&
              af->kids[0]->tok.kw == LOW_KW_ACTOR)) continue;
        ck_actor_state_refs(&out, af);
        for (proven_size_t b = 0; b < af->nkids; b++) {
            const low_cst_t *blk = af->kids[b];
            if (!blk || blk->kind != LOW_CST_BLOCK) continue;
            for (proven_size_t q = 0; q < blk->nkids; q++) {
                const low_cst_t *hop = blk->kids[q];
                if (hop && hop->kind == LOW_CST_FORM && hop->nkids >= 2 && ck_atom(hop->kids[0]) &&
                    (hop->kids[0]->tok.kw == LOW_KW_FN || hop->kids[0]->tok.kw == LOW_KW_PROC))
                    ck_errors_on_state(&out, hop, blk, &ck_modvars);
            }
        }
    }

    // ★★ **중복 이름** — 이름공간이 **평면**이다(가림도, 한정 경로도 없다).
    //   그러면 같은 이름을 두 번 선언하는 것은 **오류다.** 구분할 방법이 없기 때문이다.
    //   모듈 링크가 이것을 드러냈다: 모듈 b 의 `g` 가 자기 모듈의 `f` 가 아니라
    //   **모듈 a 의 `f` 를 불렀다.** 조용히 틀린 이름을 골랐다 — 오류보다 나쁘다.
    //   (한정 경로(`a.f`)가 생기면 그때 이 규칙을 풀면 된다. 지금은 못 푼다.)
    {
        struct { proven_u8str_view_t name; const char *what; proven_u8str_view_t mod;
                 const low_cst_t *at;
                 proven_u8str_view_t tpl; } decls[512];   // ★ at = 그 선언의 자리(진단이 짚는다) · tpl = 제네릭 열거형 인스턴스의 틀 이름(D7)
        proven_size_t nd = 0;
        proven_u8str_view_t dcur = { 0 };     // ★ 지금 훑고 있는 모듈 (슬라이스 ③)
        for (proven_size_t i = 0; i < pr->nforms && nd < 512; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            if (kw == LOW_KW_MODULE && f->kids[1]->kind == LOW_CST_ATOM) dcur = f->kids[1]->tok.lex;
            const char *what = NULL;
            if (kw == LOW_KW_FN || kw == LOW_KW_PROC) what = "op";
            // ★★★ **모듈 이름과 타입 이름은 같은 이름공간을 써야 한다** (사용자 지적, RFC-0062).
            //
            //   `aaa` 모듈의 `bbb` 구조체는 자격 있는 이름 `aaa.bbb` 를 만든다.
            //   그런데 `aaa.bbb` 라는 **모듈**이 따로 있으면 — **같은 글자가 두 뜻**이 된다.
            //   그리고 이 언어는 그런 것을 견디지 않는다(교훈 7).
            //
            //   ⇒ 모듈 · 타입 · struct · enum · op 이 **한 통**에서 유일해야 한다.
            //     그래야 자격 있는 경로 `a.b.c` 의 각 마디가 **전역적으로 유일**하다.
            else if (kw == LOW_KW_MODULE) what = "module";
            else if (kw == LOW_KW_TYPE)   what = "type";
            else if (kw == LOW_KW_NEWTYPE) what = "newtype";
            else if (kw == LOW_KW_STRUCT) what = "struct";
            else if (kw == LOW_KW_ENUM)   what = "enum";
            // ★ X-0072 ②(소유자 «추천대로», 2026-09-27) — 시험 이름도 **같은 한 통**에 든다. 이름 공간이 하나이고 가리기가
            //   없는 언어에서 `fn a` 와 `test a` 가 함께 서면, `--run a` 가 어느 것을 부르는지 이름만으로는 말할 수 없다.
            else if (kw == LOW_KW_TEST)   what = "test";
            // ★★ X-0079 (2026-09-29, 소유자 «추천대로») — actor · trait · 모듈 `let`/`var` 도 **같은 한 통**이다.
            //   빠져 있었다: actor 둘이 같은 이름 · `actor pt` 와 `struct pt` · `trait pt` 와 `fn pt` 가 초록이었고,
            //   모듈 `let pt` 가 둘이면 **둘째가 조용히 버려졌고**, `let pt` 와 `fn pt` 가 함께면 `pt` 가 **함수 호출로
            //   읽혔다**(조용히 틀린 답). 정본은 처음부터 «여러 겹의 이름 공간은 없다» 였다 — 구현이 따라간다.
            //   C 쪽 이름(RFC-0134)도 «모듈 안 이름은 하나뿐» 에 기댄다.
            else if (kw == LOW_KW_ACTOR)  what = "actor";
            else if (kw == LOW_KW_TRAIT)  what = "trait";
            else if (kw == LOW_KW_LET || kw == LOW_KW_VAR) what = "module binding";
            else continue;
            if (f->kids[1]->kind != LOW_CST_ATOM) continue;
            {   // ★★★ **이름은 맨 식별자다** — 유일한 예외가 op 의 `Type.op` 이다.
                proven_u8str_view_t nm = f->kids[1]->tok.lex;
                proven_u32 ln = f->kids[1]->tok.line;
                // ★ mono 인스턴스(`op#T`, RFC-0021)는 **생성된 이름**이다 — 사용자 선언이 아니고, 타입부에 모듈
                //   한정 점(`op#mod.Type`)이 있을 수 있다. 이름 규칙 검증에서 제외한다(원본 op·타입은 각자 검사됨).
                bool is_inst = false;
                for (proven_size_t z = 0; z < nm.size; z++) if (nm.ptr[z] == (proven_u8)'#') { is_inst = true; break; }
                bool isop = (kw == LOW_KW_FN || kw == LOW_KW_PROC);
                if (isop && !is_inst) ck_ident_rules(&out, nm, ln);   // ★ op 이름도 _/__ 규칙(비-op 은 ck_plain_name 안에서)
                if (is_inst) {
                    /* 생성 인스턴스 — 건너뜀 */
                } else if (!isop) {
                    ck_plain_name(&out, nm, what, ln);
                } else if (ck_has_dot(nm)) {
                    if (ck_ndots(nm) != 1) {
                        emit(&out, "E-NAME-DOTTED",
                             "a type-associated op is `<Type>.<name>` — **exactly one** dot. "
                             "There are no multi-level namespaces (RFC-0062)", ln);
                    } else if (!ck_is_type_name(pr, ck_before_dot(nm))) {
                        emit(&out, "E-NAME-QUALIFIER",
                             "the part before the dot must be a DECLARED TYPE (struct/enum/type) — "
                             "`<Type>.<op>` puts the op in that type's namespace. It is not a module "
                             "path: this language has no multi-level namespaces (RFC-0062)", ln);
                    }
                }
            }
            // ★★ **빌트인과 같은 이름**은 그 선언을 **도달 불가능**하게 만든다.
            //   해석기가 언제나 빌트인을 고르기 때문이다. 선언했는데 **존재하지 않는다.**
            //   (수식자가 op 을 통째로 삼키던 것과 같은 병 — 다만 이번엔 이름이 삼킨다.)
            // ★★★ **제네릭은 이 검사를 통째로 빠져나가고 있었다** (2026-07-26, RFC-0084 §10 이 발견).
            //   틀은 단형화가 **검사 전에** 지우고, 남는 것은 `add#u32` 라 목록에 안 걸린다 ⇒
            //   `export proc add …` 가 제네릭이기만 하면 **조용히 통과**했다. 비제네릭 `proc add` 는
            //   정확히 걸리는데. **제네릭이라는 이유만으로 검사가 사라지는 것**은 검사가 아니다.
            //   ⇒ `#` 앞머리로 본다. 인스턴스 이름이 곧 틀의 이름이므로 진단은 여전히 정확하다.
            proven_u8str_view_t dn = f->kids[1]->tok.lex;
            for (proven_size_t q = 0; q < dn.size; q++)
                if (dn.ptr[q] == (proven_u8)'#') { dn.size = q; break; }
            if (low_ir_is_builtin_name(dn))
                emit(&out, "E-NAME-BUILTIN",
                     "this name is a CORE OP — the resolver always picks the core op, so your "
                     "declaration can never be called: it exists and does not exist. The namespace "
                     "is FLAT (no shadowing). Rename it",
                     f->kids[1]->tok.line);
            // ★ X-0087 (2026-10-01) — **낱말도 선언 이름이 될 수 없다**(정본 §6.1.2 (1)). 지역·매개변수만 보고 있어서
            //   `fn lit …` · `fn def …` · `fn guard …` 가 초록이었다 — 부르는 자리마다 그 낱말의 문법이 먼저 잡힌다.
            if (f->kids[1]->tok.kw != LOW_KW_NONE)
                emit(&out, "E-NAME-KEYWORD",
                     "a KEYWORD is used as a declaration name — the reserved words (annex A.1) are not identifiers, "
                     "so every call would be read as that word's own grammar first. Rename it",
                     f->kids[1]->tok.line);
            decls[nd].name = f->kids[1]->tok.lex; decls[nd].what = what; decls[nd].mod = dcur;
            decls[nd].at = f->kids[1]; decls[nd].tpl = (proven_u8str_view_t){ 0 }; nd++;
            // enum 변형도 이름이다 — 두 enum 이 같은 변형 이름을 쓰면 값이 뒤섞인다.
            if (kw == LOW_KW_ENUM) {
                const low_cst_t *b2 = f->kids[f->nkids - 1];
                if (b2->kind != LOW_CST_BLOCK) continue;
                for (proven_size_t v = 0; v < b2->nkids && nd < 512; v++) {
                    const low_cst_t *vn = b2->kids[v];
                    proven_u8str_view_t nm = (vn->kind == LOW_CST_ATOM) ? vn->tok.lex
                        : (vn->kind == LOW_CST_FORM && vn->nkids && vn->kids[0]->kind == LOW_CST_ATOM)
                            ? vn->kids[0]->tok.lex : (proven_u8str_view_t){ 0 };
                    if (!nm.size) continue;
                    decls[nd].name = nm; decls[nd].what = "enum variant"; decls[nd].mod = dcur;
                    decls[nd].at = f;
                    // ★ W-20261115-0229 D7 — 같은 제네릭 열거형의 인스턴스(`pick#u64` · `pick#u8`)는 갈래 이름을 함께 쓴다: 사람이 적은 것은 틀 하나다.
                    decls[nd].tpl = (proven_u8str_view_t){ 0 };
                    for (proven_size_t q = 0; q < f->kids[1]->tok.lex.size; q++)
                        if (f->kids[1]->tok.lex.ptr[q] == (proven_u8)'#') { decls[nd].tpl = (proven_u8str_view_t){ .ptr = f->kids[1]->tok.lex.ptr, .size = q }; break; }
                    nd++;
                }
            }
        }
        // ★★★ **이 규칙을 푼다 — 위 주석이 예고한 그 조건이 왔다** (RFC-0060 재개 · 단계 U ③).
        //   *"(한정 경로(`a.f`)가 생기면 그때 이 규칙을 풀면 된다. 지금은 못 푼다.)"*
        //   슬라이스 ②가 한정자를 **쓰이게** 했으므로, 다른 모듈의 같은 이름은 더 이상
        //   "구분할 방법이 없는" 것이 아니다. ⇒ 규칙이 둘로 갈린다:
        //     ① **같은 모듈** 안의 중복 = 여전히 E-NAME-DUP(한정자로도 못 가른다)
        //     ② **다른 모듈** 사이 = 허용. 단 **맨이름으로 부르면** E-NAME-AMBIG.
        // ★ 여기 `ambig[128]` 이 있었다 — **채워지기만 하고 아무도 안 읽었다**(RFC-0077 P1-5
        //   감사, 2026-08-14). 죽은 수집은 고정 표의 가장 조용한 형태다: 자르든 안 자르든
        //   아무 일도 안 일어나므로 **한계가 있다는 사실조차 뜻이 없다.** 지운다.
        for (proven_size_t i = 0; i < nd; i++)
            for (proven_size_t j = i + 1; j < nd; j++)
                if (proven_u8str_view_eq(decls[i].name, decls[j].name)) {
                    if (decls[i].tpl.size && proven_u8str_view_eq(decls[i].tpl, decls[j].tpl)) continue;   // 한 틀의 두 인스턴스
                    if (proven_u8str_view_eq(decls[i].mod, decls[j].mod)) {
                        // ★★★ **이름을 대고, 그 자리를 짚는다** (2026-08-07).
                        //   전엔 이름을 안 대고 **언제나 `1:0`**(첫 form)을 가리켰다. 그래서
                        //   두 라이브러리를 함께 쓰다 이 오류를 만나면 *"무엇이 겹쳤는지"* 를
                        //   손으로 찾아야 했다 — 실제로 이 조사가 거기서 멈췄다.
                        //   ☞ 진단은 **무엇이 틀렸는지**뿐 아니라 **어디인지**도 말해야 한다.
                        //   ★ `detail[96]` 에 **복사**한다 — `msg` 는 포인터로 보관되므로
                        //     스택 버퍼를 넘기면 매달린다(low_ir 에서 이미 한 번 밟은 함정).
                        emit_at(&out, "E-NAME-DUP",
                             "this name is declared twice in the SAME module — a qualifier cannot "
                             "tell them apart (both are `<module>.<name>`), so the second "
                             "declaration does not hide the first: it silently makes one of the "
                             "two unreachable",
                             decls[j].at ? decls[j].at : pr->forms[0]);
                        {
                            // ★ 쓰는 자리라 가변 매크로를 쓴다(`PROVEN_ARRAY_GET` 은 const 를 준다).
                            low_diag_t *last = PROVEN_ARRAY_GET_MUT(&out.diags, low_diag_t,
                                                                    out.diags.len - 1);
                            low_bfmt(last->detail, sizeof last->detail,
                                     "`{}` ({}) is declared twice in module `{}` — a qualifier "
                                     "cannot tell the two apart (both are `<module>.<name>`), so "
                                     "the second does not hide the first: it silently makes one of "
                                     "them unreachable",
                                     low_sv((const char *)decls[j].name.ptr, (int)decls[j].name.size),
                                     proven_arg_cstr(decls[j].what ? decls[j].what : "declaration"),
                                     low_sv((const char *)decls[j].mod.ptr, (int)decls[j].mod.size));
                            last->msg = NULL;   // ★ 렌더러는 low_diag_text 로 detail 을 읽는다
                        }
                    }
                    j = nd;   // 이 이름은 한 번만 보고한다
                }
    }

    // ★★ `use <module>` — **이제 실제로 해석된다.** (모듈 링크: 여러 .low 가 하나의 단위)
    //   지금까지는 아무것과도 대조되지 않았고 W-NOT-YET 가 그렇게 말했다. 이제 말하지 않는다 —
    //   **검사하기 때문이다.** 선언된 모듈이 없으면 그 이름은 아무것도 가리키지 않는다.
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        if (f->kids[0]->tok.kw != LOW_KW_USE) continue;
        if (f->kids[1]->kind != LOW_CST_ATOM) continue;
        proven_u8str_view_t want = f->kids[1]->tok.lex;
        bool found = false;
        for (proven_size_t q = 0; q < pr->nforms && !found; q++) {
            const low_cst_t *m = pr->forms[q];
            if (m->kind != LOW_CST_FORM || m->nkids < 2 || m->kids[0]->kind != LOW_CST_ATOM) continue;
            if (m->kids[0]->tok.kw != LOW_KW_MODULE) continue;
            if (m->kids[1]->kind == LOW_CST_ATOM &&
                proven_u8str_view_eq(m->kids[1]->tok.lex, want)) found = true;
        }
        // ★ 이 단위 안에 있으면 **해석됐다** — 아무 말도 안 한다.
        //   없으면? **확인할 수 없다.** 모듈 탐색 경로가 없기 때문이다(표준 라이브러리도 없다).
        //   오류라고 부르면 거짓말이고(외부 모듈일 수 있다), 조용히 넘기면 그것도 거짓말이다.
        //   **확인할 수 없다는 사실을 말한다.** 그것이 정직한 세 번째 답이다.
        if (!found)
            warn(&out, "W-USE-EXTERNAL",
                 "this module is not in the compilation unit — there is no module search path, so "
                 "nothing here can confirm it exists. Pass the file that declares it and it WILL "
                 "be checked (several .low files link into one unit)", f->line);
    }

    // pass 1b: ★ 계약 절의 이름은 무언가를 가리켜야 한다 (PRINCIPLES.md §0 — 검사되지 않는 중복 금지)
    {
        const low_opinfo_t *tab0 = (const low_opinfo_t *)ops.data;
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
            ck_clause_names(&out, f, tab0, ops.len, ck_module_name(pr));
            ck_mref_slice(&out, f);        // ★ D0(c) — 서술자 갈아끼우기 창을 닫는다
            ck_parallel(&out, f, op_forms, nop_forms);          // ★ RFC-0009 DET-1 — Bernstein 조건
            {                              // ★ match 의 완전성 · region 이름
                const low_cst_t *bd = (f->kids[f->nkids - 1]->kind == LOW_CST_BLOCK)
                                        ? f->kids[f->nkids - 1] : NULL;
                ck_match(&out, pr, bd, f);
                ck_regions(&out, f, bd);
            }
        }
    }

    for (proven_size_t i = 0; i < pr->nforms; i++) (void)ck_array_walk(&out, pr->forms[i]);
    for (proven_size_t i = 0; i < pr->nforms; i++) ck_lit_walk(&out, pr->forms[i]);   // RFC-0132 T2b-1
    ck_link_names(&out, pr);   // RFC-0134 N3

    // ★★ **지역이 최상위 이름을 가릴 수 없다** — 이름공간이 **평면**이기 때문이다.
    //
    //   E-NAME-DUP 는 최상위끼리만 봤다. 그런데 지역 변수가 op 이름을 가지면 VM 은 **조용히
    //   지역을 고른다** — 모듈 링크에서 `g` 가 남의 `f` 를 부른 것과 정확히 같은 죄다:
    //   **조용히 다른 이름을 고른다.** SPEC 은 가림이 없다고 말한다. 그러면 이것은 오류다.
    //
    //   (그리고 이것이 효과 전파를 성립시킨다: 원자가 op 이름이면 **그것은 그 op 다.**
    //    가림이 가능하면 그 추론이 깨진다 — 그래서 두 규칙은 한 몸이다.)
    {
        const low_opinfo_t *tab0 = (const low_opinfo_t *)ops.data;
        // ★★★★ **여기 한계가 있었다** (RFC-0077 P1-5 감사, 2026-08-14). 최상위 이름을 512 개까지만
        //   모으고 **넘치면 조용히 그만뒀다** — 그러면 그 뒤의 이름들은 가림(shadow) 검사를
        //   **안 받는다**. 검사가 줄어드는데 아무 소리도 안 난다.
        //   ⇒ 표를 **동적으로** 잡는다(이 함수는 `work` 얼로케이터를 이미 쓴다 — `ops`).
        //     한계를 없앨 수 있으면 없앤다: 닿을 수 없는 한계는 거짓말이고, 닿는 한계는 결함이다.
        proven_array_t topa = PROVEN_ARRAY_INIT(work, proven_u8str_view_t, 64).value;
        proven_array_t topma = PROVEN_ARRAY_INIT(work, proven_u8str_view_t, 64).value;
        // ★★★★★ **가림 통에 남의 모듈 이름까지 담고 있었다** (RFC-0093 후속, 2026-08-11).
        //   `top[]` 은 **단위 전체**에서 모인다 — 그리고 단위에는 `use` 로 끌어온 모듈들이
        //   함께 산다. 그래서 남의 모듈이 `slot` 을 선언하기만 하면 **내 지역 `var slot` 이
        //   E-NAME-SHADOW** 였다: 내 이름의 합법성이 **남이 무엇을 선언했는가**에 달렸다.
        //   ⇒ 라이브러리가 **평범한 지역 이름을 쓸 수 없었고**, 조합 게이트의 아픈 쌍
        //     상당수가 이것이다(`hashmap` 의 `var slot`, `growvec`+`strbuf` …).
        //   ★ 규칙 자체는 옳다(평평한 이름공간, 가림 금지). **범위가 틀렸다**: 남의 모듈
        //     이름은 **언제나 한정으로만** 부른다(`m.slot` — RFC-0011 qualified-by-default,
        //     글롭 import 없음). 한정으로만 닿는 이름은 맨이름 지역이 **가릴 수가 없다** —
        //     가릴 수 없는 것을 가린다고 고발하면 그것은 규칙이 아니라 사고다.
        //   ⇒ **제 모듈의 최상위 이름만** 센다. 이것은 위 `ck_vis_walk` 의 *"자기 모듈 먼저"*
        //     와 같은 교정이다 — 같은 실수가 **이웃 자리에서 한 번 더** 있었다.
        proven_u8str_view_t tcur = { 0 };
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            if (kw == LOW_KW_MODULE && ck_atom(f->kids[1])) { tcur = f->kids[1]->tok.lex; continue; }
            // ★ **모듈 `let` = 이름 붙은 상수**도 최상위 이름이다. 이걸 안 넣어서 지역이
            //   모듈 상수를 **조용히 가렸다** — 그리고 상수를 가리는 것은 op 을 가리는 것보다
            //   더 위험하다: **같은 이름이 두 값을 갖는데 아무도 말하지 않는다.**
            // ★★★ **N2(타입)는 N1(값)과 다른 이름공간이다** (RFC-0060 §5 R1·R2).
            //   타입 이름(type·struct·enum)은 **타입 자리**에만 산다. 파라미터·지역은 **값 자리**다.
            //   자리가 겹칠 수 없으므로 뜻이 유일하다 — 그래서 `input path path .` 은 통과해야 한다
            //   (파라미터 `path` : 타입 `path`). RFC-0060 이 든 예: `var point` 이 `struct point` 과 공존.
            //   ⇒ 이 가림 통에는 **N1 값**만 넣는다: op(calc/proc)·모듈 상수(let). 타입은 빼자.
            //   (E-NAME-DUP 의 최상위 통은 여전히 module·type·op 를 한 데 묶어 `Type.op` 경로를
            //    유일하게 지킨다 — RFC-0062. 그건 최상위 선언 유일성이고, 함수-지역 값 슬롯과 무관하다.)
            if (kw != LOW_KW_FN && kw != LOW_KW_PROC && kw != LOW_KW_LET) continue;
            if (f->kids[1]->kind != LOW_CST_ATOM) continue;
            (void)PROVEN_ARRAY_PUSH(&topma, proven_u8str_view_t, tcur);
            (void)PROVEN_ARRAY_PUSH(&topa, proven_u8str_view_t, f->kids[1]->tok.lex);
        }
        // ★ W-20261209-1712 — 최상위 이름 → 번호들(아래 매개변수 가림 검사). 빈 이름은 색인에 없으므로 그때는 훑는다.
        low_nidx_t topix = { 0 }; bool topix_ok = true;
        for (proven_size_t t = 0; t < topa.len && topix_ok; t++)
            if (!((proven_u8str_view_t *)topa.data)[t].size || !low_nidx_add(&topix, ((proven_u8str_view_t *)topa.data)[t], (uint32_t)t)) topix_ok = false;
        // ★ **op 을 폼에서 직접 훑는다** — 그러면 그 op 의 모듈을 바로 알 수 있다.
        //   처음엔 `ops` 표를 돌며 폼을 되찾으려 했는데 `body` 는 블록이라 폼과 안 맞았고,
        //   그 결과 **모듈 목록이 비어** 같은 모듈 안 가림까지 통과했다(실측). 규칙을
        //   좁히려다 **꺼 버릴 뻔했다** — 좁힐 때는 *"원래 물던 것이 아직 무는가"* 를 반드시 쟀다.
        {
            proven_u8str_view_t scan = { 0 };
            proven_array_t minea = { 0 }; proven_u8str_view_t mine_mod = { 0 }; bool mine_ok = false;   // ★ W-20261209-1712 — 모듈 몫의 이름(아래)
            // ★★★★★ **버려진 제네릭 틀까지 훑는다** (2026-08-25).
            //   단형화는 *"틀 자신은 빠진다"* 로 폼 목록을 다시 쓴다. 인스턴스가
            //   하나라도 있으면 그 자리에 인스턴스가 들어가지만, **아무도 부르지
            //   않은 제네릭**은 아무것도 안 들어가 폼이 사라졌다 — 그리고 사라진
            //   폼은 **검사도 안 받았다**: 같은 몸이 호출되면 `E-FIELD-GLUED` 를
            //   물고 안 부르면 `check: ok` 였다(실측). ★ 안 보는 자리는 통과하는
            //   자리와 구별되지 않는다 — 같은 실수가 **다른 층에서 한 번 더**.
            //   ⇒ 이름·접근 검사(타입을 몰라도 되는 것)만 `gforms` 도 돈다.
            for (proven_size_t q = 0; q < pr->nforms + pr->ngforms; q++) {
                const low_cst_t *f = q < pr->nforms ? pr->forms[q]
                                                    : pr->gforms[q - pr->nforms];
                if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
                low_kw_t fk = f->kids[0]->tok.kw;
                if (fk == LOW_KW_MODULE && f->nkids >= 2 && ck_atom(f->kids[1]))
                    { scan = f->kids[1]->tok.lex; continue; }
                if (fk != LOW_KW_FN && fk != LOW_KW_PROC &&
                    fk != LOW_KW_ACTOR && fk != LOW_KW_TRAIT) continue;   // ★ 액터 안까지 본다
                // ★ 같은 이유로 여기도 한계를 없앤다 — 위 표에서 이 모듈 몫만 추린다.
                // ★ W-20261209-1712 — 전엔 op 마다 다시 추렸다(op N 개면 N² · 작업 아레나에 N 벌이 쌓였다 —
                //   4000 op 에서 250 MB). 모듈이 바뀔 때만 다시 추린다(`topa` · `topma` 는 여기서 안 바뀐다).
                if (!mine_ok || !proven_u8str_view_eq(mine_mod, scan)) {
                    if (mine_ok) proven_array_destroy(&minea);
                    minea = PROVEN_ARRAY_INIT(work, proven_u8str_view_t, 32).value;
                    for (proven_size_t t = 0; t < topa.len; t++)
                        if (proven_u8str_view_eq(((proven_u8str_view_t *)topma.data)[t], scan))
                            (void)PROVEN_ARRAY_PUSH(&minea, proven_u8str_view_t,
                                                    ((proven_u8str_view_t *)topa.data)[t]);
                    mine_mod = scan; mine_ok = true;
                }
                ck_op_names_deep(&out, f, (const proven_u8str_view_t *)minea.data, minea.len);
            }
            if (mine_ok) proven_array_destroy(&minea);
        }
        for (proven_size_t i = 0; i < ops.len; i++)
            ck_head_claims(&out, tab0[i].body, tab0, ops.len);
        ck_trait_satisfy(&out, pr);   // ★★★ trait 의 **구조적 충족을 실제로 검사한다**
        ck_trait_bound(&out, pr);     // ★★★ 제네릭의 **경계**를 강제한다 (RFC-0021 §6.3)
        // (가시성·no-shadow 는 narrow 전에 이미 돌았다 — 위 ck_removed_words 직후.)
        ck_entry(&out, pr);           // ★★★ **엔트리 포인트** — 출력이 곧 종료 상태 (RFC-0030)
        ck_unsafe(&out, pr);          // ★★★ **`unsafe` 규율** — 수식자가 장식이었다
        ck_comptime(&out, pr);        // ★★★ **comptime 값 인자는 컴파일타임 상수여야 한다**
        ck_tier(&out, pr);            // ★★★ **계층 × 효과 게이팅** (RFC-0039 D4)
        ck_alloc_cap(&out, pr);       // ★★★ **할당 = 명시 권한** (RFC-0043 D1)
        ck_atomic_cap(&out, pr);      // ★ 2026-09-15 — atomic 도 권한 효과다
        ck_io_cap(&out, pr);          // ★★★ **io 도 권한이다** (RFC-0007 §6.7 LINK — cap-effect)
        ck_cap_carry(&out, pr);       // ★★★ RFC-0147 §5.3 — 권한은 지역에 담지도, op 이 내놓지도 않는다
        ck_float_target(&out, pr);    // ★★★ **no_float 타깃엔 float 이 없다** (RFC-0038 D5)
        ck_int128(&out, pr);          // ★★ RFC-0151 — 128 비트 정수는 될 수 있는 대상 · 자리에만
        ck_vec_value(&out, pr);       // ★★★ **벡터/마스크엔 소유·빌림 수식자가 못 붙는다** (RFC-0040)
        ck_target_intrin(&out, pr);   // ★★★ **unsafe target <iset> — intrinsic 격리 게이트** (RFC-0040 D5)
        ck_profile(&out, pr);         // ★★★ **profile 이 동시성 상한을 게이팅한다** (RFC-0009 §105)
        ck_mmio(&out, pr);            // ★★★ **MMIO 도 권한이다** (RFC-0042 D2/D7)
        ck_builtin_app(&out, pr);     // ★★ 응용은 라이브러리를 쓴다 (RFC-0140 §8-1 ⓑ)
        ck_reserve(&out, pr);         // ★★★ **예약된 정적 블록도 권한이다** (RFC-0039 §9-2)
        ck_asm(&out, pr);             // ★★★ **인라인 asm = 검증 불가한 탈출구 ⇒ 격리** (RFC-0041)
        ck_option(&out, pr);          // ★★★ **아무도 안 읽는 손잡이는 거짓말이다** (RFC-0036 D5)
        ck_ffi(&out, pr);             // ★★★ **C ABI/FFI — 계약이 경계를 지킨다** (RFC-0063)
        ck_requires_unsat(&out, pr);  // ★ 함께 참일 수 없는 전제 (#47)
        ck_export_surface(&out, pr);  // ★ 내보낸 서명에 감춘 타입 (#55)
        ck_typeargs(&out, pr);        // ★ 제네릭 op 의 앞자리 타입 인자 (#57)
        ck_col0(&out, pr);            // ★★★ **안전지대 앵커 — 최상위는 열 0** (RFC-0065)
        ck_isr(&out, pr);             // ★★★ **ISR — 하드웨어가 부르는 진입** (RFC-0042 D5)

        // ★ **파라미터도 이름이다** — 그리고 같은 구멍이었다.
        //   `fn f input len u8 .` 이 통과했다. 그 op 안에서 `len` 은 이제 두 뜻이고,
        //   어느 쪽이냐가 **문장이 어떻게 괄호 쳐지는지**를 정한다(RFC-0046 P1).
        proven_u8str_view_t pcur = { 0 };
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || !f->nkids || f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            // ★★★ **여기도 같은 자리였다** — 지역(`ck_no_shadow`)은 모듈로 좁혔는데
            //   **매개변수**는 여전히 단위 전체 이름을 보고 있었다. 오늘 세 번째다:
            //   한 자리를 고치면 **이웃을 물어라**(RFC-0093 §1).
            if (kw == LOW_KW_MODULE && f->nkids >= 2 && ck_atom(f->kids[1]))
                { pcur = f->kids[1]->tok.lex; continue; }
            if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
            low_op_header_t h = low_op_header(f);
            for (proven_size_t q = 0; q < h.np; q++) {
                ck_plain_name(&out, h.p[q].name, "parameter", f->line);   // ★ 파라미터도 맨 이름
                if (low_ir_is_builtin_name(h.p[q].name) || ck_effect_word(h.p[q].name))
                    emit(&out, "E-NAME-BUILTIN",
                         "a PARAMETER takes the name of a core op — inside this op the name now "
                         "means two things, and which one it means decides how the sentence is "
                         "bracketed (RFC-0046 P1). Rename the parameter", f->line);
                // ★ W-20261209-1712 — 이름이 같은 최상위 이름만 차례로 본다(전엔 매개변수마다 `topa` 를 다 훑었다 — N²).
                //   색인을 못 지었으면(모자람) 전처럼 훑는다. 진단의 수와 차례는 같다(같은 이름의 항목을 넣은 차례로 본다).
                for (int64_t t = topix_ok ? low_nidx_first(&topix, h.p[q].name) : 0;
                     topix_ok ? t >= 0 : (proven_size_t)t < topa.len; t = topix_ok ? low_nidx_next(&topix, t) : t + 1)
                    if (proven_u8str_view_eq(((proven_u8str_view_t *)topma.data)[t], pcur) &&
                        proven_u8str_view_eq(((proven_u8str_view_t *)topa.data)[t], h.p[q].name))
                        emit(&out, "E-NAME-SHADOW",
                             "a PARAMETER takes the name of a top-level declaration — the namespace "
                             "is FLAT (no shadowing). Rename the parameter", f->line);
            }
        }
        low_nidx_free(&topix);
        proven_array_destroy(&topa);
        proven_array_destroy(&topma);
    }

    // ★★ **말없이 무시되던 최상위 선언들** — `test` · `actor` · `contract`.
    //
    //   셋 다 문법에 있다(SPEC-002 §215 · §266). 셋 다 **조용히 통과했다.**
    //   그리고 셋 다 **아무 일도 하지 않는다**:
    //     · `test N do … end` — **한 번도 실행되지 않는다.** 테스트를 썼는데 안 돌아간다.
    //       그것이 가장 나쁜 거짓말이다: 초록불이 **검사됐다는 뜻이 아니다.**
    //     · `actor N do … end` — 안에 든 op 들이 **IR 에서 통째로 사라진다**(0 defs).
    //       수식자 버그와 같은 계열이다. level-2 액터는 아직 없다.
    //     · `contract N do … end` — 명명 계약. 아무 op 에도 걸리지 않는다.
    //
    //   구현이 없으면 **없다고 말한다.** 조용히 통과시키는 것이 죄다(PRINCIPLES.md §0 교훈 2:
    //   "미구현은 오류가 아니라 **고지**여야 한다 — 그러나 **조용히 무시하면 안 된다**").
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 1 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        proven_u8str_view_t h = f->kids[0]->tok.lex;
        if (!veq(h, "test")) ck_expect_place_walk(&out, f);   // ★ X-0072 ① — 시험 밖의 expect
        // ★ `test` 는 이제 **실행된다**(`--test`). 그래서 W-NOT-YET 를 걷었다 —
        //   미구현이 아니게 되면 **고지도 걷어야 한다.** 남겨 두면 그것도 거짓말이다.
        //   다만 `--check` 는 테스트를 **돌리지 않는다.** 그 사실은 말해 준다:
        //   초록불이 "테스트가 통과했다" 는 뜻이 아니다.
        if (veq(h, "test")) {
            ck_warn_at(&out, "W-TEST-NOT-RUN",
                 "this unit has `test` blocks, and `--check` does NOT run them — a green check "
                 "means the code type-checks, NOT that the tests pass. Run `--test`",
                 f->kids[0]);
            // ★ 같은 이름의 시험 둘 · 시험과 op 의 같은 이름은 위의 E-NAME-DUP 한 곳이 잡는다(X-0071 · X-0072).
        }
        else if (veq(h, "actor")) {
            // ★ actor 는 이제 **컴파일된다**(상태 격리 + `on` 핸들러 + spawn/send).
            //   그래서 "안의 op 이 사라진다" 는 고지는 **걷었다** — 거짓이 되면 걷어야 한다.
            //   남은 것만 말한다: **mailbox 와 restart 정책**은 아직 강제하지 않는다.
            //   (그리고 지금은 **순차 실행**이다 — 한 번에 한 메시지. 그것이 actor 모델의
            //    보장이고, LowentDRF.v 가 그 규율이면 경합이 없다고 증명한 그것이다. 동시성은
            //    최적화이지 의미가 아니다.)
            for (proven_size_t j = 0; j < f->nkids; j++) {
                const low_cst_t *b = f->kids[j];
                if (b->kind != LOW_CST_BLOCK) continue;
                for (proven_size_t q = 0; q < b->nkids; q++) {
                    const low_cst_t *cl = b->kids[q];
                    if (cl->kind != LOW_CST_FORM || !cl->nkids || cl->kids[0]->kind != LOW_CST_ATOM) continue;
                    proven_u8str_view_t w = cl->kids[0]->tok.lex;
                    // ★★★ **`mailbox` 는 이제 고지가 없다** (2026-07-17) — 교훈 2대로 걷었다.
                    //   `bounded N` 은 완전히 실재하고(capacity: 재진입 in-flight + async 큐, 초과 트랩 ·
                    //   `try spawn send` 로 회복 가능한 backpressure), `unbounded` 는 **거절**된다(low_ir.c —
                    //   고정 풀은 진짜로 못 자란다). 둘 다 W-NOT-YET 이 아니다: 하나는 실재, 하나는 오류.
                    //   단일 스레드 배달은 미구현이 아니라 **설계**다(LowentDRF.v: 동시성은 최적화, 의미 아님).
                    if (veq(w, "failure")) {
                        // ★ restart 슈퍼비전은 이제 **강제된다**(핸들러 panic → 상태 초기화 후 재시도,
                        //   소진하면 escalate). 남은 건 `within <D>` 창뿐 — 결정적 클럭이 없어 그 창은
                        //   아직 강제 못 한다. 그래서 `within` 이 있을 때만 정직하게 고지한다.
                        bool has_within = false;
                        for (proven_size_t q2 = 0; q2 < cl->nkids; q2++)
                            if (cl->kids[q2]->kind == LOW_CST_ATOM && veq(cl->kids[q2]->tok.lex, "within"))
                                has_within = true;
                        if (has_within)
                            warn(&out, "W-NOT-YET",
                                 "the actor's `failure restart` policy IS now enforced (a handler `panic` "
                                 "reinitializes the instance's state and retries, up to `max N`, then "
                                 "escalates — RFC-0019 §6.5). But the `within <D>` WINDOW is only recorded, "
                                 "not enforced: rate-limiting restarts over time needs a deterministic clock, "
                                 "which the level-2 model does not have yet. The `max N` count is enforced; "
                                 "the time window is not",
                                 cl->kids[0]->tok.line);
                    }
                }
            }
        }
        else if (veq(h, "build")) {
            // ★★★ `build` 는 이제 **두 축**을 갖는다 (RFC-0013: target × mode × profile):
            //     build <mode> .        계약 검사의 처분   (RFC-0008 §6.5)
            //     build tier <t> .      하드웨어 규모      (RFC-0039 D4)
            //   갈라 읽지 않으면 `build tier t3 .` 이 **"모르는 모드"** 가 된다 — 오진이다.
            if (f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM &&
                veq(f->kids[1]->tok.lex, "tier")) { /* ck_tier 가 본다 */ }
            // ★ `build option …` 은 **모드가 아니라 손잡이의 선언**이다(RFC-0036 D5).
            //   갈라 읽지 않으면 그것이 **"모르는 모드"** 가 된다 — 또 하나의 오진(교훈 5).
            else if (f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM &&
                veq(f->kids[1]->tok.lex, "option")) { /* ck_option 이 본다 */ }
            // ★★★ **`build profile <p>` — 세 번째 축**(RFC-0009 §105 · RFC-0011 §13). 갈라 읽지 않으면
            //   profile 선언이 **"모르는 모드"** 로 오진된다(tier·option 과 같은 병). ck_profile 이 본다.
            else if (f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM &&
                veq(f->kids[1]->tok.lex, "profile")) { /* ck_profile 이 본다 */ }
            // ★★★★★ RFC-0120 §5.2-10 — `build absorb <모듈> .` 은 **흡수를 허락한 모듈**이다.
            //   매니페스트의 열쇠말이고 모드가 아니다. 갈라 읽지 않으면 «모르는 모드» 로 오진된다
            //   (tier·option·profile 과 같은 병 — 교훈 5).
            else if (f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM &&
                veq(f->kids[1]->tok.lex, "absorb")) { /* 매니페스트가 읽는다 — low_pkg.c */ }
            // ★ `build entry`·`build target` 도 매니페스트 열쇠말이다 — 같은 까닭으로 가른다.
            else if (f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM &&
                (veq(f->kids[1]->tok.lex, "entry") || veq(f->kids[1]->tok.lex, "target"))) { /* 매니페스트가 읽는다 */ }
            else
            // ★★★ **모드 어휘는 닫혀 있다** (RFC-0008 §6.5 · SPEC-005 §33).
            //   전엔 이 선언이 **파싱만 되고 아무 데서도 강제되지 않았다** — 즉 무엇을 적든
            //   **아무 일도 안 일어나면서** 무언가 달라진다고 믿게 뒀다.
            //   이제 모드가 **어떤 등급의 계약 검사가 런타임에 남는지**를 실제로 고른다.
            if (f->nkids < 2 || f->kids[1]->kind != LOW_CST_ATOM ||
                !(veq(f->kids[1]->tok.lex, "debug") || veq(f->kids[1]->tok.lex, "test") ||
                  veq(f->kids[1]->tok.lex, "release_safe") ||
                  veq(f->kids[1]->tok.lex, "release_fast") ||
                  veq(f->kids[1]->tok.lex, "audit")))
                emit(&out, "E-BUILD-MODE",
                     "the build mode is a CLOSED set: debug · test · release_safe · release_fast · "
                     "audit (RFC-0008 §6.5). The mode chooses WHICH CONTRACT CHECKS SURVIVE at "
                     "runtime — an unknown mode would silently mean `debug`, and you would believe "
                     "you had chosen something",
                     f->kids[0]->tok.line);
        }
        else if (veq(h, "contract") && f->nkids >= 2 && f->kids[1]->kind == LOW_CST_ATOM) {
            // ★ 명명 계약은 **이제 강제된다** — `satisfies N` 이라 적은 op 의 진입 검사가 된다.
            //   그러니 고지는 **아무도 안 건 계약**에만 붙인다. 걸린 계약에 "강제 안 된다" 고
            //   말하면 그것이 거짓말이다(구현하고서 고지를 안 걷는 것 — 이번 세션에 두 번 겪었다).
            bool bound = false;
            for (proven_size_t q = 0; q < pr->nforms && !bound; q++) {
                const low_cst_t *o = pr->forms[q];
                if (o->kind != LOW_CST_FORM || o->kids[0]->kind != LOW_CST_ATOM) continue;
                low_kw_t ok2 = o->kids[0]->tok.kw;
                if (ok2 != LOW_KW_FN && ok2 != LOW_KW_PROC) continue;
                for (proven_size_t r = 0; r + 1 < o->nkids && !bound; r++)
                    if (o->kids[r]->kind == LOW_CST_ATOM && o->kids[r]->tok.kw == LOW_KW_SATISFIES &&
                        o->kids[r + 1]->kind == LOW_CST_ATOM &&
                        proven_u8str_view_eq(o->kids[r + 1]->tok.lex, f->kids[1]->tok.lex))
                        bound = true;
            }
            if (!bound)
                warn(&out, "W-UNBOUND",
                     "this named `contract` is declared but NO op says `satisfies` it — it "
                     "constrains nothing. (A contract that IS satisfied is enforced: its "
                     "`requires` become that op's entry checks.)",
                     f->kids[0]->tok.line);
        }
    }

    // ★★★ RFC-0054(`machine.*` 타깃 조건부 컴파일)는 **보류**다(DECISION-0008).
    //   사유(2026-07-13): §8 미해결 5건 중 **`comptime` 자체가 미구현**(RFC-0015)이고, 본 RFC 는 그 위에 선다.
    //   ☞ 2026-10-26 — 그 사유는 2026-08-01 에 풀렸다(접기가 선다 · RFC-0054 §8-4). 지금 보류인 까닭은 D1~D7 이 채택되지 않았고
    //     D3~D6(망라 · 폴백 · ISA 게이트 · 고른 가지의 보고)과 `--all-configs` 가 지어지지 않은 것이다. 정본이 이미 말하는 속성은
    //     `ck_machine_sanctioned` 가 빼 준다.
    //
    //   ★ 그런데 **구현은 이미 있다.** 그러면 도구가 **명세에 없는 것을 주는 셈**이다 —
    //     그리고 이 프로젝트가 금지하는 것이 바로 그것이다(PRINCIPLES.md §0: 도구는 검사한 것만
    //     주장해야 한다). **말없이 주면 그것도 거짓말이다.**
    //   ⇒ 쓸 수는 있다. 그러나 **명세가 보증하지 않는다는 것을 말한다.**
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        bool hit = false;
        for (proven_size_t j = 0; j < f->nkids && !hit; j++)
            hit = ck_uses_machine(f->kids[j]);
        if (hit)
            warn(&out, "W-RFC-PENDING",
                 "`machine.*` comes from RFC-0054 (target-conditional compilation), which is "
                 "ON HOLD (보류, DECISION-0008): its decisions are not adopted, and its checks of "
                 "exhaustive and fallback branches, ISA gates and the chosen-branch report are not "
                 "built. It WORKS — the branches are checked, not #ifdef'd away — but **the spec "
                 "does not sanction this property yet** (it does sanction machine.addr_bits, "
                 "ptr_bytes, ptr_align, ptr_caps, mul_bits and limb_bits). The tool says so "
                 "rather than hand you a feature the spec has never seen",
                 f->kids[0]->tok.line);
    }

    // ★ SPEC-008 §74 의 **공유 상태 타입** — `shared_read t` · `lock t` · `rwlock t` · `atomic t`.
    //   어휘에 아예 없어서 **"E-TYPE-UNDEF: 없는 타입"** 으로 거절됐다 — *네 프로그램이 틀렸다.*
    //   명세에 있는 타입인데. 이제 이름은 받는다. 그러나 **의미(level-3 규율·RC11 ordering)는
    //   아직 없다** — 그것을 말한다. 조용히 통과시키면 "공유했으니 안전하다" 는 거짓말이 된다.
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        for (proven_size_t j = 0; j < f->nkids; j++) {
            if (f->kids[j]->kind != LOW_CST_ATOM) continue;
            proven_u8str_view_t w = f->kids[j]->tok.lex;
            if (!veq(w, "shared_read") && !veq(w, "lock") && !veq(w, "rwlock") && !veq(w, "atomic"))
                continue;
            // ★ `access s shared_read .` 의 **모드**는 타입이 아니다 — 그것은 이미 강제된다.
            //   (모양: [access, <param>, <mode>] — 두 칸 앞이 `access` 면 모드다.)
            if (j >= 2 && f->kids[j - 2]->kind == LOW_CST_ATOM &&
                veq(f->kids[j - 2]->tok.lex, "access")) continue;
            // ★★★ `cap atomic` (능력) · `effects atomic` (효과) 의 `atomic` 은 **타입이 아니다.**
            //   앞 낱말이 `cap`/`effects`/`errors`… 면 그건 능력·효과 자리다 — level-3 op 은
            //   이제 **구현됐으니**(RFC-0018) 그 자리에 경고하면 도구가 자기 능력을 과소하게 말한다.
            if (j >= 1 && f->kids[j - 1]->kind == LOW_CST_ATOM) {
                proven_u8str_view_t prev = f->kids[j - 1]->tok.lex;
                if (veq(prev, "cap") || veq(prev, "effects") || veq(w, "atomic"))
                    // atomic 은 op(atomic_*)로 쓴다 — 타입 `atomic t` 는 아직 안 쓴다. 조용히 넘긴다.
                    if (veq(w, "atomic")) continue;
            }
            // ★★★ **거절한다 — 경고가 아니다** (2026-07-20).
            //
            //   `input s lock u64 .` 는 읽는 사람에게 *"이 상태는 락으로 보호된다"* 고 말한다.
            //   **아무도 그것을 검사하지 않는다** — 락은 걸리지 않는다. ⇒ 검사되지 않는
            //   안전 주장이고, 그것이 §0 이 말하는 거짓말이다.
            //
            //   ★★★ 그리고 여기엔 **더 강한 이유**가 있다: 지금 런타임은 **협조적이고 OS
            //     스레드가 하나**이며 액터 전달이 **순차**다(SPEC-008 §74 가 그렇게 적는다).
            //     ⇒ **락이 막을 대상이 아예 없다.** 이 타입은 "아직 구현 안 된 것" 이 아니라
            //     **지금은 뜻이 없는 것**이고, 쓰면 오해만 만든다. 그리고 겨룰 상대가 없으니
            //     구현해도 **시험할 수가 없다** — 시험 못 하는 안전 기계는 장식이다.
            //
            //   ★★ 같은 판단을 이 저장소가 이미 여러 번 했다: `mailbox unbounded`(진짜로 못
            //     자라는 것을 무한이라 부르지 않는다) · `bounded 0` · `cap teleporter` ·
            //     `parallel` 에 쪼갤 루프가 없을 때(E-PAR-NOLOOP, 같은 날).
            //   ☞ `atomic` 은 **다르다** — memory ordering 이 **진짜로 방출된다**(RFC-0018 §6.1).
            //     그래서 `atomic` 은 위에서 통과시킨다. **되는 것과 안 되는 것을 가른다.**
            emit(&out, "E-LOCK-NOTYET",
                 "`lock t` / `rwlock t` / `shared_read t` are level-3 shared-state types that "
                 "the language names but this compiler DOES NOT IMPLEMENT: no lock is taken, no "
                 "release happens. Writing one tells every reader the state is lock-protected while "
                 "NOTHING checks that — an unchecked safety claim is the lie PRINCIPLES.md §0 is about. "
                 "★ And today there is nothing for a lock to protect against: execution is "
                 "cooperative on ONE OS thread and actor delivery is SEQUENTIAL, so such a lock "
                 "could never even be exercised. This is refused for the same reason as "
                 "`mailbox unbounded` and `bounded 0`. Use an `actor` (sequential delivery IS the "
                 "mutual exclusion) or the `atomic_*` ops, whose memory ordering IS real (RFC-0018 "
                 "§6.1). These types come back when real OS threads do",
                 f->kids[j]->tok.line);
            break;
        }
    }

    // ★★ `satisfies` — **없는 trait 를 충족한다고 주장해도 통과했다.**
    //
    //   SPEC-003 §60: "인터페이스 = trait(구조적 충족) … `satisfies` 로 충족 확인(선택)."
    //   그런데 `trait`·`satisfies` 는 **어휘에 아예 없었다.** `satisfies nonexistent_trait .` 이
    //   조용히 통과했다 — **아무것도 가리키지 않는 주장**이다. 정확히 "검사되지 않는 중복" 이다.
    //
    //   구조적 충족(op 집합이 trait 의 요구를 만족하는가)은 **아직 구현하지 않았다.**
    //   그러면 정직한 답은 셋이다:
    //     · 이름은 **강제한다** — 없는 trait 는 오류다(E-TRAIT-UNDEF). 이건 지금 할 수 있다.
    //     · 충족 검사는 **못 한다고 말한다**(W-NOT-YET). 조용히 통과시키지 않는다.
    //     · 둘을 섞지 않는다: *프로그램이 틀렸다* 와 *도구가 아직 못 한다* 는 다른 말이다.
    {
        proven_u8str_view_t traits[128]; proven_size_t ntr = 0;
        for (proven_size_t i = 0; i < pr->nforms && ntr < 128; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            // ★ `satisfies` 는 **trait 또는 명명 계약**을 가리킨다(SPEC-002 §267).
            if ((f->kids[0]->tok.kw != LOW_KW_TRAIT && f->kids[0]->tok.kw != LOW_KW_CONTRACT) ||
                f->kids[1]->kind != LOW_CST_ATOM) continue;
            traits[ntr++] = f->kids[1]->tok.lex;
        }
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
            for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
                if (f->kids[j]->kind != LOW_CST_ATOM ||
                    f->kids[j]->tok.kw != LOW_KW_SATISFIES) continue;
                for (proven_size_t r = j + 1; r < f->nkids && f->kids[r]->kind == LOW_CST_ATOM &&
                     f->kids[r]->tok.kw == LOW_KW_NONE &&
                     !ck_clause_word(f->kids[r]->tok.lex); r++) {   // ★ 절 끝에서 멈춘다
                    bool known = false;
                    for (proven_size_t t = 0; t < ntr && !known; t++)
                        if (proven_u8str_view_eq(traits[t], f->kids[r]->tok.lex)) known = true;
                    if (!known) {
                        emit(&out, "E-TRAIT-UNDEF",
                             "`satisfies` names a trait that is not declared — a claim that points "
                             "at nothing checks nothing",
                             f->kids[r]->tok.line);
                    } else if (!ck_is_contract(pr, f->kids[r]->tok.lex)) {
                        // ★★★ **op 이 trait 을 충족한다는 주장은 이제 문법이 아니다.**
                        //   충족하는 것은 **타입**이다(`struct S satisfies T .`) — 그리고 그것은
                        //   **실제로 검사된다**(ck_trait_satisfy). RFC-0062 가 타입에 op 을
                        //   붙여 준 순간, "op 하나가 trait 을 충족한다" 는 말은 **뜻을 잃었다.**
                        emit(&out, "E-TRAIT-RECV",
                             "an OP does not satisfy a trait — a TYPE does. Write `satisfies <trait> .` "
                             "inside the struct, and declare the trait's ops as `fn <Type>.<name>` "
                             "(RFC-0062). The satisfaction is then CHECKED, not merely claimed",
                             f->kids[r]->tok.line);
                    }
                }
            }
        }
    }

    // ★★★ RFC-0057 (채택 2026-07-13) — **관측적 순수성**.
    //
    //   `fn` 은 **강제된 순수 계약**이다(SPEC-003 §27) — "호출자가 의존하는 보증".
    //   그런데 **호출자의 저장소를 고쳐 쓰면서** `effects none` 으로 통과하고 있었다:
    //
    //       fn w input s mut slice u8 . . output u64 . effects none .
    //       do set (index s 0) 9 . return len s . end        ← 호출자의 버퍼가 바뀐다
    //
    //   그런 op 은 **메모이즈할 수도, 재배치할 수도 없다.** 순수하지 않다.
    //   ⇒ **선언은 있고 강제는 없었다** — 교훈 1 그대로다. (픽스처 셋이 실제로 그러고 있었다.)
    //
    //   ★ 그러나 **지역 변이는 순수하다**(RFC-0057 옵션 B 기각): 저장소가 op 안에 **갇혀
    //     있으면** 밖에서 관측할 수 없다. 누산기를 쓴다고 proc 이 될 이유는 없다.
    //     **기계의 쓰기와 관측 가능한 효과는 다른 것이다.**
    //   ⇒ 가르는 선은 **호출자에게 보이는가**: `mut` 로 선언된 파라미터에 쓰는가.
    //   ★★★ 그런데 이 검사는 **최상위 form 만** 훑고 있었다. actor 핸들러는 **블록 안**에 있어서
    //     **한 번도 안 봤다.** 그리고 `on` 이 calc/proc 비트를 우회했으므로, **액터 상태를 고쳐
    //     쓰는 핸들러가 순수(calc)로 취급되고 아무 말도 안 들었다.** `on` 을 없애 1비트는
    //     돌아왔지만, **그 자리를 보는 눈이 없으면 1비트도 거짓말이 된다.**
    //   ⇒ 액터 안까지 본다. 그리고 `fn` 핸들러가 **상태 필드에 쓰면** 그것도 순수의 거짓말이다:
    //     상태는 **인스턴스의 것**이고, 그 변화는 **다음 메시지에게 보인다.**
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *top = pr->forms[i];
        if (top->kind != LOW_CST_FORM || !top->nkids || top->kids[0]->kind != LOW_CST_ATOM) continue;
        bool is_actor = (top->kids[0]->tok.kw == LOW_KW_ACTOR);
        const low_cst_t *ablk = (is_actor && top->kids[top->nkids - 1]->kind == LOW_CST_BLOCK)
                                  ? top->kids[top->nkids - 1] : NULL;
        // 이 actor 의 상태 필드 이름들
        proven_u8str_view_t sf[32]; proven_size_t nsf = 0;
        if (ablk)
            for (proven_size_t j = 0; j < ablk->nkids; j++) {
                const low_cst_t *st = ablk->kids[j];
                if (st->kind != LOW_CST_FORM || !st->nkids || st->kids[0]->kind != LOW_CST_ATOM) continue;
                if (st->kids[0]->tok.kw != LOW_KW_STATE) continue;
                const low_cst_t *fb = st->kids[st->nkids - 1];
                if (fb->kind != LOW_CST_BLOCK) continue;
                for (proven_size_t q = 0; q < fb->nkids && nsf < 32; q++)
                    if (fb->kids[q]->kind == LOW_CST_FORM && fb->kids[q]->nkids &&
                        fb->kids[q]->kids[0]->kind == LOW_CST_ATOM)
                        sf[nsf++] = fb->kids[q]->kids[0]->tok.lex;
            }
        // 최상위 op 하나, 또는 actor 안의 핸들러들
        proven_size_t nscan = ablk ? ablk->nkids : 1;
        for (proven_size_t z = 0; z < nscan; z++) {
            const low_cst_t *f = ablk ? ablk->kids[z] : top;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            if (f->kids[0]->tok.kw != LOW_KW_FN) continue;      // proc 은 그래도 된다
            low_op_header_t h = low_op_header(f);                   // ★ 머리는 한 번만 읽는다
            if (!h.body) continue;

            // ① 액터 상태에 쓰는가 — **다음 메시지에게 보인다.**
            bool wrote_state = false;
            for (proven_size_t q = 0; q < nsf; q++)
                if (ck_writes_name(h.body, sf[q]) || ck_writes_place(h.body, sf[q]))
                    wrote_state = true;
            if (wrote_state) {
                emit(&out, "E-EFFECT-PURITY",
                     "a `fn` message handler WRITES the actor's STATE — and that write is "
                     "visible to the NEXT message. A fn is an enforced purity contract "
                     ": callers may memoise, reorder or elide it. Declare it a "
                     "`proc` (and say `effects state`). "
                     "★ Nobody used to look here: handlers were declared with `on`, which said "
                     "NOTHING about pure-vs-procedural, and the IR read that as PURE. RFC-0046 "
                     "removed the bare-`op` default exactly so the 1 bit is always stated — `on` "
                     "had put it back. RFC-0057",
                     f->kids[0]->tok.line);
                continue;
            }

            // ② `mut` 파라미터를 통해 **호출자의** 저장소에 쓰는가
            for (proven_size_t q = 0; q < h.np; q++) {
                // ★ RFC-0132 P4b — 배열 결과의 자리(선언 패스가 끼운 `mut`)는 부른 쪽이 결과로 받는 것이다. 돌아오기 전에는 아무도 못 보므로
                //   fn 의 순수성을 깨지 않는다.
                if (h.p[q].ts < f->nkids && f->kids[h.p[q].ts]->kind == LOW_CST_ATOM && f->kids[h.p[q].ts]->synth) continue;
                if (!h.p[q].is_mut) {
                    bool mref = false;
                    for (proven_size_t k2 = h.p[q].ts; k2 < h.p[q].te; k2++)
                        if (f->kids[k2]->kind == LOW_CST_ATOM && veq(f->kids[k2]->tok.lex, "mut_ref"))
                            mref = true;
                    if (!mref) continue;
                }
                // ★ `mut_ref` 는 장소를 거치지 않고 **이름에 바로** 쓴다(`set p (add p 1)`) —
                //   `ck_writes_place` 만 보던 이 자리가 그 모양을 통째로 놓쳤다(결함 노트 #8).
                // RFC-0150 §8-25 — 그 매개변수를 다시 묶은 지역 이름도 같은 자리다(차례대로 묶이므로 한 바퀴면 사슬도 모인다)
                proven_u8str_view_t al[32]; proven_size_t nal = 0;
                al[nal++] = h.p[q].name;
                ck_mut_aliases(h.body, al, &nal, 32);
                const low_cst_t *via = NULL; bool alias_write = false;
                for (proven_size_t z2 = 0; z2 < nal && !via && !alias_write; z2++) {
                    via = ck_fn_mut_to_proc(h.body, al[z2], (const low_opinfo_t *)ops.data, ops.len);
                    if (z2 > 0 && ck_writes_place(h.body, al[z2])) alias_write = true;
                }
                if (alias_write) {
                    emit(&out, "E-EFFECT-PURITY",
                         "a `fn` WRITES through a local that views a `mut` parameter — it is the caller's storage, and that write "
                         "is visible to the CALLER (RFC-0057). Declare this op a `proc`", f->kids[0]->tok.line);
                    break;
                }
                if (via) {
                    emit(&out, "E-EFFECT-PURITY",
                         "a `fn` hands a `mut` parameter to a `proc`'s `mut` input — the proc may write it, and that write is "
                         "visible to the CALLER, the same as writing it here (RFC-0057). Declare this op a `proc`",
                         via->kids[0]->tok.line);
                    break;
                }
                if (!ck_writes_place(h.body, h.p[q].name) &&
                    !ck_writes_name(h.body, h.p[q].name)) continue;
                emit(&out, "E-EFFECT-PURITY",
                     "a `fn` WRITES through a `mut` parameter — that write is visible to the "
                     "CALLER. A fn is an enforced purity contract: callers may "
                     "memoise it, reorder it, or elide it. An op that changes caller-owned storage "
                     "can do none of those. Declare it a `proc`. (Local mutation stays pure: "
                     "storage confined to the op is not observable — a machine write is not an "
                     "observable effect. RFC-0057)",
                     f->kids[0]->tok.line);
                break;
            }
        }
    }

    // ★★★ RFC-0057 후속 — **인자를 통한 세탁을 막는다** (2026-07-22).
    //   피호출자의 `mut`/`owned`/`mut_ref` 파라미터에 **읽기 전용 장소**(공유 파라미터·불변 `let`)를
    //   넘기면 거절한다. 직접 쓰기(위 E-EFFECT-PURITY / typecheck 의 E-TYPE-MUT)만 막던 구멍이다.
    {
        const low_opinfo_t *tab0 = (const low_opinfo_t *)ops.data;
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
            low_op_header_t h = low_op_header(f);
            if (!h.body) continue;
            ck_bind_t binds[256]; proven_size_t nb = 0;
            for (proven_size_t q = 0; q < h.np && nb < 256; q++) {
                binds[nb].name = h.p[q].name;
                binds[nb].is_mut_place = ck_param_mutq(f, &h, q);
                binds[nb].ro_bytes = false;
                nb++;
            }
            ck_collect_binds(h.body, binds, &nb, 256);
            ck_launder_walk(&out, h.body, tab0, ops.len, binds, nb, pr);
            ck_window_check(&out, f, binds, nb, pr, tab0, ops.len);   // ★ 창은 타입에 적힌다 (RFC-0150 §8-32)
            ck_capkind_walk(&out, h.body, f);   // ★ 권위는 종류로 (RFC-0077 §P1-2)
            ck_capforge_walk(&out, h.body, tab0, ops.len);  // ★ 권한은 지어낼 수 없다 (RFC-0030 D2)
            ck_excl_args_walk(&out, h.body, tab0, ops.len); // ★ 쓰기 자리와 읽기 자리에 같은 저장소 (#9)
            ck_borrow_lend_walk(&out, h.body, tab0, ops.len, NULL, 0);  // ★ struct 빌려준 자 (RFC-0116 D1)
            ck_view_inval_walk(&out, h.body, tab0, ops.len);            // ★ 무효화된 출처의 뷰 (RFC-0116 D4 I)
            ck_inplace_body_check(&out, f, h.body, tab0, ops.len);      // ★ `inplace` 선언이 참인가 (RFC-0116 B2)
            ck_regeff_body_check(&out, f, h.body, tab0, ops.len);       // ★ RFC-0170 — `alloc(r)`/`state(s)`/`origin` 본문 정직성
            ck_mutref_of_ro_walk(&out, h.body, binds, nb);   // ★ `let` 은 참조로도 안 바뀐다 (#46)
            ck_mut_literal_bind_walk(&out, h.body);          // ★ 리터럴은 고칠 자리가 아니다 (#84)
            ck_typeholes_walk(&out, h.body, f, &h, pr, tab0, ops.len);  // ★ 실행까지 새던 다섯 (#31·#39·#44·#45)
            ck_method_receiver(&out, f);                     // ★ 수신자는 첫 입력 (#58)
            ck_sum_return(&out, h.body, f, &h);              // ★ sum 은 부동소수 합 (#72)
            ck_result_discard_walk(&out, h.body, h.body, tab0, ops.len);  // ★ 버려지는 실패 (#51)
            ck_value_discard_walk(&out, h.body, tab0, ops.len);           // ★ 버려지는 값 (RFC-0113 R5)
            ck_errors_unraised(&out, f, h.body, tab0, ops.len);  // ★ 한 번도 내지 않는 오류 갈래 (#51)
            ck_slashslash_walk(&out, h.body);                // ★ `//` 는 주석이 아니다 (#28)
            ck_loopword_walk(&out, h.body, false);           // ★ 반복 밖의 break (#35)
            ck_loopword_walk_d(&out, h.body, 0);             // ★ RFC-0143 — `break <n>` 의 n
            ck_fieldborrow_walk(&out, h.body);               // ★ 칸의 빌림은 안 지었다 (#20)
            ck_void_return(&out, h.body, f, &h);             // ★ void 는 값을 안 돌려준다 (#30)
            ck_inner_else(&out, h.body);                     // ★ 블록 안의 else (#66)
            ck_splat_walk(&out, h.body, NULL, 0);            // ★ splat 은 문맥에서 레인 수를 받는다 (#73)
            {   low_op_header_t hh = low_op_header(f);
                ck_cmpwidth_walk(&out, h.body, f, &hh, h.body); }   // ★ 자리에 안 들어가는 리터럴과의 비교 (#32)
            ck_foldorder_walk(&out, h.body, tab0, ops.len);        // ★ fold 단계 op 의 누산 차례 (#60)
            ck_predbool_walk(&out, h.body, tab0, ops.len);         // ★ 판정 op 은 bool (X-0061; 별칭도 X-0065)
            ck_ctxcopy_walk(&out, h.body, tab0, ops.len);          // ★ `with` 문맥은 참조 없는 복사값 (RFC-0121 §6.2)
            {   low_op_header_t hh = low_op_header(f);
                ck_collectfull_walk(&out, h.body, f, &hh);          // ★ 받는 자리가 모자란 것을 알면 거절 (X-0062)
                ck_bulk_walk(&out, h.body, f, &hh, binds, nb, tab0, ops.len, pr); }   // ★ RFC-0165 (`bulk` · `parallel bulk`)
            ck_scope_escape(&out, h.body);                   // ★ 블록 안 이름을 밖에서 (#33)
            {   // ★ 같은 쓰기 자리를 두 액터에게 (#54)
                ck_lent_t lent[64]; proven_size_t nl = 0;
                ck_actor_lend_walk(&out, h.body, binds, nb, lent, &nl, 64);
            }
            if (!ck_form_is_handler_of(pr, f)) {             // ★ 액터 밖에서 상태 칸을 읽는가 (§10.2)
                proven_u8str_view_t anames[64]; proven_size_t na = 0;
                ck_collect_actor_locals(h.body, pr, anames, &na, 64);
                if (na) ck_actorfield_walk(&out, h.body, anames, na);
            }
            // ★ A2 — 반환값 세탁: 출력이 가변 장소인 op 이 공유(읽기 전용) 입력을 돌려주면 거절.
            if (ck_output_is_mut_place(f, &h))
                ck_retlaunder_walk(&out, h.body, binds, nb, pr);
        }
    }

    // ★★★ RFC-0058 — 선형 소유권. 명세가 요구하고 있었고, 아무도 강제하지 않았다.
    {
        const low_opinfo_t *tab0 = (const low_opinfo_t *)ops.data;
        g_ck_own_mod = (proven_u8str_view_t){ 0 };
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (f->kind != LOW_CST_FORM || f->nkids < 2 ||
                f->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t kw = f->kids[0]->tok.kw;
            if (kw == LOW_KW_MODULE && ck_atom(f->kids[1])) { g_ck_own_mod = f->kids[1]->tok.lex; continue; }
            if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
            ck_ownership(&out, pr, f, tab0, ops.len);
        }
        g_ck_own_mod = (proven_u8str_view_t){ 0 };
    }

    // pass 2: each op's actual effects must be ⊆ declared
    const low_opinfo_t *tab = (const low_opinfo_t *)ops.data;
    for (proven_size_t i = 0; i < ops.len; i++)
        ck_lone_concurrent(&out, tab[i].body, tab, ops.len);   // ★ A5 — 증명 가능한 데드락
    // ★ E-CONC-DEADLOCK 전제(모듈 전역): `use`(수입) 가 없고 `chsend` 원자가 하나도 없어야
    //   프로그램이 자기완결적이고 **아무도 송신하지 않음**이 증명된다. 둘 중 하나라도 있으면
    //   외부/다른 데서 채널이 먹여질 여지가 있으므로 이 검사는 **아예 돌지 않는다**(건전성).
    {
        bool mod_has_chsend = false, mod_has_use = false;
        for (proven_size_t i = 0; i < pr->nforms; i++) {
            const low_cst_t *f = pr->forms[i]; ck_cur_form = f;
            if (ck_subtree_has_atom(f, "chsend")) mod_has_chsend = true;
            if (f && f->kind == LOW_CST_FORM && f->nkids > 0 &&
                f->kids[0]->kind == LOW_CST_ATOM && f->kids[0]->tok.kw == LOW_KW_USE)
                mod_has_use = true;
        }
        // ★ 두 층은 `chsend` 유무로 **깔끔히 갈린다**(이중 emit 방지):
        //   · chsend 가 **하나도 없다** → `ck_group_deadlock`(모듈 전역 "아무도 안 보낸다").
        //   · chsend 가 **있다**       → `ck_group_mismatch`(채널 정체 추적 — 짝 없는 수신자).
        //   둘 다 전제: `use` 없음 + 담은 op **파라미터 없음**(채널이 밖에서 안 들어온다).
        if (!mod_has_use)
            for (proven_size_t i = 0; i < ops.len; i++) {
                if (!tab[i].form || !tab[i].body) continue;    // 헤더/본체 못 보면 보수적으로 건너뜀
                low_op_header_t h = low_op_header(tab[i].form);
                if (h.np != 0 || h.too_many) continue;         // 파라미터 있으면 채널이 밖에서 올 수 있다
                if (!mod_has_chsend) ck_group_deadlock(&out, tab[i].body, tab, ops.len);
                else                 ck_group_mismatch(&out, tab[i].body, tab[i].body, tab, ops.len);
            }
    }
    for (proven_size_t i = 0; i < ops.len; i++) {
        unsigned used = walk_effects_in(tab[i].body, tab, ops.len, tab[i].mod, tab[i].form);   // ★ 제 모듈 우선 · 제 파라미터는 호출이 아니다
        // ★★★ **actor 핸들러의 상태 필드 쓰기 = state 효과**(2026-07-23). walk_effects 는 어느 이름이
        //   state 필드인지 몰라 `set bad 1`(맨 이름)을 효과로 못 셌다 — 그래서 `effects state` 핸들러가
        //   "state 를 선언했는데 안 함"(W-EFFECT-OVER)으로 오진됐다. 핸들러 body 에서 상태 필드를
        //   `set` 하면 EFF_STATE 를 더한다(actor_blk 의 필드 이름과 대조).
        if (tab[i].is_handler && tab[i].actor_blk && tab[i].body &&
            ck_handler_writes_state(tab[i].body, tab[i].actor_blk, tab, ops.len))
            used |= EFF_STATE;
        // ★★★★★ **장치 레지스터를 만지는 op 은 `unsafe` 를 한다** (2026-09-04, WO-0186 · RFC-0042).
        //   `ck_mmio` 는 그런 op 에 `cap mmio` 와 `unsafe` 를 **요구한다**. 그런데 이 워크가 그것을
        //   안 세어, 요구대로 선언한 op 이 곧바로 *"선언했는데 안 한다"*(W-EFFECT-OVER)로 경고됐다 —
        //   **요구와 경고가 서로를 부정한다.** `asm` 이 2026-08 에 같은 자리에서 고쳐졌다.
        //
        //   ★★ **낱말이 아니라 대상을 본다.** 처음엔 `builtin_effect` 에 `read_volatile`/`write_volatile`
        //     을 넣었다가 골든이 잡았다: *"volatile 은 장치의 것만이 아니다"*(RFC-0039 §9-6) —
        //     ISR 이 게시하는 잡 큐를 평범한 메모리에서 volatile 로 읽는 op 이 **거절됐다**(E-EFFECT).
        //     ⇒ `cap mmio` 를 요구할 때 쓰는 **바로 그 판정**(`ck_volatile_is_device`·
        //       `ck_field_touches_mmio`)을 여기서도 쓴다. 요구와 계수가 **같은 자리에서** 난다.
        //   ☞ *한 사실을 두 곳이 다르게 판정하면 둘 중 하나는 반드시 거짓말이 된다.*
        if (tab[i].form && (ck_volatile_is_device(pr, tab[i].form) || ck_field_touches_mmio(pr, tab[i].form)))
            used |= EFF_UNSAFE | EFF_DEVICE;   // ★ `device` 도 — 요구(E-MMIO-NOEFFECT)와 같은 판정으로 센다(RFC-0150 Q7 ⓒ)
        // ★ 인터럽트 처리기(`vector N .`)는 장치가 부른다 — `device` 를 요구하므로(E-ISR-EFFECT) 한 것으로도 센다.
        //   안 그러면 몸이 빈 처리기가 «선언했는데 안 한다» 로 울어 요구와 경고가 서로를 부정한다.
        if (tab[i].form)
            for (proven_size_t z = 2; z + 1 < tab[i].form->nkids; z++)
                if (ck_atom(tab[i].form->kids[z]) && veq(tab[i].form->kids[z]->tok.lex, "vector")) { used |= EFF_DEVICE & tab[i].declared; break; }   // 빠뜨린 것은 E-ISR-EFFECT 가 말한다 — 두 번 말하지 않는다
        // ★ 예약 블록(모듈 가변 전역)을 만지면 `state` 다 — 요구하는 쪽과 같은 판정으로(위 ★★★★★).
        if (tab[i].form && ck_touches_reserved(pr, tab[i].form))
            used |= EFF_STATE;
        // ★ RFC-0159 — 처리기가 지은 고르는 op(`<트레이트>__object.<이름>`)이 곧 `dyn` 부름을 하는 자리다(가상 테이블에서 고른다).
        { proven_u8str_view_t nm_ = tab[i].name; bool gen_ = false;
          for (proven_size_t q = 0; q + 5 <= nm_.size; q++) if (q + 9 <= nm_.size && memcmp(nm_.ptr + q, "__object.", 9) == 0) { gen_ = true; break; }
          if (gen_) used |= EFF_DYN & tab[i].declared; }
        // ★ `asm` 도 같은 규율이다 — **헤더 절로 쓴 것까지** 센다(WO-0187). 본문 워크는 문장 자리만
        //   보므로 `unsafe proc wait_irq … asm cortex_m .` 이 새어 나갔다. 요구하는 쪽(`ck_asm`)과
        //   **같은 함수**를 부른다.
        if (tab[i].form && ck_op_has_asm(tab[i].form))
            used |= EFF_UNSAFE;
        // ★ RFC-0083 L1 — subeffecting 은 **폐포 하에서** 판정한다: I ⊑ D ⟺ close(I) ⊆ close(D).
        //   그러면 `concurrent` 를 선언하면 `wait` 사용을 덮고(concurrent ⊇ wait), `wait` 만 선언하고
        //   `concurrent` 를 하면 새어 나온다(E-EFFECT). 포함관계가 이 한 줄에서 대수적으로 강제된다.
        // ★★★★★ RFC-0120 — **흡수가 여기서 멈춘다.** `absorbs machine <이름> .` 을 적은 op 은
        //   `unsafe` 를 «선언한 것» 으로 쳐서 leak 에서 빠진다 — 그러나 **시그니처에는 싣지 않는다**.
        //   그래서 부르는 쪽은 아무것도 적지 않는다. 그 자리가 장부에 남고 게이트가 센다(§5.2-6).
        //   ☞ 나머지 효과는 그대로 샌다: 흡수는 `unsafe` 하나만 멈춘다.
        unsigned declared_eff = tab[i].self_declared;
        if (tab[i].form && ck_absorbs_machine(tab[i].form, NULL)) declared_eff |= EFF_UNSAFE;
        unsigned leak = eff_close(used) & ~eff_close(declared_eff);
        if (leak) {
            // ★ 오류 쪽도 같은 자리다 — 파일을 아는 노드를 손에 쥐고 있으므로 함께 싣는다.
            // ★★★ **어느 효과가 새는지 말한다** (2026-09-14). `leak` 은 여기 있었는데 문장은 «어떤 효과» 라고만 했다.
            emit_at(&out, tab[i].is_calc ? "E-EFFECT-CALC" : "E-EFFECT", NULL, tab[i].body);
            low_diag_t *last = (low_diag_t *)out.diags.data + (out.diags.len - 1);
            char names[96]; size_t no = 0; names[0] = 0;
            static const unsigned bits[] = { EFF_IO, EFF_ALLOC, EFF_HEAP, EFF_STATE, EFF_PANIC,
                                             EFF_UNSAFE, EFF_ATOMIC, EFF_CONCURRENT, EFF_WAIT };
            for (size_t b = 0; b < sizeof bits / sizeof bits[0]; b++) {
                if (!(leak & bits[b])) continue;
                int w = low_bfmt(names + no, sizeof names - no, "{}`{}`", proven_arg_cstr(no ? ", " : ""), proven_arg_cstr(effect_name(bits[b])));
                if (w < 0 || (size_t)w >= sizeof names - no) break;
                no += (size_t)w;
            }
            if (!no) low_bfmt(names, sizeof names, "{}", proven_arg_cstr(effect_name(leak)));
            if (tab[i].is_calc)
                low_bfmt(last->detail, sizeof last->detail,
                         "this fn is declared pure but performs {} — make it a `proc` with `effects …`, or remove the effect", proven_arg_cstr(names));
            else
                low_bfmt(last->detail, sizeof last->detail,
                         "this op performs {}, which its `effects` clause does not declare — add it to `effects …`, "
                         "or stop calling what needs it", proven_arg_cstr(names));
        }
        // ★★★ **W-EFFECT-OVER** (RFC-0007) — 반대 방향: **선언했는데 안 하는** 효과. 명시적으로
        //   effects 절을 쓴 proc 에서만(기본 unrestricted proc 은 판정 안 함). 안 하는 걸 선언하면
        //   호출자가 없는 비용을 떠안는다 — effect 는 계약이고, 지키지 않는 계약은 정직하지 않다.
        if (tab[i].explicit_eff) {
            // ★ 핸들러가 panic 하면 `effects state` 는 만족된 것으로 본다(panic 함의) — 안 그러면
            //   panic 만 하는 핸들러가 "state 선언했는데 안 함" 으로 거짓 경고된다(vm_restart boom).
            unsigned used_over = used;
            if (tab[i].is_handler && (used & EFF_PANIC)) used_over |= EFF_STATE;
            // ★★ **호출자 저장소에 쓰면 `state` 를 적은 것이 과장이 아니다** (결함 노트 #4 · #16 · #63).
            //   `mut`/`mut_ref` 매개변수와 `collect into <매개변수>` 는 **부르는 쪽이 보는 자리**에
            //   쓴다 — 순수성 쪽은 그것을 그렇게 판정하는데(E-EFFECT-PURITY) 이 경고만 안 세어,
            //   같은 몸을 `proc … effects state .` 로 정직하게 적으면 «선언했는데 안 한다» 고 울었다.
            //   ☞ 요구하지는 않는다(그것은 언어 설계를 바꾸는 일이다) — **적은 것을 부정하지 않을 뿐**이다.
            if (tab[i].form && ck_writes_caller_storage(tab[i].form)) used_over |= EFF_STATE;
            unsigned over = tab[i].declared & ~used_over & ~EFF_NOPRIM;   // ★ 추론할 원시어가 없는 여섯은 묻지 않는다
            // ★★★★ RFC-0112 D7 — `via <타입>` 으로 들어온 효과는 **그 타입이 할 수 있는 것**의 합이다. 이 op 이
            //   그 가운데 일부만 부르는 것(예: `grow` 만)은 과장이 아니다 — 그 몫은 경고에서 뺀다.
            if (tab[i].form) {
                const low_cst_t *of = tab[i].form;
                for (proven_size_t z = 1; z + 1 < of->nkids; z++)
                    if (of->kids[z]->kind == LOW_CST_ATOM && veq(of->kids[z]->tok.lex, "via") &&
                        of->kids[z + 1]->kind == LOW_CST_ATOM)
                        over &= ~ck_via_effects(of->kids[z + 1]->tok.lex);
            }
            // ★★★★★ **몸이 없는 op 은 셀 것이 없다** (2026-09-06). `extern` 은 몸이 C 에 있다
            //   (RFC-0063). 그런데 이 경고는 그런 선언에도 붙었고 — 그 자리는 **도구가 요구한
            //   선언**이다: `effects unsafe` 를 빼면 `E-FFI-NOEFFECT`·`E-UNSAFE-UNUSED` 로 거절한다.
            //   **요구하고 나서 그 요구를 지킨 것을 경고했다**(코퍼스 27 건, 전부 `extern`).
            //   ☞ *요구와 경고가 서로를 부정하면 둘 중 하나는 거짓말이다* — 같은 모양을
            //     `read_volatile` 에서 한 번 고쳤다(WO-0186). 여기가 그 셋째 자리다.
            if (over && !tab[i].body) over = 0;
            // ★ RFC-0163 — 지은 감싸개(`<op>::parallel`)의 `concurrent` 는 나눔 그 자체다(몸의 부름을 C 백엔드가 나눈다)
            if (over && low_is_par_wrap(tab[i].name)) over = 0;
            if (over) {
                // ★★★★ **어느 효과인지 말한다** (2026-09-06). 이 경고는 넉 달 동안
                //   *"선언한 효과 하나를 안 한다"* 고만 말했다 — 그런데 그 정보(`over`)는
                //   **바로 여기 있었다**. 그래서 코퍼스의 204 건을 «표가 낡은 자리» 와
                //   «선언이 과장인 자리» 로 가르려면 사람이 op 마다 소스를 읽어야 했고,
                //   그 값이 비싸서 **아무도 안 갈랐다**.
                //   ☞ *가진 사실을 말하지 않는 진단은, 그것을 다시 알아내는 값만큼 사람을 태운다.*
                //   (바로 위 `E-EFFECT` 자리에 `(void)effect_name; // kept for future richer
                //    messages` 가 넉 달 있었다 — 그 «나중» 이 오늘이다.)
                // ★ 문장은 `detail` 에 짓고 `msg` 가 그것을 가리킨다 — 스택 버퍼를 주면
                //   대롱거린다(`ir_fail_buf` 가 같은 이유로 같은 자리를 쓴다).
                warn_at(&out, "W-EFFECT-OVER", NULL, tab[i].body);
                low_diag_t *last = (low_diag_t *)out.diags.data + (out.diags.len - 1);
                // ★ 넘친 효과를 **모두** 말한다(2026-10-22) — 첫 하나만 말하면 `unsafe` 가 `device` 를 가렸다.
                char onames[128]; size_t oo = 0; onames[0] = 0;
                for (unsigned bit = 1; bit && bit <= EFF_DYN; bit <<= 1) {
                    if (!(over & bit)) continue;
                    int w = low_bfmt(onames + oo, sizeof onames - oo, "{}`{}`", proven_arg_cstr(oo ? ", " : ""), proven_arg_cstr(low_effect_bit_name(bit)));
                    if (w < 0 || (size_t)w >= sizeof onames - oo) break;
                    oo += (size_t)w;
                }
                low_bfmt(last->detail, sizeof last->detail,
                         "this op DECLARES {} but never PERFORMS it. A declared effect is a cost "
                         "the caller must budget for (a pure caller cannot call an `io` op). Drop it, "
                         "or — if a future version will perform it — say so (RFC-0007)",
                         proven_arg_cstr(onames));
                last->msg = NULL;
            }
        }
        // ★★ **믿고 넘어간 선언을 알린다** (RFC-0150 Q7 ⓐ, 2026-10-21). `lock`·`device`·`page_fault`·
        //   `blocking`·`cancel`·`detach` 는 그 일을 하는 기본 연산이 없다 — 처리기는 몸이 정말 그 일을
        //   하는지 볼 수 없고, 적은 대로 믿는다(정본 §7 (2a)). 부르는 쪽으로 번지고 등급 검사에는 쓰인다.
        //   읽는 사람이 «검사된 선언» 으로 알지 않게, 무엇을 믿었는지 말한다.
        if (tab[i].explicit_eff && tab[i].body && (tab[i].declared & EFF_NOPRIM)) {
            char names[96]; size_t no = 0; names[0] = 0;
            static const unsigned np[] = { EFF_LOCK, EFF_PAGEFAULT, EFF_BLOCKING, EFF_CANCEL, EFF_DETACH };
            for (size_t b = 0; b < sizeof np / sizeof np[0]; b++) {
                if (!(tab[i].declared & np[b])) continue;
                int w = low_bfmt(names + no, sizeof names - no, "{}`{}`", proven_arg_cstr(no ? ", " : ""), proven_arg_cstr(low_effect_bit_name(np[b])));
                if (w < 0 || (size_t)w >= sizeof names - no) break;
                no += (size_t)w;
            }
            warn_at(&out, "W-NOT-YET", NULL, tab[i].body);
            low_diag_t *last = (low_diag_t *)out.diags.data + (out.diags.len - 1);
            low_bfmt(last->detail, sizeof last->detail,
                     "this op declares {}, which the compiler takes on trust: no built-in op performs it, so "
                     "nothing checks that the body really does. The word still reaches callers and counts "
                     "against the tier (canon §7 (2a))", proven_arg_cstr(names));
            last->msg = NULL;
        }
    }

    proven_array_destroy(&ops);
    low_formidx_free(&g_ck_fx); ck_hand_free();
    return out;
}
