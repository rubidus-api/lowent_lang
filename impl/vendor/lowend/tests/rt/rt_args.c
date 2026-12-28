/* rt_args.c - src/rt/args.gir, compiled for Linux, against the rules of the Universal CRT written here in C: every
 * line of up to 7 of the characters that matter, then random ones with every kind of UTF-16. The line and the room
 * each end at the edge of a page that nothing may touch. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int __lw_args(const uint16_t *line, int64_t units, void *room);

enum { MOST = 32767, SPAN = 1 << 18, PAGE = 4096 };
static uint16_t *now;
static uint32_t want[MOST + 1];
static size_t starts[MOST], now_n;
static unsigned long lines;

static void show(void) {
    for (size_t k = 0; k < now_n && k < 60; k++) printf(now[k] > 32 && now[k] < 127 ? "%c" : "<%x>", now[k]);
    printf("\n");
}
static void fail(const char *what, int at) {
    printf("rt_args: FAIL %s, argument %d of a line of %zu: ", what, at, now_n);
    show();
    exit(1);
}
static void fault(int sig) {
    (void)sig;
    fail("a byte outside touched", -1);
}
static unsigned char *guarded(void) { /* the end of SPAN bytes */
    unsigned char *p = mmap(nullptr, SPAN + PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED || mprotect(p, SPAN, PROT_READ | PROT_WRITE) != 0) exit(2);
    return p + SPAN;
}

/* The line in characters: half of a pair is U+FFFD, also when only a quote that goes away parts it from the other. */
static void characters(const uint16_t *p, uint32_t *o) {
    for (; *p; p++) {
        uint32_t c = *p;
        if (c >= 0xd800 && c < 0xdc00 && p[1] >= 0xdc00 && p[1] < 0xe000) c = 0x10000 + (c - 0xd800) * 1024 + (*++p - 0xdc00);
        else if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
        *o++ = c;
    }
    *o = 0;
}

/* argc; the arguments in want from starts[k] on. */
static int split(const uint32_t *p) {
    int n = 0;
    size_t o = 0;
    bool quoted = false;
    for (starts[n++] = 0; *p && (quoted || (*p != ' ' && *p != '\t')); p++) {
        if (*p == '"') quoted = !quoted;
        else want[o++] = *p;
    }
    want[o++] = 0;
    for (quoted = false;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) return n;
        for (starts[n++] = o;; p++) {
            size_t slashes = 0;
            bool copied = true;
            for (; *p == '\\'; p++) slashes++;
            if (*p == '"') {
                if (slashes % 2 == 0) {
                    if (quoted && p[1] == '"') p++;
                    else copied = false, quoted = !quoted;
                }
                slashes /= 2;
            }
            while (slashes--) want[o++] = '\\';
            if (!*p || (!quoted && (*p == ' ' || *p == '\t'))) break;
            if (copied) want[o++] = *p;
        }
        want[o++] = 0;
    }
}

static size_t utf8(const uint32_t *p, unsigned char *o) {
    unsigned char *from = o;
    for (; *p; p++) {
        uint32_t c = *p;
        int more = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        static const unsigned char lead[] = {0, 0xc0, 0xe0, 0xf0};
        *o++ = (unsigned char)(lead[more] | c >> 6 * more);
        while (more--) *o++ = (unsigned char)(0x80 | (c >> 6 * more & 63));
    }
    *o = 0;
    return (size_t)(o - from) + 1;
}

static unsigned char *line_end, *room_end;
static void one(const uint16_t *s, size_t n) {
    static unsigned char text[3 * MOST + 4];
    static uint32_t chars[MOST + 1];
    uint16_t *line = (uint16_t *)(void *)line_end - n - 1;
    memcpy(line, s, 2 * n), line[n] = 0;
    now = line, now_n = n;
    size_t size = (7 * n + 17 + 7) & ~(size_t)7; /* argv lies at a multiple of 8 */
    unsigned char *room = room_end - size;
    memset(room, 0xee, size);
    characters(line, chars);
    int argc = split(chars), got = __lw_args(line, (int64_t)n, room);
    char **argv = (char **)(void *)room;
    if (got != argc) fail("another number of arguments", got);
    if (argv[argc]) fail("argv without its 0", argc);
    for (int k = 0; k < argc; k++) {
        size_t len = utf8(want + starts[k], text);
        if ((unsigned char *)argv[k] < room + 8 * (argc + 1) || (unsigned char *)argv[k] + len > room + 7 * n + 17) fail("not in its place", k);
        if (memcmp(argv[k], text, len) != 0) fail("another text", k);
    }
    lines++;
}

int main(void) {
    line_end = guarded(), room_end = guarded();
    signal(SIGSEGV, fault), signal(SIGBUS, fault);
    static uint16_t s[MOST];
    static const uint16_t some[] = {'a', ' ', '"', '\\', '\t'};
    for (size_t n = 0, all = 1; n <= 7; n++, all *= 5)
        for (size_t v = 0; v < all; v++) {
            for (size_t k = 0, r = v; k < n; k++, r /= 5) s[k] = some[r % 5];
            one(s, n);
        }
    static const uint16_t more[] = {'a', ' ', '"', '\\', '\t', '\\', '"', 0x7f, 0x80, 0x7ff, 0x800, 0xd55c, 0xd7ff, 0xd800, 0xdbff, 0xdc00, 0xdfff, 0xe000, 0xffff, '\n', 1};
    srandom(9);
    for (int t = 0; t < 200000; t++) {
        size_t n = t % 1000 ? (size_t)random() % 40 : MOST - (size_t)random() % 3;
        for (size_t k = 0; k < n; k++) s[k] = random() % 4 ? more[(size_t)random() % (sizeof more / sizeof more[0])] : (uint16_t)(random() % 0xffff + 1);
        one(s, n);
    }
    for (size_t k = 0; k < MOST; k++) s[k] = k % 2 ? ' ' : 'a'; /* the most arguments, and the most bytes */
    one(s, MOST), one(s + 1, MOST - 1);
    for (size_t k = 0; k < MOST; k++) s[k] = 0xffff;
    one(s, MOST);
    printf("rt_args: ok (%lu lines)\n", lines);
    return 0;
}
