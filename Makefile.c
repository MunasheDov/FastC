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
COMMON_SRCS  := vendor/c_deps/microui.c src_c/sysinfo.c $(UNRAVEL_SRCS)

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
platform:
	$(GCC) -O0 -rdynamic -DUSE_LIBTCC_JIT -Ivendor/unravel -Ivendor/c_deps -Isdk -I$(HOME)/.local/include -o live_platform platform/platform.c vendor/c_deps/microui.c $(UNRAVEL_SRCS) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl

# Platform binary linked with InfoApp's optional native sysinfo extension
platform-infoapp:
	$(GCC) -O0 -rdynamic -DUSE_LIBTCC_JIT -Ivendor/unravel -Ivendor/c_deps -Isdk -Iapps/infoapp -I$(HOME)/.local/include -o live_platform_infoapp platform/platform.c vendor/c_deps/microui.c apps/infoapp/sysinfo_ext.c apps/infoapp/sysinfo.c $(UNRAVEL_SRCS) $(HOME)/.local/lib/libtcc.a $(LIBS) -ldl

# Tiny portable UDP control client (compiles in ~5 ms with tcc)
ctl:
	$(TCC) -o ctl tools/ctl.c

run-infoapp: platform-infoapp ctl
	./live_platform_infoapp --app apps/infoapp

run-demo: platform ctl
	./live_platform --app apps/demo

clean:
	rm -f infoapp_tcc infoapp_gcc infoapp_clang infoapp_jit live_platform live_platform_infoapp ctl
