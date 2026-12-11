.PHONY: all platform ctl run-demo clean

TCC   ?= $(HOME)/.local/bin/tcc
GCC   ?= gcc
CLANG ?= clang

LIBS := -lX11 -lGL -lm -lpthread

UNRAVEL_SRCS := $(shell ls vendor/unravel/marshal_*.c | grep -vE '(test|demo|deprecated|old|generated|main|micro|orderd)') \
                vendor/unravel/marshal_generated_convert.c \
                vendor/unravel/marshal_generated_convert2.c \
                vendor/unravel/marshal_generated_access_api.c \
                vendor/unravel/marshal_code_gen_test.c \
                vendor/unravel/f_text.c
UNRAVEL_OBJS := $(patsubst vendor/unravel/%.c,build/unravel/%.o,$(UNRAVEL_SRCS))
UNRAVEL_LIB  := build/libunravel.a

BACKEND_SRC   ?= platform/backend_x11_gl.c
PLATFORM_SRCS := platform/platform.c platform/jit_host.c platform/ctl_server.c $(BACKEND_SRC)
PLATFORM_INC  := -Ivendor/unravel -Ivendor/c_deps -Isdk -Iplatform -I$(HOME)/.local/include

# Build Unravel once quietly into a static library so platform rebuilds are sub-second & warning-clean
build/unravel/%.o: vendor/unravel/%.c
	@mkdir -p build/unravel
	@$(GCC) -O0 -w -Ivendor/unravel -c $< -o $@

$(UNRAVEL_LIB): $(UNRAVEL_OBJS)
	@ar rcs $@ $^

# Reusable app-agnostic platform runtime (libtcc JIT, -b bounds, Marshal migration)
platform: $(UNRAVEL_LIB)
	$(GCC) -O0 -Wall -Wextra -rdynamic -DUSE_LIBTCC_JIT $(PLATFORM_INC) -o live_platform $(PLATFORM_SRCS) vendor/c_deps/microui.c $(UNRAVEL_LIB) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl

# Tiny portable UDP control client (compiles in ~5 ms with tcc)
ctl:
	$(TCC) -o ctl tools/ctl.c

all: platform ctl

run-demo: platform ctl
	./live_platform --app apps/demo

clean:
	rm -rf build live_platform ctl
