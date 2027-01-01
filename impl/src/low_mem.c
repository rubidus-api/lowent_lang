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
proven_allocator_t low_heap_try(void) {
    static bool made; static proven_allocator_t a;
    if (!made) { a = proven_alloc_checked(&g_ac, proven_heap_allocator(), g_ac_rec, LW_AC_CAP); made = true; }
    return a;
}
/* low_mem.h 의 ★★ — 실패를 돌려주지 않는 겉. 말할 때는 아무것도 새로 받지 않는다. */
void low_oom(proven_size_t want) {
    char b[96]; int n = snprintf(b, sizeof b, "lowentc: out of memory (%zu bytes wanted) - stopping\n", (size_t)want);
    fwrite(b, 1, n > 0 ? (size_t)n : 0, stderr);
    exit(1);
}
static proven_result_mem_mut_t heap_alloc(void *c, proven_size_t n, proven_size_t al) {
    (void)c; proven_allocator_t h = low_heap_try();
    proven_result_mem_mut_t r = h.alloc_fn(h.ctx, n, al);
    if (r.err == PROVEN_ERR_NOMEM) low_oom(n);
    return r;
}
static proven_result_mem_mut_t heap_realloc(void *c, void *p, proven_size_t old, proven_size_t n, proven_size_t al) {
    (void)c; proven_allocator_t h = low_heap_try();
    proven_result_mem_mut_t r = h.realloc_fn(h.ctx, p, old, n, al);
    if (r.err == PROVEN_ERR_NOMEM) low_oom(n);
    return r;
}
static void heap_free(void *c, void *p) { (void)c; proven_allocator_t h = low_heap_try(); h.free_fn(h.ctx, p); }
proven_allocator_t low_heap(void) {
    return (proven_allocator_t){ .ctx = &g_ac, .alloc_fn = heap_alloc, .realloc_fn = heap_realloc, .free_fn = heap_free };
}

/* low_mem.h 의 ★ low_fit. */
void *low_need(proven_size_t n, proven_size_t sz) {
    return low_zalloc(n, sz);
}
void *low_fit(void *p, proven_size_t *cap, proven_size_t need, proven_size_t elt) {
    if (need <= *cap && p) return p;
    proven_size_t nc = *cap ? *cap : 64;
    while (nc < need) nc *= 2;
    if (elt && nc > (proven_size_t)-1 / elt) low_oom((proven_size_t)-1);
    void *q = low_realloc(p, *cap * elt, nc * elt);
    memset((unsigned char *)q + *cap * elt, 0, (nc - *cap) * elt);
    *cap = nc;
    return q;
}

/* low_mem.h 의 ★ low_arena. */
struct low_chunk { low_chunk_t *prev; proven_size_t cap, at; };
#define LW_CHUNK_HEAD ((sizeof(low_chunk_t) + 15u) & ~(proven_size_t)15u)
static proven_result_mem_mut_t arena_alloc(void *ctx, proven_size_t size, proven_size_t align) {
    low_arena_t *a = (low_arena_t *)ctx;
    if (align < 1) align = 1;
    if (align > 16 || size > (proven_size_t)-1 / 4) return (proven_result_mem_mut_t){ .err = PROVEN_ERR_NOMEM };
    low_chunk_t *c = a->top;
    proven_size_t at = c ? (c->at + align - 1) & ~(align - 1) : 0;
    if (!c || at > c->cap || size > c->cap - at) {
        proven_size_t cap = c ? c->cap * 2 : a->first;
        if (cap > (proven_size_t)64 << 20) cap = (proven_size_t)64 << 20;
        if (cap < a->first) cap = a->first;
        if (cap < size) cap = size;
        low_chunk_t *n = (low_chunk_t *)low_alloc(LW_CHUNK_HEAD + cap);
        *n = (low_chunk_t){ .prev = c, .cap = cap, .at = 0 };
        a->top = c = n; at = 0;
    }
    c->at = at + size;
    return (proven_result_mem_mut_t){ .err = PROVEN_OK, .value = { .ptr = (proven_byte_t *)c + LW_CHUNK_HEAD + at, .size = size } };
}
static proven_result_mem_mut_t arena_realloc(void *ctx, void *old, proven_size_t osz, proven_size_t nsz, proven_size_t align) {
    if (old && nsz <= osz) return (proven_result_mem_mut_t){ .err = PROVEN_OK, .value = { .ptr = (proven_byte_t *)old, .size = nsz } };
    proven_result_mem_mut_t r = arena_alloc(ctx, nsz, align);
    if (r.err == PROVEN_OK && old && osz) memcpy(r.value.ptr, old, osz);
    return r;
}
static void arena_free1(void *ctx, void *p) { (void)ctx; (void)p; }   // 낱개로 놓지 않는다 — low_arena_free 가 한 번에
proven_allocator_t low_arena_allocator(low_arena_t *a) {
    if (!a->first) a->first = (proven_size_t)1u << 20;
    return (proven_allocator_t){ .ctx = a, .alloc_fn = arena_alloc, .realloc_fn = arena_realloc, .free_fn = arena_free1 };
}
void low_arena_free(low_arena_t *a) {
    for (low_chunk_t *c = a->top; c; ) { low_chunk_t *p = c->prev; low_free(c); c = p; }
    a->top = NULL;
}
