/* low_cbe_prune.h — 생성된 C 를 맨 바깥 항목으로 가른 표. 앞머리 걷어 내기(low_cbe_prune.c)와 모듈로 나누기(low_cbe_split.c)가 함께 쓴다. */
#ifndef LOW_CBE_PRUNE_H
#define LOW_CBE_PRUNE_H
#include "low_out.h"
enum { PI_CODE, PI_DEFINE, PI_KEEP, PI_COND, PI_ELSE, PI_ENDIF, PI_EXTERN };
typedef struct {
    proven_size_t s, e;         // 글의 구간
    proven_u32 d0, d1;          // 정의하는 이름 [d0, d1) — defs[]
    proven_u32 r0, r1;          // 쓰는 이름 [r0, r1) — refs[]
    proven_i32 up;              // 감싸는 `#if` 항목(-1 = 없음)
    proven_i32 head;            // `#else` · `#endif` 가 닫는 `#if`
    proven_u8 kind;
    bool live;
} pr_item_t;
typedef struct { const char *p; proven_u32 n, first; bool is_static; } pr_name_t;   // first = 이 이름을 정의하는 항목의 사슬(link[] · 0 = 끝)
typedef struct { proven_u32 item, next; } pr_link_t;
typedef struct {
    const char *b; proven_size_t n;
    pr_item_t *it; proven_size_t nit, cit;
    pr_name_t *nm; proven_size_t nnm, cnm;
    proven_u32 *hash; proven_size_t nhash;
    proven_u32 *defs; proven_size_t ndefs, cdefs;
    proven_u32 *refs; proven_size_t nrefs, crefs;
} pr_t;
bool pr_id0(char c);
bool pr_id(char c);
proven_u32 pr_intern(pr_t *t, const char *p, proven_size_t n);
proven_size_t pr_skip(const pr_t *t, proven_size_t i);
void pr_refs_in(pr_t *t, proven_size_t s, proven_size_t e);
bool pr_split(pr_t *t, proven_size_t prog);
#endif
