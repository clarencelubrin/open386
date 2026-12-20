# open386 — build system (GNU make >= 4.0)
# Recipes use '>' instead of a leading tab so the file survives editors that expand tabs.
.RECIPEPREFIX := >

CC      ?= gcc
CSTD    := -std=c11
WARN    := -Wall -Wextra -Wpedantic -Werror -Wno-unused-parameter   # unused-parameter allowed while bodies are stubs (M0)
OPT     ?= -O2 -g
CFLAGS  += $(CSTD) $(WARN) $(OPT) -Isrc -D_POSIX_C_SOURCE=200809L
LDFLAGS +=
LDLIBS  += -lm

# SDL2 front end (src/ui/display_sdl.c): on when sdl2-config is installed, `make SDL=0` turns it off.
# Run `make clean` when switching, objects are not rebuilt when only the flags change.
SDL ?= $(if $(shell command -v sdl2-config 2>/dev/null),1,0)
ifeq ($(SDL),1)
CFLAGS  += -Dopen386_WITH_SDL $(shell sdl2-config --cflags)
LDLIBS  += $(shell sdl2-config --libs)
endif

# Curses terminal front end (src/ui/display_term.c): on when ncursesw is installed, `make CURSES=0` turns it off.
CURSES ?= $(if $(shell command -v ncursesw6-config 2>/dev/null),1,0)
ifeq ($(CURSES),1)
CFLAGS  += -Dopen386_WITH_CURSES
LDLIBS  += $(shell ncursesw6-config --libs)
endif

BIN_DIR := bin
OBJ_DIR := obj

SRC_DIRS := src/util src/cpu src/mem src/io src/dev src/bios src/machine src/debugger src/ui
SRCS     := $(foreach d,$(SRC_DIRS),$(wildcard $(d)/*.c))
LIB_OBJS := $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SRCS))
MAIN_OBJ := $(OBJ_DIR)/main.o
TARGET   := $(BIN_DIR)/open386

TEST_SRCS := $(wildcard tests/unit/test_*.c)
TEST_BINS := $(patsubst tests/unit/%.c,$(BIN_DIR)/tests/%,$(TEST_SRCS))

ASM_SRCS := $(wildcard tests/asm/*/*.asm)
ASM_BINS := $(patsubst tests/asm/%.asm,$(BIN_DIR)/asm/%.bin,$(ASM_SRCS))

.PHONY: all test clean tests dirs

all: $(TARGET) tests

tests: $(TEST_BINS)

$(TARGET): $(MAIN_OBJ) $(LIB_OBJS) | dirs
> $(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(OBJ_DIR)/%.o: src/%.c | dirs
> @mkdir -p $(dir $@)
> $(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BIN_DIR)/tests/%: tests/unit/%.c $(wildcard tests/unit/*.h) $(LIB_OBJS) | dirs
> @mkdir -p $(dir $@)
> $(CC) $(CFLAGS) -Itests/unit -o $@ $< $(LIB_OBJS) $(LDLIBS)

$(BIN_DIR)/asm/%.bin: tests/asm/%.asm tests/asm/harness.inc
> @mkdir -p $(dir $@)
> nasm -f bin -Itests/asm/ -o $@ $<

$(BIN_DIR)/run_asm: tests/asm/run_asm.c tests/asm/asm_fixture.h $(LIB_OBJS)
> $(CC) $(CFLAGS) -o $@ $< $(LIB_OBJS) $(LDLIBS)

test: tests
> @set -e; for t in $(TEST_BINS); do echo "== $$t"; $$t; done

test-asm: $(BIN_DIR)/run_asm $(ASM_BINS)
> @set -e; for t in $(ASM_BINS); do echo "== $$t"; $(BIN_DIR)/run_asm $$t; done

dirs:
> @mkdir -p $(BIN_DIR) $(OBJ_DIR)

clean:
> rm -rf $(BIN_DIR) $(OBJ_DIR)

-include $(LIB_OBJS:.o=.d) $(MAIN_OBJ:.o=.d)
