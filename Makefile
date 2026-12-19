.PHONY: all fastc prof-dump build-tests test test-all test-ui test-scratch test-treemap test-decisions test-render test-prof test-recovery test-project test-plugins test-modules lint gate run-demo run-tetris export export-win wasm clean

CC    = clang
CLANG ?= clang

LIBS := -lX11 -lGL -lm -lpthread $(shell pkg-config --libs freetype2)
FT_CFLAGS := -DUSE_FREETYPE $(shell pkg-config --cflags freetype2)

UNRAVEL_SRCS := $(shell ls third_party/unravel/marshal_*.c | grep -vE '(test|demo|deprecated|old|generated|main|micro|orderd)') \
                third_party/unravel/marshal_generated_convert.c \
                third_party/unravel/marshal_generated_convert2.c \
                third_party/unravel/marshal_generated_access_api.c \
                third_party/unravel/marshal_code_gen_test.c \
                third_party/unravel/f_text.c
UNRAVEL_OBJS := $(patsubst third_party/unravel/%.c,build/unravel/%.o,$(UNRAVEL_SRCS))
UNRAVEL_LIB  := build/libunravel.a

KERNEL_CFLAGS := -O2 -ffunction-sections -fdata-sections -fsanitize=array-bounds,object-size -fsanitize-trap=array-bounds,object-size -Wall -Wextra -Werror=format -MMD -MP
KERNEL_OBJS   := build/text_ops.o build/treemap_ops.o
CODEC_OBJ     := build/audio_codecs.o
CODEC_OPT_OBJ := build/audio_codecs_opt.o

BACKEND_SRC  ?= host/backend_x11_gl.c
HOST_INC     := -Ithird_party -Ithird_party/unravel -Ithird_party/stb -Iinclude -Ihost -I$(HOME)/.local/include $(FT_CFLAGS)
BASE_CFLAGS  := -O0 -Wall -Wextra -Werror=format -MMD -MP $(HOST_INC)
FASTC_CFLAGS := $(BASE_CFLAGS) -DUSE_LIBTCC_JIT -DFASTC_TCC_DIR='"$(HOME)/.local/lib/tcc"'

FASTC_SRCS := host/main.c host/os_linux.c host/scratch.c host/input.c host/jit_host.c host/cmd_core.c host/probes.c \
              host/audio.c host/media.c host/recorder.c host/guest.c host/fault_report.c host/handoff.c \
              host/stdio_transport.c host/ui.c host/prof.c $(BACKEND_SRC) host/modules.c \
              host/plugins.c host/launcher.c host/project.c host/config_ini.c host/project_store.c \
              host/git.c host/decisions.c host/lanes.c
FASTC_OBJS := $(patsubst %.c,build/.obj/fastc/%.o,$(FASTC_SRCS))

# Truly minimal standalone runtime: zero libtcc, zero supervisor/IPC, zero Unravel/Marshal, zero recorder/profiler.
EXPORT_CFLAGS    := -Os -DFASTC_STANDALONE -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables -Wall -Wextra -Werror=format -MMD -MP $(HOST_INC)
EXPORT_HOST_SRCS := host/os_linux.c host/input.c host/ui.c host/audio.c $(BACKEND_SRC)
EXPORT_HOST_OBJS := $(patsubst %.c,build/.obj/export_host/%.o,$(EXPORT_HOST_SRCS))
EXPORT_MEDIA_OBJS := $(if $(filter musicplayer,$(APP))$(EXPORT_MEDIA),build/.obj/export_host/host/media.o $(CODEC_OPT_OBJ),)

# Build Unravel once quietly into a static library so host rebuilds are sub-second & warning-clean
build/unravel/%.o: third_party/unravel/%.c
	@mkdir -p build/unravel
	@$(CC) -O0 -w -Ithird_party/unravel -c $< -o $@

$(UNRAVEL_LIB): $(UNRAVEL_OBJS)
	@ar rcs $@ $^

build/text_ops.o: host/text_ops.c
	@mkdir -p build
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

build/treemap_ops.o: host/treemap_ops.c
	@mkdir -p build
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c $< -o $@

$(CODEC_OBJ): third_party/audio/codecs_impl.c
	@mkdir -p build
	$(CC) -O2 -w -ffunction-sections -fdata-sections -Iinclude -Ithird_party/audio -c $< -o $@

$(CODEC_OPT_OBJ): third_party/audio/codecs_impl.c
	@mkdir -p build
	$(CC) -Os -w -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables -Iinclude -Ithird_party/audio -c $< -o $@

build/.obj/fastc/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(FASTC_CFLAGS) -c $< -o $@

build/.obj/plain/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) -c $< -o $@

build/.obj/export_host/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(EXPORT_CFLAGS) -c $< -o $@

build/.obj/opt/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra -Werror=format -MMD -MP $(HOST_INC) -c $< -o $@

# Single binary: host (`bin/fastc --app ...`), control client (`bin/fastc ctl ...`)
bin/fastc: $(FASTC_OBJS) $(KERNEL_OBJS) $(CODEC_OBJ) $(UNRAVEL_LIB)
	@mkdir -p bin
	$(CC) -rdynamic -o $@ $(FASTC_OBJS) $(KERNEL_OBJS) $(CODEC_OBJ) -Wl,--no-as-needed -latomic $(UNRAVEL_LIB) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl -lasound

fastc: bin/fastc

all: bin/fastc bin/prof_dump

bin/prof_dump: build/.obj/opt/tools/prof_dump.o build/.obj/opt/host/os_linux.o
	@mkdir -p bin
	$(CC) -O2 -o $@ $^ -ldl -lpthread

prof-dump: bin/prof_dump

build/prof-test: build/.obj/plain/tests/prof_test.o build/.obj/plain/host/prof.o build/.obj/plain/host/os_linux.o
	@mkdir -p build
	$(CC) -o $@ $^ -ldl -lpthread

test-prof: bin/prof_dump build/prof-test
	./build/prof-test ./bin/prof_dump

build/module-probe: build/.obj/plain/tools/module_probe.o build/.obj/plain/host/ui.o build/.obj/plain/host/os_linux.o
	@mkdir -p build
	$(CC) -rdynamic -o $@ $^ $(HOME)/.local/lib/libtcc.a -Wl,--no-as-needed -latomic -ldl -lm -lpthread

test-modules: build/module-probe
	./build/module-probe
	FASTC_PROBE_DEMO=1 timeout 10 ./build/module-probe
	FASTC_PROBE_DEMO=1 FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o timeout 10 ./build/module-probe --bounds
	FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o ./build/module-probe --bounds
	@FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o FASTC_PROBE_FAULT=stack ./build/module-probe --bounds; result=$$?; test $$result -eq 75
	@FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o FASTC_PROBE_FAULT=state ./build/module-probe --bounds; result=$$?; test $$result -eq 75

build/recovery-fault-test: build/.obj/plain/tests/recovery_fault_test.o build/.obj/plain/host/os_linux.o
	@mkdir -p build
	$(CC) -o $@ $^ $(HOME)/.local/lib/libtcc.a -ldl -lm -lpthread

test-recovery: bin/fastc build/recovery-fault-test
	./build/recovery-fault-test
	python3 tests/recovery_test.py

test-project: bin/fastc
	python3 tests/project_test.py

test-plugins: bin/fastc
	python3 tests/multi_plugin_test.py

build/.obj/render/tests/guest_render_test.o: tests/guest_render_test.c
	@mkdir -p $(dir $@)
	$(CC) $(BASE_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

build/guest-render-test: build/.obj/render/tests/guest_render_test.o build/.obj/plain/host/scratch.o build/.obj/plain/host/prof.o build/.obj/plain/host/os_linux.o
	@mkdir -p build
	$(CC) -Wl,--gc-sections -o $@ $^ -ldl -lm -lpthread

test-render: build/guest-render-test
	./build/guest-render-test

build/scratch-test: build/.obj/plain/tests/scratch_test.o build/.obj/plain/host/scratch.o build/.obj/plain/host/os_linux.o
	@mkdir -p build
	$(CC) -o $@ $^ -ldl -lpthread

test-scratch: build/scratch-test
	./build/scratch-test

build/ui-test: build/.obj/plain/tests/ui_test.o build/.obj/plain/host/ui.o build/.obj/plain/host/os_linux.o
	@mkdir -p build
	$(CC) -o $@ $^ -ldl -lm -lpthread

test-ui: build/ui-test
	./build/ui-test

build/treemap-test: build/.obj/plain/tests/treemap_test.o build/.obj/plain/host/os_linux.o
	@mkdir -p build
	$(CC) -o $@ $^ -ldl -lm -lpthread

test-treemap: build/treemap-test
	./build/treemap-test

build/decisions-test: build/.obj/plain/tests/decisions_test.o build/.obj/plain/host/decisions.o build/.obj/plain/host/scratch.o build/.obj/plain/host/os_linux.o build/.obj/plain/host/prof.o
	@mkdir -p build
	$(CC) -o $@ $^ -ldl -lpthread

test-decisions: build/decisions-test
	./build/decisions-test .

lint:
	python3 scripts/style_check.py

gate: bin/fastc bin/prof_dump
	python3 scripts/verify_gates.py

# Standalone export: link the app directly (no libtcc/IPC/supervisor/Unravel/agent code).
# Usage: make export APP=tetris   ->   bin/tetris-standalone
APP ?= demo
EXPORT_ICON_FLAG := $(if $(wildcard apps/$(APP)/icon_x11.h),-DFASTC_HAS_APP_ICON,)
build/.obj/export/$(APP)/main.o: export/main.c $(wildcard apps/$(APP)/icon_x11.h)
	@mkdir -p $(dir $@)
	$(CC) $(EXPORT_CFLAGS) $(EXPORT_ICON_FLAG) -Iapps/$(APP) -c $< -o $@

build/.obj/export/$(APP)/guest_adapter.o: export/guest_adapter.c
	@mkdir -p $(dir $@)
	$(CC) $(EXPORT_CFLAGS) -Iapps/$(APP) -c $< -o $@

build/.obj/export/$(APP)/app.o: apps/$(APP)/app.c
	@mkdir -p $(dir $@)
	$(CC) $(EXPORT_CFLAGS) -Iapps/$(APP) -c $< -o $@

bin/$(APP)-standalone: build/.obj/export/$(APP)/main.o build/.obj/export/$(APP)/guest_adapter.o build/.obj/export/$(APP)/app.o $(EXPORT_HOST_OBJS) $(EXPORT_MEDIA_OBJS) $(KERNEL_OBJS)
	@mkdir -p bin
	$(CC) -Wl,--gc-sections -s -o $@ $^ $(LIBS) -ldl -lasound

export: bin/$(APP)-standalone

# Native Windows standalone cross-build (zero external DLLs; copy .exe straight to Windows):
#   make export-win APP=musicplayer   ->   bin/musicplayer.exe
WIN_CC          ?= x86_64-w64-mingw32-gcc
WIN_WINDRES     ?= x86_64-w64-mingw32-windres
WIN_MEDIA_ON    := $(if $(filter musicplayer,$(APP))$(EXPORT_MEDIA),1,)
WIN_ICON_RES    := $(if $(wildcard apps/$(APP)/icon.rc),build/.obj/export_win/$(APP)/icon.res,)
WIN_CFLAGS      := -Os -flto -D_WIN32_WINNT=0x0601 -DFASTC_STANDALONE $(if $(WIN_MEDIA_ON),-DFASTC_EXPORT_MEDIA,) -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables -Wall -Wextra -Werror=format -Wno-format-zero-length -MMD -MP -Ithird_party -Ithird_party/unravel -Ithird_party/stb -Iinclude -Ihost
WIN_HOST_SRCS   := host/os_win32.c host/input.c host/ui.c host/audio.c host/backend_win32_d3d11.c
WIN_HOST_OBJS   := $(patsubst %.c,build/.obj/export_win/%.o,$(WIN_HOST_SRCS))
WIN_MEDIA_OBJS  := $(if $(WIN_MEDIA_ON),build/.obj/export_win/host/media.o build/audio_codecs_win.o,)
WIN_LIBS        := -ld3d11 -ldxgi -lgdi32 -luser32 -lshell32 -lole32 -lm

build/.obj/export_win/%.o: %.c
	@mkdir -p $(dir $@)
	$(WIN_CC) $(WIN_CFLAGS) -c $< -o $@

build/audio_codecs_win.o: third_party/audio/codecs_impl.c
	@mkdir -p build
	$(WIN_CC) -Os -flto -w -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables -Iinclude -Ithird_party/audio -c $< -o $@

build/.obj/export_win/$(APP)/main.o: export/main.c
	@mkdir -p $(dir $@)
	$(WIN_CC) $(WIN_CFLAGS) -Iapps/$(APP) -c $< -o $@

build/.obj/export_win/$(APP)/guest_adapter.o: export/guest_adapter.c
	@mkdir -p $(dir $@)
	$(WIN_CC) $(WIN_CFLAGS) -Iapps/$(APP) -c $< -o $@

build/.obj/export_win/$(APP)/app.o: apps/$(APP)/app.c
	@mkdir -p $(dir $@)
	$(WIN_CC) $(WIN_CFLAGS) -Iapps/$(APP) -c $< -o $@

build/.obj/export_win/$(APP)/icon.res: apps/$(APP)/icon.rc $(wildcard apps/$(APP)/icon.ico)
	@mkdir -p $(dir $@)
	$(WIN_WINDRES) -I apps/$(APP) -O coff -i $< -o $@

bin/$(APP).exe: build/.obj/export_win/$(APP)/main.o build/.obj/export_win/$(APP)/guest_adapter.o build/.obj/export_win/$(APP)/app.o $(WIN_HOST_OBJS) $(WIN_MEDIA_OBJS) $(WIN_ICON_RES)
	@mkdir -p bin
	$(WIN_CC) -Os -flto -mwindows -Wl,--gc-sections -s -static-libgcc -o $@ $^ $(WIN_LIBS)

export-win: bin/$(APP).exe

build-tests: bin/fastc bin/prof_dump bin/$(APP)-standalone build/ui-test build/scratch-test build/treemap-test build/decisions-test build/guest-render-test build/prof-test build/module-probe build/recovery-fault-test

test-all:
	python3 scripts/run_tests.py

test: test-all

run-demo: bin/fastc
	./bin/fastc --app apps/demo

run-tetris: bin/fastc
	./bin/fastc --app apps/tetris

run-musicplayer: bin/fastc
	./bin/fastc --app apps/musicplayer

test-musicplayer: bin/fastc
	python3 tests/musicplayer_test.py

# Freestanding WASM export (clang wasm32, no emscripten/wasi sysroot):
#   make wasm APP=tetris   ->   bin/<app>.wasm (+ export/wasm_host.js to run)
WASM_CC ?= clang
wasm:
	@mkdir -p bin
	$(WASM_CC) --target=wasm32 -nostdlib -ffreestanding -fno-builtin -O2 -Wall \
	  -Iexport/wasm-shim -Iinclude -Ihost -Ithird_party/unravel -Ithird_party/stb -Iapps/$(APP) \
	  -Wl,--no-entry -Wl,--export=fastc_init -Wl,--export=fastc_frame \
	  -Wl,--export=fastc_state_size -Wl,--export=fastc_shutdown \
	  -Wl,--export=fastc_inject_key -Wl,--export=fastc_inject_mouse \
	  -Wl,--export=fastc_inject_text -Wl,--export=fastc_inject_wheel -Wl,--export=fastc_resize \
	  -Wl,--export=memory -Wl,--allow-undefined \
	  -o bin/$(APP).wasm export/wasm_main.c export/backend_wasm.c export/freestanding.c export/wasm-shim.c \
	     apps/$(APP)/app.c export/guest_adapter.c host/ui.c host/text_ops.c host/treemap_ops.c

clean:
	rm -rf build bin

ALL_DEPS := $(shell find build -name '*.d' 2>/dev/null)
-include $(ALL_DEPS)
