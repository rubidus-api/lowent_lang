/* rt_unwind.c - reads lowend's aarch64 frames with the unwinder, from a trap below them.
 *
 * pinned (rt_unwind.s) sets x19 - x28 to 1019 ... 1028 and calls lowend's @unwound, which traps
 * some calls down. From __lw_trap the unwinder must climb every frame up to main and, at pinned,
 * give those registers back as pinned set them: only the frame notes tell where they are.
 * Exit 0 when it does. Linked by the C compiler (the unwinder is libgcc's). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unwind.h>

extern int64_t pinned(int64_t v);
extern char pinned_call[]; /* where pinned's call comes back */
int main(void);
static unsigned frames;
static int at_pinned, at_main;

static _Unwind_Reason_Code step(struct _Unwind_Context *c, void *arg) {
    (void)arg;
    uintptr_t ip = (uintptr_t)_Unwind_GetIP(c);
    if (ip == (uintptr_t)pinned_call) {
        at_pinned = 1;
        for (int r = 19; r <= 28; r++)
            if (_Unwind_GetGR(c, r) != 1000u + (unsigned)r) {
                printf("rt_unwind: x%d is %llu\n", r, (unsigned long long)_Unwind_GetGR(c, r));
                at_pinned = -1;
            }
    }
    if ((uintptr_t)_Unwind_GetRegionStart(c) == (uintptr_t)main) at_main = 1;
    if (!at_pinned) frames++;
    return _URC_NO_REASON;
}

void __lw_trap(const void *rec) {
    (void)rec;
    _Unwind_Backtrace(step, NULL);
    printf("rt_unwind: %u frames below pinned, pinned %d, main %d\n", frames, at_pinned, at_main);
    exit(at_pinned == 1 && at_main && frames == 8 ? 0 : 1); /* __lw_trap, @deep of 9 7 5 3 1 -1, @unwound */
}

int main(void) {
    pinned(9);
    return 1;
}
