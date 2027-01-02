// low_check_flow.c — actor handlers, state refs, semantic walks, bulk ops, narrower decls, windows, region effects (see low_check_priv.h).
#include "low_check_priv.h"

// 이 op 폼이 어떤 actor 블록 **안에** 있는가 (핸들러면 상태 칸을 맨 이름으로 읽는 것이 정상이다).
// ★ W-20261209-1712 — 전엔 op 마다 모든 폼을 훑어 액터를 찾았다(N²). 액터 블록 안의 폼들을 한 번 모아 주소로 찾는다.
//   폼 배열(주소 · 수)이 바뀌면 다시 모은다 · low_check 가 끝에서 푼다(ck_hand_free).
static struct { const low_cst_t **v; proven_size_t n, cap; low_nidx_t ix; low_cst_t *const *forms; proven_size_t nforms; bool bad; } g_ck_hand;
void ck_hand_free(void) {
    low_free(g_ck_hand.v); low_nidx_free(&g_ck_hand.ix);
    g_ck_hand.v = NULL; g_ck_hand.n = g_ck_hand.cap = 0; g_ck_hand.forms = NULL; g_ck_hand.nforms = 0; g_ck_hand.bad = false;
}
static bool ck_hand_build(const low_parse_result_t *pr) {
    if (g_ck_hand.forms == (low_cst_t *const *)pr->forms && g_ck_hand.nforms == pr->nforms) return !g_ck_hand.bad;
    ck_hand_free();
    g_ck_hand.forms = (low_cst_t *const *)pr->forms; g_ck_hand.nforms = pr->nforms;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (!(f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) && f->kids[0]->tok.kw == LOW_KW_ACTOR)) continue;
        for (proven_size_t b = 0; b < f->nkids; b++) {
            const low_cst_t *blk = f->kids[b];
            if (!blk || blk->kind != LOW_CST_BLOCK) continue;
            for (proven_size_t q = 0; q < blk->nkids; q++) {
                if (g_ck_hand.n == g_ck_hand.cap) {
                    proven_size_t nc = g_ck_hand.cap ? g_ck_hand.cap * 2 : 64;
                    const low_cst_t **nv = (const low_cst_t **)low_realloc(g_ck_hand.v, g_ck_hand.cap * sizeof *nv, nc * sizeof *nv);
                    if (!nv) { g_ck_hand.bad = true; return false; }
                    g_ck_hand.v = nv; g_ck_hand.cap = nc;
                }
                g_ck_hand.v[g_ck_hand.n++] = blk->kids[q];
            }
        }
    }
    // 배열이 다 선 뒤에 색인한다(늘리다 옮겨지면 열쇠가 가리키는 자리가 바뀐다)
    for (proven_size_t k = 0; k < g_ck_hand.n; k++)
        if (!low_nidx_add(&g_ck_hand.ix, (proven_u8str_view_t){ (const proven_byte_t *)(const void *)&g_ck_hand.v[k], sizeof g_ck_hand.v[k] }, (uint32_t)k))
            { g_ck_hand.bad = true; return false; }
    return true;
}
bool ck_form_is_handler_of(const low_parse_result_t *pr, const low_cst_t *opform) {
    if (ck_hand_build(pr)) {
        if (!g_ck_hand.n) return false;
        const proven_u8str_view_t key_ = { (const proven_byte_t *)(const void *)&opform, sizeof opform };
        return low_nidx_first(&g_ck_hand.ix, key_) >= 0;
    }
    for (proven_size_t i = 0; i < pr->nforms; i++) {   // 모자라 못 모았다 — 전처럼 훑는다
        const low_cst_t *f = pr->forms[i];
        if (!(f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) &&
              f->kids[0]->tok.kw == LOW_KW_ACTOR)) continue;
        for (proven_size_t b = 0; b < f->nkids; b++) {
            const low_cst_t *blk = f->kids[b];
            if (!blk || blk->kind != LOW_CST_BLOCK) continue;
            for (proven_size_t q = 0; q < blk->nkids; q++) if (blk->kids[q] == opform) return true;
        }
    }
    return false;
}
static bool ck_is_actor_type(const low_parse_result_t *pr, proven_u8str_view_t nm) {
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *f = pr->forms[i];
        if (f->kind == LOW_CST_FORM && f->nkids >= 2 && ck_atom(f->kids[0]) &&
            f->kids[0]->tok.kw == LOW_KW_ACTOR && ck_atom(f->kids[1]) &&
            proven_u8str_view_eq(f->kids[1]->tok.lex, nm)) return true;
    }
    return false;
}
void ck_collect_actor_locals(const low_cst_t *nd, const low_parse_result_t *pr,
                                    proven_u8str_view_t *names, proven_size_t *n, proven_size_t cap) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) &&
        ck_atom(nd->kids[1]) && ck_atom(nd->kids[2]) &&
        ck_is_actor_type(pr, nd->kids[2]->tok.lex) && *n < cap)
        names[(*n)++] = nd->kids[1]->tok.lex;
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_collect_actor_locals(nd->kids[i], pr, names, n, cap);
}
// ★★★★★ **액터의 상태는 액터 안에만 있다** (정본 §10.2(1) · 결함 노트 #61, 2026-09-16).
void ck_actorfield_walk(low_check_result_t *out, const low_cst_t *nd,
                               const proven_u8str_view_t *names, proven_size_t n) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        veq(nd->kids[0]->tok.lex, "field") && ck_atom(nd->kids[1])) {
        for (proven_size_t i = 0; i < n; i++)
            if (proven_u8str_view_eq(names[i], nd->kids[1]->tok.lex)) {
                emit(out, "E-ACTOR-FIELD",
                     "this reads a STATE FIELD of an actor from outside it. An actor's state lives "
                     "inside the actor and nowhere else (§10.2): the only door is a message "
                     "(`send a <op> …`). If the state were readable from outside, the isolation that "
                     "makes actors safe without locks — one message at a time — would not hold, and "
                     "the reader would see a value between two messages. Add an op to the actor that "
                     "returns what you need",
                     nd->kids[1]->tok.line);
                break;
            }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_actorfield_walk(out, nd->kids[i], names, n);
}
// ★★★★ **빌림은 상태 칸에 살 수 없다** (정본 §8.4.1 · 결함 노트 #74).
void ck_actor_state_refs(low_check_result_t *out, const low_cst_t *actor_form) {
    for (proven_size_t i = 0; i < actor_form->nkids; i++) {
        const low_cst_t *blk = actor_form->kids[i];
        if (!blk || blk->kind != LOW_CST_BLOCK) continue;
        for (proven_size_t j = 0; j < blk->nkids; j++) {
            const low_cst_t *st = blk->kids[j];
            if (!st || st->kind != LOW_CST_FORM || st->nkids < 2 || !ck_atom(st->kids[0])) continue;
            if (st->kids[0]->tok.kw != LOW_KW_STATE) continue;
            for (proven_size_t b = 0; b < st->nkids; b++) {
                const low_cst_t *sb = st->kids[b];
                if (!sb || sb->kind != LOW_CST_BLOCK) continue;
                for (proven_size_t q = 0; q < sb->nkids; q++) {
                    const low_cst_t *fld = sb->kids[q];
                    if (!fld || fld->kind != LOW_CST_FORM) continue;
                    for (proven_size_t z = 1; z < fld->nkids; z++)
                        if (ck_atom(fld->kids[z]) &&
                            (veq(fld->kids[z]->tok.lex, "ref") || veq(fld->kids[z]->tok.lex, "mut_ref"))) {
                            emit(out, "E-ACTOR-STATE-REF",
                                 "an actor STATE field may not be a borrow (`ref` / `mut_ref`). A "
                                 "borrow may not outlive what it borrows (§8.4.1), and a state field "
                                 "lives as long as the actor — there is nowhere here to say what it "
                                 "borrows. Keep a VALUE in state (copy it in), or keep a slice the "
                                 "actor was handed and owns for its lifetime",
                                 fld->line);
                            break;
                        }
                }
            }
        }
    }
}
// ★★★★★ **나갈 때 다시 읽히는 상태 칸을 오류 조건에 쓰지 않는다** (결함 노트 #62, 2026-09-16).
//
//   `errors insufficient gt amount balance .` — 조건이 액터의 상태 칸 `balance` 를 읽는다.
//   성공 경로가 그 칸을 줄이면, **나갈 때 다시 읽힌 조건**이 참이 되어 «조건이 참인데 그 오류를
//   내지 않았다» 가 된다. 그런데 VM 은 그것을 계약 위반(`E-VM-CONTRACT`)이 아니라 **컴파일러
//   결함**(`E-VM-ANALYSIS`)으로 알리고, **네이티브는 아예 검사하지 않는다** — 두 뒤끝이 갈렸다.
//   정본은 `errors` 조건을 들어올 때 값으로 읽는지 나갈 때 값으로 읽는지 적지 않았다(RFC-0115 §8).
//   ⇒ 뜻이 정해질 때까지 **그 모양을 거절한다.** 검사할 수 없는 선언을 안전의 근거로 삼지 않는다.
// (담은 actor 의 BLOCK 은 `op_actor[]` 표가 이미 들고 있다 — 따로 찾지 않는다.)
// 조건 나무가 상태 칸 이름을 읽는가 — **되돌림으로 훑는다**(고정 표는 깊은 조건을 조용히 자른다).
// ★ 조건 나무가 **바뀔 수 있는 이름**을 읽는가. 바뀔 수 있는 것은 셋이다 —
//   액터 상태 칸 · 모듈 `var` · `mut` 파라미터. 그 밖의 이름은 들어올 때와 나갈 때가 같다.

static bool ck_mutset_has(const ck_mutset_t *ms, proven_u8str_view_t v) {
    for (proven_size_t i = 0; i < ms->nn; i++) if (proven_u8str_view_eq(ms->n[i], v)) return true;
    return false;
}
void ck_mutset_add(ck_mutset_t *ms, proven_u8str_view_t v) {
    if (!v.size || ck_mutset_has(ms, v)) return;
    LOW_FIT(ms->n, ms->cap, ms->nn + 1);
    ms->n[ms->nn++] = v;
}
static bool ck_cond_reads_state(const low_cst_t *nd, const low_cst_t *actor_blk,
                                const ck_mutset_t *ms) {
    if (!nd) return false;
    if (ck_atom(nd) && nd->tok.kind == LOW_TOK_IDENT &&
        (ck_name_is_state_field(actor_blk, nd->tok.lex) || ck_mutset_has(ms, nd->tok.lex)))
        return true;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_cond_reads_state(nd->kids[i], actor_blk, ms)) return true;
    return false;
}
void ck_errors_on_state(low_check_result_t *out, const low_cst_t *f,
                               const low_cst_t *actor_blk, const ck_mutset_t *modvars) {
    CK_MUTSET(ms);
    if (modvars) for (proven_size_t i = 0; i < modvars->nn; i++) ck_mutset_add(&ms, modvars->n[i]);
    {   // ★ `mut` 파라미터도 바뀔 수 있다 — 머리가 이미 그것을 밝히고 있다.
        low_op_header_t h = low_op_header(f);
        for (proven_size_t q = 0; q < h.np; q++) if (h.p[q].is_mut) ck_mutset_add(&ms, h.p[q].name);
    }
    for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
        if (!ck_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "errors")) continue;
        for (proven_size_t e = j + 2; e < f->nkids; e++) {          // j+1 은 오류 갈래 이름
            const low_cst_t *n2 = f->kids[e];
            if (!n2 || n2->kind == LOW_CST_BLOCK) break;              // ★ 몸이 시작되면 절은 끝났다
            if (ck_atom(n2) && ck_clause_word(n2->tok.lex)) break;   // 다음 절
            if (ck_cond_reads_state(n2, actor_blk, &ms)) {
                emit(out, "E-ERRORS-STATE",
                     "the condition of this `errors` clause names something whose value can DIFFER "
                     "between entry and exit — an actor state field, a module `var`, or a `mut` "
                     "parameter. An `errors` condition is read on the values the op was ENTERED "
                     "with (canon §6.4.2): the clause says what the CALLER got wrong, and what the "
                     "caller handed over is all it can be blamed for. A name the body may change "
                     "cannot carry that meaning — read on exit it accuses the op of owing an error "
                     "it never owed. Write the condition over the inputs that do not change (and "
                     "module constants), and guard on the changing thing inside the body",
                     f->line);
                return;
            }
        }
    }
}
// ═══ 결함 노트 #30·#33·#66 — **흐름의 구멍 셋** (2026-09-16) ═══

// ① #30 — `output void` 인 op 이 값을 돌려준다.
void ck_void_return(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f,
                           const low_op_header_t *h) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_RETURN) {
        const low_cst_t *v = nd->kids[1];
        bool has_value = v && !(ck_atom(v) && v->tok.kw == LOW_KW_ELSE);
        if (has_value && h->out_s && h->out_s < f->nkids && ck_atom(f->kids[h->out_s]) &&
            veq(f->kids[h->out_s]->tok.lex, "void"))
            emit(out, "E-TYPE-RETURN",
                 "this op declares `output void .` and yet returns a VALUE. A void op returns with "
                 "`return .` alone (§6.5.5(2)) — the value written here goes nowhere, and the caller "
                 "has no place to put it. Declare the type you meant to return, or drop the value",
                 nd->kids[0]->tok.line);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_void_return(out, nd->kids[i], f, h);
}

// ② #66 — 블록 **안**의 `else`(C 식). 앞 블록을 `end else do` 로 닫아야 한다.
void ck_inner_else(low_check_result_t *out, const low_cst_t *blk) {
    if (!blk) return;
    if (blk->kind == LOW_CST_BLOCK)
        for (proven_size_t i = 0; i < blk->nkids; i++) {
            const low_cst_t *st = blk->kids[i];
            if (st && st->kind == LOW_CST_FORM && st->nkids >= 1 && ck_atom(st->kids[0]) &&
                st->kids[0]->tok.kw == LOW_KW_ELSE)
                emit(out, "E-STMT-ELSE",
                     "`else` sits INSIDE the block, the way C writes it. Here a block is closed "
                     "before the other arm opens: `if <cond> do … end else do … end`. Written "
                     "this way the arm used to be accepted by every static check and then dropped at "
                     "lowering — the VM stopped with an unsupported body and the native build "
                     "silently left the op out",
                     st->kids[0]->tok.line);
        }
    for (proven_size_t i = 0; i < blk->nkids; i++) ck_inner_else(out, blk->kids[i]);
}

// ③ #33 — 블록 **안**에서 지은 이름을 블록 **밖**에서 읽는다(안 들어간 길에서는 조용히 0 이었다).
static void ck_block_names(const low_cst_t *blk, proven_u8str_view_t *names, proven_size_t *n,
                           proven_size_t cap) {
    if (!blk) return;
    if (blk->kind == LOW_CST_FORM && blk->nkids >= 2 && ck_atom(blk->kids[0]) &&
        (blk->kids[0]->tok.kw == LOW_KW_LET || blk->kids[0]->tok.kw == LOW_KW_VAR) &&
        ck_atom(blk->kids[1]) && *n < cap)
        names[(*n)++] = blk->kids[1]->tok.lex;
    for (proven_size_t i = 0; i < blk->nkids; i++) ck_block_names(blk->kids[i], names, n, cap);
}
// 이 나무 **어디에서든** 그 이름을 새로 짓는가(let/var) — 그러면 그것은 다른 이름이다.
static bool ck_declares_name(const low_cst_t *nd, proven_u8str_view_t nm) {
    if (!nd) return false;
    // ★ `for` 머리의 이름도 새로 짓는 것이다(2026-10-03) — 안 세면 `for k count …` 가 앞 블록의 `let k` 를 «읽는» 것으로 보였다.
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR ||
         nd->kids[0]->tok.kw == LOW_KW_FOR || veq(nd->kids[0]->tok.lex, "repeat") || veq(nd->kids[0]->tok.lex, "range")) &&
        ck_atom(nd->kids[1]) && proven_u8str_view_eq(nd->kids[1]->tok.lex, nm)) return true;
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_declares_name(nd->kids[i], nm)) return true;
    return false;
}
static bool ck_uses_name(const low_cst_t *nd, proven_u8str_view_t nm) {
    if (!nd) return false;
    if (ck_atom(nd) && nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE &&
        proven_u8str_view_eq(nd->tok.lex, nm)) return true;
    for (proven_size_t i = 0; i < nd->nkids; i++) if (ck_uses_name(nd->kids[i], nm)) return true;
    return false;
}
// ★ 2026-11-11 — 반복 이름(`for x` · `repeat i`)은 칸 이름과 자주 같다: `lit pt do x 1 . end` 의 `x` · `field p. x .` 의 `x` 는 이름을 읽는
//   것이 아니다. 그 두 자리를 빼고 본다(vm_failclause.low 가 그 꼴로 거짓 거절을 냈다).
static bool ck_uses_var2(const low_cst_t *nd, proven_u8str_view_t nm, bool inlit) {
    if (!nd) return false;
    if (ck_atom(nd)) return nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE && proven_u8str_view_eq(nd->tok.lex, nm);
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) && veq(nd->kids[0]->tok.lex, "field"))
        return ck_uses_var2(nd->kids[1], nm, false);
    // `lit <구조체> do <칸> <값> . … end` — 나무는 [lit, [pt, BLOCK]] 이다: `lit` 바로 뒤 마디의 블록에서 줄의 첫 낱말은 칸 이름이다
    bool next_lit = false;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (!k) continue;
        if (ck_atom(k) && k->tok.kw == LOW_KW_LIT) { next_lit = true; continue; }
        if ((inlit || next_lit) && k->kind == LOW_CST_BLOCK) {
            for (proven_size_t r = 0; r < k->nkids; r++) {
                const low_cst_t *ln = k->kids[r];
                if (ln && ln->kind == LOW_CST_FORM) { for (proven_size_t q = 1; q < ln->nkids; q++) if (ck_uses_var2(ln->kids[q], nm, false)) return true; }
                else if (ck_uses_var2(ln, nm, false)) return true;
            }
            next_lit = false; continue;
        }
        if (ck_uses_var2(k, nm, next_lit)) return true;
        if (next_lit && k->kind != LOW_CST_ATOM) next_lit = false;
    }
    return false;
}
static bool ck_uses_var(const low_cst_t *nd, proven_u8str_view_t nm) { return ck_uses_var2(nd, nm, false); }
void ck_scope_escape(low_check_result_t *out, const low_cst_t *body) {
    if (!body || body->kind != LOW_CST_BLOCK) return;
    for (proven_size_t i = 0; i < body->nkids; i++) {
        const low_cst_t *st = body->kids[i];
        if (!st || st->kind != LOW_CST_FORM || st->nkids < 1 || !ck_atom(st->kids[0])) continue;
        low_kw_t kw = st->kids[0]->tok.kw;
        // ★ RFC-0141 — `guard … else do … end` 와 바인딩의 실패 절(펼치면 `guard` 다)의 블록도 블록이다. 전엔 여기서 지은 이름이
        //   문장 뒤에서 읽혔다(안 들어간 길에서는 0) — `else error e do … end` 의 `e` 가 블록 밖으로 새는 길이었다.
        const bool cnt_ = kw == LOW_KW_NONE && (veq(st->kids[0]->tok.lex, "repeat") || veq(st->kids[0]->tok.lex, "range"));
        if (kw != LOW_KW_IF && kw != LOW_KW_WHILE && kw != LOW_KW_FOR && kw != LOW_KW_GUARD && !cnt_) continue;
        proven_u8str_view_t inner[64]; proven_size_t ni = 0;
        // ★★ 2026-11-11 (W-20261111-0940 O2 · 정본 §6.5.3.1 (9)) — **반복의 이름도 블록 안에서만 산다**(`for x xs. do` · `repeat i u64 n. do` ·
        //   `range i u64 a. b. do` 의 x · i). 전엔 블록 뒤에서 읽혀 마지막 원소가 나왔다 — 한 번도 안 돈 길에서는 0.
        proven_size_t nloop_ = 0;   // inner 의 앞 nloop_ 칸은 반복 이름이다(ck_uses_var 로 본다)
        if ((kw == LOW_KW_FOR || cnt_) && st->nkids >= 2 && ck_atom(st->kids[1]) && st->kids[1]->tok.kind == LOW_TOK_IDENT)
            { inner[ni++] = st->kids[1]->tok.lex; nloop_ = 1; }
        for (proven_size_t b = 0; b < st->nkids; b++) {
            const low_cst_t *kb = st->kids[b];
            if (kb && kb->kind == LOW_CST_BLOCK && kw != LOW_KW_GUARD)
                ck_block_names(kb, inner, &ni, 64);
            if (kw == LOW_KW_GUARD && kb && kb->kind == LOW_CST_FORM && kb->nkids && ck_atom(kb->kids[0]) &&
                kb->kids[0]->tok.kw == LOW_KW_ELSE)
                for (proven_size_t z = 1; z < kb->nkids; z++)
                    if (kb->kids[z] && kb->kids[z]->kind == LOW_CST_BLOCK) ck_block_names(kb->kids[z], inner, &ni, 64);
        }
        for (proven_size_t q = 0; q < ni; q++)
            for (proven_size_t j = i + 1; j < body->nkids; j++) {
                const low_cst_t *later = body->kids[j];
                // ★ 뒤에서 **다시 선언**하면 그것은 새 이름이다 — 그 자리부터는 볼 것이 없다
                //   (표준 라이브러리가 같은 이름을 블록 안팎에서 따로 짓는다: lib/sort.low 의 `ti`).
                if (ck_declares_name(later, inner[q])) break;
                if (q < nloop_ ? ck_uses_var(later, inner[q]) : ck_uses_name(later, inner[q])) {
                    emit(out, "E-NAME-SCOPE",
                         "this name was declared INSIDE a block and is read outside it. A block is "
                         "where a name lives (§6.5.1): on the path that did not enter the block the "
                         "name never existed, and the tool used to answer 0 there — a value that "
                         "appears nowhere in the source. Declare it before the block (`var … 0 .`) "
                         "and set it inside",
                         body->kids[j]->line);
                    q = ni; break;
                }
            }
    }
    for (proven_size_t i = 0; i < body->nkids; i++)
        if (body->kids[i]) for (proven_size_t b = 0; b < body->kids[i]->nkids; b++)
            ck_scope_escape(out, body->kids[i]->kids[b]);
}

// ═══ 결함 노트 #20·#28·#35 — **오류 코드를 찍고도 초록이던 셋** (2026-09-16) ═══
//
//   셋 다 `E-IR-UNSUP`("도구가 아직 못 한다")로 나왔고, 그 갈래는 `--check` 를 빨갛게 하지
//   않는다 — 옳은 규칙이다. 틀린 것은 **분류**였다: 이 셋은 «아직 못 한다» 가 아니라
//   «프로그램이 틀렸다» 이거나 «없는 낱말이다». 그래서 각자의 이름으로 거절한다.
void ck_slashslash_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd) return;
    // ★ 렉서는 `//` 를 낱말 `/` **둘**로 쪼갠다. 그 **연속된 둘**만 본다 — `expr` 섬 안의 나눗셈
    //   (`expr a / b`)과 문자열 `"/"` 는 정당하다(실측으로 둘 다 물렸다).
    bool slashslash = false;
    for (proven_size_t i = 0; i + 1 < nd->nkids; i++) {
        const low_cst_t *a = nd->kids[i], *b = nd->kids[i + 1];
        if (ck_atom(a) && ck_atom(b) && a->tok.kind != LOW_TOK_STRING && b->tok.kind != LOW_TOK_STRING &&
            a->tok.lex.size == 1 && a->tok.lex.ptr[0] == (proven_byte_t)'/' &&
            b->tok.lex.size == 1 && b->tok.lex.ptr[0] == (proven_byte_t)'/') { slashslash = true; break; }
    }
    if (slashslash)
        emit(out, "E-VOCAB-REMOVED",
             "`//` is not a comment here — this language has never had it. A comment starts with "
             "`rem` (to the end of the line) or `note <tag>` … `<tag>` (several lines). Until today "
             "`//` slipped through to lowering and was reported as an unsupported FEATURE, which "
             "sent the reader looking for a missing capability instead of a wrong spelling",
             nd->line);
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_slashslash_walk(out, nd->kids[i]);
}
// ★ RFC-0143 — `break <n> .` · `continue <n> .`: n 은 둘러싼 되풀이의 수 안의 정수 리터럴이다(1 = 가장 안쪽).
//   leave 낱말은 폼의 머리일 수도, 실패 절 안(`… else break 2 .`)의 낱말일 수도 있어 형제를 훑는다.
static void ck_loopcount_at(low_check_result_t *out, const low_cst_t *nd, proven_size_t i, proven_size_t depth) {
    if (i + 1 >= nd->nkids || !ck_atom(nd->kids[i + 1]) || nd->kids[i + 1]->tok.kind != LOW_TOK_NUMBER || depth == 0) return;
    proven_u8str_view_t lx = nd->kids[i + 1]->tok.lex;
    proven_size_t v = 0; bool digits = lx.size > 0;
    for (proven_size_t z = 0; z < lx.size; z++) {
        if (lx.ptr[z] < '0' || lx.ptr[z] > '9') { digits = false; break; }
        if (v <= 1000) v = v * 10 + (proven_size_t)(lx.ptr[z] - '0');
    }
    if (!digits || v == 0 || v > depth)
        emit(out, "E-LOOP-COUNT",
             "the number after `break` / `continue` counts the loops around it: 1 is the innermost "
             "(the same as writing no number), 2 is the loop around that one, and so on. It is a plain "
             "decimal literal from 1 up to the number of loops this statement sits in — there is no "
             "loop that far out here",
             nd->kids[i]->tok.line);
}
void ck_loopword_walk_d(low_check_result_t *out, const low_cst_t *nd, proven_size_t depth) {
    if (!nd) return;
    proven_size_t inner = depth;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_WHILE || nd->kids[0]->tok.kw == LOW_KW_FOR))
        inner = depth + 1;
    if (nd->kind == LOW_CST_FORM)
        for (proven_size_t i = 0; i < nd->nkids; i++)
            if (ck_atom(nd->kids[i]) && (nd->kids[i]->tok.kw == LOW_KW_BREAK || nd->kids[i]->tok.kw == LOW_KW_CONTINUE))
                ck_loopcount_at(out, nd, i, depth);
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_loopword_walk_d(out, nd->kids[i], inner);
}
void ck_loopword_walk(low_check_result_t *out, const low_cst_t *nd, bool in_loop) {
    if (!nd) return;
    bool opens_loop = in_loop;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_WHILE || nd->kids[0]->tok.kw == LOW_KW_FOR))
        opens_loop = true;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 1 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_BREAK || nd->kids[0]->tok.kw == LOW_KW_CONTINUE) && !in_loop)
        emit(out, "E-LOOP-OUTSIDE",
             "`break` / `continue` name a loop to leave or to continue, and there is no loop here. "
             "This used to reach lowering and be reported as an unsupported feature — the tool said "
             "\"not built\" about a program that simply has no loop to break out of",
             nd->kids[0]->tok.line);
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_loopword_walk(out, nd->kids[i], opens_loop);
}
void ck_fieldborrow_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        (veq(nd->kids[0]->tok.lex, "ref") || veq(nd->kids[0]->tok.lex, "mut_ref"))) {
        const low_cst_t *t = nd->kids[1];
        while (t && t->kind == LOW_CST_GROUP && t->nkids == 1) t = t->kids[0];
        if (t && t->kind == LOW_CST_FORM && t->nkids >= 2 && ck_atom(t->kids[0]) &&
            veq(t->kids[0]->tok.lex, "field"))
            emit(out, "E-BORROW-FIELD",
                 "a borrow of a FIELD is not built. A borrow carries a lifetime, and a field's "
                 "lifetime is the whole value's — there is no way to say that yet, so the tool "
                 "refuses instead of lowering something it cannot check (it used to report this as "
                 "an unsupported feature AND still print `check: ok`). Copy the field into a local "
                 "and borrow that, or pass the whole value as `mut`",
                 nd->kids[0]->tok.line);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_fieldborrow_walk(out, nd->kids[i]);
}

// ═══ 결함 노트 #31·#39·#44·#45·#58 — **타입 검사를 지나 실행에서 멈추던 다섯** (2026-09-16) ═══
//
//   다섯 모양이 `--check` 를 지나 실행 중 `E-VM-TYPE` 으로 멈췄다. 실행까지 갈 이유가 없다:
//   타입은 머리에 적혀 있고, 그 머리를 읽으면 셋 다 번역에서 말할 수 있다.

// 이름이 이 op 의 파라미터라면 그 **알맹이 타입 낱말**을 돌려준다(없으면 빈 것).
static proven_u8str_view_t ck_param_core_word(const low_cst_t *f, const low_op_header_t *h,
                                              proven_u8str_view_t nm) {
    for (proven_size_t q = 0; q < h->np; q++)
        if (proven_u8str_view_eq(h->p[q].name, nm)) {
            proven_size_t cw = h->p[q].core;
            if (cw < f->nkids && ck_atom(f->kids[cw])) return f->kids[cw]->tok.lex;
            break;
        }
    return (proven_u8str_view_t){ 0 };
}
static bool ck_is_arith_word(proven_u8str_view_t w) {
    return veq(w, "add") || veq(w, "sub") || veq(w, "mul") || veq(w, "div") || veq(w, "mod") ||
           veq(w, "lt") || veq(w, "le") || veq(w, "gt") || veq(w, "ge") ||
           veq(w, "eq") || veq(w, "ne");
}
// 지역 이름의 **선언된 타입 낱말**(`let p be point …` → `point`). 없으면 빈 것.
static proven_u8str_view_t ck_local_type_word(const low_cst_t *body, proven_u8str_view_t nm) {
    if (!body) return (proven_u8str_view_t){ 0 };
    if (body->kind == LOW_CST_FORM && body->nkids >= 4 && ck_atom(body->kids[0]) &&
        (body->kids[0]->tok.kw == LOW_KW_LET || body->kids[0]->tok.kw == LOW_KW_VAR) &&
        ck_atom(body->kids[1]) && proven_u8str_view_eq(body->kids[1]->tok.lex, nm) &&
        ck_atom(body->kids[2]) && body->kids[2]->tok.kw != LOW_KW_BE)
        return body->kids[2]->tok.lex;
    for (proven_size_t i = 0; i < body->nkids; i++) {
        proven_u8str_view_t r = ck_local_type_word(body->kids[i], nm);
        if (r.size) return r;
    }
    return (proven_u8str_view_t){ 0 };
}
static bool ck_name_is_struct(const low_parse_result_t *pr, proven_u8str_view_t ty) {
    if (!ty.size) return false;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *g = pr->forms[i];
        if (g->kind == LOW_CST_FORM && g->nkids >= 2 && ck_atom(g->kids[0]) &&
            g->kids[0]->tok.kw == LOW_KW_STRUCT && ck_atom(g->kids[1]) &&
            proven_u8str_view_eq(g->kids[1]->tok.lex, ty)) return true;
    }
    return false;
}
// 별칭 · `newtype` 의 이름도 구조체를 가리킨다(2026-12-30 · W-20261230-1800) — 전에는 `newtype k pt .` 의 값 둘을 `eq` 로 견주는 글이 `--check` 를 지나
//   돌다가 멈췄다. 이름을 끝까지 푸는 것은 하강의 `ir_base_word` 하나다.
static bool ck_name_leads_to_struct(const low_parse_result_t *pr, proven_u8str_view_t ty) {
    return ty.size && (ck_name_is_struct(pr, ty) || ck_name_is_struct(pr, ir_base_word(pr, ty)));
}
// ★★ **자리의 타입에 안 들어가는 리터럴과의 비교는 언제나 같은 답이다** (결함 노트 #32, 2026-09-16).
//   `u8` 지역과 `lt i 256` 은 참일 수밖에 없다. 루프의 끝 조건을 그렇게 적으면 **끝나지 않는다**.
//   대입 자리의 리터럴은 `E-TYPE-WIDTH` 가 오래 전부터 물었는데 **비교 자리는 안 봤다**.
static bool ck_int_range(proven_u8str_view_t ty, proven_i64 *lo, proven_u64 *hi) {
    static const struct { const char *w; proven_i64 lo; proven_u64 hi; } R[] = {
        { "u8", 0, 255u }, { "u16", 0, 65535u }, { "u32", 0, 4294967295u },
        { "i8", -128, 127u }, { "i16", -32768, 32767u }, { "i32", -2147483648LL, 2147483647u },
    };
    for (size_t i = 0; i < sizeof R / sizeof R[0]; i++)
        if (veq(ty, R[i].w)) { *lo = R[i].lo; *hi = R[i].hi; return true; }
    return false;
}
// 십진·십육진 정수 리터럴만 읽는다 — 부동소수·밑줄·부호는 여기서 안 본다(보수적으로 건너뛴다).
bool ck_uint_literal(const low_cst_t *a, proven_u64 *v) {
    if (!a || a->kind != LOW_CST_ATOM || a->tok.kind != LOW_TOK_NUMBER) return false;
    proven_u8str_view_t x = a->tok.lex;
    if (!x.size) return false;
    proven_u64 acc = 0; proven_size_t i = 0; int base = 10;
    if (x.size > 2 && x.ptr[0] == '0' && (x.ptr[1] == 'x' || x.ptr[1] == 'X')) { base = 16; i = 2; }
    for (; i < x.size; i++) {
        proven_u8 ch = x.ptr[i]; int d;
        if (ch == '_') continue;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (base == 16 && ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (base == 16 && ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        else return false;                       // `.`·`e`·접미사 — 정수가 아니다
        if (acc > (~(proven_u64)0 - (proven_u64)d) / (proven_u64)base) return false;  // 넘침 — 안 본다
        acc = acc * (proven_u64)base + (proven_u64)d;
    }
    *v = acc; return true;
}
void ck_cmpwidth_walk(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f,
                             const low_op_header_t *h, const low_cst_t *body) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids == 3 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t w = nd->kids[0]->tok.lex;
        if (veq(w, "lt") || veq(w, "le") || veq(w, "gt") || veq(w, "ge") ||
            veq(w, "eq") || veq(w, "ne")) {
            for (int side = 0; side < 2; side++) {
                const low_cst_t *nm = nd->kids[1 + side], *lit = nd->kids[2 - side];
                if (!ck_atom(nm) || nm->tok.kind != LOW_TOK_IDENT || nm->tok.kw != LOW_KW_NONE) continue;
                proven_u64 v = 0;
                if (!ck_uint_literal(lit, &v)) continue;
                proven_u8str_view_t ty = ck_param_core_word(f, h, nm->tok.lex);
                if (!ty.size) ty = ck_local_type_word(body, nm->tok.lex);
                proven_i64 lo = 0; proven_u64 hi = 0;
                if (!ck_int_range(ty, &lo, &hi)) continue;
                if (v <= hi) continue;
                emit(out, "E-TYPE-WIDTH",
                     "this comparison holds a value that the other side's type cannot hold, so the "
                     "answer is the same for every input — the comparison decides nothing. A name "
                     "declared `u8` is at most 255, `u16` at most 65535, `i8` at most 127; a literal "
                     "beyond that is out of range exactly as it would be in an assignment, where the "
                     "tool has always refused it. Widen the name's type, or compare against a value "
                     "the type can reach. (This is how a loop written `while lt i 256 .` over a `u8` "
                     "counter never ends)",
                     nd->kids[0]->tok.line);
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_cmpwidth_walk(out, nd->kids[i], f, h, body);
}

// ★★ **fold 의 누산값은 첫 입력이고, 그것이 곧 결과다** (결함 노트 #60, 2026-09-16).
//   `fold 0 addu` 의 단계 op 머리를 `input x u8 . input acc u64 .` 로 거꾸로 적어도 통과했고,
//   400 이 넘는 누산값이 `u8` 매개변수로 들어갔다(`f([200,200,200]) = 600`). 차례를 대조할 자리가
//   없었던 것이 아니라 **아무도 안 봤다**: acc' = op(acc, x) 이므로 첫 입력의 타입과 출력 타입은
//   같아야 한다. 다르면 누산이 매 걸음 다른 자리에 들어간다.
void ck_foldorder_walk(low_check_result_t *out, const low_cst_t *nd,
                              const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        (veq(nd->kids[0]->tok.lex, "fold") || veq(nd->kids[0]->tok.lex, "scan")) &&
        ck_atom(nd->kids[2]) && nd->kids[2]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t opn = nd->kids[2]->tok.lex;
        for (proven_size_t i = 0; i < nt; i++) {
            if (!proven_u8str_view_eq(tab[i].name, opn) || !tab[i].form) continue;
            const low_cst_t *g = tab[i].form;
            low_op_header_t gh = low_op_header(g);
            if (gh.np < 1) break;
            proven_size_t cw = gh.p[0].core;
            if (!(cw < g->nkids && ck_atom(g->kids[cw]))) break;
            if (!(gh.out_s && gh.out_s < g->nkids && ck_atom(g->kids[gh.out_s]))) break;
            proven_u8str_view_t a = g->kids[cw]->tok.lex, o = g->kids[gh.out_s]->tok.lex;
            proven_i64 lo1 = 0, lo2 = 0; proven_u64 h1 = 0, h2 = 0;
            // 폭이 있는 정수 타입끼리만 따진다 — 이름만으로는 별칭을 갈라 볼 수 없다.
            if (!(ck_int_range(a, &lo1, &h1) || veq(a, "u64") || veq(a, "i64") || veq(a, "usize"))) break;
            if (!(ck_int_range(o, &lo2, &h2) || veq(o, "u64") || veq(o, "i64") || veq(o, "usize"))) break;
            if (proven_u8str_view_eq(a, o)) break;
            emit(out, "E-FOLD-ORDER",
                 "the accumulator of a `fold`/`scan` is the FIRST input of its op and also its "
                 "output, because each step computes `acc = op(acc, element)`. Here the first input "
                 "and the output are declared with different types, so the running total is handed "
                 "to a parameter that cannot hold it — a `u8` first input takes a total of 600 as "
                 "88 and the answer is silently wrong. Write the op as `input acc <out-type> . "
                 "input x <element-type> .`",
                 nd->kids[0]->tok.line);
            break;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_foldorder_walk(out, nd->kids[i], tab, nt);
}

// ★★ X-0061 (소유자 결정 ⓐ, 2026-09-25) — **판정 op 은 `bool` 을 낸다.** `filter`·`any`·`all`(과 내장 `filter <받는 자리> <op>
//   <원천>`)의 op 이 수를 내도 통과했고 0 아닌 값을 참으로 보았다 — 이 언어는 `bool` 을 수로 보지 않는다(`cast` 도 `bool`
//   을 거절한다). 수 타입(정수·부동소수)을 내는 op 을 거절한다 — `type` 별칭은 밑 타입까지 따라간다(X-0065).
// ★ X-0065 — `type flag u8 .` 같은 **별칭**을 밑 타입 이름까지 따라간다(몇 겹이든, 고리는 8 번에서 끊는다).
//   판정 op 이 별칭으로 수를 내도 E-PIPE-PRED 가 보도록. `newtype` 은 새 타입이라 따라가지 않는다.
static proven_u8str_view_t ck_alias_base(proven_u8str_view_t nm) {
    for (int hop = 0; g_ck_pr && hop < 8; hop++) {
        bool moved = false;
        for (proven_size_t i = 0; i < g_ck_pr->nforms; i++) {
            const low_cst_t *f = g_ck_pr->forms[i];
            if (f->kind != LOW_CST_FORM || f->nkids != 3 || !ck_atom(f->kids[0]) || f->kids[0]->tok.kw != LOW_KW_TYPE) continue;
            if (!(ck_atom(f->kids[1]) && ck_atom(f->kids[2]) && proven_u8str_view_eq(f->kids[1]->tok.lex, nm))) continue;
            nm = f->kids[2]->tok.lex; moved = true; break;
        }
        if (!moved) break;
    }
    return nm;
}

void ck_predbool_walk(low_check_result_t *out, const low_cst_t *nd,
                             const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd) return;
    const low_cst_t *opa = NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t w = nd->kids[0]->tok.lex;
        bool wth = nd->nkids >= 4 && ck_atom(nd->kids[2]) && veq(nd->kids[2]->tok.lex, "with");   // RFC-0121 — `filter op with <식>`
        if ((nd->nkids == 2 || wth) && (veq(w, "filter") || veq(w, "any") || veq(w, "all"))) opa = nd->kids[1];
    }
    if (opa && ck_atom(opa) && opa->tok.kw == LOW_KW_NONE) {
        for (proven_size_t i = 0; i < nt; i++) {
            if (!proven_u8str_view_eq(tab[i].name, opa->tok.lex) || !tab[i].form) continue;
            const low_cst_t *g = tab[i].form;
            low_op_header_t gh = low_op_header(g);
            if (!(gh.out_s && gh.out_s < g->nkids && ck_atom(g->kids[gh.out_s]))) break;
            proven_u8str_view_t o = ck_alias_base(g->kids[gh.out_s]->tok.lex);
            proven_i64 lo = 0; proven_u64 hi = 0;
            if (!(ck_int_range(o, &lo, &hi) || veq(o, "u64") || veq(o, "i64") || veq(o, "usize") ||
                  veq(o, "f32") || veq(o, "f64"))) break;
            emit(out, "E-PIPE-PRED",
                 "the op given to `filter`/`any`/`all` is a PREDICATE — it must answer `bool`. This one "
                 "answers a number, which used to be taken as true when it was not 0. A number is not a "
                 "truth value in this language (`cast` refuses `bool` both ways), so say the question: "
                 "`output bool .` and `return ne x 0 .`",
                 nd->kids[0]->tok.line);
            break;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_predbool_walk(out, nd->kids[i], tab, nt);
}

// ★★ RFC-0121 §6.2 — `with` 문맥은 **참조 없는 복사값**이다(ContextCopy). 단계 op 의 마지막 매개변수(문맥 자리)의 타입을
//   재귀로 본다: 구조체 칸 · enum 갈래의 알맹이(쓰이지 않는 갈래도) · 별칭 · newtype · 인라인 배열의 원소 · option/result 의 알맹이.
//   슬라이스 · 참조 · 포인터 · 권한 · region · owned · actor 는 받지 않는다 — 주소만 복사해 바깥 저장소를 계속 보게 되기 때문이다.
//   모르는 이름(타입 매개변수 등)은 말하지 않는다(거짓 거절보다 말 안 하는 쪽).
static const low_cst_t *ck_ctx_decl(proven_u8str_view_t nm, low_kw_t *kw) {
    for (proven_size_t i = 0; g_ck_pr && i < g_ck_pr->nforms; i++) {
        const low_cst_t *f = g_ck_pr->forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || !ck_atom(f->kids[0]) || !ck_atom(f->kids[1])) continue;
        low_kw_t k = f->kids[0]->tok.kw;
        bool isact = k == LOW_KW_ACTOR;
        if (!(k == LOW_KW_STRUCT || k == LOW_KW_ENUM || k == LOW_KW_TYPE || k == LOW_KW_NEWTYPE || isact)) continue;
        if (!proven_u8str_view_eq(f->kids[1]->tok.lex, nm)) continue;
        *kw = k; return f;
    }
    return NULL;
}
static const char *ck_ctx_bad(low_cst_t *const *k, proven_size_t s, proven_size_t e, int depth);
static const char *ck_ctx_bad_node(const low_cst_t *n, int depth) {
    if (!n) return NULL;
    if (n->kind != LOW_CST_ATOM) return ck_ctx_bad(n->kids, 0, n->nkids, depth + 1);
    return ck_ctx_bad((low_cst_t *const *)&n, 0, 1, depth);
}
static const char *ck_ctx_bad(low_cst_t *const *k, proven_size_t s, proven_size_t e, int depth) {
    if (s >= e || depth > 12) return NULL;
    const low_cst_t *h = k[s];
    if (!ck_atom(h)) return ck_ctx_bad_node(h, depth);
    proven_u8str_view_t w = h->tok.lex;
    static const char *const BAD[][2] = {
        { "slice", "a slice (it carries an address — the context would keep watching storage outside the pipe)" },
        { "ref", "a reference (`ref`)" }, { "mut_ref", "a reference (`mut_ref`)" }, { "mut", "a `mut` place" },
        { "owned", "an `owned` value (a resource with a lifetime, not a setting you can copy)" },
        { "unsafe_ptr", "a raw pointer (`unsafe_ptr`)" }, { "unsafe_fn", "a function pointer (`unsafe_fn`)" },
        { "cstr", "a C string pointer (`cstr`)" }, { "cap", "a capability (`cap`) — authority is passed as an input, never inside a value" },
        { "region", "a region" }, { "stack", "a stack (it lives in a region)" }, { "bitset", "a bitset (it lives in a region)" },
        { "str", "a string view (`str` is a slice)" },
    };
    for (proven_size_t i = 0; i < sizeof BAD / sizeof BAD[0]; i++) if (veq(w, BAD[i][0])) return BAD[i][1];
    if (veq(w, "array") || veq(w, "option") || veq(w, "vec")) {   // 원소 · 알맹이 — 첫 타입 낱말(괄호면 그 안)
        return s + 1 < e ? ck_ctx_bad_node(k[s + 1], depth + 1) : NULL;
    }
    if (veq(w, "result")) {
        for (proven_size_t i = s + 1; i < e; i++) { const char *r = ck_ctx_bad_node(k[i], depth + 1); if (r) return r; }
        return NULL;
    }
    low_kw_t dk = LOW_KW_NONE; const low_cst_t *d = ck_ctx_decl(w, &dk);
    if (!d) return NULL;
    if (dk == LOW_KW_ACTOR) return "an actor (it is a running thing with its own state, not a value to copy)";
    if (dk == LOW_KW_TYPE || dk == LOW_KW_NEWTYPE) return ck_ctx_bad(d->kids, 2, d->nkids, depth + 1);
    const low_cst_t *blk = d->kids[d->nkids - 1];
    if (!blk || blk->kind != LOW_CST_BLOCK) return NULL;
    for (proven_size_t i = 0; i < blk->nkids; i++) {
        const low_cst_t *ln = blk->kids[i];
        if (!ln || ln->kind != LOW_CST_FORM || ln->nkids < 2 || !ck_atom(ln->kids[0])) continue;
        proven_u8str_view_t fw = ln->kids[0]->tok.lex;
        if (veq(fw, "layout") || veq(fw, "satisfies") || veq(fw, "align") || veq(fw, "mmio")) continue;
        if (dk == LOW_KW_STRUCT) { const char *r = ck_ctx_bad(ln->kids, 1, ln->nkids, depth + 1); if (r) return r; }
        else for (proven_size_t q = 2; q < ln->nkids; q += 2) {      // enum: <갈래> (<칸> <타입>)*
            const char *r = ck_ctx_bad_node(ln->kids[q], depth + 1); if (r) return r;
        }
    }
    return NULL;
}
void ck_ctxcopy_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0])) {
        proven_u8str_view_t w = nd->kids[0]->tok.lex;
        proven_size_t opk = (veq(w, "filter") || veq(w, "map") || veq(w, "any") || veq(w, "all") || veq(w, "enumerate")) ? 1 :
                            (veq(w, "scan") || veq(w, "fold") || veq(w, "zip")) ? 2 : 0;
        if (opk && opk + 2 < nd->nkids && ck_atom(nd->kids[opk + 1]) && veq(nd->kids[opk + 1]->tok.lex, "with") && ck_atom(nd->kids[opk])) {
            for (proven_size_t i = 0; i < nt; i++) {
                if (!proven_u8str_view_eq(tab[i].name, nd->kids[opk]->tok.lex) || !tab[i].form) continue;
                const low_cst_t *g = tab[i].form;
                low_op_header_t gh = low_op_header(g);
                if (!gh.np) break;
                const low_param_t *pp = &gh.p[gh.np - 1];
                if (pp->is_mut || pp->is_owned)
                    emit(out, "E-PIPE-CONTEXT-ARG",
                         "the context is handed to the stage op as a COPY, so its parameter cannot be `mut` or `owned` — every call "
                         "gets the same kept value, and a write would have nowhere to go. Take it as a plain value (RFC-0121 §6.1)",
                         nd->kids[0]->tok.line);
                else {
                    const char *r = ck_ctx_bad(g->kids, pp->core, pp->te, 0);
                    if (r) {
                        static char msg[8][420]; static unsigned slot;
                        char *m = msg[slot++ % 8];
                        low_bfmt(m, 420, "a `with` context is a value without references (RFC-0121 §6.2) — this op's context "
                                 "parameter `{}` holds {}. Put the settings into a struct of numbers, bools and enums, or call the "
                                 "op in an explicit loop", low_sv((const char *)pp->name.ptr, (int)pp->name.size), proven_arg_cstr(r));
                        emit(out, "E-PIPE-CONTEXT-TYPE", m, nd->kids[0]->tok.line);
                    }
                }
                break;
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_ctxcopy_walk(out, nd->kids[i], tab, nt);
}

// ★ X-0072 ①(소유자 «추천대로», 2026-09-27) — **`expect` 는 시험의 단언이다.** op 의 몸에 적으면 받아 주고, 거짓이면
//   «this test failed» 라고 말했다 — 시험이 아닌데 시험 실패라고. 계약이 할 일이면 `requires`·`ensures`, 멈춤이면 `panic` 이다.
void ck_expect_place_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_EXPECT) {
        emit(out, "E-EXPECT-PLACE",
             "`expect` is the assertion of a `test` block, and this one is outside any test. In an op body "
             "it used to run and, when false, report that «the test failed» — there was no test. Say what you "
             "mean: a promise about inputs or results is `requires` / `ensures`; stopping on purpose is `panic`",
             nd->kids[0]->tok.line);
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_expect_place_walk(out, nd->kids[i]);
}

// ★★ X-0062 (소유자 결정 ⓒ, 2026-09-25) — **받는 자리가 모자란 것을 번역 시점에 알면 거절한다.** 모르면 실행 중 멈춘다
//   (쓰기의 경계 검사). 여기서 «안다» 는 좁게 잡는다: 원천과 받는 자리의 길이가 둘 다 머리의 계약(`requires eq (len x) N`,
//   `array <N> <T>` 입력도 그리 바뀐다)에 적혀 있고, 사이의
//   스테이지가 개수를 모르는 것(`filter`·`zip`)이 아닐 때다. `take`·`skip` 은 개수를 그대로 셈한다.
static proven_u64 ck_param_array_len(const low_cst_t *f, const low_op_header_t *h, const low_cst_t *nm) {
    // 길이는 머리의 계약 `requires eq (len <이름>) <N> .` 에 있다 — `array <N> <T>` 입력도 여기로 바뀌어 온다(low_using.c).
    (void)h;
    if (!nm || !ck_atom(nm)) return 0;
    for (proven_size_t i = 0; i + 3 < f->nkids; i++) {
        if (!(ck_atom(f->kids[i]) && veq(f->kids[i]->tok.lex, "requires"))) continue;
        const low_cst_t *op = f->kids[i + 1], *ln = f->kids[i + 2], *nv = f->kids[i + 3];
        if (!(ck_atom(op) && veq(op->tok.lex, "eq"))) continue;
        while (ln->kind == LOW_CST_GROUP && ln->nkids == 1) ln = ln->kids[0];   // `(len x)` 는 괄호 한 겹 안의 폼
        if (!(ln->kind == LOW_CST_FORM && ln->nkids == 2 && ck_atom(ln->kids[0]) && veq(ln->kids[0]->tok.lex, "len") &&
              ck_atom(ln->kids[1]) && proven_u8str_view_eq(ln->kids[1]->tok.lex, nm->tok.lex))) continue;
        proven_u64 n = 0;
        if (ck_uint_literal(nv, &n)) return n;
    }
    return 0;
}
// ★ X-0065 ② (2026-09-27, 소유자 «지금») — 길이를 번역 시점에 **확실히** 아는 자리를 넓힌다: 머리의 계약(위) ·
//   역슬래시도 접두사도 없는 문자열 리터럴(바이트 수 = 본문 길이) · 그런 리터럴에 묶인 `let` 이름(`let` 은 다시 묶이지
//   않는다). 이스케이프가 든 리터럴은 «모른다» 로 둔다 — 풀이는 한 곳(low_ir.c `ir_unescape`)에만 산다(X-0070 의 교훈).
//   모르는 것은 실행 중 «받는 자리가 찼다» 가 잡는다.
static proven_u64 ck_lit_len(const low_cst_t *a) {
    if (!a || !ck_atom(a) || a->tok.kind != LOW_TOK_STRING) return 0;
    const proven_u8str_view_t v = low_tok_body(&a->tok);
    if (a->tok.aux.size == 1 && a->tok.aux.ptr[0] == (proven_u8)'r') return v.size;   // 날 문자열 — 본문이 곧 바이트다
    if (a->tok.aux.size) return 0;
    for (proven_size_t i = 0; i < v.size; i++) if (v.ptr[i] == (proven_u8)'\\') return 0;
    return v.size;
}
static const low_cst_t *ck_let_value(const low_cst_t *nd, proven_u8str_view_t nm) {
    if (!nd) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) && nd->kids[0]->tok.kw == LOW_KW_LET &&
        ck_atom(nd->kids[1]) && proven_u8str_view_eq(nd->kids[1]->tok.lex, nm)) {
        const low_cst_t *be = nd->kids[nd->nkids - 2];
        return (ck_atom(be) && veq(be->tok.lex, "be")) ? nd->kids[nd->nkids - 1] : NULL;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) { const low_cst_t *v = ck_let_value(nd->kids[i], nm); if (v) return v; }
    return NULL;
}
static proven_u64 ck_known_len(const low_cst_t *f, const low_op_header_t *h, const low_cst_t *nm) {
    proven_u64 n = ck_param_array_len(f, h, nm);
    if (n) return n;
    if ((n = ck_lit_len(nm))) return n;
    if (nm && ck_atom(nm) && nm->tok.kind == LOW_TOK_IDENT) return ck_lit_len(ck_let_value(h->body, nm->tok.lex));
    return 0;
}
static void ck_collectfull_emit(low_check_result_t *out, proven_u32 line, proven_u64 n, proven_u64 cap) {
    (void)n; (void)cap;
    emit(out, "E-COLLECT-FULL",
         "this puts more elements into a place than it can hold, and both lengths are known here (from "
         "`requires eq (len x) N` — an `array N T` input says the same — or from a plain string literal, "
         "directly or through a `let`). A full place used to drop the rest "
         "without a word; now an overflow never passes: known lengths are refused here, unknown ones stop the "
         "run at the first element that does not fit. Give a place at least as long as the flow, or `take` what fits",
         line);
}
void ck_collectfull_walk(low_check_result_t *out, const low_cst_t *nd,
                                const low_cst_t *f, const low_op_header_t *h) {
    if (!nd) return;
    // `pipe xs do … end` · `bulk xs do … end` · `parallel bulk xs … do … end` 의 `collect into` 용량 검사 (X-0062)
    const low_cst_t *src = NULL, *blk = NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        (veq(nd->kids[0]->tok.lex, "pipe") || veq(nd->kids[0]->tok.lex, "bulk")) &&
        nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) { src = nd->kids[1]; blk = nd->kids[nd->nkids - 1]; }
    else if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
             veq(nd->kids[0]->tok.lex, "parallel") && ck_atom(nd->kids[1]) &&
             veq(nd->kids[1]->tok.lex, "bulk") && nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) {
        src = nd->kids[2]; blk = nd->kids[nd->nkids - 1];
    }
    for (proven_size_t i = 0; !blk && nd->kind == LOW_CST_FORM && i + 1 < nd->nkids; i++) {
        const low_cst_t *nx = nd->kids[i + 1];
        if (ck_atom(nd->kids[i]) && veq(nd->kids[i]->tok.lex, "pipe") && nx->kind == LOW_CST_FORM && nx->nkids >= 2 &&
            nx->kids[nx->nkids - 1]->kind == LOW_CST_BLOCK) { src = nx->kids[0]; blk = nx->kids[nx->nkids - 1]; }
    }
    {
        if (blk) {
            proven_u64 n = ck_known_len(f, h, src);
            for (proven_size_t s = 0; n && s < blk->nkids; s++) {
                const low_cst_t *st = blk->kids[s];
                if (!(st->kind == LOW_CST_FORM && st->nkids && ck_atom(st->kids[0]))) { n = 0; break; }
                proven_u8str_view_t sw = st->kids[0]->tok.lex; proven_u64 k = 0;
                if (veq(sw, "filter") || veq(sw, "zip")) { n = 0; break; }
                if (veq(sw, "take") && st->nkids >= 2 && ck_uint_literal(st->kids[1], &k)) { if (k < n) n = k; continue; }
                if (veq(sw, "skip") && st->nkids >= 2 && ck_uint_literal(st->kids[1], &k)) { n = k < n ? n - k : 0; continue; }
                if (veq(sw, "take") || veq(sw, "skip")) { n = 0; break; }
                if (veq(sw, "collect") && st->nkids >= 3 && ck_atom(st->kids[1]) && veq(st->kids[1]->tok.lex, "into")) {
                    proven_u64 cap = ck_known_len(f, h, st->kids[2]);
                    if (cap && n > cap) ck_collectfull_emit(out, st->kids[0]->tok.line, n, cap);
                    break;
                }
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_collectfull_walk(out, nd->kids[i], f, h);
}

void ck_typeholes_walk(low_check_result_t *out, const low_cst_t *nd,
                              const low_cst_t *f, const low_op_header_t *h,
                              const low_parse_result_t *pr, const low_opinfo_t *tab,
                              proven_size_t nt) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t head = nd->kids[0]->tok.lex;
        // ① #45 — 빌림을 **수처럼** 쓴다: `add p p`(p 는 `ref u64`). `deref p` 가 빠졌다.
        // ② #39 — 구조체를 `eq`/`ne` 로 비교한다. 「같다」의 뜻은 타입마다 다르다.
        // ③ #31 — 부동소수와 **정수 리터럴**을 섞어 셈한다(`div x 2`).
        if (ck_is_arith_word(head)) {
            bool saw_float = false, saw_intlit = false;
            for (proven_size_t q = 1; q < nd->nkids; q++) {
                const low_cst_t *a = nd->kids[q];
                while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
                if (!a || !ck_atom(a)) continue;
                if (a->tok.kind == LOW_TOK_NUMBER) {
                    // ★ X-0070 — 판정은 low_typecheck.c 한 곳(`low_num_is_float`). 여기 사본이 16진을 틀리게 갈랐다.
                    if (low_num_is_float(a->tok.lex)) saw_float = true; else saw_intlit = true;
                    continue;
                }
                if (a->tok.kind != LOW_TOK_IDENT || a->tok.kw != LOW_KW_NONE) continue;
                proven_u8str_view_t pw = ck_param_core_word(f, h, a->tok.lex);
                if (veq(pw, "ref") || veq(pw, "mut_ref")) {
                    emit(out, "E-TYPE-REFVAL",
                         "a BORROW is being used where a number is expected. `ref t` / `mut_ref t` "
                         "names a place, not the value in it — read it with `deref <name>` (and write "
                         "through it with `set <name> …`). It used to pass `--check` and stop at run "
                         "time with `E-VM-TYPE`, which blamed the arithmetic instead of the missing read",
                         a->tok.line);
                    return;
                }
                if (veq(pw, "f32") || veq(pw, "f64")) saw_float = true;
                proven_u8str_view_t lw = pw.size ? pw : ck_local_type_word(h->body, a->tok.lex);
                if (veq(lw, "f32") || veq(lw, "f64")) saw_float = true;
                if ((veq(head, "eq") || veq(head, "ne")) && ck_name_leads_to_struct(pr, lw)) {
                    emit(out, "E-TYPE-KIND",
                         "`eq` / `ne` compare numbers and booleans, not STRUCTS. What \"equal\" means "
                         "for a struct differs by type — every field, or only the identifying one? — so "
                         "the language does not guess: write an op that says it (field by field). This "
                         "used to pass `--check` and stop at run time with `E-VM-TYPE`",
                         a->tok.line);
                    return;
                }
            }
            if (saw_float && saw_intlit) {
                emit(out, "E-TYPE-MIX",
                     "a floating-point value and an INTEGER literal are mixed in one operation. "
                     "Floating point and integers do not convert implicitly (§6.2.5), so write the "
                     "literal as a float (`2.0`) — or convert the other side. It used to pass "
                     "`--check` and stop at run time (`E-VM-TYPE: arithmetic needs ints`)",
                     nd->kids[0]->tok.line);
                return;
            }
        }
        // ④ #44 — `mut_ref`/`ref` 를 받는 자리에 **맨 값**을 넘긴다.
        for (proven_size_t i = 0; i < nt; i++) {
            if (!proven_u8str_view_eq(tab[i].name, head)) continue;
            if (!tab[i].form) break;
            low_op_header_t ch = low_op_header(tab[i].form);
            for (proven_size_t q = 0; q < ch.np && q + 1 < nd->nkids; q++) {
                proven_size_t cw = ch.p[q].core;
                if (cw >= tab[i].form->nkids || !ck_atom(tab[i].form->kids[cw])) continue;
                proven_u8str_view_t want = tab[i].form->kids[cw]->tok.lex;
                if (!veq(want, "ref") && !veq(want, "mut_ref")) continue;
                const low_cst_t *arg = nd->kids[q + 1];
                while (arg && arg->kind == LOW_CST_GROUP && arg->nkids == 1) arg = arg->kids[0];
                bool ok = false;
                if (arg && arg->kind == LOW_CST_FORM && arg->nkids >= 2 && ck_atom(arg->kids[0]) &&
                    (veq(arg->kids[0]->tok.lex, "ref") || veq(arg->kids[0]->tok.lex, "mut_ref")))
                    ok = true;
                if (arg && ck_atom(arg) && arg->tok.kind == LOW_TOK_IDENT) {
                    proven_u8str_view_t aw = ck_param_core_word(f, h, arg->tok.lex);
                    if (!aw.size) aw = ck_local_type_word(h->body, arg->tok.lex);
                    if (veq(aw, "ref") || veq(aw, "mut_ref")) ok = true;
                }
                if (!ok)
                    emit(out, "E-TYPE-ARG",
                         "this op takes a BORROW here (`ref` / `mut_ref`), and a plain value was "
                         "passed. Take the borrow at the call — `mut_ref <name>` — so the reader sees "
                         "where the callee may write. It used to pass `--check` and stop at run time "
                         "with `E-VM-TYPE: deref needs a reference`",
                         arg && ck_atom(arg) ? arg->tok.line : nd->kids[0]->tok.line);
            }
            break;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_typeholes_walk(out, nd->kids[i], f, h, pr, tab, nt);
}
// ⑥ #72 — `sum_neumaier`·`sum_seq` 는 **부동소수 합**이다(결함 노트 #71). 정수 출력에 그대로 돌려주면
//   `--check` 가 통과하고 결과가 `20.0` 으로 찍혔다 — 반환 타입 검사가 그 결과 타입을 몰랐다.
void ck_sum_return(low_check_result_t *out, const low_cst_t *nd, const low_cst_t *f,
                          const low_op_header_t *h) {
    if (!nd) return;
    const low_cst_t *rv = NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_RETURN) {
        rv = nd->kids[1];
        while (rv && rv->kind == LOW_CST_GROUP && rv->nkids == 1) rv = rv->kids[0];
        if (rv && rv->kind == LOW_CST_FORM && rv->nkids >= 1) rv = rv->kids[0];   // 감싼 폼의 머리
    }
    if (rv && ck_atom(rv) && (veq(rv->tok.lex, "@sum_neumaier") || veq(rv->tok.lex, "@sum_seq")) &&
        h->out_s && h->out_s < f->nkids && ck_atom(f->kids[h->out_s])) {
        proven_u8str_view_t ow = f->kids[h->out_s]->tok.lex;
        bool is_int_out = ow.size >= 2 &&
            (ow.ptr[0] == (proven_byte_t)'u' || ow.ptr[0] == (proven_byte_t)'i') &&
            ow.ptr[1] >= (proven_byte_t)'0' && ow.ptr[1] <= (proven_byte_t)'9';
        if (is_int_out)
            emit(out, "E-TYPE-RETURN",
                 "`sum_neumaier` / `sum_seq` add FLOATING-POINT values (a compensated and a running "
                 "sum), so their result is a float — returning it where an integer is declared used to "
                 "pass `--check` and then print `20.0` from an op whose head said `u64`. To add lanes of "
                 "an integer vector use `reduce_add`; to keep the float, declare the output as one",
                 rv->tok.line);
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_sum_return(out, nd->kids[i], f, h);
}
// ═══ 결함 노트 #51 — **실패가 조용히 사라지는 세 자리** (RFC-0115 §8-5, 2026-09-17) ═══
//
//   `result` 는 «실패가 값이다» 를 쓰는 타입이다. 그런데 그 값을 **버리는** 것이 아무 말 없이
//   통과하고 있었다: 문장으로 부르고 답을 안 받거나(`check_port 0 .`), `let r` 에 담고 한 번도
//   안 읽거나, `errors` 절을 적어 놓고 몸통이 그 오류를 **한 번도 내지 않거나**.
//   ⇒ 오류가 아니라 **알림**이다 — 실패를 정말 무시해도 되는 자리가 있고, 그 자리를 적는 문법
//     (`ignore …` 따위)이 아직 없다. 없는 문법을 지키라고 거절할 수는 없다.
// ★ 이 op 이 `result` 를 돌려주는가 — 표에서 찾아 머리의 `output` 첫 낱말을 본다.
static bool ck_op_returns_result(const low_opinfo_t *tab, proven_size_t nt, const low_cst_t *at) {
    const low_opinfo_t *op = ck_find_callee_at(tab, nt, at);   // 한정자가 가리키는 모듈의 op (전엔 이름의 첫 일치)
    if (!op) return false;
    low_op_header_t h = low_op_header(op->form);
    if (!h.out_s || h.out_s >= op->form->nkids) return false;
    const low_cst_t *o = op->form->kids[h.out_s];
    return ck_atom(o) && veq(o->tok.lex, "result");
}
// ★ 이름이 나무에 몇 번 나오는가 — 묶은 자리 말고 **읽는 자리**가 있는지 세려는 것이다.
static proven_size_t ck_name_count(const low_cst_t *nd, proven_u8str_view_t nm) {
    if (!nd) return 0;
    proven_size_t n = (ck_atom(nd) && nd->tok.kind == LOW_TOK_IDENT &&
                       proven_u8str_view_eq(nd->tok.lex, nm)) ? 1 : 0;
    for (proven_size_t i = 0; i < nd->nkids; i++) n += ck_name_count(nd->kids[i], nm);
    return n;
}
// ★★★ RFC-0113 R5 (소유자 2026-10-02) — **값을 버리는 문장**. 문장 자리에 순수한 셈(`add s 100 .` · `eq s 7 .`)이나 `fn` 부름이
//   오면 그 값은 아무 데도 안 간다 — 저자가 뜻한 것은 대개 `set s (add s 100) .` 이다. 이 낱말들은 값만 내고 아무것도 바꾸지
//   않으므로 문장으로 쓸 까닭이 없다. (비트셋 넣기가 `add` 를 같이 쓰던 동안에는 이 규칙에 예외가 필요했다 — `bitset_insert`
//   로 갈라서 예외 없이 선다.) `proc` 부름은 대상이 아니다 — 효과가 일이다.
static bool ck_pure_value_word(proven_u8str_view_t w) {
    static const char *P[] = {
        "add","sub","mul","div","mod","neg","eq","ne","lt","le","gt","ge","and","or","not",
        "bit_and","bit_or","bit_xor","bit_not","shl","shr","rotl","rotr",
        "wrap_add","wrap_sub","wrap_mul","sat_add","sat_sub","sat_mul","chk_add","chk_sub","chk_mul","div_nz","nonzero_or",
        "widen","narrow","narrow_wrap","narrow_sat","narrow_try","cast","len","idx","field","subslice",
        "min","max","abs","@sqrt","@floor","@ceil","@sin","@cos","@exp","@log","@round","@pow","@fmod",
        "count_ones","leading_zeros","trailing_zeros","byte_swap",
        "is_some","is_none","is_ok","is_error","some_value","value_or","ok_value","error_value",
        "bitset_contains","bitset_union","bitset_intersect","bitset_difference","bitset_complement",
        "bitset_is_empty","bitset_is_subset",
        "lane_select","lane_any","lane_all","lane_reverse","lane_rotate","lane_avg","lane_lookup",
        "reduce_add","reduce_mul","reduce_min","reduce_max","splat","expr",
    };
    for (proven_size_t i = 0; i < sizeof P / sizeof P[0]; i++) if (veq(w, P[i])) return true;
    return false;
}
static bool ck_op_is_fn(const low_opinfo_t *tab, proven_size_t nt, proven_u8str_view_t name) {
    for (proven_size_t i = 0; i < nt; i++)
        if (proven_u8str_view_eq(tab[i].name, name)) return tab[i].is_calc;
    return false;
}
// ── ★★★ RFC-0165 (`bulk` · `parallel bulk`) 정적 검사 ──────────────────────────
static const low_cst_t *ck_bulk_unwrap(const low_cst_t *n) {
    while (n && n->kind == LOW_CST_GROUP && n->nkids == 1) n = n->kids[0];
    return n;
}
static bool ck_bulk_slice_root(const low_cst_t *n, proven_u8str_view_t *out) {
    n = ck_bulk_unwrap(n);
    if (!n) return false;
    if (n->kind == LOW_CST_ATOM && n->tok.kind == LOW_TOK_IDENT && n->tok.kw == LOW_KW_NONE) {
        *out = n->tok.lex; return true;
    }
    if (n->kind == LOW_CST_FORM && n->nkids >= 2 && ck_atom(n->kids[0])) {
        if (veq(n->kids[0]->tok.lex, "subslice")) return ck_bulk_slice_root(n->kids[1], out);
        if (veq(n->kids[0]->tok.lex, "view_array") && n->nkids >= 3) return ck_bulk_slice_root(n->kids[2], out);
    }
    return false;
}
static bool ck_bulk_is_actor(const low_parse_result_t *pr, proven_u8str_view_t nm) {
    if (!pr || !nm.size) return false;
    for (proven_size_t i = 0; i < pr->nforms; i++) {
        const low_cst_t *d = pr->forms[i];
        if (d && d->kind == LOW_CST_FORM && d->nkids >= 2 && ck_atom(d->kids[0]) &&
            d->kids[0]->tok.kw == LOW_KW_ACTOR && ck_atom(d->kids[1]) &&
            proven_u8str_view_eq(d->kids[1]->tok.lex, nm))
            return true;
    }
    return false;
}
static bool ck_bulk_scalar_word(proven_u8str_view_t w) {
    return veq(w, "u8") || veq(w, "u16") || veq(w, "u32") || veq(w, "u64") || veq(w, "usize") ||
           veq(w, "i8") || veq(w, "i16") || veq(w, "i32") || veq(w, "i64") || veq(w, "isize") ||
           veq(w, "f32") || veq(w, "f64") || veq(w, "bool") || veq(w, "task") || veq(w, "chan");
}
static void ck_bulk_scan_ty_words(low_cst_t *const *k, proven_size_t lo, proven_size_t hi,
                                  const low_parse_result_t *pr, proven_u8str_view_t *elem_ty,
                                  bool *is_seq, bool *is_bad) {
    for (proven_size_t q = lo; q < hi; q++) {
        if (!ck_atom(k[q])) continue;
        proven_u8str_view_t w = k[q]->tok.lex;
        if (veq(w, "mut") || veq(w, "owned") || veq(w, "view")) continue;
        if (veq(w, "slice")) {
            *is_seq = true;
            if (q + 1 < hi && ck_atom(k[q + 1])) *elem_ty = k[q + 1]->tok.lex;
            return;
        }
        if (veq(w, "array")) {
            *is_seq = true;
            if (q + 2 < hi && ck_atom(k[q + 2])) *elem_ty = k[q + 2]->tok.lex;
            return;
        }
        if (ck_bulk_is_actor(pr, w) || ck_bulk_scalar_word(w) || veq(w, "ref") || veq(w, "mut_ref")) {
            *is_bad = true; return;
        }
        return;
    }
}
static void ck_bulk_find_bind_ty(const low_cst_t *nd, proven_u8str_view_t nm, const low_parse_result_t *pr,
                                 proven_u8str_view_t *elem_ty, bool *is_seq, bool *is_bad) {
    if (!nd || *is_seq || *is_bad) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) &&
        ck_atom(nd->kids[1]) && proven_u8str_view_eq(nd->kids[1]->tok.lex, nm)) {
        proven_size_t be = nd->nkids;
        for (proven_size_t z = 2; z < nd->nkids; z++)
            if (ck_atom(nd->kids[z]) && nd->kids[z]->tok.kw == LOW_KW_BE) { be = z; break; }
        ck_bulk_scan_ty_words(nd->kids, 2, be, pr, elem_ty, is_seq, is_bad);
        if (!*is_seq && !*is_bad && be + 1 < nd->nkids) {
            const low_cst_t *rhs = ck_bulk_unwrap(nd->kids[be + 1]);
            if (rhs && rhs->kind == LOW_CST_FORM && rhs->nkids && ck_atom(rhs->kids[0])) {
                if (rhs->kids[0]->tok.kw == LOW_KW_SPAWN) *is_bad = true;
                else if (veq(rhs->kids[0]->tok.lex, "lit") || veq(rhs->kids[0]->tok.lex, "subslice") ||
                         veq(rhs->kids[0]->tok.lex, "view_array") || veq(rhs->kids[0]->tok.lex, "include_text"))
                    *is_seq = true;
            } else if (rhs && rhs->kind == LOW_CST_ATOM && rhs->tok.kind == LOW_TOK_STRING)
                *is_seq = true;
        }
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_bulk_find_bind_ty(nd->kids[i], nm, pr, elem_ty, is_seq, is_bad);
}
static void ck_bulk_check_source(low_check_result_t *out, const low_cst_t *src, const low_cst_t *f,
                                 const low_op_header_t *h, const low_parse_result_t *pr,
                                 proven_u8str_view_t *elem_ty, proven_u32 line) {
    const low_cst_t *u = ck_bulk_unwrap(src);
    if (!u) return;
    if (u->kind == LOW_CST_ATOM) {
        if (u->tok.kind == LOW_TOK_NUMBER || u->tok.kw == LOW_KW_TRUE || u->tok.kw == LOW_KW_FALSE || u->tok.kw == LOW_KW_NONEVAL) {
            emit(out, "E-BULK-SOURCE", "`bulk` requires a finite `slice` or `array` source — scalars and `pull` actor handles cannot be split (RFC-0165)", line);
            return;
        }
        if (u->tok.kind == LOW_TOK_IDENT && u->tok.kw == LOW_KW_NONE) {
            bool is_seq = false, is_bad = false;
            for (proven_size_t q = 0; q < h->np; q++) {
                if (proven_u8str_view_eq(h->p[q].name, u->tok.lex)) {
                    ck_bulk_scan_ty_words(f->kids, h->p[q].core, h->p[q].te, pr, elem_ty, &is_seq, &is_bad);
                    break;
                }
            }
            if (!is_seq && !is_bad && h->body) ck_bulk_find_bind_ty(h->body, u->tok.lex, pr, elem_ty, &is_seq, &is_bad);
            if (is_bad)
                emit(out, "E-BULK-SOURCE", "`bulk` requires a finite `slice` or `array` source — scalars and `pull` actor handles cannot be split (RFC-0165)", line);
        }
    }
}
static bool ck_bulk_target_writable(const low_cst_t *tgt, const low_op_header_t *h,
                                    const ck_bind_t *binds, proven_size_t nb, const low_cst_t *body) {
    const low_cst_t *u = ck_bulk_unwrap(tgt);
    if (u && u->kind == LOW_CST_ATOM && u->tok.kind == LOW_TOK_STRING) return false;
    if (u && ck_lit_len(ck_let_value(body, u->tok.lex))) return false;
    proven_u8str_view_t root = { 0 };
    if (!ck_bulk_slice_root(tgt, &root)) return true;
    for (proven_size_t q = 0; q < h->np; q++) {
        if (proven_u8str_view_eq(h->p[q].name, root)) return h->p[q].is_mut;
    }
    if (ck_name_bytes_ro(binds, nb, root)) return false;
    return true;
}
static const low_opinfo_t *ck_bulk_find_op(const low_opinfo_t *tab, proven_size_t nt, proven_u8str_view_t nm) {
    for (proven_size_t i = 0; i < nt; i++) if (proven_u8str_view_eq(tab[i].name, nm)) return &tab[i];
    return NULL;
}
static proven_u8str_view_t ck_bulk_op_ret(const low_opinfo_t *oi) {
    if (!oi || !oi->form) return (proven_u8str_view_t){ 0 };
    low_op_header_t gh = low_op_header(oi->form);
    if (gh.out_s && gh.out_s < oi->form->nkids && ck_atom(oi->form->kids[gh.out_s]))
        return oi->form->kids[gh.out_s]->tok.lex;
    return (proven_u8str_view_t){ 0 };
}
void ck_bulk_walk(low_check_result_t *out, const low_cst_t *nd,
                         const low_cst_t *f, const low_op_header_t *h,
                         const ck_bind_t *binds, proven_size_t nb,
                         const low_opinfo_t *tab, proven_size_t nt,
                         const low_parse_result_t *pr) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
        veq(nd->kids[0]->tok.lex, "pipe") && nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK) {
        const low_cst_t *blk = nd->kids[nd->nkids - 1];
        for (proven_size_t s = 0; s < blk->nkids; s++) {
            const low_cst_t *st = blk->kids[s];
            if (!st || st->kind != LOW_CST_FORM || !st->nkids || !ck_atom(st->kids[0])) continue;
            proven_u8str_view_t sw = st->kids[0]->tok.lex;
            if (veq(sw, "compact") || veq(sw, "reduce") ||
                (veq(sw, "collect") && st->nkids >= 2 && ck_atom(st->kids[1]) && veq(st->kids[1]->tok.lex, "inplace")))
                emit(out, "E-PIPE-STAGE",
                     "`compact`, `reduce`, and `collect inplace` belong to `bulk` / `parallel bulk`, not sequential `pipe` (RFC-0165)",
                     st->kids[0]->tok.line);
        }
        return;
    }
    bool is_bulk = nd->kind == LOW_CST_FORM && nd->nkids >= 3 && ck_atom(nd->kids[0]) &&
                   veq(nd->kids[0]->tok.lex, "bulk") && nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK;
    bool is_pbulk = nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
                    veq(nd->kids[0]->tok.lex, "parallel") && ck_atom(nd->kids[1]) &&
                    veq(nd->kids[1]->tok.lex, "bulk") && nd->kids[nd->nkids - 1]->kind == LOW_CST_BLOCK;
    if (is_bulk || is_pbulk) {
        proven_u32 bline = nd->kids[0]->tok.line ? nd->kids[0]->tok.line : nd->line;
        const low_cst_t *src = is_pbulk ? nd->kids[2] : nd->kids[1];
        const low_cst_t *blk = nd->kids[nd->nkids - 1];
        proven_size_t min_start = is_pbulk ? 3 : 2;
        bool seen_min = false;
        for (proven_size_t q = min_start; q + 1 < nd->nkids; q++) {
            if (ck_atom(nd->kids[q]) && veq(nd->kids[q]->tok.lex, "min")) {
                seen_min = true;
                if (!is_pbulk)
                    emit(out, "E-BULK-MIN", "sequential `bulk` takes no `min` threshold — write `parallel bulk <src> min <n> do … end` or delete `min`", nd->kids[q]->tok.line);
                else {
                    proven_u64 mv = 0;
                    if (!ck_uint_literal(nd->kids[q + 1], &mv) || mv == 0)
                        emit(out, "E-BULK-MIN", "`parallel bulk … min <count>` requires a compile-time integer constant >= 1", nd->kids[q]->tok.line);
                }
            }
        }
        (void)seen_min;
        proven_u8str_view_t elem_ty = { 0 };
        ck_bulk_check_source(out, src, f, h, pr, &elem_ty, bline);
        proven_u8str_view_t src_elem_ty = elem_ty;
        proven_u8str_view_t src_root = { 0 }, zip_root = { 0 };
        (void)ck_bulk_slice_root(src, &src_root);
        bool seen_term = false, seen_filter = false, has_zip = false;
        for (proven_size_t s = 0; s < blk->nkids; s++) {
            const low_cst_t *st = blk->kids[s];
            proven_u8str_view_t sw = { 0 };
            proven_u32 sln = st ? st->line : bline;
            if (st && st->kind == LOW_CST_ATOM) sw = st->tok.lex;
            else if (st && st->kind == LOW_CST_FORM && st->nkids && ck_atom(st->kids[0])) { sw = st->kids[0]->tok.lex; sln = st->kids[0]->tok.line; }
            else { emit(out, "E-BULK-STAGE", "unknown stage inside `bulk`", sln); continue; }
            if (seen_term) {
                emit(out, "E-PIPE-NO-TERMINAL", "a `bulk` stage may not come AFTER the terminal (RFC-0165)", sln);
                break;
            }
            if (veq(sw, "skip") || veq(sw, "take")) {
                if (seen_filter) emit(out, "E-BULK-ORDER", "`skip` and `take` cannot come after `filter` in `bulk` — move them before `filter`, or use sequential `pipe`", sln);
            } else if (veq(sw, "enumerate")) {
                if (seen_filter) emit(out, "E-BULK-ORDER", "`enumerate` cannot come after `filter` in `bulk` — move it before `filter`, or use sequential `pipe`", sln);
                if (st->kind == LOW_CST_FORM && st->nkids >= 2 && ck_atom(st->kids[1])) {
                    const low_opinfo_t *oi = ck_bulk_find_op(tab, nt, st->kids[1]->tok.lex);
                    if (oi && (!oi->is_calc || (oi->declared & EFF_UNSAFE)))
                        emit(out, "E-BULK-IMPURE", "`bulk` stage ops must be pure `fn` (`effects none`) — not `proc` or `unsafe`", sln);
                    proven_u8str_view_t rt = ck_bulk_op_ret(oi);
                    if (rt.size) elem_ty = rt;
                }
            } else if (veq(sw, "zip")) {
                has_zip = true;
                proven_u8str_view_t zty = { 0 };
                if (st->kind == LOW_CST_FORM && st->nkids >= 2) {
                    ck_bulk_check_source(out, st->kids[1], f, h, pr, &zty, sln);
                    (void)ck_bulk_slice_root(st->kids[1], &zip_root);
                }
                if (st->kind == LOW_CST_FORM && st->nkids >= 3 && ck_atom(st->kids[2])) {
                    const low_opinfo_t *oi = ck_bulk_find_op(tab, nt, st->kids[2]->tok.lex);
                    if (oi && (!oi->is_calc || (oi->declared & EFF_UNSAFE)))
                        emit(out, "E-BULK-IMPURE", "`bulk` stage ops must be pure `fn` (`effects none`) — not `proc` or `unsafe`", sln);
                    proven_u8str_view_t rt = ck_bulk_op_ret(oi);
                    if (rt.size) elem_ty = rt;
                }
            } else if (veq(sw, "map")) {
                if (st->kind == LOW_CST_FORM && st->nkids >= 2 && ck_atom(st->kids[1])) {
                    const low_opinfo_t *oi = ck_bulk_find_op(tab, nt, st->kids[1]->tok.lex);
                    if (oi && (!oi->is_calc || (oi->declared & EFF_UNSAFE)))
                        emit(out, "E-BULK-IMPURE", "`bulk` stage ops must be pure `fn` (`effects none`) — not `proc` or `unsafe`", sln);
                    proven_u8str_view_t rt = ck_bulk_op_ret(oi);
                    if (rt.size) elem_ty = rt;
                }
            } else if (veq(sw, "filter")) {
                seen_filter = true;
                if (st->kind == LOW_CST_FORM && st->nkids >= 2 && ck_atom(st->kids[1])) {
                    const low_opinfo_t *oi = ck_bulk_find_op(tab, nt, st->kids[1]->tok.lex);
                    if (oi && (!oi->is_calc || (oi->declared & EFF_UNSAFE)))
                        emit(out, "E-BULK-IMPURE", "`bulk` filter op must be a pure `fn` (`effects none`)", sln);
                }
            } else if (veq(sw, "collect")) {
                seen_term = true;
                bool is_inpl = st->kind == LOW_CST_FORM && st->nkids >= 2 && ck_atom(st->kids[1]) && veq(st->kids[1]->tok.lex, "inplace");
                if (seen_filter)
                    emit(out, "E-BULK-COLLECT-FILTER",
                         "`collect` cannot follow `filter` in `bulk` — use `compact into <dst> .` for 2-pass filtered collection, or `pipe`", sln);
                if (is_inpl) {
                    if (src_elem_ty.size && elem_ty.size && !proven_u8str_view_eq(src_elem_ty, elem_ty))
                        emit(out, "E-TYPE-COLLECT",
                             "`collect inplace .` requires the final stage output element type to match the source element type identically (RFC-0165)", sln);
                    if (!ck_bulk_target_writable(src, h, binds, nb, h->body))
                        emit(out, "E-TYPE-MUT", "`collect inplace .` requires a mutable source (`mut slice` or `var` array)", sln);
                    if (has_zip && src_root.size && zip_root.size && proven_u8str_view_eq(src_root, zip_root))
                        emit(out, "E-EXCL", "in-place `collect inplace .` writes the source while `zip` reads the same buffer — separate the slices", sln);
                } else if (st->kind == LOW_CST_FORM && st->nkids >= 3) {
                    const low_cst_t *dst = st->kids[2];
                    if (!ck_bulk_target_writable(dst, h, binds, nb, h->body))
                        emit(out, "E-TYPE-MUT", "`collect into <dst>` requires a writable target (`mut slice` or `var` array)", sln);
                    proven_u8str_view_t dst_root = { 0 };
                    if (ck_bulk_slice_root(dst, &dst_root)) {
                        if ((src_root.size && proven_u8str_view_eq(dst_root, src_root)) ||
                            (zip_root.size && proven_u8str_view_eq(dst_root, zip_root)))
                            emit(out, "E-EXCL",
                                 seen_filter
                                 ? "`collect into` destination overlaps the source — give a separate buffer (§8.12)"
                                 : "`collect into` destination overlaps the source — write `collect inplace .` for 1:1 in-place update (§8.12 · §6.13)", sln);
                    }
                }
            } else if (veq(sw, "compact")) {
                seen_term = true;
                if (st->kind == LOW_CST_FORM && st->nkids >= 3 && ck_atom(st->kids[1]) && veq(st->kids[1]->tok.lex, "into")) {
                    const low_cst_t *dst = st->kids[2];
                    if (!ck_bulk_target_writable(dst, h, binds, nb, h->body))
                        emit(out, "E-TYPE-MUT", "`compact into <dst>` requires a writable target (`mut slice` or `var` array)", sln);
                    proven_u8str_view_t dst_root = { 0 };
                    if (ck_bulk_slice_root(dst, &dst_root)) {
                        if ((src_root.size && proven_u8str_view_eq(dst_root, src_root)) ||
                            (zip_root.size && proven_u8str_view_eq(dst_root, zip_root)))
                            emit(out, "E-EXCL", "`compact into` destination cannot overlap the source or `zip` input (§8.12)", sln);
                    }
                } else {
                    emit(out, "E-BULK-STAGE", "`compact` requires `into <dst>`: `compact into out. .`", sln);
                }
            } else if (veq(sw, "count")) {
                seen_term = true;
            } else if (veq(sw, "any") || veq(sw, "all")) {
                seen_term = true;
                if (st->kind == LOW_CST_FORM && st->nkids >= 2 && ck_atom(st->kids[1])) {
                    const low_opinfo_t *oi = ck_bulk_find_op(tab, nt, st->kids[1]->tok.lex);
                    if (oi && (!oi->is_calc || (oi->declared & EFF_UNSAFE)))
                        emit(out, "E-BULK-IMPURE", "`bulk` predicate op must be a pure `fn` (`effects none`)", sln);
                }
            } else if (veq(sw, "reduce")) {
                seen_term = true;
                if (st->kind != LOW_CST_FORM || st->nkids < 3 || !ck_atom(st->kids[2])) {
                    emit(out, "E-BULK-STAGE", "`reduce` takes an identity value and an associative operator: `reduce 0 add .`", sln);
                } else {
                    const low_cst_t *init = ck_bulk_unwrap(st->kids[1]);
                    proven_u8str_view_t rop = st->kids[2]->tok.lex;
                    bool assoc = ck_assoc_op(rop) || veq(rop, "wrap_add") || veq(rop, "wrap_mul");
                    bool init_flt = false;
                    if (init && init->kind == LOW_CST_ATOM && init->tok.kind == LOW_TOK_NUMBER) {
                        for (proven_size_t z = 0; z < init->tok.lex.size; z++)
                            if (init->tok.lex.ptr[z] == (proven_u8)'.') init_flt = true;
                    }
                    bool elem_signed = elem_ty.size >= 2 && elem_ty.ptr[0] == (proven_u8)'i' &&
                                       elem_ty.ptr[1] >= (proven_u8)'0' && elem_ty.ptr[1] <= (proven_u8)'9';
                    if (veq(elem_ty, "f32") || veq(elem_ty, "f64") || init_flt)
                        emit(out, "E-PAR-FLOAT",
                             "a FLOAT `reduce` cannot be used in `bulk`: float addition/multiplication is not associative (★ nonassoc_shape_matters). Use sequential `pipe` with `fold` or `sum`", sln);
                    else if (!assoc)
                        emit(out, "E-PAR-ASSOC",
                             "this `reduce` operator is not associative (`add`, `wrap_add`, `wrap_mul`, `min`, `max`, `bit_and`, `bit_or`, `bit_xor` are allowed; RFC-0165)", sln);
                    else if (veq(rop, "add") && elem_signed)
                        emit(out, "E-PAR-ASSOC",
                             "signed trapping `add` in `bulk reduce` can trap in one grouping and not in another — use unsigned `add` or wrapping `wrap_add` (RFC-0165)", sln);
                    if (is_pbulk && init && init->kind == LOW_CST_ATOM && init->tok.kind == LOW_TOK_NUMBER) {
                        proven_u64 iv = 0;
                        bool is_num = ck_uint_literal(init, &iv);
                        if ((veq(rop, "add") || veq(rop, "wrap_add") || veq(rop, "bit_or") || veq(rop, "bit_xor")) && (!is_num || iv != 0))
                            emit(out, "E-PAR-IDENTITY", "`parallel bulk` `reduce` must start from the identity (`0` for `add`/`wrap_add`/`bit_or`/`bit_xor`)", sln);
                        else if (veq(rop, "wrap_mul") && (!is_num || iv != 1))
                            emit(out, "E-PAR-IDENTITY", "`parallel bulk` `reduce … wrap_mul` must start from the identity `1`", sln);
                        else if (veq(rop, "max") && elem_ty.size && elem_ty.ptr[0] == (proven_u8)'u' && (!is_num || iv != 0))
                            emit(out, "E-PAR-IDENTITY", "unsigned `parallel bulk` `reduce … max` must start from the identity `0`", sln);
                    }
                }
            } else {
                emit(out, "E-BULK-STAGE", "stage not supported in `bulk` — `fold`, `scan`, and `sort` belong to sequential `pipe` (RFC-0165)", sln);
            }
        }
        if (!seen_term)
            emit(out, "E-PIPE-NO-TERMINAL", "`bulk` must end with a terminal (`collect`, `compact`, `count`, `reduce`, `any`, or `all`)", bline);
        return;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_bulk_walk(out, nd->kids[i], f, h, binds, nb, tab, nt, pr);
}

// 문장 블록만 본다 — 값 리터럴(`lit T do <칸> <값> . end`)의 칸 줄은 문장이 아니다(칸 이름이 `len` 이어도).
void ck_value_discard_walk(low_check_result_t *out, const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids && ck_atom(nd->kids[0])) {
        low_kw_t hk = nd->kids[0]->tok.kw;
        if (hk == LOW_KW_LIT || hk == LOW_KW_STRUCT || hk == LOW_KW_ENUM || hk == LOW_KW_TRAIT) return;
        // ★ RFC-0150 Q3 — `pipe … do … end` · `bulk … do … end` · `parallel bulk … do … end` 의 줄은 문장이 아니라 스테이지다.
        if (hk == LOW_KW_NONE && (veq(nd->kids[0]->tok.lex, "pipe") || veq(nd->kids[0]->tok.lex, "bulk") ||
                                  (veq(nd->kids[0]->tok.lex, "parallel") && nd->nkids >= 2 && ck_atom(nd->kids[1]) &&
                                   veq(nd->kids[1]->tok.lex, "bulk")))) return;
    }
    if (nd->kind == LOW_CST_BLOCK) {
        for (proven_size_t i = 0; i < nd->nkids; i++) {
            const low_cst_t *s = nd->kids[i];
            if (!s || s->kind != LOW_CST_FORM || !s->nkids || !ck_atom(s->kids[0])) continue;
            if (s->kids[0]->tok.kw != LOW_KW_NONE) continue;
            if (ck_pure_value_word(s->kids[0]->tok.lex) || ck_op_is_fn(tab, nt, s->kids[0]->tok.lex))
                emit(out, "E-VALUE-DISCARDED",
                     "this statement computes a value and drops it — nothing changes. Did you mean "
                     "`set <name> (…) .`? (A pure op or a `fn` call has no effect to be a statement for — "
                     "RFC-0113 R5; to put a number into a bitset write `bitset_insert`)",
                     s->kids[0]->tok.line ? s->kids[0]->tok.line : s->line);
        }
    }
    // ★ 평평한 나무(`--flat`)에서는 `lit T do … end` 가 FORM 으로 안 묶이므로 `lit` 원자 뒤의 블록을 건너뛴다.
    bool after_lit = false;
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *k = nd->kids[i];
        if (ck_atom(k) && (k->tok.kw == LOW_KW_LIT || (k->tok.kw == LOW_KW_NONE &&
                                                        (veq(k->tok.lex, "pipe") || veq(k->tok.lex, "bulk"))))) after_lit = true;
        if (after_lit && k && (k->kind == LOW_CST_BLOCK || k->kind == LOW_CST_FORM)) {   // `T do … end` 은 머리 붙은 블록 FORM 이다
            after_lit = false; continue;
        }
        ck_value_discard_walk(out, k, tab, nt);
    }
}

// ═══ RFC-0113 O3 · O4 (소유자 2026-10-02) — 더 좁게 적을 수 있는 선언을 **알린다**(경고) ═══
//   O3 `W-PROC-PURE`: `effects none` 이고 `mut` 입력이 없고 다른 `proc` 을 안 부르는 **내보내지 않은** `proc` 은 `fn` 으로 적을 수 있다.
//   O4 `W-VAR-NEVER-SET`: 한 번도 안 바뀌는 `var` 는 `let` 으로 적을 수 있다. 어디서 쓰이는지는 **원자 차례**로 본다 —
//     묶기(`low_nest`)는 괄호만 더하고 원자 차례를 안 바꾸므로 `--flat` 과 나무 모드가 같은 답을 낸다. 판정은 보수적이다:
//     쓸 수도 있는 자리(아래)에 한 번이라도 서면 «바뀐다» 로 본다 — 틀린 경고를 내느니 경고를 놓친다.
static void o4_atoms(const low_cst_t *nd, const low_cst_t **buf, proven_size_t *n, proven_size_t cap) {
    if (!nd) return;
    if (nd->kind == LOW_CST_ATOM) { if (*n < cap) buf[(*n)++] = nd; return; }
    if (nd->kind == LOW_CST_BLOCK) return;          // 안의 문장은 따로 본다
    for (proven_size_t i = 0; i < nd->nkids; i++) o4_atoms(nd->kids[i], buf, n, cap);
}
static bool o4_mutating_word(proven_u8str_view_t w) {
    static const char *M[] = { "bitset_insert", "bitset_remove", "push", "pop", "swap", "store", "store_masked",
                               "copy", "write_volatile", "call_builtin", "collect", "compact", "send", "spawn" };
    for (proven_size_t i = 0; i < sizeof M / sizeof M[0]; i++) if (veq(w, M[i])) return true;
    if (w.size && w.ptr[0] == '@') return true;   // `call_builtin` 이 벗겨진 호스트 잎(`@io_read` …) — 조각에 쓸 수 있다
    return w.size > 7 && memcmp(w.ptr, "atomic_", 7) == 0;
}
static bool o4_is_proc(const low_opinfo_t *tab, proven_size_t nt, proven_u8str_view_t w) {
    for (proven_size_t i = 0; i < nt; i++) if (proven_u8str_view_eq(tab[i].name, w)) {
        if (!tab[i].is_calc) return true;
        // ★ W-20261227-1943 — 쓸 수 있는 자리를 받는 `fn`(그 조각을 칸에 담아 돌려주는 짓개 따위)에 넘기는 것도 쓰는 길이다:
        //   그 자리는 `let` 을 거절하므로(`E-TYPE-ARGMUT`) «`let` 으로 적으라» 는 말은 틀린 말이었다.
        const low_cst_t *f = tab[i].form;
        for (proven_size_t z = 0; f && z < f->nkids && f->kids[z]->kind != LOW_CST_BLOCK; z++)
            if (ck_atom(f->kids[z]) && (veq(f->kids[z]->tok.lex, "mut") || veq(f->kids[z]->tok.lex, "mut_ref"))) return true;
        return false;
    }
    return false;
}
// 이 문장(블록 안쪽 제외)에서 이름 x 가 쓰일 수도 있는가
static bool o4_stmt_writes(const low_cst_t *st, proven_u8str_view_t x, const low_opinfo_t *tab, proven_size_t nt) {
    if (st && st->kind == LOW_CST_FORM && st->nkids >= 3 && ck_atom(st->kids[0]) &&
        (veq(st->kids[0]->tok.lex, "bulk") ||
         (veq(st->kids[0]->tok.lex, "parallel") && st->nkids >= 4 && ck_atom(st->kids[1]) && veq(st->kids[1]->tok.lex, "bulk"))) &&
        st->kids[st->nkids - 1]->kind == LOW_CST_BLOCK) {
        const low_cst_t *blk = st->kids[st->nkids - 1];
        const low_cst_t *tf = blk->nkids ? blk->kids[blk->nkids - 1] : NULL;
        proven_u8str_view_t sroot = { 0 };
        if (tf && tf->kind == LOW_CST_FORM && tf->nkids >= 2 && ck_atom(tf->kids[0]) &&
            veq(tf->kids[0]->tok.lex, "collect") && ck_atom(tf->kids[1]) && veq(tf->kids[1]->tok.lex, "inplace") &&
            ck_bulk_slice_root(veq(st->kids[0]->tok.lex, "parallel") ? st->kids[2] : st->kids[1], &sroot) &&
            proven_u8str_view_eq(sroot, x))
            return true;
    }
    const low_cst_t *a[512]; proven_size_t n = 0;
    o4_atoms(st, a, &n, 512);
    if (n >= 512) return true;                       // 다 못 봤으면 «바뀐다» 쪽으로
    bool caller = false;
    for (proven_size_t i = 0; i < n; i++) {
        proven_u8str_view_t w = a[i]->tok.lex;
        if (a[i]->tok.kind == LOW_TOK_IDENT && proven_u8str_view_eq(w, x)) {
            if (caller) return true;
            if (i) {
                proven_u8str_view_t pv = a[i - 1]->tok.lex;
                if (veq(pv, "mut_ref") || veq(pv, "mut") || veq(pv, "into") || veq(pv, "using")) return true;
            }
            proven_size_t j = i;
            // `subslice` 도 자리를 그대로 가리킨다(복사하지 않는다) — `set idx subslice x … . i . v .` 는 x 를 쓴다
            while (j && (veq(a[j - 1]->tok.lex, "idx") || veq(a[j - 1]->tok.lex, "field") || veq(a[j - 1]->tok.lex, "subslice"))) j--;
            if (j >= 2 && veq(a[j - 2]->tok.lex, "view_array")) j -= 2;   // `view_array T x` 도 x 의 자리를 그대로 가리킨다
            if (j && a[j - 1]->tok.kw == LOW_KW_SET) return true;
            // `let w mut slice t subslice x … .` — 쓸 수 있는 보기로 묶는 것도 x 를 쓰는 길이다(그 이름으로 쓴다)
            if (j && a[j - 1]->tok.kw == LOW_KW_BE)
                for (proven_size_t z = 0; z + 1 < j; z++) if (veq(a[z]->tok.lex, "mut") || veq(a[z]->tok.lex, "mut_ref")) return true;
        }
        if (o4_mutating_word(w) || o4_is_proc(tab, nt, w)) caller = true;
    }
    return false;
}
static void o4_collect(const low_cst_t *nd, const low_cst_t ***sts, proven_size_t *ns, proven_size_t *cap) {
    if (!nd) return;
    if (nd->kind == LOW_CST_BLOCK)
        for (proven_size_t i = 0; i < nd->nkids; i++) { LOW_FIT(*sts, *cap, *ns + 1); (*sts)[(*ns)++] = nd->kids[i]; }
    for (proven_size_t i = 0; i < nd->nkids; i++) o4_collect(nd->kids[i], sts, ns, cap);
}
void ck_narrower_decls(low_check_result_t *out, const low_parse_result_t *pr, const low_opinfo_t *tab, proven_size_t nt) {
    for (proven_size_t fi = 0; fi < pr->nforms; fi++) {
        const low_cst_t *f = pr->forms[fi]; ck_cur_form = f;
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3 || !ck_atom(f->kids[0])) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        if (kw != LOW_KW_FN && kw != LOW_KW_PROC) continue;
        const low_cst_t *body = f->kids[f->nkids - 1];
        if (!body || body->kind != LOW_CST_BLOCK) continue;
        // ★ 제네릭 op 은 건너뛴다 — `--flat` 은 틀(`comptime` 입력)을, 나무 모드는 단형화된 사본(`이름#타입`)을 보므로 세는 수가
        //   갈린다(한 경고가 사본마다 난다). 둘 다 건너뛰어야 두 모드가 같은 답을 낸다.
        if (low_view_last(f->kids[1]->tok.lex, '#') != PROVEN_INDEX_NOT_FOUND) continue;
        {
            bool generic = false;
            for (proven_size_t i = 1; i + 1 < f->nkids; i++)
                if (ck_atom(f->kids[i]) && veq(f->kids[i]->tok.lex, "comptime")) { generic = true; break; }
            if (generic) continue;
        }
        __attribute__((cleanup(low_free_at))) const low_cst_t **sts = NULL; proven_size_t ns = 0, scap = 0;
        o4_collect(body, &sts, &ns, &scap);
        // O4
        for (proven_size_t s = 0; s < ns; s++) {
            const low_cst_t *d = sts[s];
            if (!d || d->kind != LOW_CST_FORM || d->nkids < 3 || !ck_atom(d->kids[0]) || d->kids[0]->tok.kw != LOW_KW_VAR ||
                !ck_atom(d->kids[1])) continue;
            proven_u8str_view_t x = d->kids[1]->tok.lex;
            // ★ 소유 값(`owned …`)과 모듈이 정한 타입(`pagecache.pin …` — 상태가 타입에 실린다)은 건너뛴다: 넘기는 것이 곧
            //   옮기는 것이라 «바뀐다» 와 같다(시험 옮김에서 그 자리 전부가 `let` 으로는 안 섰다).
            {
                const low_cst_t *da[64]; proven_size_t dn = 0; o4_atoms(d, da, &dn, 64);
                bool skip = false, before_be = true;
                for (proven_size_t q = 2; q < dn; q++) {
                    if (da[q]->tok.kw == LOW_KW_BE) before_be = false;
                    (void)before_be;
                    if (veq(da[q]->tok.lex, "owned")) skip = true;
                    // 모듈 이름이 붙은 낱말(타입이든 부름이든)이 있으면 건너뛴다 — 묶기 앞뒤로 한정이 `qual_mod` 로 옮겨 가므로 둘 다 본다
                    if (da[q]->qual_mod.size || low_view_last(da[q]->tok.lex, '.') != PROVEN_INDEX_NOT_FOUND ||
                        low_view_last(da[q]->tok.lex, '#') != PROVEN_INDEX_NOT_FOUND) skip = true;   // `#` = 단형화된 이름
                }
                if (skip) continue;
            }
            bool w = false;
            for (proven_size_t q = 0; q < ns && !w; q++) if (q != s && o4_stmt_writes(sts[q], x, tab, nt)) w = true;
            if (!w) {
                // 선언 문장 안에서도(`var x using a be …` 는 다른 이름) — x 자신이 뒤에 쓰기 자리로 서면 바뀐다
                if (o4_stmt_writes(d, x, tab, nt)) w = true;
            }
            // ★ 이름 붙은 결과(RFC-0132 P4a)가 끼운 `var` 는 저자가 적은 문장이 아니다 — 한 번도 안 써도(0 을 돌려준다) 알리지 않는다.
            if (!w && !d->kids[0]->synth)
                ck_warn_at(out, "W-VAR-NEVER-SET",
                     "this `var` is never changed — write `let` (a `let` cannot be reassigned, which is what this name already "
                     "does, and the interval analysis keeps its facts) — RFC-0113 O4", d->kids[1]);
        }
        // O3
        if (kw != LOW_KW_PROC || veq(f->kids[1]->tok.lex, "main")) continue;
        if (f->is_extern || f->is_export) continue;   // 내보낸 op 의 proc/fn 은 API 의 선택이다(표면 고정 모듈도 있다)
        bool found = false; unsigned de = decl_effect(f, &found);
        if (!found || de != EFF_NONE) continue;
        {   // `effects none .` 그대로인가 — 모르는 낱말(`effects crash`)도 0 으로 읽히므로 따로 본다
            bool only_none = false;
            for (proven_size_t i = 1; i + 1 < f->nkids; i++)
                if (ck_atom(f->kids[i]) && veq(f->kids[i]->tok.lex, "effects"))
                    only_none = ck_atom(f->kids[i + 1]) && veq(f->kids[i + 1]->tok.lex, "none");
            if (!only_none) continue;
        }
        bool mutin = false;
        for (proven_size_t i = 1; i + 1 < f->nkids; i++)
            if (ck_atom(f->kids[i]) && (veq(f->kids[i]->tok.lex, "mut") || veq(f->kids[i]->tok.lex, "mut_ref") ||
                                        veq(f->kids[i]->tok.lex, "cap"))) mutin = true;
        if (mutin) continue;
        bool calls = false;
        for (proven_size_t s = 0; s < ns && !calls; s++) {
            const low_cst_t *a[512]; proven_size_t n = 0; o4_atoms(sts[s], a, &n, 512);
            if (n >= 512) { calls = true; break; }
            for (proven_size_t i = 0; i < n; i++)
                if (o4_is_proc(tab, nt, a[i]->tok.lex) || veq(a[i]->tok.lex, "call_builtin") ||
                    veq(a[i]->tok.lex, "send") || veq(a[i]->tok.lex, "spawn") || veq(a[i]->tok.lex, "chsend") ||
                    veq(a[i]->tok.lex, "chrecv") || veq(a[i]->tok.lex, "await") || veq(a[i]->tok.lex, "yield") ||
                    veq(a[i]->tok.lex, "drain") || veq(a[i]->tok.lex, "channel")) { calls = true; break; }
        }
        if (!calls)
            ck_warn_at(out, "W-PROC-PURE",
                 "this `proc` declares `effects none`, takes no `mut` input and calls no `proc` — it can be a `fn` "
                 "(then callers know it is pure, and the C back end may treat it so) — RFC-0113 O3", f->kids[1]);
    }
}
void ck_result_discard_walk(low_check_result_t *out, const low_cst_t *body,
                                   const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd) return;
    if (nd->kind == LOW_CST_BLOCK) {
        for (proven_size_t i = 0; i < nd->nkids; i++) {
            const low_cst_t *s = nd->kids[i];
            if (!s || s->kind != LOW_CST_FORM || !s->nkids || !ck_atom(s->kids[0])) continue;
            low_kw_t kw = s->kids[0]->tok.kw;
            // ① 문장으로 부르고 답을 안 받는다
            if (kw == LOW_KW_NONE && ck_op_returns_result(tab, nt, s->kids[0]))
                warn(out, "W-RESULT-DISCARD",
                     "this op returns a `result` — it says failure is a VALUE — and the value is "
                     "dropped here, so a failure leaves no trace at all. Bind it and look at it "
                     "(`let r … …` then `is_error`), forward it (`try`), or say in the code why "
                     "the failure does not matter", s->kids[0]->tok.line ? s->kids[0]->tok.line : s->line);
            // ② `let r be … <result 를 내는 부름>` 인데 r 을 한 번도 안 읽는다.
            //   ★★★ 이 갈래는 한 번 뺐다가 되돌렸다 (RFC-0115 §8-25, 2026-09-17). 뺐던 까닭은
            //     «나는 이 실패를 일부러 넘긴다» 를 적는 철자가 없어서였다 — 물어도 없앨 방법이
            //     없는 경고는 길을 닫는다(결함 노트 #75). 소유자가 그 철자를 **`drop`** 으로 골랐고,
            //     `drop` 은 이미 «나는 이것을 여기서 끝낸다» 를 뜻하므로 새 낱말이 들지 않았다.
            //   ☞ 재는 법이 그래서 단순하다: `drop r .` 도 **이름을 한 번 부르는 것**이므로 아래
            //     세기에 잡힌다. 곧 담아 두고 `drop` 도 안 한 자리만 남는다.
            if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && s->nkids >= 3 && ck_atom(s->kids[1])) {
                const low_cst_t *rhs = s->kids[s->nkids - 1];
                while (rhs && rhs->kind == LOW_CST_GROUP && rhs->nkids == 1) rhs = rhs->kids[0];
                const low_cst_t *head = NULL;
                if (rhs && rhs->kind == LOW_CST_FORM && rhs->nkids && ck_atom(rhs->kids[0])) head = rhs->kids[0];
                else if (rhs && ck_atom(rhs)) head = rhs;
                if (head && head->tok.lex.size && ck_op_returns_result(tab, nt, head) &&
                    ck_name_count(body, s->kids[1]->tok.lex) <= 1)
                    warn(out, "W-RESULT-DISCARD",
                         "this binding holds a `result` that nothing ever reads — the failure it "
                         "carries is discarded as surely as if the call were a bare statement. Look "
                         "at it (`is_error`), forward it (`try`), or — if letting this one go is the "
                         "right thing, as it often is when closing a handle on an error path — say "
                         "so with `drop <name> .`",
                         s->kids[1]->tok.line ? s->kids[1]->tok.line : s->line);
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_result_discard_walk(out, body, nd->kids[i], tab, nt);
}
// ③ `errors <갈래>` 를 적어 놓고 몸통이 그 오류를 한 번도 내지 않는다.
//   ★ `try` 가 있으면 **부른 쪽의 오류를 그대로 넘긴다** — 그 갈래는 여기서 안 보이므로 세지 않는다.
// ★ 몸통이 **남의 result 를 그대로 넘기는가** — `return <result 를 내는 부름>`.
//   그 갈래는 부른 쪽이 내는 것이라 여기서는 안 보인다. 안 보이는 것을 «없다» 고 하면 오탐이다.
//   (`docs/manual/examples/ch19/complete.low` 의 `session` 이 이것을 잡아 주었다.)
static bool ck_forwards_result(const low_cst_t *nd, const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd) return false;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_RETURN) {
        const low_cst_t *v = nd->kids[1];
        while (v && v->kind == LOW_CST_GROUP && v->nkids == 1) v = v->kids[0];
        const low_cst_t *h = NULL;
        if (v && v->kind == LOW_CST_FORM && v->nkids && ck_atom(v->kids[0])) h = v->kids[0];
        else if (v && ck_atom(v)) h = v;
        if (h && h->tok.lex.size && ck_op_returns_result(tab, nt, h)) return true;
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        if (ck_forwards_result(nd->kids[i], tab, nt)) return true;
    return false;
}
void ck_errors_unraised(low_check_result_t *out, const low_cst_t *f, const low_cst_t *body,
                               const low_opinfo_t *tab, proven_size_t nt) {
    if (!body) return;
    if (ck_uses_head(body, "try")) return;
    if (ck_forwards_result(body, tab, nt)) return;
    for (proven_size_t j = 2; j + 1 < f->nkids; j++) {
        if (!ck_atom(f->kids[j]) || !veq(f->kids[j]->tok.lex, "errors")) continue;
        if (!ck_atom(f->kids[j + 1])) continue;
        proven_u8str_view_t v = f->kids[j + 1]->tok.lex;
        if (ck_name_count(body, v) > 0) continue;
        warn(out, "W-ERRORS-UNRAISED",
             "this `errors` clause names a failure the body never returns. The clause is read as a "
             "promise about what this op can do, and the callers write their handling from it — a "
             "branch that can never be taken is dead code the reader cannot tell from live code. "
             "Return it (`return error <variant>`), forward one (`try`), or remove the clause",
             f->kids[j]->tok.line ? f->kids[j]->tok.line : f->line);
    }
}
// ⑤ #58 — 붙은 op(`fn <타입>.<이름>`)의 **수신자는 첫 입력**이어야 한다.
void ck_method_receiver(low_check_result_t *out, const low_cst_t *f) {
    if (f->nkids < 2 || !ck_atom(f->kids[1])) return;
    proven_u8str_view_t nm = f->kids[1]->tok.lex;
    proven_size_t dot = nm.size;
    for (proven_size_t i = 0; i < nm.size; i++) if (nm.ptr[i] == (proven_byte_t)'.') { dot = i; break; }
    if (dot >= nm.size || dot == 0) return;                 // 붙은 op 이 아니다
    proven_u8str_view_t ty = { .ptr = nm.ptr, .size = dot };
    low_op_header_t h = low_op_header(f);
    if (!h.np) return;
    proven_size_t cw = h.p[0].core;
    if (cw < f->nkids && ck_atom(f->kids[cw]) && proven_u8str_view_eq(f->kids[cw]->tok.lex, ty))
        return;                                             // 첫 입력이 수신자다 — 옳다
    for (proven_size_t q = 1; q < h.np; q++) {              // 다른 자리에 있으면 그 자리를 말한다
        proven_size_t c2 = h.p[q].core;
        if (c2 < f->nkids && ck_atom(f->kids[c2]) && proven_u8str_view_eq(f->kids[c2]->tok.lex, ty)) {
            emit(out, "E-METHOD-RECV",
                 "an op attached to a type takes that type as its FIRST input — that is what `method "
                 "<value> <name> …` passes. Here the receiver is not first, so a `method` call hands "
                 "the value to the wrong parameter: it used to pass `--check` and stop at run time "
                 "with `E-VM-TYPE`. Move the receiver to the first `input` clause",
                 f->kids[1]->tok.line);
            return;
        }
    }
}
// ★★★★★ **쓰기 빌림은 하나다 — 액터 경계를 넘어서도** (정본 §8.4 · 결함 노트 #54, 2026-09-16).
//   같은 `mut slice` 를 두 할당기에 `init` 으로 건네면 둘이 **같은 자리를 나눠 줬다**(`pv[0]` 에 65 를
//   쓰고 `qv[0]` 에 66 을 쓰면 `pv` 를 읽어도 66). 배타 규칙이 `send` 경계에서 서지 않았다.
//   ★ 좁게 문다: **쓰기 가능한 자리**를 **서로 다른 두 액터**에게 건넨 자리만.

void ck_actor_lend_walk(low_check_result_t *out, const low_cst_t *nd,
                               const ck_bind_t *binds, proven_size_t nb,
                               ck_lent_t *seen, proven_size_t *ns, proven_size_t cap) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        nd->kids[0]->tok.kw == LOW_KW_SEND && ck_atom(nd->kids[1])) {
        proven_u8str_view_t act = nd->kids[1]->tok.lex;
        for (proven_size_t q = 3; q < nd->nkids; q++) {
            const low_cst_t *arg = nd->kids[q];
            if (!ck_atom(arg) || arg->tok.kind != LOW_TOK_IDENT || arg->tok.kw != LOW_KW_NONE) continue;
            bool mutable_place = false;
            for (proven_size_t z = 0; z < nb; z++)
                if (proven_u8str_view_eq(binds[z].name, arg->tok.lex) && binds[z].is_mut_place)
                    mutable_place = true;
            if (!mutable_place) continue;
            bool found = false;
            for (proven_size_t z = 0; z < *ns; z++)
                if (proven_u8str_view_eq(seen[z].name, arg->tok.lex)) {
                    found = true;
                    if (!proven_u8str_view_eq(seen[z].actor, act))
                        emit(out, "E-EXCL",
                             "the same WRITABLE place was handed to a SECOND actor. A write borrow is "
                             "exclusive (§8.4): two actors holding the same bytes both hand them out, so "
                             "two containers silently overlap and a write through one is read through the "
                             "other (measured: 65 written, 66 read back). Give each actor its own bytes — "
                             "`subslice` the buffer into pieces that do not overlap",
                             arg->tok.line);
                    break;
                }
            if (!found && *ns < cap) {
                seen[*ns].name = arg->tok.lex; seen[*ns].actor = act;
                seen[*ns].line = arg->tok.line; (*ns)++;
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_actor_lend_walk(out, nd->kids[i], binds, nb, seen, ns, cap);
}
// ★★★★ **리터럴은 고칠 수 없다 — 묶는 자리에서도** (정본 §6.1.4(12) · 결함 노트 #84, 2026-09-16).
//   `let buf be mut slice u8 "abc" .` 뒤의 `set (index buf 0) 65` 가 통과했다. 리터럴은 프로그램에
//   박힌 바이트이고 고칠 자리가 아니다 — VM 은 고치고 네이티브는 안 고쳤다(두 답).
void ck_mut_literal_bind_walk(low_check_result_t *out, const low_cst_t *nd) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR)) {
        bool has_mut = false, via_alloc = false; proven_size_t be = nd->nkids;
        for (proven_size_t z = 2; z < nd->nkids; z++) {
            if (!ck_atom(nd->kids[z])) continue;
            if (nd->kids[z]->tok.kw == LOW_KW_BE) { be = z; break; }
            if (veq(nd->kids[z]->tok.lex, "mut") || veq(nd->kids[z]->tok.lex, "mut_ref")) has_mut = true;
            if (veq(nd->kids[z]->tok.lex, "using")) via_alloc = true;   // 할당기가 준 바이트 — 박힌 리터럴이 아니다(RFC-0132 §13.7)
        }
        if (has_mut && !via_alloc && be + 1 < nd->nkids) {
            const low_cst_t *init = nd->kids[be + 1];
            // ★★★★★ **리터럴은 한 겹 뒤에 숨을 수 있다** (2026-09-18, X-0032).
            //   이 검사는 `be` 바로 뒤의 **원자**만 보고 있었다. 그래서
            //   `var d be mut slice u8 view_array u8 "  " .` 가 **그대로 통과했고**,
            //   VM 은 그 리터럴을 고쳐 주고 네이티브는 **트랩했다** — 차등 훑기가 그것을
            //   잡았다. 검사기가 볼 수 있었던 것을 오라클이 대신 잡은 자리다.
            //   ⇒ 재해석하는 한 겹(`view_array`·`subslice`)을 지나서도 본다.
            while (init && init->kind == LOW_CST_GROUP && init->nkids == 1) init = init->kids[0];
            if (init && init->kind == LOW_CST_FORM && init->nkids >= 2 && ck_atom(init->kids[0]) &&
                veq(init->kids[0]->tok.lex, "view_array")) {
                // ☞ `subslice <리터럴> 0 0` 은 넣지 않는다 — 길이 0 인 자리표이고 쓸 수가 없다.
                //   («쓸 수 있는 것처럼 보이는가» 가 아니라 «쓸 수 있는가» 로 가른다.)
                const low_cst_t *inner = init->kids[init->nkids - 1];
                while (inner && inner->kind == LOW_CST_GROUP && inner->nkids == 1) inner = inner->kids[0];
                for (proven_size_t q = 1; q < init->nkids; q++)
                    if (ck_atom(init->kids[q]) &&
                        (init->kids[q]->tok.kind == LOW_TOK_STRING ||
                         init->kids[q]->tok.kind == LOW_TOK_TEXTLIT)) { init = init->kids[q]; break; }
            }
            // ★ RFC-0150 §8-28 (2026-10-17) — `subslice <리터럴> a b` 도 박힌 바이트다. 길이가 있으면 쓸 수 있어 보이고, 실제로
            //   `let v mut slice u8 subslice "ab" 0 2 . .` 뒤 `set idx v. 0 . 57 .` 이 VM 57 · 네이티브 97 로 갈렸다(위와 같은 병).
            //   길이 0 의 자리표(`subslice "ab" 0 0` — 끝과 시작이 같은 수 리터럴)만 그대로 둔다.
            if (init && init->kind == LOW_CST_FORM && init->nkids == 4 && ck_atom(init->kids[0]) &&
                veq(init->kids[0]->tok.lex, "subslice") && ck_atom(init->kids[1]) &&
                (init->kids[1]->tok.kind == LOW_TOK_STRING || init->kids[1]->tok.kind == LOW_TOK_TEXTLIT)) {
                bool empty = ck_atom(init->kids[2]) && ck_atom(init->kids[3]) &&
                             init->kids[2]->tok.kind == LOW_TOK_NUMBER && init->kids[3]->tok.kind == LOW_TOK_NUMBER &&
                             proven_u8str_view_eq(init->kids[2]->tok.lex, init->kids[3]->tok.lex);
                if (!empty) init = init->kids[1];
            }
            // ★ RFC-0132 T2b-1 — 상수 원소 나열 리터럴도 박힌 바이트다(§13.2 ⓑ). 쓸 수 있는 자리는 T2b-2 의 `var` 배열이다.
            if (nd->kids[0]->tok.kw == LOW_KW_LET &&                         // ★ T2b-2: `var` 는 쓸 수 있는 틀 안 자리(ⓐ)다
                init && init->kind == LOW_CST_FORM && init->nkids >= 2 && ck_atom(init->kids[0]) &&
                init->kids[0]->tok.kw == LOW_KW_LIT && ck_atom(init->kids[1]) &&
                (veq(init->kids[1]->tok.lex, "array") || veq(init->kids[1]->tok.lex, "slice")))
                emit(out, "E-TYPE-ARGMUT",
                     "a list LITERAL was bound with `let` to a type marked `mut`. A `let` list is a VIEW (read-only — "
                     "constant lists are bytes baked into the program, RFC-0132 §13.2 ⓑ). To write the cells, declare it "
                     "with `var`: `var buf lit array 16 u8 _ . .`", nd->kids[0]->tok.line);
            if (ck_atom(init) && (init->tok.kind == LOW_TOK_STRING || init->tok.kind == LOW_TOK_TEXTLIT))
                emit(out, "E-TYPE-ARGMUT",
                     "a string LITERAL was bound to a name declared `mut`. A literal is bytes baked "
                     "into the program, not a place that can be written: the VM used to change them "
                     "while the native build did not, so the same program gave two answers, and a "
                     "library op writing there killed the native build. Take bytes you will change "
                     "from `alloc_bytes` or from the caller's buffer, and copy the literal into them",
                     init->tok.line);
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_mut_literal_bind_walk(out, nd->kids[i]);
}
// ★★★★★ **`let` 의 불변은 참조로 뚫리지 않는다** (정본 §6.5.1(1) · §8.8 · 결함 노트 #46).
void ck_mutref_of_ro_walk(low_check_result_t *out, const low_cst_t *nd,
                                 const ck_bind_t *binds, proven_size_t nb) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && ck_atom(nd->kids[0]) &&
        veq(nd->kids[0]->tok.lex, "mut_ref") && ck_atom(nd->kids[1]) &&
        nd->kids[1]->tok.kind == LOW_TOK_IDENT && nd->kids[1]->tok.kw == LOW_KW_NONE &&
        ck_name_is_ro(binds, nb, nd->kids[1]->tok.lex))
        emit(out, "E-TYPE-ARGMUT",
             "a WRITE borrow (`mut_ref`) was taken of a name that cannot be written: a `let` binding "
             "(or a shared input). `let` says the value does not change (§6.5.1) — if a borrow could "
             "change it, the reader who checked that name once would be wrong, and the borrow makes "
             "the change invisible at the call site. Bind it with `var`, or take a read borrow (`ref`)",
             nd->kids[1]->tok.line);
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_mutref_of_ro_walk(out, nd->kids[i], binds, nb);
}
void ck_launder_walk(low_check_result_t *out, const low_cst_t *nd,
                            const low_opinfo_t *tab, proven_size_t nt,
                            const ck_bind_t *binds, proven_size_t nb,
                            const low_parse_result_t *pr) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t callee = nd->kids[0]->tok.lex;
        // ★★★★ **한정된 호출은 그 모듈의 항목만 본다** (알려진 결함 qualifier-erased-flat-lookup).
        //   전엔 이름만 맞춰 **첫 일치**를 썼다 ⇒ 같은 이름을 가진 두 모듈이 한 단위에 있으면
        //   **파일 순서에 따라** 남의 시그니처로 판정했다: `mypoly.block` 이 `mycha.block` 의
        //   `mut` 파라미터로 검사돼 **초록이어야 할 프로그램이 빨간불**이 됐다(실측 2026-08-14).
        //   같은 프로그램이 두 답을 내는 것은 순서가 뜻을 바꾼 것이고, 그것은 결함이다.
        proven_u8str_view_t qmod = nd->kids[0]->qual_mod;
        for (proven_size_t i = 0; i < nt; i++) {
            if (!proven_u8str_view_eq(tab[i].name, callee)) continue;
            if (qmod.size && tab[i].mod.size && !proven_u8str_view_eq(tab[i].mod, qmod)) continue;
            if (!tab[i].form) break;
            low_op_header_t hc = low_op_header(tab[i].form);
            for (proven_size_t q = 0; q < hc.np; q++) {
                proven_size_t ai = 1 + q;
                if (ai >= nd->nkids) break;
                const low_cst_t *arg = nd->kids[ai];
                if (!ck_param_mutq(tab[i].form, &hc, q)) continue;    // mut/owned/mut_ref 자리만
                if (ck_arg_is_ro(arg, binds, nb, pr))
                    emit(out, "E-TYPE-ARGMUT",
                         "this argument is passed to a `mut`/`owned`/`mut_ref` parameter, but it is "
                         "NOT a mutable place — it is READ-ONLY (a shared parameter, a `let` without "
                         "`mut`, a `ref X` shared reference, or a subslice/index of one). The callee "
                         "could write through it, mutating storage the caller only holds read-only — "
                         "laundering the shared-slice / fn-purity guarantee that the DIRECT "
                         "`set (idx s …)` already forbids. Pass a mutable place — a `var` local, a "
                         "`mut`/`owned`/`mut_ref` binding, or `mut_ref X` — or declare this parameter `mut`",
                         arg->tok.line);
            }
            break;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_launder_walk(out, nd->kids[i], tab, nt, binds, nb, pr);
}

// ★★★ RFC-0150 §8-25 (소유자 2026-10-17 «다 추천대로») — `fn` 이 받은 `mut` 조각을 **`proc` 의 `mut` 자리에 넘기면** 그것도 쓰기다.
//   `fn f input out mut slice u8 .` 가 `set idx out. 0 . 7 .` 하면 E-EFFECT-PURITY 인데, 같은 쓰기를 `proc p` 에 맡기면 통과해서
//   부른 쪽의 조각이 바뀌었다(관측적 순수성 — RFC-0057). 옛 전위 `map` 에는 그 자리만 보는 검사가 있었고 라이브러리
//   `collection.map` 으로 옮기며 드러났다. 받는 쪽이 `fn` 이면 세지 않는다 — 그 `fn` 이 쓰면 그 `fn` 에서 거절된다.
//   인자는 `subslice` · `view_array` · `idx` · 괄호를 거쳐 뿌리 이름까지 따라간다.
const low_cst_t *ck_fn_mut_to_proc(const low_cst_t *nd, proven_u8str_view_t name,
                                          const low_opinfo_t *tab, proven_size_t nt) {
    if (!nd || nd->kind == LOW_CST_ATOM) return NULL;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 2 && nd->kids[0]->kind == LOW_CST_ATOM && nd->kids[0]->tok.kw == LOW_KW_NONE) {
        proven_u8str_view_t callee = nd->kids[0]->tok.lex, qmod = nd->kids[0]->qual_mod;
        for (proven_size_t i = 0; i < nt; i++) {
            if (!proven_u8str_view_eq(tab[i].name, callee)) continue;
            if (qmod.size && tab[i].mod.size && !proven_u8str_view_eq(tab[i].mod, qmod)) continue;
            if (!tab[i].form || tab[i].is_calc) break;
            low_op_header_t hc = low_op_header(tab[i].form);
            for (proven_size_t q = 0; q < hc.np && 1 + q < nd->nkids; q++) {
                if (!ck_param_mutq(tab[i].form, &hc, q)) continue;
                const low_cst_t *a = nd->kids[1 + q];
                for (int hops = 0; a && hops < 64; hops++) {
                    while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
                    if (!a || a->kind != LOW_CST_FORM || a->nkids < 2 || !ck_atom(a->kids[0])) break;
                    if (veq(a->kids[0]->tok.lex, "subslice") || veq(a->kids[0]->tok.lex, "idx")) a = a->kids[1];
                    else if (veq(a->kids[0]->tok.lex, "view_array") && a->nkids >= 3) a = a->kids[2];
                    else break;
                }
                if (a && ck_atom(a) && proven_u8str_view_eq(a->tok.lex, name)) return nd;
            }
            break;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) {
        const low_cst_t *hit = ck_fn_mut_to_proc(nd->kids[i], name, tab, nt);
        if (hit) return hit;
    }
    return NULL;
}

// RFC-0150 §8-25 — `let w mut slice u8 out. .` 처럼 `mut` 매개변수의 자리를 다시 묶은 지역 이름을 모은다(값의 뿌리가 그 이름이면).
//   그 이름으로 쓰거나 `proc` 에 넘겨도 부른 쪽의 저장소다. 고치기 전에는 별칭으로 쓰면 아무도 안 봤다.
static const low_cst_t *ck_view_root_atom(const low_cst_t *a) {
    for (int hops = 0; a && hops < 64; hops++) {
        while (a && a->kind == LOW_CST_GROUP && a->nkids == 1) a = a->kids[0];
        if (!a || a->kind != LOW_CST_FORM || a->nkids < 2 || !ck_atom(a->kids[0])) break;
        if (veq(a->kids[0]->tok.lex, "subslice")) a = a->kids[1];
        else if ((veq(a->kids[0]->tok.lex, "view_array") || veq(a->kids[0]->tok.lex, "view") || veq(a->kids[0]->tok.lex, "try_view")) &&
                 a->nkids >= 3) a = a->kids[2];
        else break;
    }
    return (a && ck_atom(a)) ? a : NULL;
}
void ck_mut_aliases(const low_cst_t *nd, proven_u8str_view_t *nm, proven_size_t *n, proven_size_t cap) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids >= 4 && ck_atom(nd->kids[0]) &&
        (nd->kids[0]->tok.kw == LOW_KW_LET || nd->kids[0]->tok.kw == LOW_KW_VAR) && ck_atom(nd->kids[1])) {
        bool is_mut = false;
        for (proven_size_t q = 2; q + 1 < nd->nkids; q++) if (ck_atom(nd->kids[q]) && veq(nd->kids[q]->tok.lex, "mut")) is_mut = true;
        const low_cst_t *r = is_mut ? ck_view_root_atom(nd->kids[nd->nkids - 1]) : NULL;
        if (r) {
            bool in = false, dup = false;
            for (proven_size_t q = 0; q < *n; q++) {
                if (proven_u8str_view_eq(nm[q], r->tok.lex)) in = true;
                if (proven_u8str_view_eq(nm[q], nd->kids[1]->tok.lex)) dup = true;
            }
            if (in && !dup && *n < cap) nm[(*n)++] = nd->kids[1]->tok.lex;
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_mut_aliases(nd->kids[i], nm, n, cap);
}

// ★★★★ RFC-0150 §8-32 (소유자 2026-10-21 «추천대로» — ㄱ · G1 `cast T h` · G2 `mut view T`) — **뷰는 창이고, 창은 타입에 적힌다.**
//   전에는 같은 `view pt b.` 가 첫 이름을 `pt` 로 적으면 «다시 묶을 때 베끼는 값», `view pt` 로 적으면 «같은 바이트를 보는 창» 이었다.
//   그래서 읽는 사람도 검사기도 이름 하나를 보고 창인지 몰랐고, 읽기 전용 바이트를 고치는 길이 이름 · 부름을 따라 하나씩 새었다(§8-28 ·
//   §8-30 · §8-32). 이제 규칙은 넷이다 — 정본 §6.2.13 (6)~(7):
//     ① 창은 `view T`(읽기) 또는 `mut view T`(쓰기)로 묶는다. 구조체 이름 `T` · `option T` 의 자리에 창을 두면 `E-VIEW-COPY` —
//        값으로 베끼려면 `cast T h. .` 로 적는다.
//     ② 쓰기 창은 쓸 수 있는 바이트에서만 나온다(읽기 전용 바이트 · 읽기 창 · 읽기 창을 내는 op 의 결과 → `E-TYPE-MUT`).
//     ③ 읽기 창으로는 칸에 쓰지 못하고(`E-TYPE-MUT`), `mut` 자리에 넘기지 못한다(`E-TYPE-ARGMUT`).
//     ④ 돌려주기도 같다: 출력이 구조체 이름이면 창을 돌려주지 못하고(`E-VIEW-COPY`), 출력이 `mut view T` 이면 읽기 창을 돌려주지
//        못한다(`E-TYPE-RETMUT`).
typedef struct { proven_u8str_view_t name; proven_u8 vk; bool opt; } ck_win_t;   // vk: 0 창 아님 · 1 읽기 창 · 2 쓰기 창
typedef struct { ck_win_t w[256]; proven_size_t n; const ck_bind_t *binds; proven_size_t nb; const low_parse_result_t *pr;
                 const low_opinfo_t *tab; proven_size_t nt; } ck_wctx_t;
// 낱말 [s, e) 의 타입이 창인가 — `view T` → 1 · `mut view T` → 2 (앞에 `option` 이 오면 opt). 구조체 이름이 알맹이면 *core 에 둔다
static proven_u8 ck_words_vk(const low_cst_t *f, proven_size_t s, proven_size_t e, bool *opt, proven_u8str_view_t *core) {
    bool mut = false; *opt = false; if (core) *core = (proven_u8str_view_t){ 0 };
    for (proven_size_t z = s; z < e && z < f->nkids; z++) {
        if (!ck_atom(f->kids[z]) || f->kids[z]->tok.kw == LOW_KW_BE) break;
        proven_u8str_view_t w = f->kids[z]->tok.lex;
        if (veq(w, "mut")) { mut = true; continue; }
        if (veq(w, "option")) { *opt = true; continue; }
        if (veq(w, "owned") || veq(w, "ref") || veq(w, "mut_ref")) continue;
        if (veq(w, "view")) return mut ? 2 : 1;
        if (core) *core = w;
        return 0;
    }
    return 0;
}
static proven_u8 ck_win_find(const ck_wctx_t *x, proven_u8str_view_t nm, bool *opt) {
    for (proven_size_t q = x->n; q-- > 0; ) if (proven_u8str_view_eq(x->w[q].name, nm)) { if (opt) *opt = x->w[q].opt; return x->w[q].vk; }
    if (opt) *opt = false;
    return 0;
}
// 식 e 가 창이면 1(읽기) · 2(쓰기) — 0 은 창이 아니다. `view` / `try_view` 는 그 바이트가 쓸 수 있으면 쓰기 창이다.
static proven_u8 ck_win_of(const ck_wctx_t *x, const low_cst_t *e, bool *opt) {
    bool o_ = false; if (!opt) opt = &o_; *opt = false;
    while (e && e->kind == LOW_CST_GROUP && e->nkids == 1) e = e->kids[0];
    if (!e) return 0;
    if (ck_atom(e)) return e->tok.kind == LOW_TOK_IDENT ? ck_win_find(x, e->tok.lex, opt) : 0;
    if ((e->kind == LOW_CST_FORM || e->kind == LOW_CST_GROUP) && e->nkids >= 2 && ck_atom(e->kids[0])) {
        proven_u8str_view_t h = e->kids[0]->tok.lex;
        if ((veq(h, "view") || veq(h, "try_view")) && e->nkids >= 3) {
            *opt = veq(h, "try_view");
            return ck_arg_is_ro(e->kids[2], x->binds, x->nb, x->pr) ? 1 : 2;
        }
        if (veq(h, "some_value") && e->nkids == 2) { bool o2; proven_u8 v = ck_win_of(x, e->kids[1], &o2); return o2 ? v : 0; }
        if (e->kids[0]->tok.kw == LOW_KW_NONE)
            for (proven_size_t i = 0; i < x->nt; i++) {
                if (!proven_u8str_view_eq(x->tab[i].name, h)) continue;
                if (e->kids[0]->qual_mod.size && x->tab[i].mod.size && !proven_u8str_view_eq(x->tab[i].mod, e->kids[0]->qual_mod)) continue;
                if (!x->tab[i].form) break;
                low_op_header_t hc = low_op_header(x->tab[i].form);
                return hc.out_e > hc.out_s ? ck_words_vk(x->tab[i].form, hc.out_s, hc.out_e, opt, NULL) : 0;
            }
    }
    return 0;
}
// `--flat` 에서는 값이 나무로 묶이지 않고 낱말이 늘어선다(`be` 뒤 [머리 인자…]). 그 줄을 한 식처럼 읽는다.
static proven_u8 ck_win_of_run(const ck_wctx_t *x, low_cst_t *const *k, proven_size_t n, bool *opt) {
    bool o_ = false; if (!opt) opt = &o_; *opt = false;
    if (n == 0) return 0;
    if (n == 1) return ck_win_of(x, k[0], opt);
    if (!ck_atom(k[0])) return 0;
    proven_u8str_view_t h = k[0]->tok.lex;
    if ((veq(h, "view") || veq(h, "try_view")) && n >= 3) { *opt = veq(h, "try_view"); return ck_arg_is_ro(k[2], x->binds, x->nb, x->pr) ? 1 : 2; }
    if (veq(h, "some_value")) { bool o2; proven_u8 v = ck_win_of(x, k[1], &o2); return o2 ? v : 0; }
    if (k[0]->tok.kw == LOW_KW_NONE)
        for (proven_size_t i = 0; i < x->nt; i++) {
            if (!proven_u8str_view_eq(x->tab[i].name, h)) continue;
            if (k[0]->qual_mod.size && x->tab[i].mod.size && !proven_u8str_view_eq(x->tab[i].mod, k[0]->qual_mod)) continue;
            if (!x->tab[i].form) break;
            low_op_header_t hc = low_op_header(x->tab[i].form);
            return hc.out_e > hc.out_s ? ck_words_vk(x->tab[i].form, hc.out_s, hc.out_e, opt, NULL) : 0;
        }
    return 0;
}
static void ck_window_walk(low_check_result_t *out, ck_wctx_t *x, const low_cst_t *nd, const low_op_header_t *oh, const low_cst_t *opf) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_window_walk(out, x, nd->kids[i], oh, opf);   // 안쪽(값 · 블록)부터 — 묶기는 그 뒤에 이름을 연다
    if (nd->kind != LOW_CST_FORM || !nd->nkids || !ck_atom(nd->kids[0])) return;
    low_kw_t kw = nd->kids[0]->tok.kw;
    proven_u32 ln = nd->kids[0]->tok.line;
    if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && nd->nkids >= 4 && ck_atom(nd->kids[1])) {
        bool dopt; proven_u8str_view_t core;
        proven_u8 dvk = ck_words_vk(nd, 2, nd->nkids - 1, &dopt, &core);
        proven_size_t be_ = nd->nkids;
        for (proven_size_t z = 2; z < nd->nkids; z++) if (ck_atom(nd->kids[z]) && nd->kids[z]->tok.kw == LOW_KW_BE) { be_ = z; break; }
        bool vopt; proven_u8 vvk = be_ + 1 < nd->nkids ? ck_win_of_run(x, nd->kids + be_ + 1, nd->nkids - be_ - 1, &vopt)
                                                      : ck_win_of(x, nd->kids[nd->nkids - 1], &vopt);
        if (!dvk && vvk && core.size && ck_struct_exists(core))
            emit(out, "E-VIEW-COPY", "a view is a WINDOW on bytes, not a struct value — bind it as `view <type>` (or `mut view <type>` to "
                 "write the bytes), and write `cast <type> <window> .` where you mean a copy that lives apart from the bytes "
                 "(canon 6.2.13 (6))", ln);
        else if (dvk == 2 && vvk == 1)
            emit(out, "E-TYPE-MUT", "a write window (`mut view`) comes only from bytes that may be written — these are read-only "
                 "(a shared input, a `let` slice, a literal, a read window or an op that gives one). Bind `view <type>` to read, or "
                 "take the bytes as `mut` (canon 6.2.13 (7))", ln);
        if (x->n < 256) x->w[x->n++] = (ck_win_t){ .name = nd->kids[1]->tok.lex, .vk = dvk, .opt = dopt };
    }
    if (kw == LOW_KW_SET && nd->nkids >= 3 && ck_atom(nd->kids[1]) && !veq(nd->kids[1]->tok.lex, "field") &&
        !veq(nd->kids[1]->tok.lex, "idx") && ck_win_find(x, nd->kids[1]->tok.lex, NULL) &&
        !ck_win_of_run(x, nd->kids + 2, nd->nkids - 2, NULL))   // 창 이름에 구조체 값을 통째로 넣지 못한다 — 창은 바이트를 보고, 값은 바이트와 따로 산다
        emit(out, "E-VIEW-COPY", "this name is a WINDOW on bytes, and the value is not a window — a window cannot take a struct value "
             "whole. Write the fields through it (`set field h. f . v .`), or bind the value to its own name (canon 6.2.13 (6))", ln);
    if (kw == LOW_KW_SET && nd->nkids >= 3) {   // `set field h. f . v .` · `set idx field h. f . i . v .` — 읽기 창으로는 못 쓴다
        const low_cst_t *pl = nd->kids[1];
        while (pl && pl->kind == LOW_CST_GROUP && pl->nkids == 1) pl = pl->kids[0];
        while (pl && pl->kind == LOW_CST_FORM && pl->nkids >= 2 && ck_atom(pl->kids[0]) && veq(pl->kids[0]->tok.lex, "idx")) {
            pl = pl->kids[1]; while (pl && pl->kind == LOW_CST_GROUP && pl->nkids == 1) pl = pl->kids[0];
        }
        bool flat_field = ck_atom(nd->kids[1]) && veq(nd->kids[1]->tok.lex, "field") && nd->nkids >= 4;   // `--flat`: [set field h f v]
        if ((pl && pl->kind == LOW_CST_FORM && pl->nkids >= 3 && ck_atom(pl->kids[0]) && veq(pl->kids[0]->tok.lex, "field") &&
             ck_win_of(x, pl->kids[1], NULL) == 1) || (flat_field && ck_win_of(x, nd->kids[2], NULL) == 1))
            emit(out, "E-TYPE-MUT", "writing a field through a READ window (`view <type>`) — the bytes underneath would change "
                 "behind a name that says it only looks. Bind `mut view <type>` from bytes that may be written (canon 6.2.13 (7))", ln);
    }
    if (kw == LOW_KW_NONE && veq(nd->kids[0]->tok.lex, "write_volatile") && nd->nkids >= 2 && ck_win_of(x, nd->kids[1], NULL) == 1)
        emit(out, "E-TYPE-MUT", "`write_volatile` through a READ window — bind the register block as `mut view <type>` (canon 6.2.13 (7))", ln);
    if (kw == LOW_KW_RETURN && nd->nkids >= 2 && oh->out_e > oh->out_s) {
        bool oopt; proven_u8str_view_t ocore;
        proven_u8 ovk = ck_words_vk(opf, oh->out_s, oh->out_e, &oopt, &ocore);
        proven_u8 rvk = ck_win_of_run(x, nd->kids + 1, nd->nkids - 1, NULL);
        if (!ovk && rvk && ocore.size && ck_struct_exists(ocore))
            emit(out, "E-VIEW-COPY", "this returns a WINDOW on bytes where the output says a struct value — declare `output view <type>` "
                 "(the caller then sees the same bytes), or return `cast <type> <window> .` for a copy (canon 6.2.13 (6))", ln);
        else if (ovk == 2 && rvk == 1)
            emit(out, "E-TYPE-RETMUT", "the output is a write window (`mut view`), but this window looks at bytes the op may only read "
                 "— the caller would write them through it. Declare `output view <type>` (canon 6.2.13 (7))", ln);
    }
    // 부름: `mut` 자리에 읽기 창을 넘기지 못한다
    if (kw == LOW_KW_NONE && nd->nkids >= 2)
        for (proven_size_t i = 0; i < x->nt; i++) {
            if (!proven_u8str_view_eq(x->tab[i].name, nd->kids[0]->tok.lex)) continue;
            if (nd->kids[0]->qual_mod.size && x->tab[i].mod.size && !proven_u8str_view_eq(x->tab[i].mod, nd->kids[0]->qual_mod)) continue;
            if (!x->tab[i].form) break;
            low_op_header_t hc = low_op_header(x->tab[i].form);
            for (proven_size_t q = 0; q < hc.np && 1 + q < nd->nkids; q++)
                if (ck_param_mutq(x->tab[i].form, &hc, q) && ck_win_of(x, nd->kids[1 + q], NULL) == 1)
                    emit(out, "E-TYPE-ARGMUT", "a READ window (`view <type>`) is handed to a `mut` input — the callee would write the bytes "
                         "it only lets you look at. Pass a write window (`mut view <type>`) over bytes that may be written (canon 6.2.13 (7))",
                         nd->kids[1 + q]->tok.line ? nd->kids[1 + q]->tok.line : ln);
            break;
        }
}
void ck_window_check(low_check_result_t *out, const low_cst_t *f, const ck_bind_t *binds, proven_size_t nb,
                            const low_parse_result_t *pr, const low_opinfo_t *tab, proven_size_t nt) {
    static ck_wctx_t x;
    memset(&x, 0, sizeof x);
    x.binds = binds; x.nb = nb; x.pr = pr; x.tab = tab; x.nt = nt;
    low_op_header_t h = low_op_header(f);
    for (proven_size_t q = 0; q < h.np && x.n < 256; q++) {
        bool o; proven_u8 vk = ck_words_vk(f, h.p[q].ts, h.p[q].te, &o, NULL);
        x.w[x.n++] = (ck_win_t){ .name = h.p[q].name, .vk = vk, .opt = o };
    }
    if (h.body) ck_window_walk(out, &x, h.body, &h, f);
}

// ★★★ RFC-0057 후속 — **반환값을 통한 세탁을 막는다** (2026-07-23, A2).
//
//   인자 세탁(위)의 쌍둥이 구멍: op 이 **공유(읽기 전용) 입력**을 `mut slice`/`mut_ref` 로 선언한
//   **출력으로 반환**하면, 호출자가 그 반환값을 통해 자기 읽기 전용 버퍼를 쓴다 — 검사가 못 봤다:
//
//       proc leak   input s slice u8 . output mut slice u8 . effects none . do return s . end
//       fn attack input s slice u8 . output u8 .          effects none . do
//         let m be mut slice u8 leak s . set (index m 0) 99 . return index s 0 . end
//                                        ↑ m 은 s 의 별칭 — fn 이 공유 입력을 변조(실측 99)
//
//   `attack` 의 지역 쓰기는 **관측적 순수**(로컬 var 라 봄)로 통과하고, `leak s` 의 인자 s 는
//   leak 의 파라미터가 mut 이 아니라(공유) 인자-세탁 검사도 안 걸린다. 세탁은 **leak 의 반환**에서 난다.
//
//   ⇒ **규칙(정의 지점):** op 의 **출력 타입이 가변 장소**(`mut slice`/`mut_ref`)이면, 그 op 의
//     `return <식>` 이 **확정 읽기 전용 장소**(공유 파라미터·`let` 무-mut·`ref X`·그 subslice/index/
//     field)를 돌려줘선 안 된다. 인자 세탁과 **같은 술어 `ck_arg_is_ro`** 를 반환 자리에 쓴다.
//     신선한 할당·`mut` 파라미터·`mut` 지역을 돌려주는 정당한 mut-출력은 통과한다(ro 아님).
//   ★ E-TYPE-ARGMUT 과 같은 이유로 **나무 의존**(subslice/index 탐지) ⇒ 고유 코드 E-TYPE-RETMUT,
//     nest 게이트의 flat↔tree 대조에서 함께 걸러낸다(맨 이름 `return s` 는 어차피 양쪽 동일).
bool ck_output_is_mut_place(const low_cst_t *f, const low_op_header_t *h) {
    for (proven_size_t z = h->out_s; z < h->out_e && z < f->nkids; z++)
        if (f->kids[z]->kind == LOW_CST_ATOM &&
            (veq(f->kids[z]->tok.lex, "mut") || veq(f->kids[z]->tok.lex, "mut_ref")))
            return true;
    return false;
}

void ck_retlaunder_walk(low_check_result_t *out, const low_cst_t *nd,
                               const ck_bind_t *binds, proven_size_t nb,
                               const low_parse_result_t *pr) {
    if (!nd) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids == 2 && nd->kids[0]->kind == LOW_CST_ATOM &&
        nd->kids[0]->tok.kw == LOW_KW_RETURN && ck_arg_is_ro(nd->kids[1], binds, nb, pr))
        emit(out, "E-TYPE-RETMUT",
             "this op declares a MUTABLE output (`mut slice`/`mut_ref`) but RETURNS a read-only "
             "place — a shared parameter, a `let` without `mut`, a `ref X`, or a subslice/index/field "
             "of one. The caller would receive a mutable alias of storage that is only held read-only, "
             "and could write through it — laundering the shared / fn-purity guarantee (measured: "
             "a pure fn mutated its shared input via such a return). Return a mutable place — a "
             "fresh allocation, a `mut`/`owned` parameter, or a `var`/`mut` local — or drop `mut` from "
             "the output type",
             nd->kids[0]->tok.line);
    for (proven_size_t i = 0; i < nd->nkids; i++) ck_retlaunder_walk(out, nd->kids[i], binds, nb, pr);
}

enum { CK_RG_ENV_MAX = 128 };
#define CK_ORIG_LOCAL (1ull << 63)
typedef struct {
    proven_u8str_view_t names[CK_RG_ENV_MAX];
    unsigned long long  masks[CK_RG_ENV_MAX];
    proven_size_t       n;
} ck_regeff_env_t;

static unsigned long long ck_regeff_lookup(const ck_regeff_env_t *e, proven_u8str_view_t nm) {
    for (proven_size_t i = e->n; i > 0; i--)
        if (proven_u8str_view_eq(e->names[i - 1], nm)) return e->masks[i - 1];
    return 0;
}
static void ck_regeff_bind(ck_regeff_env_t *e, proven_u8str_view_t nm, unsigned long long m, bool merge) {
    for (proven_size_t i = e->n; i > 0; i--)
        if (proven_u8str_view_eq(e->names[i - 1], nm)) {
            e->masks[i - 1] = merge ? (e->masks[i - 1] | m) : m;
            return;
        }
    if (e->n < CK_RG_ENV_MAX) { e->names[e->n] = nm; e->masks[e->n] = m; e->n++; }
}
static const low_cst_t *ck_unwrap_g1(const low_cst_t *nd) {
    while (nd && nd->kind == LOW_CST_GROUP && nd->nkids == 1) nd = nd->kids[0];
    return nd;
}
static unsigned long long ck_regeff_expr_mask(const low_cst_t *nd, const ck_regeff_env_t *e,
                                              const low_opinfo_t *tab, proven_size_t nt);
static unsigned long long ck_regeff_expr_slice(const low_cst_t *const *kids, proven_size_t from,
                                               proven_size_t to, const ck_regeff_env_t *e,
                                               const low_opinfo_t *tab, proven_size_t nt) {
    if (from < to && ck_atom(kids[from]) && kids[from]->tok.kw == LOW_KW_NONE) {
        const low_opinfo_t *op = ck_find_callee_at(tab, nt, kids[from]);
        if (op && op->form) {
            low_op_header_t ch = low_op_header(op->form);
            unsigned long long omask = 0; bool has_o = false;
            ck_parse_origin_mask(op->form, &ch, &omask, &has_o);
            if (has_o) {
                unsigned long long m = 0;
                for (proven_size_t i = from + 1; i < to; i++) {
                    proven_size_t ai = i - (from + 1);
                    if (ai < 63 && ((omask >> ai) & 1u))
                        m |= ck_regeff_expr_mask(kids[i], e, tab, nt);
                }
                return m;
            }
        }
    }
    unsigned long long m = 0;
    for (proven_size_t i = from; i < to; i++)
        m |= ck_regeff_expr_mask(kids[i], e, tab, nt);
    return m;
}
static unsigned long long ck_regeff_expr_mask(const low_cst_t *nd, const ck_regeff_env_t *e,
                                              const low_opinfo_t *tab, proven_size_t nt) {
    nd = ck_unwrap_g1(nd);
    if (!nd) return 0;
    if (nd->kind == LOW_CST_ATOM) {
        if (nd->tok.kind == LOW_TOK_IDENT && nd->tok.kw == LOW_KW_NONE)
            return ck_regeff_lookup(e, nd->tok.lex);
        return 0;
    }
    if (nd->kind != LOW_CST_FORM || nd->nkids == 0) {
        unsigned long long m = 0;
        for (proven_size_t i = 0; i < nd->nkids; i++) m |= ck_regeff_expr_mask(nd->kids[i], e, tab, nt);
        return m;
    }
    const low_cst_t *hd = nd->kids[0];
    if (ck_atom(hd)) {
        if (hd->tok.kw == LOW_KW_NONE &&
            (veq(hd->tok.lex, "none") || veq(hd->tok.lex, "err") || veq(hd->tok.lex, "len")))
            return 0;
        if (hd->tok.kw == LOW_KW_LIT || veq(hd->tok.lex, "alloc_bytes") || veq(hd->tok.lex, "stack_new"))
            return CK_ORIG_LOCAL;
        if (hd->tok.kw == LOW_KW_NONE && (veq(hd->tok.lex, "subslice") || veq(hd->tok.lex, "slice") ||
            veq(hd->tok.lex, "view_array") || veq(hd->tok.lex, "some") || veq(hd->tok.lex, "ok"))) {
            unsigned long long m = 0;
            for (proven_size_t i = 1; i < nd->nkids; i++) m |= ck_regeff_expr_mask(nd->kids[i], e, tab, nt);
            return m;
        }
        if (hd->tok.kw == LOW_KW_NONE) {
            const low_opinfo_t *op = ck_find_callee_at(tab, nt, hd);
            if (op && op->form) {
                low_op_header_t ch = low_op_header(op->form);
                unsigned long long omask = 0; bool has_o = false;
                ck_parse_origin_mask(op->form, &ch, &omask, &has_o);
                unsigned long long m = 0;
                for (proven_size_t i = 1; i < nd->nkids; i++) {
                    if (has_o && (i - 1 >= 63 || !((omask >> (i - 1)) & 1u))) continue;
                    m |= ck_regeff_expr_mask(nd->kids[i], e, tab, nt);
                }
                return m;
            }
        }
    }
    return ck_regeff_expr_slice((const low_cst_t *const *)nd->kids, ck_atom(hd) ? 1u : 0u, nd->nkids, e, tab, nt);
}
static void ck_regeff_walk_stmt(low_check_result_t *out, const low_cst_t *nd,
                                const low_opinfo_t *tab, proven_size_t nt,
                                const low_op_header_t *h, const low_cst_t *f,
                                unsigned long long sc_alloc, unsigned long long *used_alloc,
                                unsigned long long sc_state, unsigned long long *used_state,
                                bool has_orig, unsigned long long decl_orig, unsigned long long *used_orig,
                                ck_regeff_env_t *env) {
    if (!nd || nd->kind == LOW_CST_ATOM) return;
    if (nd->kind == LOW_CST_FORM && nd->nkids > 0 && ck_atom(nd->kids[0])) {
        const low_cst_t *hd = nd->kids[0];
        low_kw_t kw = hd->tok.kw;
        if (sc_alloc != 0) {
            for (proven_size_t pos = 0; pos < nd->nkids; pos++) {
                const low_cst_t *chd = nd->kids[pos];
                if (!ck_atom(chd) || chd->tok.kw != LOW_KW_NONE) continue;
                bool is_prim_al = (veq(chd->tok.lex, "alloc_bytes") || veq(chd->tok.lex, "stack_new"));
                const low_opinfo_t *op = is_prim_al ? NULL : ck_find_callee_at(tab, nt, chd);
                if (!is_prim_al && !(op && (op->declared & (EFF_ALLOC | EFF_HEAP)))) continue;
                proven_size_t endq = is_prim_al ? (pos + 2 < nd->nkids ? pos + 2 : nd->nkids) : nd->nkids;
                for (proven_size_t q = pos + 1; q < endq; q++) {
                    const low_cst_t *a = ck_unwrap_g1(nd->kids[q]);
                    if (!ck_atom(a)) continue;
                    int pi = ck_param_idx_of(h, a->tok.lex);
                    if (pi < 0 || pi >= 63) continue;
                    if (!is_prim_al) {
                        const low_cst_t *ct = (h->p[pi].core < f->nkids) ? f->kids[h->p[pi].core] : NULL;
                        if (!ck_atom(ct) || (!veq(ct->tok.lex, "cap") && !veq(ct->tok.lex, "region"))) continue;
                    }
                    *used_alloc |= (1ull << (unsigned)pi);
                    if (!(sc_alloc & (1ull << (unsigned)pi)))
                        emit(out, "E-REG-WRITE",
                             "this allocation uses a capability/region parameter not listed in `effects alloc(...)` (RFC-0170)",
                             chd->tok.line);
                }
            }
        }
        if (sc_state != 0) {
            for (proven_size_t pos = 0; pos < nd->nkids; pos++) {
                const low_cst_t *chd = nd->kids[pos];
                if (!ck_atom(chd) || chd->tok.kw != LOW_KW_NONE) continue;
                const low_opinfo_t *op = ck_find_callee_at(tab, nt, chd);
                if (op && op->form) {
                    low_op_header_t ch = low_op_header(op->form);
                    for (proven_size_t q = pos + 1; q < nd->nkids && (q - pos - 1) < ch.np; q++) {
                        if (!ch.p[q - pos - 1].is_mut) continue;
                        const low_cst_t *a = ck_unwrap_g1(nd->kids[q]);
                        if (!ck_atom(a)) continue;
                        int pi = ck_param_idx_of(h, a->tok.lex);
                        if (pi >= 0 && pi < 63) {
                            *used_state |= (1ull << (unsigned)pi);
                            if (!(sc_state & (1ull << (unsigned)pi)))
                                emit(out, "E-REG-WRITE",
                                     "this mutation touches a parameter not listed in `effects state(...)` (RFC-0170)",
                                     chd->tok.line);
                        }
                    }
                }
            }
        }
        if (has_orig) {
            if ((kw == LOW_KW_LET || kw == LOW_KW_VAR) && nd->nkids >= 3 && ck_atom(nd->kids[1])) {
                proven_size_t be = nd->nkids;
                for (proven_size_t q = 2; q < nd->nkids; q++)
                    if (ck_atom(nd->kids[q]) && nd->kids[q]->tok.kw == LOW_KW_BE) { be = q; break; }
                unsigned long long bm = (be + 1 < nd->nkids)
                    ? ck_regeff_expr_slice((const low_cst_t *const *)nd->kids, be + 1, nd->nkids, env, tab, nt)
                    : 0;
                ck_regeff_bind(env, nd->kids[1]->tok.lex, bm, false);
            } else if (kw == LOW_KW_SET && nd->nkids >= 3 && ck_atom(nd->kids[1])) {
                unsigned long long bm = ck_regeff_expr_slice((const low_cst_t *const *)nd->kids, 2, nd->nkids, env, tab, nt);
                ck_regeff_bind(env, nd->kids[1]->tok.lex, bm, true);
            } else if ((kw == LOW_KW_RETURN || kw == LOW_KW_GIVE) && nd->nkids >= 2) {
                unsigned long long rm = ck_regeff_expr_slice((const low_cst_t *const *)nd->kids, 1, nd->nkids, env, tab, nt);
                if ((rm & ~decl_orig) != 0)
                    emit(out, "E-REG-ORIGIN",
                         "this return value may originate from storage outside the declared `origin` parameter(s) (RFC-0170)",
                         hd->tok.line);
                *used_orig |= (rm & decl_orig);
            }
        }
    }
    for (proven_size_t i = 0; i < nd->nkids; i++)
        ck_regeff_walk_stmt(out, nd->kids[i], tab, nt, h, f,
                            sc_alloc, used_alloc, sc_state, used_state,
                            has_orig, decl_orig, used_orig, env);
}
void ck_regeff_body_check(low_check_result_t *out, const low_cst_t *f, const low_cst_t *body,
                                 const low_opinfo_t *tab, proven_size_t nt) {
    if (!f || !body) return;
    low_op_header_t h = low_op_header(f);
    if (h.np >= 63) return;
    bool is_gen = false;
    for (proven_size_t q = 0; q < h.np; q++) if (h.p[q].is_comptime) is_gen = true;

    unsigned long long sc_alloc = 0, sc_state = 0, decl_orig = 0;
    bool un_alloc = false, un_state = false, has_orig = false;
    ck_parse_scoped_eff(f, &h, &sc_alloc, &un_alloc, &sc_state, &un_state);
    ck_parse_origin_mask(f, &h, &decl_orig, &has_orig);
    if (un_alloc) sc_alloc = 0;
    if (un_state) sc_state = 0;
    if (!sc_alloc && !sc_state && !has_orig) return;

    unsigned long long used_alloc = 0, used_state = 0, used_orig = 0;
    if (sc_state != 0) {
        for (proven_size_t q = 0; q < h.np; q++) {
            if (!h.p[q].is_mut) continue;
            if (ck_writes_place(body, h.p[q].name) || ck_writes_name(body, h.p[q].name)) {
                used_state |= (1ull << q);
                if (!(sc_state & (1ull << q)))
                    emit(out, "E-REG-WRITE",
                         "this op writes a parameter not listed in `effects state(...)` (RFC-0170)", f->line);
            }
        }
    }
    ck_regeff_env_t env = { 0 };
    for (proven_size_t q = 0; q < h.np; q++) {
        const low_cst_t *ct = (h.p[q].core < f->nkids) ? f->kids[h.p[q].core] : NULL;
        bool is_sc = (h.p[q].core + 1 == h.p[q].te && ck_atom(ct) && !h.p[q].is_view && !h.p[q].is_mut &&
                      ck_type_word_scalar(ct->tok.lex) && !veq(ct->tok.lex, "self"));
        ck_regeff_bind(&env, h.p[q].name, is_sc ? 0ull : (1ull << q), false);
    }
    ck_regeff_walk_stmt(out, body, tab, nt, &h, f,
                        sc_alloc, &used_alloc, sc_state, &used_state,
                        has_orig, decl_orig, &used_orig, &env);
    if (!is_gen) {
        if ((sc_alloc & ~used_alloc) != 0 || (sc_state & ~used_state) != 0)
            warn_at(out, "W-REG-OVER",
                    "scoped `effects alloc(...)/state(...)` names a parameter that is never allocated from or written (RFC-0170)", f);
        if (has_orig && (decl_orig & ~used_orig) != 0)
            warn_at(out, "W-REG-OVER",
                    "`origin` names a parameter whose storage cannot reach any return path (RFC-0170)", f);
    }
}

