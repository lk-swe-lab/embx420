# Build the CLI with diagnostics and debug symbols.
# Prefer the verified laptop compiler; keep explicit CC overrides.
ifneq ($(filter default undefined,$(origin CC)),)
CC := $(shell command -v gcc-13 >/dev/null 2>&1 && printf gcc-13 || printf cc)
endif
CFLAGS ?= -std=c17 -Wall -Wextra -Wpedantic -Wformat=2 -Wshadow -Wconversion -Wstrict-prototypes -g3 -O0

ARGTABLE3_CPPFLAGS ?= -Ibuild/module-deps/argtable3/include
ARGTABLE3_LDLIBS ?= -Lbuild/module-deps/argtable3/lib -largtable3 -lm
HELP_EXPORT_SRC = src/cmd_metadata.c

all: build/aishell catalog

.PHONY: aishell aishell-blank test-make-interface
aishell: all
	AISHELL_CATALOG='$(CATALOG_FILE)' \
	BNF_NL_HELPER='$(abspath scripts/codex_helper.py)' \
	BNF_NL_TIMEOUT_MS=120000 ./build/aishell --load all

aishell-blank: all
	AISHELL_CATALOG='$(CATALOG_FILE)' \
	BNF_NL_HELPER='$(abspath scripts/codex_helper.py)' \
	BNF_NL_TIMEOUT_MS=120000 ./build/aishell

HOST_LIST_SOURCES = src/host_pkg_list.c src/pkg_inventory.c src/pkg_list.c
HOST_LIST_HEADERS = src/host_pkg_list.h src/pkg_inventory.h
WORKER_SOURCES = src/host_pipeline.c src/host_execute.c
MCP_SOURCES = src/host_mcp_transport.c src/host_mcp.c src/host_upload.c
MCP_HEADERS = src/host_mcp_transport.h src/host_mcp.h src/host_upload.h
MCP_LDLIBS ?= -lcrypto
HOST_SOURCES = src/shell.c src/shell_input.c src/module_runtime.c src/host_catalog.c src/module_usage.c src/pkg_store.c src/pkg_fs.c src/pkg_json.c src/pkg_schema.c
HOST_HEADERS = src/host_pipeline.h src/execution_abi.h src/host_execute.h src/shell.h src/registry.h src/module_abi.h src/pkg_list.h src/module_runtime.h src/cmd_spec.h src/host_catalog.h src/module_usage.h src/pkg_record.h src/pkg_store.h src/pkg_fs.h src/pkg_json.h src/pkg_schema.h src/cmd_ls.h
HOST_FLAGS = -ffunction-sections -fdata-sections -Wl,--gc-sections
HOST_HEADERS += src/mcp_text_abi.h src/fs_tool_abi.h src/linux_portability.h
FS_NAMES = pwd cat head tail stat mkdir touch cp mv
FS_SOURCES = $(addprefix src/cmd_,$(addsuffix .c,$(FS_NAMES))) \
             src/fs_tool_io.c src/cmd_lines.c src/cmd_metadata.c
FS_HEADERS = $(addprefix src/cmd_,$(addsuffix .h,$(FS_NAMES))) \
             src/fs_tool_abi.h src/fs_tool_io.h src/cmd_lines.h \
             src/cmd_metadata.h src/cmd_spec.h src/execution_abi.h
FS_FAULT_FLAGS = -Wl,--wrap=pread,--wrap=write,--wrap=linkat,--wrap=fstat \
                 -Wl,--wrap=close,--wrap=syscall

build/fs-tool-fault build/fs-tool-fault-asan: tests/fs_tool_fault.c \
        $(FS_SOURCES) $(FS_HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) -Werror -Isrc \
	    -DMODULE_FS_TOOL=1 \
	    $(if $(findstring -asan,$@),$(AISHELL_SANITIZERS)) \
	    tests/fs_tool_fault.c $(FS_SOURCES) $(FS_FAULT_FLAGS) \
	    $(ARGTABLE3_LDLIBS) -o $@

.PHONY: test-fs-tools
test: test-fs-tools
build/fs-abi-guard build/fs-abi-guard-asan: tests/fs_abi_guard.c \
        src/module_abi.h src/fs_tool_abi.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Werror -Isrc \
	    $(if $(findstring -asan,$@),$(AISHELL_SANITIZERS)) $< -ldl -o $@

.PHONY: sanitize-fs-tools
FS_SDK_PYTHON ?= python3
sanitize-fs-tools: all build/aishell-remote-asan build/fs-abi-guard-asan \
                   build/aishell-fs-open-fault-asan
	CC='$(CC)' CFLAGS='$(CFLAGS)' \
	ARGTABLE3_CPPFLAGS='$(ARGTABLE3_CPPFLAGS)' \
	ARGTABLE3_LDLIBS='$(ARGTABLE3_LDLIBS)' \
	FS_SDK_PYTHON='$(FS_SDK_PYTHON)' \
	$(TEST_ENV) python3 -B tests/run_fs_sanitized.py

test-fs-tools: all build/fs-tool-fault build/fs-tool-fault-asan \
               build/fs-abi-guard build/aishell-fs-open-fault build/test-bin/cc
	$(TEST_ENV) python3 -B tests/test_fs_tools.py -v
	$(TEST_ENV) python3 -B tests/test_fs_helper.py -v
	$(TEST_ENV) python3 -B tests/run_fs_fault.py

CATALOG_VERSION ?= 0.4.37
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
HOST_BNFC_CFLAGS = $(CPPFLAGS) $(CFLAGS) -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L \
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

AISHELL_SOURCES = src/main.c $(HOST_SOURCES) $(HOST_LIST_SOURCES) \
                  $(WORKER_SOURCES) $(MCP_SOURCES) $(HOST_SELECTION_SOURCES) \
                  src/host_nl.c src/host_environment.c
AISHELL_HEADERS = $(HOST_HEADERS) $(HOST_LIST_HEADERS) $(MCP_HEADERS) \
                  $(HOST_SELECTION_HEADERS) src/host_nl.h $(HOST_BNFC)/Parser.h
AISHELL_HEADERS += src/host_environment.h
AISHELL_CC = $(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) -pthread \
             -DAISHELL_MAIN_BNFC -I$(HOST_BNFC)
AISHELL_SANITIZERS = -fsanitize=address,undefined \
                     -fno-omit-frame-pointer -no-pie

build/aishell: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_OBJECTS) Makefile | build
	$(AISHELL_CC) -fvisibility=hidden $(LDFLAGS) \
	    -o $@ $(AISHELL_SOURCES) $(HOST_BNFC_OBJECTS) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/example-modules/hello.so: src/module_entry.c src/module_abi.h \
        src/pkg_list.h src/mcp_text_abi.h src/cmd_spec.h src/cmd_hello.c \
        src/cmd_hello.h src/cmd_lines.c src/cmd_lines.h $(HELP_EXPORT_SRC) \
        src/cmd_metadata.h scripts/build_modules.py scripts/build_package.py \
        Makefile | build
	CC='$(CC)' CPPFLAGS='$(CPPFLAGS)' CFLAGS='$(CFLAGS)' LDFLAGS='$(LDFLAGS)' ARGTABLE3_CPPFLAGS='$(ARGTABLE3_CPPFLAGS)' ARGTABLE3_LDLIBS='$(ARGTABLE3_LDLIBS)' python3 scripts/build_modules.py --hello --output build/example-modules

# Host and package catalog are separate artifacts.
.PHONY: all aishell aishell-blank catalog catalog-path check
CATALOG_ONLY_MODULES = build/catalog-modules/echo.so build/catalog-modules/socket-ping.so build/catalog-modules/env.so build/catalog-modules/export.so

$(CATALOG_ONLY_MODULES) &: src/cmd_export.c src/cmd_export.h src/cmd_env.c src/cmd_env.h src/cmd_echo.c src/cmd_echo.h src/cmd_socket_ping.c src/cmd_socket_ping.h src/cmd_spec.h src/cmd_lines.c src/cmd_lines.h src/module_entry.c src/module_abi.h src/pkg_list.h src/execution_abi.h scripts/build_modules.py scripts/build_package.py Makefile | build
	CC='$(CC)' CPPFLAGS='$(CPPFLAGS)' CFLAGS='$(CFLAGS)' LDFLAGS='$(LDFLAGS)' ARGTABLE3_CPPFLAGS='$(ARGTABLE3_CPPFLAGS)' ARGTABLE3_LDLIBS='$(ARGTABLE3_LDLIBS)' python3 scripts/build_modules.py --catalog-only --output build/catalog-modules

catalog: build/modules/.stamp build/example-modules/hello.so $(CATALOG_ONLY_MODULES)
	python3 scripts/build_catalog.py --version $(CATALOG_VERSION) --output $(CATALOG_OUTPUT)

catalog-path:
	@printf '%s\n' '$(CATALOG_FILE)'


build:
	mkdir -p $@

.PHONY: test check test-make-interface test-host-controls test-parser test-helper test-nl
# Tests that compile fixtures use the same selected compiler as Make.
TEST_TMPDIR ?= $(if $(TMPDIR),$(TMPDIR),$(abspath build/test-tmp))
TEST_ENV = PATH='$(abspath build/test-bin)':"$$PATH" TMPDIR='$(TEST_TMPDIR)' AISHELL_TEST_CATALOG='$(CATALOG_FILE)'

build/test-bin/cc:
	mkdir -p build/test-bin build/test-tmp
	chmod 700 build/test-tmp
	printf '#!/bin/sh\nexec %s "$$@"\n' '$(CC)' > $@
	chmod 700 $@

test: check
check: all build/test-bin/cc
	$(TEST_ENV) python3 -B tests/test_make_interface.py -v
	$(TEST_ENV) python3 -B tests/test_gold.py -v
	$(TEST_ENV) python3 -B tests/test_empty_host.py -v
	$(TEST_ENV) python3 -B tests/test_host_controls.py -v
	$(TEST_ENV) python3 -B tests/test_parser_baseline.py -v
	$(TEST_ENV) python3 -B -m unittest discover -s tests -p test_host_bnfc.py -v
	$(TEST_ENV) python3 -B tests/test_codex_helper.py -v
	$(TEST_ENV) python3 -B tests/nl_stub_acceptance.py -v
	$(TEST_ENV) python3 -B tests/test_nl_output.py -v
	$(MAKE) test-env

test-make-interface:
	python3 -B tests/test_make_interface.py -v

test-host-controls test-parser test-helper test-nl: check

.PHONY: test-env
ENV_TEST_SOURCES = tests/env_module.c src/cmd_env.c src/cmd_env.h \
                   src/cmd_spec.h src/cmd_lines.c src/cmd_lines.h

build/env-module-test: $(ENV_TEST_SOURCES) | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) -Isrc \
	    tests/env_module.c src/cmd_lines.c $(ARGTABLE3_LDLIBS) -o $@

build/env-module-test-asan: $(ENV_TEST_SOURCES) | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) -Isrc \
	    $(AISHELL_SANITIZERS) tests/env_module.c src/cmd_lines.c \
	    $(ARGTABLE3_LDLIBS) -o $@

test-env: all build/env-module-test build/env-module-test-asan build/test-bin/cc \
          build/aishell-env-test
	AISHELL_ENV_TEST_PROGRAM='$(abspath build/aishell-env-test)' \
	    $(TEST_ENV) python3 -B tests/test_env.py -v
	$(TEST_ENV) ./build/env-module-test
	$(TEST_ENV) ./build/env-module-test-asan

# Focused package prerequisite regression closure.
PKG_SOURCES = src/cmd_pkg.c src/pkg_store.c src/pkg_fs.c src/pkg_json.c src/pkg_schema.c
PKG_HEADERS = src/cmd_pkg.h src/pkg_store.h src/pkg_fs.h src/pkg_json.h src/pkg_schema.h
.PHONY: test-catalog-deactivate
test: test-catalog-deactivate

test-catalog-deactivate: build/aishell catalog
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' \
	    $(TEST_ENV) python3 -B tests/test_catalog_deactivate.py -v

.PHONY: test-module-observations sanitize-module-observations
test: test-module-observations

test-module-observations:
	$(TEST_ENV) python3 -B tests/test_module_observations.py -v

sanitize-module-observations:
	ASAN_OPTIONS=detect_leaks=1 \
	    AISHELL_OBSERVATION_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
	    $(TEST_ENV) python3 -B tests/test_module_observations.py -v


.PHONY: test-pkg-selection

test-pkg-selection: package-hello build/pkg-tests/native build/pkg-tests/selection catalog
	AISHELL_TEST_CATALOG='$(CATALOG_FILE)' $(TEST_ENV) python3 -B tests/test_pkg_selection.py -v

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


build/export-hello: src/export_hello.c src/cmd_metadata.c src/cmd_metadata.h src/cmd_hello.c src/cmd_hello.h src/cmd_spec.h Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/export_hello.c src/cmd_metadata.c src/cmd_hello.c $(ARGTABLE3_LDLIBS) $(LDLIBS)


package-hello: build/example-modules/hello.so build/export-hello
	python3 scripts/build_package.py --output-root build/compat-packages-abi-v1


.PHONY: test-pkg-selection
test: test-pkg-selection

test-catalog-deactivate test-module-observations sanitize-module-observations test-pkg-selection: build/test-bin/cc

build/aishell-asan: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_OBJECTS) Makefile | build
	$(AISHELL_CC) $(AISHELL_SANITIZERS) -fvisibility=hidden $(LDFLAGS) -o $@ $(AISHELL_SOURCES) $(HOST_BNFC_OBJECTS) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)


.PHONY: test-owned-core test-owned-removal sanitize-owned-core
test: test-owned-core test-owned-removal
test-owned-core: package-hello build/test-bin/cc
	$(TEST_ENV) python3 -B tests/test_owned_core.py -v

test-owned-removal: all build/test-bin/cc
	$(TEST_ENV) python3 -B tests/test_owned_removal.py -v

sanitize-owned-core: package-hello build/test-bin/cc
	ASAN_OPTIONS=detect_leaks=1 \
	AISHELL_OBSERVATION_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
	$(TEST_ENV) python3 -B tests/test_owned_core.py -v

# Test-only filesystem interposition preserves even an empty environ exactly.
build/aishell-env-test build/aishell-env-test-asan: $(AISHELL_SOURCES) \
        $(AISHELL_HEADERS) $(HOST_BNFC_OBJECTS) Makefile \
        tests/homeless_temp_interpose.c | build
	$(AISHELL_CC) $(if $(findstring -asan,$@),$(AISHELL_SANITIZERS)) \
	    -DAISHELL_TEST_TEMP_PARENT='"$(abspath $(TEST_TMPDIR))"' \
	    -fvisibility=hidden $(LDFLAGS) -o $@ $(AISHELL_SOURCES) \
	    $(HOST_BNFC_OBJECTS) tests/homeless_temp_interpose.c \
	    -Wl,--wrap=getenv -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

.PHONY: test-homeless-store sanitize-homeless-store sanitize-env \
        test-homeless-owned sanitize-homeless-owned
test: test-homeless-store test-homeless-owned
test-homeless-owned: all build/test-bin/cc
	$(TEST_ENV) python3 -B tests/test_homeless_owned.py -v

sanitize-homeless-owned: all build/aishell-asan build/test-bin/cc
	ASAN_OPTIONS=detect_leaks=1 \
	AISHELL_TEST_PROGRAM='$(abspath build/aishell-asan)' \
	$(TEST_ENV) python3 -B tests/test_homeless_owned.py -v

test-homeless-store: build/test-bin/cc
	$(TEST_ENV) python3 -B tests/test_homeless_store.py -v

sanitize-homeless-store: build/test-bin/cc
	ASAN_OPTIONS=detect_leaks=1 \
	AISHELL_OBSERVATION_FLAGS='$(AISHELL_SANITIZERS)' \
	$(TEST_ENV) python3 -B tests/test_homeless_store.py -v

sanitize-env: all build/aishell-env-test-asan build/test-bin/cc
	ASAN_OPTIONS=detect_leaks=1 \
	AISHELL_ENV_TEST_PROGRAM='$(abspath build/aishell-env-test-asan)' \
	$(TEST_ENV) python3 -B tests/test_env.py -v

.PHONY: test-export sanitize-export
EXPORT_TEST_SOURCES = tests/export_module.c src/cmd_export.c src/cmd_lines.c \
                      src/host_environment.c src/module_runtime.c
EXPORT_TEST_HEADERS = src/cmd_export.h src/host_environment.h $(HOST_HEADERS)
build/export-module-test build/export-module-test-asan: $(EXPORT_TEST_SOURCES) \
        $(EXPORT_TEST_HEADERS) Makefile | build
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) $(HOST_FLAGS) -pthread \
	    $(if $(findstring -asan,$@),$(AISHELL_SANITIZERS)) -Isrc \
	    $(EXPORT_TEST_SOURCES) -Wl,--wrap=strdup,--wrap=setenv,--wrap=write \
	    $(ARGTABLE3_LDLIBS) -ldl -o $@

test: test-export
test-export: all build/export-module-test build/export-module-test-asan \
             build/aishell-env-test
	$(TEST_ENV) python3 -B tests/test_export.py -v
	FIX28_MARKER=before $(TEST_ENV) ./build/export-module-test
	FIX28_MARKER=before $(TEST_ENV) ./build/export-module-test-asan

build/export-module-asan.so: src/cmd_export.c src/cmd_export.h \
        src/cmd_lines.c src/cmd_lines.h src/module_entry.c src/module_abi.h
	$(CC) $(CPPFLAGS) $(ARGTABLE3_CPPFLAGS) $(CFLAGS) -fPIC -shared \
	    -fvisibility=hidden -fsanitize=address,undefined \
	    -fno-omit-frame-pointer -DMODULE_HEADER='"cmd_export.h"' \
	    -DMODULE_SPEC=cmd_export_spec -DMODULE_BIND=export_bind -Isrc \
	    src/module_entry.c src/cmd_export.c src/cmd_lines.c \
	    $(ARGTABLE3_LDLIBS) -o $@

sanitize-export: all build/aishell-asan build/export-module-asan.so \
                 build/aishell-env-test-asan
	$(TEST_ENV) python3 -B tests/run_export_sanitized.py


build/aishell-fs-open-fault: $(AISHELL_SOURCES) $(AISHELL_HEADERS) \
        $(HOST_BNFC_OBJECTS) tests/fs_openat2_fault.c Makefile | build
	$(AISHELL_CC) -fvisibility=hidden $(LDFLAGS) -o $@ \
	    $(AISHELL_SOURCES) tests/fs_openat2_fault.c $(HOST_BNFC_OBJECTS) \
	    -Wl,--wrap=syscall -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/aishell-fs-open-fault-asan: $(AISHELL_SOURCES) $(AISHELL_HEADERS) \
        $(HOST_BNFC_ASAN) tests/fs_openat2_fault.c Makefile | build
	$(AISHELL_CC) $(AISHELL_SANITIZERS) -fvisibility=hidden $(LDFLAGS) \
	    -o $@ $(AISHELL_SOURCES) tests/fs_openat2_fault.c $(HOST_BNFC_ASAN) \
	    -Wl,--wrap=syscall -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

ADMIN_FAULT_FLAGS = -Wl,--wrap=renameat2,--wrap=unlinkat,--wrap=close,--wrap=send
build/aishell-admin-fault: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_OBJECTS) tests/remote_admin_fault.c Makefile | build
	$(AISHELL_CC) -fvisibility=hidden $(LDFLAGS) -o $@ $(AISHELL_SOURCES) tests/remote_admin_fault.c $(HOST_BNFC_OBJECTS) $(ADMIN_FAULT_FLAGS) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

build/aishell-admin-fault-asan: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_ASAN) tests/remote_admin_fault.c Makefile | build
	$(AISHELL_CC) $(AISHELL_SANITIZERS) -fvisibility=hidden $(LDFLAGS) -o $@ $(AISHELL_SOURCES) tests/remote_admin_fault.c $(HOST_BNFC_ASAN) $(ADMIN_FAULT_FLAGS) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

.PHONY: test-remote-admin sanitize-remote-admin
test-remote-admin: build/aishell build/aishell-admin-fault catalog build/pkg-tests/native build/test-bin/cc
	$(TEST_ENV) python3 -B tests/test_remote_admin_local.py -v
	$(TEST_ENV) python3 -B tests/test_remote_uninstall_contract.py -v
	$(TEST_ENV) python3 -B tests/test_remote_owned.py -v
	AISHELL_TEST_PROGRAM='$(abspath build/aishell-admin-fault)' $(TEST_ENV) python3 -B tests/test_remote_admin_fault.py -v

$(HOST_BNFC)/%-asan.o: $(HOST_BNFC)/%.c $(HOST_BNFC)/Absyn.h $(HOST_BNFC)/Bison.h
	$(CC) $(HOST_BNFC_CFLAGS) $(AISHELL_SANITIZERS) -c $< -o $@

build/aishell-remote-asan: $(AISHELL_SOURCES) $(AISHELL_HEADERS) $(HOST_BNFC_ASAN) Makefile | build
	$(AISHELL_CC) $(AISHELL_SANITIZERS) -fvisibility=hidden $(LDFLAGS) -o $@ $(AISHELL_SOURCES) $(HOST_BNFC_ASAN) -ldl $(MCP_LDLIBS) $(ARGTABLE3_LDLIBS) $(LDLIBS)

sanitize-remote-admin: build/aishell-remote-asan build/aishell-admin-fault-asan catalog build/pkg-tests/native build/test-bin/cc
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 AISHELL_TEST_PROGRAM='$(abspath build/aishell-remote-asan)' $(TEST_ENV) python3 -B tests/test_remote_admin_local.py -v
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 AISHELL_TEST_PROGRAM='$(abspath build/aishell-remote-asan)' $(TEST_ENV) python3 -B tests/test_remote_uninstall_contract.py -v
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 AISHELL_TEST_PROGRAM='$(abspath build/aishell-remote-asan)' $(TEST_ENV) python3 -B tests/test_remote_owned.py -v
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 AISHELL_TEST_PROGRAM='$(abspath build/aishell-admin-fault-asan)' $(TEST_ENV) python3 -B tests/test_remote_admin_fault.py -v

# Native relay, recovered from accepted R2 source and adapted for libc portability.
.PHONY: test-mcp-relay sanitize-mcp-relay test-linux-portability
build/mcp-relay build/mcp-relay-asan: src/mcp_relay.c src/linux_portability.h Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(if $(findstring -asan,$@),$(AISHELL_SANITIZERS)) -o $@ $< $(LDLIBS)
build/test-mcp-relay-drain build/test-mcp-relay-drain-asan: tests/test_mcp_relay_drain.c src/mcp_relay.c src/linux_portability.h Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(if $(findstring -asan,$@),$(AISHELL_SANITIZERS)) -Wl,--wrap=poll -o $@ $< $(LDLIBS)
test-mcp-relay: build/mcp-relay build/test-mcp-relay-drain all
	./build/test-mcp-relay-drain
	$(TEST_ENV) python3 -B tests/test_mcp_relay.py -v
sanitize-mcp-relay: build/mcp-relay-asan build/test-mcp-relay-drain-asan build/aishell-asan all
	ASAN_OPTIONS=detect_leaks=1 ./build/test-mcp-relay-drain-asan
	ASAN_OPTIONS=detect_leaks=1 AISHELL_TEST_RELAY='$(abspath build/mcp-relay-asan)' AISHELL_TEST_PROGRAM='$(abspath build/aishell-asan)' $(TEST_ENV) python3 -B tests/test_mcp_relay.py -v
test-linux-portability: | build
	$(CC) -std=c17 -O2 -Wall -Wextra -Werror -Isrc tests/linux_portability_fault.c -Wl,--wrap=syscall -o build/linux-portability-fault
	./build/linux-portability-fault
