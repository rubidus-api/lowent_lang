/* main_dev.c — `lowentc build --dev`: C 를 모듈마다 따로 짓고 바뀐 조각만 다시 번역한다 (RFC-0194 §4 D · 2026-12-29).
 *
 *   조각은 `--emit-c-parts` 가 낸다(low_cbe_split.c). 조각의 글 · cc 의 판 · 옵션의 해시가 열쇠이고, 목적 파일은 ~/.lowent/cache/build/o-<열쇠>.o 에 남는다.
 *   바뀐 조각은 코어 수만큼 나란히 번역한다. 최적화는 `-O1` 이고 모듈을 넘는 펼치기가 없어 배포용(`build`)보다 느리게 돈다 — 답은 같다.
 *   ★ 어느 조각이든 번역이나 잇기가 실패하면 아무것도 지은 척하지 않고 1 을 답한다: 부르는 쪽이 까닭을 말하고 통째로 짓는다.
 */
#include "main_priv.h"

#define DEV_FLAGS "-O1 -w -ffp-contract=off"

static pid_t dev_start(const char *cmd) {
    const pid_t p = fork();
    if (p == 0) _exit(low_system(cmd) == 0 ? 0 : 1);
    return p;
}
// 검사(`--check`)와 나란히 조각을 낸다 — 검사가 거절하면 부르는 쪽이 버린다.
pid_t dev_emit(const char *self, const char *pass, const char *entry, const char *file) {
    char cmd[4096];
    low_bfmt(cmd, sizeof cmd, "\"{}\"{} --emit-c-parts \"{}\" > \"{}\" 2>/dev/null", proven_arg_cstr(self), proven_arg_cstr(pass), proven_arg_cstr(entry), proven_arg_cstr(file));
    return dev_start(cmd);
}
static bool dev_ok(pid_t p) { int st = 0; return p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0; }

int build_dev(pid_t emit, const char *file, const char *bin, const char *ld) {
    const char *home = getenv("HOME");
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!dev_ok(emit) || !home || !home[0] || strlen(home) > 400 || !read_file(file, &b, &n)) { remove(file); return 1; }
    remove(file);
    char base[600], ver[256] = { 0 };
    static const char *const sub[] = { "/.lowent", "/.lowent/cache", "/.lowent/cache/build" };
    for (int i = 0; i < 3; i++) { low_bfmt(base, sizeof base, "{}{}", proven_arg_cstr(home), proven_arg_cstr(sub[i])); mkdir(base, 0755); }
    FILE *vp = low_popen("cc --version 2>/dev/null", "r");
    if (vp) { if (!fgets(ver, sizeof ver, vp)) ver[0] = 0; pclose(vp); }
    const proven_size_t vn = strlen(ver), tl = strlen(LOW_CBE_PART);
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN); if (ncpu < 1) ncpu = 1; if (ncpu > 16) ncpu = 16;
    proven_size_t np = 0, built = 0, on = 0, ocap = 0; char *objs = NULL; bool ok = n > tl && memcmp(b, LOW_CBE_PART, tl) == 0;
    long run = 0;
    for (proven_size_t i = 0; ok && i < n; np++) {
        proven_size_t j = i + tl;   // 다음 조각의 첫 줄까지
        while (j < n && !(b[j] == '\n' && j + 1 + tl <= n && memcmp(b + j + 1, LOW_CBE_PART, tl) == 0)) j++;
        if (j < n) j++;
        proven_byte_t *mix = (proven_byte_t *)low_alloc(j - i + vn + sizeof DEV_FLAGS);
        if (!mix) { ok = false; break; }
        memcpy(mix, b + i, j - i); memcpy(mix + (j - i), ver, vn); memcpy(mix + (j - i) + vn, DEV_FLAGS, sizeof DEV_FLAGS);
        char key[65] = { 0 }, obj[736], cfile[760], cmd[4096];
        hash_hex(mix, j - i + vn + sizeof DEV_FLAGS, key); low_free(mix);
        low_bfmt(obj, sizeof obj, "{}/o-{}.o", proven_arg_cstr(base), proven_arg_cstr(key));
        LOW_FIT(objs, ocap, on + strlen(obj) + 8);
        on += (proven_size_t)low_bfmt(objs + on, ocap - on, " \"{}\"", proven_arg_cstr(obj));
        if (!file_exists(obj)) {
            low_bfmt(cfile, sizeof cfile, "{}/o-{}.{}.c", proven_arg_cstr(base), proven_arg_cstr(key), PROVEN_ARG((int)getpid()));
            const int fd = open(cfile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            proven_size_t w = i; while (fd >= 0 && w < j) { const ssize_t k = write(fd, b + w, j - w); if (k <= 0) break; w += (proven_size_t)k; }
            if (fd >= 0) close(fd);
            if (w < j) { remove(cfile); ok = false; break; }
            // 다 지은 뒤에 제자리로 옮긴다 — 함께 도는 다른 빌드가 반쪽 파일을 잇지 않게
            low_bfmt(cmd, sizeof cmd, "cc " DEV_FLAGS " -c \"{}\" -o \"{}.o\" && mv -f \"{}.o\" \"{}\"; r=$?; rm -f \"{}\" \"{}.o\"; exit $r", proven_arg_cstr(cfile), proven_arg_cstr(cfile),
                     proven_arg_cstr(cfile), proven_arg_cstr(obj), proven_arg_cstr(cfile), proven_arg_cstr(cfile));
            if (run >= ncpu) { int st = 0; if (wait(&st) > 0) { run--; ok = ok && WIFEXITED(st) && WEXITSTATUS(st) == 0; } }
            if (dev_start(cmd) > 0) { run++; built++; } else ok = false;
        }
        i = j;
    }
    for (int st = 0; run > 0 && wait(&st) > 0; run--) ok = ok && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    low_free(b);
    if (ok) {
        const proven_size_t cap = on + strlen(bin) + strlen(ld) + 64; char *cmd = (char *)low_alloc(cap);
        ok = cmd != NULL;
        if (ok) { low_bfmt(cmd, cap, "cc{} -o \"{}\" {} -lm", proven_arg_cstr(objs), proven_arg_cstr(bin), proven_arg_cstr(ld)); ok = low_system(cmd) == 0; low_free(cmd); }
    }
    low_free(objs);
    if (!ok) return 1;
    low_pf("built {} (dev: {} of {} parts compiled)\n", proven_arg_cstr(bin), PROVEN_ARG((size_t)built), PROVEN_ARG((size_t)np));
    return 0;
}
