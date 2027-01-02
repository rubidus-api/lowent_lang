#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* main_ir.c — IR 까지 내려가는 명령: --ir · --emit-* · --ops · --erasure · --test · --run · --run-batch. */
#include "main_priv.h"
#include "low_cfg.h"
#include "low_live.h"
#include "low_struct.h"
#include <sys/wait.h>

/* 내거나 돌리기 전에 `--check` 와 같은 검사를 돌린다. 거절하면 c->run_refused 가 선다. */
static int ir_gate(cli_t *c, unit_t *u, bool gate_unit, const char *gate_flag, int rc) {
    const proven_allocator_t heap = lw_heap();
    const char *path = c->paths[0];
    if (gate_unit && !c->run_unchecked && !u->pr.ok) {
        low_pf("   ^ `{}` REFUSED this unit: it has lex/parse errors (above), so `--check` rejects it too. "
               "A program the language rejects must not run — that is the whole of the promise. "
               "(To measure what a rejected program DOES at run time, ask for it: `--unchecked`.)\n",
               proven_arg_cstr(gate_flag));
        c->run_refused = true;
        rc = 2;
    } else if (gate_unit && !c->run_unchecked && !u->lex.diags.len && !u->pr.diags.len) {
        feed_absorb_allow(path);
        low_check_result_t rcr = low_check(heap, &u->pr);
        low_typecheck_result_t rtr = low_typecheck(heap, &u->pr);
        low_contract_result_t rkr = low_contract(heap, &u->pr);
        low_region_result_t rrr = low_region(heap, &u->pr);
        if (!(rcr.ok && rtr.ok && rkr.ok && rrr.ok)) {
            low_tc_unit_reject();
            dump_diags("effect diagnostics", &rcr.diags);
            dump_diags("type diagnostics", &rtr.diags);
            dump_diags("contract diagnostics", &rkr.diags);
            dump_diags("region diagnostics", &rrr.diags);
            low_pf("   ^ `{}` REFUSED this unit: it does not pass the same checks as `--check`. "
                   "A program the language rejects must not run — that is the whole of the promise. "
                   "(To measure what a rejected program DOES at run time, ask for it: `--unchecked`.)\n",
                   proven_arg_cstr(gate_flag));
            c->run_refused = true;
            rc = 2;
        } else {
            // ★ 2026-11-13 (W-20261113-1253 · 소유자 «제대로 동작하지 않는 것을 경고하는 번역 메시지를 써 놓읍시다. 개발자에게 연락하라고
            //   해 주세요») — 실행해 보지 않은 소프트웨어 `f32` 의 경고는 **번역할 때도** 말한다(표준 오류 — 방출하는 C 와 섞이지 않게).
            //   다른 경고는 전처럼 `--check` 에서만 보인다.
            for (proven_size_t i = 0; i < rcr.diags.len; i++) {
                const low_diag_t *d = PROVEN_ARRAY_GET(&rcr.diags, low_diag_t, i);
                if (d->code && strcmp(d->code, "W-FLOAT-UNTESTED") == 0)
                    low_fpf(low_stderr(), "lowentc: warning {}:{}: W-FLOAT-UNTESTED: {}\n", proven_arg_cstr(d->file ? d->file : path),
                            PROVEN_ARG((unsigned)d->line), proven_arg_cstr(low_diag_text(d)));
            }
        }
    }
    // ★ 2026-12-07 (W-20261207-0800 · RFC-0171): **`--ir` · `--why-slow` 도 검사를 먼저 돌린다 — 다만 거절하지 않고 말도 하지 않는다.**
    //   검사(`low_check` · `low_typecheck` · `low_contract` · `low_region`)는 진단만 내는 게 아니라 트리에 사실(예: `for x buf.` 의
    //   범위)을 적고, 하강은 그것을 읽는다. 위 문은 이 둘을 «진단이라 문 밖» 으로 두어 검사를 건너뛰었고, 그래서 `--check` 가 받는
    //   `parallel do`(루프가 있는 `fn` 을 부르는 갈래)에 `E-PARDO-MAY-TRAP` 을 거짓으로 내고 종료 1 이었다(v1.48.0 노트의 «알려진 것»).
    //   진단 모드는 검사 결과를 보여 줄 자리가 아니므로 결과는 버린다 — 거절은 여전히 `--check` 와 `--emit-c` 의 몫이다.
    if ((c->want_ir || c->want_why) && !gate_unit && !c->run_unchecked && u->pr.ok && !u->lex.diags.len && !u->pr.diags.len) {
        feed_absorb_allow(path);
        const bool c_ok = low_check(heap, &u->pr).ok, t_ok = low_typecheck(heap, &u->pr).ok, k_ok = low_contract(heap, &u->pr).ok, r_ok = low_region(heap, &u->pr).ok;
        if (!(c_ok && t_ok && k_ok && r_ok)) low_tc_unit_reject();
    }
    return rc;
}

/* --ir · --cfg · --live · --struct — 사람이 읽는 보고 */
static int ir_report(cli_t *c, low_ir_t *ir, int rc) {
    const proven_allocator_t heap = lw_heap();
    if (c->want_ir && low_ir_build_dropped())
        low_pf("-- build mode: {} contract check(s) DROPPED by the mode (RFC-0008 §6.5). "
               "A mode that removes checks SILENTLY is not an optimisation — it is the "
               "quiet death of a guarantee. --\n", PROVEN_ARG((size_t)((size_t)low_ir_build_dropped())));
    if (c->want_cfg) {
        rc = (c->want_struct ? low_struct_dump(ir, low_stdout()) : c->want_live ? low_live_dump(ir, low_stdout()) : low_cfg_dump(ir, low_stdout())) && ir->ok ? 0 : 1;
    } else if (c->want_ir) {
        low_ir_dump(ir);
        // ★ RFC-0008 §6.4/Q6 — 계약에서 뽑은 경계값 테스트. **계약이 오라클도 준다.**
        low_ir_ctest_t ct = low_ir_contract_tests(ir, heap, false);
        low_pf("\n-- contract-derived boundary tests (RFC-0008 §6.4 · Q6) --\n");
        low_pf("   {} op(s) with a contract to derive from → {} case(s)\n", PROVEN_ARG((size_t)(ct.ops)), PROVEN_ARG((size_t)(ct.cases)));
        low_pf("     value axis  : {} admitted · {} rejected  (range / requires bounds)\n",
               PROVEN_ARG((size_t)(ct.admitted)), PROVEN_ARG((size_t)(ct.rejected)));
        low_pf("     shape  axis : {} case(s)  (slices/structs varied ONE AT A TIME — this is "
               "where the WRITE ops live: encode(src, mut dst). They were outside the oracle)\n",
               PROVEN_ARG((size_t)((size_t)ct.shape_cases)));
        low_pf("     length axis : {} case(s)  (0/1/2/3/4/8 — the EMPTY slice is a boundary too — plus every constant the contract names in `len …`)\n",
               PROVEN_ARG((size_t)(ct.len_cases)));
        // ★ 표가 차서 못 만든 길이 케이스도 **말한다**(RFC-0077 P1-5): 자르고 침묵하면
        //   덜 검사한 것이 안 보인다. 0 이면 아무 말도 안 한다(소음이 아니라 신호여야 한다).
        if (ct.len_dropped)
            low_pf("     ★ 길이 케이스 {} 개를 표가 차서 **못 만들었다** — 그만큼 덜 검사했다\n",
                   PROVEN_ARG((size_t)(ct.len_dropped)));
        if (ct.world_skips)
            low_pf("     ☞ {} op(s) NOT RUN — they reach the network or the file system (net_* · file_* · dir_* · path_*), "
                   "directly or through a call. Fed boundary values they would really open ports and write files, and "
                   "the oracle would change the machine it measures (X-0041). Their contracts are still checked at "
                   "translation\n", PROVEN_ARG((size_t)(ct.world_skips)));
        if (ct.budget_skips)
            low_pf("     ★ {} case(s) SKIPPED by the budget — the op's COST is an INPUT: either a "
                   "trip count (a boundary value of 2^64-1 would never finish) or a WAIT "
                   "(`time_sleep`, which the step budget cannot see at all — one step, sixty "
                   "seconds). Skipped, not silently passed: the oracle says what it did not "
                   "check\n", PROVEN_ARG((size_t)(ct.budget_skips)));
        // ★★★ **여유를 숫자로 말한다** (2026-08-14). 예산은 *"정직한 케이스가 끝나는 자리"*
        //   여야 한다. 그 여유가 얼마나 남았는지 안 보이면, 다음 픽스처 하나가 벼랑을 넘어도
        //   **조용히 건너뛴 채** 초록이 된다. 그래서 완주한 케이스의 최대 걸음을 함께 찍는다.
        if (ct.cases)
            low_pf("     걸음 여유    : 완주한 케이스의 최대 {} 걸음 / 예산 {} "
                   "(정직한 케이스가 예산에 닿으면 그때부터 조용히 건너뛰어진다)\n",
                   PROVEN_ARG((unsigned long long)((unsigned long long)ct.steps_max_ok)), PROVEN_ARG((unsigned long long)((unsigned long long)ct.step_budget)));
        low_pf("   {} oracle failure(s)", PROVEN_ARG((size_t)(ct.failures)));
        if (!ct.failures)
            low_pf("  — every admitted input is accepted, every rejected input traps");
        low_pf("\n");
        // ★ **못 잰 것을 말한다.** 이 수가 0 이 아니면 그 자리에서 오라클은
        //   *아무 말도 하지 않은* 것이다 — 초록도 빨강도 아니다.
        if (ct.unmodelled)
            low_pf("\n   ? {} case(s) the oracle could NOT model — a struct argument is filled "
                   "with one repeated byte, so a field-path `requires` cannot be satisfied. "
                   "These are NOT failures of the program: they are places the oracle said nothing",
                   PROVEN_ARG((size_t)(ct.unmodelled)));
        if (ct.admitted_traps)
            low_pf("   ! {} admitted input(s) trapped in the body — the contract admits "
                   "inputs the op cannot handle\n", PROVEN_ARG((size_t)(ct.admitted_traps)));
        if (ct.mode_dropped)
            low_pf("   ★ ({} op(s) NOT verifiable: the BUILD MODE dropped their contract "
                   "checks (RFC-0008 §6.5). That is not the program's fault — the mode said so. "
                   "The oracle verifies the CONTRACT, not the BUILD: verify in `debug`)\n",
                   PROVEN_ARG((size_t)((size_t)ct.mode_dropped)));
        if (ct.unbuildable)
            low_pf("   ★ ({} op(s) NOT derived: the value axis can only build SCALARS, and these "
                   "take a struct/slice. The oracle used to put 0/1 there and then BLAME THE "
                   "CONTRACT when the body trapped — a MISDIAGNOSIS. It now says it cannot, "
                   "instead of accusing the program)\n", PROVEN_ARG((size_t)((size_t)ct.unbuildable)));
        if (ct.skipped)
            low_pf("   ({} op(s) skipped: no contract tighter than the declared types — "
                   "nothing to derive)\n", PROVEN_ARG((size_t)(ct.skipped)));
        // ★★★ **match 비용 가시** (RFC-0081 B1) — Rust 는 match 의 디스패치 비용을 저자에게
        //   보여주지 않는다. 여기서는 말한다: 몇 자리인지, 최악 몇 번 비교하는지. 현재 하강은
        //   선형 사슬이라 최악 = arm 수(작은 match 는 Rust 와 동일; 큰 조밀 match 의 결정트리 =
        //   MM9-B2 후속). "재지 않은 비용은 숨은 비용"이라는 규율(RFC-0054)을 match 에도 편다.
        if (ir->match_sites)
            low_pf("-- match: {} site(s), {} arm(s) total, worst-case {} sequential tag "
                   "compare(s) in a linear match; {} match(es) lowered to an O(1) JUMP TABLE "
                   "(IRW_SWITCH) — dense & large enough (RFC-0081 MM9-B2). Rust builds decision "
                   "trees but never shows this; here the cost is visible. --\n",
                   PROVEN_ARG((size_t)(ir->match_sites)), PROVEN_ARG((size_t)(ir->match_arms)), PROVEN_ARG((size_t)(ir->match_worst)), PROVEN_ARG((size_t)(ir->match_jt)));
    }
    return rc;
}

/* --emit-c · --emit-h · --emit-gir · --why-slow … */
static int ir_emit(cli_t *c, unit_t *u, low_ir_t *ir, int rc) {
    if (c->want_emitc && !c->run_refused) {
        if (c->want_emitdb) {
            int n = low_ir_emit_db(ir, low_stdout());
            rc = (n >= 0 && ir->ok) ? 0 : 1;
        } else if (c->want_emitld) {
            // ★ 중복 없이 한 번씩. 순서는 선언 순서다(재현 가능해야 한다).
            LOW_TABLE(proven_u8str_view_t, seen, ir->ndefs); proven_size_t nseen = 0;
            for (proven_size_t q = 0; q < ir->ndefs; q++) {
                proven_u8str_view_t L = ir->defs[q].link_lib;
                if (!ir->defs[q].is_extern || !L.size) continue;
                bool dup = false;
                for (proven_size_t z = 0; z < nseen; z++)
                    if (proven_u8str_view_eq(seen[z], L)) dup = true;
                if (dup) continue;
                seen[nseen++] = L;
                low_pf("{}-l{}", proven_arg_cstr(nseen > 1 ? " " : ""), low_sv((const char *)L.ptr, (int)L.size));
            }
            if (nseen) low_pf("\n");
            rc = ir->ok ? 0 : 1;
        } else if (c->want_emith) {
            int n = low_cbe_emit_header(ir, low_stdout());
            // ★★★ **같은 설명 기록으로**(RFC-0089 R5) — `export` 인데 심볼이 안 나오는 자리는
            //   헤더가 주석으로도 말하지만, 도구가 읽을 출구는 **하나**여야 한다.
            //   ☞ 판정은 단계 C 의 기록(`low_ir_plan_t`)에서 **읽기만** 한다.
            if (g_diag_json) {
                low_cbe_plan(ir);
                for (proven_size_t q = 0; q < ir->ndefs; q++) {
                    const low_ir_plan_t *pl = low_cbe_plan_of(q);
                    if (!ir->defs[q].is_export || ir->defs[q].is_extern || !pl->why) continue;
                    char nm[128]; (void)low_bcopy(nm, sizeof nm, ir->defs[q].name.ptr, ir->defs[q].name.size);
                    expl_json("W-EXPORT-NOSYM", "warning", "emit-h", NULL, 0, 0,
                              "`export` means C can call this op: the object defines that symbol",
                              pl->why, "absent", nm, NULL, NULL);
                }
            }
            rc = (n >= 0 && ir->ok) ? 0 : 1;
        } else if (c->want_irkey) {
            rc = (low_ir_emit_key(ir, low_stdout()) >= 0 && ir->ok) ? 0 : 1;
        } else if (c->want_gir) {
            rc = (low_gir_emit(&u->pr, ir, low_stdout(), c->gir_program) >= 0 && ir->ok) ? 0 : 1;
        } else if (c->want_kinds) {
            // ★ B1-6 (뒤끝 분리 계획 §6.4 · W-20261209-1058) — 종류 실행이 op 마다 · 명령마다 남긴 자료를 글로 낸다.
            //   C 는 버리는 통로로 낸다(방출이 곧 자료를 만든다 — 두 번째 길을 짓지 않는다). 꼴은 low_kind.h 의 머리 주석.
            low_out_t *nul = low_out_null();
            low_cbe_why(true);
            low_kind_dump_begin(low_stdout());
            int n = low_cbe_emit(ir, nul ? nul : low_stdout());
            if (nul) (void)low_out_close(nul);
            low_kind_dump_end(ir, low_cbe_why_of);
            rc = (n >= 0 && ir->ok) ? 0 : 1;
        } else if (c->want_why) {
            // ★★★ **못 하는 일을 말한다.** 어떤 op 이 왜 느린 경로에 남았는지 묻지 못하면,
            //   그 목록은 아무도 줄이지 못한다 — 그리고 아무도 재지 않는다.
            low_out_t *nul = low_out_null();   // 버리는 통로(전엔 /dev/null 을 열었다)
            low_cbe_why(true);
            int n = low_cbe_emit(ir, nul ? nul : low_stdout());
            if (nul) (void)low_out_close(nul);
            proven_size_t slow = 0;
            for (proven_size_t q = 0; q < ir->ndefs; q++) {
                const char *w = low_cbe_why_of(q);
                if (!w || !w[0]) continue;
                slow++;
                // ★★★ **설명은 한 모양으로 나온다**(RFC-0089 R5): 하강 이유도 진단과 같은
                //   기록이다 — 여기서는 도구가 **약속과 사실을 둘 다** 안다.
                if (g_diag_json) {
                    char nm[128]; (void)low_bcopy(nm, sizeof nm, ir->defs[q].name.ptr, ir->defs[q].name.size);
                    expl_json("W-CBE-SLOW", "note", "lower", NULL, 0, 0,
                              "this op lowers to the fast path (natural C: no tag, no box, no 12KB frame)",
                              w, "unmet", nm, NULL, NULL);
                } else
                low_pf("  {:<24}  {}\n", low_sv((const char *)ir->defs[q].name.ptr, (int)ir->defs[q].name.size), proven_arg_cstr(w));
            }
            // ★ RFC-0150 §8-3 (2026-10-22) — 빠른 길(태그 없음)도 **모양**이 느릴 수 있다. 재 보니 값 스택은 gcc 가
            //   지우고, 남는 값은 선언 폭이 좁은 지역이 `long long` 칸에 사는 것이었다(§4.11 보탬). 그 수를 따로 말한다.
            //   ☞ 마지막 줄(요약)은 그대로 둔다 — 골든과 check-tagged 가 그 줄을 읽는다.
            proven_size_t wops = 0, wloc = 0;
            for (proven_size_t q = 0; q < ir->ndefs; q++) {
                const char *w = low_cbe_why_of(q);
                const unsigned nw = low_cbe_wide_of(q);
                if ((w && w[0]) || !nw) continue;
                wops++; wloc += nw;
                if (!g_diag_json)
                    low_pf("  {:<24}  fast path, but {} local(s) stay 64-bit: a store into them was not shown to fit the declared width\n",
                           low_sv((const char *)ir->defs[q].name.ptr, (int)ir->defs[q].name.size), PROVEN_ARG((unsigned)(nw)));
            }
            // ★ RFC-0171 — `parallel do` 를 나누지 못해 차례대로 도는 op(답은 같다 — 나란히 안 돌 뿐이다). «fast path, but» 줄이다(위와 같은 결).
            for (proven_size_t q = 0; q < ir->ndefs && !g_diag_json; q++) {
                const char *w = low_cbe_why_of(q);
                const char *pw = low_cbe_pd_why(ir, q);
                if ((w && w[0]) || !pw) continue;
                low_pf("  {:<24}  fast path, but its `parallel do` runs the branches in order: {}\n",
                       low_sv((const char *)ir->defs[q].name.ptr, (int)ir->defs[q].name.size), proven_arg_cstr(pw));
            }
            if (wops)
                low_pf("why-slow: {} op(s) on the fast path keep {} narrow local(s) at 64 bits\n", PROVEN_ARG((size_t)((size_t)wops)), PROVEN_ARG((size_t)((size_t)wloc)));
            low_pf("why-slow: {} / {} op(s) still on the tagged path\n",
                   PROVEN_ARG((size_t)((size_t)slow)), PROVEN_ARG((size_t)((size_t)ir->ndefs)));
            rc = (n >= 0 && ir->ok) ? 0 : 1;
        } else {
        int n = low_cbe_emit(ir, low_stdout());
        bool ops = false;   // 선언뿐인 모듈(구조체 · 상수만)은 낼 op 이 없는 것이 정상이다
        for (proven_size_t q = 0; q < ir->ndefs; q++) ops |= !ir->defs[q].is_extern && !ir->defs[q].is_test;
        rc = ((n > 0 || !ops) && ir->ok) ? 0 : 1;
        }
    }
    return rc;
}

/* --ops */
static int ir_ops(cli_t *c, low_ir_t *ir, int rc) {
    // ★★ `--ops` — op 마다 **파라미터의 모양**을 말한다: i=정수 · f=f64 · s=슬라이스 · t=구조체.
    //   자동 차등 퍼저가 인자를 맞추려면 **모양을 물어볼 수 있어야 한다.**
    //   물어볼 방법이 없어서 세 op 에 닿지 못했다 — PRINCIPLES.md §0 교훈 4 그대로:
    //   **도구가 표현 못 하는 모양은 아무도 실행하지 않는다.** 그러면 검증도 못 한다.
    if (c->want_ops) {
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            if (!d->lowered || d->is_test) continue;
            low_pf("{}", low_sv((const char *)d->name.ptr, (int)d->name.size));
            for (proven_size_t p = 0; p < d->nparams; p++)
                low_pf(" {}", proven_arg_char((char)(((d->param_struct >> p) & 1u) ? 't'
                            : ((d->param_slice  >> p) & 1u) ? 's'
                            : ((d->param_flt    >> p) & 1u) ? 'f' : 'i')));
            low_pf("\n");
        }
        rc = ir->ok ? 0 : 1;
    }

    return rc;
}

/* --erasure */
static int ir_erasure(cli_t *c, low_ir_t *ir, int rc) {
    // ★ def 마다의 지우기 계수 — 세는 쪽이 def 해시로 중복을 없앤다(RFC-0053 §8-9).
    //   `--ir` 요약은 파일 합계이고, 그 합계는 딸려온 모듈까지 세므로 **수입-가중**이다.
    if (c->want_erasure) {
        low_pf("\n-- erasure by def (RFC-0053 §8-9) --\n");
        for (proven_size_t i = 0; i < ir->ndefs; i++) {
            const low_ir_def_t *d = &ir->defs[i];
            if (!d->lowered) continue;
            char dh[17];
            for (int b = 0; b < 8; b++)
                low_bfmt(dh + b * 2, 3, "{:02x}", PROVEN_ARG((unsigned)((unsigned)d->def_hash[b])));
            low_pf("erasure {} {} {} {}\n", proven_arg_cstr(dh),
                   low_sv((const char *)d->name.ptr, (int)d->name.size),
                   PROVEN_ARG((size_t)((size_t)d->checks_proven)), PROVEN_ARG((size_t)((size_t)d->checks_total)));
        }
    }

    return rc;
}

/* --ir 의 마지막 줄들 */
static int ir_marks(cli_t *c, low_ir_t *ir, int rc) {
    const proven_allocator_t heap = lw_heap();
    // ★★★ R2 — `parallel` op 을 **진짜로 쪼개어 돌리고 순차와 비교한다**(DET-1).
    if (c->want_ir && !c->want_cfg) {
        low_ir_par_t pr2 = low_ir_par_check(ir, heap, true);
        if (pr2.ops)
            low_pf("\n-- parallel split (RFC-0009 DET-1 · LowentPar.v: parallel == sequential) --\n"
                   "   {} op(s) · {} split schedule(s) run and compared BIT-FOR-BIT with the "
                   "sequential run\n   {} divergence(s)  — a divergence means the `parallel` "
                   "declaration is a LIE (overlapping writes), or the reduction is NOT "
                   "associative (DET-3)\n",
                   PROVEN_ARG((size_t)((size_t)pr2.ops)), PROVEN_ARG((size_t)((size_t)pr2.splits)), PROVEN_ARG((size_t)((size_t)pr2.failures)));
        if (pr2.failures) rc = 1;
    }

    return rc;
}

/* --test */
static int ir_tests(cli_t *c, low_ir_t *ir, int rc) {
    const proven_allocator_t heap = lw_heap();
    // ★★ 테스트 러너 — `test N do … end` 이 **드디어 실행된다.**
    if (c->want_test && !c->run_refused) {
        low_ir_test_result_t tr = c->keep_tests ? run_tests_kept(ir, heap, c->argc, c->argv) : low_ir_run_tests(ir, heap, true, NULL, NULL);
        if (tr.kept)
            low_pf("== tests: {} run, {} passed, {} FAILED, {} unchanged since they last passed ==\n"
                   "   (`[same]` tests were not run again. `lowentc --test` runs every test)\n",
                   PROVEN_ARG((size_t)(tr.total - tr.kept)), PROVEN_ARG((size_t)(tr.passed - tr.kept)), PROVEN_ARG((size_t)tr.failed), PROVEN_ARG((size_t)tr.kept));
        else
            low_pf("== tests: {} run, {} passed, {} FAILED ==\n",
                   PROVEN_ARG((size_t)((size_t)tr.total)), PROVEN_ARG((size_t)((size_t)tr.passed)), PROVEN_ARG((size_t)((size_t)tr.failed)));
        if (tr.total == 0)
            low_pf("   (no `test` blocks in this unit — nothing was run, and this says so)\n");
        rc = tr.failed ? 1 : 0;
    }
    return rc;
}

/* --run-batch — 갈라진 쪽은 c->run_op 을 얻고 돌아온다 */
static bool ir_batch(cli_t *c, unit_t *u, int *rc) {
    // ★★ RFC-0146 — `--run-batch`. 여기까지(읽기 · 검사 · 하강)는 **한 번** 했다. 이제 표준 입력의 줄마다 프로세스를
    //   갈라, 갈린 쪽이 그 줄을 `--run <op> <인자>…` 로 삼아 아래의 여느 길을 그대로 걷고 끝난다. 그래서 한 줄의 출력은
    //   `--run` 을 따로 부른 것의 «여기부터» 와 바이트가 같고, 트랩 · 풀 · 스케줄러의 상태는 줄 사이에 새지 않는다
    //   (새지 않게 걷어 낸 것이 아니라 프로세스가 다르다). 어미는 줄이 끝날 때마다 두 흐름에 같은 표시 줄을 적는다:
    //     `\x1e<차례> rc=<종료 코드>` · `\x1e<차례> sig=<신호>` · `\x1e<차례> timeout`.
    //   첫 줄을 돌리기 전에는 `\x1ebegin` 을 적는다 — 그 앞은 번역하며 나온 말이다.
    if (c->run_batch && !c->run_op && !c->run_refused && !u->lex.diags.len && !u->pr.diags.len) {
        proven_size_t cap = 1 << 16, blen = 0;
        char *all = (char *)low_alloc(cap);
        for (size_t got; all && (got = low_stdin_read(all + blen, cap - blen - 1)) > 0; ) {   // ★ proven 의 stdin 읽기 도구
            blen += got;
            if (cap - blen < 2) { char *na_ = (char *)low_realloc(all, cap, cap * 2); if (!na_) { low_free(all); all = NULL; break; } all = na_; cap *= 2; }
        }
        if (!all) { low_fpf(low_stderr(), "E-CLI-BATCH: out of memory reading the batch\n"); *rc = 2; return true; }
        all[blen] = '\0';
        low_pf("\n\x1e" "begin\n"); low_fpf(low_stderr(), "\n\x1e" "begin\n");
        LOW_TABLE(char *, btok, blen / 2 + 1);
        bool child = false;
        proven_size_t seq = 0;
        for (char *line = all, *nl; *line; line = nl) {
            nl = strchr(line, '\n');
            if (nl) *nl++ = '\0'; else nl = line + strlen(line);
            proven_size_t nt = 0;
            for (char *q = strtok(line, " \t\r"); q; q = strtok(NULL, " \t\r")) btok[nt++] = q;
            if (!nt) continue;
            low_flush(low_stdout()); low_flush(low_stderr());
            pid_t kid = fork();
            if (kid < 0) { low_fpf(low_stderr(), "E-CLI-BATCH: cannot fork\n"); *rc = 2; return true; }
            if (kid == 0) {
                { int nf_ = open("/dev/null", O_RDONLY); if (nf_ >= 0) { (void)dup2(nf_, 0); close(nf_); } }   // 읽을 것이 없다 — fd 0 을 /dev/null 로(stdio 의 freopen 대신)
                c->run_op = btok[0];
                for (proven_size_t t = 1; t < nt; t++) {
                    int t_ = run_arg_take(btok[t], c->run_op, &c->ra);
                    if (t_ == 2) { low_flush(low_stderr()); _exit(2); }
                    if (t_ == 1) {
                        low_fpf(low_stderr(), "E-CLI-BATCH: `{}` is not a `--run` argument (a batch line is "
                                "`<op> <argument>…`, split on spaces)\n", proven_arg_cstr(btok[t]));
                        low_flush(low_stderr()); _exit(2);
                    }
                }
                child = true;
                break;
            }
            int st = 0; bool timed_out = false;
            if (c->batch_limit_s > 0) {
                struct timespec t0, now; clock_gettime(CLOCK_MONOTONIC, &t0);
                for (;;) {
                    pid_t w = waitpid(kid, &st, WNOHANG);
                    if (w == kid || w < 0) break;
                    clock_gettime(CLOCK_MONOTONIC, &now);
                    if ((double)(now.tv_sec - t0.tv_sec) + (double)(now.tv_nsec - t0.tv_nsec) / 1e9 > c->batch_limit_s) {
                        kill(kid, SIGKILL); waitpid(kid, &st, 0); timed_out = true; break;
                    }
                    nanosleep(&(struct timespec){ .tv_nsec = 300000 }, NULL);
                }
            } else {
                waitpid(kid, &st, 0);
            }
            char mark[64];
            if (timed_out)            low_bfmt(mark, sizeof mark, "timeout");
            else if (WIFSIGNALED(st)) low_bfmt(mark, sizeof mark, "sig={}", PROVEN_ARG((int)(WTERMSIG(st))));
            else                      low_put(mark, sizeof mark, "rc={}", PROVEN_ARG((int)(WEXITSTATUS(st))));
            low_pf("\n\x1e{} {}\n", PROVEN_ARG((size_t)((size_t)seq)), proven_arg_cstr(mark)); low_fpf(low_stderr(), "\n\x1e{} {}\n", PROVEN_ARG((size_t)((size_t)seq)), proven_arg_cstr(mark));
            seq++;
        }
        if (!child) {
            low_flush(low_stdout()); low_flush(low_stderr());
            low_free(all);
            *rc = 0;
            return true;
        }
    } else if (c->run_batch && !c->run_op) {
        *rc = *rc ? *rc : 1;   // 거절됐다 — 위에서 까닭을 말했다. 줄은 하나도 돌리지 않는다
    }
    return false;
}

// 실수 인자를 되비춘다 — 비트가 아니라 **값**을(`.0` 을 지킨다)
static void echo_flt(double dv) {
    char fb[40]; int fn = low_bfmt(fb, sizeof fb, "{:g}", PROVEN_ARG((double)(dv)));   /* ★ proven {:g} = printf 의 %g (v0.114.0 · W-20261112-0207 · 상류 요청이 지어졌다) */
    bool dot = false;
    for (int q = 0; q < fn; q++)
        if (fb[q] == '.' || fb[q] == 'e' || fb[q] == 'n' || fb[q] == 'i') dot = true;
    low_pf("{}{}", proven_arg_cstr(fb), proven_arg_cstr(dot ? "" : ".0"));
}
// 정수로 적은 글이 실수 매개변수에 갔고 64 비트 정수에 담기지 않는다 — 되비출 것은 실수 값이다(W-20270102-2014)
static bool echo_is_flt(const low_ir_def_t *d, const low_ir_arg_t *a, proven_size_t i) {
    return d && i < 32 && ((d->param_flt >> i) & 1u) && !a->is_slice && !a->is_flt && (a->wide & 8) && (double)a->v != a->fv;
}

/* --run */
static int ir_run(cli_t *c, low_ir_t *ir, int rc) {
    const proven_allocator_t heap = lw_heap();
    // ★ RFC-0030 D2′ — 엔트리(main)가 cap 파라미터를 선언했으면 CLI 의 나머지는
    //   **프로그램 인자**다: cap 자리는 불투명 토큰으로 채우고, 원문 문자열이
    //   `count`/`arg` 가 읽는 목록이 된다. 다른 op 의 --run 규칙은 불변.
    // ★★★★ **권한 자리는 어느 op 에서든 채운다** (X-0033 ⓐ, 소유자 선택 2026-09-19).
    //   전에는 `main` 에서만 채웠다. 그래서 `cap` 을 받는 **증인 프로그램**은 VM 으로
    //   부를 수가 없었고(`E-VM-ARITY`), 이 저장소의 오라클 — 두 뒤끝이 같은 답을 내는가 —
    //   이 인증서 검증 경로에서 **통째로 끊겨 있었다**(certverify·x509dump·anchorfind 셋은
    //   네이티브로만 돌려 봤다 = VM 쪽은 아무도 안 봤다).
    //   ☞ 파라미터 종류표(`param_cap` 비트마스크)가 **이미** 어느 자리가 권한인지 안다.
    //     권한 없는 op 은 아래 옛 길을 그대로 타므로 골든의 `--run` 자리들은 안 바뀐다.
    const low_ir_def_t *run_d = NULL;
    {
        proven_size_t rl = strlen(c->run_op);
        for (proven_size_t q = 0; q < ir->ndefs; q++)
            if (ir->defs[q].name.size == rl &&
                memcmp(ir->defs[q].name.ptr, c->run_op, rl) == 0) { run_d = &ir->defs[q]; break; }
    }
    bool is_main = strcmp(c->run_op, "main") == 0;
    const low_ir_def_t *entry_d = (is_main && run_d) ? run_d : NULL;
    bool entry_caps = entry_d && entry_d->param_cap;
    // ★★★ **모자랄 때만 채운다.** 옛 규칙은 CLI 인자를 파라미터에 **자리대로** 실었고,
    //   권한 자리에도 그렇게 실렸다(그 값은 안 쓰인다). 그 규칙을 그대로 두지 않으면
    //   이미 있는 부름 695 자리와 차등 훑기가 **다른 뜻**이 된다 — 실제로 한 번
    //   그렇게 갈라졌다(2026-09-19: VM 은 남는 인자를 조용히 버리고 네이티브는 거절했다).
    //   ⇒ 인자를 **덜 준 경우에만** 권한 자리를 채운다. 그러면 옛 부름은 한 글자도 안 바뀐다.
    // ★ RFC-0151 §9.4.1 — 128 비트 매개변수를 가진 op 은 모양 있는 길로 간다(그 길의 인자가 128 비트 읽기를 싣는다)
    if (!is_main && run_d && run_d->param_w128 && !c->ra.any_bracket) c->ra.any_bracket = true;
    proven_size_t given_n = c->ra.any_bracket ? c->ra.nshaped : c->ra.nints;
    bool op_caps = !is_main && run_d && run_d->param_cap && given_n < run_d->nparams;
    LOW_TABLE(proven_u8str_view_t, pargs, c->ra.nraw);
    low_ir_arg_t captoks[LOW_HDR_MAXP];
    low_ir_arg_t mixed[LOW_HDR_MAXP];
    proven_size_t nmixed = 0;
    if (entry_caps) {
        for (proven_size_t q = 0; q < c->ra.nraw; q++)
            pargs[q] = proven_u8str_view_from_cstr(c->ra.raw[q]);
        memset(captoks, 0, sizeof captoks);
    }
    if (op_caps) {
        // 파라미터를 왼쪽부터 걸으며 권한 자리는 **빈 토큰**으로, 나머지는 CLI 인자로 채운다.
        memset(mixed, 0, sizeof mixed);
        proven_size_t take = 0;
        for (proven_size_t p = 0; p < run_d->nparams && p < LOW_HDR_MAXP; p++) {
            if ((run_d->param_cap >> p) & 1u) { nmixed++; continue; }   // 권한 = 0 토큰
            if (c->ra.any_bracket) {
                if (take < c->ra.nshaped) mixed[nmixed] = c->ra.shaped[take++];
            } else if (take < c->ra.nints) {
                mixed[nmixed] = (low_ir_arg_t){ .is_slice = false, .v = c->ra.ints[take] };
                if (take < c->ra.nshaped && !c->ra.shaped[take].is_slice && !c->ra.shaped[take].is_flt) {     /* 적힌 수 — 2^63 이상의 `u64` 는 이것으로 판정한다 */
                    mixed[nmixed].wide = c->ra.shaped[take].wide; mixed[nmixed].vlo = c->ra.shaped[take].vlo; mixed[nmixed].vhi = c->ra.shaped[take].vhi; mixed[nmixed].fv = c->ra.shaped[take].fv;
                }
                take++;
            }
            nmixed++;
        }
    }
    low_ir_run_result_t rr =
        entry_caps
          ? low_ir_run_argv(ir, proven_u8str_view_from_cstr(c->run_op),
                            captoks, entry_d->nparams, heap, &ir->diags, pargs, c->ra.nraw)
          : op_caps
          ? low_ir_run_argv(ir, proven_u8str_view_from_cstr(c->run_op),
                            mixed, nmixed, heap, &ir->diags, NULL, 0)
          : c->ra.any_bracket
          ? low_ir_run_argv(ir, proven_u8str_view_from_cstr(c->run_op),
                            c->ra.shaped, c->ra.nshaped, heap, &ir->diags, NULL, 0)
          : low_ir_run_written(ir, proven_u8str_view_from_cstr(c->run_op),
                               c->ra.ints, c->ra.nints, c->ra.shaped, c->ra.nshaped, heap, &ir->diags);   // 적힌 수를 곁들인다(RFC-0151 §8-8)
    if (rr.ok) {
        low_pf("{}(", proven_arg_cstr(c->run_op));
        if (entry_caps) {
            for (proven_size_t q = 0; q < c->ra.nraw; q++) low_pf("{}{}", proven_arg_cstr(q ? ", " : ""), proven_arg_cstr(c->ra.raw[q]));
        } else if (c->ra.any_bracket) {
            for (proven_size_t i = 0; i < c->ra.nshaped; i++) {
                if (i) low_pf(", ");
                if (c->ra.shaped[i].is_flt) {   // 비트가 아니라 **값**을 찍는다(`.0` 을 지킨다)
                    double dv; memcpy(&dv, &c->ra.shaped[i].v, 8); echo_flt(dv); continue;
                }
                if (echo_is_flt(run_d, &c->ra.shaped[i], i)) { echo_flt(c->ra.shaped[i].fv); continue; }
                // ★ 부호 없는 매개변수의 인자는 **부호 없이** 되비춘다(결함 노트 #19) —
                //   값은 옳은데 메아리가 `-1` 이면 읽는 사람이 값을 의심한다.
                if (!c->ra.shaped[i].is_slice && run_d && i < LOW_MAX_PARAMS && ((run_d->param_w128 >> i) & 1u) && (c->ra.shaped[i].wide & 1)) {
                    low_print128(c->ra.shaped[i].vlo, c->ra.shaped[i].vhi, ((run_d->param_w128s >> i) & 1u) != 0);   // ★ RFC-0151 §9.4.1
                    continue;
                }
                if (!c->ra.shaped[i].is_slice) {
                    bool u_ = false;
                    for (proven_size_t q = 0; q < ir->ndefs && i < LOW_MAX_PARAMS; q++)
                        if (ir->defs[q].name.size == strlen(c->run_op) &&
                            memcmp(ir->defs[q].name.ptr, c->run_op, ir->defs[q].name.size) == 0) {
                            u_ = ((ir->defs[q].param_u64 >> i) & 1u) != 0; break;
                        }
                    if (u_ && c->ra.shaped[i].v < 0) low_pf("{}", PROVEN_ARG((unsigned long long)((unsigned long long)c->ra.shaped[i].v)));
                    else                       low_pf("{}", PROVEN_ARG((long long)((long long)c->ra.shaped[i].v)));
                    continue;
                }
                low_pf("[");
                for (proven_size_t j = 0; j < c->ra.shaped[i].n; j++)
                    low_pf("{}{}", proven_arg_cstr(j ? "," : ""), PROVEN_ARG((unsigned)((unsigned)c->ra.shaped[i].bytes[j])));
                low_pf("]");
            }
        } else {
            for (proven_size_t i = 0; i < c->ra.nints; i++) {
                if (i < c->ra.nshaped && echo_is_flt(run_d, &c->ra.shaped[i], i)) { if (i) low_pf(", "); echo_flt(c->ra.shaped[i].fv); continue; }
                bool u_ = false;   // ★ 부호 없는 매개변수는 부호 없이 되비춘다 (#19)
                for (proven_size_t q = 0; q < ir->ndefs && i < LOW_MAX_PARAMS; q++)
                    if (ir->defs[q].name.size == strlen(c->run_op) &&
                        memcmp(ir->defs[q].name.ptr, c->run_op, ir->defs[q].name.size) == 0) {
                        u_ = ((ir->defs[q].param_u64 >> i) & 1u) != 0; break;
                    }
                if (u_ && c->ra.ints[i] < 0)
                    low_pf("{}{}", proven_arg_cstr(i ? ", " : ""), PROVEN_ARG((unsigned long long)((unsigned long long)c->ra.ints[i])));
                else
                    low_pf("{}{}", proven_arg_cstr(i ? ", " : ""), PROVEN_ARG((long long)((long long)c->ra.ints[i])));
            }
        }
        low_pf(") = {}\n", proven_arg_cstr(rr.text));
        // ★ mut 슬라이스로 **쓴 값**을 되보여 준다 — 안 보이면 쓰기 op 는 검증할 수가 없다.
        //   (C 백엔드도 똑같이 찍는다: 골든의 차등 검사가 두 텍스트를 그대로 비교한다.)
        for (proven_size_t i = 0; i < c->ra.nshaped && c->ra.any_bracket; i++) {
            if (!c->ra.shaped[i].is_slice) continue;
            low_pf("  arg{} (written) = [", PROVEN_ARG((size_t)((size_t)i)));
            for (proven_size_t j = 0; j < c->ra.shaped[i].n; j++)
                low_pf("{}{}", proven_arg_cstr(j ? "," : ""), PROVEN_ARG((unsigned)((unsigned)c->ra.shaped[i].bytes[j])));
            low_pf("]\n");
        }
    }
    rc = rr.ok ? 0 : 1;
    return rc;
}

int mode_ir(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    int rc = 0;
    // ★ `--ir` 은 **사람이 읽는 덤프**다 — 저자를 향한 경고를 여기서도 켠다.
    //   `--run`/`--emit-c`/`--test` 는 켜지 않는다: 그 출력은 답이거나 C 소스이고,
    //   VM 과 네이티브를 **바이트로** 견주는 검사들이 그것을 읽는다.
    low_ir_set_author_warnings(c->want_ir);
    // ★★★★★ **거절할 프로그램을 도구가 그대로 돌리고 있었다** (결함 노트 #86, 2026-09-16).
    //
    //   `--check` 가 `E-EFFECT-PURITY` 로 거절하는 단위를 `--run` 은 **검사 한 번 없이** 돌려
    //   답을 냈다. 언어의 약속은 「거절당한 프로그램은 돌지 않는다」인데, 도구의 가장 흔한
    //   입구가 그 약속 밖에 있었다 — 처음 쓰는 사람은 `--run` 으로 돌려 보고 「된다」고 믿는다.
    //   ⇒ `--run` 은 이제 `--check` 와 **같은 검사**를 먼저 돌리고, 거절하면 돌지 않는다.
    //   ☞ 오라클 픽스처는 「거절당한 프로그램이 실행에서는 무엇을 하는가」를 재야 하므로
    //     `--unchecked` 로 **일부러** 그 문을 연다. 기본이 안전하고, 예외는 적어야 보인다.
    //   ☞ 2026-09-17 (RFC-0115 §8-22): **`--test` 도 같은 문을 쓴다.** `--run` 만 고쳤더니
    //     `--test` 가 거절당한 단위를 그대로 돌리고 「1 passed」까지 냈다(실측) — 시험이
    //     초록이라는 사실은 «이 프로그램은 성하다» 로 읽히므로 `--run` 보다 해롭다.
    // ★ 2026-09-27 (X-0071 실측 중) — **렉스·파스 오류가 있는 단위도 돌고 있었다.** 파일별 파스 진단은 찍고 버리며
    //   단위에는 `pr.ok = false` 만 남는데, 이 문은 `pr.diags.len` 만 보아 «오류 없음» 으로 읽고 검사째 건너뛰었다.
    //   `fn f output u8 do …`(E-DOT-MISSING)이 `--check` 는 거절, `--run` 은 `f() = 1` · 종료 0, `--test` 는 «1 passed».
    // ★★ 2026-10-03 — **`--emit-c` 도 같은 문을 쓴다.** `--check` 가 E-TYPE-WIDTH 로 거절한 단위(`return add c 256 .`,
    //   c 는 u8)를 `--emit-c` 는 아무 말 없이 C 로 내고 종료 0 이었다 — 그 C 를 짓고 돌리면 «선언 폭 넘침» 으로 멈춘다(벤치를
    //   새로 짜다 실측). C 를 내는 것은 돌리는 것의 앞 단계다: 거절당한 프로그램의 C 를 내 주면 #86 의 약속이 한 단계 뒤로 샌다.
    const bool gate_unit = c->run_op || c->run_batch || c->want_test || (c->want_emitc && !c->want_ir && !c->want_why);   // ★ --ir · --why-slow 는 진단이라 문 밖이다
    const char *gate_flag = (c->run_op || c->run_batch) ? "--run" : c->want_test ? "--test" : c->want_emitdb ? "--emit-db" : c->want_emith ? "--emit-h" : c->want_emitld ? "--emit-ld" : "--emit-c";
    rc = ir_gate(c, u, gate_unit, gate_flag, rc);
    low_narrow_qualified(&u->pr);          // ★ 하강도 좁혀진 이름을 본다 (결함 노트 #77)
    low_ir_t ir = low_ir_build(heap, &u->pr);
    low_ir_set_author_warnings(false);
    // ★ 2026-12-30 (W-20261230-1800) — 하강이 단위를 거절해도(`E-FIELD-MARK` — 구조체의 칸에 `vec`) 부른 op 자신이 멀쩡하면 돌았다.
    //   `--check` 와 같은 잣대다: `E-IR-UNSUP`(도구가 아직 못 한다)만 빼고 모두 프로그램의 잘못이다.
    if (gate_unit && (c->run_op || c->run_batch || c->want_test) && !c->run_unchecked && !c->run_refused) {
        for (proven_size_t i = 0; i < ir.diags.len && !c->run_refused; i++) {
            const low_diag_t *d = PROVEN_ARRAY_GET(&ir.diags, low_diag_t, i);
            if (d->sev == LOW_SEV_ERROR && strcmp(d->code, "E-IR-UNSUP") != 0) c->run_refused = true;
        }
        if (c->run_refused) {   // 진단 자체는 아래의 "ir diagnostics" 가 찍는다
            low_pf("   ^ `{}` REFUSED this unit: it does not pass the same checks as `--check`. "
                   "A program the language rejects must not run — that is the whole of the promise. "
                   "(To measure what a rejected program DOES at run time, ask for it: `--unchecked`.)\n",
                   proven_arg_cstr(gate_flag));
            rc = 2;
        }
    }
    rc = ir_report(c, &ir, rc);
    rc = ir_emit(c, u, &ir, rc);
    if (c->want_ops) rc = ir_ops(c, &ir, rc);
    if (c->want_erasure) rc = ir_erasure(c, &ir, rc);
    rc = ir_marks(c, &ir, rc);
    rc = ir_tests(c, &ir, rc);
    if (ir_batch(c, u, &rc)) { low_ir_free(heap, &ir); return rc; }
    if (c->run_op && !c->run_refused && !u->lex.diags.len && !u->pr.diags.len) rc = ir_run(c, &ir, rc);
    else if (c->want_ir && !c->want_cfg) rc = ir.ok ? 0 : 1;
    dump_diags("ir diagnostics", &ir.diags);
    low_ir_free(heap, &ir);
    return rc;
}
