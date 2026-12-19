/*
 * host/backend_win32_gl.c - Zero-dependency Win32 + WGL OpenGL + stb_truetype backend.
 *
 * Implements the exact standalone backend seam used by export/main.c:
 *   backend_init, backend_shutdown, backend_pump_events, backend_event_fd,
 *   backend_wait_events, backend_has_vsync, backend_present,
 *   backend_measure_text, backend_set_clipboard.
 *
 * Links only against standard Windows system DLLs (opengl32, gdi32, user32)
 * — zero external DLLs needed (single-file standalone .exe).
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <GL/gl.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_internal.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

/* ---- WGL / GL 3.3 Function Pointer Loader for Optional Instanced SDF Shader ---- */
#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER       0x8892
#define GL_STREAM_DRAW        0x88E0
#define GL_VERTEX_SHADER      0x8B31
#define GL_FRAGMENT_SHADER    0x8B30
#define GL_COMPILE_STATUS     0x8B81
#define GL_LINK_STATUS        0x8B82
#define GL_CLAMP_TO_EDGE      0x812F
#endif
#ifndef GL_CONTEXT_PROFILE_MASK
#define GL_CONTEXT_PROFILE_MASK              0x9126
#define GL_CONTEXT_COMPATIBILITY_PROFILE_BIT 0x00000002
#endif

typedef char  GLchar;
typedef isize GLsizeiptr;

typedef GLuint (APIENTRY *PFN_glCreateShader)(GLenum);
typedef void   (APIENTRY *PFN_glShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
typedef void   (APIENTRY *PFN_glCompileShader)(GLuint);
typedef void   (APIENTRY *PFN_glGetShaderiv)(GLuint, GLenum, GLint *);
typedef void   (APIENTRY *PFN_glGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void   (APIENTRY *PFN_glDeleteShader)(GLuint);
typedef GLuint (APIENTRY *PFN_glCreateProgram)(void);
typedef void   (APIENTRY *PFN_glAttachShader)(GLuint, GLuint);
typedef void   (APIENTRY *PFN_glLinkProgram)(GLuint);
typedef void   (APIENTRY *PFN_glGetProgramiv)(GLuint, GLenum, GLint *);
typedef void   (APIENTRY *PFN_glGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
typedef void   (APIENTRY *PFN_glUseProgram)(GLuint);
typedef void   (APIENTRY *PFN_glDeleteProgram)(GLuint);
typedef void   (APIENTRY *PFN_glGenVertexArrays)(GLsizei, GLuint *);
typedef void   (APIENTRY *PFN_glBindVertexArray)(GLuint);
typedef void   (APIENTRY *PFN_glDeleteVertexArrays)(GLsizei, const GLuint *);
typedef void   (APIENTRY *PFN_glGenBuffers)(GLsizei, GLuint *);
typedef void   (APIENTRY *PFN_glBindBuffer)(GLenum, GLuint);
typedef void   (APIENTRY *PFN_glBufferData)(GLenum, GLsizeiptr, const void *, GLenum);
typedef void   (APIENTRY *PFN_glDeleteBuffers)(GLsizei, const GLuint *);
typedef void   (APIENTRY *PFN_glEnableVertexAttribArray)(GLuint);
typedef void   (APIENTRY *PFN_glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
typedef void   (APIENTRY *PFN_glVertexAttribDivisor)(GLuint, GLuint);
typedef void   (APIENTRY *PFN_glDrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei);
typedef BOOL   (APIENTRY *PFN_wglSwapIntervalEXT)(int);

static PFN_glCreateShader            wgl_glCreateShader;
static PFN_glShaderSource            wgl_glShaderSource;
static PFN_glCompileShader           wgl_glCompileShader;
static PFN_glGetShaderiv             wgl_glGetShaderiv;
static PFN_glGetShaderInfoLog        wgl_glGetShaderInfoLog;
static PFN_glDeleteShader            wgl_glDeleteShader;
static PFN_glCreateProgram           wgl_glCreateProgram;
static PFN_glAttachShader            wgl_glAttachShader;
static PFN_glLinkProgram             wgl_glLinkProgram;
static PFN_glGetProgramiv            wgl_glGetProgramiv;
static PFN_glGetProgramInfoLog       wgl_glGetProgramInfoLog;
static PFN_glUseProgram              wgl_glUseProgram;
static PFN_glDeleteProgram           wgl_glDeleteProgram;
static PFN_glGenVertexArrays         wgl_glGenVertexArrays;
static PFN_glBindVertexArray         wgl_glBindVertexArray;
static PFN_glDeleteVertexArrays      wgl_glDeleteVertexArrays;
static PFN_glGenBuffers              wgl_glGenBuffers;
static PFN_glBindBuffer              wgl_glBindBuffer;
static PFN_glBufferData              wgl_glBufferData;
static PFN_glDeleteBuffers           wgl_glDeleteBuffers;
static PFN_glEnableVertexAttribArray wgl_glEnableVertexAttribArray;
static PFN_glVertexAttribPointer     wgl_glVertexAttribPointer;
static PFN_glVertexAttribDivisor     wgl_glVertexAttribDivisor;
static PFN_glDrawArraysInstanced     wgl_glDrawArraysInstanced;
static PFN_wglSwapIntervalEXT        wgl_SwapIntervalEXT;

#define glCreateShader            wgl_glCreateShader
#define glShaderSource            wgl_glShaderSource
#define glCompileShader           wgl_glCompileShader
#define glGetShaderiv             wgl_glGetShaderiv
#define glGetShaderInfoLog        wgl_glGetShaderInfoLog
#define glDeleteShader            wgl_glDeleteShader
#define glCreateProgram           wgl_glCreateProgram
#define glAttachShader            wgl_glAttachShader
#define glLinkProgram             wgl_glLinkProgram
#define glGetProgramiv            wgl_glGetProgramiv
#define glGetProgramInfoLog       wgl_glGetProgramInfoLog
#define glUseProgram              wgl_glUseProgram
#define glDeleteProgram           wgl_glDeleteProgram
#define glGenVertexArrays         wgl_glGenVertexArrays
#define glBindVertexArray         wgl_glBindVertexArray
#define glDeleteVertexArrays      wgl_glDeleteVertexArrays
#define glGenBuffers              wgl_glGenBuffers
#define glBindBuffer              wgl_glBindBuffer
#define glBufferData              wgl_glBufferData
#define glDeleteBuffers           wgl_glDeleteBuffers
#define glEnableVertexAttribArray wgl_glEnableVertexAttribArray
#define glVertexAttribPointer     wgl_glVertexAttribPointer
#define glVertexAttribDivisor     wgl_glVertexAttribDivisor
#define glDrawArraysInstanced     wgl_glDrawArraysInstanced

static int g_gl_sdf_ready = 0;

static void *wgl_load_proc(const char *name) {
    void *p = (void *)wglGetProcAddress(name);
    if (p == (void *)0 || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1) {
        return NULL;
    }
    return p;
}

static int wgl_load_sdf_procs(void) {
    wgl_SwapIntervalEXT           = (PFN_wglSwapIntervalEXT)wgl_load_proc("wglSwapIntervalEXT");
    wgl_glCreateShader            = (PFN_glCreateShader)wgl_load_proc("glCreateShader");
    wgl_glShaderSource            = (PFN_glShaderSource)wgl_load_proc("glShaderSource");
    wgl_glCompileShader           = (PFN_glCompileShader)wgl_load_proc("glCompileShader");
    wgl_glGetShaderiv             = (PFN_glGetShaderiv)wgl_load_proc("glGetShaderiv");
    wgl_glGetShaderInfoLog        = (PFN_glGetShaderInfoLog)wgl_load_proc("glGetShaderInfoLog");
    wgl_glDeleteShader            = (PFN_glDeleteShader)wgl_load_proc("glDeleteShader");
    wgl_glCreateProgram           = (PFN_glCreateProgram)wgl_load_proc("glCreateProgram");
    wgl_glAttachShader            = (PFN_glAttachShader)wgl_load_proc("glAttachShader");
    wgl_glLinkProgram             = (PFN_glLinkProgram)wgl_load_proc("glLinkProgram");
    wgl_glGetProgramiv            = (PFN_glGetProgramiv)wgl_load_proc("glGetProgramiv");
    wgl_glGetProgramInfoLog       = (PFN_glGetProgramInfoLog)wgl_load_proc("glGetProgramInfoLog");
    wgl_glUseProgram              = (PFN_glUseProgram)wgl_load_proc("glUseProgram");
    wgl_glDeleteProgram           = (PFN_glDeleteProgram)wgl_load_proc("glDeleteProgram");
    wgl_glGenVertexArrays         = (PFN_glGenVertexArrays)wgl_load_proc("glGenVertexArrays");
    wgl_glBindVertexArray         = (PFN_glBindVertexArray)wgl_load_proc("glBindVertexArray");
    wgl_glDeleteVertexArrays      = (PFN_glDeleteVertexArrays)wgl_load_proc("glDeleteVertexArrays");
    wgl_glGenBuffers              = (PFN_glGenBuffers)wgl_load_proc("glGenBuffers");
    wgl_glBindBuffer              = (PFN_glBindBuffer)wgl_load_proc("glBindBuffer");
    wgl_glBufferData              = (PFN_glBufferData)wgl_load_proc("glBufferData");
    wgl_glDeleteBuffers           = (PFN_glDeleteBuffers)wgl_load_proc("glDeleteBuffers");
    wgl_glEnableVertexAttribArray = (PFN_glEnableVertexAttribArray)wgl_load_proc("glEnableVertexAttribArray");
    wgl_glVertexAttribPointer     = (PFN_glVertexAttribPointer)wgl_load_proc("glVertexAttribPointer");
    wgl_glVertexAttribDivisor     = (PFN_glVertexAttribDivisor)wgl_load_proc("glVertexAttribDivisor");
    wgl_glDrawArraysInstanced     = (PFN_glDrawArraysInstanced)wgl_load_proc("glDrawArraysInstanced");

    return wgl_glCreateShader && wgl_glShaderSource && wgl_glCompileShader &&
           wgl_glGetShaderiv && wgl_glGetShaderInfoLog && wgl_glDeleteShader &&
           wgl_glCreateProgram && wgl_glAttachShader && wgl_glLinkProgram &&
           wgl_glGetProgramiv && wgl_glGetProgramInfoLog && wgl_glUseProgram &&
           wgl_glDeleteProgram && wgl_glGenVertexArrays && wgl_glBindVertexArray &&
           wgl_glDeleteVertexArrays && wgl_glGenBuffers && wgl_glBindBuffer &&
           wgl_glBufferData && wgl_glDeleteBuffers && wgl_glEnableVertexAttribArray &&
           wgl_glVertexAttribPointer && wgl_glVertexAttribDivisor && wgl_glDrawArraysInstanced;
}

#include "backend_x11_sdf.h"

/* ---- Dynamic Unicode / CJK / Cyrillic Font Atlas (stb_truetype, 0 external DLLs) ---- */
#define FONT_ATLAS_W    512
#define FONT_ATLAS_H    256
#define FONT_GLYPH_CAP  1024
#define FONT_SLOTS      (FONT_MONO + 1)
#define WIN_FB_MAX      8

typedef struct {
    HANDLE         file;
    HANDLE         map;
    unsigned char *data;
    usize          size;
} WinMappedFont;

typedef struct {
    u32   codepoint;
    int   glyph_index;
    int   face_idx; /* -1 = primary face, >=0 = fallback face */
    float x0, y0, x1, y1;
    float s0, t0, s1, t1;
    float xadvance;
    u8    valid;
} BakedGlyph;

typedef struct {
    unsigned char  *ttf_data;
    stbtt_fontinfo  info;
    int             info_ok;
    BakedGlyph      glyphs[FONT_GLYPH_CAP];
    unsigned char  *atlas_rgba;
    int             pack_x, pack_y, shelf_h;
    int             dirty;
    int             is_mono;
    GLuint          tex;
    float           baked_px;
    float           scale;
    float           ascent;
} BakedFont;

static BakedFont      g_fonts[FONT_SLOTS];
static WinMappedFont  g_ttf_reg;
static WinMappedFont  g_ttf_bold;
static WinMappedFont  g_ttf_mono;
static WinMappedFont  g_fb_maps[WIN_FB_MAX];
static stbtt_fontinfo g_fb_infos[WIN_FB_MAX];
static int            g_fb_count = 0;
static int            g_fb_next_idx = 0;
static char           g_windir[256] = "C:/Windows";
static u8             g_alpha_gamma[256];

static int map_win_font_file(const char *path, WinMappedFont *out);
static void ensure_next_fb_font(void);

static int   g_headless = 0;
static int   g_has_vsync = 0;
static HWND  g_hwnd = NULL;
static HDC   g_hdc = NULL;
static HGLRC g_hglrc = NULL;
static int   g_cur_cursor = UI_CURSOR_DEFAULT;
static char  g_last_title[256];
static wchar_t g_high_surrogate = 0;
static HCURSOR g_win_cursors[UI_CURSOR_COUNT];

static void init_alpha_gamma(void) {
    static int done = 0;
    if (done) return;
    for (int i = 0; i < 256; ++i) {
        double a = (double)i / 255.0;
        double g = pow(a, 0.72);
        int v = (int)(g * 255.0 + 0.5);
        g_alpha_gamma[i] = (u8)(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
    done = 1;
}

static u32 utf8_next_cp(const unsigned char **p, const unsigned char *end) {
    const unsigned char *s = *p;
    if (s >= end) return 0;
    unsigned char c = *s++;
    u32 cp = c;
    int need = 0;
    if (c < 0x80) {
        *p = s;
        return cp;
    } else if ((c & 0xE0) == 0xC0) {
        cp = c & 0x1F;
        need = 1;
    } else if ((c & 0xF0) == 0xE0) {
        cp = c & 0x0F;
        need = 2;
    } else if ((c & 0xF8) == 0xF0) {
        cp = c & 0x07;
        need = 3;
    } else {
        *p = s;
        return 0xFFFD;
    }
    for (int i = 0; i < need; ++i) {
        if (s >= end || (*s & 0xC0) != 0x80) {
            *p = s;
            return 0xFFFD;
        }
        cp = (cp << 6) | (*s++ & 0x3F);
    }
    *p = s;
    return cp;
}

static float font_tag_scale(i32 font_tag) {
    switch (font_tag) {
        case 2: return 0.85f; /* FONT_SMALL */
        case 3: return 1.35f; /* FONT_LARGE */
        case 4: return 1.65f; /* FONT_TITLE */
        default: return 1.00f;
    }
}

static BakedFont *font_for_tag(i32 font_tag) {
    if (font_tag < 0 || font_tag >= FONT_SLOTS) font_tag = 0;
    return &g_fonts[font_tag];
}

static void flush_text_if_bound(GLuint tex);

static const BakedGlyph *stb_get_glyph(BakedFont *bf, u32 cp) {
    if (!bf || !bf->info_ok) return NULL;
    u32 mask = FONT_GLYPH_CAP - 1u;
    u32 slot = (cp * 2654435761u) & mask;
    for (u32 probe = 0; probe < FONT_GLYPH_CAP; ++probe) {
        BakedGlyph *g = &bf->glyphs[(slot + probe) & mask];
        if (!g->valid) {
            const stbtt_fontinfo *fi = &bf->info;
            int fidx = -1;
            int gid = stbtt_FindGlyphIndex(fi, (int)cp);
            if (!gid) {
                for (int i = 0; i < g_fb_count; ++i) {
                    int fg = stbtt_FindGlyphIndex(&g_fb_infos[i], (int)cp);
                    if (fg) {
                        fi = &g_fb_infos[i];
                        fidx = i;
                        gid = fg;
                        break;
                    }
                }
                /* Lazily memory-map CJK/symbol fallback fonts only on actual glyph miss. */
                while (!gid && g_fb_count < WIN_FB_MAX) {
                    int prev_n = g_fb_count;
                    ensure_next_fb_font();
                    if (g_fb_count == prev_n) break;
                    int idx = g_fb_count - 1;
                    int fg = stbtt_FindGlyphIndex(&g_fb_infos[idx], (int)cp);
                    if (fg) {
                        fi = &g_fb_infos[idx];
                        fidx = idx;
                        gid = fg;
                        break;
                    }
                }
            }
            if (!gid && cp != '?') gid = stbtt_FindGlyphIndex(fi, '?');
            float sc = stbtt_ScaleForPixelHeight(fi, bf->baked_px);
            int adv_i = 0, lsb_i = 0;
            stbtt_GetGlyphHMetrics(fi, gid, &adv_i, &lsb_i);

            int bw = 0, bh = 0, xoff = 0, yoff = 0;
            unsigned char *bmp = stbtt_GetGlyphBitmap(fi, sc, sc, gid, &bw, &bh, &xoff, &yoff);
            int ax = 0, ay = 0;
            if (bmp && bw > 0 && bh > 0 && bf->atlas_rgba) {
                if (bf->pack_x + bw + 2 >= FONT_ATLAS_W) {
                    bf->pack_x = 1;
                    bf->pack_y += bf->shelf_h + 2;
                    bf->shelf_h = 0;
                }
                if (bf->pack_y + bh + 2 < FONT_ATLAS_H) {
                    ax = bf->pack_x;
                    ay = bf->pack_y;
                    bf->pack_x += bw + 2;
                    if (bh > bf->shelf_h) bf->shelf_h = bh;
                    for (int row = 0; row < bh; ++row) {
                        const unsigned char *src = bmp + (usize)row * (usize)bw;
                        unsigned char *dst = bf->atlas_rgba + ((usize)(ay + row) * FONT_ATLAS_W + (usize)ax) * 4u;
                        for (int col = 0; col < bw; ++col) {
                            dst[col * 4 + 0] = 255;
                            dst[col * 4 + 1] = 255;
                            dst[col * 4 + 2] = 255;
                            dst[col * 4 + 3] = g_alpha_gamma[src[col]];
                        }
                    }
                    bf->dirty = 1;
                } else {
                    bw = bh = 0;
                }
            }
            if (bmp) stbtt_FreeBitmap(bmp, NULL);

            float nat_adv = (float)adv_i * sc;
            float mono_adv = bf->baked_px * FONT_MONO_ADVANCE;
            float adv = bf->is_mono ? (nat_adv > mono_adv * 1.35f ? nat_adv : mono_adv) : nat_adv;
            float left_off = (float)xoff;
            if (bf->is_mono && nat_adv > 0.0f && adv > nat_adv) {
                left_off += floorf((adv - nat_adv) * 0.5f);
            }

            g->codepoint = cp;
            g->glyph_index = gid;
            g->face_idx = fidx;
            g->x0 = left_off;
            g->y0 = (float)yoff;
            g->x1 = left_off + (float)bw;
            g->y1 = (float)yoff + (float)bh;
            g->s0 = (float)ax / (float)FONT_ATLAS_W;
            g->t0 = (float)ay / (float)FONT_ATLAS_H;
            g->s1 = (float)(ax + bw) / (float)FONT_ATLAS_W;
            g->t1 = (float)(ay + bh) / (float)FONT_ATLAS_H;
            g->xadvance = adv;
            g->valid = 1;
            return g;
        }
        if (g->codepoint == cp) return g;
    }
    return NULL;
}

static void font_upload_if_dirty(BakedFont *bf) {
    if (g_headless || !bf->dirty || !bf->atlas_rgba) return;
    if (!bf->tex) glGenTextures(1, &bf->tex);
    glBindTexture(GL_TEXTURE_2D, bf->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, FONT_ATLAS_W, FONT_ATLAS_H, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, bf->atlas_rgba);
    bf->dirty = 0;
}

static void bake_font(BakedFont *bf, float px) {
    if (!bf->info_ok) return;
    px = floorf(px + 0.5f);
    if (px < 8.0f) px = 8.0f;
    if (px > 64.0f) px = 64.0f;
    if (bf->baked_px == px && bf->atlas_rgba) return;
    flush_text_if_bound(bf->tex);
    if (!bf->atlas_rgba) {
        bf->atlas_rgba = (unsigned char *)calloc(FONT_ATLAS_W * FONT_ATLAS_H, 4);
        if (!bf->atlas_rgba) return;
    } else {
        memset(bf->atlas_rgba, 0, FONT_ATLAS_W * FONT_ATLAS_H * 4);
    }
    memset(bf->glyphs, 0, sizeof(bf->glyphs));
    bf->baked_px = px;
    bf->scale = stbtt_ScaleForPixelHeight(&bf->info, px);
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&bf->info, &asc, &desc, &gap);
    bf->ascent = ceilf((float)asc * bf->scale);
    if (bf->ascent < 1.0f) bf->ascent = floorf(px * 0.8f);
    bf->pack_x = 1;
    bf->pack_y = 1;
    bf->shelf_h = 0;
    bf->dirty = 1;
    for (u32 cp = 32; cp < 127; ++cp) stb_get_glyph(bf, cp);
    static const u32 ui_cps[] = {
        0x00B7, 0x00D7, 0x2014, 0x2022, 0x2026, 0x2039, 0x203A, 0x22EF, 0x25B4, 0x25B8, 0x25BE, 0x2713
    };
    for (usize i = 0; i < ArrayCount(ui_cps); ++i) stb_get_glyph(bf, ui_cps[i]);
    font_upload_if_dirty(bf);
}

static int map_win_font_file(const char *path, WinMappedFont *out) {
    memset(out, 0, sizeof(*out));
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0 || wlen > 4096) return 0;
    wchar_t wpath[4096];
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen);
    HANDLE h = CreateFileW(wpath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(h);
        return 0;
    }
    HANDLE m = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!m) {
        CloseHandle(h);
        return 0;
    }
    void *view = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        CloseHandle(m);
        CloseHandle(h);
        return 0;
    }
    out->file = h;
    out->map = m;
    out->data = (unsigned char *)view;
    out->size = (usize)sz.QuadPart;
    return 1;
}

static void unmap_win_font(WinMappedFont *f) {
    if (!f) return;
    if (f->data) UnmapViewOfFile(f->data);
    if (f->map) CloseHandle(f->map);
    if (f->file && f->file != INVALID_HANDLE_VALUE) CloseHandle(f->file);
    memset(f, 0, sizeof(*f));
}

static int try_map_win_font(const char *windir, const char *const *names, WinMappedFont *out) {
    char full[512];
    for (int i = 0; names[i]; ++i) {
        cstr_fmt(full, sizeof(full), "%s/Fonts/%s", windir, names[i]);
        if (map_win_font_file(full, out)) return 1;
    }
    return 0;
}

static void ensure_next_fb_font(void) {
    static const char *const fb_names[] = {
        "seguisym.ttf", "YuGothM.ttc", "meiryo.ttc", "msyh.ttc",
        "malgun.ttf", "msgothic.ttc", "arial.ttf", NULL
    };
    char full[512];
    while (fb_names[g_fb_next_idx] && g_fb_count < WIN_FB_MAX) {
        const char *fn = fb_names[g_fb_next_idx++];
        cstr_fmt(full, sizeof(full), "%s/Fonts/%s", g_windir, fn);
        WinMappedFont mf;
        if (!map_win_font_file(full, &mf)) continue;
        int off = stbtt_GetFontOffsetForIndex(mf.data, 0);
        if (off >= 0 && stbtt_InitFont(&g_fb_infos[g_fb_count], mf.data, off)) {
            g_fb_maps[g_fb_count++] = mf;
            return;
        }
        unmap_win_font(&mf);
    }
}

static void init_fonts(void) {
    init_alpha_gamma();
    s8_copy_z(s8_lit("C:/Windows"), g_windir, sizeof(g_windir));
    if (os_env_get("WINDIR", g_windir, sizeof(g_windir))) {
        for (char *p = g_windir; *p; ++p) {
            if (*p == '\\') *p = '/';
        }
    }
    static const char *const reg_names[]  = { "segoeui.ttf", "arial.ttf", "tahoma.ttf", NULL };
    static const char *const bold_names[] = { "segoeuib.ttf", "arialbd.ttf", "tahomabd.ttf", NULL };
    static const char *const mono_names[] = { "consola.ttf", "cour.ttf", "lucon.ttf", NULL };

    try_map_win_font(g_windir, reg_names, &g_ttf_reg);
    try_map_win_font(g_windir, bold_names, &g_ttf_bold);
    try_map_win_font(g_windir, mono_names, &g_ttf_mono);
    unsigned char *reg_p  = g_ttf_reg.data;
    unsigned char *bold_p = g_ttf_bold.data ? g_ttf_bold.data : reg_p;
    unsigned char *mono_p = g_ttf_mono.data ? g_ttf_mono.data : reg_p;

    unsigned char *slot_bufs[FONT_SLOTS] = {
        reg_p,  /* 0: REGULAR */
        bold_p, /* 1: BOLD */
        reg_p,  /* 2: SMALL */
        reg_p,  /* 3: LARGE */
        bold_p, /* 4: TITLE */
        mono_p, /* 5: MONO */
    };
    for (int i = 0; i < FONT_SLOTS; ++i) {
        g_fonts[i].ttf_data = slot_bufs[i];
        g_fonts[i].is_mono = (i == FONT_MONO) ? 1 : 0;
        if (slot_bufs[i]) {
            int off = stbtt_GetFontOffsetForIndex(slot_bufs[i], 0);
            if (off >= 0 && stbtt_InitFont(&g_fonts[i].info, slot_bufs[i], off)) {
                g_fonts[i].info_ok = 1;
            }
        }
    }
    g_fb_count = 0;
    g_fb_next_idx = 0;
}

/* ---- Batched OpenGL Primitives (reusing backend_x11_icons.h & backend_x11_sdf.h) ---- */
#define SOLID_BATCH_CAP 2048
typedef struct { float x, y, w, h; DrawColor top, bot; } SolidQuad;
static SolidQuad g_solid_quads[SOLID_BATCH_CAP];
static int       g_solid_count = 0;

static void solid_flush(void) {
    if (!g_solid_count) return;
    glDisable(GL_TEXTURE_2D);
    glBegin(GL_QUADS);
    for (int i = 0; i < g_solid_count; ++i) {
        const SolidQuad *q = &g_solid_quads[i];
        glColor4ub(q->top.r, q->top.g, q->top.b, q->top.a);
        glVertex2f(q->x,        q->y);
        glVertex2f(q->x + q->w, q->y);
        glColor4ub(q->bot.r, q->bot.g, q->bot.b, q->bot.a);
        glVertex2f(q->x + q->w, q->y + q->h);
        glVertex2f(q->x,        q->y + q->h);
    }
    glEnd();
    g_solid_count = 0;
}

typedef struct { float x0, y0, x1, y1, s0, t0, s1, t1; DrawColor c; } TextQuad;
#define TEXT_BATCH_CAP 8192
static TextQuad g_text_quads[TEXT_BATCH_CAP];
static int      g_text_count = 0;
static GLuint   g_text_tex   = 0;

static void text_flush(void) {
    if (!g_text_count) return;
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_text_tex);
    glBegin(GL_QUADS);
    for (int i = 0; i < g_text_count; ++i) {
        const TextQuad *q = &g_text_quads[i];
        glColor4ub(q->c.r, q->c.g, q->c.b, q->c.a);
        glTexCoord2f(q->s0, q->t0);
        glVertex2f(q->x0, q->y0);
        glTexCoord2f(q->s1, q->t0);
        glVertex2f(q->x1, q->y0);
        glTexCoord2f(q->s1, q->t1);
        glVertex2f(q->x1, q->y1);
        glTexCoord2f(q->s0, q->t1);
        glVertex2f(q->x0, q->y1);
    }
    glEnd();
    g_text_count = 0;
}

static void flush_text_if_bound(GLuint tex) {
    if (g_text_count && tex && g_text_tex == tex) text_flush();
}

static void render_flush_all(void) {
    if (g_solid_count) solid_flush();
    if (g_text_count) text_flush();
    if (g_gl_sdf_ready && g_sdf.count) sdf_flush();
}

static void gl_draw_rect_grad(float x, float y, float w, float h, DrawColor top, DrawColor bot) {
    if (g_text_count) text_flush();
    if (g_gl_sdf_ready && g_sdf.count) sdf_flush();
    if (g_solid_count == SOLID_BATCH_CAP) solid_flush();
    g_solid_quads[g_solid_count++] = (SolidQuad){ x, y, w, h, top, bot };
}

static void gl_draw_rect(float x, float y, float w, float h, DrawColor c) {
    gl_draw_rect_grad(x, y, w, h, c, c);
}

static int color_eq(DrawColor a, DrawColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static int sdf_is_flat_vgrad(const DrawSDFRect *r) {
    if (r->border > 0.0f) return 0;
    if (r->radii[0] > 0.0f || r->radii[1] > 0.0f || r->radii[2] > 0.0f || r->radii[3] > 0.0f) {
        return 0;
    }
    return color_eq(r->colors[0], r->colors[1]) && color_eq(r->colors[2], r->colors[3]);
}

static void gl_draw_sdf_fallback(const DrawSDFRect *r) {
    if (r->border > 0.0f) {
        DrawColor c = r->colors[0];
        float b = r->border;
        gl_draw_rect(r->x, r->y, r->w, b, c);
        gl_draw_rect(r->x, r->y + r->h - b, r->w, b, c);
        gl_draw_rect(r->x, r->y, b, r->h, c);
        gl_draw_rect(r->x + r->w - b, r->y, b, r->h, c);
    } else {
        gl_draw_rect_grad(r->x, r->y, r->w, r->h, r->colors[0], r->colors[2]);
    }
}

#include "backend_x11_icons.h"

static void gl_draw_text(i32 font_tag, float x, float y, float font_px, const char *str, DrawColor c) {
    if (g_solid_count) solid_flush();
    if (g_gl_sdf_ready && g_sdf.count) sdf_flush();
    if (!str || !str[0]) return;
    float px_sz = font_px * font_tag_scale(font_tag);
    BakedFont *bf = font_for_tag(font_tag);
    bake_font(bf, px_sz);
    if (!bf->info_ok || !bf->tex) return;
    if (g_text_count && g_text_tex != bf->tex) text_flush();
    g_text_tex = bf->tex;
    const unsigned char *s = (const unsigned char *)str;
    const unsigned char *end = s + strlen(str);
    float pen_x = floorf(x);
    float base_y = floorf(y) + bf->ascent;
    int prev_gid = 0;
    int prev_face = -2;
    for (const unsigned char *p = s; p < end && *p; ) {
        u32 cp = utf8_next_cp(&p, end);
        if (cp < 32) continue;
        const BakedGlyph *g = stb_get_glyph(bf, cp);
        if (!g) continue;
        if (!bf->is_mono && prev_gid && g->glyph_index && g->face_idx == -1 && prev_face == -1) {
            pen_x += (float)stbtt_GetGlyphKernAdvance(&bf->info, prev_gid, g->glyph_index) * bf->scale;
        }
        if (g->x1 > g->x0 && g->y1 > g->y0) {
            if (bf->dirty) {
                text_flush();
                font_upload_if_dirty(bf);
            }
            if (g_text_count == TEXT_BATCH_CAP) text_flush();
            float gx = floorf(pen_x + 0.5f);
            g_text_quads[g_text_count++] = (TextQuad){
                gx + g->x0, base_y + g->y0, gx + g->x1, base_y + g->y1,
                g->s0, g->t0, g->s1, g->t1, c
            };
        }
        pen_x += g->xadvance;
        prev_gid = g->glyph_index;
        prev_face = g->face_idx;
    }
    if (bf->dirty) font_upload_if_dirty(bf);
}

float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len) {
    if (!text || len <= 0) return 0.0f;
    float px = font_px * font_tag_scale(font_tag);
    BakedFont *bf = font_for_tag(font_tag);
    bake_font(bf, px);
    if (!bf->info_ok) return (float)len * (px * 0.55f);
    float w = 0.0f;
    int prev_gid = 0;
    int prev_face = -2;
    const unsigned char *p = (const unsigned char *)text;
    const unsigned char *end = p + len;
    while (p < end && *p) {
        u32 cp = utf8_next_cp(&p, end);
        if (cp < 32) continue;
        const BakedGlyph *g = stb_get_glyph(bf, cp);
        if (!g) continue;
        if (!bf->is_mono && prev_gid && g->glyph_index && g->face_idx == -1 && prev_face == -1) {
            w += (float)stbtt_GetGlyphKernAdvance(&bf->info, prev_gid, g->glyph_index) * bf->scale;
        }
        w += g->xadvance;
        prev_gid = g->glyph_index;
        prev_face = g->face_idx;
    }
    return w;
}

static void begin_frame(int win_w, int win_h) {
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
}

static void render_draw_stream(const DrawStream *ds, int win_w, int win_h, float font_px) {
    begin_frame(win_w, win_h);
    if (!ds) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        if (cmd->type == DRAW_CMD_CLIP || cmd->type == DRAW_CMD_ICON) render_flush_all();
        switch (cmd->type) {
            case DRAW_CMD_SDF:
                if (sdf_is_flat_vgrad(&cmd->u.sdf.rect)) {
                    const DrawSDFRect *r = &cmd->u.sdf.rect;
                    gl_draw_rect_grad(r->x, r->y, r->w, r->h, r->colors[0], r->colors[2]);
                } else if (g_gl_sdf_ready) {
                    if (g_text_count) text_flush();
                    if (g_solid_count) solid_flush();
                    sdf_push(cmd->u.sdf.rect);
                } else {
                    gl_draw_sdf_fallback(&cmd->u.sdf.rect);
                }
                break;
            case DRAW_CMD_CLIP: {
                DrawRect r = cmd->u.clip.rect;
                if (r.w >= DRAW_STREAM_UNCLIPPED || r.h >= DRAW_STREAM_UNCLIPPED) {
                    glScissor(0, 0, win_w, win_h);
                } else {
                    glScissor(r.x, win_h - (r.y + r.h), r.w, r.h);
                }
                break;
            }
            case DRAW_CMD_RECT: {
                DrawRect r = cmd->u.rect.rect;
                gl_draw_rect((float)r.x, (float)r.y, (float)r.w, (float)r.h, cmd->u.rect.color);
                break;
            }
            case DRAW_CMD_TEXT: {
                float px = cmd->u.text.font_px > 0.0f ? cmd->u.text.font_px : font_px;
                gl_draw_text(cmd->u.text.font_tag, (float)cmd->u.text.pos.x, (float)cmd->u.text.pos.y,
                             px, draw_stream_text_str(ds, cmd), cmd->u.text.color);
                break;
            }
            case DRAW_CMD_ICON: {
                if (cmd->u.icon.id > UI_ICON_NONE) {
                    gl_draw_ui_icon(cmd->u.icon.id, cmd->u.icon.rect, cmd->u.icon.color);
                }
                break;
            }
        }
    }
    render_flush_all();
    glDisable(GL_SCISSOR_TEST);
}

static void render_tooltip(const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    if (!out || !out->tooltip_text || !out->tooltip_text[0]) return;
    float sz = (out->font_px > 0.0f) ? Clamp(13.0f, out->font_px, 20.0f) : 15.0f;
    const char *lines[16];
    int lens[16];
    int line_count = 0;
    const char *cursor = out->tooltip_text;
    while (*cursor && line_count < 16) {
        const char *nl = strchr(cursor, '\n');
        int len = nl ? (int)(nl - cursor) : (int)strlen(cursor);
        lines[line_count] = cursor;
        lens[line_count] = len;
        line_count++;
        if (!nl) break;
        cursor = nl + 1;
    }
    float max_w = 0.0f;
    for (int i = 0; i < line_count; ++i) {
        float lw = backend_measure_text(2, sz, lines[i], (i32)lens[i]);
        if (lw > max_w) max_w = lw;
    }
    float pad_x = 10.0f, pad_y = 7.0f;
    float line_h = ceilf(sz * 0.85f + 4.0f);
    float bw = ceilf(max_w) + pad_x * 2.0f;
    float bh = (float)line_count * line_h + pad_y * 2.0f - 3.0f;
    float x = floorf(mp.x + 14.0f);
    float y = floorf(mp.y + 20.0f);
    if (x + bw > win_w - 6) x = floorf(mp.x - bw - 10.0f);
    if (y + bh > win_h - 6) y = floorf(mp.y - bh - 10.0f);
    if (x < 6) x = 6;
    if (y < 6) y = 6;
    DrawColor fill = {24, 28, 36, 248};
    DrawColor border = {76, 86, 104, 255};
    gl_draw_rect(x, y, bw, bh, fill);
    gl_draw_rect(x, y, bw, 1.0f, border);
    gl_draw_rect(x, y + bh - 1.0f, bw, 1.0f, border);
    gl_draw_rect(x, y, 1.0f, bh, border);
    gl_draw_rect(x + bw - 1.0f, y, 1.0f, bh, border);
    for (int i = 0; i < line_count; ++i) {
        if (lens[i] <= 0) continue;
        char buf[256];
        int copy_n = lens[i] < (int)sizeof(buf) - 1 ? lens[i] : (int)sizeof(buf) - 1;
        memcpy(buf, lines[i], (usize)copy_n);
        buf[copy_n] = '\0';
        DrawColor tc = i == 0 ? (DrawColor){234, 240, 248, 255} : (DrawColor){166, 178, 196, 255};
        gl_draw_text(2, x + pad_x, y + pad_y + (float)i * line_h, sz, buf, tc);
    }
    render_flush_all();
}

/* ---- Win32 Clipboard, Cursor & Window Title ---- */
void backend_set_clipboard(const char *text) {
    if (g_headless || !text) return;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (wlen <= 0) return;
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, (usize)wlen * sizeof(wchar_t));
    if (hmem) {
        wchar_t *dst = (wchar_t *)GlobalLock(hmem);
        if (dst) {
            MultiByteToWideChar(CP_UTF8, 0, text, -1, dst, wlen);
            GlobalUnlock(hmem);
            SetClipboardData(CF_UNICODETEXT, hmem);
        } else {
            GlobalFree(hmem);
        }
    }
    CloseClipboard();
}

static void win_paste_clipboard(void) {
    if (!OpenClipboard(g_hwnd)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t *w = (const wchar_t *)GlobalLock(h);
        if (w) {
            char utf8[HOST_TEXT_INPUT_MAX + 4];
            int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, utf8, (int)sizeof(utf8), NULL, NULL);
            if (n > 1) {
                usize avail = HOST_TEXT_INPUT_MAX - g_rt.in.pending_text_len;
                usize take = (usize)(n - 1);
                if (take > avail) take = avail;
                memcpy(g_rt.in.pending_text + g_rt.in.pending_text_len, utf8, take);
                g_rt.in.pending_text_len += (u32)take;
                g_rt.force_redraw = 1;
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

static void win_set_title(const char *title) {
    if (g_headless || !g_hwnd || !title || !title[0]) return;
    if (strcmp(g_last_title, title) == 0) return;
    snprintf(g_last_title, sizeof(g_last_title), "%s", title);
    wchar_t wtitle[256];
    if (MultiByteToWideChar(CP_UTF8, 0, g_last_title, -1, wtitle, 256) > 0) {
        SetWindowTextW(g_hwnd, wtitle);
    }
}

static void win_set_cursor(i32 cursor) {
    if (cursor < UI_CURSOR_DEFAULT || cursor >= UI_CURSOR_COUNT) cursor = UI_CURSOR_DEFAULT;
    g_cur_cursor = cursor;
    if (!g_headless && g_win_cursors[cursor]) {
        SetCursor(g_win_cursors[cursor]);
    }
}

/* ---- Win32 Input Translation ---- */
static int vk_to_keycode(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return (int)('a' + (vk - 'A'));
    if (vk >= '0' && vk <= '9') return (int)('0' + (vk - '0'));
    switch (vk) {
        case VK_LEFT:    return KEY_LEFT;
        case VK_RIGHT:   return KEY_RIGHT;
        case VK_UP:      return KEY_UP;
        case VK_DOWN:    return KEY_DOWN;
        case VK_PRIOR:   return KEY_PAGEUP;
        case VK_NEXT:    return KEY_PAGEDOWN;
        case VK_HOME:    return KEY_HOME;
        case VK_END:     return KEY_END;
        case VK_RETURN:  return KEY_ENTER;
        case VK_TAB:     return KEY_TAB;
        case VK_ESCAPE:  return KEY_ESCAPE;
        case VK_BACK:    return KEY_BACKSPACE;
        case VK_DELETE:  return KEY_DELETE;
        case VK_SPACE:   return KEY_SPACE;
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL: return KEY_CTRL;
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:  return KEY_SHIFT;
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:   return KEY_ALT;
        case VK_OEM_PLUS:
        case VK_ADD:        return '=';
        case VK_OEM_MINUS:
        case VK_SUBTRACT:   return '-';
        case VK_OEM_COMMA:  return ',';
        case VK_OEM_PERIOD: return '.';
        case VK_OEM_2:      return '/';
        default: return KEY_NONE;
    }
}

static void queue_utf8_cp(u32 cp) {
    unsigned char buf[4];
    u32 n = 0;
    if (cp < 0x80) {
        buf[0] = (unsigned char)cp;
        n = 1;
    } else if (cp < 0x800) {
        buf[0] = (unsigned char)(0xC0 | (cp >> 6));
        buf[1] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        buf[0] = (unsigned char)(0xE0 | (cp >> 12));
        buf[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 3;
    } else if (cp <= 0x10FFFF) {
        buf[0] = (unsigned char)(0xF0 | (cp >> 18));
        buf[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (n > 0 && g_rt.in.pending_text_len + n <= HOST_TEXT_INPUT_MAX) {
        memcpy(g_rt.in.pending_text + g_rt.in.pending_text_len, buf, n);
        g_rt.in.pending_text_len += n;
    }
}

static LRESULT CALLBACK win_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CLOSE:
            g_rt.running = 0;
            return 0;
        case WM_DESTROY:
            g_rt.running = 0;
            PostQuitMessage(0);
            return 0;
        case WM_SIZE: {
            int nw = LOWORD(lp);
            int nh = HIWORD(lp);
            if (nw > 0 && nh > 0 && (nw != g_rt.win_w || nh != g_rt.win_h)) {
                g_rt.win_w = nw;
                g_rt.win_h = nh;
                g_rt.in.pending_resized = 1;
                g_rt.force_redraw = 1;
            }
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            g_rt.force_redraw = 1;
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                HCURSOR hc = g_win_cursors[g_cur_cursor] ? g_win_cursors[g_cur_cursor] : g_win_cursors[UI_CURSOR_DEFAULT];
                if (hc) SetCursor(hc);
                return TRUE;
            }
            break;
        case WM_KILLFOCUS:
            memset(g_rt.in.held_keys, 0, sizeof(g_rt.in.held_keys));
            g_rt.in.held_mouse = 0;
            g_high_surrogate = 0;
            return 0;
        case WM_MOUSEMOVE:
            g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp);
            g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp);
            g_rt.force_redraw = 1;
            return 0;
        case WM_LBUTTONDOWN:
            SetCapture(hwnd);
            g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp);
            g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp);
            g_rt.in.held_mouse |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_LBUTTONUP:
            ReleaseCapture();
            g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp);
            g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp);
            g_rt.in.held_mouse &= ~(1u << MOUSE_BUTTON_LEFT);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_MBUTTONDOWN:
            g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp);
            g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp);
            g_rt.in.held_mouse |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.force_redraw = 1;
            return 0;
        case WM_MBUTTONUP:
            g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp);
            g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp);
            g_rt.in.held_mouse &= ~(1u << MOUSE_BUTTON_MIDDLE);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.force_redraw = 1;
            return 0;
        case WM_RBUTTONDOWN:
            g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp);
            g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp);
            g_rt.in.held_mouse |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_RBUTTONUP:
            g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp);
            g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp);
            g_rt.in.held_mouse &= ~(1u << MOUSE_BUTTON_RIGHT);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_SETTINGCHANGE:
            g_rt.in.scroll_lines = os_system_scroll_lines();
            return 0;
        case WM_MOUSEWHEEL: {
            f32 d = (f32)GET_WHEEL_DELTA_WPARAM(wp) / (f32)WHEEL_DELTA;
            g_rt.in.pending_wheel_y += d;
            g_rt.force_redraw = 1;
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            int k = vk_to_keycode(wp);
            int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && (wp == 'V' || wp == 'v')) {
                win_paste_clipboard();
                return 0;
            }
            if (k != KEY_NONE) {
                int was_held = (g_rt.in.held_keys[k >> 5] & (1u << (k & 31))) != 0;
                g_rt.in.held_keys[k >> 5] |= (1u << (k & 31));
                if (was_held) g_rt.in.pending_keys_repeat[k >> 5] |= (1u << (k & 31));
                else g_rt.in.pending_keys_down[k >> 5] |= (1u << (k & 31));
                g_rt.force_redraw = 1;
            }
            return 0;
        }
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            int k = vk_to_keycode(wp);
            if (k != KEY_NONE) {
                g_rt.in.held_keys[k >> 5] &= ~(1u << (k & 31));
                g_rt.in.pending_keys_up[k >> 5] |= (1u << (k & 31));
                g_rt.force_redraw = 1;
            }
            return 0;
        }
        case WM_CHAR: {
            wchar_t ch = (wchar_t)wp;
            if (ch >= 0xD800 && ch <= 0xDBFF) {
                g_high_surrogate = ch;
                return 0;
            }
            u32 cp = (u32)ch;
            if (ch >= 0xDC00 && ch <= 0xDFFF && g_high_surrogate) {
                cp = 0x10000u + (((u32)(g_high_surrogate - 0xD800) << 10) | (u32)(ch - 0xDC00));
                g_high_surrogate = 0;
            } else {
                g_high_surrogate = 0;
            }
            if (cp >= 32 && cp != 127) {
                queue_utf8_cp(cp);
                g_rt.force_redraw = 1;
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void backend_set_window_icon(const u32 *argb, i32 w, i32 h) {
    (void)argb;
    (void)w;
    (void)h;
}

/* ---- Backend Public API ---- */
int backend_init(int headless, int win_w, int win_h) {
    g_headless = headless;
    init_fonts();
    if (headless) return 1;

    SetProcessDPIAware();
    g_win_cursors[UI_CURSOR_DEFAULT]     = LoadCursorA(NULL, IDC_ARROW);
    g_win_cursors[UI_CURSOR_HAND]        = LoadCursorA(NULL, IDC_HAND);
    g_win_cursors[UI_CURSOR_TEXT]        = LoadCursorA(NULL, IDC_IBEAM);
    g_win_cursors[UI_CURSOR_RESIZE_EW]   = LoadCursorA(NULL, IDC_SIZEWE);
    g_win_cursors[UI_CURSOR_RESIZE_NS]   = LoadCursorA(NULL, IDC_SIZENS);
    g_win_cursors[UI_CURSOR_RESIZE_NWSE] = LoadCursorA(NULL, IDC_SIZENWSE);
    g_win_cursors[UI_CURSOR_RESIZE_NESW] = LoadCursorA(NULL, IDC_SIZENESW);
    g_win_cursors[UI_CURSOR_GRAB]        = LoadCursorA(NULL, IDC_HAND);
    g_win_cursors[UI_CURSOR_GRABBING]    = LoadCursorA(NULL, IDC_SIZEALL);

    HINSTANCE hinst = GetModuleHandleW(NULL);
    HICON h_icon = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                     GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON h_icon_sm = (HICON)LoadImageW(hinst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!h_icon) h_icon = LoadIconA(NULL, IDI_APPLICATION);
    if (!h_icon_sm) h_icon_sm = h_icon;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = win_proc;
    wc.hInstance = hinst;
    wc.hIcon = h_icon;
    wc.hIconSm = h_icon_sm;
    wc.hCursor = g_win_cursors[UI_CURSOR_DEFAULT];
    wc.lpszClassName = L"FastCStandaloneWin";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc = { 0, 0, win_w, win_h };
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    int full_w = rc.right - rc.left;
    int full_h = rc.bottom - rc.top;
    int sx = GetSystemMetrics(SM_CXSCREEN);
    int sy = GetSystemMetrics(SM_CYSCREEN);
    int wx = sx > full_w ? (sx - full_w) / 2 : CW_USEDEFAULT;
    int wy = sy > full_h ? (sy - full_h) / 2 : CW_USEDEFAULT;

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Music Player", style,
                             wx, wy, full_w, full_h, NULL, NULL, hinst, NULL);
    if (!g_hwnd) return 0;

    /* Opt into Windows 10/11 dark title bar without hard-linking dwmapi.dll. */
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
        PFN_DwmSetWindowAttribute fn = (PFN_DwmSetWindowAttribute)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        if (fn) {
            BOOL dark = TRUE;
            fn(g_hwnd, 20, &dark, sizeof(dark));
        }
        FreeLibrary(dwm);
    }

    g_hdc = GetDC(g_hwnd);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(g_hdc, &pfd);
    if (!pf || !SetPixelFormat(g_hdc, pf, &pfd)) return 0;

    g_hglrc = wglCreateContext(g_hdc);
    if (!g_hglrc || !wglMakeCurrent(g_hdc, g_hglrc)) return 0;

    if (wgl_load_sdf_procs()) {
        g_gl_sdf_ready = sdf_init();
    }
    icon_atlas_init();
    if (wgl_SwapIntervalEXT) {
        g_has_vsync = wgl_SwapIntervalEXT(1) ? 1 : 0;
    }

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    RECT crect;
    if (GetClientRect(g_hwnd, &crect)) {
        g_rt.win_w = crect.right - crect.left;
        g_rt.win_h = crect.bottom - crect.top;
    }
    return 1;
}

void backend_shutdown(void) {
    if (!g_headless) {
        if (g_gl_sdf_ready) sdf_shutdown();
        for (int i = 0; i < FONT_SLOTS; ++i) {
            if (g_fonts[i].tex) glDeleteTextures(1, &g_fonts[i].tex);
            free(g_fonts[i].atlas_rgba);
        }
        icon_atlas_shutdown();
        if (g_hglrc) {
            wglMakeCurrent(NULL, NULL);
            wglDeleteContext(g_hglrc);
            g_hglrc = NULL;
        }
        if (g_hdc && g_hwnd) {
            ReleaseDC(g_hwnd, g_hdc);
            g_hdc = NULL;
        }
        if (g_hwnd) {
            DestroyWindow(g_hwnd);
            g_hwnd = NULL;
        }
    }
    unmap_win_font(&g_ttf_bold);
    unmap_win_font(&g_ttf_mono);
    unmap_win_font(&g_ttf_reg);
    for (int i = 0; i < g_fb_count; ++i) unmap_win_font(&g_fb_maps[i]);
    g_fb_count = 0;
    g_fb_next_idx = 0;
    memset(g_fonts, 0, sizeof(g_fonts));
}

int backend_is_minimized(void) {
    return (!g_headless && g_hwnd && IsIconic(g_hwnd)) ? 1 : 0;
}

void backend_pump_events(void) {
    if (g_headless) return;
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            g_rt.running = 0;
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

int backend_event_fd(void) {
    return -1;
}

void backend_wait_events(int timeout_ms) {
    if (timeout_ms <= 0) return;
    if (g_headless) {
        Sleep((DWORD)timeout_ms);
        return;
    }
    MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)timeout_ms, QS_ALLINPUT);
}

int backend_has_vsync(void) {
    return g_has_vsync;
}

void backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    if (g_headless || !g_hdc) return;
    if (out && out->window_title) win_set_title(out->window_title);
    if (out) win_set_cursor(out->cursor_kind);
    float font_px = (out && out->font_px > 0.0f) ? out->font_px : 14.0f;
    render_draw_stream(ds, win_w, win_h, font_px);
    render_tooltip(out, mp, win_w, win_h);
    SwapBuffers(g_hdc);
}
