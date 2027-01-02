#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
/* main_load.c — 한 단위의 파일들을 모은다: 읽기 · 매니페스트 · 잠금 파일 · `use` 가 부르는 파일(표준 모듈 · 매니페스트 · 곁의 파일).
 *   여기의 `unit_*` 는 이어서 해도 되면 -1, 끝낼 때면 종료 코드를 돌려준다. */
#include "main_priv.h"

// ═══════════════════════════════════════════════════════════════════════════
// ★★★ **의존은 이름이 아니라 내용이다** (RFC-0032 D3/D4 · RFC-0023 내용주소화)
//
//   `use math from "lib/math.low" .` — `from` 이 **어디서 오는가**를 말한다.
//   그리고 락파일(`lowent.lock`)이 **그것이 무엇인가**를 말한다: **내용의 해시**.
//
//   ★ 요점은 이것이다: **미러를 신뢰하지 않아도 무결하다.** 어디서 받았든 —
//     공개 서버든, 사설 서버든, 남의 캐시든 — **해시가 같으면 같은 패키지다.**
//     Go 의 sumdb 가 푸는 문제를 내용주소화가 **구조적으로** 없앤다.
//
//   ★★ 그리고 해시가 다르면 **거절한다**. 조용히 새 버전을 쓰는 것이 바로 공급망 사고다.
typedef struct { char *name; char hex[65]; } lock_ent_t;
static lock_ent_t *g_lock; static proven_size_t g_lockcap;
static int        g_nlock = 0;
bool       g_have_lock = false;
static char        g_lock_path[600];    // 쓸 pkg.lock 의 자리 — 매니페스트가 있을 때만 채운다
static char        g_pkg_real[4096];    // 매니페스트 폴더의 실경로(포함 파일의 잠금 이름이 그것에 상대적이다)

void lock_load(const char *path) {
    proven_byte_t *fb_ = NULL; proven_size_t fn_ = 0;   // ★ W-20261113-1122 — proven 의 파일 읽기
    if (low_read_file(path, 0, &fb_, &fn_, NULL) != 0) { low_fpf(low_stderr(), "cannot open lockfile: {}\n", proven_arg_cstr(path)); exit(2); }
    g_have_lock = true;
    // ★ RFC-0197 F4 — 줄의 길이도 항목의 수도 파일이 정한다(전엔 64 항목 · 이름 63 글자에서 조용히 끊겼다: 쓰는 쪽은 그보다 많이 적는다).
    //   이름에 빈칸이 있을 수 있으므로(포함 파일의 경로) 끝의 64 글자 해시를 먼저 뗀다.
    for (proven_size_t at = 0; at < fn_; ) {
        const char *ln = (const char *)fb_ + at;
        const char *nl = memchr(ln, '\n', fn_ - at);
        proven_size_t n = nl ? (proven_size_t)(nl - ln) : fn_ - at;
        at += n + 1;
        while (n && (ln[n - 1] == '\r' || ln[n - 1] == ' ' || ln[n - 1] == '\t')) n--;
        if (n < 66 || ln[0] == '#' || ln[n - 65] != ' ') continue;
        LOW_FIT(g_lock, g_lockcap, (proven_size_t)g_nlock + 1);
        lock_ent_t *e = &g_lock[g_nlock++];
        e->name = (char *)low_need(n - 64, 1); memcpy(e->name, ln, n - 65);
        memcpy(e->hex, ln + n - 64, 64); e->hex[64] = 0;
    }
    low_free(fb_);
}

// ★ --lock-write 의 항목은 먼저 모은다. pkg.lock **파일**은 끝에서 쓴다 — 매니페스트가 의존을 선언했거나 단위가 `include_text` 로 파일을
//   읽을 때만(락은 선언된 입력의 그림자다 · 2026-10-31 — 의존 없는 루트 매니페스트 옆에 락이 생겨 모든 하위 컴파일이 그것을 읽었다).
static char **g_lock_ents; static int g_nlock_ents; static proven_size_t g_lock_entcap;
static void lock_emit(const char *name, const char *hex) {
    low_pf("{} {}\n", proven_arg_cstr(name), proven_arg_cstr(hex));
    const proven_size_t n = strlen(name) + strlen(hex) + 2;
    LOW_FIT(g_lock_ents, g_lock_entcap, (proven_size_t)g_nlock_ents + 1);
    char *l = g_lock_ents[g_nlock_ents++] = (char *)low_need(n, 1);
    low_bfmt(l, n, "{} {}", proven_arg_cstr(name), proven_arg_cstr(hex));
}
static bool lock_file_write(bool allowed) {
    if (!allowed || !g_lock_path[0]) return true;
    static const char head[] = "# pkg.lock — content hashes (BLAKE3) of every dependency and every file read by include_text.\n"
                               "# Regenerate with: lowentc --lock-write <entry.low>\n";
    char *o = NULL; proven_size_t cap = 0, n = sizeof head - 1;
    LOW_FIT(o, cap, n); memcpy(o, head, n);
    for (int i = 0; i < g_nlock_ents; i++) {
        const proven_size_t k = strlen(g_lock_ents[i]);
        LOW_FIT(o, cap, n + k + 1); memcpy(o + n, g_lock_ents[i], k); o[n + k] = '\n'; n += k + 1;
    }
    const bool ok = low_write_whole(g_lock_path, o, n, 0644);   // 반쯤 쓴 락은 «그 의존은 잠기지 않았다» 로 읽힌다 — 다 쓴 것만 나타난다
    low_free(o);
    if (!ok) low_fpf(low_stderr(), "lowentc: could not write {}\n", proven_arg_cstr(g_lock_path));
    return ok;
}
// ★★ RFC-0015 §6.4 · §8-3 (2026-10-31 · 소유자 «다른 것들 다 진행» · W-20261031-1421) — `include_text` 의 파일.
//   ① 그 소스 파일의 폴더 안에 머문다 — 실경로로 맞대므로 심볼릭 링크로 폴더 밖을 가리켜도 거절한다.
//   ② 잠금 파일이 있으면 의존과 같이 **내용**을 고정한다: 이름은 `include:<매니페스트 폴더에서 본 경로>`(매니페스트가 없으면 실경로),
//      값은 BLAKE3. 다른 해시 = E-DEP-HASH · 없는 항목 = E-DEP-UNLOCKED. `--lock-write` 가 그 항목을 적는다.
#define INC_MAX (1024u * 1024u)
bool inc_resolve(const char *srcfile, const char *rel, char real[4096], char *why, size_t whycap) {
    char dir[4096], full[8300], dreal[4096];
    const char *sl = srcfile ? strrchr(srcfile, '/') : NULL;
    if (sl) low_put(dir, sizeof dir, "{}", low_sv(srcfile, (int)(sl - srcfile))); else low_put(dir, sizeof dir, ".");
    if (!dir[0]) low_put(dir, sizeof dir, "/");
    low_put(full, sizeof full, "{}/{}", proven_arg_cstr(dir), proven_arg_cstr(rel));
    if (!realpath(dir, dreal) || !realpath(full, real)) {
        low_bfmt(why, whycap, "`include_text`: cannot read `{:.200}` (read from the folder of this source file)", proven_arg_cstr(full));
        return false;
    }
    size_t dl = strlen(dreal);
    if (!(dl == 1 && dreal[0] == '/') && (strncmp(real, dreal, dl) != 0 || real[dl] != '/')) {
        low_bfmt(why, whycap, "`include_text \"{:.120}\"`: the path is read from the folder of this source file and stays inside it — "
                 "it leads outside through a link (RFC-0015 §6.4)", proven_arg_cstr(rel));
        return false;
    }
    return true;
}
static void inc_lock_name(const char *real, char *out, size_t cap) {
    size_t pl = strlen(g_pkg_real);
    if (pl && strncmp(real, g_pkg_real, pl) == 0 && real[pl] == '/') low_put(out, cap, "include:{}", proven_arg_cstr(real + pl + 1));
    else low_put(out, cap, "include:{}", proven_arg_cstr(real));
}
static bool inc_read(const char *real, proven_u8 **out, proven_size_t *n, char *why, size_t whycap) {
    proven_u8 *b = NULL; proven_size_t got = 0; bool err = false;   // ★ W-20261113-1122 — proven 의 파일 읽기
    if (low_read_file(real, INC_MAX + 1, &b, &got, &err) != 0) { low_bfmt(why, whycap, "`include_text`: cannot read `{:.200}`", proven_arg_cstr(real)); return false; }
    if (err || got > INC_MAX) {
        low_free(b);
        low_bfmt(why, whycap, err ? "`include_text`: reading `{:.200}` failed" : "`include_text`: `{:.200}` is larger than 1 MiB — a file read when translating holds at most that", proven_arg_cstr(real));
        return false;
    }
    *out = b; *n = got;
    return true;
}
bool inc_reader(const char *srcfile, const char *rel, proven_u8 **out, proven_size_t *n, char *why, proven_size_t whycap) {
    char real[4096];
    if (!inc_resolve(srcfile, rel, real, why, whycap) || !inc_read(real, out, n, why, whycap)) return false;
    if (!g_have_lock) return true;
    char name[4200], hex[65];
    inc_lock_name(real, name, sizeof name);
    hash_hex(*out, *n, hex);
    for (int i = 0; i < g_nlock; i++) {
        if (strcmp(g_lock[i].name, name) != 0) continue;
        if (strcmp(g_lock[i].hex, hex) == 0) return true;
        low_bfmt(why, whycap, "E-DEP-HASH: `include_text \"{:.100}\"` does NOT match the lockfile (`{:.100}` locked {:.16}…, actual {:.16}…) — "
                 "the file changed since `--lock-write`; a pinned build does not read different bytes under the same name", proven_arg_cstr(rel), proven_arg_cstr(name), proven_arg_cstr(g_lock[i].hex), proven_arg_cstr(hex));
        low_free(*out); *out = NULL;
        return false;
    }
    low_bfmt(why, whycap, "E-DEP-UNLOCKED: `include_text \"{:.100}\"` has no entry in the lockfile (`{:.100}`) — run with --lock-write to record "
             "what you are building against", proven_arg_cstr(rel), proven_arg_cstr(name));
    low_free(*out); *out = NULL;
    return false;
}

void hash_hex(const proven_byte_t *b, proven_size_t n, char out[65]) {
    proven_u8 h[32];
    low_blake3_256(b, n, h);
    for (int i = 0; i < 32; i++) low_bfmt(out + i * 2, 3, "{:02x}", PROVEN_ARG((unsigned)(h[i])));
    out[64] = 0;
}

// 의존을 **검증한다**. 락파일이 있으면: 없는 항목 = 거절 · 다른 해시 = 거절.
static bool dep_verify(const char *name, const char *path,
                       const proven_byte_t *buf, proven_size_t len, bool write_lock) {
    char hex[65];
    hash_hex(buf, len, hex);
    if (write_lock) { lock_emit(name, hex); return true; }
    if (!g_have_lock) return true;   // 락파일을 안 줬으면 고정할 것이 없다(그리고 그렇게 말하지 않는다)
    for (int i = 0; i < g_nlock; i++) {
        if (strcmp(g_lock[i].name, name) != 0) continue;
        if (strcmp(g_lock[i].hex, hex) == 0) return true;
        low_fpf(low_stderr(), "E-DEP-HASH: dependency `{}` ({}) does NOT match the lockfile.\n"
                "  locked  {}\n  actual  {}\n"
                "  The content changed. That is the whole point of pinning content and not names:\n"
                "  you do not have to trust WHERE it came from — only WHAT it is. A mirror that\n"
                "  serves different bytes under the same name is exactly the supply-chain attack\n"
                "  this refusal exists to stop.\n", proven_arg_cstr(name), proven_arg_cstr(path), proven_arg_cstr(g_lock[i].hex), proven_arg_cstr(hex));
        return false;
    }
    low_fpf(low_stderr(), "E-DEP-UNLOCKED: dependency `{}` ({}) has no entry in the lockfile.\n"
            "  An unpinned dependency is whatever the server felt like sending TODAY.\n"
            "  Run with --lock-write to record what you are actually building against.\n", proven_arg_cstr(name), proven_arg_cstr(path));
    return false;
}

// `use <name> from "<path>"` 를 **토큰에서** 읽는다 (문자열 스캔이 아니라 렉서에게 묻는다).
// ★ from-생략 `use <name> .` / `use <name> as <y> .` 도 잡는다 — paths_out = "" 로 표시하고
//   해소(예약 std → 매니페스트 → 형제 dir, RFC-0011 §6.3)는 호출자가 한다.
// ★★★★ **입력 파일이 조용히 사라졌다** (2026-09-09 · REQ-0012). 이 훑기는 `found == max` 에서
//   멈추기만 했다 — 열일곱 번째 `use … from` 은 **로드되지 않았고**, 그 파일의 틀린 몸통은
//   검사되지 않은 채 `--check` 가 초록으로 끝났다(경고 `W-USE-EXTERNAL` 하나만 남았다).
//   ⇒ 몇 개를 담았는지와 **몇 개가 있었는지**를 함께 말한다. 자르는 자리는 자른다고 말해야 한다.
//   ☞ *«못 담았다» 를 말하지 않는 자르기는 «없었다» 와 구별되지 않는다.*
int deps_of(proven_allocator_t heap, const proven_byte_t *buf, proven_size_t len,
                   char names[][64], char paths_out[][256], int max, int *total) {
    proven_u8str_view_t sv = { .ptr = buf, .size = len };
    low_lex_result_t lx = low_lex(heap, sv);
    const low_token_t *t = (const low_token_t *)lx.tokens.data;
    proven_size_t n = lx.tokens.len;
    int found = 0;
    if (total) *total = 0;
    for (proven_size_t i = 0; i + 2 < n; i++) {
        if (t[i].kw != LOW_KW_USE) continue;
        if (t[i + 1].kind != LOW_TOK_IDENT) continue;
        const proven_size_t nn = t[i + 1].lex.size;
        if (nn > 63) low_put_long((const char *)t[i + 1].lex.ptr, 64);   // 자른 이름은 다른 모듈이다
        if (i + 3 < n && t[i + 2].kind == LOW_TOK_IDENT &&
            proven_u8str_view_eq(t[i + 2].lex, proven_u8str_view_from_cstr("from")) &&
            t[i + 3].kind == LOW_TOK_STRING) {
            if (total) (*total)++;
            if (found >= max) continue;              // 담지는 못해도 **세기는 한다**
            memcpy(names[found], t[i + 1].lex.ptr, nn); names[found][nn] = 0;
            const proven_u8str_view_t pv = low_tok_body(&t[i + 3]); const proven_size_t pn = pv.size;
            if (pn > 255) low_put_long((const char *)pv.ptr, 256);
            memcpy(paths_out[found], pv.ptr, pn); paths_out[found][pn] = 0;
            found++;
        } else if (t[i + 2].kind == LOW_TOK_DOT ||
                   (t[i + 2].kind == LOW_TOK_IDENT &&
                    proven_u8str_view_eq(t[i + 2].lex, proven_u8str_view_from_cstr("as")))) {
            if (total) (*total)++;
            if (found >= max) continue;
            memcpy(names[found], t[i + 1].lex.ptr, nn); names[found][nn] = 0;
            paths_out[found][0] = 0;   // from-생략 — 3계층 해소 대상
            found++;
        }
    }
    proven_array_destroy(&lx.diags); proven_array_destroy(&lx.tokens);
    return found;
}

// ── from-생략 1계층: **예약(표준) 모듈** — 도구 설치 dir 의 닫힌 집합 (RFC-0011 §6.3 ①) ──
//
// ★ 이름은 **파일 안의 `module` 선언**이다, 파일 이름이 아니다(lib/vec.low 의 모듈은 vecs).
//   그래서 std dir 을 한 번 훑어 이름→파일 지도를 만든다. ambient 환경변수 재지정은 없다
//   (2D: 예약 이름 해소의 뿌리는 **설치 자체**다 — 실행파일 기준 상대 경로).
// ★★★ **칸이 모자라면 말한다** (2026-09-21). 전에는 64 칸이었고, 넘치면 `readdir` 루프가 **조용히**
//   멈췄다. 표준 라이브러리가 63 개로 자라자 사용자 스코프(`~/.lowent/lib`)에 남은 자리가 한 칸뿐이
//   되어, `lowentc install` 로 넣은 모듈이 **디렉터리 순서에 따라** 색인에서 사라졌다 — `use greeter .`
//   가 E-IR-UNDEF 로 호출자를 탓했다(골든 `install --user` 가 캐시가 풀린 날에만 빨갰다).
//   ⇒ 칸을 넉넉히 두고, 그래도 넘치면 버리는 대신 **한 번 소리 내어** 알린다.
static std_mod_t g_std[LOW_STD_CAP];
static int       g_nstd = -1;   // -1 = 아직 안 훑음

// 소스 바이트에서 `module <name> .` 을 읽는다 — std_scan_dir 과 **같은 규칙**(한 어휘, 한 자리).
bool mod_name_of(const proven_byte_t *b, proven_size_t n, char *out, size_t cap) {
    if (!b || !n) return false;
    for (proven_size_t i = 0; i < n; ) {
        while (i < n && (b[i] == ' ' || b[i] == '\n' || b[i] == '\t' || b[i] == '\r')) i++;
        if (i + 7 <= n && memcmp(b + i, "module ", 7) == 0) {
            i += 7;
            proven_size_t s = i;
            while (i < n && b[i] != ' ' && b[i] != '\n' && b[i] != '.') i++;
            size_t ln = (size_t)(i - s);
            if (!ln || ln >= cap) return false;
            memcpy(out, b + s, ln); out[ln] = 0;
            return true;
        }
        while (i < n && b[i] != '\n') i++;
        if (i < n) i++;
    }
    return false;
}

static void std_scan_dir(const char *dir, bool tool) {
    low_dir_t d;   // ★ W-20261113-1122 — proven 의 디렉터리 읽기(전엔 opendir · readdir)
    if (!low_dir_open(&d, dir)) return;
    char dn_[256];
    while (low_dir_next(&d, dn_, sizeof dn_)) {
        if (g_nstd >= LOW_STD_CAP) {
            static bool told;
            if (!told) low_fpf(low_stderr(), "lowentc: ★ module index is full ({}) — modules under {} were NOT indexed; "
                                       "`use <name> .` for them will fail. Raise LOW_STD_CAP.\n", PROVEN_ARG((int)(LOW_STD_CAP)), proven_arg_cstr(dir));
            told = true;
            break;
        }
        size_t ln = strlen(dn_);
        if (ln < 5 || strcmp(dn_ + ln - 4, ".low") != 0) continue;
        char fp[600]; low_put(fp, sizeof fp, "{}/{}", proven_arg_cstr(dir), proven_arg_cstr(dn_));
        proven_byte_t *fbuf_ = NULL; proven_size_t fn_ = 0;
        if (!read_file(fp, &fbuf_, &fn_)) continue;
        // 줄 머리의 `module <name> .` 을 찾는다 (rem 줄은 건너뛴다).
        // ★★★ **파일 전체를 훑는다** (2026-09-04, 라이브러리 보안 검토).
        //   전에는 **앞 4096 바이트만** 읽었다. 머리말이 그보다 길면 `module` 선언을 못 보고,
        //   그 모듈은 표준 색인에서 **조용히 사라졌다**. 그러면 `use <이름> .`(경로 생략)이
        //   해소되지 않고 부르는 쪽에는 `E-IR-UNDEF`(undefined name) 만 남는다 — 도구가
        //   **호출자를 탓한다**(교훈 5: 틀린 것은 도구인데 네 프로그램이 틀렸다고 말한다).
        //   실측: `lib/pool.low` 은 머리말이 7458 바이트라 **이미 사라져 있었다**(아무도 못 봤다 —
        //   픽스처가 모두 `from "…"` 경로 형태로 불렀기 때문이다). `lib/regex.low` 은 머리말이
        //   한 줄 늘자 4096 을 넘어 그날로 사라졌고, 그제야 픽스처가 빨간불이 되어 보였다.
        //   ⇒ 한 줄씩 읽어 **길이와 무관하게** 찾는다. 파일당 한 번, 시작할 때뿐이다.
        //   ★ W-20261113-0024 — 파일을 proven 힙의 버퍼로 한 번에 읽고(read_file) 줄을 그 안에서 짚는다. 전엔 getline 이 C 의 버퍼를
        //     주었고 그것을 C 의 free 로 돌려줬다(처리기에 남은 마지막 libc 할당 짝이었다).
        for (proven_size_t ls_ = 0; ls_ < fn_; ) {
            proven_size_t le_ = ls_; while (le_ < fn_ && fbuf_[le_] != '\n') le_++;
            const char *p = (const char *)fbuf_ + ls_, *end_ = (const char *)fbuf_ + le_;
            ls_ = le_ + 1;
            while (p < end_ && (*p == ' ' || *p == '\t')) p++;
            if (end_ - p < 7 || strncmp(p, "module ", 7) != 0) continue;
            p += 7;
            const char *q = p; while (q < end_ && *q && *q != ' ' && *q != '\r' && *q != '.') q++;
            size_t mn = (size_t)(q - p);
            if (mn > 0 && mn < 64) {
                low_put(g_std[g_nstd].name, 64, "{}", low_sv(p, (int)mn));
                low_put(g_std[g_nstd].path, 512, "{}", proven_arg_cstr(fp));
                g_std[g_nstd].tool = tool;
                g_nstd++;
            }
            break;
        }
        low_free(fbuf_);
    }
    low_dir_close(&d);
}

void std_scan(const char *argv0) {
    if (g_nstd >= 0) return;
    g_nstd = 0;
    char exe[512] = { 0 };
    ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (r <= 0) low_put(exe, sizeof exe, "{}", proven_arg_cstr(argv0));
    char *sl = strrchr(exe, '/');
    if (sl) *sl = 0; else low_put(exe, sizeof exe, ".");
    char d1[600], d2[600];
    low_put(d1, sizeof d1, "{}/../std", proven_arg_cstr(exe));        // 설치 레이아웃 <install>/{bin,std}
    low_put(d2, sizeof d2, "{}/../../lib", proven_arg_cstr(exe));     // 개발 트리 impl/build → lowent_lang/lib
    std_scan_dir(d1, true);
    std_scan_dir(d2, true);
    // ★ 사용자 스코프 (RFC-0033 D4) — 관리자 아니어도 설치·해소가 된다. 전역(std)이 먼저
    //   훑리므로 사용자 lib 은 예약 이름을 **가릴 수 없다**(std_find 는 첫 항목이 이긴다).
    const char *home = getenv("HOME");
    if (home) {
        char du[600];
        low_put(du, sizeof du, "{}/.lowent/lib", proven_arg_cstr(home));
        std_scan_dir(du, false);
    }
}

const std_mod_t *std_find_ent(const char *name, bool tool_only) {
    for (int i = 0; i < g_nstd; i++)
        if (strcmp(g_std[i].name, name) == 0 && (g_std[i].tool || !tool_only)) return &g_std[i];
    return NULL;
}

// ★★ RFC-0160 §6 설치 1 (2026-11-27 · W-20261127-0025) — **`use` 하나를 어디서 찾는가를 한 자리에서 정한다.** 빌드와 설치가 같은 판정을 쓴다 —
//   설치가 따로 걸으면 «작성자의 빌드는 찾는데 설치본은 못 찾는» 두 번째 규칙이 생긴다(그것이 RFC-0160 §2 의 누락이었다).
//   decl = 그 `use` 를 적은 파일 · path = `from "…"` 의 글자(생략이면 "") · pkg = 단위의 매니페스트(없으면 NULL).
//   from-생략은 3계층(예약 std → 매니페스트 → 형제 파일, RFC-0011 §6.3), 경로는 **그것을 적은 파일 기준**이다.
//   USE_MANIFEST 의 URL 은 out 을 비워 두고 부른 쪽이 받는다(받기 · 핀 · 정책은 빌드의 일이다).
//   tool_only = 도구와 함께 온 표준 모듈만 예약으로 본다(설치의 계획 — `~/.lowent/lib` 의 다른 설치본은 소비자의 기계에 없을 수 있다).
use_kind_t use_classify(const char *argv0, const char *decl, const char *name, const char *path, const low_pkg_t *pkg,
                               char out[512], const low_pkg_dep_t **mdep_out, const std_mod_t **std_out, bool tool_only) {
    const char *slash = strrchr(decl, '/');
    out[0] = 0; *mdep_out = NULL; *std_out = NULL;
    if (path[0]) {
        if (path[0] != '/' && slash) low_put(out, 512, "{}{}", low_sv(decl, (int)(slash - decl + 1)), proven_arg_cstr(path));
        else low_put(out, 512, "{}", proven_arg_cstr(path));
        return USE_PATH;
    }
    std_scan(argv0);
    const std_mod_t *se = std_find_ent(name, tool_only);   // tool_only = 설치의 계획: 사용자 스코프(다른 설치본)는 소비자에게 없을 수 있다
    char sib[600];
    if (slash) low_put(sib, sizeof sib, "{}{}.low", low_sv(decl, (int)(slash - decl + 1)), proven_arg_cstr(name));
    else        low_put(sib, sizeof sib, "{}.low", proven_arg_cstr(name));
    bool sib_ok = low_file_readable(sib);   // ★ W-20261113-1122 — proven 의 파일 읽기
    const low_pkg_dep_t *mdep = pkg ? low_pkg_dep_find(pkg, name) : NULL;
    if (se) {
        // ★★★ **자기 자신은 가림이 아니다** (2026-07-26).
        //   std 모듈이 **다른 std 모듈**을 부르면(예: `growvec` 이 `gvec` 을),
        //   그 "형제 파일" 은 곧 **std 파일 자신**이다. 그것을 가림으로 읽어
        //   E-NAME-RESERVED 를 내면 **표준 라이브러리끼리 서로 못 부른다** —
        //   *네 프로그램이 틀렸다* 고 말하지만 틀린 것은 도구다(교훈 5).
        //   ⇒ 실경로가 같으면 조용히 통과시킨다. 다르면 규칙은 그대로 문다.
        if (sib_ok) {
            char r1[PATH_MAX], r2[PATH_MAX];
            if (realpath(sib, r1) && realpath(se->path, r2) && strcmp(r1, r2) == 0)
                sib_ok = false;
        }
        if (mdep || sib_ok) {
            low_fpf(low_stderr(), "E-NAME-RESERVED: `use {} .` — this is a RESERVED (standard) "
                    "module name, and {} also provides it. A local file must not shadow a "
                    "standard module: rename it, or import it explicitly with "
                    "`use {} from \"<path>\" .` so the choice is written down (RFC-0011 §6.3)\n",
                    proven_arg_cstr(name), proven_arg_cstr(mdep ? "the manifest" : "a sibling file"), proven_arg_cstr(name));
            return USE_ERR;
        }
        low_put(out, 512, "{}", proven_arg_cstr(se->path));
        *std_out = se;
        return USE_STD;
    }
    if (mdep) {
        *mdep_out = mdep;
        if (is_url(mdep->source)) return USE_MANIFEST;
        if (mdep->source[0] == '/') low_put(out, 512, "{}", proven_arg_cstr(mdep->source));
        else low_put(out, 512, "{}/{}", proven_arg_cstr(pkg->dir), proven_arg_cstr(mdep->source));
        return USE_MANIFEST;
    }
    if (sib_ok) { low_put(out, 512, "{}", proven_arg_cstr(sib)); return USE_SIBLING; }
    return USE_NONE;
}

// 엔트리를 정한다: 명시 인자 > 매니페스트 `build entry` > 관례(src/main.low → main.low, RFC-0033 D9).
bool resolve_entry(const char *arg, low_pkg_t *pkg, char out[600], char err[256]) {
    if (arg) { low_put(out, 600, "{}", proven_arg_cstr(arg)); return true; }
    if (low_pkg_find(".", pkg)) {
        proven_allocator_t heap = lw_heap();
        char perr[512];
        if (!low_pkg_load(heap, pkg, perr)) { low_bfmt(err, 256, "{}", proven_arg_cstr(perr)); return false; }
        if (pkg->entry[0]) {
            low_put(out, 600, "{}/{}", proven_arg_cstr(pkg->dir), proven_arg_cstr(pkg->entry));
            if (file_exists(out)) return true;
            low_bfmt(err, 256, "manifest names entry \"{}\" but {} does not exist", proven_arg_cstr(pkg->entry), proven_arg_cstr(out));
            return false;
        }
        char c1[600]; low_put(c1, sizeof c1, "{}/src/main.low", proven_arg_cstr(pkg->dir));
        if (file_exists(c1)) { low_put(out, 600, "{}", proven_arg_cstr(c1)); return true; }
        low_put(c1, sizeof c1, "{}/main.low", proven_arg_cstr(pkg->dir));
        if (file_exists(c1)) { low_put(out, 600, "{}", proven_arg_cstr(c1)); return true; }
        low_bfmt(err, 256, "no entry: give a file, or add `build entry \"<file>\" .` to {}, or use the src/main.low convention", proven_arg_cstr(pkg->path));
        return false;
    }
    if (file_exists("src/main.low")) { low_put(out, 600, "src/main.low"); return true; }
    if (file_exists("main.low")) { low_put(out, 600, "main.low"); return true; }
    low_bfmt(err, 256, "no entry: give a .low file, or run inside a project (pkg.low / src/main.low)");
    return false;
}

int unit_read(cli_t *c, unit_t *u) {
    for (int fi = 0; fi < c->npaths; fi++) {
        if (fi == 0 && c->text_stdin) {
            proven_size_t cap = 1 << 16, blen = 0;
            proven_byte_t *b = low_alloc(cap);
            for (size_t got; b && (got = low_stdin_read(b + blen, cap - blen - 1)) > 0; ) {   // ★ proven 의 stdin 읽기 도구
                blen += got;
                if (cap - blen < 2) { proven_byte_t *nb = low_realloc(b, cap, cap * 2); if (!nb) { low_free(b); b = NULL; break; } b = nb; cap *= 2; }
            }
            if (!b) { low_fpf(low_stderr(), "lowentc: out of memory reading the text from standard input\n"); return 1; }
            b[blen] = 0;
            u->bufs[0] = b; u->lens[0] = blen;
            continue;
        }
        if (!read_file(c->paths[fi], &u->bufs[fi], &u->lens[fi])) {
            low_fpf(low_stderr(), "lowentc: cannot read '{}'\n", proven_arg_cstr(c->paths[fi]));
            return 1;
        }
    }
    return -1;
}


// ── **pkg.low 매니페스트** (RFC-0032/0033 · 2A) — 첫 파일의 dir 에서 위로 걸어 찾는다. ──
//   찾으면: ① 옆의 pkg.lock 을 자동 로드(--lock 이 이기고) ② from-생략 2계층(선언 의존)의
//   근거가 되고 ③ --lock-write 가 pkg.lock **파일**을 쓴다.
int unit_manifest(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    const char *path = c->paths[0];
    cfg_load();   // 2D: CLI > 프로젝트(lowpm.local) > 사용자(~/.lowent/config) > 전역(<install>/config)
    char sdir[4200];
    if (c->pkg_path) {
        low_put(u->pkg.path, sizeof u->pkg.path, "{}", proven_arg_cstr(c->pkg_path));
        low_put(u->pkg.dir, sizeof u->pkg.dir, "{}", proven_arg_cstr(c->pkg_path));
        char *sl = strrchr(u->pkg.dir, '/');
        if (sl) *sl = 0; else low_put(u->pkg.dir, sizeof u->pkg.dir, ".");
        u->pkg.found = true;
    } else {
        low_put(sdir, sizeof sdir, "{}", proven_arg_cstr(path));
        char *sl = strrchr(sdir, '/');
        if (sl) *sl = 0; else low_put(sdir, sizeof sdir, ".");
        (void)low_pkg_find(sdir, &u->pkg);
    }
    if (u->pkg.found) {
        char perr[512];
        if (!low_pkg_load(heap, &u->pkg, perr)) { low_fpf(low_stderr(), "{}\n", proven_arg_cstr(perr)); return 1; }
        if (!g_have_lock && !c->want_lock_write) {
            char lp[600]; low_put(lp, sizeof lp, "{}/pkg.lock", proven_arg_cstr(u->pkg.dir));
            if (low_file_readable(lp)) lock_load(lp);   // ★ W-20261113-1122 — proven 의 파일 읽기
        }
        // ★ --lock-write: 매니페스트가 **의존을 선언할 때만** pkg.lock 파일을 쓴다 —
        //   락은 의존 선언의 그림자다. 정체만 적은 매니페스트(이 저장소의 루트 pkg.low 같은)
        //   옆에 락을 만들면, 발견 걷기가 그것을 **모든 하위 컴파일에** 자동 적용해 버린다.
        // ★ 2026-10-31 — `include_text` 의 파일도 적는다. 파일은 첫 항목을 적을 때 연다(lock_emit) — 적을 것이 없으면 만들지 않는다.
        if (c->want_lock_write) low_put(g_lock_path, sizeof g_lock_path, "{}/pkg.lock", proven_arg_cstr(u->pkg.dir));
        if (!realpath(u->pkg.dir, g_pkg_real)) g_pkg_real[0] = 0;
    }
    return -1;
}

    // ★★★ **`use … from "…"` 를 실제로 로드한다** (RFC-0032 D3) — 그리고 **해시로 고정한다**(D4).
    //   지금까지 `use` 는 **같은 CLI 에 준 파일들** 안에서만 풀렸다. 즉 의존을 **소스가 말하지
    //   못했다** — 빌드 명령이 말했다. 이제 **프로그램이 자기 의존을 말하고**, 도구가 그것을
    //   따라가서 **내용을 확인한다.**
int unit_deps(cli_t *c, unit_t *u) {
    const proven_allocator_t heap = lw_heap();
    static char dnames[MAX_DEPS_PER_FILE][64], dpaths[MAX_DEPS_PER_FILE][256];
    static bool std_origin[MAX_FILES] = { false };   // 이 파일이 예약(std)에서 왔는가 — 전이 의존까지 락 제외
    int scanned = 0;
    while (scanned < c->npaths) {
        int fi = scanned++;
        int dtotal = 0;
        int nd = deps_of(heap, u->bufs[fi], u->lens[fi], dnames, dpaths, MAX_DEPS_PER_FILE, &dtotal);
        // ★★★ **자르지 않는다 — 말한다** (REQ-0012). 전에는 열일곱 번째 `use` 부터 **로드가
        //   안 됐고**, 그 파일의 틀린 몸통은 검사되지 않은 채 `--check` 가 초록으로 끝났다.
        if (dtotal > nd) {
            low_fpf(low_stderr(), "E-DEP-LIMIT: `{}` declares {} dependencies and this tool loads {} "
                    "per file. Loading only part of them would type-check only part of the "
                    "program and still report success — so it refuses instead. Split the file, "
                    "or raise MAX_DEPS_PER_FILE and say why\n", proven_arg_cstr(c->paths[fi]), PROVEN_ARG((int)(dtotal)), PROVEN_ARG((int)(nd)));
            return 1;
        }
        for (int d = 0; d < nd; d++) {
            // ★ 단위 전체의 파일 수도 같은 규율이다: 넘치면 **거절한다**(조용히 빼지 않는다).
            if (c->npaths >= MAX_FILES) {
                low_fpf(low_stderr(), "E-DEP-LIMIT: this compilation unit reaches {} files, which is "
                        "all the tool carries — the rest would be left out and the missing code "
                        "would go unchecked. Refusing is the honest answer\n", PROVEN_ARG((int)(MAX_FILES)));
                return 1;
            }
            // ★★★ **의존 경로는 그것을 선언한 파일 기준이다.**
            //   CWD 기준이면 **어디서 컴파일하느냐에 따라 프로그램의 뜻이 달라진다** —
            //   같은 소스가 두 가지를 뜻하게 된다. (그리고 실제로 그랬다: 저장소 루트에서
            //   부르면 의존을 못 찾았다. 정규식-렉싱 게이트가 그것을 잡았다.)
            // ★ 2026-11-25 (X-0092 · `make asan`) — 전엔 `[16]` 이었다. 한 파일의 의존은 MAX_DEPS_PER_FILE(32)까지 받으므로
            //   열일곱 번째 `use` 가 이 표 끝을 넘어 옆 전역(`loaded`)을 덮었다(ASan global-buffer-overflow, 골든 안에서).
            static char resolved[MAX_DEPS_PER_FILE][512];
            const char *base = c->paths[fi];
            const low_pkg_dep_t *mdep = NULL;   // 매니페스트 선언 의존으로 해소됐는가 (해시 핀)
            bool via_std = std_origin[fi];      // 예약(std) 해소 — 신뢰 뿌리는 설치다, 프로젝트 락이 아니다
            const low_pkg_dep_t *cdep = NULL; const std_mod_t *cstd = NULL;
            use_kind_t uk = use_classify(c->argv[0], base, dnames[d], dpaths[d], u->pkg.found ? &u->pkg : NULL, resolved[d], &cdep, &cstd, false);
            if (uk == USE_ERR) return 1;
            if (uk == USE_NONE) continue;   // 미해소 — 단위 안에 있거나(W 불요) 밖이면 W-USE-EXTERNAL 이 말한다
            if (uk == USE_STD) via_std = true;
            if (uk == USE_MANIFEST) {
                mdep = cdep;
                if (is_url(mdep->source)) {
                    // ★ 정책(2D · RFC-0033 D8): local-only 는 네트워크 자체를 거절한다.
                    if (strcmp(g_cli_cfg.policy, "local-only") == 0) {
                        low_fpf(low_stderr(), "E-POLICY-LOCAL: dependency `{}` points at a URL ({}) but "
                                "the policy is local-only (lowpm.local / ~/.lowent/config) — vendor "
                                "the file, or change the policy on purpose\n", proven_arg_cstr(dnames[d]), proven_arg_cstr(mdep->source));
                        return 1;
                    }
                    // ★ URL 은 **핀 없이는 안 받는다** — 핀 없는 다운로드는 "오늘 서버가
                    //   준 것"을 믿는 것이다. 핀이 있으면 content-addressed 캐시가 산다.
                    if (!mdep->hash[0]) {
                        low_fpf(low_stderr(), "E-DEP-UNPINNED-URL: dependency `{}` points at a URL ({}) "
                                "with NO hash pin — that would mean trusting whatever the server "
                                "sends today. Run `lowentc fetch` to see the content hash, then "
                                "pin it: `use {} from \"{}\" hash \"<hex>\" .` (RFC-0032 D4)\n",
                                proven_arg_cstr(dnames[d]), proven_arg_cstr(mdep->source), proven_arg_cstr(dnames[d]), proven_arg_cstr(mdep->source));
                        return 1;
                    }
                    char cp[600];
                    if (!cache_fetch(dnames[d], mdep->source, mdep->hash, cp)) return 1;
                    if (!policy_sig_ok(dnames[d], mdep->source, cp)) return 1;
                    low_put(resolved[d], sizeof resolved[d], "{}", proven_arg_cstr(cp));
                }
            }
            char *dp = resolved[d];
            bool dup = false;
            for (int q = 0; q < c->npaths; q++) if (strcmp(c->paths[q], dp) == 0) dup = true;
            if (dup) continue;
            proven_byte_t *db = NULL; proven_size_t dl = 0;
            if (!read_file(dp, &db, &dl)) {
                low_fpf(low_stderr(), "E-DEP-MISSING: `use {} from \"{}\"` — cannot read that source. "
                        "A dependency the tool cannot see is a dependency nobody checked\n",
                        proven_arg_cstr(dnames[d]), proven_arg_cstr(dp));
                return 1;
            }
            // ★ 매니페스트의 `hash "<hex>"` 핀 — lock 과 같은 계약, 선언 자리만 다르다.
            if (mdep && mdep->hash[0]) {
                char hex[65];
                hash_hex(db, dl, hex);
                if (strcmp(hex, mdep->hash) != 0) {
                    low_fpf(low_stderr(), "E-DEP-HASH: dependency `{}` ({}) does NOT match the manifest pin.\n"
                            "  pinned  {}\n  actual  {}\n"
                            "  The manifest promised specific BYTES; these are different bytes.\n",
                            proven_arg_cstr(dnames[d]), proven_arg_cstr(dp), proven_arg_cstr(mdep->hash), proven_arg_cstr(hex));
                    return 1;
                }
            }
            // ★ 예약(std) 모듈은 프로젝트 락의 대상이 아니다 — 신뢰 뿌리는 **설치 자체**다
            //   (2D: impl dir 고정/서명. 프로젝트 락에 std 를 적으면 도구 업그레이드마다
            //    모든 프로젝트의 락이 "변조" 로 붉어진다 — 락은 프로젝트의 의존만 세라).
            if (!via_std && !dep_verify(dnames[d], dp, db, dl, c->want_lock_write)) return 1;
            // ★★★ 경로는 **적재 파일별 안정 버퍼**에 산다. `resolved[d]` 를 그대로 가리키게
            //   했더니 — 다음 파일 스캔의 d=0 이 그 문자열을 **덮어썼고**, dup 검사가
            //   (같은 포인터끼리 비교돼) 전이 의존을 **조용히 건너뛰었다.** vec→alloc 같은
            //   2단 사슬이 파일 하나로는 안 드러나던 잠복 결함이다.
            // ★★★ **다이아몬드: 같은 모듈 이름이 다른 바이트로 두 번 들어온다** (2026-07-26).
            //
            //   `ext_a` 가 `base` v1 을, `ext_b` 가 `base` v2 를 부르면 한 단위에 `module base`
            //   가 둘 있게 된다. 전에는 그 결과가 **조용히 틀린 프로그램**이었다:
            //   `--check` 는 `E-NAME-DUP`(=*"네가 이름을 두 번 선언했다"*)이라 **엉뚱한 것을
            //   탓했고**, `--run` 은 **먼저 들어온 쪽으로 둘 다 묶어** 답을 냈다 —
            //   ext_b 는 자기가 v1 을 쓰고 있다는 것을 알 길이 없었다.
            //
            //   ★ 버전 통일(Cargo 식 그래프 해소)은 아직 없다. 그래서 **고르지 않는다** —
            //     고를 수 없을 때 하나를 조용히 고르는 것이 바로 그 조용한 오답이다.
            //     ⇒ **거절하고, 둘 다 이름을 말한다.** 없는 기능을 있는 척하지 않는다.
            //   ☞ 같은 **바이트**면 충돌이 아니다(같은 것을 두 경로로 벤더링한 흔한 경우) —
            //     그건 진짜 공유이고 조용히 합친다.
            bool same_bytes_already = false;   // ★ 같은 모듈·같은 바이트가 **이미 단위에 있다**
            {
                char mn[64] = { 0 };
                if (mod_name_of(db, dl, mn, sizeof mn) && mn[0]) {
                    for (int q = 0; q < c->npaths; q++) {
                        char pn[64] = { 0 };
                        if (!mod_name_of(u->bufs[q], u->lens[q], pn, sizeof pn)) continue;
                        if (strcmp(pn, mn) != 0) continue;
                        // ★★★★★ **같은 바이트 = 공유. 그러면 정말로 합쳐야 한다** (2026-08-07).
                        //   이 줄은 여태 **오류만 건너뛰고 파일은 그대로 또 실었다** — 주석은
                        //   *"조용히 합친다"* 라고 적어 두었는데 동작은 합치지 않았다.
                        //   ⇒ 같은 파일이 **두 철자**로 오면(내가 적은 경로 + 표준 위치에서
                        //     찾은 `…/impl/build/../../lib/alloc.low`) 아래 경로 문자열 dup
                        //     검사가 못 잡고, 모듈의 **모든 선언이 두 벌**이 됐다.
                        //   실측: `lib/alloc.low` 을 쓰는 모듈끼리 짝지으면 `E-NAME-DUP:
                        //     \`allocs\` (module) is declared twice` — 이름 충돌처럼 보이지만
                        //     **같은 파일을 두 번 읽은 것**이었다. 아픈 쌍 7 이 이 하나였다.
                        //   ☞ **약속을 적어 두고 지키지 않으면, 그 주석이 다음 사람을 속인다.**
                        if (u->lens[q] == dl && memcmp(u->bufs[q], db, dl) == 0) { same_bytes_already = true; break; }
                        char h1[65], h2[65];
                        hash_hex(u->bufs[q], u->lens[q], h1);
                        hash_hex(db, dl, h2);
                        low_fpf(low_stderr(),
                            "E-PKG-DIAMOND: module `{}` arrives TWICE with DIFFERENT bytes — the build "
                            "would have to pick one, and picking silently is how the wrong program gets "
                            "built (it used to: the second copy was dropped and its callers were bound to "
                            "the first without being told).\n"
                            "  already loaded  {}\n    blake3 {}\n"
                            "  now required    {}\n    blake3 {}\n"
                            "  There is no version unification yet (no semver graph resolution), so the "
                            "tool does NOT choose. Make the two agree — vendor one copy, or pin both "
                            "requesters to the same source in the manifest.\n",
                            proven_arg_cstr(mn), proven_arg_cstr(c->paths[q]), proven_arg_cstr(h1), proven_arg_cstr(dp), proven_arg_cstr(h2));
                        return 1;
                    }
                }
            }
            if (same_bytes_already) continue;   // ★ 이미 단위에 있다 — 두 번 싣지 않는다
            static char loaded[MAX_FILES][512];
            low_put(loaded[c->npaths], sizeof loaded[c->npaths], "{}", proven_arg_cstr(dp));
            std_origin[c->npaths] = via_std;
            c->paths[c->npaths] = loaded[c->npaths];
            u->bufs[c->npaths] = db;
            u->lens[c->npaths] = dl;
            c->npaths++;
        }
    }
    if (c->want_lock_write) {   // 락을 찍는 것이 이번 실행의 전부다
        // ★ 2026-10-31 — 단위의 파일마다 `include_text "<경로>"` 를 낱말에서 찾아 그 파일의 내용 해시를 적는다(같은 파일은 한 번)
        char (*seen)[4200] = NULL; proven_size_t seen_cap = 0, nseen = 0; bool iok = true;
        for (int fi = 0; fi < c->npaths && iok; fi++) {
            low_lex_result_t ix = low_lex(heap, (proven_u8str_view_t){ .ptr = u->bufs[fi], .size = u->lens[fi] });
            const low_token_t *t = (const low_token_t *)ix.tokens.data;
            for (proven_size_t q = 0; q + 1 < ix.tokens.len && iok; q++) {
                if (t[q].kind != LOW_TOK_IDENT || !proven_u8str_view_eq(t[q].lex, PROVEN_LIT("include_text")) || t[q + 1].kind != LOW_TOK_STRING) continue;
                char rel[402], real[4096], why[400], name[4200], hex[65];
                low_put(rel, sizeof rel, "{}", low_sv((const char *)low_tok_body(&t[q + 1]).ptr, (int)low_tok_body(&t[q + 1]).size));
                proven_u8 *b = NULL; proven_size_t bn = 0;
                if (!inc_resolve(c->paths[fi], rel, real, why, sizeof why) || !inc_read(real, &b, &bn, why, sizeof why)) {
                    low_fpf(low_stderr(), "{}:{}: {}\n", proven_arg_cstr(c->paths[fi]), PROVEN_ARG((unsigned)(t[q].line)), proven_arg_cstr(why)); iok = false; break;
                }
                inc_lock_name(real, name, sizeof name);
                bool dup = false;
                for (proven_size_t z = 0; z < nseen; z++) if (!strcmp(seen[z], name)) dup = true;
                if (!dup) { LOW_FIT(seen, seen_cap, nseen + 1); low_put(seen[nseen++], sizeof seen[0], "{}", proven_arg_cstr(name)); hash_hex(b, bn, hex); lock_emit(name, hex); }
                low_free(b);
            }
            proven_array_destroy(&ix.diags); proven_array_destroy(&ix.tokens);
        }
        low_free(seen);
        if (iok) iok = lock_file_write(u->pkg.ndeps > 0 || nseen > 0);
        return iok ? 0 : 1;
    }
    return -1;
}

    // ★★ RFC-0140 §8-1 ⓑ — 어느 파일이 표준 라이브러리 폴더에서 왔는가(실경로로 맞댄다 — `use x from "../lib/x.low"`
    //   로 부른 라이브러리 파일도 라이브러리다). 검사기가 그 밖의 `call_builtin` 에 경고한다.
void unit_library_files(const cli_t *c) {
    std_scan(c->argv[0]);
    static const char *libs[MAX_FILES]; int nlib = 0;   // 단위의 파일 수만큼 — 자르지 않는다
    for (int fi = 0; fi < c->npaths; fi++) {
        char rp[PATH_MAX];
        if (!realpath(c->paths[fi], rp)) continue;
        for (int i = 0; i < g_nstd; i++) {
            char rs[PATH_MAX];
            if (realpath(g_std[i].path, rs) && strcmp(rp, rs) == 0) { libs[nlib++] = c->paths[fi]; break; }
        }
    }
    low_check_set_library_files(libs, nlib);
}
