# Vendored: lowend

A language-neutral compiler back end in C23 (G-IR text in, x86-64 assembly and executables out), by the same author as Lowent.
Copied, not modified: change it upstream and copy again.

- Upstream: v0.3.0, commit `1d7abbc` (copied 2026-12-31; before it v0.2.0, `616a9aa`). Public repository: `github.com/rubidus-api/lowend`.
- `lowentc` writes place lines (`!0:42` alone on a line), which 0.2.0 does not read: the tool and `lowentc` go together.
- `5f8c35c` to `f3f824f` must not be taken: their pass `sets` drops a comparison, and `lowpack` built with them refuses good archives. `021184e` mends it. `impl/tests/gir_sets.low` holds the shape; before taking a newer version, it and `scripts/check-lowend-apps.py` must pass.
- Copied paths: `include/`, `src/`, `vendor/` (its own subset of proven_c_lib, MIT), `tests/rt/` (start code and runtime for test executables), `Makefile`.
- License: MIT, under this repository's `LICENSE`.
- Build: `make -C impl lowend` puts the tool `lowend` in `impl/build/lowend/`. The default `make` does not build it, and `lowentc` does not link it.
- Used by: `lowentc build --backend lowend` runs the tool; `lowentc --emit-gir` output is checked end to end with `scripts/gir-pierce.py`. x86-64 Linux only here (upstream also targets aarch64 Linux and x86-64 Windows).
