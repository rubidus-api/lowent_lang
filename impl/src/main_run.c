/* main_run.c — 다른 도구를 돌리는 길 하나 (RFC-0197 F1).
 *
 *   ★★★ 셸을 쓰지 않는다. 전에는 명령을 글로 이어 `system` · `popen` 에 주었고, 그 글에 `pkg.low` 의 이름 · 타깃, 소스 파일의 이름,
 *   `link … from` 의 라이브러리가 그대로 들어갔다 — 받은 패키지를 짓는 것만으로 그 안의 셸 명령이 돌았다(P2-1 · P2-2).
 *   ⇒ 인자는 늘 배열로 간다. 파이프 · 되돌림(`>`) · `&&` 이 하던 일은 여기의 함수가 한다.
 */
#include "main_priv.h"
#include <spawn.h>
extern char **environ;

void low_argv_addn(low_argv_t *a, const char *s, size_t n) {
    LOW_FIT(a->v, a->cap, a->n + 2);
    size_t zc = 0; char *z = NULL;
    LOW_FIT(z, zc, n + 1);
    memcpy(z, s, n); z[n] = 0;
    a->v[a->n++] = z; a->v[a->n] = NULL;
}
void low_argv_add(low_argv_t *a, const char *s) { low_argv_addn(a, s, strlen(s)); }
void low_argv_addv(low_argv_t *a, const char *const *v) { for (; *v; v++) low_argv_add(a, *v); }
void low_argv_join(low_argv_t *a, const low_argv_t *b) { for (size_t i = 0; i < b->n; i++) low_argv_add(a, b->v[i]); }
/* 빈칸으로 가른 낱말들(`--emit-ld` 의 줄) */
void low_argv_words(low_argv_t *a, const char *s) {
    while (*s) {
        s += strspn(s, " \t\r\n");
        const size_t n = strcspn(s, " \t\r\n");
        if (n) low_argv_addn(a, s, n);
        s += n;
    }
}
bool low_argv_has(const low_argv_t *a, const char *s) { for (size_t i = 0; i < a->n; i++) if (!strcmp(a->v[i], s)) return true; return false; }
/* 그 손잡이의 값 — 여럿이면 마지막 것(`--check` 와 같다) */
const char *low_argv_opt(const low_argv_t *a, const char *s) {
    const char *r = NULL;
    for (size_t i = 0; i + 1 < a->n; i++) if (!strcmp(a->v[i], s)) r = a->v[i + 1];
    return r;
}
void low_argv_free(low_argv_t *a) {
    for (size_t i = 0; i < a->n; i++) low_free(a->v[i]);
    low_free(a->v);
    *a = (low_argv_t){ 0 };
}

/* 시작만 한다. out 이 있으면 표준 출력을 그 파일로, outfd 가 0 이상이면 그리로. 못 시작하면 -1. */
static pid_t run_spawn(const low_argv_t *a, const char *out, int outfd, int closefd, unsigned how) {
    if (!a->n) return -1;
    low_flush_std();
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) return -1;
    int e = 0;
    if (out) e |= posix_spawn_file_actions_addopen(&fa, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    else if (outfd >= 0) e |= posix_spawn_file_actions_adddup2(&fa, outfd, 1);
    else if (how & LOW_RUN_NOOUT) e |= posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    if (how & LOW_RUN_MERGE) e |= posix_spawn_file_actions_adddup2(&fa, 1, 2);
    else if (how & LOW_RUN_NOERR) e |= posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    if (outfd > 2) e |= posix_spawn_file_actions_addclose(&fa, outfd);
    if (closefd > 2) e |= posix_spawn_file_actions_addclose(&fa, closefd);
    pid_t pid = -1;
    if (e || posix_spawnp(&pid, a->v[0], &fa, NULL, a->v, environ) != 0) pid = -1;
    posix_spawn_file_actions_destroy(&fa);
    return pid;
}
pid_t low_run_start(const low_argv_t *a, const char *out, unsigned how) { return run_spawn(a, out, -1, -1, how); }
/* 끝나기를 기다려 종료 코드를 돌려준다. 신호로 죽었거나 시작하지 못했으면 -1. */
int low_run_wait(pid_t pid) {
    if (pid <= 0) return -1;
    int st;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
int low_run(const low_argv_t *a, const char *out, unsigned how) { return low_run_wait(low_run_start(a, out, how)); }
/* 표준 출력을 모두 받는다(끝에 0 이 붙는다 · 부른 쪽이 low_free). */
int low_run_read(const low_argv_t *a, unsigned how, char **text) {
    *text = NULL;
    int fd[2];
    if (pipe(fd) != 0) return -1;
    const pid_t pid = run_spawn(a, NULL, fd[1], fd[0], how);
    close(fd[1]);
    char *b = NULL; size_t n = 0, cap = 0;
    LOW_FIT(b, cap, 1);
    while (pid > 0) {
        LOW_FIT(b, cap, n + 4097);
        const ssize_t k = read(fd[0], b + n, 4096);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        n += (size_t)k;
    }
    close(fd[0]);
    b[n] = 0; *text = b;
    return low_run_wait(pid);
}

void low_put_long(const char *text, size_t cap) {
    low_fpf(low_stderr(), "lowentc: a path, name or setting is longer than the {} bytes this tool keeps for it, and a shortened one would name something else. "
                          "It begins: {}\n", PROVEN_ARG((size_t)(cap - 1)), low_sv(text, (int)(cap - 1 < 80 ? cap - 1 : 80)));
    exit(2);
}
/* 한 번에 나타나는 쓰기 — 곁에 다 쓴 다음 이름을 바꾼다. 쓰다 실패하면 옛 파일이 그대로 남는다. */
bool low_write_whole(const char *path, const void *p, size_t n, mode_t mode) {
    const size_t L = strlen(path);
    char *tmp = NULL; size_t tc = 0;
    LOW_FIT(tmp, tc, L + 32);
    low_put(tmp, tc, "{}.tmp.{}", proven_arg_cstr(path), PROVEN_ARG((int)getpid()));
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, mode);
    bool ok = fd >= 0;
    for (size_t w = 0; ok && w < n; ) {
        const ssize_t k = write(fd, (const char *)p + w, n - w);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) ok = false; else w += (size_t)k;
    }
    if (fd >= 0) {
        ok = fchmod(fd, mode) == 0 && ok;
        ok = close(fd) == 0 && ok;
        ok = ok && rename(tmp, path) == 0;
        if (!ok) remove(tmp);
    }
    low_free(tmp);
    return ok;
}
bool low_copy_file(const char *from, const char *to, mode_t mode) {
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file(from, &b, &n)) return false;
    const bool ok = low_write_whole(to, b, n, mode);
    low_free(b);
    return ok;
}

/* ~/.lowent/cache[/sub] — 없으면 만든다. HOME 이 없거나 길면 false. */
bool low_cache_dir(const char *sub, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0] || strlen(home) + strlen(sub) + 32 > cap) return false;
    static const char *const up[] = { "/.lowent", "/.lowent/cache" };
    for (int i = 0; i < 2; i++) { low_put(out, cap, "{}{}", proven_arg_cstr(home), proven_arg_cstr(up[i])); mkdir(out, 0755); }
    if (sub[0]) { low_put(out, cap, "{}/.lowent/cache/{}", proven_arg_cstr(home), proven_arg_cstr(sub)); mkdir(out, 0755); }
    struct stat st;
    return stat(out, &st) == 0 && S_ISDIR(st.st_mode);
}
