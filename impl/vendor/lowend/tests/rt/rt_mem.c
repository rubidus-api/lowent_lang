/* rt_mem.c - lowend's own memcpy, memmove and memset (src/rt/), linked in the place of libc's: every size from 0 to 300 at
 * every place in 16 bytes, for memcpy of both sides, then larger ones, each also with its last or its first byte
 * at the edge of a page that nothing may touch. What was written, what was not, and what comes back.
 * memmove copies as memcpy does, and within one row by every distance that matters.
 * With -DWINDOWS those for Windows, on Linux under the names win_memcpy and so on, called as Windows calls:
 * then also that they keep the registers a function must keep there. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef WINDOWS
extern char win_memcpy[], win_memmove[], win_memset[];
/* Calls f(to, b, n) as Windows does, with a pattern in rbx, rbp, rsi, rdi, r12 to r15 and xmm6 to xmm15; *lost is
 * how many of the eighteen came back changed. */
void *win_call(const void *f, void *to, uintptr_t b, size_t n, long *lost);
#define X(n) "movdqa %xmm5, %xmm" #n "\n"
#define Y(n) "pcmpeqb %xmm5, %xmm" #n "\npmovmskb %xmm" #n ", %ecx\ncmpl $0xffff, %ecx\nsetne %cl\nmovzbl %cl, %ecx\naddq %rcx, %r8\n"
#define Z(r) "cmpq %rdx, %" #r "\nsetne %cl\nmovzbl %cl, %ecx\naddq %rcx, %r8\n"
__asm__(".globl win_call\nwin_call:\n"
        "push %rbx\npush %rbp\npush %r12\npush %r13\npush %r14\npush %r15\nsub $40, %rsp\nmov %r8, 32(%rsp)\n"
        "mov %rdi, %rax\nmov %rcx, %r8\nmov %rsi, %rcx\nmovabs $0x5bd1e995a7c3f10b, %rbx\n"
        "mov %rbx, %rbp\nmov %rbx, %rsi\nmov %rbx, %rdi\nmov %rbx, %r12\nmov %rbx, %r13\nmov %rbx, %r14\nmov %rbx, %r15\n"
        "movq %rbx, %xmm5\npunpcklqdq %xmm5, %xmm5\n" X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15)
        "call *%rax\nxor %r8d, %r8d\nmovabs $0x5bd1e995a7c3f10b, %rdx\n" Z(rbx) Z(rbp) Z(rsi) Z(rdi) Z(r12) Z(r13) Z(r14) Z(r15)
        "movq %rdx, %xmm5\npunpcklqdq %xmm5, %xmm5\n" Y(6) Y(7) Y(8) Y(9) Y(10) Y(11) Y(12) Y(13) Y(14) Y(15)
        "mov 32(%rsp), %rcx\nmov %r8, (%rcx)\nadd $40, %rsp\npop %r15\npop %r14\npop %r13\npop %r12\npop %rbp\npop %rbx\nret\n");
static long lost;
#define memcpy(to, from, n) win_call(win_memcpy, to, (uintptr_t)(from), n, &lost)
#define memmove(to, from, n) win_call(win_memmove, to, (uintptr_t)(from), n, &lost)
#define memset(to, byte, n) win_call(win_memset, to, (uintptr_t)(unsigned)(byte), n, &lost)
#else
enum { lost };
void *memcpy(void *restrict, const void *restrict, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
#endif

enum { PAGE = 65536, ROOM = 4 * PAGE, FREE = 0x5a }; /* the largest page of the targets */
static unsigned char *from, *to;                     /* ROOM bytes each, between pages without access */
static unsigned long checks;
static volatile size_t now_n, now_d, now_s;
static const char *volatile now;

static unsigned char pattern(size_t k) { return (unsigned char)(k * 167 + (k >> 8) * 13 + 1); }

static void fail(const char *what, size_t at) {
    printf("rt_mem: FAIL %s of %zu bytes to %zu from %zu: %s at %zu\n", now, now_n, now_d, now_s, what, at);
    exit(1);
}
static void fault(int sig) {
    static char line[200];
    int n = snprintf(line, sizeof line, "rt_mem: FAIL %s of %zu bytes to %zu from %zu: signal %d\n", now, now_n, now_d, now_s, sig);
    (void)!write(1, line, (size_t)n);
    _exit(1);
}

static unsigned char *guarded(void) {
    unsigned char *p = mmap(nullptr, ROOM + 2 * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED || mprotect(p + PAGE, ROOM, PROT_READ | PROT_WRITE) != 0) exit(2);
    return p + PAGE;
}

/* The bytes about to[d..d+n): 80 on each side, as far as there are any, must be as they were. */
static void around(size_t d, size_t n, bool before) {
    size_t lo = d > 80 ? d - 80 : 0, hi = d + n + 80 < ROOM ? d + n + 80 : ROOM;
    for (size_t k = lo; k < hi; k++) {
        if (k >= d && k < d + n) {
            if (before) to[k] = FREE;
            continue;
        }
        if (before) to[k] = FREE;
        else if (to[k] != FREE) fail("a byte outside written", k);
    }
}
static void copy(size_t d, size_t s, size_t n) {
    for (int move = 0; move < 2; move++) {
        now = move ? "memmove" : "memcpy", now_d = d, now_s = s, now_n = n;
        around(d, n, true);
        if ((move ? memmove(to + d, from + s, n) : memcpy(to + d, from + s, n)) != to + d) fail("another result", 0);
        if (lost) fail("registers not kept", (size_t)lost);
        around(d, n, false);
        for (size_t k = 0; k < n; k++)
            if (to[d + k] != pattern(s + k)) fail("a wrong byte", k);
        checks++;
    }
}
/* n bytes of one row from s to d, which may lie over each other. */
static void move(size_t d, size_t s, size_t n) {
    now = "memmove in one row", now_d = d, now_s = s, now_n = n;
    size_t lo = d < s ? d : s, hi = (d < s ? s : d) + n;
    lo = lo > 80 ? lo - 80 : 0, hi = hi + 80 < ROOM ? hi + 80 : ROOM;
    for (size_t k = lo; k < hi; k++) to[k] = pattern(k);
    if (memmove(to + d, to + s, n) != to + d) fail("another result", 0);
    if (lost) fail("registers not kept", (size_t)lost);
    for (size_t k = lo; k < hi; k++)
        if (to[k] != pattern(k >= d && k < d + n ? k - d + s : k)) fail("a wrong byte", k);
    checks++;
}
static void fill(size_t d, int byte, size_t n) {
    now = "memset", now_d = d, now_s = (size_t)byte, now_n = n;
    around(d, n, true);
    if (memset(to + d, byte, n) != to + d) fail("another result", 0);
    if (lost) fail("registers not kept", (size_t)lost);
    around(d, n, false);
    for (size_t k = 0; k < n; k++)
        if (to[d + k] != (unsigned char)byte) fail("a wrong byte", k);
    checks++;
}

int main(void) {
    from = guarded(), to = guarded();
    signal(SIGSEGV, fault), signal(SIGBUS, fault);
    for (size_t k = 0; k < ROOM; k++) from[k] = pattern(k);
    for (size_t n = 0; n <= 300; n++) {
        for (size_t d = 0; d < 16; d++) {
            for (size_t s = 0; s < 16; s++) copy(160 + d, 320 + s, n);
            fill(160 + d, (int)(n * 31 + d) - 200, n);
            copy(ROOM - n - d, ROOM - n, n), copy(ROOM - n, ROOM - n - d, n), copy(0, d, n), copy(d, 0, n);
        }
        fill(0, 0x1a5, n), fill(ROOM - n, -2, n);
        for (size_t by = 0; by <= n + 1; by += by < 70 || by + 3 > n ? 1 : 13) {
            size_t a = 512 + (n + by) % 16;
            move(a + by, a, n), move(a, a + by, n);
            move(0, by, n), move(by, 0, n), move(ROOM - n, ROOM - n - by, n), move(ROOM - n - by, ROOM - n, n);
        }
    }
    static const size_t large[] = {301, 511, 512, 513, 1000, 1023, 4095, 4096, 4097, 10007, 65535, 65536, 100003, ROOM - 16};
    for (size_t i = 0; i < sizeof large / sizeof large[0]; i++) {
        size_t n = large[i];
        for (size_t d = 0; d < 16; d += 3)
            for (size_t s = 0; s < 16; s += 5) copy(d, s, n), copy(ROOM - n - d, ROOM - n - s, n);
        fill(0, 7, n), fill(3, 0, n), fill(ROOM - n, 255, n);
        static const size_t far[] = {0, 1, 7, 15, 16, 17, 63, 64, 65, 300};
        for (size_t k = 0; k < sizeof far / sizeof far[0]; k++)
            if (far[k] + n + 5 <= ROOM) move(5 + far[k], 5, n), move(5, 5 + far[k], n);
    }
    for (size_t k = 0; k < ROOM; k++)
        if (from[k] != pattern(k)) fail("the source written", k);
    printf("rt_mem: ok (%lu copies, moves and fills)\n", checks);
    return 0;
}
