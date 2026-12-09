#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <setjmp.h>
#include <ucontext.h>
#include <dlfcn.h>
#include <sys/stat.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/cursorfont.h>
#include <GL/gl.h>
#include <GL/glx.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include "app_api.h"
#include "atlas.inl"
#include "marshal.h"

#ifdef USE_LIBTCC_JIT
#include <libtcc.h>
#endif

/* Sysinfo functions linked in host */
extern void sysinfo_collect_static(SystemInfo *info);
extern void sysinfo_poll_cpu_fast(SystemInfo *info);
extern void sysinfo_poll_live(SystemInfo *info, double dt_seconds);
extern void sysinfo_free(SystemInfo *info);

#ifndef USE_LIBTCC_JIT
extern U64         app_state_size(void);
extern void        app_init(AppState *st, SystemInfo *info, mu_Context *ctx, const HostAPI *host);
extern void        app_reloaded(AppState *st, SystemInfo *info, mu_Context *ctx, const HostAPI *host);
extern FrameOutput app_step(AppState *st, SystemInfo *info, Arena *frame_arena, mu_Context *ctx, FrameInput input);
extern void        app_shutdown(AppState *st, SystemInfo *info);
#endif

/* ---- Font Atlas via stb_truetype (pixel-exact integer size) ---- */
#define FONT_ATLAS_W 512
#define FONT_ATLAS_H 512

typedef struct {
    unsigned char   *ttf_data;
    stbtt_bakedchar cdata[96];
    GLuint          tex;
    float           baked_px;
    float           ascent;
} BakedFont;

static BakedFont g_font_reg;
static BakedFont g_font_bold;
static GLuint    g_mu_atlas_tex;

static unsigned char *load_file_bytes(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (buf) fread(buf, 1, (size_t)sz, f);
    fclose(f);
    return buf;
}

static void bake_font(BakedFont *bf, float px) {
    if (!bf->ttf_data) return;
    px = floorf(px);
    if (bf->baked_px == px && bf->tex != 0) return;

    unsigned char *bitmap = (unsigned char *)calloc(FONT_ATLAS_W * FONT_ATLAS_H, 1);
    stbtt_BakeFontBitmap(bf->ttf_data, 0, px, bitmap, FONT_ATLAS_W, FONT_ATLAS_H, 32, 96, bf->cdata);

    stbtt_fontinfo fi;
    if (stbtt_InitFont(&fi, bf->ttf_data, 0)) {
        int asc = 0, desc = 0, lg = 0;
        stbtt_GetFontVMetrics(&fi, &asc, &desc, &lg);
        float scale = stbtt_ScaleForPixelHeight(&fi, px);
        bf->ascent = floorf(asc * scale + 0.5f);
    } else {
        bf->ascent = floorf(px * 0.8f);
    }

    unsigned char *rgba = (unsigned char *)malloc(FONT_ATLAS_W * FONT_ATLAS_H * 4);
    for (int i = 0; i < FONT_ATLAS_W * FONT_ATLAS_H; i++) {
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 1] = 255;
        rgba[i * 4 + 2] = 255;
        rgba[i * 4 + 3] = bitmap[i];
    }
    free(bitmap);

    if (!bf->tex) glGenTextures(1, &bf->tex);
    glBindTexture(GL_TEXTURE_2D, bf->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, FONT_ATLAS_W, FONT_ATLAS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    free(rgba);
    bf->baked_px = px;
}

static void init_fonts(void) {
    const char *reg_paths[] = {
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    for (size_t i = 0; i < 3 && !g_font_reg.ttf_data; i++) {
        g_font_reg.ttf_data = load_file_bytes(reg_paths[i]);
    }
    const char *bold_paths[] = {
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-B.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    };
    for (size_t i = 0; i < 3 && !g_font_bold.ttf_data; i++) {
        g_font_bold.ttf_data = load_file_bytes(bold_paths[i]);
    }
    bake_font(&g_font_reg, 16.0f);
    bake_font(&g_font_bold, 16.0f);

    /* Upload microui default icon atlas */
    unsigned char *rgba = (unsigned char *)malloc(ATLAS_WIDTH * ATLAS_HEIGHT * 4);
    for (int i = 0; i < ATLAS_WIDTH * ATLAS_HEIGHT; i++) {
        rgba[i * 4 + 0] = 255;
        rgba[i * 4 + 1] = 255;
        rgba[i * 4 + 2] = 255;
        rgba[i * 4 + 3] = atlas_texture[i];
    }
    glGenTextures(1, &g_mu_atlas_tex);
    glBindTexture(GL_TEXTURE_2D, g_mu_atlas_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ATLAS_WIDTH, ATLAS_HEIGHT, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    free(rgba);
}

static float host_measure_text(int32 is_bold, float font_px, const char *text, int32 len) {
    BakedFont *bf = (is_bold && g_font_bold.ttf_data) ? &g_font_bold : &g_font_reg;
    bake_font(bf, font_px);
    if (!bf->ttf_data) return (float)(len * 8);
    float w = 0.0f;
    for (int32 i = 0; i < len && text[i]; i++) {
        unsigned char ch = (unsigned char)text[i];
        if (ch >= 32 && ch < 128) w += bf->cdata[ch - 32].xadvance;
    }
    return w;
}

static void gl_draw_rect(float x, float y, float w, float h, mu_Color c) {
    glDisable(GL_TEXTURE_2D);
    glColor4ub(c.r, c.g, c.b, c.a);
    glBegin(GL_QUADS);
    glVertex2f(x,     y);
    glVertex2f(x + w, y);
    glVertex2f(x + w, y + h);
    glVertex2f(x,     y + h);
    glEnd();
}

static void gl_draw_rect_outline(float x, float y, float w, float h, mu_Color c) {
    gl_draw_rect(x,         y,         w, 1, c);
    gl_draw_rect(x,         y + h - 1, w, 1, c);
    gl_draw_rect(x,         y,         1, h, c);
    gl_draw_rect(x + w - 1, y,         1, h, c);
}

static void gl_draw_text(BakedFont *bf, float x, float y, float font_px, const char *str, mu_Color c) {
    bake_font(bf, font_px);
    if (!bf->ttf_data || !str) return;
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, bf->tex);
    glColor4ub(c.r, c.g, c.b, c.a);
    float px = floorf(x);
    float py = floorf(y) + bf->ascent;
    glBegin(GL_QUADS);
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        if (*p < 32 || *p >= 128) continue;
        stbtt_aligned_quad q;
        stbtt_GetBakedQuad(bf->cdata, FONT_ATLAS_W, FONT_ATLAS_H, *p - 32, &px, &py, &q, 1);
        glTexCoord2f(q.s0, q.t0); glVertex2f(q.x0, q.y0);
        glTexCoord2f(q.s1, q.t0); glVertex2f(q.x1, q.y0);
        glTexCoord2f(q.s1, q.t1); glVertex2f(q.x1, q.y1);
        glTexCoord2f(q.s0, q.t1); glVertex2f(q.x0, q.y1);
    }
    glEnd();
}

static void render_mu_commands(mu_Context *ctx, int win_w, int win_h, float font_px) {
    glViewport(0, 0, win_w, win_h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, win_w, win_h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, win_w, win_h);

    glClearColor(23.0f / 255.0f, 25.0f / 255.0f, 29.0f / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    mu_Command *cmd = NULL;
    while (mu_next_command(ctx, &cmd)) {
        switch (cmd->type) {
            case MU_COMMAND_CLIP: {
                mu_Rect r = cmd->clip.rect;
                if (r.w >= 0x1000000 || r.h >= 0x1000000) {
                    glScissor(0, 0, win_w, win_h);
                } else {
                    glScissor(r.x, win_h - (r.y + r.h), r.w, r.h);
                }
                break;
            }
            case MU_COMMAND_RECT: {
                mu_Rect r = cmd->rect.rect;
                gl_draw_rect((float)r.x, (float)r.y, (float)r.w, (float)r.h, cmd->rect.color);
                break;
            }
            case MU_COMMAND_TEXT: {
                BakedFont *bf = (cmd->text.font == FONT_BOLD_TAG && g_font_bold.ttf_data) ? &g_font_bold : &g_font_reg;
                gl_draw_text(bf, (float)cmd->text.pos.x, (float)cmd->text.pos.y, font_px, cmd->text.str, cmd->text.color);
                break;
            }
            case MU_COMMAND_ICON: {
                mu_Rect src = atlas[cmd->icon.id];
                mu_Rect r = cmd->icon.rect;
                float x = floorf((float)(r.x + (r.w - src.w) / 2));
                float y = floorf((float)(r.y + (r.h - src.h) / 2));
                float u0 = (float)src.x / ATLAS_WIDTH, v0 = (float)src.y / ATLAS_HEIGHT;
                float u1 = (float)(src.x + src.w) / ATLAS_WIDTH, v1 = (float)(src.y + src.h) / ATLAS_HEIGHT;
                glEnable(GL_TEXTURE_2D);
                glBindTexture(GL_TEXTURE_2D, g_mu_atlas_tex);
                glColor4ub(cmd->icon.color.r, cmd->icon.color.g, cmd->icon.color.b, cmd->icon.color.a);
                glBegin(GL_QUADS);
                glTexCoord2f(u0, v0); glVertex2f(x, y);
                glTexCoord2f(u1, v0); glVertex2f(x + src.w, y);
                glTexCoord2f(u1, v1); glVertex2f(x + src.w, y + src.h);
                glTexCoord2f(u0, v1); glVertex2f(x, y + src.h);
                glEnd();
                break;
            }
        }
    }
    glDisable(GL_SCISSOR_TEST);
}

static void render_overlays(const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    /* Tooltip */
    if (out->tooltip_text && out->tooltip_text[0]) {
        float sz = out->font_px - 1.0f;
        if (sz < 12.0f) sz = 12.0f;
        float tw = host_measure_text(0, sz, out->tooltip_text, (int32)strlen(out->tooltip_text));
        float bw = ceilf(tw + 20.0f), bh = ceilf(sz + 12.0f);
        float x = floorf(mp.x + 14.0f), y = floorf(mp.y + 18.0f);
        if (x + bw > win_w - 6) x = floorf(mp.x - bw - 10.0f);
        if (y + bh > win_h - 6) y = floorf(mp.y - bh - 10.0f);
        if (x < 6) x = 6;
        if (y < 6) y = 6;
        gl_draw_rect(x, y, bw, bh, (mu_Color){31, 34, 39, 250});
        gl_draw_rect_outline(x, y, bw, bh, (mu_Color){58, 63, 72, 255});
        gl_draw_text(&g_font_reg, x + 10.0f, y + 6.0f, sz, out->tooltip_text, (mu_Color){228, 233, 240, 255});
    }

    /* Copy toast */
    if (out->copy_toast_timer > 0.0f) {
        float af = out->copy_toast_timer / 0.45f;
        if (af > 1.0f) af = 1.0f;
        uint8 a = (uint8)(af * 240.0f);
        float drift = (1.1f - out->copy_toast_timer) * 24.0f;
        float sz = out->font_px - 1.0f;
        if (sz < 12.0f) sz = 12.0f;
        float tw = host_measure_text(0, sz, "Copied!", 7);
        float bw = ceilf(tw + 20.0f), bh = ceilf(sz + 10.0f);
        float x = floorf(out->copy_toast_pos.x + 12.0f);
        float y = floorf(out->copy_toast_pos.y - bh - 8.0f - drift);
        gl_draw_rect(x, y, bw, bh, (mu_Color){31, 34, 39, a});
        gl_draw_rect_outline(x, y, bw, bh, (mu_Color){58, 63, 72, a});
        gl_draw_text(&g_font_reg, x + 10.0f, y + 5.0f, sz, "Copied!", (mu_Color){228, 233, 240, a});
    }
}

/* ---- Native X11 Clipboard (zero external tools, handled in main event loop) ---- */
static Display *g_dpy = NULL;
static Window   g_win = 0;
static Atom     g_atom_clip, g_atom_utf8, g_atom_targets, g_atom_string;
static char     g_clip_text[1024];

static void host_set_clipboard(const char *text) {
    if (!text || !g_dpy) return;
    snprintf(g_clip_text, sizeof(g_clip_text), "%s", text);
    XSetSelectionOwner(g_dpy, g_atom_clip, g_win, CurrentTime);
    XFlush(g_dpy);
}

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* ---- Host Math Wrappers (so app.c stays 100% libc-free) ---- */
static float host_math_powf(float x, float y) { return powf(x, y); }
static float host_math_cbrtf(float x)         { return cbrtf(x); }
static float host_math_expf(float x)          { return expf(x); }

/* ---- Structured JSON Status / Error Reporting (stdout + optional --status-out pipe/file) ---- */
static FILE *g_status_fp = NULL;

static void write_json_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"')       fputs("\\\"", fp);
        else if (c == '\\') fputs("\\\\", fp);
        else if (c == '\n') fputs("\\n", fp);
        else if (c == '\r') fputs("\\r", fp);
        else if (c == '\t') fputs("\\t", fp);
        else if (c < 0x20)  fprintf(fp, "\\u%04x", c);
        else                fputc(c, fp);
    }
    fputc('"', fp);
}

static void emit_status_line(const char *json_line) {
    fprintf(stdout, "%s\n", json_line);
    fflush(stdout);
    if (g_status_fp) {
        fprintf(g_status_fp, "%s\n", json_line);
        fflush(g_status_fp);
    }
}

/* ---- Crash Recovery via sigaction + sigaltstack + sigsetjmp + backtrace ---- */
static sigjmp_buf   g_crash_jmp;
static volatile sig_atomic_t g_in_app_code = 0;
static volatile int g_crash_sig = 0;
static void        *g_crash_addr = NULL;
static void        *g_crash_bt[24];
static int          g_crash_bt_n = 0;
static unsigned char g_sigaltstack_mem[65536];

static const char *signal_name_str(int sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV";
        case SIGFPE:  return "SIGFPE";
        case SIGBUS:  return "SIGBUS";
        case SIGABRT: return "SIGABRT";
        case SIGILL:  return "SIGILL";
        default:      return "UNKNOWN";
    }
}

static void crash_signal_handler(int sig, siginfo_t *si, void *ucontext) {
    if (!g_in_app_code) {
        signal(sig, SIG_DFL);
        raise(sig);
        return;
    }
    g_in_app_code = 0;
    g_crash_sig   = sig;
    g_crash_addr  = si ? si->si_addr : NULL;
    g_crash_bt_n  = 0;

#if defined(__x86_64__)
    ucontext_t *uc = (ucontext_t *)ucontext;
    if (uc) {
        g_crash_bt[g_crash_bt_n++] = (void *)(uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
        uintptr_t rbp = (uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
        uintptr_t rsp = (uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
        /* Walk x86-64 frame pointers (TCC always emits frame pointers) */
        for (int i = 0; i < 20 && rbp >= rsp && rbp < rsp + (2 * 1024 * 1024) && (rbp & 7) == 0; i++) {
            uintptr_t *fp = (uintptr_t *)rbp;
            uintptr_t next_rbp = fp[0];
            uintptr_t ret_addr = fp[1];
            if (!ret_addr) break;
            g_crash_bt[g_crash_bt_n++] = (void *)ret_addr;
            if (next_rbp <= rbp) break;
            rbp = next_rbp;
        }
    }
#else
    (void)ucontext;
#endif
    siglongjmp(g_crash_jmp, 1);
}

static void install_crash_handlers(void) {
    stack_t ss;
    ss.ss_sp    = g_sigaltstack_mem;
    ss.ss_size  = sizeof(g_sigaltstack_mem);
    ss.ss_flags = 0;
    sigaltstack(&ss, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_signal_handler;
    sa.sa_flags     = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGFPE,  &sa, NULL);
    sigaction(SIGBUS,  &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGILL,  &sa, NULL);
}

static void emit_crash_report(int failed_gen, int rolled_back_gen) {
    FILE *outs[2] = { stderr, g_status_fp };
    for (int o = 0; o < 2; o++) {
        FILE *fp = outs[o];
        if (!fp) continue;
        fprintf(fp, "{\"event\":\"runtime_crash\",\"gen\":%d,\"rolled_back_to\":%d,\"signal\":\"%s\",\"fault_addr\":\"%p\",\"backtrace\":[",
                failed_gen, rolled_back_gen, signal_name_str(g_crash_sig), g_crash_addr);
        for (int i = 0; i < g_crash_bt_n; i++) {
            if (i > 0) fputc(',', fp);
            Dl_info dli;
            char frame_buf[256];
            if (dladdr(g_crash_bt[i], &dli) && dli.dli_sname) {
                long off = (char *)g_crash_bt[i] - (char *)dli.dli_saddr;
                snprintf(frame_buf, sizeof(frame_buf), "%s+0x%lx (%p)", dli.dli_sname, (unsigned long)off, g_crash_bt[i]);
            } else {
                snprintf(frame_buf, sizeof(frame_buf), "jit_gen%d (%p)", failed_gen, g_crash_bt[i]);
            }
            write_json_escaped(fp, frame_buf);
        }
        fprintf(fp, "]}\n");
        fflush(fp);
    }
}

/* ---- Unravel / Marshal AppState Live Schema Migration ---- */
static char *read_schema_for_marshal(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    char *b = (char *)malloc((size_t)n + 1);
    if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)n, f);
    b[got] = '\0';
    fclose(f);
    char *s = strstr(b, "typedef struct");
    if (s) {
        s += 8; /* strip "typedef " so marshal_parser_from_c_code parses "struct { ... } AppState;" */
        memmove(b, s, strlen(s) + 1);
    }
    return b;
}

static int migrate_app_state_marshal(
    const char *old_schema, const void *old_state,
    const char *new_schema, void *new_state, U64 new_size,
    double *out_ms
) {
    double t0 = now_sec();
    memset(new_state, 0, (size_t)new_size);
    if (!old_schema || !new_schema || !old_state) return 0;

    MarshalHandleHeader *from = marshal_parser_from_c_code((char *)old_schema, 0, TRUE);
    MarshalHandleHeader *to   = marshal_parser_from_c_code((char *)new_schema, 0, TRUE);
    if (!from || !to) {
        if (from) marshal_handle_free(from);
        if (to)   marshal_handle_free(to);
        return 0;
    }
    void *cache = marshal_transform_create(from, to, TRUE, TRUE);
    if (!cache) {
        marshal_handle_free(from);
        marshal_handle_free(to);
        return 0;
    }
    boolean ok = marshal_transform(cache, from, to, (uint8 *)old_state, (uint8 *)new_state);
    marshal_transform_destroy(cache);
    marshal_handle_free(from);
    marshal_handle_free(to);
    if (out_ms) *out_ms = (now_sec() - t0) * 1000.0;
    return ok ? 1 : 0;
}

/* ---- libtcc In-Memory JIT Compiler (zero process spawn, zero .so on disk) ---- */
#ifdef USE_LIBTCC_JIT
static TCCState       *g_tcc_states[128];
static int             g_tcc_count = 0;
static struct timespec g_app_mtim  = {0, 0};
static struct timespec g_state_mtim = {0, 0};
static char            g_jit_err_buf[4096];
static size_t          g_jit_err_len = 0;

static void tcc_err_cb(void *opaque, const char *msg) {
    (void)opaque;
    if (g_jit_err_len + 2 < sizeof(g_jit_err_buf)) {
        if (g_jit_err_len > 0) g_jit_err_buf[g_jit_err_len++] = '\n';
        size_t n = strlen(msg);
        size_t avail = sizeof(g_jit_err_buf) - 1 - g_jit_err_len;
        if (n > avail) n = avail;
        memcpy(g_jit_err_buf + g_jit_err_len, msg, n);
        g_jit_err_len += n;
        g_jit_err_buf[g_jit_err_len] = '\0';
    }
}

static int timespec_eq(struct timespec a, struct timespec b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

static int jit_compile_app(AppProcs *procs, double *out_ms) {
    double t0 = now_sec();
    g_jit_err_buf[0] = '\0';
    g_jit_err_len = 0;

    TCCState *s = tcc_new();
    if (!s) return 0;

    tcc_set_error_func(s, NULL, tcc_err_cb);
    tcc_set_options(s, "-g");
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "vendor/unravel");
    tcc_add_include_path(s, "vendor/c_deps");
    tcc_add_include_path(s, "src_c");
    tcc_set_lib_path(s, "/home/munashe/.local/lib/tcc");

    /* Bind microui symbols directly from host into JIT memory */
    #define SYM(fn) tcc_add_symbol(s, #fn, (const void *)(fn))
    SYM(mu_init); SYM(mu_begin); SYM(mu_end); SYM(mu_set_focus);
    SYM(mu_get_id); SYM(mu_push_id); SYM(mu_pop_id);
    SYM(mu_get_current_container); SYM(mu_get_container);
    SYM(mu_input_scroll); SYM(mu_draw_rect); SYM(mu_draw_box);
    SYM(mu_draw_control_frame); SYM(mu_draw_control_text);
    SYM(mu_layout_row); SYM(mu_layout_next); SYM(mu_update_control);
    SYM(mu_label); SYM(mu_button_ex); SYM(mu_begin_treenode_ex); SYM(mu_end_treenode);
    SYM(mu_begin_window_ex); SYM(mu_end_window);
    SYM(mu_open_popup); SYM(mu_begin_popup); SYM(mu_end_popup);
    SYM(mu_begin_panel_ex); SYM(mu_end_panel);
    #undef SYM

    if (tcc_add_file(s, "src_c/app.c") == -1 || tcc_relocate(s) < 0) {
        double ms = (now_sec() - t0) * 1000.0;
        if (out_ms) *out_ms = ms;
        tcc_delete(s);
        install_crash_handlers();
        return 0;
    }
    /* Re-install host crash handlers in case libtcc's -g runtime overwrote SIGSEGV */
    install_crash_handlers();

    procs->state_size = tcc_get_symbol(s, "app_state_size");
    procs->init       = tcc_get_symbol(s, "app_init");
    procs->reloaded   = tcc_get_symbol(s, "app_reloaded");
    procs->step       = tcc_get_symbol(s, "app_step");
    procs->shutdown   = tcc_get_symbol(s, "app_shutdown");

    if (!procs->state_size || !procs->init || !procs->reloaded || !procs->step || !procs->shutdown) {
        tcc_delete(s);
        return 0;
    }

    if (g_tcc_count < 128) g_tcc_states[g_tcc_count++] = s;
    double ms = (now_sec() - t0) * 1000.0;
    if (out_ms) *out_ms = ms;
    return 1;
}
#endif

static mu_Context g_mu_ctx;
static SystemInfo g_sysinfo;
static U8         g_frame_arena_mem[256 * 1024];

int main(int argc, char **argv) {
    int jit_bench_only = 0;
    const char *status_out_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--jit-bench") == 0) jit_bench_only = 1;
        else if (strcmp(argv[i], "--status-out") == 0 && i + 1 < argc) status_out_path = argv[++i];
    }
    if (status_out_path) {
        g_status_fp = fopen(status_out_path, "a");
    }

    install_crash_handlers();

    AppProcs procs, prev_procs;
    memset(&procs, 0, sizeof(procs));
    memset(&prev_procs, 0, sizeof(prev_procs));
    int active_gen = 1;
    int prev_gen = 0;

#ifdef USE_LIBTCC_JIT
    struct stat st;
    if (stat("src_c/app.c", &st) == 0)       g_app_mtim   = st.st_mtim;
    if (stat("src_c/app_state.h", &st) == 0) g_state_mtim = st.st_mtim;
    double init_ms = 0.0;
    if (!jit_compile_app(&procs, &init_ms)) {
        fprintf(stderr, "{\"event\":\"compile_error\",\"gen\":1,\"compile_ms\":%.2f,\"error\":", init_ms);
        write_json_escaped(stderr, g_jit_err_buf);
        fprintf(stderr, "}\n");
        return 1;
    }
    {
        char line[256];
        snprintf(line, sizeof(line), "{\"event\":\"compile_ok\",\"gen\":%d,\"compile_ms\":%.2f,\"state_bytes\":%lu}",
                 g_tcc_count, init_ms, (unsigned long)procs.state_size());
        emit_status_line(line);
    }
    if (jit_bench_only) {
        for (int i = 0; i < 3; i++) {
            double ms = 0.0;
            if (jit_compile_app(&procs, &ms)) {
                char line[256];
                snprintf(line, sizeof(line), "{\"event\":\"compile_ok\",\"gen\":%d,\"compile_ms\":%.2f,\"state_bytes\":%lu}",
                         g_tcc_count, ms, (unsigned long)procs.state_size());
                emit_status_line(line);
            }
        }
        for (int i = 0; i < g_tcc_count; i++) tcc_delete(g_tcc_states[i]);
        if (g_status_fp) fclose(g_status_fp);
        return 0;
    }
#else
    (void)jit_bench_only;
    procs.state_size = app_state_size;
    procs.init       = app_init;
    procs.reloaded   = app_reloaded;
    procs.step       = app_step;
    procs.shutdown   = app_shutdown;
#endif

    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) { fprintf(stderr, "host: XOpenDisplay failed\n"); return 1; }
    int screen = DefaultScreen(g_dpy);
    int gl_attr[] = { GLX_RGBA, GLX_DEPTH_SIZE, 24, GLX_DOUBLEBUFFER, None };
    XVisualInfo *vi = glXChooseVisual(g_dpy, screen, gl_attr);
    if (!vi) { fprintf(stderr, "host: glXChooseVisual failed\n"); return 1; }

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.colormap = XCreateColormap(g_dpy, RootWindow(g_dpy, vi->screen), vi->visual, AllocNone);
    swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask |
                     ButtonPressMask | ButtonReleaseMask | PointerMotionMask | StructureNotifyMask;

    int win_w = 1280, win_h = 800;
    g_win = XCreateWindow(g_dpy, RootWindow(g_dpy, vi->screen), 0, 0, (unsigned)win_w, (unsigned)win_h,
                          0, vi->depth, InputOutput, vi->visual, CWColormap | CWEventMask, &swa);
    XStoreName(g_dpy, g_win, "InfoApp (Dependable C + Unravel + libtcc)");
    Atom wm_delete = XInternAtom(g_dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(g_dpy, g_win, &wm_delete, 1);
    g_atom_clip    = XInternAtom(g_dpy, "CLIPBOARD", False);
    g_atom_utf8    = XInternAtom(g_dpy, "UTF8_STRING", False);
    g_atom_targets = XInternAtom(g_dpy, "TARGETS", False);
    g_atom_string  = XInternAtom(g_dpy, "STRING", False);

    XMapWindow(g_dpy, g_win);
    GLXContext glc = glXCreateContext(g_dpy, vi, NULL, GL_TRUE);
    glXMakeCurrent(g_dpy, g_win, glc);
    Cursor cur_hand = XCreateFontCursor(g_dpy, XC_hand2);
    Cursor cur_def  = XCreateFontCursor(g_dpy, XC_left_ptr);
    int last_hand = 0;

    init_fonts();

    HostAPI host_api = {
        .measure_text   = host_measure_text,
        .set_clipboard  = host_set_clipboard,
        .collect_static = sysinfo_collect_static,
        .poll_cpu_fast  = sysinfo_poll_cpu_fast,
        .poll_live      = sysinfo_poll_live,
        .free_sysinfo   = sysinfo_free,
        .math_powf      = host_math_powf,
        .math_cbrtf     = host_math_cbrtf,
        .math_expf      = host_math_expf,
    };

    Arena frame_arena = arena_from_buffer(g_frame_arena_mem, sizeof(g_frame_arena_mem));
    U64   app_state_sz = procs.state_size();
    void *app_state    = calloc(1, (size_t)app_state_sz);
    char *state_schema = read_schema_for_marshal("src_c/app_state.h");

    void *prev_state_backup = NULL;
    U64   prev_state_sz     = 0;
    char *prev_state_schema = NULL;

    procs.init((AppState *)app_state, &g_sysinfo, &g_mu_ctx, &host_api);

    int running = 1;
    Vec2 mp = {0, 0};
    double prev_t = now_sec();
    double reload_accum = 0.0;

    while (running) {
        double frame_t0 = now_sec();
        float dt = (float)(frame_t0 - prev_t);
        if (dt > 0.1f) dt = 0.1f;
        prev_t = frame_t0;

        FrameInput in;
        memset(&in, 0, sizeof(in));
        in.dt = dt;

        while (XPending(g_dpy)) {
            XEvent ev;
            XNextEvent(g_dpy, &ev);
            in.has_events = 1;
            switch (ev.type) {
                case ClientMessage:
                    if ((Atom)ev.xclient.data.l[0] == wm_delete) running = 0;
                    break;
                case ConfigureNotify:
                    if (ev.xconfigure.width != win_w || ev.xconfigure.height != win_h) {
                        win_w = ev.xconfigure.width;
                        win_h = ev.xconfigure.height;
                        in.resized = 1;
                    }
                    break;
                case MotionNotify:
                    mp.x = (float)ev.xmotion.x;
                    mp.y = (float)ev.xmotion.y;
                    mu_input_mousemove(&g_mu_ctx, ev.xmotion.x, ev.xmotion.y);
                    break;
                case ButtonPress:
                    mp.x = (float)ev.xbutton.x;
                    mp.y = (float)ev.xbutton.y;
                    if (ev.xbutton.button == 1) mu_input_mousedown(&g_mu_ctx, ev.xbutton.x, ev.xbutton.y, MU_MOUSE_LEFT);
                    else if (ev.xbutton.button == 2) mu_input_mousedown(&g_mu_ctx, ev.xbutton.x, ev.xbutton.y, MU_MOUSE_MIDDLE);
                    else if (ev.xbutton.button == 3) mu_input_mousedown(&g_mu_ctx, ev.xbutton.x, ev.xbutton.y, MU_MOUSE_RIGHT);
                    else if (ev.xbutton.button == 4) in.wheel_y += 1.0f;
                    else if (ev.xbutton.button == 5) in.wheel_y -= 1.0f;
                    else if (ev.xbutton.button == 8) in.nav_back = 1;
                    else if (ev.xbutton.button == 9) in.nav_forward = 1;
                    if (ev.xbutton.state & ControlMask) in.ctrl_held = 1;
                    break;
                case ButtonRelease:
                    if (ev.xbutton.button == 1) mu_input_mouseup(&g_mu_ctx, ev.xbutton.x, ev.xbutton.y, MU_MOUSE_LEFT);
                    else if (ev.xbutton.button == 2) mu_input_mouseup(&g_mu_ctx, ev.xbutton.x, ev.xbutton.y, MU_MOUSE_MIDDLE);
                    else if (ev.xbutton.button == 3) mu_input_mouseup(&g_mu_ctx, ev.xbutton.x, ev.xbutton.y, MU_MOUSE_RIGHT);
                    break;
                case KeyPress: {
                    KeySym ks = XLookupKeysym(&ev.xkey, 0);
                    int ctrl = (ev.xkey.state & ControlMask) != 0;
                    int alt  = (ev.xkey.state & Mod1Mask) != 0;
                    if (ctrl) {
                        in.ctrl_held = 1;
                        if (ks == XK_equal || ks == XK_plus) in.font_inc = 1;
                        else if (ks == XK_minus)             in.font_dec = 1;
                        else if (ks == XK_0)                 in.font_reset = 1;
                    }
                    if (alt) {
                        if (ks == XK_Left)       in.nav_back = 1;
                        else if (ks == XK_Right) in.nav_forward = 1;
                    }
                    break;
                }
                case SelectionRequest: {
                    XSelectionRequestEvent *req = &ev.xselectionrequest;
                    XEvent resp;
                    memset(&resp, 0, sizeof(resp));
                    resp.xselection.type = SelectionNotify;
                    resp.xselection.display = req->display;
                    resp.xselection.requestor = req->requestor;
                    resp.xselection.selection = req->selection;
                    resp.xselection.target = req->target;
                    resp.xselection.time = req->time;
                    resp.xselection.property = None;
                    Atom prop = req->property != None ? req->property : req->target;
                    if (req->target == g_atom_targets) {
                        Atom tgts[3] = { g_atom_targets, g_atom_utf8, g_atom_string };
                        XChangeProperty(req->display, req->requestor, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)tgts, 3);
                        resp.xselection.property = prop;
                    } else if (req->target == g_atom_utf8 || req->target == g_atom_string) {
                        XChangeProperty(req->display, req->requestor, prop, req->target, 8, PropModeReplace,
                                        (unsigned char *)g_clip_text, (int)strlen(g_clip_text));
                        resp.xselection.property = prop;
                    }
                    XSendEvent(req->display, req->requestor, False, 0, &resp);
                    XFlush(req->display);
                    break;
                }
            }
        }

#ifdef USE_LIBTCC_JIT
        reload_accum += (double)dt;
        if (reload_accum >= 0.10) {
            reload_accum = 0.0;
            struct stat st_app, st_state;
            int app_changed   = (stat("src_c/app.c", &st_app) == 0 && !timespec_eq(st_app.st_mtim, g_app_mtim));
            int state_changed = (stat("src_c/app_state.h", &st_state) == 0 && !timespec_eq(st_state.st_mtim, g_state_mtim));
            if (app_changed || state_changed) {
                if (app_changed)   g_app_mtim   = st_app.st_mtim;
                if (state_changed) g_state_mtim = st_state.st_mtim;
                AppProcs next_procs;
                double compile_ms = 0.0;
                if (jit_compile_app(&next_procs, &compile_ms)) {
                    /* Snapshot known-good code & AppState for crash rollback */
                    prev_procs = procs;
                    prev_gen   = active_gen;
                    free(prev_state_backup);
                    prev_state_backup = malloc((size_t)app_state_sz);
                    if (prev_state_backup) memcpy(prev_state_backup, app_state, (size_t)app_state_sz);
                    prev_state_sz = app_state_sz;
                    free(prev_state_schema);
                    prev_state_schema = state_schema ? strdup(state_schema) : NULL;

                    int migrated = 0;
                    double migrate_ms = 0.0;
                    U64 next_sz = next_procs.state_size();
                    if (state_changed || next_sz != app_state_sz) {
                        char *next_schema = read_schema_for_marshal("src_c/app_state.h");
                        void *next_state  = calloc(1, (size_t)next_sz);
                        if (migrate_app_state_marshal(state_schema, app_state, next_schema, next_state, next_sz, &migrate_ms)) {
                            free(app_state);
                            free(state_schema);
                            app_state    = next_state;
                            app_state_sz = next_sz;
                            state_schema = next_schema;
                            migrated     = 1;
                        } else {
                            free(next_state);
                            free(next_schema);
                        }
                    }

                    procs = next_procs;
                    active_gen = g_tcc_count;
                    if (sigsetjmp(g_crash_jmp, 1) == 0) {
                        g_in_app_code = 1;
                        procs.reloaded((AppState *)app_state, &g_sysinfo, &g_mu_ctx, &host_api);
                        g_in_app_code = 0;
                        char line[256];
                        snprintf(line, sizeof(line),
                                 "{\"event\":\"compile_ok\",\"gen\":%d,\"compile_ms\":%.2f,\"state_migrated\":%s,\"migrate_ms\":%.2f,\"state_bytes\":%lu}",
                                 active_gen, compile_ms, migrated ? "true" : "false", migrate_ms, (unsigned long)app_state_sz);
                        emit_status_line(line);
                        in.has_events = 1;
                    } else {
                        emit_crash_report(active_gen, prev_gen);
                        if (prev_procs.step && prev_state_backup) {
                            procs = prev_procs;
                            active_gen = prev_gen;
                            free(app_state);
                            app_state = malloc((size_t)prev_state_sz);
                            memcpy(app_state, prev_state_backup, (size_t)prev_state_sz);
                            app_state_sz = prev_state_sz;
                            free(state_schema);
                            state_schema = prev_state_schema ? strdup(prev_state_schema) : NULL;
                            procs.reloaded((AppState *)app_state, &g_sysinfo, &g_mu_ctx, &host_api);
                            in.has_events = 1;
                        }
                    }
                } else {
                    FILE *outs[2] = { stderr, g_status_fp };
                    for (int o = 0; o < 2; o++) {
                        if (!outs[o]) continue;
                        fprintf(outs[o], "{\"event\":\"compile_error\",\"gen\":%d,\"kept_gen\":%d,\"compile_ms\":%.2f,\"error\":",
                                g_tcc_count + 1, active_gen, compile_ms);
                        write_json_escaped(outs[o], g_jit_err_buf);
                        fprintf(outs[o], "}\n");
                        fflush(outs[o]);
                    }
                }
            }
        }
#else
        (void)reload_accum;
        (void)prev_procs;
        (void)prev_gen;
        (void)prev_state_backup;
        (void)prev_state_sz;
        (void)prev_state_schema;
#endif

        in.screen_w = win_w;
        in.screen_h = win_h;
        in.mouse_pos = mp;

        FrameOutput out;
        memset(&out, 0, sizeof(out));
        if (sigsetjmp(g_crash_jmp, 1) == 0) {
            g_in_app_code = 1;
            out = procs.step((AppState *)app_state, &g_sysinfo, &frame_arena, &g_mu_ctx, in);
            g_in_app_code = 0;
        } else {
            emit_crash_report(active_gen, prev_gen);
            if (prev_procs.step && prev_state_backup) {
                procs = prev_procs;
                active_gen = prev_gen;
                free(app_state);
                app_state = malloc((size_t)prev_state_sz);
                memcpy(app_state, prev_state_backup, (size_t)prev_state_sz);
                app_state_sz = prev_state_sz;
                free(state_schema);
                state_schema = prev_state_schema ? strdup(prev_state_schema) : NULL;
                procs.reloaded((AppState *)app_state, &g_sysinfo, &g_mu_ctx, &host_api);
            }
        }

        if (out.did_draw) {
            if (out.want_hand_cursor != last_hand) {
                last_hand = out.want_hand_cursor;
                XDefineCursor(g_dpy, g_win, last_hand ? cur_hand : cur_def);
            }
            render_mu_commands(&g_mu_ctx, win_w, win_h, out.font_px);
            render_overlays(&out, mp, win_w, win_h);
            glXSwapBuffers(g_dpy, g_win);
        }

        double elapsed = now_sec() - frame_t0;
        if (elapsed < 0.016) {
            usleep((useconds_t)((0.016 - elapsed) * 1e6));
        }
    }

    procs.shutdown((AppState *)app_state, &g_sysinfo);
    free(app_state);
    free(state_schema);
    free(prev_state_backup);
    free(prev_state_schema);
    if (g_status_fp) fclose(g_status_fp);
#ifdef USE_LIBTCC_JIT
    for (int i = 0; i < g_tcc_count; i++) tcc_delete(g_tcc_states[i]);
#endif
    glXDestroyContext(g_dpy, glc);
    XDestroyWindow(g_dpy, g_win);
    XCloseDisplay(g_dpy);
    return 0;
}
