#!/usr/bin/env python3
"""따옴표 속 글은 이름이 아니다 — 문자열 · 문자 리터럴의 글이 무엇과 같아도 판정과 답이 달라지지 않는가 (W-20270102-2014).

전에는 토큰의 글이 따옴표 **안쪽**이라, 글만 견주는 걷기가 `"send"` 를 낱말로 · `"b"` 를 변수 `b` 로 · 제네릭의 `"t"` 를 타입 인자로 읽었다.
  words   어휘의 낱말 전부(키워드 · 내장 연산, `@` 를 붙인 것 포함)를 순수한 `fn` 의 문자열로 적는다 — 모두 통과한다
  corpus  저장소의 .low 마다 op 의 몸 처음에, 그 op 이 쓰는 이름들을 문자열(한 글자면 문자도)로 묶는 `let` 을 넣는다.
          첫 글자를 `#` 로 바꿔 이름일 수 없게 한 사본과 `--check` 의 말이 같아야 한다(따옴표 속만 빼고)
  value   답으로 보는 것 — 제네릭의 매개변수 이름과 같은 글, 텍스트 리터럴, 이동된 변수의 이름
"""
import collections, concurrent.futures as cf, glob, json, os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BIN = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(HERE, "..", "build", "lowentc")
HEAD = re.compile(r"^[ \t]*(?:export[ \t]+)?(?:fn|proc)[ \t]+[A-Za-z_]\w*", re.M)
BODY = re.compile(r"[ \t]do[ \t]*\n|\.[ \t]+do\b")
WORD = re.compile(r"[A-Za-z_]\w*")
bad = []


def run(*a):
    r = subprocess.run([BIN, *a], capture_output=True, timeout=120, stdin=subprocess.DEVNULL)
    return r.returncode, (r.stdout + r.stderr).decode("utf-8", "replace")


def places(src):
    blank = lambda m: " " * len(m[0])
    clean = re.sub(r'"[^"\n]*"', blank, re.sub(r"\brem\b[^\n]*", blank, src))
    heads = [m.start() for m in HEAD.finditer(clean)] + [len(clean)]
    for a, b in zip(heads, heads[1:]):
        seg = clean[a:b]
        d = BODY.search(seg)
        if d:
            yield a + d.end() - d[0].endswith("\n"), list(dict.fromkeys(WORD.findall(seg)))[:40]


def planted(src, neutral):
    out, last = [], 0
    for pos, names in places(src):
        out.append(src[last:pos])
        last = pos
        for i, n in enumerate(names):
            t = "#" + n[1:] if neutral else n
            out.append(f' let zzq{i} slice u8 "{t}" .')
            if len(n) == 1:
                out.append(f" let zzc{i} u8 '{t}' .")
    return "".join(out) + src[last:]


def corpus(tmp):
    # 모듈 길(`../lib/…`)이 그대로 서도록 나무를 둘 짓는다 — 도서관은 원본 그대로, 시험 글만 바꾼다
    files = sorted(glob.glob(f"{ROOT}/lib/*.low") + glob.glob(f"{HERE}/*.low") + glob.glob(f"{HERE}/prog/*.low"))
    jobs = []
    for f in files:
        src = open(f, encoding="utf-8", errors="replace").read()
        if any(True for _ in places(src)):
            jobs.append((os.path.relpath(f, ROOT), src))
    for side in ("n", "x"):
        for d in ("lib", "impl/tests"):
            shutil.copytree(f"{ROOT}/{d}", f"{tmp}/{side}/{d}", symlinks=True, ignore=lambda p, ns: [n for n in ns if not os.path.isdir(f"{p}/{n}") and not n.endswith((".low", ".txt"))])

    def one(j):
        rel, src = j
        got = []
        for side in ("n", "x"):
            p = f"{tmp}/{side}/{os.path.dirname(rel)}/zz__{os.path.basename(rel)}"
            with open(p, "w", encoding="utf-8") as o:
                o.write(planted(src, side == "n"))
            rc, t = run("--check", p)
            got.append((rc, re.sub(r'"[^"\n]*"|`[^`\n]*`', "", t.replace(f"{tmp}/{side}", ""))))
        return rel, got

    n = ok = 0
    with cf.ThreadPoolExecutor(min(8, os.cpu_count() or 1)) as ex:
        for rel, (a, b) in ex.map(one, jobs):
            n += 1
            ok += a[0] == 0
            if a != b:
                old = set(a[1].split("\n"))
                new = [l.strip() for l in b[1].split("\n") if l not in old][:2]
                bad.append(f"{rel}: {a[0]} -> {b[0]} {' | '.join(new)[:240]}")
    if n < 500 or ok < 400:
        bad.append(f"본 글이 너무 적다 — {n} 개 · 그 가운데 통과하는 것 {ok} 개")
    return n, ok


def words(tmp):
    v = json.load(open(f"{ROOT}/tools/lowent-lsp/words.json"))
    ws = sorted({w if isinstance(w, str) else w["name"] for k in ("keywords", "ops") for w in v[k]} |
                set("and or eq ne lt le gt ge add sub mul div rem len idx move drop alloc ok some err asm link panic machine".split()))
    ws += ["@" + w for w in ws]
    p = f"{tmp}/w.low"
    # 하나씩 op 하나 — 걸리면 그 줄이 낱말을 말한다
    with open(p, "w") as o:
        for i, w in enumerate(ws):
            o.write(f'fn w{i} output u64 . do let s slice u8 "{w}" . return cast u64 len s. . . . end .\n')
    rc, t = run("--check", p)
    if rc:
        hit = sorted({int(m) for m in re.findall(r"w\.low:(\d+):", t)})
        bad.append(f"낱말과 같은 문자열이 거절됐다({len(hit)}): {[ws[h - 1] for h in hit[:12]]} {t[:300]}")
    return len(ws)


VALUE = '''fn len1 input comptime t type . input a slice t . output u64 . do let s slice u8 "t" . return add cast u64 len s. . . cast u64 len a. . . . . end .
fn f1 output u64 . do return len1 u8. "abc" . . end .
fn first input comptime n u64 . output u64 . do let s slice u8 "n" . let c u8 'n' . return add mul 1000 cast u64 idx s. 0 . . . cast u64 c. . . . end .
fn f2 output u64 . do return first 7 . . end .
fn f3 output u64 . do
  let s slice u8 text TAG
send
TAG
  .
  return add mul 1000 cast u64 len s. . . . cast u64 idx s. 0 . . . .
end .
fn f4 output u64 . do let s slice u8 "" . let r slice u8 r"a\\" . return add mul 10 cast u64 len s. . . . cast u64 len r. . . . . end .
'''
WANT = {"f1": "4", "f2": "110110", "f3": "4115", "f4": "2"}


def value(tmp):
    p, c, e = f"{tmp}/v.low", f"{tmp}/v.c", f"{tmp}/v"
    with open(p, "w") as o:
        o.write(VALUE)
    with open(c, "w") as o:
        subprocess.run([BIN, "--emit-c", p], stdout=o, stderr=subprocess.DEVNULL)
    built = subprocess.run(["cc", "-w", "-O1", "-o", e, c, "-lm"], capture_output=True).returncode == 0
    for op, want in WANT.items():
        vm = run("--run", op, p)[1].strip()
        nat = subprocess.run([e, op], capture_output=True, text=True).stdout.strip() if built else "C 가 지어지지 않았다"
        if not vm == nat == f"{op}() = {want}":
            bad.append(f"{op}: 기대 {want} · VM {vm[:160]} · C {nat[:160]}")
    return len(WANT)


with tempfile.TemporaryDirectory(prefix="litname-") as tmp:
    nw, nv = words(tmp), value(tmp)
    nc, ok = corpus(tmp)
if bad:
    print(f"  [FAIL] litname: {len(bad)} place(s) read the text of a quoted literal as a name")
    for b in bad[:12]:
        print("     " + b)
    sys.exit(1)
print(f"  [PASS] litname: a quoted literal is never a name — {nw} vocabulary words as strings, {nc} files with their own names planted as literals ({ok} accepted), {nv} values on VM and C")
