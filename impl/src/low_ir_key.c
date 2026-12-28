/* low_ir_key.c — VM 이 보는 IR 전체의 지문 (`--emit-ir-key` · RFC-0194 §4 A · 2026-12-28).
 *
 *   쓰는 곳: 시험 도구가 «IR 도 VM 도 그대로면 VM 의 답도 그대로다» 로 지난 답을 다시 쓴다(`ops/scripts/run_cache.py`).
 *   정의 해시(low_ir_hash.c)와 다르다: 그것은 이름 · 줄 · 증명 표시를 일부러 뺀 «같은 뜻» 의 지문이고, 이것은 하나도 빼지 않는다 —
 *   증명 표시 하나만 달라도 VM 의 답(E-VM-ANALYSIS)이 달라질 수 있다.
 *
 *   ★ 짜임: 표의 칸을 통째로 베끼고 **포인터만 비운 뒤** 바이트째 담는다. 포인터가 가리키는 것은 따로 담는다. 그래서 틀리는 방향이 하나다:
 *     새 칸이 늘면 저절로 담기고, 새 포인터를 여기서 잊으면 지문이 실행마다 달라져(주소) 지난 답을 못 쓸 뿐이다 — 틀린 답을 다시 쓰지 않는다.
 */
#include "low_ir_priv.h"
#include "low_blake3.h"
#include "low_mem.h"
#include <string.h>

typedef struct { proven_byte_t *p; proven_size_t n, cap; } key_buf_t;
static void kb(key_buf_t *k, const void *p, proven_size_t n) {
    LOW_FIT(k->p, k->cap, k->n + n + 8);
    if (n) memcpy(k->p + k->n, p, n);
    k->n += n;
}
static void kz(key_buf_t *k, proven_u64 v) { kb(k, &v, sizeof v); }
static void kv(key_buf_t *k, proven_u8str_view_t *v) { kz(k, v->size); kb(k, v->ptr, v->size); *v = (proven_u8str_view_t){ 0 }; }   // 담고 비운다

// op 의 몸 밖에 있는 표들. 글자 상수는 따로다(strs).
static void ktabs(key_buf_t *kp, const low_ir_t *ir) {
    kz(kp, ir->nmakes);
    for (proven_size_t i = 0; i < ir->nmakes; i++) {
        low_ir_make_t m = ir->makes[i];
        kv(kp, &m.type_name); kz(kp, m.nfields);
        for (proven_size_t q = 0; q < m.nfields; q++) { proven_u8str_view_t v = m.fields[q]; kv(kp, &v); }
    }
    kz(kp, ir->nerrs);   for (proven_size_t i = 0; i < ir->nerrs; i++)   { proven_u8str_view_t v = ir->errs[i];   kv(kp, &v); }
    kz(kp, ir->nfields); for (proven_size_t i = 0; i < ir->nfields; i++) { proven_u8str_view_t v = ir->fields[i]; kv(kp, &v); }
    kz(kp, ir->nstructs);
    for (proven_size_t i = 0; i < ir->nstructs; i++) {
        low_ir_struct_t s; memcpy(&s, &ir->structs[i], sizeof s);
        kv(kp, &s.name);
        for (proven_size_t q = 0; q < s.nf; q++) {
            low_ir_sfield_t f; memcpy(&f, &s.f[q], sizeof f);
            kv(kp, &f.name); kv(kp, &f.tyname); kv(kp, &f.cname); kv(kp, &f.ename);
            kb(kp, &f, sizeof f);
        }
        s.f = NULL; s.capf = 0;
        kb(kp, &s, sizeof s);
    }
    kz(kp, ir->nrowsh); kb(kp, ir->rowsh_rb, sizeof ir->rowsh_rb); kb(kp, ir->rowsh_sub, sizeof ir->rowsh_sub);
    kz(kp, ir->nenum_tab);
    if (ir->nenum_tab) { kb(kp, ir->enum_tab_num, ir->nenum_tab * sizeof *ir->enum_tab_num); kb(kp, ir->enum_tab_vi, ir->nenum_tab * sizeof *ir->enum_tab_vi); }
    kz(kp, ir->nasms);
    for (proven_size_t i = 0; i < ir->nasms; i++) { proven_u8str_view_t v = ir->asms[i].tmpl; kv(kp, &v); v = ir->asms[i].target; kv(kp, &v); }
    kz(kp, ir->nbulks); kb(kp, ir->bulks, ir->nbulks * sizeof *ir->bulks);
}
static void kstrs(key_buf_t *kp, const low_ir_t *ir) {
    kz(kp, ir->nstrs);
    for (proven_size_t i = 0; i < ir->nstrs; i++) {
        proven_u8str_view_t v = ir->strs[i]; kv(kp, &v);
        kz(kp, ((proven_u64)(ir->strew ? ir->strew[i] : 0) << 8) | (ir->strrel ? ir->strrel[i] : 0));
    }
    kz(kp, ir->nsrel); if (ir->nsrel) kb(kp, ir->srel, ir->nsrel * sizeof *ir->srel);
}

// def 하나의 표 칸(코드는 부르는 쪽이 담는다). 포인터가 가리키는 이름은 담고 비운다.
static void kdef(key_buf_t *kp, low_ir_def_t *d) {
    kv(kp, &d->name); kv(kp, &d->out_cname); kv(kp, &d->out_tyname); kv(kp, &d->link_name); kv(kp, &d->link_lib); kv(kp, &d->owner_mod);
    d->code = NULL;
    d->xpairs = NULL; d->xsites = NULL; d->rng = NULL;   // 겹침 검사의 계획 · 증명한 범위 — VM 이 읽지 않는다(C 와 G-IR 의 글에 드러난다)
}

int low_ir_emit_key(const low_ir_t *ir, low_out_t *out) {
    key_buf_t k = { 0 };
    kz(&k, ir->ndefs);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        low_ir_def_t d; memcpy(&d, &ir->defs[i], sizeof d);
        for (proven_size_t q = 0; q < d.ncode; q++) {
            low_ir_ins_t in = d.code[q];
            kz(&k, (proven_u64)in.w); kz(&k, (proven_u64)in.a); kz(&k, in.line); kz(&k, ((proven_u64)in.fileid << 16) | ((proven_u64)in.st << 8) | in.gct);
        }
        kz(&k, d.canon_of ? (proven_u64)((const low_ir_def_t *)d.canon_of - ir->defs) + 1 : 0); d.canon_of = NULL;
        kdef(&k, &d);
        kb(&k, &d, sizeof d);
    }
    ktabs(&k, ir); kstrs(&k, ir);
    kz(&k, ir->nfiles); for (proven_size_t i = 0; i < ir->nfiles; i++) { proven_u8str_view_t v = proven_u8str_view_from_cstr(ir->files[i] ? ir->files[i] : ""); kv(&k, &v); }
    kz(&k, ir->ok);
    proven_u8 h[32]; low_blake3_256(k.p, k.n, h);
    static const char hx[] = "0123456789abcdef"; char t[66];
    for (int i = 0; i < 32; i++) { t[2 * i] = hx[h[i] >> 4]; t[2 * i + 1] = hx[h[i] & 15]; }
    t[64] = '\n'; t[65] = 0;
    low_puts(out, t);
    low_free(k.p);
    return 0;
}

/* 시험 하나의 지문 (RFC-0194 §4 C · `lowentc test`). 답은 «간직해도 되는 시험인가» 다.
 *   담는 것: 부르는 쪽이 준 씨앗(컴파일러 · 명령줄) + 그 시험이 부름으로 닿는 모든 op 의 코드와 표 칸 + 표 전부.
 *   줄 번호 · 파일 번호 · op 의 자리 번호는 뺀다 — 앞에 글을 더해도 답은 그대로다. 부름은 «닿은 차례» 로 적는다.
 *   ★ 틀리는 방향은 하나여야 한다. 그래서 op 을 부름 말고 다른 길로 부르는 낱말(작업 · 통로 · 함수 주소 · 바깥 함수)이나
 *     세상에 닿는 효과가 하나라도 있으면 거절한다 — 그런 시험은 늘 돌린다. 모르는 낱말의 번호는 날것으로 담고 표도 통째로 담는다. */
bool low_ir_test_key(const low_ir_t *ir, proven_size_t ti, const proven_u8 seed[32], proven_u8 out[32]) {
    const unsigned world = IR_EFF_IO | IR_EFF_UNSAFE | IR_EFF_DEVICE | IR_EFF_ATOMIC | IR_EFF_WAIT | IR_EFF_CONCURRENT;
    proven_u32 *ord = (proven_u32 *)low_alloc((ir->ndefs + 1) * sizeof *ord), *list = (proven_u32 *)low_alloc((ir->ndefs + 1) * sizeof *list);
    key_buf_t k = { 0 };
    proven_size_t n = 0; bool ok = ord && list && ir->ok && !ir->defs[ti].sched_explore, all_strs = false;
    if (ord) memset(ord, 0, (ir->ndefs + 1) * sizeof *ord);
    if (ok) { list[n++] = (proven_u32)ti; ord[ti] = (proven_u32)n; kb(&k, "LOWTEST1", 8); kb(&k, seed, 32); }
    for (proven_size_t x = 0; ok && x < n; x++) {
        low_ir_def_t d; memcpy(&d, &ir->defs[list[x]], sizeof d);
        if (!d.lowered || d.is_extern || (d.effects & world)) { ok = false; break; }
        for (proven_size_t q = 0; q < d.ncode; q++) {
            const low_ir_ins_t in = d.code[q]; const low_ir_opinfo_t *oi = low_ir_opinfo(in.w);
            if (!oi || oi->pops == IR_POP_DEF16 || oi->pops == IR_POP_EXTERN || (oi->flags & IR_OF_WORLD) || !(oi->backends & IR_BE_VM) ||
                in.w == IRW_FNREF || in.w == IRW_DRAIN || in.w == IRW_SCHED || in.w == IRW_MMIOBLK || in.w == IRW_RESBLK) { ok = false; break; }
            kz(&k, (proven_u64)in.w); kz(&k, ((proven_u64)in.st << 8) | in.gct);
            if (in.w == IRW_CALL) {
                const proven_size_t c = IR_CALL_IDX(in.a);
                if (c >= ir->ndefs) { ok = false; break; }
                if (!ord[c]) { list[n++] = (proven_u32)c; ord[c] = (proven_u32)n; }
                kz(&k, ord[c]); kz(&k, (proven_u64)in.a - (proven_u64)c);
            } else if (in.w == IRW_STR) {
                proven_u8str_view_t v = ir->strs[in.a]; kv(&k, &v); kz(&k, ir->strew ? ir->strew[in.a] : 0);
                all_strs = all_strs || (ir->strrel && ir->strrel[in.a]);
            } else {
                kz(&k, (proven_u64)in.a);
                all_strs = all_strs || in.w == IRW_LBUFC || in.w == IRW_BFILL;
            }
        }
        if (!ok) break;
        kdef(&k, &d); d.canon_of = NULL; memset(d.def_hash, 0, sizeof d.def_hash);
        kb(&k, &d, sizeof d);
    }
    if (ok) { ktabs(&k, ir); kz(&k, all_strs); if (all_strs) kstrs(&k, ir); low_blake3_256(k.p, k.n, out); }
    low_free(k.p); low_free(ord); low_free(list);
    return ok;
}
