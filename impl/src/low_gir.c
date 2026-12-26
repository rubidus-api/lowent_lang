/* low_gir.c — 스택 IR 을 G-IR 글(`.gir`)로 낸다 (lowend RFC-0002 §6.5 · B3-3 위의 얇은 B3-4).
 *
 * 받는 것: 결과가 `u8`–`u64` · `i8`–`i64` · `usize` · `idiff` · `bool`(또는 그것을 담은 `option` · `result`)이고 매개변수가 그것들이거나 그것들의 **슬라이스**(`slice T` · `mut slice T`)인
 * op 가운데 몸이 **정수 · 견줌 · 참거짓 · 비트 · 분기 · 루프 · switch · 부름 · `len` · 원소 읽기/쓰기 · `subslice`** 낱말로만 된 것.
 * 슬라이스: 값 둘 — **원소 수**(i64)와 **주소**(ptr). 함수의 서명에서는 `(ptr, i64)` 차례다. 원소는 align=1 로 읽고 쓴다(정렬을 전제하지 않는다).
 * 범위 밖 읽기 · 쓰기는 트랩 13, `subslice` 는 14(VM 과 같이 `0 ≤ 시작 ≤ 끝 ≤ 원소 수`). 증명된 색인 검사는 C 뒤끝처럼 뺀다.
 * `slice bool` 매개변수의 원소는 입구에서 0 · 1 을 잰다. 가지를 건너 스택에 슬라이스를 들고 있는 몸은 내지 않는다.
 * `option` · `result`: 값 둘 — 함수의 결과로는 `(태그, 알맹이)` 차례, 태그는 some 1 · none 2 · ok 3 · error 4. 오류의 알맹이는 오류 번호(`; error N 이름` 주석).
 * 잘못 꺼내면 트랩 16 · 17 · 18, `try` 는 오류면 그 자리에서 돌려준다.
 * 나눗셈 · 시프트 · `requires`/`ensures` · `panic` 의 트랩도 낸다(VM 의 판정 그대로). 그 밖은 내지 않고 `; skipped <이름>: <까닭>` 한 줄을 적는다 — 조용히 빠뜨리지 않는다.
 * 정수 폭: 값은 모두 i64 에 «그 타입의 꼴»(부호 없으면 0 확장, 있으면 부호 확장)로 둔다. 좁은 덧 · 뺄 · 곱은 64 비트 넘침이거나 타입
 * 범위 밖이면 트랩, `wrap_*` 은 그 폭으로 자른다. `narrow` · `cast` 는 VM 의 «들어가는가» 와 같은 셈.
 * 범위: VM 처럼 타입 범위(`ptype`)는 프로그램 입구(밖에서 부르는 `<이름>`)에서, 선언한 범위(`prng`)는 입구와 증명되지 않은 부름
 * 자리에서 잰다. `bool` 의 타입 범위는 0 · 1 이다.
 * 부름의 대상도 낼 수 있어야 한다(못 내는 것을 부르면 부르는 쪽도 건너뛴다 — 고정점).
 * 깊이: C 뒤끝과 같은 셈(`low_depth_solve`)이 «세라» 는 op 은 `<이름>$d(깊이, 값들…)` 로 내고 들머리에서 깊이 + 1 > 128 이면 트랩,
 * 밖에서 부르는 `<이름>(값들…)` 은 깊이 0 으로 그것을 부른다(깊이를 세지 않아도 타입 범위가 있으면 `<이름>$r` 과 입구로 나눈다). 같은 이름의 op 이 둘이면 기호 뒤에 `$<번호>` 를 붙인다.
 *
 * 내는 법: `low_struct` 가 되살린 토큰 목록을 걸으며 값에 이름을 붙인다.
 *   · 모든 값은 i64 다(견줌의 i1 은 곧바로 넓힌다).
 *   · 변수 = 지역 · 스택 자리. 영역 밖으로는 **가는 곳에서 살아 있는 것 전부**를 결과로 나른다(B7-1 이 줄인다) + 상태 하나.
 *   · 루프 = `loop (머리에서 살아 있는 것) { block { 몸 } next }` — 되돌아가기는 그 block 을 나가는 것이다. */
#include <string.h>
#include "low_mem.h"
#include "low_fmt.h"
#include "low_ir.h"
#include "low_cfg.h"
#include "low_live.h"
#include "low_struct.h"
#include "low_depth.h"

/* 타입이 **낱말 하나**인 정수 · 참거짓인가 — `slice u64` · `u64 range …` 는 아니다. */
static bool gir_scalar(const low_cst_t *f, proven_size_t s, proven_size_t e) {
    if (e != s + 1 || s >= f->nkids || f->kids[s]->kind != LOW_CST_ATOM) return false;
    proven_u8str_view_t w = f->kids[s]->tok.lex;
    static const char *const ok[] = { "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "usize", "idiff", "bool" };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; i++)
        if (w.size == strlen(ok[i]) && !memcmp(w.ptr, ok[i], w.size)) return true;
    return false;
}

/* 값의 꼴 — 0 = 스칼라, 그 밖 = 슬라이스: 아래 4 비트 = 원소 바이트 수, 16 = 부호 있음. -1 = 아직 모름. */
#define GIR_K(esz, sg) ((int)(esz) | ((sg) ? 16 : 0))
#define GIR_KSZ(k) ((unsigned)(k) & 15u)
/* 구조체 값의 꼴 — 선언된 바이트 배치를 가리키는 **주소 하나**. 0x100 + 구조체 번호. */
#define GIR_ST(si) (0x100 + (int)(si))
#define GIR_OPT 0x40
static bool gir_is_struct(int k) { return k >= 0x100; }
static bool gir_is_slice(int k) { return k > 0 && k < GIR_OPT; }
/* `option` · `result` — 값 둘: 알맹이(i64)와 **태그**(i64). 태그는 VM · C 와 같다: some 1 · none 2 · ok 3 · error 4. */
static bool gir_is_opt(int k) { return k == GIR_OPT; }
/* 조각을 담은 `option`(`alloc_bytes` · `args.get` 의 결과) — 조각과 같은 값 둘(길이 · 주소)이고 **길이 -1 이 none** 이다.
 * 지역에만 선다: op 의 매개변수 · 결과로는 아직 안 나른다. */
#define GIR_OSL(k) (0x80 | (k))
static bool gir_is_osl(int k) { return k >= 0x80 && k < 0x100; }
static bool gir_is_pair(int k) { return gir_is_slice(k) || gir_is_opt(k) || gir_is_osl(k); }

/* 받는 구조체인가: 모든 칸이 크기 있는 값이고 그림자가 아닌 것 */
static bool gir_struct_ok(const low_ir_t *ir, proven_size_t si) { return si < ir->nstructs && ir->structs[si].viewable && !ir->structs[si].is_shadow; }
/* 읽을 수 있는 칸: 1·2·4·8 바이트 정수와 bool, 안에 든 구조체. 그 밖이면 NULL. */
static const low_ir_sfield_t *gir_field(const low_ir_t *ir, proven_size_t si, proven_u8str_view_t name) {
    static const char *const ok[] = { "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "usize", "idiff", "bool" };
    const low_ir_struct_t *g = &ir->structs[si];
    for (proven_size_t i = 0; i < g->nf; i++) {
        const low_ir_sfield_t *f = &g->f[i];
        if (!proven_u8str_view_eq(f->name, name)) continue;
        if (f->flt || f->boxed || f->arrn || f->slmeta || f->bxself || f->ename.size || f->perm == FP_WO) return NULL;
        if (f->sidx >= 0) return gir_struct_ok(ir, (proven_size_t)f->sidx) ? f : NULL;
        if (f->size != 1 && f->size != 2 && f->size != 4 && f->size != 8) return NULL;
        for (size_t k = 0; k < sizeof ok / sizeof ok[0]; k++)
            if (f->cname.size == strlen(ok[k]) && !memcmp(f->cname.ptr, ok[k], f->cname.size)) return f;
        return NULL;
    }
    return NULL;
}
static bool gir_field_bool(const low_ir_sfield_t *f) { return f->cname.size == 4 && !memcmp(f->cname.ptr, "bool", 4); }

/* 머리의 타입이 `[mut] slice [mut] <정수·bool 또는 그 별칭>` 이면 그 꼴, 아니면 0. */
static int gir_slice_head(const low_parse_result_t *pr, const low_cst_t *f, proven_size_t s, proven_size_t e) {
    static const struct { const char *w; int k; } el[] = { {"u8",1}, {"bool",1}, {"u16",2}, {"u32",4}, {"u64",8}, {"usize",8},
        {"i8",1|16}, {"i16",2|16}, {"i32",4|16}, {"i64",8|16}, {"idiff",8|16} };
    proven_u8str_view_t w[2]; int n = 0;
    for (proven_size_t i = s; i < e && i < f->nkids; i++) {
        if (f->kids[i]->kind != LOW_CST_ATOM) return 0;
        const proven_u8str_view_t t = f->kids[i]->tok.lex;
        if (t.size == 3 && !memcmp(t.ptr, "mut", 3)) continue;
        if (n == 2) return 0;
        w[n++] = t;
    }
    if (n != 2 || w[0].size != 5 || memcmp(w[0].ptr, "slice", 5)) return 0;
    const proven_u8str_view_t b = ir_base_word(pr, w[1]);
    for (size_t i = 0; i < sizeof el / sizeof el[0]; i++)
        if (b.size == strlen(el[i].w) && !memcmp(b.ptr, el[i].w, b.size)) return el[i].k;
    return 0;
}

/* 결과가 `option T` · `result T E` 이고 T 가 정수 · `bool` 낱말인가 */
static bool gir_opt_head(const low_cst_t *f, proven_size_t s, proven_size_t e) {
    if (e < s + 2 || e > s + 3 || e > f->nkids || f->kids[s]->kind != LOW_CST_ATOM) return false;
    const proven_u8str_view_t w = f->kids[s]->tok.lex;
    const bool opt = w.size == 6 && !memcmp(w.ptr, "option", 6), res = w.size == 6 && !memcmp(w.ptr, "result", 6);
    return ((opt && e == s + 2) || (res && e == s + 3)) && gir_scalar(f, s + 1, s + 2);
}

/* 이 def 의 머리 — 이름과 **모듈**이 같은 `fn`·`proc`. 둘 이상이면 NULL(어느 서명인지 모른다). */
static const low_cst_t *gir_form(const low_parse_result_t *pr, const low_ir_def_t *d) {
    const low_cst_t *found = NULL;
    proven_u8str_view_t mod = { 0 };
    for (proven_size_t i = 0; pr && pr->forms && i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM || f->kids[1]->kind != LOW_CST_ATOM) continue;
        const low_kw_t kw = f->kids[0]->tok.kw;
        if (kw == LOW_KW_MODULE) { mod = f->kids[1]->tok.lex; continue; }
        if ((kw != LOW_KW_FN && kw != LOW_KW_PROC) || !proven_u8str_view_eq(f->kids[1]->tok.lex, d->name)) continue;   /* `use x` · `test x` 는 op 이 아니다 */
        if (mod.size != d->owner_mod.size || (mod.size && !proven_u8str_view_eq(mod, d->owner_mod))) continue;
        if (found) return NULL;
        found = f;
    }
    return found;
}

/* 프로그램으로 낼 때(`--emit-gir-program`)의 시작 op 이름. 그 op 은 `@main$op` 이 되고, `@main` 은 C 모양의 껍데기가 가진다
 * (`$` 는 사용자 이름에 못 온다 — 겹치지 않는다). NULL 이면 이름을 그대로 낸다. */
static const void *g_gir_entry_name;

/* `@이름[$번호][$d|$r]` — `[A-Za-z0-9_.$]` 밖의 글자가 있으면 `@"…"`(RFC-0004 D10). 이름은 낱말 토큰이라 `"` · `\\` 는 없다. */
static void gir_symbol(low_out_t *out, proven_u8str_view_t name, proven_size_t dup_no, bool twice, const char *tail) {
    bool plain = name.size > 0;
    for (proven_size_t i = 0; plain && i < name.size; i++) {
        const unsigned char c = (unsigned char)name.ptr[i];
        plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
    }
    low_putc(out, '@');
    if (!plain) low_putc(out, '"');
    low_write(out, name.ptr, name.size);
    if (name.ptr == g_gir_entry_name) low_puts(out, "$op");
    if (twice) low_fpf(out, "${}", PROVEN_ARG((size_t)dup_no));
    low_puts(out, tail);
    if (!plain) low_putc(out, '"');
}

/* op 하나에 대해 먼저 셈해 두는 것 */
typedef struct {
    const char     *why;          /* NULL = 낸다 */
    low_cfgraph_t   g;
    low_live_t      l;
    low_struct_t    s;
    bool            twice;        /* 같은 이름의 op 이 또 있다 */
    uint32_t        pk[LOW_MAX_PARAMS];  /* 매개변수의 꼴 */
    uint32_t       *kind;         /* 지역 → 꼴 (LOW_LIVE_STACK0 칸) */
    bool            ret_opt;      /* 결과가 option · result — `(태그, 알맹이)` 두 값 */
    int             ret_osl;      /* 결과가 `option slice …` — `(길이, 주소)` 두 값. 0 이 아니면 그 조각의 꼴 */
} gir_op;
/* 낸 몸이 쓰는 실행 때 조각 — 끝에 그것만 덧붙인다. */
typedef struct {
    bool argc, strlen_, write, lwwrite, lwarg, alloc0, cffi;   /* cffi = C 함수를 부른다 */
    bool *str;                    /* 쓰인 글 리터럴 */
} gir_rt;
typedef struct { const low_ir_t *ir; gir_op *op; bool *depth; gir_rt *rt; } gir_unit;

/* C 를 부를 때의 폭 — C 뒤끝의 원형(`cbe_ctype` · `cbe_ret_ctype`)과 같다. 8 · 16 · 32 면 그 폭(부호는 16 을 더한다), 그 밖은 64. */
static unsigned gir_cparam(const low_ir_def_t *d, proven_size_t q) {
    const unsigned m = q < sizeof d->loc_meta / sizeof d->loc_meta[0] ? d->loc_meta[q] : 0;
    const unsigned b = m & 0xff;
    return (m & IR_TY_KNOWN) && (b == 8 || b == 16 || b == 32) ? b | ((m & IR_TY_SIGNED) ? 0x100u : 0) : 64;
}
static unsigned gir_cret(const low_ir_def_t *d) {   /* 0 = 이 단계가 받지 않는 결과 */
    static const struct { const char *n; unsigned w; } t[] = { { "i8", 0x108 }, { "u8", 8 }, { "i16", 0x110 }, { "u16", 16 }, { "i32", 0x120 },
        { "u32", 32 }, { "i64", 64 }, { "u64", 64 }, { "usize", 64 }, { "idiff", 64 } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (d->out_tyname.size == strlen(t[i].n) && !memcmp(d->out_tyname.ptr, t[i].n, d->out_tyname.size)) return t[i].w;
    return 0;
}
static bool gir_same_name(proven_u8str_view_t a, proven_u8str_view_t b) { return a.size == b.size && !memcmp(a.ptr, b.ptr, a.size); }

/* C 에 몸이 있는 op 가운데 이 단계가 부를 수 있는 것: 정수 · 정수 조각(포인터 + 개수) · 권한(안 넘어간다), 결과는 정수. */
static const char *gir_extern_head(const low_ir_def_t *d, const gir_op *o) {
    if (d->is_variadic) return "a variadic C function";
    if (d->link_lib.size) return "a C function from a library named with `from`";
    if (d->out_ptr || d->out_sidx1 || !gir_cret(d)) return "a C result that is not a plain integer";
    for (proven_size_t q = 0; q < d->nparams; q++) {
        if (q >= LOW_MAX_PARAMS) return "too many parameters";
        if ((d->param_cap >> q) & 1u) continue;
        if ((d->param_uptr >> q) & 1u || (d->param_ufn >> q) & 1u || (d->param_cstr >> q) & 1u || (d->param_flt >> q) & 1u || (d->param_struct >> q) & 1u)
            return "a C parameter that is not an integer or a slice of integers";
        if (o->pk[q] && !gir_is_slice((int)o->pk[q])) return "a C parameter that is not an integer or a slice of integers";
    }
    if (gir_same_name(d->link_name, proven_u8str_view_from_cstr("main"))) return "a C function named `main`";
    return NULL;
}
/* 같은 C 이름을 두 op 이 적으면 선언(폭 · 개수)이 같아야 한다. */
static bool gir_extern_same(const gir_unit *u, proven_size_t a, proven_size_t b) {
    const low_ir_def_t *x = &u->ir->defs[a], *y = &u->ir->defs[b];
    if (gir_cret(x) != gir_cret(y)) return false;
    proven_size_t i = 0, j = 0;
    for (;;) {
        while (i < x->nparams && ((x->param_cap >> i) & 1u)) i++;
        while (j < y->nparams && ((y->param_cap >> j) & 1u)) j++;
        if (i >= x->nparams || j >= y->nparams) return i >= x->nparams && j >= y->nparams;
        const bool sx = gir_is_slice((int)u->op[a].pk[i]), sy = gir_is_slice((int)u->op[b].pk[j]);
        if (sx != sy || (!sx && gir_cparam(x, i) != gir_cparam(y, j))) return false;
        i++; j++;
    }
}
static void gir_cty(low_out_t *out, unsigned w, bool decl) {
    low_fpf(out, "i{}", PROVEN_ARG(w & 0xff));
    if (decl && (w & 0xff) < 32) low_puts(out, (w & 0x100) ? " sext" : " zext");
}
static void gir_extern_decls(const gir_unit *u, low_out_t *out) {
    for (proven_size_t i = 0; i < u->ir->ndefs; i++) {
        const low_ir_def_t *d = &u->ir->defs[i];
        if (!d->is_extern || u->op[i].why) continue;
        bool seen = false;
        for (proven_size_t j = 0; j < i && !seen; j++)
            seen = u->ir->defs[j].is_extern && !u->op[j].why && gir_same_name(u->ir->defs[j].link_name, d->link_name);
        if (seen) continue;
        low_puts(out, "\nextern ");
        gir_symbol(out, d->link_name, 0, false, "");
        low_putc(out, '(');
        for (proven_size_t q = 0; q < d->nparams; q++) {
            if ((d->param_cap >> q) & 1u) continue;
            if (gir_is_slice((int)u->op[i].pk[q])) low_puts(out, "ptr, i64");
            else gir_cty(out, gir_cparam(d, q), true);
            low_puts(out, ", ");
        }
        low_puts(out, "st) -> (");
        gir_cty(out, gir_cret(d), true);
        low_puts(out, ", st)\n");
    }
}


/* 입구에서 잴 타입 범위가 있는가. 아래 · 위가 i64 전부면 잴 것이 없고, 64 비트 부호 없는 타입(`[0, INT64_MAX]` 로 적혀 있다)의
 * 위쪽 절반은 i64 에서 음수로 보이지만 바른 값이다 — VM(low_vm.c 의 `u64p_`)과 같이 재지 않는다. */
static bool gir_typed(const low_ir_def_t *d, proven_size_t q) {
    if (q >= LOW_MAX_PARAMS || !d->ptype[q].has_rng) return false;
    if (d->ptype[q].rlo == INT64_MIN && d->ptype[q].rhi == INT64_MAX) return false;
    return !(((d->param_u64 >> q) & 1u) && d->ptype[q].rlo == 0 && d->ptype[q].rhi == INT64_MAX);
}
static bool gir_ranged(const low_ir_def_t *d) {
    if (d->param_boolel || d->param_struct) return true;   /* `slice bool` · 구조체의 bool 칸 — 입구가 잰다 */
    for (proven_size_t q = 0; q < d->nparams && q < LOW_MAX_PARAMS; q++) if (gir_typed(d, q) || d->prng[q].has_rng) return true;
    return false;
}
/* 안쪽 판의 꼬리 — "" 면 입구와 몸이 하나다. */
static const char *gir_tail(const gir_unit *u, proven_size_t di) { return u->depth[di] ? "$d" : gir_ranged(&u->ir->defs[di]) ? "$r" : ""; }

/* 폭을 모르는 덧 · 뺄 · 곱(예: 0 에서 시작하지 않는 `match` 의 자리 빼기) — VM 은 64비트에서 돌린다(wrap). */
static bool gir_untyped(const low_ir_ins_t *in) { return !(in->a & (IR_TY_KNOWN | IR_TY_FLT | IR_POL_SAT | IR_POL_PROVEN)); }

/* 낱말 하나가 받을 수 있는 것인가. 못 받으면 까닭. */
static const char *gir_word(const low_ir_ins_t *in) {
    switch (in->w) {
    case IRW_LOAD: case IRW_STORE: case IRW_CONST: case IRW_DROP: case IRW_BR: case IRW_BRZ: case IRW_SWITCH: case IRW_RET:
    case IRW_NOT: case IRW_AND: case IRW_OR: case IRW_BAND: case IRW_BOR: case IRW_BXOR:
    case IRW_WRAP_OK: case IRW_WRAP_SOME: case IRW_WRAP_NONE: case IRW_WRAP_ERR: case IRW_TRY: case IRW_ELSE_NONE: case IRW_ELSE_ERR:
    case IRW_ISSOME: case IRW_ISOK: case IRW_ISERR: case IRW_SOMEVAL: case IRW_OKVAL: case IRW_ERRVAL: case IRW_VALOR: case IRW_HASVAL:
        return NULL;
    case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        if (in->a & (IR_TY_FLT | IR_POL_SAT)) return "a float comparison";
        if ((in->a & IR_TY_KNOWN) && (in->a & 0xff) > 64) return "a comparison wider than 64 bits";
        return NULL;
    case IRW_ADD: case IRW_SUB: case IRW_MUL:
        if (gir_untyped(in)) return NULL;
        if (!(in->a & IR_TY_KNOWN) || (in->a & (IR_TY_FLT | IR_POL_SAT | IR_POL_CHK)) ||
            ((in->a & 0xff) != 8 && (in->a & 0xff) != 16 && (in->a & 0xff) != 32 && (in->a & 0xff) != 64))
            return "arithmetic that is not a plain integer op of 8 to 64 bits";
        return NULL;
    case IRW_CAST: {       /* 아래 8 비트 = 대상의 바이트 수 (0 = 부동) */
        const long long bytes = in->a & 0xff;
        if (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8) return "a conversion to a float or a 128-bit integer";
        if (in->a & (IR_POL_CHK | IR_POL_SAT | IR_CAST_F32)) return "a saturating or checked conversion";
        return NULL;
    }
    case IRW_DIV: case IRW_MOD: case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR: case IRW_BNOT: {
        const unsigned bits = (in->a & IR_TY_KNOWN) ? (unsigned)(in->a & 0xff) : 0;
        if ((in->a & (IR_TY_FLT | IR_POL_SAT | IR_POL_CHK)) || (bits && bits != 8 && bits != 16 && bits != 32 && bits != 64))
            return "arithmetic that is not a plain integer op of 8 to 64 bits";
        return NULL;
    }
    case IRW_ASSERT:
        return (in->a & 4) ? "an `expect` of a test" : NULL;
    case IRW_FIELD: case IRW_XCHK:
    case IRW_LEN: case IRW_INDEX: case IRW_ISTORE: case IRW_SUBSLICE: case IRW_VARRAY:   /* 꼴은 `gir_kinds` 가 본다 */
    case IRW_STR: case IRW_ARGC: case IRW_ARGV: case IRW_WRITE:   /* 글 리터럴 · 명령줄 인자(cap args) · 표준 출력(cap io) */
    case IRW_EXTERN:      /* C 함수 부름 — 받는 꼴은 `gir_extern_head` 가 본다 */
        return NULL;
    case IRW_ALLOCB:
        return (long long)in->a == 0 ? NULL : "an allocation from the growing root (`cap heap`)";
    case IRW_PANIC:
        return (long long)in->a >= 0x7fff0000 ? "a stop the tool inserts for a container or an enum" : NULL;
    case IRW_CALL:
        if (in->a & (IR_CALL_TRY | IR_CALL_PD | IR_CALL_PDOPEN | IR_CALL_PDCLOSE)) return "an actor or parallel call";
        return NULL;
    default:
        return "a word outside this stage (struct building, containers, host leaves other than args and stdout, …)";
    }
}

/* ── 내는 쪽 ── */
enum { GIR_UNDEF = 0xffffffffu };
typedef struct {                  /* 열린 영역 하나 */
    uint8_t  kind;                /* low_stok_kind */
    uint32_t at;                  /* 여는 토큰의 블록 */
    uint32_t target;              /* 이 영역의 결과가 가는 블록 (없으면 LOW_CFG_NONE) */
    uint32_t res;                 /* 결과 이름의 첫 번호 (살아 있는 변수 차례 + 상태) */
    uint32_t *saved;              /* 열 때의 값 표 */
    uint32_t saved_state;
} gir_rgn;

typedef struct {
    low_out_t           *out;
    const low_ir_def_t  *d;
    const low_cfgraph_t *g;
    const low_live_t    *l;
    uint32_t             next;    /* 다음 값 번호 */
    uint32_t             state;   /* 지금의 상태 토큰 */
    uint32_t             zero;    /* i64 0 — 들머리에서 지어 어디서나 본다 */
    uint32_t            *val;     /* 변수 → 값 번호. [nvars + v] = 슬라이스의 주소(그때 [v] 는 원소 수) */
    const uint32_t      *kind;    /* 지역의 꼴 */
    uint32_t            *sk;      /* 스택 자리의 꼴 — 슬라이스를 쓰는 낱말만 본다 */
    uint32_t             top;     /* 마지막 CODE 뒤의 스택 꼭대기 — brz · switch · ret 이 꺼내는 값 */
    uint32_t             top2;    /* 그것이 option · result 면 태그 */
    bool                 ret_opt;
    bool                 ret_osl;
    uint32_t             depth;   /* 이 함수의 깊이 + 1 (세지 않으면 GIR_UNDEF) */
    const gir_unit      *u;
    const char          *bad;
    unsigned             indent;
} gir_w;

static void gir_pad(gir_w *w) { for (unsigned i = 0; i < w->indent; i++) low_puts(w->out, "  "); }
static bool gir_live(const gir_w *w, uint32_t block, uint32_t var) { return low_live_bit(w->l->in, w->l, block, var); }

/* 블록 t 에서 살아 있는 것의 새 이름을 `%a: i64, …, $n` 꼴의 왼쪽 값으로 쓴다. 첫 번호를 돌려준다. */
static bool gir_ispair(const gir_w *w, uint32_t v) { return v < LOW_LIVE_STACK0 && gir_is_pair((int)w->kind[v]); }
static const char *gir_v2ty(const gir_w *w, uint32_t v) { return gir_is_slice((int)w->kind[v]) || gir_is_osl((int)w->kind[v]) ? "ptr" : "i64"; }
static const char *gir_vty(const gir_w *w, uint32_t v) { return v < LOW_LIVE_STACK0 && gir_is_struct((int)w->kind[v]) ? "ptr" : "i64"; }
static uint32_t gir_results(gir_w *w, uint32_t t) {
    uint32_t first = w->next;
    for (uint32_t v = 0; v < w->l->nvars; v++)
        if (gir_live(w, t, v)) {
            low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)w->next++), proven_arg_cstr(gir_vty(w, v)));
            if (gir_ispair(w, v)) low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)w->next++), proven_arg_cstr(gir_v2ty(w, v)));
        }
    low_fpf(w->out, "${}", PROVEN_ARG((unsigned)w->next++));
    return first;
}
/* t 로 갈 때 넘기는 값들: `, %x, %y, $s` */
static void gir_pass(gir_w *w, uint32_t t, bool lead) {
    bool first = !lead;
    for (uint32_t v = 0; v < w->l->nvars; v++)
        if (gir_live(w, t, v)) {
            low_fpf(w->out, "{}%{}", proven_arg_cstr(first ? " " : ", "), PROVEN_ARG((unsigned)w->val[v]));
            if (gir_ispair(w, v)) low_fpf(w->out, ", %{}", PROVEN_ARG((unsigned)w->val[w->l->nvars + v]));
            first = false;
        }
    low_fpf(w->out, "{}${}", proven_arg_cstr(first ? " " : ", "), PROVEN_ARG((unsigned)w->state));
}
/* 값 표를 t 의 결과 이름으로 바꾼다. */
static void gir_bind(gir_w *w, uint32_t t, uint32_t first) {
    for (uint32_t v = 0; v < w->l->nvars; v++)
        if (gir_live(w, t, v)) {
            w->val[v] = first++;
            if (gir_ispair(w, v)) w->val[w->l->nvars + v] = first++;
        }
    w->state = first;
}

static void gir_bin(gir_w *w, const char *op, uint32_t r, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}, %{}\n", PROVEN_ARG((unsigned)r), proven_arg_cstr(op), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
}
/* 참거짓 견줌 → i1 을 짓고 i64 로 넓힌다. */
static uint32_t gir_cmp(gir_w *w, const char *pred, uint32_t a, uint32_t b) {
    uint32_t c = w->next++, r = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = icmp.{} %{}, %{}\n", PROVEN_ARG((unsigned)c), proven_arg_cstr(pred), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = zext %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)c));
    return r;
}

static uint32_t gir_const(gir_w *w, long long v) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = const {}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG(v));
    return w->next++;
}
static uint32_t gir_cmp1(gir_w *w, const char *pred, uint32_t a, uint32_t b) {   /* i1 그대로 */
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = icmp.{} %{}, %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(pred), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_or1(gir_w *w, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = or %{}, %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_and1(gir_w *w, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i1 = and %{}, %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static uint32_t gir_select(gir_w *w, uint32_t c, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = select %{}, %{}, %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)c), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
static void gir_trapif(gir_w *w, uint32_t cond, unsigned code) {
    gir_pad(w);
    low_fpf(w->out, "${} = trapif %{}, ${} code={}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)cond), PROVEN_ARG((unsigned)w->state), PROVEN_ARG(code));
    w->state = w->next++;
}
/* v 가 [lo, hi] 밖인가 (부호 있는 견줌 — 좁은 타입의 꼴은 i64 에서 그대로 견줘진다) */
static uint32_t gir_outside(gir_w *w, uint32_t v, long long lo, long long hi) {
    const uint32_t a = gir_cmp1(w, "slt", v, gir_const(w, lo)), b = gir_cmp1(w, "sgt", v, gir_const(w, hi));
    return gir_or1(w, a, b);
}
static long long gir_lo(unsigned bits, bool sg) { return sg ? -(1LL << (bits - 1)) : 0; }
static long long gir_hi(unsigned bits, bool sg) { return sg ? (1LL << (bits - 1)) - 1 : (1LL << bits) - 1; }   /* bits < 64 */
/* 아래 bits 비트만 남기고 타입의 꼴로 다시 넓힌다. 64 비트는 그대로. */
static uint32_t gir_wrap(gir_w *w, uint32_t v, unsigned bits, bool sg) {
    if (bits >= 64) return v;
    const uint32_t t = w->next++, r = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)t), PROVEN_ARG(bits), PROVEN_ARG((unsigned)v));
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)r), proven_arg_cstr(sg ? "sext" : "zext"), PROVEN_ARG((unsigned)t));
    return r;
}
/* `narrow` · `cast` — VM 의 IRW_CAST 와 같은 «들어가는가». 안 들어가면 wrap 은 자르고, 증명됐으면 그대로, 아니면 트랩. */
static uint32_t gir_convert(gir_w *w, uint32_t v, proven_i64 meta) {
    const unsigned bits = (unsigned)(meta & 0xff) * 8;
    const bool sg = (meta & IR_SGN_BIT) != 0, from_u = (meta & IR_SRC_UNS) != 0, from_s = (meta & IR_SRC_SGN) != 0;
    if (meta & IR_POL_WRAP) return gir_wrap(w, v, bits, sg);
    if (meta & IR_POL_PROVEN) return v;
    if (bits < 64) {
        uint32_t out = gir_outside(w, v, gir_lo(bits, sg), gir_hi(bits, sg));
        if (from_u && sg) out = gir_or1(w, out, gir_cmp1(w, "slt", v, w->zero));   /* 음수로 보이는 것은 2^63 이상이다 */
        gir_trapif(w, out, 5);
    } else if ((from_u && sg) || (from_s && !sg)) {
        gir_trapif(w, gir_cmp1(w, "slt", v, w->zero), 5);
    }
    return v;
}

/* `p + i * esz` */
static uint32_t gir_elem(gir_w *w, uint32_t p, uint32_t i, unsigned esz) {
    if (esz > 1) { const uint32_t n = gir_const(w, esz), m = w->next++; gir_bin(w, "mul", m, i, n); i = m; }
    gir_pad(w);
    low_fpf(w->out, "%{}: ptr = ptradd %{}, %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)i));
    return w->next++;
}
/* 원소 하나를 읽어 i64 의 «그 타입의 꼴» 로 */
static uint32_t gir_load(gir_w *w, uint32_t a, unsigned esz, bool sg) {
    const uint32_t x = w->next++, ns = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{}, ${} = load %{}, ${} align=1\n", PROVEN_ARG((unsigned)x), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)ns),
            PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    if (esz >= 8) return x;
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(sg ? "sext" : "zext"), PROVEN_ARG((unsigned)x));
    return w->next++;
}

static uint32_t gir_wide(gir_w *w, uint32_t c) {   /* i1 → i64 */
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = zext %{}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)c));
    return w->next++;
}
/* 구조체 칸 하나 — `be` 칸은 읽고 바이트 차례를 뒤집는다 */
static uint32_t gir_load_field(gir_w *w, uint32_t a, const low_ir_sfield_t *f) {
    const unsigned esz = f->size;
    const bool sg = low_sfield_sgn(f);
    if (!f->be || esz == 1) return gir_load(w, a, esz, sg);
    const uint32_t x = w->next++, ns = w->next++, y = w->next++;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{}, ${} = load %{}, ${} align=1\n", PROVEN_ARG((unsigned)x), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)ns),
            PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    gir_pad(w);
    low_fpf(w->out, "%{}: i{} = bswap %{}\n", PROVEN_ARG((unsigned)y), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)x));
    if (esz >= 8) return y;
    gir_pad(w);
    low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(sg ? "sext" : "zext"), PROVEN_ARG((unsigned)y));
    return w->next++;
}

/* CFG 블록 하나의 명령(분기 낱말은 구조가 맡는다). 스택은 «바닥에서 k 번째» 변수다. */
static void gir_code(gir_w *w, uint32_t blk) {
    const low_cfg_block *k = &w->g->blocks[blk];
    uint32_t *st = w->val + LOW_LIVE_STACK0, *st2 = st + w->l->nvars, sp = w->l->depth[blk];
    uint32_t *const val2 = w->val + w->l->nvars;
    for (uint32_t pc = k->first; pc < k->end; pc++) {
        const low_ir_ins_t *in = &w->d->code[pc];
        switch (in->w) {
        case IRW_LOAD:  st[sp] = w->val[in->a]; st2[sp] = val2[in->a]; w->sk[sp] = w->kind[in->a]; sp++; break;
        case IRW_STORE: --sp; w->val[in->a] = st[sp]; val2[in->a] = st2[sp]; break;
        case IRW_VARRAY: break;       /* 진입의 타입 보기 — 꼴은 이미 안다 */
        case IRW_LEN: w->sk[sp - 1] = 0; break;   /* [sp-1] 은 이미 원소 수다 */
        case IRW_INDEX: {
            const uint32_t i = st[--sp], n = st[sp - 1], p = st2[sp - 1];
            const int ek = w->sk[sp - 1];
            if (!(in->a & IR_POL_PROVEN)) gir_trapif(w, gir_cmp1(w, "uge", i, n), 13);
            st[sp - 1] = gir_load(w, gir_elem(w, p, i, GIR_KSZ(ek)), GIR_KSZ(ek), (ek & 16) != 0);
            w->sk[sp - 1] = 0;
            break;
        }
        case IRW_ISTORE: {
            uint32_t v = st[--sp];
            const uint32_t i = st[--sp], n = st[--sp], p = st2[sp];
            const unsigned esz = GIR_KSZ(w->sk[sp]);
            if (!(in->a & IR_POL_PROVEN)) gir_trapif(w, gir_cmp1(w, "uge", i, n), 13);
            const uint32_t a = gir_elem(w, p, i, esz);
            if (esz < 8) {
                const uint32_t t = w->next++;
                gir_pad(w);
                low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)t), PROVEN_ARG(esz * 8), PROVEN_ARG((unsigned)v));
                v = t;
            }
            gir_pad(w);
            low_fpf(w->out, "${} = store %{}, %{}, ${} align=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)a),
                    PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state));
            w->state = w->next++;
            break;
        }
        case IRW_SUBSLICE: {
            const uint32_t hi = st[--sp], lo = st[--sp], n = st[sp - 1], p = st2[sp - 1];
            const unsigned esz = GIR_KSZ(w->sk[sp - 1]);
            const uint32_t neg = gir_cmp1(w, "slt", lo, w->zero), back = gir_cmp1(w, "slt", hi, lo), past = gir_cmp1(w, "sgt", hi, n);
            gir_trapif(w, gir_or1(w, gir_or1(w, neg, back), past), 14);
            st2[sp - 1] = gir_elem(w, p, lo, esz);
            const uint32_t len = w->next++;
            gir_bin(w, "sub", len, hi, lo);
            st[sp - 1] = len;
            break;
        }
        case IRW_FIELD: {
            const low_ir_t *ir = w->u->ir;
            const low_ir_sfield_t *f = gir_field(ir, w->sk[sp - 1] - 0x100, ir->fields[in->a]);
            if (!f) { w->bad = "a field this stage cannot read"; break; }
            const uint32_t a = gir_elem(w, st[sp - 1], gir_const(w, f->off), 1);
            if (f->sidx >= 0) { st[sp - 1] = a; w->sk[sp - 1] = (uint32_t)GIR_ST(f->sidx); break; }
            st[sp - 1] = gir_load_field(w, a, f);
            w->sk[sp - 1] = 0;
            break;
        }
        case IRW_XCHK: {   /* `lw_xchk_b` 와 같은 뜻: 빈 조각은 안 겹치고, 「제자리」 짝은 같은 구간이면 된다. 트랩 15 */
            uint32_t a[2], len[2];
            sp -= 2;
            for (int z = 0; z < 2; z++) {
                const int sk_ = (int)w->sk[sp + z];
                a[z] = gir_is_struct(sk_) ? st[sp + z] : st2[sp + z];
                if (gir_is_struct(sk_)) len[z] = gir_const(w, (long long)w->u->ir->structs[sk_ - 0x100].total);
                else if (GIR_KSZ(sk_) > 1) { const uint32_t n = gir_const(w, GIR_KSZ(sk_)), m = w->next++; gir_bin(w, "mul", m, st[sp + z], n); len[z] = m; }
                else len[z] = st[sp + z];
            }
            const uint32_t e0 = gir_elem(w, a[0], len[0], 1), e1 = gir_elem(w, a[1], len[1], 1);
            uint32_t hit = gir_and1(w, gir_cmp1(w, "ne", len[0], w->zero), gir_cmp1(w, "ne", len[1], w->zero));
            hit = gir_and1(w, hit, gir_cmp1(w, "ult", a[0], e1));
            hit = gir_and1(w, hit, gir_cmp1(w, "ult", a[1], e0));
            if (in->a == IR_XCHK_IN) {
                const uint32_t same = gir_and1(w, gir_cmp1(w, "eq", a[0], a[1]), gir_cmp1(w, "eq", len[0], len[1]));
                const uint32_t x = w->next++;
                gir_pad(w); low_fpf(w->out, "%{}: i1 = icmp.eq %{}, %{}\n", PROVEN_ARG((unsigned)x), PROVEN_ARG((unsigned)gir_wide(w, same)), PROVEN_ARG((unsigned)w->zero));
                hit = gir_and1(w, hit, x);
            }
            gir_trapif(w, hit, 15);
            st[sp] = w->zero; w->sk[sp] = 0; sp++;
            break;
        }
        case IRW_DROP:  sp--; break;
        case IRW_WRAP_SOME: case IRW_WRAP_OK:
            if (in->w == IRW_WRAP_SOME && w->ret_osl) { w->sk[sp - 1] = GIR_OSL(w->sk[sp - 1]); break; }
            st2[sp - 1] = gir_const(w, in->w == IRW_WRAP_SOME ? 1 : 3); w->sk[sp - 1] = GIR_OPT;
            break;
        case IRW_WRAP_NONE: case IRW_WRAP_ERR:
            if (in->w == IRW_WRAP_NONE && w->ret_osl) {      /* 길이 -1. 주소는 읽히지 않는다 */
                st[sp] = gir_const(w, -1); st2[sp] = w->val[w->l->nvars]; w->sk[sp] = GIR_OSL(GIR_K(1, 0)); sp++;
                break;
            }
            st2[sp] = gir_const(w, in->w == IRW_WRAP_NONE ? 2 : 4);
            st[sp] = in->w == IRW_WRAP_NONE ? w->zero : gir_const(w, (long long)in->a);
            w->sk[sp++] = GIR_OPT;
            break;
        case IRW_STR: {
            const proven_size_t i = (proven_size_t)in->a;
            const uint32_t p = w->next++, n = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr @lw$s{}\n", PROVEN_ARG((unsigned)p), PROVEN_ARG((size_t)i));
            gir_pad(w); low_fpf(w->out, "%{}: i64 = const {}\n", PROVEN_ARG((unsigned)n), PROVEN_ARG((size_t)w->u->ir->strs[i].size));
            w->u->rt->str[i] = true;
            st[sp] = n; st2[sp] = p; w->sk[sp++] = GIR_K(1, 0);
            break;
        }
        case IRW_EXTERN: {
            const proven_size_t e = (proven_size_t)(in->a & 0xffff);
            const low_ir_def_t *x = &w->u->ir->defs[e];
            uint32_t arg[LOW_MAX_PARAMS] = { 0 };
            for (proven_size_t q = 0; q < x->nparams && q < LOW_MAX_PARAMS; q++) {
                if (((x->param_cap >> q) & 1u) || gir_is_slice((int)w->u->op[e].pk[q])) continue;
                arg[q] = w->val[q];
                const unsigned cw = gir_cparam(x, q);
                if (cw == 64) continue;
                arg[q] = w->next++;
                gir_pad(w); low_fpf(w->out, "%{}: i{} = trunc %{}\n", PROVEN_ARG((unsigned)arg[q]), PROVEN_ARG(cw & 0xff), PROVEN_ARG((unsigned)w->val[q]));
            }
            const unsigned rw = gir_cret(x);
            const uint32_t r = w->next++, ns = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i{}, ${} = call ", PROVEN_ARG((unsigned)r), PROVEN_ARG(rw & 0xff), PROVEN_ARG((unsigned)ns));
            gir_symbol(w->out, x->link_name, 0, false, "");
            low_putc(w->out, '(');
            for (proven_size_t q = 0; q < x->nparams && q < LOW_MAX_PARAMS; q++) {
                if ((x->param_cap >> q) & 1u) continue;
                if (gir_is_slice((int)w->u->op[e].pk[q])) low_fpf(w->out, "%{}, %{}, ", PROVEN_ARG((unsigned)val2[q]), PROVEN_ARG((unsigned)w->val[q]));
                else low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)arg[q]));
            }
            low_fpf(w->out, "${})\n", PROVEN_ARG((unsigned)w->state));
            w->state = ns;
            uint32_t v = r;
            if ((rw & 0xff) < 64) {
                v = w->next++;
                gir_pad(w); low_fpf(w->out, "%{}: i64 = {} %{}\n", PROVEN_ARG((unsigned)v), proven_arg_cstr((rw & 0x100) ? "sext" : "zext"), PROVEN_ARG((unsigned)r));
            }
            st[sp] = v; w->sk[sp++] = 0;
            break;
        }
        case IRW_ARGC: {
            const uint32_t a = w->next++, x = w->next++, ns = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr @lw$argc\n", PROVEN_ARG((unsigned)a));
            gir_pad(w); low_fpf(w->out, "%{}: i64, ${} = load %{}, ${} align=8\n", PROVEN_ARG((unsigned)x), PROVEN_ARG((unsigned)ns),
                                PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)w->state));
            w->state = ns; w->u->rt->argc = true;
            st[sp] = x; w->sk[sp++] = 0;
            break;
        }
        case IRW_ARGV: case IRW_ALLOCB: {      /* 둘 다 `(길이, 주소)` 를 내는 도우미 — 길이 -1 = none */
            const uint32_t len = w->next++, p = w->next++, ns = w->next++;
            gir_pad(w); low_fpf(w->out, "%{}: i64, %{}: ptr, ${} = call @lw$", PROVEN_ARG((unsigned)len), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)ns));
            if (in->w == IRW_ARGV) { low_puts(w->out, "arg"); w->u->rt->lwarg = w->u->rt->argc = w->u->rt->strlen_ = true; }
            else { low_puts(w->out, "fixed"); w->u->rt->alloc0 = true; }
            low_fpf(w->out, "(%{}, ${})\n", PROVEN_ARG((unsigned)st[sp - 1]), PROVEN_ARG((unsigned)w->state));
            w->state = ns;
            st[sp - 1] = len; st2[sp - 1] = p; w->sk[sp - 1] = GIR_OSL(GIR_K(1, 0));
            break;
        }
        case IRW_WRITE: {
            if (w->u->rt->cffi) {
                const uint32_t f = w->next++;
                gir_pad(w); low_fpf(w->out, "${} = call @lw$flush(${})\n", PROVEN_ARG((unsigned)f), PROVEN_ARG((unsigned)w->state));
                w->state = f;
            }
            const uint32_t n = st[sp - 1], p = st2[sp - 1], fd = st[sp - 2], r = w->next++, ns = w->next++;
            sp -= 2;
            gir_pad(w); low_fpf(w->out, "%{}: i64, ${} = call @lw$write(%{}, %{}, %{}, ${})\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ns),
                                PROVEN_ARG((unsigned)fd), PROVEN_ARG((unsigned)p), PROVEN_ARG((unsigned)n), PROVEN_ARG((unsigned)w->state));
            w->state = ns; w->u->rt->lwwrite = w->u->rt->write = true;
            st[sp] = r; w->sk[sp++] = 0;
            break;
        }
        case IRW_ISSOME: case IRW_ISOK: case IRW_ISERR:
            if (gir_is_osl((int)w->sk[sp - 1])) {
                st[sp - 1] = gir_cmp(w, "ne", st[sp - 1], gir_const(w, -1));
                w->sk[sp - 1] = 0;
                break;
            }
            st[sp - 1] = gir_cmp(w, "eq", st2[sp - 1], gir_const(w, in->w == IRW_ISSOME ? 1 : in->w == IRW_ISOK ? 3 : 4));
            w->sk[sp - 1] = 0;
            break;
        case IRW_HASVAL:    /* `value_or` 가 먼저 묻는 것 — 값이 있는 갈래인가 */
        case IRW_VALOR: {
            const uint32_t dflt = in->w == IRW_VALOR ? st[--sp] : 0, tag = st2[sp - 1];
            const uint32_t has = gir_or1(w, gir_cmp1(w, "eq", tag, gir_const(w, 1)), gir_cmp1(w, "eq", tag, gir_const(w, 3)));
            st[sp - 1] = in->w == IRW_VALOR ? gir_select(w, has, st[sp - 1], dflt) : gir_wide(w, has);
            w->sk[sp - 1] = 0;
            break;
        }
        case IRW_SOMEVAL: case IRW_OKVAL: case IRW_ERRVAL: {   /* VM 과 같이: 다른 갈래면 멈춘다 */
            const long long want = in->w == IRW_SOMEVAL ? 1 : in->w == IRW_OKVAL ? 3 : 4;
            if (gir_is_osl((int)w->sk[sp - 1])) {
                gir_trapif(w, gir_cmp1(w, "eq", st[sp - 1], gir_const(w, -1)), 16);
                w->sk[sp - 1] &= 0x3f;
                break;
            }
            gir_trapif(w, gir_cmp1(w, "ne", st2[sp - 1], gir_const(w, want)), in->w == IRW_SOMEVAL ? 16 : in->w == IRW_OKVAL ? 17 : 18);
            w->sk[sp - 1] = 0;
            break;
        }
        case IRW_TRY: {   /* 오류면 여기서 그대로 돌려준다(VM 의 «propagate»), 아니면 알맹이 */
            if (!w->ret_opt) { w->bad = "`try` in an op that does not return an option or a result"; break; }
            const uint32_t c = gir_cmp1(w, "eq", st2[sp - 1], gir_const(w, 4));
            gir_pad(w); low_fpf(w->out, "if %{} {{\n", PROVEN_ARG((unsigned)c));
            gir_pad(w); low_fpf(w->out, "  return %{}, %{}, ${}\n", PROVEN_ARG((unsigned)st2[sp - 1]), PROVEN_ARG((unsigned)st[sp - 1]), PROVEN_ARG((unsigned)w->state));
            gir_pad(w); low_puts(w->out, "} else {\n");
            gir_pad(w); low_puts(w->out, "  yield\n");
            gir_pad(w); low_puts(w->out, "}\n");
            w->sk[sp - 1] = 0;
            break;
        }
        case IRW_ELSE_NONE: {   /* 오류를 버린다: error → none, ok → some */
            const uint32_t e = gir_cmp1(w, "eq", st2[sp - 1], gir_const(w, 4));
            st2[sp - 1] = gir_select(w, e, gir_const(w, 2), gir_const(w, 1));
            st[sp - 1] = gir_select(w, e, w->zero, st[sp - 1]);
            break;
        }
        case IRW_ELSE_ERR: {    /* 없음에 이름을 준다: none → error, some → ok */
            const uint32_t e = gir_cmp1(w, "eq", st2[sp - 1], gir_const(w, 2));
            st2[sp - 1] = gir_select(w, e, gir_const(w, 4), gir_const(w, 3));
            st[sp - 1] = gir_select(w, e, gir_const(w, (long long)in->a), st[sp - 1]);
            break;
        }
        case IRW_CONST:
            gir_pad(w);
            low_fpf(w->out, "%{}: i64 = const {}\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((long long)in->a));
            st[sp++] = w->next++;
            break;
        case IRW_NOT: { uint32_t a = st[--sp]; st[sp++] = gir_cmp(w, "eq", a, w->zero); break; }
        case IRW_AND: case IRW_OR: {
            uint32_t b = st[--sp], a = st[--sp];
            uint32_t x = gir_cmp(w, "ne", a, w->zero), y = gir_cmp(w, "ne", b, w->zero), r = w->next++;
            gir_bin(w, in->w == IRW_AND ? "and" : "or", r, x, y);
            st[sp++] = r;
            break;
        }
        case IRW_BAND: case IRW_BOR: case IRW_BXOR: {
            uint32_t b = st[--sp], a = st[--sp], r = w->next++;
            gir_bin(w, in->w == IRW_BAND ? "and" : in->w == IRW_BOR ? "or" : "xor", r, a, b);
            st[sp++] = r;
            break;
        }
        case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE: {
            /* VM 과 같이: 부호를 모르는 견줌은 부호 있게 */
            const bool sg = !(in->a & IR_TY_KNOWN) || (in->a & IR_TY_SIGNED);
            const char *p = in->w == IRW_EQ ? "eq" : in->w == IRW_NE ? "ne" : in->w == IRW_LT ? (sg ? "slt" : "ult")
                          : in->w == IRW_LE ? (sg ? "sle" : "ule") : in->w == IRW_GT ? (sg ? "sgt" : "ugt") : (sg ? "sge" : "uge");
            uint32_t b = st[--sp], a = st[--sp];
            st[sp++] = gir_cmp(w, p, a, b);
            break;
        }
        case IRW_DIV: case IRW_MOD: {   /* VM 의 차례: 0 → (부호 있으면) MIN / -1 → 몫 · 나머지. lowend 의 트랩에는 번호가 없어 앞에서 잰다. */
            const bool sg = !(in->a & IR_TY_KNOWN) || (in->a & IR_TY_SIGNED);
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            uint32_t b = st[--sp], a = st[--sp];
            gir_trapif(w, gir_cmp1(w, "eq", b, w->zero), in->w == IRW_DIV ? 6 : 7);
            uint32_t r;
            if (in->w == IRW_DIV) {
                if (sg) {
                    const uint32_t lo = gir_cmp1(w, "eq", a, gir_const(w, bits < 64 ? gir_lo(bits, true) : INT64_MIN));
                    gir_trapif(w, gir_and1(w, lo, gir_cmp1(w, "eq", b, gir_const(w, -1))), 1);
                }
                r = w->next++;
                gir_bin(w, sg ? "div.s.nt" : "div.u.nt", r, a, b);
            } else if (!sg) {
                r = w->next++;
                gir_bin(w, "rem.u.nt", r, a, b);
            } else {
                /* 제수 -1 은 1 로 바꿔 셈한다(답 0 은 같고 MIN % -1 이 없어진다). 나머지의 부호는 제수를 따른다. */
                const uint32_t d = gir_select(w, gir_cmp1(w, "eq", b, gir_const(w, -1)), gir_const(w, 1), b);
                const uint32_t m = w->next++;
                gir_bin(w, "rem.s.nt", m, a, d);
                const uint32_t nz = gir_cmp1(w, "ne", m, w->zero);
                const uint32_t x = w->next++;
                gir_bin(w, "xor", x, m, b);
                const uint32_t fix = gir_and1(w, nz, gir_cmp1(w, "slt", x, w->zero));
                const uint32_t sum = w->next++;
                gir_bin(w, "add", sum, m, b);
                r = gir_select(w, fix, sum, m);
            }
            st[sp++] = r;
            break;
        }
        case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR: {   /* 양은 폭보다 작아야 한다(`wrap_*` 은 폭으로 가린다) */
            const bool sg = (in->a & IR_TY_SIGNED) != 0, left = in->w == IRW_SHL || in->w == IRW_WSHL;
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            uint32_t n = st[--sp], a = st[--sp];
            if (in->w == IRW_SHL || in->w == IRW_SHR) gir_trapif(w, gir_cmp1(w, "uge", n, gir_const(w, bits)), 8);
            else { const uint32_t m = gir_const(w, bits - 1), x = w->next++; gir_bin(w, "and", x, n, m); n = x; }
            if (!left && !sg) a = gir_wrap(w, a, bits, false);
            const uint32_t r = w->next++;
            gir_bin(w, left ? "shl" : sg ? "shr.s" : "shr.u", r, a, n);
            st[sp++] = gir_wrap(w, r, bits, sg);
            break;
        }
        case IRW_BNOT: {
            const bool sg = (in->a & IR_TY_SIGNED) != 0;
            const unsigned bits = (in->a & IR_TY_KNOWN) && (in->a & 0xff) ? (unsigned)(in->a & 0xff) : 64;
            const uint32_t a = st[--sp], ones = gir_const(w, -1), r = w->next++;
            gir_bin(w, "xor", r, a, ones);
            st[sp++] = gir_wrap(w, r, bits, sg);
            break;
        }
        case IRW_ASSERT: {   /* 증명된 출구 검사는 C 뒤끝처럼 지운다. 들머리 `requires` 는 언제나 잰다. */
            const uint32_t v = st[--sp];
            if (!((in->a & 3) && (in->a & IR_POL_PROVEN)))
                gir_trapif(w, gir_cmp1(w, "eq", v, w->zero), (in->a & 10) ? 11 : (in->a & 1) ? 10 : 9);
            break;
        }
        case IRW_PANIC: break;   /* 블록의 끝 — 구조의 HALT 가 낸다 */
        case IRW_ADD: case IRW_SUB: case IRW_MUL: {
            const char *m = in->w == IRW_ADD ? "add" : in->w == IRW_SUB ? "sub" : "mul";
            const char *sg = (in->a & IR_TY_SIGNED) ? "s" : "u";
            uint32_t b = st[--sp], a = st[--sp];
            const unsigned bits = gir_untyped(in) ? 64 : (unsigned)(in->a & 0xff);
            const bool sign = (in->a & IR_TY_SIGNED) != 0, wrap = (in->a & IR_POL_WRAP) != 0;
            if (gir_untyped(in) || wrap || (in->a & IR_POL_PROVEN)) {      /* 검사 없는 자리 */
                uint32_t r = w->next++;
                gir_bin(w, m, r, a, b);
                st[sp++] = wrap ? gir_wrap(w, r, bits, sign) : r;
            } else {
                /* 좁은 폭은 i64 에서 셈하고 범위를 본다. 64 비트 넘침(u32·u32 가 그럴 수 있다)은 넘침 깃발로. */
                uint32_t r = w->next++, ov = w->next++;
                gir_pad(w);
                low_fpf(w->out, "%{}: i64, %{}: i1 = {}o.{} %{}, %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ov),
                        proven_arg_cstr(m), proven_arg_cstr(bits < 64 ? "s" : sg), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
                if (bits < 64) ov = gir_or1(w, ov, gir_outside(w, r, gir_lo(bits, sign), gir_hi(bits, sign)));
                gir_trapif(w, ov, 1);
                st[sp++] = r;
            }
            break;
        }
        case IRW_CAST: { uint32_t a = st[--sp]; st[sp++] = gir_convert(w, a, in->a); break; }
        case IRW_CALL: {
            const proven_size_t c = IR_CALL_IDX(in->a);
            const low_ir_def_t *t = &w->u->ir->defs[c];
            const bool counted = w->u->depth[c];
            if (counted && w->depth == GIR_UNDEF) { w->bad = "a counted callee under an uncounted caller"; break; }
            sp -= (uint32_t)t->nparams;
            const uint32_t *tk = w->u->op[c].pk;
            if (!(in->a & IR_POL_PROVEN))      /* 증명되지 않은 부름 — 타입 범위를 여기서 잰다(VM 과 같은 자리) */
                for (proven_size_t q = 0; q < t->nparams && q < LOW_MAX_PARAMS; q++)
                    if (t->prng[q].has_rng) gir_trapif(w, gir_outside(w, st[sp + q], t->prng[q].rlo, t->prng[q].rhi), 4);
            const bool pair = w->u->op[c].ret_opt;
            const int osl = w->u->op[c].ret_osl;
            const uint32_t tag = pair ? w->next++ : 0, r = w->next++, ptr_ = osl ? w->next++ : 0, ns = w->next++;
            gir_pad(w);
            if (pair) low_fpf(w->out, "%{}: i64, ", PROVEN_ARG((unsigned)tag));
            low_fpf(w->out, "%{}: i64, ", PROVEN_ARG((unsigned)r));
            if (osl) low_fpf(w->out, "%{}: ptr, ", PROVEN_ARG((unsigned)ptr_));
            low_fpf(w->out, "${} = call ", PROVEN_ARG((unsigned)ns));
            gir_symbol(w->out, t->name, c, w->u->op[c].twice, gir_tail(w->u, c));
            low_putc(w->out, '(');
            if (counted) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)w->depth));
            for (proven_size_t q = 0; q < t->nparams; q++) {
                if (q < LOW_MAX_PARAMS && gir_is_slice((int)tk[q])) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)st2[sp + q]));
                low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)st[sp + q]));
            }
            low_fpf(w->out, "${})\n", PROVEN_ARG((unsigned)w->state));
            w->state = ns;
            if (pair) { st2[sp] = tag; w->sk[sp] = GIR_OPT; }
            else if (osl) { st2[sp] = ptr_; w->sk[sp] = GIR_OSL(osl); }
            else w->sk[sp] = 0;
            st[sp++] = r;
            break;
        }
        default: break;   /* br · brz · switch · ret — 구조의 토큰이 낸다 */
        }
    }
    if (sp) { w->top = st[sp - 1]; w->top2 = st2[sp - 1]; }
}

/* 서명의 매개변수를 적고, 값 번호를 `len`(스칼라면 그 값) · `ptr` 에 담는다. 다음 빈 번호를 돌려준다. */
static uint32_t gir_params(low_out_t *out, const low_ir_def_t *d, const uint32_t *pk, uint32_t first, uint32_t *len, uint32_t *ptr) {
    for (proven_size_t q = 0; q < d->nparams; q++) {
        if (q < LOW_MAX_PARAMS && gir_is_struct((int)pk[q])) { low_fpf(out, "%{}: ptr, ", PROVEN_ARG((unsigned)first)); len[q] = first++; continue; }
        if (q < LOW_MAX_PARAMS && pk[q]) { low_fpf(out, "%{}: ptr, ", PROVEN_ARG((unsigned)first)); ptr[q] = first++; }
        low_fpf(out, "%{}: i64, ", PROVEN_ARG((unsigned)first));
        len[q] = first++;
    }
    return first;
}

/* `slice bool` 의 원소는 0 · 1 — 입구의 반복 */
static void gir_bool_bytes(gir_w *w, uint32_t p, uint32_t n) {
    const uint32_t zero = gir_const(w, 0), one = gir_const(w, 1), out = w->next++, i = w->next++, s = w->next++;
    gir_pad(w);
    low_fpf(w->out, "${} = loop (%{}: i64 = %{}, ${} = ${}) {{\n", PROVEN_ARG((unsigned)out), PROVEN_ARG((unsigned)i), PROVEN_ARG((unsigned)zero),
            PROVEN_ARG((unsigned)s), PROVEN_ARG((unsigned)w->state));
    w->indent++;
    w->state = s;
    const uint32_t done = gir_cmp1(w, "uge", i, n);
    gir_pad(w); low_fpf(w->out, "if %{} {{\n", PROVEN_ARG((unsigned)done));
    w->indent++; gir_pad(w); low_fpf(w->out, "exit 1, ${}\n", PROVEN_ARG((unsigned)s)); w->indent--;
    gir_pad(w); low_puts(w->out, "} else {\n");
    w->indent++; gir_pad(w); low_puts(w->out, "yield\n"); w->indent--;
    gir_pad(w); low_puts(w->out, "}\n");
    const uint32_t x = gir_load(w, gir_elem(w, p, i, 1), 1, false);
    gir_trapif(w, gir_cmp1(w, "ugt", x, one), 4);
    const uint32_t j = w->next++;
    gir_bin(w, "add", j, i, one);
    gir_pad(w); low_fpf(w->out, "next %{}, ${}\n", PROVEN_ARG((unsigned)j), PROVEN_ARG((unsigned)w->state));
    w->indent--;
    gir_pad(w); low_puts(w->out, "}\n");
    w->state = out;
}

/* 구조체 인자의 `bool` 칸은 0 · 1 — 안에 든 구조체까지 */
static void gir_bool_fields(gir_w *w, const low_ir_t *ir, proven_size_t si, uint32_t p) {
    for (proven_size_t i = 0; i < ir->structs[si].nf; i++) {
        const low_ir_sfield_t *f = &ir->structs[si].f[i];
        if (f->arrn || f->boxed) continue;
        if (f->sidx >= 0) gir_bool_fields(w, ir, (proven_size_t)f->sidx, gir_elem(w, p, gir_const(w, f->off), 1));
        else if (gir_field_bool(f) && f->size == 1) {
            const uint32_t x = gir_load(w, gir_elem(w, p, gir_const(w, f->off), 1), 1, false);
            gir_trapif(w, gir_cmp1(w, "ugt", x, gir_const(w, 1)), 4);
        }
    }
}

/* 밖에서 부르는 이름 — 타입 범위를 재고, 깊이 0 으로 안쪽 판을 부른다. */
static void gir_entry(const gir_unit *u, proven_size_t di, low_out_t *out) {
    const low_ir_def_t *d = &u->ir->defs[di];
    const uint32_t n = (uint32_t)d->nparams;
    const uint32_t *pk = u->op[di].pk;
    uint32_t len[LOW_MAX_PARAMS] = { 0 }, ptr[LOW_MAX_PARAMS] = { 0 };
    low_puts(out, "\nfunc ");
    gir_symbol(out, d->name, di, u->op[di].twice, "");
    low_putc(out, '(');
    const uint32_t st = gir_params(out, d, pk, 0, len, ptr);
    gir_w w = { .out = out, .indent = 1, .state = st, .next = st + 1 };
    const bool pair = u->op[di].ret_opt, osl = u->op[di].ret_osl != 0;
    low_fpf(out, "${}) -> ({}i64, {}st) {{\n", PROVEN_ARG((unsigned)st), proven_arg_cstr(pair ? "i64, " : ""), proven_arg_cstr(osl ? "ptr, " : ""));
    for (uint32_t q = 0; q < n && q < LOW_MAX_PARAMS; q++) {
        if (gir_is_struct((int)pk[q])) { gir_bool_fields(&w, u->ir, pk[q] - 0x100, len[q]); continue; }
        if (pk[q]) { if ((d->param_boolel >> q) & 1u) gir_bool_bytes(&w, ptr[q], len[q]); continue; }
        if (gir_typed(d, q)) gir_trapif(&w, gir_outside(&w, len[q], d->ptype[q].rlo, d->ptype[q].rhi), 4);
        if (d->prng[q].has_rng) gir_trapif(&w, gir_outside(&w, len[q], d->prng[q].rlo, d->prng[q].rhi), 4);
    }
    const uint32_t zero = u->depth[di] ? gir_const(&w, 0) : 0, tag = pair ? w.next++ : 0, r = w.next++, rp = osl ? w.next++ : 0, ns = w.next++;
    gir_pad(&w);
    if (pair) low_fpf(out, "%{}: i64, ", PROVEN_ARG((unsigned)tag));
    low_fpf(out, "%{}: i64, ", PROVEN_ARG((unsigned)r));
    if (osl) low_fpf(out, "%{}: ptr, ", PROVEN_ARG((unsigned)rp));
    low_fpf(out, "${} = call ", PROVEN_ARG((unsigned)ns));
    gir_symbol(out, d->name, di, u->op[di].twice, gir_tail(u, di));
    low_putc(out, '(');
    if (u->depth[di]) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)zero));
    for (uint32_t q = 0; q < n; q++) {
        if (q < LOW_MAX_PARAMS && gir_is_slice((int)pk[q])) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)ptr[q]));
        low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)len[q]));
    }
    low_fpf(out, "${})\n  return ", PROVEN_ARG((unsigned)w.state));
    if (pair) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)tag));
    low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)r));
    if (osl) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)rp));
    low_fpf(out, "${}\n", PROVEN_ARG((unsigned)ns));
    low_puts(out, "}\n");
}

/* 한 함수. 짓지 못하면 까닭. */
static const char *gir_func(const gir_unit *u, proven_size_t di, low_out_t *out) {
    const low_ir_def_t *d = &u->ir->defs[di];
    const low_cfgraph_t *g = &u->op[di].g;
    const low_live_t *l = &u->op[di].l;
    const low_struct_t *s = &u->op[di].s;
    const uint32_t *pk = u->op[di].pk;
    const bool counted = u->depth[di];
    const uint32_t lead = counted ? 1 : 0;   /* 깊이 매개변수 */
    gir_w w = { .out = out, .d = d, .g = g, .l = l, .u = u, .indent = 1, .top = 0, .depth = GIR_UNDEF, .kind = u->op[di].kind, .ret_opt = u->op[di].ret_opt, .ret_osl = u->op[di].ret_osl != 0 };
    w.val = (uint32_t *)low_zalloc((size_t)l->nvars * 2, sizeof *w.val);
    w.sk = (uint32_t *)low_zalloc((size_t)l->nvars, sizeof *w.sk);
    gir_rgn *rg = (gir_rgn *)low_zalloc((size_t)s->n + 1, sizeof *rg);
    const size_t vsz = (size_t)l->nvars * 2 * sizeof *w.val;
    const char *why = NULL;
    uint32_t nr = 0;
    if (!w.val || !w.sk || !rg) { why = "out of memory"; goto done; }

    if (*gir_tail(u, di)) gir_entry(u, di, out);
    uint32_t len[LOW_MAX_PARAMS] = { 0 }, ptr[LOW_MAX_PARAMS] = { 0 };
    low_puts(out, "\nfunc ");
    gir_symbol(out, d->name, di, u->op[di].twice, gir_tail(u, di));
    low_putc(out, '(');
    if (counted) low_puts(out, "%0: i64, ");
    w.next = gir_params(out, d, pk, lead, len, ptr);   /* %0.. 는 (깊이 ·) 매개변수 */
    w.state = w.next++;
    low_fpf(out, "${}) -> ({}i64, {}st) {{\n", PROVEN_ARG((unsigned)w.state), proven_arg_cstr(w.ret_opt ? "i64, " : ""), proven_arg_cstr(w.ret_osl ? "ptr, " : ""));
    w.zero = w.next++;
    gir_pad(&w);
    low_fpf(out, "%{}: i64 = const 0\n", PROVEN_ARG((unsigned)w.zero));
    if (counted) {      /* 깊이 + 1 > 128 — VM 의 E-VM-DEPTH · C 의 «call depth limit exceeded» */
        const uint32_t one = w.next++, max = w.next++, over = w.next++, ns = w.next++;
        w.depth = w.next++;
        low_fpf(out, "  %{}: i64 = const 1\n  %{}: i64 = const 128\n  %{}: i64 = add %0, %{}\n", PROVEN_ARG((unsigned)one),
                PROVEN_ARG((unsigned)max), PROVEN_ARG((unsigned)w.depth), PROVEN_ARG((unsigned)one));
        low_fpf(out, "  %{}: i1 = icmp.ugt %{}, %{}\n", PROVEN_ARG((unsigned)over), PROVEN_ARG((unsigned)w.depth), PROVEN_ARG((unsigned)max));
        low_fpf(out, "  ${} = trapif %{}, ${} code=3\n", PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)over), PROVEN_ARG((unsigned)w.state));
        w.state = ns;
    }
    bool local_slice = false;   /* 매개변수가 아닌 슬라이스 지역의 첫 주소 — 읽기 전에 늘 쓰지만 값은 있어야 한다 */
    for (uint32_t v = (uint32_t)d->nparams; v < LOW_LIVE_STACK0; v++) local_slice = local_slice || w.kind[v];
    uint32_t nowhere = 0;
    if (local_slice) {
        const uint32_t ns = w.next++;
        nowhere = w.next++;
        low_fpf(out, "  %{}: ptr, ${} = slot ${} size=8 align=8\n", PROVEN_ARG((unsigned)nowhere), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)w.state));
        w.state = ns;
    }
    for (uint32_t v = 0; v < l->nvars; v++) w.val[v] = v < LOW_LIVE_STACK0 && gir_is_struct((int)w.kind[v]) ? nowhere : w.zero, w.val[l->nvars + v] = nowhere;   /* 매개변수가 아닌 지역은 0 으로 시작 */
    for (uint32_t q = 0; q < d->nparams; q++) {
        w.val[q] = len[q];
        if (gir_is_slice((int)pk[q])) w.val[l->nvars + q] = ptr[q];
    }

    for (uint32_t i = 0; i < s->n; i++) {
        const low_stok *t = &s->tok[i];
        switch ((low_stok_kind)t->kind) {
        case LOW_S_BLOCK: case LOW_S_CONT: case LOW_S_LOOP: case LOW_S_IF: case LOW_S_SWITCH: case LOW_S_CASE: case LOW_S_DEFAULT: {
            gir_rgn *r = &rg[nr++];
            r->kind = t->kind;
            r->at = t->a;
            r->target = t->kind == LOW_S_BLOCK || t->kind == LOW_S_CONT ? t->a : t->kind == LOW_S_LOOP ? t->b : LOW_CFG_NONE;
            r->saved = (uint32_t *)low_alloc(vsz);
            if (!r->saved) { why = "out of memory"; nr--; goto done; }
            if (t->kind == LOW_S_IF) {
                uint32_t c = w.next++, v = w.top;
                gir_pad(&w);
                low_fpf(out, "%{}: i1 = icmp.ne %{}, %{}\n", PROVEN_ARG((unsigned)c), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w.zero));
                memcpy(r->saved, w.val, vsz); r->saved_state = w.state;
                gir_pad(&w);
                low_fpf(out, "if %{} {{\n", PROVEN_ARG((unsigned)c));
            } else {
                memcpy(r->saved, w.val, vsz); r->saved_state = w.state;
                if (t->kind == LOW_S_SWITCH) {
                    gir_pad(&w);
                    low_fpf(out, "switch %{} {{\n", PROVEN_ARG((unsigned)w.top));
                } else if (t->kind == LOW_S_CASE) {
                    gir_pad(&w);
                    low_fpf(out, "case {} {{\n", PROVEN_ARG((unsigned)t->a));
                } else if (t->kind == LOW_S_DEFAULT) {
                    gir_pad(&w); low_puts(out, "default {\n");
                } else if (t->kind == LOW_S_LOOP) {
                    /* 매개변수는 머리에서 살아 있는 것, 첫 값은 지금의 것. 결과는 나가는 자리에서 살아 있는 것. */
                    gir_pad(&w);
                    if (t->b != LOW_CFG_NONE) { r->res = gir_results(&w, t->b); low_puts(out, " = "); }
                    low_puts(out, "loop (");
                    for (uint32_t v = 0; v < l->nvars; v++)
                        if (gir_live(&w, t->a, v)) {
                            low_fpf(out, "%{}: {} = %{}, ", PROVEN_ARG((unsigned)w.next), proven_arg_cstr(gir_vty(&w, v)), PROVEN_ARG((unsigned)w.val[v]));
                            w.val[v] = w.next++;
                            if (gir_ispair(&w, v)) {
                                low_fpf(out, "%{}: {} = %{}, ", PROVEN_ARG((unsigned)w.next), proven_arg_cstr(gir_v2ty(&w, v)), PROVEN_ARG((unsigned)w.val[l->nvars + v]));
                                w.val[l->nvars + v] = w.next++;
                            }
                        }
                    low_fpf(out, "${} = ${}) {{\n", PROVEN_ARG((unsigned)w.next), PROVEN_ARG((unsigned)w.state));
                    w.state = w.next++;   /* `saved` 는 루프를 열기 **전** 것 그대로다 — 출구 없는 루프 뒤(`trap`)가 안쪽 이름을 쓰면 안 된다 */
                } else {
                    gir_pad(&w);
                    r->res = gir_results(&w, t->a);
                    low_puts(out, " = block {\n");
                }
            }
            w.indent++;
            break;
        }
        case LOW_S_ELSE:
            w.indent--;
            memcpy(w.val, rg[nr - 1].saved, vsz); w.state = rg[nr - 1].saved_state;
            gir_pad(&w); low_puts(out, "} else {\n");
            w.indent++;
            break;
        case LOW_S_END: {
            gir_rgn *r = &rg[--nr];
            w.indent--;
            gir_pad(&w); low_puts(out, "}\n");
            /* 영역 안에서 지은 값은 밖에서 못 본다 — 열 때의 표로 돌리고, 결과가 있으면 그 이름을 덮는다. */
            memcpy(w.val, r->saved, vsz); w.state = r->saved_state;
            if ((r->kind == LOW_S_BLOCK || r->kind == LOW_S_CONT || r->kind == LOW_S_LOOP) && r->target != LOW_CFG_NONE)
                gir_bind(&w, r->target, r->res);
            low_free(r->saved);
            break;
        }
        case LOW_S_CODE: gir_code(&w, t->a); break;
        case LOW_S_EXIT:
            gir_pad(&w);
            if (t->b) { low_fpf(out, "exit {}", PROVEN_ARG((unsigned)t->b)); gir_pass(&w, t->a, true); }
            else { low_puts(out, "yield"); gir_pass(&w, t->a, false); }
            low_putc(out, '\n');
            break;
        case LOW_S_YIELD: gir_pad(&w); low_puts(out, "yield\n"); break;
        case LOW_S_NEXT: {      /* t->a = 루프 머리 — cont 블록의 결과가 곧 다음 바퀴의 값이다 */
            gir_pad(&w); low_puts(out, "next"); gir_pass(&w, t->a, false); low_putc(out, '\n');
            break;
        }
        case LOW_S_RETURN:
            gir_pad(&w);
            low_puts(out, "return ");
            if (w.ret_opt) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)w.top2));
            low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)w.top));
            if (w.ret_osl) low_fpf(out, "%{}, ", PROVEN_ARG((unsigned)w.top2));
            low_fpf(out, "${}\n", PROVEN_ARG((unsigned)w.state));
            break;
        case LOW_S_HALT: case LOW_S_UNREACHABLE:
            gir_pad(&w);
            low_fpf(out, "trap ${} code={}\n", PROVEN_ARG((unsigned)w.state), PROVEN_ARG(t->kind == LOW_S_HALT && d->code[w.g->blocks[t->a].end - 1].w == IRW_PANIC ? 12u : 2u));   /* `panic` · 끝을 지남 */
            break;
        }
    }
    low_puts(out, "}\n");
    why = w.bad;
done:
    while (nr) low_free(rg[--nr].saved);
    low_free(rg); low_free(w.val); low_free(w.sk);
    return why;
}

/* 머리(타입)로 op 하나를 본다 — 부르는 쪽이 매개변수의 꼴을 알아야 해서 몸보다 먼저 전부 본다. */
static const char *gir_head(const low_parse_result_t *pr, const low_ir_t *ir, proven_size_t di, gir_op *o) {
    const low_ir_def_t *d = &ir->defs[di];
    if (d->bulk_id >= 0 || d->par_wrap || d->is_actor || d->is_test || !d->lowered || !d->code) return "not a plain op of the stack IR";
    const low_cst_t *f = gir_form(pr, d);
    if (!f) return "a header this stage cannot tell apart or find";
    low_op_header_t h = low_op_header(f);
    if (h.np != d->nparams || h.too_many) return "parameters the header does not spell";
    for (proven_size_t q = 0; q < h.np; q++) {
        if (gir_scalar(f, h.p[q].ts, h.p[q].te)) continue;
        if (q < LOW_MAX_PARAMS && ((d->param_cap >> q) & 1u)) continue;   /* 권한은 값이 아니다 — 0 을 넘긴다(C 뒤끝의 런처와 같다) */
        if (q < LOW_MAX_PARAMS && ((d->param_struct >> q) & 1u) && !((d->param_slice >> q) & 1u) && h.p[q].te == h.p[q].ts + 1 && !h.p[q].is_mut) {
            const proven_size_t si = d->param_sidx[q];
            if (gir_struct_ok(ir, si) && h.p[q].ts < f->nkids && f->kids[h.p[q].ts]->kind == LOW_CST_ATOM &&
                proven_u8str_view_eq(f->kids[h.p[q].ts]->tok.lex, ir->structs[si].name)) { o->pk[q] = (uint32_t)GIR_ST(si); continue; }
        }
        const int k = q < LOW_MAX_PARAMS && ((d->param_slice >> q) & 1u) && !d->param_selem[q] && !d->param_rowb[q] && !((d->param_sflt >> q) & 1u)
                      ? gir_slice_head(pr, f, h.p[q].ts, h.p[q].te) : 0;
        if (!k) return "a parameter that is not an integer, a bool, a slice of those or a plain struct";
        o->pk[q] = (uint32_t)k;
    }
    if (d->is_extern) {
        o->twice = true;          /* 감싸는 op 은 `이름$번호` — C 함수의 이름(`@이름`)과 겹치지 않는다 */
        return gir_extern_head(d, o);
    }
    if (h.out_e > h.out_s + 2 && h.out_s < f->nkids && f->kids[h.out_s]->kind == LOW_CST_ATOM && f->kids[h.out_s]->tok.lex.size == 6 &&
        !memcmp(f->kids[h.out_s]->tok.lex.ptr, "option", 6) && gir_slice_head(pr, f, h.out_s + 1, h.out_e)) {
        o->ret_osl = gir_slice_head(pr, f, h.out_s + 1, h.out_e);
        return NULL;
    }
    if (!gir_scalar(f, h.out_s, h.out_e)) {
        if (!gir_opt_head(f, h.out_s, h.out_e)) return "a result that is not an integer, a bool, or an option or result of one";
        o->ret_opt = true;
    }
    return NULL;
}

/* 지역마다 꼴을 정한다 — 블록을 바뀜이 없을 때까지 흉내 낸다. 슬라이스는 가지를 건너 스택에 남지 않아야 한다. */
static const char *gir_kinds(const gir_unit *u, proven_size_t di) {
    gir_op *o = &u->op[di];
    const low_ir_def_t *d = &u->ir->defs[di];
    const uint32_t depth = o->l.nvars - LOW_LIVE_STACK0 + 1;
    int var[LOW_LIVE_STACK0];
    int *st = (int *)low_zalloc((size_t)depth, sizeof *st);
    const char *why = NULL;
    if (!st) return "out of memory";
    for (uint32_t v = 0; v < LOW_LIVE_STACK0; v++) var[v] = v < d->nparams ? (v < LOW_MAX_PARAMS ? (int)o->pk[v] : 0) : -1;
    for (bool moved = true, last = false; !why && (moved || !last); ) {
        last = !moved;          /* 바뀜이 없는 바퀴를 한 번 더 — 그때는 모르는 것 없이 잰다 */
        moved = false;
        for (uint32_t b = 0; !why && b < o->g.nblocks; b++) {
            uint32_t sp = o->l.depth[b];
            for (uint32_t i = 0; i < sp; i++) st[i] = 0;
            for (uint32_t pc = o->g.blocks[b].first; !why && pc < o->g.blocks[b].end; pc++) {
                const low_ir_ins_t *in = &d->code[pc];
                uint32_t pop = 0;
                int push = -2;          /* -2 = 내놓지 않는다 */
                switch (in->w) {
                case IRW_LOAD:  push = var[in->a]; break;
                case IRW_STORE: {
                    const int k = st[--sp];
                    if (k == -1) break;
                    if (var[in->a] == -1) { var[in->a] = k; moved = true; }
                    else if (var[in->a] != k) why = "a local that holds two kinds of value";
                    break;
                }
                case IRW_CONST: push = 0; break;
                case IRW_STR:
                    if ((proven_size_t)in->a >= u->ir->nstrs || (u->ir->strew && u->ir->strew[in->a] > 1) || (u->ir->strrel && u->ir->strrel[in->a]))
                        why = "a wide string literal or a constant that holds addresses";
                    push = GIR_K(1, 0); break;
                case IRW_ARGC: case IRW_EXTERN: push = 0; break;
                case IRW_ARGV: case IRW_ALLOCB: pop = 1; push = GIR_OSL(GIR_K(1, 0)); break;
                case IRW_WRITE:
                    if (last && (!gir_is_slice(st[sp - 1]) || GIR_KSZ(st[sp - 1]) != 1 || st[sp - 2] != 0)) why = "a write of something this stage does not carry as bytes";
                    pop = 2; push = 0; break;
                case IRW_WRAP_NONE: push = o->ret_osl ? GIR_OSL(o->ret_osl) : GIR_OPT; break;
                case IRW_WRAP_ERR: push = GIR_OPT; break;
                case IRW_WRAP_SOME:
                    if (o->ret_osl) {
                        if (last && st[sp - 1] != o->ret_osl) why = "a result of another kind than the header says";
                        pop = 1; push = GIR_OSL(o->ret_osl); break;
                    }
                    /* fallthrough */
                case IRW_WRAP_OK:
                    if (last && st[sp - 1] != 0) why = "an option or a result of something that is not an integer or bool";
                    pop = 1; push = GIR_OPT; break;
                case IRW_ISSOME: case IRW_SOMEVAL:
                    if (gir_is_osl(st[sp - 1])) { pop = 1; push = in->w == IRW_SOMEVAL ? st[sp - 1] & 0x3f : 0; break; }
                    if (st[sp - 1] == -1 && in->w == IRW_SOMEVAL) { pop = 1; push = -1; break; }
                    if (last && !gir_is_opt(st[sp - 1])) why = "an option or result word on something this stage does not carry as one";
                    pop = 1; push = 0; break;
                case IRW_ISOK: case IRW_ISERR: case IRW_OKVAL: case IRW_ERRVAL: case IRW_TRY:
                    if (last && !gir_is_opt(st[sp - 1])) why = "an option or result word on something this stage does not carry as one";
                    pop = 1; push = 0; break;
                case IRW_ELSE_NONE: case IRW_ELSE_ERR:
                    if (last && !gir_is_opt(st[sp - 1])) why = "an option or result word on something this stage does not carry as one";
                    pop = 1; push = GIR_OPT; break;
                case IRW_HASVAL:
                    if (last && !gir_is_opt(st[sp - 1])) why = "an option or result word on something this stage does not carry as one";
                    pop = 1; push = 0; break;
                case IRW_VALOR:     /* 둘째는 기본값이거나, `has.value` 뒤의 같은 option(그 갈래에서는 안 쓰인다) */
                    if (last && (!gir_is_opt(st[sp - 2]) || (st[sp - 1] != 0 && !gir_is_opt(st[sp - 1])))) why = "a `value_or` this stage does not carry";
                    pop = 2; push = 0; break;
                case IRW_DROP:  sp--; break;
                case IRW_PANIC: case IRW_BR: break;
                case IRW_RET:
                    if (last && st[sp - 1] != (o->ret_osl ? GIR_OSL(o->ret_osl) : o->ret_opt ? GIR_OPT : 0)) why = "a result of another kind than the header says";
                    pop = 1; break;
                case IRW_BRZ: case IRW_SWITCH: case IRW_ASSERT: pop = 1; break;
                case IRW_NOT: case IRW_BNOT: case IRW_CAST: pop = 1; push = 0; break;
                case IRW_LEN:
                    if (last && !gir_is_slice(st[sp - 1])) why = "a length of something this stage does not carry as a slice";
                    pop = 0; st[sp - 1] = st[sp - 1] > 0 ? 0 : st[sp - 1]; break;
                case IRW_VARRAY: {       /* 진입의 타입 보기만: 꼴이 이미 같아야 한다 */
                    const int k = st[sp - 1];
                    const int want = (int)(in->a & 0xff) | ((in->a & IR_SGN_BIT) ? 16 : 0);
                    if ((in->a & (IR_FLT_BIT | IR_STRUCT_BIT | IR_ROW_BIT)) || (k != -1 && k != want) || (last && k == -1)) why = "a typed view of bytes";
                    break;
                }
                case IRW_INDEX:
                    if (last && !gir_is_slice(st[sp - 2])) why = "an element of something this stage does not carry as a slice";
                    pop = 2; push = 0; break;
                case IRW_ISTORE:
                    if (last && !gir_is_slice(st[sp - 3])) why = "an element store into something this stage does not carry as a slice";
                    pop = 3; break;
                case IRW_SUBSLICE: {
                    const int k = st[sp - 3];
                    if (last && !gir_is_slice(k)) why = "a part of something this stage does not carry as a slice";
                    pop = 3; push = k; break;
                }
                case IRW_FIELD: {
                    const int k = st[sp - 1];
                    pop = 1; push = -1;
                    if (gir_is_struct(k)) {
                        const low_ir_sfield_t *f = gir_field(u->ir, (proven_size_t)(k - 0x100), u->ir->fields[in->a]);
                        if (f) push = f->sidx >= 0 ? GIR_ST(f->sidx) : 0;
                        else why = "a field this stage cannot read";
                    } else if (last) why = "a field of something this stage does not carry as a struct";
                    break;
                }
                case IRW_CALL: {
                    const proven_size_t c = IR_CALL_IDX(in->a);
                    const low_ir_def_t *t = &u->ir->defs[c];
                    for (proven_size_t q = 0; last && !why && q < t->nparams; q++)
                        if (st[sp - t->nparams + q] != (q < LOW_MAX_PARAMS ? (int)u->op[c].pk[q] : 0)) why = "an argument of another kind than the parameter";
                    pop = (uint32_t)t->nparams; push = u->op[c].ret_osl ? GIR_OSL(u->op[c].ret_osl) : u->op[c].ret_opt ? GIR_OPT : 0; break;
                }
                default:                                /* 두 값을 받아 하나를 내는 낱말 */
                    if (last && in->w != IRW_XCHK && (st[sp - 1] > 0 || st[sp - 2] > 0)) why = "a slice, a struct, an option or a result used as a plain value";
                    pop = 2; push = 0; break;
                }
                /* 슬라이스를 값처럼 쓰는 자리 */
                if (!why && (in->w == IRW_BRZ || in->w == IRW_SWITCH || in->w == IRW_ASSERT) && st[sp - 1] > 0)
                    why = "a slice, a struct, an option or a result used as a plain value";
                sp -= pop;
                if (push != -2) st[sp++] = push;
            }
            for (uint32_t i = 0; !why && i < sp; i++) if (st[i] > 0) why = "a slice or a struct held on the stack across a branch";
        }
    }
    if (!why) for (uint32_t v = 0; v < LOW_LIVE_STACK0; v++) o->kind[v] = (uint32_t)(var[v] > 0 ? var[v] : 0);
    low_free(st);
    return why;
}

/* 몸(낱말 · 분석)으로 op 하나를 본다. 부름의 대상은 여기서 보지 않는다. */
static const char *gir_look(const gir_unit *u, proven_size_t di) {
    const low_ir_t *ir = u->ir;
    const low_ir_def_t *d = &ir->defs[di];
    gir_op *o = &u->op[di];
    if (!low_cfg_build(d->code, d->ncode, &o->g)) return o->g.error;
    /* 닿는 명령만 본다 — 몸 끝의 덧붙인 `ret` 같은 것은 블록이 아니다 */
    for (uint32_t b = 0; b < o->g.nblocks; b++)
        for (uint32_t pc = o->g.blocks[b].first; pc < o->g.blocks[b].end; pc++) {
            const char *why = gir_word(&d->code[pc]);
            if (why) return why;
        }
    if (!low_live_build(ir, d, &o->g, &o->l)) return o->l.error;
    if (o->l.skip) return o->l.skip;
    if (!low_struct_build(d->code, &o->g, &o->s)) return o->s.error;
    return NULL;
}

/* 못 내는 것을 부르면 못 낸다 — 더 빠질 것이 없을 때까지. */
static void gir_close_calls(const gir_unit *u) {
    for (bool moved = true; moved; ) {
        moved = false;
        for (proven_size_t i = 0; i < u->ir->ndefs; i++) {
            gir_op *o = &u->op[i];
            const low_ir_def_t *d = &u->ir->defs[i];
            for (uint32_t b = 0; !o->why && b < o->g.nblocks; b++)
                for (uint32_t pc = o->g.blocks[b].first; !o->why && pc < o->g.blocks[b].end; pc++) {
                    /* 가변인자 C 함수는 `IRW_CALL` 이 아니라 **부르는 자리**에서 `IRW_EXTERN` 을 바로 낸다. 받지 않는다 — 여기서 안 막으면
                     * 부르는 쪽의 입력을 C 함수의 인자로 넘긴다(2026-12-27 ASan 이 찾았다). */
                    if (d->code[pc].w == IRW_EXTERN && !d->is_extern) { o->why = "calls a variadic C function"; moved = true; continue; }
                    if (d->code[pc].w != IRW_CALL) continue;
                    const proven_size_t c = IR_CALL_IDX(d->code[pc].a);
                    if (c >= u->ir->ndefs || u->op[c].why) { o->why = "calls an op outside this stage"; moved = true; }
                }
        }
    }
}

/* C 뒤끝의 `cbe_mark_depth` 와 같은 그래프(부름 · 같은 심볼)에 같은 셈. 모자라면 모두 센다 — 답은 같다. */
static void gir_mark_depth(const gir_unit *u) {
    const low_ir_t *ir = u->ir;
    const size_t n = ir->ndefs;
    size_t ne = 0;
    for (size_t i = 0; i < n; i++)
        for (proven_size_t k = 0; k < ir->defs[i].ncode; k++) ne += ir->defs[i].code[k].w == IRW_CALL;
    size_t *off = (size_t *)low_alloc((n + 1) * sizeof *off), *dst = (size_t *)low_alloc((ne ? ne : 1) * sizeof *dst);
    size_t *canon = (size_t *)low_alloc((n ? n : 1) * sizeof *canon);
    if (!off || !dst || !canon) {
        for (size_t i = 0; i < n; i++) u->depth[i] = true;
    } else {
        size_t m = 0;
        for (size_t i = 0; i < n; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            off[i] = m;
            for (proven_size_t k = 0; k < d->ncode; k++) {
                if (d->code[k].w != IRW_CALL) continue;
                const size_t c = IR_CALL_IDX(d->code[k].a);
                if (c >= n) u->depth[i] = true; else dst[m++] = c;
            }
            const low_ir_def_t *cd = (const low_ir_def_t *)d->canon_of;
            canon[i] = cd ? (size_t)(cd - ir->defs) : (size_t)-1;
        }
        off[n] = m;
        (void)low_depth_solve(n, off, dst, canon, u->depth);
    }
    low_free(off); low_free(dst); low_free(canon);
}

/* 같은 이름이 둘 이상인 op 표시 — 이름순으로 줄 세워 이웃을 본다. */
typedef struct { proven_u8str_view_t name; proven_size_t i; } gir_name;
static int gir_name_cmp(const void *a, const void *b) {
    const proven_u8str_view_t x = ((const gir_name *)a)->name, y = ((const gir_name *)b)->name;
    const int c = memcmp(x.ptr, y.ptr, x.size < y.size ? x.size : y.size);
    return c ? c : (x.size > y.size) - (x.size < y.size);
}

static void gir_hex_data(low_out_t *out, const char *name, proven_size_t no, const proven_byte_t *b, size_t n) {
    low_fpf(out, "data @lw${}{} x\"", proven_arg_cstr(name), PROVEN_ARG((size_t)no));
    for (size_t i = 0; i < n; i++) { low_putc(out, "0123456789abcdef"[b[i] >> 4]); low_putc(out, "0123456789abcdef"[b[i] & 15]); }
    if (!n) low_puts(out, "00");
    low_puts(out, "\" align=1\n");
}

/* 낸 몸이 쓴 실행 때 조각만 덧붙인다. C 뒤끝의 런타임과 같은 뜻: 쓸 수 있는 것은 1 · 2 번 통로뿐이고(그 밖은 멈춘다),
 * 인자는 0 부터이며 없는 자리는 none, 고정 창(`cap allocator`)은 LOW_FIXED_BYTES 를 넘기면 none. */
static void gir_runtime(const gir_unit *u, low_out_t *out) {
    const gir_rt *rt = u->rt;
    for (proven_size_t i = 0; i < u->ir->nstrs; i++)
        if (rt->str[i]) gir_hex_data(out, "s", i, u->ir->strs[i].ptr, u->ir->strs[i].size);
    if (rt->write) low_puts(out, "\nextern @write(i32, ptr, i64, st) -> (i64, st)\n");
    if (rt->argc) low_puts(out, "\ndata @lw$argc x\"0000000000000000\" align=8\ndata @lw$argv x\"0000000000000000\" align=8\n");
    if (rt->strlen_) low_puts(out, "extern @strlen(ptr, st) -> (i64, st)\n");
    if (rt->lwarg)
        low_puts(out, "\nfunc @lw$arg(%0: i64, $1) -> (i64, ptr, st) {\n"
                      "  %2: ptr = symaddr @lw$argc\n  %3: i64, $4 = load %2, $1 align=8\n  %5: i1 = icmp.uge %0, %3\n"
                      "  if %5 {\n    %6: i64 = const -1\n    return %6, %2, $4\n  } else {\n    yield\n  }\n"
                      "  %7: ptr = symaddr @lw$argv\n  %8: ptr, $9 = load %7, $4 align=8\n  %10: i64 = const 8\n"
                      "  %11: i64 = mul %0, %10\n  %12: ptr = ptradd %8, %11\n  %13: ptr, $14 = load %12, $9 align=8\n"
                      "  %15: i64, $16 = call @strlen(%13, $14)\n  return %15, %13, $16\n}\n");
    if (rt->cffi)      /* C 함수가 stdio 에 모아 둔 글이 뒤에 나오지 않게 쓰기 전에 내보낸다(C 뒤끝은 같은 버퍼를 쓴다) */
        low_puts(out, "\ndata @lw$null x\"0000000000000000\" align=8\nextern @fflush(ptr, st) -> (i32, st)\n"
                      "\nfunc @lw$flush($0) -> (st) {\n  %1: ptr = symaddr @lw$null\n  %2: ptr, $3 = load %1, $0 align=8\n"
                      "  %4: i32, $5 = call @fflush(%2, $3)\n  return $5\n}\n");
    if (rt->lwwrite)      /* fwrite 처럼 다 나갈 때까지 — 오류면 그때까지 나간 수 */
        low_puts(out, "\nfunc @lw$write(%0: i64, %1: ptr, %2: i64, $3) -> (i64, st) {\n"
                      "  %4: i64 = const 0\n  %5: i64 = const 1\n  %6: i64 = const 2\n"
                      "  %7: i1 = icmp.ne %0, %5\n  %8: i1 = icmp.ne %0, %6\n  %9: i1 = and %7, %8\n  $10 = trapif %9, $3 code=19\n"
                      "  %11: i32 = trunc %0\n"
                      "  %12: i64, $13 = loop (%14: i64 = %4, $15 = $10) {\n"
                      "    %16: i1 = icmp.uge %14, %2\n    if %16 {\n      exit 1, %14, $15\n    } else {\n      yield\n    }\n"
                      "    %17: ptr = ptradd %1, %14\n    %18: i64 = sub %2, %14\n"
                      "    %19: i64, $20 = call @write(%11, %17, %18, $15)\n"
                      "    %21: i1 = icmp.sle %19, %4\n    if %21 {\n      exit 1, %14, $20\n    } else {\n      yield\n    }\n"
                      "    %22: i64 = add %14, %19\n    next %22, $20\n  }\n"
                      "  return %12, $13\n}\n");
    if (rt->alloc0)
        /* `calloc` 이 NULL 인지는 메모리를 거쳐 수로 읽어 잰다 — G-IR 에는 빈 포인터 상수도, 포인터를 수로 바꾸는 낱말도 없다 */
        low_puts(out, "\nextern @calloc(i64, i64, st) -> (ptr, st)\n"
                      "\nfunc @lw$calloc(%0: i64, $1) -> (ptr, i64, st) {\n"
                      "  %2: i64 = const 1\n  %3: i64 = or %0, %2\n  %4: ptr, $5 = call @calloc(%3, %2, $1)\n"
                      "  %6: ptr, $7 = slot $5 size=8 align=8\n  $8 = store %6, %4, $7 align=8\n  %9: i64, $10 = load %6, $8 align=8\n"
                      "  return %4, %9, $10\n}\n");
    if (rt->alloc0) {
        low_puts(out, "data @lw$used x\"0000000000000000\" align=8\n\nfunc @lw$fixed(%0: i64, $1) -> (i64, ptr, st) {\n"
                      "  %2: ptr = symaddr @lw$used\n  %3: i64, $4 = load %2, $1 align=8\n");
        low_fpf(out, "  %5: i64 = const {}\n", PROVEN_ARG((unsigned)LOW_FIXED_BYTES));
        low_puts(out, "  %6: i64 = sub %5, %3\n  %7: i1 = icmp.ugt %0, %6\n"
                      "  if %7 {\n    %8: i64 = const -1\n    return %8, %2, $4\n  } else {\n    yield\n  }\n"
                      "  %11: ptr, %13: i64, $12 = call @lw$calloc(%0, $4)\n  %14: i64 = const 0\n  %15: i1 = icmp.eq %13, %14\n"
                      "  if %15 {\n    %16: i64 = const -1\n    return %16, %2, $12\n  } else {\n    yield\n  }\n"
                      "  %17: i64 = add %3, %0\n  $18 = store %2, %17, $12 align=8\n  return %0, %11, $18\n}\n");
    }
}

/* `export` 한 C 모양의 `@main` — 종료 코드의 규칙은 C 뒤끝의 런처와 같다(RFC-0030 D3): 정수는 그 값의 아래 8 비트,
 * `result` 는 ok 0 · error 는 (번호 + 1) & 0xff(0 이면 255)와 표준 오류의 한 줄. */
static void gir_program_main(const gir_unit *u, proven_size_t di, low_out_t *out) {
    const low_ir_t *ir = u->ir;
    const low_ir_def_t *d = &ir->defs[di];
    const gir_op *o = &u->op[di];
    const proven_size_t ne = o->ret_opt ? ir->nerrs : 0;
    if (ne && !u->rt->write) low_puts(out, "\nextern @write(i32, ptr, i64, st) -> (i64, st)\n");
    for (proven_size_t e = 0; e < ne; e++) {
        char msg[64];
        low_bfmt(msg, sizeof msg, "exit: error variant {}\n", PROVEN_ARG((size_t)e));
        gir_hex_data(out, "err", e, (const proven_byte_t *)msg, strlen(msg));
    }
    low_puts(out, "\nfunc @main(%0: i32, %1: ptr, $2) -> (i32, st) export {\n");
    unsigned v = 3, s = 2;
    if (u->rt->argc) {        /* 프로그램 이름을 뺀 수와 첫 인자의 자리 */
        low_puts(out, "  %3: i64 = sext %0\n  %4: i64 = const 1\n  %5: i64 = sub %3, %4\n  %6: ptr = symaddr @lw$argc\n"
                      "  $7 = store %6, %5, $2 align=8\n  %8: i64 = const 8\n  %9: ptr = ptradd %1, %8\n  %10: ptr = symaddr @lw$argv\n"
                      "  $11 = store %10, %9, $7 align=8\n");
        v = 12; s = 11;
    }
    const unsigned zero = v;
    if (d->nparams) low_fpf(out, "  %{}: i64 = const 0\n", PROVEN_ARG(v++));
    const unsigned tag = o->ret_opt ? v++ : 0, r = v++, after = v++;
    low_puts(out, "  ");
    if (o->ret_opt) low_fpf(out, "%{}: i64, ", PROVEN_ARG(tag));
    low_fpf(out, "%{}: i64, ${} = call ", PROVEN_ARG(r), PROVEN_ARG(after));
    gir_symbol(out, d->name, di, o->twice, "");
    low_putc(out, '(');
    for (proven_size_t q = 0; q < d->nparams; q++) low_fpf(out, "%{}, ", PROVEN_ARG(zero));    /* 매개변수는 권한뿐이다(E-ENTRY-PARAMS) */
    low_fpf(out, "${})\n", PROVEN_ARG(s));
    s = after;
    if (ne && u->rt->cffi) {      /* 오류 한 줄은 C 가 모아 둔 글 뒤에 */
        low_fpf(out, "  ${} = call @lw$flush(${})\n", PROVEN_ARG(v), PROVEN_ARG(s));
        s = v++;
    }
    if (!o->ret_opt) {
        low_fpf(out, "  %{}: i32 = trunc %{}\n  return %{}, ${}\n}}\n", PROVEN_ARG(v), PROVEN_ARG(r), PROVEN_ARG(v), PROVEN_ARG(s));
        return;
    }
    if (ne) {
        const unsigned four = v++, is = v++;
        low_fpf(out, "  %{}: i64 = const 4\n  %{}: i1 = icmp.eq %{}, %{}\n  if %{} {{\n", PROVEN_ARG(four), PROVEN_ARG(is), PROVEN_ARG(tag), PROVEN_ARG(four), PROVEN_ARG(is));
        for (proven_size_t e = 0; e < ne; e++) {
            const unsigned k = v, hit = v + 1, p = v + 2, n = v + 3, fd = v + 4, wr = v + 5, c = v + 6, ws = v + 7;
            v += 8;
            unsigned code = (unsigned)((e + 1) & 0xff);
            if (!code) code = 255;
            char msg[64];
            low_bfmt(msg, sizeof msg, "exit: error variant {}\n", PROVEN_ARG((size_t)e));
            low_fpf(out, "    %{}: i64 = const {}\n    %{}: i1 = icmp.eq %{}, %{}\n", PROVEN_ARG(k), PROVEN_ARG((size_t)e), PROVEN_ARG(hit), PROVEN_ARG(r), PROVEN_ARG(k));
            low_fpf(out, "    if %{} {{\n      %{}: ptr = symaddr @lw$err{}\n", PROVEN_ARG(hit), PROVEN_ARG(p), PROVEN_ARG((size_t)e));
            low_fpf(out, "      %{}: i64 = const {}\n      %{}: i32 = const 2\n", PROVEN_ARG(n), PROVEN_ARG(strlen(msg)), PROVEN_ARG(fd));
            low_fpf(out, "      %{}: i64, ${} = call @write(%{}, %{}, %{}, ${})\n", PROVEN_ARG(wr), PROVEN_ARG(ws), PROVEN_ARG(fd), PROVEN_ARG(p), PROVEN_ARG(n), PROVEN_ARG(s));
            low_fpf(out, "      %{}: i32 = const {}\n      return %{}, ${}\n    }} else {{\n      yield\n    }}\n",
                    PROVEN_ARG(c), PROVEN_ARG(code), PROVEN_ARG(c), PROVEN_ARG(ws));
        }
        low_fpf(out, "    %{}: i32 = const 255\n    return %{}, ${}\n  }} else {{\n    yield\n  }}\n", PROVEN_ARG(v), PROVEN_ARG(v), PROVEN_ARG(s));
        v++;
    }
    low_fpf(out, "  %{}: i32 = const 0\n  return %{}, ${}\n}}\n", PROVEN_ARG(v), PROVEN_ARG(v), PROVEN_ARG(s));
}

int low_gir_emit(const low_parse_result_t *pr, const low_ir_t *ir, low_out_t *out, bool program) {
    int emitted = 0;
    proven_size_t entry = ir->ndefs;
    g_gir_entry_name = NULL;
    if (program) {
        for (proven_size_t i = 0; i < ir->ndefs; i++)      /* C 뒤끝과 같은 고르기 */
            if (ir->defs[i].lowered && !ir->defs[i].is_test && ir->defs[i].name.size == 4 && !memcmp(ir->defs[i].name.ptr, "main", 4)) entry = i;
        if (entry == ir->ndefs) { low_fpf(low_stderr(), "lowentc: no `main` — a program needs an entry op\n"); return -1; }
        g_gir_entry_name = ir->defs[entry].name.ptr;
    }
    low_puts(out, "gir 1 ptrbits=64\ntrap 1 \"integer overflow at the declared width\" exit=70\ntrap 2 \"unreachable\" exit=70\n"
                  "trap 3 \"call depth limit exceeded\" exit=70\n"
                  "trap 4 \"a parameter's TYPE range was violated at the program boundary\" exit=70\n"
                  "trap 5 \"value does not fit the target width\" exit=70\n"
                  "trap 6 \"divide by zero\" exit=70\ntrap 7 \"modulo by zero\" exit=70\n"
                  "trap 8 \"the shift amount is not smaller than the type's width\" exit=70\n"
                  "trap 9 \"requires violated at entry\" exit=70\ntrap 10 \"ensures violated at exit\" exit=70\n"
                  "trap 11 \"errors clause violated\" exit=70\ntrap 12 \"the program called `panic`\" exit=70\n"
                  "trap 13 \"slice index out of bounds\" exit=70\ntrap 14 \"subslice out of bounds\" exit=70\n"
                  "trap 15 \"two slices overlap where one of them is written\" exit=70\n"
                  "trap 16 \"some_value of none\" exit=70\ntrap 17 \"ok_value of an error\" exit=70\ntrap 18 \"error_value of an ok\" exit=70\n"
                  "trap 19 \"only 1 (stdout) and 2 (stderr) are writable\" exit=70\n");
    for (proven_size_t i = 0; i < ir->nerrs; i++) {     /* 오류 값은 번호다 — 읽는 쪽을 위해 이름을 적어 둔다 */
        low_fpf(out, "; error {} ", PROVEN_ARG((size_t)i));
        low_write(out, ir->errs[i].ptr, ir->errs[i].size);
        low_putc(out, '\n');
    }
    const size_t n = ir->ndefs ? ir->ndefs : 1;
    gir_unit u = { .ir = ir, .op = (gir_op *)low_zalloc(n, sizeof(gir_op)), .depth = (bool *)low_zalloc(n, sizeof(bool)) };
    gir_rt rt = { .str = (bool *)low_zalloc(ir->nstrs ? ir->nstrs : 1, sizeof(bool)) };
    u.rt = &rt;
    gir_name *names = (gir_name *)low_alloc(n * sizeof *names);
    if (!u.op || !u.depth || !names || !rt.str) { low_puts(out, "; skipped *: out of memory\n"); goto done; }
    for (proven_size_t i = 0; i < ir->ndefs; i++) names[i] = (gir_name){ ir->defs[i].name, i };
    qsort(names, ir->ndefs, sizeof *names, gir_name_cmp);
    for (proven_size_t i = 1; i < ir->ndefs; i++)
        if (!gir_name_cmp(&names[i - 1], &names[i])) u.op[names[i - 1].i].twice = u.op[names[i].i].twice = true;
    for (proven_size_t i = 0; i < ir->ndefs; i++) u.op[i].why = gir_head(pr, ir, i, &u.op[i]);
    for (proven_size_t i = 0; i < ir->ndefs; i++) if (!u.op[i].why) u.op[i].why = gir_look(&u, i);
    for (proven_size_t i = 0; i < ir->ndefs; i++)       /* 같은 C 이름의 선언이 갈리면 뒤의 것은 내지 않는다 */
        for (proven_size_t j = 0; ir->defs[i].is_extern && !u.op[i].why && j < i; j++)
            if (ir->defs[j].is_extern && !u.op[j].why && gir_same_name(ir->defs[i].link_name, ir->defs[j].link_name) && !gir_extern_same(&u, j, i))
                u.op[i].why = "a C name declared twice with different signatures";
    gir_close_calls(&u);
    for (proven_size_t i = 0; i < ir->ndefs; i++) {     /* 꼴은 부름의 대상이 정해진 뒤에 */
        if (u.op[i].why) continue;
        u.op[i].kind = (uint32_t *)low_zalloc(LOW_LIVE_STACK0, sizeof(uint32_t));
        u.op[i].why = u.op[i].kind ? gir_kinds(&u, i) : "out of memory";
    }
    gir_close_calls(&u);
    gir_mark_depth(&u);
    for (proven_size_t i = 0; i < ir->ndefs; i++) if (ir->defs[i].is_extern && !u.op[i].why) rt.cffi = true;
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        const char *why = u.op[i].why;
        if (!why) why = gir_func(&u, i, out);
        if (why) {
            low_puts(out, "\n; skipped ");
            low_write(out, ir->defs[i].name.ptr, ir->defs[i].name.size);
            low_fpf(out, ": {}\n", proven_arg_cstr(why));
        } else emitted++;
    }
    if (program) {
        if (u.op[entry].why) {
            for (proven_size_t i = 0; i < ir->ndefs; i++)      /* 까닭의 사슬 — `main` 이 못 서면 못 낸 op 을 모두 말한다 */
                if (u.op[i].why) low_fpf(low_stderr(), "lowentc: skipped {}: {}\n", low_sv((const char *)ir->defs[i].name.ptr, (int)ir->defs[i].name.size), proven_arg_cstr(u.op[i].why));
            low_fpf(low_stderr(), "lowentc: the lowend backend cannot build this `main`: {}\n", proven_arg_cstr(u.op[entry].why));
            emitted = -1;
        }
    }
    gir_extern_decls(&u, out);
    gir_runtime(&u, out);
    if (program && emitted >= 0 && !u.op[entry].why) {
        /* 실행 때 조각이 잇는 C 의 이름과 같은 이름의 op 은 기호가 겹친다 */
        static const char *const taken[] = { "write", "strlen", "calloc" };
        for (proven_size_t i = 0; i < ir->ndefs && emitted >= 0; i++)
            for (size_t k = 0; k < 3; k++)
                if (!u.op[i].why && ir->defs[i].name.size == strlen(taken[k]) && !memcmp(ir->defs[i].name.ptr, taken[k], strlen(taken[k])) &&
                    (k == 0 ? (rt.write || (u.op[entry].ret_opt && ir->nerrs)) : k == 1 ? rt.strlen_ : rt.alloc0)) {
                    low_fpf(low_stderr(), "lowentc: the lowend backend cannot build this `main`: an op is named `{}`, which the runtime takes from C\n", proven_arg_cstr(taken[k]));
                    emitted = -1;
                    break;
                }
        /* C 함수의 이름은 다른 op 의 기호나 실행 때 조각이 잇는 이름과 겹칠 수 없다 */
        for (proven_size_t i = 0; i < ir->ndefs && emitted >= 0; i++) {
            const proven_u8str_view_t c = ir->defs[i].link_name;
            if (!ir->defs[i].is_extern || u.op[i].why) continue;
            const char *why = NULL;
            for (proven_size_t j = 0; j < ir->ndefs && !why; j++)
                if (!ir->defs[j].is_extern && !u.op[j].why && gir_same_name(ir->defs[j].name, c)) why = "an op has the same name";
            if ((rt.write && gir_same_name(c, proven_u8str_view_from_cstr("write"))) || (rt.strlen_ && gir_same_name(c, proven_u8str_view_from_cstr("strlen"))) ||
                (rt.alloc0 && gir_same_name(c, proven_u8str_view_from_cstr("calloc"))) ||
                (rt.cffi && gir_same_name(c, proven_u8str_view_from_cstr("fflush")))) why = "the runtime takes it from C with its own signature";
            if (why) {
                low_fpf(low_stderr(), "lowentc: the lowend backend cannot build this `main`: the C function `{}` cannot be declared — {}\n",
                        low_sv((const char *)c.ptr, (int)c.size), proven_arg_cstr(why));
                emitted = -1;
            }
        }
        if (emitted >= 0) gir_program_main(&u, entry, out);
    }
done:
    g_gir_entry_name = NULL;
    for (proven_size_t i = 0; u.op && i < ir->ndefs; i++) {
        low_struct_free(&u.op[i].s);
        low_live_free(&u.op[i].l);
        low_cfg_free(&u.op[i].g);
        low_free(u.op[i].kind);
    }
    low_free(u.op); low_free(u.depth); low_free(names); low_free(rt.str);
    return emitted;
}
