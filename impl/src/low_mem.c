/* ★★ 처리기의 힙 — low_mem.h 의 ★. main.c 에 있던 `lw_heap` 를 옮겼다(파일마다 같은 할당기를 쓰게). */
#include "proven/heap.h"
#include "proven/alloc_check.h"
#include "low_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef PROVEN_ALLOC_CHECK
#define LW_AC_CAP (1u << 21)
static proven_alloc_check_entry_t g_ac_rec[LW_AC_CAP];
#else
#define LW_AC_CAP 0u
static proven_alloc_check_entry_t *g_ac_rec;
#endif
static proven_alloc_check_t g_ac;
proven_allocator_t low_heap(void) {
    static bool made; static proven_allocator_t a;
    if (!made) { a = proven_alloc_checked(&g_ac, proven_heap_allocator(), g_ac_rec, LW_AC_CAP); made = true; }
    return a;
}

/* low_mem.h 의 ★ low_fit. */
void *low_fit(void *p, proven_size_t *cap, proven_size_t need, proven_size_t elt) {
    if (need <= *cap && p) return p;
    proven_size_t nc = *cap ? *cap : 64;
    while (nc < need) nc *= 2;
    void *q = (elt && nc > (proven_size_t)-1 / elt) ? (void *)0 : low_realloc(p, *cap * elt, nc * elt);
    if (!q) {
        fputs("lowentc: out of memory growing a per-op table — stopping rather than answering from a partial table\n", stderr);
        exit(1);
    }
    memset((unsigned char *)q + *cap * elt, 0, (nc - *cap) * elt);
    *cap = nc;
    return q;
}
