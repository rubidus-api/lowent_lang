/* main_test.c — `lowentc test` 의 간직한 통과 (RFC-0194 §4 C · W-20261228-2220 P8).
 *
 *   시험의 지문(low_ir_test_key)이 지난번 통과 때와 같으면 돌리지 않고 `[same]` 이라고 적는다. 간직하는 것은 **통과뿐**이다.
 *   자리: ~/.lowent/cache/test/<컴파일러와 명령줄의 지문>.txt — 한 줄에 지문 하나. 지워도 된다(다음에 모두 돈다).
 *   ★ 간직한 것을 쓸 때마다 스무 개에 하나꼴로 골라 진짜로 돌린다. 하나라도 실패하면 그 파일을 버리고 전부 다시 돌린다.
 *   ★ 컴파일러 자신을 못 읽거나(다른 운영체제) `LOW…` 환경 변수가 하나라도 있으면(실행기의 한도와 결함 주입을 바꾼다) 쓰지 않는다.
 */
#include "main_priv.h"

extern char **environ;

typedef struct { proven_byte_t *p; proven_size_t n; } known_t;
static bool known_has(const known_t *t, const char *hex) {
    for (proven_size_t i = 0; i + 65 <= t->n; i += 65) if (memcmp(t->p + i, hex, 64) == 0) return true;
    return false;
}
static void hex32(const proven_u8 h[32], char out[66]) {
    for (int i = 0; i < 32; i++) { out[2 * i] = "0123456789abcdef"[h[i] >> 4]; out[2 * i + 1] = "0123456789abcdef"[h[i] & 15]; }
    out[64] = '\n'; out[65] = 0;
}
// 씨앗: 컴파일러의 바이트 + `-` 로 시작하는 명령줄 낱말과 그 값. 파일 이름은 뺀다 — 옮긴 글의 답은 그대로다.
static bool test_seed(int argc, char **argv, proven_u8 seed[32]) {
    for (char **e = environ; e && *e; e++) if (strncmp(*e, "LOW", 3) == 0) return false;
    proven_byte_t *b = NULL; proven_size_t n = 0;
    if (!read_file("/proc/self/exe", &b, &n) || n == 0) return false;
    proven_u8 h[32]; low_blake3_256(b, n, h);
    low_free(b);
    proven_size_t cap = 33;
    for (int i = 1; i < argc; i++) cap += strlen(argv[i]) + 1;
    proven_byte_t *m = (proven_byte_t *)low_alloc(cap);
    if (!m) return false;
    memcpy(m, h, 32); n = 32;
    for (int i = 1; i < argc; i++) {
        const proven_size_t l = strlen(argv[i]);
        if (l > 4 && strcmp(argv[i] + l - 4, ".low") == 0) continue;
        memcpy(m + n, argv[i], l + 1); n += l + 1;
    }
    low_blake3_256(m, n, seed);
    low_free(m);
    return true;
}

low_ir_test_result_t run_tests_kept(const low_ir_t *ir, proven_allocator_t heap, int argc, char **argv) {
    proven_u8 seed[32]; const char *home = getenv("HOME");
    if (!home || !home[0] || strlen(home) > 400 || !test_seed(argc, argv, seed)) return low_ir_run_tests(ir, heap, true, NULL, NULL);
    char path[600], hx[66];
    static const char *const sub[] = { "/.lowent", "/.lowent/cache", "/.lowent/cache/test" };
    for (int i = 0; i < 3; i++) { low_bfmt(path, sizeof path, "{}{}", proven_arg_cstr(home), proven_arg_cstr(sub[i])); mkdir(path, 0755); }
    hex32(seed, hx); hx[32] = 0;
    low_bfmt(path, sizeof path, "{}/.lowent/cache/test/{}.txt", proven_arg_cstr(home), proven_arg_cstr(hx));
    known_t t = { 0 };
    if (!read_file(path, &t.p, &t.n)) t = (known_t){ 0 };
    if (t.n % 65) { low_free(t.p); t = (known_t){ 0 }; remove(path); }   // 쓰다 만 파일
    proven_u8 *skip = (proven_u8 *)low_alloc(3 * ir->ndefs + 1), *keys = (proven_u8 *)low_alloc(32 * ir->ndefs + 1);
    if (!skip || !keys) { low_free(skip); low_free(keys); low_free(t.p); return low_ir_run_tests(ir, heap, true, NULL, NULL); }
    proven_u8 *pass = skip + ir->ndefs, *old = pass + ir->ndefs;   // old: 0 간직할 수 없다 · 1 새것 · 2 지난번에 통과했다
    memset(skip, 0, 3 * ir->ndefs + 1);
    const unsigned pick = (unsigned)time(NULL) ^ (unsigned)getpid();
    for (proven_size_t i = 0; i < ir->ndefs; i++) {
        if (!ir->defs[i].is_test || !low_ir_test_key(ir, i, seed, keys + 32 * i)) continue;
        hex32(keys + 32 * i, hx);
        old[i] = known_has(&t, hx) ? 2 : 1;
        skip[i] = old[i] == 2 && (pick + keys[32 * i]) % 20 != 0;
    }
    low_ir_test_result_t r = low_ir_run_tests(ir, heap, true, skip, pass);
    bool lie = false;
    for (proven_size_t i = 0; i < ir->ndefs; i++) lie = lie || (old[i] == 2 && !skip[i] && !pass[i]);
    if (lie) {
        remove(path);
        low_pf("E-TEST-KEPT: a test that passed before, with the same content, failed when it was run again. The kept results are thrown away "
               "and every test runs now — this is a defect of the tool; please report it\n");
        r = low_ir_run_tests(ir, heap, true, NULL, NULL);
        if (!r.failed) r.failed = 1;
    } else {
        const int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | (t.n > 4u << 20 ? O_TRUNC : 0), 0644);   // 4 MiB 를 넘으면 비우고 다시 모은다
        for (proven_size_t i = 0; fd >= 0 && i < ir->ndefs; i++) {
            if (old[i] != 1 || !pass[i]) continue;
            hex32(keys + 32 * i, hx);
            if (write(fd, hx, 65) != 65) break;
        }
        if (fd >= 0) close(fd);
    }
    low_free(skip); low_free(keys); low_free(t.p);
    return r;
}
