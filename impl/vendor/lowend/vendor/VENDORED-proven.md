# Vendored: proven_c_lib

- Upstream: proven_c_lib (https://github.com/rubidus-api/proven_c_lib), MIT License (`proven/LICENSE`).
- Version: `proven_c_lib-v0.129.0`, release commit `67a477b3` (the upstream tree carries no `v0.129.0` tag).
- Vendored: 2026-12-07, first copy.
- Taken with `git archive 67a477b3 include src platform LICENSE THIRD_PARTY_NOTICES.md`, then only the
  files lowend builds and the headers they include. Nothing is modified; file modes are 644.
- Check: `vendor/proven.sha256` lists every file with its SHA-256; `tests/check-vendor.sh` (part of
  `make test`) fails on a changed, missing or added file. No upstream checkout is needed for the check.

| Used for | Files |
|---|---|
| bump allocation inside each arena chunk (`src/g_base.c`) | `include/proven/arena.h`, `src/proven/arena.c` |
| system memory for arena chunks | `include/proven/heap.h`, `src/proven/heap.c`, `platform/proven_sys_mem.{c,h}` |
| headers those include | `types.h`, `error.h`, `memory.h`, `align.h`, `allocator.h`, `panic.h` |
| version check | `include/proven/version.h` |

lowend never calls proven's `*_or_panic` functions: the panic handler is process-wide state, and lowend
returns every error as a value.

## Updating

1. `git archive <commit> include src platform LICENSE THIRD_PARTY_NOTICES.md` into an empty directory.
2. Replace the files listed in `vendor/proven.sha256` (add any newly needed header), keep modes 644.
3. Regenerate the manifest: `(cd vendor/proven && find . -type f | sed 's|^\./||' | sort | xargs sha256sum) > vendor/proven.sha256`.
4. `make test` with gcc and clang, and `make asan`; record the new version here.
