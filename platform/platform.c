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
#include <pthread.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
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
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "plugin_api.h"
#include "platform_ext.h"
#include "atlas.inl"
#include "marshal.h"

#ifdef USE_LIBTCC_JIT
#include <libtcc.h>
#endif

/* Weak defaults so apps without native host extensions link with zero extra files */
__attribute__((weak)) void platform_init_app_extensions(void) {}
__attribute__((weak)) void platform_shutdown_app_extensions(void) {}

#ifndef USE_LIBTCC_JIT
extern U32         app_api_version(void);
extern U64         app_state_size(void);
extern void        app_init(void *st, mu_Context *ctx, const HostAPI *host);
extern void        app_reloaded(void *st, mu_Context *ctx, const HostAPI *host);
extern FrameOutput app_step(void *st, Arena *frame_arena, mu_Context *ctx, FrameInput input);
extern void        app_shutdown(void *st);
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

/* ---- Plain-Text Status / Crash Reporting (stdout + default log or --status-out pipe) ---- */
static FILE       *g_status_fp = NULL;
static const char *g_status_path = "/tmp/infoapp_jit_status.log";

static void emit_status_line(const char *line) {
    fprintf(stdout, "%s\n", line);
    fflush(stdout);
    if (g_status_fp) {
        fprintf(g_status_fp, "%s\n", line);
        fflush(g_status_fp);
    }
}

/* ---- In-App Human-Facing Crash / Compile-Error Overlay ---- */
#define MAX_BT_FRAMES     16
#define MAX_SNIPPET_LINES 5

typedef struct {
    int   active;
    int   is_runtime_crash;
    int   failed_gen;
    int   kept_gen;
    char  title[128];
    char  summary[256];
    char  src_file[256];
    int   src_line;
    char  snippet[MAX_SNIPPET_LINES][256];
    int   snippet_line_no[MAX_SNIPPET_LINES];
    int   snippet_count;
    char  bt_lines[MAX_BT_FRAMES][256];
    int   bt_count;
    float close_btn_x, close_btn_y, close_btn_w, close_btn_h;
} CrashOverlay;

static CrashOverlay g_overlay;

static void load_source_snippet(CrashOverlay *ov, const char *file, int target_line) {
    ov->src_file[0] = '\0';
    ov->src_line = 0;
    ov->snippet_count = 0;
    if (!file || !file[0] || target_line <= 0) return;

    snprintf(ov->src_file, sizeof(ov->src_file), "%s", file);
    ov->src_line = target_line;

    FILE *f = fopen(file, "rb");
    if (!f) return;
    int start_ln = target_line > 2 ? target_line - 2 : 1;
    int end_ln   = target_line + 2;
    char line_buf[512];
    int cur = 0;
    while (fgets(line_buf, sizeof(line_buf), f)) {
        cur++;
        if (cur >= start_ln && cur <= end_ln && ov->snippet_count < MAX_SNIPPET_LINES) {
            size_t len = strlen(line_buf);
            while (len > 0 && (line_buf[len - 1] == '\n' || line_buf[len - 1] == '\r')) line_buf[--len] = '\0';
            /* Expand tabs to 4 spaces for clean rendering */
            char clean[256];
            size_t w = 0;
            for (size_t i = 0; i < len && w + 1 < sizeof(clean); i++) {
                if (line_buf[i] == '\t') {
                    for (int t = 0; t < 4 && w + 1 < sizeof(clean); t++) clean[w++] = ' ';
                } else {
                    clean[w++] = line_buf[i];
                }
            }
            clean[w] = '\0';
            snprintf(ov->snippet[ov->snippet_count], sizeof(ov->snippet[0]), "%s", clean);
            ov->snippet_line_no[ov->snippet_count] = cur;
            ov->snippet_count++;
        }
        if (cur > end_ln) break;
    }
    fclose(f);
}

static void populate_compile_error_overlay(int failed_gen, int kept_gen, const char *err_text) {
    memset(&g_overlay, 0, sizeof(g_overlay));
    g_overlay.active = 1;
    g_overlay.is_runtime_crash = 0;
    g_overlay.failed_gen = failed_gen;
    g_overlay.kept_gen = kept_gen;
    snprintf(g_overlay.title, sizeof(g_overlay.title),
             "COMPILE DIAGNOSTIC   (gen %d  ->  kept gen %d)", failed_gen, kept_gen);

    /* Split error lines and extract first file:line for source snippet */
    const char *p = err_text ? err_text : "Unknown compile error";
    char first_file[256] = "";
    int first_line = 0;
    while (*p && g_overlay.bt_count < MAX_BT_FRAMES) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n > 0) {
            if (n >= sizeof(g_overlay.bt_lines[0])) n = sizeof(g_overlay.bt_lines[0]) - 1;
            memcpy(g_overlay.bt_lines[g_overlay.bt_count], p, n);
            g_overlay.bt_lines[g_overlay.bt_count][n] = '\0';
            if (first_line == 0) {
                /* Parse "path/file.c:123: error: ..." */
                const char *c1 = strchr(g_overlay.bt_lines[g_overlay.bt_count], ':');
                if (c1 && c1 > g_overlay.bt_lines[g_overlay.bt_count]) {
                    int ln = atoi(c1 + 1);
                    if (ln > 0 && strstr(g_overlay.bt_lines[g_overlay.bt_count], "error:")) {
                        size_t fn = (size_t)(c1 - g_overlay.bt_lines[g_overlay.bt_count]);
                        if (fn >= sizeof(first_file)) fn = sizeof(first_file) - 1;
                        memcpy(first_file, g_overlay.bt_lines[g_overlay.bt_count], fn);
                        first_file[fn] = '\0';
                        first_line = ln;
                        snprintf(g_overlay.summary, sizeof(g_overlay.summary), "%s", g_overlay.bt_lines[g_overlay.bt_count]);
                    }
                }
            }
            g_overlay.bt_count++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (!g_overlay.summary[0] && g_overlay.bt_count > 0) {
        snprintf(g_overlay.summary, sizeof(g_overlay.summary), "%s", g_overlay.bt_lines[0]);
    }
    if (first_line > 0) load_source_snippet(&g_overlay, first_file, first_line);
}

static void render_crash_overlay(int win_w, int win_h) {
    if (!g_overlay.active) return;

    /* Subtle backdrop dim */
    gl_draw_rect(0, 0, (float)win_w, (float)win_h, (mu_Color){0, 0, 0, 115});

    float font_sz = 15.0f;
    float small_sz = 13.0f;
    float line_h = 20.0f;
    float pad = 16.0f;
    float hdr_h = 36.0f;

    float box_w = (float)win_w * 0.78f;
    if (box_w > 880.0f) box_w = 880.0f;
    if (box_w < 460.0f) box_w = (float)win_w - 32.0f;

    float snippet_h = g_overlay.snippet_count > 0 ? (26.0f + g_overlay.snippet_count * line_h + 12.0f) : 0.0f;
    int shown_bt = g_overlay.bt_count < 10 ? g_overlay.bt_count : 10;
    float bt_h = shown_bt > 0 ? (26.0f + shown_bt * line_h + 12.0f) : 0.0f;
    float box_h = hdr_h + pad + 26.0f + (snippet_h > 0 ? snippet_h + 10.0f : 0.0f) +
                  (bt_h > 0 ? bt_h + 10.0f : 0.0f) + 28.0f + pad;
    if (box_h > (float)win_h - 40.0f) box_h = (float)win_h - 40.0f;

    float bx = floorf(((float)win_w - box_w) * 0.5f);
    float by = floorf(((float)win_h - box_h) * 0.5f);

    mu_Color accent = g_overlay.is_runtime_crash
        ? (mu_Color){ 86, 138, 198, 255}
        : (mu_Color){126, 138, 156, 255};
    mu_Color hdr_bg = g_overlay.is_runtime_crash
        ? (mu_Color){ 40,  50,  64, 255}
        : (mu_Color){ 44,  48,  56, 255};

    /* Window body + border */
    gl_draw_rect(bx, by, box_w, box_h, (mu_Color){26, 29, 35, 252});
    gl_draw_rect(bx, by, box_w, hdr_h, hdr_bg);
    gl_draw_rect_outline(bx, by, box_w, box_h, accent);
    gl_draw_text(&g_font_bold, bx + pad, by + 9.0f, font_sz, g_overlay.title, (mu_Color){236, 240, 246, 255});

    /* Close button [x] */
    float cb_w = 28.0f, cb_h = 22.0f;
    float cb_x = bx + box_w - cb_w - 8.0f;
    float cb_y = by + (hdr_h - cb_h) * 0.5f;
    g_overlay.close_btn_x = cb_x; g_overlay.close_btn_y = cb_y;
    g_overlay.close_btn_w = cb_w; g_overlay.close_btn_h = cb_h;
    gl_draw_rect(cb_x, cb_y, cb_w, cb_h, (mu_Color){0, 0, 0, 55});
    gl_draw_rect_outline(cb_x, cb_y, cb_w, cb_h, (mu_Color){160, 170, 185, 110});
    gl_draw_text(&g_font_bold, cb_x + 9.0f, cb_y + 3.0f, small_sz, "x", (mu_Color){220, 226, 234, 255});

    float cy = by + hdr_h + pad;
    float inner_w = box_w - pad * 2.0f;

    /* Summary line */
    gl_draw_text(&g_font_bold, bx + pad, cy, font_sz, g_overlay.summary, (mu_Color){224, 230, 238, 255});
    cy += 26.0f;

    /* Source code context box */
    if (g_overlay.snippet_count > 0) {
        gl_draw_rect(bx + pad, cy, inner_w, snippet_h, (mu_Color){17, 19, 24, 255});
        gl_draw_rect_outline(bx + pad, cy, inner_w, snippet_h, (mu_Color){58, 63, 72, 255});
        char src_hdr[300];
        snprintf(src_hdr, sizeof(src_hdr), "Source: %s:%d", g_overlay.src_file, g_overlay.src_line);
        gl_draw_text(&g_font_bold, bx + pad + 10.0f, cy + 5.0f, small_sz, src_hdr, (mu_Color){140, 184, 232, 255});
        float sy = cy + 26.0f;
        for (int i = 0; i < g_overlay.snippet_count; i++) {
            int is_hit = (g_overlay.snippet_line_no[i] == g_overlay.src_line);
            if (is_hit) {
                gl_draw_rect(bx + pad + 1.0f, sy - 1.0f, inner_w - 2.0f, line_h, (mu_Color){72, 130, 200, 56});
                gl_draw_rect(bx + pad + 1.0f, sy - 1.0f, 3.0f, line_h, (mu_Color){96, 162, 232, 255});
            }
            char lbuf[300];
            snprintf(lbuf, sizeof(lbuf), "%s%4d | %s", is_hit ? "> " : "  ", g_overlay.snippet_line_no[i], g_overlay.snippet[i]);
            mu_Color lc = is_hit ? (mu_Color){240, 244, 250, 255} : (mu_Color){168, 176, 188, 255};
            gl_draw_text(is_hit ? &g_font_bold : &g_font_reg, bx + pad + 8.0f, sy + 2.0f, small_sz, lbuf, lc);
            sy += line_h;
        }
        cy += snippet_h + 10.0f;
    }

    /* Stack trace / diagnostics box */
    if (shown_bt > 0) {
        gl_draw_rect(bx + pad, cy, inner_w, bt_h, (mu_Color){17, 19, 24, 255});
        gl_draw_rect_outline(bx + pad, cy, inner_w, bt_h, (mu_Color){58, 63, 72, 255});
        gl_draw_text(&g_font_bold, bx + pad + 10.0f, cy + 5.0f, small_sz,
                     g_overlay.is_runtime_crash ? "Stack Trace:" : "Compiler Diagnostics:",
                     (mu_Color){140, 184, 232, 255});
        float ty = cy + 26.0f;
        for (int i = 0; i < shown_bt; i++) {
            mu_Color tc = (i == 0) ? (mu_Color){232, 237, 244, 255} : (mu_Color){178, 186, 198, 255};
            gl_draw_text(&g_font_reg, bx + pad + 10.0f, ty + 2.0f, small_sz, g_overlay.bt_lines[i], tc);
            ty += line_h;
        }
        cy += bt_h + 10.0f;
    }

    /* Footer */
    char footer[320];
    snprintf(footer, sizeof(footer), "Save src_c/app.c to auto-reload and clear   |   Esc to dismiss   |   Log: %s", g_status_path);
    gl_draw_text(&g_font_reg, bx + pad, by + box_h - 24.0f, 12.0f, footer, (mu_Color){145, 152, 165, 255});
}

/* ---- Crash Recovery via libtcc tcc_setjmp + tcc_set_backtrace_func (exact file:line!) ---- */
typedef struct {
    void *pc;
    char  file[256];
    int   line;
    char  func[128];
    char  msg[128];
} BtFrame;

static jmp_buf g_tcc_jmp;
static BtFrame g_bt_frames[MAX_BT_FRAMES];
static int     g_bt_count = 0;
static char    g_bt_msg[128];

#ifdef USE_LIBTCC_JIT
static int tcc_bt_cb(void *udata, void *pc, const char *file, int line, const char *func, const char *msg) {
    (void)udata;
    /* Deduplicate second pass when -b BCHECK is followed by generic RUNTIME ERROR */
    if (g_bt_msg[0] && strncmp(g_bt_msg, "BCHECK:", 7) == 0 && msg && strncmp(msg, "RUNTIME ERROR", 13) == 0) {
        return 0;
    }
    if (msg && msg[0] && !g_bt_msg[0]) {
        snprintf(g_bt_msg, sizeof(g_bt_msg), "%s", msg);
    }
    if (g_bt_count < MAX_BT_FRAMES) {
        BtFrame *fr = &g_bt_frames[g_bt_count++];
        fr->pc = pc;
        snprintf(fr->file, sizeof(fr->file), "%s", file ? file : "");
        fr->line = line;
        snprintf(fr->func, sizeof(fr->func), "%s", func ? func : "");
        snprintf(fr->msg, sizeof(fr->msg), "%s", msg ? msg : "");
    }
    return g_bt_count < MAX_BT_FRAMES ? 1 : 0;
}
#endif

static void record_and_emit_runtime_crash(int failed_gen, int rolled_back_gen) {
    /* 1. Populate human-facing in-app crash popup */
    memset(&g_overlay, 0, sizeof(g_overlay));
    g_overlay.active = 1;
    g_overlay.is_runtime_crash = 1;
    g_overlay.failed_gen = failed_gen;
    g_overlay.kept_gen = rolled_back_gen;
    snprintf(g_overlay.title, sizeof(g_overlay.title),
             "CAUGHT TRAP   (gen %d  ->  rolled back to gen %d)", failed_gen, rolled_back_gen);

    const char *fault_msg = g_bt_msg[0] ? g_bt_msg : "Runtime exception";
    const char *hit_file = NULL;
    int hit_line = 0;
    const char *hit_func = NULL;

    for (int i = 0; i < g_bt_count && i < MAX_BT_FRAMES; i++) {
        BtFrame *fr = &g_bt_frames[i];
        if (!hit_file && fr->file[0] && fr->line > 0) {
            hit_file = fr->file;
            hit_line = fr->line;
            hit_func = fr->func[0] ? fr->func : "?";
        }
        if (fr->file[0] && fr->line > 0) {
            snprintf(g_overlay.bt_lines[g_overlay.bt_count++], sizeof(g_overlay.bt_lines[0]),
                     "#%d  %s()  at %s:%d  (%p)", i, fr->func[0] ? fr->func : "?", fr->file, fr->line, fr->pc);
        } else {
            Dl_info dli;
            if (dladdr(fr->pc, &dli) && dli.dli_sname) {
                long off = (char *)fr->pc - (char *)dli.dli_saddr;
                snprintf(g_overlay.bt_lines[g_overlay.bt_count++], sizeof(g_overlay.bt_lines[0]),
                         "#%d  %s+0x%lx  (%p)", i, dli.dli_sname, (unsigned long)off, fr->pc);
            } else {
                snprintf(g_overlay.bt_lines[g_overlay.bt_count++], sizeof(g_overlay.bt_lines[0]),
                         "#%d  %s  (%p)", i, fr->func[0] ? fr->func : "jit_frame", fr->pc);
            }
        }
    }

    if (hit_file && hit_line > 0) {
        snprintf(g_overlay.summary, sizeof(g_overlay.summary),
                 "%s  in %s()  at %s:%d", fault_msg, hit_func, hit_file, hit_line);
        load_source_snippet(&g_overlay, hit_file, hit_line);
    } else {
        snprintf(g_overlay.summary, sizeof(g_overlay.summary), "%s", fault_msg);
    }

    /* 2. Emit plain-text crash report to stderr + status log/pipe */
    FILE *outs[2] = { stderr, g_status_fp };
    for (int o = 0; o < 2; o++) {
        FILE *fp = outs[o];
        if (!fp) continue;
        fprintf(fp, "RUNTIME_CRASH gen=%d rolled_back_to=%d loc=%s:%d func=%s msg=%s\n",
                failed_gen, rolled_back_gen,
                hit_file ? hit_file : "?", hit_line,
                hit_func ? hit_func : "?", fault_msg);
        for (int k = 0; k < g_overlay.snippet_count; k++) {
            if (g_overlay.snippet_line_no[k] == hit_line) {
                fprintf(fp, "  src: %s\n", g_overlay.snippet[k]);
                break;
            }
        }
        for (int i = 0; i < g_overlay.bt_count; i++) {
            fprintf(fp, "  %s\n", g_overlay.bt_lines[i]);
        }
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
    /* Strip C comments so marshal_parser_from_c_code() never hangs on inline struct comments */
    for (size_t i = 0; i < got; i++) {
        if (b[i] == '/' && i + 1 < got && b[i + 1] == '*') {
            b[i] = ' ';
            b[i + 1] = ' ';
            i += 2;
            while (i < got) {
                if (b[i] == '*' && i + 1 < got && b[i + 1] == '/') {
                    b[i] = ' ';
                    b[i + 1] = ' ';
                    i++;
                    break;
                }
                if (b[i] != '\n') b[i] = ' ';
                i++;
            }
        } else if (b[i] == '/' && i + 1 < got && b[i + 1] == '/') {
            while (i < got && b[i] != '\n') {
                b[i] = ' ';
                i++;
            }
        }
    }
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

/* ---- Virtual Memory Guard Pages, Double-Buffered Frame Arena & Read-Only SystemInfo ---- */
#define FRAME_ARENA_SIZE (256 * 1024)

static void *vm_alloc_guarded(size_t payload_bytes, size_t *out_payload_aligned, size_t *out_total_bytes) {
    long ps = sysconf(_SC_PAGESIZE);
    size_t page = ps > 0 ? (size_t)ps : 4096;
    size_t aligned = (payload_bytes + page - 1) & ~(page - 1);
    size_t total = aligned + page; /* trailing PROT_NONE guard page */
    void *mem = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return NULL;
    mprotect((unsigned char *)mem + aligned, page, PROT_NONE);
    if (out_payload_aligned) *out_payload_aligned = aligned;
    if (out_total_bytes)     *out_total_bytes     = total;
    return mem;
}

/* ---- Generic VM Guard Allocator & Eskil-Style Extension Registry ---- */
void *platform_vm_alloc_guarded(usize payload_bytes, usize *out_aligned, usize *out_total) {
    size_t al = 0, tot = 0;
    void *p = vm_alloc_guarded((size_t)payload_bytes, &al, &tot);
    if (out_aligned) *out_aligned = (usize)al;
    if (out_total)   *out_total   = (usize)tot;
    return p;
}

void platform_vm_protect(void *ptr, usize aligned_bytes, int writable) {
    if (ptr && aligned_bytes > 0) {
        mprotect(ptr, (size_t)aligned_bytes, writable ? (PROT_READ | PROT_WRITE) : PROT_READ);
    }
}

typedef struct {
    char   name[64];
    void  *vtable;
    usize  vtable_size;
    void  *extra_region;
    usize  extra_size;
} HostExtension;

static HostExtension g_extensions[16];
static int           g_extension_count = 0;

void platform_register_extension(const char *name, void *ext_vtable, usize vtable_size,
                                 void *extra_region, usize extra_size) {
    if (!name || !ext_vtable || g_extension_count >= 16) return;
    HostExtension *e = &g_extensions[g_extension_count++];
    snprintf(e->name, sizeof(e->name), "%s", name);
    e->vtable       = ext_vtable;
    e->vtable_size  = vtable_size;
    e->extra_region = extra_region;
    e->extra_size   = extra_size;
}

static void *host_get_extension(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_extension_count; i++) {
        if (strcmp(g_extensions[i].name, name) == 0) return g_extensions[i].vtable;
    }
    return NULL;
}

static U8    *g_frame_arenas[2]  = { NULL, NULL };
static size_t g_frame_arena_al   = 0;
static size_t g_frame_arena_tot  = 0;
static int    g_frame_arena_idx  = 0;

/* Plugin paths configured via --app <dir> */
static char g_app_dir[256]        = "apps/demo";
static char g_app_c_path[320]     = "apps/demo/app.c";
static char g_app_state_path[320] = "apps/demo/app_state.h";

/* ---- Background Clang Static Checker (non-blocking pthread) ---- */
static pthread_mutex_t g_clang_mu = PTHREAD_MUTEX_INITIALIZER;
static int             g_clang_done = 0;
static int             g_clang_warns = 0;
static int             g_clang_errs = 0;
static int             g_clang_gen = 0;
static char            g_clang_sample[2048] = "";
static volatile int    g_clang_dirty_redraw = 0;

static void *bg_clang_worker(void *arg) {
    int gen = (int)(intptr_t)arg;
    char cmd[640];
    snprintf(cmd, sizeof(cmd),
             "clang -fsyntax-only -Wall -Wextra -Wshadow -Wconversion "
             "-Ivendor/unravel -Ivendor/c_deps -Isdk -I%s %s 2>&1",
             g_app_dir, g_app_c_path);
    FILE *p = popen(cmd, "r");
    if (!p) return NULL;
    int warns = 0, errs = 0;
    char line[512];
    char sample[2048] = "";
    size_t slen = 0;
    while (fgets(line, sizeof(line), p)) {
        if (strstr(line, ": warning:")) {
            warns++;
            if (slen + strlen(line) + 4 < sizeof(sample)) {
                slen += (size_t)snprintf(sample + slen, sizeof(sample) - slen, "  %s", line);
            }
        } else if (strstr(line, ": error:")) {
            errs++;
            if (slen + strlen(line) + 4 < sizeof(sample)) {
                slen += (size_t)snprintf(sample + slen, sizeof(sample) - slen, "  %s", line);
            }
        }
    }
    pclose(p);

    pthread_mutex_lock(&g_clang_mu);
    if (gen >= g_clang_gen) {
        g_clang_gen   = gen;
        g_clang_warns = warns;
        g_clang_errs  = errs;
        snprintf(g_clang_sample, sizeof(g_clang_sample), "%s", sample);
        g_clang_done  = 1;
        g_clang_dirty_redraw = 1;
    }
    pthread_mutex_unlock(&g_clang_mu);

    FILE *outs[2] = { stdout, g_status_fp };
    for (int o = 0; o < 2; o++) {
        if (!outs[o]) continue;
        fprintf(outs[o], "STATIC_CHECK gen=%d warnings=%d errors=%d\n", gen, warns, errs);
        if (sample[0]) fputs(sample, outs[o]);
        fflush(outs[o]);
    }
    return NULL;
}

static void start_bg_clang_check(int gen) {
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, bg_clang_worker, (void *)(intptr_t)gen) == 0) {
        /* detached */
    }
    pthread_attr_destroy(&attr);
}

static void render_clang_badge(int win_w, int win_h) {
    pthread_mutex_lock(&g_clang_mu);
    int done = g_clang_done, w = g_clang_warns, e = g_clang_errs;
    pthread_mutex_unlock(&g_clang_mu);
    if (!done) return;

    char txt[64];
    if (e > 0)      snprintf(txt, sizeof(txt), "clang: %d err, %d warn", e, w);
    else if (w > 0) snprintf(txt, sizeof(txt), "clang: %d warn", w);
    else            snprintf(txt, sizeof(txt), "clang: clean");

    float sz = 12.0f;
    float tw = host_measure_text(0, sz, txt, (int)strlen(txt));
    float bw = ceilf(tw + 14.0f), bh = 20.0f;
    float bx = (float)win_w - bw - 10.0f;
    float by = (float)win_h - bh - 8.0f;
    mu_Color border = (e > 0 || w > 0) ? (mu_Color){92, 128, 172, 220} : (mu_Color){58, 63, 72, 200};
    mu_Color fg     = (e > 0 || w > 0) ? (mu_Color){206, 220, 238, 255} : (mu_Color){145, 155, 168, 220};
    gl_draw_rect(bx, by, bw, bh, (mu_Color){22, 25, 30, 225});
    gl_draw_rect_outline(bx, by, bw, bh, border);
    gl_draw_text(&g_font_reg, bx + 7.0f, by + 4.0f, sz, txt, fg);
}

/* ---- Portable Localhost UDP Control Port (127.0.0.1, Text + Marshal Binary + C eval) ---- */
static int g_udp_fd   = -1;
static int g_udp_port = 9876;

static int udp_port_init(int port) {
    if (port <= 0) return -1;
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_UDP);
    if (fd < 0) return -1;
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void udp_reply_str(const struct sockaddr_in *peer, socklen_t peer_len, const char *buf, size_t len) {
    if (g_udp_fd < 0 || !peer) return;
    if (len > 60000) len = 60000; /* keep safely under 64 KB loopback UDP datagram limit */
    sendto(g_udp_fd, buf, len, 0, (const struct sockaddr *)peer, peer_len);
}

/* ---- Agent Discoverability: Levenshtein "Did you mean" + Progressive Help ---- */
static int levenshtein_dist(const char *a, const char *b) {
    int la = (int)strlen(a), lb = (int)strlen(b);
    if (la > 63) la = 63;
    if (lb > 63) lb = 63;
    int prev[64], cur[64];
    for (int j = 0; j <= lb; j++) prev[j] = j;
    for (int i = 1; i <= la; i++) {
        cur[0] = i;
        for (int j = 1; j <= lb; j++) {
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            int del = prev[j] + 1;
            int ins = cur[j - 1] + 1;
            int sub = prev[j - 1] + cost;
            int m = del < ins ? del : ins;
            cur[j] = m < sub ? m : sub;
        }
        memcpy(prev, cur, (size_t)(lb + 1) * sizeof(int));
    }
    return prev[lb];
}

static const char *suggest_closest(const char *got, const char *const *candidates, int count) {
    const char *best = NULL;
    int best_d = 4; /* suggest only if within edit distance <= 3 */
    for (int i = 0; i < count; i++) {
        int d = levenshtein_dist(got, candidates[i]);
        if (d < best_d) { best_d = d; best = candidates[i]; }
    }
    return best;
}

static void print_cli_usage(FILE *fp) {
    fprintf(fp,
        "live_platform - Live-C libtcc JIT application host (5 ms reloads, -b bounds, UDP RPC)\n"
        "USAGE:\n"
        "  ./live_platform [--app <dir>] [--udp-port <port>] [--status-out <path>] [--no-bounds] [--jit-bench] [--help|--usage]\n"
        "FLAGS:\n"
        "  --app <dir>         Plugin directory containing app.c and app_state.h (default: apps/demo)\n"
        "  --udp-port <port>   Localhost UDP control port on 127.0.0.1 (default: 9876, 0=disable)\n"
        "  --status-out <path> Plain-text status/crash log file (default: /tmp/infoapp_jit_status.log)\n"
        "  --no-bounds         Disable libtcc -b bounds checking (default: ON)\n"
        "  --jit-bench         Run 4 in-memory JIT compiles and exit\n"
        "  --help, --usage     Print this compact index and exit\n"
        "UDP COMMANDS (use `./ctl help` or send `help` to 127.0.0.1:<port>):\n"
        "  ping | reload | eval <C> | input click|scroll|key | screenshot <path.png> | dump state|layout | warnings | help [cmd]\n");
}

static int keysym_to_keycode(KeySym ks) {
    if (ks >= XK_a && ks <= XK_z) return (int)('a' + (ks - XK_a));
    if (ks >= XK_A && ks <= XK_Z) return (int)('a' + (ks - XK_A));
    if (ks >= XK_0 && ks <= XK_9) return (int)('0' + (ks - XK_0));
    switch (ks) {
        case XK_Left:      return KEY_LEFT;
        case XK_Right:     return KEY_RIGHT;
        case XK_Up:        return KEY_UP;
        case XK_Down:      return KEY_DOWN;
        case XK_space:     return KEY_SPACE;
        case XK_Return:
        case XK_KP_Enter:  return KEY_ENTER;
        case XK_Escape:    return KEY_ESCAPE;
        case XK_BackSpace: return KEY_BACKSPACE;
        case XK_Tab:       return KEY_TAB;
        case XK_Shift_L:
        case XK_Shift_R:   return KEY_SHIFT;
        case XK_Control_L:
        case XK_Control_R: return KEY_CTRL;
        case XK_Alt_L:
        case XK_Alt_R:     return KEY_ALT;
        default:           return KEY_NONE;
    }
}

static int keyname_to_keycode(const char *name) {
    if (!name || !name[0]) return KEY_NONE;
    if (name[1] == '\0') {
        char c = name[0];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return (int)(unsigned char)c;
        if (c == ' ') return KEY_SPACE;
        return KEY_NONE;
    }
    if (strcasecmp(name, "left") == 0)      return KEY_LEFT;
    if (strcasecmp(name, "right") == 0)     return KEY_RIGHT;
    if (strcasecmp(name, "up") == 0)        return KEY_UP;
    if (strcasecmp(name, "down") == 0)      return KEY_DOWN;
    if (strcasecmp(name, "space") == 0)     return KEY_SPACE;
    if (strcasecmp(name, "enter") == 0 || strcasecmp(name, "return") == 0) return KEY_ENTER;
    if (strcasecmp(name, "esc") == 0 || strcasecmp(name, "escape") == 0)   return KEY_ESCAPE;
    if (strcasecmp(name, "backspace") == 0) return KEY_BACKSPACE;
    if (strcasecmp(name, "tab") == 0)       return KEY_TAB;
    if (strcasecmp(name, "shift") == 0)     return KEY_SHIFT;
    if (strcasecmp(name, "ctrl") == 0)      return KEY_CTRL;
    if (strcasecmp(name, "alt") == 0)       return KEY_ALT;
    return KEY_NONE;
}

static void key_mask_set(U32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] |= (1u << (k & 31));
}
static void key_mask_clear(U32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] &= ~(1u << (k & 31));
}
static int key_mask_get(const U32 mask[4], int k) {
    if (k <= 0 || k >= 128) return 0;
    return (mask[k >> 5] & (1u << (k & 31))) != 0;
}

static void ctl_write_help(FILE *out, const char *topic) {
    if (!topic || !topic[0]) {
        fprintf(out,
            "OK commands=ping,reload,eval,input,screenshot,dump,warnings,help\n"
            "  ping                     Check liveness, active app, gen, bounds, overlay state\n"
            "  reload                   Compile app.c (+ Marshal migrate + crash replay) synchronously\n"
            "  eval <C snippet>         Compile & run C inside live app (st, arena, ctx, host, procs, in, out)\n"
            "  input click <x> <y>      Inject left mouse click at window coordinates\n"
            "  input scroll <dx> <dy>   Inject scroll wheel delta\n"
            "  input key <name>         Inject key press (left,right,up,down,space,enter,esc,shift,a-z,0-9)\n"
            "  screenshot <path.png>    Render fresh frame and save PNG (or PPM if .ppm)\n"
            "  dump state               Marshal print of live AppState fields\n"
            "  dump layout [all|text|rects]  Dump microui draw commands (default: all)\n"
            "  warnings                 Return latest async clang -Wall/-Wextra/-Wshadow/-Wconversion check\n"
            "  help <cmd>               Detailed syntax and example for a single command\n"
            "END\n");
        return;
    }
    if (strcmp(topic, "reload") == 0) {
        fprintf(out, "OK cmd=reload\n  syntax: reload\n  reply:  OK gen=<N> compile_ms=<ms> bounds=<0|1> state_migrated=<0|1> migrate_ms=<ms> state_bytes=<B> repro_fixed=<0|1>\n  errors: ERR compile_error ... END | ERR runtime_crash ... END\nEND\n");
    } else if (strcmp(topic, "eval") == 0) {
        fprintf(out, "OK cmd=eval\n  syntax: eval <C statements>\n  vars:   AppState *st, Arena *arena, mu_Context *ctx, const HostAPI *host, PluginProcs *procs, FrameInput *in, StrBuf *out\n  example: eval sb_cstr(out, \"font=\"); sb_f64(out, st->font_px, 0);\nEND\n");
    } else if (strcmp(topic, "screenshot") == 0) {
        fprintf(out, "OK cmd=screenshot\n  syntax: screenshot <path.png|path.ppm>\n  reply:  OK path=<path> w=<w> h=<h>\n  example: screenshot /tmp/view.png\nEND\n");
    } else if (strcmp(topic, "dump") == 0) {
        fprintf(out, "OK cmd=dump\n  syntax: dump state | dump layout [all|text|rects]\n  example: dump layout text\nEND\n");
    } else if (strcmp(topic, "input") == 0) {
        fprintf(out, "OK cmd=input\n  syntax: input click <x:int> <y:int> | input scroll <dx:float> <dy:float> | input key <name>\n  example: input key left\nEND\n");
    } else if (strcmp(topic, "warnings") == 0) {
        fprintf(out, "OK cmd=warnings\n  syntax: warnings\n  reply:  OK gen=<N> warnings=<W> errors=<E> (+ indented clang diagnostics) END\nEND\n");
    } else if (strcmp(topic, "ping") == 0) {
        fprintf(out, "OK cmd=ping\n  syntax: ping\n  reply:  OK pong app=<dir> gen=<N> bounds=<0|1> overlay=<0|1>\nEND\n");
    } else {
        static const char *const CMDS[] = {"ping","reload","eval","input","screenshot","dump","warnings","help"};
        const char *sug = suggest_closest(topic, CMDS, 8);
        fprintf(out, "ERR unknown_topic got=%s%s%s valid=ping,reload,eval,input,screenshot,dump,warnings,help\n",
                topic, sug ? " did_you_mean=" : "", sug ? sug : "");
    }
}

static int save_framebuffer_image(const char *path, int w, int h) {
    if (!path || !path[0] || w <= 0 || h <= 0) return 0;
    size_t row_bytes = (size_t)w * 3;
    unsigned char *pix = (unsigned char *)malloc(row_bytes * (size_t)h);
    if (!pix) return 0;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pix);

    size_t plen = strlen(path);
    int is_ppm = (plen >= 4 && strcmp(path + plen - 4, ".ppm") == 0);
    int ok = 0;
    if (is_ppm) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; y--) fwrite(pix + (size_t)y * row_bytes, 1, row_bytes, f);
            fclose(f);
            ok = 1;
        }
    } else {
        stbi_flip_vertically_on_write(1);
        ok = stbi_write_png(path, w, h, 3, pix, w * 3) != 0;
    }
    free(pix);
    return ok;
}

static void ctl_write_layout_dump(FILE *out, mu_Context *ctx, int mode) {
    /* mode: 0=all, 1=text only, 2=rects only */
    int count = 0;
    mu_Command *cmd = NULL;
    while (mu_next_command(ctx, &cmd)) {
        if ((mode == 0 && (cmd->type == MU_COMMAND_RECT || cmd->type == MU_COMMAND_TEXT || cmd->type == MU_COMMAND_CLIP)) ||
            (mode == 1 && cmd->type == MU_COMMAND_TEXT) ||
            (mode == 2 && cmd->type == MU_COMMAND_RECT)) count++;
    }
    fprintf(out, "OK cmds=%d\n", count);
    cmd = NULL;
    while (mu_next_command(ctx, &cmd)) {
        if (cmd->type == MU_COMMAND_RECT && (mode == 0 || mode == 2)) {
            mu_Rect r = cmd->rect.rect;
            mu_Color c = cmd->rect.color;
            fprintf(out, "  rect %d %d %d %d #%02x%02x%02x\n", r.x, r.y, r.w, r.h, c.r, c.g, c.b);
        } else if (cmd->type == MU_COMMAND_TEXT && (mode == 0 || mode == 1)) {
            fprintf(out, "  text %d %d %s\n", cmd->text.pos.x, cmd->text.pos.y, cmd->text.str);
        } else if (cmd->type == MU_COMMAND_CLIP && mode == 0) {
            mu_Rect r = cmd->clip.rect;
            fprintf(out, "  clip %d %d %d %d\n", r.x, r.y, r.w, r.h);
        }
    }
    fprintf(out, "END\n");
}

static void ctl_write_state_dump(FILE *out, const char *schema, const void *state) {
    if (!schema || !state) {
        fprintf(out, "ERR no_state\n");
        return;
    }
    MarshalHandleHeader *from = marshal_parser_from_c_code((char *)schema, 0, TRUE);
    MarshalHandleHeader *to   = marshal_parser_from_c_code((char *)schema, 0, FALSE);
    if (!from || !to) {
        if (from) marshal_handle_free(from);
        if (to)   marshal_handle_free(to);
        fprintf(out, "ERR marshal_parse_failed\n");
        return;
    }
    void *cache = marshal_transform_create(from, to, TRUE, FALSE);
    if (!cache || !marshal_transform(cache, from, to, (uint8 *)state, NULL)) {
        if (cache) marshal_transform_destroy(cache);
        marshal_handle_free(from);
        marshal_handle_free(to);
        fprintf(out, "ERR marshal_transform_failed\n");
        return;
    }
    marshal_transform_destroy(cache);
    marshal_handle_free(from);
    fprintf(out, "OK\n");
    marshal_print(to, out, FALSE);
    fprintf(out, "END\n");
    marshal_handle_free(to);
}

/* ---- libtcc In-Memory JIT Compiler + On-the-Fly C eval ---- */
#ifdef USE_LIBTCC_JIT
typedef void (*TccBoundNewRegionFn)(void *p, size_t size);
static TCCState           *g_tcc_states[128];
static TccBoundNewRegionFn g_tcc_bound_reg[128];
static int                 g_tcc_count = 0;
static int                 g_use_bounds = 1;
static struct timespec     g_app_mtim  = {0, 0};
static struct timespec     g_state_mtim = {0, 0};
static char                g_jit_err_buf[4096];
static size_t              g_jit_err_len = 0;

static void register_jit_bounds_state(TccBoundNewRegionFn reg, void *app_state, U64 app_state_sz,
                                      mu_Context *mu_ctx, const HostAPI *host_api, Arena *frame_arena) {
    if (!g_use_bounds || !reg) return;
    if (app_state && app_state_sz > 0) reg(app_state, (size_t)app_state_sz);
    for (int i = 0; i < g_extension_count; i++) {
        if (g_extensions[i].vtable && g_extensions[i].vtable_size > 0)
            reg(g_extensions[i].vtable, (size_t)g_extensions[i].vtable_size);
        if (g_extensions[i].extra_region && g_extensions[i].extra_size > 0)
            reg(g_extensions[i].extra_region, (size_t)g_extensions[i].extra_size);
    }
    if (mu_ctx)                        reg(mu_ctx, sizeof(mu_Context));
    if (host_api)                      reg((void *)host_api, sizeof(HostAPI));
    if (frame_arena)                   reg(frame_arena, sizeof(Arena));
    if (g_frame_arenas[0])             reg(g_frame_arenas[0], FRAME_ARENA_SIZE);
    if (g_frame_arenas[1])             reg(g_frame_arenas[1], FRAME_ARENA_SIZE);
}

static void register_jit_bounds(int gen, void *app_state, U64 app_state_sz,
                                mu_Context *mu_ctx, const HostAPI *host_api, Arena *frame_arena) {
    if (!g_use_bounds || gen <= 0 || gen > g_tcc_count) return;
    register_jit_bounds_state(g_tcc_bound_reg[gen - 1], app_state, app_state_sz, mu_ctx, host_api, frame_arena);
}

static void bind_host_mu_symbols(TCCState *s) {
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
    SYM(mu_next_command);
    #undef SYM
}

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

static int jit_compile_app(PluginProcs *procs, double *out_ms) {
    double t0 = now_sec();
    g_jit_err_buf[0] = '\0';
    g_jit_err_len = 0;

    TCCState *s = tcc_new();
    if (!s) return 0;

    tcc_set_error_func(s, NULL, tcc_err_cb);
    tcc_set_options(s, g_use_bounds ? "-b -bt 16" : "-g -bt 16");
    tcc_set_backtrace_func(s, NULL, tcc_bt_cb);
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "vendor/unravel");
    tcc_add_include_path(s, "vendor/c_deps");
    tcc_add_include_path(s, "sdk");
    tcc_add_include_path(s, g_app_dir);
    tcc_set_lib_path(s, "/home/munashe/.local/lib/tcc");
    bind_host_mu_symbols(s);

    if (tcc_add_file(s, g_app_c_path) == -1 || tcc_relocate(s) < 0) {
        double ms = (now_sec() - t0) * 1000.0;
        if (out_ms) *out_ms = ms;
        tcc_delete(s);
        return 0;
    }

    procs->api_version = tcc_get_symbol(s, "app_api_version");
    procs->state_size  = tcc_get_symbol(s, "app_state_size");
    procs->init        = tcc_get_symbol(s, "app_init");
    procs->reloaded    = tcc_get_symbol(s, "app_reloaded");
    procs->step        = tcc_get_symbol(s, "app_step");
    procs->shutdown    = tcc_get_symbol(s, "app_shutdown");

    if (!procs->state_size || !procs->init || !procs->reloaded || !procs->step || !procs->shutdown) {
        tcc_delete(s);
        return 0;
    }
    if (procs->api_version && procs->api_version() != PLATFORM_PLUGIN_API_VERSION) {
        snprintf(g_jit_err_buf, sizeof(g_jit_err_buf), "plugin api_version mismatch (%u != %u)",
                 procs->api_version(), PLATFORM_PLUGIN_API_VERSION);
        tcc_delete(s);
        return 0;
    }

    if (g_tcc_count < 128) {
        g_tcc_states[g_tcc_count]    = s;
        g_tcc_bound_reg[g_tcc_count] = (TccBoundNewRegionFn)tcc_get_symbol(s, "__bound_new_region");
        g_tcc_count++;
    }
    double ms = (now_sec() - t0) * 1000.0;
    if (out_ms) *out_ms = ms;
    return 1;
}

typedef void (*EvalEntryFn)(void *st, Arena *arena, mu_Context *ctx, const HostAPI *host,
                            PluginProcs *procs, FrameInput *in, StrBuf *out);

static void jit_eval_c_snippet(const char *snippet, FILE *reply,
                               void *app_state, U64 app_state_sz, Arena *frame_arena,
                               mu_Context *mu_ctx, const HostAPI *host_api,
                               PluginProcs *procs, FrameInput *in) {
    double t0 = now_sec();
    g_jit_err_buf[0] = '\0';
    g_jit_err_len = 0;

    TCCState *s = tcc_new();
    if (!s) { fprintf(reply, "ERR eval_tcc_new_failed\n"); return; }

    tcc_set_error_func(s, NULL, tcc_err_cb);
    tcc_set_options(s, g_use_bounds ? "-b -bt 8" : "-g -bt 8");
    tcc_set_backtrace_func(s, NULL, tcc_bt_cb);
    tcc_set_output_type(s, TCC_OUTPUT_MEMORY);
    tcc_add_include_path(s, "vendor/unravel");
    tcc_add_include_path(s, "vendor/c_deps");
    tcc_add_include_path(s, "sdk");
    tcc_add_include_path(s, g_app_dir);
    tcc_set_lib_path(s, "/home/munashe/.local/lib/tcc");
    bind_host_mu_symbols(s);

    size_t src_cap = strlen(snippet) + 512;
    char *src = (char *)malloc(src_cap);
    snprintf(src, src_cap,
             "#include \"plugin_api.h\"\n"
             "#include \"app_state.h\"\n"
             "void eval_entry(AppState *st, Arena *arena, mu_Context *ctx, const HostAPI *host, "
             "PluginProcs *procs, FrameInput *in, StrBuf *out) {\n"
             "  (void)st; (void)arena; (void)ctx; (void)host; (void)procs; (void)in; (void)out;\n"
             "%s\n"
             "}\n", snippet);

    if (tcc_compile_string(s, src) == -1 || tcc_relocate(s) < 0) {
        double ms = (now_sec() - t0) * 1000.0;
        fprintf(reply, "ERR eval_compile_error eval_ms=%.2f\n%s\nEND\n", ms, g_jit_err_buf);
        free(src);
        tcc_delete(s);
        return;
    }
    free(src);

    EvalEntryFn entry = (EvalEntryFn)tcc_get_symbol(s, "eval_entry");
    if (!entry) {
        fprintf(reply, "ERR eval_no_entry\n");
        tcc_delete(s);
        return;
    }

    char out_mem[8192];
    StrBuf out_sb = sb_from_buf(out_mem, sizeof(out_mem));
    TccBoundNewRegionFn reg = (TccBoundNewRegionFn)tcc_get_symbol(s, "__bound_new_region");
    if (reg) {
        register_jit_bounds_state(reg, app_state, app_state_sz, mu_ctx, host_api, frame_arena);
        reg(procs, sizeof(PluginProcs));
        reg(in, sizeof(FrameInput));
        reg(&out_sb, sizeof(StrBuf));
        reg(out_mem, sizeof(out_mem));
    }

    g_bt_count = 0; g_bt_msg[0] = '\0';
    if (tcc_setjmp(s, g_tcc_jmp, NULL) == 0) {
        entry(app_state, frame_arena, mu_ctx, host_api, procs, in, &out_sb);
        double ms = (now_sec() - t0) * 1000.0;
        fprintf(reply, "OK eval_ms=%.2f\n", ms);
        if (out_sb.len > 0) {
            fwrite(out_sb.buf, 1, (size_t)out_sb.len, reply);
            if (out_sb.buf[out_sb.len - 1] != '\n') fputc('\n', reply);
        }
        fprintf(reply, "END\n");
    } else {
        double ms = (now_sec() - t0) * 1000.0;
        fprintf(reply, "ERR eval_trap eval_ms=%.2f msg=%s\n", ms, g_bt_msg[0] ? g_bt_msg : "trap");
        for (int i = 0; i < g_bt_count; i++) {
            fprintf(reply, "  #%d %s() at %s:%d\n", i, g_bt_frames[i].func, g_bt_frames[i].file, g_bt_frames[i].line);
        }
        fprintf(reply, "END\n");
    }
    tcc_delete(s);
}
#endif

static mu_Context g_mu_ctx;

int main(int argc, char **argv) {
    int jit_bench_only = 0;
    const char *status_out_path = NULL;
    static const char *const CLI_FLAGS[] = {"--app","--udp-port","--status-out","--no-bounds","--jit-bench","--help","--usage"};
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "--usage") == 0 || strcmp(argv[i], "-h") == 0) {
            print_cli_usage(stdout);
            return 0;
        }
        else if (strcmp(argv[i], "--jit-bench") == 0) jit_bench_only = 1;
        else if (strcmp(argv[i], "--no-bounds") == 0) {
#ifdef USE_LIBTCC_JIT
            g_use_bounds = 0;
#endif
        }
        else if (strcmp(argv[i], "--status-out") == 0 && i + 1 < argc) status_out_path = argv[++i];
        else if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) {
            snprintf(g_app_dir, sizeof(g_app_dir), "%s", argv[++i]);
        }
        else if (strcmp(argv[i], "--udp-port") == 0 && i + 1 < argc) g_udp_port = atoi(argv[++i]);
        else {
            const char *sug = suggest_closest(argv[i], CLI_FLAGS, 7);
            fprintf(stderr, "ERR unknown_flag got=%s%s%s hint=\"--usage\"\n",
                    argv[i], sug ? " did_you_mean=" : "", sug ? sug : "");
            return 2;
        }
    }
    snprintf(g_app_c_path, sizeof(g_app_c_path), "%s/app.c", g_app_dir);
    snprintf(g_app_state_path, sizeof(g_app_state_path), "%s/app_state.h", g_app_dir);

    if (!jit_bench_only) {
        g_udp_fd = udp_port_init(g_udp_port);
    }
    if (status_out_path) {
        g_status_path = status_out_path;
        g_status_fp = fopen(g_status_path, "a");
    } else if (!jit_bench_only) {
        g_status_fp = fopen(g_status_path, "w");
    }

    PluginProcs procs, prev_procs;
    memset(&procs, 0, sizeof(procs));
    memset(&prev_procs, 0, sizeof(prev_procs));
    int active_gen = 1;
    int prev_gen = 0;
    int pending_clear_overlay = 0;
    int force_redraw = 0;

#ifdef USE_LIBTCC_JIT
    struct stat st;
    if (stat(g_app_c_path, &st) == 0)     g_app_mtim   = st.st_mtim;
    if (stat(g_app_state_path, &st) == 0) g_state_mtim = st.st_mtim;
    double init_ms = 0.0;
    if (!jit_compile_app(&procs, &init_ms)) {
        fprintf(stderr, "COMPILE_ERROR gen=1 compile_ms=%.2f\n%s\n", init_ms, g_jit_err_buf);
        return 1;
    }
    {
        char line[256];
        snprintf(line, sizeof(line), "COMPILE_OK gen=%d compile_ms=%.2f state_bytes=%lu",
                 g_tcc_count, init_ms, (unsigned long)procs.state_size());
        emit_status_line(line);
    }
    if (jit_bench_only) {
        for (int i = 0; i < 3; i++) {
            double ms = 0.0;
            if (jit_compile_app(&procs, &ms)) {
                char line[256];
                snprintf(line, sizeof(line), "COMPILE_OK gen=%d compile_ms=%.2f state_bytes=%lu",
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
    swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask | FocusChangeMask |
                     ButtonPressMask | ButtonReleaseMask | PointerMotionMask | StructureNotifyMask;

    int win_w = 1280, win_h = 800;
    g_win = XCreateWindow(g_dpy, RootWindow(g_dpy, vi->screen), 0, 0, (unsigned)win_w, (unsigned)win_h,
                          0, vi->depth, InputOutput, vi->visual, CWColormap | CWEventMask, &swa);
    char win_title[320];
    snprintf(win_title, sizeof(win_title), "Live-C Platform  [%s]", g_app_dir);
    XStoreName(g_dpy, g_win, win_title);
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

    /* Allocate double-buffered flipping frame arenas + initialize app-specific host extensions */
    g_frame_arenas[0] = (U8 *)vm_alloc_guarded(FRAME_ARENA_SIZE, &g_frame_arena_al, &g_frame_arena_tot);
    g_frame_arenas[1] = (U8 *)vm_alloc_guarded(FRAME_ARENA_SIZE, NULL, NULL);
    if (!g_frame_arenas[0] || !g_frame_arenas[1]) {
        fprintf(stderr, "platform: vm_alloc_guarded failed\n");
        return 1;
    }
    mprotect(g_frame_arenas[1], g_frame_arena_al, PROT_NONE);
    Arena frame_arena = arena_from_buffer(g_frame_arenas[0], FRAME_ARENA_SIZE);

    platform_init_app_extensions();

    HostAPI host_api = {
        .api_version   = PLATFORM_PLUGIN_API_VERSION,
        .measure_text  = host_measure_text,
        .set_clipboard = host_set_clipboard,
        .math_powf     = host_math_powf,
        .math_cbrtf    = host_math_cbrtf,
        .math_expf     = host_math_expf,
        .get_extension = host_get_extension,
    };

    U64   app_state_sz = procs.state_size();
    void *app_state    = calloc(1, (size_t)app_state_sz);
    char *state_schema = read_schema_for_marshal(g_app_state_path);

    void *prev_state_backup = NULL;
    U64   prev_state_sz     = 0;
    char *prev_state_schema = NULL;

    /* Deterministic crash-frame repro state (Casey's looped live editing) */
    void      *repro_state    = NULL;
    U64        repro_state_sz = 0;
    char      *repro_schema   = NULL;
    FrameInput repro_input;
    memset(&repro_input, 0, sizeof(repro_input));
    int        has_crash_repro = 0;
    void      *pre_step_state  = malloc((size_t)app_state_sz);
    U64        pre_step_cap    = app_state_sz;

#ifdef USE_LIBTCC_JIT
    register_jit_bounds(active_gen, app_state, app_state_sz, &g_mu_ctx, &host_api, &frame_arena);
    start_bg_clang_check(active_gen);
#endif
    procs.init(app_state, &g_mu_ctx, &host_api);

    int running = 1;
    Vec2 mp = {0, 0};
    double prev_t = now_sec();
    double reload_accum = 0.0;
    U32 held_keys[4] = {0, 0, 0, 0};
    U32 pending_keys_pressed[4] = {0, 0, 0, 0};
    float pending_wheel_x = 0.0f, pending_wheel_y = 0.0f;

    while (running) {
        double frame_t0 = now_sec();
        float dt = (float)(frame_t0 - prev_t);
        if (dt > 0.1f) dt = 0.1f;
        prev_t = frame_t0;

        FrameInput in;
        memset(&in, 0, sizeof(in));
        in.dt = dt;
        memcpy(in.keys_down, held_keys, sizeof(held_keys));
        if (pending_keys_pressed[0] | pending_keys_pressed[1] | pending_keys_pressed[2] | pending_keys_pressed[3]) {
            memcpy(in.keys_pressed, pending_keys_pressed, sizeof(pending_keys_pressed));
            memset(pending_keys_pressed, 0, sizeof(pending_keys_pressed));
            in.has_events = 1;
        }
        if (pending_wheel_x != 0.0f || pending_wheel_y != 0.0f) {
            in.wheel_x += pending_wheel_x;
            in.wheel_y += pending_wheel_y;
            pending_wheel_x = 0.0f;
            pending_wheel_y = 0.0f;
            in.has_events = 1;
        }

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
                    if (g_overlay.active && ev.xbutton.button == 1 &&
                        mp.x >= g_overlay.close_btn_x && mp.x <= g_overlay.close_btn_x + g_overlay.close_btn_w &&
                        mp.y >= g_overlay.close_btn_y && mp.y <= g_overlay.close_btn_y + g_overlay.close_btn_h) {
                        g_overlay.active = 0;
                        force_redraw = 1;
                        break;
                    }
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
                    if (ks == XK_Escape && g_overlay.active) {
                        g_overlay.active = 0;
                        force_redraw = 1;
                        break;
                    }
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
                    int kc = keysym_to_keycode(ks);
                    if (kc != KEY_NONE) {
                        if (!key_mask_get(held_keys, kc)) key_mask_set(in.keys_pressed, kc);
                        key_mask_set(held_keys, kc);
                        key_mask_set(in.keys_down, kc);
                    }
                    break;
                }
                case KeyRelease: {
                    /* Filter X11 auto-repeat synthetic KeyRelease+KeyPress pairs */
                    if (XEventsQueued(g_dpy, QueuedAfterReading)) {
                        XEvent next_ev;
                        XPeekEvent(g_dpy, &next_ev);
                        if (next_ev.type == KeyPress && next_ev.xkey.time == ev.xkey.time &&
                            next_ev.xkey.keycode == ev.xkey.keycode) {
                            break;
                        }
                    }
                    KeySym ks = XLookupKeysym(&ev.xkey, 0);
                    int kc = keysym_to_keycode(ks);
                    if (kc != KEY_NONE) {
                        key_mask_clear(held_keys, kc);
                        key_mask_clear(in.keys_down, kc);
                    }
                    break;
                }
                case FocusOut:
                    memset(held_keys, 0, sizeof(held_keys));
                    memset(in.keys_down, 0, sizeof(in.keys_down));
                    break;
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
            int app_changed   = (stat(g_app_c_path, &st_app) == 0 && !timespec_eq(st_app.st_mtim, g_app_mtim));
            int state_changed = (stat(g_app_state_path, &st_state) == 0 && !timespec_eq(st_state.st_mtim, g_state_mtim));
            if (app_changed || state_changed) {
                if (app_changed)   g_app_mtim   = st_app.st_mtim;
                if (state_changed) g_state_mtim = st_state.st_mtim;
                PluginProcs next_procs;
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
                        char *next_schema = read_schema_for_marshal(g_app_state_path);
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
                    register_jit_bounds(active_gen, app_state, app_state_sz, &g_mu_ctx, &host_api, &frame_arena);
                    start_bg_clang_check(active_gen);

                    g_bt_count = 0;
                    g_bt_msg[0] = '\0';
                    if (tcc_setjmp(g_tcc_states[active_gen - 1], g_tcc_jmp, NULL) == 0) {
                        procs.reloaded(app_state, &g_mu_ctx, &host_api);
                        char line[256];
                        snprintf(line, sizeof(line),
                                 "COMPILE_OK gen=%d compile_ms=%.2f bounds=%d state_migrated=%d migrate_ms=%.2f state_bytes=%lu",
                                 active_gen, compile_ms, g_use_bounds, migrated, migrate_ms, (unsigned long)app_state_sz);
                        emit_status_line(line);

                        /* If we recorded a crashing frame, replay it immediately on the new code! */
                        if (has_crash_repro && repro_state) {
                            void *test_state = calloc(1, (size_t)app_state_sz);
                            if (repro_state_sz == app_state_sz && (!repro_schema || !state_schema || strcmp(repro_schema, state_schema) == 0)) {
                                memcpy(test_state, repro_state, (size_t)app_state_sz);
                            } else {
                                migrate_app_state_marshal(repro_schema, repro_state, state_schema, test_state, app_state_sz, NULL);
                            }
                            register_jit_bounds(active_gen, test_state, app_state_sz, NULL, NULL, NULL);
                            g_bt_count = 0;
                            g_bt_msg[0] = '\0';
                            if (tcc_setjmp(g_tcc_states[active_gen - 1], g_tcc_jmp, NULL) == 0) {
                                (void)procs.step(test_state, &frame_arena, &g_mu_ctx, repro_input);
                                has_crash_repro = 0;
                                char rline[128];
                                snprintf(rline, sizeof(rline), "CRASH_REPRO_FIXED gen=%d", active_gen);
                                emit_status_line(rline);
                                pending_clear_overlay = 1;
                            } else {
                                pending_clear_overlay = 0;
                                record_and_emit_runtime_crash(active_gen, prev_gen);
                                if (prev_procs.step && prev_state_backup) {
                                    procs = prev_procs;
                                    active_gen = prev_gen;
                                    free(app_state);
                                    app_state = malloc((size_t)prev_state_sz);
                                    memcpy(app_state, prev_state_backup, (size_t)prev_state_sz);
                                    app_state_sz = prev_state_sz;
                                    free(state_schema);
                                    state_schema = prev_state_schema ? strdup(prev_state_schema) : NULL;
                                    register_jit_bounds(active_gen, app_state, app_state_sz, &g_mu_ctx, &host_api, &frame_arena);
                                    procs.reloaded(app_state, &g_mu_ctx, &host_api);
                                }
                                force_redraw = 1;
                            }
                            free(test_state);
                        } else {
                            pending_clear_overlay = 1;
                        }
                        in.has_events = 1;
                    } else {
                        pending_clear_overlay = 0;
                        record_and_emit_runtime_crash(active_gen, prev_gen);
                        if (prev_procs.step && prev_state_backup) {
                            procs = prev_procs;
                            active_gen = prev_gen;
                            free(app_state);
                            app_state = malloc((size_t)prev_state_sz);
                            memcpy(app_state, prev_state_backup, (size_t)prev_state_sz);
                            app_state_sz = prev_state_sz;
                            free(state_schema);
                            state_schema = prev_state_schema ? strdup(prev_state_schema) : NULL;
                            register_jit_bounds(active_gen, app_state, app_state_sz, &g_mu_ctx, &host_api, &frame_arena);
                            procs.reloaded(app_state, &g_mu_ctx, &host_api);
                        }
                        force_redraw = 1;
                        in.has_events = 1;
                    }
                } else {
                    pending_clear_overlay = 0;
                    populate_compile_error_overlay(g_tcc_count + 1, active_gen, g_jit_err_buf);
                    force_redraw = 1;
                    in.has_events = 1;
                    FILE *outs[2] = { stderr, g_status_fp };
                    for (int o = 0; o < 2; o++) {
                        if (!outs[o]) continue;
                        fprintf(outs[o], "COMPILE_ERROR gen=%d kept_gen=%d compile_ms=%.2f loc=%s:%d\n",
                                g_tcc_count + 1, active_gen, compile_ms,
                                g_overlay.src_file[0] ? g_overlay.src_file : "?", g_overlay.src_line);
                        for (int i = 0; i < g_overlay.bt_count; i++) {
                            fprintf(outs[o], "  %s\n", g_overlay.bt_lines[i]);
                        }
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
        (void)pending_clear_overlay;
#endif

        in.screen_w = win_w;
        in.screen_h = win_h;
        in.mouse_pos = mp;
        if (g_clang_dirty_redraw) {
            g_clang_dirty_redraw = 0;
            force_redraw = 1;
        }
        if (force_redraw) {
            in.has_events = 1;
            force_redraw = 0;
        }

        /* Double-buffered mprotect frame arena: lock previous frame PROT_NONE to catch dangling pointers! */
        int prev_arena_idx = g_frame_arena_idx;
        g_frame_arena_idx ^= 1;
        mprotect(g_frame_arenas[g_frame_arena_idx], g_frame_arena_al, PROT_READ | PROT_WRITE);
        mprotect(g_frame_arenas[prev_arena_idx],    g_frame_arena_al, PROT_NONE);
        frame_arena = arena_from_buffer(g_frame_arenas[g_frame_arena_idx], FRAME_ARENA_SIZE);

        /* Snapshot AppState before step() so if it crashes we can replay this exact frame after fix */
        if (app_state_sz > pre_step_cap) {
            free(pre_step_state);
            pre_step_state = malloc((size_t)app_state_sz);
            pre_step_cap = app_state_sz;
        }
        if (pre_step_state) memcpy(pre_step_state, app_state, (size_t)app_state_sz);

        FrameOutput out;
        memset(&out, 0, sizeof(out));
#ifdef USE_LIBTCC_JIT
        g_bt_count = 0;
        g_bt_msg[0] = '\0';
        if (tcc_setjmp(g_tcc_states[active_gen - 1], g_tcc_jmp, NULL) == 0) {
            out = procs.step(app_state, &frame_arena, &g_mu_ctx, in);
            if (pending_clear_overlay) {
                pending_clear_overlay = 0;
                if (g_overlay.active) {
                    g_overlay.active = 0;
                    force_redraw = 1;
                }
            }
        } else {
            pending_clear_overlay = 0;
            /* Save crashing (AppState, FrameInput) for automatic replay on next reload */
            if (pre_step_state) {
                free(repro_state);
                repro_state = malloc((size_t)app_state_sz);
                if (repro_state) {
                    memcpy(repro_state, pre_step_state, (size_t)app_state_sz);
                    repro_state_sz = app_state_sz;
                    free(repro_schema);
                    repro_schema = state_schema ? strdup(state_schema) : NULL;
                    repro_input = in;
                    has_crash_repro = 1;
                }
            }
            record_and_emit_runtime_crash(active_gen, prev_gen);
            if (prev_procs.step && prev_state_backup) {
                procs = prev_procs;
                active_gen = prev_gen;
                free(app_state);
                app_state = malloc((size_t)prev_state_sz);
                memcpy(app_state, prev_state_backup, (size_t)prev_state_sz);
                app_state_sz = prev_state_sz;
                free(state_schema);
                state_schema = prev_state_schema ? strdup(prev_state_schema) : NULL;
                register_jit_bounds(active_gen, app_state, app_state_sz, &g_mu_ctx, &host_api, &frame_arena);
                procs.reloaded(app_state, &g_mu_ctx, &host_api);
                /* Immediately render the rolled-back frame + new crash popup */
                out = procs.step(app_state, &frame_arena, &g_mu_ctx, in);
            }
            force_redraw = 1;
        }
#else
        (void)repro_state; (void)repro_state_sz; (void)repro_schema;
        (void)repro_input; (void)has_crash_repro;
        out = procs.step(app_state, &frame_arena, &g_mu_ctx, in);
#endif

        if (out.did_draw) {
            if (out.want_hand_cursor != last_hand) {
                last_hand = out.want_hand_cursor;
                XDefineCursor(g_dpy, g_win, last_hand ? cur_hand : cur_def);
            }
            render_mu_commands(&g_mu_ctx, win_w, win_h, out.font_px);
            render_overlays(&out, mp, win_w, win_h);
            render_clang_badge(win_w, win_h);
            render_crash_overlay(win_w, win_h);
            glXSwapBuffers(g_dpy, g_win);
        }

        /* Portable Localhost UDP Control Port (127.0.0.1:<port>) — Dual-mode Text + Marshal + C eval */
        if (g_udp_fd >= 0) {
            static char pkt_buf[65536];
            struct sockaddr_in peer;
            socklen_t peer_len = sizeof(peer);
            ssize_t n;
            while ((n = recvfrom(g_udp_fd, pkt_buf, sizeof(pkt_buf) - 1, 0,
                                 (struct sockaddr *)&peer, &peer_len)) > 0) {
                pkt_buf[n] = '\0';
                char *reply_buf = NULL;
                size_t reply_len = 0;
                FILE *cfp = open_memstream(&reply_buf, &reply_len);
                if (!cfp) { peer_len = sizeof(peer); continue; }

                /* Binary Marshal packet: first byte == 0x01 */
                if ((unsigned char)pkt_buf[0] == 0x01 && n > 1) {
                    MarshalHandleHeader mh;
                    if (marshal_handle_create_static(&mh, (uint8 *)(pkt_buf + 1), (size_t)(n - 1), MARSHAL_VL_VERIFY)) {
                        MarshalHandleHeader *to = marshal_parser_from_c_code(state_schema, 0, TRUE);
                        void *cache = to ? marshal_transform_create(&mh, to, FALSE, TRUE) : NULL;
                        if (cache && marshal_transform(cache, &mh, to, NULL, (uint8 *)app_state)) {
                            force_redraw = 1;
                            fprintf(cfp, "OK marshal_applied bytes=%ld\n", (long)(n - 1));
                        } else {
                            fprintf(cfp, "ERR marshal_apply_failed\n");
                        }
                        if (cache) marshal_transform_destroy(cache);
                        if (to)    marshal_handle_free(to);
                    } else {
                        fprintf(cfp, "ERR marshal_invalid_packet\n");
                    }
                } else if (strncmp(pkt_buf, "eval ", 5) == 0 || strncmp(pkt_buf, "eval\n", 5) == 0) {
#ifdef USE_LIBTCC_JIT
                    in.screen_w = win_w; in.screen_h = win_h; in.mouse_pos = mp;
                    jit_eval_c_snippet(pkt_buf + 5, cfp, app_state, app_state_sz, &frame_arena,
                                       &g_mu_ctx, &host_api, &procs, &in);
                    force_redraw = 1;
#else
                    fprintf(cfp, "ERR jit_disabled\n");
#endif
                } else {
                    /* Support 1 or more newline-separated text commands in a single UDP datagram */
                    char *saveptr = NULL;
                    char *cmd_line = strtok_r(pkt_buf, "\r\n", &saveptr);
                    while (cmd_line) {
                        if (strcmp(cmd_line, "ping") == 0) {
                            fprintf(cfp, "OK pong app=%s gen=%d bounds=%d overlay=%d\n",
                                    g_app_dir, active_gen,
#ifdef USE_LIBTCC_JIT
                                    g_use_bounds,
#else
                                    0,
#endif
                                    g_overlay.active);
                        } else if (strcmp(cmd_line, "help") == 0 || strcmp(cmd_line, "usage") == 0) {
                            ctl_write_help(cfp, NULL);
                        } else if (strncmp(cmd_line, "help ", 5) == 0) {
                            ctl_write_help(cfp, cmd_line + 5);
                        } else if (strcmp(cmd_line, "warnings") == 0) {
                            pthread_mutex_lock(&g_clang_mu);
                            fprintf(cfp, "OK gen=%d warnings=%d errors=%d done=%d\n",
                                    g_clang_gen, g_clang_warns, g_clang_errs, g_clang_done);
                            if (g_clang_sample[0]) fputs(g_clang_sample, cfp);
                            fprintf(cfp, "END\n");
                            pthread_mutex_unlock(&g_clang_mu);
                        } else if (strcmp(cmd_line, "dump layout") == 0 || strcmp(cmd_line, "dump layout all") == 0) {
                            ctl_write_layout_dump(cfp, &g_mu_ctx, 0);
                        } else if (strcmp(cmd_line, "dump layout text") == 0) {
                            ctl_write_layout_dump(cfp, &g_mu_ctx, 1);
                        } else if (strcmp(cmd_line, "dump layout rects") == 0) {
                            ctl_write_layout_dump(cfp, &g_mu_ctx, 2);
                        } else if (strcmp(cmd_line, "dump state") == 0) {
                            ctl_write_state_dump(cfp, state_schema, app_state);
                        } else if (strncmp(cmd_line, "input click ", 12) == 0) {
                            int cx = 0, cy = 0;
                            if (sscanf(cmd_line + 12, "%d %d", &cx, &cy) == 2) {
                                mp.x = (float)cx; mp.y = (float)cy;
                                mu_input_mousemove(&g_mu_ctx, cx, cy);
                                mu_input_mousedown(&g_mu_ctx, cx, cy, MU_MOUSE_LEFT);
                                mu_input_mouseup(&g_mu_ctx, cx, cy, MU_MOUSE_LEFT);
                                in.has_events = 1; force_redraw = 1;
                                fprintf(cfp, "OK click=%d,%d\n", cx, cy);
                            } else fprintf(cfp, "ERR bad_args cmd=input_click expected=\"input click <x:int> <y:int>\" hint=\"help input\"\n");
                        } else if (strncmp(cmd_line, "input scroll ", 13) == 0) {
                            float sx = 0, sy = 0;
                            if (sscanf(cmd_line + 13, "%f %f", &sx, &sy) == 2) {
                                pending_wheel_x += sx; pending_wheel_y += sy;
                                force_redraw = 1;
                                fprintf(cfp, "OK scroll=%.1f,%.1f\n", sx, sy);
                            } else fprintf(cfp, "ERR bad_args cmd=input_scroll expected=\"input scroll <dx:float> <dy:float>\" hint=\"help input\"\n");
                        } else if (strncmp(cmd_line, "input key ", 10) == 0) {
                            char kname[32] = "";
                            if (sscanf(cmd_line + 10, "%31s", kname) == 1) {
                                int kc = keyname_to_keycode(kname);
                                if (kc != KEY_NONE) {
                                    key_mask_set(pending_keys_pressed, kc);
                                    force_redraw = 1;
                                    fprintf(cfp, "OK key=%s code=%d\n", kname, kc);
                                } else {
                                    fprintf(cfp, "ERR unknown_key got=%s valid=left,right,up,down,space,enter,esc,backspace,tab,shift,ctrl,alt,a-z,0-9\n", kname);
                                }
                            } else fprintf(cfp, "ERR bad_args cmd=input_key expected=\"input key <name>\" hint=\"help input\"\n");
                        } else if (strncmp(cmd_line, "screenshot ", 11) == 0) {
                            const char *out_path = cmd_line + 11;
                            in.screen_w = win_w; in.screen_h = win_h; in.mouse_pos = mp; in.has_events = 1;
                            int p_idx = g_frame_arena_idx;
                            g_frame_arena_idx ^= 1;
                            mprotect(g_frame_arenas[g_frame_arena_idx], g_frame_arena_al, PROT_READ | PROT_WRITE);
                            mprotect(g_frame_arenas[p_idx],             g_frame_arena_al, PROT_NONE);
                            frame_arena = arena_from_buffer(g_frame_arenas[g_frame_arena_idx], FRAME_ARENA_SIZE);
                            FrameOutput sout = procs.step(app_state, &frame_arena, &g_mu_ctx, in);
                            if (sout.did_draw) {
                                render_mu_commands(&g_mu_ctx, win_w, win_h, sout.font_px);
                                render_overlays(&sout, mp, win_w, win_h);
                                render_clang_badge(win_w, win_h);
                                render_crash_overlay(win_w, win_h);
                                glXSwapBuffers(g_dpy, g_win);
                            }
                            if (save_framebuffer_image(out_path, win_w, win_h)) {
                                fprintf(cfp, "OK path=%s w=%d h=%d\n", out_path, win_w, win_h);
                            } else fprintf(cfp, "ERR screenshot_failed path=%s\n", out_path);
                        } else if (strcmp(cmd_line, "reload") == 0) {
#ifdef USE_LIBTCC_JIT
                            struct stat st_app, st_state;
                            int state_changed = (stat(g_app_state_path, &st_state) == 0 && !timespec_eq(st_state.st_mtim, g_state_mtim));
                            if (stat(g_app_c_path, &st_app) == 0) g_app_mtim = st_app.st_mtim;
                            if (state_changed) g_state_mtim = st_state.st_mtim;
                            PluginProcs next_procs;
                            double compile_ms = 0.0;
                            if (jit_compile_app(&next_procs, &compile_ms)) {
                                prev_procs = procs; prev_gen = active_gen;
                                free(prev_state_backup);
                                prev_state_backup = malloc((size_t)app_state_sz);
                                if (prev_state_backup) memcpy(prev_state_backup, app_state, (size_t)app_state_sz);
                                prev_state_sz = app_state_sz;
                                free(prev_state_schema);
                                prev_state_schema = state_schema ? strdup(state_schema) : NULL;

                                int migrated = 0; double migrate_ms = 0.0;
                                U64 next_sz = next_procs.state_size();
                                if (state_changed || next_sz != app_state_sz) {
                                    char *next_schema = read_schema_for_marshal(g_app_state_path);
                                    void *next_state  = calloc(1, (size_t)next_sz);
                                    if (migrate_app_state_marshal(state_schema, app_state, next_schema, next_state, next_sz, &migrate_ms)) {
                                        free(app_state); free(state_schema);
                                        app_state = next_state; app_state_sz = next_sz; state_schema = next_schema;
                                        migrated = 1;
                                    } else { free(next_state); free(next_schema); }
                                }
                                procs = next_procs; active_gen = g_tcc_count;
                                register_jit_bounds(active_gen, app_state, app_state_sz, &g_mu_ctx, &host_api, &frame_arena);
                                start_bg_clang_check(active_gen);

                                int crashed = 0, repro_fixed = 0;
                                g_bt_count = 0; g_bt_msg[0] = '\0';
                                if (tcc_setjmp(g_tcc_states[active_gen - 1], g_tcc_jmp, NULL) == 0) {
                                    procs.reloaded(app_state, &g_mu_ctx, &host_api);
                                    if (has_crash_repro && repro_state) {
                                        void *test_state = calloc(1, (size_t)app_state_sz);
                                        if (repro_state_sz == app_state_sz && (!repro_schema || !state_schema || strcmp(repro_schema, state_schema) == 0))
                                            memcpy(test_state, repro_state, (size_t)app_state_sz);
                                        else
                                            migrate_app_state_marshal(repro_schema, repro_state, state_schema, test_state, app_state_sz, NULL);
                                        register_jit_bounds(active_gen, test_state, app_state_sz, NULL, NULL, NULL);
                                        (void)procs.step(test_state, &frame_arena, &g_mu_ctx, repro_input);
                                        free(test_state);
                                        has_crash_repro = 0;
                                        repro_fixed = 1;
                                        g_overlay.active = 0;
                                    } else {
                                        in.screen_w = win_w; in.screen_h = win_h; in.mouse_pos = mp; in.has_events = 1;
                                        if (app_state_sz > pre_step_cap) {
                                            free(pre_step_state); pre_step_state = malloc((size_t)app_state_sz); pre_step_cap = app_state_sz;
                                        }
                                        if (pre_step_state) memcpy(pre_step_state, app_state, (size_t)app_state_sz);
                                        (void)procs.step(app_state, &frame_arena, &g_mu_ctx, in);
                                        g_overlay.active = 0;
                                        force_redraw = 1;
                                    }
                                } else {
                                    crashed = 1;
                                    if (pre_step_state && !has_crash_repro) {
                                        free(repro_state); repro_state = malloc((size_t)app_state_sz);
                                        if (repro_state) {
                                            memcpy(repro_state, pre_step_state, (size_t)app_state_sz);
                                            repro_state_sz = app_state_sz;
                                            free(repro_schema); repro_schema = state_schema ? strdup(state_schema) : NULL;
                                            repro_input = in; has_crash_repro = 1;
                                        }
                                    }
                                    record_and_emit_runtime_crash(active_gen, prev_gen);
                                    if (prev_procs.step && prev_state_backup) {
                                        procs = prev_procs; active_gen = prev_gen;
                                        free(app_state); app_state = malloc((size_t)prev_state_sz);
                                        memcpy(app_state, prev_state_backup, (size_t)prev_state_sz);
                                        app_state_sz = prev_state_sz;
                                        free(state_schema); state_schema = prev_state_schema ? strdup(prev_state_schema) : NULL;
                                        register_jit_bounds(active_gen, app_state, app_state_sz, &g_mu_ctx, &host_api, &frame_arena);
                                        procs.reloaded(app_state, &g_mu_ctx, &host_api);
                                    }
                                    force_redraw = 1;
                                }
                                if (!crashed) {
                                    char line[256];
                                    snprintf(line, sizeof(line),
                                             "COMPILE_OK gen=%d compile_ms=%.2f bounds=%d state_migrated=%d migrate_ms=%.2f state_bytes=%lu repro_fixed=%d",
                                             active_gen, compile_ms, g_use_bounds, migrated, migrate_ms, (unsigned long)app_state_sz, repro_fixed);
                                    emit_status_line(line);
                                    fprintf(cfp, "OK gen=%d compile_ms=%.2f bounds=%d state_migrated=%d migrate_ms=%.2f state_bytes=%lu repro_fixed=%d\n",
                                            active_gen, compile_ms, g_use_bounds, migrated, migrate_ms, (unsigned long)app_state_sz, repro_fixed);
                                } else {
                                    fprintf(cfp, "ERR runtime_crash gen=%d rolled_back_to=%d loc=%s:%d msg=%s\n",
                                            g_overlay.failed_gen, g_overlay.kept_gen,
                                            g_overlay.src_file[0] ? g_overlay.src_file : "?", g_overlay.src_line, g_overlay.summary);
                                    for (int bi = 0; bi < g_overlay.bt_count; bi++) fprintf(cfp, "  %s\n", g_overlay.bt_lines[bi]);
                                    fprintf(cfp, "END\n");
                                }
                            } else {
                                populate_compile_error_overlay(g_tcc_count + 1, active_gen, g_jit_err_buf);
                                force_redraw = 1;
                                fprintf(cfp, "ERR compile_error gen=%d kept_gen=%d loc=%s:%d\n",
                                        g_tcc_count + 1, active_gen,
                                        g_overlay.src_file[0] ? g_overlay.src_file : "?", g_overlay.src_line);
                                for (int bi = 0; bi < g_overlay.bt_count; bi++) fprintf(cfp, "  %s\n", g_overlay.bt_lines[bi]);
                                fprintf(cfp, "END\n");
                            }
#else
                            fprintf(cfp, "ERR jit_disabled\n");
#endif
                        } else {
                            static const char *const CMDS[] = {"ping","reload","eval","input","screenshot","dump","warnings","help"};
                            char first_tok[64] = "";
                            sscanf(cmd_line, "%63s", first_tok);
                            const char *sug = suggest_closest(first_tok, CMDS, 8);
                            fprintf(cfp, "ERR unknown_cmd got=%s%s%s valid=ping,reload,eval,input,screenshot,dump,warnings,help hint=\"help\"\n",
                                    first_tok, sug ? " did_you_mean=" : "", sug ? sug : "");
                        }
                        cmd_line = strtok_r(NULL, "\r\n", &saveptr);
                    }
                }
                fclose(cfp);
                if (reply_buf) {
                    udp_reply_str(&peer, peer_len, reply_buf, reply_len);
                    free(reply_buf);
                }
                peer_len = sizeof(peer);
            }
        }

        double elapsed = now_sec() - frame_t0;
        if (elapsed < 0.016) {
            int wait_ms = (int)((0.016 - elapsed) * 1000.0);
            if (wait_ms > 0) {
                struct pollfd pfds[2];
                int nfds = 0;
                pfds[nfds].fd = ConnectionNumber(g_dpy);
                pfds[nfds].events = POLLIN;
                nfds++;
                if (g_udp_fd >= 0) {
                    pfds[nfds].fd = g_udp_fd;
                    pfds[nfds].events = POLLIN;
                    nfds++;
                }
                poll(pfds, (nfds_t)nfds, wait_ms);
            }
        }
    }

    procs.shutdown(app_state);
    platform_shutdown_app_extensions();
    free(app_state);
    free(state_schema);
    free(prev_state_backup);
    free(prev_state_schema);
    free(pre_step_state);
    free(repro_state);
    free(repro_schema);
    if (g_udp_fd >= 0) close(g_udp_fd);
    if (g_frame_arenas[0]) munmap(g_frame_arenas[0], g_frame_arena_tot);
    if (g_frame_arenas[1]) munmap(g_frame_arenas[1], g_frame_arena_tot);
    if (g_status_fp) fclose(g_status_fp);
#ifdef USE_LIBTCC_JIT
    for (int i = 0; i < g_tcc_count; i++) tcc_delete(g_tcc_states[i]);
#endif
    glXDestroyContext(g_dpy, glc);
    XDestroyWindow(g_dpy, g_win);
    XCloseDisplay(g_dpy);
    return 0;
}
