# Vendored: lowend

A language-neutral compiler back end in C23 (G-IR text in, x86-64 assembly and executables out), by the same author as Lowent.
Copied, not modified: change it upstream and copy again.

- Upstream commit: `1ace9b4` (copied 2026-12-29; before it `d9868e5`). Upstream has no public repository yet.
- Not the newest on purpose: from `5f8c35c` on, the pass `sets` drops a comparison and `lowpack` built with it refuses good archives. `impl/tests/gir_sets.low` shows it in two functions. Take a newer commit when that fixture and `scripts/check-lowend-apps.py` pass with it.
- Copied paths: `include/`, `src/`, `vendor/` (its own subset of proven_c_lib, MIT), `tests/rt/` (start code and runtime for test executables), `Makefile`.
- License: MIT, under this repository's `LICENSE`.
- Build: `make -C impl lowend` puts the tool `lowend` in `impl/build/lowend/`. The default `make` does not build it, and `lowentc` does not link it.
- Used by: `lowentc build --backend lowend` runs the tool; `lowentc --emit-gir` output is checked end to end with `scripts/gir-pierce.py`. x86-64 Linux only here (upstream also targets aarch64 Linux and x86-64 Windows).
