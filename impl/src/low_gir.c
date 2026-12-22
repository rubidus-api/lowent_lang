/* low_gir.c — 스택 IR 을 G-IR 글(`.gir`)로 낸다. 첫 관통의 좁은 판이다.
 *
 * 받는 것: 매개변수와 결과가 모두 `u64`·`i64` 이고 몸이 **분기 없는** `+ - *` 와 지역 담기뿐인 op.
 * 그 밖은 내지 않고 `; skipped <이름>: <까닭>` 한 줄을 적는다 — 조용히 빠뜨리지 않는다.
 * 분기 · 루프 · 부름은 CFG 를 세우고 구조로 되살리는 일(B3-1 · B3-3)이 선 뒤에 넓힌다. */
#include "low_mem.h"
#include "low_fmt.h"
#include "low_ir.h"

#define GIR_STACK 64
#define GIR_LOCALS 64

/* 타입이 **낱말 하나** `u64`·`i64` 인가 — `slice u64` · `u64 range …` 는 아니다. */
static bool gir_w64(const low_cst_t *f, proven_size_t s, proven_size_t e) {
    if (e != s + 1 || s >= f->nkids || f->kids[s]->kind != LOW_CST_ATOM) return false;
    proven_u8str_view_t w = f->kids[s]->tok.lex;
    return w.size == 3 && (!memcmp(w.ptr, "u64", 3) || !memcmp(w.ptr, "i64", 3));
}

static const low_cst_t *gir_form(const low_parse_result_t *pr, proven_u8str_view_t name) {
    for (proven_size_t i = 0; pr && pr->forms && i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f && f->kind == LOW_CST_FORM && f->nkids > 1 && f->kids[1]->kind == LOW_CST_ATOM &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, name)) return f;
    }
    return NULL;
}

/* 한 op 을 걷는다. out 이 NULL 이면 받을 수 있는지만 본다. 못 받으면 까닭. */
static const char *gir_walk(const low_ir_def_t *d, low_out_t *out) {
    proven_u32 st[GIR_STACK], loc[GIR_LOCALS];
    bool set[GIR_LOCALS] = { 0 };
    proven_size_t sp = 0;
    proven_u32 next = (proven_u32)d->nparams;          /* %0.. 는 매개변수 */
    proven_u32 state = next++;                         /* $n — 트랩의 차례를 잇는 상태 값 */
    if (d->nparams > GIR_LOCALS) return "too many parameters";
    for (proven_size_t i = 0; i < d->nparams; i++) { loc[i] = (proven_u32)i; set[i] = true; }
    if (out) {
        low_puts(out, "\nfunc @");
        low_write(out, d->name.ptr, d->name.size);
        low_putc(out, '(');
        for (proven_size_t i = 0; i < d->nparams; i++) low_fpf(out, "%{}: i64, ", PROVEN_ARG((size_t)i));
        low_fpf(out, "${}) -> (i64, st) {{\n", PROVEN_ARG((unsigned)state));
    }
    for (proven_size_t pc = 0; pc < d->ncode; pc++) {
        const low_ir_ins_t *in = &d->code[pc];
        switch (in->w) {
        case IRW_LOAD: {
            proven_size_t l = (proven_size_t)in->a;
            if (l >= GIR_LOCALS || !set[l] || sp >= GIR_STACK) return "a local the walk cannot follow";
            st[sp++] = loc[l];
            break;
        }
        case IRW_STORE: {
            proven_size_t l = (proven_size_t)in->a;
            if (l >= GIR_LOCALS || !sp) return "a local the walk cannot follow";
            loc[l] = st[--sp]; set[l] = true;
            break;
        }
        case IRW_CONST:
            if (sp >= GIR_STACK) return "stack too deep";
            if (out) low_fpf(out, "  %{}: i64 = const {}\n", PROVEN_ARG((unsigned)next), PROVEN_ARG((long long)in->a));
            st[sp++] = next++;
            break;
        case IRW_ADD: case IRW_SUB: case IRW_MUL: {
            if (sp < 2) return "stack underflow";
            if (!(in->a & IR_TY_KNOWN) || (in->a & (IR_TY_FLT | IR_POL_SAT)) || (in->a & 0xff) != 64)
                return "arithmetic that is not a plain 64-bit integer op";
            const char *m = in->w == IRW_ADD ? "add" : in->w == IRW_SUB ? "sub" : "mul";
            const char *sg = (in->a & IR_TY_SIGNED) ? "s" : "u";
            proven_u32 b = st[--sp], a = st[--sp];
            if (in->a & (IR_POL_WRAP | IR_POL_PROVEN)) {      /* 검사 없는 자리 */
                if (out) low_fpf(out, "  %{}: i64 = {} %{}, %{}\n", PROVEN_ARG((unsigned)next), proven_arg_cstr(m),
                                 PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
                st[sp++] = next++;
            } else {
                proven_u32 r = next++, ov = next++, ns = next++;
                if (out) {
                    low_fpf(out, "  %{}: i64, %{}: i1 = {}o.{} %{}, %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ov),
                            proven_arg_cstr(m), proven_arg_cstr(sg), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
                    low_fpf(out, "  ${} = trapif %{}, ${} code=1\n", PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)ov),
                            PROVEN_ARG((unsigned)state));
                }
                state = ns;
                st[sp++] = r;
            }
            break;
        }
        case IRW_RET:
            if (sp != 1) return "return without exactly one value";
            if (out) low_fpf(out, "  return %{}, ${}\n}}\n", PROVEN_ARG((unsigned)st[0]), PROVEN_ARG((unsigned)state));
            return NULL;                                /* 분기가 없으므로 뒤는 닿지 않는다 */
        default:
            return "a word outside the first pierce (branch, call, contract, memory, …)";
        }
    }
    return "no return";
}

int low_gir_emit(const low_parse_result_t *pr, const low_ir_t *ir, low_out_t *out) {
    int emitted = 0;
    low_puts(out, "gir 1 ptrbits=64\ntrap 1 \"integer overflow at the declared width\" exit=70\n");
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const low_ir_def_t *d = &ir->defs[i];
        const char *why = NULL;
        const low_cst_t *f = gir_form(pr, d->name);
        if (d->bulk_id >= 0 || !d->lowered || !d->code || !f) why = "not lowered to the stack IR";
        else {
            low_op_header_t h = low_op_header(f);
            if (h.np != d->nparams || h.too_many) why = "parameters the header does not spell";
            for (proven_size_t q = 0; !why && q < h.np; q++)
                if (!gir_w64(f, h.p[q].ts, h.p[q].te)) why = "a parameter that is not u64 or i64";
            if (!why && !gir_w64(f, h.out_s, h.out_e)) why = "a result that is not u64 or i64";
            if (!why) why = gir_walk(d, NULL);
        }
        if (why) {
            low_puts(out, "\n; skipped ");
            low_write(out, d->name.ptr, d->name.size);
            low_fpf(out, ": {}\n", proven_arg_cstr(why));
        } else {
            (void)gir_walk(d, out);
            emitted++;
        }
    }
    return emitted;
}
