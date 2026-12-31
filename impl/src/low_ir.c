// low_ir.c — S5b: MVP core (+slices/records/result) → stack IR + SCC Merkle hashing.
#include "low_mem.h"   /* ★ W-20261112-0207 — proven 할당기(low_heap · low_scratch) */
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */
#include "proven/utf.h"
#include "low_hwm.h"
#include "low_ir.h"
#include "low_typecheck.h"
#include "low_ir_priv.h"
#include "low_arity.h"
extern char **environ;   // ★ cap env (RFC-0030 D2′) — 호스트 프로파일 전용

#include <limits.h>
#include <stdarg.h>   // ★ 증명 운반 검사(cert_put)의 가변 인자
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// ★★★ 호스트 잎의 **결함 주입기** (RFC-0075 S5) — 유일한 원본. 방출기도 같은 바이트를 찍는다.
#include <dirent.h>     // ★ 디렉터리 순회 (RFC-0069 §6 — opendir/readdir/closedir)
#include "low_sha256.h"
#include "low_sha512.h"        // ★ SHA-256 **한 벌** — VM 은 컴파일, 백엔드는 문자열화
#include "proven_sys_random.h" // ★ 난수 리프 (RFC-0090 N3b) — OS 엔트로피 한 자리
#include "proven_sys_time.h"   // ★ 시계 리프 (RFC-0090 N1) — proven_c_lib 이 이미 준다
#include <sys/socket.h> // ★ 소켓 리프 (socketpair/send/recv — cap net)
#include <netinet/in.h> // ★ 네트워크 면 (sockaddr_in · TCP loopback)
#include <arpa/inet.h>  // ★ htons/htonl
#include <unistd.h>     // ★ close (소켓/파일 fd)
#include <sys/stat.h>   // ★ 파일 타입 질의 (RFC-0069 §6 — stat/S_ISDIR/S_ISREG)
#include <errno.h>      // ★ readdir 의 끝(NULL·errno==0) vs 오류(NULL·errno!=0) 를 가른다
#include <termios.h>    // ★ cap tty — raw 모드(에코·행버퍼 끄기)
#include <sys/ioctl.h>  // ★ cap tty — 화면 크기(TIOCGWINSZ)
#include <ucontext.h>   // ★★★ green thread — 태스크 중단(yield)을 위한 코루틴(VM 오라클 전용)

#include "low_token.h"
#include "low_diag.h"
#include "low_blake3.h"
#include "low_smt.h"    /* ★ REQ-0004: 손으로 넣던 관계 특수경우들을 **일반 절차**로 (후속 M) */

/* IR_MAXLOCALS — low_ir_priv.h (VM 의 지역 칸 수와 **같은 수**여야 한다) */
/* IR_MAXLOOP — low_ir_priv.h */
/* IR_MAXPATCH — low_ir_priv.h */
// ★★ 한계는 **하나의 수**여야 한다. `IR_MAXOPS` 는 256 인데 `IR_MAXDEFS` 는 **128 이었다** —
//   같은 한계의 **두 표현**이고, 반드시 갈렸다(교훈 7). 갈린 자리에서 무슨 일이 있었나:
//   op 이 128 개를 넘으면 `ir_def_hashes` 가 **조용히 돌아섰고**, 그러면 **모든 def 해시가 0** 이
//   됐다. **내용 주소화가 통째로 꺼지고 모든 op 이 같은 주소를 갖는다** — 경고 한 줄 없이.
//   내용 주소화는 이 언어의 **정체성 기제**다(SPEC-011). 그게 조용히 사라졌다.
//   ★ 실측 시점의 픽스처 전체가 **122 op** 이었다. **벼랑에서 여섯 걸음.**
/* IR_MAXOPS — low_ir_priv.h */
/* IR_MAXDEFS — low_ir_priv.h */
/* IR_INIT_ENUMV — low_ir_priv.h */
/* IR_MAXENUMPF — low_ir_priv.h */
/* IR_INIT_ALIAS — low_ir_priv.h */
/* IR_INIT_MAKES — low_ir_priv.h */
/* IR_INIT_ERRS — low_ir_priv.h */
// ★ 문자열 리터럴은 **자기 한계**를 가진다(2026-07-26). 전에는 IR_INIT_ERRS(64)를 같이 썼는데,
//   유니코드 속성 표처럼 리터럴이 곧 데이터인 모듈이 들어오자 오류 이름 개수와 무관한 이유로
//   한계에 부딪혔다 — 상수를 빌려 쓰면 한계가 **엉뚱한 이름**으로 나타난다.
/* IR_INIT_STRS — low_ir_priv.h */
/* IR_STRBUF — low_ir_priv.h */
/* IR_MAXCOND — low_ir_priv.h */

 bool veq(proven_u8str_view_t v, const char *s) { return proven_u8str_view_eq(v, proven_u8str_view_from_cstr(s)); }
 bool is_atom(const low_cst_t *n) { return n && n->kind == LOW_CST_ATOM; }

// ── build context ─────────────────────────────────────────────────────────────

// RFC-0052 S2: 로워링이 값의 (폭, 부호)를 추적한다 — 런타임 부호 충실성의 전제.
// known=false 는 '미상'(리터럴·비정수) — join 의 항등원이며, 그 경우 기존 동작(부호 있음)으로 후퇴한다.
/* ityp_t — low_ir_priv.h 로 옮겼다 (WO-0164: 구간분석이 쓴다) */

// ★ ensures 절 하나: `ensures <cmp> ret <N>` — 출구에서 강제되고, 증명되면 사라지고,
//   호출자에게는 **결과 구간**으로 넘어간다.
// ★★★ **다섯 번째 복사본**이었다. `ensures le ret <N>` 의 우변을 **리터럴만** 받았고,
//   변수면 **조용히 건너뛰었다**(`ensures le ret b .` 가 아무 일도 안 했다).
//   ⇒ 우변을 **이름으로도** 들고, `ir_contract_operand` 로 싣는다.
/* ir_ens_t — low_ir_priv.h */

 const ityp_t ITY_UNK = { false, 0, false, false, false, 0, 0 };
// ★ `tyname` — 이 지역의 **선언된 타입 이름**(구조체·별칭). 수신자 우선 호출(`s..area`)이
//   그것으로 op 을 찾는다: `<tyname>.area`. 전엔 IR 이 타입의 **수치 정보만** 들고 있었다.
// ★ `bset_w` — 이 지역이 **비트셋**이면 그 **선언 폭**(1..64), 아니면 0. `contains`/`remove`/
//   집합삽입 `add` 의 원소 범위검사와 `complement` 의 마스크가 이 폭을 **피연산자에서** 읽어
//   IR 에 굽는다(네이티브는 비트셋을 폭 없는 워드로 낮추므로 런타임엔 폭을 알 수 없다).
// ★ `narrowed` — 이 지역이 페이로드 enum 이고 `guard isa <이 지역> <변형>` 로 **좁혀졌으면**
//   그 변형 이름(RFC-0080 §4.6). 비어 있으면 안 좁혀진 것. `get` 이 이걸 보고 접근을 강제한다.
/* ir_local_t — low_ir_priv.h */

/* ir_loop_t — low_ir_priv.h */


/* ir_ctx_t — low_ir_priv.h 로 옮겼다 (WO-0164: 구간분석이 쓴다) */


// ★ 계약 피연산자를 싣는 **유일한 답** (정의는 아래). 다섯 곳이 각자 하던 일이다.
 bool ir_contract_operand(ir_ctx_t *c, proven_u8str_view_t v, proven_u32 line);

// ★★★ **단형화 인스턴스 안에서 터진 진단은 반쪽이다** (RFC-0084 §2.3).
//   틀의 줄은 옳지만, 저자가 **쓴 적 없는 코드**의 줄이다 — C++ 템플릿 오류가 악명 높은 이유가
//   정확히 이것이다. 저자가 쓴 것은 **호출/사용 한 줄**이고, 그 줄을 같이 말해야 고칠 수 있다.
//   ⇒ 지금 낮추는 def 이 인스턴스(`#`)면 **NOTE 를 하나 더** 낸다: "여기서 만들어졌다".
static void ir_mono_note(ir_ctx_t *c) {
    if (!c->pr || !c->def_name.size) return;
    bool inst = false;
    for (proven_size_t i = 0; i < c->def_name.size; i++)
        if (c->def_name.ptr[i] == (proven_u8)'#') inst = true;
    if (!inst) return;
    for (proven_size_t i = 0; i < c->pr->nsites; i++) {
        if (!proven_u8str_view_eq(c->pr->sites[i].name, c->def_name)) continue;
        if (!c->pr->sites[i].line) return;
        low_diag_t n = { .sev = LOW_SEV_NOTE, .code = "N-MONO-SITE",
                         .msg = "…and THIS is the line that asked for that instance — the error above "
                                "is inside a GENERIC template you did not write. The template's line is "
                                "right; what was missing is WHERE it was instantiated. Fix the type "
                                "argument here, or state the requirement on the template's boundary",
                         .line = c->pr->sites[i].line, .col = 0 };
        (void)proven_array_push(&c->out->diags, &n);
        return;
    }
}
 void ir_diag(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = line, .col = 0,
                     .file = low_cst_file_for_line(c->def_form, line) };
    (void)proven_array_push(&c->out->diags, &d);
    ir_mono_note(c);
}
 void ir_fail(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line) {
    if (!c->failed) ir_diag(c, code, msg, line);
    c->failed = true;
}

// ★★★★ **못 세우는 계약은 «못 세운다» 고 말해야 한다** (2026-09-07, 소유자 지시 «경고 신설»).
//   진입 계약이 아는 모양은 몇 가지뿐이고, 그 밖의 모양은 여기서 **말없이 버려졌다**:
//   `requires lt (div n 8) (len s) .` 는 경고도 에러도 없이 사라졌고, 읽는 사람은
//   *"이 op 은 범위를 계약으로 막는다"* 고 믿었다. 그 믿음이 틀렸다.
//   ⇒ 오늘은 분석도 그 모양을 안 배우므로 **불건전하지는 않다**. 그래서 에러가 아니라
//     **경고**다 — 그러나 «조용함» 이라는 가장 나쁜 성질은 없앤다.
//   ☞ *못 지킬 약속은 안 적는 편이 낫고, 도구가 못 지킬 약속은 도구가 그렇다고 말해야 한다.*
//   (사연: docs/known-defects/compound-requires-ignored.md)
// ★★ **경고는 저자에게 하는 말이지, 실행이 나르는 값이 아니다** (2026-09-07, 실측이 가르쳐 줌).
//   처음엔 언제나 냈다. 그랬더니 골든 넷이 깨졌다 — VM 과 네이티브의 출력을 **바이트로** 견주는
//   검사들이었고, VM 쪽에만 경고 줄이 붙었기 때문이다. 그리고 그것이 옳은 신호다:
//   `--run` 의 표준출력은 프로그램의 답이고, `--emit-c` 의 것은 C 소스다.
//   ⇒ 저자를 향한 도구(`--check` · `--ir`)에서만 켠다. 실행은 조용하다.
//   ☞ *경고를 아무 데나 내면, 그 출력을 읽는 기계가 먼저 깨진다.*
// ★★ 그리고 **문장 안에 다른 진단 코드를 적지 않는다**: 처음엔 «상수 호출은 여전히
//   E-CONTRACT-IMPOSSIBLE 로 거절된다» 라고 썼는데, 예제를 컴파일해 `E-…` 를 grep 하는
//   검사(`check-spec-code`)가 그 글자를 보고 **멀쩡한 예제를 실패로 고발했다.**
//   ☞ *진단 문장은 사람이 읽지만, 진단 «코드» 는 기계가 읽는다. 문장 안에 코드를 적으면 둘이 섞인다.*
static bool g_warn_author = false;
void low_ir_set_author_warnings(bool on) { g_warn_author = on; }
bool low_ir_author_warnings(void) { return g_warn_author; }

// ★★★ **어느 파일의 몇 째 줄인가, 그리고 한 번만** (2026-09-07, 130 자리를 가르다 드러남).
//   처음엔 줄만 실었다. 그런데 이 경고가 붙는 절은 대개 **라이브러리**에 있고 단형화가
//   그 op 을 인스턴스마다 다시 만든다 ⇒ ⓐ 줄 번호는 파일마다 1 부터 다시 시작하므로
//   **엉뚱한 파일의 그 줄**을 가리켰고(`vm_vecgen.low:76` 은 그냥 `end .` 이었다)
//   ⓑ 같은 절이 인스턴스 수만큼 되풀이됐다(코퍼스 130 중 101 이 그 되풀이였다).
//   ⇒ 파일을 함께 싣고, **(파일·줄)이 같은 것은 한 번만** 낸다.
//   ☞ *같은 사실을 여러 번 세면 그 수는 «얼마나 나쁜가» 가 아니라 «얼마나 복제됐나» 를 잰다.*
void ir_warn_at(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line,
                const char *file) {
    if (!g_warn_author) return;
    for (proven_size_t i = 0; i < c->out->diags.len; i++) {
        const low_diag_t *o = PROVEN_ARRAY_GET(&c->out->diags, low_diag_t, i);
        if (o->code == code && o->line == line && o->file == file) return;   // 이미 말했다
    }
    low_diag_t d = { .sev = LOW_SEV_WARNING, .code = code, .msg = msg, .line = line, .col = 0,
                     .file = file };
    (void)proven_array_push(&c->out->diags, &d);
}
// ★ 런타임에 만든 문장을 싣는다 — `msg` 는 **포인터로 보관**되므로 스택 버퍼를 그대로 주면
//   대롱거린다. 진단이 스스로 들고 있는 `detail` 로 **복사**한다(그 자리가 그러라고 있다).
// ★ 방출 자리가 수리를 **알 때**는 그것을 실어 보낸다. 표(low_repair.c)는 나머지를 맡는다 —
//   그 파일의 규율 ②가 그렇게 적혀 있다: *"방출 자리가 d->repair 를 채웠으면 그쪽이 이긴다."*
void ir_fail_r(ir_ctx_t *c, const char *code, const char *msg,
                      const char *repair, proven_u32 line) {
    if (c->failed) return;
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = line, .col = 0,
                     .repair = repair, .file = low_cst_file_for_line(c->def_form, line) };
    (void)proven_array_push(&c->out->diags, &d);
    c->failed = true;
}

// ★★★ `alloc_bytes <뿌리> capacity <n>` 의 표식 (RFC-0112 D8(7) · WO-0219) — **필수**다. 전엔 있으면 건너뛰고 없어도
//   통과했다(`alloc_bytes al 8` 이 시험 코퍼스 여섯 자리에 있었다). 한 개념 한 철자.
bool ir_capacity_mark(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, proven_u32 line) {
    if (*pos < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "capacity")) { (*pos)++; return true; }
    ir_fail(c, "E-ALLOC-CAPACITY-MARK",
            "`alloc_bytes` spells its size with the `capacity` marker — `alloc_bytes al capacity 16`. "
            "The marker is required (RFC-0112 D8(7)): the root and the size are otherwise two bare "
            "operands, and the operand-omitted form `alloc_bytes capacity n` is only told apart from "
            "a named root by the marker", line);
    return false;
}

static void ir_undef_emit(ir_ctx_t *c, const char *msg, const low_cst_t *nd);
void ir_fail_buf(ir_ctx_t *c, const char *code, const char *msg, proven_u32 line) {
    if (!c->failed) {
        low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .line = line, .col = 0,
                         .file = low_cst_file_for_line(c->def_form, line) };
        proven_size_t n = 0;
        while (msg[n] && n + 1 < sizeof d.detail) { d.detail[n] = msg[n]; n++; }
        d.detail[n] = '\0';
        d.msg = NULL;
        (void)proven_array_push(&c->out->diags, &d);
        // ★ `msg` 는 NULL 로 둔다 — 문장은 그 원소의 `detail` 에 있고 렌더러는 `low_diag_text` 로 읽는다
        //   (2026-09-14: `msg = detail` 로 가리키면 배열이 재할당될 때 옛 자리를 가리켰다).
        ir_mono_note(c);
    }
    c->failed = true;
}
 int ir_word_arity(const low_ir_t *ir, low_irw_t w, proven_i64 a);

// ⊑ 격자의 join (NumericLattice.v 의 join — 두 피연산자 중 하나, 발명하지 않는다).
// 미상(known=false)은 항등원처럼 작동한다: join(unk, T) = T.
ityp_t ity_of_word(proven_u8str_view_t v);   // ★ 아래 정의를 앞당겨 쓴다(IRW_CALL 의 결과 타입)
 ityp_t ity_alias_lookup(const void *cv, proven_u8str_view_t w);
static ityp_t ity_join(ityp_t a, ityp_t b) {
    if (!a.known) return b;
    if (!b.known) return a;
    if (a.flt != b.flt) return ITY_UNK;                 // kind 혼합 — S1 이 거부했다
    if (a.flt) return a.bits >= b.bits ? a : b;         // f32 ⊑ f64
    if (a.sign == b.sign) return a.bits >= b.bits ? a : b;
    return ITY_UNK;                                     // 부호 충돌 — S1 이 거부했다
}
// 폭·부호·kind 를 명령에 싣는다. 미상이면 0 → VM 은 기존 경로로 후퇴.
static proven_i64 ity_meta(ityp_t t) {
    if (!t.known) return 0;
    return IR_TY_KNOWN | (t.sign ? IR_TY_SIGNED : 0) | (t.flt ? IR_TY_FLT : 0) | t.bits;
}

static low_irw_t ir_tsrc[64];        // ★ RFC-0148 S0 — 그림자 스택의 칸마다, 그 값을 낸 낱말
static int ir_list_untyped = -1;
const char *low_irw_name(low_irw_t w);
static void ir_tpush(ir_ctx_t *c, ityp_t t) {
    if (c->tsp >= 64) { c->tstk_bad = true; return; }
    c->tstk[c->tsp++] = t;
}
// ★★ 2026-12-31 (W-20261231-0806 · RFC-0154 §8-45) — **변환의 대상 낱말 → 명령의 표식.** 기계 타입 · 별칭 · `newtype` · `bits N` 을 한 길로 읽는다.
//   전에는 낱말을 읽는 자리마다 «비트 / 8» 을 따로 셈했다: `bits 10` 이 한 바이트가 됐고, `f32` 의 별칭은 네 바이트 **정수** 가 됐다
//   (`type r f32 . cast r 1.5` = 1). 크기 있는 수가 아니면 거짓.
bool ir_cast_target(ir_ctx_t *c, proven_u8str_view_t w, proven_i64 *meta) {
    if (veq(w, "bool")) { *meta = 1; return true; }   // 검사층이 거절한다(E-TYPE-KIND) — 같은 자리를 두 번 말하지 않는다
    ityp_t t = ity_of_word(w);
    if (!t.known) t = ity_alias_lookup(c, w);
    if (!t.known) t = ity_alias_lookup(c, ir_strip_mod(c, w));
    if (!t.known || !t.bits) return false;
    *meta = t.flt ? (t.bits == 32 ? (proven_i64)IR_CAST_F32 : 0) : low_cast_meta(t.bits, t.sign);
    return true;
}
// ★★★ RFC-0149 §6.12 — **값이 그대로인 변환은 내지 않는다.** 원천과 대상이 둘 다 64 비트이고 부호가 같으면(64 비트 대상의
//   `usize` ↔ `u64` 가 그렇다) 어떤 값도 그대로 들어간다 — 검사할 것이 없다. 옮김 뒤로 첨자와 값이 만나는 자리마다 `cast` 가
//   끼는데, 그 하나하나가 실행 중의 범위 검사였다. 타입 그림자의 꼭대기만 대상 타입으로 바꾼다. (`narrow_try` 는 꼴이 달라 낸다.)
bool ir_cast_is_identity(ir_ctx_t *c, proven_i64 meta) {
    if (c->tstk_bad || c->tsp == 0 || (meta & IR_POL_CHK) || (meta & 0xff) != 8 || low_cast_bits(meta) != 64) return false;
    ityp_t t = c->tstk[c->tsp - 1];
    if (!t.known || t.flt || t.bits != 64 || t.sign != ((meta & IR_SGN_BIT) != 0)) return false;
    c->tstk[c->tsp - 1] = (ityp_t){ true, 64, t.sign, false, false, 0, 0 };
    return true;
}
// ★★★ RFC-0148 S2 — **알맹이 타입 낱말**: 선언의 타입 낱말들에서 한정자와 그릇을 벗긴 첫 낱말. `mut slice u8` → `u8` · `option pt` → `pt` ·
//   `result u8 e` → `u8`. 그림자는 그릇의 칸에 «거기서 꺼내면 나오는 것» 을 싣는다(슬라이스 지역이 원소 타입을 싣는 것과 같은 규칙이다).
proven_u8str_view_t ir_content_word(const low_cst_t *f, proven_size_t s, proven_size_t e) {
    for (proven_size_t z = s; z < e && z < f->nkids; z++) {
        if (!is_atom(f->kids[z])) {
            // ★ RFC-0150 §6.0.6 — `option (owned node)`: 괄호 안이 `owned <이름>` 일 때만 그 이름이다(다른 괄호 꼴은 종전대로 모른다)
            const low_cst_t *g = f->kids[z];
            while (g && g->kind == LOW_CST_GROUP && g->nkids == 1) g = g->kids[0];
            if (g && g->kind == LOW_CST_FORM && g->nkids == 2 && is_atom(g->kids[0]) && is_atom(g->kids[1]) && veq(g->kids[0]->tok.lex, "owned"))
                return g->kids[1]->tok.lex;
            break;
        }
        proven_u8str_view_t w = f->kids[z]->tok.lex;
        if (veq(w, "mut") || veq(w, "owned") || veq(w, "ref") || veq(w, "mut_ref") || veq(w, "slice") || veq(w, "vec") ||
            veq(w, "option") || veq(w, "result") || veq(w, "array")) continue;
        return w;
    }
    return (proven_u8str_view_t){ 0 };
}
static ityp_t ity_of_cname(ir_ctx_t *c, proven_u8str_view_t w) {
    if (!w.size) return ITY_UNK;
    ityp_t t = ity_of_word(w);
    if (!t.known) t = ity_alias_lookup(c, w);
    if (!t.known) t = ity_alias_lookup(c, ir_strip_mod(c, w));
    return t;
}
// ★ 낱말을 낸 자리가 결과의 타입을 더 잘 알 때(갈래의 알맹이 칸 · 상태 칸) 그림자의 꼭대기를 고쳐 적는다.
ityp_t ity_of_word_c(ir_ctx_t *c, proven_u8str_view_t w) { return ity_of_cname(c, w); }
void ir_tset_top(ir_ctx_t *c, proven_u8str_view_t cname) {
    if (c->tstk_bad || c->tsp == 0 || c->tsp > 64 || !cname.size) return;
    ityp_t t = ity_of_cname(c, cname);
    if (t.known) c->tstk[c->tsp - 1] = t;
    c->tnam[c->tsp - 1] = cname;
}
static ityp_t ir_tpop(ir_ctx_t *c) {
    if (c->tsp == 0) { c->tstk_bad = true; return ITY_UNK; }
    return c->tstk[--c->tsp];
}
// ★★ 2026-11-11 (W-20261111-2031) — **갈림길을 지나도 그림자는 남는다.** 값 안에서 갈리는 낮추기(`value_or` · `nonzero_or` · `and` · `or`)는
//   `BR` 에서 그림자를 비웠다(문장 경계로 보았다) — 그 아래 칸들(먼저 계산한 피연산자)의 타입이 지워져, 뒤따르는 셈이 미상으로 물러났다:
//   `div a. value_or o. 3 . .`(`u64`)가 부호 있게 나눠 9 / (2^64−1) = 2^64−9 를 냈다(VM · 네이티브 같이). 갈리기 전에 그림자를 받아 두고,
//   합쳐진 뒤 되살려 결과 한 칸을 얹는다.
void ir_tsave(const ir_ctx_t *c, ir_tsave_t *sv) {
    sv->sp = c->tsp; sv->bad = c->tstk_bad;
    for (proven_size_t z = 0; z < c->tsp && z < 64; z++) { sv->t[z] = c->tstk[z]; sv->n[z] = c->tnam[z]; sv->src[z] = ir_tsrc[z]; }
}
void ir_trestore(ir_ctx_t *c, const ir_tsave_t *sv, ityp_t top, proven_u8str_view_t topn) {
    c->tsp = sv->sp; c->tstk_bad = sv->bad;
    for (proven_size_t z = 0; z < sv->sp && z < 64; z++) { c->tstk[z] = sv->t[z]; c->tnam[z] = sv->n[z]; ir_tsrc[z] = sv->src[z]; }
    if (c->tsp < 64) { ir_tsrc[c->tsp] = IRW_CALL; c->tnam[c->tsp] = topn; }
    ir_tpush(c, top);
}

// ── RFC-0054: 타깃 표 — **나무 + 축 값** (§8-6, 2026-10-24 소유자 «2와 3을 섞는 것으로» · 2026-10-25 «대상 목록은 나무구조로 지금 변경해 주세요») ──
//   전에는 아홉 줄이 평평했고, 줄마다 열일곱 칸을 다 적었다. 칩이 늘면 같은 값이 여러 줄에 되풀이되어 하나를 고칠 때 다른 줄을
//   빠뜨리기 쉽다. ⇒ 마디마다 **부모를 물려받고, 그 마디가 바꾸는 축 값만** 적는다. 펼친 값은 도구가 보여 준다(`--targets`).
//   묶음 마디(`pick` 이 거짓 — `lowent` · `riscv32` · `avr`)는 기계 이름이 아니다: `--target` 도 `asm target` 도 받지 않는다.
//   ★ 축 낱말 — `word=64|32|16` 은 주소 폭 · 포인터 크기 · 정렬 · 슬라이스 상한 · 128 비트 정수 · 곱셈기 폭을 그 폭의 기본으로,
//     `env=hosted|bare` 는 부동 장치 · 힙 · 부동 · POSIX · 쪽 크기를 그 환경의 기본으로 둔다. 뒤에 적은 낱말이 앞을 덮는다.
//     나머지는 칸 하나씩: be addr ptr align caps fpu heap float simd posix slice cache page check int128 mul limb.
//   ★ max_slice_len(`slice`) — **주소공간에서 나온 상한**. 64 비트는 2^48(현실적 가상주소), 32 비트는 2^31, 16 비트는 2^15
//     (두 위치의 차가 `idiff` 에 든다 — 정본 §8.13 (2c) 의 할당 상한 «가장 큰 `idiff`» 와 같은 수이고, C 도 PTRDIFF_MAX 를 넘는
//     객체를 만들지 않는다).
//     ★★★ 2026-11-25 (X-0092 ③) — 32 비트는 **2^24 였다**(«MMU 없는 기계의 넉넉한 상한»). 그런데 `alloc_bytes` 는 2^31 − 1 바이트까지
//     주고(§8.13 (2c)), 호스트 32 비트(`mips_be` · `riscv32`)는 malloc 으로 그만큼을 실제로 받는다. 분석은 «길이 ≤ 2^24» 를 사실로 심어
//     `idx t. len s. .` 의 경계 검사를 지웠고, 32 MiB 조각을 건네자 네이티브가 버퍼 밖을 읽었다(ASan · `docs/known-defects/
//     slice-cap-32bit-below-alloc.md`). 상한은 **만들 수 있는 가장 긴 조각 이상**이어야 한다 — 작게 잡으면 약속이 아니라 거짓이다. 보수적으로 잡는다: 이 수를 넘는 슬라이스는
//     만들 수 없다는 **약속**이므로, 크게 잡을수록 약속이 약해지고 작게 잡을수록 더 많이 지워진다. 조절은 `word=` 의 기본 하나거나
//     그 마디의 `slice=` 다(소유자 요구: "차후 조절 가능").
typedef struct {
    const char *name;
    const char *parent;   // NULL = 뿌리. 부모는 표에서 **앞에** 선다(돌아오는 고리가 생길 수 없다)
    bool        pick;     // 기계 이름인가
    const char *axes;     // 이 마디가 바꾸는 축 값만
} ir_tnode_t;
static const ir_tnode_t IR_TREE[] = {
    { "lowent",    NULL,       false, "word=64 env=hosted be=0 caps=0 simd=0 cache=64 check=0 limb=0 atomld=8 atom=8" },
    { "x86_64",    "lowent",   true,  "simd=16 limb=64" },   // SSE2 baseline = 128-bit · 조각 64 = 잰 값(RFC-0152 §9.5)
    { "arm64",     "lowent",   true,  "simd=16" },           // NEON mandatory (ARMv8) = 128-bit
    { "riscv64",   "lowent",   true,  "" },                  // baseline: 벡터(RVV) 는 opt-in ext → 없음
    // ★★★★★ **Windows — 크로스 빌드까지만** (2026-08-19, 소유자 결정).
    //   RFC-0069 §6.7 의 승격 조건 넷 중 ①②만 연다: 타깃이 있고, `--emit-c` 가 그 타깃에서
    //   **빌드된다**. ③(왕복 성질을 골든이 잼)·④(host-fault 가 그쪽 잎에서 돎)는 **실행**이
    //   필요한데 이 저장소에 Windows 도 wine 도 없다 ⇒ §6.7 은 **Proposed 로 남는다.**
    //   ☞ 그래서 이 타깃은 *"Windows 를 지원한다"* 가 아니라 *"POSIX 를 안 쓰는 프로그램이
    //     Windows 로 건너간다"* 를 뜻한다. POSIX 전용 잎은 **컴파일 시 거절**한다 —
    //     mingw 에서 헤더가 없다고 터지게 두는 것보다, 이유를 아는 자리에서 먼저 우는 편이 낫다.
    { "win64",     "lowent",   true,  "simd=16 posix=0 limb=64" },   // 조각 64 = 잰 값(2026-10-23 · Windows 11 VM · RFC-0152 §9.8)
    { "mips_be",   "lowent",   true,  "word=32 be=1 cache=32" },     // 빅엔디안 대표. MSA opt-in → baseline SIMD 없음
    { "cortex_m",  "lowent",   true,  "word=32 env=bare cache=4 atomld=4 atom=4 sf32=2" },   // ★ sf32=2 — 소프트웨어 `f32` 를 지었으나 실행해 보지 않았다(W-20261113-1253)   // ★ RFC-0054 §8-8 — LDREX/STREX 는 4 바이트까지(8 은 libatomic 이 없어 링크가 멈췄다)  // freestanding: no_heap · no_float · SIMD 없음
    // RFC-0152 (2026-10-23, 소유자 «Cortex M0을 위한 줄을 따로 둡시다») — `cortex_m` 과 같고 곱셈기만 다르다: M0 · M0+ 는 32×32 곱의
    //   아래 32 비트만 낸다고 알려져 있어(확인하지 않았다) 위 절반까지 한 번에 나오는 곱은 16×16 이다. 재지 않은 대상이라 조각 폭도 곱셈기 폭(16).
    { "cortex_m0", "cortex_m", true,  "mul=16 atom=0" },   // ★ ARMv6-M 은 읽고-쓰기 원자 명령이 없다(잰 값: 1 · 2 · 4 · 8 바이트 모두 __atomic_* 부름)
    { "riscv32",   "lowent",   false, "word=32" },   // 묶음 — 일반 줄 · ESP32 줄은 아직 없다(RFC-0054 §8-6, 쓸 칩 작업이 생길 때)
    // ★★ RFC-0137 P5 — **첫 능력 포인터 대상: CHERIoT** (2026-10-04, 소유자 결정 Q6). 32 비트 RISC-V 마이크로컨트롤러 · 주소 32 비트 ·
    //   포인터(능력) 8 바이트 · 정렬 8 · 정수에서 포인터를 만들 수 없다. 운영체제 · 힙 · 부동 장치가 없다(cortex_m 과 같은 프리스탠딩 칸).
    //   지금은 **컴파일까지** 잰다(CHERIoT clang · `toolchains/cheriot-tools-*`) — 실행은 그 툴체인의 시뮬레이터로 뒤에.
    { "cheriot",   "riscv32",  true,  "env=bare ptr=8 align=8 caps=1 cache=8 sf32=2" },   // ★ sf32=2 — 실행해 보지 않은 소프트웨어 `f32`
    // ★★ RFC-0054 §8-7 — **AVR, 첫 8 비트 기계** (2026-10-25, 소유자 «곱셈기 폭 8비트 지원도 넣어 주세요»). 주소 16 비트 · 포인터 2 바이트 ·
    //   정렬 1 · 곱셈 명령은 8×8→16(`mul`). 잰 값: clang `-mmcu=atmega328p` 의 `__SIZEOF_POINTER__` 2 · `__BIGGEST_ALIGNMENT__` 1 ·
    //   `__AVR_HAVE_MUL__` 1 (2026-10-25). 조각 폭은 곱셈기보다 좁을 수 없다 — 16 이다(`low_ir_limb_bits`).
    { "avr",       "lowent",   false, "word=16 env=bare align=1 cache=1 mul=8 sf32=1" },   // ★ sf32 — avr-gcc 의 소프트웨어 `float`(QEMU 에서 잼 · 2026-11-08)
    //   ATmega328P(Arduino Uno · Nano). 내고 돌린다 — 2026-10-25 avr-gcc 16.2 로 짓고 qemu-system-avr `uno` 에서 돌린 답이 VM 과 같았다
    //   (`scripts/avr-build.py` · `archdev.sh avr`, RFC-0054 §8-7 A2 · A3). 그 전에는 word16 처럼 번역까지만이었다.
    { "atmega328p","avr",      true,  "" },
    //   같은 칸 값의 칩 셋(RFC-0054 §8-7 A4, 2026-10-25 W-20261025-1351). 잰 값: avr-gcc 16.2 `-mmcu=…` 의 `__SIZEOF_POINTER__` 2 ·
    //   `__SIZEOF_INT__` 2 · `__SIZEOF_SIZE_T__` 2 · `__BIGGEST_ALIGNMENT__` 1 · `__AVR_HAVE_MUL__` 1. 다른 것은 칸 밖이다 — RAM(8 KB · 2.5 KB · 6 KB) ·
    //   2560 의 3 바이트 PC(함수 포인터는 2 바이트 그대로, 링커의 발판을 지난다) · 4809 의 플래시가 데이터 주소에 비친다는 것.
    //   2560 은 QEMU `mega2560` 에서 돌려 맞댄다. 32U4 · 4809 는 QEMU 에 보드가 없어 **짓는 데까지** 잰다(`scripts/avr-build.py`).
    { "atmega2560","avr",      true,  "" },
    { "atmega32u4","avr",      true,  "" },
    { "atmega4809","avr",      true,  "" },
    // ★★ RFC-0149 §6.14 — **16 비트 주소: 번역까지만** (2026-10-13, 소유자 결정 «가»). 실제 기계의 이름이 아니다 — `usize` · `idiff` 가
    //   16 비트일 때 같은 글이 서는지를 재는 자리다(`scripts/check-size-width.py`). 힙 · 부동 · POSIX 가 없는 프리스탠딩 칸이고,
    //   슬라이스 길이의 상한은 2^15 다. `check` 가 참이라 방출 · 실행은 거절된다.
    { "word16",    "lowent",   true,  "word=16 env=bare cache=2 check=1 sf32=2" },   // ★ sf32=2 — 실행해 보지 않은 소프트웨어 `f32`(번역까지만인 칸)
};
enum { IR_NTREE = sizeof IR_TREE / sizeof IR_TREE[0] };
static low_target_t ir_tres[IR_NTREE];   // 펼친 값 — 처음 물을 때 한 번 채운다
static bool ir_tres_ok;
static const low_target_t *ir_tgt;       // 고른 대상(안 고르면 x86_64)

// 축 낱말 하나를 칸에 적는다. 모르는 낱말 · 값이면 false.
static bool ir_axis(low_target_t *t, const char *k, size_t kn, const char *v) {
    char *e = NULL;
    long long n = 0;
    if (v[0] == '2' && v[1] == '^') { long long p = strtoll(v + 2, &e, 10); if (p < 1 || p > 62) return false; n = 1LL << p; }
    else n = strtoll(v, &e, 10);
    const bool num = e && e != v && (*e == ' ' || *e == '\0');
    #define K(s) (kn == sizeof(s) - 1 && memcmp(k, s, kn) == 0)
    if (K("env")) {
        const bool hosted = strncmp(v, "hosted", 6) == 0 && (v[6] == ' ' || v[6] == '\0');
        const bool bare   = strncmp(v, "bare", 4) == 0 && (v[4] == ' ' || v[4] == '\0');
        if (!hosted && !bare) return false;
        t->has_fpu = hosted; t->no_heap = bare; t->no_float = bare; t->posix = hosted; t->page_size = hosted ? 4096 : 0;
        return true;
    }
    if (!num) return false;
    if (K("word")) {
        if (n != 16 && n != 32 && n != 64) return false;
        t->addr_bits = (proven_u8)n; t->ptr_bytes = t->ptr_align = (proven_u8)(n / 8);
        t->max_slice_len = n == 64 ? (proven_i64)1 << 48 : n == 32 ? (proven_i64)1 << 31 : (proven_i64)1 << 15;
        t->int128 = n == 64; t->mul_bits = (proven_u8)n;
        return true;
    }
    if (K("addr"))   { if (n != 16 && n != 32 && n != 64) return false; t->addr_bits = (proven_u8)n; return true; }
    if (K("ptr"))    { if (n < 1 || n > 16) return false; t->ptr_bytes = (proven_u8)n; return true; }
    if (K("align"))  { if (n < 1 || n > 16) return false; t->ptr_align = (proven_u8)n; return true; }
    if (K("mul"))    { if (n != 8 && n != 16 && n != 32 && n != 64) return false; t->mul_bits = (proven_u8)n; return true; }   // 정본 §5.3 (4c)
    if (K("atomld")) { if (n != 0 && n != 1 && n != 2 && n != 4 && n != 8) return false; t->atom_ldst = (proven_u8)n; return true; }
    if (K("atom"))   { if (n != 0 && n != 1 && n != 2 && n != 4 && n != 8) return false; t->atom_rmw = (proven_u8)n; return true; }
    if (K("limb"))   { if (n != 0 && n != 16 && n != 32 && n != 64) return false; t->limb_bits = (proven_u8)n; return true; }
    if (K("simd"))   { if (n < 0 || n > 64) return false; t->simd_bytes = (proven_u8)n; return true; }
    if (K("slice"))  { if (n < 1) return false; t->max_slice_len = n; return true; }
    if (K("cache"))  { if (n < 1) return false; t->cache_line = (proven_u32)n; return true; }
    if (K("page"))   { if (n < 0) return false; t->page_size = (proven_u32)n; return true; }
    if (K("sf32"))   { if (n < 0 || n > 2) return false; t->soft_f32 = (proven_u8)n; return true; }   // 0 못 지음 · 1 잼 · 2 지었으나 안 잼(W-20261113-1253)
    if (n != 0 && n != 1) return false;
    if (K("be"))     { t->big_endian = n; return true; }
    if (K("caps"))   { t->ptr_caps = n; return true; }
    if (K("fpu"))    { t->has_fpu = n; return true; }
    if (K("heap"))   { t->no_heap = !n; return true; }
    if (K("float"))  { t->no_float = !n; return true; }
    if (K("posix"))  { t->posix = n; return true; }
    if (K("check"))  { t->check_only = n; return true; }
    if (K("int128")) { t->int128 = n; return true; }
    #undef K
    return false;
}
static proven_size_t ir_tnode_find(const char *name) {
    for (proven_size_t i = 0; i < IR_NTREE; i++) if (strcmp(IR_TREE[i].name, name) == 0) return i;
    return IR_NTREE;
}
// 마디 i 를 펼친다: 뿌리부터 i 까지 차례로 축 값을 덮는다. 표가 틀렸으면(모르는 부모 · 축) 무엇이 틀렸는지 적고 false.
static bool ir_tnode_resolve(proven_size_t i, low_target_t *out, char *err, size_t errn) {
    proven_size_t chain[16]; int depth = 0;
    for (proven_size_t j = i; ; ) {
        if (depth == 16) { low_bfmt(err, errn, "`{}`: the tree is deeper than 16", proven_arg_cstr(IR_TREE[i].name)); return false; }
        chain[depth++] = j;
        if (!IR_TREE[j].parent) break;
        proven_size_t p = ir_tnode_find(IR_TREE[j].parent);
        if (p >= j) { low_bfmt(err, errn, "`{}`: parent `{}` is not an earlier node", proven_arg_cstr(IR_TREE[j].name), proven_arg_cstr(IR_TREE[j].parent)); return false; }
        j = p;
    }
    *out = (low_target_t){ 0 };
    for (int d = depth - 1; d >= 0; d--) {
        for (const char *s = IR_TREE[chain[d]].axes; *s; ) {
            while (*s == ' ') s++;
            if (!*s) break;
            const char *k = s; while (*s && *s != '=' && *s != ' ') s++;
            if (*s != '=' || !ir_axis(out, k, (size_t)(s - k), s + 1)) {
                low_bfmt(err, errn, "`{}`: bad axis value near `{:.24}`", proven_arg_cstr(IR_TREE[chain[d]].name), proven_arg_cstr(k)); return false;
            }
            while (*s && *s != ' ') s++;
        }
    }
    out->name = IR_TREE[i].name;
    if (out->ptr_bytes * 8 < out->addr_bits) { low_bfmt(err, errn, "`{}`: a pointer narrower than the address", proven_arg_cstr(out->name)); return false; }
    return true;
}
// 표는 소스에 박혀 있으므로 틀리면 **처리기의 결함**이다 — 단위 시험이 모든 마디를 펼쳐 본다(`low_ir_target_tree_ok`).
static void ir_tres_fill(void) {
    if (ir_tres_ok) return;
    for (proven_size_t i = 0; i < IR_NTREE; i++) {
        char err[160];
        if (!ir_tnode_resolve(i, &ir_tres[i], err, sizeof err)) { low_fpf(low_stderr(), "lowentc: internal: target table: {}\n", proven_arg_cstr(err)); abort(); }
    }
    ir_tres_ok = true;
    if (!ir_tgt) ir_tgt = &ir_tres[ir_tnode_find("x86_64")];
}
bool low_ir_target_tree_ok(char *err, size_t errn) {
    low_target_t t;
    for (proven_size_t i = 0; i < IR_NTREE; i++) if (!ir_tnode_resolve(i, &t, err, errn)) return false;
    return true;
}
const low_target_t *low_ir_target_named(const char *name) {
    ir_tres_fill();
    proven_size_t i = ir_tnode_find(name);
    return i < IR_NTREE && IR_TREE[i].pick ? &ir_tres[i] : NULL;
}
bool low_ir_target_is_group(const char *name) {
    proven_size_t i = ir_tnode_find(name);
    return i < IR_NTREE && !IR_TREE[i].pick;
}
// 고른 대상이 그 마디이거나 그 아래인가 — `machine.is_cortex_m` 이 `cortex_m0` 에서도 참인 까닭이 이것이다.
static bool ir_tgt_under(const char *node) {
    for (proven_size_t j = ir_tnode_find(low_ir_target()->name); j < IR_NTREE; ) {
        if (strcmp(IR_TREE[j].name, node) == 0) return true;
        if (!IR_TREE[j].parent) break;
        j = ir_tnode_find(IR_TREE[j].parent);
    }
    return false;
}
// `--targets` — 나무와 펼친 값을 표로 낸다(탭으로 가른 줄). 마지막 칸이 그 마디가 적은 축 값이다.
void low_ir_print_targets(low_out_t *f) {
    ir_tres_fill();
    low_puts(f, "tree\tname\tparent\tpick\taddr_bits\tptr_bytes\tptr_align\tptr_caps\tbig_endian\thas_fpu\tno_heap\tno_float\tsimd_bytes\t"
          "posix\tmax_slice_len\tcache_line\tpage_size\tcheck_only\tint128\tmul_bits\tlimb_bits\taxes\tatom_ldst\tatom_rmw\n");
    for (proven_size_t i = 0; i < IR_NTREE; i++) {
        int depth = 0;
        for (proven_size_t j = i; IR_TREE[j].parent; j = ir_tnode_find(IR_TREE[j].parent)) depth++;
        const low_target_t *t = &ir_tres[i];
        const unsigned limb = t->limb_bits ? t->limb_bits : t->mul_bits < 16 ? 16u : t->mul_bits;
        for (int d_ = 0; d_ < depth * 2; d_++) low_putc(f, ' ');   // 들여쓰기(전엔 `%*s`)
        low_fpf(f, "{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
                proven_arg_cstr(IR_TREE[i].pick ? IR_TREE[i].name : "·"), proven_arg_cstr(IR_TREE[i].name), proven_arg_cstr(IR_TREE[i].parent ? IR_TREE[i].parent : "-"),
                PROVEN_ARG((int)(IR_TREE[i].pick)), PROVEN_ARG((unsigned)(t->addr_bits)), PROVEN_ARG((unsigned)(t->ptr_bytes)), PROVEN_ARG((unsigned)(t->ptr_align)), PROVEN_ARG((int)(t->ptr_caps)), PROVEN_ARG((int)(t->big_endian)), PROVEN_ARG((int)(t->has_fpu)), PROVEN_ARG((int)(t->no_heap)),
                PROVEN_ARG((int)(t->no_float)), PROVEN_ARG((unsigned)(t->simd_bytes)), PROVEN_ARG((int)(t->posix)), PROVEN_ARG((long long)((long long)t->max_slice_len)), PROVEN_ARG((unsigned)(t->cache_line)), PROVEN_ARG((unsigned)(t->page_size)), PROVEN_ARG((int)(t->check_only)),
                PROVEN_ARG((int)(t->int128)), PROVEN_ARG((unsigned)(t->mul_bits)), PROVEN_ARG((unsigned)(limb)), proven_arg_cstr(IR_TREE[i].axes), PROVEN_ARG((unsigned)(t->atom_ldst)), PROVEN_ARG((unsigned)(t->atom_rmw)));
    }
}
 bool g_smt_on = true;
void low_ir_set_smt(bool on) { g_smt_on = on; }
 bool g_rng_on = false;
void low_ir_set_ranges(bool on) { g_rng_on = on; }

// ★★★ **질의를 표준 형식으로도 낸다** (`--emit-smt`, 후속 M).
//   왜 필요한가: 우리 절차가 *"모순이다"* 라고 말할 때, **다른 솔버도 같은 말을 하는가**를
//   물을 수 있어야 한다. SMT-LIB2 는 그 물음의 공용어다(Z3·CVC5·Yices 가 전부 읽는다).
//   ☞ 이것은 게이트의 재료이지 컴파일의 일부가 아니다 — 방출은 요청할 때만 한다.
//   ★ 그리고 이 출구는 **부정된 목표까지 그대로** 낸다: 외부 솔버가 `unsat` 이라고 답해야
//     우리가 지운 것이 옳다. 목표를 빼고 내면 그 대조는 아무것도 대조하지 않는다.
static bool g_smt_emit = false;
static low_out_t *g_smt_out = NULL;
void low_ir_set_smt_emit(bool on) { g_smt_emit = on; g_smt_out = low_stdout(); }

 void smt_emit_query(const low_ir_def_t *d, proven_size_t pc, const low_smt_sys_t *s) {
    if (!g_smt_emit || !g_smt_out) return;
    low_puts(g_smt_out, "; ── query: ");
    low_write(g_smt_out, d->name.ptr, d->name.size);
    low_fpf(g_smt_out, " @{} — expect unsat ─────────────\n", PROVEN_ARG((size_t)((size_t)pc)));
    for (proven_size_t i = 0; i < s->nv; i++)
        low_fpf(g_smt_out, "(declare-const x{} Int)\n", PROVEN_ARG((size_t)((size_t)i)));
    for (proven_size_t j = 0; j < s->nc; j++) {
        low_puts(g_smt_out, "(assert (<= (+");
        for (proven_size_t i = 0; i < s->nv; i++)
            low_fpf(g_smt_out, " (* {} x{})", PROVEN_ARG((long long)((long long)s->row[j].a[i])), PROVEN_ARG((size_t)((size_t)i)));
        low_fpf(g_smt_out, " {}) 0))\n", PROVEN_ARG((long long)((long long)s->row[j].c)));
    }
    low_puts(g_smt_out, "(check-sat)\n");
}

// ★ 정본 §5.6 (3) — 표에 없는 이름은 **거부**한다(false). 전에는 조용히 무시해 기본 기계(x86_64)로 지었다 —
//   `--target cheriot` 를 잘못 친 `--target cheriott` 가 호스트 빌드로 «통과» 했다.
// RFC-0152 — 큰 수 셈이 쓰는 조각 폭: `--limb-bits` 가 덮으면 그 값, 아니면 대상 표의 잰 값, 그것도 없으면 곱셈기 폭.
static unsigned g_limb_bits;
void low_ir_set_limb_bits(unsigned bits) { g_limb_bits = bits; }
// ★ 정본 §5.3 (4c) — 잰 값이 없으면 곱셈기 폭을 따르되, 조각은 16 비트보다 좁지 않다(곱셈기 8 비트인 AVR 도 조각은 16).
unsigned low_ir_limb_bits(void) {
    const low_target_t *t = low_ir_target();
    return g_limb_bits ? g_limb_bits : t->limb_bits ? t->limb_bits : t->mul_bits < 16 ? 16u : t->mul_bits;
}
bool low_ir_set_target(const char *name) {
    const low_target_t *t = low_ir_target_named(name);
    if (t) ir_tgt = t;
    return t != NULL;
}
// 기계 이름(`pick`)만 센다 — 묶음 마디는 이름이 아니다.
proven_size_t low_ir_target_count(void) {
    proven_size_t n = 0;
    for (proven_size_t i = 0; i < IR_NTREE; i++) n += IR_TREE[i].pick;
    return n;
}
const char *low_ir_target_name(proven_size_t i) {
    for (proven_size_t j = 0; j < IR_NTREE; j++) if (IR_TREE[j].pick && i-- == 0) return IR_TREE[j].name;
    return NULL;
}
unsigned low_lbuf_max(void) { return low_ir_target()->no_heap ? LOW_LBUF_MAX_FREE : LOW_LBUF_MAX; }   // RFC-0135 S3
const low_target_t *low_ir_target(void) { ir_tres_fill(); return ir_tgt; }
static proven_size_t g_fixed_bytes;   // 0 = 타깃이 정한다
void low_ir_set_fixed_bytes(proven_size_t n) { g_fixed_bytes = n; }
proven_size_t low_ir_fixed_bytes(void) {
    if (g_fixed_bytes) return g_fixed_bytes;
    return low_ir_target()->no_heap ? (proven_size_t)LOW_FIXED_BYTES_BOARD : (proven_size_t)LOW_FIXED_BYTES;
}
unsigned low_ptr_slot(void) {
    unsigned b = low_ir_target()->ptr_bytes < 8 ? 8u : (unsigned)low_ir_target()->ptr_bytes;
    return (b + 7u) & ~7u;
}
unsigned low_ptr_slot_align(void) { return low_ir_target()->ptr_align < 8 ? 8u : (unsigned)low_ir_target()->ptr_align; }
bool low_ir_target_known(proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < IR_NTREE; i++)
        if (IR_TREE[i].pick && proven_u8str_view_eq(name, proven_u8str_view_from_cstr(IR_TREE[i].name))) return true;
    return false;
}

// `machine.<prop>` → comptime 상수. 없는 속성이면 false 를 돌려주고 *found = false.
 proven_i64 ir_machine(proven_u8str_view_t v, bool *found) {
    *found = true;
    const low_target_t *t = low_ir_target();
    if (veq(v, "machine.big_endian"))    return t->big_endian;
    if (veq(v, "machine.little_endian")) return !t->big_endian;
    if (veq(v, "machine.ptr_width"))     return t->addr_bits;   // 옛 이름 — 주소 폭(RFC-0137: 포인터 크기와 다를 수 있다)
    if (veq(v, "machine.addr_bits"))     return t->addr_bits;
    if (veq(v, "machine.mul_bits"))      return t->mul_bits;            // RFC-0152 R1 — 곱셈기 폭(대상의 사실)
    if (veq(v, "machine.limb_bits"))     return low_ir_limb_bits();     // RFC-0152 — 큰 수 셈이 쓰는 조각 폭(`--limb-bits` 가 덮는다)
    if (veq(v, "machine.ptr_bytes"))     return t->ptr_bytes;
    if (veq(v, "machine.ptr_align"))     return t->ptr_align;
    if (veq(v, "machine.ptr_caps"))      return t->ptr_caps;
    if (veq(v, "machine.max_slice_len")) return t->max_slice_len;
    // ★ RFC-0104 §8-7 — 배치를 정하는 두 수. **질의이지 정책이 아니다**(자동 repack 없음).
    if (veq(v, "machine.cache_line"))    return t->cache_line;
    if (veq(v, "machine.page_size"))     return t->page_size;
    if (veq(v, "machine.has_fpu"))       return t->has_fpu;
    if (veq(v, "machine.no_heap"))       return t->no_heap;
    if (veq(v, "machine.no_float"))      return t->no_float;
    if (veq(v, "machine.is_x86_64"))     return strcmp(t->name, "x86_64") == 0;
    if (veq(v, "machine.is_arm64"))      return strcmp(t->name, "arm64") == 0;
    if (veq(v, "machine.is_cortex_m"))   return ir_tgt_under("cortex_m");   // M0 줄도 Cortex-M 이다 — 나무에서 그 아래다
    if (veq(v, "machine.is_cortex_m0"))  return strcmp(t->name, "cortex_m0") == 0;
    if (veq(v, "machine.is_riscv64"))    return strcmp(t->name, "riscv64") == 0;
    *found = false;
    return 0;
}
// 조건이 comptime 상수인가 — 지금은 `machine.<prop>` 원자 하나만(최소 구현, RFC-0054 §9 C1)
/* IR_MAXOPT — low_ir_priv.h */
/* ir_opt_t — low_ir_priv.h 로 옮겼다 (WO-0164: 구간분석이 쓴다) */

 ir_opt_t     g_opt[IR_MAXOPT];
 proven_size_t g_nopt;
/* ir_cfg_t — low_ir_priv.h */

 ir_cfg_t     g_cfg[IR_MAXOPT];
 proven_size_t g_ncfg;

void low_ir_config_reset(void) { g_ncfg = 0; }
void low_ir_config_add(const char *name, const char *value) {
    if (g_ncfg >= IR_MAXOPT) return;
    low_bfmt(g_cfg[g_ncfg].name, sizeof g_cfg[0].name, "{}", proven_arg_cstr(name));
    low_bfmt(g_cfg[g_ncfg].val, sizeof g_cfg[0].val, "{}", proven_arg_cstr(value));
    g_ncfg++;
}
proven_size_t low_ir_config_count(void) { return g_ncfg; }

 ir_opt_t *ir_opt_find(proven_u8str_view_t n) {
    for (proven_size_t i = 0; i < g_nopt; i++)
        if (proven_u8str_view_eq(n, proven_u8str_view_from_cstr(g_opt[i].name))) return &g_opt[i];
    return NULL;
}
 bool ir_opt_num(proven_u8str_view_t v, proven_i64 *out) {
    if (veq(v, "on") || veq(v, "true"))  { *out = 1; return true; }
    if (veq(v, "off") || veq(v, "false")) { *out = 0; return true; }
    proven_i64 n = 0; bool any = false;
    for (proven_size_t i = 0; i < v.size; i++) {
        if (v.ptr[i] < (proven_u8)'0' || v.ptr[i] > (proven_u8)'9') return false;
        n = n * 10 + (v.ptr[i] - (proven_u8)'0'); any = true;
    }
    *out = n;
    return any;
}

 bool ir_comptime_cond(ir_ctx_t *c, const low_cst_t *f, proven_size_t start, proven_size_t end,
                             proven_i64 *val) {
    (void)c;
    // ★★★ **구성 값은 comptime 상수다** (RFC-0036 D5 × RFC-0054 D2).
    //   `if config smp do … end` 는 **컴파일 시점에 접힌다** — 꺼진 가지는 생성물에 **없다**.
    //   그런데 `#ifdef` 와 달리 **두 가지 모두 파싱·타입 검사를 받는다**: 꺼진 코드가 썩지 않는다.
    {
        const low_cst_t *g = NULL;
        if (end == start + 1) {
            // ★ 나무 경로에서는 `config smp` 가 GROUP(FORM(...)) 으로 온다. 벗기지 않으면
            //   **평평할 때만 접히고 나무에서는 안 접힌다** — 그러면 같은 프로그램이 두 개의
            //   def 해시를 갖는다. 내용주소화가 그것을 **즉시 고발했다**(RFC-0012 = 오라클).
            const low_cst_t *u = f->kids[start];
            while (u && (u->kind == LOW_CST_GROUP) && u->nkids == 1) u = u->kids[0];
            if (u && u->kind == LOW_CST_FORM) g = u;
        }
        else if (end == start + 2 && is_atom(f->kids[start]) && veq(f->kids[start]->tok.lex, "config"))
            g = f;   // 평평한 형태: `if config smp do`
        if (g) {
            proven_size_t hi = (g == f) ? start : 0;
            if (g->nkids > hi + 1 && is_atom(g->kids[hi]) && veq(g->kids[hi]->tok.lex, "config") &&
                is_atom(g->kids[hi + 1])) {
                ir_opt_t *o = ir_opt_find(g->kids[hi + 1]->tok.lex);
                if (o) { *val = o->val; return true; }
            }
        }
    }
    if (end != start + 1 || !is_atom(f->kids[start])) return false;
    proven_u8str_view_t v = f->kids[start]->tok.lex;
    if (v.size < 8 || memcmp(v.ptr, "machine.", 8) != 0) return false;
    bool found;
    *val = ir_machine(v, &found);
    return found;
}

// ★ 2026-12-31 (정본 §6.2.14 (2b)) — 이 낱말이 스택 꼭대기의 값을 `range` 자리에 넣으면 그 자리의 두 끝을 낸다.
static const low_ir_sfield_t *ir_rec_field(ir_ctx_t *c, proven_u8str_view_t rec, proven_u8str_view_t fname) {   // 칸 이름을 등록하지 않는다(표의 순서가 바뀐다)
    if (!rec.size || !c->out) return NULL;
    bool ok; const proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, rec), &ok);
    if (!ok) return NULL;
    for (proven_size_t z = 0; z < c->out->structs[si].nf; z++)
        if (proven_u8str_view_eq(c->out->structs[si].f[z].name, fname)) return &c->out->structs[si].f[z];
    return NULL;
}
// 꼭대기의 구조체가 바이트에서 왔을 수 있는가 — 창 · 구조체 슬라이스의 원소 · 매개변수 · 부름의 답이면 그 칸을 아무도 재지 않았을 수 있다.
//   아니라고 말하는 것은 하나뿐이다: 그 자리에서 지은(`MAKE` — 칸마다 쟀다) 값을 `let` 으로 묶은 이름.
static bool ir_from_bytes(ir_ctx_t *c) {
    if (!c->code.len) return true;
    const low_ir_ins_t *in = ir_at(c, c->code.len - 1);
    return !(in->w == IRW_MAKE || (in->w == IRW_LOAD && (proven_size_t)in->a < c->nlocals && c->locals[in->a].made));
}
static void ir_rg_before(ir_ctx_t *c, low_irw_t w, proven_i64 a) {
    low_ir_rg_t g = { 0 };
    if (w == IRW_STORE) { if ((proven_size_t)a < c->nlocals) g = c->locals[a].rg; }
    else if (w == IRW_FSTORE && !c->tstk_bad && c->tsp >= 2 && c->tsp <= 64) {
        const low_ir_sfield_t *f = (proven_size_t)a < c->out->nfields ? ir_rec_field(c, c->tnam[c->tsp - 2], c->out->fields[a]) : NULL;
        if (f) g = f->rg;
    } else if (w == IRW_ISTORE && !c->tstk_bad && c->tsp >= 3 && c->tsp <= 64) {
        const ityp_t t = c->tstk[c->tsp - 3];
        if (t.known && t.has_rng) g = (low_ir_rg_t){ .has = true, .sign = t.sign, .bits = t.bits, .lo = t.rlo, .hi = t.rhi };
    }
    if (g.has) ir_rg_guard(c, &g, c->cur_form ? c->cur_form->line : 0);
}
 proven_size_t ir_emit(ir_ctx_t *c, low_irw_t w, proven_i64 a) {
    if (!c->rg_busy) {
        if (c->rg_call && !c->failed) {   // 부름이 끝났다 — 부른 op 이 `mut_ref u8` 로 받아 범위 밖의 값을 적었을 수 있다
            c->rg_call = false;
            for (proven_u8 q = 0; q < c->nrg_mref; q++) {
                c->rg_busy = true; ir_emit(c, IRW_LOAD, (proven_i64)c->rg_mref[q]); c->rg_busy = false;
                ir_rg_guard(c, &c->locals[c->rg_mref[q]].rg, c->cur_form ? c->cur_form->line : 0);
                c->rg_busy = true; ir_emit(c, IRW_DROP, 0); c->rg_busy = false;
            }
        }
        if (w == IRW_STORE || w == IRW_FSTORE || w == IRW_ISTORE) ir_rg_before(c, w, a);
        if (w == IRW_STORE && (proven_size_t)a < c->nlocals && !c->locals[a].name.size && !c->locals[a].ty.known && !c->locals[a].elem.known &&
            !c->tstk_bad && c->tsp && c->tsp <= 64 && c->tstk[c->tsp - 1].known && c->tstk[c->tsp - 1].has_rng) c->locals[a].elem = c->tstk[c->tsp - 1];   // 숨은 지역 — `collect into` 의 버퍼
        if (w == IRW_MREF && (proven_size_t)a < c->nlocals && c->locals[a].rg.has) {
            bool had = false;
            for (proven_u8 q = 0; q < c->nrg_mref; q++) if (c->rg_mref[q] == (proven_size_t)a) had = true;
            if (!had && c->nrg_mref < 8) c->rg_mref[c->nrg_mref++] = (proven_size_t)a;
            else if (!had) ir_fail(c, "E-IR-LIMIT", "more than 8 `range` names of one op are passed as `mut_ref`", c->cur_form ? c->cur_form->line : 0);
        }
        if ((w == IRW_CALL || w == IRW_EXTERN) && c->nrg_mref) c->rg_call = true;
    }
    low_ir_rg_t rd = { 0 };   // 바이트에서 읽은 값 — 다 읽은 뒤 잰다
    // 타입 그림자 스택 갱신 — 이항 수치 op 에는 부호를 실어 준다(S2).
    // ★ 2026-12-28 (known-defects/type-shadow-lost) — 값을 내는데도 `ir_word_arity` 가 -1 인 낱말(시각 · 난수 · 스택 꺼내기 · C 부름)이 있다: 그 답은
    //   def_hash 가 쓰므로 고치지 않고, 그림자는 표의 수를 따른다. 전엔 문장 경계로 보고 그림자를 비워서, 그 뒤의 셈이 모자란 칸을 꺼내다
    //   추적을 포기했다 — 그 op 의 나머지 전체에서 넘침 검사가 사라졌다(`add x. 100` 이 u8 에서 300 을 냈다).
    int ar = w == IRW_EXTERN ? (int)((a >> 16) ? (a >> 16) : (proven_i64)c->out->defs[a & 0xffff].nparams)
           : w == IRW_TIMENOW || w == IRW_TIMELOCAL ? 0 : w == IRW_TIMESLEEP || w == IRW_RANDBYTES || w == IRW_SPOP ? 1 : ir_word_arity(c->out, w, a);
    ityp_t res = ITY_UNK;
    if (ar >= 0) {
        ityp_t ops[3] = { ITY_UNK, ITY_UNK, ITY_UNK };
        low_irw_t osrc[3] = { IRW_CONST, IRW_CONST, IRW_CONST };   // ★ RFC-0148 S0 — 피연산자를 낸 낱말(집계용)
        proven_u8str_view_t onam0 = { 0 }, rnam = { 0 };   // ★ RFC-0148 S2 — 첫 피연산자와 결과의 알맹이 타입 낱말
        for (int i = ar - 1; i >= 0; i--) {
            ityp_t t = ir_tpop(c);
            if (i < 3) { ops[i] = t; if (c->tsp < 64) osrc[i] = ir_tsrc[c->tsp]; }
            if (i == 0 && c->tsp < 64 && !c->tstk_bad) onam0 = c->tnam[c->tsp];
        }
        switch (w) {
            case IRW_LOAD:
                res = ((proven_size_t)a < c->nlocals) ? c->locals[a].ty : ITY_UNK;
                // ★★★ 슬라이스 지역은 스칼라가 아니라 `ty` 가 미상이다. 그 자리에 **원소의
                //   타입**을 실어 둔다 — 이 그림자를 읽는 것은 사실상 `index` 뿐이고(`len` 은
                //   제 결과를 따로 정한다), 그래야 `lt (index s 0) (index s 1)` 이 부호를 안다.
                //   ☞ *스택 기계의 그림자는 «지금 칸에 무엇이 있나» 를 말한다. 슬라이스 칸이
                //     아무 말도 안 하면, 거기서 꺼낸 값도 아무 말을 못 한다.*
                if (!res.known && (proven_size_t)a < c->nlocals && c->locals[a].elem.known)
                    res = c->locals[a].elem;
                if ((proven_size_t)a < c->nlocals) rnam = c->locals[a].cname;
                if (veq(rnam, "view") && c->locals[a].tyname.size) rnam = c->locals[a].tyname;   // 창 — 알맹이는 `view` 가 아니라 그 구조체다
                break;
            case IRW_FCONST:
                res = ITY_UNK;   // D3: 부동 리터럴도 **comptime 무타입** — 상대 피연산자가 타입을 준다
                break;
            case IRW_MK128:
                res = ITY_UNK;   // ★ 리터럴처럼 무타입으로 둔다 — 검사층이 그 마디에 적은 128 비트 타입(부호까지)을 ir_value 가 채운다
                break;
            // ★★★ RFC-0148 S1 (2026-10-12 소유자 «모두 추천대로») — `len` 은 u64 이고(검사층의 답과 같다), `cast` · `widen` · `narrow` 의 결과는 대상 타입이다.
            case IRW_LEN:
                res = (ityp_t){ true, low_ir_target()->addr_bits, false, false, false, 0, 0 };   // RFC-0149 L5 — `usize`
                break;
            case IRW_CAST:
                if (((a & 0xff) >= 1 && (a & 0xff) <= 8) || (a & 0xff) == 16)
                    res = (ityp_t){ true, (proven_u8)low_cast_bits(a), (a & IR_SGN_BIT) != 0, false, false, 0, 0 };
                // RFC-0149 §6.12 — 원천이 정수이고 부호를 알면 싣는다(정수로 가는 변환에만 뜻이 있다).
                if ((a & 0xff) && ops[0].known && !ops[0].flt && ops[0].bits) a |= ops[0].sign ? IR_SRC_SGN : IR_SRC_UNS;
                // ★ 2026-11-10 (W-20261110-2349 · RFC-0157 §8-14) — 부동으로 가는 변환도 «부호 없는 원천» 을 싣는다: 칸은 부호 있는 64 비트라
                //   `cast f64 <u64 2^64−1>` 이 −1.0 이었다(VM · 네이티브 같이). 정본 §6.2.16 (3-1) 은 «가장 가까운 값» 이다.
                if (!(a & 0xff) && ops[0].known && !ops[0].flt && ops[0].bits && ops[0].bits < 128 && !ops[0].sign) a |= IR_SRC_UNS;
                if (ops[0].known && !ops[0].flt && ops[0].bits == 128) a |= IR_SRC_W128 | (ops[0].sign ? IR_SRC_SGN : IR_SRC_UNS);   // ★ RFC-0151 — f64 로 가는 변환도
                break;
            case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_MOD:
                res = ity_join(ops[0], ops[1]);
                if (!c->tstk_bad) a = ity_meta(res) | (a & (IR_POL_MASK | IR_POL_CHK | IR_POL_NZ | IR_ENTRY_CHECK));   // ★ 부호·폭 + 정책
                break;
            case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
                if (!c->tstk_bad) a = ity_meta(ity_join(ops[0], ops[1]));   // ★ 순서 비교의 부호
                res = ITY_UNK;                                              // 결과는 bool
                break;
            case IRW_NEG:
                res = ops[0];
                if (!c->tstk_bad) a = ity_meta(res);   // ★ 부호·폭 — 넘침을 선언 폭에서 본다 (RFC-0052 D4)
                break;
            // ★★★ **비트 연산은 폭을 안다** (RFC-0064). 그 폭이 곧 계약이다:
            //   `bit_not` 은 그 폭에서 뒤집고, 시프트는 그 폭보다 작아야 한다.
            //   ★ 시프트의 **오른쪽**(양)은 타입이 다르다 — **왼쪽의 타입**이 결과를 정한다.
            case IRW_BAND: case IRW_BOR: case IRW_BXOR:
                res = ity_join(ops[0], ops[1]);
                if (!c->tstk_bad) a = ity_meta(res);
                break;
            case IRW_CLMULLO: case IRW_CLMULHI: case IRW_MULHI:
                // ★ 곱의 말은 `u64` 다 — 검사층(LEAF kind 6)과 같은 답. 피연산자가 다른 타입이면 검사층이 E-TYPE-ARG 로 거절한다.
                res = (ityp_t){ .known = true, .bits = 64, .sign = false };
                if (!c->tstk_bad) a = ity_meta(res);
                break;
            case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
            case IRW_ROTL: case IRW_ROTR:
                res = ops[0];
                if (!c->tstk_bad) a = ity_meta(res);
                // ★★ RFC-0153 §8-8 (2026-10-24 소유자 «둘 다 지금 고침») — **128 비트 양은 검사 전에 잘리지 않는다.** 두 뒤끝 모두 양을
                //   64 비트 칸에서 읽어서 `shl 1 2^64` 가 `shl 1 0` 이 됐다(트랩이어야 한다). 막는 시프트 앞에 **포화 변환**(→ i64)을
                //   하나 둔다: 2^63 을 넘는 양은 i64 최댓값, 음수는 i64 최솟값이 되어 어느 폭에서든 «양이 범위 밖» 으로 멈춘다.
                //   감는 시프트 · 회전은 그대로다 — 폭(2 의 거듭제곱 ≤ 128)으로 나눈 나머지는 아래 64 비트가 이미 정한다.
                if ((w == IRW_SHL || w == IRW_SHR) && ops[1].known && !ops[1].flt && ops[1].bits == 128) {
                    low_ir_ins_t cv = { .w = IRW_CAST, .a = (proven_i64)(8 | IR_SGN_BIT | IR_POL_SAT | IR_SRC_W128 |
                                                                         (ops[1].sign ? IR_SRC_SGN : IR_SRC_UNS)),
                                        .line = c->cur_form ? c->cur_form->line : 0 };
                    (void)proven_array_push(&c->code, &cv);
                }
                break;
            case IRW_BNOT: case IRW_BSWAP:
                res = ops[0];
                if (!c->tstk_bad) a = ity_meta(res);
                break;
            case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ:
                if (!c->tstk_bad) a = ity_meta(ops[0]);   // 폭은 **입력**의 것이다
                res = ops[0];   // 셋 다 결과는 `a` 의 타입(시그니처 표 · `count_ones` 는 2026-10-14 소유자 «둘 다 피연산자 타입»)
                break;
            // ★★★ **abs 는 선언 폭을 알아야 한다** — abs(폭-MIN) = +2^(N-1) 은 그 폭에 안 맞는다
            //   (사용자 결정 2026-07-23: div 와 함께 트랩). 그런데 UNM 의 `a` 는 **op 선택자**(0~6)라
            //   폭 meta 와 자리가 겹친다 ⇒ 선택자는 **하위 4비트**에 그대로 두고 폭은 **상위 비트**에
            //   싣는다: bit21=폭 있음 · bit22=부호 · [24..31]=비트폭. 읽는 쪽은 전부 `& 0xf` 로
            //   선택자를 꺼낸다(sqrt/floor/ceil/sum/nonzero_of 가 안 깨지도록).
            case IRW_UNM:
                if ((a & 0xf) == 1 && !c->tstk_bad && ops[0].known && ops[0].bits && !ops[0].flt)
                    a |= 0x200000 | (ops[0].sign ? 0x400000 : 0)
                       | ((proven_i64)(ops[0].bits & 0xff) << 24);
                // RFC-0148 S3 — `abs` · `nonzero_of` 는 받은 타입을 그대로 낸다(그릇은 알맹이를 싣는다). 부동 함수는 받은 부동 타입을 낸다.
                res = ((a & 0xf) == 1 || (a & 0xf) == 4 || (ops[0].known && ops[0].flt)) ? ops[0] : ITY_UNK;
                break;
            case IRW_BINM:
                res = ity_join(ops[0], ops[1]);   // RFC-0148 S3 — `min` · `max` · `@fmod` · `@pow` 는 피연산자의 타입이다
                if ((a == 1 || a == 2) && !c->tstk_bad && res.known && !res.flt && !res.sign) a |= IR_BINM_UNS;   // RFC-0151 §8-9
                break;
            case IRW_RNGNEXT:
                res = (ityp_t){ true, 64, false, false, false, 0, 0 };   // RFC-0148 S3 — `rng_next` 는 u64 다
                break;
            // ★★★ RFC-0148 D5 (2026-10-14 소유자 «셋 다 권고대로») — **잎 낱말의 결과에도 타입이 있다.** 두 층이 다 모르던 자리다.
            //   한 번의 부름이 조각 하나에서 처리한 **바이트 수**는 `usize` 다(그 조각의 길이를 넘지 못한다 — 정본 §6.2.6 (3‴)).
            //   해시 값은 길이가 아니다: `hash_bytes` 는 `u64`, `crc32` 는 그 값의 폭 `u32` 다.
            case IRW_SHA256: case IRW_SHA384: case IRW_SHA512: case IRW_AESCTR: case IRW_GHASH:
            case IRW_CHACHA20: case IRW_POLY1305: case IRW_AESGCM: case IRW_CHAPOLY: case IRW_AESROUND: case IRW_AESLAST:
                res = (ityp_t){ true, low_ir_target()->addr_bits, false, false, false, 0, 0 };
                break;
            case IRW_FOPEN: case IRW_FREAD: case IRW_FWRITE: case IRW_FCLOSE: case IRW_FSEEK:   // 바이트 수 · 번호, 또는 음수의 까닭(RFC-0191 D8)
                res = (ityp_t){ true, 64, true, false, false, 0, 0 };
                break;
            case IRW_RANDBYTES:                  // 채운 바이트 수
            case IRW_FINDBYTE: case IRW_OFFIN:   // 자리 = `usize` (RFC-0191 D9)
                res = (ityp_t){ true, low_ir_target()->addr_bits, false, false, false, 0, 0 };
                break;
            case IRW_TIMENOW: case IRW_TIMESLEEP: case IRW_TIMELOCAL:   // ns · ms · 묶은 시각 — 모두 `u64`
            case IRW_HASH64:
                res = (ityp_t){ true, 64, false, false, false, 0, 0 };
                break;
            case IRW_CRC32:
                res = (ityp_t){ true, 32, false, false, false, 0, 0 };
                break;
            // ★★★★ **원소를 꺼내면 원소의 타입이 나온다** (2026-09-09, REQ-0013 / 결함
            //   `u64-index-comparison`). 여기가 `default` 로 떨어져 `index s 0` 의 결과가
            //   **타입 미상**이 됐고, 그러면 순서 비교가 부호 정보를 못 받아 **부호 있는 비교**로
            //   내려갔다 ⇒ `lt (index s 0) (index s 1)` 이 u64 의 큰 값(비트 63 이 선 값)을
            //   **음수처럼** 다뤄 **VM 과 네이티브가 사이좋게 틀린 답**을 냈다(둘 다 틀리므로
            //   차등 훑기도 못 잡는다 — 실험 heapsort 가 그것을 먼저 드러냈다).
            //   ⇒ 슬라이스의 그림자 타입(`ops[0]`)이 곧 원소의 타입이다. 그것을 그대로 민다.
            //   ☞ *«모르면 부호 있는 것으로 친다» 는 기본값이 조용한 오답을 만든다.*
            case IRW_INDEX:
                res = ops[0]; rnam = onam0;
                if (res.known && res.has_rng) rd = (low_ir_rg_t){ .has = true, .sign = res.sign, .bits = res.bits, .lo = res.rlo, .hi = res.rhi };
                break;
            // ★★★ RFC-0148 S2 — **담긴 값을 꺼내면 담긴 값의 타입이 나온다.** `option u8` · `result u8 e` 의 칸은 알맹이의 타입을 싣고 있다.
            case IRW_SOMEVAL: case IRW_OKVAL:
                res = ops[0]; rnam = onam0;
                break;
            // ★★★ RFC-0148 S2 — **칸을 읽으면 칸의 선언 타입이 나온다.** 묶음은 피연산자의 알맹이 낱말로 찾는다. 전에는 미상이라
            //   `mul field q. x . field q. x . .`(`x u8`, 200)이 40000 을 냈다(VM · 네이티브가 같이 틀렸다).
            case IRW_FIELD:
                if (c->out && onam0.size && (proven_size_t)a < c->out->nfields) {
                    bool sf_; proven_size_t si_ = ir_struct_find(c->out, ir_strip_mod(c, onam0), &sf_);
                    if (sf_) {
                        const low_ir_struct_t *st_ = &c->out->structs[si_];
                        for (proven_size_t z = 0; z < st_->nf; z++)
                            if (proven_u8str_view_eq(st_->f[z].name, c->out->fields[a])) {
                                rnam = st_->f[z].cname; res = ity_of_cname(c, rnam);
                                if (!res.known && st_->f[z].rg.has) res = (ityp_t){ true, st_->f[z].rg.bits, st_->f[z].rg.sign, false, false, 0, 0 };   // 칸에 바로 적은 `range`
                                if (st_->f[z].rg.has && ir_from_bytes(c)) rd = st_->f[z].rg;
                                break;
                            }
                    }
                }
                break;
            // ★★★★★ **부른 op 의 결과도 타입이 있다** (결함 노트 #69, 2026-09-16).
            //   `fn top output u64 .` 을 부른 자리의 그림자가 «미상» 이라, 그 값을 쓰는
            //   `div`·`gt` 가 **부호 있는** 연산으로 낮아졌다: `div (top) 2 = 0` ·
            //   `gt (top) 9223372036854775807 = false`(VM·네이티브 같이 틀렸다).
            //   선언된 출력 타입이 곧 답이다 — 표에 이미 있다(`out_tyname`).
            case IRW_CALL: case IRW_EXTERN:
                if (c->out) {
                    proven_size_t ci_ = w == IRW_EXTERN ? (proven_size_t)(a & 0xffff) : (proven_size_t)IR_CALL_IDX(a);
                    if (ci_ < c->out->ndefs) {
                        res = ity_of_word(c->out->defs[ci_].out_tyname);
                        // ★ 출력 타입이 스칼라 별칭이면 바탕의 폭이다(RFC-0147 §7.2) — 전에는 «모른다» 가 되어 넘침 검사가 서지 않았다.
                        if (!res.known) res = ity_alias_lookup(c, c->out->defs[ci_].out_tyname);
                        rnam = c->out->defs[ci_].out_cname;                 // RFC-0148 S2 — 그릇을 내는 op 은 알맹이의 타입을 싣는다
                        if (!res.known) res = ity_of_cname(c, rnam);
                    }
                }
                break;
            case IRW_SUBSLICE:   // 잘라 낸 조각의 원소는 원래 것의 원소다 — 원소가 `range` 일 때만 싣는다(읽고 쓸 때 재려고)
                if (ops[0].known && ops[0].has_rng) { res = ops[0]; rnam = onam0; }
                break;
            default:
                res = ITY_UNK;
                break;
        }
        // ★★★ RFC-0148 S0 — **폭을 모르는 채 나가는 셈을 처리기가 센다** (`LOWENT_LIST_UNTYPED=1`).
        //   넘침은 선언 폭에서 본다(정본 §6.3) — 그런데 피연산자의 폭이 미상이면 64 비트 길로 물러나고, 그 자리의 약속은
        //   아무도 지키지 않는다. 미상의 출처가 리터럴뿐이면 빈틈이 아니다(무타입 상수끼리의 셈). 리터럴이 아닌 낱말이
        //   미상을 냈으면 그 낱말이 **빈틈의 출처**다. 한 줄: `UNTYPED <셈> <출처> <op> <줄>` / 폭을 안 것은 `TYPED <셈>`.
        bool w_lit = false;
        if (ir_list_untyped < 0) ir_list_untyped = getenv("LOWENT_LIST_UNTYPED") ? 1 : 0;
        if (ir_list_untyped && c->tstk_bad && !c->failed && (w == IRW_ADD || w == IRW_SUB || w == IRW_MUL || w == IRW_DIV || w == IRW_MOD || w == IRW_NEG || w == IRW_SHL || w == IRW_SHR)) {
            proven_u8str_view_t dn = c->def_form ? low_op_header(c->def_form).name : (proven_u8str_view_t){ 0 };
            low_fpf(low_stderr(), "UNTYPED\t{}\tshadow-lost\t{}\t{}\n", proven_arg_cstr(low_irw_name(w)), low_sv((const char *)dn.ptr, (int)dn.size),
                    PROVEN_ARG((unsigned)((c->cur_form && c->cur_form->nkids) ? (unsigned)c->cur_form->kids[0]->tok.line : 0u)));
        }
        if (ir_list_untyped && !c->tstk_bad &&
            (w == IRW_ADD || w == IRW_SUB || w == IRW_MUL || w == IRW_DIV || w == IRW_MOD || w == IRW_NEG ||
             w == IRW_SHL || w == IRW_SHR || w == IRW_BAND || w == IRW_BOR || w == IRW_BXOR || w == IRW_BNOT)) {
            if (res.known) low_fpf(low_stderr(), "TYPED\t{}\n", proven_arg_cstr(low_irw_name(w)));
            else {
                low_irw_t src = IRW_CONST;
                for (int i = 0; i < ar && i < 3; i++)
                    if (!ops[i].known && osrc[i] != IRW_CONST && osrc[i] != IRW_FCONST) { src = osrc[i]; break; }
                // ★ 결과의 타입을 정하는 피연산자가 **전부 무타입 리터럴**이면 결과도 무타입이다 — 리터럴처럼 상대가 타입을 준다.
                //   밀기는 왼쪽이 타입을 정한다(정본 §6.3.8 (1) · 검사층과 같은 규칙): `shl 1 n.` 은 `1` 의 타입, 곧 무타입이다.
                //   그 값은 타입을 받는 자리(`bit_and h. …`)에 닿을 때까지 64 비트로 셈한다.
                if (src == IRW_CONST) {
                    int nty = (w == IRW_SHL || w == IRW_SHR) ? 1 : ar;
                    w_lit = true;
                    for (int i = 0; i < nty && i < 3; i++) if (ops[i].known || (osrc[i] != IRW_CONST && osrc[i] != IRW_FCONST)) w_lit = false;
                }
                if (src != IRW_CONST) {
                    proven_u8str_view_t dn = c->def_form ? low_op_header(c->def_form).name : (proven_u8str_view_t){ 0 };
                    low_fpf(low_stderr(), "UNTYPED\t{}\t{}\t{}\t{}\n", proven_arg_cstr(low_irw_name(w)), proven_arg_cstr(low_irw_name(src)),
                            low_sv((const char *)dn.ptr, (int)dn.size),
                            PROVEN_ARG((unsigned)((c->cur_form && c->cur_form->nkids) ? (unsigned)c->cur_form->kids[0]->tok.line : 0u)));
                }
            }
        }
        if (c->tsp < 64) { ir_tsrc[c->tsp] = w_lit ? IRW_CONST : w; c->tnam[c->tsp] = rnam; }
        ir_tpush(c, res);
    } else {
        // 저장 · 버림 · 갈림은 꼭대기 하나만 먹는다 — 식 가운데에도 나온다(숨은 지역 · `value_or`). 그 아래 칸은 남는다.
        if (w == IRW_STORE || w == IRW_DROP || w == IRW_BRZ || w == IRW_SWITCH) { if (c->tsp) c->tsp--; }
        else c->tsp = 0;   // 문장 경계 — 스택이 비는 지점
    }
    // ★ 자리표는 **문장의 것**이다: `c->cur_form` 이 이미 지금 낮추는 문장을 가리킨다
    //   (수리 id 를 고르려고 두었던 칸이 여기서 두 번째 쓸모를 얻는다).
    proven_u32 ln_ = c->cur_form ? c->cur_form->line : 0;
    // ★ 2026-11-13 (W-20261113-1253 · RFC-0157 §8-16) — 계약 검사는 문장 밖(op 머리)에서 낮출 때가 많다: 절의 줄, 없으면 op 의 줄
    if (!ln_ && w == IRW_ASSERT) ln_ = c->contract_line ? c->contract_line : (c->def_form ? c->def_form->line : 0);
    proven_u16 fid_ = 0;
    if (c->cur_form && c->cur_form->file && c->out) {
        low_ir_t *o_ = c->out;
        for (proven_size_t q = 1; q < o_->nfiles; q++)
            if (o_->files[q] == c->cur_form->file) { fid_ = (proven_u16)q; break; }
        if (!fid_) {
            if (!o_->nfiles) { o_->files[0] = ""; o_->nfiles = 1; }
            if (o_->nfiles < 64) { o_->files[o_->nfiles] = c->cur_form->file;
                                   fid_ = (proven_u16)o_->nfiles++; }
        }
    }
    low_ir_ins_t ins = { .w = w, .a = a, .line = ln_, .fileid = fid_, .gct = c->gct };
    (void)proven_array_push(&c->code, &ins);
    const proven_size_t at_ = c->code.len - 1;
    if (rd.has && !c->rg_busy) ir_rg_guard(c, &rd, ln_);
    return at_;
}
 low_ir_ins_t *ir_at(ir_ctx_t *c, proven_size_t i) { return (low_ir_ins_t *)proven_array_get(&c->code, i); }

// ★ X-0065 — 받는 자리에 쓰기 **전에** 찼는지 본다: `idx < len(out)` 이 아니면 «받는 자리가 찼다» 로 멈춘다.
//   전엔 일반 경계 검사(`slice index out of bounds on write`)가 멈춰, 무엇이 넘쳤는지 말하지 않았다.
void ir_emit_sinkfull_guard(ir_ctx_t *c, proven_size_t out_local, proven_size_t idx_local) {
    ir_emit(c, IRW_LOAD, (proven_i64)idx_local); ir_emit(c, IRW_LOAD, (proven_i64)out_local);
    ir_emit(c, IRW_LEN, 0); ir_emit(c, IRW_LT, (proven_i64)(IR_TY_KNOWN | 64));   // ★ u64 첨자 — 분석이 `j < len out` 을 세운다
    proven_size_t full = ir_emit(c, IRW_BRZ, 0);
    proven_size_t ok = ir_emit(c, IRW_BR, 0);
    ir_at(c, full)->a = (proven_i64)c->code.len;
    ir_emit(c, IRW_PANIC, IR_PANIC_SINKFULL);
    ir_at(c, ok)->a = (proven_i64)c->code.len;
}

// ★ 이 이름이 **actor 의 상태 필드**인가. 그렇다면 그것은 지역이 아니라 **인스턴스의 필드**다
//   (슬롯 0 = 인스턴스). 그래서 `value` 는 `field self value` 로 낮춰진다.
 bool ir_is_sfield(const ir_ctx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < c->nsfield; i++)
        if (proven_u8str_view_eq(c->sfst->f[i].name, name)) return true;
    return false;
}
 proven_size_t ir_local_find(ir_ctx_t *c, proven_u8str_view_t name, bool *found) {
    for (proven_size_t i = c->nlocals; i-- > 0; )
        if (proven_u8str_view_eq(c->locals[i].name, name)) { *found = true; return i; }
    *found = false; return 0;
}
// ★★ W-20261104-1345 (소유자 «건너뛰기 설계 들어가고») — **부름 자리의 슬라이스 인자가 무엇인지 적는다.** 겹침 검사 건너뛰기
//   (low_ir_stmt.c ir_excl_skip)가 읽는다. 아는 꼴은 둘뿐이다: 이 op 의 칸 하나(`x`) · 그 칸의 `subslice x a b`(a · b 가 10 진 수
//   리터럴이면 구간을 안다, 아니면 «칸 안 어딘가»). 나머지(부름의 답 · 칸 경로 · `view_array` …)는 «모른다» — 모르는 인자가 든
//   짝은 보증하지 않는다. 같은 칸을 두 번 읽는 사이에 칸이 바뀌면 안 되므로, 인자에 참조(`ref` · `mut_ref` · `addr`)가 섞이면
//   그 자리 전체를 보증하지 않는다(taint).
static bool ir_xnum(const low_cst_t *nd, proven_u64 *out) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    if (!nd || nd->kind != LOW_CST_ATOM || nd->tok.kind != LOW_TOK_NUMBER || !nd->tok.lex.size || nd->tok.lex.size > 18) return false;
    proven_u64 v = 0;
    for (proven_size_t i = 0; i < nd->tok.lex.size; i++) {
        unsigned ch = nd->tok.lex.ptr[i];
        if (ch < '0' || ch > '9') return false;            // 10 진 리터럴만 — 나머지는 «모른다»
        v = v * 10 + (ch - '0');
    }
    *out = v; return true;
}
// ★ W-20261105-2304 — 구간의 끝 하나를 `k + m·v` 로 읽는다(v = 이 op 의 지역 칸 하나의 실행 중 값 · 없으면 상수).
//   아는 낱말은 10 진 수 · 지역 이름(접힌 `let` 이면 그 값) · `add` · `sub`(빼는 쪽이 상수) · `mul`(한쪽이 상수) 뿐이다. 이 셋은 넘치면
//   멈추는 셈이라(`wrap_*` 는 다른 낱말이다) 읽은 꼴이 곧 실행 중 값이다. v 가 둘이거나 모르는 낱말이면 읽지 못한다.
typedef struct { proven_i64 k; proven_u32 m; proven_u8 v; } ir_xlin_t;
#define IR_XLIN_MAX ((proven_i64)1 << 40)
static bool ir_xlin_add(ir_xlin_t *a, ir_xlin_t b) {
    if (a->v && b.v && a->v != b.v) return false;
    if (!a->v) a->v = b.v;
    a->k += b.k; a->m += b.m;
    return a->k < IR_XLIN_MAX && a->k > -IR_XLIN_MAX && a->m < (1u << 20);
}
static bool ir_xlin(ir_ctx_t *c, const low_cst_t *nd, ir_xlin_t *o, int depth) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    if (!nd || depth > 8) return false;
    o->k = 0; o->m = 0; o->v = 0;
    if (nd->kind == LOW_CST_ATOM) {
        proven_u64 u;
        if (ir_xnum(nd, &u)) { if (u >= (proven_u64)IR_XLIN_MAX) return false; o->k = (proven_i64)u; return true; }
        if (nd->tok.kind != LOW_TOK_IDENT) return false;
        bool f; proven_size_t sl = ir_local_find(c, nd->tok.lex, &f);
        if (!f) return false;
        for (proven_size_t q = c->ncint; q-- > 0; )                 // 접힌 `let` — 그 값이다
            if (proven_u8str_view_eq(c->cint[q].name, nd->tok.lex)) {
                if (c->cint[q].val < 0 || c->cint[q].val >= IR_XLIN_MAX) return false;
                o->k = c->cint[q].val; return true;
            }
        if (sl >= 64) return false;
        o->m = 1; o->v = (proven_u8)(sl + 1); return true;
    }
    if ((nd->kind != LOW_CST_FORM && nd->kind != LOW_CST_GROUP) || nd->nkids != 3 || !is_atom(nd->kids[0])) return false;
    const proven_u8str_view_t w = nd->kids[0]->tok.lex;
    ir_xlin_t a, b;
    if (!ir_xlin(c, nd->kids[1], &a, depth + 1) || !ir_xlin(c, nd->kids[2], &b, depth + 1)) return false;
    if (veq(w, "add")) { if (!ir_xlin_add(&a, b)) return false; *o = a; return true; }
    if (veq(w, "sub")) { if (b.v) return false; a.k -= b.k; if (a.k <= -IR_XLIN_MAX) return false; *o = a; return true; }
    if (veq(w, "mul")) {
        if (a.v && b.v) return false;
        if (a.v) { ir_xlin_t t = a; a = b; b = t; }                // a = 상수
        if (a.k < 0 || a.k >= (1 << 20) || b.m * (proven_u64)a.k >= (1u << 20)) return false;
        o->k = b.k * a.k; o->m = (proven_u32)(b.m * (proven_u64)a.k); o->v = o->m ? b.v : 0;
        return o->k < IR_XLIN_MAX && o->k > -IR_XLIN_MAX;
    }
    return false;
}
static low_ir_xarg_t ir_xarg(ir_ctx_t *c, const low_cst_t *const *k, proven_size_t from, proven_size_t to, int depth) {
    low_ir_xarg_t z = { 0 };
    if (depth > 6 || from >= to) return z;
    if (to - from == 1) {
        const low_cst_t *nd = k[from];
        while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
        if (!nd) return z;
        if (nd->kind == LOW_CST_ATOM) {
            // ★ W-20261105-2304 — 문자열 리터럴은 프로그램에 박힌 읽기 전용 바이트다. 쓸 수 있는 자리는 그것을 가리키지 못한다
            //   (E-TYPE-ARGMUT — `mut` 없는 슬라이스의 `var` 도, low_check.c ck_name_bytes_ro) — 쓰는 조각과 겹칠 수 없다.
            if (nd->tok.kind == LOW_TOK_STRING || nd->tok.kind == LOW_TOK_TEXTLIT) { z.kind = 4; return z; }
            if (nd->tok.kind != LOW_TOK_IDENT) { z.why = 6; return z; }
            bool f; proven_size_t sl = ir_local_find(c, nd->tok.lex, &f);
            if (!f || sl > 0xffff) { z.why = 5; return z; }
            if (sl < 64 && ((c->xal_ok >> sl) & 1u)) {              // ★ `let` 별칭 — 그것이 가리키는 것(그 `let` 뒤로 이 칸이 안 바뀌어야 한다)
                low_ir_xarg_t a = c->xal[sl];
                a.via |= 1ull << sl;
                return a;
            }
            z.kind = 1; z.slot = (proven_u16)sl; return z;
        }
        if ((nd->kind == LOW_CST_FORM || nd->kind == LOW_CST_GROUP) && nd->nkids)
            return ir_xarg(c, (const low_cst_t *const *)nd->kids, 0, nd->nkids, depth + 1);
        z.why = 7; return z;
    }
    // ★ W-20261106-2120 — `view_array T X` 는 X 의 **같은 바이트**를 다른 원소로 본다(베끼지 않는다). 구간은 X 의 바이트 그대로다.
    //   표식 why = 1(«본 것») — 그 위의 `subslice` 는 끝이 원소 단위라 바이트 구간과 견줄 수 없다(아래에서 «칸 안 어딘가» 로).
    if (to - from == 3 && is_atom(k[from]) && veq(k[from]->tok.lex, "view_array")) {
        low_ir_xarg_t b = ir_xarg(c, k, from + 2, from + 3, depth + 1);
        if (b.kind == 1 || b.kind == 2) b.why = 1;
        return b;
    }
    if (to - from == 4 && is_atom(k[from]) && veq(k[from]->tok.lex, "subslice")) {
        low_ir_xarg_t b = ir_xarg(c, k, from + 1, from + 2, depth + 1);
        if (!b.kind || b.kind == 3 || b.kind == 4) return b;           // 모른다 · 밑이 이미 모르는 구간 · 리터럴의 조각도 리터럴이다
        // ★ W-20261107-0001 — 밑이 상수 끝의 조각이면 새 조각은 그 안에 있다(밖이면 이 `subslice` 가 멈춘다) — 감싸는 구간으로 적는다
        if (b.kind == 2 && !b.lom && !b.him) {
            if (!b.enc) { b.enc = 1; b.elo = b.lo; b.ehi = b.hi; }
            else { if (b.lo > b.elo) b.elo = b.lo; if (b.hi < b.ehi) b.ehi = b.hi; }
        }
        if (b.why == 1) { b.kind = 3; return b; }                       // 본 것을 또 자른다 — 끝이 원소 단위다(감싸는 구간은 본 바이트 그대로다)
        // 끝 하나를 못 읽으면 그 끝만 모른다(IR_XEND_UNK) — `[k, len s.)` 의 시작은 여전히 견줄 수 있다
        ir_xlin_t lo, hi;
        const bool lok = ir_xlin(c, k[from + 2], &lo, 0), hok = ir_xlin(c, k[from + 3], &hi, 0);
        if (!lok && !hok) { b.kind = 3; return b; }
        if (!lok) { lo.k = 0; lo.m = IR_XEND_UNK; lo.v = 0; }
        if (!hok) { hi.k = 0; hi.m = IR_XEND_UNK; hi.v = 0; }
        if (b.kind == 2) {                                             // 잘린 것을 또 자른다 — 밖이면 그 `subslice` 가 먼저 멈춘다
            if (b.lom == IR_XEND_UNK || !lok || !hok) { b.kind = 3; return b; }
            const ir_xlin_t base = { b.lo, b.lom, b.lov };
            ir_xlin_t l2 = base, h2 = base;
            if (!ir_xlin_add(&l2, lo) || !ir_xlin_add(&h2, hi)) { b.kind = 3; return b; }
            lo = l2; hi = h2;
        }
        b.kind = 2; b.lo = lo.k; b.lom = lo.m; b.lov = lo.v; b.hi = hi.k; b.him = hi.m; b.hiv = hi.v;
        return b;
    }
    z.why = 7;
    if (is_atom(k[from])) {
        const proven_u8str_view_t w = k[from]->tok.lex;
        z.why = veq(w, "field") ? 2 : veq(w, "idx") ? 3 : (veq(w, "view_array") || veq(w, "view")) ? 4 : k[from]->tok.kind == LOW_TOK_IDENT ? 1 : 7;
    }
    return z;
}
// ★ W-20261105-2304 — `let X slice … <값> .` 의 값이 무엇을 가리키는지(묶기 **전에** 읽는다 — 값 안의 이름은 앞의 이름이다).
//   보증은 그 `let` 뒤로 밑의 칸과 끝의 v 칸이 바뀌지 않을 때만 선다 — 그 칸들을 via 에 적는다(ir_excl_skip 이 본다).
low_ir_xarg_t ir_xarg_alias(ir_ctx_t *c, const low_cst_t *const *k, proven_size_t from, proven_size_t to) {
    low_ir_xarg_t a = ir_xarg(c, k, from, to, 0);
    if (a.kind == 0 || a.kind == 4) return a;                         // 리터럴 — 밑의 칸이 없다(부름 자리가 별칭 칸을 via 에 더한다)
    if (a.slot < 64) a.via |= 1ull << a.slot; else a.kind = 0;
    if (a.kind == 2) {
        if (a.lov) a.via |= 1ull << (a.lov - 1);
        if (a.hiv) a.via |= 1ull << (a.hiv - 1);
    }
    return a;
}
static bool ir_xtaint(const low_cst_t *nd, int depth) {
    if (!nd || depth > 32) return nd != NULL;
    if (nd->kind == LOW_CST_ATOM)
        return veq(nd->tok.lex, "ref") || veq(nd->tok.lex, "mut_ref") || veq(nd->tok.lex, "addr");
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ir_xtaint(nd->kids[i], depth + 1)) return true;
    return false;
}
// 방금 낸 CALL(코드의 마지막 낱말)의 자리를 적는다. 인자 q 는 k[from[q] .. to[q]) — q < first 인 인자는 «모른다»(메서드의 받는 쪽).
void ir_xsite_note(ir_ctx_t *c, const low_cst_t *const *k, const proven_size_t *from, const proven_size_t *to, proven_size_t nargs, proven_size_t first) {
    if (c->failed || !c->code.len || nargs > LOW_MAX_PARAMS) return;
    low_ir_xsite_t st;
    memset(&st, 0, sizeof st);
    st.at = (proven_u32)(c->code.len - 1); st.nargs = (proven_u8)nargs;
    for (proven_size_t q = first; q < nargs; q++) {
        st.a[q] = ir_xarg(c, k, from[q], to[q], 0);
        for (proven_size_t z = from[q]; z < to[q] && !st.taint; z++) st.taint = ir_xtaint(k[z], 0);
    }
    (void)proven_array_push(&c->xsites, &st);
}
// 스칼라 타입 낱말 → (폭, 부호). 그 외(참조·슬라이스·구조체·부동)는 미상.
ityp_t ity_of_word(proven_u8str_view_t v) {
    if (veq(v, "u8"))    return (ityp_t){ true, 8, false, false, false, 0, 0 };
    if (veq(v, "i8"))    return (ityp_t){ true, 8, true, false, false, 0, 0 };
    if (veq(v, "u16"))   return (ityp_t){ true, 16, false, false, false, 0, 0 };
    if (veq(v, "i16"))   return (ityp_t){ true, 16, true, false, false, 0, 0 };
    if (veq(v, "u32"))   return (ityp_t){ true, 32, false, false, false, 0, 0 };
    if (veq(v, "i32"))   return (ityp_t){ true, 32, true, false, false, 0, 0 };
    if (veq(v, "u64"))   return (ityp_t){ true, 64, false, false, false, 0, 0 };
    if (veq(v, "i64"))   return (ityp_t){ true, 64, true, false, false, 0, 0 };
    if (veq(v, "u128"))  return (ityp_t){ true, 128, false, false, false, 0, 0 };   // ★ RFC-0151 — 대상 · 자리는 검사층(ck_int128)이 정한다
    if (veq(v, "i128"))  return (ityp_t){ true, 128, true, false, false, 0, 0 };
    if (veq(v, "usize")) return (ityp_t){ true, low_ir_target()->addr_bits, false, false, false, 0, 0 };   // RFC-0149 L5 — 폭은 대상의 주소 폭
    if (veq(v, "idiff")) return (ityp_t){ true, low_ir_target()->addr_bits, true, false, false, 0, 0 };
    if (veq(v, "f32"))   return (ityp_t){ true, 32, false, true, false, 0, 0 };   // D9: f32 는 f32 정밀도
    if (veq(v, "f64"))   return (ityp_t){ true, 64, false, true, false, 0, 0 };
    return ITY_UNK;
}
// 선언의 타입 낱말들에서 스칼라 타입을 뽑는다. `mut_ref`/`ref` 가 앞에 오면 미상(참조).
/* ity_lo — low_ir_priv.h */
/* ity_hi — low_ir_priv.h */
 bool ir_int_lit(proven_u8str_view_t v, proven_i64 *out);
// RFC-0055 D1: 범위에서 **가장 싼 폭을 유도한다**(프로그래머가 폭을 고르지 않는다).
static ityp_t ity_of_range(proven_i64 lo, proven_i64 hi) {
    bool sign = lo < 0;
    proven_u8 bits = 64;
    for (proven_u8 b = 8; b <= 64; b = (proven_u8)(b * 2))
        if (lo >= ity_lo(b, sign) && hi <= ity_hi(b, sign)) { bits = b; break; }
    return (ityp_t){ true, bits, sign, false, true, lo, hi };
}
typedef struct ir_ctx_s ir_ctx_t_fwd;
 ityp_t ity_alias_lookup(const void *cv, proven_u8str_view_t w);
 ityp_t ity_of_decl_c(const void *cv, const low_cst_t *f, proven_size_t start, proven_size_t end);
 ityp_t ity_of_decl_c(const void *cv, const low_cst_t *f, proven_size_t start, proven_size_t end) {
    for (proven_size_t i = start; i < end && i < f->nkids; i++) {
        if (!is_atom(f->kids[i])) continue;
        proven_u8str_view_t w = f->kids[i]->tok.lex;
        if (veq(w, "ref") || veq(w, "mut_ref") || veq(w, "slice") || veq(w, "array") ||
            veq(w, "vec") || veq(w, "mask")) return ITY_UNK;
        // ★★★ **`unsafe_ptr <scalar>` = 생 포인터 = 기계어 한 칸(u64)** (RFC-0068 S4). `cstr` 는
        //   `newtype cstr unsafe_ptr u8` 이고, 그 런타임 표현은 **u8 이 아니라 u8 을 가리키는 포인터**다.
        //   포인터-크기 스칼라로 등록해야 값이 흐른다(안 하면 미상 타입 — 검사가 안 붙고 흐름이 깬다).
        //   ☞ `unsafe_ptr <struct>`(구조체 by-pointer 파라미터)는 여기 아니라 param_uptr 가 다룬다 —
        //     그래서 **다음 낱말이 스칼라 정수일 때만** 포인터로 본다.
        if (veq(w, "unsafe_ptr")) {
            if (i + 1 < end && i + 1 < f->nkids && is_atom(f->kids[i + 1])
                && ity_of_word(f->kids[i + 1]->tok.lex).known)
                return (ityp_t){ true, 64, false, false, false, 0, 0 };
            return ITY_UNK;
        }
        // ★★★ **`bits n` — 임의 비트폭 정수** (RFC-0002 §116). `type tenbit bits 10 .` 처럼 쓴다.
        //   폭이 2의 거듭제곱일 필요가 없다 — 산술은 **n 비트로 감긴다**(기존 폭 마스킹이 그대로 한다:
        //   u8 이 200+100 을 44 로 감듯 10비트는 mod 1024). 저장은 그 폭을 담는 가장 작은 기계 정수다.
        //   ★ SPEC §130 이 말한 대로 **빠름은 미보장**이다(비정렬·비2^n 배치는 비용이 다를 수 있다) —
        //     정확함만 보장한다. 그것을 문서와 게이트에 적는다(안 적으면 그것이 검사되지 않는 약속이다).
        if (veq(w, "bits")) {
            proven_i64 n = 0;
            if (i + 1 < end && i + 1 < f->nkids && is_atom(f->kids[i + 1]) &&
                ir_int_lit(f->kids[i + 1]->tok.lex, &n) && n >= 1 && n <= 64)
                return (ityp_t){ true, (proven_u8)n, false, false, false, 0, 0 };
            return ITY_UNK;
        }
        if (veq(w, "range")) {                        // ★ `range [τ] LO HI` — 타입이 곧 계약
            proven_size_t j = i + 1;
            ityp_t base = ITY_UNK;                    // RFC-0055 D7: τ 를 적으면 표현이 못 박힌다
            if (j < end && j < f->nkids && is_atom(f->kids[j])) {
                ityp_t b = ity_of_word(f->kids[j]->tok.lex);
                if (b.known && !b.flt) { base = b; j++; }
            }
            proven_i64 lo, hi;
            if (j + 1 < end && j + 1 < f->nkids && is_atom(f->kids[j]) && is_atom(f->kids[j + 1]) &&
                ir_int_lit(f->kids[j]->tok.lex, &lo) && ir_int_lit(f->kids[j + 1]->tok.lex, &hi) &&
                lo <= hi) {
                if (!base.known) return ity_of_range(lo, hi);          // τ 생략 → 가장 싼 폭 유도
                base.has_rng = true; base.rlo = lo; base.rhi = hi;     // τ 명시 → 그 표현 그대로
                return base;                                            // ([lo,hi] ⊆ τ 는 타입체커가 강제)
            }
            return ITY_UNK;
        }
        ityp_t t = ity_of_word(w);
        if (t.known) return t;
        t = ity_alias_lookup(cv, w);              // ★ 스칼라 타입 별칭 (`type h u8 .`)
        if (t.known) return t;
    }
    return ITY_UNK;
}

 ityp_t ity_alias_lookup(const void *cv, proven_u8str_view_t w) {
    if (!cv) return ITY_UNK;
    const ir_ctx_t *c = (const ir_ctx_t *)cv;
    for (proven_size_t i = 0; i < c->nty_alias; i++)
        if (proven_u8str_view_eq(c->ty_alias[i], w)) return c->ty_alias_ty[i];
    return ITY_UNK;
}

// ★ 지금 열려 있는 어휘 region 블록들의 이름 — `alloc_bytes <이름>` 이 이것을 본다.
/* IR_MAXREGION — low_ir_priv.h */
 proven_u8str_view_t g_rgnames[IR_MAXREGION];
 proven_size_t       g_nrg;
 proven_u8           g_rgroot[IR_MAXREGION];
 proven_size_t       g_rgslot[IR_MAXREGION];
const low_cst_t     *g_relform[IR_MAXREL];     // ★ RFC-0135 S2
proven_size_t        g_relslot[IR_MAXREL];
proven_size_t        g_nrel;
proven_u8str_view_t  g_relname[IR_MAXREL];
proven_size_t        g_using_ov = (proven_size_t)-1;
const low_cst_t     *g_relsub_atom;
proven_size_t        g_relsub_slot;
bool ir_is_region_name(ir_ctx_t *c, proven_u8str_view_t n) {
    (void)c;
    for (proven_size_t i = 0; i < g_nrg; i++)
        if (proven_u8str_view_eq(g_rgnames[i], n)) return true;
    return false;
}
// ★ 그 이름의 영역이 깎는 뿌리 — **가장 안쪽** 같은 이름부터 본다(가림과 같은 차례).
proven_u8 ir_region_root(proven_u8str_view_t n) {
    for (proven_size_t i = g_nrg; i-- > 0; )
        if (proven_u8str_view_eq(g_rgnames[i], n)) return g_rgroot[i];
    return 0;
}

static void ir_cint_forget(ir_ctx_t *c, proven_u8str_view_t name) {
    for (proven_size_t q = c->ncint; q > 0; q--)
        if (proven_u8str_view_eq(c->cint[q - 1].name, name)) {
            for (proven_size_t r = q; r < c->ncint; r++) c->cint[r - 1] = c->cint[r];
            c->ncint--;
        }
}
 proven_size_t ir_local_declare(ir_ctx_t *c, proven_u8str_view_t name, proven_u32 line) {
    // ★ RFC-0154 §8-19 (가) (2026-10-30) — 같은 이름을 다시 묶으면 그 이름의 **접힌 값을 지운다**. 지역 칸은 op 안에서 이름마다 하나라,
    //   끝난 블록의 `let n u64 4 .` 뒤에 `let n u64 x. .` 를 적으면 `comptime mul n. 2 .` 가 죽은 값 4 로 8 을 냈다(검사층은 실행 이름으로 봤다).
    //   접히는 `let` 은 묶은 **뒤에** 제 값을 다시 싣는다(low_ir_stmt.c).
    bool f; proven_size_t i = ir_local_find(c, name, &f);
    if (f) { ir_cint_forget(c, name); if (i < 64) c->xal_ok &= ~(1ull << i); c->locals[i].rg = (low_ir_rg_t){ 0 }; c->locals[i].made = false; return i; }   // ★ W-20261105-2304 — 다시 묶으면 별칭은 지운다
    return ir_local_declare_ty(c, name, (proven_u8str_view_t){ 0 }, line);
}
// ★ 2026-11-03 (W-20261103-2113) — 같은 이름을 **다른 타입 낱말**로 다시 묶으면(끝난 블록의 `let po option usize …` 뒤 다른 블록의 `let po u64 …`)
//   새 칸을 준다. 한 칸에 두 종류가 들면 VM 은 상관없지만 네이티브 빠른 경로는 지역마다 종류가 하나여야 해서 op 이 통째로 태그 경로에 남았다
//   (apps/lowindex 의 `do_search`). 이름은 흩어진 블록에서만 다시 묶일 수 있으니(이름은 가리지 않는다) 옛 칸은 이미 죽었다 — 찾기는 새 칸부터 본다.
//   타입 낱말이 같거나 모르면 종전대로 한 칸이다(프레임 크기가 그대로).
proven_size_t ir_local_declare_ty(ir_ctx_t *c, proven_u8str_view_t name, proven_u8str_view_t tyword, proven_u32 line) {
    ir_cint_forget(c, name);
    if (tyword.size) {
        bool f; proven_size_t i = ir_local_find(c, name, &f);
        if (f && (!c->locals[i].tyname.size || proven_u8str_view_eq(c->locals[i].tyname, tyword))) { c->locals[i].rg = (low_ir_rg_t){ 0 }; c->locals[i].made = false; if (i < 64) c->xal_ok &= ~(1ull << i); return i; }
    }
    if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-LOCALS", "too many locals", line); return 0; }
    c->locals[c->nlocals].name = name;
    c->locals[c->nlocals].rg = (low_ir_rg_t){ 0 }; c->locals[c->nlocals].made = false;
    c->locals[c->nlocals].bset_w = 0;   // ★ 기본은 '비트셋 아님' — 바인딩이 폭을 실어 준다
    c->locals[c->nlocals].narrowed = (proven_u8str_view_t){0};   // ★ 새 지역은 안 좁혀짐(RFC-0080 §4.6)
    c->locals[c->nlocals].cname = (proven_u8str_view_t){0};
    c->locals[c->nlocals].isview = false;
    c->locals[c->nlocals].tymod = (proven_u8str_view_t){0};   // ★ RFC-0152 — 타입의 모듈은 바인딩이 실어 준다
    if (c->nlocals < 64) c->xal_ok &= ~(1ull << c->nlocals);
    return c->nlocals++;
}

// builtin prefix words (fixed arity)
static const ir_builtin_t IR_BUILTINS[] = {
    // ★ 표는 **하나**다 (low_arity.h). 전엔 여기에만 있었고, 그래서 정규화 층이 나무를
    //   세우려면 arity 표를 **또 하나** 만들어야 했다 — 그것이 곧 여덟 번째 갈림이다.
#define X(n, w, a) { #n, w, a },
    LOW_BUILTINS(X)
#undef X
};
// ★★★★★ **빌트인 연산의 이름은 `call_builtin` 뒤의 자리에만 산다** (2026-10-09 소유자 결정 — 이름공간을 가른다).
//   맨 이름으로 찾는 이 조회는 **기본 연산(core op)** 만 답한다. `sha256` 이라는 맨 낱말은 저자의 이름이다.
//   `call_builtin` 뒤의 이름은 `ir_call_builtin` 이 푼다.
const ir_builtin_t *ir_builtin(proven_u8str_view_t name) {
    if (ir_call_builtin(name)) return NULL;
    for (proven_size_t i = 0; i < sizeof IR_BUILTINS / sizeof IR_BUILTINS[0]; i++)
        if (veq(name, IR_BUILTINS[i].name)) return &IR_BUILTINS[i];
    return NULL;
}
// ★★★★★ **자리에 가둔 이름** (RFC-0125, 2026-09-24) — 계산 잎 열다섯은 `call_builtin` 뒤에서만 선다.
//   `ir_builtin` 은 합집합을 보므로 arity·IR 낱말 조회는 전과 같다. 달라지는 것은 **이 술어**를
//   보고 «맨몸으로 왔나» 를 가르는 자리 하나뿐이다.
static const ir_builtin_t CB_BUILTINS[] = {
#define X(n, w, a) { #n, w, a },
    LOW_CALL_BUILTIN(X)
#undef X
};
const ir_builtin_t *ir_call_builtin(proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < sizeof CB_BUILTINS / sizeof CB_BUILTINS[0]; i++)
        if (veq(name, CB_BUILTINS[i].name)) return &CB_BUILTINS[i];
    return NULL;
}
// ★ RFC-0030 D2′ — 이 def 가 받은 `cap <kind>` 파라미터의 이름(없으면 빈 뷰).
//   `args` 로 시작했고 `env` 가 **같은 길을 그대로** 따라온다 — cap 이름만 다르다.
// ★★★★★ **권위는 종류로 온다 — 그리고 그 표는 하나여야 한다** (RFC-0077 §P1-2, 2026-08-14).
//   호스트 잎이 어떤 종류의 권한을 요구하는지는 여태 **하강 안에만** 있었다(TOPS·CLOPS·FOPS·
//   NOPS·…). 그래서 검사기는 그것을 모르고, 잘못된 종류를 든 프로그램이 `--check` 를
//   **통과했다** — 거절은 하강에서만 났고 진단은 `E-IR-UNSUP`("지원 안 함")이었다.
//   ⇒ **권위 문제가 미구현 문제로 보고되고 있었다.** 그 둘은 다른 것이다: 하나는 *"이 기능이
//     아직 없다"* 이고 다른 하나는 *"당신은 그럴 권리가 없다"* 다.
//   ★ 표를 여기 한 곳에 두고 검사기가 **빌려 쓴다**(두 벌이면 갈린다 — 이 저장소의 규율).
const char *low_ir_leaf_cap_kind(proven_u8str_view_t name) {
    static const struct { const char *w; const char *kind; } LEAF_CAP[] = {
        { "@tty_raw", "tty" }, { "@tty_read", "tty" }, { "@tty_size", "tty" },
        { "@time_now", "clock" }, { "@time_sleep", "clock" }, { "@time_local", "clock" },
        { "@io_open", "file_system" },
        // ★ RFC-0191 D4 — 연 뒤의 읽기 · 쓰기 · 닫기는 `cap io` 로 한다(파일을 여는 데 `cap file_system` 이 이미 들었다).
        //   `cap file_system` 을 대도 되고, 그때는 파일만 만진다(표준 통로는 아니다) — `low_ir_leaf_cap_alt`.
        { "@io_read", "io" }, { "@io_write", "io" }, { "@io_close", "io" }, { "@io_seek", "io" },
        { "@write_out", "io" }, { "@read_in", "io" },
        { "@file_type", "file_system" }, { "@link_type", "file_system" },
        { "@dir_open", "file_system" }, { "@dir_read", "file_system" }, { "@dir_close", "file_system" },
        { "@dir_make", "file_system" }, { "@path_remove", "file_system" }, { "@path_rename", "file_system" },
        { "@net_pair", "net" }, { "@net_send", "net" }, { "@net_recv", "net" }, { "@net_close", "net" },
        { "@net_listen", "net" }, { "@net_port", "net" }, { "@net_connect", "net" }, { "@net_accept", "net" },
        { "@net_resolve", "net" },
        { "@proc_spawn", "process" }, { "@proc_read", "process" }, { "@proc_poll", "process" },
        { "@proc_wait", "process" }, { "@proc_kill", "process" },
        { "@random_bytes", "random" },
        { "@env_get", "env" },
        { "alloc_bytes", "allocator" }, { "@grow_bytes", "allocator" },
    };
    for (size_t i = 0; i < sizeof LEAF_CAP / sizeof LEAF_CAP[0]; i++)
        if (veq(name, LEAF_CAP[i].w)) return LEAF_CAP[i].kind;
    return 0;
}
// 그 잎이 받아 주는 둘째 권한(없으면 NULL)
const char *low_ir_leaf_cap_alt(proven_u8str_view_t name) {
    return veq(name, "@io_read") || veq(name, "@io_write") || veq(name, "@io_close") || veq(name, "@io_seek") ? "file_system" : NULL;
}
proven_u8str_view_t ir_capname_of(const low_cst_t *def_form, const char *kind) {
    proven_u8str_view_t none = { 0 };
    if (!def_form) return none;
    low_op_header_t h = low_op_header(def_form);
    for (proven_size_t q = 0; q < h.np; q++) {
        proven_size_t cw = h.p[q].core;
        if (cw + 1 < h.p[q].te && cw + 1 < def_form->nkids &&
            is_atom(def_form->kids[cw]) && is_atom(def_form->kids[cw + 1]) &&
            veq(def_form->kids[cw]->tok.lex, "cap") &&
            veq(def_form->kids[cw + 1]->tok.lex, kind))
            return h.p[q].name;
    }
    return none;
}
// ★★★ WO-0221 — 첫 피연산자가 **그 종류의 권한 입력 가운데 어느 것이든** 이름하면 된다(RFC-0112 D5(4) 와 같은 규칙).
//   전엔 그 종류의 **첫** 권한 이름과만 대조해서, 같은 종류의 둘째 권한을 대면 «권한이 없다»(`E-CAP-MISSING`)로 오진했다.
bool ir_names_cap(const low_cst_t *def_form, proven_u8str_view_t name, const char *kind) {
    if (!def_form) return false;
    low_op_header_t h = low_op_header(def_form);
    for (proven_size_t q = 0; q < h.np; q++) {
        if (!proven_u8str_view_eq(h.p[q].name, name)) continue;
        proven_size_t cw = h.p[q].core;
        return cw + 1 < h.p[q].te && cw + 1 < def_form->nkids &&
               is_atom(def_form->kids[cw]) && is_atom(def_form->kids[cw + 1]) &&
               veq(def_form->kids[cw]->tok.lex, "cap") && veq(def_form->kids[cw + 1]->tok.lex, kind);
    }
    return false;
}
// ★★★ **«권한이 없다» 는 원인을 말해야 한다** (결함 노트 #50, 2026-09-16).
//   여태 잎이 첫 피연산자에서 권한을 못 찾으면 무조건 `E-CAP-MISSING`(«entry 가 받은 값을
//   첫 피연산자로 대라»)이었다. 그런데 실제로 흔한 두 원인은 다른 것이다:
//     ① 받은 권한을 **지역 이름에 옮겨 담았다**(`let k be cap io out .`) — 그 이름은
//        서명에 없으므로 추적이 끊긴다. 권한은 값처럼 복사해 다니는 것이 아니다.
//     ② **다른 종류**의 권한을 댔다(`write_out` 에 `cap file_system`) — 없는 것이 아니라
//        맞지 않는 것이다(`E-CAP-KIND`).
//   둘 다 "entry 가 첫 피연산자로 받았다" 는 문장으로는 **원인이 안 보인다**.
bool ir_local_cap_kind(const low_cst_t *nd, proven_u8str_view_t name,
                              proven_u8str_view_t *kind) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && is_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) &&
        is_atom(nd->kids[1]) && proven_u8str_view_eq(nd->kids[1]->tok.lex, name) &&
        is_atom(nd->kids[2]) && veq(nd->kids[2]->tok.lex, "cap") && is_atom(nd->kids[3])) {
        *kind = nd->kids[3]->tok.lex; return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ir_local_cap_kind(nd->kids[i], name, kind)) return true;
    return false;
}
bool ir_param_cap_kind(const low_cst_t *def_form, proven_u8str_view_t name,
                              proven_u8str_view_t *kind) {
    if (!def_form) return false;
    low_op_header_t h = low_op_header(def_form);
    for (proven_size_t q = 0; q < h.np; q++) {
        if (!proven_u8str_view_eq(h.p[q].name, name)) continue;
        proven_size_t cw = h.p[q].core;
        if (cw + 1 < h.p[q].te && cw + 1 < def_form->nkids &&
            is_atom(def_form->kids[cw]) && is_atom(def_form->kids[cw + 1]) &&
            veq(def_form->kids[cw]->tok.lex, "cap")) { *kind = def_form->kids[cw + 1]->tok.lex; return true; }
        return false;
    }
    return false;
}
// 원인을 알면 그것을 말하고 true 를 준다 — 그러면 부르는 쪽은 일반 문구를 내지 않는다.
bool ir_cap_cause(ir_ctx_t *c, const char *kind, low_cst_t *const *k,
                         const proven_size_t *pos, proven_size_t end, proven_u32 line) {
    if (!(*pos < end && is_atom(k[*pos]))) return false;
    proven_u8str_view_t nm = k[*pos]->tok.lex, got = { 0 };
    char buf[256];
    if (ir_param_cap_kind(c->def_form, nm, &got)) {
        if (veq(got, kind)) return false;                 // 종류가 맞다 — 다른 이유다
        low_bfmt(buf, sizeof buf,
                 "this leaf needs a `cap {}`, and `{}` is a `cap {}`. One capability never "
                 "stands in for another: each names a different right, and holding one says "
                 "nothing about the other (RFC-0011)",
                 proven_arg_cstr(kind), low_sv((const char *)nm.ptr, (int)nm.size), low_sv((const char *)got.ptr, (int)got.size));
        ir_fail_buf(c, "E-CAP-KIND", buf, line);
        return true;
    }
    if (ir_local_cap_kind(c->def_form, nm, &got)) {
        low_bfmt(buf, sizeof buf,
                 "`{}` is a LOCAL that a `cap {}` was copied into. A capability is not a value "
                 "you carry in a local name: only a parameter of this op names a right it was "
                 "handed, so hand the parameter itself to the leaf (RFC-0030 D2)",
                 low_sv((const char *)nm.ptr, (int)nm.size), low_sv((const char *)got.ptr, (int)got.size));
        ir_fail_buf(c, "E-CAP-LOCAL", buf, line);
        return true;
    }
    return false;
}
// (구판 이름 유지 — 호출부가 읽기 쉽다)
//   권한은 여기서 갈린다: `count`/`arg` 는 이 이름을 첫 피연산자로 댈 때만 인자에 닿는다.
proven_u8str_view_t ir_argscap_of(const low_cst_t *f) { return ir_capname_of(f, "args"); }
// ★★★ **문자열 리터럴의 이스케이프를 푼다** — 여태 **스캔만 하고 디코드를 안 했다.**
//   렉서는 `\\X` 를 만나면 두 글자를 건너뛴다(그래서 `\\"` 가 문자열을 안 끝낸다). 그런데
//   방출하는 값이 **원문 구간 그대로**라, `"a\\"b"` 가 4 바이트(a·\\·"·b)였다:
//   ⇒ **문자열 값에 따옴표를 넣을 방법이 아예 없었다.** 그리고 렉서 주석은
//     `with \\" and \\\\ escapes` 라고 **약속하고 있었다** — 검사되지 않는 약속은 거짓말이다(§0).
//   ★ 어휘는 **닫혀 있다**(7): \\\\ \\" \\n \\t \\r \\0 \\xNN. 모르는 이스케이프는 **거절한다** —
//     조용히 백슬래시를 남기면 그것이 다시 '반만 있는' 상태다.
//   ★ 디코드는 **줄이기만** 한다(2~4 글자 → 1 바이트)므로 원문 길이 예산이면 항상 넉넉하다.
// ★★★ **`\\xNN` 은 자리 수가 고정이다(정확히 두 자리)** — 그것이 이 설계의 요점이다.
//   C·C++ 의 `\\x` 는 16진수를 **끝없이** 먹어서 `"\\x41" "2"` 가 붙는 순간 다른 바이트가 된다.
//   Rust·Zig 는 그 실수를 **길이 고정**으로 닫았고(가변인 것은 중괄호를 쓰는 `\\u{…}` 뿐이다),
//   여기도 같은 규율을 쓴다: 두 자리가 아니면 **거절**한다. ⇒ 탐욕이 원리상 불가능하다.
//   ☞ Rust 의 `str` 은 UTF-8 이라 `\\x` 를 0x7F 까지로 막지만, 여기 문자열은 `slice u8` 이라
//     그 제한이 필요 없다(Zig 와 같은 자리) — 0x00~0xFF 를 전부 적을 수 있다.
//   ★ 이것이 없어서 `lib/term.low` 는 ESC 를 `set (index buf pos) 27 .` 로 **산술로** 썼다.
static proven_i32 ir_hexdig(proven_u8 ch) {
    if (ch >= '0' && ch <= '9') return (proven_i32)(ch - '0');
    if (ch >= 'a' && ch <= 'f') return (proven_i32)(ch - 'a' + 10);
    if (ch >= 'A' && ch <= 'F') return (proven_i32)(ch - 'A' + 10);
    return -1;
}
bool ir_unescape(ir_ctx_t *c, proven_u8str_view_t raw, proven_u32 line,
                        proven_u8str_view_t *out) {
    low_ir_t *ir = c->out;
    if (!ir_strbuf_room(ir, raw.size)) {
        ir_fail(c, "E-IR-UNSUP", "out of memory for string literal bytes", line);
        return false;
    }
    proven_u8 *dst = ir->strbuf + ir->strbuf_len;
    proven_size_t n = 0;
    for (proven_size_t i = 0; i < raw.size; i++) {
        proven_u8 ch = raw.ptr[i];
        if (ch != '\\') { dst[n++] = ch; continue; }
        if (i + 1 >= raw.size) {
            ir_fail(c, "E-STR-ESCAPE", "a string ends with a lone backslash — an escape needs "
                    "the character it escapes", line);
            return false;
        }
        proven_u8 e = raw.ptr[++i];
        switch (e) {
            case '\\': dst[n++] = '\\'; break;
            case '"':  dst[n++] = '"';  break;
            // ★★★ **작은따옴표** (2026-08-25 · 소유자 결정). 이것이 없어서 `'\\''` 가 거부됐고,
            //   정본은 `CHAR` 줄에서 허용한다 적고 `escape` 줄에서는 안 적어 **자기 안에서
            //   갈려 있었다**. 더하는 것으로 그 갈림을 닫는다.
            case '\'': dst[n++] = '\''; break;
            case 'n':  dst[n++] = '\n'; break;
            case 't':  dst[n++] = '\t'; break;
            case 'r':  dst[n++] = '\r'; break;
            // ★★ C 의 남은 단순 이스케이프 넷. 제어 문자를 `\x07` 로만 적게 하면 읽는 사람이
            //   표를 찾아봐야 한다 — 이름이 있는 것에는 이름을 준다.
            case 'a':  dst[n++] = 0x07; break;   // 벨
            case 'b':  dst[n++] = 0x08; break;   // 백스페이스
            case 'f':  dst[n++] = 0x0C; break;   // 폼피드
            case 'v':  dst[n++] = 0x0B; break;   // 수직 탭
            case '0':  dst[n++] = 0;    break;
            // ★★★★ **유니버설 문자 이름** `\uXXXX` · `\UXXXXXXXX` (2026-08-25 · 소유자 결정).
            //   ☞ 코드포인트를 **UTF-8 바이트로** 푼다. 그러면 접두사 재인코딩(`u`·`U`)이
            //     그대로 맞물린다 — 이스케이프가 인코딩을 몰라도 된다.
            //   ★ 자리 수는 **고정**이다(4 · 8). `\xNN` 을 두 자리로 고정한 것과 같은 이유다:
            //     가변 길이면 리터럴 옆에 십육진 글자 하나가 붙는 것만으로 값이 바뀐다.
            //   ★★ 서러게이트 자리(D800~DFFF)와 0x10FFFF 초과는 **거부**한다. 그것들은
            //     코드포인트가 아니고, 조용히 받으면 그 리터럴이 거짓말이 된다.
            case 'u':
            case 'U': {
                proven_size_t want = (e == 'u') ? 4 : 8;
                if (i + want >= raw.size) {
                    ir_fail(c, "E-STR-ESCAPE",
                            "`\\u` needs EXACTLY four hex digits and `\\U` exactly eight — this one "
                            "runs off the end of the literal. The width is fixed on purpose, the "
                            "same reason `\\xNN` is: a greedy escape changes meaning when another "
                            "hex digit is written next to it", line);
                    return false;
                }
                proven_u32 cp = 0;
                for (proven_size_t q = 1; q <= want; q++) {
                    proven_i32 d = ir_hexdig(raw.ptr[i + q]);
                    if (d < 0) {
                        ir_fail(c, "E-STR-ESCAPE",
                                "`\\u` needs EXACTLY four hex digits and `\\U` exactly eight — "
                                "0-9 a-f A-F, no more and no fewer. Pad with leading zeros "
                                "(\\u00e9, not \\ue9)", line);
                        return false;
                    }
                    cp = (cp << 4) | (proven_u32)d;
                }
                i += want;
                if ((cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) {
                    ir_fail(c, "E-STR-ESCAPE",
                            "this is not a code point. The surrogate range (D800-DFFF) belongs to "
                            "UTF-16's encoding, not to Unicode's characters, and nothing above "
                            "10FFFF exists. Accepting it would put a byte sequence in your literal "
                            "that names no character", line);
                    return false;
                }
                // UTF-8 로 싣는다.
                if (cp < 0x80u) dst[n++] = (proven_u8)cp;
                else if (cp < 0x800u) {
                    dst[n++] = (proven_u8)(0xC0u | (cp >> 6));
                    dst[n++] = (proven_u8)(0x80u | (cp & 0x3Fu));
                } else if (cp < 0x10000u) {
                    dst[n++] = (proven_u8)(0xE0u | (cp >> 12));
                    dst[n++] = (proven_u8)(0x80u | ((cp >> 6) & 0x3Fu));
                    dst[n++] = (proven_u8)(0x80u | (cp & 0x3Fu));
                } else {
                    dst[n++] = (proven_u8)(0xF0u | (cp >> 18));
                    dst[n++] = (proven_u8)(0x80u | ((cp >> 12) & 0x3Fu));
                    dst[n++] = (proven_u8)(0x80u | ((cp >> 6) & 0x3Fu));
                    dst[n++] = (proven_u8)(0x80u | (cp & 0x3Fu));
                }
                break;
            }
            case 'x': {
                // ★ **정확히 두 자리** — 하나만 있어도, 세 자리째가 16진이어도 상관없다.
                //   더 먹지 않으므로 `"\xff" `+`"e"` 같은 이어붙임이 값을 바꾸지 못한다.
                if (i + 2 >= raw.size) {
                    ir_fail(c, "E-STR-ESCAPE",
                            "`\\x` needs EXACTLY two hex digits (\\x00 … \\xff) — this one runs "
                            "off the end of the string. The width is fixed on purpose: a greedy "
                            "\\x is how \"\\x41\" changes meaning when another hex digit is "
                            "appended next to it", line);
                    return false;
                }
                proven_i32 hi = ir_hexdig(raw.ptr[i + 1]);
                proven_i32 lo = ir_hexdig(raw.ptr[i + 2]);
                if (hi < 0 || lo < 0) {
                    ir_fail(c, "E-STR-ESCAPE",
                            "`\\x` needs EXACTLY two hex digits (\\x00 … \\xff) — 0-9 a-f A-F, "
                            "no more and no fewer. Write a one-digit byte with a leading zero "
                            "(\\x07, not \\x7)", line);
                    return false;
                }
                dst[n++] = (proven_u8)(hi * 16 + lo);
                i += 2;
                break;
            }
            default:
                ir_fail(c, "E-STR-ESCAPE",
                        "unknown escape in a string literal — the set is CLOSED: "
                        "\\\\ \\\" \\' \\a \\b \\f \\n \\r \\t \\v \\0 \\xNN \\uXXXX \\UXXXXXXXX. "
                        "(Octal escapes are NOT in it: this language has no octal at all, and "
                        "`0755` is 755.) (Refusing beats silently keeping the backslash: "
                        "that is how this literal came to hold a byte nobody wrote.) For arbitrary "
                        "bytes and multiple lines, use a text literal (`text TAG … TAG`) — its body is RAW", line);
                return false;
        }
    }
    *out = (proven_u8str_view_t){ .ptr = dst, .size = n };
    ir->strbuf_len += n;
    return true;
}
// ★★★ **접두 리터럴의 어휘는 닫힌 집합이다** (RFC-0035 D5 · C23 의 `u8"…"`·`u"…"`·`U"…"`).
//
//     접두사 없음 · u8  → 원소 1 바이트 (UTF-8) — `u8"…"` 은 `"…"` 과 **완전히 같다**
//     u                 → 원소 2 바이트 (UTF-16 코드 유닛, 비-BMP 는 서러게이트 쌍)
//     U                 → 원소 4 바이트 (UTF-32 = 코드포인트)
//
//   ★ 반환하는 것은 **원소폭**이지 인코딩 이름이 아니다 — 어휘가 둘로 갈리지 않게(교훈 7).
//   ★ 그 밖의 접두사는 **거절**한다. 이 자리가 RFC-0035 D5 의 사용자 처리기가 들어올 문이고,
//     그때까지 열어 두면 `hex"41"` 이 **조용히 이름 없는 무언가**가 된다.
proven_i32 ir_str_prefix_width(proven_u8str_view_t p) {
    if (p.size == 0)   return 1;
    // ★★★ **`u8` 를 없앴다** (2026-08-25 · 소유자 결정). `u8"…"` 은 `"…"` 과 **완전히 같았다**
    //   — 곧 순수한 동의어이고, §2.5 는 동의어를 금지한다. `;` 를 지운 것과 **같은 논거**다.
    //   이 언어의 기본이 이미 u8 이므로 그 접두사는 아무것도 더 말하지 않았다.
    //   ⇒ 접두사는 둘뿐이다: `u`(UTF-16 코드 유닛) · `U`(코드포인트).
    if (veq(p, "u"))   return 2;
    if (veq(p, "U"))   return 4;
    if (veq(p, "r"))   return 1;   // ★ 날 문자열 `r"…"` — 바이트이고, 본문을 풀지 않는다(정본 §6.1 (13a))
    return -1;
}

// UTF-8 바이트열을 폭 `w`(2·4)의 코드 유닛으로 다시 싣는다 — **리틀엔디언**으로.
//   ★★★ 바이트 순서를 내가 고르지 않는다. **런타임 규약이 이미 있다**: 타입 있는 슬라이스의
//     원소는 어느 호스트·어느 타깃에서도 리틀엔디언으로 담기고, VM 은
//     `x = (x<<8) | p[k]` 로, 네이티브는 `lw_ld_le` 로 **같은 방식으로** 읽는다.
//     ⇒ 리터럴도 그 규약을 따르면 VM ≡ native 가 저절로 성립하고, `mips_be` 도 문제가 아니다.
//   ☞ 처음엔 "호스트 순서로 담고 C 는 원소 타입 배열로 낸다" 로 지었다가 **VM ≢ native** 를
//     실측했다(네이티브가 94, VM 이 42). 규약이 이미 있는 자리에 새 규약을 지으면 갈린다.
bool ir_widen_units(ir_ctx_t *c, proven_u8str_view_t utf8, proven_i32 w,
                           proven_u32 line, proven_u8str_view_t *out) {
    low_ir_t *ir = c->out;
    // 최악의 경우: 모든 바이트가 ASCII 한 글자 ⇒ 바이트마다 원소 하나.
    if (!ir_strbuf_room(ir, utf8.size * (proven_size_t)w)) {
        ir_fail(c, "E-IR-UNSUP", "out of memory for string literal bytes", line);
        return false;
    }
    proven_u8 *dst = ir->strbuf + ir->strbuf_len;
    proven_size_t n = 0;
    for (proven_size_t i = 0; i < utf8.size; ) {
        // ★ 2026-10-02 — 한 글자 풀기는 proven v0.6.0 의 `proven_utf8_decode_next`(엄격: overlong·surrogate·범위도 본다).
        //   전엔 손으로 풀어 `\xC0\x80` 같은 overlong 을 글자 0 으로 받아 주었다.
        proven_utf8_char_t uc = proven_utf8_decode_next(utf8, i);
        if (uc.err == PROVEN_ERR_NEED_MORE) {
            ir_fail(c, "E-STR-ESCAPE", "a multi-byte character is cut short in this literal", line);
            return false;
        }
        if (uc.err != PROVEN_OK) {
            // ★ 소스는 이미 well-formed UTF-8 이다(E-LEX-UTF8). 여기 닿는 유일한 길은
            //   `\xNN` 이 0x7F 위의 **생바이트**를 넣은 것이다 — 그 바이트는 문자가 아니다.
            proven_u8 b0 = utf8.ptr[i];
            bool lone = (b0 & 0xc0) == 0x80 || b0 == 0xc0 || b0 == 0xc1 || b0 >= 0xf5;   // 어떤 글자의 첫 바이트도 될 수 없다
            ir_fail(c, "E-STR-ESCAPE", lone
                    ? "`\\xNN` above \\x7f has no meaning inside a `u\"…\"` or `U\"…\"` literal: "
                      "those literals hold CHARACTERS (code units), and a lone byte above ASCII is "
                      "not a character. Write the character itself (the source is UTF-8), or use a "
                      "plain \"…\"/u8\"…\" literal where \\xNN names a BYTE"
                    : "`\\xNN` above \\x7f has no meaning inside a `u\"…\"` or `U\"…\"` literal "
                      "(it cut a character in half). Write the character itself, or use a plain "
                      "\"…\"/u8\"…\" literal where \\xNN names a BYTE", line);
            return false;
        }
        proven_u32 cp = uc.cp; proven_size_t need = uc.len;
        i += need;
        if (w == 4) {
            for (proven_size_t k = 0; k < 4; k++) dst[n + k] = (proven_u8)((cp >> (8 * k)) & 0xff);
            n += 4;
        } else if (cp >= 0x10000u) {
            // ★ 비-BMP = **서러게이트 쌍**. 여기서 조용히 자르면 `u"…"` 이 U+FFFD 나 잘린
            //   문자를 담게 된다 — UTF-16 이 원래 그렇게 생겼으므로 쌍으로 낸다.
            proven_u32 v = cp - 0x10000u;
            proven_u32 hi = 0xd800u + (v >> 10), lo = 0xdc00u + (v & 0x3ffu);
            proven_u32 pair[2] = { hi, lo };
            for (proven_size_t p = 0; p < 2; p++) {
                dst[n++] = (proven_u8)(pair[p] & 0xff);
                dst[n++] = (proven_u8)((pair[p] >> 8) & 0xff);
            }
        } else {
            dst[n++] = (proven_u8)(cp & 0xff);
            dst[n++] = (proven_u8)((cp >> 8) & 0xff);
        }
    }
    *out = (proven_u8str_view_t){ .ptr = dst, .size = n };
    ir->strbuf_len += n;
    return true;
}
// ★★ 이름이 **빌트인**과 겹치는가. 겹치면 그 선언은 **영원히 호출되지 않는다** —
//   해석기가 언제나 빌트인을 고른다. `fn count …` 이 컴파일되고, `count a` 는
//   **빌트인 count** 를 부른다. 사용자의 op 은 **존재하지만 존재하지 않는다.**
//   이름공간이 평면이므로(E-NAME-DUP · E-NAME-SHADOW) 이것도 같은 죄다: **조용히 다른 것을 고른다.**
// ★ RFC-0147 (2026-10-12) — 빌트인 연산을 감싼 표준 라이브러리 op 의 이름(`모듈.op`). 없으면 NULL.
//   `E-BUILTIN-BARE` 가 읽는다: 맨 이름으로 부른 사람에게 `call_builtin` 이 아니라 **라이브러리의 이름**을 먼저 댄다.
const char *low_builtin_wrapper(proven_u8str_view_t name) {
    static const struct { const char *w; const char *lib; } WR[] = {
        { "write_out", "io.write_all" }, { "read_in", "io.read_all" }, { "io_read", "io.next_chunk" }, { "io_write", "io.write_all" }, { "io_open", "files.open_reader" }, { "find_byte", "strings.find_byte" },
        { "arg", "args.get" }, { "env_get", "env.get" },
        { "time_now", "clock.now_ns" }, { "time_local", "clock.local_packed" }, { "time_sleep", "clock.sleep_ms" },
        { "tty_raw", "tty.raw" }, { "tty_read", "tty.read" }, { "tty_size", "tty.size" },
        { "random_bytes", "random.bytes" },
        { "reactor_new", "reactor.new" }, { "r_read", "reactor.read" }, { "r_write", "reactor.write" },
        { "sqrt", "math.sqrt" }, { "floor", "math.floor" }, { "ceil", "math.ceil" }, { "round", "math.round" },
        { "sin", "math.sin" }, { "cos", "math.cos" }, { "exp", "math.exp" }, { "log", "math.log" },
        { "pow", "math.pow" }, { "fmod", "math.fmod" },
        { "sum_seq", "math.sum_seq" }, { "sum_neumaier", "math.sum_neumaier" },
        { "dir_make", "files.make_dir" }, { "path_remove", "files.remove" }, { "path_rename", "files.rename" },   // RFC-0140 §8-2
        { "proc_spawn", "process.launch" }, { "proc_read", "process.read_output" }, { "proc_poll", "process.check" },
        { "proc_wait", "process.wait_exit" }, { "sha256", "hash.sha256" }, { "mul_hi", "bigint64.mul_hi" },
    };
    for (proven_size_t i = 0; i < sizeof WR / sizeof WR[0]; i++) if (veq(name, WR[i].w)) return WR[i].lib;
    return NULL;
}
bool low_ir_is_builtin_op(proven_u8str_view_t name) {      // `call_builtin` 뒤에 서는 이름인가 (저자가 적는 철자로)
    if (ir_call_builtin(name)) return true;
#define X(w) if (veq(name, #w)) return true;
    LOW_CALL_HOST(X)
#undef X
    return false;
}
bool low_ir_is_builtin_name(proven_u8str_view_t name) {
    // ★ 빌트인 연산은 제 이름공간을 갖는다 — 그 철자는 저자의 이름과 부딪치지 않는다(예약이 아니다).
    //   `@` 로 시작하는 것은 `call_builtin` 을 벗긴 권한 빌트인의 **안쪽 철자**다(저자는 적을 수 없다).
    if (name.size && name.ptr[0] == (proven_u8)'@') return true;
    if (low_ir_is_builtin_op(name)) return false;
    if (ir_builtin(name)) return true;               // LOW_BUILTINS (add·gt·len·index …)
    // ★ 전엔 여기 **손으로 적은 목록(NB)** 이 있었고 **39 개 중 34 개가 arity 표와 중복**이었다.
    //   같은 어휘를 두 곳에 적으면 갈린다(교훈 7). 이제 표에서 읽는다 — arity 를 못 적는
    //   특수형과 파이프라인 스테이지도 **같은 헤더**에 산다(LOW_SPECIAL · LOW_STAGES).
    // ★★★ **LOW_SHAPES 도 여기 든다** (2026-07-22, 실측으로 세 번 아팠다): `sum`·`ok`·`min`·`max`·
    //   `view`·`cast`·`fold`·`map`·`filter` … 는 **전위 적용 빌트인**이라 지역/op 이름으로 쓰면
    //   해석기가 가로채 문장이 다르게 묶인다(`return sum .` → 빌트인 `sum` 이 피연산자를 찾는다 →
    //   "피연산자 부족" → 정규화기가 그 구간을 flat 하게 남긴다 = **조용한 태그-경로**). 전엔
    //   LOW_BUILTINS·LOW_SPECIAL 만 봐서 이 부류가 새어 나갔다(`gt` 는 잡히는데 `sum` 은 안 잡혔다).
    //   ⇒ **이제 잡는다.** ★ LOW_VOCAB_ONLY(pipe 스테이지 scan·take …)는 **여전히 제외** — 그것들은
    //     `pipe … do … end` **안에서만** 스테이지라, 밖의 사용자 이름과 안 부딪힌다(json.low 의 `scan`).
    static const char *NB[] = {
#define X(n) #n,
        LOW_SPECIAL(X)          /* ★ **예약 이름만**. 어휘 전체가 아니다(LOW_VOCAB_ONLY 는 제외) */
#undef X
    };
    for (proven_size_t i = 0; i < sizeof NB / sizeof NB[0]; i++) if (veq(name, NB[i])) return true;
    static const char *SH[] = {
#define X(n, s) #n,
        LOW_SHAPES(X)           /* ★ 전위 적용 shape 빌트인 — 지역/op 이름 금지 */
#undef X
    };
    for (proven_size_t i = 0; i < sizeof SH / sizeof SH[0]; i++) if (veq(name, SH[i])) return true;
    // ★ RFC-0142 (2026-10-09) — 하강이 이름으로 읽는 특수형(`some` · `await` · `channel` · `isa` …)도 잡는다. 전엔 어휘 표에 없어서
    //   지역 이름으로 쓸 수 있었고, 그러면 그 이름을 값으로 읽는 자리에서 하강이 가로챘다. `copy` · `drain` 만은 문맥
    //   낱말이다 — 같은 이름의 사용자 op 이 있으면 그 부름이다(RFC-0132 P3 · 액터의 `drain`). 갈래의 칸을 꺼내는 연산은 `payload` 다(옛 `get` — 사용자 op 의 이름과 갈라 놓았다).
    static const char *NS[] = {
#define X(n, s) #n,
        LOW_NAMED_SHAPES(X)
#undef X
    };
    for (proven_size_t i = 0; i < sizeof NS / sizeof NS[0]; i++)
        if (veq(name, NS[i]) && !veq(name, "copy") && !veq(name, "drain")) return true;
    return false;
}
// ★ 구간 분석 스택이 넘쳐 **포기한** 횟수(RFC-0077 P1-5) — 조용하지 않게 하려고 센다.
 proven_u64 g_iv_stack_full = 0;
proven_u64 low_ir_iv_stack_full(void) { return g_iv_stack_full; }
proven_size_t ir_def_find(const low_ir_t *ir, proven_u8str_view_t name, bool *found) {
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        if (proven_u8str_view_eq(ir->defs[i].name, name)) { *found = true; return i; }
    *found = false; return 0;
}
// ★★★★★ **맨이름은 제 모듈부터 찾는다** (2026-08-07).
//
//   `ir_def_find` 는 이름만 보고 **첫 정의**를 집는다. 한 모듈만 있을 때는 그것이 옳았다.
//   그러나 두 모듈이 같은 이름을 export 하면 — `utf8` 과 `utf16` 은 `decode`·`next`·
//   `count_chars`·`is_valid` 넷을 겹친다 — 자기 export 를 맨이름으로 부르는 자리가
//   **먼저 선언된 모듈**에 묶였다. 즉 **선언 순서가 프로그램의 뜻을 바꿨다**:
//
//       lowentc … utf8.low utf16.low conv.low   →  f() = 107   (utf16 이 깨진다)
//       lowentc … utf16.low utf8.low conv.low   →  f() = 106   (utf8 이 깨진다)
//
//   ☞ 그 전에는 `E-VISIBILITY` 가 이 자리를 **시끄럽게** 막고 있었다(맨이름으로 남의 모듈을
//     넘지 못한다). 그래서 결함은 *"평평한 이름의 한계"* 로 기록돼 있었다 — **막고 있던
//     오답이라 아무도 그 뒤를 못 봤다.** 검사만 풀면 조용한 오답이 된다: 둘 다 고쳐야 한다.
//   ★ 규칙은 한 줄이다: **제 모듈 안에서 제 이름은 제 것이다.** 없을 때만 밖을 본다.
 proven_size_t ir_def_find_in(ir_ctx_t *c, proven_u8str_view_t name, bool *found) {
    const low_ir_t *ir = c->out;
    if (c->def_owner.size) {
        for (proven_size_t i = 0; i < ir->ndefs; i++)
            if (proven_u8str_view_eq(ir->defs[i].name, name) &&
                ir->defs[i].owner_mod.size &&
                proven_u8str_view_eq(ir->defs[i].owner_mod, c->def_owner)) { *found = true; return i; }
    }
    return ir_def_find(ir, name, found);
}
// ★★★★★ **검사기가 좁힌 한정을 하강이 되찾는다** (알려진 결함 qualifier-erased-flat-lookup,
//   2026-08-11 발견 → 2026-08-14 고침).
//
//   `ck_narrow_qual` 은 `M.member` 를 bare `member` 로 **파괴적으로** 좁힌다 — 뒤의 검사기들이
//   bare 를 보게 하려고(RFC-0011). 그런데 **하강은 같은 CST 를 읽는다**: 그래서 아래
//   `ir_modqual_find`(모듈 안에서 찾는 옳은 조회)가 볼 것이 없어졌고, `ir_def_find_in` 이
//   이름만으로 **첫 정의**를 집었다. 두 모듈이 같은 이름을 가지면 **파일 순서가 뜻을 바꿨다**:
//
//       lowentc --check caller.low poly.low chacha.low   →  ok
//       lowentc --check caller.low chacha.low poly.low   →  E-TYPE-ARGMUT / E-IR-ARITY (틀림)
//
//   ⇒ 좁히는 쪽이 **가리킨 모듈을 `nd->qual_mod` 에 남기고**(low_cst.h), 여기서 그것을 읽는다.
//   ★ 되돌리기(검사 뒤 토큰 복원)로도 고칠 수 있었지만 **계약 검사가 bare 를 기대해** 깨졌다
//     (E-REQ-UNDEF, 실측) — 뒤끝을 바꾸는 편이 앞을 되돌리는 것보다 좁고 안전하다.
proven_size_t ir_def_find_q(ir_ctx_t *c, const low_cst_t *nd, bool *found) {
    if (nd->qual_mod.size) {
        for (proven_size_t i = 0; i < c->out->ndefs; i++)
            if (proven_u8str_view_eq(c->out->defs[i].name, nd->tok.lex) &&
                c->out->defs[i].owner_mod.size &&
                proven_u8str_view_eq(c->out->defs[i].owner_mod, nd->qual_mod)) {
                *found = true; return i;
            }
    }
    return ir_def_find_in(c, nd->tok.lex, found);
}
// ★ 모듈 한정 op 참조 `X.op` (RFC-0011): 점 정확히 하나·양쪽 비지 않음·head 가 **지역이 아니면**
//   (필드 접근 아님) 뒤 마디를 op 이름으로 본다. X 가 진짜 import 모듈이고 op 을 export 하는지는
//   검사층(ck_visibility) 소관 — 여기선 해소만. Type.op(def 이름에 점 포함)은 full-name 조회가 먼저 잡는다.
static bool ir_modqual_tail(ir_ctx_t *c, proven_u8str_view_t v, proven_u8str_view_t *tail) {
    proven_size_t dot = v.size;
    for (proven_size_t i = 0; i < v.size; i++)
        if (v.ptr[i] == (proven_u8)'.') { if (dot != v.size) return false; dot = i; }  // 점 하나만
    if (dot == v.size || dot == 0 || dot + 1 >= v.size) return false;
    proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
    bool lf; ir_local_find(c, head, &lf);
    if (lf) return false;   // 지역이면 필드 접근이지 모듈 한정이 아니다
    *tail = (proven_u8str_view_t){ .ptr = v.ptr + dot + 1, .size = v.size - dot - 1 };
    return true;
}
// ★★★ **한정자를 쓰이게 한다** (RFC-0060 재개 · 단계 U 슬라이스 ②).
//
//   `Y.op` 에서 Y 를 **떼고 맨이름으로** 찾던 것을, Y 가 가리키는 **모듈 안에서** 찾는다.
//   찾으면 그 def 이 답이다 — 같은 이름의 op 이 다른 모듈에 또 있어도 상관없다. 이것이
//   *"공존 불가 27 쌍"* 을 푸는 열쇠이고, 한정자가 장식이 아니게 되는 지점이다.
//
//   ★ **못 찾으면 맨이름으로 되돌아간다.** 아직 슬라이스 ③(E-NAME-DUP 완화)이 안 왔고,
//     `Type.op`(def 이름에 점이 든 것)·모듈 선언이 없는 단일 파일 등 여태 굴러온 자리가
//     있기 때문이다. **되돌아가기를 남겨 두는 동안에는 이 변경이 순수한 확장**이다 —
//     전에 풀리던 것은 전부 그대로 풀린다.
proven_size_t ir_modqual_find(ir_ctx_t *c, proven_u8str_view_t v, bool *found) {
    proven_u8str_view_t tail;
    *found = false;
    if (!ir_modqual_tail(c, v, &tail)) return 0;
    proven_size_t dot = 0;
    while (dot < v.size && v.ptr[dot] != (proven_u8)'.') dot++;
    proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
    // 별칭 → 모듈 (없으면 머리 자신을 모듈 이름으로 본다)
    proven_u8str_view_t m = head;
    for (proven_size_t a = 0; a < c->nusebind; a++)
        if (proven_u8str_view_eq(head, c->usebind[a])) { m = c->usemod[a]; break; }
    for (proven_size_t i = 0; i < c->out->ndefs; i++)
        if (proven_u8str_view_eq(c->out->defs[i].name, tail) &&
            c->out->defs[i].owner_mod.size &&
            proven_u8str_view_eq(c->out->defs[i].owner_mod, m)) { *found = true; return i; }
    return ir_def_find_in(c, tail, found);   // ← 되돌아가기(위 ★)
}
// ★★★ **맨이름이 두 모듈에 걸리면 그 자리는 결정되지 않는다** (단계 U 슬라이스 ③).
//
//   슬라이스 ②가 한정자를 쓰이게 했으므로 **다른 모듈의 같은 이름**은 이제 허용된다.
//   그러나 **가르지 않은 자리**는 여전히 "조용히 하나를 고르는" 자리다 — 규칙이 지키던 것은
//   *이름의 유일성*이 아니라 **참조가 유일하게 결정되는가** 였다.
//
//   ★ **이 판정은 해소기의 일이다.** 처음엔 검사층에서 CST 를 훑어 *"점이 있으면 한정"* 으로
// ★ 타입 자리 한정 정규화 (RFC-0011): `M.Type`(M=선언 모듈·점 하나) → bare `Type`. 아니면 그대로.
//   타입 이름은 빌트인과 안 겹치므로 좁혀도 안전. op 이름(get/len 충돌)은 여기 안 쓰고 ir_modqual_tail 이 맡는다.
 proven_u8str_view_t ir_strip_mod(ir_ctx_t *c, proven_u8str_view_t v) {
    proven_size_t dot = v.size, ndot = 0;
    for (proven_size_t i = 0; i < v.size; i++)
        if (v.ptr[i] == (proven_u8)'.') { if (dot == v.size) dot = i; ndot++; }
    if (ndot != 1 || dot == 0 || dot + 1 >= v.size) return v;
    proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
    for (proven_size_t m = 0; m < c->nmodnames; m++)
        if (proven_u8str_view_eq(head, c->modnames[m]))
            return (proven_u8str_view_t){ .ptr = v.ptr + dot + 1, .size = v.size - dot - 1 };
    // ★★ **`use M as N` 의 별칭도 머리다**(결함 #14). 별칭은 모듈 이름 표에 없으므로 위 고리가
    //   놓쳤고, 그래서 매뉴얼이 권하는 `use allocs as al .` 뒤의 `spawn actor al.bump_bytes` 가
    //   «액터가 아니다» 로 떨어졌다 — 별칭을 쓰라고 적어 놓고 별칭을 모르는 것이다.
    for (proven_size_t m = 0; m < c->nusebind; m++)
        if (proven_u8str_view_eq(head, c->usebind[m]))
            return (proven_u8str_view_t){ .ptr = v.ptr + dot + 1, .size = v.size - dot - 1 };
    return v;
}
// ★★ RFC-0152 (2026-10-24) — 타입 낱말이 **어느 모듈의 타입인가**: 검사층이 좁힌 한정(`qual_mod`), 아니면 `M.Type` 의 머리(M 이 모듈일 때).
//   별칭 머리(`use M as N`)와 맨 낱말은 비운다 — 모르면 모른다고 둔다(찾는 쪽이 옛 규칙으로 돌아간다).
proven_u8str_view_t ir_type_mod(ir_ctx_t *c, const low_cst_t *a) {
    if (!a || a->kind != LOW_CST_ATOM) return (proven_u8str_view_t){ 0 };
    if (a->qual_mod.size) return a->qual_mod;
    proven_u8str_view_t v = a->tok.lex;
    proven_size_t dot = v.size, ndot = 0;
    for (proven_size_t i = 0; i < v.size; i++)
        if (v.ptr[i] == (proven_u8)'.') { if (dot == v.size) dot = i; ndot++; }
    if (ndot != 1 || dot == 0 || dot + 1 >= v.size) return (proven_u8str_view_t){ 0 };
    proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
    for (proven_size_t m = 0; m < c->nmodnames; m++)
        if (proven_u8str_view_eq(head, c->modnames[m])) return head;
    return (proven_u8str_view_t){ 0 };
}
// ★★ RFC-0152 (2026-10-24) — `<타입>.<op>` 을 **그 타입의 모듈에서** 찾는다. 세 모듈(`bigint16/32/64`)이 같은 이름의 타입 `limb` 과 같은 이름의 op
//   `limb.limbs` 를 두면, 이름만으로는 맨 앞의 것(`bigint16`)이 잡혔다 — `bigint64.limb` 값으로 `method x. limbs. 32` 를 불러도 16 이 나왔다.
//   폭을 고르는 길(`rsa.verify_pss_by` · 곡선의 `_by`)이 한 단위에 세 폭 모듈이 있으면 **늘 16 비트 조각으로** 돌았다(답은 맞고 폭만 틀렸다).
proven_size_t ir_def_find_mod(ir_ctx_t *c, proven_u8str_view_t name, proven_u8str_view_t mod, bool *found) {
    if (mod.size)
        for (proven_size_t i = 0; i < c->out->ndefs; i++)
            if (proven_u8str_view_eq(c->out->defs[i].name, name) && proven_u8str_view_eq(c->out->defs[i].owner_mod, mod)) { *found = true; return i; }
    return ir_def_find_in(c, name, found);
}
// ★★★ **없는 이름은 그 이름을 댄다** (2026-09-14 — 공개 전 점검). 전엔 `E-IR-UNDEF: undefined name in expression`
//   한 줄이라, 처음 쓰는 사람은 **무엇이** 없는지 몰랐다(`strings.count_byte` 처럼 모듈에 없는 op 을 부른 흔한 실수).
//   ⇒ 이름을 대고, 한정된 이름이면 앞마디가 무엇인지(모듈·enum)에 따라 갈라 말한다. enum 에 없는 갈래는
//     제 코드(`E-ENUM-NOVARIANT`)로, 그 enum 의 갈래 목록과 함께.
static const char *low_renamed_word(proven_u8str_view_t w) {   // RFC-0127 — 옛 철자 → 새 철자(진단에만 쓴다)
#define X(o, n) if (veq(w, #o)) return #n;
    LOW_RENAMED(X)
#undef X
    return NULL;
}
void ir_fail_undef(ir_ctx_t *c, const low_cst_t *nd) {
    proven_u8str_view_t lex = nd->tok.lex, head = nd->qual_mod, tail = lex;
    if (!head.size) {
        proven_size_t i = low_view_last(lex, '.');
        if (i != PROVEN_INDEX_NOT_FOUND) { head = (proven_u8str_view_t){ .ptr = lex.ptr, .size = i }; tail = low_view_after_last(lex, '.'); }
    }
    char buf[640];
    if (head.size) {
        char vl[160]; size_t vn = 0; vl[0] = 0; int nv = 0;
        for (proven_size_t i = 0; i < c->nenumv; i++)
            if (c->enum_owner[i].size && proven_u8str_view_eq(c->enum_owner[i], head)) {
                nv++;
                int w = low_bfmt(vl + vn, sizeof vl - vn, "{}{}", proven_arg_cstr(vn ? ", " : ""), low_sv((const char *)c->enumv[i].ptr, (int)c->enumv[i].size));
                if (w < 0 || (size_t)w >= sizeof vl - vn) { vn = sizeof vl - 1; break; }
                vn += (size_t)w;
            }
        if (nv) {
            low_bfmt(buf, sizeof buf, "enum `{}` has no variant `{}` — its variants are: {}",
                     low_sv((const char *)head.ptr, (int)head.size), low_sv((const char *)tail.ptr, (int)tail.size), proven_arg_cstr(vl));
            ir_fail_buf(c, "E-ENUM-NOVARIANT", buf, nd->line);
            return;
        }
        bool is_mod = false;
        for (proven_size_t m = 0; m < c->nmodnames; m++) if (proven_u8str_view_eq(head, c->modnames[m])) is_mod = true;
        if (is_mod)
            low_bfmt(buf, sizeof buf, "module `{}` has no op or value named `{}` — check the spelling, and "
                     "that the module exports it (`export fn`/`export proc`)",
                     low_sv((const char *)head.ptr, (int)head.size), low_sv((const char *)tail.ptr, (int)tail.size));
        else
            low_bfmt(buf, sizeof buf, "undefined name `{}` — `{}` is not a module used by this unit (`use {} .`) "
                     "nor an enum", low_sv((const char *)lex.ptr, (int)lex.size), low_sv((const char *)head.ptr, (int)head.size),
                     low_sv((const char *)head.ptr, (int)head.size));
    } else if (low_renamed_word(lex))
        low_bfmt(buf, sizeof buf, "undefined name `{}` — this builtin is now spelled `{}` (RFC-0127: the bitset and "
                 "lane ops carry a prefix, so these short words are free for your own ops){}",
                 low_sv((const char *)lex.ptr, (int)lex.size), proven_arg_cstr(low_renamed_word(lex)),
                 proven_arg_cstr((veq(lex, "any") || veq(lex, "all")) ? ". Inside `pipe … do … end` the terminal stays `any`/`all`" : ""));
    else if (low_ir_is_builtin_op(lex)) {
        // ★ 저자의 이름 가운데 이 철자가 없다 — 빌트인 연산을 맨 이름으로 부르려던 것이다.
        // ★ RFC-0147 (2026-10-12) — 감싸개가 있는 것은 그 이름을 댄다. 배우는 사람이 다음에 칠 글자를 진단이 말한다.
        const char *wr = low_builtin_wrapper(lex);
        if (wr) {
            const char *dot = strchr(wr, '.');
            low_bfmt(buf, sizeof buf, "no op, local or input named `{}` is in scope. It is a builtin op: write `use {} .` "
                     "and call the library op `{} ...`. The builtin itself stands only after `call_builtin`",
                     low_sv((const char *)lex.ptr, (int)lex.size), low_sv(wr, (int)(dot ? dot - wr : 0)), proven_arg_cstr(wr));
        } else
        low_bfmt(buf, sizeof buf, "no op, local or input named `{}` is in scope. A builtin op has this name, and a builtin op "
                 "stands only after `call_builtin` — write `call_builtin {} ...`. Builtin ops live in their own "
                 "namespace: they are for the system library, and a program normally calls the library wrapper",
                 low_sv((const char *)lex.ptr, (int)lex.size), low_sv((const char *)lex.ptr, (int)lex.size));
        ir_fail_buf(c, "E-BUILTIN-BARE", buf, nd->line);
        return;
    }
    else if (veq(lex, "count") || veq(lex, "seg") || veq(lex, "segs") || veq(lex, "map") || veq(lex, "filter") || veq(lex, "fold"))
        // ★ RFC-0150 Q3 (1.13) — 1.12 까지 기본 연산이던 이름이다. 옮길 곳을 말한다. 전위 map · filter · fold 는 `pipe` 를 먼저 말한다
        //   (§8-24, 소유자 2026-10-21 «ㄱ 새 문법 없음, pipe» — 세 제약을 pipe 가 이미 푼다).
        low_bfmt(buf, sizeof buf, "undefined name `{}` — it was a core op until 1.12 and is an ordinary name since 1.13 (RFC-0150). "
                 "{}", low_sv((const char *)lex.ptr, (int)lex.size),
                 proven_arg_cstr(veq(lex, "count") ? "A bitset's size is `bitset_count <set> .`, a stack's `stack_count <stack> .`, the number of "
                                     "arguments `len <cap args> .`; inside `pipe` the terminal `count .` is unchanged"
                 : veq(lex, "seg") ? "One piece of a segments view is `segview.piece_at <view> <i> .` (`use segview .`)"
                 : veq(lex, "segs") ? "The number of pieces is `segview.piece_count <view> .` (`use segview .`)"
                 : "Write it as a `pipe`: `pipe <src> do map <op> . collect into <dst> . end .` (also `filter <op> .`, `fold <start> <op> .`; "
                   "`with <value>` passes a setting). The module `collection` (`collection.map` / `filter` / `fold`) is for code where "
                   "the element type carries the work"));
    else if (veq(lex, "adopt") || veq(lex, "clone") || veq(lex, "addr")) {
        // ★★ 2026-11-12 (W-20261111-2349 E1) — 정본 §6.9.4 가 뜻을 정했으나 아직 짓지 않은 낱말이다. 저자가 같은 이름의 op 을 지으면 그것이 선다
        //   (예약어가 아니다) — 여기 오는 것은 그런 op 이 없을 때뿐이다.
        low_bfmt(buf, sizeof buf, "`{}` is decided (canon 6.9.4: {}) but NOT BUILT yet — it stays tracked and is dropped if it proves "
                 "unnecessary", low_sv((const char *)lex.ptr, (int)lex.size),
                 proven_arg_cstr(veq(lex, "adopt") ? "it turns a `raw` location back into a safe slice inside `unsafe`"
                 : veq(lex, "addr") ? "`addr <local>` takes the location of a local as a number, inside `unsafe`" : "a deep copy of a value into a region"));
        ir_fail_buf(c, "E-UNSAFE-UNBUILT", buf, nd->line);
        return;
    }
    else
        low_bfmt(buf, sizeof buf, "undefined name `{}` — not a local, an input, an op, a constant or an enum "
                 "variant in scope here", low_sv((const char *)lex.ptr, (int)lex.size));
    ir_undef_emit(c, buf, nd);
}
// ★ RFC-0187 M5 — 글자 하나가 다르거나(바뀜 · 빠짐 · 더함) 이웃 글자가 뒤바뀐 이름인가.
static bool ir_one_off(proven_u8str_view_t a, proven_u8str_view_t b) {
    if (a.size + 1 < b.size || b.size + 1 < a.size) return false;
    proven_size_t i = 0;
    while (i < a.size && i < b.size && a.ptr[i] == b.ptr[i]) i++;
    if (i == a.size && i == b.size) return false;
    if (a.size != b.size) {
        const proven_u8str_view_t l = a.size > b.size ? a : b, s = a.size > b.size ? b : a;
        return memcmp(l.ptr + i + 1, s.ptr + i, s.size - i) == 0;
    }
    if (memcmp(a.ptr + i + 1, b.ptr + i + 1, a.size - i - 1) == 0) return true;
    return i + 1 < a.size && a.ptr[i] == b.ptr[i + 1] && a.ptr[i + 1] == b.ptr[i] &&
           memcmp(a.ptr + i + 2, b.ptr + i + 2, a.size - i - 2) == 0;
}
static void ir_near(proven_u8str_view_t want, proven_u8str_view_t cand, proven_u8str_view_t *hit, int *nhit) {
    if (!cand.size || !ir_one_off(want, cand)) return;
    for (proven_size_t i = 0; i < cand.size; i++)   // 단형화 · 끌어올린 이름은 저자의 낱말이 아니다
        if (cand.ptr[i] == '#' || cand.ptr[i] == ':') return;
    if (*nhit && proven_u8str_view_eq(*hit, cand)) return;
    *hit = cand; (*nhit)++;
}
// 제안은 보이는 이름(지역 · 입력 · op · 열거 갈래) 가운데 **하나뿐일 때만**. 두 글자 이하 낱말은 거리 1 이 아무 뜻도 없어 제안하지 않는다.
static void ir_undef_emit(ir_ctx_t *c, const char *msg, const low_cst_t *nd) {
    if (c->failed) { c->failed = true; return; }
    const proven_u8str_view_t lex = nd->tok.lex;
    const proven_size_t n0 = c->out->diags.len;
    ir_fail_buf(c, "E-IR-UNDEF", msg, nd->line);
    if (c->out->diags.len == n0) return;
    low_diag_t *d = (low_diag_t *)c->out->diags.data + n0;
    d->col = nd->tok.col;
    if (lex.size < 3 || nd->tok.line != nd->line || nd->qual_mod.size) return;
    proven_u8str_view_t hit = { 0 }; int nhit = 0;
    for (proven_size_t i = 0; i < c->nlocals; i++) ir_near(lex, c->locals[i].name, &hit, &nhit);
    for (proven_size_t i = 0; i < c->out->ndefs; i++) ir_near(lex, c->out->defs[i].name, &hit, &nhit);
    for (proven_size_t i = 0; i < c->nenumv; i++) ir_near(lex, c->enumv[i], &hit, &nhit);
    if (nhit != 1) return;
    proven_size_t at = strlen(d->detail);
    if (at + hit.size + 24 < sizeof d->detail)
        low_bfmt(d->detail + at, sizeof d->detail - at, " — did you mean `{}`?", low_sv((const char *)hit.ptr, (int)hit.size));
    char word[128];
    if (hit.size < sizeof word) {
        memcpy(word, hit.ptr, hit.size); word[hit.size] = '\0';
        low_diag_set_edit(d, LOW_EDIT_GUESS, nd->tok.line, nd->tok.col, nd->tok.line, nd->tok.col + (proven_u32)lex.size, word);
    }
}
bool ir_is_enum_variant(const ir_ctx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < c->nenumv; i++)
        if (proven_u8str_view_eq(c->enumv[i], name)) return true;
    return false;
}
// ★ enum 값의 표현: **변형의 인덱스**(정수). 비용 가시 — 런타임 태그가 없다.
//   지금까지 enum 값은 값 자리에 올 수 없었다(E-IR-UNSUP). 이제 온다.
 proven_i64 ir_variant_index(const ir_ctx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < c->nenumv; i++)
        if (proven_u8str_view_eq(c->enumv[i], name)) return (proven_i64)i;
    return -1;
}
// ★★ W-20261115-0229 D7 (RFC-0080 §8-4) — **제네릭 열거형의 인스턴스는 갈래의 꼬리표를 함께 쓴다.** `pick#u8` 과 `pick#pick#u8` 은 한 틀에서 나와
//   갈래 이름과 차례가 같다. 꼬리표는 갈래 표의 차례(전역)인데, 맨 갈래 이름(`isa c. has` · `case has v`)은 그 이름의 **첫** 자리를 읽는다 —
//   두째 인스턴스가 제 차례를 꼬리표로 쓰면 견줌이 늘 틀린다(재 보니 `isa` 가 거짓). 그래서 인스턴스의 꼬리표는 그 틀의 같은 갈래의 첫 자리다.
static bool ir_tpl_prefix(proven_u8str_view_t owner, proven_u8str_view_t *pre) {
    for (proven_size_t i = 0; i < owner.size; i++) if (owner.ptr[i] == (proven_byte_t)'#') { *pre = (proven_u8str_view_t){ owner.ptr, i }; return true; }
    return false;
}
proven_i64 ir_variant_tag(const ir_ctx_t *c, proven_i64 vi) {
    proven_u8str_view_t pre, p2;
    if (vi < 0 || !ir_tpl_prefix(c->enum_owner[vi], &pre)) return vi;
    for (proven_size_t i = 0; i < (proven_size_t)vi; i++)
        if (proven_u8str_view_eq(c->enumv[i], c->enumv[vi]) && ir_tpl_prefix(c->enum_owner[i], &p2) && proven_u8str_view_eq(p2, pre)) return (proven_i64)i;
    return vi;
}
// 그 타입(열거형 이름 — 인스턴스일 수 있다)의 갈래 — 알맹이의 타입을 읽으려고. 모르면 맨 이름의 첫 자리.
proven_i64 ir_variant_index_ty(const ir_ctx_t *c, proven_u8str_view_t ety, proven_u8str_view_t name) {
    if (ety.size) {
        proven_u8str_view_t b = ety;
        for (proven_size_t i = b.size; i > 0; i--) if (b.ptr[i - 1] == (proven_byte_t)'.') { b = (proven_u8str_view_t){ b.ptr + i, b.size - i }; break; }
        for (proven_size_t i = 0; i < c->nenumv; i++)
            if (proven_u8str_view_eq(c->enumv[i], name) && c->enum_owner[i].size && proven_u8str_view_eq(c->enum_owner[i], b)) return (proven_i64)i;
    }
    return ir_variant_index(c, name);
}
proven_size_t ir_err_intern(ir_ctx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < c->out->nerrs; i++)
        if (proven_u8str_view_eq(c->out->errs[i], name)) return i;
    if (ir_room_errs(c->out)) { c->out->errs[c->out->nerrs] = name; return c->out->nerrs++; }
    ir_fail(c, "E-IR-LIMIT", "out of memory for the error-name table", 0);   // ★ W-20261209-2214 — 전엔 64 개를 넘으면 0(다른 이름)을 **조용히** 돌려줬다
    return 0;
}
 proven_size_t ir_struct_find(const low_ir_t *ir, proven_u8str_view_t name, bool *found) {
    for (proven_size_t i = 0; i < ir->nstructs; i++)
        if (proven_u8str_view_eq(ir->structs[i].name, name)) { *found = true; return i; }
    *found = false; return 0;
}
// ★★★ **필드 표지인가** — 타입 낱말과 표지를 가르는 유일한 경계다.
static bool ir_field_marker(proven_u8str_view_t w) {
    return veq(w, "big") || veq(w, "little") || veq(w, "rw") || veq(w, "ro") || veq(w, "wo");
}

// ★★★ **매개변수를 받는 타입의 머리인가** (2026-07-20).
//
//   ☞ **전엔 필드 타입이 낱말 하나였다.** `xs slice u64 .` 를 쓰면 `slice` 가 타입이 되고
//     `u64` 가 **모르는 표지**가 되어 `E-FIELD-MARK` 로 죽었다. 그래서 구조체가
//     슬라이스·option·배열을 **하나도** 담지 못했다.
//   ★ 원인을 오래 `mut` 이라 적어 뒀는데(RFC-0070 §5.2) **틀렸다**: 불변 `slice u64` 도
//     똑같이 죽었다. 막던 것은 `mut` 이 아니라 **"타입은 낱말 하나"** 라는 문법이었다.
//   ⇒ 머리를 알아보고 **표지가 나올 때까지** 낱말을 타입으로 먹는다.
//
//   ★★★ 런타임은 **이미 할 수 있었다**: VM 의 레코드는 필드를 `vmv_t` 로,
//     C 백엔드는 `lowv` 로 든다 — 둘 다 태그 값이라 슬라이스가 들어간다.
//     막고 있던 것은 **앞단 문법뿐**이었다.
static bool ir_field_tyhead(proven_u8str_view_t w) {
    // ★ `owned` 도 타입 머리다(2026-07-23) — 그래야 `a owned h .` 이 **두 낱말 타입**으로
    //   읽히고 아핀 필드가 표현된다. 전엔 없어서 `owned` 가 타입, `h` 가 모르는 표식이 돼
    //   E-FIELD-MARK 로 죽었다 ⇒ 필드 단위 부분 이동이 **문법에서** 도달불가였다.
    return veq(w, "slice") || veq(w, "mut") || veq(w, "option") || veq(w, "array") ||
           veq(w, "ref") || veq(w, "mut_ref") || veq(w, "result") || veq(w, "owned");
}

// 타입이 차지하는 낱말 수를 센다(첫 낱말은 kids[1]). 표지 앞에서 멈춘다.
// ★★ RFC-0150 §8-12 — 칸의 타입이 꼭 `option (owned <sname>)` 인가(괄호 없이 적어도 같다). 검사층의 순환 검사가 받는 꼴과 같다.
static void ir_bx_atoms(const low_cst_t *n, proven_u8str_view_t *w, proven_size_t *nw) {
    if (!n || *nw > 3) return;
    if (n->kind == LOW_CST_ATOM) { if (*nw < 4) w[*nw] = n->tok.lex; (*nw)++; return; }
    for (proven_size_t i = 0; i < n->nkids; i++) ir_bx_atoms(n->kids[i], w, nw);
}
bool ir_field_boxself(const low_cst_t *fld, proven_u8str_view_t sname) {
    if (!fld || fld->nkids < 3) return false;
    proven_u8str_view_t w[4]; proven_size_t nw = 0;
    for (proven_size_t i = 1; i < fld->nkids; i++) {
        const low_cst_t *k = fld->kids[i];
        if (i > 1 && k->kind == LOW_CST_ATOM && ir_field_marker(k->tok.lex)) break;   // 뒤의 표지(`big` …)는 타입이 아니다
        ir_bx_atoms(k, w, &nw);
    }
    return nw == 3 && veq(w[0], "option") && veq(w[1], "owned") && proven_u8str_view_eq(w[2], sname);
}
 proven_size_t ir_field_tywords(const low_cst_t *fld) {
    if (fld->nkids < 2 || !is_atom(fld->kids[1])) return 0;
    if (!ir_field_tyhead(fld->kids[1]->tok.lex)) return 1;      // 평범한 한 낱말 타입
    // ★ RFC-0155 §8-3 — 배열 안의 배열 칸 `g array 2 array 3 u8 .`(안쪽 꼴 `array (array u8 3) 2`): 괄호 마디까지 타입이다
    if (veq(fld->kids[1]->tok.lex, "array") && fld->nkids >= 4 && fld->kids[2]->kind == LOW_CST_GROUP && is_atom(fld->kids[3])) return 3;
    proven_size_t n = 1;
    while (1 + n < fld->nkids && is_atom(fld->kids[1 + n]) &&
           !ir_field_marker(fld->kids[1 + n]->tok.lex)) n++;
    return n;
}

 proven_u8 ir_field_size(proven_u8str_view_t w) {
    // ★★★★ **bool 은 메모리에 설 자리가 없었다** (RFC-0092, 2026-08-10).
    //   이 표에 `bool` 이 없어서 0 을 돌려줬다 — 그런데 **선언 검사기는 이 표를 안 본다.**
    //   그래서 `struct rec . a bool . b u8 .` 은 **초록**이었고, 그 struct 의 `size_of` 와
    //   `view` 는 **E-IR-UNDEF** 였다: **선언은 받아 주고 쓰려 하면 없는** 타입이었다.
    //   ⇒ **1 바이트**로 못박는다(값은 0/1 만 유효 · 정렬 1). 소유자 판단이 맞았다.
    //   ☞ 따라오는 결론 하나: bool 은 `plain` 이 **아니다**(254 개 비트 패턴이 무효) —
    //     바이트를 bool 로 퍼닝하는 것은 막아야 하고, 반대 방향은 안전하다.
    if (veq(w, "bool")) return 1;
    if (veq(w, "u8") || veq(w, "i8")) return 1;
    if (veq(w, "u16") || veq(w, "i16")) return 2;
    if (veq(w, "u32") || veq(w, "i32") || veq(w, "f32")) return 4;
    if (veq(w, "usize") || veq(w, "idiff")) return (proven_u8)(low_ir_target()->addr_bits / 8);   // RFC-0149 L5
    if (veq(w, "u64") || veq(w, "i64") || veq(w, "f64")) return 8;
    if (veq(w, "u128") || veq(w, "i128")) return 16;   // ★ RFC-0151 §9.4.1 — C 컴파일러의 `__int128` 과 같다(크기 16 · 정렬 16)
    return 0;
}
 bool ir_is_float_ty(proven_u8str_view_t w) { return veq(w, "f32") || veq(w, "f64"); }
// ★ 명세에 있으나 처리기가 **아직 못 하는** 낱말들. 정본 §4.7 이 이 자리를 규범한다:
//   *"없는 것처럼 다루지 아니한다 — 못 하는 것은 처리기 쪽이라고 말하여야 한다."*
//   이것들을 "없는 이름" 이라 하면 사용자는 **없는 오타를 찾으러 간다.**
bool ir_is_postmvp_word(proven_u8str_view_t w) {
    return veq(w, "await") || veq(w, "defer") || veq(w, "map_error") ||
           veq(w, "spawn_task") || veq(w, "channel") || veq(w, "select");
}
// IEEE bits (4/8 bytes) ⇄ double — f32 fields/lanes round-trip through the native float
// ★ 2026-11-14 (BTS float_ops `copy` · 정본 §8.7 «비트는 그대로») — `f32` 는 속에서 `f64` 로 든다. 기계의 float ↔ double 변환은
//   신호 NaN 을 조용한 NaN 으로 바꾸므로(x86 cvtss2sd), NaN 은 비트로 옮긴다: f32 가수 23 비트 ↔ f64 가수의 위 23 비트(29 비트 밀기).
//   그래서 `bit_cast u32 bit_cast f32 x` 가 모든 NaN 에서 x 다. NaN 이 아닌 값은 전과 같다(두 변환이 정확하다).
double ir_bits_to_f(proven_u64 bits, proven_u8 size) {
    if (size == 4) {
        proven_u32 b = (proven_u32)bits;
        if ((b & 0x7f800000u) == 0x7f800000u && (b & 0x007fffffu)) {
            proven_u64 w = ((proven_u64)(b >> 31) << 63) | (0x7ffull << 52) | ((proven_u64)(b & 0x007fffffu) << 29);
            double d; memcpy(&d, &w, 8); return d;
        }
        float f; memcpy(&f, &b, 4); return (double)f;
    }
    double d; memcpy(&d, &bits, 8); return d;
}
proven_u64 ir_f_to_bits(double d, proven_u8 size) {
    if (size == 4) {
        if (d != d) {
            proven_u64 w; memcpy(&w, &d, 8);
            proven_u32 m = (proven_u32)((w >> 29) & 0x007fffffu);
            return ((proven_u32)(w >> 63) << 31) | 0x7f800000u | (m ? m : 0x00400000u);
        }
        float f = (float)d; proven_u32 b; memcpy(&b, &f, 4); return b;
    }
    proven_u64 bits; memcpy(&bits, &d, 8); return bits;
}
// layout: packed = cumulative offsets; native = each field aligned to its size,
// total padded to the max alignment (RFC-0050 §6.6.1 — padding is visible policy).
// `align n` (RFC-0051 §5.1) is an alignment CONTRACT: it raises the struct's
// alignment (and hence the trailing pad) and is checked at every view boundary.
static proven_size_t ir_cfields_rec(const low_ir_t *ir, proven_size_t si, proven_u16 base, low_ir_cfield_t *out, proven_size_t n,
                                    proven_size_t cap, int depth) {
    if (depth > 16 || si >= ir->nstructs) return n;
    const low_ir_struct_t *s = &ir->structs[si];
    for (proven_size_t i = 0; i < s->nf; i++) {
        proven_u16 at = (proven_u16)(base + s->f[i].off);
        if (proven_u8str_view_eq(s->f[i].cname, proven_u8str_view_from_cstr("bool"))) {
            if (n < cap) out[n++] = (low_ir_cfield_t){ .off = at, .size = 1, .isbool = true };
            continue;
        }
        if (s->f[i].ename.size) {
            if (n < cap) out[n++] = (low_ir_cfield_t){ .off = at, .size = s->f[i].size, .be = s->f[i].be, .elo = s->f[i].elo, .ehi = s->f[i].ehi };
            continue;
        }
        bool f; proven_size_t ni = ir_struct_find(ir, s->f[i].cname, &f);
        if (f && ni != si && !s->f[i].arrn) n = ir_cfields_rec(ir, ni, at, out, n, cap, depth + 1);
    }
    return n;
}
proven_size_t low_ir_struct_cfields(const low_ir_t *ir, proven_size_t si, low_ir_cfield_t *out, proven_size_t cap) {
    return ir_cfields_rec(ir, si, 0, out, 0, cap, 0);
}
bool low_ir_cfield_ok(const low_ir_t *ir, const low_ir_cfield_t *cf, const unsigned char *p) {
    p += cf->off;
    if (cf->isbool) return p[0] <= 1;
    proven_u64 x = 0;
    if (cf->be) for (proven_u8 k = 0; k < cf->size; k++) x = (x << 8) | p[k];
    else        for (proven_u8 k = cf->size; k-- > 0; ) x = (x << 8) | p[k];
    for (proven_u16 q = cf->elo; q < cf->ehi; q++) if ((proven_u64)ir->enum_tab_num[q] == x) return true;
    return false;
}
bool low_ir_param_bools_ok(const low_ir_t *ir, const low_ir_def_t *d, proven_size_t q, const unsigned char *p, proven_size_t n) {
    if ((d->param_boolel >> q) & 1u) { for (proven_size_t k = 0; k < n; k++) if (p[k] > 1) return false; return true; }
    proven_size_t si;
    if ((d->param_struct >> q) & 1u) si = d->param_sidx[q];
    else if (((d->param_slice >> q) & 1u) && d->param_selem[q]) si = (proven_size_t)d->param_selem[q] - 1;
    else return true;
    low_ir_cfield_t cf[64]; const proven_size_t nc = low_ir_struct_cfields(ir, si, cf, 64);
    const proven_size_t total = ir->structs[si].total;
    if (!total) return true;
    for (proven_size_t at = 0; at + total <= n; at += total) {
        for (proven_size_t k = 0; k < nc; k++) if (cf[k].isbool && p[at + cf[k].off] > 1) return false;
        if ((d->param_struct >> q) & 1u) break;   // 값 하나 — 뒤의 남는 바이트는 보지 않는다
    }
    return true;
}
bool low_ir_struct_has_enumlayout(const low_ir_t *ir, proven_size_t si) {
    low_ir_cfield_t cf[64]; proven_size_t n = low_ir_struct_cfields(ir, si, cf, 64);
    for (proven_size_t q = 0; q < n; q++) if (!cf[q].isbool) return true;
    return false;
}
 void ir_struct_layout(const low_ir_t *ir, low_ir_struct_t *s) {
    proven_u16 off = 0, maxal = 1;
    s->viewable = s->nf > 0;
    for (proven_size_t i = 0; i < s->nf; i++) {
        // ★ RFC-0132 T2b-3d ⓓ (소유자 «C 와 같은 인라인 배치») — 배열 칸은 바이트 안에 그대로 놓인다(`uint8_t body[16]`):
        //   크기 = 원소 수 × 원소 폭, 정렬 = 원소 폭. 레코드에서는 여전히 보는 슬라이스(태그 한 칸)이고 바이트는 레코드 버퍼에
        //   있다 — 이 오프셋을 읽는 것은 view·encode·C 헤더뿐이다(빠른 경로는 배열 칸 구조체를 받지 않는다).
        if (s->f[i].arrn) {
            proven_u32 asz = s->f[i].arrn * s->f[i].arresz, aal = s->f[i].arresz ? s->f[i].arresz : 1;
            if (!s->packed) {
                if (off % aal) off = (proven_u16)(off + aal - off % aal);
                if (aal > maxal) maxal = (proven_u16)aal;
            }
            s->f[i].off = off;
            if ((proven_u32)off + asz > 0xffffu) { s->viewable = false; return; }
            off = (proven_u16)(off + asz);
            continue;
        }
        proven_u16 sz = s->f[i].size;   // ★ W-20261210-0931 — u8 이면 255 B 넘는 안쪽 구조체 칸이 잘렸다
        // ★ 2026-11-01 (W-20261101-1150) — 크기 0 칸(컨테이너가 든 액터 `al a .` — 바이트가 아니라 그 액터 하나를 가리킨다)에서
        //   멈추면 뒤 칸의 오프셋이 전부 0 이다(`vec` 의 `n` · `tail` 이 한 자리). 아래 `boxed` 와 같은 병이다: `viewable` 만 끄고
        //   자리는 끝까지 센다 — 그 칸은 바이트를 안 차지한다. 뷰 · encode · `size_of` 는 `viewable` 로 막혀 이 수를 안 읽는다.
        if (!sz) { s->viewable = false; if (s->is_shadow) return; s->f[i].off = off; continue; }
        // ★★★ 태그 값 필드는 **바이트 레이아웃이 없다** — 크기가 8 이라 스칼라처럼 보이지만
        //   아니다. 표식을 안 봤다면 `view` 가 슬라이스 필드를 가진 구조체를 **받아 버린다**
        //   (2026-07-20 실측: 실제로 받았다 — 크기로만 판단하고 있었다).
        // ★★★★★ **여기서 통째로 나가면 뒤 필드의 오프셋이 전부 0 이 된다** (RFC-0106 단계 2).
        //   `boxed` 는 *"이 필드는 바이트로 **볼** 수 없다"* 는 뜻이지 *"이 struct 에 자리가
        //   없다"* 가 아니다. 그런데 여기서 `return` 하는 바람에 그 뒤 필드가 **오프셋 0**
        //   을 갖고, 빠른 경로가 네 개의 스칼라를 **같은 자리에** 쓰고 있었다
        //   (실측: `lw_st_f(ar[0] + 0, …)` 가 네 번 — 차등 스윕이 13 건으로 잡았다).
        //   ⇒ `viewable` 만 끄고 **자리는 끝까지 센다.** 뷰·encode 는 `viewable` 로 막히므로
        //     이 오프셋을 안 읽는다 — 읽는 것은 빠른 프레임뿐이다.
        //   ☞ *"못 본다" 와 "없다" 는 다른 말이고, 한 줄이 그 둘을 섞고 있었다.*
        if (s->f[i].boxed || s->f[i].nolay) s->viewable = false;
        // ★ 중첩 구조체 필드의 **정렬은 안쪽 구조체의 정렬**이다 — 그 **크기**가 아니다.
        //   (3바이트 구조체를 3으로 정렬하려 들면 아무것도 맞지 않는다.)
        proven_u16 al = sz;
        if (s->is_shadow && (s->f[i].slmeta || s->f[i].bxself)) al = (proven_u16)low_ptr_slot_align();   // ★ RFC-0135 D13 — (포인터, 길이): 포인터 정렬(RFC-0137 P3)
        if (s->f[i].sidx >= 0 && ir && (proven_size_t)s->f[i].sidx < ir->nstructs)
            al = ir->structs[s->f[i].sidx].align ? ir->structs[s->f[i].sidx].align : 1;
        if (!s->packed) {
            if (al && off % al) off = (proven_u16)(off + al - off % al);
            if (al > maxal) maxal = al;
        }
        s->f[i].off = off;
        if ((proven_u32)off + sz > 0xffffu) { s->viewable = false; return; }   // ★ W-20261210-0931 — 배치는 65535 B 까지(off · total 이 u16). 감지 않는다
        off = (proven_u16)(off + sz);
    }
    if (s->align > maxal) maxal = s->align;         // declared contract wins
    if (s->packed) maxal = s->align ? s->align : 1; // packed: only the declaration aligns
    if (maxal > 1 && off % maxal) off = (proven_u16)(off + maxal - off % maxal);
    s->total = off;
    s->align = maxal;   // effective alignment (natural, or raised by `align n`)
}

 proven_size_t ir_field_intern(ir_ctx_t *c, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < c->out->nfields; i++)
        if (proven_u8str_view_eq(c->out->fields[i], name)) return i;
    if (ir_room_fields(c->out)) { c->out->fields[c->out->nfields] = name; return c->out->nfields++; }
    ir_fail(c, "E-IR-LIMIT", "out of memory for the field-name table", 0);   // ★ W-20261209-2214 — 전엔 64 개를 넘으면 0 번 필드를 **조용히** 읽었다
    return 0;
}

// integer literal → value (dec/hex/bin, '_' separators; floats are unsupported here)
// ★ RFC-0151 — 정수 리터럴을 128 비트 2 의 보수(아래 · 위 64 비트)로 읽는다. 돌려주는 값: -1 정수가 아니다 · 0 `u64` · `i64` 안에 든다 ·
//   1 64 비트를 넘는다. 128 비트 정수가 없는 처리기에서는 -1(넓은 수를 안 다룬다).
int ir_int_lit128(proven_u8str_view_t v, proven_u64 *lo, proven_u64 *hi) {
#if defined(__SIZEOF_INT128__)
    proven_size_t i = 0; unsigned __int128 val = 0; proven_u64 base = 10; bool neg = false;
    if (i < v.size && (v.ptr[i] == '-' || v.ptr[i] == '+')) { neg = v.ptr[i] == '-'; i++; if (i >= v.size) return -1; }
    if (i + 1 < v.size && v.ptr[i] == '0' && (v.ptr[i + 1] == 'x' || v.ptr[i + 1] == 'X')) { base = 16; i += 2; }
    else if (i + 1 < v.size && v.ptr[i] == '0' && (v.ptr[i + 1] == 'b' || v.ptr[i + 1] == 'B')) { base = 2; i += 2; }
    for (; i < v.size; i++) {
        char ch = (char)v.ptr[i];
        if (ch == '_') continue;
        proven_u64 d;
        if (ch >= '0' && ch <= '9') d = (proven_u64)(ch - '0');
        else if (base == 16 && ch >= 'a' && ch <= 'f') d = (proven_u64)(ch - 'a' + 10);
        else if (base == 16 && ch >= 'A' && ch <= 'F') d = (proven_u64)(ch - 'A' + 10);
        else return -1;
        if (d >= base) return -1;
        val = val * base + d;
    }
    const int wide = (val >> 64) != 0 || (neg && val > ((unsigned __int128)1 << 63));
    if (neg) val = (unsigned __int128)0 - val;
    *lo = (proven_u64)val; *hi = (proven_u64)(val >> 64);
    return wide;
#else
    (void)v; (void)lo; (void)hi; return -1;
#endif
}
 bool ir_int_lit(proven_u8str_view_t v, proven_i64 *out) {
    proven_size_t i = 0; proven_u64 val = 0, base = 10; bool neg = false;
    // ★ **부호 있는 정수 리터럴** — 렉서는 `-5` 를 한 NUMBER 토큰으로 낸다. 이 부호를 안 봐서
    //   `-5` 가 정수로 안 읽히고 **float(FCONST)로 하강**됐다 → 부호형 슬라이스 원소 저장이
    //   VM(0 을 씀)≠native(panic: value)로 발산했다(음수 정수 상수만; 런타임값·양수·float 은 정상).
    //   `-1.5` 같은 float 은 `.` 에서 false 나 그대로 float 경로로 간다.
    if (i < v.size && (v.ptr[i] == '-' || v.ptr[i] == '+')) {
        neg = (v.ptr[i] == '-'); i++;
        if (i >= v.size) return false;                 // 부호 뒤에 숫자가 없으면 정수 아님
    }
    if (i + 1 < v.size && v.ptr[i] == '0' && (v.ptr[i + 1] == 'x' || v.ptr[i + 1] == 'X')) { base = 16; i += 2; }
    else if (i + 1 < v.size && v.ptr[i] == '0' && (v.ptr[i + 1] == 'b' || v.ptr[i + 1] == 'B')) { base = 2; i += 2; }
    for (; i < v.size; i++) {
        char ch = (char)v.ptr[i];
        if (ch == '_') continue;
        proven_u64 d;
        if (ch >= '0' && ch <= '9') d = (proven_u64)(ch - '0');
        else if (base == 16 && ch >= 'a' && ch <= 'f') d = (proven_u64)(ch - 'a' + 10);
        else if (base == 16 && ch >= 'A' && ch <= 'F') d = (proven_u64)(ch - 'A' + 10);
        else return false;
        if (d >= base) return false;
        val = val * base + d;
    }
    // ★ 2026-11-26 (W-20261126-1117) — 2^63 을 부호 있는 수로 바꾼 뒤 뒤집으면 정의되지 않은 동작이다(UBSan). −(v−1)−1 로 같은 값을 낸다.
    *out = neg ? (val ? -(proven_i64)(val - 1) - 1 : 0) : (proven_i64)val;
    return true;
}

// ── expression lowering ───────────────────────────────────────────────────────
// A flat operand run is bracketed by arity (Γ), exactly like the evaluator: the
// first operand names an op → it consumes `arity` values recursively; extras are
// a strict-arity error. A bare name that is a local loads it (locals shadow ops).

// ★★★ 값의 **머리 이름**을 모양과 무관하게 읽는다.
//
//   평평한 `error delta` 든, 괄호 친 `(error delta)` 든 **머리는 `error` 다.** 그런데 IR 이
//   `kids[1]` 이 **ATOM 인지**만 보고 판별하고 있었다 — 즉 **모양을 외웠다.** arity 단일화가
//   나무를 세우자 `return (error delta)` 를 **정상 반환으로 착각**했고, errors 절의 완전성
//   검사(a=9)를 **오류 경로에 잘못 걸었다.** 해시 오라클이 즉시 잡았다.
//   ★ 이것이 883곳의 raw kids[] 접근이 품고 있는 위험의 두 번째 실물이다.
 bool ir_head_named(const low_cst_t *nd, const char *s2) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) return veq(nd->tok.lex, s2);
    if (nd->kind == LOW_CST_GROUP && nd->nkids == 1) return ir_head_named(nd->kids[0], s2);
    if (nd->kind == LOW_CST_FORM && nd->nkids && nd->kids[0]->kind == LOW_CST_ATOM)
        return veq(nd->kids[0]->tok.lex, s2);
    return false;
}

 void ir_run_ex(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n, bool allow_infix);
 void ir_run(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n);
 void ir_node(ir_ctx_t *c, const low_cst_t *nd);
 void ir_island_climb(ir_ctx_t *c, low_cst_t *const *k, proven_size_t n, proven_size_t *pos, int minp);

// ★★★ **MMIO 권한 — plain `field`/`set (field …)`/붙임점 경로**(RFC-0042 D3, 건전성 구멍 메움).
//   `read_volatile`/`write_volatile` 와 **같은 IR 옵**(IRW_FIELD/IRW_FSTORE)으로 같은 레지스터에
//   닿는 zero-copy 뷰 접근은 권한 검사를 하나도 안 받고 있었다. 여기서 그 구멍을 막는다 —
//   단, **이름이 아니라 타입으로** 판정한다: `base` 가 **mmio 로 표시된 struct** 를 뷰하는 지역일
//   때만 검사한다. 그래야 다른(비-mmio) struct 의 동명 필드가 오탐되지 않는다.
//   base 의 타입을 여기서 소리 있게 못 알아내면(예: 복합식) **거절하지 않는다**(보수적).
 void ir_mmio_plain_check(ir_ctx_t *c, proven_u8str_view_t base, proven_u32 line) {
    bool lf; proven_size_t ls = ir_local_find(c, base, &lf);
    if (!lf) return;                                  // 지역이 아니면 판정 못 함 — 보수적
    proven_u8str_view_t tn = c->locals[ls].tyname;
    if (!tn.size) return;
    bool sf; proven_size_t si = ir_struct_find(c->out, tn, &sf);
    if (!sf) return;
    const low_ir_struct_t *st = &c->out->structs[si];
    if (!st->is_mmio) return;                          // ★ **mmio 뷰일 때만** 검사한다(타입 기반)
    // ★★★★★ **장치 칸은 보통 칸처럼 만지지 아니한다** (결함 노트 #68 · RFC-0115 §8-7, 2026-09-17).
    //
    //   이 함수를 부르는 자리는 **전부 보통 접근**이다 — `field g idr` · `set (field g moder) 2` ·
    //   붙은 이름. `read_volatile`/`write_volatile` 은 저 위에서 따로 내려가고 여기 오지 않는다.
    //   ☞ 그러니 여기 닿았다는 것 자체가 «장치 레지스터를 보통 칸으로 만졌다» 는 뜻이다.
    //   ★ 왜 거절인가: 보통 칸 접근은 처리기가 **합치거나 지워도 되는** 연산이다(같은 칸을 두 번
    //     읽으면 한 번으로, 읽지 않는 쓰기는 없애도 된다). 장치에서는 그 접근 **자체가 일**이라
    //     지워지면 하드웨어가 틀린 일을 한다. 앞서 이 자리는 `ro`/`wo` 만 보고 있었으므로
    //     **«쓸 수 있는 칸을 보통으로 쓰는 것»** 은 조용히 통과했다 — 가장 흔한 모양이 그것이다.
    ir_fail(c, "E-MMIO-PLAIN",
            "this is a DEVICE register, and this reads/writes it like ordinary memory. An ordinary "
            "access is one the translator may merge or delete (two reads of the same field become "
            "one; a store nothing reads goes away) — for a device the access ITSELF is the work, so "
            "deleting it makes the hardware do the wrong thing. Write `read_volatile <block> <reg>` "
            "or `write_volatile <block> <reg> <value>`, which say exactly once, in the written order "
            "(RFC-0042 D1). The `ro`/`wo` permission is checked there too", line);
}

// `s.f.g` — one glued qualified IDENT; when the first segment is a local, the
// remaining segments are field selections (rev.e §2.8). Returns false if the
// name has no dot or its head is not a local (caller falls through).
bool ir_glued_local(ir_ctx_t *c, proven_u8str_view_t v, proven_u32 line) {
    proven_size_t dot = 0;
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == '.') { dot = i; break; }
    if (!dot || dot + 1 >= v.size) return false;
    proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
    bool f; proven_size_t slot = ir_local_find(c, head, &f);
    if (!f) return false;
    // ★★★★★ **붙은 점 필드 접근은 폐지됐다** (2026-08-25 · 소유자 결정).
    //   `p.x` → `(field p x)`. 같은 뜻을 적는 길이 둘이면 읽는 사람이 둘 다 알아야 한다.
    //   ☞ **여기가 유일하게 정확한 자리다**: 첫 마디가 **지역/파라미터로 풀렸을 때만**
    //     필드 접근이다. 모듈 한정(`allocs.byte_allocator`) · 변형 이름(`too.short`) ·
    //     선언 이름(`fn pt.twice`)은 여기 오지 않는다 — 그것들은 지역이 아니다.
    //   ★ 글자만 보고 고치려다 세 번 물렸다(문자열 안의 파일 이름 · `use X .` · 변형 이름).
    //     **누가 그것을 아는가**를 물었어야 했고, 답은 이름 해소였다.
    // ★★ **이전 훑기 모드**(`LOWENT_LIST_GLUED=1`) — 멈추지 않고 **자리를 다 적는다**.
    //   진단은 첫 하나만 실리므로(ir_fail 이 c->failed 를 세운다) 자동 이전이 한 파일에서
    //   한 자리씩만 볼 수 있었다. 같은 **판정 지점**을 쓰되 흐름을 안 끊는다 —
    //   그래야 *"글자로 추측하지 않는다"* 를 지키면서 한 바퀴에 다 옮길 수 있다.
    if (getenv("LOWENT_LIST_GLUED")) {
        char nb2[160]; proven_size_t n2 = low_bcopy(nb2, sizeof nb2, v.ptr, v.size);
        char sp2[160]; proven_size_t s2 = low_bcopy(sp2, sizeof sp2, nb2, n2);
        for (proven_size_t z = 0; z < s2; z++) if (sp2[z] == '.') sp2[z] = ' ';
        low_fpf(low_stderr(), "GLUED\t{}\t{}\t(field {})\n", PROVEN_ARG((unsigned)((unsigned)line)), proven_arg_cstr(nb2), proven_arg_cstr(sp2));
    } else if (!c->allow_glued_field) {
        {   // ★ 진단이 **그 이름을 그대로 보여 준다** — 한 줄에 붙은 점이 여럿일 때
            //   *"어느 것인가"* 를 사람이 다시 찾지 않아도 되도록.
            char nb[160]; proven_size_t nn = low_bcopy(nb, sizeof nb, v.ptr, v.size);
            char spaced[160]; proven_size_t sn = low_bcopy(spaced, sizeof spaced, nb, nn);
            for (proven_size_t z = 0; z < sn; z++) if (spaced[z] == '.') spaced[z] = ' ';
            char msg[512];
            low_bfmt(msg, sizeof msg,
                     "glued-dot field access is gone — write `(field {})` instead of `{}`. "
                     "One meaning gets one spelling: the dot still means module qualification, "
                     "a variant name and a type-associated declaration, so a fourth meaning made "
                     "the same letters mean four things. `field` chains: `(field o i z)`",
                     proven_arg_cstr(spaced), proven_arg_cstr(nb));
            ir_fail_buf(c, "E-FIELD-GLUED", msg, line);
            return true;
        }
        ir_fail(c, "E-FIELD-GLUED",
                "glued-dot field access is gone — write `(field <value> <name>…)` instead. "
                "One meaning gets one spelling: the dot still means module qualification "
                "(`mod.name`), a variant name (`err.too_short`) and a type-associated op "
                "declaration (`fn pt.twice`), so keeping a fourth meaning made the same "
                "letters mean four things. `field` also chains: `(field o i z)`",
                line);
        return true;
    }
    // ★ mmio 뷰의 첫 마디(레지스터)를 **읽는** 것이면 wo 권한을 검사한다(타입 기반, RFC-0042 D3).
    {
        proven_size_t fe = dot + 1;
        while (fe < v.size && v.ptr[fe] != '.') fe++;
        proven_u8str_view_t seg0 = { .ptr = v.ptr + dot + 1, .size = fe - (dot + 1) };
        proven_i64 dummy;
        if (seg0.size && !ir_int_lit(seg0, &dummy))
            ir_mmio_plain_check(c, head, line);
        if (c->failed) return true;
    }
    ir_emit(c, IRW_LOAD, (proven_i64)slot);
    proven_size_t s = dot + 1;
    for (proven_size_t i = s; i <= v.size; i++) {
        if (i == v.size || v.ptr[i] == '.') {
            proven_u8str_view_t seg = { .ptr = v.ptr + s, .size = i - s };
            if (!seg.size) { ir_fail(c, "E-IR-UNSUP", "empty segment in glued access", line); return true; }
            // ★ 숫자로만 된 마디 = **인덱스**. 그 밖 = **필드**. 하나의 문법, 두 접근.
            proven_i64 idx;
            if (ir_int_lit(seg, &idx)) {
                ir_emit(c, IRW_CONST, idx);
                ir_emit(c, IRW_INDEX, 0);
            } else {
                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, seg));
            }
            s = i + 1;
        }
    }
    return true;
}

// ★★★ **붙임점을 `set` 의 place 로도 쓴다** (2026-07-20 — 사용자 요청).
//
//   ☞ `p.x` 는 **읽기에서는** 되는데(`ir_glued_local`) **`set` 의 place 로는 안 됐다**:
//     `set p.x 5 .` → `E-IR-UNDEF: set of an undeclared name` — set 이 그 원자를 **통째로
//     이름 하나**로 찾았기 때문이다. `set (field p x) 5 .` 로는 됐다.
//   ★★★ 즉 **같은 표기가 읽기와 쓰기에서 다르게 취급됐다.** RFC-0049 가 중위 `to`/`in` 을
//     지우면서 *"접근은 붙임점으로 일원화한다"* 고 했는데, 그 일원화가 **절반만** 서 있었다 —
//     `some`/`none` 이 소비만 있고 생산이 없던 것과 **같은 모양의 구멍**이다.
//
//   ⇒ 읽기와 같은 방식으로 마디를 가르되, **마지막 마디만 저장으로** 바꾼다:
//     컨테이너까지를 스택에 올리고(중간 마디는 읽기), 마지막이 숫자면 인덱스를 밀어
//     `ISTORE`, 이름이면 `FSTORE` 다. 중간 마디가 여럿이어도 된다(`a.b.c`).
//
//   반환: 처리했으면 true. `*is_index` 와 `*fid`(FSTORE 용 필드 id)를 채운다.
 bool ir_glued_place(ir_ctx_t *c, proven_u8str_view_t v, proven_u32 line,
                           bool *is_index, proven_i64 *fid) {
    proven_size_t dot = 0;
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == '.') { dot = i; break; }
    if (!dot || dot + 1 >= v.size) return false;
    proven_u8str_view_t head = { .ptr = v.ptr, .size = dot };
    bool f; proven_size_t slot = ir_local_find(c, head, &f);
    if (!f) return false;
    // 마지막 마디의 시작 자리를 먼저 찾는다 — 그 앞까지는 **읽기**다.
    proven_size_t last_s = dot + 1;
    for (proven_size_t i = dot + 1; i < v.size; i++) if (v.ptr[i] == '.') last_s = i + 1;
    if (last_s >= v.size) { ir_fail(c, "E-IR-UNSUP", "empty segment in glued access", line); return true; }
    // ★ mmio 뷰의 첫 마디(레지스터)를 검사한다(타입 기반, RFC-0042 D3): 첫 마디가 곧 마지막
    //   마디면 그 레지스터에 **쓰는** 것(ro 금지); 그 앞이면 중간 **읽기**(wo 금지)다.
    {
        proven_size_t fe = dot + 1;
        while (fe < v.size && v.ptr[fe] != '.') fe++;
        proven_u8str_view_t seg0 = { .ptr = v.ptr + dot + 1, .size = fe - (dot + 1) };
        proven_i64 dummy;
        if (seg0.size && !ir_int_lit(seg0, &dummy))
            ir_mmio_plain_check(c, head, line);
        if (c->failed) return true;
    }
    ir_emit(c, IRW_LOAD, (proven_i64)slot);
    proven_size_t s = dot + 1;
    for (proven_size_t i = s; i < last_s; i++) {          // 중간 마디 = 읽기
        if (v.ptr[i] == '.') {
            proven_u8str_view_t seg = { .ptr = v.ptr + s, .size = i - s };
            if (!seg.size) { ir_fail(c, "E-IR-UNSUP", "empty segment in glued access", line); return true; }
            proven_i64 idx;
            if (ir_int_lit(seg, &idx)) { ir_emit(c, IRW_CONST, idx); ir_emit(c, IRW_INDEX, 0); }
            else ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, seg));
            s = i + 1;
        }
    }
    proven_u8str_view_t last = { .ptr = v.ptr + last_s, .size = v.size - last_s };
    proven_i64 idx;
    if (ir_int_lit(last, &idx)) {          // 숫자 마디 = 인덱스 쓰기
        ir_emit(c, IRW_CONST, idx);        // ISTORE 는 (슬라이스, 인덱스, 값) 을 먹는다
        *is_index = true; *fid = 0;
    } else {
        *is_index = false; *fid = (proven_i64)ir_field_intern(c, last);
    }
    return true;
}

// ★★★ **타입의 lane 자리에 오는 comptime 식을 접는다** (RFC-0021 — 값 comptime 접기).
//   `vec u32 4`(리터럴)·`vec u32 scalable`(target 폭) 위에, `vec u32 (native_lanes u32)` 처럼 **식**을
//   쓸 수 있게 한다. 접기는 **컴파일 시**에 끝나므로 뒷단은 정수 하나만 본다 ⇒ VM·C 가 같은 값 ⇒ 오라클 안전.
//   ★ 이것이 서면 `scalable` 은 특수 문법이 아니라 **이 식의 한 경우**가 된다(개념 통합).
 proven_i64 ir_native_lanes_of(proven_u8 esz) {
    proven_u8 sb = low_ir_target()->simd_bytes;
    proven_i64 n = (esz && sb) ? (proven_i64)(sb / esz) : 1;
    if (n < 1) n = 1;
    if (n > 16) n = 16;   // 도구가 실제로 만들 수 있는 폭까지만
    return n;
}
 bool ir_fold_lane_expr(const ir_ctx_t *c, const low_cst_t *nd, proven_i64 *out) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_ATOM) {
        if (veq(nd->tok.lex, "scalable")) return false;   // scalable 은 호출자가 따로 본다
        if (ir_int_lit(nd->tok.lex, out)) return true;
        // ★ **comptime 로 접힌 `let` 이름**도 폭이 될 수 있다 — 그래야 이식 가능한 커널이
        //   `let L be native_lanes u32 .` 하나로 폭을 정하고 `vec u32 L` 을 되풀이한다.
        if (c) for (proven_size_t q = 0; q < c->ncint; q++)
            if (proven_u8str_view_eq(c->cint[q].name, nd->tok.lex)) { *out = c->cint[q].val; return true; }
        return false;
    }
    const low_cst_t *g = nd;                       // 괄호 겹을 벗긴다
    while (g && g->kind == LOW_CST_GROUP && g->nkids == 1) g = g->kids[0];
    if (g && g->kind == LOW_CST_FORM && g->nkids >= 2 && g->kids[0]->kind == LOW_CST_ATOM &&
        g->kids[1]->kind == LOW_CST_ATOM && veq(g->kids[0]->tok.lex, "native_lanes")) {
        proven_u8 esz = ir_field_size(g->kids[1]->tok.lex);
        if (!esz) return false;
        *out = ir_native_lanes_of(esz);
        return true;
    }
    return false;
}
// comptime vector context from a binding's declared type words (`vec t n`)
// ★ 바인딩 타입에서 **비트셋 폭**을 읽는다 (`bitset n`) — vec 의 레인 수와 같은 결.
// ★★★ **비트셋 피연산자의 선언 폭** — `contains`/`remove`/집합삽입 `add`/`complement` 이
//   원소 범위와 마스크를 **바인딩이 아니라 피연산자**에서 읽게 한다(F5: `complement s` 의 폭은
//   결과 바인딩 c 가 아니라 s 의 것이다). 피연산자가 폭을 아는 비트셋 지역이면 그 폭, 아니면 0.
proven_u8 ir_operand_bset_w(ir_ctx_t *c, const low_cst_t *node) {
    if (!node || !is_atom(node)) return 0;
    bool f; proven_size_t sl = ir_local_find(c, node->tok.lex, &f);
    if (!f) return 0;
    return c->locals[sl].bset_w;
}
// 지역 · 매개변수의 선언 타입 낱말(`bitset` · `stack` …) — 모르면 빈 낱말 (RFC-0150 §8-29)
proven_u8str_view_t ir_operand_kindword(ir_ctx_t *c, const low_cst_t *node) {
    if (!node || !is_atom(node)) return (proven_u8str_view_t){ 0 };
    bool f; proven_size_t sl = ir_local_find(c, node->tok.lex, &f);
    if (!f) return (proven_u8str_view_t){ 0 };
    if (c->locals[sl].bset_w) return proven_u8str_view_from_cstr("bitset");
    return c->locals[sl].tyname;
}
 void ir_bset_context(ir_ctx_t *c, const low_cst_t *f, proven_size_t start, proven_size_t end) {
    c->bset_w = 0;
    for (proven_size_t i = start; i + 1 < end && i + 1 < f->nkids; i++) {
        if (!is_atom(f->kids[i]) || !veq(f->kids[i]->tok.lex, "bitset")) continue;
        proven_i64 n = 0;
        if (is_atom(f->kids[i + 1]) && ir_int_lit(f->kids[i + 1]->tok.lex, &n) && n >= 1 && n <= 64)
            c->bset_w = (proven_u8)n;
        return;
    }
}
 void ir_vec_context(ir_ctx_t *c, const low_cst_t *f, proven_size_t start, proven_size_t end) {
    c->vec_lanes = 0; c->vec_esz = 0; c->vec_flt = false; c->vec_sign = false;
    for (proven_size_t i = start; i + 2 < end && i + 2 < f->nkids; i++) {
        if (!is_atom(f->kids[i]) || !veq(f->kids[i]->tok.lex, "vec")) continue;
        if (!is_atom(f->kids[i + 1])) return;
        proven_u8 esz = ir_field_size(f->kids[i + 1]->tok.lex);
        proven_i64 n = 0;
        // ★★★ **`vec t scalable`** (RFC-0040 D7) — 폭을 **소스에 안 박는다**. 길이-불가지 코드:
        //   같은 소스가 target 의 네이티브 폭으로 선다(x86_64/arm64 simd_bytes=16 → u8 16 · u32 4 레인,
        //   SIMD 없는 target → 1 = scalar fallback). 폭은 **컴파일 시 target 이 정한다** ⇒ VM·C 가 같은
        //   값을 굽는다 ⇒ 오라클 안전. (하드웨어가 런타임에 폭을 바꾸는 진짜 SVE/RVV 는 코드젠 몫이다.)
        if (is_atom(f->kids[i + 2]) && veq(f->kids[i + 2]->tok.lex, "scalable")) {
            n = ir_native_lanes_of(esz);   // ★ scalable = `(native_lanes t)` 와 같은 값(개념 통합)
        } else if (!ir_fold_lane_expr(c, f->kids[i + 2], &n)) return;   // ★ comptime 식 접기(RFC-0021)
        if (esz && n >= 1 && n <= 16 && (n & (n - 1)) == 0) {
            c->vec_lanes = (proven_u8)n; c->vec_esz = esz;
            c->vec_flt = ir_is_float_ty(f->kids[i + 1]->tok.lex);
            c->vec_sign = ity_of_word(f->kids[i + 1]->tok.lex).sign;   // ★ vec iN — 부호형 레인
        }
        return;
    }
}

// one access link: a bare non-local name selects a field; anything else indexes

// `make T do field value . … end` — the parser hands `make` an argument form
// FORM[T, BLOCK{field-forms}] (headed block); register the site and lower fields.
void ir_make(ir_ctx_t *c, const low_cst_t *arg, proven_u32 line) {
    const low_cst_t *form = arg;
    if (form && form->kind == LOW_CST_GROUP && form->nkids == 1) form = form->kids[0];
    if (!form || form->kind != LOW_CST_FORM || form->nkids < 2 || !is_atom(form->kids[0]) ||
        form->kids[form->nkids - 1]->kind != LOW_CST_BLOCK) {
        ir_fail(c, "E-IR-UNSUP", "malformed make literal", line);
        return;
    }
    if (!ir_room_makes(c->out)) { ir_fail(c, "E-IR-UNSUP", "too many make sites", line); return; }
    proven_size_t my = c->out->nmakes++;   // reserve first: field values may nest more makes
    low_ir_make_t mk = { .type_name = form->kids[0]->tok.lex, .nfields = 0 };
    const low_cst_t *blk = form->kids[form->nkids - 1];
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *fld = blk->kids[i];
        if (fld->kind != LOW_CST_FORM || fld->nkids < 2 || !is_atom(fld->kids[0])) {
            ir_fail(c, "E-IR-UNSUP", "malformed make field", line);
            c->out->makes[my] = mk;
            return;
        }
        if (!ir_mk_add(c->out, &mk, fld->kids[0]->tok.lex)) {   // ★ W-20261210-0931 — 전엔 16 칸에서 «malformed make field» 라 했다(틀린 진단)
            ir_fail(c, "E-IR-LIMIT", "this struct literal has more than 255 fields (IR_MAXFIELDS)", line);
            c->out->makes[my] = mk;
            return;
        }
        ir_run(c, fld->kids, 1, fld->nkids - 1);   // field value (declaration order)
        {
            const low_ir_sfield_t *sf = ir_rec_field(c, form->kids[0]->tok.lex, fld->kids[0]->tok.lex);
            if (sf) ir_rg_guard(c, &sf->rg, fld->line);
        }
    }
    c->out->makes[my] = mk;
    ir_emit(c, IRW_MAKE, (proven_i64)my);
}

// ★★ RFC-0135 S2a (D9) — **할당기 바이트에 짓는 구조체** `var q using al be pt lit pt do … end . else …`. 받은 바이트가
//   스택에 있다: 0 으로 채우고(IRW_BFILL) 배치를 얹은 뒤(IRW_VIEW — `view pt b` 와 같은 표현) 칸을 적은 차례로 쓴다.
//   바이트 배치가 없는 구조체(슬라이스 · owned · 배열 칸)는 담을 표현이 아직 없다 — 정직하게 거절한다.
// ★★ RFC-0135 D13 (소유자 «슬라이스 칸만 연다») — 슬라이스 칸을 가진 구조체의 **할당기 배치**. 칸마다 원래 배치 규칙을 따르고,
//   슬라이스 칸만 (주소, 길이) 16 바이트(정렬 8)다 — C 의 `struct { const T *p; size_t n; }`. `owned`·actor·cap 칸, 원소를
//   모르는 슬라이스(구조체의 슬라이스), 배치 없는 안쪽 구조체가 있으면 짓지 못한다(-1). 한 구조체에 그림자 하나.
// ★★ W-20261209-2214 — 자라는 표. 두 배로 잡아 옮기고 옛것을 푼다. 표의 칸을 가리키는 포인터를 들고 있는 자리가 없어야 한다
//   (make·오류·필드·리터럴 표는 번호로만 읽는다). 구조체 표는 여기로 오지 않는다 — 미리 잡는다.
bool ir_tab_grow(low_ir_t *ir, void **p, proven_size_t *cap, proven_size_t used, proven_size_t esz, proven_size_t al) {
    const proven_size_t nc = *cap ? *cap * 2 : 64;
    proven_result_mem_mut_t m = ir->tabwork.alloc_fn(ir->tabwork.ctx, nc * esz, al);
    if (m.err != PROVEN_OK) return false;
    if (used) memcpy(m.value.ptr, *p, used * esz);
    if (*p) ir->tabwork.free_fn(ir->tabwork.ctx, *p);
    *p = m.value.ptr; *cap = nc;
    return true;
}
static bool ir_list_grow(low_ir_t *ir, void **p, proven_size_t *cap, proven_size_t used, proven_size_t esz, proven_size_t al) {
    if (used < *cap) return true;
    if (used >= IR_MAXFIELDS) return false;
    proven_size_t nc = *cap ? *cap * 2 : 8;
    if (nc > IR_MAXFIELDS) nc = IR_MAXFIELDS;
    proven_result_mem_mut_t m = ir->tabwork.alloc_fn(ir->tabwork.ctx, nc * esz, al);
    if (m.err != PROVEN_OK) return false;
    memset(m.value.ptr, 0, nc * esz);
    if (used) memcpy(m.value.ptr, *p, used * esz);
    if (*p) ir->tabwork.free_fn(ir->tabwork.ctx, *p);
    *p = m.value.ptr; *cap = nc;
    return true;
}
bool ir_room_sf(low_ir_t *ir, low_ir_struct_t *s) {
    return ir_list_grow(ir, (void **)&s->f, &s->capf, s->nf, sizeof *s->f, alignof(low_ir_sfield_t));
}
bool ir_mk_add(low_ir_t *ir, low_ir_make_t *mk, proven_u8str_view_t name) {
    if (!ir_list_grow(ir, (void **)&mk->fields, &mk->capf, mk->nfields, sizeof *mk->fields, alignof(proven_u8str_view_t))) return false;
    mk->fields[mk->nfields++] = name;
    return true;
}
bool ir_sf_own(low_ir_t *ir, low_ir_struct_t *g) {
    const low_ir_sfield_t *src = g->f; const proven_size_t n = g->nf;
    g->f = NULL; g->capf = 0; g->nf = 0;
    if (!n) return true;
    proven_result_mem_mut_t m = ir->tabwork.alloc_fn(ir->tabwork.ctx, n * sizeof *g->f, alignof(low_ir_sfield_t));
    if (m.err != PROVEN_OK) return false;
    memcpy(m.value.ptr, src, n * sizeof *g->f);
    g->f = (low_ir_sfield_t *)(void *)m.value.ptr; g->capf = g->nf = n;
    return true;
}
// ★ W-20261210-0931 — 리터럴 값 바이트는 덩이로 잡는다. 덩이가 차면 새 덩이를 연다(max(IR_STRBUF, n)) — 앞 덩이는 그대로 남으니
//   이미 내준 보기(`strs[i].ptr`)는 옮겨지지 않는다(전엔 256 KiB 한 덩이라 넘으면 단위를 거절했다). 덩이는 표 할당자(아레나)에 있고 IR 과 함께 풀린다.
bool ir_strbuf_room(low_ir_t *ir, proven_size_t n) {
    if (ir->strbuf_len + n <= ir->strbuf_cap) return true;
    const proven_size_t nc = n > IR_STRBUF ? n : IR_STRBUF;
    proven_result_mem_mut_t m = ir->tabwork.alloc_fn(ir->tabwork.ctx, nc, 1);
    if (m.err != PROVEN_OK) return false;
    ir->strbuf = (proven_u8 *)(void *)m.value.ptr; ir->strbuf_cap = nc; ir->strbuf_len = 0;
    return true;
}
// ★ W-20261210-0931 — 주소를 품은 상수의 주소 자리(srel)도 자란다(전엔 IR_MAXSREL 1024 칸).
bool ir_room_srel(low_ir_t *ir, proven_size_t n) {
    while (ir->nsrel + n > ir->cap_srel)
        if (!ir_tab_grow(ir, (void **)&ir->srel, &ir->cap_srel, ir->nsrel, sizeof *ir->srel, alignof(struct low_ir_srel))) return false;
    return true;
}
// 리터럴 표는 세 줄(값 · 원소폭 · 주소를 품었나)이 함께 자란다. 원소폭의 기본은 1 이다(0 이면 나눗셈에서 죽는다).
bool ir_room_strs(low_ir_t *ir) {
    if (ir->nstrs < ir->cap_strs) return true;
    proven_size_t c1 = ir->cap_strs, c2 = ir->cap_strs, c3 = ir->cap_strs;
    if (!ir_tab_grow(ir, (void **)&ir->strs, &c1, ir->nstrs, sizeof *ir->strs, alignof(proven_u8str_view_t))) return false;
    if (!ir_tab_grow(ir, (void **)&ir->strew, &c2, ir->nstrs, 1, 1)) return false;
    if (!ir_tab_grow(ir, (void **)&ir->strrel, &c3, ir->nstrs, 1, 1)) return false;
    for (proven_size_t i = ir->nstrs; i < c1; i++) { ir->strew[i] = 1; ir->strrel[i] = 0; }
    ir->cap_strs = c1;
    return true;
}
// ★ W-20261210-0931 — 구조체 표(16 비트 번호 · 65535 칸)가 차서 그림자 배치를 둘 수 없으면 **그 까닭을 한 번 말한다**. 전엔 -1 만 돌려주고,
//   부른 자리가 제 진단(예: «여기에 배치할 수 없다» E-COMPTIME-NONCONST)을 냈다 — 프로그램이 틀린 것처럼 읽혔다.
static void ir_shadow_full(low_ir_t *ir) {
    if (ir->shadow_full_said) return;
    ir->shadow_full_said = true;
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",
                     .msg = "the struct table is full (65535 entries, shadow layouts included — a struct number is 16 bits), so a "
                            "shadow layout this unit needs (alignment / canonical copy) could not be added. Split the unit",
                     .line = 0, .col = 0 };
    (void)proven_array_push(&ir->diags, &d);
    ir->ok = false;
}
proven_i32 ir_alloc_shadow(low_ir_t *ir, proven_size_t si) {
    low_ir_struct_t *s = &ir->structs[si];
    if (s->viewable) return (proven_i32)si;
    if (s->ashadow1) return (proven_i32)s->ashadow1 - 1;
    if (s->packed || s->is_mmio || s->is_reserve || s->is_actor_state || !s->nf) return -1;
    for (proven_size_t q = 0; q < s->nf; q++) {
        const low_ir_sfield_t *f = &s->f[q];
        if (f->bxself) continue;                  // ★ RFC-0150 §8-12 — 스스로를 품는 칸은 주소 한 칸이다
        if (f->owned || f->capkind) return -1;
        if (f->arrn || f->slmeta || f->sidx >= 0) continue;
        if (f->boxed || !f->size) return -1;
    }
    if (ir->nstructs >= ir->cap_structs) { ir_shadow_full(ir); return -1; }   // ★ 구조체 표의 칸 수(low_ir_build 가 단위의 꼴 수로 잡는다 · W-20261209-2214)
    proven_size_t ni = ir->nstructs++;
    ir->structs[ni] = *s;
    low_ir_struct_t *g = &ir->structs[ni];
    if (!ir_sf_own(ir, g)) { ir->nstructs--; return -1; }   // ★ W-20261210-0931 — 칸 목록은 그림자의 것이어야 한다(아래가 칸을 고친다)
    g->is_shadow = true; g->ashadow1 = 0; g->align = 0;
    for (proven_size_t q = 0; q < g->nf; q++)
        if (g->f[q].slmeta) { g->f[q].boxed = false; g->f[q].size = (proven_u8)(low_ptr_slot() + 8); }   // ★ (포인터 칸, 길이 8) — RFC-0137 P3
        else if (g->f[q].bxself) { g->f[q].boxed = false; g->f[q].size = (proven_u8)low_ptr_slot(); g->f[q].bxs1 = (proven_i32)(ni + 1); }
    ir_struct_layout(ir, g);
    if (!g->viewable) { ir->nstructs--; return -1; }
    ir->structs[si].ashadow1 = (proven_u16)(ni + 1);
    return (proven_i32)ni;
}
// ★★ W-20261116-1800 D1 — 구조체 si 의 정규 배치 그림자(안에 든 구조체 칸도 제 정규 그림자를 가리킨다). 없으면 -1.
proven_i32 ir_canon_shadow(low_ir_t *ir, proven_size_t si, int depth) {
    if (depth > 16 || si >= ir->nstructs) return -1;
    low_ir_struct_t *s = &ir->structs[si];
    if (s->canon) return (proven_i32)si;
    if (s->cshadow1) return (proven_i32)s->cshadow1 - 1;
    if (!s->viewable || !s->nf || s->is_mmio || s->is_reserve || s->is_actor_state) return -1;
    // ★ W-20261210-0931 — 안쪽 칸의 정규 그림자 번호는 그 칸의 `sidx` 자리에 바로 적는다(전엔 inner[16] 스택 배열).
    //   먼저 모두 짓고(안쪽이 하나라도 안 되면 -1), 그다음 베낀 목록에서 고친다.
    const proven_size_t nf0 = s->nf;
    for (proven_size_t q = 0; q < nf0; q++) {
        s = &ir->structs[si];
        if (s->f[q].sidx >= 0 && !s->f[q].arrn && ir_canon_shadow(ir, (proven_size_t)s->f[q].sidx, depth + 1) < 0) return -1;
    }
    if (ir->nstructs >= ir->cap_structs) { ir_shadow_full(ir); return -1; }   // ★ 구조체 표의 칸 수
    s = &ir->structs[si];
    proven_size_t ni = ir->nstructs++;
    ir->structs[ni] = *s;
    low_ir_struct_t *g = &ir->structs[ni];
    if (!ir_sf_own(ir, g)) { ir->nstructs--; return -1; }
    g->canon = true; g->cshadow1 = 0; g->ashadow1 = 0; g->packed = true; g->align = 0; g->is_shadow = true;
    for (proven_size_t q = 0; q < g->nf; q++) {
        g->f[q].be = false;
        if (g->f[q].sidx >= 0 && !g->f[q].arrn) {
            const proven_i32 in_ = (proven_i32)ir->structs[g->f[q].sidx].cshadow1 - 1;   // 위에서 지었다 — canon 이면 제 번호
            const proven_i32 iq = ir->structs[g->f[q].sidx].canon ? g->f[q].sidx : in_;
            g->f[q].sidx = iq; g->f[q].size = ir->structs[iq].total;
        }
    }
    ir_struct_layout(ir, g);
    if (!g->viewable) { ir->nstructs--; return -1; }
    ir->structs[si].cshadow1 = (proven_u16)(ni + 1);
    return (proven_i32)ni;
}
