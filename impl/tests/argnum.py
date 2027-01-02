#!/usr/bin/env python3
"""명령줄에서 점 없이 적은 정수가 실수 매개변수에 가면 그 글이 실수로 읽힌다 — VM 과 네이티브가 같고, 손으로 읽은 답과 같다 (W-20270102-2014).

전에는 64 비트 정수로 읽은 뒤 실수로 바꿔 `9223372036854775808` 이 음수가 · 2^64 이상이 `-1` 이 되었고, 네이티브는 `f32` 매개변수에 준 정수를 32 비트로
반올림하지 않아 VM 과 답이 갈렸다. 답은 비트로 본다(`%g` 로 찍힌 글은 다른 수를 같게 보이게 한다).
"""
import os, struct, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(HERE, "..", "build", "lowentc")
SRC = """fn d input x f64 . output u64 . do return bit_cast u64 x. . . end .
fn s input x f32 . output u32 . do return bit_cast u32 x. . . end .
fn b input v slice u8 . input x f64 . output u64 . do return bit_cast u64 x. . . end .
fn i input x u64 . output u64 . do return x. . end .
"""
NUMS = ["0", "-0", "5", "-5", "9007199254740993", "16777217", "9223372036854775807", "9223372036854775808", "-9223372036854775808", "-9223372036854775809",
        "18446744073709551615", "18446744073709551616", "100000000000000000000", "-100000000000000000000", "9" * 60, "1e20", "1.5", "9223372036854775808.0"]
bad, n = [], 0


def f64(t):
    v = float(t)
    if "." not in t and "e" not in t and v == 0:
        v = 0.0   # 정수로 적은 `-0` 은 0 이다
    return struct.unpack("<Q", struct.pack("<d", v))[0]


def f32(t):
    try:
        b = struct.pack("<f", float(t))
    except OverflowError:
        b = struct.pack("<f", float("inf") if float(t) > 0 else float("-inf"))
    return struct.unpack("<I", b)[0] if float(t) or "." in t else 0


with tempfile.TemporaryDirectory(prefix="argnum-") as tmp:
    p = f"{tmp}/a.low"
    open(p, "w").write(SRC)
    with open(f"{tmp}/a.c", "w") as o:
        subprocess.run([BIN, "--emit-c", p], stdout=o, check=True)
    subprocess.run(["cc", "-w", "-O1", "-o", f"{tmp}/a", f"{tmp}/a.c", "-lm"], check=True)

    def both(op, *a):
        out = []
        for cmd in ([BIN, "--run", op, p, *a], [f"{tmp}/a", op, *a]):
            r = subprocess.run(cmd, capture_output=True, text=True)
            line = (r.stdout.split("\n") or [""])[0]
            out.append(line.rsplit(" = ", 1)[1] if r.returncode == 0 and " = " in line else "refused")
        return out

    for t in NUMS:
        for op, want, a in (("d", f64(t), [t]), ("s", f32(t), [t]), ("b", f64(t), ["[1]", t])):
            n += 1
            got = both(op, *a)
            if got != [str(want)] * 2:
                bad.append(f"{op} {t[:30]}: 기대 {want} · VM {got[0]} · C {got[1]}")
    for op, a in (("d", ["9" * 400]), ("b", ["[1]", "9" * 400]), ("i", ["18446744073709551616"]), ("i", ["1.5"])):
        n += 1
        got = both(op, *a)
        if got != ["refused"] * 2:
            bad.append(f"{op} {a[-1][:24]}: 거절해야 한다 · VM {got[0]} · C {got[1]}")
if bad:
    print(f"  [FAIL] argnum: {len(bad)} of {n}")
    for b in bad[:12]:
        print("     " + b)
    sys.exit(1)
print(f"  [PASS] argnum: a whole number given to a float parameter on the command line is read as that float — {n} cases, VM = C = the expected bits")
