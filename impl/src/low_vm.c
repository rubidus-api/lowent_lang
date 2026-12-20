/* low_vm.c — 태그 값 스택 인터프리터(VM)와 빌림 스택.
 *
 * ★ `low_ir.c` 에서 **떼어 왔다** (2026-08-31, WO-0163 · X-0011). 뜻은 한 줄도 안 바꿨다 —
 *   옮기기만 했다. 그 증명은 `scripts/check-emit-identical.py` 다: 코퍼스 342 단위의
 *   `--emit-c` 와 `--ir` 출력이 **바이트 동일**해야 한다.
 *
 * ★★ 왜 이 구획이 첫 조각인가. 경계마다 넘나드는 심볼을 세었더니(실측):
 *       하강 6,101 줄 · 나가는 44        구간분석·SMT 4,815 줄 · 들여오는 45
 *       **VM 4,101 줄 · 나가는 1 · 들여오는 11**   ← 압도적으로 깨끗하다
 *   나눠 갖는 것은 `low_ir_priv.h` 에 있고, **그 목록이 늘면 선이 잘못된 것**이다.
 *
 * ★★★ 값: 증분 빌드의 96% 가 `low_ir.c` 였다(2724ms / 2833ms). 이제 둘이 `-j` 로 나란히 선다.
 */
#include "low_mem.h"   /* ★ W-20261112-0207 — proven 할당기(low_heap · low_scratch) */
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */
#include "proven/fs.h"  /* ★ W-20261113-0024 B4 — 프로그램이 여는 파일 */
#include "low_ir_priv.h"

extern char **environ;   // ★ cap env (RFC-0030 D2′) — 호스트 프로파일 전용

#include "low_hwm.h"
#include "low_ir.h"
#include "low_arity.h"
#include <limits.h>
#include <stdarg.h>   // ★ 증명 운반 검사(cert_put)의 가변 인자
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "low_hostfault.inc"
#include <dirent.h>     // ★ 디렉터리 순회 (RFC-0069 §6 — opendir/readdir/closedir)
#include "low_sha256.h"
#include "low_sha512.h"
#include "low_aes.h"        // ★ SHA-256 **한 벌** — VM 은 컴파일, 백엔드는 문자열화
#include "low_chacha.h"
#include "low_poly.h"        // ★ Poly1305 **한 벌** — 상태의 자리는 lib/poly.low 와 같다
LOW_CHAPOLY_BODY            // ★ ChaCha20-Poly1305 한 덩이 — 잎 둘을 차례로(RFC-0128)     // ★ ChaCha20 **한 벌** — VM 은 언제나 이 셈 판이다(SIMD 를 못 돈다)
#include "proven_sys_random.h" // ★ 난수 리프 (RFC-0090 N3b) — OS 엔트로피 한 자리
#include "proven_sys_time.h"   // ★ 시계 리프 (RFC-0090 N1) — proven_c_lib 이 이미 준다
#include <sys/socket.h> // ★ 소켓 리프 (socketpair/send/recv — cap net)
#include <netinet/in.h> // ★ 네트워크 면 (sockaddr_in · TCP loopback)
#include <arpa/inet.h>  // ★ htons/htonl
#include <netdb.h>      // ★ getaddrinfo — net_resolve (X-0032)
#include <unistd.h>     // ★ close (소켓/파일 fd)
#include <sys/stat.h>   // ★ 파일 타입 질의 (RFC-0069 §6 — stat/S_ISDIR/S_ISREG)
#include <errno.h>      // ★ readdir 의 끝(NULL·errno==0) vs 오류(NULL·errno!=0) 를 가른다
#include <termios.h>    // ★ cap tty — raw 모드(에코·행버퍼 끄기)
#include <spawn.h>      // ★ RFC-0136 — 프로세스 잎(posix_spawnp)
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
extern char **environ;
// ★★★ RFC-0136 — 프로세스 표. 방출 C 의 LW_PROC_RT 와 **같은 뜻**이다(두 판이 같은 상태 수를 낸다).
#define VM_MAXPROC 32
static struct { int used; pid_t pid; int fd; int done; unsigned long long status; } vm_procs[VM_MAXPROC];
static unsigned long long vm_proc_status_of(int st) {
    if (WIFEXITED(st)) return (unsigned long long)WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return (1ull << 32) | (unsigned long long)WTERMSIG(st);
    return 1ull << 32;
}
static long long vm_proc_spawn(const unsigned char *p, size_t n) {
    if (n == 0 || p[0] == 0) return -1;
    int slot = 0; while (slot < VM_MAXPROC && vm_procs[slot].used) slot++;
    if (slot >= VM_MAXPROC) return -1;
    char *buf = (char *)low_alloc(n + 1); if (!buf) return -1;
    memcpy(buf, p, n); buf[n] = 0;
    char *argv[257]; int ac = 0; size_t s = 0;
    for (size_t i = 0; i <= n; i++)
        if (i == n || buf[i] == 0) { if (i == n && s == n) break; if (ac >= 256) { low_free(buf); return -1; } argv[ac++] = buf + s; s = i + 1; }
    argv[ac] = 0;
    int fds[2]; if (pipe(fds) != 0) { low_free(buf); return -1; }
    posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    pid_t pid = 0;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa); low_free(buf); close(fds[1]);
    if (rc != 0) { close(fds[0]); return -1; }
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    vm_procs[slot].used = 1; vm_procs[slot].pid = pid; vm_procs[slot].fd = fds[0];
    vm_procs[slot].done = 0; vm_procs[slot].status = 0;
    return slot;
}
static int vm_proc_ok(long long h) { return h >= 0 && h < VM_MAXPROC && vm_procs[h].used; }
static long long vm_proc_read(long long h, unsigned char *dst, size_t n) {
    if (!vm_proc_ok(h) || vm_procs[h].fd < 0) return -1;
    if (n == 0) return 0;
    ssize_t r = read(vm_procs[h].fd, dst, n);
    if (r > 0) return (long long)r;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    return -1;
}
static int vm_proc_poll(long long h, unsigned long long *out) {
    if (!vm_proc_ok(h)) return -1;
    if (!vm_procs[h].done) {
        int st = 0; pid_t r = waitpid(vm_procs[h].pid, &st, WNOHANG);
        if (r == 0) return 0;
        vm_procs[h].done = 1; vm_procs[h].status = (r < 0) ? (1ull << 32) : vm_proc_status_of(st);
    }
    *out = vm_procs[h].status; return 1;
}
static int vm_proc_wait(long long h, unsigned long long *out) {
    if (!vm_proc_ok(h)) return -1;
    if (!vm_procs[h].done) {
        int st = 0; pid_t r;
        do { r = waitpid(vm_procs[h].pid, &st, 0); } while (r < 0 && errno == EINTR);
        vm_procs[h].status = (r < 0) ? (1ull << 32) : vm_proc_status_of(st);
        vm_procs[h].done = 1;
    }
    *out = vm_procs[h].status;
    if (vm_procs[h].fd >= 0) close(vm_procs[h].fd);
    vm_procs[h].used = 0; vm_procs[h].fd = -1;
    return 1;
}
static int vm_proc_kill(long long h) {
    if (!vm_proc_ok(h)) return 0;
    if (vm_procs[h].done) return 1;
    return kill(vm_procs[h].pid, SIGKILL) == 0 || errno == ESRCH;
}
#include <sys/ioctl.h>  // ★ cap tty — 화면 크기(TIOCGWINSZ)
#include <ucontext.h>   // ★★★ green thread — 태스크 중단(yield)을 위한 코루틴(VM 오라클 전용)
#include "low_token.h"
#include "low_diag.h"
#include "low_blake3.h"
#include "low_smt.h"    /* ★ REQ-0004: 손으로 넣던 관계 특수경우들을 **일반 절차**로 (후속 M) */

// ★ SHA 본문을 **여기서 컴파일**한다(같은 매크로를 C 백엔드가 방출한다).
//   ☞ 쪼개면서 따라왔다 — `low_ir.c` 는 이것을 **한 번도 안 쓴다**(실측 0 회).
LOW_SHA256_BODY
LOW_SHA512_BODY
LOW_SHA384_BODY

// ★ `round` 는 **반올림 방향을 이름이 못 말한다** — C 의 round() 는 half-away-from-zero 다.
//   방출 C 도 같은 함수를 쓰므로 두 뒤끝이 같다. (banker's rounding 이 필요하면 별도 이름으로.)
static double lw_round_half_away(double x) { return round(x); }

// ── stack interpreter (tagged values) ─────────────────────────────────────────

#define VM_STACK  256
#define VM_LOCALS IR_MAXLOCALS
// ★★ 호출 깊이 한계. 512 였는데 — **가드에 닿기 전에 C 스택이 터졌다.**
//   `vm_exec` 은 C 재귀이고 프레임이 크다(지역 64 + 피연산자 스택 256 ≈ **10KB**).
//   512 × 10KB ≈ **5MB** — 기본 스택(8MB)에 다른 것까지 얹히면 넘는다.
//   ⇒ **도구가 진단 없이 코어를 덤프했다.** 한계가 있는데 그 한계에 못 닿는다면
//     그 한계는 **거짓말**이다. 프레임 크기에 맞춘다.
// ★★★ green thread — 코루틴 상한·프레임 예산·스택. gthread i 는 base depth i*GT_DEPTH 에서 돈다
//   (frame 충돌 회피). 스택은 정적(vm 이 static·단일 스레드).
#define VM_GTHR   16   /* 네이티브(LW_GTHR)와 통일. 초과 시 재활용→그래도 없으면 거절 */
#define GT_DEPTH  8
// ★★★ **호출깊이 트랩은 프레임 배열 크기와 분리한다** (RFC-0072 E-Alloc P2, 2026-07-21).
//   VM_MAXCALL = 한 호출 사슬이 팔 수 있는 최대 프레임(네이티브 `lw_depth>128` 과 **일치**해야
//   오라클이 산다). 이건 **배열 크기가 아니다** — 배열은 아래 VM_FRAMES 로 따로 잡는다. 전엔 둘이
//   VM_GTHR*GT_DEPTH 로 묶여 있어, 배열을 키우려 하면 이 한계가 따라 움직여 네이티브와 갈라졌다.
#define VM_MAXCALL 128
#define VM_DEPTH  VM_MAXCALL   /* 호환 별칭(트랩 값) — 남은 참조가 이 이름을 쓴다 */
// ★★★ **프레임 배열**: 메인(spawn 한 쪽)이 [0, 메인깊이] 를 쓰고, 그린스레드는 그 **위**
//   [sched_base .. ] 에서 돈다(sched_base = 메인깊이+1). 겹치면 그린스레드가 메인 프레임을 덮어
//   task_group 후 메인 지역의 참조가 댕글링으로 **오판**된다(실측 발산 — E-Alloc P1 이 고친다).
//   ⇒ 메인 최대깊이(VM_MAXCALL) + 모든 그린스레드 창(VM_GTHR*GT_DEPTH) 이 안 겹치게 배열을 잡는다.
#define VM_FRAMES (VM_MAXCALL + VM_GTHR * GT_DEPTH)
#define GT_STK    (128 * 1024)
#define VM_MAXCHAN 64
#define VM_CHAN_CAP 64   // bounded channel 기본 용량
// ★ 풀은 여전히 **유한**하다 — 그러나 프레임 회수(아래 IRW_CALL)와 함께라면
//   루프가 호출을 통해 돌 때 **고갈되지 않는다**. 한 프레임 안의 긴 루프는 여전히 한계가 있다:
//   그것이 **타입 하강이 없애는 바로 그 한계**다(하강된 op 은 박스를 아예 안 쓴다).
#define VM_MAXREC 4096
#define VM_MBOX   4096   /* async 메일박스 전역 대기열 크기 (RFC-0009 spawn send) */
// ★ `some(v)`·`ok(v)` 를 담는 박스 풀 — **네 번째 유한 풀**이었다(레코드·비트셋·스택에 이어).
//   128칸이었고 **회수가 없었다** ⇒ **오류/옵션을 200번 다루면 조용히 죽었다.**
#define VM_MAXBOX 4096

typedef enum { VMV_INT = 0, VMV_SLICE, VMV_REC, VMV_OK, VMV_ERR, VMV_STACK, VMV_BITSET, VMV_REF,
               VMV_VIEW,   // zero-copy struct view: .p/.n = bytes, .box = struct index
               VMV_SOME,   // .box = boxed payload
               VMV_NONE,
               VMV_VARRAY, // typed array view: .p = bytes, .n = element count, .box = elem size
               VMV_VEC,    // portable SIMD vector: .box = vec pool index
               VMV_MASK,   // lane predicate: .i = bits, .box = lane count
               VMV_FLT     // IEEE-754 double: bits in .i
             } vmv_tag_t;
typedef struct {
    proven_u8           tag;
    proven_i64          i;     // INT value / ERR name index
    const proven_u8    *p;     // SLICE bytes
    proven_size_t       n;     // SLICE length
    proven_i32          box;   // REC/OK/STACK/BITSET: pool index
} vmv_t;
// ★ RFC-0132 T2b-3b — `bytes` 는 이 **자리**(슬롯)의 배열 칸 바이트다. 자리마다 하나이고 자리와 함께 산다 — 풀이 되감기면
//   다음 레코드가 같은 버퍼를 다시 쓰고, 압축이 레코드를 옮기면 버퍼를 **맞바꾼다**(한 버퍼는 늘 한 자리의 것).
// ★ W-20261210-0931 — 칸 16 개는 레코드 안(fields), 17 번째부터는 레코드 칸마다 따로 잡는 넘침 칸(xf · xcap 칸)이다. IR 의 칸 한도가
//   255(IR_MAXFIELDS)로 올랐는데 안에 255 칸을 두면 레코드 풀(4096)만 약 42 MB 가 된다. 넘침 칸은 바이트 버퍼(bytes)와 같은 규율 —
//   그 자리와 함께 되쓰이고, 압축이 레코드를 옮기면 맞바꾸고, 풀의 것은 VM 이 끝날 때 푼다. 칸은 늘 VM_F(레코드, i) 로 읽고 쓴다.
#define VM_RECF_IN 16
typedef struct { proven_size_t make_idx; vmv_t fields[VM_RECF_IN]; proven_size_t nfields; proven_u8 *bytes; proven_size_t bcap;
                 vmv_t *xf; proven_size_t xcap; } vmrec_t;
#define VM_F(rec, i) (*((proven_size_t)(i) < VM_RECF_IN ? &(rec).fields[(i)] : &(rec).xf[(proven_size_t)(i) - VM_RECF_IN]))
// 칸 n 개를 담을 자리(넘침 칸을 늘린다). 못 늘리면 false.
static bool vm_rec_room(vmrec_t *r, proven_size_t n) {
    if (n <= VM_RECF_IN || n - VM_RECF_IN <= r->xcap) return true;
    const proven_size_t nc = n - VM_RECF_IN;
    vmv_t *nx = low_realloc(r->xf, r->xcap * sizeof *nx, nc * sizeof *nx);
    if (!nx) return false;
    r->xf = nx; r->xcap = nc;
    return true;
}
// ★★ RFC-0132 P4e (§14.8) — **틀 창**: 값 구조체 레코드가 사는 활성 기록의 칸들(손잡이 box = -1 · p = 레코드). 네이티브의 lw_fwin 과 같은 규율 —
//   칸 수는 IR 의 nwin, 모자라면 풀. 되튐 창(vm->bnw)은 돌려주는 레코드 나무를 부른 쪽이 옮길 때까지 든다.
typedef struct { vmrec_t *r; proven_size_t n, cap; } vm_win;
// ★ 스택 풀 — 레코드·비트셋과 **같은 규율**. 8칸이었다: **루프에서 아홉 번째를 만들면 죽었다.**
#define VM_MAXSTK   256
#define VM_STKCAP   128
// ★ 비트셋 풀 — 레코드와 **같은 규율**(프레임 회수 + 넉넉한 크기). 8칸이었다:
//   **루프에서 아홉 번째 비트셋을 만들면 죽었다.**
#define VM_MAXBSET  4096
#define VM_MAXFILE  32       // ★ 동시에 열 수 있는 파일 — 고정 풀(다른 풀과 같은 규율)
// ★★ 프로그램이 여는 파일 (W-20261113-0024 B4 · 소유자 «하지 않은 것 처리») — proven 의 파일로. 전엔 stdio FILE * 였다.
//   읽기 핸들은 proven_file_t 에서 곧바로 읽는다(fread 처럼 다 차거나 끝날 때까지). 쓰기 · 덧붙이기 핸들은 proven 버퍼 쓰기 도구
//   (low_out_t)다 — 내보내는 네이티브 런타임이 stdio 의 버퍼로 쓰므로 VM 도 버퍼로 쓴다. 비우는 자리도 stdio 와 같다: 옮기기(seek) ·
//   닫기 · 끝날 때. ☞ 같은 파일을 다른 핸들로 닫기 전에 읽으면 버퍼 크기에 따라 보이는 바이트가 다를 수 있다(두 쪽 다 그렇다).
typedef struct vm_file { low_out_t *w; proven_file_t r; } vm_file_t;   // w 가 NULL 이면 읽기 핸들
static size_t vm_file_read(proven_file_t f, void *p, size_t n) {
    size_t got = 0;
    while (got < n) {
        proven_result_size_t r = proven_fs_read(f, (proven_mem_mut_t){ .ptr = (proven_byte_t *)p + got, .size = (proven_size_t)(n - got) });
        if (!proven_is_ok(r.err) || r.value == 0) break;
        got += (size_t)r.value;
    }
    return got;
}
#define VM_MAXSOCK  32       // ★ 동시 소켓 — 고정 풀. socks[i]=fd+1 (0=빈 슬롯 · 정적 0-init 와 맞음)
// REF encoding in vmv_t: .i = slot | tag<<16 | VM_REF_MUT, .box = frame depth, .n = generation
#define VM_REF_MUT  ((proven_i64)1 << 62)
#define VM_REF_SLOT 0xffff
#define VM_REF_TAG(i) ((proven_u32)(((proven_u64)(i) >> 16) & 0xffffffffu))
// borrow-stack-lite (V1 dynamic EXCL, Stacked-Borrows 축소판): per borrowed slot,
// a stack of borrow tags. Conflicting accesses invalidate newer borrows; using an
// invalidated borrow is E-VM-EXCL.
#define VM_BSTK_DEPTH 8
#define VM_BSTK_SLOTS 16
#define VM_BTAG_MUT   0x80000000u
typedef struct { proven_u8 slot; proven_u8 n; proven_u32 tags[VM_BSTK_DEPTH]; } vmbstk_t;
typedef struct { vmv_t items[VM_STKCAP]; proven_size_t n, cap; } vmstk_t;
// dynamic verifier V1 (RFC-0017): every call frame gets a fresh generation; a
// reference carries (depth, generation) and every access revalidates them —
// a reference that outlives its frame is caught as V-DANGLING (use-after-return).
typedef struct { vmv_t *locs; proven_u64 gen; vmbstk_t bstk[VM_BSTK_SLOTS]; proven_u8 nbstk; } vmframe_t;
#define VM_MAXENC 8
#define VM_ENCCAP 64
typedef struct {
    const low_ir_t *ir;
    // ★★★ **걸음 예산** (2026-07-30) — **오라클만** 쓴다(0 = 무한, 사용자 실행의 기본).
    //   계약 오라클은 경계값을 먹여 op 을 **실제로 돌린다**. 그런데 반복 횟수가 입력인 op
    //   (`while lt i n` 에 n = 2^64−1)에서는 그 실행이 **끝나지 않는다** — 실측으로 `--ir` 가
    //   60초를 넘겨 멈추지 않았다(`--check` 는 정상). 도구가 멈추면 그건 도구의 결함이다.
    //   ⇒ 예산을 넘기면 그 케이스를 **건너뛰고, 건너뛴 것을 센다**(조용히 넘기지 않는다).
    proven_u64      budget, steps;
    bool            budget_hit;
    vmrec_t         recs[VM_MAXREC];  proven_size_t nrecs;
    proven_i32     *mkarr;            // ★ T2b-3b — make 마다 배열 칸을 가진 구조체 번호(-1 없음 · -2 아직 모름) · W-20261209-2214 i16 → i32
    vmv_t           boxes[VM_MAXBOX]; proven_size_t nbox;
    vmstk_t         stks[VM_MAXSTK];  proven_size_t nstk;
    proven_u64      bsets[VM_MAXBSET]; proven_u8 bwid[VM_MAXBSET]; proven_size_t nbset;
    alignas(64) proven_u8 encs[VM_MAXENC][VM_ENCCAP]; proven_size_t nenc;   // encode output buffers
                                                                          // (over-aligned: `align n` views of encode output must hold)
    struct { proven_u64 l[16]; proven_u8 n, esz; bool flt; bool sign; } vecs[32]; proven_size_t nvec;
    const proven_u8str_view_t *pargs;  proven_size_t npargs;   // ★ 프로그램 인자(D2′)
    // ★★★★ **두 뿌리** (RFC-0112 D3 · WO-0211). 고정 창은 안 자라고, 힙은 청크를 잇는다.
    //   ★ 네이티브와 **같은 규칙**이어야 오라클이 선다: 같은 순서·같은 크기 ⇒ 같은 바이트(0 으로 채운다).
    //   ★ 힙 청크는 **호스티드에서만** 잡힌다 — `--target` 이 no_heap 이면 검사기가 이미 거절했고,
    //     혹시 닿아도 여기서 `none` 이다(VM 이 네이티브보다 관대하면 오라클이 거짓말을 한다).
    proven_u8      *fixmem;  proven_size_t fixcap, fixn;          // 고정 창
    proven_u8     **hpch;    proven_size_t *hpcap, *hpbase;       // 힙 청크 · 크기 · 논리 시작
    proven_size_t   hpn, hpmax, hpcur, hpoff;                    // 잡은 수 · 표 용량 · 지금 청크 · 그 안 오프셋
    struct vm_file *files[VM_MAXFILE];   // ★ 열린 파일 — 핸들은 이 배열의 인덱스다(RFC-0069 §6) · proven 의 것(W-20261113-0024)
    DIR            *dirs[VM_MAXFILE];     // ★ 열린 디렉터리 — 핸들은 이 배열의 인덱스다(RFC-0069 §6)
    int             socks[VM_MAXSOCK];   // ★ 열린 소켓 fd+1 — 핸들은 이 배열의 인덱스(0=빈 슬롯)
    vmframe_t      *frames;   // ★ 동적: 메인 + 안 겹치는 그린스레드 창. 그린스레드 수만큼 성장(E-Alloc P3).
    proven_u64      gcount;
    proven_u32      btag;    // borrow tag counter
    // ★★★ **bounded mailbox** — 레코드(=actor 인스턴스)별 **in-flight 메시지 수**.
    //   순차 배달에서 메일박스가 찰 수 있는 유일한 길은 **재진입**(A→A · A→B→A)이다.
    //   핸들러 진입에 +1, 반환에 −1. `mailbox bounded N` 을 넘으면 E-VM-MAILBOX-FULL.
    proven_u16      mbox_depth[VM_MAXREC];
    // ★★★ **async 메일박스** (RFC-0009 — call/cast 분리). `spawn send` 가 여기에 넣고, `drain` 이
    //   FIFO 로 비운다. 전역 대기열(도착 순서 = 삽입 순서). 각 항목은 (대상 레코드, 핸들러, 인자).
    //   `mailbox bounded N` 이면 한 인스턴스로 대기 중인 메시지가 N 을 못 넘는다.
    //   ★★ 2026-11-09 (W-20261109-1749) — **꺼낼 때 칸을 당기지 않는다.** 전에는 하나 꺼낼 때마다 뒤 칸을
    //     전부 한 칸씩 당겨, 쌓인 수만큼 한 개 값이 늘었다(실측 네이티브: 1 개 209 ns · 4,000 개 103,135 ns).
    //     이제 칸은 제자리에 있고 **순서는 연결로 든다**: 도착 순서 전체(`ng`/`pg`)와 인스턴스별 도착 순서
    //     (`nb`/`pb`). 둘 다 도착 순서라 옛 배열 순서와 **같은 차례**다(오라클의 «k 번째» 도 같다).
    //     연결 값은 칸 번호 + 1 (0 = 없음) — 0 으로 지운 상태가 곧 빈 상태다. `nmbox` 는 **살아 있는 수**.
    struct { proven_i32 box; proven_u16 handler; proven_u8 nargs; proven_i32 job;
             proven_u32 ng, pg, nb, pb; proven_u64 seq; vmv_t args[LOW_MAX_PARAMS]; } mbox[VM_MBOX];
    proven_size_t   nmbox;
    proven_u32      mb_hg, mb_tg, mb_free, mb_hw;          /* 도착 순서의 머리·꼬리 · 빈 칸 목록 · 한 번도 안 쓴 첫 칸 */
    proven_u32      mb_hb[VM_MAXREC], mb_tb[VM_MAXREC];   /* 인스턴스별 머리·꼬리 */
    proven_u32      mb_nq[VM_MAXREC];                     /* 인스턴스별 대기 수 — `mailbox bounded N` 이 센다 */
    // ★★★ 2026-11-10 (W-20261110-1025 · 소유자 «A») — `schedule` 은 **한 액터의 메시지를 한 번에 하나, 넣은 차례대로**
    //   처리한다(정본 §10.5 (4a)). 전에는 우편함 전체를 한꺼번에 그린스레드로 옮겨, 한 액터의 메시지가 1·3·5·4·2 로 돌았고
    //   `yield` 하는 처리 코드라면 같은 액터의 메시지 셋이 함께 진행되어 고친 값이 사라졌다(123 이어야 할 것이 3).
    //   `mb_busy` = 그 액터의 메시지를 쥔 그린스레드가 살아 있다 · `mb_wake` = 쥔 것이 끝나 다음 메시지를 넣어야 할 액터들 ·
    //   `mb_scan` = 아직 훑지 않은 첫 칸(그 뒤가 새로 온 것) · `seq` = 도착 번호(둘을 도착 순서로 합친다).
    //   그래서 한 번 채우는 값은 **새로 온 수 + 풀린 액터 수** 이고, 쌓인 수와 상관없다.
    proven_u64      mb_seq;
    proven_u32      mb_scan, nwake;
    proven_u8       mb_busy[VM_MAXREC];
    // ★★★ 2026-11-11 (W-20261111-0940 O7 · 소유자 «(다)» · «재진입은 지금처럼» · 정본 §10.5 (1b)) — **누가 그 액터를 쥐었나.**
    //   mb_holdg = 우편함 메시지를 쥔 그린스레드 번호 + 1(0 = 그린스레드가 아닌 흐름) · mb_sync = 그 액터에게 들어가 있는 기다리는 `send` 의
    //   겹 수 · mb_syncg = 그것을 보낸 그린스레드 + 1. 다른 흐름의 기다리는 `send` 는 쥔 그린스레드가 **멈춰 있으면** 그것이 끝날 때까지
    //   기다린다(vm_actor_busy) — 전엔 그 자리에서 처리 코드를 불러, 멈춘 메시지가 깨어나 그 결과를 덮었다(101 대신 1).
    //   쥔 것이 지금 도는 사슬이면(자기에게 · A→B→A) 지금처럼 바로 부른다 — `mailbox bounded N` 이 그 깊이를 센다.
    proven_u32      mb_holdg[VM_MAXREC], mb_syncg[VM_MAXREC];
    proven_u16      mb_sync[VM_MAXREC];
    proven_u32      mb_wake[VM_MAXREC];
    // ★★★ **green thread** (RFC-0009 2/3) — 태스크가 `yield` 로 중단하고 스케줄러에 양보한다.
    //   각 실행 단위(태스크·메시지)가 자기 ucontext(코루틴)에서 돈다 — yield 는 스케줄러로 swap 하고,
    //   재개는 다시 swap. 협조적(한 번에 하나, OS 스레드 하나)이라 경합 없음. 오라클이 yield 순서를 탐색.
    //   frame 충돌을 피하려고 각 gthread 는 base depth = gi*GT_DEPTH 에서 vm_exec 한다(얕은 태스크 전제).
    struct gthr_s { ucontext_t ctx; proven_i32 box; proven_u16 handler; proven_u8 nargs;
                    proven_u8 state;   // 0=빈 · 1=새로 · 2=중단(runnable) · 3=실행 · 4=완료 · 5=채널블록 · 6=await블록 · 7=액터 기다림
                    proven_u8 hold;    // ★ 이 그린스레드가 액터 `box` 의 메시지를 쥐고 있다(그 액터의 다음 메시지는 기다린다)
                    proven_i32 blk_chan; proven_u8 blk_recv; proven_i32 job, blk_job;   // 채널·job 블록 정보
                    proven_i32 blk_box;   // ★ 2026-11-11 — state 7: 처리 중인 액터 `blk_box` 가 풀리기를 기다리는 `send`
                    unsigned base;     // ★ 이 그린스레드의 프레임 창 시작(sched_base + slot*GT_DEPTH) — 메인과 안 겹침
                    long sb;           // ★ RFC-0135 S0 — 이 그린스레드의 스택 예산 사용량(네이티브 lw_gthr[].sb 와 같다)
                    vmv_t args[LOW_MAX_PARAMS]; } *gthr;   // ★ 동적: 동시 그린스레드 수만큼 성장(E-Alloc P3)
    proven_size_t   ngthr;
    ucontext_t      sched_ctx;    // 스케줄러 컨텍스트(yield/완료가 여기로 swap)
    proven_size_t   cur_gthr;     // 지금 도는 gthread
    bool            in_gsched;    // 코루틴 스케줄러 안인가(yield 가 의미 있는지)
    long            sbytes, sbudget;   // ★ RFC-0135 S0 · X-0084 — 틀 안 나열의 스택 예산(네이티브 lw_sbytes 와 같은 수)
    vm_win          bnw; vmrec_t bnr[17];   // ★ RFC-0132 P4e — 되튐 창(네이티브 lw_bnw 와 같은 17 칸)
    bool            vec_pinned;        // ★ RFC-0132 P4e — 참조로 남의 틀 레코드에 벡터를 썼다: 그 뒤로 벡터를 되감지 않는다(네이티브와 같다)
    unsigned        cur_ceiling;  // ★ 지금 도는 호출 사슬의 깊이 트랩(메인=VM_MAXCALL · 그린스레드=base+GT_DEPTH)
    unsigned        sched_base;   // ★ 그린스레드 창이 시작하는 절대깊이(메인깊이+1) — E-Alloc P1
    // ★★★ **channel** (RFC-0009 3/3) — bounded FIFO 통신 채널. chrecv 는 empty 에서, chsend 는 full 에서
    //   green thread 의 yield 로 블록한다(sender/recver 가 오면 재개). 진행이 멈추면 데드락으로 잡는다.
    struct { vmv_t buf[VM_CHAN_CAP]; proven_size_t head, tail, count; } chans[VM_MAXCHAN];
    proven_size_t   nchan;
    proven_u64      gprogress;    // 채널 op 성공·태스크 완료마다 +1 — 데드락 감지용
    // ★★★ **job 테이블** (await) — `spawn <op>` 이 job 을 만들고 핸들을 준다. 태스크가 끝나면 결과를
    //   여기 담고 done 을 세운다. `await <h>` 는 done 까지 블록했다가 result 를 읽는다.
    struct { proven_u8 done; vmv_t result; } jobs[VM_MBOX];
    proven_size_t   njobs;
    // ★★ 2026-11-11 (W-20261111-0940 O1) — **참조 너머에 쓴 풀 값의 수.** 수를 돌려준 부름 뒤에 그 부름이 지은 상자 · 레코드를 돌려받는
    //   자리(rec_wm · bx_wm …)는 «값으로만 나갔으니 아무도 못 본다» 고 보았다 — 그런데 부름이 `mut_ref` 로 **부른 쪽의 칸에** option 이나
    //   레코드를 써 넣으면 그것이 남는다. 이 수가 부르기 전과 다르면 돌려받지 않는다(vm_pool_ref.low far_opt: VM 22 · 네이티브 47 이었다).
    proven_u64      refw;
    proven_array_t *diags;
} vm_ctx_t;

// ★★ 우편함 칸 다루기 (W-20261109-1749). 넣기 · 빼기 모두 쌓인 수와 상관없이 일정하다.
//   빼기는 어느 칸이든 된다(오라클은 앞이 아닌 것을 고른다). 넣기 전에 `vm_mbox_full` 로 센다.
static inline bool vm_mbox_full(const vm_ctx_t *vm) { return vm->nmbox >= VM_MBOX; }
static proven_size_t vm_mbox_push(vm_ctx_t *vm, proven_i32 box) {
    proven_u32 i;
    if (vm->mb_free) { i = vm->mb_free - 1; vm->mb_free = vm->mbox[i].ng; } else i = vm->mb_hw++;
    vm->mbox[i].box = box; vm->mbox[i].handler = 0; vm->mbox[i].nargs = 0; vm->mbox[i].job = -1;
    vm->mbox[i].ng = 0; vm->mbox[i].pg = vm->mb_tg; vm->mbox[i].seq = ++vm->mb_seq;
    if (vm->mb_tg) vm->mbox[vm->mb_tg - 1].ng = i + 1; else vm->mb_hg = i + 1;
    vm->mb_tg = i + 1;
    if (!vm->mb_scan) vm->mb_scan = i + 1;
    vm->mbox[i].nb = 0; vm->mbox[i].pb = 0;
    if (box >= 0 && (proven_size_t)box < VM_MAXREC) {
        vm->mbox[i].pb = vm->mb_tb[box];
        if (vm->mb_tb[box]) vm->mbox[vm->mb_tb[box] - 1].nb = i + 1; else vm->mb_hb[box] = i + 1;
        vm->mb_tb[box] = i + 1; vm->mb_nq[box]++;
    }
    vm->nmbox++;
    return i;
}
// ★★ 2026-11-10 (W-20261110-1548) — 수를 돌려준 부름 뒤에 그 부름이 지은 레코드를 돌려받을 때(rec_wm), **우편함에 메시지가 남았거나
//   메시지를 처리하는 중인 액터의 레코드는 돌려받지 않는다.** 정본 §10.5 (2) · (4): 그 메시지는 그 액터의 것이고 `schedule` 이 그
//   액터에게 배달한다 — 다음에 띄운 액터(§10.2: 새 인스턴스)가 같은 번호를 받아 그 메시지를 받으면 안 된다. 전엔 받았다:
//   `leave` 가 남긴 `add 1` 을 그다음 부름의 갓 띄운 액터가 `drain` 으로 받아 0 이 아니라 1 을 냈다(태그 네이티브도 같았다 —
//   빠른 경로의 `spawn send`(2a)를 짓다가 드러났다). 기록 docs/known-defects/pending-messages-reach-new-actor.md.
static void vm_rec_rewind(vm_ctx_t *vm, proven_size_t wm) {
    proven_size_t n = vm->nrecs;
    while (n > wm && n <= VM_MAXREC && !vm->mb_nq[n - 1] && !vm->mb_busy[n - 1] && !vm->mb_sync[n - 1]) n--;
    vm->nrecs = n;
}
static void vm_mbox_take(vm_ctx_t *vm, proven_size_t i) {
    proven_u32 ng = vm->mbox[i].ng, pg = vm->mbox[i].pg;
    if (vm->mb_scan == i + 1) vm->mb_scan = ng;   /* 훑을 자리가 빠지면 다음 칸부터 */
    if (pg) vm->mbox[pg - 1].ng = ng; else vm->mb_hg = ng;
    if (ng) vm->mbox[ng - 1].pg = pg; else vm->mb_tg = pg;
    proven_i32 box = vm->mbox[i].box;
    if (box >= 0 && (proven_size_t)box < VM_MAXREC) {
        proven_u32 nb = vm->mbox[i].nb, pb = vm->mbox[i].pb;
        if (pb) vm->mbox[pb - 1].nb = nb; else vm->mb_hb[box] = nb;
        if (nb) vm->mbox[nb - 1].pb = pb; else vm->mb_tb[box] = pb;
        vm->mb_nq[box]--;
    }
    vm->mbox[i].nargs = 0;                         /* 지운 칸 — GC 가 옛 인자를 보지 않는다 */
    vm->mbox[i].ng = vm->mb_free; vm->mb_free = (proven_u32)i + 1;
    if (--vm->nmbox == 0) { vm->mb_free = 0; vm->mb_hw = 0; vm->mb_scan = 0; }   /* 비면 처음부터 — 칸 번호가 작게 남는다 */
}
/* ★ §10.5 (4a) — 이 칸을 지금 배달해도 되는가: 태스크이거나, 쥔 것이 없는 액터의 **맨 앞** 메시지. */
static inline bool vm_mbox_ready(const vm_ctx_t *vm, proven_size_t i) {
    proven_i32 box = vm->mbox[i].box;
    if (box < 0 || (proven_size_t)box >= VM_MAXREC) return true;
    return !vm->mb_busy[box] && vm->mb_hb[box] == i + 1;
}
// ★ RFC-0132 P4e ① — 값의 손잡이에서 레코드로 가는 길은 이것 하나다(풀 안쪽 — 만들기 · 거두기 · 액터 — 은 풀을 바로 본다).
#define VM_RECV(vm, v) ((v).box >= 0 ? &(vm)->recs[(v).box] : (vmrec_t *)(void *)(v).p)

// ── borrow-stack helpers (dynamic EXCL) ───────────────────────────────────────
static vmbstk_t *bstk_find(vmframe_t *fr, proven_u8 slot, bool create) {
    for (proven_u8 i = 0; i < fr->nbstk; i++)
        if (fr->bstk[i].slot == slot) return &fr->bstk[i];
    if (!create || fr->nbstk >= VM_BSTK_SLOTS) return NULL;
    vmbstk_t *b = &fr->bstk[fr->nbstk++];
    b->slot = slot; b->n = 0;
    return b;
}
// owner read of a slot: unique (mut) borrows are invalidated, shared survive
static void bstk_owner_read(vmframe_t *fr, proven_u8 slot) {
    vmbstk_t *b = bstk_find(fr, slot, false);
    if (!b) return;
    proven_u8 w = 0;
    for (proven_u8 i = 0; i < b->n; i++)
        if (!(b->tags[i] & VM_BTAG_MUT)) b->tags[w++] = b->tags[i];
    b->n = w;
}
// owner write (rebind): every outstanding borrow is invalidated
static void bstk_owner_write(vmframe_t *fr, proven_u8 slot) {
    vmbstk_t *b = bstk_find(fr, slot, false);
    if (b) b->n = 0;
}
// use of a borrow: its tag must still be on the stack; a WRITE through it also
// invalidates everything pushed above it (they were derived later)
static bool bstk_use(vmframe_t *fr, proven_u8 slot, proven_u32 tag, bool write) {
    vmbstk_t *b = bstk_find(fr, slot, false);
    if (!b) return false;
    for (proven_u8 i = b->n; i-- > 0; ) {
        if ((b->tags[i] & ~VM_BTAG_MUT) == tag) {
            if (write) b->n = (proven_u8)(i + 1);
            else {   // read: invalidate mut borrows above this one
                proven_u8 w = (proven_u8)(i + 1);
                for (proven_u8 j = (proven_u8)(i + 1); j < b->n; j++)
                    if (!(b->tags[j] & VM_BTAG_MUT)) b->tags[w++] = b->tags[j];
                b->n = w;
            }
            return true;
        }
    }
    return false;
}

static const proven_u8 *vm_rel_bytes(const low_ir_t *ir, proven_size_t si);   // ★ RFC-0015 §6.3 — 주소를 품은 상수(아래)
static vmv_t vmv_int(proven_i64 x) { return (vmv_t){ .tag = VMV_INT, .i = x }; }
// ★★ RFC-0151 Q2 ㉠ (2026-10-22) — **128 비트 정수는 값 칸의 빈자리에 위 절반을 든다**: 정수 값은 `i` 만 쓰고 `n` 이 비어 있었다(늘 0).
//   그래서 칸 크기가 그대로이고, 64 비트 이하의 값은 위 절반이 0 인 채로 지나간다. 128 비트 값은 넓히기(`widen u128`) · 128 비트 상수
//   (`w128.make`) · 128 비트 셈만이 낸다 — 검사층이 다른 폭과 섞는 것을 막으므로(E-TYPE-WIDTH) 위 절반을 짐작할 자리가 없다.
#if defined(__SIZEOF_INT128__)
typedef unsigned __int128 vm_u128; typedef __int128 vm_i128;
static_assert(sizeof(proven_size_t) >= 8, "the upper half of a 128-bit integer lives in the 64-bit size slot");
static vmv_t vmv_w(vm_u128 v) { return (vmv_t){ .tag = VMV_INT, .i = (proven_i64)(proven_u64)v, .n = (proven_size_t)(proven_u64)(v >> 64) }; }
static vm_u128 vmv_wv(vmv_t v) { return ((vm_u128)(proven_u64)v.n << 64) | (proven_u64)v.i; }
// ★ RFC-0151 §9.4.1 (소유자 2026-10-24) — 16 바이트 칸 · 원소는 C 컴파일러의 `__int128` 과 같은 배치다: 작은 끝이 먼저(`big` 이면 뒤집는다).
//   64 비트 누산기로 16 바이트를 오가면 64 이상을 미는 시프트가 된다(정의되지 않은 동작 — 위 절반이 사라졌다). 그래서 여기 한 쌍으로 모은다.
static void vm_put16(proven_u8 *p, vmv_t v, bool be) { vm_u128 x = vmv_wv(v); for (int k = 0; k < 16; k++) p[be ? 15 - k : k] = (proven_u8)(x >> (8 * k)); }
static vmv_t vm_get16(const proven_u8 *p, bool be) { vm_u128 x = 0; for (int k = 16; k-- > 0; ) x = (x << 8) | p[be ? 15 - k : k]; return vmv_w(x); }
// 128 비트 십진 — 부호를 알면 `sgnd`. 네이티브 lw_fmt_w128 과 같은 글자.
static int vm_fmt128(char *out, proven_size_t cap, vm_u128 u, bool sgnd) {
    bool ng = sgnd && (vm_i128)u < 0; if (ng) u = (vm_u128)0 - u;
    char t[48]; int q = 47; t[q] = 0; do { t[--q] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);
    if (ng) t[--q] = '-';
    return low_bfmt(out, cap, "{}", proven_arg_cstr(t + q));
}
#endif
static double vmv_f(vmv_t v) { double d; memcpy(&d, &v.i, 8); return d; }
static vmv_t vmv_flt(double d) { vmv_t v = { .tag = VMV_FLT }; memcpy(&v.i, &d, 8); return v; }

// ★★★ **벡터 풀이 되감긴다** (RFC-0089 R2-2 · 단계 B, 2026-08-03).
//   벡터는 **값이지 자원이 아니다** — `owned vec` 이 E-VEC-QUAL 로 거절되는 바로 그 이유다.
//   그런데 VM 은 그것을 32칸 풀의 **상자**로 만들고 **아무도 돌려주지 않았다**: 루프 하나가
//   풀을 다 먹고 **33번째 반복에서 VM 만 죽었다**(빠른 경로는 벡터를 프레임의 값으로 두므로
//   300만 번도 돈다 — `docs/known-defects/vector-pool-exhausted-in-loop.md`).
//   ⇒ 프레임이 **자기 바닥**(`vec_base`)을 들고, **뒤로 가는 분기**(=루프)와 **반환**에서
//     살아 있는 것만 바닥으로 모은다(mark-compact). 살아 있음의 뿌리는 이 프레임의
//     **지역과 피연산자 스택**뿐이다 — 벡터가 다른 풀로 새면 그 전제가 깨지므로 **되감지 않는다.**
//   ☞ 되감기는 **답을 바꾸지 않는다**: 핸들은 프로그램이 볼 수 없는 것이고, 옮겨진 뒤에도
//     같은 레인이 같은 자리에 있다. 바뀌는 것은 **얼마나 오래 도는가** 하나뿐이다.
// ★★★★ **뿌리에서 n 바이트** (RFC-0112 D3). 못 주면 NULL — 부르는 쪽이 `none` 을 낸다.
static proven_u8 *vm_root_take(vm_ctx_t *vm, int root, proven_size_t n) {
    if (root == 0) {
        if (!vm->fixmem) {                      // 첫 호출 — 이 실행의 창 크기로 잡는다
            vm->fixcap = low_ir_fixed_bytes();
            vm->fixmem = (proven_u8 *)low_zalloc(vm->fixcap ? vm->fixcap : 1, 1);
            if (!vm->fixmem) return NULL;
        }
        if (n > vm->fixcap - vm->fixn) return NULL;
        proven_u8 *p = vm->fixmem + vm->fixn; vm->fixn += n;
        memset(p, 0, n); return p;
    }
    if (low_ir_target()->no_heap) return NULL;   // ★ 프리스탠딩엔 자라는 뿌리가 없다
    if (vm->hpn && n <= vm->hpcap[vm->hpcur] - vm->hpoff) {
        proven_u8 *p = vm->hpch[vm->hpcur] + vm->hpoff; vm->hpoff += n;
        memset(p, 0, n); return p;
    }
    // 되감은 뒤라면 이미 잡아 둔 다음 청크부터 다시 쓴다
    if (vm->hpcur + 1 < vm->hpn && n <= vm->hpcap[vm->hpcur + 1]) {
        vm->hpcur++; vm->hpoff = n;
        memset(vm->hpch[vm->hpcur], 0, n); return vm->hpch[vm->hpcur];
    }
    if (vm->hpn == vm->hpmax) {
        proven_size_t nm = vm->hpmax ? vm->hpmax * 2 : 16;
        proven_u8 **c2 = (proven_u8 **)low_realloc(vm->hpch, vm->hpmax * sizeof *c2, nm * sizeof *c2);   // ★ W-20261112-0207 — proven 힙
        if (!c2) return NULL;
        vm->hpch = c2;
        proven_size_t *k2 = (proven_size_t *)low_realloc(vm->hpcap, vm->hpmax * sizeof *k2, nm * sizeof *k2);
        if (!k2) return NULL;
        vm->hpcap = k2;
        proven_size_t *b2 = (proven_size_t *)low_realloc(vm->hpbase, vm->hpmax * sizeof *b2, nm * sizeof *b2);
        if (!b2) return NULL;
        vm->hpbase = b2;
        vm->hpmax = nm;
    }
    // ★ 되감긴 뒤의 남은 청크는 요청보다 작아서 못 쓴 것이다 — 뒤에 잇는다(순서는 논리 위치가 정한다).
    proven_size_t want = n > (proven_size_t)LOW_HEAP_CHUNK ? n : (proven_size_t)LOW_HEAP_CHUNK;
    proven_u8 *blk = (proven_u8 *)low_alloc(want);
    if (!blk) return NULL;
    // 지금 청크 뒤의 (작아서 못 쓴) 청크들은 버린다 — 논리 위치가 단조로워야 되감기가 선다.
    for (proven_size_t i = vm->hpcur + 1; i < vm->hpn; i++) low_free(vm->hpch[i]);
    proven_size_t i = vm->hpn ? vm->hpcur + 1 : 0;
    vm->hpch[i] = blk; vm->hpcap[i] = want;
    vm->hpbase[i] = i ? vm->hpbase[i - 1] + vm->hpcap[i - 1] : 0;
    vm->hpn = i + 1; vm->hpcur = i; vm->hpoff = n;
    memset(blk, 0, n); return blk;
}
static proven_size_t vm_root_mark(const vm_ctx_t *vm, int root) {
    if (root == 0) return vm->fixn;
    return vm->hpn ? vm->hpbase[vm->hpcur] + vm->hpoff : 0;
}
// ★ 논리 위치 `to` 로 되돌린다(`region` 블록의 끝). 청크는 **버리지 않는다** — 다시 쓴다.
static bool vm_root_reset(vm_ctx_t *vm, int root, proven_size_t to) {
    if (to > vm_root_mark(vm, root)) return false;
    if (root == 0) { vm->fixn = to; return true; }
    for (proven_size_t i = vm->hpn; i-- > 0; )
        if (to >= vm->hpbase[i]) { vm->hpcur = i; vm->hpoff = to - vm->hpbase[i]; return true; }
    vm->hpcur = 0; vm->hpoff = 0; return true;
}
static void vm_roots_free(vm_ctx_t *vm) {
    low_free(vm->fixmem);
    for (proven_size_t i = 0; i < vm->hpn; i++) low_free(vm->hpch[i]);
    low_free(vm->hpch); low_free(vm->hpcap); low_free(vm->hpbase);
}

static bool vm_vec_outside(const vm_ctx_t *vm, proven_size_t base) {
    #define VM_VEC_HIT(v) ((v).tag == VMV_VEC && (proven_size_t)(v).box >= base)
    if (vm->vec_pinned) return true;   // ★ RFC-0132 P4e — 네이티브의 lw_vec_pinned 와 같다
    for (proven_size_t i = 0; i < vm->bnw.n; i++)
        for (proven_size_t f = 0; f < vm->bnr[i].nfields; f++) if (VM_VEC_HIT(VM_F(vm->bnr[i], f))) return true;
    for (proven_size_t i = 0; i < vm->nbox; i++) if (VM_VEC_HIT(vm->boxes[i])) return true;
    for (proven_size_t i = 0; i < vm->nrecs; i++)
        for (proven_size_t f = 0; f < vm->recs[i].nfields; f++) if (VM_VEC_HIT(VM_F(vm->recs[i], f))) return true;
    for (proven_size_t i = 0; i < vm->nstk; i++)
        for (proven_size_t k = 0; k < vm->stks[i].n; k++) if (VM_VEC_HIT(vm->stks[i].items[k])) return true;
    for (proven_size_t i = 0; i < vm->nchan; i++)
        for (proven_size_t k = 0; k < vm->chans[i].count; k++)
            if (VM_VEC_HIT(vm->chans[i].buf[(vm->chans[i].head + k) % VM_CHAN_CAP])) return true;
    for (proven_u32 m = vm->mb_hg; m; m = vm->mbox[m - 1].ng)
        for (proven_u8 k = 0; k < vm->mbox[m - 1].nargs; k++) if (VM_VEC_HIT(vm->mbox[m - 1].args[k])) return true;
    for (proven_size_t i = 0; i < vm->njobs; i++) if (VM_VEC_HIT(vm->jobs[i].result)) return true;
    #undef VM_VEC_HIT
    return false;
}
// 되감기의 전제가 서는가 — 셋 다 **사실**이어야 한다(아니면 옛 규율 그대로 단조 증가한다).
static bool vm_vec_may_rewind(const vm_ctx_t *vm, proven_size_t base) {
    if (vm->nvec <= base) return false;      // 이 프레임이 만든 것이 없다 — 공짜로 빠진다
    if (vm->in_gsched) return false;         // 그린스레드들이 풀을 **공유**한다: 다른 흐름의 뿌리가 안 보인다
    return !vm_vec_outside(vm, base);
}
static void vm_vec_rewind(vm_ctx_t *vm, proven_size_t base,
                          vmv_t *locals, proven_size_t nloc, vmv_t *stack, proven_size_t sp) {
    if (!vm_vec_may_rewind(vm, base)) return;
    proven_i32 map[32];
    for (proven_size_t i = 0; i < 32; i++) map[i] = -1;
    proven_size_t top = base;
    for (proven_size_t old = base; old < vm->nvec; old++) {   // **오름차순** — 옮기는 자리는 늘 원래 자리 이하다
        bool live = false;
        for (proven_size_t i = 0; i < nloc && !live; i++)
            live = (locals[i].tag == VMV_VEC && (proven_size_t)locals[i].box == old);
        for (proven_size_t i = 0; i < sp && !live; i++)
            live = (stack[i].tag == VMV_VEC && (proven_size_t)stack[i].box == old);
        if (!live) continue;
        if (top != old) vm->vecs[top] = vm->vecs[old];
        map[old] = (proven_i32)top; top++;
    }
    for (proven_size_t i = 0; i < nloc; i++)
        if (locals[i].tag == VMV_VEC && (proven_size_t)locals[i].box >= base) locals[i].box = map[locals[i].box];
    for (proven_size_t i = 0; i < sp; i++)
        if (stack[i].tag == VMV_VEC && (proven_size_t)stack[i].box >= base) stack[i].box = map[stack[i].box];
    vm->nvec = top;
}
// 반환 — 콜리의 벡터는 콜리와 함께 죽는다. **돌려주는 벡터 하나**만 콜리의 바닥으로 내려온다
// (호출자의 문장이 그것을 쓰는 동안 산다). 레코드·박스 풀이 이미 쓰는 워터마크와 같은 규율이다.
static void vm_vec_ret(vm_ctx_t *vm, proven_size_t base, vmv_t *rv) {
    if (!vm_vec_may_rewind(vm, base)) return;
    if (rv->tag == VMV_VEC && (proven_size_t)rv->box >= base) {
        if ((proven_size_t)rv->box != base) vm->vecs[base] = vm->vecs[rv->box];
        rv->box = (proven_i32)base; vm->nvec = base + 1;
    } else {
        vm->nvec = base;
    }
}

// RFC-0052 S3 — 선언 폭의 표현 범위. NumericLattice.v 의 lo/hi 와 같은 정의.
// ★★ 2026-11-02 (W-20261102-0024) — 벡터의 한 자리 낱말을 레인마다(RFC-0040 D2 «산술 lift» · D8 «벡터의 넘침은 감는다»).
//   op: 'n' neg · 's' sqrt · 'a' abs · 'f' floor · 'c' ceil. 정수 레인의 abs(MIN) 은 MIN 으로 감고, floor · ceil 은 그대로,
//   sqrt 는 스칼라처럼 부동 전용이다. 부호 없는 레인의 neg 는 0 - x 로 감는다(벡터 `sub` 와 같다).
static bool vm_vec_un(vm_ctx_t *vm, vmv_t *v, char op);
static bool vm_vec_binm(vm_ctx_t *vm, vmv_t av, vmv_t bv, int sel, vmv_t *out);
static proven_u64 vm_vsat1(int op, proven_u64 x, proven_u64 y, proven_u8 esz, bool sg);

proven_i64 ity_lo(proven_u8 bits, bool sign) {
    if (!sign) return 0;
    return bits >= 64 ? INT64_MIN : -((proven_i64)1 << (bits - 1));
}
proven_i64 ity_hi(proven_u8 bits, bool sign) {
    if (bits >= 64) return sign ? INT64_MAX : -1;   // 무부호 64: 비트패턴 전체(아래 fits 가 처리)
    return sign ? ((proven_i64)1 << (bits - 1)) - 1 : ((proven_i64)1 << bits) - 1;
}
// 수학적 결과 r 이 (bits, sign) 에 표현 가능한가. 64비트 무부호는 전체 비트패턴이 유효하다.
static bool ity_fits(proven_i64 r, proven_u8 bits, bool sign) {
    if (bits >= 64) return sign ? true : true;      // 64비트는 래핑 전 값이 이미 64비트
    return r >= ity_lo(bits, sign) && r <= ity_hi(bits, sign);
}
// ★ W-20261115-0229 D1 (정본 §6.2.16 (1a-2)) — `narrow_wrap` 의 부동 원천: 소수부를 버린 참값을 2^64 로 나눈 나머지(정확히).
//   전엔 2^64 이상 · −2^63 미만을 끝값에 붙인 뒤 감았다 — 1e30 이 u8 에서 255 가 됐다(참값 1e30 mod 256 = 0). NaN · 무한대는 0.
//   비트에서 바로 센다: |t| ≥ 2^53 이면 t = M × 2^E(정수 M < 2^53) 이고 나머지는 (M << E) 의 아래 64 비트다. 네이티브의 lw_f2wrap 과 같은 식.
static proven_u64 vm_f2wrap(double d) {
    if (!(d == d) || d - d != 0.0) return 0;                 // NaN · ±무한대
    proven_u64 b; memcpy(&b, &d, sizeof b);
    int ex = (int)((b >> 52) & 0x7ff);
    if (ex < 1023) return 0;                                 // |d| < 1 — 버리면 0
    proven_u64 m = (b & 0xfffffffffffffull) | 0x10000000000000ull;
    int sh = ex - 1075;                                      // d = m × 2^sh
    proven_u64 r = sh >= 64 ? 0 : sh >= 0 ? m << sh : m >> -sh;
    return (b >> 63) ? (proven_u64)0 - r : r;
}
static proven_i64 ity_wrap(proven_i64 r, proven_u8 bits, bool sign) {
    if (bits >= 64) return r;
    proven_u64 m = ((proven_u64)1 << bits) - 1;
    proven_u64 v = (proven_u64)r & m;
    if (sign && (v & ((proven_u64)1 << (bits - 1)))) return (proven_i64)(v | ~m);   // 부호 확장
    return (proven_i64)v;
}
static proven_i64 ity_sat(proven_i64 r, proven_u8 bits, bool sign) {
    if (bits >= 64) return r;
    proven_i64 lo = ity_lo(bits, sign), hi = ity_hi(bits, sign);
    return r < lo ? lo : (r > hi ? hi : r);
}

static void vm_diag(proven_array_t *diags, const char *code, const char *msg) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = 0, .col = 0 };
    (void)proven_array_push(diags, &d);
}

// ★★★ **참조를 통과해 읽는다 — 그리고 통과할 때마다 빌림을 검사한다.**
//   (2026-07-19: 참조가 op 경계를 넘게 하는 조각. HANDOFF §5-2 가 "정직한 경계" 로 지목한 것.)
//
//   참조는 `{프레임 깊이, 슬롯, 세대, 태그}` 를 싣고 다니므로 **호출 경계를 넘어도 유효하다** —
//   빠져 있던 것은 참조 자체가 아니라, `field`/`index`/`len` 같은 **컨테이너 연산이 참조를
//   따라가지 않는다**는 것뿐이었다(그래서 "field access needs a record/view" 로 죽었다).
//
//   ★★★ **그리고 여기가 안전성이 사는 자리다.** 그냥 포인터로 낮췄다면 이 두 검사가 사라진다:
//     ① **세대**(dangling) — 참조가 자기 프레임보다 오래 살면 E-VM-DANGLING.
//     ② **빌림 스택**(readers-XOR-writer) — 충돌하는 접근이 있었으면 E-VM-EXCL.
//   `write` 를 정확히 넘겨야 ②가 제 일을 한다: 쓰기는 위의 빌림들을 무효화하고,
//   읽기는 그 위의 **가변** 빌림만 무효화한다(bstk_use).
//
//   ☞ 참조가 아니면 **그대로 돌려준다** — 그래서 호출부는 "참조일 수도 있다" 만 알면 된다.
static vmv_t vm_through(vm_ctx_t *vm, vmv_t v, bool write, bool *ok) {
    *ok = true;
    if (v.tag != VMV_REF) return v;
    vmframe_t *fr = &vm->frames[v.box];
    if (!fr->locs || fr->gen != (proven_u64)v.n) {
        vm_diag(vm->diags, "E-VM-DANGLING", "reference outlived its frame (use-after-return)");
        *ok = false; return v;
    }
    if (!bstk_use(fr, (proven_u8)(v.i & VM_REF_SLOT), VM_REF_TAG(v.i), write)) {
        vm_diag(vm->diags, "E-VM-EXCL",
                "borrow invalidated by a conflicting access (readers-XOR-writer)");
        *ok = false; return v;
    }
    // ★ 가변 접근인데 **공유 참조**로 왔다면 그것은 읽기 전용 위반이다.
    if (write && !(v.i & VM_REF_MUT)) {
        vm_diag(vm->diags, "E-VM-READONLY",
                "writing through a SHARED reference (`ref`) — take `mut_ref` to write");
        *ok = false; return v;
    }
    return fr->locs[v.i & VM_REF_SLOT];
}


// ★★★ **활성화 프레임** (RFC-0073 P1a, 2026-07-21) — 한 op 호출의 실행 상태.
//   지금은 vm_loop 의 C 지역(stack·sp·pc)에 흩어져 있어 호출이 곧 C 재귀가 된다(깊이가 C 스택에
//   갇힌다). 이 구조체로 묶어 두면, 다음 단계(P1b)에서 이걸 **힙의 명시적 스택**에 올려 C 재귀를
//   드라이버 루프로 바꿀 수 있다 — 그때 깊이가 힙으로 옮겨가 "자라는 스택" 이 된다.
//   ☞ P1a 는 **동작 불변**이다: act 를 C 지역으로 두고 vm_loop 은 여전히 재귀한다. 구조만 세운다.
typedef struct vm_act {
    struct vm_act      *parent;   // 호출자 프레임(NULL=이 드라이버의 진입). 자유 리스트도 이걸 잇는다.
    const low_ir_def_t *d;        // 실행 중인 op
    unsigned            pc;       // 다음 명령 위치(suspend/resume)
    unsigned            depth;    // 호출 깊이 — **ceiling 검사 전용**(더는 frames[] 색인이 아니다)
    proven_size_t       slot;     // ★ D3: 참조 추적 프레임 슬롯(frames[slot]). 그린스레드마다 유일 → 창 없음
    proven_size_t       sp;       // 피연산자 스택 포인터
    // ★ P1b: 이 프레임이 낸 **단순 호출**의 사후처리 상태(호출자에 저장, 반환 때 쓴다).
    proven_size_t       rec_wm, bs_wm, sk_wm, bx_wm;   // 레코드/비트셋/스택/박스 풀 워터마크(스칼라 반환 시 회수)
    proven_u64          refw_wm;                       // ★ 2026-11-11 — 그때의 vm->refw(다르면 돌려받지 않는다)
    proven_size_t       vec_base;   // ★ 이 프레임의 **벡터 풀 바닥**(RFC-0089 B) — 루프와 반환이 여기로 되감는다
    // ★ 그리고 나머지 풀의 바닥(F1) — 박스·레코드·스택·비트셋도 같은 규율로 되감긴다.
    proven_size_t       bx_base, rec_base, sk_base, bs_base;
    // ★ RFC-0132 T2b-2 — 틀 안 나열 자리(§13.2 ⓐ·ⓒ)의 바이트. 활성 레코드와 함께 자유 리스트로 되쓰이므로
    //   부를 때마다 malloc 하지 않는다(모자랄 때만 늘린다). 프레임이 살아 있는 동안만 쓰인다 — 밖으로 나가는 것은
    //   검사층이 막는다(E-LIT-ESCAPE).
    proven_u8          *lbuf;
    proven_size_t       lbuf_cap;
    long                sb_saved;   // ★ RFC-0135 S0 — 이 프레임에 들어오기 전의 스택 예산 사용량
    vm_win              win;        // ★ RFC-0132 P4e — 이 프레임의 틀 창(cap = 이 op 의 nwin)
    proven_size_t       wcap_alloc; //   창 칸을 위해 잡아 둔 수(자유 리스트로 되쓰이므로 줄이지 않는다)
    vmv_t               locals[VM_LOCALS];   // 지역 — 프레임에 인라인(힙 프레임이 호출을 넘어 산다)
    vmv_t               stack[VM_STACK];      // 피연산자 스택
} vm_act;

// vm_loop 결과: DONE(프레임 완료·값은 *ret) · CALL(단순 호출·out 으로 callee/cargs) · 에러는 false.
enum { VMOUT_DONE = 0, VMOUT_CALL = 1 };
static bool vm_loop(vm_ctx_t *vm, vm_act *a, vmv_t *ret, int *outcome,
                    const low_ir_def_t **out_callee, vmv_t *out_cargs);

// ★★★ **명시적 프레임 스택 — 힙에서 자라는 링크드 체인** (RFC-0073 P1b, 2026-07-21).
//   단순 호출(actor 아닌 일반 op)의 깊이가 이제 **C 스택이 아니라 힙의 프레임 체인**에 쌓인다.
//   ☞ **왜 배열이 아니라 체인인가**: 그린스레드들이 이 스택을 **공유**한다(중단된 A 의 프레임과
//     도는 B 의 프레임이 함께 산다). 배열을 realloc 로 키우면 **중단된 A 의 프레임이 이동**해
//     A 의 언어 지역·참조(frames[].locs)가 깨진다. 프레임을 **개별 malloc 해 부모 포인터로 잇고**
//     자유 리스트로 재활용하면 **절대 안 움직인다** — realloc 픽스업도, 별칭 재취득도 필요 없다.
static proven_size_t slot_alloc(vm_ctx_t *vm);   // ★ D3: 참조 프레임 슬롯(정의는 아래)
static void slot_free(proven_size_t s);
static vm_act *g_act_free;   // 자유 리스트(parent 로 잇는다) — 단일 스레드라 잠금 없음
static vm_act *act_alloc(void) {
    vm_act *a = g_act_free;
    if (a) g_act_free = a->parent;
    else { a = low_alloc(sizeof *a); if (a) { a->lbuf = NULL; a->lbuf_cap = 0; a->win.r = NULL; a->win.n = 0; a->win.cap = 0; a->wcap_alloc = 0; } }
    return a;
}
// ★ T2b-2 — 이 op 의 틀 안 나열 자리를 담을 만큼 버퍼를 늘린다(줄이지 않는다 — 다음 호출이 되쓴다).
static bool act_lbuf(vm_act *a, const low_ir_def_t *d) {
    if (d->lbuf_size <= a->lbuf_cap) return true;
    proven_u8 *nb = low_realloc(a->lbuf, a->lbuf_cap, d->lbuf_size);   // ★ W-20261112-0207 — proven 힙
    if (!nb) return false;
    a->lbuf = nb; a->lbuf_cap = d->lbuf_size;
    return true;
}
static void act_free(vm_act *a) { a->parent = g_act_free; g_act_free = a; }
// ★ RFC-0132 P4e — 이 op 의 틀 창을 연다(칸은 비어 있다 · 칸의 배열 바이트 버퍼는 자리와 함께 되쓰인다).
static bool act_win(vm_act *a, const low_ir_def_t *d) {
    if (d->nwin > a->wcap_alloc) {
        vmrec_t *nr = low_realloc(a->win.r, sizeof *nr * a->wcap_alloc, sizeof *nr * d->nwin);
        if (!nr) return false;
        for (proven_size_t i = a->wcap_alloc; i < d->nwin; i++) { nr[i].bytes = NULL; nr[i].bcap = 0; nr[i].nfields = 0; nr[i].xf = NULL; nr[i].xcap = 0; }
        a->win.r = nr; a->wcap_alloc = d->nwin;
    }
    a->win.n = 0; a->win.cap = d->nwin; return true;
}
// ★★★ **살아 있는 사슬은 하나가 아니다** (RFC-0089 후속 F1, 2026-08-04).
//
//   단계 B 의 벡터 되감기는 뿌리를 **현재 프레임의 지역과 피연산자 스택**으로 잡았다. 그런데
//   값은 그 프레임 밖으로도 나간다: `mut_ref` 로 **호출자의 지역에 써 넣을 수 있고**(G7
//   write-through), actor 핸들러는 **자기 사슬**을 따로 잡아 돈다(중첩 vm_exec). 그 자리들이
//   뿌리에서 빠지면 되감기는 회수가 아니라 **살아 있는 것을 밟는 일**이 된다.
//
//   ⇒ 드라이버가 자기 사슬의 **꼭대기 포인터를 등록**한다. 되감기는 등록된 사슬을 전부 훑는다.
//     (프레임은 개별 malloc 이라 안 움직인다 — 포인터를 들고 있어도 안전하다.)
#define VM_MAXCHAIN 64
static vm_act **g_chain[VM_MAXCHAIN];
static proven_size_t g_nchain;

// ★★★★ **유한 풀은 루프에서 마르지 않는다** (RFC-0089 후속 F1, 2026-08-04).
//
//   단계 B 가 벡터 풀에 되감기를 넣었고, **소크 게이트가 곧바로 다음 것을 잡았다**: 박스 풀
//   (option/result)은 용량 2× 에서 VM 만 죽는다(네이티브 빠른 경로는 option 을 (태그,값) 쌍으로
//   나르므로 풀이 아예 없다). 레코드·스택·비트셋도 같은 자리에 있다.
//
//   ☞ 벡터는 **잎**이었다(레인 배열뿐). 박스·레코드·스택은 **서로를 품는다** — 박스 안에 레코드
//     핸들이, 레코드 필드에 스택 핸들이 들어간다. 그래서 "새면 포기" 로는 안 되고 **전이 표시**가
//     필요하다: 뿌리에서 출발해 핸들을 따라가며 살아 있는 것을 표시하고, 그 다음 **압축**한다.
//
//   뿌리 = 등록된 **모든 활성 사슬**의 (지역 · 피연산자 스택). 그리고 프레임이 시작될 때의
//   바닥보다 **아래**는 손대지 않는다 — 그 아래는 호출자의 것이고, 그가 도는 동안 우리는 멈춰 있었다.
#define VM_PGC_MAXN 4096
typedef struct { proven_i32 *map; proven_size_t base, n; } vm_pmap_t;

static void vm_gc_mark(vm_ctx_t *vm, vmv_t v, vm_pmap_t *bx, vm_pmap_t *rc,
                       vm_pmap_t *sk, vm_pmap_t *bs, vm_pmap_t *vc);

static void vm_gc_mark_slot(vm_ctx_t *vm, vm_pmap_t *m, proven_i32 idx, vmv_t v,
                            vm_pmap_t *bx, vm_pmap_t *rc, vm_pmap_t *sk, vm_pmap_t *bs, vm_pmap_t *vc) {
    (void)v;
    if (idx < 0 || (proven_size_t)idx < m->base || (proven_size_t)idx >= m->n) return;
    if (m->map[idx] != -1) return;          // 이미 표시됨(순환도 여기서 멈춘다)
    m->map[idx] = -2;                        // -2 = 살아 있음(자리는 아직 안 정함)
    // 자식을 따라간다 — 이 풀이 무엇을 품는지는 풀마다 다르다.
    if (m == bx) vm_gc_mark(vm, vm->boxes[idx], bx, rc, sk, bs, vc);
    else if (m == rc) {
        for (proven_size_t f = 0; f < vm->recs[idx].nfields; f++)
            vm_gc_mark(vm, VM_F(vm->recs[idx], f), bx, rc, sk, bs, vc);
    } else if (m == sk) {
        for (proven_size_t k = 0; k < vm->stks[idx].n; k++)
            vm_gc_mark(vm, vm->stks[idx].items[k], bx, rc, sk, bs, vc);
    }
    // 비트셋·벡터는 **잎**이다(자식이 없다).
}

static void vm_gc_mark(vm_ctx_t *vm, vmv_t v, vm_pmap_t *bx, vm_pmap_t *rc,
                       vm_pmap_t *sk, vm_pmap_t *bs, vm_pmap_t *vc) {
    switch (v.tag) {
        case VMV_SOME: case VMV_OK:  vm_gc_mark_slot(vm, bx, v.box, v, bx, rc, sk, bs, vc); break;
        // ★ 뷰(`VMV_VIEW`)의 `.box` 는 **구조체 번호**다, 레코드 손잡이가 아니다 — 전엔 여기서 레코드로 보아 압축이 그 번호를 고쳐 썼다
        //   (docs/known-defects/gc-view-struct-index.md, 2026-10-25). 뷰는 풀을 안 쓴다.
        case VMV_REC:  vm_gc_mark_slot(vm, rc, v.box, v, bx, rc, sk, bs, vc); break;
        case VMV_STACK: vm_gc_mark_slot(vm, sk, v.box, v, bx, rc, sk, bs, vc); break;
        case VMV_BITSET: vm_gc_mark_slot(vm, bs, v.box, v, bx, rc, sk, bs, vc); break;
        case VMV_VEC:   vm_gc_mark_slot(vm, vc, v.box, v, bx, rc, sk, bs, vc); break;
        default: break;   // 정수·슬라이스·마스크·참조 …는 풀을 안 쓴다
    }
}

// 핸들 하나를 새 자리로 옮겨 적는다(압축이 정한 자리로).
static void vm_gc_fix(vmv_t *v, const vm_pmap_t *bx, const vm_pmap_t *rc,
                      const vm_pmap_t *sk, const vm_pmap_t *bs, const vm_pmap_t *vc) {
    const vm_pmap_t *m = NULL;
    switch (v->tag) {
        case VMV_SOME: case VMV_OK: m = bx; break;
        case VMV_REC: m = rc; break;   // ★ 뷰는 아니다 — 위 vm_gc_mark 의 주석
        case VMV_STACK: m = sk; break;
        case VMV_BITSET: m = bs; break;
        case VMV_VEC: m = vc; break;
        default: return;
    }
    if (v->box < 0 || (proven_size_t)v->box < m->base || (proven_size_t)v->box >= m->n) return;
    if (m->map[v->box] >= 0) v->box = m->map[v->box];
}

// ★ 등록된 모든 사슬의 뿌리에 f 를 먹인다(지역 · 피연산자 스택).
#define VM_FOR_ROOTS(FN) do { \
    for (proven_size_t ci_ = 0; ci_ < g_nchain; ci_++) { \
        if (!g_chain[ci_]) continue; \
        for (vm_act *a_ = *g_chain[ci_]; a_; a_ = a_->parent) { \
            for (proven_size_t li_ = 0; li_ < VM_LOCALS; li_++) FN(&a_->locals[li_]); \
            for (proven_size_t si_ = 0; si_ < a_->sp; si_++)     FN(&a_->stack[si_]); \
            for (proven_size_t wi_ = 0; wi_ < a_->win.n; wi_++) \
                for (proven_size_t wf_ = 0; wf_ < a_->win.r[wi_].nfields; wf_++) FN(&VM_F(a_->win.r[wi_], wf_)); \
        } \
    } } while (0)

// ★ RFC-0132 T2b-3b — make 번호 → 배열 칸을 가진 구조체 번호(없으면 -1).
static proven_i32 vm_mk_arr(vm_ctx_t *vm, proven_size_t mk) {
    if (!vm->mkarr) {
        vm->mkarr = low_alloc(sizeof(proven_i32) * (vm->ir->nmakes ? vm->ir->nmakes : 1));
        if (!vm->mkarr) return -1;
        for (proven_size_t i = 0; i < vm->ir->nmakes; i++) vm->mkarr[i] = -2;
    }
    if (mk >= vm->ir->nmakes) return -1;
    if (vm->mkarr[mk] == -2) {
        vm->mkarr[mk] = -1;
        for (proven_size_t s = 0; s < vm->ir->nstructs; s++) {
            if (!proven_u8str_view_eq(vm->ir->structs[s].name, vm->ir->makes[mk].type_name)) continue;
            for (proven_size_t q = 0; q < vm->ir->structs[s].nf; q++) if (vm->ir->structs[s].f[q].arrn) vm->mkarr[mk] = (proven_i32)s;
            break;
        }
    }
    return vm->mkarr[mk];
}
// ★ X-0083 — make 번호 → 그 레코드가 **값 구조체**인가(안에 들면 베낀다). actor 상태(정체가 있는 것) · `owned` 칸을 가진 것
//   (아핀 자원) · mmio/예약 블록은 값이 아니다 — 베끼지 않고 같은 것을 가리킨다.
static bool vm_mk_is_value(const vm_ctx_t *vm, proven_size_t mk) {
    if (mk >= vm->ir->nmakes) return false;
    for (proven_size_t s = 0; s < vm->ir->nstructs; s++) {
        const low_ir_struct_t *st = &vm->ir->structs[s];
        if (!proven_u8str_view_eq(st->name, vm->ir->makes[mk].type_name)) continue;
        if (st->is_actor_state || st->is_mmio || st->is_reserve) return false;
        for (proven_size_t q = 0; q < st->nf; q++) if (st->f[q].owned) return false;
        return true;
    }
    return false;
}
static bool vm_rec_arrays(vm_ctx_t *vm, vmrec_t *r);
// 안에 든 값 레코드를 새 자리로 베낀다(그 안의 레코드·배열 칸 바이트까지). 부른 쪽의 칸 값을 새 손잡이로 바꾼다.
// ★ RFC-0132 P4e — 창(w)에 자리가 있으면 거기, 없으면 풀. 손잡이를 *hv 에 적는다(풀이 찼으면 false — 진단은 부른 쪽).
static bool vm_rec_new(vm_ctx_t *vm, vm_win *w, vmrec_t **out, vmv_t *hv) {
    *hv = (vmv_t){ .tag = VMV_REC };
    if (w && w->n < w->cap) { vmrec_t *r = &w->r[w->n++]; *out = r; hv->box = -1; hv->p = (const proven_u8 *)(void *)r; return true; }
    if (vm->nrecs >= VM_MAXREC) return false;
    hv->box = (proven_i32)vm->nrecs; *out = &vm->recs[vm->nrecs++]; return true;
}
static inline bool vm_in_win(const vm_win *w, vmv_t v) {
    if (!w || !w->r || v.tag != VMV_REC || v.box >= 0) return false;
    const vmrec_t *r = (const vmrec_t *)(const void *)v.p; return r >= w->r && r < w->r + w->n;
}
static bool vm_rec_clone_w(vm_ctx_t *vm, vmv_t *v, int depth, vm_win *w) {
    if (v->tag != VMV_REC || (v->box >= 0 && (proven_size_t)v->box >= vm->nrecs)) return true;
    if (!vm_mk_is_value(vm, VM_RECV(vm, *v)->make_idx)) return true;
    if (depth > 16) { vm_diag(vm->diags, "E-VM-TYPE", "records nested too deep to copy"); return false; }
    vmrec_t *src = VM_RECV(vm, *v), *dst; vmv_t nv;
    if (!vm_rec_new(vm, w, &dst, &nv)) { vm_diag(vm->diags, "E-VM-RECPOOL", "the VM's record pool is exhausted while copying a nested struct"); return false; }
    if (!vm_rec_room(dst, src->nfields)) { vm_diag(vm->diags, "E-VM-OOM", "out of memory for a record's fields"); return false; }
    dst->make_idx = src->make_idx; dst->nfields = src->nfields;
    for (proven_size_t f = 0; f < src->nfields; f++) VM_F(*dst, f) = VM_F(*src, f);
    *v = nv;
    for (proven_size_t f = 0; f < dst->nfields; f++) if (!vm_rec_clone_w(vm, &VM_F(*dst, f), depth + 1, w)) return false;
    return vm_rec_arrays(vm, dst);
}
static bool vm_rec_clone(vm_ctx_t *vm, vmv_t *v, int depth) { return vm_rec_clone_w(vm, v, depth, NULL); }
// ★ RFC-0132 P4e — 나가는 길에서 풀로 올린다 · 돌려줄 때 되튐 창으로 · 받는 쪽이 제 창(없으면 풀)으로 · 남의 레코드 칸에 쓸 때.
static bool vm_promote(vm_ctx_t *vm, vmv_t *v) { return (v->tag == VMV_REC && v->box < 0) ? vm_rec_clone_w(vm, v, 1, NULL) : true; }
static bool vm_fw_ret(vm_ctx_t *vm, vm_win *w, vmv_t *v) {
    if (!vm_in_win(w, *v)) return true;
    if (!vm->bnw.r) { vm->bnw.r = vm->bnr; vm->bnw.cap = 17; }
    vm->bnw.n = 0; return vm_rec_clone_w(vm, v, 1, &vm->bnw);
}
static bool vm_fw_take(vm_ctx_t *vm, vm_win *w, vmv_t *v) { return vm_in_win(&vm->bnw, *v) ? vm_rec_clone_w(vm, v, 1, w) : true; }
static bool vm_fw_keep(vm_ctx_t *vm, vm_win *w, vmv_t target, vmv_t *v) {
    if (target.tag == VMV_REC && target.box < 0 && vm_in_win(w, target)) return true;
    if (v->tag == VMV_VEC && target.tag == VMV_REC && target.box < 0) vm->vec_pinned = true;
    return vm_promote(vm, v);
}
static const low_ir_sfield_t *vm_arr_field(const vm_ctx_t *vm, proven_i32 sx, proven_u8str_view_t name) {
    if (sx < 0) return NULL;
    const low_ir_struct_t *st = &vm->ir->structs[sx];
    for (proven_size_t q = 0; q < st->nf; q++) if (st->f[q].arrn && proven_u8str_view_eq(st->f[q].name, name)) return &st->f[q];
    return NULL;
}
// 값 v 의 바이트를 dst 에 베낀다 — 길이가 칸의 길이와 꼭 같아야 한다.
// ★ RFC-0150 §8-31 — 폭을 적은 열거의 칸: 바이트에는 갈래의 **번호**, 값에는 단위 전체의 **순번**. 이 두 함수가 그 경계다.
//   열거 칸이 아니면(ename 이 비면) 그대로 돌려준다. 짝이 없으면 false — 부르는 쪽이 멈춘다.
static bool vm_en_tonum(const low_ir_t *ir, const low_ir_sfield_t *sf, proven_u64 *x) {
    if (!sf->ename.size) return true;
    for (proven_u16 q = sf->elo; q < sf->ehi; q++) if ((proven_u64)ir->enum_tab_vi[q] == *x) { *x = (proven_u64)ir->enum_tab_num[q]; return true; }
    return false;
}
static bool vm_en_tovi(const low_ir_t *ir, const low_ir_sfield_t *sf, proven_u64 *x) {
    if (!sf->ename.size) return true;
    for (proven_u16 q = sf->elo; q < sf->ehi; q++) if ((proven_u64)ir->enum_tab_num[q] == *x) { *x = (proven_u64)ir->enum_tab_vi[q]; return true; }
    return false;
}
static bool vm_arr_copy(vm_ctx_t *vm, const low_ir_sfield_t *sf, vmv_t v, proven_u8 *dst) {
    proven_size_t need = (proven_size_t)sf->arrn * sf->arresz, have;
    if (v.tag == VMV_SLICE) have = v.n;
    else if (v.tag == VMV_VARRAY) have = v.n * (proven_size_t)v.box;
    else { vm_diag(vm->diags, "E-VM-TYPE", "an array field takes an array value"); return false; }
    if (have != need) { vm_diag(vm->diags, "E-VM-TYPE", "an array field takes exactly its length of elements"); return false; }
    memmove(dst, v.p, need);
    return true;
}
static vmv_t vm_arr_view(const low_ir_sfield_t *sf, proven_u8 *p) {
    if (sf->arrmeta & IR_ROW_BIT) {                      // ★ RFC-0155 §8-3 — 배열 안의 배열 칸: 줄의 나열과 같은 줄 보기(.box = 줄 바이트)
        proven_size_t rb = (proven_size_t)(((proven_u64)sf->arrmeta >> 32) & 0xffffffu);
        return (vmv_t){ .tag = VMV_VARRAY, .i = sf->arrmeta & (IR_ROW_BIT | 0xff | IR_FLT_BIT | IR_SGN_BIT | IR_ROWSUB_MASK), .p = p,
                        .n = rb ? (proven_size_t)sf->arrn * sf->arresz / rb : 0, .box = (proven_i32)rb };
    }
    if (sf->arresz == 1 && !(sf->arrmeta & (IR_FLT_BIT | IR_SGN_BIT))) return (vmv_t){ .tag = VMV_SLICE, .p = p, .n = sf->arrn };
    return (vmv_t){ .tag = VMV_VARRAY, .i = sf->arrmeta & (IR_FLT_BIT | IR_SGN_BIT), .p = p, .n = sf->arrn, .box = (proven_i32)sf->arresz };
}

static bool vm_rec_arrays(vm_ctx_t *vm, vmrec_t *r) {
    proven_i32 asx = vm_mk_arr(vm, r->make_idx);
    if (asx < 0) return true;
    const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
    proven_size_t tot = 0;
    for (proven_size_t q = 0; q < mk->nfields; q++) {
        const low_ir_sfield_t *sf = vm_arr_field(vm, asx, mk->fields[q]);
        if (sf) tot += (((proven_size_t)sf->arrn * sf->arresz) + 7u) & ~(proven_size_t)7u;
    }
    if (tot > r->bcap) {
        proven_u8 *nb = low_realloc(r->bytes, r->bcap, tot);   // ★ W-20261112-0207 — proven 힙(맞바꾼 버퍼도 제 bcap 을 든다)
        if (!nb) { vm_diag(vm->diags, "E-VM-OOM", "out of memory for a struct's array fields"); return false; }
        r->bytes = nb; r->bcap = tot;
    }
    proven_size_t off = 0;
    for (proven_size_t q = 0; q < mk->nfields; q++) {
        const low_ir_sfield_t *sf = vm_arr_field(vm, asx, mk->fields[q]);
        if (!sf) continue;
        if (!vm_arr_copy(vm, sf, VM_F(*r, q), r->bytes + off)) return false;
        VM_F(*r, q) = vm_arr_view(sf, r->bytes + off);
        off += (((proven_size_t)sf->arrn * sf->arresz) + 7u) & ~(proven_size_t)7u;
    }
    return true;
}

// ★★★ **네 풀을 함께 되감는다**(F1) — 표시는 전이적이고, 압축은 프레임 바닥 위에서만 일어난다.
//   답은 안 바뀐다: 핸들은 프로그램이 볼 수 없고, 옮겨진 뒤에도 같은 값이 같은 자리에 있다.
static void vm_pool_gc(vm_ctx_t *vm, const vm_act *a) {
    if (vm->in_gsched) return;              // 그린스레드가 돌면 다른 흐름의 뿌리가 안 보인다
    static proven_i32 mbx[VM_MAXBOX], mrc[VM_MAXREC], msk[VM_MAXSTK], mbs[VM_MAXBSET], mvc[32];
    vm_pmap_t bx = { mbx, a->bx_base, vm->nbox }, rc = { mrc, a->rec_base, vm->nrecs },
              sk = { msk, a->sk_base, vm->nstk }, bs = { mbs, a->bs_base, vm->nbset },
              vc = { mvc, a->vec_base, vm->nvec };
    if (bx.n <= bx.base && rc.n <= rc.base && sk.n <= sk.base &&
        bs.n <= bs.base && vc.n <= vc.base) return;      // 이 프레임이 만든 것이 없다 — 공짜
    vm_pmap_t *all[5] = { &bx, &rc, &sk, &bs, &vc };
    for (int q = 0; q < 5; q++)
        for (proven_size_t i = all[q]->base; i < all[q]->n; i++) all[q]->map[i] = -1;

    // ① 표시 — 뿌리에서 출발해 핸들을 따라간다.
    #define MARK_ONE(pv) vm_gc_mark(vm, *(pv), &bx, &rc, &sk, &bs, &vc)
    VM_FOR_ROOTS(MARK_ONE);
    #undef MARK_ONE
    //    바닥 **아래**의 것들도 뿌리다 — 그들이 위쪽 것을 품고 있을 수 있다(호출자가 만든 상자가
    //    우리 프레임에서 만든 레코드를 가리키는 경우: `set` 이 그렇게 쓴다).
    for (proven_size_t i = 0; i < bx.base; i++) vm_gc_mark(vm, vm->boxes[i], &bx, &rc, &sk, &bs, &vc);
    for (proven_size_t i = 0; i < rc.base; i++)
        for (proven_size_t f = 0; f < vm->recs[i].nfields; f++)
            vm_gc_mark(vm, VM_F(vm->recs[i], f), &bx, &rc, &sk, &bs, &vc);
    for (proven_size_t i = 0; i < sk.base; i++)
        for (proven_size_t k = 0; k < vm->stks[i].n; k++)
            vm_gc_mark(vm, vm->stks[i].items[k], &bx, &rc, &sk, &bs, &vc);
    for (proven_size_t i = 0; i < vm->nchan; i++)
        for (proven_size_t k = 0; k < vm->chans[i].count; k++)
            vm_gc_mark(vm, vm->chans[i].buf[(vm->chans[i].head + k) % VM_CHAN_CAP], &bx, &rc, &sk, &bs, &vc);
    for (proven_u32 m = vm->mb_hg; m; m = vm->mbox[m - 1].ng)
        for (proven_u8 k = 0; k < vm->mbox[m - 1].nargs; k++)
            vm_gc_mark(vm, vm->mbox[m - 1].args[k], &bx, &rc, &sk, &bs, &vc);
    for (proven_size_t i = 0; i < vm->njobs; i++)
        vm_gc_mark(vm, vm->jobs[i].result, &bx, &rc, &sk, &bs, &vc);
    // ★★ 2026-11-10 (W-20261110-1548) — 우편함에 메시지가 남았거나 메시지를 처리하는 중인 액터는 **살아 있다**(정본 §10.5 (2) · (4): `schedule`
    //   이 그 액터에게 배달한다). 아무 지역도 그 액터를 안 쥐어도 그렇다. 전엔 뿌리가 아니라서 압축이 그 자리를 다음 `spawn` 에 주었고, 새 액터가
    //   옛 액터의 메시지를 받았다(되풀이 안에서 비우지 않은 액터 — VM 과 태그 네이티브가 같이 틀렸다).
    for (proven_size_t i = rc.base; i < rc.n && i < VM_MAXREC; i++)
        if (vm->mb_nq[i] || vm->mb_busy[i] || vm->mb_sync[i]) vm_gc_mark_slot(vm, &rc, (proven_i32)i, (vmv_t){ .tag = VMV_REC, .box = (proven_i32)i }, &bx, &rc, &sk, &bs, &vc);

    // ② 자리 정하기 — 살아 있는 것에 **오름차순**으로 새 자리를 준다(옮기는 자리는 늘 원래 자리 이하).
    proven_size_t ntop[5];
    for (int q = 0; q < 5; q++) {
        proven_size_t top = all[q]->base;
        for (proven_size_t i = all[q]->base; i < all[q]->n; i++)
            if (all[q]->map[i] == -2) all[q]->map[i] = (proven_i32)top++;
        ntop[q] = top;
    }
    // ③ 옮기기
    for (proven_size_t i = bx.base; i < bx.n; i++) if (mbx[i] >= 0 && (proven_size_t)mbx[i] != i) vm->boxes[mbx[i]] = vm->boxes[i];
    for (proven_size_t i = rc.base; i < rc.n; i++) if (mrc[i] >= 0 && (proven_size_t)mrc[i] != i) {
        proven_u8 *ob = vm->recs[mrc[i]].bytes; proven_size_t oc = vm->recs[mrc[i]].bcap;   // ★ 배열 칸 버퍼는 맞바꾼다
        vmv_t *ox = vm->recs[mrc[i]].xf; proven_size_t oxc = vm->recs[mrc[i]].xcap;          // ★ 넘침 칸도(W-20261210-0931)
        vm->recs[mrc[i]] = vm->recs[i];
        vm->recs[i].bytes = ob; vm->recs[i].bcap = oc; vm->recs[i].xf = ox; vm->recs[i].xcap = oxc;
        // ★ 우편함의 인스턴스별 기록도 함께 옮긴다(자리는 늘 아래로 — 오름차순이면 덮을 것이 이미 옮겨졌거나 죽었다).
        const proven_size_t j_ = (proven_size_t)mrc[i];
        vm->mb_hb[j_] = vm->mb_hb[i]; vm->mb_tb[j_] = vm->mb_tb[i]; vm->mb_nq[j_] = vm->mb_nq[i]; vm->mb_busy[j_] = vm->mb_busy[i];
        vm->mb_holdg[j_] = vm->mb_holdg[i]; vm->mb_sync[j_] = vm->mb_sync[i]; vm->mb_syncg[j_] = vm->mb_syncg[i];
        vm->mb_holdg[i] = 0; vm->mb_sync[i] = 0; vm->mb_syncg[i] = 0;
        vm->mbox_depth[j_] = vm->mbox_depth[i];
        vm->mb_hb[i] = 0; vm->mb_tb[i] = 0; vm->mb_nq[i] = 0; vm->mb_busy[i] = 0; vm->mbox_depth[i] = 0;
    }
    for (proven_u32 m = vm->mb_hg; m; m = vm->mbox[m - 1].ng) {   // ★ 칸이 가리키는 인스턴스 번호
        const proven_i32 b_ = vm->mbox[m - 1].box;
        if (b_ >= 0 && (proven_size_t)b_ >= rc.base && (proven_size_t)b_ < rc.n && mrc[b_] >= 0) vm->mbox[m - 1].box = mrc[b_];
    }
    for (proven_size_t i = sk.base; i < sk.n; i++) if (msk[i] >= 0 && (proven_size_t)msk[i] != i) vm->stks[msk[i]]  = vm->stks[i];
    for (proven_size_t i = bs.base; i < bs.n; i++) if (mbs[i] >= 0 && (proven_size_t)mbs[i] != i) { vm->bsets[mbs[i]] = vm->bsets[i]; vm->bwid[mbs[i]] = vm->bwid[i]; }
    for (proven_size_t i = vc.base; i < vc.n; i++) if (mvc[i] >= 0 && (proven_size_t)mvc[i] != i) vm->vecs[mvc[i]]  = vm->vecs[i];

    // ④ 핸들 고쳐 쓰기 — 뿌리와, 옮겨진 것들의 자식.
    #define FIX_ONE(pv) vm_gc_fix((pv), &bx, &rc, &sk, &bs, &vc)
    VM_FOR_ROOTS(FIX_ONE);
    for (proven_size_t i = 0; i < ntop[0]; i++) FIX_ONE(&vm->boxes[i]);
    for (proven_size_t i = 0; i < ntop[1]; i++)
        for (proven_size_t f = 0; f < vm->recs[i].nfields; f++) FIX_ONE(&VM_F(vm->recs[i], f));
    for (proven_size_t i = 0; i < ntop[2]; i++)
        for (proven_size_t k = 0; k < vm->stks[i].n; k++) FIX_ONE(&vm->stks[i].items[k]);
    for (proven_size_t i = 0; i < vm->nchan; i++)
        for (proven_size_t k = 0; k < vm->chans[i].count; k++) FIX_ONE(&vm->chans[i].buf[(vm->chans[i].head + k) % VM_CHAN_CAP]);
    for (proven_u32 m = vm->mb_hg; m; m = vm->mbox[m - 1].ng)
        for (proven_u8 k = 0; k < vm->mbox[m - 1].nargs; k++) FIX_ONE(&vm->mbox[m - 1].args[k]);
    for (proven_size_t i = 0; i < vm->njobs; i++) FIX_ONE(&vm->jobs[i].result);
    #undef FIX_ONE

    vm->nbox = ntop[0]; vm->nrecs = ntop[1]; vm->nstk = ntop[2]; vm->nbset = ntop[3]; vm->nvec = ntop[4];
}

// ★ RFC-0132 P4e — 루프의 뒷걸음에서 틀 창을 압축한다(네이티브 lw_fw_gc 와 같은 규율 — 뿌리는 이 프레임의 지역과 피연산자 스택).
static void vm_fw_mark(vm_win *w, vmv_t v, signed char *mk) {
    if (!vm_in_win(w, v)) return;
    proven_size_t i = (proven_size_t)((const vmrec_t *)(const void *)v.p - w->r);
    if (mk[i]) return;
    mk[i] = 1;
    for (proven_size_t f = 0; f < w->r[i].nfields; f++) vm_fw_mark(w, VM_F(w->r[i], f), mk);
}
static void vm_fw_fix(vm_win *w, proven_size_t n0, vmv_t *v, const int *map) {
    if (v->tag != VMV_REC || v->box >= 0) return;
    const vmrec_t *r = (const vmrec_t *)(const void *)v->p; if (r < w->r || r >= w->r + n0) return;
    v->p = (const proven_u8 *)(void *)&w->r[map[r - w->r]];
}
static void vm_fw_gc(vm_act *a) {
    vm_win *w = &a->win; if (!w->n) return;
    signed char mk[64] = {0}; int map[64]; proven_size_t n0 = w->n;
    proven_size_t nloc = a->d->nlocals ? a->d->nlocals : 1;
    for (proven_size_t i = 0; i < nloc && i < VM_LOCALS; i++) vm_fw_mark(w, a->locals[i], mk);
    for (proven_size_t i = 0; i < a->sp; i++) vm_fw_mark(w, a->stack[i], mk);
    int top = 0; for (proven_size_t i = 0; i < n0; i++) map[i] = mk[i] ? top++ : -1;
    for (proven_size_t i = 0; i < n0; i++) if (map[i] >= 0 && (proven_size_t)map[i] != i) {
        vmrec_t *d = &w->r[map[i]]; proven_u8 *ob = d->bytes; proven_size_t oc = d->bcap; vmv_t *ox = d->xf; proven_size_t oxc = d->xcap;
        *d = w->r[i]; w->r[i].bytes = ob; w->r[i].bcap = oc; w->r[i].xf = ox; w->r[i].xcap = oxc;
    }
    for (proven_size_t i = 0; i < nloc && i < VM_LOCALS; i++) vm_fw_fix(w, n0, &a->locals[i], map);
    for (proven_size_t i = 0; i < a->sp; i++) vm_fw_fix(w, n0, &a->stack[i], map);
    for (proven_size_t i = 0; i < (proven_size_t)top; i++) for (proven_size_t f = 0; f < w->r[i].nfields; f++) vm_fw_fix(w, n0, &VM_F(w->r[i], f), map);
    w->n = (proven_size_t)top;
}

// 진입 프레임(및 그 위 단순 호출들)을 완주시키는 **드라이버**. 중첩 vm_exec(actor·메시지)는
// 자기 체인을 따로 잡아 돈다 — 프레임이 안 움직이니 서로 안 밟는다.
// ★ W-20261116-1135 — 값(레코드 · 창)을 배치 s 대로 outb 에 적는다. 안에 든 구조체 칸에서 스스로를 부른다.
static bool vm_encode_into(vm_ctx_t *vm, vmv_t v, const low_ir_struct_t *s, proven_u8 *outb) {
    for (proven_size_t i = 0; i < s->nf; i++) {
        // ★ W-20261116-1135 (BTS struct_layout 가 찾음) — **안에 든 구조체 칸**(정본 §6.2.13 (8) 「그런 칸으로 된 구조체」). 전엔 이 칸을
        //   수 칸으로 읽으려다 «encode needs integer fields» 로 멈췄다(검사는 통과 · VM · 네이티브 같이). 안의 값을 그 배치대로 그 자리에 적는다.
        if (s->f[i].sidx >= 0 && !s->f[i].arrn) {
            const low_ir_struct_t *is = &vm->ir->structs[s->f[i].sidx];
            vmv_t fv = { 0 }; bool got = false;
            if (v.tag == VMV_REC) {
                const vmrec_t *r = VM_RECV(vm, v);
                const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
                for (proven_size_t j = 0; j < r->nfields && !got; j++)
                    if (proven_u8str_view_eq(mk->fields[j], s->f[i].name)) { fv = VM_F(*r, j); got = true; }
            } else if (v.tag == VMV_VIEW) {
                const low_ir_struct_t *vs = &vm->ir->structs[v.box];
                for (proven_size_t j = 0; j < vs->nf && !got; j++)
                    if (proven_u8str_view_eq(vs->f[j].name, s->f[i].name) && vs->f[j].sidx >= 0)
                        { fv = (vmv_t){ .tag = VMV_VIEW, .p = v.p + vs->f[j].off, .n = vs->f[j].size, .box = (proven_i32)vs->f[j].sidx }; got = true; }
            }
            if (!got) { vm_diag(vm->diags, "E-VM-FIELD", "encode: value lacks a struct field"); return false; }
            if (!vm_encode_into(vm, fv, is, outb + s->f[i].off)) return false;
            continue;
        }
        proven_u64 x = 0;
        if (s->f[i].arrn) {                          // ★ T2b-3d ⓓ — 배열 칸은 그 바이트를 그 자리에 베낀다
            proven_size_t need = (proven_size_t)s->f[i].arrn * s->f[i].arresz;
            const proven_u8 *src = NULL;
            if (v.tag == VMV_REC) {
                const vmrec_t *r = VM_RECV(vm, v);
                const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
                for (proven_size_t j = 0; j < r->nfields && !src; j++)
                    if (proven_u8str_view_eq(mk->fields[j], s->f[i].name)) {
                        vmv_t fv = VM_F(*r, j);
                        proven_size_t have = fv.tag == VMV_SLICE ? fv.n : fv.tag == VMV_VARRAY ? fv.n * (proven_size_t)fv.box : 0;
                        if (have != need) { vm_diag(vm->diags, "E-VM-TYPE", "encode: an array field holds the wrong length"); return false; }
                        src = fv.p;
                    }
            } else if (v.tag == VMV_VIEW) {
                const low_ir_struct_t *vs = &vm->ir->structs[v.box];
                for (proven_size_t j = 0; j < vs->nf && !src; j++)
                    if (proven_u8str_view_eq(vs->f[j].name, s->f[i].name) && (proven_size_t)vs->f[j].arrn * vs->f[j].arresz == need)
                        src = v.p + vs->f[j].off;
            }
            if (!src) { vm_diag(vm->diags, "E-VM-FIELD", "encode: value lacks an array field of that length"); return false; }
            memmove(outb + s->f[i].off, src, need);
            continue;
        }
#if defined(__SIZEOF_INT128__)
        if (s->f[i].size == 16) {   // ★ RFC-0151 §9.4.1 — 16 바이트 칸: 값(레코드) 또는 바이트(뷰)에서 그대로
            vmv_t w = vmv_int(0); bool got16 = false;
            if (v.tag == VMV_REC) {
                const vmrec_t *r = VM_RECV(vm, v);
                const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
                for (proven_size_t j = 0; j < r->nfields && !got16; j++)
                    if (proven_u8str_view_eq(mk->fields[j], s->f[i].name)) { w = VM_F(*r, j); got16 = true; }
            } else if (v.tag == VMV_VIEW) {
                const low_ir_struct_t *vs = &vm->ir->structs[v.box];
                for (proven_size_t j = 0; j < vs->nf && !got16; j++)
                    if (proven_u8str_view_eq(vs->f[j].name, s->f[i].name) && vs->f[j].size == 16) { w = vm_get16(v.p + vs->f[j].off, vs->f[j].be); got16 = true; }
            }
            if (!got16) { vm_diag(vm->diags, "E-VM-FIELD", "encode: value lacks a 16-byte layout field"); return false; }
            vm_put16(outb + s->f[i].off, w, s->f[i].be);
            continue;
        }
#endif
        if (v.tag == VMV_REC) {
            const vmrec_t *r = VM_RECV(vm, v);
            const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
            bool found = false;
            for (proven_size_t j = 0; j < r->nfields && !found; j++)
                if (proven_u8str_view_eq(mk->fields[j], s->f[i].name)) {
                    vmv_t fv = VM_F(*r, j);
                    if (s->f[i].flt) {
                        if (fv.tag == VMV_FLT) x = ir_f_to_bits(vmv_f(fv), s->f[i].size);
                        else if (fv.tag == VMV_INT) x = ir_f_to_bits((double)fv.i, s->f[i].size);
                        else { vm_diag(vm->diags, "E-VM-TYPE", "encode: float field needs a number"); return false; }
                    } else if (fv.tag == VMV_INT) {
                        x = (proven_u64)fv.i;
                        if (!vm_en_tonum(vm->ir, &s->f[i], &x)) { vm_diag(vm->diags, "E-VM-TYPE", "an enum field holds no variant"); return false; }
                    } else {
                        vm_diag(vm->diags, "E-VM-TYPE", "encode needs integer fields"); return false;
                    }
                    found = true;
                }
            if (!found) { vm_diag(vm->diags, "E-VM-FIELD", "encode: record lacks a layout field"); return false; }
        } else if (v.tag == VMV_VIEW) {
            const low_ir_struct_t *vs = &vm->ir->structs[v.box];
            bool found = false;
            for (proven_size_t j = 0; j < vs->nf && !found; j++)
                if (proven_u8str_view_eq(vs->f[j].name, s->f[i].name)) {
                    const proven_u8 *p = v.p + vs->f[j].off;
                    if (vs->f[j].be) for (proven_u8 kk = 0; kk < vs->f[j].size; kk++) x = (x << 8) | p[kk];
                    else             for (proven_u8 kk = vs->f[j].size; kk-- > 0; ) x = (x << 8) | p[kk];
                    // ★ RFC-0150 §8-31 — 뷰의 번호를 갈래로 읽고 받는 배치의 번호로 다시 쓴다
                    if (!vm_en_tovi(vm->ir, &vs->f[j], &x) || !vm_en_tonum(vm->ir, &s->f[i], &x)) {
                        vm_diag(vm->diags, "E-VM-CAST", "the bytes under this enum field hold a number no variant has"); return false;
                    }
                    // re-normalize across differing float widths (f32 ⇄ f64)
                    if (s->f[i].flt && vs->f[j].flt && s->f[i].size != vs->f[j].size)
                        x = ir_f_to_bits(ir_bits_to_f(x, vs->f[j].size), s->f[i].size);
                    found = true;
                }
            if (!found) { vm_diag(vm->diags, "E-VM-FIELD", "encode: view lacks a layout field"); return false; }
        } else {
            vm_diag(vm->diags, "E-VM-TYPE", "encode needs a record/view");
            return false;
        }
        if (s->canon && s->f[i].flt) {   // ★ W-20261116-1800 D1 — 정규 부동: −0 → +0 · NaN → 한 꼴
            if (s->f[i].size == 4) { if ((x & 0x7f800000u) == 0x7f800000u && (x & 0x7fffffu)) x = 0x7fc00000u; else if (x == 0x80000000u) x = 0; }
            else { if ((x & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (x & 0xfffffffffffffull)) x = 0x7ff8000000000000ull; else if (x == 0x8000000000000000ull) x = 0; }
        }
        proven_u8 *p = outb + s->f[i].off;
        if (s->f[i].be) for (proven_u8 kk = s->f[i].size; kk-- > 0; ) { p[kk] = (proven_u8)x; x >>= 8; }
        else            for (proven_u8 kk = 0; kk < s->f[i].size; kk++) { p[kk] = (proven_u8)x; x >>= 8; }
    }
    return true;
}
static bool vm_exec(vm_ctx_t *vm, const low_ir_def_t *d,
                    const vmv_t *args, vmv_t *ret, unsigned depth) {
    // ★ 경계는 이 사슬의 ceiling 프레임(메인=VM_MAXCALL · 그린스레드=base+GT_DEPTH · 넘으면 값).
    if (depth >= vm->cur_ceiling) { vm_diag(vm->diags, "E-VM-DEPTH", "call depth limit exceeded"); return false; }
    if (!d->lowered)      { vm_diag(vm->diags, "E-VM-UNSUP", "op body is outside the S5 core"); return false; }
    vm_act *top = act_alloc();
    if (!top) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the call stack"); return false; }
    // ★ 이 사슬을 등록한다(F1) — 되감기가 **모든** 살아 있는 뿌리를 본다.
    proven_size_t chain_slot = g_nchain;
    // ★★★★★ **등록 못 하면 거절한다** (2026-08-30, WO-0150). 전엔 조용히 `chain_slot = -1` 로
    //   두고 계속 갔다 — 그러면 이 활성 사슬이 **되감기의 뿌리 목록에 없다**(RFC-0089 F1).
    //   되감기는 *"살아 있는 뿌리를 **전부** 본다"* 를 전제로 회수하므로, 안 보이는 뿌리는
    //   **살아 있는 값을 회수당할 수 있다.** 검사가 줄어드는 게 아니라 **틀릴 수 있는** 자리다.
    //   ⇒ 자르지 않고 거절한다. (실측 최고수위는 코퍼스에서 이 자리에 닿지 않는다.)
    if (g_nchain >= VM_MAXCHAIN) {
        vm_diag(vm->diags, "E-VM-CHAIN-LIMIT",
                "too many nested VM activations to register this one for rewind — refusing is the "
                "honest answer: an unregistered chain is invisible to reclamation, and a live value "
                "could be reclaimed under it");
        act_free(top);
        return false;
    }
    g_chain[g_nchain++] = &top; LOW_HWM("vm:rewind-chain", g_nchain, VM_MAXCHAIN);
    #define VM_CHAIN_LEAVE() do { if (chain_slot != (proven_size_t)-1 && g_nchain == chain_slot + 1) g_nchain = chain_slot; \
                                  else if (chain_slot != (proven_size_t)-1) g_chain[chain_slot] = NULL; } while (0)
    proven_size_t s0 = slot_alloc(vm);
    if (s0 == (proven_size_t)-1) { act_free(top); { VM_CHAIN_LEAVE(); return false; } }
    if (!act_lbuf(top, d) || !act_win(top, d)) { vm_diag(vm->diags, "E-VM-OOM", "out of memory for the frame's list literals"); act_free(top); { VM_CHAIN_LEAVE(); return false; } }
    // ★ RFC-0135 S0 · X-0084 — 틀 안 나열의 스택 예산(네이티브와 같은 수 · 같은 문구)
    long sb_entry = vm->sbytes;
    #define VM_SB_FAIL() do { vm_diag(vm->diags, "E-VM-STACK-BUDGET", "the list literals and struct values living on this call chain need more than the stack budget " \
                                      "(RFC-0135 · RFC-0132 P4e) — keep a recursion with local lists or structs shallow, or take them from an allocator"); } while (0)
    top->sb_saved = vm->sbytes;
    if ((d->lbuf_size || d->wbytes) && (vm->sbytes += (long)(d->lbuf_size + d->wbytes)) > vm->sbudget) {   // ★ P4e — 틀 창의 몫도(네이티브와 같은 수)
        VM_SB_FAIL(); vm->sbytes = sb_entry; slot_free(s0); act_free(top); { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; } }
    top->parent = NULL; top->d = d; top->pc = 0; top->depth = depth; top->sp = 0; top->slot = s0;
    top->vec_base = vm->nvec; top->bx_base = vm->nbox; top->rec_base = vm->nrecs;
    top->sk_base = vm->nstk; top->bs_base = vm->nbset;
    memset(top->locals, 0, sizeof top->locals);
    for (proven_size_t i = 0; i < d->nparams; i++) top->locals[i] = args[i];
    vm->frames[top->slot].locs = top->locals; vm->frames[top->slot].gen = ++vm->gcount; vm->frames[top->slot].nbstk = 0;
    for (;;) {
        vmv_t rv = vmv_int(0);
        int outcome = VMOUT_DONE; const low_ir_def_t *callee = NULL; vmv_t cargs[VM_LOCALS];
        bool ok = vm_loop(vm, top, &rv, &outcome, &callee, cargs);
        if (!ok) {   // 에러 — 이 드라이버의 체인을 전부 걷고 실패 전파
            while (top) { vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
                          vm_act *p = top->parent; act_free(top); top = p; }
            { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; }
        }
        if (outcome == VMOUT_CALL) {
            // ★ 2026-11-26 (known-defects/unlowered-op-call-gives-zero) — 낮추지 못한 op(본문이 없다)을 부르면 멈춘다. vm_exec 는 이 검사를
            //   하는데 드라이버의 부름(RFC-0073 P1b)은 하지 않아 빈 프레임을 돌려 0 을 받았다: `--check ok` · `t1() = 0`.
            if (!callee->lowered) {
                vm_diag(vm->diags, "E-VM-UNSUP", "this call reaches an op whose body could not be lowered (see the E-IR-UNSUP above) — it does not run");
                while (top) { vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
                              vm_act *p = top->parent; act_free(top); top = p; }
                { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; }
            }
            unsigned nd = top->depth + 1;
            vm_act *fc = (nd >= vm->cur_ceiling) ? NULL : act_alloc();
            proven_size_t sc = fc ? slot_alloc(vm) : (proven_size_t)-1;
            if (nd >= vm->cur_ceiling) vm_diag(vm->diags, "E-VM-DEPTH", "call depth limit exceeded");
            else if (!fc || sc == (proven_size_t)-1) vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the call stack");
            if (!fc || sc == (proven_size_t)-1) {   // 깊이 초과(값) 또는 OOM — 체인을 걷고 실패
                if (fc) act_free(fc);
                while (top) { vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
                              vm_act *p = top->parent; act_free(top); top = p; }
                { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; }
            }
            if (!act_lbuf(fc, callee) || !act_win(fc, callee)) {
                vm_diag(vm->diags, "E-VM-OOM", "out of memory for the frame's list literals");
                act_free(fc); slot_free(sc);
                while (top) { vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
                              vm_act *p = top->parent; act_free(top); top = p; }
                { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; }
            }
            fc->parent = top; fc->d = callee; fc->pc = 0; fc->depth = nd; fc->sp = 0; fc->slot = sc;
            fc->vec_base = vm->nvec; fc->bx_base = vm->nbox; fc->rec_base = vm->nrecs;
            fc->sk_base = vm->nstk; fc->bs_base = vm->nbset;
            memset(fc->locals, 0, sizeof fc->locals);
            for (proven_size_t i = 0; i < callee->nparams; i++) fc->locals[i] = cargs[i];
            vm->frames[sc].locs = fc->locals; vm->frames[sc].gen = ++vm->gcount; vm->frames[sc].nbstk = 0;
            fc->sb_saved = vm->sbytes;
            if ((callee->lbuf_size || callee->wbytes) && (vm->sbytes += (long)(callee->lbuf_size + callee->wbytes)) > vm->sbudget) {
                VM_SB_FAIL(); vm->frames[sc].locs = NULL; vm->frames[sc].gen = 0; slot_free(sc); act_free(fc);
                while (top) { vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
                              vm_act *p = top->parent; act_free(top); top = p; }
                { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; }
            }
            top = fc;   // 호출자는 자기 호출 pc 에 멈춰 있다 — 콜리가 DONE 이면 값 얹고 재개
        } else {   // VMOUT_DONE — 이 프레임 완료
            vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
            vm_act *done = top; top = top->parent;
            if (top) vm->sbytes = done->sb_saved;   // ★ RFC-0135 S0 — 이 프레임의 틀 안 나열을 예산에서 뺀다
            // ★ RFC-0132 P4e — 틀 창의 레코드를 돌려주면 되튐 창으로 베끼고, 부른 쪽이 제 창(없으면 풀)으로 옮긴다(네이티브와 같은 두 걸음).
            if (!vm_fw_ret(vm, &done->win, &rv) || (top && !vm_fw_take(vm, top->d->nwin ? &top->win : NULL, &rv))) {
                act_free(done);
                while (top) { vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
                              vm_act *p = top->parent; act_free(top); top = p; }
                { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; } }
            vm_vec_ret(vm, done->vec_base, &rv);   // ★ 벡터 풀 되감기(RFC-0089 B) — 콜리의 벡터는 콜리와 함께 죽는다
            if (!top) { *ret = rv; vm->sbytes = done->sb_saved; act_free(done); { VM_CHAIN_LEAVE(); return true; } }   // 진입 프레임이 끝났다
            // 스칼라 반환이면 콜리가 만든 레코드/박스 풀을 회수(호출 때 저장한 워터마크로).
            if ((rv.tag == VMV_INT || rv.tag == VMV_FLT) && vm->refw == top->refw_wm) {
                vm_rec_rewind(vm, top->rec_wm); vm->nbset = top->bs_wm; vm->nstk = top->sk_wm; vm->nbox = top->bx_wm;
            }
            if (top->sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow");
                act_free(done);
                while (top) { vm->frames[top->slot].locs = NULL; vm->frames[top->slot].gen = 0; slot_free(top->slot);
                              vm_act *p = top->parent; act_free(top); top = p; }
                { vm->sbytes = sb_entry; VM_CHAIN_LEAVE(); return false; } }
            top->stack[top->sp++] = rv;
            top->pc++;   // 호출 명령 다음으로 재개
            act_free(done);
        }
    }
}

// ══ green thread — 코루틴 스케줄러 (RFC-0009 2/3, VM 오라클 전용) ═══════════════════
// ★★★ 각 실행 단위(태스크·메시지)가 자기 ucontext 스택에서 vm_exec 한다. `yield` 는 스케줄러로
//   swapcontext(중단); 스케줄러가 오라클 계획대로 ready gthread 를 골라 재개한다. 협조적(한 번에
//   하나, OS 스레드 하나 — 경합 없음). 네이티브는 yield=no-op(오라클이 순서 무관을 증명한 것만 통과).
//   ★ frame 충돌 회피: gthread gi 는 base depth gi*GT_DEPTH 에서 돈다(태스크 재귀 < GT_DEPTH 전제).
//   makecontext 는 포인터 인자를 못 넘기므로(이식성) 전역으로 넘긴다 — vm 은 static·단일 스레드다.
// ★★★ **동적 그린스레드 백킹** (E-Alloc P3, 2026-07-21) — 상한을 없앤다.
//   전엔 gthr·frames·스택이 VM_GTHR(=16) 고정 배열이라, 동시에 16개 넘게 **막히면** 거절했다.
//   ⇒ 이 넷을 **성장하는 파일 스코프 백킹**으로 뺀다: vm 은 static·단일 스레드라 파일 스코프가
//     안전하고, `--test` 오라클이 vm 을 memset 으로 재사용해도 백킹은 **고수위로 살아남아**
//     반복마다 새지 않는다(never-free, 프로세스 종료 시 회수). vm->frames/gthr 는 이 백킹을 가리킨다.
//   ☞ frames realloc 은 배열을 옮기지만 **안전**하다: 참조는 절대깊이(.box) **인덱스**라 이동에
//     무관하고, 성장은 스케줄러 refill 시점(모든 그린스레드가 블록 지점에 있어 vmframe_t* 를 안
//     쥔 때)에만 일어난다. 블록 지점(chsend/chrecv/yield/await)은 stack·chans 만 만진다.
struct gthr_s;   // 전방(아래 헬퍼가 vm_ctx_t 정의 뒤에 오므로 태그는 이미 보인다)
static char        **g_gt_stk;      // [g_gthr_cap] 각각 GT_STK 바이트(malloc)
static vmframe_t    *g_frames;      static proven_size_t g_frames_cap;   // 프레임 수
static struct gthr_s *g_gthr_pool;  static proven_size_t g_gthr_cap;     // 그린스레드 슬롯 수
static proven_size_t *g_ready;      // [g_gthr_cap] 스케줄러 runnable 목록
static vm_ctx_t   *g_gt_vm;
static proven_size_t g_gt_idx;
static bool        g_gt_err;

// 백킹이 need_slots 그린스레드를 담도록 보장(필요하면 성장). vm->frames/gthr 를 백킹에 물린다.
// memset 후에도 매번 부른다 — vm 의 포인터 필드가 0 이 되므로 다시 물려야 한다.
static bool vm_conc_ensure(vm_ctx_t *vm, proven_size_t need_slots) {
    if (need_slots > g_gthr_cap) {
        proven_size_t nc = g_gthr_cap ? g_gthr_cap : VM_GTHR;
        while (nc < need_slots) nc *= 2;
        proven_size_t nframes = VM_MAXCALL + nc * GT_DEPTH + 2;
        // ★ W-20261112-0207 — proven 힙. 하나씩 키우고 그 자리에서 적는다 — 전엔 넷을 다 받은 뒤에 적어, 뒤의 하나가 실패하면 앞의 것이
        //   옮겨진 채(옛 포인터는 이미 풀렸다) 남았다.
        vmframe_t *nf = low_realloc(g_frames, g_frames_cap * sizeof *nf, nframes * sizeof *nf);
        if (!nf) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        memset((char *)nf + g_frames_cap * sizeof *nf, 0, (nframes - g_frames_cap) * sizeof *nf);
        g_frames = nf; g_frames_cap = nframes;
        struct gthr_s *ng = low_realloc(g_gthr_pool, g_gthr_cap * sizeof *ng, nc * sizeof *ng);
        if (!ng) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        g_gthr_pool = ng;
        proven_size_t *nr = low_realloc(g_ready, g_gthr_cap * sizeof *nr, nc * sizeof *nr);
        if (!nr) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        g_ready = nr;
        char **ns = low_realloc(g_gt_stk, g_gthr_cap * sizeof *ns, nc * sizeof *ns);
        if (!ns) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        g_gt_stk = ns;
        memset((char *)ng + g_gthr_cap   * sizeof *ng, 0, (nc - g_gthr_cap) * sizeof *ng);
        // 그린스레드 스택(GT_STK 바이트) — 자리마다 한 번 받고 돌려주지 않는다(되쓰인다) · 그래서 풀이 아니라 힙이다(풀은 돌려받는 것을 되돌릴 때 값을 한다)
        for (proven_size_t i = g_gthr_cap; i < nc; i++) { ns[i] = NULL; }
        for (proven_size_t i = g_gthr_cap; i < nc; i++) { ns[i] = low_alloc(GT_STK); if (!ns[i]) { vm_diag(vm->diags, "E-VM-OOM", "out of memory allocating a green-thread stack"); return false; } }
        g_gthr_cap = nc;
    }
    vm->frames = g_frames; vm->gthr = g_gthr_pool;   // memset 후 재연결
    return true;
}

// ★★★ **참조 프레임 슬롯 할당기** (RFC-0073 D3, 2026-07-21) — 참조를 깊이가 아니라 **슬롯**으로
//   인코딩하려고, frames[] 를 slot 으로 색인하고 프레임마다 유일한 슬롯을 준다. ⇒ 그린스레드가
//   깊이-창을 안 겹쳐 쓰려고 base 를 벌릴 필요가 없다(창 제거). 자유 리스트로 재활용, 넘치면 성장.
static proven_size_t *g_slot_free; static proven_size_t g_slot_free_n, g_slot_hw, g_slot_free_cap;
static proven_size_t slot_alloc(vm_ctx_t *vm) {
    if (g_slot_free_n > 0) return g_slot_free[--g_slot_free_n];
    proven_size_t s = g_slot_hw;
    if (s >= g_frames_cap) {   // 참조 프레임 풀을 키운다(frames[])
        proven_size_t nc = g_frames_cap ? g_frames_cap * 2 : 256;
        while (nc <= s) nc *= 2;
        vmframe_t *nf = low_realloc(g_frames, g_frames_cap * sizeof *nf, nc * sizeof *nf);   // ★ W-20261112-0207 — proven 힙
        if (!nf) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the reference-frame pool"); return (proven_size_t)-1; }
        memset((char *)nf + g_frames_cap * sizeof *nf, 0, (nc - g_frames_cap) * sizeof *nf);
        g_frames = nf; g_frames_cap = nc; vm->frames = g_frames;
    }
    // 자유 리스트는 **독립적으로** 크기 관리한다(frames[] 는 vm_conc_ensure 도 키우므로 따로다).
    if (g_slot_hw + 1 > g_slot_free_cap) {
        proven_size_t nc = g_slot_free_cap ? g_slot_free_cap * 2 : 256;
        while (nc < g_slot_hw + 1) nc *= 2;
        proven_size_t *nsf = low_realloc(g_slot_free, g_slot_free_cap * sizeof *nsf, nc * sizeof *nsf);
        if (!nsf) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the slot free-list"); return (proven_size_t)-1; }
        g_slot_free = nsf; g_slot_free_cap = nc;
    }
    g_slot_hw = s + 1;
    return s;
}
static void slot_free(proven_size_t s) { g_slot_free[g_slot_free_n++] = s; }

// ★★★ **restart 슈퍼비전** (RFC-0009 D4 · 정본 §10.2 (4)~(7)). 액터 핸들러를 부르고, **패닉**하면(계약 위반 ·
//   경계 검사는 아니다 — RFC-0019 §6.5) 그 인스턴스의 **상태를 처음으로** 돌리고 같은 메시지를 **다시 처리**한다.
//   `max N` 번까지 · `always` 는 상한 4096 · `never` 는 0. 다 쓰면 실패를 그대로 돌려준다(위로 넘긴다).
//   ★★ 2026-11-09 (W-20261109-1922 · 소유자 «추천 A»): 기다리는 `send` 만이 아니라 **`drain` · `schedule` 로 배달된
//     메시지도** 여기를 지난다 — 전에는 그 갈래가 `vm_exec` 를 바로 불러 패닉이 프로그램을 끝냈다. 그 액터 앞으로
//     **밀린 메시지는 건드리지 않는다**(RFC-0009 §8-6 = A): 다시 세운 액터가 차례대로 처리한다.
static bool vm_actor_exec(vm_ctx_t *vm, const low_ir_def_t *h, const vmv_t *cargs, vmv_t *rv, unsigned depth) {
    proven_size_t diag_base = vm->diags->len;
    bool ok = vm_exec(vm, h, cargs, rv, depth);
    if (ok || !h->is_actor || h->nparams == 0 || cargs[0].tag != VMV_REC
        || (proven_size_t)cargs[0].box >= VM_MAXREC) return ok;
    proven_size_t sidx = h->param_sidx[0];
    if (sidx >= vm->ir->nstructs || !vm->ir->structs[sidx].failure_policy) return ok;
    const low_ir_struct_t *ast = &vm->ir->structs[sidx];
    bool was_panic = false;
    for (proven_size_t di = diag_base; di < vm->diags->len; di++)
        if (strcmp(PROVEN_ARRAY_GET(vm->diags, low_diag_t, di)->code, "E-VM-PANIC") == 0) { was_panic = true; break; }
    if (!was_panic) return ok;
    proven_i64 maxr = ast->failure_policy == 1 ? ast->failure_max        // restart max N
                    : ast->failure_policy == 3 ? 4096 : 0;               // always(상한)·never
    for (proven_i64 att = 0; att < maxr && !ok; att++) {
        vmrec_t *r = &vm->recs[cargs[0].box];
        for (proven_size_t f = 0; f < r->nfields; f++) VM_F(*r, f) = vmv_int(0);  // 자기 상태만 초기화
        vm->diags->len = diag_base;   // 패닉 진단을 걷는다(재시작했으므로)
        ok = vm_exec(vm, h, cargs, rv, depth);
    }
    return ok;
}

static void gthr_trampoline(void) {
    vm_ctx_t *vm = g_gt_vm;
    proven_size_t gi = g_gt_idx;
    struct gthr_s *g = &vm->gthr[gi];
    vmv_t cargs[VM_LOCALS]; proven_u8 base = 0;
    if (g->box >= 0) cargs[base++] = (vmv_t){ .tag = VMV_REC, .box = g->box };
    for (proven_u8 x = 0; x < g->nargs; x++) cargs[base + x] = g->args[x];
    vmv_t rv = { .tag = VMV_NONE };   // ★ 2026-12-16 (소유자 5-A) — 실행이 실패하면 rv 가 비어 있는 채 아래 vm_promote 가 읽었다(MSan)
    if (!vm_actor_exec(vm, &vm->ir->defs[g->handler], cargs, &rv, g->base)) g_gt_err = true;   // ★ 창 시작 = g->base (메인 위)
    vm->gthr[gi].state = 4;   // 완료 — uc_link(sched_ctx) 로 자동 복귀
    // ★ job 결과를 담고 await 하던 태스크를 깨운다(완료가 awaiter 를 runnable 로).
    if (vm->gthr[gi].job >= 0) {
        proven_size_t jid = (proven_size_t)vm->gthr[gi].job;
        if (!vm_promote(vm, &rv)) g_gt_err = true;   // ★ RFC-0132 P4e — 되튐 창은 다음 부름이 덮는다
        vm->jobs[jid].result = rv; vm->jobs[jid].done = 1; vm->gprogress++;
        for (proven_size_t q = 0; q < vm->ngthr; q++)
            if (vm->gthr[q].state == 6 && vm->gthr[q].blk_job == (proven_i32)jid) vm->gthr[q].state = 2;
    }
    // ★★★ **cancel_on_error** (SC4) — 이 자식이 **오류 result** 로 끝났고 취소 스코프면, 형제(안 시작·블록)를
    //   취소한다: done 처리하고 그 오류를 job result 로 채운다(await 하면 오류가 보인다 — 표면화는 await 로).
    if (g_cancel_scope && rv.tag == VMV_ERR) {
        for (proven_size_t q = 0; q < vm->ngthr; q++) {
            if (q == gi) continue;
            if (vm->gthr[q].state == 1 || vm->gthr[q].state == 5 || vm->gthr[q].state == 6) {
                vm->gthr[q].state = 4;   // 취소 → done(스케줄러가 건너뛴다; 블록된 코루틴은 버린다)
                if (vm->gthr[q].job >= 0) {
                    proven_size_t cj = (proven_size_t)vm->gthr[q].job;
                    vm->jobs[cj].result = rv; vm->jobs[cj].done = 1;
                    for (proven_size_t w = 0; w < vm->ngthr; w++)
                        if (vm->gthr[w].state == 6 && vm->gthr[w].blk_job == (proven_i32)cj) vm->gthr[w].state = 2;
                }
            }
        }
    }
}

// ★★★ 2026-11-11 (O7) — 이 액터를 **다른 흐름이 쥐고 멈춰 있는가**(vm_ctx_t.mb_holdg 의 ★). 쥔 그린스레드가 지금 돌고 있으면(state 3)
//   그것은 부른 사슬이다 — 재진입은 지금처럼 바로 부른다. 그린스레드 밖(0)이 쥔 것도 부른 사슬이다(스케줄러는 그 안에서만 돈다).
static bool vm_actor_busy(const vm_ctx_t *vm, proven_i32 box) {
    if (box < 0 || (proven_size_t)box >= VM_MAXREC || !vm->in_gsched) return false;
    proven_u32 h = vm->mb_busy[box] ? vm->mb_holdg[box] : 0;
    if (h && h <= vm->ngthr && vm->gthr[h - 1].state != 3) return true;
    h = vm->mb_sync[box] ? vm->mb_syncg[box] : 0;
    if (h && h <= vm->ngthr && vm->gthr[h - 1].state != 3) return true;
    return false;
}
static void vm_actor_wake(vm_ctx_t *vm, proven_i32 box) {
    for (proven_size_t w = 0; w < vm->ngthr; w++)
        if (vm->gthr[w].state == 7 && vm->gthr[w].blk_box == box) vm->gthr[w].state = 2;
}
// 전역 메일박스를 **코루틴 스케줄러**로 비운다(quiescence 까지). yield 가 있으면 진짜 인터리빙.
// ★ 우편함의 칸 q0 을 그린스레드 하나로 옮긴다(액터 메시지면 그 액터를 «쥔» 것으로 적는다). 메모리를 못 늘리면 false.
static bool vm_gabsorb(vm_ctx_t *vm, proven_size_t q0) {
    proven_size_t gi = (proven_size_t)-1;
    if (vm->ngthr < g_gthr_cap) { gi = vm->ngthr++; }
    else {
        // 가득: 먼저 끝난 자리(state 4)를 재활용한다(메모리를 안 늘리고 흔한 경우를 흡수).
        for (proven_size_t q = 0; q < vm->ngthr; q++) if (vm->gthr[q].state == 4) { gi = q; break; }
        // ★★★ **가득 + 다 바쁨 → 성장한다**(E-Alloc P3). 상한이 없다 — 동시에 막힌 태스크가
        //   수천이어도 백킹을 키워 담는다. 오직 **메모리**만 못 늘리면(OOM) 멈춘다(정직한 실패).
        //   ☞ realloc 이 frames 를 옮겨도 안전: 참조는 절대깊이 인덱스라 이동 무관, 여기(refill)는
        //     모든 그린스레드가 블록 지점에 있어 vmframe_t* 를 안 쥔 때다.
        if (gi == (proven_size_t)-1) {
            if (!vm_conc_ensure(vm, g_gthr_cap + 1)) return false;
            gi = vm->ngthr++;
        }
    }
    struct gthr_s *g = &vm->gthr[gi];
    g->box = vm->mbox[q0].box; g->handler = vm->mbox[q0].handler; g->nargs = vm->mbox[q0].nargs;
    g->job = vm->mbox[q0].job;
    // ★ 창 시작 = sched_base + slot*GT_DEPTH. **슬롯 인덱스**로 정한다(재활용해도 창이 서로소).
    // ★★★ **그린스레드는 메인 사슬 깊이(sched_base)부터 센다** (RFC-0073, 2026-07-21).
    //   D3(슬롯 참조)로 프레임 창은 사라졌지만, **깊이 카운터**는 메인이 멈춘 자리부터
    //   이어야 네이티브와 정확히 맞는다: 네이티브의 협조적(peer=1) 태스크는 메인 스레드에서
    //   lw_depth 를 메인 체인 위로 이어 센다. gi*GT_DEPTH 창 오프셋은 없앤다(슬롯이 대신한다).
    g->base = vm->sched_base;
    for (proven_u8 x = 0; x < g->nargs; x++) g->args[x] = vm->mbox[q0].args[x];
    g->state = 1;   // 새로 시작
    g->hold = 0;
    if (g->box >= 0 && (proven_size_t)g->box < VM_MAXREC) { g->hold = 1; vm->mb_busy[g->box] = 1; vm->mb_holdg[g->box] = (proven_u32)gi + 1; }
    vm_mbox_take(vm, q0);
    return true;
}
// ★★★ §10.5 (4a) — 끝난 그린스레드가 쥐었던 액터를 푼다. 그 액터에 남은 메시지가 있으면 다음 채우기가 맨 앞을 넣는다.
static void vm_grelease(vm_ctx_t *vm) {
    for (proven_size_t q = 0; q < vm->ngthr; q++) {
        struct gthr_s *g = &vm->gthr[q];
        if (!g->hold || (g->state != 4 && g->state != 0)) continue;
        g->hold = 0; vm->mb_busy[g->box] = 0; vm->mb_holdg[g->box] = 0;
        vm_actor_wake(vm, g->box);
        if (vm->mb_nq[g->box] && vm->nwake < VM_MAXREC) vm->mb_wake[vm->nwake++] = (proven_u32)g->box;
    }
}
// ★★★ §10.5 (4a) — 채우기. 배달해도 되는 칸(태스크 · 쥔 것 없는 액터의 맨 앞)을 **도착 순서대로** 그린스레드로 옮긴다.
//   보는 것은 ① 풀린 액터의 맨 앞 ② 지난 채우기 뒤에 새로 온 칸 — 둘을 도착 번호로 합친다. 앞에 남은 칸은
//   전부 쥔 액터의 것이라(그 액터가 풀리면 ① 이 된다) 다시 훑지 않는다.
static bool vm_grefill(vm_ctx_t *vm) {
    vm_grelease(vm);
    proven_u32 nw = vm->nwake; vm->nwake = 0;
    proven_u32 w[VM_MAXREC > 64 ? 64 : VM_MAXREC], *wv = w;   /* 풀린 액터의 맨 앞 칸 + 1 — 보통 하나 */
    proven_u32 *heap = (nw > (sizeof w / sizeof w[0])) ? low_alloc(nw * sizeof *heap) : NULL;
    if (heap) wv = heap; else if (nw > (sizeof w / sizeof w[0])) return false;
    proven_u32 n = 0;
    for (proven_u32 k = 0; k < nw; k++) {
        proven_i32 b = (proven_i32)vm->mb_wake[k];
        if (vm->mb_busy[b] || !vm->mb_hb[b]) continue;
        proven_u32 h = vm->mb_hb[b], j = n++;
        while (j > 0 && vm->mbox[wv[j - 1] - 1].seq > vm->mbox[h - 1].seq) { wv[j] = wv[j - 1]; j--; }   /* 도착 순서로 */
        wv[j] = h;
    }
    proven_u32 cur = vm->mb_scan, wi = 0;
    bool ok = true;
    while (ok && (cur || wi < n)) {
        proven_size_t q;
        if (wi < n && (!cur || vm->mbox[wv[wi] - 1].seq < vm->mbox[cur - 1].seq)) q = wv[wi++] - 1;   /* 같으면 새 쪽(같은 칸) */
        else { q = cur - 1; cur = vm->mbox[q].ng; }
        if (!vm_mbox_ready(vm, q)) continue;
        ok = vm_gabsorb(vm, q);
    }
    vm->mb_scan = cur;   /* 다 훑었으면 0 — 남은 것은 모두 쥔 액터의 것 */
    low_free(heap);
    return ok;
}
static bool vm_gsched(vm_ctx_t *vm, unsigned base_depth) {
    bool prev = vm->in_gsched; vm->in_gsched = true;
    // ★★★ **그린스레드 창은 메인의 살아있는 프레임 위에서 시작한다** (E-Alloc P1, 2026-07-21).
    //   메인이 depth D 에서 task_group 을 만나면 frames[0..D] 가 살아있다 — 그린스레드가 base 0
    //   부터 돌면 그것을 덮어, task_group 후 메인 지역의 참조가 댕글링으로 **오판**된다(실측 발산).
    //   ⇒ sched_base = D+1. 그린스레드 slot 은 sched_base + slot*GT_DEPTH 에서 돈다(겹침 없음).
    unsigned prev_ceiling = vm->cur_ceiling;
    vm->sched_base = base_depth;
    g_gt_err = false;
    volatile proven_size_t rr = 0;   // round-robin 커서(기본 pick) — volatile: 아래에서 문맥이 되돌아온다. -O2 가 레지스터에 두면 되돌아올 때 옛 값이 된다(-Wclobbered)
    for (;;) {
        // 1) mbox 의 대기 항목을 gthread 슬롯으로 흡수(도착 순서). 새로 온 것도 다음 라운드에 흡수.
        // ★★★ **게으른 재활용**: 상한 전엔 새 자리, **가득 찼을 때만** 끝난 자리(state 4)를 쓴다 (2026-07-21).
        //   ☞ 전엔 `ngthr < VM_GTHR` 만 봐 가득 차면 끝난 자리를 **안 재활용**했다 — 그래서 상한을
        //     넘겨 사는 태스크(실측: consumer 를 상한 절반 넘게 먼저 spawn)가 조용히 **데드락으로
        //     오진**됐다. 네이티브도 같은 결함이었다 — 둘을 같은 규율로 맞춘다.
        //   ☞ **게으르게** 하는 이유: 상한 전엔 새 자리를 써 슬롯 배정을 안 흔든다 ⇒ 상한 미만
        //     프로그램의 인터리빙 열거가 **불변**이다(재활용이 슬롯 인덱스를 바꾸면 오라클이 세는
        //     수가 달라진다). 재활용은 **정말 가득 찼을 때만** 개입한다.
        if (!vm_grefill(vm)) { vm->ngthr = 0; vm->in_gsched = prev; vm->cur_ceiling = prev_ceiling; return false; }
        // 2) **runnable**(새·자발중단) gthread 를 모아 오라클 계획대로 하나 고른다. 채널 블록(5)은 제외 —
        //   그 태스크는 채널 op 성공이 깨워야만 runnable 이 된다(스케줄러가 막힌 태스크를 헛돌리지 않는다).
        proven_size_t *ready = g_ready, nready = 0;   // ★ 동적(g_gthr_cap 만큼) — E-Alloc P3
        for (proven_size_t i = 0; i < vm->ngthr; i++)
            if (vm->gthr[i].state == 1 || vm->gthr[i].state == 2) ready[nready++] = i;
        if (nready == 0) {
            // ★ refill 이 mbox 를 **항상** 비운다(자리가 모자라면 성장 — E-Alloc P3). 그래서 여기서
            //   nmbox 가 남는 일은 없다: runnable 도 없고 남은 건 블록뿐이면 그건 **진짜 데드락**이다.
            //   (전엔 상한 초과를 데드락과 구분해 E-VM-CONC-CAP 을 냈지만, 상한이 사라져 그 경우가 없다.)
            for (proven_size_t i = 0; i < vm->ngthr; i++)
                if (vm->gthr[i].state == 7) {
                    vm_diag(vm->diags, "E-VM-DEADLOCK",
                            "the scheduler is stuck — a waiting `send` waits for an actor that another task holds, and that task "
                            "waits too (two flows wait on each other: A's message sends to B while B's sends to A). No interleaving "
                            "completes. Use `try send` to learn that the actor is busy instead of waiting, or `spawn send`");
                    vm->ngthr = 0; vm->in_gsched = prev; vm->cur_ceiling = prev_ceiling; return false;
                }
            for (proven_size_t i = 0; i < vm->ngthr; i++)
                if (vm->gthr[i].state == 5 || vm->gthr[i].state == 6) {
                    vm_diag(vm->diags, "E-VM-DEADLOCK",
                            "the scheduler is stuck — every remaining task is blocked on a channel "
                            "(a `chrecv` on an empty channel or `chsend` on a full one) and none can wake "
                            "another. This is a real deadlock, not a tool limit: no interleaving completes");
                    vm->ngthr = 0; vm->in_gsched = prev; vm->cur_ceiling = prev_ceiling; return false;
                }
            break;   // quiescence
        }
        // ★ 기본 pick 은 **round-robin** — 블록된(방금 yield 한) 태스크만 계속 고르면 진짜 진행 못 하는
        //   프로그램도 막힌다(consumer 먼저 두면 chrecv 에서 영원히). rr 로 돌려 sender 에게도 차례를 준다.
        //   오라클이 계획을 준 자리(prefix)에서는 계획이 이긴다 — 그래야 인터리빙을 체계적으로 연다.
        proven_size_t pick;
        if (g_sched_step < SCHED_MAXSTEP) {
            g_sched_sizes[g_sched_step] = (proven_u16)nready;
            if (g_sched_step < g_sched_plan_len) {
                proven_size_t ch = (proven_size_t)g_sched_plan[g_sched_step];
                pick = (ch < nready) ? ch : (rr % nready);
            } else {
                pick = rr % nready;   // 계획 밖 — round-robin
            }
            g_sched_step++;
        } else {
            pick = rr % nready;
        }
        rr++;
        proven_size_t gi = ready[pick];
        struct gthr_s *g = &vm->gthr[gi];
        vm->cur_gthr = gi;
        // ★ 이 그린스레드를 돌리기 전에 ceiling 을 그 창으로 맞춘다(재개든 새로든 매번 — 사이에 다른
        //   그린스레드가 자기 ceiling 을 세워놨을 수 있다). 창을 넘으면 형제 프레임을 덮는다.
        vm->cur_ceiling = VM_MAXCALL;   // ★ 그린스레드도 메인과 같은 한계(창 없음 — D3 슬롯 참조)
        long sch_sb_ = vm->sbytes;      // ★ RFC-0135 S0 — 그린스레드마다 제 예산 사용량(네이티브와 같다)
        if (g->state == 1) {                       // 새로 시작 — makecontext
            g->sb = vm->sbudget - LOW_SBUDGET_GT;
            getcontext(&g->ctx);
            g->ctx.uc_stack.ss_sp = g_gt_stk[gi];
            g->ctx.uc_stack.ss_size = GT_STK;
            g->ctx.uc_link = &vm->sched_ctx;
            g->state = 3;
            g_gt_vm = vm; g_gt_idx = gi;
            makecontext(&g->ctx, gthr_trampoline, 0);
            vm->sbytes = g->sb; swapcontext(&vm->sched_ctx, &g->ctx); g->sb = vm->sbytes;
        } else {                                    // state==2 중단 → 재개
            g->state = 3;
            vm->sbytes = g->sb; swapcontext(&vm->sched_ctx, &g->ctx); g->sb = vm->sbytes;
        }
        vm->sbytes = sch_sb_;
        if (g_gt_err) { vm->ngthr = 0; vm->in_gsched = prev; vm->cur_ceiling = prev_ceiling; return false; }
    }
    vm_grelease(vm);
    vm->ngthr = 0; vm->in_gsched = prev; vm->cur_ceiling = prev_ceiling;
    return true;
}

// ★★ RFC-0151 — 128 비트 정수의 낱말 하나를 돈다. 돌려주는 값: -1 이 낱말은 128 비트가 아니다(평소 길로) · 0 멈춤(진단을 냈다) · 1 끝.
//   뜻은 64 비트 판과 같다: 넘치면 멈춤 · `wrap_*` 감기 · `sat_*` 포화 · `chk_*` 값으로 · `div` 는 0 쪽으로 자르고 `mod` 는 제수의 부호 ·
//   시프트는 폭(128) 이상이면 멈춤 · 부호 있는 오른쪽 시프트는 산술.
static bool vm_is_w128(const low_ir_ins_t *in) {
    if (in->w == IRW_MK128) return true;
    if (in->w == IRW_CAST) return (in->a & 0xff) == 16 || (in->a & IR_SRC_W128);
    switch (in->w) {
        case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_MOD: case IRW_NEG:
        case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        case IRW_BAND: case IRW_BOR: case IRW_BXOR: case IRW_BNOT: case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
        case IRW_ROTL: case IRW_ROTR: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ: case IRW_BSWAP:
            return (in->a & IR_TY_KNOWN) && (in->a & 0xff) == 128 && !(in->a & IR_TY_FLT);
        default: return false;
    }
}
static int vm_w128_step(vm_ctx_t *vm, const low_ir_ins_t *in, vmv_t *stack, proven_size_t *spp) {
#if defined(__SIZEOF_INT128__)
    proven_size_t sp = *spp;
    const vm_u128 UMAX = ~(vm_u128)0;
    const vm_i128 IMAX = (vm_i128)(UMAX >> 1), IMIN = -IMAX - 1;
    #define W128_BOX(val_) do { if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted"); return 0; } \
        vm->boxes[vm->nbox] = (val_); stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ }; } while (0)
    if (in->w == IRW_MK128) {
        if (sp < 1 || stack[sp - 1].tag != VMV_INT) return 0;
        stack[sp - 1] = vmv_w(((vm_u128)(proven_u64)in->a << 64) | (proven_u64)stack[sp - 1].i);
        return 1;
    }
    if (in->w == IRW_CAST) {
        if (sp < 1) return 0;
        vmv_t v = stack[--sp];
        const bool src_w = (in->a & IR_SRC_W128) != 0, src_sg = (in->a & IR_SRC_SGN) != 0;
        if ((in->a & 0xff) == 0) {   // → f64 (IR_CAST_F32 면 f32 — 한 번에 반올림한다)
            if (v.tag != VMV_INT) return 0;
            vm_u128 u = vmv_wv(v);
            if (in->a & IR_CAST_F32) stack[sp++] = vmv_flt(src_sg ? (double)(float)(vm_i128)u : (double)(float)u);
            else stack[sp++] = vmv_flt(src_sg ? (double)(vm_i128)u : (double)u);
            if ((in->a & IR_CAST_NARROW) && isinf(vmv_f(stack[sp-1]))) { vm_diag(vm->diags, "E-VM-CAST", IR_NARROW_F32_MSG); return 0; }   // ★ §8-15 — 128 비트 정수가 f32 를 넘친다
            *spp = sp; return 1;
        }
        // 원천의 참값을 부호 있는 129 비트로 본다: (음수인가, 크기)
        bool neg = false; vm_u128 mag = 0, raw = 0;
        if (v.tag == VMV_FLT) {
            double dv = vmv_f(v);
            if (!(dv == dv) || dv >= 3.4028236692093846e38 || dv <= -1.7014118346046923e38) { vm_diag(vm->diags, "E-VM-CAST", "value does not fit the target width"); return 0; }
            neg = dv < 0; mag = (vm_u128)(neg ? -dv : dv); raw = neg ? (vm_u128)0 - mag : mag;
        } else if (v.tag == VMV_INT) {
            if (src_w) raw = vmv_wv(v);
            else raw = src_sg ? (vm_u128)(vm_i128)v.i : (vm_u128)(proven_u64)v.i;   // 64 비트 원천 — 부호를 늘리거나 0 을 채운다
            neg = src_sg && (vm_i128)raw < 0;
            mag = neg ? (vm_u128)0 - raw : raw;
        } else { vm_diag(vm->diags, "E-VM-TYPE", "cast needs a scalar"); return 0; }
        const proven_u8 nb = (proven_u8)((in->a & 0xff) * 8);
        const bool nsign = (in->a & IR_SGN_BIT) != 0;
        // 대상의 범위: 부호 없음 [0, 2^nb − 1] · 부호 있음 [−2^(nb−1), 2^(nb−1) − 1]
        const vm_u128 hi = nsign ? (nb >= 128 ? (vm_u128)IMAX : (((vm_u128)1 << (nb - 1)) - 1)) : (nb >= 128 ? UMAX : (((vm_u128)1 << nb) - 1));
        const vm_u128 lomag = nsign ? (nb >= 128 ? (vm_u128)IMAX + 1 : ((vm_u128)1 << (nb - 1))) : 0;   // 음수 쪽 크기 한도
        const bool fits = neg ? (nsign && mag <= lomag) : (mag <= hi);
        vm_u128 out;
        if (fits) out = raw;
        else if (in->a & IR_POL_CHK) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; *spp = sp; return 1; }
        else if (in->a & IR_POL_WRAP) out = raw;   // 아래 비트를 남긴다(아래에서 폭으로 자른다)
        else if (in->a & IR_POL_SAT) out = neg ? (nsign ? (vm_u128)0 - lomag : 0) : hi;
        else {
            vm_diag(vm->diags, (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-CAST",
                    (in->a & IR_POL_PROVEN) ? "interval analysis claimed this narrowing always fits, but it did not"
                                            : "value does not fit the target width (use narrow_wrap / narrow_sat / narrow_try)");
            return 0;
        }
        vmv_t r;
        if (nb >= 128) r = vmv_w(out);
        else {   // 64 비트 이하 — 폭으로 자르고 부호를 늘린 64 비트 칸
            proven_u64 m = nb >= 64 ? ~0ull : ((1ull << nb) - 1), lo = (proven_u64)out & m;
            if (nsign && nb < 64 && (lo >> (nb - 1)) & 1ull) lo |= ~m;
            r = vmv_int((proven_i64)lo);
        }
        if (fits && (in->a & IR_POL_CHK)) { W128_BOX(r); *spp = sp; return 1; }
        stack[sp++] = r; *spp = sp; return 1;
    }
    const bool sg = (in->a & IR_TY_SIGNED) != 0;
    // 하나를 받는 낱말
    if (in->w == IRW_NEG || in->w == IRW_BNOT || in->w == IRW_POPCNT || in->w == IRW_CLZ || in->w == IRW_CTZ || in->w == IRW_BSWAP) {
        if (sp < 1 || stack[sp - 1].tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "a 128-bit operation needs an integer"); return 0; }
        vm_u128 x = vmv_wv(stack[sp - 1]), r = 0;
        switch (in->w) {
            case IRW_NEG:
                if ((!sg && x != 0) || (sg && (vm_i128)x == IMIN)) { vm_diag(vm->diags, "E-VM-OVERFLOW", "neg overflow: the negated value does not fit the declared width"); return 0; }
                r = (vm_u128)0 - x; break;
            case IRW_BNOT: r = ~x; break;
            case IRW_POPCNT: { vm_u128 t = x; while (t) { r += t & 1; t >>= 1; } break; }
            case IRW_CTZ: if (!x) r = 128; else while (!((x >> r) & 1)) r++; break;
            case IRW_CLZ: if (!x) r = 128; else { int k = 127; while (k >= 0 && !((x >> k) & 1)) { r++; k--; } } break;
            case IRW_BSWAP: for (int b = 0; b < 16; b++) r |= ((x >> (8 * b)) & 0xff) << (8 * (15 - b)); break;
            default: break;
        }
        stack[sp - 1] = vmv_w(r);
        return 1;
    }
    if (sp < 2) return 0;
    vmv_t bv = stack[--sp], av = stack[--sp];
    if (av.tag != VMV_INT || bv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "a 128-bit operation needs integers"); return 0; }
    vm_u128 a = vmv_wv(av), b = vmv_wv(bv), r = 0;
    switch (in->w) {
        case IRW_LT: stack[sp++] = vmv_int(sg ? (vm_i128)a <  (vm_i128)b : a <  b); *spp = sp; return 1;
        case IRW_LE: stack[sp++] = vmv_int(sg ? (vm_i128)a <= (vm_i128)b : a <= b); *spp = sp; return 1;
        case IRW_GT: stack[sp++] = vmv_int(sg ? (vm_i128)a >  (vm_i128)b : a >  b); *spp = sp; return 1;
        case IRW_GE: stack[sp++] = vmv_int(sg ? (vm_i128)a >= (vm_i128)b : a >= b); *spp = sp; return 1;
        case IRW_BAND: r = a & b; break;
        case IRW_BOR:  r = a | b; break;
        case IRW_BXOR: r = a ^ b; break;
        case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR: case IRW_ROTL: case IRW_ROTR: {
            proven_i64 n = bv.i;   // 옮기는 양은 64 비트 칸의 수다
            if (in->w == IRW_SHL || in->w == IRW_SHR) {
                if (n < 0 || n >= 128) {
                    vm_diag(vm->diags, "E-VM-SHIFT", "the shift amount is not smaller than the type's width (128). Here it is a CONTRACT: it traps. "
                            "(Want the masking? Say so by name: `wrap_shl` / `wrap_shr`.)");
                    return 0;
                }
            }
            unsigned k = (unsigned)((proven_u64)n & 127);
            if (in->w == IRW_ROTL || in->w == IRW_ROTR) {
                k = (unsigned)(((n % 128) + 128) % 128);
                r = !k ? a : in->w == IRW_ROTL ? ((a << k) | (a >> (128 - k))) : ((a >> k) | (a << (128 - k)));
            } else if (in->w == IRW_SHL || in->w == IRW_WSHL) r = a << k;
            else r = sg ? (vm_u128)((vm_i128)a >> k) : (a >> k);
            break;
        }
        case IRW_ADD: case IRW_SUB: case IRW_MUL: {
            const proven_i64 pol = in->a & IR_POL_MASK;
            bool ovf;
            if (sg) {
                vm_i128 e; vm_i128 x = (vm_i128)a, y = (vm_i128)b;
                ovf = in->w == IRW_ADD ? __builtin_add_overflow(x, y, &e) : in->w == IRW_SUB ? __builtin_sub_overflow(x, y, &e) : __builtin_mul_overflow(x, y, &e);
                r = (vm_u128)e;
                if (ovf && (pol & IR_POL_SAT)) {
                    bool up = in->w == IRW_MUL ? ((x < 0) == (y < 0)) : in->w == IRW_ADD ? x > 0 : x > y;
                    r = up ? (vm_u128)IMAX : (vm_u128)IMIN;
                }
            } else {
                ovf = in->w == IRW_ADD ? __builtin_add_overflow(a, b, &r) : in->w == IRW_SUB ? __builtin_sub_overflow(a, b, &r) : __builtin_mul_overflow(a, b, &r);
                if (ovf && (pol & IR_POL_SAT)) r = in->w == IRW_SUB ? 0 : UMAX;
            }
            if (in->a & IR_POL_CHK) {
                if (ovf) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; *spp = sp; return 1; }
                W128_BOX(vmv_w(r)); *spp = sp; return 1;
            }
            if (ovf && !(pol & (IR_POL_WRAP | IR_POL_SAT))) {
                if (in->a & IR_POL_PROVEN) { vm_diag(vm->diags, "E-VM-ANALYSIS", "interval analysis claimed this cannot overflow, but it did — the ANALYSIS is unsound"); return 0; }
                vm_diag(vm->diags, "E-VM-OVERFLOW", "integer overflow at the declared width (use wrap_*/sat_*, or prove the range)");
                return 0;
            }
            break;
        }
        case IRW_DIV: case IRW_MOD:
            if (!b) { vm_diag(vm->diags, (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-DIV0",
                              in->w == IRW_DIV ? "divide by zero" : "modulo by zero"); return 0; }
            if (sg) {
                vm_i128 x = (vm_i128)a, y = (vm_i128)b;
                if (x == IMIN && y == -1) {
                    if (in->w == IRW_DIV) { vm_diag(vm->diags, "E-VM-OVERFLOW", "division overflow (MIN / -1) at the declared width"); return 0; }
                    r = 0; break;
                }
                if (in->w == IRW_DIV) r = (vm_u128)(x / y);
                else { vm_i128 m = x % y; if (m && ((m < 0) != (y < 0))) m += y; r = (vm_u128)m; }
            } else r = in->w == IRW_DIV ? a / b : a % b;
            break;
        default: return -1;
    }
    stack[sp++] = vmv_w(r);
    *spp = sp;
    return 1;
    #undef W128_BOX
#else
    (void)vm; (void)in; (void)stack; (void)spp;
    vm_diag(vm->diags, "E-INT128-TARGET", "this build of the tool has no 128-bit integer");
    return 0;
#endif
}

// ★ P1b: 한 프레임을 **DONE·CALL·에러** 중 하나까지 돌린다(값 반환은 *ret, 단순 호출은 out_*).
static bool vm_loop(vm_ctx_t *vm, vm_act *a, vmv_t *ret, int *outcome,
                    const low_ir_def_t **out_callee, vmv_t *out_cargs) {
    // ★ 상태를 활성화 프레임에서 **별칭**한다 — 본문 277곳의 `stack[`·`sp` 는 안 건드린다.
    //   stack 은 포인터 별칭이라 변경이 act 에 남고, sp 는 지역 사본(단순 호출 suspend 에서 a->sp 로
    //   써넣는다). d·locals·depth 는 이 사슬 내내 불변이라 그냥 읽는다.
    *outcome = VMOUT_DONE;
    vmv_t *stack = a->stack;
    proven_size_t sp = a->sp;
    const low_ir_def_t *d = a->d;
    vmv_t *locals = a->locals;
    unsigned depth = a->depth;
    proven_size_t slot = a->slot;   // ★ D3: 참조 추적은 slot 으로 색인(depth 아님) — 그린스레드 창 없음
    for (proven_size_t pc = a->pc; pc < d->ncode; pc++) {
        if (vm->budget && ++vm->steps > vm->budget) {   // ★ 예산 초과 — 조용히 끝내지 않는다
            vm->budget_hit = true;
            vm_diag(vm->diags, "E-VM-BUDGET", "step budget exhausted (oracle run only)");
            return false;
        }
        const low_ir_ins_t *in = &d->code[pc];
        if (vm_is_w128(in)) {   // ★ RFC-0151 — 128 비트 정수는 한 자리에서 돈다
            if (sp + 2 >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
            int w128 = vm_w128_step(vm, in, stack, &sp);
            if (w128 == 0) return false;
            if (w128 == 1) continue;
        }
        switch (in->w) {
            case IRW_CONST: if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                            stack[sp++] = vmv_int(in->a); break;
            case IRW_LOAD:  if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                            bstk_owner_read(&vm->frames[slot], (proven_u8)in->a);   // owner read invalidates uniques
                            stack[sp++] = locals[in->a]; break;
            case IRW_STORE: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp], cur = locals[in->a];
                if (cur.tag == VMV_REF && v.tag != VMV_REF) {
                    // G7 write-through: `set <mut_ref-typed place> v` writes the referent
                    if (!(cur.i & VM_REF_MUT)) { vm_diag(vm->diags, "E-VM-READONLY", "write through a shared ref (needs mut_ref)"); return false; }
                    vmframe_t *fr = &vm->frames[cur.box];
                    if (!fr->locs || fr->gen != (proven_u64)cur.n) { vm_diag(vm->diags, "E-VM-DANGLING", "reference outlived its frame (use-after-return)"); return false; }
                    if (!bstk_use(fr, (proven_u8)(cur.i & VM_REF_SLOT), VM_REF_TAG(cur.i), true)) {
                        vm_diag(vm->diags, "E-VM-EXCL", "borrow invalidated by a conflicting access (readers-XOR-writer)");
                        return false;
                    }
                    if (v.tag != VMV_INT && v.tag != VMV_FLT && v.tag != VMV_NONE) vm->refw++;   // ★ 참조 너머에 쓴 풀 값(vm_ctx_t.refw)
                    fr->locs[cur.i & VM_REF_SLOT] = v;
                } else {
                    bstk_owner_write(&vm->frames[slot], (proven_u8)in->a);   // rebind kills borrows
                    locals[in->a] = v;
                }
                break;
            }
            case IRW_DROP:  if (sp) sp--; break;
            // ★★★ `neg` 도 산술이다 — 결과가 선언 폭에 안 들어가면 멈춘다 (RFC-0052 D4 · 2026-10-08).
            //   전에는 감긴 값을 그대로 냈다: `i8` 의 -128 에 `neg` 가 128 — 그 타입에 없는 값. `abs` 는 같은 자리에서 멈췄다.
            case IRW_NEG:   if (sp && stack[sp - 1].tag == VMV_INT) {
                                proven_i64 nx = stack[sp - 1].i, nr;
                                bool nknown = (in->a & IR_TY_KNOWN) != 0;
                                bool nsign = !nknown || (in->a & IR_TY_SIGNED);
                                proven_u8 nbits = nknown ? (proven_u8)(in->a & 0xff) : 0;
                                bool novf = __builtin_sub_overflow((proven_i64)0, nx, &nr);
                                if (!novf && !nsign && nx != 0) novf = true;
                                if (!novf && nknown && nbits && nbits < 64 && !ity_fits(nr, nbits, nsign)) novf = true;
                                if (novf) { vm_diag(vm->diags, "E-VM-OVERFLOW", "neg overflow: the negated value does not fit the declared width"); return false; }
                                stack[sp - 1].i = nr;
                            }
                            else if (sp && stack[sp - 1].tag == VMV_FLT)
                                stack[sp - 1] = vmv_flt(-vmv_f(stack[sp - 1]));
                            else if (sp && stack[sp - 1].tag == VMV_VEC) {
                                // ★★★ 2026-11-02 (W-20261102-0024) — 벡터의 `neg` 는 레인마다다(RFC-0040 D2 · 넘침은 감는다 D8).
                                //   전에는 이 갈래가 없어 **벡터를 그대로 돌려줬다**(조용히 틀린 답 — 네이티브는 «ints» 로 멈췄다).
                                if (!vm_vec_un(vm, &stack[sp - 1], 'n')) return false;
                            }
                            else if (sp) { vm_diag(vm->diags, "E-VM-TYPE", "neg needs a number"); return false; }
                            break;
            case IRW_FCONST:
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = (vmv_t){ .tag = VMV_FLT, .i = in->a };
                break;
            // ★ SPEC-007 §28 — 채널 전환. **값은 그대로, 채널만 바뀐다.**
            case IRW_ELSE_NONE: {          // result → option : 오류를 **버린다**(그것이 선택이다)
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag == VMV_ERR) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (v.tag != VMV_OK) { vm_diag(vm->diags, "E-VM-TYPE", "else_none needs a result"); return false; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL",
                        "the VM's box pool is exhausted. `some(v)` / `ok(v)` wrap a value, and this "
                        "interpreter puts each one in a fixed pool. This is a limit OF THE VM, not "
                        "a defect in your program — the native build lowers option/result to a "
                        "(tag, value) PAIR in registers and boxes nothing"); return false; }
                vm->boxes[vm->nbox] = vm->boxes[v.box];
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_ELSE_ERR: {           // option → result : 없음을 **이름 있는 오류**로 만든다
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag == VMV_NONE) { stack[sp++] = (vmv_t){ .tag = VMV_ERR, .i = in->a }; break; }
                if (v.tag != VMV_SOME) { vm_diag(vm->diags, "E-VM-TYPE", "else_error needs an option"); return false; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL",
                        "the VM's box pool is exhausted. `some(v)` / `ok(v)` wrap a value, and this "
                        "interpreter puts each one in a fixed pool. This is a limit OF THE VM, not "
                        "a defect in your program — the native build lowers option/result to a "
                        "(tag, value) PAIR in registers and boxes nothing"); return false; }
                vm->boxes[vm->nbox] = vm->boxes[v.box];
                stack[sp++] = (vmv_t){ .tag = VMV_OK, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_PANIC: {    // ★ 즉시 트랩 — **복구 불가**. 계약 위반도 테스트 실패도 아니다.
                if (in->a == IR_PANIC_SINKFULL) {   // ★ X-0065 — 도구가 넣은 멈춤: 받는 자리가 찼다
                    vm_diag(vm->diags, "E-VM-BOUNDS", "collect into / map / filter: the receiving slice is full and the source still has elements (panic). A full sink never drops the rest in silence (X-0062): give a longer buffer, or say how many with take N");
                    return false;
                }
                if (in->a == IR_PANIC_NODEKIDS) {
                    vm_diag(vm->diags, "E-VM-NODE-KIDS", "drop … use: this node still holds a child (panic). A self-owning node is given back after its "
                            "`option (owned …)` fields are moved out — take the children first (RFC-0150 §6.0.6)");
                    return false;
                }
                if (in->a == IR_PANIC_ENUMCAST) {
                    vm_diag(vm->diags, "E-VM-CAST", "cast to an enum: the number is not the number of any variant of that enum (canon 6.2.16 (5a))");
                    return false;
                }
                const char *m = "panic";
                (void)m;
                vm_diag(vm->diags, "E-VM-PANIC",
                        "the program called `panic` — this is an unrecoverable stop, and it is "
                        "NOT a contract violation (the code chose to stop, it did not break a promise)");
                return false;
            }
            // ★★★ **VM 은 asm 을 돌릴 수 없다 — 그리고 그렇게 말한다.**
            //   여기서 0 을 밀어 넣고 계속 갔다면 그것이 이 언어가 없애려는 바로 그 결함이다:
            //   **돌아가는 것처럼 보이는 거짓말.** 못 하면 **멈추고 못 한다고 말한다**(교훈 5).
            // ═══════════════════════════════════════════════════════════════
            // ★★★ **level-3 atomic** (RFC-0018) — RC11 은 증명됐다(LowentRC11.v, Qed).
            //   place = **슬라이스 + 인덱스** (C11 의 `&x`). parallel 워커가 **공유하는 버퍼**의
            //   한 원소를 원자적으로 만진다 — level-3 의 유일한 실사용처다.
            //   ★ VM 은 **단일 스레드**다: 관찰적으로 seq_cst 와 동일(경합이 없으니 ordering 이
            //     안 보인다, §6.5). 진짜 경합·약한 ordering 은 **네이티브(pthread)** 에서만 뜻이 있고,
            //     C 백엔드가 `atomic_*_explicit` 로 낸다. VM 은 흉내내지 않고 **값만 맞춘다.**
            case IRW_ALOAD: case IRW_ASTORE: case IRW_AADD: case IRW_ASUB:
            case IRW_AAND: case IRW_AOR: case IRW_AXOR: case IRW_ASWAP: case IRW_ACAS: {
                bool is_load = (in->w == IRW_ALOAD);
                bool is_cas  = (in->w == IRW_ACAS);
                int need = is_load ? 2 : is_cas ? 4 : 3;
                if (sp < (proven_size_t)need) return false;
                vmv_t x2 = {0}, x1 = {0};
                if (is_cas) { x2 = stack[--sp]; x1 = stack[--sp]; }   // desired, expected
                vmv_t vv = {0}; if (!is_load && !is_cas) vv = stack[--sp];   // rmw/store operand
                vmv_t iv = stack[--sp], sv = stack[--sp];
                if (iv.tag != VMV_INT || (sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "an atomic op needs a slice place + index"); return false;
                }
                if (iv.i < 0 || (proven_size_t)iv.i >= sv.n) {
                    vm_diag(vm->diags, "E-VM-BOUNDS", "atomic index out of bounds"); return false;
                }
                // ★★ 바이트 슬라이스(`VMV_SLICE` — `.n` 이 바이트 수)의 원소는 **1 바이트**다. 전에는 `box` 가 0 이라 8 로 읽어,
                //   `slice u8` 의 칸 i 가 바이트 8i 였고 경계는 바이트 수로 보아 **버퍼 밖에 썼다**(2026-10-25 · AVR 원자 증인이 찾았다 ·
                //   docs/known-defects/vm-atomic-byte-slice-width.md). 네이티브는 원소 폭(1)을 알아 맞았다.
                int esz = sv.tag == VMV_SLICE ? 1 : (sv.box ? sv.box : 8);
                proven_u8 *p = (proven_u8 *)(void *)(sv.p + (proven_size_t)iv.i * (proven_size_t)esz);
                proven_u64 old = 0;
                for (proven_i32 k = esz; k-- > 0; ) old = (old << 8) | p[k];
                proven_i64 res, nv = 0; bool write = true;
                switch (in->w) {
                    case IRW_ALOAD:  res = (proven_i64)old; write = false; break;
                    case IRW_ASTORE: nv = vv.i; res = 0; break;
                    case IRW_AADD:   nv = (proven_i64)old + vv.i; res = (proven_i64)old; break;
                    case IRW_ASUB:   nv = (proven_i64)old - vv.i; res = (proven_i64)old; break;
                    case IRW_AAND:   nv = (proven_i64)(old & (proven_u64)vv.i); res = (proven_i64)old; break;
                    case IRW_AOR:    nv = (proven_i64)(old | (proven_u64)vv.i); res = (proven_i64)old; break;
                    case IRW_AXOR:   nv = (proven_i64)(old ^ (proven_u64)vv.i); res = (proven_i64)old; break;
                    case IRW_ASWAP:  nv = vv.i; res = (proven_i64)old; break;
                    default:  // CAS: 성공하면 desired 를 쓰고 1, 아니면 안 쓰고 0
                        if ((proven_i64)old == x1.i) { nv = x2.i; res = 1; }
                        else { res = 0; write = false; }
                        break;
                }
                if (write) {   // 원소 폭으로 리틀엔디언 되쓰기 (단일 스레드라 tearing 없음)
                    proven_u64 u = (proven_u64)nv;
                    for (int k = 0; k < esz; k++) p[k] = (proven_u8)(u >> (8 * k));
                }
                stack[sp++] = vmv_int(res);
                break;
            }
            case IRW_PREFETCH:
                // ★★ **VM 은 힌트를 무시한다** — prefetch 는 결과를 안 바꾸므로 그것이 옳다.
                //   피연산자 둘을 먹고, 규약대로 자리 하나를 민다(아래 fence 주석 참조:
                //   *"모든 op 은 무언가를 민다"*, 문장 자리의 DROP 이 그것을 전제한다).
                //   ☞ 그래서 이 op 은 **VM 과 네이티브가 같은 답을 낸다** — 잴 것이 없다.
                if (sp < 2) { vm_diag(vm->diags, "E-VM-STACK", "operand stack underflow"); return false; }
                sp -= 2;
                stack[sp++] = vmv_int(0);
                break;
            case IRW_AFENCE: case IRW_SFENCE:
                // 단일 스레드에서 fence 는 관찰적으로 무연산이다 — 그러나 **자리는 민다**:
                // 이 IR 의 규약이 *"모든 op 은 무언가를 민다"* 이고 문장 자리의 DROP 이 그것을
                // 전제한다. 안 밀었더니 네이티브가 한 칸 어긋났다(VM 21 · 네이티브 0).
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int(0);
                break;
            case IRW_FNREF:
                // ★ 콜백 참조는 **씨로 넘어갈 주소**다 — VM 안에서는 뜻이 없다(유일한 소비처가
                //   extern 호출이고, 그건 E-VM-EXTERN 으로 끝난다). 스택 균형용 자리표시자만 민다.
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int((proven_i64)(in->a & 0xffff));
                break;
            case IRW_ASEND: {
                // ★★★ **async send** — [instance, args…] 를 팝해 메일박스에 넣고 유닛을 민다(fire-and-forget).
                const low_ir_def_t *h = &vm->ir->defs[in->a];
                proven_size_t want = h->nparams;                 // instance + args
                if (sp < want) return false;
                vmv_t inst = stack[sp - want];
                if (inst.tag == VMV_INT && inst.i == 0) {
                    vm_diag(vm->diags, "E-VM-HANDLE-ZERO", "`spawn send` on actor handle 0 — this actor was never spawned (0 is the handle that points at nothing; assign `spawn actor <name>` to it first)"); return false; }
                if (inst.tag != VMV_REC || (proven_size_t)inst.box >= VM_MAXREC) {
                    vm_diag(vm->diags, "E-VM-TYPE", "`spawn send` needs a spawned actor instance"); return false;
                }
                // ★ bounded 강제 — 이 인스턴스로 대기 중인 메시지가 mailbox_cap 을 넘을 수 없다.
                proven_size_t sidx = h->param_sidx[0];
                if (sidx < vm->ir->nstructs && vm->ir->structs[sidx].mailbox_kind == 1) {
                    proven_i64 pend = vm->mb_nq[inst.box];
                    if (pend >= vm->ir->structs[sidx].mailbox_cap) {
                        vm_diag(vm->diags, "E-VM-MAILBOX-FULL",
                                "the actor's bounded mailbox is full — `spawn send` would exceed "
                                "`mailbox bounded N` pending messages (drain it first, or raise N)");
                        return false;
                    }
                }
                if (vm_mbox_full(vm)) { vm_diag(vm->diags, "E-VM-MBOX", "async mailbox pool exhausted — 4096 messages are waiting at once (docs/runtime-pools.md)"); return false; }
                proven_size_t qi = vm_mbox_push(vm, inst.box);
                vm->mbox[qi].handler = (proven_u16)in->a;
                vm->mbox[qi].nargs = (proven_u8)(want - 1); vm->mbox[qi].job = -1;
                for (proven_size_t g = 0; g < want - 1; g++) { vm->mbox[qi].args[g] = stack[sp - want + 1 + g]; if (!vm_promote(vm, &vm->mbox[qi].args[g])) return false; }
                sp -= want;
                stack[sp++] = vmv_int(0);   // 유닛(문장이 버린다)
                break;
            }
            case IRW_TASEND: {
                // ★★★ **try spawn send** — 회복 가능한 backpressure. IRW_ASEND 와 같이 큐잉하되,
                //   메일박스가 **차면 트랩 대신 result 의 err** 를 민다(ok=넣었다 · err=찼다).
                //   a 하위 16비트=핸들러, 상위(>>24)=`mailbox_full` 에러명 인덱스.
                proven_size_t hidx = (proven_size_t)(in->a & 0xffff);
                proven_i64 eidx = (in->a >> 24) & 0xffffff;
                const low_ir_def_t *h = &vm->ir->defs[hidx];
                proven_size_t want = h->nparams;
                if (sp < want) return false;
                vmv_t inst = stack[sp - want];
                if (inst.tag == VMV_INT && inst.i == 0) {
                    vm_diag(vm->diags, "E-VM-HANDLE-ZERO", "`try spawn send` on actor handle 0 — this actor was never spawned (0 is the handle that points at nothing; assign `spawn actor <name>` to it first)"); return false; }
                if (inst.tag != VMV_REC || (proven_size_t)inst.box >= VM_MAXREC) {
                    vm_diag(vm->diags, "E-VM-TYPE", "`try spawn send` needs a spawned actor instance"); return false;
                }
                proven_size_t sidx = h->param_sidx[0];
                bool full = false;
                if (sidx < vm->ir->nstructs && vm->ir->structs[sidx].mailbox_kind == 1) {
                    proven_i64 pend = vm->mb_nq[inst.box];
                    if (pend >= vm->ir->structs[sidx].mailbox_cap) full = true;
                }
                if (full) {
                    // ★ 트랩하지 않는다 — 이게 `spawn send` 와의 유일한 차이다. 안 넣고 err 를 돌려준다.
                    sp -= want;
                    if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                    stack[sp++] = (vmv_t){ .tag = VMV_ERR, .i = eidx };
                    break;
                }
                if (vm_mbox_full(vm)) { vm_diag(vm->diags, "E-VM-MBOX", "async mailbox pool exhausted — 4096 messages are waiting at once (docs/runtime-pools.md)"); return false; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). \u2605 The emitted C does NOT share this fate for a plain `option u64`: its fast path carries option/result as a (tag, value) PAIR with no pool at all, so the same loop keeps running natively — this is a DIVERGENCE between the backends, not your program being too big"); return false; }
                proven_size_t qi = vm_mbox_push(vm, inst.box);
                vm->mbox[qi].handler = (proven_u16)hidx;
                vm->mbox[qi].nargs = (proven_u8)(want - 1); vm->mbox[qi].job = -1;
                for (proven_size_t g = 0; g < want - 1; g++) { vm->mbox[qi].args[g] = stack[sp - want + 1 + g]; if (!vm_promote(vm, &vm->mbox[qi].args[g])) return false; }
                sp -= want;
                vm->boxes[vm->nbox] = vmv_int(0);   // ok 페이로드 = 유닛
                stack[sp++] = (vmv_t){ .tag = VMV_OK, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_DRAIN: {
                // ★★★ **drain** — [instance] 를 팝해 그 인스턴스의 메일박스를 **FIFO 로** 처리한다.
                //   재진입 send(핸들러가 또 spawn send)는 끝에 붙어 같은 drain 에서 처리된다.
                if (sp < 1) return false;
                vmv_t inst = stack[--sp];
                if (inst.tag == VMV_INT && inst.i == 0) { vm_diag(vm->diags, "E-VM-HANDLE-ZERO", "`drain` on actor handle 0 — this actor was never spawned (0 is the handle that points at nothing)"); return false; }
                if (inst.tag != VMV_REC) { vm_diag(vm->diags, "E-VM-TYPE", "`drain` needs a spawned actor instance"); return false; }
                proven_i32 box = inst.box;
                // ★★★ 2026-11-10 (W-20261110-1247 · 소유자 «추천대로») — 정본 §10.5 (2a): 그 액터가 우편함에서 받은 메시지를 **처리하는 중**이면
                //   (`schedule` 의 그린스레드가 쥐고 있거나 · 이 `drain` 이 지금 그 액터의 메시지를 돌리는 중이면) 멈춘다. 그대로 배달하면
                //   한 액터가 두 메시지를 함께 처리하게 되고(§10.5 (4a) 가 막은 것), 기다리면 그 처리 코드 안에서 부른 경우 영영 안 풀린다.
                if (box >= 0 && (proven_size_t)box < VM_MAXREC && vm->mb_busy[box]) {
                    vm_diag(vm->diags, "E-VM-DRAIN-BUSY",
                            "`drain` on an actor that is still handling a message from its mailbox (canon 10.5 (2a)) — delivering now "
                            "would run two of its messages at once, and waiting could never end if this is called from inside that "
                            "message. Drain it after that message has finished (for example from the code that started `schedule`)");
                    return false;
                }
                // 그 인스턴스의 도착 순서를 머리부터. 핸들러가 다시 보내거나 안에서 drain 하면 머리가
                //   바뀌므로 **매번 머리를 다시 읽는다**(옛 배열 훑기와 같은 차례).
                while (box >= 0 && (proven_size_t)box < VM_MAXREC && vm->mb_hb[box]) {
                    proven_size_t i = vm->mb_hb[box] - 1;
                    proven_u16 hh = vm->mbox[i].handler; proven_u8 na = vm->mbox[i].nargs;
                    vmv_t cargs[VM_LOCALS]; cargs[0] = inst;
                    for (proven_u8 g = 0; g < na; g++) cargs[g + 1] = vm->mbox[i].args[g];
                    // 큐에서 뺀다 — 그 다음에 실행(재진입 drain 대비).
                    vm_mbox_take(vm, i);
                    const low_ir_def_t *h = &vm->ir->defs[hh];
                    vmv_t rv2;
                    vm->mb_busy[box] = 1;   // 이 메시지가 끝날 때까지 이 액터는 처리 중이다(§10.5 (2a) · (4a))
                    const proven_u32 hg0_ = vm->mb_holdg[box];
                    vm->mb_holdg[box] = vm->in_gsched ? (proven_u32)vm->cur_gthr + 1 : 0;   // ★ O7 — 쥔 흐름
                    if (!vm_actor_exec(vm, h, cargs, &rv2, depth + 1)) return false;
                    vm->mb_busy[box] = 0; vm->mb_holdg[box] = hg0_; vm_actor_wake(vm, box);
                }
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int(0);   // 유닛
                break;
            }
            case IRW_TSPAWN: {
                // ★★★ **task_group 태스크 spawn** (RFC-0009 D3-b) — op 를 태스크 큐(mbox, box=-1)에 넣고
                //   **job 핸들**을 민다(await 용 — 문장이면 버려진다). [args…](nparams 개) 팝.
                const low_ir_def_t *h = &vm->ir->defs[in->a];
                proven_size_t np = h->nparams;
                if (sp < np) return false;
                if (vm_mbox_full(vm) || vm->njobs >= VM_MBOX) { vm_diag(vm->diags, "E-VM-MBOX", "task/job pool exhausted — 4096 tasks waiting at once, or 4096 job handles (job handles are never rewound; docs/runtime-pools.md)"); return false; }
                proven_size_t jid = vm->njobs++;
                vm->jobs[jid].done = 0; vm->jobs[jid].result = vmv_int(0);
                proven_size_t qi = vm_mbox_push(vm, -1);   // ★ 태스크 마커 — 인스턴스 없음
                vm->mbox[qi].handler = (proven_u16)in->a;
                vm->mbox[qi].nargs = (proven_u8)np;
                vm->mbox[qi].job = (proven_i32)jid;
                for (proven_size_t g = 0; g < np; g++) { vm->mbox[qi].args[g] = stack[sp - np + g]; if (!vm_promote(vm, &vm->mbox[qi].args[g])) return false; }
                sp -= np;
                stack[sp++] = vmv_int((proven_i64)jid + 1);   // job 핸들 — 1 부터(0 은 널)
                break;
            }
            case IRW_AWAIT: {
                // ★★★ **await** — job 완료까지 블록(green thread yield)했다가 결과를 준다.
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                // ★★★ 핸들은 **1 부터** 센다 — 0 은 «아직 흐름을 받지 않은 핸들»(널)이다(정본 §10.3 (2c)).
                //   전에는 0 부터 세어, 지정하지 않은 `var h task u64 0 .` 가 **첫 흐름을 조용히 가리켰다**
                //   (두 뒤끝이 같은 틀린 답을 내 차등 스윕이 못 봤다).
                if (hv.tag == VMV_INT && hv.i == 0) {
                    vm_diag(vm->diags, "E-VM-HANDLE-ZERO", "`await` on handle 0 — this `task` was never given a flow (0 is the handle that points at nothing; assign `spawn <op>` to it first)"); return false; }
                if (hv.tag != VMV_INT || (proven_size_t)hv.i - 1 >= vm->njobs) {
                    vm_diag(vm->diags, "E-VM-AWAIT", "`await` needs a job handle (from `spawn <op>`)"); return false; }
                proven_size_t jid = (proven_size_t)hv.i - 1;
                if (!vm->jobs[jid].done) {
                    if (vm->in_gsched) {
                        // ★ 우리가 **태스크** 다 — 대상이 끝날 때까지 블록(yield). 완료가 깨운다.
                        while (!vm->jobs[jid].done) {
                            proven_size_t gi = vm->cur_gthr;
                            vm->gthr[gi].state = 6; vm->gthr[gi].blk_job = (proven_i32)jid;
                            swapcontext(&vm->gthr[gi].ctx, &vm->sched_ctx);
                        }
                    } else {
                        // ★ **그룹 본문** 이다(스케줄러 밖) — 스케줄러를 돌려 대기 태스크를 quiescence 까지
                        //   진행시킨다(대상 포함). 그 뒤에도 안 끝났으면 대상이 멈춘 것이다.
                        if (!vm_gsched(vm, depth + 1)) return false;
                        if (!vm->jobs[jid].done) { vm_diag(vm->diags, "E-VM-AWAIT",
                            "the awaited task never completed (it is blocked with no way to make progress)"); return false; }
                    }
                }
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vm->jobs[jid].result;
                break;
            }
            case IRW_CANCELSCOPE:
                // ★★★ **cancel_on_error** 스코프 진입/나감 — 전역만 세운다(스택 무변화, 문장).
                g_cancel_scope = (in->a != 0);
                break;
            case IRW_YIELD: {
                // ★★★ **green thread — `yield`** (RFC-0009 2/3). 도는 태스크가 스케줄러에 양보한다.
                //   코루틴 스케줄러 안에서만 뜻이 있다(밖이면 무시 — 태스크가 아닌 곳의 yield 는 no-op).
                if (vm->in_gsched) {
                    proven_size_t gi = vm->cur_gthr;
                    vm->gthr[gi].state = 2;   // 중단(재개 대기)
                    swapcontext(&vm->gthr[gi].ctx, &vm->sched_ctx);
                    // 재개되면 여기서 이어진다 — C 스택은 ucontext 가 보존한다.
                }
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int(0);   // 유닛
                break;
            }
            case IRW_CHNEW: {
                // ★★★ **channel** 만들기 — bounded FIFO 하나. 핸들(정수 인덱스)을 민다.
                if (vm->nchan >= VM_MAXCHAN) { vm_diag(vm->diags, "E-VM-CHAN", "channel pool exhausted — 64 channels, never rewound (docs/runtime-pools.md)"); return false; }
                proven_size_t ci = vm->nchan++;
                vm->chans[ci].head = vm->chans[ci].tail = vm->chans[ci].count = 0;
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int((proven_i64)ci + 1);   // 채널 핸들 — 1 부터(0 은 널)
                break;
            }
            case IRW_CHSEND: {
                // ★★★ **chsend** — 채널에 값을 넣는다. full 이면 **yield 로 블록**(recver 가 빼면 재개).
                if (sp < 2) return false;
                vmv_t v = stack[--sp], chv = stack[--sp];
                if (chv.tag == VMV_INT && chv.i == 0) {
                    vm_diag(vm->diags, "E-VM-HANDLE-ZERO", "`chsend` on handle 0 — this `chan` was never given a channel (0 is the handle that points at nothing; assign `channel <T>` to it first)"); return false; }
                if (chv.tag != VMV_INT || (proven_size_t)chv.i - 1 >= vm->nchan) {
                    vm_diag(vm->diags, "E-VM-CHAN", "`chsend` needs a channel handle (from `channel`)"); return false; }
                proven_size_t ci = (proven_size_t)chv.i - 1;
                while (vm->chans[ci].count >= VM_CHAN_CAP) {
                    if (!vm->in_gsched) { vm_diag(vm->diags, "E-VM-CHAN-FULL",
                        "`chsend` on a FULL channel with no scheduler to yield to — nobody can receive. "
                        "A blocking send needs a `task_group` with a concurrent receiver"); return false; }
                    proven_size_t gi = vm->cur_gthr;
                    vm->gthr[gi].state = 5; vm->gthr[gi].blk_chan = (proven_i32)ci; vm->gthr[gi].blk_recv = 0;   // send 블록
                    swapcontext(&vm->gthr[gi].ctx, &vm->sched_ctx);   // 재개되면 재검사
                }
                if (!vm_promote(vm, &v)) return false;
                vm->chans[ci].buf[vm->chans[ci].tail] = v;
                vm->chans[ci].tail = (vm->chans[ci].tail + 1) % VM_CHAN_CAP;
                vm->chans[ci].count++;
                vm->gprogress++;
                // ★ 이 채널에서 recv 를 기다리던 태스크를 깨운다(데이터가 생겼다).
                for (proven_size_t q = 0; q < vm->ngthr; q++)
                    if (vm->gthr[q].state == 5 && vm->gthr[q].blk_chan == (proven_i32)ci && vm->gthr[q].blk_recv) vm->gthr[q].state = 2;
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int(0);
                break;
            }
            case IRW_CHRECV: {
                // ★★★ **chrecv** — 채널에서 하나 뺀다. empty 면 **yield 로 블록**(sender 가 넣으면 재개).
                if (sp < 1) return false;
                vmv_t chv = stack[--sp];
                if (chv.tag == VMV_INT && chv.i == 0) {
                    vm_diag(vm->diags, "E-VM-HANDLE-ZERO", "`chrecv` on handle 0 — this `chan` was never given a channel (0 is the handle that points at nothing; assign `channel <T>` to it first)"); return false; }
                if (chv.tag != VMV_INT || (proven_size_t)chv.i - 1 >= vm->nchan) {
                    vm_diag(vm->diags, "E-VM-CHAN", "`chrecv` needs a channel handle (from `channel`)"); return false; }
                proven_size_t ci = (proven_size_t)chv.i - 1;
                while (vm->chans[ci].count == 0) {
                    if (!vm->in_gsched) { vm_diag(vm->diags, "E-VM-CHAN-EMPTY",
                        "`chrecv` on an EMPTY channel with no scheduler to yield to — nobody can send. "
                        "A blocking receive needs a `task_group` with a concurrent sender"); return false; }
                    proven_size_t gi = vm->cur_gthr;
                    vm->gthr[gi].state = 5; vm->gthr[gi].blk_chan = (proven_i32)ci; vm->gthr[gi].blk_recv = 1;   // recv 블록
                    swapcontext(&vm->gthr[gi].ctx, &vm->sched_ctx);   // 재개되면 재검사
                }
                vmv_t out = vm->chans[ci].buf[vm->chans[ci].head];
                vm->chans[ci].head = (vm->chans[ci].head + 1) % VM_CHAN_CAP;
                vm->chans[ci].count--;
                vm->gprogress++;
                // ★ 이 채널에서 send 를 기다리던 태스크를 깨운다(자리가 생겼다).
                for (proven_size_t q = 0; q < vm->ngthr; q++)
                    if (vm->gthr[q].state == 5 && vm->gthr[q].blk_chan == (proven_i32)ci && !vm->gthr[q].blk_recv) vm->gthr[q].state = 2;
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = out;
                break;
            }
            case IRW_SCHED: {
                // ★★★ **결정적 스케줄러 + green thread** (RFC-0009 D6·2/3) — 전역 메일박스를 quiescence
                //   까지 배달한다. 각 단위는 **코루틴**에서 돌아 `yield` 로 중단할 수 있고, 스케줄러가 오라클
                //   계획대로 ready 를 골라 재개한다(vm_gsched). yield 가 없으면 계획대로 완주(옛 FIFO 와 동일).
                //   ★ **중첩 schedule**(태스크 안)은 코루틴 재진입을 피해 인라인 FIFO 로 폴백한다.
                if (!vm->in_gsched) {
                    if (!vm_gsched(vm, depth + 1)) return false;
                    if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                    stack[sp++] = vmv_int(0);
                    break;
                }
                proven_size_t guard = 0;
                // ★★★ §10.5 (4a) — 여기서도 배달해도 되는 칸만 센다: 태스크와, 쥔 것 없는 액터의 맨 앞(지금 이 처리 코드를
                //   돌리는 액터는 쥐어 있으므로 그 액터의 다음 메시지는 이 메시지가 끝난 뒤에 간다).
                for (;;) {
                    proven_size_t nel = 0;
                    for (proven_u32 m = vm->mb_hg; m; m = vm->mbox[m - 1].ng) if (vm_mbox_ready(vm, m - 1)) nel++;
                    if (nel == 0) break;
                    if (++guard > 1000000) {   // 재진입 send 무한 루프 방어 — 정직한 상한
                        vm_diag(vm->diags, "E-VM-SCHED-LOOP",
                                "the scheduler did not reach quiescence — a handler keeps sending "
                                "(an unbounded send loop). This is a real non-termination, not a tool limit");
                        return false;
                    }
                    // 다음 메시지 인덱스 선택 — **스케줄 계획**을 따른다(오라클이 DFS 로 열거).
                    //   계획이 지시한 prefix 안이면 그 선택, 아니면 0(front=FIFO). 각 단계의 ready
                    //   크기를 기록해 오라클이 backtrack 에 쓴다. 계획이 비면(평소·네이티브) 전부 front.
                    proven_size_t pick;
                    if (g_sched_step < SCHED_MAXSTEP) {
                        g_sched_sizes[g_sched_step] = (proven_u16)nel;   // ready 크기 기록
                        proven_size_t choice = (g_sched_step < g_sched_plan_len)
                                                 ? (proven_size_t)g_sched_plan[g_sched_step] : 0;
                        pick = (choice < nel) ? choice : 0;               // 방어적 clamp
                        g_sched_step++;
                    } else {
                        pick = 0;   // 통제 깊이를 넘으면 front(FIFO) — 그 너머는 열거 못 한다(정직히 보고)
                    }
                    {   // 배달해도 되는 칸 가운데 도착 순서로 pick 번째
                        proven_u32 m = vm->mb_hg;
                        for (;; m = vm->mbox[m - 1].ng) if (vm_mbox_ready(vm, m - 1) && pick-- == 0) break;
                        pick = m - 1;
                    }
                    proven_i32 box = vm->mbox[pick].box;
                    proven_u16 hh = vm->mbox[pick].handler; proven_u8 na = vm->mbox[pick].nargs;
                    vmv_t cargs[VM_LOCALS];
                    proven_u8 base = 0;
                    if (box >= 0) cargs[base++] = (vmv_t){ .tag = VMV_REC, .box = box };  // 메시지 — 인스턴스가 슬롯 0
                    // box<0 = **task_group 태스크** — 인스턴스 없음, 인자가 op 파라미터 그대로.
                    for (proven_u8 g = 0; g < na; g++) cargs[base + g] = vm->mbox[pick].args[g];
                    // 큐에서 뺀 뒤 실행(재진입 대비) — drain 과 같은 규율.
                    vm_mbox_take(vm, pick);
                    const low_ir_def_t *h = &vm->ir->defs[hh];
                    vmv_t rv2;
                    const bool held = box >= 0 && (proven_size_t)box < VM_MAXREC;
                    if (held) { vm->mb_busy[box] = 1; vm->mb_holdg[box] = vm->in_gsched ? (proven_u32)vm->cur_gthr + 1 : 0; }   // 이 메시지가 끝날 때까지 이 액터는 쥐어 있다
                    if (!vm_actor_exec(vm, h, cargs, &rv2, depth + 1)) return false;
                    if (held) { vm->mb_busy[box] = 0; vm->mb_holdg[box] = 0; vm_actor_wake(vm, box); }
                }
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int(0);   // 유닛
                break;
            }
            case IRW_EXTERN:
                // ★★★ **VM 은 C 를 못 부른다 — 그리고 그렇게 말한다**(인라인 asm 과 같은 정직함).
                vm_diag(vm->diags, "E-VM-EXTERN",
                        "this op's body is IN C (`extern`) — the VM cannot call a C function. "
                        "It would have to PRETEND, and a pretending interpreter is worse than none. "
                        "Build native (`--emit-c`) to run it. The CONTRACT on this op is still "
                        "checked at the boundary in the native build (RFC-0063 D5)");
                return false;
            case IRW_CSTR2STR:
                // ★★★ **cstr 는 VM 밖 FFI 경계 전용**(RFC-0068 D4) — cstr 는 extern 만이 낼 수 있고
                //   (VM 은 그것을 E-VM-EXTERN 으로 거부한다), 그러므로 VM 에는 스캔할 포인터가
                //   애초에 없다. 있는 척하면 extern 을 흉내내는 것과 같은 거짓말이다.
                vm_diag(vm->diags, "E-VM-CSTR",
                        "`str_from_cstr` scans a raw C string pointer, which only exists at the FFI "
                        "boundary — and the VM does not run C (`extern` is E-VM-EXTERN). There is no "
                        "pointer here to scan. Build native (`--emit-c`) to run it");
                return false;
            case IRW_STR2CSTR:
                // ★★★ **cstr 는 VM 밖**(RFC-0068 D4) — str_buf → cstr 는 생 포인터를 만든다. VM 은
                //   포인터를 노출하지 않으므로(주소가 없다) 이 값에 뜻이 없다. 네이티브에서만 산다.
                vm_diag(vm->diags, "E-VM-CSTR",
                        "`cstr_of` takes the raw base pointer of a byte buffer as a cstr — a value that "
                        "only means anything at the FFI boundary, which the VM does not run (the VM does "
                        "not expose addresses). Build native (`--emit-c`) to run it");
                return false;
            // ═══════════════════════════════════════════════════════════════
            // ★★★ **비트 연산** (RFC-0064) — **폭이 계약이다.**
            //   C 는 `~(uint8_t)0` 을 **int 로 승격**해 `-1` 을 낸다. 우리는 **폭을 안다** ⇒
            //   u8 의 `bit_not 0` 은 **255** 다. 폭이 계약이면 **연산도 폭 안에 있어야 한다.**
            case IRW_BAND: case IRW_BOR: case IRW_BXOR:
            case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR:
            case IRW_CLMULLO: case IRW_CLMULHI: case IRW_MULHI:
            case IRW_ROTL: case IRW_ROTR: {
                if (sp < 2) return false;
                vmv_t bv = stack[--sp], av = stack[--sp];
                // ★ 2026-11-25 (RFC-0157 §8-17 · 정본 §6.2.11 (3a)) — 레인마다: `bit_and` · `bit_or` · `bit_xor` · `wrap_shl` · `wrap_shr`.
                //   칸 수 레인은 그 레인 폭으로 가린다(스칼라 `wrap_*` 와 같다) · 부호 있는 레인의 `wrap_shr` 는 산술 시프트.
                if (av.tag == VMV_VEC && bv.tag == VMV_VEC &&
                    (in->w == IRW_BAND || in->w == IRW_BOR || in->w == IRW_BXOR || in->w == IRW_WSHL || in->w == IRW_WSHR)) {
                    const proven_u8 n_ = vm->vecs[av.box].n, ez_ = vm->vecs[av.box].esz;
                    if (vm->vecs[bv.box].n != n_ || vm->vecs[bv.box].esz != ez_ || vm->vecs[av.box].flt || vm->vecs[bv.box].flt) {
                        vm_diag(vm->diags, "E-VM-TYPE", "a lane bit operation needs two integer vectors of the same shape"); return false; }
                    if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool (docs/runtime-pools.md)"); return false; }
                    const int lb_ = 8 * ez_; const bool vs_ = vm->vecs[av.box].sign;
                    const proven_u64 em_ = lb_ >= 64 ? ~0ull : ((1ull << lb_) - 1);
                    for (proven_u8 q = 0; q < n_; q++) {
                        proven_u64 x = vm->vecs[av.box].l[q] & em_, y = vm->vecs[bv.box].l[q] & em_, r2;
                        if (in->w == IRW_BAND) r2 = x & y;
                        else if (in->w == IRW_BOR) r2 = x | y;
                        else if (in->w == IRW_BXOR) r2 = x ^ y;
                        else {
                            const proven_u64 kk = y & (proven_u64)(lb_ - 1);
                            if (in->w == IRW_WSHL) r2 = x << kk;
                            else if (vs_) r2 = (proven_u64)(ity_wrap((proven_i64)x, (proven_u8)lb_, true) >> kk);
                            else r2 = x >> kk;
                        }
                        vm->vecs[vm->nvec].l[q] = r2 & em_;
                    }
                    vm->vecs[vm->nvec].n = n_; vm->vecs[vm->nvec].esz = ez_; vm->vecs[vm->nvec].flt = false; vm->vecs[vm->nvec].sign = vs_;
                    stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                    break;
                }
                if (av.tag != VMV_INT || bv.tag != VMV_INT) {
                    vm_diag(vm->diags, "E-BITOP-TYPE",
                            "a bit operation needs INTEGERS — bits are a property of a machine word, "
                            "and a float or a slice does not have them (RFC-0064)");
                    return false;
                }
                int bits = (int)(in->a & 0xff);
                bool known = (in->a & IR_TY_KNOWN) != 0;
                bool sg = (in->a & IR_TY_SIGNED) != 0;
                if (!known || !bits) bits = 64;
                proven_u64 mask = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
                proven_u64 x = (proven_u64)av.i & mask;
                proven_i64 n = bv.i;
                proven_u64 r = 0;
                switch (in->w) {
                    case IRW_BAND: r = x & ((proven_u64)bv.i & mask); break;
                    case IRW_BOR:  r = x | ((proven_u64)bv.i & mask); break;
                    case IRW_BXOR: r = x ^ ((proven_u64)bv.i & mask); break;
                    case IRW_SHL: case IRW_SHR:
                        // ★★★ **시프트 양은 계약이다.** C 는 여기서 **UB** 다. 우리는 **트랩**한다.
                        //   (그리고 구간 분석이 증명하면 이 검사는 **사라진다** — RFC-0053.)
                        if (n < 0 || n >= bits) {
                            vm_diag(vm->diags, "E-VM-SHIFT",
                                    "the shift amount is not smaller than the type's width. In C this "
                                    "is UNDEFINED BEHAVIOUR — the program keeps running and the answer "
                                    "is whatever the machine felt like. Here it is a CONTRACT: it traps. "
                                    "(Want the masking? Say so by name: `wrap_shl` / `wrap_shr`.)");
                            return false;
                        }
                        if (in->w == IRW_SHL) r = (x << n) & mask;
                        else if (sg) {   // ★ 부호 있는 타입 ⇒ **산술 시프트**(타입이 이미 말했다)
                            proven_i64 sx = ity_wrap((proven_i64)x, (proven_u8)bits, true);
                            r = (proven_u64)(sx >> n) & mask;
                        } else r = (x >> n) & mask;
                        break;
                    case IRW_WSHL: case IRW_WSHR: {
                        proven_u64 k = (proven_u64)n & (proven_u64)(bits - 1);   // 폭으로 마스크
                        if (in->w == IRW_WSHL) r = (x << k) & mask;
                        else if (sg) {
                            proven_i64 sx = ity_wrap((proven_i64)x, (proven_u8)bits, true);
                            r = (proven_u64)(sx >> k) & mask;
                        } else r = (x >> k) & mask;
                        break;
                    }
                    case IRW_CLMULLO: case IRW_CLMULHI: {
                        // ★ VM 은 **언제나 소프트 판**이다 — 기계 명령을 돌리지 못한다.
                        //   그래서 네이티브(기계 명령)와 VM(소프트)을 견주는 오라클이
                        //   곧 **기계 경로의 차등 시험**이 된다(RFC-0119 §5).
                        if (bits != 64) {
                            vm_diag(vm->diags, "E-BITOP-TYPE",
                                    "`clmul_lo`/`clmul_hi` are defined on 64-bit words only "
                                    "(the product is 128 bits and this language has no 128-bit type, "
                                    "so it comes back as two words)");
                            return false;
                        }
                        proven_u64 y = (proven_u64)n, lo = 0, hi = 0;
                        for (int q = 0; q < 64; q++)
                            if ((y >> q) & 1ull) { lo ^= x << q; if (q) hi ^= x >> (64 - q); }
                        r = (in->w == IRW_CLMULLO) ? lo : hi;
                        break;
                    }
                    case IRW_MULHI: {
                        // ★ RFC-0151 Q1 ⓐ — 곱의 윗말. 부호 없는 64 비트에서만 뜻이 하나다(부호 있는 수의 윗말은 다른 수다).
                        if (bits != 64 || sg) {
                            vm_diag(vm->diags, "E-BITOP-TYPE",
                                    "`mul_hi` is defined on `u64` only — the upper 64 bits of the unsigned 128-bit product "
                                    "(the lower 64 bits are `wrap_mul`)");
                            return false;
                        }
                        r = low_mulhi64(x, (proven_u64)n);
                        break;
                    }
                    case IRW_ROTL: case IRW_ROTR: {
                        proven_u64 k = (proven_u64)((n % bits + bits) % bits);
                        if (!k) { r = x; break; }
                        r = (in->w == IRW_ROTL) ? ((x << k) | (x >> (bits - k))) & mask
                                                : ((x >> k) | (x << (bits - k))) & mask;
                        break;
                    }
                    default: return false;
                }
                stack[sp++] = vmv_int(ity_wrap((proven_i64)r, (proven_u8)bits, sg));
                break;
            }
            case IRW_BNOT: case IRW_POPCNT: case IRW_CLZ: case IRW_CTZ: case IRW_BSWAP: {
                if (sp < 1) return false;
                vmv_t av = stack[--sp];
                if (av.tag == VMV_VEC && in->w == IRW_BNOT && !vm->vecs[av.box].flt) {   // ★ 2026-11-25 (RFC-0157 §8-17) — 레인마다
                    if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool (docs/runtime-pools.md)"); return false; }
                    const proven_u8 n_ = vm->vecs[av.box].n, ez_ = vm->vecs[av.box].esz;
                    const proven_u64 em_ = ez_ >= 8 ? ~0ull : ((1ull << (8 * ez_)) - 1);
                    for (proven_u8 q = 0; q < n_; q++) vm->vecs[vm->nvec].l[q] = ~vm->vecs[av.box].l[q] & em_;
                    vm->vecs[vm->nvec].n = n_; vm->vecs[vm->nvec].esz = ez_; vm->vecs[vm->nvec].flt = false; vm->vecs[vm->nvec].sign = vm->vecs[av.box].sign;
                    stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                    break;
                }
                if (av.tag != VMV_INT) {
                    vm_diag(vm->diags, "E-BITOP-TYPE", "a bit operation needs an INTEGER");
                    return false;
                }
                int bits = (int)(in->a & 0xff);
                bool known = (in->a & IR_TY_KNOWN) != 0;
                bool sg = (in->a & IR_TY_SIGNED) != 0;
                if (!known || !bits) bits = 64;
                proven_u64 mask = (bits >= 64) ? ~0ull : ((1ull << bits) - 1ull);
                proven_u64 x = (proven_u64)av.i & mask;
                proven_u64 r = 0;
                switch (in->w) {
                    case IRW_BNOT: r = (~x) & mask; break;   // ★ **폭 안에서** 뒤집는다
                    case IRW_POPCNT: { proven_u64 t = x; while (t) { r += t & 1ull; t >>= 1; } break; }
                    case IRW_CTZ: {
                        if (!x) { r = (proven_u64)bits; break; }
                        while (!((x >> r) & 1ull)) r++;
                        break;
                    }
                    case IRW_CLZ: {
                        if (!x) { r = (proven_u64)bits; break; }
                        int k = bits - 1;
                        while (k >= 0 && !((x >> k) & 1ull)) { r++; k--; }
                        break;
                    }
                    case IRW_BSWAP: {
                        int nb = bits / 8;
                        for (int b = 0; b < nb; b++)
                            r |= ((x >> (8 * b)) & 0xffull) << (8 * (nb - 1 - b));
                        break;
                    }
                    default: return false;
                }
                bool cnt = (in->w == IRW_POPCNT || in->w == IRW_CLZ || in->w == IRW_CTZ);
                stack[sp++] = vmv_int(cnt ? (proven_i64)r
                                          : ity_wrap((proven_i64)r, (proven_u8)bits, sg));
                break;
            }
            case IRW_RESBLK:
                // ★ VM 도 이것은 못 준다 — 예약된 칸은 **링커가 잡는 것**이고 인터프리터에는
                //   링커가 없다. MMIO 와 같은 자리: 흉내내는 인터프리터는 없느니만 못하다.
                vm_diag(vm->diags, "E-VM-RESERVE",
                        "this opens a `storage reserved .` block — storage the LINKER hands the type — and the "
                        "VM has no linker. It exists because an ISR has no parameters and there is no "
                        "module-level mutable state (RFC-0039 §9-1); neither of those is a thing the "
                        "interpreter can stand in for. Build native (`--emit-c` for a bare-metal "
                        "target), or hand the bytes in (`view T <slice>`) to exercise the logic here");
                return false;
            case IRW_MMIOBLK:
                // ★ 인터프리터는 0x40020000 을 만질 수 없다. 그리고 **만지는 척하면 안 된다** —
                //   흉내낸 레지스터는 장치가 아니라 거짓말이다(asm·extern·cstr 와 같은 자리).
                vm_diag(vm->diags, "E-VM-MMIO",
                        "this opens a register block at the type's ABSOLUTE base address — the VM "
                        "cannot touch physical memory. It would have to PRETEND to be the device, "
                        "and a pretending interpreter is worse than none. Build native "
                        "(`--emit-c` for a bare-metal target) to run it, or hand the bytes in "
                        "(`view T <slice>`) to exercise the logic here");
                return false;
            case IRW_ASM:
                vm_diag(vm->diags, "E-VM-ASM",
                        "this op IS inline assembly — the VM cannot execute machine instructions. "
                        "It would have to PRETEND, and a pretending interpreter is worse than none. "
                        "Build native (`--emit-c`) to run it");
                return false;
            case IRW_ASSERT: {   // 계약 검사 — 거짓이면 트랩
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag != VMV_INT || v.i == 0) {
                    // 진입(a=0) 은 **호출자**의 잘못, 출구(a&1) 는 **이 op** 의 잘못이다.
                    // 그리고 제거됐다고 표시된 출구 검사가 실패하면 그것은 **분석의 오류**다.
                    if ((in->a & 4) && !(in->a & IR_POL_PROVEN)) {   // ★ `expect` — 테스트 실패
                        vm_diag(vm->diags, "E-TEST-FAIL",
                                "an `expect` in this test is FALSE — the test failed (this is not a "
                                "contract violation: it is the test telling you the code is wrong)");
                        return false;
                    }
                    const char *code = (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-CONTRACT";
                    const char *msg =
                        (in->a & IR_POL_PROVEN)
                          ? "a contract check was eliminated but the condition is VIOLATED "
                            "— the interval analysis is UNSOUND (this is a compiler bug)"
                          : (in->a & 8)
                              ? "this op returned NORMALLY on a path where an `errors … when` "
                                "condition is TRUE — the clause declared an error there and the op "
                                "did not produce it. The `errors` clause is an EXIT CONTRACT: the "
                                "op must fail EXACTLY when the clause says so. (Only the other "
                                "direction used to be checked — and the contract oracle DERIVES its "
                                "boundary tests from this clause, so it was standing on a lie.)"
                          : (in->a & 2)
                              ? "this op returned an error on a path where the `when` condition "
                                "declared for that error is FALSE — the `errors` clause lied"
                              : (in->a & 1)
                                  ? "`ensures` violated at exit — THIS op broke its own promise "
                                    "(the caller was told a lie)"
                                  : "`requires` violated at entry — the caller broke the contract";
                    if (!(in->a & IR_POL_PROVEN) && low_ir_mode_names_contracts()) {
                        // ★ RFC-0157 §8-16 · 정본 §6.4.7 (2) — `debug` 는 무엇이 깨졌는지 말한다: 어느 op · 어느 절(위의 글) · 소스 자리
                        low_diag_t dg = { .sev = LOW_SEV_ERROR, .code = code, .msg = NULL, .line = in->line, .col = 0 };
                        low_bfmt(dg.detail, sizeof dg.detail, "{} — in op `{}`, line {}", proven_arg_cstr(msg),
                                 low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((unsigned)in->line));
                        (void)proven_array_push(vm->diags, &dg);
                        return false;
                    }
                    vm_diag(vm->diags, code, msg);
                    return false;
                }
                break;
            }
            case IRW_UNM: {    // sqrt / abs / floor / ceil / nonzero_of
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                // ★ 선택자는 **하위 4비트**다 — abs 는 상위 비트에 선언 폭을 싣는다(위 meta 주석 참조).
                const int sel = (int)(in->a & 0xf);
                if (v.tag == VMV_VEC && sel <= 3) {   // ★ 2026-11-02 — 레인마다(RFC-0040 D2): sqrt · abs · floor · ceil
                    stack[sp++] = v;
                    if (!vm_vec_un(vm, &stack[sp - 1], "safc"[sel])) return false;
                    break;
                }
                if (sel == 5 || sel == 6) {   // RFC-0053 E5: sum(보정) / sum_fast(축차)
                    if (v.tag != VMV_VARRAY) {
                        vm_diag(vm->diags, "E-VM-TYPE", "sum needs a typed array (view_array)");
                        return false;
                    }
                    bool flt = (v.i & IR_FLT_BIT) != 0;
                    double acc = 0.0, comp = 0.0;   // Neumaier 보정항
                    for (proven_size_t k2 = 0; k2 < v.n; k2++) {
                        proven_u64 raw = 0;
                        const proven_u8 *pb = v.p + k2 * (proven_size_t)v.box;
                        for (proven_i32 b2 = v.box; b2-- > 0; ) raw = (raw << 8) | pb[b2];
                        double x = flt ? ir_bits_to_f(raw, (proven_u8)v.box) : (double)(proven_i64)raw;
                        if (sel == 6) { acc += x; continue; }              // 축차 — 오차 O(n·ε)
                        double t = acc + x;                                   // Kahan-Babuška-Neumaier
                        comp += (fabs(acc) >= fabs(x)) ? (acc - t) + x : (x - t) + acc;
                        acc = t;
                    }
                    stack[sp++] = vmv_flt(sel == 6 ? acc : acc + comp);
                    break;
                }
                // ★★★ 초월 함수 (RFC-0090 N2) — **부동 전용**이다. 정수를 주면 거절한다:
                //   `sin 3` 이 무엇이어야 하는지 언어가 대신 정하지 않는다(암묵 변환 없음, D12 정신).
                if (sel >= 7 && sel <= 11) {
                    if (v.tag != VMV_FLT) {
                        vm_diag(vm->diags, "E-VM-TYPE",
                                "sin/cos/exp/log/round are float-only — convert first (`cast f64 n`)");
                        return false;
                    }
                    double x = vmv_f(v);
                    double r = sel == 7 ? sin(x) : sel == 8 ? cos(x) : sel == 9 ? exp(x)
                             : sel == 10 ? log(x) : lw_round_half_away(x);
                    stack[sp++] = vmv_flt(r);
                    break;
                }
                if (sel == 4) {   // D6: nonzero_of — 전제조건을 **타입에** 기록한다
                    if (v.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "nonzero_of needs an integer"); return false; }
                    if (v.i == 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                    if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL",
                        "the VM's box pool is exhausted. `some(v)` / `ok(v)` wrap a value, and this "
                        "interpreter puts each one in a fixed pool. This is a limit OF THE VM, not "
                        "a defect in your program — the native build lowers option/result to a "
                        "(tag, value) PAIR in registers and boxes nothing"); return false; }
                    vm->boxes[vm->nbox] = v;
                    stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                    break;
                }
                if (v.tag == VMV_INT && (sel == 1 || sel == 2 || sel == 3)) {
                    if (sel == 1) {
                        // ★★★ **abs(폭-MIN) 은 그 폭에 안 맞는다** — |MIN| = +2^(N-1) (사용자 결정
                        //   2026-07-23 · div 와 같은 규율). 폭을 알 때만 판정한다(상위 비트에 실려 온다).
                        if ((in->a & 0x200000) && (in->a & 0x400000)) {   // 폭 있음 + 부호형
                            proven_u8 wb = (proven_u8)((in->a >> 24) & 0xff);
                            if (wb && v.i == ity_lo(wb, true)) {
                                vm_diag(vm->diags, "E-VM-OVERFLOW",
                                        "abs overflow: |MIN| does not fit the declared width"); return false;
                            }
                        }
                        stack[sp++] = vmv_int(v.i < 0 ? (proven_i64)(0 - (proven_u64)v.i) : v.i);
                    } else stack[sp++] = v;   // floor/ceil of an integer is itself
                    break;
                }
                double x;
                if (v.tag == VMV_FLT) x = vmv_f(v);
                else {   // D14: sqrt 는 **부동 전용** — 암묵 승급 없음(G2 와 정합)
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "sqrt is float-only: convert explicitly (float_of / round_to)");
                    return false;
                }
                stack[sp++] = vmv_flt(sel == 0 ? sqrt(x) : sel == 1 ? fabs(x)
                                    : sel == 2 ? floor(x) : ceil(x));
                break;
            }
            case IRW_BINM: {   // fmod / min / max
                if (sp < 2) return false;
                vmv_t bv = stack[--sp], av = stack[--sp];
                const proven_i64 bsel = in->a & 0xff;   // 갈래 — 위 비트는 IR_BINM_UNS (RFC-0151 §8-9)
                if (av.tag == VMV_VEC && bv.tag == VMV_VEC) {   // ★ 2026-11-02 — 레인마다(RFC-0040 D2): fmod · min · max · pow
                    if (!vm_vec_binm(vm, av, bv, (int)bsel, &stack[sp])) return false;
                    sp++;
                    break;
                }
                if (av.tag == VMV_INT && bv.tag == VMV_INT && bsel != 0) {
                    const bool lt_ = (in->a & IR_BINM_UNS) ? (proven_u64)av.i < (proven_u64)bv.i : av.i < bv.i;
                    stack[sp++] = vmv_int(bsel == 1 ? (lt_ ? av.i : bv.i) : (lt_ ? bv.i : av.i));
                    break;
                }
                if (av.tag != VMV_FLT || bv.tag != VMV_FLT) {   // D14: fmod 는 부동 전용(정수는 rem/mod)
                    vm_diag(vm->diags, "E-VM-TYPE",
                            bsel == 0 ? "fmod is float-only (use rem/mod for integers)"
                                       : "min/max need two numbers of one kind");
                    return false;
                }
                double x = vmv_f(av), y = vmv_f(bv);
                stack[sp++] = vmv_flt(bsel == 0 ? fmod(x, y) : bsel == 1 ? (x < y ? x : y)
                                    : bsel == 2 ? (x > y ? x : y) : pow(x, y));
                break;
            }
            case IRW_CAST: {   // 아래 8 비트 0 → 부동(IR_CAST_F32 면 f32) | width → integer truncate/mask
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if ((in->a & 0xff) == 0) {
                    // ★ RFC-0157 §8-13 — f32 가 대상이면 **한 번에** f32 로 반올림한다(정수에서도 double 을 거치지 않는다 — 두 번 반올림하지 않으려고)
                    const bool to32 = (in->a & IR_CAST_F32) != 0;
                    // ★ 부호 없는 원천(IR_SRC_UNS)은 칸을 부호 없이 읽는다 — 2^63 이상이 음수가 되지 않게(RFC-0157 §8-14)
                    const bool uns_ = (in->a & IR_SRC_UNS) != 0;
                    if (v.tag == VMV_INT) stack[sp++] = vmv_flt(uns_ ? (to32 ? (double)(float)(proven_u64)v.i : (double)(proven_u64)v.i)
                                                                     : (to32 ? (double)(float)v.i : (double)v.i));
                    else if (v.tag == VMV_FLT) stack[sp++] = to32 ? vmv_flt((double)(float)vmv_f(v)) : v;
                    else { vm_diag(vm->diags, "E-VM-TYPE", "cast needs a scalar"); return false; }
                    // ★ RFC-0157 §8-15 — `narrow f32`: 유한한 값이 무한대가 되면 멈춘다
                    if ((in->a & IR_CAST_NARROW) && isinf(vmv_f(stack[sp-1])) && !(v.tag == VMV_FLT && isinf(vmv_f(v)))) {
                        vm_diag(vm->diags, "E-VM-CAST", IR_NARROW_F32_MSG); return false;
                    }
                } else {
                    // S3/D9: 폭 절단은 **트랩**이 기본. narrow_wrap / narrow_sat 이 정책을 고른다.
                    proven_u8 nb = (proven_u8)((in->a & 0xff) * 8);   // 바이트 → 비트
                    proven_i64 x;
                    bool nsign = (in->a & IR_SGN_BIT) != 0;   // ★ widen 은 대상 부호를 싣는다 → 부호 범위로 판정(전역성). narrow 는 무부호(손실 트랩 계약 유지)
                    // ★★ 2026-11-11 (W-20261111-0940 O2 · 정본 §6.2.16 (2)(3)) — **부동 → 정수는 소수부를 버린 정수부가 대상에 들어가야 한다.**
                    //   전엔 `(i64)` 로 먼저 바꿨다: 64 비트 대상에서 범위 검사가 없었고(`cast u64 <-1.0>` 이 2^64 − 1 · `cast u64 <1e30>` 이 2^63 ·
                    //   `cast i64 <1e30>` 이 −2^63) C 에서는 정의되지 않은 변환이었다. 이제 부동의 참값으로 잰다(NaN 은 어디에도 안 든다).
                    bool ffits = true, fsrc = false;
                    if (v.tag == VMV_INT) x = v.i;
                    else if (v.tag == VMV_FLT) {
                        double t_ = trunc(vmv_f(v)); fsrc = true;
                        const double two63_ = 9223372036854775808.0, two64_ = 18446744073709551616.0;
                        const double hi_ = nb >= 64 ? (nsign ? two63_ : two64_) : ldexp(1.0, nsign ? nb - 1 : nb);   // 위 한도(그 값은 안 든다)
                        const double lo_ = nsign ? -(nb >= 64 ? two63_ : ldexp(1.0, nb - 1)) : 0.0;
                        ffits = t_ == t_ && t_ >= lo_ && t_ < hi_;
                        if (!(t_ == t_)) x = 0;
                        else if (t_ >= two63_) x = (proven_i64)(t_ >= two64_ ? ~(proven_u64)0 : (proven_u64)t_);
                        else if (t_ < -two63_) x = INT64_MIN;
                        else x = (proven_i64)t_;
                    }
                    else { vm_diag(vm->diags, "E-VM-TYPE", "cast needs a scalar"); return false; }
                    // RFC-0149 §6.12 — 원천의 부호를 알면 64 비트 경계를 제대로 가른다: 부호 없는 원천의 «음수» 는 2^63 이상의 값이고,
                    //   부호 있는 원천의 음수는 부호 없는 대상에 들어가지 않는다. 모르면 전과 같다.
                    bool src_big = fsrc ? (x < 0 && vmv_f(v) > 0) : ((in->a & IR_SRC_UNS) && x < 0);   // 참값 ≥ 2^63
                    bool src_neg = fsrc ? vmv_f(v) <= -1.0 : ((in->a & IR_SRC_SGN) && x < 0);          // 참값 < 0
                    bool fits = fsrc ? ffits : src_big ? (!nsign && nb >= 64) : (src_neg && !nsign) ? false : (nb >= 64 || ity_fits(x, nb, nsign));
                    if (in->a & IR_POL_CHK) {   // narrow_try: option τ
                        if (!fits) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                        if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL",
                        "the VM's box pool is exhausted. `some(v)` / `ok(v)` wrap a value, and this "
                        "interpreter puts each one in a fixed pool. This is a limit OF THE VM, not "
                        "a defect in your program — the native build lowers option/result to a "
                        "(tag, value) PAIR in registers and boxes nothing"); return false; }
                        vm->boxes[vm->nbox] = vmv_int(x);
                        stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                        break;
                    }
                    if (fits) { stack[sp++] = vmv_int(x); break; }
                    if (in->a & IR_POL_WRAP) { stack[sp++] = vmv_int(ity_wrap(fsrc ? (proven_i64)vm_f2wrap(vmv_f(v)) : x, nb, nsign)); break; }
                    if (in->a & IR_POL_SAT)  {
                        proven_i64 sv = src_big ? ity_hi(nb, nsign)   // 위로 넘쳤다 → 대상의 가장 큰 값(★ 2026-11-14 BTS casting_rules: 64 비트 부호 없는 대상은 2^64 − 1 — 전엔 INT64_MAX)
                                      : (src_neg && !nsign) ? 0 : ity_sat(x, nb, nsign);
                        stack[sp++] = vmv_int(sv); break;
                    }
                    vm_diag(vm->diags, (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-CAST",
                            (in->a & IR_POL_PROVEN)
                              ? "interval analysis claimed this narrowing always fits, but it did not"
                              : "value does not fit the target width (use narrow_wrap / narrow_sat / narrow_try)");
                    return false;
                }
                break;
            }
            case IRW_NOT:
                if (sp && stack[sp - 1].tag == VMV_MASK) {   // mask lift
                    proven_u64 lm = (stack[sp - 1].box >= 64) ? ~0ull : ((1ull << stack[sp - 1].box) - 1);
                    stack[sp - 1].i = (proven_i64)(~(proven_u64)stack[sp - 1].i & lm);
                } else if (sp && stack[sp - 1].tag == VMV_INT) {
                    stack[sp - 1].i = !stack[sp - 1].i;
                }
                break;
            // ★ **뒤로 가는 분기가 곧 루프다** — 반복 하나가 만든 벡터는 거기서 죽는다(RFC-0089 B).
            case IRW_BR:    if ((proven_size_t)in->a <= pc) { a->sp = sp; if (a->d->nwin) vm_fw_gc(a); vm_pool_gc(vm, a); }
                            pc = (proven_size_t)in->a - 1; break;
            case IRW_SWITCH: {   // ★ RFC-0081 MM9-B2 — 계산 점프 테이블. v 를 pop → 뒤 BR 런의 v번째로.
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "switch value is not an int/tag"); return false; }
                proven_i64 n = in->a;
                proven_i64 off = (v.i >= 0 && v.i < n) ? v.i : n;   // 범위 밖 → default(N번째)
                pc = pc + (proven_size_t)off;   // pc=SWITCH 위치; +off 뒤 루프 pc++ → SWITCH+1+off = off번째 BR
                break;
            }
            case IRW_BRZ: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "branch condition is not a bool/int"); return false; }
                if (v.i == 0) {
                    if ((proven_size_t)in->a <= pc) { a->sp = sp; if (a->d->nwin) vm_fw_gc(a); vm_pool_gc(vm, a); }
                    pc = (proven_size_t)in->a - 1;
                }
                break;
            }
            case IRW_RET:   *ret = sp ? stack[sp - 1] : vmv_int(0); return true;
            case IRW_LEN: {
                if (sp > 0 && stack[sp - 1].tag == VMV_REF) {   // ★ 참조를 따라간다
                    bool thr_; vmv_t d_ = vm_through(vm, stack[sp - 1], false, &thr_);
                    if (!thr_) return false;
                    stack[sp - 1] = d_;
                }
                if (sp == 0 || (stack[sp - 1].tag != VMV_SLICE && stack[sp - 1].tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "len needs a slice"); return false;
                }
                stack[sp - 1] = vmv_int((proven_i64)stack[sp - 1].n);
                break;
            }
            case IRW_ISTORE: {   // ★ 슬라이스 원소 쓰기: slice|varray, i, v → ()
                if (sp < 3) return false;
                vmv_t vv = stack[--sp], iv = stack[--sp];
                bool thr_; vmv_t sv = vm_through(vm, stack[--sp], true, &thr_);   // ★ 쓰기 — write=true
                if (!thr_) return false;
                // ★★★ **aggregate 슬라이스 저장** (RFC-0080 — AST 아레나): 원소가 구조체(또는
                //   페이로드 enum 레이아웃)면 슬롯은 스칼라가 아니라 **레코드**를 받는다. 레코드의
                //   필드를 구조체 레이아웃의 오프셋에 인코딩한다(뷰 읽기의 역연산).
                if (sv.tag == VMV_VARRAY && (sv.i & IR_ROW_BIT)) {   // §13.10 — 줄은 칸마다 쓰거나 copy 로 바꾼다
                    vm_diag(vm->diags, "E-VM-TYPE", "a whole row is not stored with `set (index …)` — write its cells, or `copy` a row into it");
                    return false;
                }
                bool is_structarr = (sv.tag == VMV_VARRAY) && (sv.i & IR_STRUCT_BIT);
                // ★★★ **읽은 것을 다시 쓸 수 있어야 한다** (2026-07-26). 구조체 슬라이스의 원소를
                //   읽으면 **VIEW**(바이트를 가리키는 창)가 나오는데, 저장은 **REC**(만들어진
                //   레코드)만 받고 있었다 ⇒ `set (index s i) (index s j)` 즉 **맞바꾸기가
                //   불가능**했다. 그래서 구조체 슬라이스를 제자리에서 정렬할 수가 없었다.
                //   읽기는 되고 쓰기는 안 되는 비대칭은 기능의 절반이 아니라 **못 쓰는 기능**이다.
                bool view_val = is_structarr && vv.tag == VMV_VIEW;
                if ((sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY) || iv.tag != VMV_INT ||
                    (!is_structarr && vv.tag != VMV_INT && vv.tag != VMV_FLT) ||
                    (is_structarr && vv.tag != VMV_REC && vv.tag != VMV_VIEW)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "set index needs a slice + an int + a value");
                    return false;
                }
                if (iv.i < 0 || (proven_size_t)iv.i >= sv.n) {
                    // 읽기와 같은 규칙: 제거됐다고 표시된 검사가 실패하면 **분석의 오류**다.
                    vm_diag(vm->diags, (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-BOUNDS",
                            (in->a & IR_POL_PROVEN)
                              ? "an index-store bounds check was eliminated but the index is OUT OF "
                                "BOUNDS — the analysis is UNSOUND (compiler bug)"
                              : "slice index out of bounds on write (panic)");
                    return false;
                }
                if (is_structarr) {
                    proven_i32 si = (proven_i32)((sv.i >> 20) & IR_SIDX_MASK);
                    const low_ir_struct_t *st = &vm->ir->structs[si];
                    proven_u8 *base = (proven_u8 *)(void *)(uintptr_t)sv.p +
                                      (proven_size_t)iv.i * (proven_size_t)sv.box;
                    if (view_val) {
                        // ★ 뷰 → 슬롯: 바이트를 그대로 옮긴다(레이아웃이 같으므로 재인코딩이
                        //   필요 없다). memmove 인 이유는 같은 배열 안의 두 자리를 맞바꿀 때
                        //   원본과 대상이 **겹칠 수 있기** 때문이다.
                        proven_size_t nb = (proven_size_t)sv.box;
                        if ((proven_size_t)vv.n < nb) nb = (proven_size_t)vv.n;
                        memmove(base, (const void *)(uintptr_t)vv.p, nb);
                        break;
                    }
                    for (proven_size_t z = 0; z < (proven_size_t)sv.box; z++) base[z] = 0;
                    vmrec_t *r = VM_RECV(vm, vv);
                    const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
                    for (proven_size_t fi = 0; fi < st->nf; fi++) {   // 레이아웃 필드마다 레코드에서 찾아 인코딩
                        for (proven_size_t q = 0; q < r->nfields; q++) {
                            if (!proven_u8str_view_eq(mk->fields[q], st->f[fi].name)) continue;
                            if (st->f[fi].arrn) {                // ★ T2b-3d ⓓ — 배열 칸은 바이트를 그 자리에
                                if (!vm_arr_copy(vm, &st->f[fi], VM_F(*r, q), base + st->f[fi].off)) return false;
                                break;
                            }
                            if (st->is_shadow && st->f[fi].slmeta) {   // ★ 2026-10-31 — 슬라이스 칸(그림자 배치): (주소, 길이) 두 낱말
                                const vmv_t sv2 = VM_F(*r, q);
                                if (sv2.tag != VMV_SLICE && sv2.tag != VMV_VARRAY) { vm_diag(vm->diags, "E-VM-TYPE", "a slice field takes a slice"); return false; }
                                const proven_u8 *pp = sv2.p; proven_u64 pn = (proven_u64)sv2.n;
                                memcpy(base + st->f[fi].off, &pp, sizeof pp); memcpy(base + st->f[fi].off + low_ptr_slot(), &pn, 8);
                                break;
                            }
#if defined(__SIZEOF_INT128__)
                            if (st->f[fi].size == 16) { vm_put16(base + st->f[fi].off, VM_F(*r, q), st->f[fi].be); break; }   // ★ RFC-0151 §9.4.1
#endif
                            proven_u64 x = (VM_F(*r, q).tag == VMV_FLT)
                                             ? ir_f_to_bits(ir_bits_to_f((proven_u64)VM_F(*r, q).i, 8), st->f[fi].size)
                                             : (proven_u64)VM_F(*r, q).i;
                            if (!vm_en_tonum(vm->ir, &st->f[fi], &x)) { vm_diag(vm->diags, "E-VM-TYPE", "an enum field holds no variant"); return false; }
                            proven_u8 *fp = base + st->f[fi].off;
                            if (st->f[fi].be)
                                for (proven_u8 kk = 0; kk < st->f[fi].size; kk++)
                                    fp[kk] = (proven_u8)(x >> (8 * (st->f[fi].size - 1 - kk)));
                            else
                                for (proven_u8 kk = 0; kk < st->f[fi].size; kk++)
                                    fp[kk] = (proven_u8)(x >> (8 * kk));
                            break;
                        }
                    }
                    break;
                }
                // 가변성은 **정적으로** 강제된다(E-TYPE-MUT — 아래 typecheck).
                // 런타임 슬라이스 값에는 mut 표시가 없다(포인터가 const 다). 그것을 정직하게 적는다.
                if (sv.tag == VMV_SLICE) {
                    ((proven_u8 *)(void *)(uintptr_t)sv.p)[iv.i] = (proven_u8)(vv.i & 0xff);
                } else {
                    // ★ 타입 있는 배열 — 원소를 **인코딩**한다(네이티브 = little-endian).
                    proven_u64 x = (sv.i & IR_FLT_BIT) ? ir_f_to_bits(vv.tag == VMV_FLT ? ir_bits_to_f((proven_u64)vv.i, 8)
                                                                         : (double)vv.i,
                                                        (proven_u8)sv.box)
                                        : (proven_u64)vv.i;
                    proven_u8 *p = (proven_u8 *)(void *)(uintptr_t)sv.p +
                                   (proven_size_t)iv.i * (proven_size_t)sv.box;
#if defined(__SIZEOF_INT128__)
                    if (sv.box == 16) { vm_put16(p, vv, false); break; }   // ★ RFC-0151 §9.4.1
#endif
                    for (proven_i32 k = 0; k < sv.box; k++) p[k] = (proven_u8)((x >> (8 * k)) & 0xff);
                }
                break;
            }
            case IRW_INDEX: {
                if (sp < 2) return false;
                vmv_t iv = stack[--sp];
                bool thr_; vmv_t sv = vm_through(vm, stack[--sp], false, &thr_);   // ★ 참조를 따라간다
                if (!thr_) return false;
                if (iv.tag != VMV_INT || (sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "index needs slice + int"); return false;
                }
                if (iv.i < 0 || (proven_size_t)iv.i >= sv.n) {
                    // ★ RFC-0055 D5: 제거됐다고 표시된 검사가 실패하면 그것은 **분석의 오류**다.
                    //   VM 은 검사를 유지하고 스스로를 고발한다 — 퍼저가 이 분석의 검증기가 된다.
                    vm_diag(vm->diags, (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-BOUNDS",
                            (in->a & IR_POL_PROVEN)
                              ? "index bounds check was eliminated but the index is OUT OF BOUNDS "
                                "— the interval/relational analysis is UNSOUND (this is a compiler bug)"
                              : "slice index out of bounds (panic)");
                    return false;
                }
                if (sv.tag == VMV_SLICE) { stack[sp++] = vmv_int((proven_i64)sv.p[iv.i]); break; }
                // ★ §13.10 — 줄의 배열의 원소는 **그 줄을 보는 슬라이스**다(무복사)
                if (sv.i & IR_ROW_BIT) {
                    proven_u8 ie = (proven_u8)(sv.i & 0xff);
                    const proven_u8 *rp = sv.p + (proven_size_t)iv.i * (proven_size_t)sv.box;
                    proven_size_t sub = (proven_size_t)((sv.i & IR_ROWSUB_MASK) >> IR_ROWSUB_SHIFT);
                    if (sub && sub < vm->ir->nrowsh && vm->ir->rowsh_rb[sub]) {   // ★ RFC-0155 §8-6 — 줄이 다시 줄의 배열이다: 아래 줄의 배열 보기
                        proven_size_t crb = vm->ir->rowsh_rb[sub];
                        stack[sp++] = (vmv_t){ .tag = VMV_VARRAY,
                                               .i = IR_ROW_BIT | (sv.i & (0xff | IR_FLT_BIT | IR_SGN_BIT)) | ((proven_i64)vm->ir->rowsh_sub[sub] << IR_ROWSUB_SHIFT),
                                               .p = rp, .n = (proven_size_t)sv.box / crb, .box = (proven_i32)crb };
                        break;
                    }
                    if (ie <= 1 && !(sv.i & (IR_FLT_BIT | IR_SGN_BIT)))
                        stack[sp++] = (vmv_t){ .tag = VMV_SLICE, .p = rp, .n = (proven_size_t)sv.box };
                    else
                        stack[sp++] = (vmv_t){ .tag = VMV_VARRAY, .i = sv.i & (IR_FLT_BIT | IR_SGN_BIT), .p = rp,
                                               .n = (proven_size_t)sv.box / (ie ? ie : 1), .box = (proven_i32)(ie ? ie : 1) };
                    break;
                }
                // ★ 구조체 배열의 원소는 **구조체 뷰**다(무복사). `field` 가 바로 먹는다.
                if (sv.i & IR_STRUCT_BIT) {
                    proven_i32 si = (proven_i32)((sv.i >> 20) & IR_SIDX_MASK);
                    stack[sp++] = (vmv_t){ .tag = VMV_VIEW,
                                           .p = sv.p + (proven_size_t)iv.i * (proven_size_t)sv.box,
                                           .n = (proven_size_t)sv.box, .box = si };
                    break;
                }
                proven_u64 x = 0;   // typed array: decode one element (native = le)
                const proven_u8 *p = sv.p + (proven_size_t)iv.i * (proven_size_t)sv.box;
#if defined(__SIZEOF_INT128__)
                if (sv.box == 16) { stack[sp++] = vm_get16(p, false); break; }   // ★ RFC-0151 §9.4.1
#endif
                for (proven_i32 k = sv.box; k-- > 0; ) x = (x << 8) | p[k];
                // ★ 원소가 **부호형**이면 부호 확장한다 — 타입이 이미 그렇게 말했다.
                //   (안 하면 slice i8 의 0xFF 가 255 로, slice i32 의 -1 이 4294967295 로 샌다.)
                stack[sp++] = (sv.i & IR_FLT_BIT)
                                ? vmv_flt(ir_bits_to_f(x, (proven_u8)sv.box))
                                : vmv_int((sv.i & IR_SGN_BIT)
                                            ? ity_wrap((proven_i64)x, (proven_u8)(sv.box * 8), true)
                                            : (proven_i64)x);
                break;
            }
            // ★★★ **배열 내용 술어 검사** — 모든 원소가 cmp N 인지 훑는다(진입 계약).
            case IRW_ELEMCK: {
                if (sp < 2) return false;
                vmv_t nv = stack[--sp], sv = stack[--sp];
                if (nv.tag != VMV_INT || (sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "elem_* needs a slice + int"); return false;
                }
                int cmp = (int)(in->a & 3); proven_i64 N = nv.i; bool ok = true;
                int esz = (sv.tag == VMV_SLICE) ? 1 : (sv.box ? sv.box : 8);
                for (proven_size_t i = 0; i < sv.n && ok; i++) {
                    proven_i64 e;
                    if (sv.tag == VMV_SLICE) e = (proven_i64)sv.p[i];
                    else {
                        proven_u64 x = 0; const proven_u8 *p = sv.p + i * (proven_size_t)esz;
#if defined(__SIZEOF_INT128__)
                        if (esz == 16) {   // ★ RFC-0151 §9.4.1 — 128 비트 원소를 64 비트 N 과 값으로 견준다
                            vm_u128 u = vmv_wv(vm_get16(p, false));
                            bool sg = (sv.i & IR_SGN_BIT) != 0;
                            int c3 = sg ? ((vm_i128)u < (vm_i128)N ? -1 : (vm_i128)u > (vm_i128)N) : (N < 0 ? 1 : (u < (vm_u128)(proven_u64)N ? -1 : u > (vm_u128)(proven_u64)N));
                            ok = cmp == 0 ? (c3 < 0) : cmp == 1 ? (c3 <= 0) : cmp == 2 ? (c3 > 0) : (c3 >= 0);
                            continue;
                        }
#endif
                        for (proven_i32 k = esz; k-- > 0; ) { x = (x << 8) | p[k]; }
                        e = (proven_i64)x;
                    }
                    ok = cmp == 0 ? (e <  N) : cmp == 1 ? (e <= N) : cmp == 2 ? (e >  N) : (e >= N);
                }
                stack[sp++] = vmv_int(ok ? 1 : 0);
                break;
            }
            // ★ SPEC-004 §190 T0 — 비트 재해석. **폭은 안 바꾼다**(그건 변환이지 재해석이 아니다).
            case IRW_BITCAST: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                proven_u8 sz = (proven_u8)(in->a & 0xff);
                bool flt = (in->a & IR_FLT_BIT) != 0, sgn = (in->a & IR_SGN_BIT) != 0;
                proven_u64 bits;
                // ★ 2026-11-25 (RFC-0157 §8-18 · 정본 §8.7.1 (3b)) — 정수 레인의 벡터 → 크기가 같은 부호 없는 정수. 레인 0 이 가장 아랫 비트(수의 뜻 —
                //   바이트 차례와 무관하다), 그래서 메모리를 베끼지 않고 밀고 잇는다. 16 바이트면 위 절반은 값 칸의 `n` 에 든다(vmv_w 와 같은 자리).
                if (v.tag == VMV_VEC) {
                    const proven_u8 vn_ = vm->vecs[v.box].n, ve_ = vm->vecs[v.box].esz;
                    if (vm->vecs[v.box].flt || flt || sgn || (unsigned)vn_ * ve_ != sz || (sz != 1 && sz != 2 && sz != 4 && sz != 8 && sz != 16)) {
                        vm_diag(vm->diags, "E-VM-TYPE", "bit_cast of a vector needs integer lanes and an unsigned integer of the same size"); return false; }
                    proven_u64 lo = 0, hi = 0;
                    const proven_u64 em_ = ve_ >= 8 ? ~0ull : ((1ull << (8 * ve_)) - 1);
                    for (proven_u8 q = 0; q < vn_; q++) {
                        const proven_u64 x = vm->vecs[v.box].l[q] & em_;
                        const unsigned at = 8u * ve_ * q;   // 이 레인의 아랫 비트 자리
                        if (at < 64) lo |= x << at; else hi |= x << (at - 64);
                    }
                    stack[sp++] = (vmv_t){ .tag = VMV_INT, .i = (proven_i64)lo, .n = (proven_size_t)hi };
                    break;
                }
                // ★ 2026-11-26 (known-defects/bitcast-128-scalar-upper-half) — 16 바이트 정수끼리(i128 ↔ u128)는 같은 비트다. 전엔 아래 64 비트
                //   `bits` 로 내려 위 절반(`n`)을 버렸다: `bit_cast u128 <i128 −1>` 이 2^64 − 1. 두 뒤끝이 같이 틀려 대조에 안 보였다.
                if (v.tag == VMV_INT && sz == 16 && !flt) { stack[sp++] = (vmv_t){ .tag = VMV_INT, .i = v.i, .n = v.n }; break; }
                if (v.tag == VMV_FLT) bits = ir_f_to_bits(vmv_f(v), sz);
                else if (v.tag == VMV_INT) {
                    bits = (proven_u64)v.i;
                    if (sz < 8) bits &= (1ull << (sz * 8)) - 1;      // 폭만큼만 본다
                } else { vm_diag(vm->diags, "E-VM-TYPE", "bit_cast needs a plain scalar"); return false; }
                if (flt) { stack[sp++] = vmv_flt(ir_bits_to_f(bits, sz)); break; }
                proven_i64 out2 = (proven_i64)bits;
                if (sgn && sz < 8) {                                  // 부호 확장 — 같은 비트, 다른 해석
                    proven_u64 sb = 1ull << (sz * 8 - 1);
                    if (bits & sb) out2 = (proven_i64)(bits | ~((1ull << (sz * 8)) - 1));
                }
                stack[sp++] = vmv_int(out2);
                break;
            }
            case IRW_VARRAY: {
                if (sp == 0) return false;
                vmv_t b = stack[--sp];
                // ★ W-20261210-0931 — 구조체 원소의 크기는 구조체 표에서 읽는다(메타 바이트는 255 B 를 넘으면 0 — IR_SMETA_SZ)
                const proven_size_t vsx_ = (proven_size_t)((in->a >> 20) & IR_SIDX_MASK);
                proven_size_t esz = ((in->a & IR_STRUCT_BIT) && !(in->a & IR_ROW_BIT) && vsx_ < vm->ir->nstructs)
                                        ? (proven_size_t)vm->ir->structs[vsx_].total : (proven_size_t)(in->a & 0xff);
                if (!esz) { vm_diag(vm->diags, "E-VM-VIEW", "view_array: an element of size 0 (panic)"); return false; }
                bool eflt = (in->a & IR_FLT_BIT) != 0;
                // ★★★ **멱등이어야 한다.** `slice T`(T ≠ u8) 파라미터는 진입에서 VARRAY 로 감싼다.
                //   그런데 그 값을 **다른 op 에 넘기면** 그쪽 진입에서 **또 감쌌다** —
                //   VARRAY 위에 VARRAY → "view_array needs a byte slice".
                //   즉 **타입 있는 슬라이스를 op 사이로 넘길 수가 없었다.**
                //   `slice u32` 든 `slice <struct>` 든 전부. 그리고 픽스처가 전부 CLI 에서 직접
                //   받기만 했기 때문에 **아무도 못 봤다** — PRINCIPLES.md §0 교훈 6 그대로.
                //   (세 번째 진짜 프로그램이 찾았다. `match` 함정도 그랬다.)
                if (b.tag == VMV_VARRAY) { stack[sp++] = b; break; }   // 이미 감싸여 있다
                if (b.tag != VMV_SLICE) { vm_diag(vm->diags, "E-VM-TYPE", "view_array needs a byte slice"); return false; }
                if (in->a & IR_ROW_BIT) {                            // ★ §13.10 — 줄의 배열: .box = 줄 바이트
                    proven_size_t rb = (proven_size_t)(((proven_u64)in->a >> 32) & 0xffffffu);
                    if (!rb || b.n % rb) { vm_diag(vm->diags, "E-VM-VIEW", "an array of rows needs a whole number of rows (panic)"); return false; }
                    stack[sp++] = (vmv_t){ .tag = VMV_VARRAY, .i = IR_ROW_BIT | (in->a & (0xff | IR_FLT_BIT | IR_SGN_BIT | IR_ROWSUB_MASK)),
                                           .p = b.p, .n = b.n / rb, .box = (proven_i32)rb };
                    break;
                }
                if (b.n % esz) { vm_diag(vm->diags, "E-VM-VIEW", "view_array: slice length is not a multiple of the element size (panic)"); return false; }
                // ★ 원소가 **구조체**면 그 사실을 나른다 — 그러면 `index` 가 정수가 아니라
                //   **구조체 뷰**를 준다(무복사). 구조체 배열은 시스템 프로그래밍의 기본 모양이다.
                // ★ 원소 종류를 값에 싣는다: 부동(IR_FLT_BIT)·부호(IR_SGN_BIT)·구조체.
                //   부호 비트가 있어야 `index` 가 부호 확장을 한다(구멍이었다: 부호형이 무부호로 샜다).
                proven_i64 etag = (in->a & IR_STRUCT_BIT)
                                    ? (IR_STRUCT_BIT | (((in->a >> 20) & IR_SIDX_MASK) << 20))
                                    : ((eflt ? IR_FLT_BIT : 0) | (in->a & IR_SGN_BIT));
                stack[sp++] = (vmv_t){ .tag = VMV_VARRAY, .i = etag, .p = b.p, .n = b.n / esz, .box = (proven_i32)esz };
                break;
            }
            case IRW_LBUF: {   // ★ T2b-2 — 틀 안 나열 자리: 0 으로 채우고 쓸 수 있는 바이트 슬라이스를 민다
                proven_size_t off = (proven_size_t)((proven_u64)in->a & 0xffffffffu);
                proven_size_t len = (proven_size_t)((proven_u64)in->a >> 32);
                if (!a->lbuf || off + len > a->lbuf_cap) { vm_diag(vm->diags, "E-VM-TYPE", "frame list slot outside the frame (compiler bug)"); return false; }
                memset(a->lbuf + off, 0, len);
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = (vmv_t){ .tag = VMV_SLICE, .p = a->lbuf + off, .n = len };
                break;
            }
            case IRW_SCOPY: {   // ★ RFC-0132 P3 — 내용 복사(겹쳐도 옳게)
                if (sp < 2) return false;
                vmv_t sv = stack[--sp];
                bool thr_; vmv_t dv = vm_through(vm, stack[--sp], true, &thr_);
                if (!thr_) return false;
                bool tf_; sv = vm_through(vm, sv, false, &tf_);
                if (!tf_) return false;
                if ((dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY) || (sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "copy needs two slices"); return false;
                }
                proven_size_t db = dv.tag == VMV_SLICE ? dv.n : dv.n * (proven_size_t)dv.box;
                proven_size_t sb = sv.tag == VMV_SLICE ? sv.n : sv.n * (proven_size_t)sv.box;
                if (db != sb) { vm_diag(vm->diags, "E-VM-COPY", "copy: the two slices are not the same length (panic)"); return false; }
                memmove((void *)dv.p, sv.p, db);
                stack[sp++] = vmv_int(0);
                break;
            }
            case IRW_XCHK: {   // ★★★ REQ-0036 — 쓰는 조각이 다른 조각과 겹치면 멈춘다(바이트 자리로 · 빈 조각은 안 겹친다 · lw_xchk 와 같은 뜻)
                if (sp < 2) return false;
                vmv_t y = stack[--sp], x = stack[--sp];
                bool xs = x.tag == VMV_SLICE || x.tag == VMV_VARRAY || x.tag == VMV_VIEW, ys = y.tag == VMV_SLICE || y.tag == VMV_VARRAY || y.tag == VMV_VIEW;
                if (xs && ys) {
                    uintptr_t a0 = (uintptr_t)x.p, b0 = (uintptr_t)y.p;
                    proven_size_t an = x.tag == VMV_VARRAY ? x.n * (proven_size_t)x.box : x.n, bn = y.tag == VMV_VARRAY ? y.n * (proven_size_t)y.box : y.n;
                    if (an && bn && a0 < b0 + bn && b0 < a0 + an && !(in->a == IR_XCHK_IN && a0 == b0 && an == bn)) {
                        vm_diag(vm->diags, "E-VM-EXCL", in->a == IR_XCHK_WW ? "two slices this op writes overlap (§8.12(6)) (panic)"
                                : in->a == IR_XCHK_WR ? "a slice this op writes overlaps a slice it reads, and the op does not declare `inplace` for the pair (§8.12(7)) (panic)"
                                : "a slice this op writes overlaps a slice it reads without being the same range (§8.12(7)) (panic)");
                        return false;
                    }
                }
                stack[sp++] = vmv_int(0);
                break;
            }
            case IRW_BFILL: {   // ★ §13.7 — 받은 바이트를 나열의 본으로 채운다
                if (sp < 1) return false;
                proven_size_t len = (proven_size_t)((proven_u64)in->a >> 32), si1 = (proven_size_t)((proven_u64)in->a & 0xffffffffu);
                vmv_t s = stack[sp - 1];
                if (s.tag != VMV_SLICE || s.n < len) { vm_diag(vm->diags, "E-VM-TYPE", "the allocator gave fewer bytes than the list needs"); return false; }
                proven_u8 *p = (proven_u8 *)(void *)s.p;
                if (si1) memcpy(p, vm->ir->strs[si1 - 1].ptr, len); else memset(p, 0, len);
                stack[sp - 1] = (vmv_t){ .tag = VMV_SLICE, .p = s.p, .n = len };
                break;
            }
            case IRW_LBUFC: {   // ★ T2b-3 — 틀 안 자리를 상수 본으로 채운다
                proven_size_t off = (proven_size_t)((proven_u64)in->a & 0xffffffffu);
                proven_u8str_view_t tv = vm->ir->strs[(proven_u64)in->a >> 32];
                if (!a->lbuf || off + tv.size > a->lbuf_cap) { vm_diag(vm->diags, "E-VM-TYPE", "frame list slot outside the frame (compiler bug)"); return false; }
                memcpy(a->lbuf + off, tv.ptr, tv.size);
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = (vmv_t){ .tag = VMV_SLICE, .p = a->lbuf + off, .n = tv.size };
                break;
            }
            case IRW_STR: {
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                proven_u8str_view_t s = vm->ir->strs[in->a];
                proven_u8 ew = vm->ir->strew[in->a];
                if (vm->ir->strrel && vm->ir->strrel[in->a]) {   // ★ 주소를 품은 상수 — 주소를 채운 사본
                    const proven_u8 *rb = vm_rel_bytes(vm->ir, (proven_size_t)in->a);
                    if (!rb) { vm_diag(vm->diags, "E-VM-OOM", "no memory for a constant holding addresses"); return false; }
                    s.ptr = rb;
                }
                // ★ 폭 1 이면 여태처럼 **바이트 슬라이스**다(표면 불변).
                //   폭 2·4 는 이미 있는 **타입 있는 배열**로 민다 — 새 값 종류 0.
                //   `n` 은 **원소 수**다(바이트 수가 아니다): `len u"AB"` = 2.
                if (ew <= 1) stack[sp++] = (vmv_t){ .tag = VMV_SLICE, .p = s.ptr, .n = s.size };
                else stack[sp++] = (vmv_t){ .tag = VMV_VARRAY, .i = 0, .p = s.ptr,
                                            .n = s.size / ew, .box = (proven_i32)ew };
                break;
            }
            case IRW_SWAP: {   // ★ slice, i, j → () : 두 원소를 맞바꾼다 (원소 타입 무관)
                if (sp < 3) return false;
                vmv_t jv = stack[--sp], iv = stack[--sp];
                bool thr_; vmv_t sv = vm_through(vm, stack[--sp], true, &thr_);   // 쓰기다
                if (!thr_) return false;
                if ((sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY) || iv.tag != VMV_INT || jv.tag != VMV_INT) {
                    vm_diag(vm->diags, "E-VM-TYPE", "swap needs a slice + two ints"); return false;
                }
                if (iv.i < 0 || jv.i < 0 || (proven_size_t)iv.i >= sv.n || (proven_size_t)jv.i >= sv.n) {
                    vm_diag(vm->diags, "E-VM-BOUNDS", "swap index out of bounds (panic)"); return false;
                }
                // 원소 크기 = 타입 있는 배열이면 box, 아니면 1(바이트 슬라이스).
                proven_size_t esz = (sv.tag == VMV_VARRAY && sv.box > 0) ? (proven_size_t)sv.box : 1;
                proven_u8 *base = (proven_u8 *)(void *)(uintptr_t)sv.p;
                proven_u8 *pa = base + (proven_size_t)iv.i * esz;
                proven_u8 *pb = base + (proven_size_t)jv.i * esz;
                for (proven_size_t z = 0; z < esz; z++) { proven_u8 tmp = pa[z]; pa[z] = pb[z]; pb[z] = tmp; }
                // ★ 값을 하나 남긴다 — 문장 자리에서 뒤따르는 `drop` 과 짝을 맞춘다.
                //   안 남기면 drop 이 **밑의 값을 지운다**(VM 은 우연히 통과하고 네이티브는
                //   태그 경로로 떨어져 조용히 아무 일도 안 했다 — 조용히 틀린 답의 전형).
                stack[sp++] = vmv_int(0);
                break;
            }
            case IRW_SUBSLICE: {
                if (sp < 3) return false;
                vmv_t hi = stack[--sp], lo = stack[--sp];
                bool thr_; vmv_t sv = vm_through(vm, stack[--sp], false, &thr_);   // ★ 참조를 따라간다
                if (!thr_) return false;
                if (sv.tag == VMV_VIEW) sv = (vmv_t){ .tag = VMV_SLICE, .p = sv.p, .n = sv.n };   // ★ RFC-0150 §6.0.6 — 마디의 바이트(돌려주기)
                if ((sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY) || lo.tag != VMV_INT || hi.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "subslice needs slice + ints"); return false; }
                if (lo.i < 0 || hi.i < lo.i || (proven_size_t)hi.i > sv.n) { vm_diag(vm->diags, "E-VM-BOUNDS", "subslice out of bounds (panic)"); return false; }
                // ★★★ **타입 있는 배열도 자를 수 있어야 한다** (2026-07-20, SoA 시범이 잡았다).
                //   전엔 `VMV_SLICE` 만 받아 `subslice` 가 **`slice u8` 전용**이었다 — `slice u32`·
                //   `slice u64` 는 E-VM-TYPE 이었다. SoA 는 필드마다 **타입 있는 배열**을 쓰므로
                //   정면으로 막혔다. ★ 아무 픽스처도 타입 있는 슬라이스를 자른 적이 없어서
                //   여태 안 보였다(교훈 6 — 픽스처의 모양이 감사의 시야다).
                //   ⇒ VARRAY 는 `.n` 이 **원소 수**이고 `.box` 가 원소 크기다: 자를 때 바이트
                //     오프셋은 **원소 크기를 곱해야** 하고, 원소 종류(`.box`·`.i`)는 물려준다.
                if (sv.tag == VMV_VARRAY)
                    stack[sp++] = (vmv_t){ .tag = VMV_VARRAY, .i = sv.i,
                                           .p = sv.p + (proven_size_t)lo.i * (proven_size_t)sv.box,
                                           .n = (proven_size_t)(hi.i - lo.i), .box = sv.box };
                else
                stack[sp++] = (vmv_t){ .tag = VMV_SLICE, .p = sv.p + lo.i, .n = (proven_size_t)(hi.i - lo.i) };
                break;
            }
            case IRW_WRAP_OK: {
                if (sp == 0) return false;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). \u2605 The emitted C does NOT share this fate for a plain `option u64`: its fast path carries option/result as a (tag, value) PAIR with no pool at all, so the same loop keeps running natively — this is a DIVERGENCE between the backends, not your program being too big"); return false; }
                vm->boxes[vm->nbox] = stack[--sp];
                if (!vm_promote(vm, &vm->boxes[vm->nbox])) return false;   // ★ RFC-0132 P4e — 짐은 풀에 산다
                stack[sp++] = (vmv_t){ .tag = VMV_OK, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★ option 생성자 (RFC-0043 D5 — *"OOM 은 값이다"*).
            //   소비자(`is_some`·`some_value`)는 **있었는데** 생성자가 **없었다.**
            case IRW_WRAP_SOME: {
                if (sp == 0) return false;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). \u2605 The emitted C does NOT share this fate for a plain `option u64`: its fast path carries option/result as a (tag, value) PAIR with no pool at all, so the same loop keeps running natively — this is a DIVERGENCE between the backends, not your program being too big"); return false; }
                vm->boxes[vm->nbox] = stack[--sp];
                if (!vm_promote(vm, &vm->boxes[vm->nbox])) return false;   // ★ RFC-0132 P4e — 짐은 풀에 산다
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_WRAP_NONE:
                if (sp >= VM_STACK) return false;
                stack[sp++] = (vmv_t){ .tag = VMV_NONE };
                break;
            // ★ RFC-0030 D2′ — 프로그램 인자. VM 은 --run 이 건넨 인자 목록을 든다.
            case IRW_ARGC:
                if (sp >= VM_STACK) return false;
                stack[sp++] = vmv_int((proven_i64)vm->npargs);
                break;
            // ★ RFC-0030 D2′ — 환경 조회. VM 과 네이티브가 **같은 프로세스 전역**(environ)을
            //   읽으므로 같은 환경이면 같은 답이다(argv 와 같은 범주: 결정적 입력).
            // ★ RFC-0069 A2 — 표준출력. ★★ **오라클 밖이 아니다**: VM 과 네이티브가 **같은 fd 에
            //   같은 바이트**를 쓴다(할당처럼 표현이 갈리지 않는다). 게이트가 양쪽 stdout 을 대조한다.
            case IRW_WRITE: {
                if (sp < 2) return false;
                vmv_t bv = stack[--sp], fv = stack[--sp];
                if (fv.tag != VMV_INT || (bv.tag != VMV_SLICE && bv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "write_out needs (fd, byte slice)"); return false;
                }
                if (fv.i != 1 && fv.i != 2) {
                    vm_diag(vm->diags, "E-VM-FD", "only 1 (stdout) and 2 (stderr) are writable — a "
                                                  "file descriptor is not a number you may invent"); return false;
                }
                low_out_t *fp_ = (fv.i == 1) ? low_stdout() : low_stderr();
                unsigned long hfk_ = 1;
                int hf_ = lw_hf_probe("out", &hfk_);
                if (hf_ == 1) { (void)low_flush(fp_); stack[sp++] = vmv_int(0); break; }   // ★ 0 바이트 = 부분 쓰기 실패
                size_t want_ = (hf_ == 2) ? lw_hf_cap(bv.n, hfk_) : bv.n;
                size_t w = low_write(fp_, bv.p, want_);
                (void)low_flush(fp_);
                stack[sp++] = vmv_int((proven_i64)w);
                break;
            }
            // ★★★ RFC-0043 A3 — 얼로케이터에서 n 바이트를 얻는다. **범프 전용, 회수 없음.**
            //   모자라면 `none` — 센티널이 아니라 값이다(널 반환도, 죽는 것도 아니다).
            // ★★ **오라클 안이다**: 아레나는 0 에서 시작하고 같은 프로그램은 같은 순서로
            //   같은 크기를 자르므로 VM 과 네이티브가 **같은 바이트**를 본다. 주소는 다르지만
            //   언어가 주소를 노출하지 않는다 ⇒ malloc 과 달리 diff-sweep 이 이것을 덮는다.
            //   그래서 **명시적으로 0 으로 채운다** — "범프라서 늘 새 바이트다" 는 적히지 않은
            //   불변식이고, 적히지 않은 불변식은 나중에 조용히 깨진다(§0).
            case IRW_ALLOCB: {
                if (sp == 0) return false;
                vmv_t nv = stack[--sp];
                if (nv.tag != VMV_INT) {
                    vm_diag(vm->diags, "E-VM-TYPE", "alloc_bytes needs a byte count"); return false;
                }
                if (nv.i < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                // ★ RFC-0112 D3 — 피연산자가 뿌리다(0 고정 창 · 1 힙)
                proven_u8 *base = vm_root_take(vm, (int)in->a, (proven_size_t)nv.i);
                if (!base) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }   // 더 못 잡는다 = 없음(값)
                vm->boxes[vm->nbox] = (vmv_t){ .tag = VMV_SLICE, .p = base, .n = (proven_size_t)nv.i };
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★ RFC-0069 A4 — 파일 전체를 **호출자 버퍼**로 읽는다. 열고·읽고·닫는다.
            //   · 못 열면 `none` · **안 들어가면 `none`**(잘라서 속이지 않는다 — lib/io.low 의
            //     `peek` 과 같은 규율: *"모자라면 none, 부분으로 속이지 않는다"*)
            //   ★★ **이것은 결정적 입력이다** — 같은 파일이면 VM 과 네이티브가 **같은 바이트**를
            //     얻는다(argv·env 와 같은 범주). RFC-0069 §7 은 os_fd 를 오라클 밖에 뒀으나,
            //     **읽기는 밖이 아니다**: 갈릴 표현이 없다. 밖인 것은 *상태를 바꾸는* 쪽이다.
            // ★★★ RFC-0069 A5 — 표준입력. `write_out` 의 짝이고 **같은 `cap io`** 를 쓴다.
            //   EOF 까지 읽는다 · **안 들어가면 `none`**(read_file 과 같은 규율 — 자르지 않는다).
            //   ★ fd 는 **0 만** 읽을 수 있다 — write_out 이 1·2 만 쓸 수 있는 것과 같은 규율.
            //     서술자는 지어내는 숫자가 아니다.
            case IRW_RDIN: {
                if (sp < 2) return false;
                vmv_t dv = stack[--sp], fv = stack[--sp];
                if (fv.tag != VMV_INT || (dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "read_in needs (fd, destination bytes)"); return false;
                }
                if (fv.i != 0) {
                    vm_diag(vm->diags, "E-VM-FD", "only 0 (stdin) is readable — a file descriptor is "
                                                  "not a number you may invent"); return false;
                }
                // ★★★ **떠본 바이트를 되돌려 놓는다** (2026-07-20 — 데이터 손실 수정).
                //
                //   ☞ 전엔 `fgetc(stdin)` 으로 EOF 를 떠보고 **그 바이트를 그냥 버렸다.**
                //     ⇒ 버퍼를 채울 때마다 **한 바이트씩 사라졌다.** 10000 바이트를 4096 버퍼로
                //       흘리면 **9998** 이 나왔다(실측). 조용한 데이터 손실이다.
                //   ★★★ **오라클이 못 잡았다**: VM 과 네이티브가 **똑같이 틀렸기** 때문이다.
                //     두 백엔드 대조는 *다르게* 틀린 것만 잡는다 — **같이 틀린 것은 못 잡는다.**
                //     그리고 버퍼보다 **큰 입력을 흘려 본 픽스처가 하나도 없었다**(교훈 6).
                //   ⇒ 고침: ① 짧게 읽혔으면 그것이 곧 EOF 다 — **떠볼 필요가 없다.**
                //           ② 가득 찼을 때만 떠보고, 읽었으면 `ungetc` 로 **되돌려 놓는다.**
                // ★★ RFC-0069 §8-11 (2026-12-16 · W-20261216-1915 · 소유자 1A) — `r_read` 와 같은 «채운 만큼» 규칙이다.
                //   옛 규칙(«가득 찼는데 더 있으면 none»)은 4096 바이트를 버퍼에 **채우고 입력에서 가져간 뒤** none 을 냈다 —
                //   설명(«none 은 읽지 못한 것»)대로 오류로 다룬 호출자는 그 바이트를 **말없이 잃었다**(4904 바이트를 흘려 잼).
                //   이제: `some n` — n 바이트를 읽었다. n < len(dst) 면 입력이 끝났다(0 포함), n == len 이면 다음 읽기가 나머지를
                //   받는다. `none` — **한 바이트도 못 읽고** 오류가 났다. 엿보지 않는다(위 2026-07-20 의 떠보기도 이제 없다).
                proven_u8 *dst = (proven_u8 *)(void *)(uintptr_t)dv.p;
                bool rerr = false;
                size_t got = low_stdin_read_err(dst, dv.n, &rerr);
                if (rerr && got == 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)got);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★ **reactor** (RFC-0071 A1) — VM 은 **블로킹 폴백만** 가진다.
            //
            //   ☞ VM 은 io_uring 을 못 돌린다. 그러면 흉내내는가? **아니다.**
            //     RFC-0071 §3: **시간은 오라클 밖, 바이트와 순서는 오라클 안.** 순차 실행은
            //     **유효한 스케줄 하나**이고(DET-1 과 같은 논증), 인터리빙이 답을 바꾸는
            //     프로그램은 **인터리빙 오라클이 이미 잡는다** ⇒ 새 갭이 아니다.
            //   ★ A1 의 게이트: `r_read` 의 답이 `read_in` 과 **한 바이트도 다르지 않다.**
            //     뒤 단계(epoll·io_uring)가 그것을 깨면 즉시 보인다.
            case IRW_RNEW: {
                if (sp < 2) return false;
                vmv_t dv = stack[--sp], mv = stack[--sp];
                if (dv.tag != VMV_INT || (mv.tag != VMV_SLICE && mv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "reactor_new needs (backing bytes, queue depth)");
                    return false;
                }
                // ★ 뒷받침이 모자라면 **none** — 트랩이 아니다(OOM 은 값이다, RFC-0043 D5).
                //   한 자리당 24 바이트를 요구한다(A1 은 안 쓰지만 **약속을 미리 지킨다**:
                //   나중에 커널 큐가 들어와도 호출자가 준 자리 안에서 돌아야 한다).
                proven_i64 need = dv.i * 24;
                if (dv.i <= 0 || (proven_i64)mv.n < need) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int(1);      // A1: 핸들은 1 하나뿐(폴백은 상태가 없다)
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_RREAD: {
                if (sp < 3) return false;
                vmv_t dv = stack[--sp], fv = stack[--sp], rv = stack[--sp];
                if (rv.tag != VMV_INT || fv.tag != VMV_INT ||
                    (dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "r_read needs (reactor, fd, destination bytes)");
                    return false;
                }
                if (rv.i != 1) {
                    vm_diag(vm->diags, "E-VM-REACTOR", "this is not a reactor handle — a handle is "
                                                       "HANDED to you by `reactor_new`, not invented");
                    return false;
                }
                if (fv.i != 0) {
                    vm_diag(vm->diags, "E-VM-FD", "only 0 (stdin) is readable — a file descriptor is "
                                                  "not a number you may invent"); return false;
                }
                // ★ A1 = **블로킹 폴백**: `read_in` 과 **글자 그대로 같은 일**을 한다.
                //   ☞ 그리고 그 "같은 일" 을 짓다가 `read_in` 의 **데이터 손실**이 나왔다 —
                //     A1 이 벌써 값을 했다(위 IRW_RDIN 의 주석 참조).
                // ★★ RFC-0069 §8-9 (2026-12-16, 소유자 결정 1C) — **채운 만큼 돌려준다.** 옛 규칙은
                //   "가득 찼는데 더 있으면 none" 이었고, 그것을 알려고 한 바이트를 **엿봤다** — 열린 파이프에서는
                //   그 엿보기가 막히고, 방출 C 는 엿보기를 빠뜨려 정확히 가득 찬 입력에서 답이 갈렸다(4096: VM 0 · C 42).
                //   이제: `some n` — n 바이트를 읽었다. n < len(dst) 이면 입력이 끝났다(0 포함). n == len 이면 다음
                //   읽기가 나머지를 받는다. `none` — **아무것도 못 읽고** 오류가 났다. 엿보지 않는다.
                //   ☞ `read_in` 도 같은 날 같은 규칙이 됐다(§8-11 · 소유자 1A) — 두 읽기는 다시 글자 그대로 같다.
                proven_u8 *dst = (proven_u8 *)(void *)(uintptr_t)dv.p;
                bool rerr = false;
                size_t got = low_stdin_read_err(dst, dv.n, &rerr);
                if (rerr && got == 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)got);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★★ **쓰기 쪽** (2026-08-22, N4 단계1) — `r_read` 의 거울.
            //   A1 과 같은 규율: **블로킹 폴백**이고, 답이 `write_out` 과 한 바이트도
            //   다르지 않아야 한다. 그것이 이 단계의 게이트다.
            //   ☞ **부분 진행을 잃지 않는다**: `fwrite` 가 답한 수를 그대로 낸다. 여기(VM)는
            //     블로킹이라 대개 전부 가지만, **덜 갔으면 덜 갔다고 답한다** — `none` 은
            //     *한 바이트도 못 간* 실패에만 쓴다. 그 수를 버리면 호출자가 **어디서부터
            //     다시 보낼지** 모른다.
            case IRW_RWRITE: {
                if (sp < 3) return false;
                vmv_t sv = stack[--sp], fv = stack[--sp], rv = stack[--sp];
                if (rv.tag != VMV_INT || fv.tag != VMV_INT ||
                    (sv.tag != VMV_SLICE && sv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "r_write needs (reactor, fd, source bytes)");
                    return false;
                }
                if (rv.i != 1) {
                    vm_diag(vm->diags, "E-VM-REACTOR", "this is not a reactor handle — a handle is "
                                                       "HANDED to you by `reactor_new`, not invented");
                    return false;
                }
                // ★ `write_out` 과 **같은 자리만** 연다: 1(stdout) · 2(stderr).
                //   fd 를 지어내 남의 파일에 쓰는 길을 열지 않는다.
                if (fv.i != 1 && fv.i != 2) {
                    vm_diag(vm->diags, "E-VM-FD", "only 1 (stdout) and 2 (stderr) are writable — a "
                                                  "file descriptor is not a number you may invent");
                    return false;
                }
                const proven_u8 *src = (const proven_u8 *)(const void *)(uintptr_t)sv.p;
                size_t put = low_write(fv.i == 1 ? low_stdout() : low_stderr(), src, sv.n);
                if (fv.i == 1) low_flush(low_stdout()); else low_flush(low_stderr());
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)put);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★ **스트림 리프 넷** (RFC-0069 §6). fd 는 정수 핸들이고, close 망각을
            //   컴파일 오류로 만드는 것은 **라이브러리의 몫**이다(lib/file.low) — 리프는 얇다.
            //   ★ VM 과 네이티브가 **같은 libc** 를 부르므로 같은 파일이면 같은 바이트다
            //     (읽기는 결정적 입력 — A4 에서 정한 판정 그대로).
            // ★★★ **어휘 region 블록** — 표식을 잡고 되돌린다. arena 는 bump 이므로 이게 전부다.
            //   ★ 되돌린 뒤의 바이트는 **다시 0 으로 채워져 나간다**(alloc_bytes 가 memset) ⇒
            //     두 백엔드가 같은 것을 본다. 되돌리기가 오라클을 깨지 않는다.
            case IRW_RMARK:
                if (sp >= VM_STACK) return false;
                // ★ 표식은 **그 뿌리의 논리 위치**다(청크 시작 합 + 오프셋). 뿌리는 피연산자다.
                stack[sp++] = vmv_int((proven_i64)vm_root_mark(vm, (int)in->a));
                break;
            case IRW_RRESET: {
                if (sp == 0) return false;
                vmv_t mv = stack[--sp];
                if (mv.tag != VMV_INT || mv.i < 0 || !vm_root_reset(vm, (int)in->a, (proven_size_t)mv.i)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "region reset needs its own mark"); return false;
                }
                break;
            }
            case IRW_FOPEN: {
                if (sp < 2) return false;
                vmv_t mv = stack[--sp], pv = stack[--sp];
                if ((pv.tag != VMV_SLICE && pv.tag != VMV_VARRAY) || mv.tag != VMV_INT) {
                    vm_diag(vm->diags, "E-VM-TYPE", "file_open needs (path bytes, mode int)"); return false;
                }
                char pb[4096];
                if (pv.n == 0 || pv.n >= sizeof pb) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                (void)low_bcopy(pb, sizeof pb, pv.p, pv.n);
                // mode: 0 = 읽기 · 1 = 쓰기(자르고 만들기) · 2 = 덧붙이기. 그 밖은 거절한다.
                const char *m = (mv.i == 0) ? "rb" : (mv.i == 1) ? "wb" : (mv.i == 2) ? "ab" : NULL;
                if (!m) {
                    vm_diag(vm->diags, "E-VM-FMODE",
                            "open mode must be 0 (read), 1 (write) or 2 (append) — a mode is not a "
                            "number you may invent"); return false;
                }
                if (lw_hf_probe("open", NULL) == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                vm_file_t *fh = (vm_file_t *)low_zalloc(1, sizeof *fh);
                if (!fh) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (mv.i == 0) {
                    proven_result_file_t rf = proven_fs_open(low_heap(), (proven_u8str_view_t){ (const proven_u8 *)pb, (proven_size_t)strlen(pb) }, PROVEN_FS_READ);
                    if (!proven_is_ok(rf.err)) { low_free(fh); stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                    fh->r = rf.value;
                } else if (!(fh->w = low_out_open(pb, m))) { low_free(fh); stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                proven_size_t sl = 0;
                while (sl < VM_MAXFILE && vm->files[sl]) sl++;
                if (sl >= VM_MAXFILE) {
                    if (fh->w) (void)low_out_close(fh->w); else (void)proven_fs_close(fh->r);
                    low_free(fh); vm_diag(vm->diags, "E-VM-FILEPOOL", "too many open files"); return false;
                }
                vm->files[sl] = fh;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)sl);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_FREAD: {
                if (sp < 2) return false;
                vmv_t dv = stack[--sp], hv = stack[--sp];
                if (hv.tag != VMV_INT || (dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "file_read needs (handle, destination bytes)"); return false;
                }
                if (hv.i < 0 || hv.i >= VM_MAXFILE || !vm->files[hv.i]) {
                    vm_diag(vm->diags, "E-VM-FHANDLE", "not an open file handle"); return false;
                }
                unsigned long hfk_ = 1;
                int hf_ = lw_hf_probe("read", &hfk_);
                if (hf_ == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }   // ★ 실패는 값이다
                size_t want_ = (hf_ == 2) ? lw_hf_cap(dv.n, hfk_) : dv.n;
                size_t got = vm->files[hv.i]->w ? 0 : vm_file_read(vm->files[hv.i]->r, (proven_u8 *)(void *)(uintptr_t)dv.p, want_);   // 쓰기 핸들에서 읽으면 0(fread 처럼)
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)got);   // ★ 0 = EOF (실패가 아니다)
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_FWRITE: {
                if (sp < 2) return false;
                vmv_t bv = stack[--sp], hv = stack[--sp];
                if (hv.tag != VMV_INT || (bv.tag != VMV_SLICE && bv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "file_write needs (handle, byte slice)"); return false;
                }
                if (hv.i < 0 || hv.i >= VM_MAXFILE || !vm->files[hv.i]) {
                    vm_diag(vm->diags, "E-VM-FHANDLE", "not an open file handle"); return false;
                }
                unsigned long hfk_ = 1;
                int hf_ = lw_hf_probe("write", &hfk_);
                if (hf_ == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                size_t want_ = (hf_ == 2) ? lw_hf_cap(bv.n, hfk_) : bv.n;
                low_out_t *fw_ = vm->files[hv.i]->w;   // 읽기 핸들이면 NULL — 쓰기는 실패다
                size_t w = fw_ ? low_write(fw_, bv.p, want_) : 0;
                // ★★ **모자란 쓰기는 성공이 아니다** (결함 노트 #65, 2026-09-16). 읽기 모드로 연
                //   파일에 쓰면 `fwrite` 가 0 을 답하는데, 그 0 을 `some 0`("0 바이트 썼다")으로
                //   싸서 **실패가 성공처럼** 보였다 — `is_ok w` 만 본 호출자는 그냥 지나간다.
                //   `ferror` 가 켜졌으면 답은 **없음**이다(스트림 오류는 값이 아니라 실패다).
                if (w < want_) {   // proven 의 쓰기 도구는 다 받거나 실패를 답한다 — 모자라면 실패다
                    stack[sp++] = (vmv_t){ .tag = VMV_NONE };
                    break;
                }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)w);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_FCLOSE: {
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                if (hv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "file_close needs a handle"); return false; }
                if (hv.i < 0 || hv.i >= VM_MAXFILE || !vm->files[hv.i]) {
                    vm_diag(vm->diags, "E-VM-FHANDLE", "not an open file handle"); return false;
                }
                int hfc_ = lw_hf_probe("close", NULL);
                vm_file_t *fc_ = vm->files[hv.i];
                int rc = fc_->w ? low_out_close(fc_->w) : (proven_is_ok(proven_fs_close(fc_->r)) ? 0 : -1);
                low_free(fc_);
                vm->files[hv.i] = NULL;
                if (hfc_ == 1) rc = -1;   // ★ 닫기 실패를 부른다 — 자원은 실제로 놓고 답만 실패다
                stack[sp++] = vmv_int(rc == 0 ? 1 : 0);   // ★ 닫기도 실패할 수 있다(NFS)
                break;
            }
            // ★★★ 소켓 리프 (cap net) — AF_UNIX socketpair. 핸들=풀 인덱스(socks[i]=fd+1, 0=빈).
            case IRW_NPAIR: {
                int sv[2];
                if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                proven_size_t s0 = 0; while (s0 < VM_MAXSOCK && vm->socks[s0]) s0++;
                proven_size_t s1 = s0 + 1; while (s1 < VM_MAXSOCK && vm->socks[s1]) s1++;
                if (s0 >= VM_MAXSOCK || s1 >= VM_MAXSOCK) {
                    close(sv[0]); close(sv[1]);
                    vm_diag(vm->diags, "E-VM-SOCKPOOL", "too many open sockets"); return false;
                }
                vm->socks[s0] = sv[0] + 1; vm->socks[s1] = sv[1] + 1;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)((proven_u64)s0 | ((proven_u64)s1 << 32)));
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_NSEND: {
                if (sp < 2) return false;
                vmv_t bv = stack[--sp], hv = stack[--sp];
                if (hv.tag != VMV_INT || (bv.tag != VMV_SLICE && bv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "net_send needs (handle, byte slice)"); return false;
                }
                if (hv.i < 0 || hv.i >= VM_MAXSOCK || !vm->socks[hv.i]) {
                    vm_diag(vm->diags, "E-VM-SHANDLE", "not an open socket handle"); return false;
                }
                unsigned long hfk_ = 1;
                int hf_ = lw_hf_probe("send", &hfk_);
                if (hf_ == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                ssize_t w = send(vm->socks[hv.i] - 1, bv.p,
                                 (hf_ == 2) ? lw_hf_cap(bv.n, hfk_) : bv.n, 0);
                if (w < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)w);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_NRECV: {
                if (sp < 2) return false;
                vmv_t dv = stack[--sp], hv = stack[--sp];
                if (hv.tag != VMV_INT || (dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "net_recv needs (handle, destination bytes)"); return false;
                }
                if (hv.i < 0 || hv.i >= VM_MAXSOCK || !vm->socks[hv.i]) {
                    vm_diag(vm->diags, "E-VM-SHANDLE", "not an open socket handle"); return false;
                }
                unsigned long hfk_ = 1;
                int hf_ = lw_hf_probe("recv", &hfk_);
                if (hf_ == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                ssize_t got = recv(vm->socks[hv.i] - 1, (proven_u8 *)(void *)(uintptr_t)dv.p,
                                   (hf_ == 2) ? lw_hf_cap(dv.n, hfk_) : dv.n, 0);
                if (got < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)got);   // ★ 0 = 상대가 닫음(EOF, 실패 아님)
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_NCLOSE: {
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                if (hv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "net_close needs a handle"); return false; }
                if (hv.i < 0 || hv.i >= VM_MAXSOCK || !vm->socks[hv.i]) {
                    vm_diag(vm->diags, "E-VM-SHANDLE", "not an open socket handle"); return false;
                }
                int rc = close(vm->socks[hv.i] - 1);
                vm->socks[hv.i] = 0;
                stack[sp++] = vmv_int(rc == 0 ? 1 : 0);
                break;
            }
            // ★★★ 네트워크 면 — 127.0.0.1 TCP loopback. 포트 0 = 임시포트(충돌 없음 ⇒ 결정적).
            case IRW_NLISTEN: {
                if (sp < 1) return false;
                vmv_t pv = stack[--sp];
                if (pv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "net_listen needs a port"); return false; }
                if (pv.i < 0 || pv.i > 65535) { vm_diag(vm->diags, "E-VM-TYPE", "port out of range"); return false; }
                int fd = socket(AF_INET, SOCK_STREAM, 0);
                if (fd < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                int one = 1; (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
                struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
                sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                sa.sin_port = htons((unsigned short)pv.i);
                if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 16) != 0) {
                    close(fd); stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break;
                }
                proven_size_t sl = 0; while (sl < VM_MAXSOCK && vm->socks[sl]) sl++;
                if (sl >= VM_MAXSOCK) { close(fd); vm_diag(vm->diags, "E-VM-SOCKPOOL", "too many open sockets"); return false; }
                vm->socks[sl] = fd + 1;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)sl);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_NPORT: {
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                if (hv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "net_port needs a handle"); return false; }
                if (hv.i < 0 || hv.i >= VM_MAXSOCK || !vm->socks[hv.i]) {
                    vm_diag(vm->diags, "E-VM-SHANDLE", "not an open socket handle"); return false;
                }
                struct sockaddr_in sa; socklen_t sl2 = sizeof sa; memset(&sa, 0, sizeof sa);
                if (getsockname(vm->socks[hv.i] - 1, (struct sockaddr *)&sa, &sl2) != 0) {
                    stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break;
                }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)ntohs(sa.sin_port));
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★★★ **주소를 받는다** (X-0032, 2026-09-18). 그전에는 127.0.0.1 이 박혀 있어
            //   이 언어로 쓴 프로그램은 **자기 기계 밖으로 나갈 수 없었다** — 그래서 TLS 코드의
            //   소비자가 전부 우리가 만든 것을 우리가 읽는 합성 프로그램이었다.
            //   ☞ 주소는 **호스트 바이트 차례의 u32** 다(127.0.0.1 = 0x7F000001). 이름을 주소로
            //     바꾸는 일은 IRW_NRESOLVE 가 따로 한다 — 주소만 가진 프로그램이 DNS 에 닿지
            //     않게 하고, 골든이 주소를 손으로 주어 **망 없이** 연결을 잴 수 있게 하려고.
            case IRW_NCONNECT: {
                if (sp < 2) return false;
                vmv_t pv = stack[--sp], av = stack[--sp];
                if (pv.tag != VMV_INT || av.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "net_connect needs (address, port)"); return false; }
                if (pv.i < 0 || pv.i > 65535) { vm_diag(vm->diags, "E-VM-TYPE", "port out of range"); return false; }
                if (av.i < 0 || av.i > 4294967295LL) { vm_diag(vm->diags, "E-VM-TYPE", "IPv4 address out of range"); return false; }
                if (lw_hf_probe("connect", NULL) == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                int fd = socket(AF_INET, SOCK_STREAM, 0);
                if (fd < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
                sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl((uint32_t)av.i);
                sa.sin_port = htons((unsigned short)pv.i);
                if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
                    close(fd); stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break;
                }
                proven_size_t sl = 0; while (sl < VM_MAXSOCK && vm->socks[sl]) sl++;
                if (sl >= VM_MAXSOCK) { close(fd); vm_diag(vm->diags, "E-VM-SOCKPOOL", "too many open sockets"); return false; }
                vm->socks[sl] = fd + 1;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)sl);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★ **이름을 주소로** (X-0032, 2026-09-18). DNS 도 바깥에 닿는 일이라 `cap net` 이고
            //   `effects io` 다 — 감춰 두면 소스만 보고는 이 줄이 망에 닿는지 알 수 없다.
            //   ☞ **왜 connect 와 가르나**: ① 주소만 가진 프로그램이 DNS 에 아예 안 닿는다
            //     ② 골든이 주소를 손으로 주어 **망 없이** 연결을 잰다 ③ 이름 해석은 기계·시점마다
            //     다른 답을 낼 수 있는데, 그 비결정성을 한 줄에 가둬 둔다.
            //   ☞ 첫 A 레코드 하나만 답한다. 여럿을 돌려주는 것은 「어느 것을 고르는가」를
            //     새로 정하는 일이고, 그것은 이 칸이 아니다(없는 것을 있는 척하지 않는다).
            case IRW_NRESOLVE: {
                if (sp < 1) return false;
                vmv_t nv = stack[--sp];
                if (nv.tag != VMV_SLICE && nv.tag != VMV_VARRAY) {
                    vm_diag(vm->diags, "E-VM-TYPE", "net_resolve needs a name as a byte slice"); return false;
                }
                if (lw_hf_probe("resolve", NULL) == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                char host_[256];
                if (nv.n == 0 || nv.n >= sizeof host_) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                (void)low_bcopy(host_, sizeof host_, nv.p, nv.n);
                struct addrinfo hints_; memset(&hints_, 0, sizeof hints_);
                hints_.ai_family = AF_INET; hints_.ai_socktype = SOCK_STREAM;
                struct addrinfo *res_ = NULL;
                if (getaddrinfo(host_, NULL, &hints_, &res_) != 0 || !res_) {
                    if (res_) freeaddrinfo(res_);
                    stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break;
                }
                uint32_t a_ = ntohl(((struct sockaddr_in *)res_->ai_addr)->sin_addr.s_addr);
                freeaddrinfo(res_);
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)a_);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★ RFC-0136 — 프로세스 잎(뜻은 방출 C 의 LW_PROC_RT 와 같다).
            case IRW_PSPAWN: {
                if (sp < 1) return false;
                vmv_t av = stack[--sp];
                if (av.tag != VMV_SLICE && av.tag != VMV_VARRAY) { vm_diag(vm->diags, "E-VM-TYPE", "proc_spawn needs the argument list as bytes"); return false; }
                long long h_ = vm_proc_spawn((const unsigned char *)av.p, (size_t)av.n);
                if (h_ < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)h_);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_PREAD: {
                if (sp < 2) return false;
                vmv_t dv = stack[--sp], hv = stack[--sp];
                if (hv.tag != VMV_INT || (dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY)) { vm_diag(vm->diags, "E-VM-TYPE", "proc_read needs (handle, bytes)"); return false; }
                long long r_ = vm_proc_read((long long)hv.i, (unsigned char *)dv.p, (size_t)dv.n);
                if (r_ < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)r_);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_PPOLL: case IRW_PWAIT: {
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                if (hv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "proc_poll/proc_wait needs a handle"); return false; }
                unsigned long long s_ = 0;
                int r_ = (in->w == IRW_PPOLL) ? vm_proc_poll((long long)hv.i, &s_) : vm_proc_wait((long long)hv.i, &s_);
                if (r_ < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (r_ == 0) s_ = 0xFFFFFFFFFFFFFFFFull;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)s_);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_PKILL: {
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                if (hv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "proc_kill needs a handle"); return false; }
                stack[sp++] = vmv_int(vm_proc_kill((long long)hv.i) ? 1 : 0);
                break;
            }
            case IRW_NACCEPT: {
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                if (hv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "net_accept needs a handle"); return false; }
                if (hv.i < 0 || hv.i >= VM_MAXSOCK || !vm->socks[hv.i]) {
                    vm_diag(vm->diags, "E-VM-SHANDLE", "not an open socket handle"); return false;
                }
                if (lw_hf_probe("accept", NULL) == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                int cfd = accept(vm->socks[hv.i] - 1, NULL, NULL);
                if (cfd < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                proven_size_t sl = 0; while (sl < VM_MAXSOCK && vm->socks[sl]) sl++;
                if (sl >= VM_MAXSOCK) { close(cfd); vm_diag(vm->diags, "E-VM-SOCKPOOL", "too many open sockets"); return false; }
                vm->socks[sl] = cfd + 1;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)sl);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_FSEEK: {
                if (sp < 3) return false;
                vmv_t wv = stack[--sp], ov = stack[--sp], hv = stack[--sp];   // whence, offset, handle
                if (hv.tag != VMV_INT || ov.tag != VMV_INT || wv.tag != VMV_INT) {
                    vm_diag(vm->diags, "E-VM-TYPE", "file_seek needs (handle, offset, whence) as ints"); return false;
                }
                if (hv.i < 0 || hv.i >= VM_MAXFILE || !vm->files[hv.i]) {
                    vm_diag(vm->diags, "E-VM-FHANDLE", "not an open file handle"); return false;
                }
                // whence: 0 = set(절대) · 1 = cur(현재 기준) · 2 = end(끝 기준). 그 밖은 거절한다.
                int w = (wv.i == 0) ? SEEK_SET : (wv.i == 1) ? SEEK_CUR : (wv.i == 2) ? SEEK_END : -1;
                if (w < 0) {
                    vm_diag(vm->diags, "E-VM-FWHENCE",
                            "seek whence must be 0 (set), 1 (cur) or 2 (end) — a whence is not a "
                            "number you may invent (mirror of E-VM-FMODE)"); return false;
                }
                vm_file_t *fs_ = vm->files[hv.i];
                long long pos;
                if (fs_->w) pos = low_out_seek(fs_->w, (long long)ov.i, (int)wv.i);   // 비우고 옮긴다(fseek 처럼)
                else { proven_result_u64_t sr = proven_fs_seek(fs_->r, (proven_i64)ov.i, (proven_fs_whence_t)wv.i); pos = proven_is_ok(sr.err) ? (long long)sr.val : -1; }
                if (pos < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)pos);   // ★ 새 절대 위치
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_DOPEN: {
                if (sp < 1) return false;
                vmv_t pv = stack[--sp];
                if (pv.tag != VMV_SLICE && pv.tag != VMV_VARRAY) {
                    vm_diag(vm->diags, "E-VM-TYPE", "dir_open needs a path (byte slice)"); return false;
                }
                char pb[4096];
                if (pv.n == 0 || pv.n >= sizeof pb) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                (void)low_bcopy(pb, sizeof pb, pv.p, pv.n);
                // ★ W-20261113-1122 — 여기는 libc 그대로다: 내보내는 네이티브 런타임(lw_h_dread)이 libc readdir 로 `.` · `..` 까지 주고 UTF-8 이
                //   아닌 이름도 준다. proven 의 디렉터리 읽기는 그 둘을 건너뛰므로, VM 만 바꾸면 두 쪽의 답이 갈린다(소유자 D-0207: 런타임은 libc).
                DIR *dh = opendir(pb);
                if (!dh) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                proven_size_t sl = 0;
                while (sl < VM_MAXFILE && vm->dirs[sl]) sl++;
                if (sl >= VM_MAXFILE) { closedir(dh); vm_diag(vm->diags, "E-VM-FILEPOOL", "too many open directories"); return false; }
                vm->dirs[sl] = dh;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)sl);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_TTYRAW: {   // (on) → bool  raw 모드 진입/복귀
                if (sp < 1) return false;
                vmv_t onv = stack[--sp];
                if (onv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "tty_raw needs a bool"); return false; }
                // ★★★ **원래 설정을 기억한다.** raw 로 바꿔 놓고 못 돌아오면 사용자의 셸이
                //   망가진 채 남는다 — 프로그램이 죽어도 터미널은 남기 때문이다.
                static struct termios saved;
                static int have_saved = 0;
                if (!isatty(0)) { stack[sp++] = vmv_int(0); break; }   // 터미널이 아니면 거짓 — 값으로 답한다
                if (onv.i) {
                    if (!have_saved) { if (tcgetattr(0, &saved) != 0) { stack[sp++] = vmv_int(0); break; } have_saved = 1; }
                    struct termios raw = saved;
                    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
                    raw.c_cc[VMIN] = 0; raw.c_cc[VTIME] = 0;   // 논블로킹 — 없으면 0 바이트
                    stack[sp++] = vmv_int(tcsetattr(0, TCSANOW, &raw) == 0 ? 1 : 0);
                } else {
                    if (!have_saved) { stack[sp++] = vmv_int(1); break; }   // 켠 적이 없으면 되돌릴 것도 없다
                    stack[sp++] = vmv_int(tcsetattr(0, TCSANOW, &saved) == 0 ? 1 : 0);
                }
                break;
            }
            case IRW_TTYREAD: {   // (dst) → option u64 (읽은 바이트 수 · 0 = 지금은 없음)
                if (sp < 1) return false;
                bool thr_; vmv_t dv = vm_through(vm, stack[--sp], true, &thr_);
                if (!thr_) return false;
                if (dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY) {
                    vm_diag(vm->diags, "E-VM-TYPE", "tty_read needs a destination buffer"); return false;
                }
                long long got = low_stdin_read_some((void *)(uintptr_t)dv.p, (size_t)dv.n);   // ★ proven(전엔 read(0))
                if (got < 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }   // 오류 = none
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)got);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★★★ **시계** (RFC-0090 N1) — proven_c_lib 의 것을 그대로 부른다.
            //   ☞ 오라클은 **단조성**이다: `now` 두 번은 뒤가 크거나 같다. 절대값은 오라클이
            //     없다(무엇과 대볼 것인가?) — 그래서 그것을 **주장하지 않는다**.
            //   ★★ 2026-11-02 (W-20261102-1140) — 전에는 `proven_sys_time_now_ns` 를 불렀다. proven v0.6.0 의 머리글이 그것을
            //     «high-resolution monotonic time» 이라 적었지만 실제로는 **벽시계**(CLOCK_REALTIME)였다 — VM 은 1970 부터의 ns,
            //     네이티브(CLOCK_MONOTONIC)는 부팅 뒤의 ns 를 돌려줬고, 시계가 맞춰지면 VM 의 `since_ns` 가 뒤로 갈 수 있었다.
            //     상류 v0.107.2 가 머리글을 바로잡고 진짜 단조 시계를 더했다. 증인 tests/vm_clock.low `t_origin`
            case IRW_TIMENOW: {   // () → u64  단조 ns
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int((proven_i64)proven_sys_time_monotonic_ns());
                break;
            }
            case IRW_TIMESLEEP: {   // (ms) → u64  실제로 잔 ms
                if (sp < 1) return false;
                vmv_t mv = stack[--sp];
                if (mv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "time_sleep needs a millisecond count"); return false; }
                // ★★★ **걸음 예산은 시간을 못 센다.** 오라클(계약 경계 시험 · 차등 훑기)은
                //   op 을 **진짜로 돌린다**. 그런데 `sleep_ms` 는 *한 걸음*이면서 **60초**를
                //   쓴다 — 2천만 걸음 예산이 이것을 전혀 막지 못한다. 실측: `--ir timeit.low`
                //   이 180초 타임아웃에 걸렸고, `--check` 는 멀쩡했다(교훈: 도구가 멈추지
                //   않으면 그것은 도구의 결함이다 — 이 파일 위쪽 같은 자리에 이미 적혀 있다).
                //   ⇒ **예산이 켜져 있으면**(도구가 부른 실행) 자지 않고 **예산 히트로 센다**.
                //     조용히 0 을 돌려주면 오라클이 "잤다" 고 믿는다 — 그래서 세어서 보고한다.
                //     사용자 실행은 예산 0(무한)이라 이 갈래를 타지 않는다.
                proven_u64 t0 = proven_sys_time_monotonic_ns();   // 잔 시간도 단조 시계로 잰다(네이티브 lw_time_sleep 과 같다)
                if (vm->budget) { vm->budget_hit = true; mv.i = 0; }
                if (mv.i > 0) proven_sys_time_sleep_ms((unsigned)(mv.i > 60000 ? 60000 : mv.i));
                proven_u64 t1 = proven_sys_time_monotonic_ns();
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int((proven_i64)((t1 - t0) / 1000000ull));
                break;
            }
            case IRW_TIMELOCAL: {   // () → u64  날짜시각 팩
                // 팩: 연<<36 | 월<<32 | 일<<27 | 시<<22 | 분<<16 | 초<<10  (lib/clock.low 이 푼다)
                proven_sys_datetime_t dt = { 0 };
                proven_sys_time_now_local(&dt);
                proven_u64 v = ((proven_u64)dt.year << 36) | ((proven_u64)dt.month << 32)
                             | ((proven_u64)dt.day << 27) | ((proven_u64)dt.hour << 22)
                             | ((proven_u64)dt.min << 16) | ((proven_u64)dt.sec << 10);
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                stack[sp++] = vmv_int((proven_i64)v);
                break;
            }
            // ★★★ 해시 둘 (RFC-0090 N3) — **알고리즘을 여기 적어 둔다.** 벤더 라이브러리를
            //   부르지 않는다: 방출 C 는 **자립**해야 하므로(`cc file.c -lm`) 네이티브가
            //   같은 식을 스스로 갖고 있어야 하고, 그러면 **두 벌이 같은지**가 관건이 된다.
            //   ⇒ 두 벌을 나란히 두고 **같은 상수·같은 순서**로 쓴다(FNV-1a 64 · 반사 CRC-32).
            //   ☞ 표를 안 쓰고 비트 8 번 도는 형태를 고른 이유도 그것이다 — 256칸 표를
            //     두 곳에 복사하면 **한쪽만 고쳐질 자리**가 하나 더 생긴다.
            case IRW_HASH64: {   // (slice) → u64  FNV-1a 64
                if (sp < 1) return false;
                bool thr_h; vmv_t s = vm_through(vm, stack[--sp], false, &thr_h);
                if (s.tag != VMV_SLICE && s.tag != VMV_VARRAY && s.tag != VMV_VIEW) {
                    vm_diag(vm->diags, "E-VM-TYPE", "hash_bytes needs a slice"); return false;
                }
                proven_u64 h = 0xcbf29ce484222325ull;
                for (proven_size_t q = 0; q < s.n; q++) { h ^= (proven_u64)s.p[q]; h *= 0x100000001b3ull; }
                stack[sp++] = vmv_int((proven_i64)h);
                break;
            }
            case IRW_SAMESL: {   // (slice, slice) → bool — 같은 시작·같은 길이 (RFC-0112 D10)
                if (sp < 2) return false;
                bool thr_b; vmv_t sb_v = vm_through(vm, stack[--sp], false, &thr_b);
                bool thr_a; vmv_t sa_v = vm_through(vm, stack[--sp], false, &thr_a);
                bool sa = sa_v.tag == VMV_SLICE || sa_v.tag == VMV_VARRAY || sa_v.tag == VMV_VIEW;
                bool sb = sb_v.tag == VMV_SLICE || sb_v.tag == VMV_VARRAY || sb_v.tag == VMV_VIEW;
                if (!sa || !sb) { vm_diag(vm->diags, "E-VM-TYPE", "same_slice needs two slices"); return false; }
                stack[sp++] = vmv_int((sa_v.p == sb_v.p && sa_v.n == sb_v.n) ? 1 : 0);
                break;
            }
            case IRW_CRC32: {    // (slice) → u64  반사 CRC-32 (0xEDB88320)
                if (sp < 1) return false;
                bool thr_c; vmv_t s = vm_through(vm, stack[--sp], false, &thr_c);
                if (s.tag != VMV_SLICE && s.tag != VMV_VARRAY && s.tag != VMV_VIEW) {
                    vm_diag(vm->diags, "E-VM-TYPE", "crc32 needs a slice"); return false;
                }
                proven_u32 crc = 0xffffffffu;
                for (proven_size_t q = 0; q < s.n; q++) {
                    crc ^= (proven_u32)s.p[q];
                    for (int b = 0; b < 8; b++)
                        crc = (crc >> 1) ^ (0xedb88320u & (proven_u32)-(proven_i32)(crc & 1u));
                }
                stack[sp++] = vmv_int((proven_i64)(proven_u64)(crc ^ 0xffffffffu));
                break;
            }
            // ★★★ **재현 가능한 난수** (RFC-0090 N3b) — 권한 없음. splitmix64.
            //   상태를 받아 **다음 상태**를 돌려준다. 순수 함수라 시험이 재현된다.
            //   ★ 알고리즘을 고정한다(해시와 같은 이유): 고정 안 하면 "수가 나온다" 말고
            //     검사할 것이 없고, 두 뒤끝이 갈려도 모른다. splitmix64 는 상수가 규격이다.
            case IRW_SHA256: {   // (src, mut dst32) → u64 써 넣은 바이트 수 — 권한 없음
                if (sp < 2) return false;
                bool t2_; vmv_t dst = vm_through(vm, stack[--sp], true, &t2_);
                bool t1_; vmv_t src = vm_through(vm, stack[--sp], false, &t1_);
                if ((src.tag != VMV_SLICE && src.tag != VMV_VARRAY && src.tag != VMV_VIEW) ||
                    (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "sha256 needs (bytes, mutable 32-byte slice)"); return false;
                }
                long long wrote = lw_sha256(src.p, src.n, (unsigned char *)(proven_u8 *)dst.p, dst.n);
                stack[sp++] = vmv_int((proven_i64)wrote);
                break;
            }
            // ★ SHA-512 — 서명 쪽 전용(Ed25519 가 요구한다). 버퍼가 64 보다 짧으면 0 을
            //   답하고 **아무것도 안 쓴다** — sha256 과 같은 규율이다.
            case IRW_SHA512: {   // (src, mut dst64) → u64 써 넣은 바이트 수 — 권한 없음
                if (sp < 2) return false;
                bool t2b_; vmv_t dst = vm_through(vm, stack[--sp], true, &t2b_);
                bool t1b_; vmv_t src = vm_through(vm, stack[--sp], false, &t1b_);
                if ((src.tag != VMV_SLICE && src.tag != VMV_VARRAY && src.tag != VMV_VIEW) ||
                    (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "sha512 needs (bytes, mutable 64-byte slice)"); return false;
                }
                long long wrote5 = lw_sha512(src.p, src.n, (unsigned char *)(proven_u8 *)dst.p, dst.n);
                stack[sp++] = vmv_int((proven_i64)wrote5);
                break;
            }
            // ★ SHA-384 — SHA-512 의 다른 시작값이고 앞 48 바이트만 쓴다. 버퍼가 48 보다
            //   짧으면 0 을 답하고 **아무것도 안 쓴다**(sha256·sha512 와 같은 규율).
            case IRW_SHA384: {   // (src, mut dst48) → u64 써 넣은 바이트 수 — 권한 없음
                if (sp < 2) return false;
                bool t2c_; vmv_t dst = vm_through(vm, stack[--sp], true, &t2c_);
                bool t1c_; vmv_t src = vm_through(vm, stack[--sp], false, &t1c_);
                if ((src.tag != VMV_SLICE && src.tag != VMV_VARRAY && src.tag != VMV_VIEW) ||
                    (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "sha384 needs (bytes, mutable 48-byte slice)"); return false;
                }
                long long wrote3 = lw_sha384(src.p, src.n, (unsigned char *)(proven_u8 *)dst.p, dst.n);
                stack[sp++] = vmv_int((proven_i64)wrote3);
                break;
            }
            case IRW_AESCTR: {   // (key16, mut ctr16, src, mut dst) → u64 — 권한 없음(순수)
                if (sp < 4) return false;
                bool t4c_; vmv_t dst = vm_through(vm, stack[--sp], true,  &t4c_);
                bool t3c_; vmv_t src = vm_through(vm, stack[--sp], false, &t3c_);
                bool t2c_; vmv_t ctr = vm_through(vm, stack[--sp], true,  &t2c_);
                bool t1c_; vmv_t key = vm_through(vm, stack[--sp], false, &t1c_);
                if ((key.tag != VMV_SLICE && key.tag != VMV_VARRAY && key.tag != VMV_VIEW) ||
                    (ctr.tag != VMV_SLICE && ctr.tag != VMV_VARRAY) ||
                    (src.tag != VMV_SLICE && src.tag != VMV_VARRAY && src.tag != VMV_VIEW) ||
                    (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "aes_ctr needs (16-byte key, mutable 16-byte counter, bytes, mutable bytes)");
                    return false;
                }
                long long nact = lw_aes_ctr(key.p, key.n, (void *)ctr.p, ctr.n,
                                            src.p, src.n, (void *)dst.p, dst.n);
                stack[sp++] = vmv_int((proven_i64)nact);
                break;
            }
            case IRW_AESROUND: case IRW_AESLAST: {   // (mut st16, rk16) → 16 — 권한 없음(순수)
                // ★ VM 은 언제나 **표 셈**이다 — 기계 명령을 못 돌린다. 그래서 오라클이 그 경로의 차등 시험이 된다.
                if (sp < 2) return false;
                bool ar2_; vmv_t rkv = vm_through(vm, stack[--sp], false, &ar2_);
                bool ar1_; vmv_t stv = vm_through(vm, stack[--sp], true,  &ar1_);
                if ((stv.tag != VMV_SLICE && stv.tag != VMV_VARRAY) ||
                    (rkv.tag != VMV_SLICE && rkv.tag != VMV_VARRAY && rkv.tag != VMV_VIEW)) {
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "`aes_round` needs (mutable 16-byte state, 16-byte round key)");
                    return false;
                }
                long long nar = lw_aes_round((void *)stv.p, stv.n, rkv.p, rkv.n, in->w == IRW_AESLAST);
                stack[sp++] = vmv_int((proven_i64)nar);
                break;
            }
            case IRW_CHAPOLY: {   // (key32, mut ctr16, mut st, src, mut dst) → u64 — 권한 없음
                // ★ VM 은 **엮지 않은 판**을 돈다(잎 둘을 차례로) ⇒ 오라클이 엮은 경로의 차등 시험이다.
                if (sp < 5) return false;
                bool w5_; vmv_t dst = vm_through(vm, stack[--sp], true,  &w5_);
                bool w4_; vmv_t src = vm_through(vm, stack[--sp], false, &w4_);
                bool w3_; vmv_t stv = vm_through(vm, stack[--sp], true,  &w3_);
                bool w2_; vmv_t ctr = vm_through(vm, stack[--sp], true,  &w2_);
                bool w1_; vmv_t key = vm_through(vm, stack[--sp], false, &w1_);
                if ((key.tag != VMV_SLICE && key.tag != VMV_VARRAY && key.tag != VMV_VIEW) ||
                    (ctr.tag != VMV_SLICE && ctr.tag != VMV_VARRAY) ||
                    (stv.tag != VMV_SLICE && stv.tag != VMV_VARRAY) ||
                    (src.tag != VMV_SLICE && src.tag != VMV_VARRAY && src.tag != VMV_VIEW) ||
                    (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "chacha_poly needs (32-byte key, mutable 16-byte counter block, "
                            "mutable poly state, bytes, mutable bytes)");
                    return false;
                }
                long long ncp = lw_chacha_poly(key.p, key.n, (void *)ctr.p, ctr.n,
                                               (void *)stv.p, stv.n, src.p, src.n,
                                               (void *)dst.p, dst.n);
                stack[sp++] = vmv_int((proven_i64)ncp);
                break;
            }
            case IRW_AESGCM: {   // (key16, mut ctr16, h16, mut z16, src, mut dst) → u64 — 권한 없음
                // ★ VM 은 **엮지 않은 판**을 돈다(잎 둘을 차례로) ⇒ 오라클이 엮은 경로의 차등 시험이다.
                if (sp < 6) return false;
                bool q6_; vmv_t dst = vm_through(vm, stack[--sp], true,  &q6_);
                bool q5_; vmv_t src = vm_through(vm, stack[--sp], false, &q5_);
                bool q4_; vmv_t zz  = vm_through(vm, stack[--sp], true,  &q4_);
                bool q3_; vmv_t hh  = vm_through(vm, stack[--sp], false, &q3_);
                bool q2_; vmv_t ctr = vm_through(vm, stack[--sp], true,  &q2_);
                bool q1_; vmv_t key = vm_through(vm, stack[--sp], false, &q1_);
                if ((key.tag != VMV_SLICE && key.tag != VMV_VARRAY && key.tag != VMV_VIEW) ||
                    (ctr.tag != VMV_SLICE && ctr.tag != VMV_VARRAY) ||
                    (hh.tag  != VMV_SLICE && hh.tag  != VMV_VARRAY && hh.tag != VMV_VIEW) ||
                    (zz.tag  != VMV_SLICE && zz.tag  != VMV_VARRAY) ||
                    (src.tag != VMV_SLICE && src.tag != VMV_VARRAY && src.tag != VMV_VIEW) ||
                    (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "aes_gcm needs (16-byte key, mutable 16-byte counter, 16-byte H, "
                            "mutable 16-byte accumulator, bytes, mutable bytes)");
                    return false;
                }
                long long ngc = lw_aes_gcm(key.p, key.n, (void *)ctr.p, ctr.n,
                                           hh.p, hh.n, (void *)zz.p, zz.n,
                                           src.p, src.n, (void *)dst.p, dst.n);
                stack[sp++] = vmv_int((proven_i64)ngc);
                break;
            }
            case IRW_POLY1305: {   // (mut st, data) → u64 — 권한 없음(순수)
                if (sp < 2) return false;
                bool p2c_; vmv_t dat = vm_through(vm, stack[--sp], false, &p2c_);
                bool p1c_; vmv_t stv = vm_through(vm, stack[--sp], true,  &p1c_);
                if ((stv.tag != VMV_SLICE && stv.tag != VMV_VARRAY) ||
                    (dat.tag != VMV_SLICE && dat.tag != VMV_VARRAY && dat.tag != VMV_VIEW)) {
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "poly1305 needs (mutable state of 10 or more u64, bytes)");
                    return false;
                }
                long long npl = lw_poly1305((void *)stv.p, stv.n, dat.p, dat.n);
                stack[sp++] = vmv_int((proven_i64)npl);
                break;
            }
            case IRW_CHACHA20: {   // (key32, mut ctr16, src, mut dst) → u64 — 권한 없음(순수)
                // ★ VM 은 언제나 **셈 판**이다 — SIMD 를 못 돈다. 그래서 오라클이 그 경로의 차등 시험이 된다.
                if (sp < 4) return false;
                bool c4c_; vmv_t dst = vm_through(vm, stack[--sp], true,  &c4c_);
                bool c3c_; vmv_t src = vm_through(vm, stack[--sp], false, &c3c_);
                bool c2c_; vmv_t ctr = vm_through(vm, stack[--sp], true,  &c2c_);
                bool c1c_; vmv_t key = vm_through(vm, stack[--sp], false, &c1c_);
                if ((key.tag != VMV_SLICE && key.tag != VMV_VARRAY && key.tag != VMV_VIEW) ||
                    (ctr.tag != VMV_SLICE && ctr.tag != VMV_VARRAY) ||
                    (src.tag != VMV_SLICE && src.tag != VMV_VARRAY && src.tag != VMV_VIEW) ||
                    (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "chacha20 needs (32-byte key, mutable 16-byte counter block, bytes, mutable bytes)");
                    return false;
                }
                long long ncc = lw_chacha20(key.p, key.n, (void *)ctr.p, ctr.n,
                                            src.p, src.n, (void *)dst.p, dst.n);
                stack[sp++] = vmv_int((proven_i64)ncc);
                break;
            }
            case IRW_GHASH: {   // (h16, mut z16, data) → u64 — 권한 없음(순수)
                if (sp < 3) return false;
                bool g3c_; vmv_t dat = vm_through(vm, stack[--sp], false, &g3c_);
                bool g2c_; vmv_t zz  = vm_through(vm, stack[--sp], true,  &g2c_);
                bool g1c_; vmv_t hh  = vm_through(vm, stack[--sp], false, &g1c_);
                if ((hh.tag != VMV_SLICE && hh.tag != VMV_VARRAY && hh.tag != VMV_VIEW) ||
                    (zz.tag != VMV_SLICE && zz.tag != VMV_VARRAY) ||
                    (dat.tag != VMV_SLICE && dat.tag != VMV_VARRAY && dat.tag != VMV_VIEW)) {
                    vm_diag(vm->diags, "E-VM-TYPE",
                            "ghash needs (16-byte H, mutable 16-byte accumulator, bytes)");
                    return false;
                }
                long long ngh = lw_ghash(hh.p, hh.n, (void *)zz.p, zz.n, dat.p, dat.n);
                stack[sp++] = vmv_int((proven_i64)ngh);
                break;
            }
            case IRW_RANDBYTES: {   // cap random — (mut slice) → u64 채운 바이트 수
                if (sp < 1) return false;
                bool thr_r; vmv_t dst = vm_through(vm, stack[--sp], true, &thr_r);
                if (dst.tag != VMV_SLICE && dst.tag != VMV_VARRAY) {
                    vm_diag(vm->diags, "E-VM-TYPE", "random_bytes needs a mutable byte slice"); return false;
                }
                unsigned long hfk_ = 1;
                int hf_ = lw_hf_probe("random", &hfk_);
                proven_size_t n = (hf_ == 2) ? (proven_size_t)lw_hf_cap(dst.n, hfk_) : dst.n;
                if (hf_ == 1) n = 0;   /* ★ random 은 option 이 아니다 — 채운 바이트 수가 답이다 */
                else if (n && !proven_sys_random_bytes((void *)(proven_u8 *)dst.p, n)) n = 0;
                stack[sp++] = vmv_int((proven_i64)n);
                break;
            }
            case IRW_RNGNEXT: {   // (u64 상태) → u64 다음 상태
                if (sp < 1) return false;
                vmv_t sv = stack[--sp];
                if (sv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "rng_next needs a u64 state"); return false; }
                proven_u64 z = (proven_u64)sv.i + 0x9e3779b97f4a7c15ull;
                z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
                z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
                z = z ^ (z >> 31);
                stack[sp++] = vmv_int((proven_i64)z);
                break;
            }
            case IRW_TTYSIZE: {   // () → option u64 (행<<32 | 열)
                struct winsize ws;
                if (!isatty(1) || ioctl(1, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0) {
                    stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break;   // 모르면 **모른다고** 답한다
                }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int(((proven_i64)ws.ws_row << 32) | (proven_i64)ws.ws_col);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_DREAD: {
                if (sp < 2) return false;
                vmv_t dv = stack[--sp], hv = stack[--sp];
                if (hv.tag != VMV_INT || (dv.tag != VMV_SLICE && dv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "dir_read needs (handle, destination bytes)"); return false;
                }
                if (hv.i < 0 || hv.i >= VM_MAXFILE || !vm->dirs[hv.i]) {
                    vm_diag(vm->diags, "E-VM-FHANDLE", "not an open directory handle"); return false;
                }
                errno = 0;
                struct dirent *de = readdir(vm->dirs[hv.i]);
                if (!de) {
                    // ★ NULL 은 **끝**(errno==0)이거나 **오류**(errno!=0)다 — 둘을 가른다.
                    if (errno) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                    if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                    vm->boxes[vm->nbox] = vmv_int(0);   // ★ 0 = 끝(EOF 와 같은 규율 — 이름은 절대 0 길이가 아니다)
                    stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                    break;
                }
                size_t nl = strlen(de->d_name);
                if (nl > dv.n) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }   // 이름이 버퍼에 안 맞으면 none
                memcpy((void *)(uintptr_t)dv.p, de->d_name, nl);
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int((proven_i64)nl);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_DCLOSE: {
                if (sp < 1) return false;
                vmv_t hv = stack[--sp];
                if (hv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "dir_close needs a handle"); return false; }
                if (hv.i < 0 || hv.i >= VM_MAXFILE || !vm->dirs[hv.i]) {
                    vm_diag(vm->diags, "E-VM-FHANDLE", "not an open directory handle"); return false;
                }
                int rc = closedir(vm->dirs[hv.i]);
                vm->dirs[hv.i] = NULL;
                stack[sp++] = vmv_int(rc == 0 ? 1 : 0);
                break;
            }
            case IRW_LTYPE:
            case IRW_FTYPE: {
                if (sp < 1) return false;
                vmv_t pv = stack[--sp];
                if (pv.tag != VMV_SLICE && pv.tag != VMV_VARRAY) {
                    vm_diag(vm->diags, "E-VM-TYPE", "file_type needs a path (byte slice)"); return false;
                }
                char pb[4096];
                if (pv.n == 0 || pv.n >= sizeof pb) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                (void)low_bcopy(pb, sizeof pb, pv.p, pv.n);
                struct stat stbuf;
                // ★★★ `link_type` 은 **따라가지 않는다**(lstat) — 링크 자신을 본다. `file_type` 은
                //   그대로 따라간다(stat). 낱말이 둘인 이유가 이 한 줄이다(X-0030 ⓐ · WO-0210).
                bool nofollow = (in->w == IRW_LTYPE);
                if ((nofollow ? lstat(pb, &stbuf) : stat(pb, &stbuf)) != 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }   // 없으면 none
                // 0 = 보통 파일 · 1 = 디렉터리 · 2 = 그 밖 · 3 = 심링크(link_type 에서만 나온다)
                proven_i64 t = (nofollow && S_ISLNK(stbuf.st_mode)) ? 3
                             : S_ISDIR(stbuf.st_mode) ? 1 : S_ISREG(stbuf.st_mode) ? 0 : 2;
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = vmv_int(t);
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_DMAKE: case IRW_PREMOVE: {
                if (sp < 1) return false;
                vmv_t pv = stack[--sp];
                if (pv.tag != VMV_SLICE && pv.tag != VMV_VARRAY) {
                    vm_diag(vm->diags, "E-VM-TYPE", "this fs op needs a path (byte slice)"); return false;
                }
                char pb[4096];
                if (pv.n == 0 || pv.n >= sizeof pb) { stack[sp++] = vmv_int(0); break; }   // 못 하면 false
                (void)low_bcopy(pb, sizeof pb, pv.p, pv.n);
                int rc = (in->w == IRW_DMAKE) ? mkdir(pb, 0777) : remove(pb);
                stack[sp++] = vmv_int(rc == 0 ? 1 : 0);   // ★ 이미 있거나 권한·공간 없으면 false(트랩 아님)
                break;
            }
            case IRW_PRENAME: {
                if (sp < 2) return false;
                vmv_t nv = stack[--sp], ov = stack[--sp];   // new, old
                if ((ov.tag != VMV_SLICE && ov.tag != VMV_VARRAY) ||
                    (nv.tag != VMV_SLICE && nv.tag != VMV_VARRAY)) {
                    vm_diag(vm->diags, "E-VM-TYPE", "path_rename needs (old path, new path)"); return false;
                }
                char ob[4096], nb[4096];
                if (ov.n == 0 || ov.n >= sizeof ob || nv.n == 0 || nv.n >= sizeof nb) { stack[sp++] = vmv_int(0); break; }
                (void)low_bcopy(ob, sizeof ob, ov.p, ov.n);
                (void)low_bcopy(nb, sizeof nb, nv.p, nv.n);
                stack[sp++] = vmv_int(rename(ob, nb) == 0 ? 1 : 0);
                break;
            }
            case IRW_ENVGET: {
                if (sp == 0) return false;
                vmv_t nv = stack[--sp];
                if (nv.tag != VMV_SLICE && nv.tag != VMV_VARRAY) {
                    vm_diag(vm->diags, "E-VM-TYPE", "env_get needs a name (byte slice)"); return false;
                }
                if (lw_hf_probe("env", NULL) == 1) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                const char *hit = NULL; proven_size_t hitn = 0;
                for (char **e = environ; e && *e; e++) {
                    const char *eq = strchr(*e, '=');
                    if (!eq) continue;
                    if ((proven_size_t)(eq - *e) != nv.n) continue;
                    if (memcmp(*e, nv.p, nv.n) != 0) continue;
                    hit = eq + 1; hitn = strlen(eq + 1); break;
                }
                if (!hit) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = (vmv_t){ .tag = VMV_SLICE, .p = (const proven_u8 *)hit, .n = hitn };
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_ARGV: {
                if (sp == 0) return false;
                vmv_t iv = stack[--sp];
                if (iv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "arg needs an integer index"); return false; }
                if (iv.i < 0 || (proven_u64)iv.i >= (proven_u64)vm->npargs) {
                    stack[sp++] = (vmv_t){ .tag = VMV_NONE };   // 범위 밖 = 없음(값)
                    break;
                }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). The emitted C shares the same number (LW_BOXPOOL), so a loop that wraps a value per iteration ends the same way there"); return false; }
                vm->boxes[vm->nbox] = (vmv_t){ .tag = VMV_SLICE, .p = vm->pargs[iv.i].ptr, .n = vm->pargs[iv.i].size };
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            // ★★★ **`value_or` — 부분 op 을 총체형으로** (RFC-0016 §200). `some_value`/`ok_value` 는
            //   태그가 안 맞으면 **panic** 한다(부분형). `value_or v <기본값>` 은 그 자리를 **총체**로
            //   만든다: some/ok 면 payload, none/err 면 기본값. 트랩 대신 **값**을 돌려주는 길.
            case IRW_HASVAL: {
                // ★ *"값이 들어 있나"* — some/ok 면 1, none/err 면 0. `value_or` 의 지연 분기가 쓴다.
                //   `is_some` 은 result 를, `is_ok` 는 option 을 거절하므로 **둘 다 받는 것**이 필요했다.
                if (sp < 1) return false;
                vmv_t v = stack[sp - 1];
                if (v.tag == VMV_SOME || v.tag == VMV_OK) stack[sp - 1] = vmv_int(1);
                else if (v.tag == VMV_NONE || v.tag == VMV_ERR) stack[sp - 1] = vmv_int(0);
                else { vm_diag(vm->diags, "E-VM-TYPE", "value_or needs an option or a result"); return false; }
                break;
            }
            case IRW_VALOR: {
                if (sp < 2) return false;
                vmv_t dflt = stack[--sp], v = stack[--sp];
                if (v.tag == VMV_SOME || v.tag == VMV_OK) stack[sp++] = vm->boxes[v.box];
                else if (v.tag == VMV_NONE || v.tag == VMV_ERR) stack[sp++] = dflt;
                else { vm_diag(vm->diags, "E-VM-TYPE", "value_or needs an option or a result"); return false; }
                break;
            }
            // ★★★ **`pop` — 총체형 스택 꺼내기** (RFC-0016 §160). 비었으면 **none**(panic 아님).
            //   기존 IRW_SPOP_INTO(`pop s into v`)는 **부분형**(bool 을 주고 슬롯에 쓴다) — 이쪽은
            //   option 을 **값으로** 돌려주므로 `value_or` 와 바로 이어 붙는다.
            case IRW_SPOP: {
                if (sp == 0) return false;
                vmv_t s = stack[--sp];
                if (s.tag != VMV_STACK) { vm_diag(vm->diags, "E-VM-TYPE", "pop needs a stack"); return false; }
                vmstk_t *st = &vm->stks[s.box];
                if (st->n == 0) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted — 4096 slots for the values that `some`/`ok` wrap, and this pool keeps every value still reachable — it is reclaimed at loop back-edges and when an op returns a plain number (docs/runtime-pools.md). \u2605 The emitted C does NOT share this fate for a plain `option u64`: its fast path carries option/result as a (tag, value) PAIR with no pool at all, so the same loop keeps running natively — this is a DIVERGENCE between the backends, not your program being too big"); return false; }
                vm->boxes[vm->nbox] = st->items[--st->n];
                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                break;
            }
            case IRW_WRAP_ERR:
                if (sp >= VM_STACK) return false;
                stack[sp++] = (vmv_t){ .tag = VMV_ERR, .i = in->a };
                break;
            case IRW_TRY: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag == VMV_ERR) { *ret = v; return true; }   // propagate
                if (v.tag == VMV_OK) stack[sp++] = vm->boxes[v.box];
                else stack[sp++] = v;
                break;
            }
            case IRW_SNEW: {   // pop capacity (advisory in the VM), allot a stack
                if (sp == 0) return false;
                if (vm->nstk >= VM_MAXSTK) {
                    // ★ 레코드·비트셋과 **같은 말**: 이건 **VM 의 한계**이지 프로그램의 결함이 아니다.
                    vm_diag(vm->diags, "E-VM-STKPOOL",
                            "the VM's stack-container pool is exhausted. A stack is an ARRAY and a "
                            "LENGTH, but this interpreter boxes it in a fixed pool. This is a limit "
                            "OF THE VM, not a defect in your program — the native build lowers a "
                            "stack to a plain array in the frame");
                    return false;
                }
                // ★★★ **선언 capacity 를 실제 한도로 쓴다**(2026-07-23, F2/F3). 전엔 버리고(sp--)
                //   push 가 하드코딩 128 을 봐, `capacity 2` 에 4 개를 밀어도 통과했고(both-wrong),
                //   `capacity 129` 는 VM 통과·native panic(VM≠native)였다. 이제 capacity 를 담고
                //   push 가 그 한도를 본다. 물리 저장은 VM_STKCAP(128)까지 — 그보다 큰 capacity 는
                //   native(K_STK_CAP)와 같이 거절한다("없는 것을 있는 척하지 않는다").
                { vmv_t cv = stack[--sp];
                  if (cv.tag != VMV_INT || cv.i < 0) { vm_diag(vm->diags, "E-VM-TYPE", "stack capacity must be a non-negative int"); return false; }
                  if (cv.i > VM_STKCAP) { vm_diag(vm->diags, "E-VM-BOUNDS", "stack capacity exceeded"); return false; }
                  vm->stks[vm->nstk].n = 0; vm->stks[vm->nstk].cap = (proven_size_t)cv.i; }
                stack[sp++] = (vmv_t){ .tag = VMV_STACK, .box = (proven_i32)vm->nstk++ };
                break;
            }
            case IRW_SPUSH: {
                if (sp < 2) return false;
                vmv_t v = stack[--sp], s = stack[--sp];
                if (s.tag != VMV_STACK) { vm_diag(vm->diags, "E-VM-TYPE", "push needs a stack"); return false; }
                vmstk_t *st = &vm->stks[s.box];
                if (st->n >= st->cap) { vm_diag(vm->diags, "E-VM-BOUNDS", "stack capacity exceeded"); return false; }
                if (!vm_promote(vm, &v)) return false;
                st->items[st->n++] = v;
                stack[sp++] = vmv_int(0);   // unit
                break;
            }
            case IRW_SPOP_INTO: {
                if (sp == 0) return false;
                vmv_t s = stack[--sp];
                if (s.tag != VMV_STACK) { vm_diag(vm->diags, "E-VM-TYPE", "pop needs a stack"); return false; }
                vmstk_t *st = &vm->stks[s.box];
                if (st->n == 0) { stack[sp++] = vmv_int(0); break; }
                locals[in->a] = st->items[--st->n];
                stack[sp++] = vmv_int(1);
                break;
            }
            case IRW_BNEW: {
                if (sp == 0) return false;
                if (vm->nbset >= VM_MAXBSET) {
                    // ★★★ 레코드와 **같은 말**을 한다: 이것은 **VM 의 한계**이지
                    //   프로그램의 결함이 아니다. 네이티브는 비트셋을 **64비트 마스크**로
                    //   내리고 **박스를 아예 안 쓴다**(DECISION-0018).
                    vm_diag(vm->diags, "E-VM-BSETPOOL",
                            "the VM's bitset pool is exhausted. A bitset is a 64-bit MASK, but this "
                            "interpreter boxes it in a fixed pool and a loop that makes bitsets runs "
                            "it dry. This is a limit OF THE VM, not a defect in your program — the "
                            "native build lowers a bitset to a plain machine word");
                    return false;
                }
                vmv_t nv = stack[--sp];
                if (nv.tag != VMV_INT || nv.i > 64) { vm_diag(vm->diags, "E-VM-BOUNDS", "bitset width > 64 (S5 core)"); return false; }
                vm->bsets[vm->nbset] = 0;
                vm->bwid[vm->nbset] = (proven_u8)(nv.i <= 0 ? 64 : nv.i);   // ★ 폭을 기억한다 — complement 가 필요로 한다
                stack[sp++] = (vmv_t){ .tag = VMV_BITSET, .box = (proven_i32)vm->nbset++ };
                break;
            }
            case IRW_CONTAINS: {
                if (sp < 2) return false;
                vmv_t iv = stack[--sp], bv = stack[--sp];
                if (bv.tag != VMV_BITSET || iv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "contains needs bitset + small int"); return false; }
                { proven_i64 bw = (in->a & 0x800000) ? (in->a & 0x7f) : 64;   // ★ 선언 폭까지
                  if (iv.i < 0 || iv.i >= bw) { vm_diag(vm->diags, "E-VM-BOUNDS", "bitset element out of range"); return false; } }
                stack[sp++] = vmv_int((vm->bsets[bv.box] >> iv.i) & 1u);
                break;
            }
            case IRW_COUNT: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag == VMV_STACK) { stack[sp++] = vmv_int((proven_i64)vm->stks[v.box].n); break; }
                if (v.tag != VMV_BITSET) { vm_diag(vm->diags, "E-VM-TYPE", "count needs a stack/bitset"); return false; }
                proven_u64 bits = vm->bsets[v.box]; proven_i64 k = 0;
                while (bits) { bits &= bits - 1; k++; }
                stack[sp++] = vmv_int(k);
                break;
            }
            // ★★★ **집합 연산** (RFC-0010 §6.7.1) — 전부 **분기 없는 워드 연산**이다(S2).
            case IRW_BREMOVE: {
                if (sp < 2) return false;
                vmv_t iv = stack[--sp], bv = stack[--sp];
                if (bv.tag != VMV_BITSET || iv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "remove needs a set + a small int"); return false; }
                { proven_i64 bw = (in->a & 0x800000) ? (in->a & 0x7f) : 64;   // ★ 선언 폭까지
                  if (iv.i < 0 || iv.i >= bw) { vm_diag(vm->diags, "E-VM-BOUNDS", "bitset element out of range"); return false; } }
                vm->bsets[bv.box] &= ~((proven_u64)1 << iv.i);
                stack[sp++] = vmv_int(0);   // unit
                break;
            }
            case IRW_BUNION: case IRW_BINTER: case IRW_BDIFF: {
                if (sp < 2) return false;
                vmv_t b2 = stack[--sp], a2 = stack[--sp];
                if (a2.tag != VMV_BITSET || b2.tag != VMV_BITSET) { vm_diag(vm->diags, "E-VM-TYPE", "union/intersect/difference need two sets"); return false; }
                if (vm->nbset >= VM_MAXBSET) { vm_diag(vm->diags, "E-VM-BSETPOOL", "the VM's bitset pool is exhausted"); return false; }
                proven_u64 x = vm->bsets[a2.box], y = vm->bsets[b2.box];
                vm->bsets[vm->nbset] = in->w == IRW_BUNION ? (x | y) : in->w == IRW_BINTER ? (x & y) : (x & ~y);
                vm->bwid[vm->nbset] = vm->bwid[a2.box];
                stack[sp++] = (vmv_t){ .tag = VMV_BITSET, .box = (proven_i32)vm->nbset++ };
                break;
            }
            case IRW_BCOMPL: {
                if (sp == 0) return false;
                vmv_t v2 = stack[--sp];
                if (v2.tag != VMV_BITSET) { vm_diag(vm->diags, "E-VM-TYPE", "complement needs a set"); return false; }
                if (vm->nbset >= VM_MAXBSET) { vm_diag(vm->diags, "E-VM-BSETPOOL", "the VM's bitset pool is exhausted"); return false; }
                proven_u8 w = in->a ? (proven_u8)in->a : (vm->bwid[v2.box] ? vm->bwid[v2.box] : 64);
                // ★ **폭으로 마스킹한다** — 그러지 않으면 `bitset 8` 의 여집합이 상위 56 비트를 켜서
                //   count 가 거짓말을 한다. 폭을 안 들고 있었으면 이 연산은 **옳을 수가 없었다**.
                proven_u64 m = w >= 64 ? ~(proven_u64)0 : (((proven_u64)1 << w) - 1);
                vm->bsets[vm->nbset] = (~vm->bsets[v2.box]) & m;
                vm->bwid[vm->nbset] = w;
                stack[sp++] = (vmv_t){ .tag = VMV_BITSET, .box = (proven_i32)vm->nbset++ };
                break;
            }
            case IRW_BEMPTY: {
                if (sp == 0) return false;
                vmv_t v2 = stack[--sp];
                if (v2.tag != VMV_BITSET) { vm_diag(vm->diags, "E-VM-TYPE", "is_empty needs a set"); return false; }
                stack[sp++] = vmv_int(vm->bsets[v2.box] == 0);
                break;
            }
            case IRW_BSUBSET: {
                if (sp < 2) return false;
                vmv_t b2 = stack[--sp], a2 = stack[--sp];
                if (a2.tag != VMV_BITSET || b2.tag != VMV_BITSET) { vm_diag(vm->diags, "E-VM-TYPE", "is_subset needs two sets"); return false; }
                stack[sp++] = vmv_int((vm->bsets[a2.box] & ~vm->bsets[b2.box]) == 0);
                break;
            }
            case IRW_REF: case IRW_MREF: {
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                bool bmut = (in->w == IRW_MREF);
                proven_u32 tag = ++vm->btag & 0x7fffffffu;
                // ★★ 2026-11-12 (W-20261111-2349 E5 · docs/known-defects/vm-borrow-stack-loop-ref.md) — 주인에게서 새 빌림을 짓는 것은 **주인의 접근**이다:
                //   새 `mut_ref` 는 그 칸의 앞선 빌림을 모두 끝내고(주인의 쓰기와 같다), 새 `ref` 는 앞선 `mut_ref` 를 끝낸다(주인의 읽기와 같다).
                //   전엔 끝난 빌림이 더미에 남아, 되풀이 안에서 바퀴마다 `mut_ref o` 를 지어 넘기면 아홉째 바퀴에서 «borrow stack overflow» 로 멈췄다
                //   (네이티브는 끝까지). 끝낸 빌림을 그 뒤에 쓰면 전처럼 E-VM-EXCL 이다 — 검사층(E-EXCL)이 이미 막는 꼴이다.
                if (bmut) bstk_owner_write(&vm->frames[slot], (proven_u8)in->a);
                else bstk_owner_read(&vm->frames[slot], (proven_u8)in->a);
                vmbstk_t *b = bstk_find(&vm->frames[slot], (proven_u8)in->a, true);
                if (!b || b->n >= VM_BSTK_DEPTH) { vm_diag(vm->diags, "E-VM-EXCL", "borrow stack overflow"); return false; }
                b->tags[b->n++] = tag | (bmut ? VM_BTAG_MUT : 0);
                stack[sp++] = (vmv_t){ .tag = VMV_REF,
                                       .i = in->a | ((proven_i64)tag << 16) | (bmut ? VM_REF_MUT : 0),
                                       .n = (proven_size_t)vm->frames[slot].gen,
                                       .box = (proven_i32)slot };
                break;
            }
            case IRW_DEREF: {
                if (sp == 0) return false;
                vmv_t r = stack[--sp];
                if (r.tag != VMV_REF) { vm_diag(vm->diags, "E-VM-TYPE", "deref needs a reference"); return false; }
                vmframe_t *fr = &vm->frames[r.box];
                if (!fr->locs || fr->gen != (proven_u64)r.n) { vm_diag(vm->diags, "E-VM-DANGLING", "reference outlived its frame (use-after-return)"); return false; }
                if (!bstk_use(fr, (proven_u8)(r.i & VM_REF_SLOT), VM_REF_TAG(r.i), false)) {
                    vm_diag(vm->diags, "E-VM-EXCL", "borrow invalidated by a conflicting access (readers-XOR-writer)");
                    return false;
                }
                stack[sp++] = fr->locs[r.i & VM_REF_SLOT];
                break;
            }
            case IRW_FSTORE: {   // ★ 구조체 필드 쓰기: record, v → ()
                if (sp < 2) return false;
                vmv_t vv = stack[--sp];
                if (stack[sp - 1].tag == VMV_REF && vv.tag != VMV_INT && vv.tag != VMV_FLT && vv.tag != VMV_NONE) vm->refw++;   // ★ vm_ctx_t.refw
                bool thr_; vmv_t rv = vm_through(vm, stack[--sp], true, &thr_);
                if (!thr_) return false;          // ★ 쓰기이므로 write=true — 배타성이 여기서 산다
                // ★★★ **뷰의 필드에도 쓴다** — 그것이 곧 **디바이스 레지스터 쓰기**다(RFC-0042 D1).
                //   전엔 레코드에만 썼다. 그러면 MMIO 는 **읽기만** 가능했고, `write_volatile` 이
                //   **표현 불가능**했다. (뷰 읽기는 이미 있었다 — 쓰기만 없었다. `some`/`none` 과
                //   **똑같은 모양**의 구멍이다: 소비만 있고 생산이 없다.)
                if (rv.tag == VMV_VIEW) {
                    const low_ir_struct_t *s2 = &vm->ir->structs[rv.box];
                    proven_u8str_view_t w2 = vm->ir->fields[in->a];
                    bool f2 = false;
                    for (proven_size_t q = 0; q < s2->nf && !f2; q++) {
                        if (!proven_u8str_view_eq(s2->f[q].name, w2)) continue;
                        if (s2->f[q].arrn) {                     // ★ T2b-3d ⓓ — 배열 칸: 그 자리에 바이트를 베낀다
                            if (!vm_arr_copy(vm, &s2->f[q], vv, (proven_u8 *)(void *)(rv.p + s2->f[q].off))) return false;
                            f2 = true; break;
                        }
                        if (s2->is_shadow && s2->f[q].bxs1) {    // ★ RFC-0150 §8-12 — 스스로를 품는 칸: 마디의 주소 한 칸(none = 0)
                            const proven_u8 *pp = NULL;
                            if (vv.tag == VMV_SOME) {
                                vmv_t in2 = vm->boxes[vv.box];
                                if (in2.tag != VMV_VIEW) { vm_diag(vm->diags, "E-VM-TYPE", "a node field takes a node built in allocator bytes"); return false; }
                                pp = in2.p;
                            } else if (vv.tag != VMV_NONE) { vm_diag(vm->diags, "E-VM-TYPE", "a node field takes an option"); return false; }
                            memcpy((void *)(rv.p + s2->f[q].off), &pp, sizeof pp);
                            f2 = true; break;
                        }
                        if (s2->is_shadow && s2->f[q].slmeta) {  // ★ RFC-0135 D13 — 슬라이스 칸: (주소, 길이) 두 낱말을 적는다
                            if (vv.tag != VMV_SLICE && vv.tag != VMV_VARRAY) { vm_diag(vm->diags, "E-VM-TYPE", "a slice field takes a slice"); return false; }
                            // ★ RFC-0137 P3 — 포인터는 포인터로 베낀다(정수를 거치면 능력 기계에서 출처를 잃는다). 길이는 포인터 칸 뒤.
                            const proven_u8 *pp = vv.p; proven_u64 pn = (proven_u64)vv.n;
                            memcpy((void *)(rv.p + s2->f[q].off), &pp, sizeof pp); memcpy((void *)(rv.p + s2->f[q].off + low_ptr_slot()), &pn, 8);
                            f2 = true; break;
                        }
#if defined(__SIZEOF_INT128__)
                        if (s2->f[q].size == 16) { vm_put16((proven_u8 *)(void *)(rv.p + s2->f[q].off), vv, s2->f[q].be); f2 = true; break; }   // ★ RFC-0151 §9.4.1
#endif
                        proven_u64 x = (proven_u64)vv.i;
                        if (!vm_en_tonum(vm->ir, &s2->f[q], &x)) { vm_diag(vm->diags, "E-VM-TYPE", "an enum field holds no variant"); return false; }
                        proven_u8 *p2 = (proven_u8 *)(void *)(rv.p + s2->f[q].off);
                        if (s2->f[q].be)
                            for (proven_u8 kk = 0; kk < s2->f[q].size; kk++)
                                p2[kk] = (proven_u8)(x >> (8 * (s2->f[q].size - 1 - kk)));
                        else
                            for (proven_u8 kk = 0; kk < s2->f[q].size; kk++)
                                p2[kk] = (proven_u8)(x >> (8 * kk));
                        f2 = true;
                    }
                    if (!f2) { vm_diag(vm->diags, "E-VM-FIELD", "no such register in this block"); return false; }
                    break;
                }
                if (rv.tag != VMV_REC) {
                    vm_diag(vm->diags, "E-VM-TYPE", "set field needs a record"); return false;
                }
                if (!vm_fw_keep(vm, a->d->nwin ? &a->win : NULL, rv, &vv)) return false;   // ★ RFC-0132 P4e — 남의 레코드 칸이면 풀로
                proven_u8str_view_t want = vm->ir->fields[in->a];
                vmrec_t *r = VM_RECV(vm, rv);
                const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
                bool found = false;
                const low_ir_sfield_t *asf = vm_arr_field(vm, vm_mk_arr(vm, r->make_idx), want);
                for (proven_size_t q = 0; q < r->nfields && !found; q++)
                    if (proven_u8str_view_eq(mk->fields[q], want)) {
                        // ★ T2b-3b — 배열 칸에 쓰면 바이트를 **제자리에** 베낀다(칸은 계속 이 레코드의 바이트를 본다)
                        if (asf) { if (!vm_arr_copy(vm, asf, vv, (proven_u8 *)(void *)VM_F(*r, q).p)) return false; }
                        else VM_F(*r, q) = vv;
                        found = true;
                    }
                if (!found) { vm_diag(vm->diags, "E-VM-FIELD", "no such field on this record"); return false; }
                break;
            }
            case IRW_FIELD: {
                if (sp == 0) return false;
                bool thr_; vmv_t v = vm_through(vm, stack[--sp], false, &thr_);
                if (!thr_) return false;          // ★ 참조면 따라간다(세대·빌림 검사 포함)
                proven_u8str_view_t want = vm->ir->fields[in->a];
                bool found = false;
                if (v.tag == VMV_REC) {
                    const vmrec_t *r = VM_RECV(vm, v);
                    const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
                    for (proven_size_t i = 0; i < r->nfields && !found; i++)
                        if (proven_u8str_view_eq(mk->fields[i], want)) { stack[sp++] = VM_F(*r, i); found = true; }
                } else if (v.tag == VMV_VIEW) {
                    // zero-copy field read: bytes at the layout offset, endian-decoded
                    const low_ir_struct_t *s = &vm->ir->structs[v.box];
                    for (proven_size_t i = 0; i < s->nf && !found; i++)
                        if (proven_u8str_view_eq(s->f[i].name, want)) {
                            // ★ **중첩 구조체 필드** — 값이 아니라 **안쪽 뷰**를 준다(무복사).
                            //   그래야 `field (field v i) a` 가 이어진다.
                            if (s->f[i].arrn) {                  // ★ T2b-3d ⓓ — 배열 칸: 그 바이트를 보는 슬라이스(무복사)
                                stack[sp++] = vm_arr_view(&s->f[i], (proven_u8 *)(void *)(v.p + s->f[i].off));
                                found = true;
                                break;
                            }
                            if (s->is_shadow && s->f[i].bxs1) {     // ★ RFC-0150 §8-12 — 스스로를 품는 칸: 주소가 0 이면 none, 아니면 그 마디의 뷰
                                const proven_u8 *pp = NULL;
                                memcpy(&pp, v.p + s->f[i].off, sizeof pp);
                                if (!pp) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; found = true; break; }
                                if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted while reading a node field"); return false; }
                                proven_i32 bx = s->f[i].bxs1 - 1;
                                vm->boxes[vm->nbox] = (vmv_t){ .tag = VMV_VIEW, .p = pp, .n = vm->ir->structs[bx].total, .box = bx };
                                stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                                found = true;
                                break;
                            }
                            if (s->is_shadow && s->f[i].slmeta) {   // ★ RFC-0135 D13 — 슬라이스 칸: (주소, 길이) 에서 슬라이스를 되살린다
                                const proven_u8 *pp = NULL; proven_u64 pn = 0;
                                memcpy(&pp, v.p + s->f[i].off, sizeof pp); memcpy(&pn, v.p + s->f[i].off + low_ptr_slot(), 8);
                                proven_u8 es = (proven_u8)(s->f[i].slmeta & 0xff); proven_i64 mt = s->f[i].slmeta & (IR_FLT_BIT | IR_SGN_BIT);
                                stack[sp++] = (es <= 1 && !mt) ? (vmv_t){ .tag = VMV_SLICE, .p = pp, .n = (proven_size_t)pn }
                                                               : (vmv_t){ .tag = VMV_VARRAY, .i = mt, .p = pp, .n = (proven_size_t)pn, .box = (proven_i32)es };
                                found = true;
                                break;
                            }
                            if (s->f[i].sidx >= 0) {
                                stack[sp++] = (vmv_t){ .tag = VMV_VIEW, .p = v.p + s->f[i].off,
                                                       .n = s->f[i].size,
                                                       .box = (proven_i32)s->f[i].sidx };
                                found = true;
                                break;
                            }
                            proven_u64 x = 0;
                            const proven_u8 *p = v.p + s->f[i].off;
#if defined(__SIZEOF_INT128__)
                            if (s->f[i].size == 16) { stack[sp++] = vm_get16(p, s->f[i].be); found = true; break; }   // ★ RFC-0151 §9.4.1
#endif
                            if (s->f[i].be) for (proven_u8 k = 0; k < s->f[i].size; k++) x = (x << 8) | p[k];
                            else            for (proven_u8 k = s->f[i].size; k-- > 0; ) x = (x << 8) | p[k];
                            if (!vm_en_tovi(vm->ir, &s->f[i], &x)) {   // ★ RFC-0150 §8-31 — 바이트의 번호를 갈래로
                                vm_diag(vm->diags, "E-VM-CAST", "the bytes under this enum field hold a number no variant has (they changed "
                                        "after `try_view` checked them)"); return false;
                            }
                            if (low_sfield_sgn(&s->f[i]) && s->f[i].size < 8) {   // ★ 부호 있는 칸은 부호를 늘린다(위 비트를 0 으로 두면 −5 가 4294967291)
                                const unsigned sh = 64u - 8u * s->f[i].size;
                                x = (proven_u64)((proven_i64)(x << sh) >> sh);
                            }
                            stack[sp++] = s->f[i].flt ? vmv_flt(ir_bits_to_f(x, s->f[i].size))
                                                      : vmv_int((proven_i64)x);
                            found = true;
                        }
                } else {
                    vm_diag(vm->diags, "E-VM-TYPE", "field access needs a record/view");
                    return false;
                }
                if (!found) { vm_diag(vm->diags, "E-VM-FIELD", "no such field on this record"); return false; }
                break;
            }
            case IRW_VIEW: case IRW_TRYVIEW: {
                if (sp == 0) return false;
                vmv_t b = stack[--sp];
                const low_ir_struct_t *s = &vm->ir->structs[in->a];
                if (b.tag != VMV_SLICE) { vm_diag(vm->diags, "E-VM-TYPE", "view needs a byte slice"); return false; }
                // `align n` is a contract, so the view boundary is where it is checked
                // (RFC-0051 §5.1): a mis-aligned base fails the view, exactly like a short one.
                bool aligned = s->align <= 1 || ((uintptr_t)(const void *)b.p % s->align) == 0;
                bool fits = b.n >= s->total && aligned;
                if (in->w == IRW_VIEW) {
                    if (!aligned) { vm_diag(vm->diags, "E-VM-ALIGN", "view: base address violates the struct's align contract (panic)"); return false; }
                    if (!fits) { vm_diag(vm->diags, "E-VM-VIEW", "view: slice shorter than the layout (panic)"); return false; }
                    stack[sp++] = (vmv_t){ .tag = VMV_VIEW, .p = b.p, .n = b.n, .box = (proven_i32)in->a };
                } else if (!fits) {
                    stack[sp++] = (vmv_t){ .tag = VMV_NONE };
                } else if (({ low_ir_cfield_t cf_[64]; proven_size_t nc_ = low_ir_struct_cfields(vm->ir, (proven_size_t)in->a, cf_, 64);
                              bool bad_ = false; for (proven_size_t q = 0; q < nc_; q++) if (!low_ir_cfield_ok(vm->ir, &cf_[q], b.p)) bad_ = true; bad_; })) {
                    stack[sp++] = (vmv_t){ .tag = VMV_NONE };   // ★ RFC-0150 §8-31 — `bool` 칸이 0 · 1 이 아니거나 열거 칸의 번호가 어느 갈래의 것도 아니다
                } else {
                    if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL",
                        "the VM's box pool is exhausted. `some(v)` / `ok(v)` wrap a value, and this "
                        "interpreter puts each one in a fixed pool. This is a limit OF THE VM, not "
                        "a defect in your program — the native build lowers option/result to a "
                        "(tag, value) PAIR in registers and boxes nothing"); return false; }
                    vm->boxes[vm->nbox] = (vmv_t){ .tag = VMV_VIEW, .p = b.p, .n = b.n, .box = (proven_i32)in->a };
                    stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                }
                break;
            }
            case IRW_ENCODE: {   // record/view → wire bytes per the layout (endian applied)
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                const low_ir_struct_t *s = &vm->ir->structs[in->a];
                if (vm->nenc >= VM_MAXENC || s->total > VM_ENCCAP) { vm_diag(vm->diags, "E-VM-VIEW", "encode buffer pool exhausted"); return false; }
                proven_u8 *outb = vm->encs[vm->nenc];
                memset(outb, 0, s->total);
                if (!vm_encode_into(vm, v, s, outb)) return false;
                stack[sp++] = (vmv_t){ .tag = VMV_SLICE, .p = outb, .n = s->total };
                vm->nenc++;
                break;
            }
            case IRW_SPLAT: case IRW_VLOAD: {
                proven_u8 lanes = (proven_u8)((in->a >> 8) & 0xff), esz = (proven_u8)(in->a & 0xff);
                bool lflt = (in->a & IR_FLT_BIT) != 0;
                bool lsgn = (in->a & IR_SGN_BIT) != 0;   // ★ 부호형 레인(vec iN)
                if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool. It REWINDS at loop boundaries and at return (docs/runtime-pools.md), so a loop no longer drains it; what is left is a real limit: this many vectors are LIVE AT ONCE (nested calls, or one frame naming more than 32 of them). The native fast path has NO such pool — it keeps a vector in the frame as a VALUE — so at THIS line the two backends still DIVERGE, and that is now the only divergence left here"); return false; }
                proven_u64 mask = esz >= 8 ? ~0ull : ((1ull << (8 * esz)) - 1);
                vm->vecs[vm->nvec].flt = lflt;
                vm->vecs[vm->nvec].sign = lsgn;
                if (in->w == IRW_SPLAT) {
                    if (sp == 0) return false;
                    vmv_t x = stack[--sp];
                    if (lflt) {
                        if (x.tag != VMV_FLT && x.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "splat needs a number"); return false; }
                        double xd = x.tag == VMV_FLT ? vmv_f(x) : (double)x.i;
                        for (proven_u8 k = 0; k < lanes; k++) vm->vecs[vm->nvec].l[k] = ir_f_to_bits(xd, esz);
                    } else {
                        if (x.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "splat needs an int"); return false; }
                        for (proven_u8 k = 0; k < lanes; k++) vm->vecs[vm->nvec].l[k] = (proven_u64)x.i & mask;
                    }
                } else {
                    if (sp < 2) return false;
                    vmv_t iv = stack[--sp], src = stack[--sp];
                    if (iv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "load index must be an int"); return false; }
                    proven_size_t i0 = (proven_size_t)iv.i;
                    if (src.tag == VMV_VARRAY && (proven_u8)src.box == esz) {
                        if (iv.i < 0 || i0 + lanes > src.n) { vm_diag(vm->diags, "E-VM-BOUNDS", "vector load out of bounds (panic)"); return false; }
                        for (proven_u8 k = 0; k < lanes; k++) {
                            proven_u64 x = 0;
                            const proven_u8 *p = src.p + (i0 + k) * (proven_size_t)esz;
                            for (proven_i32 b = esz; b-- > 0; ) x = (x << 8) | p[b];
                            vm->vecs[vm->nvec].l[k] = x;
                        }
                    } else if (src.tag == VMV_SLICE) {
                        if (iv.i < 0 || (i0 + lanes) * (proven_size_t)esz > src.n) { vm_diag(vm->diags, "E-VM-BOUNDS", "vector load out of bounds (panic)"); return false; }
                        for (proven_u8 k = 0; k < lanes; k++) {
                            proven_u64 x = 0;
                            const proven_u8 *p = src.p + (i0 + k) * (proven_size_t)esz;
                            for (proven_i32 b = esz; b-- > 0; ) x = (x << 8) | p[b];
                            vm->vecs[vm->nvec].l[k] = x;
                        }
                    } else {
                        vm_diag(vm->diags, "E-VM-TYPE", "load needs a matching typed array or byte slice");
                        return false;
                    }
                }
                vm->vecs[vm->nvec].n = lanes;
                vm->vecs[vm->nvec].esz = esz;
                stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                break;
            }
            case IRW_VSTORE: {   // dst, idx, vec → () ; 레인/esz 는 vec 이 실어 온다 (VLOAD 의 역)
                if (sp < 3) return false;
                vmv_t vv = stack[--sp], iv = stack[--sp], dst = stack[--sp];
                if (vv.tag != VMV_VEC || iv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "store needs a slice + an int + a vector"); return false; }
                proven_u8 lanes = vm->vecs[vv.box].n, esz = vm->vecs[vv.box].esz;
                proven_size_t i0 = (proven_size_t)iv.i;
                proven_u8 *base; proven_size_t limit;
                if (dst.tag == VMV_VARRAY && (proven_u8)dst.box == esz) { base = (proven_u8 *)(void *)(uintptr_t)dst.p; limit = dst.n; }
                else if (dst.tag == VMV_SLICE) { base = (proven_u8 *)(void *)(uintptr_t)dst.p; limit = dst.n / (proven_size_t)esz; }
                else { vm_diag(vm->diags, "E-VM-TYPE", "store needs a matching typed array or byte slice"); return false; }
                if (iv.i < 0 || i0 + lanes > limit) { vm_diag(vm->diags, "E-VM-BOUNDS", "vector store out of bounds (panic)"); return false; }
                for (proven_u8 k = 0; k < lanes; k++) {
                    proven_u64 x = vm->vecs[vv.box].l[k];
                    proven_u8 *p = base + (i0 + k) * (proven_size_t)esz;
                    for (proven_u8 b = 0; b < esz; b++) p[b] = (proven_u8)((x >> (8 * b)) & 0xff);   // little-endian, VLOAD 읽기의 역
                }
                stack[sp++] = vmv_int(0);   // unit
                break;
            }
            case IRW_VLOADM: {   // src, idx, mask, passthrough → vec ; 켜진 lane=메모리, 꺼진 lane=passthrough (merge)
                proven_u8 lanes = (proven_u8)((in->a >> 8) & 0xff), esz = (proven_u8)(in->a & 0xff);
                bool lflt = (in->a & IR_FLT_BIT) != 0;
                if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool. It REWINDS at loop boundaries and at return (docs/runtime-pools.md), so a loop no longer drains it; what is left is a real limit: this many vectors are LIVE AT ONCE (nested calls, or one frame naming more than 32 of them). The native fast path has NO such pool — it keeps a vector in the frame as a VALUE — so at THIS line the two backends still DIVERGE, and that is now the only divergence left here"); return false; }
                if (sp < 4) return false;
                vmv_t pv = stack[--sp], mv = stack[--sp], iv = stack[--sp], src = stack[--sp];
                if (mv.tag != VMV_MASK || iv.tag != VMV_INT || pv.tag != VMV_VEC) { vm_diag(vm->diags, "E-VM-TYPE", "load_masked needs a slice + an int + a mask + a passthrough vector"); return false; }
                if ((proven_u8)mv.box != lanes || vm->vecs[pv.box].n != lanes) { vm_diag(vm->diags, "E-VM-TYPE", "load_masked mask/passthrough lane count != vec lanes"); return false; }
                proven_size_t i0 = (proven_size_t)iv.i;
                const proven_u8 *base; proven_size_t limit;
                if (src.tag == VMV_VARRAY && (proven_u8)src.box == esz) { base = src.p; limit = src.n; }
                else if (src.tag == VMV_SLICE) { base = src.p; limit = src.n / (proven_size_t)esz; }
                else { vm_diag(vm->diags, "E-VM-TYPE", "load_masked needs a matching typed array or byte slice"); return false; }
                vm->vecs[vm->nvec].flt = lflt;
                vm->vecs[vm->nvec].sign = (in->a & IR_SGN_BIT) != 0;
                for (proven_u8 k = 0; k < lanes; k++) {
                    if (!((mv.i >> k) & 1)) { vm->vecs[vm->nvec].l[k] = vm->vecs[pv.box].l[k]; continue; }   // 꺼진 lane: 안 읽음, passthrough
                    if (iv.i < 0 || i0 + k >= limit) { vm_diag(vm->diags, "E-VM-BOUNDS", "load_masked active lane out of bounds (panic)"); return false; }
                    proven_u64 x = 0;
                    const proven_u8 *p = base + (i0 + k) * (proven_size_t)esz;
                    for (proven_i32 b = esz; b-- > 0; ) x = (x << 8) | p[b];
                    vm->vecs[vm->nvec].l[k] = x;
                }
                vm->vecs[vm->nvec].n = lanes;
                vm->vecs[vm->nvec].esz = esz;
                stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                break;
            }
            case IRW_VSTOREM: {   // dst, idx, vec, mask → () ; 켜진 lane 만 쓰고 나머지 보존
                if (sp < 4) return false;
                vmv_t mv = stack[--sp], vv = stack[--sp], iv = stack[--sp], dst = stack[--sp];
                if (vv.tag != VMV_VEC || iv.tag != VMV_INT || mv.tag != VMV_MASK) { vm_diag(vm->diags, "E-VM-TYPE", "store_masked needs a slice + an int + a vector + a mask"); return false; }
                proven_u8 lanes = vm->vecs[vv.box].n, esz = vm->vecs[vv.box].esz;
                if ((proven_u8)mv.box != lanes) { vm_diag(vm->diags, "E-VM-TYPE", "store_masked mask lane count != vec lanes"); return false; }
                proven_size_t i0 = (proven_size_t)iv.i;
                proven_u8 *base; proven_size_t limit;
                if (dst.tag == VMV_VARRAY && (proven_u8)dst.box == esz) { base = (proven_u8 *)(void *)(uintptr_t)dst.p; limit = dst.n; }
                else if (dst.tag == VMV_SLICE) { base = (proven_u8 *)(void *)(uintptr_t)dst.p; limit = dst.n / (proven_size_t)esz; }
                else { vm_diag(vm->diags, "E-VM-TYPE", "store_masked needs a matching typed array or byte slice"); return false; }
                for (proven_u8 k = 0; k < lanes; k++) {
                    if (!((mv.i >> k) & 1)) continue;   // 꺼진 lane: 안 씀(보존)
                    if (iv.i < 0 || i0 + k >= limit) { vm_diag(vm->diags, "E-VM-BOUNDS", "store_masked active lane out of bounds (panic)"); return false; }
                    proven_u64 x = vm->vecs[vv.box].l[k];
                    proven_u8 *p = base + (i0 + k) * (proven_size_t)esz;
                    for (proven_u8 b = 0; b < esz; b++) p[b] = (proven_u8)((x >> (8 * b)) & 0xff);
                }
                stack[sp++] = vmv_int(0);   // unit
                break;
            }
            case IRW_VAVG: {   // ★ D5 target intrinsic — 레인별 라운딩 평균 (a+b+1)>>1 (pavgb/vrhadd)
                if (sp < 2 || vm->nvec >= 32) return false;
                vmv_t bv = stack[--sp], av = stack[--sp];
                if (av.tag != VMV_VEC || bv.tag != VMV_VEC) { vm_diag(vm->diags, "E-VM-TYPE", "avg needs two vectors"); return false; }
                proven_u8 n = vm->vecs[av.box].n, esz = vm->vecs[av.box].esz;
                if (vm->vecs[bv.box].n != n || vm->vecs[bv.box].esz != esz) { vm_diag(vm->diags, "E-VM-TYPE", "avg lane counts/widths differ"); return false; }
                if (vm->vecs[av.box].flt || vm->vecs[bv.box].flt) { vm_diag(vm->diags, "E-VM-TYPE", "avg is an INTEGER intrinsic (rounding average of unsigned lanes)"); return false; }
                proven_u64 emask = esz >= 8 ? ~0ull : ((1ull << (8 * esz)) - 1);
                for (proven_u8 k = 0; k < n; k++) {
                    // ★ **widening** — u8 레인이면 a+b 가 넘친다. u64 로 넓혀 더하고 반올림한 뒤 좁힌다.
                    //   이것이 portable 합성으로 못 하는 이유이고 곧 이 명령이 존재하는 이유다.
                    proven_u64 x = vm->vecs[av.box].l[k] & emask, y = vm->vecs[bv.box].l[k] & emask;
                    vm->vecs[vm->nvec].l[k] = ((x + y + 1u) >> 1) & emask;
                }
                vm->vecs[vm->nvec].n = n;
                vm->vecs[vm->nvec].esz = esz;
                vm->vecs[vm->nvec].flt = false;
                vm->vecs[vm->nvec].sign = vm->vecs[av.box].sign;
                stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                break;
            }
            case IRW_VLOOKUP: {   // ★ 2026-11-25 (RFC-0157 §8-19 · 정본 §6.3.7 (1e)) — out[k] = 첨자[k] < 16 ? 표[첨자[k]] : 0
                if (sp < 2) return false;
                vmv_t xv = stack[--sp], tv = stack[--sp];
                if (tv.tag != VMV_VEC || xv.tag != VMV_VEC || vm->vecs[tv.box].n != 16 || vm->vecs[xv.box].n != 16 ||
                    vm->vecs[tv.box].esz != 1 || vm->vecs[xv.box].esz != 1 || vm->vecs[tv.box].flt || vm->vecs[xv.box].flt) {
                    vm_diag(vm->diags, "E-VM-TYPE", "lane_lookup needs a table and an index that are both `vec 16 u8`"); return false; }
                if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool (docs/runtime-pools.md)"); return false; }
                for (proven_u8 q = 0; q < 16; q++) {
                    const proven_u64 ix = vm->vecs[xv.box].l[q] & 0xffu;
                    vm->vecs[vm->nvec].l[q] = ix < 16 ? (vm->vecs[tv.box].l[ix] & 0xffu) : 0;
                }
                vm->vecs[vm->nvec].n = 16; vm->vecs[vm->nvec].esz = 1; vm->vecs[vm->nvec].flt = false; vm->vecs[vm->nvec].sign = false;
                stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                break;
            }
            case IRW_SELECT: {
                if (sp < 3 || vm->nvec >= 32) return false;
                vmv_t vb = stack[--sp], va = stack[--sp], m = stack[--sp];
                if (m.tag != VMV_MASK || va.tag != VMV_VEC || vb.tag != VMV_VEC) { vm_diag(vm->diags, "E-VM-TYPE", "select needs mask + two vectors"); return false; }
                proven_u8 n = vm->vecs[va.box].n;
                if (vm->vecs[vb.box].n != n || (proven_u8)m.box != n) { vm_diag(vm->diags, "E-VM-TYPE", "select lane counts differ"); return false; }
                for (proven_u8 k = 0; k < n; k++)
                    vm->vecs[vm->nvec].l[k] = ((m.i >> k) & 1) ? vm->vecs[va.box].l[k] : vm->vecs[vb.box].l[k];
                vm->vecs[vm->nvec].n = n;
                vm->vecs[vm->nvec].esz = vm->vecs[va.box].esz;
                vm->vecs[vm->nvec].flt = vm->vecs[va.box].flt;
                vm->vecs[vm->nvec].sign = vm->vecs[va.box].sign;
                stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                break;
            }
            case IRW_VREVERSE: case IRW_VROTATE: case IRW_VSHUFFLE: {   // vec → vec (레인 재배열, 새 vec 복사)
                if (sp == 0 || vm->nvec >= 32) return false;
                vmv_t v = stack[--sp];
                if (v.tag != VMV_VEC) { vm_diag(vm->diags, "E-VM-TYPE", "reverse/rotate/shuffle needs a vector"); return false; }
                proven_u8 n = vm->vecs[v.box].n;
                if (in->w == IRW_VSHUFFLE) {
                    proven_u8 cnt = (proven_u8)((in->a >> 32) & 0xf);
                    if (cnt != n) { vm_diag(vm->diags, "E-VM-TYPE", "shuffle index count != lane count"); return false; }
                }
                for (proven_u8 k = 0; k < n; k++) {
                    proven_u8 src;
                    if (in->w == IRW_VREVERSE) src = (proven_u8)(n - 1 - k);
                    else if (in->w == IRW_VROTATE) src = (proven_u8)(((proven_u64)k + (proven_u64)in->a) % n);
                    else { src = (proven_u8)((in->a >> (4 * k)) & 0xf);
                           if (src >= n) { vm_diag(vm->diags, "E-VM-BOUNDS", "shuffle lane index out of range"); return false; } }
                    vm->vecs[vm->nvec].l[k] = vm->vecs[v.box].l[src];
                }
                vm->vecs[vm->nvec].n = n;
                vm->vecs[vm->nvec].esz = vm->vecs[v.box].esz;
                vm->vecs[vm->nvec].flt = vm->vecs[v.box].flt;
                vm->vecs[vm->nvec].sign = vm->vecs[v.box].sign;
                stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                break;
            }
            case IRW_RADD: case IRW_RMUL: case IRW_RMIN: case IRW_RMAX: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag != VMV_VEC) { vm_diag(vm->diags, "E-VM-TYPE", "reduce needs a vector"); return false; }
                proven_u8 vn = vm->vecs[v.box].n, vesz = vm->vecs[v.box].esz;
                if (vm->vecs[v.box].flt) {   // horizontal reduction over float lanes
                    double acc = in->w == IRW_RMUL ? 1.0 : 0.0;
                    for (proven_u8 k = 0; k < vn; k++) {
                        double x = ir_bits_to_f(vm->vecs[v.box].l[k], vesz);
                        if (k == 0 && (in->w == IRW_RMIN || in->w == IRW_RMAX)) { acc = x; continue; }
                        if (in->w == IRW_RADD) acc += x;
                        else if (in->w == IRW_RMUL) acc *= x;
                        else if (in->w == IRW_RMIN) acc = x < acc ? x : acc;
                        else acc = x > acc ? x : acc;
                    }
                    stack[sp++] = vmv_flt(acc);
                    break;
                }
                if (vm->vecs[v.box].sign) {
                    // ★★★ **부호형 레인은 부호로 접는다** — 레인은 폭 안에서 두 보수로 저장되므로
                    //   누산 전에 **부호확장**해야 한다. 안 하면 -3 이 65533 으로 더해진다(사용자 결정).
                    proven_i64 sacc = (in->w == IRW_RMUL) ? 1 : 0; bool first = true;
                    for (proven_u8 k = 0; k < vn; k++) {
                        proven_i64 x = ity_wrap((proven_i64)vm->vecs[v.box].l[k], (proven_u8)(vesz * 8), true);
                        if (in->w == IRW_RMIN || in->w == IRW_RMAX) {
                            if (first) { sacc = x; first = false; }
                            else if (in->w == IRW_RMIN) sacc = x < sacc ? x : sacc;
                            else sacc = x > sacc ? x : sacc;
                            continue;
                        }
                        bool ov = in->w == IRW_RADD ? __builtin_add_overflow(sacc, x, &sacc) : __builtin_mul_overflow(sacc, x, &sacc);
                        // ★ 결과의 타입은 레인의 타입이다(정본 §6.3.7 (2)) — 그 폭에 안 들어가면 셈처럼 멈춘다(§6.3.4 (3))
                        unsigned bw = (unsigned)vesz * 8u;
                        if (!ov && bw < 64) { proven_i64 lo = -((proven_i64)1 << (bw - 1)), hi = ((proven_i64)1 << (bw - 1)) - 1; ov = sacc < lo || sacc > hi; }
                        if (ov) { vm_diag(vm->diags, "E-VM-OVERFLOW", "integer overflow at the declared width: the lanes' sum or product does not fit the lane type"); return false; }
                    }
                    stack[sp++] = vmv_int(sacc);
                    break;
                }
                proven_u64 acc = (in->w == IRW_RMUL) ? 1
                               : (in->w == IRW_RMIN) ? ~0ull
                               : (in->w == IRW_RMAX) ? 0 : 0;
                for (proven_u8 k = 0; k < vn; k++) {
                    proven_u64 x = vm->vecs[v.box].l[k];
                    bool ov = false;
                    if (in->w == IRW_RADD) ov = __builtin_add_overflow(acc, x, &acc);
                    else if (in->w == IRW_RMUL) ov = __builtin_mul_overflow(acc, x, &acc);
                    else if (in->w == IRW_RMIN) acc = x < acc ? x : acc;
                    else acc = x > acc ? x : acc;
                    unsigned bw = (unsigned)vesz * 8u;   // ★ 레인의 폭에서 셈한다(정본 §6.3.7 (2) · §6.3.4 (3))
                    if (!ov && bw < 64 && (in->w == IRW_RADD || in->w == IRW_RMUL) && (acc >> bw)) ov = true;
                    if (ov) { vm_diag(vm->diags, "E-VM-OVERFLOW", "integer overflow at the declared width: the lanes' sum or product does not fit the lane type"); return false; }
                }
                stack[sp++] = vmv_int((proven_i64)acc);
                break;
            }
            case IRW_MANY: case IRW_MALL: {
                if (sp == 0) return false;
                vmv_t m = stack[--sp];
                if (m.tag != VMV_MASK) { vm_diag(vm->diags, "E-VM-TYPE", "any/all needs a mask"); return false; }
                proven_u64 lanemask = (m.box >= 64) ? ~0ull : ((1ull << m.box) - 1);
                proven_u64 bits = (proven_u64)m.i & lanemask;
                stack[sp++] = vmv_int(in->w == IRW_MANY ? bits != 0 : bits == lanemask);
                break;
            }
            case IRW_ISSOME: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag != VMV_SOME && v.tag != VMV_NONE) { vm_diag(vm->diags, "E-VM-TYPE", "is_some needs an option"); return false; }
                stack[sp++] = vmv_int(v.tag == VMV_SOME);
                break;
            }
            case IRW_SOMEVAL: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag == VMV_NONE) { vm_diag(vm->diags, "E-VM-NONE", "some_value of none (panic)"); return false; }
                if (v.tag != VMV_SOME) { vm_diag(vm->diags, "E-VM-TYPE", "some_value needs an option"); return false; }
                stack[sp++] = vm->boxes[v.box];
                break;
            }
            case IRW_ISOK: case IRW_ISERR: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag != VMV_OK && v.tag != VMV_ERR) {
                    vm_diag(vm->diags, "E-VM-TYPE", "is_ok/is_error needs a result"); return false;
                }
                stack[sp++] = vmv_int(in->w == IRW_ISOK ? (v.tag == VMV_OK) : (v.tag == VMV_ERR));
                break;
            }
            case IRW_OKVAL: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag == VMV_ERR) { vm_diag(vm->diags, "E-VM-ERR", "ok_value of an error (panic)"); return false; }
                if (v.tag != VMV_OK) { vm_diag(vm->diags, "E-VM-TYPE", "ok_value needs a result"); return false; }
                stack[sp++] = vm->boxes[v.box];
                break;
            }
            case IRW_ERRVAL: {
                if (sp == 0) return false;
                vmv_t v = stack[--sp];
                if (v.tag == VMV_OK) { vm_diag(vm->diags, "E-VM-ERR", "error_value of an ok (panic)"); return false; }
                if (v.tag != VMV_ERR) { vm_diag(vm->diags, "E-VM-TYPE", "error_value needs a result"); return false; }
                stack[sp++] = vmv_int(v.i);           // 오류 이름 인덱스
                break;
            }
            case IRW_MAKE: {
                const low_ir_make_t *mk = &vm->ir->makes[in->a];
                if (sp < mk->nfields) return false;
                vm_win *w_ = (a->d->nwin && vm_mk_is_value(vm, (proven_size_t)in->a)) ? &a->win : NULL;   // ★ RFC-0132 P4e — 틀 창 먼저
                if (!(w_ && w_->n < w_->cap) && vm->nrecs >= VM_MAXREC) {
                    // ★★★ **VM 은 구조체를 박스에 넣는다. 그리고 풀은 유한하다.**
                    //   이것은 **VM 의 한계**이지 프로그램의 결함이 아니다 — 그리고 그렇게 말한다.
                    //   ★ 타입 하강된 네이티브 경로는 **박스를 아예 안 쓴다**: 구조체가 값이다.
                    //     그래서 같은 프로그램이 네이티브에서는 **끝까지 돈다.**
                    //     오진하지 않는 것이 중요하다(교훈 5): 프로그램은 멀쩡하다.
                    vm_diag(vm->diags, "E-VM-RECPOOL",
                            "the VM's record pool is exhausted. Structs are VALUES, but this "
                            "interpreter boxes them in a fixed pool and a long loop that MAKES "
                            "structs runs it dry. This is a limit OF THE VM, not a defect in your "
                            "program — the native build lowers structs to plain slots and does not "
                            "box them at all (DECISION-0018)");
                    return false;
                }
                vmrec_t *r = NULL; vmv_t hv_;
                (void)vm_rec_new(vm, w_, &r, &hv_);   // 위에서 자리를 확인했다
                r->make_idx = (proven_size_t)in->a;
                if (!vm_rec_room(r, mk->nfields)) { vm_diag(vm->diags, "E-VM-OOM", "out of memory for a record's fields"); return false; }
                r->nfields = mk->nfields;
                for (proven_size_t i = 0; i < mk->nfields; i++) VM_F(*r, mk->nfields - 1 - i) = stack[--sp];
                // ★ X-0083 — 안에 든 **값 구조체**는 베낀다(구조체는 값이다 — 전엔 같은 안쪽 레코드를 두 바깥이 나눠 가졌다)
                for (proven_size_t q = 0; q < mk->nfields; q++) if (!vm_rec_clone_w(vm, &VM_F(*r, q), 1, w_)) return false;
                // ★ T2b-3b — 배열 칸은 받은 값의 **바이트를 이 레코드의 것으로 베낀다**(값 복사). 칸은 그 바이트를 보는 슬라이스다.
                if (!vm_rec_arrays(vm, r)) return false;
                stack[sp++] = hv_;
                break;
            }
            case IRW_CALL: {
                const low_ir_def_t *callee = &vm->ir->defs[IR_CALL_IDX(in->a)];
                const bool try_ = (in->a & IR_CALL_TRY) != 0;   // ★ O7 — `try send`(low_ir.h IR_CALL_TRY)
                vmv_t cargs[VM_LOCALS], rv = vmv_int(0);
                if (sp < callee->nparams) return false;
                for (proven_size_t i = 0; i < callee->nparams; i++) cargs[callee->nparams - 1 - i] = stack[--sp];
                // ★ 비워 둔 액터(0)에 보낸 메시지는 멈춘다(소유자 2026-10-15 «액터도 비어있는 경우를 위해 0» · 정본 §10.2 (1d)).
                //   정수 0 만 본다 — 차등 스윕은 핸들러를 합성 구조체로 직접 부른다.
                if (callee->is_actor && callee->nparams > 0 && cargs[0].tag == VMV_INT && cargs[0].i == 0) {
                    vm_diag(vm->diags, "E-VM-HANDLE-ZERO", "`send` on actor handle 0 — this actor was never spawned (0 is the handle that points at nothing; assign `spawn actor <name>` to it first)");
                    return false;
                }
                // ★ RFC-0055 D3: 파라미터 범위는 **계약**이다. 호출 지점에서 증명되지
                //   않았으면 여기서 검사한다. 증명됐으면(PROVEN) 검사가 사라진다 —
                //   계약이 공짜가 되는 지점.
                if (!(in->a & IR_POL_PROVEN))
                    for (proven_size_t i = 0; i < callee->nparams && i < LOW_MAX_PARAMS; i++) {
                        if (!callee->prng[i].has_rng) continue;
                        if (cargs[i].tag != VMV_INT ||
                            cargs[i].i < callee->prng[i].rlo || cargs[i].i > callee->prng[i].rhi) {
                            vm_diag(vm->diags, "E-VM-CONTRACT",
                                    "argument is outside the parameter's declared range");
                            return false;
                        }
                    }
                // ★★★ **단순 호출(actor 아님)은 드라이버로** — 깊이가 힙 스택에 쌓인다 (RFC-0073 P1b).
                //   actor 호출만 mbox·재시작 슈퍼비전이 붙으니 아래 재귀 경로에 남긴다. 그 밖은 전부
                //   여기서 CALL 을 신호하고, 드라이버가 프레임을 push 한다(C 재귀 없음 → 깊이가 자란다).
                //   ☞ 스칼라 반환 시 풀 회수를 드라이버가 하도록 워터마크를 이 프레임에 저장한다.
                if (!callee->is_actor && !try_) {
                    a->rec_wm = vm->nrecs; a->bs_wm = vm->nbset; a->sk_wm = vm->nstk; a->bx_wm = vm->nbox; a->refw_wm = vm->refw;
                    a->pc = pc; a->sp = sp;   // 호출 명령에 멈춘다(드라이버가 반환값 얹고 pc+1)
                    *out_callee = callee;
                    for (proven_size_t i = 0; i < callee->nparams; i++) out_cargs[i] = cargs[i];
                    *outcome = VMOUT_CALL;
                    return true;
                }
                // ★★★ **레코드 풀을 회수한다** (2026-07-14).
                //   구조체는 **값**인데 VM 은 그것을 **64칸짜리 고정 풀의 박스**로 만들고
                //   **한 번도 반납하지 않았다.** ⇒ **루프 안에서 구조체를 만들면 65번째에
                //   죽는다.** 즉 그 프로그램은 **이 언어로 쓸 수가 없었다.**
                //   (타입 하강이 그것을 드러냈다: 하강된 네이티브는 300만 번을 그냥 돌았다.)
                //
                //   ★ 호출이 **스칼라를 돌려주면** 그 프레임이 만든 레코드는 **아무도 못 본다**
                //     — 값으로만 나갔으니까. 그러면 반납해도 된다. 레코드/컨테이너를
                //     돌려주면 **안 건드린다**(보수적: 과대근사는 안전하다).
                // ★★★ 2026-11-11 (W-20261111-0940 O7 · 정본 §10.5 (1b)) — 그 액터를 **다른 흐름이 쥐고 멈춰 있으면**(vm_actor_busy) 기다리는
                //   `send` 는 그 메시지가 끝날 때까지 이 그린스레드를 멈춰 둔다(state 7 · 풀리면 vm_actor_wake 가 깨운다) · `try send` 는
                //   기다리지 않고 `actor_busy` 를 값으로 낸다. 들어간 뒤에는 이 흐름이 그 액터를 쥔다(mb_sync · mb_syncg) — 그동안 다른 흐름의
                //   `send` 가 기다린다. 쥔 것이 이 사슬이면(재진입) 기다리지 않는다.
                const proven_i32 sbx_ = (callee->is_actor && callee->nparams > 0 && cargs[0].tag == VMV_REC &&
                                         (proven_size_t)cargs[0].box < VM_MAXREC) ? cargs[0].box : -1;
                if (try_ && sbx_ >= 0 && vm_actor_busy(vm, sbx_)) {
                    if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                    stack[sp++] = (vmv_t){ .tag = VMV_ERR, .i = IR_CALL_TRY_ERR(in->a) };
                    break;
                }
                while (sbx_ >= 0 && vm_actor_busy(vm, sbx_)) {
                    const proven_size_t gi_ = vm->cur_gthr;
                    vm->gthr[gi_].state = 7; vm->gthr[gi_].blk_box = sbx_;
                    swapcontext(&vm->gthr[gi_].ctx, &vm->sched_ctx);   // 풀리면 여기서 이어진다(다시 묻는다 — 그사이 다른 흐름이 쥐었을 수 있다)
                }
                const proven_u32 sy0_ = sbx_ >= 0 ? vm->mb_syncg[sbx_] : 0;
                if (sbx_ >= 0) { vm->mb_sync[sbx_]++; vm->mb_syncg[sbx_] = vm->in_gsched ? (proven_u32)vm->cur_gthr + 1 : 0; }
                proven_size_t rec_wm = vm->nrecs, bs_wm = vm->nbset, sk_wm = vm->nstk,
                              bx_wm = vm->nbox;
                const proven_u64 refw_wm = vm->refw;
                // ★★★ **bounded mailbox** (RFC-0009 AC3) — actor 핸들러 호출은 이 인스턴스로 온
                //   메시지 하나다. `mailbox bounded N` 이면 이 인스턴스에 **동시에 몰린**(재진입)
                //   메시지가 N 을 넘을 수 없다 — 순차 모델에서 메일박스가 차는 유일한 길이 재진입이다.
                //   (async 큐는 별개의 미래 작업 — 동시 배달이 온다. 여기선 순차 in-flight 만 바운드.)
                proven_i32 mbox_ridx = -1;
                if (callee->is_actor && cargs[0].tag == VMV_REC
                    && (proven_size_t)cargs[0].box < VM_MAXREC) {
                    proven_size_t sidx = callee->param_sidx[0];
                    if (sidx < vm->ir->nstructs && vm->ir->structs[sidx].mailbox_kind == 1) {
                        mbox_ridx = cargs[0].box;
                        if ((proven_i64)(++vm->mbox_depth[mbox_ridx]) > vm->ir->structs[sidx].mailbox_cap) {
                            vm->mbox_depth[mbox_ridx]--;
                            vm_diag(vm->diags, "E-VM-MAILBOX-FULL",
                                    "the actor's bounded mailbox is full — too many messages are in "
                                    "flight to this instance at once (a re-entrant send exceeded "
                                    "`mailbox bounded N`)");
                            return false;
                        }
                    }
                }
                bool ok_call = vm_actor_exec(vm, callee, cargs, &rv, depth + 1);   // 패닉하면 정책대로 다시 세운다
                if (mbox_ridx >= 0) vm->mbox_depth[mbox_ridx]--;   // 반환 — in-flight 하나 빠짐
                if (sbx_ >= 0) {   // ★ O7 — 이 흐름이 그 액터를 놓는다(겹이 다 빠지면 기다리는 흐름을 깨운다)
                    if (--vm->mb_sync[sbx_] == 0) { vm->mb_syncg[sbx_] = 0; vm_actor_wake(vm, sbx_); } else vm->mb_syncg[sbx_] = sy0_;
                }
                if (!ok_call) return false;
                if (!vm_fw_take(vm, a->d->nwin ? &a->win : NULL, &rv)) return false;   // ★ RFC-0132 P4e
                if ((rv.tag == VMV_INT || rv.tag == VMV_FLT) && vm->refw == refw_wm) {
                    vm_rec_rewind(vm, rec_wm); vm->nbset = bs_wm; vm->nstk = sk_wm; vm->nbox = bx_wm;
                }
                if (sp >= VM_STACK) { vm_diag(vm->diags, "E-VM-STACK", "operand stack overflow"); return false; }
                if (try_) {   // ★ O7 — `try send` 의 답은 ok 로 싼다
                    if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL", "the VM's box pool is exhausted (docs/runtime-pools.md)"); return false; }
                    if (!vm_promote(vm, &rv)) return false;
                    vm->boxes[vm->nbox] = rv;
                    rv = (vmv_t){ .tag = VMV_OK, .box = (proven_i32)vm->nbox++ };
                }
                stack[sp++] = rv;
                break;
            }
            default: {   // binary int words
                if (sp < 2) return false;
                vmv_t bv = stack[--sp], av = stack[--sp];
                if (av.tag == VMV_FLT && bv.tag == VMV_FLT) {   // float core (IEEE; div0 → inf)
                    double x = vmv_f(av), y = vmv_f(bv);
                    // D9: **f32 는 f32 정밀도로 계산한다** — 중간 결과를 double 에 남기지 않는다.
                    // (C 의 FLT_EVAL_METHOD 초과 정밀도 license 를 명시적으로 거부.)
                    bool f32 = (in->a & IR_TY_KNOWN) && (in->a & IR_TY_FLT) && (in->a & 0xff) == 32;
                    #define FRES(e) stack[sp++] = vmv_flt(f32 ? (double)(float)(e) : (e))
                    switch (in->w) {
                        case IRW_ADD: FRES(x + y); break;
                        case IRW_SUB: FRES(x - y); break;
                        case IRW_MUL: FRES(x * y); break;
                        case IRW_DIV: FRES(x / y); break;
                        case IRW_EQ:  stack[sp++] = vmv_int(x == y); break;
                        case IRW_NE:  stack[sp++] = vmv_int(x != y); break;
                        case IRW_LT:  stack[sp++] = vmv_int(x < y); break;
                        case IRW_LE:  stack[sp++] = vmv_int(x <= y); break;
                        case IRW_GT:  stack[sp++] = vmv_int(x > y); break;
                        case IRW_GE:  stack[sp++] = vmv_int(x >= y); break;
                        default: vm_diag(vm->diags, "E-VM-TYPE", "unsupported float operation"); return false;
                    }
                    #undef FRES
                    break;
                }
                if (av.tag == VMV_VEC && bv.tag == VMV_VEC) {   // RFC-0040: arith/compare lift
                    const proven_u8 n = vm->vecs[av.box].n, esz = vm->vecs[av.box].esz;
                    if (vm->vecs[bv.box].n != n) { vm_diag(vm->diags, "E-VM-TYPE", "vector lane counts differ"); return false; }
                    proven_u64 emask = esz >= 8 ? ~0ull : ((1ull << (8 * esz)) - 1);
                    if (vm->vecs[av.box].flt || vm->vecs[bv.box].flt) {   // float lanes
                        if (vm->vecs[av.box].flt != vm->vecs[bv.box].flt) { vm_diag(vm->diags, "E-VM-TYPE", "vector lane kinds differ"); return false; }
                        bool arith = in->w == IRW_ADD || in->w == IRW_SUB || in->w == IRW_MUL || in->w == IRW_DIV;
                        if (arith && vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool. It REWINDS at loop boundaries and at return (docs/runtime-pools.md), so a loop no longer drains it; what is left is a real limit: this many vectors are LIVE AT ONCE (nested calls, or one frame naming more than 32 of them). The native fast path has NO such pool — it keeps a vector in the frame as a VALUE — so at THIS line the two backends still DIVERGE, and that is now the only divergence left here"); return false; }
                        proven_u64 bits = 0;
                        for (proven_u8 k = 0; k < n; k++) {
                            double x = ir_bits_to_f(vm->vecs[av.box].l[k], esz);
                            double y = ir_bits_to_f(vm->vecs[bv.box].l[k], esz);
                            if (arith) {
                                double r2 = in->w == IRW_ADD ? x + y : in->w == IRW_SUB ? x - y
                                          : in->w == IRW_MUL ? x * y : x / y;
                                vm->vecs[vm->nvec].l[k] = ir_f_to_bits(r2, esz);
                            } else {
                                bool t2 = in->w == IRW_EQ ? x == y : in->w == IRW_NE ? x != y :
                                          in->w == IRW_LT ? x < y : in->w == IRW_LE ? x <= y :
                                          in->w == IRW_GT ? x > y : in->w == IRW_GE ? x >= y : false;
                                if (in->w != IRW_EQ && in->w != IRW_NE && in->w != IRW_LT && in->w != IRW_LE &&
                                    in->w != IRW_GT && in->w != IRW_GE) {
                                    vm_diag(vm->diags, "E-VM-TYPE", "unsupported float vector operation"); return false;
                                }
                                if (t2) bits |= 1ull << k;
                            }
                        }
                        if (arith) {
                            vm->vecs[vm->nvec].n = n;
                            vm->vecs[vm->nvec].esz = esz;
                            vm->vecs[vm->nvec].flt = true;
                            vm->vecs[vm->nvec].sign = false;
                            stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                        } else {
                            stack[sp++] = (vmv_t){ .tag = VMV_MASK, .i = (proven_i64)bits, .box = n };
                        }
                        break;
                    }
                    if (in->w == IRW_ADD || in->w == IRW_SUB || in->w == IRW_MUL) {
                        if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool. It REWINDS at loop boundaries and at return (docs/runtime-pools.md), so a loop no longer drains it; what is left is a real limit: this many vectors are LIVE AT ONCE (nested calls, or one frame naming more than 32 of them). The native fast path has NO such pool — it keeps a vector in the frame as a VALUE — so at THIS line the two backends still DIVERGE, and that is now the only divergence left here"); return false; }
                        // ★ 2026-11-14 (BTS simd_ops) — `sat_add` · `sat_sub` · `sat_mul` 은 레인마다 끝값에서 멈춘다. 전엔 정책을 보지 않아
                        //   감았다(`sat_sub <vec i8 -128> <1>` 이 127). 부호 있는 레인은 부호로 잰다. 그 밖(`add` · `wrap_*`)은 감는다(§6.2.11 (3a)).
                        const bool vsat_ = (in->a & IR_POL_SAT) != 0, vsg_ = vm->vecs[av.box].sign;
                        for (proven_u8 k = 0; k < n; k++) {
                            proven_u64 x = vm->vecs[av.box].l[k], y = vm->vecs[bv.box].l[k];
                            proven_u64 r2 = in->w == IRW_ADD ? x + y : in->w == IRW_SUB ? x - y : x * y;
                            if (vsat_) r2 = vm_vsat1(in->w == IRW_ADD ? 0 : in->w == IRW_SUB ? 1 : 2, x, y, esz, vsg_);
                            vm->vecs[vm->nvec].l[k] = r2 & emask;
                        }
                        vm->vecs[vm->nvec].n = n;
                        vm->vecs[vm->nvec].esz = esz;
                        vm->vecs[vm->nvec].flt = false;
                        vm->vecs[vm->nvec].sign = vm->vecs[av.box].sign;   // ★ 두 보수라 값은 같다 — 태그만 물려받는다
                        stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                        break;
                    }
                    if (in->w == IRW_DIV || in->w == IRW_MOD) {
                        // ★★ **정수 레인의 `div` · `mod` 는 레인마다 그 낱말이다**(소유자 결정 2026-11-02 · W-20261102-0024 ⓐ ·
                        //   RFC-0040 D2 «산술 lift» · D8 «벡터의 넘침은 감는다»): 0 인 레인은 스칼라처럼 멈추고(`E-VM-DIV0`),
                        //   넘침은 감는다 — 부호 있는 레인의 MIN / -1 은 MIN, MIN mod -1 은 0. `div` 의 몫은 0 쪽으로 자르고,
                        //   `mod` 는 나누는 수의 부호를 따른다(스칼라 `mod` 와 같다 · RFC-0052 D7).
                        //   전에는 이 갈래가 없어 «unsupported vector operation» 으로 멈췄고, 태그 경로의 네이티브는 셈했다.
                        if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool (docs/runtime-pools.md)"); return false; }
                        const bool dsg = vm->vecs[av.box].sign;
                        for (proven_u8 k = 0; k < n; k++) {
                            proven_u64 x = vm->vecs[av.box].l[k] & emask, y = vm->vecs[bv.box].l[k] & emask;
                            if (!y) { vm_diag(vm->diags, "E-VM-DIV0", in->w == IRW_DIV ? "divide by zero" : "modulo by zero"); return false; }
                            proven_u64 r2;
                            if (dsg) {
                                proven_i64 sx = ity_wrap((proven_i64)x, (proven_u8)(esz * 8), true);
                                proven_i64 sy = ity_wrap((proven_i64)y, (proven_u8)(esz * 8), true);
                                if (sy == -1) r2 = in->w == IRW_DIV ? (proven_u64)0 - (proven_u64)sx : 0;   // 감는다(MIN / -1 = MIN)
                                else if (in->w == IRW_DIV) r2 = (proven_u64)(sx / sy);
                                else { proven_i64 m = sx % sy; if (m && ((m < 0) != (sy < 0))) m += sy; r2 = (proven_u64)m; }
                            } else r2 = in->w == IRW_DIV ? x / y : x % y;
                            vm->vecs[vm->nvec].l[k] = r2 & emask;
                        }
                        vm->vecs[vm->nvec].n = n;
                        vm->vecs[vm->nvec].esz = esz;
                        vm->vecs[vm->nvec].flt = false;
                        vm->vecs[vm->nvec].sign = dsg;
                        stack[sp++] = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
                        break;
                    }
                    if (in->w == IRW_EQ || in->w == IRW_NE || in->w == IRW_LT ||
                        in->w == IRW_LE || in->w == IRW_GT || in->w == IRW_GE) {
                        proven_u64 bits = 0;
                        // ★★★ **부호형 레인은 부호로 비교한다** — 레인은 두 보수라 무부호로 비교하면
                        //   -1 이 가장 큰 수가 된다(사용자 결정 2026-07-23). 부호확장 후 비교.
                        bool csg = vm->vecs[av.box].sign;
                        for (proven_u8 k = 0; k < n; k++) {
                            proven_u64 x = vm->vecs[av.box].l[k], y = vm->vecs[bv.box].l[k];
                            bool t2;
                            if (csg) {
                                proven_i64 sx = ity_wrap((proven_i64)x, (proven_u8)(esz * 8), true);
                                proven_i64 sy = ity_wrap((proven_i64)y, (proven_u8)(esz * 8), true);
                                t2 = in->w == IRW_EQ ? sx == sy : in->w == IRW_NE ? sx != sy :
                                     in->w == IRW_LT ? sx < sy : in->w == IRW_LE ? sx <= sy :
                                     in->w == IRW_GT ? sx > sy : sx >= sy;
                            } else {
                                t2 = in->w == IRW_EQ ? x == y : in->w == IRW_NE ? x != y :
                                     in->w == IRW_LT ? x < y : in->w == IRW_LE ? x <= y :
                                     in->w == IRW_GT ? x > y : x >= y;
                            }
                            if (t2) bits |= 1ull << k;
                        }
                        stack[sp++] = (vmv_t){ .tag = VMV_MASK, .i = (proven_i64)bits, .box = n };
                        break;
                    }
                    vm_diag(vm->diags, "E-VM-TYPE", "unsupported vector operation");
                    return false;
                }
                if ((in->w == IRW_AND || in->w == IRW_OR) && av.tag == VMV_MASK && bv.tag == VMV_MASK) {
                    if (av.box != bv.box) { vm_diag(vm->diags, "E-VM-TYPE", "mask lane counts differ"); return false; }
                    proven_u64 bits = in->w == IRW_AND ? ((proven_u64)av.i & (proven_u64)bv.i)
                                                       : ((proven_u64)av.i | (proven_u64)bv.i);
                    stack[sp++] = (vmv_t){ .tag = VMV_MASK, .i = (proven_i64)bits, .box = av.box };
                    break;
                }
                if (in->w == IRW_ADD && av.tag == VMV_BITSET && bv.tag == VMV_INT) {
                    // set-insertion `add` (RFC-0010 §6.7.1 — same name, dispatched by args)
                    // ★ 범위는 **선언 폭**(로워링이 구운 것)까지. 못 구웠으면(플래그 없음) 64 로 후퇴.
                    proven_i64 bw = (in->a & 0x800000) ? (in->a & 0x7f) : 64;
                    if (bv.i < 0 || bv.i >= bw) { vm_diag(vm->diags, "E-VM-BOUNDS", "bitset element out of range"); return false; }
                    vm->bsets[av.box] |= (proven_u64)1 << bv.i;
                    stack[sp++] = vmv_int(0);   // unit
                    break;
                }
                if (av.tag != VMV_INT || bv.tag != VMV_INT) { vm_diag(vm->diags, "E-VM-TYPE", "arithmetic/compare needs ints"); return false; }
                proven_i64 va = av.i, vb = bv.i, r = 0;
                // RFC-0052 S2/D5: div·mod·순서 비교는 **선언된 부호**를 따른다.
                // 로워링이 IR_TY_KNOWN 을 실어 주지 못한 자리는 종전(부호 있음)으로 후퇴한다.
                bool ty_known  = (in->a & IR_TY_KNOWN) != 0;
                bool ty_signed = !ty_known || (in->a & IR_TY_SIGNED) != 0;
                proven_u8 ty_bits = (proven_u8)(in->a & 0xff);
                proven_i64 pol = in->a & IR_POL_MASK;
                // ── S3: 폭 충실 산술. 기본은 **트랩**, wrap_*/sat_* 가 정책을 이름으로 고른다. ──
                if ((in->w == IRW_ADD || in->w == IRW_SUB || in->w == IRW_MUL) && ty_known && ty_bits) {
                    bool ovf; proven_i64 e = 0;
                    if (!ty_signed && ty_bits >= 64) {          // u64 — 무부호 캐리로 판정
                        proven_u64 ua = (proven_u64)va, ub = (proven_u64)vb, ur = 0;
                        ovf = in->w == IRW_ADD ? __builtin_add_overflow(ua, ub, &ur)
                            : in->w == IRW_SUB ? __builtin_sub_overflow(ua, ub, &ur)
                            :                    __builtin_mul_overflow(ua, ub, &ur);
                        e = (proven_i64)ur;
                    } else {
                        ovf = in->w == IRW_ADD ? __builtin_add_overflow(va, vb, &e)
                            : in->w == IRW_SUB ? __builtin_sub_overflow(va, vb, &e)
                            :                    __builtin_mul_overflow(va, vb, &e);
                        if (!ovf && !ity_fits(e, ty_bits, ty_signed)) ovf = true;   // 선언 폭 초과
                    }
                    if (in->a & IR_POL_CHK) {   // chk_*: 오버플로를 **값으로** 돌려준다(none)
                        if (ovf) { stack[sp++] = (vmv_t){ .tag = VMV_NONE }; break; }
                        if (vm->nbox >= VM_MAXBOX) { vm_diag(vm->diags, "E-VM-BOXPOOL",
                        "the VM's box pool is exhausted. `some(v)` / `ok(v)` wrap a value, and this "
                        "interpreter puts each one in a fixed pool. This is a limit OF THE VM, not "
                        "a defect in your program — the native build lowers option/result to a "
                        "(tag, value) PAIR in registers and boxes nothing"); return false; }
                        vm->boxes[vm->nbox] = vmv_int(e);
                        stack[sp++] = (vmv_t){ .tag = VMV_SOME, .box = (proven_i32)vm->nbox++ };
                        break;
                    }
                    if (!ovf) { stack[sp++] = vmv_int(e); break; }
                    if (pol & IR_POL_WRAP) { stack[sp++] = vmv_int(ity_wrap(e, ty_bits, ty_signed)); break; }
                    if (pol & IR_POL_SAT) {
                        proven_i64 sat;
                        if (in->w == IRW_MUL) {
                            bool pos = ty_signed ? ((va < 0) == (vb < 0)) : true;
                            sat = pos ? ity_hi(ty_bits, ty_signed) : ity_lo(ty_bits, ty_signed);
                        } else if (in->w == IRW_ADD) {
                            sat = (!ty_signed || va > 0) ? ity_hi(ty_bits, ty_signed) : ity_lo(ty_bits, ty_signed);
                        } else {
                            sat = (!ty_signed || va < vb) ? ity_lo(ty_bits, ty_signed) : ity_hi(ty_bits, ty_signed);
                        }
                        if (!ty_signed && ty_bits >= 64) sat = (in->w == IRW_SUB) ? 0 : (proven_i64)~0ull;
                        stack[sp++] = vmv_int(sat);
                        break;
                    }
                    if (in->a & IR_POL_PROVEN) {   // RFC-0053 §7: 분석이 "제거 가능"이라 했는데 넘쳤다
                        vm_diag(vm->diags, "E-VM-ANALYSIS",
                                "interval analysis claimed this cannot overflow, but it did — the ANALYSIS is unsound");
                        return false;
                    }
                    vm_diag(vm->diags, "E-VM-OVERFLOW",
                            "integer overflow at the declared width (use wrap_*/sat_*, or prove the range)");
                    return false;
                }
                // 폭 미상(리터럴·추적 불가) — 종전대로 64비트 랩(회귀 없음)
                switch (in->w) {
                    case IRW_ADD: r = (proven_i64)((proven_u64)va + (proven_u64)vb); break;
                    case IRW_SUB: r = (proven_i64)((proven_u64)va - (proven_u64)vb); break;
                    case IRW_MUL: r = (proven_i64)((proven_u64)va * (proven_u64)vb); break;
                    case IRW_DIV:
                        if (!vb) {
                            vm_diag(vm->diags, (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-DIV0",
                                    (in->a & IR_POL_PROVEN)
                                      ? "interval analysis claimed the divisor cannot be zero, but it was"
                                      : "divide by zero");
                            return false;
                        }
                        if (ty_signed) {
                            // ★★★ **몫이 선언 폭에 안 맞으면 트랩**(MIN/-1 = +2^(N-1), i8/i16/i32 도 · D5-(ii) ·
                            //   사용자 결정 2026-07-23). 전엔 INT64_MIN 만 봐 i32 의 -2^31/-1=+2^31 을 놓쳤다
                            //   (i64 로는 안 넘쳐 통과). add/sub/mul 은 이미 폭에서 트랩하는데 div 만 빠졌다.
                            proven_i64 wmin = (ty_known && ty_bits && ty_bits < 64) ? ity_lo(ty_bits, true) : INT64_MIN;
                            if (va == wmin && vb == -1) {
                                vm_diag(vm->diags, "E-VM-OVERFLOW", "division overflow (MIN / -1) at the declared width"); return false;
                            }
                            r = va / vb;
                        } else r = (proven_i64)((proven_u64)va / (proven_u64)vb);
                        break;
                    case IRW_MOD:
                        if (!vb) { vm_diag(vm->diags, "E-VM-DIV0", "modulo by zero"); return false; }
                        if (ty_signed) {
                            if (va == INT64_MIN && vb == -1) { r = 0; break; }
                            // ★★★★ **제수 부호**(SPEC-004 · RFC-0052 D7, 2026-08-02 수리).
                            //   여기는 `rem — 피제수 부호(D7)` 라고 적고 C 의 `%` 를 냈다 —
                            //   D7 을 거꾸로 읽은 것이다. D7 은 *"관례를 이름으로 고른다"* 이고
                            //   이 낱말의 이름은 `mod` 이므로 짝은 `div_floor` 다. 그 어긋남이
                            //   SPEC-004 가 인용하는 **기계 증명을 깨고 있었다**
                            //   (`mod_is_a_safe_index` — Qed: 0 < n → 0 ≤ i mod n < n, i 가 음수여도).
                            r = va % vb;
                            if (r && ((r < 0) != (vb < 0))) r += vb;
                        } else r = (proven_i64)((proven_u64)va % (proven_u64)vb);
                        break;
                    case IRW_AND: r = (va != 0) && (vb != 0); break;
                    case IRW_OR:  r = (va != 0) || (vb != 0); break;
                    case IRW_EQ:  r = va == vb && av.n == bv.n; break;  case IRW_NE: r = va != vb || av.n != bv.n; break;   // ★ RFC-0151 — 위 절반까지(64 비트 이하는 늘 0)
                    case IRW_LT:  r = ty_signed ? (va <  vb) : ((proven_u64)va <  (proven_u64)vb); break;
                    case IRW_LE:  r = ty_signed ? (va <= vb) : ((proven_u64)va <= (proven_u64)vb); break;
                    case IRW_GT:  r = ty_signed ? (va >  vb) : ((proven_u64)va >  (proven_u64)vb); break;
                    case IRW_GE:  r = ty_signed ? (va >= vb) : ((proven_u64)va >= (proven_u64)vb); break;
                    default: return false;
                }
                stack[sp++] = vmv_int(r);
                break;
            }
        }
    }
    *ret = vmv_int(0);   // fell off the end: unit
    return true;
}

// render a value into out (bounded)
// ★ f64 를 찍을 때 `3.0` 이 `3` 으로 나오면 **정수와 구분이 안 된다** — 도구가 타입을
//   흐리는 것이다. 소수점이 없으면 `.0` 을 붙인다. (C 백엔드도 같은 규칙을 쓴다.)
static void fmt_f(char *out, proven_size_t cap, double d) {
    int n = low_bfmt(out, cap, "{:g}", PROVEN_ARG((double)(d)));   /* ★ proven {:g} = printf 의 %g (v0.114.0 · W-20261112-0207 · 상류 요청이 지어졌다) */
    if (n < 0 || (proven_size_t)n + 3 >= cap) return;
    for (const char *p = out; *p; p++)
        if (*p == '.' || *p == 'e' || *p == 'E' || *p == 'n' || *p == 'i') return;   // nan/inf 포함
    low_bfmt(out + n, cap - (proven_size_t)n, ".0");
}
// ★ RFC-0015 §6.3 — 값 하나를 날것으로 적는다(low_ir_set_capture). 바이트는 VM 기억을 가리킨다 — 부른 쪽이 곧바로 베낀다.
static void vm_capval(const vm_ctx_t *vm, vmv_t v, low_ir_capture_t *cap, proven_size_t at) {
    low_ir_capval_t *o = &cap->n[at];
    if (v.tag == VMV_REC) {   // 레코드 — 칸들을 한 덩이로 잡고 하나씩 적는다(칸이 다시 레코드면 그 아래로)
        const vmrec_t *r = VM_RECV(vm, v);
        o->kind = 4; o->make_idx = r->make_idx;
        if (cap->nn + r->nfields > LOW_CAP_NODES || r->nfields > 255) { cap->full = true; return; }
        o->first = (proven_u8)cap->nn; o->nk = (proven_u8)r->nfields;
        cap->nn += r->nfields;
        for (proven_size_t i = 0; i < r->nfields; i++) vm_capval(vm, VM_F(*r, i), cap, o->first + i);
        return;
    }
    switch (v.tag) {
        case VMV_INT:    // ★ 128 비트 값(위 절반이 부호 늘림이 아니다)은 6 으로 — 위 절반을 vhi 에 함께 든다(2026-10-31 · 전에는 거절했다)
            o->kind = (v.n && (proven_u64)v.n != (v.i < 0 ? ~0ull : 0ull)) ? 6 : 1; o->v = v.i; o->vhi = (proven_i64)v.n; return;
        case VMV_FLT:    o->kind = 2; o->v = v.i; return;
        case VMV_SLICE:  o->kind = 3; o->p = v.p; o->nbytes = v.n; return;
        case VMV_VARRAY: o->kind = 3; o->p = v.p; o->nbytes = v.n * (proven_size_t)(v.box > 0 ? v.box : 1); return;
        case VMV_VIEW:   o->kind = 3; o->p = v.p; o->nbytes = v.n; return;
        default:         o->kind = 5; return;
    }
}
static void vmv_render(const vm_ctx_t *vm, vmv_t v, char *out, proven_size_t cap) {
    switch (v.tag) {
        case VMV_INT:
#if defined(__SIZEOF_INT128__)
            // ★ RFC-0151 §9.4.1 — 위 절반이 부호 늘림이 아니면 128 비트 값이다(칸 · 원소에 든 것). 위 절반의 맨 비트로 부호를 가린다.
            //   위 절반이 0 이면 64 비트 값이다(64 비트 음수도 위 절반은 0 이다 — 128 비트 값만 그것을 채운다).
            if (v.n && (proven_u64)v.n != (v.i < 0 ? ~0ull : 0ull)) { (void)vm_fmt128(out, cap, vmv_wv(v), (proven_i64)v.n < 0); return; }
#endif
            low_bfmt(out, cap, "{}", PROVEN_ARG((long long)((long long)v.i))); return;
        case VMV_FLT: fmt_f(out, cap, vmv_f(v)); return;
        case VMV_SLICE: {
            proven_size_t o = (proven_size_t)low_bfmt(out, cap, "[");
            for (proven_size_t i = 0; i < v.n && o + 8 < cap; i++)
                o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""), PROVEN_ARG((unsigned)((unsigned)v.p[i])));
            low_bfmt(out + o, cap - o, "]");
            return;
        }
        case VMV_REC: {
            const vmrec_t *r = VM_RECV(vm, v);
            const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
            proven_size_t o = (proven_size_t)low_bfmt(out, cap, "{{");
            for (proven_size_t i = 0; i < r->nfields && o + 24 < cap; i++) {
                char fv[48];
                vmv_render(vm, VM_F(*r, i), fv, sizeof fv);
                // ★ 부호 없는 칸은 부호 없이 찍는다(W-20261113-1253 · BTS 러너가 찾음 — 전엔 `{sum -9223372036854775808, …}`)
                if (VM_F(*r, i).tag == VMV_INT && VM_F(*r, i).i < 0 && !VM_F(*r, i).n && low_ir_make_field_unsigned(vm->ir, r->make_idx, i))
                    low_bfmt(fv, sizeof fv, "{}", PROVEN_ARG((unsigned long long)VM_F(*r, i).i));
                o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{} {}", proven_arg_cstr(i ? ", " : ""),
                                             low_sv((const char *)mk->fields[i].ptr, (int)mk->fields[i].size), proven_arg_cstr(fv));
            }
            low_bfmt(out + o, cap - o, "}}");
            return;
        }
        case VMV_OK: {
            char pv[96];
            vmv_render(vm, vm->boxes[v.box], pv, sizeof pv);
            low_bfmt(out, cap, "ok {}", proven_arg_cstr(pv));
            return;
        }
        case VMV_ERR:
            low_bfmt(out, cap, "err {}", low_sv((const char *)vm->ir->errs[v.i].ptr, (int)vm->ir->errs[v.i].size));
            return;
        case VMV_STACK:  low_bfmt(out, cap, "stack({})", PROVEN_ARG((size_t)((size_t)vm->stks[v.box].n))); return;
        case VMV_BITSET: {
            proven_u64 bits = vm->bsets[v.box]; proven_i64 k = 0;
            while (bits) { bits &= bits - 1; k++; }
            low_bfmt(out, cap, "bitset({})", PROVEN_ARG((long long)((long long)k)));
            return;
        }
        case VMV_REF:
            low_bfmt(out, cap, "{}", proven_arg_cstr((v.i & VM_REF_MUT) ? "<mut_ref>" : "<ref>"));
            return;
        case VMV_VIEW: {   // render like a record, decoded through the layout
            const low_ir_struct_t *s = &vm->ir->structs[v.box];
            proven_size_t o = (proven_size_t)low_bfmt(out, cap, "{{");
            for (proven_size_t i = 0; i < s->nf && o + 24 < cap; i++) {
                proven_u64 x = 0;
                const proven_u8 *p = v.p + s->f[i].off;
#if defined(__SIZEOF_INT128__)
                if (s->f[i].size == 16) {   // ★ RFC-0151 §9.4.1 — 128 비트 칸은 십진(부호는 칸 타입이 말한다)
                    o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{} ", proven_arg_cstr(i ? ", " : ""), low_sv((const char *)s->f[i].name.ptr, (int)s->f[i].name.size));
                    if (o < cap) o += (proven_size_t)vm_fmt128(out + o, cap - o, vmv_wv(vm_get16(p, s->f[i].be)), s->f[i].cname.size && s->f[i].cname.ptr[0] == (proven_u8)'i');
                    continue;
                }
#endif
                if (s->f[i].be) for (proven_u8 k = 0; k < s->f[i].size; k++) x = (x << 8) | p[k];
                else            for (proven_u8 k = s->f[i].size; k-- > 0; ) x = (x << 8) | p[k];
                /* ★ proven {:g} = printf 의 %g (v0.114.0 · W-20261112-0207 · 상류 요청이 지어졌다) */
                o += s->f[i].flt
                   ? (proven_size_t)low_bfmt(out + o, cap - o, "{}{} {:g}", proven_arg_cstr(i ? ", " : ""),
                                             low_sv((const char *)s->f[i].name.ptr, (int)s->f[i].name.size),
                                             PROVEN_ARG((double)(ir_bits_to_f(x, s->f[i].size))))
                   : (proven_size_t)low_bfmt(out + o, cap - o, "{}{} {}", proven_arg_cstr(i ? ", " : ""),
                                             low_sv((const char *)s->f[i].name.ptr, (int)s->f[i].name.size),
                                             PROVEN_ARG((unsigned long long)((unsigned long long)x)));
            }
            low_bfmt(out + o, cap - o, "}}");
            return;
        }
        case VMV_SOME: {
            char pv[96];
            vmv_render(vm, vm->boxes[v.box], pv, sizeof pv);
            low_bfmt(out, cap, "some {}", proven_arg_cstr(pv));
            return;
        }
        case VMV_NONE:
            low_bfmt(out, cap, "none");
            return;
        case VMV_VEC: {
            proven_size_t o = (proven_size_t)low_bfmt(out, cap, "vec[");
            for (proven_u8 k = 0; k < vm->vecs[v.box].n && o + 24 < cap; k++)
                /* ★ proven {:g} = printf 의 %g (v0.114.0 · W-20261112-0207 · 상류 요청이 지어졌다) */
                o += vm->vecs[v.box].flt
                   ? (proven_size_t)low_bfmt(out + o, cap - o, "{}{:g}", proven_arg_cstr(k ? " " : ""),
                                             PROVEN_ARG((double)(ir_bits_to_f(vm->vecs[v.box].l[k], vm->vecs[v.box].esz))))
                   : (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(k ? " " : ""),
                                             vm->vecs[v.box].sign   /* ★ 2026-11-14 — 부호 있는 레인은 부호로 찍는다(전엔 −7 이 249) */
                                               ? PROVEN_ARG((long long)ity_wrap((proven_i64)vm->vecs[v.box].l[k], (proven_u8)(vm->vecs[v.box].esz * 8), true))
                                               : PROVEN_ARG((unsigned long long)((unsigned long long)vm->vecs[v.box].l[k])));
            low_bfmt(out + o, cap - o, "]");
            return;
        }
        case VMV_MASK: {
            proven_size_t o = (proven_size_t)low_bfmt(out, cap, "mask[");
            for (proven_i32 k = 0; k < v.box && o + 4 < cap; k++)
                o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(k ? " " : ""),
                                             PROVEN_ARG((unsigned)((unsigned)(((proven_u64)v.i >> k) & 1))));
            low_bfmt(out + o, cap - o, "]");
            return;
        }
        case VMV_VARRAY: {
            proven_size_t o = (proven_size_t)low_bfmt(out, cap, "[");
            for (proven_size_t i = 0; i < v.n && o + 48 < cap; i++) {
                proven_u64 x = 0;
                const proven_u8 *p = v.p + i * (proven_size_t)v.box;
#if defined(__SIZEOF_INT128__)
                if (v.box == 16) {   // ★ RFC-0151 §9.4.1
                    if (i) o += (proven_size_t)low_bfmt(out + o, cap - o, " ");
                    o += (proven_size_t)vm_fmt128(out + o, cap - o, vmv_wv(vm_get16(p, false)), (v.i & IR_SGN_BIT) != 0);
                    continue;
                }
#endif
                for (proven_i32 k = v.box; k-- > 0; ) x = (x << 8) | p[k];
                // ★ 2026-11-01 — 표식은 둘이다: 부동(IR_FLT_BIT)과 부호(IR_SGN_BIT). 전에는 0 이 아니면 다 부동으로 찍어 `slice i16` 의 -1 이
                //   3.23786e-319 로 나왔다(VM · 두 네이티브 경로가 같게 틀려 대조가 못 봤다). 부호 있는 칸은 부호를 늘려 찍는다.
                if (v.i & IR_FLT_BIT)
                    o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{:g}", proven_arg_cstr(i ? " " : ""),
                                                 PROVEN_ARG((double)(ir_bits_to_f(x, (proven_u8)v.box))));   /* ★ proven {:g} = printf 의 %g (v0.114.0 · W-20261112-0207 · 상류 요청이 지어졌다) */
                else if ((v.i & IR_SGN_BIT) && v.box > 0 && v.box < 8)
                    o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""),
                                                 PROVEN_ARG((long long)((long long)(x << (64 - 8 * v.box)) >> (64 - 8 * v.box))));
                else if (v.i & IR_SGN_BIT)
                    o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""), PROVEN_ARG((long long)((long long)x)));
                else
                    o += (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""), PROVEN_ARG((unsigned long long)((unsigned long long)x)));
            }
            low_bfmt(out + o, cap - o, "]");
            return;
        }
    }
    low_bfmt(out, cap, "?");
}

// ★★ 테스트 러너. `test` def 를 전부 돌린다 — 인자도, 계약도 없다. `expect` 만 있다.
//   (`expect` 의 ASSERT 는 a=4 라 `a & 3 == 0` 이고, 그래서 **절대 제거되지 않는다** —
//    최적화로 사라진 테스트는 **안 돌아간 테스트**다.)
// ★★★ R2 — **쪼개어 실행하고 순차와 비교한다** (RFC-0009 DET-1 · LowentPar.v Qed).
//
//   청크는 **부분 슬라이스**다 — 같은 버퍼를 가리키므로 쓰기가 그대로 반영된다. 발명이 없다.
//   순차(K=1)로 한 번 돌려 **버퍼와 값**을 기록하고, K=2·3·n 으로 **정순·역순** 쪼개어 돌린 뒤
//   **비트 단위로** 비교한다.
//     · 버퍼가 다르면      → `parallel` 선언이 **거짓말**이다(쓰기가 겹친다 — Bernstein 위반)
//     · reduce 값이 다르면 → 연산이 **결합적이지 않다**(DET-3)
//   ★ 정적 검사가 놓친 것을 **런타임이 잡는다.** VM 이 스스로를 고발하는 그 자리와 같다.
static proven_i64 par_combine(proven_u8 op, proven_i64 a, proven_i64 b) {
    switch (op) {
        case 1: return a + b;
        case 3: return a < b ? a : b;
        case 4: return a > b ? a : b;
        case 5: return a & b;
        case 6: return a | b;
        case 7: return a ^ b;
        default: return b;
    }
}
low_ir_par_t low_ir_par_check(const low_ir_t *ir, proven_allocator_t work, bool verbose) {
    low_ir_par_t r = { 0, 0, 0 };
    proven_array_t diags = PROVEN_ARRAY_INIT(work, low_diag_t, 8).value;
    for (proven_size_t di = 0; di < ir->ndefs; di++) {
        const low_ir_def_t *d = &ir->defs[di];
        if (!d->lowered || !d->is_par) continue;
        if (d->par_param >= d->nparams || !((d->param_slice >> d->par_param) & 1u)) continue;
        r.ops++;
        proven_size_t op_fail = 0;

        enum { PN = 24 };
        static const proven_u8 SEED[PN] = { 3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8,
                                            9, 7, 9, 3, 2, 3, 8, 4, 6, 2, 6, 4 };
        proven_u8 golden[PN], work_buf[PN], orig[PN];
        for (proven_size_t q = 0; q < PN; q++) orig[q] = SEED[q];

        // ── 순차(K = 1) — 기준이다.
        for (proven_size_t q = 0; q < PN; q++) work_buf[q] = orig[q];
        low_ir_arg_t a[LOW_MAX_PARAMS];
        for (proven_size_t p = 0; p < d->nparams; p++)
            a[p] = (p == d->par_param)
                     ? (low_ir_arg_t){ .is_slice = true, .bytes = work_buf, .n = PN }
                     : (low_ir_arg_t){ .v = 1 };
        low_ir_run_result_t seq = low_ir_run_def(ir, di, a, d->nparams, work, &diags, NULL, 0);
        for (proven_size_t q = 0; q < PN; q++) golden[q] = work_buf[q];

        // ── 쪼개기: K = 2, 3, 4, PN — 그리고 **역순**으로도(스케줄이 결과를 바꾸면 안 된다).
        static const proven_size_t KS[] = { 2, 3, 4, PN };
        for (proven_size_t ki = 0; ki < sizeof KS / sizeof KS[0]; ki++) {
            for (int rev = 0; rev < 2; rev++) {
                proven_size_t K = KS[ki];
                for (proven_size_t q = 0; q < PN; q++) work_buf[q] = orig[q];
                proven_i64 acc = 0, sum = 0; bool first = true;
                for (proven_size_t ci = 0; ci < K; ci++) {
                    proven_size_t c = rev ? (K - 1 - ci) : ci;
                    proven_size_t E = d->param_esz[d->par_param] ? d->param_esz[d->par_param] : 1;   // 조각은 원소에서 가른다
                    proven_size_t lo = (PN / E * c) / K * E, hi = (PN / E * (c + 1)) / K * E;
                    if (lo >= hi) continue;
                    for (proven_size_t p = 0; p < d->nparams; p++)
                        a[p] = (p == d->par_param)
                                 ? (low_ir_arg_t){ .is_slice = true, .bytes = work_buf + lo,
                                                   .n = hi - lo }
                                 : (low_ir_arg_t){ .v = 1 };
                    low_ir_run_result_t rr = low_ir_run_def(ir, di, a, d->nparams,
                                                             work, &diags, NULL, 0);
                    if (!rr.ok) { op_fail++; r.failures++; break; }
                    sum += rr.value;
                    acc = first ? rr.value : par_combine(d->red_op, acc, rr.value);
                    first = false;
                }
                r.splits++;
                // ★ 버퍼가 **비트 동일**해야 한다 — 쓰기가 겹치면 여기서 갈린다.
                for (proven_size_t q = 0; q < PN; q++)
                    if (work_buf[q] != golden[q]) {
                        op_fail++; r.failures++;
                        break;
                    }
                // ★ reduce 를 선언했으면 **값도 같아야 한다** — 결합적이지 않으면 여기서 갈린다.
                //   ★ reduce 가 없어도 값을 견준다(2026-12-01): 조각의 답(제 길이)의 합이 순차의 답이어야 한다. `return 1` 을 여기서 못 봤다.
                if (d->red_op && seq.ok && acc != seq.value) { op_fail++; r.failures++; }
                if (!d->red_op && seq.ok && d->out_tyname.size == 5 && memcmp(d->out_tyname.ptr, "usize", 5) == 0 && sum != seq.value) { op_fail++; r.failures++; }
            }
        }
        if (verbose)
            low_pf("   {}: split K=2,3,4,{} (forward+reverse){}\n",
                   low_sv((const char *)d->name.ptr, (int)d->name.size), PROVEN_ARG((int)((int)PN)),
                   proven_arg_cstr(op_fail ? "   ★ NOT DETERMINISTIC — the `parallel` declaration is a LIE"
                           : "   bit-identical to sequential (DET-1 holds)"));
    }
    proven_array_destroy(&diags);
    return r;
}

low_ir_test_result_t low_ir_run_tests(const low_ir_t *ir, proven_allocator_t work, bool verbose) {
    low_ir_test_result_t r = { 0 };
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (!d->is_test) continue;
        r.total++;

        // ★★★ **interleaving 오라클** (RFC-0009 D6) — `schedule explore_interleavings [limit N]` 절이
        //   붙은 test 를 **스케줄 계획을 DFS 로 체계적으로 열거**하며 돌린다(B). 각 실행이 한 배달 순서다.
        //   결정적 actor 프로그램은 **모든 순서에서 같은 결과**여야 한다(경합의 actor 판). expect 가 명세:
        //     · 모든 순서에서 통과 → 순서 무관(초록)
        //     · 일부만 통과       → 결과가 **순서에 의존** ⇒ E-SCHED-NONDET (잡았다)
        //   ★ 열거는 **동적 트리 DFS**다 — 핸들러가 메시지를 더 넣어 ready set 이 변하므로, 실행이
        //     기록한 각 단계의 ready 크기(g_sched_sizes)로 backtrack 한다. N(=limit, 기본 4096) 전에
        //     트리를 다 돌면 **전수(exhaustive)**, N 에서 멈추면 **bounded**(정직히 보고 — 조용한 캡 금지).
        //     A 의 K-정준 표본을 이것이 대체한다(같은 하네스·표면, 표본 → 체계적 열거로만 교체).
        if (d->sched_explore) {
            proven_size_t N = d->sched_limit ? (proven_size_t)d->sched_limit : 4096;
            g_sched_plan_len = 0;
            for (proven_size_t z = 0; z < SCHED_MAXSTEP; z++) g_sched_plan[z] = 0;
            proven_size_t nrun = 0, npass = 0, first_fail_run = 0;
            bool any_fail = false, exhausted = false;
            while (nrun < N) {
                proven_array_t dg = PROVEN_ARRAY_INIT(work, low_diag_t, 4).value;
                low_ir_run_result_t rr = low_ir_run(ir, d->name, NULL, 0, work, &dg);
                proven_array_destroy(&dg);
                nrun++;
                if (rr.ok) npass++; else if (!any_fail) { any_fail = true; first_fail_run = nrun; }
                // ★ backtrack — 이 실행이 기록한 단계별 ready 크기(g_sched_sizes[0..g_sched_step))에서
                //   가장 깊은 곳부터, 아직 안 써 본 선택이 있으면 그것으로 넘어간다(DFS). 없으면 소진.
                proven_size_t ns = g_sched_step, bi = ns;
                bool advanced = false;
                while (bi > 0) {
                    bi--;
                    if ((proven_size_t)g_sched_plan[bi] + 1 < (proven_size_t)g_sched_sizes[bi]) {
                        g_sched_plan[bi]++;
                        g_sched_plan_len = bi + 1;
                        for (proven_size_t z = bi + 1; z < SCHED_MAXSTEP; z++) g_sched_plan[z] = 0;
                        advanced = true; break;
                    }
                }
                if (!advanced) { exhausted = true; break; }
            }
            g_sched_plan_len = 0;   // 기본(FIFO) 복구
            bool ok = !any_fail;
            if (ok) r.passed++; else r.failed++;
            if (verbose || !ok) {
                low_pf("  {} {}", proven_arg_cstr(ok ? "[PASS]" : "[FAIL]"), low_sv((const char *)d->name.ptr, (int)d->name.size));
                if (ok && verbose)
                    low_pf("  (schedule: {} interleavings agree, {})", PROVEN_ARG((size_t)(nrun)),
                           proven_arg_cstr(exhausted ? "exhaustive" : "bounded by limit"));
                if (!ok && npass > 0)
                    low_pf("\n         E-SCHED-NONDET: this test PASSES under some message-delivery "
                           "orders and FAILS under others (diverged at interleaving {} of {} explored) — "
                           "its result DEPENDS on the order the scheduler delivers messages. A deterministic "
                           "actor program must give the SAME result under EVERY interleaving (RFC-0009 D6 — "
                           "the actor analogue of a data race). Fix the handler so order does not matter, or "
                           "serialize with `drain`", PROVEN_ARG((size_t)(first_fail_run)), PROVEN_ARG((size_t)(nrun)));
                else if (!ok) {   // 모든 순서에서 실패 → 평범한 test 실패. 기준(FIFO) 진단을 뽑아 보인다.
                    g_sched_plan_len = 0;
                    proven_array_t dg = PROVEN_ARRAY_INIT(work, low_diag_t, 4).value;
                    (void)low_ir_run(ir, d->name, NULL, 0, work, &dg);
                    for (proven_size_t k = 0; k < dg.len; k++) {
                        const low_diag_t *g = (const low_diag_t *)proven_array_get(&dg, k);
                        low_pf("\n         {}: {}", proven_arg_cstr(g->code), proven_arg_cstr(low_diag_text(g)));
                    }
                    proven_array_destroy(&dg);
                }
                low_pf("\n");
            }
            continue;
        }

        proven_array_t diags = PROVEN_ARRAY_INIT(work, low_diag_t, 4).value;
        low_ir_run_result_t rr = low_ir_run(ir, d->name, NULL, 0, work, &diags);
        bool ok = rr.ok;
        if (ok) r.passed++; else r.failed++;
        if (verbose || !ok) {
            low_pf("  {} {}", proven_arg_cstr(ok ? "[PASS]" : "[FAIL]"), low_sv((const char *)d->name.ptr, (int)d->name.size));
            if (!ok) {
                for (proven_size_t k = 0; k < diags.len; k++) {
                    const low_diag_t *dg = (const low_diag_t *)proven_array_get(&diags, k);
                    low_pf("\n         {}: {}", proven_arg_cstr(dg->code), proven_arg_cstr(low_diag_text(dg)));
                }
            }
            low_pf("\n");
        }
        proven_array_destroy(&diags);
    }
    return r;
}

// ★ 오라클이 켜는 걸음 예산(0 = 무한). 사용자 실행(`--run`)은 건드리지 않는다 —
//   오래 도는 프로그램을 도구가 끊는 것은 옳지 않다. 끊어도 되는 것은 **우리가 만든 테스트**다.
/* ★★★ 오라클의 걸음 예산 — **한 자리에서** 정한다 (2026-09-02).
 *   그전에는 같은 수 `2000000` 이 **두 곳에 따로** 적혀 있었다: 예산을 켜는 자리와
 *   그것을 보고하는 자리. 한쪽만 고치면 **보고가 거짓말**이 되는데 아무도 못 본다.
 *   ☞ *한 수는 한 자리에서만 적는다 — 문서에 대고 되풀이해 배운 것이 코드에도
 *     그대로 걸린다.*
 *   `LOWENT_ORACLE_BUDGET` 으로 낮출 수 있게 연 까닭은 `E-VM-BUDGET` 에 **증인을
 *   세우기 위해서**다. 2M 걸음을 실제로 넘기는 픽스처는 골든을 느리게 만든다.
 *   ☞ *못 재는 진단을 두는 것보다, 잴 수 있게 만드는 편이 낫다.*
 *   사용자 실행에는 영향이 없다 — 오라클 경로에서만 켜지고 곧 0 으로 돌아간다. */
proven_u64 low_oracle_budget(void) {
    const char *bo = getenv("LOWENT_ORACLE_BUDGET");
    return (bo && *bo) ? (proven_u64)strtoull(bo, NULL, 10) : 2000000ull;
}

static proven_u64 g_vm_budget = 0;
static low_ir_capture_t *g_vm_cap;
// ★★ RFC-0015 §6.3 (2026-10-31 · W-20261031-0342) — 주소를 품은 상수(low_ir_t.srel): 풀의 바이트는 주소 자리가 0 이다. VM 은 그 항목을 처음 읽을 때
//   주소를 채운 사본을 지어 IR 이 살아 있는 동안 쓴다(IR 이 풀리면 low_vm_forget_ir 가 버린다).
static const low_ir_t *g_rel_ir;
static proven_u8 **g_rel_buf; static proven_size_t g_rel_n;   // ★ W-20261209-2214 — 리터럴 표의 칸 수만큼(전엔 256 칸)
void low_vm_forget_ir(const low_ir_t *ir) {
    if (ir != g_rel_ir) return;
    for (proven_size_t i = 0; i < g_rel_n; i++) low_free(g_rel_buf[i]);
    low_free(g_rel_buf); g_rel_buf = NULL; g_rel_n = 0;
    g_rel_ir = NULL;
}
static const proven_u8 *vm_rel_bytes(const low_ir_t *ir, proven_size_t si) {
    if (g_rel_ir != ir) { low_vm_forget_ir(g_rel_ir); g_rel_ir = ir; }
    if (si >= g_rel_n) {   // 리터럴 표가 그 뒤에 자랐을 수 있다(번역 때 도는 `fn` 이 아직 짓는 IR 을 돌린다) — 표를 늘린다
        const proven_size_t nn = ir->nstrs > si ? ir->nstrs : si + 1;
        proven_u8 **nb = low_zalloc(nn, sizeof *nb);
        if (!nb) return NULL;
        if (g_rel_buf) { memcpy(nb, g_rel_buf, g_rel_n * sizeof *nb); low_free(g_rel_buf); }
        g_rel_buf = nb; g_rel_n = nn;
    }
    if (g_rel_buf[si]) return g_rel_buf[si];
    const proven_u8str_view_t s = ir->strs[si];
    proven_u8 *b = low_alloc(s.size ? s.size : 1);
    if (!b) return NULL;
    if (s.size) memcpy(b, s.ptr, s.size);
    for (proven_size_t r = 0; r < ir->nsrel; r++) {
        if (ir->srel[r].si != (proven_u32)si || ir->srel[r].off + sizeof(void *) > s.size) continue;
        const proven_u8 *tp = ir->strs[ir->srel[r].tsi].ptr;
        memcpy(b + ir->srel[r].off, &tp, sizeof tp);
    }
    g_rel_buf[si] = b;
    return b;
}   // ★ RFC-0015 §6.3 — 번역 때 도는 `fn` 의 답을 날것으로(low_ir_set_capture)
void low_ir_set_capture(low_ir_capture_t *cap) { g_vm_cap = cap; }
static proven_u64 g_vm_budget_hits = 0;
// ★★★ **여유는 재야 여유다** (2026-08-14). 예산을 낮추면 *"정직한 케이스가 조용히 건너뛰어지는"*
//   위험이 생긴다 — 그것은 검사가 줄어드는 것이고, 아무 소리도 안 난다. 그래서 **완주한 케이스가
//   실제로 쓴 최대 걸음**을 센다: 그 수가 예산에 가까워지면 다음 픽스처 하나가 벼랑을 넘는다.
static proven_u64 g_vm_steps_max_ok = 0;
void low_ir_set_run_budget(proven_u64 steps) { g_vm_budget = steps; }
proven_u64 low_ir_run_budget_hits(void) { return g_vm_budget_hits; }
proven_u64 low_ir_run_steps_max_ok(void) { return g_vm_steps_max_ok; }
void low_ir_reset_steps_max_ok(void) { g_vm_steps_max_ok = 0; }

low_ir_run_result_t low_ir_run_argv(const low_ir_t *ir, proven_u8str_view_t op,
                                    const low_ir_arg_t *args, proven_size_t nargs,
                                    proven_allocator_t work, proven_array_t *diags,
                                    const proven_u8str_view_t *pargs, proven_size_t npargs) {
    bool found; proven_size_t di = ir_def_find(ir, op, &found);
    if (!found) {
        vm_diag(diags, "E-VM-UNDEF", "no such op");
        return (low_ir_run_result_t){ .value = 0, .ok = false, .text = "" };
    }
    return low_ir_run_def(ir, di, args, nargs, work, diags, pargs, npargs);
}

// ★★★ **정의를 번호로 돌린다** (RFC-0151 §9.5, 2026-10-22). 이름으로 찾으면 `ir_def_find` 가 **첫 정의**를 집는다 —
//   두 모듈이 같은 짧은 이름을 내보내면(`p256.limbs` 와 `bigint32.limbs`) 계약 오라클 · 차등 검사가 엉뚱한 op 을 돌렸다
//   (인자 수가 달라 모든 경우가 E-VM-ARITY 로 떨어지고, 거절돼야 할 입력이 «트랩 안 함» 으로 세어져 오라클 실패가 났다).
//   정의를 이미 손에 든 쪽은 이것을 부른다. 이름으로 찾는 길(`--run <op>`)은 위 감싸개가 그대로 맡는다.
low_ir_run_result_t low_ir_run_def(const low_ir_t *ir, proven_size_t di,
                                   const low_ir_arg_t *args, proven_size_t nargs,
                                   proven_allocator_t work, proven_array_t *diags,
                                   const proven_u8str_view_t *pargs, proven_size_t npargs) {
    (void)work;
    low_ir_run_result_t out = { .value = 0, .ok = false, .text = "" };
    if (di >= ir->ndefs) { vm_diag(diags, "E-VM-UNDEF", "no such op"); return out; }
    const low_ir_def_t *d = &ir->defs[di];

    if (nargs != d->nparams || nargs > VM_LOCALS) {
        vm_diag(diags, "E-VM-ARITY", "argument count does not match op arity"); return out;
    }

    vmv_t vargs[VM_LOCALS];
    for (proven_size_t i = 0; i < nargs; i++) {
        bool want_slice = ((d->param_slice >> i) & 1u) || ((d->param_struct >> i) & 1u);
        if (args[i].is_slice != want_slice) {
            vm_diag(diags, "E-VM-ARITY",
                    args[i].is_slice ? "a slice was given where the op wants a scalar"
                                     : "the op wants a slice here — write it as [a,b,c]");
            return out;
        }
        if (args[i].is_slice && ((d->param_struct >> i) & 1u)) {
            // ★ 구조체 파라미터 — 준 바이트를 **그대로 view 한다.** `view` 와 **같은 검사**를
            //   건다: 짧으면 E-VM-VIEW, 정렬을 어기면 E-VM-ALIGN. 경계라고 봐주지 않는다.
            const low_ir_struct_t *st = &ir->structs[d->param_sidx[i]];
            if (!st->viewable) {
                vm_diag(diags, "E-VM-VIEW", "a struct parameter whose fields are not all sized "
                                            "scalars cannot be built from bytes at the boundary");
                return out;
            }
            if (st->align > 1 && ((uintptr_t)(const void *)args[i].bytes % st->align) != 0) {
                vm_diag(diags, "E-VM-ALIGN", "struct parameter: the bytes violate the struct's "
                                             "align contract at the program boundary");
                return out;
            }
            if (args[i].n < st->total) {
                vm_diag(diags, "E-VM-VIEW", "struct parameter: fewer bytes than the layout needs "
                                            "at the program boundary");
                return out;
            }
            vargs[i] = (vmv_t){ .tag = VMV_VIEW, .p = args[i].bytes, .n = args[i].n,
                                .box = (proven_i32)d->param_sidx[i] };
        } else if (args[i].is_slice && (args[i].vmeta & IR_ROW_BIT)) {   // ★ RFC-0015 §6.3 — 줄의 배열로(view_array 의 줄 갈래와 같은 값)
            proven_size_t rb = (proven_size_t)(((proven_u64)args[i].vmeta >> 32) & 0xffffffu);
            if (!rb || args[i].n % rb) { vm_diag(diags, "E-VM-VIEW", "an array of rows needs a whole number of rows"); return out; }
            vargs[i] = (vmv_t){ .tag = VMV_VARRAY, .i = IR_ROW_BIT | (args[i].vmeta & (0xff | IR_FLT_BIT | IR_SGN_BIT | IR_ROWSUB_MASK)),
                                .p = args[i].bytes, .n = args[i].n / rb, .box = (proven_i32)rb };
        } else if (args[i].is_slice) {
            vargs[i] = (vmv_t){ .tag = VMV_SLICE, .p = args[i].bytes, .n = args[i].n };
        } else if (args[i].is_flt && !((d->param_flt >> i) & 1u)) {
            // ★ 2026-11-02 (W-20261102-2330) — 정수 매개변수에 부동 인자: 정수와 부동은 저절로 바뀌지 않는다(정본 §6.2.4 (3)). 전에는 VM 이
            //   그 부동을 그대로 넣어 `u64` op 이 `1.5` 를 돌려주었고, 네이티브는 «ints» 로 멈췄다 — 같은 인자, 두 답. 이제 VM 도 거절한다.
            vm_diag(diags, "E-VM-ARG", "a floating-point argument for an integer parameter — integers and floats do not convert "
                                       "(canon §6.2.4 (3)); give an integer");
            return out;
        } else if (args[i].is_flt || ((d->param_flt >> i) & 1u)) {
            // ★ f64 파라미터. 정수 리터럴(`2`)로 줘도 f64 로 받는다 — 사람이 쓰는 대로.
            //   (범위 검사는 하지 않는다: `range` 는 정수 축의 계약이다.)
            if (args[i].is_flt) vargs[i] = (vmv_t){ .tag = VMV_FLT, .i = args[i].v };
            else                vargs[i] = vmv_flt((double)args[i].v);
            // ★ `f32` 파라미터는 **경계에서 32 비트로 반올림한다** (#83) — 안 그러면 프로그램 안의
            //   `f32` 값과 밖에서 들어온 `f32` 값이 서로 다른 정밀도를 갖는다.
            if ((d->param_f32 >> i) & 1u) {
                double dv3; memcpy(&dv3, &vargs[i].i, 8);
                float fv3 = (float)dv3; double rv3 = (double)fv3;
                memcpy(&vargs[i].i, &rv3, 8);
            }
        } else {
            // ★★ **프로그램 경계의 진입 검사** (RFC-0055 D6 · RFC-0053 §6.6).
            //   파라미터의 선언 범위는 지금까지 **내부 호출 지점에서만** 강제됐다. 그런데 구간
            //   분석은 그 범위를 **사실로 믿고** 검사를 제거한다. 그러면 바깥(VM 진입·C main·FFI)에서
            //   들어온 값에는 아무 방벽이 없고, 분석이 심은 사실은 아무것도 뒷받침하지 않는다.
            //   ⇒ 계약을 사실로 쓰려면 **강제해야 한다.** 경계가 그 마지막 문이다.
            //
            //   ★★★ 그런데 **선언된 `range` 만** 보고 있었다 — **타입 자체의 범위는 안 봤다.**
            //     `input x u8` 에 **−1** 이 들어왔다. 분석은 `x ∈ [0,255]` 를 **사실로 믿고**
            //     좁힘 검사를 지웠고, VM 이 **스스로를 고발했다**(E-VM-ANALYSIS).
            //     네이티브는 그 검사를 **진짜로 지운다** — 거기선 **아무도 못 잡는 UB** 다.
            //     (자동 차등 퍼저가 값을 −1 까지 흔들어서 찾았다. 교훈 1 그대로:
            //      **믿는 코드 + 강제하지 않는 코드.**)
            //     ⇒ 타입의 범위도 **계약이다.** 경계에서 강제한다.
            // ★★★ **u64 의 위쪽 절반은 아직 들어올 수 없다** (결함 노트 #19·#69, 2026-09-16).
            //   `--run` 은 이제 그 글자를 **자르지 않고** 읽지만(전엔 조용히 i64 최댓값이 됐다),
            //   구간 분석이 `u64` 의 상한을 **i64 최댓값**으로 믿고 검사를 지운다. 그 믿음 위로
            //   더 큰 값을 들이면 분석이 스스로를 고발한다(E-VM-ANALYSIS) — 그래서 경계에서
            //   **정직하게 거절한다.** 부호 없는 64 비트 구간을 표현하는 일은 별도 작업이다.
            // ★★★ **부호 없는 64 비트의 상계는 «자른 값»이다** (결함 노트 #19·#69, 2026-09-16).
            //   구간 도메인이 i64 라 `u64` 의 상한을 `INT64_MAX` 로 적어 두고 **그 사실을 표시**해
            //   두었다(`iv_ty` 의 `wide`) — 분석은 그 상계를 믿지 않는다. 그런데 **경계 검사만**
            //   그 잘린 수를 진짜 상한처럼 강제해서, `u64` 의 정당한 값(2^64−1)을 거절했다.
            //   잘린 상계로는 아무것도 거절하지 않는다.
            // ★★★ 그리고 **그 잘린 상계 위로는 아직 못 들어온다**: 구간 도메인이 i64 라
            //   `u64` 의 위쪽 절반을 표현하지 못하고, 그 위 값을 들이면 분석이 스스로를
            //   고발한다(실측: `shard_of -1` → E-VM-ANALYSIS). 그래서 **조용히 자르지 않고
            //   거절한다** — 자르는 것은 다른 수를 준 것이고, 그것이 결함 노트 #19 였다.
            //   위쪽 절반을 받으려면 도메인이 부호 없는 64 비트를 표현해야 한다(#69 의 남은 몫).
            // ★★★ **u64 의 위쪽 절반이 들어온다** (2026-10-26 · RFC-0151 §8-8 · 소유자 «지금 당장 처리» · W-20261026-2005).
            //   위의 두 주석은 그날의 사실이다. 그 뒤 구간 분석은 `u64` 의 잘린 상계를 믿지 않게 됐고(`iv_ty` 의 `wide`),
            //   2026-10-26 에 다시 쟀다 — 경계만 풀어 2^63 · 2^64−1 을 넣으면 비교 · 셈 · 넘침 · `cast` · 첨자 · `shard_of` 가
            //   모두 맞는 답이나 맞는 멈춤을 낸다(E-VM-ANALYSIS 0). 남은 것은 이 검사뿐이었다: 값을 부호 있는 64 비트로 견주어
            //   2^63 이상(비트로는 «음수»)을 범위 밖으로 셌다.
            //   ⇒ 64 비트 부호 없는 타입(`param_u64` 이고 타입 구간이 `[0, INT64_MAX]` — 32 비트 대상의 `usize` 는 그 구간이 아니다)은
            //     **적힌 수**로 판정한다: 빼기표 없이 0 ~ 2^64−1 이면 받는다. 비트로 판정하면 `-1` 이 2^64−1 로 조용히 들어온다 —
            //     그래서 적힌 수의 부호를 본다. 적힌 수를 모르는 길(`.wide` 가 0)은 전처럼 견준다.
            bool u64p_ = i < LOW_MAX_PARAMS && ((d->param_u64 >> i) & 1u) && !((d->param_w128 >> i) & 1u) &&
                         d->ptype[i].has_rng && d->ptype[i].rlo == 0 && d->ptype[i].rhi == INT64_MAX;
            if (u64p_ && (args[i].wide & 1)) {
                if ((args[i].wide & 4) || args[i].vhi != 0 || ((args[i].wide & 2) && args[i].vlo != 0)) {
                    vm_diag(diags, "E-VM-CONTRACT",
                            "a parameter's TYPE range was violated at the program boundary — the value does not fit "
                            "the declared type (a 64-bit unsigned input takes 0 to 18446744073709551615, written without a minus sign)");
                    return out;
                }
            } else
            if (i < LOW_MAX_PARAMS && d->ptype[i].has_rng &&
                (args[i].v < d->ptype[i].rlo || args[i].v > d->ptype[i].rhi)) {
                vm_diag(diags, "E-VM-CONTRACT",
                        "a parameter's TYPE range was violated at the program boundary — the "
                        "value does not fit the declared type (the interval analysis TRUSTS the "
                        "type and deletes checks on that basis; the boundary is what makes that "
                        "trust true)");
                return out;
            }
            if (i < LOW_MAX_PARAMS && d->prng[i].has_rng &&
                (args[i].v < d->prng[i].rlo || args[i].v > d->prng[i].rhi)) {
                vm_diag(diags, "E-VM-CONTRACT",
                        "a parameter's declared range was violated at the program boundary "
                        "(the value entered from outside — no caller proved it)");
                return out;
            }
            vargs[i] = vmv_int(args[i].v);
#if defined(__SIZEOF_INT128__)
            // ★ RFC-0151 — 128 비트 입력: 명령줄은 64 비트 수까지 나른다. 부호 있는 입력은 부호를 늘리고, 없는 입력은 0 을 채운다.
            if ((d->param_w128 >> i) & 1u) {
                if (args[i].wide & 1) {   // ★ RFC-0151 §9.4.1 — 적은 수 그대로 128 비트. 범위 밖은 자르지 않고 거절한다
                    bool sg_ = ((d->param_w128s >> i) & 1u) != 0, ng_ = (args[i].wide & 2) != 0;
                    if ((args[i].wide & 4) || (!sg_ && ng_) || (sg_ && !ng_ && (args[i].vhi >> 63))) {
                        vm_diag(diags, "E-VM-CONTRACT", "a parameter's TYPE range was violated at the program boundary — the value does not fit "
                                "the declared 128-bit type (it is refused, never clipped)");
                        return out;
                    }
                    vargs[i] = vmv_w(((vm_u128)args[i].vhi << 64) | args[i].vlo);
                } else
                vargs[i] = vmv_w(((d->param_w128s >> i) & 1u) ? (vm_u128)(vm_i128)args[i].v : (vm_u128)(proven_u64)args[i].v);
            }
#endif
        }
    }

    static vm_ctx_t vm;   // pools are large; single-threaded CLI/test use
    vm_roots_free(&vm);   // ★ 앞 실행이 잡은 뿌리를 돌려준다(--test 는 같은 구조체로 여러 번 돈다)
    for (proven_size_t i = 0; i < VM_MAXREC; i++) { low_free(vm.recs[i].bytes); low_free(vm.recs[i].xf); }   // ★ T2b-3b 배열 칸 버퍼 · 넘침 칸
    for (proven_size_t i = 0; i < 17; i++) low_free(vm.bnr[i].xf);
    low_free(vm.mkarr);
    memset(&vm, 0, sizeof vm);
    vm.ir = ir; vm.diags = diags;
    vm.budget = g_vm_budget; vm.steps = 0; vm.budget_hit = false;   // ★ 오라클만 0 이 아니다
    vm.pargs = pargs; vm.npargs = npargs;
    g_sched_step = 0;   // ★ 이 실행의 스케줄 단계 카운터 리셋(계획은 오라클이 세운 그대로 둔다)
    vmv_t rv = vmv_int(0);
    vm.cur_ceiling = VM_MAXCALL;   // ★ 메인 사슬의 깊이 트랩(그린스레드는 자기 창으로 갈아낀다)
    vm.sbudget = low_ir_target()->no_heap ? LOW_SBUDGET_FREE : LOW_SBUDGET_HOST; vm.sbytes = 0;
    g_slot_hw = 0; g_slot_free_n = 0;   // ★ D3: 참조 슬롯 풀을 이 실행 기준으로 리셋(--test 재실행 대비)
    if (!vm_conc_ensure(&vm, VM_GTHR)) { out.ok = false; return out; }   // ★ 동적 그린스레드 백킹 연결(E-Alloc P3)
    out.ok = vm_exec(&vm, d, vargs, &rv, 0);
    if (vm.budget_hit) g_vm_budget_hits++;
    else if (vm.budget && vm.steps > g_vm_steps_max_ok) g_vm_steps_max_ok = vm.steps;
    if (out.ok && g_vm_cap) {
        memset(g_vm_cap, 0, sizeof *g_vm_cap);
        g_vm_cap->nn = 1;
        vm_capval(&vm, rv, g_vm_cap, 0);
    }
    if (out.ok) {
        if (rv.tag == VMV_INT) out.value = rv.i;
        vmv_render(&vm, rv, out.text, sizeof out.text);
        // ★★★★ **부호 없는 결과는 부호 없이 찍는다** (결함 노트 #69, 2026-09-16). `output u64` 인 op 이
        //   18446744073709551615 를 돌려주면 표시가 `-1` 이었다 — 값은 맞는데 **보이는 것이 틀렸다**.
        //   같은 수를 두 가지로 말하면 읽는 사람은 도구를 의심하고, 그 의심은 옳다.
        if (rv.tag == VMV_INT && rv.i < 0 && d->out_tyname.size &&
            d->out_tyname.ptr[0] == (proven_byte_t)'u')
            low_bfmt(out.text, sizeof out.text, "{}", PROVEN_ARG((unsigned long long)((unsigned long long)rv.i)));
        // ★ `option u64` · `result u64 …` 의 알맹이도(W-20261113-1253 · BTS 러너가 찾음 — 전엔 `some -9223372036854775808`)
        if ((rv.tag == VMV_SOME || rv.tag == VMV_OK) && low_ir_out_payload_unsigned(d)) {
            vmv_t pv_ = vm.boxes[rv.box];
            if (pv_.tag == VMV_INT && pv_.i < 0 && !pv_.n)
                low_bfmt(out.text, sizeof out.text, "{} {}", proven_arg_cstr(rv.tag == VMV_SOME ? "some" : "ok"), PROVEN_ARG((unsigned long long)pv_.i));
        }
#if defined(__SIZEOF_INT128__)
        // ★ RFC-0151 — 128 비트 결과는 128 비트 십진으로 찍는다(네이티브 lw_fmt_w128 과 같은 글자)
        if (rv.tag == VMV_INT && d->out_tyname.size == 4 &&
            (memcmp(d->out_tyname.ptr, "u128", 4) == 0 || memcmp(d->out_tyname.ptr, "i128", 4) == 0)) {
            vm_u128 u = vmv_wv(rv); bool ng = d->out_tyname.ptr[0] == (proven_byte_t)'i' && (vm_i128)u < 0;
            if (ng) u = (vm_u128)0 - u;
            char tmp[48]; int q = 47; tmp[q] = 0;
            do { tmp[--q] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);
            if (ng) tmp[--q] = '-';
            low_bfmt(out.text, sizeof out.text, "{}", proven_arg_cstr(tmp + q));
        }
#endif
    }
    return out;
}

// 평평한 매핑(옛 CLI): 정수는 위치 인자, **맨 끝의 슬라이스 하나**가 남은 정수를 전부 먹는다.
// 여전히 쓰인다(골든의 대부분) — 위의 모양 있는 형태로 옮겨 준다.
low_ir_run_result_t low_ir_run(const low_ir_t *ir, proven_u8str_view_t op,
                               const proven_i64 *args, proven_size_t nargs,
                               proven_allocator_t work, proven_array_t *diags) {
    return low_ir_run_written(ir, op, args, nargs, NULL, 0, work, diags);
}

// ★ 2026-10-26 (RFC-0151 §8-8) — 평평한 인자에 **적힌 수**(빼기표 · 128 비트 값)를 곁들인다. 경계가 64 비트 부호 없는
//   입력을 비트가 아니라 적힌 수로 판정하려면 그것이 있어야 한다 — 없으면 `-1` 이 2^64−1 로 조용히 들어온다.
//   `written[i]` 는 `args[i]` 와 같은 차례의 숫자 낱말이다(명령줄이 둘을 함께 짓는다). NULL 이면 전과 같다.
low_ir_run_result_t low_ir_run_written(const low_ir_t *ir, proven_u8str_view_t op,
                                       const proven_i64 *args, proven_size_t nargs,
                                       const low_ir_arg_t *written, proven_size_t nwritten,
                                       proven_allocator_t work, proven_array_t *diags) {
    low_ir_run_result_t out = { .value = 0, .ok = false, .text = "" };
    bool found; proven_size_t di = ir_def_find(ir, op, &found);
    if (!found) { vm_diag(diags, "E-VM-UNDEF", "no such op"); return out; }
    const low_ir_def_t *d = &ir->defs[di];

    // over-aligned so an `align n` view of the whole argument slice can succeed;
    // a sub-slice at a non-multiple offset still (correctly) violates the contract
    alignas(64) static proven_u8 sbuf[64];
    low_ir_arg_t a[VM_LOCALS];
    bool tail_slice = d->nparams > 0 && d->param_slice == (1u << (d->nparams - 1));
    if (tail_slice) {
        if (nargs + 1 < d->nparams || d->nparams > VM_LOCALS) {
            vm_diag(diags, "E-VM-ARITY", "too few arguments"); return out;
        }
        for (proven_size_t i = 0; i + 1 < d->nparams; i++) {
            a[i] = (low_ir_arg_t){ .is_slice = false, .v = args[i] };
            if (written && i < nwritten && !written[i].is_slice && written[i].v == args[i]) {
                a[i].vlo = written[i].vlo; a[i].vhi = written[i].vhi; a[i].wide = written[i].wide;
            }
        }
        proven_size_t n = nargs - (d->nparams - 1);
        if (n > sizeof sbuf) n = sizeof sbuf;
        for (proven_size_t i = 0; i < n; i++) sbuf[i] = (proven_u8)args[d->nparams - 1 + i];
        a[d->nparams - 1] = (low_ir_arg_t){ .is_slice = true, .bytes = sbuf, .n = n };
        return low_ir_run_argv(ir, op, a, d->nparams, work, diags, NULL, 0);
    }
    if (nargs > VM_LOCALS) { vm_diag(diags, "E-VM-ARITY", "too many arguments"); return out; }
    for (proven_size_t i = 0; i < nargs; i++) {
        a[i] = (low_ir_arg_t){ .is_slice = false, .v = args[i] };
        if (written && i < nwritten && !written[i].is_slice && written[i].v == args[i]) {
            a[i].vlo = written[i].vlo; a[i].vhi = written[i].vhi; a[i].wide = written[i].wide;
        }
    }
    return low_ir_run_argv(ir, op, a, nargs, work, diags, NULL, 0);
}

// ★★ 2026-11-02 (W-20261102-0024) — 위 선언의 몸. 새 벡터는 풀의 다음 칸에 짓는다(벡터 `add` 와 같다).
static bool vm_vec_un(vm_ctx_t *vm, vmv_t *v, char op) {
    if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool (docs/runtime-pools.md)"); return false; }
    const proven_u8 n = vm->vecs[v->box].n, esz = vm->vecs[v->box].esz;
    const bool flt = vm->vecs[v->box].flt, sg = vm->vecs[v->box].sign;
    const proven_u64 emask = esz >= 8 ? ~0ull : ((1ull << (8 * esz)) - 1);
    if (!flt && op == 's') { vm_diag(vm->diags, "E-VM-TYPE", "sqrt is float-only: convert explicitly (float_of / round_to)"); return false; }
    for (proven_u8 k = 0; k < n; k++) {
        proven_u64 x = vm->vecs[v->box].l[k], r;
        if (flt) {
            double d = ir_bits_to_f(x, esz);
            d = op == 'n' ? -d : op == 's' ? sqrt(d) : op == 'a' ? fabs(d) : op == 'f' ? floor(d) : ceil(d);
            r = ir_f_to_bits(d, esz);
        } else if (op == 'n') r = (0 - x) & emask;
        else if (op == 'a') r = (sg && ity_wrap((proven_i64)(x & emask), (proven_u8)(esz * 8), true) < 0) ? (0 - x) & emask : x & emask;
        else r = x & emask;
        vm->vecs[vm->nvec].l[k] = r;
    }
    vm->vecs[vm->nvec].n = n; vm->vecs[vm->nvec].esz = esz;
    vm->vecs[vm->nvec].flt = flt; vm->vecs[vm->nvec].sign = sg;
    *v = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
    return true;
}

// ★ 2026-11-14 (BTS simd_ops) — 정수 레인 하나의 포화 셈(0 add · 1 sub · 2 mul). 네이티브의 lw_vsat1 과 같은 식이다.
static proven_u64 vm_vsat1(int op, proven_u64 x, proven_u64 y, proven_u8 esz, bool sg) {
    const int b = esz * 8; const proven_u64 em = esz >= 8 ? ~0ull : ((1ull << b) - 1);
    x &= em; y &= em;
    if (!sg) {
        proven_u64 r; bool o = op == 0 ? __builtin_add_overflow(x, y, &r) : op == 1 ? __builtin_sub_overflow(x, y, &r) : __builtin_mul_overflow(x, y, &r);
        if (op == 1) return o ? 0 : r;
        return (o || r > em) ? em : r;
    }
    proven_i64 sx = ity_wrap((proven_i64)x, (proven_u8)b, true), sy = ity_wrap((proven_i64)y, (proven_u8)b, true), r;
    bool o = op == 0 ? __builtin_add_overflow(sx, sy, &r) : op == 1 ? __builtin_sub_overflow(sx, sy, &r) : __builtin_mul_overflow(sx, sy, &r);
    const proven_i64 lo = b >= 64 ? INT64_MIN : -((proven_i64)1 << (b - 1)), hi = b >= 64 ? INT64_MAX : ((proven_i64)1 << (b - 1)) - 1;
    if (o) r = (op == 2 ? ((sx < 0) != (sy < 0)) : op == 1 ? (sx < 0) : (sx < 0)) ? lo : hi;
    else r = r < lo ? lo : r > hi ? hi : r;
    return (proven_u64)r & em;
}

static bool vm_vec_binm(vm_ctx_t *vm, vmv_t av, vmv_t bv, int sel, vmv_t *out) {
    const proven_u8 n = vm->vecs[av.box].n, esz = vm->vecs[av.box].esz;
    const bool flt = vm->vecs[av.box].flt, sg = vm->vecs[av.box].sign;
    if (vm->vecs[bv.box].n != n) { vm_diag(vm->diags, "E-VM-TYPE", "vector lane counts differ"); return false; }
    if (vm->vecs[bv.box].flt != flt) { vm_diag(vm->diags, "E-VM-TYPE", "vector lane kinds differ"); return false; }
    if (!flt && (sel == 0 || sel == 3)) { vm_diag(vm->diags, "E-VM-TYPE", "fmod is float-only (use rem/mod for integers)"); return false; }
    if (vm->nvec >= 32) { vm_diag(vm->diags, "E-VM-VIEW", "vector pool exhausted — the VM keeps vectors in a 32-slot pool (docs/runtime-pools.md)"); return false; }
    const proven_u64 emask = esz >= 8 ? ~0ull : ((1ull << (8 * esz)) - 1);
    for (proven_u8 k = 0; k < n; k++) {
        proven_u64 x = vm->vecs[av.box].l[k] & emask, y = vm->vecs[bv.box].l[k] & emask, r;
        if (flt) {
            double a = ir_bits_to_f(x, esz), b = ir_bits_to_f(y, esz);
            double d = sel == 0 ? fmod(a, b) : sel == 1 ? (a < b ? a : b) : sel == 2 ? (a > b ? a : b) : pow(a, b);
            r = ir_f_to_bits(d, esz);
        } else {
            bool lt_ = sg ? ity_wrap((proven_i64)x, (proven_u8)(esz * 8), true) < ity_wrap((proven_i64)y, (proven_u8)(esz * 8), true) : x < y;
            r = sel == 1 ? (lt_ ? x : y) : (lt_ ? y : x);
        }
        vm->vecs[vm->nvec].l[k] = r;
    }
    vm->vecs[vm->nvec].n = n; vm->vecs[vm->nvec].esz = esz;
    vm->vecs[vm->nvec].flt = flt; vm->vecs[vm->nvec].sign = sg;
    *out = (vmv_t){ .tag = VMV_VEC, .box = (proven_i32)vm->nvec++ };
    return true;
}
