#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
// main.c — lowentc 의 차례: 명령줄 → 파일 → 나무 → 답. 단계마다 파일이 하나씩 있다(main_priv.h).
#include "main_priv.h"

static int lex_only(const char *path) {   // `--lex <파일>` — 그 파일 하나의 토큰만. 글자만 보는 도구(편집기 · 옮김 스크립트)가 쓴다.
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(path, &b, &n)) { low_fpf(low_stderr(), "lowentc: cannot read '{}'\n", proven_arg_cstr(path)); return 1; }
    low_lex_result_t lx = low_lex(lw_heap(), (proven_u8str_view_t){ .ptr = b, .size = n });
    dump_tokens(&lx);
    return 0;
}

static void unit_open(const cli_t *c, unit_t *u) {
    proven_size_t total = 0;
    for (int i = 0; i < c->npaths; i++) total += u->lens[i];
    u->fix_diags = PROVEN_ARRAY_INIT(lw_heap(), low_diag_t, 8).value;
    u->node_arena = (low_arena_t){ .first = total * 64 + ((proven_size_t)1u << 20) };
    u->nodes0 = low_arena_allocator(&u->node_arena);
    u->lex = (low_lex_result_t){ 0 }; u->pr = (low_parse_result_t){ 0 }; u->nforms0 = 0; u->again = false;
}
static void unit_close(unit_t *u) {   // 글(bufs)은 남긴다 — 다시 읽을 수 있다
    const proven_allocator_t heap = lw_heap();
    if (u->pr.forms) heap.free_fn(heap.ctx, u->pr.forms);
    proven_array_destroy(&u->pr.diags);
    proven_array_destroy(&u->fix_diags);
    low_arena_free(&u->node_arena);
    proven_array_destroy(&u->lex.tokens);
    proven_array_destroy(&u->lex.diags);
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--lex") == 0) return lex_only(argv[2]);
    atexit(low_hwm_dump);                    // 고정 표의 최고수위 — `LOW_HWM=1` 일 때만 찍는다
    low_ir_set_include_reader(inc_reader);   // RFC-0015 §6.4 — `include_text` 는 앞단이 읽는다(폴더 · 잠금 파일)
    static cli_t c; static unit_t u;
    int rc = cli_subcommand(&c, &argc, &argv);
    if (rc < 0) { c.argc = argc; c.argv = argv; rc = cli_options(&c, argc, argv); }
    if (rc < 0) rc = cli_refuse(&c, argv);
    if (rc < 0) rc = unit_read(&c, &u);
    if (rc < 0) rc = unit_manifest(&c, &u);
    if (rc < 0) rc = unit_deps(&c, &u);
    if (rc >= 0) return rc;
    unit_library_files(&c);
    do {
        unit_open(&c, &u);
        rc = unit_parse(&c, &u);
        if (rc >= 0) return rc;
        unit_lower(&c, &u);
        rc = unit_answer(&c, &u);
        if (!u.again && (u.lex.diags.len || u.pr.diags.len || !u.pr.ok) && rc != 2) rc = 1;   // 파스 오류는 `pr.ok` 에만 남는다
        unit_close(&u);
    } while (u.again);
    low_free(u.bufs[0]);
    return rc;
}
