#ifndef LOW_REFS_H
#define LOW_REFS_H
/* low_refs.h — `lowentc refs`: 이 이름을 어디서 쓰는가 (RFC-0174 §8-1 · 2026-12-28).
 *
 *   두 자료를 자리(파일 · 줄 · 칸)로 잇는다.
 *     ① 단형화 **앞**의 원문에서 모은 낱말 전부 (`low_refs_survey`) — 틀의 몸도 들어 있다.
 *     ② 타입 검사기가 실제로 푼 이름 (`low_refs_note`) — 칸의 주인, 불린 op 의 모듈을 안다. 제네릭은 찍은 사본에서 풀린다.
 *   ①에 있고 ②가 답하지 못한 자리는 «확인 못 함» 으로 낸다. 빠졌다고 말하지 않는 빠짐이 없게 하려는 짜임이다. */
#include "low_cst.h"
#include "low_out.h"
typedef enum { LOW_REF_READ, LOW_REF_WRITE, LOW_REF_INIT, LOW_REF_MATCH, LOW_REF_CALL } low_ref_kind_t;
extern bool g_refs_on;
void low_refs_survey(const low_parse_result_t *pr, bool raw);   // raw: 다시 쓰기 전의 원문(낱말만) — `object 특성` · `parallel 부름` 이 아직 제 이름이다
void low_refs_walk_calls(const low_cst_t *form, void (*f)(void *ctx, const low_cst_t *form, const low_cst_t *atom), void *ctx);
void low_refs_note_(low_ref_kind_t k, proven_u8str_view_t mod, proven_u8str_view_t owner, proven_u8str_view_t name,
                    const low_cst_t *form, const low_token_t *at);
#define low_refs_note(k, mod, owner, name, form, at) do { if (g_refs_on) low_refs_note_((k), (mod), (owner), (name), (form), (at)); } while (0)
/* what == NULL 이면 전부(탭으로 가른 줄). 답: 0 찾았다 · 1 그 이름의 선언이 없다 · 3 찾았지만 «확인 못 함» 이 있다 */
int  low_refs_print(const char *what, low_out_t *out);
#endif
