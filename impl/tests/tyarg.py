#!/usr/bin/env python3
"""낱말 여럿인 타입 인자(정본 §6.2.26)의 시험 — 제네릭에 `slice u8` 을 준 글과 그 타입을 손으로 펼친 글이 같은 답을 내는가.

타입 이름이 설 수 있는 자리마다 틀 하나를 둔다. 틀의 `T` 는 타입 자리, `W` 는 낱말 하나만 받는 내장 연산의 타입 자리다. 같은 틀에서 글 둘을 만든다.
  제네릭: T → `t`, W → `t`, 타입은 인자로 준다       손: T → `slice u8`, W → `(slice u8)`, 제네릭이 없다
둘의 판정(진단 번호)이 같고, 통과하면 VM 과 C(빠른 길 · 태그 길)의 답이 손으로 펼친 글의 VM 과 같아야 한다. 한쪽만 거절하면 실패다.

    python3 tests/tyarg.py [<lowentc>] [-v]
"""
import concurrent.futures as cf
import os
import re
import subprocess
import sys
import tempfile

_a = [a for a in sys.argv[1:] if a != "-v"]
BIN = os.path.abspath(_a[0] if _a else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "lowentc"))
SHARED = "struct pt do x u64 . y u8 . end .\nenum col do red . green . end .\n"
# 타입 · 그 타입의 값(사용자가 적는 글) · 값 v 를 수로 읽는 식 · 값 자리에 적는 타입 인자
TYPES = [
    ("slice u8", '"abc"', "add widen u64 idx v. 1 . . cast u64 len v. . . .", "slice u8. ."),
    ("slice u32", "lit slice u32 70000 9 .", "add widen u64 idx v. 0 . . cast u64 len v. . . .", "slice u32. ."),
    ("slice i16", "lit slice i16 -5 9 .", "cast u64 neg idx v. 0 . . .", "slice i16. ."),
    ("option u64", "some 70000 .", "value_or v. 1 .", "option u64. ."),
    ("option u8", "some 200 .", "widen u64 value_or v. 1 . .", "option u8. ."),
    ("option slice u8", 'some "hey" .', "cast u64 len some_value v. . . .", "option slice u8. . ."),
    ("result u64 u8", "ok 9 .", "value_or v. 3 .", "result u64. u8. ."),
    ("result slice u8 u8", 'ok "four" .', "cast u64 len ok_value v. . . .", "result slice u8. . u8. ."),
    ("array 3 u8", "lit array 3 u8 4 5 6 .", "widen u64 idx v. 2 . .", "array 3 u8. ."),
    ("array 2 array 3 u8", "lit array 2 array 3 u8 1 2 3 4 5 6 .", "7", None),
    ("vec 4 u32", "splat 7 .", "widen u64 reduce_add v. . .", "vec 4 u32. ."),
    ("bits 10", "700", "cast u64 v. .", None),
    ("mask 4", "gt splat 7 . splat 3 . .", "1", None),
    ("slice pt", "lit slice pt .", "cast u64 len v. . .", "slice pt. ."),
    ("option pt", "some lit pt do x 8 . y 1 . end . .", "field some_value v. . x .", "option pt. ."),
    ("option col", "some green .", "1", "option col. ."),
    ("slice slice u8", 'lit slice slice u8 "ab" "cde" .', "cast u64 len v. . .", "slice slice u8. . ."),
    ("mut slice u8", '"abc"', "cast u64 len v. . .", "mut slice u8. . ."),
    ("unsafe_ptr u8", "none", "1", "unsafe_ptr u8. ."),
    ("owned pt", "lit pt do x 8 . y 1 . end .", "field v. x .", "owned pt. ."),
    ("ref pt", "none", "1", "ref pt."),
    ("chan u64", "none", "1", "chan u64. ."),
]
# 자리마다 하나. (이름, 제네릭 선언 머리, 몸, 쓰는 쪽) — `{D}` 는 제네릭이면 `input comptime t type .`, 손이면 빈 글.
#   B = 제네릭이면 `(box T)` 이고 손이면 `boxh`, F = 부를 때 op 이름 뒤에 오는 타입 인자.
S = "struct BOX do {D} v T . n u8 . end .\n"
RD = "fn read input v T0 . output u64 . do return EXPR . end .\n"
PLACES = {
    "field-read": S + RD + "fn f output u64 . do let b B lit B do v VAL . n 7 . end . . return add read field b. v . . widen u64 field b. n . . . . end .",
    "field-only-check": S + "fn f input b B . output u64 . do return widen u64 field b. n . . . end .",
    "field-two": "struct BOX do {D} a u8 . v T . w T . n u8 . end .\n" + RD + "fn f output u64 . do let b B lit B do a 1 . v VAL . w VAL . n 7 . end . . return add read field b. w . . widen u64 field b. n . . . . end .",
    "input-output": RD + "fn id {D} input a T . output T . do return a. . end .\nfn f output u64 . do let q T0 VAL . return read id F q. . . . end .",
    "output-box": S + RD + "fn mk {D} input a T . output B1 . do let q B1 lit B1 do v a. . n 3 . end . . return q. . end .\nfn f output u64 . do let q T0 VAL . let b B mk F q. . . return read field b. v . . . end .",
    "let-in-body": RD + "fn id {D} input a T . output T . do let z T a. . let y T z. . return y. . end .\nfn f output u64 . do let q T0 VAL . return read id F q. . . . end .",
    "var-set": RD + "fn id {D} input a T . input b T . output T . do var z T a. . set z. b. . return z. . end .\nfn f output u64 . do let q T0 VAL . return read id F q. q. . . . end .",
    "option-of": RD + "fn id {D} input a T . output option T . do let z option T some a. . . return z. . end .\nfn f output u64 . do let q T0 VAL . return read some_value id F q. . . . . end .",
    "option-none": "fn id {D} input a bool . output option T . do return none . end .\nfn f output u64 . do guard is_none id F true . . else return 0 . . return 5 . end .",
    "result-of": RD + "fn id {D} input a T . output result T u8 . do return ok a. . . end .\nfn f output u64 . do let q T0 VAL . return read ok_value id F q. . . . . end .",
    "result-err": "fn id {D} input a bool . output result u64 T . do return ok 4 . . end .\nfn f output u64 . do return ok_value id F true . . . end .",
    "slice-of": "fn cnt {D} input a slice T . output u64 . do return cast u64 len a. . . . end .\nfn f output u64 . do let q T0 VAL . return cnt F lit slice (T0) q. q. . . . end .",
    "array-field": "struct BOX do {D} v array 2 T . n u8 . end .\nfn f input b B . output u64 . do return widen u64 field b. n . . . end .",
    "size-of": "fn sz {D} input a u64 . output u64 . do return add a. cast u64 size_of W . . . . end .\nfn f output u64 . do return sz F 1 . . end .",
    "align-of": "fn sz {D} input a u64 . output u64 . do return add a. cast u64 align_of W . . . . end .\nfn f output u64 . do return sz F 1 . . end .",
    "view-array": "fn sz {D} input a slice u8 . output u64 . do return cast u64 len view_array W a. . . . . end .\nfn f output u64 . do return sz F \"0123456789abcdef\" . . end .",
    "cast": "fn sz {D} input a u64 . output u64 . do let z T cast W a. . . return 3 . end .\nfn f output u64 . do return sz F 1 . . end .",
    "nested-op": RD + "fn in1 {D} input a T . output T . do return a. . end .\nfn id {D} input a T . output T . do return in1 G a. . . end .\nfn f output u64 . do let q T0 VAL . return read id F q. . . . end .",
    "nested-box": S + RD + "fn in1 {D} input a B1 . output T . do return field a. v . . end .\nfn f output u64 . do let b B lit B do v VAL . n 7 . end . . return read in1 F b. . . . end .",
    "enum-payload": "enum PICK do {D} has x T . nil . end .\n" + RD + "fn f output u64 . do let q T0 VAL . let p P pick.has q. . . match p. do case has x do return read x. . . end . case nil do return 0 . end . end . end .",
    "match-option": RD + "fn id {D} input a option T . input d T . output T . do match a. do case some x do return x. . end . case none do return d. . end . end . end .\nfn f output u64 . do let q T0 VAL . let o option T0 some q. . . return read id F o. q. . . . end .",
    "guard-else": RD + "fn id {D} input a option T . input d T . output T . do let x T a. else return d. . . return x. . end .\nfn f output u64 . do let q T0 VAL . let o option T0 some q. . . return read id F o. q. . . . end .",
}
# 손으로 펼칠 짝이 없는 자리 — 기대 답(수 = f 의 답 · `ok` = 받는다 · 나머지 = 그 까닭으로 거절)을 미리 적는다. 받은 글은 서식기를 거쳐도 같은 글이어야 한다.
BOX = 'struct box do input comptime t type . v t . n u8 . end .\nfn ln input comptime t type . input b (box t) . output u64 . do return cast u64 field b. n . . . end .\n'
FIXED = {
    'pair': (7, 'struct pair do input comptime a type . input comptime b type . x a . y b . end .\nfn f output u64 . do let p (pair slice u8 option u64) lit (pair slice u8 option u64) do x "abc" . y some 4 . . end . . return add cast u64 len field p. x . . . value_or field p. y . 0 . . . end .'),
    'nested': (3, '{BOX}fn f output u64 . do let q slice u8 "abc" . let b (box slice u8) lit (box slice u8) do v q. . n 3 . end . . let c (box (box slice u8)) lit (box (box slice u8)) do v b. . n 9 . end . . return cast u64 len field field c. v . v . . . . end .'),
    'distinct': ('E-TYPE-INSTANCE', '{BOX}fn g input b (box slice u32) . output u64 . do return 1 . end .\nfn f output u64 . do let q slice u8 "abc" . let b (box slice u8) lit (box slice u8) do v q. . n 3 . end . . return g b. . . end .'),
    'distinct-mut': ('E-TYPE-INSTANCE', '{BOX}fn g input b (box mut slice u8) . output u64 . do return 1 . end .\nfn f output u64 . do let q slice u8 "abc" . let b (box slice u8) lit (box slice u8) do v q. . n 3 . end . . return g b. . . end .'),
    'alias': (3, '{BOX}type bx (box slice u8) .\nfn f output u64 . do let q slice u8 "abc" . let b bx lit (box slice u8) do v q. . n 3 . end . . return ln slice u8. . b. . . end .'),
    'aliasarg': ('E-TYPE-ROWNAME', '{BOX}type by slice u8 .\nfn f output u64 . do let q slice u8 "abc" . let b (box by) lit (box by) do v q. . n 3 . end . . return cast u64 len field b. v . . . . end .'),
    'option-of-box': (3, '{BOX}fn mk output option (box slice u8) . do let q slice u8 "abc" . return some lit (box slice u8) do v q. . n 3 . end . . . end .\nfn f output u64 . do let o option (box slice u8) mk. . return cast u64 len field some_value o. . v . . . . end .'),
    'result-of-box': (3, '{BOX}fn mk output result (box slice u8) u8 . do let q slice u8 "abc" . return ok lit (box slice u8) do v q. . n 3 . end . . . end .\nfn f output u64 . do let o result (box slice u8) u8 mk. . return cast u64 len field ok_value o. . v . . . . end .'),
    'slice-of-box': (2, '{BOX}fn g input a slice (box slice u8) . output u64 . do return cast u64 len a. . . . end .\nfn f output u64 . do return 2 . end .'),
    'mut-ref': (5, '{BOX}proc g input b mut_ref (box slice u8) . output u64 . effects none . do set field b. n . 5 . return 1 . end .\nproc f output u64 . effects none . do let q slice u8 "abc" . var b (box slice u8) lit (box slice u8) do v q. . n 3 . end . . let z u64 g mut_ref b. . . return cast u64 field b. n . . . end .'),
    'bound': ('E-BOUND-UNSAT', 'trait sized do size input x self . output u64 . end .\nfn g input comptime t type . input a t . output u64 . requires sized t. . . do return method a. size. . . end .\nfn f output u64 . do let q slice u8 "abc" . return g slice u8. . q. . . end .'),
    'trait-sig': (3, '{BOX}trait has do get input x self . output (box slice u8) . end .\nstruct z do satisfies has . k u8 . end .\nfn z.get input x z . output (box slice u8) . do let q slice u8 "abc" . return lit (box slice u8) do v q. . n 3 . end . . end .\nfn g input comptime t type . input a t . output u64 . requires has t. . . do let b (box slice u8) method a. get. . . return cast u64 len field b. v . . . . end .\nfn f output u64 . do return g z. lit z do k 1 . end . . . end .'),
    'trait-sig-bad': ('E-TRAIT-SIG', '{BOX}trait has do get input x self . output (box slice u8) . end .\nstruct z do satisfies has . k u8 . end .\nfn z.get input x z . output (box slice u16) . do let q slice u16 lit slice u16 1 . . return lit (box slice u16) do v q. . n 1 . end . . end .'),
    'newtype': ('ok', '{BOX}newtype nb (box slice u8) .\nfn f input b nb . output u64 . do return 1 . end .'),
    'enum': (3, '{BOX}enum e do full has b (box slice u8) . nil . end .\nfn f output u64 . do let q slice u8 "abc" . let x e e.full lit (box slice u8) do v q. . n 3 . end . . . match x. do case full b do return cast u64 len field b. v . . . . end . case nil do return 0 . end . end . end .'),
    'fold': ('E-IR-UNDEF', '{BOX}fn g input comptime t type . input a t . output u64 . do if lt size_of t . 9 . do return 1 . end . return 2 . end .\nfn f output u64 . do let q slice u8 "abc" . return g slice u8. . q. . . end .'),
    'noarg': ('E-TYPE-UNBUILT', '{BOX}fn f input b (box fn) . output u64 . do return 1 . end .'),
    'missing': ('E-FORM-UNEXPECTED', '{BOX}fn f input b (box slice) . output u64 . do return 1 . end .'),
    'extra': ('E-FORM-UNEXPECTED', '{BOX}fn f input b (box slice u8 u8) . output u64 . do return 1 . end .'),
    'parened': ('ok', '{BOX}fn f input b (box (slice u8)) . output u64 . do return cast u64 len field b. v . . . . end .\nfn g input b (box slice u8) . output u64 . do return f b. . . end .'),
    'capture': (4, 'struct u9 do x u64 . end .\nstruct pair do input comptime a type . input comptime b type . x a . y b . end .\nfn g input comptime a type . input comptime b type . input p (pair b a) . output u64 . do return cast u64 len field p. y . . . . end .\nfn f output u64 . do return g slice u8. . u8. lit (pair u8 slice u8) do x 1 . y "abcd" . end . . . end .'),
    'actor-state': (6, '{BOX}actor a do\n  state do seen u64 . b (box option u64) . end .\n  proc put input x (box option u64) . output u64 . effects state . do set b. x. . set seen. value_or field x. v . 0 . . return value_or field b. v . 1 . . end .\nend .\nproc f output u64 . effects state . do var c a spawn actor a . . let b (box option u64) lit (box option u64) do v some 6 . . n 1 . end . . return send c. put b. . . end .'),
    'value-place': (5, '{BOX}fn mk output option (box (box u64)) . do let b (box u64) lit (box u64) do v 5 . n 1 . end . . return some lit (box (box u64)) do v b. . n 3 . end . . . end .\nfn f output u64 . do let o option (box (box u64)) mk. . return field field some_value o. . v . v . . end .'),
}


def words(src, sub):
    return re.sub(r"\b(BOX|PICK|EXPR|VAL|T0|B1|T|W|B|P|F|G)\b", lambda m: sub[m.group(1)], src)


def pair(place, ty):
    src, (t, val, expr, arg) = PLACES[place], ty
    gen = {"BOX": "box", "PICK": "pick", "EXPR": expr, "VAL": val, "T0": t, "T": "t", "W": "t", "B1": "(box t)", "B": f"(box {t})", "P": f"(pick {t})", "F": arg, "G": "t."}
    hand = {"BOX": "box", "PICK": "pick", "EXPR": expr, "VAL": val, "T0": t, "T": t, "W": f"({t})", "B1": "box", "B": "box", "P": "pick", "F": "", "G": ""}
    if arg is None and re.search(r"\bF\b", src):
        return None
    return ["module m .\n" + SHARED + words(src.replace("{D}", d), sub) + "\n" for d, sub in (("input comptime t type .", gen), ("", hand))]


def sh(a, **k):
    return subprocess.run(a, capture_output=True, text=True, errors="replace", timeout=120, **k)


def verdict(path):
    r = sh([BIN, "--check", path])
    codes = tuple(sorted(set(re.findall(r"\bE-[A-Z0-9-]+", r.stdout + r.stderr))))
    return codes if codes or "check: ok" in r.stdout else ("refused without a code",), r.stdout + r.stderr


def answers(path, d, tag, native):
    out = [(re.findall(r"^f\(\) = .*$|E-VM-[A-Z]+", sh([BIN, "--run", "f", path]).stdout + sh([BIN, "--run", "f", path]).stderr, re.M) or ["?"])[0]]
    for m in ([], ["--no-fast"]) if native else ():
        c, b = f"{d}/{tag}{len(m)}.c", f"{d}/{tag}{len(m)}.bin"
        open(c, "w").write(sh([BIN, *m, "--emit-c", path]).stdout)
        cc = sh(["cc", "-w", "-O1", "-o", b, c, "-lm"])
        out.append((re.findall(r"^f\(\) = .*$", sh([b, "f"]).stdout, re.M) or ["no answer"])[0] if cc.returncode == 0 else "cc failed: " + cc.stderr[:200])
    return out


def one(job):
    place, ty, d, k = job
    two = pair(place, ty)
    if not two:
        return None
    ps = []
    for i, s in enumerate(two):
        ps.append(f"{d}/{k}_{i}.low")
        open(ps[-1], "w").write(s)
    (vg, tg), (vh, th) = verdict(ps[0]), verdict(ps[1])
    who = f"{place} · {ty[0]}"
    if vg and vh and vg != vh:
        return who, "refused", f"{','.join(vg)} (by hand: {','.join(vh)})"
    if vg != vh:
        return who, "judged differently", f"generic {vg}  by hand {vh}\n{two[0]}{tg[:700]}\n{th[:400]}"
    if vg:
        return who, "refused", ",".join(vg)
    if "input b" in two[1].split("fn f", 1)[1].split("output", 1)[0]:
        return who, "ok", "checked"
    h, g = (answers(ps[i], d, f"{k}{i}", True) for i in (1, 0))
    if g != h or h[0] == "?":
        return who, "answers differ", f"by hand {h}  generic {g}\n{two[0]}"
    return (who, "ok", h[0]) if len(set(h)) == 1 else (who, "odd", f"the two agree, but VM and C do not: {h}")


def fixed(job):
    k, d = job
    want, src = FIXED[k]
    f, g = f"{d}/x_{k}.low", f"{d}/x_{k}_fmt.low"
    open(f, "w").write("module m .\n" + src.replace("{BOX}", BOX) + "\n")
    codes, text = verdict(f)
    if isinstance(want, str) and want != "ok":
        return None if want in codes else f"{k}: expected {want}, got {codes or 'accepted'}"
    if codes:
        return f"{k}: refused {codes} {text[:300]}"
    if want != "ok":
        a = answers(f, d, "x_" + k, True)
        if a != [f"f() = {want}"] * 3:
            return f"{k}: expected {want}, got {a}"
    one, ir = sh([BIN, "--fmt", f]).stdout, lambda p: re.findall(r"def h:\w+", sh([BIN, "--ir", p]).stdout)
    open(g, "w").write(one)
    if not one or sh([BIN, "--fmt", g]).stdout != one or ir(f) != ir(g) or "((" in one.replace("(box (", "") or re.search(r"\(box \((slice|option|mut)", one):
        return f"{k}: --fmt does not keep this text\n{one}"
    return None


def main():
    with tempfile.TemporaryDirectory() as d:
        jobs = [(p, t, d, f"{i}_{j}") for i, p in enumerate(PLACES) for j, t in enumerate(TYPES)]
        with cf.ThreadPoolExecutor(max(2, (os.cpu_count() or 4) // 2)) as ex:
            res = [r for r in ex.map(one, jobs) if r]
            bad_fixed = [r for r in ex.map(fixed, [(k, d) for k in FIXED]) if r]
    bad = [r for r in res if r[1] not in ("ok", "refused", "odd")]
    if "-v" in sys.argv:
        for r in res:
            print(*r, sep="  ")
    for who, what, more in bad:
        print(f"[{who}] {what}: {more}")
    for r in bad_fixed:
        print(f"[place] {r}")
    ok, no = sum(r[1] == "ok" for r in res), sum(r[1] == "refused" for r in res)
    fail = bad or bad_fixed or ok < 150
    print(f"  [{'FAIL' if fail else 'PASS'}] type arguments of several words: {len(res)} pairs of a generic text and the same text spelled out by hand — {ok} taken by both with one answer "
          f"(VM, C, tagged C), {no} refused by both, {len(bad)} differ; {len(FIXED)} more places give the verdict or answer written beforehand and keep their text through --fmt, {len(bad_fixed)} do not")
    return 1 if fail else 0


sys.exit(main())
