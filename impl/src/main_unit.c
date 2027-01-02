#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* main_unit.c — 모은 파일들을 나무 하나로 읽고(렉스 · 파스 · 내림), 나무로 답하는 명령을 돌린다(--check · --fix · --fmt · --doc …). */
#include "main_priv.h"
#include "low_refs.h"
#include "low_fix.h"


// ★★★★★ RFC-0120 §5.2-10 — **누가 흡수해도 되는지는 매니페스트가 정한다.**
//   소스 파일이 있는 자리에서 위로 걸어 `pkg.low` 를 찾고, `build absorb <모듈> .` 을 읽어
//   검사기에 넘긴다. 못 찾으면 **아무도 못 한다**(기본값이 허락 없음이다).
void feed_absorb_allow(const char *src)
{
    char dir[4200] = ".";
    if (src) {
        low_put(dir, sizeof dir, "{}", proven_arg_cstr(src));
        char *slash = strrchr(dir, '/');
        if (slash) *slash = 0; else low_put(dir, sizeof dir, ".");
    }
    low_pkg_t pk = { 0 };
    const char *allow[16]; int n = 0;
    if (low_pkg_find(dir, &pk)) {
        proven_allocator_t heap2 = lw_heap();
        char perr[512];
        if (low_pkg_load(heap2, &pk, perr))
            for (int i = 0; i < pk.nabsorb && n < 16; i++) allow[n++] = pk.absorb[i];
    }
    low_check_set_absorb_allow(allow, n);
}

/* 파일마다 렉스 · 파스하고 폼을 합친다 */
int unit_parse(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    // ★ 2026-10-02 — 끝에서 `heap.free_fn` 으로 푸는 배열이므로 **같은 할당기에서** 받는다(전엔 malloc — 힙이 malloc 이라
    //   우연히 맞았다. `make alloccheck` 의 블록 검사가 «남의 블록 해제» 로 잡았다).
    low_cst_t **all = (low_cst_t **)heap.alloc_fn(heap.ctx, sizeof(low_cst_t *) * 4096, alignof(low_cst_t *)).value.ptr;
    if (!all) { low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
    proven_size_t nall = 0, nallcap = 4096;
    bool ok = true;
    proven_result_array_t da = PROVEN_ARRAY_INIT(heap, low_diag_t, 8);
    proven_array_t diags = da.value;
    g_only_file = c->npaths == 1 ? c->paths[0] : NULL;
    for (int fi = 0; fi < c->npaths; fi++) {
        proven_u8str_view_t s2 = { .ptr = u->bufs[fi], .size = u->lens[fi] };
        low_lex_result_t lx = low_lex(heap, s2);
        // ★★ X-0064 (2026-09-27) — **가져온 파일**의 렉스·파스 진단에 그 파일 이름을 싣는다.
        //   노드에는 아래에서 파일을 새기지만, 렉서·파서의 진단은 그보다 **먼저** 찍혀 줄만 들고 나갔다.
        //   그래서 `lib/x509.low` 133 줄의 잘못이 `lowget.low` 를 검사할 때 `133:27 E-DOT-MISSING` 으로만
        //   나왔다 — 부르는 파일에는 133 줄이 없기도 했다. 첫 파일(fi == 0)은 전처럼 둔다(출력 모양 그대로).
        if (fi != 0 || g_diag_json)
            for (proven_size_t q = 0; q < lx.diags.len; q++) {
                low_diag_t *dq = &((low_diag_t *)lx.diags.data)[q];
                if (!dq->file) dq->file = c->paths[fi];
            }
        // ★ 토큰 덤프도 **파일의 것**이다 — 의존까지 찍으면 그것은 단위의 덤프다.
        //   (`--fmt` 와 같은 규칙: 파일 도구는 파일을 찍는다.)
        if (c->want_tokens && fi == 0) dump_tokens(&lx);
        if (c->want_fix) {
            for (proven_size_t q = 0; q < lx.diags.len; q++)
                (void)proven_array_push(&u->fix_diags, PROVEN_ARRAY_GET(&lx.diags, low_diag_t, q));
        } else {
            dump_diags("lex diagnostics", &lx.diags);
        }
        // ★★★ **렉스 오류도 오류다** (2026-08-01). 여기서 `lx.ok` 를 안 보아서, 렉서만
        //   잡는 진단(E-LIT-RANGE 가 첫 사례)이 붙은 파일이 진단을 **찍으면서**
        //   `check: ok` 를 인쇄했다 — 종료코드는 1 인데 화면은 초록이라 말했다.
        //   게이트가 `grep "check: ok"` 로 읽으므로 그 한 줄은 **거짓말**이 된다.
        if (!lx.ok) ok = false;
        // ★★★ RFC-0142 (1.8) — 표면은 «이름은 열고, 점은 닫는다» 하나다. 파서가 읽는 꼴로 내린다(토큰 열을 고쳐 쓴다).
        //   `--migrate`(RFC-0141 의 옛 철자 옮김)만은 내리지 않는다 — 그것은 1.7 이전의 글을 글자 그대로 읽는다.
        {
            proven_size_t d0 = lx.diags.len;
            // 글자 오류가 난 글은 내릴 수 없다. 그대로 파서에 넘기면 뒤따르는 진단이 전부 헛것이므로 끝 토큰만 남긴다.
            if (!lx.ok) {
                if (lx.tokens.len > 1) {
                    low_token_t *tk = (low_token_t *)lx.tokens.data;
                    tk[0] = tk[lx.tokens.len - 1];
                    lx.tokens.len = 1;
                }
            } else
            if ((low_closer_lenient(c->want_fmt), !low_closer_lower(heap, &lx.tokens, &lx.diags))) {   // ★ RFC-0155 §8-2 — 서식기만 옛 차례를 받는다
                for (proven_size_t q = d0; q < lx.diags.len; q++) {
                    low_diag_t *dq = &((low_diag_t *)lx.diags.data)[q];
                    if (!dq->file && (fi != 0 || g_diag_json)) dq->file = c->paths[fi];
                }
                proven_array_t tail = lx.diags;
                tail.data = (proven_byte_t *)lx.diags.data + d0 * sizeof(low_diag_t);
                tail.len = lx.diags.len - d0;
                if (c->want_fix) {
                    for (proven_size_t q = 0; q < tail.len; q++)
                        (void)proven_array_push(&u->fix_diags, PROVEN_ARRAY_GET(&tail, low_diag_t, q));
                } else {
                    dump_diags("surface diagnostics", &tail);
                }
                ok = false;
                // 내리지 못한 토큰 열을 파서에 넘기면 뒤따르는 진단은 전부 헛것이다 — 끝 토큰만 남긴다.
                if (lx.tokens.len > 1) {
                    low_token_t *tk = (low_token_t *)lx.tokens.data;
                    tk[0] = tk[lx.tokens.len - 1];
                    lx.tokens.len = 1;
                }
            }
        }
        low_parse_lenient(c->want_fmt);   // ★ RFC-0141 — 옮기는 도구는 옛 철자를 받아 새 철자로 낸다
        low_parse_result_t p2 = low_parse(u->nodes0, heap, &lx.tokens);
        if (fi != 0 || g_diag_json)   // ★ X-0064 — 위와 같다(가져온 파일의 파스 진단)
            for (proven_size_t q = 0; q < p2.diags.len; q++) {
                low_diag_t *dq = &((low_diag_t *)p2.diags.data)[q];
                if (!dq->file) dq->file = c->paths[fi];
            }
        if (c->want_fix) {
            for (proven_size_t q = 0; q < p2.diags.len; q++)
                (void)proven_array_push(&u->fix_diags, PROVEN_ARRAY_GET(&p2.diags, low_diag_t, q));
        } else {
            dump_diags("parse diagnostics", &p2.diags);
        }
        if (!p2.ok) ok = false;
        // ★★★ **이 파일에서 온 노드에 파일을 새긴다** (단계 V). 파일마다 줄이 1 부터 다시
        //   시작하므로, 줄만 실은 진단은 다중 파일 단위에서 **어느 파일인지 말하지 못한다.**
        for (proven_size_t q = 0; q < p2.nforms; q++) cst_stamp_file(p2.forms[q], c->paths[fi]);
        // ★★ W-20261209-1712 — 전에는 `nall < 4096` 에서 **말없이 멈췄다**: 4096 번째 뒤의 폼(가져온 파일 포함)이
        //   진단 하나 없이 사라졌고, op 8000 개 단위가 «check: ok» 로 4095 op 만 남겼다(2026-12-09 실측 — op 한도
        //   512 가 먼저 걸려 그때까지 안 보였다). 이제 모자라면 늘린다.
        if (nall + p2.nforms > nallcap) {
            proven_size_t nc = nallcap;
            while (nc < nall + p2.nforms) nc *= 2;
            proven_result_mem_mut_t g = heap.realloc_fn(heap.ctx, all, sizeof(low_cst_t *) * nallcap, sizeof(low_cst_t *) * nc, alignof(low_cst_t *));
            if (!proven_is_ok(g.err) || !g.value.ptr) { low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
            all = (low_cst_t **)g.value.ptr; nallcap = nc;
        }
        for (proven_size_t q = 0; q < p2.nforms; q++) all[nall++] = p2.forms[q];
        if (fi == 0) u->nforms0 = nall;   // ★ 첫 파일이 어디서 끝나는가 — 서식이 그것만 찍는다
        if (fi == 0) u->lex = lx;                 // --fmt 는 첫 파일의 토큰을 쓴다
        else { proven_array_destroy(&lx.diags); proven_array_destroy(&lx.tokens); }
        if (p2.forms && fi != 0) heap.free_fn(heap.ctx, p2.forms);
        proven_array_destroy(&p2.diags);
    }
    u->pr.forms = all; u->pr.nforms = nall; u->pr.diags = diags; u->pr.ok = ok;
    if (g_refs_on) low_refs_survey(&u->pr, true);
    return -1;
}

/* 표면의 철자를 안쪽 나무로 내린다 — 차례가 뜻이다 */
void unit_lower(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    {
        proven_size_t nd0 = u->pr.diags.len;
        // ★ `--fmt` 는 옛 모양을 새 모양으로 **옮겨** 찍는다(2026-09-28, 코드 검토 — 전엔 그대로 찍고 rc=0 이라
        //   공개 저장소의 사용자가 옮길 길이 없었다). 타입 없는 묶기는 알리고 실패로 끝난다.
        // ★ RFC-0155 §8-2 — 개수가 먼저인 사람의 차례(`array 4 u8`)를 뒤의 걸음이 읽는 안쪽 차례로. 옛 차례는 거절(서식기는 받는다).
        if (!low_order_lower(&u->pr, u->nodes0, heap, c->want_fmt ? 1 : 0)) u->pr.nforms = 0;
        if (c->want_fmt) { low_surface_lower(&u->pr, u->nodes0, heap);   // ★ RFC-0141 — 서식기도 안쪽 나무에서 값을 묶는다(찍는 것은 새 표면)
                        (void)low_rows_lower(&u->pr, u->nodes0, heap, true);   // ★ 2026-10-29 — 옛 줄의 나열을 새 철자로 옮겨 찍는다
                        low_decl_migrate(&u->pr, u->nodes0, heap); }
        else { low_surface_lower(&u->pr, u->nodes0, heap);
               if (!low_dyn_generate(&u->pr, u->nodes0, heap, &u->nforms0)) u->pr.nforms = 0;   // ★ RFC-0159 ⓐ — `object T` 의 열거 · 고르는 op 을 짓는다(거절하면 뒤는 헛것)
               // ★ RFC-0144 §6-2 — `matrix` 를 `array` · `subslice` 로. 뒤의 걸음(이름 붙은 결과 · 배열 결과 · 입력 배열의 계약)이
               //   옮겨 적힌 것을 본다. 거절했으면 뒤따르는 진단은 전부 헛것이라 폼을 비운다(표면 패스가 토큰을 비우는 것과 같다).
               if (!low_matrix_lower(&u->pr, u->nodes0, heap)) u->pr.nforms = 0;
               // ★ 2026-10-29 — 줄의 나열은 `lit slice (array t m) <줄>… .` 이다. 안쪽 꼴로 옮겨 적고 옛 철자는 거절한다.
               if (!low_rows_lower(&u->pr, u->nodes0, heap, false)) u->pr.nforms = 0;
       // ★ RFC-0141 — 새 표면(`be` 없음 · `use`/`keep` · 네 되풀이)을 안쪽 나무로
               low_def_require(&u->pr, u->nodes0, heap);         // ★ RFC-0132 §5.2 — 타입 선언은 `def` 로 시작한다
               low_enum_layout(&u->pr, u->nodes0, heap);         // ★ RFC-0150 §8-31 — 열거의 `layout uN .` 은 갈래가 아니라 폭이다
               low_call_host_strip(&u->pr, u->nodes0, heap);     // ★ RFC-0127 ⓒ — 권한 잎은 `call_builtin` 뒤에서만
               low_local_lift(&u->pr, u->nodes0, heap, &u->nforms0);  // ★ RFC-0121 — 몸 안의 fn/proc 을 `<바깥>::<로컬>` 로 끌어올린다
               low_par_calls(&u->pr, u->nodes0, heap, &u->nforms0);   // ★ RFC-0163 — 나눔의 부름
               low_pardo_flatten(&u->pr, u->nodes0, heap);         // ★ RFC-0171 — `parallel do` 를 펴고 갈래에 표시를 남긴다
               low_decl_order(&u->pr, u->nodes0, heap, true);   // 옛 모양·타입 생략은 거절(한 단계 전환)
               if (!low_dyn_rewrite(&u->pr, u->nodes0, heap)) u->pr.nforms = 0;   // ★ RFC-0159 ⓑ — `object T` · `object T v` · `dyn x. m.` 을 옮겨 적는다
               low_bind_else_expand(&u->pr, u->nodes0, heap);
               low_lit_elem_alias(&u->pr); }   // ★ RFC-0135 S1 — 바인딩 `else` 를 숨은 임시 · guard · 꺼내기로
        if (u->pr.diags.len > nd0) {
            proven_array_t tail = u->pr.diags;
            tail.data = (proven_byte_t *)u->pr.diags.data + nd0 * sizeof(low_diag_t);
            tail.len = u->pr.diags.len - nd0;
            if (c->want_fix) {
                for (proven_size_t q = 0; q < tail.len; q++)
                    (void)proven_array_push(&u->fix_diags, PROVEN_ARRAY_GET(&tail, low_diag_t, q));
            } else {
                dump_diags("parse diagnostics", &tail);
            }
        }
    }
    low_check_set_flat(c->want_flat);
    if (!c->want_flat) {
        proven_size_t nested = 0, gave_up = 0;
        low_nest_set_report_limit(u->nforms0);   // ★ 보고는 이 파일의 것이다
        low_nest(&u->pr, u->nodes0, heap, &nested, &gave_up);
        // ★ 계측기는 **명시적으로 물었을 때만** 말한다. 처음엔 늘 stderr 에 찍었고,
        //   그 한 줄이 골든의 출력 비교 **114개를 깨뜨렸다** — 도구가 멀쩡한데
        //   **계측기가 측정을 망쳤다.** 하마터면 "소비자가 나무를 못 견딘다" 고 오진할 뻔했다.
        // ★★★ **단형화** — 나무가 선 **다음**에 온다(호출 자리를 나무에서 찾는다).
        //   RFC-0021: 제네릭 = comptime 타입 파라미터. 호출마다 구체 op 을 만든다.
        // ★ **서식 경로에서는 단형화하지 않는다** — `--fmt` 은 **원본**을 찍어야 한다.
        //   인스턴스 이름(`twice#rect`)의 `#` 은 렉서가 못 읽는다: 찍으면 **다시 못 읽는다.**
        //   (def-해시 대조가 즉시 잡았다 — 서식기가 **뜻을 바꿨다**.)
        if (!c->want_fmt) {
            proven_size_t ninst = 0, nsub = 0;
            // ★★★★ RFC-0112 D8 — 객체마다 고른 얼로케이터를 먼저 채운다. 단형화는 **다 채워진** 호출을 본다.
            proven_size_t nd_before = u->pr.diags.len;
            low_using(&u->pr, u->nodes0, heap);
            if (g_refs_on) low_refs_survey(&u->pr, false);
            low_mono(&u->pr, u->nodes0, heap, &ninst, &nsub);
            if (ninst) low_lit_elem_alias(&u->pr);   // 찍은 사본의 타입 인자가 별칭이었으면
            // ★ W-20261116-1135 (RFC-0144 §8-4) — 찍은 사본의 입력 `array T <수>` 도 슬라이스 + 진입 계약이 된다(틀에서는 개수가 아직 이름이라 바꿔 적지 못했다)
            if (ninst) low_using_arrays(&u->pr, u->nodes0, heap);
            // ★ 파스 뒤에 붙은 진단(using · 단형화)도 **찍는다** — 전엔 `E-MONO-FIXPOINT` 가 여기서 쌓이고
            //   화면에는 안 나왔다(종료 코드만 1). 조용한 거절은 거절이 아니다.
            if (u->pr.diags.len > nd_before) {
                proven_array_t tail = u->pr.diags;
                tail.data = (proven_byte_t *)u->pr.diags.data + nd_before * sizeof(low_diag_t);
                tail.len = u->pr.diags.len - nd_before;
                dump_diags("unit diagnostics", &tail);
            }
            if (c->want_nest && ninst)
                low_fpf(low_stderr(), "mono: {} instance(s) from {} call site(s) — the back end never "
                                "sees a generic (RFC-0021)\n", PROVEN_ARG((size_t)((size_t)ninst)), PROVEN_ARG((size_t)((size_t)nsub)));
        }
        if (c->want_nest) {
            char why[512]; low_nest_report(why, sizeof why);
            low_fpf(low_stderr(), "nest: {} form(s) bracketed, {} region(s) left flat"
                            "{}{}\n  (a wrong tree is worse than no tree — this list shrinking IS the progress)\n",
                    PROVEN_ARG((size_t)((size_t)nested)), PROVEN_ARG((size_t)((size_t)gave_up)), proven_arg_cstr(why[0] ? " — blame: " : ""), proven_arg_cstr(why));
        }
    } else if (!c->want_fmt) {
        low_using_arrays(&u->pr, u->nodes0, heap);   // ★ 입력의 `array T N` 은 평면 모드에서도 슬라이스 + 진입 계약이 된다
        low_flat_drop_uncalled(&u->pr);           // ★ RFC-0152 §8-10 — 부르지 않는 제네릭 틀은 나무 모드처럼 검사기에 닿지 않는다
    }

    // ★ RFC-0135 S1 — 바인딩 `else` 의 숨은 임시에 타입(option/result)을 채운다. 단형화 뒤라 부르는 op 의 출력이 구체다.
    //   `--flat` 도 여기를 지난다(나무 · 단형화는 건너뛰어도 이 풀이는 필요하다).
    if (!c->want_fmt) {
        proven_size_t nd_be = u->pr.diags.len;
        low_bind_else(&u->pr, u->nodes0, heap);
        if (u->pr.diags.len > nd_be) {
            proven_array_t tail = u->pr.diags;
            tail.data = (proven_byte_t *)u->pr.diags.data + nd_be * sizeof(low_diag_t);
            tail.len = u->pr.diags.len - nd_be;
            dump_diags("unit diagnostics", &tail);
        }
    }
}

/* --doc */
static int mode_doc(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    const proven_u8str_view_t src = { .ptr = u->bufs[0], .size = u->lens[0] };   // 첫 파일의 글
    int rc = 0;
    low_doc_prepare(&u->pr, heap);                    // 검사는 번역하는 꼴에서(올리기 전)
    (void)low_order_lower(&u->pr, u->nodes0, heap, 2);   // ★ RFC-0155 §8-2 — 문서에 찍는 타입은 사람의 차례(개수가 먼저)
    if (c->doc_out) {
        int n = low_doc_write(&u->pr, src, heap, c->doc_out);
        if (n < 0) low_fpf(low_stderr(), "lowdoc: write failed under '{}'\n", proven_arg_cstr(c->doc_out));
        else low_fpf(low_stderr(), "lowdoc: wrote {} op(s) → {}/<module>.md + {}/llms.txt\n", PROVEN_ARG((int)(n)), proven_arg_cstr(c->doc_out), proven_arg_cstr(c->doc_out));
    } else {
        (void)low_doc(&u->pr, src, heap);
    }
    low_doc_release();
    return rc;
}

/* --fmt */
static int mode_fmt(unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    int rc = 0;
    // ★★★ **서식은 파일을 찍는다 — 컴파일 단위가 아니다.**
    //   의존을 진짜로 링크하기 시작하자(RFC-0032) 서식기가 **의존 모듈까지 같이 찍었다.**
    //   그러면 그 출력에는 `use …` 와 **그 모듈의 본문이 둘 다** 있고, 다시 읽으면
    //   의존이 **두 번** 들어온다 — 그리고 그것을 **서식 오라클이 즉시 고발했다**
    //   ("서식이 뜻을 바꿨다"). 파일에 있던 것만 찍는다.
    low_parse_result_t p0 = u->pr;
    p0.nforms = u->nforms0;
    {
        // ★ RFC-0142 — 서식기는 «호출마다 괄호» 로 찍는다. 그 글을 받아 새 표면으로 올려 낸다(괄호를 벗기고 닫는 점을 찍는다).
        // ★ W-20261113-1122 — 서식기의 출력을 proven 메모리 통로로 받는다(전엔 fd 1 을 tmpfile 로 바꿔치기하고 다시 읽었다).
        low_out_t *cap_ = low_out_mem();
        if (!cap_) { low_fpf(low_stderr(), "lowentc: cannot open a scratch buffer for --fmt\n"); return 1; }
        low_out_t *prev_ = low_stdout_redirect(cap_);
        (void)low_order_lower(&p0, u->nodes0, heap, 2);   // ★ RFC-0155 §8-2 — 찍는 것은 사람의 차례(개수가 먼저)
        low_cst_fmt(&p0);
        (void)low_stdout_redirect(prev_);
        if (low_out_failed(cap_)) { (void)low_out_close(cap_); low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
        proven_u8str_view_t cv_ = low_out_mem_view(cap_);
        char *fbuf = (char *)low_alloc(cv_.size + 1);
        if (!fbuf) { (void)low_out_close(cap_); low_fpf(low_stderr(), "lowentc: out of memory\n"); return 1; }
        memcpy(fbuf, cv_.ptr, cv_.size); fbuf[cv_.size] = 0;
        size_t got = cv_.size;
        (void)low_out_close(cap_);
        if (getenv("LOW_FMT_RAW")) { low_write(low_stdout(), fbuf, got); low_free(fbuf); return 0; }   /* 디버그 — 올리기 전의 글 */
        if (!low_closer_raise_text(heap, fbuf, got, low_stdout())) {
            low_fpf(low_stderr(), "lowentc: --fmt could not print this file in the one-closer surface (RFC-0142) — nothing was written\n");
            low_free(fbuf);
            return 1;
        }
        low_free(fbuf);
    }
    return rc;
}

/* --zones */
static int mode_zones(unit_t *u) {
    int rc = 0;
    // ★★★ **안전지대 경계** (RFC-0065 §5) — 최상위 선언마다 이름·시작 줄·끝 줄.
    //   `--ops` 가 op 의 **모양**을 말하듯, `--zones` 는 각 선언의 **경계**를 말한다.
    //   에디터·AI 가 파일을 **파싱하지 않고** 의미 단위로 자를 수 있다.
    for (proven_size_t i = 0; i < u->pr.nforms; i++) {
        const low_cst_t *f = u->pr.forms[i];
        if (f->kind != LOW_CST_FORM || f->nkids < 2 || f->kids[0]->kind != LOW_CST_ATOM) continue;
        low_kw_t kw = f->kids[0]->tok.kw;
        const char *what = kw == LOW_KW_MODULE ? "module" : kw == LOW_KW_STRUCT ? "struct"
                         : kw == LOW_KW_ENUM ? "enum" : kw == LOW_KW_FN ? "fn"
                         : kw == LOW_KW_PROC ? "proc" : kw == LOW_KW_ACTOR ? "actor"
                         : kw == LOW_KW_TRAIT ? "trait" : NULL;
        if (!what) continue;
        proven_u32 start = f->kids[0]->tok.line;
        // ★ 끝 = **다음 최상위 선언의 시작 직전 줄**. 그것이 안전지대의 정의다 —
        //   열-0 규칙이 보장하는 바로 그 경계다(RFC-0065). form 내부 토큰 줄에 안 기댄다
        //   (정규화가 그 줄 정보를 지울 수 있다 — 경계는 **표면의 성질**이지 나무의 것이 아니다).
        proven_u32 end = start;
        for (proven_size_t j = i + 1; j < u->pr.nforms; j++) {
            const low_cst_t *g = u->pr.forms[j];
            if (g->kind != LOW_CST_FORM || !g->nkids || g->kids[0]->kind != LOW_CST_ATOM) continue;
            low_kw_t gk = g->kids[0]->tok.kw;
            if (gk == LOW_KW_MODULE || gk == LOW_KW_STRUCT || gk == LOW_KW_ENUM ||
                gk == LOW_KW_FN || gk == LOW_KW_PROC || gk == LOW_KW_ACTOR ||
                gk == LOW_KW_TRAIT) {
                end = g->kids[0]->tok.line > start ? g->kids[0]->tok.line - 1 : start;
                break;
            }
        }
        const low_cst_t *nm = (f->kids[1]->kind == LOW_CST_ATOM) ? f->kids[1] : NULL;
        low_pf("{} {} {} {}\n", proven_arg_cstr(what),
               low_sv(nm ? (const char *)nm->tok.lex.ptr : "?", nm ? (int)nm->tok.lex.size : 1),
               PROVEN_ARG((unsigned)(start)), PROVEN_ARG((unsigned)(end)));
    }
    return rc;
}

/* --absorbs */
static int mode_absorbs(unit_t *u) {
    int rc = 0;
    // ★★★★★ RFC-0120 §5.2-12 — **어디서 흡수가 일어났나**를 도구가 말한다.
    //   못 보는 구역을 숨기지 않는 것이 이 기능의 전부다: 한 줄에 하나, 자리와 근거까지.
    //   ☞ `--why-slow` 와 같은 규율이다 — 도구가 아는 것을 사람이 소스를 뒤져 다시 알아내게 하지 않는다.
    int nab = 0;
    for (proven_size_t fi = 0; fi < u->pr.nforms; fi++) {
        const low_cst_t *f = u->pr.forms[fi];
        if (!f || f->kind != LOW_CST_FORM || f->nkids < 3) continue;
        const low_cst_t *nm = NULL; proven_u8str_view_t kind = { 0 }, bound = { 0 }, ref = { 0 }, why = { 0 };
        for (proven_size_t k = 0; k + 1 < f->nkids; k++) {
            const low_cst_t *a = f->kids[k];
            if (!a || a->kind != LOW_CST_ATOM) continue;
            if (a->tok.kw == LOW_KW_PROC || a->tok.kw == LOW_KW_FN) {
                if (!nm && f->kids[k + 1]->kind == LOW_CST_ATOM) nm = f->kids[k + 1];
            } else if ((a->tok.lex.size == 7 && memcmp(a->tok.lex.ptr, "absorbs", 7) == 0) && k + 2 < f->nkids) {
                kind = f->kids[k + 1]->tok.lex; bound = f->kids[k + 2]->tok.lex;
            } else if ((a->tok.lex.size == 9 && memcmp(a->tok.lex.ptr, "reference", 9) == 0)) {
                ref = low_tok_body(&f->kids[k + 1]->tok);
            } else if ((a->tok.lex.size == 3 && memcmp(a->tok.lex.ptr, "why", 3) == 0)) {
                why = low_tok_body(&f->kids[k + 1]->tok);
            }
        }
        if (!kind.size) continue;
        nab++;
        low_pf("  {:<24}  absorbs {} as `{}`  ref={}  line {}\n",
               low_sv(nm ? (const char *)nm->tok.lex.ptr : "?", nm ? (int)nm->tok.lex.size : 1),
               low_sv((const char *)kind.ptr, (int)kind.size),
               low_sv((const char *)bound.ptr, (int)bound.size),
               low_sv(ref.size ? (const char *)ref.ptr : "-", ref.size ? (int)ref.size : 1),
               PROVEN_ARG((unsigned)(f->line)));
        if (why.size) low_pf("      why: {}\n", low_sv((const char *)why.ptr, (int)why.size));
    }
    low_pf("absorbs: {} op(s) stop `unsafe` here\n", PROVEN_ARG((int)(nab)));
    rc = 0;
    return rc;
}

/* --refs */
static int mode_refs(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    int rc = 0;
    (void)low_check(heap, &u->pr);   // 타입 검사기가 읽는 표(재해석 자리 · 열거)를 이 걸음이 채운다
    low_typecheck_result_t tr = low_typecheck(heap, &u->pr);
    if (!u->pr.ok || !tr.ok) {   // 못 읽은 단위의 지도는 내지 않는다 — «안 쓴다» 로 읽힌다
        dump_diags("type diagnostics", &tr.diags);
        low_fpf(low_stderr(), "refs: this unit does not type-check, so its uses cannot be listed\n");
        rc = 2;
    } else rc = low_refs_print(strcmp(c->refs_what, "--all") == 0 ? NULL : c->refs_what, low_stdout());
    return rc;
}

/* --fix — 확실한 편집을 글에 적용하고 다시 읽게 한다(u->again). 실패하면 false. */
static bool check_fix(cli_t *c, unit_t *u, const proven_array_t *const found[4]) {
    const char *path = c->paths[0];
    for (int k = 0; k < 4; k++)
        for (proven_size_t q = 0; q < found[k]->len; q++) (void)proven_array_push(&u->fix_diags, PROVEN_ARRAY_GET(found[k], low_diag_t, q));
    low_fix_result_t fr = low_fix_apply((const char *)u->bufs[0], u->lens[0], (const low_diag_t *)u->fix_diags.data, u->fix_diags.len,
                                        path, c->want_dry_run, low_stderr());
    if (fr.oom) { low_fpf(low_stderr(), "lowentc: out of memory applying --fix\n"); return false; }
    if (!c->want_dry_run && fr.applied > 0 && fr.out && u->fix_pass < 8) {
        // 사용자의 소스다 — 곁에 다 쓴 다음 이름을 바꾼다(쓰다 실패하면 원본이 그대로다). 심볼릭 링크면 가리키는 파일을 바꾼다.
        char real[4096]; struct stat fst;
        if (!realpath(path, real) || stat(real, &fst) != 0 || !low_write_whole(real, fr.out, fr.out_len, fst.st_mode & 07777)) {
            low_fpf(low_stderr(), "lowentc: --fix failed writing '{}'\n", proven_arg_cstr(path));
            low_free(fr.out);
            return false;
        }
        low_fpf(low_stderr(), "fix: applied {} edit(s) to {} (skipped overlap {}, guess {})\n", PROVEN_ARG((size_t)fr.applied), proven_arg_cstr(path),
                PROVEN_ARG((size_t)fr.skipped_overlap), PROVEN_ARG((size_t)fr.skipped_guess));
        low_free(u->bufs[0]);
        u->bufs[0] = (proven_byte_t *)fr.out; u->lens[0] = fr.out_len;
        u->fix_pass++; u->again = true;
        return true;
    }
    if (c->want_dry_run)
        low_fpf(low_stderr(), "fix (dry-run): {} certain edit(s) for {} (skipped overlap {}, guess {})\n", PROVEN_ARG((size_t)fr.applied),
                proven_arg_cstr(path), PROVEN_ARG((size_t)fr.skipped_overlap), PROVEN_ARG((size_t)fr.skipped_guess));
    else if (fr.skipped_overlap > 0 || fr.skipped_guess > 0)
        low_fpf(low_stderr(), "fix: 0 edit(s) applied to {} (skipped overlap {}, guess {})\n", proven_arg_cstr(path),
                PROVEN_ARG((size_t)fr.skipped_overlap), PROVEN_ARG((size_t)fr.skipped_guess));
    if (fr.out) low_free(fr.out);
    dump_diags("diagnostics", &u->fix_diags);
    return true;
}

/* --check · --fix */
static int mode_check(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    const char *path = c->paths[0];
    int rc = 0;
    feed_absorb_allow(path);
    low_check_result_t cr = low_check(heap, &u->pr);
    low_typecheck_result_t tr = low_typecheck(heap, &u->pr);
    low_contract_result_t kr = low_contract(heap, &u->pr);
    low_region_result_t rr = low_region(heap, &u->pr);
    if (c->want_fix) {
        const bool fixed = check_fix(c, u, (const proven_array_t *const[]){ &cr.diags, &tr.diags, &kr.diags, &rr.diags });
        if (!fixed || u->again) {
            proven_array_destroy(&cr.diags); proven_array_destroy(&tr.diags); proven_array_destroy(&kr.diags); proven_array_destroy(&rr.diags);
            return fixed ? 0 : 1;
        }
    } else {
        dump_diags("effect diagnostics", &cr.diags);
        dump_diags("type diagnostics", &tr.diags);
        dump_diags("contract diagnostics", &kr.diags);
        dump_diags("region diagnostics", &rr.diags);
    }
    // ★★★ **파싱조차 못 한 프로그램에 초록불을 주고 있었다.**
    //   `if c . return 1 .` 은 E-STMT-NODO(파스 **오류**)를 인쇄한 다음
    //   `== check: ok ==` 와 **종료코드 0** 을 냈다. 도구가 자기가 못 읽은 것을
    //   "검사했다" 고 말한 것이다 — 이 언어가 금지하는 거짓말의 가장 순수한 형태다.
    //   렉스/파스 진단은 **모든 뒤 단계의 전제**다. 그것이 깨지면 뒤의 초록불은 무의미하다.
    bool ok = cr.ok && tr.ok && kr.ok && rr.ok && u->pr.ok;

    // ★ 정직성: --check 는 **타입·effect·계약·영역**을 본다. 그것이 초록불이어도
    //   op 이 **낮아지지 않으면 실행되지 않는다**(S5 코어 밖). 지금까지 --check 는
    //   그것을 말하지 않았다 — 도구가 검사한 것보다 **많이 주장하고 있었다.**
    //   이 언어가 금지하는 바로 그것이다. 이제 말한다.
    if (ok) {
        low_ir_set_author_warnings(true);          // ★ 저자를 향한 경고는 `--check` 에서 켠다
        if (c->stack_report) low_pf("pool-report: op · values made on the deepest path before a reclaim / pool (RFC-0150 §8-11)\n");
        low_ir_t ir2 = low_ir_build(heap, &u->pr);
        low_ir_set_author_warnings(false);
        proven_size_t nlow = 0;
        for (proven_size_t i = 0; i < ir2.ndefs; i++) if (!ir2.defs[i].lowered) nlow++;
        // ★★ IR 이 **단위 자체를 거절했다면**(E-IR-LIMIT — op 이 너무 많다) --check 는
        //   초록불일 수 없다. 그런데 그랬다: 앞의 256 개가 멀쩡히 낮아지고 나머지는 그냥
        //   **사라지므로** nlow == 0 이 되고, 거절 진단이 **한 번도 인쇄되지 않았다.**
        //   도구가 내부적으로 거절해 놓고 "ok" 라고 말했다 — 검사한 것보다 **많이 주장했다.**
        //   ★ 단 **단위 거절(E-IR-LIMIT)만** 이다. E-IR-UNSUP 은 "도구가 아직 못 한다" 이지
        //     "네 프로그램이 틀렸다" 가 아니다 — 그것까지 오류로 만들면 **오진**이 된다(교훈 5).
        // ★★ 규칙을 **정직하게 일반화한다**: `E-IR-UNSUP` 만이 "도구가 아직 못 한다" 이고,
        //   나머지 IR 오류는 전부 **프로그램이 틀렸다** 이다 ⇒ --check 는 초록불일 수 없다.
        //   ★ 전엔 `E-IR-LIMIT` 하나만 거절 신호로 봤다. 그래서 `E-FIELD-MARK`(구조체 필드의
        //     모르는 표기) 같은 새 오류가 나면 IR 은 거절하는데 `--check` 는 **ok 라고 말했다.**
        //     예외 목록을 손으로 유지하는 검사는 **반드시 뒤처진다.**
        bool refused = false;
        for (proven_size_t i = 0; i < ir2.diags.len; i++) {
            const low_diag_t *d2 = PROVEN_ARRAY_GET(&ir2.diags, low_diag_t, i);
            if (d2->sev == LOW_SEV_ERROR && strcmp(d2->code, "E-IR-UNSUP") != 0) refused = true;
        }
        if (refused) {
            dump_diags("lowering diagnostics", &ir2.diags);
            low_pf("   ^ the tool REFUSED this compilation unit. `--check` cannot be green on a "
                   "unit the compiler will not take.\n");
            ok = false;
        } else if (nlow) {
            // ★ 두 가지를 **가른다** — 이 구분이 중요하다:
            //   E-IR-UNDEF  = 이름이 없다 → **프로그램이 틀렸다.** 오류다.
            //   그 밖(UNSUP) = 구현이 아직 못 한다 → **주의**다. 프로그램은 옳을 수 있다.
            bool undef = false;
            for (proven_size_t i = 0; i < ir2.diags.len; i++)
                if (strcmp(PROVEN_ARRAY_GET(&ir2.diags, low_diag_t, i)->code, "E-IR-UNDEF") == 0)
                    undef = true;
            dump_diags("lowering diagnostics", &ir2.diags);
            if (undef) {
                low_pf("   ^ an undefined name is not a missing feature — the program is wrong.\n");
                ok = false;
            } else {
                low_pf("   note: {} op(s) pass every static check but CANNOT be lowered "
                       "(outside the S5 core) — they will not run. `--ir` names them.\n", PROVEN_ARG((size_t)(nlow)));
            }
        } else {
            // ★★★ **낮춤의 «주의» 도 `--check` 가 보여 준다** (2026-09-07).
            //   여기까지 오면 거절도 없고 못 낮춘 op 도 없다 — 그런데 그때 **경고는
            //   한 줄도 안 보였다.** `W-CONTRACT-IGNORED`(진입 계약이 못 세우는 절)가
            //   `--ir` 에서만 보이면, 그 경고가 향하는 사람은 **못 본다**: 저자는 보통
            //   `--check` 를 부른다.
            //   ☞ *경고는 그것을 읽어야 할 사람의 눈앞에 나와야 한다. 안 보이는 경고는 없는 것이다.*
            proven_size_t nwarn = 0;
            for (proven_size_t i = 0; i < ir2.diags.len; i++)
                if (PROVEN_ARRAY_GET(&ir2.diags, low_diag_t, i)->sev == LOW_SEV_WARNING) nwarn++;
            if (nwarn) dump_diags("lowering diagnostics", &ir2.diags);
        }
        low_ir_free(heap, &ir2);
    }
    low_pf("== check: {} ==\n", proven_arg_cstr(ok ? "ok" : "violations"));
    // ★ JSON 모드에서는 **판정도 한 줄**로 낸다. 진단만 기계가 읽고 결론은 산문에서
    //   긁어야 한다면 절반만 구조화한 것이다 — 그 절반이 도구를 깨뜨린다.
    if (g_diag_json)
        low_fpf(low_stderr(), "{{\"result\":\"{}\",\"exit\":{}}}\n", proven_arg_cstr(ok ? "ok" : "violations"), PROVEN_ARG((int)(ok ? 0 : 1)));
    rc = ok ? 0 : 1;
    proven_array_destroy(&cr.diags);
    proven_array_destroy(&tr.diags);
    proven_array_destroy(&kr.diags);
    proven_array_destroy(&rr.diags);
    return rc;
}

/* 시킨 것 하나에 답한다. 둘 이상을 시키면 이 차례에서 앞의 것이 이긴다. */
int unit_answer(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    if (c->want_doc) return mode_doc(c, u);
    if (c->want_fmt) return mode_fmt(u);
    if (c->want_zones) return mode_zones(u);
    if (c->want_absorbs) return mode_absorbs(u);
    if (c->want_cst) { low_cst_dump(&u->pr); return 0; }
    if (c->want_emitproof || c->want_emitledger || c->want_review || c->want_emitrvsdg) {
        low_ir_t ir = low_ir_build(heap, &u->pr);
        int n = 0;
        if (c->want_emitproof) n = low_ir_emit_proof(&ir, low_stdout());
        else if (c->want_emitledger) n = low_ir_emit_ledger(&u->pr, &ir, low_stdout());
        else if (c->want_review) n = low_ir_emit_review(&u->pr, &ir, low_stdout());
        else {
            low_rv_unit_t *rv = low_rv_build(heap, &ir);
            if (rv) { low_rv_optimize(heap, rv); low_rv_emit_dump(rv, low_stdout()); low_rv_free(heap, rv); }
        }
        const int rc = (n >= 0 && ir.ok) ? 0 : 1;
        low_ir_free(heap, &ir);
        return rc;
    }
    if (c->want_ir || c->want_emitc || c->run_op || c->run_batch || c->want_test || c->want_ops) return mode_ir(c, u);
    if (c->want_emitevents) { low_region_set_emit_events(true); return low_region(heap, &u->pr).ok ? 0 : 1; }
    if (g_refs_on) return mode_refs(c, u);
    if (c->want_check) return mode_check(c, u);
    low_fpf(low_stderr(),
            "{}: say what you want done — there is no default mode any more.\n"
            "  the old tree-walking interpreter (and the second, undocumented language it ran)\n"
            "  has been deleted: THE LANGUAGE IS ONE. use --check / --run OP / --ir / --test / --doc.\n\n",
            proven_arg_cstr(c->argv[0]));
    print_usage(low_stderr(), c->argv[0]);   // 무엇을 잘못했는지 말했으면, 무엇이 가능한지도 말한다
    return 2;
}
