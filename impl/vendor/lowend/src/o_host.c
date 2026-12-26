/* o_host.c - see o_host.h. */
#if !defined(_POSIX_C_SOURCE) || _POSIX_C_SOURCE < 200809L
#undef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "o_host.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

char *o_cat(g_arena *a, const char *const *parts, size_t n) {
    size_t len = 1;
    for (size_t k = 0; k < n; k++) len += strlen(parts[k]);
    void *p;
    if (g_arena_alloc(a, len, 1, &p) != G_OK) return nullptr;
    char *s = p, *e = s;
    for (size_t k = 0; k < n; k++) {
        size_t l = strlen(parts[k]);
        memcpy(e, parts[k], l);
        e += l;
    }
    *e = '\0';
    return s;
}

/* A buffer that keeps the first max bytes of what comes; ends in a NUL. */
typedef struct {
    char *p;
    size_t len, max;
} kept;
[[maybe_unused]] static void keep(kept *k, const char *p, size_t n) {
    size_t take = n < k->max - k->len ? n : k->max - k->len;
    memcpy(k->p + k->len, p, take);
    k->len += take;
    k->p[k->len] = '\0';
}
[[maybe_unused]] static bool keep_begin(kept *k, size_t max, g_arena *a) {
    void *p;
    if (g_arena_alloc(a, max + 1, 1, &p) != G_OK) return false;
    *k = (kept){.p = p, .max = max};
    k->p[0] = '\0';
    return true;
}

#ifdef _WIN32
/* ---- Windows ------------------------------------------------------------------------------- */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <fcntl.h>
#include <io.h>
#include <shellapi.h>
#include <wchar.h>

/* s as UTF-16, or u as UTF-8, from malloc. */
static wchar_t *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : nullptr;
    if (w) (void)MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
static char *narrow(const wchar_t *u) {
    int n = WideCharToMultiByte(CP_UTF8, 0, u, -1, nullptr, 0, nullptr, nullptr);
    char *s = n > 0 ? malloc((size_t)n) : nullptr;
    if (s) (void)WideCharToMultiByte(CP_UTF8, 0, u, -1, s, n, nullptr, nullptr);
    return s;
}

void o_host_begin(int *argc, char ***argv) {
    (void)_setmode(_fileno(stdout), _O_BINARY);
    (void)_setmode(_fileno(stderr), _O_BINARY);
    int n = 0;
    wchar_t **w = CommandLineToArgvW(GetCommandLineW(), &n);
    char **v = w ? calloc((size_t)n + 1, sizeof *v) : nullptr;
    bool ok = v != nullptr;
    for (int k = 0; ok && k < n; k++) ok = (v[k] = narrow(w[k])) != nullptr;
    if (w) LocalFree(w);
    if (ok) *argc = n, *argv = v; /* to the end of the program */
}

FILE *o_fopen(const char *path, const char *mode) {
    wchar_t *p = wide(path), *m = wide(mode);
    FILE *f = p && m ? _wfopen(p, m) : nullptr;
    int e = p && m ? errno : ENOMEM;
    free(p), free(m);
    errno = e;
    return f;
}

int o_remove(const char *path) {
    wchar_t *p = wide(path);
    int r = p ? _wremove(p) : -1;
    free(p);
    return r;
}

const char *o_getenv(const char *name, g_arena *a) {
    wchar_t *n = wide(name);
    const wchar_t *v = n ? _wgetenv(n) : nullptr;
    char *s = v ? narrow(v) : nullptr;
    const char *out = s ? O_CAT(a, s) : nullptr;
    free(n), free(s);
    return out;
}

bool o_is_file(const char *path, bool program) {
    (void)program; /* what CreateProcess cannot start it says so */
    wchar_t *p = wide(path);
    DWORD at = p ? GetFileAttributesW(p) : INVALID_FILE_ATTRIBUTES;
    free(p);
    return at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
}

const char *o_cwd(g_arena *a, const char **why) {
    DWORD n = GetCurrentDirectoryW(0, nullptr);
    wchar_t *w = n ? malloc(n * sizeof *w) : nullptr;
    DWORD got = w ? GetCurrentDirectoryW(n, w) : 0;
    char *s = got && got < n ? narrow(w) : nullptr;
    const char *out = s ? O_CAT(a, s) : nullptr;
    free(w), free(s);
    if (!out) *why = "could not read the working directory";
    return out;
}

char o_path_sep(void) { return ';'; }
static bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool o_is_absolute(const char *p) {
    return (letter(p[0]) && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) || (p[0] == '\\' && p[1] == '\\');
}
bool o_is_path(const char *v) { return strpbrk(v, "/\\:") != nullptr; }
const char *o_program_end(void) { return ".exe"; }

bool o_fits_c(const char *s) {
    wchar_t *w = wide(s);
    BOOL lost = FALSE;
    bool utf8 = GetACP() == CP_UTF8; /* holds every letter, and does not take the question */
    int n = w ? WideCharToMultiByte(CP_ACP, utf8 ? 0 : WC_NO_BEST_FIT_CHARS, w, -1, nullptr, 0, nullptr, utf8 ? nullptr : &lost) : 0;
    free(w);
    return n > 0 && !lost;
}

/* The command line that a C program, and CommandLineToArgvW, read back as argv: every argument in quotes;
 * a quote inside, and backslashes before a quote, take a backslash more each. */
static wchar_t *command_line(const char *const *argv) {
    size_t cap = 1;
    for (size_t k = 0; argv[k]; k++) cap += 2 * strlen(argv[k]) + 3;
    char *line = malloc(cap), *o = line;
    if (!line) return nullptr;
    for (size_t k = 0; argv[k]; k++) {
        if (k) *o++ = ' ';
        *o++ = '"';
        size_t slashes = 0;
        for (const char *s = argv[k]; *s; s++) {
            if (*s == '"')
                for (slashes++; slashes; slashes--) *o++ = '\\';
            slashes = *s == '\\' ? slashes + 1 : 0;
            *o++ = *s;
        }
        for (; slashes; slashes--) *o++ = '\\';
        *o++ = '"';
    }
    *o = '\0';
    wchar_t *w = wide(line);
    free(line);
    return w;
}

/* LC_ALL=C and the names without which Windows programs do not start or find a place for a file to work in, in
 * the order Windows wants them. */
static wchar_t *environment(void) {
    static const wchar_t *const names[] = {L"LC_ALL", L"SystemRoot", L"TEMP", L"TMP"};
    size_t cap = 2;
    for (size_t k = 0; k < 4; k++) {
        const wchar_t *v = k ? _wgetenv(names[k]) : L"C";
        if (v) cap += wcslen(names[k]) + wcslen(v) + 2;
    }
    wchar_t *env = malloc(cap * sizeof *env), *o = env;
    for (size_t k = 0; env && k < 4; k++) {
        const wchar_t *v = k ? _wgetenv(names[k]) : L"C";
        if (!v) continue;
        wcscpy(o, names[k]), o += wcslen(o);
        *o++ = L'=';
        wcscpy(o, v), o += wcslen(o) + 1;
    }
    if (env) *o = L'\0';
    return env;
}

static g_err not_started(const char *path, DWORD e, g_arena *a, const char **why) {
    char n[16];
    (void)snprintf(n, sizeof n, "%lu", (unsigned long)e);
    *why = O_CAT(a, "could not start ", path, ": ", e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? "no such file" : e == ERROR_BAD_EXE_FORMAT ? "not a program for this Windows" : "Windows error ",
                 e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_BAD_EXE_FORMAT ? "" : n);
    return *why ? G_OK : G_ERR_NOMEM;
}

g_err o_spawn(const char *path, const char *const *argv, size_t max, g_arena *a, o_result *r, const char **why) {
    *why = nullptr;
    *r = (o_result){0};
    kept k;
    if (!keep_begin(&k, max, a)) return G_ERR_NOMEM;
    wchar_t *app = wide(path), *line = command_line(argv), *env = environment();
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
    HANDLE rd = nullptr, wr = nullptr, in = INVALID_HANDLE_VALUE;
    PROCESS_INFORMATION pi = {0};
    g_err e = G_OK;
    if (!app || !line || !env) {
        e = G_ERR_NOMEM;
        goto done;
    }
    if (!CreatePipe(&rd, &wr, &sa, 0) || !SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0) ||
        (in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr)) == INVALID_HANDLE_VALUE) {
        e = not_started(path, GetLastError(), a, why);
        goto done;
    }
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = in, .hStdOutput = wr, .hStdError = wr};
    if (!CreateProcessW(app, line, nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT, env, nullptr, &si, &pi)) {
        e = not_started(path, GetLastError(), a, why);
        goto done;
    }
    (void)CloseHandle(wr), wr = nullptr; /* the end is seen when the program has closed its own */
    char buf[1024];
    for (DWORD got = 0; ReadFile(rd, buf, sizeof buf, &got, nullptr) && got > 0;) keep(&k, buf, got);
    DWORD st = 0;
    if (WaitForSingleObject(pi.hProcess, INFINITE) != WAIT_OBJECT_0 || !GetExitCodeProcess(pi.hProcess, &st)) {
        *why = O_CAT(a, "lost ", path);
        e = *why ? G_OK : G_ERR_NOMEM;
        goto done;
    }
    *r = (o_result){.exited = true, .status = (int)st, .out = k.p, .len = k.len};
done:
    if (pi.hProcess) (void)CloseHandle(pi.hProcess), (void)CloseHandle(pi.hThread);
    if (rd) (void)CloseHandle(rd);
    if (wr) (void)CloseHandle(wr);
    if (in != INVALID_HANDLE_VALUE) (void)CloseHandle(in);
    free(app), free(line), free(env);
    return e;
}

#else
/* ---- everywhere else ----------------------------------------------------------------------- */

void o_host_begin(int *argc, char ***argv) { (void)argc, (void)argv; }
FILE *o_fopen(const char *path, const char *mode) { return fopen(path, mode); }
int o_remove(const char *path) { return remove(path); }
const char *o_getenv(const char *name, g_arena *a) {
    const char *v = getenv(name);
    return v ? O_CAT(a, v) : nullptr;
}
char o_path_sep(void) { return ':'; }
bool o_is_absolute(const char *p) { return p[0] == '/'; }
bool o_is_path(const char *v) { return strchr(v, '/') != nullptr; }
const char *o_program_end(void) { return ""; }
bool o_fits_c(const char *s) { return s != nullptr; }

#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

bool o_is_file(const char *path, bool program) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, program ? X_OK : R_OK) == 0;
}

const char *o_cwd(g_arena *a, const char **why) {
    char cwd[4096];
    if (getcwd(cwd, sizeof cwd)) return O_CAT(a, cwd);
    *why = O_CAT(a, "could not read the working directory: ", strerror(errno));
    return nullptr;
}

g_err o_spawn(const char *path, const char *const *argv, size_t max, g_arena *a, o_result *r, const char **why) {
    *why = nullptr;
    *r = (o_result){0};
    kept k;
    if (!keep_begin(&k, max, a)) return G_ERR_NOMEM;
    char *envp[] = {(char *)"LC_ALL=C", nullptr};
    int fd[2];
    if (pipe(fd) != 0) {
        *why = O_CAT(a, "could not make a pipe for ", path, ": ", strerror(errno));
        return *why ? G_OK : G_ERR_NOMEM;
    }
    (void)fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(fd[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    pid_t pid = 0;
    int e = posix_spawn_file_actions_init(&fa);
    if (e == 0) {
        if (!e) e = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        if (!e) e = posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
        if (!e) e = posix_spawn_file_actions_adddup2(&fa, fd[1], 2);
        if (!e) e = posix_spawn(&pid, path, &fa, nullptr, (char *const *)(uintptr_t)argv, envp);
        posix_spawn_file_actions_destroy(&fa);
    }
    close(fd[1]);
    if (e != 0) {
        close(fd[0]);
        *why = O_CAT(a, "could not start ", path, ": ", strerror(e));
        return *why ? G_OK : G_ERR_NOMEM;
    }
    for (;;) { /* read to the end */
        char buf[1024];
        ssize_t got = read(fd[0], buf, sizeof buf);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        keep(&k, buf, (size_t)got);
    }
    close(fd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) {
            *why = O_CAT(a, "lost ", path, ": ", strerror(errno));
            return *why ? G_OK : G_ERR_NOMEM;
        }
    r->exited = WIFEXITED(st);
    r->status = r->exited ? WEXITSTATUS(st) : 0;
    r->signal = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
    r->out = k.p;
    r->len = k.len;
    return G_OK;
}

#else /* neither POSIX nor Windows */

bool o_is_file(const char *path, bool program) {
    FILE *f = program ? nullptr : fopen(path, "rb");
    if (f) (void)fclose(f);
    return program || f;
}
const char *o_cwd(g_arena *a, const char **why) {
    (void)a;
    *why = "this host does not say its working directory";
    return nullptr;
}
g_err o_spawn(const char *path, const char *const *argv, size_t max, g_arena *a, o_result *r, const char **why) {
    (void)path, (void)argv, (void)max, (void)a;
    *r = (o_result){0};
    *why = "this host cannot start outside tools (lowend starts them on POSIX hosts and on Windows)";
    return G_OK;
}
#endif
#endif
