/*
 * low_depth — C 뒤끝이 «부름의 깊이를 세야 하는 op» 을 고르는 셈 (W-20261209-1712).
 *
 * ★★ 전에는 low_cbe.c 의 cbe_mark_depth 가 op × op 표(`adj[IR_MAXOPS][IR_MAXOPS]`)에 도달 폐포를 지었다 — 칸은 N²,
 *   셈은 N³ 이다(op 512 개면 1.3 억 번, 65535 개면 표만 4.3 GB). op 한도를 동적으로 바꾸면서(65535 를 보장) 같은 답을
 *   그래프 셈으로 낸다: 강연결 성분(Tarjan) · 합집합 찾기 · 순환 없는 덩어리의 가장 긴 사슬 — 모두 op 과 간선 수에 비례한다.
 * ★ 같은 답인가: tests/run_tests.c 가 옛 셈(표 · 폐포 · 고정점 · 높이)을 그대로 옮긴 판과 무작위 그래프로 맞댄다.
 *
 * low_depth_solve(n, off, dst, canon, nd)
 *   n 개의 op · 간선 off/dst(CSR — off[i]..off[i+1] 이 i 가 부르는 op 들, 겹쳐도 된다) · canon[i] = 같은 심볼의 대표
 *   (없으면 SIZE_MAX, n 이상이면 없는 것으로 본다) · nd[i] = 들어올 때 «센다» 의 씨앗, 나갈 때 답.
 *   ① 순환(강연결 성분 둘 이상 · 자기 간선)에 든 op 은 센다
 *   ② 센다가 하나라도 든 «방향을 잊은 연결 덩어리»(간선 + canon)는 통째로 센다 — 옛 셈의 폐포 간선은 같은 덩어리 안에서만 선다
 *   ③ 나머지(순환이 없다)의 높이 = 가장 긴 사슬의 op 수 — 128 을 넘는 것이 있으면 모두 센다
 *   메모리가 모자라면 false 를 내고 nd 는 모두 true 다(세는 쪽이 안전하다 — 답은 같고 느릴 뿐).
 */
#ifndef LOW_DEPTH_H
#define LOW_DEPTH_H
#include <stddef.h>
#include <stdbool.h>
bool low_depth_solve(size_t n, const size_t *off, const size_t *dst, const size_t *canon, bool *nd);
#endif
