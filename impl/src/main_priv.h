#ifndef LOW_MAIN_PRIV_H
#define LOW_MAIN_PRIV_H
/* main_priv.h — shared internals for main.c and main_pkg.c (CLI-only, not linked into lowtest). */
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

static inline int low_system(const char *cmd) { low_flush_std(); return system(cmd); }
static inline FILE *low_popen(const char *cmd, const char *mode) { low_flush_std(); return popen(cmd, mode); }
static inline bool file_exists(const char *p) { return low_file_readable(p); }

/* main.c */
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
pid_t dev_emit(const char *self, const char *pass, const char *entry, const char *file);   // main_dev.c — `build --dev`
int build_dev(pid_t emit, const char *file, const char *bin, const char *ld);
low_ir_test_result_t run_tests_kept(const low_ir_t *ir, proven_allocator_t heap, int argc, char **argv);   // main_test.c — `lowentc test`
bool is_url(const char *s);
bool cache_fetch(const char *name, const char *url, const char *pin, char out[600]);
bool policy_sig_ok(const char *name, const char *url, const char *cp);
int cmd_fetch(void);
int cmd_install(int nargs, char **args);
int cmd_add(int nargs, char **args);

#endif /* LOW_MAIN_PRIV_H */
