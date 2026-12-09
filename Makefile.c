.PHONY: tcc gcc clang jit run-jit clean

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

clean:
	rm -f infoapp_tcc infoapp_gcc infoapp_clang infoapp_jit
