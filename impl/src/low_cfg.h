/* low_cfg — 스택 IR 한 op 의 제어 흐름 그래프 (lowend RFC-0002 §6.5 B3-1).
 *
 * 분기 낱말은 `br` · `brz` · `switch` 셋이고, `ret` · `panic` 은 거기서 끝난다. `try` 는 오류면 함수 밖으로 나가지만
 * 함수 안의 변이 아니므로 블록을 끊지 않는다(G-IR 로 내릴 때 그 자리에서 가른다 — W3).
 * `switch N` 뒤에는 `br` 이 N+1 칸 있고, VM 은 그 가운데 한 칸으로 뛴다: 칸마다 블록 하나다.
 *
 * 블록은 **닿는 것만** 남기고 명령 차례로 번호를 매긴다(0 번이 들머리). `succ` 의 차례는 낱말이 정한다:
 *   brz    [0] = 값이 0 일 때의 목표, [1] = 다음 명령(값이 0 이 아닐 때)
 *   switch [i] = i 번째 칸(마지막이 default)
 * 목표가 코드 길이와 같으면(끝을 지남) 변이 없다. 그보다 크거나 `switch` 의 칸이 `br` 이 아니면 짓지 않는다. */
#ifndef LOW_CFG_H
#define LOW_CFG_H

#include <stdbool.h>
#include <stdint.h>
#include "low_ir.h"

#define LOW_CFG_NONE UINT32_MAX

typedef struct {
    uint32_t first, end;       /* 명령 [first, end) */
    uint32_t succ_at, nsucc;   /* low_cfgraph_t.succ 의 자리 */
    uint32_t pred_at, npred;   /* low_cfgraph_t.pred 의 자리 */
    uint32_t rpo;              /* 역후위 차례의 번호 */
    uint32_t idom;             /* 바로 위 지배자 — 들머리는 LOW_CFG_NONE */
    bool     loop_head;        /* 뒤 변(목표가 출발을 지배하는 변)이 들어온다 */
} low_cfg_block;

typedef struct {
    low_cfg_block *blocks;
    uint32_t       nblocks;
    uint32_t      *succ, *pred;
    uint32_t       nedges;
    uint32_t      *order;          /* 역후위 차례의 블록 번호 nblocks 개 */
    uint32_t       unreachable;    /* 버린 명령의 수 */
    uint32_t       nloops;         /* 루프 머리의 수 */
    bool           reducible;      /* 되돌아가는 변의 목표가 모두 출발을 지배한다 */
    const char    *error;          /* 짓지 못한 까닭 (성공이면 NULL) */
} low_cfgraph_t;

/* 성공하면 true. 실패하면 false 이고 g->error 에 까닭이 있다. 어느 쪽이든 low_cfg_free 를 부를 수 있다.
 * ncode 가 0 이면 블록 없는 그래프다. */
[[nodiscard]] bool low_cfg_build(const low_ir_ins_t *code, proven_size_t ncode, low_cfgraph_t *g);
void low_cfg_free(low_cfgraph_t *g);

/* `--emit-cfg` — 단위의 op 마다 그래프를 글(`cfg 1`)로 낸다. 짓지 못한 op 이 있으면 false. */
bool low_cfg_dump(const low_ir_t *ir, low_out_t *out);

#endif
