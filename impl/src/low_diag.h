// low_diag.h — diagnostics for the shared front-end.
// Errors are values (proven house style): collected into an array, not thrown.
// The registry mirrors SPEC-MINI §3.1 (E-DOT-* lexer/parser, E-HEAD-*, E-FORM-*).
#ifndef LOW_DIAG_H
#define LOW_DIAG_H

#include "proven/types.h"
#include <string.h>

typedef enum {
    LOW_SEV_ERROR = 0,
    LOW_SEV_WARNING,
    LOW_SEV_NOTE,
} low_severity_t;

// RFC-0179: optional machine-applicable source edit attached at emit sites that
// KNOW both the exact range and replacement text. Never guessed post-hoc.
typedef enum {
    LOW_EDIT_NONE = 0,
    LOW_EDIT_CERTAIN,
    LOW_EDIT_GUESS,
} low_edit_cert_t;

typedef struct {
    low_edit_cert_t cert;
    proven_u32      from_line;  // 1-based inclusive
    proven_u32      from_col;   // 1-based inclusive (byte col)
    proven_u32      to_line;    // 1-based exclusive
    proven_u32      to_col;     // 1-based exclusive (byte col)
    char            text[1024]; // replacement UTF-8 text ("" for deletion)
} low_edit_t;

typedef struct {
    low_severity_t sev;
    const char    *code;   // stable code, e.g. "E-DOT-DOUBLE" (static string)
    const char    *msg;    // human render (static string, or points into `detail`)
    proven_u32     line;   // 1-based
    proven_u32     col;    // 1-based
    // self-contained buffer for formatted runtime messages.
    // ★ 96 → 256 (2026-08-07): 이름을 **대는** 진단이 늘면서 96 바이트가 문장을 잘랐다.
    //   자른 진단은 자리를 반만 짚는다 — 그럴 바에는 버퍼가 큰 편이 싸다.
    // ★ 256 → 1024 (2026-11-13 · W-20261113-0943 · 소유자 «오류 메시지 길이를 좀 늘리죠. 1024 바이트면 적당하지 않을까요»): 255 바이트에서
    //   E-STACK-BUDGET 같은 진단의 끝이 잘렸다(무엇을 고치라는 말이 뒤에 있었다).
    char           detail[1024];
    // ★ optional STABLE repair id, e.g. "R-CALC-TO-PROC" (static string), NULL if none.
    //   The primary user is an AI: a stable code says WHAT is wrong, a repair id says HOW to
    //   fix it — both machine-actionable, neither requiring prose parsing (REQ-0003). Set only
    //   at emit sites that KNOW the fix from context; never guessed post-hoc.
    const char    *repair;
    // ★★★ **어느 파일인가** (2026-08-06 · 단계 V). 한 단위가 여러 파일이고 **줄 번호는
    //   파일마다 1 부터 다시 시작**하므로, 줄만으로는 자리를 못 짚는다. NULL = 안 실림
    //   (아직 노드를 아는 자리에서만 싣는다 — 없는 것을 지어내지 않는다).
    const char    *file;
    // Optional edit proposal (RFC-0179). Embedded by value so array realloc/destroy leaks 0 bytes.
    low_edit_t     edit;
} low_diag_t;

static inline void low_diag_set_edit(low_diag_t *d, low_edit_cert_t cert,
                                     proven_u32 fl, proven_u32 fc,
                                     proven_u32 tl, proven_u32 tc,
                                     const char *text) {
    if (!d || cert == LOW_EDIT_NONE || !text) return;
    if (fl == 0 || fc == 0 || tl == 0 || tc == 0) return;
    if (fl > tl || (fl == tl && fc > tc)) return;
    size_t n = strlen(text);
    if (n >= sizeof d->edit.text) return;
    d->edit.cert = cert;
    d->edit.from_line = fl;
    d->edit.from_col = fc;
    d->edit.to_line = tl;
    d->edit.to_col = tc;
    memcpy(d->edit.text, text, n);
    d->edit.text[n] = '\0';
}

// ★★★ **진단의 문장** (2026-09-14). 이름을 대는 진단은 문장을 자기 `detail` 에 짓고 `msg` 를 NULL 로 둔다 —
//   `msg` 가 `detail` 을 가리키게 하면 진단 배열이 커질 때(재할당) 그 포인터가 옛 자리를 가리킨다.
//   렌더러는 언제나 이 함수로 읽는다.
static inline const char *low_diag_text(const low_diag_t *d) {
    return d->msg ? d->msg : d->detail;
}

#endif // LOW_DIAG_H
