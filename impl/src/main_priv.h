#ifndef LOW_MAIN_PRIV_H
#define LOW_MAIN_PRIV_H
/* main_priv.h — 명령줄 도구(main*.c)가 함께 쓰는 것. lowtest 에는 들어가지 않는다. */
#include "low_hwm.h"
#include "low_fmt.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include "proven/heap.h"
#include "low_mem.h"
#include "low_rvsdg.h"
#define lw_heap low_heap
#include "proven/arena.h"
#include "proven/version.h"
#include "proven/float_parse.h"
#include <errno.h>
#include "low_lex.h"
#include "low_repair.h"
#include "low_cst.h"
#include "low_closer.h"
#include "low_blake3.h"
#include "low_check.h"
#include "low_typecheck.h"
#include "low_contract.h"
#include "low_region.h"
#include "low_doc.h"
#include "low_version.h"
#include "low_ir.h"
#include "low_cbe.h"
#include "low_kind.h"
#include "low_pkg.h"
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>

#define MAX_DEPS_PER_FILE 32
#define LOW_STD_CAP 1024

typedef struct { char name[64]; char path[512]; bool tool; } std_mod_t;
typedef enum { USE_STD, USE_MANIFEST, USE_SIBLING, USE_PATH, USE_NONE, USE_ERR } use_kind_t;
typedef struct {
    char mirror[8][256]; int nmirror;
    char policy[24];
} low_cfg_t;

extern low_cfg_t g_cli_cfg;

/* main_run.c — 다른 도구를 돌린다(셸 없이). 할당이 실패하면 말하고 멈춘다. */
typedef struct { char **v; proven_size_t n, cap; } low_argv_t;
enum { LOW_RUN_NOOUT = 1, LOW_RUN_NOERR = 2, LOW_RUN_MERGE = 4, LOW_RUN_QUIET = 3 };   // 출력 · 오류를 버린다 · 오류를 출력에 합친다
void low_argv_add(low_argv_t *a, const char *s);
void low_argv_addn(low_argv_t *a, const char *s, size_t n);
void low_argv_addv(low_argv_t *a, const char *const *v);      // NULL 로 끝나는 표
void low_argv_join(low_argv_t *a, const low_argv_t *b);
void low_argv_words(low_argv_t *a, const char *s);
bool low_argv_has(const low_argv_t *a, const char *s);
const char *low_argv_opt(const low_argv_t *a, const char *s);
void low_argv_free(low_argv_t *a);
pid_t low_run_start(const low_argv_t *a, const char *out, unsigned how);
int low_run_wait(pid_t pid);
int low_run(const low_argv_t *a, const char *out, unsigned how);
int low_run_read(const low_argv_t *a, unsigned how, char **text);
/* 경로 · 이름 · 설정값을 칸에 담는다. 다 못 담으면 잘린 것을 쓰지 않고 말하고 멈춘다(종료 2) — 잘린 경로는 **다른 파일**이고, 잘린 설정은 없는 것과 같다. */
[[noreturn]] void low_put_long(const char *text, size_t cap);
#define low_put(buf, cap, ...) ((size_t)low_bfmt(buf, cap, __VA_ARGS__) < (size_t)(cap) ? (void)0 : low_put_long((const char *)(buf), cap))
bool low_write_whole(const char *path, const void *p, size_t n, mode_t mode);
bool low_copy_file(const char *from, const char *to, mode_t mode);
bool low_cache_dir(const char *sub, char *out, size_t cap);
#define LOW_ARGV(...) ((const char *const[]){ __VA_ARGS__, NULL })
static inline bool file_exists(const char *p) { return low_file_readable(p); }

#define MAX_FILES 64   // W-20261227-1943 — 32 는 `apps/lowget` 이 표준 모듈 하나를 더 쓰자 넘쳤다. 큰 것은 경로 표(64 × 512 B)뿐이다

typedef struct {
    proven_i64    ints[64];  proven_size_t nints;       // 적힌 수의 비트 그대로
    low_ir_arg_t  shaped[LOW_HDR_MAXP]; proven_size_t nshaped; bool any_bracket;   // 모양을 아는 인자 · 수가 아닌 것이 하나라도 있었나
    const char  **raw; proven_size_t nraw, raw_cap;     // `--run main` 의 프로그램 인자 — 몇 개든 받는다(전엔 64 개에서 조용히 끊겼다)
} run_args_t;

/* 명령줄이 시킨 것. 모두 0 으로 시작한다. */
typedef struct {
    int argc; char **argv;       // 짧은 이름을 푼 뒤의 명령줄
    const char *refs_what;   // RFC-0174 — 이름이 쓰이는 자리
    bool want_tokens, want_cst, want_fmt, want_check, want_doc,
         want_ir, want_emitc, want_fix, want_dry_run;
    const char *paths[MAX_FILES]; int npaths;
    bool want_lock_write, want_why, want_emith, want_emitld, want_kinds, want_gir, want_irkey, gir_program, want_cfg, want_live, want_struct;
    bool want_emitdb;
    bool want_emitproof;
    bool want_emitledger;
    bool want_review;
    bool want_emitrvsdg;
    bool want_emitevents;
    const char *doc_out, *run_op;
    bool run_batch;       // ★ `--run-batch` — 표준 입력의 줄마다 `--run` 한 번(RFC-0146)
    double batch_limit_s;     //   한 줄의 시간 한도(초) — 0 이면 없다
    bool run_unchecked;   // ★ `--unchecked` — 거절당한 단위를 일부러 돌린다(오라클 픽스처)
    bool run_refused;     // ★ 검사가 거절했다 — 돌리지 않는다
    bool want_test, want_ops, want_nest, want_flat;
    bool want_absorbs;
    bool want_zones;
    bool want_erasure;   // RFC-0053 §8-9 — def 마다의 지우기 계수
    run_args_t ra;   // `--run <op>` 에 준 인자들
    bool keep_tests;             // `lowentc test` — 안 바뀌고 통과했던 시험은 건너뛴다(RFC-0194 C)
    bool stack_report;           // RFC-0150 §8-11 — `--stack-report` 의 풀 상한 머리줄
    bool text_stdin;             // `--text-stdin` — 첫 파일의 글을 표준 입력에서 받는다(경로는 자리만 말한다)
    const char *pkg_path;        // `--pkg <file>` — 매니페스트의 자리(찾으러 올라가지 않는다)
} cli_t;

/* 하나의 컴파일 단위 — 파일들의 글과, 그것을 읽은 나무. */
typedef struct {
    proven_byte_t *bufs[MAX_FILES]; proven_size_t lens[MAX_FILES];   // c->paths 와 같은 차례
    low_pkg_t      pkg;
    low_arena_t    node_arena; proven_allocator_t nodes0;            // 나무의 마디 — 명령이 끝날 때까지 산다
    low_lex_result_t   lex;      // 첫 파일의 토큰
    low_parse_result_t pr;       // 모든 파일의 폼
    proven_size_t  nforms0;      // 그 가운데 첫 파일의 폼 수
    proven_array_t fix_diags;    // `--fix` 가 적용할 진단
    int            fix_pass;
    bool           again;        // `--fix` 가 글을 바꿨다 — 바뀐 글로 처음부터 다시 읽는다
} unit_t;

/* main_say.c — 토큰 · 진단을 찍는다 */
extern bool g_diag_json;           // `--diag-json`
extern const char *g_only_file;    // RFC-0187 M5 — 단위가 파일 하나면 파일 없는 진단의 파일은 그것이다
void dump_tokens(const low_lex_result_t *lex);
void dump_diags(const char *what, const proven_array_t *diags);
void cst_stamp_file(low_cst_t *nd, const char *file);
void expl_json(const char *rule, const char *sev, const char *phase,
                      const char *file, unsigned line, unsigned col, const char *promise,
                      const char *fact, const char *relation, const char *msg,
                      const char *repair, const low_edit_t *edit);

/* main_cli.c · main_unit.c · main_ir.c — 단계는 main() 의 차례 그대로다. -1 은 «이어서», 그 밖은 종료 코드다. */
int  cli_subcommand(cli_t *c, int *pargc, char ***pargv);
int  cli_options(cli_t *c, int argc, char **argv);
int  cli_refuse(const cli_t *c, char **argv);
void print_usage(low_out_t *o, const char *argv0);
int  run_arg_take(const char *tok, const char *run_op, run_args_t *ra);
void low_print128(proven_u64 lo, proven_u64 hi, bool sgnd);
int  unit_read(cli_t *c, unit_t *u);
int  unit_manifest(cli_t *c, unit_t *u);
int  unit_deps(cli_t *c, unit_t *u);
void unit_library_files(const cli_t *c);
int  unit_parse(cli_t *c, unit_t *u);
void unit_lower(cli_t *c, unit_t *u);
int  unit_answer(cli_t *c, unit_t *u);
int  mode_ir(cli_t *c, unit_t *u);
void feed_absorb_allow(const char *src);

/* main_load.c */
extern bool g_have_lock;
void lock_load(const char *path);
bool inc_reader(const char *srcfile, const char *rel, proven_u8 **out, proven_size_t *n, char *why, proven_size_t whycap);
bool read_file(const char *path, proven_byte_t **out_buf, proven_size_t *out_len);
bool inc_resolve(const char *srcfile, const char *rel, char real[4096], char *why, size_t whycap);
void hash_hex(const proven_byte_t *b, proven_size_t n, char out[65]);
int deps_of(proven_allocator_t heap, const proven_byte_t *buf, proven_size_t len,
            char names[][64], char paths_out[][256], int max, int *total);
bool mod_name_of(const proven_byte_t *b, proven_size_t n, char *out, size_t cap);
void std_scan(const char *argv0);
const std_mod_t *std_find_ent(const char *name, bool tool_only);
use_kind_t use_classify(const char *argv0, const char *decl, const char *name, const char *path,
                        const low_pkg_t *pkg, char out[512], const low_pkg_dep_t **mdep_out,
                        const std_mod_t **std_out, bool tool_only);
bool resolve_entry(const char *arg, low_pkg_t *pkg, char out[600], char err[256]);

/* main_pkg.c */
int cmd_build(int nargs, char **args);
void cfg_load(void);
int cmd_key(int n, char **a);
int cmd_sign(int n, char **a);
int cmd_verify(int n, char **a);
pid_t dev_emit(const char *self, const low_argv_t *pass, const char *entry, const char *file);   // main_dev.c — `build --dev`
int build_dev(pid_t emit, const char *file, const char *bin, const low_argv_t *ld);
low_ir_test_result_t run_tests_kept(const low_ir_t *ir, proven_allocator_t heap, int argc, char **argv);   // main_test.c — `lowentc test`
bool is_url(const char *s);
bool cache_fetch(const char *name, const char *url, const char *pin, char out[600]);
bool policy_sig_ok(const char *name, const char *url, const char *cp);
int cmd_fetch(void);
int cmd_install(int nargs, char **args);
int cmd_add(int nargs, char **args);

#endif /* LOW_MAIN_PRIV_H */
