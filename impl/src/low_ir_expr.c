// low_ir_expr.c — expression, literal, and expr-island lowering (see low_ir_priv.h).
#include "low_mem.h"
#include "low_fmt.h"
#include "low_hwm.h"
#include "low_ir.h"
#include "low_typecheck.h"
#include "low_ir_priv.h"
#include "low_arity.h"
#include "low_token.h"
#include "low_diag.h"
#include "low_smt.h"
#include "low_blake3.h"
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

void ir_lit_struct_into(ir_ctx_t *c, const low_cst_t *arg, proven_u32 line) {
    const low_cst_t *form = arg;
    while (form && form->kind == LOW_CST_GROUP && form->nkids == 1) form = form->kids[0];
    if (!form || form->kind != LOW_CST_FORM || form->nkids != 2 || !is_atom(form->kids[0]) || form->kids[1]->kind != LOW_CST_BLOCK) {
        ir_fail(c, "E-LIT-UNBUILT", "malformed struct literal in an allocator's bytes", line);
        return;
    }
    bool sfound; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, form->kids[0]->tok.lex), &sfound);
    proven_i32 gi = sfound ? ir_alloc_shadow(c->out, si) : -1;
    if (gi < 0) {
        ir_fail(c, "E-LIT-UNBUILT", "a struct built in an allocator's bytes holds sized numbers, bools, arrays, structs with a byte "
                "layout and slices of numbers (each slice as an address and a length) — an `owned`, actor or capability field "
                "has no place there, because the bytes would have to be finished with it (RFC-0135 D9 · D13)", line);
        return;
    }
    si = (proven_size_t)gi;
    proven_size_t tl = ir_hidden_local(c, line);
    if (tl == (proven_size_t)-1) return;
    ir_emit(c, IRW_BFILL, (proven_i64)((proven_u64)c->out->structs[si].total << 32));
    ir_emit(c, IRW_VIEW, (proven_i64)si);
    ir_emit(c, IRW_STORE, (proven_i64)tl);
    const low_cst_t *blk = form->kids[1];
    for (proven_size_t i = 0; i < blk->nkids && !c->failed; i++) {
        const low_cst_t *fld = blk->kids[i];
        if (fld->kind != LOW_CST_FORM || fld->nkids < 2 || !is_atom(fld->kids[0])) { ir_fail(c, "E-IR-UNSUP", "malformed struct field", line); return; }
        ir_emit(c, IRW_LOAD, (proven_i64)tl);
        ir_run(c, fld->kids, 1, fld->nkids - 1);
        ir_emit(c, IRW_FSTORE, (proven_i64)ir_field_intern(c, fld->kids[0]->tok.lex));
    }
    ir_emit(c, IRW_LOAD, (proven_i64)tl);
}

// ★★ RFC-0132 T2b-1 — **상수 배열·슬라이스 리터럴(§13.2 ⓑ)**: `lit array T N v… [_] .` · `lit slice T v… .`.
//   원소를 T 의 폭으로 **작은 끝(little-endian)** 에 싸서 문자열 상수 풀에 넣는다 — 같은 바이트면 한 자리를 쓴다
//   (L4: 같은 내용의 전역 리터럴은 같은 자리일 수도 있다 — 합치는 곳은 이 풀 한 곳이고, VM 과 C 뒤끝이 같이 쓴다).
//   u8 이면 바이트 슬라이스 그대로, 그 밖이면 `view_array` 와 같은 타입 보기(IRW_VARRAY)를 씌운다.
//   원소 검증(개수 · 폭 · 상수인가)은 검사층(low_check `ck_lit_walk`)이 먼저 한다 — 여기는 믿되 막는다.
// ★ 상수 원소 하나를 T 의 폭 비트로(작은 끝은 부르는 쪽이 싼다). 상수가 아니면 false.
proven_size_t ir_hidden_local(ir_ctx_t *c, proven_u32 line) {
    if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-LOCALS", "list literal: too many locals", line); return (proven_size_t)-1; }
    proven_size_t tl = c->nlocals++;
    c->locals[tl] = (ir_local_t){ 0 };
    return tl;
}
static void ir_cell_value(ir_ctx_t *c, const low_cst_t *cf) {
    if (cf->nkids == 2) ir_node(c, cf->kids[1]);
    else ir_run(c, cf->kids, 1, cf->nkids - 1);
}
// ★★ RFC-0132 T2b-3 §5.3 — **칸 골라 채우기** `lit array T N do <번호> <값> . … [_ <값> .] end`. 검사층
//   (`ck_lit_walk`)이 번호(상수 · 길이 안 · 한 번씩)와 «모든 칸이 정해졌나» 를 먼저 본다 — 여기는 믿되 막는다.
//   상수 칸과 상수 `_` 는 **본**(길이 N 의 바이트 줄) 하나로 모은다. 값이 모두 상수이고 쓸 자리를 요구받지 않았으면
//   그 본이 곧 읽기 전용 자리(ⓑ)다. 아니면 틀 안 자리(ⓐ·ⓒ)에 본을 베끼고(`IRW_LBUFC`, 본이 모두 0 이면 `IRW_LBUF`),
//   실행 중 값인 칸을 **적은 차례로** 쓴다. `_` 의 값이 실행 중 값이면 **한 번** 계산해 이름 붙은 칸을 뺀 칸마다
//   쓴다(이름 붙은 칸은 상수 가림 줄로 건너뛴다).
static void ir_lit_fill(ir_ctx_t *c, const low_cst_t *blk, proven_size_t n, proven_u8 esz, bool flt, bool typed,
                        proven_i64 vmeta, bool want_frame, bool into, proven_u32 line, const low_ir_rg_t *rg) {
    const low_cst_t **cell = n ? low_zalloc(n, sizeof *cell) : NULL;
    proven_u8 *tbuf = n ? low_zalloc(n, esz) : NULL;
    proven_u8 *mask = n ? low_zalloc(n, 1) : NULL;
    if (n && (!cell || !tbuf || !mask)) { low_free(cell); low_free(tbuf); low_free(mask); ir_fail(c, "E-IR-UNSUP", "out of memory for a cell fill", line); return; }
    const low_cst_t *rest = NULL;
    bool all_const = true, named = false;
    for (proven_size_t q = 0; q < blk->nkids; q++) {
        const low_cst_t *cf = blk->kids[q];
        if (cf->kind != LOW_CST_FORM || cf->nkids < 2 || !is_atom(cf->kids[0])) { ir_fail(c, "E-LIT-INDEX", "malformed cell fill", line); goto done; }
        proven_u64 bits = 0;
        bool k_const = cf->nkids == 2 && ir_lit_const_bits(cf->kids[1], flt, esz, &bits);
        if (!k_const) all_const = false;
        if (veq(cf->kids[0]->tok.lex, "_")) { rest = cf; continue; }
        proven_i64 m;
        if (!ir_int_lit(cf->kids[0]->tok.lex, &m) || m < 0 || (proven_size_t)m >= n || cell[m]) { ir_fail(c, "E-LIT-INDEX", "bad cell index", line); goto done; }
        cell[m] = cf; mask[m] = 1; named = true;
        if (k_const) for (proven_u8 b = 0; b < esz; b++) tbuf[(proven_size_t)m * esz + b] = (proven_u8)(bits >> (8 * b));
    }
    {
        proven_u64 rbits = 0;
        bool rest_const = rest && rest->nkids == 2 && ir_lit_const_bits(rest->kids[1], flt, esz, &rbits);
        if (rest_const)
            for (proven_size_t m = 0; m < n; m++)
                if (!cell[m]) for (proven_u8 b = 0; b < esz; b++) tbuf[m * esz + b] = (proven_u8)(rbits >> (8 * b));
        for (proven_size_t m = 0; m < n; m++) if (!cell[m] && !rest) { ir_fail(c, "E-LIT-COUNT", "unfilled cell and no `_ <value> .`", line); goto done; }
        proven_size_t bytes = n * esz, si;
        if (all_const && !want_frame && !into) {                          // ⓑ 읽기 전용 자리
            if (!ir_intern_bytes(c, tbuf, bytes, &si, line)) goto done;
            ir_emit(c, IRW_STR, (proven_i64)si);
            if (typed) ir_emit(c, IRW_VARRAY, vmeta);
            goto done;
        }
        bool zero = true;
        for (proven_size_t b = 0; b < bytes; b++) if (tbuf[b]) { zero = false; break; }
        if (!zero && !ir_intern_bytes(c, tbuf, bytes, &si, line)) goto done;
        proven_size_t tl;
        if (into) {                                                       // §13.7 — 할당자가 준 바이트(이미 스택에)
            tl = ir_hidden_local(c, line);
            if (tl == (proven_size_t)-1) goto done;
            ir_emit(c, IRW_BFILL, (proven_i64)(((proven_u64)bytes << 32) | (zero ? 0u : (proven_u64)si + 1u)));
        } else {
            proven_size_t off = (c->lbuf_off + 7u) & ~(proven_size_t)7u;
            if (off + bytes > low_lbuf_max()) { ir_fail(c, "E-FRAME-SIZE", "list literals need more frame bytes than one op may hold", line); goto done; }
            c->lbuf_off = off + bytes;
            tl = ir_hidden_local(c, line);
            if (tl == (proven_size_t)-1) goto done;
            if (zero) ir_emit(c, IRW_LBUF, (proven_i64)((proven_u64)off | ((proven_u64)bytes << 32)));
            else ir_emit(c, IRW_LBUFC, (proven_i64)((proven_u64)off | ((proven_u64)si << 32)));
        }
        if (typed) ir_emit(c, IRW_VARRAY, vmeta);
        ir_emit(c, IRW_STORE, (proven_i64)tl);
        for (proven_size_t q = 0; q < blk->nkids && !c->failed; q++) {   // 실행 중 값인 칸 — 적은 차례로
            const low_cst_t *cf = blk->kids[q];
            proven_u64 bits;
            if (cf == rest || (cf->nkids == 2 && ir_lit_const_bits(cf->kids[1], flt, esz, &bits))) continue;
            proven_i64 m; (void)ir_int_lit(cf->kids[0]->tok.lex, &m);
            ir_emit(c, IRW_LOAD, (proven_i64)tl);
            ir_emit(c, IRW_CONST, m);
            ir_cell_value(c, cf);
            ir_rg_guard(c, rg, line);
            ir_emit(c, IRW_ISTORE, 0);
        }
        if (rest && !rest_const && !c->failed) {                          // `_ <실행 중 값> .` — 한 번 계산해 남은 칸마다
            proven_size_t rv = ir_hidden_local(c, line), iv = ir_hidden_local(c, line);
            if (c->failed) goto done;
            ir_cell_value(c, rest);
            ir_rg_guard(c, rg, line);
            ir_emit(c, IRW_STORE, (proven_i64)rv);
            ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_STORE, (proven_i64)iv);
            proven_size_t si_m = 0;
            if (named && !ir_intern_bytes(c, mask, n, &si_m, line)) goto done;
            proven_size_t top = c->code.len;
            ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_CONST, (proven_i64)n); ir_emit(c, IRW_LT, 0);
            proven_size_t out_br = ir_emit(c, IRW_BRZ, 0);
            proven_size_t skip_br = (proven_size_t)-1;
            if (named) {
                ir_emit(c, IRW_STR, (proven_i64)si_m); ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_INDEX, 0);
                ir_emit(c, IRW_CONST, 0); ir_emit(c, IRW_NE, 0);
                proven_size_t go = ir_emit(c, IRW_BRZ, 0);                // 가림이 0 이면 쓴다
                skip_br = ir_emit(c, IRW_BR, 0);                          // 이름 붙은 칸 — 건너뛴다
                ir_at(c, go)->a = (proven_i64)c->code.len;
            }
            ir_emit(c, IRW_LOAD, (proven_i64)tl); ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_LOAD, (proven_i64)rv);
            ir_emit(c, IRW_ISTORE, 0);
            if (skip_br != (proven_size_t)-1) ir_at(c, skip_br)->a = (proven_i64)c->code.len;
            ir_emit(c, IRW_LOAD, (proven_i64)iv); ir_emit(c, IRW_CONST, 1); ir_emit(c, IRW_ADD, 0); ir_emit(c, IRW_STORE, (proven_i64)iv);
            ir_emit(c, IRW_BR, (proven_i64)top);
            ir_at(c, out_br)->a = (proven_i64)c->code.len;
        }
        ir_emit(c, IRW_LOAD, (proven_i64)tl);
    }
done:
    low_free(cell); low_free(tbuf); low_free(mask);
}
static void ir_lit_list_in(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, proven_u32 line, bool as_array);
// ★ RFC-0132 T2b-3 — `lit vec T N v… .` 은 같은 바이트를 배열로 짓고(ⓑ 상수 풀, 실행 중 원소면 틀 안) 그 줄에서
//   레인을 싣는다(`load` 와 같은 명령, 레인 모양은 리터럴 자신의 타입에서 — 묶는 자리의 타입을 기다리지 않는다).
static void ir_lit_list(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, proven_u32 line) {
    bool is_vec = *pos + 2 < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "vec") && is_atom(k[*pos + 1]) && is_atom(k[*pos + 2]);
    if (!is_vec) { ir_lit_list_in(c, k, pos, end, line, false); return; }
    proven_u8str_view_t ty = k[*pos + 1]->tok.lex;
    proven_i64 lanes = 0;
    proven_u8 esz = ir_field_size(ty);
    if (!esz || !ir_int_lit(k[*pos + 2]->tok.lex, &lanes) || lanes < 1 || lanes > 16 || (lanes & (lanes - 1))) {
        ir_fail(c, "E-LIT-COUNT", "`lit vec N T` needs a sized element type and 1..16 lanes (a power of two)", line); return;
    }
    proven_i64 meta = (lanes << 8) | esz | (ir_is_float_ty(ty) ? IR_FLT_BIT : 0) | (ity_of_word(ty).sign ? IR_SGN_BIT : 0);
    c->lit_frame = false;                                          // 값은 레인으로 베껴진다 — 쓸 자리가 필요 없다
    ir_lit_list_in(c, k, pos, end, line, true);
    if (c->failed) return;
    ir_emit(c, IRW_CONST, 0);
    ir_emit(c, IRW_VLOAD, meta);
}
// ★★ RFC-0132 T2b-3d (N1) — **구조체 원소 나열** `lit array pt N <값>… [_] .` · `lit array pt N do <번호> <값> . _ <값> . end` ·
//   `lit slice pt <값>… .`. 원소는 바이트 배치가 있는 구조체(칸이 모두 크기 있는 수)이고, 자리는 스칼라 나열과 같다(틀 · 할당기 ·
//   모두 `_` 면 읽기 전용 0). 바이트 위에 `view_array pt` 와 같은 보기(IRW_VARRAY + 구조체 표시)를 얹고, 원소마다 값을 한 번
//   계산해 칸을 베껴 쓴다(구조체는 값이다 — 원소는 그 값의 사본이다).
static void ir_lit_struct_list(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, proven_u32 line,
                               proven_size_t si, bool is_array, bool want_frame, bool into) {
    // ★ 2026-10-31 (W-20261031-0342 · 소유자 «추천대로») — 슬라이스 칸이 있는 구조체도 나열의 원소가 된다: 칸을 (주소, 길이) 두 낱말로 두는 배치
    //   (RFC-0135 D13 의 그림자 — 할당기 바이트에 짓는 구조체와 같은 배치)를 쓴다. 칸의 값은 실행 때 쓰므로 틀 안 자리(ⓐ)에 짓는다.
    if (!c->out->structs[si].viewable) {
        proven_i32 sh = ir_alloc_shadow(c->out, si);
        if (sh >= 0) { si = (proven_size_t)sh; want_frame = want_frame || !into; }
    }
    const low_ir_struct_t *st = &c->out->structs[si];
    if ((!st->viewable && !st->is_shadow) || !st->total) {
        ir_fail(c, "E-LIT-UNBUILT", "the elements of a list literal must have a byte layout — a struct with a slice, `owned` or "
                "array field cannot be laid out in a list yet (RFC-0132 T2b-3d)", line);
        return;
    }
    for (proven_size_t q = 0; q < st->nf; q++)
        if (st->f[q].sidx >= 0) { ir_fail(c, "E-LIT-UNBUILT", "a struct element whose field is itself a struct is not laid out in a list yet (RFC-0132 T2b-3d)", line); return; }
    proven_size_t esz = st->total;
    proven_i64 vmeta = IR_SMETA_SZ(esz) | IR_STRUCT_BIT | ((proven_i64)si << 20);
    proven_i64 n = -1;
    if (is_array) {
        if (*pos >= end || !is_atom(k[*pos]) || !ir_int_lit(k[*pos]->tok.lex, &n) || n < 0) { ir_fail(c, "E-LIT-COUNT", "`lit array N T …` needs its length N as a literal", line); return; }
        (*pos)++;
    }
    const low_cst_t *blk = (*pos < end && k[end - 1]->kind == LOW_CST_BLOCK) ? k[end - 1] : NULL;
    proven_size_t e0 = *pos, cnt = 0;
    bool any_value = blk != NULL;
    if (!blk)
        for (proven_size_t q = e0; q < end; q++) {
            if (is_atom(k[q]) && k[q]->tok.kind == LOW_TOK_IDENT && veq(k[q]->tok.lex, "_")) continue;
            cnt++; any_value = true;
        }
    proven_size_t cap_elems = is_array ? (proven_size_t)n : cnt;
    if (cnt > cap_elems) { ir_fail(c, "E-LIT-COUNT", "more elements than the length", line); return; }
    proven_size_t bytes = cap_elems * esz;
    *pos = end;
    if (!any_value && !want_frame && !into) {                      // ⓑ 모두 `_` — 읽기 전용 0 바이트
        proven_u8 *z = bytes ? low_zalloc(bytes, 1) : NULL;
        if (bytes && !z) { ir_fail(c, "E-IR-UNSUP", "out of memory for a list literal", line); return; }
        proven_size_t sidx;
        bool ok = ir_intern_bytes(c, z, bytes, &sidx, line);
        low_free(z);
        if (!ok) return;
        ir_emit(c, IRW_STR, (proven_i64)sidx);
        ir_emit(c, IRW_VARRAY, vmeta);
        return;
    }
    if (into) ir_emit(c, IRW_BFILL, (proven_i64)((proven_u64)bytes << 32));
    else {
        proven_size_t off = (c->lbuf_off + 7u) & ~(proven_size_t)7u;
        if (off + bytes > low_lbuf_max()) { ir_fail(c, "E-FRAME-SIZE", "list literals need more frame bytes than one op may hold", line); return; }
        c->lbuf_off = off + bytes;
        ir_emit(c, IRW_LBUF, (proven_i64)((proven_u64)off | ((proven_u64)bytes << 32)));
    }
    ir_emit(c, IRW_VARRAY, vmeta);
    proven_size_t tl = ir_hidden_local(c, line), tv = ir_hidden_local(c, line);
    if (c->failed) return;
    ir_emit(c, IRW_STORE, (proven_i64)tl);
    #define LSL_PUT(cell) do { for (proven_size_t q_ = 0; q_ < st->nf && !c->failed; q_++) { \
            proven_size_t fid_ = ir_field_intern(c, st->f[q_].name); \
            ir_emit(c, IRW_LOAD, (proven_i64)tl); ir_emit(c, IRW_CONST, (proven_i64)(cell)); ir_emit(c, IRW_INDEX, 0); \
            ir_emit(c, IRW_LOAD, (proven_i64)tv); ir_emit(c, IRW_FIELD, (proven_i64)fid_); ir_emit(c, IRW_FSTORE, (proven_i64)fid_); } } while (0)
    if (blk) {                                                     // 칸 골라 채우기 — 검사층이 번호 · 모든 칸을 먼저 본다
        unsigned char *named = cap_elems ? low_zalloc(cap_elems, 1) : NULL;
        if (cap_elems && !named) { ir_fail(c, "E-IR-UNSUP", "out of memory for a cell fill", line); return; }
        const low_cst_t *rest = NULL;
        for (proven_size_t q = 0; q < blk->nkids && !c->failed; q++) {
            const low_cst_t *cf = blk->kids[q];
            if (cf->kind != LOW_CST_FORM || cf->nkids < 2 || !is_atom(cf->kids[0])) { ir_fail(c, "E-LIT-INDEX", "malformed cell fill", line); break; }
            if (veq(cf->kids[0]->tok.lex, "_")) { rest = cf; continue; }
            proven_i64 m;
            if (!ir_int_lit(cf->kids[0]->tok.lex, &m) || m < 0 || (proven_size_t)m >= cap_elems || named[m]) { ir_fail(c, "E-LIT-INDEX", "bad cell index", line); break; }
            named[m] = 1;
            ir_cell_value(c, cf);
            ir_emit(c, IRW_STORE, (proven_i64)tv);
            LSL_PUT(m);
        }
        if (rest && !c->failed) {
            ir_cell_value(c, rest);
            ir_emit(c, IRW_STORE, (proven_i64)tv);
            for (proven_size_t m = 0; m < cap_elems && !c->failed; m++) if (!named[m]) LSL_PUT(m);
        }
        low_free(named);
    } else {
        proven_size_t m = 0;
        for (proven_size_t q = e0; q < end && !c->failed; q++) {
            const low_cst_t *e = k[q];
            if (is_atom(e) && e->tok.kind == LOW_TOK_IDENT && veq(e->tok.lex, "_")) continue;
            ir_node(c, e);
            ir_emit(c, IRW_STORE, (proven_i64)tv);
            LSL_PUT(m);
            m++;
        }
    }
    #undef LSL_PUT
    ir_emit(c, IRW_LOAD, (proven_i64)tl);
}
// ★★ RFC-0155 §8-6 (2026-10-30 · W-20261030-1054) — **줄 꼴**. 줄 타입 마디(`array <원소> <m>` — 괄호는 벗겨도 안 벗겨도)에서 원소(맨 안의 낱말) ·
//   줄 바이트 · 아래 줄 칸(IR_ROWSUB_*)을 낸다. 원소가 다시 줄이면 그 줄의 꼴을 표 `rowsh_*` 에 넣고(같은 꼴은 한 칸) 그 칸을 낸다 — 겹마다 표 칸 하나.
//   못 읽으면 false(부르는 쪽이 진단을 낸다).
bool ir_row_shape(low_ir_t *o, const low_cst_t *rt, proven_u8str_view_t *leaf, proven_u64 *rb, proven_u8 *sub) {
    while (rt && rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
    proven_i64 m = 0;
    if (!rt || rt->kind != LOW_CST_FORM || rt->nkids != 3 || !is_atom(rt->kids[0]) || !veq(rt->kids[0]->tok.lex, "array") ||
        !is_atom(rt->kids[2]) || !ir_int_lit(rt->kids[2]->tok.lex, &m) || m <= 0) return false;
    if (is_atom(rt->kids[1])) {
        proven_u8 ie = ir_field_size(rt->kids[1]->tok.lex);
        if (!ie) return false;
        *leaf = rt->kids[1]->tok.lex; *rb = (proven_u64)m * ie; *sub = 0;
        return *rb <= 0xffffffu;
    }
    proven_u64 crb = 0; proven_u8 csub = 0;
    if (!ir_row_shape(o, rt->kids[1], leaf, &crb, &csub)) return false;
    *rb = (proven_u64)m * crb;
    if (*rb > 0xffffffu) return false;
    if (o->nrowsh == 0) o->nrowsh = 1;
    for (proven_size_t q = 1; q < o->nrowsh; q++)
        if (o->rowsh_rb[q] == (proven_u32)crb && o->rowsh_sub[q] == csub) { *sub = (proven_u8)q; return true; }
    if (o->nrowsh >= IR_ROWSH_MAX) return false;
    o->rowsh_rb[o->nrowsh] = (proven_u32)crb; o->rowsh_sub[o->nrowsh] = csub;
    *sub = (proven_u8)o->nrowsh++;
    return true;
}
// 줄 꼴의 메타 — 줄 표시 · 원소 폭 · FLT · SGN · 아래 줄 칸 · 줄 바이트(위 32 비트).
proven_i64 ir_row_meta(proven_u8str_view_t leaf, proven_u64 rb, proven_u8 sub) {
    return IR_ROW_BIT | (proven_i64)ir_field_size(leaf) | (ir_is_float_ty(leaf) ? IR_FLT_BIT : 0) | (ity_of_word(leaf).sign ? IR_SGN_BIT : 0) |
           ((proven_i64)sub << IR_ROWSUB_SHIFT) | (proven_i64)(rb << 32);
}
// ★★ RFC-0132 §13.10 (소유자 «줄 보기») — **줄의 나열**. 사람은 `lit slice (array T M) <줄>… .` 로 적고(2026-10-29 · 정본 §6.2 (9a)),
//   표면 패스 `low_rows_lower` 가 이 안쪽 꼴 `lit array (array T M) N <줄>…` 로 옮겨 적는다(사람이 줄 수를 적은 같은 꼴은 배열 안의 배열 — RFC-0155 §8-3). 바이트는 N×M×|T| 한 덩어리이고
//   위에 줄의 배열 보기(IRW_VARRAY + IR_ROW_BIT)를 얹는다 — `index g r` 가 그 줄을 보는 슬라이스다. 줄 값(`lit array T M …` ·
//   이름)은 칸마다 베낀다(줄은 값의 사본). `_` 줄은 0. 칸 베끼기는 펼쳐 적으므로 한 나열에 1024 칸까지만 받는다.
static void ir_lit_row_list(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, proven_u32 line,
                            const low_cst_t *rowty, bool is_array, bool want_frame, bool into) {
    proven_u8str_view_t ity = { 0 }; proven_u64 rb64 = 0; proven_u8 sub = 0;
    if (!ir_row_shape(c->out, rowty, &ity, &rb64, &sub)) {
        ir_fail(c, "E-LIT-UNBUILT", "a row's element type must be a sized number or `bool`, or a row of them, and a row at most 16 MiB (RFC-0132 §13.10)", line); return;
    }
    proven_u8 ie = ir_field_size(ity);
    proven_size_t rb = (proven_size_t)rb64, m = rb / ie;   // m = 줄 안의 원소 수(칸 베끼기의 수)
    proven_i64 n = -1;
    if (is_array) {
        if (*pos >= end || !is_atom(k[*pos]) || !ir_int_lit(k[*pos]->tok.lex, &n) || n < 0) { ir_fail(c, "E-LIT-COUNT", "`lit array N array M T …` needs its length N as a literal", line); return; }
        (*pos)++;
    }
    if (*pos < end && k[end - 1]->kind == LOW_CST_BLOCK) { ir_fail(c, "E-LIT-UNBUILT", "filling chosen rows (`do … end`) is not built yet — list the rows (RFC-0132 §13.10)", line); return; }
    proven_size_t e0 = *pos, cnt = 0, stores = 0;
    for (proven_size_t q = e0; q < end; q++) if (!(is_atom(k[q]) && veq(k[q]->tok.lex, "_"))) cnt++;
    proven_size_t rows = is_array ? (proven_size_t)n : cnt;
    if (cnt > rows) { ir_fail(c, "E-LIT-COUNT", "more rows than the length", line); return; }
    stores = sub ? cnt : cnt * m;
    if (stores > 1024) { ir_fail(c, "E-LIT-UNBUILT", "a list of rows copies at most 1024 cells from its row values — build the big rows with `_` and fill the cells (RFC-0132 §13.10)", line); return; }
    proven_size_t bytes = rows * rb;
    proven_i64 vmeta = ir_row_meta(ity, rb64, sub);
    *pos = end;
    if (!cnt && !want_frame && !into) {                            // ⓑ 모두 `_` — 읽기 전용 0
        proven_u8 *z = bytes ? low_zalloc(bytes, 1) : NULL;
        if (bytes && !z) { ir_fail(c, "E-IR-UNSUP", "out of memory for a list literal", line); return; }
        proven_size_t sidx; bool ok = ir_intern_bytes(c, z, bytes, &sidx, line); low_free(z);
        if (!ok) return;
        ir_emit(c, IRW_STR, (proven_i64)sidx);
        ir_emit(c, IRW_VARRAY, vmeta);
        return;
    }
    if (into) ir_emit(c, IRW_BFILL, (proven_i64)((proven_u64)bytes << 32));
    else {
        proven_size_t off = (c->lbuf_off + 7u) & ~(proven_size_t)7u;
        if (off + bytes > low_lbuf_max()) { ir_fail(c, "E-FRAME-SIZE", "list literals need more frame bytes than one op may hold", line); return; }
        c->lbuf_off = off + bytes;
        ir_emit(c, IRW_LBUF, (proven_i64)((proven_u64)off | ((proven_u64)bytes << 32)));
    }
    ir_emit(c, IRW_VARRAY, vmeta);
    proven_size_t tl = ir_hidden_local(c, line), tv = ir_hidden_local(c, line);
    if (c->failed) return;
    ir_emit(c, IRW_STORE, (proven_i64)tl);
    proven_size_t r = 0;
    for (proven_size_t q = e0; q < end && !c->failed; q++) {
        const low_cst_t *e = k[q];
        if (is_atom(e) && veq(e->tok.lex, "_")) continue;
        ir_node(c, e);
        if (sub) {   // ★ RFC-0155 §8-6 — 줄이 다시 줄의 배열이면 바이트째 베낀다(copy (index tl r) <값>) — 길이가 다르면 두 뒤끝이 멈춘다
            ir_emit(c, IRW_STORE, (proven_i64)tv);
            ir_emit(c, IRW_LOAD, (proven_i64)tl); ir_emit(c, IRW_CONST, (proven_i64)r); ir_emit(c, IRW_INDEX, 0);
            ir_emit(c, IRW_LOAD, (proven_i64)tv);
            ir_emit(c, IRW_SCOPY, 0); ir_emit(c, IRW_DROP, 0);
            r++;
            continue;
        }
        ir_emit(c, IRW_STORE, (proven_i64)tv);
        for (proven_size_t j = 0; j < m && !c->failed; j++) {       // 줄 r 의 칸 j ← 값의 칸 j
            ir_emit(c, IRW_LOAD, (proven_i64)tl); ir_emit(c, IRW_CONST, (proven_i64)r); ir_emit(c, IRW_INDEX, 0);
            ir_emit(c, IRW_CONST, (proven_i64)j);
            ir_emit(c, IRW_LOAD, (proven_i64)tv); ir_emit(c, IRW_CONST, (proven_i64)j); ir_emit(c, IRW_INDEX, 0);
            ir_emit(c, IRW_ISTORE, 0);
        }
        r++;
    }
    ir_emit(c, IRW_LOAD, (proven_i64)tl);
}
static void ir_lit_list_in(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, proven_u32 line, bool as_array) {
    bool want_frame = c->lit_frame; c->lit_frame = false;   // ★ 부르는 쪽의 요구는 이 나열 하나에만
    bool into = c->lit_into; c->lit_into = false;            // ★ §13.7 — 채울 바이트가 이미 스택에 있다
    if (into) want_frame = true;
    // ★ RFC-0132 §13.10 — 원소가 줄(`(array T M)`)인 나열
    if (*pos + 1 < end && is_atom(k[*pos]) && !is_atom(k[*pos + 1])) {
        const low_cst_t *rt = k[*pos + 1];
        while (rt && rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
        proven_i64 rm;
        if (rt && rt->kind == LOW_CST_FORM && rt->nkids == 3 && is_atom(rt->kids[0]) && veq(rt->kids[0]->tok.lex, "array") &&
            is_atom(rt->kids[2]) && ir_int_lit(rt->kids[2]->tok.lex, &rm) && rm > 0) {   // 원소가 낱말이거나 다시 줄(§8-6)
            bool ra = as_array || veq(k[*pos]->tok.lex, "array");
            *pos += 2;
            ir_lit_row_list(c, k, pos, end, line, rt, ra, want_frame, into);
            return;
        }
    }
    if (*pos + 1 >= end || !is_atom(k[*pos]) || !is_atom(k[*pos + 1])) { ir_fail(c, "E-LIT-UNBUILT", "malformed list literal", line); return; }
    const low_ir_rg_t rg = ir_rg_of_word(c->pr, k[*pos + 1]->tok.aux);   // 원소 타입이 `range` 의 이름이었다 — 실행 중의 원소를 잰다
    bool is_array = as_array || veq(k[*pos]->tok.lex, "array"), is_slice = veq(k[*pos]->tok.lex, "slice");
    if (!is_array && !is_slice) { ir_fail(c, "E-LIT-UNBUILT", "unknown list literal", line); return; }
    proven_u8str_view_t ty = k[*pos + 1]->tok.lex;
    proven_u8 esz = ir_field_size(ty);
    if (!esz) {
        bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, ty), &sf);
        if (sf) { *pos += 2; ir_lit_struct_list(c, k, pos, end, line, si, is_array, want_frame, into); return; }
        ir_fail(c, "E-LIT-UNBUILT", "a list literal's element type must be a sized scalar or a struct with a byte layout (RFC-0132 T2b-3d)", line);
        return;
    }
    bool flt = ir_is_float_ty(ty), sgn = ity_of_word(ty).sign;
    proven_i64 vmeta = (proven_i64)esz | (flt ? IR_FLT_BIT : 0) | (sgn ? IR_SGN_BIT : 0);
    bool typed = esz > 1 || sgn || flt || veq(ty, "bool");
    *pos += 2;
    proven_i64 n = -1;
    if (is_array) {
        if (*pos >= end || !is_atom(k[*pos]) || !ir_int_lit(k[*pos]->tok.lex, &n) || n < 0) { ir_fail(c, "E-LIT-COUNT", "`lit array N T …` needs its length N as a literal", line); return; }
        (*pos)++;
        if (*pos < end && k[end - 1]->kind == LOW_CST_BLOCK) {   // 칸 골라 채우기(T2b-3)
            const low_cst_t *blk = k[end - 1];
            *pos = end;
            ir_lit_fill(c, blk, (proven_size_t)n, esz, flt, typed, vmeta, want_frame, into, line, &rg);
            return;
        }
    }
    proven_size_t e0 = *pos, cnt = 0;
    bool all_const = true;
    for (proven_size_t q = e0; q < end; q++) {
        const low_cst_t *e = k[q];
        if (is_atom(e) && e->tok.kind == LOW_TOK_IDENT && veq(e->tok.lex, "_")) continue;
        cnt++;
        if (!(is_atom(e) && (e->tok.kind == LOW_TOK_NUMBER || e->tok.kw == LOW_KW_TRUE || e->tok.kw == LOW_KW_FALSE))) all_const = false;
    }
    proven_size_t cap_elems = is_array ? (proven_size_t)n : cnt;
    if (cnt > cap_elems) { ir_fail(c, "E-LIT-COUNT", "more elements than the length", line); return; }
    // ★★ RFC-0132 T2b-2 — **틀 안 자리(§13.2 ⓐ·ⓒ)**: 실행 중 값이 섞였거나, 부르는 쪽이 쓸 수 있는 자리를 요구할 때
    //   (`var` 에 묶기 · `mut` 매개변수로 넘기기). op 의 틀에 선언 자리마다 한 칸을 잡고(8 바이트로 맞춤), 그 칸을
    //   0 으로 채운 쓸 수 있는 슬라이스를 얻은 뒤 원소를 하나씩 쓴다(0 인 상수 원소는 이미 0 이라 건너뛴다).
    if (!all_const || want_frame) {
        proven_size_t bytes = cap_elems * esz;
        if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-LOCALS", "list literal: too many locals", line); return; }
        if (into) ir_emit(c, IRW_BFILL, (proven_i64)((proven_u64)bytes << 32));   // §13.7 — 받은 바이트를 0 으로
        else {
            proven_size_t off = (c->lbuf_off + 7u) & ~(proven_size_t)7u;
            if (off + bytes > low_lbuf_max()) { ir_fail(c, "E-FRAME-SIZE", "list literals need more frame bytes than one op may hold", line); return; }
            c->lbuf_off = off + bytes;
            ir_emit(c, IRW_LBUF, (proven_i64)((proven_u64)off | ((proven_u64)bytes << 32)));
        }
        proven_size_t tl = c->nlocals++;
        c->locals[tl].name = (proven_u8str_view_t){ 0 };
        if (typed) ir_emit(c, IRW_VARRAY, vmeta);
        ir_emit(c, IRW_STORE, (proven_i64)tl);
        proven_size_t m = 0;
        for (*pos = e0; *pos < end && !c->failed; (*pos)++) {
            const low_cst_t *e = k[*pos];
            if (is_atom(e) && e->tok.kind == LOW_TOK_IDENT && veq(e->tok.lex, "_")) continue;
            bool zero = false;
            if (is_atom(e) && e->tok.kw == LOW_KW_FALSE) zero = true;
            else if (is_atom(e) && e->tok.kind == LOW_TOK_NUMBER) {
                proven_i64 v; zero = !flt && ir_int_lit(e->tok.lex, &v) && v == 0;
                if (flt) zero = low_num_to_double(e->tok.lex) == 0.0 && e->tok.lex.ptr[0] != '-';
            }
            if (!zero) {
                ir_emit(c, IRW_LOAD, (proven_i64)tl);
                ir_emit(c, IRW_CONST, (proven_i64)m);
                if (is_atom(e) && e->tok.kind == LOW_TOK_NUMBER && flt) {
                    double dv = low_num_to_double(e->tok.lex); proven_i64 bits; memcpy(&bits, &dv, 8);
                    ir_emit(c, IRW_FCONST, bits);
                } else if (is_atom(e) && e->tok.kw == LOW_KW_TRUE) ir_emit(c, IRW_CONST, 1);
                else { ir_node(c, e); if (!(e->kind == LOW_CST_ATOM && e->tok.kind == LOW_TOK_NUMBER)) ir_rg_guard(c, &rg, line); }
                ir_emit(c, IRW_ISTORE, 0);
            }
            m++;
        }
        ir_emit(c, IRW_LOAD, (proven_i64)tl);
        return;
    }
    // ★★ ⓑ — **읽기 전용 상수**(T2b-1): 원소를 T 의 폭으로 작은 끝에 싸서 문자열 상수 풀에 넣는다 — 같은 바이트면
    //   한 자리(L4: 합치는 곳은 이 풀 한 곳이고 VM 과 C 뒤끝이 같이 쓴다).
    low_ir_t *ir = c->out;
    if (!ir_strbuf_room(ir, cap_elems * esz)) { ir_fail(c, "E-IR-UNSUP", "out of memory for literal data", line); return; }
    proven_u8 *dst = ir->strbuf + ir->strbuf_len;
    proven_size_t m = 0;
    for (*pos = e0; *pos < end; (*pos)++) {
        const low_cst_t *e = k[*pos];
        if (is_atom(e) && e->tok.kind == LOW_TOK_IDENT && veq(e->tok.lex, "_")) {   // 나머지 칸은 0
            while (m < cap_elems) { memset(dst + m * esz, 0, esz); m++; }
            continue;
        }
        proven_u64 bits = 0;
        if (e->tok.kw == LOW_KW_TRUE) bits = 1;
        else if (e->tok.kw == LOW_KW_FALSE) bits = 0;
        else if (flt) {
            double dv = low_num_to_double(e->tok.lex);
            if (esz == 4) { float fv = (float)dv; proven_u32 b32; memcpy(&b32, &fv, 4); bits = b32; }
            else memcpy(&bits, &dv, 8);
        } else {
            proven_i64 v;
            if (!ir_int_lit(e->tok.lex, &v)) { ir_fail(c, "E-LIT-UNBUILT", "list literal element is not an integer literal", line); return; }
            bits = (proven_u64)v;
        }
        for (proven_u8 b = 0; b < esz; b++) dst[m * esz + b] = (proven_u8)(bits >> (8 * b));
        m++;
    }
    if (m != cap_elems) { ir_fail(c, "E-LIT-COUNT", "fewer elements than the length and no trailing `_`", line); return; }
    proven_u8str_view_t val = { .ptr = dst, .size = m * esz };
    proven_size_t si = ir->nstrs;
    for (proven_size_t i2 = 0; i2 < ir->nstrs; i2++)
        if (ir->strew[i2] == 1 && !ir->strrel[i2] && proven_u8str_view_eq(ir->strs[i2], val)) { si = i2; break; }
    if (si == ir->nstrs) {
        if (!ir_room_strs(ir)) { ir_fail(c, "E-IR-UNSUP", "too many string literals", line); return; }
        ir->strbuf_len += val.size;
        ir->strew[ir->nstrs] = 1;
        ir->strs[ir->nstrs++] = val;
    }
    ir_emit(c, IRW_STR, (proven_i64)si);
    if (typed) ir_emit(c, IRW_VARRAY, vmeta);
}

// 갓 만든 액터의 상태 칸 하나 — 그 칸의 형의 0 을 민다(정본 §10.2 (1c) «모두 0»). 2026-12-31 까지는 어느 칸이든 정수 0 이었다: 실수 칸의 첫 셈과
//   구조체 칸의 첫 읽기가 VM · C 뒤끝에서 «정수가 아니다» · «레코드가 아니다» 로 멈췄다. 조각 · `option` 칸은 0 이 없다 — 읽으면 E-ACTOR-UNINIT.
static void ir_zero_field(ir_ctx_t *c, const low_ir_sfield_t *f, int depth) {
    bool sf = false;
    proven_size_t si = 0;
    if (f->flt) { ir_emit(c, IRW_FCONST, 0); return; }
    if (!f->boxed && !f->arrn && !f->capkind && f->cname.size && depth < 8) si = ir_struct_find(c->out, ir_strip_mod(c, f->cname), &sf);
    const low_ir_struct_t *st = sf ? &c->out->structs[si] : NULL;
    if (st && (st->is_actor_state || st->is_mmio || st->is_reserve || st->is_penum || st->is_shadow || !st->nf)) st = NULL;
    for (proven_size_t q = 0; st && q < st->nf; q++) if (st->f[q].arrn || st->f[q].bxself) st = NULL;
    if (!st || !ir_room_makes(c->out)) { ir_emit(c, IRW_CONST, 0); return; }
    const proven_size_t my = c->out->nmakes++;
    low_ir_make_t mk = { .type_name = st->name, .nfields = 0 };
    for (proven_size_t q = 0; q < st->nf; q++) {
        IR_MKADD(c, mk, c->out->structs[si].f[q].name);
        ir_zero_field(c, &c->out->structs[si].f[q], depth + 1);
    }
    c->out->makes[my] = mk;
    ir_emit(c, IRW_MAKE, (proven_i64)my);
}

// ★★★ **send 하강** — 값 `send`(동기, IRW_CALL)와 `spawn send`(async, IRW_ASEND)가 공유한다.
//   핸들러는 **수신자의 선언 타입** 안에서 찾는다(맨 이름이 아니라 — 두 액터가 같은 핸들러
//   이름을 가지면 조용히 갈리기 때문, DECISION-0011). 인스턴스가 슬롯 0, 인자가 뒤따른다.
static void ir_send(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end,
                    proven_u32 line, bool async, bool try_send) {
    if (*pos + 1 >= end) { ir_fail(c, "E-IR-UNSUP", "send needs `<actor> <message> [args…]`", line); return; }
    const low_cst_t *tgt = k[(*pos)++];
    const low_cst_t *mnode = k[(*pos)++];
    if (!is_atom(mnode)) { ir_fail(c, "E-IR-UNSUP", "send needs `<actor> <message> [args…]`", line); return; }
    proven_size_t asx = (proven_size_t)-1;
    if (is_atom(tgt)) {
        bool lf; proven_size_t lsl = ir_local_find(c, tgt->tok.lex, &lf);
        if (lf && c->locals[lsl].tyname.size) {
            bool sf2; proven_size_t si2 = ir_struct_find(c->out, c->locals[lsl].tyname, &sf2);
            if (sf2) asx = si2;
        }
    }
    // ★★★★ **받는 쪽이 칸이면 그 칸의 타입으로 찾는다** (WO-0213 에서 찾음). `send (field g al) used` 처럼
    //   받는 actor 가 **묶음의 칸**이면 전엔 타입을 몰라 **이름으로 첫 처리기**를 집었다 — 한 모듈에 `used` 를 가진
    //   actor 가 둘이면(범프 · 힙) 남의 처리기가 불렸고, VM 은 «그런 칸이 없다» 로 멈췄다. 칸의 `sidx` 를 따른다.
    {
        const low_cst_t *fx = tgt;
        if (fx && fx->kind == LOW_CST_GROUP && fx->nkids) fx = fx->kids[0];
        if (asx == (proven_size_t)-1 && fx && fx->kind == LOW_CST_FORM && fx->nkids == 3 &&
            is_atom(fx->kids[0]) && veq(fx->kids[0]->tok.lex, "field") && is_atom(fx->kids[1]) && is_atom(fx->kids[2])) {
            bool lf; proven_size_t lsl = ir_local_find(c, fx->kids[1]->tok.lex, &lf);
            if (lf && c->locals[lsl].tyname.size) {
                bool sf2; proven_size_t si2 = ir_struct_find(c->out, c->locals[lsl].tyname, &sf2);
                if (sf2) {
                    const low_ir_struct_t *st = &c->out->structs[si2];
                    for (proven_size_t z = 0; z < st->nf; z++) {
                        if (!proven_u8str_view_eq(st->f[z].name, fx->kids[2]->tok.lex)) continue;
                        if (st->f[z].sidx >= 0) { asx = (proven_size_t)st->f[z].sidx; break; }
                        if (st->f[z].tyname.size) {
                            proven_u8str_view_t tn = st->f[z].tyname;
                            tn = low_view_after_last(tn, '.');
                            bool sf3; proven_size_t si3 = ir_struct_find(c->out, tn, &sf3);
                            if (sf3 && c->out->structs[si3].is_actor_state) asx = si3;
                        }
                        break;
                    }
                }
            }
        }
    }
    bool hf = false; proven_size_t hd = 0;
    for (proven_size_t q = 0; q < c->out->ndefs; q++) {
        const low_ir_def_t *dd = &c->out->defs[q];
        if (!dd->is_actor) continue;
        if (!proven_u8str_view_eq(dd->name, mnode->tok.lex)) continue;
        if (asx != (proven_size_t)-1 && dd->param_sidx[0] != (proven_u8)asx) continue;
        hf = true; hd = q; break;
    }
    if (!hf) {
        ir_fail_r(c, "E-IR-UNDEF",
                "send names a message this actor does not handle (the handler is looked up "
                "IN THE RECEIVER'S TYPE — it used to be found by BARE NAME, so two actors "
                "with a handler of the same name silently shared one)", "R-DECLARE-HANDLER", line);
        return;
    }
    proven_size_t want = c->out->defs[hd].nparams;      // 인스턴스 + 인자들
    proven_size_t given = end - *pos;
    if (given + 1 != want) {
        ir_fail(c, "E-IR-ARITY",
                "this message was given the wrong number of arguments — an actor message IS "
                "an op call, and its `input …` clause says how many it takes", line);
        return;
    }
    ir_node(c, tgt);                       // 슬롯 0 — 받는 actor 인스턴스
    while (*pos < end) ir_node(c, k[(*pos)++]);
    if (try_send && !async) {
        // ★★★ 2026-11-11 (W-20261111-0940 O7) — `try send` · 처리 중이면 `actor_busy` 를 값으로(low_ir.h IR_CALL_TRY)
        proven_size_t ei = ir_err_intern(c, proven_u8str_view_from_cstr("actor_busy"));
        ir_emit(c, IRW_CALL, (proven_i64)((proven_u64)hd | (proven_u64)IR_CALL_TRY | ((proven_u64)ei << 32)));
    } else if (try_send) {
        // ★ 회복 가능한 형태 — 트랩 대신 result 를 돌려준다. 에러명은 고정("mailbox_full") 이라
        //   `error_value` 가 뜻 있는 이름을 준다. a = 핸들러 | (에러명 인덱스 << 24).
        proven_size_t ei = ir_err_intern(c, proven_u8str_view_from_cstr("mailbox_full"));
        ir_emit(c, IRW_TASEND, (proven_i64)((proven_u64)hd | ((proven_u64)ei << 24)));
    } else {
        ir_emit(c, async ? IRW_ASEND : IRW_CALL, (proven_i64)hd);
    }
}

// ★ 파이프라인은 **식**이다(RFC-0010 §6.1) — 문장 자리(ir_stmt)와 식 자리(ir_value) 양쪽에서 쓴다.
 void ir_pipe(ir_ctx_t *c, const low_cst_t *f, proven_size_t first, bool as_value);
 void ir_value(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end);

// ★★★ **페이로드 enum 구성** (RFC-0080 §4.3) — `<enum>.<variant> <payload-args>`.
//   변형 값 = **태그 필드 `$t` + 페이로드 필드를 가진 레코드**로 표현한다. 그래서 구성은
//   MAKE 하나, 해체(`get`)는 FIELD 하나로 낮아진다(§6: option/result 의 태그 유니온을 변형
//   인덱스로 일반화). 레코드라서 VM·네이티브가 **기존 경로로** 돈다 — 새 옵코드 0.
//   `$t` 는 사용자 필드가 될 수 없는 이름($ 는 식별자 문법 밖)이라 충돌 없음.
 const proven_byte_t IR_ENUM_TAGF[2] = { '$', 't' };
 bool ir_enum_variant_of(const ir_ctx_t *c, proven_u8str_view_t ehead,
                               proven_u8str_view_t vseg, proven_size_t *out_vi) {
    for (proven_size_t i = 0; i < c->nenumv; i++)
        if (proven_u8str_view_eq(c->enumv[i], vseg) &&
            c->enum_owner[i].size && proven_u8str_view_eq(c->enum_owner[i], ehead)) {
            *out_vi = i; return true;
        }
    return false;
}
// ★ 변형 narrowing 지원 (RFC-0080 §4.6). 변형 `v` 가 속한 enum 이름·그 enum 의 변형 수·
//   정확히 2-변형 enum 의 "다른" 변형(else 가지의 좁힘).
 proven_u8str_view_t ir_variant_owner(const ir_ctx_t *c, proven_u8str_view_t v) {
    for (proven_size_t i = 0; i < c->nenumv; i++)
        if (proven_u8str_view_eq(c->enumv[i], v)) return c->enum_owner[i];
    return (proven_u8str_view_t){0};
}
// 한정된 열거 이름(`m.color`)의 끝 낱말 — 갈래 표의 주인 이름은 맨 이름이다
static proven_u8str_view_t ir_enum_base(proven_u8str_view_t v) {
    for (proven_size_t i = v.size; i > 0; i--) if (v.ptr[i - 1] == (proven_byte_t)'.') return (proven_u8str_view_t){ v.ptr + i, v.size - i };
    return v;
}
static proven_size_t ir_enum_nvariants(const ir_ctx_t *c, proven_u8str_view_t ename) {
    proven_size_t n = 0;
    if (!ename.size) return 0;
    for (proven_size_t i = 0; i < c->nenumv; i++)
        if (c->enum_owner[i].size && proven_u8str_view_eq(c->enum_owner[i], ename)) n++;
    return n;
}
 proven_u8str_view_t ir_enum_other2(const ir_ctx_t *c, proven_u8str_view_t ename,
                                          proven_u8str_view_t v) {
    proven_u8str_view_t other = {0}; proven_size_t n = 0;
    for (proven_size_t i = 0; i < c->nenumv; i++)
        if (c->enum_owner[i].size && proven_u8str_view_eq(c->enum_owner[i], ename)) {
            n++;
            if (!proven_u8str_view_eq(c->enumv[i], v)) other = c->enumv[i];
        }
    return (n == 2) ? other : (proven_u8str_view_t){0};
}
// ★ MM3 — 이 변형이 속한 enum 이 **페이로드 enum(fat struct)** 인가. 그렇다면 값은 레코드라
//   태그를 `$t` 필드로 읽어야 하고, 페이로드를 필드로 바인딩할 수 있다. 페이로드 없는 enum 은
//   값이 정수 인덱스 그대로다(태그 비교=값 비교, 바인딩 없음).
 bool ir_enum_is_payload(const ir_ctx_t *c, proven_i64 vi) {
    if (vi < 0) return false;
    proven_u8str_view_t owner = c->enum_owner[vi];
    if (!owner.size) return false;
    for (proven_size_t i = 0; i < c->nenumv; i++)
        if (proven_u8str_view_eq(c->enum_owner[i], owner) && c->enum_np[i] > 0) return true;
    return false;
}
static bool ir_enum_ctor(ir_ctx_t *c, const low_cst_t *nd,
                         low_cst_t *const *k, proven_size_t *pos, proven_size_t end) {
    proven_u8str_view_t v = nd->tok.lex;
    proven_size_t dot = 0;
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == '.') { dot = i; break; }
    if (!dot || dot + 1 >= v.size) return false;
    proven_u8str_view_t ehead = { v.ptr, dot };
    proven_u8str_view_t vseg  = { v.ptr + dot + 1, v.size - dot - 1 };
    proven_size_t vi;
    if (!ir_enum_variant_of(c, ehead, vseg, &vi)) return false;   // not <enum>.<variant> — caller falls through
    // ★★★★★ **페이로드 없는 enum 은 값이 인덱스다** (결함 노트 #21·#41, 2026-09-16).
    //   맨 이름 `green` 은 `IRW_CONST <인덱스>` 로 낮아지는데, 한정한 `light.green` 은 여기서
    //   **태그 필드를 가진 레코드**를 지었다 — 같은 값의 두 표현. 그래서 `--check` 는 통과하고
    //   실행에서 `E-VM-TYPE: arithmetic/compare needs ints` 로 멈췄다(두 뒤끝 모두).
    //   ☞ *한 값에 표현이 둘이면 그 둘이 만나는 자리에서 반드시 터진다.*
    if (!ir_enum_is_payload(c, (proven_i64)vi)) {
        ir_emit(c, IRW_CONST, ir_variant_tag(c, (proven_i64)vi));
        return true;
    }
    if (!ir_room_makes(c->out)) { ir_fail(c, "E-IR-UNSUP", "too many make sites", nd->line); return true; }
    proven_size_t my = c->out->nmakes++;
    low_ir_make_t mk = { .type_name = ehead, .nfields = 0 };
    IR_MKADD(c, mk, ((proven_u8str_view_t){ IR_ENUM_TAGF, 2 }));   // field 0 = 태그
    ir_emit(c, IRW_CONST, ir_variant_tag(c, (proven_i64)vi));            //   값 = 변형 인덱스(인스턴스는 틀의 첫 자리 — D7)
    proven_u8 np = c->enum_np[vi];
    for (proven_u8 fld = 0; fld < np; fld++) {
        if (*pos >= end) {
            ir_fail(c, "E-ENUM-ARITY", "this enum variant needs more payload arguments than were "
                    "given (RFC-0080 §4.3)", nd->line);
            c->out->makes[my] = mk; return true;
        }
        IR_MKADD(c, mk, c->enum_pname[vi][fld]);
        ir_value(c, k, pos, end);                                        // 페이로드 피연산자 하나
        { const low_ir_rg_t g = ir_rg_of_word(c->pr, c->enum_pty[vi][fld]); ir_rg_guard(c, &g, nd->line); }
        if (c->failed) { c->out->makes[my] = mk; return true; }
    }
    c->out->makes[my] = mk;
    ir_emit(c, IRW_MAKE, (proven_i64)my);
    return true;
}
// ★★★ **atomic 의 `order <name>` 를 형제 자리에서 받는다** (RFC-0018 §6.1 · 2026-07-31).
//
//   이 기능은 오래전에 **반쯤** 들어와 있었다: `ir_value` 의 빌트인 갈래가 `order <name>` 를
//   **자기 피연산자 목록 안에서** 찾는다. 그런데 파서는 **arity 로 중첩**한다 —
//   `atomic_load s 0 order acquire` 에서 `atomic_load` 는 `s 0` 만 먹고, `order acquire` 는
//   **형제**가 된다. 그래서 그 코드는 **한 번도 도달하지 못했고**(`--flat` 모드에서만 닿는다),
//   `order` 를 쓰면 "extra operands (strict arity)" 로 거절됐다.
//   ⇒ **증명은 해 놓고**(11장 · LowentIRC11) 도구가 안 준 것이다 — 이 저장소가 반복해서
//     경계하는 실패 양식(W-NOT-YET). 형제 자리에서 받아 **닿게** 만든다.
//
//   `mark` = 방금 방출된 atomic 명령의 인덱스. 그 자리의 `a`(하위 3비트)를 덮어쓴다.
static bool ir_take_order(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end,
                          proven_size_t mark) {
    if (mark >= c->code.len) return false;
    low_ir_ins_t *in = ir_at(c, mark);
    if ((in->w < IRW_ALOAD || in->w > IRW_AFENCE) && in->w != IRW_SFENCE) return false;
    if (*pos + 1 >= end || !is_atom(k[*pos]) || !veq(k[*pos]->tok.lex, "order")) return false;
    if (!is_atom(k[*pos + 1])) return false;
    proven_u8str_view_t o = k[*pos + 1]->tok.lex;
    proven_i64 ord = veq(o, "relaxed") ? 0 : veq(o, "acquire") ? 1 : veq(o, "release") ? 2
                   : veq(o, "acq_rel") ? 3 : veq(o, "seq_cst") ? 4 : -1;
    if (ord < 0) {
        ir_fail(c, "E-ATOMIC-ORDER", "unknown memory ordering — one of relaxed·acquire·release·"
                "acq_rel·seq_cst (RFC-0018 §6.1)", k[*pos + 1]->line);
        return true;
    }
    // ★ op 별 허용 ordering (§6.1). 이것을 안 막으면 `atomic_load … order release` 처럼
    //   **뜻이 없는 조합**이 조용히 통과한다 — C11 도 그것을 UB 로 둔다.
    bool ok = true;
    if (in->w == IRW_ALOAD)       ok = (ord == 0 || ord == 1 || ord == 4);
    else if (in->w == IRW_ASTORE) ok = (ord == 0 || ord == 2 || ord == 4);
    else if (in->w == IRW_AFENCE || in->w == IRW_SFENCE) ok = (ord != 0);
    if (!ok) {
        ir_fail(c, "E-ATOMIC-ORDER", "this memory ordering is not valid for this atomic op "
                "(a load cannot be `release`, a store cannot be `acquire`, a fence cannot be "
                "`relaxed`) — RFC-0018 §6.1", k[*pos + 1]->line);
        return true;
    }
    in->a = (in->a & ~(proven_i64)7) | ord;
    *pos += 2;
    return true;
}

static void ir_value_impl(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end);
// 얹어 읽을 수 없는 칸(`bool` · 열거)의 이름 — 안에 든 구조체까지 본다. 없으면 빈 이름. (전엔 안쪽 구조체 16 개 · 모두 64 개까지만 보았다)
static proven_u8str_view_t ir_not_plain(const low_ir_t *ir, proven_size_t si, int depth) {
    const low_ir_struct_t *s = &ir->structs[si];
    for (proven_size_t q = 0; q < s->nf && depth <= 16; q++) {
        if (veq(s->f[q].cname, "bool") || s->f[q].ename.size) return s->f[q].name;
        bool in; const proven_size_t ni = ir_struct_find(ir, s->f[q].cname, &in);
        const proven_u8str_view_t bad = in && ni != si ? ir_not_plain(ir, ni, depth + 1) : (proven_u8str_view_t){ 0 };
        if (bad.size) return bad;
    }
    return (proven_u8str_view_t){ 0 };
}
static void ir_types_line(ir_ctx_t *c, const low_cst_t *nd);
 // ★★★ RFC-0148 S4-2 (2026-10-14 소유자 «검사기 답이 권위») — **식의 타입은 검사층이 정한다.** 닫힌 식 마디 하나가 값 하나를 올렸으면
//   검사층이 그 마디에 적은 답을 읽는다: 하강층의 그림자가 모르면 그 답으로 채우고, 둘 다 알면 같아야 한다 — 다르면 **처리기의 결함**이다
//   (`E-IR-TYPE-SPLIT` · 맞대는 게이트가 0 을 지킨다). 검사를 건너뛴 경로(`--unchecked` · `--emit-proof`)는 답이 없어 그림자만 쓴다.
//   그릇(슬라이스 · option · result)의 칸은 «꺼내면 나오는 것» 을 싣는다는 규칙 그대로, 검사층의 원소 · 알맹이를 싣는다.
static ityp_t ir_note_ity(const low_tcnote_t *t) {
    if (t->k == 1 && t->bits && !t->lit) return (ityp_t){ true, t->bits, t->sign, false, false, 0, 0 };
    if (t->k == 2 && t->bits && !t->lit) return (ityp_t){ true, t->bits, false, true, false, 0, 0 };
    if (t->k == 4 && t->ebits) return (ityp_t){ true, t->ebits, t->esign, t->eflt, false, 0, 0 };
    if (t->k == 5 && t->pbits && (t->pk == 1 || t->pk == 2)) return (ityp_t){ true, t->pbits, t->psign, t->pk == 2, false, 0, 0 };
    if (t->k == 6 && t->ebits) return (ityp_t){ true, t->ebits, t->esign, t->eflt, false, 0, 0 };   // `segments T` — 꺼내면 나오는 원소
    if (t->k == 5 && t->pk == 4 && t->ebits) return (ityp_t){ true, t->ebits, t->esign, t->eflt, false, 0, 0 };
    return ITY_UNK;
}
 void ir_value(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end) {
    bool live = low_tc_notes_live();
    if (*pos >= end || c->failed || !live) { ir_value_impl(c, k, pos, end); return; }
    proven_size_t t0 = c->tsp, p0 = *pos;
    const low_cst_t *nd0 = k[p0];
    ir_value_impl(c, k, pos, end);
    if (!c->failed && !c->tstk_bad && c->tsp == t0 + 1 && c->tsp <= 64 && *pos == p0 + 1) {
        const low_cst_t *in = nd0;
        while (in->kind == LOW_CST_GROUP && in->nkids == 1) in = in->kids[0];
        low_tcnote_t t;
        bool seen = low_tc_note_of(in, &t) || low_tc_note_of(nd0, &t);
        if (low_tc_list_types()) ir_types_line(c, low_tc_note_of(in, &t) ? in : nd0);
        if (seen) {
            ityp_t nt = ir_note_ity(&t), *top = &c->tstk[c->tsp - 1];
            if (nt.known && !top->known) {
                *top = nt;
            } else if (nt.known && top->known && (nt.bits != top->bits || nt.flt != top->flt || (!nt.flt && nt.sign != top->sign)) && !low_tc_unit_rejected()) {
                ir_fail(c, "E-IR-TYPE-SPLIT", "compiler defect: the type checker and the lowering give this expression different "
                        "types. Please report it with the text — the checker's answer is the language's, and the lowering must agree",
                        in->line ? in->line : nd0->line);
            }
        }
    }
}
// 뿌리 이름 하나가 가리키는 뿌리: 0 고정 창 · 1 힙 · -1 뿌리가 아니다. `alloc_bytes` 와 `grow_bytes` 가 함께 쓴다.
static int ir_root_of_name(ir_ctx_t *c, low_cst_t *const *k, proven_size_t at, proven_size_t end) {
    const proven_size_t *pos = &at;
    if (at < end && is_atom(k[at]) && ir_is_region_name(c, k[at]->tok.lex)) return (int)ir_region_root(k[at]->tok.lex);
    // ★★★★ **권한은 이름으로 가린다** (RFC-0112 D5(4) · D3). 전엔 `cap allocator` 가운데
    //   **첫째**만 알아봐서 둘째 권한을 대면 거절됐다(F8). 이제 그 이름이 가리키는 입력의
    //   종류가 답이다: `cap allocator` → 고정 창(0) · `cap heap` → 자라는 뿌리(1).
    int aroot = -1;
    // ★★★ RFC-0112 D5(3) (WO-0212) — **영역 매개변수**로도 깎는다(F7). 매개변수는 고정 창이다
    //   (D3(4)): 부른 쪽이 연 영역의 커서 위에서 깎고, 그 영역의 `end` 가 걷는다. 부른 op 이
    //   자기 안에서 같은 뿌리의 영역을 여는 경우는 검사기가 `E-ALLOC-NESTED` 로 막는다.
    if (*pos < end && is_atom(k[*pos]) && c->def_form) {
        low_op_header_t rh = low_op_header(c->def_form);
        for (proven_size_t q = 0; q < rh.np && aroot < 0; q++) {
            if (!proven_u8str_view_eq(rh.p[q].name, k[*pos]->tok.lex)) continue;
            for (proven_size_t z = rh.p[q].ts; z < rh.p[q].te && z < c->def_form->nkids; z++)
                if (is_atom(c->def_form->kids[z]) && veq(c->def_form->kids[z]->tok.lex, "region")) { aroot = 0; break; }
        }
    }
    // ★★★★ RFC-0112 D6 (WO-0213) — **actor 의 권한 칸**으로 깎는다(`alloc_bytes root capacity n`).
    if (aroot < 0 && *pos < end && is_atom(k[*pos]))
        for (proven_size_t q = 0; q < c->nsfield; q++)
            if (proven_u8str_view_eq(c->sfst->f[q].name, k[*pos]->tok.lex) && c->sfst->f[q].capkind)
                { aroot = (int)c->sfst->f[q].capkind - 1; break; }
    if (aroot < 0 && *pos < end && is_atom(k[*pos]) && c->def_form) {
        low_op_header_t ah = low_op_header(c->def_form);
        for (proven_size_t q = 0; q < ah.np && aroot < 0; q++) {
            proven_size_t cw = ah.p[q].core;
            if (!proven_u8str_view_eq(ah.p[q].name, k[*pos]->tok.lex)) continue;
            if (cw + 1 < ah.p[q].te && cw + 1 < c->def_form->nkids &&
                is_atom(c->def_form->kids[cw]) && is_atom(c->def_form->kids[cw + 1]) &&
                veq(c->def_form->kids[cw]->tok.lex, "cap")) {
                if (veq(c->def_form->kids[cw + 1]->tok.lex, "allocator")) aroot = 0;
                else if (veq(c->def_form->kids[cw + 1]->tok.lex, "heap")) aroot = 1;
            }
        }
    }
    return aroot;
}
static void ir_value_impl(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end) {
    if (*pos >= end || c->failed) { ir_emit(c, IRW_CONST, 0); return; }
    const low_cst_t *nd = k[(*pos)++];
    if (g_relsub_atom && (nd == g_relsub_atom ||   // ★ RFC-0135 S2
                          // ★ RFC-0150 §6.0.6 — 단형화가 폼을 베끼면 한 원자가 둘이 된다: 도구가 지은(synth) 같은 이름이면 같은 것이다
                          (nd->synth && g_relsub_atom->synth && is_atom(nd) && proven_u8str_view_eq(nd->tok.lex, g_relsub_atom->tok.lex)))) {
        ir_emit(c, IRW_LOAD, (proven_i64)g_relsub_slot); return;
    }
    // ★ METHOD 원자(`..name`)도 **이름 원자**다 — 이 블록이 IDENT 만 열려 있어서 통째로
    //   건너뛰고 fallthrough 에서 "unsupported atom" 이 났다. (그 진단은 **오진**이었다.)
    // ★★ RFC-0132 §13.7 — using 패스가 만든 [using, (send <출처> reserve <바이트>), <나열>]: 받으면 채워 `some`, 못 받으면 `none`.
    if (is_atom(nd) && nd->synth && veq(nd->tok.lex, "using") && *pos + 2 <= end) {
        const low_cst_t *snd = k[(*pos)++], *lst = k[(*pos)++];
        if (*pos < end) (*pos)++;                        // ★ RFC-0135 S2 — 넷째 자식(돌려주기)은 값이 아니다(바인딩이 건다)
        {   // RFC-0135 S2a — 구조체면 바이트 배치가 있는지 먼저 본다(없으면 `size_of` 가 먼저 엉뚱한 말을 한다)
            const low_cst_t *lf = lst;
            while (lf && lf->kind == LOW_CST_GROUP && lf->nkids == 1) lf = lf->kids[0];
            const low_cst_t *sv = lf && lf->kind == LOW_CST_FORM && lf->nkids == 2 && is_atom(lf->kids[0]) && lf->kids[0]->tok.kw == LOW_KW_LIT ? lf->kids[1] : NULL;
            while (sv && sv->kind == LOW_CST_GROUP && sv->nkids == 1) sv = sv->kids[0];
            if (sv && sv->kind == LOW_CST_FORM && sv->nkids == 2 && is_atom(sv->kids[0]) && sv->kids[1]->kind == LOW_CST_BLOCK) {
                bool sf; proven_size_t si = ir_struct_find(c->out, ir_strip_mod(c, sv->kids[0]->tok.lex), &sf);
                if (!sf || ir_alloc_shadow(c->out, si) < 0) {   // ★ RFC-0135 D13 — 슬라이스 칸은 (주소, 길이) 로 담는다
                    ir_fail(c, "E-LIT-UNBUILT", "a struct built in an allocator's bytes holds sized numbers, bools, arrays, structs with a "
                            "byte layout and slices of numbers (each slice as an address and a length) — an `owned`, actor or capability "
                            "field has no place there, because the bytes would have to be finished with it (RFC-0135 D9 · D13)", nd->line);
                    return;
                }
            }
        }
        ir_node(c, snd);
        proven_size_t ov = ir_hidden_local(c, nd->line);
        if (c->failed) return;
        ir_emit(c, IRW_STORE, (proven_i64)ov);
        g_using_ov = ov;                                   // ★ RFC-0135 S2 — 돌려줄 바이트는 이 슬롯에 있다
        ir_emit(c, IRW_LOAD, (proven_i64)ov); ir_emit(c, IRW_HASVAL, 0);
        proven_size_t to_none = ir_emit(c, IRW_BRZ, 0);
        ir_emit(c, IRW_LOAD, (proven_i64)ov); ir_emit(c, IRW_SOMEVAL, 0);
        c->lit_into = true;
        ir_node(c, lst);
        c->lit_into = false;
        ir_emit(c, IRW_WRAP_SOME, 0);
        proven_size_t to_end = ir_emit(c, IRW_BR, 0);
        ir_at(c, to_none)->a = (proven_i64)c->code.len;
        ir_emit(c, IRW_WRAP_NONE, 0);
        ir_at(c, to_end)->a = (proven_i64)c->code.len;
        return;
    }
    if (is_atom(nd) && (nd->tok.kind == LOW_TOK_IDENT || nd->tok.kind == LOW_TOK_METHOD)) {
        // ★★★ **`comptime <expr>`** — 순수 정수식을 컴파일 시점에 접어 상수로 박는다
        //   (RFC-0015 §6.1 CTFE). 값 위치의 `comptime` 은 파라미터 한정자(`input comptime …`,
        //   low_cst.c 가 처리)와 갈린다: 여기 오면 뒤따르는 **한 값**을 접는다. 접히면 IRW_CONST
        //   (런타임 비용 0), 못 접으면 E-COMPTIME-NONCONST 로 이유를 댄다. 데이터 임베딩(text→표,
        //   arena→static region)은 §8 후속 — 지금은 스칼라 정수만.
        if (veq(nd->tok.lex, "comptime")) {
            if (*pos >= end) { ir_fail(c, "E-IR-UNSUP", "`comptime` needs an expression to fold", nd->line); return; }
            const low_cst_t *ce = k[(*pos)++];
            proven_i64 cv;
            const low_ctfe_names_t nm = ir_ctfe_names(c);
            // ★★ RFC-0015 §6.3 (2026-10-30 · W-20261030-2243) — 답이 배열인 `fn`: 번역할 때 돈 자리의 바이트를 읽기 전용 상수 풀에 넣는다.
            //   `lit array N T …` 의 상수 꼴(ⓑ)과 같은 자리 · 같은 명령(IRW_STR + 타입 보기)이라 두 뒤끝이 이미 안다. 같은 바이트면 한 자리다.
            if (ir_ctfe_answer_emit(c, ce, nd->line)) return;
            ir_ctfe_record(c, ce);   // §6.4 — 미리 짓는 중이면 인자(정수 · 바이트)를 적는다
            if (ir_ctfe_fold(ce, &nm, &cv, IR_CTFE_FUEL)) { ir_emit(c, IRW_CONST, cv); return; }
            // ★ RFC-0015 §4.1 B — `fn` 부르기가 접히지 못했으면 그 까닭이 메시지다(proc · 입력 모양 · 넘침 · 계약 · 걸음 예산). 표가 글을 든다.
            {
                const char *why = low_ctfe_call_why(ce);
                if (why) { ir_fail(c, "E-COMPTIME-NONCONST", why, nd->line); return; }
            }
            ir_fail(c, "E-COMPTIME-NONCONST",
                    "this `comptime` expression could not be evaluated at compile time. Today's CTFE "
                    "folds a PURE INTEGER expression only — integer literals, module constants, a local "
                    "`let` that was itself folded, `machine.*`, `native_lanes t`, `config <name>` and pure "
                    "scalar ops (add/sub/mul/div/mod/neg, and/or/not, bit_and/bit_or/bit_xor, shl/shr, the "
                    "comparisons, min/max). A `var`, an input (also a `comptime` input), slices, allocation, "
                    "op calls, and data embedding (text→table, arena→static region) are not folded (RFC-0015 §8). "
                    "A u64 value of 2^63 or more folds without a sign, and what has no honest value is "
                    "not folded: an overflow, a subtraction below 0, or a negative number mixed with it. "
                    "A pure `fn` with integer inputs and an integer answer runs at compile time (RFC-0015 §4.1)",
                    nd->line);

            return;
        }
        // ★★★ `config <option>` — **구성 값은 comptime 상수다** (RFC-0036 D5).
        //   런타임 비용 0 이고, 조건에 쓰이면 **가지가 통째로 접힌다**(RFC-0054 D2).
        //   ★ 그런데 `#ifdef` 와 달리 **꺼진 가지도 파싱되고 타입 검사를 받는다.**
        //     C 의 조건부 컴파일은 안 켜진 코드를 **썩게 두고**, 그것이 커널 급 프로젝트에서
        //     "그 옵션 조합은 빌드조차 안 된다" 로 나타난다. 여기서는 **불가능하다.**
        // ★★ RFC-0015 §6.4 (2026-10-31 · W-20261031-1118) — `include_text "<경로>"` 은 번역 때 도는 `fn` 의 입력으로만 읽는다(ir_ctfe_slice_arg).
        //   실행 중의 값 자리에 서면 거절한다 — 프로그램이 돌 때 파일을 읽는 것처럼 보이지만 실은 번역 때의 바이트다(그 둘을 섞지 않는다).
        if (veq(nd->tok.lex, "include_text")) {
            ir_fail(c, "E-INCLUDE-PLACE", "`include_text \"<path>\"` reads a file when translating, and only as an input of a compile-time call: "
                    "`comptime <fn> include_text \"data.txt\" . .` — its bytes are what the fn sees. Elsewhere it would look like reading a file "
                    "while the program runs. To keep the file's bytes as data, return them from a fn: `let RAW slice u8 comptime same include_text \"data.txt\" . . .` (RFC-0015 §6.4)",
                    nd->line);
            return;
        }
        if (veq(nd->tok.lex, "config")) {
            if (*pos >= end || !is_atom(k[*pos])) {
                ir_fail(c, "E-CONFIG-UNDEF", "`config` needs the name of a build option", nd->line);
                return;
            }
            const low_cst_t *on = k[(*pos)++];
            ir_opt_t *o = ir_opt_find(on->tok.lex);
            if (!o) {
                ir_fail(c, "E-CONFIG-UNDEF", "this names a build option that was never declared "
                        "(`build option <name> bool default on .`). Reading a knob nobody installed "
                        "always reads the same thing — and it reads as a decision that was made",
                        on->line);
                return;
            }
            ir_emit(c, IRW_CONST, o->val);
            return;
        }
        if (nd->tok.kw == LOW_KW_EXPR) {   // expr island as an argument: takes the rest
            proven_size_t ipos = 0;
            c->island++;
            ir_island_climb(c, k + *pos, end - *pos, &ipos, 0);
            c->island--;
            *pos = end;
            return;
        }
        if (nd->tok.kw == LOW_KW_TRY) {    // try e — unwrap ok / early-return err
            // ★★★ **`try spawn send <actor> <msg>`** — 회복 가능한 backpressure(RFC-0009 §AC3).
            //   메일박스가 차면 트랩하는 `spawn send` 와 달리, `result<unit, mailbox_full>` 를 돌려준다.
            //   `spawn` 을 유지하는 건 **async 표식**을 지우지 않기 위함(`try send` 는 기존 try-unwrap
            //   연산자와 갈린다). 여기서 가로채지 않으면 `try` 가 unit 을 unwrap 하려다 항등이 된다.
            //   ★ **모양이 둘이다.** 괄호 안(`is_ok (try spawn send …)`)에서는 원자들이 **평평**하다.
            //     그러나 bare(`var r be try spawn send …`)면 arity 단일화가 `try` 의 값 피연산자로
            //     `spawn send …` 를 **하나의 그룹**으로 묶는다(spawn·send 는 "R") — 그때 다음 노드는
            //     원자가 아니라 GROUP(FORM([spawn, send, …]))이다. 둘 다 잡지 않으면 bare 가 조용히
            //     그냥 `spawn send`(트랩) 로 새어 나간다. (이 갈림이 정확히 교훈 7 — 한 뜻, 두 모양.)
            if (*pos + 1 < end && is_atom(k[*pos]) && k[*pos]->tok.kw == LOW_KW_SPAWN
                && is_atom(k[*pos + 1]) && k[*pos + 1]->tok.kw == LOW_KW_SEND) {
                *pos += 2;   // `spawn` `send` 소비 (평평)
                ir_send(c, k, pos, end, nd->line, true, true);   // try_async → IRW_TASEND
                return;
            }
            // ★★★ 2026-11-11 (W-20261111-0940 O7 · 소유자 «(다)») — **`try send <액터> <메시지> …`**: 처리 중이면 기다리지 않고 `actor_busy`
            //   를 값으로 낸다(정본 §10.5 (1c)). `try spawn send` 와 같은 두 모양(평평 · 묶음)을 잡는다. 전엔 `try` 가 send 의 답을 풀었다
            //   (처리 코드가 result 를 돌려줄 때만 뜻이 있었다 — 코퍼스에 그 꼴은 없었다).
            if (*pos < end && is_atom(k[*pos]) && k[*pos]->tok.kw == LOW_KW_SEND) {
                *pos += 1;
                ir_send(c, k, pos, end, nd->line, false, true);
                return;
            }
            {   // 중첩: try (spawn send …) — 그룹의 kids 로 같은 하강을 돌린다.
                const low_cst_t *g = (*pos < end) ? k[*pos] : NULL;
                if (g && g->kind == LOW_CST_GROUP && g->nkids == 1) g = g->kids[0];
                if (g && g->kind == LOW_CST_FORM && g->nkids >= 2
                    && is_atom(g->kids[0]) && g->kids[0]->tok.kw == LOW_KW_SPAWN
                    && is_atom(g->kids[1]) && g->kids[1]->tok.kw == LOW_KW_SEND) {
                    (*pos)++;   // 그룹 소비
                    proven_size_t gpos = 2;
                    ir_send(c, g->kids, &gpos, g->nkids, nd->line, true, true);
                    return;
                }
                if (g && g->kind == LOW_CST_FORM && g->nkids >= 2 && is_atom(g->kids[0]) && g->kids[0]->tok.kw == LOW_KW_SEND) {
                    (*pos)++;   // ★ O7 — 묶음 `try (send …)`
                    proven_size_t gpos = 1;
                    ir_send(c, g->kids, &gpos, g->nkids, nd->line, false, true);
                    return;
                }
            }
            ir_value(c, k, pos, end);
            // ★ SPEC-007 §28 — **채널 전환**. `try E else_none` / `try E else_error <variant>`.
            //   이것들은 `try` 의 **조기 반환을 대신한다**: 오류를 이 자리에서 다른 채널로 옮긴다.
            if (*pos < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "else_none")) {
                (*pos)++;
                ir_emit(c, IRW_ELSE_NONE, 0);
                return;
            }
            if (*pos + 1 < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "else_error") &&
                is_atom(k[*pos + 1])) {
                proven_size_t ei = ir_err_intern(c, k[*pos + 1]->tok.lex);
                *pos += 2;
                ir_emit(c, IRW_ELSE_ERR, (proven_i64)ei);
                return;
            }
            if (*pos < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "map_error")) {
                ir_fail(c, "E-IR-UNSUP",
                        "`try E map_error <op>` is not implemented yet — the tool cannot map the "
                        "error through an op. (`else_none` and `else_error` ARE implemented.)",
                        nd->line);
                return;
            }
            ir_emit(c, IRW_TRY, 0);
            return;
        }
        if (nd->tok.kw == LOW_KW_LIT) {   // make T do … end
            if (*pos >= end) { ir_fail(c, "E-IR-UNSUP", "lit without a literal", nd->line); return; }
            // ★ 이 자리에 **두 모양을 다 받는 반창고**가 있었다 — `make` 가 괄호 안에서
            //   자기가 머리가 되어 다른 나무를 만들었기 때문이다. **문법을 고치니 사라졌다**
            //   (`make` 를 블록-문장 머리 목록에서 뺐다). 뒷단의 반창고는 대개 **앞단의 병**이다.
            // ★ RFC-0132 T2b-1: 원소 나열 리터럴은 파서가 GROUP(FORM[lit, array|slice|vec, …]) 로 닫아 둔다 —
            //   여기서는 그 폼의 나머지 전부가 리터럴이다.
            if (is_atom(k[*pos]) && (veq(k[*pos]->tok.lex, "array") || veq(k[*pos]->tok.lex, "slice") ||
                                     (veq(k[*pos]->tok.lex, "vec") && is_atom(k[end - 1])))) {   // `lit vec t a do … end` 는 구조체 값
                ir_lit_list(c, k, pos, end, nd->line);
                *pos = end;
                return;
            }
            if (c->lit_into) { c->lit_into = false; ir_lit_struct_into(c, k[(*pos)++], nd->line); return; }   // RFC-0135 S2a
            ir_make(c, k[(*pos)++], nd->line);
            return;
        }
        // ★★ level 2 — `spawn actor N` · `send M to C`.
        //   actor 는 **레코드 + 그것을 소유한 op 들**이다. 그러면:
        //     spawn = **make**(상태를 0 으로)  ·  send = **call**(인스턴스를 인자로)
        //   발명할 것이 없다. 그리고 한 번에 한 메시지만 처리된다 — 그것이 actor 모델이고,
        //   LowentDRF.v 가 **그것이면 경합이 없다**고 증명한 바로 그 규율이다(Qed).
        if (nd->tok.kw == LOW_KW_SPAWN) {
            // ★★★ `spawn send <actor> <msg> [args]` — **async(fire-and-forget)** 배달(RFC-0009).
            //   메시지를 메일박스에 넣고 즉시 반환한다. `drain <actor>` 가 FIFO 로 비운다.
            if (*pos < end && is_atom(k[*pos]) && k[*pos]->tok.kw == LOW_KW_SEND) {
                (*pos)++;   // `send` 소비
                ir_send(c, k, pos, end, nd->line, true, false);   // async → IRW_ASEND
                return;
            }
            // ★★★ **task_group 태스크 spawn** (RFC-0009 D3-b) — 그룹 안에서 `spawn <op> [args]` 는
            //   **태스크**를 큐잉한다(actor 인스턴스가 아니라). `spawn actor X` 는 여전히 인스턴스다
            //   (아래 `actor` 분기). 이름이 op 이면 태스크, actor 타입이면 인스턴스로 갈린다.
            if (*pos < end && is_atom(k[*pos]) && k[*pos]->tok.kw != LOW_KW_ACTOR) {
                bool df; proven_size_t di = ir_def_find_in(c, k[*pos]->tok.lex, &df);
                if (df && !c->out->defs[di].is_actor) {
                    if (!c->in_tgroup) {   // SC1 — 태스크 spawn 은 그룹 안에서만
                        ir_fail(c, "E-SPAWN-SCOPE",
                                "spawning a task (`spawn <op>`) is only allowed inside a `task_group` "
                                "(RFC-0009 D3-b SC1: no task may outlive its group). Wrap it in "
                                "`task_group do … end`, or if you meant an actor instance write `spawn actor <T>`",
                                nd->line);
                        return;
                    }
                    (*pos)++;   // op 이름
                    proven_size_t np = c->out->defs[di].nparams, given = 0;
                    while (*pos < end && !c->failed) { ir_node(c, k[(*pos)++]); given++; }
                    if (given != np) {
                        ir_fail(c, "E-IR-ARITY",
                                "a spawned task was given the wrong number of arguments — it is an op "
                                "call, and its `input …` clause says how many it takes", nd->line);
                        return;
                    }
                    ir_emit(c, IRW_TSPAWN, (proven_i64)di);
                    return;
                }
            }
            if (*pos < end && is_atom(k[*pos]) && k[*pos]->tok.kw == LOW_KW_ACTOR) (*pos)++;
            if (*pos >= end || !is_atom(k[*pos])) {
                ir_fail(c, "E-IR-UNSUP", "spawn needs an actor name", nd->line); return;
            }
            bool af; proven_size_t as = ir_struct_find(c->out, ir_strip_mod(c, k[*pos]->tok.lex), &af);
            if (!af) { ir_fail(c, "E-IR-UNDEF", "spawn names something that is not a declared actor", nd->line); return; }
            const low_ir_struct_t *st = &c->out->structs[as];
            if (!ir_room_makes(c->out)) { ir_fail(c, "E-IR-UNSUP", "too many make sites", nd->line); return; }
            proven_size_t my = c->out->nmakes++;
            low_ir_make_t mk = { .type_name = st->name, .nfields = 0 };
            for (proven_size_t q = 0; q < st->nf; q++) {
                IR_MKADD(c, mk, st->f[q].name);
                ir_zero_field(c, &c->out->structs[as].f[q], 0);   // 상태의 초기값 — 모두 0 (정본 §10.2 (1c))
            }
            c->out->makes[my] = mk;
            (*pos)++;
            ir_emit(c, IRW_MAKE, (proven_i64)my);
            return;
        }
        if (nd->tok.kw == LOW_KW_SEND) {
            ir_send(c, k, pos, end, nd->line, false, false);   // ★ 값 send — 동기(IRW_CALL)
            return;
        }
        // ★★★ `none` — option 의 **빈 값** (RFC-0043 D5: *"OOM 은 값이다"*).
        //   ★ 처음엔 이 분기를 **아래 블록 안**에 넣었다 — 그 블록은 `kw == LOW_KW_NONE`,
        //     즉 **"키워드가 아닌 이름"** 을 다루는 자리다. `none` 은 **키워드**다
        //     (`LOW_KW_NONEVAL`) ⇒ **절대 닿지 않았다.** 이름이 비슷해서 속았다:
        //     `LOW_KW_NONE` = "키워드 아님" 이고 `LOW_KW_NONEVAL` = 낱말 `none` 이다.
        if (nd->tok.kw == LOW_KW_NONEVAL) {
            ir_emit(c, IRW_WRAP_NONE, 0);
            return;
        }
        if (nd->tok.kw == LOW_KW_NONE) {
            // ★★★★★ **한정 이름은 지역이 아니다** (2026-09-05).
            //   `ck_narrow_qual` 이 `segv.total` 을 bare `total` 로 **제자리에서 좁히고**
            //   가리킨 모듈을 `nd->qual_mod` 에 남긴다. 그런데 여기서는 좁혀진 낱말을 그대로
            //   지역 표에 물었고, 마침 같은 이름의 지역이 있으면 **지역이 이겼다**:
            //       let total be u64 3 .        rem 내 모듈의 지역
            //       return (segv.total a) .     rem 남의 모듈의 op 을 **한정으로** 부른다
            //   → 머리가 지역(arity 0)으로 풀려 `a` 가 남고 `E-IR-ARITY: extra operands` 가 났다.
            //   **한정으로 부른 것을 지역이라 읽고, 그 결과를 사용자의 문법 실수라 불렀다.**
            //   ☞ *한정 이름은 정의상 지역일 수 없다 — 좁히는 쪽이 남긴 표시를 읽는 쪽도 봐야 한다.*
            //   (같은 뿌리의 앞선 사례: `qualifier-erased-flat-lookup`, 2026-08-14.)
            if (!nd->qual_mod.size)                                   // ★ RFC-0132 P1 — `for x mut buf` 의 x = buf 의 그 칸
                for (proven_size_t q = c->nmel; q-- > 0; )
                    if (proven_u8str_view_eq(c->mel_name[q], nd->tok.lex)) {
                        ir_emit(c, IRW_LOAD, (proven_i64)c->mel_buf[q]); ir_emit(c, IRW_LOAD, (proven_i64)c->mel_idx[q]);
                        ir_emit(c, IRW_INDEX, 0);
                        return;
                    }
            bool isloc; proven_size_t slot = ir_local_find(c, nd->tok.lex, &isloc);
            if (isloc && nd->qual_mod.size) isloc = false;
            // ★ **`pipe` 라는 지역 뒤의 `pipe` 블록** (RFC-0150 §8-20, 2026-10-21). 블록 머리 `pipe` 는 지역 이름으로 풀려
            //   있다 — 그런데 그 지역이 있으면 뒤의 `pipe xs. do … end` 가 지역으로 읽혀 «extra operands» 로 떨어졌다
            //   (`borrow`·`region` 은 문장 머리라 그렇지 않았다). 원천과 `do … end` 가 뒤따르면 그것은 블록이다.
            if (isloc && (veq(nd->tok.lex, "pipe") || veq(nd->tok.lex, "bulk"))) {
                const low_cst_t *nx = *pos < end ? k[*pos] : NULL;
                if ((nd->kind == LOW_CST_FORM && nd->nkids && nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) ||
                    (nx && nx->kind == LOW_CST_FORM && nx->nkids && nx->kids[nx->nkids - 1]->kind == LOW_CST_BLOCK) ||
                    (nx && nx->kind == LOW_CST_GROUP && *pos + 1 < end && k[*pos + 1] && k[*pos + 1]->kind == LOW_CST_BLOCK) ||
                    (*pos < end && k[end - 1] && k[end - 1]->kind == LOW_CST_BLOCK))
                    isloc = false;
            }
            if (isloc) { ir_emit(c, IRW_LOAD, (proven_i64)slot); return; }
            // ★ actor 의 상태 필드 — 지역이 아니라 **인스턴스의 필드**다(슬롯 0 = 인스턴스).
            if (ir_is_sfield(c, nd->tok.lex)) {
                ir_emit(c, IRW_LOAD, 0);
                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, nd->tok.lex));
                for (proven_size_t q = 0; q < c->nsfield; q++)   // 정본 §6.2.14 (2e) — 상태는 0 에서 시작한다: 0 이 범위 밖이면 넣기 전의 읽기가 멈춘다
                    if (proven_u8str_view_eq(c->sfst->f[q].name, nd->tok.lex) && !c->sfst->f[q].rg.nw && (c->sfst->f[q].rg.lo > 0 || c->sfst->f[q].rg.hi < 0))
                        ir_rg_guard(c, &c->sfst->f[q].rg, nd->line);
                return;
            }
            if (ir_glued_local(c, nd->tok.lex, nd->line)) return;   // s.f.g sugar
            if (ir_enum_ctor(c, nd, k, pos, end)) return;           // <enum>.<variant> 구성 (RFC-0080)
            // ★★★ **volatile 접근** (RFC-0042 D1) — *정확히 쓴 대로*.
            //   `read_volatile <블록> <레지스터>` · `write_volatile <블록> <레지스터> <값>`
            //   ★ 블록은 **디바이스의 지도**(byte slice 위의 struct view)다 ⇒ VM 에서 **진짜로 돈다**:
            //     "디바이스" 는 호출자가 건네는 바이트 버퍼다.
            //   ★ 권한(D3)은 **여기서 강제된다**: `ro` 를 쓰거나 `wo` 를 읽으면 **컴파일 에러**.
            if (veq(nd->tok.lex, "read_volatile") || veq(nd->tok.lex, "write_volatile")) {
                bool wr = veq(nd->tok.lex, "write_volatile");
                ir_value(c, k, pos, end);                       // 블록(뷰)
                if (*pos >= end || !is_atom(k[*pos])) {
                    ir_fail(c, "E-IR-UNSUP", "volatile access needs a register name", nd->line); return;
                }
                proven_u8str_view_t reg = k[(*pos)++]->tok.lex;
                // 권한을 찾는다 — 어느 블록인지는 **타입 그림자**가 아니라 이름으로 찾는다(v1)
                for (proven_size_t si = 0; si < c->out->nstructs; si++) {
                    const low_ir_struct_t *st = &c->out->structs[si];
                    if (!st->is_mmio) continue;
                    for (proven_size_t z = 0; z < st->nf; z++) {
                        if (!proven_u8str_view_eq(st->f[z].name, reg)) continue;
                        if (wr && st->f[z].perm == FP_RO)
                            ir_fail(c, "E-MMIO-PERM",
                                    "this register is READ-ONLY (`ro`) — writing it is a compile "
                                    "error, not a runtime surprise (RFC-0042 D3). The device says "
                                    "what it will accept; the type says it back", nd->line);
                        if (!wr && st->f[z].perm == FP_WO)
                            ir_fail(c, "E-MMIO-PERM",
                                    "this register is WRITE-ONLY (`wo`) — reading it is a compile "
                                    "error. A wo register often reads as garbage (or has a read "
                                    "side effect), so the read is not merely useless: it is wrong",
                                    nd->line);
                    }
                }
                if (c->failed) return;
                if (wr) {
                    ir_value(c, k, pos, end);                   // 값
                    ir_emit(c, IRW_FSTORE, (proven_i64)ir_field_intern(c, reg));
                    ir_emit(c, IRW_CONST, 0);                   // 문장으로 쓰이면 버려진다
                } else {
                    ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, reg));
                }
                return;
            }
            if (veq(nd->tok.lex, "field")) {   // canonical prefix access (G1)
                // ★ 레코드가 **직접 지역 이름**이면 mmio 뷰 권한을 검사할 수 있다(타입 기반).
                //   복합식이면 base 이름이 없으므로 검사를 건너뛴다(보수적 — 오탐 금지).
                proven_u8str_view_t base = { 0 };
                if (*pos < end && is_atom(k[*pos])) base = k[*pos]->tok.lex;
                ir_value(c, k, pos, end);      // the record
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", "field needs a name", nd->line); return; }
                if (base.size) ir_mmio_plain_check(c, base, nd->line);
                if (c->failed) return;
                // ★★★★★ **`field` 는 다단이다** (2026-08-25 · 소유자 결정).
                //   `field o i z .` ≡ `field (field o i) z .` — 마디를 왼쪽부터 잇는다.
                //   ☞ 이것이 붙은 점 `o.i.z` 가 하던 일이고, 그 표기를 없애는 대신 **전위 하나로**
                //     모은다. 같은 뜻을 적는 길이 둘이면 읽는 사람이 둘 다 알아야 한다(§2.5 정신).
                //   ★ 인자 수가 **폼의 끝까지**다 — 내장 op 가운데 처음이다. 그래서 닫개가
                //     경계를 말해야 한다: `field o i z .` 의 `.` 이 여기를 닫는다. 괄호 없는
                //     중첩은 그대로 선다(`add 1 field o i z .` 처럼 안쪽이 먼저 닫히면 된다).
                //   ★★ 숫자 마디는 **인덱스**다 — 붙은 점이 하던 규칙을 그대로 옮긴다.
                do {
                    proven_u8str_view_t seg = k[(*pos)++]->tok.lex;
                    proven_i64 idx;
                    if (ir_int_lit(seg, &idx)) { ir_emit(c, IRW_CONST, idx); ir_emit(c, IRW_INDEX, 0); }
                    else ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, seg));
                } while (*pos < end && is_atom(k[*pos]));
                return;
            }
            if (veq(nd->tok.lex, "isa")) {   // ★ 변형 태그 술어 (RFC-0080 §4.4): `is <value> <variant>`
                ir_value(c, k, pos, end);   // 값(레코드)을 스택에
                if (*pos >= end || !is_atom(k[*pos])) {
                    ir_fail(c, "E-IR-UNSUP", "`isa` needs a variant name: `isa <value> <variant>`", nd->line); return; }
                proven_i64 vi = ir_variant_index(c, k[(*pos)++]->tok.lex);
                if (vi < 0) { ir_fail(c, "E-ENUM-NOVARIANT", "this is not a declared enum variant", nd->line); return; }
                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, (proven_u8str_view_t){ IR_ENUM_TAGF, 2 }));
                ir_emit(c, IRW_CONST, vi);
                ir_emit(c, IRW_EQ, 0);      // 태그 == 변형 인덱스 → bool
                return;
            }
            if (veq(nd->tok.lex, "payload")) {  // ★ 변형 페이로드 접근 (RFC-0080 §4.4): `payload <value> <variant> <field>` (1.8 — 옛 이름 `get`, RFC-0142)
                // ★ 값이 **맨 지역 이름**이면 narrowing 검사를 위해 이름을 먼저 붙든다.
                proven_u8str_view_t gvn = (*pos < end && is_atom(k[*pos])) ? k[*pos]->tok.lex : (proven_u8str_view_t){0};
                ir_value(c, k, pos, end);   // 값(레코드)
                if (*pos + 1 >= end || !is_atom(k[*pos]) || !is_atom(k[*pos + 1])) {
                    ir_fail(c, "E-IR-UNSUP", "`payload` needs a variant and a field: `payload <value>. <variant> <field> .`", nd->line); return; }
                proven_u8str_view_t vname = k[(*pos)++]->tok.lex;   // 변형
                proven_u8str_view_t fname = k[(*pos)++]->tok.lex;   // 필드
                // ★ 정적 안전(RFC-0080 §4.6): 변형·필드가 **선언에 있어야** 한다. 오타는
                //   런타임이 아니라 컴파일타임에 잡는다 — 이것이 페이로드 enum 을 고른 이유다.
                proven_i64 gvi = ir_variant_index(c, vname);
                if (gvn.size) {   // D7 — 맨 지역이면 그 타입의 갈래(제네릭 열거형의 인스턴스마다 알맹이 타입이 다르다)
                    bool lf_; proven_size_t ls_ = ir_local_find(c, gvn, &lf_);
                    if (lf_) gvi = ir_variant_index_ty(c, c->locals[ls_].tyname, vname);
                }
                if (gvi < 0) { ir_fail(c, "E-ENUM-NOVARIANT", "this is not a declared enum variant", nd->line); return; }
                bool okf = false;
                for (proven_u8 fi = 0; fi < c->enum_np[gvi]; fi++)
                    if (proven_u8str_view_eq(c->enum_pname[gvi][fi], fname)) { okf = true; break; }
                if (!okf) { ir_fail(c, "E-ENUM-NOFIELD", "this variant has no payload field by that "
                                    "name (RFC-0080 §4.6) — check the enum declaration", nd->line); return; }
                // ★★★ **narrowing 강제** (RFC-0080 §4.6): 여러 변형을 가진 enum 에서 `get n V f` 는
                //   `n` 이 그 자리에서 **V 로 좁혀졌음**이 알려져야 한다(그렇지 않으면 fat-struct 라
                //   다른 변형의 슬롯을 조용히 읽는다). 좁힘은 `guard isa n V . else …` 가 준다.
                //   단일 변형 enum 은 모호성이 없으니 면제. 값이 맨 지역이 아니면(복합식) 추적 불가라
                //   보수적으로 통과(추적 못 하는 걸 거짓 거절하지 않는다).
                {
                    proven_u8str_view_t owner = ir_variant_owner(c, vname);
                    if (ir_enum_nvariants(c, owner) > 1 && gvn.size) {
                        bool lf; proven_size_t ls = ir_local_find(c, gvn, &lf);
                        if (lf) {   // 맨 지역일 때만 강제 (추적 가능한 자리)
                            proven_u8str_view_t nw = c->locals[ls].narrowed;
                            if (!nw.size)
                                ir_fail(c, "E-ENUM-UNCHECKED",
                                        "this enum has several variants, so `payload … <variant> …` needs "
                                        "the value to be NARROWED to that variant first — put it after "
                                        "`guard isa <value> <variant> else …` (RFC-0080 §4.6). Reading a "
                                        "field of the wrong variant would otherwise read a neighbouring slot",
                                        nd->line);
                            else if (!proven_u8str_view_eq(nw, vname))
                                ir_fail(c, "E-ENUM-VARIANT",
                                        "this value was narrowed to a DIFFERENT variant here — a `guard "
                                        "isa` proved another case, so this `payload` reads the wrong one "
                                        "(RFC-0080 §4.6)", nd->line);
                            if (c->failed) return;
                        }
                    }
                }
                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, fname));
                for (proven_u8 fi = 0; fi < c->enum_np[gvi]; fi++)      // RFC-0148 S2 — 갈래의 알맹이 칸은 선언 타입을 안다
                    if (proven_u8str_view_eq(c->enum_pname[gvi][fi], fname)) { ir_tset_top(c, c->enum_pty[gvi][fi]); break; }
                return;
            }
            if (veq(nd->tok.lex, "some")) {           // ★ option 생성자 (D5: OOM 은 값이다)
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_WRAP_SOME, 0);
                return;
            }
            if (veq(nd->tok.lex, "ok")) {
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_WRAP_OK, 0);
                return;
            }
            if (veq(nd->tok.lex, "error")) {
                if (*pos >= end || !is_atom(k[*pos]) || !ir_is_enum_variant(c, k[*pos]->tok.lex)) {
                    ir_fail(c, "E-IR-UNDEF", "error payload is not a declared enum variant", nd->line);
                    return;
                }
                proven_u8str_view_t ename = k[*pos]->tok.lex;
                proven_size_t ei = ir_err_intern(c, k[(*pos)++]->tok.lex);
                // ★ 이 오류에 `when` 조건이 선언돼 있으면, **여기서 그것이 참인지 검사한다.**
                //   거짓이면 errors 절이 거짓말을 한 것이다(a = 2 로 표시 — 출구 계약과 같은 부류).
                for (proven_size_t wi = 0; wi < c->newhen; wi++) {
                    if (!proven_u8str_view_eq(c->ewhen[wi].name, ename)) continue;
                    if (!c->def_form || c->ewhen[wi].we <= c->ewhen[wi].ws) break;
                    ir_run(c, c->def_form->kids, c->ewhen[wi].ws, c->ewhen[wi].we - c->ewhen[wi].ws);
                    ir_emit(c, IRW_ASSERT, 2);
                    break;
                }
                ir_emit(c, IRW_WRAP_ERR, (proven_i64)ei);
                return;
            }
            if (veq(nd->tok.lex, "ref") || veq(nd->tok.lex, "mut_ref")) {
                // runtime reference to a local/param (dynamic verifier V1 tracks it)
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", "ref of a non-local is outside the core", nd->line); return; }
                bool rf; proven_size_t rslot = ir_local_find(c, k[*pos]->tok.lex, &rf);
                if (!rf) { ir_fail(c, "E-IR-UNDEF", "ref target is not a local/param", nd->line); return; }
                (*pos)++;
                // ★ W-20261227-1943 — 이미 참조인 이름을 다시 빌리면(`mut_ref w .`, `w` 는 `mut_ref T` 입력) 그 참조를 그대로 넘긴다.
                //   전엔 «참조의 참조»를 만들어, 받은 쪽의 `field` 가 실행 때 멈췄다(검사는 통과시켰다).
                if (rslot < 64 && ((c->isref >> rslot) & 1u)) { ir_emit(c, IRW_LOAD, (proven_i64)rslot); return; }
                ir_emit(c, veq(nd->tok.lex, "mut_ref") ? IRW_MREF : IRW_REF, (proven_i64)rslot);
                return;
            }
            {   // RFC-0052 S3: 처분을 이름으로 고르는 산술 계열 (기본 add/sub/mul = 트랩)
                static const struct { const char *n; low_irw_t w; proven_i64 pol; } PB[] = {
                    { "wrap_add", IRW_ADD, IR_POL_WRAP }, { "wrap_sub", IRW_SUB, IR_POL_WRAP },
                    { "wrap_mul", IRW_MUL, IR_POL_WRAP },
                    { "sat_add",  IRW_ADD, IR_POL_SAT  }, { "sat_sub",  IRW_SUB, IR_POL_SAT  },
                    { "sat_mul",  IRW_MUL, IR_POL_SAT  },
                    { "chk_add",  IRW_ADD, IR_POL_CHK  }, { "chk_sub",  IRW_SUB, IR_POL_CHK  },
                    { "chk_mul",  IRW_MUL, IR_POL_CHK  },
                    { "div_nz",   IRW_DIV, IR_POL_NZ   },   // 제수 ≠ 0 이 타입으로 보장됨
                };
                for (proven_size_t bi = 0; bi < sizeof PB / sizeof PB[0]; bi++)
                    if (veq(nd->tok.lex, PB[bi].n)) {
                        ir_value(c, k, pos, end);
                        ir_value(c, k, pos, end);
                        ir_emit(c, PB[bi].w, PB[bi].pol);
                        return;
                    }
            }
            {   // RFC-0052 S3: 폭 변환을 이름으로 고른다 — widen(전역) / narrow(트랩) / _wrap / _sat
                static const struct { const char *n; proven_i64 pol; } NW[] = {
                    { "widen", 0 }, { "narrow", 0 },
                    { "narrow_wrap", IR_POL_WRAP }, { "narrow_sat", IR_POL_SAT },
                    { "narrow_try", IR_POL_CHK },   // 실패를 값으로: option τ
                };
                for (proven_size_t bi = 0; bi < sizeof NW / sizeof NW[0]; bi++)
                    if (veq(nd->tok.lex, NW[bi].n)) {
                        if (*pos >= end || !is_atom(k[*pos])) {
                            ir_fail(c, "E-IR-UNSUP", "widen/narrow needs a scalar type", nd->line); return;
                        }
                        proven_u8str_view_t tw = k[*pos]->tok.lex;
                        proven_i64 meta;
                        if (veq(tw, "f32")) meta = IR_CAST_F32 | (veq(nd->tok.lex, "narrow") ? IR_CAST_NARROW : 0);   // ★ RFC-0157 §8-13 · §8-15 — f32 로 반올림하고, `narrow` 는 넘치면 멈춘다
                        else if (veq(tw, "f64")) meta = 0;
                        else if (veq(tw, "u128") || veq(tw, "i128")) meta = 16 | NW[bi].pol | (veq(tw, "i128") ? IR_SGN_BIT : 0);   // ★ RFC-0151 — 16 바이트
                        else {
                            // `range` 의 이름은 대상이 아니다 — 폭만 재고 범위를 재지 않는 변환이 되기 때문이다
                            if (ity_alias_lookup(c, tw).has_rng || !ir_cast_target(c, tw, &meta)) { ir_fail(c, "E-IR-UNDEF", "widen/narrow target must be a sized scalar", nd->line); return; }
                            if (!(meta & 0xff)) { if (meta && veq(nd->tok.lex, "narrow")) meta |= IR_CAST_NARROW; }   // 부동의 별칭
                            else meta |= NW[bi].pol;
                            // ★★★ **대상이 부호형이면 부호를 실어 부호 범위로 판정한다**(widen·narrow 공통).
                            //   전엔 로워링이 폭만 실어 런타임이 **무부호 범위**로 판정 → 두 결함:
                            //   ① `widen i16 (-1)` 이 [0,65535] 에 −1 이 없다고 트랩(SPEC-004 §66
                            //      widen_never_fails 위반 · effects none 거짓말),
                            //   ② `narrow i8 200` 이 [0,255] 에 맞다고 통과(부호형 i8 범위 [-128,127] 밖인데)
                            //      또 `narrow i8 (-1)` 은 [0,255] 에 −1 이 없다고 잘못 트랩.
                            //   부호를 실으면 widen 은 전역(넓히면 늘 맞음)·narrow 는 부호 범위 손실 트랩
                            //   (계약대로 — 감아돌리려면 narrow_wrap 을 이름으로 고른다). 구간분석·VM·native
                            //   가 같은 부호로 판정해 발산 없음. cast 는 별 의미(재해석)라 여기서 안 건드린다.
                            //   (부호는 ir_cast_target 이 싣는다.)
                        }
                        (*pos)++;
                        // ★ 2026-11-26 (known-defects/bitcast-128-scalar-upper-half) — 원천이 **음수 리터럴** 이면 부호를 싣는다. 리터럴은 무타입이라
                        //   그림자가 부호를 몰랐고(IR_SRC_SGN 도 _UNS 도 없음), 128 비트로 넓힐 때 위 절반을 0 으로 채웠다: `widen i128 -1` 이 2^64 − 1.
                        if (*pos < end && is_atom(k[*pos]) && k[*pos]->tok.lex.size >= 2 && k[*pos]->tok.lex.ptr[0] == '-' &&
                            k[*pos]->tok.lex.ptr[1] >= '0' && k[*pos]->tok.lex.ptr[1] <= '9') meta |= IR_SRC_SGN;
                        ir_value(c, k, pos, end);
                        if (!ir_cast_is_identity(c, meta)) ir_emit(c, IRW_CAST, meta);
                        return;
                    }
            }
            {   // numeric builtins — fixed arity, tag-dispatched (int and float)
                static const struct { const char *n; low_irw_t w; proven_i64 a; proven_size_t ar; } NB[] = {
                    { "@sqrt", IRW_UNM, 0, 1 }, { "abs", IRW_UNM, 1, 1 },
                    { "@floor", IRW_UNM, 2, 1 }, { "@ceil", IRW_UNM, 3, 1 },
                    { "nonzero_of", IRW_UNM, 4, 1 },   // D6: τ → option (nonzero τ)
                    // RFC-0053 E5 (P2′ 오차 가시): 오차 특성을 **이름이** 말한다.
                    { "@sum_neumaier", IRW_UNM, 5, 1 },   // 보정합(Neumaier). 오차 O(ε) — 항의 개수에 무관
                    { "@sum_seq",      IRW_UNM, 6, 1 },   // 축차합(앞에서 뒤로 한 번). 오차 O(n·ε)
                    // ★★★ **초월 함수 여섯** (RFC-0090 N2, 2026-08-11) — libm 에 붙는다.
                    //   권한 없음(순수 계산). ★ 오라클은 **알려진 답과 항등식**이다:
                    //   sin 0 = 0 · exp 0 = 1 · log 1 = 0 · sin²+cos² = 1 (오차 한계 안에서).
                    //   ☞ 정확한 비트를 주장하지 않는다 — libm 은 구현마다 마지막 자리가
                    //     다를 수 있고, 그것을 오라클로 삼으면 **거짓 실패**가 난다.
                    { "@sin", IRW_UNM, 7, 1 },  { "@cos", IRW_UNM, 8, 1 },
                    { "@exp", IRW_UNM, 9, 1 },  { "@log", IRW_UNM, 10, 1 },
                    { "@round", IRW_UNM, 11, 1 },
                    { "@fmod", IRW_BINM, 0, 2 }, { "min", IRW_BINM, 1, 2 }, { "max", IRW_BINM, 2, 2 },
                    { "@pow", IRW_BINM, 3, 2 },
                };
                for (proven_size_t bi = 0; bi < sizeof NB / sizeof NB[0]; bi++)
                    if (veq(nd->tok.lex, NB[bi].n)) {
                        const low_cst_t *o0 = *pos < end ? k[*pos] : NULL;
                        for (proven_size_t k2 = 0; k2 < NB[bi].ar; k2++) ir_value(c, k, pos, end);
                        ir_emit(c, NB[bi].w, NB[bi].a);
                        // ★ W-20261227-1943 — `f32` 의 셈은 `f32` 의 답이다(정본 §6.2.4 (2)). 이 함수들은 `f64` 로 셈하므로 답을 한 번 깎는다
                        //   (sqrt · sin · cos · exp · log · pow. 나머지는 `f32` 입력이면 답이 이미 `f32` 의 값이다).
                        if ((NB[bi].w == IRW_UNM && (NB[bi].a == 0 || (NB[bi].a >= 7 && NB[bi].a <= 10))) || (NB[bi].w == IRW_BINM && NB[bi].a == 3)) {
                            while (o0 && o0->kind == LOW_CST_GROUP && o0->nkids == 1) o0 = o0->kids[0];
                            low_tcnote_t tn;
                            if (o0 && low_tc_notes_live() && low_tc_note_of(o0, &tn) && tn.k == 2 && tn.bits == 32 && !tn.lit)
                                ir_emit(c, IRW_CAST, IR_CAST_F32);
                        }
                        return;
                    }
            }
            if (veq(nd->tok.lex, "cast")) {   // G2 runtime: `cast <scalar> <e>`
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", "cast needs a scalar type", nd->line); return; }
                proven_u8str_view_t tw = k[*pos]->tok.lex;
                // ★★★ RFC-0150 §8-32 G1 (소유자 2026-10-21) — `cast <구조체> <창>` 은 **사본**이다: 창의 칸을 읽어 바이트와 따로 사는
                //   구조체 값을 짓는다(이름에 묶을 때 베끼는 것과 같은 꼴 — 칸마다 `field` 뒤 `make`). 원천은 숨은 지역에 한 번만 잰다.
                {
                    bool sfnd_; proven_size_t csi = ir_struct_find(c->out, ir_strip_mod(c, tw), &sfnd_);
                    if (sfnd_ && ir_enum_nvariants(c, ir_enum_base(tw)) == 0) {
                        const low_ir_struct_t *sd = &c->out->structs[csi];
                        if (!sd->nf || !ir_room_makes(c->out) || sd->is_mmio) {
                            ir_fail(c, "E-IR-UNSUP", "`cast <struct> <window>` copies a struct with fields, not a register block", nd->line); return;
                        }
                        (*pos)++;
                        ir_value(c, k, pos, end);
                        if (c->failed) return;
                        proven_size_t tmp = ir_hidden_local(c, nd->line);
                        if (c->failed) return;
                        ir_emit(c, IRW_STORE, (proven_i64)tmp);
                        proven_size_t my = c->out->nmakes++;
                        low_ir_make_t mk = { .type_name = sd->name, .nfields = 0 };
                        for (proven_size_t q = 0; q < sd->nf; q++) {
                            IR_MKADD(c, mk, sd->f[q].name);
                            ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                            ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, sd->f[q].name));
                            ir_rg_guard(c, &sd->f[q].rg, nd->line);   // 바이트의 값이 `range` 칸으로 들어온다
                        }
                        c->out->makes[my] = mk;
                        ir_emit(c, IRW_MAKE, (proven_i64)my);
                        return;
                    }
                }
                // ★★★ 열거와 수 사이(소유자 2026-10-15; 정본 §6.2.7 (2c) · §6.2.16 (5)(5a)). 열거 값은 **단위 전체의 갈래 순번**으로 들고
                //   다니므로 번호와 순번을 오간다: 비교 사슬(갈래 수만큼)로 낮춘다 — 새 기계 명령은 없다. 맞는 갈래가 없으면 멈춘다.
                {
                    proven_u8str_view_t en = ir_enum_base(tw);
                    bool to_enum = ir_enum_nvariants(c, en) > 0;
                    bool from_enum = false;
                    if (!to_enum) {
                        from_enum = low_tc_cast_enum(nd, &en);
                        if (!from_enum && *pos + 1 < end && is_atom(k[*pos + 1])) {   // 검사 없이 낮출 때 — 원천이 열거로 선언된 이름이면
                            bool fnd; proven_size_t sl = ir_local_find(c, k[*pos + 1]->tok.lex, &fnd);
                            if (fnd && c->locals[sl].tyname.size && ir_enum_nvariants(c, ir_enum_base(c->locals[sl].tyname)) > 0) {
                                en = ir_enum_base(c->locals[sl].tyname); from_enum = true;
                            }
                        }
                        if (from_enum) en = ir_enum_base(en);
                    }
                    // ★ W-20261210-0931 — **상수 갈래는 번역 때 접는다**: `cast u64 color.red .` · `cast color 3 .` 처럼 원천이 낱말 하나(갈래 이름 ·
                    //   정수 리터럴)면 사슬 없이 상수 하나다. 전엔 갈래 500 개 enum 의 cast 500 개가 비교 25만 개를 냈다(`--emit-c` 15.6 s).
                    //   맞는 갈래가 없는 리터럴은 접지 않는다 — 사슬이 실행 때 멈춘다(지금과 같은 뜻).
                    bool folded_ = false; proven_i64 fold_v_ = 0;
                    if ((to_enum || from_enum) && *pos + 2 == end && is_atom(k[*pos + 1])) {
                        const proven_u8str_view_t w_ = k[*pos + 1]->tok.lex;
                        if (from_enum) {
                            proven_u8str_view_t vs_ = w_, eh_ = en;
                            for (proven_size_t q = w_.size; q > 0; q--)
                                if (w_.ptr[q - 1] == (proven_byte_t)'.') { vs_ = (proven_u8str_view_t){ w_.ptr + q, w_.size - q }; eh_ = ir_enum_base((proven_u8str_view_t){ w_.ptr, q - 1 }); break; }
                            proven_size_t vi_;
                            bool local_ = false; (void)ir_local_find(c, w_, &local_);
                            if (!local_ && proven_u8str_view_eq(eh_, en) && ir_enum_variant_of(c, en, vs_, &vi_) && !c->enum_np[vi_]) {
                                folded_ = true; fold_v_ = c->enum_num[vi_];
                            }
                        } else if (k[*pos + 1]->tok.kind == LOW_TOK_NUMBER) {
                            proven_i64 lv_ = 0;
                            if (ir_int_lit(w_, &lv_))
                                for (proven_size_t vi = 0; vi < c->nenumv; vi++)
                                    if (c->enum_owner[vi].size && proven_u8str_view_eq(c->enum_owner[vi], en) && c->enum_num[vi] == lv_ && !c->enum_np[vi]) {
                                        folded_ = true; fold_v_ = (proven_i64)vi; break;
                                    }
                        }
                    }
                    if (folded_) {
                        *pos += 2;
                        ir_emit(c, IRW_CONST, fold_v_);
                    }
                    if ((to_enum || from_enum) && !folded_) {
                        (*pos)++;
                        ir_value(c, k, pos, end);
                        if (c->failed) return;
                        proven_size_t tmp = ir_hidden_local(c, nd->line);
                        if (c->failed) return;
                        ir_emit(c, IRW_STORE, (proven_i64)tmp);
                        proven_size_t *ends = low_alloc((c->nenumv + 1) * sizeof *ends); proven_size_t nend = 0;   // ★ W-20261209-2214 — 갈래 수만큼(전엔 64 칸)
                        if (!ends) { ir_fail(c, "E-IR-LIMIT", "out of memory", nd->line); return; }
                        for (proven_size_t vi = 0; vi < c->nenumv; vi++) {
                            if (!c->enum_owner[vi].size || !proven_u8str_view_eq(c->enum_owner[vi], en)) continue;
                            ir_emit(c, IRW_LOAD, (proven_i64)tmp);
                            ir_emit(c, IRW_CONST, to_enum ? c->enum_num[vi] : (proven_i64)vi);
                            ir_emit(c, IRW_EQ, 0);
                            proven_size_t nx = ir_emit(c, IRW_BRZ, 0);
                            ir_emit(c, IRW_CONST, to_enum ? (proven_i64)vi : c->enum_num[vi]);
                            ends[nend++] = ir_emit(c, IRW_BR, 0);
                            ir_at(c, nx)->a = (proven_i64)c->code.len;
                        }
                        ir_emit(c, IRW_PANIC, IR_PANIC_ENUMCAST);
                        for (proven_size_t e = 0; e < nend; e++) ir_at(c, ends[e])->a = (proven_i64)c->code.len;
                        low_free(ends);
                    }
                    if (to_enum || from_enum) {
                        if (from_enum) {   // 번호를 대상 정수 타입에 담는다 — 안 들어가면 보통의 `cast` 처럼 멈춘다
                            proven_i64 meta;
                            if (!ir_cast_target(c, tw, &meta)) { ir_fail(c, "E-IR-UNDEF", "cast target must be a sized scalar", nd->line); return; }
                            ir_emit(c, IRW_CAST, meta);
                        }
                        return;
                    }
                }
                proven_i64 meta;
                if (veq(tw, "f32")) meta = IR_CAST_F32;   // ★ RFC-0157 §8-13 — f32 로 반올림한다
                else if (veq(tw, "f64")) meta = 0;
                else if (veq(tw, "u128") || veq(tw, "i128")) meta = 16 | (veq(tw, "i128") ? IR_SGN_BIT : 0);   // ★ RFC-0151
                else {
                    // ★ newtype/스칼라 별칭으로 감싼다 — `cast node_id x`. base 폭으로 낮춘다(표현 동일).
                    if (!ir_cast_target(c, tw, &meta)) { ir_fail(c, "E-IR-UNDEF", "cast target must be a sized scalar", nd->line); return; }
                    // ★★★ **대상이 부호형이면 부호를 실어 부호 범위로 판정한다**(narrow/widen 과 같은 규율 ·
                    //   사용자 결정 2026-07-23). 전엔 cast 만 이걸 안 해 적합성 검사가 **무부호 범위**로 판정 →
                    //   `cast i8 -1` 이 [0,255] 에 −1 없다고 잘못 트랩하고 `cast i8 200`(i8 범위 [-128,127] 밖)이
                    //   통과했다. 같은폭 부호 재해석(i32↔u32)은 `bit_cast`(비트 보존)가 담당한다(RFC-0002 구별).
                    //   (부호는 ir_cast_target 이 싣는다.)
                }
                (*pos)++;
                // ★ 2026-11-10 (W-20261110-2349 · RFC-0157 §8-14) — 무타입 정수 리터럴이 2^63 이상이면(칸에서는 음수로 보인다) 부동으로
                //   갈 때 부호 없이 읽는다. `cast f64 18446744073709551615` 가 −1.0 이었다. 음수 리터럴은 `-` 로 시작하므로 갈린다.
                if (!(meta & 0xff) && *pos < end && is_atom(k[*pos])) {
                    proven_u8str_view_t lx_ = k[*pos]->tok.lex; proven_i64 lv_;
                    if (lx_.size && lx_.ptr[0] >= '0' && lx_.ptr[0] <= '9' && ir_int_lit(lx_, &lv_) && lv_ < 0) meta |= IR_SRC_UNS;
                }
                ir_value(c, k, pos, end);
                if (!ir_cast_is_identity(c, meta)) ir_emit(c, IRW_CAST, meta);
                if (!(meta & 0xff)) ir_tset_top(c, tw);   // RFC-0148 S3 — 부동으로 가는 변환의 결과는 그 부동 타입이다
                { const low_ir_rg_t g = ir_rg_of_word(c->pr, tw); ir_rg_guard(c, &g, nd->line); }   // 정본 §6.2.14 (2b)
                return;
            }
            if (veq(nd->tok.lex, "splat") || veq(nd->tok.lex, "load")) {
                // lanes/elem width come from the binding's `vec t n` type (comptime)
                if (!c->vec_lanes) { ir_fail(c, "E-IR-UNSUP", "splat/load needs a `vec n t`-typed binding context", nd->line); return; }
                proven_i64 meta = ((proven_i64)c->vec_lanes << 8) | c->vec_esz | (c->vec_flt ? IR_FLT_BIT : 0)
                                 | (c->vec_sign ? IR_SGN_BIT : 0);   // ★ 부호형 레인
                if (veq(nd->tok.lex, "splat")) {
                    ir_value(c, k, pos, end);
                    ir_emit(c, IRW_SPLAT, meta);
                } else {
                    ir_value(c, k, pos, end);   // the source (varray/slice)
                    ir_value(c, k, pos, end);   // element index
                    ir_emit(c, IRW_VLOAD, meta);
                }
                return;
            }
            // ★★★ **masked load** (RFC-0040 D3/D4, merge 의미) — `load_masked <src> <idx> <mask> <passthrough>` → vec.
            //   꼬리(tail) 안전: 켜진 lane 만 메모리를 읽고(그 lane 은 i+k < len 요구), **꺼진 lane 은 메모리를 안 읽고
            //   passthrough vec 의 그 lane 값을 가진다**(merge — 꺼진 lane 값을 프로그래머가 고른다; 0 을 원하면 zero vec).
            //   레인/esz 는 load 처럼 `vec t n` 바인딩 컨텍스트에서 온다. mask·passthrough 레인수는 그와 같아야 한다(런타임 검사).
            if (veq(nd->tok.lex, "load_masked")) {
                if (!c->vec_lanes) { ir_fail(c, "E-IR-UNSUP", "load_masked needs a `vec n t`-typed binding context", nd->line); return; }
                proven_i64 meta = ((proven_i64)c->vec_lanes << 8) | c->vec_esz | (c->vec_flt ? IR_FLT_BIT : 0)
                                 | (c->vec_sign ? IR_SGN_BIT : 0);   // ★ 부호형 레인
                ir_value(c, k, pos, end);   // the source (varray/slice)
                ir_value(c, k, pos, end);   // element index
                ir_value(c, k, pos, end);   // mask (lane predicate)
                ir_value(c, k, pos, end);   // passthrough vec (꺼진 lane 값)
                ir_emit(c, IRW_VLOADM, meta);
                return;
            }
            // ★★★ **store** (RFC-0040 — VLOAD 의 역). `store <dst> <idx> <vec>` — vec 의 레인을 배열에 되쓴다.
            //   레인/esz 는 **vec 피연산자가 실어 온다**(SELECT 처럼) — 바인딩 컨텍스트 불요, meta 없음.
            if (veq(nd->tok.lex, "store")) {
                ir_value(c, k, pos, end);   // dst (varray/slice)
                ir_value(c, k, pos, end);   // element index
                ir_value(c, k, pos, end);   // vec
                ir_emit(c, IRW_VSTORE, 0);  // unit 을 민다(문장 경로가 DROP)
                return;
            }
            // ★★★ **masked store** (RFC-0040 D3/D4) — `store_masked <dst> <idx> <vec> <mask>` → (). 꼬리 안전:
            //   **켜진 lane 만** 메모리에 쓰고(그 lane 은 i+k < len 요구) 꺼진 lane 은 안 쓴다(그 자리 보존).
            //   레인/esz 는 store 처럼 vec 피연산자가 실어 온다(meta 없음). VSTORE 의 predicate 판.
            if (veq(nd->tok.lex, "store_masked")) {
                ir_value(c, k, pos, end);   // dst (varray/slice)
                ir_value(c, k, pos, end);   // element index
                ir_value(c, k, pos, end);   // vec
                ir_value(c, k, pos, end);   // mask (lane predicate)
                ir_emit(c, IRW_VSTOREM, 0); // unit 을 민다(문장 경로가 DROP)
                return;
            }
            // ★ **식 자리의 파이프라인** — `var t be u64 pipe xs do … count . end` (RFC-0010 §6.1).
            //   헤디드 블록이므로 `make` 처럼 식으로 온다. 값을 남긴다(as_value=true).
            if (veq(nd->tok.lex, "pipe")) {
                if (*pos < end && k[*pos] && k[*pos]->kind == LOW_CST_FORM) { ir_pipe(c, k[(*pos)++], 0, true); return; }
                // ★ 2026-10-01 — 원천이 괄호 식이면(`pipe (pick xs) do … end`) 파서가 괄호와 블록을 따로 둔다. 둘을 한 폼처럼
                //   건넨다 — 전엔 `--check` 는 초록인데 «낮출 수 없다» 로 떨어졌다(RFC-0121 §6.3 의 준비 차례 시험이 드러냈다).
                if (*pos + 1 < end && k[*pos] && k[*pos]->kind == LOW_CST_GROUP && k[*pos + 1] && k[*pos + 1]->kind == LOW_CST_BLOCK) {
                    low_cst_t tmp = { .kind = LOW_CST_FORM, .kids = (low_cst_t **)&k[*pos], .nkids = 2, .line = k[*pos]->line };
                    *pos += 2; ir_pipe(c, &tmp, 0, true); return;
                }
                if (nd->kind == LOW_CST_FORM) { ir_pipe(c, nd, 1, true); return; }
                ir_fail(c, "E-IR-UNSUP", "`pipe` needs a source and a `do … end` block", nd->line); return;
            }
            if (veq(nd->tok.lex, "bulk") ||
                (veq(nd->tok.lex, "parallel") && *pos < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "bulk"))) {
                bool is_par = veq(nd->tok.lex, "parallel");
                if (*pos < end && k[end - 1] && k[end - 1]->kind == LOW_CST_BLOCK) {
                    low_cst_t tmp = { .kind = LOW_CST_FORM, .kids = (low_cst_t **)&k[*pos - 1],
                                      .nkids = end - (*pos - 1), .line = nd->line };
                    *pos = end;
                    ir_bulk(c, &tmp, is_par, true);
                    return;
                }
                ir_fail(c, "E-IR-UNSUP", "`bulk` needs a source and a `do … end` block", nd->line); return;
            }
            // ★★★ **총체형 `pop`** (RFC-0016 §160) — `pop <stack>` → option T (비었으면 none).
            //   ★ arity 표에 넣으면 안 된다: `pop s into v`(부분형, while 조건)가 **같은 이름의 다른 모양**이라
            //     표(이름당 모양 하나)가 그것을 깨뜨린다. 그래서 여기 특수형으로 둔다 — 표는 모양이 하나일 때만.
            // ★★★ **`complement s`** (RFC-0010 §6.7.1) — 여집합. **폭을 immediate 로 박는다**:
            //   VM 과 네이티브가 **같은 마스크**를 써야 하고, 네이티브 빠른 경로는 비트셋을 폭 없는
            //   워드로 낮추므로 런타임에 폭을 알 수 없다. 바인딩 타입(`var c be bitset 8 …`)이 준다.
            if (veq(nd->tok.lex, "bitset_complement")) {
                // ★ 폭은 **피연산자 s** 의 것이다(F5): `complement s` 의 여집합 폭은 결과 바인딩이
                //   아니라 s 가 정한다. 피연산자 폭을 못 알면 바인딩 폭으로 후퇴한다(종전 동작).
                proven_u8 op_w = (*pos < end) ? ir_operand_bset_w(c, k[*pos]) : 0;
                proven_u8 comp_w = op_w ? op_w : c->bset_w;
                if (!comp_w) {
                    ir_fail(c, "E-IR-UNSUP",
                            "`bitset_complement` needs to know the set's WIDTH, and it reads that from the "
                            "operand's (or the binding's) declared type — write `var <name> bitset <n> . "
                            "be bitset_complement <s> .` (the complement of a `bitset 8` must not light the upper "
                            "56 bits, so the width is part of the answer, not a detail; RFC-0010 §6.7.1)", nd->line);
                    return;
                }
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_BCOMPL, (proven_i64)comp_w);
                return;
            }
            if (veq(nd->tok.lex, "pop")) {
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_SPOP, 0);
                return;
            }
            // ★★★ **target intrinsic `avg`** (RFC-0040 D5) — `avg <va> <vb>` → 레인별 라운딩 평균
            //   (a+b+1)>>1. x86 pavgb/pavgw · ARM vrhadd 의 의미. **widening 이라 portable 합성 불가**
            //   (u8 레인에서 a+b 가 넘친다) — 그래서 특수 명령이고 D5 대상이다. 격리: `unsafe target <iset>`
            //   안에서만(ck_target_intrin 이 강제). 비트-정확 ⇒ VM·C 가 같은 값 ⇒ diff-sweep 로 검증된다.
            if (veq(nd->tok.lex, "lane_avg")) {
                ir_value(c, k, pos, end);
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_VAVG, 0);
                return;
            }
            // ★★★ **레인 재배열** (RFC-0040) — 모두 **새 벡터를 낸다**(복사, 값 의미). 레인수는 vec 이 실어 온다.
            if (veq(nd->tok.lex, "lane_reverse")) {     // lane_reverse <vec> — 레인 역순
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_VREVERSE, 0);
                return;
            }
            if (veq(nd->tok.lex, "lane_rotate")) {      // lane_rotate <vec> <n> — n칸 회전(comptime)
                ir_value(c, k, pos, end);
                proven_i64 rn = 0;
                if (*pos < end && is_atom(k[*pos]) && ir_int_lit(k[*pos]->tok.lex, &rn)) (*pos)++;
                else { ir_fail(c, "E-IR-UNSUP", "lane_rotate needs a compile-time lane count: `lane_rotate <vec> <n>`", nd->line); return; }
                ir_emit(c, IRW_VROTATE, rn);
                return;
            }
            if (veq(nd->tok.lex, "shuffle")) {          // shuffle <vec> <i0> <i1> … — 임의 comptime 순열
                ir_value(c, k, pos, end);
                proven_i64 meta = 0, cnt = 0;
                while (*pos < end && is_atom(k[*pos])) {
                    proven_i64 ix;
                    if (!ir_int_lit(k[*pos]->tok.lex, &ix)) break;
                    if (cnt >= 8 || ix < 0 || ix > 15) { ir_fail(c, "E-IR-UNSUP", "shuffle lane index out of range (0..15, up to 8 lanes)", nd->line); return; }
                    meta |= (ix & 0xf) << (4 * cnt); cnt++; (*pos)++;
                }
                if (cnt == 0) { ir_fail(c, "E-IR-UNSUP", "shuffle needs comptime lane indices: `shuffle <vec> <i0> <i1> …`", nd->line); return; }
                meta |= (cnt << 32);
                ir_emit(c, IRW_VSHUFFLE, meta);
                return;
            }
            // ★★★ **native_lanes** (RFC-0040 D5 §120) — `native_lanes <t>` → **comptime int**: 이 target 의
            //   원소 t 에 대한 네이티브 벡터 폭(레인 수). 성능-이식 코드가 target 최적 폭을 질의한다.
            //   ★ comptime 이라 IRW_CONST 로 **정수 리터럴로 확장**된다 — 백엔드 무변경, VM·C 가 같은 값을 굽는다
            //   (같은 target 프로파일) ⇒ 오라클 안전. SIMD 없는 target(simd_bytes=0)은 **1**(scalar fallback).
            if (veq(nd->tok.lex, "native_lanes")) {
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", "native_lanes needs a scalar type: `native_lanes <t>`", nd->line); return; }
                proven_u8 esz = ir_field_size(k[*pos]->tok.lex);
                if (!esz) { ir_fail(c, "E-IR-UNDEF", "native_lanes element type must be a sized scalar", nd->line); return; }
                (*pos)++;
                proven_u8 sb = low_ir_target()->simd_bytes;
                proven_i64 lanes = sb ? (proven_i64)(sb / esz) : 1;   // SIMD 없으면 scalar fallback = 1 레인
                if (lanes > 16) lanes = 16;   // ★ 도구가 실제로 만들 수 있는 폭만 답한다(레인 배열 상한)
                ir_emit(c, IRW_CONST, lanes);
                return;
            }
            // ★★ `size_of <t>` → **comptime 정수**: t 한 개가 차지하는 바이트 수 (RFC-0084).
            //   제네릭 컨테이너가 원소 n 개의 자리를 바이트로 요구할 때 이것이 없으면
            //   **최대 폭으로 잡는 수밖에 없다** — `gvec u8` 이 8배를 쓰게 된다. 비용이 보이려면
            //   비용을 **물을 수 있어야** 한다. native_lanes 와 같은 기계(상수로 접힌다) ⇒ 오라클 안전.
            if (veq(nd->tok.lex, "size_of")) {
                if (*pos < end && !is_atom(k[*pos]) && k[*pos]->kind == LOW_CST_GROUP) {
                    ir_fail(c, "E-IR-UNDEF", "size_of needs a SIZED type (a scalar, or a VIEWABLE struct the unit declares) — a type of more than one word (`slice u8`, `option u64`) has no fixed byte layout to answer with", nd->line); return; }
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", "size_of needs a type word: `size_of <t>`", nd->line); return; }
                proven_i64 sz = ir_field_size(k[*pos]->tok.lex);
                if (!sz) {   // ★ 구조체도 답한다 — 레이아웃이 있으면 크기가 있다.
                    //   ★ W-20261117 (W-20261116-1800 D3) — 255 바이트 위의 구조체도 답한다(배치는 16 비트까지 센다).
                    bool sf; proven_size_t si = ir_struct_find(c->out, k[*pos]->tok.lex, &sf);
                    if (sf && c->out->structs[si].viewable && c->out->structs[si].total)
                        sz = c->out->structs[si].total;
                    // ★ RFC-0135 D13 — 펼치기가 지은 `(size_of T)`(할당기에 받을 바이트 수)만 그림자 배치의 크기를 묻는다.
                    //   사람이 적은 `size_of` 는 여전히 바이트 배치가 있는 타입에만 답한다.
                    if (!sz && sf && nd->synth) {
                        proven_i32 gi = ir_alloc_shadow(c->out, si);
                        if (gi >= 0) sz = c->out->structs[gi].total;
                    }
                }
                if (!sz) { ir_fail(c, "E-IR-UNDEF", "size_of needs a SIZED type (a scalar, or a VIEWABLE struct the unit declares) — it does not answer for slices or views, whose size is not a property of the type", nd->line); return; }
                (*pos)++;
                ir_emit(c, IRW_CONST, (proven_i64)sz);
                return;
            }
            // ★★ W-20261116-1800 D3 (소유자 «align_of 비슷한것들 … 있어야 하는 기능») — `align_of <t>` · `offset_of <구조체> <칸>` → **comptime 정수**.
            //   `size_of` 와 같은 자리(바이트 배치가 있는 타입)에만 답한다. 정렬은 배치가 쓴 실효 정렬(`align n` · `layout packed` 를 따른 것),
            //   칸의 자리는 배치가 놓은 바이트 오프셋이다(정본 §6.3.8 (1a)(1b)).
            if (veq(nd->tok.lex, "align_of") || veq(nd->tok.lex, "offset_of")) {
                bool off_q = veq(nd->tok.lex, "offset_of");
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", off_q ? "offset_of needs a struct and a field: `offset_of <struct> <field>`" : "align_of needs a type word: `align_of <t>`", nd->line); return; }
                proven_u8str_view_t tw = k[*pos]->tok.lex;
                proven_i64 v = 0;
                bool sf; proven_size_t si = ir_struct_find(c->out, tw, &sf);
                const low_ir_struct_t *st = (sf && c->out->structs[si].viewable && c->out->structs[si].total) ? &c->out->structs[si] : NULL;
                if (off_q) {
                    if (!st) { ir_fail(c, "E-IR-UNDEF", "offset_of needs a struct with a byte layout (a VIEWABLE struct the unit declares)", nd->line); return; }
                    if (*pos + 1 >= end || !is_atom(k[*pos + 1])) { ir_fail(c, "E-IR-UNSUP", "offset_of needs a field name: `offset_of <struct> <field>`", nd->line); return; }
                    proven_u8str_view_t fw = k[*pos + 1]->tok.lex; bool ff = false;
                    for (proven_size_t q = 0; q < st->nf && !ff; q++) if (proven_u8str_view_eq(st->f[q].name, fw)) { v = st->f[q].off; ff = true; }
                    if (!ff) { ir_fail(c, "E-TYPE-FIELD", "offset_of: this struct has no field of that name", nd->line); return; }
                    *pos += 2;
                } else {
                    v = ir_field_size(tw);
                    if (veq(tw, "bool")) v = 1;
                    if (!v && st) v = st->align ? st->align : 1;
                    if (!v) { ir_fail(c, "E-IR-UNDEF", "align_of needs a SIZED type (a scalar, or a VIEWABLE struct the unit declares) — it does not answer for slices or views", nd->line); return; }
                    (*pos)++;
                }
                ir_emit(c, IRW_CONST, v);
                return;
            }
            // ★★★★★ **`segments` 짓기 — 기존 op 으로 탈설탕된다** (RFC-0104 §8-8 · 나머지 둘은 RFC-0150 Q3 에서 라이브러리로).
            //   새 옵코드 0: 뷰는 백업·서술자 두 슬라이스를 든 구조체이고, 그 그릇은 이미 있다.
            //     view_segments b d  →  make segments do back b . descs d . end
            //     (조각 수 · i 번째 조각은 lib/segview.low 가 칸 `descs` · `back` 을 읽어 짓는다)
            //   ☞ 서술자는 `slice u64` 에 (at, n) 쌍이다 — **새 구조체 타입도 안 만든다**.
            // ★★★★★ **prefetch — 유일하게 승격된 특례** (RFC-0104 §8-14).
            //   `prefetch <슬라이스> <색인>` — 순수 힌트다. 값을 안 남긴다.
            if (veq(nd->tok.lex, "prefetch")) {
                ir_value(c, k, pos, end);      // 슬라이스
                ir_value(c, k, pos, end);      // 색인
                ir_emit(c, IRW_PREFETCH, 0);
                return;
            }
            if (veq(nd->tok.lex, "stack_count")) {   // RFC-0150 Q3 — 옛 `count <스택>`; 셈은 비트셋 판과 같은 IRW_COUNT 다
                if (*pos < end && veq(ir_operand_kindword(c, k[*pos]), "bitset")) {   // RFC-0150 §8-29
                    ir_fail(c, "E-TYPE-ARG", "`stack_count` counts the elements of a stack — this is a bitset: write `bitset_count <set> .`", nd->line);
                    return;
                }
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_COUNT, 0);
                return;
            }
            if (veq(nd->tok.lex, "view_segments")) {
                if (!ir_room_makes(c->out)) {
                    ir_fail(c, "E-IR-UNSUP", "too many make sites", nd->line); return;
                }
                proven_size_t my = c->out->nmakes++;
                low_ir_make_t mk = { .type_name = proven_u8str_view_from_cstr("segments"), .nfields = 0 };
                IR_MKADD(c, mk, proven_u8str_view_from_cstr("back"));
                IR_MKADD(c, mk, proven_u8str_view_from_cstr("descs"));
                ir_value(c, k, pos, end);      // 백업 슬라이스
                ir_value(c, k, pos, end);      // 서술자 슬라이스 (at, n) 쌍
                c->out->makes[my] = mk;
                ir_emit(c, IRW_MAKE, (proven_i64)my);
                return;
            }
            // ☞ 옛 `segs` · `seg` 는 라이브러리 `segview` 의 `piece_count` · `piece` 다(RFC-0150 Q3) — 칸 읽기와 잘라내기로 쓰인다.
            if (veq(nd->tok.lex, "view_array")) {
                // ★ RFC-0155 §5.3 (2026-10-29 · 소유자 «줄 보기부터 권고대로») — `view_array (array T M) b` 는 바이트 위의 **줄 보기**다.
                //   원소 하나가 줄 하나(M × |T| 바이트)이고 결과는 줄의 나열과 같은 `slice (array T M)`(IRW_VARRAY + IR_ROW_BIT).
                //   조건은 `view_array T` 와 같다: 길이가 줄 바이트의 배수(아니면 두 뒤끝이 E-VM-VIEW) · T 는 `plain`(`bool` 은 E-TYPE-BITCAST).
                //   출처는 `b` 다 — 검사층의 뷰 규칙(정본 §8 (8a))이 `view_array` 그대로 본다. 새 출처 규칙이 없다.
                if (*pos < end && !is_atom(k[*pos])) {
                    const low_cst_t *rt = k[*pos];
                    while (rt && rt->kind == LOW_CST_GROUP && rt->nkids == 1) rt = rt->kids[0];
                    proven_i64 rm = 0;
                    if (!(rt && rt->kind == LOW_CST_FORM && rt->nkids == 3 && is_atom(rt->kids[0]) && veq(rt->kids[0]->tok.lex, "array") &&
                          is_atom(rt->kids[2]) && ir_int_lit(rt->kids[2]->tok.lex, &rm) && rm > 0)) {
                        ir_fail(c, "E-IR-UNSUP", "`view_array` takes a type word or a row `array <m> <type>` with m a literal of 1 or more", nd->line); return;
                    }
                    proven_u8str_view_t ity = { 0 }; proven_u64 rb_s = 0; proven_u8 sub_s = 0;   // ★ RFC-0155 §8-6 — 줄이 다시 줄이어도 된다
                    {
                        const low_cst_t *lf = rt->kids[1];
                        while (!is_atom(lf)) { while (lf->kind == LOW_CST_GROUP && lf->nkids == 1) lf = lf->kids[0]; if (lf->kind != LOW_CST_FORM || lf->nkids != 3) break; lf = lf->kids[1]; }
                        if (is_atom(lf)) ity = lf->tok.lex;
                    }
                    if (veq(ity, "bool")) {
                        ir_fail(c, "E-TYPE-BITCAST", "`view_array array <m> bool` reads bytes as they are — a byte other than 0 or 1 would be a bool that is "
                                "neither true nor false. View the rows as `u8` (canon 8.7.1)", nd->line);
                        return;
                    }
                    proven_u8 ie = ir_field_size(ity);
                    if (!ie || ity_of_word(ity).bits == 0) { ir_fail(c, "E-IR-UNDEF", "a row view's cell type is a sized number (`u8` … `u64`, `i8` … `i64`, `f32`, `f64`)", nd->line); return; }
                    if (!ir_row_shape(c->out, rt, &ity, &rb_s, &sub_s)) { ir_fail(c, "E-IR-UNSUP", "a row this long cannot be viewed (at most 16 MiB a row)", nd->line); return; }
                    proven_i64 vmeta = ir_row_meta(ity, rb_s, sub_s);
                    (*pos)++;
                    ir_value(c, k, pos, end);
                    ir_emit(c, IRW_VARRAY, vmeta);
                    return;
                }
                // `view_array T b` — T = sized scalar **또는 viewable 구조체**; bytes → typed array
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", "view_array needs a type word", nd->line); return; }
                proven_u8 esz = ir_field_size(k[*pos]->tok.lex);
                proven_i64 meta = 0;
                if (veq(k[*pos]->tok.lex, "bool")) {   // ★ RFC-0150 §8-31 — 바이트를 그대로 읽으므로 원소는 `plain` 이어야 한다(view 와 같은 까닭)
                    ir_fail(c, "E-TYPE-BITCAST", "`view_array bool` reads bytes as they are — a byte other than 0 or 1 would be a bool that is "
                            "neither true nor false. View the bytes as `u8` and compare with 0 (canon 8.7.1)", nd->line);
                    return;
                }
                if (esz) {
                    meta = esz | (ir_is_float_ty(k[*pos]->tok.lex) ? IR_FLT_BIT : 0)
                              | (ity_of_word(k[*pos]->tok.lex).sign ? IR_SGN_BIT : 0);
                } else {
                    // ★★ **구조체 원소** (2026-07-26 · RFC-0084 §10 이 막혔던 자리).
                    //   기계장치는 **이미 있었다** — VM·C 백엔드 둘 다 IR_STRUCT_BIT 를 읽어
                    //   `index` 가 정수 대신 **구조체 뷰**를 준다(진입에서 `slice <struct>`
                    //   파라미터를 감쌀 때 쓰던 바로 그 경로). 표면만 안 이어져 있었고,
                    //   그래서 제네릭 컨테이너가 스칼라에 갇혀 있었다.
                    bool sf; proven_size_t si = ir_struct_find(c->out, k[*pos]->tok.lex, &sf);
                    if (!sf || !c->out->structs[si].viewable || !c->out->structs[si].total) {
                        ir_fail(c, "E-IR-UNDEF",
                                "view_array element type must be a SIZED scalar or a VIEWABLE struct "
                                "(a struct whose fields all have a byte layout — no slices, no owned "
                                "handles, at most 65535 bytes). A type with no layout has no array either",
                                nd->line);
                        return;
                    }
                    {   // ★ RFC-0150 §8-31 — 원소 구조체에 `bool` · 열거 칸이 있으면 `view` 처럼 거절한다(조각에는 `try_view` 가 없다)
                        low_ir_cfield_t cf_[4]; proven_size_t nc_ = low_ir_struct_cfields(c->out, si, cf_, 4);
                        if (nc_) {
                            ir_fail(c, "E-TYPE-BITCAST", "`view_array` reads the bytes as they are, and this struct has a `bool` or enum field — "
                                    "a bad byte would be a value that is no value. Lay the elements one at a time with `try_view` "
                                    "(it checks those fields), or declare the field as a number (canon 6.2.13 (9))", nd->line);
                            return;
                        }
                    }
                    meta = IR_SMETA_SZ(c->out->structs[si].total) | IR_STRUCT_BIT | ((proven_i64)si << 20);
                }
                (*pos)++;
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_VARRAY, meta);
                return;
            }
            // ★ SPEC-004 §190 T0 — `bit_cast t v`: **같은 폭 plain↔plain** 의 무비용 재해석.
            //   plain 이 아닌 것(bool·enum: trap representation 이 있다)은 안전 퍼닝 대상이 아니다.
            // ★ `panic "msg" .` — 즉시 트랩. **복구 불가**다(계약 위반도, 테스트 실패도 아니다).
            if (veq(nd->tok.lex, "panic")) {
                proven_size_t si = 0;
                if (*pos < end && is_atom(k[*pos]) && k[*pos]->tok.kind == LOW_TOK_STRING) {
                    proven_u8str_view_t msg = low_tok_body(&k[(*pos)++]->tok);
                    si = c->out->nstrs;
                    for (proven_size_t i = 0; i < c->out->nstrs; i++)
                        if (proven_u8str_view_eq(c->out->strs[i], msg)) { si = i; break; }
                    if (si == c->out->nstrs) {
                        if (!ir_room_strs(c->out)) { ir_fail(c, "E-IR-UNSUP", "too many string literals", nd->line); return; }
                        c->out->strs[c->out->nstrs++] = msg;
                    }
                } else { si = IR_PANIC_NOMSG; }   // 메시지 없는 panic
                ir_emit(c, IRW_PANIC, (proven_i64)si);
                return;
            }
            // ★ `expect <cond> .` — **테스트의 단언**. 거짓이면 실패한다.
            //   ASSERT 의 a = 4: 진입 requires(0) · ensures(1) · errors…when(2) 과 구별한다.
            //   (구별해야 진단이 **누구의 잘못인지** 말할 수 있다 — 계약 위반이 아니라 **테스트 실패**다.)
            if (veq(nd->tok.lex, "expect")) {
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_ASSERT, 4);
                return;
            }
            if (veq(nd->tok.lex, "bit_cast")) {
                if (*pos >= end || !is_atom(k[*pos])) {
                    ir_fail(c, "E-IR-UNSUP", "bit_cast needs a target type name", nd->line); return;
                }
                proven_u8str_view_t tn = k[*pos]->tok.lex;
                proven_u8 sz = ir_field_size(tn);
                // ★★★★ **`plain` 인가를 "폭 표에 없는가" 로 대신 묻고 있었다** (RFC-0092).
                //   바로 아래 진단문이 *"bool 은 trap 표현이 있어 plain 이 아니다"* 라고
                //   **정확히 적어 두고**, 판정은 `ir_field_size(bool) == 0` 이라는 **빈칸에
                //   얹혀** 있었다. bool 에 1 바이트를 주자 그 빈칸이 메워지면서 규칙이
                //   조용히 사라졌다 — 골든이 잡았다(`[FAIL] bit_cast plain`).
                //   ☞ **우연히 성립하던 판정은 그 우연이 사라지는 날 조용히 뒤집힌다.**
                //     말한 것과 검사한 것을 같게 만든다: plain 여부를 **직접** 묻는다.
                bool plain = sz != 0 && !veq(tn, "bool");
                if (!plain) {
                    ir_fail(c, "E-TYPE-BITCAST",
                            "bit_cast's target must be a `plain` scalar type — every bit pattern "
                            "valid, no padding. bool/enum have trap representations "
                            "and are NOT plain, so they are outside safe punning", nd->line);
                    return;
                }
                bool flt = ir_is_float_ty(tn);
                bool sgn = !flt && (tn.size && tn.ptr[0] == 'i');
                proven_i64 meta = (proven_i64)sz | (flt ? IR_FLT_BIT : 0) | (sgn ? IR_SGN_BIT : 0);
                (*pos)++;
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_BITCAST, meta);
                return;
            }
            if (veq(nd->tok.lex, "view") || veq(nd->tok.lex, "try_view") || veq(nd->tok.lex, "encode") || veq(nd->tok.lex, "encode_canonical")) {
                // `view T b` / `try_view T b` / `encode T v` — T = declared sized struct
                low_irw_t w = veq(nd->tok.lex, "view") ? IRW_VIEW
                            : veq(nd->tok.lex, "try_view") ? IRW_TRYVIEW : IRW_ENCODE;
                if (*pos >= end || !is_atom(k[*pos])) { ir_fail(c, "E-IR-UNSUP", "view/encode needs a struct type name", nd->line); return; }
                bool sfound; proven_size_t si = ir_struct_find(c->out, k[*pos]->tok.lex, &sfound);
                if (!sfound) {
                    ir_fail(c, "E-IR-UNDEF", "view/encode needs a declared struct type — this name is not one", nd->line);
                    return;
                }
                if (!c->out->structs[si].viewable) {
                    // ★ RFC-0150 §8-30 (2026-10-17) — 무엇이 모자란지 말한다. 옛 문장 «not a declared sized struct» 는 열거 칸 하나 때문에
                    //   거절된 구조체를 «선언되지 않았다» 로 읽게 했다.
                    ir_fail(c, "E-IR-UNDEF",
                            "this struct has no byte layout, so it cannot be laid over bytes (`view` / `try_view`) or written to them "
                            "(`encode`) — every field must be a sized number (u8…u64, i8…i64, f32, f64), a fixed array of them or a struct "
                            "of such fields; an enum, a slice, an option, an owned handle or a `bits` field whose width is not 8, 16, 32 or 64 has no fixed bytes "
                            "(canon 6.2.13)", nd->line);
                    return;
                }
                // ★★★ RFC-0150 §8-30 — **얹어 읽는 구조체의 칸은 모두 `plain` 이어야 한다**(정본 §8.7.1 (2)·(3)). 뷰는 남의 바이트를
                //   그대로 읽으므로 `bool` 칸은 0 · 1 아닌 바이트를 받는다 — 바이트 2 를 읽은 칸이 `if` 로는 참, `eq … true` 로는
                //   거짓, `not` 으로도 거짓이었다(VM · 네이티브 같음). `bit_cast bool` 을 막은 까닭과 같다. 적어 내리는 `encode` 는
                //   제 값을 쓰므로 된다. 안에 든 구조체의 칸도 본다.
                if (w == IRW_VIEW) {   // ★ RFC-0150 §8-31 (2026-10-18) — `try_view` 는 `bool` 칸의 바이트를 재고 0 · 1 이 아니면 `none` 이다
                    const proven_u8str_view_t bad = ir_not_plain(c->out, si, 0);
                    if (bad.size) {
                        ir_fail(c, "E-TYPE-BITCAST",
                                "a view reads the bytes as they are, and this struct has a `bool` or enum field — a byte other than "
                                "0 or 1 would be a bool that is neither true nor false, a number no variant has would be no variant. "
                                "Every field of a viewed struct must be `plain` (canon 8.7.1, as for `bit_cast`): use `try_view`, "
                                "which checks such fields and gives `none` for bad bytes, or declare the field as a number", nd->line);
                        return;
                    }
                }
                (*pos)++;
                // ★★★ **`view T .` — 피연산자가 없다** (RFC-0042 §8-2). 그러면 블록은 **타입 자신의
                //   기저 주소**에서 열린다. 새 낱말 0: 없는 것이 곧 뜻이다("바이트를 안 준다 =
                //   디바이스가 이미 어디 있는지 타입이 안다").
                //   ★ `try_view`/`encode` 에는 이 폼이 없다 — try_view 는 *길이가 모자랄 수 있는*
                //     바이트를 재는 것이고, 기저 주소에는 잴 길이가 없다(장치는 거기 있거나 없다).
                if (w == IRW_VIEW && *pos >= end) {
                    const low_ir_struct_t *ms = &c->out->structs[si];
                    if (ms->is_reserve) {
                        // ★★★★ **예약된 정적 블록**(RFC-0039 §9-2 갈래①). 주소는 링커가 준다.
                        //   ☞ **프리스탠딩 전용**이다 — 호스트에서 전역 가변 블록을 여는 것은
                        //     이 언어가 의도적으로 안 준 것이고, T1 의 논증(ISR 이 루프에 닿아야
                        //     한다)은 베어메탈에서만 선다. 넓히려면 그때 다시 논증한다.
                        if (!low_ir_target()->no_heap) {
                            ir_fail(c, "E-RESERVE-NOHOST",
                                    "`storage reserved .` opens a block of STATIC storage, and that is granted "
                                    "only on a bare-metal target. Under an OS the program has an "
                                    "allocator and a caller to hand it memory (RFC-0043); the reason "
                                    "this exists is that an ISR has NEITHER — it takes no parameters "
                                    "and there is no module-level mutable state. Build for a "
                                    "bare-metal target, or pass the bytes in (`view T <slice>`). "
                                    "Sibling of E-MMIO-NOHOST (RFC-0039 §9-2)", nd->line);
                            return;
                        }
                        // ★ **권한 검사는 여기 없다** — `ck_reserve`(low_check.c)가 CST 에서 한다.
                        //   이 저장소의 관례다: 권한은 **서명**의 성질이고 서명은 CST 가 안다
                        //   (E-MMIO-NOCAP · E-ISR-CALLED 이 같은 자리에 산다).
                        ir_emit(c, IRW_RESBLK, (proven_i64)si);
                        ir_emit(c, IRW_VIEW, (proven_i64)si);
                        return;
                    }
                    if (!ms->is_mmio) {
                        ir_fail(c, "E-MMIO-NOBASE",
                                "`view <T> .` with no bytes opens the block at the TYPE's own base "
                                "address, but this struct declares no `mmio <base> .`. A map with no "
                                "origin maps nothing — either give the bytes (`view T <slice>`) or "
                                "give the type a base (RFC-0042 D2/§8-2)", nd->line);
                        return;
                    }
                    // ★ 절대 주소는 **그 장치를 가진 기계**에서만 뜻이 있다. 호스트 빌드에서 이것을
                    //   내면 방출된 C 가 0x40020000 을 역참조한다 — 검사기가 통과시킨 프로그램을
                    //   기계가 못 돈다. E-CAP-NOHOST 와 같은 논증의 **반대 방향**이다.
                    if (!low_ir_target()->no_heap) {
                        ir_fail(c, "E-MMIO-NOHOST",
                                "this opens a register block at an ABSOLUTE address, but the build "
                                "target is HOSTED. Under an OS that address is not the device — it is "
                                "someone else's memory or nothing at all, and the program would fault "
                                "rather than blink. Build for a bare-metal target (`--target cortex_m`), "
                                "or hand the bytes in (`view T <slice>`) as the host tests do. "
                                "Sibling of E-CAP-NOHOST (RFC-0038 · RFC-0042 §8-2)", nd->line);
                        return;
                    }
                    ir_emit(c, IRW_MMIOBLK, (proven_i64)si);
                    ir_emit(c, IRW_VIEW, (proven_i64)si);
                    return;
                }
                ir_value(c, k, pos, end);   // the byte slice (view) / the value (encode)
                proven_size_t esi = si;   // ★ W-20261116-1800 D1 — `encode_canonical` 은 정규 배치 그림자로 적는다
                if (veq(nd->tok.lex, "encode_canonical")) {
                    proven_i32 g = ir_canon_shadow(c->out, si, 0);
                    if (g < 0) { ir_fail(c, "E-IR-UNDEF", "encode_canonical needs a struct with a byte layout (its fields: numbers, bool, enums with a width, fixed arrays and such structs)", nd->line); return; }
                    esi = (proven_size_t)g;
                }
                ir_emit(c, w, (proven_i64)esi);
                return;
            }
            if (veq(nd->tok.lex, "stack_new")) {
                // `stack_new R capacity n` (RFC-0049 surface) — the region argument is
                // erased at lowering (VM pools stand in for arenas); capacity is a marker
                // ★★★ RFC-0112 D8(7) (WO-0219) — 뿌리 피연산자와 `capacity` 표식은 **적어야** 한다. 전엔 둘 다 건너뛰었다:
                //   `stack_new capacity 4` 가 영역 없이 돌았고 `stack_new r 4` 가 표식 없이 돌았다(코퍼스 0 자리).
                //   영역 블록 이름은 받지 않는다 — 검사기가 `stack_new` 의 이름을 **영역 매개변수**로만 인정한다(E-REGION-UNDEF).
                if (*pos < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "capacity")) {
                    ir_fail(c, "E-ALLOC-NOROOT",
                            "`stack_new` needs the REGION it takes the stack from as its first operand — "
                            "`stack_new <region parameter> capacity <n>`. There is no ambient region: the op "
                            "must receive one (`input r region T . .`) and name it (RFC-0112 D8(7) · RFC-0043 D1)",
                            nd->line);
                    return;
                }
                if (*pos < end && is_atom(k[*pos])) (*pos)++;                                           // region name
                if (!(*pos < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "capacity"))) {
                    ir_fail(c, "E-ALLOC-CAPACITY-MARK",
                            "`stack_new` spells its size with the `capacity` marker — `stack_new r capacity 16`. "
                            "The marker is required (RFC-0112 D8(7)): without it the region and the size are two "
                            "bare operands a reader has to count", nd->line);
                    return;
                }
                (*pos)++;                                                                               // marker
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_SNEW, 0);
                return;
            }
            if (nd->tok.lex.size >= 8 && memcmp(nd->tok.lex.ptr, "machine.", 8) == 0) {
                bool mf;                                   // RFC-0054: comptime 상수(값 위치)
                proven_i64 mv = ir_machine(nd->tok.lex, &mf);
                if (!mf) { ir_fail(c, "E-CFG-UNKNOWN-PROP", "no such machine property", nd->line); return; }
                ir_emit(c, IRW_CONST, mv);
                return;
            }
            // ★★★ **수신자 우선 호출** — `s..area 2`  ≡  `rect.area s 2` (RFC-0062).
            //
            //   파서가 이미 나무를 세웠다: FORM(area, [ATOM area(METHOD), 수신자, 인자…]).
            //   여기서는 **수신자의 선언 타입**으로 진짜 op 이름 `<타입>.area` 를 찾는다.
            //
            //   ★ 이것이 이름공간을 아낀다: `rect.area` 와 `circle.area` 가 공존하고,
            //     전역 이름 `area` 는 **아무도 안 태운다.**
            //   ★ 그리고 헷갈릴 수 없다: 지역이 타입 이름을 가릴 수 없으므로(E-NAME-SHADOW)
            //     `rect.area` 의 첫 마디는 **언제나 타입**이다(RFC-0060 R7 과 같은 논증).
            // ★★★★★ **`method` 전위** (2026-08-25 · 소유자 결정)
            //   `method 인스턴스 마디… 이름 인자… .`  ≡  `인스턴스.마디….이름 인자…` (`..`)
            //
            //   ☞ 붙은 점을 없애면서 메서드도 **전위 하나로** 모은다 — `field` 와 짝이다.
            //   ★ **새 해소 규칙을 짓지 않는다.** 아래 `LOW_TOK_METHOD` 자리가 이미
            //     *"수신자의 타입을 따라가 `<타입>.<이름>` 을 찾는"* 기계를 갖고 있다.
            //     그래서 여기서는 **모양만 그 자리로 옮겨** 준다 — 마디들을 붙임 점으로 이어
            //     하나의 원자로 만들고, 이름을 메서드 토큰으로 세운다.
            //     두 벌로 지으면 갈린다(교훈 7).
            //   ★★ 어디까지가 마디이고 어디부터가 인자인가: **낱말 원자가 이어지는 동안이
            //     마디+이름**이고, 그중 **마지막이 이름**이다. 인자는 그 뒤 전부다.
            if (nd->tok.kw == LOW_KW_NONE && veq(nd->tok.lex, "method")) {
                if (*pos + 1 >= end) {
                    ir_fail(c, "E-METHOD-RECV",
                            "`method` needs a receiver and a name: "
                            "`method <value> <member…> <name> <args…>`", nd->line);
                    return;
                }
                // ★ 수신자가 **맨 이름이 아니면**(사슬 `method (method x grow 2) area`)
                //   기존 `..` 기계로 넘긴다 — 그쪽이 *"앞 op 의 출력 타입"* 을 이미 안다.
                //   여기서 같은 것을 또 짓지 않는다(교훈 7).
                if (!is_atom(k[*pos])) {
                    if (*pos + 1 >= end || !is_atom(k[*pos + 1])) {
                        ir_fail(c, "E-METHOD-RECV",
                                "`method` needs a name after the receiver", nd->line);
                        return;
                    }
                    low_token_t mt3 = k[*pos + 1]->tok;
                    mt3.kind = LOW_TOK_METHOD;
                    low_cst_t mnode3 = *k[*pos + 1];
                    mnode3.tok = mt3; mnode3.kind = LOW_CST_ATOM; mnode3.nkids = 0;
                    low_cst_t *kk3[LOW_MAX_PARAMS + 3];
                    proven_size_t nn3 = 0;
                    kk3[nn3++] = &mnode3;
                    kk3[nn3++] = (low_cst_t *)k[*pos];
                    for (proven_size_t q = *pos + 2; q < end && nn3 < LOW_MAX_PARAMS + 3; q++)
                        { kk3[nn3++] = (low_cst_t *)k[q]; LOW_HWM("ir:call-args", nn3, LOW_MAX_PARAMS + 3); }
                    proven_size_t p3 = 0;
                    ir_value(c, kk3, &p3, nn3);
                    *pos = end;
                    return;
                }
                // ★ 마디와 이름을 가르는 것은 **타입을 따라가 보는 것**이다:
                //   수신자의 타입에서 마디를 하나씩 내려가다가, **그 타입에 그 이름의 op 이
                //   있으면 거기가 이름**이다. 그 뒤는 전부 인자다.
                //   ☞ *"마지막 낱말이 이름"* 으로 잡으면 **인자를 이름으로 오인한다**
                //     (`method s plus 5` 에서 `5` 가 원자가 아니라 다행이지만
                //      `method o i twice` 에서는 `twice` 앞의 `i` 를 못 가른다).
                proven_size_t first = *pos;
                proven_size_t lastw = 0;
                proven_u8str_view_t mtype = { 0 };
                {
                    bool rf0; proven_size_t rsl0 = ir_local_find(c, k[first]->tok.lex, &rf0);
                    proven_u8str_view_t cur = rf0 ? c->locals[rsl0].tyname : (proven_u8str_view_t){ 0 };
                    for (proven_size_t q = first + 1; q < end && is_atom(k[q]); q++) {
                        proven_u8str_view_t sg = k[q]->tok.lex;
                        if (cur.size) {
                            proven_u8 tb[160 + 1];   // ★ +1 = proven 의 NUL 몫(한도 160 그대로)
                            proven_u8str_view_t qn5;
                            if (low_qname(tb, sizeof tb, cur, sg, &qn5)) {
                                bool qf5; (void)ir_def_find_in(c, qn5, &qf5);
                                if (qf5) { lastw = q; mtype = cur; break; }   // ★ 여기가 이름이다
                            }
                        }
                        {   // 필드로 보고 한 마디 내려간다(위 붙임 점 경로와 같은 방식)
                            bool sf; proven_size_t si = ir_struct_find(c->out, cur, &sf);
                            proven_u8str_view_t nxt = { 0 };
                            if (sf) {
                                const low_ir_struct_t *st = &c->out->structs[si];
                                for (proven_size_t z = 0; z < st->nf; z++)
                                    if (proven_u8str_view_eq(st->f[z].name, sg) && st->f[z].sidx >= 0)
                                        nxt = c->out->structs[st->f[z].sidx].name;
                            }
                            cur = nxt;
                        }
                        if (!cur.size) break;
                    }
                }
                if (!lastw) {
                    ir_fail(c, "E-METHOD-UNDEF",
                            "no op of that name is associated with the receiver's type — declare "
                            "it as `fn <type>.<name> input <recv> <type> . …` (RFC-0062)",
                            nd->line);
                    return;
                }
                // ★ 수신자 사슬을 **직접 낮춘다** — 값 하나를 스택에 올리고 마디를 잇는다.
                //   (붙임 점 문자열을 지어 넘기려다 **지역 버퍼가 살아남지 않는** 것에 물렸다.)
                {
                    bool rf1; proven_size_t rsl1 = ir_local_find(c, k[first]->tok.lex, &rf1);
                    if (!rf1) {
                        ir_fail(c, "E-METHOD-RECV",
                                "`method` receiver is not a local or parameter", nd->line);
                        return;
                    }
                    ir_emit(c, IRW_LOAD, (proven_i64)rsl1);
                    for (proven_size_t z = first + 1; z < lastw; z++)
                        ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, k[z]->tok.lex));
                }
                // 이름으로 op 을 찾아 **나머지를 인자로** 부른다.
                {
                    proven_u8 nb[192 + 1];   // ★ +1 = proven 의 NUL 몫(한도 192 그대로)
                    proven_u8str_view_t mn3 = k[lastw]->tok.lex;
                    proven_u8str_view_t tnm = mtype;
                    proven_u8str_view_t qn6;
                    if (!low_qname(nb, sizeof nb, tnm, mn3, &qn6)) {
                        ir_fail(c, "E-METHOD-UNDEF", "qualified op name is too long", nd->line); return;
                    }
                    // ★ RFC-0152 — 마디 없이 지역 · 입력이 바로 받는 쪽이면 그 타입의 모듈에서 찾는다
                    proven_u8str_view_t tmod6 = { 0 };
                    if (lastw == first + 1) { bool rf6; proven_size_t rs6 = ir_local_find(c, k[first]->tok.lex, &rf6); if (rf6) tmod6 = c->locals[rs6].tymod; }
                    bool qf6; proven_size_t di6 = ir_def_find_mod(c, qn6, tmod6, &qf6);
                    if (!qf6) {
                        ir_fail(c, "E-METHOD-UNDEF", "method not found", nd->line); return;
                    }
                    proven_size_t ap = lastw + 1;
                    const low_ir_def_t *dd = &c->out->defs[di6];
                    proven_size_t xf6[LOW_MAX_PARAMS] = { 0 }, xt6[LOW_MAX_PARAMS] = { 0 };
                    for (proven_size_t z = 1; z < dd->nparams; z++) {
                        if (z < LOW_MAX_PARAMS) xf6[z] = ap;
                        ir_value(c, k, &ap, end);
                        if (z < LOW_MAX_PARAMS) xt6[z] = ap;
                    }
                    ir_emit(c, IRW_CALL, (proven_i64)di6);
                    ir_xsite_note(c, (const low_cst_t *const *)k, xf6, xt6, dd->nparams, 1);   // ★ W-20261104-1345 — 받는 쪽(첫 인자)은 «모른다»
                }
                *pos = end;
                return;
            }
            if (nd->tok.kind == LOW_TOK_METHOD) {
                if (*pos >= end) {
                    ir_fail(c, "E-METHOD-RECV", "`recv..op` needs a receiver", nd->line); return;
                }
                // ★★★ **수신자의 타입을 세 가지 모양에서 찾는다.**
                //   전엔 **맨 이름(지역/파라미터)만** 봤다. 그래서 이런 것들이 못 돌았다:
                //     · `o.i..area`         — **필드**에 메서드 (필드의 타입은 **알 수 있다**)
                //     · `x..grow 2 ..area`  — **메서드 사슬** (앞 op 의 **출력 타입**이 그것이다)
                //   ★ **도구가 이미 알고 있는 것을 안 찾고 있었다** — 그리고 "타입을 모른다" 고
                //     말했다. 그건 사실이 아니었다.
                proven_u8str_view_t tn = { 0 };
                const low_cst_t *rv = k[*pos];
                if (is_atom(rv)) {
                    proven_u8str_view_t v = rv->tok.lex;
                    proven_size_t dot = 0;
                    for (proven_size_t q = 0; q < v.size; q++) if (v.ptr[q] == '.') { dot = q; break; }
                    if (!dot) {                                   // ① 맨 이름 — 지역/파라미터
                        bool rf; proven_size_t rsl = ir_local_find(c, v, &rf);
                        if (rf) tn = c->locals[rsl].tyname;
                    } else {                                      // ② 붙임 점 — 필드를 따라간다
                        proven_u8str_view_t base = { .ptr = v.ptr, .size = dot };
                        bool rf; proven_size_t rsl = ir_local_find(c, base, &rf);
                        proven_u8str_view_t cur = rf ? c->locals[rsl].tyname : (proven_u8str_view_t){ 0 };
                        proven_size_t q = dot;
                        while (cur.size && q < v.size) {
                            proven_size_t e2 = q + 1;
                            while (e2 < v.size && v.ptr[e2] != '.') e2++;
                            proven_u8str_view_t fld = { .ptr = v.ptr + q + 1, .size = e2 - q - 1 };
                            bool sf; proven_size_t si = ir_struct_find(c->out, cur, &sf);
                            cur = (proven_u8str_view_t){ 0 };
                            if (sf) {
                                const low_ir_struct_t *st = &c->out->structs[si];
                                for (proven_size_t z = 0; z < st->nf; z++)
                                    if (proven_u8str_view_eq(st->f[z].name, fld) && st->f[z].sidx >= 0)
                                        cur = c->out->structs[st->f[z].sidx].name;
                            }
                            q = e2;
                        }
                        tn = cur;
                    }
                } else {                                          // ③ 사슬 — 앞 op 의 **출력 타입**
                    // ★ **껍질을 벗긴다.** 저자가/서식기가 괄호를 하나 더 씌우면
                    //   `GROUP(FORM(x, [GROUP(FORM(grow…))]))` 처럼 **FORM 이 한 겹 더** 생긴다.
                    //   그 한 겹 때문에 *"타입을 모른다"* 고 했다 — **껍질일 뿐인데.**
                    //   (서식기가 자기 출력으로 자기를 깨뜨렸고, def-해시 대조가 잡았다.)
                    const low_cst_t *pv = rv;
                    for (int guard = 0; guard < 8 && pv; guard++) {
                        if (pv->kind == LOW_CST_GROUP && pv->nkids == 1) { pv = pv->kids[0]; continue; }
                        if (pv->kind == LOW_CST_FORM && pv->nkids == 1) { pv = pv->kids[0]; continue; }
                        break;
                    }
                    if (!pv || pv->kind != LOW_CST_FORM || !pv->nkids || !is_atom(pv->kids[0]))
                        goto method_recv_unknown;
                    const low_cst_t *hd = pv->kids[0];
                    proven_u8str_view_t cn = hd->tok.lex;
                    if (hd->tok.kind == LOW_TOK_METHOD) {         // 앞도 메서드였다 — 자격 이름을 짓는다
                        const low_cst_t *ir2 = pv;
                        if (ir2->nkids >= 2 && is_atom(ir2->kids[1])) {
                            bool rf; proven_size_t rsl = ir_local_find(c, ir2->kids[1]->tok.lex, &rf);
                            if (rf && c->locals[rsl].tyname.size) {
                                proven_u8 qb[128 + 1];   // ★ +1 = proven 의 NUL 몫(한도 128 그대로)
                                proven_u8str_view_t bt = c->locals[rsl].tyname;
                                proven_u8str_view_t qn2;
                                if (low_qname(qb, sizeof qb, bt, cn, &qn2)) {
                                    bool qf2; proven_size_t qi2 = ir_def_find_in(c, qn2, &qf2);
                                    if (qf2) tn = c->out->defs[qi2].out_tyname;
                                }
                            }
                        }
                    } else if (hd->tok.kw == LOW_KW_NONE && veq(cn, "method")) {
                        // ★★★★★ **안쪽도 전위 `method` 다** (2026-08-25 — `..` 폐기의 뒤끝).
                        //   사슬 `method (method x grow 2) area` 에서 앞 op 의 출력 타입을
                        //   얻으려면 안쪽 폼을 읽어야 하는데, 이 가지는 **`..` 토큰만**
                        //   알아봤다. `..` 를 없앤 순간 사슬이 *"타입을 모른다"* 가 됐다 —
                        //   ★ **표기를 바꾸면 그 표기를 읽던 자리를 전부 따라가야 한다.**
                        //   마디를 따라 내려가다 `<타입>.<마디>` op 이 있으면 거기가 이름이고,
                        //   그 op 의 출력 타입이 곧 이 수신자의 타입이다(위 ② 와 같은 걸음).
                        if (pv->nkids >= 3 && is_atom(pv->kids[1])) {
                            bool rf; proven_size_t rsl = ir_local_find(c, pv->kids[1]->tok.lex, &rf);
                            proven_u8str_view_t cur = rf ? c->locals[rsl].tyname
                                                        : (proven_u8str_view_t){ 0 };
                            for (proven_size_t j = 2; cur.size && j < pv->nkids; j++) {
                                if (!is_atom(pv->kids[j])) break;
                                proven_u8str_view_t seg = pv->kids[j]->tok.lex;
                                proven_u8 qb[128 + 1];   // ★ +1 = proven 의 NUL 몫(한도 128 그대로)
                                proven_u8str_view_t qn3;
                                if (!low_qname(qb, sizeof qb, cur, seg, &qn3)) break;
                                bool qf3; proven_size_t qi3 = ir_def_find_in(c, qn3, &qf3);
                                if (qf3) { tn = c->out->defs[qi3].out_tyname; break; }
                                // 이름이 아니면 마디다 — 필드를 따라 한 칸 내려간다.
                                bool sf; proven_size_t si = ir_struct_find(c->out, cur, &sf);
                                proven_u8str_view_t nx = { 0 };
                                if (sf) {
                                    const low_ir_struct_t *st = &c->out->structs[si];
                                    for (proven_size_t z = 0; z < st->nf; z++)
                                        if (proven_u8str_view_eq(st->f[z].name, seg) && st->f[z].sidx >= 0)
                                            nx = c->out->structs[st->f[z].sidx].name;
                                }
                                cur = nx;
                            }
                        }
                    } else {
                        bool qf2; proven_size_t qi2 = ir_def_find_in(c, cn, &qf2);
                        if (qf2) tn = c->out->defs[qi2].out_tyname;
                    }
                }
                method_recv_unknown:
                if (!tn.size) {
                    ir_fail(c, "E-METHOD-RECV",
                            "cannot determine the receiver's TYPE here — the op is found by the "
                            "receiver's declared type. A local/parameter, a field path (`o.i..m`), "
                            "or another method's result (`x..a ..b`) all work; an arbitrary "
                            "expression does not (yet)",
                            nd->line);
                    return;
                }
                proven_u8str_view_t mn = nd->tok.lex;
                proven_u8 buf[128 + 1];   // ★ +1 = proven 의 NUL 몫(한도 128 그대로)
                proven_u8str_view_t qn;
                if (!low_qname(buf, sizeof buf, tn, mn, &qn)) {
                    ir_fail(c, "E-METHOD-UNDEF", "qualified op name is too long", nd->line); return;
                }
                bool qf; proven_size_t qi = ir_def_find_in(c, qn, &qf);
                if (!qf) {
                    ir_fail(c, "E-METHOD-UNDEF",
                            "no op of that name is associated with the receiver's type — declare it "
                            "as `fn <type>.<name> input <recv> <type> . …` (RFC-0062)",
                            nd->line);
                    return;
                }
                proven_size_t np = c->out->defs[qi].nparams;
                if (*pos + np > end) {
                    ir_fail(c, "E-IR-ARITY", "this method was called with TOO FEW arguments", nd->line);
                    return;
                }
                proven_size_t xfq[LOW_MAX_PARAMS] = { 0 }, xtq[LOW_MAX_PARAMS] = { 0 };
                for (proven_size_t q = 0; q < np; q++) {   // 수신자 = 첫 인자
                    if (q < LOW_MAX_PARAMS) xfq[q] = *pos;
                    ir_value(c, k, pos, end);
                    if (q < LOW_MAX_PARAMS) xtq[q] = *pos;
                }
                ir_emit(c, IRW_CALL, (proven_i64)qi);
                ir_xsite_note(c, (const low_cst_t *const *)k, xfq, xtq, np, 0);   // ★ W-20261104-1345
                return;
            }
            // ★ RFC-0030 D2′ — cap args 질의. `len <cap>` 는 전용 낱말로(타입 유도 — 옛 철자 `count <cap>`, RFC-0150 Q3 에서 이름을 풀었다 ·
            //   런타임 태그 분기 0), `arg` 는 cap 을 **댈 때만** 통과한다(인자는 건네받는
            //   권리다 — ambient 금지). cap 토큰은 정적 권한이라 런타임 값이 필요 없다.
            {
                proven_u8str_view_t ac = ir_argscap_of(c->def_form);
                if (ac.size && veq(nd->tok.lex, "len") && *pos < end && is_atom(k[*pos]) &&
                    ir_names_cap(c->def_form, k[*pos]->tok.lex, "args")) {
                    (*pos)++; ir_emit(c, IRW_ARGC, 0); return;
                }
                // ★ `env_get <cap env> <name>` — 이름으로 조회. args 와 **같은 규율**:
                //   cap 을 **대야** 통과한다(ambient 금지). 없으면 none — 센티널 없음.
                // ★ `write_out <cap io> <fd> <bytes>` — 표준출력/표준오류로 바이트를 낸다.
                //   args·env 와 **같은 규율**: cap 을 대야 통과한다. **숨은 stdout 이 없다.**
                if (veq(nd->tok.lex, "@write_out")) {
                    proven_u8str_view_t ic = ir_capname_of(c->def_form, "io");
                    // ★★★ WO-0221 (소유자 결정 A3-a) — 권한을 안 댄 호스트 잎은 **프로그램이 틀린 것**이다(`E-CAP-MISSING`). 전엔 `E-IR-UNSUP`
                    //   («처리기가 아직 못 한다») 이라 `--check` 가 «낮출 수 없는 op» 주석과 함께 초록이었다. 아래 열 자리가 같은 코드다.
                    if (!(ic.size && *pos < end && is_atom(k[*pos]) &&
                          ir_names_cap(c->def_form, k[*pos]->tok.lex, "io"))) {
                        if (ir_cap_cause(c, "io", k, pos, end, nd->line)) return;
                        ir_fail(c, "E-CAP-MISSING",
                                "`write_out` writes to the process output and needs the `cap io` value "
                                "the entry received as its FIRST operand — output is a RIGHT you are "
                                "handed (RFC-0030 D2), never ambient. There is no hidden stdout", nd->line);
                        return;
                    }
                    (*pos)++;
                    ir_value(c, k, pos, end);      // fd
                    ir_value(c, k, pos, end);      // bytes
                    ir_emit(c, IRW_WRITE, 0); return;
                }
                // ★★★ `alloc_bytes <cap allocator> capacity <n>` — 바이트를 **얻는다**.
                //   RFC-0043 D1: *"할당하려면 allocator 를 인자로 받아야 한다. ambient 힙 없음."*
                //   ★ 그래서 **cap 을 대야** 한다. 전역에서 몰래 꺼내는 판이면 cap 은 그저
                //     전역 힙을 여는 열쇠고, 그건 D1 이 금지한 것을 토큰 뒤에 숨긴 것이다 —
                //     `stack_new R capacity n` 이 region 을 앞에 두는 것과 **같은 이유**다.
                //   ★ `capacity` 는 **이미 있는 절 표식**이다(stack_new 와 공유) — 새 어휘 0.
                //     ☞ SPEC-004 §4.5 는 `alloc τ R count n` 이라 적었으나 `count` 는 이미
                //       op(IRW_COUNT)이고 `alloc` 은 이미 효과 이름이라 철자를 바꿨다(RFC-0043 에 기록).
                if (veq(nd->tok.lex, "alloc_bytes")) {
                    // ★★★ **어디서 할당하는가 — cap 이거나 region 이다**(SPEC-004 §4.5 · RFC-0043 D7:
                    //   *"region = allocator 종류 + 수명"*). 둘 다 **첫 피연산자로 대야** 한다.
                    //   ★ region 판은 그 이름이 **어휘 region 블록**이 연 지역이면 통과한다 —
                    //     블록이 끝나면 그 할당은 **일괄 해제**된다(수명 = 스코프).
                    // ★ region 이름은 **지역이 아니다** — 블록이 연 이름이다(값이 아니라 자리).
                    if (*pos < end && is_atom(k[*pos])) {
                        if (ir_is_region_name(c, k[*pos]->tok.lex)) {
                            proven_u8 root = ir_region_root(k[*pos]->tok.lex);
                            (*pos)++;
                            if (!ir_capacity_mark(c, k, pos, end, nd->line)) return;
                            ir_value(c, k, pos, end);
                            ir_emit(c, IRW_ALLOCB, (proven_i64)root); return;
                        }
                    }
                    int aroot = ir_root_of_name(c, k, *pos, end);
                    // ★★★ WO-0219 — 이 거절은 **프로그램이 틀렸다** 이지 «도구가 아직 못 한다» 가 아니다. 전엔 `E-IR-UNSUP` 이라
                    //   `--check` 가 «낮출 수 없는 op» 주석을 달고 **초록**을 냈다(영역 밖의 `alloc_bytes capacity 8` ·
                    //   없는 이름). RFC-0112 D8(7) 은 그것을 거절이라 적는다.
                    if (aroot < 0) {
                        ir_fail(c, "E-ALLOC-NOROOT",
                                "`alloc_bytes` needs the ROOT it carves from as its first operand, BY NAME — a "
                                "`cap allocator` or `cap heap` input, a region parameter, an open `region` block, "
                                "or a capability field of this actor. There is no ambient heap (RFC-0043 D1). The "
                                "operand may be left out (`alloc_bytes capacity n`) only INSIDE a region block, "
                                "where the innermost region fills it; a capability is never filled in for you "
                                "(RFC-0112 D8(7))", nd->line);
                        return;
                    }
                    (*pos)++;
                    if (!ir_capacity_mark(c, k, pos, end, nd->line)) return;
                    ir_value(c, k, pos, end);      // n
                    ir_emit(c, IRW_ALLOCB, (proven_i64)aroot); return;
                }
                // ★★★ `read_in <cap io> <fd> <dst>` — 표준입력에서 호출자 버퍼로.
                //   ★ **같은 `cap io` 다** — fd 0·1·2 는 프로세스가 태어날 때 받는 한 묶음이고,
                //     그것을 셋으로 쪼개면 권한이 아니라 장식이 된다.
                //   ☞ **`write_out` 의 단순한 "짝" 이 아니다**: 양쪽 다 가운데 버퍼가 있지만
                //     비싸고 **실패할 수 있는** 연산이 반대편에 있다 — 읽기는 **채우기**(syscall·EOF),
                //     쓰기는 **비우기**(syscall·ENOSPC·데이터 손실). mirror image 이지 parallel 이 아니고,
                //     그것이 `finish`+E-OWN-LEAK 을 **쓰기에만** 두는 이유다.
                //   ★ 여기(리프)가 하는 일은 **채우기**다. 비우기의 갈래(peek/take/toss)는 `lib/io.low`.
                if (veq(nd->tok.lex, "@read_in")) {
                    proven_u8str_view_t ic = ir_capname_of(c->def_form, "io");
                    if (!(ic.size && *pos < end && is_atom(k[*pos]) &&
                          ir_names_cap(c->def_form, k[*pos]->tok.lex, "io"))) {
                        if (ir_cap_cause(c, "io", k, pos, end, nd->line)) return;
                        ir_fail(c, "E-CAP-MISSING",
                                "`read_in` reads the process input and needs the `cap io` value as "
                                "its FIRST operand — input is a RIGHT you are handed (RFC-0030 D2), "
                                "never ambient. There is no hidden stdin", nd->line);
                        return;
                    }
                    (*pos)++;
                    ir_value(c, k, pos, end);      // fd
                    ir_value(c, k, pos, end);      // dst
                    ir_emit(c, IRW_RDIN, 0); return;
                }
                // ★★★ **reactor** (RFC-0071 A1). `read_in` 과 **같은 규율**: `cap io` 를 첫
                //   피연산자로 이름 대조한다 — 핸들은 u64 라 **지어낼 수 있으므로**, 권한은
                //   매 호출에서 보여야 한다(`lib/pool.low` 이 세대로 하는 일을 여기선 cap 이 한다).
                if (veq(nd->tok.lex, "@reactor_new") || veq(nd->tok.lex, "@r_read") ||
                    veq(nd->tok.lex, "@r_write")) {
                    bool is_new = veq(nd->tok.lex, "@reactor_new");
                    bool is_wr  = veq(nd->tok.lex, "@r_write");
                    proven_u8str_view_t ic = ir_capname_of(c->def_form, "io");
                    if (!(ic.size && *pos < end && is_atom(k[*pos]) &&
                          ir_names_cap(c->def_form, k[*pos]->tok.lex, "io"))) {
                        if (ir_cap_cause(c, "io", k, pos, end, nd->line)) return;
                        ir_fail(c, "E-CAP-MISSING",
                                is_new
                                  ? "`reactor_new` needs the `cap io` value as its FIRST operand. "
                                    "A reactor is the right to do I/O made concrete — there is no "
                                    "ambient reactor, for the same reason there is no ambient heap "
                                    "(RFC-0043 D1, RFC-0071 D2)"
                                  : (is_wr
                                  ? "`r_write` needs the `cap io` value as its FIRST operand — the "
                                    "same rule as `r_read`. The reactor handle is a plain integer "
                                    "and could be INVENTED, so the right must be visible at every "
                                    "call, not just at creation"
                                  : "`r_read` needs the `cap io` value as its FIRST operand. The "
                                    "reactor handle is a plain integer and could be INVENTED, so "
                                    "the right must be visible at every call — not just at creation"),
                                nd->line);
                        return;
                    }
                    (*pos)++;
                    ir_value(c, k, pos, end);      // reactor_new: mem   · r_read/r_write: 핸들
                    ir_value(c, k, pos, end);      // reactor_new: depth · r_read/r_write: fd
                    if (!is_new) ir_value(c, k, pos, end);   // r_read: dst · r_write: src
                    ir_emit(c, is_new ? IRW_RNEW : (is_wr ? IRW_RWRITE : IRW_RREAD), 0); return;
                }
                // ★★★ **스트림 리프 넷** (RFC-0069 §6) — 전부 `cap file_system` 을 **대야** 한다.
                //   ☞ `read_file`(파일 통째 읽기)은 여기 **있었다가 걷혔다**: 스트림 리프가 서자
                //     `lib/file.low` 의 `f_slurp` 이 그것을 Lowent 로 쓸 수 있게 됐고, 그러면
                //     같은 뜻의 두 경로가 되어 §2.5(동의어 금지)에 걸린다. **리프 규칙의 부채 상환.**
                {
                    // ★★★ cap tty (2026-07-26) — 터미널의 **권한 있는 절반**. 순수 절반(ANSI
                    //   조립·화면 diff·표시 폭)은 lib/term.low 가 이미 하고, 커널이 필요한 것은
                    //   셋뿐이다: raw 모드·키 읽기·화면 크기. 파일 리프와 **같은 규율**로
                    //   `cap tty` 를 든 op 만 부를 수 있다(안 들었으면 E-IR-UNSUP).
                    static const struct { const char *w; low_irw_t k; int n; } TOPS[] = {
                        { "@tty_raw",  IRW_TTYRAW,  1 },   // (on)  → bool
                        { "@tty_read", IRW_TTYREAD, 1 },   // (dst) → option u64 (0 = 지금은 없음)
                        { "@tty_size", IRW_TTYSIZE, 0 },   // ()    → option u64 (행<<32 | 열)
                    };
                    for (size_t ti = 0; ti < sizeof TOPS / sizeof TOPS[0]; ti++) {
                        if (!veq(nd->tok.lex, TOPS[ti].w)) continue;
                        proven_u8str_view_t tc = ir_capname_of(c->def_form, "tty");
                        if (!(tc.size && *pos < end && is_atom(k[*pos]) &&
                              ir_names_cap(c->def_form, k[*pos]->tok.lex, "tty"))) {
                            if (ir_cap_cause(c, "tty", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-CAP-MISSING",
                                    "a terminal leaf needs the `cap tty` this op received — write "
                                    "`tty_read <cap> …`. Without the capability the right is not held, "
                                    "and a right nobody holds cannot be exercised (RFC-0011)", nd->tok.line);
                            return;
                        }
                        (*pos)++;   // cap 이름을 먹는다 — 값이 아니라 **권한 표식**이다
                        for (int q = 0; q < TOPS[ti].n; q++) {
                            if (*pos >= end) { ir_fail(c, "E-IR-ARITY", "terminal leaf: missing operand", nd->tok.line); return; }
                            ir_value(c, k, pos, end);
                        }
                        ir_emit(c, TOPS[ti].k, 0);
                        return;
                    }
                    // ★★★★★ **시계 리프** (RFC-0090 N1, 2026-08-07). tty 와 **같은 규율**:
                    //   `cap clock` 을 든 op 만 부를 수 있고, 안 들었으면 E-IR-UNSUP.
                    static const struct { const char *w; low_irw_t k; int n; } CLOPS[] = {
                        { "@time_now",   IRW_TIMENOW,   0 },   // ()   → u64 단조 ns
                        { "@time_sleep", IRW_TIMESLEEP, 1 },   // (ms) → u64 실제로 잔 ms
                        { "@time_local", IRW_TIMELOCAL, 0 },   // ()   → u64 날짜시각 팩
                    };
                    for (size_t ci = 0; ci < sizeof CLOPS / sizeof CLOPS[0]; ci++) {
                        if (!veq(nd->tok.lex, CLOPS[ci].w)) continue;
                        proven_u8str_view_t cc = ir_capname_of(c->def_form, "clock");
                        if (!(cc.size && *pos < end && is_atom(k[*pos]) &&
                              ir_names_cap(c->def_form, k[*pos]->tok.lex, "clock"))) {
                            if (ir_cap_cause(c, "clock", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-CAP-MISSING",
                                    "a clock leaf needs the `cap clock` this op received — write "
                                    "`time_now <cap>`. Reading a clock has no side effect you can see, "
                                    "but it BREAKS DETERMINISM: the same input gives a different answer. "
                                    "That is why it is a right and not a calculation (RFC-0011 · RFC-0090)",
                                    nd->tok.line);
                            return;
                        }
                        (*pos)++;   // cap 이름을 먹는다
                        for (int q = 0; q < CLOPS[ci].n; q++) {
                            if (*pos >= end) { ir_fail(c, "E-IR-ARITY", "clock leaf: missing operand", nd->tok.line); return; }
                            ir_value(c, k, pos, end);
                        }
                        ir_emit(c, CLOPS[ci].k, 0);
                        return;
                    }
                    // ★★★ **OS 엔트로피 — cap random** (RFC-0090 N3b, 2026-08-11).
                    //   시계와 같은 자리: 결정성을 깨므로 계산이 아니라 **권리**다.
                    //   ★ 재현 가능한 `rng_next` 와 **일부러 갈라 뒀다**: 시험은 재현되어야
                    //     하고 열쇠는 예측되면 안 된다. 한 낱말로는 둘 다 못 한다.
                    // ★ RFC-0193 A — `grow_bytes <뿌리> <옛 조각> <새 길이>`: 그 뿌리가 마지막에 준 조각이면 제자리에서 늘린다. 아니면 none.
                    if (veq(nd->tok.lex, "@grow_bytes")) {
                        const int groot = ir_root_of_name(c, k, *pos, end);
                        if (groot < 0) {
                            if (ir_cap_cause(c, "allocator", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-ALLOC-NOROOT", "`grow_bytes` needs the ROOT the piece came from as its first operand, BY NAME — a "
                                    "`cap allocator` or `cap heap` input, a region parameter, an open `region` block, or a capability field of this actor",
                                    nd->line);
                            return;
                        }
                        (*pos)++;
                        if (*pos + 1 >= end) { ir_fail(c, "E-IR-ARITY", "grow_bytes takes the root, the piece and its new length", nd->tok.line); return; }
                        ir_value(c, k, pos, end);
                        ir_value(c, k, pos, end);
                        ir_emit(c, IRW_GROWB, (proven_i64)groot);
                        return;
                    }
                    if (veq(nd->tok.lex, "@random_bytes")) {
                        proven_u8str_view_t rc = ir_capname_of(c->def_form, "random");
                        if (!(rc.size && *pos < end && is_atom(k[*pos]) &&
                              ir_names_cap(c->def_form, k[*pos]->tok.lex, "random"))) {
                            if (ir_cap_cause(c, "random", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-CAP-MISSING",
                                    "`random_bytes` needs the `cap random` this op received — write "
                                    "`random_bytes <cap> <dst>`. Asking the OS for entropy breaks "
                                    "determinism AND is the material of keys and tokens: where it came "
                                    "from must be visible in the signature (RFC-0011 · RFC-0090 N3b). "
                                    "For a reproducible stream use `rng_next`, which needs no capability",
                                    nd->tok.line);
                            return;
                        }
                        (*pos)++;                       // cap 이름을 먹는다
                        if (*pos >= end) { ir_fail(c, "E-IR-ARITY", "random_bytes: missing destination", nd->tok.line); return; }
                        ir_value(c, k, pos, end);       // dst
                        ir_emit(c, IRW_RANDBYTES, 0);
                        return;
                    }
                    // ★ RFC-0191 D8 — 바이트를 나르는 넷. `cap io` 면 표준 통로와 연 파일 모두, `cap file_system` 이면 연 파일만(a = 1).
                    static const struct { const char *w; low_irw_t k; int n; } IOPS[] = {
                        { "@io_read",  IRW_FREAD,  2 },   // (dev, dst)
                        { "@io_write", IRW_FWRITE, 2 },   // (dev, bytes)
                        { "@io_close", IRW_FCLOSE, 1 },   // (dev)
                        { "@io_seek",  IRW_FSEEK,  3 },   // (dev, off, whence)
                    };
                    for (size_t fi = 0; fi < sizeof IOPS / sizeof IOPS[0]; fi++) {
                        if (!veq(nd->tok.lex, IOPS[fi].w)) continue;
                        const bool named = *pos < end && is_atom(k[*pos]);
                        const bool byio = named && ir_names_cap(c->def_form, k[*pos]->tok.lex, "io");
                        const bool byfs = named && !byio && ir_names_cap(c->def_form, k[*pos]->tok.lex, "file_system");
                        if (!byio && !byfs) {
                            if (ir_cap_cause(c, "io", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-CAP-MISSING",
                                    "this moves bytes in or out of the program and needs the `cap io` value it received (or, for an "
                                    "open file, `cap file_system`) as its FIRST operand (RFC-0011 · RFC-0191 D4)", nd->line);
                            return;
                        }
                        (*pos)++;
                        for (int q = 0; q < IOPS[fi].n; q++) ir_value(c, k, pos, end);
                        ir_emit(c, IOPS[fi].k, byfs ? 1 : 0); return;
                    }
                    static const struct { const char *w; low_irw_t k; int n; } FOPS[] = {
                        { "@io_open",    IRW_FOPEN,  2 },   // (path, mode) → i64
                        { "@dir_open",   IRW_DOPEN,  1 },   // (path)
                        { "@dir_read",   IRW_DREAD,  2 },   // (dh, dst)
                        { "@dir_close",  IRW_DCLOSE, 1 },   // (dh)
                        { "@file_type",  IRW_FTYPE,  1 },   // (path)
                        { "@link_type",  IRW_LTYPE,  1 },   // (path) — 심링크를 따라가지 않는다(lstat)
                        { "@dir_make",   IRW_DMAKE,  1 },   // (path)
                        { "@path_remove",IRW_PREMOVE,1 },   // (path)
                        { "@path_rename",IRW_PRENAME,2 },   // (old, new)
                    };
                    for (size_t fi = 0; fi < sizeof FOPS / sizeof FOPS[0]; fi++) {
                        if (!veq(nd->tok.lex, FOPS[fi].w)) continue;
                        proven_u8str_view_t fc = ir_capname_of(c->def_form, "file_system");
                        if (!(fc.size && *pos < end && is_atom(k[*pos]) &&
                              ir_names_cap(c->def_form, k[*pos]->tok.lex, "file_system"))) {
                            if (ir_cap_cause(c, "file_system", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-CAP-MISSING",
                                    "this stream op touches the file system and needs the "
                                    "`cap file_system` value as its FIRST operand — the file system "
                                    "is a RIGHT you are handed (RFC-0011), never ambient", nd->line);
                            return;
                        }
                        (*pos)++;
                        for (int q = 0; q < FOPS[fi].n; q++) ir_value(c, k, pos, end);
                        ir_emit(c, FOPS[fi].k, 0); return;
                    }
                }
                // ★★★ **소켓 리프** (2026-07-23) — 전부 `cap net` 을 **대야** 한다(스트림 리프와 같은 규율).
                {
                    static const struct { const char *w; low_irw_t k; int n; } NOPS[] = {
                        { "@net_pair",  IRW_NPAIR,  0 },   // ()          → option u64 (두 핸들 팩)
                        { "@net_send",  IRW_NSEND,  2 },   // (fd, bytes) → option u64
                        { "@net_recv",  IRW_NRECV,  2 },   // (fd, dst)   → option u64
                        { "@net_close", IRW_NCLOSE, 1 },   // (fd)        → bool
                        { "@net_listen",  IRW_NLISTEN,  1 },   // (port)  → option u64 (0=임시)
                        { "@net_port",    IRW_NPORT,    1 },   // (fd)    → option u64 (묶인 포트)
                        { "@net_connect", IRW_NCONNECT, 2 },   // (addr u32, port) → option u64
                        { "@net_accept",  IRW_NACCEPT,  1 },   // (fd)    → option u64
                        { "@net_resolve", IRW_NRESOLVE, 1 },   // (이름)  → option u32 (IPv4)
                    };
                    for (size_t ni = 0; ni < sizeof NOPS / sizeof NOPS[0]; ni++) {
                        if (!veq(nd->tok.lex, NOPS[ni].w)) continue;
                        proven_u8str_view_t nc = ir_capname_of(c->def_form, "net");
                        if (!(nc.size && *pos < end && is_atom(k[*pos]) &&
                              ir_names_cap(c->def_form, k[*pos]->tok.lex, "net"))) {
                            if (ir_cap_cause(c, "net", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-CAP-MISSING",
                                    "this socket op touches the network and needs the "
                                    "`cap net` value as its FIRST operand — the network "
                                    "is a RIGHT you are handed (RFC-0011), never ambient", nd->line);
                            return;
                        }
                        (*pos)++;
                        for (int q = 0; q < NOPS[ni].n; q++) ir_value(c, k, pos, end);
                        ir_emit(c, NOPS[ni].k, 0); return;
                    }
                }
                // ★★★ **프로세스 잎** (RFC-0136, 2026-10-03) — 소켓 잎과 같은 규율: 첫 피연산자는 `cap process` 다.
                {
                    static const struct { const char *w; low_irw_t k; int n; } POPS[] = {
                        { "@proc_spawn", IRW_PSPAWN, 1 },   // (argv)   → option u64
                        { "@proc_read",  IRW_PREAD,  2 },   // (h, dst) → option u64
                        { "@proc_poll",  IRW_PPOLL,  1 },   // (h)      → option u64
                        { "@proc_wait",  IRW_PWAIT,  1 },   // (h)      → option u64
                        { "@proc_wait_any", IRW_PWAITANY, 2 },   // (핸들의 나열, ms) → option u64 (RFC-0154 §8-7)
                        { "@proc_kill",  IRW_PKILL,  1 },   // (h)      → bool
                    };
                    for (size_t pi = 0; pi < sizeof POPS / sizeof POPS[0]; pi++) {
                        if (!veq(nd->tok.lex, POPS[pi].w)) continue;
                        proven_u8str_view_t pc = ir_capname_of(c->def_form, "process");
                        if (!(pc.size && *pos < end && is_atom(k[*pos]) &&
                              ir_names_cap(c->def_form, k[*pos]->tok.lex, "process"))) {
                            if (ir_cap_cause(c, "process", k, pos, end, nd->line)) return;
                            ir_fail(c, "E-CAP-MISSING",
                                    "this process op starts or watches another program and needs the "
                                    "`cap process` value as its FIRST operand — running programs is a RIGHT "
                                    "you are handed (RFC-0011 · RFC-0136), never ambient", nd->line);
                            return;
                        }
                        (*pos)++;
                        for (int q = 0; q < POPS[pi].n; q++) ir_value(c, k, pos, end);
                        ir_emit(c, POPS[pi].k, 0); return;
                    }
                }
                if (veq(nd->tok.lex, "@env_get")) {
                    proven_u8str_view_t ec = ir_capname_of(c->def_form, "env");
                    if (!(ec.size && *pos < end && is_atom(k[*pos]) &&
                          ir_names_cap(c->def_form, k[*pos]->tok.lex, "env"))) {
                        ir_fail(c, "E-CAP-MISSING",
                                "`env_get` reads the environment and needs the `cap env` value the "
                                "entry received as its FIRST operand — the environment is a RIGHT you "
                                "are handed (RFC-0030 D2), not ambient authority", nd->line);
                        return;
                    }
                    (*pos)++;
                    ir_value(c, k, pos, end);
                    ir_emit(c, IRW_ENVGET, 0); return;
                }
                if (veq(nd->tok.lex, "@arg")) {
                    if (!(ac.size && *pos < end && is_atom(k[*pos]) &&
                          ir_names_cap(c->def_form, k[*pos]->tok.lex, "args"))) {
                        ir_fail(c, "E-CAP-MISSING",
                                "`arg` reads the program arguments and needs the `cap args` value "
                                "the entry received as its FIRST operand — arguments are a RIGHT "
                                "you are handed (RFC-0030 D2), not ambient authority", nd->line);
                        return;
                    }
                    (*pos)++;
                    ir_value(c, k, pos, end);
                    ir_emit(c, IRW_ARGV, 0); return;
                }
            }
            // ★★★ **`is_none` — 정본 부록 D 에 있는데 하강이 없었다** (WO-0176, 2026-09-03).
            //   부록 D · 타입검사 · 검사 표 **세 곳**에 다 있는 빌트인이 여기서 `E-IR-UNDEF` 를 냈다:
            //   `LOW_BUILTINS` 에 IR 낱말이 없고 `LOW_VOCAB_ONLY`("문맥 의존 전위")에만 있어서다.
            //   `check-builtins` 는 **이름**만 대므로 못 봤다 — *있다* 와 *내려간다* 는 다른 사실이다.
            //   ⇒ `match` 의 `none` 갈래가 이미 쓰는 모양 그대로 낮춘다: `is.some` 뒤 `not`.
            //     새 IR 낱말 0 · VM·C 뒤끝 변경 0 (둘 다 그 두 낱말을 이미 안다).
            if (veq(nd->tok.lex, "is_none")) {
                if (*pos >= end) {
                    ir_fail_r(c, "E-IR-ARITY",
                            "this prefix word was given TOO FEW operands. A form is `head operand*` "
                            "and ends at its closer `.` — count the operands this word needs.",
                            "R-FEWER-PARAMS", nd->line);
                    return;
                }
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_ISSOME, 0);
                ir_emit(c, IRW_NOT, 0);
                return;
            }
            // ★★ 2026-11-11 (W-20261111-2031 D1 · RFC-0052 D6 · 정본 §6.3.6 (2c)) — `nonzero_or <값> <대신>` = `value_or (nonzero_of 값) 대신`.
            //   아래 `value_or` 와 같은 꼴로 낮춘다(대신은 값이 0 일 때만 돈다). 0 이 아님의 보장은 검사기가 진다(low_typecheck.c tc_nz_given).
            if (veq(nd->tok.lex, "nonzero_or")) {
                if (*pos + 2 > end) { ir_fail_r(c, "E-IR-ARITY", "`nonzero_or` takes two operands: the value and its nonzero fallback", "R-FEWER-PARAMS", nd->line); return; }
                if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-LOCALS", "nonzero_or: too many locals", nd->line); return; }
                proven_size_t t = c->nlocals++;
                c->locals[t].name = (proven_u8str_view_t){ 0 };
                ir_tsave_t sv_; ir_tsave_t *sv = &sv_;   // 스택에 둔다(약 2.5 KiB — 값 안의 갈림길이 겹친 깊이만큼)
                ir_tsave(c, sv);
                ir_value(c, k, pos, end);
                ir_emit(c, IRW_UNM, 4);                        // nonzero_of
                ityp_t rt = (!c->tstk_bad && c->tsp) ? c->tstk[c->tsp - 1] : ITY_UNK;
                proven_u8str_view_t rn = (!c->tstk_bad && c->tsp && c->tsp <= 64) ? c->tnam[c->tsp - 1] : (proven_u8str_view_t){ 0 };
                ir_emit(c, IRW_STORE, (proven_i64)t);
                ir_emit(c, IRW_LOAD, (proven_i64)t);
                ir_emit(c, IRW_HASVAL, 0);
                proven_size_t brz = ir_emit(c, IRW_BRZ, 0);
                ir_emit(c, IRW_LOAD, (proven_i64)t);
                ir_emit(c, IRW_LOAD, (proven_i64)t);
                ir_emit(c, IRW_VALOR, 0);
                proven_size_t brend = ir_emit(c, IRW_BR, 0);
                ir_at(c, brz)->a = (proven_i64)c->code.len;
                ir_value(c, k, pos, end);
                ir_at(c, brend)->a = (proven_i64)c->code.len;
                ir_trestore(c, sv, rt, rn);
                return;
            }
            const ir_builtin_t *b = ir_builtin(nd->tok.lex);
            if (!b && veq(nd->tok.lex, "bitset_insert")) b = ir_builtin((proven_u8str_view_t){ .ptr = (const proven_byte_t *)"add", .size = 3 });   // RFC-0113 R5
            // ★★★★★ **`call_builtin <이름> …`** (RFC-0125) — 계산 잎의 이름을 **자리에** 가둔다.
            //   전역에 느는 이름은 `call_builtin` 하나뿐이고, 꾸러미(RFC-0126)가 잎을 더해도 안 는다.
            //   ☞ 머리가 `call_builtin` 이면 **다음 원자가 이름**이다. 아는 이름이면 그것으로 내리고,
            //     모르는 이름이면 `E-BUILTIN-NAME` — 조용히 사용자 op 으로 넘기지 않는다(오타가 숨는다).
            if (!b && veq(nd->tok.lex, "call_builtin")) {
                if (*pos >= end || !is_atom(k[*pos]) || k[*pos]->tok.kind != LOW_TOK_IDENT) {
                    ir_fail(c, "E-BUILTIN-NAME",
                            "`call_builtin` takes the NAME of a builtin op as its first operand "
                            "(`call_builtin sha256 msg out`). Builtin ops have a namespace of their own: "
                            "the word after `call_builtin` is read there, never as a name of yours.", nd->line);
                    return;
                }
                b = ir_call_builtin(k[*pos]->tok.lex);
                if (!b) {
                    ir_fail(c, "E-BUILTIN-NAME",
                            "this is not a builtin op. The names that stand after `call_builtin` "
                            "are a closed set (clmul_lo, clmul_hi, mul_hi, aes_round, aes_round_last, aes_ctr, "
                            "ghash, chacha20, poly1305, aes_gcm, sha256, sha384, sha512, crc32, "
                            "hash_bytes, rng_next, chacha_poly — those that take a capability: io_*, dir_*, path_remove, path_rename, link_type, net_*, proc_*, "
                            "write_out, read_in, arg, env_get, time_*, tty_*, random_bytes, reactor_new, r_read, r_write — and the float functions: "
                            "sqrt, floor, ceil, round, sin, cos, exp, log, pow, fmod, sum_seq, sum_neumaier).", nd->line);
                    return;
                }
                (*pos)++;
                nd = k[*pos - 1];   /* 진단의 자리를 이름 쪽으로 옮긴다 */
            }
            if (b) {
                // ★★★ **피연산자가 모자라면 거절한다.** 전엔 `end` 를 넘어가도 그냥 불렀고,
                //   `ir_value` 가 조용히 아무것도 안 하면 스택에 **쓰레기가 남았다**:
                //     `return add a .`  →  **f(3) = 3**   (오류 없음! `add` 가 인자 하나로 돌았다)
                //   그리고 이것이 **줄잇기를 위험하게** 만들었다:
                //     `return add a` ⏎ `mul b 2 .`  →  개행이 닫아 버리고 뒷줄이 **고아**가 된다
                //                                     → **f(3,4) = 3** (11 이어야 한다). 조용히 틀렸다.
                //   초과(extra operands)는 잡으면서 **부족은 안 잡고 있었다** — 한쪽만 본 검사다.
                if (*pos + b->arity > end) {
                    // ★ 개행 닫힘이 없어진 뒤(RFC-0103) 이 진단의 원인은 하나다:
                    //   **정말로 인자가 모자란 것**. 전에는 줄 나눔이 흔한 원인이라
                    //   `soft_close` 로 갈라 `R-JOIN-LINE` 을 실어 보냈는데, 그 원인
                    //   자체가 없어졌으므로 갈래도 없앤다. (같이 없어진 수리 id 를
                    //   `low_repair.c` 에서도 회수했다 — 규칙이 죽으면 처방도 죽는다.)
                    ir_fail_r(c, "E-IR-ARITY",
                            "this prefix word was given TOO FEW operands. A form is `head operand*` "
                            "and ends at its closer `.` — count the operands this word needs.",
                            "R-FEWER-PARAMS",
                            nd->line);
                    return;
                }
                // ★★★ **논리 `and`/`or` 은 단락 평가한다** (RFC-0064 D5).
                //   전엔 **양쪽을 다 계산했다.** 그러면 가드 관용구가 성립하지 않는다:
                //     `and (ne n 0) (eq (mod x n) 0)`  ← 두 번째가 **항상** 돌아 0으로 나눈다.
                //   부수효과가 없는 언어라 **값**은 같지만 **트랩이 다르다** — 그리고 트랩도 의미다.
                //   ⇒ 분기로 낮춘다. 값은 그대로 0/1 이다.
                // ★★★★★ **`value_or` 의 기본값은 지연평가한다** (SPEC-007 §8.4 · DECISION-0003 C1).
                //   전엔 **둘 다 계산했다** — `value_or (some 7) (boom)` 이 값이 있는데도 트랩했다.
                //   정본이 *"성공 시 미평가 — effect 전파 최소"* 라고 **이미 정해 둔** 자리다.
                //   ⇒ `and`/`or` 와 같은 처방: **분기로 낮춘다.**
                //     <대상> STORE t · LOAD t HASVAL · BRZ else
                //     LOAD t VALOR(자기 자신을 기본값으로 — 반드시 present 라 안 쓰인다) · BR end
                //     else: <기본값>
                //   ☞ 그래서 기본값은 **없을 때만** 돈다. 값은 전과 같다.
                if (b->w == IRW_VALOR) {
                    if (c->nlocals >= IR_MAXLOCALS) { ir_fail(c, "E-IR-LOCALS", "value_or: too many locals", nd->line); return; }
                    proven_size_t t = c->nlocals++;
                    c->locals[t].name = (proven_u8str_view_t){ 0 };
                    ir_tsave_t sv_; ir_tsave_t *sv = &sv_;   // 스택에 둔다(약 2.5 KiB — 값 안의 갈림길이 겹친 깊이만큼)
                    ir_tsave(c, sv);
                    ir_value(c, k, pos, end);                      // 대상(option|result)
                    ityp_t rt = (!c->tstk_bad && c->tsp) ? c->tstk[c->tsp - 1] : ITY_UNK;   // 그릇의 칸은 알맹이의 타입을 싣는다(RFC-0148 S2)
                    proven_u8str_view_t rn = (!c->tstk_bad && c->tsp && c->tsp <= 64) ? c->tnam[c->tsp - 1] : (proven_u8str_view_t){ 0 };
                    ir_emit(c, IRW_STORE, (proven_i64)t);
                    ir_emit(c, IRW_LOAD, (proven_i64)t);
                    ir_emit(c, IRW_HASVAL, 0);
                    proven_size_t brz = ir_emit(c, IRW_BRZ, 0);
                    // 값이 있다 — 껍질을 벗긴다. VALOR 는 두 자리를 먹으므로 자기 자신을 기본값
                    // 자리에 넣는다(present 가 확실하므로 그 자리는 절대 안 쓰인다).
                    ir_emit(c, IRW_LOAD, (proven_i64)t);
                    ir_emit(c, IRW_LOAD, (proven_i64)t);
                    ir_emit(c, IRW_VALOR, 0);
                    proven_size_t brend = ir_emit(c, IRW_BR, 0);
                    ir_at(c, brz)->a = (proven_i64)c->code.len;
                    ir_value(c, k, pos, end);                      // ★ 기본값은 **여기서만** 계산된다
                    ir_at(c, brend)->a = (proven_i64)c->code.len;
                    ir_trestore(c, sv, rt, rn);
                    return;
                }
                if (b->w == IRW_AND || b->w == IRW_OR) {
                    // ★ 기존 낱말만으로 짓는다(BRZ·BR·CONST·NOT) — **새 IR 낱말 0개**.
                    ir_tsave_t sv_; ir_tsave_t *sv = &sv_;   // 스택에 둔다(약 2.5 KiB — 값 안의 갈림길이 겹친 깊이만큼)
                    ir_tsave(c, sv);
                    ir_value(c, k, pos, end);                 // 왼쪽을 계산한다
                    if (b->w == IRW_OR) ir_emit(c, IRW_NOT, 0);   // or: 왼쪽이 참이면 건너뛴다
                    proven_size_t brz = ir_emit(c, IRW_BRZ, 0);   // (조건을 소비한다)
                    ir_value(c, k, pos, end);                 // ★ 오른쪽은 **여기서만** 계산된다
                    ir_emit(c, IRW_NOT, 0); ir_emit(c, IRW_NOT, 0);   // 0/1 정규화
                    proven_size_t brend = ir_emit(c, IRW_BR, 0);
                    ir_at(c, brz)->a = (proven_i64)c->code.len;
                    ir_emit(c, IRW_CONST, b->w == IRW_AND ? 0 : 1);   // 단락된 답
                    ir_at(c, brend)->a = (proven_i64)c->code.len;
                    ir_trestore(c, sv, ITY_UNK, (proven_u8str_view_t){ 0 });   // 결과는 bool(미상으로 둔다 — 전과 같다)
                    return;
                }
                // ★ 집합 op(contains/remove/집합삽입 add)의 **첫 피연산자 = 비트셋**. 인자를
                //   소비하기 전에 노드를 잡아 두고, 방출 뒤 **선언 폭**을 immediate 에 굽는다.
                const low_cst_t *bset_op0 = (b->w == IRW_CONTAINS || b->w == IRW_BREMOVE || b->w == IRW_ADD)
                                          ? (*pos < end ? k[*pos] : NULL) : NULL;
                // ★★★ RFC-0113 R5 (소유자 2026-10-02 «bitset_insert + 거절») — `add` 는 수의 덧셈 하나만 뜻한다. 비트셋에 넣는 것은
                //   `bitset_insert` 다. 한 낱말이 두 일을 하면 «값을 버린 `add s 100 .`» 을 막는 규칙을 예외 없이 세울 수 없었다.
                //   (비트셋인지는 선언 폭을 아는 지역으로 판정한다 — 폭을 모르는 자리는 하강이 런타임 태그로 가르던 그대로다.)
                if (b->w == IRW_ADD && bset_op0 && ir_operand_bset_w(c, bset_op0) && veq(nd->tok.lex, "add")) {
                    ir_fail(c, "E-BITSET-ADD",
                            "`add` on a bitset is spelled `bitset_insert <set> <n> .` — `add` means numeric addition only "
                            "(RFC-0113 R5), pairing with `bitset_remove`", nd->line);
                    return;
                }
                // ★★★ RFC-0150 §8-29 (소유자 2026-10-17 «다 추천대로») — 옛 `count` 를 가른 이름은 **받는 종류**도 가른다.
                //   `bitset_count` 와 `stack_count` 는 같은 셈(IRW_COUNT)으로 내려가서, 스택에 `bitset_count` 를 주면 스택의 원소 수가
                //   나왔다. `len` 은 조각의 길이라 집합 · 스택에 주면 VM 에서 «len needs a slice» 로 멈췄다 — 번역 때 말한다.
                //   (종류는 선언된 지역 · 매개변수의 타입 낱말로 판정한다. 모르는 자리는 전처럼 둔다.)
                if ((b->w == IRW_COUNT || b->w == IRW_LEN) && *pos < end) {
                    proven_u8str_view_t kw = ir_operand_kindword(c, k[*pos]);
                    if (b->w == IRW_COUNT && veq(kw, "stack")) {
                        ir_fail(c, "E-TYPE-ARG", "`bitset_count` counts the members of a bitset — this is a stack: write `stack_count <stack> .`", nd->line);
                        return;
                    }
                    if (b->w == IRW_LEN && (veq(kw, "bitset") || veq(kw, "stack"))) {
                        ir_fail(c, "E-TYPE-ARG", veq(kw, "bitset")
                                ? "`len` is the length of a slice — this is a bitset: its member count is `bitset_count <set> .`"
                                : "`len` is the length of a slice — this is a stack: its element count is `stack_count <stack> .`", nd->line);
                        return;
                    }
                }
                for (proven_size_t i = 0; i < b->arity; i++) ir_value(c, k, pos, end);
                // ★★★ **atomic ordering** (RFC-0018 §6.1) — 선택 절 `order <name>`(어휘 안 늘림).
                //   하위 3비트에 인코딩(0=relaxed 1=acquire 2=release 3=acq_rel 4=seq_cst). 생략=seq_cst.
                proven_i64 ameta = 0;
                if ((b->w >= IRW_ALOAD && b->w <= IRW_AFENCE) || b->w == IRW_SFENCE) {
                    ameta = 4;   // 기본 seq_cst
                    if (*pos + 1 < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "order") && is_atom(k[*pos + 1])) {
                        proven_u8str_view_t o = k[*pos + 1]->tok.lex;
                        proven_i64 ord = veq(o, "relaxed") ? 0 : veq(o, "acquire") ? 1 : veq(o, "release") ? 2
                                       : veq(o, "acq_rel") ? 3 : veq(o, "seq_cst") ? 4 : -1;
                        if (ord < 0) {
                            ir_fail(c, "E-ATOMIC-ORDER", "unknown memory ordering — one of relaxed·acquire·release·acq_rel·seq_cst", nd->line);
                            return;
                        }
                        // ★ op 별 허용 ordering (§6.1): load=relaxed/acquire/seq_cst · store=relaxed/release/seq_cst ·
                        //   fence=acquire/release/acq_rel/seq_cst · rmw/cas=임의.
                        bool ok = true;
                        if (b->w == IRW_ALOAD)  ok = (ord == 0 || ord == 1 || ord == 4);
                        else if (b->w == IRW_ASTORE) ok = (ord == 0 || ord == 2 || ord == 4);
                        else if (b->w == IRW_AFENCE || b->w == IRW_SFENCE) ok = (ord != 0);
                        if (!ok) {
                            ir_fail(c, "E-ATOMIC-ORDER", "this memory ordering is not valid for this atomic op (a load cannot release, a store cannot acquire, a fence cannot be relaxed)", nd->line);
                            return;
                        }
                        ameta = ord;
                        *pos += 2;
                    }
                }
                proven_size_t ei = ir_emit(c, b->w, ameta);
                // ★ 비트셋 원소 범위검사를 **선언 폭**으로 (F4/F5). 폭을 못 알면(파라미터·집합연산
                //   결과 등) 0 을 남겨 두 백엔드가 똑같이 64(물리 폭)로 후퇴한다 — 발산 없음.
                //   집합삽입 add 는 런타임에 태그/종류로 갈리므로 이 폭이 수치 add 를 안 건드린다.
                if (bset_op0) {
                    proven_u8 bw = ir_operand_bset_w(c, bset_op0);
                    //   비트 23(0x800000) = '비트셋 폭 있음', 하위 바이트 = 폭(1..64). add 의
                    //   미패치 즉값은 **수치 meta** 라 폭과 혼동되므로 전용 플래그로 구분한다.
                    if (bw) ir_at(c, ei)->a = (proven_i64)(0x800000 | bw);
                }
                return;
            }
            // ★ 문맥 머리 낱말은 **같은 이름의 사용자 op 이 있으면 그 부름이다** (2026-10-04, `copy` 와 같은 규칙 — RFC-0132 P3).
            //   전에는 `proc drain` 을 선언하고 문장 머리에서 부르면 이 특수형이 가로채 엉뚱한 `E-IR-ARITY` 가 났다(apps 를 짜다 밟았다).
            //   골든은 «op 이름이 drain 이어도 된다» 를 일부러 확인한다 — 그래서 예약하지 않고 사용자 op 을 고른다.
            bool ctx_user_ = false;
            if (veq(nd->tok.lex, "drain") || veq(nd->tok.lex, "schedule") || veq(nd->tok.lex, "yield") ||
                veq(nd->tok.lex, "channel") || veq(nd->tok.lex, "chsend") || veq(nd->tok.lex, "chrecv") ||
                veq(nd->tok.lex, "await") || veq(nd->tok.lex, "unsafe_fn")) {
                bool uf_ = false; proven_size_t ui_ = ir_def_find_in(c, nd->tok.lex, &uf_);
                // ★ 액터 처리기(`on drain`)는 고르지 않는다 — 처리기는 `send x drain` 으로만 닿고, 같은 파일의 `drain c .` 는 특수형이어야 한다.
                ctx_user_ = uf_ && !c->out->defs[ui_].is_actor;
            }
            // ★★★ **`drain <actor>`** (RFC-0009 — async 배달의 drain 지점, 사용자 결정 D1).
            //   그 인스턴스의 메일박스를 FIFO 로 비운다(문맥 문장 헤드 — 렉서 키워드가 아니다).
            if (!ctx_user_ && veq(nd->tok.lex, "drain")) {
                if (*pos >= end) { ir_fail(c, "E-IR-UNSUP", "`drain` needs an actor instance — `drain <actor>`", nd->line); return; }
                ir_node(c, k[(*pos)++]);            // 인스턴스를 민다
                ir_emit(c, IRW_DRAIN, 0);
                return;
            }
            // ★★★ **`schedule .`** (RFC-0009 D6 — 결정적 스케줄러). `drain <actor>` 이 인스턴스 하나를
            //   비운다면, `schedule` 은 **모든 actor 의 대기 메시지 전부**를 quiescence 까지 배달한다
            //   (문맥 문장 헤드 — 렉서 키워드가 아니다). 인자 없음. 기본 순서 FIFO(결정적).
            if (!ctx_user_ && veq(nd->tok.lex, "schedule")) {
                ir_emit(c, IRW_SCHED, 0);
                return;
            }
            // ★★★ **`yield`** (green thread, RFC-0009 2/3) — 실행 중 태스크가 스케줄러에 양보한다.
            //   문맥 문장 헤드(렉서 키워드 아님). 태스크 안에서만 뜻이 있다(밖이면 no-op 스케줄러 진입).
            if (!ctx_user_ && veq(nd->tok.lex, "yield")) {
                ir_emit(c, IRW_YIELD, 0);
                return;
            }
            // ★★★ **channel** (RFC-0009 3/3) — bounded FIFO 통신 채널. 모두 문맥 낱말(새 키워드 0개).
            //   `channel [<elemtype>]` 만들기 · `chsend <ch> <v>` 넣기(full 이면 블록) · `chrecv <ch>`
            //   빼기(empty 면 블록). 블록은 green thread 의 yield 로 — sender/recver 가 오면 재개한다.
            if (!ctx_user_ && veq(nd->tok.lex, "channel")) {
                // 선택적 원소 타입 토큰을 소비한다(런타임 값은 vmv_t 라 타입은 표식일 뿐 — 완전 타이핑은 후속).
                if (*pos < end && is_atom(k[*pos]) && !veq(k[*pos]->tok.lex, "unbounded")) (*pos)++;
                // ★★★ **`channel … unbounded` 는 거절한다** (RFC-0009 D5 · unbounded mailbox 와 같은 규율).
                //   2026-10-21: «아직» 이 아니라 짓지 않기로 정했다(RFC-0150 Q6 ⓒ · 정본 §10 (4)).
                //   채널 버퍼는 고정(VM_CHAN_CAP)이라 **진짜로 못 자란다** — 무한이라 하면 반쯤 거짓이다.
                //   RFC 는 unbounded ⇒ alloc 효과(+ RFC-0043 allocator capability)를 요구하는데, 안 쓰는
                //   권한을 요구하는 또 다른 반쪽 거짓이 된다. `bounded 0`·unbounded mailbox 를 거절한 그
                //   규율(닿을 수 없는 약속은 거짓말)로. 진짜 성장(allocator 스레딩)이 오면 그때 연다.
                if (*pos < end && is_atom(k[*pos]) && veq(k[*pos]->tok.lex, "unbounded")) {
                    ir_fail(c, "E-CHAN-UNBOUNDED",
                            "`channel … unbounded` is not accepted: a channel without an end has no memory "
                            "bound you could read from the source, and the cost of a line must be written on "
                            "it (canon §1.3, §10 (4)). Use a bounded `channel` — a full channel makes the "
                            "sender wait, and that wait is visible", nd->line);
                    return;
                }
                ir_emit(c, IRW_CHNEW, 0);
                return;
            }
            if (!ctx_user_ && veq(nd->tok.lex, "chsend")) {
                if (*pos + 1 >= end) { ir_fail(c, "E-IR-UNSUP", "`chsend` needs `<channel> <value>`", nd->line); return; }
                ir_node(c, k[(*pos)++]);   // 채널 핸들
                ir_node(c, k[(*pos)++]);   // 값
                ir_emit(c, IRW_CHSEND, 0);
                return;
            }
            if (!ctx_user_ && veq(nd->tok.lex, "chrecv")) {
                if (*pos >= end) { ir_fail(c, "E-IR-UNSUP", "`chrecv` needs `<channel>`", nd->line); return; }
                ir_node(c, k[(*pos)++]);   // 채널 핸들
                ir_emit(c, IRW_CHRECV, 0);
                return;
            }
            // ★★★ **await** (RFC-0009 §8.3) — `spawn <op>` 이 준 job 핸들을 받아, 그 태스크가 끝날 때까지
            //   블록했다가 결과를 준다. 문맥 낱말(새 키워드 0개).
            if (!ctx_user_ && veq(nd->tok.lex, "await")) {
                if (*pos >= end) { ir_fail(c, "E-IR-UNSUP", "`await` needs a job handle — `await <h>`", nd->line); return; }
                ir_node(c, k[(*pos)++]);   // job 핸들
                ir_emit(c, IRW_AWAIT, 0);
                return;
            }
            // ★★★ **`unsafe_fn <op>`** (RFC-0066) — export extern op 의 **주소**를 값으로 낸다(콜백).
            //   다음 원자가 op 이름이다. 씨에 함수 포인터로 넘어간다 — 경계 밖은 씨의 규율(unsafe).
            if (!ctx_user_ && veq(nd->tok.lex, "unsafe_fn")) {
                if (*pos >= end || !is_atom(k[*pos])) {
                    ir_fail(c, "E-FN-VALUE", "`unsafe_fn` must be followed by an op name — `unsafe_fn <op>`", nd->line);
                    return;
                }
                bool ff; proven_size_t fi = ir_def_find_in(c, k[*pos]->tok.lex, &ff);
                (*pos)++;
                if (!ff) { ir_fail(c, "E-FN-UNDEF", "`unsafe_fn` names an op that does not exist", nd->line); return; }
                if (!c->out->defs[fi].is_export) {
                    ir_fail(c, "E-FN-NOTEXPORT",
                            "`unsafe_fn <op>` needs an `export extern` op — only those have a C-callable "
                            "symbol whose entry checks the contract (RFC-0066 §2). A plain op has no "
                            "address C can call", nd->line);
                    return;
                }
                // ★★★ **콜백은 능력을 요구할 수 없다** (RFC-0066 — E-FN-CAP). 콜백은 **씨가 부른다**,
                //   그리고 씨는 건네줄 능력이 없다. `cap` 파라미터를 가진 op 을 콜백 값으로 내주면,
                //   그 능력을 채울 자리가 경계 밖에 없다. 능력이 필요한 일은 **콜백 밖**에서 하고,
                //   콜백은 순수/제한된 효과로 둔다.
                if (c->out->defs[fi].param_cap) {
                    ir_fail(c, "E-FN-CAP",
                            "`unsafe_fn <op>` names an op that requires a CAPABILITY (a `cap` "
                            "parameter) — but a callback is entered BY C, and C has no capability to "
                            "hand it. Do the capability-needing work OUTSIDE the callback and keep the "
                            "callback pure or limited-effect (RFC-0066)", nd->line);
                    return;
                }
                ir_emit(c, IRW_FNREF, (proven_i64)fi);
                return;
            }
            // ☞ 옛 전위 `fold` · `map` · `filter`(RFC-0016)는 라이브러리 `collection` 이다(RFC-0150 Q3). 그 이름은 이제 저자의 것이다 —
            //   여기서 이름으로 가로채면 같은 이름의 사용자 op 이 불리지 않는다.
            bool isdef; proven_size_t di = ir_def_find_q(c, nd, &isdef);
            if (!isdef) {   /* ★ 모듈 한정 op 참조 X.op → 뒤 마디로 해소 (RFC-0011) */
                di = ir_modqual_find(c, nd->tok.lex, &isdef);
            }
            if (isdef) {
                proven_size_t np = c->out->defs[di].nparams;
                // ★★★ RFC-0147 (2026-10-12) — **권한은 받은 이름 그대로 넘긴다**(정본 §7.2.1 (1b)). 지역 이름에 옮겨 담은 권한을
                //   op 의 권한 자리에 대면 거절한다. 전엔 이 검사가 잎에만 있었다 — 잎이 라이브러리 뒤로 가면서, 그대로 두면
                //   `let k cap io out.` 뒤에 `stdio.write k. …` 가 서게 된다(옮기기 전의 `write_out k. …` 는 거절이었다).
                for (proven_size_t ci = 0; ci < np && ci < 32 && *pos + ci < end; ci++) {
                    if (!((c->out->defs[di].param_cap >> ci) & 1u) || !is_atom(k[*pos + ci])) continue;
                    proven_u8str_view_t cn = k[*pos + ci]->tok.lex, cgot = { 0 };
                    if (ir_param_cap_kind(c->def_form, cn, &cgot) || !ir_local_cap_kind(c->def_form, cn, &cgot)) continue;
                    char abuf[256];
                    low_bfmt(abuf, sizeof abuf, "`{}` is a LOCAL that a `cap {}` was copied into. A capability is not a value "
                             "you carry in a local name: only a parameter of this op names a right it was handed, so pass the "
                             "parameter itself (RFC-0030 D2)", low_sv((const char *)cn.ptr, (int)cn.size), low_sv((const char *)cgot.ptr, (int)cgot.size));
                    ir_fail_buf(c, "E-CAP-LOCAL", abuf, nd->line);
                    return;
                }
                // ★ RFC-0147 (2026-10-12) — 첫 입력이 권한인 op 을 **권한 없이** 불렀다. 수가 모자란 것이 아니라 권한을 빠뜨린 것이다.
                //   (권한을 받는 빌트인 연산이 라이브러리 뒤로 가면서, 이 실수는 감싸개를 부르는 자리에서 난다.)
                if (*pos + np == end + 1 && (c->out->defs[di].param_cap & 1u)) {
                    proven_u8str_view_t ck0 = { 0 };
                    if (!(*pos < end && is_atom(k[*pos]) && ir_param_cap_kind(c->def_form, k[*pos]->tok.lex, &ck0))) {
                        char abuf[256];
                        low_bfmt(abuf, sizeof abuf, "`{}` takes a capability as its FIRST argument, and none is given here. A "
                                 "right is handed down by name from the entry (`input out cap io .`), never ambient — pass the "
                                 "capability this op received (RFC-0030 D2)",
                                 low_sv((const char *)nd->tok.lex.ptr, (int)nd->tok.lex.size));
                        ir_fail_buf(c, "E-CAP-MISSING", abuf, nd->line);
                        return;
                    }
                }
                if (*pos + np > end) {
                    // ★ 2026-09-14 — 이름과 수를 댄다. 옛 문장의 «줄 끝에 `,`» 권고는 RFC-0103 에서 죽은 규칙이었다.
                    char abuf[256];
                    low_bfmt(abuf, sizeof abuf, "`{}` takes {} argument{} but {} {} given here — an op call "
                             "is `<name> <arg>…` with exactly as many arguments as its `input` clauses",
                             low_sv((const char *)nd->tok.lex.ptr, (int)nd->tok.lex.size), PROVEN_ARG((size_t)((size_t)np)), proven_arg_cstr(np == 1 ? "" : "s"),
                             PROVEN_ARG((size_t)((size_t)(end - *pos))), proven_arg_cstr((end - *pos) == 1 ? "is" : "are"));
                    ir_fail_buf(c, "E-IR-ARITY", abuf, nd->line);
                    return;
                }
                // ★★★ **가변인자 씨 호출** (RFC-0063 §5) — 고정 인자 + **나머지 전부**를 밀고,
                //   IRW_EXTERN 을 **호출 지점에서** 직접 낸다(고정 arity 를 쓰는 IRW_CALL 대신).
                //   총 인자 수를 상위 비트에 실어, 백엔드가 스택에서 그만큼 읽어 씨 함수를 부른다.
                if (c->out->defs[di].is_variadic) {
                    proven_size_t argc = 0;
                    for (proven_size_t i = 0; i < np; i++)     { ir_value(c, k, pos, end); argc++; }
                    while (*pos < end && !c->failed)           { ir_value(c, k, pos, end); argc++; }
                    if (argc > 0x7fff) { ir_fail(c, "E-IR-ARITY",
                        "a variadic C call has more arguments than the tool can carry", nd->line); return; }
                    ir_emit(c, IRW_EXTERN, (proven_i64)(di | (argc << 16)));
                    ir_rg_guard(c, &c->out->defs[di].out_rg, nd->line);   // C 가 준 값
                    return;
                }
                proven_size_t xf_[LOW_MAX_PARAMS] = { 0 }, xt_[LOW_MAX_PARAMS] = { 0 };
                if (np > LOW_MAX_PARAMS) { ir_fail(c, "E-IR-ARITY", "an op takes more inputs than the tool can carry", nd->line); return; }
                for (proven_size_t i = 0; i < np; i++) {
                    // ★★★ **참조를 인자로 넘기는 것은 아직 코어 밖이다 — 그리고 그것을 *말한다*.**
                    //   (2026-07-19, lib/out.low 을 지으며 드러났다.)
                    //   여태 이 모양은 `--check` 를 **초록으로 통과하고 런타임에 죽었다**:
                    //     `bump (mut_ref q)` → "E-VM-TYPE: field access needs a record/view"
                    //   피호출자가 받는 것은 레코드가 아니라 **참조 값**인데, 양 백엔드의 `field`
                    //   (그리고 field 쓰기)가 참조를 따라갈 줄 모른다.
                    //   ★★ **초록 체크가 거짓말을 하고 있었다** — 이 도구의 규율은 그 반대다:
                    //     *"`--check` 는 컴파일러가 받지 않을 단위에서 초록일 수 없다."*
                    //     E-ESCAPE 은 이것을 못 잡는다(그건 **반환** 안의 ref 만 본다).
                    //   ★ 아무 픽스처도 참조를 인자로 넘긴 적이 없어서 여태 안 보였다(교훈 6).
                    //   ☞ 제대로 하려면 **빌림 추적을 빠른 경로까지 보존**해야 한다(HANDOFF §5-2):
                    //     생 포인터로 낮추면 양성은 돌지만 E-VM-EXCL/READONLY 트랩이 **사라진다** —
                    //     배타성이 런타임 추적이기 때문이다. 그래서 지금은 **거절하고 이름을 부른다.**
                    if (*pos < end) {
                        // ★★★ **참조를 인자로 넘기는 것을 *기록* 한다** (2026-07-19).
                        //   전엔 여기서 거절했다 — 피호출자의 `field` 가 참조를 못 따라가서
                        //   `--check` 초록 + 런타임 사망이었기 때문이다. 이제 따라간다(vm_through).
                        //   ★ 다만 그것은 **런타임 검사**(프레임 세대 · 빌림 스택)에 기대므로,
                        //     그 추적이 없는 **빠른 경로에는 내릴 수 없다** ⇒ 피호출자를 표시해
                        //     태그 경로에 남긴다. 속도를 포기하는 자리를 **이름으로** 표시하는 것이,
                        //     생 포인터로 낮춰 **음성 트랩을 조용히 지우는 것**보다 낫다.
                        //   ☞ 인자는 `(mut_ref q)` 처럼 GROUP 으로 싸여 올 수 있고,
                        //     FORM 은 머리 토큰이 `.tok` 자체다(kids[0] 이 아니다).
                        const low_cst_t *a2 = k[*pos];
                        while (a2 && a2->kind == LOW_CST_GROUP && a2->nkids) a2 = a2->kids[0];
                        proven_u8str_view_t hl = { 0 };
                        if (a2 && (a2->kind == LOW_CST_ATOM || a2->kind == LOW_CST_FORM)) hl = a2->tok.lex;
                        if (hl.size && (veq(hl, "ref") || veq(hl, "mut_ref") || veq(hl, "addr")))
                            c->out->defs[di].takes_ref_arg = true;
                        // ★ RFC-0132 T2b-2 — 쓸 수 있는 매개변수(`mut`·`owned`·`mut_ref`)에 넘기는 나열 리터럴은
                        //   읽기 전용 상수(ⓑ)가 아니라 **틀 안 임시(ⓒ)** 다(§13.2) — 받는 쪽이 쓸 수 있어야 한다.
                        if (a2 && a2->kind == LOW_CST_FORM && a2->nkids >= 2 && is_atom(a2->kids[0]) &&
                            a2->kids[0]->tok.kw == LOW_KW_LIT && i < 32 && ((c->out->defs[di].param_mutw >> i) & 1u))
                            c->lit_frame = true;
                    }
                    xf_[i] = *pos;
                    ir_value(c, k, pos, end);
                    xt_[i] = *pos;
                    c->lit_frame = false;
                }
                ir_emit(c, IRW_CALL, (proven_i64)di);
                ir_xsite_note(c, (const low_cst_t *const *)k, xf_, xt_, np, 0);   // ★ W-20261104-1345 — 겹침 검사 건너뛰기가 읽는다
                return;
            }
            // ★ enum 값 — 변형의 **인덱스**로 낮아진다(런타임 태그 없음, 비용 가시).
            if (ir_is_enum_variant(c, nd->tok.lex)) {
                ir_emit(c, IRW_CONST, ir_variant_index(c, nd->tok.lex));
                return;
            }
            // ★ actor 의 상태 필드 — **expr 섬 안에서도** 풀려야 한다(`set value expr value + 1 .`).
            if (ir_is_sfield(c, nd->tok.lex)) {
                ir_emit(c, IRW_LOAD, 0);
                ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, nd->tok.lex));
                return;
            }
            // ★★ PRINCIPLES.md §0 교훈 5 — **이 이름이 명세에 있는가?**
            //   있다면 사용자의 오류가 아니라 **내 결함이다.** 그러면 그렇게 말해야 한다.
            //   (SPEC-002 §256: MVP = match/defer/await/comptime/actor/list **제외**.
            //    명세가 스스로 "나중" 이라 적어 둔 낱말들이다 — 그것을 "없는 이름" 이라 하면
            //    사용자는 오타를 찾으러 간다. 없는 오타를.)
            if (ir_is_postmvp_word(nd->tok.lex)) {
                ir_fail(c, "E-IR-UNSUP",
                        veq(nd->tok.lex, "select")
                            ? "`select` (choosing among channels) IS in the spec — the tool does not implement it yet. "
                              "That is the TOOL's gap, not an error in your program (§4.7). The lanewise blend "
                              "`select <mask> <a> <b>` is now spelled `lane_select` (RFC-0127)"
                            : "this word IS in the spec — the tool does not implement it yet. "
                        "That is the TOOL's gap, not an error in your program "
                        "(the standard names this case: §4.7)", nd->line);
                return;
            }
            // ★ **모듈 상수** — 값을 그 자리에 **박는다**(접기). 지역보다 뒤에 본다:
            //   지역이 같은 이름을 가리면 지역이 이긴다(섀도잉은 별도 검사가 잡는다).
            for (proven_size_t mi = 0; mi < c->nmconst; mi++)
                if (proven_u8str_view_eq(c->mconst[mi], nd->tok.lex)) {
                    ir_emit(c, IRW_CONST, c->mconstv[mi]);
                    return;
                }
            // ★ RFC-0015 §6.3 — 배열 모듈 상수: 읽기 전용 상수 풀의 그 바이트(읽는 자리마다 같은 한 자리 — 풀이 같은 바이트를 합친다)
            for (proven_size_t mi = 0; mi < c->nmdata; mi++)
                if (proven_u8str_view_eq(c->mdata[mi], nd->tok.lex)) {
                    if (ir_ctfe_answer_emit(c, c->mdatand[mi], nd->line)) return;
                    const char *why = low_ctfe_call_why(c->mdatand[mi]);
                    ir_fail(c, "E-CONST-NOTCOMPTIME", why ? why : "this array module constant's `comptime` call did not run at compile time", nd->line);
                    return;
                }
            // ★★★ RFC-0112 D5(3) (WO-0212) — **영역 블록의 이름을 인자로 건넨다.** 영역 매개변수는 실행 중
            //   슬롯이 하나 있지만 값은 쓰이지 않는다(뿌리는 번역 시점에 정해진다) — 그래서 0 을 싣는다.
            //   전엔 여기서 `E-IR-UNDEF` 였다: 영역을 아래로 건네는 길이 문법만 있고 동작이 없었다(F7).
            if (ir_is_region_name(c, nd->tok.lex)) { ir_emit(c, IRW_CONST, 0); return; }
            ir_fail_undef(c, nd);
            return;
        }
    }
    ir_node(c, nd);
}

// ── expr island — precedence climbing ────────────────────────────────────────
// ★★★ **표의 정본은 SPEC-002 §2.6.1 이다**(RFC-0091). 여기 숫자와 그 표는 게이트
//   `check-expr` 가 대조한다 — 한쪽만 고치면 빨간불이 난다.
//     5  * /        좌
//     4  + -        좌
//     3  비교        **비결합**  (E-EXPR-CHAIN)
//     2  and        좌
//     1  or         좌
// ★★ 예전엔 `and` 와 `or` 가 **같은 1** 이었다. 그러면 `a or b and c` 가 왼쪽부터 묶여
//   `(a or b) and c` 가 된다 — 다른 모든 언어와 **반대**이고, 읽는 사람이 확인할 수 없는
//   방식으로 틀린다. 명세(RFC-0001 §6.6)는 처음부터 6·7 로 **갈라 적어** 두었는데
//   구현이 안 따랐다: **명세가 앞서 있었고 아무도 대조하지 않았다.**
#define IR_PREC_CMP 3
static int ir_prec(const low_cst_t *nd) {
    if (!is_atom(nd)) return -1;
    if (nd->tok.kind == LOW_TOK_OP) { char ch = (char)nd->tok.lex.ptr[0]; return (ch == '*' || ch == '/') ? 5 : 4; }
    proven_u8str_view_t v = nd->tok.lex;
    if (veq(v, "eq") || veq(v, "ne") || veq(v, "lt") || veq(v, "le") || veq(v, "gt") || veq(v, "ge"))
        return IR_PREC_CMP;
    if (veq(v, "and")) return 2;
    if (veq(v, "or"))  return 1;
    return -1;
}
static void ir_island_binop(ir_ctx_t *c, const low_cst_t *opk) {
    if (opk->tok.kind == LOW_TOK_OP) {
        switch ((char)opk->tok.lex.ptr[0]) {
            case '+': ir_emit(c, IRW_ADD, 0); return;
            case '-': ir_emit(c, IRW_SUB, 0); return;
            case '*': ir_emit(c, IRW_MUL, 0); return;
            case '/': ir_emit(c, IRW_DIV, 0); return;
            default: break;
        }
    }
    const ir_builtin_t *b = ir_builtin(opk->tok.lex);
    if (b && b->arity == 2) { ir_emit(c, b->w, 0); return; }
    ir_fail(c, "E-IR-UNSUP", "unsupported expr-island operator", opk->line);
}
// ★★★ **섬 안에서 op 호출은 괄호가 필수다** (SPEC-002 §2.6.1 · RFC-0091 결정 3).
//   `expr len d ge 4` 는 사람이 `(len d) ge 4` 로 읽지만, 섬의 문법에는 적용(병치)이
//   없으므로 도구는 `len` 을 **값 이름**으로 찾다가 못 찾는다. 그러면 나오는 말이
//   `E-IR-UNDEF: undefined name in expression` — **이름이 없다**고 한다. 그런데 이름은
//   있다. 없는 것은 **괄호**다. 도구가 원인이 아니라 증상을 말하면 쓰는 사람은
//   엉뚱한 데(오타·import)를 뒤진다. ⇒ 그 낱말이 **아는 op** 이면 그렇게 말한다.
static bool ir_island_bad_app(ir_ctx_t *c, const low_cst_t *nd) {
    if (!is_atom(nd) || nd->tok.kind != LOW_TOK_IDENT) return false;
    if (ir_prec(nd) >= 0) return false;                      // 중위 연산자 자리는 여기 아님
    const ir_builtin_t *bi_ = ir_builtin(nd->tok.lex);
    bool known = bi_ != NULL, zero = bi_ && bi_->arity == 0;
    // 사용자 op 도 마찬가지다 — `fn`/`proc` 선언에서 그 이름을 찾는다.
    if (!known && c->pr)
        for (proven_size_t q = 0; q < c->pr->nforms && !known; q++) {
            const low_cst_t *ct = c->pr->forms[q];
            if (ct->kind != LOW_CST_FORM || ct->nkids < 2 || !is_atom(ct->kids[0]) || !is_atom(ct->kids[1]))
                continue;
            proven_u8str_view_t h = ct->kids[0]->tok.lex;
            proven_size_t ni = 1;
            if (veq(h, "export") && ct->nkids >= 3 && is_atom(ct->kids[1]) && is_atom(ct->kids[2])) {
                h = ct->kids[1]->tok.lex; ni = 2;
            }
            if (!veq(h, "fn") && !veq(h, "proc")) continue;
            if (proven_u8str_view_eq(ct->kids[ni]->tok.lex, nd->tok.lex)) {
                known = zero = true;
                for (proven_size_t q2 = ni + 1; q2 < ct->nkids; q2++)
                    if (is_atom(ct->kids[q2]) && veq(ct->kids[q2]->tok.lex, "input")) { zero = false; break; }
            }
        }
    if (!known) return false;
    // ★ 2026-11-10 (W-20261110-2349) — 인자 없는 op 의 부름(`z .`)은 이름 하나와 점이라 표면 패스가 괄호로 싸지 않는다(싸면 다른 자리가
    //   달라진다). 다른 값 자리처럼 그 이름을 부름으로 읽는다(ir_node). 전에는 이 자리에서 «컴파일러 버그» 라고 말하고 거절했다.
    if (zero) return false;
    // ★ RFC-0142 (1.8) — 섬 안의 호출도 제 점으로 닫히고, 표면 패스가 그것을 괄호로 싸서 내려 준다. 맨 호출이 여기 닿으면
    //   표면 패스의 잘못이다(1.7 까지는 저자의 실수 E-EXPR-APP 였다).
    ir_fail(c, "E-IR-SURFACE", "internal: an op call reached an `expr` island unparenthesised — the surface pass wraps every call; "
            "this is a compiler bug, not a mistake in the program", nd->line);
    return true;
}
 void ir_island_climb(ir_ctx_t *c, low_cst_t *const *k, proven_size_t n, proven_size_t *pos, int minp) {
    if (*pos < n && ir_island_bad_app(c, k[*pos])) return;
    if (*pos < n) {
        // ★ 2026-12-07 (W-20261207-0800) — **섬의 피연산자도 검사층의 답을 읽는다**(RFC-0148 S4-2 의 규칙을 `ir_value` 밖의 이 자리에도).
        //   섬은 피연산자 마디 하나를 `ir_node` 로 내려서 `ir_value` 의 채우기를 지나지 않았다. 그래서 같은 식이 적은 꼴에 따라 타입을 얻거나
        //   잃었다: `expr reduce_add v. . / 8.0` 의 나눗셈은 폭 미상(`lw_fround(0, …)` · f32 반올림 없음), `expr (reduce_add v. .) / 8.0` 은 f64 —
        //   두 꼴의 정의 해시가 달랐다(골든 «formatter changes meaning», `--ir` 이 검사를 먼저 돌게 된 뒤 드러남). 그림자가 모를 때만 채운다.
        proven_size_t t0 = c->tsp;
        const low_cst_t *nd0 = k[*pos];
        ir_node(c, k[(*pos)++]);
        if (low_tc_notes_live() && !c->failed && !c->tstk_bad && c->tsp == t0 + 1 && c->tsp <= 64 && !c->tstk[c->tsp - 1].known) {
            const low_cst_t *in = nd0;
            while (in->kind == LOW_CST_GROUP && in->nkids == 1) in = in->kids[0];
            low_tcnote_t t;
            if (low_tc_note_of(in, &t) || low_tc_note_of(nd0, &t)) {
                ityp_t nt = ir_note_ity(&t);
                if (nt.known) c->tstk[c->tsp - 1] = nt;
            }
        }
    } else ir_emit(c, IRW_CONST, 0);
    bool had_cmp = false;   // ★ 이 자리에서 비교를 이미 하나 먹었는가(비결합 판정)
    while (*pos < n && !c->failed) {
        int prec = ir_prec(k[*pos]);
        if (prec < minp) break;
        // ★★★ **비교는 비결합이다** (SPEC-002 §2.6.1). `a lt b lt c` 는 수학의 `a<b<c` 로
        //   읽히지만 어떤 결합으로 묶어도 그 뜻이 아니다 — 왼쪽부터 묶으면 `(a lt b) lt c`,
        //   즉 **bool 을 c 와 견준다**. 조용히 다른 뜻이 되느니 **거절한다**.
        //   명세는 처음부터 "체이닝 금지" 라고 적었는데 도구는 통과시키고 있었다.
        if (prec == IR_PREC_CMP) {
            if (had_cmp) {
                ir_fail(c, "E-EXPR-CHAIN",
                        "comparisons do not chain in an `expr` island — `a lt b lt c` reads like "
                        "mathematics but means `(a lt b) lt c`, which compares a bool with a number. "
                        "Say what you mean: `expr (a lt b) and (b lt c)`", k[*pos]->line);
                return;
            }
            had_cmp = true;
        }
        const low_cst_t *opk = k[(*pos)++];
        // ★★ 섬의 `and`/`or` 도 **단락 평가**다(정본 §6.3.2 표) — 전위와 같은 모양(BRZ·BR·CONST·NOT)
        //   으로 짓는다. 전엔 양쪽을 다 계산하는 `and` 옵코드를 내서 `expr (ne n 0) and (eq (mod x n) 0)`
        //   이 n = 0 에서 E-VM-DIV0 으로 멈췄다(전위 `and` 는 멈추지 않는다, 2026-09-28).
        if (is_atom(opk) && opk->tok.kind == LOW_TOK_IDENT && (veq(opk->tok.lex, "and") || veq(opk->tok.lex, "or"))) {
            bool is_or = veq(opk->tok.lex, "or");
            if (is_or) ir_emit(c, IRW_NOT, 0);                 // or: 왼쪽이 참이면 건너뛴다
            proven_size_t brz = ir_emit(c, IRW_BRZ, 0);
            ir_island_climb(c, k, n, pos, prec + 1);          // ★ 오른쪽은 **여기서만** 계산된다
            ir_emit(c, IRW_NOT, 0); ir_emit(c, IRW_NOT, 0);   // 0/1 정규화
            proven_size_t brend = ir_emit(c, IRW_BR, 0);
            ir_at(c, brz)->a = (proven_i64)c->code.len;
            ir_emit(c, IRW_CONST, is_or ? 1 : 0);              // 단락된 답
            ir_at(c, brend)->a = (proven_i64)c->code.len;
            continue;
        }
        ir_island_climb(c, k, n, pos, prec + 1);
        ir_island_binop(c, opk);
    }
}

// ★★★ RFC-0148 S4-0 — **두 층의 답을 같은 마디에서 맞댄다** (`LOWENT_LIST_TYPES=1` · 재는 도구). 마디 하나가 값 하나를 그림자에 올렸으면
//   (마디가 뒤따르는 낱말을 먹지 않고 — 닫힌 식 하나다)
//   검사층이 그 마디에 적어 둔 답(`low_tc_note_of`)과 그림자의 꼭대기를 한 줄로 낸다: `TYPES <op> <줄> <머리> <검사층> <하강층>`.
//   판정은 `scripts/check-type-layers.py` 가 한다 — 여기는 사실만 낸다.
static void ir_types_line(ir_ctx_t *c, const low_cst_t *nd) {
    low_tcnote_t t; bool seen = low_tc_note_of(nd, &t);
    char tb[64], ib[96];
    static const char *K[] = { "?", "int", "float", "bool", "slice", "wrap", "named", "other" };
    if (!seen) low_bfmt(tb, sizeof tb, "-");
    else if (t.k == 1 && t.lit) low_bfmt(tb, sizeof tb, "lit");
    else if (t.k == 1) low_bfmt(tb, sizeof tb, "int{}{}{}", PROVEN_ARG((unsigned)t.bits), proven_arg_char(t.sign ? 's' : 'u'), proven_arg_cstr(t.nominal == 1 ? "z" : t.nominal ? "n" : ""));
    else if (t.k == 2 && t.lit) low_bfmt(tb, sizeof tb, "flit");
    else if (t.k == 2) low_bfmt(tb, sizeof tb, "float{}", PROVEN_ARG((unsigned)t.bits));
    else if (t.k == 4) low_bfmt(tb, sizeof tb, "slice:{}{}{}{}", proven_arg_cstr(t.eflt ? "f" : "i"), PROVEN_ARG((unsigned)((unsigned)t.ebits)), proven_arg_char((char)(t.esign ? 's' : 'u')), proven_arg_cstr(t.enom == 1 ? "z" : ""));
    else if (t.k == 6 && t.ebits) low_bfmt(tb, sizeof tb, "segs:{}{}{}{}", proven_arg_cstr(t.eflt ? "f" : "i"), PROVEN_ARG((unsigned)((unsigned)t.ebits)), proven_arg_char((char)(t.esign ? 's' : 'u')), proven_arg_cstr(t.enom == 1 ? "z" : ""));
    else if (t.k == 5 && t.pk == 4) low_bfmt(tb, sizeof tb, "wrap{}:slice:{}{}{}{}", PROVEN_ARG((unsigned)((unsigned)t.wrap)), proven_arg_cstr(t.eflt ? "f" : "i"), PROVEN_ARG((unsigned)((unsigned)t.ebits)), proven_arg_char((char)(t.esign ? 's' : 'u')), proven_arg_cstr(t.enom == 1 ? "z" : ""));
    else if (t.k == 5) low_bfmt(tb, sizeof tb, "wrap{}:{}{}{}{}", PROVEN_ARG((unsigned)((unsigned)t.wrap)), proven_arg_cstr(K[t.pk & 7]), PROVEN_ARG((unsigned)((unsigned)t.pbits)), proven_arg_char((char)(t.psign ? 's' : 'u')), proven_arg_cstr(t.pnom == 1 ? "z" : ""));
    else low_bfmt(tb, sizeof tb, "{}", proven_arg_cstr(K[t.k & 7]));
    ityp_t it = c->tstk[c->tsp - 1];
    proven_u8str_view_t cn = c->tnam[c->tsp - 1];
    if (!it.known) low_bfmt(ib, sizeof ib, "?|{}", low_sv((const char *)cn.ptr, (int)(cn.size > 60 ? 60 : cn.size)));
    else low_bfmt(ib, sizeof ib, "{}{}{}|{}", proven_arg_cstr(it.flt ? "float" : "int"), PROVEN_ARG((unsigned)((unsigned)it.bits)), proven_arg_char((char)(it.sign ? 's' : 'u')),
                  low_sv((const char *)cn.ptr, (int)(cn.size > 60 ? 60 : cn.size)));
    proven_u8str_view_t dn = c->def_form ? low_op_header(c->def_form).name : (proven_u8str_view_t){ 0 };
    while (nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    const low_cst_t *h = (nd->kind == LOW_CST_FORM && nd->nkids && nd->kids[0]->kind == LOW_CST_ATOM) ? nd->kids[0] : nd;
    if (h != nd && nd->nkids >= 2 && veq(h->tok.lex, "call_builtin") && nd->kids[1]->kind == LOW_CST_ATOM) h = nd->kids[1];   // 잎의 이름을 낸다
    const char *hk = nd->kind == LOW_CST_ATOM ? (nd->tok.kind == LOW_TOK_NUMBER ? "<num>" : nd->tok.kind == LOW_TOK_STRING ? "<str>" : "<name>") : NULL;
    proven_u32 ln = h->tok.line ? h->tok.line : nd->line;
    const char *fl = c->def_form ? low_cst_file_for_line(c->def_form, ln) : NULL;
    if (fl) { const char *b = strrchr(fl, '/'); fl = b ? b + 1 : fl; }
    low_fpf(low_stderr(), "TYPES\t{}:{}\t{}\t{}\t{}\t{}\n", proven_arg_cstr(fl ? fl : ""), low_sv((const char *)dn.ptr, (int)dn.size), PROVEN_ARG((unsigned)((unsigned)ln)),
            low_sv(hk ? hk : (h->kind == LOW_CST_ATOM ? (const char *)h->tok.lex.ptr : "("), hk ? (int)strlen(hk) : (int)(h->kind == LOW_CST_ATOM ? h->tok.lex.size : 1)), proven_arg_cstr(tb), proven_arg_cstr(ib));
}
 void ir_node(ir_ctx_t *c, const low_cst_t *nd) {
    if (c->failed) return;
    switch (nd->kind) {
        case LOW_CST_ATOM:
            if (nd->tok.lex.size >= 8 && memcmp(nd->tok.lex.ptr, "machine.", 8) == 0) {
                bool found;
                proven_i64 mv = ir_machine(nd->tok.lex, &found);
                if (!found) { ir_fail(c, "E-CFG-UNKNOWN-PROP", "no such machine property", nd->line); return; }
                ir_emit(c, IRW_CONST, mv);   // comptime 상수 — 런타임 비용 0
                return;
            }
            if (nd->tok.kind == LOW_TOK_NUMBER) {
                proven_i64 v;
                // ★ RFC-0151 — 받는 자리가 128 비트이면(검사층이 그 마디에 적은 답) 128 비트 상수로 싣는다: 아래 64 비트를 밀고
                //   `w128.make` 가 위 64 비트(부호까지)를 붙인다. `u64` 를 넘는 리터럴이 다른 자리에 오면 거절한다(조용히 감지 않는다).
                {
                    low_tcnote_t tn; proven_u64 lo = 0, hi = 0;
                    const bool w128 = low_tc_note_of(nd, &tn) && tn.k == 1 && tn.bits == 128;
                    const int big = ir_int_lit128(nd->tok.lex, &lo, &hi);
                    if (w128 && big >= 0) { ir_emit(c, IRW_CONST, (proven_i64)lo); ir_emit(c, IRW_MK128, (proven_i64)hi); return; }
                    // 검사층의 답이 없는 길(`--ir` · `--why-slow` · `--unchecked`)에서는 64 비트를 넘는 리터럴이 설 곳이 128 비트 자리뿐이므로
                    //   그대로 128 비트 상수로 싣는다. (작은 리터럴의 128 비트 자리는 그 길에서는 64 비트로 남는다 — 검사를 거친 길만 언어다.)
                    if (big > 0 && !low_tc_notes_live()) { ir_emit(c, IRW_CONST, (proven_i64)lo); ir_emit(c, IRW_MK128, (proven_i64)hi); return; }
                    if (big > 0) {
                        ir_fail(c, "E-LIT-RANGE", "this literal is wider than 64 bits, and the place it goes to is not a 128-bit "
                                "integer (`u128` / `i128`) — it has no value there (RFC-0151)", nd->line);
                        return;
                    }
                }
                if (ir_int_lit(nd->tok.lex, &v)) { ir_emit(c, IRW_CONST, v); return; }
                double dv = low_num_to_double(nd->tok.lex);  // ★ 구분자 `_` 를 거른다(한 벌)
                { low_tcnote_t tn;   // ★ W-20261227-1943 — `f32` 를 받는 자리의 리터럴은 32 비트로 한 번 반올림한다(검사층이 그 마디에 적은 답)
                  if (low_tc_notes_live() && low_tc_note_of(nd, &tn) && tn.k == 2 && tn.bits == 32 && !tn.lit) dv = (double)(float)dv; }
                proven_i64 bits;
                memcpy(&bits, &dv, 8);
                ir_emit(c, IRW_FCONST, bits);
                return;
            }
            // ★ **텍스트 리터럴도 값이다** — 여태 렉서만 알고 IR 은 몰라 값 자리에서 거절됐다
            //   (E-IR-UNSUP). 렉서는 이미 옳게 한다: 한 줄이면 개행 없는 문자열, 개행을
            //   남기려면 빈 줄 하나, CRLF 처리, 본문은 **원문 그대로**. 남은 것은 이 한 줄이었다.
            //   ⇒ 텍스트 리터럴이 개행·따옴표·제어 바이트의 **정공법**이다(이스케이프 불요).
            // ★★★★★ **문자 리터럴 → 수 상수** (2026-08-07 · 소유자 결정).
            //   접두사가 **폭**을, 내용이 **값**을 정한다 — 문자열 접두사 가족과 같은 어휘다:
            //     (없음)·u8  → u8  바이트        `u8'd'` = 100
            //     u          → u16 코드 유닛     `u'한'`  = 54620
            //     U          → u32 코드포인트    `U'😀'` = 128512
            //   ★ 한 칸에 **안 들어가면 거절**한다. `u8'한'` 은 UTF-8 3 바이트이고,
            //     `u'😀'` 는 서러게이트 **쌍**이다 — 조용히 자르는 것이 이 언어가 가장 싫어하는
            //     오답이다. 잘라 놓고 "문자 하나" 라고 부르면 그 리터럴이 거짓말이 된다.
            //   ☞ 왜 짓나: `lib/regex.low` 이 자기 이스케이프 글자를 **십진수로** 적고 있었고
            //     (`if eq c 100` = 'd'), `lib/fmt.low` 은 **주석으로 글자를 날랐다**
            //     (`put_byte buf pos 45 . rem '-'`). **주석은 검사되지 않는다.**
            if (nd->tok.kind == LOW_TOK_CHAR) {
                proven_i32 cw = ir_str_prefix_width(nd->tok.aux);
                if (veq(nd->tok.aux, "r")) cw = -1;   // 날 문자열 접두사는 문자열에만 붙는다
                if (cw < 0) {
                    ir_fail(c, "E-STR-PREFIX",
                            "unknown literal prefix. The set is CLOSED: `u` (a UTF-16 code unit) · "
                            "`U` (a code point). Characters and strings share it (`r` is for strings only — a "
                            "character literal has one unit, so there is nothing to keep raw). There is no `u8` "
                            "prefix: this language's default IS u8, so `u8'x'` said nothing that "
                            "`'x'` did not — a pure synonym, and synonyms are not kept (SPEC-002 2.5)", nd->line);
                    return;
                }
                proven_u8str_view_t cv = low_tok_body(&nd->tok);
                if (!ir_unescape(c, cv, nd->line, &cv)) return;
                if (cv.size == 0) {
                    ir_fail(c, "E-CHAR-EMPTY",
                            "a character literal is EMPTY. There is no such value — a character "
                            "literal names ONE unit, and none is not one. For an empty string write "
                            "\"\"", nd->line);
                    return;
                }
                if (cw > 1 && !ir_widen_units(c, cv, cw, nd->line, &cv)) return;
                if (cv.size != (proven_size_t)cw) {
                    ir_fail(c, "E-CHAR-WIDTH",
                            "this character does not fit ONE unit of the prefix you chose. `u8'…'` "
                            "holds one BYTE (a Hangul syllable is three in UTF-8), `u'…'` one UTF-16 "
                            "code unit (a non-BMP character is a surrogate PAIR), `U'…'` one code "
                            "point. Widen the prefix, or use a string — the tool will not silently "
                            "keep the first unit and call it the character", nd->line);
                    return;
                }
                proven_u64 val = 0;
                for (proven_size_t z = cw; z-- > 0; ) val = (val << 8) | cv.ptr[z];
                ir_emit(c, IRW_CONST, (proven_i64)val);
                return;
            }
            if (nd->tok.kind == LOW_TOK_STRING || nd->tok.kind == LOW_TOK_TEXTLIT) {
                proven_u8str_view_t val = low_tok_body(&nd->tok);
                // ★★★ **접두사가 원소폭을 정한다** (RFC-0035 D5). 두 표면이 **같은 어휘**를
                //   쓴다: 인라인 `u"AB"` 와 여러 줄 `text TERM u … TERM`.
                //   ☞ 전엔 텍스트 리터럴의 태그가 **무엇이든 받고 조용히 버려졌다** — `text
                //     zzz_not_an_encoding END` 가 `check: ok` 였다. 태그 자리를 렉싱해 놓고
                //     읽는 이가 없으면 그 자리는 **약속처럼 보이는 빈칸**이다.
                proven_i32 ew = ir_str_prefix_width(nd->tok.aux);
                if (ew < 0) {
                    ir_fail(c, "E-STR-PREFIX",
                            "unknown literal prefix. The set is CLOSED: `u` (UTF-16 code units, "
                            "slice u16) · `U` (code points, slice u32) · `r` (a raw string: bytes, no escapes). Both surfaces share u and U — "
                            "`u\"AB\"` and `text TERM u`. There is no `u8` prefix: the default IS "
                            "u8, so `u8\"…\"` said nothing that `\"…\"` did not (SPEC-002 2.5 forbids "
                            "synonyms). "
                            "A prefix outside the set names nothing, and accepting it would mean "
                            "the tool kept a promise it never made", nd->line);
                    return;
                }
                // 텍스트 리터럴 본문은 **원문 그대로**다 — 풀지 않는다. 따옴표 리터럴만 푼다.
                if (nd->tok.kind == LOW_TOK_STRING && !veq(nd->tok.aux, "r") &&
                    !ir_unescape(c, val, nd->line, &val)) return;
                if (ew > 1 && !ir_widen_units(c, val, ew, nd->line, &val)) return;
                proven_size_t si = c->out->nstrs;
                for (proven_size_t i = 0; i < c->out->nstrs; i++)
                    if (c->out->strew[i] == (proven_u8)ew && !c->out->strrel[i] &&
                        proven_u8str_view_eq(c->out->strs[i], val)) { si = i; break; }
                if (si == c->out->nstrs) {
                    if (!ir_room_strs(c->out)) { ir_fail(c, "E-IR-UNSUP", "too many string literals", nd->line); return; }
                    c->out->strew[c->out->nstrs] = (proven_u8)ew;
                    c->out->strs[c->out->nstrs++] = val;
                }
                ir_emit(c, IRW_STR, (proven_i64)si);
                return;
            }
            if (nd->tok.kw == LOW_KW_TRUE)  { ir_emit(c, IRW_CONST, 1); return; }
            if (nd->tok.kw == LOW_KW_FALSE) { ir_emit(c, IRW_CONST, 0); return; }
            if (nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE) {
                bool f; proven_size_t slot = ir_local_find(c, nd->tok.lex, &f);
                if (f && nd->qual_mod.size) f = false;   // ★ 한정 이름은 지역이 아니다(위 ★★★★★)
                if (f) { ir_emit(c, IRW_LOAD, (proven_i64)slot); return; }
                // ★ actor 의 상태 필드 — 지역이 아니라 **인스턴스의 필드**다(슬롯 0).
                if (ir_is_sfield(c, nd->tok.lex)) {
                    ir_emit(c, IRW_LOAD, 0);
                    ir_emit(c, IRW_FIELD, (proven_i64)ir_field_intern(c, nd->tok.lex));
                    return;
                }
                if (ir_glued_local(c, nd->tok.lex, nd->line)) return;   // s.f.g sugar
                bool isdef; proven_size_t di = ir_def_find_q(c, nd, &isdef);
            if (!isdef) {   /* ★ 모듈 한정 op 참조 X.op → 뒤 마디로 해소 (RFC-0011) */
                di = ir_modqual_find(c, nd->tok.lex, &isdef);
            }
                if (isdef && c->out->defs[di].nparams == 0) { ir_emit(c, IRW_CALL, (proven_i64)di); return; }
                if (ir_is_postmvp_word(nd->tok.lex)) {
                    ir_fail(c, "E-IR-UNSUP",
                            veq(nd->tok.lex, "select")
                                ? "`select` (choosing among channels) IS in the spec — the tool does not implement it yet. "
                                  "That is the TOOL's gap, not an error in your program (§4.7). The lanewise blend "
                                  "`select <mask> <a> <b>` is now spelled `lane_select` (RFC-0127)"
                                : "this word IS in the spec — the tool does not implement it yet. "
                            "That is the TOOL's gap, not an error in your program "
                            "(the standard names this case: §4.7)", nd->line);
                    return;
                }
                ir_fail_undef(c, nd);
                return;
            }
            // ★ 개행 닫힘이 없어진 뒤(RFC-0103) `expr` 섬이 줄로 나뉘어 고아가
            //   생기는 일은 없다 — 섬은 자기 닫개 `.` 에서 끝난다. 그래서 그 경우를
            //   가리던 판별자(`OP` 머리)와 수리 id `R-ONE-LINE-ISLAND` 를 회수했다.
            //   *규칙이 죽으면 그 규칙이 만든 병의 처방도 죽는다.*
            // ★★★★★ **섬에는 단항이 없다** — 그것을 **이름 붙여** 말한다(2026-08-29, spill 22).
            //   전엔 `expr - 5` 가 `E-IR-UNSUP: unsupported atom` 으로 죽었다. 그 진단은
            //   *"이 도구가 아직 못 낮춘다"* 는 뜻이라, 읽는 사람은 **곧 될 것**으로 읽는다.
            //   실제로는 문서가 *"단항은 섬에 없다"* 고 **정해 둔** 것이다(SPEC-002 §2.5 · RFC-0091).
            //   ☞ *구현의 빈틈과 언어의 결정을 같은 진단으로 말하면, 둘 다 못 읽는다.*
            if (c->island && nd->kind == LOW_CST_ATOM &&
                (veq(nd->tok.lex, "-") || veq(nd->tok.lex, "+") ||
                 veq(nd->tok.lex, "!") || veq(nd->tok.lex, "~"))) {
                ir_fail(c, "E-EXPR-UNARY",
                        "an `expr` island has INFIX operators only — there is no unary form. "
                        "`expr - 5` has nothing on the left of `-`. Write the prefix op instead "
                        "(`neg 5`, `not b`, `bit_not x`), or give the left operand. The island "
                        "exists to read like arithmetic; a unary sign would make `a - 5` and "
                        "`a (- 5)` two readings of the same letters (SPEC-002 §2.5 · RFC-0091)",
                        nd->line);
                return;
            }
            // ★★★ WO-0220 (소유자 결정 A1-a) — `if` 는 **문**이다(정본 §6.5.2 (4)). 값 자리의 `if` 는 «처리기가 아직 못 한다»
            //   가 아니라 **언어가 정한 것**이다 — 부록 A 에서 if-식 행을 뺐다. 전엔 이 자리가 `E-IR-UNSUP` 이라 `--check` 가 초록이었다.
            if (nd->kind == LOW_CST_ATOM && nd->tok.kw == LOW_KW_IF) {
                ir_fail(c, "E-IF-VALUE",
                        "`if` is a STATEMENT — it gives no value (§6.5.2 (4)). Choose the value in each branch "
                        "instead: `var x u64 6 .  if c do set x 5 . end`, or `return` from each branch",
                        nd->line);
                return;
            }
            ir_fail(c, "E-IR-UNSUP", "unsupported atom in the S5 core", nd->line);
            return;
        case LOW_CST_GROUP:
            // a paren group nested inside an island re-enters island context
            // (§2.6: 섬 내부 괄호 = 무점 구조 표지) → allow bare infix here
            if (nd->nkids == 1 && nd->kids[0]->kind == LOW_CST_FORM)
                ir_run_ex(c, nd->kids[0]->kids, 0, nd->kids[0]->nkids, true);
            else if (nd->nkids == 1)
                ir_node(c, nd->kids[0]);
            else
                ir_emit(c, IRW_CONST, 0);
            return;
        case LOW_CST_FORM: {
            const low_cst_t *prev = c->cur_form;   // ★ 중첩을 위해 저장·복원한다
            c->cur_form = nd;
            ir_run(c, nd->kids, 0, nd->nkids);
            c->cur_form = prev;
            return;
        }
        case LOW_CST_ACCESS:   // ★ 더는 만들어지지 않는다 — 중위 `to`/`in` 을 없앴다
            ir_fail(c, "E-IR-UNSUP", "infix access is gone", nd->line);
            return;
        default:
            ir_fail(c, "E-IR-UNSUP", "unsupported construct in the S5 core (string)", nd->line);
            return;
    }
}

 void ir_run_ex(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n, bool allow_infix) {
    if (c->failed) return;
    if (n == 0) { ir_emit(c, IRW_CONST, 0); return; }
    if (is_atom(k[start]) && k[start]->tok.kw == LOW_KW_EXPR) {   // expr island head
        proven_size_t ipos = 0;
        c->island++;
        ir_island_climb(c, k + start + 1, n - 1, &ipos, 0);
        c->island--;
        if (ipos != n - 1 && !c->failed)
            ir_fail(c, "E-IR-EXTRA", "trailing operands after expr island", k[start]->line);
        return;
    }
    if (allow_infix) {   // inside an island's paren group, bare infix is the island
        // ★★★ **기호만 보고 낱말은 안 봤다.** 여기는 `+ - * /`(LOW_TOK_OP)가 있을 때만
        //   섬으로 다시 들어갔다. 그래서 `expr (1 lt 2) and (2 lt 3)` 이 **E-IR-ARITY** 로
        //   죽었다 — 괄호 안이 전위로 파싱되어 `1` 을 머리로 읽은 것이다.
        //   하필 그것은 비결합 진단이 *"이렇게 쓰라"* 고 권하는 바로 그 형태였다:
        //   **도구가 시킨 대로 쓰면 도구가 거절했다.** 진단문을 쓰면서 그 예제를 실제로
        //   돌려보지 않았다면 영영 몰랐을 결함이다(그래서 돌려봤다).
        //   ⇒ 낱말 중위(`lt`·`and`…)도 같은 증거다. 단 **머리 자리는 세지 않는다**:
        //     `(ge a b)` 는 전위 호출이고 `(a ge b)` 만 중위다.
        for (proven_size_t i = start; i < start + n; i++) {
            if (!is_atom(k[i])) continue;
            bool infix = (k[i]->tok.kind == LOW_TOK_OP) || (i > start && ir_prec(k[i]) >= 0);
            if (!infix) continue;
            proven_size_t ipos = 0;
            c->island++;
            ir_island_climb(c, k + start, n, &ipos, 0);
            c->island--;
            if (ipos != n && !c->failed)
                ir_fail(c, "E-IR-EXTRA", "trailing operands after infix expression", k[start + ipos]->line);
            return;
        }
    }
    proven_size_t pos = start, end = start + n;
    ir_value(c, k, &pos, end);
    // ★ atomic 이면 뒤따르는 `order <name>` 를 여기서 받는다 — 파서가 arity 로 중첩하므로
    //   그 절은 **형제**로 온다(위 `ir_take_order` 주석 참조).
    //   ★ 표시는 **마지막** 명령이다: 피연산자가 먼저 방출되고 op 이 그 뒤에 온다
    //     (처음엔 `ir_value` 전의 길이를 썼다가 `load s` 를 가리켰다).
    if (c->code.len) (void)ir_take_order(c, k, &pos, end, c->code.len - 1);
    if (pos != end && !c->failed)
        ir_fail(c, "E-IR-ARITY", "extra operands in expression (strict arity)", k[pos]->line);
}
 void ir_run(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n) {
    ir_run_ex(c, k, start, n, false);
}

// ★★★★★ **조건 자리의 `and` 는 값이 아니라 분기다** (2026-08-18).
//
//   `if and (ge c 65) (le c 90) . do return add c 32 . end` — 파서에게는 자연스럽고,
//   문자 부류를 판정하는 코드가 **전부 이 모양**이다(HTTP·JSON 파서의 뼈대).
//   그런데 이 모양은 검사를 하나도 안 지웠다. 이유는 분석이 게을러서가 아니라 **낳는
//   모양** 때문이다:
//
//     ge c 65 · brz L · le c 90 · not · not · br J · L: const 0 · J: brz M
//
//   `J` 에서 조건은 **두 경로가 합류한 불리언**이라 술어가 통째로 사라진다. 그래서
//   `c ≤ 90` 을 몸통이 못 본다. 같은 뜻을 중첩 `if` 로 손수 쓰면 **둘 다 지워진다** —
//   즉 *같은 프로그램인데 쓰는 법에 따라 검사가 남았다.*
//
//   ⇒ 고칠 자리는 합류가 아니라 **여기**다. 조건 자리에서는 `and` 를 불리언으로
//     만들지 않고 **분기 여러 개**로 낮춘다. 거짓 목적지가 하나뿐이므로 BRZ 를 여러 개
//     내고 전부 같은 곳으로 꿰매면 된다.
//
//   ★ 의미가 같은가: `and` 는 정수에도 쓰이지만 **논리곱**이다(`(a && b) ? 1 : 0`,
//     상수접기 표와 같은 정의). 그리고 지금 낮추기도 이미 **단락**이다 — 오른쪽은
//     왼쪽이 참일 때만 계산된다. 중첩 분기는 그 순서를 그대로 지킨다.
//     ⇒ 값도 트랩도 같고, 사라지는 것은 **불리언을 물질화하는 일** 뿐이다.
//
//   ☞ `or` 은 안 한다: 참 목적지가 갈라져 꿰맬 곳이 둘이 되고, 무엇보다 **재 보니
//     코퍼스에 값이 없었다**. 값이 있는 쪽만 싣는다.
/* IR_COND_MAXBRZ — low_ir_priv.h */
static bool is_atom_tok_and(const low_cst_t *h) {
    return h->tok.kind == LOW_TOK_IDENT && veq(h->tok.lex, "and");
}
// 괄호는 값을 안 바꾼다 — `and` 를 찾을 때만 벗긴다(방출은 원래 노드로 한다).
static const low_cst_t *ir_cond_peel(const low_cst_t *nd) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    return nd;
}
// ★★ RFC-0197 F4 — `later` 는 **아직 안 낸 오른쪽 형제들의 몫**이다. 뛰는 자리는 IR_COND_MAXBRZ 칸이므로 그 몫까지 들어갈 때만 가른다.
//   전엔 지금까지 낸 수만 보고 갈라서, 왼쪽으로 겹친 `and`(`and and and … a b c d`)가 아홉 개를 넘으면 칸이 먼저 차고 **나머지 조건이
//   버려졌다** — 거짓인 조건을 지나 몸이 돌았다. 가르지 않은 `and` 는 값으로 낸다(뜻은 같고 분석이 덜 볼 뿐이다).
static proven_size_t ir_cond_node(ir_ctx_t *c, const low_cst_t *nd,
                                  proven_size_t *sites, proven_size_t ns, proven_size_t later);
// 평평한 형태(`and A B` 가 형제로 온다) — 스트림에서 하나씩 소비하며 가른다.
static proven_size_t ir_cond_stream(ir_ctx_t *c, low_cst_t *const *k, proven_size_t *pos,
                                    proven_size_t end, proven_size_t *sites, proven_size_t ns, proven_size_t later) {
    if (c->failed) return ns;
    if (*pos < end && is_atom(k[*pos]) && is_atom_tok_and(k[*pos]) &&
        ns + later + 2 <= IR_COND_MAXBRZ) {
        (*pos)++;                                   // `and` 를 소비한다
        ns = ir_cond_stream(c, k, pos, end, sites, ns, later + 1);   // 왼쪽
        ns = ir_cond_stream(c, k, pos, end, sites, ns, later);   // 오른쪽
        return ns;
    }
    // ★ 자기 완결적인 노드(괄호 그룹·arity 로 중첩된 폼)는 **노드 판정에 넘긴다** —
    //   평평한 실행에서도 `and (and A B) C` 의 안쪽이 갈라지도록. 원자는 넘기지 않는다:
    //   원자는 형제를 피연산자로 데려가므로 노드 하나로 끝나지 않는다.
    if (*pos < end && k[*pos] && !is_atom(k[*pos])) {
        const low_cst_t *nd = k[(*pos)++];
        return ir_cond_node(c, nd, sites, ns, later);
    }
    ir_value(c, k, pos, end);
    sites[ns++] = ir_emit(c, IRW_BRZ, 0);
    return ns;
}
// ★★ 조건 자리의 **섬**도 `and` 에서 가른다(2026-09-28, 코드 검토). 섬의 `and` 는 단락 평가로 낮추지만 결과를
//   0/1 로 합류시키므로 몸통이 술어를 못 봤다 — `if expr (lt i (len xs)) and (lt i 8) .` 은 첨자 검사가 남고, 같은
//   뜻의 전위 `if and (lt i (len xs)) (lt i 8) .` 은 지웠다(쓰는 법에 따라 검사가 남는 위 병과 같다).
//   섬의 맨 위 층에 `or` 가 없으면 `and` 가 가장 약한 연산자이므로(§6.3.2 표), 맨 위의 `and` 마다 잘라
//   조각마다 값을 내고 BRZ 를 낸다. 맨 위에 `or` 가 있거나 `and` 가 없으면 0 을 돌려 보통 길로 보낸다.
static proven_size_t ir_cond_island(ir_ctx_t *c, low_cst_t *const *k, proven_size_t n,
                                    proven_size_t *sites, proven_size_t ns, proven_size_t later) {
    proven_size_t nand = 0;
    for (proven_size_t i = 1; i < n; i++) {
        if (!is_atom(k[i])) continue;
        int pr = ir_prec(k[i]);
        if (pr == 1) return 0;                         // 맨 위에 or — 가르지 않는다
        if (pr == 2) nand++;
    }
    if (!nand || ns + later + nand + 1 > IR_COND_MAXBRZ) return 0;
    proven_size_t s = 0;
    for (proven_size_t i = 0; i <= n && !c->failed; i++) {
        if (i < n && !(i > s && is_atom(k[i]) && ir_prec(k[i]) == 2)) continue;
        proven_size_t ipos = 0, len = i - s;
        c->island++;
        ir_island_climb(c, k + s, len, &ipos, 0);
        c->island--;
        if (ipos != len && !c->failed)
            ir_fail(c, "E-IR-EXTRA", "trailing operands after expr island", k[s]->line);
        sites[ns++] = ir_emit(c, IRW_BRZ, 0);
        s = i + 1;
    }
    return ns;
}
static proven_size_t ir_cond_node(ir_ctx_t *c, const low_cst_t *nd,
                                  proven_size_t *sites, proven_size_t ns, proven_size_t later) {
    if (c->failed || !nd) return ns;
    const low_cst_t *h = ir_cond_peel(nd);
    if (h && h->kind == LOW_CST_FORM && h->nkids >= 2 && is_atom(h->kids[0]) && h->kids[0]->tok.kw == LOW_KW_EXPR) {
        proven_size_t r = ir_cond_island(c, h->kids + 1, h->nkids - 1, sites, ns, later);
        if (r) return r;
    }
    // ★ FORM 의 kids[0] 은 **머리 원자**다(헤더 주석과 달리 인자만 있는 게 아니다 —
    //   `le c 90` 이 nkids=3 이다). 그래서 인자는 kids[1], kids[2] 다.
    if (h && h->kind == LOW_CST_FORM && h->nkids == 3 && is_atom_tok_and(h) &&
        ns + later + 2 <= IR_COND_MAXBRZ) {
        ns = ir_cond_node(c, h->kids[1], sites, ns, later + 1);   // 왼쪽 — 거짓이면 곧장 나간다
        ns = ir_cond_node(c, h->kids[2], sites, ns, later);   // 오른쪽 — 왼쪽이 참일 때만 온다
        return ns;
    }
    ir_node(c, nd);
    sites[ns++] = ir_emit(c, IRW_BRZ, 0);
    return ns;
}
// 조건을 낮추고 **거짓일 때 뛰는 자리들**을 돌려준다. 항상 1 개 이상이다.
 proven_size_t ir_cond_brz(ir_ctx_t *c, low_cst_t *const *k, proven_size_t start,
                                 proven_size_t n, proven_size_t *sites) {
    // ★ 조건이 **노드 하나**일 때(파서가 arity 로 중첩한 보통 모양).
    if (n == 1) {
        proven_size_t ns = ir_cond_node(c, k[start], sites, 0, 0);
        if (ns) return ns;
    }
    // ★★ **평평한 실행도 같이 갈라야 한다** (골든 `nest` 가 잡았다). `--ir --flat` 은
    //   중첩 없이 `and (ge …) (le …)` 를 **노드 여럿**으로 준다. 한쪽만 가르면 두 실행이
    //   *다른 코드*를 내고, def 해시가 갈라진다 — RFC-0012 가 오라클인 자리다:
    //   **같은 뜻이면 같은 해시**. 모양이 둘이면 낮추기도 둘 다 알아야 한다.
    if (n >= 2 && is_atom(k[start]) && k[start]->tok.kw == LOW_KW_EXPR) {   // 평평한 실행의 섬
        proven_size_t r = ir_cond_island(c, k + start + 1, n - 1, sites, 0, 0);
        if (r) return r;
    }
    if (n >= 2 && is_atom(k[start]) && is_atom_tok_and(k[start])) {
        proven_size_t pos = start, end = start + n;
        proven_size_t ns = ir_cond_stream(c, k, &pos, end, sites, 0, 0);
        if (pos != end && !c->failed)
            ir_fail(c, "E-IR-ARITY", "extra operands in expression (strict arity)", k[pos]->line);
        if (ns) return ns;
    }
    ir_run(c, k, start, n);
    sites[0] = ir_emit(c, IRW_BRZ, 0);
    return 1;
}

