.PHONY: tcc gcc clang jit run-jit platform platform-infoapp ctl run-infoapp run-demo clean

TCC   ?= $(HOME)/.local/bin/tcc
GCC   ?= gcc
CLANG ?= clang

INC := -Ivendor/unravel -Ivendor/c_deps -Isrc_c
LIBS := -lX11 -lGL -lm -lpthread

UNRAVEL_SRCS := $(shell ls vendor/unravel/marshal_*.c | grep -vE '(test|demo|deprecated|old|generated|main|micro|orderd)') \
                vendor/unravel/marshal_generated_convert.c \
                vendor/unravel/marshal_generated_convert2.c \
                vendor/unravel/marshal_generated_access_api.c \
                vendor/unravel/marshal_code_gen_test.c \
                vendor/unravel/f_text.c
UNRAVEL_OBJS := $(patsubst vendor/unravel/%.c,build/unravel/%.o,$(UNRAVEL_SRCS))
UNRAVEL_LIB  := build/libunravel.a

COMMON_SRCS  := vendor/c_deps/microui.c src_c/sysinfo.c $(UNRAVEL_SRCS)

BACKEND_SRC   ?= platform/backend_x11_gl.c
PLATFORM_SRCS := platform/platform.c platform/jit_host.c platform/ctl_server.c $(BACKEND_SRC)
PLATFORM_INC  := -Ivendor/unravel -Ivendor/c_deps -Isdk -Iplatform -I$(HOME)/.local/include

# Build Unravel once quietly into a static library so platform rebuilds are sub-second & warning-clean
build/unravel/%.o: vendor/unravel/%.c
	@mkdir -p build/unravel
	@$(GCC) -O0 -w -Ivendor/unravel -c $< -o $@

$(UNRAVEL_LIB): $(UNRAVEL_OBJS)
	@ar rcs $@ $^

tcc:
	$(TCC) $(INC) -o infoapp_tcc src_c/host.c src_c/app.c $(COMMON_SRCS) $(LIBS)

gcc:
	$(GCC) -O0 $(INC) -o infoapp_gcc src_c/host.c src_c/app.c $(COMMON_SRCS) $(LIBS)

clang:
	$(CLANG) -O0 $(INC) -o infoapp_clang src_c/host.c src_c/app.c $(COMMON_SRCS) $(LIBS)

# Host embeds libtcc and compiles src_c/app.c straight into executable memory at runtime!
jit:
	$(GCC) -O0 -rdynamic -DUSE_LIBTCC_JIT $(INC) -I$(HOME)/.local/include -o infoapp_jit src_c/host.c $(COMMON_SRCS) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl -lpthread

run-jit: jit
	./infoapp_jit

# Reusable app-agnostic platform runtime (zero InfoApp coupling!)
platform: $(UNRAVEL_LIB)
	$(GCC) -O0 -Wall -Wextra -rdynamic -DUSE_LIBTCC_JIT $(PLATFORM_INC) -o live_platform $(PLATFORM_SRCS) vendor/c_deps/microui.c $(UNRAVEL_LIB) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl

# Platform binary linked with InfoApp's optional native sysinfo extension
platform-infoapp: $(UNRAVEL_LIB)
	$(GCC) -O0 -Wall -Wextra -rdynamic -DUSE_LIBTCC_JIT $(PLATFORM_INC) -Iapps/infoapp -o live_platform_infoapp $(PLATFORM_SRCS) vendor/c_deps/microui.c apps/infoapp/sysinfo_ext.c apps/infoapp/sysinfo.c $(UNRAVEL_LIB) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl

# Tiny portable UDP control client (compiles in ~5 ms with tcc)
ctl:
	$(TCC) -o ctl tools/ctl.c

run-infoapp: platform-infoapp ctl
	./live_platform_infoapp --app apps/infoapp

run-demo: platform ctl
	./live_platform --app apps/demo

clean:
	rm -rf build infoapp_tcc infoapp_gcc infoapp_clang infoapp_jit live_platform live_platform_infoapp ctl
