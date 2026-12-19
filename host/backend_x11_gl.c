#include "host_internal.h"
#include "recorder.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/cursorfont.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glx.h>
#ifdef USE_FREETYPE
#undef internal
#include <ft2build.h>
#include FT_FREETYPE_H
#define internal static
#endif

#ifndef USE_FREETYPE
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#endif
#ifndef FASTC_STANDALONE
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#endif

#include "backend_x11_sdf.h"

/* ---- Multi-size Font Atlas (6 independent slots so per-call font tags never thrash) ---- */
#ifdef USE_FREETYPE
#define FONT_ATLAS_W 1024
#define FONT_ATLAS_H 1024
#define FONT_GLYPH_CAP 1024 /* power of two (supports ASCII + Cyrillic + CJK + 2x HiDPI) */
typedef struct {
    u32     codepoint;
    FT_UInt glyph_index;
    float   x0, y0, x1, y1;
    float   s0, t0, s1, t1;
    float   xadvance;
    u8      valid;
} BakedGlyph;
#else
#define FONT_ATLAS_W 512
#define FONT_ATLAS_H 512
#endif
#define FONT_SLOTS   (FONT_MONO + 1)

typedef struct {
    unsigned char   *ttf_data;
    usize           ttf_size;
#ifdef USE_FREETYPE
    FT_Face          face;
    BakedGlyph       glyphs[FONT_GLYPH_CAP];
    unsigned char   *atlas_rgba;
    int              pack_x, pack_y, shelf_h;
    int              dirty;
    int              is_mono;
    float            line_height;
#else
    stbtt_bakedchar  cdata[96];
#endif
    GLuint           tex;
    float            baked_px;
    float            ascent;
} BakedFont;

#ifdef USE_FREETYPE
enum { FT_FALLBACK_MAX = 4 };
static FT_Library     g_ft_lib = NULL;
static FT_Face        g_ft_fallbacks[FT_FALLBACK_MAX];
static float          g_ft_fallback_px[FT_FALLBACK_MAX];
static int            g_ft_fallback_count = 0;
static u8             g_alpha_gamma[256];
#endif
static unsigned char *g_ttf_reg_buf  = NULL;
static usize         g_ttf_reg_sz   = 0;
static unsigned char *g_ttf_med_buf  = NULL;
static usize         g_ttf_med_sz   = 0;
static unsigned char *g_ttf_bold_buf = NULL;
static usize         g_ttf_bold_sz  = 0;
static unsigned char *g_ttf_mono_buf = NULL;
static usize         g_ttf_mono_sz  = 0;
static BakedFont      g_fonts[FONT_SLOTS]; /* 0:reg, 1:med/bold, 2:small, 3:large, 4:title(bold), 5:mono */

/* ---- X11 / GLX State ---- */
static int        g_headless   = 0;
static Display   *g_dpy        = NULL;
static Window     g_win        = 0;
static GLXContext g_glc        = NULL;
static Atom       g_wm_delete  = 0;
static Atom       g_atom_clip, g_atom_utf8, g_atom_targets, g_atom_string;
static Atom       g_atom_wm_state, g_atom_max_horz, g_atom_max_vert;
static Atom       g_atom_frame_extents, g_atom_workarea;
static Cursor     g_cursors[UI_CURSOR_COUNT];
static i32        g_last_cursor = -1;
static int        g_vsync_active = 0;
static WindowGeometry g_win_geom;
static int        g_suppress_initial_app_resize = 0;
static int        g_work_x = 0, g_work_y = 0, g_work_w = 1280, g_work_h = 800;
static float      g_dpi_scale = 1.0f;
static int        g_phys_w = 0, g_phys_h = 0;

int backend_has_vsync(void) { return g_vsync_active; }
int backend_is_minimized(void) { return 0; }
void backend_sync_window(const FrameOutput *out) {
    if (!g_headless && out && out->window_title && out->window_title[0]) {
        backend_set_window_title(out->window_title);
    }
}
static Atom       g_atom_paste, g_paste_target;
static Atom       g_atom_xdnd_aware, g_atom_xdnd_enter, g_atom_xdnd_pos;
static Atom       g_atom_xdnd_status, g_atom_xdnd_leave, g_atom_xdnd_drop;
static Atom       g_atom_xdnd_fin, g_atom_xdnd_sel, g_atom_xdnd_copy;
static Atom       g_atom_uri_list, g_atom_xdnd_prop;
static Window     g_xdnd_src = None;
static int        g_xdnd_accept = 0;
static f32        g_xdnd_x = 0.0f;
static f32        g_xdnd_y = 0.0f;
static int        g_xdnd_has_pos = 0;
static Time       g_paste_time;
static char      *g_clip_text  = NULL;
static usize     g_clip_len   = 0;
static usize     g_clip_cap   = 0;
static char       g_last_title[256];

/* Both input queues and clipboard limits must never split a UTF-8 sequence. */
static usize text_prefix(const unsigned char *text, usize len, usize room) {
    if (len <= room) return len;
    while (room && (text[room] & 0xc0) == 0x80) --room;
    return room;
}
static int        g_desired_w, g_desired_h;

static unsigned char *load_file_bytes(const char *path, usize *out_sz) {
    if (out_sz) *out_sz = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    i64 sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return NULL;
    }
    unsigned char *buf = (unsigned char *)malloc((usize)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (usize)sz, f) != (usize)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    if (out_sz) *out_sz = (usize)sz;
    return buf;
}

static float font_tag_scale(i32 tag) {
    switch (tag) {
        case 2:  return 0.85f; /* FONT_SMALL */
        case 3:  return 1.35f; /* FONT_LARGE */
        case 4:  return 1.65f; /* FONT_TITLE */
        default: return 1.00f; /* REGULAR / BOLD */
    }
}

static BakedFont *font_for_tag(i32 tag) {
    if (tag < 0 || tag >= FONT_SLOTS) tag = 0;
    if (!g_fonts[tag].ttf_data) return &g_fonts[0];
    return &g_fonts[tag];
}

#ifdef USE_FREETYPE
static u32 utf8_next_cp(const unsigned char **pp, const unsigned char *end) {
    const unsigned char *p = *pp;
    if (p >= end || !*p) return 0;
    u8 c = *p++;
    if (c < 0x80) {
        *pp = p;
        return c;
    }
    if ((c & 0xe0) == 0xc0 && p < end && (p[0] & 0xc0) == 0x80) {
        u32 cp = ((u32)(c & 0x1f) << 6) | (u32)(p[0] & 0x3f);
        *pp = p + 1;
        return cp;
    }
    if ((c & 0xf0) == 0xe0 && p + 1 < end && (p[0] & 0xc0) == 0x80 && (p[1] & 0xc0) == 0x80) {
        u32 cp = ((u32)(c & 0x0f) << 12) | ((u32)(p[0] & 0x3f) << 6) | (u32)(p[1] & 0x3f);
        *pp = p + 2;
        return cp;
    }
    if ((c & 0xf8) == 0xf0 && p + 2 < end && (p[0] & 0xc0) == 0x80 &&
        (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
        u32 cp = ((u32)(c & 0x07) << 18) | ((u32)(p[0] & 0x3f) << 12) |
                 ((u32)(p[1] & 0x3f) << 6) | (u32)(p[2] & 0x3f);
        *pp = p + 3;
        return cp;
    }
    *pp = p;
    return '?';
}

static const BakedGlyph *ft_get_glyph(BakedFont *bf, u32 cp) {
    if (!bf->face || !bf->atlas_rgba) return NULL;
    u32 mask = FONT_GLYPH_CAP - 1;
    u32 slot = (cp * 2654435761u) & mask;
    for (u32 probe = 0; probe < FONT_GLYPH_CAP; ++probe) {
        BakedGlyph *g = &bf->glyphs[(slot + probe) & mask];
        if (!g->valid) {
            FT_Face use_face = bf->face;
            FT_UInt gid = FT_Get_Char_Index(use_face, cp);
            if (!gid) {
                for (int fi = 0; fi < g_ft_fallback_count; ++fi) {
                    FT_Face fb = g_ft_fallbacks[fi];
                    if (!fb || fb == use_face) continue;
                    FT_UInt fgid = FT_Get_Char_Index(fb, cp);
                    if (fgid) {
                        if (g_ft_fallback_px[fi] != bf->baked_px) {
                            FT_Set_Pixel_Sizes(fb, 0, (FT_UInt)bf->baked_px);
                            g_ft_fallback_px[fi] = bf->baked_px;
                        }
                        use_face = fb;
                        gid = fgid;
                        break;
                    }
                }
            }
            if (!gid && cp != '?') gid = FT_Get_Char_Index(use_face, '?');
            if (FT_Load_Glyph(use_face, gid, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT) != 0)
                return NULL;
            FT_GlyphSlot gs = use_face->glyph;
            FT_Bitmap *bmp = &gs->bitmap;
            int bw = (int)bmp->width;
            int bh = (int)bmp->rows;

            int ax = 0, ay = 0;
            if (bw > 0 && bh > 0) {
                if (bf->pack_x + bw + 2 >= FONT_ATLAS_W) {
                    bf->pack_x = 1;
                    bf->pack_y += bf->shelf_h + 2;
                    bf->shelf_h = 0;
                }
                if (bf->pack_y + bh + 2 >= FONT_ATLAS_H) return NULL;
                ax = bf->pack_x;
                ay = bf->pack_y;
                bf->pack_x += bw + 2;
                if (bh > bf->shelf_h) bf->shelf_h = bh;

                for (int row = 0; row < bh; ++row) {
                    const unsigned char *src = bmp->buffer + (usize)row * (usize)abs(bmp->pitch);
                    unsigned char *dst = bf->atlas_rgba + ((usize)(ay + row) * FONT_ATLAS_W + (usize)ax) * 4u;
                    for (int col = 0; col < bw; ++col) {
                        dst[col * 4 + 0] = 255;
                        dst[col * 4 + 1] = 255;
                        dst[col * 4 + 2] = 255;
                        dst[col * 4 + 3] = g_alpha_gamma[src[col]];
                    }
                }
                bf->dirty = 1;
            }

            float nat_adv = (float)(gs->advance.x >> 6);
            float mono_adv = bf->baked_px * FONT_MONO_ADVANCE;
            /* Preserve full width for wide CJK/fullwidth glyphs even in mono columns. */
            float adv = bf->is_mono ? (nat_adv > mono_adv * 1.35f ? nat_adv : mono_adv) : nat_adv;
            float left_off = (float)gs->bitmap_left;
            if (bf->is_mono && nat_adv > 0.0f && adv > nat_adv)
                left_off += floorf((adv - nat_adv) * 0.5f);

            g->codepoint = cp;
            g->glyph_index = gid;
            g->x0 = left_off;
            g->y0 = -(float)gs->bitmap_top;
            g->x1 = left_off + (float)bw;
            g->y1 = -(float)gs->bitmap_top + (float)bh;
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

static void ft_upload_if_dirty(BakedFont *bf) {
    if (g_headless || !bf->dirty || !bf->atlas_rgba) return;
    if (!bf->tex) glGenTextures(1, &bf->tex);
    glBindTexture(GL_TEXTURE_2D, bf->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, FONT_ATLAS_W, FONT_ATLAS_H, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, bf->atlas_rgba);
    bf->dirty = 0;
}

static void flush_text_if_bound(GLuint tex);

static void bake_font(BakedFont *bf, float logical_px) {
    if (!bf->ttf_data || !g_ft_lib) return;
    float px = floorf(logical_px * g_dpi_scale + 0.5f);
    if (px < 8.0f) px = 8.0f;
    if (px > 128.0f) px = 128.0f;
    if (bf->baked_px == px && bf->face) return;
    flush_text_if_bound(bf->tex);

    if (!bf->face) {
        if (FT_New_Memory_Face(g_ft_lib, bf->ttf_data, (FT_Long)bf->ttf_size, 0, &bf->face) != 0)
            return;
    }
    if (!bf->atlas_rgba) {
        bf->atlas_rgba = (unsigned char *)calloc(FONT_ATLAS_W * FONT_ATLAS_H, 4);
        if (!bf->atlas_rgba) return;
    } else {
        memset(bf->atlas_rgba, 0, FONT_ATLAS_W * FONT_ATLAS_H * 4);
    }
    memset(bf->glyphs, 0, sizeof(bf->glyphs));
    bf->baked_px = px;
    bf->pack_x = 1;
    bf->pack_y = 1;
    bf->shelf_h = 0;
    bf->dirty = 1;

    FT_Set_Pixel_Sizes(bf->face, 0, (FT_UInt)px);
    bf->ascent = ceilf((float)(bf->face->size->metrics.ascender >> 6));
    bf->line_height = ceilf((float)(bf->face->size->metrics.height >> 6));
    if (bf->ascent < 1.0f) bf->ascent = floorf(px * 0.8f);

    /* Pre-bake printable ASCII + crisp UI Unicode glyphs. */
    for (u32 cp = 32; cp < 127; ++cp) ft_get_glyph(bf, cp);
    static const u32 ui_cps[] = {
        0x00B7, /* · middle dot */
        0x00D7, /* × multiply/close */
        0x2014, /* — em dash */
        0x2022, /* • bullet */
        0x2026, /* … ellipsis */
        0x2039, /* ‹ single left angle */
        0x203A, /* › single right angle */
        0x22EF, /* ⋯ midline horizontal ellipsis */
        0x25B4, /* ▴ small up triangle */
        0x25B8, /* ▸ small right triangle */
        0x25BE, /* ▾ small down triangle */
        0x2713, /* ✓ checkmark */
    };
    for (usize i = 0; i < sizeof(ui_cps) / sizeof(ui_cps[0]); ++i) ft_get_glyph(bf, ui_cps[i]);
    ft_upload_if_dirty(bf);
}
#else
static void flush_text_if_bound(GLuint tex);

static void bake_font(BakedFont *bf, float px) {
    if (!bf->ttf_data) return;
    px = floorf(px + 0.5f);
    if (px < 8.0f) px = 8.0f;
    if (px > 64.0f) px = 64.0f;
    if (bf->baked_px == px) return;
    flush_text_if_bound(bf->tex);
    bf->baked_px = px;

    unsigned char *alpha = (unsigned char *)calloc(FONT_ATLAS_W * FONT_ATLAS_H, 1);
    if (!alpha) return;
    stbtt_BakeFontBitmap(bf->ttf_data, 0, px, alpha, FONT_ATLAS_W, FONT_ATLAS_H, 32, 96, bf->cdata);

    if (bf == &g_fonts[FONT_MONO]) {
        for (int i = 0; i < 96; ++i) bf->cdata[i].xadvance = px * FONT_MONO_ADVANCE;
    }
    stbtt_fontinfo info;
    if (stbtt_InitFont(&info, bf->ttf_data, 0)) {
        int asc, desc, lg;
        stbtt_GetFontVMetrics(&info, &asc, &desc, &lg);
        bf->ascent = floorf(asc * stbtt_ScaleForPixelHeight(&info, px) + 0.5f);
    } else {
        bf->ascent = floorf(px * 0.8f);
    }

    if (!g_headless) {
        unsigned char *rgba = (unsigned char *)malloc(FONT_ATLAS_W * FONT_ATLAS_H * 4);
        if (rgba) {
            for (int i = 0; i < FONT_ATLAS_W * FONT_ATLAS_H; i++) {
                rgba[i * 4 + 0] = 255;
                rgba[i * 4 + 1] = 255;
                rgba[i * 4 + 2] = 255;
                rgba[i * 4 + 3] = alpha[i];
            }
            if (!bf->tex) glGenTextures(1, &bf->tex);
            glBindTexture(GL_TEXTURE_2D, bf->tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, FONT_ATLAS_W, FONT_ATLAS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            free(rgba);
        }
    }
    free(alpha);
}
#endif

static void init_fonts(void) {
#ifdef USE_FREETYPE
    if (!g_ft_lib) FT_Init_FreeType(&g_ft_lib);
    /* Gamma-compensated dark-UI alpha LUT: restores proper stroke weight for
     * light text blended over dark surfaces in sRGB without shader cost. */
    for (int i = 0; i < 256; ++i) {
        float a = (float)i / 255.0f;
        float g = powf(a, 1.0f / 1.42f);
        int v = (int)(g * 255.0f + 0.5f);
        g_alpha_gamma[i] = (u8)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
#endif
    static const char *reg_paths[] = {
        "assets/fonts/Roboto-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        NULL
    };
    static const char *med_paths[] = {
        "assets/fonts/Roboto-Medium.ttf",
        "assets/fonts/Roboto-Bold.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-M.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        NULL
    };
    static const char *bold_paths[] = {
        "assets/fonts/Roboto-Bold.ttf",
        "assets/fonts/Roboto-Medium.ttf",
        "/usr/share/fonts/truetype/ubuntu/Ubuntu-B.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        NULL
    };
    static const char *mono_paths[] = {
        "assets/fonts/JetBrainsMono-Regular.ttf",
        "/usr/share/fonts/truetype/ubuntu/UbuntuMono-R.ttf",
        "/usr/share/fonts/truetype/liberation2/LiberationMono-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        NULL
    };
    for (int i = 0; reg_paths[i]  && !g_ttf_reg_buf;  ++i) g_ttf_reg_buf  = load_file_bytes(reg_paths[i],  &g_ttf_reg_sz);
    for (int i = 0; med_paths[i]  && !g_ttf_med_buf;  ++i) g_ttf_med_buf  = load_file_bytes(med_paths[i],  &g_ttf_med_sz);
    for (int i = 0; bold_paths[i] && !g_ttf_bold_buf; ++i) g_ttf_bold_buf = load_file_bytes(bold_paths[i], &g_ttf_bold_sz);
    for (int i = 0; mono_paths[i] && !g_ttf_mono_buf; ++i) g_ttf_mono_buf = load_file_bytes(mono_paths[i], &g_ttf_mono_sz);
    if (!g_ttf_med_buf) {
        g_ttf_med_buf  = g_ttf_reg_buf;
        g_ttf_med_sz  = g_ttf_reg_sz;
    }
    if (!g_ttf_bold_buf) {
        g_ttf_bold_buf = g_ttf_med_buf;
        g_ttf_bold_sz = g_ttf_med_sz;
    }
    if (!g_ttf_mono_buf) {
        g_ttf_mono_buf = g_ttf_reg_buf;
        g_ttf_mono_sz = g_ttf_reg_sz;
    }

    g_fonts[0].ttf_data = g_ttf_reg_buf;
    g_fonts[0].ttf_size = g_ttf_reg_sz; /* REGULAR */
    g_fonts[1].ttf_data = g_ttf_med_buf;
    g_fonts[1].ttf_size = g_ttf_med_sz; /* BOLD/MED */
    g_fonts[2].ttf_data = g_ttf_reg_buf;
    g_fonts[2].ttf_size = g_ttf_reg_sz; /* SMALL   */
    g_fonts[3].ttf_data = g_ttf_reg_buf;
    g_fonts[3].ttf_size = g_ttf_reg_sz; /* LARGE   */
    g_fonts[4].ttf_data = g_ttf_bold_buf;
    g_fonts[4].ttf_size = g_ttf_bold_sz; /* TITLE   */
    g_fonts[FONT_MONO].ttf_data = g_ttf_mono_buf;
    g_fonts[FONT_MONO].ttf_size = g_ttf_mono_sz;
#ifdef USE_FREETYPE
    g_fonts[FONT_MONO].is_mono = 1;
    if (g_ft_lib && g_ft_fallback_count == 0) {
        if (g_ttf_mono_buf && g_ft_fallback_count < FT_FALLBACK_MAX) {
            if (FT_New_Memory_Face(g_ft_lib, g_ttf_mono_buf, (FT_Long)g_ttf_mono_sz, 0,
                                   &g_ft_fallbacks[g_ft_fallback_count]) == 0) {
                g_ft_fallback_px[g_ft_fallback_count++] = 0.0f;
            }
        }
        static const char *const fallback_paths[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
            "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        };
        for (usize i = 0; i < ArrayCount(fallback_paths) && g_ft_fallback_count < FT_FALLBACK_MAX; ++i) {
            if (FT_New_Face(g_ft_lib, fallback_paths[i], 0,
                            &g_ft_fallbacks[g_ft_fallback_count]) == 0) {
                g_ft_fallback_px[g_ft_fallback_count++] = 0.0f;
            }
        }
    }
#endif
}

float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len) {
    if (!text || len <= 0) return 0.0f;
    float px = font_px * font_tag_scale(font_tag);
    BakedFont *bf = font_for_tag(font_tag);
    bake_font(bf, px);
    if (!bf->ttf_data) return (float)len * (px * 0.55f);
#ifdef USE_FREETYPE
    float w = 0.0f;
    FT_UInt prev_gid = 0;
    int has_kern = bf->face && !bf->is_mono && FT_HAS_KERNING(bf->face);
    const unsigned char *p = (const unsigned char *)text;
    const unsigned char *end = p + len;
    while (p < end && *p) {
        u32 cp = utf8_next_cp(&p, end);
        if (cp < 32) continue;
        const BakedGlyph *g = ft_get_glyph(bf, cp);
        if (!g) continue;
        if (has_kern && prev_gid && g->glyph_index) {
            FT_Vector kv;
            if (FT_Get_Kerning(bf->face, prev_gid, g->glyph_index, FT_KERNING_DEFAULT, &kv) == 0)
                w += (float)(kv.x >> 6);
        }
        w += g->xadvance;
        prev_gid = g->glyph_index;
    }
    return w / g_dpi_scale;
#else
    float w = 0.0f;
    for (i32 i = 0; i < len && text[i]; i++) {
        unsigned char ch = (unsigned char)text[i];
        if (ch >= 32 && ch < 128) w += bf->cdata[ch - 32].xadvance;
    }
    return w / g_dpi_scale;
#endif
}

void backend_set_clipboard(const char *text) {
    if (!text) return;
    usize raw_len = strnlen(text, HOST_CLIPBOARD_MAX);
    usize len = text_prefix((const unsigned char *)text, raw_len, HOST_CLIPBOARD_MAX - 1);
    if (len + 1 > g_clip_cap) {
        usize cap = len + 1;
        char *buf = (char *)realloc(g_clip_text, cap);
        if (!buf) return;
        g_clip_text = buf;
        g_clip_cap = cap;
    }
    memcpy(g_clip_text, text, len);
    g_clip_text[len] = '\0';
    g_clip_len = len;
    if (g_dpy && g_win) {
        XSetSelectionOwner(g_dpy, g_atom_clip, g_win, CurrentTime);
        XFlush(g_dpy);
    }
}

static Cursor backend_resolve_cursor(i32 cursor) {
    if (cursor < UI_CURSOR_DEFAULT || cursor >= UI_CURSOR_COUNT) cursor = UI_CURSOR_DEFAULT;
    if (g_cursors[cursor]) return g_cursors[cursor];
    /* Safe contextual fallbacks if a target platform/theme lacks specialized cursors. */
    if (cursor == UI_CURSOR_GRABBING) {
        if (g_cursors[UI_CURSOR_MOVE]) return g_cursors[UI_CURSOR_MOVE];
        if (g_cursors[UI_CURSOR_HAND]) return g_cursors[UI_CURSOR_HAND];
    } else if (cursor == UI_CURSOR_GRAB) {
        if (g_cursors[UI_CURSOR_HAND]) return g_cursors[UI_CURSOR_HAND];
    } else if (cursor == UI_CURSOR_RESIZE_NWSE || cursor == UI_CURSOR_RESIZE_NESW) {
        if (g_cursors[UI_CURSOR_RESIZE_EW]) return g_cursors[UI_CURSOR_RESIZE_EW];
    }
    return g_cursors[UI_CURSOR_DEFAULT] ? g_cursors[UI_CURSOR_DEFAULT] : None;
}

void backend_set_cursor(i32 cursor) {
    if (g_headless || !g_dpy || !g_win) return;
    if (cursor < UI_CURSOR_DEFAULT || cursor >= UI_CURSOR_COUNT) cursor = UI_CURSOR_DEFAULT;
    if (cursor != g_last_cursor) {
        g_last_cursor = cursor;
        XDefineCursor(g_dpy, g_win, backend_resolve_cursor(cursor));
    }
}

void backend_set_window_title(const char *title) {
    if (g_headless || !g_dpy || !g_win || !title || !title[0]) return;
    if (strcmp(g_last_title, title) != 0) {
        snprintf(g_last_title, sizeof(g_last_title), "%s", title);
        XStoreName(g_dpy, g_win, g_last_title);
    }
}

void backend_set_window_icon(const u32 *argb, i32 w, i32 h) {
    if (g_headless || !g_dpy || !g_win || !argb || w <= 0 || h <= 0) return;
    usize count = 2u + (usize)w * (usize)h;
    usize *prop = (usize *)malloc(count * sizeof(usize));
    if (!prop) return;
    prop[0] = (usize)w;
    prop[1] = (usize)h;
    for (usize i = 0; i < (usize)w * (usize)h; ++i) prop[2u + i] = (usize)argb[i];
    Atom net_wm_icon = XInternAtom(g_dpy, "_NET_WM_ICON", False);
    XChangeProperty(g_dpy, g_win, net_wm_icon, XA_CARDINAL, 32, PropModeReplace,
                    (const unsigned char *)prop, (int)count);
    free(prop);
}

/* ---- OpenGL Rendering ---- */
/* Fast-path batch for flat axis-aligned rectangles (solid or vertical gradient):
 * bypasses the GLSL SDF fragment shader on software/VM GL like llvmpipe while
 * keeping exact submission order relative to rounded SDF rects, clips, and text. */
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

/* Batched textured glyph quads: coalesces consecutive same-font, same-clip
 * DRAW_CMD_TEXT runs (e.g. syntax-highlighted source spans) into 1 GL draw call. */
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
    solid_flush();
    sdf_flush();
    text_flush();
}

static void gl_draw_rect_grad(float x, float y, float w, float h, DrawColor top, DrawColor bot) {
    if (!(w > 0.0f && h > 0.0f)) return;
    if (g_text_count) text_flush();
    if (g_sdf.count) sdf_flush();
    if (g_solid_count == SOLID_BATCH_CAP) solid_flush();
    float s = g_dpi_scale;
    float x0 = floorf(x * s + 0.5f);
    float y0 = floorf(y * s + 0.5f);
    float x1 = floorf((x + w) * s + 0.5f);
    float y1 = floorf((y + h) * s + 0.5f);
    if (x1 <= x0) x1 = x0 + 1.0f;
    if (y1 <= y0) y1 = y0 + 1.0f;
    g_solid_quads[g_solid_count++] = (SolidQuad){ x0, y0, x1 - x0, y1 - y0, top, bot };
}

static void sdf_push_logical(DrawSDFRect r) {
    if (!(r.w > 0.0f && r.h > 0.0f)) return;
    float s = g_dpi_scale;
    r.x *= s;
    r.y *= s;
    r.w *= s;
    r.h *= s;
    r.radii[0] *= s;
    r.radii[1] *= s;
    r.radii[2] *= s;
    r.radii[3] *= s;
    if (r.border > 0.0f) r.border = Max(1.0f, floorf(r.border * s + 0.5f));
    if (r.softness > 1.25f) r.softness *= s;
    else r.softness = 0.65f;
    sdf_push(r);
}

static void gl_set_scissor_logical(int x, int y, int w, int h) {
    float s = g_dpi_scale;
    int px0 = (int)floorf((float)x * s + 0.5f);
    int py0 = (int)floorf((float)y * s + 0.5f);
    int px1 = (int)floorf((float)(x + w) * s + 0.5f);
    int py1 = (int)floorf((float)(y + h) * s + 0.5f);
    px0 = Clamp(0, px0, g_phys_w);
    py0 = Clamp(0, py0, g_phys_h);
    px1 = Clamp(px0, px1, g_phys_w);
    py1 = Clamp(py0, py1, g_phys_h);
    glScissor(px0, g_phys_h - py1, px1 - px0, py1 - py0);
}

static void gl_draw_rect(float x, float y, float w, float h, DrawColor c) {
    gl_draw_rect_grad(x, y, w, h, c, c);
}

static int color_eq(DrawColor a, DrawColor b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static int sdf_is_flat_vgrad(const DrawSDFRect *r) {
    if (r->border > 0.0f) return 0;
    if (r->radii[0] > 0.0f || r->radii[1] > 0.0f || r->radii[2] > 0.0f || r->radii[3] > 0.0f)
        return 0;
    return color_eq(r->colors[0], r->colors[1]) && color_eq(r->colors[2], r->colors[3]);
}

#ifndef FASTC_STANDALONE
static void gl_draw_rect_outline(float x, float y, float w, float h, DrawColor c) {
    gl_draw_rect(x,         y,         w, 1, c);
    gl_draw_rect(x,         y + h - 1, w, 1, c);
    gl_draw_rect(x,         y,         1, h, c);
    gl_draw_rect(x + w - 1, y,         1, h, c);
}
#endif

#include "backend_x11_icons.h"

static void gl_draw_text(i32 font_tag, float x, float y, float font_px, const char *str, DrawColor c) {
    if (g_solid_count) solid_flush();
    if (g_sdf.count) sdf_flush();
    if (!str || !str[0]) return;
    float px_sz = font_px * font_tag_scale(font_tag);
    BakedFont *bf = font_for_tag(font_tag);
    bake_font(bf, px_sz);
    if (!bf->ttf_data) return;
#ifdef USE_FREETYPE
    if (!bf->tex) return;
    if (g_text_count && g_text_tex != bf->tex) text_flush();
    g_text_tex = bf->tex;
    const unsigned char *s = (const unsigned char *)str;
    const unsigned char *end = s + strlen(str);
    float pen_x = floorf(x * g_dpi_scale + 0.5f);
    float base_y = floorf(y * g_dpi_scale + 0.5f) + bf->ascent;
    FT_UInt prev_gid = 0;
    int has_kern = bf->face && !bf->is_mono && FT_HAS_KERNING(bf->face);
    for (const unsigned char *p = s; p < end && *p; ) {
        u32 cp = utf8_next_cp(&p, end);
        if (cp < 32) continue;
        const BakedGlyph *g = ft_get_glyph(bf, cp);
        if (!g) continue;
        if (has_kern && prev_gid && g->glyph_index) {
            FT_Vector kv;
            if (FT_Get_Kerning(bf->face, prev_gid, g->glyph_index, FT_KERNING_DEFAULT, &kv) == 0)
                pen_x += (float)(kv.x >> 6);
        }
        if (g->x1 > g->x0 && g->y1 > g->y0) {
            if (bf->dirty) {
                text_flush();
                ft_upload_if_dirty(bf);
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
    }
    if (bf->dirty) ft_upload_if_dirty(bf);
#else
    if (g_text_count && g_text_tex != bf->tex) text_flush();
    g_text_tex = bf->tex;
    float px = floorf(x);
    float py = floorf(y) + bf->ascent;
    for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
        if (*p < 32 || *p >= 128) continue;
        stbtt_aligned_quad q;
        stbtt_GetBakedQuad(bf->cdata, FONT_ATLAS_W, FONT_ATLAS_H, *p - 32, &px, &py, &q, 1);
        if (g_text_count == TEXT_BATCH_CAP) text_flush();
        g_text_quads[g_text_count++] = (TextQuad){ q.x0, q.y0, q.x1, q.y1, q.s0, q.t0, q.s1, q.t1, c };
    }
#endif
}

static void begin_frame(int win_w, int win_h) {
    int pw = g_phys_w > 0 ? g_phys_w : Max(1, (int)floorf((float)win_w * g_dpi_scale + 0.5f));
    int ph = g_phys_h > 0 ? g_phys_h : Max(1, (int)floorf((float)win_h * g_dpi_scale + 0.5f));
    g_phys_w = pw;
    g_phys_h = ph;
    glViewport(0, 0, pw, ph);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, pw, ph, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, pw, ph);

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
                } else {
                    if (g_text_count) text_flush();
                    if (g_solid_count) solid_flush();
                    sdf_push_logical(cmd->u.sdf.rect);
                }
                break;
            case DRAW_CMD_CLIP: {
                DrawRect r = cmd->u.clip.rect;
                if (r.w >= DRAW_STREAM_UNCLIPPED || r.h >= DRAW_STREAM_UNCLIPPED) {
                    glScissor(0, 0, g_phys_w, g_phys_h);
                } else {
                    gl_set_scissor_logical(r.x, r.y, r.w, r.h);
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
                    gl_draw_ui_icon(cmd->u.icon.id, cmd->u.icon.rect, cmd->u.icon.color, g_dpi_scale);
                }
                break;
            }
        }
    }
    render_flush_all();
    glDisable(GL_SCISSOR_TEST);
}

static void render_overlays(const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    /* Render tooltip/toast/badge using FONT_SMALL (slot 2) so they never
     * thrash g_fonts[0]'s baked_px against the app's primary UI font size. */
    if (out->tooltip_text && out->tooltip_text[0]) {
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
        for (int index = 0; index < line_count; ++index) {
            float lw = backend_measure_text(2, sz, lines[index], (i32)lens[index]);
            if (lw > max_w) max_w = lw;
        }
        float pad_x = 10.0f;
        float pad_y = 7.0f;
        float line_h = ceilf(sz * 0.85f + 4.0f);
        float bw = ceilf(max_w) + pad_x * 2.0f;
        float bh = (float)line_count * line_h + pad_y * 2.0f - 3.0f;
        float x = floorf(mp.x + 14.0f);
        float y = floorf(mp.y + 20.0f);
        if (x + bw > win_w - 6) x = floorf(mp.x - bw - 10.0f);
        if (y + bh > win_h - 6) y = floorf(mp.y - bh - 10.0f);
        if (x < 6) x = 6;
        if (y < 6) y = 6;
        DrawColor shadow = {0, 0, 0, 128};
        DrawColor fill = {24, 28, 36, 248};
        DrawColor border = {76, 86, 104, 255};
        sdf_push_logical((DrawSDFRect){
            x - 2.0f, y + 3.0f, bw + 4.0f, bh + 4.0f,
            {shadow, shadow, shadow, shadow}, {5.0f, 5.0f, 5.0f, 5.0f}, 0.0f, 6.0f
        });
        sdf_push_logical((DrawSDFRect){
            x, y, bw, bh,
            {fill, fill, fill, fill}, {3.5f, 3.5f, 3.5f, 3.5f}, 0.0f, 0.75f
        });
        sdf_push_logical((DrawSDFRect){
            x, y, bw, bh,
            {border, border, border, border}, {3.5f, 3.5f, 3.5f, 3.5f}, 1.0f, 0.65f
        });
        sdf_flush();
        for (int index = 0; index < line_count; ++index) {
            if (lens[index] <= 0) continue;
            char line_buf[256];
            int copy_len = lens[index] < (int)sizeof(line_buf) - 1 ? lens[index] : (int)sizeof(line_buf) - 1;
            memcpy(line_buf, lines[index], (usize)copy_len);
            line_buf[copy_len] = '\0';
            DrawColor text_col = index == 0 ? (DrawColor){234, 240, 248, 255}
                                           : (DrawColor){166, 178, 196, 255};
            if (index > 0 && copy_len >= 4 && line_buf[0] == ' ' && line_buf[1] == ' ' &&
                line_buf[2] == 'L' && line_buf[3] >= '0' && line_buf[3] <= '9') {
                text_col = (DrawColor){242, 186, 118, 255};
            } else if (index > 0 && copy_len >= 7 && memcmp(line_buf, "Linter:", 7) == 0) {
                text_col = strstr(line_buf, "clean") ? (DrawColor){132, 204, 178, 255}
                                                     : (DrawColor){246, 152, 108, 255};
            }
            gl_draw_text(2, x + pad_x, y + pad_y + (float)index * line_h, sz, line_buf, text_col);
        }
    }
    render_flush_all();
}

#ifndef FASTC_STANDALONE
static float render_clang_badge(int win_w, int win_h) {
    if (g_rt.sup.clang_mu) os_mutex_lock(g_rt.sup.clang_mu);
    int done = g_rt.sup.clang_done, warns = g_rt.sup.clang_warns, errs = g_rt.sup.clang_errs;
    if (g_rt.sup.clang_mu) os_mutex_unlock(g_rt.sup.clang_mu);
    if (!done) return (float)win_w - 10.0f;

    char badge[64];
    DrawColor fg = {152, 160, 174, 215};
    if (errs > 0) {
        snprintf(badge, sizeof(badge), "clang: %d err, %d warn", errs, warns);
        fg = (DrawColor){224, 152, 146, 235};
    } else if (warns > 0) {
        snprintf(badge, sizeof(badge), "clang: %d warn", warns);
        fg = (DrawColor){226, 198, 134, 235};
    } else {
        snprintf(badge, sizeof(badge), "clang: clean");
    }
    float sz = 15.0f; /* font_tag=2 scales by 0.80 -> 12px without thrashing g_fonts[0] */
    float tw = backend_measure_text(2, sz, badge, (i32)strlen(badge));
    float bw = ceilf(tw + 16.0f), bh = 22.0f;
    float x = floorf((float)win_w - bw - 10.0f), y = floorf((float)win_h - bh - 8.0f);
    gl_draw_rect(x, y, bw, bh, (DrawColor){28, 31, 37, 225});
    gl_draw_rect_outline(x, y, bw, bh, (DrawColor){58, 63, 72, 220});
    gl_draw_text(2, x + 8.0f, y + 4.0f, sz, badge, fg);
    return x - 8.0f;
}

static int render_host_update_pill(int win_w, int win_h, Vec2 mp, float right_x) {
    if (!g_rt.sup.host_outdated) {
        g_rt.sup.host_pill_x = g_rt.sup.host_pill_y = 0.0f;
        g_rt.sup.host_pill_w = g_rt.sup.host_pill_h = 0.0f;
        return 0;
    }
    const char *label = recorder_is_active()
        ? "Host updated · Restart after rec"
        : "Host updated · Restart";
    float sz = 15.0f;
    float tw = backend_measure_text(2, sz, label, (i32)strlen(label));
    float bw = ceilf(tw + 18.0f), bh = 22.0f;
    float x = floorf(right_x - bw);
    if (x < 10.0f) x = 10.0f;
    float y = floorf((float)win_h - bh - 8.0f);
    (void)win_w;
    g_rt.sup.host_pill_x = x;
    g_rt.sup.host_pill_y = y;
    g_rt.sup.host_pill_w = bw;
    g_rt.sup.host_pill_h = bh;

    int hovered = !g_rt.sup.overlay.active &&
                  mp.x >= x && mp.x <= x + bw &&
                  mp.y >= y && mp.y <= y + bh;
    DrawColor bg = hovered ? (DrawColor){46, 62, 86, 246} : (DrawColor){34, 44, 58, 238};
    DrawColor border = hovered ? (DrawColor){118, 156, 210, 255} : (DrawColor){86, 114, 154, 240};
    DrawColor fg = hovered ? (DrawColor){240, 246, 254, 255} : (DrawColor){216, 228, 244, 245};
    gl_draw_rect(x, y, bw, bh, bg);
    gl_draw_rect_outline(x, y, bw, bh, border);
    gl_draw_text(2, x + 9.0f, y + 4.0f, sz, label, fg);
    return hovered;
}

static void render_crash_overlay(int win_w, int win_h) {
    CrashOverlay *ov = &g_rt.sup.overlay;
    if (!ov->active) return;

    gl_draw_rect(0, 0, (float)win_w, (float)win_h, (DrawColor){14, 16, 20, 170});
    float pw = (float)win_w - 100.0f;
    if (pw > 880.0f) pw = 880.0f;
    if (pw < 420.0f) pw = (float)win_w - 32.0f;
    int bt_show = ov->bt_count > 6 ? 6 : ov->bt_count;
    float ph = 112.0f + (ov->snippet_count > 0 ? (float)(ov->snippet_count * 21 + 28) : 0.0f)
               + (bt_show > 0 ? (float)(bt_show * 19 + 28) : 0.0f) + 34.0f;
    if (ph > (float)win_h - 48.0f) ph = (float)win_h - 48.0f;
    float px = floorf(((float)win_w - pw) * 0.5f);
    float py = floorf(((float)win_h - ph) * 0.5f);

    gl_draw_rect(px, py, pw, ph, (DrawColor){28, 31, 37, 250});
    gl_draw_rect_outline(px, py, pw, ph, (DrawColor){74, 80, 92, 255});
    gl_draw_rect(px, py, pw, 38.0f, (DrawColor){38, 42, 50, 255});
    gl_draw_rect(px, py + 38.0f, pw, 1.0f, (DrawColor){62, 68, 78, 255});
    gl_draw_text(1, px + 16.0f, py + 11.0f, 15.0f, ov->title, (DrawColor){232, 236, 242, 255});

    float cbx = px + pw - 86.0f, cby = py + 7.0f, cbw = 74.0f, cbh = 24.0f;
    ov->close_btn_x = cbx;
    ov->close_btn_y = cby;
    ov->close_btn_w = cbw;
    ov->close_btn_h = cbh;
    gl_draw_rect(cbx, cby, cbw, cbh, (DrawColor){50, 55, 65, 255});
    gl_draw_rect_outline(cbx, cby, cbw, cbh, (DrawColor){86, 92, 105, 255});
    gl_draw_text(0, cbx + 10.0f, cby + 5.0f, 13.0f, "Dismiss", (DrawColor){216, 222, 230, 255});

    float y = py + 50.0f;
    gl_draw_text(1, px + 16.0f, y, 14.0f, ov->summary, (DrawColor){222, 226, 232, 255});
    y += 26.0f;

    if (ov->snippet_count > 0) {
        char hdr[320];
        snprintf(hdr, sizeof(hdr), "Source (%s:%d)", ov->src_file, ov->src_line);
        gl_draw_text(0, px + 16.0f, y, 13.0f, hdr, (DrawColor){154, 162, 176, 255});
        y += 20.0f;
        float box_h = (float)(ov->snippet_count * 21 + 10);
        gl_draw_rect(px + 16.0f, y, pw - 32.0f, box_h, (DrawColor){20, 22, 26, 255});
        gl_draw_rect_outline(px + 16.0f, y, pw - 32.0f, box_h, (DrawColor){52, 56, 65, 255});
        float sy = y + 5.0f;
        for (int i = 0; i < ov->snippet_count; i++) {
            int is_hit = (ov->snippet_line_no[i] == ov->src_line);
            if (is_hit) gl_draw_rect(px + 17.0f, sy - 1.0f, pw - 34.0f, 20.0f, (DrawColor){54, 60, 72, 255});
            char ln[300];
            snprintf(ln, sizeof(ln), "%s %4d | %.220s", is_hit ? ">" : " ", ov->snippet_line_no[i], ov->snippet[i]);
            gl_draw_text(is_hit ? 1 : 0, px + 24.0f, sy + 2.0f, 13.0f, ln,
                         is_hit ? (DrawColor){242, 245, 250, 255} : (DrawColor){174, 180, 190, 255});
            sy += 21.0f;
        }
        y += box_h + 12.0f;
    }

    if (bt_show > 0) {
        gl_draw_text(0, px + 16.0f, y, 13.0f, ov->is_runtime_crash ? "Call stack" : "Compiler output",
                     (DrawColor){154, 162, 176, 255});
        y += 20.0f;
        for (int i = 0; i < bt_show; i++) {
            gl_draw_text(0, px + 24.0f, y, 13.0f, ov->bt_lines[i], (DrawColor){184, 190, 200, 255});
            y += 19.0f;
        }
    }
    gl_draw_text(0, px + 16.0f, py + ph - 24.0f, 12.0f,
                 "App rolled back to last working generation. Press Esc or Dismiss, or save a fix to auto-clear.",
                 (DrawColor){142, 148, 160, 255});
}
#endif /* !FASTC_STANDALONE */

#ifdef USE_LIBTCC_JIT
enum { LAUNCH_ROW = 44 };
static int launch_index, launch_first;
static unsigned char launch_keys[256];

typedef struct {
    DrawRect panel;
    DrawRect list;
    DrawRect right;
} LaunchLayout;

/* Drawing and hit testing share the same resize-aware viewport. */
static LaunchLayout launch_layout(int w, int h) {
    int pw = Max(320, Min(1120, w - 48));
    int ph = Max(260, Min(700, h - 48));
    int px = (w - pw) / 2;
    int py = (h - ph) / 2;
    int list_w = Max(200, (pw * 42) / 100);
    int inner_y = py + 54;
    int inner_h = Max(LAUNCH_ROW, ph - 96);
    int rows = Max(1, inner_h / LAUNCH_ROW);
    int n = launcher_count();
    launch_index = Max(0, Min(launch_index, n - 1));
    launch_first = Max(0, Min(launch_first, n - rows));
    launch_first = Max(launch_index - rows + 1, Min(launch_first, launch_index));
    LaunchLayout L;
    L.panel = (DrawRect){ px, py, pw, ph };
    L.list  = (DrawRect){ px + 16, inner_y, list_w - 24, rows * LAUNCH_ROW };
    L.right = (DrawRect){ px + list_w + 8, inner_y, Max(120, pw - list_w - 24), inner_h };
    return L;
}

static DrawRect launch_new_win_btn_rect(DrawRect list, int row_y) {
    int bw = 88, bh = 24;
    return (DrawRect){ list.x + list.w - bw - 8, row_y + (LAUNCH_ROW - bh) / 2, bw, bh };
}

static int gl_draw_wrapped_lines(int font_tag, int x, int y, int max_w, int line_h,
                                 float font_px, const char *text, DrawColor color, int max_lines) {
    if (!text || !*text || max_lines <= 0) return 0;
    int drawn = 0;
    const char *p = text;
    int approx_chars = Max(16, (int)((float)max_w / (font_px * 0.62f)));
    while (*p && drawn < max_lines) {
        while (*p == '\r') p++;
        if (*p == '\n') {
            p++;
            continue;
        }
        const char *nl = strchr(p, '\n');
        int seg_len = nl ? (int)(nl - p) : (int)strlen(p);
        int take = seg_len;
        if (take > approx_chars) {
            take = approx_chars;
            for (int k = take; k > approx_chars / 2; --k) {
                if (p[k] == ' ' || p[k] == '\t' || p[k] == '/') {
                    take = k;
                    break;
                }
            }
        }
        char line_buf[256];
        int copy_n = Min(take, (int)sizeof(line_buf) - 1);
        memcpy(line_buf, p, (usize)copy_n);
        line_buf[copy_n] = '\0';
        gl_draw_text(font_tag, (float)x, (float)(y + drawn * line_h), font_px, line_buf, color);
        drawn++;
        p += take;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\n') p++;
    }
    return drawn;
}

static void render_launcher(int w, int h) {
    LaunchLayout L = launch_layout(w, h);
    DrawRect panel = L.panel, list = L.list, right = L.right;
    DrawColor bg = {24, 27, 33, 255}, card = {30, 34, 42, 255}, seam = {56, 63, 76, 255};
    DrawColor fg = {234, 239, 248, 255}, muted = {152, 166, 188, 255};
    DrawColor err_bg = {52, 26, 28, 255}, err_fg = {255, 162, 152, 255}, err_hdr = {255, 114, 108, 255};
    DrawColor warn_fg = {246, 206, 126, 255}, ok_fg = {132, 214, 184, 255};

    int n = launcher_count();
    const char *active_base = strrchr(g_rt.app_dir, '/');
    char title[160];
    snprintf(title, sizeof(title), "Host Control Panel   ·   Active: %s (gen %d)   ·   %d apps",
             (active_base && active_base[1]) ? active_base + 1 : g_rt.app_dir,
             g_rt.active_gen, n);

    begin_frame(w, h);
    gl_draw_rect(0, 0, w, h, (DrawColor){14, 16, 20, 224});
    gl_draw_rect(panel.x - 1, panel.y - 1, panel.w + 2, panel.h + 2, seam);
    gl_draw_rect(panel.x, panel.y, panel.w, panel.h, bg);
    gl_draw_rect(panel.x, panel.y, panel.w, 42, card);
    gl_draw_rect(panel.x, panel.y + 42, panel.w, 1, seam);
    gl_draw_text(1, (float)(panel.x + 16), (float)(panel.y + 11), 18, title, fg);

    /* Left column: App catalog */
    gl_draw_rect(list.x - 1, list.y - 1, list.w + 2, list.h + 2, seam);
    gl_draw_rect(list.x, list.y, list.w, list.h, card);
    render_flush_all();
    glEnable(GL_SCISSOR_TEST);
    gl_set_scissor_logical(list.x, list.y, list.w, list.h);
    if (!n) gl_draw_text(0, (float)(list.x + 12), (float)(list.y + 12), 14, "No apps discovered in apps/*", muted);
    for (int row = 0; row < list.h / LAUNCH_ROW && launch_first + row < n; ++row) {
        int i = launch_first + row, y = list.y + row * LAUNCH_ROW;
        const char *path = launcher_path(i);
        const char *base = strrchr(path, '/');
        int is_cur = (strcmp(path, g_rt.app_dir) == 0);
        if (i == launch_index)
            gl_draw_rect(list.x, y, list.w, LAUNCH_ROW, (DrawColor){46, 68, 98, 255});
        else if (row & 1)
            gl_draw_rect(list.x, y, list.w, LAUNCH_ROW, (DrawColor){34, 38, 47, 255});
        int x = list.x + 10;
        if (is_cur) {
            gl_draw_text(1, (float)x, (float)(y + 6), 12, "ACTIVE", ok_fg);
            x += 54;
        } else if (launcher_recent(i)) {
            gl_draw_text(0, (float)x, (float)(y + 6), 12, "Recent", (DrawColor){142, 190, 232, 255});
            x += 50;
        }
        gl_draw_text(1, (float)x, (float)(y + 4), 15, (base && base[1]) ? base + 1 : path, fg);
        gl_draw_text(0, (float)(list.x + 10), (float)(y + 24), 12, path, muted);

        DrawRect nb = launch_new_win_btn_rect(list, y);
        gl_draw_rect(nb.x - 1, nb.y - 1, nb.w + 2, nb.h + 2, seam);
        gl_draw_rect(nb.x, nb.y, nb.w, nb.h, (i == launch_index) ? (DrawColor){58, 74, 96, 255} : (DrawColor){39, 44, 54, 255});
        gl_draw_text(0, (float)(nb.x + 8), (float)(nb.y + 5), 12, "New Window", fg);
    }
    render_flush_all();
    glDisable(GL_SCISSOR_TEST);

    /* Right column: Exact Error Box (when present) + Structured Host Event Log */
    int ry = right.y;
    int rh = right.h;
    const char *err_detail = host_last_error_detail();
    const char *err_title = host_last_error_title();
    if (err_detail && *err_detail) {
        int eh = Min(176, Max(96, rh / 3));
        gl_draw_rect(right.x - 1, ry - 1, right.w + 2, eh + 2, err_hdr);
        gl_draw_rect(right.x, ry, right.w, eh, err_bg);
        gl_draw_text(1, (float)(right.x + 12), (float)(ry + 8), 14,
                     (err_title && *err_title) ? err_title : "Launch / Runtime Error", err_hdr);
        render_flush_all();
        glEnable(GL_SCISSOR_TEST);
        gl_set_scissor_logical(right.x + 8, ry + 26, Max(1, right.w - 16), Max(1, eh - 32));
        gl_draw_wrapped_lines(FONT_MONO, right.x + 12, ry + 30, right.w - 24, 16, 12.5f,
                              err_detail, err_fg, (eh - 36) / 16);
        render_flush_all();
        glDisable(GL_SCISSOR_TEST);
        ry += eh + 12;
        rh -= eh + 12;
    }

    if (rh > 48) {
        gl_draw_rect(right.x - 1, ry - 1, right.w + 2, rh + 2, seam);
        gl_draw_rect(right.x, ry, right.w, rh, card);
        gl_draw_rect(right.x, ry, right.w, 28, (DrawColor){36, 41, 50, 255});
        gl_draw_rect(right.x, ry + 28, right.w, 1, seam);
        char log_hdr[64];
        u32 ev_n = host_event_count();
        snprintf(log_hdr, sizeof(log_hdr), "Host Event Log (%u events)", ev_n);
        gl_draw_text(1, (float)(right.x + 10), (float)(ry + 6), 13, log_hdr, fg);
        render_flush_all();
        glEnable(GL_SCISSOR_TEST);
        gl_set_scissor_logical(right.x + 4, ry + 30, Max(1, right.w - 8), Max(1, rh - 34));
        int log_y = ry + 34;
        int line_h = 18;
        int max_rows = Max(1, (rh - 40) / line_h);
        if (ev_n == 0) {
            gl_draw_text(0, (float)(right.x + 12), (float)log_y, 13, "No host events recorded yet.", muted);
        } else {
            int shown = 0;
            for (int k = (int)ev_n - 1; k >= 0 && shown < max_rows; --k, ++shown) {
                const HostEventEntry *e = host_event_at((u32)k);
                if (!e) continue;
                DrawColor lc = (e->level == HOST_LOG_ERROR) ? err_fg
                             : (e->level == HOST_LOG_WARN)  ? warn_fg : muted;
                char row_buf[320];
                snprintf(row_buf, sizeof(row_buf), "%6.1fs [%-7s] %s",
                         e->time_sec, e->category, e->message);
                gl_draw_text(FONT_MONO, (float)(right.x + 10), (float)(log_y + shown * line_h), 12.0f, row_buf, lc);
            }
        }
        render_flush_all();
        glDisable(GL_SCISSOR_TEST);
    }

    int fy = panel.y + panel.h - 28;
    gl_draw_rect(panel.x, fy - 8, panel.w, 1, seam);
    gl_draw_text(0, (float)(panel.x + 16), (float)fy, 13,
                 "Enter/Click: switch   Shift+Enter/[New Window]: new window   Shift+R: restart app   R: refresh   Esc/Ctrl+Alt+P: close",
                 muted);
    render_flush_all();
}
#endif

void backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    if (g_headless) return;
#ifdef USE_LIBTCC_JIT
    if (launcher_visible()) {
        backend_set_cursor(UI_CURSOR_DEFAULT);
        render_launcher(win_w, win_h);
        glXSwapBuffers(g_dpy, g_win);
        return;
    }
#endif
    if (out->window_title && out->window_title[0]) {
        backend_set_window_title(out->window_title);
    }
    /* Cache requests, not observed geometry: leave subsequent user resizes alone.
       Bound conversion to X11's 16-bit dimensions (also rejects NaN/infinity).
       Suppress the initial default app->window.size when user/handoff geometry
       was restored, and never resize while maximized. */
    int desired_w = 0, desired_h = 0;
    if (out->window_size.x > 0.0f && out->window_size.x <= 65535.0f &&
        out->window_size.y > 0.0f && out->window_size.y <= 65535.0f) {
        desired_w = Max(1, (int)out->window_size.x);
        desired_h = Max(1, (int)out->window_size.y);
    }
    if (desired_w != g_desired_w || desired_h != g_desired_h) {
        int first_report = (g_desired_w == 0 && g_desired_h == 0);
        g_desired_w = desired_w;
        g_desired_h = desired_h;
        if (desired_w && desired_h && (desired_w != win_w || desired_h != win_h) &&
            !(first_report && g_suppress_initial_app_resize) &&
            g_win_geom.maximized == 0) {
            int pw = (int)floorf((float)desired_w * g_dpi_scale + 0.5f);
            int ph = (int)floorf((float)desired_h * g_dpi_scale + 0.5f);
            int cw = Clamp(HOST_WIN_MIN_W, pw, Max(HOST_WIN_MIN_W, g_work_w));
            int ch = Clamp(HOST_WIN_MIN_H, ph, Max(HOST_WIN_MIN_H, g_work_h));
            XResizeWindow(g_dpy, g_win, (unsigned)cw, (unsigned)ch);
        }
    }
#ifndef FASTC_STANDALONE
    fastc_prof_begin("render_draw_stream");
#endif
    render_draw_stream(ds, win_w, win_h, out->font_px > 0.0f ? out->font_px : 16.0f);
#ifndef FASTC_STANDALONE
    fastc_prof_end();
#endif
    render_overlays(out, mp, win_w, win_h);
#ifndef FASTC_STANDALONE
    float right_edge = render_clang_badge(win_w, win_h);
    int pill_hovered = render_host_update_pill(win_w, win_h, mp, right_edge);
    i32 cur = pill_hovered ? UI_CURSOR_HAND
            : (out->cursor_kind != UI_CURSOR_DEFAULT ? out->cursor_kind
               : (out->want_hand_cursor ? UI_CURSOR_HAND : UI_CURSOR_DEFAULT));
    backend_set_cursor(cur);
    render_crash_overlay(win_w, win_h);
#else
    i32 cur = out->cursor_kind != UI_CURSOR_DEFAULT ? out->cursor_kind
            : (out->want_hand_cursor ? UI_CURSOR_HAND : UI_CURSOR_DEFAULT);
    backend_set_cursor(cur);
#endif
    render_flush_all();
#ifndef FASTC_STANDALONE
    {
        int rec_w = 0, rec_h = 0;
        int cap_w = g_phys_w > 0 ? g_phys_w : win_w;
        int cap_h = g_phys_h > 0 ? g_phys_h : win_h;
        if (recorder_want_frame(cap_w, cap_h, platform_now_sec(), &rec_w, &rec_h)) {
            unsigned char *rec_buf = recorder_begin_capture(rec_w, rec_h);
            if (rec_buf) {
                fastc_prof_begin("recorder_read_pixels");
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, cap_h - rec_h, rec_w, rec_h, GL_RGBA, GL_UNSIGNED_BYTE, rec_buf);
                fastc_prof_end();
                recorder_submit_capture(rec_buf, rec_w, rec_h,
                                        (int)(mp.x * g_dpi_scale + 0.5f),
                                        (int)(mp.y * g_dpi_scale + 0.5f));
            }
        }
    }
    fastc_prof_begin("glXSwapBuffers");
    glXSwapBuffers(g_dpy, g_win);
    fastc_prof_end();
#else
    glXSwapBuffers(g_dpy, g_win);
#endif
}

#ifndef FASTC_STANDALONE
int backend_save_screenshot(const char *path, int w, int h) {
    if (g_headless || !path || !path[0]) return 0;
    if (g_phys_w > 0 && g_phys_h > 0) {
        w = g_phys_w;
        h = g_phys_h;
    }
    if (w <= 0 || h <= 0) return 0;
    usize row_bytes = (usize)w * 3;
    unsigned char *pix = (unsigned char *)malloc(row_bytes * (usize)h);
    if (!pix) return 0;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, pix);

    usize plen = strlen(path);
    int is_ppm = (plen >= 4 && strcmp(path + plen - 4, ".ppm") == 0);
    int ok = 0;
    if (is_ppm) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; y--) fwrite(pix + (usize)y * row_bytes, 1, row_bytes, f);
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
#endif

/* ---- X11 Input Mapping ---- */
static int keysym_to_keycode(KeySym ks) {
    if (ks >= XK_a && ks <= XK_z) return (int)('a' + (ks - XK_a));
    if (ks >= XK_A && ks <= XK_Z) return (int)('a' + (ks - XK_A));
    if (ks >= XK_0 && ks <= XK_9) return (int)('0' + (ks - XK_0));
    switch (ks) {
        case XK_Left:      return KEY_LEFT;
        case XK_Right:     return KEY_RIGHT;
        case XK_Up:        return KEY_UP;
        case XK_Down:      return KEY_DOWN;
        case XK_Page_Up:   return KEY_PAGEUP;
        case XK_Page_Down: return KEY_PAGEDOWN;
        case XK_Home:      return KEY_HOME;
        case XK_End:       return KEY_END;
        case XK_Delete:    return KEY_DELETE;
        case 0x1008FF16:   return KEY_MEDIA_PREV;       /* XF86AudioPrev */
        case 0x1008FF14:                                /* XF86AudioPlay */
        case 0x1008FF31:   return KEY_MEDIA_PLAY_PAUSE; /* XF86AudioPause */
        case 0x1008FF17:   return KEY_MEDIA_NEXT;       /* XF86AudioNext */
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
        case XK_comma:     return ',';
        case XK_period:    return '.';
        case XK_slash:     return '/';
        default:           return KEY_NONE;
    }
}

static void query_desktop_workarea(int screen, int *out_x, int *out_y, int *out_w, int *out_h) {
    int dw = DisplayWidth(g_dpy, screen);
    int dh = DisplayHeight(g_dpy, screen);
    int wx = 0, wy = 0, ww = dw, wh = dh;
    if (g_atom_workarea != None) {
        Atom actual_type = None;
        int actual_format = 0;
        usize count = 0, remaining = 0;
        unsigned char *data = NULL;
        if (XGetWindowProperty(g_dpy, RootWindow(g_dpy, screen), g_atom_workarea,
                               0, 4, False, XA_CARDINAL,
                               &actual_type, &actual_format, &count, &remaining, &data) == Success &&
            data && actual_type == XA_CARDINAL && actual_format == 32 && count >= 4) {
            const isize *vals = (const isize *)data;
            if (vals[2] >= HOST_WIN_MIN_W && vals[3] >= HOST_WIN_MIN_H &&
                vals[2] <= dw && vals[3] <= dh) {
                wx = (int)vals[0];
                wy = (int)vals[1];
                ww = (int)vals[2];
                wh = (int)vals[3];
            }
        }
        if (data) XFree(data);
    }
    if (ww < HOST_WIN_MIN_W) ww = HOST_WIN_MIN_W;
    if (wh < HOST_WIN_MIN_H) wh = HOST_WIN_MIN_H;
    *out_x = wx;
    *out_y = wy;
    *out_w = ww;
    *out_h = wh;
}

static int query_window_maximized(void) {
    if (g_headless || !g_dpy || !g_win || g_atom_wm_state == None) return 0;
    Atom actual_type = None;
    int actual_format = 0;
    usize count = 0, remaining = 0;
    unsigned char *data = NULL;
    int mask = 0;
    if (XGetWindowProperty(g_dpy, g_win, g_atom_wm_state, 0, 32, False, XA_ATOM,
                           &actual_type, &actual_format, &count, &remaining, &data) == Success &&
        data && actual_type == XA_ATOM && actual_format == 32) {
        const Atom *atoms = (const Atom *)data;
        for (usize i = 0; i < count; ++i) {
            if (atoms[i] == g_atom_max_horz) mask |= 1;
            if (atoms[i] == g_atom_max_vert) mask |= 2;
        }
    }
    if (data) XFree(data);
    return mask;
}

static void query_frame_extents(int *out_left, int *out_top) {
    *out_left = 0;
    *out_top = 0;
    if (g_headless || !g_dpy || !g_win || g_atom_frame_extents == None) return;
    Atom actual_type = None;
    int actual_format = 0;
    usize count = 0, remaining = 0;
    unsigned char *data = NULL;
    if (XGetWindowProperty(g_dpy, g_win, g_atom_frame_extents, 0, 4, False, XA_CARDINAL,
                           &actual_type, &actual_format, &count, &remaining, &data) == Success &&
        data && actual_type == XA_CARDINAL && actual_format == 32 && count >= 4) {
        const isize *ext = (const isize *)data;
        if (ext[0] >= 0 && ext[0] <= 200) *out_left = (int)ext[0];
        if (ext[2] >= 0 && ext[2] <= 200) *out_top  = (int)ext[2];
    }
    if (data) XFree(data);
}

static float x11_detect_dpi_scale(Display *dpy) {
    char buf[64];
    if (os_env_get("FASTC_DPI_SCALE", buf, sizeof(buf)) && buf[0]) {
        f64 ev = 0.0;
        if (s8_parse_f64(s8_from_cstr(buf), &ev) && ev >= 1.0 && ev <= 4.0) return (float)ev;
    }
    if (os_env_get("GDK_SCALE", buf, sizeof(buf)) && buf[0]) {
        f64 ev = 0.0;
        if (s8_parse_f64(s8_from_cstr(buf), &ev) && ev > 1.03 && ev <= 4.0) return (float)ev;
    }
    if (os_env_get("QT_SCALE_FACTOR", buf, sizeof(buf)) && buf[0]) {
        f64 ev = 0.0;
        if (s8_parse_f64(s8_from_cstr(buf), &ev) && ev > 1.03 && ev <= 4.0) return (float)ev;
    }
    if (dpy) {
        char *rm = XResourceManagerString(dpy);
        if (rm) {
            const char *p = strstr(rm, "Xft.dpi:");
            if (p) {
                p += 8;
                while (*p == ' ' || *p == '\t') p++;
                f64 dpi = 0.0;
                const char *q = p;
                while ((*q >= '0' && *q <= '9') || *q == '.') q++;
                if (q > p && s8_parse_f64(s8_from_parts((const u8 *)p, (isize)(q - p)), &dpi) &&
                    dpi >= 72.0 && dpi <= 480.0) {
                    float s = (float)(dpi / 96.0);
                    if (fabsf(s - 1.0f) < 0.03f) s = 1.0f;
                    return Clamp(1.0f, s, 4.0f);
                }
            }
        }
    }
    return 1.0f;
}

static void sync_window_geometry(void) {
    if (g_headless || !g_dpy || !g_win) return;
    XWindowAttributes xa;
    if (!XGetWindowAttributes(g_dpy, g_win, &xa)) return;
    int lw = Max(1, (int)floorf((float)xa.width / g_dpi_scale + 0.5f));
    int lh = Max(1, (int)floorf((float)xa.height / g_dpi_scale + 0.5f));
    g_phys_w = xa.width;
    g_phys_h = xa.height;
    if (lw != g_rt.win_w || lh != g_rt.win_h) {
        g_rt.win_w = lw;
        g_rt.win_h = lh;
        g_rt.in.pending_resized = 1;
    }
    if (xa.map_state != IsViewable) return;

    WindowGeometry next = g_win_geom;
    next.maximized = query_window_maximized();
    if (next.maximized == 0) {
        int rx = 0, ry = 0;
        Window child = None;
        if (XTranslateCoordinates(g_dpy, g_win, RootWindow(g_dpy, DefaultScreen(g_dpy)),
                                  0, 0, &rx, &ry, &child)) {
            int frame_left = 0, frame_top = 0;
            query_frame_extents(&frame_left, &frame_top);
            next.x = rx - frame_left;
            next.y = ry - frame_top;
            next.has_pos = 1;
        }
        if (xa.width >= HOST_WIN_MIN_W && xa.height >= HOST_WIN_MIN_H) {
            next.w = xa.width;
            next.h = xa.height;
        }
    }
    if (memcmp(&next, &g_win_geom, sizeof(next)) != 0) {
        g_win_geom = next;
        g_rt.sup.win_geom = next;
        g_rt.sup.win_geom_dirty = 1;
        g_rt.sup.win_geom_dirty_sec = platform_now_sec();
    }
}

int backend_get_window_geometry(WindowGeometry *out) {
    if (!out) return 0;
    if (!g_headless && g_dpy && g_win) {
        sync_window_geometry();
        *out = g_win_geom;
        return 1;
    }
    out->x = g_rt.sup.win_geom.x;
    out->y = g_rt.sup.win_geom.y;
    out->w = g_rt.win_w >= HOST_WIN_MIN_W ? g_rt.win_w : 1280;
    out->h = g_rt.win_h >= HOST_WIN_MIN_H ? g_rt.win_h : 800;
    out->has_pos = g_rt.sup.win_geom.has_pos;
    out->maximized = g_rt.sup.win_geom.maximized & 3;
    return 1;
}

/* ---- Backend Lifecycle & Event Pump ---- */
int backend_init(int headless, int win_w, int win_h) {
    g_headless = headless;
    g_dpi_scale = 1.0f;
    g_phys_w = win_w;
    g_phys_h = win_h;
    g_desired_w = g_desired_h = 0;
    g_suppress_initial_app_resize = g_rt.sup.win_geometry_restored ? 1 : 0;
    memset(&g_win_geom, 0, sizeof(g_win_geom));
    g_win_geom = g_rt.sup.win_geom;
    if (g_win_geom.w < HOST_WIN_MIN_W) g_win_geom.w = win_w >= HOST_WIN_MIN_W ? win_w : 1280;
    if (g_win_geom.h < HOST_WIN_MIN_H) g_win_geom.h = win_h >= HOST_WIN_MIN_H ? win_h : 800;
    if (headless) {
        init_fonts();
        return 1;
    }

    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) {
        fprintf(stderr, "host: XOpenDisplay failed (use --headless if no display)\n");
        return 0;
    }

    int screen = DefaultScreen(g_dpy);
    g_dpi_scale = x11_detect_dpi_scale(g_dpy);
    g_atom_wm_state      = XInternAtom(g_dpy, "_NET_WM_STATE", False);
    g_atom_max_horz      = XInternAtom(g_dpy, "_NET_WM_STATE_MAXIMIZED_HORZ", False);
    g_atom_max_vert      = XInternAtom(g_dpy, "_NET_WM_STATE_MAXIMIZED_VERT", False);
    g_atom_frame_extents = XInternAtom(g_dpy, "_NET_FRAME_EXTENTS", False);
    g_atom_workarea      = XInternAtom(g_dpy, "_NET_WORKAREA", False);

    query_desktop_workarea(screen, &g_work_x, &g_work_y, &g_work_w, &g_work_h);
    if (!g_suppress_initial_app_resize && g_dpi_scale > 1.01f) {
        g_win_geom.w = (int)floorf((float)g_win_geom.w * g_dpi_scale + 0.5f);
        g_win_geom.h = (int)floorf((float)g_win_geom.h * g_dpi_scale + 0.5f);
    }
#ifndef FASTC_STANDALONE
    host_window_clamp(&g_win_geom, g_work_x, g_work_y, g_work_w, g_work_h);
#endif
    g_rt.sup.win_geom = g_win_geom;
    g_phys_w = g_win_geom.w;
    g_phys_h = g_win_geom.h;
    g_rt.win_w = Max(1, (int)floorf((float)g_phys_w / g_dpi_scale + 0.5f));
    g_rt.win_h = Max(1, (int)floorf((float)g_phys_h / g_dpi_scale + 0.5f));

    int att[] = { GLX_RGBA, GLX_DEPTH_SIZE, 24, GLX_DOUBLEBUFFER, None };
    XVisualInfo *vi = glXChooseVisual(g_dpy, screen, att);
    if (!vi) {
        fprintf(stderr, "host: glXChooseVisual failed\n");
        goto fail;
    }

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.colormap = XCreateColormap(g_dpy, RootWindow(g_dpy, vi->screen), vi->visual, AllocNone);
    swa.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask | FocusChangeMask |
                     ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                     StructureNotifyMask | PropertyChangeMask;

    int create_x = g_win_geom.has_pos ? g_win_geom.x : g_work_x;
    int create_y = g_win_geom.has_pos ? g_win_geom.y : g_work_y;
    g_win = XCreateWindow(g_dpy, RootWindow(g_dpy, vi->screen),
                          create_x, create_y, (unsigned)g_win_geom.w, (unsigned)g_win_geom.h,
                          0, vi->depth, InputOutput, vi->visual, CWColormap | CWEventMask, &swa);
    XFreeColormap(g_dpy, swa.colormap);
    /* Legacy GLX requests a backwards-compatible context; validate the
       actual version and profile before using any modern entry points. */
    g_glc = glXCreateContext(g_dpy, vi, NULL, GL_TRUE);
    XFree(vi);
    if (!g_win || !g_glc || !glXMakeCurrent(g_dpy, g_win, g_glc)) {
        fprintf(stderr, "host: GLX context setup failed\n");
        goto fail;
    }
    if (!sdf_init()) {
        fprintf(stderr, "host: SDF renderer setup failed\n");
        goto fail;
    }
    icon_atlas_rebuild(g_dpi_scale);
    /* Enable VSync (swap interval = 1) when GLX swap control is available. */
    g_vsync_active = 0;
    {
        typedef void (*SwapExtFn)(Display *, GLXDrawable, int);
        typedef int  (*SwapMesaFn)(unsigned int);
        typedef int  (*SwapSgiFn)(int);
        SwapExtFn  fn_ext  = (SwapExtFn)glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalEXT");
        SwapMesaFn fn_mesa = (SwapMesaFn)glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalMESA");
        SwapSgiFn  fn_sgi  = (SwapSgiFn)glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalSGI");
        if (fn_ext) {
            fn_ext(g_dpy, g_win, 1);
            g_vsync_active = 1;
        } else if (fn_mesa && fn_mesa(1) == 0) {
            g_vsync_active = 1;
        } else if (fn_sgi && fn_sgi(1) == 0) {
            g_vsync_active = 1;
        }
    }
    snprintf(g_last_title, sizeof(g_last_title), "Live-C Platform (%.200s)", g_rt.app_dir);
    XStoreName(g_dpy, g_win, g_last_title);

    /* Explicit resizable hints: enforce sane minimum size, never lock max size. */
    {
        XSizeHints hints;
        memset(&hints, 0, sizeof(hints));
        hints.flags = PMinSize | PWinGravity | USSize;
        hints.min_width = HOST_WIN_MIN_W;
        hints.min_height = HOST_WIN_MIN_H;
        hints.width = g_win_geom.w;
        hints.height = g_win_geom.h;
        hints.win_gravity = NorthWestGravity;
        if (g_win_geom.has_pos) {
            hints.flags |= USPosition;
            hints.x = g_win_geom.x;
            hints.y = g_win_geom.y;
        }
        XSetWMNormalHints(g_dpy, g_win, &hints);
    }

    g_wm_delete = XInternAtom(g_dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(g_dpy, g_win, &g_wm_delete, 1);
    g_atom_clip    = XInternAtom(g_dpy, "CLIPBOARD", False);
    g_atom_utf8    = XInternAtom(g_dpy, "UTF8_STRING", False);
    g_atom_targets = XInternAtom(g_dpy, "TARGETS", False);
    g_atom_string  = XA_STRING;
    g_atom_paste   = XInternAtom(g_dpy, "FASTC_PASTE", False);
    g_atom_xdnd_aware  = XInternAtom(g_dpy, "XdndAware", False);
    g_atom_xdnd_enter  = XInternAtom(g_dpy, "XdndEnter", False);
    g_atom_xdnd_pos    = XInternAtom(g_dpy, "XdndPosition", False);
    g_atom_xdnd_status = XInternAtom(g_dpy, "XdndStatus", False);
    g_atom_xdnd_leave  = XInternAtom(g_dpy, "XdndLeave", False);
    g_atom_xdnd_drop   = XInternAtom(g_dpy, "XdndDrop", False);
    g_atom_xdnd_fin    = XInternAtom(g_dpy, "XdndFinished", False);
    g_atom_xdnd_sel    = XInternAtom(g_dpy, "XdndSelection", False);
    g_atom_xdnd_copy   = XInternAtom(g_dpy, "XdndActionCopy", False);
    g_atom_uri_list    = XInternAtom(g_dpy, "text/uri-list", False);
    g_atom_xdnd_prop   = XInternAtom(g_dpy, "FASTC_XDND", False);
    {
        Atom xdnd_ver = 5;
        XChangeProperty(g_dpy, g_win, g_atom_xdnd_aware, XA_ATOM, 32,
                        PropModeReplace, (unsigned char *)&xdnd_ver, 1);
    }

    if (g_win_geom.maximized && g_atom_wm_state != None) {
        Atom states[2];
        int count = 0;
        if ((g_win_geom.maximized & 1) && g_atom_max_horz != None) states[count++] = g_atom_max_horz;
        if ((g_win_geom.maximized & 2) && g_atom_max_vert != None) states[count++] = g_atom_max_vert;
        if (count > 0) {
            XChangeProperty(g_dpy, g_win, g_atom_wm_state, XA_ATOM, 32,
                            PropModeReplace, (unsigned char *)states, count);
        }
    }

    XMapWindow(g_dpy, g_win);
    if (g_win_geom.has_pos && !g_win_geom.maximized) {
        XMoveWindow(g_dpy, g_win, g_win_geom.x, g_win_geom.y);
    }
    if (g_win_geom.maximized && g_atom_wm_state != None) {
        XEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.xclient.type = ClientMessage;
        ev.xclient.window = g_win;
        ev.xclient.message_type = g_atom_wm_state;
        ev.xclient.format = 32;
        ev.xclient.data.l[0] = 1; /* _NET_WM_STATE_ADD */
        ev.xclient.data.l[1] = (g_win_geom.maximized & 1) ? (i64)g_atom_max_horz : 0;
        ev.xclient.data.l[2] = (g_win_geom.maximized & 2) ? (i64)g_atom_max_vert : 0;
        ev.xclient.data.l[3] = 1; /* normal application source */
        XSendEvent(g_dpy, RootWindow(g_dpy, screen), False,
                   SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    }
    XFlush(g_dpy);

    static const unsigned int cursor_shapes[UI_CURSOR_COUNT] = {
        [UI_CURSOR_DEFAULT]     = XC_left_ptr,
        [UI_CURSOR_HAND]        = XC_hand2,
        [UI_CURSOR_TEXT]        = XC_xterm,
        [UI_CURSOR_RESIZE_EW]   = XC_sb_h_double_arrow,
        [UI_CURSOR_RESIZE_NS]   = XC_sb_v_double_arrow,
        [UI_CURSOR_RESIZE_NWSE] = XC_bottom_right_corner,
        [UI_CURSOR_RESIZE_NESW] = XC_bottom_left_corner,
        [UI_CURSOR_MOVE]        = XC_fleur,
        [UI_CURSOR_GRAB]        = XC_hand1,
        [UI_CURSOR_GRABBING]    = XC_fleur,
        [UI_CURSOR_NOT_ALLOWED] = XC_X_cursor,
    };
    for (int ci = 0; ci < UI_CURSOR_COUNT; ++ci) {
        g_cursors[ci] = XCreateFontCursor(g_dpy, cursor_shapes[ci]);
    }
    g_last_cursor = -1;

    init_fonts();
    return 1;

fail:
    backend_shutdown();
    return 0;
}

void backend_shutdown(void) {
    g_paste_target = None;
    free(g_clip_text);
    g_clip_text = NULL;
    g_clip_len = g_clip_cap = 0;
    g_desired_w = g_desired_h = 0;
#ifdef USE_FREETYPE
    for (int i = 0; i < FONT_SLOTS; ++i) {
        if (g_fonts[i].face) {
            FT_Done_Face(g_fonts[i].face);
            g_fonts[i].face = NULL;
        }
        free(g_fonts[i].atlas_rgba);
        g_fonts[i].atlas_rgba = NULL;
    }
    for (int fi = 0; fi < g_ft_fallback_count; ++fi) {
        if (g_ft_fallbacks[fi]) {
            FT_Done_Face(g_ft_fallbacks[fi]);
            g_ft_fallbacks[fi] = NULL;
            g_ft_fallback_px[fi] = 0.0f;
        }
    }
    g_ft_fallback_count = 0;
    if (g_ft_lib) {
        FT_Done_FreeType(g_ft_lib);
        g_ft_lib = NULL;
    }
#endif
    if (!g_headless && g_dpy) {
        if (g_glc && glXGetCurrentContext() == g_glc) {
            icon_atlas_shutdown();
            sdf_shutdown();
            glXMakeCurrent(g_dpy, None, NULL);
        }
        for (int ci = 0; ci < UI_CURSOR_COUNT; ++ci) {
            if (g_cursors[ci]) {
                XFreeCursor(g_dpy, g_cursors[ci]);
                g_cursors[ci] = 0;
            }
        }
        g_last_cursor = -1;
        if (g_glc) glXDestroyContext(g_dpy, g_glc);
        if (g_win) XDestroyWindow(g_dpy, g_win);
        XCloseDisplay(g_dpy);
        g_dpy = NULL;
        g_win = 0;
        g_glc = NULL;
    }
    if (g_ttf_bold_buf && g_ttf_bold_buf != g_ttf_reg_buf) free(g_ttf_bold_buf);
    free(g_ttf_mono_buf);
    g_ttf_mono_buf = NULL;
    free(g_ttf_reg_buf);
    memset(g_fonts, 0, sizeof(g_fonts));
    g_ttf_reg_buf = g_ttf_bold_buf = NULL;
}

int backend_event_fd(void) {
    return (!g_headless && g_dpy) ? ConnectionNumber(g_dpy) : -1;
}

void backend_wait_events(int timeout_ms) {
    if (timeout_ms <= 0) return;
    if (g_headless || !g_dpy) {
        os_sleep_ms((u32)timeout_ms);
        return;
    }
    if (XPending(g_dpy)) return;
    i32 fd = ConnectionNumber(g_dpy);
    os_poll_fds(&fd, 1, timeout_ms);
}

static int backend_mouse_button_index(unsigned int button) {
    if (button == 1) return MOUSE_BUTTON_LEFT;
    if (button == 2) return MOUSE_BUTTON_MIDDLE;
    if (button == 3) return MOUSE_BUTTON_RIGHT;
    return MOUSE_BUTTON_NONE;
}

#ifdef USE_LIBTCC_JIT
/* The Ctrl press and other pending edges can precede P in this same pump.
   Discard both input channels, retaining window events such as resize. */
static void launch_clear_input(void) {
    g_paste_target = None;
    memset(g_rt.in.held_keys, 0, sizeof(g_rt.in.held_keys));
    memset(g_rt.in.pending_keys_down, 0, sizeof(g_rt.in.pending_keys_down));
    memset(g_rt.in.pending_keys_up, 0, sizeof(g_rt.in.pending_keys_up));
    memset(g_rt.in.pending_keys_repeat, 0, sizeof(g_rt.in.pending_keys_repeat));
    g_rt.in.held_mouse = g_rt.in.pending_mouse_down = g_rt.in.pending_mouse_up = 0;
    g_rt.in.pending_nav_back = g_rt.in.pending_nav_forward = 0;
    g_rt.in.pending_font_inc = g_rt.in.pending_font_dec = g_rt.in.pending_font_reset = 0;
    g_rt.in.pending_wheel_x = g_rt.in.pending_wheel_y = 0;
    g_rt.in.pending_text_len = 0;
}

static int launch_key_down(XKeyEvent *key, KeySym ks) {
    int toggle = (key->state & ControlMask) && (key->state & Mod1Mask) && (ks == XK_p || ks == XK_P);
    int repeat = launch_keys[key->keycode];
    if (!toggle && !launcher_visible()) return repeat;
    launch_keys[key->keycode] = 1;
    g_rt.force_redraw = 1;
    if (toggle || ks == XK_Escape) {
        if (!repeat) {
            launch_clear_input();
            launcher_toggle();
            launch_index = launch_first = 0;
        }
    } else if (ks == XK_Up || ks == XK_Left) {
        launch_index = Max(0, launch_index - 1);
    } else if (ks == XK_Down || ks == XK_Right) {
        launch_index = Min(launch_index + 1, Max(0, launcher_count() - 1));
    } else if (!repeat && (ks == XK_r || ks == XK_R)) {
        if (key->state & ShiftMask) {
            launcher_queue_restart();
        } else {
            launcher_refresh();
        }
    } else if (!repeat && (ks == XK_Return || ks == XK_KP_Enter) && launch_index < launcher_count()) {
        if (key->state & ShiftMask) {
            launcher_launch_window_idx(launch_index);
        } else {
            launcher_select(launch_index);
        }
    }
    return 1;
}

static void launch_button(XButtonEvent *button) {
    LaunchLayout L = launch_layout(g_rt.win_w, g_rt.win_h);
    DrawRect list = L.list;
    int bx = (int)floorf((float)button->x / g_dpi_scale + 0.5f);
    int by = (int)floorf((float)button->y / g_dpi_scale + 0.5f);
    int n = launcher_count();
    g_rt.force_redraw = 1;
    if (button->button == Button4 || button->button == Button5) {
        int rows = list.h / LAUNCH_ROW;
        int delta = button->button == Button4 ? -3 : 3;
        launch_first = Max(0, Min(launch_first + delta, n - rows));
        launch_index = Max(launch_first, Min(launch_index, launch_first + rows - 1));
    } else if (button->button == Button1 && bx >= list.x && bx < list.x + list.w &&
               by >= list.y && by < list.y + list.h) {
        int row = (by - list.y) / LAUNCH_ROW;
        int i = launch_first + row;
        if (i < n) {
            launch_index = i;
            DrawRect nb = launch_new_win_btn_rect(list, list.y + row * LAUNCH_ROW);
            int in_new_win = bx >= nb.x && bx < nb.x + nb.w &&
                             by >= nb.y && by < nb.y + nb.h;
            if (in_new_win || (button->state & ShiftMask)) {
                launcher_launch_window_idx(i);
            } else {
                launcher_select(i);
            }
        }
    }
}
#endif

static void queue_text(const unsigned char *text, usize len) {
    usize n = text_prefix(text, len, HOST_TEXT_INPUT_MAX - g_rt.in.pending_text_len);
    memcpy(g_rt.in.pending_text + g_rt.in.pending_text_len, text, n);
    g_rt.in.pending_text_len += (u32)n;
}

static void request_paste(Atom target, Time time) {
    g_paste_target = target;
    g_paste_time = time;
    XDeleteProperty(g_dpy, g_win, g_atom_paste);
    XConvertSelection(g_dpy, g_atom_clip, target, g_atom_paste, g_win, time);
    XFlush(g_dpy);
}

static void receive_paste(const XSelectionEvent *ev) {
    if (ev->requestor != g_win || ev->selection != g_atom_clip) return;
    if (!g_paste_target || ev->target != g_paste_target || ev->time != g_paste_time) {
        if (!g_paste_target && ev->property == g_atom_paste)
            XDeleteProperty(g_dpy, g_win, g_atom_paste);
        return;
    }
    g_paste_target = None;
    if (ev->property == None && ev->target == g_atom_utf8) {
        request_paste(g_atom_string, ev->time);
        return;
    }
    if (ev->property != g_atom_paste) return;

    Atom type;
    int format;
    usize count, remaining;
    unsigned char *data = NULL;
    /* One extra word for UTF-8 lookahead; no incremental transfers. */
    if (XGetWindowProperty(g_dpy, g_win, g_atom_paste, 0, HOST_TEXT_INPUT_MAX / 4 + 1,
                           False, ev->target, &type, &format, &count, &remaining, &data) == Success &&
        type == ev->target && format == 8 && data && count) {
        usize len = 0;
        while (len < count && data[len]) ++len;
        if (type == XA_STRING) {
            unsigned char utf8[2 * (HOST_TEXT_INPUT_MAX + 4)];
            usize n = 0;
            for (usize i = 0; i < len; ++i) {
                unsigned char c = data[i];
                if (c < 128) utf8[n++] = c;
                else {
                    utf8[n++] = 0xc0 | (c >> 6);
                    utf8[n++] = 0x80 | (c & 63);
                }
            }
            queue_text(utf8, n);
        } else queue_text(data, len);
        g_rt.force_redraw = 1;
    }
    if (data) XFree(data);
    XDeleteProperty(g_dpy, g_win, g_atom_paste);
}

static int hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void xdnd_send_status(Window src, int accept) {
    if (!g_dpy || !g_win || src == None) return;
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type = ClientMessage;
    ev.xclient.window = src;
    ev.xclient.message_type = g_atom_xdnd_status;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (isize)g_win;
    ev.xclient.data.l[1] = accept ? 1 : 0;
    ev.xclient.data.l[4] = accept ? (isize)g_atom_xdnd_copy : (isize)None;
    XSendEvent(g_dpy, src, False, NoEventMask, &ev);
    XFlush(g_dpy);
}

static void xdnd_send_finished(Window src, int accepted) {
    if (!g_dpy || !g_win || src == None) return;
    XEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.xclient.type = ClientMessage;
    ev.xclient.window = src;
    ev.xclient.message_type = g_atom_xdnd_fin;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (isize)g_win;
    ev.xclient.data.l[1] = accepted ? 1 : 0;
    ev.xclient.data.l[2] = accepted ? (isize)g_atom_xdnd_copy : (isize)None;
    XSendEvent(g_dpy, src, False, NoEventMask, &ev);
    XFlush(g_dpy);
}

static void xdnd_receive_drop(const XSelectionEvent *ev) {
    int accepted = 0;
    if (ev->property == g_atom_xdnd_prop) {
        Atom type;
        int format;
        usize count, remaining;
        unsigned char *data = NULL;
        if (XGetWindowProperty(g_dpy, g_win, g_atom_xdnd_prop, 0, 16384,
                               False, AnyPropertyType, &type, &format, &count, &remaining, &data) == Success &&
            format == 8 && data && count > 0) {
            if (g_xdnd_has_pos) host_set_drop_pos(g_xdnd_x, g_xdnd_y);
            const char *p = (const char *)data;
            const char *end = p + count;
            while (p < end) {
                while (p < end && (*p == '\r' || *p == '\n')) p++;
                const char *ls = p;
                while (p < end && *p != '\r' && *p != '\n') p++;
                usize llen = (usize)(p - ls);
                if (llen == 0 || ls[0] == '#') continue;
                const char *body = NULL;
                if (llen >= 7 && memcmp(ls, "file://", 7) == 0) {
                    body = ls + 7;
                    if ((usize)(p - body) >= 9 && memcmp(body, "localhost", 9) == 0 && body[9] == '/') {
                        body += 9;
                    }
                    if (body >= p || *body != '/') continue;
                } else {
                    continue;
                }
                char path[OS_PATH_MAX];
                usize out = 0;
                for (const char *q = body; q < p && out + 1 < sizeof(path); ++q) {
                    if (*q == '%' && q + 2 < p) {
                        int hi = hex_val((unsigned char)q[1]);
                        int lo = hex_val((unsigned char)q[2]);
                        if (hi >= 0 && lo >= 0) {
                            path[out++] = (char)((hi << 4) | lo);
                            q += 2;
                            continue;
                        }
                    }
                    path[out++] = *q;
                }
                path[out] = '\0';
                if (out > 0) {
                    host_push_dropped_path(path);
                    accepted = 1;
                }
            }
        }
        if (data) XFree(data);
        XDeleteProperty(g_dpy, g_win, g_atom_xdnd_prop);
    }
    xdnd_send_finished(g_xdnd_src, accepted);
    g_xdnd_src = None;
    g_xdnd_accept = 0;
    g_xdnd_has_pos = 0;
}

void backend_pump_events(void) {
    if (g_headless || !g_dpy) return;
    if (!XPending(g_dpy)) return;
    /* Authoritative geometry sync: ConfigureNotify can be missed/coalesced
       (and split-mode Guests never see X11 at all), so re-read when events arrive. */
    sync_window_geometry();
#ifdef USE_LIBTCC_JIT
    if (launcher_visible()) launch_clear_input();
#endif
    while (XPending(g_dpy)) {
        XEvent ev;
        XNextEvent(g_dpy, &ev);
        /* FrameInput is constructed by input_prefill_frame() after this pump:
           backend only updates persistent state + pending edge queues. */
        switch (ev.type) {
            case Expose:
                /* Event-driven apps may have stopped drawing before the WM
                   maps/unobscures the window. Its framebuffer must be repainted
                   even when no input or size change accompanies exposure. */
                g_rt.force_redraw = 1;
                break;
            case ClientMessage:
                if ((Atom)ev.xclient.data.l[0] == g_wm_delete) {
                    g_rt.running = 0;
                } else if (ev.xclient.message_type == g_atom_xdnd_enter) {
                    g_xdnd_src = (Window)ev.xclient.data.l[0];
                    g_xdnd_accept = 0;
                    if (ev.xclient.data.l[1] & 1L) {
                        /* More than 3 types: query XdndTypeList on source window. */
                        Atom type;
                        int format;
                        usize count = 0, rem = 0;
                        unsigned char *data = NULL;
                        Atom type_list = XInternAtom(g_dpy, "XdndTypeList", False);
                        if (XGetWindowProperty(g_dpy, g_xdnd_src, type_list, 0, 64, False, XA_ATOM,
                                               &type, &format, &count, &rem, &data) == Success && data) {
                            Atom *atoms = (Atom *)data;
                            for (usize i = 0; i < count; ++i) {
                                if (atoms[i] == g_atom_uri_list) {
                                    g_xdnd_accept = 1;
                                    break;
                                }
                            }
                            XFree(data);
                        }
                    } else {
                        for (int i = 2; i <= 4; ++i) {
                            if ((Atom)ev.xclient.data.l[i] == g_atom_uri_list) g_xdnd_accept = 1;
                        }
                    }
                } else if (ev.xclient.message_type == g_atom_xdnd_pos) {
                    Window src = (Window)ev.xclient.data.l[0];
                    if (src != None) g_xdnd_src = src;
                    int rx = (int)((ev.xclient.data.l[2] >> 16) & 0xFFFF);
                    int ry = (int)(ev.xclient.data.l[2] & 0xFFFF);
                    int lx = 0, ly = 0;
                    Window child = None;
                    if (XTranslateCoordinates(g_dpy, DefaultRootWindow(g_dpy), g_win, rx, ry, &lx, &ly, &child)) {
                        g_xdnd_x = (f32)lx / g_dpi_scale;
                        g_xdnd_y = (f32)ly / g_dpi_scale;
                        g_xdnd_has_pos = 1;
                    }
                    xdnd_send_status(g_xdnd_src, g_xdnd_accept);
                } else if (ev.xclient.message_type == g_atom_xdnd_leave) {
                    g_xdnd_src = None;
                    g_xdnd_accept = 0;
                    g_xdnd_has_pos = 0;
                } else if (ev.xclient.message_type == g_atom_xdnd_drop) {
                    Window src = (Window)ev.xclient.data.l[0];
                    if (src != None) g_xdnd_src = src;
                    if (g_xdnd_accept && g_xdnd_src != None) {
                        Time t = (Time)ev.xclient.data.l[2];
                        XDeleteProperty(g_dpy, g_win, g_atom_xdnd_prop);
                        XConvertSelection(g_dpy, g_atom_xdnd_sel, g_atom_uri_list,
                                          g_atom_xdnd_prop, g_win, t ? t : CurrentTime);
                        XFlush(g_dpy);
                    } else {
                        xdnd_send_finished(g_xdnd_src, 0);
                        g_xdnd_src = None;
                        g_xdnd_accept = 0;
                    }
                }
                break;
            case ConfigureNotify: {
                int lw = Max(1, (int)floorf((float)ev.xconfigure.width / g_dpi_scale + 0.5f));
                int lh = Max(1, (int)floorf((float)ev.xconfigure.height / g_dpi_scale + 0.5f));
                g_phys_w = ev.xconfigure.width;
                g_phys_h = ev.xconfigure.height;
                if (lw != g_rt.win_w || lh != g_rt.win_h) {
                    g_rt.win_w = lw;
                    g_rt.win_h = lh;
                    g_rt.in.pending_resized = 1;
                }
                sync_window_geometry();
                break;
            }
            case PropertyNotify:
                if (ev.xproperty.atom == g_atom_wm_state || ev.xproperty.atom == g_atom_frame_extents) {
                    sync_window_geometry();
                }
                break;
            case MotionNotify:
#ifdef USE_LIBTCC_JIT
                if (launcher_visible()) break;
#endif
                g_rt.in.mouse_pos.x = (float)ev.xmotion.x / g_dpi_scale;
                g_rt.in.mouse_pos.y = (float)ev.xmotion.y / g_dpi_scale;
                break;
            case ButtonPress: {
#ifdef USE_LIBTCC_JIT
                if (launcher_visible()) {
                    launch_button(&ev.xbutton);
                    break;
                }
#endif
                g_rt.in.mouse_pos.x = (float)ev.xbutton.x / g_dpi_scale;
                g_rt.in.mouse_pos.y = (float)ev.xbutton.y / g_dpi_scale;
                if (g_rt.sup.overlay.active && ev.xbutton.button == 1 &&
                    g_rt.in.mouse_pos.x >= g_rt.sup.overlay.close_btn_x &&
                    g_rt.in.mouse_pos.x <= g_rt.sup.overlay.close_btn_x + g_rt.sup.overlay.close_btn_w &&
                    g_rt.in.mouse_pos.y >= g_rt.sup.overlay.close_btn_y &&
                    g_rt.in.mouse_pos.y <= g_rt.sup.overlay.close_btn_y + g_rt.sup.overlay.close_btn_h) {
                    g_rt.sup.overlay.active = 0;
                    g_rt.force_redraw = 1;
                    break;
                }
                if (!g_rt.sup.overlay.active && g_rt.sup.host_outdated && ev.xbutton.button == 1 &&
                    g_rt.sup.host_pill_w > 0.0f &&
                    g_rt.in.mouse_pos.x >= g_rt.sup.host_pill_x &&
                    g_rt.in.mouse_pos.x <= g_rt.sup.host_pill_x + g_rt.sup.host_pill_w &&
                    g_rt.in.mouse_pos.y >= g_rt.sup.host_pill_y &&
                    g_rt.in.mouse_pos.y <= g_rt.sup.host_pill_y + g_rt.sup.host_pill_h) {
                    g_rt.sup.host_restart_requested = 1;
                    g_rt.running = 0;
                    g_rt.force_redraw = 1;
                    break;
                }
                int btn = backend_mouse_button_index(ev.xbutton.button);
                if (btn != MOUSE_BUTTON_NONE) {
                    u32 bit = 1u << btn;
                    if ((g_rt.in.held_mouse & bit) == 0) g_rt.in.pending_mouse_down |= bit;
                    g_rt.in.held_mouse |= bit;
                } else if (ev.xbutton.button == 4) {
                    g_rt.in.pending_wheel_y += 1.0f;
                } else if (ev.xbutton.button == 5) {
                    g_rt.in.pending_wheel_y -= 1.0f;
                } else if (ev.xbutton.button == 6) {
                    g_rt.in.pending_wheel_x -= 1.0f;
                } else if (ev.xbutton.button == 7) {
                    g_rt.in.pending_wheel_x += 1.0f;
                } else if (ev.xbutton.button == 8) g_rt.in.pending_nav_back = 1;
                else if (ev.xbutton.button == 9) g_rt.in.pending_nav_forward = 1;
                if (ev.xbutton.state & ControlMask) platform_key_mask_set(g_rt.in.held_keys, KEY_CTRL);
                if (ev.xbutton.state & Mod1Mask) platform_key_mask_set(g_rt.in.held_keys, KEY_ALT);
                if (ev.xbutton.state & ShiftMask) platform_key_mask_set(g_rt.in.held_keys, KEY_SHIFT);
                break;
            }
            case ButtonRelease: {
                int btn = backend_mouse_button_index(ev.xbutton.button);
                if (btn != MOUSE_BUTTON_NONE) {
                    u32 bit = 1u << btn;
#ifdef USE_LIBTCC_JIT
                    if (launcher_visible() || !(g_rt.in.held_mouse & bit)) break;
#endif
                    if ((g_rt.in.held_mouse & bit) != 0) g_rt.in.pending_mouse_up |= bit;
                    g_rt.in.held_mouse &= ~bit;
                }
                break;
            }
            case KeyPress: {
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
#ifdef USE_LIBTCC_JIT
                if (launch_key_down(&ev.xkey, ks)) break;
#endif
                if (ks == XK_Escape && g_rt.sup.overlay.active) {
                    g_rt.sup.overlay.active = 0;
                    g_rt.force_redraw = 1;
                    break;
                }
                int ctrl = (ev.xkey.state & ControlMask) != 0;
                int alt  = (ev.xkey.state & Mod1Mask) != 0;
                if (ctrl) {
                    platform_key_mask_set(g_rt.in.held_keys, KEY_CTRL);
                    if (ks == XK_equal || ks == XK_plus) g_rt.in.pending_font_inc = 1;
                    else if (ks == XK_minus)             g_rt.in.pending_font_dec = 1;
                    else if (ks == XK_0)                 g_rt.in.pending_font_reset = 1;
                }
                if (alt) {
                    if (ks == XK_Left)       g_rt.in.pending_nav_back = 1;
                    else if (ks == XK_Right) g_rt.in.pending_nav_forward = 1;
                }
                int kc = keysym_to_keycode(ks);
                int is_repeat = 0;
                if (kc != KEY_NONE) {
                    is_repeat = platform_key_mask_get(g_rt.in.held_keys, kc) != 0;
                    if (!is_repeat) platform_key_mask_set(g_rt.in.pending_keys_down, kc);
                    else platform_key_mask_set(g_rt.in.pending_keys_repeat, kc);
                    platform_key_mask_set(g_rt.in.held_keys, kc);
                }
                if (ctrl && !alt && !is_repeat && (ks == XK_v || ks == XK_V))
                    request_paste(g_atom_utf8, ev.xkey.time);
                if (!ctrl && !alt) {
                    char txt[16];
                    int tlen = XLookupString(&ev.xkey, txt, (int)sizeof(txt) - 1, NULL, NULL);
                    if (tlen > 0 && (unsigned char)txt[0] >= 32 && (unsigned char)txt[0] < 127) {
                        queue_text((const unsigned char *)txt, (usize)tlen);
                    }
                }
                break;
            }
            case KeyRelease: {
                if (XEventsQueued(g_dpy, QueuedAfterReading)) {
                    XEvent next_ev;
                    XPeekEvent(g_dpy, &next_ev);
                    if (next_ev.type == KeyPress && next_ev.xkey.time == ev.xkey.time &&
                        next_ev.xkey.keycode == ev.xkey.keycode) {
                        break;
                    }
                }
#ifdef USE_LIBTCC_JIT
                if (launcher_visible() || launch_keys[ev.xkey.keycode]) {
                    launch_keys[ev.xkey.keycode] = 0;
                    break;
                }
#endif
                KeySym ks = XLookupKeysym(&ev.xkey, 0);
                int kc = keysym_to_keycode(ks);
                if (kc != KEY_NONE) {
                    if (platform_key_mask_get(g_rt.in.held_keys, kc))
                        platform_key_mask_set(g_rt.in.pending_keys_up, kc);
                    platform_key_mask_clear(g_rt.in.held_keys, kc);
                }
                break;
            }
            case SelectionNotify:
                if (ev.xselection.selection == g_atom_xdnd_sel) {
                    xdnd_receive_drop(&ev.xselection);
                } else {
                    receive_paste(&ev.xselection);
                }
                break;
            case FocusIn:
                host_note_window_focus();
                break;
            case FocusOut:
                g_paste_target = None;
#ifdef USE_LIBTCC_JIT
                memset(launch_keys, 0, sizeof(launch_keys));
#endif
                memset(g_rt.in.held_keys, 0, sizeof(g_rt.in.held_keys));
                g_rt.in.held_mouse = 0;
                break;
            case SelectionRequest: {
                XSelectionRequestEvent *req = &ev.xselectionrequest;
                if (req->selection != g_atom_clip || req->owner != g_win) break;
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
                    i64 max_words = XExtendedMaxRequestSize(req->display);
                    if (max_words <= 0) max_words = XMaxRequestSize(req->display);
                    usize limit = max_words > 64 ? (usize)(max_words - 64) * 4 : 0;
                    const unsigned char *src = (const unsigned char *)(g_clip_text ? g_clip_text : "");
                    usize n = text_prefix(src, g_clip_len, limit);
                    XChangeProperty(req->display, req->requestor, prop, req->target, 8, PropModeReplace,
                                    src, (int)n);
                    resp.xselection.property = prop;
                }
                XSendEvent(req->display, req->requestor, False, 0, &resp);
                XFlush(req->display);
                break;
            }
        }
    }
}
