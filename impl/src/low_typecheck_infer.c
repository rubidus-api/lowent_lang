// low_typecheck_infer.c — expression and call type inference (see low_typecheck_priv.h).
#include "low_typecheck_priv.h"

// ★★★ RFC-0148 S4 (2026-10-14) — **액터의 proc 에도 서명이 있다.** `send <액터> <proc> <인자…>` 는 검사층에 아예 없었다: 인자는 보지 않았고
//   결과는 «모름» 이어서 어느 선언에나 들어갔다(`let a u8 send t. total . .`). 액터의 처리기 이름은 op 표(`sigs`)에 넣지 않는다 —
//   넣으면 같은 이름의 모듈 op 을 가린다. 그래서 (액터, proc) 으로 찾는 표를 따로 둔다.
tc_asig_t *g_asig;          // ★ W-20261209-1712 — 자라는 표(한도는 그대로 TC_MAXSIG — 넘으면 그 뒤 `send` 는 «모름»)
proven_size_t g_nasig, g_asigcap;
proven_u8str_view_t tc_base_name(proven_u8str_view_t v, proven_u8str_view_t *pre) {
    proven_size_t dot = v.size;
    for (proven_size_t i = 0; i < v.size; i++) { if (v.ptr[i] == '#') break; if (v.ptr[i] == '.') dot = i; }
    if (pre) *pre = dot < v.size ? (proven_u8str_view_t){ v.ptr, dot } : (proven_u8str_view_t){ 0 };
    return dot < v.size ? (proven_u8str_view_t){ v.ptr + dot + 1, v.size - dot - 1 } : v;
}
// 액터 타입 이름(`allocs.bump_bytes` · `bump_bytes`)과 proc 이름으로 찾는다. 같은 이름의 액터가 여러 모듈에 있으면 한정자나 제 모듈이
// 가리는 것만 답한다 — 가릴 수 없으면 모른다고 답한다(틀린 서명으로 재느니 재지 않는다).
static const tc_asig_t *asig_find(tc_ctx_t *c, proven_u8str_view_t tname, proven_u8str_view_t proc) {
    proven_u8str_view_t pre, base = tc_base_name(tname, &pre);
    const tc_asig_t *one = NULL, *best = NULL; proven_size_t nact = 0;
    proven_u8str_view_t seen_mod = { 0 }; bool have_seen = false;
    for (proven_size_t i = 0; i < g_nasig; i++) {
        const tc_asig_t *a = &g_asig[i];
        if (!proven_u8str_view_eq(a->actor, base) && !proven_u8str_view_eq(a->actor, tname)) continue;
        if (!have_seen || !proven_u8str_view_eq(seen_mod, a->mod)) { nact++; seen_mod = a->mod; have_seen = true; }
        if (!proven_u8str_view_eq(a->proc, proc)) continue;
        one = a;
        if ((pre.size && proven_u8str_view_eq(a->mod, pre)) || (!pre.size && c->curmod.size && proven_u8str_view_eq(a->mod, c->curmod))) best = a;
    }
    return best ? best : (nact == 1 ? one : NULL);
}

static ty_t tc_infer_run_impl(tc_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n,
                         const tc_var_t *env, proven_size_t nenv);
static bool tc_bin2(proven_u8str_view_t v) {
    return veq(v, "add") || veq(v, "sub") || veq(v, "mul") || veq(v, "div") || veq(v, "mod") ||
           veq(v, "eq") || veq(v, "ne") || veq(v, "lt") || veq(v, "le") || veq(v, "gt") || veq(v, "ge");
}

// 문자열 리터럴을 자르거나 감싸면 그 코드 단위의 슬라이스다(`"…"` 는 `slice u8`) — 폭을 잃으면 `slice u32` 자리에 들어간다(W-20261230-1330)
static ty_t tc_slice_of_str(ty_t st) { ty_t sl = tk(TK_SLICE); sl.ebits = st.sbits; return sl; }

// 납작한 줄 하나를 인자 수 2 의 산술 · 비교로 읽는다 — 그 밖의 낱말은 한 마디로 잰다
static ty_t tc_prefix2(tc_ctx_t *c, low_cst_t *const *k, proven_size_t *pos, proven_size_t end, const tc_var_t *env, proven_size_t nenv) {
    if (*pos >= end) return tk(TK_UNKNOWN);
    const low_cst_t *h = k[(*pos)++];
    if (h->kind == LOW_CST_ATOM && tc_bin2(h->tok.lex)) {
        ty_t a = tc_prefix2(c, k, pos, end, env, nenv), b = tc_prefix2(c, k, pos, end, env, nenv);
        if (veq(h->tok.lex, "mod") && a.k != TK_INT && b.k != TK_INT &&
            (a.k == TK_FLOAT || b.k == TK_FLOAT || (a.k == TK_VEC && a.vflt) || (b.k == TK_VEC && b.vflt))) {
            // 아래 전위 셈의 `mod` 규칙과 같다(2026-11-02 · W-20261102-1931) — 납작한 줄로 들어와도 같은 답을 낸다
            tc_emit(c, "E-TYPE-KIND",
                    "`mod` is an INTEGER operation and it was given a FLOATING-POINT value — the floating-point remainder is "
                    "`math.fmod` (`use math .`); floating-point lanes have no remainder (canon §6.2.11 (3a)). This used to "
                    "pass `--check` and stop at run time on every back end", h->line);
            ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
        }
        bool cmp = veq(h->tok.lex, "eq") || veq(h->tok.lex, "ne") || veq(h->tok.lex, "lt") || veq(h->tok.lex, "le") ||
                   veq(h->tok.lex, "gt") || veq(h->tok.lex, "ge");
        g_cmp_eq = veq(h->tok.lex, "eq") || veq(h->tok.lex, "ne");
        return tc_binop(c, a, b, cmp, h->line);
    }
    return tc_infer(c, h, env, nenv);
}
// 감싼 것의 알맹이 — `some_value` · `ok_value` · `try` 가 꺼내는 것(RFC-0148 S5). 모르면 «모름».
ty_t tc_payload_of(ty_t w) {
    if (w.k != TK_WRAPPED) return tk(TK_UNKNOWN);
    if (w.pbits && (w.pk == TK_INT || w.pk == TK_FLOAT)) { ty_t pv = w.pk == TK_INT ? tk_int(w.pbits, w.psign) : (ty_t){ .k = TK_FLOAT, .bits = w.pbits }; pv.nominal = w.pnom; return pv; }
    if (w.pk == TK_BOOL) return tk(TK_BOOL);
    if (w.pk == TK_SLICE) { ty_t sl = tk(TK_SLICE); sl.ebits = w.ebits; sl.esign = w.esign; sl.eflt = w.eflt; sl.enom = w.enom; return sl; }
    if (w.pk == TK_WRAPPED) {
        ty_t in = tk(TK_WRAPPED); in.wrap = w.pwrap; in.pk = w.ipk;
        if (w.ipk == TK_INT || w.ipk == TK_FLOAT) { in.pbits = w.pbits; in.psign = w.psign; in.pnom = w.pnom; }
        return in;
    }
    if (w.nname.size) { ty_t pv = tk(TK_NAMED); pv.nname = w.nname; pv.targ = w.targ; return pv; }
    if (w.pname.size) { ty_t pv = tk(TK_NAMED); pv.nname = w.pname; return pv; }
    return tk(TK_UNKNOWN);
}

// 빌트인 op 의 인자 수(표 하나 — low_arity.h). 모르면 -1
static int tc_builtin_arity(proven_u8str_view_t v) {
#define X(nm, w, a) if (veq(v, #nm)) return (a);
    LOW_BUILTINS_CORE(X)
#undef X
    return -1;
}
ty_t tc_infer_run(tc_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n,
                         const tc_var_t *env, proven_size_t nenv) {
    ty_t t = tc_infer_run_impl(c, k, start, n, env, nenv);
    if (t.k == TK_UNKNOWN && n) {
        tc_unk_mark(k[start]);
        // 머리 낱말이 op 도, 지역 이름도, 빌트인 연산도 아니면 그 이름을 이름 검사(또는 하강층)가 거절한다
        //   (`E-NAME-…` · `E-BUILTIN-BARE`) — S5 가 같은 자리에 «모름» 을 덧붙이지 않는다
        if (k[start]->kind == LOW_CST_ATOM && k[start]->tok.kind == LOW_TOK_IDENT && k[start]->tok.kw == LOW_KW_NONE && n >= 2 &&
            !sig_find_at(c, k[start]) && !low_ir_is_builtin_op(k[start]->tok.lex)) {
            bool fnd = false; (void)env_find(env, nenv, k[start]->tok.lex, &fnd);
            if (!fnd && tc_builtin_arity(k[start]->tok.lex) < 0) t.bydecl = true;
        }
        // 인자 수가 모자란 빌트인 op 은 여기서 `E-IR-ARITY` 로 먼저 알린다(RFC-0175 안 A) —
        //   하강층까지 미루면 바깥 셈이 `E-TYPE-UNKNOWN` 을 대신 말해 잘못된 수정을 유도한다.
        //   (초과 인자는 평면 모드 `guard ge ... else ...` 같은 미정규화 폼이 있어 하강층이 그대로 말한다.)
        if (k[start]->kind == LOW_CST_ATOM && !sig_find(c, k[start]->tok.lex)) {
            int ar = tc_builtin_arity(k[start]->tok.lex);
            if (ar >= 0 && (proven_size_t)ar != n - 1) {
                if (n - 1 < (proven_size_t)ar) {
                    const low_cst_t *last = (n >= 2) ? k[start + n - 1] : NULL;
                    while (last && last->kind == LOW_CST_GROUP && last->nkids == 1) last = last->kids[0];
                    proven_u8str_view_t lt = (last && last->kind == LOW_CST_ATOM) ? last->tok.lex : (proven_u8str_view_t){ 0 };
                    if (lt.size)
                        tc_emitf(c, "E-IR-ARITY", k[start]->line,
                                 "`{}` takes {} operand(s), got {} — expression closed after `{}`",
                                 low_sv((const char *)k[start]->tok.lex.ptr, (int)k[start]->tok.lex.size),
                                 PROVEN_ARG((unsigned)ar),
                                 PROVEN_ARG((unsigned)(n - 1)),
                                 low_sv((const char *)lt.ptr, (int)(lt.size > 40 ? 40 : lt.size)));
                    else
                        tc_emitf(c, "E-IR-ARITY", k[start]->line,
                                 "`{}` takes {} operand(s), got {}",
                                 low_sv((const char *)k[start]->tok.lex.ptr, (int)k[start]->tok.lex.size),
                                 PROVEN_ARG((unsigned)ar),
                                 PROVEN_ARG((unsigned)(n - 1)));
                    t.bydecl = true;
                    t.undecl = true;
                } else {
                    t.bydecl = true;
                }
            }
        }
    }
    return t;
}
static ty_t tc_infer_run_impl(tc_ctx_t *c, low_cst_t *const *k, proven_size_t start, proven_size_t n,
                         const tc_var_t *env, proven_size_t nenv) {
    if (n == 0) return tk(TK_UNIT);
    if (n == 1) return tc_infer(c, k[start], env, nenv);
    // ★ RFC-0148 S4 (2026-10-14) — 원자 연산의 선택 절 `order <이름>`(RFC-0018 §6.1)은 정규화 뒤 폼 **바깥**에 남는다:
    //   `atomic_load c. 0 order relaxed .` = [폼, order, relaxed]. 그 꼴을 몰라 앞의 폼을 아예 재지 않았다(`let x u8 …` 가 섰다).
    if (n == 3 && k[start]->kind != LOW_CST_ATOM && k[start + 1]->kind == LOW_CST_ATOM && veq(k[start + 1]->tok.lex, "order") &&
        k[start + 2]->kind == LOW_CST_ATOM)
        return tc_infer(c, k[start], env, nenv);
    // ★ RFC-0148 S5 — 납작한 줄의 산술 · 비교(`add 14 add 30 45`): 인자 수 2 로 차례로 읽는다(하강층이 인자 수 표로 하는 것과 같다).
    //   정규화된 나무에서는 폼으로 묶여 오지만, 옛 표면을 읽는 단위 시험의 생성기는 납작한 줄을 낸다.
    if (n > 3 && k[start]->kind == LOW_CST_ATOM && tc_bin2(k[start]->tok.lex) && !sig_find(c, k[start]->tok.lex)) {
        proven_size_t pos = start;
        ty_t t = tc_prefix2(c, k, &pos, start + n, env, nenv);
        if (pos == start + n) return t;
    }
    // [lit, (<구조체> 몸)] 꼴의 줄(파이프 `with` 의 값 따위)
    if (n == 2 && k[start]->kind == LOW_CST_ATOM && k[start]->tok.kw == LOW_KW_LIT) {
        const low_cst_t *r = k[start + 1];
        while (r->kind == LOW_CST_GROUP && r->nkids == 1) r = r->kids[0];
        if (r->kind == LOW_CST_FORM && r->nkids >= 2 && r->kids[0]->kind == LOW_CST_ATOM && r->kids[r->nkids - 1]->kind == LOW_CST_BLOCK) {
            ty_t t = ty_of_word(r->kids[0]->tok.lex);
            if (t.k == TK_NAMED) { t.nname = r->kids[0]->tok.lex; t.lit = true; return t; }
        }
    }
    // 낱말 줄로 온 구조체 리터럴 [lit, <구조체>, 몸] — 폼으로 온 것과 같다(RFC-0148 S5)
    if (n >= 3 && k[start]->kind == LOW_CST_ATOM && k[start]->tok.kw == LOW_KW_LIT && k[start + 1]->kind == LOW_CST_ATOM &&
        k[start + n - 1]->kind == LOW_CST_BLOCK && !veq(k[start + 1]->tok.lex, "array") && !veq(k[start + 1]->tok.lex, "slice") &&
        !veq(k[start + 1]->tok.lex, "vec")) {
        ty_t t = ty_of_word(k[start + 1]->tok.lex);
        if (t.k == TK_NAMED) { t.nname = k[start + 1]->tok.lex; return t; }
    }
    if (k[start]->kind == LOW_CST_ATOM && k[start]->tok.kw == LOW_KW_EXPR)
        return tc_infer_expr(c, k + start + 1, n - 1, env, nenv);
    if (k[start]->kind == LOW_CST_ATOM) {
        if (k[start]->tok.kw == LOW_KW_SEND && n >= 3 && k[start + 2]->kind == LOW_CST_ATOM) {
            ty_t tt = tc_infer(c, k[start + 1], env, nenv);
            const tc_asig_t *as = (tt.k == TK_NAMED && tt.nname.size) ? asig_find(c, tc_canon_name(tt.nname), k[start + 2]->tok.lex) : NULL;
            for (proven_size_t i = 3; i < n; i++) {
                ty_t at = tc_infer(c, k[start + i], env, nenv);
                if (as && i - 3 < as->nparams)
                    tc_flag(c, compat(as->params[i - 3], at), "E-TYPE-ARG", "the argument sent to the actor's proc does not match its parameter",
                            k[start + i]->line ? k[start + i]->line : k[start]->tok.line);
                if (as && i - 3 < as->nparams) tc_push_ctx(k, start + i, 1, as->params[i - 3], at);
            }
            if (as) return as->ret;
            // 액터는 아는데 그 처리기가 없으면 하강층이 `E-IR-UNDEF` 로 말한다 — S5 가 «모름» 을 덧붙이지 않는다
            { ty_t u = tk(TK_UNKNOWN); if (tt.k == TK_NAMED && tt.nname.size) u.bydecl = true; return u; }
        }
        // a fresh borrow: `ref X` / `mut_ref X` (core type conservative, rk known)
        if (veq(k[start]->tok.lex, "ref") || veq(k[start]->tok.lex, "mut_ref")) {
            // ★ RFC-0148 S5 — 빌린 것의 타입은 빌린 값의 타입이다(참조 표시만 붙는다). 전에는 핵이 «모름» 이라 `mut_ref u64` 자리에 무엇이든 섰다.
            ty_t t = n >= 2 ? tc_infer_run(c, k, start + 1, n - 1, env, nenv) : tk(TK_UNKNOWN);
            if (t.k == TK_INT || t.k == TK_FLOAT) { t.lit = false; t.has_rng = false; }
            t.rk = veq(k[start]->tok.lex, "mut_ref") ? 2 : 1;
            return t;
        }
        // ★ 순수 내장 op 의 **반환 타입**. 이것이 없어서 `index d 0` 이 TK_UNKNOWN 이 되고,
        //   그 위의 `try` 가 보수적으로 통과했다(변이 지표가 그것을 잡아냈다).
        //   보수적으로: 확실히 아는 것만 적는다.
        {
            proven_u8str_view_t h2 = k[start]->tok.lex;
            if (veq(h2, "len") || veq(h2, "bitset_count") || veq(h2, "stack_count") || veq(h2, "capacity")) {
                for (proven_size_t q = 1; q < n; q++) {
                    ty_t at = tc_infer(c, k[start + q], env, nenv);
                    // RFC-0149 L4 — `alloc_bytes … capacity <n>` 의 `n` 은 바이트 수다: `usize`.
                    if (veq(h2, "capacity") && at.k == TK_INT && !at.lit && at.bits && at.nominal != 1) {
                        tc_emit(c, "E-TYPE-NOMINAL", "a capacity is a `usize` — this one has a fixed-width integer type. Declare it `usize`, or write "
                                "`cast usize <value> .`", k[start]->tok.line);
                    }
                }
                { ty_t ut = tk_int(low_ir_target()->addr_bits, false); ut.nominal = 1; return ut; }   // RFC-0149 — `usize`
            }
            // RFC-0149 L4 — 크기 · 정렬 · 조각 수 · 레인 수도 `usize` 다(전에는 타입이 «모름» 이어서 어느 선언에나 들어갔다).
            if (!sig_find(c, h2) && (veq(h2, "size_of") || veq(h2, "align_of") || veq(h2, "offset_of") || veq(h2, "native_lanes"))) {
                ty_t ut = tk_int(low_ir_target()->addr_bits, false); ut.nominal = 1; return ut;
            }
            // ★ RFC-0132 T2b-3b — `field <레코드> <칸>` 이 **타입 있는 슬라이스 칸**(배열 칸 · `slice u32` 칸)이면 그 타입을 준다.
            //   없으면 그 위의 `index` 가 원소를 u8 로 보았다(`array f64 2` 칸의 원소가 u8 로 읽혔다). 좁게: 타입 있는 슬라이스만.
            // ★★★ RFC-0148 S4 — **칸에서 읽은 값의 타입은 그 칸의 선언이다** — 어느 칸이든, 어느 식의 칸이든(`field field a. b . c .`).
            //   전에는 타입 있는 슬라이스 칸만 답했다: `let n u8 field q. total . .`(`total u64`)이 섰다. 하강층은 S2 부터 알고 있었다.
            // ★ RFC-0148 S4 (2026-10-14) — `method <받는 값> <이름> <인자…>` 는 받는 값의 타입에 딸린 op `<타입>.<이름>` 을 부른다(하강층이
            //   그렇게 푼다). 검사층은 이 낱말을 몰라 결과가 «모름» 이었다. 받는 값이 이름 하나이고 그 타입의 op 이 있을 때만 답한다.
            if (veq(h2, "method") && n >= 3 && !sig_find(c, h2) && k[start + 2]->kind == LOW_CST_ATOM) {
                // 받는 값 뒤로 낱말 원자가 이어지는 동안이 칸 경로 + 이름이고 마지막이 이름이다(하강층과 같은 규칙) · 받는 값이 폼이면 사슬이다
                ty_t rt = tc_infer(c, k[start + 1], env, nenv);
                proven_size_t ne = start + 2;
                while (ne + 1 < start + n && k[ne + 1]->kind == LOW_CST_ATOM && k[ne + 1]->tok.kind == LOW_TOK_IDENT && k[ne + 1]->tok.kw == LOW_KW_NONE) {
                    bool fnd = false; (void)env_find(env, nenv, k[ne + 1]->tok.lex, &fnd);
                    if (fnd) break;                                   // 지역 이름이면 인자다
                    const tc_struct_t *st = rt.k == TK_NAMED && rt.nname.size ? struct_find(c, rt.nname) : NULL;
                    if (!st) break;
                    bool got = false;
                    for (proven_size_t z = 0; z < st->nf; z++)
                        if (proven_u8str_view_eq(st->fname[z], k[ne]->tok.lex)) { low_refs_note(LOW_REF_READ, st->mod, st->name, st->fname[z], c->curform, &k[ne]->tok); rt = st->fty[z]; got = true; break; }
                    if (!got) break;
                    ne++;
                }
                for (proven_size_t q = ne + 1; q < start + n; q++) (void)tc_infer(c, k[q], env, nenv);
                if (ne != start + 2) {   // 칸 경로를 지났다 — 이름은 ne 의 것
                    if (rt.k == TK_NAMED && rt.nname.size) {
                        proven_u8str_view_t tb = tc_base_name(rt.nname, NULL), mn = k[ne]->tok.lex; char nb[256];
                        proven_u8str_view_t qv;
                        if (low_qname(nb, sizeof nb, tb, mn, &qv)) {
                            const tc_sig_t *ms = sig_find(c, qv);
                            if (ms) { low_refs_note(LOW_REF_CALL, ms->mod, ms->name, ms->name, c->curform, &k[ne]->tok); return ms->ret; }
                        }
                    }
                    return tk(TK_UNKNOWN);
                }
                if (rt.k == TK_NAMED && rt.nname.size) {
                    proven_u8str_view_t tb = tc_base_name(rt.nname, NULL), mn = k[start + 2]->tok.lex;
                    char nb[256];
                    proven_u8str_view_t qv;
                    if (low_qname(nb, sizeof nb, tb, mn, &qv)) {
                        const tc_sig_t *ms = sig_find(c, qv);
                        if (ms) { low_refs_note(LOW_REF_CALL, ms->mod, ms->name, ms->name, c->curform, &k[start + 2]->tok); return ms->ret; }
                    }
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;   // 그 타입에 그 메서드가 없다 — `E-METHOD-UNDEF` 가 말한다
                }
                return tk(TK_UNKNOWN);
            }
            //   `read_volatile <묶음> <레지스터>` 도 같은 칸을 읽는다(§7.6 — 다른 것은 합치거나 없애지 않는다는 것뿐이다).
            // 여러 단 `field r. a b .` — 칸을 차례로 따라간다(RFC-0148 S5)
            if (veq(h2, "field") && n >= 4 && !sig_find(c, h2)) {
                ty_t rt = tc_infer(c, k[start + 1], env, nenv);
                proven_size_t q0 = 2;
                // 값이 폼으로 묶이지 않고 낱말 줄로 왔으면(`field some_value some lit pt2 do … end . . px .`) 마지막 낱말이 칸이다
                if (k[start + 1]->kind == LOW_CST_ATOM && k[start + 1]->tok.kind == LOW_TOK_IDENT && rt.k == TK_UNKNOWN) {
                    bool fnd = false; (void)env_find(env, nenv, k[start + 1]->tok.lex, &fnd);
                    if (!fnd) { rt = tc_infer_run(c, k, start + 1, n - 2, env, nenv); q0 = n - 1; }
                }
                for (proven_size_t q = q0; q < n; q++) {
                    if (k[start + q]->kind != LOW_CST_ATOM) return tk(TK_UNKNOWN);
                    if (rt.k == TK_SLICE && k[start + q]->tok.kind == LOW_TOK_NUMBER) {   // 숫자 칸 = 첨자
                        if (rt.erow) { rt.erow--; rt.erowh = 0; continue; }
                        if (rt.ebits) { ty_t ev = rt.eflt ? (ty_t){ .k = TK_FLOAT, .bits = rt.ebits } : tc_elem_int(rt.ebits, rt.esign); ev.nominal = rt.enom; rt = ev; continue; }
                        if (rt.nname.size) { ty_t ev = tk(TK_NAMED); ev.nname = rt.nname; rt = ev; continue; }
                        return tk(TK_UNKNOWN);
                    }
                    const tc_struct_t *st = rt.k == TK_NAMED && rt.nname.size ? struct_find(c, rt.nname) : NULL;
                    if (!st && rt.k == TK_NAMED && rt.nname.size) st = struct_find(c, tc_canon_name(rt.nname));
                    if (!st) return tk(TK_UNKNOWN);
                    bool got = false;
                    for (proven_size_t z = 0; z < st->nf; z++)
                        if (proven_u8str_view_eq(st->fname[z], k[start + q]->tok.lex)) { low_refs_note(LOW_REF_READ, st->mod, st->name, st->fname[z], c->curform, &k[start + q]->tok); rt = st->fty[z]; rt.is_mut = false; got = true; break; }
                    if (!got) return tk(TK_UNKNOWN);
                }
                return rt;
            }
            if ((veq(h2, "field") || veq(h2, "read_volatile")) && n == 3 && k[start + 2]->kind == LOW_CST_ATOM && !sig_find(c, h2)) {
                ty_t rt = tc_infer(c, k[start + 1], env, nenv);
                // 숫자 칸은 슬라이스의 첨자다(`field s. 0 .` ≡ `idx s. 0 .`)
                if (rt.k == TK_SLICE && k[start + 2]->tok.kind == LOW_TOK_NUMBER) {
                    if (rt.erow) { rt.erow--; rt.erowh = 0; return rt; }
                    if (rt.ebits) { if (rt.eflt) return (ty_t){ .k = TK_FLOAT, .bits = rt.ebits }; ty_t ev = tc_elem_int(rt.ebits, rt.esign); ev.nominal = rt.enom; return ev; }
                    if (rt.nname.size) { ty_t ev = tk(TK_NAMED); ev.nname = rt.nname; return ev; }
                    return tk(TK_UNKNOWN);
                }
                const tc_struct_t *st = rt.k == TK_NAMED && rt.nname.size ? struct_find(c, rt.nname) : NULL;
                if (!st && rt.k == TK_NAMED && rt.nname.size) st = struct_find(c, tc_canon_name(rt.nname));   // 투명 별칭(`type p2 pt .`)
                if (!st && rt.k == TK_NAMED && rt.nname.size)   // `newtype spot pt .` — 이름은 다르고 칸은 핵의 것이다
                    TCX_EACH(q, g_ntsix, g_nts, g_nnts, name, rt.nname) { st = struct_find(c, g_nts[q].target); if (st) break; }
                if (st) for (proven_size_t q = 0; q < st->nf; q++)
                    if (proven_u8str_view_eq(st->fname[q], k[start + 2]->tok.lex)) { low_refs_note(LOW_REF_READ, st->mod, st->name, st->fname[q], c->curform, &k[start + 2]->tok); ty_t ft = st->fty[q]; ft.is_mut = false; return ft; }
            }
            // ★★★ RFC-0149 L4 (2026-10-13) — **비트 연산의 결과에도 타입이 있다.** 전에는 «폭 모르는 정수» 여서 `usize` 와 `u64` 가
            //   `bit_and` · `shr` 를 한 번 거치면 섞였고, 그 결과는 어느 선언에나 들어갔다. 두 피연산자의 타입이 같으면 그 타입,
            //   한쪽이 리터럴이면 다른 쪽의 타입, `usize` · `idiff` 와 고정 폭이 만나면 셈과 같이 거절한다. 폭만 다른 고정 폭끼리도
            //   이제 셈과 같다(아래 · RFC-0148 S4). 시프트의 결과는 왼쪽 피연산자의 타입이다.
            if (!sig_find(c, h2) && n == 3 && (veq(h2, "bit_and") || veq(h2, "bit_or") || veq(h2, "bit_xor"))) {
                ty_t a = tc_infer(c, k[start + 1], env, nenv), b = tc_infer(c, k[start + 2], env, nenv);
                bool ba_ = tc_enum_as_num(c, a, "E-TYPE-KIND", k[start]->line);
                bool bb_ = tc_enum_as_num(c, b, "E-TYPE-KIND", k[start]->line);
                if (ba_ || bb_) { ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u; }
                // ★ 2026-11-25 (RFC-0157 §8-17 · 소유자 «2번 추천대로») — `vec` 에서는 레인마다(정본 §6.2.11 (3a)). 부동 레인에는 비트가 없다.
                // ★ 2026-12-29 (소유자 «1번으로» · 정본 §6.2.11 (3c)) — 가림막 둘이면 레인마다의 논리이고, 답도 가림막이다.
                if (a.k == TK_MASK || b.k == TK_MASK) {
                    ty_t o = a.k == TK_MASK ? b : a;
                    if (o.k == TK_MASK) {
                        if (a.lanes != b.lanes) tc_emit(c, "E-TYPE-LANES", "the two masks have different lane counts", k[start]->line);
                        return a;
                    }
                    if (o.k != TK_UNKNOWN && o.k != TK_NAMED)
                        tc_emit(c, "E-TYPE-MASK", "a mask is combined with another mask of the same lane count — not with a number, a bool or a vector (canon §6.2.11 (3c))", k[start]->line);
                    return a.k == TK_MASK ? a : b;
                }
                if (a.k == TK_VEC || b.k == TK_VEC) {
                    if (a.k != TK_VEC || b.k != TK_VEC || a.vflt || b.vflt) {
                        tc_emit(c, "E-TYPE-KIND", "a lane bit operation takes two integer vectors of the same shape (canon §6.2.11 (3a))", k[start]->line);
                        ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                    }
                    return tc_binop(c, a, b, false, k[start]->line);
                }
                if (a.k == TK_BOOL || b.k == TK_BOOL) {   // ★ 2026-11-11 (W-20261111-0940 O2 · 정본 §6.3.10) — 참거짓의 «그리고» 는 `and` 다
                    tc_emit(c, "E-TYPE-KIND", "bit operations take integers, and a bool is not a number (canon §6.3.10) — for truth values "
                            "write `and` / `or` / `ne`", k[start]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                if (a.k == TK_INT && b.k == TK_INT) {
                    tc_push_ctx(k, start + 1, 1, b, a);   // RFC-0148 §8-11
                    tc_push_ctx(k, start + 2, 1, a, b);
                    if (a.lit && !b.lit) { return b; }
                    if (b.lit && !a.lit) { return a; }
                    // RFC-0148 S4 — 한쪽의 폭을 모르면(무타입 리터럴을 민 `shl 1 n.` 따위) 아는 쪽의 타입이다 — 하강층의 join 과 같다
                    if (!a.bits && b.bits && !b.lit) { b.has_rng = false; return b; }
                    if (!b.bits && a.bits && !a.lit) { a.has_rng = false; return a; }
                    if (!a.lit && !b.lit && a.bits && b.bits) {
                        if (a.nominal != b.nominal && (a.nominal == 1 || b.nominal == 1)) {
                            return tc_binop(c, a, b, false, k[start]->line);
                        }
                        if (a.bits == b.bits && a.sign == b.sign && a.nominal == b.nominal) { a.has_rng = false; return a; }
                        // 폭이나 부호만 다르면 **셈과 같은 규칙**이다(정본 §6.3.5 (1″) · 2026-10-14 소유자 «덧셈과 같은 규칙»): 넓히기로 비교할 수
                        //   있으면 넓은 쪽, 없으면 거절. 전에는 «폭 모름» 이라 `u64` 와 `i8` 을 섞어도, 그 결과를 `u8` 에 담아도 섰다.
                        a.has_rng = false; b.has_rng = false;
                        return tc_binop(c, a, b, false, k[start]->line);
                    }
                }
                return tk_int(0, false);
            }
            if (!sig_find(c, h2) && n == 3 && (veq(h2, "shl") || veq(h2, "shr") || veq(h2, "wrap_shl") || veq(h2, "wrap_shr") ||
                                               veq(h2, "rotl") || veq(h2, "rotr"))) {
                ty_t a = tc_infer(c, k[start + 1], env, nenv), sb = tc_infer(c, k[start + 2], env, nenv);
                bool ba_ = tc_enum_as_num(c, a, "E-TYPE-KIND", k[start]->line);
                bool bsb_ = tc_enum_as_num(c, sb, "E-TYPE-KIND", k[start]->line);
                if (ba_ || bsb_) { ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u; }
                // ★★ 미는 칸 수는 **부호 없는 정수 타입**이다 (2026-11-08 · 정본 §6.3.5 (4) · BTS 02 §2.5 · RFC-0153 §8-9).
                //   부호 있는 칸 수는 음수일 수 있고, 그 뜻(반대로 밀기? 감기? 멈춤?)을 언어마다 달리 골랐다. 실행 때 멈추던 것을
                //   검사에서 거른다 — 부호 있는 값을 칸 수로 쓰려면 명시적으로 바꾼다. 리터럴은 자리의 타입을 받으므로 그대로 선다
                //   (음수 리터럴은 따로 E-SHIFT-RANGE). 돌리기(`rotl` · `rotr`)는 칸 수를 폭으로 나눈 나머지로 쓰므로 이 규칙에 들지 않는다.
                // ★ 2026-11-25 (RFC-0157 §8-17) — 레인 시프트는 `wrap_shl` · `wrap_shr` 만: 칸 수는 같은 모양의 `vec` 이고 레인마다 그 폭으로 가린다
                //   (스칼라 `wrap_*` 그대로 — 부호 있는 칸 수 레인도 아랫 비트만 쓰므로 E-SHIFT-SIGNED 에 들지 않는다). 멈추는 `shl` · `shr` 과
                //   돌리기는 레인에 열지 않았다.
                if (a.k == TK_VEC || sb.k == TK_VEC) {
                    if (!(veq(h2, "wrap_shl") || veq(h2, "wrap_shr")) || a.k != TK_VEC || sb.k != TK_VEC || a.vflt || sb.vflt) {
                        tc_emit(c, "E-TYPE-KIND", "a lane shift is `wrap_shl` / `wrap_shr` over two integer vectors of the same shape — the count "
                                "lanes are masked to the lane width (canon §6.2.11 (3a)); `shl` / `shr` / `rotl` / `rotr` do not take vectors", k[start]->line);
                        ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                    }
                    return tc_binop(c, a, sb, false, k[start]->line);
                }
                if (!veq(h2, "rotl") && !veq(h2, "rotr") && sb.k == TK_INT && !sb.lit && sb.bits && sb.sign) {
                    tc_emitf(c, "E-SHIFT-SIGNED", k[start]->line,
                             "the shift amount of `{}` is a signed integer — a shift count is an UNSIGNED integer type "
                             "(canon 6.3.5 (4)); a negative count has no single meaning. Narrow it on purpose "
                             "(`narrow_try` / `cast` to an unsigned type) or declare it unsigned",
                             low_sv((const char *)h2.ptr, (int)h2.size));
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                if (a.k == TK_INT && !a.lit && a.bits) { a.has_rng = false; return a; }
                return tk_int(0, false);
            }
            // ★★★ RFC-0148 S4 — 시그니처 표가 이미 답한 낱말들: `leading_zeros` · `trailing_zeros` · `byte_swap` 의 결과는 **`a` 의 타입**이고
            //   `bit_cast T a` 의 결과는 `T` 다(§6.3.8). 검사층은 앞의 셋을 «폭 모르는 정수» 로, `bit_cast` 는 «모름» 으로 답하고 있었다.
            //   `count_ones` 도 같다(2026-10-14 소유자 «둘 다 피연산자 타입» — 셋 다 «몇 개» 를 세지만 결과는 `a` 의 폭이다).
            if (!sig_find(c, h2) && n == 2 && (veq(h2, "leading_zeros") || veq(h2, "trailing_zeros") || veq(h2, "byte_swap") || veq(h2, "count_ones"))) {
                ty_t a = tc_infer(c, k[start + 1], env, nenv);
                if (tc_enum_as_num(c, a, "E-TYPE-KIND", k[start]->line)) { ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u; }
                if (a.k == TK_INT && !a.lit && a.bits) { a.has_rng = false; return a; }
                return tk_int(0, false);
            }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "bit_cast") && k[start + 1]->kind == LOW_CST_ATOM) {
                ty_t tgt = ty_of_word(k[start + 1]->tok.lex);
                ty_t bsrc = tc_infer(c, k[start + 2], env, nenv);
                // ★★ 2026-11-11 (W-20261111-0940 O2 · 정본 §8.7 의 표) — `bit_cast` 는 **폭이 같은** 두 스칼라 사이다. 전엔 폭이 달라도 지나
                //   `bit_cast f64 <u32 1>` 이 4.94e-324 를 냈다(위 절반이 어디서 왔는지 말할 수 없는 값).
                if ((tgt.k == TK_INT || tgt.k == TK_FLOAT) && tgt.bits && (bsrc.k == TK_INT || bsrc.k == TK_FLOAT) && bsrc.bits &&
                    !bsrc.lit && bsrc.bits != tgt.bits && !bsrc.nominal && !tgt.nominal)
                    tc_emit(c, "E-TYPE-BITCAST", "`bit_cast` keeps the bits and changes only how they are read, so both sides must have the "
                            "SAME width (canon §8.7) — change the width first with `widen` / `narrow`, then `bit_cast`", k[start]->line);
                // ★ 2026-11-14 (BTS simd_ops `to_int`) — 원천도 스칼라여야 한다(정본 §8.7 의 표 «폭이 같은 두 스칼라 사이»). 전엔 `bit_cast u16 <vec 2 u8>` 이
                //   검사를 지났고 VM 은 실행 중에 멈추고(E-VM-TYPE) 네이티브는 0 을 냈다.
                // ★ 2026-11-25 (RFC-0157 §8-18 · 소유자 «18~20번 모두 추천대로») — 한 예외: 정수 레인의 `vec` 은 **크기가 같은 부호 없는 정수**로
                //   읽을 수 있다(레인 0 이 가장 아랫 비트 — 기계의 바이트 차례와 무관한 수의 뜻, 정본 §8.7.1 (3b)). 반대 방향 · 부호 있는 목표 ·
                //   부동 레인 · 가림막은 열지 않았다(소유자가 고른 것은 «벡터 → 같은 크기의 부호 없는 정수» 뿐).
                if (bsrc.k == TK_VEC && !bsrc.vflt && tgt.k == TK_INT && tgt.bits && !tgt.sign && !tgt.nominal) {
                    if (bsrc.lanes && bsrc.bits && (unsigned)bsrc.lanes * bsrc.bits != tgt.bits)
                        tc_emitf(c, "E-TYPE-BITCAST", k[start]->line,
                                 "`bit_cast` of a vector needs an unsigned integer of the SAME size — this vector has {} lanes of {} bits = {} bits, "
                                 "the target has {} (canon §8.7.1 (3b))", PROVEN_ARG((unsigned)bsrc.lanes), PROVEN_ARG((unsigned)bsrc.bits),
                                 PROVEN_ARG((unsigned)bsrc.lanes * bsrc.bits), PROVEN_ARG((unsigned)tgt.bits));
                    return tgt;
                }
                if (bsrc.k == TK_VEC || bsrc.k == TK_MASK)
                    tc_emit(c, "E-TYPE-BITCAST", "`bit_cast` reads the bits of ONE scalar as another scalar of the same width (canon §8.7) — the one "
                            "exception is an integer-lane vector read as the UNSIGNED integer of the same size (§8.7.1 (3b)); a float-lane vector, a "
                            "mask, a signed target or a scalar → vector is not taken: take the lanes one at a time, or `store` them into bytes", k[start]->line);
                if ((tgt.k == TK_INT || tgt.k == TK_FLOAT) && tgt.bits) return tgt;
                if (tgt.k == TK_BOOL) return tgt;   // 덫 표현이 있는 대상은 배치 검사가 따로 거절한다(E-TYPE-BITCAST)
                return tk(TK_UNKNOWN);
            }
            // ★★★ RFC-0148 S5 (2026-10-14) — 결과 타입이 피연산자에서 나오는 낱말들(검사층이 «모름» 으로 답하던 것).
            //   `value_or w d` — `w` 의 알맹이(모르면 `d` 의 타입) · `deref p` — 가리키는 값 · `ref x` / `mut_ref x` — `x` 를 빌린 것 ·
            //   `view_array T b` — 원소가 `T` 인 슬라이스 · `load s i` / `load_masked` · `splat v` — 원소가 정해진 벡터(레인 수는 받는 자리가 정한다).
            // `pipe` / `bulk` / `parallel bulk` 의 결과 타입 (정본 §6.12 · §6.13):
            //   `count` · `collect` · `compact` → `u64`, `any` · `all` → `bool`, `fold`/`reduce` → 연산/초기값/원소 타입.
            const low_cst_t *pbl = NULL, *psrc = NULL;
            if (!sig_find(c, h2) && (veq(h2, "pipe") || veq(h2, "bulk")) && n >= 2) {
                if (k[start + n - 1]->kind == LOW_CST_BLOCK) { pbl = k[start + n - 1]; psrc = k[start + 1]; }
                else if (n == 2 && k[start + 1]->kind == LOW_CST_FORM && k[start + 1]->nkids &&
                         k[start + 1]->kids[k[start + 1]->nkids - 1]->kind == LOW_CST_BLOCK) {
                    pbl = k[start + 1]->kids[k[start + 1]->nkids - 1];
                    psrc = (k[start + 1]->nkids >= 2) ? k[start + 1]->kids[0] : NULL;
                }
            } else if (!sig_find(c, h2) && veq(h2, "parallel") && n >= 4 &&
                       k[start + 1]->kind == LOW_CST_ATOM && veq(k[start + 1]->tok.lex, "bulk") &&
                       k[start + n - 1]->kind == LOW_CST_BLOCK) {
                pbl = k[start + n - 1];
                psrc = k[start + 2];
                if (n >= 6 && k[start + 3]->kind == LOW_CST_ATOM && veq(k[start + 3]->tok.lex, "min"))
                    (void)tc_infer(c, k[start + 4], env, nenv);
            }
            if (pbl) {
                ty_t src_t = psrc ? tc_infer(c, psrc, env, nenv) : tk(TK_UNKNOWN);
                const low_cst_t *bl = pbl;
                const low_cst_t *tf = bl->nkids ? bl->kids[bl->nkids - 1] : NULL;
                if (tf && tf->kind == LOW_CST_FORM && tf->nkids && tf->kids[0]->kind == LOW_CST_ATOM) {
                    proven_u8str_view_t tw = tf->kids[0]->tok.lex;
                    if (veq(tw, "count") || veq(tw, "collect") || veq(tw, "compact")) return tk_int(64, false);
                    if (veq(tw, "any") || veq(tw, "all")) return tk(TK_BOOL);
                    if ((veq(tw, "fold") || veq(tw, "reduce")) && tf->nkids >= 3 && tf->kids[2]->kind == LOW_CST_ATOM) {
                        const tc_sig_t *fs = sig_find_at(c, tf->kids[2]);
                        if (fs) return fs->ret;
                        ty_t it = tc_infer(c, tf->kids[1], env, nenv);
                        if (it.k != TK_UNKNOWN && !it.lit) return it;
                        for (proven_size_t sj = bl->nkids - 1; sj-- > 0; ) {
                            const low_cst_t *st = bl->kids[sj];
                            if (!st || st->kind != LOW_CST_FORM || st->nkids < 2 || st->kids[0]->kind != LOW_CST_ATOM) continue;
                            proven_u8str_view_t sw = st->kids[0]->tok.lex;
                            if (veq(sw, "map") || veq(sw, "enumerate")) {
                                const tc_sig_t *ms = sig_find_at(c, st->kids[1]);
                                if (ms) return ms->ret;
                                break;
                            }
                            if (veq(sw, "zip") && st->nkids >= 3) {
                                const tc_sig_t *zs = sig_find_at(c, st->kids[2]);
                                if (zs) return zs->ret;
                                break;
                            }
                        }
                        if (src_t.k == TK_NAMED && src_t.ebits) {
                            ty_t ev = src_t.eflt ? (ty_t){ .k = TK_FLOAT, .bits = src_t.ebits } : tc_elem_int(src_t.ebits, src_t.esign);
                            ev.nominal = src_t.enom;
                            return ev;
                        }
                        return it;
                    }
                }
                if (tf && tf->kind == LOW_CST_ATOM && veq(tf->tok.lex, "count")) return tk_int(64, false);
                return tk(TK_UNKNOWN);
            }
            // `include_text "<경로>"` — 번역 때 읽는 파일의 바이트: 문자열 리터럴과 같은 읽기 전용 `slice u8`(RFC-0015 §6.4 · 2026-10-31)
            if (!sig_find(c, h2) && n == 2 && veq(h2, "include_text")) { ty_t st = tk(TK_NAMED); st.slit = true; st.sbits = 8; return st; }
            // `config <이름>` — 번역 시점의 상수(빌드 선택지): `bool` 선택지는 bool, `int` · `choice` 는 무타입 정수 상수다(D3)
            if (!sig_find(c, h2) && n == 2 && veq(h2, "config") && k[start + 1]->kind == LOW_CST_ATOM) {
                proven_u8str_view_t on = k[start + 1]->tok.lex;
                for (proven_size_t q = 0; q < g_tc_nopt; q++)
                    if (proven_u8str_view_eq(g_tc_opt[q].name, on)) {
                        if (g_tc_opt[q].isbool) return tk(TK_BOOL);
                        ty_t t = tk_int(0, false); t.lit = true; t.val = 0;
                        // ★ RFC-0154 §8-21 (2026-10-30) — 고른 **값**을 싣는다: 받는 자리가 리터럴처럼 잰다. 전에는 0 을 실어 `hz` 가 1000 이어도
                        //   `u8` 자리를 지나갔다.
                        proven_i64 ov;
                        if (low_ir_option_int(on, &ov)) { if (ov < 0) { t.neg = true; t.val = (proven_u64)0 - (proven_u64)ov; } else t.val = (proven_u64)ov; }
                        return t;
                    }
                return tk(TK_UNKNOWN);
            }
            // `isa <값> <갈래>` — 참거짓 · `encode <짜임> <값>` — 바이트(`slice u8`) · `try_view T b` — `option` · `seg ss i` — 조각(원소는 조각 뷰의 것)
            if (!sig_find(c, h2) && n == 3 && veq(h2, "isa")) { (void)tc_infer(c, k[start + 1], env, nenv); return tk(TK_BOOL); }
            if (!sig_find(c, h2) && n == 3 && (veq(h2, "encode") || veq(h2, "encode_canonical"))) { (void)tc_infer(c, k[start + 2], env, nenv); return tc_slice_of_elem(tk_int(8, false)); }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "try_view")) {
                (void)tc_infer(c, k[start + 2], env, nenv);
                ty_t w = tk(TK_WRAPPED); w.wrap = 1;
                if (k[start + 1]->kind == LOW_CST_ATOM) { w.nname = k[start + 1]->tok.lex; }
                return w;
            }
            // `nonzero_of a` — `option nonzero T`(표): 알맹이는 `a` 의 타입이다
            if (!sig_find(c, h2) && n == 2 && veq(h2, "nonzero_of")) {
                ty_t a0 = tc_infer(c, k[start + 1], env, nenv);
                if (a0.k == TK_FLOAT || a0.k == TK_BOOL) {   // ★ 2026-11-11 (O2) — 0 이 아님의 보장은 정수 나눗셈의 것이다(정본 §6.3.6 (2a)) · 전엔 실행 중에 멈췄다
                    tc_emit(c, "E-TYPE-KIND", "`nonzero_of` takes an INTEGER — it backs `div_nz`, an integer division (canon §6.3.6 (2a))", k[start]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                ty_t w = tk(TK_WRAPPED); w.wrap = 1; tc_wrap_payload(&w, a0); w.pnz = true; return w;
            }
            // ★ W-20261115-0229 D7 — 값을 지닌 갈래를 짓는 `<열거>.<갈래> <값>…`: 값마다 그 칸의 타입과 견준다(정본 §6.2.19 (2)). 전엔 재지 않아
            //   `u8` 칸에 300 이 그대로 들어갔다(제네릭이 아닌 열거형에서도 — VM 이 `{$t 0, v 300}` 을 찍었다). 값의 타입은 그 열거다.
            if (!sig_find(c, h2) && n >= 2 && k[start]->tok.kind == LOW_TOK_IDENT) {
                proven_u8str_view_t vn = h2, en = { 0 };
                for (proven_size_t q = vn.size; q > 0; q--)
                    if (vn.ptr[q - 1] == (proven_byte_t)'.') { en = (proven_u8str_view_t){ vn.ptr, q - 1 }; vn = (proven_u8str_view_t){ vn.ptr + q, vn.size - q }; break; }
                if (en.size) {
                    proven_u8str_view_t eb = tc_base_name(en, NULL);
                    const tc_variant_t *vv = variant_find(eb, vn);
                    if (vv && vv->np && proven_u8str_view_eq(vv->en, eb) && n - 1 == vv->np) {
                        for (proven_size_t q = 0; q < vv->np; q++) {
                            ty_t at = tc_infer(c, k[start + 1 + q], env, nenv);
                            if (vv->pt[q].k != TK_UNKNOWN && at.k != TK_UNKNOWN)
                                tc_flag(c, compat(vv->pt[q], at), "E-TYPE-ARG",
                                        "a value given to an enum variant does not match the type that variant declares for it (canon §6.2.19 (2)) — "
                                        "the payload is checked like an op's argument", k[start]->line);
                            tc_push_ctx(k, start + 1 + q, 1, vv->pt[q], at);
                        }
                        ty_t et = tk(TK_NAMED); et.nname = vv->en; return et;
                    }
                }
            }
            // `payload <값> <갈래> <칸>` — 그 갈래의 그 칸의 타입
            if (!sig_find(c, h2) && n == 4 && veq(h2, "payload") && k[start + 2]->kind == LOW_CST_ATOM && k[start + 3]->kind == LOW_CST_ATOM) {
                ty_t sv = tc_infer(c, k[start + 1], env, nenv);
                proven_u8str_view_t en = sv.k == TK_NAMED ? tc_base_name(sv.nname, NULL) : (proven_u8str_view_t){ 0 };
                const tc_variant_t *vv = variant_find(en, tc_base_name(k[start + 2]->tok.lex, NULL));
                if (vv) {
                    // 칸 이름의 자리를 찾는다 — 선언의 짝(칸 타입)을 다시 읽는다
                    TCX_EACH(q, g_varfix, g_varf, g_nvarf, fname, k[start + 3]->tok.lex)
                        if (&g_var[g_varf[q].vi] == vv && g_varf[q].idx < vv->np) return vv->pt[g_varf[q].idx];
                }
                return tk(TK_UNKNOWN);
            }
            // ★★ 2026-11-11 (W-20261111-2031 D1 · RFC-0052 D6 `nonzero_or : τ -> nonzero τ -> nonzero τ` · 정본 §6.3.6 (2c)) —
            //   `nonzero_or <값> <대신>` 은 값이 0 이 아니면 그 값을, 0 이면 대신을 낸다. 대신이 0 이 아님이 보장돼 있어야 하므로(아래 tc_nz_given)
            //   결과도 0 이 아님이 보장된다 — `div_nz` 의 제수가 될 수 있다. 낮추기는 `value_or (nonzero_of 값) 대신` 이다(low_ir.c).
            if (!sig_find(c, h2) && n == 3 && veq(h2, "nonzero_or")) {
                ty_t a0 = tc_infer(c, k[start + 1], env, nenv); ty_t d0 = tc_infer(c, k[start + 2], env, nenv);
                if (a0.k == TK_FLOAT || a0.k == TK_BOOL) {
                    tc_emit(c, "E-TYPE-KIND", "`nonzero_or` takes an INTEGER — it backs `div_nz`, an integer division (canon §6.3.6 (2c))", k[start]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                if (!tc_nz_given(k[start + 2], d0) && d0.k != TK_UNKNOWN)
                    tc_emit(c, "E-TYPE-NONZERO", "the fallback of `nonzero_or` must be KNOWN not to be zero (canon §6.3.6 (2c)) — a nonzero literal "
                            "(`nonzero_or b. 1 .`), a value taken out of `nonzero_of` with `some_value`, or a `let` bound to one", k[start]->line);
                if (a0.k == TK_INT && (d0.k == TK_INT || d0.k == TK_FLOAT))
                    tc_flag(c, compat(a0, d0), "E-TYPE-ARG", "the fallback of `nonzero_or` does not have the value's type", k[start]->line);
                if (a0.k == TK_INT && a0.bits && !a0.lit) { a0.has_rng = false; a0.is_mut = false; a0.nz = true; return a0; }
                if (a0.k == TK_INT && a0.lit) { a0.nz = true; return a0; }
                return tk(TK_UNKNOWN);
            }
            // `div_nz a b` — `a` 의 타입(표) · `pop s` — 쌓개 원소의 option · `str_from_cstr` — 바이트 슬라이스
            if (!sig_find(c, h2) && n == 3 && veq(h2, "div_nz")) {
                ty_t a0 = tc_infer(c, k[start + 1], env, nenv); ty_t b0 = tc_infer(c, k[start + 2], env, nenv);
                // ★★ 2026-11-11 (W-20261111-0940 O2 · RFC-0052 D6 · 정본 §6.3.6 (2)) — 제수는 0 이 아님이 **타입으로 보장된** 값이어야 한다:
                //   `some_value` 로 꺼낸 `nonzero_of` 의 값 · 그것으로 묶은 `let` · 0 아닌 리터럴. 전엔 보통 정수도 받아 0 에서 E-VM-DIV0 로
                //   멈췄다 — «검사가 남지 아니한다» 는 자리에 검사가 남아 있었다.
                {
                    bool ok_ = tc_nz_given(k[start + 2], b0);
                    if (!ok_ && b0.k != TK_UNKNOWN)
                        tc_emit(c, "E-TYPE-NONZERO", "`div_nz` takes a divisor that is KNOWN not to be zero (canon §6.3.6 (2)) — get one with "
                                "`nonzero_of` and take it out with `some_value` (`let d u32 some_value nb. .`), or divide with `div`, "
                                "which stops at zero", k[start]->line);
                }
                if ((a0.k == TK_INT) && a0.bits && !a0.lit) { a0.has_rng = false; a0.is_mut = false; return a0; }
                return a0.lit ? a0 : tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 2 && veq(h2, "pop")) {
                ty_t sv = tc_infer(c, k[start + 1], env, nenv);
                ty_t w = tk(TK_WRAPPED); w.wrap = 1;
                if (sv.k == TK_NAMED && sv.ebits) { ty_t ev = sv.eflt ? (ty_t){ .k = TK_FLOAT, .bits = sv.ebits } : tc_elem_int(sv.ebits, sv.esign); ev.nominal = sv.enom; tc_wrap_payload(&w, ev); }
                return w;
            }
            if (!sig_find(c, h2) && n >= 2 && veq(h2, "str_from_cstr")) {
                for (proven_size_t q = 1; q < n; q++) (void)tc_infer(c, k[start + q], env, nenv);
                return tc_slice_of_elem(tk_int(8, false));
            }
            // ★★★ RFC-0148 S5 (소유자 2026-10-14 «핸들·채널에 타입을») — 흐름과 채널의 타입:
            //   `spawn <op> …` → `task <그 op 의 출력>` · `await h` → 그 출력 · `channel T` → `chan T` · `chrecv ch` → `T` ·
            //   `chsend ch v` → `v` 는 `T` 여야 하고 결과는 `u64`(0) · `try spawn send …` → `result u64 mailbox_full`.
            if (!sig_find(c, h2) && n >= 2 && veq(h2, "spawn") && k[start + 1]->kind == LOW_CST_ATOM &&
                !veq(k[start + 1]->tok.lex, "actor") && k[start + 1]->tok.kw != LOW_KW_SEND && !veq(k[start + 1]->tok.lex, "send")) {
                const tc_sig_t *ss = sig_find_at(c, k[start + 1]);
                if (ss) for (proven_size_t q = 2; q < n && q - 2 < ss->nparams; q++) {
                    ty_t at = tc_infer(c, k[start + q], env, nenv);
                    tc_flag(c, compat(ss->params[q - 2], at), "E-TYPE-ARG", "the argument given to the spawned op does not match its parameter", k[start]->line);
                    tc_push_ctx(k, start + q, 1, ss->params[q - 2], at);
                }
                ty_t t = tk(TK_NAMED); t.nname = (proven_u8str_view_t){ (const proven_byte_t *)"task", 4 };
                if (ss) {
                    ty_t r = ss->ret;
                    if ((r.k == TK_INT || r.k == TK_FLOAT) && r.bits) { t.pk = (proven_u8)r.k; t.pbits = r.bits; t.psign = r.sign; t.pnom = r.nominal; }
                    else if (r.k == TK_BOOL) t.pk = TK_BOOL;
                    else if (r.k == TK_NAMED && r.nname.size) t.pname = r.nname;
                }
                return t;
            }
            if (!sig_find(c, h2) && n == 2 && (veq(h2, "await") || veq(h2, "chrecv"))) {
                ty_t h = tc_infer(c, k[start + 1], env, nenv);
                bool want_task = veq(h2, "await");
                if (h.k != TK_UNKNOWN && !(tc_is_tc(h) && veq(h.nname, want_task ? "task" : "chan")))
                    tc_emit(c, "E-TYPE-KIND", want_task ? "`await` takes a `task T` — the handle `spawn` gives (RFC-0148 S5)"
                                                        : "`chrecv` takes a `chan T` — the channel `channel T` makes (RFC-0148 S5)", k[start]->line);
                if (tc_is_tc(h)) {
                    if (h.pbits) { ty_t e = h.pk == TK_FLOAT ? (ty_t){ .k = TK_FLOAT, .bits = h.pbits } : tk_int(h.pbits, h.psign); e.nominal = h.pnom; return e; }
                    if (h.pk == TK_BOOL) return tk(TK_BOOL);
                    if (h.pname.size) { ty_t e = tk(TK_NAMED); e.nname = h.pname; return e; }
                }
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n >= 1 && veq(h2, "channel")) {
                ty_t t = tk(TK_NAMED); t.nname = (proven_u8str_view_t){ (const proven_byte_t *)"chan", 4 };
                if (n >= 2 && k[start + 1]->kind == LOW_CST_ATOM) {
                    ty_t e = tc_word_ty(k[start + 1]->tok.lex);
                    if ((e.k == TK_INT || e.k == TK_FLOAT) && e.bits) { t.pk = (proven_u8)e.k; t.pbits = e.bits; t.psign = e.sign; t.pnom = e.nominal; }
                    else if (e.k == TK_BOOL) t.pk = TK_BOOL;
                    else if (e.k == TK_NAMED) t.pname = k[start + 1]->tok.lex;
                }
                return t;
            }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "chsend")) {
                ty_t h = tc_infer(c, k[start + 1], env, nenv), v = tc_infer(c, k[start + 2], env, nenv);
                if (h.k != TK_UNKNOWN && !(tc_is_tc(h) && veq(h.nname, "chan")))
                    tc_emit(c, "E-TYPE-KIND", "`chsend` takes a `chan T` — the channel `channel T` makes (RFC-0148 S5)", k[start]->line);
                if (tc_is_tc(h) && h.pbits) {
                    ty_t e = h.pk == TK_FLOAT ? (ty_t){ .k = TK_FLOAT, .bits = h.pbits } : tk_int(h.pbits, h.psign); e.nominal = h.pnom;
                    tc_flag(c, compat(e, v), "E-TYPE-ARG", "the value sent does not have the channel's element type", k[start]->line);
                    tc_push_ctx(k, start + 2, 1, e, v);
                }
                return tk_int(64, false);
            }
            // `error_value r` — 오류 열거형 · `spawn actor X` — 그 액터 · `view T b` — 그 짜임 · `view_segments b d` — `segments u8` · `cstr_of s` — `cstr`
            if (!sig_find(c, h2) && n == 2 && veq(h2, "error_value")) {
                ty_t r = tc_infer(c, k[start + 1], env, nenv);
                if (r.k == TK_WRAPPED && r.ename.size) { ty_t e = tk(TK_NAMED); e.nname = r.ename; return e; }
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "spawn") && k[start + 1]->kind == LOW_CST_ATOM && veq(k[start + 1]->tok.lex, "actor") &&
                k[start + 2]->kind == LOW_CST_ATOM) { ty_t a = tk(TK_NAMED); a.nname = k[start + 2]->tok.lex; return a; }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "view") && k[start + 1]->kind == LOW_CST_ATOM) {
                (void)tc_infer(c, k[start + 2], env, nenv);
                ty_t t = tk(TK_NAMED); t.nname = k[start + 1]->tok.lex; return t;
            }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "view_segments")) {
                ty_t b0 = tc_infer(c, k[start + 1], env, nenv); (void)tc_infer(c, k[start + 2], env, nenv);
                ty_t t = tk(TK_NAMED); t.nname = (proven_u8str_view_t){ (const proven_byte_t *)"segments", 8 };
                if (b0.k == TK_SLICE && b0.ebits) { t.ebits = b0.ebits; t.esign = b0.esign; t.eflt = b0.eflt; t.enom = b0.enom; }
                return t;
            }
            if (!sig_find(c, h2) && n == 2 && veq(h2, "cstr_of")) {
                (void)tc_infer(c, k[start + 1], env, nenv);
                proven_u8str_view_t cw = { (const proven_byte_t *)"cstr", 4 };
                ty_t t = ty_of_word(cw); if (t.k == TK_NAMED) t.nname = cw; return t;   // 선언과 같은 길로(명목 정체성까지)
            }
            // `comptime <식>` — 그 식의 타입이다(번역 시점에 값이 나오는지는 하강층이 본다 — E-COMPTIME-NONCONST)
            if (!sig_find(c, h2) && n >= 2 && veq(h2, "comptime")) {
                ty_t t = tc_infer_run(c, k, start + 1, n - 1, env, nenv);
                // ★★★ RFC-0154 §8-20 (2026-10-30) — 접은 **값**을 리터럴처럼 들고 간다: 받는 자리가 `return 300 .` 과 같이 폭을 잰다(E-TYPE-WIDTH).
                //   전에는 첫 리터럴의 값만 들고 가서 `u8` 자리에 `comptime add 200 100 .` 의 300 이 들었다.
                // ★★★ RFC-0154 §8-21 (2026-10-30 · W-20261030-1440) — 이름을 접게 되자(§8-19 (가)) 답의 타입이 이름의 선언 타입(`u64` …)이 됐다.
                //   그대로 두면 `t.lit` 이 아니라 폭을 재지 않는다. 접은 답은 **상수**다 — 무타입 리터럴로 바꿔 받는 자리가 잰다(§8-20 과 같은 규칙).
                proven_i64 cv; bool cu;
                tc_ctfe_ud_t ud = { env, nenv, c->curmod };
                const low_ctfe_names_t nm = { tc_ctfe_find, &ud };
                if (t.k == TK_INT && n == 2 && low_ctfe_value(k[start + 1], &nm, &cv, &cu)) {
                    t = tk_int(0, false); t.lit = true;
                    t.valhi = 0;
                    if (cu || cv >= 0) { t.val = (proven_u64)cv; t.neg = false; }
                    else { t.val = (proven_u64)0 - (proven_u64)cv; t.neg = true; }
                }
                return t;
            }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "value_or")) {
                ty_t w = tc_infer(c, k[start + 1], env, nenv), d = tc_infer(c, k[start + 2], env, nenv);
                if (w.k == TK_WRAPPED && w.pbits && (w.pk == TK_INT || w.pk == TK_FLOAT)) {
                    ty_t pv = w.pk == TK_INT ? tk_int(w.pbits, w.psign) : (ty_t){ .k = TK_FLOAT, .bits = w.pbits };
                    pv.nominal = w.pnom;
                    if (d.k == TK_INT || d.k == TK_FLOAT) tc_flag(c, compat(pv, d), "E-TYPE-ARG", "the fallback of `value_or` does not have the option's content type", k[start]->line);
                    tc_push_ctx(k, start + 2, 1, pv, d);
                    return pv;
                }
                if (w.k == TK_WRAPPED && w.pk == TK_BOOL) return tk(TK_BOOL);
                if (w.k == TK_WRAPPED && w.pk == TK_SLICE) { ty_t sl = tk(TK_SLICE); sl.ebits = w.ebits; sl.esign = w.esign; sl.eflt = w.eflt; sl.enom = w.enom; return sl; }
                if (w.k == TK_WRAPPED && w.nname.size) { ty_t pv = tk(TK_NAMED); pv.nname = w.nname; pv.targ = w.targ; return pv; }
                if (!d.lit && d.k != TK_UNKNOWN) { d.is_mut = false; return d; }
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 2 && veq(h2, "deref")) {
                ty_t p = tc_infer(c, k[start + 1], env, nenv);
                if (p.rk) { p.rk = 0; return p; }
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "view_array") && k[start + 1]->kind != LOW_CST_ATOM) {   // ★ RFC-0155 §5.3 — 줄 보기
                ty_t sx = tc_infer(c, k[start + 2], env, nenv);
                proven_u8str_view_t lf = { 0 }; proven_u8 dp = tc_row_depth(k[start + 1], &lf);
                if (dp && !(sx.erow == dp && sx.erowh && sx.erowh == tc_row_shape(k[start + 1]))) tc_view_operand(c, sx, tk(TK_UNKNOWN), (proven_u8str_view_t){ 0 }, k[start]->tok.line);
                if (dp) {
                    ty_t e = ty_of_word(lf);
                    if (e.k == TK_INT || e.k == TK_FLOAT) { ty_t sl = tc_slice_of_elem(e); sl.erow = dp; sl.erowh = tc_row_shape(k[start + 1]); sl.is_mut = sx.is_mut; return sl; }
                }
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 3 && veq(h2, "view_array") && k[start + 1]->kind == LOW_CST_ATOM) {
                ty_t vx = tc_infer(c, k[start + 2], env, nenv);
                ty_t e = ty_of_word(k[start + 1]->tok.lex);
                tc_view_operand(c, vx, e, k[start + 1]->tok.lex, k[start]->tok.line);
                if (e.k == TK_INT || e.k == TK_FLOAT) return tc_slice_of_elem(e);
                { ty_t sl = tk(TK_SLICE); sl.nname = k[start + 1]->tok.lex; return sl; }
            }
            if (!sig_find(c, h2) && n >= 3 && (veq(h2, "load") || veq(h2, "load_masked"))) {
                ty_t sq = tc_infer(c, k[start + 1], env, nenv);
                for (proven_size_t q = 2; q < n; q++) (void)tc_infer(c, k[start + q], env, nenv);
                // 레인 수와 원소는 받는 자리(`vec T N`)가 정한다 — 바이트 슬라이스에서 `vec u32 4` 를 읽는 것이 보통이다(SIMD 픽스처)
                if (sq.k == TK_SLICE || sq.k == TK_NAMED) return (ty_t){ .k = TK_VEC, .bits = 0, .lanes = 0 };   // 글 리터럴도 바이트다
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 2 && veq(h2, "splat")) {
                ty_t v = tc_infer(c, k[start + 1], env, nenv);
                if ((v.k == TK_INT || v.k == TK_FLOAT) && v.bits && !v.lit) return (ty_t){ .k = TK_VEC, .bits = v.bits, .sign = v.sign, .lanes = 0, .vflt = v.k == TK_FLOAT };
                // ★★ 2026-11-11 (W-20261111-0940 O5) — 리터럴의 값도 싣는다: 받는 자리가 **스칼라와 같은 리터럴 규칙**으로 잰다(아래 TK_VEC 갈래).
                //   전엔 원소를 받는 자리에 맡기고 아무것도 안 쟀다 — `vec 2 f64 splat 18446744073709551615` 가 지나 레인마다 −1.0 이었고
                //   (스칼라 `let x f64 18446744073709551615` 는 E-TYPE-LET) · `vec 4 f32 splat 1e300` 이 지나 inf 였다(스칼라는 E-TYPE-WIDTH · RFC-0052 D3f-3).
                if (v.lit) { ty_t r_ = v; r_.k = TK_VEC; r_.lanes = 0; r_.bits = 0; r_.vflt = v.k == TK_FLOAT; r_.pk = (proven_u8)v.k; return r_; }   // 원소 폭은 받는 자리가 정한다
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 3 && (veq(h2, "lane_avg") || veq(h2, "lane_rotate"))) {
                ty_t v = tc_infer(c, k[start + 1], env, nenv); (void)tc_infer(c, k[start + 2], env, nenv);
                // ★★★ 2026-11-02 (W-20261102-1931) — `lane_avg` 의 값은 (a+b+1)>>1 이다(정본 §6.3.7 · RFC-0040 D5): 정수 레인의 것이다.
                //   부동 레인은 `--check` 를 지나 실행 중에 멈췄다(VM «avg is an INTEGER intrinsic»).
                if (veq(h2, "lane_avg") && v.k == TK_VEC && v.vflt) {
                    tc_emit(c, "E-TYPE-KIND",
                            "`lane_avg` is defined as (a+b+1)>>1 on INTEGER lanes (canon §6.3.7) and these are floating-point "
                            "lanes. For floats write the average you mean: bind the halves once (`let two vec 4 f32 splat 2.0 . .`) and "
                            "write `div add a. b. . two. .`. "
                            "This used to pass `--check` and stop at run time on every back end", k[start]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                if (v.k == TK_VEC) return v;
                // ★ 2026-11-11 (W-20261111-0940 O2) — 레인 낱말은 벡터의 것이다. 수 하나를 주면 전엔 `--check` 를 지나 실행 중에 멈췄다
                //   (VM «avg needs two vectors»). 번역 때 말한다.
                if (v.k == TK_INT || v.k == TK_FLOAT || v.k == TK_BOOL) {
                    tc_emit(c, "E-TYPE-KIND", "a lane operation takes VECTORS (`vec <n> <type>`) — this is a single number. "
                            "For two numbers write the arithmetic itself", k[start]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                return tk(TK_UNKNOWN);
            }
            // ★ 2026-11-25 (RFC-0157 §8-19 · 정본 §6.3.7 (1e)) — `lane_lookup <표> <첨자>`: 둘 다 `vec 16 u8`, 결과도 그렇다.
            if (!sig_find(c, h2) && n == 3 && veq(h2, "lane_lookup")) {
                ty_t t = tc_infer(c, k[start + 1], env, nenv), x = tc_infer(c, k[start + 2], env, nenv);
                const bool tok = t.k == TK_VEC && !t.vflt && !t.sign && t.bits == 8 && t.lanes == 16;
                const bool xok = x.k == TK_VEC && !x.vflt && !x.sign && x.bits == 8 && x.lanes == 16;
                if ((t.k != TK_UNKNOWN && !tok) || (x.k != TK_UNKNOWN && !xok)) {
                    tc_emit(c, "E-TYPE-KIND", "`lane_lookup` takes a table and an index that are both `vec 16 u8` — each lane of the index picks a "
                            "lane of the table, and an index of 16 or more gives 0 (canon §6.3.7 (1e))", k[start]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                if (tok) return t;
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 2 && (veq(h2, "lane_reverse") || veq(h2, "lane_rotate"))) {
                ty_t v = tc_infer(c, k[start + 1], env, nenv);
                if (v.k == TK_VEC) return v;
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && n == 2 && veq(h2, "bit_not")) {
                ty_t a = tc_infer(c, k[start + 1], env, nenv);
                if (a.k == TK_MASK) return a;   // ★ 2026-12-29 (정본 §6.2.11 (3c)) — 켜진 레인과 꺼진 레인을 바꾼다
                if (a.k == TK_VEC) {   // ★ 2026-11-25 (RFC-0157 §8-17) — 레인마다
                    if (a.vflt) { tc_emit(c, "E-TYPE-KIND", "`bit_not` takes an integer vector — float lanes have no bits to flip", k[start]->line); ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u; }
                    return a;
                }
                if (a.k == TK_INT && !a.lit && a.bits) { a.has_rng = false; return a; }
                return tk_int(0, false);
            }
            // ★ RFC-0054 §8-8 (2026-10-25 소유자 «다 추천대로») — 그 기계가 잠금 없이 못 하는 폭의 원자 연산은 번역 때 거절한다.
            //   전엔 Cortex-M 에서 링크가 이름 없는 `__atomic_*` 기호로 멈췄다(베어메탈에는 원자 라이브러리가 없다). 같은 사실을 까닭과 함께 먼저 말한다.
            if (!sig_find(c, h2) && n >= 3 && (veq(h2, "atomic_load") || veq(h2, "atomic_store") || veq(h2, "atomic_cas") || veq(h2, "atomic_swap") ||
                                               veq(h2, "atomic_add") || veq(h2, "atomic_sub") || veq(h2, "atomic_and") || veq(h2, "atomic_or") || veq(h2, "atomic_xor"))) {
                ty_t sq0 = tc_infer(c, k[start + 1], env, nenv);
                const bool rmw = !(veq(h2, "atomic_load") || veq(h2, "atomic_store"));
                const unsigned lim = rmw ? low_ir_target()->atom_rmw : low_ir_target()->atom_ldst;
                if (sq0.k == TK_SLICE && sq0.ebits && sq0.ebits / 8u > lim) {
                    tc_emitf(c, "E-ATOMIC-TARGET", k[start]->tok.line,   // ★ detail 에 베낀다(msg 가 지역 칸을 가리키면 뒤에 깨진다)
                             "this machine (`{}`) does a {} atomic only up to {} bytes without a lock, and this element is {} bytes — "
                             "there is no atomic library to call on it, so the build would stop at the link. Use a narrower element, or a lock",
                             proven_arg_cstr(low_ir_target()->name), proven_arg_cstr(rmw ? "read-modify-write" : "load or store"), PROVEN_ARG((unsigned)(lim)), PROVEN_ARG((unsigned)((unsigned)(sq0.ebits / 8u))));
                }
                if (veq(h2, "atomic_store")) { for (proven_size_t q = 2; q < n; q++) (void)tc_infer(c, k[start + q], env, nenv); return tk(TK_UNKNOWN); }
            }
            // ★ `atomic_load s i …` — 읽은 값의 타입은 그 슬라이스의 원소다(전에는 «모름»).
            // ★ RFC-0148 S4 (2026-10-14 소유자 «둘 다 피연산자 타입») — 값을 내는 원자 연산(`atomic_cas` · `atomic_swap` · `atomic_add` …)의 결과도
            //   그 칸의 원소 타입이다(정본 §7.5 (1a)). `atomic_cas` 는 바꿨으면 1, 아니면 0 을 그 타입으로 낸다.
            if (!sig_find(c, h2) && n >= 3 && (veq(h2, "atomic_cas") || veq(h2, "atomic_swap") || veq(h2, "atomic_add") || veq(h2, "atomic_sub") ||
                                               veq(h2, "atomic_and") || veq(h2, "atomic_or") || veq(h2, "atomic_xor"))) {
                ty_t sq = tc_infer(c, k[start + 1], env, nenv);
                ty_t it = tc_infer(c, k[start + 2], env, nenv);
                for (proven_size_t q = 3; q < n; q++) (void)tc_infer(c, k[start + q], env, nenv);
                if (it.k == TK_INT && !it.lit && it.bits && it.nominal != 1)
                    tc_emit(c, "E-TYPE-NOMINAL", "the index of an atomic operation is a `usize` — declare it `usize`, or write `cast usize <value> .`", k[start]->tok.line);
                if (sq.k == TK_SLICE && sq.ebits && !sq.eflt && !sq.erow) { ty_t ev = tc_elem_int(sq.ebits, sq.esign); ev.nominal = sq.enom; return ev; }
                return tk(TK_UNKNOWN);
            }
            if (!sig_find(c, h2) && veq(h2, "atomic_load") && n >= 3) {
                ty_t sq = tc_infer(c, k[start + 1], env, nenv);
                ty_t it = tc_infer(c, k[start + 2], env, nenv);
                if (it.k == TK_INT && !it.lit && it.bits && it.nominal != 1) {
                    tc_emit(c, "E-TYPE-NOMINAL", "the index of an atomic operation is a `usize` — declare it `usize`, or write `cast usize <value> .`", k[start]->tok.line);
                }
                if (sq.k == TK_SLICE && sq.ebits && !sq.eflt && !sq.erow) { ty_t ev = tc_elem_int(sq.ebits, sq.esign); ev.nominal = sq.enom; return ev; }
                return tk(TK_UNKNOWN);
            }
            if (veq(h2, "idx") && n >= 2) {             // ★ 원소 타입은 슬라이스가 정한다
                ty_t sq = tc_infer(c, k[start + 1], env, nenv);
                for (proven_size_t q = 2; q < n; q++) {
                    ty_t it = tc_infer(c, k[start + q], env, nenv);
                    (void)tc_enum_as_num(c, it, "E-TYPE-KIND", k[start + q]->line ? k[start + q]->line : k[start]->tok.line);
                    // ★ RFC-0149 — 첨자는 `usize` 다. 옮기는 동안은 다른 정수도 받고 센다.
                    if (it.k == TK_INT && !it.lit && it.bits && it.nominal != 1) {
                        tc_emit(c, "E-TYPE-NOMINAL", "an index or a bound is a `usize` — this one has a fixed-width integer type. Declare it `usize`, "
                                "or convert where it is used: `cast usize <value> .` (the conversion stops when the value does not fit the "
                                "target's `usize`; canon 6.2.6 (3a))", k[start + q]->line ? k[start + q]->line : k[start]->tok.line);
                    }
                }
                if (sq.k == TK_SLICE && sq.erow) {           // §13.10 — 줄의 배열의 원소는 그 줄을 보는 슬라이스
                    ty_t rv = sq; rv.erow--; rv.erowh = 0;
                    return rv;
                }
                if (sq.k == TK_SLICE && sq.ebits) {
                    if (sq.eflt) return (ty_t){ .k = TK_FLOAT, .bits = sq.ebits };
                    ty_t ev = tc_elem_int(sq.ebits, sq.esign); ev.nominal = sq.enom;
                    return ev;
                }
                // ★ RFC-0148 S4 (2026-10-14) — 원소를 모르는 슬라이스(`slice bool` · `slice <묶음>` · 틀의 `slice t`)의 원소를 `u8` 이라
                //   답하고 있었다. 조건 자리를 검사하자 `eq idx t. i. . true .`(`slice bool`)가 «정수와 bool» 로 거절됐다 — 지어낸 답이다.
                //   모르면 모른다고 답한다. 글 리터럴(`idx "abc" 0 .`)만 바이트다.
                if (sq.k == TK_SLICE && sq.nname.size && n == 3) { ty_t ev = tk(TK_NAMED); ev.nname = sq.nname; return ev; }   // 구조체 원소
                if (sq.k == TK_SLICE || sq.k == TK_UNKNOWN || sq.k == TK_WRAPPED) return tk(TK_UNKNOWN);
                return tk_int(8, false);
            }
            // ★ `view_array <스칼라> <byteslice>` — 바이트 슬라이스를 **타입 배열**로 재해석한다.
            //   원소 타입을 슬라이스 ty_t 에 실어(ebits/eflt/esign) index·subslice·for-in·map 등
            //   **모든 소비 자리**가 float/부호를 되살린다. 구조체·미상 원소는 종전대로 무타입으로
            //   흘려보낸다 — SIMD 의 `var xs be slice <T> view_array …` load 핸들은 이 타입을 받는다.
            if (veq(h2, "view_array") && n >= 3 && k[start + 1]->kind != LOW_CST_ATOM) {   // ★ RFC-0155 §5.3 — 줄 보기: 원소가 줄이다
                ty_t sx = tc_infer(c, k[start + 2], env, nenv);
                proven_u8str_view_t lf = { 0 }; proven_u8 dp = tc_row_depth(k[start + 1], &lf);
                if (dp && !(sx.erow == dp && sx.erowh && sx.erowh == tc_row_shape(k[start + 1]))) tc_view_operand(c, sx, tk(TK_UNKNOWN), (proven_u8str_view_t){ 0 }, k[start]->tok.line);
                if (dp) {
                    ty_t e = ty_of_word(lf);
                    if (e.k == TK_INT || e.k == TK_FLOAT) { ty_t sl = tc_slice_of_elem(e); sl.erow = dp; sl.erowh = tc_row_shape(k[start + 1]); sl.is_mut = sx.is_mut; return sl; }
                }
            }
            if (veq(h2, "view_array") && n >= 3 && k[start + 1]->kind == LOW_CST_ATOM) {
                ty_t e = tc_word_ty(k[start + 1]->tok.lex);
                for (proven_size_t q = 2; q < n; q++) { ty_t vx = tc_infer(c, k[start + q], env, nenv); if (q == 2) tc_view_operand(c, vx, e, k[start + 1]->tok.lex, k[start]->tok.line); }
                if (e.k == TK_INT || e.k == TK_FLOAT) return tc_slice_of_elem(e);
            }
            if (veq(h2, "subslice")) {
                // ★ subslice 는 원소 타입을 **물려준다** — 슬라이스 X 의 원소가 곧 결과의 원소다.
                ty_t sx = (n >= 2) ? tc_infer(c, k[start + 1], env, nenv) : tk(TK_UNKNOWN);
                for (proven_size_t q = 2; q < n; q++) {
                    ty_t it = tc_infer(c, k[start + q], env, nenv);
                    if (it.k == TK_INT && !it.lit && it.bits && it.nominal != 1) {   // RFC-0149 — 경계도 `usize`
                        tc_emit(c, "E-TYPE-NOMINAL", "an index or a bound is a `usize` — this one has a fixed-width integer type. Declare it `usize`, "
                                "or convert where it is used: `cast usize <value> .` (the conversion stops when the value does not fit the "
                                "target's `usize`; canon 6.2.6 (3a))", k[start + q]->line ? k[start + q]->line : k[start]->tok.line);
                    }
                }
                if (sx.slit) return tc_slice_of_str(sx);
                if (sx.k == TK_SLICE && (sx.ebits || sx.nname.size)) return sx;         // 타입 있는 슬라이스는 그대로(원소가 구조체여도)
                return tk(TK_SLICE);
            }
            // ★★★★★ **잎 낱말의 결과 타입** (2026-09-10, REQ-0014 · WO-0195).
            //   이 언어로 프로그램을 처음 짜 보던 사람이 이렇게 적었다:
            //       let e be option u64 write_out k 1 ln .     rem write_out 은 option 을 안 낸다
            //   `--check` 는 **초록**이었고 프로그램은 **돌다가 죽었다**. 까닭은 여기다: 검사기가
            //   잎 낱말의 결과 타입을 모르면 `TK_UNKNOWN` 이 되고, 모르는 것은 **무엇과도 호환**이다.
            //   코퍼스를 돌연변이로 재니 선언 **829 자리 중 246 이 검사되지 않았다**
            //   (`scripts/check-decl-types.py`).
            //   ☞ *검사되지 않는 선언은 주석이다. 주석은 틀려도 아무도 안 깨운다.*
            //
            //   ★ 표에는 **실행으로 확인한 것만** 싣는다. 각 낱말을 실제로 돌려 갈랐다:
            //     option 이면 `is_some` 이 돌고, 아니면 그 자리에서 «is_some needs an option» 으로
            //     죽는다. 안 갈린 것은 **안 싣는다** — 여기 잘못 적으면 **멀쩡한 프로그램을
            //     거절**하고, 그것은 안 잡는 것보다 나쁘다.
            //   ★ 문맥이 결과를 정하는 낱말(`index`·`subslice`·`view_array`)은 위에서 따로 본다.
            // ★★ RFC-0149 L4 뒤(2026-10-14) — **`alloc_bytes <뿌리> capacity <n>` 의 `n` 은 `usize` 다.** 위의 `capacity` 갈래는 그 낱말이 폼의 머리일
            //   때만 서는데, 이 꼴에서는 `capacity` 가 `alloc_bytes` 의 인자 사이에 선 표지다 — 그래서 흔한 철자에서 규칙이 한 번도 서지 않았다
            //   (릴리스 노트의 표를 처리기에 넣어 보다 찾았다). 표지 바로 뒤의 인자를 본다.
            if (veq(h2, "alloc_bytes"))
                for (proven_size_t q = 1; q + 1 < n; q++)
                    if (k[start + q]->kind == LOW_CST_ATOM && veq(k[start + q]->tok.lex, "capacity")) {
                        ty_t at = tc_infer(c, k[start + q + 1], env, nenv);
                        if (at.k == TK_INT && !at.lit && at.bits && at.nominal != 1)
                            tc_emit(c, "E-TYPE-NOMINAL", "a capacity is a `usize` — this one has a fixed-width integer type. Declare it `usize`, or write "
                                    "`cast usize <value> .`", k[start]->tok.line);
                        break;
                    }
            {
                static const struct { const char *w; unsigned char kind; } LEAF[] = {
                    // ── option 을 낸다 (실패할 수 있다는 사실을 타입이 든다)
                    { "alloc_bytes", 1 }, { "@grow_bytes", 1 }, { "@read_in", 4 }, { "@env_get", 1 },
                    { "@io_open", 11 }, { "@io_read", 11 }, { "@io_write", 11 }, { "@io_close", 11 }, { "@io_seek", 11 },
                    { "@file_type", 1 }, { "@link_type", 1 },
                    { "@dir_open", 1 }, { "@dir_read", 4 },
                    { "@net_pair", 1 }, { "@net_send", 4 }, { "@net_recv", 4 },
                    { "@net_listen", 1 }, { "@net_port", 1 }, { "@net_connect", 1 },
                    { "@net_accept", 1 },
                    { "@proc_spawn", 1 }, { "@proc_read", 4 }, { "@proc_poll", 1 }, { "@proc_wait", 1 }, { "@proc_wait_any", 1 },   // ★ RFC-0136
                    // ★ RFC-0148 S4 (2026-10-14) — 라이브러리 감싸개(`args.get` · `reactor.*` · `tty.*`)가 이미 적은 타입 그대로다.
                    //   8 = `option slice u8` · 9 = `option u64`. 읽고 쓴 바이트 수는 4(`option usize`)다(정본 6.2.6 (3‴)).
                    { "@arg", 8 }, { "@reactor_new", 9 }, { "@r_read", 4 }, { "@r_write", 4 },
                    { "@tty_read", 4 }, { "@tty_size", 9 }, { "@tty_raw", 2 },
                    { "@time_sleep", 6 }, { "@net_resolve", 9 }, { "@sum_seq", 10 }, { "@sum_neumaier", 10 },
                    // ── 참거짓을 낸다 (닫기·파일시스템 변경은 됐나 안 됐나뿐이다)
                    { "@dir_close", 2 }, { "@net_close", 2 }, { "same_slice", 2 },
                    { "@proc_kill", 2 },
                    { "@dir_make", 2 }, { "@path_remove", 2 }, { "@path_rename", 2 },
                    // ── 정수를 낸다 (쓴 길이 · 해시 · 시계 · 난수 · 비트)
                    { "@write_out", 5 }, { "find_byte", 5 }, { "offset_in", 5 }, { "crc32", 7 }, { "hash_bytes", 6 },
                    { "sha256", 5 }, { "sha512", 5 },
                    { "@time_now", 6 }, { "@time_local", 3 }, { "rng_next", 6 },
                    { "@random_bytes", 3 }, { "argc", 3 },
                    { "bit_and", 3 }, { "bit_or", 3 }, { "bit_xor", 3 }, { "bit_not", 3 },
                    { "shl", 3 }, { "shr", 3 }, { "wshl", 3 }, { "wshr", 3 },
                    { "rotl", 3 }, { "rotr", 3 },
                    { "clmul_lo", 6 }, { "clmul_hi", 6 }, { "mul_hi", 6 },   // ★ 캐리 없는 곱셈 (RFC-0119) — 폭은 피연산자가 말한다
                    // ★★ 암호 잎 — **낸 값은 처리한 바이트 수**다(option 도 참거짓도 아니다).
                    //   근거는 구현 자신이다: VM 의 이 자리들이 전부 `vmv_int` 를 쌓고, C 뒤끝은
                    //   `lw_int(...)` 로 싣는다. 표에 없어서 `let n be u64 aes_ctr …` 같은 선언이
                    //   **비틀어도 초록**이었다(돌연변이 측정 `check-decl-types`). RFC-0122 로 낱말이
                    //   둘 늘면서 그 자리가 하나 더 늘길래, 늘리는 대신 **줄였다**.
                    { "aes_ctr", 5 }, { "ghash", 5 },
                    { "aes_round", 5 }, { "aes_round_last", 5 },
                    { "chacha20", 5 }, { "poly1305", 5 }, { "aes_gcm", 5 }, { "chacha_poly", 5 },
                    { "sha384", 5 },
                    { "popcount", 3 }, { "leading_zeros", 3 }, { "trailing_zeros", 3 },
                    { "byte_swap", 3 },
                };
                // ★ RFC-0125 — 계산 잎은 `call_builtin <이름> …` 으로 온다. 머리만 보면
                //   이름을 못 보고, 그러면 선언 타입이 **다시 안 검사된다**(실측 175 → 181).
                //   ⇒ 머리가 `call_builtin` 이면 **다음 원자**를 이름으로 읽고 자리를 하나 민다.
                proven_u8str_view_t hleaf = h2;
                proven_size_t lskip = 1;
                if (veq(h2, "call_builtin") && n >= 2 && k[start + 1]->kind == LOW_CST_ATOM) {
                    hleaf = k[start + 1]->tok.lex; lskip = 2;
                }
                // ★ 맨 머리가 빌트인 연산과 같은 철자이면 그것은 **저자의 op** 이다(이름공간이 따로다) — 이 표가 답하지 않는다.
                bool own = lskip == 1 && low_ir_is_builtin_op(h2);
                // `call_builtin` 없이 맨 이름으로 부른 잎(`sha256 s. o.`)은 하강층이 `E-BUILTIN-BARE` 로 거절한다 — S5 는 물러선다
                if (own && !sig_find(c, h2)) {
                    for (proven_size_t q = 1; q < n; q++) (void)tc_infer(c, k[start + q], env, nenv);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                for (proven_size_t li = 0; li < sizeof LEAF / sizeof LEAF[0] && !own; li++) {
                    if (!veq(hleaf, LEAF[li].w)) continue;
                    // ★ RFC-0151 (2026-10-22) — 곱의 말(`mul_hi` · `clmul_lo` · `clmul_hi`)은 `u64` 둘을 받는다. 전에는 받는 타입을 안 봐서
                    //   `i64` 를 주면 검사가 `u64` 를, 하강이 `i64` 를 답해 «compiler defect»(E-IR-TYPE-SPLIT)가 났다.
                    const bool wordmul = veq(hleaf, "mul_hi") || veq(hleaf, "clmul_lo") || veq(hleaf, "clmul_hi");
                    for (proven_size_t q = lskip; q < n; q++) {
                        ty_t at = tc_infer(c, k[start + q], env, nenv);
                        if (veq(hleaf, "find_byte") &&
                            ((q == lskip && at.k != TK_UNKNOWN && !at.slit && !(at.k == TK_SLICE && (at.ebits == 8 || !at.ebits))) ||
                             (q == lskip + 1 && at.k != TK_UNKNOWN && !(at.k == TK_INT && (at.lit ? !at.neg && at.val < 256 && !at.valhi : !at.bits || at.bits == 8)))))
                            tc_emit(c, "E-TYPE-ARG", "`find_byte` looks for one byte in a byte slice: give it a `slice u8` and a `u8`", k[start]->tok.line);
                        const bool bytes_ = at.k == TK_UNKNOWN || (at.k == TK_SLICE && (at.ebits == 8 || !at.ebits));
                        if (veq(hleaf, "offset_in") && !at.slit && !bytes_)
                            tc_emit(c, "E-TYPE-ARG", "`offset_in` asks where one byte slice sits inside another: give it two `slice u8`", k[start]->tok.line);
                        if (veq(hleaf, "@grow_bytes") && q == lskip + 1 && (at.slit || !bytes_))
                            tc_emit(c, "E-TYPE-ARG", "`grow_bytes` grows a piece `alloc_bytes` gave: give it that `mut slice u8`", k[start]->tok.line);
                        else if (veq(hleaf, "@grow_bytes") && q == lskip + 1 && tc_slice_ro(c, k[start + q], env, nenv))
                            tc_emit(c, "E-TYPE-MUT", "`grow_bytes` gives the piece back as a `mut slice` — the piece it grows must be one that may be written", k[start]->tok.line);
                        if (veq(hleaf, "@grow_bytes") && q == lskip + 2 && at.k == TK_INT && !at.lit && at.bits && at.nominal != 1)
                            tc_emit(c, "E-TYPE-NOMINAL", "a length is a `usize` — this one has a fixed-width integer type. Declare it `usize`, or write `cast usize <value> .`", k[start]->tok.line);
                        if (wordmul && at.k == TK_INT && !at.lit && at.bits && (at.bits != 64 || at.sign || at.nominal))
                            tc_emit(c, "E-TYPE-ARG", "this word multiplies two `u64` — the product's halves are defined on unsigned 64-bit words. "
                                    "Give it `u64` (`widen u64 …` for a narrower unsigned value, `cast u64 …` otherwise)", k[start]->tok.line);
                    }
                    if (LEAF[li].kind == 1) { ty_t w = tk(TK_WRAPPED); w.wrap = 1; return w; }
                    // ★ RFC-0149 L4 — 읽고 쓴 **바이트 수**는 `usize` 다(4 = `option usize` · 5 = `usize`). 길이를 세는 수가 `u64` 로 나오면
                    //   받는 쪽이 매번 `cast` 를 적어야 하고, 좁은 대상에서는 버퍼의 길이와 다른 폭이 된다.
                    if (LEAF[li].kind == 4) { ty_t w = tk(TK_WRAPPED); w.wrap = 1; w.pk = (proven_u8)TK_INT; w.pbits = low_ir_target()->addr_bits; w.psign = false; w.pnom = 1; return w; }
                    if (LEAF[li].kind == 10) return (ty_t){ .k = TK_FLOAT, .bits = 64 };   // `math.sum_seq` · `sum_neumaier` 의 감싸개가 `f64` 를 낸다
                    if (LEAF[li].kind == 8) { ty_t w = tk(TK_WRAPPED); w.wrap = 1; w.pk = (proven_u8)TK_SLICE; w.ebits = 8; return w; }
                    if (LEAF[li].kind == 9) { ty_t w = tk(TK_WRAPPED); w.wrap = 1; w.pk = (proven_u8)TK_INT; w.pbits = 64; return w; }
                    if (LEAF[li].kind == 5) { ty_t ut = tk_int(low_ir_target()->addr_bits, false); ut.nominal = 1; return ut; }
                    if (LEAF[li].kind == 11) return tk_int(64, true);   // RFC-0191 D8 — 바이트 수 · 번호, 음수면 까닭
                    if (LEAF[li].kind == 6) return tk_int(64, false);   // RFC-0148 D5 — 해시 값 · 난수 · 캐리 없는 곱의 말: `u64`
                    if (LEAF[li].kind == 7) return tk_int(32, false);   // RFC-0148 D5 — `crc32` 의 값은 32 비트다
                    if (LEAF[li].kind == 2) return tk(TK_BOOL);
                    // ★ **폭은 안 말한다**(bits = 0 = 미상). 비트 낱말은 피연산자의 폭을
                    //   물려받으므로 여기서 64 라고 박으면 `u32` 자리를 **틀리게 거절**한다
                    //   (실측: `bit_not a` · `shl 1 5` 를 u32/u8 로 받는 자리 18 곳이 그렇게 걸렸다).
                    //   ⇒ 이 표가 잡으려는 것은 **종류**다: option 인가 · 참거짓인가 · 슬라이스인가.
                    //   폭은 이미 다른 규칙이 본다. 모르는 것을 아는 척하지 않는다.
                    return tk_int(0, false);
                }
            }
            if (veq(h2, "is_ok") || veq(h2, "is_error") || veq(h2, "is_some") ||
                veq(h2, "is_none") || veq(h2, "bitset_contains")) {
                for (proven_size_t q = 1; q < n; q++) (void)tc_infer(c, k[start + q], env, nenv);
                return tk(TK_BOOL);
            }
            // ★ `any <mask>` / `all <mask>` — 마스크를 요구한다(정수도 벡터도 아니다).
            if ((veq(h2, "lane_any") || veq(h2, "lane_all")) && n >= 2) {
                ty_t m = tc_infer_run(c, k, start + 1, n - 1, env, nenv);
                if (m.k != TK_UNKNOWN && m.k != TK_NAMED && m.k != TK_MASK)
                    tc_emit(c, "E-TYPE-MASK",
                            "`lane_any`/`lane_all` need a mask (the result of a lanewise comparison) — "
                            "this value is not a mask", k[start]->line);
                return tk(TK_BOOL);
            }
            // ★ X-0081 — `reduce_add|mul|min|max <벡터>` 는 원소 하나를 낸다. 인자를 **추론해야** 그 안의 벡터 식
            //   (`reduce_add (add v w)`)의 레인 대조가 돈다 — 모르는 머리로 넘기면 안쪽을 아무도 보지 않았다.
            if ((veq(h2, "reduce_add") || veq(h2, "reduce_mul") || veq(h2, "reduce_min") || veq(h2, "reduce_max")) && n >= 2) {
                ty_t v = tc_infer_run(c, k, start + 1, n - 1, env, nenv);
                if (v.k == TK_VEC) {
                    ty_t e = tk(v.vflt ? TK_FLOAT : TK_INT);
                    e.bits = v.bits; e.sign = v.sign;
                    return e;
                }
                return tk(TK_UNKNOWN);
            }
            // ★ `select <mask> <a> <b>` — 첫 인자는 마스크여야 하고, 레인 수가 맞아야 한다.
            if (veq(h2, "lane_select") && n >= 4) {
                ty_t m = tc_infer(c, k[start + 1], env, nenv);
                ty_t va = tc_infer(c, k[start + 2], env, nenv);
                ty_t vb = tc_infer(c, k[start + 3], env, nenv);
                if (m.k != TK_UNKNOWN && m.k != TK_NAMED && m.k != TK_MASK)
                    tc_emit(c, "E-TYPE-MASK",
                            "`lane_select` needs a mask as its first argument (the result of a lanewise "
                            "comparison)", k[start]->line);
                else if (m.k == TK_MASK && va.k == TK_VEC && m.lanes != va.lanes)
                    tc_emit(c, "E-TYPE-LANES",
                            "the mask and the vectors have different lane counts", k[start]->line);
                if (va.k == TK_VEC && vb.k == TK_VEC && va.lanes != vb.lanes)
                    tc_emit(c, "E-TYPE-LANES",
                            "`lane_select` needs the two vectors to have the same lane count",
                            k[start]->line);
                return va;
            }
        }
        // ★ `ok <expr>` / `error <name>` — result 생성자. 안쪽을 **봐야** 한다.
        //   이것을 안 해서 `return ok try index d 0 .` 의 try 가 검사되지 않았다
        //   (try 분기는 try 가 **머리**일 때만 걸린다). 변이 지표가 그것을 잡아냈다.
        if (veq(k[start]->tok.lex, "ok") && n >= 2) {
            ty_t pv = tc_infer_run(c, k, start + 1, n - 1, env, nenv);   // payload 를 검사한다
            ty_t w = tk(TK_WRAPPED); w.wrap = 2;                         // ★ `ok` 는 result 다
            if (pv.slit) pv = tc_slice_of_str(pv);
            tc_wrap_payload(&w, pv);
            if (pv.lit && (pv.k == TK_INT || pv.k == TK_FLOAT)) { w.lit = true; w.val = pv.val; w.valhi = pv.valhi; w.neg = pv.neg; w.fval = pv.fval; }   // 받는 자리가 값의 폭을 잰다(`splat` 과 같다)
            if (pv.k == TK_NAMED && pv.nname.size) w.pname = pv.nname;
            return w;
        }
        if (veq(k[start]->tok.lex, "some") && n >= 2 && !sig_find(c, k[start]->tok.lex)) {   // RFC-0149 L4 — `some` 은 알맹이를 지닌 option 이다
            ty_t pv = tc_infer_run(c, k, start + 1, n - 1, env, nenv);
            ty_t w = tk(TK_WRAPPED); w.wrap = 1;
            if (pv.slit) pv = tc_slice_of_str(pv);
            tc_wrap_payload(&w, pv);
            if (pv.lit && (pv.k == TK_INT || pv.k == TK_FLOAT)) { w.lit = true; w.val = pv.val; w.valhi = pv.valhi; w.neg = pv.neg; w.fval = pv.fval; }   // 받는 자리가 값의 폭을 잰다(`splat` 과 같다)
            if (pv.k == TK_NAMED) { w.nname = pv.nname; w.targ = pv.targ; w.pname = pv.nname; }
            return w;
        }
        if (veq(k[start]->tok.lex, "error") && n >= 2) { ty_t w = tk(TK_WRAPPED); w.wrap = 2; return w; }
        // ★ `try <expr>` — 풀 수 있는 것에만 붙는다.
        //   `try` 는 "이것은 실패할 수 있고, 실패하면 전파한다" 는 **선언**이다.
        //   result/option 이 아닌 값에 붙으면 아무 일도 하지 않는다 — 선언이 거짓말이 된다.
        //   (SPEC-MVP §8 의 대표 예제가 실제로 그랬다: read_u16_be 는 u16 을 돌려주는데
        //    본문이 `try read_u16_be …` 라고 적어 놨다. 아무도 확인하지 않았다.)
        if (veq(k[start]->tok.lex, "try") && n >= 2) {
            // ★ RFC-0148 S4 (2026-10-14) — 잴 것은 `else_none` · `else_error` **앞까지**다. 전에는 그 낱말까지 한 줄로 재서
            //   [폼, else_none] 이 «모르는 꼴» 이 되고 앞의 폼(`mean s.`)은 아예 재지 않았다.
            proven_size_t te = start + n;
            for (proven_size_t q = start + 1; q < start + n; q++)
                if (k[q]->kind == LOW_CST_ATOM && (veq(k[q]->tok.lex, "else_none") || veq(k[q]->tok.lex, "else_error") || veq(k[q]->tok.lex, "map_error"))) { te = q; break; }
            const low_cst_t *sf = te - start - 1 == 1 ? k[start + 1] : NULL;   // [try, (spawn send …)] 꼴
            while (sf && sf->kind == LOW_CST_GROUP && sf->nkids == 1) sf = sf->kids[0];
            if (sf && sf->kind == LOW_CST_FORM && sf->nkids >= 3 && sf->kids[0]->kind == LOW_CST_ATOM && veq(sf->kids[0]->tok.lex, "spawn") &&
                sf->kids[1]->kind == LOW_CST_ATOM && (sf->kids[1]->tok.kw == LOW_KW_SEND || veq(sf->kids[1]->tok.lex, "send"))) {
                for (proven_size_t q = 2; q < sf->nkids; q++) if (sf->kids[q]->kind != LOW_CST_ATOM) (void)tc_infer(c, sf->kids[q], env, nenv);
                ty_t w = tk(TK_WRAPPED); w.wrap = 2; w.pk = TK_INT; w.pbits = 64; return w;
            }
            if (te - start - 1 >= 3 && k[start + 1]->kind == LOW_CST_ATOM && veq(k[start + 1]->tok.lex, "spawn") &&
                k[start + 2]->kind == LOW_CST_ATOM && (k[start + 2]->tok.kw == LOW_KW_SEND || veq(k[start + 2]->tok.lex, "send"))) {
                for (proven_size_t q = start + 3; q < te; q++) (void)tc_infer(c, k[q], env, nenv);
                ty_t w = tk(TK_WRAPPED); w.wrap = 2; w.pk = TK_INT; w.pbits = 64; return w;   // 넣지 못하면 `mailbox_full` 을 값으로
            }
            // ★★★ 2026-11-11 (W-20261111-0940 O7) — `try send <액터> <메시지> …` 는 풀기가 아니라 **기다리지 않는 send** 다(정본 §10.5 (1c)):
            //   값은 `result <처리 코드의 답> actor_busy`. 평평한 꼴과 묶음 꼴 둘 다(위 `try spawn send` 와 같다).
            if ((te - start - 1 >= 3 && k[start + 1]->kind == LOW_CST_ATOM && k[start + 1]->tok.kw == LOW_KW_SEND) ||
                (sf && sf->kind == LOW_CST_FORM && sf->nkids >= 3 && sf->kids[0]->kind == LOW_CST_ATOM && sf->kids[0]->tok.kw == LOW_KW_SEND)) {
                ty_t sv = (sf && sf->kind == LOW_CST_FORM) ? tc_infer(c, sf, env, nenv) : tc_infer_run(c, k, start + 1, te - start - 1, env, nenv);
                ty_t w = tk(TK_WRAPPED); w.wrap = 2;
                if ((sv.k == TK_INT || sv.k == TK_FLOAT) && sv.bits && !sv.lit) tc_wrap_payload(&w, sv);
                else if (sv.k == TK_BOOL) w.pk = TK_BOOL;
                return w;
            }
            ty_t inner = tc_infer_run(c, k, start + 1, te - start - 1, env, nenv);
            for (proven_size_t q = te + 1; q < start + n; q++) (void)tc_infer(c, k[q], env, nenv);   // else_error 의 값
            if (inner.k == TK_INT || inner.k == TK_FLOAT || inner.k == TK_BOOL || inner.k == TK_SLICE)
                tc_emit(c, "E-TYPE-TRY",
                        "`try` needs a result/option — this value has nothing to unwrap, so the "
                        "`try` does nothing and the claim that it can fail is false", k[start]->line);
            // ★★★ **`try X else_none` / `else_error E` 는 채널 전환이다** — 미지가 아니다.
            //
            //   `try X` 만 있으면 그것은 **payload** 를 낸다(그 타입은 아직 안 쫓는다 — 보수적).
            //   그런데 `else_none` 이 붙으면 결과는 **option** 이고, `else_error` 면 **result** 다.
            //   ★ 그것을 몰라서 이런 코드가 **통과했다**:
            //
            //       fn f output u64 . …  do  return try (g 7) else_none .  end
            //       →  f() = **some 7**      (u64 라고 선언해 놓고 **option 을 냈다**)
            //
            //   **컴파일되고 실행되고 틀린 타입을 냈다** — 그리고 `--check` 는 초록불이었다.
            //   (제네릭을 시험하다 나왔는데, 제네릭과는 **아무 상관도 없는** 옛 구멍이었다.)
            if (te < start + n && veq(k[te]->tok.lex, "map_error")) return tc_payload_of(inner);   // 오류만 바꿔 전파한다 — 값은 알맹이다
            if (te < start + n) {   // 채널이 **바뀐다** — option / result 다. 알맹이는 안의 것 그대로다
                ty_t w = tk(TK_WRAPPED); w.wrap = veq(k[te]->tok.lex, "else_none") ? 1 : 2;
                if (inner.k == TK_WRAPPED) {
                    w.pk = inner.pk; w.pbits = inner.pbits; w.psign = inner.psign; w.pnom = inner.pnom;
                    w.ebits = inner.ebits; w.esign = inner.esign; w.eflt = inner.eflt; w.enom = inner.enom;
                    w.nname = inner.nname; w.targ = inner.targ;
                }
                return w;
            }
            return tc_payload_of(inner);     // RFC-0148 S5 — 알맹이를 꺼낸다(모르면 «모름»)
        }
        // explicit conversion: `cast <scalar> <expr>` (G2) yields the target type.
        // D12: bool 은 수치가 아니다 — cast 대상이 될 수 없다.
        if (veq(k[start]->tok.lex, "cast") && n >= 3 && k[start + 1]->kind == LOW_CST_ATOM) {
            /* ★★★★★ **한쪽만 막힌 규칙은 막혔다고 믿게 만든다** (2026-09-03, 소유자 결정 A).
             *
             *   그전에는 **대상 타입만** 봤다. 그래서 `cast bool <수>` 는 거절되고
             *   `cast u8 <bool>` 은 통과해 `true` 가 조용히 `1` 이 됐다 — 정본 §6.2.16 (4)
             *   가 막으려던 「어느 쪽이 1 인가」의 결정이 **반대 방향으로 새어 나갔다.**
             *   그 조항의 근거는 *"프로그램이 정할 일이지 언어가 정할 일이 아니다"* 이고,
             *   방향이 있는 규칙은 **양쪽을 다 재야** 그 방향이 참이다(§8.8 과 같은 규율).
             *   ⇒ 원천이 참거짓이어도 거절한다. 수를 오가려면 `if` 로 적는다.
             *   실측(2026-09-02): impl/tests 와 lib 어디에도 bool 을 캐스트하는 자리가
             *     없다 — 곧 이 조임의 비용은 0 이다. */
            ty_t src0 = { 0 };
            bool have_src = false;
            for (proven_size_t i = 2; i < n; i++) {
                ty_t ti = tc_infer(c, k[start + i], env, nenv);
                if (!have_src) { src0 = ti; have_src = true; }
            }
            ty_t tgt = tc_word_ty(k[start + 1]->tok.lex);
            /* ★★★ 2026-10-10 (소유자 «bool을 숫자 u8 0과 1로 바꿀 수 있어야 합니다 … 수를 bool로 바꾸는 것은 eq n 0 또는
             *   ne n 0 으로») — 위 «결정 A»(2026-09-03)의 한쪽을 되돌린다: **참거짓에서 정수로**는 `cast` 로 간다.
             *   `true` 는 1, `false` 는 0 이고 어느 정수 타입에도 들어가므로 트랩하지 않는다. 반대쪽(정수 → 참거짓)은 여전히
             *   없다 — 무엇을 묻는지(`ne n. 0 .`)를 적는다. 부동소수점 타입은 대상이 아니다(0/1 을 실수로 받을 까닭이 없다). */
            if (tgt.k == TK_BOOL)
                tc_emit(c, "E-TYPE-KIND", "bool is not numeric: it cannot be a cast target — write the question: `ne n. 0 .` (or `eq n. 0 .`)",
                        k[start + 1]->line);
            else if (have_src && src0.k == TK_BOOL && tgt.k != TK_INT)
                tc_emit(c, "E-TYPE-KIND",
                        "a bool casts to an INTEGER type only (`cast u8 b. .` gives 1 for true and 0 for false) — "
                        "not to a floating-point type",
                        k[start + 1]->line);
            // ★ 열거 → 정수(소유자 2026-10-15 «열거 값을 수 자리에 쓰려면 cast»; 정본 §6.2.16 (5)) — 갈래의 번호(정본 §6.2.7 (2c))를 낸다.
            //   값을 지닌 갈래가 있는 열거는 번호 하나로 값이 다 말해지지 않으므로 받지 않는다.
            else if (have_src && src0.k == TK_NAMED && src0.nname.size && tc_is_enum_name(tc_canon_name(src0.nname))) {
                if (tgt.k != TK_INT)
                    tc_emit(c, "E-TYPE-KIND", "an enum value casts to an INTEGER type only — the variant's number (canon 6.2.7 (2c))",
                            k[start + 1]->line);
                else if (tc_enum_has_payload(tc_canon_name(src0.nname)))
                    tc_emit(c, "E-TYPE-KIND",
                            "this enum has a variant that carries values, so a number alone does not say what the value is — "
                            "`cast` takes the number only of an enum whose variants carry nothing. Ask with `isa` / `match` (canon 6.2.16 (5b))",
                            k[start + 1]->line);
                else tc_cast_enum_note(k[start], tc_canon_name(src0.nname));
            }
            // ★ 정수 → 열거(소유자 2026-10-15 «수->열거도 필요 … 파일에 enum 을 적거나 다시 읽어올 때») — 그 번호를 가진 갈래를 낸다.
            //   어느 갈래의 번호도 아니면 멈춘다(§6.2.16 (5a)). 원천은 정수여야 하고, 값을 지닌 갈래가 있는 열거는 대상이 될 수 없다.
            if (k[start + 1]->kind == LOW_CST_ATOM && tc_is_enum_name(tc_canon_name(k[start + 1]->tok.lex))) {
                proven_u8str_view_t en = tc_canon_name(k[start + 1]->tok.lex);
                if (tc_enum_has_payload(en)) {
                    tc_emit(c, "E-TYPE-KIND", "a number does not cast to an enum whose variants carry values — the number does not say "
                            "what the value holds. Build the variant with `<enum>.<variant> …` (canon 6.2.16 (5b))", k[start + 1]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                if (have_src && src0.k != TK_INT && src0.k != TK_UNKNOWN) {
                    tc_emit(c, "E-TYPE-KIND", "only an integer casts to an enum — it gives the variant with that number (canon 6.2.16 (5a))",
                            k[start + 1]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                ty_t et = tk(TK_NAMED); et.nname = k[start + 1]->tok.lex;
                return et;
            }
            return tgt;
        }
        // ★★★★★ **`widen` 은 표에 있는 관계로만 간다** (2026-09-01, 소유자 결정).
        //
        //   정본 §6.2.5 (4) 는 넓히기가 허용되는 관계를 표로 적고 *"여기 없는 조합은
        //   넓히기가 아니며, 적으면 **번역이 거부된다**"* 고 못박는다. 그런데 이 검사기는
        //   `widen` 을 **아예 안 보고** 있었다 — `cast` 는 바로 위에서 보면서.
        //   그래서 `i8 → u32` 도 `u32 → u8`(좁힘)도 `f64 → u32`(갈래 넘기)도 다 통과했다.
        //
        //   ★ 그중 하나는 트랩도 안 했다: `f64 7.9` → `u32` 가 **조용히 7** 을 냈다
        //     (VM·네이티브 둘 다). §6.2.5 (1) 이 *"값을 잃는 암묵적 변환이 없다"* 고 적은
        //     것과 정면으로 부딪히는 자리다 — 소수부가 사라지는데 아무도 말하지 않았다.
        //
        //   ⇒ 표의 네 규칙을 그대로 강제한다. 어기면 **번역이 거부된다**:
        //       uN → uM (N ≤ M) · iN → iM (N ≤ M) · uN → iM (N < M) · f32 → f64
        //     좁히려면 `narrow`(안 맞으면 트랩), 갈래를 넘거나 부호를 바꾸려면 `cast` 다 —
        //     둘 다 **소스에 적히므로** 읽는 사람이 값이 변할 수 있는 자리를 본다(P5).
        //   ☞ *«번역할 때 거부한다» 고 적어 놓고 실행할 때 트랩하면, 그 규범은 반만 참이다.*
        // ★★★ RFC-0149 §6.7 — `narrow` 도 방향을 말한다: `usize` · `idiff` 가 끼면 `cast` 다. 멈추지 않는 셋(`narrow_try` ·
        //   `narrow_sat` · `narrow_wrap`)은 «안 들어갈 때 무엇을 할지» 를 이름이 고르므로 그대로 선다(소유자 «다 추천대로»).
        //   원천은 여기서 **소리 내어** 잰다(RFC-0148 S4 · 2026-10-14) — 전에는 묻기만 했고(quiet) 아래의 길도 원천을 재지 않아,
        //   `narrow u8 add r. i. . .` 의 `u64 + usize` 가 섰다.
        if (veq(k[start]->tok.lex, "narrow") && n >= 3 && k[start + 1]->kind == LOW_CST_ATOM && !sig_find_at(c, k[start])) {
            ty_t ntgt = tc_word_ty(k[start + 1]->tok.lex);
            if (ntgt.nominal > 1)
                tc_emit(c, "E-TYPE-NOMINAL", "a value enters a `newtype` with `cast` only — `widen` and the `narrow` family change the WIDTH of a number and "
                        "keep its type. Change the width first, then `cast <newtype> <value>` (canon 6.2.9)", k[start]->line);
            ty_t nsrc = tc_infer(c, k[start + 2], env, nenv);
            (void)tc_enum_as_num(c, nsrc, "E-TYPE-KIND", k[start]->line);
            if ((nsrc.k == TK_INT && nsrc.nominal == 1) || (ntgt.k == TK_INT && ntgt.nominal == 1))
                tc_emit(c, "E-TYPE-NOMINAL",
                        "`usize` / `idiff` convert with `cast` only — their width is the implementation's (16 bits up to the widest "
                        "integer), so whether this NARROWS at all depends on the target. Write `cast <type> <value>` (it stops when "
                        "the value does not fit), or pick what happens instead: `narrow_try` / `narrow_sat` / `narrow_wrap`",
                        k[start]->line);
            // ★★★ RFC-0148 S4 — **좁힌 값의 타입은 적힌 대상 타입이다.** 전에는 여기서 답 없이 흘러 «모름» 이 됐다: `narrow u8 x.` 를
            //   어느 선언에나 넣을 수 있었다(하강층은 `u8` 로 알고 있었다 — 두 층을 맞대자 321 자리에서 보였다).
            // ★★ 2026-11-11 (W-20261111-0940 O2 · 정본 §6.2.16 (1a) 의 표) — `narrow` 는 **같은 갈래 안에서 폭을 줄인다.** 갈래를 넘는
            //   것(정수 ↔ 부동)은 `cast` 이고, 넓어지는 쪽은 `widen` 이다. 전엔 `narrow u8 <f64 1.5>` 가 지나 소수부를 버렸고
            //   `narrow u16 <u8>` 이 지났다(값은 그대로였지만 낱말이 말하는 것과 다르다).
            if ((ntgt.k == TK_INT || ntgt.k == TK_FLOAT) && ntgt.bits && (nsrc.k == TK_INT || nsrc.k == TK_FLOAT) && !nsrc.lit) {
                if (ntgt.k != nsrc.k)
                    tc_emit(c, "E-TYPE-KIND", "`narrow` stays within one kind (integer → narrower integer, float → narrower float) — "
                            "between integers and floats the word is `cast` (canon §6.2.16 (1a))", k[start]->line);
                else if (nsrc.bits && nsrc.bits < ntgt.bits)
                    tc_emit(c, "E-TYPE-WIDTH", "`narrow` makes a value NARROWER, and this target is wider than the value — the word "
                            "for that is `widen` (canon §6.2.16 (1a))", k[start]->line);
            }
            if ((ntgt.k == TK_INT || ntgt.k == TK_FLOAT) && ntgt.bits) return ntgt;   // `narrow f32` 도 대상 타입이다
        }
        // RFC-0148 S4 — 멈추지 않는 좁히기 셋도 같다: `narrow_sat` · `narrow_wrap` 은 `T`, `narrow_try` 는 `option T` (시그니처 표 · §6.3.6).
        if (n >= 3 && k[start + 1]->kind == LOW_CST_ATOM && !sig_find_at(c, k[start]) &&
            (veq(k[start]->tok.lex, "narrow_sat") || veq(k[start]->tok.lex, "narrow_wrap") || veq(k[start]->tok.lex, "narrow_try"))) {
            ty_t ntgt = tc_word_ty(k[start + 1]->tok.lex);
            if (ntgt.nominal > 1)
                tc_emit(c, "E-TYPE-NOMINAL", "a value enters a `newtype` with `cast` only — `widen` and the `narrow` family change the WIDTH of a number and "
                        "keep its type. Change the width first, then `cast <newtype> <value>` (canon 6.2.9)", k[start]->line);
            for (proven_size_t i = 2; i < n; i++) (void)tc_enum_as_num(c, tc_infer(c, k[start + i], env, nenv), "E-TYPE-KIND", k[start]->line);
            // ★ W-20261115-0229 D1 (정본 §6.2.16 (1a-3)) — 셋의 대상은 정수 타입이다. 부동 대상은 «감기» · «끝값» · «실패» 가 뜻이 없다:
            //   전엔 `narrow_sat f32 <f64>` · `narrow_wrap f32 <u64>` 가 지나 `cast f32` 처럼 반올림했다(넘치면 무한대 — `sat` 이라는 이름과 반대).
            if (ntgt.k == TK_FLOAT)
                tc_emit(c, "E-TYPE-KIND", "`narrow_wrap` / `narrow_sat` / `narrow_try` narrow to an INTEGER type — wrapping, saturating and failing are "
                        "integer outcomes. To a float type the word is `narrow f32` (stops when a finite value overflows) or `cast f32` "
                        "(overflow becomes infinity) — canon §6.2.16 (1a-3)", k[start]->line);
            if (ntgt.k == TK_INT && ntgt.bits) {
                if (!veq(k[start]->tok.lex, "narrow_try")) return ntgt;
                ty_t w = tk(TK_WRAPPED); w.wrap = 1; tc_wrap_payload(&w, ntgt);
                return w;
            }
        }
        if (veq(k[start]->tok.lex, "widen") && n >= 3 && k[start + 1]->kind == LOW_CST_ATOM
            && !sig_find_at(c, k[start])) {
            ty_t tgt = tc_word_ty(k[start + 1]->tok.lex);
            if (tgt.nominal > 1)
                tc_emit(c, "E-TYPE-NOMINAL", "a value enters a `newtype` with `cast` only — `widen` and the `narrow` family change the WIDTH of a number and "
                        "keep its type. Change the width first, then `cast <newtype> <value>` (canon 6.2.9)", k[start]->line);
            ty_t src = tc_infer(c, k[start + 2], env, nenv);
            for (proven_size_t i = 3; i < n; i++) (void)tc_infer(c, k[start + i], env, nenv);
            if (tc_enum_as_num(c, src, "E-WIDEN-KIND", k[start]->line)) return tgt;
            // ★★★ RFC-0149 §6.7 (2026-10-13 소유자 «usize 와 관련된 형변환은 꼭 cast를 쓰게 합시다») — `usize` · `idiff` 는 넓히기의
            //   표 밖이다. 그 폭은 구현이 정하므로(16 비트부터 가장 넓은 정수까지) «넓히는가 좁히는가» 가 대상마다 다르다 —
            //   방향을 말하는 낱말로는 적을 수 없다. `cast` 는 방향을 묻지 않고 안 들어가면 멈춘다.
            if ((src.k == TK_INT && src.nominal == 1) || (tgt.k == TK_INT && tgt.nominal == 1)) {
                tc_emit(c, "E-TYPE-NOMINAL",
                        "`usize` / `idiff` convert with `cast` only — their width is the implementation's (16 bits up to the widest "
                        "integer), so whether this WIDENS or NARROWS depends on the target, and `widen` promises a direction. "
                        "Write `cast <type> <value>`: it asks no direction and stops when the value does not fit", k[start]->line);
                return tgt;
            }
            // ★ 모르면 안 문다 — 폭이 안 실린 값(리터럴·혼합식)은 이 검사의 물음 밖이다.
            //   (거짓양성 하나가 거짓음성 여럿보다 비싸다: 사람이 게이트를 끄게 만든다.)
            bool known = (src.k == TK_INT || src.k == TK_FLOAT) && src.bits
                      && (tgt.k == TK_INT || tgt.k == TK_FLOAT) && tgt.bits;
            // ★ 2026-10-10 — 참거짓은 넓히기의 표에 없다(§6.2.5 (4)). 그런데 «모르면 안 문다» 에 걸려 `widen u8 <bool>` 이
            //   말없이 통과해 1 을 냈다. 참거짓 → 정수의 철자는 `cast` 하나다(§6.2.16 (4)).
            if (src.k == TK_BOOL)
                tc_emit(c, "E-WIDEN-KIND",
                        "a bool is not in the widening table — turning true/false into 1/0 crosses a KIND, "
                        "and that is spelt `cast`: `cast u8 b. .`", k[start]->line);
            if (known) {
                if (src.k != tgt.k) {
                    tc_emit(c, "E-WIDEN-KIND",
                            "widening cannot cross the numeric KIND — integer and floating point "
                            "are different families, and going between them can LOSE the value "
                            "silently (7.9 would become 7). Say it with `cast`, so the place where "
                            "the value may change is written down (the standard, table in the "
                            "types clause)", k[start]->line);
                } else if (tgt.bits < src.bits) {
                    tc_emit(c, "E-WIDEN-NARROW",
                            "this is NARROWING, not widening — the target is smaller than the "
                            "source. `narrow` says so and traps when the value does not fit; "
                            "`widen` promises the value is unchanged", k[start]->line);
                } else if (src.k == TK_INT && src.sign && !tgt.sign) {
                    tc_emit(c, "E-WIDEN-SIGN",
                            "a signed integer cannot widen into an unsigned one — a negative value "
                            "has no place there. Use `cast` if that is what you mean",
                            k[start]->line);
                } else if (src.k == TK_INT && !src.sign && tgt.sign && tgt.bits <= src.bits) {
                    tc_emit(c, "E-WIDEN-SIGN",
                            "an unsigned integer widens into a signed one only when the target is "
                            "STRICTLY wider (uN into iM needs N < M) — at equal width the top of "
                            "the range does not fit", k[start]->line);
                }
            }
            // ★ 2026-11-26 (known-defects/widen-negative-literal-unsigned · 정본 §6.2.16 (4a)) — 리터럴은 폭이 없어 위의 물음 밖이었다.
            //   그래서 `widen u64 -1` · `widen u8 300` 이 검사를 지나 실행 중에 멈췄다(전엔 u64 만 조용히 2^64 − 1). 리터럴의 **값**은
            //   번역 때 알므로, 대상에 들어가지 않으면 여기서 거절한다 — 넓히기는 값을 바꾸지 않는다는 약속이다.
            if (src.k == TK_INT && src.lit && tgt.k == TK_INT && tgt.bits && !lit_fits(src, tgt)) {
                if (src.neg && !tgt.sign)
                    tc_emit(c, "E-WIDEN-SIGN",
                            "a negative literal cannot widen into an unsigned type — the value has no place there. "
                            "Write the value the target can hold, or use `cast` / `narrow_wrap` if you mean its bits",
                            k[start]->line);
                else
                    tc_emit(c, "E-WIDEN-NARROW",
                            "this literal does not fit the target — widening promises the value is unchanged, so a "
                            "literal outside the target's range is not a widening. Write a value that fits, or use "
                            "`narrow` / `narrow_wrap` / `narrow_sat`", k[start]->line);
            }
            return tgt;
        }
        // ── RFC-0052 D1: 전위 이항 수치 op — 피연산자 규칙이 여기에도 적용된다 ──
        {
            proven_u8str_view_t h = k[start]->tok.lex;
            bool arith = veq(h, "add") || veq(h, "sub") || veq(h, "mul") ||
                         veq(h, "div") || veq(h, "mod") || veq(h, "rem");
            bool cmp   = veq(h, "eq") || veq(h, "ne") || veq(h, "lt") ||
                         veq(h, "le") || veq(h, "gt") || veq(h, "ge");
            // ★★★★★ **초월 함수는 부동소수 전용이다** (정본 §6.3.9(1) · 결함 노트 #37, 2026-09-16).
            //   `pow a 2`(a 가 u64)가 `--check` 를 지나 **틀린 값**을 냈다 — `pow 5 2` 가 5 였고
            //   VM·네이티브가 같이 그랬다. 형제들(`sqrt`·`sin`·`exp`·`log`)은 실행 중에 "float-only"
            //   라고 멈추는데 `pow` 만 조용히 답을 냈다. 조용히 틀린 답이 가장 나쁜 갈래다.
            //   ⇒ 정수 피연산자를 **번역에서** 거절한다. 실행까지 갈 이유가 없다.
            {
                bool transc = veq(h, "@pow") || veq(h, "@sqrt") || veq(h, "@sin") || veq(h, "@cos") ||
                              veq(h, "@exp") || veq(h, "@log") || veq(h, "@fmod");
                if (transc && n >= 2 && !sig_find(c, h)) {
                    for (proven_size_t q = 1; q < n; q++) {
                        c->quiet++;
                        ty_t o = tc_infer(c, k[start + q], env, nenv);
                        c->quiet--;
                        if (o.k == TK_INT) {
                            tc_emit(c, "E-TYPE-KIND",
                                    "this is a floating-point-only operation (canon §6.3.9) and it was "
                                    "given an INTEGER. `pow` used to answer anyway — and the answer was "
                                    "wrong (`pow 5 2` gave 5 on both backends), which is the worst kind "
                                    "of wrong: quiet. Convert first (`cast f64 n`), or use repeated "
                                    "multiplication for an integer power", k[start]->line);
                            break;
                        }
                    }
                }
            }
            // ★★★ RFC-0148 S4 (2026-10-14) — 시그니처 표가 이미 답한 낱말들: 부동소수점 함수(`sqrt` … `fmod`)와 `abs` 의 결과는 **`a` 의 타입**,
            //   `min` · `max` 는 «같은 부호의 두 정수, 또는 두 부동» 중 하나다 — 셈과 같은 피연산자 규칙(넓은 쪽). 검사층은 셋 다 «모름» 으로 답해
            //   `return min x. y. .` 를 `u8` 로 내도, `f64` 의 제곱근을 `f32` 로 내도 섰다. 피연산자는 여기서 한 번 잰다.
            {
                bool ffn = veq(h, "@pow") || veq(h, "@sqrt") || veq(h, "@sin") || veq(h, "@cos") || veq(h, "@exp") || veq(h, "@log") ||
                           veq(h, "@fmod") || veq(h, "@floor") || veq(h, "@ceil") || veq(h, "@round");
                if ((ffn || veq(h, "abs")) && n >= 2 && !sig_find(c, h)) {
                    ty_t a0 = tc_infer(c, k[start + 1], env, nenv);
                    for (proven_size_t q = 2; q < n; q++) (void)tc_infer(c, k[start + q], env, nenv);
                    // ★★ 2026-11-11 (W-20261111-0940 O2 · RFC-0052 D14 · 정본 §6.3.9 (1a)) — `abs` 는 부동과 **부호 있는** 정수의 것이다.
                    //   전엔 부호 없는 정수도 받아 그대로 냈다(`neg` 는 2026-10-08 부터 같은 자리에서 E-TYPE-SIGN).
                    if (!ffn && a0.k == TK_INT && !a0.lit && a0.bits && !a0.sign) {
                        tc_emit(c, "E-TYPE-SIGN", "`abs` takes a float or a SIGNED integer (canon §6.3.9 (1a)) — an unsigned value is "
                                "already its own absolute value. Drop the `abs`", k[start]->line);
                        a0.has_rng = false; a0.is_mut = false; return a0;
                    }
                    if (!ffn && a0.k == TK_BOOL) {
                        tc_emit(c, "E-TYPE-KIND", "`abs` takes a number, and a bool is not one (canon §6.3.10)", k[start]->line);
                        ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                    }
                    if ((a0.k == TK_FLOAT || (!ffn && a0.k == TK_INT)) && a0.bits && !a0.lit) { a0.has_rng = false; a0.is_mut = false; return a0; }
                    if (a0.k == TK_FLOAT && a0.lit) return (ty_t){ .k = TK_FLOAT, .lit = true, .fval = 0 };   // 리터럴의 함수는 무타입 부동 상수 — 받는 자리가 폭을 정한다
                    return tk(TK_UNKNOWN);
                }
                if ((veq(h, "min") || veq(h, "max")) && n == 3 && !sig_find(c, h)) {
                    ty_t a0 = tc_infer(c, k[start + 1], env, nenv), b0 = tc_infer(c, k[start + 2], env, nenv);
                    a0.has_rng = false; b0.has_rng = false; a0.is_mut = false; b0.is_mut = false;
                    // 같은 부호의 두 정수만(시그니처 표 · 소유자 2026-10-14 «같은 부호만») — 셈과 달리 값을 지키는 넓히기로 건너지 않는다
                    if (a0.k == TK_INT && b0.k == TK_INT && !a0.lit && !b0.lit && a0.bits && b0.bits && a0.sign != b0.sign) {
                        tc_emit(c, "E-TYPE-SIGN", "`min` / `max` take two integers of the SAME sign — one signed and one unsigned operand has no "
                                "single answer type here. Convert one side first (`cast`)", k[start]->line);
                        ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                    }
                    tc_push_ctx(k, start + 1, 1, b0, a0);
                    tc_push_ctx(k, start + 2, 1, a0, b0);
                    return tc_binop(c, a0, b0, false, k[start]->line);
                }
            }
            // ★★★ **`neg` 는 부호 있는 타입과 부동소수의 것이다** (RFC-0052 D4 — «무부호 neg → 정적 E-TYPE-SIGN». 2026-10-08 에 지음).
            //   결정은 2026-08 에 났는데 지어지지 않았고, 정본으로 옮겨지며 문장도 빠졌다. 그 사이 `neg` 를 `u8` 7 에 대면
            //   18446744073709551609 — **그 타입에 없는 값** — 이 나왔다. 결과의 타입도 «모름» 이어서 아무 자리에나 들어갔다.
            if (veq(h, "neg") && n == 2 && !sig_find(c, h)) {
                ty_t o = tc_infer(c, k[start + 1], env, nenv);
                if (o.k == TK_INT && !o.lit && !o.sign)
                    tc_emit(c, "E-TYPE-SIGN", "`neg` needs a SIGNED integer or a float — an unsigned type has no negative "
                            "values, so the result could not be a value of that type. Widen to a signed type first "
                            "(`neg (widen i16 x)`), or write the subtraction you mean (`wrap_sub 0 x`)", k[start]->line);
                return o;
            }
            // ★★★ RFC-0148 S4 — **넘침 처분을 적은 셈도 셈이다**: `wrap_*` · `sat_*` 의 결과는 `add` 와 같은 타입이고 `chk_*` 는 그
            //   `option` 이다(시그니처 표 · §6.3.6 «맞는 두 정수 → 둘 중 넓은 쪽»). 전에는 «모름» 이어서 `wrap_sub` 의 결과가 어느
            //   선언에나 들어갔고, 피연산자가 맞는지도 보지 않았다.
            {
                bool wr = veq(h, "wrap_add") || veq(h, "wrap_sub") || veq(h, "wrap_mul") ||
                          veq(h, "sat_add") || veq(h, "sat_sub") || veq(h, "sat_mul");
                bool ch = veq(h, "chk_add") || veq(h, "chk_sub") || veq(h, "chk_mul");
                if ((wr || ch) && n == 3 && !sig_find(c, h)) {
                    ty_t a = tc_infer(c, k[start + 1], env, nenv);
                    ty_t b = tc_infer(c, k[start + 2], env, nenv);
                    // ★★ 2026-11-11 (W-20261111-0940 O2) — 넘침 처분은 **정수**의 것이다(정본 §6.3.6 (1) 의 표 — 부동에는 넘친 값이 갈 무한대가
                    //   있다). 전엔 `chk_add` 에 `f64` 를 대면 지나 `option f64` 자리에 2.0 을 냈다(넘침을 볼 일이 없는 셈).
                    if (a.k == TK_FLOAT || b.k == TK_FLOAT) {
                        tc_emit(c, "E-TYPE-KIND", "`wrap_*` · `sat_*` · `chk_*` choose what an INTEGER overflow does (canon §6.3.6 (1)) — "
                                "floating-point arithmetic does not overflow that way (it goes to infinity). Use `add` / `sub` / `mul`", k[start]->line);
                        ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                    }
                    tc_push_ctx(k, start + 1, 1, b, a);   // RFC-0148 §8-11
                    tc_push_ctx(k, start + 2, 1, a, b);
                    ty_t r = tc_binop(c, a, b, false, k[start]->line);
                    if (!ch) return r;
                    ty_t w = tk(TK_WRAPPED); w.wrap = 1;
                    if (r.k == TK_INT && !r.lit && r.bits) tc_wrap_payload(&w, r);
                    return w;
                }
            }
            if ((arith || cmp) && n == 3 && !sig_find(c, h)) {   // 사용자 op 가 가리지 않을 때만
                ty_t a = tc_infer(c, k[start + 1], env, nenv);
                ty_t b = tc_infer(c, k[start + 2], env, nenv);
                // ★★★ 2026-11-02 (W-20261102-1931) — **`mod` 는 정수의 것이다**(RFC-0052 D7 은 `mod` 를 `div_floor` 와 짝지어 정수에서 정했고,
                //   D14 는 부동의 나머지를 `fmod` 로 갈랐다). 부동 피연산자의 `mod` 는 — 스칼라든 부동 레인이든 — `--check` 를 지나
                //   세 처리기 모두에서 실행 중에 멈췄다(VM «unsupported float operation» · «unsupported float vector operation»).
                if (veq(h, "mod") && a.k != TK_INT && b.k != TK_INT &&   // 정수와 섞이면 `E-TYPE-MIX` 가 먼저 말한다(아래 tc_binop)
                    (a.k == TK_FLOAT || b.k == TK_FLOAT || (a.k == TK_VEC && a.vflt) || (b.k == TK_VEC && b.vflt))) {
                    tc_emit(c, "E-TYPE-KIND",
                            (a.k == TK_VEC || b.k == TK_VEC)
                                ? "`mod` is an INTEGER operation and these are floating-point LANES — there is no lane-wise "
                                  "floating-point remainder (canon §6.2.11 (3a)). Take the lanes out and use `math.fmod` on each. "
                                  "This used to pass `--check` and stop at run time on every back end"
                                : "`mod` is an INTEGER operation (canon §6.3.3 (2a)) and it was given a FLOATING-POINT value — the "
                                  "floating-point remainder is `math.fmod` (`use math .`). This used to pass `--check` and stop "
                                  "at run time on every back end", k[start]->line);
                    ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u;
                }
                // RFC-0149 L2 — 굳은 `usize` 와 고정 폭 정수가 셈 · 견줌에서 만났다: 고정 폭 쪽의 식을 댄다(도구가 `cast usize` 로 감싼다)
                g_cmp_eq = veq(h, "eq") || veq(h, "ne");
                // RFC-0148 §8-11 — 한쪽이 무타입이면 다른 쪽의 타입을 그 식까지 내려 보낸다(`bit_and h. sub shl 1 n. . 1 . .`)
                tc_push_ctx(k, start + 1, 1, b, a);
                tc_push_ctx(k, start + 2, 1, a, b);
                return tc_binop(c, a, b, cmp, k[start]->line);
            }
            // ★★★ **논리 op 은 두 경로로 들어온다** — `expr` 섬(중위)과 **여기**(전위 호출).
            //   섬 쪽만 고쳤더니 `and 1 1` 이 그대로 통과했다: 같은 규칙을 두 자리에
            //   걸어야 하는데 한 자리만 걸었다. **한 자리를 고치면 짝이 되는 자리를 늘 물어라**
            //   — 이 저장소가 이미 두 번 배운 것이다(mod 부호 · 슬라이스 원소 폭).
            bool logic = veq(h, "and") || veq(h, "or") || veq(h, "not");
            if (logic && n >= 2 && !sig_find(c, h)) {
                for (proven_size_t q = 1; q < n; q++) {
                    ty_t o = tc_infer(c, k[start + q], env, nenv);   // ★ 소리 내어 잰다 — 섬 쪽과 같은 까닭(RFC-0148 S4)
                    tc_logic_operand(c, o, k[start + q]->line);
                }
                return tk(TK_BOOL);
            }
        }
        // ★★★ **감싸개를 벗기면 알맹이가 나온다** (RFC-0104 §8-2). 위에서 감싸개가 알맹이의
        //   이름을 실었으니 여기서 그것을 돌려준다. 안 그러면 `some_value h` 는 TK_UNKNOWN 이고,
        //   모르는 것은 물지 않으므로 **인자 검사가 조용히 빈다**.
        {
            proven_u8str_view_t uh = k[start]->tok.lex;
            if ((veq(uh, "some_value") || veq(uh, "ok_value")) && n >= 2 && !sig_find(c, uh)) {
                ty_t w = n == 2 ? tc_infer(c, k[start + 1], env, nenv) : tc_infer_run(c, k, start + 1, n - 1, env, nenv);   // 안쪽이 낱말 줄로 올 수 있다
                if (w.k == TK_WRAPPED && w.nname.size) {
                    ty_t pv = tk(TK_NAMED); pv.nname = w.nname; pv.targ = w.targ;
                    return pv;
                }
                if (w.k == TK_WRAPPED && w.pbits && (w.pk == TK_INT || w.pk == TK_FLOAT)) {   // RFC-0149 L4 — 정수 · 부동 알맹이는 제 타입으로 나온다
                    ty_t pv = w.pk == TK_INT ? tk_int(w.pbits, w.psign) : (ty_t){ .k = TK_FLOAT, .bits = w.pbits };
                    pv.nominal = w.pnom; pv.nz = veq(uh, "some_value") && w.pnz;
                    return pv;
                }
                if (w.k == TK_WRAPPED && w.pk == TK_BOOL) return tk(TK_BOOL);
                if (w.k == TK_WRAPPED && w.pk == TK_WRAPPED) return tc_payload_of(w);   // 감싼 것 안의 감싼 것
                if (w.k == TK_WRAPPED && w.pname.size) { ty_t pv = tk(TK_NAMED); pv.nname = w.pname; return pv; }
                if (k[start]->synth) { ty_t u = tk(TK_UNKNOWN); u.bydecl = true; return u; }   // `using` 패스가 지은 꺼냄 — 값은 선언대로 지어진다
                if (w.k == TK_WRAPPED && w.pk == TK_SLICE && w.ebits) {   // 알맹이 슬라이스는 제 원소와 함께 나온다
                    ty_t sl = tk(TK_SLICE); sl.ebits = w.ebits; sl.esign = w.esign; sl.eflt = w.eflt; sl.enom = w.enom;
                    return sl;
                }
                return tk(TK_UNKNOWN);
            }
        }
        // call: head + args
        const tc_sig_t *s = sig_find_at(c, k[start]);
        if (s) {
            // ★ 인자가 파라미터보다 **모자라면** 짝이 어긋나 있다 — 짝지어 대 보면 엉뚱한 자리를 탓한다(권한을 빠뜨린 부름의 `"x"` 가
            //   `u64` 자리에 대어졌다). 그 부름은 인자 수를 보는 검사(`E-CAP-MISSING` · 수 검사)가 거절한다(2026-10-24).
            //   남는 쪽은 C 의 가변 인자(`printf`)라 앞의 고정 파라미터는 그대로 대 본다.
            const bool aligned = n - 1 >= s->nparams;
            for (proven_size_t i = 0; aligned && i + 1 < n && i < s->nparams; i++) {
                ty_t at = tc_infer(c, k[start + 1 + i], env, nenv);
                tc_reason_t ar = compat(s->params[i], at);
                tc_push_ctx(k, start + 1 + i, 1, s->params[i], at);   // RFC-0148 §8-11
                // ★ RFC-0147 (2026-10-12) — 권한 자리에 **다른 종류의 권한**을 댔으면 그 말로 한다(`E-CAP-KIND`). 권한을 받는
                //   빌트인 연산이 라이브러리 뒤로 가면서, 프로그램이 이 실수를 하는 자리가 잎이 아니라 감싸개의 부름이 됐다.
                //   전엔 «이름만 다른 같은 표현의 타입» (`E-TYPE-NOMINAL`)이라고 했다 — 맞는 거절에 틀린 설명이었다.
                proven_u8str_view_t ck = { 0 };
                if (ar == TC_NOMINAL && k[start + 1 + i]->kind == LOW_CST_ATOM &&
                    tc_param_cap_kind(c->curform, k[start + 1 + i]->tok.lex, &ck)) {
                    tc_emit(c, "E-CAP-KIND", "a capability of ANOTHER KIND is handed to this op: the parameter here is declared "
                            "`cap <kind>` with a different kind. One capability never stands in for another — each names a "
                            "different right, and holding one says nothing about the other (RFC-0011)", k[start + 1 + i]->line);
                } else
                tc_flag(c, ar, "E-TYPE-ARG", "call argument type does not match parameter", k[start + 1 + i]->line);
            }
            return s->ret;
        }
        // ★★★ RFC-0148 S4 — **모르는 머리의 피연산자도 본다.** 검사층이 답을 모르는 낱말(잎 낱말 · `cstr_of` …)이면 그 안쪽 식은 아무도
        //   보지 않았다: `call_builtin hash_bytes subslice d. i. j. . .` 의 `subslice` 가 `u64` 첨자를 받아도 말이 없었다. 결과는 여전히
        //   «모름» 이지만 안쪽의 규칙은 선다. 블록(`do … end`)은 문장이라 여기서 보지 않는다.
        //   ★ 머리가 **문장의 낱말**(`if` · `guard` · `while` …)이면 건드리지 않는다 — 조건 자리의 타입 검사는 따로 정할 일이다
        //     (RFC-0092 의 입 막은 추론 · 위 `tc_ctx_t.quiet`). 처음엔 가르지 않아 조건 속의 섞임이 한꺼번에 울었다(시험 글 6).
        if (k[start]->tok.kw == LOW_KW_NONE || veq(k[start]->tok.lex, "call_builtin"))
            for (proven_size_t i = 1; i < n; i++)
                if (k[start + i]->kind == LOW_CST_GROUP || k[start + i]->kind == LOW_CST_FORM || k[start + i]->kind == LOW_CST_ATOM)
                    (void)tc_infer(c, k[start + i], env, nenv);
    }
    return tk(TK_UNKNOWN);
}
ty_t tc_infer_impl(tc_ctx_t *c, const low_cst_t *nd, const tc_var_t *env, proven_size_t nenv) {
    if (!nd) return tk(TK_UNKNOWN);
    if (nd->kind == LOW_CST_ATOM) {
        switch (nd->tok.kind) {
            case LOW_TOK_NUMBER: return ty_of_number(nd->tok.lex);
            case LOW_TOK_STRING: case LOW_TOK_TEXTLIT: { ty_t st = tk(TK_NAMED); st.slit = true; st.sbits = veq(nd->tok.aux, "u") ? 16 : veq(nd->tok.aux, "U") ? 32 : 8; return st; }
            default: break;
        }
        if (nd->tok.kw == LOW_KW_TRUE || nd->tok.kw == LOW_KW_FALSE) return tk(TK_BOOL);
        // ★ RFC-0148 S5 (2026-10-14) — `none` 은 알맹이를 모르는 **option** 이다(받는 자리의 `option T` 와 맞는다 — 알맹이 0 은 늘 호환).
        //   전에는 «모름» 이라 `result` 를 내는 op 이 `return none .` 해도 섰다.
        if (nd->tok.kw == LOW_KW_NONEVAL) { ty_t w = tk(TK_WRAPPED); w.wrap = 1; return w; }
        if (nd->tok.kw == LOW_KW_UNIT) return tk(TK_UNIT);
        // 문자 리터럴은 정수 상수다(정본 §6.1.4 (23)) — 숫자 리터럴처럼 받는 자리의 타입을 취한다
        if (nd->tok.kind == LOW_TOK_CHAR) {
            ty_t t = tk_int(0, false); t.lit = true;
            t.val = low_tok_body(&nd->tok).size == 1 ? (proven_u64)low_tok_body(&nd->tok).ptr[0] : 0;
            return t;
        }
        // 맨 `ok` — 알맹이 없는 result(`output result void e` 의 성공)
        if (nd->tok.kw == LOW_KW_NONE && veq(nd->tok.lex, "ok") && !sig_find_at(c, nd)) {
            bool f0; (void)env_find(env, nenv, nd->tok.lex, &f0);
            if (!f0) { ty_t w = tk(TK_WRAPPED); w.wrap = 2; return w; }
        }
        bool f; ty_t t = env_find(env, nenv, nd->tok.lex, &f);
        if (f) return t;
        // ★★★ **인자 없는 호출도 타입이 있다** (X-0010 · 2026-08-15). `be dist .` 처럼 인자가
        //   하나도 없는 op 호출은 그냥 ATOM 이라, 환경에 없으면 **TK_UNKNOWN** 으로 떨어졌다 —
        //   즉 0인자 op 의 **반환 타입이 통째로 사라졌다**. 그래서 `var t be seconds dist .`
        //   (dist 는 meters 를 돌려준다)가 검사기의 눈에 *"모르는 것"* 이었다.
        //   ★ 환경이 **먼저**다: 같은 이름의 지역이 있으면 그것이 이 자리의 뜻이다.
        {
            const tc_sig_t *s0 = sig_find_at(c, nd);
            if (s0 && s0->nparams == 0) return s0->ret;
        }
        // ★ RFC-0148 S5 — 모듈 맨 위의 상수(`let LIMIT u8 10 .`)는 제 선언의 타입이다(제 모듈 것을 먼저 본다)
        {
            const tc_mconst_t *hit = NULL;
            TCX_EACH(q, g_mcix, g_mc, g_nmc, name, nd->tok.lex) { if (!hit || proven_u8str_view_eq(g_mc[q].mod, c->curmod)) hit = &g_mc[q]; }
            if (hit) return hit->ty;
        }
        // ★ 값을 지니지 않은 갈래의 이름(`red.` · `color.red`)은 제 열거의 값이다(2026-10-15 — 열거끼리 견줌 · `cast`). 같은 이름의 갈래가
        //   여러 열거에 있으면 한정하지 않은 이름은 정하지 않는다.
        if (nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE) {
            proven_u8str_view_t vn = nd->tok.lex, en = { 0 };
            for (proven_size_t q = vn.size; q > 0; q--)
                if (vn.ptr[q - 1] == (proven_byte_t)'.') { en = (proven_u8str_view_t){ vn.ptr, q - 1 }; vn = (proven_u8str_view_t){ vn.ptr + q, vn.size - q }; break; }
            if (en.size) { proven_u8str_view_t eb = en; for (proven_size_t q = en.size; q > 0; q--) if (en.ptr[q - 1] == (proven_byte_t)'.') { eb = (proven_u8str_view_t){ en.ptr + q, en.size - q }; break; } en = eb; }
            const tc_variant_t *vv = variant_find(en, vn);
            if (vv && !vv->np && (!en.size || proven_u8str_view_eq(vv->en, en))) { ty_t et = tk(TK_NAMED); et.nname = vv->en; return et; }
        }
        // ★ RFC-0148 S5 — 지역도 op 도 상수도 아닌 이름은 하강층이 `E-IR-UNDEF` 로 거절한다 — S5 가 «모름» 을 덧붙이지 않는다
        if (nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE && !low_ir_is_builtin_op(nd->tok.lex) &&
            !(nd->tok.lex.size > 8 && memcmp(nd->tok.lex.ptr, "machine.", 8) == 0) && !sig_find_at(c, nd)) {
            ty_t u = tk(TK_UNKNOWN); u.bydecl = true; u.undecl = true; return u;
        }
        // `machine.<이름>` 은 번역 시점에 정해지는 상수다(정본 §5 (4a)) — 무타입 정수 상수(D3), `machine.ptr_caps` 만 참거짓
        if (nd->tok.lex.size > 8 && memcmp(nd->tok.lex.ptr, "machine.", 8) == 0) {
            proven_u8str_view_t mv = nd->tok.lex;   // 참인지 묻는 것들(low_ir.c 의 표와 같다)
            if (veq(mv, "machine.ptr_caps") || veq(mv, "machine.big_endian") || veq(mv, "machine.little_endian") || veq(mv, "machine.has_fpu") ||
                veq(mv, "machine.no_heap") || veq(mv, "machine.no_float") || (mv.size > 11 && memcmp(mv.ptr, "machine.is_", 11) == 0)) return tk(TK_BOOL);
            ty_t mt = tk_int(0, false); mt.lit = true; mt.val = 0; return mt;
        }
        return tk(TK_UNKNOWN);
    }
    // ★ RFC-0148 S5 (2026-10-14) — 묶음 안이 낱말 줄이면(`(some_value some lit pt2 do … end .)`) 줄 전체가 값이다. 전에는 첫 낱말만 쟀다.
    if (nd->kind == LOW_CST_GROUP) return nd->nkids == 1 ? tc_infer(c, nd->kids[0], env, nenv)
                                        : nd->nkids ? tc_infer_run(c, (low_cst_t *const *)nd->kids, 0, nd->nkids, env, nenv) : tk(TK_UNKNOWN);
    if (nd->kind == LOW_CST_ACCESS) return tk(TK_UNKNOWN);  // struct/slice element typing: future
    // ★★ RFC-0132 §13.7 — using 패스가 만든 [using, (send …), <나열>]: send 와 나열 원소를 재고, 값의 타입은 선언이 말한다.
    if (nd->kind == LOW_CST_FORM && (nd->nkids == 3 || nd->nkids == 4) && nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->synth &&
        veq(nd->kids[0]->tok.lex, "using")) {
        (void)tc_infer(c, nd->kids[1], env, nenv);
        (void)tc_infer(c, nd->kids[2], env, nenv);
        ty_t t = tk(TK_UNKNOWN); t.bydecl = true; return t;
    }
    // ★★ RFC-0132 T2b-2 — 나열 리터럴의 **실행 중 원소**도 원소 타입에 들어가야 한다. 상수 원소는 검사층
    //   (`ck_lit_walk`)이 이미 폭을 잰다. 틀 안 자리에 쓰는 원소가 말없이 잘리면(`u8` 칸에 1000) X-0074 의 병이다.
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_LIT &&
        nd->kids[1]->kind == LOW_CST_ATOM && nd->kids[2]->kind == LOW_CST_ATOM &&
        (veq(nd->kids[1]->tok.lex, "array") || veq(nd->kids[1]->tok.lex, "slice") ||
         (veq(nd->kids[1]->tok.lex, "vec") && nd->kids[nd->nkids - 1]->kind != LOW_CST_BLOCK))) {
        ty_t et = ty_of_word(nd->kids[2]->tok.lex);
        if (et.k == TK_NAMED) et.nname = nd->kids[2]->tok.lex;   // T2b-3d — 구조체 원소는 이름으로 맞댄다(E-TYPE-STRUCT)
        proven_size_t e0 = veq(nd->kids[1]->tok.lex, "slice") ? 3 : 4;
        for (proven_size_t q = e0; q < nd->nkids && et.k != TK_UNKNOWN; q++) {
            const low_cst_t *e = nd->kids[q];
            if (e->kind == LOW_CST_BLOCK) {                  // 칸 골라 채우기(T2b-3) — 줄마다 `<번호> <값> .`, 값만 잰다
                for (proven_size_t r = 0; r < e->nkids; r++) {
                    const low_cst_t *cf = e->kids[r];
                    if (cf->kind != LOW_CST_FORM || cf->nkids < 2) continue;
                    if (cf->nkids == 2 && cf->kids[1]->kind == LOW_CST_ATOM && (cf->kids[1]->tok.kind == LOW_TOK_NUMBER ||
                        cf->kids[1]->tok.kw == LOW_KW_TRUE || cf->kids[1]->tok.kw == LOW_KW_FALSE)) continue;
                    ty_t at = cf->nkids == 2 ? tc_infer(c, cf->kids[1], env, nenv) : tc_infer_run(c, cf->kids, 1, cf->nkids - 1, env, nenv);
                    tc_flag(c, compat(et, at), "E-TYPE-SET", "a filled cell's value does not match the list's element type — "
                            "every value is checked against the type written after `lit array`", cf->kids[0]->tok.line);
                }
                continue;
            }
            if (e->kind == LOW_CST_ATOM && (e->tok.kind == LOW_TOK_NUMBER || e->tok.kw == LOW_KW_TRUE ||
                                             e->tok.kw == LOW_KW_FALSE || veq(e->tok.lex, "_"))) continue;
            ty_t at = tc_infer(c, e, env, nenv);
            tc_flag(c, compat(et, at), "E-TYPE-SET", "a list element does not match the list's element type — "
                    "every element is checked against the type written after `lit array`/`lit slice`", e->tok.line ? e->tok.line : nd->line);
        }
        // ★ T2b-3 — `lit vec T N …` 의 타입은 `vec T N` 이다(레인 수·원소 종류가 타입의 일부 — 묶는 자리와 정확히 맞아야 한다)
        if (veq(nd->kids[1]->tok.lex, "vec") && nd->nkids >= 4 && nd->kids[3]->kind == LOW_CST_ATOM && (et.k == TK_INT || et.k == TK_FLOAT)) {
            proven_i64 ln;
            if (tc_int_lit(nd->kids[3]->tok.lex, &ln) && ln > 0 && ln <= 64)
                return (ty_t){ .k = TK_VEC, .bits = et.bits, .sign = et.sign, .lanes = (proven_u8)ln, .vflt = (et.k == TK_FLOAT) };
        }
        // ★ RFC-0148 S5 — `lit array T N …` · `lit slice T …` 의 타입은 원소가 `T` 인 슬라이스다(구조체 원소면 종류만 안다)
        if (veq(nd->kids[1]->tok.lex, "array") || veq(nd->kids[1]->tok.lex, "slice")) {
            if (et.k == TK_INT || et.k == TK_FLOAT || et.k == TK_BOOL) { ty_t sl = tc_slice_of_elem(et); sl.is_mut = true; return sl; }
            ty_t sl = tk(TK_SLICE); sl.is_mut = true; if (et.k == TK_NAMED) sl.nname = et.nname; return sl;
        }
        return tk(TK_UNKNOWN);
    }
    // ★ RFC-0148 S5 — `lit <구조체> do … end` 의 타입은 그 구조체다(칸의 값은 `tc_walk_makes` 가 잰다). 나무에서는 [lit, (<구조체> 몸)] 꼴이다.
    if (nd->kind == LOW_CST_FORM && nd->nkids == 2 && nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_LIT) {
        const low_cst_t *r = nd->kids[1];
        while (r->kind == LOW_CST_GROUP && r->nkids == 1) r = r->kids[0];
        if (r->kind == LOW_CST_FORM && r->nkids >= 2 && r->kids[0]->kind == LOW_CST_ATOM && r->kids[r->nkids - 1]->kind == LOW_CST_BLOCK) {
            ty_t t = ty_of_word(r->kids[0]->tok.lex);
            if (t.k == TK_NAMED) { t.nname = r->kids[0]->tok.lex; t.lit = true; return t; }
        }
    }
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_LIT &&
        nd->kids[1]->kind == LOW_CST_ATOM && nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK &&
        !veq(nd->kids[1]->tok.lex, "array") && !veq(nd->kids[1]->tok.lex, "slice") && !veq(nd->kids[1]->tok.lex, "vec")) {
        ty_t t = ty_of_word(nd->kids[1]->tok.lex);
        if (t.k == TK_NAMED) { t.nname = nd->kids[1]->tok.lex; return t; }
    }
    // `lit array (array T M) N …` — 줄의 배열(§13.10): 원소가 줄인 슬라이스. 사람이 적는 철자는 `lit slice (array T M) <줄>… .` 이고 `low_rows_lower` 가 이 꼴로 옮긴다
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_LIT &&
        nd->kids[1]->kind == LOW_CST_ATOM && veq(nd->kids[1]->tok.lex, "array") && nd->kids[2]->kind != LOW_CST_ATOM) {
        for (proven_size_t q = 3; q < nd->nkids; q++) if (nd->kids[q]->kind != LOW_CST_ATOM) (void)tc_infer(c, nd->kids[q], env, nenv);
        proven_u8str_view_t lf = { 0 }; proven_u8 dp = tc_row_depth(nd->kids[2], &lf);
        if (dp) {
            ty_t e = ty_of_word(lf);
            if (e.k == TK_INT || e.k == TK_FLOAT) { ty_t sl = tc_slice_of_elem(e); sl.erow = dp; sl.erowh = tc_row_shape(nd->kids[2]); sl.is_mut = true; return sl; }
        }
        ty_t sl = tk(TK_SLICE); sl.is_mut = true; return sl;
    }
    if (nd->kind == LOW_CST_FORM) return tc_infer_run(c, nd->kids, 0, nd->nkids, env, nenv);
    return tk(TK_UNKNOWN);
}
