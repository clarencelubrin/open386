# open386 — build system (GNU make >= 4.0)
# Recipes use '>' instead of a leading tab so the file survives editors that expand tabs.
.RECIPEPREFIX := >

CC      ?= gcc
CSTD    := -std=c11
WARN    := -Wall -Wextra -Wpedantic -Werror -Wno-unused-parameter   # unused-parameter allowed while bodies are stubs (M0)
# -flto lets the compiler inline the small helpers that live in other files, most of the emulator's speed
# comes from that. The price is a slower link, paid by every test binary too. `make OPT="-O0 -g"` for debugging.
OPT     ?= -O3 -flto=auto -g
CFLAGS  += $(CSTD) $(WARN) $(OPT) -Isrc -D_POSIX_C_SOURCE=200809L
LDFLAGS +=
LDLIBS  += -lm

# SDL2 front end (src/ui/display_sdl.c): on when sdl2-config is installed, `make SDL=0` turns it off.
# Run `make clean` when switching, objects are not rebuilt when only the flags change.
SDL ?= $(if $(shell command -v sdl2-config 2>/dev/null),1,0)
ifeq ($(SDL),1)
CFLAGS  += -Dopen386_WITH_SDL $(shell sdl2-config --cflags)
ifeq ($(OS),Windows_NT)
# SDL goes inside the program, and -mwindows is left out so the program keeps its console
LDLIBS  += $(filter-out -mwindows,$(shell sdl2-config --static-libs))
else
LDLIBS  += $(shell sdl2-config --libs)
endif
endif

# Windows: one file that runs with no DLL beside it, and a console for the log and the usage text
# The compiler adds .exe to what it writes, the targets carry it too so make sees they are up to date
ifeq ($(OS),Windows_NT)
LDLIBS  += -static -mconsole
EXE     := .exe
else
EXE     :=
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
TARGET   := $(BIN_DIR)/open386$(EXE)

TEST_SRCS := $(wildcard tests/unit/test_*.c)
TEST_BINS := $(patsubst tests/unit/%.c,$(BIN_DIR)/tests/%$(EXE),$(TEST_SRCS))

ASM_SRCS := $(wildcard tests/asm/*/*.asm)
ASM_BINS := $(patsubst tests/asm/%.asm,$(BIN_DIR)/asm/%.bin,$(ASM_SRCS))

# Web build (Emscripten): `make web` writes a static site to bin/web, serve that folder with any web server.
# Needs emcc on PATH (`source ~/emsdk/emsdk_env.sh`). It keeps its own objects, the native build is not disturbed.
EMCC        ?= emcc
WEB_OPT     ?= -O3 -flto
WEB_DIR     := $(BIN_DIR)/web
WEB_OBJ_DIR := $(OBJ_DIR)/web
WEB_OBJS    := $(patsubst src/%.c,$(WEB_OBJ_DIR)/%.o,$(SRCS) src/main.c)
# Wanted both when compiling and when linking: setjmp/longjmp done by the wasm engine itself
WEB_FLAGS   := -sSUPPORT_LONGJMP=wasm
WEB_CFLAGS  := $(CSTD) $(WARN) $(WEB_OPT) -Isrc -D_POSIX_C_SOURCE=200809L -Dopen386_WEB_SUPPORT $(WEB_FLAGS)
# Guest RAM is one large allocation, so the heap must be able to grow. main is started by the page, not on load.
# The emulator is loaded by web/js/worker.js, on a thread of its own, never by the page itself.
WEB_LDFLAGS := $(WEB_OPT) $(WEB_FLAGS) -sALLOW_MEMORY_GROWTH -sINVOKE_RUN=0 -sENVIRONMENT=worker \
               -sEXPORTED_RUNTIME_METHODS=callMain,FS,ccall --js-library web/js/library.js

.PHONY: all test clean tests dirs web windows windows-test

all: $(TARGET) tests

tests: $(TEST_BINS)

$(TARGET): $(MAIN_OBJ) $(LIB_OBJS) | dirs
> $(CC) $(OPT) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(OBJ_DIR)/%.o: src/%.c | dirs
> @mkdir -p $(dir $@)
> $(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BIN_DIR)/tests/%$(EXE): tests/unit/%.c $(wildcard tests/unit/*.h) $(LIB_OBJS) | dirs
> @mkdir -p $(dir $@)
> $(CC) $(CFLAGS) -Itests/unit -o $@ $< $(LIB_OBJS) $(LDLIBS)

$(BIN_DIR)/asm/%.bin: tests/asm/%.asm tests/asm/harness.inc
> @mkdir -p $(dir $@)
> nasm -f bin -Itests/asm/ -o $@ $<

$(BIN_DIR)/run_asm$(EXE): tests/asm/run_asm.c tests/asm/asm_fixture.h $(LIB_OBJS)
> $(CC) $(CFLAGS) -o $@ $< $(LIB_OBJS) $(LDLIBS)

test: tests
> @set -e; for t in $(TEST_BINS); do echo "== $$t"; $$t; done

test-asm: $(BIN_DIR)/run_asm$(EXE) $(ASM_BINS)
> @set -e; for t in $(ASM_BINS); do echo "== $$t"; $(BIN_DIR)/run_asm$(EXE) $$t; done

# The page, copied as it is. The emulator (open386.js, open386.wasm) is written to js/, next to the worker that loads it.
WEB_PAGE    := index.html css/style.css js/app.js js/worker.js

web: $(WEB_DIR)/js/open386.js $(addprefix $(WEB_DIR)/,$(WEB_PAGE))

$(WEB_OBJ_DIR)/%.o: src/%.c
> @mkdir -p $(dir $@)
> $(EMCC) $(WEB_CFLAGS) -MMD -MP -c -o $@ $<

$(WEB_DIR)/js/open386.js: $(WEB_OBJS) web/js/library.js
> @mkdir -p $(dir $@)
> $(EMCC) $(WEB_LDFLAGS) -o $@ $(WEB_OBJS)

$(addprefix $(WEB_DIR)/,$(WEB_PAGE)): $(WEB_DIR)/%: web/%
> @mkdir -p $(dir $@)
> cp $< $@

# Windows build started from WSL: `make windows` leaves bin/open386.exe here, `make windows-test` runs the tests there.
# A Linux make cannot write a Windows program, so the sources are copied to a folder of the MSYS2 installed
# on the Windows side and its own make builds them there. That folder keeps its objects between runs.
# Needs MSYS2 with make, gcc and SDL2 of its UCRT64 environment. File times are kept, so only what changed is rebuilt.
WIN_MSYS  ?= /mnt/c/msys64
WIN_NAME  ?= open386-build
WIN_DIR   := $(WIN_MSYS)/home/$(WIN_NAME)
WIN_FILES := Makefile src tests web
# Started from the C: drive, a Windows program cannot have a WSL folder as its current one
WIN_RUN    = cd $(WIN_MSYS) && ./usr/bin/bash.exe -lc 'export MSYSTEM=UCRT64; source /etc/profile; cd /home/$(WIN_NAME) && $(1)'

windows: | dirs
> @test -x $(WIN_MSYS)/usr/bin/bash.exe || { echo "make windows: no MSYS2 at $(WIN_MSYS), set WIN_MSYS"; exit 1; }
> @mkdir -p $(WIN_DIR)
> @cd $(WIN_DIR) && rm -rf $(WIN_FILES)
> @tar -c $(WIN_FILES) | tar -x -C $(WIN_DIR)
> @$(call WIN_RUN,make -j8 bin/open386.exe)
> @cp $(WIN_DIR)/bin/open386.exe $(BIN_DIR)/open386.exe
> @echo "built $(BIN_DIR)/open386.exe"

windows-test: windows
> @$(call WIN_RUN,make -j8 tests && make test)

dirs:
> @mkdir -p $(BIN_DIR) $(OBJ_DIR)

clean:
> rm -rf $(BIN_DIR) $(OBJ_DIR)

-include $(LIB_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) $(WEB_OBJS:.o=.d)
