.PHONY: all fastc prof-dump test-prof gate run-demo run-tetris export wasm clean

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
KERNEL_CFLAGS := -O2 -fsanitize=array-bounds,object-size -fsanitize-trap=array-bounds,object-size -Wall -Wextra -Werror=format
KERNEL_OBJS  := build/text_ops.o build/treemap_ops.o

BACKEND_SRC  ?= host/backend_x11_gl.c
HOST_SRCS    := host/main.c host/os_linux.c host/jit_host.c host/cmd_core.c host/probes.c host/audio.c host/recorder.c host/guest.c host/stdio_transport.c host/ui.c host/prof.c $(BACKEND_SRC)
HOST_INC     := -Ithird_party -Ithird_party/unravel -Ithird_party/stb -Iinclude -Ihost -I$(HOME)/.local/include $(FT_CFLAGS)

# Build Unravel once quietly into a static library so host rebuilds are sub-second & warning-clean
build/unravel/%.o: third_party/unravel/%.c
	@mkdir -p build/unravel
	@$(CC) -O0 -w -Ithird_party/unravel -c $< -o $@

$(UNRAVEL_LIB): $(UNRAVEL_OBJS)
	@ar rcs $@ $^

build/text_ops.o: host/text_ops.c include/fastc_text.h
	@mkdir -p build
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c host/text_ops.c -o $@

build/treemap_ops.o: host/treemap_ops.c include/treemap.h
	@mkdir -p build
	$(CC) $(KERNEL_CFLAGS) -Iinclude -c host/treemap_ops.c -o $@

# Single binary: host (`bin/fastc --app ...`), MCP proxy (`bin/fastc mcp ...`)
fastc: $(UNRAVEL_LIB) $(KERNEL_OBJS)
	@mkdir -p bin
	$(CC) -O0 -Wall -Wextra -Werror=format -rdynamic -DUSE_LIBTCC_JIT -DFASTC_TCC_DIR='"$(HOME)/.local/lib/tcc"' $(HOST_INC) -o bin/fastc $(HOST_SRCS) $(KERNEL_OBJS) host/modules.c host/plugins.c host/launcher.c host/project.c host/config_ini.c host/project_store.c host/git.c host/decisions.c host/lanes.c -Wl,--no-as-needed -latomic $(UNRAVEL_LIB) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl -lasound

all: fastc prof-dump

prof-dump:
	@mkdir -p bin
	$(CC) -O2 -Wall -Wextra -Werror=format -Iinclude -Ihost -Ithird_party tools/prof_dump.c host/os_linux.c -ldl -lpthread -o bin/prof_dump

test-prof: prof-dump
	@mkdir -p build
	$(CC) -O0 -Wall -Wextra -Werror=format -Ithird_party -Iinclude -Ihost tests/prof_test.c host/prof.c host/os_linux.c -ldl -lpthread -o build/prof-test
	./build/prof-test ./bin/prof_dump

.PHONY: test-modules
test-modules:
	@mkdir -p build
	$(CC) -Wall -Wextra -Werror=format -rdynamic $(HOST_INC) tools/module_probe.c host/ui.c host/os_linux.c $(HOME)/.local/lib/libtcc.a -Wl,--no-as-needed -latomic -ldl -lm -lpthread -o build/module-probe
	./build/module-probe
	FASTC_PROBE_DEMO=1 timeout 10 ./build/module-probe
	FASTC_PROBE_DEMO=1 FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o timeout 10 ./build/module-probe --bounds
	FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o ./build/module-probe --bounds
	@FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o FASTC_PROBE_FAULT=stack ./build/module-probe --bounds; result=$$?; test $$result -eq 75
	@FASTC_BOUNDS_OBJECT=$(HOME)/.local/lib/tcc/bcheck.o FASTC_BACKTRACE_OBJECT=$(HOME)/.local/lib/tcc/bt-exe.o FASTC_PROBE_FAULT=state ./build/module-probe --bounds; result=$$?; test $$result -eq 75

.PHONY: test-recovery
test-recovery: fastc
	@mkdir -p build
	$(CC) -O0 -Wall -Wextra -Werror=format $(HOST_INC) tests/recovery_fault_test.c host/os_linux.c $(HOME)/.local/lib/libtcc.a -ldl -lm -lpthread -o build/recovery-fault-test
	./build/recovery-fault-test
	python3 tests/recovery_test.py

.PHONY: test-project test-plugins
test-project: fastc
	python3 tests/project_test.py

test-plugins: fastc
	python3 tests/multi_plugin_test.py

.PHONY: test-render
test-render:
	@mkdir -p build
	$(CC) -O0 -Wall -Wextra -Werror=format -ffunction-sections -fdata-sections $(HOST_INC) \
	  tests/guest_render_test.c host/prof.c host/os_linux.c \
	  -Wl,--gc-sections -ldl -lm -lpthread -o build/guest-render-test
	./build/guest-render-test

.PHONY: test-ui test-treemap test-decisions
test-ui:
	@mkdir -p build
	$(CC) -O0 -Wall -Wextra -Werror=format $(HOST_INC) tests/ui_test.c host/ui.c host/os_linux.c -ldl -lm -lpthread -o build/ui-test
	./build/ui-test

test-treemap:
	@mkdir -p build
	$(CC) -O0 -Wall -Wextra -Werror=format $(HOST_INC) tests/treemap_test.c host/os_linux.c -ldl -lm -lpthread -o build/treemap-test
	./build/treemap-test

test-decisions:
	@mkdir -p build
	$(CC) -O0 -Wall -Wextra -Werror=format $(HOST_INC) tests/decisions_test.c host/decisions.c host/os_linux.c host/prof.c -ldl -lpthread -o build/decisions-test
	./build/decisions-test .

lint:
	python3 scripts/style_check.py

gate: fastc prof-dump
	python3 scripts/verify_gates.py

run-demo: fastc
	./bin/fastc --app apps/demo

run-tetris: fastc
	./bin/fastc --app apps/tetris

# Standalone export: link the app directly (no libtcc/IPC/agent code).
# Usage: make export APP=tetris   ->   bin/tetris-standalone
APP ?= demo
export: $(KERNEL_OBJS)
	@mkdir -p bin
	$(CC) -O0 -Wall -Wextra -Werror=format $(HOST_INC) -Iapps/$(APP) -o bin/$(APP)-standalone export/main.c export/guest_adapter.c host/os_linux.c host/ui.c host/prof.c $(KERNEL_OBJS) host/stdio_transport.c apps/$(APP)/app.c host/backend_x11_gl.c host/jit_host.c host/cmd_core.c host/probes.c host/audio.c host/recorder.c host/guest.c $(UNRAVEL_LIB) $(LIBS) -ldl -lasound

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
