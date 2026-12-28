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

int low_ir_emit_key(const low_ir_t *ir, low_out_t *out) {
    key_buf_t k = { 0 };
    kz(&k, ir->ndefs);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        low_ir_def_t d; memcpy(&d, &ir->defs[i], sizeof d);
        kv(&k, &d.name); kv(&k, &d.out_cname); kv(&k, &d.out_tyname); kv(&k, &d.link_name); kv(&k, &d.link_lib); kv(&k, &d.owner_mod);
        for (proven_size_t q = 0; q < d.ncode; q++) {
            low_ir_ins_t in = d.code[q];
            kz(&k, (proven_u64)in.w); kz(&k, (proven_u64)in.a); kz(&k, in.line); kz(&k, ((proven_u64)in.fileid << 16) | ((proven_u64)in.st << 8) | in.gct);
        }
        d.code = NULL;
        kz(&k, d.canon_of ? (proven_u64)((const low_ir_def_t *)d.canon_of - ir->defs) + 1 : 0); d.canon_of = NULL;
        d.xpairs = NULL; d.xsites = NULL; d.rng = NULL;   // 겹침 검사의 계획 · 증명한 범위 — VM 이 읽지 않는다(C 와 G-IR 의 글에 드러난다)
        kb(&k, &d, sizeof d);
    }
    kz(&k, ir->nmakes);
    for (proven_size_t i = 0; i < ir->nmakes; i++) {
        low_ir_make_t m = ir->makes[i];
        kv(&k, &m.type_name); kz(&k, m.nfields);
        for (proven_size_t q = 0; q < m.nfields; q++) { proven_u8str_view_t v = m.fields[q]; kv(&k, &v); }
    }
    kz(&k, ir->nerrs);   for (proven_size_t i = 0; i < ir->nerrs; i++)   { proven_u8str_view_t v = ir->errs[i];   kv(&k, &v); }
    kz(&k, ir->nfields); for (proven_size_t i = 0; i < ir->nfields; i++) { proven_u8str_view_t v = ir->fields[i]; kv(&k, &v); }
    kz(&k, ir->nstrs);
    for (proven_size_t i = 0; i < ir->nstrs; i++) {
        proven_u8str_view_t v = ir->strs[i]; kv(&k, &v);
        kz(&k, ((proven_u64)(ir->strew ? ir->strew[i] : 0) << 8) | (ir->strrel ? ir->strrel[i] : 0));
    }
    kz(&k, ir->nsrel); if (ir->nsrel) kb(&k, ir->srel, ir->nsrel * sizeof *ir->srel);
    kz(&k, ir->nstructs);
    for (proven_size_t i = 0; i < ir->nstructs; i++) {
        low_ir_struct_t s; memcpy(&s, &ir->structs[i], sizeof s);
        kv(&k, &s.name);
        for (proven_size_t q = 0; q < s.nf; q++) {
            low_ir_sfield_t f; memcpy(&f, &s.f[q], sizeof f);
            kv(&k, &f.name); kv(&k, &f.tyname); kv(&k, &f.cname); kv(&k, &f.ename);
            kb(&k, &f, sizeof f);
        }
        s.f = NULL; s.capf = 0;
        kb(&k, &s, sizeof s);
    }
    kz(&k, ir->nrowsh); kb(&k, ir->rowsh_rb, sizeof ir->rowsh_rb); kb(&k, ir->rowsh_sub, sizeof ir->rowsh_sub);
    kz(&k, ir->nenum_tab);
    if (ir->nenum_tab) { kb(&k, ir->enum_tab_num, ir->nenum_tab * sizeof *ir->enum_tab_num); kb(&k, ir->enum_tab_vi, ir->nenum_tab * sizeof *ir->enum_tab_vi); }
    kz(&k, ir->nasms);
    for (proven_size_t i = 0; i < ir->nasms; i++) { proven_u8str_view_t v = ir->asms[i].tmpl; kv(&k, &v); v = ir->asms[i].target; kv(&k, &v); }
    kz(&k, ir->nfiles); for (proven_size_t i = 0; i < ir->nfiles; i++) { proven_u8str_view_t v = proven_u8str_view_from_cstr(ir->files[i] ? ir->files[i] : ""); kv(&k, &v); }
    kz(&k, ir->nbulks); kb(&k, ir->bulks, ir->nbulks * sizeof *ir->bulks);
    kz(&k, ir->ok);
    proven_u8 h[32]; low_blake3_256(k.p, k.n, h);
    static const char hx[] = "0123456789abcdef"; char t[66];
    for (int i = 0; i < 32; i++) { t[2 * i] = hx[h[i] >> 4]; t[2 * i + 1] = hx[h[i] & 15]; }
    t[64] = '\n'; t[65] = 0;
    low_puts(out, t);
    low_free(k.p);
    return 0;
}
