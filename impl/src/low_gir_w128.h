/* 128 비트 정수(정본 §6.2 (3b)) — G-IR 의 `i128` 값 하나. 뜻은 VM(`vm_w128_step`)과 C 뒤끝의 `lw_wc_*` 와 같다.
 * 평범한 정수 칸이 이 자리에 오면 위 절반은 0 이다(VM 의 `vmv_wv` 와 같다). low_gir.c 가 싣는다. */

/* (위 · 아래 64 비트)가 정해진 수 — 글은 십진수다 */
static uint32_t gir_const128(gir_w *w, unsigned long long hi, unsigned long long lo) {
    uint32_t n[4] = { (uint32_t)(hi >> 32), (uint32_t)hi, (uint32_t)(lo >> 32), (uint32_t)lo };
    char t[48];
    size_t q = sizeof t - 1;
    t[q] = 0;
    do {
        uint64_t rem = 0;
        for (int i = 0; i < 4; i++) { const uint64_t x = rem << 32 | n[i]; n[i] = (uint32_t)(x / 10); rem = x % 10; }
        t[--q] = (char)('0' + (int)rem);
    } while (n[0] | n[1] | n[2] | n[3]);
    gir_pad(w);
    low_fpf(w->out, "%{}: i128 = const {}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(t + q));
    return w->next++;
}
/* 2^(bits-1) 이나 2^bits - 1 같은 끝값 */
static uint32_t gir_hi128(gir_w *w, unsigned bits, bool sg) {
    const unsigned b = sg ? bits - 1 : bits;      /* 남는 1 의 수 */
    return gir_const128(w, b <= 64 ? 0 : b >= 128 ? ~0ull : (1ull << (b - 64)) - 1, b >= 64 ? ~0ull : (1ull << b) - 1);
}
static uint32_t gir_lo128(gir_w *w, unsigned bits, bool sg) {
    if (!sg) return gir_const128(w, 0, 0);
    return bits > 64 ? gir_const128(w, ~0ull << (bits - 65), 0) : gir_const128(w, ~0ull, ~0ull << (bits - 1));
}
/* 스택 자리 i 를 128 비트 값으로 */
static uint32_t gir_w128(gir_w *w, uint32_t i) {
    const uint32_t v = w->val[LOW_LIVE_STACK0 + i];
    return w->sk[i] == GIR_W128 ? v : gir_op1(w, "zext", "i128", v);
}
static uint32_t gir_neg1(gir_w *w, uint32_t v) { return gir_cmp1(w, "slt", v, gir_const128(w, 0, 0)); }

/* 128 비트 낱말의 꼴. 아니면 거짓. */
static bool gir_w128_kind(const low_ir_ins_t *in, const int *st, uint32_t sp, bool last, uint32_t *pop, int *push, const char **why) {
    const bool eq = (in->w == IRW_EQ || in->w == IRW_NE) && sp > 1 && (st[sp - 1] == GIR_W128 || st[sp - 2] == GIR_W128);
    if (!eq && !cbe_is_w128(in)) return false;
    *pop = (uint32_t)gir_pops(in->w);
    switch (in->w) {
    case IRW_CAST: *push = !(in->a & 0xff) ? GIR_FLT : gir_wrapk_if((in->a & 0xff) == 16 ? GIR_W128 : 0, gir_checked(in)); break;
    case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE: *push = 0; break;
    default: *push = gir_wrapk_if(GIR_W128, gir_checked(in)); break;
    }
    for (uint32_t i = 1; last && i <= *pop; i++) {
        const int k = st[sp - i];
        if (k != 0 && k != GIR_W128 && !(k == GIR_FLT && in->w == IRW_CAST && !(in->a & IR_SRC_W128))) *why = "a slice, a struct, an option or a result used as a plain value";
    }
    return true;
}

/* 128 비트가 드는 변환. 원천은 스택 자리 i. 답의 꼴은 `gir_w128_kind` 가 정한 것이다. */
static uint32_t gir_w128_cast(gir_w *w, uint32_t i, proven_i64 meta, uint32_t *tag) {
    const bool isf = w->sk[i] == GIR_FLT, srcw = (meta & IR_SRC_W128) != 0, src_sg = (meta & IR_SRC_SGN) != 0;
    const bool chk = (meta & IR_POL_CHK) != 0, sg = (meta & IR_SGN_BIT) != 0;
    uint32_t v = w->val[LOW_LIVE_STACK0 + i];
    if (!(meta & 0xff)) {
        const bool to32 = (meta & IR_CAST_F32) != 0;
        uint32_t r = gir_op1(w, src_sg ? "itof.s" : "itof.u", to32 ? "f32" : "f64", gir_w128(w, i));
        if (to32) r = gir_op1(w, "fext", "f64", r);
        if (meta & IR_CAST_NARROW) gir_trapif(w, gir_op2(w, "fcmp.oeq", "i1", gir_op1(w, "fabs", "f64", r), gir_fconst(w, HUGE_VAL)), 5);
        return r;
    }
    const unsigned bits = low_cast_bits(meta);
    uint32_t neg = GIR_UNDEF, out = GIR_UNDEF;      /* 음수인가 · 안 드는가 (GIR_UNDEF = 그럴 수 없다) */
    if (isf) {       /* 실수: NaN 과 129 비트 밖은 정책을 묻기 전에 멈춘다 */
        const uint32_t in_ = gir_and1(w, gir_op2(w, "fcmp.olt", "i1", v, gir_fconst(w, ldexp(1.0, 128))), gir_op2(w, "fcmp.oge", "i1", v, gir_fconst(w, -ldexp(1.0, 127))));
        gir_trapif(w, gir_cmp1(w, "eq", gir_wide(w, in_), w->zero), 5);
        neg = gir_op2(w, "fcmp.ole", "i1", v, gir_fconst(w, -1.0));      /* 0 쪽으로 버린 뒤의 부호 */
        const uint32_t r = w->next++, ns = w->next++;
        gir_pad(w);
        low_fpf(w->out, "%{}: i128, ${} = fcvt.u %{}, ${}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)gir_op1(w, "fabs", "f64", v)), PROVEN_ARG((unsigned)w->state));
        w->state = ns;
        const uint32_t z = gir_const128(w, 0, 0);
        v = gir_selty(w, "i128", neg, gir_op2(w, "sub", "i128", z, r), r);
        out = sg ? gir_and1(w, gir_cmp1(w, "eq", gir_wide(w, neg), w->zero), gir_cmp1(w, "slt", v, z)) : neg;      /* 여기까지 온 음수는 언제나 i128 에 든다 */
        if (bits < 128) out = gir_or1(w, out, gir_and1(w, neg, gir_cmp1(w, "slt", v, gir_lo128(w, bits, sg)))), out = gir_or1(w, out, gir_and1(w, gir_cmp1(w, "eq", gir_wide(w, neg), w->zero), gir_cmp1(w, "ugt", v, gir_hi128(w, bits, sg))));
    } else {
        if (srcw) v = gir_w128(w, i);
        else v = gir_op1(w, src_sg ? "sext" : "zext", "i128", v);
        if (!chk && (meta & IR_POL_WRAP)) out = GIR_UNDEF;
        else if (!chk && (meta & IR_POL_PROVEN)) out = GIR_UNDEF;
        else {
            if (src_sg && (!sg || bits < 128)) neg = gir_neg1(w, v);
            if (bits >= 128) out = src_sg ? (sg ? GIR_UNDEF : neg) : sg && srcw ? gir_neg1(w, v) : GIR_UNDEF;
            else {
                out = gir_cmp1(w, src_sg ? "sgt" : "ugt", v, gir_hi128(w, bits, sg));
                if (src_sg) out = gir_or1(w, out, sg ? gir_cmp1(w, "slt", v, gir_lo128(w, bits, sg)) : neg);
            }
        }
    }
    if (chk) *tag = out == GIR_UNDEF ? gir_const(w, 1) : gir_select(w, out, gir_const(w, 2), gir_const(w, 1));
    else if (out != GIR_UNDEF && !(meta & (IR_POL_WRAP | IR_POL_SAT))) gir_trapif(w, out, 5);
    else if (out != GIR_UNDEF && !(meta & IR_POL_WRAP)) {       /* 끝값 */
        const uint32_t hi = gir_hi128(w, bits, sg);
        v = gir_selty(w, "i128", out, neg == GIR_UNDEF ? hi : gir_selty(w, "i128", neg, gir_lo128(w, bits, sg), hi), v);
    }
    if (bits >= 128) return chk && out != GIR_UNDEF ? gir_selty(w, "i128", out, gir_const128(w, 0, 0), v) : v;
    uint32_t r = gir_op1(w, "trunc", "i64", v);
    if (chk && out != GIR_UNDEF) return gir_select(w, out, w->zero, r);
    return (meta & IR_POL_WRAP) ? gir_wrap(w, r, bits, sg) : r;
}

/* 이 낱말이 128 비트의 것이면 내고 참 */
static bool gir_w128_op(gir_w *w, uint32_t first, uint32_t pc, const low_ir_ins_t *in, uint32_t *psp) {
    uint32_t *st = w->val + LOW_LIVE_STACK0, *st2 = st + w->l->nvars, sp = *psp;
    const bool eq = (in->w == IRW_EQ || in->w == IRW_NE) && sp > 1 && (w->sk[sp - 1] == GIR_W128 || w->sk[sp - 2] == GIR_W128);
    if (!eq && !cbe_is_w128(in)) return false;
    const bool sg = (in->a & IR_TY_SIGNED) != 0, chk = gir_checked(in);
    int rk = GIR_W128;
    uint32_t r;
    if (gir_pops(in->w) == 1) {
        const uint32_t x = in->w == IRW_CAST || in->w == IRW_MK128 ? GIR_UNDEF : gir_w128(w, sp - 1);
        switch (in->w) {
        case IRW_MK128:
            if (pc > first && in[-1].w == IRW_CONST) { r = gir_const128(w, (unsigned long long)in->a, (unsigned long long)in[-1].a); break; }
            r = gir_op2(w, "or", "i128", gir_op1(w, "zext", "i128", st[sp - 1]), gir_const128(w, (unsigned long long)in->a, 0));
            break;
        case IRW_CAST:
            r = gir_w128_cast(w, sp - 1, in->a, &st2[sp - 1]);
            rk = !(in->a & 0xff) ? GIR_FLT : gir_wrapk_if((in->a & 0xff) == 16 ? GIR_W128 : 0, chk);
            break;
        case IRW_BITCAST: r = x; break;      /* i128 ↔ u128 — 같은 비트. 벡터에서 오는 것은 `gir_vec_op` 이 먼저 본다 */
        case IRW_NEG:
            gir_trapif(w, gir_cmp1(w, sg ? "eq" : "ne", x, gir_lo128(w, 128, sg)), 1);
            r = gir_op2(w, "sub", "i128", gir_const128(w, 0, 0), x);
            break;
        case IRW_BNOT: r = gir_op2(w, "xor", "i128", x, gir_const128(w, ~0ull, ~0ull)); break;
        default: r = gir_op1(w, in->w == IRW_CLZ ? "clz" : in->w == IRW_CTZ ? "ctz" : in->w == IRW_POPCNT ? "popcnt" : "bswap", "i128", x); break;
        }
        st[sp - 1] = r; w->sk[sp - 1] = (uint32_t)rk;
        return true;
    }
    const bool shift = in->w == IRW_SHL || in->w == IRW_SHR || in->w == IRW_WSHL || in->w == IRW_WSHR || in->w == IRW_ROTL || in->w == IRW_ROTR;
    const uint32_t a = gir_w128(w, sp - 2), b = shift ? (w->sk[sp - 1] == GIR_W128 ? gir_op1(w, "trunc", "i64", st[sp - 1]) : st[sp - 1]) : gir_w128(w, sp - 1);
    sp -= 2;
    if (shift) {        /* 양은 아래 64 비트. lowend 의 시프트는 폭으로 가린다 — `wrap_*` 은 그대로다 */
        if (in->w == IRW_SHL || in->w == IRW_SHR) gir_trapif(w, gir_cmp1(w, "uge", b, gir_const(w, 128)), 8);
        uint32_t n = b;
        if (in->w == IRW_ROTR) { n = w->next++; gir_bin(w, "sub", n, w->zero, b); }
        n = gir_op1(w, "zext", "i128", n);
        r = gir_op2(w, in->w == IRW_SHL || in->w == IRW_WSHL ? "shl" : in->w == IRW_ROTL || in->w == IRW_ROTR ? "rotl" : sg ? "shr.s" : "shr.u", "i128", a, n);
    } else switch (in->w) {
    case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        r = gir_wide(w, gir_cmp1(w, in->w == IRW_EQ ? "eq" : in->w == IRW_NE ? "ne" : in->w == IRW_LT ? (sg ? "slt" : "ult") : in->w == IRW_LE ? (sg ? "sle" : "ule")
                                  : in->w == IRW_GT ? (sg ? "sgt" : "ugt") : (sg ? "sge" : "uge"), a, b));
        rk = 0;
        break;
    case IRW_BAND: r = gir_op2(w, "and", "i128", a, b); break;
    case IRW_BOR:  r = gir_op2(w, "or", "i128", a, b); break;
    case IRW_BXOR: r = gir_op2(w, "xor", "i128", a, b); break;
    case IRW_DIV: case IRW_MOD: {      /* 차례와 뜻은 64 비트 판과 같다 */
        const uint32_t z = gir_const128(w, 0, 0);
        gir_trapif(w, gir_cmp1(w, "eq", b, z), in->w == IRW_DIV ? 6 : 7);
        if (!sg) { r = gir_op2(w, in->w == IRW_DIV ? "div.u.nt" : "rem.u.nt", "i128", a, b); break; }
        const uint32_t m1 = gir_cmp1(w, "eq", b, gir_const128(w, ~0ull, ~0ull));
        if (in->w == IRW_DIV) {
            gir_trapif(w, gir_and1(w, m1, gir_cmp1(w, "eq", a, gir_lo128(w, 128, true))), 1);
            r = gir_op2(w, "div.s.nt", "i128", a, b);
            break;
        }
        const uint32_t m = gir_op2(w, "rem.s.nt", "i128", a, gir_selty(w, "i128", m1, gir_const128(w, 0, 1), b));
        const uint32_t fix = gir_and1(w, gir_cmp1(w, "ne", m, z), gir_cmp1(w, "slt", gir_op2(w, "xor", "i128", m, b), z));
        r = gir_selty(w, "i128", fix, gir_op2(w, "add", "i128", m, b), m);
        break;
    }
    default: {
        const char *const m = in->w == IRW_ADD ? "add" : in->w == IRW_SUB ? "sub" : "mul";
        if (!chk && (in->a & (IR_POL_WRAP | IR_POL_PROVEN))) { r = gir_op2(w, m, "i128", a, b); break; }
        const uint32_t ov = w->next + 1;
        r = w->next; w->next += 2;
        gir_pad(w);
        low_fpf(w->out, "%{}: i128, %{}: i1 = {}o.{} %{}, %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ov), proven_arg_cstr(m), proven_arg_cstr(sg ? "s" : "u"), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
        if (chk) {
            st2[sp] = gir_select(w, ov, gir_const(w, 2), gir_const(w, 1));
            r = gir_selty(w, "i128", ov, gir_const128(w, 0, 0), r);
            rk = GIR_OPTW;
        } else if (in->a & IR_POL_SAT) {
            const uint32_t hi = gir_hi128(w, 128, sg), lo = gir_lo128(w, 128, sg);
            uint32_t end = in->w == IRW_SUB ? lo : hi;
            if (sg) end = in->w == IRW_ADD ? gir_selty(w, "i128", gir_neg1(w, a), lo, hi) : in->w == IRW_SUB ? gir_selty(w, "i128", gir_cmp1(w, "slt", a, b), lo, hi)
                                           : gir_selty(w, "i128", gir_neg1(w, gir_op2(w, "xor", "i128", a, b)), lo, hi);
            r = gir_selty(w, "i128", ov, end, r);
        } else gir_trapif(w, ov, 1);
    }
    }
    st[sp] = r; w->sk[sp++] = (uint32_t)rk;
    *psp = sp;
    return true;
}
