/* rt_unwind_win.c - reads lowend's x86-64 Windows frames with the system's unwinder, at every
 * instruction.
 *
 * pinned (rt_unwind_win.s) gives the registers a callee keeps (rbx rbp rsi rdi r12 - r15, xmm6 -
 * xmm15) values of its own and calls a function of tests/golden/native_a64.gir. Each call is made
 * twice: plainly, and with the processor stopping after every instruction. At each stop
 * RtlVirtualUnwind climbs from there, be it in a prologue, a body, an epilogue or a tail call, to
 * pinned, and must give those registers back; the stop itself writes below rsp, where Windows lets
 * nobody keep anything. Both calls must return the same, with the registers kept. The last call
 * traps some calls down: from __lw_trap the unwinder must climb to main as well.
 * Exit 0 when all of it does. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

extern int64_t pinned(void *f, const int64_t *args, int64_t flags);
extern char pinned_call[]; /* where pinned's call comes back */
_Alignas(16) uint64_t pinned_x[20], pinned_gotx[20];
uint64_t pinned_got[9], pinned_sp;
int main(void);
void __lw_trap(const void *rec);

static const uint64_t want[8] = {1003, 1005, 1006, 1007, 1012, 1013, 1014, 1015};
static const char *const names[9] = {"rbx", "rbp", "rsi", "rdi", "r12", "r13", "r14", "r15", "rsp"};
static unsigned long steps, wrong;
static const char *what = "";

/* the registers as pinned had them; where: the instruction that was stopped at, or null */
static void same(const uint64_t *got, const uint64_t *gotx, const void *where) {
    for (int k = 0; k < 9; k++)
        if (got[k] != (k < 8 ? want[k] : pinned_sp) && wrong++ < 10)
            printf("rt_unwind: @%s at %p: %s is %llu\n", what, where, names[k], (unsigned long long)got[k]);
    if (memcmp(gotx, pinned_x, sizeof pinned_x) != 0 && wrong++ < 10) printf("rt_unwind: @%s at %p: xmm6 - xmm15\n", what, where);
}

/* c to its caller; false at the end */
static int up(CONTEXT *c) {
    DWORD64 base, frame;
    void *data;
    RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(c->Rip, &base, NULL);
    if (f) RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c->Rip, f, c, &data, &frame, NULL);
    else c->Rip = *(DWORD64 *)c->Rsp, c->Rsp += 8;
    return c->Rip != 0;
}

/* climbs to pinned and compares there; the number of frames, 0 when it is not reached */
static int climb(CONTEXT *c) {
    const void *where = (void *)c->Rip;
    int n = 0;
    while (n < 64 && c->Rip != (DWORD64)pinned_call && up(c)) n++;
    if (c->Rip != (DWORD64)pinned_call) {
        if (wrong++ < 10) printf("rt_unwind: @%s at %p: pinned not reached\n", what, where);
        return 0;
    }
    const uint64_t got[9] = {c->Rbx, c->Rbp, c->Rsi, c->Rdi, c->R12, c->R13, c->R14, c->R15, c->Rsp};
    same(got, (const uint64_t *)&c->Xmm6, where);
    return n;
}

/* In the end of a function that jumps to its own start (a tail call to itself). Windows takes such a jump
 * for the end of the function, wine 10 only one that leaves the function, and climbs wrongly. */
static int ends_at_itself(const uint8_t *p) {
    DWORD64 base;
    RUNTIME_FUNCTION *f = RtlLookupFunctionEntry((DWORD64)p, &base, NULL);
    if (p[0] == 0x48 && p[1] == 0x8d && p[2] == 0x65) p += 4; /* leaq N(%rbp), %rsp */
    else if (p[0] == 0x48 && p[1] == 0x8d && p[2] == 0xa5) p += 7;
    while ((p[0] & 0xf8) == 0x58 || (p[0] == 0x41 && (p[1] & 0xf8) == 0x58)) p += p[0] == 0x41 ? 2 : 1; /* popq */
    int32_t far_;
    memcpy(&far_, p + 1, 4);
    return f && p[0] == 0xe9 && (DWORD64)p + 5 + (DWORD64)(int64_t)far_ == base + f->BeginAddress;
}
static int wine;
static unsigned long left_out;

static LONG CALLBACK stopped(EXCEPTION_POINTERS *p) {
    if (p->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *now = p->ContextRecord;
    now->EFlags &= ~0x100u;
    if (now->Rip == (DWORD64)pinned_call || now->Rip == (DWORD64)__lw_trap) return EXCEPTION_CONTINUE_EXECUTION;
    now->EFlags |= 0x100;
    if (now->Rip < (DWORD64)pinned || now->Rip >= (DWORD64)pinned_call) {
        static CONTEXT c;
        c = *now;
        if (wine && ends_at_itself((const uint8_t *)now->Rip)) left_out++;
        else climb(&c), steps++;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void __lw_trap(const void *rec) {
    (void)rec;
    static CONTEXT c;
    RtlCaptureContext(&c);
    int frames = climb(&c), at_main = 0;
    DWORD64 base;
    RUNTIME_FUNCTION *m = RtlLookupFunctionEntry((DWORD64)main, &base, NULL);
    for (int n = 0; n < 8 && !at_main && up(&c); n++) at_main = m && RtlLookupFunctionEntry(c.Rip, &base, NULL) == m;
    printf("rt_unwind: %d frames below pinned, main %d; %lu instructions stopped at, %lu wrong%s\n", frames, at_main, steps, wrong,
           left_out ? "; those before a jump to the function's own start left out, which wine climbs wrongly" : "");
    fflush(stdout);
    exit(at_main && frames == 8 && steps > 1500 && wrong == 0 ? 0 : 1); /* __lw_trap, @deep of 9 7 5 3 1 -1, @unwound */
}

#define F(X) X(far) X(aligned) X(far1) X(calls_many) X(calls_at) X(turn) X(spill) X(choose) X(deep) X(odd) X(lanes) X(lanes_turn) X(lane_odd)
#undef far
#define DECLARE(f) extern char f[];
#define ENTRY(f) {#f, f},
F(DECLARE)
extern char unwound[];

int main(void) {
    static const struct {
        const char *name;
        void *f;
    } fs[] = {F(ENTRY){"unwound", unwound}};
    static const int64_t args[2][11] = {{8, 5, 3, 4, 5, 6, 7, 8, 9, 10, 11}, {6, -9, -1, 1ll << 40, 0, 2, -3, 1, 7, -8, 12}};
    for (int k = 0; k < 20; k++) pinned_x[k] = 0x1111111111111111ull * (unsigned)(k % 15 + 1);
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    wine = nt && GetProcAddress(nt, "wine_get_version");
    if (!AddVectoredExceptionHandler(1, stopped)) return 2;
    for (size_t k = 0; k < sizeof fs / sizeof fs[0]; k++)
        for (int a = 0; a < 2; a++) {
            what = fs[k].name;
            int64_t r[2];
            for (int step = 0; step < 2; step++) {
                r[step] = pinned(fs[k].f, args[a], step ? 0x100 : 0);
                same(pinned_got, pinned_gotx, NULL);
            }
            if (r[0] != r[1] && wrong++ < 10) printf("rt_unwind: @%s gives %lld, stopped at each instruction %lld\n", what, (long long)r[0], (long long)r[1]);
        }
    static const int64_t traps[11] = {9};
    pinned(unwound, traps, 0x100);
    return 1;
}
