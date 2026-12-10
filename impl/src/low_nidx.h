/*
 * low_nidx — 이름 → 번호들의 색인 (W-20261209-1712 · op 한도를 동적으로).
 *
 * ★★ 왜: 이름으로 op · 서명 · 폼을 찾는 자리들이 찾을 때마다 표를 **처음부터 훑었다**. op 이 N 개면 N² 이다 —
 *   2026-12-09 실측 4000 op 단위에서 문자열 견줌 16.8 억 번, 시간의 약 70 %(sig_find · ct_find_op · rg_ret_is_ref).
 * ★★ 뜻은 그대로: 같은 이름의 번호들을 **넣은 차례대로** 돌려준다. 부르는 쪽은 전처럼 자기 조건을 차례로 걸어
 *   «처음 맞는 것» 을 고른다 — 훑기와 답이 같다(번호는 오름차순으로만 넣는다 · 넣는 쪽이 지킨다).
 *
 *   low_nidx_t ix = { 0 };
 *   low_nidx_add(&ix, name, i);                       // i 는 늘어나기만 한다
 *   for (int64_t i = low_nidx_first(&ix, name); i >= 0; i = low_nidx_next(&ix, i)) …
 *   low_nidx_free(&ix);
 *
 * 메모리가 모자라면 add 가 false 를 내고 색인은 **못 쓰는 것**(ok=false)으로 남는다 — 부르는 쪽은 그때 옛 훑기로 간다.
 */
#ifndef LOW_NIDX_H
#define LOW_NIDX_H
#include <stdint.h>
#include <stdbool.h>
#include "proven/u8str.h"

typedef struct {
    uint32_t *slot;    // 해시 칸: 그 이름의 첫 번호 + 1 (0 = 빈 칸)
    uint32_t  scap;    // 칸 수(2 의 거듭제곱)
    uint32_t  nname;   // 서로 다른 이름 수
    uint32_t *next;    // 번호마다: 같은 이름의 다음 번호 + 1 (0 = 끝)
    uint32_t *last;    // 번호마다(첫 번호 자리에서만 뜻): 그 이름의 마지막 번호
    proven_u8str_view_t *key;   // 번호마다의 이름(빈 이름 = 넣지 않은 번호)
    uint32_t  ncap;    // next/last/key 의 칸 수
    bool      ok;      // 한 번이라도 넣었고 모자람이 없었다
    bool      broken;  // 넣다가 모자랐다 — 이 색인을 믿지 않는다
} low_nidx_t;

bool    low_nidx_add(low_nidx_t *ix, proven_u8str_view_t name, uint32_t i);
int64_t low_nidx_first(const low_nidx_t *ix, proven_u8str_view_t name);
int64_t low_nidx_next(const low_nidx_t *ix, int64_t i);
void    low_nidx_free(low_nidx_t *ix);
static inline bool low_nidx_usable(const low_nidx_t *ix) { return ix->ok && !ix->broken; }

// ── 폼 배열의 이름 색인 — 폼(`LOW_CST_FORM`, 낱말 둘 이상)의 **둘째 칸이 원자**면 그 낱말로 넣는다.
//   `fn f …` · `proc f …` · `actor a …` · `struct s …` 처럼 «머리 + 이름» 꼴을 이름으로 찾는 훑기들이 쓴다.
//   부르는 쪽은 후보를 차례로 받아 **자기 조건**(머리 낱말 등)을 그대로 건다 — 훑기와 답이 같다.
//   폼 배열(주소 · 수)이 바뀌면 다시 짓는다. 한 걸음 안에서 폼을 **제자리에서** 바꾸는 곳에서는 쓰지 않는다.
#include "low_cst.h"
typedef struct { low_nidx_t ix; low_cst_t *const *forms; proven_size_t n; } low_formidx_t;
const low_nidx_t *low_formidx(low_formidx_t *fx, low_cst_t *const *forms, proven_size_t n);   // 못 쓰면 NULL
void low_formidx_free(low_formidx_t *fx);
#endif
