/* rt_context.c - C that runs on a stack newctx was given, for tests/golden/native_context.gir. */
#include <stdint.h>
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#endif

struct block { char asked[64], own[64]; int64_t in, out; };
void go_on(void *from, void *to);

/* 0 where the thread's block does not say that this stack is the one in use */
static int64_t stack_known(void) {
#ifdef _WIN32
    char here;
    const NT_TIB *t = (const NT_TIB *)NtCurrentTeb();
    return (char *)t->StackLimit <= &here && &here < (char *)t->StackBase && (size_t)((char *)t->StackBase - (char *)t->StackLimit) <= 81920;
#else
    return 1;
#endif
}

void c_say(int64_t n) { /* a double makes printf want a stack that is a multiple of 16 */
    printf("say %.3f%s\n", (double)n + 0.125, stack_known() ? "" : " on an unknown stack");
    fflush(stdout);
}

/* More values than there are registers a function gives back, all alive while others run: two of these at work find
 * one that a change of stacks forgets. */
void c_task(void *p) {
    struct block *b = p;
    double a0 = (double)b->in, a1 = a0 + 1, a2 = a0 + 2, a3 = a0 + 3, a4 = a0 + 4, a5 = a0 + 5, a6 = a0 + 6, a7 = a0 + 7, a8 = a0 + 8, a9 = a0 + 9;
    int64_t k0 = b->in * 3, k1 = k0 + 1, k2 = k0 + 2, k3 = k0 + 3, k4 = k0 + 4, k5 = k0 + 5, k6 = k0 + 6, k7 = k0 + 7, k8 = k0 + 8, k9 = k0 + 9;
    for (;;) {
        const double sum = a0 + 2 * a1 + 3 * a2 + 4 * a3 + 5 * a4 + 6 * a5 + 7 * a6 + 8 * a7 + 9 * a8 + 10 * a9;
        const int64_t all = k0 + 2 * k1 + 3 * k2 + 4 * k3 + 5 * k4 + 6 * k5 + 7 * k6 + 8 * k7 + 9 * k8 + 10 * k9;
        if (b->in % 4 == 1) {
            printf("task %.3f %lld%s\n", sum + 0.5, (long long)all, stack_known() ? "" : " on an unknown stack");
            fflush(stdout);
        }
        b->out = (int64_t)sum + all;
        go_on(b->own, b->asked);
        a0 += 1, a1 += 2, a2 += 3, a3 += 4, a4 += 5, a5 += 6, a6 += 7, a7 += 8, a8 += 9, a9 += 10;
        k0 += 1, k1 += 2, k2 += 3, k3 += 4, k4 += 5, k5 += 6, k6 += 7, k7 += 8, k8 += 9, k9 += 10;
    }
}
