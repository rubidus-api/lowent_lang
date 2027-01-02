#ifndef LOW_VM_PRIV_H
#define LOW_VM_PRIV_H
/* low_vm_priv.h — shared internals for low_vm.c and low_vm_loop.c. */
#include "low_mem.h"
#include "low_fmt.h"
#include "proven/fs.h"
#include "low_ir_priv.h"
#include "low_hwm.h"
#include "low_ir.h"
#include "low_arity.h"
#include "low_token.h"
#include "low_diag.h"
#include "low_blake3.h"
#include "low_smt.h"
#include <time.h>
#include <poll.h>
#include <limits.h>
#include <stdarg.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include "proven_sys_random.h"
#include "proven_sys_time.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <termios.h>
#include <spawn.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <ucontext.h>

extern char **environ;
#define VM_MAXPROC 32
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
    proven_size_t  *hpown, hpfloor;                               // RFC-0193 C — 자기 자리를 가진 큰 조각이 쓰는 바이트(0 = 나눠 쓰는 청크) · 늘려도 되는 첫 청크
    proven_u8     **hpch;    proven_size_t *hpcap, *hpbase;       // 힙 청크 · 크기 · 논리 시작
    proven_u8      *rlast[2];                                     // 뿌리마다 마지막에 준 조각의 시작(없으면 NULL) — RFC-0193 A
    proven_size_t   hpn, hpmax, hpcur, hpoff;                    // 잡은 수 · 표 용량 · 지금 청크 · 그 안 오프셋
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
    struct gthr_s { ucontext_t *ctx;   /* 스택 덩이의 맨 앞에 산다 — ucontext 는 자기 안을 가리키므로 늘어나는 표에 두면 안 된다(2026-12-28) */
        proven_i32 box; proven_u16 handler; proven_u8 nargs;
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

#define VM_RECV(vm, v) ((v).box >= 0 ? &(vm)->recs[(v).box] : (vmrec_t *)(void *)(v).p)
typedef struct vm_act {
    struct vm_act      *parent;   // 호출자 프레임(NULL=이 드라이버의 진입). 자유 리스트도 이걸 잇는다.
    const low_ir_def_t *d;        // 실행 중인 op
    unsigned            pc;       // 다음 명령 위치(suspend/resume)
    proven_size_t       at;       // RFC-0187 M3 — 지금 실행 중인 명령(멈추면 그 줄을 진단에 싣는다)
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

static inline bool vm_mbox_full(const vm_ctx_t *vm) { return vm->nmbox >= VM_MBOX; }
static inline bool vm_mbox_ready(const vm_ctx_t *vm, proven_size_t i) {
    proven_i32 box = vm->mbox[i].box;
    if (box < 0 || (proven_size_t)box >= VM_MAXREC) return true;
    return !vm->mb_busy[box] && vm->mb_hb[box] == i + 1;
}
static inline vmv_t vmv_int(proven_i64 x) { return (vmv_t){ .tag = VMV_INT, .i = x }; }
#if defined(__SIZEOF_INT128__)
typedef unsigned __int128 vm_u128; typedef __int128 vm_i128;
static_assert(sizeof(proven_size_t) >= 8, "the upper half of a 128-bit integer lives in the 64-bit size slot");
static inline vmv_t vmv_w(vm_u128 v) { return (vmv_t){ .tag = VMV_INT, .i = (proven_i64)(proven_u64)v, .n = (proven_size_t)(proven_u64)(v >> 64) }; }
static inline vm_u128 vmv_wv(vmv_t v) { return ((vm_u128)(proven_u64)v.n << 64) | (proven_u64)v.i; }
static inline void vm_put16(proven_u8 *p, vmv_t v, bool be) { vm_u128 x = vmv_wv(v); for (int k = 0; k < 16; k++) p[be ? 15 - k : k] = (proven_u8)(x >> (8 * k)); }
static inline vmv_t vm_get16(const proven_u8 *p, bool be) { vm_u128 x = 0; for (int k = 16; k-- > 0; ) x = (x << 8) | p[be ? 15 - k : k]; return vmv_w(x); }
static inline int vm_fmt128(char *out, proven_size_t cap, vm_u128 u, bool sgnd) {
    bool ng = sgnd && (vm_i128)u < 0; if (ng) u = (vm_u128)0 - u;
    char t[48]; int q = 47; t[q] = 0; do { t[--q] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);
    if (ng) t[--q] = '-';
    return low_bfmt(out, cap, "{}", proven_arg_cstr(t + q));
}
#endif
static inline double vmv_f(vmv_t v) { double d; memcpy(&d, &v.i, 8); return d; }
static inline vmv_t vmv_flt(double d) { vmv_t v = { .tag = VMV_FLT }; memcpy(&v.i, &d, 8); return v; }
static inline double lw_round_half_away(double x) { return round(x); }
static inline bool vm_rec_room(vmrec_t *r, proven_size_t n) {
    if (n <= VM_RECF_IN || n - VM_RECF_IN <= r->xcap) return true;
    const proven_size_t nc = n - VM_RECF_IN;
    vmv_t *nx = low_try_realloc(r->xf, r->xcap * sizeof *nx, nc * sizeof *nx);
    if (!nx) return false;
    r->xf = nx; r->xcap = nc;
    return true;
}

/* low_vm.c */

long long vm_proc_spawn(const unsigned char *p, size_t n);
long long vm_proc_read(long long h, unsigned char *dst, size_t n);
int vm_proc_poll(long long h, unsigned long long *out);
int vm_proc_wait(long long h, unsigned long long *out);
long long vm_proc_wait_any(const unsigned char *hs, size_t n, unsigned long long ms);
int vm_proc_kill(long long h);
proven_size_t vm_mbox_push(vm_ctx_t *vm, proven_i32 box);
void vm_rec_rewind(vm_ctx_t *vm, proven_size_t wm);
void vm_mbox_take(vm_ctx_t *vm, proven_size_t i);
vmbstk_t *bstk_find(vmframe_t *fr, proven_u8 slot, bool create);
void bstk_owner_read(vmframe_t *fr, proven_u8 slot);
void bstk_owner_write(vmframe_t *fr, proven_u8 slot);
bool bstk_use(vmframe_t *fr, proven_u8 slot, proven_u32 tag, bool write);
const proven_u8 *vm_rel_bytes(const low_ir_t *ir, proven_size_t si);
proven_u8 *vm_root_take(vm_ctx_t *vm, int root, proven_size_t n);
proven_u8 *vm_root_grow(vm_ctx_t *vm, int root, const proven_u8 *p, proven_size_t oldn, proven_size_t n);
proven_size_t vm_root_mark(const vm_ctx_t *vm, int root);
bool vm_root_reset(vm_ctx_t *vm, int root, proven_size_t to);
bool ity_fits(proven_i64 r, proven_u8 bits, bool sign);
proven_u64 vm_f2wrap(double d);
proven_i64 ity_wrap(proven_i64 r, proven_u8 bits, bool sign);
proven_i64 ity_sat(proven_i64 r, proven_u8 bits, bool sign);
void vm_diag(proven_array_t *diags, const char *code, const char *msg);
// RFC-0187 M3 — `msg: index 5, length 3` 처럼 값을 붙여 낸다.
void vm_diag_bounds(proven_array_t *diags, const char *code, const char *msg, long long index, unsigned long long len);
void vm_diag_range(proven_array_t *diags, const char *code, const char *msg, long long lo, long long hi, unsigned long long len);
void vm_diag_cast(proven_array_t *diags, const char *code, const char *msg, vmv_t v, bool uns, unsigned bits, bool sign);
vmv_t vm_through(vm_ctx_t *vm, vmv_t v, bool write, bool *ok);
proven_i32 vm_mk_arr(vm_ctx_t *vm, proven_size_t mk);
bool vm_mk_is_value(const vm_ctx_t *vm, proven_size_t mk);
bool vm_rec_new(vm_ctx_t *vm, vm_win *w, vmrec_t **out, vmv_t *hv);
bool vm_rec_clone_w(vm_ctx_t *vm, vmv_t *v, int depth, vm_win *w);
bool vm_promote(vm_ctx_t *vm, vmv_t *v);
bool vm_in_win(const vm_win *w, vmv_t v);
bool vm_fw_take(vm_ctx_t *vm, vm_win *w, vmv_t *v);
bool vm_fw_keep(vm_ctx_t *vm, vm_win *w, vmv_t target, vmv_t *v);
const low_ir_sfield_t *vm_arr_field(const vm_ctx_t *vm, proven_i32 sx, proven_u8str_view_t name);
bool vm_en_tonum(const low_ir_t *ir, const low_ir_sfield_t *sf, proven_u64 *x);
bool vm_en_tovi(const low_ir_t *ir, const low_ir_sfield_t *sf, proven_u64 *x);
bool vm_arr_copy(vm_ctx_t *vm, const low_ir_sfield_t *sf, vmv_t v, proven_u8 *dst);
vmv_t vm_arr_view(const low_ir_sfield_t *sf, proven_u8 *p);
bool vm_rec_arrays(vm_ctx_t *vm, vmrec_t *r);
void vm_pool_gc(vm_ctx_t *vm, const vm_act *a);
void vm_fw_gc(vm_act *a);
bool vm_encode_into(vm_ctx_t *vm, vmv_t v, const low_ir_struct_t *s, proven_u8 *outb);
bool vm_actor_exec(vm_ctx_t *vm, const low_ir_def_t *h, const vmv_t *cargs, vmv_t *rv, unsigned depth);
bool vm_actor_busy(const vm_ctx_t *vm, proven_i32 box);
void vm_actor_wake(vm_ctx_t *vm, proven_i32 box);
bool vm_gsched(vm_ctx_t *vm, unsigned base_depth);
bool vm_is_w128(const low_ir_ins_t *in);
int vm_w128_step(vm_ctx_t *vm, const low_ir_ins_t *in, vmv_t *stack, proven_size_t *spp);
bool vm_vec_un(vm_ctx_t *vm, vmv_t *v, char op);
proven_u64 vm_vsat1(int op, proven_u64 x, proven_u64 y, proven_u8 esz, bool sg);
bool vm_vec_binm(vm_ctx_t *vm, vmv_t av, vmv_t bv, int sel, vmv_t *out);

/* low_vm_loop.c */
bool vm_loop(vm_ctx_t *vm, vm_act *a, vmv_t *ret, int *outcome,
             const low_ir_def_t **out_callee, vmv_t *out_cargs);

extern bool g_vm_mute;   // low_ir_mute_output — 쓴 글을 버린다
#endif /* LOW_VM_PRIV_H */
