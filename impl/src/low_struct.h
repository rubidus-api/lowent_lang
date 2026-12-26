/* low_struct — 가약 CFG 를 구조(block · loop · if · switch · 이른 나감)로 되살린다 (lowend RFC-0002 §6.5 B3-3).
 *
 * 값과 타입은 모른다. 낸 것은 **차례 있는 토큰 목록**이고(여는 토큰과 END 가 짝), G-IR 를 내는 쪽 · `--emit-struct` · 시험이 같은 목록을 걷는다.
 *
 *   BLOCK t      한 번 도는 영역. 끝나면(또는 그리로 나가면) 블록 t 의 글이 바로 뒤에 온다. 결과 = t 에서 살아 있는 것.
 *   LOOP h y     머리가 h 인 루프. y 는 루프의 결과가 가는 자리(없으면 LOW_CFG_NONE — 그 뒤에 UNREACHABLE).
 *   CONT h       루프 몸을 감싼 블록. h 로 되돌아가는 것은 이 블록을 나가는 것이고, 그 뒤의 NEXT 가 다음 바퀴다.
 *                (`next` 는 루프 몸의 끝에만 올 수 있다 — if 안에서는 못 쓴다.)
 *   CODE b       CFG 블록 b 의 명령(분기 낱말 제외).
 *   IF           b 의 `brz`: 값이 0 이 아니면 이 갈래, 아니면 ELSE 갈래(늘 YIELD). 0 의 목표는 if 뒤에 온다.
 *   SWITCH n     CASE 0..n-1 과 DEFAULT. DEFAULT 갈래는 YIELD 이고 기본 목표는 switch 뒤에 온다.
 *   EXIT k t     k 겹 바깥 영역(if · case 갈래도 한 겹, switch 자체는 아니다)을 끝내고 블록 t 로. k = 0 은 가장 안쪽 영역.
 *   YIELD        값 없이 지금의 갈래를 끝낸다(if · switch 다음 글로).
 *   RETURN · HALT(panic) · UNREACHABLE
 *
 * 자리의 법: 바로 지배하는 이가 루프 안인데 자기는 밖인 블록은 그 루프(가장 바깥) **뒤**에 둔다. 앞으로 들어오는 변이 둘 이상이면
 * 바로 지배하는 이의 BLOCK 뒤에, 하나면 그 변의 자리에 그대로 편다. 그래서 자연 루프 밖의 명령은 LOOP 안에 없다. */
#ifndef LOW_STRUCT_H
#define LOW_STRUCT_H

#include <stdbool.h>
#include <stdint.h>
#include "low_ir.h"
#include "low_cfg.h"

typedef enum {
    LOW_S_BLOCK, LOW_S_LOOP, LOW_S_CONT, LOW_S_CODE, LOW_S_IF, LOW_S_ELSE, LOW_S_SWITCH, LOW_S_CASE, LOW_S_DEFAULT,
    LOW_S_END, LOW_S_EXIT, LOW_S_YIELD, LOW_S_NEXT, LOW_S_RETURN, LOW_S_HALT, LOW_S_UNREACHABLE
} low_stok_kind;

typedef struct {
    uint8_t  kind;   /* low_stok_kind */
    uint32_t a;      /* 블록 번호 (BLOCK t · LOOP h · CONT h · CODE b · IF b · SWITCH b · EXIT t) · CASE i */
    uint32_t b;      /* LOOP 의 y · SWITCH 의 n · EXIT 의 k */
} low_stok;

typedef struct {
    low_stok   *tok;
    uint32_t    n, cap;
    const char *error;   /* 성공이면 NULL */
} low_struct_t;

/* g 는 가약이어야 한다(아니면 false). 어느 쪽이든 low_struct_free 를 부를 수 있다. */
[[nodiscard]] bool low_struct_build(const low_ir_ins_t *code, const low_cfgraph_t *g, low_struct_t *s);
void low_struct_free(low_struct_t *s);

/* `--emit-struct` — 글(`struct 1`). 짓지 못한 op 이 있으면 false. */
bool low_struct_dump(const low_ir_t *ir, low_out_t *out);

#endif
