/* main_dev.c — `lowentc build --dev`: C 를 모듈마다 따로 짓고 바뀐 조각만 다시 번역한다 (RFC-0194 §4 D · 2026-12-29).
 *
 *   조각은 `--emit-c-parts` 가 낸다(low_cbe_split.c). 조각의 글 · cc 의 판 · 옵션의 해시가 열쇠이고, 목적 파일은 ~/.lowent/cache/build/o-<열쇠>.o 에 남는다.
 *   바뀐 조각은 코어 수만큼 나란히 번역한다. 최적화는 `-O1` 이고 모듈을 넘는 펼치기가 없어 배포용(`build`)보다 느리게 돈다 — 답은 같다.
 *   ★ 어느 조각이든 번역이나 잇기가 실패하면 아무것도 지은 척하지 않고 1 을 답한다: 부르는 쪽이 까닭을 말하고 통째로 짓는다.
 */
#include "main_priv.h"

#define DEV_FLAGS "-O1 -w -ffp-contract=off"

// 검사(`--check`)와 나란히 조각을 낸다 — 검사가 거절하면 부르는 쪽이 버린다.
pid_t dev_emit(const char *self, const low_argv_t *pass, const char *entry, const char *file) {
    low_argv_t a = { 0 };
    low_argv_add(&a, self); low_argv_join(&a, pass);
    low_argv_addv(&a, LOW_ARGV("--emit-c-parts", entry));
    const pid_t p = low_run_start(&a, file, LOW_RUN_NOERR);
    low_argv_free(&a);
    return p;
}
/* 나란히 도는 번역 하나 — 끝나면 목적 파일을 제자리로 옮긴다(함께 도는 다른 빌드가 반쪽 파일을 잇지 않게) */
typedef struct { pid_t pid; char c[760], tmp[768], obj[736]; } dev_job_t;
#define DEV_JOBS 16
static bool dev_reap(dev_job_t *j) {
    bool ok = low_run_wait(j->pid) == 0;
    if (ok) ok = rename(j->tmp, j->obj) == 0;
    remove(j->c);
    if (!ok) remove(j->tmp);
    return ok;
}
static bool dev_compile(dev_job_t *j, const proven_byte_t *text, size_t n) {
    low_put(j->tmp, sizeof j->tmp, "{}.o", proven_arg_cstr(j->c));
    if (!low_write_whole(j->c, text, n, 0644)) return false;
    low_argv_t a = { 0 };
    low_argv_add(&a, "cc"); low_argv_words(&a, DEV_FLAGS);
    low_argv_addv(&a, LOW_ARGV("-c", j->c, "-o", j->tmp));
    j->pid = low_run_start(&a, NULL, 0);
    low_argv_free(&a);
    if (j->pid <= 0) remove(j->c);
    return j->pid > 0;
}
int build_dev(pid_t emit, const char *file, const char *bin, const low_argv_t *ld) {
    proven_byte_t *b = NULL; proven_size_t n = 0;
    char base[600];
    if (low_run_wait(emit) != 0 || !low_cache_dir("build", base, sizeof base) || !read_file(file, &b, &n)) { remove(file); return 1; }
    remove(file);
    char *ver = NULL;
    low_argv_t va = { 0 };
    low_argv_addv(&va, LOW_ARGV("cc", "--version"));
    (void)low_run_read(&va, LOW_RUN_NOERR, &ver); low_argv_free(&va);
    if (!ver) { low_free(b); return 1; }
    ver[strcspn(ver, "\n")] = 0;   // 첫 줄
    const proven_size_t vn = strlen(ver), tl = strlen(LOW_CBE_PART);
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN); if (ncpu < 1) ncpu = 1; if (ncpu > DEV_JOBS) ncpu = DEV_JOBS;
    proven_size_t np = 0, built = 0; low_argv_t link = { 0 }; low_argv_add(&link, "cc"); bool ok = n > tl && memcmp(b, LOW_CBE_PART, tl) == 0;
    dev_job_t *jobs = (dev_job_t *)low_zalloc(DEV_JOBS, sizeof *jobs); proven_size_t head = 0, tail = 0;   // 차례대로 거둔다
    if (!jobs) ok = false;
    for (proven_size_t i = 0; ok && i < n; np++) {
        proven_size_t j = i + tl;   // 다음 조각의 첫 줄까지
        while (j < n && !(b[j] == '\n' && j + 1 + tl <= n && memcmp(b + j + 1, LOW_CBE_PART, tl) == 0)) j++;
        if (j < n) j++;
        proven_byte_t *mix = (proven_byte_t *)low_alloc(j - i + vn + sizeof DEV_FLAGS);
        if (!mix) { ok = false; break; }
        memcpy(mix, b + i, j - i); memcpy(mix + (j - i), ver, vn); memcpy(mix + (j - i) + vn, DEV_FLAGS, sizeof DEV_FLAGS);
        char key[65] = { 0 }, obj[736];
        hash_hex(mix, j - i + vn + sizeof DEV_FLAGS, key); low_free(mix);
        low_put(obj, sizeof obj, "{}/o-{}.o", proven_arg_cstr(base), proven_arg_cstr(key));
        low_argv_add(&link, obj);
        if (!file_exists(obj)) {
            if (tail - head >= (proven_size_t)ncpu) ok = dev_reap(&jobs[head++ % DEV_JOBS]) && ok;
            dev_job_t *jb = &jobs[tail % DEV_JOBS];
            low_put(jb->obj, sizeof jb->obj, "{}", proven_arg_cstr(obj));
            low_put(jb->c, sizeof jb->c, "{}/o-{}.{}.c", proven_arg_cstr(base), proven_arg_cstr(key), PROVEN_ARG((int)getpid()));
            if (ok && dev_compile(jb, b + i, j - i)) { tail++; built++; } else ok = false;
        }
        i = j;
    }
    while (head < tail) ok = dev_reap(&jobs[head++ % DEV_JOBS]) && ok;
    low_free(jobs); low_free(b); low_free(ver);
    if (ok) {
        low_argv_addv(&link, LOW_ARGV("-o", bin));
        low_argv_join(&link, ld); low_argv_add(&link, "-lm");
        ok = low_run(&link, NULL, 0) == 0;
    }
    low_argv_free(&link);
    if (!ok) return 1;
    low_pf("built {} (dev: {} of {} parts compiled)\n", proven_arg_cstr(bin), PROVEN_ARG((size_t)built), PROVEN_ARG((size_t)np));
    return 0;
}
