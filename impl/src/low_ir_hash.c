// low_ir_hash.c — interface hash, canonical TREE encoding, SCC Merkle def-hash, opcode names (see low_ir_priv.h).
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


// ── clause scanning + hashing ─────────────────────────────────────────────────

 bool is_clause_word(proven_u8str_view_t v) { return low_is_clause_word(v); }  // ★ 하나의 어휘

typedef struct { proven_array_t bytes; } hbuf_t;   // of proven_u8
static void hput(hbuf_t *h, const void *p, proven_size_t n) {
    for (proven_size_t i = 0; i < n; i++) (void)proven_array_push(&h->bytes, (const proven_u8 *)p + i);
}
static void hput_view(hbuf_t *h, proven_u8str_view_t v) {
    proven_u32 n = (proven_u32)v.size;
    hput(h, &n, 4);
    hput(h, v.ptr, v.size);
}
static void hput_u32(hbuf_t *h, proven_u32 v) { hput(h, &v, 4); }

// iface-hash: kind + per-param type words + return type words + effects atoms
// ★ 효과 어휘는 **하나**다 — low_check.h 의 요약과 같은 비트를 쓴다(두 벌이면 갈린다).
static unsigned ir_effect_bit(proven_u8str_view_t v) {
    if (veq(v, "io")) return IR_EFF_IO;
    if (veq(v, "alloc")) return IR_EFF_ALLOC;
    if (veq(v, "state")) return IR_EFF_STATE;
    if (veq(v, "panic")) return IR_EFF_PANIC;
    if (veq(v, "unsafe")) return IR_EFF_UNSAFE;
    if (veq(v, "heap")) return IR_EFF_HEAP;
    if (veq(v, "device")) return IR_EFF_DEVICE;
    if (veq(v, "atomic")) return IR_EFF_ATOMIC;
    if (veq(v, "wait")) return IR_EFF_WAIT;
    if (veq(v, "concurrent")) return IR_EFF_CONCURRENT;
    return 0u;   // none
}
 void ir_iface_hash(proven_allocator_t work, const low_cst_t *f, low_ir_def_t *d) {
    hbuf_t h = { .bytes = PROVEN_ARRAY_INIT(work, proven_u8, 64).value };
    hput(&h, "LOWIFACE1", 9);
    proven_u8 kind = d->is_calc ? 1 : 2;
    hput(&h, &kind, 1);
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (!is_atom(f->kids[i])) continue;
        proven_u8str_view_t w = f->kids[i]->tok.lex;
        if (!is_clause_word(w)) continue;
        bool is_input = veq(w, "input"), is_output = veq(w, "output"), is_effects = veq(w, "effects");
        // ★★★ RFC-0012 §6.7 — **계약도 인터페이스다.** 여기가 시그니처만 해싱하고 있었다.
        //   §477 의 정의는 `iface-hash = hash(시그니처 + 계약, 본문 제외)` 인데, 실측(2026-07-30):
        //       fn twice … .                       → iface:501eba9b550c4bbb
        //       fn twice … requires le a 100 .      → iface:501eba9b550c4bbb    ← **같다**
        //       fn twice … ensures ge ret a .       → iface:501eba9b550c4bbb    ← **같다**
        //   ⇒ 그리고 그것이 왜 위험한가: §484-492 의 증분 전파는 *"D 가 callee X 를 타입검사·
        //     **계약검사**할 때 의존하는 것은 X 의 iface-hash 다"* 에 기댄다. 계약이 iface 에
        //     없으면 **X 의 계약이 바뀌어도 D 가 캐시 적중**한다 — D 는 **옛 계약을 믿은 채**
        //     남는다. 검사를 지우는 근거가 계약인데(05장·RFC-0055) 그 계약이 바뀐 것을
        //     의존자가 모르면, 그것은 **증명을 낡은 전제 위에 세우는 것**이다.
        //   ⇒ requires·ensures·errors 를 iface 에 싣는다. 절의 토큰을 **소스 순서로** 해싱한다.
        //     순서에 민감한 것은 **안전한 방향의 부정확**이다: 같은 뜻을 다르게 적으면 재빌드가
        //     한 번 더 도는 손해뿐이고, 반대(다른 뜻이 같은 해시)는 캐시가 거짓말을 한다.
        //     (effects 는 아래에서 정규화한다 — 그쪽은 **집합**이라고 문법이 말하기 때문이다.)
        bool is_ctr = veq(w, "requires") || veq(w, "ensures") || veq(w, "errors");
        bool is_reg = veq(w, "access") || veq(w, "inplace") || veq(w, "invalidates") ||
                      veq(w, "disjoint") || veq(w, "origin");
        if (!is_input && !is_output && !is_effects && !is_ctr && !is_reg) continue;
        // ★★★ RFC-0012(내용주소화) × RFC-0057(정규화된 요약) —
        //   `effects` 는 **집합**이다. 그런데 절의 **원문 텍스트**를 해싱하고 있었다:
        //       effects io alloc  →  h:cb42ef12…
        //       effects alloc io  →  h:edaeb15e…     ← **같은 뜻인데 다른 해시**
        //   ⇒ 내용주소화가 **의미가 아니라 철자**를 주소화했다. 그러면 캐시가 갈리고,
        //     "같은 인터페이스" 라는 말이 아무것도 뜻하지 않는다.
        //   ⇒ 효과는 **정규화된 순서**로(비트 오름차순) 해싱한다. 나머지 절은 그대로.
        const char *tag = is_input ? "P" : is_output ? "R" : is_effects ? "E" : is_ctr ? "C" : "X";
        hput(&h, tag, 1);
        if (is_ctr || is_reg) {
            hput_view(&h, w);                       // 어느 절인가(requires/ensures/errors/disjoint/origin…)
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (!is_atom(f->kids[j])) break;
                if (is_clause_word(f->kids[j]->tok.lex)) break;
                hput_view(&h, f->kids[j]->tok.lex);
            }
            continue;
        }
        if (is_effects) {
            unsigned e = 0;
            for (proven_size_t j = i + 1; j < f->nkids; j++) {
                if (f->kids[j]->kind == LOW_CST_GROUP) {
                    hput(&h, "(", 1);
                    const low_cst_t *g = f->kids[j];
                    for (proven_size_t k = 0; k < g->nkids; k++) {
                        if (is_atom(g->kids[k])) hput_view(&h, g->kids[k]->tok.lex);
                        else if (g->kids[k]->kind == LOW_CST_FORM)
                            for (proven_size_t q = 0; q < g->kids[k]->nkids; q++)
                                if (is_atom(g->kids[k]->kids[q])) hput_view(&h, g->kids[k]->kids[q]->tok.lex);
                    }
                    hput(&h, ")", 1);
                    continue;
                }
                if (!is_atom(f->kids[j])) break;
                if (is_clause_word(f->kids[j]->tok.lex)) break;
                e |= ir_effect_bit(f->kids[j]->tok.lex);
            }
            d->effects |= e;
            proven_u8 eb[4] = { (proven_u8)(e & 0xff), (proven_u8)((e >> 8) & 0xff),
                                (proven_u8)((e >> 16) & 0xff), (proven_u8)((e >> 24) & 0xff) };
            hput(&h, eb, 4);
            continue;
        }
        proven_size_t j = i + (is_input ? 2 : 1);   // skip the param name
        for (; j < f->nkids; j++) {
            if (!is_atom(f->kids[j])) break;
            if (is_clause_word(f->kids[j]->tok.lex)) break;
            hput_view(&h, f->kids[j]->tok.lex);
        }
    }
    low_blake3_256(h.bytes.data, h.bytes.len, d->iface_hash);
    proven_array_destroy(&h.bytes);
}

// ── SCC fixed-point Merkle def-hash (SPEC-011 §12.3) ─────────────────────────
// Call sites in the encoding carry the callee's def-hash (topological over the
// SCC DAG). Within an SCC, members are canonically ordered by a preliminary
// name-free hash; in-SCC call sites then carry the member's canonical index, the
// group is hashed once, and each member's def-hash binds (group, index).

typedef enum { ENC_PRELIM, ENC_FINAL } enc_mode_t;

// operand identity encoding (shared by tree nodes)
static void enc_operand(const low_ir_t *ir, low_irw_t w, proven_i64 a, hbuf_t *h,
                        enc_mode_t mode, const int *scc_of, int my_scc, const int *canon_idx) {
    switch (w) {
        case IRW_CALL: {
            if (a & IR_CALL_PD) hput(h, (a & IR_CALL_PDCLOSE) ? "\xfa" : "\xfb", 1);   // ★ RFC-0171 — 갈래 부름은 같은 부름이 아니다(접기 · lowdb)
            a = (proven_i64)IR_CALL_IDX(a);
            proven_size_t ci = (proven_size_t)a;
            if (scc_of[ci] == my_scc) {
                if (mode == ENC_PRELIM) { hput(h, "\xff", 1); hput(h, ir->defs[ci].iface_hash, 32); }
                else { hput(h, "\xfe", 1); hput_u32(h, (proven_u32)canon_idx[ci]); }
            } else {
                hput(h, "\xfd", 1); hput(h, ir->defs[ci].def_hash, 32);
            }
            break;
        }
        case IRW_MAKE: {
            const low_ir_make_t *mk = &ir->makes[a];
            hput_view(h, mk->type_name);
            hput_u32(h, (proven_u32)mk->nfields);
            for (proven_size_t x = 0; x < mk->nfields; x++) hput_view(h, mk->fields[x]);
            break;
        }
        case IRW_WRAP_ERR: hput_view(h, ir->errs[a]); break;
        case IRW_FIELD:    hput_view(h, ir->fields[a]); break;   // field names are structural
        case IRW_STR:      hput_view(h, ir->strs[a]);           // literal bytes are structural
                           if (ir->strrel && ir->strrel[a])      // ★ 주소를 품은 상수 — 가리키는 바이트도 뜻의 일부다
                               for (proven_size_t r_ = 0; r_ < ir->nsrel; r_++)
                                   if (ir->srel[r_].si == (proven_u32)a) { hput_u32(h, ir->srel[r_].off); hput_view(h, ir->strs[ir->srel[r_].tsi]); }
                           break;
        case IRW_LBUFC:    hput_u32(h, (proven_u32)((proven_u64)a & 0xffffffffu)); hput_view(h, ir->strs[(proven_u64)a >> 32]); break;
        case IRW_BFILL:    hput_u32(h, (proven_u32)((proven_u64)a >> 32)); if ((proven_u64)a & 0xffffffffu) hput_view(h, ir->strs[((proven_u64)a & 0xffffffffu) - 1]); break;
        case IRW_RESBLK: {
            // ★ 이 낱말의 정체는 **어느 타입의 칸인가**다 — 주소는 링커가 나중에 준다.
            const low_ir_struct_t *rs = &ir->structs[a];
            hput_u32(h, (proven_u32)rs->total);
            hput_view(h, rs->name);
            break;
        }
        case IRW_MMIOBLK: {
            // ★ 이 낱말의 정체는 **주소**다 — 배치가 같아도 기저가 다르면 다른 블록이다.
            const low_ir_struct_t *ms = &ir->structs[a];
            hput_u32(h, (proven_u32)ms->total);
            proven_i64 mb = ms->mmio_base;
            hput(h, &mb, 8);
            break;
        }
        case IRW_VIEW: case IRW_TRYVIEW: case IRW_ENCODE: {
            // the layout is the type's structural identity
            const low_ir_struct_t *s = &ir->structs[a];
            proven_u8 pk = s->packed ? 1 : 0;
            hput(h, &pk, 1);
            hput_u32(h, (proven_u32)s->align);   // the align contract is part of the type
            hput_u32(h, (proven_u32)s->nf);
            for (proven_size_t x = 0; x < s->nf; x++) {
                hput_view(h, s->f[x].name);
                proven_u8 meta[3] = { s->f[x].size, s->f[x].be ? 1 : 0, s->f[x].flt ? 1 : 0 };
                hput(h, meta, 3);
            }
            break;
        }
        default:
            hput(h, &a, 8);
            break;
    }
}

// ── canonical TREE encoding (SPEC-011 §12.2) ─────────────────────────────────
// The word stream is deterministic post-sugar de-Bruijn code already; for the
// canonical identity we re-express it as the §12.2 tree: expressions become
// nested nodes (reconstructed by symbolic stack simulation — the lowering is
// statement-granular, so the stack is empty at every branch boundary), and
// branch targets are normalized to LABEL ids (order of appearance) instead of
// absolute instruction offsets. Falls back to the flat stream on any stack
// irregularity (never expected; safety for future words).

#define TR_MAXNODE 4096
#define TR_MAXKID  16
#define TR_LABEL   250   // pseudo-words in the tree stream
#define TR_STMT    251
typedef struct { proven_u8 w; proven_i64 a; proven_u16 kid[TR_MAXKID]; proven_u8 nk; } tr_node_t;

 int ir_word_arity(const low_ir_t *ir, low_irw_t w, proven_i64 a) {
    switch (w) {
        /* ★★★ **빌트인의 인자 수는 `low_arity.h` 한 곳에서 온다** (X-0047, 2026-09-21).
           전에는 같은 80 개의 수를 여기에도 손으로 적었고, 떨어지는 `case` 묶음 사이에 새 잎
           (`IRW_AESCTR`)을 끼우자 이웃 셋(`IRW_ALOAD`·`IRW_ELEMCK`·`IRW_SAMESL`)이 **넷을 문다**고
           답했다 — 구간 분석이 스택을 잘못 세어 타입 메타가 사라지고, VM 은 옳은데 네이티브만
           틀렸다. 같은 수를 두 곳에 적은 것이 원인이다. 이제 새 빌트인은 **이 표에 안 들어온다**;
           누가 손으로 다시 적으면 `case` 가 겹쳐 **컴파일이 멈춘다**.
           ☞ 아래에 남은 것은 표면 이름이 없는 **내부 낱말**(90 개)뿐이고, 그것들은 **한 줄씩 닫는다**
             (`case X: return N;` — X-0047 ⓐ). 떨어지는 묶음이 없으니 사이에 끼워도 이웃이 안 바뀐다.
             내부 낱말을 더할 때도 이 모양으로. */
#define X(n, w, a) case w: return a;
        LOW_BUILTINS(X)
#undef X
        case IRW_CONST: return 0;
        case IRW_MK128: return 1;                              // ★ RFC-0151 — 아래 64 비트를 받아 128 비트 정수를 낸다
        case IRW_LOAD: return 0;
        case IRW_STR: return 0;
        case IRW_REF: return 0;
        case IRW_MREF: return 0;
        case IRW_SCHED: return 0;                              // ★ `schedule` — 피연산자 0, 단위 push
        case IRW_YIELD: return 0;                              // ★ `yield` — 피연산자 0, 단위 push
        case IRW_CHNEW: return 0;                              // ★ `channel` — 피연산자 0, 핸들 push
        case IRW_WRAP_ERR: return 0;                           // ★ `none` — 피연산자 0
        case IRW_FCONST: return 0;
        case IRW_WRAP_NONE: return 0;
        case IRW_ARGC: return 0;                               // ★ 인자 개수 — 피연산자 0
        case IRW_RMARK: return 0;                              // ★ region 표식 — 피연산자 0
        case IRW_FNREF: return 0;                              // ★ `unsafe_fn <op>` — 주소를 낸다(0 소비)
        case IRW_NPAIR: return 0;                              // ★ 소켓 쌍 — 피연산자 0(cap 만), option u64 push
        case IRW_CAST: return 1;
        case IRW_UNM: return 1;
        case IRW_ASSERT: return 1;
        case IRW_TTYSIZE: return 0;                            // ★ cap tty — 인자 없음
        case IRW_PANIC: return 0;
        case IRW_BINM: return 2;
        case IRW_WRITE: return 2;                              // ★ (fd, bytes)
        case IRW_RDIN: return 2;                               // ★ (fd, dst)
        case IRW_RNEW: return 2;                               // ★ (mem, depth)
        case IRW_FOPEN: return 2;                              // ★ 스트림 리프 (둘씩)
        case IRW_FREAD: return 2;
        case IRW_FWRITE: return 2;
        case IRW_DREAD: return 2;                              // ★ (dh, dst)
        case IRW_PRENAME: return 2;                            // ★ (old, new)
        case IRW_NSEND: return 2;                              // ★ 소켓 (fd, bytes)/(fd, dst)
        case IRW_NRECV: return 2;
        case IRW_RREAD: return 3;                              // ★ (rh, fd, dst)
        case IRW_RWRITE: return 3;                             // ★ (rh, fd, src)
        case IRW_FSEEK: return 3;                              // ★ (fd, off, whence)
        case IRW_TTYRAW: return 1;                             // ★ cap tty — (on)
        case IRW_TTYREAD: return 1;                            // ★ cap tty — (dst)
        case IRW_FCLOSE: return 1;                             // ★ (fd)
        case IRW_DOPEN: return 1;                              // ★ (path)
        case IRW_DCLOSE: return 1;                             // ★ (dh)
        case IRW_FTYPE: return 1;                              // ★ (path)
        case IRW_LTYPE: return 1;
        case IRW_DMAKE: return 1;                              // ★ (path)
        case IRW_PREMOVE: return 1;                            // ★ (path)
        case IRW_RRESET: return 1;                             // ★ region 표식으로 되돌린다
        case IRW_NCLOSE: return 1;                             // ★ 소켓 (fd)
        case IRW_NLISTEN: return 1;                            // ★ 네트워크 (port)/(fd)
        case IRW_NPORT: return 1;
        case IRW_NCONNECT: return 2;                           // ★ (addr, port) — 2026-10-03: 1 로 남아 있었다(X-0032 에서 주소를 더할 때 이 줄만 안 고쳤다) — 구간 분석의 스택 셈이 한 칸 어긋났다
        case IRW_NRESOLVE: return 1;                           // ★ (name)
        case IRW_PSPAWN: return 1;                             // ★ RFC-0136 — (argv)
        case IRW_PREAD: return 2;                              // ★ (h, dst)
        case IRW_PPOLL: return 1;
        case IRW_PWAIT: return 1;
        case IRW_PKILL: return 1;
        case IRW_NACCEPT: return 1;
        case IRW_WRAP_OK: return 1;
        case IRW_WRAP_SOME: return 1;
        case IRW_ARGV: return 1;
        case IRW_ENVGET: return 1;
        case IRW_ALLOCB: return 1;
        case IRW_HASVAL: return 1;                             // ★ option|result → bool (value_or 의 지연 분기용)
        case IRW_TRY: return 1;
        case IRW_VARRAY: return 1;
        case IRW_ELSE_NONE: return 1;
        case IRW_ELSE_ERR: return 1;
        case IRW_VIEW: return 1;
        case IRW_TRYVIEW: return 1;
        case IRW_ENCODE: return 1;
        case IRW_SPLAT: return 1;
        case IRW_BITCAST: return 1;
        case IRW_SNEW: return 1;
        case IRW_FIELD: return 1;
        case IRW_VREVERSE: return 1;                           // vec → vec (레인 재배열, vec 1개 소비)
        case IRW_VROTATE: return 1;
        case IRW_VSHUFFLE: return 1;
        case IRW_SPOP_INTO: return 1;
        case IRW_DRAIN: return 1;                              // ★ drain — 인스턴스 하나 소비
        case IRW_CHRECV: return 1;                             // ★ chrecv — 채널 하나 소비, 값 push
        case IRW_AWAIT: return 1;                              // ★ await — job 핸들 하나 소비, 결과 push
        case IRW_CHSEND: return 2;                             // ★ chsend — 채널·값 소비, 단위 push
        case IRW_VLOAD: return 2;
        case IRW_FSTORE: return 2;
        case IRW_VAVG: return 2;                               // va, vb → vec (target intrinsic)
        case IRW_ELEMCK: return 2;
        case IRW_ISTORE: return 3;
        case IRW_VSTORE: return 3;
        case IRW_VLOADM: return 4;                             // src, idx, mask, passthrough → vec (merge)
        case IRW_VSTOREM: return 4;                            // dst, idx, vec, mask → ()
        case IRW_PREFETCH: return 2;                           // ★ 슬라이스 + 색인 — 미는 값은 없다(힌트)
        case IRW_RESBLK: return 0;                             // ★ 피연산자 0 — 저장소는 **링커가 준다**(RFC-0039 §9-2)
        case IRW_MMIOBLK: return 0;                            // ★ 피연산자 0 — 기저 주소는 **타입 안에** 있다(RFC-0042 §8-2)
        case IRW_CALL: return (int)ir->defs[IR_CALL_IDX(a)].nparams;
        case IRW_ASEND: return (int)ir->defs[a & 0xffff].nparams;   // ★ async send — 핸들러 파라미터 수(instance+args) 소비
        case IRW_TASEND: return (int)ir->defs[a & 0xffff].nparams;   // ★ try async send — 같은 팝(instance+args), result 를 민다
        case IRW_TSPAWN: return (int)ir->defs[a & 0xffff].nparams;   // ★ task spawn — op 파라미터 수(인스턴스 없음) 소비
        case IRW_MAKE: return (int)ir->makes[a].nfields;
        case IRW_LBUF: return 0;                               // ★ T2b-2 — 피연산자 0, 슬라이스 push
        case IRW_LBUFC: return 0;                              // ★ T2b-3 — 피연산자 0, 슬라이스 push
        case IRW_BFILL: return 1;                              // ★ §13.7 — 슬라이스 → 채운 슬라이스
        case IRW_SCOPY: return 2;                              // ★ RFC-0132 P3 — (받는 쪽, 주는 쪽) → 0
        case IRW_XCHK: return 2;                               // ★ REQ-0036 — 두 조각 → 0(겹치면 멈춘다)
        default:
            return -1;   // statements (STORE/DROP/RET/BR/BRZ) handled separately
    }
}

static void tr_encode_node(const low_ir_t *ir, const tr_node_t *nodes, proven_u16 n, hbuf_t *h,
                           enc_mode_t mode, const int *scc_of, int my_scc, const int *canon_idx) {
    const tr_node_t *nd = &nodes[n];
    hput(h, &nd->w, 1);
    if (nd->w == TR_LABEL || nd->w == TR_STMT || nd->w == (proven_u8)IRW_BR || nd->w == (proven_u8)IRW_BRZ)
        hput_u32(h, (proven_u32)nd->a);   // label id / statement kind — offset-free
    else
        enc_operand(ir, (low_irw_t)nd->w, nd->a, h, mode, scc_of, my_scc, canon_idx);
    proven_u8 nk = nd->nk;
    hput(h, &nk, 1);
    for (proven_u8 k = 0; k < nd->nk; k++)
        tr_encode_node(ir, nodes, nd->kid[k], h, mode, scc_of, my_scc, canon_idx);
}

static void ir_encode_def(const low_ir_t *ir, const low_ir_def_t *d, hbuf_t *h,
                          enc_mode_t mode, const int *scc_of, int my_scc, const int *canon_idx) {
    hput(h, d->iface_hash, 32);

    // label ids: branch targets in order of target offset (offset-independent ids)
    proven_i64 targets[64]; proven_size_t ntargets = 0;
    for (proven_size_t i = 0; i < d->ncode; i++)
        if ((d->code[i].w == IRW_BR || d->code[i].w == IRW_BRZ) && ntargets < 64) {
            bool seen = false;
            for (proven_size_t t = 0; t < ntargets && !seen; t++) seen = targets[t] == d->code[i].a;
            if (!seen) targets[ntargets++] = d->code[i].a;
        }
    for (proven_size_t a2 = 0; a2 + 1 < ntargets; a2++)   // sort ascending
        for (proven_size_t b2 = a2 + 1; b2 < ntargets; b2++)
            if (targets[b2] < targets[a2]) { proven_i64 t = targets[a2]; targets[a2] = targets[b2]; targets[b2] = t; }

    static tr_node_t nodes[TR_MAXNODE];
    proven_u16 stmts[TR_MAXNODE]; proven_size_t nstmts = 0, nnodes = 0;
    proven_u16 stk[256]; proven_size_t sp = 0;
    bool ok = d->ncode <= TR_MAXNODE;

    for (proven_size_t i = 0; i < d->ncode && ok; i++) {
        // ★★ 넘치면 **포기한다**(아래 식 자리와 같은 처방). 전엔 이 자리에서만 라벨 표지를
        //   *조용히 안 넣고* 계속 갔다 — 부분 트리로 검증하면 그 검증은 거짓말이다.
        //   ☞ 검증기는 *"통과"* 와 *"못 봤다"* 를 갈라 말해야 하고, 그 둘 사이에
        //     *"덜 보고 통과"* 라는 셋째 답은 없어야 한다.
        for (proven_size_t t = 0; t < ntargets; t++)
            if (targets[t] == (proven_i64)i) {   // label marker
                if (nnodes >= TR_MAXNODE) { ok = false; break; }
                nodes[nnodes] = (tr_node_t){ .w = TR_LABEL, .a = (proven_i64)t, .nk = 0 };
                stmts[nstmts++] = (proven_u16)nnodes++; LOW_HWM("ir:tr-nodes", nnodes, TR_MAXNODE);
            }
        if (!ok) break;
        low_irw_t w = d->code[i].w;
        proven_i64 a = d->code[i].a;
        int ar = ir_word_arity(ir, w, a);
        if (ar >= 0) {   // expression node
            // ★ W-20261209-2214 — 식 더미(stk)도 256 칸이다. 전엔 재지 않고 넣었다(갈래가 64 를 넘는 enum 이 열리자 ASan 이 찾았다).
            if ((proven_size_t)ar > sp || ar > TR_MAXKID || nnodes >= TR_MAXNODE || sp - (proven_size_t)ar >= sizeof stk / sizeof stk[0]) { ok = false; break; }
            tr_node_t nd = { .w = (proven_u8)w, .a = a, .nk = (proven_u8)ar };
            for (int k = ar; k-- > 0; ) nd.kid[k] = stk[--sp];
            nodes[nnodes] = nd;
            stk[sp++] = (proven_u16)nnodes++;
            continue;
        }
        // statement words
        proven_u8 nk = 0; proven_u16 kid0 = 0; proven_i64 sa = a;
        switch (w) {
            case IRW_STORE: case IRW_DROP: case IRW_RET:
                if (sp == 0) { ok = false; break; }
                kid0 = stk[--sp]; nk = 1;
                break;
            case IRW_BRZ:
                if (sp == 0) { ok = false; break; }
                kid0 = stk[--sp]; nk = 1;
                for (proven_size_t t = 0; t < ntargets; t++) if (targets[t] == a) sa = (proven_i64)t;
                break;
            case IRW_BR:
                for (proven_size_t t = 0; t < ntargets; t++) if (targets[t] == a) sa = (proven_i64)t;
                break;
            default:
                ok = false;
                break;
        }
        if (!ok || nnodes >= TR_MAXNODE) { ok = false; break; }
        tr_node_t nd = { .w = (proven_u8)w, .a = sa, .nk = nk };
        if (nk) nd.kid[0] = kid0;
        nodes[nnodes] = nd;
        stmts[nstmts++] = (proven_u16)nnodes++;
    }
    if (ok && sp != 0) ok = false;   // dangling expression — not statement-granular

    if (ok) {
        hput(h, "LOWTREE1", 8);
        hput_u32(h, (proven_u32)nstmts);
        for (proven_size_t s2 = 0; s2 < nstmts; s2++)
            tr_encode_node(ir, nodes, stmts[s2], h, mode, scc_of, my_scc, canon_idx);
        return;
    }
    // fallback: flat stream (safety — not expected with the current lowering)
    hput(h, "LOWFLAT1", 8);
    hput_u32(h, (proven_u32)d->ncode);
    for (proven_size_t i = 0; i < d->ncode; i++) {
        proven_u8 w = (proven_u8)d->code[i].w;
        hput(h, &w, 1);
        enc_operand(ir, d->code[i].w, d->code[i].a, h, mode, scc_of, my_scc, canon_idx);
    }
}

typedef struct {
    const low_ir_t *ir;
    // ★ W-20261209-1712 — 칸은 ir_def_hashes 가 op 수만큼 잡는다(전엔 스택에 [IR_MAXDEFS] 칸씩 일곱 — 한도를 올리면 스택이 넘쳤다).
    int  *index, *low, *scc_of;
    bool *onstack;
    int  *stack, sp, next_index, nsccs;
    int  *scc_members;   // members grouped by emission; see scc_start
    int  *scc_start;     // ndefs + 1
    int  nmembers;
} scc_t;

static void scc_visit(scc_t *s, int u) {
    s->index[u] = s->low[u] = s->next_index++;
    s->stack[s->sp++] = u; s->onstack[u] = true;
    const low_ir_def_t *d = &s->ir->defs[u];
    if (d->lowered)
        for (proven_size_t i = 0; i < d->ncode; i++) {
            if (d->code[i].w != IRW_CALL) continue;
            int v = (int)IR_CALL_IDX(d->code[i].a);
            if (s->index[v] < 0) { scc_visit(s, v); if (s->low[v] < s->low[u]) s->low[u] = s->low[v]; }
            else if (s->onstack[v] && s->index[v] < s->low[u]) s->low[u] = s->index[v];
        }
    if (s->low[u] == s->index[u]) {   // root: pop one SCC (emitted callees-first)
        s->scc_start[s->nsccs] = s->nmembers;
        int v;
        do {
            v = s->stack[--s->sp]; s->onstack[v] = false;
            s->scc_of[v] = s->nsccs;
            s->scc_members[s->nmembers++] = v;
        } while (v != u);
        s->nsccs++;
    }
}

 void ir_def_hashes(proven_allocator_t work, low_ir_t *ir) {
    // ★ 여기서 **조용히 돌아서면 모든 def 해시가 0 이 된다** — 내용 주소화가 꺼지고
    //   모든 op 이 같은 주소를 갖는다. 이제 op 수는 IR_MAXOPS 에서 이미 거절되므로
    //   여기 도달할 수 없다. 그래도 남겨 둔다: 도달하면 **말한다**(조용히 틀리지 않는다).
    if (ir->ndefs > IR_MAXDEFS) {
        low_diag_t d_ = { .sev = LOW_SEV_ERROR, .code = "E-IR-LIMIT",
                          .msg = "this compilation unit has more ops than the tool can carry, and "
                                 "the CONTENT HASHES were about to be skipped SILENTLY — every op "
                                 "would have gotten the same address (all zeroes). Content "
                                 "addressing IS this language's identity (SPEC-011). Split the unit",
                          .line = 0, .col = 0 };
        (void)proven_array_push(&ir->diags, &d_);
        ir->ok = false;
        return;
    }
    // unlowered defs have no body: their def-hash stands in as the iface-hash
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        if (!ir->defs[i].lowered) memcpy(ir->defs[i].def_hash, ir->defs[i].iface_hash, 32);

    scc_t s = { .ir = ir, .sp = 0, .next_index = 0, .nsccs = 0, .nmembers = 0 };
    static int *g_sccw; static bool *g_sccb; static proven_size_t g_sccw_cap, g_sccb_cap;   // ★ W-20261209-1712 — 자라는 칸
    {   const proven_size_t n1 = ir->ndefs + 1;
        LOW_FIT(g_sccw, g_sccw_cap, 7 * n1); LOW_FIT(g_sccb, g_sccb_cap, n1);
        s.index = g_sccw; s.low = g_sccw + n1; s.scc_of = g_sccw + 2 * n1; s.stack = g_sccw + 3 * n1;
        s.scc_members = g_sccw + 4 * n1; s.scc_start = g_sccw + 5 * n1; s.onstack = g_sccb;
        memset(g_sccw + 6 * n1, 0, n1 * sizeof *g_sccw);   // canon_idx — 전엔 `= { 0 }` 로 비웠다
    }
    for (proven_size_t i = 0; i < ir->ndefs; i++) { s.index[i] = -1; s.scc_of[i] = -1; s.onstack[i] = false; }
    for (proven_size_t i = 0; i < ir->ndefs; i++)
        if (ir->defs[i].lowered && s.index[i] < 0) scc_visit(&s, (int)i);
    s.scc_start[s.nsccs] = s.nmembers;

    int *canon_idx = g_sccw + 6 * (ir->ndefs + 1);
    for (int g = 0; g < s.nsccs; g++) {
        int *members = &s.scc_members[s.scc_start[g]];
        int n = s.scc_start[g + 1] - s.scc_start[g];
        // canonical member order by preliminary (name-free) hash
        proven_u8 prelim[IR_MAXDEFS > 64 ? 64 : IR_MAXDEFS][32];   // n ≤ ndefs; scratch per group
        for (int m = 0; m < n && m < 64; m++) {
            hbuf_t h = { .bytes = PROVEN_ARRAY_INIT(work, proven_u8, 256).value };
            hput(&h, "LOWPRE1", 7);
            ir_encode_def(ir, &ir->defs[members[m]], &h, ENC_PRELIM, s.scc_of, g, canon_idx);
            low_blake3_256(h.bytes.data, h.bytes.len, prelim[m]);
            proven_array_destroy(&h.bytes);
        }
        for (int a = 0; a < n; a++)   // insertion sort by prelim bytes
            for (int b = a + 1; b < n; b++)
                if (memcmp(prelim[b], prelim[a], 32) < 0) {
                    proven_u8 t[32]; memcpy(t, prelim[a], 32); memcpy(prelim[a], prelim[b], 32); memcpy(prelim[b], t, 32);
                    int ti = members[a]; members[a] = members[b]; members[b] = ti;
                }
        for (int m = 0; m < n; m++) canon_idx[members[m]] = m;
        // group hash over canonical encodings, then bind (group, index) per member
        hbuf_t gh = { .bytes = PROVEN_ARRAY_INIT(work, proven_u8, 512).value };
        hput(&gh, "LOWSCC1", 7);
        hput_u32(&gh, (proven_u32)n);
        for (int m = 0; m < n; m++)
            ir_encode_def(ir, &ir->defs[members[m]], &gh, ENC_FINAL, s.scc_of, g, canon_idx);
        proven_u8 group[32];
        low_blake3_256(gh.bytes.data, gh.bytes.len, group);
        proven_array_destroy(&gh.bytes);
        for (int m = 0; m < n; m++) {
            hbuf_t mh = { .bytes = PROVEN_ARRAY_INIT(work, proven_u8, 64).value };
            hput(&mh, "LOWDEF2", 7);
            hput(&mh, group, 32);
            hput_u32(&mh, (proven_u32)m);
            low_blake3_256(mh.bytes.data, mh.bytes.len, ir->defs[members[m]].def_hash);
            proven_array_destroy(&mh.bytes);
        }
    }
}

const char *low_irw_name(low_irw_t w) {
    switch (w) {
        case IRW_CONST: return "push.const"; case IRW_LOAD: return "load.local";
        case IRW_STORE: return "store.local"; case IRW_DROP: return "drop";
        case IRW_ADD: return "add.i64"; case IRW_SUB: return "sub.i64";
        case IRW_MUL: return "mul.i64"; case IRW_DIV: return "div.i64";
        case IRW_MOD: return "mod.i64"; case IRW_NEG: return "neg.i64";
        case IRW_AND: return "and"; case IRW_OR: return "or"; case IRW_NOT: return "not";
        case IRW_EQ: return "eq.i64"; case IRW_NE: return "ne.i64";
        case IRW_LT: return "lt.i64"; case IRW_LE: return "le.i64";
        case IRW_GT: return "gt.i64"; case IRW_GE: return "ge.i64";
        case IRW_BR: return "br"; case IRW_BRZ: return "brz";
        case IRW_SWITCH: return "switch";
        case IRW_CALL: return "call"; case IRW_RET: return "ret";
        case IRW_LEN: return "len"; case IRW_INDEX: return "index";
        case IRW_ISTORE: return "index.store"; case IRW_FSTORE: return "field.store";
        case IRW_SUBSLICE: return "subslice"; case IRW_SWAP: return "swap";
        case IRW_TTYRAW: return "tty_raw"; case IRW_TTYREAD: return "tty_read"; case IRW_TTYSIZE: return "tty_size";
        case IRW_TIMENOW: return "time.now"; case IRW_TIMESLEEP: return "time.sleep";
        case IRW_TIMELOCAL: return "time.local";
        case IRW_HASH64: return "hash.bytes"; case IRW_CRC32: return "hash.crc32";
        case IRW_SAMESL: return "slice.same";
        case IRW_RANDBYTES: return "random.bytes"; case IRW_RNGNEXT: return "random.next";
        case IRW_SHA256: return "hash.sha256";
        case IRW_SHA512: return "hash.sha512";
        case IRW_SHA384: return "hash.sha384";
        case IRW_AESCTR: return "crypto.aes_ctr";
        case IRW_GHASH:  return "crypto.ghash";
        case IRW_AESROUND: return "crypto.aes_round"; case IRW_AESLAST: return "crypto.aes_round_last";
        case IRW_CHACHA20: return "crypto.chacha20";
        case IRW_POLY1305: return "crypto.poly1305";
        case IRW_AESGCM:   return "crypto.aes_gcm";
        case IRW_CHAPOLY:  return "crypto.chacha_poly";
        case IRW_WRAP_OK: return "wrap.ok"; case IRW_WRAP_SOME: return "wrap.some"; case IRW_WRAP_NONE: return "wrap.none"; case IRW_WRAP_ERR: return "wrap.err";
        case IRW_LBUF: return "frame.bytes"; case IRW_LBUFC: return "frame.bytes.from"; case IRW_BFILL: return "bytes.fill"; case IRW_TRY: return "try"; case IRW_MAKE: return "make"; case IRW_SCOPY: return "slice.copy";
        case IRW_SNEW: return "stack.new"; case IRW_SPUSH: return "stack.push";
        case IRW_SPOP_INTO: return "stack.pop"; case IRW_BNEW: return "bitset.new";
        case IRW_CONTAINS: return "contains"; case IRW_COUNT: return "count";
        case IRW_BREMOVE: return "set.remove"; case IRW_BUNION: return "set.union";
        case IRW_BINTER: return "set.intersect"; case IRW_BDIFF: return "set.difference";
        case IRW_BCOMPL: return "set.complement"; case IRW_BEMPTY: return "set.is_empty";
        case IRW_BSUBSET: return "set.is_subset";
        case IRW_REF: return "ref.local"; case IRW_MREF: return "mref.local";
        case IRW_DEREF: return "deref"; case IRW_FIELD: return "field";
        case IRW_ARGC: return "args.count"; case IRW_ARGV: return "args.at";
        case IRW_ENVGET: return "env.get"; case IRW_WRITE: return "io.write";
        case IRW_ALLOCB: return "alloc.bytes"; case IRW_FOPEN: return "file.open"; case IRW_FREAD: return "file.read"; case IRW_FSEEK: return "file.seek";
        case IRW_DOPEN: return "dir.open"; case IRW_DREAD: return "dir.read"; case IRW_DCLOSE: return "dir.close";
        case IRW_FTYPE: return "file.type"; case IRW_LTYPE: return "file.link_type";
        case IRW_DMAKE: return "dir.make"; case IRW_PREMOVE: return "path.remove"; case IRW_PRENAME: return "path.rename";
        case IRW_FWRITE: return "file.write"; case IRW_FCLOSE: return "file.close";
        case IRW_NPAIR: return "net.pair"; case IRW_NSEND: return "net.send"; case IRW_NRECV: return "net.recv"; case IRW_NCLOSE: return "net.close";
        case IRW_NLISTEN: return "net.listen"; case IRW_NPORT: return "net.port"; case IRW_NCONNECT: return "net.connect"; case IRW_NACCEPT: return "net.accept";
        case IRW_NRESOLVE: return "net.resolve";
        case IRW_PSPAWN: return "proc.spawn"; case IRW_PREAD: return "proc.read"; case IRW_PPOLL: return "proc.poll"; case IRW_PWAIT: return "proc.wait"; case IRW_PKILL: return "proc.kill";
        case IRW_RMARK: return "region.mark"; case IRW_RRESET: return "region.reset"; case IRW_RDIN: return "io.read"; case IRW_RNEW: return "io.reactor"; case IRW_RREAD: return "io.rread"; case IRW_RWRITE: return "io.rwrite";
        case IRW_VIEW: return "view"; case IRW_TRYVIEW: return "try.view";
        case IRW_HASVAL: return "has.value";
        case IRW_ISSOME: return "is.some"; case IRW_SOMEVAL: return "some.value";
        case IRW_ISOK: return "is.ok"; case IRW_ISERR: return "is.err";
        case IRW_OKVAL: return "ok.value"; case IRW_ERRVAL: return "err.value";
        case IRW_ENCODE: return "encode";
        case IRW_VARRAY: return "view.array"; case IRW_STR: return "push.str";
        case IRW_BITCAST: return "bit_cast"; case IRW_PANIC: return "panic";
        case IRW_ASM: return "asm";
        case IRW_EXTERN: return "extern.call";
        case IRW_CSTR2STR: return "cstr.scan";
        case IRW_STR2CSTR: return "cstr.of";
        case IRW_FNREF:  return "fn.ref";
        case IRW_ASEND:  return "async.send";
        case IRW_TASEND: return "try.async.send";
        case IRW_DRAIN:  return "drain";
        case IRW_SCHED:  return "schedule";
        case IRW_TSPAWN: return "task.spawn";
        case IRW_YIELD:  return "yield";
        case IRW_CHNEW:  return "channel.new";
        case IRW_CHSEND: return "channel.send";
        case IRW_CHRECV: return "channel.recv";
        case IRW_AWAIT:  return "await";
        case IRW_CANCELSCOPE: return "cancel.scope";
        case IRW_ELEMCK: return "elem.check";
        case IRW_BAND: return "bit.and"; case IRW_BOR: return "bit.or";
        case IRW_BXOR: return "bit.xor"; case IRW_BNOT: return "bit.not";
        case IRW_SHL: return "shl"; case IRW_SHR: return "shr";
        case IRW_WSHL: return "wrap.shl"; case IRW_WSHR: return "wrap.shr";
        case IRW_ROTL: return "rotl"; case IRW_ROTR: return "rotr";
        case IRW_CLMULLO: return "clmul.lo"; case IRW_CLMULHI: return "clmul.hi"; case IRW_MULHI: return "mul.hi"; case IRW_MK128: return "w128.make";
        case IRW_XCHK: return "excl.check";
        case IRW_POPCNT: return "count.ones"; case IRW_CLZ: return "leading.zeros";
        case IRW_CTZ: return "trailing.zeros"; case IRW_BSWAP: return "byte.swap";
        case IRW_ALOAD: return "atomic.load"; case IRW_ASTORE: return "atomic.store";
        case IRW_AADD: return "atomic.add"; case IRW_ASUB: return "atomic.sub";
        case IRW_AAND: return "atomic.and"; case IRW_AOR: return "atomic.or";
        case IRW_AXOR: return "atomic.xor"; case IRW_ASWAP: return "atomic.swap";
        case IRW_ACAS: return "atomic.cas"; case IRW_AFENCE: return "atomic.fence"; case IRW_SFENCE: return "atomic.signal_fence";
        case IRW_PREFETCH: return "prefetch";
        case IRW_MMIOBLK: return "mmio.block"; case IRW_RESBLK: return "reserve.block";
        case IRW_ELSE_NONE: return "else.none"; case IRW_ELSE_ERR: return "else.err";
        case IRW_FCONST: return "push.f64"; case IRW_CAST: return "cast";
        case IRW_UNM: return "num.un"; case IRW_BINM: return "num.bin";
        case IRW_ASSERT: return "assert";
        case IRW_SPLAT: return "splat"; case IRW_VLOAD: return "vec.load"; case IRW_VSTORE: return "vector.store";
        case IRW_VLOADM: return "vec.load_masked"; case IRW_VSTOREM: return "vector.store_masked";
        case IRW_VAVG: return "vec.avg";
        case IRW_VLOOKUP: return "vec.lookup";
        case IRW_VALOR: return "value_or"; case IRW_SPOP: return "stack.pop";
        case IRW_VREVERSE: return "vec.reverse"; case IRW_VROTATE: return "vec.rotate"; case IRW_VSHUFFLE: return "vec.shuffle";
        case IRW_SELECT: return "select";
        case IRW_RADD: return "reduce.add"; case IRW_RMUL: return "reduce.mul";
        case IRW_RMIN: return "reduce.min"; case IRW_RMAX: return "reduce.max";
        case IRW_MANY: return "mask.any"; case IRW_MALL: return "mask.all";
    }
    return "?";
}

