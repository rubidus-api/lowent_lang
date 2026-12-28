/* low_hostio.inc — 바이트를 읽고 쓰는 운영체제 호출 (RFC-0191 D8 · 2026-12-27)
 *
 * 원본은 이 파일 하나다. VM(`low_vm_loop.c`)은 그대로 `#include` 하고, 방출기는 `scripts/gen-hostfault-blob.py` 가 만든
 * 문자열로 같은 글을 찍는다. C 의 `FILE` 을 거치지 않는다: 부름 하나가 호출 하나이고, 오류는 그 자리에서 온다.
 *
 * 장치 번호: 0 표준 입력 · 1 표준 출력 · 2 표준 오류 · 16 부터 파일. 파일 번호에는 세대가 들어 있어 닫은 번호는 다시 맞지 않는다.
 * 답: 0 이상이면 바이트 수나 번호, 음수면 까닭(아래). 끝은 0 이고 오류가 아니다.
 *
 * 앞서 정해 둘 것: LW_IO_BEFORE(fd) — 표준 출력에 쓰기 전에 다른 층이 쥔 바이트를 비운다. LW_IO_BAD(글) — 틀린 번호.
 */
#define LW_IO_NOSPACE (-1LL)
#define LW_IO_CLOSED  (-2LL)
#define LW_IO_ABSENT  (-3LL)
#define LW_IO_DENIED  (-4LL)
#define LW_IO_EXISTS  (-5LL)
#define LW_IO_FAILED  (-9LL)
#define LW_IO_NFILE 64

static struct { int fd1; unsigned gen; int pipe; } lw_io_tab[LW_IO_NFILE];

static long long lw_io_why(int e) {
    if (e == ENOSPC || e == EFBIG) return LW_IO_NOSPACE;
#ifdef EDQUOT
    if (e == EDQUOT) return LW_IO_NOSPACE;
#endif
    if (e == EPIPE) return LW_IO_CLOSED;
#ifdef ECONNRESET
    if (e == ECONNRESET) return LW_IO_CLOSED;
#endif
    if (e == ENOENT || e == ENOTDIR) return LW_IO_ABSENT;
    if (e == EACCES || e == EPERM || e == EROFS) return LW_IO_DENIED;
    if (e == EEXIST) return LW_IO_EXISTS;
    return LW_IO_FAILED;
}

/* 주입된 실패(LOW_HOST_FAULT)의 까닭 — 없으면 0 */
static long long lw_io_fault(int hf) {
    return hf == 1 ? LW_IO_FAILED : hf == 3 ? LW_IO_NOSPACE : hf == 4 ? LW_IO_CLOSED : 0;
}

/* 장치 번호 → 칸. 파일이 아니면 -1, 닫혔거나 지어낸 번호면 -2 */
static int lw_io_slot(long long dev) {
    if (dev < 16) return -1;
    dev -= 16;
    int s = (int)(dev % LW_IO_NFILE);
    if (dev / LW_IO_NFILE != (long long)lw_io_tab[s].gen || !lw_io_tab[s].fd1) return -2;
    return s;
}

#ifdef _WIN32
#define lw_io_sysread(fd, p, n)  _read((fd), (p), (unsigned)(n))
#define lw_io_syswrite(fd, p, n) _write((fd), (p), (unsigned)(n))
static int lw_io_retry(int fd, int out) { (void)fd; (void)out; return errno == EINTR; }
static int lw_io_sysopen(const char *path, int mode) {
    wchar_t w[4096];
    if (!lw_w_path((const unsigned char *)path, strlen(path), w, 4096)) { errno = ENOENT; return -1; }   /* 앞머리(LW_HDR_WIN)에 있다 */
    const int fl = _O_BINARY | _O_NOINHERIT |
                   (mode == 0 ? _O_RDONLY : mode == 1 ? _O_WRONLY | _O_CREAT | _O_TRUNC
                    : mode == 2 ? _O_WRONLY | _O_CREAT | _O_APPEND : _O_WRONLY | _O_CREAT | _O_EXCL);
    return _wopen(w, fl, _S_IREAD | _S_IWRITE);
}
#define lw_io_sysclose(fd)       _close(fd)
#define lw_io_syspipe(fd)        0
#define lw_io_sysseek(fd, o, w)  _lseeki64((fd), (o), (w))
#else
#define lw_io_sysread(fd, p, n)  read((fd), (p), (n))
#define lw_io_syswrite(fd, p, n) write((fd), (p), (n))
/* 끊긴 호출은 다시 하고, 기다리지 않는 통로면 준비될 때까지 기다린다 */
static int lw_io_retry(int fd, int out) {
    if (errno == EINTR) return 1;
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        struct pollfd pf = { fd, (short)(out ? POLLOUT : POLLIN), 0 };
        return poll(&pf, 1, -1) >= 0 || errno == EINTR;
    }
    return 0;
}
static int lw_io_sysopen(const char *path, int mode) {
    const int fl = O_CLOEXEC | O_NOCTTY |
                   (mode == 0 ? O_RDONLY : mode == 1 ? O_WRONLY | O_CREAT | O_TRUNC
                    : mode == 2 ? O_WRONLY | O_CREAT | O_APPEND : O_WRONLY | O_CREAT | O_EXCL);
    return open(path, fl, 0666);
}
#define lw_io_sysclose(fd)       close(fd)
static int lw_io_syspipe(int fd) { struct stat st; return fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode); }
#define lw_io_sysseek(fd, o, w)  lseek((fd), (off_t)(o), (w))
#endif

/* `cap file_system` 으로 부른 자리는 연 파일만 만진다 */
static long long lw_io_file(long long dev) {
    if (dev < 16) LW_IO_BAD("this is not an open file (`cap file_system` reaches files, not the standard streams)");
    return dev;
}

#define LW_IO_MAX ((size_t)1 << 30)   /* 한 번에 1 GiB — 어떤 기계는 2 GiB 에서 거절한다 */

static long long lw_io_read(long long dev, unsigned char *p, size_t n) {
    const int s = lw_io_slot(dev);
    if (s == -2 || (s < 0 && dev != 0)) { LW_IO_BAD("not a readable device: 0 is the standard input, a file comes from an open"); return LW_IO_FAILED; }
    const int fd = s < 0 ? 0 : lw_io_tab[s].fd1 - 1;
    unsigned long k = 1;
    const int hf = lw_hf_probe(s < 0 ? "in" : "read", &k);
    if (lw_io_fault(hf)) return lw_io_fault(hf);
    if (hf == 2) n = lw_hf_cap(n, k);
    if (n > LW_IO_MAX) n = LW_IO_MAX;
    if (!n) return 0;
    for (;;) {
        const long long r = (long long)lw_io_sysread(fd, p, n);
        if (r >= 0) return r;
        if (!lw_io_retry(fd, 0)) return lw_io_why(errno);
    }
}

static long long lw_io_write(long long dev, const unsigned char *p, size_t n) {
    const int s = lw_io_slot(dev);
    if (s == -2 || (s < 0 && dev != 1 && dev != 2)) { LW_IO_BAD("not a writable device: 1 is the standard output, 2 the standard error, a file comes from an open"); return LW_IO_FAILED; }
    const int fd = s < 0 ? (int)dev : lw_io_tab[s].fd1 - 1;
    if (s < 0) LW_IO_BEFORE(fd);
    unsigned long k = 1;
    const int hf = lw_hf_probe(s < 0 ? "out" : "write", &k);
    if (lw_io_fault(hf)) return lw_io_fault(hf);
    if (hf == 2) n = lw_hf_cap(n, k);
    if (n > LW_IO_MAX) n = LW_IO_MAX;
    if (!n) return 0;
    long long r;
#ifndef _WIN32
    /* 이름 있는 파이프를 연 파일이면, 받는 쪽이 끊겨도 프로그램을 끝내지 않고 까닭을 준다. 표준 출력은 관례대로 신호로 끝난다. */
    sigset_t pipe_only, before, waiting;
    const int guard = s >= 0 && lw_io_tab[s].pipe;
    int had = 0;
    if (guard) {
        sigemptyset(&pipe_only); sigaddset(&pipe_only, SIGPIPE);
        sigpending(&waiting); had = sigismember(&waiting, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &pipe_only, &before);
    }
#endif
    for (;;) {
        r = (long long)lw_io_syswrite(fd, p, n);
        if (r >= 0) break;
        if (!lw_io_retry(fd, 1)) { r = lw_io_why(errno); break; }
    }
#ifndef _WIN32
    if (guard) {
        int sig;
        if (r == LW_IO_CLOSED && !had) sigwait(&pipe_only, &sig);
        pthread_sigmask(SIG_SETMASK, &before, NULL);
    }
#endif
    return r;
}

static long long lw_io_open(const unsigned char *path, size_t n, long long mode) {
    char pb[4096];
    if (mode < 0 || mode > 3) { LW_IO_BAD("open mode must be 0 (read), 1 (create), 2 (append) or 3 (create new)"); return LW_IO_FAILED; }
    if (n == 0 || n >= sizeof pb || memchr(path, 0, n)) return LW_IO_ABSENT;
    memcpy(pb, path, n); pb[n] = 0;
    const int hf = lw_hf_probe("open", 0);
    if (lw_io_fault(hf)) return lw_io_fault(hf);
    int s = 0;
    while (s < LW_IO_NFILE && lw_io_tab[s].fd1) s++;
    if (s >= LW_IO_NFILE) return LW_IO_FAILED;
    int fd;
    do fd = lw_io_sysopen(pb, (int)mode); while (fd < 0 && errno == EINTR);
    if (fd < 0) return lw_io_why(errno);
    lw_io_tab[s].fd1 = fd + 1;
    lw_io_tab[s].pipe = lw_io_syspipe(fd);
    return 16 + s + (long long)lw_io_tab[s].gen * LW_IO_NFILE;
}

/* 닫기는 다시 하지 않는다: 리눅스는 오류를 내도 이미 닫았고, 그 사이 같은 번호를 다른 곳이 열었을 수 있다 */
static long long lw_io_close(long long dev) {
    const int s = lw_io_slot(dev);
    if (s == -2 || (s < 0 && (dev < 0 || dev > 2))) { LW_IO_BAD("not an open device"); return LW_IO_FAILED; }
    if (s < 0) return 0;
    const int fd = lw_io_tab[s].fd1 - 1;
    lw_io_tab[s].fd1 = 0; lw_io_tab[s].gen++;
    const int hf = lw_hf_probe("close", 0);
    const int r = lw_io_sysclose(fd);
    if (lw_io_fault(hf)) return lw_io_fault(hf);
    return r == 0 || errno == EINTR ? 0 : lw_io_why(errno);
}

static long long lw_io_seek(long long dev, long long off, long long whence) {
    const int s = lw_io_slot(dev);
    if (s < 0) { LW_IO_BAD("only an open file can be moved in"); return LW_IO_FAILED; }
    if (whence < 0 || whence > 2) { LW_IO_BAD("seek whence must be 0 (set), 1 (cur) or 2 (end)"); return LW_IO_FAILED; }
    const long long r = (long long)lw_io_sysseek(lw_io_tab[s].fd1 - 1, off, whence == 0 ? SEEK_SET : whence == 1 ? SEEK_CUR : SEEK_END);
    return r >= 0 ? r : lw_io_why(errno);
}

/* 자리가 찰 때까지 읽는다(옛 `read_in`): 읽은 수, 한 바이트도 못 읽고 실패했으면 음수 */
static long long lw_io_fill(long long dev, unsigned char *p, size_t n) {
    size_t got = 0;
    while (got < n) {
        const long long r = lw_io_read(dev, p + got, n - got);
        if (r < 0 && !got) return r;
        if (r <= 0) break;
        got += (size_t)r;
    }
    return (long long)got;
}
