/* low_gir_act.h — 액터 · 태스크 · 통로를 G-IR 로 (W-20261231-1906). low_gir.c 가 한 번 싣는다.
 *
 * 액터 · 태스크의 손잡이 · 통로는 **주소 하나**다(0 = 아직 받지 않은 것). 액터의 주소는 그 상태이고 머리는 그 앞에 있다.
 * 스케줄러 · 우편함 · 다시 세우기는 `low_gir_sched.gir`(원본 `ops/scripts/gen-gir-sched.py`)이고, 여기는 그것을 부르는 자리만 낸다.
 * 나중에 불릴 op 마다 틀에 박힌 껍데기 `<이름>$a(짐, 답)` 를 하나 낸다: 짐에서 인자를 꺼내 부르고 답을 적고, 오류면 그 번호를(아니면 -1) 돌려준다.
 * 짐 · 답 · 통로의 칸은 이 뒤끝의 배치(`gir_ksize`)다. */

static bool gir_conc_word(low_irw_t w) {
    return w == IRW_ASEND || w == IRW_TASEND || w == IRW_DRAIN || w == IRW_SCHED || w == IRW_TSPAWN || w == IRW_YIELD || w == IRW_CHNEW || w == IRW_CHSEND ||
           w == IRW_CHRECV || w == IRW_AWAIT || w == IRW_CANCELSCOPE;
}
/* 나중에 불릴 op 을 가리키는 낱말인가 — 그러면 그 번호, 아니면 -1 */
static long gir_later(const low_ir_ins_t *in) { return in->w == IRW_ASEND || in->w == IRW_TASEND || in->w == IRW_TSPAWN ? (long)(in->a & 0xffff) : -1; }

/* 짐 안에서 매개변수 q 의 자리 — q = nparams 면 답의 자리 */
static unsigned gir_pay(const gir_unit *u, proven_size_t di, proven_size_t q) {
    unsigned at = 0;
    for (proven_size_t i = 0; i < q; i++) at += gir_ksize(u->ir, (int)u->op[di].pk[i]);
    return at;
}
static unsigned gir_paid(const gir_unit *u, proven_size_t di) { return gir_pay(u, di, u->ir->defs[di].nparams) + gir_ksize(u->ir, u->op[di].rk); }
static bool gir_supervised(const gir_unit *u, proven_size_t c) { return u->ir->defs[c].is_actor && cbe_restart_max(u->ir, &u->ir->defs[c]) > 0; }
static long long gir_mailbox(const gir_unit *u, proven_size_t c) {      /* `mailbox bounded N` 의 N, 없으면 0 */
    const low_ir_def_t *t = &u->ir->defs[c];
    return t->is_actor && u->ir->structs[t->param_sidx[0]].mailbox_kind == 1 ? (long long)u->ir->structs[t->param_sidx[0]].mailbox_cap : 0;
}
/* 이 부름이 받는 쪽을 쥐는가 — 다른 흐름이 있을 수 있거나 우편함의 끝이 있을 때만 */
static bool gir_holds(const gir_unit *u, proven_size_t c) { return u->ir->defs[c].is_actor && (u->conc || gir_mailbox(u, c)); }
enum { GIR_HOLD = 48 };
/* ── `parallel do`(RFC-0171) — 갈래의 부름을 미뤘다가 끝 갈래에서 일꾼들에게 나눈다. 갈래는 무트랩 `fn` 이고 쓰는 곳은 제 답 칸뿐이라 차례가 답을 바꾸지 않는다.
 *   나누지 않는 것: 답이 수가 아닌 op, 틀 안 나열이나 값 구조체를 쓰는 op(그 바이트를 세는 `lw$sbytes` 는 프로세스에 하나다). 그런 블록은 적힌 차례대로 돈다. */
static bool gir_pd_alone(const gir_unit *u, proven_size_t c, unsigned up) {      /* 함께 돌 수 없는가 */
    const low_ir_def_t *d = &u->ir->defs[c];
    if (up > 64 || d->lbuf_size || d->wbytes || d->is_extern || d->is_actor) return true;
    for (proven_size_t k = 0; k < d->ncode; k++) if (d->code[k].w == IRW_CALL && gir_pd_alone(u, IR_CALL_IDX(d->code[k].a), up + 1)) return true;
    return false;
}
/* 이 갈래가 든 블록의 첫 갈래, 나눌 수 없는 블록이면 GIR_UNDEF. *n = 갈래의 수 */
static uint32_t gir_pd_open(const gir_unit *u, proven_size_t di, uint32_t pc, unsigned *n) {
    const low_ir_def_t *d = &u->ir->defs[di];
    uint32_t k = pc;
    while (!(d->code[k].w == IRW_CALL && (d->code[k].a & IR_CALL_PDOPEN))) if (!k--) return GIR_UNDEF;
    const uint32_t open = k;
    for (unsigned m = 0; k < d->ncode; k++) {
        const low_ir_ins_t *in = &d->code[k];
        if (in->w == IRW_BR || in->w == IRW_BRZ || in->w == IRW_SWITCH || in->w == IRW_RET || in->w == IRW_PANIC) return GIR_UNDEF;
        if (in->w != IRW_CALL) continue;
        const proven_size_t c = IR_CALL_IDX(in->a);
        if (!(in->a & IR_CALL_PD) || k + 1 >= d->ncode || d->code[k + 1].w != IRW_STORE || (u->op[c].rk != 0 && u->op[c].rk != GIR_FLT) || u->op[c].pmut || gir_pd_alone(u, c, 0))
            return GIR_UNDEF;
        m++;
        if (!(in->a & IR_CALL_PDCLOSE)) continue;
        if (n) *n = m;
        return m > 1 && m <= 64 ? open : GIR_UNDEF;
    }
    return GIR_UNDEF;
}

/* ── `parallel <op>`(RFC-0163)의 감싸개 안의 부름과 `parallel bulk`(RFC-0165)의 조각 op — 원소의 나열을 갈라 일꾼들에게 준다. 가를 수 없으면 그냥 부른다(답은 같다). ── */
typedef struct { unsigned at, dst; long long step, min, op, lim; int term; } gir_cut;     /* term < 0 = `parallel <op>` */
static bool gir_split(const gir_unit *u, proven_size_t di, const low_ir_ins_t *in, gir_cut *out) {
    if (in->w != IRW_CALL || (in->a & (IR_CALL_TRY | IR_CALL_PD))) return false;
    const proven_size_t c = IR_CALL_IDX(in->a);
    const low_ir_def_t *d = &u->ir->defs[c];
    const bool bulk = d->bulk_id >= 0;
    if (!bulk && !(u->ir->defs[di].par_wrap && d->is_par && !d->par_bulk && d->par_param < d->nparams && gir_is_slice((int)u->op[c].pk[d->par_param]))) return false;
    if (d->is_actor || u->op[c].rk != 0 || u->op[c].pmut || (d->effects & ~(unsigned)(IR_EFF_ATOMIC | IR_EFF_CONCURRENT)) || gir_pd_alone(u, c, 0)) return false;
    gir_cut k = { .term = -1 };
    unsigned red = d->red_op, bits = 64;
    bool sgn = false;
    if (bulk) {
        const low_ir_bulk_t *b = &u->ir->bulks[d->bulk_id];
        k.term = b->term_kind; k.min = (long long)b->min_chunk;
        k.at = gir_pay(u, c, b->lo_param); k.dst = b->has_dst ? gir_pay(u, c, b->dst_param) : 0;
        red = k.term == 3 ? b->red_op : k.term == 4 ? 6 : k.term == 5 ? 5 : 0;
        if (k.term == 3) { bits = b->out_esz ? b->out_esz * 8u : 64; sgn = b->out_sign; }
    } else {
        const proven_u8str_view_t t = d->out_tyname;
        k.at = gir_pay(u, c, d->par_param); k.step = gir_esz(u->ir, (int)u->op[c].pk[d->par_param]); k.min = (long long)d->par_min;
        sgn = t.size && t.ptr[0] == (proven_byte_t)'i';
        bits = t.size == 2 ? 8 : t.size == 3 && t.ptr[1] == (proven_byte_t)'1' ? 16 : t.size == 3 && t.ptr[1] == (proven_byte_t)'3' ? 32 : 64;
    }
    if (red == 1 && sgn) return false;       /* 부호 있는 덧셈의 멈춤은 묶는 차례를 탄다 — 검사도 거절한다 */
    k.op = red + (sgn && (red == 3 || red == 4 || red == 8 || red == 9) ? 10 : 0);
    k.lim = bits < 64 ? 1ll << bits : 0;
    if (out) *out = k;
    return true;
}
static unsigned gir_split_paid(const gir_unit *u, proven_size_t c) { return (gir_paid(u, c) + 63u) & ~63u; }

/* 이 명령이 틀에 바라는 바이트 — 쥔 표식 · 지켜보는 부름의 짐 · 통로를 오가는 값 */
static unsigned gir_scratch(const gir_unit *u, proven_size_t di, uint32_t pc) {
    const low_ir_ins_t *in = &u->ir->defs[di].code[pc];
    if (in->w == IRW_CHSEND || in->w == IRW_CHRECV) return gir_ksize(u->ir, u->op[di].wk[pc]);
    if (in->w == IRW_CALL && (in->a & IR_CALL_PD)) {      /* 첫 갈래의 자리에 갈래의 표(24 바이트씩)도 둔다 */
        unsigned n = 0;
        const uint32_t open = gir_pd_open(u, di, pc, &n);
        return open == GIR_UNDEF ? 0 : gir_paid(u, IR_CALL_IDX(in->a)) + (open == pc ? 24 * n : 0);
    }
    if (gir_split(u, di, in, NULL)) return gir_split_paid(u, IR_CALL_IDX(in->a));
    if (in->w != IRW_CALL || !u->ir->defs[IR_CALL_IDX(in->a)].is_actor) return 0;
    const proven_size_t c = IR_CALL_IDX(in->a);
    return (gir_holds(u, c) ? GIR_HOLD : 0) + (gir_supervised(u, c) ? gir_paid(u, c) : 0);
}

static uint32_t gir_at_off(gir_w *w, uint32_t p, unsigned off) { return off ? gir_elem(w, p, gir_const(w, off), 1) : p; }
static uint32_t gir_sym(gir_w *w, const char *name) {
    gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr @{}\n", PROVEN_ARG((unsigned)w->next), proven_arg_cstr(name));
    return w->next++;
}
/* 실행 때 조각의 함수를 부른다. ty = 답의 형("" 면 없다), 인자는 n 개 */
static uint32_t gir_rtcall(gir_w *w, const char *part, const char *fn, const char *ty, unsigned n, const uint32_t *a) {
    const uint32_t r = *ty ? w->next++ : 0, ns = w->next++;
    gir_pad(w);
    if (*ty) low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)r), proven_arg_cstr(ty));
    low_fpf(w->out, "${} = call @lw${}(", PROVEN_ARG((unsigned)ns), proven_arg_cstr(fn));
    for (unsigned i = 0; i < n; i++) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)a[i]));
    low_fpf(w->out, "${})\n", PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    gir_rt_part(w->u->rt, part);
    return r;
}
#define GIR_CALL(w, part, fn, ty, ...) gir_rtcall(w, part, fn, ty, (unsigned)(sizeof (uint32_t[]){ __VA_ARGS__ } / sizeof(uint32_t)), (uint32_t[]){ __VA_ARGS__ })

/* 부름의 깊이를 스케줄러에 알린다 — `lw$G` 의 세째 칸(nest). 돌려줄 값을 낸다. 세지 않는 op 이면 그대로 둔다. */
static uint32_t gir_nest_in(gir_w *w) {
    if (w->depth == GIR_UNDEF) return 0;
    const uint32_t p = gir_at_off(w, gir_sym(w, "lw$G"), 16), old = gir_load(w, p, 8, false);
    gir_store(w, p, w->depth, 8);
    return old;
}
static void gir_nest_out(gir_w *w, uint32_t old) {
    if (w->depth != GIR_UNDEF) gir_store(w, gir_at_off(w, gir_sym(w, "lw$G"), 16), old, 8);
}
static void gir_nilcheck(gir_w *w, uint32_t h, unsigned code) { gir_trapif(w, gir_cmp1(w, "eq", h, w->nullp), code); }

/* op 하나를 스택의 값들로 부른다. 답은 *a · *b */
static void gir_callop(gir_w *w, proven_size_t c, uint32_t depth, const uint32_t *v, const uint32_t *v2, uint32_t box, uint32_t *a, uint32_t *b) {
    const low_ir_def_t *t = &w->u->ir->defs[c];
    const uint32_t *tk = w->u->op[c].pk;
    const int rk = w->u->op[c].rk;
    const uint32_t tag = gir_is_tag(rk) ? w->next++ : 0, r = gir_is_struct(rk) ? box : w->next++, ptr_ = gir_is_len(rk) ? w->next++ : 0, ns = w->next++;
    gir_pad(w);
    if (tag) low_fpf(w->out, "%{}: i64, ", PROVEN_ARG((unsigned)tag));
    if (!gir_is_struct(rk)) low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)r), proven_arg_cstr(gir_k1ty(rk)));
    if (ptr_) low_fpf(w->out, "%{}: ptr, ", PROVEN_ARG((unsigned)ptr_));
    low_fpf(w->out, "${} = call ", PROVEN_ARG((unsigned)ns));
    gir_symbol(w->out, t->name, c, w->u->op[c].twice, gir_tail(w->u, c));
    low_putc(w->out, '(');
    if (w->u->depth[c]) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)depth));
    if (gir_is_struct(rk) || gir_is_boxst(rk)) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)box));
    for (proven_size_t q = 0; q < t->nparams; q++) {
        if (q < LOW_MAX_PARAMS && gir_is_pair((int)tk[q])) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)v2[q]));
        low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)v[q]));
    }
    low_fpf(w->out, "${})\n", PROVEN_ARG((unsigned)w->state));
    w->state = ns;
    *a = r; *b = tag ? tag : gir_is_boxst(rk) ? box : ptr_;
}

/* 껍데기의 주소 */
static uint32_t gir_shell(gir_w *w, proven_size_t c) {
    gir_pad(w); low_fpf(w->out, "%{}: ptr = symaddr ", PROVEN_ARG((unsigned)w->next));
    gir_symbol(w->out, w->u->ir->defs[c].name, c, w->u->op[c].twice, "$a");
    low_putc(w->out, '\n');
    w->u->op[c].shell = true;
    return w->next++;
}
static void gir_shells(const gir_unit *u, low_out_t *out) {
    for (proven_size_t c = 0; c < u->ir->ndefs; c++) {
        if (!u->op[c].shell) continue;
        const low_ir_def_t *t = &u->ir->defs[c];
        const int rk = u->op[c].rk;
        uint32_t v[LOW_MAX_PARAMS] = { 0 }, v2[LOW_MAX_PARAMS] = { 0 }, a, b;
        low_puts(out, "\nfunc ");
        gir_symbol(out, t->name, c, u->op[c].twice, "$a");
        low_puts(out, "(%0: ptr, %1: ptr, $2) -> (i64, st) {\n");
        gir_w w = { .out = out, .indent = 1, .state = 2, .next = 3, .u = u, .di = c, .depth = GIR_UNDEF };
        w.zero = gir_const(&w, 0);
        for (proven_size_t q = 0; q < t->nparams; q++) gir_get(&w, gir_at_off(&w, 0, gir_pay(u, c, q)), (int)u->op[c].pk[q], &v[q], &v2[q]);
        uint32_t depth = 0;
        if (u->depth[c]) { depth = gir_load(&w, gir_at_off(&w, gir_sym(&w, "lw$G"), 16), 8, false); gir_rt_part(u->rt, "actors"); }
        gir_callop(&w, c, depth, v, v2, gir_is_boxst(rk) ? gir_at_off(&w, 1, 8) : 1, &a, &b);
        if (gir_is_boxst(rk)) gir_store(&w, 1, a, 8);       /* 바이트는 이미 제자리에 있다 */
        else if (!gir_is_struct(rk)) gir_put(&w, 1, rk, a, b);
        const uint32_t no = gir_const(&w, -1);
        const uint32_t e = gir_is_tag(rk) || gir_is_rsl(rk) || rk >= GIR_RST(0) ? gir_select(&w, gir_iserr(&w, rk, a, b), gir_errcode(&w, rk, a), no) : no;
        low_fpf(out, "  return %{}, ${}\n}}\n", PROVEN_ARG((unsigned)e), PROVEN_ARG((unsigned)w.state));
    }
}

/* 부름의 인자를 짐에 싣는다. keep = 이 op 이 끝난 뒤에 불릴 수 있다 — 그때까지 액터가 살아 있어야 한다 */
static void gir_load_pay(gir_w *w, proven_size_t c, uint32_t pay, const uint32_t *v, const uint32_t *v2, bool keep) {
    for (proven_size_t q = 0; q < w->u->ir->defs[c].nparams; q++) {
        const int k = (int)w->u->op[c].pk[q];
        if (keep && q && gir_is_act(k)) (void)GIR_CALL(w, "actors", "act_pin", "", v[q]);
        gir_put(w, gir_at_off(w, pay, gir_pay(w->u, c, q)), k, v[q], v2[q]);
    }
}

/* `parallel do` 의 갈래 하나를 표에 적는다. 끝 갈래면 모두 돌리고 앞 갈래들의 답을 제 칸에 옮긴다 — *a 는 끝 갈래의 답 */
static void gir_pd_call(gir_w *w, uint32_t pc, proven_size_t c, const uint32_t *v, const uint32_t *v2, uint32_t *a) {
    const gir_unit *u = w->u;
    unsigned n = 0, j = 0;
    const uint32_t open = gir_pd_open(u, w->di, pc, &n);
    for (uint32_t k = open; k < pc; k++) j += w->d->code[k].w == IRW_CALL;
    const uint32_t pay = gir_at_off(w, w->buf[pc], open == pc ? 24 * n : 0), e = gir_at_off(w, w->buf[open], 24 * j);
    gir_load_pay(w, c, pay, v, v2, false);
    gir_storep(w, e, gir_shell(w, c));
    gir_storep(w, gir_at_off(w, e, 8), pay);
    gir_storep(w, gir_at_off(w, e, 16), gir_at_off(w, pay, gir_pay(u, c, u->ir->defs[c].nparams)));
    *a = u->op[c].rk == GIR_FLT ? gir_fconst(w, 0) : u->op[c].rk == GIR_W128 ? gir_op1(w, "zext", "i128", w->zero) : w->zero;
    if (j + 1 < n) return;
    const uint32_t old = gir_nest_in(w);
    (void)GIR_CALL(w, "par", "par", "", w->buf[open], gir_const(w, n));
    gir_nest_out(w, old);
    for (uint32_t k = open; k <= pc; k++) {
        if (w->d->code[k].w != IRW_CALL) continue;
        const proven_size_t t = IR_CALL_IDX(w->d->code[k].a);
        uint32_t r = 0, r2 = 0;
        gir_get(w, gir_at_off(w, w->buf[k], (k == open ? 24 * n : 0) + gir_pay(u, t, u->ir->defs[t].nparams)), u->op[t].rk, &r, &r2);
        if (k == pc) *a = r; else w->val[w->d->code[k + 1].a] = r;
    }
}

static uint32_t gir_split_call(gir_w *w, uint32_t pc, proven_size_t c, const gir_cut *k, const uint32_t *v, const uint32_t *v2) {
    const gir_unit *u = w->u;
    const uint32_t pay = w->buf[pc];
    gir_load_pay(w, c, pay, v, v2, false);
    const uint32_t fn = gir_shell(w, c), paid = gir_const(w, gir_split_paid(u, c)), res = gir_const(w, gir_pay(u, c, u->ir->defs[c].nparams));
    const uint32_t at = gir_const(w, k->at), mn = gir_const(w, k->min), op = gir_const(w, k->op), lim = gir_const(w, k->lim), old = gir_nest_in(w);
    const uint32_t r = k->term < 0 ? GIR_CALL(w, "split", "psplit", "i64", fn, pay, paid, res, at, gir_const(w, k->step), mn, op, lim)
                                   : GIR_CALL(w, "split", "pbulk", "i64", fn, pay, paid, res, at, gir_const(w, k->dst), gir_const(w, k->term), mn, op, lim);
    gir_nest_out(w, old);
    return r;
}

/* 기다리는 `send` · `try send` — 받는 쪽은 v[0]. 답은 *a · *b, `try` 면 `result` 로 감싼 것 */
static void gir_send(gir_w *w, uint32_t pc, const low_ir_ins_t *in, const uint32_t *v, const uint32_t *v2, uint32_t *a, uint32_t *b) {
    const gir_unit *u = w->u;
    const proven_size_t c = IR_CALL_IDX(in->a);
    const int rk = u->op[c].rk;
    const bool try_ = (in->a & IR_CALL_TRY) != 0, race = try_ && u->conc, hold = gir_holds(u, c);
    const long long cap = gir_mailbox(u, c);
    const int wk = try_ ? gir_wrapk(rk, true) : rk;
    uint32_t left = 0, right = 0, busy_state = 0, out1 = 0, out2 = 0, outs = 0;
    if (race) {      /* 다른 흐름이 쥐고 있으면 들어가지 않는다 */
        const uint32_t c1 = gir_cmp1(w, "ne", GIR_CALL(w, "hold", "busy", "i64", v[0]), w->zero);
        out1 = w->next++; out2 = gir_is_pair(wk) || gir_is_boxst(wk) ? w->next++ : 0; outs = w->next++;
        gir_pad(w); low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)out1), proven_arg_cstr(gir_k1ty(wk)));
        if (out2) low_fpf(w->out, "%{}: {}, ", PROVEN_ARG((unsigned)out2), proven_arg_cstr(gir_k2ty(wk)));
        low_fpf(w->out, "${} = if %{} {{\n", PROVEN_ARG((unsigned)outs), PROVEN_ARG((unsigned)c1));
        busy_state = w->state;
        w->indent++;
        gir_empty(w, wk, true, gir_const(w, (long long)IR_CALL_TRY_ERR(in->a)), &left, &right);
        gir_pad(w); low_fpf(w->out, "yield %{}, ", PROVEN_ARG((unsigned)left));
        if (out2) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)right));
        low_fpf(w->out, "${}\n", PROVEN_ARG((unsigned)w->state));
        w->indent--; w->state = busy_state;
        gir_pad(w); low_puts(w->out, "} else {\n");
        w->indent++;
    }
    if (hold) (void)GIR_CALL(w, "hold", "enter", "", v[0], w->buf[pc], gir_const(w, cap));
    if (gir_supervised(u, c)) {
        const uint32_t pay = gir_at_off(w, w->buf[pc], hold ? GIR_HOLD : 0), res = gir_at_off(w, pay, gir_pay(u, c, u->ir->defs[c].nparams));
        gir_load_pay(w, c, pay, v, v2, false);
        const uint32_t old = gir_nest_in(w);
        (void)GIR_CALL(w, "restart", "restart", "i64", gir_shell(w, c), pay, res, v[0], gir_const(w, (long long)cbe_restart_max(u->ir, &u->ir->defs[c])));
        gir_nest_out(w, old);
        gir_get(w, res, rk, a, b);
        if (gir_is_struct(rk)) { gir_copy(w, w->tmp[pc], *a, gir_total(u->ir, gir_sidx(rk))); *a = w->tmp[pc]; }
        if (gir_is_boxst(rk)) { gir_copy_if(w, w->tmp[pc], *b, *a, gir_total(u->ir, gir_sidx(rk))); *b = w->tmp[pc]; }
    } else gir_callop(w, c, w->depth, v, v2, w->tmp[pc], a, b);
    if (hold) (void)gir_rtcall(w, "hold", "leave", "", 0, NULL);
    if (try_) gir_wrapv(w, rk, true, a, b);
    if (race) {
        gir_pad(w); low_fpf(w->out, "yield %{}, ", PROVEN_ARG((unsigned)*a));
        if (out2) low_fpf(w->out, "%{}, ", PROVEN_ARG((unsigned)*b));
        low_fpf(w->out, "${}\n", PROVEN_ARG((unsigned)w->state));
        w->indent--;
        gir_pad(w); low_puts(w->out, "}\n");
        w->state = outs; *a = out1; *b = out2;
    }
}

/* `spawn send` · `spawn <op>` 의 한 칸을 줄에 세운다. job = 태스크의 답 자리(0 이면 메시지) */
static void gir_enqueue(gir_w *w, proven_size_t c, const uint32_t *v, const uint32_t *v2, uint32_t job) {
    const gir_unit *u = w->u;
    const long rmax = gir_supervised(u, c) ? (long)cbe_restart_max(u->ir, &u->ir->defs[c]) : 0;
    const uint32_t m = GIR_CALL(w, "queue", "msg", "ptr", job ? w->nullp : v[0], gir_const(w, gir_paid(u, c)), gir_shell(w, c), gir_const(w, rmax),
                                gir_const(w, cbe_may_suspend(u->ir, c, 0) ? 0 : 1));
    const uint32_t pay = gir_at_off(w, m, 96);
    gir_load_pay(w, c, pay, v, v2, !job);
    gir_storep(w, gir_at_off(w, m, 64), job ? gir_at_off(w, job, 32) : gir_at_off(w, pay, gir_pay(u, c, u->ir->defs[c].nparams)));
    if (job) gir_storep(w, gir_at_off(w, m, 56), job);
}

/* 이 헤더가 내는 낱말이면 참 */
static bool gir_act_op(gir_w *w, uint32_t pc, const low_ir_ins_t *in, uint32_t *psp) {
    if (!gir_conc_word(in->w)) return false;
    const gir_unit *u = w->u;
    uint32_t *st = w->val + LOW_LIVE_STACK0, *st2 = st + w->l->nvars, sp = *psp;
    const long c = gir_later(in);
    if (c >= 0) {
        sp -= (uint32_t)u->ir->defs[c].nparams;
        for (proven_size_t q = 0; q < u->ir->defs[c].nparams; q++) gir_nil(w, sp + (uint32_t)q, (int)u->op[c].pk[q]);
    }
    switch (in->w) {
    case IRW_ASEND: case IRW_TASEND: {
        const long long cap = gir_mailbox(u, (proven_size_t)c);
        gir_nilcheck(w, st[sp], 43);
        const uint32_t full = cap ? gir_cmp1(w, "ne", GIR_CALL(w, "queue", "pend", "i64", st[sp], gir_const(w, cap)), w->zero) : 0;
        if (in->w == IRW_ASEND) {
            if (cap) gir_trapif(w, full, 44);
            gir_enqueue(w, (proven_size_t)c, st + sp, st2 + sp, 0);
            st[sp] = w->zero; w->sk[sp++] = 0;
            break;
        }
        const uint32_t ok = gir_const(w, 3);
        if (!cap) { gir_enqueue(w, (proven_size_t)c, st + sp, st2 + sp, 0); st[sp] = w->zero; st2[sp] = ok; w->sk[sp++] = GIR_OPT; break; }
        const uint32_t err = gir_const(w, 4), no = gir_const(w, (long long)((in->a >> 24) & 0xffffff));
        const uint32_t v = w->next++, t = w->next++, ns = w->next++;
        gir_pad(w); low_fpf(w->out, "%{}: i64, %{}: i64, ${} = if %{} {{\n", PROVEN_ARG((unsigned)v), PROVEN_ARG((unsigned)t), PROVEN_ARG((unsigned)ns), PROVEN_ARG((unsigned)full));
        gir_pad(w); low_fpf(w->out, "  yield %{}, %{}, ${}\n", PROVEN_ARG((unsigned)no), PROVEN_ARG((unsigned)err), PROVEN_ARG((unsigned)w->state));
        gir_pad(w); low_puts(w->out, "} else {\n");
        w->indent++;
        gir_enqueue(w, (proven_size_t)c, st + sp, st2 + sp, 0);
        gir_pad(w); low_fpf(w->out, "yield %{}, %{}, ${}\n", PROVEN_ARG((unsigned)w->zero), PROVEN_ARG((unsigned)ok), PROVEN_ARG((unsigned)w->state));
        w->indent--;
        gir_pad(w); low_puts(w->out, "}\n");
        w->state = ns; st[sp] = v; st2[sp] = t; w->sk[sp++] = GIR_OPT;
        break;
    }
    case IRW_TSPAWN: {
        const int rk = u->op[c].rk;
        const uint32_t j = GIR_CALL(w, "tasks", "job", "ptr", gir_const(w, gir_ksize(u->ir, rk)), gir_const(w, gir_is_tag(rk) ? 1 : gir_is_rsl(rk) || rk >= GIR_RST(0) ? 2 : 0));
        gir_enqueue(w, (proven_size_t)c, st + sp, st2 + sp, j);
        st[sp] = j; w->sk[sp++] = (uint32_t)GIR_JOB(gir_elk(rk));
        break;
    }
    case IRW_DRAIN: case IRW_SCHED: {
        if (in->w == IRW_DRAIN) { sp--; gir_nil(w, sp, GIR_ACT(0)); gir_nilcheck(w, st[sp], 57); }
        const uint32_t old = gir_nest_in(w);
        if (in->w == IRW_DRAIN) (void)GIR_CALL(w, "queue", "drain", "", st[sp]);
        else (void)gir_rtcall(w, "sched", "schedule", "", 0, NULL);
        gir_nest_out(w, old);
        st[sp] = w->zero; w->sk[sp++] = 0;
        break;
    }
    case IRW_YIELD:
        (void)gir_rtcall(w, "sched", "yield", "", 0, NULL);
        st[sp] = w->zero; w->sk[sp++] = 0;
        break;
    case IRW_CHNEW: st[sp] = gir_rtcall(w, "chans", "chnew", "ptr", 0, NULL); w->sk[sp++] = (uint32_t)GIR_CHAN(0); break;
    case IRW_CHSEND: {
        const int k = u->op[w->di].wk[pc];
        gir_nil(w, sp - 1, k); gir_nil(w, sp - 2, GIR_CHAN(0));
        sp -= 2;
        gir_nilcheck(w, st[sp], 53);
        if (gir_is_act(k)) (void)GIR_CALL(w, "actors", "act_pin", "", st[sp + 1]);
        gir_put(w, w->buf[pc], k, st[sp + 1], st2[sp + 1]);
        (void)GIR_CALL(w, "chans", "chsend", "", st[sp], w->buf[pc], gir_const(w, gir_ksize(u->ir, k)));
        st[sp] = w->zero; w->sk[sp++] = 0;
        break;
    }
    case IRW_CHRECV: {
        const int k = u->op[w->di].wk[pc];
        gir_nil(w, --sp, GIR_CHAN(0));
        gir_nilcheck(w, st[sp], 55);
        (void)GIR_CALL(w, "chans", "chrecv", "", st[sp], w->buf[pc], gir_const(w, gir_ksize(u->ir, k)));
        gir_get(w, w->buf[pc], k, &st[sp], &st2[sp]); w->sk[sp++] = (uint32_t)k;
        break;
    }
    case IRW_AWAIT: {
        const int k = u->op[w->di].wk[pc];
        gir_nil(w, --sp, GIR_JOB(0));
        gir_nilcheck(w, st[sp], 49);
        const uint32_t old = gir_nest_in(w), p = GIR_CALL(w, "tasks", "await", "ptr", st[sp]);
        gir_nest_out(w, old);
        gir_get(w, p, k, &st[sp], &st2[sp]); w->sk[sp++] = (uint32_t)k;
        break;
    }
    default: (void)GIR_CALL(w, "cancel", "cancel", "", gir_const(w, in->a != 0)); break;
    }
    *psp = sp;
    return true;
}
