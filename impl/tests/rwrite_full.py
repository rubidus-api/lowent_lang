"""prog/rwrite_full.low 의 받는 쪽: MARK 를 본 뒤에야 읽는다. 세 백엔드가 모두 409,600 바이트와 끝값 0 이면 ok."""
import os, subprocess, sys, threading

bad = []
for backend in ("", "poll", "epoll", "aio"):
    env = {k: v for k, v in os.environ.items() if k != "LOWENT_REACTOR"}
    if backend:
        env["LOWENT_REACTOR"] = backend
    p = subprocess.Popen(sys.argv[1:], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    timer = threading.Timer(20, p.kill)
    timer.start()
    mark = p.stderr.readline()
    got = len(p.stdout.read())
    rc = p.wait()
    timer.cancel()
    if (mark.strip(), got, rc) != (b"MARK", 409600, 0):
        bad.append(f"{backend or 'default'}: mark={mark!r} bytes={got} rc={rc}")
print("; ".join(bad) or "ok")
