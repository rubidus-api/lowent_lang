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
// 계약 절의 나무 하나를 싣는다. 원자만 늘어선 절의 바이트는 전과 같고, 묶음 · 폼은 괄호를 쳐서 속까지 싣는다.
static void hput_tree(hbuf_t *h, const low_cst_t *n) {
    if (n->kind == LOW_CST_ATOM) { hput_view(h, low_tok_body(&n->tok)); return; }
    hput(h, "(", 1);
    for (proven_size_t k = 0; k < n->nkids; k++) hput_tree(h, n->kids[k]);
    hput(h, ")", 1);
}
// `satisfies N` 으로 들인 `contract N` 의 절들도 이 op 의 계약이다.
static void hput_named(hbuf_t *h, const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t q = 0; pr && q < pr->nforms; q++) {
        const low_cst_t *ct = pr->forms[q];
        if (ct->kind != LOW_CST_FORM || ct->nkids < 3 || !is_atom(ct->kids[0]) || !veq(ct->kids[0]->tok.lex, "contract") ||
            !is_atom(ct->kids[1]) || !proven_u8str_view_eq(ct->kids[1]->tok.lex, name)) continue;
        const low_cst_t *blk = ct->kids[ct->nkids - 1];
        if (blk->kind != LOW_CST_BLOCK) continue;
        hput(h, "N", 1);
        hput_tree(h, blk);
    }
}
 void ir_iface_hash(proven_allocator_t work, const low_parse_result_t *pr, const low_cst_t *f, low_ir_def_t *d) {
    hbuf_t h = { .bytes = PROVEN_ARRAY_INIT(work, proven_u8, 64).value };
    hput(&h, "LOWIFACE1", 9);
    proven_u8 kind = d->is_calc ? 1 : 2;
    hput(&h, &kind, 1);
    for (proven_size_t i = 2; i < f->nkids; i++) {
        if (!is_atom(f->kids[i])) continue;
        proven_u8str_view_t w = f->kids[i]->tok.lex;
        if (f->kids[i]->tok.kw == LOW_KW_SATISFIES) {
            for (proven_size_t r = i + 1; r < f->nkids && is_atom(f->kids[r]) && f->kids[r]->tok.kw == LOW_KW_NONE; r++)
                hput_named(&h, pr, f->kids[r]->tok.lex);
            continue;
        }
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
                if (f->kids[j]->kind == LOW_CST_BLOCK) break;
                if (is_atom(f->kids[j]) && is_clause_word(f->kids[j]->tok.lex)) break;
                hput_tree(&h, f->kids[j]);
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

/* Single-source-of-truth IR opcode table instantiated from `low_ir_ops.def`. */
const low_ir_opinfo_t LOW_IR_OPINFO[IRW_OP_COUNT] = {
#define IRW_OP(id, name, pops, pushes, trap, backends, flags) \
    [id] = { (name), (signed char)(pops), (signed char)(pushes), (trap), (backends), (flags) },
#include "low_ir_ops.def"
#undef IRW_OP
};
_Static_assert(sizeof(LOW_IR_OPINFO) / sizeof(LOW_IR_OPINFO[0]) == IRW_OP_COUNT,
               "LOW_IR_OPINFO must have one entry per low_irw_t opcode");

 int ir_word_arity(const low_ir_t *ir, low_irw_t w, proven_i64 a) {
    const low_ir_opinfo_t *info = low_ir_opinfo(w);
    if (!info || (info->flags & IR_OF_NO_ARITY)) return -1;
    if (info->pops == IR_POP_CALL)   return (int)ir->defs[IR_CALL_IDX(a)].nparams;
    if (info->pops == IR_POP_DEF16)  return (int)ir->defs[a & 0xffff].nparams;
    if (info->pops == IR_POP_MAKE)   return (int)ir->makes[a].nfields;
    if (info->pops == IR_POP_EXTERN) return -1;
    return (int)info->pops;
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
    LOW_TABLE(proven_i64, targets, d->ncode); proven_size_t ntargets = 0;   // 전엔 64 — 넘으면 표지 대신 날 자리가 섞였다
    for (proven_size_t i = 0; i < d->ncode; i++)
        if ((d->code[i].w == IRW_BR || d->code[i].w == IRW_BRZ)) {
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
        proven_u8 prelim_buf[64][32];
        proven_u8 (*prelim)[32] = (n > 64) ? (proven_u8 (*)[32])low_alloc((size_t)n * 32) : prelim_buf;
        if (!prelim) return;
        for (int m = 0; m < n; m++) {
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
        if (prelim != prelim_buf) low_free(prelim);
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
    const low_ir_opinfo_t *info = low_ir_opinfo(w);
    return (info && info->name) ? info->name : "?";
}
