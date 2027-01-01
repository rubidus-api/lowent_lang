#ifndef LOW_MEM_H
#define LOW_MEM_H
/* ★★ 처리기의 메모리 — 모두 proven_c_lib 의 할당기로 받는다 (2026-11-12 · W-20261112-0207 · 소유자 «메모리 할당에 proven c lib 를 적극 사용»).
 *
 *   쓰임마다 고른다:
 *     · low_heap()      — 오래 살거나 크기가 늘어나는 것(VM 실행 구조 · 자라는 버퍼). proven 의 힙(`proven_heap_allocator`)이고,
 *                         `make alloccheck` 빌드(-DPROVEN_ALLOC_CHECK)에서는 블록을 아는 할당기로 감싸 남의 블록 해제 · 두 번 해제 ·
 *                         크기가 틀린 realloc 을 그 자리에서 멈춘다. 보통 빌드에서는 비용 0.
 *     · low_scratch_*   — 한 패스(함수 하나) 안에서만 쓰는 작업 배열. 필요한 바이트를 한 덩이로 받아 proven 아레나로 나눠 주고,
 *                         패스 끝에서 한 번에 돌려준다(배열마다 free 하지 않는다 — 짝은 open/close 다).
 *     · proven_pool     — 쓰지 않는다: 크기가 같은 블록을 받았다 돌려주는 자리가 없다(그린스레드 스택은 돌려주지 않고, VM 활성
 *                         기록은 자기 재사용 목록이 있다). 그런 자리가 생기면 그때 쓴다.
 *   짝: low_alloc · low_zalloc · low_realloc ↔ low_free (모두 low_heap 에서) · low_scratch_open ↔ low_scratch_close.
 */
#include <stdbool.h>
#include <stdalign.h>
#include "proven/allocator.h"
#include "proven/arena.h"
#include "proven/types.h"

/* ★★ RFC-0197 F5 — **처리기의 힙은 실패를 돌려주지 않는다.** 못 받으면 그 자리에서 «out of memory» 를 말하고 1 로 끝난다.
 *   전엔 부르는 쪽 197 곳이 저마다 보았고, 본 자리도 많은 수가 «그냥 그만두기» 라서 잘린 C 나 잘린 소스를 종료 코드 0 으로 냈다
 *   (할당 실패 주입 6,720 번에 571 번). 그래서 아래 low_alloc · low_zalloc · low_realloc · low_heap() 의 답은 널이 아니다.
 *   실패가 **답**인 자리 — VM 이 사용자 프로그램에 주는 힙과 프로그램을 따라 자라는 표 — 만 low_try_* 를 쓴다(`none` · E-VM-OOM). */
proven_allocator_t low_heap(void);
proven_allocator_t low_heap_try(void);
[[noreturn]] void low_oom(proven_size_t want);

#define LOW_ALIGN ((proven_size_t)alignof(max_align_t))

static inline void *low_alloc(proven_size_t n) {
    proven_allocator_t h = low_heap();
    proven_result_mem_mut_t r = h.alloc_fn(h.ctx, n ? n : 1, LOW_ALIGN);
    return proven_is_ok(r.err) ? (void *)r.value.ptr : (void *)0;
}
/* 정렬을 지정해 받는다(`align n` 계약의 바이트 · 2 의 거듭제곱). 짝은 low_free. */
static inline void *low_alloc_aligned(proven_size_t n, proven_size_t al) {
    proven_allocator_t h = low_heap();
    proven_result_mem_mut_t r = h.alloc_fn(h.ctx, n ? n : 1, al < LOW_ALIGN ? LOW_ALIGN : al);
    return proven_is_ok(r.err) ? (void *)r.value.ptr : (void *)0;
}
static inline void *low_zalloc(proven_size_t n, proven_size_t sz) {
    if (sz && n > (proven_size_t)-1 / sz) low_oom((proven_size_t)-1);
    proven_size_t b = n * sz;
    void *p = low_alloc(b);
    __builtin_memset(p, 0, b ? b : 1);
    return p;
}
/* `old` 는 지금 블록의 바이트 수다(proven 의 realloc 은 그것을 받는다 — alloccheck 빌드가 맞는지 본다). 실패하면 옛 블록은 그대로다. */
static inline void *low_realloc(void *p, proven_size_t old, proven_size_t n) {
    if (!p) return low_alloc(n);
    proven_allocator_t h = low_heap();
    proven_result_mem_mut_t r = h.realloc_fn(h.ctx, p, old, n ? n : 1, LOW_ALIGN);
    return proven_is_ok(r.err) ? (void *)r.value.ptr : (void *)0;
}
static inline void low_free(void *p) {
    if (!p) return;
    proven_allocator_t h = low_heap();
    h.free_fn(h.ctx, p);
}
/* 실패를 널로 돌려주는 짝(위의 ★★). 푸는 것은 같은 low_free 다. */
static inline void *low_try_alloc(proven_size_t n) {
    proven_allocator_t h = low_heap_try();
    proven_result_mem_mut_t r = h.alloc_fn(h.ctx, n ? n : 1, LOW_ALIGN);
    return proven_is_ok(r.err) ? (void *)r.value.ptr : (void *)0;
}
static inline void *low_try_zalloc(proven_size_t n, proven_size_t sz) {
    if (sz && n > (proven_size_t)-1 / sz) return (void *)0;
    void *p = low_try_alloc(n * sz);
    if (p) __builtin_memset(p, 0, n * sz);
    return p;
}
static inline void *low_try_realloc(void *p, proven_size_t old, proven_size_t n) {
    if (!p) return low_try_alloc(n);
    proven_allocator_t h = low_heap_try();
    proven_result_mem_mut_t r = h.realloc_fn(h.ctx, p, old, n ? n : 1, LOW_ALIGN);
    return proven_is_ok(r.err) ? (void *)r.value.ptr : (void *)0;
}

/* ★ W-20261209-1712 — op 마다의 표(전엔 [IR_MAXOPS] 고정 칸). 필요한 칸 수까지 늘리고 새 칸은 0 으로 둔다.
 *   못 늘리면 컴파일을 **멈춘다**(반만 찬 표로 초록을 내지 않는다 — 표 하나가 모자라 답이 틀어지느니 멈춘다).
 *   쓰는 법: `LOW_FIT(g_x, g_x_cap, ir->ndefs);` — g_x 는 원소 포인터(2 차원이면 `char (*g_x)[96]`), 칸 수는 *원소* 수. */
void *low_fit(void *p, proven_size_t *cap, proven_size_t need, proven_size_t elt);
/* ★★ RFC-0197 F4 — 모자라면 조용히 덜 보던 고정 칸 대신 쓰는 지역 표. `LOW_TABLE(T, t, 상한);` 은 상한 + 1 칸을 0 으로 받고(칸 수는 t_cap),
 *   블록을 나갈 때 놓는다. 상한은 «그보다 많을 수 없는 수»(폼의 수 · 블록의 자식 수)라야 한다. */
#define LOW_COUNTOF(a) (sizeof(a) / sizeof((a)[0]))
void *low_need(proven_size_t n, proven_size_t sz);
static inline void low_free_at(void *pp) { void *p; __builtin_memcpy(&p, pp, sizeof p); low_free(p); }
#define LOW_TABLE(T, name, bound) \
    const proven_size_t name##_cap = (proven_size_t)(bound) + 1; \
    __attribute__((cleanup(low_free_at))) T *name = low_need(name##_cap, sizeof(T))
#define LOW_FIT(p, cap, need) ((p) = low_fit((p), &(cap), (need), sizeof *(p)))

/* 한 패스의 작업 배열. open 에 그 패스가 받을 바이트의 합(배열마다 정렬 몫을 더해)을 준다. */
typedef struct { void *back; proven_arena_t a; } low_scratch_t;
static inline proven_size_t low_scratch_need(proven_size_t n, proven_size_t sz) {   /* 배열 하나의 몫(정렬 여유 포함) */
    return (sz && n > ((proven_size_t)-1 - LOW_ALIGN) / sz) ? (proven_size_t)-1 : (n ? n : 1) * (sz ? sz : 1) + LOW_ALIGN;
}
static inline bool low_scratch_open(low_scratch_t *s, proven_size_t bytes) {
    s->back = low_alloc(bytes);
    if (!s->back) { s->a = proven_arena_create((proven_mem_mut_t){ 0 }); return false; }
    s->a = proven_arena_create((proven_mem_mut_t){ .ptr = (proven_byte_t *)s->back, .size = bytes });
    return true;
}
static inline void *low_scratch_zalloc(low_scratch_t *s, proven_size_t n, proven_size_t sz) {
    if (!s->back) return (void *)0;
    proven_size_t b = (n ? n : 1) * (sz ? sz : 1);
    proven_result_mem_mut_t r = proven_arena_alloc_aligned(&s->a, b, LOW_ALIGN);
    if (!proven_is_ok(r.err)) return (void *)0;
    for (proven_size_t i = 0; i < b; i++) r.value.ptr[i] = 0;
    return r.value.ptr;
}
static inline void low_scratch_close(low_scratch_t *s) {
    proven_arena_destroy(&s->a);
    low_free(s->back); s->back = (void *)0;
}
/* ★ RFC-0197 F4 — 늘어나는 아레나(구문 나무용). 덩이를 이어 붙이므로 준 주소는 움직이지 않고, 끝은 기억 장치뿐이다.
 *   (전엔 원문 × 256 바이트 한 덩이였다 — 제네릭 복제처럼 원문보다 크게 불어나는 나무가 «너무 크다» 로 거절됐다.) */
typedef struct low_chunk low_chunk_t;
typedef struct { low_chunk_t *top; proven_size_t first; } low_arena_t;
proven_allocator_t low_arena_allocator(low_arena_t *a);
void low_arena_free(low_arena_t *a);

#endif
