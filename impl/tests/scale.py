#!/usr/bin/env python3
"""답을 미리 아는 프로그램을 **크기만 키우며** 돌린다 — 처리기의 표가 차서 말없이 버리는 것을 찾는다(RFC-0197 F4).

VM 과 C 의 견줌은 이것을 못 본다: 낮추는 쪽이 조건이나 갈래를 버리면 둘이 **같이** 틀린다. 그래서 여기서는 답을 파이썬이 정한다.
큰 것은 거절해도 된다(`E-…`) — 틀린 답 · 죽음 · 끝나지 않음만 실패다. 쓰기: python3 tests/scale.py [크기…] (impl/ 에서)
"""
import os
import re
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

BIN = os.path.abspath(os.environ.get("LOWENTC", "build/lowentc"))
SIZES = (3, 9, 17, 33, 65, 130, 300)


# ── 모양 — 크기 n 을 받아 (원문, [(x, 답), …]) 을 돌려준다 ─────────────────────────────────
def op(body, pre="", post=""):
    """`f x` 하나를 내보내는 모듈. pre 는 앞의 선언, post 는 머리의 나머지 절."""
    return f"module app .\n{pre}export fn f input x u64 . output u64 . {post}do\n{body}end .\n"


def and_left(n):
    e="gt x. 0 ."
    for k in range(1,n): e=f"and {e} gt x. {k} . ."
    return op(f"  if {e} do return 1 . end .\n  return 0 .\n"),[(n-1,0),(n,1),(n//2,int(n//2>n-1))]


def and_right(n):
    e=f"gt x. {n-1} ."
    for k in range(n-2,-1,-1): e=f"and gt x. {k} . {e} ."
    return op(f"  if {e} do return 1 . end .\n  return 0 .\n"),[(n-1,0),(n,1)]


def and_expr(n):
    return op("  if expr "+" and ".join(f"(gt x. {k} .)" for k in range(n))+" . do return 1 . end .\n  return 0 .\n"),[(n-1,0),(n,1)]


def or_expr(n):
    return op("  if expr "+" or ".join(f"(eq x. {k} .)" for k in range(n))+" . do return 1 . end .\n  return 0 .\n"),[(n-1,1),(n,0),(0,1)]


def or_left(n):
    e="eq x. 0 ."
    for k in range(1,n): e=f"or {e} eq x. {k} . ."
    return op(f"  if {e} do return 1 . end .\n  return 0 .\n"),[(n-1,1),(n,0),(0,1)]


def mixed(n):
    return op("  if expr "+" or ".join(f"((gt x. {2*k} .) and (lt x. {2*k+2} .))" for k in range(n))+" . do return 1 . end .\n  return 0 .\n"),[(2*n-1,1),(2*n,0),(1,1),(2,0)]


def while_and(n):
    e="gt x. 0 ."
    for k in range(1,n): e=f"and {e} gt x. {k} . ."
    return op(f"  var i u64 0 .\n  while and lt i. 3 . {e} . do set i. add i. 1 . . end .\n  return i. .\n"),[(n-1,0),(n,3)]


def guard_and(n):
    e="gt x. 0 ."
    for k in range(1,n): e=f"and {e} gt x. {k} . ."
    return op(f"  guard {e} else return 0 . .\n  return 1 .\n"),[(n-1,0),(n,1)]


def elseif(n):
    return op("  if eq x. 0 . do return 100 . end\n"+"".join(f"  else if eq x. {k} . do return {k+100} . end\n" for k in range(1,n))+"  else do return 7 . end .\n"),[(0,100),(n-1,n+99),(n,7)]


def nested_if(n):
    return op("".join(f"  if gt x. {k} . do\n" for k in range(n))+"  return 1 .\n"+"  end .\n"*n+"  return 0 .\n"),[(n-1,0),(n,1)]


def match_int(n):
    return op("  var r u64 0 .\n  match x. do\n"+"".join(f"    case {k*7} do set r. add r. {k+1} . . end .\n" for k in range(n))+"    case _ do set r. add r. 1000000 . . end .\n  end .\n  return r. .\n"),[((n-1)*7,n),(0,1),(3,1000000)]


def match_dense(n):
    return op("  var r u64 0 .\n  match x. do\n"+"".join(f"    case {k} do set r. add r. {k+1} . . end .\n" for k in range(n))+"    case _ do set r. add r. 1000000 . . end .\n  end .\n  return r. .\n"),[(n-1,n),(0,1),(n,1000000)]


def match_or(n):
    return op("  match x. do\n    case "+" or ".join(str(k) for k in range(n))+" do return 1 . end .\n    case _ do return 0 . end .\n  end .\n  return 9 .\n"),[(n-1,1),(0,1),(n,0)]


def enum(n):
    return op("  let e en mk x. . .\n  match e. do\n"+"".join(f"    case v{k} do return {k+5} . end .\n" for k in range(n))+"  end .\n",
   "enum en do\n"+"".join(f"  v{k} .\n" for k in range(n))+"end .\nfn mk input x u64 . output en . do\n"+"".join(f"  if eq x. {k} . do return v{k}. . end .\n" for k in range(n))+"  return v0. .\nend .\n"),[(n-1,n+4),(0,5),(n//2,n//2+5)]


def brk(n):
    return op("  var h u64 0 .\n  var i u64 0 .\n  while lt i. 3 . do\n    set i. add i. 1 . .\n"+"".join(f"    if eq x. {k} . do break . end .\n" for k in range(n))+"    set h. add h. 1 . .\n  end .\n  return h. .\n"),[(n-1,0),(n,3)]


def cont(n):
    return brk(n)[0].replace("break","continue"),[(n-1,0),(n,3)]


def brk_for(n):
    return op("  var h u64 0 .\n  repeat i u64 3 do\n"+"".join(f"    if eq x. {k} . do break . end .\n" for k in range(n))+"    set h. add h. 1 . .\n  end .\n  return h. .\n"),[(n-1,0),(n,3)]


def rets(n):
    return op("".join(f"  if eq x. {k} . do return {k+9} . end .\n" for k in range(n))+"  return 1 .\n"),[(n-1,n+8),(n,1)]


def requires(n):
    return op("  return x. .\n",post="\n"+"".join(f"  requires ne x. {k} . .\n" for k in range(n))),[(n,n)]


def array(n):
    return op("  let a lit array %d u64 "%n+" ".join(str(k*3) for k in range(n))+" . .\n  return idx a. cast usize x. . . .\n"),[(n-1,(n-1)*3),(0,0)]


def fields(n):
    return op("  let s st lit st do "+" ".join(f"a{k} add x. {k} . ." for k in range(n))+" end . .\n  return field s. a%d . .\n"%(n-1),"struct st do\n"+"".join(f"  a{k} u64 .\n" for k in range(n))+"end .\n"),[(5,n+4)]


def params(n):
    return op("  return g "+" ".join(f"add x. {k} ." for k in range(n))+" . .\n","fn g\n"+"".join(f"  input p{k} u64 .\n" for k in range(n))+"  output u64 .\ndo\n  return p%d. .\nend .\n"%(n-1)),[(5,n+4)]


def sums(n):
    return op("  return expr "+" + ".join(["x."]+[str(k) for k in range(n)])+" . .\n"),[(5,5+n*(n-1)//2)]


def calls(n):
    return op("  return g%d x. . .\n"%(n-1),"fn g0 input x u64 . output u64 . do return add x. 1 . . end .\n"+"".join(f"fn g{k} input x u64 . output u64 . do return add g{k-1} x. . 1 . . end .\n" for k in range(1,n))),[(5,5+n)]


def nest_add(n):
    e="x."
    for k in range(n): e=f"add {e} {k} ."
    return op(f"  return {e} .\n"),[(5,5+n*(n-1)//2)]


def strs(n):
    return op("  var t u64 0 .\n"+"".join(f"  if eq x. {k} . do set t. cast u64 idx \"{'a'*(k%5)}{chr(65+k%26)}\" {k%5} . . . end .\n" for k in range(n))+"  return t. .\n"),[(n-1,65+(n-1)%26)]


def locals_(n):
    return op("".join(f"  let v{k} u64 add x. {k} . .\n" for k in range(n))+"  return expr "+" + ".join(f"v{k}." for k in range(n))+" . .\n"),[(5,5*n+n*(n-1)//2)]


def sets(n):
    return op("  var s u64 x. .\n"+"".join(f"  set s. add s. {k} . .\n" for k in range(n))+"  return s. .\n"),[(5,5+n*(n-1)//2)]


def loops(n):
    return op("  var s u64 0 .\n"+"".join(f"  {'  '*k}repeat i{k} u64 {1 if k else 2} do\n" for k in range(n))+"  set s. add s. x. . .\n"+"  end .\n"*n+"  return s. .\n"),[(5,10)]


def errs(n):
    return op("  let r result u64 er g x. . .\n  match r. do\n    case ok v do return 1 . end .\n"+"".join(f"    case error e{k} do return {k+10} . end .\n" for k in range(n))+"  end .\n","enum er do\n"+"".join(f"  e{k} .\n" for k in range(n))+"end .\nfn g input x u64 . output result u64 er .\n"+"".join(f"  errors e{k} .\n" for k in range(n))+"do\n"+"".join(f"  if eq x. {k} . do return error e{k}. . end .\n" for k in range(n))+"  return ok 1 . .\nend .\n"),[(n-1,n+9),(0,10),(n,1)]


def options(n):
    return op("  var s u64 x. .\n" + "".join(f"  set s. add s. config o{k} . . .\n" for k in range(n)) + "  return s. .\n",
              pre="".join(f"build option o{k} choice {k} {k+500} default {k} .\n" for k in range(n))), [(1, 1 + n * (n - 1) // 2)]


SHAPES = (options, and_left, and_right, and_expr, or_expr, or_left, mixed, while_and, guard_and, elseif, nested_if, match_int, match_dense, match_or, enum, brk, cont, brk_for, rets, requires, array, fields, params, sums, calls, nest_add, strs, locals_, sets, loops, errs)
# 도는 중에 정직하게 멈춘 것 — 부름의 깊이는 실행의 한도다
LIMIT = ("call depth limit exceeded",)


def sh(*argv):
    p = subprocess.run(["timeout", "60", *argv], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return p.returncode, p.stdout.decode("utf-8", "replace")


def measure(d, shape, n):
    """(잰 답의 수, 잘못) 을 돌려준다."""
    src, cases = shape(n)
    base = os.path.join(d, f"{shape.__name__}_{n}")
    low = base + ".low"
    with open(low, "w", encoding="utf-8") as f:
        f.write(src)
    rc, out = sh(BIN, "--check", low)
    if rc or "CANNOT be lowered" in out:
        ok = re.search(r"\bE-[A-Z]", out) and rc in (0, 1)
        return 0, "" if ok else f"--check ended with {rc}: {out[-100:]}"
    who = {"vm": [BIN, "--run", "f", low]}
    for name, flags in (("c", []), ("c --no-fast", ["--no-fast"])):
        exe = base + (".slow" if flags else ".fast")
        with open(exe + ".c", "wb") as f:
            if subprocess.run([BIN, low, "--emit-c", *flags], stdout=f, stderr=subprocess.DEVNULL).returncode:
                return 0, f"{name}: --emit-c fails on a program `--check` takes"
        rc, out = sh("cc", "-w", "-O1", "-o", exe, exe + ".c", "-lm")
        if rc:
            return 0, f"{name}: cc: {out[:150]}"
        who[name] = [exe, "f"]
    for x, want in cases:
        for name, argv in who.items():
            rc, out = sh(*argv, str(x))
            m = re.search(r"\) = (\d+)", out)
            if not (m and int(m[1]) == want) and not any(s in out for s in LIMIT):
                return 0, f"{name}: f({x}) gives {m[1] if m else out[-80:]!r}, not {want}"
    return len(cases) * len(who), ""

# ── 거절해야 하는 모양 — 잘못은 늘 **맨 끝**에 있다. n 이 커져도 같은 말이 나와야 한다(RFC-0197 P3-4) ──────
#    검사기가 «여기까지만» 보고 있으면 n 이 그 수를 넘는 순간 초록이 된다.
H = "struct h do\n  fd u64 .\nend .\n"


def many(n):
    return H + "struct many do\n" + "".join(f"  f{i} owned h .\n" for i in range(n)) + "end .\n"


def take(body, extra=""):
    return f"proc f input p owned many . {extra}output u64 . effects none . do\n{body}  return 0 .\nend .\n"


def no_moved_twice(n):
    return many(n) + take(f"  let x h field p. f{n-1} . .\n  let y h field p. f{n-1} . .\n"), "E-OWN-MOVED", None


def no_partial(n):
    return many(n) + take(f"  let x h field p. f{n-1} . .\n  let z many p. .\n"), "E-OWN-PARTIAL", None


def no_join(n):
    return many(n) + take(f"  if gt c. 0 . do\n    let x h field p. f{n-1} . .\n  end .\n  let y h field p. f{n-1} . .\n", "input c u64 . "), "E-OWN-JOIN", None


def no_ref_after_move(n):
    return H + "proc f input p owned h . output u64 . effects none . do\n" + "".join(f"  let r{i} ref h ref p . .\n" for i in range(n)) + \
        f"  let z h p. .\n  return field r{n-1}. fd . .\nend .\n", "E-EXCL-MOVED", None


SHUT = "enum er do e0 . end .\nproc shut input c owned h . output result u64 er . errors e0 . effects none . do\n  drop c. .\n  return ok 1. .\nend .\n"


def no_dropped(n):
    return H + "struct plain do\n  a u64 .\nend .\n" + SHUT + "struct many do\n" + "".join(f"  f{i} owned plain .\n" for i in range(n)) + \
        "  last owned h .\nend .\n" + take(""), "E-OWN-INCOMPLETE", None


def no_dropped_deep(n):
    return H + SHUT + "struct d0 do\n  x owned h .\nend .\n" + "".join(f"struct d{i} do\n  x owned d{i-1} .\nend .\n" for i in range(1, n)) + \
        f"struct many do\n  x owned d{n-1} .\nend .\n" + take(""), "E-OWN-INCOMPLETE", None


def no_node_hole(n):
    return "struct node do\n  v u64 .\n" + "".join(f"  k{i} option owned node .\n" for i in range(n)) + \
        f"end .\nproc f input p mut_ref node . output u64 . effects none . do\n  let x option owned node field p. k{n-1} . .\n  return 0 .\nend .\n", "E-OWN-NODE-REF", None


def no_laundered(n):
    return "fn pass input a mut_ref u32 . output mut_ref u32 . do\n  return a. .\nend .\nfn f output u32 . do\n  var x u32 1 .\n  let r0 mut_ref u32 mut_ref x . .\n" + \
        "".join(f"  var r{i} mut_ref u32 pass r{i-1}. . .\n" for i in range(1, n)) + f"  set x. 9 .\n  set r{n-1}. 5 .\n  return x. .\nend .\n", "E-EXCL", None


def no_requires(n):
    return "fn f input x u64 . output u64 . " + " ".join(f"requires ne x. {i+1} . ." for i in range(n)) + " do\n  return x. .\nend .\n", "E-VM-CONTRACT", str(n)


def perr(n):
    return "enum perr do " + " ".join(f"e{i} ." for i in range(n)) + " end .\nfn f input x u64 . output result u64 perr . " + \
        " ".join(f"errors e{i} eq x. {i+1} . ." for i in range(n)) + " do\n" + \
        "".join(f"  guard ne x. {i+101} . else return error e{i} . . .\n" for i in range(n)) + "  return ok x. . .\nend .\n"


def no_errors_ok(n):
    return perr(n), "E-VM-CONTRACT", str(n)


def no_errors_err(n):
    return perr(n), "E-VM-CONTRACT", str(n + 100)


def no_region_escape(n):
    one = "  region r{0} arena do\n    let g{0} option mut slice u8 alloc_bytes r{0}. capacity 16 . .\n{1}  end .\n"
    return 'proc f output u64 . effects alloc . do\n  var h mut slice u8 subslice "ab" 0 0 . .\n' + "".join(one.format(i, "") for i in range(n)) + \
        one.format(n, f"    if is_some g{n}. . do\n      set h. some_value g{n}. . .\n    end .\n") + "  return 0 .\nend .\n", "E-REGION-ESCAPE", None


REFUSED = [v for k, v in list(globals().items()) if k.startswith("no_")]
REFUSED_SIZES = (2, 5, 9, 17, 31)


def refused(d, shape, n):
    src, want, arg = shape(n)
    low = os.path.join(d, f"{shape.__name__}_{n}.low")
    with open(low, "w", encoding="utf-8") as f:
        f.write("module app .\n" + src)
    rc, out = sh(BIN, "--check", low)
    if arg is not None:
        if rc:
            return f"--check refuses it: {out[-150:]}"
        rc, out = sh(BIN, "--run", "f", low, arg)
    # 지역이 64 개를 넘으면 그렇게 말하며 거절한다 — 검사가 덜 본 것이 아니다
    return "" if rc and re.search(rf"\b({want}|E-IR-LOCALS)\b", out) else f"{want} is not said (exit {rc})"


def main(argv):
    sizes = [int(a) for a in argv] or SIZES
    with tempfile.TemporaryDirectory(prefix="lowscale.") as d, ThreadPoolExecutor(min(16, os.cpu_count() or 4)) as ex:
        jobs = [(s, n) for s in SHAPES for n in sizes]
        res = list(ex.map(lambda j: measure(d, *j), jobs))
        rjobs = [(s, n) for s in REFUSED for n in (sizes if argv else REFUSED_SIZES)]
        rres = list(ex.map(lambda j: refused(d, *j), rjobs))
    bad = [f"{s.__name__} of {n}: {why}" for (s, n), (_, why) in zip(jobs, res) if why]
    bad += [f"{s.__name__} of {n}: {why}" for (s, n), why in zip(rjobs, rres) if why]
    done = sum(k for k, _ in res)
    if done < 200 and not argv:
        bad.append(f"only {done} answers were measured")
    print(f"  [FAIL] scale: " + "; ".join(bad[:6]) if bad else
          f"  [PASS] scale: {len(SHAPES)} shapes of program (conditions, branches, loops, `match`, fields, inputs, errors …) grown to {max(sizes)} parts "
          f"give the answer worked out beforehand in the VM and in C, or are refused — no part is dropped ({done} answers); "
          f"{len(REFUSED)} faults put at the far end of something that grows to {REFUSED_SIZES[-1]} parts are still named ({len(rjobs)} programs)")
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
