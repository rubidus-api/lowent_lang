// low_pkg — pkg.low 매니페스트 파서 (RFC-0032/0033 · 2A)
//
// ★★★ **의존 선언이 소스 밖으로 나왔다** — 지금까지 의존은 각 .low 의 `use … from` 이
//   말했고, 그것으로 충분했다(파일 하나 = 의존 하나). 그런데 from-생략 해소(RFC-0011 §6.3)의
//   2계층 — *"매니페스트가 선언한 의존"* — 이 서려면 **프로젝트가 자기 의존을 한 곳에서
//   말하는 파일**이 필요하다. 그것이 pkg.low 다.
//
// ★ 문법은 **전부 재사용**이다: `package k v .`(ck_package 의 그 폼) · `use n from "s" .`
//   (deps_of 의 그 폼 + `hash "<hex>"` 핀) · `build k v .`(build profile 의 그 폼).
//   낱말 0개 추가. 렉서도 그대로(rem 주석·문자열·IDENT 전부 공짜).
//
// ★★ 그리고 **모르는 폼은 거절한다.** 매니페스트는 도구가 소스 전체를 읽지 않고 믿으려고
//   존재하는 파일이다 — 아무도 안 읽는 줄이 섞일 수 있으면 그 신뢰가 선다.
//   (E-PKG-KEY 의 논증 그대로: 읽히지 않는 키는 검사되지 않는 키다.)
#define _GNU_SOURCE   // realpath(3) — -std=c23 은 POSIX 선언을 숨긴다
#include "low_pkg.h"
#include "low_fmt.h"   /* ★ W-20261112-0207 S2 — proven 포매터(low_bfmt) */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool tveq(const low_token_t *t, const char *s) {
    proven_size_t n = 0; while (s[n]) n++;
    return t->kind == LOW_TOK_IDENT && t->lex.size == n && memcmp(t->lex.ptr, s, n) == 0;
}

// ★ RFC-0197 P2-4 — 핀은 캐시 파일의 이름이 된다. 길이만 보고 글자를 보지 않아 `../` 도 통했다.
static bool is_hex64(const low_token_t *t) {
    if (t->kind != LOW_TOK_STRING || low_tok_body(t).size != 64) return false;
    for (proven_size_t i = 0; i < 64; i++) { const proven_u8 c = low_tok_body(t).ptr[i]; if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false; }
    return true;
}
// 파일 이름 한 마디로 쓸 수 있는 이름인가 — `out/<이름>` 이 그 폴더를 벗어나거나 손잡이(`-x`)로 읽히지 않게
static bool is_plain_name(const low_token_t *t, proven_size_t cap) {
    const proven_u8 *p = low_tok_body(t).ptr; const proven_size_t n = low_tok_body(t).size;
    if (!n || n >= cap || p[0] == '.' || p[0] == '-') return false;
    for (proven_size_t i = 0; i < n; i++) if (p[i] < 0x20 || p[i] == 0x7f || p[i] == '/' || p[i] == '\\' || p[i] == ':') return false;
    return true;
}

static const low_token_t *g_long;   // 칸에 다 들어가지 않은 값 — low_pkg_load 가 거절한다(잘린 이름 · 경로는 다른 것이다)
static void tcopy(char *dst, proven_size_t cap, const low_token_t *t) {
    if (low_tok_body(t).size >= cap && !g_long) g_long = t;
    proven_size_t n = low_tok_body(t).size < cap - 1 ? low_tok_body(t).size : cap - 1;
    memcpy(dst, low_tok_body(t).ptr, n); dst[n] = 0;
}

bool low_pkg_find(const char *start_dir, low_pkg_t *out) {
    memset(out, 0, sizeof *out);
    // ★ 먼저 **절대화**한다 — 상대 경로("src")에서 성분을 지우며 올라가면 첫 단에서 빈
    //   문자열이 되어 걷기가 멈췄다(실측: src/ 아래에서 프로젝트 루트의 pkg.low 를 못 봤다).
    //   realpath 위에서는 "성분 하나 지우기 = 한 단 위" 가 늘 참이다.
    // ★ RFC-0197 P2-3 — `realpath` 는 PATH_MAX 까지 쓴다(전엔 512 칸이라 깊은 폴더에서 스택을 넘겨 썼다).
    char dir[PATH_MAX];
    if (!realpath(start_dir[0] ? start_dir : ".", dir))
        low_bfmt(dir, sizeof dir, "{}", proven_arg_cstr(start_dir[0] ? start_dir : "."));
    for (int depth = 0; depth < 8; depth++) {
        char cand[PATH_MAX + 16];
        low_bfmt(cand, sizeof cand, "{}/pkg.low", proven_arg_cstr(dir));
        // 담을 칸보다 긴 자리의 것은 쓸 수 없다 — 잘린 경로로 다른 파일을 읽느니 없는 것으로 본다
        if (strlen(dir) < sizeof out->dir && low_file_readable(cand)) {   // ★ W-20261113-1122 — proven 의 파일 읽기
            low_bfmt(out->dir, sizeof out->dir, "{}", proven_arg_cstr(dir));
            low_bfmt(out->path, sizeof out->path, "{}", proven_arg_cstr(cand));
            out->found = true;
            return true;
        }
        size_t n = strlen(dir);
        while (n > 0 && dir[n - 1] == '/') n--;
        while (n > 0 && dir[n - 1] != '/') n--;
        while (n > 1 && dir[n - 1] == '/') n--;
        if (n == 0) break;   // 루트를 지났다
        dir[n] = 0;
        if (dir[0] == 0) break;
    }
    return false;
}

const low_pkg_dep_t *low_pkg_dep_find(const low_pkg_t *p, const char *name) {
    for (int i = 0; i < p->ndeps; i++)
        if (strcmp(p->deps[i].name, name) == 0) return &p->deps[i];
    return NULL;
}

static bool pkg_read(low_pkg_t *out, const low_token_t *t, proven_size_t n, char err[512]);
bool low_pkg_load(proven_allocator_t heap, low_pkg_t *out, char err[512]) {
    err[0] = 0;
    // ★ W-20261113-1122 — proven 의 파일 읽기 — 많아야 64 KiB 를 읽는다(전엔 정적 칸에 fread). 꽉 찼으면 너무 크다.
    static char buf[65536];
    proven_u8 *mb_ = NULL; proven_size_t len = 0;
    if (low_read_file(out->path, sizeof buf, &mb_, &len, NULL) != 0) { low_bfmt(err, 512, "cannot read manifest: {}", proven_arg_cstr(out->path)); return false; }
    memcpy(buf, mb_, len); low_free(mb_);
    if (len == sizeof buf) { low_bfmt(err, 512, "manifest too large (>64KiB): {}", proven_arg_cstr(out->path)); return false; }

    proven_u8str_view_t sv = { .ptr = (const proven_u8 *)buf, .size = len };
    low_lex_result_t lx = low_lex(heap, sv);
    g_long = NULL;
    bool ok = pkg_read(out, (const low_token_t *)lx.tokens.data, lx.tokens.len, err);
    if (ok && g_long) {
        low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: this value has {} bytes — more than the manifest keeps for it, and a shortened one would name something else",
                 PROVEN_ARG((unsigned)(g_long->line)), PROVEN_ARG((size_t)(low_tok_body(g_long).size)));
        ok = false;
    }
    proven_array_destroy(&lx.diags); proven_array_destroy(&lx.tokens);
    return ok;
}
static bool pkg_read(low_pkg_t *out, const low_token_t *t, proven_size_t n, char err[512]) {
    // 폼 단위로 읽는다: <머리> … DOT. 닫힌 세 머리(package/use/build)만 산다.
    proven_size_t i = 0;
    while (i < n && t[i].kind != LOW_TOK_EOF) {
        // 폼의 끝(다음 고립 DOT) 을 먼저 찾는다
        proven_size_t e = i;
        while (e < n && t[e].kind != LOW_TOK_DOT && t[e].kind != LOW_TOK_EOF) e++;
        proven_size_t nf = e - i;   // DOT 을 뺀 폼 토큰 수
        if (nf == 0) { i = e + 1; continue; }
        if (e >= n || t[e].kind == LOW_TOK_EOF) {
            low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: a declaration must end with `.` — the manifest is the same flat form language as the source", PROVEN_ARG((unsigned)(t[i].line)));
            return false;
        }

        if (tveq(&t[i], "package")) {
            // package <key> <value…> . — 정체 키는 ck_package 의 닫힌 집합. 여기선 name/version 만 담고
            // 나머지 알려진 키(description/date/authors/license)는 통과시킨다.
            if (nf < 3) { low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: `package <key> <value> .`", PROVEN_ARG((unsigned)(t[i].line))); return false; }
            static const char *PKEYS[] = { "name", "version", "description", "date", "authors", "license" };
            bool known = false;
            for (int q = 0; q < 6; q++) if (tveq(&t[i + 1], PKEYS[q])) known = true;
            if (!known) { low_bfmt(err, 512, "pkg.low:{} E-PKG-KEY: unknown `package` key — the manifest keys are a CLOSED set (name · version · description · date · authors · license)", PROVEN_ARG((unsigned)(t[i + 1].line))); return false; }
            if (tveq(&t[i + 1], "name") && !is_plain_name(&t[i + 2], sizeof out->name)) {
                low_bfmt(err, 512, "pkg.low:{} E-PKG-NAME: the package name becomes a file name (`out/<name>`) — 1 to 63 bytes, no `/`, `\\`, `:` or control characters, not starting with `.` or `-`", PROVEN_ARG((unsigned)(t[i].line)));
                return false;
            }
            if (tveq(&t[i + 1], "name"))    tcopy(out->name, sizeof out->name, &t[i + 2]);
            if (tveq(&t[i + 1], "version")) tcopy(out->version, sizeof out->version, &t[i + 2]);
        } else if (tveq(&t[i], "use")) {
            // use <name> from "<source>" [hash "<hex64>"] .
            if (nf < 4 || t[i + 1].kind != LOW_TOK_IDENT || !tveq(&t[i + 2], "from") ||
                t[i + 3].kind != LOW_TOK_STRING) {
                low_bfmt(err, 512, "pkg.low:{} E-PKG-DEP: a dependency is `use <name> from \"<source>\" [hash \"<hex>\"] .` — the same `use` form the source itself writes", PROVEN_ARG((unsigned)(t[i].line)));
                return false;
            }
            if (out->ndeps >= 32) { low_bfmt(err, 512, "pkg.low:{} E-PKG-DEP: too many dependencies (max 32)", PROVEN_ARG((unsigned)(t[i].line))); return false; }
            low_pkg_dep_t *d = &out->deps[out->ndeps];
            memset(d, 0, sizeof *d);
            tcopy(d->name, sizeof d->name, &t[i + 1]);
            tcopy(d->source, sizeof d->source, &t[i + 3]);
            d->line = t[i].line;
            if (nf >= 6 && tveq(&t[i + 4], "hash")) {
                if (!is_hex64(&t[i + 5])) {
                    low_bfmt(err, 512, "pkg.low:{} E-PKG-HASH: `hash` pins the CONTENT — it must be the 64-hex (lowercase) BLAKE3 of the dependency's bytes", PROVEN_ARG((unsigned)(t[i + 4].line)));
                    return false;
                }
                tcopy(d->hash, sizeof d->hash, &t[i + 5]);
            } else if (nf != 4) {
                low_bfmt(err, 512, "pkg.low:{} E-PKG-DEP: unexpected words after the dependency source (only `hash \"<hex>\"` may follow)", PROVEN_ARG((unsigned)(t[i].line)));
                return false;
            }
            // 같은 이름 두 번 = 어느 쪽을 믿어야 하는지 아무도 모른다
            for (int q = 0; q < out->ndeps; q++)
                if (strcmp(out->deps[q].name, d->name) == 0) {
                    low_bfmt(err, 512, "pkg.low:{} E-PKG-DUP: dependency `{}` is declared twice — two declarations for one name means every reader must pick, and they will not all pick the same one", PROVEN_ARG((unsigned)(t[i].line)), proven_arg_cstr(d->name));
                    return false;
                }
            out->ndeps++;
        } else if (tveq(&t[i], "build")) {
            // build <key> <value> . — 이 매니페스트가 아는 빌드 키는 entry/profile/target/limb_bits/comptime_steps/absorb 뿐.
            if (nf < 3) { low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: `build <key> <value> .`", PROVEN_ARG((unsigned)(t[i].line))); return false; }
            if      (tveq(&t[i + 1], "entry"))   tcopy(out->entry,   sizeof out->entry,   &t[i + 2]);
            else if (tveq(&t[i + 1], "profile")) tcopy(out->profile, sizeof out->profile, &t[i + 2]);
            else if (tveq(&t[i + 1], "target"))  tcopy(out->target,  sizeof out->target,  &t[i + 2]);
            else if (tveq(&t[i + 1], "limb_bits")) {
                // ★ RFC-0152 §8-12 (2026-10-23, 소유자 «1-B») — 큰 수의 조각 폭을 적어 둔다(무엇을 짓는지는 적힌 곳에 남긴다 · RFC-0031).
                //   `build` · `run` 이 최상위 패키지의 것만 쓴다 — 의존 패키지가 쓰는 쪽의 폭을 바꾸지 않는다.
                tcopy(out->limb_bits, sizeof out->limb_bits, &t[i + 2]);
                if (strcmp(out->limb_bits, "16") && strcmp(out->limb_bits, "32") && strcmp(out->limb_bits, "64")) {
                    low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: `build limb_bits` takes 16, 32 or 64 (the limb widths the big-number modules have)", PROVEN_ARG((unsigned)(t[i + 2].line)));
                    return false;
                }
            }
            else if (tveq(&t[i + 1], "comptime_steps")) {
                // ★ RFC-0015 §6.2 (2026-10-31 · W-20261031-0048) — «예산은 빌드 설정으로 조정 가능». 최상위 패키지의 것만 쓴다.
                tcopy(out->comptime_steps, sizeof out->comptime_steps, &t[i + 2]);
                char *ep = NULL; unsigned long long v = strtoull(out->comptime_steps, &ep, 10);
                if (!out->comptime_steps[0] || *ep || v == 0 || v > 1000000000000ull) {
                    low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: `build comptime_steps` takes a whole number of VM steps from 1 to 10^12 (the budget of one compile-time call)", PROVEN_ARG((unsigned)(t[i + 2].line)));
                    return false;
                }
            }
            else if (tveq(&t[i + 1], "absorb")) {
                // ★ RFC-0120 §5.2-10 — `build absorb <모듈> .` : 그 모듈만 `absorbs` 를 쓸 수 있다.
                if (out->nabsorb >= 16) { low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: too many `build absorb` lines (max 16)", PROVEN_ARG((unsigned)(t[i].line))); return false; }
                tcopy(out->absorb[out->nabsorb++], 64, &t[i + 2]);
            }
            else { low_bfmt(err, 512, "pkg.low:{} E-PKG-KEY: unknown `build` key in the manifest — it knows entry · profile · target · limb_bits · comptime_steps · absorb (a key nobody reads is a key nobody checks)", PROVEN_ARG((unsigned)(t[i + 1].line))); return false; }
        } else {
            low_bfmt(err, 512, "pkg.low:{} E-PKG-FORM: unknown declaration head `{}` — the manifest is a CLOSED set of flat forms: `package <k> <v> .` · `use <n> from \"<s>\" [hash \"<h>\"] .` · `build <k> <v> .`", PROVEN_ARG((unsigned)(t[i].line)), low_sv((const char *)t[i].lex.ptr, (int)(t[i].lex.size < 32 ? t[i].lex.size : 32)));
            return false;
        }
        i = e + 1;
    }
    return true;
}
