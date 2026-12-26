/* low_live — 스택 IR 한 op 의 생존과 합류 자리의 매개변수 (lowend RFC-0002 §6.5 B3-2).
 *
 * 변수는 지역(0 .. LOW_LIVE_STACK0-1)과 **스택 자리**(LOW_LIVE_STACK0 + k, 바닥에서 k 번째)다.
 * 블록의 매개변수 = 그 블록에 **갈라져 온**(정의 자리의 지배 경계) 변수 가운데 거기서 **살아 있는** 것(가지친 SSA).
 * G-IR 로 내릴 때 만남 자리 · 루프 머리의 영역이 이것을 결과 · 매개변수로 나른다. 영역에 블록 매개변수밖에 없어 φ 는 따로 없다.
 *
 * 규칙:
 *   · 매개변수가 아닌 지역은 들머리에서 0 이다(VM 과 C 뒤끝이 그렇게 시작한다) — 살아서 들어오면 `zero` 로 알린다.
 *   · 주소를 잡힌 지역(`ref.local` · `mref.local`)은 메모리 칸에 살고 여기서 나르지 않는다(`slot`).
 *   · `stack.pop`(받는 지역 있는 꼴)은 비었으면 지역을 두므로 읽고 쓴다.
 *   · `mut_ref` 를 든 지역이 있는 op 은 짓지 않는다: 그 지역에 담는 것은 지역이 아니라 가리키는 값을 바꾼다(B3-6 의 일). `asm` 몸도 같다. */
#ifndef LOW_LIVE_H
#define LOW_LIVE_H

#include <stdbool.h>
#include <stdint.h>
#include "low_ir.h"
#include "low_cfg.h"

#define LOW_LIVE_STACK0 64u   /* 첫 스택 자리의 변수 번호 */

typedef struct {
    uint32_t  nvars;      /* LOW_LIVE_STACK0 + 가장 깊은 스택 */
    uint32_t  words;      /* 비트 집합 하나의 64 비트 낱말 수 */
    uint32_t *depth;      /* 블록 들머리의 스택 깊이 */
    uint64_t *in;         /* 블록마다 words 개 — 들머리에서 살아 있는 변수 */
    uint64_t *param;      /* 블록마다 words 개 — 그 블록의 매개변수 */
    uint64_t  slot;       /* 주소를 잡힌 지역 */
    const char *skip;     /* 짓지 않은 까닭 (오류가 아니다) */
    const char *error;    /* 앞뒤가 맞지 않는 IR (성공이면 NULL) */
} low_live_t;

/* g 는 d->code 의 그래프. 성공(또는 skip)하면 true. 어느 쪽이든 low_live_free 를 부를 수 있다. */
[[nodiscard]] bool low_live_build(const low_ir_t *ir, const low_ir_def_t *d, const low_cfgraph_t *g, low_live_t *l);
void low_live_free(low_live_t *l);

static inline bool low_live_bit(const uint64_t *set, const low_live_t *l, uint32_t block, uint32_t var) {
    return (set[(size_t)block * l->words + var / 64] >> (var % 64)) & 1u;
}

/* `--emit-live` — 글(`live 1`). 짓지 못한(error) op 이 있으면 false. */
bool low_live_dump(const low_ir_t *ir, low_out_t *out);

#endif
