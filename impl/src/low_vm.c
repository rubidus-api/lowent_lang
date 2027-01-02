// low_vm.c — VM pools, GC, records, actors, green threads, renderer, and runner API (see low_vm_priv.h).
#include "low_vm_priv.h"

#ifdef __linux__
extern long syscall(long, ...);   // 엄격한 C23 에서는 unistd.h 가 선언하지 않는다
#endif
static struct { int used; pid_t pid; int fd; int pfd; int done; unsigned long long status; } vm_procs[VM_MAXPROC];
static unsigned long long vm_proc_status_of(int st) {
    if (WIFEXITED(st)) return (unsigned long long)WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return (1ull << 32) | (unsigned long long)WTERMSIG(st);
    return 1ull << 32;
}
long long vm_proc_spawn(const unsigned char *p, size_t n) {
    if (n == 0 || p[0] == 0) return -1;
    int slot = 0; while (slot < VM_MAXPROC && vm_procs[slot].used) slot++;
    if (slot >= VM_MAXPROC) return -1;
    char *buf = (char *)low_try_alloc(n + 1); if (!buf) return -1;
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
long long vm_proc_read(long long h, unsigned char *dst, size_t n) {
    if (!vm_proc_ok(h) || vm_procs[h].fd < 0) return -1;
    if (n == 0) return 0;
    ssize_t r; do r = read(vm_procs[h].fd, dst, n); while (r < 0 && errno == EINTR);   // 끼어든 신호는 «지금은 없다» 가 아니다
    if (r > 0) return (long long)r;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    return -1;
}
int vm_proc_poll(long long h, unsigned long long *out) {
    if (!vm_proc_ok(h)) return -1;
    if (!vm_procs[h].done) {
        int st = 0; pid_t r = waitpid(vm_procs[h].pid, &st, WNOHANG);
        if (r == 0) return 0;
        vm_procs[h].done = 1; vm_procs[h].status = (r < 0) ? (1ull << 32) : vm_proc_status_of(st);
    }
    *out = vm_procs[h].status; return 1;
}
int vm_proc_wait(long long h, unsigned long long *out) {
    if (!vm_proc_ok(h)) return -1;
    if (!vm_procs[h].done) {
        int st = 0; pid_t r;
        do { r = waitpid(vm_procs[h].pid, &st, 0); } while (r < 0 && errno == EINTR);
        vm_procs[h].status = (r < 0) ? (1ull << 32) : vm_proc_status_of(st);
        vm_procs[h].done = 1;
    }
    *out = vm_procs[h].status;
    if (vm_procs[h].fd >= 0) close(vm_procs[h].fd);
    if (vm_procs[h].pfd > 0) close(vm_procs[h].pfd - 1);
    vm_procs[h].used = 0; vm_procs[h].fd = -1; vm_procs[h].pfd = 0;
    return 1;
}
// 리눅스는 자식마다 `pidfd`(끝나면 읽을 수 있게 되는 번호)를 열어 한꺼번에 기다린다. 없는 커널 · 다른 POSIX 는 1 ms 마다 묻는다.
//   신호(SIGCHLD)를 쓰지 않는 까닭: 처리기는 프로세스에 하나라 그 프로그램의 것과 부딪치고, 스레드가 여럿이면 다른 스레드가 받아 간다.
static long long vm_proc_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
long long vm_proc_wait_any(const unsigned char *hs, size_t n, unsigned long long ms) {
    const long long t0 = vm_proc_ms();
    for (;;) {
        struct pollfd pf[VM_MAXPROC]; int np = 0, live = 0, blind = 0; unsigned long long seen = 0;
        for (size_t i = 0; i < n; i++) {
            long long h; memcpy(&h, hs + i * 8, 8);
            if (!vm_proc_ok(h) || (seen >> h & 1u)) continue;
            unsigned long long s;
            live = 1; seen |= 1ull << h;
            if (vm_proc_poll(h, &s) == 1) return (long long)i;
#ifdef __linux__
            if (vm_procs[h].pfd == 0) { const long f = syscall(434, (long)vm_procs[h].pid, 0L); vm_procs[h].pfd = f < 0 ? -1 : (int)f + 1; }
#else
            vm_procs[h].pfd = -1;
#endif
            if (vm_procs[h].pfd < 0) blind = 1;
            else { pf[np].fd = vm_procs[h].pfd - 1; pf[np].events = POLLIN; pf[np].revents = 0; np++; }
        }
        if (!live) return -1;
        const unsigned long long gone = (unsigned long long)(vm_proc_ms() - t0);
        if (gone >= ms) return -1;
        const unsigned long long left = ms - gone;
        (void)poll(pf, (nfds_t)np, blind ? 1 : left > 0x7fffffffull ? 0x7fffffff : (int)left);
    }
}
int vm_proc_kill(long long h) {
    if (!vm_proc_ok(h)) return 0;
    if (vm_procs[h].done) return 1;
    return kill(vm_procs[h].pid, SIGKILL) == 0 || errno == ESRCH;
}

proven_size_t vm_mbox_push(vm_ctx_t *vm, proven_i32 box) {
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
void vm_rec_rewind(vm_ctx_t *vm, proven_size_t wm) {
    proven_size_t n = vm->nrecs;
    while (n > wm && n <= VM_MAXREC && !vm->mb_nq[n - 1] && !vm->mb_busy[n - 1] && !vm->mb_sync[n - 1]) n--;
    vm->nrecs = n;
}
void vm_mbox_take(vm_ctx_t *vm, proven_size_t i) {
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

// ── borrow-stack helpers (dynamic EXCL) ───────────────────────────────────────
vmbstk_t *bstk_find(vmframe_t *fr, proven_u8 slot, bool create) {
    for (proven_u8 i = 0; i < fr->nbstk; i++)
        if (fr->bstk[i].slot == slot) return &fr->bstk[i];
    if (!create || fr->nbstk >= VM_BSTK_SLOTS) return NULL;
    vmbstk_t *b = &fr->bstk[fr->nbstk++];
    b->slot = slot; b->n = 0;
    return b;
}
// owner read of a slot: unique (mut) borrows are invalidated, shared survive
void bstk_owner_read(vmframe_t *fr, proven_u8 slot) {
    vmbstk_t *b = bstk_find(fr, slot, false);
    if (!b) return;
    proven_u8 w = 0;
    for (proven_u8 i = 0; i < b->n; i++)
        if (!(b->tags[i] & VM_BTAG_MUT)) b->tags[w++] = b->tags[i];
    b->n = w;
}
// owner write (rebind): every outstanding borrow is invalidated
void bstk_owner_write(vmframe_t *fr, proven_u8 slot) {
    vmbstk_t *b = bstk_find(fr, slot, false);
    if (b) b->n = 0;
}
// use of a borrow: its tag must still be on the stack; a WRITE through it also
// invalidates everything pushed above it (they were derived later)
bool bstk_use(vmframe_t *fr, proven_u8 slot, proven_u32 tag, bool write) {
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


// ★★ RFC-0193 C — 큰 조각이 갖는 자기 자리(규칙은 low_ir.h 의 LOW_HEAP_BIG). 네이티브의 `lw_own_*` 과 같은 답을 내야 한다.
#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#endif
#if !defined(MAP_ANONYMOUS) && defined(MAP_ANON)
#define MAP_ANONYMOUS MAP_ANON
#endif
static proven_u8 *vm_own_new(proven_size_t cap) {
#if defined(MAP_ANONYMOUS) && UINTPTR_MAX > 0xffffffffu
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
    void *p = mmap(NULL, cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : (proven_u8 *)p;
#else
    (void)cap; return NULL;
#endif
}
static void vm_hp_drop(vm_ctx_t *vm, proven_size_t i) {
#if defined(MAP_ANONYMOUS) && UINTPTR_MAX > 0xffffffffu
    if (vm->hpown[i]) { munmap(vm->hpch[i], vm->hpcap[i]); return; }
#endif
    low_free(vm->hpch[i]);
}
// ★★★★ **뿌리에서 n 바이트** (RFC-0112 D3). 못 주면 NULL — 부르는 쪽이 `none` 을 낸다.
static proven_u8 *vm_root_take_(vm_ctx_t *vm, int root, proven_size_t n) {
    if (root == 0) {
        if (!vm->fixmem) {                      // 첫 호출 — 이 실행의 창 크기로 잡는다
            vm->fixcap = low_ir_fixed_bytes();
            vm->fixmem = (proven_u8 *)low_try_zalloc(vm->fixcap ? vm->fixcap : 1, 1);
            if (!vm->fixmem) return NULL;
        }
        if (n > vm->fixcap - vm->fixn) return NULL;
        proven_u8 *p = vm->fixmem + vm->fixn; vm->fixn += n;
        memset(p, 0, n); return p;
    }
    if (low_ir_target()->no_heap) return NULL;   // ★ 프리스탠딩엔 자라는 뿌리가 없다
    const bool big = n >= LOW_HEAP_BIG && UINTPTR_MAX > 0xffffffffu;
    if (vm->hpn && n <= (vm->hpown[vm->hpcur] ? 0 : vm->hpcap[vm->hpcur] - vm->hpoff)) {
        proven_u8 *p = vm->hpch[vm->hpcur] + vm->hpoff; vm->hpoff += n;
        memset(p, 0, n); return p;
    }
    // 되감은 뒤라면 이미 잡아 둔 다음 청크부터 다시 쓴다
    if (vm->hpcur + 1 < vm->hpn && n <= vm->hpcap[vm->hpcur + 1] && (vm->hpown[vm->hpcur + 1] != 0) == big) {
        vm->hpcur++; vm->hpoff = n; if (big) vm->hpown[vm->hpcur] = n;
        memset(vm->hpch[vm->hpcur], 0, n); return vm->hpch[vm->hpcur];
    }
    if (vm->hpn == vm->hpmax) {
        proven_size_t nm = vm->hpmax ? vm->hpmax * 2 : 16;
        proven_u8 **c2 = (proven_u8 **)low_try_realloc(vm->hpch, vm->hpmax * sizeof *c2, nm * sizeof *c2);   // ★ W-20261112-0207 — proven 힙
        if (!c2) return NULL;
        vm->hpch = c2;
        proven_size_t *k2 = (proven_size_t *)low_try_realloc(vm->hpcap, vm->hpmax * sizeof *k2, nm * sizeof *k2);
        if (!k2) return NULL;
        vm->hpcap = k2;
        proven_size_t *b2 = (proven_size_t *)low_try_realloc(vm->hpbase, vm->hpmax * sizeof *b2, nm * sizeof *b2);
        if (!b2) return NULL;
        vm->hpbase = b2;
        proven_size_t *o2 = (proven_size_t *)low_try_realloc(vm->hpown, vm->hpmax * sizeof *o2, nm * sizeof *o2);
        if (!o2) return NULL;
        vm->hpown = o2;
        vm->hpmax = nm;
    }
    // ★ 되감긴 뒤의 남은 청크는 요청보다 작아서 못 쓴 것이다 — 뒤에 잇는다(순서는 논리 위치가 정한다).
    // ★ 크기 규칙은 네이티브(`lw_heap_more`)와 **글자까지 같아야** 한다 — `grow_bytes` 의 답이 청크에 자리가 있는지에 달렸다(RFC-0193 A).
    const proven_size_t cbase = vm->hpn ? vm->hpbase[vm->hpcur] + vm->hpcap[vm->hpcur] : 0;
    proven_size_t want = 0, own = 0;
    proven_u8 *blk = NULL;
    if (big && n <= (proven_size_t)-1 / LOW_HEAP_BIG_ROOM && (blk = vm_own_new(want = n * LOW_HEAP_BIG_ROOM)) != NULL) own = n;
    if (!blk) { want = LOW_HEAP_CHUNK_FOR(cbase, n); blk = (proven_u8 *)low_try_alloc(want); }
    if (!blk && want > n) { want = n; blk = (proven_u8 *)low_try_alloc(want ? want : 1); }
    if (!blk) return NULL;
    // 지금 청크 뒤의 (작아서 못 쓴) 청크들은 버린다 — 논리 위치가 단조로워야 되감기가 선다.
    for (proven_size_t i = vm->hpcur + 1; i < vm->hpn; i++) vm_hp_drop(vm, i);
    proven_size_t i = vm->hpn ? vm->hpcur + 1 : 0;
    vm->hpch[i] = blk; vm->hpcap[i] = want; vm->hpown[i] = own;
    vm->hpbase[i] = i ? vm->hpbase[i - 1] + vm->hpcap[i - 1] : 0;
    vm->hpn = i + 1; vm->hpcur = i; vm->hpoff = n;
    if (!own) memset(blk, 0, n);
    return blk;
}
proven_u8 *vm_root_take(vm_ctx_t *vm, int root, proven_size_t n) {
    proven_u8 *p = vm_root_take_(vm, root, n);
    if (p) vm->rlast[root != 0] = p;
    return p;
}
// ★ RFC-0193 A — 그 뿌리가 **마지막에 준 조각**이고 자리가 있으면 제자리에서 늘린다. 아니면 NULL(부르는 쪽이 none 을 낸다).
//   영역을 열거나 닫으면 «마지막» 이 지워진다: 안쪽 영역에서 바깥 조각을 늘리면 그 영역의 끝이 늘어난 자리를 걷는다.
proven_u8 *vm_root_grow(vm_ctx_t *vm, int root, const proven_u8 *p, proven_size_t oldn, proven_size_t n) {
    proven_u8 *last = vm->rlast[root != 0];
    if (n < oldn) return NULL;
    if (root != 0 && oldn >= LOW_HEAP_BIG)
        for (proven_size_t k = vm->hpn ? vm->hpcur + 1 : 0; k-- > vm->hpfloor; )
            if (vm->hpown[k] && vm->hpch[k] == p) {
                if (vm->hpown[k] != oldn || n > vm->hpcap[k]) return NULL;
                memset(vm->hpch[k] + oldn, 0, n - oldn); vm->hpown[k] = n;
                if (k == vm->hpcur) vm->hpoff = n;
                return vm->hpch[k];
            }
    if (!last || last != p) return NULL;
    proven_u8 *base = root == 0 ? vm->fixmem : vm->hpch[vm->hpcur];
    proven_size_t *cur = root == 0 ? &vm->fixn : &vm->hpoff;
    const proven_size_t cap = root == 0 ? vm->fixcap : vm->hpown[vm->hpcur] ? vm->hpoff : vm->hpcap[vm->hpcur];
    if ((proven_size_t)(last - base) + oldn != *cur || n - oldn > cap - *cur) return NULL;
    memset(base + *cur, 0, n - oldn); *cur += n - oldn;
    return last;
}
proven_size_t vm_root_mark(const vm_ctx_t *vm, int root) {
    if (root == 0) return vm->fixn;
    return vm->hpn ? vm->hpbase[vm->hpcur] + vm->hpoff : 0;
}
// ★ 논리 위치 `to` 로 되돌린다(`region` 블록의 끝). 청크는 **버리지 않는다** — 다시 쓴다.
bool vm_root_reset(vm_ctx_t *vm, int root, proven_size_t to) {
    if (to > vm_root_mark(vm, root)) return false;
    vm->rlast[root != 0] = NULL;
    if (root == 0) { vm->fixn = to; return true; }
    for (proven_size_t i = vm->hpn; i-- > 0; )
        if (to > vm->hpbase[i] || (to == vm->hpbase[i] && (!vm->hpown[i] || !i))) { vm->hpcur = i; vm->hpoff = to - vm->hpbase[i]; vm->hpfloor = i + 1; return true; }
    vm->hpcur = 0; vm->hpoff = 0; vm->hpfloor = 0; return true;
}
static void vm_roots_free(vm_ctx_t *vm) {
    low_free(vm->fixmem);
    for (proven_size_t i = 0; i < vm->hpn; i++) vm_hp_drop(vm, i);
    low_free(vm->hpch); low_free(vm->hpcap); low_free(vm->hpbase); low_free(vm->hpown);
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
bool vm_vec_un(vm_ctx_t *vm, vmv_t *v, char op);
bool vm_vec_binm(vm_ctx_t *vm, vmv_t av, vmv_t bv, int sel, vmv_t *out);
proven_u64 vm_vsat1(int op, proven_u64 x, proven_u64 y, proven_u8 esz, bool sg);

proven_i64 ity_lo(proven_u8 bits, bool sign) {
    if (!sign) return 0;
    return bits >= 64 ? INT64_MIN : -((proven_i64)1 << (bits - 1));
}
proven_i64 ity_hi(proven_u8 bits, bool sign) {
    if (bits >= 64) return sign ? INT64_MAX : -1;   // 무부호 64: 비트패턴 전체(아래 fits 가 처리)
    return sign ? ((proven_i64)1 << (bits - 1)) - 1 : ((proven_i64)1 << bits) - 1;
}
// 수학적 결과 r 이 (bits, sign) 에 표현 가능한가. 64비트 무부호는 전체 비트패턴이 유효하다.
bool ity_fits(proven_i64 r, proven_u8 bits, bool sign) {
    if (bits >= 64) return sign ? true : true;      // 64비트는 래핑 전 값이 이미 64비트
    return r >= ity_lo(bits, sign) && r <= ity_hi(bits, sign);
}
// ★ W-20261115-0229 D1 (정본 §6.2.16 (1a-2)) — `narrow_wrap` 의 부동 원천: 소수부를 버린 참값을 2^64 로 나눈 나머지(정확히).
//   전엔 2^64 이상 · −2^63 미만을 끝값에 붙인 뒤 감았다 — 1e30 이 u8 에서 255 가 됐다(참값 1e30 mod 256 = 0). NaN · 무한대는 0.
//   비트에서 바로 센다: |t| ≥ 2^53 이면 t = M × 2^E(정수 M < 2^53) 이고 나머지는 (M << E) 의 아래 64 비트다. 네이티브의 lw_f2wrap 과 같은 식.
proven_u64 vm_f2wrap(double d) {
    if (!(d == d) || d - d != 0.0) return 0;                 // NaN · ±무한대
    proven_u64 b; memcpy(&b, &d, sizeof b);
    int ex = (int)((b >> 52) & 0x7ff);
    if (ex < 1023) return 0;                                 // |d| < 1 — 버리면 0
    proven_u64 m = (b & 0xfffffffffffffull) | 0x10000000000000ull;
    int sh = ex - 1075;                                      // d = m × 2^sh
    proven_u64 r = sh >= 64 ? 0 : sh >= 0 ? m << sh : m >> -sh;
    return (b >> 63) ? (proven_u64)0 - r : r;
}
proven_i64 ity_wrap(proven_i64 r, proven_u8 bits, bool sign) {
    if (bits >= 64) return r;
    proven_u64 m = ((proven_u64)1 << bits) - 1;
    proven_u64 v = (proven_u64)r & m;
    if (sign && (v & ((proven_u64)1 << (bits - 1)))) return (proven_i64)(v | ~m);   // 부호 확장
    return (proven_i64)v;
}
proven_i64 ity_sat(proven_i64 r, proven_u8 bits, bool sign) {
    if (bits >= 64) return r;
    proven_i64 lo = ity_lo(bits, sign), hi = ity_hi(bits, sign);
    return r < lo ? lo : (r > hi ? hi : r);
}

void vm_diag(proven_array_t *diags, const char *code, const char *msg) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = msg, .line = 0, .col = 0 };
    (void)proven_array_push(diags, &d);
}
void vm_diag_bounds(proven_array_t *diags, const char *code, const char *msg, long long index, unsigned long long len) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = NULL };
    low_bfmt(d.detail, sizeof d.detail, "{}: index {}, length {}", proven_arg_cstr(msg), PROVEN_ARG(index), PROVEN_ARG(len));
    (void)proven_array_push(diags, &d);
}
void vm_diag_range(proven_array_t *diags, const char *code, const char *msg, long long lo, long long hi, unsigned long long len) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = NULL };
    low_bfmt(d.detail, sizeof d.detail, "{}: from {} to {}, length {}", proven_arg_cstr(msg), PROVEN_ARG(lo), PROVEN_ARG(hi), PROVEN_ARG(len));
    (void)proven_array_push(diags, &d);
}
void vm_diag_cast(proven_array_t *diags, const char *code, const char *msg, vmv_t v, bool uns, unsigned bits, bool sign) {
    low_diag_t d = { .sev = LOW_SEV_ERROR, .code = code, .msg = NULL };
    char val[64]; val[0] = 0;
    if (v.tag == VMV_FLT) low_bfmt(val, sizeof val, "{:g}", PROVEN_ARG(vmv_f(v)));
    else if (uns) low_bfmt(val, sizeof val, "{}", PROVEN_ARG((unsigned long long)v.i));
    else low_bfmt(val, sizeof val, "{}", PROVEN_ARG((long long)v.i));
    low_bfmt(d.detail, sizeof d.detail, "{}: value {}, target {}{}", proven_arg_cstr(msg), proven_arg_cstr(val),
             proven_arg_cstr(low_int_bytes(bits) * 8u != bits ? "bits " : sign ? "i" : "u"), PROVEN_ARG(bits));
    (void)proven_array_push(diags, &d);
}
// RFC-0187 M3 (§6.3 1) — 실행 중이던 명령의 줄과 op 이름을, 아직 자리가 없는 진단에 싣는다. 줄을 모르면 그대로 0 이다.
static bool vm_in_contract(const vm_act *a) {
    for (; a; a = a->parent) if (a->at < a->d->ncode && a->d->code[a->at].gct) return true;
    return false;
}
static void vm_place(const vm_ctx_t *vm, proven_size_t from, const vm_act *top) {
    const low_ir_def_t *d = top->d; const proven_size_t at = top->at;
    const bool ct = vm_in_contract(top);
    if (at >= d->ncode || !d->code[at].line) return;
    const low_ir_ins_t *in = &d->code[at];
    for (proven_size_t k = from; k < vm->diags->len; k++) {
        low_diag_t *g = (low_diag_t *)vm->diags->data + k;
        if (g->line || g->sev != LOW_SEV_ERROR) continue;
        // 정본 §6.4.7 (3) — `release_safe` 에서 깨진 계약은 짧은 고정 문구 그대로다
        if (!low_ir_mode_names_contracts() && strcmp(g->code, "E-VM-CONTRACT") == 0) continue;
        g->line = in->line;
        if (in->fileid && (proven_size_t)in->fileid < vm->ir->nfiles) g->file = vm->ir->files[in->fileid];
        if (d->is_test) continue;   // test 이름은 `[FAIL] 이름` 줄이 이미 말한다
        char buf[sizeof g->detail];
        low_bfmt(buf, sizeof buf, "{} — in op `{}`{}", proven_arg_cstr(low_diag_text(g)),
                 low_sv((const char *)d->name.ptr, (int)d->name.size),
                 proven_arg_cstr(ct && strcmp(g->code, "E-VM-CONTRACT") != 0 ? ", while evaluating a contract" : ""));
        memcpy(g->detail, buf, sizeof buf);
        g->msg = NULL;
    }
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
vmv_t vm_through(vm_ctx_t *vm, vmv_t v, bool write, bool *ok) {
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
    else { a = low_try_alloc(sizeof *a); if (a) { a->lbuf = NULL; a->lbuf_cap = 0; a->win.r = NULL; a->win.n = 0; a->win.cap = 0; a->wcap_alloc = 0; } }
    return a;
}
// ★ T2b-2 — 이 op 의 틀 안 나열 자리를 담을 만큼 버퍼를 늘린다(줄이지 않는다 — 다음 호출이 되쓴다).
static bool act_lbuf(vm_act *a, const low_ir_def_t *d) {
    if (d->lbuf_size <= a->lbuf_cap) return true;
    proven_u8 *nb = low_try_realloc(a->lbuf, a->lbuf_cap, d->lbuf_size);   // ★ W-20261112-0207 — proven 힙
    if (!nb) return false;
    a->lbuf = nb; a->lbuf_cap = d->lbuf_size;
    return true;
}
static void act_free(vm_act *a) { a->parent = g_act_free; g_act_free = a; }
// ★ RFC-0132 P4e — 이 op 의 틀 창을 연다(칸은 비어 있다 · 칸의 배열 바이트 버퍼는 자리와 함께 되쓰인다).
static bool act_win(vm_act *a, const low_ir_def_t *d) {
    if (d->nwin > a->wcap_alloc) {
        vmrec_t *nr = low_try_realloc(a->win.r, sizeof *nr * a->wcap_alloc, sizeof *nr * d->nwin);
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
proven_i32 vm_mk_arr(vm_ctx_t *vm, proven_size_t mk) {
    if (!vm->mkarr) {
        vm->mkarr = low_alloc(sizeof(proven_i32) * (vm->ir->nmakes ? vm->ir->nmakes : 1));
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
bool vm_mk_is_value(const vm_ctx_t *vm, proven_size_t mk) {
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
bool vm_rec_arrays(vm_ctx_t *vm, vmrec_t *r);
// 안에 든 값 레코드를 새 자리로 베낀다(그 안의 레코드·배열 칸 바이트까지). 부른 쪽의 칸 값을 새 손잡이로 바꾼다.
// ★ RFC-0132 P4e — 창(w)에 자리가 있으면 거기, 없으면 풀. 손잡이를 *hv 에 적는다(풀이 찼으면 false — 진단은 부른 쪽).
bool vm_rec_new(vm_ctx_t *vm, vm_win *w, vmrec_t **out, vmv_t *hv) {
    *hv = (vmv_t){ .tag = VMV_REC };
    if (w && w->n < w->cap) { vmrec_t *r = &w->r[w->n++]; *out = r; hv->box = -1; hv->p = (const proven_u8 *)(void *)r; return true; }
    if (vm->nrecs >= VM_MAXREC) return false;
    hv->box = (proven_i32)vm->nrecs; *out = &vm->recs[vm->nrecs++]; return true;
}
bool vm_in_win(const vm_win *w, vmv_t v) {
    if (!w || !w->r || v.tag != VMV_REC || v.box >= 0) return false;
    const vmrec_t *r = (const vmrec_t *)(const void *)v.p; return r >= w->r && r < w->r + w->n;
}
bool vm_rec_clone_w(vm_ctx_t *vm, vmv_t *v, int depth, vm_win *w) {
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
// ★ RFC-0132 P4e — 나가는 길에서 풀로 올린다 · 돌려줄 때 되튐 창으로 · 받는 쪽이 제 창(없으면 풀)으로 · 남의 레코드 칸에 쓸 때.
bool vm_promote(vm_ctx_t *vm, vmv_t *v) { return (v->tag == VMV_REC && v->box < 0) ? vm_rec_clone_w(vm, v, 1, NULL) : true; }
static bool vm_fw_ret(vm_ctx_t *vm, vm_win *w, vmv_t *v) {
    if (!vm_in_win(w, *v)) return true;
    if (!vm->bnw.r) { vm->bnw.r = vm->bnr; vm->bnw.cap = 17; }
    vm->bnw.n = 0; return vm_rec_clone_w(vm, v, 1, &vm->bnw);
}
bool vm_fw_take(vm_ctx_t *vm, vm_win *w, vmv_t *v) { return vm_in_win(&vm->bnw, *v) ? vm_rec_clone_w(vm, v, 1, w) : true; }
bool vm_fw_keep(vm_ctx_t *vm, vm_win *w, vmv_t target, vmv_t *v) {
    if (target.tag == VMV_REC && target.box < 0 && vm_in_win(w, target)) return true;
    if (v->tag == VMV_VEC && target.tag == VMV_REC && target.box < 0) vm->vec_pinned = true;
    return vm_promote(vm, v);
}
const low_ir_sfield_t *vm_arr_field(const vm_ctx_t *vm, proven_i32 sx, proven_u8str_view_t name) {
    if (sx < 0) return NULL;
    const low_ir_struct_t *st = &vm->ir->structs[sx];
    for (proven_size_t q = 0; q < st->nf; q++) if (st->f[q].arrn && proven_u8str_view_eq(st->f[q].name, name)) return &st->f[q];
    return NULL;
}
// 값 v 의 바이트를 dst 에 베낀다 — 길이가 칸의 길이와 꼭 같아야 한다.
// ★ RFC-0150 §8-31 — 폭을 적은 열거의 칸: 바이트에는 갈래의 **번호**, 값에는 단위 전체의 **순번**. 이 두 함수가 그 경계다.
//   열거 칸이 아니면(ename 이 비면) 그대로 돌려준다. 짝이 없으면 false — 부르는 쪽이 멈춘다.
bool vm_en_tonum(const low_ir_t *ir, const low_ir_sfield_t *sf, proven_u64 *x) {
    if (!sf->ename.size) return true;
    for (proven_u16 q = sf->elo; q < sf->ehi; q++) if ((proven_u64)ir->enum_tab_vi[q] == *x) { *x = (proven_u64)ir->enum_tab_num[q]; return true; }
    return false;
}
bool vm_en_tovi(const low_ir_t *ir, const low_ir_sfield_t *sf, proven_u64 *x) {
    if (!sf->ename.size) return true;
    for (proven_u16 q = sf->elo; q < sf->ehi; q++) if ((proven_u64)ir->enum_tab_num[q] == *x) { *x = (proven_u64)ir->enum_tab_vi[q]; return true; }
    return false;
}
bool vm_arr_copy(vm_ctx_t *vm, const low_ir_sfield_t *sf, vmv_t v, proven_u8 *dst) {
    proven_size_t need = (proven_size_t)sf->arrn * sf->arresz, have;
    if (v.tag == VMV_SLICE) have = v.n;
    else if (v.tag == VMV_VARRAY) have = v.n * (proven_size_t)v.box;
    else { vm_diag(vm->diags, "E-VM-TYPE", "an array field takes an array value"); return false; }
    if (have != need) { vm_diag(vm->diags, "E-VM-TYPE", "an array field takes exactly its length of elements"); return false; }
    memmove(dst, v.p, need);
    return true;
}
vmv_t vm_arr_view(const low_ir_sfield_t *sf, proven_u8 *p) {
    if (sf->arrmeta & IR_ROW_BIT) {                      // ★ RFC-0155 §8-3 — 배열 안의 배열 칸: 줄의 나열과 같은 줄 보기(.box = 줄 바이트)
        proven_size_t rb = (proven_size_t)(((proven_u64)sf->arrmeta >> 32) & 0xffffffu);
        return (vmv_t){ .tag = VMV_VARRAY, .i = sf->arrmeta & (IR_ROW_BIT | 0xff | IR_FLT_BIT | IR_SGN_BIT | IR_ROWSUB_MASK), .p = p,
                        .n = rb ? (proven_size_t)sf->arrn * sf->arresz / rb : 0, .box = (proven_i32)rb };
    }
    if (sf->arresz == 1 && !(sf->arrmeta & (IR_FLT_BIT | IR_SGN_BIT))) return (vmv_t){ .tag = VMV_SLICE, .p = p, .n = sf->arrn };
    return (vmv_t){ .tag = VMV_VARRAY, .i = sf->arrmeta & (IR_FLT_BIT | IR_SGN_BIT), .p = p, .n = sf->arrn, .box = (proven_i32)sf->arresz };
}

bool vm_rec_arrays(vm_ctx_t *vm, vmrec_t *r) {
    proven_i32 asx = vm_mk_arr(vm, r->make_idx);
    if (asx < 0) return true;
    const low_ir_make_t *mk = &vm->ir->makes[r->make_idx];
    proven_size_t tot = 0;
    for (proven_size_t q = 0; q < mk->nfields; q++) {
        const low_ir_sfield_t *sf = vm_arr_field(vm, asx, mk->fields[q]);
        if (sf) tot += (((proven_size_t)sf->arrn * sf->arresz) + 7u) & ~(proven_size_t)7u;
    }
    if (tot > r->bcap) {
        proven_u8 *nb = low_try_realloc(r->bytes, r->bcap, tot);   // ★ W-20261112-0207 — proven 힙(맞바꾼 버퍼도 제 bcap 을 든다)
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
void vm_pool_gc(vm_ctx_t *vm, const vm_act *a) {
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
void vm_fw_gc(vm_act *a) {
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
bool vm_encode_into(vm_ctx_t *vm, vmv_t v, const low_ir_struct_t *s, proven_u8 *outb) {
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
        const proven_size_t dg0 = vm->diags->len;
        bool ok = vm_loop(vm, top, &rv, &outcome, &callee, cargs);
        if (!ok) {   // 에러 — 이 드라이버의 체인을 전부 걷고 실패 전파
            vm_place(vm, dg0, top);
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
            if (nd >= vm->cur_ceiling) { vm_diag(vm->diags, "E-VM-DEPTH", "call depth limit exceeded"); vm_place(vm, dg0, top); }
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
#define GT_CTX_ROOM ((sizeof(ucontext_t) + 63u) & ~(size_t)63u)
static char        **g_gt_stk;      // [g_gthr_cap] 각각 문맥(GT_CTX_ROOM) + 스택(GT_STK) 바이트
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
        if (nframes < g_frames_cap) nframes = g_frames_cap;   // RFC-0197 P5-1 — `slot_alloc` 이 먼저 더 키웠을 수 있다(줄이면 아래 memset 의 길이가 뒤집힌다)
        // ★ W-20261112-0207 — proven 힙. 하나씩 키우고 그 자리에서 적는다 — 전엔 넷을 다 받은 뒤에 적어, 뒤의 하나가 실패하면 앞의 것이
        //   옮겨진 채(옛 포인터는 이미 풀렸다) 남았다.
        vmframe_t *nf = low_try_realloc(g_frames, g_frames_cap * sizeof *nf, nframes * sizeof *nf);
        if (!nf) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        memset((char *)nf + g_frames_cap * sizeof *nf, 0, (nframes - g_frames_cap) * sizeof *nf);
        g_frames = nf; g_frames_cap = nframes;
        struct gthr_s *ng = low_try_realloc(g_gthr_pool, g_gthr_cap * sizeof *ng, nc * sizeof *ng);
        if (!ng) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        g_gthr_pool = ng;
        proven_size_t *nr = low_try_realloc(g_ready, g_gthr_cap * sizeof *nr, nc * sizeof *nr);
        if (!nr) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        g_ready = nr;
        char **ns = low_try_realloc(g_gt_stk, g_gthr_cap * sizeof *ns, nc * sizeof *ns);
        if (!ns) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the green-thread pool"); return false; }
        g_gt_stk = ns;
        memset((char *)ng + g_gthr_cap   * sizeof *ng, 0, (nc - g_gthr_cap) * sizeof *ng);
        // 그린스레드 스택(GT_STK 바이트) — 자리마다 한 번 받고 돌려주지 않는다(되쓰인다) · 그래서 풀이 아니라 힙이다(풀은 돌려받는 것을 되돌릴 때 값을 한다)
        for (proven_size_t i = g_gthr_cap; i < nc; i++) { ns[i] = NULL; }
        for (proven_size_t i = g_gthr_cap; i < nc; i++) { ns[i] = low_try_alloc(GT_CTX_ROOM + GT_STK); if (!ns[i]) { vm_diag(vm->diags, "E-VM-OOM", "out of memory allocating a green-thread stack"); return false; } }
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
        vmframe_t *nf = low_try_realloc(g_frames, g_frames_cap * sizeof *nf, nc * sizeof *nf);   // ★ W-20261112-0207 — proven 힙
        if (!nf) { vm_diag(vm->diags, "E-VM-OOM", "out of memory growing the reference-frame pool"); return (proven_size_t)-1; }
        memset((char *)nf + g_frames_cap * sizeof *nf, 0, (nc - g_frames_cap) * sizeof *nf);
        g_frames = nf; g_frames_cap = nc; vm->frames = g_frames;
    }
    // 자유 리스트는 **독립적으로** 크기 관리한다(frames[] 는 vm_conc_ensure 도 키우므로 따로다).
    if (g_slot_hw + 1 > g_slot_free_cap) {
        proven_size_t nc = g_slot_free_cap ? g_slot_free_cap * 2 : 256;
        while (nc < g_slot_hw + 1) nc *= 2;
        proven_size_t *nsf = low_try_realloc(g_slot_free, g_slot_free_cap * sizeof *nsf, nc * sizeof *nsf);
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
bool vm_actor_exec(vm_ctx_t *vm, const low_ir_def_t *h, const vmv_t *cargs, vmv_t *rv, unsigned depth) {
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
bool vm_actor_busy(const vm_ctx_t *vm, proven_i32 box) {
    if (box < 0 || (proven_size_t)box >= VM_MAXREC || !vm->in_gsched) return false;
    proven_u32 h = vm->mb_busy[box] ? vm->mb_holdg[box] : 0;
    if (h && h <= vm->ngthr && vm->gthr[h - 1].state != 3) return true;
    h = vm->mb_sync[box] ? vm->mb_syncg[box] : 0;
    if (h && h <= vm->ngthr && vm->gthr[h - 1].state != 3) return true;
    return false;
}
void vm_actor_wake(vm_ctx_t *vm, proven_i32 box) {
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
bool vm_gsched(vm_ctx_t *vm, unsigned base_depth) {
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
            g->ctx = (ucontext_t *)(void *)g_gt_stk[gi];
            getcontext(g->ctx);
            g->ctx->uc_stack.ss_sp = g_gt_stk[gi] + GT_CTX_ROOM;
            g->ctx->uc_stack.ss_size = GT_STK;
            g->ctx->uc_link = &vm->sched_ctx;
            g_gt_vm = vm; g_gt_idx = gi;
            makecontext(g->ctx, gthr_trampoline, 0);
        }
        g->state = 3;                               // 새로 시작 또는 state==2 중단 → 재개
        vm->sbytes = g->sb; swapcontext(&vm->sched_ctx, g->ctx);
        // ★ 도는 동안 표가 늘면(vm_conc_ensure) `g` 는 돌려준 메모리다 — 번호로 다시 찾는다(2026-12-28 · 전엔 거기에 적었다).
        vm->gthr[gi].sb = vm->sbytes;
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
bool vm_is_w128(const low_ir_ins_t *in) {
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
int vm_w128_step(vm_ctx_t *vm, const low_ir_ins_t *in, vmv_t *stack, proven_size_t *spp) {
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
            if (!(dv == dv) || dv >= 3.4028236692093846e38 || dv < -1.7014118346046923e38) { vm_diag(vm->diags, "E-VM-CAST", "value does not fit the target width"); return 0; }
            neg = dv <= -1.0;      // 0 쪽으로 버린 뒤의 부호다 — −0.5 는 0 이다(정본 §6.2.16 (3))
            mag = neg ? (vm_u128)-dv : dv < 0 ? 0 : (vm_u128)dv; raw = neg ? (vm_u128)0 - mag : mag;
        } else if (v.tag == VMV_INT) {
            if (src_w) raw = vmv_wv(v);
            else raw = src_sg ? (vm_u128)(vm_i128)v.i : (vm_u128)(proven_u64)v.i;   // 64 비트 원천 — 부호를 늘리거나 0 을 채운다
            neg = src_sg && (vm_i128)raw < 0;
            mag = neg ? (vm_u128)0 - raw : raw;
        } else { vm_diag(vm->diags, "E-VM-TYPE", "cast needs a scalar"); return 0; }
        const proven_u8 nb = (proven_u8)low_cast_bits(in->a);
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
            const char *cm = (in->a & IR_POL_PROVEN) ? "interval analysis claimed this narrowing always fits, but it did not"
                                                     : "value does not fit the target width (use narrow_wrap / narrow_sat / narrow_try)";
            const char *cc = (in->a & IR_POL_PROVEN) ? "E-VM-ANALYSIS" : "E-VM-CAST";
            if (src_w || v.tag != VMV_INT) vm_diag(vm->diags, cc, cm);
            else vm_diag_cast(vm->diags, cc, cm, v, !src_sg, nb, nsign);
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
// ★ RFC-0197 P5-2 — `low_bfmt` 는 잘리지 않았다면 썼을 길이를 답한다(lw_adv 와 같은 규칙).
static proven_size_t vm_adv(proven_size_t o, proven_size_t cap, proven_size_t k) { o += k; return o < cap ? o : cap - 1; }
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
                o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""), PROVEN_ARG((unsigned)((unsigned)v.p[i]))));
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
                o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{} {}", proven_arg_cstr(i ? ", " : ""),
                                             low_sv((const char *)mk->fields[i].ptr, (int)mk->fields[i].size), proven_arg_cstr(fv)));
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
                    o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{} ", proven_arg_cstr(i ? ", " : ""), low_sv((const char *)s->f[i].name.ptr, (int)s->f[i].name.size)));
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
                o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(k ? " " : ""),
                                             PROVEN_ARG((unsigned)((unsigned)(((proven_u64)v.i >> k) & 1)))));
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
                    if (i) o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, " "));
                    o += (proven_size_t)vm_fmt128(out + o, cap - o, vmv_wv(vm_get16(p, false)), (v.i & IR_SGN_BIT) != 0);
                    continue;
                }
#endif
                for (proven_i32 k = v.box; k-- > 0; ) x = (x << 8) | p[k];
                // ★ 2026-11-01 — 표식은 둘이다: 부동(IR_FLT_BIT)과 부호(IR_SGN_BIT). 전에는 0 이 아니면 다 부동으로 찍어 `slice i16` 의 -1 이
                //   3.23786e-319 로 나왔다(VM · 두 네이티브 경로가 같게 틀려 대조가 못 봤다). 부호 있는 칸은 부호를 늘려 찍는다.
                if (v.i & IR_FLT_BIT)
                    o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{:g}", proven_arg_cstr(i ? " " : ""),
                                                 PROVEN_ARG((double)(ir_bits_to_f(x, (proven_u8)v.box)))));   /* ★ proven {:g} = printf 의 %g (v0.114.0 · W-20261112-0207 · 상류 요청이 지어졌다) */
                else if ((v.i & IR_SGN_BIT) && v.box > 0 && v.box < 8)
                    o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""),
                                                 PROVEN_ARG((long long)((long long)(x << (64 - 8 * v.box)) >> (64 - 8 * v.box)))));
                else if (v.i & IR_SGN_BIT)
                    o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""), PROVEN_ARG((long long)((long long)x))));
                else
                    o = vm_adv(o, cap, (proven_size_t)low_bfmt(out + o, cap - o, "{}{}", proven_arg_cstr(i ? " " : ""), PROVEN_ARG((unsigned long long)((unsigned long long)x))));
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

static void vm_test_diag(const low_diag_t *g) {
    low_pf("\n         ");
    if (g->line && g->file && g->file[0]) low_pf("{}:{} ", proven_arg_cstr(g->file), PROVEN_ARG((unsigned)g->line));
    low_pf("{}: {}", proven_arg_cstr(g->code), proven_arg_cstr(low_diag_text(g)));
}
low_ir_test_result_t low_ir_run_tests(const low_ir_t *ir, proven_allocator_t work, bool verbose, const proven_u8 *skip, proven_u8 *pass) {
    low_ir_test_result_t r = { 0 };
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        if (!d->is_test) continue;
        r.total++;
        if (skip && skip[i]) {
            r.passed++; r.kept++;
            if (verbose) low_pf("  [same] {}\n", low_sv((const char *)d->name.ptr, (int)d->name.size));
            continue;
        }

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
            if (pass) pass[i] = ok;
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
                        vm_test_diag(g);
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
        if (pass) pass[i] = ok;
        if (verbose || !ok) {
            low_pf("  {} {}", proven_arg_cstr(ok ? "[PASS]" : "[FAIL]"), low_sv((const char *)d->name.ptr, (int)d->name.size));
            if (!ok) {
                for (proven_size_t k = 0; k < diags.len; k++) {
                    const low_diag_t *dg = (const low_diag_t *)proven_array_get(&diags, k);
                    vm_test_diag(dg);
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
const proven_u8 *vm_rel_bytes(const low_ir_t *ir, proven_size_t si) {
    if (g_rel_ir != ir) { low_vm_forget_ir(g_rel_ir); g_rel_ir = ir; }
    if (si >= g_rel_n) {   // 리터럴 표가 그 뒤에 자랐을 수 있다(번역 때 도는 `fn` 이 아직 짓는 IR 을 돌린다) — 표를 늘린다
        const proven_size_t nn = ir->nstrs > si ? ir->nstrs : si + 1;
        proven_u8 **nb = low_try_zalloc(nn, sizeof *nb);
        if (!nb) return NULL;
        if (g_rel_buf) { memcpy(nb, g_rel_buf, g_rel_n * sizeof *nb); low_free(g_rel_buf); }
        g_rel_buf = nb; g_rel_n = nn;
    }
    if (g_rel_buf[si]) return g_rel_buf[si];
    const proven_u8str_view_t s = ir->strs[si];
    proven_u8 *b = low_try_alloc(s.size ? s.size : 1);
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
bool g_vm_mute = false;
void low_ir_mute_output(bool on) { g_vm_mute = on; }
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
        if (args[i].is_slice && args[i].brk) {   // 원소 타입 범위 — `i8` 은 -128..127, 그 밖(넓은 원소 = 바이트)은 0..255
            const bool sg = i < LOW_MAX_PARAMS && (d->param_ebits[i] == 108 || (d->param_rowlen[i] && d->param_rowe[i] == 1 && (d->param_rowfl[i] & 2u)));
            if (args[i].brk & (sg ? 4u | 2u : 4u | 1u)) {
                vm_diag(diags, "E-VM-CONTRACT", "a parameter's TYPE range was violated at the program boundary — a list element is "
                                                "outside its range (`u8` 0..255 · `i8` -128..127 · wider elements are written as bytes, 0..255)");
                return out;
            }
        }
        if (args[i].is_slice && i < LOW_MAX_PARAMS && !low_ir_param_bools_ok(ir, d, i, args[i].bytes, args[i].n)) {
            vm_diag(diags, "E-VM-CONTRACT", "a parameter's TYPE range was violated at the program boundary — a `bool` byte "
                                            "(in a slice or a struct field) must be 0 or 1");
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
        } else if (args[i].is_slice && i < LOW_MAX_PARAMS && d->param_rowlen[i] && !d->param_selem[i]) {
            // ★ W-20261227-1943 — `slice (array T M)` 입력: 바깥에서 온 바이트를 줄로 나눈다(생성된 C 의 입구와 같은 검사).
            //   전에는 맨 바이트로 넣어서 `idx idx v. i. . j. .` 가 E-VM-TYPE 으로 멈췄다. 생성된 C 는 답을 냈다.
            const proven_size_t rb = d->param_rowlen[i];
            if (args[i].n % rb) { vm_diag(diags, "E-VM-VIEW", "an array of rows needs a whole number of rows"); return out; }
            vargs[i] = (vmv_t){ .tag = VMV_VARRAY, .i = IR_ROW_BIT | (proven_i64)d->param_rowe[i] | ((d->param_rowfl[i] & 1u) ? IR_FLT_BIT : 0) |
                                    ((d->param_rowfl[i] & 2u) ? IR_SGN_BIT : 0) | ((proven_i64)d->param_rowsub[i] << IR_ROWSUB_SHIFT),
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
            else if (args[i].wide & 16) {
                vm_diag(diags, "E-VM-ARG", "a number beyond the range of f64 was given for a floating-point parameter");
                return out;
            } else              vargs[i] = vmv_flt((args[i].wide & 8) ? args[i].fv : (double)args[i].v);   // 적힌 글을 실수로 읽은 것(W-20270102-2014)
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
        // W-20270101-1139 — `option` · `result` 에 든 128 비트 수도. 그리는 쪽은 폭을 몰라 i128 2^63 을 음수로, u128 의 끝값을 -1 로 적었다.
        if ((rv.tag == VMV_SOME || rv.tag == VMV_OK) && low_ir_out_payload_w128(d) && vm.boxes[rv.box].tag == VMV_INT) {
            char wb_[48];
            (void)vm_fmt128(wb_, sizeof wb_, vmv_wv(vm.boxes[rv.box]), low_ir_out_payload_w128(d) == 2);
            low_bfmt(out.text, sizeof out.text, "{} {}", proven_arg_cstr(rv.tag == VMV_SOME ? "some" : "ok"), proven_arg_cstr(wb_));
        }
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
                a[i].vlo = written[i].vlo; a[i].vhi = written[i].vhi; a[i].wide = written[i].wide; a[i].fv = written[i].fv;
            }
        }
        proven_size_t n = nargs - (d->nparams - 1);
        if (n > sizeof sbuf) n = sizeof sbuf;
        proven_u8 brk = 0;   // 꼬리 원소도 `[...]` 와 같은 범위 — 부호는 **적은 글자**로 안다(2^64-1 은 비트로는 -1 이다)
        for (proven_size_t i = 0; i < n; i++) {
            const proven_size_t at = d->nparams - 1 + i;
            const proven_i64 v = args[at];
            const bool neg = written && at < nwritten && !written[at].is_slice && written[at].v == v && (written[at].wide & 1)
                             ? (written[at].wide & 2) != 0 : v < 0;
            brk |= (proven_u8)(neg ? (v < -128 || v >= 0 ? (v ? 4 : 0) : 1) : (v < 0 || v > 255 ? 4 : v > 127 ? 2 : 0));
            sbuf[i] = (proven_u8)v;
        }
        a[d->nparams - 1] = (low_ir_arg_t){ .is_slice = true, .bytes = sbuf, .n = n, .brk = brk };
        return low_ir_run_argv(ir, op, a, d->nparams, work, diags, NULL, 0);
    }
    if (nargs > VM_LOCALS) { vm_diag(diags, "E-VM-ARITY", "too many arguments"); return out; }
    for (proven_size_t i = 0; i < nargs; i++) {
        a[i] = (low_ir_arg_t){ .is_slice = false, .v = args[i] };
        if (written && i < nwritten && !written[i].is_slice && written[i].v == args[i]) {
            a[i].vlo = written[i].vlo; a[i].vhi = written[i].vhi; a[i].wide = written[i].wide; a[i].fv = written[i].fv;
        }
    }
    return low_ir_run_argv(ir, op, a, nargs, work, diags, NULL, 0);
}

// ★★ 2026-11-02 (W-20261102-0024) — 위 선언의 몸. 새 벡터는 풀의 다음 칸에 짓는다(벡터 `add` 와 같다).
bool vm_vec_un(vm_ctx_t *vm, vmv_t *v, char op) {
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
proven_u64 vm_vsat1(int op, proven_u64 x, proven_u64 y, proven_u8 esz, bool sg) {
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

bool vm_vec_binm(vm_ctx_t *vm, vmv_t av, vmv_t bv, int sel, vmv_t *out) {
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
