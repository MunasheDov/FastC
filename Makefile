.PHONY: all fastc run-demo run-tetris export clean

CC    = clang
CLANG ?= clang

LIBS := -lX11 -lGL -lm -lpthread

UNRAVEL_SRCS := $(shell ls third_party/unravel/marshal_*.c | grep -vE '(test|demo|deprecated|old|generated|main|micro|orderd)') \
                third_party/unravel/marshal_generated_convert.c \
                third_party/unravel/marshal_generated_convert2.c \
                third_party/unravel/marshal_generated_access_api.c \
                third_party/unravel/marshal_code_gen_test.c \
                third_party/unravel/f_text.c
UNRAVEL_OBJS := $(patsubst third_party/unravel/%.c,build/unravel/%.o,$(UNRAVEL_SRCS))
UNRAVEL_LIB  := build/libunravel.a

BACKEND_SRC  ?= host/backend_x11_gl.c
HOST_SRCS    := host/main.c host/jit_host.c host/cmd_core.c host/probes.c host/audio.c host/guest.c mcp/main.c $(BACKEND_SRC)
HOST_INC     := -Ithird_party/unravel -Ithird_party/microui -Ithird_party/stb -Iinclude -Ihost -I$(HOME)/.local/include

# Build Unravel once quietly into a static library so host rebuilds are sub-second & warning-clean
build/unravel/%.o: third_party/unravel/%.c
	@mkdir -p build/unravel
	@$(CC) -O0 -w -Ithird_party/unravel -c $< -o $@

$(UNRAVEL_LIB): $(UNRAVEL_OBJS)
	@ar rcs $@ $^

# Single binary: host (`bin/fastc --app ...`), MCP proxy (`bin/fastc mcp ...`)
fastc: $(UNRAVEL_LIB)
	@mkdir -p bin
	$(CC) -O0 -Wall -Wextra -rdynamic -DUSE_LIBTCC_JIT $(HOST_INC) -o bin/fastc $(HOST_SRCS) third_party/microui/microui.c $(UNRAVEL_LIB) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl -lasound

all: fastc

run-demo: fastc
	./bin/fastc --app apps/demo

run-tetris: fastc
	./bin/fastc --app apps/tetris

# Standalone export: link the app directly (no libtcc/IPC/agent code).
# Usage: make export APP=tetris   ->   bin/tetris-standalone
APP ?= demo
export:
	@mkdir -p bin
	$(CC) -O0 -Wall -Wextra $(HOST_INC) -Iapps/$(APP) -o bin/$(APP)-standalone export/main.c apps/$(APP)/app.c host/backend_x11_gl.c host/jit_host.c host/cmd_core.c host/probes.c host/audio.c host/guest.c third_party/microui/microui.c $(UNRAVEL_LIB) $(LIBS) -ldl -lasound

clean:
	rm -rf build bin
