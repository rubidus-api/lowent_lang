#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
// main_pkg.c — CLI package build, config, signing, fetch, install, and add commands (see main_priv.h).
#include "main_priv.h"

// `lowentc build [entry.low]` — C 방출 → cc → 실행 파일. 도구가 이미 아는 것만 잇는다:
//   emit-c(코드) · emit-ld(링크 플래그, 손으로 -lm 을 37곳에 적던 그 교훈) · 매니페스트(이름).
/* lowend 도구를 찾는다: `LOWENTC_LOWEND` → lowentc 옆의 `lowend/lowend`(`make -C impl lowend` 의 자리) → 옆의 `lowend` → PATH. */
static void lowend_tool(const char *self, char out[600]) {
    const char *env = getenv("LOWENTC_LOWEND");
    if (env && env[0]) { low_put(out, 600, "{}", proven_arg_cstr(env)); return; }
    const char *sl = strrchr(self, '/');
    const int dn = sl ? (int)(sl - self) : 0;
    static const char *const rel[] = { "lowend/lowend", "lowend" };
    for (size_t i = 0; sl && i < 2; i++) {
        low_put(out, 600, "{}/{}", low_sv(self, dn), proven_arg_cstr(rel[i]));
        struct stat st;
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) return;
    }
    low_put(out, 600, "lowend");
}

/* 그 글이 C 함수를 부르는가 — `fflush` 는 그때만 쓴다(low_gir.c 의 `cffi`) */
static bool gir_wants_c(const char *path) {
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(path, &b, &n)) return false;
    static const char key[] = "\nextern @fflush(";
    bool yes = false;
    for (proven_size_t i = 0; !yes && i + sizeof key - 1 <= n; i++) yes = b[i] == '\n' && !memcmp(b + i, key, sizeof key - 1);
    low_free(b);
    return yes;
}

/* `lowentc build` 한 번의 일 — 단계마다 함수 하나다. */
typedef struct {
    const char *arg;             // 명령줄의 시작 파일
    low_argv_t  pass;            // 컴파일러에게 그대로 넘길 손잡이
    bool pad, dev, use_lowend;   // `--pad-branches` · `--dev` · `--backend lowend`
    low_pkg_t   pkg;
    char self[PATH_MAX], entry[600], outdir[600], bin[736];
    char nb[128]; const char *name;
} build_t;

/* self <손잡이> <방식> <시작 파일> */
static low_argv_t build_self(const build_t *b, const char *mode) {
    low_argv_t a = { 0 };
    low_argv_add(&a, b->self); low_argv_join(&a, &b->pass);
    low_argv_add(&a, mode); low_argv_add(&a, b->entry);
    return a;
}
static int build_self_to(const build_t *b, const char *mode, const char *out) {
    low_argv_t a = build_self(b, mode);
    const int rc = low_run(&a, out, 0);
    low_argv_free(&a);
    return rc;
}

/* G-IR 로 내고 lowend 가 어셈블러와 링커만으로 짓는다. C 뒤끝이 받는 것 가운데 일부만 내려간다 — 못 내리면 까닭을 말하고 짓지 않는다. */
static int build_lowend(build_t *b) {
    /* 기계의 이름: Lowent 의 것 → lowend 의 것 */
    static const struct { const char *low, *end; } MACH[] = { { "x86_64", "x86-64" }, { "arm64", "aarch64" }, { "win64", "x86-64-windows" } };
    const char *at = low_argv_opt(&b->pass, "--target"), *mach = at ? NULL : MACH[0].end;
    for (size_t i = 0; at && i < sizeof MACH / sizeof MACH[0]; i++) if (!strcmp(MACH[i].low, at)) mach = MACH[i].end;
    if (b->pad || !mach) {
        low_fpf(low_stderr(), "lowentc build: `--backend lowend` builds for `x86_64`, `arm64` (both Linux) and `win64`, and does not take `--pad-branches`\n");
        return 2;
    }
    const bool win = strcmp(mach, "x86-64-windows") == 0;
    low_put(b->bin, sizeof b->bin, "{}/{}{}", proven_arg_cstr(b->outdir), proven_arg_cstr(b->name), proven_arg_cstr(win ? ".exe" : ""));
    char gir[736], tool[600];
    lowend_tool(b->self, tool);
    low_put(gir, sizeof gir, "{}/.{}.gir", proven_arg_cstr(b->outdir), proven_arg_cstr(b->name));
    if (build_self_to(b, "--emit-gir-program", gir) != 0) { remove(gir); low_fpf(low_stderr(), "lowentc build: nothing built — use the C backend (the default) for {}\n", proven_arg_cstr(b->entry)); return 1; }
    low_argv_t a = { 0 };
    low_argv_addv(&a, LOW_ARGV(tool, "build"));
    if (at) low_argv_addv(&a, LOW_ARGV("--target", mach));
    /* Windows: C 함수를 부르지 않는 프로그램은 `kernel32.dll` 만 쓴다 — 표준 입출력이 바이트 그대로이고 인자가 UTF-8 로 온다 */
    if (win && !gir_wants_c(gir)) low_argv_addv(&a, LOW_ARGV("--libc", "none"));
    low_argv_addv(&a, LOW_ARGV(gir, "-o", b->bin));
    const int rc = low_run(&a, NULL, 0);
    low_argv_free(&a);
    if (rc != 0) {
        low_fpf(low_stderr(), "lowentc build: `{} build` failed (the G-IR is kept at {}). The tool is found through LOWENTC_LOWEND, "
                              "next to lowentc (`make -C impl lowend`), or on PATH\n", proven_arg_cstr(tool), proven_arg_cstr(gir));
        return 1;
    }
    remove(gir);
    low_pf("built {} (lowend)\n", proven_arg_cstr(b->bin));
    return 0;
}

static int build_options(build_t *b, int nargs, char **args) {
    // ★ 크로스빌드 손잡이(RFC-0031)는 **컴파일러에게 그대로 넘긴다** — 도구가 두 번째로
    //   해석하면 그것이 곧 갈라지는 두 번째 표현이다. build 는 잇기만 한다.
    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--pad-branches") == 0) { b->pad = true; continue; }   // RFC-0150 §8-45 ⓑ — cc 에 분기 경계 완화를 준다(켜야 켜진다)
        if (strcmp(args[i], "--dev") == 0) { b->dev = true; continue; }            // 모듈마다 따로 짓고 바뀐 것만 다시(main_dev.c · RFC-0194 §4 D)
        if (strcmp(args[i], "--backend") == 0) {
            const char *v = i + 1 < nargs ? args[++i] : "";
            if (strcmp(v, "lowend") == 0) b->use_lowend = true;   // C 컴파일러 없이 lowend(G-IR 뒤끝)로 짓는다. 기본은 `c`.
            else if (strcmp(v, "c") == 0) b->use_lowend = false;
            else { low_fpf(low_stderr(), "lowentc build: `--backend` takes `c` or `lowend`\n"); return 2; }
            continue;
        }
        if ((strcmp(args[i], "--target") == 0 || strcmp(args[i], "--config") == 0 || strcmp(args[i], "--limb-bits") == 0) && i + 1 < nargs) {
            low_argv_add(&b->pass, args[i]); low_argv_add(&b->pass, args[i + 1]);
            i++;
        } else if (strcmp(args[i], "--profile") == 0 && i + 1 < nargs) {
            // ★ profile 은 **소스가 선언한다**(`build profile <이름> .`) — CLI 플래그가 아니다.
            //   여기서 조용히 삼키면 "지정했는데 안 먹었다" 가 되고, 몰래 지어내 넘기면 컴파일러가
            //   모르는 낱말을 받는다. ⇒ 어느 쪽도 아니라고 **말한다**.
            low_fpf(low_stderr(), "lowentc build: `--profile` is not a compiler flag — the PROFILE is declared "
                            "in the source (`build profile {} .`) or in pkg.low, so that what you build "
                            "is written down, not passed on a command line (RFC-0031)\n", proven_arg_cstr(args[i + 1]));
            return 2;
        } else if (strncmp(args[i], "--", 2) == 0) low_argv_add(&b->pass, args[i]);
        else if (!b->arg && args[i][0] != '-') b->arg = args[i];
        else {
            low_fpf(low_stderr(), "lowentc build: `{}` is not understood — `build` takes one source file; the program goes to `out/<package name>` "
                                  "(or next to you, named after the file, without a pkg.low)\n", proven_arg_cstr(args[i]));
            return 2;
        }
    }
    if (b->dev && (b->pad || b->use_lowend || low_argv_has(&b->pass, "--target"))) {
        low_fpf(low_stderr(), "lowentc build: `--dev` builds for this machine with its C compiler — it does not go with `--target`, `--backend lowend` or `--pad-branches`\n");
        return 2;
    }
    return 0;
}

/* 시작 파일 · 이름 · 산출 폴더. 매니페스트의 값은 명령줄에 없을 때만 쓴다(설정 우선순위 그대로). */
static int build_place(build_t *b) {
    char err[256];
    if (!resolve_entry(b->arg, &b->pkg, b->entry, err)) { low_fpf(low_stderr(), "lowentc build: {}\n", proven_arg_cstr(err)); return 2; }
    const struct { const char *opt, *val; } from[] = {
        { "--target", b->pkg.target },
        { "--limb-bits", b->pkg.limb_bits },             // RFC-0152 §8-12 — 조각 폭
        { "--comptime-steps", b->pkg.comptime_steps },   // RFC-0015 §6.2 — 번역 때 도는 `fn` 의 걸음 예산
    };
    for (size_t i = 0; b->pkg.found && i < sizeof from / sizeof from[0]; i++)
        if (from[i].val[0] && !low_argv_has(&b->pass, from[i].opt)) { low_argv_add(&b->pass, from[i].opt); low_argv_add(&b->pass, from[i].val); }
    ssize_t r = readlink("/proc/self/exe", b->self, sizeof b->self - 1);
    if (r <= 0) low_put(b->self, sizeof b->self, "lowentc");
    b->name = b->pkg.found && b->pkg.name[0] ? b->pkg.name : NULL;
    if (!b->name) {
        const char *sl = strrchr(b->entry, '/');
        low_put(b->nb, sizeof b->nb, "{}", proven_arg_cstr(sl ? sl + 1 : b->entry));
        char *dot = strrchr(b->nb, '.');
        if (dot) *dot = 0;
        b->name = b->nb;
    }
    if (b->pkg.found) { low_put(b->outdir, sizeof b->outdir, "{}/out", proven_arg_cstr(b->pkg.dir)); mkdir(b->outdir, 0755); }
    else low_put(b->outdir, sizeof b->outdir, ".");
    low_put(b->bin, sizeof b->bin, "{}/{}", proven_arg_cstr(b->outdir), proven_arg_cstr(b->name));
    return 0;
}

/* ★★★ **거절할 프로그램을 `build` 가 짓고 있었다** (X-0069, 2026-09-26).
 *   `--run`·`--test` 는 결함 노트 #86 에서 `--check` 와 같은 검사를 먼저 돌게 됐는데, `build` 는
 *   `--emit-c` 만 불러서 `return true .`(u8 자리) 같은 프로그램도 실행 파일이 되어 돌았다(실측).
 *   ⇒ 짓기 전에 **같은 손잡이로** `--check` 를 부르고, 거절하면 그 진단을 보이고 짓지 않는다.
 *   ☞ `--emit-c` 자체는 그대로 둔다 — 오라클이 거절 픽스처의 실행을 재는 데 쓴다. */
static bool build_checked(const build_t *b) {
    low_argv_t a = build_self(b, "--check");
    char *log = NULL;
    const int rc = low_run_read(&a, LOW_RUN_MERGE, &log);
    low_argv_free(&a);
    if (rc < 0) low_fpf(low_stderr(), "lowentc build: could not run the checks for {}\n", proven_arg_cstr(b->entry));
    if (rc != 0) {
        if (log) low_puts(low_stdout(), log);
        low_pf("   ^ `build` REFUSED this unit: it does not pass the same checks as `--check`. "
               "A program the language rejects must not be built — that is the whole of the promise.\n");
    }
    low_free(log);
    return rc == 0;
}

/* ★★ RFC-0150 §8-45 ⓑ — `--pad-branches`: Skylake 계열 Intel(2015–2020)의 마이크로코드는 32 바이트 경계에 걸친 분기를 해독 캐시에
 *   두지 않는다(JCC 정오표). 뜨거운 고리의 분기가 거기 걸리면 같은 코드가 20–35 % 느리다(RFC-0150 §4.14). 어셈블러가 분기를 비켜 놓게 한다 —
 *   코드는 3–7 % 커지고, 그 결함이 없는 CPU 에서의 값은 아직 재지 않아서 **켜야 켜진다**. cc 가 받지 않으면 말없이 넘어가지 않고 거절한다. */
static const char *pad_flag(const char *outdir) {
    static const char *const cand[] = { "-Wa,-mbranches-within-32B-boundaries", "-mbranches-within-32B-boundaries" };   // gcc(as) · clang
    char src[736]; const char *got = NULL;
    low_put(src, sizeof src, "{}/.pad.{}.c", proven_arg_cstr(outdir), PROVEN_ARG((int)getpid()));
    static const char prog[] = "int main(void){return 0;}\n";
    if (!low_write_whole(src, prog, sizeof prog - 1, 0644)) return NULL;
    for (size_t q = 0; q < sizeof cand / sizeof cand[0] && !got; q++) {
        low_argv_t a = { 0 };
        low_argv_addv(&a, LOW_ARGV("cc", cand[q], "-Werror", src, "-o", "/dev/null"));
        if (low_run(&a, NULL, LOW_RUN_QUIET) == 0) got = cand[q];
        low_argv_free(&a);
    }
    remove(src);
    return got;
}

/* ★★★ **증분은 내용주소다** (RFC-0031 · RFC-0012). 타임스탬프가 아니라 **방출된 C 의
 *   해시**(+링크 플래그)가 열쇠다: 소스가 바뀌어도 C 가 같으면(주석·순서만 달라졌으면)
 *   같은 산물이고, 시계가 거꾸로 가도 틀리지 않는다. make 의 mtime 이 못 하는 두 가지다.
 *   링크 플래그와 `--pad-branches` 도 산물의 정체다 — 같은 C 를 다른 옵션으로 지으면 다른 산물이다. */
static bool build_key(const char *cfile, const low_argv_t *ld, bool pad, char key[65]) {
    proven_byte_t *cb = NULL; proven_size_t cn = 0, mn = 0, mc = 0;
    if (!read_file(cfile, &cb, &cn)) return false;
    char *mix = NULL;
    LOW_FIT(mix, mc, cn + 1);
    memcpy(mix, cb, cn); mn = cn; mix[mn++] = pad ? 'P' : 'p';
    low_free(cb);
    for (size_t i = 0; i < ld->n; i++) {
        const size_t k = strlen(ld->v[i]) + 1;
        LOW_FIT(mix, mc, mn + k);
        memcpy(mix + mn, ld->v[i], k); mn += k;
    }
    hash_hex((const proven_byte_t *)mix, mn, key);
    low_free(mix);
    return true;
}

static int build_c(const build_t *b, const low_argv_t *ld) {
    char cfile[736], key[65] = { 0 }, base[600], cache[736] = { 0 };
    low_put(cfile, sizeof cfile, "{}/.{}.c", proven_arg_cstr(b->outdir), proven_arg_cstr(b->name));
    if (build_self_to(b, "--emit-c", cfile) != 0) { low_fpf(low_stderr(), "lowentc build: emit failed for {}\n", proven_arg_cstr(b->entry)); return 1; }
    if (build_key(cfile, ld, b->pad, key) && low_cache_dir("build", base, sizeof base)) {
        low_put(cache, sizeof cache, "{}/{}", proven_arg_cstr(base), proven_arg_cstr(key));
        if (file_exists(cache) && low_copy_file(cache, b->bin, 0755)) {
            remove(cfile);
            low_pf("built {} (cache hit {:.12}…)\n", proven_arg_cstr(b->bin), proven_arg_cstr(key));
            return 0;
        }
    }
    low_argv_t a = { 0 };
    low_argv_addv(&a, LOW_ARGV("cc", "-O2", "-w", "-ffp-contract=off"));   // 정본 §6.2.4 (2a) — 생성 C 머리의 지시와 같은 뜻
    if (b->pad) {
        const char *padf = pad_flag(b->outdir);
        if (!padf) {
            low_fpf(low_stderr(), "lowentc build: `--pad-branches` — this C compiler takes neither `-Wa,-mbranches-within-32B-boundaries` (gcc) "
                                  "nor `-mbranches-within-32B-boundaries` (clang). The padding exists only for x86 (RFC-0150 §8-45); build without it\n");
            remove(cfile); low_argv_free(&a);
            return 2;
        }
        low_argv_add(&a, padf);
    }
    low_argv_addv(&a, LOW_ARGV(cfile, "-o", b->bin));
    low_argv_join(&a, ld);
    low_argv_add(&a, "-lm");
    const int rc = low_run(&a, NULL, 0);
    low_argv_free(&a);
    if (rc != 0) { low_fpf(low_stderr(), "lowentc build: cc failed ({})\n", proven_arg_cstr(cfile)); return 1; }
    remove(cfile);
    if (cache[0]) (void)low_copy_file(b->bin, cache, 0755);   // 곁에 쓰고 이름을 바꾼다 — 나란한 빌드가 반쪽을 집지 않는다
    low_pf("built {}\n", proven_arg_cstr(b->bin));
    return 0;
}

static int build_run(build_t *b, int nargs, char **args) {
    int rc = build_options(b, nargs, args);
    if (!rc) rc = build_place(b);
    if (rc) return rc;
    char dfile[768]; pid_t dpid = 0;
    if (b->dev && low_argv_has(&b->pass, "--target")) { low_pf("   (`--dev` is for this machine; the manifest names a target, so this is a whole build)\n"); b->dev = false; }
    if (b->dev) { low_put(dfile, sizeof dfile, "{}/.{}.{}.parts", proven_arg_cstr(b->outdir), proven_arg_cstr(b->name), PROVEN_ARG((int)getpid())); dpid = dev_emit(b->self, &b->pass, b->entry, dfile); }
    if (!build_checked(b)) {
        if (b->dev) { (void)low_run_wait(dpid); remove(dfile); }
        return 2;
    }
    if (b->use_lowend) return build_lowend(b);
    low_argv_t q = build_self(b, "--emit-ld"), ld = { 0 };
    char *line = NULL;
    if (low_run_read(&q, 0, &line) == 0 && line) low_argv_words(&ld, line);
    low_free(line); low_argv_free(&q);
    if (b->dev && build_dev(dpid, dfile, b->bin, &ld) == 0) rc = 0;
    else {
        if (b->dev) low_pf("   (`--dev` could not build this unit in parts, so it is built whole)\n");
        rc = build_c(b, &ld);
    }
    low_argv_free(&ld);
    return rc;
}
int cmd_build(int nargs, char **args) {
    build_t b = { 0 };
    const int rc = build_run(&b, nargs, args);
    low_argv_free(&b.pass);
    return rc;
}

// ── **설정** (RFC-0033 D3 · 2D) — 우선순위: CLI > 프로젝트(./lowpm.local) > 사용자(~/.lowent/config)
//    > 전역(<install>/config). 비밀·미러는 **소스 밖**이다(RFC-0032 D5) — 소스는 무엇(이름·해시)만
//    말하고, 어디서·어떻게(미러·토큰)는 기계의 설정이 말한다. 그래서 소스는 공유해도 안전하다.
low_cfg_t g_cli_cfg;
static void cfg_read(const char *p) {
    proven_byte_t *fb_ = NULL; proven_size_t fn_ = 0;   // ★ W-20261113-1122 — proven 의 파일 읽기
    if (low_read_file(p, 0, &fb_, &fn_, NULL) != 0) return;
    char ln[512]; low_lines_t L_ = { fb_, fn_, 0 };
    while (low_lines_next(&L_, ln, sizeof ln)) {
        char k[32], v[400];
        if (ln[0] == '#' || ln[0] == '\n') continue;
        if (sscanf(ln, "%31s %399s", k, v) != 2) continue;
        if (strcmp(k, "mirror") == 0 && g_cli_cfg.nmirror < 8) low_put(g_cli_cfg.mirror[g_cli_cfg.nmirror++], 256, "{}", proven_arg_cstr(v));
        else if (strcmp(k, "policy") == 0) low_put(g_cli_cfg.policy, sizeof g_cli_cfg.policy, "{}", proven_arg_cstr(v));
    }
    low_free(fb_);
}
void cfg_load(void) {
    // 낮은 우선순위부터 읽는다 — 나중 파일이 policy 를 덮는다(mirror 는 앞에서부터 누적·시도 순).
    char exe[512] = { 0 };
    ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (r > 0) {
        char *sl = strrchr(exe, '/');
        if (sl) { *sl = 0; char p[600]; low_put(p, sizeof p, "{}/../config", proven_arg_cstr(exe)); cfg_read(p); }
    }
    const char *home = getenv("HOME");
    if (home) { char p[600]; low_put(p, sizeof p, "{}/.lowent/config", proven_arg_cstr(home)); cfg_read(p); }
    cfg_read("./lowpm.local");
    if (!g_cli_cfg.policy[0]) low_put(g_cli_cfg.policy, sizeof g_cli_cfg.policy, "any");
}

// ── **서명 = 진본** (RFC-0032 D7 · 2C ②층) — 해시(③ 무결)와 **다른 질문**이다:
//    해시는 "바이트가 그대로인가", 서명은 "**그 발행자가 낸 것**인가"를 답한다.
//    프리미티브는 ed25519, 실행은 openssl(시스템 도구 폴백 — cc·curl 과 같은 패턴). 없으면 없다고 말한다.
static bool openssl(const char *const *args, unsigned how) {
    low_argv_t a = { 0 };
    low_argv_add(&a, "openssl"); low_argv_addv(&a, args);
    const bool ok = low_run(&a, NULL, how) == 0;
    low_argv_free(&a);
    return ok;
}
static bool have_openssl(void) { return openssl(LOW_ARGV("version"), LOW_RUN_QUIET); }
static bool sig_verify_with(const char *pub, const char *file, const char *sig) {
    return openssl(LOW_ARGV("pkeyutl", "-verify", "-pubin", "-inkey", pub, "-rawin", "-in", file, "-sigfile", sig), LOW_RUN_QUIET);
}
// 신뢰 키(공식 루트) = **폴더의 공개키 파일들** (RFC-0033 D7): ~/.lowent/keys/official/*.pub + <install>/keys/official/*.pub.
// 어느 키가 검증했는지 keyname 에 담는다. 못 하면 false.
static bool sig_verify_trusted(const char *file, const char *sig, char keyname[128]) {
    char dirs[2][600]; int nd = 0;
    const char *home = getenv("HOME");
    if (home) low_put(dirs[nd++], 600, "{}/.lowent/keys/official", proven_arg_cstr(home));
    char exe[512] = { 0 };
    ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (r > 0) { char *sl = strrchr(exe, '/'); if (sl) { *sl = 0; low_put(dirs[nd++], 600, "{}/../keys/official", proven_arg_cstr(exe)); } }
    for (int i = 0; i < nd; i++) {
        low_dir_t d;   // ★ W-20261113-1122 — proven 의 디렉터리 읽기
        if (!low_dir_open(&d, dirs[i])) continue;
        char dn_[256];
        while (low_dir_next(&d, dn_, sizeof dn_)) {
            size_t ln = strlen(dn_);
            if (ln < 5 || strcmp(dn_ + ln - 4, ".pub") != 0) continue;
            char pp[736]; low_put(pp, sizeof pp, "{}/{}", proven_arg_cstr(dirs[i]), proven_arg_cstr(dn_));
            if (sig_verify_with(pp, file, sig)) {
                low_put(keyname, 128, "{}", low_sv(dn_, (int)(ln - 4)));
                low_dir_close(&d);
                return true;
            }
        }
        low_dir_close(&d);
    }
    return false;
}

// `lowentc key new <name>` / `key list` — 키는 **폴더의 파일**이다(RFC-0033 D7): 비밀키는
//   ~/.lowent/keys/private/<n>.pem(0600), 공개키는 ~/.lowent/keys/official/<n>.pub — 제 키는 제
//   신뢰 뿌리에 들어간다(남의 키를 신뢰하는 것은 그 .pub 파일을 그 폴더에 **직접 넣는** 행위다:
//   신뢰가 곧 눈에 보이는 파일이라, 무엇을 믿고 있는지 ls 가 말해 준다).
int cmd_key(int n, char **a) {
    const char *home = getenv("HOME");
    if (!home) { low_fpf(low_stderr(), "lowentc key: no HOME\n"); return 2; }
    char kd[600], pd[600], od[600];
    low_put(kd, sizeof kd, "{}/.lowent", proven_arg_cstr(home)); mkdir(kd, 0755);
    low_put(kd, sizeof kd, "{}/.lowent/keys", proven_arg_cstr(home)); mkdir(kd, 0755);
    low_put(pd, sizeof pd, "{}/private", proven_arg_cstr(kd)); mkdir(pd, 0700);
    low_put(od, sizeof od, "{}/official", proven_arg_cstr(kd)); mkdir(od, 0755);
    if (n >= 2 && strcmp(a[0], "new") == 0) {
        if (!have_openssl()) { low_fpf(low_stderr(), "lowentc key: openssl not found — the signature layer needs it (same fallback pattern as cc/curl)\n"); return 1; }
        char priv[736], pub[736];
        low_put(priv, sizeof priv, "{}/{}.pem", proven_arg_cstr(pd), proven_arg_cstr(a[1]));
        low_put(pub, sizeof pub, "{}/{}.pub", proven_arg_cstr(od), proven_arg_cstr(a[1]));
        if (file_exists(priv)) { low_fpf(low_stderr(), "lowentc key: {} already exists — a silently replaced key would orphan every signature it made\n", proven_arg_cstr(priv)); return 1; }
        // 비밀키는 만들어질 때부터 나만 읽는다 — 전엔 만든 뒤에 chmod 했다(그 사이에는 남이 읽을 수 있었다)
        const mode_t um = umask(077);
        const bool made = openssl(LOW_ARGV("genpkey", "-algorithm", "ed25519", "-out", priv), LOW_RUN_QUIET);
        umask(um);
        if (!made || !openssl(LOW_ARGV("pkey", "-in", priv, "-pubout", "-out", pub), LOW_RUN_QUIET)) { low_fpf(low_stderr(), "lowentc key: openssl keygen failed\n"); return 1; }
        low_pf("key {}:\n  private  {}  (0600 — never leaves this machine)\n  public   {}  (your own trust root; give THIS file to people who should trust your signatures)\n", proven_arg_cstr(a[1]), proven_arg_cstr(priv), proven_arg_cstr(pub));
        return 0;
    }
    if (n >= 1 && strcmp(a[0], "list") == 0) {
        for (int which = 0; which < 2; which++) {
            const char *dd = which ? pd : od;
            low_pf("{}:\n", proven_arg_cstr(which ? "private (yours)" : "official (trusted roots)"));
            low_dir_t d;   // ★ W-20261113-1122 — proven 의 디렉터리 읽기
            if (low_dir_open(&d, dd)) { char dn_[256]; int c = 0;
                while (low_dir_next(&d, dn_, sizeof dn_)) if (dn_[0] != '.') { low_pf("  {}\n", proven_arg_cstr(dn_)); c++; }
                low_dir_close(&d);
                if (!c) low_pf("  (none)\n");
            } else low_pf("  (none)\n");
        }
        return 0;
    }
    low_fpf(low_stderr(), "usage: lowentc key new <name> | key list\n");
    return 2;
}

// `lowentc sign <file> [--key <name>]` — 분리 서명 `<file>.sig` (ed25519, 바이트 전체).
int cmd_sign(int n, char **a) {
    const char *file = NULL, *key = "default";
    for (int i = 0; i < n; i++) {
        if (strcmp(a[i], "--key") == 0 && i + 1 < n) key = a[++i];
        else if (!file) file = a[i];
    }
    if (!file) { low_fpf(low_stderr(), "usage: lowentc sign <file> [--key <name>]\n"); return 2; }
    const char *home = getenv("HOME");
    if (!home) { low_fpf(low_stderr(), "lowentc sign: no HOME\n"); return 2; }
    if (!have_openssl()) { low_fpf(low_stderr(), "lowentc sign: openssl not found\n"); return 1; }
    char priv[736], sig[736];
    low_put(priv, sizeof priv, "{}/.lowent/keys/private/{}.pem", proven_arg_cstr(home), proven_arg_cstr(key));
    if (!file_exists(priv)) { low_fpf(low_stderr(), "lowentc sign: no key {} — make one: lowentc key new {}\n", proven_arg_cstr(priv), proven_arg_cstr(key)); return 1; }
    low_put(sig, sizeof sig, "{}.sig", proven_arg_cstr(file));
    if (!openssl(LOW_ARGV("pkeyutl", "-sign", "-inkey", priv, "-rawin", "-in", file, "-out", sig), LOW_RUN_NOERR)) { low_fpf(low_stderr(), "lowentc sign: signing failed (readable file? valid key?)\n"); return 1; }
    low_pf("signed {} → {} (key {})\n", proven_arg_cstr(file), proven_arg_cstr(sig), proven_arg_cstr(key));
    return 0;
}

// `lowentc verify <file>` — 4층을 **분리해서** 답한다(RFC-0032 D7 · 2C). 섞으면 아무것도 답이 아니다.
int cmd_verify(int n, char **a) {
    if (n < 1) { low_fpf(low_stderr(), "usage: lowentc verify <file>\n"); return 2; }
    const char *file = a[0];
    proven_byte_t *b = NULL; proven_size_t ln = 0;
    if (!read_file(file, &b, &ln)) { low_fpf(low_stderr(), "lowentc verify: cannot read {}\n", proven_arg_cstr(file)); return 1; }
    char hex[65];
    hash_hex(b, ln, hex);
    low_free(b);
    int rc = 0;
    low_pf("verify {}\n", proven_arg_cstr(file));
    low_pf("  [3 integrity]     BLAKE3 {}\n", proven_arg_cstr(hex));
    // 락/핀과 대조 — 이 내용을 무엇이 알고 있는가
    low_pkg_t pkg = { 0 };
    bool pinned = false;
    if (low_pkg_find(".", &pkg)) {
        proven_allocator_t heap = lw_heap();
        char perr[512];
        if (low_pkg_load(heap, &pkg, perr)) {
            for (int i = 0; i < pkg.ndeps; i++)
                if (pkg.deps[i].hash[0] && strcmp(pkg.deps[i].hash, hex) == 0) {
                    low_pf("                    = manifest pin `{}` ({})\n", proven_arg_cstr(pkg.deps[i].name), proven_arg_cstr(pkg.path));
                    pinned = true;
                }
            char lp[700]; low_put(lp, sizeof lp, "{}/pkg.lock", proven_arg_cstr(pkg.dir));
            proven_byte_t *lb_ = NULL; proven_size_t ln_ = 0;   // ★ W-20261113-1122 — proven 의 파일 읽기
            if (low_read_file(lp, 0, &lb_, &ln_, NULL) == 0) {
                char l2[256], nm[64], hx[80]; low_lines_t L_ = { lb_, ln_, 0 };
                while (low_lines_next(&L_, l2, sizeof l2))
                    if (l2[0] != '#' && sscanf(l2, "%63s %79s", nm, hx) == 2 && strcmp(hx, hex) == 0) {
                        low_pf("                    = pkg.lock entry `{}`\n", proven_arg_cstr(nm));
                        pinned = true;
                    }
                low_free(lb_);
            }
        }
    }
    if (!pinned) low_pf("                    (no manifest pin / lock entry matches this content)\n");
    // ② 진본 — 분리 서명
    char sig[736];
    low_put(sig, sizeof sig, "{}.sig", proven_arg_cstr(file));
    if (file_exists(sig)) {
        if (!have_openssl()) { low_pf("  [2 authenticity]  {} exists but openssl is missing — CANNOT CHECK (that is an answer, not a pass)\n", proven_arg_cstr(sig)); rc = 1; }
        else {
            char kn[128];
            if (sig_verify_trusted(file, sig, kn))
                low_pf("  [2 authenticity]  OFFICIAL — signature verifies against trusted key `{}` (keys/official)\n", proven_arg_cstr(kn));
            else { low_pf("  [2 authenticity]  FAIL — a signature exists but NO trusted key verifies it. Either you do not trust the publisher yet (drop their .pub into keys/official) or the file is not what they signed\n"); rc = 1; }
        }
    } else low_pf("  [2 authenticity]  unsigned — LOCAL (development) grade. Fine for your own tree; an OFFICIAL source would be refused without a signature\n");
    low_pf("  [1 transport]     TLS is the fetcher's layer (curl) — it says who the SERVER is, never what the BYTES are\n");
    low_pf("  [4 access]        auth (tokens/mTLS) lives in tool config, outside the source — it grants ACCESS, not integrity\n");
    low_pf("  note: a hash pin fixes CONTENT, not IDENTITY — the first pin (TOFU) and the decision to trust a key remain HUMAN acts\n");
    return rc;
}

// ── **페처** (RFC-0032 D4 · RFC-0033 D5) — 내려받되, **내용이 신뢰의 전부다.** ──
//
// ★ URL 의존은 **핀 없이는 안 내려받는다**(E-DEP-UNPINNED-URL): 핀 없는 다운로드는
//   "오늘 서버가 준 것"을 믿는 것이고, 그것이 바로 공급망 사고의 문장이다.
//   핀이 있으면 미러가 어디든 상관없다 — 해시가 같으면 같은 패키지다(content-addressing).
// ★ 캐시는 **내용 주소**다: `~/.lowent/cache/<hash>.low`. 같은 바이트는 한 번만 산다.
bool is_url(const char *s) {
    return strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0 ||
           strncmp(s, "file://", 7) == 0;
}
// ★ RFC-0160 §6 URL 추가 (2026-11-27) — 주소는 다운로드 도구의 **인자 하나**로 넘긴다. 전엔 셸 명령 문자열 안의 큰따옴표에 넣었다 —
//   `$` · 백틱 · `"` 가 든 주소는 셸이 먼저 읽었다. 주소가 매니페스트에서만 오던 때에도 그랬고, `add <URL>` 은 그것을 명령 줄에서 받는다.
static bool fetch_url(const char *url, const char *to) {
    low_argv_t c = { 0 }, w = { 0 };
    low_argv_addv(&c, LOW_ARGV("curl", "-fsSL", "-o", to, "--", url));
    low_argv_addv(&w, LOW_ARGV("wget", "-qO", to, "--", url));
    const bool ok = low_run(&c, NULL, LOW_RUN_QUIET) == 0 || low_run(&w, NULL, LOW_RUN_QUIET) == 0;
    low_argv_free(&c); low_argv_free(&w);
    return ok;
}
// 핀된 URL 을 캐시에서 얻거나(없으면) 받아 검증해 넣는다. 성공 시 out 에 캐시 경로.
bool cache_fetch(const char *name, const char *url, const char *pin, char out[600]) {
    char cdir[500];
    if (!low_cache_dir("", cdir, sizeof cdir)) { low_fpf(low_stderr(), "E-PKG-FETCH: no HOME — nowhere to keep the content cache\n"); return false; }
    low_put(out, 600, "{}/{}.low", proven_arg_cstr(cdir), proven_arg_cstr(pin));
    if (file_exists(out)) return true;   // 내용 주소 — 이름이 곧 검증된 정체다
    char tmp[700];
    low_put(tmp, sizeof tmp, "{}.fetch.{}", proven_arg_cstr(out), PROVEN_ARG((int)((int)getpid())));
    // ★ 미러 먼저 (RFC-0033 D5) — 미러는 **내용 주소 저장소**다: <base>/<hash>.low.
    //   해시는 어차피 아래에서 대조하므로 미러는 **신뢰가 필요 없다**(trustless).
    bool got = false;
    for (int m = 0; m < g_cli_cfg.nmirror && !got; m++) {
        char mu[900];
        low_put(mu, sizeof mu, "{}/{}.low", proven_arg_cstr(g_cli_cfg.mirror[m]), proven_arg_cstr(pin));
        got = fetch_url(mu, tmp);
    }
    if (!got && !fetch_url(url, tmp)) {
        remove(tmp);
        low_fpf(low_stderr(), "E-PKG-FETCH: cannot download `{}` from {}{} (curl/wget failed) — check the "
                        "URL, or vendor the file and point `from` at the local copy\n",
                proven_arg_cstr(name), proven_arg_cstr(url), proven_arg_cstr(g_cli_cfg.nmirror ? " (and no mirror had it)" : ""));
        return false;
    }
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(tmp, &b, &n)) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: fetched but cannot read {}\n", proven_arg_cstr(tmp)); return false; }
    char hex[65];
    hash_hex(b, n, hex);
    low_free(b);
    if (strcmp(hex, pin) != 0) {
        remove(tmp);
        low_fpf(low_stderr(), "E-DEP-HASH: `{}` fetched from {} does NOT match the pin.\n"
                "  pinned  {}\n  actual  {}\n"
                "  A server that returns different bytes under a pinned name is exactly the "
                "supply-chain attack the pin exists to stop. Nothing was installed.\n",
                proven_arg_cstr(name), proven_arg_cstr(url), proven_arg_cstr(pin), proven_arg_cstr(hex));
        return false;
    }
    if (rename(tmp, out) != 0) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: cannot place {} into the cache\n", proven_arg_cstr(name)); return false; }
    return true;
}

// ★ official-only (2C ②층): 해시(무결)로는 부족하다 — **발행자의 서명**이
//   신뢰 키로 검증돼야 한다. 서명은 <url>.sig 의 분리 서명이다. 빌드와 `add <url>` 이 같은 판정을 쓴다(RFC-0160 §6).
bool policy_sig_ok(const char *name, const char *url, const char *cp) {
    if (strcmp(g_cli_cfg.policy, "official-only") != 0) return true;
    char su[900], st[736], kn[128];
    low_put(su, sizeof su, "{}.sig", proven_arg_cstr(url));
    low_put(st, sizeof st, "{}.sig", proven_arg_cstr(cp));
    if (!file_exists(st) && !fetch_url(su, st)) remove(st);
    if (!file_exists(st) || !sig_verify_trusted(cp, st, kn)) {
        low_fpf(low_stderr(), "E-POLICY-UNSIGNED: policy is official-only, and `{}` "
                "has no signature a TRUSTED key verifies ({}.sig). The hash pin "
                "proves the bytes are unchanged; it cannot prove WHO published "
                "them — that is the signature's question (RFC-0032 D7)\n",
                proven_arg_cstr(name), proven_arg_cstr(url));
        return false;
    }
    return true;
}

// `lowentc fetch` — 매니페스트의 URL 의존을 전부 내려받아 캐시에 넣는다(핀 검증).
//   핀이 없는 것은 **받아서 해시만 보여 준다** — 그 줄을 매니페스트에 적는 것(TOFU 의 승인)은
//   사람 몫이다. 도구가 몰래 핀을 적으면 그것은 확인이 아니라 눈감기다.
int cmd_fetch(void) {
    low_pkg_t pkg = { 0 };
    if (!low_pkg_find(".", &pkg)) { low_fpf(low_stderr(), "lowentc fetch: no pkg.low found\n"); return 2; }
    proven_allocator_t heap = lw_heap();
    char perr[512];
    if (!low_pkg_load(heap, &pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
    int nurl = 0, bad = 0;
    for (int i = 0; i < pkg.ndeps; i++) {
        const low_pkg_dep_t *d = &pkg.deps[i];
        if (!is_url(d->source)) continue;
        nurl++;
        if (d->hash[0]) {
            char cp[600];
            if (cache_fetch(d->name, d->source, d->hash, cp)) low_pf("fetched {} → {}\n", proven_arg_cstr(d->name), proven_arg_cstr(cp));
            else bad++;
        } else {
            char tmp[700], base[600];
            if (!low_cache_dir("", base, sizeof base)) { low_fpf(low_stderr(), "E-PKG-FETCH: no HOME — nowhere to keep the download\n"); return 1; }
            low_put(tmp, sizeof tmp, "{}/.fetch.{}", proven_arg_cstr(base), PROVEN_ARG((int)getpid()));
            if (!fetch_url(d->source, tmp)) { remove(tmp); low_fpf(low_stderr(), "lowentc fetch: cannot download {} ({})\n", proven_arg_cstr(d->name), proven_arg_cstr(d->source)); bad++; continue; }
            proven_byte_t *b = NULL; proven_size_t n = 0;
            if (read_file(tmp, &b, &n)) {
                char hex[65];
                hash_hex(b, n, hex);
                low_free(b);
                low_pf("UNPINNED {} — the server sent bytes hashing to:\n  {}\n"
                       "  pin it in {}:\n  use {} from \"{}\" hash \"{}\" .\n",
                       proven_arg_cstr(d->name), proven_arg_cstr(hex), proven_arg_cstr(pkg.path), proven_arg_cstr(d->name), proven_arg_cstr(d->source), proven_arg_cstr(hex));
            }
            remove(tmp);
        }
    }
    if (!nurl) low_pf("lowentc fetch: no URL dependencies in {}\n", proven_arg_cstr(pkg.path));
    return bad ? 1 : 0;
}

// `lowentc install <file.low> [--user|--system|--prefix <dir>]` — 라이브러리를 스코프에 넣는다
//   (RFC-0033 D4). 기본 = **--user**(`~/.lowent/lib`, 권한 불요). 이름은 파일 이름이 아니라
//   **파일 안의 `module` 선언**이다.
// ★★★ RFC-0160 §6 설치 (2026-11-27 · 소유자 «RFC160 에 따라 진행 바랍니다. 구현 시작.» · W-20261127-0025) —
//   **설치의 완료 기준은 소비자의 동작이다.** 전에는 본체를 먼저 쓰고 본체에 적힌 의존만 옮겼다: 하위 폴더 경로는 건너뛰었고,
//   의존의 의존(A → B → C 의 C)은 옮기지 않았고, 복사가 실패해도 경고만 내고 0 으로 끝났다. 작성자의 폴더에서는 돌던 A 가
//   다른 폴더의 소비자에게는 `E-DEP-MISSING` 이었다(1.44.0 에서 실측).
//   ⇒ ① 계획: 빌드와 같은 판정(use_classify)으로 의존을 끝까지 따라가 «무엇을 어디에» 를 먼저 다 정한다 — 상대 경로 · 형제 파일 ·
//        `include_text` 는 옮기고(하위 폴더 그대로), 도구와 함께 온 표준 모듈은 그대로 참조하고, 소비자가 찾을 수 없는 것(매니페스트
//        전용 · URL · 절대 경로 · 어디서도 안 풀리는 이름)은 **쓰기 전에** 그 선언과 사슬을 말하고 멈춘다.
//      ② 목적지 검사: 같은 자리에 다른 내용이 있으면 거절하고 그 파일을 둔다 · 같은 내용이면 함께 쓴다(다시 설치 · 중단 뒤 재시도).
//      ③ 쓰기: 목적지 폴더를 잠그고(flock — 같은 목적지의 두 설치가 줄을 선다), 같은 폴더의 임시 파일에 쓴 뒤 이름을 바꾼다.
//        의존부터, 소비자가 찾는 본체는 **마지막에** — 본체가 보이면 의존은 이미 있다. 본체 직전에 의존을 다시 해시로 맞춘다.
//      ④ 실패하면 **이번 호출이 새로 놓은 것만** 치운다. 완료 메시지와 0 은 그 뒤에만 낸다.
#include <sys/file.h>
#define INST_MAX 256
typedef struct {
    char rel[512];            // 설치 루트 기준 목적 경로 — **소비자가 찾는 철자**(글자로 정규화; 실경로가 아니다)
    char src[PATH_MAX];       // 원본 실경로
    char hex[65];
    char mod[64];             // `module` 선언 — include_text 파일은 ""
    proven_byte_t *buf; proven_size_t len;
    int  parent;              // 이 파일을 요구한 항목(본체는 -1) — 막힌 사슬을 말하려고
    char decl[300];           // 어떤 선언으로 들어왔나
    bool text;                // include_text 로 읽히는 파일(의존을 훑지 않는다)
    bool shared;              // 목적지에 같은 내용이 이미 있다 — 쓰지 않는다
    bool replace;             // ★ RFC-0160 §8-3 ⓐ — `--replace`: 이 패키지가 놓았던 옛 내용을 바꾼다(옛 바이트는 old 에 — 되돌릴 때 쓴다)
    proven_byte_t *old; proven_size_t oldlen;
} inst_item_t;
static inst_item_t g_inst[INST_MAX];
static int g_ninst;

// 사슬: 본체 → … → 그 파일 (+ 막힌 선언)
static void inst_chain(int at, const char *decl) {
    int ch[INST_MAX], n = 0;
    for (int k = at; k >= 0 && n < INST_MAX; k = g_inst[k].parent) ch[n++] = k;
    low_fpf(low_stderr(), "  chain:");
    for (int q = n - 1; q >= 0; q--) low_fpf(low_stderr(), " {}{}", proven_arg_cstr(q == n - 1 ? "" : "→ "), proven_arg_cstr(g_inst[ch[q]].rel));
    if (decl && decl[0]) low_fpf(low_stderr(), " → {}", proven_arg_cstr(decl));
    low_fpf(low_stderr(), "\n  Nothing was installed.\n");
}

// declrel 의 폴더 + p 를 글자로 정규화한다(`.` 은 지우고 `..` 은 한 칸 올라간다). 루트 위로 올라가면 false.
static bool inst_join(const char *declrel, const char *p, char out[512]) {
    char tmp[1100];
    const char *sl = strrchr(declrel, '/');
    if (sl) low_put(tmp, sizeof tmp, "{}/{}", low_sv(declrel, (int)(sl - declrel)), proven_arg_cstr(p));
    else low_put(tmp, sizeof tmp, "{}", proven_arg_cstr(p));
    char *seg[128]; int ns = 0; char *save = NULL;
    for (char *t = strtok_r(tmp, "/", &save); t; t = strtok_r(NULL, "/", &save)) {
        if (strcmp(t, ".") == 0) continue;
        if (strcmp(t, "..") == 0) { if (!ns) return false; ns--; continue; }
        if (ns >= 128) return false;
        seg[ns++] = t;
    }
    if (!ns) return false;
    size_t o = 0; out[0] = 0;
    for (int i = 0; i < ns; i++) {
        size_t l = strlen(seg[i]);
        if (o + l + 2 > 512) return false;
        if (i) out[o++] = '/';
        memcpy(out + o, seg[i], l); o += l; out[o] = 0;
    }
    return true;
}

static bool inst_inside(const char *real, const char *root) {
    size_t rl = strlen(root);
    if (rl == 1 && root[0] == '/') return true;
    return strncmp(real, root, rl) == 0 && real[rl] == '/';
}

// 계획에 한 파일을 넣는다. 돌려주는 값 = 항목 번호, 실패 = -1(말한 뒤).
static int inst_add(const char *rootreal, const char *rel, const char *path, int parent, const char *decl, bool text) {
    char real[PATH_MAX];
    if (!realpath(path, real)) {
        low_fpf(low_stderr(), "lowentc install: E-DEP-MISSING: `{}` — cannot read {}. A file the installed copy needs and the installer "
                "cannot see would be missing for every consumer\n", proven_arg_cstr(decl), proven_arg_cstr(path));
        inst_chain(parent, decl);
        return -1;
    }
    if (!inst_inside(real, rootreal)) {
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: `{}` reaches {}, outside the package folder {} (the folder of the file "
                "being installed). The installer copies only what lives under that folder — a path that leaves it, by `..` or through a "
                "link, would be copied from or to a place nobody chose\n", proven_arg_cstr(decl), proven_arg_cstr(real), proven_arg_cstr(rootreal));
        inst_chain(parent, decl);
        return -1;
    }
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(real, &b, &n)) {
        low_fpf(low_stderr(), "lowentc install: E-DEP-MISSING: `{}` — cannot read {}\n", proven_arg_cstr(decl), proven_arg_cstr(real));
        inst_chain(parent, decl);
        return -1;
    }
    char hex[65]; hash_hex(b, n, hex);
    for (int i = 0; i < g_ninst; i++) {
        if (strcmp(g_inst[i].rel, rel) != 0) continue;
        if (strcmp(g_inst[i].hex, hex) == 0) { low_free(b); return i; }   // 같은 자리 · 같은 내용 = 하나다(여러 모듈이 같은 파일을 쓴다)
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-CONFLICT: two files would be installed at the same place `{}` — {} "
                "(blake3 {:.16}…) and {} (blake3 {:.16}…). One place holds one content\n",
                proven_arg_cstr(rel), proven_arg_cstr(g_inst[i].src), proven_arg_cstr(g_inst[i].hex), proven_arg_cstr(real), proven_arg_cstr(hex));
        low_free(b);
        inst_chain(parent, decl);
        return -1;
    }
    if (g_ninst >= INST_MAX) {
        low_fpf(low_stderr(), "lowentc install: E-DEP-LIMIT: the package reaches more than {} files, which is all the installer carries — "
                "installing part of it would leave an incomplete package on disk\n", PROVEN_ARG((int)(INST_MAX)));
        low_free(b);
        return -1;
    }
    inst_item_t *it = &g_inst[g_ninst];
    memset(it, 0, sizeof *it);
    low_put(it->rel, sizeof it->rel, "{}", proven_arg_cstr(rel));
    low_put(it->src, sizeof it->src, "{}", proven_arg_cstr(real));
    low_put(it->hex, sizeof it->hex, "{}", proven_arg_cstr(hex));
    low_bfmt(it->decl, sizeof it->decl, "{}", proven_arg_cstr(decl));
    it->buf = b; it->len = n; it->parent = parent; it->text = text;
    if (!text && mod_name_of(b, n, it->mod, sizeof it->mod)) {
        // ★ 같은 모듈 이름 · 다른 바이트 = 빌드가 E-PKG-DIAMOND 로 거절하는 단위다 — 설치도 거절한다(RFC-0160 §6 설치 2)
        for (int i = 0; i < g_ninst; i++)
            if (g_inst[i].mod[0] && strcmp(g_inst[i].mod, it->mod) == 0 && strcmp(g_inst[i].hex, hex) != 0) {
                low_fpf(low_stderr(), "lowentc install: E-PKG-DIAMOND: module `{}` would be installed twice with DIFFERENT bytes — {} and {}. "
                        "A build of the installed package would refuse it, so the install refuses first\n",
                        proven_arg_cstr(it->mod), proven_arg_cstr(g_inst[i].src), proven_arg_cstr(real));
                low_free(b);
                inst_chain(parent, decl);
                return -1;
            }
    } else it->mod[0] = 0;
    return g_ninst++;
}

static void inst_free(void) { for (int i = 0; i < g_ninst; i++) { low_free(g_inst[i].buf); if (g_inst[i].old) low_free(g_inst[i].old); } g_ninst = 0; }

// 같은 폴더의 임시 파일에 쓰고 이름을 바꾼다 — 읽는 쪽은 옛 파일이나 새 파일을 보고, 반쯤 쓴 파일은 보지 않는다.
static bool inst_put(const char *target, const proven_byte_t *b, proven_size_t n) {
    char tmp[1400];
    const char *sl = strrchr(target, '/');
    low_put(tmp, sizeof tmp, "{}.{}.install-{}", low_sv(target, (int)(sl - target + 1)), proven_arg_cstr(sl + 1), PROVEN_ARG((int)getpid()));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return false;
    proven_size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, b + off, n - off);
        if (w <= 0) { if (w < 0 && errno == EINTR) continue; close(fd); remove(tmp); return false; }
        off += (proven_size_t)w;
    }
    if (fsync(fd) != 0) { close(fd); remove(tmp); return false; }
    if (close(fd) != 0) { remove(tmp); return false; }
    if (rename(tmp, target) != 0) { remove(tmp); return false; }
    return true;
}

static bool inst_same(const char *path, const char *hex) {
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(path, &b, &n)) return false;
    char h[65]; hash_hex(b, n, h); low_free(b);
    return strcmp(h, hex) == 0;
}

#define INST_MADE 1024
static char g_made[INST_MADE][1100];   // 이번 호출이 새로 놓은 파일 · 폴더(되돌릴 때 이것만 치운다)
static bool g_made_dir[INST_MADE];
static int  g_nmade;
static void inst_rollback(void) {
    for (int i = g_nmade - 1; i >= 0; i--) { if (g_made_dir[i]) rmdir(g_made[i]); else remove(g_made[i]); }
    g_nmade = 0;
}

// ★★ RFC-0160 §8-3 ⓐ (2026-12-07 · W-20261207-1056 · 소유자 «3A» — 설치 이력 + 명시적 교체, `uninstall` 은 두지 않는다).
//   설치기는 «다른 내용의 파일은 다른 꾸러미의 것일 수 있다» 는 까닭으로 덮어쓰지 않았다. 그래서 같은 라이브러리의 다음 판도
//   E-INSTALL-CONFLICT 였고 사용자가 옛 파일을 손으로 지웠다. 덮어써도 되는지 알려면 «이 파일은 내가 놓았다» 는 기록이 있어야 한다:
//   · 설치가 끝날 때마다 목적지의 `.lowent-install/<모듈>.list` 에 놓은 파일과 그 지문을 적는다(`owned` = 이 꾸러미가 놓았다 ·
//     `found` = 이미 같은 내용으로 있었다 — 남의 것일 수 있다).
//   · `install <파일> --replace` 는 **이 꾸러미의 기록에 `owned` 로 있고 지금 바이트가 기록한 지문과 같은** 파일만 바꾼다.
//     손으로 고친 파일 · `found` 파일 · 다른 꾸러미의 파일 · 기록이 없는 옛 설치는 여전히 거절한다(아무것도 안 바뀐다).
//   · 새 판에 없는 옛 파일도 같은 조건일 때만 치운다. 실패하면 바꾼 파일은 옛 바이트로 되돌린다.
#define INST_REC_MAX 512
typedef struct { char rel[512]; char hex[65]; bool owned; } inst_rec_t;
static inst_rec_t g_rec[INST_REC_MAX];
static int g_nrec;
static bool g_rec_found;   // 기록 파일이 있었다
static void inst_rec_path(char *out, size_t cap, const char *droot, const char *mod) {
    low_put(out, cap, "{}/.lowent-install/{}.list", proven_arg_cstr(droot), proven_arg_cstr(mod));
}
static void inst_rec_read(const char *droot, const char *mod) {
    g_nrec = 0; g_rec_found = false;
    char rp[1200]; inst_rec_path(rp, sizeof rp, droot, mod);
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(rp, &b, &n)) return;
    g_rec_found = true;
    proven_size_t i = 0;
    while (i < n && g_nrec < INST_REC_MAX) {
        proven_size_t e = i; while (e < n && b[e] != '\n') e++;
        if (e > i && b[i] != '#') {
            // <hex>\t<owned|found>\t<rel>
            char line[700]; size_t ln = (size_t)(e - i) < sizeof line - 1 ? (size_t)(e - i) : sizeof line - 1;
            memcpy(line, b + i, ln); line[ln] = 0;
            char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            if (t1 && t2 && t1 - line == 64) {
                *t1 = 0; *t2 = 0;
                inst_rec_t *r = &g_rec[g_nrec++];
                low_put(r->hex, sizeof r->hex, "{}", proven_arg_cstr(line));
                r->owned = strcmp(t1 + 1, "owned") == 0;
                low_put(r->rel, sizeof r->rel, "{}", proven_arg_cstr(t2 + 1));
            }
        }
        i = e + 1;
    }
    low_free(b);
}
static const inst_rec_t *inst_rec_find(const char *rel) {
    for (int i = 0; i < g_nrec; i++) if (strcmp(g_rec[i].rel, rel) == 0) return &g_rec[i];
    return NULL;
}
static bool inst_in_plan(const char *rel) {
    for (int i = 0; i < g_ninst; i++) if (strcmp(g_inst[i].rel, rel) == 0) return true;
    return false;
}
// 바꾼 파일을 옛 바이트로 되돌린다(되돌리기의 짝 — 새로 놓은 파일은 inst_rollback 이 치운다)
static void inst_unreplace(const char *droot) {
    for (int i = 0; i < g_ninst; i++) {
        if (!g_inst[i].replace || !g_inst[i].old) continue;
        char t[1100]; low_put(t, sizeof t, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(g_inst[i].rel));
        (void)inst_put(t, g_inst[i].old, g_inst[i].oldlen);
    }
}
// 새 기록을 쓴다 — 실패해도 설치는 이미 끝났다(경고만: 다음 `--replace` 가 그 사실을 다시 말한다)
static void inst_rec_write(const char *droot, const char *mod) {
    char dir[1100]; low_put(dir, sizeof dir, "{}/.lowent-install", proven_arg_cstr(droot));
    mkdir(dir, 0755);
    static char o[INST_MAX * 720 + 256];
    size_t on = 0;
    low_bfmt(o, sizeof o, "# lowentc install record v1 — module {} (RFC-0160 §8-3). Do not edit: `install --replace` trusts it.\n", proven_arg_cstr(mod));
    on = strlen(o);
    for (int i = 0; i < g_ninst && on + 720 < sizeof o; i++) {
        const inst_rec_t *r = inst_rec_find(g_inst[i].rel);
        bool owned = !g_inst[i].shared || (r && r->owned);
        low_bfmt(o + on, sizeof o - on, "{}\t{}\t{}\n", proven_arg_cstr(g_inst[i].hex), proven_arg_cstr(owned ? "owned" : "found"), proven_arg_cstr(g_inst[i].rel));
        on += strlen(o + on);
    }
    char rp[1200]; inst_rec_path(rp, sizeof rp, droot, mod);
    if (!inst_put(rp, (const proven_byte_t *)o, on))
        low_fpf(low_stderr(), "lowentc install: warning: could not write the install record {} — a later `install --replace` of `{}` will refuse "
                "until it is there\n", proven_arg_cstr(rp), proven_arg_cstr(mod));
}

int cmd_install(int nargs, char **args) {
    const char *src = NULL, *prefix = NULL;
    bool sys = false, replace = false;
    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--user") == 0) { }
        else if (strcmp(args[i], "--replace") == 0) replace = true;   // ★ RFC-0160 §8-3 ⓐ
        else if (strcmp(args[i], "--system") == 0) sys = true;
        else if (strcmp(args[i], "--prefix") == 0 && i + 1 < nargs) prefix = args[++i];
        else if (!src) src = args[i];
    }
    if (!src) { low_fpf(low_stderr(), "usage: lowentc install <file.low> [--user | --system | --prefix <dir>] [--replace]\n"); return 2; }
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(src, &b, &n)) { low_fpf(low_stderr(), "lowentc install: cannot read {}\n", proven_arg_cstr(src)); return 1; }
    char mod[64] = { 0 };
    bool named = mod_name_of(b, n, mod, sizeof mod);   // 빌드의 색인과 같은 규칙
    low_free(b);
    if (!named) { low_fpf(low_stderr(), "lowentc install: {} declares no `module` — there is nothing to name the installation after\n", proven_arg_cstr(src)); return 1; }

    // ── ① 계획 (원본 쪽) ──
    char sreal[PATH_MAX], root[PATH_MAX];
    if (!realpath(src, sreal)) { low_fpf(low_stderr(), "lowentc install: cannot read {}\n", proven_arg_cstr(src)); return 1; }
    low_put(root, sizeof root, "{}", proven_arg_cstr(sreal));
    { char *sl = strrchr(root, '/'); if (sl == root) root[1] = 0; else if (sl) *sl = 0; }
    low_pkg_t pkg = { 0 };   // 작성자의 매니페스트 — 그것이 푸는 의존은 소비자가 못 읽는다(아래에서 거절)
    proven_allocator_t heap = lw_heap();
    if (low_pkg_find(root, &pkg)) {
        char perr[512];
        if (!low_pkg_load(heap, &pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
    }
    char mainrel[512]; low_put(mainrel, sizeof mainrel, "{}.low", proven_arg_cstr(mod));
    g_ninst = 0;
    if (inst_add(root, mainrel, sreal, -1, "", false) < 0) return 1;
    static char dn[MAX_DEPS_PER_FILE][64], dpp[MAX_DEPS_PER_FILE][256];
    for (int i = 0; i < g_ninst; i++) {
        if (g_inst[i].text) continue;
        int dtotal = 0;
        int nd = deps_of(heap, g_inst[i].buf, g_inst[i].len, dn, dpp, MAX_DEPS_PER_FILE, &dtotal);
        if (dtotal > nd) {
            low_fpf(low_stderr(), "lowentc install: E-DEP-LIMIT: {} declares {} dependencies and the installer carries {} per file — installing "
                    "only part of them would put an INCOMPLETE package on disk\n", proven_arg_cstr(g_inst[i].src), PROVEN_ARG((int)(dtotal)), PROVEN_ARG((int)(nd)));
            inst_free(); return 1;
        }
        for (int d = 0; d < nd; d++) {
            char decl[300], out[512], rel[512];
            if (dpp[d][0]) low_bfmt(decl, sizeof decl, "use {} from \"{}\"", proven_arg_cstr(dn[d]), proven_arg_cstr(dpp[d]));
            else low_bfmt(decl, sizeof decl, "use {} .", proven_arg_cstr(dn[d]));
            const low_pkg_dep_t *md = NULL; const std_mod_t *se = NULL;
            use_kind_t uk = use_classify("lowentc", g_inst[i].src, dn[d], dpp[d], pkg.found ? &pkg : NULL, out, &md, &se, true);
            const char *why = NULL;
            if (uk == USE_ERR) { inst_chain(i, decl); inst_free(); return 1; }
            if (uk == USE_STD) continue;   // 도구와 함께 온 표준 모듈 — 소비자의 도구가 같은 자리에서 찾는다(RFC-0160 §6 설치 3)
            if (uk == USE_MANIFEST) why = "it is resolved by the source package's manifest (pkg.low), which a consumer's build does not read";
            else if (uk == USE_NONE) why = "it names neither a standard module shipped with the tool nor a file next to the declaring file, so a consumer could not find it";
            else if (uk == USE_PATH && strstr(dpp[d], "://")) why = "a URL is not copied by the installer — add it to the consumer's manifest with `lowentc add` instead";
            else if (uk == USE_PATH && dpp[d][0] == '/') why = "an absolute path names a place on THIS machine, which the installed copy cannot carry";
            if (why) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-UNSUPPORTED: `{}` in {} — {}. The first edition installs relative "
                        "paths, sibling files and standard modules (RFC-0160 §6 설치 3)\n", proven_arg_cstr(decl), proven_arg_cstr(g_inst[i].rel), proven_arg_cstr(why));
                inst_chain(i, decl); inst_free(); return 1;
            }
            char p[300];
            if (uk == USE_SIBLING) low_put(p, sizeof p, "{}.low", proven_arg_cstr(dn[d]));
            else low_put(p, sizeof p, "{}", proven_arg_cstr(dpp[d]));
            if (!inst_join(g_inst[i].rel, p, rel)) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: `{}` in {} climbs above the package folder {}\n",
                        proven_arg_cstr(decl), proven_arg_cstr(g_inst[i].rel), proven_arg_cstr(root));
                inst_chain(i, decl); inst_free(); return 1;
            }
            if (inst_add(root, rel, out, i, decl, false) < 0) { inst_free(); return 1; }
        }
        // `include_text "<경로>"` 의 파일도 설치본이 읽는다 — 빌드와 같은 규칙(그 소스 파일의 폴더 안)으로 찾는다
        low_lex_result_t ix = low_lex(heap, (proven_u8str_view_t){ .ptr = g_inst[i].buf, .size = g_inst[i].len });
        const low_token_t *t = (const low_token_t *)ix.tokens.data;
        bool iok = true;
        for (proven_size_t q = 0; q + 1 < ix.tokens.len && iok; q++) {
            if (t[q].kind != LOW_TOK_IDENT || !proven_u8str_view_eq(t[q].lex, PROVEN_LIT("include_text")) || t[q + 1].kind != LOW_TOK_STRING) continue;
            char p[402], real[4096], why[400], decl[440], rel[512];
            low_put(p, sizeof p, "{}", low_sv((const char *)low_tok_body(&t[q + 1]).ptr, (int)low_tok_body(&t[q + 1]).size));
            low_bfmt(decl, sizeof decl, "include_text \"{}\"", proven_arg_cstr(p));
            if (!inc_resolve(g_inst[i].src, p, real, why, sizeof why)) {
                low_fpf(low_stderr(), "lowentc install: E-DEP-MISSING: {}\n", proven_arg_cstr(why));
                inst_chain(i, decl); iok = false; break;
            }
            if (!inst_join(g_inst[i].rel, p, rel) || inst_add(root, rel, real, i, decl, true) < 0) {
                if (iok) low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: `{}` in {} climbs above the package folder\n", proven_arg_cstr(decl), proven_arg_cstr(g_inst[i].rel));
                iok = false; break;
            }
        }
        proven_array_destroy(&ix.diags); proven_array_destroy(&ix.tokens);
        if (!iok) { inst_free(); return 1; }
    }

    // ── 목적지 ──
    char dest[600];
    if (prefix) low_put(dest, sizeof dest, "{}", proven_arg_cstr(prefix));
    else if (sys) {
        char self[512] = { 0 };
        ssize_t r = readlink("/proc/self/exe", self, sizeof self - 1);
        if (r <= 0) low_put(self, sizeof self, ".");
        char *sl = strrchr(self, '/'); if (sl) *sl = 0;
        low_put(dest, sizeof dest, "{}/../std", proven_arg_cstr(self));
    } else {
        const char *home = getenv("HOME");
        if (!home) { inst_free(); low_fpf(low_stderr(), "lowentc install: no HOME — use --prefix <dir>\n"); return 1; }
        char base[600];
        low_put(base, sizeof base, "{}/.lowent", proven_arg_cstr(home)); mkdir(base, 0755);
        low_put(dest, sizeof dest, "{}/.lowent/lib", proven_arg_cstr(home));
    }
    mkdir(dest, 0755);
    char droot[PATH_MAX];
    int lfd = -1;
    if (!realpath(dest, droot) || (lfd = open(droot, O_RDONLY | O_DIRECTORY)) < 0) {
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot open the destination folder {} (need --prefix or permissions?)\n", proven_arg_cstr(dest));
        inst_free(); return 1;
    }
    // ★ 같은 목적지의 설치는 줄을 선다 — 폴더 자체를 잠근다(잠금 파일을 남기지 않고, 이름 바꾸기와 무관하다)
    if (flock(lfd, LOCK_EX) != 0) {
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot lock {}\n", proven_arg_cstr(droot));
        close(lfd); inst_free(); return 1;
    }
    int rc = 1;
    g_nmade = 0;
    inst_rec_read(droot, mod);   // ★ RFC-0160 §8-3 ⓐ — 이 꾸러미가 전에 놓은 것(없으면 기록 없음)
    if (replace && !g_rec_found) {
        char rp_[1200]; inst_rec_path(rp_, sizeof rp_, droot, mod);
        low_fpf(low_stderr(), "lowentc install: E-INSTALL-NO-RECORD: `--replace` needs the record of an earlier install of `{}` at {} — there is "
                "none ({}). Installs by lowentc 1.48.1 or older, or files put there by hand, have no record; remove the old files on purpose "
                "once, and installs from then on keep a record. Nothing was changed\n", proven_arg_cstr(mod), proven_arg_cstr(droot), proven_arg_cstr(rp_));
        goto done;
    }
    // ── ② 목적지 검사 — 아무것도 쓰기 전에 전부 ──
    std_scan("lowentc");
    for (int i = 0; i < g_ninst; i++) {
        inst_item_t *it = &g_inst[i];
        char target[1100], cur[1100];
        low_put(target, sizeof target, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(it->rel));
        // 이미 있는 윗 폴더는 폴더여야 하고, 링크로 목적지 밖을 가리키면 안 된다
        low_put(cur, sizeof cur, "{}", proven_arg_cstr(droot));
        char relcp[512]; low_put(relcp, sizeof relcp, "{}", proven_arg_cstr(it->rel));
        char *save = NULL, *seg = strtok_r(relcp, "/", &save);
        while (seg) {
            char *next = strtok_r(NULL, "/", &save);
            if (!next) break;   // 마지막 조각은 파일
            size_t cl = strlen(cur);
            low_put(cur + cl, sizeof cur - cl, "/{}", proven_arg_cstr(seg));
            struct stat st;
            if (stat(cur, &st) != 0) break;   // 없다 — 쓸 때 만든다(그 아래도 없다)
            char cr[PATH_MAX];
            if (!S_ISDIR(st.st_mode)) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: {} is needed as a folder for `{}`, but it is not a folder — nothing "
                        "was changed\n", proven_arg_cstr(cur), proven_arg_cstr(it->rel));
                goto done;
            }
            if (!realpath(cur, cr) || !inst_inside(cr, droot)) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: {} leads outside the destination {} through a link — nothing was changed\n",
                        proven_arg_cstr(cur), proven_arg_cstr(droot));
                goto done;
            }
            seg = next;
        }
        struct stat ts;
        if (lstat(target, &ts) == 0) {
            char tr[PATH_MAX];
            if (S_ISLNK(ts.st_mode) && (!realpath(target, tr) || !inst_inside(tr, droot))) {
                low_fpf(low_stderr(), "lowentc install: E-INSTALL-ESCAPE: {} is a link that leads outside the destination — nothing was changed\n", proven_arg_cstr(target));
                goto done;
            }
            if (inst_same(target, it->hex)) { it->shared = true; continue; }
            const inst_rec_t *rc_ = inst_rec_find(it->rel);
            const bool mine_ = rc_ && rc_->owned && !S_ISLNK(ts.st_mode) && inst_same(target, rc_->hex);   // 이 꾸러미가 놓은 그대로다
            if (replace && mine_) {
                if (!read_file(target, &it->old, &it->oldlen)) {
                    low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot read {} to keep a copy before replacing it — nothing was changed\n", proven_arg_cstr(target));
                    goto done;
                }
                it->replace = true;
                continue;
            }
            low_fpf(low_stderr(), "lowentc install: E-INSTALL-CONFLICT: {} already exists with DIFFERENT content (installing {:.16}…). ", proven_arg_cstr(target), proven_arg_cstr(it->hex));
            if (mine_)
                low_fpf(low_stderr(), "An earlier install of `{}` put it there and it is unchanged — pass `--replace` to replace it with this version. "
                        "Nothing was changed\n", proven_arg_cstr(mod));
            else if (rc_ && rc_->owned)
                low_fpf(low_stderr(), "An earlier install of `{}` put it there, but it was CHANGED since (blake3 differs from the record) — the "
                        "installer does not overwrite an edited file, even with `--replace`. It was kept; nothing was changed\n", proven_arg_cstr(mod));
            else
                low_fpf(low_stderr(), "The installer does not replace another file — it may belong to another package (the install record of `{}` "
                        "does not list it as its own). It was kept; nothing was changed. Remove it on purpose to replace it\n", proven_arg_cstr(mod));
            goto done;
        }
        // 맨 윗자리의 모듈은 이름으로 찾힌다 — 같은 폴더의 다른 파일이 같은 모듈 이름의 다른 내용을 갖고 있거나,
        //   그 이름이 도구의 표준 모듈이면 `use <이름> .` 이 이 파일을 찾지 않는다
        if (!strchr(it->rel, '/') && it->mod[0]) {
            const std_mod_t *se = std_find_ent(it->mod, true);
            char sr[PATH_MAX];
            if (se && !(realpath(se->path, sr) && strcmp(sr, target) == 0)) {
                low_fpf(low_stderr(), "lowentc install: E-NAME-RESERVED: module `{}` ({}) has the name of a standard module shipped with the tool "
                        "({}) — `use {} .` would find the standard one, not this. Rename the module — nothing was changed\n",
                        proven_arg_cstr(it->mod), proven_arg_cstr(it->rel), proven_arg_cstr(se->path), proven_arg_cstr(it->mod));
                goto done;
            }
            low_dir_t dd;
            if (low_dir_open(&dd, droot)) {
                char nm[256]; bool clash = false;
                while (!clash && low_dir_next(&dd, nm, sizeof nm)) {
                    size_t ln = strlen(nm);
                    if (ln < 5 || strcmp(nm + ln - 4, ".low") != 0 || strcmp(nm, it->rel) == 0 || nm[0] == '.') continue;
                    char fp[1400]; low_put(fp, sizeof fp, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(nm));
                    {   const inst_rec_t *or_ = inst_rec_find(nm);   // ★ §8-3 ⓐ — 이 꾸러미의 옛 파일이고 새 판에 없으면 아래에서 치운다
                        if (replace && or_ && or_->owned && !inst_in_plan(nm) && inst_same(fp, or_->hex)) continue; }
                    proven_byte_t *ob = NULL; proven_size_t on = 0; char om[64];
                    if (!read_file(fp, &ob, &on)) continue;
                    if (mod_name_of(ob, on, om, sizeof om) && strcmp(om, it->mod) == 0) {
                        char oh[65]; hash_hex(ob, on, oh);
                        if (strcmp(oh, it->hex) != 0) {
                            low_fpf(low_stderr(), "lowentc install: E-INSTALL-CONFLICT: {} already holds module `{}` with DIFFERENT content — "
                                    "`use {} .` could find either. It was kept; nothing was changed\n", proven_arg_cstr(fp), proven_arg_cstr(it->mod), proven_arg_cstr(it->mod));
                            clash = true;
                        }
                    }
                    low_free(ob);
                }
                low_dir_close(&dd);
                if (clash) goto done;
            }
        }
    }
    // ── ③ 쓰기: 의존부터(항목 1…), 본체(항목 0)는 마지막 ──
    for (int k = 1; k <= g_ninst; k++) {
        int i = k == g_ninst ? 0 : k;
        inst_item_t *it = &g_inst[i];
        char target[1100];
        low_put(target, sizeof target, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(it->rel));
        if (i == 0) {
            // ★ 본체를 공개하기 직전에 의존을 다시 맞춘다 — 본체가 보이는 순간 의존은 이미 그 내용이어야 한다
            for (int j = 1; j < g_ninst; j++) {
                char dt[1100]; low_put(dt, sizeof dt, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(g_inst[j].rel));
                if (!inst_same(dt, g_inst[j].hex)) {
                    low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: {} does not hold the content just written — the main file was not "
                            "published; this call's files were removed\n", proven_arg_cstr(dt));
                    inst_unreplace(droot); inst_rollback(); goto done;
                }
            }
        }
        if (it->shared) continue;
        errno = 0;
        // 윗 폴더를 만든다(만든 것은 되돌릴 목록에)
        char cur[1100]; low_put(cur, sizeof cur, "{}", proven_arg_cstr(droot));
        char relcp[512]; low_put(relcp, sizeof relcp, "{}", proven_arg_cstr(it->rel));
        char *save = NULL, *seg = strtok_r(relcp, "/", &save);
        bool ok = true;
        while (seg && ok) {
            char *next = strtok_r(NULL, "/", &save);
            if (!next) break;
            size_t cl = strlen(cur);
            low_put(cur + cl, sizeof cur - cl, "/{}", proven_arg_cstr(seg));
            if (mkdir(cur, 0755) == 0) {
                if (g_nmade < INST_MADE) { low_put(g_made[g_nmade], sizeof g_made[0], "{}", proven_arg_cstr(cur)); g_made_dir[g_nmade++] = true; }
            } else if (errno != EEXIST) ok = false;
            else { struct stat st; if (stat(cur, &st) != 0 || !S_ISDIR(st.st_mode)) ok = false; }
            seg = next;
        }
        struct stat ts;
        if (ok && it->replace) ok = inst_put(target, it->buf, it->len);   // ★ §8-3 ⓐ — 같은 자리에서 이름 바꾸기로 바꾼다(옛 바이트는 it->old)
        else if (ok && lstat(target, &ts) == 0) ok = inst_same(target, it->hex);   // 잠근 뒤 나타난 파일 — 같은 내용만 받는다
        else if (ok) {
            ok = inst_put(target, it->buf, it->len);
            if (ok && g_nmade < INST_MADE) { low_put(g_made[g_nmade], sizeof g_made[0], "{}", proven_arg_cstr(target)); g_made_dir[g_nmade++] = false; }
        }
        if (!ok) {
            low_fpf(low_stderr(), "lowentc install: E-INSTALL-WRITE: cannot write {} ({}) — this call's files were removed; files that were "
                    "already there are untouched\n", proven_arg_cstr(target), proven_arg_cstr(errno ? strerror(errno) : "different content appeared"));
            inst_unreplace(droot); inst_rollback(); goto done;
        }
    }
    // ★ §8-3 ⓐ — 옛 판에만 있던 이 꾸러미의 파일: 기록한 그대로일 때만 치운다(고친 파일은 두고 말한다)
    int nstale = 0; (void)nstale;
    if (replace)
        for (int r = 0; r < g_nrec; r++) {
            if (!g_rec[r].owned || inst_in_plan(g_rec[r].rel)) continue;
            char sp_[1100]; low_put(sp_, sizeof sp_, "{}/{}", proven_arg_cstr(droot), proven_arg_cstr(g_rec[r].rel));
            struct stat ss_;
            if (lstat(sp_, &ss_) != 0) continue;
            if (!S_ISLNK(ss_.st_mode) && inst_same(sp_, g_rec[r].hex) && remove(sp_) == 0) { nstale++; low_pf("removed old {} (not in this version)\n", proven_arg_cstr(sp_)); }
            else low_fpf(low_stderr(), "lowentc install: warning: {} belonged to the earlier version but was changed since — it was kept\n", proven_arg_cstr(sp_));
        }
    inst_rec_write(droot, mod);
    {
        int nnew = 0, nshare = 0, nrep = 0;
        for (int i = 0; i < g_ninst; i++) { if (g_inst[i].replace) nrep++; else if (g_inst[i].shared) nshare++; else nnew++; }
        if (nrep) low_pf("replaced {} file(s) an earlier install of {} had put there\n", PROVEN_ARG((int)nrep), proven_arg_cstr(mod));
        for (int i = 1; i < g_ninst; i++)
            low_pf("installed dep {} → {}/{}{}\n", proven_arg_cstr(g_inst[i].mod[0] ? g_inst[i].mod : g_inst[i].rel), proven_arg_cstr(droot),
                   proven_arg_cstr(g_inst[i].rel), proven_arg_cstr(g_inst[i].shared ? " (already there, same content)" : ""));
        low_pf("installed {} → {}/{} ({:.12}…) — {} file(s) written, {} already there\n", proven_arg_cstr(mod), proven_arg_cstr(droot),
               proven_arg_cstr(g_inst[0].rel), proven_arg_cstr(g_inst[0].hex), PROVEN_ARG((int)nnew), PROVEN_ARG((int)nshare));
    }
    rc = 0;
done:
    flock(lfd, LOCK_UN);
    close(lfd);
    inst_free();
    return rc;
}

// `lowentc add <name> <source> [--hash <BLAKE3>]` — 의존을 매니페스트에 **해시 핀과 함께** 적는다.
//   적는 순간이 곧 고정하는 순간이다: 핀 없는 추가는 "오늘 서버가 준 것"을 믿는 것이다.
// ★★ RFC-0160 §6 URL 추가 (2026-11-27 · W-20261127-0025) — 주소도 받는다. 전에는 `add webop https://…` 가 주소를 로컬 경로로 열다
//   실패했고, 사용자는 매니페스트를 손으로 고친 뒤 `fetch` 가 보여 준 지문을 다시 손으로 적었다.
//   · 처음 보는 지문(TOFU)은 **사람이 확인한다**: 터미널이면 이름 · 주소 · 받은 내용의 지문을 보여 주고 묻는다. 자동화는 미리 확보한
//     지문을 `--hash` 로 준다. 터미널도 지문도 없으면 **아무것도 받지 않고** 사용법을 말하고 멈춘다(입력을 기다리지 않는다).
//   · 확인한 **바로 그 바이트**를 내용 주소 캐시에 둔다 — 다시 받지 않는다(두 번째 다운로드는 다른 바이트일 수 있다).
//   · 받은 파일의 `module` 선언이 요청한 이름과 같아야 한다 · local-only 는 받기 전에 거절 · official-only 는 서명을 확인한다(지문을
//     사람이 받아들여도 서명 정책은 그대로다).
//   · 매니페스트는 잠근 뒤 **다시 읽어** 합치고, 같은 폴더의 임시 파일을 기존 파서로 읽어 본 뒤 이름을 바꾼다. 같은 이름 · 주소 · 지문의
//     재시도는 줄 하나로 끝난다. 실패 · 취소면 매니페스트와 잠금 파일의 바이트가 그대로다(`pkg.lock` 은 `lock` 의 일이다).
static bool add_name_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n >= 64) return false;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z') || s[0] == '_')) return false;
    for (size_t i = 1; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) return false;
    return true;
}
// 매니페스트의 문자열 칸에 그대로 적을 수 있는가 — 출력 가능한 ASCII 이고 `"` · `\` · 공백이 없다. 칸은 255 바이트다.
static bool add_source_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n >= 256) return false;
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)s[i]; if (c <= 0x20 || c >= 0x7f || c == '"' || c == '\\') return false; }
    return true;
}
// 로컬 경로는 전과 같이 넓게 받는다(공백 · UTF-8) — 매니페스트의 문자열 칸이 담지 못하는 `"` · `\` · 제어 문자만 거절한다.
static bool add_path_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n >= 256) return false;
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)s[i]; if (c < 0x20 || c == 0x7f || c == '"' || c == '\\') return false; }
    return true;
}
static bool add_hex_ok(char *h) {
    if (strlen(h) != 64) return false;
    for (int i = 0; i < 64; i++) {
        char c = h[i];
        if (c >= 'A' && c <= 'F') h[i] = (char)(c - 'A' + 'a');
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}
static void add_usage(void) {
    low_fpf(low_stderr(), "usage: lowentc add <name> <path>                     a local file, pinned by its content hash\n"
                          "       lowentc add <name> <URL>                      on a terminal: shows the content hash and asks before recording it\n"
                          "       lowentc add <name> <URL> --hash <BLAKE3>      for scripts: the hash you already have; the download must match it\n");
}

// 잠근 매니페스트에 줄 하나를 더한다. 0 = 적었다 · 3 = 같은 줄이 이미 있다 · 1 = 실패(말한 뒤).
static int add_write(const char *pkgpath, const char *pkgdir, const char *name, const char *source, const char *hex) {
    int dfd = open(pkgdir, O_RDONLY | O_DIRECTORY);
    if (dfd < 0 || flock(dfd, LOCK_EX) != 0) {
        low_fpf(low_stderr(), "lowentc add: cannot lock {} — nothing was changed\n", proven_arg_cstr(pkgdir));
        if (dfd >= 0) close(dfd);
        return 1;
    }
    int rc = 1;
    proven_allocator_t heap = lw_heap();
    char perr[512], tmp[700];
    tmp[0] = 0; perr[0] = 0;
    // 잠근 뒤 **다시 읽는다** — 그 사이 다른 `add` 가 적은 줄을 잃지 않는다
    low_pkg_t cur = { 0 };
    low_put(cur.path, sizeof cur.path, "{}", proven_arg_cstr(pkgpath));
    low_put(cur.dir, sizeof cur.dir, "{}", proven_arg_cstr(pkgdir));
    cur.found = true;
    proven_byte_t *ob = NULL; proven_size_t on = 0;
    struct stat pst;
    if (!low_pkg_load(heap, &cur, perr) || !read_file(pkgpath, &ob, &on) || stat(pkgpath, &pst) != 0) {
        low_fpf(low_stderr(), "lowentc add: cannot read {} again under the lock{}{} — nothing was changed\n", proven_arg_cstr(pkgpath),
                proven_arg_cstr(perr[0] ? ": " : ""), proven_arg_cstr(perr[0] ? perr : ""));
        goto out;
    }
    const low_pkg_dep_t *ex = low_pkg_dep_find(&cur, name);
    if (ex) {
        if (strcmp(ex->source, source) == 0 && strcmp(ex->hash, hex) == 0) { rc = 3; goto out; }
        low_fpf(low_stderr(), "lowentc add: E-PKG-DUP: `{}` is already declared in {} (line {}: from \"{}\"{}{}{}) — a second declaration "
                "for one name means every reader must pick. Nothing was changed; edit the existing line on purpose\n",
                proven_arg_cstr(name), proven_arg_cstr(pkgpath), PROVEN_ARG((unsigned)ex->line), proven_arg_cstr(ex->source),
                proven_arg_cstr(ex->hash[0] ? " hash \"" : ""), proven_arg_cstr(ex->hash), proven_arg_cstr(ex->hash[0] ? "\"" : ""));
        goto out;
    }
    if (cur.ndeps >= (int)(sizeof cur.deps / sizeof cur.deps[0])) {
        low_fpf(low_stderr(), "lowentc add: E-DEP-LIMIT: {} already declares {} dependencies, which is all a manifest holds — nothing was changed\n",
                proven_arg_cstr(pkgpath), PROVEN_ARG((int)cur.ndeps));
        goto out;
    }
    low_put(tmp, sizeof tmp, "{}/.pkg.low.add-{}", proven_arg_cstr(pkgdir), PROVEN_ARG((int)getpid()));
    {
        int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, pst.st_mode & 07777);
        if (fd < 0) { low_fpf(low_stderr(), "lowentc add: cannot write {} — nothing was changed\n", proven_arg_cstr(tmp)); tmp[0] = 0; goto out; }
        char line[700];
        low_bfmt(line, sizeof line, "{}use {} from \"{}\" hash \"{}\" .\n", proven_arg_cstr(on && ob[on - 1] != '\n' ? "\n" : ""),
                 proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex));
        bool ok = true;
        proven_size_t off = 0;
        while (ok && off < on) { ssize_t w = write(fd, ob + off, on - off); if (w > 0) off += (proven_size_t)w; else if (!(w < 0 && errno == EINTR)) ok = false; }
        size_t ll = strlen(line), lo = 0;
        while (ok && lo < ll) { ssize_t w = write(fd, line + lo, ll - lo); if (w > 0) lo += (size_t)w; else if (!(w < 0 && errno == EINTR)) ok = false; }
        if (ok && fsync(fd) != 0) ok = false;
        if (close(fd) != 0) ok = false;
        if (!ok) { low_fpf(low_stderr(), "lowentc add: cannot write {} — nothing was changed\n", proven_arg_cstr(tmp)); goto out; }
    }
    {   // 기존 파서로 읽어 본다 — 그 줄이 그 뜻으로 읽혀야 바꿔 놓는다
        low_pkg_t chk = { 0 };
        low_put(chk.path, sizeof chk.path, "{}", proven_arg_cstr(tmp));
        low_put(chk.dir, sizeof chk.dir, "{}", proven_arg_cstr(pkgdir));
        chk.found = true;
        const low_pkg_dep_t *nd = NULL;
        perr[0] = 0;
        if (!low_pkg_load(heap, &chk, perr) || !(nd = low_pkg_dep_find(&chk, name)) || strcmp(nd->source, source) != 0 || strcmp(nd->hash, hex) != 0 ||
            chk.ndeps != cur.ndeps + 1) {
            low_fpf(low_stderr(), "lowentc add: the new manifest did not read back as written{}{} — nothing was changed\n",
                    proven_arg_cstr(perr[0] ? ": " : ""), proven_arg_cstr(perr[0] ? perr : ""));
            goto out;
        }
    }
    if (rename(tmp, pkgpath) != 0) { low_fpf(low_stderr(), "lowentc add: cannot replace {} — nothing was changed\n", proven_arg_cstr(pkgpath)); goto out; }
    tmp[0] = 0;
    rc = 0;
out:
    if (tmp[0]) remove(tmp);
    low_free(ob);
    flock(dfd, LOCK_UN);
    close(dfd);
    return rc;
}

int cmd_add(int nargs, char **args) {
    const char *name = NULL, *source = NULL;
    char hexarg[80] = { 0 };
    for (int i = 0; i < nargs; i++) {
        if (strcmp(args[i], "--hash") == 0) {
            if (i + 1 >= nargs) { add_usage(); return 2; }
            low_put(hexarg, sizeof hexarg, "{}", proven_arg_cstr(args[++i]));
        }
        else if (!name) name = args[i];
        else if (!source) source = args[i];
        else { add_usage(); return 2; }
    }
    if (!name || !source) { add_usage(); return 2; }
    if (!add_name_ok(name)) {
        low_fpf(low_stderr(), "lowentc add: `{}` is not a module name (a letter or `_`, then letters, digits or `_`; at most 63) — nothing was changed\n", proven_arg_cstr(name));
        return 2;
    }
    if (is_url(source) ? !add_source_ok(source) : !add_path_ok(source)) {
        low_fpf(low_stderr(), "lowentc add: the source cannot be written into the manifest as it is — {}. Nothing was changed\n",
                proven_arg_cstr(is_url(source) ? "a URL must be printable ASCII without spaces, `\"` or `\\`, at most 255 bytes"
                                               : "a path must not hold `\"`, `\\` or control characters, and is at most 255 bytes"));
        return 2;
    }
    if (hexarg[0] && !add_hex_ok(hexarg)) {
        low_fpf(low_stderr(), "lowentc add: `--hash` takes the 64 hex digits of a BLAKE3 hash (what `lowentc verify <file>` shows) — nothing was changed\n");
        return 2;
    }
    bool url = is_url(source);
    if (url && strncmp(source, "file://", 7) != 0 && strncmp(source, "http://", 7) != 0 && strncmp(source, "https://", 8) != 0) { add_usage(); return 2; }
    low_pkg_t pkg = { 0 };
    if (!low_pkg_find(".", &pkg)) {
        low_fpf(low_stderr(), "lowentc add: no pkg.low found — a dependency needs a manifest to live in. "
                        "Create pkg.low first (package name/version)\n");
        return 2;
    }
    proven_allocator_t heap = lw_heap();
    char perr[512];
    if (!low_pkg_load(heap, &pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
    char hex[65] = { 0 };
    if (!url) {
        char sp[600];
        if (source[0] == '/') low_put(sp, sizeof sp, "{}", proven_arg_cstr(source));
        else low_put(sp, sizeof sp, "{}/{}", proven_arg_cstr(pkg.dir), proven_arg_cstr(source));
        proven_byte_t *db = NULL; proven_size_t dl = 0;
        if (!read_file(sp, &db, &dl)) {
            low_fpf(low_stderr(), "lowentc add: cannot read {} — a dependency the tool cannot see is a "
                            "dependency nobody checked (E-DEP-MISSING)\n", proven_arg_cstr(sp));
            return 1;
        }
        hash_hex(db, dl, hex);
        low_free(db);
        if (hexarg[0] && strcmp(hexarg, hex) != 0) {
            low_fpf(low_stderr(), "lowentc add: E-DEP-HASH: {} hashes to {}, not the `--hash` given ({}) — nothing was changed\n",
                    proven_arg_cstr(sp), proven_arg_cstr(hex), proven_arg_cstr(hexarg));
            return 1;
        }
    } else {
        // 같은 이름 · 주소 · 지문이 이미 있으면 받을 것도 없다
        const low_pkg_dep_t *ex = low_pkg_dep_find(&pkg, name);
        if (ex && strcmp(ex->source, source) == 0 && ex->hash[0] && (!hexarg[0] || strcmp(ex->hash, hexarg) == 0)) {
            low_pf("{} is already declared from \"{}\" (pinned {:.12}…) in {} — nothing to add\n", proven_arg_cstr(name), proven_arg_cstr(source),
                   proven_arg_cstr(ex->hash), proven_arg_cstr(pkg.path));
            return 0;
        }
        if (ex) {
            low_fpf(low_stderr(), "lowentc add: E-PKG-DUP: `{}` is already declared in {} (line {}: from \"{}\") — nothing was downloaded or "
                    "changed; edit the existing line on purpose\n", proven_arg_cstr(name), proven_arg_cstr(pkg.path), PROVEN_ARG((unsigned)ex->line), proven_arg_cstr(ex->source));
            return 1;
        }
        if (strcmp(g_cli_cfg.policy, "local-only") == 0) {
            low_fpf(low_stderr(), "lowentc add: E-POLICY-LOCAL: `{}` is a URL and the policy is local-only (lowpm.local / ~/.lowent/config) — "
                    "nothing was downloaded. Vendor the file and add its path, or change the policy on purpose\n", proven_arg_cstr(source));
            return 1;
        }
        bool tty = isatty(0) != 0;
        if (!hexarg[0] && !tty) {
            low_fpf(low_stderr(), "lowentc add: a URL dependency is recorded with its content hash, and the FIRST hash is a person's "
                    "decision — there is no terminal to ask on, so nothing was downloaded. Give the hash you already have:\n");
            add_usage();
            return 2;
        }
        char cp[600];
        if (hexarg[0]) {
            if (!cache_fetch(name, source, hexarg, cp)) return 1;   // 미러 · 원본 · 해시 대조 — 맞는 바이트만 캐시에 든다
            low_put(hex, sizeof hex, "{}", proven_arg_cstr(hexarg));
        } else {
            char base[500], tmp[700];
            if (!low_cache_dir("", base, sizeof base)) { low_fpf(low_stderr(), "E-PKG-FETCH: no HOME — nowhere to keep the content cache\n"); return 1; }
            low_put(tmp, sizeof tmp, "{}/.add.{}", proven_arg_cstr(base), PROVEN_ARG((int)getpid()));
            if (!fetch_url(source, tmp)) {
                remove(tmp);
                low_fpf(low_stderr(), "E-PKG-FETCH: cannot download `{}` from {} (curl/wget failed) — nothing was changed\n", proven_arg_cstr(name), proven_arg_cstr(source));
                return 1;
            }
            proven_byte_t *b = NULL; proven_size_t n = 0;
            if (!read_file(tmp, &b, &n)) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: downloaded but cannot read {}\n", proven_arg_cstr(tmp)); return 1; }
            hash_hex(b, n, hex);
            char mn[64] = { 0 };
            bool hasmod = mod_name_of(b, n, mn, sizeof mn);
            low_free(b);
            if (!hasmod || strcmp(mn, name) != 0) {
                remove(tmp);
                low_fpf(low_stderr(), "lowentc add: E-ADD-NAME: {} declares {}{}{} — you asked for `{}`. Nothing was recorded\n", proven_arg_cstr(source),
                        proven_arg_cstr(hasmod ? "`module " : "no module"), proven_arg_cstr(hasmod ? mn : ""), proven_arg_cstr(hasmod ? "`" : ""), proven_arg_cstr(name));
                return 1;
            }
            low_fpf(low_stderr(), "  name    {}\n  source  {}\n  BLAKE3  {}\n"
                    "  This is the first time this content is pinned: nothing yet says who published it — only that these are the bytes the\n"
                    "  server sent now. Record it in {}? [y/N] ", proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex), proven_arg_cstr(pkg.path));
            low_flush_std();
            char ans[16]; size_t an = 0; char c;
            while (low_stdin_read(&c, 1) == 1 && c != '\n') if (an + 1 < sizeof ans) ans[an++] = c;
            ans[an] = 0;
            if (!(strcmp(ans, "y") == 0 || strcmp(ans, "Y") == 0 || strcmp(ans, "yes") == 0)) {
                remove(tmp);
                low_fpf(low_stderr(), "\nlowentc add: not recorded — {} and the lock file are unchanged\n", proven_arg_cstr(pkg.path));
                return 1;
            }
            low_put(cp, sizeof cp, "{}/{}.low", proven_arg_cstr(base), proven_arg_cstr(hex));
            if (file_exists(cp)) remove(tmp);   // 내용 주소 — 같은 이름이면 같은 바이트다
            else if (rename(tmp, cp) != 0) { remove(tmp); low_fpf(low_stderr(), "E-PKG-FETCH: cannot place {} into the cache\n", proven_arg_cstr(name)); return 1; }
        }
        // 받은 (확인한) 바이트의 모듈 이름 — `--hash` 길도 같은 질문을 한다
        proven_byte_t *cb = NULL; proven_size_t cn = 0; char mn[64] = { 0 };
        if (!read_file(cp, &cb, &cn)) { low_fpf(low_stderr(), "E-PKG-FETCH: cannot read {}\n", proven_arg_cstr(cp)); return 1; }
        bool hasmod = mod_name_of(cb, cn, mn, sizeof mn);
        low_free(cb);
        if (!hasmod || strcmp(mn, name) != 0) {
            low_fpf(low_stderr(), "lowentc add: E-ADD-NAME: {} declares {}{}{} — you asked for `{}`. Nothing was recorded\n", proven_arg_cstr(source),
                    proven_arg_cstr(hasmod ? "`module " : "no module"), proven_arg_cstr(hasmod ? mn : ""), proven_arg_cstr(hasmod ? "`" : ""), proven_arg_cstr(name));
            return 1;
        }
        if (!policy_sig_ok(name, source, cp)) return 1;
    }
    int w = add_write(pkg.path, pkg.dir, name, source, hex);
    if (w == 3) { low_pf("{} is already declared from \"{}\" (pinned {:.12}…) in {} — nothing to add\n", proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex), proven_arg_cstr(pkg.path)); return 0; }
    if (w != 0) return 1;
    low_pf("added {} from \"{}\" (pinned {:.12}…) to {}\n", proven_arg_cstr(name), proven_arg_cstr(source), proven_arg_cstr(hex), proven_arg_cstr(pkg.path));
    return 0;
}
