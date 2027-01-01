# lowend build. Every output goes under $(BUILD_DIR); nothing is written into the source tree.
#
#   make              the library, $(BUILD_DIR)/liblowend.a, and the tool, $(BUILD_DIR)/lowend
#   make test         test-core + test-native + test-mini + a build of a lone copy (no sibling project)
#                     + mutants: broken copies the checks must catch
#   make test-core    unit tests and the dependency, global-state and vendored-copy checks
#   make asan         test-core under AddressSanitizer and UndefinedBehaviorSanitizer
#   make CC=clang BUILD_DIR=build/clang test   the same with another compiler
#   make docs         regenerate docs/architecture.{html,pdf} if sources changed (DOCS_FORCE=1 to force)
#   make docs-check   fail if docs/architecture.{html,pdf} are stale
#   make docs-watch   watch sources and regenerate docs automatically
#   make install-hooks  install docs/hooks/pre-commit into .git/hooks/pre-commit
#   make golden       rewrite tests/golden/examples.gir from the printer (review the diff)
#   make install      the header, the library and the tool under $(DESTDIR)$(PREFIX) (/usr/local); make uninstall
#   make clean

CC             ?= cc
BUILD_DIR      ?= build
TEST_BUILD_DIR ?= $(BUILD_DIR)/tests
SAN            ?=

STD      := -std=c23
WARN     := -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Werror
OPT      ?= -O2 -g
# The library sees its own headers and the vendored proven, nothing else.
LIB_INC  := -Iinclude -Isrc -Ivendor/proven/include
LIB_CFLAGS    := $(STD) $(WARN) $(OPT) $(SAN) $(LIB_INC)
VENDOR_CFLAGS := $(STD) -Wall $(OPT) $(SAN) -Ivendor/proven/include

LIB_SRC    := src/g_base.c src/g_ops.c src/g_ir.c src/g_build.c src/g_text.c src/g_print.c src/g_parse.c src/g_verify.c src/g_run.c src/g_pass.c src/g_pass_same.c src/g_pass_aegraph.c src/g_pass_merge.c src/g_pass_mem.c src/g_pass_checks.c src/g_pass_order.c src/g_pass_sets.c src/g_pass_apart.c src/g_pass_skip.c src/g_pass_short.c src/g_pass_ask.c src/g_pass_div.c src/g_pass_fill.c src/g_pass_lanes.c src/g_pass_late.c src/g_pass_count.c src/g_pass_strength.c src/g_pass_walk.c src/g_pass_literal.c src/g_pass_readable.c src/g_pass_words.c src/g_pass_inline.c \
              src/m_ir.c src/m_print.c src/m_verify.c src/t_text.c src/t_x64.c src/t_a64.c src/l_common.c src/l_x64.c src/l_x64_two.c src/l_a64.c src/m_live.c src/m_check.c src/m_moves.c src/m_alloc.c src/m_scan.c src/l_x64_frame.c src/l_a64_frame.c src/l_late.c src/l_layout.c src/l_context.c src/l_asm.c src/o_host.c src/o_tool.c src/o_import.c src/g_entry.c src/api.c
VENDOR_SRC := vendor/proven/src/proven/arena.c \
              vendor/proven/src/proven/heap.c \
              vendor/proven/platform/proven_sys_mem.c

LIB_OBJ    := $(LIB_SRC:%.c=$(BUILD_DIR)/obj/%.o)
VENDOR_OBJ := $(VENDOR_SRC:%.c=$(BUILD_DIR)/obj/%.o)
# What clients link: one object in which only the names of lowend.h are global.
PUBLIC_LIB := $(BUILD_DIR)/liblowend.a
# What the tool and the unit tests link: the same objects with every name.
LIB        := $(BUILD_DIR)/obj/liblowend-internal.a
LD         ?= ld
OBJCOPY    ?= objcopy
AR         ?= ar

TOOL       := $(BUILD_DIR)/lowend$(EXE)
# The CPU comparison runs x86-64 code, so it is built and run on x86-64 hosts only.
ifeq ($(shell uname -m),x86_64)
CPU_RUN    := $(TEST_BUILD_DIR)/x64_cpu_run
endif

.PHONY: install uninstall test-none test-none-x86-64 test-none-aarch64 test-none-x86-64-windows test-none-args test-rt test-api test-core-units test-core-proofs test-core-tools test-native-cli-O1 test-native-cli-O0 test-native-gen-O0 test-native-gen-O1 test-native-lanes test-native-lanes-O0 test-native-lanes-O1 test-lanes test-lanes-O0 test-lanes-O1 test-sweep test-isel all test test-core test-core-own test-native test-mini test-x64 test-a64 test-a64-text test-a64-own test-a64-threads test-a64-c test-a64-mini test-a64-gen-O0 test-a64-gen-O1 build-a64 build-core build-native build-mini build-x64 asan standalone mutants mutants-apply docs docs-check docs-watch install-hooks clean print-lib-cflags golden golden-mir golden-s test-a64-unwind test-win test-win-crt test-win-args test-win-host test-win-own test-win-unwind test-win-threads test-win-c test-win-mini test-win-gen-O0 test-win-gen-O1
all: $(PUBLIC_LIB) $(TOOL)

$(BUILD_DIR)/obj/src/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/vendor/%.o: vendor/%.c
	@mkdir -p $(dir $@)
	$(CC) $(VENDOR_CFLAGS) -MMD -MP -c $< -o $@

$(LIB): $(LIB_OBJ) $(VENDOR_OBJ)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $^

# Without the parts only the tool uses: running the assembler and the linker, and the entry.
$(PUBLIC_LIB): $(filter-out %/o_host.o %/o_tool.o %/o_import.o %/g_entry.o,$(LIB_OBJ)) $(VENDOR_OBJ)
	@mkdir -p $(dir $@)
	$(LD) -r -o $(BUILD_DIR)/obj/lowend.o $^
	$(OBJCOPY) --wildcard --keep-global-symbol='lowend_*' $(BUILD_DIR)/obj/lowend.o
	rm -f $@
	$(AR) rcs $@ $(BUILD_DIR)/obj/lowend.o

# The runtime `lowend build` puts into programs that bring none: its text, inside the tool.
RT_FILES := src/rt/start_x86-64.s src/rt/start-none_x86-64.s src/rt/floor_x86-64.s src/rt/memcpy_x86-64.s src/rt/memmove_x86-64.s src/rt/memset_x86-64.s src/rt/start_aarch64.s src/rt/start-none_aarch64.s src/rt/floor_aarch64.s src/rt/memcpy_aarch64.s src/rt/memmove_aarch64.s src/rt/memset_aarch64.s src/rt/start_x86-64-windows.s src/rt/start-msvcrt_x86-64-windows.s src/rt/stdio_x86-64-windows.s src/rt/atexit_x86-64-windows.s src/rt/write_x86-64-windows.s src/rt/main_x86-64-windows.s src/rt/start-none_x86-64-windows.s src/rt/floor_x86-64-windows.s src/rt/memcpy_x86-64-windows.s src/rt/memmove_x86-64-windows.s src/rt/memset_x86-64-windows.s src/rt/args.gir src/rt/trap.gir src/rt/main.gir
$(BUILD_DIR)/obj/rt_text.inc: $(RT_FILES) Makefile
	@mkdir -p $(dir $@)
	for f in $(RT_FILES); do \
	    n=$$(basename $$f | sed 's/\..*//; s/-/_/g'); echo "static const unsigned char rt_$$n[] = {"; \
	    od -An -v -tu1 $$f | sed 's/  */,/g; s/^,//; s/$$/,/' || exit 1; echo "};"; \
	done >$@.new && mv $@.new $@

$(TOOL): src/lowend_main.c $(BUILD_DIR)/obj/rt_text.inc $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) -I$(BUILD_DIR)/obj $< $(LIB) -o $@

$(TEST_BUILD_DIR)/base_test: tests/base_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

$(TEST_BUILD_DIR)/ops_test: tests/ops_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

$(TEST_BUILD_DIR)/text_test: tests/text_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

$(TEST_BUILD_DIR)/ir_test: tests/ir_test.c tests/ir_examples.c tests/ir_examples.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/ir_test.c tests/ir_examples.c $(LIB) -o $@

$(TEST_BUILD_DIR)/print_test: tests/print_test.c tests/ir_examples.c tests/ir_examples.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/print_test.c tests/ir_examples.c $(LIB) -o $@

$(TEST_BUILD_DIR)/parse_test: tests/parse_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

$(TEST_BUILD_DIR)/verify_test: tests/verify_test.c tests/ir_examples.c tests/ir_examples.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/verify_test.c tests/ir_examples.c $(LIB) -o $@

$(TEST_BUILD_DIR)/run_test: tests/run_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

$(TEST_BUILD_DIR)/pass_test: tests/pass_test.c tests/g_gen.c tests/g_gen.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/pass_test.c tests/g_gen.c $(LIB) -o $@

$(TEST_BUILD_DIR)/gen_test: tests/gen_test.c tests/g_gen.c tests/g_gen.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/gen_test.c tests/g_gen.c $(LIB) -o $@

$(TEST_BUILD_DIR)/a64_test: tests/a64_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

$(TEST_BUILD_DIR)/x64_test: tests/x64_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

# The simulator against the CPU: a generator writes one stub per case, and the same source,
# built with the stubs, runs each case on the CPU and in the simulator. x86-64 hosts only.
$(TEST_BUILD_DIR)/x64_cpu_gen: tests/x64_cpu_test.c tests/m_sim.c tests/m_sim.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/x64_cpu_test.c tests/m_sim.c $(LIB) -o $@

# The test runtime: its own fixed flags (no sanitizer, no stack protector: it links against
# libc.so.6 alone; no -g: gdb's frames stay as tests/golden/traps.bt has them).
$(TEST_BUILD_DIR)/rt/rt_min.o: tests/rt/rt_min.c
	@mkdir -p $(dir $@)
	$(CC) -std=c23 -O2 -fPIE -fno-stack-protector -c tests/rt/rt_min.c -o $@

# Single source of truth for the binaries each test target runs (build-* builds without running).
X64_TEST_BINS    := $(TEST_BUILD_DIR)/x64_test $(TEST_BUILD_DIR)/sim_test $(TEST_BUILD_DIR)/lower_test $(TEST_BUILD_DIR)/alloc_test $(TEST_BUILD_DIR)/asm_test $(TEST_BUILD_DIR)/x64_cpu_gen
A64_TEST_BINS    := $(TEST_BUILD_DIR)/a64_test $(TOOL) $(TEST_BUILD_DIR)/mini $(TEST_BUILD_DIR)/native_test
CORE_TEST_BINS   := $(TEST_BUILD_DIR)/base_test $(TEST_BUILD_DIR)/ops_test $(TEST_BUILD_DIR)/text_test $(TEST_BUILD_DIR)/ir_test $(TEST_BUILD_DIR)/print_test $(TEST_BUILD_DIR)/parse_test $(TEST_BUILD_DIR)/verify_test $(TEST_BUILD_DIR)/run_test $(TEST_BUILD_DIR)/pass_test $(TEST_BUILD_DIR)/gen_test $(TEST_BUILD_DIR)/mir_test $(TEST_BUILD_DIR)/tool_test $(X64_TEST_BINS) $(A64_TEST_BINS) $(TOOL) $(LIB_OBJ)
NATIVE_TEST_BINS := $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o $(TEST_BUILD_DIR)/native_test
MINI_TEST_BINS   := $(TOOL) $(TEST_BUILD_DIR)/mini $(TEST_BUILD_DIR)/rt/rt_min.o

build-x64: $(X64_TEST_BINS)
build-a64: $(A64_TEST_BINS)
build-core: $(CORE_TEST_BINS) $(PUBLIC_LIB)
build-native: $(NATIVE_TEST_BINS)
build-mini: $(MINI_TEST_BINS)

# Executables lowend build makes, under the four assembler and linker pairs, against lowend run:
# written modules and calls to C (native_cli.sh), then generated modules of integers
# (native_test; LOWEND_NATIVE_COUNT=N for a larger run; modules with floats and atomics, and
# modules of everything with i128, only in test-sweep, to keep this within its time).
test-native: test-native-context test-native-cli-O1 test-native-cli-O0 test-native-gen-O0 test-native-gen-O1 test-native-lanes
test-native-context: $(TOOL)
	CC="$(CC)" sh tests/context_test.sh $(TOOL) $(TEST_BUILD_DIR) x86-64
test-native-cli-O1: $(NATIVE_TEST_BINS)
	sh tests/native_cli.sh $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s tests/rt/rt_c.s $(TEST_BUILD_DIR)/native
test-native-cli-O0: $(NATIVE_TEST_BINS)
	LEVEL=-O0 sh tests/native_cli.sh $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s tests/rt/rt_c.s $(TEST_BUILD_DIR)/native-O0
test-native-gen-O0: $(NATIVE_TEST_BINS)
	$(TEST_BUILD_DIR)/native_test $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s $(TEST_BUILD_DIR)/native-gen --gen 15
test-native-gen-O1: $(NATIVE_TEST_BINS)
	$(TEST_BUILD_DIR)/native_test $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s $(TEST_BUILD_DIR)/native-O1 --gen 15 --O1

# Generated modules with 128-bit lanes, as executables under the four pairs against lowend run.
test-native-lanes: test-native-lanes-O0 test-native-lanes-O1
test-native-lanes-O0: $(NATIVE_TEST_BINS)
	$(TEST_BUILD_DIR)/native_test $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s $(TEST_BUILD_DIR)/native-lanes --gen 0 --lanes 24
test-native-lanes-O1: $(NATIVE_TEST_BINS)
	$(TEST_BUILD_DIR)/native_test $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s $(TEST_BUILD_DIR)/native-lanes-O1 --gen 0 --lanes 24 --O1

# The test front end: 40 small programs (tests/mini/*.mini) with answers written down, under
# lowend run and as executables under the four pairs; the front end's refusals.
test-mini: $(MINI_TEST_BINS)
	sh tests/mini/mini_test.sh $(TOOL) $(TEST_BUILD_DIR)/mini $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s $(TEST_BUILD_DIR)/mini-run

$(TEST_BUILD_DIR)/mini: tests/mini/mini.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

$(TEST_BUILD_DIR)/native_test: tests/native_test.c tests/g_gen.c tests/g_gen.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/native_test.c tests/g_gen.c $(LIB) -o $@

$(TEST_BUILD_DIR)/tool_test: tests/tool_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/tool_test.c $(LIB) -o $@

$(TEST_BUILD_DIR)/asm_test: tests/asm_test.c tests/g_gen.c tests/g_gen.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/asm_test.c tests/g_gen.c $(LIB) -o $@

$(TEST_BUILD_DIR)/lower_test: tests/lower_test.c tests/m_sim.c tests/m_sim.h tests/g_gen.c tests/g_gen.h tests/live_check.c tests/live_check.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/lower_test.c tests/m_sim.c tests/g_gen.c tests/live_check.c $(LIB) -o $@

$(TEST_BUILD_DIR)/alloc_test: tests/alloc_test.c tests/live_check.c tests/live_check.h tests/m_sim.c tests/m_sim.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/alloc_test.c tests/live_check.c tests/m_sim.c $(LIB) -o $@

$(TEST_BUILD_DIR)/sim_test: tests/sim_test.c tests/m_sim.c tests/m_sim.h $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) tests/sim_test.c tests/m_sim.c $(LIB) -o $@

$(TEST_BUILD_DIR)/x64_cpu.s: $(TEST_BUILD_DIR)/x64_cpu_gen
	$(TEST_BUILD_DIR)/x64_cpu_gen --emit $@

$(TEST_BUILD_DIR)/x64_cpu_run: tests/x64_cpu_test.c tests/m_sim.c tests/m_sim.h $(TEST_BUILD_DIR)/x64_cpu.s $(LIB)
	$(CC) $(LIB_CFLAGS) -DLW_CPU_RUN tests/x64_cpu_test.c tests/m_sim.c $(TEST_BUILD_DIR)/x64_cpu.s $(LIB) -o $@

$(TEST_BUILD_DIR)/mir_test: tests/mir_test.c $(LIB)
	@mkdir -p $(dir $@)
	$(CC) $(LIB_CFLAGS) $< $(LIB) -o $@

# Rewrites the golden text of the twelve examples; review the diff before committing.
golden: $(TEST_BUILD_DIR)/print_test
	$(TEST_BUILD_DIR)/print_test --update tests/golden/examples.gir

# Rewrites the golden text of the hand-built M-IR functions; review the diff before committing.
golden-mir: $(TEST_BUILD_DIR)/mir_test
	$(TEST_BUILD_DIR)/mir_test --update tests/golden/mir.txt

golden-s: $(TEST_BUILD_DIR)/asm_test
	@mkdir -p $(TEST_BUILD_DIR)/asm
	$(TEST_BUILD_DIR)/asm_test --update $(TEST_BUILD_DIR)/asm tests/golden/asm.gir tests/golden/traps.gir

# The aarch64 target alone: its table's text; then executables under the cross binutils, llvm-mc
# and lld, run by qemu-aarch64 with the cross libc: the test front end's programs and generated
# modules of everything, against lowend run. Without those tools it says it skipped.
A64_NATIVE := sh tests/cross_native.sh aarch64 $(TOOL) $(TEST_BUILD_DIR)
test-a64: test-a64-context test-a64-text test-a64-own test-a64-unwind test-a64-threads test-a64-c test-a64-mini test-a64-gen-O0 test-a64-gen-O1
test-a64-context: $(TOOL)
	sh tests/context_test.sh $(TOOL) $(TEST_BUILD_DIR) aarch64
test-a64-own: $(A64_TEST_BINS)
	$(A64_NATIVE) own
test-a64-unwind: $(A64_TEST_BINS)
	$(A64_NATIVE) unwind
test-a64-threads: $(A64_TEST_BINS)
	$(A64_NATIVE) threads
test-a64-c: $(A64_TEST_BINS)
	$(A64_NATIVE) c
test-a64-mini: $(A64_TEST_BINS)
	$(A64_NATIVE) mini
test-a64-gen-O0: $(A64_TEST_BINS)
	$(A64_NATIVE) gen --gen 3 --float 4 --all 4 --lanes 5
test-a64-gen-O1: $(A64_TEST_BINS)
	$(A64_NATIVE) gen --gen 3 --float 4 --all 4 --lanes 5 --O1
# Programs without libc (lowend build --libc none): our memcpy, memmove and memset, the mini programs and generated modules
# again; for aarch64 under qemu and for Windows under wine, or skipped; and the arguments of Windows, here.
NONE_GEN := --gen 3 --float 4 --all 4 --lanes 5 --no-libc
test-none: test-none-x86-64 test-none-aarch64 test-none-x86-64-windows test-none-args
test-none-x86-64 test-none-aarch64 test-none-x86-64-windows: test-none-%: test-none-mem-% test-none-mini-% test-none-gen-O0-% test-none-gen-O1-%
test-none-mem-%: tests/rt/rt_mem.c src/rt/memcpy_%.s src/rt/memmove_%.s src/rt/memset_%.s
	@mkdir -p $(TEST_BUILD_DIR)/none-mem
	@cc="$(CC)"; run=; if [ $* = aarch64 ]; then cc="aarch64-linux-gnu-gcc -static" run=qemu-aarch64; \
	    command -v aarch64-linux-gnu-gcc >/dev/null && command -v qemu-aarch64 >/dev/null || { echo "rt_mem: skipped (no aarch64 compiler or qemu)"; exit 0; }; fi; \
	    $$cc -std=gnu2x -O2 -Wall -Wextra -fno-builtin $^ -o $(TEST_BUILD_DIR)/none-mem/$* && $$run $(TEST_BUILD_DIR)/none-mem/$*
test-none-mem-x86-64-windows: tests/rt/rt_mem.c src/rt/memcpy_x86-64-windows.s src/rt/memmove_x86-64-windows.s src/rt/memset_x86-64-windows.s
	@mkdir -p $(TEST_BUILD_DIR)/none-mem
	@d=$(TEST_BUILD_DIR)/none-mem; [ "$$(uname -m)" = x86_64 ] || { echo "rt_mem: skipped (not an x86-64 host)"; exit 0; }; \
	    for f in memcpy memmove memset; do $(CC) -c src/rt/$${f}_x86-64-windows.s -o $$d/win_$$f.o && $(OBJCOPY) --redefine-sym $$f=win_$$f $$d/win_$$f.o || exit 1; done; \
	    $(CC) -std=gnu2x -O2 -Wall -Wextra -fno-builtin -DWINDOWS -z noexecstack $< $$d/win_memcpy.o $$d/win_memmove.o $$d/win_memset.o -o $$d/windows && $$d/windows
test-none-args: tests/rt/rt_args.c src/rt/args.gir $(TOOL)
	@mkdir -p $(TEST_BUILD_DIR)/none-mem
	@d=$(TEST_BUILD_DIR)/none-mem; for o in O0 O1; do \
	    $(TOOL) asm --target $$(uname -m | sed 's/x86_64/x86-64/') -$$o src/rt/args.gir -o $$d/args.s && \
	    $(CC) -std=gnu2x -O2 -Wall -Wextra $< $$d/args.s -o $$d/args && $$d/args || exit 1; done
test-none-mini-%: $(MINI_TEST_BINS)
	TARGET=$* LIBC=none sh tests/mini/mini_test.sh $(TOOL) $(TEST_BUILD_DIR)/mini none none $(TEST_BUILD_DIR)/none-mini-$*
test-none-gen-O0-%: $(NATIVE_TEST_BINS)
	$(TEST_BUILD_DIR)/native_test $(TOOL) none none $(TEST_BUILD_DIR)/none-gen-O0-$* $(NONE_GEN) --target $*
test-none-gen-O1-%: $(NATIVE_TEST_BINS)
	$(TEST_BUILD_DIR)/native_test $(TOOL) none none $(TEST_BUILD_DIR)/none-gen-O1-$* $(NONE_GEN) --target $* --O1
# The same for x86-64 Windows, run by wine: without it, or the mingw binutils and compiler, skipped.
WIN_NATIVE := sh tests/cross_native.sh x86-64-windows $(TOOL) $(TEST_BUILD_DIR)
test-win: test-win-context test-win-own test-win-crt test-win-args test-win-host test-win-unwind test-win-threads test-win-c test-win-mini test-win-gen-O0 test-win-gen-O1
test-win-context: $(TOOL)
	sh tests/context_test.sh $(TOOL) $(TEST_BUILD_DIR) x86-64-windows
test-win-own: $(A64_TEST_BINS)
	$(WIN_NATIVE) own
# TMPDIR is set for one of them: wine dies of it, and tests/wine.sh keeps it away.
test-win-host: $(A64_TEST_BINS)
	TMPDIR="$(CURDIR)/$(BUILD_DIR)" $(WIN_NATIVE) host
test-win-crt: $(A64_TEST_BINS)
	$(WIN_NATIVE) crt
test-win-args: $(A64_TEST_BINS)
	$(WIN_NATIVE) args
test-win-unwind: $(A64_TEST_BINS)
	$(WIN_NATIVE) unwind
test-win-threads: $(A64_TEST_BINS)
	$(WIN_NATIVE) threads
test-win-c: $(A64_TEST_BINS)
	$(WIN_NATIVE) c
test-win-mini: $(A64_TEST_BINS)
	$(WIN_NATIVE) mini
test-win-gen-O0: $(A64_TEST_BINS)
	$(WIN_NATIVE) gen --gen 3 --float 4 --all 4 --lanes 5
test-win-gen-O1: $(A64_TEST_BINS)
	$(WIN_NATIVE) gen --gen 3 --float 4 --all 4 --lanes 5 --O1
test-a64-text: $(A64_TEST_BINS)
	sh tests/a64_asm.sh $(TEST_BUILD_DIR)/a64_test $(TEST_BUILD_DIR)/a64
	python3 tests/a64_order.py $(TOOL) $(TEST_BUILD_DIR)/a64_order.gir
	python3 tests/a64_isel.py $(TOOL) $(TEST_BUILD_DIR)/a64_isel.gir

# The x86-64 target alone: its table's text, the simulator, the simulator against the CPU.
# Mutants of the target or the simulator run only this.
test-x64: $(X64_TEST_BINS) $(CPU_RUN)
	sh tests/x64_asm.sh $(TEST_BUILD_DIR)/x64_test $(TEST_BUILD_DIR)/x64
	sh tests/asm_test.sh $(TEST_BUILD_DIR)/asm_test $(TEST_BUILD_DIR)/asm tests/golden/asm.gir tests/golden/traps.gir --gen 10
	$(TEST_BUILD_DIR)/sim_test
	$(TEST_BUILD_DIR)/lower_test --gen 40 --gen-mixed 40 --gen-wide 20 --gen-float 40 tests/golden/examples.gir tests/golden/traps.gir tests/golden/unread.gir
	$(TEST_BUILD_DIR)/alloc_test
	@if [ -n "$(CPU_RUN)" ]; then echo $(CPU_RUN); $(CPU_RUN); else echo 'x64_cpu: skipped (not an x86-64 host)'; fi

# The same checks on code lowered with instruction selection (-O1): each function against
# g_run before and after both allocators, and the text under both assemblers.
test-isel: $(TEST_BUILD_DIR)/lower_test $(TEST_BUILD_DIR)/asm_test $(TOOL)
	ASM_TEST_FLAGS=--isel sh tests/asm_test.sh $(TEST_BUILD_DIR)/asm_test $(TEST_BUILD_DIR)/asm-isel --gen 10
	$(TEST_BUILD_DIR)/lower_test --isel --gen 40 --gen-mixed 40 --gen-wide 20 --gen-float 40 tests/golden/examples.gir tests/golden/traps.gir tests/golden/isel.gir tests/golden/layout.gir tests/golden/late.gir
	@mkdir -p $(TEST_BUILD_DIR)/cfi
	@for t in x86-64 aarch64; do for f in asm examples isel lanes late layout traps walk; do \
		$(TOOL) asm --no-pass inline --target $$t tests/golden/$$f.gir -o $(TEST_BUILD_DIR)/cfi/$$f.$$t.s || exit 1; done; done
	python3 tests/cfi_test.py $(TEST_BUILD_DIR)/cfi/*.s

# Every operation on lanes, at -O0 and -O1: every pair of bytes, every pair of edge values of the
# wider elements, in some lane, against g_run before and after both allocators.
test-lanes: test-lanes-O0 test-lanes-O1
test-lanes-O0: $(TEST_BUILD_DIR)/lower_test
	$(TEST_BUILD_DIR)/lower_test --only --gen-lanes 100 tests/golden/lanes.gir
test-lanes-O1: $(TEST_BUILD_DIR)/lower_test
	$(TEST_BUILD_DIR)/lower_test --isel --only --gen-lanes 100 tests/golden/lanes.gir

# Every function of 2,000 generated modules of integers (and 300 with up to ten parameters), lowered, compared, its liveness checked, allocated and compared again; 300 whole modules written as assembly and taken by both assemblers; 200 generated modules built as executables under the four pairs against lowend run (a few minutes).
test-sweep: $(TEST_BUILD_DIR)/lower_test $(TEST_BUILD_DIR)/asm_test $(TEST_BUILD_DIR)/native_test $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o
	$(TEST_BUILD_DIR)/lower_test --gen 2000 --gen-mixed 2000 --gen-wide 300 --gen-float 2000 --gen-lanes 2000
	$(TEST_BUILD_DIR)/lower_test --isel --gen 2000 --gen-mixed 2000 --gen-wide 300 --gen-float 2000 --gen-lanes 2000
	ASM_TEST_FLAGS=--isel sh tests/asm_test.sh $(TEST_BUILD_DIR)/asm_test $(TEST_BUILD_DIR)/asm-sweep-isel --gen 300
	sh tests/asm_test.sh $(TEST_BUILD_DIR)/asm_test $(TEST_BUILD_DIR)/asm-sweep --gen 300
	$(TEST_BUILD_DIR)/native_test $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s $(TEST_BUILD_DIR)/native-sweep --gen 200 --float 200 --all 200 --lanes 200
	$(TEST_BUILD_DIR)/native_test $(TOOL) $(TEST_BUILD_DIR)/rt/rt_min.o tests/rt/rt_start.s $(TEST_BUILD_DIR)/native-sweep-O1 --gen 200 --float 200 --all 200 --lanes 200 --O1

test-core: test-core-own test-none test-x64 test-a64 test-win test-isel test-lanes

# All of it but the two above, and far quicker: tests/mutants.sh runs these first.
test-core-own: test-core-units test-core-proofs test-core-tools
test-core-units: $(CORE_TEST_BINS)
	$(TEST_BUILD_DIR)/base_test
	$(TEST_BUILD_DIR)/ops_test
	$(TEST_BUILD_DIR)/text_test
	$(TEST_BUILD_DIR)/ir_test
	$(TEST_BUILD_DIR)/print_test tests/golden/examples.gir
	$(TEST_BUILD_DIR)/parse_test tests/golden/examples.gir
	$(TEST_BUILD_DIR)/verify_test tests/golden/examples.gir
	$(TEST_BUILD_DIR)/run_test tests/golden/examples.gir
	$(TEST_BUILD_DIR)/pass_test tests/golden/examples.gir
	$(TEST_BUILD_DIR)/tool_test $(TEST_BUILD_DIR)/tool tests/golden/asm.s
	$(CC) $(LIB_CFLAGS) -U__unix__ -U__APPLE__ -fsyntax-only src/o_host.c # the branch for hosts neither POSIX nor Windows compiles
test-core-proofs: $(CORE_TEST_BINS)
	python3 tests/op_oracle.py $(TEST_BUILD_DIR)/run_test
	python3 tests/gir_tv.py selftest
	sh tests/opt_tv.sh $(TOOL)
# The library as a client meets it: one header, one archive.
test-api: $(PUBLIC_LIB) $(TOOL)
	sh tests/api_test.sh "$(CC)" $(BUILD_DIR) "$(SAN)"
	python3 tests/manual_test.py $(TOOL)
test-rt: test-rt-x86-64 test-rt-aarch64 test-rt-x86-64-windows
test-rt-%: $(CORE_TEST_BINS)
	python3 tests/rt_test.py $(TOOL) $(TEST_BUILD_DIR)/rt-own-$* $*
test-core-tools: test-api test-rt $(CORE_TEST_BINS)
	$(TEST_BUILD_DIR)/gen_test
	sh tests/cli_test.sh $(TOOL)
	python3 tests/debug_test.py $(TOOL) $(TEST_BUILD_DIR)/debug
	$(TEST_BUILD_DIR)/mir_test tests/golden/mir.txt
	sh tests/check-deps.sh "$(CC)" $(TEST_BUILD_DIR)/deps $(LIB_INC)
	sh tests/check-globals.sh $(LIB_OBJ)
	python3 tests/check-order.py $(LIB_SRC)
	@if command -v clang >/dev/null 2>&1; then clang $(STD) $(WARN) $(LIB_INC) -I$(BUILD_DIR)/obj -fsyntax-only $(LIB_SRC) src/lowend_main.c && echo "clang: ok (reads all of src/)"; \
	else echo "clang: NOT RUN (not found)"; fi
	sh tests/check-vendor.sh

PREFIX  ?= /usr/local
INSTALL ?= install
install: $(PUBLIC_LIB) $(TOOL)
	$(INSTALL) -d "$(DESTDIR)$(PREFIX)/include" "$(DESTDIR)$(PREFIX)/lib" "$(DESTDIR)$(PREFIX)/bin"
	$(INSTALL) -m 644 include/lowend.h "$(DESTDIR)$(PREFIX)/include/lowend.h"
	$(INSTALL) -m 644 $(PUBLIC_LIB) "$(DESTDIR)$(PREFIX)/lib/liblowend.a"
	$(INSTALL) -m 755 $(TOOL) "$(DESTDIR)$(PREFIX)/bin/lowend"
uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/include/lowend.h" "$(DESTDIR)$(PREFIX)/lib/liblowend.a" "$(DESTDIR)$(PREFIX)/bin/lowend"

standalone:
	sh tests/standalone.sh "$(CC)"

# in four runs side by side, unless MUTANTS=I/N asks for one part
# Every mutant put in, none built: a line of the source that a mutant names may have moved without it.
mutants-apply:
	APPLY=1 sh tests/mutants.sh "$(CC)"

mutants:
	@if [ -n "$(MUTANTS)" ]; then exec sh tests/mutants.sh "$(CC)"; fi; pids=; fail=0; \
	for i in 1 2 3 4; do MUTANTS=$$i/4 nice sh tests/mutants.sh "$(CC)" & pids="$$pids $$!"; done; \
	for p in $$pids; do wait $$p || fail=1; done; exit $$fail

docs:
	python3 docs/gen_architecture.py --if-changed

docs-check:
	python3 docs/gen_architecture.py --check

docs-watch:
	python3 docs/gen_architecture.py --watch

install-hooks:
	@test -f docs/hooks/pre-commit || { echo "install-hooks: only where the made pages are kept"; exit 1; }
	chmod +x docs/hooks/pre-commit && cp docs/hooks/pre-commit .git/hooks/pre-commit && chmod +x .git/hooks/pre-commit

test: mutants-apply test-core test-native test-mini standalone mutants

asan:
	$(MAKE) BUILD_DIR=$(BUILD_DIR)/asan SAN="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" test-core test-native test-mini

print-lib-cflags:
	@echo $(LIB_CFLAGS)

clean:
	rm -rf $(BUILD_DIR)

-include $(LIB_OBJ:.o=.d) $(VENDOR_OBJ:.o=.d)
