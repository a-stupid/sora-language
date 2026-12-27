CC      ?= gcc
AR      ?= ar
ARFLAGS ?= rcu
RANLIB  ?= ranlib

UNAME_S := $(shell uname -s 2>/dev/null || echo Windows)

CFLAGS  ?= -O2 -Wall
PLAT_CFLAGS =
PLAT_LIBS   = -lm
EXE         =

ifeq ($(UNAME_S),Linux)
	PLAT_CFLAGS = -DLUA_USE_POSIX -DLUA_USE_DLOPEN
	PLAT_LIBS   = -lm -Wl,-E -ldl
else ifeq ($(UNAME_S),Darwin)
	PLAT_CFLAGS = -DLUA_USE_MACOSX
	PLAT_LIBS   = -lm
else ifneq (,$(findstring MINGW,$(UNAME_S))$(findstring MSYS,$(UNAME_S))$(findstring CYGWIN,$(UNAME_S))$(findstring Windows,$(UNAME_S)))
	PLAT_CFLAGS =
	PLAT_LIBS   = -lm -static-libgcc
	EXE         = .exe
else
	PLAT_CFLAGS = -DLUA_USE_POSIX
	PLAT_LIBS   = -lm
endif

ALL_CFLAGS = $(CFLAGS) $(PLAT_CFLAGS) -I. -MMD -MP
AST_CFLAGS = $(CFLAGS) -Wextra -I. -MMD -MP

BUILD_DIR = build
BIN_DIR   = bin

# --- Subsystem sources ---

COMMON_SRC = \
	common/opcodes.c

AST_SRC = \
	ast/ast.c \
	ast/lexer.c \
	ast/parser.c

ANALYSIS_SRC = \
	analysis/typecheck.c

COMPILER_SRC = \
	compiler/compiler.c \
	compiler/codegen.c \
	compiler/bytecode_dump.c

VM_SRC = \
	vm/vm.c \
	vm/exec.c \
	vm/state.c \
	vm/api.c \
	vm/debug.c \
	vm/gc.c \
	vm/memory.c \
	vm/object.c \
	vm/string.c \
	vm/table.c \
	vm/function.c \
	vm/metamethod.c \
	vm/stream.c \
	vm/bytecode_load.c

STDLIB_SRC = \
	stdlib/auxlib.c \
	stdlib/init.c \
	stdlib/base.c \
	stdlib/string_lib.c \
	stdlib/table_lib.c \
	stdlib/math_lib.c \
	stdlib/io_lib.c \
	stdlib/os_lib.c \
	stdlib/debug_lib.c \
	stdlib/package_lib.c

EMBED_SRC = \
	embed/sora_embed.c

SORA_CLI_SRC   = cli/main.c
SORAC_CLI_SRC  = cli/compiler_main.c cli/disasm.c
AST_TEST_SRC   = tests/ast_test.c
EMBED_TEST_SRC = tests/embed_test.c

# --- Object files ---

COMMON_OBJ     = $(patsubst %.c,$(BUILD_DIR)/%.o,$(COMMON_SRC))
AST_OBJ        = $(patsubst %.c,$(BUILD_DIR)/%.o,$(AST_SRC))
ANALYSIS_OBJ   = $(patsubst %.c,$(BUILD_DIR)/%.o,$(ANALYSIS_SRC))
COMPILER_OBJ   = $(patsubst %.c,$(BUILD_DIR)/%.o,$(COMPILER_SRC))
VM_OBJ         = $(patsubst %.c,$(BUILD_DIR)/%.o,$(VM_SRC))
STDLIB_OBJ     = $(patsubst %.c,$(BUILD_DIR)/%.o,$(STDLIB_SRC))
EMBED_OBJ      = $(patsubst %.c,$(BUILD_DIR)/%.o,$(EMBED_SRC))
SORA_CLI_OBJ   = $(patsubst %.c,$(BUILD_DIR)/%.o,$(SORA_CLI_SRC))
SORAC_CLI_OBJ  = $(patsubst %.c,$(BUILD_DIR)/%.o,$(SORAC_CLI_SRC))
AST_TEST_OBJ   = $(patsubst %.c,$(BUILD_DIR)/%.o,$(AST_TEST_SRC))
EMBED_TEST_OBJ = $(patsubst %.c,$(BUILD_DIR)/%.o,$(EMBED_TEST_SRC))

LIB_ALL_OBJS = $(COMMON_OBJ) $(AST_OBJ) $(ANALYSIS_OBJ) $(COMPILER_OBJ) \
               $(VM_OBJ) $(STDLIB_OBJ) $(EMBED_OBJ)

ALL_OBJS = $(LIB_ALL_OBJS) $(SORA_CLI_OBJ) $(SORAC_CLI_OBJ) \
           $(AST_TEST_OBJ) $(EMBED_TEST_OBJ)
ALL_DEPS = $(ALL_OBJS:.o=.d)

# --- Libraries & executables ---

LIB_COMMON   = $(BUILD_DIR)/libsora_common.a
LIB_AST      = $(BUILD_DIR)/libsora_ast.a
LIB_ANALYSIS = $(BUILD_DIR)/libsora_analysis.a
LIB_COMPILER = $(BUILD_DIR)/libsora_compiler.a
LIB_VM       = $(BUILD_DIR)/libsora_vm.a
LIB_STDLIB   = $(BUILD_DIR)/libsora_stdlib.a
LIB_SORA     = $(BUILD_DIR)/libsora.a

CORE_LIBS = $(LIB_STDLIB) $(LIB_VM) $(LIB_COMPILER) $(LIB_ANALYSIS) $(LIB_AST) $(LIB_VM) $(LIB_COMMON)

SORA_BIN       = $(BIN_DIR)/sora$(EXE)
SORAC_BIN      = $(BIN_DIR)/sorac$(EXE)
AST_TEST_BIN   = $(BUILD_DIR)/ast_test$(EXE)
EMBED_TEST_BIN = $(BUILD_DIR)/embed_test$(EXE)

SORA_TESTS   = $(sort $(wildcard tests/*.sora))

.PHONY: all clean test

all: $(SORA_BIN) $(SORAC_BIN) $(LIB_SORA) $(LIB_AST) $(LIB_ANALYSIS)

$(BUILD_DIR)/ast/%.o: ast/%.c
	@mkdir -p $(dir $@)
	$(CC) $(AST_CFLAGS) -c $< -o $@

$(BUILD_DIR)/analysis/%.o: analysis/%.c
	@mkdir -p $(dir $@)
	$(CC) $(AST_CFLAGS) -c $< -o $@

$(BUILD_DIR)/embed/%.o: embed/%.c
	@mkdir -p $(dir $@)
	$(CC) $(AST_CFLAGS) -c $< -o $@

$(BUILD_DIR)/tests/%.o: tests/%.c
	@mkdir -p $(dir $@)
	$(CC) $(AST_CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -c $< -o $@

$(LIB_COMMON): $(COMMON_OBJ)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^
	$(RANLIB) $@

$(LIB_AST): $(AST_OBJ)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^
	$(RANLIB) $@

$(LIB_ANALYSIS): $(ANALYSIS_OBJ)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^
	$(RANLIB) $@

$(LIB_COMPILER): $(COMPILER_OBJ)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^
	$(RANLIB) $@

$(LIB_VM): $(VM_OBJ)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^
	$(RANLIB) $@

$(LIB_STDLIB): $(STDLIB_OBJ)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^
	$(RANLIB) $@

$(LIB_SORA): $(LIB_ALL_OBJS)
	@mkdir -p $(dir $@)
	$(AR) $(ARFLAGS) $@ $^
	$(RANLIB) $@

$(SORA_BIN): $(SORA_CLI_OBJ) $(LIB_STDLIB) $(LIB_VM) $(LIB_COMPILER) $(LIB_ANALYSIS) $(LIB_AST) $(LIB_COMMON)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $(SORA_CLI_OBJ) $(CORE_LIBS) $(PLAT_LIBS)

$(SORAC_BIN): $(SORAC_CLI_OBJ) $(LIB_ANALYSIS) $(LIB_AST) $(LIB_STDLIB) $(LIB_VM) $(LIB_COMPILER) $(LIB_COMMON)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $(SORAC_CLI_OBJ) $(CORE_LIBS) $(PLAT_LIBS)

$(AST_TEST_BIN): $(AST_TEST_OBJ) $(LIB_AST)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $(AST_TEST_OBJ) $(LIB_AST)

$(EMBED_TEST_BIN): $(EMBED_TEST_OBJ) $(LIB_SORA)
	@mkdir -p $(dir $@)
	$(CC) -o $@ $(EMBED_TEST_OBJ) $(LIB_SORA) $(PLAT_LIBS)

test: all $(AST_TEST_BIN) $(EMBED_TEST_BIN)
	$(AST_TEST_BIN)
	$(EMBED_TEST_BIN)
	@for t in $(SORA_TESTS); do \
		$(SORA_BIN) $$t || exit 1; \
	done
	@echo "All tests passed!"

clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR)

-include $(ALL_DEPS)
