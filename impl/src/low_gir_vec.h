/* low_gir_vec.h — 벡터(`vec N T`)와 마스크를 G-IR 의 레인 타입으로 낸다 (lowend 의 요청 2026-12-28 · W-20261229-0556).
 * low_gir.c 만 이것을 넣는다.
 *
 * lowend 의 레인 타입은 16 바이트뿐이다. 그보다 작은 벡터(`vec 4 u8` · `vec 4 i16`)는 같은 원소 폭의 레인 타입의 **아래쪽**에 담는다 —
 * 위쪽 레인은 무엇이든 되고, 메모리와 정수로 나가는 자리에서만 떼어 낸다. 16 바이트보다 큰 벡터는 내지 않는다.
 * 마스크는 레인마다 모두 1 이거나 0 이다. 그래서 마스크는 그것을 낳은 견줌의 레인 폭을 갖는다.
 *
 * lowend 에 짝이 없어 내지 않는 낱말(까닭에 이름이 실린다): 레인 시프트 · 정수 레인의 `div` · `mod` · `sat_*` · 바닥 · 천장 · `fmod` · `pow` ·
 * 반올림 평균 · 가린 읽기와 쓰기 · 128 비트 `bit_cast`. */

/* 한 레인 타입의 이름 */
static const char *gir_lty(int k) {
    const unsigned e = GIR_VESZ(k);
    const bool f = (k & GIR_VFLT) != 0;
    return e == 1 ? "v16xi8" : e == 2 ? "v8xi16" : e == 4 ? (f ? "v4xf32" : "v4xi32") : f ? "v2xf64" : "v2xi64";
}
static const char *gir_lety(int k) {      /* 레인 하나의 타입 */
    const unsigned e = GIR_VESZ(k);
    return e == 1 ? "i8" : e == 2 ? "i16" : e == 4 ? ((k & GIR_VFLT) ? "f32" : "i32") : (k & GIR_VFLT) ? "f64" : "i64";
}
static unsigned gir_vbytes(int k) { return GIR_VN(k) * GIR_VESZ(k); }
/* 명령이 싣는 레인 모양(`(레인 수 << 8) | 원소 바이트`) → 꼴, 못 나르면 -2 */
static int gir_vmeta(proven_i64 a) {
    const unsigned n = (unsigned)((a >> 8) & 0xff), e = (unsigned)(a & 0xff);
    return gir_vkindof(n, e, (a & IR_FLT_BIT) != 0, (a & IR_SGN_BIT) != 0);
}

/* 벡터가 드는 자리의 꼴. 이 낱말이 벡터의 것이 아니면 거짓 — 부르는 쪽이 제 표로 본다. */
static bool gir_vec_kind(const low_ir_ins_t *in, const int *st, uint32_t sp, bool last, uint32_t *pop, int *push, const char **why) {
    const int a = sp ? st[sp - 1] : 0, b = sp > 1 ? st[sp - 2] : 0;
    const char *const other = "a vector or a mask mixed with another kind of value or lane width";
    switch (in->w) {
    case IRW_SPLAT:
        *pop = 1; *push = gir_vmeta(in->a);
        if (*push == -2) *why = "a vector wider than 16 bytes";
        else if (last && a != ((*push & GIR_VFLT) ? GIR_FLT : 0)) *why = other;
        return true;
    case IRW_VLOAD:
        *pop = 2; *push = gir_vmeta(in->a);
        if (*push == -2) *why = "a vector wider than 16 bytes";
        else if (last && (a || !gir_is_slice(b) || gir_is_sst(b) || gir_is_srw(b) || (GIR_KSZ(b) != 1 && GIR_KSZ(b) != GIR_VESZ(*push)))) *why = "lanes read from something this stage does not carry as a slice of them";
        return true;
    case IRW_VSTORE: {
        const int s = sp > 2 ? st[sp - 3] : 0;
        *pop = 3; *push = 0;
        if (last && (!gir_is_vec(a) || b || !gir_is_slice(s) || gir_is_sst(s) || gir_is_srw(s) || (GIR_KSZ(s) != 1 && GIR_KSZ(s) != GIR_VESZ(a)))) *why = "lanes written to something this stage does not carry as a slice of them";
        return true;
    }
    case IRW_SELECT:
        *pop = 3; *push = a;
        if (last && (!gir_is_vec(a) || a != b || st[sp - 3] != gir_maskof(a))) *why = other;
        return true;
    case IRW_VREVERSE: case IRW_VROTATE: case IRW_VSHUFFLE:
        *pop = 1; *push = a;
        if (last && !gir_is_vec(a)) *why = other;
        else if (last && in->w == IRW_VSHUFFLE) {
            bool ok = (unsigned)((in->a >> 32) & 0xf) == GIR_VN(a);
            for (unsigned k = 0; k < GIR_VN(a) && k < 8; k++) ok = ok && (unsigned)((in->a >> (4 * k)) & 0xf) < GIR_VN(a);
            if (!ok) *why = "a lane shuffle that stops when it runs";
        }
        return true;
    case IRW_VLOOKUP:
        *pop = 2; *push = a;
        if (last && (a != gir_vkindof(16, 1, false, false) || b != a)) *why = other;
        return true;
    case IRW_RADD: case IRW_RMUL: case IRW_RMIN: case IRW_RMAX:
        *pop = 1; *push = a == -1 ? -1 : (a & GIR_VFLT) ? GIR_FLT : 0;
        if (last && !gir_is_vec(a)) *why = other;
        return true;
    case IRW_MANY: case IRW_MALL:
        *pop = 1; *push = 0;
        if (last && !gir_is_mask(a)) *why = other;
        return true;
    default: break;
    }
    if (!gir_is_lanes(a)) {
        const int n = gir_pops(in->w);
        if (n == 2 && gir_is_lanes(b) && in->w != IRW_FSTORE && last) { *why = other; return true; }
        return false;
    }
    switch (in->w) {
    case IRW_NOT:
        *pop = 1; *push = a;
        if (!gir_is_mask(a)) *why = other;
        return true;
    case IRW_AND: case IRW_OR:
        *pop = 2; *push = a;
        if (!gir_is_mask(a) || (last && a != b)) *why = other;
        return true;
    case IRW_NEG: case IRW_BNOT:
        *pop = 1; *push = a;
        if ((gir_is_mask(a) && in->w != IRW_BNOT) || (in->w == IRW_BNOT && !gir_is_mask(a) && (a & GIR_VFLT))) *why = other;
        return true;
    case IRW_UNM:
        *pop = 1; *push = a;
        if (gir_is_mask(a) || (in->a & 0xf) > 1 || (!(in->a & 0xf) && !(a & GIR_VFLT))) *why = "a math function of lanes lowend has no op for (`floor`, `ceil`)";
        return true;
    case IRW_BINM: {
        const int sel = (int)(in->a & 0xff);
        *pop = 2; *push = a;
        if (gir_is_mask(a) || (sel != 1 && sel != 2)) *why = "a math function of lanes lowend has no op for (`fmod`, `pow`)";
        else if (last && a != b) *why = other;
        return true;
    }
    case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV: case IRW_BAND: case IRW_BOR: case IRW_BXOR:
        *pop = 2; *push = a;
        if ((last && a != b) || (gir_is_mask(a) && in->w != IRW_BAND && in->w != IRW_BOR && in->w != IRW_BXOR)) *why = other;
        else if (gir_is_mask(a)) ;   // 가림막은 «모두 1» 인 레인이라 비트 연산이 곧 레인마다의 논리다(정본 §6.2.11 (3c))
        else if ((in->a & (IR_POL_SAT | IR_POL_CHK)) && in->w != IRW_BAND && in->w != IRW_BOR && in->w != IRW_BXOR) *why = "saturating or checked arithmetic of lanes, which lowend has no op for";
        else if (in->w == IRW_DIV && !(a & GIR_VFLT)) *why = "integer division of lanes, which lowend has no op for";
        else if ((a & GIR_VFLT) && (in->w == IRW_BAND || in->w == IRW_BOR || in->w == IRW_BXOR)) *why = other;
        return true;
    case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE:
        *pop = 2; *push = gir_maskof(a);
        if (gir_is_mask(a) || (last && a != b)) *why = other;
        return true;
    case IRW_BITCAST:
        *pop = 1; *push = gir_vbytes(a) == 16 ? GIR_W128 : 0;
        if (gir_is_mask(a) || (a & GIR_VFLT) || (in->a & (IR_FLT_BIT | IR_SGN_BIT)) || gir_vbytes(a) != (unsigned)(in->a & 0xff)) *why = "a `bit_cast` of lanes to something other than an unsigned integer of the same size";
        return true;
    case IRW_MOD: case IRW_SHL: case IRW_SHR: case IRW_WSHL: case IRW_WSHR: case IRW_ROTL: case IRW_ROTR: case IRW_MULHI:
        *pop = 2; *push = a; *why = "a shift or a remainder of lanes, which lowend has no op for";
        return true;
    default: return false;
    }
}

/* ── 내는 쪽 ── */
static uint32_t gir_vcast(gir_w *w, const char *to, const char *from, uint32_t v) { return strcmp(to, from) ? gir_op1(w, "bitcast", to, v) : v; }
/* 두 낱말(아래 · 위 64 비트)이 정해진 벡터 */
static uint32_t gir_vconst(gir_w *w, int k, unsigned long long lo, unsigned long long hi) {
    uint32_t v = gir_op1(w, "splat", "v2xi64", gir_const(w, (long long)lo));
    if (hi != lo) {
        const uint32_t h = gir_const(w, (long long)hi);
        gir_pad(w);
        low_fpf(w->out, "%{}: v2xi64 = insert %{}, %{} lane=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)h));
        v = w->next++;
    }
    return gir_vcast(w, gir_lty(k), "v2xi64", v);
}
static uint32_t gir_vlane(gir_w *w, const char *ty, uint32_t v, unsigned lane) {
    gir_pad(w);
    low_fpf(w->out, "%{}: {} = extract %{} lane={}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(ty), PROVEN_ARG((unsigned)v), PROVEN_ARG(lane));
    return w->next++;
}
/* 레인 하나를 이 뒤끝의 값(i64 의 «그 타입의 꼴» · f64)으로 */
static uint32_t gir_vget(gir_w *w, int k, uint32_t v, unsigned lane) {
    const uint32_t x = gir_vlane(w, gir_lety(k), v, lane);
    if (GIR_VESZ(k) == 8) return x;
    return (k & GIR_VFLT) ? gir_op1(w, "fext", "f64", x) : gir_op1(w, (k & GIR_VSGN) ? "sext" : "zext", "i64", x);
}
static uint32_t gir_vsel(gir_w *w, int k, uint32_t m, uint32_t a, uint32_t b) {
    gir_pad(w);
    low_fpf(w->out, "%{}: {} = vsel %{}, %{}, %{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(gir_lty(k)), PROVEN_ARG((unsigned)m), PROVEN_ARG((unsigned)a), PROVEN_ARG((unsigned)b));
    return w->next++;
}
/* 아래 바이트만 쓰는 벡터의 정수 · 레인 타입: 8 → i64, 4 → i32, … */
static int gir_vlow(int k) { const unsigned t = gir_vbytes(k); return gir_vkindof(16 / t, t, false, false); }
static uint32_t gir_vcmp(gir_w *w, int k, low_irw_t op, uint32_t a, uint32_t b) {
    const bool f = (k & GIR_VFLT) != 0, sg = (k & GIR_VSGN) != 0;
    const char *p = f ? (op == IRW_EQ ? "vfcmp.oeq" : op == IRW_NE ? "vfcmp.une" : op == IRW_LT ? "vfcmp.olt" : op == IRW_LE ? "vfcmp.ole" : op == IRW_GT ? "vfcmp.ogt" : "vfcmp.oge")
                  : op == IRW_EQ ? "vicmp.eq" : op == IRW_NE ? "vicmp.ne" : op == IRW_LT ? (sg ? "vicmp.slt" : "vicmp.ult") : op == IRW_LE ? (sg ? "vicmp.sle" : "vicmp.ule")
                  : op == IRW_GT ? (sg ? "vicmp.sgt" : "vicmp.ugt") : sg ? "vicmp.sge" : "vicmp.uge";
    return gir_op2(w, p, gir_lty(gir_maskof(k)), a, b);
}
/* 레인을 하나씩 접는다 — VM 의 차례와 멈추는 자리 그대로 */
static uint32_t gir_vfold(gir_w *w, int k, low_irw_t op, uint32_t v) {
    const unsigned n = GIR_VN(k), bits = GIR_VESZ(k) * 8;
    const bool sg = (k & GIR_VSGN) != 0;
    if (k & GIR_VFLT) {
        uint32_t acc = op == IRW_RADD ? gir_fconst(w, 0.0) : op == IRW_RMUL ? gir_fconst(w, 1.0) : 0;
        for (unsigned i = 0; i < n; i++) {
            const uint32_t x = gir_vget(w, k, v, i);
            if (op == IRW_RADD || op == IRW_RMUL) acc = gir_op2(w, op == IRW_RADD ? "fadd" : "fmul", "f64", acc, x);
            else acc = !i ? x : gir_selty(w, "f64", gir_op2(w, op == IRW_RMIN ? "fcmp.olt" : "fcmp.ogt", "i1", x, acc), x, acc);
        }
        return acc;
    }
    uint32_t acc = gir_vget(w, k, v, 0);      /* 0 + x · 1 * x 는 언제나 들어간다 */
    for (unsigned i = 1; i < n; i++) {
        const uint32_t x = gir_vget(w, k, v, i);
        if (op == IRW_RMIN || op == IRW_RMAX) { acc = gir_select(w, gir_cmp1(w, op == IRW_RMIN ? (sg ? "slt" : "ult") : sg ? "sgt" : "ugt", x, acc), x, acc); continue; }
        if (bits == 64) {
            const uint32_t r = w->next++, ov = w->next++;
            gir_pad(w);
            low_fpf(w->out, "%{}: i64, %{}: i1 = {}{} %{}, %{}\n", PROVEN_ARG((unsigned)r), PROVEN_ARG((unsigned)ov), proven_arg_cstr(op == IRW_RADD ? "addo." : "mulo."),
                    proven_arg_cstr(sg ? "s" : "u"), PROVEN_ARG((unsigned)acc), PROVEN_ARG((unsigned)x));
            gir_trapif(w, ov, 1); acc = r;
            continue;
        }
        const uint32_t r = w->next++;
        gir_bin(w, op == IRW_RADD ? "add" : "mul", r, acc, x);
        acc = r;
        /* 부호 없는 합은 줄지 않으므로 마지막에 한 번이면 된다(열여섯 레인의 합은 64 비트를 넘지 않는다) */
        if (sg || op == IRW_RMUL) gir_trapif(w, gir_outside(w, acc, gir_lo(bits, sg), gir_hi(bits, sg)), 1);
        else if (i + 1 == n) gir_trapif(w, gir_cmp1(w, "ugt", acc, gir_const(w, gir_hi(bits, false))), 1);
    }
    return acc;
}
/* 조각의 [i, i + 레인 수) 의 주소 — 바이트 조각이면 색인은 레인을 센다 */
static uint32_t gir_vaddr(gir_w *w, int k, int sk, uint32_t p, uint32_t n, uint32_t i, bool proven) {
    const unsigned e = GIR_VESZ(k);
    if (!proven) {
        uint32_t lim = n;
        if (GIR_KSZ(sk) != e) { const uint32_t c = gir_const(w, e == 2 ? 1 : e == 4 ? 2 : 3); lim = w->next++; gir_bin(w, "shr.u", lim, n, c); }
        const uint32_t c = gir_const(w, GIR_VN(k)), end = w->next++;
        gir_bin(w, "add", end, i, c);
        gir_trapif(w, gir_or1(w, gir_cmp1(w, "slt", i, w->zero), gir_cmp1(w, "ugt", end, lim)), 13);
    }
    return gir_elem(w, p, i, e);
}

/* 벡터가 드는 명령 하나. 아니면 거짓. */
static bool gir_vec_op(gir_w *w, const low_ir_ins_t *in, uint32_t *psp) {
    uint32_t *st = w->val + LOW_LIVE_STACK0, *st2 = st + w->l->nvars, sp = *psp;
    const int a = sp ? (int)w->sk[sp - 1] : 0;
    uint32_t r;
    int rk = a;
    switch (in->w) {
    case IRW_SPLAT: {
        uint32_t x = st[sp - 1];
        rk = gir_vmeta(in->a);
        if (rk & GIR_VFLT) { if (GIR_VESZ(rk) == 4) x = gir_op1(w, "ftrunc", "f32", x); }
        else if (GIR_VESZ(rk) < 8) x = gir_op1(w, "trunc", gir_lety(rk), x);
        r = gir_op1(w, "splat", gir_lty(rk), x);
        break;
    }
    case IRW_VLOAD: {
        const uint32_t i = st[--sp], n = st[sp - 1], p = st2[sp - 1];
        rk = gir_vmeta(in->a);
        const uint32_t at = gir_vaddr(w, rk, (int)w->sk[sp - 1], p, n, i, (in->a & IR_POL_PROVEN) != 0), x = w->next++, ns = w->next++;
        const int low = gir_vlow(rk);
        const bool whole = gir_vbytes(rk) == 16;
        gir_pad(w);
        low_fpf(w->out, "%{}: {}, ${} = load %{}, ${} align=1\n", PROVEN_ARG((unsigned)x), proven_arg_cstr(whole ? gir_lty(rk) : gir_lety(low)), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)at), PROVEN_ARG((unsigned)w->state));
        w->state = ns;
        r = whole ? x : gir_vcast(w, gir_lty(rk), gir_lty(low), gir_op1(w, "splat", gir_lty(low), x));
        break;
    }
    case IRW_VSTORE: {
        uint32_t v = st[--sp];
        const uint32_t i = st[--sp], n = st[sp - 1], p = st2[sp - 1];
        const uint32_t at = gir_vaddr(w, a, (int)w->sk[sp - 1], p, n, i, (in->a & IR_POL_PROVEN) != 0);
        if (gir_vbytes(a) != 16) { const int low = gir_vlow(a); v = gir_vlane(w, gir_lety(low), gir_vcast(w, gir_lty(low), gir_lty(a), v), 0); }
        gir_pad(w);
        low_fpf(w->out, "${} = store %{}, %{}, ${} align=1\n", PROVEN_ARG((unsigned)w->next), PROVEN_ARG((unsigned)at), PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)w->state));
        w->state = w->next++;
        r = w->zero; rk = 0;
        break;
    }
    case IRW_SELECT:
        sp -= 2; r = gir_vsel(w, a, st[sp - 1], st[sp], st[sp + 1]);
        break;
    case IRW_VREVERSE: case IRW_VROTATE: case IRW_VSHUFFLE: {
        const unsigned n = GIR_VN(a), e = GIR_VESZ(a);
        unsigned long long h[2] = { 0, 0 };
        for (unsigned k = 0; k < n; k++) {
            const unsigned from = in->w == IRW_VREVERSE ? n - 1 - k : in->w == IRW_VROTATE ? (unsigned)(((proven_u64)k + (proven_u64)in->a) % n) : (unsigned)((in->a >> (4 * k)) & 0xf);
            for (unsigned b = 0; b < e; b++) h[(k * e + b) / 8] |= (unsigned long long)(from * e + b) << (8 * ((k * e + b) % 8));
        }
        const uint32_t ix = gir_vconst(w, gir_vkindof(16, 1, false, false), h[0], gir_vbytes(a) > 8 ? h[1] : h[0]);
        r = gir_vcast(w, gir_lty(a), "v16xi8", gir_op2(w, "shuffle", "v16xi8", gir_vcast(w, "v16xi8", gir_lty(a), st[sp - 1]), ix));
        break;
    }
    case IRW_VLOOKUP: sp--; r = gir_op2(w, "shuffle", "v16xi8", st[sp - 1], st[sp]); break;
    case IRW_RADD: case IRW_RMUL: case IRW_RMIN: case IRW_RMAX: r = gir_vfold(w, a, in->w, st[sp - 1]); rk = (a & GIR_VFLT) ? GIR_FLT : 0; break;
    case IRW_MANY: case IRW_MALL: {
        const unsigned t = gir_vbytes(a);
        const uint32_t v = gir_vcast(w, "v2xi64", gir_lty(a), st[sp - 1]);
        uint32_t x = gir_vlane(w, "i64", v, 0), all = gir_const(w, t >= 8 ? -1LL : (1LL << (8 * t)) - 1);
        if (t == 16) { const uint32_t y = gir_vlane(w, "i64", v, 1), z = w->next++; gir_bin(w, in->w == IRW_MANY ? "or" : "and", z, x, y); x = z; }
        if (t < 8) { const uint32_t z = w->next++; gir_bin(w, "and", z, x, all); x = z; }
        r = in->w == IRW_MANY ? gir_cmp(w, "ne", x, w->zero) : gir_cmp(w, "eq", x, all);
        rk = 0;
        break;
    }
    default: {
        if (!gir_is_lanes(a)) return false;
        const uint32_t y = st[sp - 1], x = sp > 1 ? st[sp - 2] : 0;
        const bool f = (a & GIR_VFLT) != 0;
        switch (in->w) {
        case IRW_NOT: case IRW_BNOT: r = gir_op2(w, "xor", gir_lty(a), y, gir_vconst(w, a, ~0ull, ~0ull)); break;
        case IRW_NEG: r = f ? gir_op1(w, "fneg", gir_lty(a), y) : gir_op2(w, "sub", gir_lty(a), gir_vconst(w, a, 0, 0), y); break;
        case IRW_UNM:
            if (f) r = gir_op1(w, (in->a & 0xf) ? "fabs" : "fsqrt", gir_lty(a), y);
            else if (!(a & GIR_VSGN)) r = y;
            else { const uint32_t z = gir_vconst(w, a, 0, 0), m = gir_vcmp(w, a, IRW_LT, y, z); r = gir_vsel(w, a, m, gir_op2(w, "sub", gir_lty(a), z, y), y); }
            break;
        case IRW_BINM: sp--; r = gir_vsel(w, a, gir_vcmp(w, a, (in->a & 0xff) == 1 ? IRW_LT : IRW_GT, x, y), x, y); break;
        case IRW_ADD: case IRW_SUB: case IRW_MUL: case IRW_DIV:
            sp--; r = gir_op2(w, in->w == IRW_ADD ? (f ? "fadd" : "add") : in->w == IRW_SUB ? (f ? "fsub" : "sub") : in->w == IRW_MUL ? (f ? "fmul" : "mul") : "fdiv", gir_lty(a), x, y);
            break;
        case IRW_AND: case IRW_BAND: sp--; r = gir_op2(w, "and", gir_lty(a), x, y); break;
        case IRW_OR: case IRW_BOR: sp--; r = gir_op2(w, "or", gir_lty(a), x, y); break;
        case IRW_BXOR: sp--; r = gir_op2(w, "xor", gir_lty(a), x, y); break;
        case IRW_EQ: case IRW_NE: case IRW_LT: case IRW_LE: case IRW_GT: case IRW_GE: sp--; r = gir_vcmp(w, a, in->w, x, y); rk = gir_maskof(a); break;
        case IRW_BITCAST: {
            if (gir_vbytes(a) == 16) { r = gir_op1(w, "bitcast", "i128", y); rk = GIR_W128; break; }
            const int low = gir_vlow(a);
            r = gir_vlane(w, gir_lety(low), gir_vcast(w, gir_lty(low), gir_lty(a), y), 0);
            if (GIR_VESZ(low) < 8) r = gir_op1(w, "zext", "i64", r);
            rk = 0;
            break;
        }
        default: return false;
        }
    }
    }
    st[sp - 1] = r; w->sk[sp - 1] = (uint32_t)rk;
    *psp = sp;
    return true;
}
