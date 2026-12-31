/* low_ir_stmt.c — 문(statement) 하강.
 *
 * ★ `low_ir.c` 에서 **떼어 왔다** (2026-08-31, WO-0165 · X-0011). 뜻은 한 줄도 안 바꿨다.
 *   증명은 `scripts/check-emit-identical.py`(코퍼스 342 단위 `--emit-c`·`--ir` 바이트 동일).
 *
 * ★★ 왜 여기인가. 남은 구획의 경계를 다시 재니(실측):
 *       식 하강  2,416 줄 · 나가는 **20** · 들여오는 19   ← 양방향, 잘라도 헤더만 두꺼워진다
 *       **문 하강 3,441 줄 · 나가는 0 · 들여오는 28**      ← **층이 한 방향**이다
 *   문은 식을 부르지만 **식은 문을 안 부른다**. 그 한 방향이 이 선의 근거다.
 *
 * ★★★ 들여오는 28 은 대부분 **공용 어휘**다(`veq`·`is_atom`·`ir_emit`…). `low_ir_priv.h` 가
 *   어휘와 **진짜 결합**을 나누어 적는다 — 짧아야 하는 것은 결합이다.
 */
#include "low_nidx.h"   // ★ W-20261209-1712
#include "low_mem.h"   /* ★ W-20261112-0207 — proven 할당기(low_heap · low_scratch) */
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */
#include "low_typecheck.h"
#include "low_ir_priv.h"

#include "low_hwm.h"
#include "low_ir.h"
#include "low_ir_priv.h"
#include "low_arity.h"
#include <limits.h>
#include <unistd.h>   // ★ getpid — 번역 때 답 간직의 임시 이름(RFC-0015 §6.4)
#include "low_version.h"
#include "low_smt.h"
#include <stdarg.h>   // ★ 증명 운반 검사(cert_put)의 가변 인자
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>     // ★ 디렉터리 순회 (RFC-0069 §6 — opendir/readdir/closedir)
#include "low_sha256.h"
#include "low_sha512.h"        // ★ SHA-256 **한 벌** — VM 은 컴파일, 백엔드는 문자열화
#include "proven_sys_random.h" // ★ 난수 리프 (RFC-0090 N3b) — OS 엔트로피 한 자리
#include "proven_sys_time.h"   // ★ 시계 리프 (RFC-0090 N1) — proven_c_lib 이 이미 준다
#include <sys/socket.h> // ★ 소켓 리프 (socketpair/send/recv — cap net)
#include <netinet/in.h> // ★ 네트워크 면 (sockaddr_in · TCP loopback)
#include <arpa/inet.h>  // ★ htons/htonl
#include <unistd.h>     // ★ close (소켓/파일 fd)
#include <sys/stat.h>   // ★ 파일 타입 질의 (RFC-0069 §6 — stat/S_ISDIR/S_ISREG)
#include <errno.h>      // ★ readdir 의 끝(NULL·errno==0) vs 오류(NULL·errno!=0) 를 가른다
#include <termios.h>    // ★ cap tty — raw 모드(에코·행버퍼 끄기)
#include <sys/ioctl.h>  // ★ cap tty — 화면 크기(TIOCGWINSZ)
#include <ucontext.h>   // ★★★ green thread — 태스크 중단(yield)을 위한 코루틴(VM 오라클 전용)
#include "low_token.h"
#include "low_diag.h"
#include "low_blake3.h"
#include "low_smt.h"    /* ★ REQ-0004: 손으로 넣던 관계 특수경우들을 **일반 절차**로 (후속 M) */

// ── statement lowering ────────────────────────────────────────────────────────

 void ir_block(ir_ctx_t *c, const low_cst_t *blk);
static void ir_stmt_inner(ir_ctx_t *c, const low_cst_t *f);

static proven_size_t form_block_index(const low_cst_t *f) {
    for (proven_size_t i = 0; i < f->nkids; i++)
        if (f->kids[i]->kind == LOW_CST_BLOCK) return i;
    return f->nkids;
}

// ★★ RFC-0135 S2 (D11) — 걸린 돌려주기를 깊이 `depth` 까지 넣는다(안쪽부터 — 선언의 거꾸로). 받지 못한 것(none)은 건너뛴다.
static void ir_release_one(ir_ctx_t *c, proven_size_t d);
static void ir_release_down_to(ir_ctx_t *c, proven_size_t depth) {
    for (proven_size_t d = g_nrel; d-- > depth; ) ir_release_one(c, d);
}
static void ir_release_one(ir_ctx_t *c, proven_size_t d) {
    ir_emit(c, IRW_LOAD, (proven_i64)g_relslot[d]);
    ir_emit(c, IRW_HASVAL, 0);
    proven_size_t skip = ir_emit(c, IRW_BRZ, 0);
    // 폼은 [send <출처> release (some_value <이름>)] — <이름> 자리에서 받은 그대로의 바이트(슬롯)를 읽는다
    const low_cst_t *rg = g_relform[d]->kids[3];
    while (rg && rg->kind == LOW_CST_GROUP && rg->nkids == 1) rg = rg->kids[0];
    g_relsub_atom = (rg && rg->kind == LOW_CST_FORM && rg->nkids == 2) ? rg->kids[1] : nullptr;
    g_relsub_slot = g_relslot[d];
    ir_node(c, g_relform[d]);
    g_relsub_atom = nullptr;
    ir_emit(c, IRW_DROP, 0);                         // release 는 돌려받았는지(bool)를 답한다 — 여기서는 쓰지 않는다
    ir_at(c, skip)->a = (proven_i64)c->code.len;
}
// ★★ RFC-0132 P1 (§8.1 · §8.2) — `for` 머리의 새 원천. 머리가 읽는 것(끝 · step · 원천 슬라이스)은 들어갈 때 한 번 계산해 숨은
//   지역에 얼린다. `range` 는 넘침 없는 내림(§8.2): 거리 = st>0 ? hi−i : i−lo(감싸는 64 비트 뺄셈), 거리 < |st|(부호 없는
//   비교)면 끝, 아니면 i += st. `count τ n` 은 [0, n) — i < n 을 τ 의 비교로. `for x mut buf` 는 x 를 buf 의 칸으로 바꿔 읽는다.
// 몸 — `where c .` 가 있으면 몸 첫머리에서 거짓이면 다음 바퀴로(continue 와 같은 자리)
static void ir_for_body(ir_ctx_t *c, const low_cst_t *f, proven_size_t b, proven_size_t wi, ir_loop_t *lp) {
    if (wi < b) {
        ir_run(c, f->kids, wi + 1, b - wi - 1);
        proven_size_t br = ir_emit(c, IRW_BRZ, 0);
        if (lp->ncnt >= IR_MAXPATCH) { ir_fail(c, "E-IR-LIMIT", "too many `continue` sites in one loop", f->line); return; }
        lp->cnt[lp->ncnt++] = br;
    }
    ir_block(c, f->kids[b]);
}
// ★★★ RFC-0132 P1 의 `for i count τ n .` 지름길 (2026-10-03, 벤치 새 판이 찾았다). 일반 길은 끝과 셈을 숨은 지역에 얼려
//   두고 셈을 사용자 이름에 베낀다 — 뜻은 옳지만 구간 분석이 그 사슬을 못 좇아 첨자 증명이 죽었다(행렬곱 15/18 → 3/15).
//   명세 §6.5 (8) 이 셈 이름과 머리가 읽은 이름을 몸 안에서 `set` 못 하게 하므로, 끝이 **이름 하나 · 수 · `len <이름>`** 이면
//   바퀴마다 다시 읽어도 같은 값이다 ⇒ `while lt i n . do … set i (add i 1) . end` 와 같은 모양으로 내린다(분석이 아는 모양).
//   ★ 몸이 그 이름들을 `mut_ref` 로 빌려주면(남이 바꿀 수 있다) 일반 길로 돌아간다.
static bool ir_mutref_of(const low_cst_t *nd, proven_u8str_view_t a, proven_u8str_view_t b) {
    if (!nd) return false;
    for (proven_size_t i = 0; i + 1 < nd->nkids; i++)
        if (is_atom(nd->kids[i]) && veq(nd->kids[i]->tok.lex, "mut_ref") && is_atom(nd->kids[i + 1]) &&
            (proven_u8str_view_eq(nd->kids[i + 1]->tok.lex, a) || (b.size && proven_u8str_view_eq(nd->kids[i + 1]->tok.lex, b))))
            return true;
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ir_mutref_of(nd->kids[i], a, b)) return true;
    return false;
}
static bool ir_count_simple(ir_ctx_t *c, const low_cst_t *f, proven_size_t b, proven_size_t wi) {
    if (wi != 5) return false;
    const low_cst_t *e = f->kids[4];
    while (e && e->kind == LOW_CST_GROUP && e->nkids == 1) e = e->kids[0];
    proven_u8str_view_t nm = { 0 };
    bool fnd = false;
    if (is_atom(e)) {
        proven_i64 v;
        if (ir_int_lit(e->tok.lex, &v)) return !ir_mutref_of(f->kids[b], f->kids[1]->tok.lex, nm);
        (void)ir_local_find(c, e->tok.lex, &fnd);
        if (!fnd) return false;
        nm = e->tok.lex;
    } else if (e && e->kind == LOW_CST_FORM && e->nkids == 2 && is_atom(e->kids[0]) && veq(e->kids[0]->tok.lex, "len") && is_atom(e->kids[1])) {
        (void)ir_local_find(c, e->kids[1]->tok.lex, &fnd);
        if (!fnd) return false;
        nm = e->kids[1]->tok.lex;
    } else return false;
    return !ir_mutref_of(f->kids[b], f->kids[1]->tok.lex, nm);
}
static void ir_for_p1(ir_ctx_t *c, const low_cst_t *f, proven_size_t b) {
    proven_u8str_view_t kind = f->kids[2]->tok.lex;
    proven_size_t wi = b;                                          // `where` 의 자리(없으면 b)
    for (proven_size_t q = 2; q < b; q++) if (is_atom(f->kids[q]) && f->kids[q]->tok.kw == LOW_KW_NONE && veq(f->kids[q]->tok.lex, "where")) { wi = q; break; }
    // ★ RFC-0150 Q3 — `count` 는 이제 저자의 이름이 될 수 있다: `for x count. do` 의 셋째 낱말은 원천이다. 세는 꼴(`repeat` 이
    //   풀린 `for i count τ n`)은 그 뒤에 타입 낱말과 끝이 온다 — 모양으로 가른다.
    bool count_shape = veq(kind, "count") && b >= 5 && is_atom(f->kids[3]) && f->kids[3]->tok.kw == LOW_KW_NONE && !veq(f->kids[3]->tok.lex, "where");
    bool counted = is_atom(f->kids[2]) && f->kids[2]->tok.kw == LOW_KW_NONE && (count_shape || veq(kind, "range"));
    bool recur = is_atom(f->kids[2]) && f->kids[2]->tok.kw == LOW_KW_BE;
    bool mutk = is_atom(f->kids[2]) && f->kids[2]->tok.kw == LOW_KW_NONE && veq(kind, "mut");
    if (c->nloops >= IR_MAXLOOP || c->nlocals + 9 > IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "loop nesting too deep", f->line); return; }
    #define HID(v_) proven_size_t v_ = c->nlocals++; c->locals[v_].name = (proven_u8str_view_t){ 0 }
    const proven_i64 W64 = (proven_i64)(IR_TY_KNOWN | 64 | IR_POL_WRAP), S64 = (proven_i64)(IR_TY_KNOWN | IR_TY_SIGNED | 64), U64 = (proven_i64)(IR_TY_KNOWN | 64);
    if (!counted && !recur) {                                      // for x mut buf · for x xs (where 가 붙은 이름·식 원천)
        proven_size_t s0 = mutk ? 3 : 2;
        // ★ 원천이 지역 이름 하나면 숨은 복사를 안 만든다(2026-10-03) — 머리가 읽은 이름은 몸 안에서 못 바꾸고(§6.5 (8)),
        //   `for x mut buf` 는 몸 안에서 buf 를 아예 못 만진다(§6.5 (9)). 복사본에 대한 증명은 분석이 원본으로 못 이어서
        //   `for x mut s do set x 1 . end` 의 칸 쓰기 검사가 남았다(체 벤치 14% 느림).
        bool direct = false; proven_size_t it = 0;
        if (wi == s0 + 1 && is_atom(f->kids[s0]) && f->kids[s0]->tok.kind == LOW_TOK_IDENT &&
            !ir_mutref_of(f->kids[b], f->kids[s0]->tok.lex, f->kids[1]->tok.lex)) {
            bool fnd = false; proven_size_t sl = ir_local_find(c, f->kids[s0]->tok.lex, &fnd);
            if (fnd) { direct = true; it = sl; }
        }
        if (!direct) { it = c->nlocals++; c->locals[it].name = (proven_u8str_view_t){ 0 }; }
        HID(idx);
        c->locals[idx].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };   // 숨은 첨자도 u64 다 — 타입이 없으면 분석이 하계를 모른다
        proven_size_t var0 = (proven_size_t)-1;
        if (!mutk) { var0 = ir_local_declare(c, f->kids[1]->tok.lex, f->line); }
        if (!direct) {
            ir_run(c, f->kids, s0, wi - s0);
            ir_emit(c, IRW_STORE, (proven_i64)it);
        }
        ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)idx);
        proven_size_t cond = c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)idx); ir_emit(c, IRW_LOAD, (proven_i64)it); ir_emit(c, IRW_LEN, 0); ir_emit(c, IRW_LT, U64);
        proven_size_t brz = ir_emit(c, IRW_BRZ, 0);
        if (mutk) {
            if (c->nmel >= 8) { ir_fail(c, "E-IR-LIMIT", "too many nested `for x mut` loops", f->line); return; }
            c->mel_name[c->nmel] = f->kids[1]->tok.lex; c->mel_buf[c->nmel] = it; c->mel_idx[c->nmel] = idx; c->nmel++;
        } else {
            ir_emit(c, IRW_LOAD, (proven_i64)it); ir_emit(c, IRW_LOAD, (proven_i64)idx); ir_emit(c, IRW_INDEX, 0);
            ir_emit(c, IRW_STORE, (proven_i64)var0);
        }
        ir_loop_t *lp = &c->loops[c->nloops++];
        lp->rgdepth = g_nrg; lp->reldepth = g_nrel; lp->nbrk = 0; lp->ncnt = 0;
        ir_for_body(c, f, b, wi, lp);
        if (mutk) c->nmel--;
        proven_size_t step = c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)idx); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, U64); ir_emit(c, IRW_STORE, (proven_i64)idx);   // idx < len ⇒ 안 넘친다(검사된 덧셈이 분석에 범위를 준다)
        ir_emit(c, IRW_BR, (proven_i64)cond);
        proven_size_t end = c->code.len;
        ir_at(c, brz)->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->nbrk; i++) ir_at(c, lp->brk[i])->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->ncnt; i++) ir_at(c, lp->cnt[i])->a = (proven_i64)step;
        c->nloops--;
        return;
    }
    if (wi < 5 || !is_atom(f->kids[3])) { ir_fail(c, "E-IR-UNSUP", "malformed `for` head", f->line); return; }
    ityp_t ty = ity_of_decl_c(c, f, 3, 4);
    proven_i64 TM = (proven_i64)(IR_TY_KNOWN | (ty.sign ? IR_TY_SIGNED : 0) | (ty.bits ? ty.bits : 64));
    proven_size_t var = ir_local_declare(c, f->kids[1]->tok.lex, f->line);
    c->locals[var].ty = ty;
    if (recur) {                                                   // for i be τ v . while c . next e .
        proven_size_t wh = wi, nx = wi;
        for (proven_size_t q = 4; q < wi; q++) {
            if (is_atom(f->kids[q]) && f->kids[q]->tok.kw == LOW_KW_WHILE && wh == wi) wh = q;
            else if (is_atom(f->kids[q]) && f->kids[q]->tok.kw == LOW_KW_NONE && veq(f->kids[q]->tok.lex, "next") && wh < wi) { nx = q; break; }
        }
        if (wh == wi || nx == wi || wh == 4 || nx == wh + 1 || nx + 1 >= wi) {
            ir_fail(c, "E-IR-UNSUP", "a recurrence head is `cycle i <type> <start> while <condition> next <next value> do` (RFC-0132 §8.1)", f->line); return;
        }
        ir_run(c, f->kids, 4, wh - 4); ir_emit(c, IRW_STORE, (proven_i64)var);
        proven_size_t top = c->code.len;
        ir_run(c, f->kids, wh + 1, nx - wh - 1);
        proven_size_t ex = ir_emit(c, IRW_BRZ, 0);
        ir_loop_t *lp = &c->loops[c->nloops++];
        lp->rgdepth = g_nrg; lp->reldepth = g_nrel; lp->nbrk = 0; lp->ncnt = 0;
        ir_for_body(c, f, b, wi, lp);
        proven_size_t cont = c->code.len;
        ir_run(c, f->kids, nx + 1, wi - nx - 1); ir_emit(c, IRW_STORE, (proven_i64)var);
        ir_emit(c, IRW_BR, (proven_i64)top);
        proven_size_t end = c->code.len;
        ir_at(c, ex)->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->nbrk; i++) ir_at(c, lp->brk[i])->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->ncnt; i++) ir_at(c, lp->cnt[i])->a = (proven_i64)cont;
        c->nloops--;
        return;
    }
    if (count_shape && ir_count_simple(c, f, b, wi)) {       // 지름길 — while 모양(위 ir_count_simple)
        ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)var);
        proven_size_t cond = c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)var); ir_run(c, f->kids, 4, 1); ir_emit(c, IRW_LT, TM);
        proven_size_t brz = ir_emit(c, IRW_BRZ, 0);
        ir_loop_t *lp = &c->loops[c->nloops++];
        lp->rgdepth = g_nrg; lp->reldepth = g_nrel; lp->nbrk = 0; lp->ncnt = 0;
        ir_for_body(c, f, b, wi, lp);
        proven_size_t step = c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)var); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, TM); ir_emit(c, IRW_STORE, (proven_i64)var);
        ir_emit(c, IRW_BR, (proven_i64)cond);
        proven_size_t end = c->code.len;
        ir_at(c, brz)->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->nbrk; i++) ir_at(c, lp->brk[i])->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->ncnt; i++) ir_at(c, lp->cnt[i])->a = (proven_i64)step;
        c->nloops--;
        return;
    }
    if (count_shape) {                                             // for i count τ n .
        HID(endv); HID(iv);
        c->locals[endv].ty = ty; c->locals[iv].ty = ty;   // 숨은 끝·셈도 τ 다
        ir_run(c, f->kids, 4, wi - 4);
        ir_emit(c, IRW_STORE, (proven_i64)endv);
        ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)iv);
        proven_size_t cond = c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_LOAD, (proven_i64)endv); ir_emit(c, IRW_LT, TM);
        proven_size_t brz = ir_emit(c, IRW_BRZ, 0);
        ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_STORE, (proven_i64)var);
        ir_loop_t *lp = &c->loops[c->nloops++];
        lp->rgdepth = g_nrg; lp->reldepth = g_nrel; lp->nbrk = 0; lp->ncnt = 0;
        ir_for_body(c, f, b, wi, lp);
        proven_size_t step = c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, U64); ir_emit(c, IRW_STORE, (proven_i64)iv);
        ir_emit(c, IRW_BR, (proven_i64)cond);
        proven_size_t end = c->code.len;
        ir_at(c, brz)->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->nbrk; i++) ir_at(c, lp->brk[i])->a = (proven_i64)end;
        for (proven_size_t i = 0; i < lp->ncnt; i++) ir_at(c, lp->cnt[i])->a = (proven_i64)step;
        c->nloops--;
        return;
    }
    // range τ a b [step k] — 머리 낱말: kids[4..b) = a b [step k] (a · b · k 는 각각 한 마디)
    proven_size_t sp_ = wi;
    for (proven_size_t q = 4; q < wi; q++) if (is_atom(f->kids[q]) && f->kids[q]->tok.kw == LOW_KW_NONE && veq(f->kids[q]->tok.lex, "step")) { sp_ = q; break; }
    if (sp_ - 4 != 2 || (sp_ < wi && sp_ + 2 != wi)) { ir_fail(c, "E-IR-UNSUP", "`range τ a b [step k]` — a, b and k are one term each (wrap an expression in parentheses)", f->line); return; }
    HID(av); HID(bv); HID(lo); HID(hi); HID(st); HID(iv); HID(dv); HID(ab);
    c->locals[av].ty = ty; c->locals[bv].ty = ty; c->locals[lo].ty = ty; c->locals[hi].ty = ty; c->locals[iv].ty = ty;
    c->locals[st].ty = (ityp_t){ .known = true, .bits = 64, .sign = true };
    c->locals[dv].ty = (ityp_t){ .known = true, .bits = 64, .sign = false }; c->locals[ab].ty = c->locals[dv].ty;
    ir_node(c, f->kids[4]); ir_emit(c, IRW_STORE, (proven_i64)av);
    ir_node(c, f->kids[5]); ir_emit(c, IRW_STORE, (proven_i64)bv);
    // lo, hi
    ir_emit(c, IRW_LOAD, (proven_i64)av); ir_emit(c, IRW_LOAD, (proven_i64)bv); ir_emit(c, IRW_LE, TM);
    proven_size_t j1 = ir_emit(c, IRW_BRZ, 0);
    ir_emit(c, IRW_LOAD, (proven_i64)av); ir_emit(c, IRW_STORE, (proven_i64)lo); ir_emit(c, IRW_LOAD, (proven_i64)bv); ir_emit(c, IRW_STORE, (proven_i64)hi);
    proven_size_t j2 = ir_emit(c, IRW_BR, 0);
    ir_at(c, j1)->a = (proven_i64)c->code.len;
    ir_emit(c, IRW_LOAD, (proven_i64)bv); ir_emit(c, IRW_STORE, (proven_i64)lo); ir_emit(c, IRW_LOAD, (proven_i64)av); ir_emit(c, IRW_STORE, (proven_i64)hi);
    ir_at(c, j2)->a = (proven_i64)c->code.len;
    proven_size_t skips[4]; proven_size_t nsk = 0;
    if (sp_ < wi) {                                                // step 을 적었다 — 방향은 step 이 정한다(규칙 5)
        ir_node(c, f->kids[sp_ + 1]); ir_emit(c, IRW_STORE, (proven_i64)st);
        ir_emit(c, IRW_LOAD, (proven_i64)st); ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_EQ, S64);
        proven_size_t nz = ir_emit(c, IRW_BRZ, 0);
        {   // step 0 — 멈춘다(번역 시점 상수면 검사층이 먼저 거절)
            proven_size_t si = c->out->nstrs; static const char msg[] = "`range … step 0` never moves (RFC-0132 §8.2)";
            proven_u8str_view_t mv = { .ptr = (const proven_u8 *)msg, .size = sizeof msg - 1 };
            for (proven_size_t i = 0; i < c->out->nstrs; i++) if (proven_u8str_view_eq(c->out->strs[i], mv)) { si = i; break; }
            if (si == c->out->nstrs) { if (!ir_room_strs(c->out)) { ir_fail(c, "E-IR-UNSUP", "too many string literals", f->line); return; } c->out->strs[c->out->nstrs++] = mv; }
            ir_emit(c, IRW_PANIC, (proven_i64)si);
        }
        ir_at(c, nz)->a = (proven_i64)c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)st); ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_GT, S64);
        proven_size_t neg = ir_emit(c, IRW_BRZ, 0);
        ir_emit(c, IRW_LOAD, (proven_i64)av); ir_emit(c, IRW_LOAD, (proven_i64)bv); ir_emit(c, IRW_GT, TM);
        proven_size_t ok1 = ir_emit(c, IRW_BRZ, 0);
        skips[nsk++] = ir_emit(c, IRW_BR, 0);                      // st>0 이고 a>b → 0 번
        ir_at(c, neg)->a = (proven_i64)c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)av); ir_emit(c, IRW_LOAD, (proven_i64)bv); ir_emit(c, IRW_LT, TM);
        proven_size_t ok2 = ir_emit(c, IRW_BRZ, 0);
        skips[nsk++] = ir_emit(c, IRW_BR, 0);                      // st<0 이고 a<b → 0 번
        ir_at(c, ok1)->a = (proven_i64)c->code.len; ir_at(c, ok2)->a = (proven_i64)c->code.len;
    } else {                                                       // step 이 없다 — 두 끝이 방향을 정한다
        ir_emit(c, IRW_LOAD, (proven_i64)av); ir_emit(c, IRW_LOAD, (proven_i64)bv); ir_emit(c, IRW_LE, TM);
        proven_size_t m1 = ir_emit(c, IRW_BRZ, 0);
        ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_STORE, (proven_i64)st);
        proven_size_t m2 = ir_emit(c, IRW_BR, 0);
        ir_at(c, m1)->a = (proven_i64)c->code.len;
        ir_emit(c, IRW_CONST, -1); ir_emit(c, IRW_STORE, (proven_i64)st);
        ir_at(c, m2)->a = (proven_i64)c->code.len;
    }
    ir_emit(c, IRW_LOAD, (proven_i64)av); ir_emit(c, IRW_STORE, (proven_i64)iv);
    proven_size_t top = c->code.len;
    ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_STORE, (proven_i64)var);
    ir_loop_t *lp = &c->loops[c->nloops++];
    lp->rgdepth = g_nrg; lp->reldepth = g_nrel; lp->nbrk = 0; lp->ncnt = 0;
    ir_for_body(c, f, b, wi, lp);
    proven_size_t cont = c->code.len;
    // 거리 = st>0 ? hi−i : i−lo
    ir_emit(c, IRW_LOAD, (proven_i64)st); ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_GT, S64);
    proven_size_t d1 = ir_emit(c, IRW_BRZ, 0);
    ir_emit(c, IRW_LOAD, (proven_i64)hi); ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_SUB, W64); ir_emit(c, IRW_STORE, (proven_i64)dv);
    ir_emit(c, IRW_LOAD, (proven_i64)st); ir_emit(c, IRW_STORE, (proven_i64)ab);
    proven_size_t d2 = ir_emit(c, IRW_BR, 0);
    ir_at(c, d1)->a = (proven_i64)c->code.len;
    ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_LOAD, (proven_i64)lo); ir_emit(c, IRW_SUB, W64); ir_emit(c, IRW_STORE, (proven_i64)dv);
    ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_LOAD, (proven_i64)st); ir_emit(c, IRW_SUB, W64); ir_emit(c, IRW_STORE, (proven_i64)ab);
    ir_at(c, d2)->a = (proven_i64)c->code.len;
    ir_emit(c, IRW_LOAD, (proven_i64)dv); ir_emit(c, IRW_LOAD, (proven_i64)ab); ir_emit(c, IRW_LT, U64);
    proven_size_t go = ir_emit(c, IRW_BRZ, 0);
    proven_size_t out1 = ir_emit(c, IRW_BR, 0);                    // 거리 < |st| → 끝
    ir_at(c, go)->a = (proven_i64)c->code.len;
    ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_LOAD, (proven_i64)st); ir_emit(c, IRW_ADD, W64); ir_emit(c, IRW_STORE, (proven_i64)iv);
    ir_emit(c, IRW_BR, (proven_i64)top);
    proven_size_t end = c->code.len;
    ir_at(c, out1)->a = (proven_i64)end;
    for (proven_size_t i = 0; i < nsk; i++) ir_at(c, skips[i])->a = (proven_i64)end;
    for (proven_size_t i = 0; i < lp->nbrk; i++) ir_at(c, lp->brk[i])->a = (proven_i64)end;
    for (proven_size_t i = 0; i < lp->ncnt; i++) ir_at(c, lp->cnt[i])->a = (proven_i64)cont;
    c->nloops--;
    #undef HID
}
/* 식 안에 `try` 가 있는가 — 있으면 값을 내는 도중에 일찍 돌아갈 수 있다 */
static bool ir_has_try(const low_cst_t *nd) {
    if (!nd) return false;
    if (is_atom(nd)) return veq(nd->tok.lex, "try");
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ir_has_try(nd->kids[i])) return true;
    return false;
}

/* 이 op 의 `output` 이 `result …` 인가 */
static bool ir_returns_result(const ir_ctx_t *c) {
    const low_cst_t *f = c->def_form;
    if (!f) return false;
    const low_op_header_t h = low_op_header(f);
    return h.out_e > h.out_s && h.out_s < f->nkids && is_atom(f->kids[h.out_s]) && veq(f->kids[h.out_s]->tok.lex, "result");
}

/* `errors E when C` 의 출구 검사 — 오류를 내지 않고 돌아갈 때는 모든 `when` 이 거짓이어야 한다 */
static void ir_errwhen_exit(ir_ctx_t *c) {
    for (proven_u8 wi = 0; wi < c->newhen; wi++) {
        if (c->ewhen[wi].we <= c->ewhen[wi].ws) continue;
        ir_run(c, c->def_form->kids, c->ewhen[wi].ws, c->ewhen[wi].we - c->ewhen[wi].ws);
        ir_emit(c, IRW_NOT, 0);          // ★ 이 오류의 조건은 **거짓**이어야 한다
        ir_emit(c, IRW_ASSERT, 9);       // a=9: 출구(1) + **errors 절의 완전성**(8)
    }
}

// `ret` 지역에 op 의 출력 타입을 붙인다 — 일반 식 `ensures` 의 셈이 본문의 값과 같은 폭·부호를 쓰고, 칸(`field ret w`)을 읽을 수 있게.
static void ir_ret_typed(ir_ctx_t *c) {
    const low_cst_t *f = c->def_form;
    const low_op_header_t h = low_op_header(f);
    if (h.out_e <= h.out_s || h.out_s >= f->nkids) return;
    ir_local_t *l = &c->locals[c->ret_slot];
    l->ty = ity_of_decl_c(c, f, h.out_s, h.out_e);
    l->elem = ITY_UNK;
    for (proven_size_t z = h.out_s; z + 1 < h.out_e && z + 1 < f->nkids; z++) {
        if (!is_atom(f->kids[z])) continue;
        const proven_u8str_view_t w0 = f->kids[z]->tok.lex;
        if (veq(w0, "slice") || veq(w0, "vec") || veq(w0, "array") || veq(w0, "option") || veq(w0, "result")) {
            l->elem = ity_of_decl_c(c, f, z + 1, z + 2);
            break;
        }
    }
    if (is_atom(f->kids[h.out_s])) {
        l->tyname = ir_strip_mod(c, f->kids[h.out_s]->tok.lex);
        l->tymod = ir_type_mod(c, f->kids[h.out_s]);
    }
    l->cname = ir_content_word(f, h.out_s, h.out_e);
}

// guard diverge / plain terminal statements from an operand run
static void ir_diverge(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n, proven_u32 line) {
    if (n == 0 || !is_atom(k[start])) { ir_fail(c, "E-IR-UNSUP", "unsupported guard diverge", line); return; }
    low_kw_t kw = k[start]->tok.kw;
    if (kw == LOW_KW_RETURN) {
        // ★★★ **`errors E when C .` 는 출구 계약이다 — 그런데 반쪽만 강제되고 있었다.**
        //
        //   `return error E` 는 이미 **C 가 참인지** 검사한다(a=2). 그런데 **반대 방향이 없었다:**
        //   **C 가 참인데 오류를 안 내고 정상 반환**하면 아무도 안 봤다.
        //
        //     errors too_small when lt n 5 .              rem 절: n < 5 면 오류라고 **선언**
        //     guard ge n 1 . else return error too_small . rem 본문: n < 1 일 때만 오류
        //     → g(3) = **ok 3**   (절은 오류라 했는데!)  `--check` 는 **ok** 였다.
        //
        //   그리고 **계약 오라클은 그 절을 믿고** 경계 테스트를 뽑는다 — 거짓말 위에 선다.
        //
        //   ⇒ **정상 반환에서는 선언된 모든 `when` 이 거짓이어야 한다.** 이제 검사한다(a=2).
        //
        //   ★★ 여기가 **`guard` 가 값을 하는 자리다.** `guard ¬C . else return error E .` 는
        //     그 자체로 **정상 경로에서 C 가 거짓임의 증명**이다 — 구간/관계 분석이 그것을
        //     보고 이 검사를 **지운다**(비용 0). 임의의 `if` 로 같은 일을 하면 분석이 대개
        //     증명하지 못해 **런타임 검사가 남는다.** guard 는 이제 **더 빠르다.**
        bool is_err = (n > 1 && ir_head_named(k[start + 1], "error"));
        //   ★ 돌려주는 것이 **값으로 받은 `result`**(부름 · 지역 · `else_error`)면 오류인지는 실행해야 안다 — 태그를 보고, 오류가
        //     아닐 때만 검사한다(`return <부름>` 은 `try` 처럼 남의 오류를 넘긴다 · 정본 §6.4.3 (1c1)). 값 안에 `try` 가 있으면 거기서
        //     일찍 돌아갈 수 있으므로 검사는 값을 낸 **뒤**에 둔다(W-20261225-1154).
        const bool checks = !is_err && c->newhen && c->def_form && n > 1;
        bool late = false;
        if (checks && ir_returns_result(c)) {
            late = !ir_head_named(k[start + 1], "ok");
            for (proven_size_t i = 1; !late && i < n; i++) late = ir_has_try(k[start + i]);
        }
        if (!is_err && !late && c->newhen && c->def_form) ir_errwhen_exit(c);
        if (n > 1) ir_run(c, k, start + 1, n - 1);
        else ir_emit(c, IRW_CONST, 0);
        if (n > 1 && !is_err && c->def_form && c->def_form->kind == LOW_CST_FORM) {   // 정본 §6.2.14 (2b)
            const low_op_header_t rh = low_op_header(c->def_form);
            const low_ir_rg_t g = ir_rg_of(c->pr, c->def_form, rh.out_s, rh.out_e);
            ir_rg_guard(c, &g, line);
        }
        if (late && !c->failed) {
            const proven_size_t hv = ir_hidden_local(c, line);
            if (c->failed) return;
            ir_emit(c, IRW_STORE, (proven_i64)hv);
            ir_emit(c, IRW_LOAD, (proven_i64)hv); ir_emit(c, IRW_ISERR, 0); ir_emit(c, IRW_NOT, 0);
            const proven_size_t skip = ir_emit(c, IRW_BRZ, 0);
            ir_errwhen_exit(c);
            if (c->failed) return;
            ir_at(c, skip)->a = (proven_i64)c->code.len;
            ir_emit(c, IRW_LOAD, (proven_i64)hv);
        }
        // ★ RFC-0053 §6.6 — 계약을 사실로 쓰려면 **강제해야 한다.** ensures 도 마찬가지다.
        //   반환값을 숨은 지역 `ret` 에 담고, 술어를 검사하고, 되돌려 준다.
        //   a = 1 로 표시한다: 이것은 **출구** 검사이므로 구간 분석이 제거할 수 있다.
        //   (진입 requires 검사는 a = 0 — 절대 제거하지 않는다. 그것을 제거하면 분석이
        //    자기가 심은 사실로 자기를 정당화하는 **순환**이 된다.)
        if (c->nens > 0) {
            const proven_size_t sat = ir_emit(c, IRW_STORE, (proven_i64)c->ret_slot);
            if (!c->failed) ir_at(c, sat)->st = IR_ST_RET;   // `ensures static` 은 검사가 값을 좁히기 **전**, 여기서 증명한다
            for (proven_u8 e = 0; e < c->nens; e++) {
                if (c->ens[e].gen) {   // RFC-0187 M2 — `ret` 에 출력 타입을 붙여 둔 채 식을 셈한다(정해진 모양의 명령은 그대로다)
                    const ir_local_t keep = c->locals[c->ret_slot];
                    ir_ret_typed(c);
                    const low_cst_t *sf = c->ens[e].src ? c->ens[e].src : c->def_form;
                    ir_contract_general(c, sf->kids, c->ens[e].ws, c->ens[e].we, 1, sf->kids[c->ens[e].ws < sf->nkids ? c->ens[e].ws : 0]->tok.line);
                    c->locals[c->ret_slot] = keep;
                    continue;
                }
                ir_emit(c, IRW_LOAD, (proven_i64)c->ret_slot);
                // ★ 우변은 **리터럴이거나 이름**이다 — 하나의 낮춤기가 싣는다.
                if (c->ens[e].is_lit) ir_emit(c, IRW_CONST, c->ens[e].n);
                else if (!ir_contract_operand(c, c->ens[e].rhs, line)) {
                    ir_fail(c, "E-ENS-UNSUP",
                            "this `ensures` names something the tool cannot load here (an integer "
                            "literal, a parameter/local, or a field path). It used to be SKIPPED "
                            "SILENTLY — the promise was written and nothing checked it",
                            line);
                    return;
                }
                ir_emit(c, c->ens[e].w, 0);
                ir_emit(c, IRW_ASSERT, 1);
            }
            ir_emit(c, IRW_LOAD, (proven_i64)c->ret_slot);
        }
        // ★★★ RFC-0112 D5(5) (WO-0212) — **나가는 길마다 열린 영역을 되감는다.** 전엔 영역 안의 `return` 이
        //   되감기를 건너뛰었다 — 그 바이트는 프로그램이 끝날 때까지 돌아오지 않았다(루프라면 창이 샌다).
        //   값은 이미 스택에 있다(탈출 검사가 영역의 자리를 싣는 값을 막았다). 안쪽부터 되감는다.
        ir_release_down_to(c, 0);                           // ★ RFC-0135 S2 — 나가기 전에 할당기 바이트를 돌려준다
        for (proven_size_t d = g_nrg; d-- > 0; ) {
            ir_emit(c, IRW_LOAD, (proven_i64)g_rgslot[d]);
            ir_emit(c, IRW_RRESET, (proven_i64)g_rgroot[d]);
        }
        ir_emit(c, IRW_RET, 0);
        return;
    }
    if (kw == LOW_KW_GIVE) { ir_fail(c, "E-IR-UNSUP", "give is gone", line); return; }
    // ★ RFC-0143 — `break <n> .` · `continue <n> .`: n 겹째 되풀이가 대상이다(없으면 1 = 가장 안쪽). 대상의 깊이까지
    //   돌려주고 되감으므로, 사이에 낀 되풀이들이 연 것도 함께 닫힌다(그 깊이들은 대상의 깊이보다 얕지 않다).
    proven_size_t lvn = 1;
    if ((kw == LOW_KW_BREAK || kw == LOW_KW_CONTINUE) && n == 2 && is_atom(k[start + 1]) && k[start + 1]->tok.kind == LOW_TOK_NUMBER) {
        proven_u8str_view_t lx = k[start + 1]->tok.lex; lvn = 0;
        for (proven_size_t z = 0; z < lx.size && lx.ptr[z] >= '0' && lx.ptr[z] <= '9' && lvn <= IR_MAXLOOP; z++) lvn = lvn * 10 + (proven_size_t)(lx.ptr[z] - '0');
        if (lvn == 0 || lvn > c->nloops) { ir_fail(c, "E-LOOP-COUNT", "`break <n>` / `continue <n>` counts the loops around it, from 1 (the innermost)", line); return; }
        n = 1;
    }
    if ((kw == LOW_KW_BREAK || kw == LOW_KW_CONTINUE) && n == 1 && c->nloops > 0) {
        ir_loop_t *lp = &c->loops[c->nloops - lvn];
        // ★ 루프 **안에서 연** 영역만 되감는다 — 루프를 감싼 영역은 계속 산다.
        ir_release_down_to(c, lp->reldepth);                // ★ RFC-0135 S2 — 루프 안에서 받은 것만 돌려준다
        for (proven_size_t d = g_nrg; d-- > lp->rgdepth; ) {
            ir_emit(c, IRW_LOAD, (proven_i64)g_rgslot[d]);
            ir_emit(c, IRW_RRESET, (proven_i64)g_rgroot[d]);
        }
        if (kw == LOW_KW_CONTINUE) { if (lp->ncnt < IR_MAXPATCH) lp->cnt[lp->ncnt++] = ir_emit(c, IRW_BR, 0); }
        else if (lp->nbrk < IR_MAXPATCH) lp->brk[lp->nbrk++] = ir_emit(c, IRW_BR, 0);
        return;
    }
    // ★ RFC-0135 S1 (D3) — `… . else panic "…" .`: 멈춤도 벗어나는 길이다(검사층의 E-GUARD-FALLTHROUGH 가 이미 받는다).
    //   전엔 하강이 몰라 `guard c . else panic "…" .` 가 `E-IR-UNSUP` 였다 — 검사는 초록인데 돌지 않았다.
    if (is_atom(k[start]) && veq(k[start]->tok.lex, "panic")) { ir_run(c, k, start, n); return; }
    ir_fail(c, "E-IR-UNSUP", "unsupported guard diverge (fail is outside the S5 core)", line);
}

    // ★★★ **`pipe <source> do <stage>* <terminal> . end`** (RFC-0010 §6.1·§6.3, D-A 융합=보장).
    //   융합은 **최적화가 아니라 의미론**이다: 잘 형성된 파이프라인은 **구성에 의해** 단 하나의 루프로
    //   낮아진다(중간 배열·closure 0). 여기 코드가 §6.3 의 LOWER(source, stages, terminal) 그대로다:
    //
    //     preamble(terminal) ;  for i in 0..len(src) { x = src[i] ; <스테이지 폴드> ; sink } ;  epilogue
    //
    //   스테이지는 **이름 op 참조**만 받는다(§6.2 — 람다 없음 ⇒ closure 가 생길 곳이 없다).
    //   첫 슬라이스(D-C)는 stage {filter,map} × terminal {collect into, fold} 넷이다.
// ★★ RFC-0121 §6.1 — 단계의 **문맥** `with <식>`. 단계 op 이름(kids[opk]) 바로 뒤에 `with` 가 오면 그 뒤 전부가 식 하나다.
//   `with` 는 이 자리에서만 표지다(전역 낱말이 아니다). 있으면 *wfrom 에 식의 첫 자리를 주고 true. 이름 뒤에 다른 낱말이
//   남거나 `with` 뒤가 비면 E-PIPE-WITH.
static bool ir_pipe_with(ir_ctx_t *c, const low_cst_t *ln, proven_size_t opk, proven_size_t *wfrom, proven_u32 line) {
    if (ln->nkids <= opk + 1) return false;
    const low_cst_t *w = ln->kids[opk + 1];
    if (!is_atom(w) || !veq(w->tok.lex, "with")) {
        ir_fail(c, "E-PIPE-WITH", "a `pipe` stage ends after its op name — the only thing that may follow is `with <expr>`, "
                "the stage's context (RFC-0121 §6.1)", line);
        return false;
    }
    if (ln->nkids <= opk + 2) { ir_fail(c, "E-PIPE-WITH", "`with` needs an expression: `filter above with limit .` (RFC-0121 §6.1)", line); return false; }
    *wfrom = opk + 2;
    return true;
}
// `collect into` · `compact into` 의 받는 자리가 흘러오는 값을 잃는가 (정본 §6.12 (2a) · §6.13.2). 폭만이 아니라 부호와 갈래도 본다:
//   i8 의 -1 은 u8 에 255 로, u64 의 큰 값은 i64 에 음수로 들어간다. 모르면 묻지 않는다(false).
static bool ir_collect_loses(ityp_t s, ityp_t d) {
    if (!s.known || !d.known || !s.bits || !d.bits) return false;
    if (s.flt != d.flt) return true;
    if (s.flt || s.sign == d.sign) return s.bits > d.bits;
    return s.sign || s.bits >= d.bits;
}

// 단계 줄 어디에든 `with` 가 있는가 — 처리 op 이 없는 단계(`take`·`skip`·`count`·`collect`)는 문맥을 받지 않는다.
static bool ir_pipe_has_with(const low_cst_t *ln) {
    for (proven_size_t q = 1; q < ln->nkids; q++) if (is_atom(ln->kids[q]) && veq(ln->kids[q]->tok.lex, "with")) return true;
    return false;
}
 void ir_pipe(ir_ctx_t *c, const low_cst_t *f, proven_size_t first, bool as_value) {
    const proven_i64 PU64 = (proven_i64)(IR_TY_KNOWN | 64);   // ★ 숨은 첨자의 비교·덧셈 표시(아래 i · j 주석)
        proven_size_t b = form_block_index(f);
        if (b == f->nkids || b <= first) { ir_fail(c, "E-IR-UNSUP", "`pipe` needs a source and a `do … end` block", f->line); return; }
        if (c->nlocals + 4 > IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", f->line); return; }
        proven_size_t sv = c->nlocals++, i = c->nlocals++, j = c->nlocals++, acc = c->nlocals++;
        // ★ 숨은 첨자(i · j)와 세는 수는 u64 다 — 비교·덧셈도 u64 로 낸다(2026-10-04). 타입 없이(0) 내면 분석이 부호를 몰라
        //   `i < len src` · `j < len out` 을 사실로 못 세웠고, `collect into` 의 읽기·쓰기마다 경계 검사가 남았다.
        c->locals[i].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
        //   (j 에는 타입을 안 준다 — `count` 의 j 는 상계가 안 서서, 타입을 주면 그 덧셈이 원소마다 넘침 검사를 달았다(체 ×1.4).
        //    collect 의 j 는 비교·덧셈에 u64 표시를 직접 달아 사실을 세운다.)
        c->locals[sv].name = (proven_u8str_view_t){ 0 };
        c->locals[i].name  = (proven_u8str_view_t){ 0 };
        c->locals[j].name  = (proven_u8str_view_t){ 0 };
        c->locals[acc].name = (proven_u8str_view_t){ 0 };
        // ★★★ **pull 소스** (RFC-0010 §8-8) — 소스가 `next` 핸들러를 가진 액터면 **당겨서** 읽는다.
        //   ★ **새 문법이 0 이다**: 소스의 **타입이 모양을 결정한다**. 슬라이스면 인덱스 루프, `next` 를
        //   가진 액터면 pull 루프. 둘 다 **단일 루프**라 융합 보장(D-A)이 유지된다.
        //   ★ pull 반복자 = **상태 액터 + `pull` → option T**(RFC-0141 — `next` 가 예약어가 되어 처리기 이름을 바꿨다). 새 기계가 없다: trait·단형화·option 이
        //   이미 있었고, allocator(vm_alloc)가 바로 그 모양이다. 무한 소스는 `take`/`any`/`all` 의
        //   단락으로 끝난다 — 단락이 없으면 끝나지 않는다(그래서 take 가 먼저 필요했다).
        proven_size_t nexth = (proven_size_t)-1;
        if (first + 1 == b && is_atom(f->kids[first])) {
            bool lf; proven_size_t lsl = ir_local_find(c, f->kids[first]->tok.lex, &lf);
            if (lf && c->locals[lsl].tyname.size) {
                bool sf; proven_size_t si = ir_struct_find(c->out, c->locals[lsl].tyname, &sf);
                if (sf) for (proven_size_t q = 0; q < c->out->ndefs; q++) {
                    const low_ir_def_t *dd = &c->out->defs[q];
                    if (dd->is_actor && proven_u8str_view_eq(dd->name, proven_u8str_view_from_cstr("pull")) &&
                        dd->param_sidx[0] == (proven_u16)si) { nexth = q; break; }
                }
            }
        }
        { proven_size_t sp2 = first; ir_value(c, f->kids, &sp2, b); }   // source
        ityp_t flow = ITY_UNK, dst_elem = ITY_UNK;             // 지금 흐르는 값의 타입 · 받는 자리의 원소 타입
        if (nexth != (proven_size_t)-1) flow = ity_of_word_c(c, c->out->defs[nexth].out_cname);   // `pull` 의 `option T` 가 든 T
        else {
            if (!c->failed && !c->tstk_bad && c->tsp > 0) flow = c->tstk[c->tsp - 1];
            if (!flow.known && first + 1 == b && is_atom(f->kids[first])) {
                bool lf; proven_size_t lsl = ir_local_find(c, f->kids[first]->tok.lex, &lf);
                if (lf) flow = c->locals[lsl].elem;
            }
        }
        ir_emit(c, IRW_STORE, (proven_i64)sv);

        // ── 본문을 읽어 스테이지 목록과 terminal 을 뽑는다(G1: terminal 정확히 하나, 마지막)
        const low_cst_t *blk = f->kids[b];
        // ★ 스테이지: filter/map 은 op 이름을, take/skip 은 **comptime 개수**를 든다.
        enum { ST_FILTER, ST_MAP, ST_TAKE, ST_SKIP, ST_ENUM, ST_ZIP, ST_SCAN };
        struct { int kind; proven_size_t op; proven_i64 n; proven_size_t ctr; proven_size_t oth; bool hasctx; proven_size_t ctx; } st[8]; proven_size_t nst = 0;
        int term = -1; proven_size_t term_op = 0; const low_cst_t *term_arg = NULL; proven_u32 tline = f->line;
        bool term_hasctx = false; proven_size_t term_ctx = 0;
        // ★★ RFC-0121 §6.3 — 루프 **전에** 한 번 평가하는 것들(zip 의 짝 · scan/fold 의 초깃값 · collect 의 받는 자리 · `with` 식).
        //   절 차례대로 모은다. `with` 가 없는 pipe 는 옛 차례(끝 단계의 것 먼저)를 그대로 지킨다 — 이 RFC 로 소급해 바꾸지 않는다.
        //   slot == (size_t)-1 은 collect 의 받는 자리(그 지역은 평가 직전에 연다 — 옛 지역 번호를 그대로 두려고).
        struct { const low_cst_t *const *kids; proven_size_t from, to, slot; bool term, isctx; proven_u32 line; } prep[24]; proven_size_t nprep = 0;
        bool any_with = false;
        size_t nzip = 0;
        for (proven_size_t z = 0; z < blk->nkids; z++) {
            const low_cst_t *ln = blk->kids[z];
            if (!ln || ln->kind != LOW_CST_FORM || !ln->nkids || !is_atom(ln->kids[0])) continue;
            proven_u8str_view_t h = ln->kids[0]->tok.lex; tline = ln->kids[0]->tok.line;
            // ★★★ **`take n` · `skip n`** (RFC-0010 §8-2 → 구현). 접두 절단이다:
            //   take n = 앞 n 개만 통과시키고 **거기서 상류를 멈춘다**(단락 — any/all 과 같은 기계).
            //   skip n = 앞 n 개를 버리고 나머지를 통과(단락 아님 — 세면서 버릴 뿐).
            //   ★ 둘 다 **카운터 하나**라 단일 패스를 깨지 않는다 ⇒ 융합 보장(D-A) 유지.
            //   ★ `take` 는 allocator 의 `reserve`(옛 `take`)와 **다른 뜻**이라 그쪽 이름을 바꿨다:
            //     하나는 자원을 얻고 하나는 흐름을 끊는다(§2.5 — 한 낱말에 두 뜻 금지).
            bool ist = veq(h, "take"), isk = veq(h, "skip");
            if (ist || isk) {
                if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `pipe` stage may not come AFTER the terminal (RFC-0010 G1)", tline); return; }
                if (ir_pipe_has_with(ln)) { ir_fail(c, "E-PIPE-WITH", "`take`/`skip` call no op, so they take no context (RFC-0121 §6.1)", tline); return; }
                proven_i64 nn = 0;
                if (nst >= 8 || ln->nkids < 2 || !is_atom(ln->kids[1]) || !ir_int_lit(ln->kids[1]->tok.lex, &nn) || nn < 0) {
                    ir_fail(c, "E-PIPE-STAGE", "`take`/`skip` needs a COMPTIME non-negative count: `take <n> .` (RFC-0010 §8-2)", tline); return;
                }
                if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                st[nst].kind = ist ? ST_TAKE : ST_SKIP; st[nst].n = nn;
                st[nst].ctr = c->nlocals++; c->locals[st[nst].ctr].name = (proven_u8str_view_t){ 0 };
                nst++;
                continue;
            }
            // ★★★ **`enumerate <op>` · `zip <other> <op>`** (RFC-0010 §8-2 → 구현).
            //   ★ **튜플을 만들지 않는다.** 이 언어엔 튜플이 없고, 더할 이유도 없다: `,` 는 이미
            //     **인자 닫개**(§0 D8)라 `(a, b)` 는 쉼표에 두 번째 뜻을 주고, 튜플 자체가 "이름 없는
            //     struct" 라 곱 타입에 **두 표현**이 생긴다(§2.5 금지). 대신 **op 에 인자로 건넨다**:
            //       enumerate f : f(i, x) → x'      — 인덱스를 op 이 받는다
            //       zip ys g    : g(x, ys[k]) → x'  — 짝을 op 이 합친다
            //     쌍을 **만들었다 즉시 분해**하지 않으므로 P3(숨은 할당 0)·P2(비용 가시)에 더 맞다.
            //   ★ zip 은 **짧은 쪽이 끝나면 전체 종료**한다(단락).
            // ★★★ **`scan <init> <op>`** (RFC-0010 §8-3 → 구현) — 누적 prefix. 각 원소가 **누적 상태**가 된다:
            //     acc0 = init ;  acc(n+1) = op(acc n, x n) ;  흘려보내는 값 = acc(n+1)
            //   ★ §8-3 이 남긴 질문("출력이 입력 길이만큼이라 collect 와의 bounded 규칙 재검토")은
            //     **새 규칙 없이 풀린다**: collect 가 이미 유계 싱크다(§6.5 — out 이 짧으면 넘치지 않고
            //     거기서 멈춘다). scan 은 원소 수를 **늘리지 않으므로**(1:1) 기존 경계가 그대로 맞다.
            //   ★ 누산기 하나라 단일 패스를 안 깨고 융합 보장(D-A)이 유지된다.
            if (veq(h, "scan")) {
                if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `pipe` stage may not come AFTER the terminal (RFC-0010 G1)", tline); return; }
                if (nst >= 8 || ln->nkids < 3 || !is_atom(ln->kids[2])) { ir_fail(c, "E-FOLD-OP", "`scan` needs `<init> <op>` — the op is a NAME (RFC-0010 §6.2)", tline); return; }
                bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[2]->tok.lex, &of);
                if (!of) { ir_fail(c, "E-FOLD-OP", "scan's op names an op that does not exist", tline); return; }
                proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, 2, &wf, tline); if (c->failed) return;
                if (c->out->defs[oi].nparams != (hw ? 3u : 2u) || c->out->defs[oi].param_cap) {
                    ir_fail(c, hw ? "E-PIPE-CONTEXT-ARG" : "E-FOLD-OP", hw ? "with a context, scan's op takes exactly THREE arguments (the accumulator, the element, the context) and no capability (RFC-0121 §6.1)"
                                                                       : "scan's op takes exactly TWO arguments (the accumulator, the element)", tline); return; }
                if (c->nlocals + 2 > IR_MAXLOCALS || nzip >= 8 || nprep + 2 > 24) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                st[nst].kind = ST_SCAN; st[nst].op = oi; st[nst].oth = 0; st[nst].hasctx = false;
                st[nst].ctr = c->nlocals++; c->locals[st[nst].ctr].name = (proven_u8str_view_t){ 0 };
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, 1, 2, st[nst].ctr, false, false, tline }; nzip++;   // init 은 루프 **밖**에서 한 번
                if (hw) { st[nst].hasctx = true; st[nst].ctx = c->nlocals++; c->locals[st[nst].ctx].name = (proven_u8str_view_t){ 0 };
                          prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, st[nst].ctx, false, true, tline }; any_with = true; }
                nst++;
                continue;
            }
            bool ise = veq(h, "enumerate"), isz = veq(h, "zip");
            if (ise || isz) {
                if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `pipe` stage may not come AFTER the terminal (RFC-0010 G1)", tline); return; }
                proven_size_t need = isz ? 3u : 2u;
                if (nst >= 8 || ln->nkids < need || !is_atom(ln->kids[need - 1])) {
                    ir_fail(c, "E-FOLD-OP", isz ? "`zip` needs `<other-slice> <op>` — the op is a NAME (RFC-0010 §6.2)"
                                                : "`enumerate` needs an op NAME: `enumerate <op> .` (RFC-0010 §6.2)", tline); return;
                }
                bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[need - 1]->tok.lex, &of);
                if (!of) { ir_fail(c, "E-FOLD-OP", "this `pipe` stage names an op that does not exist", tline); return; }
                proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, need - 1, &wf, tline); if (c->failed) return;
                if (c->out->defs[oi].nparams != (hw ? 3u : 2u) || c->out->defs[oi].param_cap) {
                    if (hw) { ir_fail(c, "E-PIPE-CONTEXT-ARG", isz ? "with a context, zip's op takes exactly THREE arguments (the element, the other element, the context) and no capability (RFC-0121 §6.1)"
                                                                   : "with a context, enumerate's op takes exactly THREE arguments (the index, the element, the context) and no capability (RFC-0121 §6.1)", tline); return; }
                    ir_fail(c, "E-FOLD-OP", isz ? "zip's op takes exactly TWO arguments (the element, the other element)"
                                                : "enumerate's op takes exactly TWO arguments (the index, the element)", tline); return;
                }
                if (c->nlocals + 3 > IR_MAXLOCALS || nprep + 2 > 24) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                st[nst].kind = ise ? ST_ENUM : ST_ZIP; st[nst].op = oi; st[nst].hasctx = false;
                st[nst].ctr = c->nlocals++; c->locals[st[nst].ctr].name = (proven_u8str_view_t){ 0 };
                st[nst].oth = 0;
                if (isz) {
                    st[nst].oth = c->nlocals++; c->locals[st[nst].oth].name = (proven_u8str_view_t){ 0 };
                    prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, 1, 2, st[nst].oth, false, false, tline }; nzip++;   // 루프 **밖**에서 평가한다
                }
                if (hw) { st[nst].hasctx = true; st[nst].ctx = c->nlocals++; c->locals[st[nst].ctx].name = (proven_u8str_view_t){ 0 };
                          prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, st[nst].ctx, false, true, tline }; any_with = true; }
                nst++;
                continue;
            }
            bool isf = veq(h, "filter"), ism = veq(h, "map");
            if (isf || ism) {
                if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `pipe` stage may not come AFTER the terminal — the terminal ends the pipeline (RFC-0010 G1)", tline); return; }
                if (nst >= 8 || ln->nkids < 2 || !is_atom(ln->kids[1])) { ir_fail(c, "E-FOLD-OP", "`filter`/`map` needs an op NAME (RFC-0010 §6.2 — no lambdas)", tline); return; }
                bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[1]->tok.lex, &of);
                if (!of) { ir_fail(c, "E-FOLD-OP", "this `pipe` stage names an op that does not exist", tline); return; }
                proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, 1, &wf, tline); if (c->failed) return;
                if (c->out->defs[oi].nparams != (hw ? 2u : 1u) || c->out->defs[oi].param_cap) {
                    ir_fail(c, hw ? "E-PIPE-CONTEXT-ARG" : "E-FOLD-OP", hw ? "with a context, a `pipe` stage op takes exactly TWO arguments (the element, the context) and no capability (RFC-0121 §6.1)"
                                                                       : "a `pipe` stage op takes exactly ONE argument (the element) and no capability", tline); return; }
                st[nst].kind = isf ? ST_FILTER : ST_MAP; st[nst].op = oi; st[nst].hasctx = false;
                if (hw) { if (c->nlocals + 1 > IR_MAXLOCALS || nprep + 1 > 24) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                          st[nst].hasctx = true; st[nst].ctx = c->nlocals++; c->locals[st[nst].ctx].name = (proven_u8str_view_t){ 0 };
                          prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, st[nst].ctx, false, true, tline }; any_with = true; }
                nst++;
            } else if (veq(h, "collect")) {
                if (ln->nkids < 3 || !is_atom(ln->kids[1]) || !veq(ln->kids[1]->tok.lex, "into")) { ir_fail(c, "E-IR-UNSUP", "the collect terminal is `collect into <mut slice>` (RFC-0010 §6.5)", tline); return; }
                if (ir_pipe_has_with(ln)) { ir_fail(c, "E-PIPE-WITH", "`collect into` calls no op, so it takes no context — `with` belongs to `filter`·`map`·`any`·`all`·`scan`·`fold`·`zip`·`enumerate` (RFC-0121 §6.1)", tline); return; }
                term = 0; term_arg = ln->kids[2];
                if (nprep + 1 > 24) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, 2, 3, (proven_size_t)-1, true, false, tline };
            } else if (veq(h, "count")) {
                if (ir_pipe_has_with(ln)) { ir_fail(c, "E-PIPE-WITH", "`count` calls no op, so it takes no context (RFC-0121 §6.1)", tline); return; }
                term = 2;
            } else if (veq(h, "any") || veq(h, "all")) {
                if (ln->nkids < 2 || !is_atom(ln->kids[1])) { ir_fail(c, "E-FOLD-OP", "`any`/`all` needs a predicate op NAME (RFC-0010 §6.2)", tline); return; }
                bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[1]->tok.lex, &of);
                if (!of) { ir_fail(c, "E-FOLD-OP", "any/all names an op that does not exist", tline); return; }
                proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, 1, &wf, tline); if (c->failed) return;
                if (c->out->defs[oi].nparams != (hw ? 2u : 1u) || c->out->defs[oi].param_cap) {
                    ir_fail(c, hw ? "E-PIPE-CONTEXT-ARG" : "E-FOLD-OP", hw ? "with a context, any/all's predicate takes exactly TWO arguments (the element, the context) (RFC-0121 §6.1)"
                                                                       : "any/all's predicate takes exactly ONE argument (the element)", tline); return; }
                term = veq(h, "any") ? 3 : 4; term_op = oi;
                if (hw) { if (c->nlocals + 1 > IR_MAXLOCALS || nprep + 1 > 24) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                          term_hasctx = true; term_ctx = c->nlocals++; c->locals[term_ctx].name = (proven_u8str_view_t){ 0 };
                          prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, term_ctx, true, true, tline }; any_with = true; }
            } else if (veq(h, "fold")) {
                if (ln->nkids < 3 || !is_atom(ln->kids[2])) { ir_fail(c, "E-FOLD-OP", "the fold terminal is `fold <init> <op>` — the op is a NAME (RFC-0010 §6.2)", tline); return; }
                bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[2]->tok.lex, &of);
                if (!of) { ir_fail(c, "E-FOLD-OP", "fold's op names an op that does not exist", tline); return; }
                proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, 2, &wf, tline); if (c->failed) return;
                if (c->out->defs[oi].nparams != (hw ? 3u : 2u) || c->out->defs[oi].param_cap) {
                    ir_fail(c, hw ? "E-PIPE-CONTEXT-ARG" : "E-FOLD-OP", hw ? "with a context, fold's op takes exactly THREE arguments (acc, element, context) (RFC-0121 §6.1)"
                                                                       : "fold's op takes exactly TWO arguments (acc, element)", tline); return; }
                term = 1; term_op = oi; term_arg = ln->kids[1];
                if (nprep + 2 > 24) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, 1, 2, acc, true, false, tline };
                if (hw) { if (c->nlocals + 1 > IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                          term_hasctx = true; term_ctx = c->nlocals++; c->locals[term_ctx].name = (proven_u8str_view_t){ 0 };
                          prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, term_ctx, true, true, tline }; any_with = true; }
            } else {
                // ★ G5 — 닫힌 스테이지 어휘. 모르는 낱말이 스테이지 자리에 오면 **거절**한다. 이것이
                //   융합 보장의 문법적 근거다: 융합 못 할 것은 애초에 **쓸 수 없다**(절벽이 생기지 않는다).
                ir_fail(c, "E-PIPE-STAGE",
                        "this word is not a `pipe` stage. The stage vocabulary is CLOSED (RFC-0010 G5/D-A): "
                        "stages are `filter <op> .`, `map <op> .`, `take <n> .`, `skip <n> .`, `enumerate <op> .`, "
                        "`zip <other> <op> .` and `scan <init> <op> .`, and the pipeline ends with exactly one "
                        "terminal — `collect into <mut slice> .`, `fold <init> <op> .`, `count .`, `any <op> .` "
                        "or `all <op> .`. Fusion here is the "
                        "MEANING, not an optimization, so anything that could not fuse into the single loop is "
                        "not writable as a stage — use an explicit loop, or break the pipeline with an explicit "
                        "intermediate collect", tline);
                return;
            }
        }
        if (term < 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `pipe` must end with exactly ONE terminal: `collect into <mut slice> .` or `fold <init> <op> .` (RFC-0010 G1)", tline); return; }

        // ★★★★★ **값을 잃는 변환은 암묵적으로 일어나지 않는다** (정본 §6.2.5(1) · 결함 노트 #59, 2026-09-16).
        //   `map` 이 `u64` 를 내는데 `collect into` 가 `mut slice u8` 이면 통과했고, 값이 **조용히
        //   감겼다**(1000 → 232 · 2000 → 208, VM·네이티브 같음). 좁히는 일은 이름 붙은 연산으로
        //   **적어서** 한다(`narrow`·`narrow_wrap`·`narrow_sat`). 여기서는 그 이름이 없다.
        //   ★ 마지막 `map` 만 보던 동안 `map` 이 없는 줄(원천을 그대로 담는 것)과 `zip` · `enumerate` · `scan` 이 빠져나갔다:
        //   `u64` 300 이 `u8` 자리에 44 로 들어갔다(2026-12-28 — `origin-map.py unproven` 이 시험 없는 진단으로 짚었다).

        // ── preamble
        // ★ `collect into` 의 j 는 u64 다 — 그 덧셈은 «받는 자리가 찼다» 가드 뒤라 상계가 선다(`count` 의 j 는 안 준다, 위 주석).
        if (term == 0) c->locals[j].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
        if (term == 0 || term == 2) { ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)j); }
        else if (term == 3) { ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)acc); }   // any: 기본 false
        else if (term == 4) { ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_STORE, (proven_i64)acc); }   // all: 기본 true
        proven_size_t ou = 0;
        if (term == 0) { if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "pipe: too many locals", tline); return; }
                         ou = c->nlocals++; c->locals[ou].name = (proven_u8str_view_t){ 0 }; }
        // ★ 루프 밖에서 **한 번** 평가하는 것들(fold 초깃값 · collect 받는 자리 · zip 짝 · scan 초깃값 · `with` 식).
        //   `with` 가 없으면 옛 차례(끝 단계의 것 먼저, 그다음 단계 차례) — 있으면 절 차례 그대로(RFC-0121 §6.3).
        //   준비 중 하나가 실패(`try` · panic)하면 뒤 준비도 순회도 없다 — 차례대로 흐르는 코드라 저절로 그렇다.
        (void)nzip;
        for (int pass = 0; pass < 2; pass++)
            for (proven_size_t q = 0; q < nprep; q++) {
                if (any_with ? pass == 1 : ((pass == 0) != prep[q].term)) continue;
                proven_size_t ap = prep[q].from;
                ir_value(c, (low_cst_t **)prep[q].kids, &ap, prep[q].to);
                if (c->failed) return;
                if (ap != prep[q].to) {
                    ir_fail(c, "E-PIPE-WITH", "the context after `with` is ONE expression and it ends at the stage's `.` — here words are left "
                            "over. Several settings go into one value without references (a struct) (RFC-0121 §6.1)", prep[q].line);
                    return;
                }
                if (prep[q].slot == (proven_size_t)-1) {
                    if (!c->tstk_bad && c->tsp > 0) dst_elem = c->tstk[c->tsp - 1];
                    if (!dst_elem.known && term_arg && is_atom(term_arg)) {
                        bool df; proven_size_t dsl = ir_local_find(c, term_arg->tok.lex, &df);
                        if (df) dst_elem = c->locals[dsl].elem;
                    }
                }
                ir_emit(c, IRW_STORE, (proven_i64)(prep[q].slot == (proven_size_t)-1 ? ou : prep[q].slot));
            }
        if (term == 0) {
            for (proven_size_t z = 0; z < nst; z++)
                if (st[z].kind == ST_MAP || st[z].kind == ST_ENUM || st[z].kind == ST_ZIP || st[z].kind == ST_SCAN)
                    flow = ity_of_word_c(c, c->out->defs[st[z].op].out_tyname);
            if (ir_collect_loses(flow, dst_elem)) {
                ir_fail(c, "E-TYPE-COLLECT",
                        "this `collect into` would put a value into a buffer that cannot hold it (narrower, or of another sign or kind), and "
                        "that loses it silently (measured: 1000 became 232). A conversion that "
                        "loses value never happens implicitly here (§6.2.5) — put a `map` in front "
                        "that says which narrowing you mean (`narrow`, `narrow_wrap`, `narrow_sat`, "
                        "`narrow_try`), or collect into a buffer of the produced type", tline);
                return;
            }
        }
        for (proven_size_t z = 0; z < nst; z++)
            if (st[z].kind == ST_TAKE || st[z].kind == ST_SKIP || st[z].kind == ST_ENUM || st[z].kind == ST_ZIP)
                { ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)st[z].ctr); }   // ★ scan 은 제외 — init 을 든다
        ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)i);

        // ── 단일 루프: cond
        proven_size_t cond = c->code.len;
        proven_size_t ov = 0;
        if (nexth != (proven_size_t)-1) {
            // ★★★ **pull 소스에서는 take 소진을 *pull 전에* 검사한다** (2026-07-23, F1 수정).
            //   `send it next` 는 소스를 **한 칸 전진시키는 부수효과**다 — take 한도를 다 채운
            //   뒤에도 루프 머리가 무조건 pull 하면 **원소 하나를 뽑아 버린다**(다음 pipe 가 그
            //   다음 원소부터 봐서 조용히 유실). 슬라이스 소스는 인덱스라 무해하지만 pull 은 아니다.
            //   ⇒ take 카운터가 남았을 때만(모든 take 스테이지에 대해 ctr < n) pull 한다.
            //   단락 스테이지(§8-2)의 "상류를 멈춘다" 를 pull 소스에서도 지키는 자리다.
            ov = c->nlocals++; c->locals[ov].name = (proven_u8str_view_t){ 0 };
            proven_size_t tk_brz[9]; proven_size_t ntk = 0;
            for (proven_size_t z = 0; z < nst; z++)
                if (st[z].kind == ST_TAKE) {
                    ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_CONST, st[z].n); ir_emit(c, IRW_LT, PU64);
                    tk_brz[ntk++] = ir_emit(c, IRW_BRZ, 0);   // 소진 → pull 건너뛰고 종료로
                }
            // ★ **collect 의 sink-full 단락도 pull 전에** — out 이 꽉 차면(§6.5 유계 싱크) 더는 pull 안 한다.
            //   전엔 sink-full 을 pull **뒤** cond 의 AND 에서만 봐, 꽉 찬 뒤에도 원소 하나를 뽑아 버렸다
            //   (take 없는 map→collect 가 len-0 싱크에도 소스를 한 칸 전진시켰다 — 같은 근인).
            ir_emit(c, IRW_LOAD, (proven_i64)sv); ir_emit(c, IRW_CALL, (proven_i64)nexth);
            ir_emit(c, IRW_STORE, (proven_i64)ov);
            ir_emit(c, IRW_LOAD, (proven_i64)ov); ir_emit(c, IRW_ISSOME, 0);
            // is_some 결과가 스택에 있다 — take 소진이면 그 자리에 0(거짓)을 놓아 루프를 끝낸다.
            if (ntk) {
                proven_size_t past = ir_emit(c, IRW_BR, 0);
                for (proven_size_t q = 0; q < ntk; q++) ir_at(c, tk_brz[q])->a = (proven_i64)c->code.len;
                ir_emit(c, IRW_CONST, 0);   // 소진 경로 — 계속 여부 = 거짓
                ir_at(c, past)->a = (proven_i64)c->code.len;
            }
        } else {
            ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_LOAD, (proven_i64)sv); ir_emit(c, IRW_LEN, 0); ir_emit(c, IRW_LT, PU64);
        }
        proven_size_t brz = ir_emit(c, IRW_BRZ, 0);

        // ── 스테이지 폴드: x 를 스택 위에 두고 filter 는 건너뛰기, map 은 재바인딩
        proven_size_t skips[8]; proven_size_t nskip = 0;
        proven_size_t sc_break[10]; proven_size_t nsc = 0;
        if (nexth != (proven_size_t)-1) { ir_emit(c, IRW_LOAD, (proven_i64)ov); ir_emit(c, IRW_SOMEVAL, 0); }   // x = some_value o
        else { ir_emit(c, IRW_LOAD, (proven_i64)sv); ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_INDEX, 0); }   // x = src[i]
        proven_size_t xv = c->nlocals++; c->locals[xv].name = (proven_u8str_view_t){ 0 };
        ir_emit(c, IRW_STORE, (proven_i64)xv);
        for (proven_size_t z = 0; z < nst; z++) {
            if (st[z].kind == ST_FILTER) {
                ir_emit(c, IRW_LOAD, (proven_i64)xv);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);   // ★ 문맥은 늘 마지막 인자(RFC-0121 §6.1)
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op);
                skips[nskip++] = ir_emit(c, IRW_BRZ, 0);          // 통과 못하면 이 원소는 버린다
            } else if (st[z].kind == ST_TAKE) {
                // 이미 n 개를 통과시켰으면 **루프를 곧장 빠져나온다**(상류 중지).
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_CONST, st[z].n); ir_emit(c, IRW_LT, PU64);
                proven_size_t go = ir_emit(c, IRW_BRZ, 0);        // 남은 몫이 없으면 탈출
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64);
                ir_emit(c, IRW_STORE, (proven_i64)st[z].ctr);
                proven_size_t pass = ir_emit(c, IRW_BR, 0);
                ir_at(c, go)->a = (proven_i64)c->code.len;
                sc_break[nsc++] = ir_emit(c, IRW_BR, 0);
                ir_at(c, pass)->a = (proven_i64)c->code.len;
            } else if (st[z].kind == ST_SCAN) {
                // acc = op(acc, x) ; 흘려보내는 값 = acc (원소 수는 그대로 1:1)
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_LOAD, (proven_i64)xv);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op); ir_emit(c, IRW_STORE, (proven_i64)st[z].ctr);
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_STORE, (proven_i64)xv);
            } else if (st[z].kind == ST_ENUM) {
                // x = f(i, x) — 인덱스는 **이 스테이지에 도달한 순번**이다(앞선 filter 를 반영한다)
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_LOAD, (proven_i64)xv);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op); ir_emit(c, IRW_STORE, (proven_i64)xv);
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, 0);
                ir_emit(c, IRW_STORE, (proven_i64)st[z].ctr);
            } else if (st[z].kind == ST_ZIP) {
                // 짧은 쪽이 끝나면 **전체 종료**(단락) — 그래야 두 흐름의 짝이 항상 맞는다
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_LOAD, (proven_i64)st[z].oth);
                ir_emit(c, IRW_LEN, 0); ir_emit(c, IRW_LT, PU64);
                proven_size_t go2 = ir_emit(c, IRW_BRZ, 0);
                ir_emit(c, IRW_LOAD, (proven_i64)xv);
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].oth); ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_INDEX, 0);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op); ir_emit(c, IRW_STORE, (proven_i64)xv);
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64);
                ir_emit(c, IRW_STORE, (proven_i64)st[z].ctr);
                proven_size_t pass2 = ir_emit(c, IRW_BR, 0);
                ir_at(c, go2)->a = (proven_i64)c->code.len;
                sc_break[nsc++] = ir_emit(c, IRW_BR, 0);
                ir_at(c, pass2)->a = (proven_i64)c->code.len;
            } else if (st[z].kind == ST_SKIP) {
                // 앞 n 개는 버린다(세면서). 단락이 아니다 — 뒤 원소는 계속 흐른다.
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_CONST, st[z].n); ir_emit(c, IRW_LT, PU64);
                proven_size_t keep = ir_emit(c, IRW_BRZ, 0);      // 이미 다 버렸으면 통과
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctr); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64);
                ir_emit(c, IRW_STORE, (proven_i64)st[z].ctr);
                skips[nskip++] = ir_emit(c, IRW_BR, 0);           // 이 원소는 버린다 → i++ 로
                ir_at(c, keep)->a = (proven_i64)c->code.len;
            } else {
                ir_emit(c, IRW_LOAD, (proven_i64)xv);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op);
                ir_emit(c, IRW_STORE, (proven_i64)xv);            // 원소 재바인딩(SSA)
            }
        }
        // ── sink — ★★ X-0062 (소유자 결정 ⓒ): 꽉 찬 자리에서 **말없이 멈추지 않는다.** 전엔 cond 에 `j < len(out)` 을
        //   두어 남은 원소를 조용히 버렸다. 이제 찬 뒤에 원소가 오면 이 쓰기의 경계 검사가 멈춘다(VM·네이티브 같다).
        if (term == 0) {
            ir_emit_sinkfull_guard(c, ou, j);   // ★ X-0065 — 넘침은 «받는 자리가 찼다» 로 이름을 대고 멈춘다
            ir_emit(c, IRW_LOAD, (proven_i64)ou); ir_emit(c, IRW_LOAD, (proven_i64)j); ir_emit(c, IRW_LOAD, (proven_i64)xv);
            ir_emit(c, IRW_ISTORE, 0);
            ir_emit(c, IRW_LOAD, (proven_i64)j); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)j);
        } else if (term == 2) {
            ir_emit(c, IRW_LOAD, (proven_i64)j); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, 0); ir_emit(c, IRW_STORE, (proven_i64)j);
        } else if (term == 3 || term == 4) {
            // ★ 단락 종료(§6.3): any 는 첫 참에서, all 은 첫 거짓에서 **루프를 곧장 빠져나온다**.
            //   그래서 무한이 아닌 소스에서도 필요한 만큼만 읽는다 — 이것이 §8-8 pull 소스의 전제이기도 하다.
            ir_emit(c, IRW_LOAD, (proven_i64)xv);
            if (term_hasctx) ir_emit(c, IRW_LOAD, (proven_i64)term_ctx);
            ir_emit(c, IRW_CALL, (proven_i64)term_op);
            if (term == 4) ir_emit(c, IRW_NOT, 0);            // all: 술어가 거짓일 때 빠져나온다
            proven_size_t cont = ir_emit(c, IRW_BRZ, 0);      // 조건이 0 이면 계속
            ir_emit(c, IRW_CONST, term == 3 ? 1 : 0); ir_emit(c, IRW_STORE, (proven_i64)acc);
            sc_break[nsc++] = ir_emit(c, IRW_BR, 0);          // 루프 밖으로
            ir_at(c, cont)->a = (proven_i64)c->code.len;
        } else {
            ir_emit(c, IRW_LOAD, (proven_i64)acc); ir_emit(c, IRW_LOAD, (proven_i64)xv);
            if (term_hasctx) ir_emit(c, IRW_LOAD, (proven_i64)term_ctx);
            ir_emit(c, IRW_CALL, (proven_i64)term_op); ir_emit(c, IRW_STORE, (proven_i64)acc);
        }
        for (proven_size_t z = 0; z < nskip; z++) ir_at(c, skips[z])->a = (proven_i64)c->code.len;   // 버린 원소도 i++ 로
        if (nexth == (proven_size_t)-1) { ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)i); }
        ir_emit(c, IRW_BR, (proven_i64)cond);
        ir_at(c, brz)->a = (proven_i64)c->code.len;
        for (proven_size_t z = 0; z < nsc; z++) ir_at(c, sc_break[z])->a = (proven_i64)c->code.len;
        // ── epilogue: 파이프라인은 **식**이다(§6.1) — 값을 남긴다. 문장 자리면 호출자가 DROP 한다.
        ir_emit(c, IRW_LOAD, (proven_i64)((term == 0 || term == 2) ? j : acc));
        if (!as_value) ir_emit(c, IRW_DROP, 0);
        return;
}

// ── ★★★ RFC-0165 (`bulk` · `parallel bulk`) IR 하강 ───────────────────────────────────
static proven_u8 ir_bulk_ebits(ityp_t el, bool *sflt) {
    if (sflt) *sflt = false;
    if (!el.known) return 8;
    if (el.flt) { if (sflt) *sflt = true; return 255; }
    switch (el.bits) {
        case 8:  return el.sign ? 108 : 8;
        case 16: return el.sign ? 116 : 16;
        case 32: return el.sign ? 132 : 32;
        case 64: return el.sign ? 164 : 64;
        default: return 255;
    }
}
static proven_u8 ir_bulk_esz(ityp_t el) {
    if (!el.known) return 1;
    proven_u8 b = (proven_u8)(el.bits >= 8 ? low_int_bytes(el.bits) : 0);
    return b ? b : 1;
}
static proven_u8 ir_bulk_red_code(proven_u8str_view_t ro) {
    if (veq(ro, "add")) return 1;
    if (veq(ro, "min")) return 3;
    if (veq(ro, "max")) return 4;
    if (veq(ro, "bit_and")) return 5;
    if (veq(ro, "bit_or")) return 6;
    if (veq(ro, "bit_xor")) return 7;
    if (veq(ro, "wrap_add")) return 8;
    if (veq(ro, "wrap_mul")) return 9;
    return 0;
}
static void ir_bulk_emit_red_ins(ir_ctx_t *c, proven_u8 rop, ityp_t acc_ty) {
    proven_i64 am = acc_ty.known ? (IR_TY_KNOWN | (acc_ty.sign ? IR_TY_SIGNED : 0) | (acc_ty.flt ? IR_TY_FLT : 0) | acc_ty.bits) : 0;
    switch (rop) {
        case 1: ir_emit(c, IRW_ADD, am); break;
        case 3: ir_emit(c, IRW_BINM, 1 | ((acc_ty.known && !acc_ty.flt && !acc_ty.sign) ? IR_BINM_UNS : 0)); break;
        case 4: ir_emit(c, IRW_BINM, 2 | ((acc_ty.known && !acc_ty.flt && !acc_ty.sign) ? IR_BINM_UNS : 0)); break;
        case 5: ir_emit(c, IRW_BAND, 0); break;
        case 6: ir_emit(c, IRW_BOR, 0); break;
        case 7: ir_emit(c, IRW_BXOR, 0); break;
        case 8: ir_emit(c, IRW_ADD, am | IR_POL_WRAP); break;
        case 9: ir_emit(c, IRW_MUL, am | IR_POL_WRAP); break;
        default: ir_emit(c, IRW_ADD, am); break;
    }
}
static proven_u8str_view_t ir_bulk_tyname(ityp_t t) {
    if (!t.known) return proven_u8str_view_from_cstr("u64");
    if (t.flt) return proven_u8str_view_from_cstr(t.bits == 32 ? "f32" : "f64");
    if (t.sign) {
        return proven_u8str_view_from_cstr(t.bits == 8 ? "i8" : t.bits == 16 ? "i16" : t.bits == 32 ? "i32" : "i64");
    }
    return proven_u8str_view_from_cstr(t.bits == 8 ? "u8" : t.bits == 16 ? "u16" : t.bits == 32 ? "u32" : "u64");
}
static void ir_bulk_set_slice_param(ir_ctx_t *wc, low_ir_def_t *w, proven_u8 q, ityp_t el, proven_u16 selem, bool is_mut) {
    w->param_slice |= (1u << q);
    if (is_mut) w->param_mutw |= (1u << q);
    bool sflt = false;
    proven_u8 eb = ir_bulk_ebits(el, &sflt);
    proven_u8 ez = selem ? (proven_u8)wc->out->structs[selem - 1].total : ir_bulk_esz(el);
    if (selem) {
        w->param_ebits[q] = 255;
        w->param_esz[q] = ez;
        w->param_selem[q] = selem;
    } else {
        w->param_ebits[q] = eb;
        w->param_esz[q] = ez;
        if (sflt) w->param_sflt |= (1u << q);
    }
    wc->locals[q].elem = el;
}
static void ir_bulk_emit_varray(ir_ctx_t *wc, proven_size_t sl, ityp_t el, proven_u16 selem) {
    proven_u8 ez = selem ? (proven_u8)wc->out->structs[selem - 1].total : ir_bulk_esz(el);
    if (selem == 0 && ez <= 1 && (!el.known || !el.sign)) return;
    proven_i64 meta = (proven_i64)ez | (el.flt ? IR_FLT_BIT : 0) | ((el.known && el.sign) ? IR_SGN_BIT : 0) |
                      (selem ? (IR_STRUCT_BIT | ((proven_i64)(selem - 1) << 20)) : 0);
    ir_emit(wc, IRW_LOAD, (proven_i64)sl);
    ir_emit(wc, IRW_VARRAY, meta);
    ir_emit(wc, IRW_STORE, (proven_i64)sl);
}

void ir_bulk(ir_ctx_t *c, const low_cst_t *f, bool is_par, bool as_value) {
    const proven_i64 PU64 = (proven_i64)(IR_TY_KNOWN | 64);
    proven_size_t b = form_block_index(f);
    proven_size_t first = is_par ? 2u : 1u;
    if (b == f->nkids || b <= first) { ir_fail(c, "E-IR-UNSUP", "`bulk` needs a source and a `do … end` block", f->line); return; }

    proven_size_t src_end = b;
    proven_i64 min_chunk = 0;
    for (proven_size_t q = first + 1; q + 1 < b; q++) {
        if (is_atom(f->kids[q]) && veq(f->kids[q]->tok.lex, "min")) {
            src_end = q;
            proven_i64 mv = 0;
            if (is_atom(f->kids[q + 1]) && ir_int_lit(f->kids[q + 1]->tok.lex, &mv) && mv > 0) min_chunk = mv;
            break;
        }
    }

    const low_cst_t *blk = f->kids[b];
    enum { BST_FILTER, BST_MAP, BST_SKIP, BST_TAKE, BST_ENUM, BST_ZIP };
    struct {
        int kind; proven_size_t op; proven_i64 n; proven_size_t off_slot; proven_size_t oth;
        bool hasctx; proven_size_t ctx; proven_u8 off_param; proven_u8 ctx_param;
    } st[8];
    proven_size_t nst = 0;

    enum { BTERM_COUNT = 0, BTERM_COLLECT_INTO = 1, BTERM_COMPACT_INTO = 2, BTERM_REDUCE = 3, BTERM_ANY = 4, BTERM_ALL = 5, BTERM_COLLECT_INPLACE = 6 };
    int term = -1;
    proven_size_t term_op = 0;
    const low_cst_t *term_arg = NULL;
    proven_u32 tline = f->line;
    bool term_hasctx = false; proven_size_t term_ctx = 0; proven_u8 term_ctx_param = 0;
    proven_u8 red_op = 0;

    struct { const low_cst_t *const *kids; proven_size_t from, to, slot; bool isctx; proven_u32 line; } prep[24];
    proven_size_t nprep = 0;
    proven_size_t stage_ops[8]; proven_u8 n_stage_ops = 0;
    bool seen_filter = false;
    proven_size_t zip_slot = 0;
    bool has_zip = false;
    const low_cst_t *red_init_nd = NULL;

    for (proven_size_t z = 0; z < blk->nkids; z++) {
        const low_cst_t *ln = blk->kids[z];
        if (!ln || ln->kind != LOW_CST_FORM || !ln->nkids || !is_atom(ln->kids[0])) continue;
        proven_u8str_view_t h = ln->kids[0]->tok.lex; tline = ln->kids[0]->tok.line;
        bool ist = veq(h, "take"), isk = veq(h, "skip");
        if (ist || isk) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` stage may not come AFTER the terminal", tline); return; }
            if (seen_filter) { ir_fail(c, "E-BULK-ORDER", "`skip`/`take` cannot come after `filter` in `bulk`", tline); return; }
            if (ir_pipe_has_with(ln)) { ir_fail(c, "E-PIPE-WITH", "`take`/`skip` take no context", tline); return; }
            proven_i64 nn = 0;
            if (nst >= 8 || ln->nkids < 2 || !is_atom(ln->kids[1]) || !ir_int_lit(ln->kids[1]->tok.lex, &nn) || nn < 0) {
                ir_fail(c, "E-BULK-STAGE", "`take`/`skip` needs a non-negative comptime integer count", tline); return;
            }
            st[nst].kind = ist ? BST_TAKE : BST_SKIP; st[nst].n = nn;
            st[nst].hasctx = false; st[nst].off_slot = 0; st[nst].oth = 0;
            nst++;
            continue;
        }
        bool ise = veq(h, "enumerate"), isz = veq(h, "zip");
        if (ise || isz) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` stage may not come AFTER the terminal", tline); return; }
            if (ise && seen_filter) { ir_fail(c, "E-BULK-ORDER", "`enumerate` cannot come after `filter` in `bulk`", tline); return; }
            proven_size_t need = isz ? 3u : 2u;
            if (nst >= 8 || ln->nkids < need || !is_atom(ln->kids[need - 1])) {
                ir_fail(c, "E-FOLD-OP", isz ? "`zip` needs `<other-slice> <op>`" : "`enumerate` needs `<op>`", tline); return;
            }
            bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[need - 1]->tok.lex, &of);
            if (!of) { ir_fail(c, "E-FOLD-OP", "this `bulk` stage names an op that does not exist", tline); return; }
            proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, need - 1, &wf, tline); if (c->failed) return;
            if (c->out->defs[oi].nparams != (hw ? 3u : 2u) || c->out->defs[oi].param_cap) {
                ir_fail(c, hw ? "E-PIPE-CONTEXT-ARG" : "E-FOLD-OP", "wrong argument count for stage op", tline); return;
            }
            if (n_stage_ops < 8) stage_ops[n_stage_ops++] = oi;
            st[nst].kind = ise ? BST_ENUM : BST_ZIP; st[nst].op = oi; st[nst].hasctx = false;
            if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", tline); return; }
            st[nst].off_slot = c->nlocals++;
            c->locals[st[nst].off_slot].name = (proven_u8str_view_t){ 0 };
            c->locals[st[nst].off_slot].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
            st[nst].oth = 0;
            if (isz) {
                if (has_zip) { ir_fail(c, "E-BULK-STAGE", "`parallel bulk` supports at most one `zip` stage", tline); return; }
                if (c->nlocals >= IR_MAXLOCALS || nprep >= 24) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", tline); return; }
                has_zip = true; zip_slot = c->nlocals++; c->locals[zip_slot].name = (proven_u8str_view_t){ 0 };
                st[nst].oth = zip_slot;
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, 1, 2, zip_slot, false, tline };
            }
            if (hw) {
                if (c->nlocals >= IR_MAXLOCALS || nprep >= 24) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", tline); return; }
                st[nst].hasctx = true; st[nst].ctx = c->nlocals++; c->locals[st[nst].ctx].name = (proven_u8str_view_t){ 0 };
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, st[nst].ctx, true, tline };
            }
            nst++;
            continue;
        }
        bool isf = veq(h, "filter"), ism = veq(h, "map");
        if (isf || ism) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` stage may not come AFTER the terminal", tline); return; }
            if (nst >= 8 || ln->nkids < 2 || !is_atom(ln->kids[1])) { ir_fail(c, "E-FOLD-OP", "`filter`/`map` needs an op NAME", tline); return; }
            bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[1]->tok.lex, &of);
            if (!of) { ir_fail(c, "E-FOLD-OP", "this `bulk` stage names an op that does not exist", tline); return; }
            proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, 1, &wf, tline); if (c->failed) return;
            if (c->out->defs[oi].nparams != (hw ? 2u : 1u) || c->out->defs[oi].param_cap) {
                ir_fail(c, hw ? "E-PIPE-CONTEXT-ARG" : "E-FOLD-OP", "wrong argument count for stage op", tline); return;
            }
            if (n_stage_ops < 8) stage_ops[n_stage_ops++] = oi;
            if (isf) seen_filter = true;
            st[nst].kind = isf ? BST_FILTER : BST_MAP; st[nst].op = oi; st[nst].hasctx = false;
            if (hw) {
                if (c->nlocals >= IR_MAXLOCALS || nprep >= 24) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", tline); return; }
                st[nst].hasctx = true; st[nst].ctx = c->nlocals++; c->locals[st[nst].ctx].name = (proven_u8str_view_t){ 0 };
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, st[nst].ctx, true, tline };
            }
            nst++;
            continue;
        }
        if (veq(h, "collect")) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` has one terminal at the end", tline); return; }
            if (ir_pipe_has_with(ln)) { ir_fail(c, "E-PIPE-WITH", "`collect` takes no context", tline); return; }
            if (ln->nkids >= 2 && is_atom(ln->kids[1]) && veq(ln->kids[1]->tok.lex, "inplace")) {
                term = BTERM_COLLECT_INPLACE;
            } else if (ln->nkids >= 3 && is_atom(ln->kids[1]) && veq(ln->kids[1]->tok.lex, "into")) {
                term = BTERM_COLLECT_INTO; term_arg = ln->kids[2];
                if (nprep >= 24) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", tline); return; }
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, 2, 3, (proven_size_t)-1, false, tline };
            } else {
                ir_fail(c, "E-IR-UNSUP", "the collect terminal is `collect into <mut slice>` or `collect inplace`", tline); return;
            }
        } else if (veq(h, "compact")) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` has one terminal at the end", tline); return; }
            if (ir_pipe_has_with(ln)) { ir_fail(c, "E-PIPE-WITH", "`compact` takes no context", tline); return; }
            if (ln->nkids < 3 || !is_atom(ln->kids[1]) || !veq(ln->kids[1]->tok.lex, "into")) {
                ir_fail(c, "E-BULK-STAGE", "`compact` requires `into <mut slice>`", tline); return;
            }
            term = BTERM_COMPACT_INTO; term_arg = ln->kids[2];
            if (nprep >= 24) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", tline); return; }
            prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, 2, 3, (proven_size_t)-1, false, tline };
        } else if (veq(h, "count")) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` has one terminal at the end", tline); return; }
            if (ir_pipe_has_with(ln)) { ir_fail(c, "E-PIPE-WITH", "`count` takes no context", tline); return; }
            term = BTERM_COUNT;
        } else if (veq(h, "any") || veq(h, "all")) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` has one terminal at the end", tline); return; }
            if (ln->nkids < 2 || !is_atom(ln->kids[1])) { ir_fail(c, "E-FOLD-OP", "`any`/`all` needs a predicate op NAME", tline); return; }
            bool of; proven_size_t oi = ir_def_find_in(c, ln->kids[1]->tok.lex, &of);
            if (!of) { ir_fail(c, "E-FOLD-OP", "any/all names an op that does not exist", tline); return; }
            proven_size_t wf = 0; bool hw = ir_pipe_with(c, ln, 1, &wf, tline); if (c->failed) return;
            if (c->out->defs[oi].nparams != (hw ? 2u : 1u) || c->out->defs[oi].param_cap) {
                ir_fail(c, hw ? "E-PIPE-CONTEXT-ARG" : "E-FOLD-OP", "wrong argument count for predicate op", tline); return;
            }
            if (n_stage_ops < 8) stage_ops[n_stage_ops++] = oi;
            term = veq(h, "any") ? BTERM_ANY : BTERM_ALL; term_op = oi;
            if (hw) {
                if (c->nlocals >= IR_MAXLOCALS || nprep >= 24) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", tline); return; }
                term_hasctx = true; term_ctx = c->nlocals++; c->locals[term_ctx].name = (proven_u8str_view_t){ 0 };
                prep[nprep++] = (typeof(prep[0])){ (const low_cst_t *const *)ln->kids, wf, ln->nkids, term_ctx, true, tline };
            }
        } else if (veq(h, "reduce")) {
            if (term >= 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "a `bulk` has one terminal at the end", tline); return; }
            if (ln->nkids < 3 || !is_atom(ln->kids[2])) { ir_fail(c, "E-BULK-STAGE", "`reduce` takes `<init> <associative-op>`", tline); return; }
            red_op = ir_bulk_red_code(ln->kids[2]->tok.lex);
            if (!red_op) { ir_fail(c, "E-PAR-ASSOC", "unsupported associative operator for `bulk` `reduce`", tline); return; }
            term = BTERM_REDUCE; red_init_nd = ln->kids[1];
        } else {
            ir_fail(c, "E-BULK-STAGE", "this stage is not in the closed `bulk` stage vocabulary", tline); return;
        }
    }
    if (term < 0) { ir_fail(c, "E-PIPE-NO-TERMINAL", "`bulk` must end with a terminal", tline); return; }

    bool need_ou = (term == BTERM_COLLECT_INTO || term == BTERM_COMPACT_INTO);
    bool need_acc = (term == BTERM_REDUCE || (!is_par && (term == BTERM_ANY || term == BTERM_ALL)));
    bool need_ij = !is_par;
    proven_size_t need_n = 3u + (need_ou ? 1u : 0u) + (need_acc ? 1u : 0u) + (need_ij ? 2u : 0u);
    if (c->nlocals + need_n > IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", f->line); return; }
    proven_size_t sv = c->nlocals++, lo_v = c->nlocals++, hi_v = c->nlocals++;
    proven_size_t ou = need_ou ? c->nlocals++ : 0;
    proven_size_t acc = need_acc ? c->nlocals++ : 0;
    proven_size_t i = need_ij ? c->nlocals++ : 0;
    proven_size_t j = need_ij ? c->nlocals++ : 0;
    c->locals[lo_v].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
    c->locals[hi_v].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
    c->locals[sv].name = c->locals[lo_v].name = c->locals[hi_v].name = (proven_u8str_view_t){ 0 };
    if (need_ou) c->locals[ou].name = (proven_u8str_view_t){ 0 };
    if (need_acc) c->locals[acc].name = (proven_u8str_view_t){ 0 };
    if (need_ij) {
        c->locals[i].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
        c->locals[i].name = c->locals[j].name = (proven_u8str_view_t){ 0 };
    }

    // Evaluate source
    ityp_t src_elem = ITY_UNK;
    proven_u16 src_selem = 0;
    {
        proven_size_t sp2 = first;
        ir_value(c, f->kids, &sp2, src_end);
        if (c->failed) return;
        if (!c->tstk_bad && c->tsp > 0 && c->tstk[c->tsp - 1].known) src_elem = c->tstk[c->tsp - 1];
        if (first + 1 == src_end && is_atom(f->kids[first])) {
            bool lf; proven_size_t lsl = ir_local_find(c, f->kids[first]->tok.lex, &lf);
            if (lf && !src_elem.known) src_elem = c->locals[lsl].elem;
            if (lf && lsl < LOW_MAX_PARAMS && c->out->ndefs > 0) {
                for (proven_size_t q = 0; q < c->out->ndefs; q++) {
                    if (proven_u8str_view_eq(c->out->defs[q].name, c->def_name) && lsl < c->out->defs[q].nparams) {
                        src_selem = c->out->defs[q].param_selem[lsl]; break;
                    }
                }
            }
        }
    }
    c->locals[sv].elem = src_elem;
    ir_emit(c, IRW_STORE, (proven_i64)sv);

    ityp_t dst_elem = ITY_UNK, zip_elem = ITY_UNK;
    proven_u16 dst_selem = 0, zip_selem = 0;
    for (proven_size_t q = 0; q < nprep; q++) {
        proven_size_t ap = prep[q].from;
        ir_value(c, (low_cst_t **)prep[q].kids, &ap, prep[q].to);
        if (c->failed) return;
        if (ap != prep[q].to) {
            ir_fail(c, "E-PIPE-WITH", "trailing words after `with <expr>`", prep[q].line); return;
        }
        if (prep[q].slot == (proven_size_t)-1) {
            if (!c->tstk_bad && c->tsp > 0 && c->tstk[c->tsp - 1].known) dst_elem = c->tstk[c->tsp - 1];
            if (term_arg && is_atom(term_arg)) {
                bool df; proven_size_t dsl = ir_local_find(c, term_arg->tok.lex, &df);
                if (df && !dst_elem.known) dst_elem = c->locals[dsl].elem;
            }
            c->locals[ou].elem = dst_elem;
            ir_emit(c, IRW_STORE, (proven_i64)ou);
        } else {
            if (has_zip && prep[q].slot == zip_slot && !c->tstk_bad && c->tsp > 0 && c->tstk[c->tsp - 1].known)
                zip_elem = c->tstk[c->tsp - 1];
            if (has_zip && prep[q].slot == zip_slot) c->locals[zip_slot].elem = zip_elem;
            ir_emit(c, IRW_STORE, (proven_i64)prep[q].slot);
        }
    }
    if (term == BTERM_REDUCE && red_init_nd) {
        ir_node(c, red_init_nd);
        if (c->failed) return;
        ir_emit(c, IRW_STORE, (proven_i64)acc);
    }

    // Determine pipeline output element type (for reduce accumulator typing & collect inplace check)
    ityp_t cur_elem = src_elem;
    for (proven_size_t z = 0; z < nst; z++) {
        if (st[z].kind == BST_MAP || st[z].kind == BST_ENUM || st[z].kind == BST_ZIP) {
            const low_ir_def_t *od = &c->out->defs[st[z].op];
            if (od->out_tyname.size) {
                ityp_t ot = ity_of_word_c(c, od->out_tyname);
                if (ot.known) cur_elem = ot;
            }
        }
    }
    if (need_ou && ir_collect_loses(cur_elem, dst_elem)) {
        ir_fail(c, "E-TYPE-COLLECT", "this `collect`/`compact into` would put a value into a buffer that cannot hold it (narrower, or of another sign or kind) — "
                                     "put a `map` in front that says which narrowing you mean, or give a buffer of the produced type", tline);
        return;
    }
    if (term == BTERM_COLLECT_INPLACE && src_elem.known && cur_elem.known &&
        (src_elem.bits != cur_elem.bits || src_elem.sign != cur_elem.sign || src_elem.flt != cur_elem.flt)) {
        ir_fail(c, "E-TYPE-COLLECT", "`collect inplace .` requires the final element type to match the source element type identically", tline);
        return;
    }
    if (term == BTERM_REDUCE) c->locals[acc].ty = cur_elem;

    // Compute exact clamped loop bounds [lo_v, hi_v) and per-stage offsets before loop
    ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)lo_v);
    ir_emit(c, IRW_LOAD, (proven_i64)sv); ir_emit(c, IRW_LEN, 0); ir_emit(c, IRW_STORE, (proven_i64)hi_v);
    for (proven_size_t z = 0; z < nst; z++) {
        if (st[z].kind == BST_SKIP) {
            // avail = hi_v - lo_v; step = min(avail, n); lo_v += step;
            ir_emit(c, IRW_LOAD, (proven_i64)hi_v); ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_SUB, PU64);
            ir_emit(c, IRW_CONST, st[z].n); ir_emit(c, IRW_BINM, 1 | IR_BINM_UNS);
            ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)lo_v);
        } else if (st[z].kind == BST_TAKE) {
            // avail = hi_v - lo_v; keep = min(avail, n); hi_v = lo_v + keep;
            ir_emit(c, IRW_LOAD, (proven_i64)hi_v); ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_SUB, PU64);
            ir_emit(c, IRW_CONST, st[z].n); ir_emit(c, IRW_BINM, 1 | IR_BINM_UNS);
            ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)hi_v);
        } else if (st[z].kind == BST_ENUM) {
            ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_STORE, (proven_i64)st[z].off_slot);
        } else if (st[z].kind == BST_ZIP) {
            ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_STORE, (proven_i64)st[z].off_slot);
            // hi_v = min(hi_v, lo_v + len(zip)) — capped safely: keep = min(hi_v - lo_v, len(zip)); hi_v = lo_v + keep
            ir_emit(c, IRW_LOAD, (proven_i64)hi_v); ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_SUB, PU64);
            ir_emit(c, IRW_LOAD, (proven_i64)st[z].oth); ir_emit(c, IRW_LEN, 0); ir_emit(c, IRW_BINM, 1 | IR_BINM_UNS);
            ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)hi_v);
        }
    }

    if (!is_par) {
        // ── 순차 `bulk`: 인라인 루프 ──
        if (term == BTERM_COLLECT_INTO || term == BTERM_COMPACT_INTO) c->locals[j].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
        if (term == BTERM_COUNT || term == BTERM_COLLECT_INTO || term == BTERM_COMPACT_INTO || term == BTERM_COLLECT_INPLACE) {
            ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)j);
        } else if (term == BTERM_ANY) {
            ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)acc);
        } else if (term == BTERM_ALL) {
            ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_STORE, (proven_i64)acc);
        }
        ir_emit(c, IRW_LOAD, (proven_i64)lo_v); ir_emit(c, IRW_STORE, (proven_i64)i);
        proven_size_t cond = c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_LOAD, (proven_i64)hi_v); ir_emit(c, IRW_LT, PU64);
        proven_size_t brz = ir_emit(c, IRW_BRZ, 0);

        proven_size_t skips[8], nskip = 0, sc_break[4], nsc = 0;
        ir_emit(c, IRW_LOAD, (proven_i64)sv); ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_INDEX, 0);
        if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "bulk: too many locals", f->line); return; }
        proven_size_t xv = c->nlocals++; c->locals[xv].name = (proven_u8str_view_t){ 0 };
        c->locals[xv].ty = cur_elem;
        ir_emit(c, IRW_STORE, (proven_i64)xv);

        for (proven_size_t z = 0; z < nst; z++) {
            if (st[z].kind == BST_SKIP || st[z].kind == BST_TAKE) continue;
            if (st[z].kind == BST_FILTER) {
                ir_emit(c, IRW_LOAD, (proven_i64)xv);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op);
                skips[nskip++] = ir_emit(c, IRW_BRZ, 0);
            } else if (st[z].kind == BST_ENUM) {
                ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_LOAD, (proven_i64)st[z].off_slot); ir_emit(c, IRW_SUB, PU64);
                ir_emit(c, IRW_LOAD, (proven_i64)xv);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op); ir_emit(c, IRW_STORE, (proven_i64)xv);
            } else if (st[z].kind == BST_ZIP) {
                ir_emit(c, IRW_LOAD, (proven_i64)xv);
                ir_emit(c, IRW_LOAD, (proven_i64)st[z].oth);
                ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_LOAD, (proven_i64)st[z].off_slot); ir_emit(c, IRW_SUB, PU64);
                ir_emit(c, IRW_INDEX, 0);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op); ir_emit(c, IRW_STORE, (proven_i64)xv);
            } else if (st[z].kind == BST_MAP) {
                ir_emit(c, IRW_LOAD, (proven_i64)xv);
                if (st[z].hasctx) ir_emit(c, IRW_LOAD, (proven_i64)st[z].ctx);
                ir_emit(c, IRW_CALL, (proven_i64)st[z].op); ir_emit(c, IRW_STORE, (proven_i64)xv);
            }
        }
        if (term == BTERM_COLLECT_INTO || term == BTERM_COMPACT_INTO) {
            ir_emit_sinkfull_guard(c, ou, j);
            ir_emit(c, IRW_LOAD, (proven_i64)ou); ir_emit(c, IRW_LOAD, (proven_i64)j); ir_emit(c, IRW_LOAD, (proven_i64)xv);
            ir_emit(c, IRW_ISTORE, 0);
            ir_emit(c, IRW_LOAD, (proven_i64)j); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)j);
        } else if (term == BTERM_COLLECT_INPLACE) {
            ir_emit(c, IRW_LOAD, (proven_i64)sv); ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_LOAD, (proven_i64)xv);
            ir_emit(c, IRW_ISTORE, 0);
            ir_emit(c, IRW_LOAD, (proven_i64)j); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)j);
        } else if (term == BTERM_COUNT) {
            ir_emit(c, IRW_LOAD, (proven_i64)j); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)j);
        } else if (term == BTERM_ANY || term == BTERM_ALL) {
            ir_emit(c, IRW_LOAD, (proven_i64)xv);
            if (term_hasctx) ir_emit(c, IRW_LOAD, (proven_i64)term_ctx);
            ir_emit(c, IRW_CALL, (proven_i64)term_op);
            if (term == BTERM_ALL) ir_emit(c, IRW_NOT, 0);
            proven_size_t cont = ir_emit(c, IRW_BRZ, 0);
            ir_emit(c, IRW_CONST, term == BTERM_ANY ? 1 : 0); ir_emit(c, IRW_STORE, (proven_i64)acc);
            sc_break[nsc++] = ir_emit(c, IRW_BR, 0);
            ir_at(c, cont)->a = (proven_i64)c->code.len;
        } else {
            ir_emit(c, IRW_LOAD, (proven_i64)acc); ir_emit(c, IRW_LOAD, (proven_i64)xv);
            ir_bulk_emit_red_ins(c, red_op, cur_elem);
            ir_emit(c, IRW_STORE, (proven_i64)acc);
        }
        for (proven_size_t z = 0; z < nskip; z++) ir_at(c, skips[z])->a = (proven_i64)c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)i); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, PU64); ir_emit(c, IRW_STORE, (proven_i64)i);
        ir_emit(c, IRW_BR, (proven_i64)cond);
        ir_at(c, brz)->a = (proven_i64)c->code.len;
        for (proven_size_t z = 0; z < nsc; z++) ir_at(c, sc_break[z])->a = (proven_i64)c->code.len;
        ir_emit(c, IRW_LOAD, (proven_i64)((term == BTERM_REDUCE || term == BTERM_ANY || term == BTERM_ALL) ? acc : j));
        if (!as_value) ir_emit(c, IRW_DROP, 0);
        // ★ D6 ⓑ op 의 순차 몸에서도 `any`/`all` 트랩 검사 등록 (parallel 로 불릴 수 있다)
        for (proven_size_t q = 0; q < c->out->ndefs; q++) {
            if (proven_u8str_view_eq(c->out->defs[q].name, c->def_name) && c->out->defs[q].par_bulk &&
                (term == BTERM_ANY || term == BTERM_ALL) && c->out->nbulks < IR_MAXBULKS) {
                low_ir_bulk_t *bk = &c->out->bulks[c->out->nbulks++];
                memset(bk, 0, sizeof *bk);
                bk->def_idx = q; bk->term_kind = (proven_u8)term; bk->check_no_trap = true;
                bk->n_stage_ops = n_stage_ops;
                for (proven_u8 s = 0; s < n_stage_ops; s++) bk->stage_ops[s] = stage_ops[s];
                bk->line = f->line;
                break;
            }
        }
        return;
    }

    // ── 병렬 `parallel bulk`: 합성 청크 워커 `<caller>::__bulk_<k>` 생성 ──
    if (c->out->ndefs >= IR_MAXOPS || c->out->nbulks >= IR_MAXBULKS) {
        ir_fail(c, "E-IR-LIMIT", "too many bulk regions or ops in this unit", f->line); return;
    }
    proven_size_t bid = c->out->nbulks++;
    proven_size_t widx = c->out->ndefs++;
    low_ir_def_t *w = &c->out->defs[widx];
    memset(w, 0, sizeof *w);
    w->bulk_id = (proven_i32)bid;
    w->is_calc = true;
    w->lowered = true;
    w->isr_vector = -1; w->isr_priority = -1;
    w->owner_mod = c->def_owner;
    {
        char nbuf[160];
        proven_size_t dn = c->def_name.size > 120 ? 120 : c->def_name.size;
        memcpy(nbuf, c->def_name.ptr, dn);
        int nn = snprintf(nbuf + dn, sizeof nbuf - dn, "::__bulk_%zu", (size_t)bid);
        proven_size_t tot = dn + (nn > 0 ? (proven_size_t)nn : 0);
        proven_u8 *cp = (proven_u8 *)c->work.alloc_fn(c->work.ctx, tot + 1, 1).value.ptr;
        if (cp) { memcpy(cp, nbuf, tot); cp[tot] = 0; w->name = (proven_u8str_view_t){ cp, tot }; }
    }

    low_ir_bulk_t *bk = &c->out->bulks[bid];
    memset(bk, 0, sizeof *bk);
    bk->def_idx = widx;
    bk->term_kind = (proven_u8)term;
    bk->red_op = (term == BTERM_ANY) ? 10 : (term == BTERM_ALL) ? 11 : red_op;
    bk->min_chunk = (proven_u64)(min_chunk > 0 ? min_chunk : 0);
    bk->has_zip = has_zip;
    bk->has_dst = (term == BTERM_COLLECT_INTO || term == BTERM_COMPACT_INTO);
    bk->check_no_trap = (term == BTERM_ANY || term == BTERM_ALL);
    bk->n_stage_ops = n_stage_ops;
    for (proven_u8 s = 0; s < n_stage_ops; s++) bk->stage_ops[s] = stage_ops[s];
    bk->line = f->line;

    ir_ctx_t wc = {
        .work = c->work, .out = c->out, .pr = c->pr,
        .allow_glued_field = c->allow_glued_field,
        .def_name = w->name, .def_owner = c->def_owner,
    };
    wc.nty_alias = c->nty_alias; wc.ty_alias = c->ty_alias; wc.ty_alias_ty = c->ty_alias_ty;   // ★ W-20261209-2214 — 모듈 표는 힙 배열이다: 읽기만 하므로 함께 본다
    wc.code = PROVEN_ARRAY_INIT(c->work, low_ir_ins_t, 64).value;

    // 1. Slice params in worker: src (0), [dst], [zip]
    proven_u8 wp = 0;
    bk->src_param = wp;
    ir_bulk_set_slice_param(&wc, w, wp++, src_elem, src_selem, term == BTERM_COLLECT_INPLACE);
    if (bk->has_dst) {
        bk->dst_param = wp;
        ir_bulk_set_slice_param(&wc, w, wp++, dst_elem, dst_selem, true);
    }
    if (has_zip) {
        bk->zip_param = wp;
        ir_bulk_set_slice_param(&wc, w, wp++, zip_elem, zip_selem, false);
    }

    // 2. Scalar/struct `with` context params (captured in caller `ctx`)
    proven_size_t caller_args[IR_MAXLOCALS]; proven_size_t ncaller_args = 0;
    caller_args[ncaller_args++] = sv;
    if (bk->has_dst) caller_args[ncaller_args++] = ou;
    if (has_zip) caller_args[ncaller_args++] = zip_slot;

    for (proven_size_t z = 0; z < nst; z++) {
        if (!st[z].hasctx) continue;
        if (wp >= LOW_MAX_PARAMS) { ir_fail(c, "E-IR-UNSUP", "parallel bulk: too many parameters", f->line); return; }
        const low_ir_def_t *od = &c->out->defs[st[z].op];
        proven_u8 cp_idx = od->nparams ? (proven_u8)(od->nparams - 1) : 0;
        if ((od->param_flt >> cp_idx) & 1u) { w->param_flt |= (1u << wp); wc.locals[wp].ty = (ityp_t){ .known = true, .bits = 64, .flt = true }; }
        if ((od->param_f32 >> cp_idx) & 1u) { w->param_f32 |= (1u << wp); wc.locals[wp].ty = (ityp_t){ .known = true, .bits = 32, .flt = true }; }
        if ((od->param_u64 >> cp_idx) & 1u) { w->param_u64 |= (1u << wp); wc.locals[wp].ty = (ityp_t){ .known = true, .bits = 64, .sign = false }; }
        if ((od->param_struct >> cp_idx) & 1u) {
            w->param_struct |= (1u << wp); w->param_sidx[wp] = od->param_sidx[cp_idx];
            wc.locals[wp].cname = wc.locals[wp].tyname = c->out->structs[od->param_sidx[cp_idx]].name;
        }
        st[z].ctx_param = wp++;
        caller_args[ncaller_args++] = st[z].ctx;
    }
    if (term_hasctx) {
        if (wp >= LOW_MAX_PARAMS) { ir_fail(c, "E-IR-UNSUP", "parallel bulk: too many parameters", f->line); return; }
        const low_ir_def_t *od = &c->out->defs[term_op];
        proven_u8 cp_idx = od->nparams ? (proven_u8)(od->nparams - 1) : 0;
        if ((od->param_flt >> cp_idx) & 1u) { w->param_flt |= (1u << wp); wc.locals[wp].ty = (ityp_t){ .known = true, .bits = 64, .flt = true }; }
        if ((od->param_f32 >> cp_idx) & 1u) { w->param_f32 |= (1u << wp); wc.locals[wp].ty = (ityp_t){ .known = true, .bits = 32, .flt = true }; }
        if ((od->param_u64 >> cp_idx) & 1u) { w->param_u64 |= (1u << wp); wc.locals[wp].ty = (ityp_t){ .known = true, .bits = 64, .sign = false }; }
        if ((od->param_struct >> cp_idx) & 1u) {
            w->param_struct |= (1u << wp); w->param_sidx[wp] = od->param_sidx[cp_idx];
            wc.locals[wp].cname = wc.locals[wp].tyname = c->out->structs[od->param_sidx[cp_idx]].name;
        }
        term_ctx_param = wp++;
        caller_args[ncaller_args++] = term_ctx;
    }

    // 3. `enumerate`/`zip` global base offsets (if any)
    for (proven_size_t z = 0; z < nst; z++) {
        if (st[z].kind != BST_ENUM && st[z].kind != BST_ZIP) continue;
        if (wp >= LOW_MAX_PARAMS) { ir_fail(c, "E-IR-UNSUP", "parallel bulk: too many parameters", f->line); return; }
        w->param_u64 |= (1u << wp);
        wc.locals[wp].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
        st[z].off_param = wp++;
        caller_args[ncaller_args++] = st[z].off_slot;
    }

    // 4. `reduce` init param (always scalar integer matching accumulator)
    proven_u8 init_param = 0;
    if (term == BTERM_REDUCE) {
        if (wp >= LOW_MAX_PARAMS) { ir_fail(c, "E-IR-UNSUP", "parallel bulk: too many parameters", f->line); return; }
        init_param = wp++;
        wc.locals[init_param].ty = cur_elem;
        if (cur_elem.known && !cur_elem.flt && !cur_elem.sign && cur_elem.bits == 64) w->param_u64 |= (1u << init_param);
        caller_args[ncaller_args++] = acc;
    }

    // 5. Fixed tail 4 u64 scalars: lo, hi, pass_mode, write_off
    if (wp + 4 > LOW_MAX_PARAMS) { ir_fail(c, "E-IR-UNSUP", "parallel bulk: too many parameters", f->line); return; }
    bk->lo_param = wp++; bk->hi_param = wp++; bk->mode_param = wp++; bk->off_param = wp++;
    w->param_u64 |= (1u << bk->lo_param) | (1u << bk->hi_param) | (1u << bk->mode_param) | (1u << bk->off_param);
    wc.locals[bk->lo_param].ty = wc.locals[bk->hi_param].ty = wc.locals[bk->mode_param].ty = wc.locals[bk->off_param].ty =
        (ityp_t){ .known = true, .bits = 64, .sign = false };
    w->nparams = wp;
    wc.nlocals = wp;

    // Emit VARRAY prologue for non-u8 slice params in worker
    ir_bulk_emit_varray(&wc, bk->src_param, src_elem, src_selem);
    if (bk->has_dst) ir_bulk_emit_varray(&wc, bk->dst_param, dst_elem, dst_selem);
    if (has_zip) ir_bulk_emit_varray(&wc, bk->zip_param, zip_elem, zip_selem);

    proven_size_t wi = wc.nlocals++, wcnt = wc.nlocals++, wx = wc.nlocals++;
    wc.locals[wi].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
    wc.locals[wx].ty = cur_elem;
    wc.locals[wcnt].ty = (term == BTERM_REDUCE) ? cur_elem : (ityp_t){ .known = true, .bits = 64, .sign = false };
    if (term == BTERM_REDUCE) {
        ir_emit(&wc, IRW_LOAD, (proven_i64)init_param); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    } else if (term == BTERM_ALL) {
        ir_emit(&wc, IRW_CONST, 1); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    } else {
        ir_emit(&wc, IRW_CONST, 0); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    }
    ir_emit(&wc, IRW_LOAD, (proven_i64)bk->lo_param); ir_emit(&wc, IRW_STORE, (proven_i64)wi);
    proven_size_t wcond = wc.code.len;
    ir_emit(&wc, IRW_LOAD, (proven_i64)wi); ir_emit(&wc, IRW_LOAD, (proven_i64)bk->hi_param); ir_emit(&wc, IRW_LT, PU64);
    proven_size_t wbrz = ir_emit(&wc, IRW_BRZ, 0);

    proven_size_t wskips[8], nwskip = 0, wbrk[2], nwbrk = 0;
    ir_emit(&wc, IRW_LOAD, (proven_i64)bk->src_param); ir_emit(&wc, IRW_LOAD, (proven_i64)wi); ir_emit(&wc, IRW_INDEX, 0);
    ir_emit(&wc, IRW_STORE, (proven_i64)wx);
    for (proven_size_t z = 0; z < nst; z++) {
        if (st[z].kind == BST_SKIP || st[z].kind == BST_TAKE) continue;
        if (st[z].kind == BST_FILTER) {
            ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
            if (st[z].hasctx) ir_emit(&wc, IRW_LOAD, (proven_i64)st[z].ctx_param);
            ir_emit(&wc, IRW_CALL, (proven_i64)st[z].op);
            wskips[nwskip++] = ir_emit(&wc, IRW_BRZ, 0);
        } else if (st[z].kind == BST_ENUM) {
            ir_emit(&wc, IRW_LOAD, (proven_i64)wi); ir_emit(&wc, IRW_LOAD, (proven_i64)st[z].off_param); ir_emit(&wc, IRW_SUB, PU64);
            ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
            if (st[z].hasctx) ir_emit(&wc, IRW_LOAD, (proven_i64)st[z].ctx_param);
            ir_emit(&wc, IRW_CALL, (proven_i64)st[z].op); ir_emit(&wc, IRW_STORE, (proven_i64)wx);
        } else if (st[z].kind == BST_ZIP) {
            ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
            ir_emit(&wc, IRW_LOAD, (proven_i64)bk->zip_param);
            ir_emit(&wc, IRW_LOAD, (proven_i64)wi); ir_emit(&wc, IRW_LOAD, (proven_i64)st[z].off_param); ir_emit(&wc, IRW_SUB, PU64);
            ir_emit(&wc, IRW_INDEX, 0);
            if (st[z].hasctx) ir_emit(&wc, IRW_LOAD, (proven_i64)st[z].ctx_param);
            ir_emit(&wc, IRW_CALL, (proven_i64)st[z].op); ir_emit(&wc, IRW_STORE, (proven_i64)wx);
        } else if (st[z].kind == BST_MAP) {
            ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
            if (st[z].hasctx) ir_emit(&wc, IRW_LOAD, (proven_i64)st[z].ctx_param);
            ir_emit(&wc, IRW_CALL, (proven_i64)st[z].op); ir_emit(&wc, IRW_STORE, (proven_i64)wx);
        }
    }

    if (term == BTERM_COLLECT_INTO) {
        // pass_mode == 0 -> sequential/VM sink guard + dst[wcnt++]; else dst[write_off + (wi - lo)]
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->mode_param);
        proven_size_t par_br = ir_emit(&wc, IRW_BRZ, 0);
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->dst_param);
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->off_param);
        ir_emit(&wc, IRW_LOAD, (proven_i64)wi); ir_emit(&wc, IRW_LOAD, (proven_i64)bk->lo_param); ir_emit(&wc, IRW_SUB, PU64);
        ir_emit(&wc, IRW_ADD, PU64);
        ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
        ir_emit(&wc, IRW_ISTORE, 0);
        proven_size_t join_br = ir_emit(&wc, IRW_BR, 0);
        ir_at(&wc, par_br)->a = (proven_i64)wc.code.len;
        ir_emit_sinkfull_guard(&wc, bk->dst_param, wcnt);
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->dst_param); ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt);
        ir_emit(&wc, IRW_LOAD, (proven_i64)wx); ir_emit(&wc, IRW_ISTORE, 0);
        ir_at(&wc, join_br)->a = (proven_i64)wc.code.len;
        ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt); ir_emit(&wc, IRW_CONST, 1); ir_emit(&wc, IRW_ADD, PU64); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    } else if (term == BTERM_COMPACT_INTO) {
        // pass_mode == 1 -> count only; pass_mode == 2 -> write at write_off + wcnt; pass_mode == 0 -> sequential guard + write
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->mode_param); ir_emit(&wc, IRW_CONST, 1); ir_emit(&wc, IRW_EQ, 0);
        proven_size_t p2chk = ir_emit(&wc, IRW_BRZ, 0);
        proven_size_t inc1 = ir_emit(&wc, IRW_BR, 0);
        ir_at(&wc, p2chk)->a = (proven_i64)wc.code.len;
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->mode_param); ir_emit(&wc, IRW_CONST, 2); ir_emit(&wc, IRW_EQ, 0);
        proven_size_t p0chk = ir_emit(&wc, IRW_BRZ, 0);
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->dst_param);
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->off_param); ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt); ir_emit(&wc, IRW_ADD, PU64);
        ir_emit(&wc, IRW_LOAD, (proven_i64)wx); ir_emit(&wc, IRW_ISTORE, 0);
        proven_size_t inc2 = ir_emit(&wc, IRW_BR, 0);
        ir_at(&wc, p0chk)->a = (proven_i64)wc.code.len;
        ir_emit_sinkfull_guard(&wc, bk->dst_param, wcnt);
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->dst_param); ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt);
        ir_emit(&wc, IRW_LOAD, (proven_i64)wx); ir_emit(&wc, IRW_ISTORE, 0);
        ir_at(&wc, inc1)->a = (proven_i64)wc.code.len;
        ir_at(&wc, inc2)->a = (proven_i64)wc.code.len;
        ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt); ir_emit(&wc, IRW_CONST, 1); ir_emit(&wc, IRW_ADD, PU64); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    } else if (term == BTERM_COLLECT_INPLACE) {
        ir_emit(&wc, IRW_LOAD, (proven_i64)bk->src_param); ir_emit(&wc, IRW_LOAD, (proven_i64)wi); ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
        ir_emit(&wc, IRW_ISTORE, 0);
        ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt); ir_emit(&wc, IRW_CONST, 1); ir_emit(&wc, IRW_ADD, PU64); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    } else if (term == BTERM_COUNT) {
        ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt); ir_emit(&wc, IRW_CONST, 1); ir_emit(&wc, IRW_ADD, PU64); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    } else if (term == BTERM_ANY || term == BTERM_ALL) {
        ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
        if (term_hasctx) ir_emit(&wc, IRW_LOAD, (proven_i64)term_ctx_param);
        ir_emit(&wc, IRW_CALL, (proven_i64)term_op);
        if (term == BTERM_ALL) ir_emit(&wc, IRW_NOT, 0);
        proven_size_t cont = ir_emit(&wc, IRW_BRZ, 0);
        ir_emit(&wc, IRW_CONST, term == BTERM_ANY ? 1 : 0); ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
        wbrk[nwbrk++] = ir_emit(&wc, IRW_BR, 0);
        ir_at(&wc, cont)->a = (proven_i64)wc.code.len;
    } else {
        ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt); ir_emit(&wc, IRW_LOAD, (proven_i64)wx);
        ir_bulk_emit_red_ins(&wc, red_op, cur_elem);
        ir_emit(&wc, IRW_STORE, (proven_i64)wcnt);
    }

    for (proven_size_t z = 0; z < nwskip; z++) ir_at(&wc, wskips[z])->a = (proven_i64)wc.code.len;
    ir_emit(&wc, IRW_LOAD, (proven_i64)wi); ir_emit(&wc, IRW_CONST, 1); ir_emit(&wc, IRW_ADD, PU64); ir_emit(&wc, IRW_STORE, (proven_i64)wi);
    ir_emit(&wc, IRW_BR, (proven_i64)wcond);
    ir_at(&wc, wbrz)->a = (proven_i64)wc.code.len;
    for (proven_size_t z = 0; z < nwbrk; z++) ir_at(&wc, wbrk[z])->a = (proven_i64)wc.code.len;
    ir_emit(&wc, IRW_LOAD, (proven_i64)wcnt);
    ir_emit(&wc, IRW_RET, 0);

    w->code = (low_ir_ins_t *)(void *)wc.code.data;
    w->ncode = wc.code.len;
    w->nlocals = wc.nlocals;
    for (proven_size_t q = 0; q < wc.nlocals && q < sizeof w->loc_meta / sizeof w->loc_meta[0]; q++) {
        const ityp_t t = wc.locals[q].ty;
        w->loc_meta[q] = (t.known && !t.flt && (t.bits == 8 || t.bits == 16 || t.bits == 32))
                       ? (proven_u16)(IR_TY_KNOWN | (t.sign ? IR_TY_SIGNED : 0) | t.bits) : 0;
    }
    if (term == BTERM_ANY || term == BTERM_ALL) w->out_tyname = proven_u8str_view_from_cstr("bool");
    else if (term == BTERM_REDUCE) w->out_tyname = ir_bulk_tyname(cur_elem);
    else w->out_tyname = proven_u8str_view_from_cstr("u64");
    bk->out_esz = (proven_u8)(cur_elem.known ? low_int_bytes(cur_elem.bits) : 8);
    bk->out_flt = cur_elem.known && cur_elem.flt;
    bk->out_sign = cur_elem.known && cur_elem.sign;
    if (wc.failed) { c->failed = true; return; }
    {
        static const low_cst_t dummy_f = { .kind = LOW_CST_FORM };
        ir_interval(&wc, &dummy_f, w, &c->out->checks_proven, &c->out->checks_total);
    }

    // Call synthetic worker from caller
    for (proven_size_t q = 0; q < ncaller_args; q++) ir_emit(c, IRW_LOAD, (proven_i64)caller_args[q]);
    ir_emit(c, IRW_LOAD, (proven_i64)lo_v);
    ir_emit(c, IRW_LOAD, (proven_i64)hi_v);
    ir_emit(c, IRW_CONST, 0);   // pass_mode = 0 (VM & seq fallback)
    ir_emit(c, IRW_CONST, 0);   // write_off = 0
    ir_emit(c, IRW_CALL, (proven_i64)widx);
    if (!as_value) ir_emit(c, IRW_DROP, 0);
}

// ★★★ RFC-0171 — `parallel do` 의 갈래 하나를 내린 뒤 그 꼴을 본다. v1 이 나란히 돌리는 갈래는 **읽기만 하는 부름 하나를 `let` 에 묶는 것**이다:
//   `<지역 읽기 · 상수>* CALL <op> STORE <칸>`. 그 꼴이면 갈래가 쓰는 곳은 제 `let` 칸 하나뿐이고(인자는 값으로 건너간다 — 받는 op 이
//   쓰는 곳은 무트랩 판정이 따로 막는다: 칸에 쓰는 명령은 무트랩 목록에 없다), 갈래끼리 겹치는 길은 «뒤 갈래가 앞 갈래의 `let` 을 읽는다» 하나다.
//   그 밖의 꼴은 겹치지 않음을 보일 수 없으므로(«모름») 거절한다 — E-PARDO-CONFLICT (171-Q1 ⓑ). 뒤에 넓혀도 받아들이던 코드는 그대로다.
static void ir_pardo_branch(ir_ctx_t *c, const low_cst_t *f, proven_size_t at, bool open, bool close) {
    const proven_size_t n = c->code.len;
    const low_ir_ins_t *in = (const low_ir_ins_t *)c->code.data;
    bool ok = n >= at + 2 && in[n - 2].w == IRW_CALL && !(in[n - 2].a & IR_CALL_TRY) && in[n - 1].w == IRW_STORE;
    for (proven_size_t k = at; ok && k + 2 < n; k++) {
        if (in[k].w == IRW_CONST || in[k].w == IRW_FCONST) continue;
        if (in[k].w != IRW_LOAD) { ok = false; break; }
        for (proven_size_t q = 0; q < c->npd_slot; q++)
            if (c->pd_slot[q] == in[k].a) {
                ir_diag(c, "E-PARDO-CONFLICT",
                        "this `parallel do` branch reads a name that an earlier branch binds — the two would have to run one "
                        "after the other, and every branch of `parallel do` runs at the same time. Move the read after `end` (RFC-0171)",
                        f->line);
                return;
            }
    }
    if (!ok) {
        ir_diag(c, "E-PARDO-CONFLICT",
                "the compiler cannot show that this `parallel do` branch stays out of its siblings' way, so it does not run it "
                "beside them. A branch is `let <name> <type> <op> <names or literals> .` — one call whose arguments are names "
                "or literals, bound whole to the `let` (RFC-0171)", f->line);
        return;
    }
    for (proven_size_t q = 0; q < c->npd_slot; q++)
        if (c->pd_slot[q] == in[n - 1].a) {
            ir_diag(c, "E-PARDO-CONFLICT", "two `parallel do` branches bind the same place (RFC-0171)", f->line);
            return;
        }
    if (c->npd_slot < 64) c->pd_slot[c->npd_slot++] = in[n - 1].a;
    low_ir_ins_t *call = ir_at(c, n - 2);
    call->a = (proven_i64)(((proven_u64)call->a & 0xffffffffull) | IR_CALL_PD | (open ? IR_CALL_PDOPEN : 0) | (close ? IR_CALL_PDCLOSE : 0) |
                           ((proven_u64)(f->line & 0xffffff) << 32));
}

static void ir_stmt(ir_ctx_t *c, const low_cst_t *f) {
    // ★ 문장 하나가 곧 form 하나다 — **여기가 수리 id 를 고르는 문맥**이다(2026-08-26).
    //   `ir_node` 의 FORM 분기만으로는 부족했다: 블록 문장은 `ir_block` → `ir_stmt` 로 와서
    //   그 분기를 안 지나므로 `cur_form` 이 바깥 `fn` 폼에 머물렀고, 그러면 줄 나눔을 못 본다.
    //   (실측으로 드러났다 — 기대 `R-JOIN-LINE` 인데 `R-FEWER-PARAMS` 가 나왔다.)
    const low_cst_t *prev_form = c->cur_form;
    c->cur_form = f;
    bool pd_o = false, pd_c = false;
    const bool pd = f && f->kind == LOW_CST_FORM && f->nkids && is_atom(f->kids[0]) && low_pardo_mark(&f->kids[0]->tok, &pd_o, &pd_c);
    const proven_size_t pd_at = c->code.len;
    if (pd && pd_o) c->npd_slot = 0;
    ir_stmt_inner(c, f);
    if (pd && !c->failed) ir_pardo_branch(c, f, pd_at, pd_o, pd_c);
    c->cur_form = prev_form;
}

// ★ RFC-0150 §6.0.6 — 이 이름의 actor 가 이 이름의 proc 을 갖는가(`drop n. use al.` 이 돌려줄 수 있는 얼로케이터인가). 모듈 접두는 벗긴다.
static bool ir_actor_has_proc(ir_ctx_t *c, proven_u8str_view_t ty, const char *op) {
    if (!c->pr || !ty.size) return false;
    for (proven_size_t z = ty.size; z-- > 0; ) if (ty.ptr[z] == '.') { ty.ptr += z + 1; ty.size -= z + 1; break; }
    for (proven_size_t i = 0; i < c->pr->nforms; i++) {
        const low_cst_t *f = c->pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_ACTOR) continue;
        if (!is_atom(f->kids[1]) || !proven_u8str_view_eq(ir_strip_mod(c, f->kids[1]->tok.lex), ty)) continue;
        const low_cst_t *blk = f->kids[f->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *d = blk->kids[j];
            if (d->kind == LOW_CST_FORM && d->nkids >= 2 && is_atom(d->kids[0]) && d->kids[0]->tok.kw == LOW_KW_PROC &&
                is_atom(d->kids[1]) && veq(d->kids[1]->tok.lex, op)) return true;
        }
    }
    return false;
}
static void ir_stmt_inner(ir_ctx_t *c, const low_cst_t *f) {
    if (c->failed || f->kind != LOW_CST_FORM || f->nkids == 0 || !is_atom(f->kids[0])) {
        if (!c->failed && f->kind == LOW_CST_FORM) { ir_run(c, f->kids, 0, f->nkids); ir_emit(c, IRW_DROP, 0); }
        return;
    }
    low_kw_t kw = f->kids[0]->tok.kw;
    // ★★★ **`task_group do … end`** (RFC-0009 D3-b — 구조적 동시성) — 문맥 문장 헤드(렉서 키워드 아님).
    //   본문 안의 `spawn <op> [args]` 는 **태스크**를 큐잉하고(SC1: 그룹 안에서만), 그룹 **end** 는
    //   전원을 quiescence 까지 **join** 한다(SC2 — 어떤 태스크도 그룹보다 오래 살지 못한다). 태스크
    //   실행 순서는 결정적 스케줄러가 정하고, interleaving 오라클이 그 순서 불변을 검사한다.
    //   ★ 아직 없는 것(정직히): `await`(결과 수확) · `cancel_on_error`(취소 전파) · `detach` · child_of region.
    if (kw == LOW_KW_NONE && veq(f->kids[0]->tok.lex, "pipe")) { ir_pipe(c, f, 1, false); return; }
    if (kw == LOW_KW_NONE && veq(f->kids[0]->tok.lex, "bulk")) { ir_bulk(c, f, false, false); return; }
    if (kw == LOW_KW_NONE && f->nkids >= 3 && veq(f->kids[0]->tok.lex, "parallel") &&
        is_atom(f->kids[1]) && veq(f->kids[1]->tok.lex, "bulk")) { ir_bulk(c, f, true, false); return; }
    // ★★★ **어휘 `region` 블록** — `region <이름> <종류> do … end` (SPEC-004 §4.5 도입형태 ①).
    //   명세가 의미를 이미 못 박아 뒀다: **수명 = 스코프**, MVP region 은 **범위 기반 일괄 free**
    //   (객체별 free 없음), arena 는 **bump**. ⇒ 하강은 두 줄이다: 진입에서 범프 커서의 **표식**을
    //   지역에 담고, 블록이 끝나면 그 표식으로 **되돌린다**.
    //   ★ 그래서 `free` 라는 낱말이 필요 없다 — 스코프가 곧 해제 시점이고, 그것이 명세의 선택이다.
    //   ★★ 안전은 정적으로 지킨다(low_check 의 E-REGION-ESCAPE): 이 블록에서 할당한 슬라이스가
    //     밖으로 새면 거절한다. 되돌리기가 곧 use-after-free 이기 때문이다.
    // ★★★ **`borrow <이름> be <식> do … end`** — 빌린 것의 수명을 **스코프로 못 박는다**.
    //   ☞ 왜 필요한가: `lib/pool.low` 의 세대 검사는 **문에서 한 번** 돈다. 그 문을 지나면
    //     평범한 슬라이스가 나오는데(그래서 op 이 이중화되지 않는다), 그 슬라이스를 **든 채**
    //     블록을 해제하면 아무도 안 잡는다 — **조용한 데이터 오염**이고, 이 프로젝트가
    //     반복해서 *"거절보다 나쁘다"* 고 적어 온 그것이다.
    //   ⇒ 빌림을 어휘적으로 가둔다. 검사는 low_check 가 한다(E-BORROW-ESCAPE · E-BORROW-EXCL).
    //   ★ 언어는 `pool` 을 모른다 — 규칙이 **일반적**이다: 빌려준 자에게 말을 걸지 마라.
    if (kw == LOW_KW_NONE && veq(f->kids[0]->tok.lex, "borrow")) {
        const low_cst_t *blk = NULL;
        proven_size_t bi = form_block_index(f);
        if (bi < f->nkids) blk = f->kids[bi];
        else if (f->nkids >= 3) {
            const low_cst_t *last = f->kids[f->nkids - 1];
            if (last && last->kind == LOW_CST_FORM && last->nkids &&
                last->kids[last->nkids - 1]->kind == LOW_CST_BLOCK)
                blk = last->kids[last->nkids - 1];
        }
        // `borrow <이름> be <식…> do … end` — `be` 뒤부터 블록 앞까지가 식이다.
        proven_size_t be = 0;
        for (proven_size_t i = 1; i < f->nkids; i++)
            if (is_atom(f->kids[i]) && f->kids[i]->tok.kw == LOW_KW_BE) { be = i; break; }
        if (!blk || !be || be < 2 || !is_atom(f->kids[1])) {
            ir_fail(c, "E-IR-UNSUP",
                    "`borrow` needs a name, a value and a block: "
                    "`borrow <name> <expr> do … end`. The borrow lives for the block and not "
                    "one statement longer — that is the whole point", f->line);
            return;
        }
        // ★★★ **값이 괄호 없는 이름이면 파서가 블록을 그 이름에 붙여 버린다** (2026-07-20).
        //   `borrow v be s do … end` 는 `[borrow][v][be][FORM(s, BLOCK)]` 으로 파싱된다 —
        //   `make pairr do…end` 와 **같은 모양**(§2.3 R2)이다. 전엔 `f->kids` 를 그대로 먹어
        //   **블록까지 값의 일부로** 평가했고, `v` 에는 슬라이스가 아닌 것이 들어갔다.
        //   ⇒ 증상은 블록 **안에서** 났다: `index v 0` 이 E-VM-TYPE. 원인과 멀찍이 떨어진 자리다.
        //   ★ 기존 픽스처가 전부 `borrow b be (subslice s 0 2)` 처럼 **괄호 식**이라 안 보였다 —
        //     괄호가 있으면 블록이 직접 자식이 된다(교훈 6: 픽스처의 모양이 감사의 시야다).
        //   ⇒ 머리 붙은 폼이면 **그 폼의 머리 낱말들**을 값으로 이어 붙인다.
        low_cst_t *vk[64]; proven_size_t nvk = 0;
        if (bi < f->nkids) {
            for (proven_size_t i = be + 1; i < bi && nvk < 64; i++) vk[nvk++] = f->kids[i];
        } else {
            for (proven_size_t i = be + 1; i + 1 < f->nkids && nvk < 64; i++) vk[nvk++] = f->kids[i];
            const low_cst_t *lf = f->kids[f->nkids - 1];
            for (proven_size_t j = 0; j + 1 < lf->nkids && nvk < 64; j++) vk[nvk++] = lf->kids[j];
        }
        if (!nvk) {
            ir_fail(c, "E-IR-UNSUP", "`borrow` needs a value after its name: `borrow <name> <expr> do … end`", f->line);
            return;
        }
        proven_size_t pos = 0;
        ir_value(c, vk, &pos, nvk);            // ★ 값 **하나** — ir_run 은 구간을 다 먹어 arity 가 어긋난다
        proven_size_t slot = ir_local_declare(c, f->kids[1]->tok.lex, f->line);
        ir_emit(c, IRW_STORE, (proven_i64)slot);
        for (proven_size_t i = 0; i < blk->nkids && !c->failed; i++) ir_stmt(c, blk->kids[i]);
        return;
    }
    if (kw == LOW_KW_NONE && veq(f->kids[0]->tok.lex, "region")) {
        // ★ 블록은 **직접 자식**일 수도, `<종류> do … end` 처럼 **머리 붙은 폼 안**에 있을 수도
        //   있다(파서가 `make pairr do…end` 를 묶는 것과 같은 모양 — §2.3 R2).
        const low_cst_t *blk = NULL;
        proven_size_t bi = form_block_index(f);
        if (bi < f->nkids) blk = f->kids[bi];
        else if (f->nkids >= 3) {
            const low_cst_t *last = f->kids[f->nkids - 1];
            if (last && last->kind == LOW_CST_FORM && last->nkids &&
                last->kids[last->nkids - 1]->kind == LOW_CST_BLOCK)
                blk = last->kids[last->nkids - 1];
        }
        if (!blk || f->nkids < 3 || !is_atom(f->kids[1])) {
            ir_fail(c, "E-IR-UNSUP",
                    "`region` needs a name, a kind and a block: `region <name> <kind> do … end`. "
                    "The lifetime IS the scope (SPEC-004 §4.5) — that is why there is no `free`",
                    f->line);
            return;
        }
        // ★★★★★ **종류는 닫힌 어휘 여덟이다** (2026-08-31, WO-0176 · 원장 N-03).
        //   전에는 이 자리를 **읽지도 않았다** — `region r banana do` 가 그대로 통과했다(실측).
        //   정본 SPEC-004 §291 은 여덟을 적어 두었고 표준 명세는 *"이 판의 처리기는 구별하지
        //   아니한다"* 고 정직하게 적었는데, 그 「구별하지 않음」이 **아무 낱말이나 받는 것**까지
        //   뜻하지는 않는다. 소유자가 규범 어휘로 굳히기로 정했다.
        //   ☞ *어휘를 닫는 것과 동작을 가르는 것은 다른 일이다.* 여기서 닫는 것은 **어휘**다 —
        //     여덟은 다 받고, 그 밖은 거절한다. 동작의 구별은 아직 없으며 그 사실은 명세가 적는다.
        // ★ 종류가 **어디 있는지**는 파스 모양에 달렸다: `region r arena do … end` 는
        //   `[region, r, FORM(arena, BLOCK)]` 로 접힌다(블록이 앞 낱말에 붙는다).
        //   그래서 `kids[2]` 가 아톰이면 그것이고, 아니면 **마지막 폼의 첫 아톰**이다.
        //   ☞ *트리의 모양을 추측하지 말고 두 모양을 다 다룬다 — 한 모양만 보면 조용히 안 본다.*
        const low_cst_t *kindn = NULL;
        if (f->nkids >= 3 && is_atom(f->kids[2])) kindn = f->kids[2];
        else if (f->nkids >= 3) {
            const low_cst_t *lf = f->kids[f->nkids - 1];
            if (lf && lf->kind == LOW_CST_FORM && lf->nkids && is_atom(lf->kids[0]))
                kindn = lf->kids[0];
        }
        if (kindn) {
            static const char *RKIND[] = { "stack", "frame", "arena", "static",
                                           "heap", "mmap", "disk", "device" };
            proven_u8str_view_t kv = kindn->tok.lex;
            bool okk = false;
            for (size_t ki = 0; ki < sizeof RKIND / sizeof *RKIND; ki++)
                if (veq(kv, RKIND[ki])) { okk = true; break; }
            if (!okk) {
                ir_fail(c, "E-REGION-KIND",
                        "a region's KIND is a closed vocabulary of eight: stack · frame · arena · "
                        "static · heap · mmap · disk · device (SPEC-004 §4.5). The name you chose is "
                        "not one of them. A kind says WHERE the storage comes from, and a reader must "
                        "be able to tell that from the word alone — if any word were allowed, the word "
                        "would carry no information",
                        f->line);
                return;
            }
        }
        // ★★★★ **뿌리는 종류가 정한다** (RFC-0112 D3(4) · WO-0211): `heap` 은 자라는 뿌리(1),
        //   그 밖의 일곱은 고정 창(0). 두 뿌리는 **따로** 표식하고 되감는다 — 그래서 안쪽 힙 영역을
        //   되감아도 바깥 고정 창의 값이 산다(D3(6)).
        proven_u8 root = (kindn && veq(kindn->tok.lex, "heap")) ? 1 : 0;
        // 표식을 지역 슬롯에 담아 둔다(블록 안의 이름과 충돌하지 않게 내부 이름을 쓴다).
        // ★★★ **깊이마다 다른 슬롯** (WO-0211 에서 찾음). 전엔 이름 하나(`  region.mark`)를 모든 깊이가
        //   나눠 써서 — `ir_local_declare` 는 같은 이름이면 **같은 슬롯**을 준다 — 안쪽 블록의 표식이
        //   바깥 것을 덮었다. 바깥 `end` 는 **안쪽 표식까지만** 되감았다(바이트가 조용히 샌다).
        static const char *MK[IR_MAXREGION] = { "  region.mark0", "  region.mark1", "  region.mark2",
            "  region.mark3", "  region.mark4", "  region.mark5", "  region.mark6", "  region.mark7" };
        if (g_nrg >= IR_MAXREGION) {
            ir_fail(c, "E-IR-LIMIT",
                    "regions nest at most 8 deep in this version — the lowering keeps one mark per depth. "
                    "This is a compiler limit, not a rule of the language: split the op", f->line);
            return;
        }
        proven_u8str_view_t mk = proven_u8str_view_from_cstr(MK[g_nrg]);
        proven_size_t slot = ir_local_declare(c, mk, f->line);
        ir_emit(c, IRW_RMARK, (proven_i64)root);
        ir_emit(c, IRW_STORE, (proven_i64)slot);
        g_rgroot[g_nrg] = root;
        g_rgslot[g_nrg] = slot;
        g_rgnames[g_nrg++] = f->kids[1]->tok.lex;
        // ★★★ RFC-0112 D5(5) (WO-0212) — 블록의 몸은 **블록**으로 낮춘다. 전엔 문장 하나씩(`ir_stmt`)
        //   돌려서 `guard`·`match`·`asm` 처럼 형제를 함께 보는 문장이 영역 안에서만 «S5 코어 밖» 이었다(F9).
        ir_block(c, blk);
        if (g_nrg) g_nrg--;                        // 블록을 나가면 그 이름은 더 못 쓴다
        ir_emit(c, IRW_LOAD, (proven_i64)slot);
        ir_emit(c, IRW_RRESET, (proven_i64)root);
        return;
    }
    if (kw == LOW_KW_NONE && veq(f->kids[0]->tok.lex, "task_group")) {
        proven_size_t b = form_block_index(f);
        if (b == f->nkids) { ir_fail(c, "E-IR-UNSUP", "`task_group` needs a `do … end` block", f->line); return; }
        // ★★★ **cancel_on_error** (RFC-0009 SC4) — 그룹 헤드의 절. 한 자식이 오류로 끝나면 형제를 취소한다.
        bool cancel = false;
        for (proven_size_t j = 1; j < b; j++)
            if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "cancel_on_error")) cancel = true;
        bool prev = c->in_tgroup; c->in_tgroup = true;
        // ★★★ **취소 스코프는 중첩된다 — 저장하고 복원한다** (경계 스윕 D). 전엔 cancel 그룹만
        //   진입에 CANCELSCOPE 1, 나감에 **절대 0** 을 냈다. 그래서 두 방향 다 틀렸다:
        //     · cancel 안의 **평범** 그룹은 아무것도 안 내 바깥의 1 을 상속 → 평범 자식이 취소됐다.
        //     · cancel 안의 그룹이 나가며 0 으로 리셋 → 바깥 cancel 이 join 전에 스코프를 잃었다.
        //   ⇒ **모든** 그룹이 진입에 자기 값으로 세우고 나감에 **바깥 값으로 복원**한다(값이 바뀔 때만
        //     낸다). join(SCHED)·본문 await 는 이 그룹의 스코프 안에서 돈다. 전역 하나로 정직하게 중첩된다.
        bool prev_scope = c->cur_cancel;
        if (cancel != prev_scope) ir_emit(c, IRW_CANCELSCOPE, cancel ? 1 : 0);   // 진입: 이 그룹의 스코프
        c->cur_cancel = cancel;
        ir_block(c, f->kids[b]);       // 본문 — spawn <op> 들이 태스크를 큐잉
        c->in_tgroup = prev;
        ir_emit(c, IRW_SCHED, 0);      // 그룹 end — 전원 join (SC2), 이 그룹 스코프 안에서
        ir_emit(c, IRW_DROP, 0);       // schedule 이 민 단위값을 버린다(task_group 은 문장)
        c->cur_cancel = prev_scope;
        if (cancel != prev_scope) ir_emit(c, IRW_CANCELSCOPE, prev_scope ? 1 : 0);   // 나감: 바깥 값 복원
        return;
    }
    switch (kw) {
        // ★ `expect <cond> .` — 테스트의 단언. **문장**이다(값을 남기지 않는다).
        case LOW_KW_EXPECT: {
            if (f->nkids < 2) { ir_fail(c, "E-IR-UNSUP", "expect needs a condition", f->line); return; }
            ir_run(c, f->kids, 1, f->nkids - 1);
            ir_emit(c, IRW_ASSERT, 4);      // a=4 — 진입(0)·ensures(1)·when(2) 과 구별한다
            return;
        }
        // ★ `drop x .` — **해제(release)**. 전면적이고 중단하지 않는다: 그래서 조용히 일어나도 된다.
        //   실패할 수 있거나 기다려야 하는 것(flush·commit·close)은 **해제가 아니라 완결(completion)**
        //   이고, 완결은 **명시적인 op 호출**이어야 한다 — 암묵적 drop 은 그 실패를 건네줄 자리가 없다.
        //   (RFC-0058) 지금 이 언어의 값에는 소멸자가 없다. 그러므로 해제는 **값을 버리는 것**이다.
        //   소멸자가 생기면 여기가 그 자리다. 그 전까지 이 코드는 자기가 확인한 것만 주장한다.
        case LOW_KW_DROP: {
            if (f->nkids < 2) { ir_fail(c, "E-IR-UNSUP", "drop needs a value", f->line); return; }
            // ★★ RFC-0150 §6.0.6 — `drop n. use al. .` 스스로를 품는 마디를 돌려준다. `n` 이 option 이면 비었을 때 아무것도 하지 않는다.
            //   자식 칸이 아직 든 마디는 멈춘다(검사층은 보이는 자리에서 먼저 거절한다 — option 은 실행해야 안다).
            //   using 패스가 붙인 다섯째 자식 [send al release <n>] 이 있으면 마디의 바이트를 그 얼로케이터에 돌려준다.
            if ((f->nkids == 4 || f->nkids == 5) && is_atom(f->kids[1]) && is_atom(f->kids[2]) && veq(f->kids[2]->tok.lex, "use")) {
                bool lf; proven_size_t ls = ir_local_find(c, f->kids[1]->tok.lex, &lf);
                if (!lf) { ir_fail(c, "E-IR-UNDEF", "`drop … use` names a value that is not in scope", f->line); return; }
                const ir_local_t *lo = &c->locals[ls];
                bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, lo->cname), &sf);
                proven_i32 gi = sf ? ir_alloc_shadow(c->out, si) : -1;
                bool kids_ = false;
                if (gi >= 0) for (proven_size_t q = 0; q < c->out->structs[gi].nf; q++) if (c->out->structs[gi].f[q].bxs1) kids_ = true;
                if (!kids_) {
                    ir_fail(c, "E-DROP-USE", "`drop … use <allocator>` gives a SELF-OWNING NODE back to its allocator — a struct with a field "
                            "`option (owned <itself>)`. This value is not one; write `drop x. .` (RFC-0150 §6.0.6)", f->line);
                    return;
                }
                const low_ir_struct_t *g = &c->out->structs[gi];
                bool opt_ = veq(lo->tyname, "option");
                proven_size_t vt = ir_hidden_local(c, f->line);
                if (vt == (proven_size_t)-1) return;
                // ★ 2026-11-03 (W-20261103-1143) — option · 마디 · 돌려줄 바이트는 저마다 숨은 지역에 둔다. 한 지역에 셋을 차례로 담았더니
                //   VM 은 상관없었지만 빠른 경로는 지역마다 종류가 하나여야 해서 `drop` 이 든 op(`tree.tr_close`)이 태그 경로에 남았다.
                proven_size_t vo = vt;
                if (opt_) { vo = ir_hidden_local(c, f->line); if (vo == (proven_size_t)-1) return; }
                proven_size_t to_end = (proven_size_t)-1;
                ir_emit(c, IRW_LOAD, (proven_i64)ls);
                if (opt_) {
                    ir_emit(c, IRW_STORE, (proven_i64)vo);
                    ir_emit(c, IRW_LOAD, (proven_i64)vo); ir_emit(c, IRW_HASVAL, 0);
                    to_end = ir_emit(c, IRW_BRZ, 0);
                    ir_emit(c, IRW_LOAD, (proven_i64)vo); ir_emit(c, IRW_SOMEVAL, 0);
                }
                ir_emit(c, IRW_STORE, (proven_i64)vt);
                // 실행 중 검사는 option 일 때만 — 맨 `owned` 마디는 칸을 옮겨 내도 바이트에 주소가 남으므로 검사층이 번역 때 막는다
                for (proven_size_t q = 0; q < g->nf && opt_; q++) {
                    if (!g->f[q].bxs1) continue;
                    ir_emit(c, IRW_LOAD, (proven_i64)vt);
                    ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, g->f[q].name));
                    ir_emit(c, IRW_HASVAL, 0);
                    proven_size_t ok_ = ir_emit(c, IRW_BRZ, 0);
                    ir_emit(c, IRW_PANIC, IR_PANIC_NODEKIDS);
                    ir_at(c, ok_)->a = (proven_i64)c->code.len;
                }
                bool rel_ = f->nkids == 5;
                if (rel_ && is_atom(f->kids[3])) {   // 얼로케이터의 (단형화한) 타입에 `release` 가 있어야 돌려준다
                    bool af; proven_size_t as = ir_local_find(c, f->kids[3]->tok.lex, &af);
                    if (af) rel_ = ir_actor_has_proc(c, c->locals[as].tyname, "release");
                }
                if (rel_) {
                    const proven_size_t vs = ir_hidden_local(c, f->line);
                    if (vs == (proven_size_t)-1) return;
                    ir_emit(c, IRW_LOAD, (proven_i64)vt);
                    ir_emit(c, IRW_CONST, 0);
                    ir_emit(c, IRW_CONST, (proven_i64)g->total);
                    ir_emit(c, IRW_SUBSLICE, 0);
                    ir_emit(c, IRW_STORE, (proven_i64)vs);
                    const low_cst_t *rf = f->kids[4];
                    const low_cst_t *sv0 = g_relsub_atom; proven_size_t sl0 = g_relsub_slot;
                    const low_cst_t *ra_ = (rf->kind == LOW_CST_FORM && rf->nkids == 4) ? rf->kids[3] : nullptr;   // (subslice <n> 0 (len <n>))
                    while (ra_ && ra_->kind == LOW_CST_GROUP && ra_->nkids == 1) ra_ = ra_->kids[0];
                    g_relsub_atom = (ra_ && ra_->kind == LOW_CST_FORM && ra_->nkids == 4) ? ra_->kids[1] : nullptr;
                    g_relsub_slot = vs;
                    ir_node(c, rf);
                    g_relsub_atom = sv0; g_relsub_slot = sl0;
                    ir_emit(c, IRW_DROP, 0);
                }
                if (to_end != (proven_size_t)-1) ir_at(c, to_end)->a = (proven_i64)c->code.len;
                return;
            }
            // ★ RFC-0135 S2 — 블록 끝에 돌려줄 할당기 바이트면 지금 돌려주고, 받은 자리를 비워 블록 끝에서는 건너뛰게 한다
            if (f->nkids == 2 && is_atom(f->kids[1])) {
                proven_u8str_view_t dn = f->kids[1]->tok.lex;
                for (proven_size_t d = g_nrel; d-- > 0; )
                    if (g_relname[d].size == dn.size + 1 && g_relname[d].ptr[0] == '$' && memcmp(g_relname[d].ptr + 1, dn.ptr, dn.size) == 0) {
                        ir_release_one(c, d);
                        ir_emit(c, IRW_WRAP_NONE, 0);
                        ir_emit(c, IRW_STORE, (proven_i64)g_relslot[d]);
                        return;
                    }
            }
            ir_run(c, f->kids, 1, f->nkids - 1);
            ir_emit(c, IRW_DROP, 0);
            return;
        }
        case LOW_KW_VAR: case LOW_KW_LET: {
            if (f->nkids < 2 || !is_atom(f->kids[1])) { ir_fail(c, "E-IR-UNSUP", "malformed binding", f->line); return; }
            proven_size_t be = f->nkids;
            for (proven_size_t i = 0; i < f->nkids; i++)
                if (is_atom(f->kids[i]) && f->kids[i]->tok.kw == LOW_KW_BE) { be = i; break; }
            proven_size_t vstart = (be < f->nkids) ? be + 1 : 2;
            // ★ `using <출처>` 가 남아 있으면 using 패스(나무 모드)를 거치지 않은 것이다(`--flat`) — 할당자를 채우지 못한
            //   채 값을 묶으면 타입과 값이 어긋난다(RFC-0132 §13.7 에서 드러남). 정직하게 거절한다.
            for (proven_size_t i = 2; i < be && i < f->nkids; i++)
                if (is_atom(f->kids[i]) && veq(f->kids[i]->tok.lex, "using") && !f->kids[i]->synth) {
                    ir_fail(c, "E-IR-UNSUP", "a binding that names its allocator (`use`) is resolved by the tree pass — "
                            "`--flat` does not run it (RFC-0112 D8(6))", f->line);
                    return;
                }
            ir_vec_context(c, f, 2, (be < f->nkids) ? be : f->nkids);
            ir_bset_context(c, f, 2, (be < f->nkids) ? be : f->nkids);
            // ★★★★★ **값이 없는 `be` 가 조용히 0 을 냈다** (2026-08-25 · RFC-0100 · 소유자 결정).
            //   `let x be u8 .` 이 통과하고 `x` 가 0 이 됐다 — **소스 어디에도 없는 값**이다.
            //   RFC-0098 이 op 의 끝에서 닫은 것과 **같은 병이 옆자리에 남아 있었다.**
            //   ☞ 사람이 이 자리에 오는 가장 흔한 길은 **`let y be f64 .5 .`** 이다:
            //     앞선 점은 **닫개**라(§6.1.6) `be` 뒤가 비고, 쓴 사람은 자기가 값을 적었다고
            //     믿는다. 그래서 진단이 그 함정을 **직접 짚는다** — *"값이 없다"* 만 말하면
            //     원인을 못 찾는다.
            //   ★ 이 언어에는 *"선언만 하고 나중에 채운다"* 는 표기가 **없다**(`let`·`var` 둘 다
            //     `be` 로 값을 받는다). 그러므로 값 없는 `be` 는 **어떤 뜻도 아니다.**
            if (vstart >= f->nkids) {
                ir_fail(c, "E-LET-NOVALUE",
                        "this binding has NO VALUE — nothing follows its type, and the tool used "
                        "to quietly bind 0 there: a value that appears NOWHERE in your source. "
                        "If you wrote a float like `.5`, that is the cause: a LEADING DOT is a "
                        "form CLOSER here, not part of a number, so the value vanished before it "
                        "was ever read. Write `0.5`. Otherwise give the binding a value — this "
                        "language has no way to declare a name and fill it in later",
                        f->line);
                return;
            }
            // ★★★★★ **소유가 없는 값은 베껴진다** (정본 §8.3(1) · 결함 노트 #40, 2026-09-16).
            //
            //   `var q be point p .` 뒤의 `set (field q x) 99 .` 가 **`p` 의 칸도** 바꿨다 —
            //   VM 은 구조체를 상자에 담고, 묶기가 그 **상자를 함께 가리켰기** 때문이다.
            //   그러면 `let p` 가 «바뀌지 않는다» 고 말해 놓고 바뀐다(§6.5.1). 정본은 옮기기와
            //   베끼기를 가른다: 소유가 있으면 옮기고, 없으면 **벤다.** 그래서 구조체 이름을
            //   그대로 묶는 자리에서 **칸을 읽어 새 값을 짓는다**(액터 인스턴스는 제외 — 그것은
            //   값이 아니라 실행 단위이고, 베끼면 상태가 둘이 된다).
            bool copied_struct = false;
            if (vstart + 1 == f->nkids && is_atom(f->kids[vstart]) &&
                f->kids[vstart]->tok.kind == LOW_TOK_IDENT && f->kids[vstart]->tok.kw == LOW_KW_NONE) {
                bool sfnd; proven_size_t sslot2 = ir_local_find(c, f->kids[vstart]->tok.lex, &sfnd);
                if (sfnd && c->locals[sslot2].tyname.size && !c->locals[sslot2].isview) {   // 창(`view T`)은 같은 바이트를 그대로 넘긴다
                    bool stf; proven_size_t si2 = ir_struct_find(c->out, c->locals[sslot2].tyname, &stf);
                    if (stf) {
                        const low_ir_struct_t *sd = &c->out->structs[si2];
                        bool plain = sd->nf > 0 && !sd->is_actor_state && !sd->is_mmio &&
                                     !(sd->f[0].name.size == 2 && sd->f[0].name.ptr[0] == (proven_u8)'$');
                        // ★ RFC-0150 §6.0.6 — 스스로를 품는 마디는 소유가 있는 값이다: 옮긴다(얼로케이터 바이트를 그대로 넘긴다)
                        for (proven_size_t q = 0; q < sd->nf; q++) if (sd->f[q].bxself) plain = false;
                        bool has_actor_def = false;      // actor 인스턴스 타입이면 베끼지 않는다
                        for (proven_size_t q = 0; q < c->out->ndefs; q++)
                            if (c->out->defs[q].is_actor && c->out->defs[q].param_sidx[0] == (proven_u16)si2)
                                { has_actor_def = true; break; }
                        if (plain && !has_actor_def && ir_room_makes(c->out)) {
                            proven_size_t my2 = c->out->nmakes++;
                            low_ir_make_t mk2 = { .type_name = sd->name, .nfields = 0 };
                            for (proven_size_t q = 0; q < sd->nf; q++) {
                                IR_MKADD(c, mk2, sd->f[q].name);
                                ir_node(c, f->kids[vstart]);                 // 원본 값
                                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, sd->f[q].name));
                            }
                            c->out->makes[my2] = mk2;
                            ir_emit(c, IRW_MAKE, (proven_i64)my2);
                            copied_struct = true;
                        }
                    }
                }
            }
            proven_size_t code_before = c->code.len;
            // ★ RFC-0132 T2b-2 — `var` 에 묶는 나열 리터럴은 **쓸 수 있는 틀 안 자리**(§13.2 ⓐ)다. 값이 나열 하나면
            //   그 나열에게 틀을 요구한다(`ir_lit_list` 가 한 번 쓰고 끈다).
            if (!copied_struct && f->kids[0]->tok.kw == LOW_KW_VAR && vstart + 1 == f->nkids) {
                const low_cst_t *lv = f->kids[vstart];
                while (lv && lv->kind == LOW_CST_GROUP && lv->nkids == 1) lv = lv->kids[0];
                if (lv && lv->kind == LOW_CST_FORM && lv->nkids >= 2 && is_atom(lv->kids[0]) && lv->kids[0]->tok.kw == LOW_KW_LIT &&
                    is_atom(lv->kids[1]) && (veq(lv->kids[1]->tok.lex, "array") || veq(lv->kids[1]->tok.lex, "slice")))
                    c->lit_frame = true;
            }
            if (!copied_struct) ir_run(c, f->kids, vstart, f->nkids - vstart);
            c->lit_frame = false;
            // ★★★★★ **`f32` 자리의 리터럴은 32 비트로 반올림한다** (IEEE 754 · 결함 노트 #83, 2026-09-16).
            //   `let a be f32 0.1 .` 의 값이 **f64 의 0.1 그대로** 남아 있었다 — 넓혀서 비교하면
            //   `f64` 의 0.1 과 같다고 나왔다(VM·네이티브 같음). 셈을 한 번 거친 값만 32 비트가
            //   됐으니, **같은 타입의 값 둘이 어디서 왔느냐에 따라 다른 수**였다.
            {
                bool decl_f32 = false;
                proven_size_t de2 = (be < f->nkids) ? be : f->nkids;
                for (proven_size_t z = 2; z < de2; z++)
                    if (is_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "f32")) { decl_f32 = true; break; }
                if (decl_f32)
                    for (proven_size_t q = code_before; q < c->code.len; q++) {
                        low_ir_ins_t *in2 = ir_at(c, q);
                        if (!in2 || in2->w != IRW_FCONST) continue;
                        double dv2; memcpy(&dv2, &in2->a, 8);
                        float fv2 = (float)dv2; double rv2 = (double)fv2;
                        memcpy(&in2->a, &rv2, 8);
                    }
            }
            proven_u8 decl_bset_w = c->bset_w;   // ★ 리셋 전에 선언 폭을 잡아 둔다
            c->vec_lanes = 0; c->vec_esz = 0; c->vec_sign = false; c->bset_w = 0;
            // ★★★★★ **`let` 이 comptime 정수면 이름을 표에 담는다** (2026-08-18).
            //   그래야 `let L be native_lanes u32 .` 뒤의 `vec u32 L` 이 선다 — RFC-0040 D5 가
            //   약속한 *"타깃에게 폭을 물어 **한 번만** 쓴다"* 가 그제야 참이 된다.
            //   ★ `var` 는 담지 않는다: 나중에 `set` 으로 바뀌면 타입 자리의 상수가 낡는다.
            //     **불변인 것만 타입이 될 수 있다.**
            //   ☞ 접는 범위는 폭 자리와 **같은 접기**(리터럴 · `native_lanes t` · 이미 담긴 이름)로
            //     한정한다. 넓히려면 재고 넓힌다 — 여기서 CTFE 전체를 끌어오지 않는다.
            proven_i64 cint_v = 0; bool cint_u = false, cint_got = false;
            if (f->kids[0]->tok.kw == LOW_KW_LET && vstart < f->nkids && c->ncint < IR_MAXCINT) {
                // ★ RFC-0154 §8-19 (가) (2026-10-30 · W-20261030-1440) — 접기를 넓혔다(쟀다: 골든 · 스윕): 리터럴 · `native_lanes t` · 접힌 이름에 더해
                //   모듈 상수 · `machine.*` · `comptime <식>` 도 접힌 `let` 이다 — 그 이름을 다른 `comptime` 이 읽고 레인 자리에도 쓴다.
                //   규칙은 low_ctfe_let_value 하나다(검사층도 그것을 부른다).
                //   값은 묶기 **전에** 접는다(`let n … comptime add n. 1 .` 의 `n` 은 앞의 n 이다) · 표에는 묶은 **뒤에** 싣는다(묶기가 같은 이름의 옛 값을 지운다).
                const low_ctfe_names_t nm = ir_ctfe_names(c);
                cint_got = low_ctfe_let_value(f->kids + vstart, f->nkids - vstart, &nm, &cint_v, &cint_u);
            }
            // ★ W-20261105-2304 — `let` 이 슬라이스 조각을 묶으면 무엇을 가리키는지 적어 둔다(겹침 검사 건너뛰기가 부름 자리에서 읽는다).
            //   값은 묶기 전에 읽는다(값 안의 이름은 앞의 이름이다). `var` 는 적지 않는다 — 다시 묶일 수 있다.
            const low_ir_xarg_t xal_v = (f->kids[0]->tok.kw == LOW_KW_LET && vstart < f->nkids && !copied_struct)
                ? ir_xarg_alias(c, (const low_cst_t *const *)f->kids, vstart, f->nkids) : (low_ir_xarg_t){ 0 };
            proven_size_t slot;
            {   // 타입 낱말(꾸밈 `mut` · `owned` · `view` · `ref` · `mut_ref` 를 건너뛴 첫 낱말) — 다른 타입으로 다시 묶으면 새 칸(ir_local_declare_ty)
                proven_size_t tw0 = 2;
                while (tw0 < be && tw0 < f->nkids && is_atom(f->kids[tw0]) &&
                       (veq(f->kids[tw0]->tok.lex, "mut") || veq(f->kids[tw0]->tok.lex, "owned") || veq(f->kids[tw0]->tok.lex, "view") ||
                        veq(f->kids[tw0]->tok.lex, "ref") || veq(f->kids[tw0]->tok.lex, "mut_ref"))) tw0++;
                const proven_u8str_view_t tyw0 = (tw0 < be && tw0 < f->nkids && is_atom(f->kids[tw0])) ? ir_strip_mod(c, f->kids[tw0]->tok.lex) : (proven_u8str_view_t){ 0 };
                slot = tyw0.size ? ir_local_declare_ty(c, f->kids[1]->tok.lex, tyw0, f->line) : ir_local_declare(c, f->kids[1]->tok.lex, f->line);
            }
            if (slot < 64 && xal_v.kind) { c->xal[slot] = xal_v; c->xal_ok |= 1ull << slot; }   // ★ W-20261105-2304
            if (cint_got && c->ncint < IR_MAXCINT) { c->cint[c->ncint].name = f->kids[1]->tok.lex; c->cint[c->ncint].val = cint_v; c->ncint++; }
            c->locals[slot].ty = ity_of_decl_c(c, f, 2, (be < f->nkids) ? be : f->nkids);   // S2
            if (slot < 64) {
                c->isref &= ~(1ull << slot);
                if (be > 2 && f->nkids > 2 && is_atom(f->kids[2]) && (veq(f->kids[2]->tok.lex, "ref") || veq(f->kids[2]->tok.lex, "mut_ref"))) c->isref |= 1ull << slot;
            }
            for (proven_size_t z = 2; z < be && z < f->nkids; z++)   // B3-2 — 타입 꾸밈의 `mut_ref`
                if (slot < 64 && is_atom(f->kids[z]) && veq(f->kids[z]->tok.lex, "mut_ref")) { c->mutref |= 1ull << slot; break; }
            // ★★★ **지역의 원소 타입도 싣는다** (2026-09-09, REQ-0013). 파라미터만 실었더니
            //   `var v be mut slice u64 view_array u64 buf .` 위의 `lt (index v 0) (index v 1)` 이
            //   여전히 부호 있는 비교였다 — **같은 규칙이 두 곳에 있고 한 곳만 옳은** 그 모양이다
            //   (바로 위 주석이 같은 교훈을 적어 두었다. 교훈 7).
            c->locals[slot].elem = ITY_UNK;
            {
                proven_size_t de = (be < f->nkids) ? be : f->nkids;
                for (proven_size_t z = 2; z + 1 < de; z++) {
                    if (!is_atom(f->kids[z])) continue;
                    proven_u8str_view_t w0 = f->kids[z]->tok.lex;
                    if (veq(w0, "slice") || veq(w0, "vec") || veq(w0, "array") || veq(w0, "option") || veq(w0, "result")) {   // RFC-0148 S2 — 담긴 값도
                        c->locals[slot].elem = ity_of_decl_c(c, f, z + 1, z + 2);
                        break;
                    }
                }
            }
            c->locals[slot].bset_w = decl_bset_w;   // ★ 비트셋이면 폭(1..64), 아니면 0

            // ★ 선언된 타입의 **이름** — 다만 **한정자를 벗긴 알맹이**여야 한다.
            //   `var x be owned r …` 의 타입 이름은 **`r`** 이지 `owned` 가 아니다.
            //   ★ 파라미터는 `low_op_header` 의 `core` 가 이미 벗기고 있었다. **지역만 안 벗겼다** —
            //     그래서 `x..take` 가 **`owned.take`** 를 찾다가 E-METHOD-UNDEF 를 냈다.
            //     (같은 규칙이 두 곳에 있고 **한 곳만 옳았다** — 교훈 7 의 작은 사례다.)
            {
                proven_size_t tw = 2;
                c->locals[slot].isview = false;
                while (tw < f->nkids && is_atom(f->kids[tw]) &&
                       (veq(f->kids[tw]->tok.lex, "mut") || veq(f->kids[tw]->tok.lex, "owned") || veq(f->kids[tw]->tok.lex, "view") ||
                        veq(f->kids[tw]->tok.lex, "ref") || veq(f->kids[tw]->tok.lex, "mut_ref"))) {
                    if (veq(f->kids[tw]->tok.lex, "view")) c->locals[slot].isview = true;   // ★ RFC-0150 §8-32 — 창: 묶어도 베끼지 않는다
                    tw++;
                }
                c->locals[slot].tymod = (proven_u8str_view_t){ 0 };
                if (tw < f->nkids && is_atom(f->kids[tw])) {
                    c->locals[slot].tyname = ir_strip_mod(c, f->kids[tw]->tok.lex);
                    c->locals[slot].tymod = ir_type_mod(c, f->kids[tw]);   // ★ RFC-0152 — 메서드를 그 모듈에서 찾는다
                }
                c->locals[slot].cname = ir_content_word(f, 2, (be < f->nkids) ? be : f->nkids);   // RFC-0148 S2
            }
            // ★ 생성 기반 narrowing (RFC-0080 §4.6). `let b be box.val 42 .` 는 b 가 **val 임을
            //   증명**한다 — guard 없이도 `get b val v` 가 안전하다. RHS 첫 원자가 `<enum>.<변형>`
            //   글루드 이름이면 그 변형으로 좁힌다. (아니면 위 선언에서 이미 {0} 으로 비워졌다.)
            if (vstart < f->nkids && is_atom(f->kids[vstart])) {
                proven_u8str_view_t rv = f->kids[vstart]->tok.lex;
                proven_size_t rd = 0;
                for (proven_size_t i = 0; i < rv.size; i++) if (rv.ptr[i] == '.') { rd = i; break; }
                if (rd && rd + 1 < rv.size) {
                    proven_u8str_view_t reh = { rv.ptr, rd };
                    proven_u8str_view_t rvs = { rv.ptr + rd + 1, rv.size - rd - 1 };
                    proven_size_t rvi;
                    if (ir_enum_variant_of(c, reh, rvs, &rvi)) c->locals[slot].narrowed = rvs;
                }
            }
            {   // 정본 §6.2.14 (2b) — `range` 의 이름은 묶을 때와 `set` 할 때 잰다. 참조를 묶는 것은 값을 넣는 것이 아니다.
                const proven_size_t te_ = (be < f->nkids) ? be : f->nkids;
                const bool isr = te_ > 2 && is_atom(f->kids[2]) && (veq(f->kids[2]->tok.lex, "ref") || veq(f->kids[2]->tok.lex, "mut_ref"));
                const low_ir_rg_t g = ir_rg_of(c->pr, f, isr ? 3 : 2, te_);
                if (!isr) ir_rg_guard(c, &g, f->line);
                c->locals[slot].made = f->kids[0]->tok.kw == LOW_KW_LET && c->code.len && ir_at(c, c->code.len - 1)->w == IRW_MAKE;
                ir_emit(c, IRW_STORE, (proven_i64)slot);
                c->locals[slot].rg = g;
            }
            // ★ RFC-0135 S2 (D11) — 값이 «돌려주기가 붙은» 할당기 폼이면 이 블록을 나갈 때 돌려준다
            if (vstart + 1 == f->nkids) {
                const low_cst_t *uv = f->kids[vstart];
                while (uv && uv->kind == LOW_CST_GROUP && uv->nkids == 1) uv = uv->kids[0];
                    if (uv && uv->kind == LOW_CST_FORM && uv->nkids == 4 && is_atom(uv->kids[0]) && uv->kids[0]->synth &&
                    veq(uv->kids[0]->tok.lex, "using")) {
                    if (g_nrel >= IR_MAXREL) { ir_fail(c, "E-IR-LIMIT", "too many allocator releases pending in one op", f->line); return; }
                    if (g_using_ov == (proven_size_t)-1) { ir_fail(c, "E-IR-UNSUP", "allocator release without its reserved bytes", f->line); return; }
                    g_relform[g_nrel] = uv->kids[3]; g_relslot[g_nrel] = g_using_ov; g_relname[g_nrel] = f->kids[1]->tok.lex; g_nrel++;   // 받은 그대로의 option 바이트
                    g_using_ov = (proven_size_t)-1;
                }
            }
            return;
        }
        case LOW_KW_SET: {
            // ★ `set (index s i) v .` — 슬라이스 **원소** 쓰기.
            //   지금까지 set 은 지역 이름만 받았다. 그래서 커널이 결과를 쓸 데가 없었고,
            //   level-1 병렬(R2)의 전제가 빠져 있었다.
            //   장소는 **괄호로 감싼 form** 이다(점-클로저에서 중첩은 괄호가 만든다).
            if (f->nkids >= 3 && f->kids[1]->kind == LOW_CST_GROUP && f->kids[1]->nkids == 1) {
                const low_cst_t *pl = f->kids[1]->kids[0];
                if (pl->kind == LOW_CST_FORM && pl->nkids == 3 && is_atom(pl->kids[0]) &&
                    veq(pl->kids[0]->tok.lex, "idx") && is_atom(pl->kids[1])) {
                    bool sf; proven_size_t sslot = ir_local_find(c, pl->kids[1]->tok.lex, &sf);
                    if (!sf) {
                        for (proven_size_t mi = 0; mi < c->nmdata; mi++)   // ★ RFC-0015 §6.3 — 배열 모듈 상수는 읽기 전용 상수 풀의 바이트다
                            if (proven_u8str_view_eq(c->mdata[mi], pl->kids[1]->tok.lex)) {
                                ir_fail(c, "E-IMMUTABLE", "this is an array module constant — its bytes were computed when translating and lie in "
                                        "read-only data (RFC-0015 §6.3); no element can be written. To change a copy, copy it into a `var` made "
                                        "with `lit array <length> <type> _ .`", f->line);
                                return;
                            }
                        ir_fail(c, "E-IR-UNDEF", "set index of an undeclared name", f->line); return;
                    }
                    ir_emit(c, IRW_LOAD, (proven_i64)sslot);   // 슬라이스
                    ir_run(c, pl->kids, 2, 1);                 // 인덱스
                    ir_run(c, f->kids, 2, f->nkids - 2);       // 값
                    ir_emit(c, IRW_ISTORE, 0);
                    return;
                }
                // ★ RFC-0132 T2b-3b — `set (index (field q body) i) v .`: 슬라이스를 내는 **식**의 원소에 쓴다. 구조체의
                //   배열 칸은 레코드가 가진 바이트를 보는 슬라이스라 여기 쓰면 그 레코드가 바뀐다(쓸 수 있는지는 검사층이 본다).
                if (pl->kind == LOW_CST_FORM && pl->nkids == 3 && is_atom(pl->kids[0]) &&
                    veq(pl->kids[0]->tok.lex, "idx") && !is_atom(pl->kids[1])) {
                    ir_node(c, pl->kids[1]);                   // 슬라이스
                    ir_run(c, pl->kids, 2, 1);                 // 인덱스
                    ir_run(c, f->kids, 2, f->nkids - 2);       // 값
                    ir_emit(c, IRW_ISTORE, 0);
                    return;
                }
                // ★ `set (field q x) v .` — 구조체 **필드 쓰기**.
                if (pl->kind == LOW_CST_FORM && pl->nkids >= 3 && is_atom(pl->kids[0]) &&
                    veq(pl->kids[0]->tok.lex, "field") && is_atom(pl->kids[1]) &&
                    is_atom(pl->kids[pl->nkids - 1])) {
                    bool rf; proven_size_t rslot = ir_local_find(c, pl->kids[1]->tok.lex, &rf);
                    if (!rf) { ir_fail(c, "E-IR-UNDEF", "set field of an undeclared name", f->line); return; }
                    // ★ mmio 뷰의 `ro` 레지스터에 쓰면 컴파일 에러(타입 기반 판정).
                    ir_mmio_plain_check(c, pl->kids[1]->tok.lex, f->line);
                    if (c->failed) return;
                    // ★★★★★ **정수 마디는 필드가 아니라 자리다** (2026-08-25).
                    //   `field` 를 다단 전위로 넓히며 **읽는 쪽**은 정수를 INDEX 로
                    //   내리게 가르쳤는데, **쓰는 쪽**은 안 가르쳤다. 그래서
                    //   `set (field s 0) 11 .` 이 검사는 통과하고 VM 에서
                    //   `E-VM-TYPE: set field needs a record` 로 죽었다 —
                    //   ★ **읽기와 쓰기는 같은 철자를 쓰면 같은 규칙도 써야 한다.**
                    //   (골든의 차등이 이것을 잡았다: 검사만 보면 초록이었다.)
                    // ★★★★★ **자리도 다단이다** — 마지막 마디만 쓰고, 그 앞은 읽는다.
                    //   `set (field o i a) 30 .` = `o` 를 싣고 `i` 를 **읽어 내려간 뒤**
                    //   `a` 에 쓴다. 읽기 쪽이 다단이 된 날 쓰기 쪽은 `nkids == 3` 에
                    //   묶여 있었고, 그래서 다단 자리는 `E-IR-UNSUP` 였다 —
                    //   ★ **한 철자를 두 방향으로 쓰면 두 방향을 같이 넓혀야 한다.**
                    const low_cst_t *last = pl->kids[pl->nkids - 1];
                    ir_emit(c, IRW_LOAD, (proven_i64)rslot);
                    for (proven_size_t m = 2; m + 1 < pl->nkids; m++) {   // 중간 마디 = 읽기
                        if (!is_atom(pl->kids[m])) {
                            ir_fail(c, "E-IR-UNSUP", "a `field` place segment must be a name "
                                    "or an integer", f->line); return;
                        }
                        proven_i64 mid;
                        if (ir_int_lit(pl->kids[m]->tok.lex, &mid))
                            { ir_emit(c, IRW_CONST, mid); ir_emit(c, IRW_INDEX, 0); }
                        else
                            ir_emit(c, IRW_FIELD,
                                    (proven_i64)ir_field_intern(c, pl->kids[m]->tok.lex));
                    }
                    proven_i64 sidx;
                    if (ir_int_lit(last->tok.lex, &sidx)) {   // 마지막이 자리 번호
                        ir_emit(c, IRW_CONST, sidx);
                        ir_run(c, f->kids, 2, f->nkids - 2);   // 값
                        ir_emit(c, IRW_ISTORE, 0);
                        return;
                    }
                    proven_size_t fi = ir_field_intern(c, last->tok.lex);
                    ir_run(c, f->kids, 2, f->nkids - 2);
                    ir_emit(c, IRW_FSTORE, (proven_i64)fi);
                    return;
                }
                ir_fail(c, "E-IR-UNSUP",
                        "the place forms in the S5 core are `(index <slice> <i>)` and "
                        "`(field <record> <name>)`", f->line);
                return;
            }
            // ★ 붙임점 place — `set p.x 5 .` · `set s.0 5 .` · `set a.b.c 5 .`
            if (f->nkids >= 3 && is_atom(f->kids[1])) {
                bool gis; proven_i64 gfid;
                if (ir_glued_place(c, f->kids[1]->tok.lex, f->line, &gis, &gfid)) {
                    if (c->failed) return;
                    ir_run(c, f->kids, 2, f->nkids - 2);       // 값
                    ir_emit(c, gis ? IRW_ISTORE : IRW_FSTORE, gfid);
                    return;
                }
            }
            if (f->nkids < 3 || !is_atom(f->kids[1])) { ir_fail(c, "E-IR-UNSUP", "set place must be a name in the S5 core", f->line); return; }
            // ★ actor 의 상태 필드에 쓰기 — 그것은 지역이 아니라 **인스턴스의 필드**다.
            if (ir_is_sfield(c, f->kids[1]->tok.lex)) {
                proven_size_t fi = ir_field_intern(c, f->kids[1]->tok.lex);
                ir_emit(c, IRW_LOAD, 0);                   // 슬롯 0 = 인스턴스
                ir_run(c, f->kids, 2, f->nkids - 2);
                for (proven_size_t q = 0; q < c->nsfield; q++)
                    if (proven_u8str_view_eq(c->sfst->f[q].name, f->kids[1]->tok.lex)) ir_rg_guard(c, &c->sfst->f[q].rg, f->line);
                ir_emit(c, IRW_FSTORE, (proven_i64)fi);
                return;
            }
            for (proven_size_t q = c->nmel; q-- > 0; )            // ★ RFC-0132 P1 — `set x v` 가 buf 의 그 칸에 쓴다
                if (proven_u8str_view_eq(c->mel_name[q], f->kids[1]->tok.lex)) {
                    ir_emit(c, IRW_LOAD, (proven_i64)c->mel_buf[q]); ir_emit(c, IRW_LOAD, (proven_i64)c->mel_idx[q]);
                    ir_run(c, f->kids, 2, f->nkids - 2);
                    ir_emit(c, IRW_ISTORE, 0);
                    return;
                }
            bool found; proven_size_t slot = ir_local_find(c, f->kids[1]->tok.lex, &found);
            if (!found) { ir_fail(c, "E-IR-UNDEF", "set of an undeclared name", f->line); return; }
            ir_run(c, f->kids, 2, f->nkids - 2);
            ir_emit(c, IRW_STORE, (proven_i64)slot);
            c->locals[slot].narrowed = (proven_u8str_view_t){0};   // ★ 재대입 → 변형 좁힘 무효(RFC-0080 §4.6)
            return;
        }
        case LOW_KW_RETURN: case LOW_KW_GIVE: case LOW_KW_BREAK: case LOW_KW_CONTINUE:
            ir_diverge(c, f->kids, 0, f->nkids, f->line);
            return;
        case LOW_KW_IF: {
            proven_size_t b = form_block_index(f);
            if (b == f->nkids || b < 2) { ir_fail(c, "E-IR-UNSUP", "malformed if", f->line); return; }
            // ★ RFC-0054 D2: 조건이 comptime 상수면 **접는다**. 죽은 가지는 코드 생성에서
            //   사라진다(런타임 비용 0). 그러나 **두 가지 모두 타입 검사를 받는다** —
            //   접히는 것은 코드 생성이지 검사가 아니다. #ifdef 와의 결정적 차이.
            proven_i64 cv;
            if (ir_comptime_cond(c, f, 1, b - 1 + 1, &cv)) {
                c->out->folds++;
                if (cv) ir_block(c, f->kids[b]);
                else if (b + 1 < f->nkids) {
                    if (f->kids[b + 1]->kind == LOW_CST_BLOCK) ir_block(c, f->kids[b + 1]);
                    else ir_stmt(c, f->kids[b + 1]);
                }
                return;
            }
            proven_size_t cbrz[IR_COND_MAXBRZ];
            proven_size_t ncbrz = ir_cond_brz(c, f->kids, 1, b - 1, cbrz);
            ir_block(c, f->kids[b]);
            if (b + 1 < f->nkids) {   // else part: nested if-form or a block
                proven_size_t br = ir_emit(c, IRW_BR, 0);
                for (proven_size_t q = 0; q < ncbrz; q++)
                    ir_at(c, cbrz[q])->a = (proven_i64)c->code.len;
                if (f->kids[b + 1]->kind == LOW_CST_BLOCK) ir_block(c, f->kids[b + 1]);
                else ir_stmt(c, f->kids[b + 1]);
                ir_at(c, br)->a = (proven_i64)c->code.len;
            } else {
                for (proven_size_t q = 0; q < ncbrz; q++)
                    ir_at(c, cbrz[q])->a = (proven_i64)c->code.len;
            }
            return;
        }
        // ★ `loop do … end` — **무조건 반복**(SPEC-002 제어 어휘). `while true` 와 같다.
        //   어휘에 있는데 **구현이 없었다**: break 는 이미 있었으니 조건만 상수 1 이면 된다.
        case LOW_KW_LOOP:
        case LOW_KW_WHILE: {
            proven_size_t b = form_block_index(f);
            if (b == f->nkids || (kw == LOW_KW_WHILE && b < 2)) { ir_fail(c, "E-IR-UNSUP", "malformed while", f->line); return; }
            if (c->nloops >= IR_MAXLOOP) { ir_fail(c, "E-IR-UNSUP", "loop nesting too deep", f->line); return; }
            proven_size_t loop_start = c->code.len;
            // `while pop STACK into NAME do` — pop-as-condition binds NAME (G3 into)
            proven_size_t into = 0;
            for (proven_size_t x = 1; x < b; x++)
                if (is_atom(f->kids[x]) && veq(f->kids[x]->tok.lex, "into")) { into = x; break; }
            if (into) {
                if (!is_atom(f->kids[1]) || !veq(f->kids[1]->tok.lex, "pop") ||
                    into + 1 >= b || !is_atom(f->kids[into + 1])) {
                    ir_fail(c, "E-IR-UNSUP", "unsupported into-binding condition", f->line);
                    return;
                }
                ir_run(c, f->kids, 2, into - 2);   // the stack value
                proven_size_t slot = ir_local_declare(c, f->kids[into + 1]->tok.lex, f->line);
                ir_emit(c, IRW_SPOP_INTO, (proven_i64)slot);
            } else if (kw == LOW_KW_LOOP) {
                ir_emit(c, IRW_CONST, 1);          // 무조건 — 나가는 길은 `break` 뿐이다
            }
            proven_size_t cbrz[IR_COND_MAXBRZ]; proven_size_t ncbrz;
            if (into || kw == LOW_KW_LOOP) { cbrz[0] = ir_emit(c, IRW_BRZ, 0); ncbrz = 1; }
            else ncbrz = ir_cond_brz(c, f->kids, 1, b - 1, cbrz);
            ir_loop_t *lp = &c->loops[c->nloops++];
            lp->rgdepth = g_nrg; lp->reldepth = g_nrel;   // ★ RFC-0112 D5(5) · RFC-0135 S2 — break/continue 가 되감을 경계
            lp->nbrk = 0; lp->ncnt = 0;
            ir_block(c, f->kids[b]);
            ir_emit(c, IRW_BR, (proven_i64)loop_start);
            proven_size_t end = c->code.len;
            for (proven_size_t q = 0; q < ncbrz; q++) ir_at(c, cbrz[q])->a = (proven_i64)end;
            for (proven_size_t i = 0; i < lp->nbrk; i++) ir_at(c, lp->brk[i])->a = (proven_i64)end;
            for (proven_size_t i = 0; i < lp->ncnt; i++) ir_at(c, lp->cnt[i])->a = (proven_i64)loop_start;
            c->nloops--;
            return;
        }
        case LOW_KW_FOR: {
            // for VAR in ITER do … end — ITER is a slice value; iterate its elements
            proven_size_t b = form_block_index(f);
            if (b == f->nkids || b < 3 || !is_atom(f->kids[1])) { ir_fail(c, "E-IR-UNSUP", "malformed for", f->line); return; }
            // ★★ RFC-0132 P1 — `for i count τ n .` · `for i range τ a b [step k] .` · `for x mut buf`
            bool has_where = false;
            for (proven_size_t q = 2; q < b; q++) if (is_atom(f->kids[q]) && f->kids[q]->tok.kw == LOW_KW_NONE && veq(f->kids[q]->tok.lex, "where")) has_where = true;
            if (has_where || (is_atom(f->kids[2]) && f->kids[2]->tok.kw == LOW_KW_BE) ||
                (is_atom(f->kids[2]) && f->kids[2]->tok.kw == LOW_KW_NONE &&
                 ((veq(f->kids[2]->tok.lex, "count") && b >= 5 && is_atom(f->kids[3]) && f->kids[3]->tok.kw == LOW_KW_NONE && !veq(f->kids[3]->tok.lex, "where")) ||
                  veq(f->kids[2]->tok.lex, "range") || veq(f->kids[2]->tok.lex, "mut")))) {   // `count` 는 세는 모양일 때만(RFC-0150 Q3)
                ir_for_p1(c, f, b);
                return;
            }
            if (c->nloops >= IR_MAXLOOP || c->nlocals + 3 > IR_MAXLOCALS) { ir_fail(c, "E-IR-UNSUP", "loop nesting too deep", f->line); return; }
            // ★ 원천이 지역 이름 하나면 숨은 복사를 안 만든다(2026-10-04) — `ir_for_p1` 의 원천 루프와 같은 규칙: 머리가 읽은 이름은
            //   몸 안에서 못 바꾼다(§6.5 (8)). 복사본에 대한 증명은 분석이 원본으로 못 잇고, gcc 16 은 복사본 고리를 다르게 굴렸다(kmp ×1.21 ↔ 옛 판 1.04).
            bool direct = false; proven_size_t it = 0;
            if (b == 3 && is_atom(f->kids[2]) && f->kids[2]->tok.kind == LOW_TOK_IDENT &&
                !ir_mutref_of(f->kids[b], f->kids[2]->tok.lex, f->kids[1]->tok.lex)) {
                bool fnd = false; proven_size_t sl = ir_local_find(c, f->kids[2]->tok.lex, &fnd);
                if (fnd) { direct = true; it = sl; }
            }
            if (!direct) { it = c->nlocals++; c->locals[it].name = (proven_u8str_view_t){ 0 }; }
            proven_size_t idx = c->nlocals++;   // anonymous slot
            c->locals[idx].name = (proven_u8str_view_t){ 0 };
            // ★★ 숨은 첨자는 u64 이고 비교·덧셈도 u64 로 낸다 (2026-10-04) — `ir_for_p1` 의 원천 루프와 같은 규칙.
            //   전에는 타입 없이(0) 냈고, 분석이 부호를 몰라 `idx < len it` 를 사실로 세우지 못했다 ⇒ `for c hay do` 의
            //   원소 읽기마다 경계 검사가 남았다(KMP 새 판이 옛 `while lt i n` 판보다 1.7 배 느렸던 까닭).
            c->locals[idx].ty = (ityp_t){ .known = true, .bits = 64, .sign = false };
            const proven_i64 U64f = (proven_i64)(IR_TY_KNOWN | 64);
            proven_size_t var = ir_local_declare(c, f->kids[1]->tok.lex, f->line);
            // ★ 2026-11-20 (W-20261120-1030) — 원소의 타입 이름을 원소 이름에 싣는다: 줄이 지역 이름이고 그 타입이 `slice <S>` · `array <S> n`
            //   이면 원소는 S 다(알맹이 낱말 cname). 싣지 않아 `for x rs. do method x. f. .` 가 E-METHOD-UNDEF 였다(RFC-0159 벤치가 밟았다).
            if (direct && (veq(c->locals[it].tyname, "slice") || veq(c->locals[it].tyname, "array")) && c->locals[it].cname.size) {
                bool sfe; (void)ir_struct_find(c->out, c->locals[it].cname, &sfe);
                if (sfe) { c->locals[var].tyname = c->locals[var].cname = c->locals[it].cname; c->locals[var].tymod = c->locals[it].tymod; }
            }
            if (!direct) {
                ir_run(c, f->kids, 2, b - 2);
                ir_emit(c, IRW_STORE, (proven_i64)it);
            }
            ir_emit(c, IRW_CONST, 0);
            ir_emit(c, IRW_STORE, (proven_i64)idx);
            proven_size_t cond = c->code.len;
            ir_emit(c, IRW_LOAD, (proven_i64)idx);
            ir_emit(c, IRW_LOAD, (proven_i64)it);
            ir_emit(c, IRW_LEN, 0);
            ir_emit(c, IRW_LT, U64f);
            proven_size_t brz = ir_emit(c, IRW_BRZ, 0);
            ir_emit(c, IRW_LOAD, (proven_i64)it);
            ir_emit(c, IRW_LOAD, (proven_i64)idx);
            ir_emit(c, IRW_INDEX, 0);
            ir_emit(c, IRW_STORE, (proven_i64)var);
            ir_loop_t *lp = &c->loops[c->nloops++];
            lp->rgdepth = g_nrg; lp->reldepth = g_nrel;   // ★ RFC-0112 D5(5) · RFC-0135 S2 — break/continue 가 되감을 경계
            lp->nbrk = 0; lp->ncnt = 0;
            ir_block(c, f->kids[b]);
            proven_size_t step = c->code.len;   // continue lands on the increment
            ir_emit(c, IRW_LOAD, (proven_i64)idx);
            ir_emit(c, IRW_CONST, 1);
            ir_emit(c, IRW_ADD, U64f);   // idx < len ⇒ 안 넘친다(검사된 덧셈이 분석에 범위를 준다)
            ir_emit(c, IRW_STORE, (proven_i64)idx);
            ir_emit(c, IRW_BR, (proven_i64)cond);
            proven_size_t end = c->code.len;
            ir_at(c, brz)->a = (proven_i64)end;
            for (proven_size_t i = 0; i < lp->nbrk; i++) ir_at(c, lp->brk[i])->a = (proven_i64)end;
            for (proven_size_t i = 0; i < lp->ncnt; i++) ir_at(c, lp->cnt[i])->a = (proven_i64)step;
            c->nloops--;
            return;
        }
        default:
            // ★★ RFC-0132 P3 (§6) — `copy <받는 쪽> <주는 쪽> .` (문맥 낱말 — 같은 이름의 op 이 있으면 그 부름이다)
            if (kw == LOW_KW_NONE && is_atom(f->kids[0]) && veq(f->kids[0]->tok.lex, "copy") && !f->kids[0]->qual_mod.size) {
                bool uf; (void)ir_def_find_in(c, f->kids[0]->tok.lex, &uf);
                if (!uf) {
                    if (f->nkids != 3) { ir_fail(c, "E-IR-UNSUP", "`copy <to> <from> .` takes the receiving slice and the source — one term each (wrap an expression in parentheses)", f->line); return; }
                    ir_node(c, f->kids[1]); ir_node(c, f->kids[2]);
                    ir_emit(c, IRW_SCOPY, 0); ir_emit(c, IRW_DROP, 0);
                    return;
                }
            }
            // ★ `spawn send …` · `send …` 는 **문장으로도** 온다(효과를 위해 부른다 — 값을 버린다).
            //   spawn/send 는 값 컨텍스트(ir_value)에서 처리되므로 표현식-문장 경로로 보낸다.
            if (kw != LOW_KW_NONE && kw != LOW_KW_EXPR && kw != LOW_KW_SPAWN && kw != LOW_KW_SEND) {
                ir_fail(c, "E-IR-UNSUP", "statement outside the S5 core (for/match/fail/…)", f->line);
                return;
            }
            ir_run(c, f->kids, 0, f->nkids);   // expression statement (call for effect)
            ir_emit(c, IRW_DROP, 0);
            return;
    }
}

// ★★★ **정규화 층이 이미 붙여 놨다** (low_cst.c, DECISION-0015).
//   guard 의 `else` 는 이제 **마지막 자식**이고, 바인딩의 `be` 는 **form 안에** 있다.
//   전엔 이 파일이 형제를 앞으로 훑어 **재조립**했다 — 그리고 **여섯 소비자가 각자** 그랬다.
//   ⇒ `ir_binding_split` 은 통째로 사라졌고, `ir_guard` 는 **재조립 없이** 읽기만 한다.
//   **뒷단이 줄어드는 것이 앞단이 옳아졌다는 증거다.**
static proven_size_t ir_guard(ir_ctx_t *c, const low_cst_t *blk, proven_size_t i) {
    const low_cst_t *g = blk->kids[i];
    const low_cst_t *else_form = (g->nkids >= 2 && g->kids[g->nkids - 1]->kind == LOW_CST_FORM &&
                                  g->kids[g->nkids - 1]->nkids &&
                                  is_atom(g->kids[g->nkids - 1]->kids[0]) &&
                                  g->kids[g->nkids - 1]->kids[0]->tok.kw == LOW_KW_ELSE)
                                   ? g->kids[g->nkids - 1] : NULL;
    if (!else_form) {
        ir_fail(c, "E-IR-UNSUP", "guard without a matching else", g->line);
        return i + 1;
    }
    low_cst_t *cond[IR_MAXCOND]; proven_size_t nc = 0;
    for (proven_size_t j = 1; j + 1 < g->nkids && nc < IR_MAXCOND; j++) { cond[nc++] = g->kids[j]; LOW_HWM("ir:guard-cond", nc, IR_MAXCOND); }
    // ★★★ **조건이 잘리면 guard 가 더 약해진다 — 그것은 다른 프로그램이다.**
    //   전엔 32 번째 낱말 뒤를 조용히 버렸다. 2026-08-14 에 `match` 의 `or` 가지에서
    //   고친 것과 **같은 병**이고 같은 처방이다: 자르지 말고 **거절한다**.
    if (g->nkids >= 2 && nc >= IR_MAXCOND && (proven_size_t)(g->nkids - 2) > nc) {
        ir_fail(c, "E-IR-LIMIT",
                "this `guard` condition has more top-level words than the lowerer can carry. "
                "Refusing is the honest answer — a silently dropped condition makes the guard "
                "WEAKER, which is a different program. Split it: bind a part with `let` first",
                g->line);
        return i + 1;
    }
    // ★★★ **변형 narrowing** (RFC-0080 §4.6): 조건이 `isa <지역> <변형>` 이면, else 가지에서는
    //   그 지역이 (2-변형 enum 일 때) **다른 변형**으로, guard 통과 후에는 **그 변형**으로 좁혀진다.
    //   guard 의 else 는 반드시 떠나므로(E-GUARD-FALLTHROUGH), 통과 후 좁힘은 건전하다.
    proven_size_t nslot = (proven_size_t)-1; proven_u8str_view_t nvar = {0}, nsave = {0}, nother = {0};
    if (nc == 3 && is_atom(cond[0]) && veq(cond[0]->tok.lex, "isa") && is_atom(cond[1]) && is_atom(cond[2])) {
        bool lf; proven_size_t ls = ir_local_find(c, cond[1]->tok.lex, &lf);
        if (lf && ir_variant_index(c, cond[2]->tok.lex) >= 0) {
            nslot = ls; nvar = cond[2]->tok.lex; nsave = c->locals[ls].narrowed;
            nother = ir_enum_other2(c, ir_variant_owner(c, nvar), nvar);
        }
    }
    ir_run(c, cond, 0, nc);
    ir_emit(c, IRW_NOT, 0);
    proven_size_t brz = ir_emit(c, IRW_BRZ, 0);   // cond true → skip the diverge
    if (nslot != (proven_size_t)-1) c->locals[nslot].narrowed = nother;   // else 가지: 다른 변형(2-변형만)
    if (else_form->nkids >= 2 && else_form->kids[else_form->nkids - 1]->kind == LOW_CST_BLOCK)
        ir_block(c, else_form->kids[else_form->nkids - 1]);
    else
        ir_diverge(c, else_form->kids, 1, else_form->nkids - 1, else_form->line);
    ir_at(c, brz)->a = (proven_i64)c->code.len;
    if (nslot != (proven_size_t)-1) c->locals[nslot].narrowed = nvar;      // 통과 후: 그 변형으로 좁힘
    (void)nsave;
    return i + 1;
}

// ★ `match <x> do  case <v> . do … end  case <w> . do … end  end` — enum 분기.
//   ★★ SPEC-002 §239 가 정한 모양이다: **match 는 `do` … `end` 로 닫힌다.**
//   처음에 `do` 없이 구현했더니 case 들이 **형제 폼**이 되고, 그 뒤의 `end` 가
//   **바깥 블록을 조용히 닫아 버렸다** — 루프 안의 match 에서 `i = i + 1` 이 **루프 밖으로
//   나갔다.** 무한 루프. 진짜 프로그램(tests/prog/json.low)을 쓰자마자 드러났다.
//   문법이 열려 있으면 파서가 **조용히 다른 뜻으로 읽는다.** 닫힌 문법이 그것을 막는다.
//
//   낮추기: 피검사값을 숨은 지역에 담고, case 마다 `eq tmp <idx>` + BRZ 사슬.
//   enum 값은 **변형의 인덱스**이므로 비교가 곧 정수 비교다(런타임 태그 없음 — 비용 가시).
//
// ★★★ **MM9-B2 — 점프 테이블**(RFC-0081, 사용자 결정 2026-07-25). arm 이 **많고 조밀한**(모두 bare
//   payloadless 변형 또는 정수 리터럴, 가드·or·범위·바인딩 없음) match 는 선형 사슬(O(N)) 대신
//   `IRW_SWITCH` **계산 점프**(O(1))로 낮춘다. 작은 match 는 선형이 빠른 경로에 남는 게 나아 손대지
//   않는다(임계값). 반환값 true = 점프 테이블로 처리함(호출자는 그만둔다).
static bool ir_match_jumptable(ir_ctx_t *c, const low_cst_t *arms, proven_size_t tmp, proven_size_t mline) {
    struct { proven_i64 val; const low_cst_t *body; } arm[64]; proven_size_t narm = 0;
    const low_cst_t *dflt = NULL;
    for (proven_size_t q = 0; q < arms->nkids; q++) {
        const low_cst_t *f = arms->kids[q];
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_CASE) continue;
        // 오직 **단순 패턴**: `case <p> . do…end` = 정확히 [case, p, block]. 가드·or·범위·바인딩이면 nkids>3.
        if (f->nkids != 3 || !is_atom(f->kids[1]) || f->kids[f->nkids - 1]->kind != LOW_CST_BLOCK) return false;
        proven_u8str_view_t p1 = f->kids[1]->tok.lex;
        if (veq(p1, "_")) { if (dflt) return false; dflt = f->kids[2]; continue; }
        if (veq(p1, "some") || veq(p1, "none") || veq(p1, "ok") || veq(p1, "error")) return false;  // option/result → 선형
        proven_i64 v;
        if (ir_int_lit(p1, &v)) { /* 정수 */ }
        else if (veq(p1, "true")) v = 1;
        else if (veq(p1, "false")) v = 0;
        else {
            proven_i64 vi = ir_variant_index(c, p1);
            if (vi < 0 || ir_enum_is_payload(c, vi)) return false;   // P-BIND·페이로드 enum → 선형
            v = vi;
        }
        if (narm >= 64) return false;
        arm[narm].val = v; arm[narm].body = f->kids[2]; narm++;
    }
    if (narm < 6) return false;                       // ★ 작은 match 는 선형 유지(빠른 경로)
    proven_i64 lo = arm[0].val, hi = arm[0].val;
    for (proven_size_t k = 1; k < narm; k++) { if (arm[k].val < lo) lo = arm[k].val; if (arm[k].val > hi) hi = arm[k].val; }
    proven_i64 span = hi - lo + 1;
    if (span < 1 || span > 256 || span > 4 * (proven_i64)narm) return false;   // 너무 희소 → 선형
    // ── 방출: LOAD tmp; [CONST lo; SUB]; SWITCH span; (span+1 BR 테이블); 본문들 ──
    ir_emit(c, IRW_LOAD, (proven_i64)tmp);
    if (lo != 0) { ir_emit(c, IRW_CONST, lo); ir_emit(c, IRW_SUB, 0); }
    ir_emit(c, IRW_SWITCH, (proven_i64)span);
    proven_size_t tbl[257];
    for (proven_i64 k = 0; k <= span; k++) tbl[k] = ir_emit(c, IRW_BR, 0);   // 테이블 자리표시(span + default)
    proven_size_t body_pc[64], ends[66], nend = 0;
    for (proven_size_t k = 0; k < narm; k++) {
        body_pc[k] = c->code.len;
        ir_block(c, arm[k].body);
        if (c->failed) return true;
        ends[nend++] = ir_emit(c, IRW_BR, 0);
    }
    proven_size_t dflt_pc = c->code.len;
    if (dflt) { ir_block(c, dflt); if (c->failed) return true; ends[nend++] = ir_emit(c, IRW_BR, 0); }
    proven_size_t end_pc = c->code.len;
    if (!dflt) dflt_pc = end_pc;
    // 테이블 패치: 값 lo+slot 을 가진 arm → 그 본문, 없으면(빈칸) default.
    for (proven_i64 slot = 0; slot < span; slot++) {
        proven_i64 want = lo + slot;
        proven_size_t tgt = dflt_pc;
        for (proven_size_t k = 0; k < narm; k++) if (arm[k].val == want) { tgt = body_pc[k]; break; }
        ir_at(c, tbl[slot])->a = (proven_i64)tgt;
    }
    ir_at(c, tbl[span])->a = (proven_i64)dflt_pc;   // 범위 밖 → default
    for (proven_size_t e = 0; e < nend; e++) ir_at(c, ends[e])->a = (proven_i64)end_pc;
    c->out->match_sites++; c->out->match_arms += narm; c->out->match_jt++;   // ★ B1/B2 비용 가시
    (void)mline;
    return true;
}
// ★ MM10 — match scrutinee 를 comptime 상수로 접어 본다. scrutinee = m->kids[1..nkids-2].
//   한 노드(리터럴/괄호식)·`comptime <expr>`·`config <opt>` 만 접는다(그 외는 런타임).
static bool ir_scrutinee_fold(const low_cst_t *m, proven_i64 *out) {
    if (m->nkids < 3) return false;
    proven_size_t sn = m->nkids - 2;   // scrutinee 노드 수
    if (sn == 1) return ir_ctfe_fold(m->kids[1], NULL, out, IR_CTFE_FUEL);
    if (sn == 2 && is_atom(m->kids[1])) {
        if (veq(m->kids[1]->tok.lex, "comptime")) return ir_ctfe_fold(m->kids[2], NULL, out, IR_CTFE_FUEL);
        if (veq(m->kids[1]->tok.lex, "config") && is_atom(m->kids[2])) {
            ir_opt_t *o = ir_opt_find(m->kids[2]->tok.lex);
            if (o) { *out = o->val; return true; }
        }
    }
    return false;
}
// ★ W-20261116-1135 — 열거형 ety(가르는 값의 타입)가 갈래 v 를 가졌나
static bool mety_owns(ir_ctx_t *c, proven_u8str_view_t ety, proven_u8str_view_t v) {
    if (!ety.size) return false;
    proven_u8str_view_t b = ety;
    for (proven_size_t i = b.size; i > 0; i--) if (b.ptr[i - 1] == (proven_byte_t)'.') { b = (proven_u8str_view_t){ b.ptr + i, b.size - i }; break; }
    proven_size_t vi;
    return ir_enum_variant_of(c, b, v, &vi);
}
static void ir_match(ir_ctx_t *c, const low_cst_t *m) {
    if (m->nkids < 3) { ir_fail(c, "E-IR-UNSUP", "malformed match (needs `match <x> do … end`)", m->line); return; }
    // ★ `do` 를 빠뜨리면 case 들이 **형제 폼**이 되고, 뒤의 `end` 가 **바깥 블록을 닫는다.**
    //   그러면 루프 안의 문장이 루프 밖으로 나간다(무한 루프). **조용히 다른 뜻이 된다.**
    //   그래서 그 모양을 **명시적으로 거부한다.**
    for (proven_size_t q = 1; q + 1 < m->nkids; q++)
        if (is_atom(m->kids[q]) && m->kids[q]->tok.kw == LOW_KW_CASE) {
            ir_fail(c, "E-IR-UNSUP",
                    "`match` needs a do-block: `match <x> do case <v> do … end … end` "
                    "(SPEC-002 §239). Without it the cases are loose siblings and a following "
                    "`end` closes the ENCLOSING block — a statement after the match would silently "
                    "leave the loop", m->line);
            return;
        }
    const low_cst_t *arms = m->kids[m->nkids - 1];
    if (arms->kind != LOW_CST_BLOCK) {
        ir_fail(c, "E-IR-UNSUP",
                "`match` needs a do-block: `match <x> do case <v> do … end … end` "
                "(without it the cases are loose siblings and a following `end` closes the "
                "ENCLOSING block — SPEC-002 §239)", m->line);
        return;
    }
    // ★★★ MM10 — **comptime scrutinee 접기**(RFC-0081 B3). scrutinee 가 comptime 상수면(리터럴·
    //   `comptime <expr>`·`config <opt>`) 매칭되는 **arm 하나만** 생성한다(죽은 arm 은 ck 가 여전히
    //   타입검사 — #ifdef 와 다르다). 디스패치 코드 0. 가드·바인딩·복합 패턴이 끼면 접지 않고 정상 하강.
    {
        proven_i64 sc;
        if (ir_scrutinee_fold(m, &sc)) {
            bool any_complex = false;
            for (proven_size_t q = 0; q < arms->nkids && !any_complex; q++) {
                const low_cst_t *f = arms->kids[q];
                if (f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_CASE) continue;
                for (proven_size_t j = 2; j + 1 < f->nkids; j++)   // 가드가 있으면 접기 불가(런타임)
                    if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "when")) { any_complex = true; break; }
            }
            if (!any_complex) {
                for (proven_size_t q = 0; q < arms->nkids; q++) {
                    const low_cst_t *f = arms->kids[q];
                    if (f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_CASE || !is_atom(f->kids[1])) continue;
                    proven_u8str_view_t p1 = f->kids[1]->tok.lex;
                    bool matched = false, simple = (f->nkids == 3);   // 바인딩 없는 bare 패턴만 접는다
                    proven_i64 v;
                    if (veq(p1, "_")) { matched = true; }
                    else if (ir_int_lit(p1, &v)) matched = (sc == v);
                    else if (veq(p1, "true")) matched = (sc == 1);
                    else if (veq(p1, "false")) matched = (sc == 0);
                    else if (f->nkids >= 5 && is_atom(f->kids[2]) && veq(f->kids[2]->tok.lex, "to")) {
                        proven_i64 lo, hi;
                        if (ir_int_lit(f->kids[1]->tok.lex, &lo) && ir_int_lit(f->kids[3]->tok.lex, &hi)) { matched = (sc >= lo && sc <= hi); simple = true; }
                    } else {
                        bool is_or = false;
                        for (proven_size_t j = 2; j + 1 < f->nkids; j++) if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "or")) { is_or = true; break; }
                        if (is_or) {
                            simple = true;
                            for (proven_size_t j = 1; j + 1 < f->nkids; j++) {
                                if (!is_atom(f->kids[j]) || veq(f->kids[j]->tok.lex, "or")) continue;
                                proven_i64 sv;
                                if (ir_int_lit(f->kids[j]->tok.lex, &sv)) { if (sc == sv) matched = true; }
                                else { proven_i64 vi = ir_variant_index(c, f->kids[j]->tok.lex); if (vi >= 0 && sc == vi) matched = true; }
                            }
                        } else {
                            proven_i64 vi = ir_variant_index(c, p1);
                            if (vi >= 0 && !ir_enum_is_payload(c, vi)) matched = (sc == vi);   // bare payloadless 변형
                            else { any_complex = true; break; }   // struct/option/P-BIND/payload → 접지 않음
                        }
                    }
                    if (matched && simple) {
                        ir_block(c, f->kids[f->nkids - 1]);   // ★ 이 arm 하나만 생성
                        c->out->folds++;
                        return;
                    }
                    if (matched && !simple) { any_complex = true; break; }   // 매칭됐으나 바인딩 있음 → 정상 하강
                }
            }
        }
    }

    // D7 — 가르는 값이 맨 지역이면 그 타입(제네릭 열거형의 인스턴스면 갈래의 알맹이 타입이 거기서 온다)
    proven_u8str_view_t mety = { 0 };
    if (m->nkids == 3 && is_atom(m->kids[1])) {
        bool mf_; proven_size_t ms_ = ir_local_find(c, m->kids[1]->tok.lex, &mf_);
        if (mf_) mety = c->locals[ms_].tyname;
    }
    proven_size_t tmp = ir_local_declare(c, proven_u8str_view_from_cstr("$m"), m->line);
    ir_run(c, m->kids, 1, m->nkids - 2);
    ir_emit(c, IRW_STORE, (proven_i64)tmp);
    {   // ★ 2026-11-04 — 가드(`when`)가 없으면 이 지역은 갈래 몸 앞에서만 읽힌다(low_ir_def_t.mtmp)
        bool guard_ = false;
        for (proven_size_t q = 0; q < arms->nkids && !guard_; q++) {
            const low_cst_t *af = arms->kids[q];
            if (af->kind != LOW_CST_FORM) { guard_ = true; break; }
            for (proven_size_t j = 0; j < af->nkids; j++)
                if (is_atom(af->kids[j]) && veq(af->kids[j]->tok.lex, "when")) { guard_ = true; break; }
        }
        if (!guard_ && tmp < 64 && c->mtmp_out) *c->mtmp_out |= 1ull << tmp;
    }

    // ★ MM9-B2 — 크고 조밀한 단순 match 면 점프 테이블로. 아니면(false) 아래 선형 사슬.
    if (ir_match_jumptable(c, arms, tmp, m->line)) return;

    proven_size_t ends[IR_MAXPATCH]; proven_size_t nend = 0;
    for (proven_size_t q = 0; q < arms->nkids && !c->failed; q++) {
        const low_cst_t *f = arms->kids[q];
        // ★★ **`match` 안의 `else` = 나머지 가지**(정본 A.7 · §6.5.4(6) · 결함 #81). 앞선 `case` 가
        //   닫히는 자리에 붙어 **한 겹 더 싸여** 온다(`FORM > FORM > ATOM else`) — 벗겨 내고 본다.
        //   여기서 받지 않으면 문법과 진단문이 함께 권하는 모양이 `E-IR-UNSUP` 으로 떨어진다.
        if (f->kind == LOW_CST_FORM && f->nkids >= 1 && f->kids[0]->kind == LOW_CST_FORM &&
            f->kids[0]->nkids >= 1 && is_atom(f->kids[0]->kids[0]) &&
            f->kids[0]->kids[0]->tok.kw == LOW_KW_ELSE)
            f = f->kids[0];
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && is_atom(f->kids[0]) &&
            f->kids[0]->tok.kw == LOW_KW_ELSE) {
            const low_cst_t *eb = f->kids[f->nkids - 1];
            if (eb->kind != LOW_CST_BLOCK) {
                ir_fail(c, "E-IR-UNSUP", "`else` needs a do-block", m->line); return;
            }
            ir_block(c, eb);                       // 조건 없이 — 나머지를 전부 받는다
            break;                                 // 그 뒤 가지는 없다(검사가 죽은 코드로 문다)
        }
        if (f->kind != LOW_CST_FORM || f->nkids < 3 || !is_atom(f->kids[0]) ||
            f->kids[0]->tok.kw != LOW_KW_CASE || !is_atom(f->kids[1])) {
            ir_fail(c, "E-IR-UNSUP", "malformed case", m->line); return;
        }
        const low_cst_t *cb = f->kids[f->nkids - 1];
        if (cb->kind != LOW_CST_BLOCK) { ir_fail(c, "E-IR-UNSUP", "case needs a do-block", m->line); return; }
        // ★ MM6 — 가드 `when`: 패턴이 맞아도 가드 식이 참이라야 arm 선택. `when` 은 패턴의 끝을
        //   가른다 — 패턴은 [1, pat_end), 가드 식은 [when_idx+1, nkids-1), 블록은 nkids-1.
        proven_size_t when_idx = 0;
        for (proven_size_t j = 2; j + 1 < f->nkids; j++)
            if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "when")) { when_idx = j; break; }
        bool has_guard = (when_idx != 0);
        proven_size_t pat_end = has_guard ? when_idx : (f->nkids - 1);   // 패턴 원자는 [1, pat_end)

        // ── 패턴 검사식을 방출한다(스택에 bool 을 남긴다). `_` 는 is_wild=참(항상 참). ──
        bool is_wild = false;
        proven_i64 bind_vi = -1;   // 단일 변형이면 그 인덱스(페이로드 바인딩용), 아니면 -1
        low_irw_t opt_extract = (low_irw_t)0;   // MM3b: option/result 페이로드 추출 opcode(SOMEVAL/OKVAL/ERRVAL)
        proven_u8str_view_t opt_bind = { 0 };   // MM3b: option/result 바인딩 이름
        low_irw_t nest_ex = (low_irw_t)0;       // MM7: 중첩 — outer 페이로드 추출 opcode
        const low_cst_t *nest_inner = NULL;     // MM7: 중첩 내부 패턴(FORM `(some x)` 또는 atom `none`)
        proven_u8str_view_t orb_field[8], orb_name[8]; proven_size_t n_orb = 0;   // MM5: 페이로드 or 바인딩
        {
            proven_u8str_view_t p1 = f->kids[1]->tok.lex;
            bool is_or = false;
            for (proven_size_t j = 2; j < pat_end; j++)
                if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "or")) { is_or = true; break; }
            if (veq(p1, "_") && pat_end == 2) {          // ── MM1 와일드카드
                is_wild = true;
                ir_emit(c, IRW_CONST, 1);
            } else if (is_or) {                          // ── MM5 or-패턴 (+ 페이로드 or, RFC-0081)
                // 브랜치 = `or` 로 나눈 조각. 각 브랜치 = [헤드, 바인딩...]. 페이로드 or 는 모든
                //   브랜치가 **같은 이름**을 바인딩하고, 각 위치의 **필드 이름이 같아야** 한다(그래야 한
                //   FIELD 로 읽는다). 태그 테스트 = 각 브랜치 변형의 (FIELD $t == vi) 를 OR.
                // ★★★★ **넘치면 거절한다 — 자르지 않는다** (RFC-0077 P1-5 감사, 2026-08-14).
                //   전엔 `nbr < 16` 이 넘친 `or` 가지를 **조용히 버렸다.** 17 번째 변형은 태그
                //   테스트에 안 들어가므로, 그 값이 오면 **아무 가지도 안 맞는다** — 진단 없이
                //   **틀린 코드**가 난다. 자르는 표는 검사만 못 하게 하는 것이 아니라 여기서는
                //   **뜻을 바꾼다.** ⇒ 세고, 넘치면 말한다.
                proven_size_t bs[16]; proven_size_t nbr = 0; bs[nbr++] = 1;
                proven_size_t nor = 0;
                for (proven_size_t j = 1; j < pat_end; j++)
                    if (is_atom(f->kids[j]) && veq(f->kids[j]->tok.lex, "or")) {
                        nor++;
                        if (nbr < 16) bs[nbr++] = j + 1;
                    }
                if (nor + 1 > 16) {
                    ir_fail(c, "E-IR-LIMIT",
                            "this pattern has too many `or` branches (the lowering table holds 16). "
                            "It used to DROP the extras silently — and a dropped branch means the "
                            "value it was meant to match falls through to nothing. Split the arm, or "
                            "match on a narrower shape", f->line);
                    return;
                }
                // 첫 브랜치가 헤드 뒤에 바인딩을 가지면 페이로드 or.
                proven_size_t b0_end = (nbr > 1) ? bs[1] - 1 : pat_end;
                bool payload_or = (b0_end - bs[0]) > 1;
                if (payload_or) {
                    proven_size_t nb = b0_end - bs[0] - 1;   // 바인딩 개수
                    bool first = true;
                    for (proven_size_t b = 0; b < nbr; b++) {
                        proven_size_t st = bs[b];
                        proven_size_t en = (b + 1 < nbr) ? bs[b+1] - 1 : pat_end;
                        if (!is_atom(f->kids[st])) { ir_fail(c, "E-IR-UNSUP", "malformed or-pattern branch", m->line); return; }
                        proven_i64 vi = ir_variant_index(c, f->kids[st]->tok.lex);
                        if (vi < 0 || !ir_enum_is_payload(c, vi)) { ir_fail(c, "E-MATCH-ORBIND", "in a payload or-pattern every branch must name a payload-carrying variant of the same enum (`case add l r or mul l r`) — RFC-0081 MM5", m->line); return; }
                        if ((en - st - 1) != nb || (proven_size_t)c->enum_np[vi] != nb) { ir_fail(c, "E-MATCH-ORBIND", "every branch of a payload or-pattern must bind the SAME number of names, one per payload field (RFC-0081 MM5)", m->line); return; }
                        // 위치별 필드/바인딩 이름 일치 검사 + 첫 브랜치에서 기록.
                        for (proven_size_t k = 0; k < nb; k++) {
                            if (!is_atom(f->kids[st + 1 + k])) { ir_fail(c, "E-IR-UNSUP", "an or-pattern binding must be a name", m->line); return; }
                            proven_u8str_view_t bn = f->kids[st + 1 + k]->tok.lex;
                            proven_u8str_view_t fn = c->enum_pname[vi][k];
                            if (b == 0) { orb_field[k] = fn; orb_name[k] = bn; }
                            else {
                                if (!proven_u8str_view_eq(orb_name[k], bn) || !proven_u8str_view_eq(orb_field[k], fn)) {
                                    ir_fail(c, "E-MATCH-ORBIND", "every branch of a payload or-pattern must bind IDENTICAL names, and the variants' fields must line up by name (`add l r or mul l r`, not `add l r or mul r l`) — RFC-0081 MM5", m->line); return;
                                }
                            }
                        }
                        ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                        ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, (proven_u8str_view_t){ IR_ENUM_TAGF, 2 }));
                        ir_emit(c, IRW_CONST, vi);
                        ir_emit(c, IRW_EQ, 0);
                        if (!first) ir_emit(c, IRW_OR, 0);
                        first = false;
                    }
                    n_orb = nb;   // 바인딩은 brz_pat 뒤에 방출(태그 일치 가지 안에서만)
                } else {
                    bool first = true;
                    for (proven_size_t j = 1; j < pat_end && !c->failed; j++) {
                        if (!is_atom(f->kids[j]) || veq(f->kids[j]->tok.lex, "or")) continue;
                        proven_u8str_view_t sp = f->kids[j]->tok.lex;
                        proven_i64 sv; bool tg = false;
                        if (ir_int_lit(sp, &sv)) { /* 정수 */ }
                        else if (veq(sp, "true")) sv = 1;
                        else if (veq(sp, "false")) sv = 0;
                        else {
                            sv = ir_variant_index(c, sp);
                            if (sv < 0) { ir_fail(c, "E-IR-UNDEF", "an or-pattern branch is not a variant, integer, or bool literal", m->line); return; }
                            if (c->enum_np[sv] > 0) { ir_fail(c, "E-MATCH-ORBIND", "this or-pattern branch names a payload-carrying variant but binds no names — either bind one name per field in EVERY branch (`add l r or mul l r`) or use payloadless variants (RFC-0081 MM5)", m->line); return; }
                            tg = ir_enum_is_payload(c, sv);
                        }
                        ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                        if (tg) ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, (proven_u8str_view_t){ IR_ENUM_TAGF, 2 }));
                        ir_emit(c, IRW_CONST, sv);
                        ir_emit(c, IRW_EQ, 0);
                        if (!first) ir_emit(c, IRW_OR, 0);
                        first = false;
                    }
                }
                if (c->failed) return;
            } else if (pat_end >= 4 && is_atom(f->kids[2]) && is_atom(f->kids[3]) && veq(f->kids[2]->tok.lex, "to")
                       && ir_int_lit(f->kids[1]->tok.lex, &bind_vi)) {   // ── MM4 범위 (bind_vi 는 임시로 lo)
                proven_i64 lo, hi;
                ir_int_lit(f->kids[1]->tok.lex, &lo);
                if (!ir_int_lit(f->kids[3]->tok.lex, &hi)) { ir_fail(c, "E-IR-UNSUP", "range hi must be an integer literal", m->line); return; }
                bind_vi = -1;   // 범위는 바인딩 없음
                ir_emit(c, IRW_LOAD, (proven_i64)tmp); ir_emit(c, IRW_CONST, lo); ir_emit(c, IRW_GE, 0);
                ir_emit(c, IRW_LOAD, (proven_i64)tmp); ir_emit(c, IRW_CONST, hi); ir_emit(c, IRW_LE, 0);
                ir_emit(c, IRW_AND, 0);
            } else if ((veq(p1, "some") || veq(p1, "none") || veq(p1, "ok") || veq(p1, "error")) && !mety_owns(c, mety, p1)) {
                // ── MM3b: option/result 패턴. some/ok/error 는 페이로드를 바인딩할 수 있다.
                //   ★ W-20261116-1135 — 가르는 값이 그 이름의 갈래를 가진 **사용자 열거형**이면 그 갈래다(아래 변형 패턴). 전엔 `enum pk do some v u8 . none . end .`
                //     을 가르면 option 의 꼴로 읽어 실행 중에 «is_some needs an option» 으로 멈췄다(VM · 네이티브 같이 · 검사는 통과).
                ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                if (veq(p1, "some")) { ir_emit(c, IRW_ISSOME, 0); opt_extract = IRW_SOMEVAL; }
                else if (veq(p1, "none")) { ir_emit(c, IRW_ISSOME, 0); ir_emit(c, IRW_NOT, 0); }
                else if (veq(p1, "ok")) { ir_emit(c, IRW_ISOK, 0); opt_extract = IRW_OKVAL; }
                else { ir_emit(c, IRW_ISERR, 0); opt_extract = IRW_ERRVAL; }
                if (opt_extract && pat_end == 3) {
                    const low_cst_t *sub = f->kids[2];
                    const low_cst_t *inner = sub;
                    while (inner && inner->kind == LOW_CST_GROUP && inner->nkids == 1) inner = inner->kids[0];
                    // ★ MM7 — 내부가 **option/result 패턴**이면 중첩이다(`case ok (some x)`·`case ok none`).
                    proven_u8str_view_t iv = { 0 };
                    if (inner && inner->kind == LOW_CST_FORM && inner->nkids >= 1 && is_atom(inner->kids[0])) iv = inner->kids[0]->tok.lex;
                    else if (is_atom(sub)) iv = sub->tok.lex;
                    // ★★★★ **`case error <갈래>` 의 이름은 갈래다** (결함 노트 #52, 2026-09-16).
                    //   그전에는 여기서 **무조건 묶음 이름**으로 읽었다 — `case error not_digit .` 이
                    //   «어떤 오류든» 을 받았고, `ok` 와 그것 둘만 적은 `match` 가 망라로 통과했으며,
                    //   실제 오류가 `empty` 여도 `not_digit` 가지가 돌았다. 갈래 이름을 적었는데
                    //   **다른 갈래가 그 가지로 들어오는 것**은 §6.6(7)(맨 이름은 언제나 갈래다)이
                    //   `match` 전체에 대해 이미 정한 규율의 정반대다. ⇒ 선언된 갈래면 **갈래**로,
                    //   아니면 그대로 묶음 이름으로 읽는다(오류 값을 통째로 받는 자리는 남는다).
                    bool inner_optres = iv.size && (veq(iv, "some") || veq(iv, "none") || veq(iv, "ok") || veq(iv, "error"));
                    bool inner_variant = !inner_optres && iv.size && is_atom(sub) &&
                                         ir_variant_index(c, iv) >= 0;
                    if (inner_optres || inner_variant) {
                        nest_ex = opt_extract;   // outer 페이로드를 꺼내 내부를 매칭
                        nest_inner = (inner && inner->kind == LOW_CST_FORM) ? inner : sub;
                        opt_extract = (low_irw_t)0;   // outer 자체는 이름 바인딩 안 함(내부가 매칭)
                    } else if (is_atom(sub)) {
                        opt_bind = sub->tok.lex;      // 평범한 페이로드 바인딩(MM3b)
                    } else {
                        ir_fail(c, "E-IR-UNSUP", "an option/result payload here is matched by a name or a nested option/result pattern (`case ok v` / `case ok (some x)`) — RFC-0081 MM7", m->line);
                        return;
                    }
                } else if (opt_extract && pat_end != 2) {
                    ir_fail(c, "E-MATCH-ARITY", "an option/result pattern binds at most one payload name (`case some x` / `case ok v` / `case error e`) — RFC-0081 MM3b", m->line);
                    return;
                }
            } else {                                     // ── MM2 리터럴 / MM3 변형(+바인딩) / P-BIND
                proven_i64 vi = 0;
                if (ir_int_lit(p1, &vi)) {                // 정수 리터럴
                    ir_emit(c, IRW_LOAD, (proven_i64)tmp); ir_emit(c, IRW_CONST, vi); ir_emit(c, IRW_EQ, 0);
                } else if (veq(p1, "true") || veq(p1, "false")) {
                    ir_emit(c, IRW_LOAD, (proven_i64)tmp); ir_emit(c, IRW_CONST, veq(p1, "true") ? 1 : 0); ir_emit(c, IRW_EQ, 0);
                } else {
                    vi = ir_variant_index(c, p1);
                    if (vi >= 0) {                        // 변형 패턴
                        bool tagged = ir_enum_is_payload(c, vi);
                        ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                        if (tagged) ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, (proven_u8str_view_t){ IR_ENUM_TAGF, 2 }));
                        ir_emit(c, IRW_CONST, vi);
                        ir_emit(c, IRW_EQ, 0);
                        bind_vi = ir_variant_index_ty(c, mety, p1);   // D7 — 알맹이의 타입은 가르는 값의 타입이 말한다
                    } else if (pat_end == 2) {            // ★ P-BIND (RFC-0020 P-BIND): 변형/리터럴이
                        //   아닌 **한 이름** = scrutinee 전체를 그 이름에 바인딩(항상 매칭). 가드가 흔히 쓴다
                        //   (`case y when gt y 100`). catch-all 이므로 is_wild.
                        is_wild = true;
                        proven_size_t bslot = ir_local_declare(c, p1, m->line);
                        ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                        ir_emit(c, IRW_STORE, (proven_i64)bslot);
                        ir_emit(c, IRW_CONST, 1);         // 항상 참
                    } else {
                        // ★ MM8 — struct 패턴 `case point x a y b .`(평평한 필드/이름 쌍, 사용자 결정
                        //   2026-07-25). 구조체는 태그가 없어 **항상 매칭**(destructure)이다. 페이로드 enum
                        //   레이아웃(`$t` 필드)은 struct 로 등록돼 있으나 그건 변형 타입이라 제외한다.
                        bool sf; proven_size_t si = ir_struct_find(c->out, p1, &sf);
                        bool is_plain_struct = sf && !(c->out->structs[si].nf > 0 &&
                            c->out->structs[si].f[0].name.size == 2 && c->out->structs[si].f[0].name.ptr[0] == '$');
                        if (is_plain_struct) {
                            if ((pat_end - 2) % 2 != 0) { ir_fail(c, "E-MATCH-ARITY", "a struct pattern binds FIELD/NAME pairs: `case point x a y b .` — an odd number of names is malformed (RFC-0081 MM8)", m->line); return; }
                            is_wild = true;   // 구조체는 항상 매칭 = catch-all
                            for (proven_size_t j = 2; j + 1 < pat_end; j += 2) {
                                if (!is_atom(f->kids[j]) || !is_atom(f->kids[j + 1])) { ir_fail(c, "E-IR-UNSUP", "struct-pattern field/name must be names", m->line); return; }
                                proven_u8str_view_t nm = f->kids[j + 1]->tok.lex;
                                if (veq(nm, "_")) continue;   // 무시 필드
                                proven_size_t bslot = ir_local_declare(c, nm, m->line);
                                proven_size_t fi2 = si < c->out->nstructs ? 0 : 0; (void)fi2;
                                for (proven_size_t z = 0; z < c->out->structs[si].nf; z++)
                                    if (proven_u8str_view_eq(c->out->structs[si].f[z].name, f->kids[j]->tok.lex) && c->out->structs[si].f[z].sidx >= 0)
                                        c->locals[bslot].tyname = c->out->structs[c->out->structs[si].f[z].sidx].name;
                                ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, f->kids[j]->tok.lex));
                                ir_emit(c, IRW_STORE, (proven_i64)bslot);
                            }
                            ir_emit(c, IRW_CONST, 1);   // 항상 참
                        } else {
                            ir_fail(c, "E-IR-UNDEF", "case names something that is not an enum variant, an integer, a bool literal, a struct, or a single binding name", m->line);
                            return;
                        }
                    }
                }
            }
        }
        proven_size_t brz_pat = ir_emit(c, IRW_BRZ, 0);   // 패턴 불일치 → 다음 arm

        // ── MM7 중첩: outer 가 맞은 이 가지에서 outer 페이로드를 꺼내(안전) 내부 패턴을 **순차** 매칭한다.
        //   (eager AND 는 error 에서 OKVAL 을 실행해 panic 하므로 단락분기여야 한다.) 내부 불일치 →
        //   brz_nested 로 다음 arm. option/result 한 겹만(RFC-0081 MM7). ──
        proven_size_t brz_nested = 0; bool has_nested = false;
        if (nest_ex) {
            proven_size_t t2 = ir_local_declare(c, proven_u8str_view_from_cstr("$mn"), m->line);
            ir_emit(c, IRW_LOAD, (proven_i64)tmp);
            ir_emit(c, nest_ex, 0);
            ir_emit(c, IRW_STORE, (proven_i64)t2);
            // 내부 변형·바인딩 뽑기
            proven_u8str_view_t iv; proven_u8str_view_t ibind = { 0 };
            if (nest_inner->kind == LOW_CST_FORM) {
                iv = nest_inner->kids[0]->tok.lex;
                if (nest_inner->nkids >= 2 && is_atom(nest_inner->kids[1])) ibind = nest_inner->kids[1]->tok.lex;
            } else iv = nest_inner->tok.lex;
            low_irw_t iextract = (low_irw_t)0;
            proven_i64 ivi = (veq(iv, "some") || veq(iv, "none") || veq(iv, "ok") || veq(iv, "error"))
                             ? -1 : ir_variant_index(c, iv);
            ir_emit(c, IRW_LOAD, (proven_i64)t2);
            if (ivi >= 0) {                                  // ★ 안쪽이 **열거 갈래** — 꼬리표를 견준다
                if (ir_enum_is_payload(c, ivi))
                    ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, (proven_u8str_view_t){ IR_ENUM_TAGF, 2 }));
                ir_emit(c, IRW_CONST, ivi);
                ir_emit(c, IRW_EQ, 0);
            }
            else if (veq(iv, "some")) { ir_emit(c, IRW_ISSOME, 0); iextract = IRW_SOMEVAL; }
            else if (veq(iv, "none")) { ir_emit(c, IRW_ISSOME, 0); ir_emit(c, IRW_NOT, 0); }
            else if (veq(iv, "ok")) { ir_emit(c, IRW_ISOK, 0); iextract = IRW_OKVAL; }
            else { ir_emit(c, IRW_ISERR, 0); iextract = IRW_ERRVAL; }
            brz_nested = ir_emit(c, IRW_BRZ, 0); has_nested = true;
            if (iextract && ibind.size && !veq(ibind, "_")) {
                proven_size_t ibslot = ir_local_declare(c, ibind, m->line);
                ir_emit(c, IRW_LOAD, (proven_i64)t2);
                ir_emit(c, iextract, 0);
                ir_emit(c, IRW_STORE, (proven_i64)ibslot);
            }
        }
        // ── MM5 페이로드 or 바인딩: 태그가 맞은 이 가지에서 공유 필드를 이름에 묶는다. ──
        for (proven_size_t k = 0; k < n_orb; k++) {
            proven_size_t bslot = ir_local_declare(c, orb_name[k], m->line);
            ir_emit(c, IRW_LOAD, (proven_i64)tmp);
            ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, orb_field[k]));
            ir_emit(c, IRW_STORE, (proven_i64)bslot);
        }
        // ── MM3b option/result 바인딩: 매칭된 이 가지에서 payload 를 추출해 이름에 묶는다. ──
        if (opt_extract && opt_bind.size) {
            proven_size_t obslot = ir_local_declare(c, opt_bind, m->line);
            ir_emit(c, IRW_LOAD, (proven_i64)tmp);
            ir_emit(c, opt_extract, 0);
            ir_emit(c, IRW_STORE, (proven_i64)obslot);
        }
        // ── MM3 페이로드 바인딩 (단일 변형 패턴에 한함): 태그가 맞은 이 가지 안에서만.
        //   nbind = 패턴 원자 중 변형 이름 뒤의 것들 = [2, pat_end). 변형 패턴에만 의미가 있다. ──
        proven_size_t nbind = (pat_end >= 2) ? pat_end - 2 : 0;
        if (bind_vi >= 0 && nbind > 0) {
            proven_u8 np = c->enum_np[bind_vi];
            if (nbind != (proven_size_t)np) {
                ir_fail(c, "E-MATCH-ARITY",
                        "this `case` binds a different number of names than the variant has payload "
                        "fields — bind exactly one name per field, in order (RFC-0081 MM3). Use `_` "
                        "in a field position you do not need (MM8), or drop the bindings to match the "
                        "tag only", m->line);
                return;
            }
            for (proven_size_t j = 0; j < nbind; j++) {
                if (!is_atom(f->kids[2 + j])) { ir_fail(c, "E-IR-UNSUP", "a payload binding must be a name", m->line); return; }
                proven_u8str_view_t bn = f->kids[2 + j]->tok.lex;
                proven_size_t bslot = ir_local_declare(c, bn, m->line);
                c->locals[bslot].tyname = c->enum_pty[bind_vi][j];
                c->locals[bslot].cname = c->enum_pty[bind_vi][j];                       // RFC-0148 S2 — 갈래가 꺼낸 값도 선언 타입을 안다
                c->locals[bslot].ty = ity_of_word_c(c, c->enum_pty[bind_vi][j]);
                ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, c->enum_pname[bind_vi][j]));
                ir_tset_top(c, c->enum_pty[bind_vi][j]);
                ir_emit(c, IRW_STORE, (proven_i64)bslot);
            }
        }

        // ── MM6 가드: 패턴이 맞아도 가드 식이 참이라야 arm 진입. 거짓이면 다음 arm 으로. ──
        proven_size_t brz_guard = 0;
        if (has_guard) {
            proven_size_t gcount = (f->nkids - 1) - (when_idx + 1);   // 가드 식 원자 수
            if (gcount == 0) { ir_fail(c, "E-IR-UNSUP", "`when` needs a guard expression: `case p when <cond> do…end`", m->line); return; }
            ir_run(c, f->kids, when_idx + 1, gcount);
            brz_guard = ir_emit(c, IRW_BRZ, 0);
        }

        ir_block(c, cb);
        if (nend < IR_MAXPATCH) ends[nend++] = ir_emit(c, IRW_BR, 0);
        ir_at(c, brz_pat)->a = (proven_i64)c->code.len;
        if (has_nested) ir_at(c, brz_nested)->a = (proven_i64)c->code.len;
        if (has_guard) ir_at(c, brz_guard)->a = (proven_i64)c->code.len;
        // ★ 가드 없는 `_` 는 진짜 catch-all — 이후 arm 은 도달불가라 하강을 멈춘다. 가드 있으면 계속.
        if (is_wild && !has_guard) break;
    }
    for (proven_size_t q = 0; q < nend; q++) ir_at(c, ends[q])->a = (proven_i64)c->code.len;
    // ★ MM9/B1 — **비용 가시**: 이 match 의 순차 검사 상한(선형 사슬 = arm 수)을 센다.
    //   결정트리(B2)가 아직이라 최악은 선형이다 — 그 비용을 **도구가 말한다**(Rust 는 안 한다).
    {
        proven_size_t narm = 0;
        for (proven_size_t q = 0; q < arms->nkids; q++) {
            const low_cst_t *a = arms->kids[q];
            if (a->kind == LOW_CST_FORM && a->nkids >= 1 && is_atom(a->kids[0]) && a->kids[0]->tok.kw == LOW_KW_CASE) narm++;
        }
        c->out->match_sites++;
        c->out->match_arms += narm;
        if (narm > c->out->match_worst) c->out->match_worst = narm;
    }
}

static proven_size_t ir_asm_stmt(ir_ctx_t *c, const low_cst_t *blk, proven_size_t i);

static bool ir_asm_clause(ir_ctx_t *c, low_ir_asm_t *a, const low_cst_t *f,
                          proven_size_t s, proven_size_t e) {
    if (s >= e) { ir_fail(c, "E-ASM-TARGET", "an `asm` clause must name its instruction set "
                          "(`asm x86_64 …`) — assembly is NOT portable, and the tool will not "
                          "pretend it is", f->line); return false; }
    a->target = f->kids[s]->tok.lex;

    // ★★★ **asm 절의 이름은 빌드 타깃이고, 그것이 대조된다** (RFC-0041, 2026-08-02 수리).
    //
    //   그전까지 이 이름은 **아무도 안 읽었다.** 뒤끝의 판정이 `low_ir_target()` 이 아니라
    //   문자열 `"x86_64"` 를 **하드코딩**하고 있었고, 그래서 정확히 거꾸로 굴렀다:
    //     · `--target cortex_m` + `asm thumb`  → **거절**(그리고 진단이 *"this build targets
    //       x86_64"* 라고 **거짓을 말했다**) ⇒ 유일한 프리스탠딩 타깃에서 asm 이 **쓸 수 없었다**.
    //     · `--target cortex_m` + `asm x86_64` → **통과**, x86 명령이 ARM 프리스탠딩 빌드에 실렸다.
    //   ☞ 그래서 RFC-0042 §8-4 의 `wfi` 를 쓸 수 없었다. 대표 프로그램이 또 벽을 찾아냈다.
    //
    //   ★ 그리고 판정을 **여기(검사 단계)** 로 올린다: 뒤끝에서만 잡으면 `--check` 가 초록인데
    //     방출이 실패한다 — `E-CAP-NOHOST` 가 고쳤던 바로 그 거짓말이다. 덤으로, 방출이
    //     시작조차 안 하므로 **반쯤 쓰인 C 파일**도 남지 않는다.
    //   ★★ 어휘를 둘로 두지 않는다: ISA 이름표를 따로 만들면 타깃 표와 **갈린다**(교훈 7).
    //      `asm` 이 이름하는 것은 **타깃 표의 이름**이고, 표가 그 권위다.
    if (!low_ir_target_known(a->target)) {
        ir_fail(c, "E-ASM-TARGET-UNKNOWN",
                "this `asm` clause names something that is not a build target. The names are a "
                "CLOSED set — the target table is the authority (x86_64 · arm64 · cortex_m · cortex_m0 · "
                "riscv64 · mips_be · win64 · cheriot · atmega328p · atmega2560 · atmega32u4 · atmega4809 · word16 — `lowentc --targets`). A name outside it matches NO build, so the op would be "
                "silently dropped or silently mis-built; both are what this RFC exists to prevent",
                f->line);
        return false;
    }
    if (!proven_u8str_view_eq(a->target, proven_u8str_view_from_cstr(low_ir_target()->name))) {
        ir_fail(c, "E-ASM-TARGET",
                "this op's body is assembly for a DIFFERENT target than the one being built. "
                "Assembly is not portable and the tool will not pretend it is: it will neither "
                "drop the op (it would silently do nothing) nor emit it (the assembler would be "
                "handed instructions for another machine). Give the op a portable body, or build "
                "for that target with `--target`", f->line);
        return false;
    }

    // 피연산자: `reg a` = **입력**(값을 레지스터에 싣는다) · `out reg r` = **출력**.
    // ★ `in` 은 **쓸 수 없다** — 이 언어가 **이미 버린 낱말**이다(중위 접근 `b in a`).
    //   버린 철자를 새 뜻으로 되살리면 그것이 곧 동의어이자 함정이다(§2.5).
    for (proven_size_t i = s + 1; i < e; ) {
        proven_u8str_view_t w = f->kids[i]->tok.lex;
        if (veq(w, "clobber")) {
            i++;
            while (i < e && !veq(f->kids[i]->tok.lex, "options")) {
                if (a->nclob < 8) a->clob[a->nclob++] = f->kids[i]->tok.lex;
                i++;
            }
            continue;
        }
        if (veq(w, "options")) {
            i++;
            while (i < e && !veq(f->kids[i]->tok.lex, "clobber")) {
                if (a->nopt < 8) a->opt[a->nopt++] = f->kids[i]->tok.lex;
                i++;
            }
            continue;
        }
        bool is_out = veq(w, "out");
        proven_size_t rp = is_out ? i + 1 : i;
        if (rp + 1 >= e) {
            ir_fail(c, "E-ASM-OPERAND", "an asm operand is `<reg> <name>` (an input) or "
                    "`out <reg> <name>` (the result) — a register with nothing in it says nothing",
                    f->line);
            return false;
        }
        if (a->nops >= 8) { ir_fail(c, "E-IR-UNSUP", "too many asm operands", f->line); return false; }
        low_ir_asmop_t *o = &a->ops[a->nops++];
        o->reg = f->kids[rp]->tok.lex;
        o->name = f->kids[rp + 1]->tok.lex;
        o->is_out = is_out;
        o->slot = -1;
        if (!is_out) {
            bool found = false;
            proven_size_t sl = ir_local_find(c, o->name, &found);
            if (!found) {
                // ★ 진단이 정확해야 한다: 이건 "모르는 이름" 이 아니라 **asm 입력이 아무 값에도
                //   안 묶였다** 는 것이다. 그 레지스터에는 **무엇이든** 들어 있을 수 있다.
                ir_fail(c, "E-ASM-BIND", "this asm input names something that is not a parameter or "
                        "a local — an input operand must BE a value; otherwise the register holds "
                        "whatever happened to be there", f->line);
                return false;
            }
            o->slot = (proven_i16)sl;
        }
        i = rp + 2;
    }
    return true;
}

static const low_cst_t *ir_asm_textlit(const low_cst_t *nd) {
    while (nd && nd->kind == LOW_CST_FORM && nd->nkids == 1) nd = nd->kids[0];
    if (nd && nd->kind == LOW_CST_ATOM && nd->tok.kind == LOW_TOK_TEXTLIT) return nd;
    return NULL;
}

static void ir_asm_tmpl_check(ir_ctx_t *c, low_ir_asm_t *a, proven_u32 line) {
    bool used[8] = { 0 };
    for (proven_size_t i = 0; a->tmpl.size && i + 1 < a->tmpl.size; i++) {
        if (a->tmpl.ptr[i] != (proven_byte_t)'{') continue;
        if (a->tmpl.ptr[i + 1] == (proven_byte_t)'{') { i++; continue; }   // `{{` = 리터럴 중괄호
        proven_size_t j = i + 1;
        while (j < a->tmpl.size && a->tmpl.ptr[j] != (proven_byte_t)'}') j++;
        if (j >= a->tmpl.size) break;
        proven_u8str_view_t nm = { a->tmpl.ptr + i + 1, j - i - 1 };
        bool hit = false;
        for (proven_size_t k = 0; k < a->nops; k++)
            if (proven_u8str_view_eq(nm, a->ops[k].name)) { used[k] = true; hit = true; }
        if (!hit)
            ir_fail(c, "E-ASM-UNBOUND", "the template names an operand the `asm` clause never "
                    "declared — the assembler would either reject it or, worse, read WHATEVER "
                    "register happens to be there", line);
        i = j;
    }
    for (proven_size_t k = 0; k < a->nops; k++)
        if (!used[k])
            ir_fail(c, "E-ASM-UNUSED", "this operand is declared and the template never uses it. "
                    "It burns a register and it says something the assembly does not do — "
                    "unchecked redundancy rots into a lie (PRINCIPLES.md §0)", line);
}

// ★ 텍스트 리터럴 하나를 꺼낸다(한 겹 폼으로 감싸여 올 수 있다).
/* ir_asm_textlit — ir_asm_stmt 와 한 덩어리라 low_ir.c 로 함께 되돌렸다 */


// ★★★ **op 의 몸이 통째로 asm 인 경우** (RFC-0041 D2) — `asm` 이 op 의 **절**로 왔다.
bool ir_asm_lower(ir_ctx_t *c, const low_cst_t *f, const low_cst_t *body, low_ir_t *ir) {
    // `asm` 절 구간 찾기
    proven_size_t s = 0, e = 0;
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (f->kids[i]->kind != LOW_CST_ATOM) continue;
        if (!veq(f->kids[i]->tok.lex, "asm")) continue;
        if (!low_is_clause_word(f->kids[i]->tok.lex)) continue;
        s = i + 1; e = s;
        while (e < f->nkids && f->kids[e]->kind == LOW_CST_ATOM &&
               !low_is_clause_word(f->kids[e]->tok.lex)) e++;
        break;
    }
    if (s == 0) return false;
    if (ir->nasms >= 32) { ir_fail(c, "E-IR-UNSUP", "too many asm blocks", f->line); return true; }
    low_ir_asm_t *a = &ir->asms[ir->nasms];
    memset(a, 0, sizeof(*a));
    a->line = f->line;

    if (!ir_asm_clause(c, a, f, s, e)) return true;

    // 몸 = **텍스트 리터럴 하나**. 그것이 템플릿이다(RFC-0041 D2).
    const low_cst_t *t = NULL;
    if (body) for (proven_size_t i = 0; i < body->nkids; i++)
        if ((t = ir_asm_textlit(body->kids[i])) != NULL) break;
    if (!t) {
        ir_fail(c, "E-ASM-BODY", "the body of an asm op IS the assembly: one text literal "
                "(`text ASM … ASM`). There is nothing else it could be — the compiler does not "
                "mix machine instructions with lowered code", f->line);
        return true;
    }
    a->tmpl = t->tok.lex;
    ir_asm_tmpl_check(c, a, f->line);

    ir_emit(c, IRW_ASM, (proven_i64)ir->nasms);
    ir_emit(c, IRW_RET, 0);
    ir->nasms++;
    return true;
}

/* ir_asm_stmt — **하강이지 분석이 아니다.** 구획 주석이 그은 선 안에 섞여 있었으나
   책임으로 보면 `low_ir.c` 쪽이라 되돌렸다 (WO-0164). ☞ 구획 표지가 곧 책임은 아니다. */



// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **구성 = 손잡이의 선언 + 그 값의 해결** (RFC-0036 D5)
//
//   `build option smp bool default on .`          — 손잡이를 **선언한다**
//   `build option hz choice 100 250 . default 250 . depends smp .`
//   `lowent.config`(생성물) 가 값을 고르고, `config smp` 가 그것을 **comptime 상수**로 읽는다.
//
//   ★ 그러면 꺼진 옵션의 코드는 **생성물에서 사라진다**(접기). 그런데 `#ifdef` 와 달리
//     **두 가지 모두 파싱·타입 검사를 받는다** — 꺼진 가지가 썩지 않는다.

// ★ 이 단위가 낱말 하나를 **어디서든** 쓰는가 — 컴파일러가 아는 타입을 *쓰는 단위에만*
//   등록하려고 쓴다. 토큰을 훑을 뿐이라 값이 싸고, 틀려도 안전한 쪽(등록 안 함)이 아니라
//   **넉넉한 쪽**(등록)으로 틀린다: 주석·문자열에 그 낱말이 있어도 구조체 하나가 늘 뿐이다.
static bool ir_unit_mentions_node(const low_cst_t *n, const char *w) {
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM && veq(n->tok.lex, w)) return true;
    if (n->kind == LOW_CST_FORM && veq(n->tok.lex, w)) return true;
    for (proven_size_t i = 0; i < n->nkids; i++)
        if (ir_unit_mentions_node(n->kids[i], w)) return true;
    return false;
}
bool ir_unit_mentions(const low_parse_result_t *pr, const char *w) {
    for (proven_size_t i = 0; i < pr->nforms; i++)
        if (ir_unit_mentions_node(pr->forms[i], w)) return true;
    return false;
}

// ★ X-0082 — 몸이 이름 `nm`(구조체 값)의 **안쪽에 쓰는가**: `set (field nm …)` · `set (index (field nm f) i)` ·
//   `let|var v be mut … (field nm f)`(쓸 수 있는 보기). 이름을 통째로 바꾸는 `set nm …` 은 안쪽 쓰기가 아니다.
static const low_cst_t *ipw_unwrap(const low_cst_t *n) { while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0]; return n; }
static bool ipw_field_of(const low_cst_t *n, proven_u8str_view_t nm) {
    n = ipw_unwrap(n);
    return n && n->kind == LOW_CST_FORM && n->nkids >= 3 && is_atom(n->kids[0]) && veq(n->kids[0]->tok.lex, "field") &&
           is_atom(n->kids[1]) && proven_u8str_view_eq(n->kids[1]->tok.lex, nm);
}
static bool ipw_arr(const low_ir_struct_t *sd, const low_cst_t *fname) {
    if (!sd || !is_atom(fname)) return false;
    for (proven_size_t z = 0; z < sd->nf; z++) if (sd->f[z].arrn && proven_u8str_view_eq(sd->f[z].name, fname->tok.lex)) return true;
    return false;
}
// ★★★ 2026-11-24 (W-20261124-2235) — C 가 돌려주는 구조체가 경계를 건널 수 있나(§6.9.2 (4c) — 바이트 배치가 있는 struct).
//   칸이 모두 크기 있는 수 · 그런 수의 배열 · 그런 struct 여야 한다. C 구조체로 나가지 않는 것은 거절한다.
bool ir_sret_ok(const low_ir_t *ir, proven_size_t si, int depth) {
    if (si >= ir->nstructs || depth > 8) return false;
    const low_ir_struct_t *S = &ir->structs[si];
    if (!S->viewable || S->is_mmio || S->is_actor_state || S->is_shadow || S->nf == 0) return false;
    if (low_ir_struct_has_enumlayout(ir, si)) return false;
    for (proven_size_t z = 0; z < S->nf; z++) {
        if (S->f[z].size == 16 && !S->f[z].arrn) return false;              // 128 비트 칸(§6.2.2 (3b-2))
        if (S->f[z].sidx >= 0 && !S->f[z].arrn && !ir_sret_ok(ir, (proven_size_t)S->f[z].sidx, depth + 1)) return false;
    }
    return true;
}
// 태그 경로의 레코드는 `make` 자리의 칸 순서로 산다 — 단위가 그 구조체를 한 번도 짓지 않으면 자리가 없다. C 가 돌려준 값을
//   되지을 자리를 (안쪽 구조체까지) 하나씩 적어 둔다(칸 순서 = 구조체 순서 · 매개변수를 베끼는 자리와 같은 꼴). 자리가 모자라면 false.
bool ir_sret_make(low_ir_t *ir, proven_size_t si, int depth) {
    const low_ir_struct_t *S = &ir->structs[si];
    for (proven_size_t z = 0; z < S->nf; z++)
        if (S->f[z].sidx >= 0 && !S->f[z].arrn && !ir_sret_make(ir, (proven_size_t)S->f[z].sidx, depth + 1)) return false;
    for (proven_size_t m = 0; m < ir->nmakes; m++)
        if (proven_u8str_view_eq(ir->makes[m].type_name, S->name) && ir->makes[m].nfields == S->nf) return true;
    if (!ir_room_makes(ir)) return false;
    low_ir_make_t mk2 = { .type_name = S->name, .nfields = 0 };
    for (proven_size_t z = 0; z < S->nf; z++) if (!ir_mk_add(ir, &mk2, S->f[z].name)) return false;
    ir->makes[ir->nmakes++] = mk2;
    return true;
}
bool ir_param_written(const low_cst_t *nd, proven_u8str_view_t nm, const low_ir_struct_t *sd) {
    if (!nd || nd->kind == LOW_CST_ATOM) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && is_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_SET) {
        const low_cst_t *pl = ipw_unwrap(nd->kids[1]);
        if (ipw_field_of(pl, nm)) {                          // 칸 쓰기 — 끝이 번호면 그 앞 칸의 원소 쓰기(배열 칸일 때만 레코드 쓰기)
            const low_cst_t *last = pl->kids[pl->nkids - 1];
            if (!(is_atom(last) && last->tok.kind == LOW_TOK_NUMBER)) return true;
            if (pl->nkids >= 4 && ipw_arr(sd, pl->kids[pl->nkids - 2])) return true;
        }
        if (pl && pl->kind == LOW_CST_FORM && pl->nkids == 3 && is_atom(pl->kids[0]) && veq(pl->kids[0]->tok.lex, "idx") &&
            ipw_field_of(pl->kids[1], nm) && ipw_arr(sd, ipw_unwrap(pl->kids[1])->kids[2])) return true;
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && is_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR)) {
        bool mutw = false; proven_size_t be = nd->nkids;
        for (proven_size_t z = 2; z < nd->nkids; z++) {
            if (is_atom(nd->kids[z]) && nd->kids[z]->tok.kw == LOW_KW_BE) { be = z; break; }
            if (is_atom(nd->kids[z]) && (veq(nd->kids[z]->tok.lex, "mut") || veq(nd->kids[z]->tok.lex, "mut_ref"))) mutw = true;
        }
        if (mutw && be + 2 == nd->nkids && ipw_field_of(nd->kids[be + 1], nm) && ipw_arr(sd, ipw_unwrap(nd->kids[be + 1])->kids[2])) return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ir_param_written(nd->kids[i], nm, sd)) return true;
    return false;
}
// ★ RFC-0147 §7.2 — 칸의 타입이 스칼라 **별칭**(`type small u8 .` · `newtype id u32 .` · 별칭의 별칭)이면 그 바탕의 폭을 준다.
//   구조체는 별칭이 표에 오르기 전에 읽히고 선언 차례도 정해져 있지 않으므로, 여기서는 표가 아니라 선언을 직접 훑는다.
//   전에는 이런 칸의 크기가 0 이 되어 «바이트 표현이 없는 칸» 으로 남았고, 네이티브와 VM 이 다른 답을 냈다.
ityp_t ir_scan_scalar_alias(const low_parse_result_t *pr, proven_u8str_view_t w) {
    for (int hop = 0; hop < 8; hop++) {
        const low_cst_t *d = NULL;
        for (proven_size_t i = 0; i < pr->nforms && !d; i++) {
            const low_cst_t *f = pr->forms[i];
            if (f && f->kind == LOW_CST_FORM && f->nkids >= 3 && is_atom(f->kids[0]) && is_atom(f->kids[1]) &&
                (f->kids[0]->tok.kw == LOW_KW_TYPE || f->kids[0]->tok.kw == LOW_KW_NEWTYPE) &&
                proven_u8str_view_eq(f->kids[1]->tok.lex, w)) d = f;
        }
        if (!d) return ITY_UNK;
        ityp_t t = ity_of_decl_c(NULL, d, 2, d->nkids);
        if (t.known) return t;
        if (d->nkids != 3 || !is_atom(d->kids[2])) return ITY_UNK;
        w = d->kids[2]->tok.lex;
    }
    return ITY_UNK;
}

// ★★★ **쓰는 조각이 다른 조각과 겹치면 멈춘다** (REQ-0036 · W-20261104-0013, 소유자 결정 «실행 중에 겹침 검사» 2026-11-04).
//   정본 §8.12(6) 은 같은 저장소를 쓰는 자리 둘에 넘기는 것을, (7) 은 쓰는 자리와 읽는 자리에 함께 넘기는 것을(`inplace` 로
//   허락한 짝의 같은 구간만 빼고) 막는다. 검사층은 구간의 끝이 상수일 때만 가른다((7b)) — `two (subslice s 0 k) (subslice s 0 k)`
//   는 검사를 지났고, 뒤 쓰기가 앞 쓰기를 덮었다(VM · native 모두).
//   ⇒ op 입구에서 슬라이스·뷰 매개변수의 짝마다(적어도 한쪽이 `mut`) 두 조각의 바이트 자리를 견준다. 부르는 쪽이 아니라 불린
//     op 이 견주므로, 별칭 · 이름 · 식 어느 모양으로 잘라 넘겼든 같다. 읽기 둘은 견주지 않는다(읽는 이 여럿은 된다).
//   ☞ 겹치지 않으면 지나기만 한다 — 답은 그대로다. 비용은 짝마다 비교 몇 번이다.
void ir_excl_entry(ir_ctx_t *c, const low_cst_t *f) {
    low_op_header_t h = low_op_header(f);
    if (h.too_many) return;
    proven_size_t slot[LOW_HDR_MAXP]; bool sl[LOW_HDR_MAXP];
    for (proven_size_t i = 0; i < h.np; i++) {
        const low_param_t *pp = &h.p[i];
        sl[i] = false;
        if (pp->is_comptime || pp->is_uptr || pp->core >= f->nkids) continue;
        const low_cst_t *cw = f->kids[pp->core];
        if (!(pp->is_view || (is_atom(cw) && veq(cw->tok.lex, "slice")))) continue;
        bool found; proven_size_t li = ir_local_find(c, pp->name, &found);
        if (!found) continue;
        slot[i] = li; sl[i] = true;
    }
    for (proven_size_t i = 0; i < h.np; i++) {
        if (!sl[i]) continue;
        for (proven_size_t j = i + 1; j < h.np; j++) {
            bool is_disj = false;
            for (proven_size_t q = 2; q + 2 < f->nkids; q++) {
                if (f->kids[q]->kind == LOW_CST_BLOCK) break;
                if (is_atom(f->kids[q]) && veq(f->kids[q]->tok.lex, "disjoint") &&
                    is_atom(f->kids[q + 1]) && is_atom(f->kids[q + 2])) {
                    proven_u8str_view_t x = f->kids[q + 1]->tok.lex, y = f->kids[q + 2]->tok.lex;
                    if ((proven_u8str_view_eq(x, h.p[i].name) && proven_u8str_view_eq(y, h.p[j].name)) ||
                        (proven_u8str_view_eq(x, h.p[j].name) && proven_u8str_view_eq(y, h.p[i].name))) {
                        is_disj = true; break;
                    }
                }
            }
            if (!sl[j] || (!is_disj && !h.p[i].is_mut && !h.p[j].is_mut)) continue;
            int mode = IR_XCHK_WW;
            if (!is_disj && !(h.p[i].is_mut && h.p[j].is_mut)) {
                proven_u8str_view_t w = h.p[i].is_mut ? h.p[i].name : h.p[j].name, r = h.p[i].is_mut ? h.p[j].name : h.p[i].name;
                mode = IR_XCHK_WR;
                for (proven_size_t q = 0; q + 2 < f->nkids; q++) {
                    if (f->kids[q]->kind == LOW_CST_BLOCK) break;
                    if (is_atom(f->kids[q]) && veq(f->kids[q]->tok.lex, "inplace") && is_atom(f->kids[q + 1]) && is_atom(f->kids[q + 2]) &&
                        proven_u8str_view_eq(f->kids[q + 1]->tok.lex, w) && proven_u8str_view_eq(f->kids[q + 2]->tok.lex, r)) { mode = IR_XCHK_IN; break; }
                }
            }
            ir_emit(c, IRW_LOAD, (proven_i64)slot[i]); ir_emit(c, IRW_LOAD, (proven_i64)slot[j]);
            ir_emit(c, IRW_XCHK, mode);
            if (slot[i] == i && slot[j] == j) {   // ★ W-20261104-1345 — 건너뛰기가 읽는다(칸 번호 = 인자 자리일 때만)
                low_ir_xpair_t xp = { .i = (proven_u8)i, .j = (proven_u8)j, .mode = (proven_u8)mode, .skipped = false,
                                      .at = (proven_u32)(c->code.len - 1) };
                (void)proven_array_push(&c->xpairs, &xp);
            }
            ir_emit(c, IRW_DROP, 0);
        }
    }
}
// ★★ RFC-0150 §8-11 (2026-10-22) — **풀에 남는 값의 상한**. 재 보니(§4.2 보탬) 풀은 «되감지 않는» 것이 아니었다: VM 은 뒤 간선마다
//   모든 틀을 뿌리로 훑어 네 풀을 압축하고, 네이티브 태그 경로도 뒤 간선에서 압축한다(`lw_pool_gc`). 골든 전량과 차등 스윕
//   33,852 벌에서 상자 풀의 최고치는 28 칸(한도 4,096 · 프리스탠딩 64)이었다. **한 곳만 그렇지 않다**: 네이티브는 부른 쪽의
//   지역을 훑을 수 없으므로 `mut_ref` 로 남의 지역에 쓸 수 있는 op(참조를 받거나 만드는 op)에는 압축을 내지 않는다(cbe_pool_gc_ok).
//   그런 op 의 반복 안에서 상자 · 레코드를 만들면 네이티브 풀은 바퀴마다 자라 한도에서 멈춘다 — VM 은 끝까지 돈다.
//   ⇒ 그 꼴을 번역 때 말한다(W-POOL-LOOP). 반복 밖의 만듦은 셈이 정해지지만(자리 수의 합) 한도에 닿는 글을 코퍼스에서 찾지 못해
//   거절을 두지 않았다 — 셈은 `--stack-report` 가 보인다.

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **asm 이 문장 자리에 온다** (RFC-0042 D11 · 2026-08-03)
//
//   대표 프로그램(blink)의 리셋 진입이 이것을 요구했다. 리셋은 `vector 1 .` 로 **하드웨어가
//   부르는** op 이고(D5-c), 그래서:
//     · 몸 전체를 asm 으로 둘 수 없다 — 클럭·GPIO·SysTick 초기화가 **Lowent** 여야 한다.
//     · `wait_irq k .`(cap machine 을 받는 asm op)를 **부를 수도 없다** — D5-b/c 의 권한은
//       **피호출자에게 미치면 안 된다**(미치면 그 문이 샌다). 건넬 cap 이 애초에 없다.
//   ⇒ 남는 길은 하나뿐이다: **`wfi` 를 진입 자신의 몸에 둔다.** 그전까지 리셋의 끝은
//     `while true . do end` — **바쁜 대기**였고, 배터리가 있는 기계에서 그것이 전부다.
//
//   문법(새 낱말 **0** — `asm`·`text` 재사용):
//
//       asm cortex_m options nomem nostack .      ← 절과 **같은 알맹이**를 읽는다
//       text ASM
//         wfi
//       ASM                                        ← 바로 다음 문장이 그 템플릿이다
//
//   ★ 격리는 **그대로**다: `unsafe` · `effects unsafe` · 타깃 대조(E-ASM-TARGET). 권한만
//     D5-b 의 논증을 따른다 — 하드웨어가 부른 op 은 **자기 몸 안에서** 명령을 낼 수 있고,
//     보통 op 은 여전히 `cap machine` 을 **건네받아야** 한다(low_check 의 ck_asm).
//   반환: 다음에 볼 문장의 인덱스.
static proven_size_t ir_asm_stmt(ir_ctx_t *c, const low_cst_t *blk, proven_size_t i) {
    const low_cst_t *f = blk->kids[i];
    low_ir_t *ir = c->out;
    if (ir->nasms >= 32) { ir_fail(c, "E-IR-UNSUP", "too many asm blocks", f->line); return i + 1; }
    low_ir_asm_t *a = &ir->asms[ir->nasms];
    memset(a, 0, sizeof(*a));
    a->line = f->line;

    if (!ir_asm_clause(c, a, f, 1, f->nkids)) return i + 1;

    // 템플릿 = **바로 다음 문장**의 텍스트 리터럴. 없으면 그 asm 은 **아무 명령도 아니다**.
    const low_cst_t *nx = (i + 1 < blk->nkids) ? blk->kids[i + 1] : NULL;
    const low_cst_t *t = ir_asm_textlit(nx);
    // ★★★ **텍스트 리터럴도 문장이므로 `.` 로 닫는다.** 안 닫으면 점-닫힘 파서가 **다음 문장들을
    //   그 폼 안으로 빨아들인다** — 그러면 템플릿은 못 찾고, 뒤 문장은 조용히 사라진다.
    //   ⇒ 그 모양을 알아보고 **이름을 불러 준다**(진단이 원인 자리를 가리켜야 한다).
    if (!t && nx && nx->kind == LOW_CST_FORM && nx->nkids > 1 &&
        nx->kids[0]->kind == LOW_CST_ATOM && nx->kids[0]->tok.kind == LOW_TOK_TEXTLIT) {
        ir_fail(c, "E-ASM-BODY", "the assembly template of an `asm` statement is itself a statement, "
                "so it ends with `.` — write `ASM .` on the closing line. Without it the "
                "point-closure parser swallows the statements that follow INTO the template's form, "
                "and they vanish without a word", f->line);
        return i + 2;
    }
    if (!t) {
        ir_fail(c, "E-ASM-BODY", "an `asm` statement is followed by ITS assembly: one text literal "
                "(`text ASM … ASM`) as the very next statement. An `asm` with no template names "
                "an instruction set and then says nothing — the tool will not guess which "
                "instructions you meant", f->line);
        return i + 1;
    }
    a->tmpl = t->tok.lex;
    ir_asm_tmpl_check(c, a, f->line);

    ir_emit(c, IRW_ASM, (proven_i64)ir->nasms);
    ir_emit(c, IRW_DROP, 0);   // ★ 문장이다 — 값을 남기지 않는다(op 의 몸일 때만 그것이 반환값이다)
    ir->nasms++;
    return i + 2;              // ★ 텍스트 리터럴은 이 문장이 **먹었다**
}

 void ir_block(ir_ctx_t *c, const low_cst_t *blk) {
    if (!blk) return;
    proven_size_t i = 0;
    proven_size_t rel0 = g_nrel;                          // ★ RFC-0135 S2 — 이 블록에서 걸린 돌려주기는 블록 끝에서
    while (i < blk->nkids && !c->failed) {
        const low_cst_t *f = blk->kids[i];
        if (f->kind == LOW_CST_FORM && f->nkids > 0 && is_atom(f->kids[0])) {
            low_kw_t kw = f->kids[0]->tok.kw;
            if (kw == LOW_KW_MATCH) { ir_match(c, f); i++; continue; }
            if (kw == LOW_KW_GUARD) { i = ir_guard(c, blk, i); continue; }
            // ★★★ **asm 문장** (RFC-0042 D11) — 이 문장과 **바로 다음 텍스트 리터럴** 이 한 쌍이다.
            //   그래서 ir_stmt 가 아니라 여기서 먹는다(다음 형제를 봐야 하므로).
            if (kw == LOW_KW_NONE && veq(f->kids[0]->tok.lex, "asm")) { i = ir_asm_stmt(c, blk, i); continue; }
            // ★ `ir_binding_split` 이 여기 있었다 — 정규화 층이 `be` 를 form 안으로 넣었으므로
            //   **통째로 사라졌다.** 재조립 코드가 사라지는 것이 앞단이 옳아졌다는 증거다.
        }
        ir_stmt(c, f);
        i++;
    }
    if (!c->failed) ir_release_down_to(c, rel0);
    g_nrel = rel0;
}
