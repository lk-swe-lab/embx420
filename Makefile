# Build the CLI with diagnostics and debug symbols.
CC = cc
CFLAGS ?= -std=c17 -Wall -Wextra -Wpedantic -Wformat=2 -Wshadow -Wconversion -Wstrict-prototypes -g3 -O0
CUNIT_CPPFLAGS ?= -Ibuild/cunit/include
CUNIT_LDLIBS ?= -Lbuild/cunit/lib -lcunit
ARGTABLE3_CPPFLAGS ?= -Ibuild/module-deps/argtable3/include
ARGTABLE3_LDLIBS ?= -Lbuild/module-deps/argtable3/lib -largtable3 -lm
HELP_EXPORT_SRC = src/cmd_metadata.c
HELP_EXPORT_TARGETS = build/hello build/test_hello_module build/ls \
                      build/test_ls_module build/stat build/test_stat_module \
                      build/cat build/test_cat_module
CAT_UNDER_TEST ?= /usr/bin/cat
CAT_TEST_ARGS ?=
CLANG_TIDY ?= clang-tidy
CLANG_FORMAT ?= clang-format
C_SOURCES = $(wildcard src/*.c tests/*.c)
C_FILES = $(C_SOURCES) $(wildcard src/*.h tests/*.h)
# Exclude blanket Annex K replacement advice; keep other analyzer checks.
CLANG_TIDY_CHECKS = -*,clang-analyzer-*,-clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling

.PHONY: all test test-cat test-cat-impl test-head test-head-impl test-tail test-tail-impl lint format-check format clean
all: build/aishell

.PHONY: week3 test-week3
week3: build/week3/mysh

WEEK3_SOURCES = src/week3_main.c src/cmd_cd.c src/cmd_pwd.c src/cmd_lines.c src/cmd_echo.c
WEEK3_HEADERS = src/cmd_spec.h src/cmd_cd.h src/cmd_pwd.h src/cmd_lines.h src/cmd_echo.h src/execution_abi.h
WEEK3_CC = $(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -pthread

build/week3/mysh: $(WEEK3_SOURCES) $(WEEK3_HEADERS) Makefile
	mkdir -p $(@D)
	$(WEEK3_CC) -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/week3/probe/mysh: $(WEEK3_SOURCES) $(WEEK3_HEADERS) tests/week3_argv_probe.c Makefile
	mkdir -p $(@D)
	$(WEEK3_CC) -DAISHELL_WEEK3_TEST_PROBE -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-week3: week3 build/week3/probe/mysh
	python3 -B tests/test_week3.py -v

test: test-week3

$(HELP_EXPORT_TARGETS): $(HELP_EXPORT_SRC) src/cmd_metadata.h

.PHONY: legacy-all
legacy-all: build/main build/cat build/head build/tail build/pwd build/stat build/ls build/mkdir build/touch build/clear build/cp build/rg build/edit-replace-line build/edit-insert-line build/edit-delete-line build/edit-replace build/mv build/rmdir

build/touch: src/touch_main.c src/cmd_touch.c src/cmd_touch.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/touch_main.c src/cmd_touch.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/mkdir: src/mkdir_main.c src/cmd_mkdir.c src/cmd_mkdir.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/mkdir_main.c src/cmd_mkdir.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/head: src/head_main.c src/cmd_head.c src/cmd_head.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/head_main.c src/cmd_head.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/tail: src/tail_main.c src/cmd_tail.c src/cmd_tail.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/tail_main.c src/cmd_tail.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/pwd: src/pwd_main.c src/cmd_pwd.c src/cmd_pwd.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/pwd_main.c src/cmd_pwd.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/ls: src/ls_main.c src/cmd_ls.c src/cmd_ls.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)

.PHONY: test-touch test-touch-impl
test-touch:
	python3 tests/test_touch.py /usr/bin/touch --reference

build/test_touch_module: tests/test_touch_module.c src/cmd_touch.c src/cmd_touch.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_touch_module.c src/cmd_touch.c src/cmd_lines.c -Wl,--wrap=arg_lit0,--wrap=arg_filen,--wrap=arg_end,--wrap=arg_parse,--wrap=malloc,--wrap=calloc,--wrap=free,--wrap=utimensat,--wrap=open,--wrap=futimens,--wrap=close,--wrap=write,--wrap=strerror $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-touch-impl: build/touch build/test_touch_module
	python3 tests/test_touch.py ./build/touch
	./build/test_touch_module

.PHONY: test-mkdir test-mkdir-impl
test-mkdir:
	python3 tests/test_mkdir.py /usr/bin/mkdir --reference

build/test_mkdir_module: tests/test_mkdir_module.c src/cmd_mkdir.c src/cmd_mkdir.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_mkdir_module.c src/cmd_mkdir.c src/cmd_lines.c -Wl,--wrap=arg_lit0,--wrap=arg_filen,--wrap=arg_end,--wrap=arg_parse,--wrap=malloc,--wrap=calloc,--wrap=strdup,--wrap=free,--wrap=mkdir,--wrap=stat,--wrap=chmod,--wrap=write $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-mkdir-impl: build/mkdir build/test_mkdir_module
	python3 tests/test_mkdir.py ./build/mkdir
	./build/test_mkdir_module

.PHONY: test-ls test-ls-impl
test-ls:
	python3 tests/test_ls.py /usr/bin/ls --reference

build/test_ls_module: tests/test_ls_module.c src/cmd_ls.c src/cmd_ls.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -Wl,--wrap=arg_lit0,--wrap=realloc,--wrap=strdup,--wrap=opendir,--wrap=readdir,--wrap=fstatat,--wrap=closedir,--wrap=write $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-ls-impl: build/ls build/test_ls_module
	python3 tests/test_ls.py ./build/ls
	./build/test_ls_module

build/stat: src/stat_main.c src/cmd_stat.c src/cmd_stat.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)


PKG_SOURCES = src/cmd_pkg.c src/pkg_store.c src/pkg_fs.c src/pkg_json.c src/pkg_schema.c
PKG_HEADERS = src/cmd_pkg.h src/pkg_store.h src/pkg_fs.h src/pkg_json.h src/pkg_schema.h


HOST_LIST_SOURCES = src/host_pkg_list.c src/pkg_inventory.c src/pkg_list.c
HOST_LIST_HEADERS = src/host_pkg_list.h src/pkg_inventory.h
WORKER_SOURCES = src/host_pipeline.c src/host_execute.c
MCP_SOURCES = src/host_mcp_transport.c src/host_mcp.c src/host_upload.c
MCP_HEADERS = src/host_mcp_transport.h src/host_mcp.h src/host_upload.h
MCP_LDLIBS ?= -lcrypto
HOST_SOURCES = src/shell.c src/shell_input.c src/module_runtime.c src/host_catalog.c src/module_usage.c src/pkg_store.c src/pkg_fs.c src/pkg_json.c src/pkg_schema.c
HOST_HEADERS = src/host_pipeline.h src/execution_abi.h src/host_execute.h src/shell.h src/registry.h src/module_abi.h src/pkg_list.h src/module_runtime.h src/cmd_spec.h src/host_catalog.h src/module_usage.h src/pkg_record.h src/pkg_store.h src/pkg_fs.h src/pkg_json.h src/pkg_schema.h src/cmd_ls.h
HOST_FLAGS = -ffunction-sections -fdata-sections -Wl,--gc-sections
HOST_HEADERS += src/mcp_text_abi.h
CATALOG_VERSION ?= 0.4.26
CATALOG_OUTPUT ?= build/catalog-$(CATALOG_VERSION)
CATALOG_FILE = $(abspath $(CATALOG_OUTPUT))/catalog.json

# The source directory changes when a wildcard member is added or removed.
build/modules/.stamp: src $(wildcard src/*.c src/*.h) scripts/build_modules.py scripts/build_package.py Makefile | build
	CC='$(CC)' CPPFLAGS='$(CPPFLAGS)' CFLAGS='$(CFLAGS)' LDFLAGS='$(LDFLAGS)' ARGTABLE3_CPPFLAGS='$(ARGTABLE3_CPPFLAGS)' ARGTABLE3_LDLIBS='$(ARGTABLE3_LDLIBS)' python3 scripts/build_modules.py

HOST_SELECTION_SOURCES = src/host_pkg_selection.c src/pkg_selection_core.c \
                         src/pkg_native.c $(HELP_EXPORT_SRC)
HOST_SELECTION_HEADERS = src/host_pkg_selection.h src/pkg_selection_core.h \
                         src/pkg_native.h src/cmd_metadata.h
BNFC ?= bnfc
BISON ?= bison
FLEX ?= flex
HOST_BNFC = build/bnfc
HOST_BNFC_STEMS = Absyn Lexer Parser
HOST_BNFC_OBJECTS = $(addprefix $(HOST_BNFC)/,$(addsuffix .o,$(HOST_BNFC_STEMS)))
HOST_BNFC_ASAN = $(HOST_BNFC_OBJECTS:.o=-asan.o)
HOST_BNFC_OUTPUTS = $(addprefix $(HOST_BNFC)/,Absyn.c Absyn.h Parser.h Grammar.y Grammar.l)
HOST_BNFC_CFLAGS = $(CPPFLAGS) $(CFLAGS) -D_POSIX_C_SOURCE=200809L \
                   -ffunction-sections -fdata-sections \
                   -Wno-unused-parameter -Wno-sign-conversion

$(HOST_BNFC_OUTPUTS) &: grammar/Grammar.cf scripts/prepare_host_parser.py Makefile
	$(BNFC) --c -o $(HOST_BNFC) $<
	python3 scripts/prepare_host_parser.py $(HOST_BNFC)

$(HOST_BNFC)/Parser.c $(HOST_BNFC)/Bison.h &: $(HOST_BNFC)/Grammar.y
	cd $(HOST_BNFC) && $(BISON) -pgrammar_ -o Parser.c Grammar.y

$(HOST_BNFC)/Lexer.c: $(HOST_BNFC)/Grammar.l
	$(FLEX) -Pgrammar_ -o$@ $<

$(HOST_BNFC)/%.o: $(HOST_BNFC)/%.c $(HOST_BNFC)/Absyn.h $(HOST_BNFC)/Bison.h
	$(CC) $(HOST_BNFC_CFLAGS) -c $< -o $@

$(HOST_BNFC)/%-asan.o: $(HOST_BNFC)/%.c $(HOST_BNFC)/Absyn.h $(HOST_BNFC)/Bison.h
	$(CC) $(HOST_BNFC_CFLAGS) $(AISHELL_SANITIZERS) -c $< -o $@

AISHELL_SOURCES = src/main.c $(HOST_SOURCES) $(HOST_LIST_SOURCES) \
                  $(WORKER_SOURCES) $(MCP_SOURCES) $(HOST_SELECTION_SOURCES) \
                  src/host_nl.c
AISHELL_HEADERS = $(HOST_HEADERS) $(HOST_LIST_HEADERS) $(MCP_HEADERS) \
                  $(HOST_SELECTION_HEADERS) src/host_nl.h $(HOST_BNFC)/Parser.h
AISHELL_CC = $(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) -pthread \
             -DAISHELL_MAIN_BNFC -I$(HOST_BNFC)
AISHELL_SANITIZERS = -fsanitize=address,undefined \
                     -fno-omit-frame-pointer -no-pie

build/aishell: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_OBJECTS) Makefile | build
	$(AISHELL_CC) -fvisibility=hidden $(LDFLAGS) \
	    -o $@ $(AISHELL_SOURCES) $(HOST_BNFC_OBJECTS) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/aishell-fault: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_OBJECTS) \
                    tests/worker_faults.c Makefile | build
	$(AISHELL_CC) -fvisibility=hidden $(LDFLAGS) -o $@ \
	    $(AISHELL_SOURCES) $(HOST_BNFC_OBJECTS) tests/worker_faults.c $(WORKER_FAULT_WRAPS) \
	    -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/aishell-asan: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_ASAN) Makefile | build
	$(AISHELL_CC) $(AISHELL_SANITIZERS) -o $@ $(AISHELL_SOURCES) $(HOST_BNFC_ASAN) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/aishell-fault-asan: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_ASAN) \
                         tests/worker_faults.c Makefile | build
	$(AISHELL_CC) $(AISHELL_SANITIZERS) -o $@ $(AISHELL_SOURCES) $(HOST_BNFC_ASAN) \
	    tests/worker_faults.c $(WORKER_FAULT_WRAPS) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

WORKER_FAULT_WRAPS = -Wl,--wrap=pipe2,--wrap=pthread_create \
                    -Wl,--wrap=pthread_join,--wrap=posix_spawn,--wrap=waitpid \
                    -Wl,--wrap=realloc,--wrap=listen,--wrap=fstatat \
                    -Wl,--wrap=write,--wrap=renameat2,--wrap=close \
                    -Wl,--wrap=openat,--wrap=fstat,--wrap=host_mcp_wait \
                    -Wl,--wrap=fprintf

.PHONY: sanitize-workers
sanitize-workers: build/aishell-asan build/aishell-fault-asan
	ASAN_OPTIONS=detect_leaks=1 AISHELL_TEST_PROGRAM='$(abspath build/aishell-asan)' AISHELL_FAULT_PROGRAM='$(abspath build/aishell-fault-asan)' AISHELL_TEST_MODULE_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' python3 tests/test_worker_host.py -v

.PHONY: test-workers test-host-bnfc sanitize-host-bnfc
test: test-host-bnfc

test-host-bnfc: build/aishell
	python3 -B tests/test_parser_baseline.py -v
	python3 -B -m unittest discover -s tests -p test_host_bnfc.py -v

sanitize-host-bnfc: build/aishell-asan
	ASAN_OPTIONS=detect_leaks=1 AISHELL_TEST_PROGRAM=build/aishell-asan \
	    python3 -B tests/test_parser_baseline.py -v
	ASAN_OPTIONS=detect_leaks=1 AISHELL_TEST_PROGRAM=build/aishell-asan \
	    python3 -B -m unittest discover -s tests -p test_host_bnfc.py -v

test-workers: build/aishell build/aishell-fault
	python3 tests/test_worker_host.py -v

build/main: src/main_legacy.c $(HOST_SOURCES) $(HOST_HEADERS) build/modules/.stamp Makefile | build
	@if test -L $@; then $(RM) $@; fi
	$(CC) $(CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) -fvisibility=hidden $(LDFLAGS) -o $@ src/main_legacy.c $(HOST_SOURCES) -ldl $(LDLIBS)

build/test_shell_module: tests/test_shell_module.c $(HOST_SOURCES) $(HOST_HEADERS) build/modules/.stamp Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_shell_module.c $(HOST_SOURCES) -Wl,--wrap=malloc,--wrap=realloc,--wrap=read -ldl $(LDLIBS)

.PHONY: test-shell
test-shell: build/main build/test_shell_module build/cat build/head build/tail build/pwd build/stat build/ls build/mkdir build/touch build/clear build/cp build/rg build/edit-replace-line build/edit-insert-line build/edit-delete-line build/edit-replace build/mv build/rmdir
	python3 tests/test_shell.py --program ./build/main --standalone-dir ./build
	./build/test_shell_module

test: test-shell test-clear test-cd test-cp-impl test-rg-impl test-edit-replace-line-impl test-edit-insert-line-impl test-edit-delete-line-impl

build/cat: src/cat_main.c src/cmd_cat.c src/cmd_cat.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_help: tests/test_help.c tests/test_output.h Makefile | build
	$(CC) $(CPPFLAGS) $(CUNIT_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(CUNIT_LDLIBS) $(LDLIBS)

build/test_recursive: tests/test_recursive.c tests/test_output.h Makefile | build
	$(CC) $(CPPFLAGS) $(CUNIT_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(CUNIT_LDLIBS) $(LDLIBS)

build/test_cat: tests/test_cat.c tests/test_output.h Makefile | build
	$(CC) $(CPPFLAGS) $(CUNIT_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(CUNIT_LDLIBS) $(LDLIBS)

build/test_cat_module: tests/test_cat_module.c tests/test_output.h src/cmd_cat.c src/cmd_cat.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(CUNIT_CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) -Wl,--wrap=read,--wrap=write $(CUNIT_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

# Reference-first suite; deliberately separate from project regression tests.
test-cat: build/test_cat
	./build/test_cat "$(CAT_UNDER_TEST)" $(CAT_TEST_ARGS)

# Build and test only our cat implementation, including direct module tests.
test-cat-impl: build/cat build/test_cat build/test_cat_module
	./build/test_cat ./build/cat --project
	./build/test_cat_module

test-head:
	python3 tests/test_head.py --program /usr/bin/head --reference

build/test_head_module: tests/test_head_module.c src/cmd_head.c src/cmd_head.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_head_module.c src/cmd_head.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-head-impl: build/head build/test_head_module
	python3 tests/test_head.py --program ./build/head
	./build/test_head_module

test-tail:
	python3 tests/test_tail.py --program /usr/bin/tail --reference

build/test_tail_module: tests/test_tail_module.c src/cmd_tail.c src/cmd_tail.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_tail_module.c src/cmd_tail.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-tail-impl: build/tail build/test_tail_module
	python3 tests/test_tail.py --program ./build/tail
	./build/test_tail_module

.PHONY: test-lines-random
test-lines-random: build/head build/tail
	python3 tests/test_lines_random.py

.PHONY: test-pwd test-pwd-impl
test-pwd:
	python3 tests/test_pwd.py /usr/bin/pwd --reference

build/test_pwd_module: tests/test_pwd_module.c src/cmd_pwd.c src/cmd_pwd.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_pwd_module.c src/cmd_pwd.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-pwd-impl: build/pwd build/test_pwd_module
	python3 tests/test_pwd.py ./build/pwd
	./build/test_pwd_module

.PHONY: test-stat test-stat-impl
test-stat:
	python3 tests/test_stat.py /usr/bin/stat --reference

build/test_stat_module: tests/test_stat_module.c src/cmd_stat.c src/cmd_stat.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-stat-impl: build/stat build/test_stat_module
	python3 tests/test_stat.py ./build/stat
	./build/test_stat_module

test: build/touch build/test_touch_module build/mkdir build/test_mkdir_module build/ls build/test_ls_module build/stat build/test_stat_module build/main build/cat build/head build/tail build/pwd build/test_help build/test_recursive build/test_cat build/test_cat_module build/test_head_module build/test_tail_module build/test_pwd_module
	./build/test_help
	./build/test_recursive
	./build/test_cat ./build/cat --project
	./build/test_cat_module
	python3 tests/test_head.py --program ./build/head
	./build/test_head_module
	python3 tests/test_tail.py --program ./build/tail
	./build/test_tail_module
	python3 tests/test_lines_random.py
	python3 tests/test_pwd.py ./build/pwd
	./build/test_pwd_module
	python3 tests/test_stat.py ./build/stat
	./build/test_stat_module
	python3 tests/test_ls.py ./build/ls
	./build/test_ls_module
	python3 tests/test_mkdir.py ./build/mkdir
	./build/test_mkdir_module
	python3 tests/test_touch.py ./build/touch
	./build/test_touch_module

lint: $(HOST_BNFC)/Parser.h
	$(CLANG_TIDY) --checks='$(CLANG_TIDY_CHECKS)' --warnings-as-errors='*' $(C_SOURCES) -- -Isrc -I$(HOST_BNFC) $(CPPFLAGS) $(CUNIT_CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS)

format-check:
	$(CLANG_FORMAT) --dry-run --Werror $(C_FILES)

format:
	$(CLANG_FORMAT) -i $(C_FILES)

.PHONY: test-package-shell test-pkg

test: test-package-shell test-pkg

build/test_package_shell_module: tests/test_package_shell_module.c $(HOST_SOURCES) $(HOST_HEADERS) build/modules/.stamp Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_package_shell_module.c $(HOST_SOURCES) -ldl $(LDLIBS)

.PHONY: test-pkg-native

test-pkg-native: package-hello build/pkg-tests/native build/main
	python3 tests/test_pkg_native.py -v

test: test-pkg-native test-pkg-selection

.PHONY: test-pkg-selection

test-pkg-selection: package-hello build/pkg-tests/native build/pkg-tests/selection catalog
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' python3 -B tests/test_pkg_selection.py -v

PKG_SELECTION_TEST_SOURCES = tests/pkg_selection_driver.c $(HOST_SOURCES) \
                             src/pkg_inventory.c $(HOST_SELECTION_SOURCES)
PKG_SELECTION_TEST_HEADERS = $(HOST_HEADERS) $(PKG_NATIVE_TEST_HEADERS) \
                             $(HOST_SELECTION_HEADERS)

build/pkg-tests/selection: $(PKG_SELECTION_TEST_SOURCES) $(PKG_SELECTION_TEST_HEADERS) Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) $(LDFLAGS) \
	    -Isrc -o $@ $(filter %.c,$^) -Wl,--wrap=renameat,--wrap=close,--wrap=dlopen,--wrap=unlinkat \
	    -Wl,--wrap=fstatat,--wrap=renameat2 -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

PKG_NATIVE_TEST_SOURCES = tests/pkg_native_driver.c src/pkg_native.c \
                          src/pkg_inventory.c \
                          $(filter-out src/cmd_pkg.c,$(PKG_SOURCES))
PKG_NATIVE_TEST_HEADERS = src/pkg_native.h src/pkg_record.h \
                         src/pkg_inventory.h $(PKG_HEADERS)

build/pkg-tests/native: $(PKG_NATIVE_TEST_SOURCES) $(PKG_NATIVE_TEST_HEADERS) Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ $(PKG_NATIVE_TEST_SOURCES) $(MCP_LDLIBS) $(LDLIBS)

test-package-shell: build/main build/test_package_shell_module package-hello package-hello-legacy build/aishell catalog
	python3 tests/test_package_shell.py ./build/main
	python3 tests/test_modules.py
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' python3 tests/test_loader.py
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' python3 tests/test_native_transactions.py

PKG_TEST_WRAPS = -Wl,--wrap=openat,--wrap=close,--wrap=read,--wrap=__read_chk,--wrap=write,--wrap=renameat2,--wrap=unlinkat,--wrap=malloc,--wrap=calloc,--wrap=strdup,--wrap=arg_lit0,--wrap=arg_parse

build/pkg-tests/pkg: tests/pkg_driver.c tests/pkg_faults.c $(PKG_SOURCES) $(PKG_HEADERS) src/registry.h src/cmd_spec.h Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/pkg_driver.c tests/pkg_faults.c $(PKG_SOURCES) $(PKG_TEST_WRAPS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/pkg-tests/openat: tests/pkg_openat_driver.c tests/pkg_faults.c Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/pkg_openat_driver.c tests/pkg_faults.c $(PKG_TEST_WRAPS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/pkg-tests/module: tests/test_pkg_module.c $(PKG_SOURCES) $(PKG_HEADERS) src/registry.h src/cmd_spec.h Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_pkg_module.c $(PKG_SOURCES) -Wl,--wrap=arg_parse $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/pkg-tests/json: tests/pkg_json_driver.c src/pkg_json.c src/pkg_json.h Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/pkg_json_driver.c src/pkg_json.c $(LDLIBS)

build/pkg-tests/json-sanitize: tests/pkg_json_driver.c src/pkg_json.c src/pkg_json.h Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/pkg_json_driver.c src/pkg_json.c $(LDLIBS)

test-pkg: package-hello-legacy build/pkg-tests/pkg build/pkg-tests/openat build/pkg-tests/module build/pkg-tests/json build/pkg-tests/json-sanitize
	python3 tests/test_pkg.py ./build/pkg-tests/pkg

# The standalone hello wrapper belongs to the legacy test setup.
legacy-all: build/hello
test: test-hello test-package test-shell-release
.PHONY: package-hello test-package test-hello
build/hello: src/hello_main.c src/cmd_hello.c src/cmd_hello.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/export-hello: src/export_hello.c src/cmd_metadata.c src/cmd_metadata.h src/cmd_hello.c src/cmd_hello.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/export_hello.c src/cmd_metadata.c src/cmd_hello.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_metadata: tests/test_metadata.c src/cmd_metadata.c src/cmd_metadata.h src/cmd_hello.c src/cmd_hello.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/test_metadata.c src/cmd_metadata.c src/cmd_hello.c -Wl,--wrap=arg_str0,--wrap=open_memstream,--wrap=fclose $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_hello_module: tests/test_hello_module.c src/cmd_hello.c src/cmd_hello.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ $(filter %.c,$^) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/example-modules/hello.so: src/module_entry.c src/module_abi.h \
        src/pkg_list.h src/mcp_text_abi.h src/cmd_spec.h src/cmd_hello.c \
        src/cmd_hello.h src/cmd_lines.c src/cmd_lines.h $(HELP_EXPORT_SRC) \
        src/cmd_metadata.h scripts/build_modules.py scripts/build_package.py \
        Makefile | build
	CC='$(CC)' CPPFLAGS='$(CPPFLAGS)' CFLAGS='$(CFLAGS)' LDFLAGS='$(LDFLAGS)' ARGTABLE3_CPPFLAGS='$(ARGTABLE3_CPPFLAGS)' ARGTABLE3_LDLIBS='$(ARGTABLE3_LDLIBS)' python3 scripts/build_modules.py --hello --output build/example-modules

package-hello: build/example-modules/hello.so build/export-hello
	python3 scripts/build_package.py --output-root build/compat-packages-abi-v1

# Explicit executable-only fixture, never loaded by the live module shell.
.PHONY: package-hello-legacy
package-hello-legacy: build/hello build/export-hello
	python3 scripts/build_package.py --manifest packages/hello/pkg.json --binary build/hello --output-root build/legacy-packages

test-hello: build/hello build/test_hello_module
	python3 tests/test_hello.py ./build/hello
	@for mode in usage metadata metadata-null metadata-stop state; do ./build/test_hello_module $$mode || exit $$?; done

test-package: package-hello package-hello-legacy build/test_metadata
	./build/test_metadata
	python3 tests/test_package_build.py

# Host and package catalog are separate artifacts.
.PHONY: catalog catalog-path release-shell test-host test-shell-release
CATALOG_ONLY_MODULES = build/catalog-modules/echo.so build/catalog-modules/socket-ping.so

$(CATALOG_ONLY_MODULES) &: src/cmd_echo.c src/cmd_echo.h src/cmd_socket_ping.c src/cmd_socket_ping.h src/cmd_spec.h src/cmd_lines.c src/cmd_lines.h src/module_entry.c src/module_abi.h src/pkg_list.h src/execution_abi.h scripts/build_modules.py scripts/build_package.py Makefile | build
	CC='$(CC)' CPPFLAGS='$(CPPFLAGS)' CFLAGS='$(CFLAGS)' LDFLAGS='$(LDFLAGS)' ARGTABLE3_CPPFLAGS='$(ARGTABLE3_CPPFLAGS)' ARGTABLE3_LDLIBS='$(ARGTABLE3_LDLIBS)' python3 scripts/build_modules.py --catalog-only --output build/catalog-modules

catalog: build/modules/.stamp build/example-modules/hello.so $(CATALOG_ONLY_MODULES)
	python3 scripts/build_catalog.py --version $(CATALOG_VERSION) --output $(CATALOG_OUTPUT)

catalog-path:
	@printf '%s\n' '$(CATALOG_FILE)'

release-shell: build/aishell
	python3 scripts/build_host_release.py

.PHONY: test-echo
build/test_echo_sigpipe: tests/echo_sigpipe.c src/cmd_echo.c src/cmd_echo.h src/cmd_spec.h src/execution_abi.h Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -pthread -UNDEBUG -Isrc -o $@ $(filter %.c,$^) $(LDLIBS)

test-echo: week3 build/aishell build/main build/test_echo_sigpipe catalog
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' python3 -B tests/test_echo.py -v

test: test-echo test-socket-ping

.PHONY: test-socket-ping
test-socket-ping: build/aishell build/test_socket_ping_io catalog
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' python3 -B tests/test_socket_ping.py -v

build/test_socket_ping_io: tests/socket_ping_io.c src/cmd_socket_ping.c src/cmd_socket_ping.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ $(filter %.c,$^) -Wl,--wrap=send,--wrap=recv

test-host: build/aishell catalog
	python3 tests/test_empty_host.py
	python3 tests/test_host_abi.py
	python3 tests/test_catalog_build.py
	python3 tests/test_host_release.py
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' python3 tests/test_catalog_demo.py

PKG_LIST_WRAPS = -Wl,--wrap=readdir,--wrap=pkg_root_open,--wrap=openat,--wrap=read \
                 -Wl,--wrap=calloc,--wrap=pkg_list_run,--wrap=fstat,--wrap=fstatat \
                 -Wl,--wrap=close,--wrap=pkg_root_open_existing \
                 -Wl,--wrap=pkg_list_run_bounded

build/pkg-tests/list: tests/pkg_list_driver.c $(HOST_SOURCES) $(HOST_LIST_SOURCES) $(HOST_HEADERS) $(HOST_LIST_HEADERS) Makefile | build
	mkdir -p build/pkg-tests
	$(CC) $(CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) $(LDFLAGS) -Isrc -o $@ $< $(HOST_SOURCES) $(HOST_LIST_SOURCES) $(PKG_LIST_WRAPS) -ldl $(LDLIBS)

.PHONY: test-pkg-list
test-pkg-list: build/aishell build/pkg-tests/list catalog
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' python3 tests/test_pkg_list.py -v

MCP_TEST_INPUTS = tests/mcp_protocol_driver.c src/host_mcp.c src/host_upload.c \
                  $(HOST_SOURCES) $(HOST_LIST_SOURCES) $(HOST_SELECTION_SOURCES)
MCP_TEST_HEADERS = src/host_mcp.h src/host_upload.h $(HOST_HEADERS) $(HOST_LIST_HEADERS) \
                   $(HOST_SELECTION_HEADERS)
MCP_TEST_WRAP = -Wl,--wrap=pkg_root_open_existing,--wrap=pkg_list_run_bounded \
                -Wl,--wrap=malloc,--wrap=calloc
MCP_SANITIZERS = -fsanitize=address,undefined -fno-omit-frame-pointer \
                 -fno-sanitize-recover=all -no-pie

build/test-mcp: $(MCP_TEST_INPUTS) $(MCP_TEST_HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) \
	    $(LDFLAGS) -Isrc -o $@ $(MCP_TEST_INPUTS) $(MCP_TEST_WRAP) \
	    -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test-mcp-asan: $(MCP_TEST_INPUTS) $(MCP_TEST_HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) \
	    $(LDFLAGS) $(MCP_SANITIZERS) -Isrc -o $@ $(MCP_TEST_INPUTS) \
	    $(MCP_TEST_WRAP) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

.PHONY: test-mcp sanitize-mcp
test-mcp: build/test-mcp
	python3 tests/test_mcp_protocol.py $< -v

sanitize-mcp: build/test-mcp-asan
	ASAN_OPTIONS=detect_leaks=1 python3 tests/test_mcp_protocol.py $< -v

MCP_PYTHON ?= python3
MCP_TRANSPORT_TEST = -B -m unittest discover -s tests \
                     -p test_mcp_transport.py -v
.PHONY: test-mcp-transport sanitize-mcp-transport test-mcp-sdk
MCP_TEST_CATALOG = AISHELL_TEST_CATALOG='$(CATALOG_FILE)'
test-mcp-transport sanitize-mcp-transport: build/pkg-tests/native

test-mcp-transport: build/aishell build/aishell-fault catalog
	$(MCP_TEST_CATALOG) AISHELL_TEST_MCP_SDK=0 \
	    AISHELL_FAULT_PROGRAM=build/aishell-fault python3 $(MCP_TRANSPORT_TEST)

sanitize-mcp-transport: build/aishell-asan build/aishell-fault-asan catalog
	$(MCP_TEST_CATALOG) ASAN_OPTIONS=detect_leaks=1 AISHELL_TEST_MCP_SDK=0 \
	    AISHELL_TEST_PROGRAM=build/aishell-asan \
	    AISHELL_FAULT_PROGRAM=build/aishell-fault-asan \
	    python3 $(MCP_TRANSPORT_TEST)

test-mcp-sdk: build/aishell build/mcp-relay build/pkg-tests/native catalog
	$(MCP_TEST_CATALOG) AISHELL_TEST_MCP_SDK=1 $(MCP_PYTHON) \
	    $(MCP_TRANSPORT_TEST) -k sdk

.PHONY: test-mcp-relay sanitize-mcp-relay
build/mcp-relay: src/mcp_relay.c Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

build/mcp-relay-asan: src/mcp_relay.c Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(MCP_SANITIZERS) -o $@ $< $(LDLIBS)

build/test-mcp-relay-drain: tests/test_mcp_relay_drain.c src/mcp_relay.c Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Wl,--wrap=poll -o $@ $< $(LDLIBS)

build/test-mcp-relay-drain-asan: tests/test_mcp_relay_drain.c src/mcp_relay.c Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(MCP_SANITIZERS) \
	    -Wl,--wrap=poll -o $@ $< $(LDLIBS)

test-mcp-relay: build/mcp-relay build/test-mcp-relay-drain build/aishell catalog
	./build/test-mcp-relay-drain
	$(MCP_TEST_CATALOG) python3 -B tests/test_mcp_relay.py -v

sanitize-mcp-relay: build/mcp-relay-asan build/test-mcp-relay-drain-asan \
                    build/aishell-asan catalog
	ASAN_OPTIONS=detect_leaks=1 ./build/test-mcp-relay-drain-asan
	$(MCP_TEST_CATALOG) ASAN_OPTIONS=detect_leaks=1 \
	    AISHELL_TEST_RELAY=build/mcp-relay-asan \
	    AISHELL_TEST_PROGRAM=build/aishell-asan python3 -B tests/test_mcp_relay.py -v

.PHONY: test-nl sanitize-nl
test-nl: build/aishell catalog
	$(MCP_TEST_CATALOG) python3 -B tests/nl_stub_acceptance.py -v
	python3 -B tests/test_parser_baseline.py -v
	python3 -B tests/test_openai_helper.py -v
	python3 -B tests/test_codex_helper.py -v

sanitize-nl: build/aishell-asan catalog
	$(MCP_TEST_CATALOG) ASAN_OPTIONS=detect_leaks=1 \
	    AISHELL_TEST_PROGRAM=build/aishell-asan \
	    python3 -B tests/nl_stub_acceptance.py -v

test: test-host test-workers test-pkg-list test-mcp test-mcp-transport test-nl

test-shell-release: build/main package-hello
	python3 tests/test_shell_release.py
	python3 tests/test_module_build.py

build:
	mkdir -p $@

clean:
	$(RM) -r build/bnfc
	$(RM) build/mcp-relay build/mcp-relay-asan build/test_socket_ping_io
	$(RM) build/test-mcp-relay-drain build/test-mcp-relay-drain-asan
	$(RM) build/test-mcp build/test-mcp-asan
	$(RM) build/aishell build/modules/.stamp build/example-modules/hello.so $(CATALOG_ONLY_MODULES)
	$(RM) build/test_package_shell_module build/pkg-tests/list build/pkg-tests/pkg build/pkg-tests/openat build/pkg-tests/module build/pkg-tests/json build/pkg-tests/json-sanitize
	$(RM) build/hello build/export-hello build/test_metadata build/test_hello_module
	$(RM) build/mv build/test_mv_module build/cmd_mv_test.o
	$(RM) build/edit-replace build/test_edit_replace_module
	$(RM) build/edit-delete-line build/test_edit_delete_line_module
	$(RM) build/edit-insert-line build/test_edit_insert_line_module
	$(RM) build/edit-replace-line build/test_edit_replace_line_module
	$(RM) build/rg build/test_rg_module
	$(RM) build/cp build/test_cp_module
	$(RM) build/test_cd_module
	$(RM) build/clear build/test_clear_module
	$(RM) build/test_shell_module
	$(RM) build/touch build/test_touch_module
	$(RM) build/mkdir build/test_mkdir_module
	$(RM) build/ls build/test_ls_module
	$(RM) build/stat build/test_stat_module
	$(RM) build/pwd build/test_pwd_module
	$(RM) build/main build/cat build/head build/tail build/test_head_module build/test_tail_module build/test_help build/test_recursive build/test_cat build/test_cat_module build/help.stdout build/help.stderr

.PHONY: test-clear
build/clear: src/clear_main.c src/cmd_clear.c src/cmd_clear.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/clear_main.c src/cmd_clear.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_clear_module: tests/test_clear_module.c src/cmd_clear.c src/cmd_clear.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_clear_module.c src/cmd_clear.c src/cmd_lines.c -Wl,--wrap=write,--wrap=isatty,--wrap=malloc,--wrap=arg_lit0,--wrap=arg_end $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-clear: build/clear build/test_clear_module build/main
	python3 tests/test_clear.py --program ./build/clear --main ./build/main
	./build/test_clear_module

.PHONY: test-cd
build/test_cd_module: tests/test_cd_module.c src/cmd_cd.c src/cmd_cd.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_cd_module.c src/cmd_cd.c -Wl,--wrap=arg_lit0,--wrap=arg_file0,--wrap=arg_end,--wrap=arg_parse,--wrap=malloc,--wrap=free,--wrap=chdir $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-cd: build/main build/test_cd_module
	python3 tests/test_cd.py ./build/main
	./build/test_cd_module

.PHONY: test-cp test-cp-impl
build/cp: src/cp_main.c src/cmd_cp.c src/cmd_cp.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/cp_main.c src/cmd_cp.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_cp_module: tests/test_cp_module.c src/cmd_cp.c src/cmd_cp.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_cp_module.c src/cmd_cp.c src/cmd_lines.c -Wl,--wrap=mmap,--wrap=munmap,--wrap=msync,--wrap=ftruncate,--wrap=open,--wrap=close,--wrap=read,--wrap=write,--wrap=arg_parse,--wrap=arg_lit0,--wrap=malloc $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-cp:
	python3 tests/test_cp.py /usr/bin/cp --reference

test-cp-impl: build/cp build/test_cp_module
	python3 tests/test_cp.py ./build/cp
	./build/test_cp_module

.PHONY: test-rg test-rg-impl
build/rg: src/rg_main.c src/cmd_rg.c src/cmd_rg.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/rg_main.c src/cmd_rg.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_rg_module: tests/test_rg_module.c src/cmd_rg.c src/cmd_rg.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_rg_module.c src/cmd_rg.c src/cmd_lines.c -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=strdup,--wrap=arg_lit0,--wrap=arg_end,--wrap=arg_parse,--wrap=read,--wrap=write,--wrap=open,--wrap=close,--wrap=fstat,--wrap=lstat,--wrap=fdopendir,--wrap=readdir,--wrap=closedir,--wrap=regexec $(ARGTABLE3_LDLIBS) $(LDLIBS)

.PHONY: test-edit-replace-line-impl
build/edit-replace-line: src/edit_replace_line_main.c src/cmd_edit_replace_line.c src/cmd_edit_replace_line.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/edit_replace_line_main.c src/cmd_edit_replace_line.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_edit_replace_line_module: tests/test_edit_replace_line_module.c src/cmd_edit_replace_line.c src/cmd_edit_replace_line.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_edit_replace_line_module.c src/cmd_edit_replace_line.c src/cmd_lines.c -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=arg_lit0,--wrap=arg_file0,--wrap=arg_str0,--wrap=arg_end,--wrap=arg_parse,--wrap=open,--wrap=lstat,--wrap=fstat,--wrap=mkstemp,--wrap=fcntl,--wrap=fchown,--wrap=fchmod,--wrap=fsync,--wrap=close,--wrap=read,--wrap=write,--wrap=rename,--wrap=unlink $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-edit-replace-line-impl: build/edit-replace-line build/test_edit_replace_line_module
	python3 tests/test_edit_replace_line.py --program ./build/edit-replace-line
	./build/test_edit_replace_line_module

RG_REFERENCE ?= rg
test-rg:
	python3 tests/test_rg.py "$$(command -v $(RG_REFERENCE))" --reference

test-rg-impl: build/rg build/test_rg_module
	python3 tests/test_rg.py ./build/rg
	./build/test_rg_module

.PHONY: test-edit-insert-line-impl
build/edit-insert-line: src/edit_insert_line_main.c src/cmd_edit_insert_line.c src/cmd_edit_insert_line.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/edit_insert_line_main.c src/cmd_edit_insert_line.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_edit_insert_line_module: tests/test_edit_insert_line_module.c src/cmd_edit_insert_line.c src/cmd_edit_insert_line.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_edit_insert_line_module.c src/cmd_edit_insert_line.c src/cmd_lines.c -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=arg_lit0,--wrap=arg_file0,--wrap=arg_str0,--wrap=arg_end,--wrap=arg_parse,--wrap=open,--wrap=lstat,--wrap=fstat,--wrap=mkstemp,--wrap=fcntl,--wrap=fchown,--wrap=fchmod,--wrap=fsync,--wrap=close,--wrap=read,--wrap=write,--wrap=rename,--wrap=unlink $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-edit-insert-line-impl: build/edit-insert-line build/test_edit_insert_line_module
	python3 tests/test_edit_insert_line.py --program ./build/edit-insert-line
	./build/test_edit_insert_line_module

.PHONY: test-edit-delete-line-impl
build/edit-delete-line: src/edit_delete_line_main.c src/cmd_edit_delete_line.c src/cmd_edit_delete_line.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/edit_delete_line_main.c src/cmd_edit_delete_line.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/test_edit_delete_line_module: tests/test_edit_delete_line_module.c src/cmd_edit_delete_line.c src/cmd_edit_delete_line.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_edit_delete_line_module.c src/cmd_edit_delete_line.c src/cmd_lines.c -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=arg_lit0,--wrap=arg_file0,--wrap=arg_str0,--wrap=arg_end,--wrap=arg_parse,--wrap=open,--wrap=lstat,--wrap=fstat,--wrap=mkstemp,--wrap=fcntl,--wrap=fchown,--wrap=fchmod,--wrap=fsync,--wrap=close,--wrap=read,--wrap=write,--wrap=rename,--wrap=unlink $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-edit-delete-line-impl: build/edit-delete-line build/test_edit_delete_line_module
	python3 tests/test_edit_delete_line.py --program ./build/edit-delete-line
	./build/test_edit_delete_line_module

build/test_edit_replace_module: tests/test_edit_replace_module.c src/cmd_edit_replace.c src/cmd_edit_replace.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_edit_replace_module.c src/cmd_edit_replace.c src/cmd_lines.c -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free,--wrap=arg_lit0,--wrap=arg_file0,--wrap=arg_str0,--wrap=arg_end,--wrap=arg_parse,--wrap=open,--wrap=lstat,--wrap=fstat,--wrap=mkstemp,--wrap=fcntl,--wrap=fchown,--wrap=fchmod,--wrap=fsync,--wrap=close,--wrap=read,--wrap=write,--wrap=rename,--wrap=unlink,--wrap=regcomp,--wrap=regexec,--wrap=newlocale,--wrap=uselocale $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-edit-replace-impl: build/edit-replace build/test_edit_replace_module
	python3 tests/test_edit_replace.py --program ./build/edit-replace
	./build/test_edit_replace_module

test: test-edit-replace-impl test-mv-impl test-rmdir-impl

.PHONY: test-mv test-mv-impl
build/mv: src/mv_main.c src/cmd_mv.c src/cmd_mv.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/mv_main.c src/cmd_mv.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/cmd_mv_test.o: src/cmd_mv.c src/cmd_mv.h src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) -Dmalloc=mv_test_malloc -Dfree=mv_test_free -c -o $@ src/cmd_mv.c

build/test_mv_module: tests/test_mv_module.c build/cmd_mv_test.o src/cmd_lines.c src/cmd_lines.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_mv_module.c build/cmd_mv_test.o src/cmd_lines.c -Wl,--wrap=arg_lit0,--wrap=arg_file0,--wrap=arg_end,--wrap=arg_parse,--wrap=rename,--wrap=stat,--wrap=lstat,--wrap=fcntl,--wrap=write $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-mv:
	python3 tests/test_mv.py /usr/bin/mv --reference

test-mv-impl: build/mv build/test_mv_module
	python3 tests/test_mv.py ./build/mv
	./build/test_mv_module

.PHONY: test-rmdir test-rmdir-impl
build/rmdir: src/rmdir_main.c src/cmd_rmdir.c src/cmd_rmdir.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/rmdir_main.c src/cmd_rmdir.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/cmd_rmdir_test.o: src/cmd_rmdir.c src/cmd_rmdir.h src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) -Dmalloc=rmdir_test_malloc -Dcalloc=rmdir_test_calloc -Dfree=rmdir_test_free -c -o $@ src/cmd_rmdir.c

build/test_rmdir_module: tests/test_rmdir_module.c build/cmd_rmdir_test.o src/cmd_lines.c src/cmd_lines.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_rmdir_module.c build/cmd_rmdir_test.o src/cmd_lines.c -Wl,--wrap=arg_lit0,--wrap=arg_filen,--wrap=arg_end,--wrap=arg_parse,--wrap=rmdir,--wrap=stat,--wrap=lstat,--wrap=fcntl,--wrap=write $(ARGTABLE3_LDLIBS) $(LDLIBS)

test-rmdir:
	python3 tests/test_rmdir.py /usr/bin/rmdir --reference

test-rmdir-impl: build/rmdir build/test_rmdir_module
	python3 tests/test_rmdir.py ./build/rmdir
	./build/test_rmdir_module

.PHONY: test-edit-replace-impl
build/edit-replace: src/edit_replace_main.c src/cmd_edit_replace.c src/cmd_edit_replace.h src/cmd_lines.c src/cmd_lines.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/edit_replace_main.c src/cmd_edit_replace.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) $(LDLIBS)
