#!/usr/bin/env python3
"""RFC-0197 에서 고친 것들을 지키는 시험. 쓰기: python3 tests/review.py <묶음>… (impl/ 에서)

묶음마다 한 줄 `[PASS]`/`[FAIL]` 을 낸다. 함수 하나가 묶음 하나다: 잘못된 것을 글로 모아 돌려주고, 빈 목록이면 통과다.
"""
import glob
import os
import re
import resource
import signal
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

BIN = os.path.abspath(os.environ.get("LOWENTC", "build/lowentc"))
SAN = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]


def sh(argv, cwd=None, env=None, timeout=60, stdin=b""):
    e = dict(os.environ, **(env or {}))
    p = subprocess.run(argv, cwd=cwd, env=e, input=stdin, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    return p.returncode, p.stdout.decode("utf-8", "replace")


def last(text):
    lines = text.strip().splitlines()
    return lines[-1] if lines else ""


def put(path, text):
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    return path


def emit(d, name, src, *cc, flags=()):
    """src 를 C 로 내고 짓는다. 실패하면 RuntimeError."""
    low, c, exe = (os.path.join(d, name + x) for x in (".low", ".c", ".bin"))
    put(low, src)
    p = subprocess.run([BIN, low, "--emit-c", *flags], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if p.returncode:
        raise RuntimeError(f"{name}: --emit-c gave {p.returncode}: {last(p.stderr.decode())}")
    with open(c, "wb") as f:
        f.write(p.stdout)
    rc, out = sh(["cc", "-w", "-O1", *cc, "-o", exe, c, "-lm", "-lpthread", "-lrt"], timeout=120)
    if rc:
        raise RuntimeError(f"{name}: cc: {out[:300]}")
    return low, exe


# ── F1 — 이름 · 경로 · 대상에 든 글자가 명령이 되지 않는다 ──────────────────────────────
def command(d):
    bad = []
    main = "module app .\nfn main output u8 . do return 42 . end .\n"
    pkg = 'package name "{n}" .\npackage version "0.1.0" .\nbuild entry "a.low" .\n'
    mark = os.path.join(d, "ran")
    put(os.path.join(d, "app.low"), main)
    for what, argv in {
        "target": [BIN, "build", "app.low", "--target", f"x;touch {mark}"],
        "file name": [BIN, "build", f"a;touch ran;.low"],
    }.items():
        if what == "file name":
            put(os.path.join(d, "a;touch ran;.low"), main)
        sh(argv, cwd=d)
        if os.path.exists(mark):
            bad.append(f"{what} ran a command")
            os.unlink(mark)
    for what, text in {
        "extern name": 'unsafe extern proc c_x do input x i32 . output i32 . effects unsafe . link "abs(1);}" . end .\n',
        "library": 'unsafe extern proc c_x do input x i32 . output i32 . effects unsafe . link "abs" from "m;touch ran" . end .\n',
    }.items():
        rc, out = sh([BIN, put(os.path.join(d, "ex.low"), "module ex .\n" + text), "--check"])
        if rc == 0 or "E-LINK-NAME" not in out:
            bad.append(f"{what}: not refused")
    q = os.path.join(d, "pk")
    os.makedirs(q, exist_ok=True)
    put(os.path.join(q, "a.low"), main)
    for n in ("../x", "a/b", "a\\\\b", "a:b", "-x", ".x", "n" * 64):          # 정본 §5.7 (7)
        put(os.path.join(q, "pkg.low"), pkg.format(n=n))
        rc, out = sh([BIN, "build"], cwd=q)
        if rc == 0 or "E-PKG-NAME" not in out or os.path.exists(os.path.join(d, "x")):
            bad.append(f"package name {n!r}: exit {rc}: {last(out)[:100]}")
    for n in ("gr-ee.ter", "n" * 63):
        put(os.path.join(q, "pkg.low"), pkg.format(n=n))
        rc, out = sh([BIN, "build"], cwd=q, timeout=120)
        if rc or not os.path.exists(os.path.join(q, "out", n)):
            bad.append(f"package name {n!r} is not built: exit {rc}: {last(out)[:100]}")
    # 바른 것은 그대로 지어진다
    put(os.path.join(d, "it's here.low"), main)
    rc, out = sh([BIN, "build", "it's here.low"], cwd=d, timeout=120)
    rc2 = sh([os.path.join(d, "it's here")])[0] if rc == 0 else -1
    if rc2 != 42:
        bad.append(f"a quote and a space in the file name: build {rc}, run {rc2}")
    return bad


# ── F2 — 길이가 긴 이름 · 가득 찬 상자 ────────────────────────────────────────────────
def names(n):
    def z(p):
        return p + "x" * n
    st, f1, f2 = z("Sta"), z("fia"), z("fib")
    return f"""module m .
struct {st} do {f1} u64 . {f2} u64 . end .
fn g input a u64 . output {st} . do return lit {st} do {f1} a. . {f2} 7 . end . . end .
"""


def overrun(d):
    bad = []
    for n in (1, 60, 400, 3000):
        low, exe = emit(d, f"n{n}", names(n), *SAN)
        vm, c = last(sh([BIN, "--run", "g", low, "5"])[1]), last(sh([exe, "g", "5"])[1])
        if vm != c or "ERROR" in c or not vm.startswith("g(5) = {"):
            bad.append(f"names of {n}: vm {vm[:60]!r} c {c[:60]!r}")
    src = open("src/low_cbe_prelude.c", encoding="utf-8").read() + open("src/low_cbe_tagged.c", encoding="utf-8").read()
    if src.count("lw_nbox++") != 1:
        bad.append("a box is taken outside lw_boxat")
    return bad


# ── F3 — 일꾼 스레드와 신호 ──────────────────────────────────────────────────────────
GROUPS = """module m .
struct pr do a u64 . b u64 . end .
fn half input n u64 . output option u64 . do return some expr n. * 10 . . . end .
fn mk input n u64 . output pr . do return lit pr do a n. . b expr n. * 2 . . end . . end .
proc drive input n u64 . output u64 . effects state . do
  var r u64 0 .
  var i u64 0 .
  let kp option u64 some 7 . .
  while lt i. n. . do
    task_group do
      let h1 task option u64 spawn half i. . .
      let p1 task pr spawn mk i. . .
      let a option u64 await h1. . .
      let pa pr await p1. . .
      let h2 task option u64 spawn half add i. 1 . . .
      let p2 task pr spawn mk add i. 1 . . .
      let b option u64 await h2. . .
      let pb pr await p2. . .
      set r. expr r. + some_value a. . * 1000 + some_value b. . + field pa. b . * 7 + field pb. a . . .
    end .
    set i. add i. 1 . .
  end .
  return add r. some_value kp. . . .
end .
"""

def waiters(n):
    rd = "".join(f"    spawn rd k. {i + 10} subslice buf. {i * 64} {i * 64 + 64} . .\n" for i in range(n))
    return f"""module y .
proc rd input k cap io . input fd u64 . input buf mut slice u8 . output u64 . effects io . do
  let r option u64 call_builtin reactor_new k. subslice buf. 0 32 . 1 . .
  guard is_some r. . else return 90 . .
  let n option usize call_builtin r_read k. some_value r. . fd. subslice buf. 32 34 . . .
  call_builtin write_out k. 1 "x" .
  return 0 .
end .
proc main input k cap io . input al cap allocator . output u8 . effects alloc io state . do
  let b0 option mut slice u8 alloc_bytes al. capacity 4096 . .
  guard is_some b0. . else return 69 . .
  var buf mut slice u8 some_value b0. . .
  task_group do
{rd}  end .
  return 0 .
end .
"""


def threads(d):
    bad = []
    low, big = emit(d, "groups", GROUPS, *SAN)
    want = last(sh([BIN, "--run", "drive", low, "60"])[1])
    small = emit(d, "groups_small", GROUPS, *SAN, "-DLW_RECPOOL=64", "-DLW_BOXPOOL=64")[1]
    for label, exe in (("", big), (" small pools", small)):
        for w in ("0", "1", "4"):
            env = {} if w == "0" else {"LOWENT_THREADS": "1", "LOWENT_WORKERS": w}
            rc, out = sh([exe, "drive", "60"], env=env)   # ASan 의 누출 검사가 표 · 스택을 놓는지도 본다
            if last(out) != want or rc:
                bad.append(f"{w} workers{label}: {last(out)[:80]!r}, the VM says {want!r}")
    # 기다리는 태스크 스물 — 맨 나중에 기다린 것만 준비된다. 그리고 처리기가 있는 신호가 끼어든다
    n = 20
    _, exe = emit(d, "wait", waiters(n))
    sig = put(os.path.join(d, "sig.c"), "#include <signal.h>\nstatic void h(int s){(void)s;}\n__attribute__((constructor)) static void c(void)"
              "{struct sigaction a={0};a.sa_handler=h;sigaction(SIGUSR1,&a,0);}\n")
    rc, out = sh(["cc", "-w", "-O1", "-o", exe, exe[:-4] + ".c", sig, "-lm", "-lpthread", "-lrt"], timeout=120)
    if rc:
        return bad + ["wait: cc " + out[:200]]

    def run(env):
        pipes = [os.pipe() for _ in range(n)]
        hi = [os.dup2(r, 200 + i) for i, (r, _) in enumerate(pipes)]

        def pre():
            for i in range(n):
                os.dup2(200 + i, 10 + i)
        p = subprocess.Popen([exe], preexec_fn=pre, close_fds=False, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=dict(os.environ, **env))
        try:
            time.sleep(0.2)
            os.kill(p.pid, signal.SIGUSR1)
            time.sleep(0.05)
            os.write(pipes[n - 1][1], b"zz")
            os.set_blocking(p.stdout.fileno(), False)
            got, end = b"", time.time() + 5
            while not got and time.time() < end and p.poll() is None:
                time.sleep(0.01)
                got = p.stdout.read() or b""
            first = len(got)
            for _, w in pipes[:-1]:
                os.write(w, b"zz")
            try:
                rc = p.wait(5)
            except subprocess.TimeoutExpired:
                rc = "hang"
            got += p.stdout.read() or b""
            return "" if (first, len(got), rc) == (1, n, 0) else f"first {first}, all {len(got)}, exit {rc}"
        finally:
            if p.poll() is None:
                p.kill()
            p.wait()
            p.stdout.close()
            for x in hi + [x for q in pipes for x in q]:
                os.close(x)
    for be in ("epoll", "poll", "aio"):
        for env in ({}, {"LOWENT_THREADS": "1", "LOWENT_WORKERS": "2"}):
            r = run(dict(env, LOWENT_REACTOR=be))
            if r:
                bad.append(f"{be}{' threads' if env else ''}: {r}")
    return bad


# ── F4 — 정해진 칸이 차서 조용히 덜 보는 곳이 없다 ──────────────────────────────────────
def filler(n):
    """파일의 뜻과 관계없는 선언 다섯 갈래를 n 개씩."""
    one = ("fn zzf{i} input zzx u8 . output u8 . do return zzx. . end .", "struct Zzs{i} do zza u8 . end .",
           "enum Zze{i} do zza{i} . zzb{i} . end .", "trait Zzt{i} do zzo{i} input s self . output u64 . end .",
           "fn zzg{i} input comptime zzt type . input zzx zzt . output zzt . do return zzx. . end .")
    return "\n".join(t.format(i=i) for t in one for i in range(n)) + "\n"


def codes(path):
    rc, out = sh([BIN, "--check", path], cwd="tests")
    return rc, set(re.findall(r"\bE-[A-Z0-9-]+", out))


def limits(d):
    bad = []
    fill = filler(300)
    files = sorted(glob.glob(os.path.abspath("tests/*.low")) + glob.glob(os.path.abspath("tests/*/*.low")))

    # 시험 폴더를 본뜬 자리(링크) — 끼운 파일이 이웃 파일과 `lib/` 를 원래처럼 찾는다
    os.makedirs(os.path.join(d, "r", "impl", "tests"))
    os.symlink(os.path.abspath("../lib"), os.path.join(d, "r", "lib"))
    for x in sorted({os.path.dirname(f) for f in files}):
        at = os.path.join(d, "r", os.path.relpath(x, os.path.abspath("..")))
        os.makedirs(at, exist_ok=True)
        for y in os.listdir(x):
            if not os.path.isdir(os.path.join(x, y)):
                os.symlink(os.path.join(x, y), os.path.join(at, y))

    def one(path):
        rc, want = codes(path)
        src = open(path, encoding="utf-8", errors="surrogateescape").read()
        m = re.search(r"^module [^\n]*\n", src, re.M)
        if not m or (rc and not want) or "include_text" in src or re.search(r"^\s*absorbs? ", src, re.M):
            return None                                    # 이웃 파일의 실제 자리 · 파일 머리에 묶인 것은 이 시험의 꼴로 옮기지 못한다
        p = os.path.join(d, "r", os.path.relpath(os.path.dirname(path), os.path.abspath("..")), "zz_" + os.path.basename(path))
        with open(p, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.write(src[:m.end()] + fill + src[m.end():])
        rc2, got = codes(p)
        os.remove(p)
        name = os.path.basename(path)
        if want - got:
            return f"{name}: {', '.join(sorted(want - got))} is no longer seen once 1,500 declarations stand before it"
        if not rc and rc2:
            return f"{name}: refused once 1,500 declarations stand before it ({', '.join(sorted(got - want))})"
        return ""
    with ThreadPoolExecutor(min(16, os.cpu_count() or 4)) as ex:
        res = [r for r in ex.map(one, files) if r is not None]
    if len(res) < 200:
        bad.append(f"only {len(res)} files were measured")
    bad += [r for r in res if r][:5]
    # 칸이 80 개인 구조체 — 71 번째 `bool` 칸의 바이트도 잰다
    n = 80
    low, exe = emit(d, "wide", "module app .\nstruct big do\n" + "".join(f"  f{i} bool .\n" for i in range(n)) + "end .\n"
                    "export fn t input b slice u8 . output u64 . do\n  let v option view big try_view big b. . .\n"
                    "  if is_some v. . do return 1 . end .\n  return 42 .\nend .\n")
    for at, want in ((70, "42"), (None, "1")):
        arg = "[" + ",".join("7" if i == at else "0" for i in range(n)) + "]"
        for who, argv in (("vm", [BIN, "--run", "t", low, arg]), ("c", [exe, "t", arg])):
            if f") = {want}\n" not in sh(argv)[1] + "\n":
                bad.append(f"{who}: a struct of {n} `bool` fields with a bad byte at {at} is not answered {want}")
    rc, out = sh([BIN, "--run", "t", low, *map(str, range(80))])
    if rc == 0 or "E-CLI-ARGLIST" not in out:
        bad.append(f"80 plain arguments: {last(out)[:80]}")
    # 제네릭 복제로 원문의 수백 배가 되는 나무
    gen = "module big .\n" + "".join(f"struct S{i} do a u64 . end .\n" for i in range(40))
    gen += "fn g input comptime tt type . input x tt . input y u64 . output u64 . do\n  var s u64 y. .\n" + "  set s. add mod s. 1000 . 7 . .\n" * 300 + "  return s. .\nend .\n"
    gen += "".join(f"fn u{i} input t u64 . output u64 . do\n  let v S{i} lit S{i} do a 1 . end . .\n  return g S{i}. v. t. . .\nend .\n" for i in range(40))
    rc, out = sh([BIN, "--check", put(os.path.join(d, "gen.low"), gen)])
    if rc:
        bad.append(f"40 copies of a 300-line generic: {out[:120]}")
    # 잠금 파일 — 적은 것을 전부 읽는다(이름에 빈칸이 있어도)
    os.makedirs(os.path.join(d, "p"))
    k = 90
    for i in range(k):
        put(os.path.join(d, "p", f"text number {i} {'x' * 60}.txt"), f"{i}")
    put(os.path.join(d, "p", "pkg.low"), 'package name app .\npackage version "0.1.0" .\n')
    main = put(os.path.join(d, "p", "app.low"), "module app .\n"
               "fn same input a slice u8 . output slice u8 . do return a. . end .\n" + "".join(
        f'let t{i} slice u8 comptime same include_text "text number {i} {"x" * 60}.txt" . . . .\n' for i in range(k)) + "fn main output u8 . do return 42 . end .\n")
    rc, out = sh([BIN, "--lock-write", main], cwd=os.path.join(d, "p"))
    lock = os.path.join(d, "p", "pkg.lock")
    if rc or not os.path.exists(lock) or open(lock).read().count("include:") != k:
        bad.append(f"--lock-write of {k} files: {last(out)[:120]}")
    else:
        rc, out = sh([BIN, "--check", main], cwd=os.path.join(d, "p"))
        put(os.path.join(d, "p", f"text number {k - 1} {'x' * 60}.txt"), "changed")
        rc2, out2 = sh([BIN, "--check", main], cwd=os.path.join(d, "p"))
        if rc or not rc2 or "E-DEP-HASH" not in out2:
            bad.append(f"lock of {k} files: {rc} {last(out)[:80]} / changed: {rc2} {last(out2)[:80]}")
    return bad


# ── F5 — 메모리를 못 받으면 말하고 멈춘다 ──────────────────────────────────────────────
def memory(d):
    bad = []
    src = put(os.path.join(d, "m.low"), "module m .\n" + "".join(
        f"fn f{i} input a u64 . output u64 . do\n  var s u64 a. .\n" + "  set s. add mod s. 1000 . 7 . .\n" * 20 + "  return s. .\nend .\n" for i in range(400)))

    def under(mb, *argv):
        cap = (lambda: resource.setrlimit(resource.RLIMIT_AS, (mb << 20, mb << 20))) if mb else None
        p = subprocess.run([BIN, *argv], stdout=subprocess.PIPE, stderr=subprocess.PIPE, preexec_fn=cap, timeout=60)
        return p.returncode, p.stdout, p.stderr
    low = next((mb for mb in range(16, 400, 2) if under(mb, "--version")[0] == 0), None)
    if low is None:
        return ["`--version` does not start under 400 MiB"]
    stopped = 0
    for mode in ("--emit-c", "--emit-gir", "--doc", "--fmt"):
        whole = under(0, mode, src)
        for mb in range(low, low + 60, 3):
            rc, out, err = under(mb, mode, src)
            stopped += b"out of memory" in err
            if rc == 0 and out != whole[1]:
                bad.append(f"{mode} under {mb} MiB: exit 0 with {len(out)} of {len(whole[1])} bytes")
                break
    if not stopped:
        bad.append("no run was stopped by the limit — nothing was measured")
    return bad


# ── F6 — 파일은 다 쓴 것만 나타나고, 긴 것은 자르지 않고 말하고, 모르는 옵션은 거절한다 ──────────
def files(d):
    bad = []
    env = {"HOME": os.path.join(d, "h")}
    os.mkdir(env["HOME"])
    ok = "module app .\nfn main output u8 . do return 42 . end .\n"

    def expect(what, argv, want, rcs, **kw):
        rc, out = sh([BIN, *argv], cwd=d, env=env, **kw)
        if rc not in rcs or want not in out:
            bad.append(f"{what}: exit {rc}: {last(out)[:120]}")
    # 쓰기가 도중에 실패하는 --fix (파일 크기 한도) — 원본이 그대로여야 한다
    fixable = "module app .\nfn f input x u64 . output u64 . effects none . do return x. . end .\n" + "rem padding\n" * 400
    src = put(os.path.join(d, "fix.low"), fixable)
    os.symlink("fix.low", os.path.join(d, "link.low"))

    def small():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (1000, 1000))
    p = subprocess.run([BIN, "--fix", src], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, preexec_fn=small)
    if open(src, encoding="utf-8").read() != fixable or p.returncode == 0:
        bad.append(f"--fix that cannot finish writing: exit {p.returncode}, {os.path.getsize(src)} of {len(fixable)} bytes are left")
    sh([BIN, "--fix", "link.low"], cwd=d)
    if "effects none" in open(src, encoding="utf-8").read() or not os.path.islink(os.path.join(d, "link.low")):
        bad.append("--fix through a symbolic link does not change the file it names")
    if [f for f in os.listdir(d) if ".tmp." in f]:
        bad.append("a temporary file is left behind")
    put(os.path.join(d, "m.low"), ok)
    expect("build -o", ["build", "m.low", "-o", "x"], "not understood", (2,))
    expect("build with two files", ["build", "m.low", "m2.low"], "not understood", (2,))
    put(os.path.join(d, "types.low"), "module types .\nexport struct p do x u64 . end .\n")
    expect("--emit-c of a module without ops", ["--emit-c", "types.low"], "", (0,))
    deep = os.path.join(d, *(c * 200 for c in "abc"))
    os.makedirs(deep)
    put(os.path.join(deep, "m.low"), ok)
    expect("--check of a 600-byte path", ["--check", os.path.join(deep, "m.low")], "check: ok", (0,))
    put(os.path.join(d, "n.low"), f"module app .\nuse {'n' * 70} from \"x.low\" .\nfn main output u8 . do return 42 . end .\n")
    expect("a `use` name of 70 letters", ["--check", "n.low"], "longer than", (2,))
    put(os.path.join(d, "a.low"), "module app .\nuse args .\nproc main input k cap args . output u8 . effects none . do return add 40 cast u8 mod len k. . 256 . . . . end .\n")
    rc, out = sh([BIN, "run", "a.low", *map(str, range(90))], cwd=d, env=env)
    _, exe = emit(d, "a2", open(os.path.join(d, "a.low"), encoding="utf-8").read())
    nrc, _ = sh([exe, *map(str, range(90))])
    if not out.rstrip().endswith("= 130") or nrc != 130:          # 40 + 90
        bad.append(f"90 arguments for `main`: VM {last(out)[-20:]!r}, native exit {nrc}")
    # 진단이 제 파일의 이름을 댄다 — 소유 검사가 마지막으로 훑은 폼의 것을 대거나 비웠다
    own = "struct {1} do fd u64 . end .\nenum er do e0 . end .\n{0}proc {1}_shut input c owned {1} . output result u64 er . effects none . errors e0 . do\n  drop c. .\n  return ok 1. .\nend .\n"
    put(os.path.join(d, "lib_a.low"), "module lib_a .\n" + own.format("export ", "h"))
    put(os.path.join(d, "two.low"), "module two .\nuse lib_a from \"lib_a.low\" .\n" + own.format("", "k") +
        "proc f input p owned k . output u64 . effects none . do\n  return 0 .\nend .\n")
    expect("the file of an ownership fault", ["--check", "two.low"], "two.low:9:0 E-OWN-INCOMPLETE", (1,))
    # `clobber` 낱말은 하나도 버리지 않는다 — 버리면 C 컴파일러가 그 레지스터에 값을 둔다
    regs = ["flags", "memory"] + [f"xmm{i}" for i in range(16)]
    put(os.path.join(d, "asm.low"), "module asm .\nunsafe proc f\n  input k cap machine .\n  input a u64 .\n  output u64 .\n  effects unsafe .\n  asm x86_64 .\n"
        f"      reg a .\n      out reg r .\n      clobber {' '.join(regs)} .\n      options nomem .\ndo\n  text ASM\n    mov {{a}}, {{r}}\nASM\nend .\n")
    rc, out = sh([BIN, "--emit-c", "asm.low"], cwd=d)
    if rc or any(f'"{r}"' not in out for r in regs[2:]):
        bad.append(f"18 `clobber` registers: exit {rc}, missing {[r for r in regs[2:] if f'{chr(34)}{r}{chr(34)}' not in out][:4]} {last(out)[:80] if rc else ''}")
    put(os.path.join(d, "pkg.low"), f'package name app .\npackage version "0.1.0" .\nbuild entry "{"e" * 300}.low" .\n')
    expect("a manifest value of 300 bytes", ["build"], "E-PKG-FORM", (1, 2))
    # HOME 이 없으면 짐작할 수 있는 /tmp 이름에 받지 않는다
    put(os.path.join(d, "pkg.low"), 'package name app .\npackage version "0.1.0" .\nuse z from "https://127.0.0.1:1/z.low" .\n')
    e = {k: v for k, v in os.environ.items() if k != "HOME"}
    p = subprocess.run([BIN, "fetch"], cwd=d, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    if p.returncode == 0 or b"no HOME" not in p.stdout:
        bad.append(f"`fetch` without HOME: exit {p.returncode}: {last(p.stdout.decode())[:120]}")
    return bad


GROUPS_OF = {
    "command": (command, "a file name, a target, an `extern` link name or a library name never becomes a shell command, a package name that is not a plain file name is E-PKG-NAME, and a quote and a space in a file name still build"),
    "overrun": (overrun, "a value whose type and field names are up to 3,000 bytes long prints the same in the VM and in C with no write past the buffer, and every box goes through one checked place"),
    "threads": (threads, "tasks on worker threads keep the results of earlier groups, also with 64-slot pools, and leave nothing allocated; a signal does not end a wait for input; 20 tasks can wait at once on epoll, poll and aio"),
    "limits": (limits, "1,500 unrelated declarations before a program change neither what is refused nor what is accepted; the 71st `bool` field of a struct is checked; a lock file of 90 entries with spaces in their names is read whole"),
    "memory": (memory, "when memory runs out the compiler says so and stops: no run that ends with 0 writes a shorter C, G-IR, document or source"),
    "files": (files, "a `--fix` that cannot finish leaves the source as it was; a path, a name or an argument too many is refused, not shortened; `build` refuses what it does not know; nothing is downloaded to a guessable name"),
}


def main(argv):
    rc = 0
    for name in argv or list(GROUPS_OF):
        fn, says = GROUPS_OF[name]
        with tempfile.TemporaryDirectory(prefix="lowrev.") as d:
            try:
                bad = fn(d)
            except (RuntimeError, subprocess.TimeoutExpired) as e:
                bad = [str(e)[:300]]
        print(f"  [PASS] review {name}: {says}" if not bad else f"  [FAIL] review {name}: " + "; ".join(bad))
        rc |= bool(bad)
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
