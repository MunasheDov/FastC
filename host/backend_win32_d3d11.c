/*
 * host/backend_win32_d3d11.c - Native Win32 + Direct3D 11 + stb_truetype backend.
 *
 * Implements the exact standalone backend seam used by export/main.c:
 *   backend_init, backend_shutdown, backend_pump_events, backend_event_fd,
 *   backend_wait_events, backend_has_vsync, backend_is_minimized,
 *   backend_present, backend_measure_text, backend_set_clipboard,
 *   backend_set_cursor, backend_set_window_title, backend_set_window_icon.
 *
 * Hardware-accelerated Direct3D 11 pipeline with:
 *   - Instanced SDF rounded-rect / gradient / border / drop-shadow shader (HLSL SM 4.0)
 *   - Unified instanced 2D quad shader for solid rects, gradients, glyphs, and vector icons
 *   - Memory-mapped Windows system fonts + lazy CJK/symbol fallback loading (minimal RAM)
 *   - Runtime d3dcompiler_47.dll load & immediate unload (zero extra DLLs, zero RAM bloat)
 */

#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_internal.h"
#include "sw_render.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

/* Pure-C vector icon SDF rasterizer shared with Linux backend. */
#define FASTC_ICONS_NO_GL 1
#include "backend_x11_icons.h"

/* ---- GUIDs (defined locally so zero extra dxguid/uuid link deps are needed) ---- */
static const GUID FASTC_IID_IDXGIFactory = {
    0x7b7166ecu, 0x21c7u, 0x44aeu, {0xb2u, 0x1au, 0xc9u, 0xaeu, 0x32u, 0x1au, 0xe3u, 0x69u}
};
static const GUID FASTC_IID_ID3D11Texture2D = {
    0x6f15aaf2u, 0xd208u, 0x4e89u, {0x9au, 0xb4u, 0x48u, 0x95u, 0x35u, 0xd3u, 0x4fu, 0x9cu}
};
static const GUID FASTC_CLSID_TaskbarList = {
    0x56fdf344u, 0xfd6du, 0x11d0u, {0x95u, 0x8au, 0x00u, 0x60u, 0x97u, 0xc9u, 0xa0u, 0x90u}
};
static const GUID FASTC_IID_ITaskbarList3 = {
    0xea1afb91u, 0x9e28u, 0x4b86u, {0x90u, 0xe9u, 0x9eu, 0x9fu, 0x8au, 0x5eu, 0xefu, 0xafu}
};

/* ---- HLSL Shaders (SM 4.0: works on every D3D10/11/12 GPU since 2007) ---- */
static const char D3D_SDF_HLSL[] =
    "cbuffer CB : register(b0) { float2 inv_screen; float2 _pad; };\n"
    "struct VSIn {\n"
    "    float4 box   : BOX;\n"
    "    float4 radii : RADII;\n"
    "    float2 style : STYLE;\n"
    "    float4 c0    : COLOR0;\n"
    "    float4 c1    : COLOR1;\n"
    "    float4 c2    : COLOR2;\n"
    "    float4 c3    : COLOR3;\n"
    "};\n"
    "struct PSIn {\n"
    "    float4 pos    : SV_Position;\n"
    "    float2 p      : TEXCOORD0;\n"
    "    nointerpolation float2 extent : TEXCOORD1;\n"
    "    nointerpolation float2 edge   : TEXCOORD2;\n"
    "    nointerpolation float4 radius : TEXCOORD3;\n"
    "    nointerpolation float4 tl     : COLOR0;\n"
    "    nointerpolation float4 tr     : COLOR1;\n"
    "    nointerpolation float4 br     : COLOR2;\n"
    "    nointerpolation float4 bl     : COLOR3;\n"
    "};\n"
    "PSIn vs_main(VSIn v, uint vid : SV_VertexID) {\n"
    "    PSIn o;\n"
    "    o.extent = v.box.zw * 0.5;\n"
    "    float min_e = min(o.extent.x, o.extent.y);\n"
    "    o.radius = clamp(v.radii, (float4)0.0, (float4)min_e);\n"
    "    o.edge = float2(v.style.x, max(0.5, v.style.y));\n"
    "    o.tl = v.c0; o.tr = v.c1; o.br = v.c2; o.bl = v.c3;\n"
    "    float2 corner = float2((float)(vid & 1u), (float)(vid >> 1u));\n"
    "    o.p = (corner * 2.0 - 1.0) * (o.extent + o.edge.y);\n"
    "    float2 px = v.box.xy + o.extent + o.p;\n"
    "    float2 ndc = float2(px.x * inv_screen.x * 2.0 - 1.0, 1.0 - px.y * inv_screen.y * 2.0);\n"
    "    o.pos = float4(ndc, 0.0, 1.0);\n"
    "    return o;\n"
    "}\n"
    "float4 ps_main(PSIn i) : SV_Target {\n"
    "    float r = (i.p.y < 0.0) ? ((i.p.x < 0.0) ? i.radius.x : i.radius.y)\n"
    "                            : ((i.p.x < 0.0) ? i.radius.w : i.radius.z);\n"
    "    float2 q = abs(i.p) - i.extent + r;\n"
    "    float d = length(max(q, float2(0.0, 0.0))) + min(max(q.x, q.y), 0.0) - r;\n"
    "    float cov = 1.0 - smoothstep(-i.edge.y, i.edge.y, d);\n"
    "    if (i.edge.x > 0.0 && i.edge.x < min(i.extent.x, i.extent.y)) {\n"
    "        cov *= smoothstep(-i.edge.y, i.edge.y, d + i.edge.x);\n"
    "    }\n"
    "    float2 uv = saturate(0.5 + 0.5 * i.p / max(i.extent, float2(1e-4, 1e-4)));\n"
    "    float4 col = lerp(lerp(i.tl, i.tr, uv.x), lerp(i.bl, i.br, uv.x), uv.y);\n"
    "    col.a *= cov;\n"
    "    return col;\n"
    "}\n";

static const char D3D_QUAD_HLSL[] =
    "cbuffer CB : register(b0) { float2 inv_screen; float2 _pad; };\n"
    "Texture2D    tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct VSIn {\n"
    "    float4 rect : RECT;\n"
    "    float4 uv   : UVRECT;\n"
    "    float4 ctop : COLOR0;\n"
    "    float4 cbot : COLOR1;\n"
    "};\n"
    "struct PSIn {\n"
    "    float4 pos : SV_Position;\n"
    "    float2 uv  : TEXCOORD0;\n"
    "    float4 col : COLOR0;\n"
    "};\n"
    "PSIn vs_main(VSIn v, uint vid : SV_VertexID) {\n"
    "    PSIn o;\n"
    "    float2 corner = float2((float)(vid & 1u), (float)(vid >> 1u));\n"
    "    float2 px = lerp(v.rect.xy, v.rect.zw, corner);\n"
    "    float2 ndc = float2(px.x * inv_screen.x * 2.0 - 1.0, 1.0 - px.y * inv_screen.y * 2.0);\n"
    "    o.pos = float4(ndc, 0.0, 1.0);\n"
    "    o.uv  = lerp(v.uv.xy, v.uv.zw, corner);\n"
    "    o.col = lerp(v.ctop, v.cbot, corner.y);\n"
    "    return o;\n"
    "}\n"
    "float4 ps_main(PSIn i) : SV_Target {\n"
    "    return float4(i.col.rgb, i.col.a * tex0.Sample(smp0, i.uv).r);\n"
    "}\n";

static const char D3D_IMG_PS_HLSL[] =
    "Texture2D tex0 : register(t0);\n"
    "SamplerState smp0 : register(s0);\n"
    "struct PSIn {\n"
    "    float4 pos : SV_Position;\n"
    "    float2 uv  : TEXCOORD0;\n"
    "    float4 col : COLOR0;\n"
    "};\n"
    "float4 ps_main(PSIn i) : SV_Target {\n"
    "    return tex0.Sample(smp0, i.uv) * i.col;\n"
    "}\n";

/* ---- D3D11 Core State ---- */
#define SDF_BATCH_CAP   512
#define QUAD_BATCH_CAP  1024

typedef struct {
    float     x0, y0, x1, y1;
    float     u0, v0, u1, v1;
    DrawColor ctop;
    DrawColor cbot;
} D3DQuadInst;

typedef struct {
    float inv_w, inv_h, pad0, pad1;
} D3DCBData;

static ID3D11Device             *g_dev       = NULL;
static ID3D11DeviceContext      *g_ctx       = NULL;
static IDXGISwapChain           *g_swap      = NULL;
static ID3D11RenderTargetView   *g_rtv       = NULL;
static ID3D11BlendState         *g_blend     = NULL;
static ID3D11RasterizerState    *g_rast      = NULL;
static ID3D11DepthStencilState  *g_depth_off = NULL;
static ID3D11SamplerState       *g_sampler   = NULL;
static ID3D11Buffer             *g_cbuf      = NULL;

static ID3D11VertexShader       *g_sdf_vs    = NULL;
static ID3D11PixelShader        *g_sdf_ps    = NULL;
static ID3D11InputLayout        *g_sdf_il    = NULL;
static ID3D11Buffer             *g_sdf_vb    = NULL;
static DrawSDFRect               g_sdf_batch[SDF_BATCH_CAP];
static u32                       g_sdf_count = 0;

static ID3D11VertexShader       *g_quad_vs   = NULL;
static ID3D11PixelShader        *g_quad_ps   = NULL;
static ID3D11InputLayout        *g_quad_il   = NULL;
static ID3D11Buffer             *g_quad_vb   = NULL;
static D3DQuadInst               g_quad_batch[QUAD_BATCH_CAP];
static u32                       g_quad_count = 0;
static ID3D11ShaderResourceView *g_quad_srv   = NULL;

static ID3D11Texture2D          *g_white_tex  = NULL;
static ID3D11ShaderResourceView *g_white_srv  = NULL;
static ID3D11PixelShader        *g_img_ps     = NULL;
static b32                       g_quad_image_mode = 0;
static BackendImageFn            g_img_provider = NULL;
#define WIN_IMG_CACHE_MAX 8
typedef struct {
    u32 id;
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} WinImgEntry;
static WinImgEntry g_img_cache[WIN_IMG_CACHE_MAX];
static u32 g_img_cache_next = 0;
static ID3D11Texture2D          *g_icon_tex   = NULL;
static ID3D11ShaderResourceView *g_icon_srv   = NULL;
static int   g_icon_cell_px = ICON_DESIGN_PX;
static int   g_icon_atlas_w = 0, g_icon_atlas_h = 0;

static float g_dpi_scale = 1.0f;
static int   g_phys_w = 0, g_phys_h = 0;
static int   g_rt_w = 0, g_rt_h = 0;
static int   g_d3d_ready = 0;
static b32   g_d3d_device_lost = 0;
static u32   g_d3d_recovery_attempts = 0;
static b32   g_sw_mode = 0;
static HDC   g_sw_dc = NULL;
static HBITMAP g_sw_bmp = NULL;
static HBITMAP g_sw_old_bmp = NULL;
static u32  *g_sw_pixels = NULL;
static int   g_sw_w = 0, g_sw_h = 0;
static SwCanvas g_sw_canvas = {0};
static u8   *g_icon_cpu_r8 = NULL;
static int   g_icon_cpu_cell_px = 0;
static int   g_icon_cpu_w = 0, g_icon_cpu_h = 0;
static HMODULE g_imm_mod = NULL;
static int   g_headless = 0;
static int   g_has_vsync = 0;
static HWND  g_hwnd = NULL;
static WindowGeometry g_win_geom;
static b32   g_win_shown = 0;
static b32   g_win_pending_show = 0;
static b32   g_win_pending_maximize = 0;
static b32   g_mouse_tracked = 0;
static int   g_cur_cursor = UI_CURSOR_DEFAULT;
static char  g_last_title[256];
static wchar_t g_high_surrogate = 0;
static HCURSOR g_win_cursors[UI_CURSOR_COUNT];
static HICON g_class_icon = NULL;
static HICON g_class_icon_sm = NULL;
static HICON g_custom_icon = NULL;
static b32   g_has_rc_icon = 0;

typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
static HMODULE                   g_dwm_mod = NULL;
static PFN_DwmSetWindowAttribute g_dwm_set_attr = NULL;
static i32                       g_dwm_dark_applied = -1;

enum {
    WM_FASTC_WAKE = WM_APP + 1,
    WIN_TIMER_LIVE_REPAINT = 1,
};
static volatile i32 g_wake_pending = 0;
static void (*g_live_repaint_fn)(void *ctx) = NULL;
static void  *g_live_repaint_ctx = NULL;
static b32    g_in_size_move = 0;
static b32    g_in_live_repaint = 0;

/* ---- Windows Taskbar Thumbnail Preview Controls (ITaskbarList3) ---- */
enum {
    TB_BTN_PREV = 101,
    TB_BTN_PLAY = 102,
    TB_BTN_NEXT = 103
};
static UINT           g_msg_taskbar_created = 0;
static ITaskbarList3 *g_taskbar = NULL;
static int            g_taskbar_added = 0;
static int            g_com_init = 0;
static u32            g_last_media_flags = 0;
static u32            g_taskbar_synced_flags = 0xFFFFFFFFu;
static HICON          g_tb_icons[4] = { NULL, NULL, NULL, NULL }; /* prev, play, pause, next */
static int            g_tb_icon_px = 0;

/* ---- Single Shared Multi-Size Unicode / CJK / Cyrillic Font Atlas (R8_UNORM 512x512 = 256 KiB) ----
 * Keyed by (face_kind, px_int, codepoint) so Regular/Bold/Mono and mixed font sizes (e.g. 16px body
 * + 14px dropdown) coexist with ZERO thrashing, ZERO GPU calls in backend_measure_text(), single-batch
 * text rendering, and dirty-strip GPU uploads only inside backend_present(). */
#define FONT_ATLAS_W    512
#define FONT_ATLAS_H    512
#define FONT_GLYPH_CAP  2048
#define FONT_FACE_COUNT 3   /* 0=Regular, 1=Bold, 2=Mono */
#define FONT_METRIC_CAP 16
#define WIN_FB_MAX      8

typedef struct {
    HANDLE         file;
    HANDLE         map;
    unsigned char *data;
    usize          size;
    b32            heap_owned;
} WinMappedFont;

typedef struct {
    unsigned char  *ttf_data;
    stbtt_fontinfo  info;
    int             info_ok;
    int             is_mono;
} FontFace;

typedef struct {
    u64   key; /* (face_kind << 40) | (px_int << 32) | codepoint */
    int   glyph_index;
    int   face_idx; /* -1 = primary face, >=0 = fallback face */
    float x0, y0, x1, y1;
    float s0, t0, s1, t1;
    float xadvance;
    u8    valid; /* 0=empty, 1=metrics only, 2=metrics+bitmap in atlas */
} BakedGlyph;

typedef struct {
    u32   tag_key; /* (face_kind << 16) | px_int */
    float scale;
    float ascent;
    u8    valid;
} FontSizeMetric;

typedef struct {
    BakedGlyph               *glyphs;
    u32                       glyph_count;
    u32                       reset_gen;
    unsigned char            *atlas_r8;
    int                       pack_x, pack_y, shelf_h;
    int                       dirty;
    int                       dirty_y0, dirty_y1;
    ID3D11Texture2D          *tex;
    ID3D11ShaderResourceView *srv;
    FontSizeMetric            metrics[FONT_METRIC_CAP];
    u32                       metric_next;
} SharedFontAtlas;

static FontFace        g_faces[FONT_FACE_COUNT];
static SharedFontAtlas g_atlas;
static WinMappedFont   g_ttf_reg;
static WinMappedFont   g_ttf_bold;
static WinMappedFont   g_ttf_mono;
static WinMappedFont   g_fb_maps[WIN_FB_MAX];
static stbtt_fontinfo  g_fb_infos[WIN_FB_MAX];
static int             g_fb_count = 0;
static int             g_fb_next_idx = 0;
static char            g_windir[256] = "C:/Windows";
static u8              g_alpha_gamma[256];

static void quad_flush(void);
static void sdf_flush(void);
static void ensure_next_fb_font(void);
static void d3d_release_all(void);
static b32  d3d_init_device(int cw, int ch);
static void d3d_handle_device_lost(int cw, int ch);
static void sw_release_dib(void);
static void sw_rebuild_icon_atlas(void);
static void sw_draw_text(i32 font_tag, float x, float y, float font_px, const char *str, DrawColor c);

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

static int font_face_kind(i32 font_tag) {
    if (font_tag == FONT_BOLD || font_tag == 4) return 1;
    if (font_tag == FONT_MONO) return 2;
    return 0;
}

static u32 font_phys_px(i32 font_tag, float logical_px) {
    float px = floorf(logical_px * font_tag_scale(font_tag) * g_dpi_scale + 0.5f);
    if (px < 8.0f) px = 8.0f;
    if (px > 128.0f) px = 128.0f;
    return (u32)px;
}

static void font_atlas_reset(void) {
    if (g_quad_count && g_quad_srv == g_atlas.srv) quad_flush();
    if (g_atlas.glyphs) memset(g_atlas.glyphs, 0, sizeof(BakedGlyph) * FONT_GLYPH_CAP);
    if (g_atlas.atlas_r8) memset(g_atlas.atlas_r8, 0, FONT_ATLAS_W * FONT_ATLAS_H);
    g_atlas.glyph_count = 0;
    g_atlas.reset_gen++;
    g_atlas.pack_x = 1;
    g_atlas.pack_y = 1;
    g_atlas.shelf_h = 0;
    g_atlas.dirty = 1;
    g_atlas.dirty_y0 = 0;
    g_atlas.dirty_y1 = FONT_ATLAS_H;
}

static const FontSizeMetric *font_get_metric(int face_kind, u32 px_int) {
    u32 tk = ((u32)face_kind << 16) | (px_int & 0xFFFFu);
    for (int i = 0; i < FONT_METRIC_CAP; ++i) {
        if (g_atlas.metrics[i].valid && g_atlas.metrics[i].tag_key == tk) {
            return &g_atlas.metrics[i];
        }
    }
    FontFace *ff = &g_faces[face_kind];
    if (!ff->info_ok) return NULL;
    float px = (float)px_int;
    float sc = stbtt_ScaleForMappingEmToPixels(&ff->info, px);
    int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    stbtt_GetCodepointBitmapBox(&ff->info, 'H', sc, sc, &cx0, &cy0, &cx1, &cy1);
    float cap_h = (cy1 > cy0) ? (float)(-cy0) : (px * 0.72f);
    float box_h = px * (ff->is_mono ? 1.24f : 1.16f);
    float asc = floorf((box_h + cap_h) * 0.5f + 0.5f);
    if (asc < 1.0f) asc = floorf(px * 0.8f);
    u32 slot = g_atlas.metric_next++ % FONT_METRIC_CAP;
    g_atlas.metrics[slot].tag_key = tk;
    g_atlas.metrics[slot].scale = sc;
    g_atlas.metrics[slot].ascent = asc;
    g_atlas.metrics[slot].valid = 1;
    return &g_atlas.metrics[slot];
}

static u32 font_hash_key(u64 k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return (u32)k;
}

static const BakedGlyph *font_get_glyph(int face_kind, u32 px_int, u32 cp, int want_bitmap) {
    FontFace *ff = &g_faces[face_kind];
    if (!ff->info_ok) return NULL;
    if (!g_atlas.glyphs) {
        g_atlas.glyphs = (BakedGlyph *)calloc(FONT_GLYPH_CAP, sizeof(BakedGlyph));
        if (!g_atlas.glyphs) return NULL;
        g_atlas.pack_x = 1;
        g_atlas.pack_y = 1;
        g_atlas.dirty_y0 = FONT_ATLAS_H;
        g_atlas.dirty_y1 = 0;
    }
    if (want_bitmap && !g_atlas.atlas_r8) {
        g_atlas.atlas_r8 = (unsigned char *)calloc(FONT_ATLAS_W * FONT_ATLAS_H, 1);
        if (!g_atlas.atlas_r8) return NULL;
        g_atlas.pack_x = 1;
        g_atlas.pack_y = 1;
        g_atlas.shelf_h = 0;
        g_atlas.dirty = 1;
        g_atlas.dirty_y0 = 0;
        g_atlas.dirty_y1 = FONT_ATLAS_H;
    }

    u64 key = ((u64)(u32)face_kind << 40) | ((u64)(px_int & 0xFFu) << 32) | (u64)cp;
    u32 mask = FONT_GLYPH_CAP - 1u;
    u32 slot = font_hash_key(key) & mask;
    BakedGlyph *g = NULL;
    for (u32 probe = 0; probe < FONT_GLYPH_CAP; ++probe) {
        BakedGlyph *cand = &g_atlas.glyphs[(slot + probe) & mask];
        if (!cand->valid) {
            g = cand;
            break;
        }
        if (cand->key == key) {
            g = cand;
            break;
        }
    }
    if (!g) return NULL;

    if (!g->valid) {
        if (g_atlas.glyph_count >= (FONT_GLYPH_CAP * 3u) / 4u) {
            font_atlas_reset();
            g = &g_atlas.glyphs[slot];
        }
        const stbtt_fontinfo *fi = &ff->info;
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
        float px = (float)px_int;
        float sc = stbtt_ScaleForMappingEmToPixels(fi, px);
        int adv_i = 0, lsb_i = 0;
        stbtt_GetGlyphHMetrics(fi, gid, &adv_i, &lsb_i);
        float nat_adv = (float)adv_i * sc;
        float mono_adv = px * FONT_MONO_ADVANCE;
        float adv = ff->is_mono ? (nat_adv > mono_adv * 1.35f ? nat_adv : mono_adv) : nat_adv;

        g->key = key;
        g->glyph_index = gid;
        g->face_idx = fidx;
        g->x0 = g->y0 = g->x1 = g->y1 = 0.0f;
        g->s0 = g->t0 = g->s1 = g->t1 = 0.0f;
        g->xadvance = adv;
        g->valid = 1;
        g_atlas.glyph_count++;
    }

    if (want_bitmap && g->valid < 2 && g_atlas.atlas_r8) {
        const stbtt_fontinfo *fi = (g->face_idx >= 0 && g->face_idx < g_fb_count)
                                 ? &g_fb_infos[g->face_idx]
                                 : &ff->info;
        float px = (float)px_int;
        float sc = stbtt_ScaleForMappingEmToPixels(fi, px);
        int bw = 0, bh = 0, xoff = 0, yoff = 0;
        unsigned char *bmp = stbtt_GetGlyphBitmap(fi, sc, sc, g->glyph_index, &bw, &bh, &xoff, &yoff);
        int ax = 0, ay = 0;
        if (bmp && bw > 0 && bh > 0) {
            if (g_atlas.pack_x + bw + 2 >= FONT_ATLAS_W) {
                g_atlas.pack_x = 1;
                g_atlas.pack_y += g_atlas.shelf_h + 2;
                g_atlas.shelf_h = 0;
            }
            if (g_atlas.pack_y + bh + 2 >= FONT_ATLAS_H) {
                /* Save resolved metrics before resetting table + atlas cleanly. */
                int saved_gid = g->glyph_index;
                int saved_fidx = g->face_idx;
                float saved_adv = g->xadvance;
                font_atlas_reset();
                g = &g_atlas.glyphs[slot];
                g->key = key;
                g->glyph_index = saved_gid;
                g->face_idx = saved_fidx;
                g->xadvance = saved_adv;
                g->valid = 1;
                g_atlas.glyph_count = 1;
            }
            if (g_atlas.pack_y + bh + 2 < FONT_ATLAS_H) {
                ax = g_atlas.pack_x;
                ay = g_atlas.pack_y;
                g_atlas.pack_x += bw + 2;
                if (bh > g_atlas.shelf_h) g_atlas.shelf_h = bh;
                for (int row = 0; row < bh; ++row) {
                    const unsigned char *src = bmp + (usize)row * (usize)bw;
                    unsigned char *dst = g_atlas.atlas_r8 + ((usize)(ay + row) * FONT_ATLAS_W + (usize)ax);
                    for (int col = 0; col < bw; ++col) {
                        dst[col] = g_alpha_gamma[src[col]];
                    }
                }
                if (!g_atlas.dirty || ay < g_atlas.dirty_y0) g_atlas.dirty_y0 = ay;
                if (!g_atlas.dirty || (ay + bh) > g_atlas.dirty_y1) g_atlas.dirty_y1 = ay + bh;
                g_atlas.dirty = 1;
            } else {
                bw = bh = 0;
            }
        }
        if (bmp) stbtt_FreeBitmap(bmp, NULL);

        float left_off = (float)xoff;
        if (ff->is_mono) {
            int adv_i = 0, lsb_i = 0;
            stbtt_GetGlyphHMetrics(fi, g->glyph_index, &adv_i, &lsb_i);
            float nat_adv = (float)adv_i * sc;
            if (nat_adv > 0.0f && g->xadvance > nat_adv) {
                left_off += floorf((g->xadvance - nat_adv) * 0.5f);
            }
        }
        g->x0 = left_off;
        g->y0 = (float)yoff;
        g->x1 = left_off + (float)bw;
        g->y1 = (float)yoff + (float)bh;
        g->s0 = (float)ax / (float)FONT_ATLAS_W;
        g->t0 = (float)ay / (float)FONT_ATLAS_H;
        g->s1 = (float)(ax + bw) / (float)FONT_ATLAS_W;
        g->t1 = (float)(ay + bh) / (float)FONT_ATLAS_H;
        g->valid = 2;
    }
    return g;
}

static void font_atlas_upload_if_dirty(void) {
    if (g_headless || !g_dev || !g_ctx || !g_atlas.atlas_r8) return;
    if (!g_atlas.tex) {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof(td));
        td.Width = FONT_ATLAS_W;
        td.Height = FONT_ATLAS_H;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init;
        init.pSysMem = g_atlas.atlas_r8;
        init.SysMemPitch = FONT_ATLAS_W;
        init.SysMemSlicePitch = 0;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &g_atlas.tex)) && g_atlas.tex) {
            ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_atlas.tex, NULL, &g_atlas.srv);
        }
    } else if (g_atlas.dirty) {
        int y0 = Clamp(0, g_atlas.dirty_y0, FONT_ATLAS_H);
        int y1 = Clamp(y0, g_atlas.dirty_y1, FONT_ATLAS_H);
        if (y1 > y0) {
            D3D11_BOX box;
            box.left = 0;
            box.top = (UINT)y0;
            box.front = 0;
            box.right = FONT_ATLAS_W;
            box.bottom = (UINT)y1;
            box.back = 1;
            ID3D11DeviceContext_UpdateSubresource(
                g_ctx, (ID3D11Resource *)g_atlas.tex, 0, &box,
                g_atlas.atlas_r8 + (usize)y0 * FONT_ATLAS_W, FONT_ATLAS_W, 0);
        }
    }
    g_atlas.dirty = 0;
    g_atlas.dirty_y0 = FONT_ATLAS_H;
    g_atlas.dirty_y1 = 0;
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
    if (f->heap_owned) {
        free(f->data);
    } else if (f->data) {
        UnmapViewOfFile(f->data);
    }
    if (f->map) CloseHandle(f->map);
    if (f->file && f->file != INVALID_HANDLE_VALUE) CloseHandle(f->file);
    memset(f, 0, sizeof(*f));
}

static int load_gdi_font_face(const wchar_t *family, int weight, DWORD pitch_family, WinMappedFont *out) {
    memset(out, 0, sizeof(*out));
    HDC hdc = CreateCompatibleDC(NULL);
    if (!hdc) return 0;
    HFONT hf = CreateFontW(-16, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS,
                           DEFAULT_QUALITY, pitch_family, family ? family : L"");
    if (!hf) {
        DeleteDC(hdc);
        return 0;
    }
    HGDIOBJ old = SelectObject(hdc, hf);
    DWORD tag = 0;
    DWORD sz = GetFontData(hdc, 0x66637474u, 0, NULL, 0); /* 'ttcf' for TrueType collections */
    if (sz != GDI_ERROR && sz > 0 && sz <= 64u * 1024u * 1024u) {
        tag = 0x66637474u;
    } else {
        sz = GetFontData(hdc, 0, 0, NULL, 0);
        tag = 0;
    }
    int ok = 0;
    if (sz != GDI_ERROR && sz > 0 && sz <= 64u * 1024u * 1024u) {
        unsigned char *buf = (unsigned char *)malloc((usize)sz);
        if (buf) {
            DWORD got = GetFontData(hdc, tag, 0, buf, sz);
            stbtt_fontinfo test_fi;
            int off = (got == sz) ? stbtt_GetFontOffsetForIndex(buf, 0) : -1;
            if (off >= 0 && stbtt_InitFont(&test_fi, buf, off)) {
                out->data = buf;
                out->size = (usize)sz;
                out->heap_owned = 1;
                ok = 1;
            } else {
                free(buf);
            }
        }
    }
    SelectObject(hdc, old);
    DeleteObject(hf);
    DeleteDC(hdc);
    return ok;
}

static int try_load_gdi_font(const wchar_t *const *families, int weight, DWORD pitch_family, WinMappedFont *out) {
    for (int i = 0; families[i]; ++i) {
        if (load_gdi_font_face(families[i], weight, pitch_family, out)) return 1;
    }
    return load_gdi_font_face(L"", weight, pitch_family, out);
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
    static const wchar_t *const gdi_fb_names[] = {
        L"Segoe UI Symbol", L"Noto Sans CJK JP", L"Noto Sans CJK SC",
        L"Yu Gothic", L"Meiryo", L"Microsoft YaHei", L"Malgun Gothic",
        L"DejaVu Sans", NULL
    };
    int file_count = (int)ArrayCount(fb_names) - 1;
    int gdi_count = (int)ArrayCount(gdi_fb_names) - 1;
    char full[512];
    while (g_fb_next_idx < file_count + gdi_count && g_fb_count < WIN_FB_MAX) {
        int cur = g_fb_next_idx++;
        WinMappedFont mf;
        if (cur < file_count) {
            cstr_fmt(full, sizeof(full), "%s/Fonts/%s", g_windir, fb_names[cur]);
            if (!map_win_font_file(full, &mf)) continue;
        } else {
            if (!load_gdi_font_face(gdi_fb_names[cur - file_count], FW_NORMAL,
                                    DEFAULT_PITCH | FF_DONTCARE, &mf)) {
                continue;
            }
        }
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
    static const wchar_t *const gdi_sans[] = {
        L"Segoe UI", L"Liberation Sans", L"DejaVu Sans", L"Arial", L"Tahoma", NULL
    };
    static const wchar_t *const gdi_mono[] = {
        L"Consolas", L"DejaVu Sans Mono", L"Liberation Mono", L"Courier New", NULL
    };

    if (!try_map_win_font(g_windir, reg_names, &g_ttf_reg)) {
        try_load_gdi_font(gdi_sans, FW_NORMAL, VARIABLE_PITCH | FF_SWISS, &g_ttf_reg);
    }
    if (!try_map_win_font(g_windir, bold_names, &g_ttf_bold)) {
        try_load_gdi_font(gdi_sans, FW_BOLD, VARIABLE_PITCH | FF_SWISS, &g_ttf_bold);
    }
    if (!try_map_win_font(g_windir, mono_names, &g_ttf_mono)) {
        try_load_gdi_font(gdi_mono, FW_NORMAL, FIXED_PITCH | FF_MODERN, &g_ttf_mono);
    }
    unsigned char *reg_p  = g_ttf_reg.data;
    unsigned char *bold_p = g_ttf_bold.data ? g_ttf_bold.data : reg_p;
    unsigned char *mono_p = g_ttf_mono.data ? g_ttf_mono.data : reg_p;

    unsigned char *face_bufs[FONT_FACE_COUNT] = {
        reg_p,  /* 0: REGULAR / SMALL / LARGE */
        bold_p, /* 1: BOLD / TITLE */
        mono_p, /* 2: MONO */
    };
    memset(g_faces, 0, sizeof(g_faces));
    memset(&g_atlas, 0, sizeof(g_atlas));
    for (int i = 0; i < FONT_FACE_COUNT; ++i) {
        g_faces[i].ttf_data = face_bufs[i];
        g_faces[i].is_mono = (i == 2) ? 1 : 0;
        if (face_bufs[i]) {
            int off = stbtt_GetFontOffsetForIndex(face_bufs[i], 0);
            if (off >= 0 && stbtt_InitFont(&g_faces[i].info, face_bufs[i], off)) {
                g_faces[i].info_ok = 1;
            }
        }
    }
    g_fb_count = 0;
    g_fb_next_idx = 0;
}

/* ---- Direct3D 11 Pipeline Creation ---- */
static void d3d_release_rtv(void) {
    if (g_rtv) {
        ID3D11RenderTargetView_Release(g_rtv);
        g_rtv = NULL;
    }
}

static void d3d_release_all(void) {
    if (g_atlas.srv) ID3D11ShaderResourceView_Release(g_atlas.srv);
    if (g_atlas.tex) ID3D11Texture2D_Release(g_atlas.tex);
    g_atlas.srv = NULL;
    g_atlas.tex = NULL;
    if (g_atlas.atlas_r8) {
        g_atlas.dirty = 1;
        g_atlas.dirty_y0 = 0;
        g_atlas.dirty_y1 = FONT_ATLAS_H;
    }
    if (g_icon_srv) ID3D11ShaderResourceView_Release(g_icon_srv);
    if (g_icon_tex) ID3D11Texture2D_Release(g_icon_tex);
    if (g_white_srv) ID3D11ShaderResourceView_Release(g_white_srv);
    if (g_white_tex) ID3D11Texture2D_Release(g_white_tex);
    if (g_quad_vb) ID3D11Buffer_Release(g_quad_vb);
    if (g_quad_il) ID3D11InputLayout_Release(g_quad_il);
    if (g_img_ps) ID3D11PixelShader_Release(g_img_ps);
    if (g_quad_ps) ID3D11PixelShader_Release(g_quad_ps);
    if (g_quad_vs) ID3D11VertexShader_Release(g_quad_vs);
    for (int ii = 0; ii < WIN_IMG_CACHE_MAX; ++ii) {
        if (g_img_cache[ii].srv) ID3D11ShaderResourceView_Release(g_img_cache[ii].srv);
        if (g_img_cache[ii].tex) ID3D11Texture2D_Release(g_img_cache[ii].tex);
        g_img_cache[ii].srv = NULL;
        g_img_cache[ii].tex = NULL;
        g_img_cache[ii].id = 0;
    }
    if (g_sdf_vb) ID3D11Buffer_Release(g_sdf_vb);
    if (g_sdf_il) ID3D11InputLayout_Release(g_sdf_il);
    if (g_sdf_ps) ID3D11PixelShader_Release(g_sdf_ps);
    if (g_sdf_vs) ID3D11VertexShader_Release(g_sdf_vs);
    if (g_cbuf) ID3D11Buffer_Release(g_cbuf);
    if (g_sampler) ID3D11SamplerState_Release(g_sampler);
    if (g_depth_off) ID3D11DepthStencilState_Release(g_depth_off);
    if (g_rast) ID3D11RasterizerState_Release(g_rast);
    if (g_blend) ID3D11BlendState_Release(g_blend);
    d3d_release_rtv();
    if (g_ctx) ID3D11DeviceContext_Release(g_ctx);
    if (g_swap) IDXGISwapChain_Release(g_swap);
    if (g_dev) ID3D11Device_Release(g_dev);
    g_icon_srv = g_white_srv = g_quad_srv = NULL;
    g_icon_tex = g_white_tex = NULL;
    g_quad_vb = g_sdf_vb = g_cbuf = NULL;
    g_quad_il = g_sdf_il = NULL;
    g_quad_ps = g_sdf_ps = NULL;
    g_quad_vs = g_sdf_vs = NULL;
    g_img_ps = NULL;
    g_sampler = NULL;
    g_depth_off = NULL;
    g_rast = NULL;
    g_blend = NULL;
    g_ctx = NULL;
    g_swap = NULL;
    g_dev = NULL;
    g_sdf_count = 0;
    g_quad_count = 0;
    g_rt_w = g_rt_h = 0;
    g_d3d_ready = 0;
}

static b32 d3d_is_device_lost(HRESULT hr) {
    return (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) ? 1 : 0;
}

static void d3d_disable_alt_enter(IDXGISwapChain *swap, HWND hwnd) {
    if (!swap || !hwnd) return;
    IDXGIFactory *factory = NULL;
    if (SUCCEEDED(IDXGISwapChain_GetParent(swap, &FASTC_IID_IDXGIFactory, (void **)&factory)) && factory) {
        IDXGIFactory_MakeWindowAssociation(factory, hwnd, DXGI_MWA_NO_ALT_ENTER);
        IDXGIFactory_Release(factory);
    }
}

static int d3d_create_rtv(int w, int h) {
    if (!g_dev || !g_swap || w <= 0 || h <= 0) return 0;
    d3d_release_rtv();
    ID3D11Texture2D *bb = NULL;
    HRESULT hr = IDXGISwapChain_GetBuffer(g_swap, 0, &FASTC_IID_ID3D11Texture2D, (void **)&bb);
    if (FAILED(hr) || !bb) return 0;
    hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)bb, NULL, &g_rtv);
    ID3D11Texture2D_Release(bb);
    if (FAILED(hr) || !g_rtv) return 0;
    g_rt_w = w;
    g_rt_h = h;
    return 1;
}

static void d3d_ensure_size(int w, int h) {
    if (!g_swap || w <= 0 || h <= 0) return;
    if (w == g_rt_w && h == g_rt_h && g_rtv) return;
    if (g_ctx) ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    d3d_release_rtv();
    HRESULT hr = IDXGISwapChain_ResizeBuffers(g_swap, 0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
    if (d3d_is_device_lost(hr)) {
        g_d3d_device_lost = 1;
        d3d_handle_device_lost(w, h);
        return;
    }
    if (SUCCEEDED(hr)) {
        d3d_create_rtv(w, h);
    }
}

typedef HRESULT (WINAPI *PFN_D3DCompile)(
    LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *,
    LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

static HRESULT d3d_compile_shader(PFN_D3DCompile fn_compile, const char *src, usize src_len,
                                  const char *name, const char *entry, const char *target,
                                  ID3DBlob **out_blob) {
    ID3DBlob *err = NULL;
    HRESULT hr = fn_compile(src, src_len, name, NULL, NULL,
                            entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out_blob, &err);
    if (err) {
        if (FAILED(hr)) {
            fprintf(stderr, "D3DCompile %s(%s) failed: %s\n", name, entry,
                    (const char *)ID3D10Blob_GetBufferPointer(err));
        }
        ID3D10Blob_Release(err);
    }
    return hr;
}

static int d3d_init_pipelines(void) {
    HMODULE mod = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!mod) mod = LoadLibraryW(L"d3dcompiler_43.dll");
    if (!mod) return 0;
    PFN_D3DCompile fn_compile = (PFN_D3DCompile)(void *)GetProcAddress(mod, "D3DCompile");
    if (!fn_compile) {
        FreeLibrary(mod);
        return 0;
    }

    ID3DBlob *sdf_vs_b = NULL, *sdf_ps_b = NULL, *quad_vs_b = NULL, *quad_ps_b = NULL, *img_ps_b = NULL;
    HRESULT hr = d3d_compile_shader(fn_compile, D3D_SDF_HLSL, sizeof(D3D_SDF_HLSL) - 1,
                                    "sdf.hlsl", "vs_main", "vs_4_0", &sdf_vs_b);
    if (SUCCEEDED(hr)) {
        hr = d3d_compile_shader(fn_compile, D3D_SDF_HLSL, sizeof(D3D_SDF_HLSL) - 1,
                                "sdf.hlsl", "ps_main", "ps_4_0", &sdf_ps_b);
    }
    if (SUCCEEDED(hr)) {
        hr = d3d_compile_shader(fn_compile, D3D_QUAD_HLSL, sizeof(D3D_QUAD_HLSL) - 1,
                                "quad.hlsl", "vs_main", "vs_4_0", &quad_vs_b);
    }
    if (SUCCEEDED(hr)) {
        hr = d3d_compile_shader(fn_compile, D3D_QUAD_HLSL, sizeof(D3D_QUAD_HLSL) - 1,
                                "quad.hlsl", "ps_main", "ps_4_0", &quad_ps_b);
    }
    if (SUCCEEDED(hr)) {
        (void)d3d_compile_shader(fn_compile, D3D_IMG_PS_HLSL, sizeof(D3D_IMG_PS_HLSL) - 1,
                                 "image.hlsl", "ps_main", "ps_4_0", &img_ps_b);
    }

    int ok = 0;
    if (SUCCEEDED(hr) && sdf_vs_b && sdf_ps_b && quad_vs_b && quad_ps_b) {
        hr = ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(sdf_vs_b),
                                             ID3D10Blob_GetBufferSize(sdf_vs_b), NULL, &g_sdf_vs);
        if (SUCCEEDED(hr)) {
            hr = ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(sdf_ps_b),
                                                ID3D10Blob_GetBufferSize(sdf_ps_b), NULL, &g_sdf_ps);
        }
        if (SUCCEEDED(hr)) {
            D3D11_INPUT_ELEMENT_DESC sdf_desc[] = {
                { "BOX",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, (UINT)offsetof(DrawSDFRect, x),          D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "RADII", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, (UINT)offsetof(DrawSDFRect, radii),      D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "STYLE", 0, DXGI_FORMAT_R32G32_FLOAT,       0, (UINT)offsetof(DrawSDFRect, border),     D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, (UINT)(offsetof(DrawSDFRect, colors) + 0 * sizeof(DrawColor)), D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM,     0, (UINT)(offsetof(DrawSDFRect, colors) + 1 * sizeof(DrawColor)), D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "COLOR", 2, DXGI_FORMAT_R8G8B8A8_UNORM,     0, (UINT)(offsetof(DrawSDFRect, colors) + 2 * sizeof(DrawColor)), D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "COLOR", 3, DXGI_FORMAT_R8G8B8A8_UNORM,     0, (UINT)(offsetof(DrawSDFRect, colors) + 3 * sizeof(DrawColor)), D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            };
            hr = ID3D11Device_CreateInputLayout(g_dev, sdf_desc, (UINT)ArrayCount(sdf_desc),
                                                ID3D10Blob_GetBufferPointer(sdf_vs_b),
                                                ID3D10Blob_GetBufferSize(sdf_vs_b), &g_sdf_il);
        }
        if (SUCCEEDED(hr)) {
            hr = ID3D11Device_CreateVertexShader(g_dev, ID3D10Blob_GetBufferPointer(quad_vs_b),
                                                 ID3D10Blob_GetBufferSize(quad_vs_b), NULL, &g_quad_vs);
        }
        if (SUCCEEDED(hr)) {
            hr = ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(quad_ps_b),
                                                ID3D10Blob_GetBufferSize(quad_ps_b), NULL, &g_quad_ps);
        }
        if (SUCCEEDED(hr)) {
            D3D11_INPUT_ELEMENT_DESC quad_desc[] = {
                { "RECT",   0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, (UINT)offsetof(D3DQuadInst, x0),   D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "UVRECT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, (UINT)offsetof(D3DQuadInst, u0),   D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "COLOR",  0, DXGI_FORMAT_R8G8B8A8_UNORM,     0, (UINT)offsetof(D3DQuadInst, ctop), D3D11_INPUT_PER_INSTANCE_DATA, 1 },
                { "COLOR",  1, DXGI_FORMAT_R8G8B8A8_UNORM,     0, (UINT)offsetof(D3DQuadInst, cbot), D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            };
            hr = ID3D11Device_CreateInputLayout(g_dev, quad_desc, (UINT)ArrayCount(quad_desc),
                                                ID3D10Blob_GetBufferPointer(quad_vs_b),
                                                ID3D10Blob_GetBufferSize(quad_vs_b), &g_quad_il);
        }
        if (SUCCEEDED(hr) && img_ps_b) {
            if (FAILED(ID3D11Device_CreatePixelShader(g_dev, ID3D10Blob_GetBufferPointer(img_ps_b),
                                                      ID3D10Blob_GetBufferSize(img_ps_b), NULL, &g_img_ps))) {
                g_img_ps = NULL;
            }
        }
        ok = SUCCEEDED(hr);
    }

    if (sdf_vs_b) ID3D10Blob_Release(sdf_vs_b);
    if (sdf_ps_b) ID3D10Blob_Release(sdf_ps_b);
    if (quad_vs_b) ID3D10Blob_Release(quad_vs_b);
    if (quad_ps_b) ID3D10Blob_Release(quad_ps_b);
    if (img_ps_b) ID3D10Blob_Release(img_ps_b);
    /* Immediately unload d3dcompiler_47.dll so it takes zero resident RAM after startup! */
    FreeLibrary(mod);
    if (!ok) return 0;

    /* Dynamic instance buffers & screen constant buffer */
    D3D11_BUFFER_DESC bd;
    memset(&bd, 0, sizeof(bd));
    bd.ByteWidth = (UINT)sizeof(D3DCBData);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cbuf))) return 0;

    bd.ByteWidth = (UINT)sizeof(g_sdf_batch);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_sdf_vb))) return 0;

    bd.ByteWidth = (UINT)sizeof(g_quad_batch);
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_quad_vb))) return 0;

    /* Straight-alpha blend state */
    D3D11_BLEND_DESC bld;
    memset(&bld, 0, sizeof(bld));
    bld.RenderTarget[0].BlendEnable = TRUE;
    bld.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bld.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(ID3D11Device_CreateBlendState(g_dev, &bld, &g_blend))) return 0;

    /* Scissor-enabled 2D rasterizer */
    D3D11_RASTERIZER_DESC rsd;
    memset(&rsd, 0, sizeof(rsd));
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.ScissorEnable = TRUE;
    rsd.DepthClipEnable = FALSE;
    if (FAILED(ID3D11Device_CreateRasterizerState(g_dev, &rsd, &g_rast))) return 0;

    /* Depth disabled */
    D3D11_DEPTH_STENCIL_DESC dsd;
    memset(&dsd, 0, sizeof(dsd));
    dsd.DepthEnable = FALSE;
    if (FAILED(ID3D11Device_CreateDepthStencilState(g_dev, &dsd, &g_depth_off))) return 0;

    /* Point sampler for crisp pixel-aligned glyphs & vector icons */
    D3D11_SAMPLER_DESC smd;
    memset(&smd, 0, sizeof(smd));
    smd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    smd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    smd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    smd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(ID3D11Device_CreateSamplerState(g_dev, &smd, &g_sampler))) return 0;

    /* 1x1 white R8 texture for solid & vertical-gradient quads */
    u8 white_px = 255u;
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width = 1;
    td.Height = 1;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init;
    init.pSysMem = &white_px;
    init.SysMemPitch = 1;
    init.SysMemSlicePitch = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &g_white_tex))) return 0;
    if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_white_tex, NULL, &g_white_srv))) return 0;

    return 1;
}

static void d3d_rebuild_icon_atlas(void) {
    if (!g_dev) return;
    int cell_px = icon_cell_for_dpi(g_dpi_scale);
    if (g_icon_srv && g_icon_cell_px == cell_px) return;
    if (g_quad_count && g_quad_srv == g_icon_srv) quad_flush();
    if (g_icon_srv) {
        ID3D11ShaderResourceView_Release(g_icon_srv);
        g_icon_srv = NULL;
    }
    if (g_icon_tex) {
        ID3D11Texture2D_Release(g_icon_tex);
        g_icon_tex = NULL;
    }
    int pitch = cell_px + ICON_PAD_PX * 2;
    int aw = ICON_ATLAS_COLS * pitch;
    int ah = ICON_ATLAS_ROWS * pitch;
    u8 *icon_r8 = (u8 *)calloc((usize)aw * (usize)ah, 1);
    if (!icon_r8) return;
    icon_atlas_render_alpha(icon_r8, cell_px);

    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width = (UINT)aw;
    td.Height = (UINT)ah;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init;
    init.pSysMem = icon_r8;
    init.SysMemPitch = (UINT)aw;
    init.SysMemSlicePitch = 0;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &g_icon_tex)) && g_icon_tex) {
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_icon_tex, NULL, &g_icon_srv);
        g_icon_cell_px = cell_px;
        g_icon_atlas_w = aw;
        g_icon_atlas_h = ah;
    }
    free(icon_r8);
}

typedef HRESULT (WINAPI *PFN_D3D11CreateDeviceAndSwapChain)(
    IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *,
    UINT, UINT, const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
    ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static PFN_D3D11CreateDeviceAndSwapChain d3d_load_create_fn(void) {
    static b32 s_tried = 0;
    static HMODULE s_mod = NULL;
    static PFN_D3D11CreateDeviceAndSwapChain s_fn = NULL;
    if (!s_tried) {
        s_tried = 1;
        /* Keep d3d11.dll resident until process exit to avoid driver unload crashes. */
        s_mod = LoadLibraryW(L"d3d11.dll");
        if (s_mod) {
            s_fn = (PFN_D3D11CreateDeviceAndSwapChain)(void *)GetProcAddress(
                s_mod, "D3D11CreateDeviceAndSwapChain");
        }
    }
    return s_fn;
}

static b32 d3d_try_create(D3D_DRIVER_TYPE drv, int cw, int ch) {
    PFN_D3D11CreateDeviceAndSwapChain fn_create = d3d_load_create_fn();
    if (!fn_create) return 0;

    DXGI_SWAP_CHAIN_DESC scd;
    memset(&scd, 0, sizeof(scd));
    scd.BufferDesc.Width = (UINT)Max(1, cw);
    scd.BufferDesc.Height = (UINT)Max(1, ch);
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.OutputWindow = g_hwnd;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    static const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL got_level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = fn_create(
        NULL, drv, NULL, D3D11_CREATE_DEVICE_SINGLETHREADED,
        levels, (UINT)ArrayCount(levels), D3D11_SDK_VERSION,
        &scd, &g_swap, &g_dev, &got_level, &g_ctx);
    if (FAILED(hr)) {
        /* Fallback for Windows 7 / older DXGI / Wine without FLIP_DISCARD. */
        scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        scd.BufferCount = 1;
        hr = fn_create(
            NULL, drv, NULL, D3D11_CREATE_DEVICE_SINGLETHREADED,
            levels, (UINT)ArrayCount(levels), D3D11_SDK_VERSION,
            &scd, &g_swap, &g_dev, &got_level, &g_ctx);
    }
    if (FAILED(hr) || !g_dev || !g_ctx || !g_swap) {
        d3d_release_all();
        return 0;
    }
    d3d_disable_alt_enter(g_swap, g_hwnd);
    if (!d3d_create_rtv(cw, ch) || !d3d_init_pipelines()) {
        d3d_release_all();
        return 0;
    }
    g_d3d_ready = 1;
    g_sw_mode = 0;
    g_has_vsync = 1;
    d3d_rebuild_icon_atlas();
    return 1;
}

static b32 d3d_init_device(int cw, int ch) {
    if (d3d_try_create(D3D_DRIVER_TYPE_HARDWARE, cw, ch)) return 1;
    if (d3d_try_create(D3D_DRIVER_TYPE_WARP, cw, ch)) return 1;
    return 0;
}

static void d3d_handle_device_lost(int cw, int ch) {
    d3d_release_all();
    g_d3d_recovery_attempts++;
    if (g_d3d_recovery_attempts <= 3u && d3d_init_device(Max(1, cw), Max(1, ch))) {
        return;
    }
    g_sw_mode = 1;
    g_has_vsync = 0;
    sw_rebuild_icon_atlas();
    g_rt.force_redraw = 1;
}

/* ---- Pure-CPU GDI CreateDIBSection Software Renderer Fallback ---- */
static void sw_release_dib(void) {
    if (g_sw_dc && g_sw_old_bmp) {
        SelectObject(g_sw_dc, g_sw_old_bmp);
        g_sw_old_bmp = NULL;
    }
    if (g_sw_bmp) {
        DeleteObject(g_sw_bmp);
        g_sw_bmp = NULL;
    }
    if (g_sw_dc) {
        DeleteDC(g_sw_dc);
        g_sw_dc = NULL;
    }
    g_sw_pixels = NULL;
    g_sw_w = 0;
    g_sw_h = 0;
    sw_canvas_init(&g_sw_canvas, NULL, 0, 0, g_dpi_scale);
}

static b32 sw_ensure_dib(int w, int h) {
    if (w <= 0 || h <= 0 || !g_hwnd) return 0;
    if (g_sw_pixels && g_sw_dc && g_sw_w == w && g_sw_h == h) {
        g_sw_canvas.dpi_scale = g_dpi_scale;
        return 1;
    }
    sw_release_dib();
    HDC screen_dc = GetDC(g_hwnd);
    if (!screen_dc) return 0;
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    ReleaseDC(g_hwnd, screen_dc);
    if (!mem_dc) return 0;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem_dc);
        return 0;
    }
    g_sw_old_bmp = (HBITMAP)SelectObject(mem_dc, bmp);
    g_sw_dc = mem_dc;
    g_sw_bmp = bmp;
    g_sw_pixels = (u32 *)bits;
    g_sw_w = w;
    g_sw_h = h;
    sw_canvas_init(&g_sw_canvas, g_sw_pixels, w, h, g_dpi_scale);
    return 1;
}

static void sw_rebuild_icon_atlas(void) {
    int cell_px = icon_cell_for_dpi(g_dpi_scale);
    if (g_icon_cpu_r8 && g_icon_cpu_cell_px == cell_px) return;
    free(g_icon_cpu_r8);
    g_icon_cpu_r8 = NULL;
    g_icon_cpu_cell_px = 0;
    g_icon_cpu_w = 0;
    g_icon_cpu_h = 0;
    int pitch = cell_px + ICON_PAD_PX * 2;
    int aw = ICON_ATLAS_COLS * pitch;
    int ah = ICON_ATLAS_ROWS * pitch;
    u8 *buf = (u8 *)calloc((usize)aw * (usize)ah, 1);
    if (!buf) return;
    icon_atlas_render_alpha(buf, cell_px);
    g_icon_cpu_r8 = buf;
    g_icon_cpu_cell_px = cell_px;
    g_icon_cpu_w = aw;
    g_icon_cpu_h = ah;
}

static void sw_draw_text(i32 font_tag, float x, float y, float font_px, const char *str, DrawColor c) {
    if (!str || !*str || c.a == 0) return;
    int fk = font_face_kind(font_tag);
    FontFace *ff = &g_faces[fk];
    if (!ff->info_ok) return;
    u32 px_int = font_phys_px(font_tag, font_px);
    const FontSizeMetric *fm = font_get_metric(fk, px_int);
    if (!fm) return;
    const unsigned char *s = (const unsigned char *)str;
    const unsigned char *end = s + strlen(str);
    /* Pre-rasterize all glyphs into shared CPU R8 atlas without touching D3D11. */
    for (int pass = 0; pass < 2; ++pass) {
        u32 gen0 = g_atlas.reset_gen;
        for (const unsigned char *p = s; p < end && *p; ) {
            u32 cp = utf8_next_cp(&p, end);
            if (cp >= 32) font_get_glyph(fk, px_int, cp, 1);
        }
        if (g_atlas.reset_gen == gen0) break;
    }
    if (!g_atlas.atlas_r8) return;
    float pen_x = floorf(x * g_dpi_scale + 0.5f);
    float base_y = floorf(y * g_dpi_scale + 0.5f) + fm->ascent;
    int prev_gid = 0;
    int prev_face = -2;
    for (const unsigned char *p = s; p < end && *p; ) {
        u32 cp = utf8_next_cp(&p, end);
        if (cp < 32) continue;
        const BakedGlyph *g = font_get_glyph(fk, px_int, cp, 1);
        if (!g) continue;
        if (!ff->is_mono && prev_gid && g->glyph_index && g->face_idx == -1 && prev_face == -1) {
            pen_x += (float)stbtt_GetGlyphKernAdvance(&ff->info, prev_gid, g->glyph_index) * fm->scale;
        }
        if (g->x1 > g->x0 && g->y1 > g->y0) {
            int ax = (int)floorf(g->s0 * (float)FONT_ATLAS_W + 0.5f);
            int ay = (int)floorf(g->t0 * (float)FONT_ATLAS_H + 0.5f);
            int gw = (int)floorf((g->s1 - g->s0) * (float)FONT_ATLAS_W + 0.5f);
            int gh = (int)floorf((g->t1 - g->t0) * (float)FONT_ATLAS_H + 0.5f);
            int dx = (int)floorf(floorf(pen_x + 0.5f) + g->x0 + 0.5f);
            int dy = (int)floorf(base_y + g->y0 + 0.5f);
            sw_canvas_blit_r8_mask(&g_sw_canvas, g_atlas.atlas_r8, FONT_ATLAS_W, FONT_ATLAS_H,
                                   ax, ay, gw, gh, dx, dy, c);
        }
        pen_x += g->xadvance;
        prev_gid = g->glyph_index;
        prev_face = g->face_idx;
    }
}

static void sw_blit_to_dc(HDC dst_dc) {
    if (!dst_dc || !g_sw_dc || !g_sw_pixels || g_sw_w <= 0 || g_sw_h <= 0) return;
    BitBlt(dst_dc, 0, 0, g_sw_w, g_sw_h, g_sw_dc, 0, 0, SRCCOPY);
}

/* ---- Batched D3D11 Drawing ---- */
static void sdf_flush(void) {
    if (!g_sdf_count || !g_ctx || !g_d3d_ready) {
        g_sdf_count = 0;
        return;
    }
    D3D11_MAPPED_SUBRESOURCE mr;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_sdf_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mr))) {
        memcpy(mr.pData, g_sdf_batch, (usize)g_sdf_count * sizeof(DrawSDFRect));
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_sdf_vb, 0);
        UINT stride = (UINT)sizeof(DrawSDFRect);
        UINT offset = 0;
        ID3D11DeviceContext_IASetInputLayout(g_ctx, g_sdf_il);
        ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_sdf_vb, &stride, &offset);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_sdf_vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g_ctx, g_sdf_ps, NULL, 0);
        ID3D11DeviceContext_DrawInstanced(g_ctx, 4, g_sdf_count, 0, 0);
    }
    g_sdf_count = 0;
}

static void quad_flush(void) {
    if (!g_quad_count || !g_ctx || !g_d3d_ready) {
        g_quad_count = 0;
        return;
    }
    ID3D11ShaderResourceView *srv = g_quad_srv ? g_quad_srv : g_white_srv;
    D3D11_MAPPED_SUBRESOURCE mr;
    if (srv && SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_quad_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mr))) {
        memcpy(mr.pData, g_quad_batch, (usize)g_quad_count * sizeof(D3DQuadInst));
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_quad_vb, 0);
        UINT stride = (UINT)sizeof(D3DQuadInst);
        UINT offset = 0;
        ID3D11DeviceContext_IASetInputLayout(g_ctx, g_quad_il);
        ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_quad_vb, &stride, &offset);
        ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ID3D11DeviceContext_VSSetShader(g_ctx, g_quad_vs, NULL, 0);
        ID3D11PixelShader *ps = (g_quad_image_mode && g_img_ps) ? g_img_ps : g_quad_ps;
        ID3D11DeviceContext_PSSetShader(g_ctx, ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &srv);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_sampler);
        ID3D11DeviceContext_DrawInstanced(g_ctx, 4, g_quad_count, 0, 0);
    }
    g_quad_count = 0;
    g_quad_image_mode = 0;
}

static void render_flush_all(void) {
    if (g_quad_count) quad_flush();
    if (g_sdf_count) sdf_flush();
}

static void d3d_push_sdf(DrawSDFRect r) {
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
    if (g_quad_count) quad_flush();
    if (g_sdf_count == SDF_BATCH_CAP) sdf_flush();
    g_sdf_batch[g_sdf_count++] = r;
}

static void d3d_push_quad(ID3D11ShaderResourceView *srv,
                          float x0, float y0, float x1, float y1,
                          float u0, float v0, float u1, float v1,
                          DrawColor ctop, DrawColor cbot) {
    if (g_sdf_count) sdf_flush();
    if (g_quad_count && g_quad_srv != srv) quad_flush();
    g_quad_srv = srv;
    if (g_quad_count == QUAD_BATCH_CAP) quad_flush();
    g_quad_batch[g_quad_count++] = (D3DQuadInst){ x0, y0, x1, y1, u0, v0, u1, v1, ctop, cbot };
}

static ID3D11ShaderResourceView *d3d_image_srv(u32 image_id) {
    if (!g_img_provider || image_id == 0 || !g_dev) return NULL;
    for (u32 i = 0; i < WIN_IMG_CACHE_MAX; ++i) {
        if (g_img_cache[i].id == image_id && g_img_cache[i].srv) return g_img_cache[i].srv;
    }
    i32 w = 0;
    i32 h = 0;
    i32 stride = 0;
    const u8 *pixels = g_img_provider(image_id, &w, &h, &stride);
    if (!pixels || w <= 0 || h <= 0 || stride <= 0) return NULL;
    u32 slot = g_img_cache_next % WIN_IMG_CACHE_MAX;
    g_img_cache_next++;
    if (g_img_cache[slot].srv) {
        ID3D11ShaderResourceView_Release(g_img_cache[slot].srv);
        g_img_cache[slot].srv = NULL;
    }
    if (g_img_cache[slot].tex) {
        ID3D11Texture2D_Release(g_img_cache[slot].tex);
        g_img_cache[slot].tex = NULL;
    }
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init;
    memset(&init, 0, sizeof(init));
    init.pSysMem = pixels;
    init.SysMemPitch = (UINT)stride;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, &init, &g_img_cache[slot].tex)) ||
        !g_img_cache[slot].tex) {
        g_img_cache[slot].tex = NULL;
        return NULL;
    }
    if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_img_cache[slot].tex,
                                                     NULL, &g_img_cache[slot].srv))) {
        ID3D11Texture2D_Release(g_img_cache[slot].tex);
        g_img_cache[slot].tex = NULL;
        return NULL;
    }
    g_img_cache[slot].id = image_id;
    return g_img_cache[slot].srv;
}

static void d3d_draw_image(const DrawCmd *cmd) {
    if (!cmd || cmd->u.image.image_id == 0) return;
    ID3D11ShaderResourceView *srv = d3d_image_srv(cmd->u.image.image_id);
    if (!srv) return;
    float s = g_dpi_scale;
    float x0 = floorf((float)cmd->u.image.rect.x * s + 0.5f);
    float y0 = floorf((float)cmd->u.image.rect.y * s + 0.5f);
    float x1 = floorf((float)(cmd->u.image.rect.x + cmd->u.image.rect.w) * s + 0.5f);
    float y1 = floorf((float)(cmd->u.image.rect.y + cmd->u.image.rect.h) * s + 0.5f);
    if (x1 <= x0 || y1 <= y0) return;
    if (g_quad_count) quad_flush();
    d3d_push_quad(srv, x0, y0, x1, y1, cmd->u.image.u0, cmd->u.image.v0,
                  cmd->u.image.u1, cmd->u.image.v1, cmd->u.image.tint, cmd->u.image.tint);
    g_quad_image_mode = 1;
}

static void d3d_draw_rect_grad(float x, float y, float w, float h, DrawColor top, DrawColor bot) {
    if ((top.a == 0 && bot.a == 0) || w <= 0.0f || h <= 0.0f) return;
    float s = g_dpi_scale;
    float x0 = floorf(x * s + 0.5f);
    float y0 = floorf(y * s + 0.5f);
    float x1 = floorf((x + w) * s + 0.5f);
    float y1 = floorf((y + h) * s + 0.5f);
    if (x1 <= x0) x1 = x0 + 1.0f;
    if (y1 <= y0) y1 = y0 + 1.0f;
    d3d_push_quad(g_white_srv, x0, y0, x1, y1, 0.0f, 0.0f, 1.0f, 1.0f, top, bot);
}

static void d3d_draw_rect(float x, float y, float w, float h, DrawColor c) {
    if (c.a == 0 || w <= 0.0f || h <= 0.0f) return;
    d3d_draw_rect_grad(x, y, w, h, c, c);
}

static int sdf_is_flat_vgrad(const DrawSDFRect *r) {
    return sw_canvas__sdf_is_flat_vgrad(r);
}

static void d3d_draw_ui_icon(i32 icon_id, DrawRect r, DrawColor c) {
    if (!g_icon_srv || icon_id <= UI_ICON_NONE || icon_id >= ICON_ATLAS_SLOTS ||
        g_icon_atlas_w <= 0 || r.w <= 0 || r.h <= 0) return;
    int pitch = g_icon_cell_px + ICON_PAD_PX * 2;
    int col = icon_id % ICON_ATLAS_COLS;
    int row = icon_id / ICON_ATLAS_COLS;
    int ox = col * pitch + ICON_PAD_PX;
    int oy = row * pitch + ICON_PAD_PX;
    float u0 = (float)ox / (float)g_icon_atlas_w;
    float v0 = (float)oy / (float)g_icon_atlas_h;
    float u1 = (float)(ox + g_icon_cell_px) / (float)g_icon_atlas_w;
    float v1 = (float)(oy + g_icon_cell_px) / (float)g_icon_atlas_h;
    float cx = ((float)r.x + (float)r.w * 0.5f) * g_dpi_scale;
    float cy = ((float)r.y + (float)r.h * 0.5f) * g_dpi_scale;
    float x0 = floorf(cx - (float)g_icon_cell_px * 0.5f + 0.5f);
    float y0 = floorf(cy - (float)g_icon_cell_px * 0.5f + 0.5f);
    float x1 = x0 + (float)g_icon_cell_px;
    float y1 = y0 + (float)g_icon_cell_px;
    d3d_push_quad(g_icon_srv, x0, y0, x1, y1, u0, v0, u1, v1, c, c);
}

static void d3d_draw_text(i32 font_tag, float x, float y, float font_px, const char *str, DrawColor c) {
    if (!str || !*str) return;
    int fk = font_face_kind(font_tag);
    FontFace *ff = &g_faces[fk];
    if (!ff->info_ok) return;
    u32 px_int = font_phys_px(font_tag, font_px);
    const FontSizeMetric *fm = font_get_metric(fk, px_int);
    if (!fm) return;
    const unsigned char *s = (const unsigned char *)str;
    const unsigned char *end = s + strlen(str);
    /* Pre-rasterize all glyphs for this string into the single shared atlas (retrying once if recycled). */
    for (int pass = 0; pass < 2; ++pass) {
        u32 gen0 = g_atlas.reset_gen;
        for (const unsigned char *p = s; p < end && *p; ) {
            u32 cp = utf8_next_cp(&p, end);
            if (cp >= 32) font_get_glyph(fk, px_int, cp, 1);
        }
        if (g_atlas.reset_gen == gen0) break;
    }
    if (g_atlas.dirty || !g_atlas.srv) {
        if (g_quad_count && g_quad_srv == g_atlas.srv) quad_flush();
        font_atlas_upload_if_dirty();
    }
    if (!g_atlas.srv) return;
    float pen_x = floorf(x * g_dpi_scale + 0.5f);
    float base_y = floorf(y * g_dpi_scale + 0.5f) + fm->ascent;
    int prev_gid = 0;
    int prev_face = -2;
    for (const unsigned char *p = s; p < end && *p; ) {
        u32 cp = utf8_next_cp(&p, end);
        if (cp < 32) continue;
        const BakedGlyph *g = font_get_glyph(fk, px_int, cp, 1);
        if (!g) continue;
        if (!ff->is_mono && prev_gid && g->glyph_index && g->face_idx == -1 && prev_face == -1) {
            pen_x += (float)stbtt_GetGlyphKernAdvance(&ff->info, prev_gid, g->glyph_index) * fm->scale;
        }
        if (g->x1 > g->x0 && g->y1 > g->y0) {
            float gx = floorf(pen_x + 0.5f);
            d3d_push_quad(g_atlas.srv,
                          gx + g->x0, base_y + g->y0, gx + g->x1, base_y + g->y1,
                          g->s0, g->t0, g->s1, g->t1, c, c);
        }
        pen_x += g->xadvance;
        prev_gid = g->glyph_index;
        prev_face = g->face_idx;
    }
}

float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len) {
    if (!text || len <= 0) return 0.0f;
    int fk = font_face_kind(font_tag);
    FontFace *ff = &g_faces[fk];
    float px_logical = font_px * font_tag_scale(font_tag);
    if (!ff->info_ok) return (float)len * (px_logical * 0.55f);
    u32 px_int = font_phys_px(font_tag, font_px);
    const FontSizeMetric *fm = font_get_metric(fk, px_int);
    if (!fm) return (float)len * (px_logical * 0.55f);
    /* Pure CPU measurement: ZERO bitmap rasterization, ZERO D3D11/UpdateSubresource calls! */
    float w = 0.0f;
    int prev_gid = 0;
    int prev_face = -2;
    const unsigned char *p = (const unsigned char *)text;
    const unsigned char *end = p + len;
    while (p < end && *p) {
        u32 cp = utf8_next_cp(&p, end);
        if (cp < 32) continue;
        const BakedGlyph *g = font_get_glyph(fk, px_int, cp, 0);
        if (!g) continue;
        if (!ff->is_mono && prev_gid && g->glyph_index && g->face_idx == -1 && prev_face == -1) {
            w += (float)stbtt_GetGlyphKernAdvance(&ff->info, prev_gid, g->glyph_index) * fm->scale;
        }
        w += g->xadvance;
        prev_gid = g->glyph_index;
        prev_face = g->face_idx;
    }
    return w / g_dpi_scale;
}

static void d3d_set_scissor_phys(int x0, int y0, int x1, int y1) {
    D3D11_RECT rc;
    rc.left   = Clamp(0, x0, g_phys_w);
    rc.top    = Clamp(0, y0, g_phys_h);
    rc.right  = Clamp(rc.left, x1, g_phys_w);
    rc.bottom = Clamp(rc.top,  y1, g_phys_h);
    ID3D11DeviceContext_RSSetScissorRects(g_ctx, 1, &rc);
}

static void d3d_set_scissor(int x, int y, int w, int h) {
    int x0 = (int)floorf((float)x * g_dpi_scale + 0.5f);
    int y0 = (int)floorf((float)y * g_dpi_scale + 0.5f);
    int x1 = (int)floorf((float)(x + w) * g_dpi_scale + 0.5f);
    int y1 = (int)floorf((float)(y + h) * g_dpi_scale + 0.5f);
    d3d_set_scissor_phys(x0, y0, x1, y1);
}

static void begin_frame(int win_w, int win_h) {
    int pw = g_phys_w > 0 ? g_phys_w : Max(1, (int)floorf((float)win_w * g_dpi_scale + 0.5f));
    int ph = g_phys_h > 0 ? g_phys_h : Max(1, (int)floorf((float)win_h * g_dpi_scale + 0.5f));
    g_phys_w = pw;
    g_phys_h = ph;
    d3d_ensure_size(pw, ph);
    if (!g_rtv || !g_ctx) return;

    D3D11_MAPPED_SUBRESOURCE mr;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &mr))) {
        D3DCBData *cb = (D3DCBData *)mr.pData;
        cb->inv_w = 1.0f / (float)Max(1, pw);
        cb->inv_h = 1.0f / (float)Max(1, ph);
        cb->pad0 = cb->pad1 = 0.0f;
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cbuf, 0);
    }

    D3D11_VIEWPORT vp;
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width    = (float)pw;
    vp.Height   = (float)ph;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    const UITheme *th = ui_theme();
    float clear_col[4] = {
        (float)th->canvas_bg.r / 255.0f,
        (float)th->canvas_bg.g / 255.0f,
        (float)th->canvas_bg.b / 255.0f,
        1.0f
    };
    float blend_f[4]   = { 0.0f, 0.0f, 0.0f, 0.0f };

    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &g_rtv, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(g_ctx, g_rtv, clear_col);
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rast);
    ID3D11DeviceContext_OMSetBlendState(g_ctx, g_blend, blend_f, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_depth_off, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g_ctx, 0, 1, &g_cbuf);
    d3d_set_scissor_phys(0, 0, pw, ph);
}

static void render_draw_stream(const DrawStream *ds, int win_w, int win_h, float font_px) {
    begin_frame(win_w, win_h);
    if (!ds || !g_rtv) return;
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        if (cmd->type == DRAW_CMD_CLIP) render_flush_all();
        switch (cmd->type) {
            case DRAW_CMD_SDF:
                if (sdf_is_flat_vgrad(&cmd->u.sdf.rect)) {
                    const DrawSDFRect *r = &cmd->u.sdf.rect;
                    d3d_draw_rect_grad(r->x, r->y, r->w, r->h, r->colors[0], r->colors[2]);
                } else {
                    d3d_push_sdf(cmd->u.sdf.rect);
                }
                break;
            case DRAW_CMD_CLIP: {
                DrawRect r = cmd->u.clip.rect;
                if (r.w >= DRAW_STREAM_UNCLIPPED || r.h >= DRAW_STREAM_UNCLIPPED) {
                    d3d_set_scissor_phys(0, 0, g_phys_w, g_phys_h);
                } else {
                    d3d_set_scissor(r.x, r.y, r.w, r.h);
                }
                break;
            }
            case DRAW_CMD_RECT: {
                DrawRect r = cmd->u.rect.rect;
                d3d_draw_rect((float)r.x, (float)r.y, (float)r.w, (float)r.h, cmd->u.rect.color);
                break;
            }
            case DRAW_CMD_TEXT: {
                float px = cmd->u.text.font_px > 0.0f ? cmd->u.text.font_px : font_px;
                d3d_draw_text(cmd->u.text.font_tag, (float)cmd->u.text.pos.x, (float)cmd->u.text.pos.y,
                              px, draw_stream_text_str(ds, cmd), cmd->u.text.color);
                break;
            }
            case DRAW_CMD_ICON: {
                if (cmd->u.icon.id > UI_ICON_NONE) {
                    d3d_draw_ui_icon(cmd->u.icon.id, cmd->u.icon.rect, cmd->u.icon.color);
                }
                break;
            }
            case DRAW_CMD_IMAGE:
                d3d_draw_image(cmd);
                break;
        }
    }
    render_flush_all();
    d3d_set_scissor_phys(0, 0, g_phys_w, g_phys_h);
}

static void render_tooltip(const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    if (!out || !out->tooltip_text || !out->tooltip_text[0]) return;
    if (g_sw_mode ? !g_sw_pixels : !g_rtv) return;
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
    const UITheme *th = ui_theme_preset((UIThemeId)Clamp(0, out->tooltip_theme_id, UI_THEME_COUNT - 1));
    DrawColor shadow = draw_color(0, 0, 0, th->is_light ? 44 : 128);
    DrawColor fill   = draw_color(th->popup_bg.r, th->popup_bg.g, th->popup_bg.b, 248);
    DrawColor border = th->popup_border;
    DrawSDFRect r_sh = {
        x - 2.0f, y + 3.0f, bw + 4.0f, bh + 4.0f,
        {shadow, shadow, shadow, shadow}, {5.0f, 5.0f, 5.0f, 5.0f}, 0.0f, 6.0f
    };
    DrawSDFRect r_bg = {
        x, y, bw, bh,
        {fill, fill, fill, fill}, {3.5f, 3.5f, 3.5f, 3.5f}, 0.0f, 0.75f
    };
    DrawSDFRect r_bd = {
        x, y, bw, bh,
        {border, border, border, border}, {3.5f, 3.5f, 3.5f, 3.5f}, 1.0f, 0.65f
    };
    if (g_sw_mode) {
        sw_canvas_draw_sdf(&g_sw_canvas, &r_sh);
        sw_canvas_draw_sdf(&g_sw_canvas, &r_bg);
        sw_canvas_draw_sdf(&g_sw_canvas, &r_bd);
    } else {
        d3d_push_sdf(r_sh);
        d3d_push_sdf(r_bg);
        d3d_push_sdf(r_bd);
    }
    for (int i = 0; i < line_count; ++i) {
        if (lens[i] <= 0) continue;
        char buf[256];
        int copy_n = lens[i] < (int)sizeof(buf) - 1 ? lens[i] : (int)sizeof(buf) - 1;
        memcpy(buf, lines[i], (usize)copy_n);
        buf[copy_n] = '\0';
        DrawColor tc = i == 0 ? th->text : th->text_muted;
        if (g_sw_mode) {
            sw_draw_text(2, x + pad_x, y + pad_y + (float)i * line_h, sz, buf, tc);
        } else {
            d3d_draw_text(2, x + pad_x, y + pad_y + (float)i * line_h, sz, buf, tc);
        }
    }
    if (!g_sw_mode) render_flush_all();
}

static void sw_render_frame(const DrawStream *ds, const FrameOutput *out, Vec2 mp,
                            int win_w, int win_h, float font_px) {
    int pw = g_phys_w > 0 ? g_phys_w : Max(1, (int)floorf((float)win_w * g_dpi_scale + 0.5f));
    int ph = g_phys_h > 0 ? g_phys_h : Max(1, (int)floorf((float)win_h * g_dpi_scale + 0.5f));
    g_phys_w = pw;
    g_phys_h = ph;
    if (!sw_ensure_dib(pw, ph)) return;
    sw_rebuild_icon_atlas();
    sw_canvas_reset_clip(&g_sw_canvas);
    sw_canvas_clear(&g_sw_canvas, ui_theme()->canvas_bg);
    if (ds) {
        for (u32 i = 0; i < ds->cmd_count; ++i) {
            const DrawCmd *cmd = &ds->cmds[i];
            switch (cmd->type) {
                case DRAW_CMD_SDF:
                    sw_canvas_draw_sdf(&g_sw_canvas, &cmd->u.sdf.rect);
                    break;
                case DRAW_CMD_CLIP:
                    sw_canvas_set_clip(&g_sw_canvas, cmd->u.clip.rect);
                    break;
                case DRAW_CMD_RECT: {
                    DrawRect r = cmd->u.rect.rect;
                    sw_canvas_draw_rect(&g_sw_canvas, (f32)r.x, (f32)r.y, (f32)r.w, (f32)r.h, cmd->u.rect.color);
                    break;
                }
                case DRAW_CMD_TEXT: {
                    float px = cmd->u.text.font_px > 0.0f ? cmd->u.text.font_px : font_px;
                    sw_draw_text(cmd->u.text.font_tag, (float)cmd->u.text.pos.x, (float)cmd->u.text.pos.y,
                                 px, draw_stream_text_str(ds, cmd), cmd->u.text.color);
                    break;
                }
                case DRAW_CMD_ICON: {
                    if (cmd->u.icon.id > UI_ICON_NONE) {
                        sw_canvas_draw_icon_atlas(&g_sw_canvas, g_icon_cpu_r8, g_icon_cpu_w, g_icon_cpu_h,
                                                  g_icon_cpu_cell_px, ICON_PAD_PX, ICON_ATLAS_COLS, ICON_ATLAS_SLOTS,
                                                  cmd->u.icon.id, cmd->u.icon.rect, cmd->u.icon.color);
                    }
                    break;
                }
                case DRAW_CMD_IMAGE: {
                    if (!g_img_provider || cmd->u.image.image_id == 0) break;
                    i32 iw = 0, ih = 0, istride = 0;
                    const u8 *ip = g_img_provider(cmd->u.image.image_id, &iw, &ih, &istride);
                    if (ip && iw > 0 && ih > 0) {
                        sw_canvas_draw_rgba(&g_sw_canvas, ip, iw, ih, istride,
                                            (f32)cmd->u.image.rect.x, (f32)cmd->u.image.rect.y,
                                            (f32)cmd->u.image.rect.w, (f32)cmd->u.image.rect.h,
                                            cmd->u.image.tint);
                    }
                    break;
                }
            }
        }
    }
    sw_canvas_reset_clip(&g_sw_canvas);
    render_tooltip(out, mp, win_w, win_h);
    HDC dst_dc = GetDC(g_hwnd);
    if (dst_dc) {
        sw_blit_to_dc(dst_dc);
        ReleaseDC(g_hwnd, dst_dc);
    }
}

/* ---- Win32 Clipboard, Cursor & Window Title ---- */
void backend_set_image_provider(BackendImageFn fn) {
    g_img_provider = fn;
}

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
            if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
                GlobalFree(hmem);
            }
        } else {
            GlobalFree(hmem);
        }
    }
    CloseClipboard();
}

static usize win_utf8_prefix(const unsigned char *text, usize len, usize room) {
    if (len <= room) return len;
    while (room && (text[room] & 0xc0) == 0x80) --room;
    return room;
}

static void win_paste_clipboard(void) {
    if (!OpenClipboard(g_hwnd)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t *ws = (const wchar_t *)GlobalLock(h);
        if (ws) {
            int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
            if (n > 1) {
                char stack_buf[HOST_TEXT_INPUT_MAX + 64];
                char *buf = stack_buf;
                int cap = (int)sizeof(stack_buf);
                char *heap_buf = NULL;
                if (n > cap) {
                    int alloc_n = Min(n, 4096);
                    heap_buf = (char *)malloc((usize)alloc_n);
                    if (heap_buf) {
                        buf = heap_buf;
                        cap = alloc_n;
                    }
                }
                int written = WideCharToMultiByte(CP_UTF8, 0, ws, -1, buf, cap, NULL, NULL);
                if (written <= 0 && heap_buf) {
                    /* Source exceeded 4096 UTF-8 bytes; convert first 1024 wchar_t code units safely. */
                    written = WideCharToMultiByte(CP_UTF8, 0, ws, 1024, buf, cap - 1, NULL, NULL);
                    if (written > 0) {
                        buf[written] = '\0';
                        written++;
                    }
                }
                if (written > 1) {
                    /* Strip CR/LF so single-line clipboard paths paste cleanly without wasting room. */
                    usize clean_len = 0;
                    for (int i = 0; i < written - 1; ++i) {
                        unsigned char c = (unsigned char)buf[i];
                        if (c == '\r' || c == '\n') continue;
                        buf[clean_len++] = (char)c;
                    }
                    u32 room = (u32)HOST_TEXT_INPUT_MAX - Min(g_rt.in.pending_text_len, (u32)HOST_TEXT_INPUT_MAX);
                    usize cp = win_utf8_prefix((const unsigned char *)buf, clean_len, (usize)room);
                    if (cp > 0) {
                        memcpy(g_rt.in.pending_text + g_rt.in.pending_text_len, buf, cp);
                        g_rt.in.pending_text_len += (u32)cp;
                        g_rt.force_redraw = 1;
                    }
                }
                if (heap_buf) free(heap_buf);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

static void win_sync_titlebar_theme(HWND hwnd, b32 is_dark) {
    i32 want = is_dark ? 1 : 0;
    if (!hwnd || g_dwm_dark_applied == want) return;
    if (!g_dwm_mod) {
        g_dwm_mod = LoadLibraryW(L"dwmapi.dll");
        if (g_dwm_mod) {
            g_dwm_set_attr = (PFN_DwmSetWindowAttribute)(void *)GetProcAddress(g_dwm_mod, "DwmSetWindowAttribute");
        }
    }
    if (g_dwm_set_attr) {
        BOOL dark = want ? TRUE : FALSE;
        /* Win10 2004+/Win11 uses attr 20; Win10 1809-1909 uses attr 19. */
        HRESULT hr = g_dwm_set_attr(hwnd, 20, &dark, (DWORD)sizeof(dark));
        if (FAILED(hr)) {
            g_dwm_set_attr(hwnd, 19, &dark, (DWORD)sizeof(dark));
        }
    }
    i32 prev = g_dwm_dark_applied;
    g_dwm_dark_applied = want;
    if (prev != -1 && g_win_shown) {
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
}

static void win_reveal_if_pending(void) {
    if (!g_win_pending_show || !g_hwnd) return;
    g_win_pending_show = 0;
    ShowWindow(g_hwnd, g_win_pending_maximize ? SW_SHOWMAXIMIZED : SW_SHOW);
    g_win_pending_maximize = 0;
    UpdateWindow(g_hwnd);
    g_win_shown = 1;
}

static void win_invoke_live_repaint(void) {
    if (!g_live_repaint_fn || g_in_live_repaint || g_headless || !g_hwnd || IsIconic(g_hwnd)) return;
    g_in_live_repaint = 1;
    g_live_repaint_fn(g_live_repaint_ctx);
    g_in_live_repaint = 0;
}

void backend_set_live_repaint(void (*fn)(void *ctx), void *ctx) {
    g_live_repaint_fn = fn;
    g_live_repaint_ctx = ctx;
}

void backend_activate_window(void) {
    if (g_headless || !g_hwnd) return;
    b32 show_max = g_win_pending_maximize;
    g_win_pending_show = 0;
    g_win_pending_maximize = 0;
    if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    else ShowWindow(g_hwnd, show_max ? SW_SHOWMAXIMIZED : SW_SHOW);
    g_win_shown = 1;
    BringWindowToTop(g_hwnd);
    SetForegroundWindow(g_hwnd);
}

void backend_set_window_title(const char *title) {
    if (g_headless || !g_hwnd || !title || !title[0]) return;
    usize nbytes = win_utf8_prefix((const unsigned char *)title, strlen(title), sizeof(g_last_title) - 1);
    if (strlen(g_last_title) == nbytes && memcmp(g_last_title, title, nbytes) == 0) return;
    memcpy(g_last_title, title, nbytes);
    g_last_title[nbytes] = '\0';
    wchar_t wbuf[256];
    int n = MultiByteToWideChar(CP_UTF8, 0, g_last_title, -1, wbuf, (int)ArrayCount(wbuf));
    if (n > 0) SetWindowTextW(g_hwnd, wbuf);
}

void backend_set_cursor(i32 cursor) {
    if (cursor < UI_CURSOR_DEFAULT || cursor >= UI_CURSOR_COUNT) cursor = UI_CURSOR_DEFAULT;
    g_cur_cursor = cursor;
    if (!g_headless && g_win_cursors[cursor]) {
        SetCursor(g_win_cursors[cursor]);
    }
}

static HICON win_create_hicon_argb(const u32 *argb, i32 w, i32 h) {
    if (!argb || w <= 0 || h <= 0 || w > 512 || h > 512) return NULL;
    BITMAPV5HEADER bi;
    memset(&bi, 0, sizeof(bi));
    bi.bV5Size        = sizeof(bi);
    bi.bV5Width       = w;
    bi.bV5Height      = -h; /* top-down */
    bi.bV5Planes      = 1;
    bi.bV5BitCount    = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask     = 0x00FF0000u;
    bi.bV5GreenMask   = 0x0000FF00u;
    bi.bV5BlueMask    = 0x000000FFu;
    bi.bV5AlphaMask   = 0xFF000000u;
    void *bits = NULL;
    HBITMAP h_color = CreateDIBSection(NULL, (const BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!h_color || !bits) {
        if (h_color) DeleteObject(h_color);
        return NULL;
    }
    memcpy(bits, argb, (usize)w * (usize)h * sizeof(u32));
    usize mask_row_bytes = (((usize)w + 15u) / 16u) * 2u;
    usize mask_bytes = mask_row_bytes * (usize)h;
    u8 mask_stack[512];
    void *mask_bits = mask_stack;
    b32 mask_heap = 0;
    if (mask_bytes <= sizeof(mask_stack)) {
        memset(mask_stack, 0, mask_bytes);
    } else {
        mask_bits = calloc(1, mask_bytes);
        mask_heap = (mask_bits != NULL);
    }
    HBITMAP h_mask = mask_bits ? CreateBitmap(w, h, 1, 1, mask_bits) : NULL;
    if (mask_heap) free(mask_bits);
    if (!h_mask) {
        DeleteObject(h_color);
        return NULL;
    }
    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmColor = h_color;
    ii.hbmMask = h_mask;
    HICON hico = CreateIconIndirect(&ii);
    DeleteObject(h_color);
    if (h_mask) DeleteObject(h_mask);
    return hico;
}

void backend_set_window_icon(const u32 *argb, i32 w, i32 h) {
    if (g_headless || !g_hwnd || g_has_rc_icon) return;
    HICON hico = win_create_hicon_argb(argb, w, h);
    if (!hico) return;
    SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)hico);
    SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hico);
    if (g_custom_icon) DestroyIcon(g_custom_icon);
    g_custom_icon = hico;
}

/* ---- Windows Taskbar Thumbnail Preview Controls (Prev / Play-Pause / Next) ---- */
static HICON win_create_sdf_hicon(i32 icon_id, int sz) {
    if (sz < 16) sz = 16;
    if (sz > 64) sz = 64;
    u32 px[64 * 64];
    const float design_span = (float)ICON_DESIGN_PX;
    for (int y = 0; y < sz; ++y) {
        for (int x = 0; x < sz; ++x) {
            float sum = 0.0f;
            for (int sy = 0; sy < 8; ++sy) {
                float fy = (((float)y + ((float)sy + 0.5f) * 0.125f) / (float)sz - 0.5f) * design_span;
                for (int sx = 0; sx < 8; ++sx) {
                    float fx = (((float)x + ((float)sx + 0.5f) * 0.125f) / (float)sz - 0.5f) * design_span;
                    sum += icon_sample_media(icon_id, fx, fy);
                }
            }
            float cov = Clamp(0.0f, sum * (1.0f / 64.0f), 1.0f);
            u32 a = (u32)floorf(cov * 255.0f + 0.5f);
            /* Crisp light foreground with premultiplied alpha for dark taskbar thumbnail bar. */
            u32 r = (244u * a + 127u) / 255u;
            u32 g = (248u * a + 127u) / 255u;
            u32 b = (252u * a + 127u) / 255u;
            px[y * sz + x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    return win_create_hicon_argb(px, sz, sz);
}

static void win_taskbar_destroy_icons(void) {
    for (int i = 0; i < 4; ++i) {
        if (g_tb_icons[i]) {
            DestroyIcon(g_tb_icons[i]);
            g_tb_icons[i] = NULL;
        }
    }
    g_tb_icon_px = 0;
}

static void win_taskbar_rebuild_icons(void) {
    int sz = Max(16, (int)floorf(16.0f * g_dpi_scale + 0.5f));
    if (g_tb_icon_px == sz && g_tb_icons[0]) return;
    win_taskbar_destroy_icons();
    g_tb_icons[0] = win_create_sdf_hicon(UI_ICON_SKIP_PREV, sz);
    g_tb_icons[1] = win_create_sdf_hicon(UI_ICON_PLAY, sz);
    g_tb_icons[2] = win_create_sdf_hicon(UI_ICON_PAUSE, sz);
    g_tb_icons[3] = win_create_sdf_hicon(UI_ICON_SKIP_NEXT, sz);
    g_tb_icon_px = sz;
    g_taskbar_synced_flags = 0xFFFFFFFFu;
}

static void win_taskbar_release(void) {
    if (g_taskbar) {
        ITaskbarList3_Release(g_taskbar);
        g_taskbar = NULL;
    }
    g_taskbar_added = 0;
    g_taskbar_synced_flags = 0xFFFFFFFFu;
    win_taskbar_destroy_icons();
}

static void win_taskbar_init(HWND hwnd) {
    if (g_headless || !hwnd) return;
    if (g_taskbar) {
        ITaskbarList3_Release(g_taskbar);
        g_taskbar = NULL;
    }
    g_taskbar_added = 0;
    g_taskbar_synced_flags = 0xFFFFFFFFu;
    ITaskbarList3 *tb = NULL;
    HRESULT hr = CoCreateInstance(&FASTC_CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER,
                                  &FASTC_IID_ITaskbarList3, (void **)&tb);
    if (SUCCEEDED(hr) && tb) {
        if (SUCCEEDED(ITaskbarList3_HrInit(tb))) {
            g_taskbar = tb;
            win_taskbar_rebuild_icons();
        } else {
            ITaskbarList3_Release(tb);
        }
    }
}

static void win_taskbar_sync(HWND hwnd, u32 media_flags) {
    g_last_media_flags = media_flags;
    if (g_headless || !hwnd || !g_taskbar) return;
    if (!(media_flags & WINDOW_MEDIA_ENABLED)) return;
    if (g_taskbar_added && media_flags == g_taskbar_synced_flags) return;
    win_taskbar_rebuild_icons();

    int playing = (media_flags & WINDOW_MEDIA_PLAYING) != 0;
    int can_nav = (media_flags & WINDOW_MEDIA_CAN_NAV) != 0;
    THUMBBUTTON btns[3];
    memset(btns, 0, sizeof(btns));

    btns[0].dwMask  = THB_ICON | THB_TOOLTIP | THB_FLAGS;
    btns[0].iId     = TB_BTN_PREV;
    btns[0].hIcon   = g_tb_icons[0];
    btns[0].dwFlags = can_nav ? THBF_ENABLED : THBF_DISABLED;
    lstrcpynW(btns[0].szTip, L"Previous", 260);

    btns[1].dwMask  = THB_ICON | THB_TOOLTIP | THB_FLAGS;
    btns[1].iId     = TB_BTN_PLAY;
    btns[1].hIcon   = playing ? g_tb_icons[2] : g_tb_icons[1];
    btns[1].dwFlags = THBF_ENABLED;
    lstrcpynW(btns[1].szTip, playing ? L"Pause" : L"Play", 260);

    btns[2].dwMask  = THB_ICON | THB_TOOLTIP | THB_FLAGS;
    btns[2].iId     = TB_BTN_NEXT;
    btns[2].hIcon   = g_tb_icons[3];
    btns[2].dwFlags = can_nav ? THBF_ENABLED : THBF_DISABLED;
    lstrcpynW(btns[2].szTip, L"Next", 260);

    HRESULT hr;
    if (!g_taskbar_added) {
        hr = ITaskbarList3_ThumbBarAddButtons(g_taskbar, hwnd, 3, btns);
        if (SUCCEEDED(hr)) {
            g_taskbar_added = 1;
            g_taskbar_synced_flags = media_flags;
        }
    } else {
        hr = ITaskbarList3_ThumbBarUpdateButtons(g_taskbar, hwnd, 3, btns);
        if (SUCCEEDED(hr)) {
            g_taskbar_synced_flags = media_flags;
        }
    }
}

void backend_sync_window(const FrameOutput *out) {
    if (g_headless || !out) return;
    if (out->window_title && out->window_title[0]) backend_set_window_title(out->window_title);
    win_taskbar_sync(g_hwnd, out->media_flags);
}

/* ---- Win32 Input Translation ---- */
static int vk_to_keycode(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return (int)('a' + (vk - 'A'));
    if (vk >= '0' && vk <= '9') return (int)('0' + (vk - '0'));
    switch (vk) {
        case VK_LEFT:       return KEY_LEFT;
        case VK_RIGHT:      return KEY_RIGHT;
        case VK_UP:         return KEY_UP;
        case VK_DOWN:       return KEY_DOWN;
        case VK_PRIOR:      return KEY_PAGEUP;
        case VK_NEXT:       return KEY_PAGEDOWN;
        case VK_HOME:       return KEY_HOME;
        case VK_END:        return KEY_END;
        case VK_RETURN:     return KEY_ENTER;
        case VK_TAB:        return KEY_TAB;
        case VK_ESCAPE:     return KEY_ESCAPE;
        case VK_BACK:       return KEY_BACKSPACE;
        case VK_DELETE:     return KEY_DELETE;
        case VK_SPACE:      return KEY_SPACE;
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL:   return KEY_CTRL;
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:     return KEY_SHIFT;
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:      return KEY_ALT;
        case VK_OEM_PLUS:
        case VK_ADD:        return '=';
        case VK_OEM_MINUS:
        case VK_SUBTRACT:   return '-';
        case VK_OEM_COMMA:  return ',';
        case VK_OEM_PERIOD: return '.';
        case VK_OEM_2:      return '/';
        case VK_F1:         return KEY_F1;
        case VK_MEDIA_PREV_TRACK: return KEY_MEDIA_PREV;
        case VK_MEDIA_PLAY_PAUSE: return KEY_MEDIA_PLAY_PAUSE;
        case VK_MEDIA_NEXT_TRACK: return KEY_MEDIA_NEXT;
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
    } else {
        buf[0] = (unsigned char)(0xF0 | (cp >> 18));
        buf[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    u32 room = (u32)HOST_TEXT_INPUT_MAX - Min(g_rt.in.pending_text_len, (u32)HOST_TEXT_INPUT_MAX);
    if (n <= room) {
        memcpy(g_rt.in.pending_text + g_rt.in.pending_text_len, buf, n);
        g_rt.in.pending_text_len += n;
    }
}

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_IME_STARTCOMPOSITION
#define WM_IME_STARTCOMPOSITION 0x010D
#endif
#ifndef WM_IME_COMPOSITION
#define WM_IME_COMPOSITION 0x010F
#endif
#ifndef CFS_POINT
#define CFS_POINT 0x0002
#endif
#ifndef CFS_FORCE_POSITION
#define CFS_FORCE_POSITION 0x0020
#endif
#ifndef CFS_CANDIDATEPOS
#define CFS_CANDIDATEPOS 0x0040
#endif
#ifndef CFS_EXCLUDE
#define CFS_EXCLUDE 0x0080
#endif

typedef HANDLE FASTC_HIMC;
typedef struct {
    DWORD dwStyle;
    POINT ptCurrentPos;
    RECT  rcArea;
} FASTC_COMPOSITIONFORM;
typedef struct {
    DWORD dwIndex;
    DWORD dwStyle;
    POINT ptCurrentPos;
    RECT  rcArea;
} FASTC_CANDIDATEFORM;
typedef FASTC_HIMC (WINAPI *PFN_ImmGetContext)(HWND);
typedef BOOL (WINAPI *PFN_ImmSetCompositionWindow)(FASTC_HIMC, FASTC_COMPOSITIONFORM *);
typedef BOOL (WINAPI *PFN_ImmSetCandidateWindow)(FASTC_HIMC, FASTC_CANDIDATEFORM *);
typedef BOOL (WINAPI *PFN_ImmSetCompositionFontW)(FASTC_HIMC, LOGFONTW *);
typedef BOOL (WINAPI *PFN_ImmReleaseContext)(HWND, FASTC_HIMC);

static b32 g_ime_active = 0;
static i32 g_ime_x = 0;
static i32 g_ime_y = 0;
static i32 g_ime_h = 18;
static i32 g_ime_last_px = -1;
static i32 g_ime_last_py = -1;
static i32 g_ime_last_ph = -1;

static void win_position_ime_window(HWND hwnd) {
    static b32 s_imm_tried = 0;
    static PFN_ImmGetContext s_get_ctx = NULL;
    static PFN_ImmSetCompositionWindow s_set_comp = NULL;
    static PFN_ImmSetCandidateWindow s_set_cand = NULL;
    static PFN_ImmSetCompositionFontW s_set_font = NULL;
    static PFN_ImmReleaseContext s_rel_ctx = NULL;
    if (!hwnd) return;
    if (!s_imm_tried) {
        s_imm_tried = 1;
        g_imm_mod = LoadLibraryW(L"imm32.dll");
        if (g_imm_mod) {
            s_get_ctx = (PFN_ImmGetContext)(void *)GetProcAddress(g_imm_mod, "ImmGetContext");
            s_set_comp = (PFN_ImmSetCompositionWindow)(void *)GetProcAddress(g_imm_mod, "ImmSetCompositionWindow");
            s_set_cand = (PFN_ImmSetCandidateWindow)(void *)GetProcAddress(g_imm_mod, "ImmSetCandidateWindow");
            s_set_font = (PFN_ImmSetCompositionFontW)(void *)GetProcAddress(g_imm_mod, "ImmSetCompositionFontW");
            s_rel_ctx = (PFN_ImmReleaseContext)(void *)GetProcAddress(g_imm_mod, "ImmReleaseContext");
        }
    }
    if (!s_get_ctx || !s_set_comp || !s_rel_ctx) return;
    FASTC_HIMC himc = s_get_ctx(hwnd);
    if (!himc) return;
    f32 src_x = g_ime_active ? (f32)g_ime_x : g_rt.in.mouse_pos.x;
    f32 src_y = g_ime_active ? (f32)g_ime_y : g_rt.in.mouse_pos.y;
    f32 src_h = (g_ime_active && g_ime_h > 4) ? (f32)g_ime_h : 18.0f;
    int px = (int)floorf(src_x * g_dpi_scale + 0.5f);
    int py = (int)floorf(src_y * g_dpi_scale + 0.5f);
    int ph = Max(12, (int)floorf(src_h * g_dpi_scale + 0.5f));
    int max_x = g_phys_w > 16 ? g_phys_w - 16 : 0;
    int max_y = g_phys_h > 16 ? g_phys_h - 16 : 0;
    px = Clamp(0, px, max_x);
    py = Clamp(0, py, max_y);

    FASTC_COMPOSITIONFORM cf;
    memset(&cf, 0, sizeof(cf));
    cf.dwStyle = CFS_FORCE_POSITION;
    cf.ptCurrentPos.x = px;
    cf.ptCurrentPos.y = py;
    s_set_comp(himc, &cf);

    if (s_set_cand) {
        FASTC_CANDIDATEFORM cand;
        memset(&cand, 0, sizeof(cand));
        cand.dwIndex = 0u;
        cand.dwStyle = CFS_EXCLUDE;
        cand.ptCurrentPos.x = px;
        cand.ptCurrentPos.y = py + ph;
        cand.rcArea.left = px;
        cand.rcArea.top = py;
        cand.rcArea.right = px + 2;
        cand.rcArea.bottom = py + ph + 2;
        s_set_cand(himc, &cand);
    }

    if (s_set_font) {
        LOGFONTW lf;
        memset(&lf, 0, sizeof(lf));
        lf.lfHeight = -ph;
        lf.lfCharSet = DEFAULT_CHARSET;
        s_set_font(himc, &lf);
    }

    g_ime_last_px = px;
    g_ime_last_py = py;
    g_ime_last_ph = ph;
    s_rel_ctx(hwnd, himc);
}

static void win_reset_input_state(void) {
    g_rt.in.pending_mouse_up |= g_rt.in.held_mouse;
    g_rt.in.held_mouse = 0;
    g_rt.in.pending_mouse_down = 0;
    for (int i = 0; i < 4; ++i) {
        g_rt.in.pending_keys_up[i] |= g_rt.in.held_keys[i];
        g_rt.in.held_keys[i] = 0;
        g_rt.in.pending_keys_down[i] = 0;
        g_rt.in.pending_keys_repeat[i] = 0;
    }
    g_high_surrogate = 0;
    g_rt.force_redraw = 1;
}

static float win_query_dpi_scale(HWND hwnd) {
    char env_buf[32];
    if (os_env_get("FASTC_DPI_SCALE", env_buf, sizeof(env_buf)) && env_buf[0]) {
        f64 ev = 0.0;
        if (s8_parse_f64(s8_from_cstr(env_buf), &ev) && ev >= 1.0 && ev <= 4.0) {
            return (float)ev;
        }
    }
    UINT dpi = 96;
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (hwnd && u32) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        PFN_GetDpiForWindow fn = (PFN_GetDpiForWindow)(void *)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT d = fn(hwnd);
            if (d >= 72 && d <= 480) dpi = d;
        }
    }
    if (dpi == 96) {
        HDC hdc = GetDC(hwnd);
        if (hdc) {
            int dx = GetDeviceCaps(hdc, LOGPIXELSX);
            ReleaseDC(hwnd, hdc);
            if (dx >= 72 && dx <= 480) dpi = (UINT)dx;
        }
    }
    float s = (float)dpi / 96.0f;
    if (fabsf(s - 1.0f) < 0.03f) s = 1.0f;
    return Clamp(1.0f, s, 4.0f);
}

static void win_set_mouse(LPARAM lp) {
    g_rt.in.mouse_pos.x = (f32)GET_X_LPARAM(lp) / g_dpi_scale;
    g_rt.in.mouse_pos.y = (f32)GET_Y_LPARAM(lp) / g_dpi_scale;
}

static void d3d_flush_idle(void) {
    if (g_ctx) {
        ID3D11DeviceContext_ClearState(g_ctx);
        ID3D11DeviceContext_Flush(g_ctx);
    }
}

static void win_sync_window_geometry(HWND hwnd) {
    if (g_headless || !hwnd || !g_win_shown) return;
    WINDOWPLACEMENT wp;
    memset(&wp, 0, sizeof(wp));
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(hwnd, &wp)) return;
    b32 is_min = (IsIconic(hwnd) || wp.showCmd == SW_SHOWMINIMIZED) ? 1 : 0;
    b32 is_max = (IsZoomed(hwnd) || wp.showCmd == SW_SHOWMAXIMIZED) ? 1 : 0;
    WindowGeometry next = g_win_geom;
    if (is_min) {
        /* Never persist minimized state or -32000 coords; preserve pre-minimize normal
         * rect and whether unminimizing would restore to maximized. */
        next.maximized = (wp.flags & WPF_RESTORETOMAXIMIZED) ? 3 : 0;
    } else if (is_max) {
        next.maximized = 3;
    } else {
        next.maximized = 0;
        RECT wrc;
        if (GetWindowRect(hwnd, &wrc)) {
            next.x = (i32)wrc.left;
            next.y = (i32)wrc.top;
            next.has_pos = 1;
        }
        RECT crc;
        if (GetClientRect(hwnd, &crc)) {
            i32 cw = (i32)(crc.right - crc.left);
            i32 ch = (i32)(crc.bottom - crc.top);
            if (cw >= HOST_WIN_MIN_W && ch >= HOST_WIN_MIN_H) {
                next.w = cw;
                next.h = ch;
            }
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
    if (!g_headless && g_hwnd && IsWindow(g_hwnd)) {
        win_sync_window_geometry(g_hwnd);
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

static LRESULT CALLBACK win_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_msg_taskbar_created != 0 && msg == g_msg_taskbar_created) {
        win_taskbar_init(hwnd);
        if (g_last_media_flags & WINDOW_MEDIA_ENABLED) {
            win_taskbar_sync(hwnd, g_last_media_flags);
        }
        return 0;
    }
    switch (msg) {
        case WM_COMMAND:
            if (HIWORD(wp) == THBN_CLICKED) {
                int k = KEY_NONE;
                switch (LOWORD(wp)) {
                    case TB_BTN_PREV: k = KEY_MEDIA_PREV; break;
                    case TB_BTN_PLAY: k = KEY_MEDIA_PLAY_PAUSE; break;
                    case TB_BTN_NEXT: k = KEY_MEDIA_NEXT; break;
                    default: break;
                }
                if (k != KEY_NONE) {
                    g_rt.in.pending_keys_down[k >> 5] |= (1u << (k & 31));
                    g_rt.force_redraw = 1;
                    return 0;
                }
            }
            break;
        case WM_CLOSE:
            win_sync_window_geometry(hwnd);
            g_rt.running = 0;
            PostQuitMessage(0);
            return 0;
        case WM_DESTROY:
            g_rt.running = 0;
            return 0;
        case WM_FASTC_WAKE:
            __atomic_store_n(&g_wake_pending, 0, __ATOMIC_RELEASE);
            return 0;
        case WM_MOVE:
            win_sync_window_geometry(hwnd);
            return 0;
        case WM_ENTERSIZEMOVE:
            g_in_size_move = 1;
            SetTimer(hwnd, WIN_TIMER_LIVE_REPAINT, 16, NULL);
            return 0;
        case WM_EXITSIZEMOVE:
            g_in_size_move = 0;
            KillTimer(hwnd, WIN_TIMER_LIVE_REPAINT);
            win_sync_window_geometry(hwnd);
            win_invoke_live_repaint();
            return 0;
        case WM_TIMER:
            if (wp == WIN_TIMER_LIVE_REPAINT && g_in_size_move) {
                win_invoke_live_repaint();
                return 0;
            }
            break;
        case WM_DPICHANGED: {
            UINT new_dpi = HIWORD(wp);
            if (new_dpi >= 72 && new_dpi <= 480) {
                f32 old_scale = g_dpi_scale;
                float ns = Clamp(1.0f, (float)new_dpi / 96.0f, 4.0f);
                if (fabsf(ns - 1.0f) < 0.03f) ns = 1.0f;
                g_dpi_scale = ns;
                if (g_phys_w > 0 && g_phys_h > 0) {
                    g_rt.win_w = Max(1, (int)floorf((float)g_phys_w / g_dpi_scale + 0.5f));
                    g_rt.win_h = Max(1, (int)floorf((float)g_phys_h / g_dpi_scale + 0.5f));
                }
                if (old_scale > 0.0f && g_dpi_scale > 0.0f &&
                    g_rt.in.mouse_pos.x >= 0.0f && g_rt.in.mouse_pos.y >= 0.0f) {
                    f32 ratio = old_scale / g_dpi_scale;
                    g_rt.in.mouse_pos.x *= ratio;
                    g_rt.in.mouse_pos.y *= ratio;
                }
                if (g_sw_mode) {
                    sw_rebuild_icon_atlas();
                } else {
                    d3d_rebuild_icon_atlas();
                }
                if (g_taskbar_added) {
                    win_taskbar_rebuild_icons();
                    win_taskbar_sync(hwnd, g_last_media_flags);
                }
            }
            const RECT *sr = (const RECT *)lp;
            if (sr) {
                SetWindowPos(hwnd, NULL, sr->left, sr->top,
                             sr->right - sr->left, sr->bottom - sr->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            g_rt.in.pending_resized = 1;
            g_rt.force_redraw = 1;
            return 0;
        }
        case WM_SIZE: {
            if (wp == SIZE_MINIMIZED) {
                win_sync_window_geometry(hwnd);
                d3d_flush_idle();
                return 0;
            }
            int w = (int)LOWORD(lp);
            int h = (int)HIWORD(lp);
            if (w > 0 && h > 0) {
                g_phys_w = w;
                g_phys_h = h;
                g_rt.win_w = Max(1, (int)floorf((float)w / g_dpi_scale + 0.5f));
                g_rt.win_h = Max(1, (int)floorf((float)h / g_dpi_scale + 0.5f));
                g_rt.in.pending_resized = 1;
                g_rt.force_redraw = 1;
            }
            win_sync_window_geometry(hwnd);
            if (g_in_size_move && w > 0 && h > 0) {
                win_invoke_live_repaint();
            }
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE && HIWORD(wp) == 0) {
                host_note_window_focus();
                g_rt.force_redraw = 1;
            }
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (g_sw_mode && hdc && g_sw_pixels) {
                sw_blit_to_dc(hdc);
            }
            EndPaint(hwnd, &ps);
            if (!IsIconic(hwnd)) g_rt.force_redraw = 1;
            return 0;
        }
        case WM_CAPTURECHANGED:
            if ((HWND)lp != hwnd) {
                g_rt.in.pending_mouse_up |= g_rt.in.held_mouse;
                g_rt.in.held_mouse = 0;
                g_rt.in.pending_mouse_down = 0;
                g_rt.force_redraw = 1;
            }
            return 0;
        case WM_KILLFOCUS:
            win_reset_input_state();
            g_mouse_tracked = 0;
            g_rt.in.mouse_pos.x = -1.0f;
            g_rt.in.mouse_pos.y = -1.0f;
            g_rt.force_redraw = 1;
            return 0;
        case WM_ENTERMENULOOP:
            win_reset_input_state();
            break;
        case WM_IME_STARTCOMPOSITION:
        case WM_IME_COMPOSITION:
            win_position_ime_window(hwnd);
            break;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && g_win_cursors[g_cur_cursor]) {
                SetCursor(g_win_cursors[g_cur_cursor]);
                return TRUE;
            }
            break;
        case WM_MOUSEMOVE:
            if (!g_mouse_tracked) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                if (TrackMouseEvent(&tme)) g_mouse_tracked = 1;
            }
            win_set_mouse(lp);
            g_rt.force_redraw = 1;
            return 0;
        case WM_MOUSELEAVE:
            g_mouse_tracked = 0;
            if (!g_rt.in.held_mouse) {
                g_rt.in.mouse_pos.x = -1.0f;
                g_rt.in.mouse_pos.y = -1.0f;
                g_rt.force_redraw = 1;
            }
            return 0;
        case WM_LBUTTONDOWN:
            SetCapture(hwnd);
            win_set_mouse(lp);
            g_rt.in.held_mouse |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_LBUTTONUP:
            if (GetCapture() == hwnd) ReleaseCapture();
            win_set_mouse(lp);
            g_rt.in.held_mouse &= ~(1u << MOUSE_BUTTON_LEFT);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_MBUTTONDOWN:
            win_set_mouse(lp);
            g_rt.in.held_mouse |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.force_redraw = 1;
            return 0;
        case WM_MBUTTONUP:
            win_set_mouse(lp);
            g_rt.in.held_mouse &= ~(1u << MOUSE_BUTTON_MIDDLE);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.force_redraw = 1;
            return 0;
        case WM_RBUTTONDOWN:
            win_set_mouse(lp);
            g_rt.in.held_mouse |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_RBUTTONUP:
            win_set_mouse(lp);
            g_rt.in.held_mouse &= ~(1u << MOUSE_BUTTON_RIGHT);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.force_redraw = 1;
            return 0;
        case WM_XBUTTONDOWN: {
            UINT xb = GET_XBUTTON_WPARAM(wp);
            i32 btn = (xb == XBUTTON1) ? MOUSE_BUTTON_BACK : ((xb == XBUTTON2) ? MOUSE_BUTTON_FORWARD : MOUSE_BUTTON_NONE);
            if (btn != MOUSE_BUTTON_NONE) {
                u32 bit = 1u << btn;
                win_set_mouse(lp);
                if ((g_rt.in.held_mouse & bit) == 0) g_rt.in.pending_mouse_down |= bit;
                g_rt.in.held_mouse |= bit;
                g_rt.force_redraw = 1;
                return TRUE;
            }
            break;
        }
        case WM_XBUTTONUP: {
            UINT xb = GET_XBUTTON_WPARAM(wp);
            i32 btn = (xb == XBUTTON1) ? MOUSE_BUTTON_BACK : ((xb == XBUTTON2) ? MOUSE_BUTTON_FORWARD : MOUSE_BUTTON_NONE);
            if (btn != MOUSE_BUTTON_NONE) {
                u32 bit = 1u << btn;
                win_set_mouse(lp);
                if ((g_rt.in.held_mouse & bit) != 0) g_rt.in.pending_mouse_up |= bit;
                g_rt.in.held_mouse &= ~bit;
                g_rt.force_redraw = 1;
                return TRUE;
            }
            break;
        }
        case WM_SETTINGCHANGE:
            g_rt.in.scroll_lines = os_system_scroll_lines();
            if (!lp || lstrcmpiW((LPCWSTR)lp, L"ImmersiveColorSet") == 0) {
                host_note_os_theme_changed();
                g_rt.force_redraw = 1;
            }
            return 0;
        case WM_MOUSEWHEEL: {
            f32 d = (f32)GET_WHEEL_DELTA_WPARAM(wp) / (f32)WHEEL_DELTA;
            g_rt.in.pending_wheel_y += d;
            g_rt.force_redraw = 1;
            return 0;
        }
        case WM_DROPFILES: {
            host_drag_hover_end();
            HDROP hdrop = (HDROP)wp;
            POINT dpt = { 0, 0 };
            if (DragQueryPoint(hdrop, &dpt)) {
                host_set_drop_pos((f32)dpt.x / g_dpi_scale, (f32)dpt.y / g_dpi_scale);
            } else {
                host_set_drop_pos(g_rt.in.mouse_pos.x, g_rt.in.mouse_pos.y);
            }
            UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0);
            for (UINT i = 0; i < count && i < HOST_DROP_MAX; ++i) {
                UINT wlen = DragQueryFileW(hdrop, i, NULL, 0);
                if (wlen == 0 || wlen >= 4096) continue;
                wchar_t wbuf[4096];
                if (DragQueryFileW(hdrop, i, wbuf, (UINT)ArrayCount(wbuf)) > 0) {
                    char u8buf[OS_PATH_MAX];
                    int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, u8buf, (int)sizeof(u8buf), NULL, NULL);
                    if (n > 1) host_push_dropped_path(u8buf);
                }
            }
            DragFinish(hdrop);
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (msg == WM_SYSKEYDOWN &&
                (wp == VK_F4 || wp == VK_SPACE || wp == VK_TAB || wp == VK_ESCAPE)) {
                break; /* Forward standard Windows system shortcuts (Alt+F4, Alt+Space, etc.) to DefWindowProcW. */
            }
            int k = vk_to_keycode(wp);
            int ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            int alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (ctrl && !alt && (wp == 'V' || wp == 'v')) {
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
            if (msg == WM_SYSKEYUP &&
                (wp == VK_F4 || wp == VK_SPACE || wp == VK_TAB || wp == VK_ESCAPE)) {
                break;
            }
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

/* ---- Backend Public API ---- */
/* ---- Win32 OLE IDropTarget for live drag-hover preview (dynamic ole32.dll, zero extra DLL imports) ---- */
typedef HRESULT (WINAPI *PFN_OleInitialize)(LPVOID);
typedef void    (WINAPI *PFN_OleUninitialize)(void);
typedef HRESULT (WINAPI *PFN_RegisterDragDrop)(HWND, IDropTarget *);
typedef HRESULT (WINAPI *PFN_RevokeDragDrop)(HWND);
typedef void    (WINAPI *PFN_ReleaseStgMedium)(STGMEDIUM *);

static HMODULE              g_ole_mod = NULL;
static PFN_OleUninitialize  g_ole_uninit = NULL;
static PFN_RevokeDragDrop   g_ole_revoke_drop = NULL;
static PFN_ReleaseStgMedium g_ole_release_stg = NULL;
static int                  g_ole_init = 0;
static int                  g_drop_registered = 0;

static const GUID FC_IID_IUnknown = {
    0x00000000u, 0x0000u, 0x0000u, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};
static const GUID FC_IID_IDropTarget = {
    0x00000122u, 0x0000u, 0x0000u, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};

typedef struct {
    IDropTarget iface;
    u32         ref_count;
} FcWinDropTarget;

static void win_drop_screen_to_logical(POINTL pt, f32 *out_x, f32 *out_y) {
    POINT cpt;
    cpt.x = pt.x;
    cpt.y = pt.y;
    if (g_hwnd) ScreenToClient(g_hwnd, &cpt);
    f32 s = (g_dpi_scale > 0.01f) ? g_dpi_scale : 1.0f;
    if (out_x) *out_x = (f32)cpt.x / s;
    if (out_y) *out_y = (f32)cpt.y / s;
}

static u32 win_extract_hdrop_paths(IDataObject *pDataObj, char **out_paths, u32 cap) {
    if (!pDataObj || !out_paths || cap == 0u) return 0u;
    FORMATETC fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.cfFormat = CF_HDROP;
    fmt.dwAspect = DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = TYMED_HGLOBAL;
    STGMEDIUM stg;
    memset(&stg, 0, sizeof(stg));
    if (FAILED(IDataObject_GetData(pDataObj, &fmt, &stg))) return 0u;
    u32 out_n = 0u;
    if (stg.tymed == TYMED_HGLOBAL && stg.hGlobal) {
        HDROP hdrop = (HDROP)GlobalLock(stg.hGlobal);
        if (hdrop) {
            UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0);
            for (UINT i = 0; i < count && out_n < cap; ++i) {
                UINT wlen = DragQueryFileW(hdrop, i, NULL, 0);
                if (wlen == 0u || wlen >= 4096u) continue;
                wchar_t wbuf[4096];
                if (DragQueryFileW(hdrop, i, wbuf, (UINT)ArrayCount(wbuf)) > 0u) {
                    char u8buf[OS_PATH_MAX];
                    int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, u8buf, (int)sizeof(u8buf), NULL, NULL);
                    if (n > 1) {
                        char *dup = os_strdup(u8buf);
                        if (dup) out_paths[out_n++] = dup;
                    }
                }
            }
            GlobalUnlock(stg.hGlobal);
        }
    }
    if (g_ole_release_stg) g_ole_release_stg(&stg);
    else if (stg.pUnkForRelease) IUnknown_Release(stg.pUnkForRelease);
    else if (stg.tymed == TYMED_HGLOBAL && stg.hGlobal) GlobalFree(stg.hGlobal);
    return out_n;
}

static HRESULT STDMETHODCALLTYPE fc_dt_query_interface(IDropTarget *self, REFIID riid, void **ppv) {
    if (!ppv) return E_POINTER;
    if (memcmp(riid, &FC_IID_IUnknown, sizeof(GUID)) == 0 ||
        memcmp(riid, &FC_IID_IDropTarget, sizeof(GUID)) == 0) {
        *ppv = self;
        IDropTarget_AddRef(self);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE fc_dt_add_ref(IDropTarget *self) {
    FcWinDropTarget *dt = (FcWinDropTarget *)self;
    return (ULONG)(++dt->ref_count);
}

static ULONG STDMETHODCALLTYPE fc_dt_release(IDropTarget *self) {
    FcWinDropTarget *dt = (FcWinDropTarget *)self;
    if (dt->ref_count > 1u) dt->ref_count--;
    return (ULONG)dt->ref_count;
}

static HRESULT STDMETHODCALLTYPE fc_dt_drag_enter(IDropTarget *self, IDataObject *pDataObj,
                                                  DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) {
    (void)self;
    (void)grfKeyState;
    f32 lx = 0.0f, ly = 0.0f;
    win_drop_screen_to_logical(pt, &lx, &ly);
    char *paths[HOST_DROP_MAX];
    u32 n = win_extract_hdrop_paths(pDataObj, paths, HOST_DROP_MAX);
    if (n > 0u) {
        host_drag_hover_begin((const char *const *)paths, n, lx, ly);
        for (u32 i = 0; i < n; ++i) os_mem_free(paths[i]);
        if (pdwEffect) {
            *pdwEffect = (*pdwEffect & DROPEFFECT_COPY) ? DROPEFFECT_COPY
                       : (*pdwEffect & DROPEFFECT_LINK) ? DROPEFFECT_LINK : DROPEFFECT_COPY;
        }
    } else {
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fc_dt_drag_over(IDropTarget *self, DWORD grfKeyState,
                                                 POINTL pt, DWORD *pdwEffect) {
    (void)self;
    (void)grfKeyState;
    f32 lx = 0.0f, ly = 0.0f;
    win_drop_screen_to_logical(pt, &lx, &ly);
    host_drag_hover_move(lx, ly);
    if (pdwEffect) {
        *pdwEffect = (*pdwEffect & DROPEFFECT_COPY) ? DROPEFFECT_COPY
                   : (*pdwEffect & DROPEFFECT_LINK) ? DROPEFFECT_LINK : DROPEFFECT_COPY;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fc_dt_drag_leave(IDropTarget *self) {
    (void)self;
    host_drag_hover_end();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fc_dt_drop(IDropTarget *self, IDataObject *pDataObj,
                                            DWORD grfKeyState, POINTL pt, DWORD *pdwEffect) {
    (void)self;
    (void)grfKeyState;
    host_drag_hover_end();
    f32 lx = 0.0f, ly = 0.0f;
    win_drop_screen_to_logical(pt, &lx, &ly);
    char *paths[HOST_DROP_MAX];
    u32 n = win_extract_hdrop_paths(pDataObj, paths, HOST_DROP_MAX);
    if (n > 0u) {
        host_set_drop_pos(lx, ly);
        for (u32 i = 0; i < n; ++i) {
            host_push_dropped_path(paths[i]);
            os_mem_free(paths[i]);
        }
        if (pdwEffect) *pdwEffect = DROPEFFECT_COPY;
    } else {
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
    }
    return S_OK;
}

static IDropTargetVtbl g_fc_drop_target_vtbl = {
    fc_dt_query_interface,
    fc_dt_add_ref,
    fc_dt_release,
    fc_dt_drag_enter,
    fc_dt_drag_over,
    fc_dt_drag_leave,
    fc_dt_drop
};

static FcWinDropTarget g_fc_drop_target = {
    { &g_fc_drop_target_vtbl },
    1u
};

static void win_drop_target_init(HWND hwnd) {
    g_drop_registered = 0;
    if (!g_ole_mod) g_ole_mod = LoadLibraryW(L"ole32.dll");
    if (g_ole_mod) {
        PFN_OleInitialize fn_init = (PFN_OleInitialize)(void *)GetProcAddress(g_ole_mod, "OleInitialize");
        g_ole_uninit = (PFN_OleUninitialize)(void *)GetProcAddress(g_ole_mod, "OleUninitialize");
        PFN_RegisterDragDrop fn_reg = (PFN_RegisterDragDrop)(void *)GetProcAddress(g_ole_mod, "RegisterDragDrop");
        g_ole_revoke_drop = (PFN_RevokeDragDrop)(void *)GetProcAddress(g_ole_mod, "RevokeDragDrop");
        g_ole_release_stg = (PFN_ReleaseStgMedium)(void *)GetProcAddress(g_ole_mod, "ReleaseStgMedium");
        if (fn_init && fn_reg) {
            HRESULT hr_ole = fn_init(NULL);
            if (hr_ole == S_OK || hr_ole == S_FALSE) {
                g_ole_init = 1;
                if (SUCCEEDED(fn_reg(hwnd, &g_fc_drop_target.iface))) {
                    g_drop_registered = 1;
                }
            }
        }
    }
    if (!g_drop_registered) {
        DragAcceptFiles(hwnd, TRUE);
    }
}

static void win_drop_target_shutdown(HWND hwnd) {
    if (g_drop_registered && hwnd && g_ole_revoke_drop) {
        g_ole_revoke_drop(hwnd);
        g_drop_registered = 0;
    }
    if (g_ole_init && g_ole_uninit) {
        g_ole_uninit();
        g_ole_init = 0;
    }
    if (g_ole_mod) {
        FreeLibrary(g_ole_mod);
        g_ole_mod = NULL;
    }
    g_ole_uninit = NULL;
    g_ole_revoke_drop = NULL;
    g_ole_release_stg = NULL;
}

int backend_init(int headless, int win_w, int win_h) {
    g_headless = headless;
    g_dpi_scale = 1.0f;
    g_phys_w = win_w;
    g_phys_h = win_h;
    g_win_shown = 0;
    g_win_pending_show = 0;
    g_win_pending_maximize = 0;
    g_mouse_tracked = 0;
    g_dwm_dark_applied = -1;
    g_in_size_move = 0;
    g_in_live_repaint = 0;
    __atomic_store_n(&g_wake_pending, 0, __ATOMIC_RELEASE);
    memset(&g_win_geom, 0, sizeof(g_win_geom));
    g_win_geom = g_rt.sup.win_geom;
    if (g_win_geom.w < HOST_WIN_MIN_W) g_win_geom.w = win_w >= HOST_WIN_MIN_W ? win_w : 1280;
    if (g_win_geom.h < HOST_WIN_MIN_H) g_win_geom.h = win_h >= HOST_WIN_MIN_H ? win_h : 800;
    g_win_geom.maximized &= 3;
    init_fonts();
    if (headless) return 1;

    /* Opt into Per-Monitor DPI Awareness v2 (Win10 1703+) with clean fallback. */
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    int dpi_ok = 0;
    if (u32) {
        typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
        PFN_SetProcessDpiAwarenessContext fn_dpi =
            (PFN_SetProcessDpiAwarenessContext)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (fn_dpi && fn_dpi((HANDLE)(isize)-4)) dpi_ok = 1;
    }
    if (!dpi_ok && u32) {
        typedef BOOL (WINAPI *PFN_SetProcessDPIAware)(void);
        PFN_SetProcessDPIAware fn_dpi_legacy =
            (PFN_SetProcessDPIAware)(void *)GetProcAddress(u32, "SetProcessDPIAware");
        if (fn_dpi_legacy) fn_dpi_legacy();
    }
    g_dpi_scale = win_query_dpi_scale(NULL);

    HRESULT hr_com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    g_com_init = (hr_com == S_OK || hr_com == S_FALSE) ? 1 : 0;
    g_msg_taskbar_created = RegisterWindowMessageW(L"TaskbarButtonCreated");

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
    g_class_icon = h_icon;
    g_class_icon_sm = h_icon_sm;
    g_has_rc_icon = (h_icon != NULL || h_icon_sm != NULL) ? 1 : 0;
    HICON wc_icon = h_icon ? h_icon : LoadIconA(NULL, IDI_APPLICATION);
    HICON wc_icon_sm = h_icon_sm ? h_icon_sm : wc_icon;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = win_proc;
    wc.hInstance = hinst;
    wc.hIcon = wc_icon;
    wc.hIconSm = wc_icon_sm;
    wc.hCursor = g_win_cursors[UI_CURSOR_DEFAULT];
    wc.lpszClassName = L"FastCStandaloneWin";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPEDWINDOW;
    b32 restored = g_rt.sup.win_geometry_restored ? 1 : 0;
    int req_phys_w = restored
        ? Max(HOST_WIN_MIN_W, g_win_geom.w)
        : Max(HOST_WIN_MIN_W, (int)floorf((float)g_win_geom.w * g_dpi_scale + 0.5f));
    int req_phys_h = restored
        ? Max(HOST_WIN_MIN_H, g_win_geom.h)
        : Max(HOST_WIN_MIN_H, (int)floorf((float)g_win_geom.h * g_dpi_scale + 0.5f));
    RECT rc = { 0, 0, req_phys_w, req_phys_h };
    UINT init_dpi = (UINT)floorf(g_dpi_scale * 96.0f + 0.5f);
    int adj_ok = 0;
    if (u32) {
        typedef BOOL (WINAPI *PFN_AdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
        PFN_AdjustWindowRectExForDpi fn_adj =
            (PFN_AdjustWindowRectExForDpi)(void *)GetProcAddress(u32, "AdjustWindowRectExForDpi");
        if (fn_adj && fn_adj(&rc, style, FALSE, 0, init_dpi)) adj_ok = 1;
    }
    if (!adj_ok) AdjustWindowRectEx(&rc, style, FALSE, 0);
    int full_w = rc.right - rc.left;
    int full_h = rc.bottom - rc.top;
    HMONITOR hmon = NULL;
    if (restored && g_win_geom.has_pos) {
        POINT saved_pt;
        saved_pt.x = g_win_geom.x + full_w / 2;
        saved_pt.y = g_win_geom.y + full_h / 2;
        hmon = MonitorFromPoint(saved_pt, MONITOR_DEFAULTTONEAREST);
    } else {
        POINT cur_pt = { 0, 0 };
        GetCursorPos(&cur_pt);
        hmon = MonitorFromPoint(cur_pt, MONITOR_DEFAULTTOPRIMARY);
    }
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    RECT work = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (hmon && GetMonitorInfoW(hmon, &mi)) {
        work = mi.rcWork;
    }
    int mon_w = work.right - work.left;
    int mon_h = work.bottom - work.top;
    int wx = work.left;
    int wy = work.top;
    if (restored && g_win_geom.has_pos) {
        if (mon_w > HOST_WIN_MIN_W && full_w > mon_w) full_w = mon_w;
        if (mon_h > HOST_WIN_MIN_H && full_h > mon_h) full_h = mon_h;
        wx = g_win_geom.x;
        wy = g_win_geom.y;
        int max_x = work.right - full_w;
        int max_y = work.bottom - full_h;
        if (max_x < work.left) max_x = work.left;
        if (max_y < work.top) max_y = work.top;
        wx = Clamp(work.left, wx, max_x);
        wy = Clamp(work.top, wy, max_y);
    } else {
        if (mon_w > 200 && full_w > mon_w - 40) full_w = mon_w - 40;
        if (mon_h > 200 && full_h > mon_h - 60) full_h = mon_h - 60;
        wx = mon_w > full_w ? work.left + (mon_w - full_w) / 2 : work.left;
        wy = mon_h > full_h ? work.top + (mon_h - full_h) / 2 : work.top;
    }

    wchar_t init_title[256];
    init_title[0] = L'\0';
    g_last_title[0] = '\0';
    if (g_rt.guest.app_title[0]) {
        usize tlen = win_utf8_prefix((const unsigned char *)g_rt.guest.app_title,
                                     strlen(g_rt.guest.app_title), sizeof(g_last_title) - 1);
        memcpy(g_last_title, g_rt.guest.app_title, tlen);
        g_last_title[tlen] = '\0';
        if (MultiByteToWideChar(CP_UTF8, 0, g_last_title, -1,
                                init_title, (int)ArrayCount(init_title)) <= 0) {
            init_title[0] = L'\0';
        }
    }
    const wchar_t *wtitle = init_title[0] ? init_title : L"FastC";
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, wtitle, style,
                                wx, wy, full_w, full_h, NULL, NULL, hinst, NULL);
    __atomic_store_n(&g_hwnd, hwnd, __ATOMIC_RELEASE);
    if (!g_hwnd) {
        UnregisterClassW(wc.lpszClassName, hinst);
        if (g_class_icon) {
            DestroyIcon(g_class_icon);
            g_class_icon = NULL;
        }
        if (g_class_icon_sm) {
            DestroyIcon(g_class_icon_sm);
            g_class_icon_sm = NULL;
        }
        g_has_rc_icon = 0;
        if (g_com_init) {
            CoUninitialize();
            g_com_init = 0;
        }
        MessageBoxW(NULL, L"Failed to create application window.", L"FastC Error", MB_OK | MB_ICONERROR);
        return 0;
    }
    win_drop_target_init(g_hwnd);
    g_dpi_scale = win_query_dpi_scale(g_hwnd);

    /* Sync initial theme & Windows 10/11 title bar chrome to OS light/dark preference. */
    b32 os_light = os_prefers_light_theme();
    ui_set_theme_preset(os_light ? UI_THEME_PAPER_LIGHT : UI_THEME_SLATE_DARK);
    win_sync_titlebar_theme(g_hwnd, os_light ? 0 : 1);

    RECT crect;
    int cw = req_phys_w, ch = req_phys_h;
    if (GetClientRect(g_hwnd, &crect)) {
        cw = Max(1, (int)(crect.right - crect.left));
        ch = Max(1, (int)(crect.bottom - crect.top));
    }
    /* Capture normal (unmaximized) geometry before ShowWindow possibly maximizes. */
    g_win_geom.x = wx;
    g_win_geom.y = wy;
    g_win_geom.w = Max(HOST_WIN_MIN_W, cw);
    g_win_geom.h = Max(HOST_WIN_MIN_H, ch);
    g_win_geom.has_pos = 1;
    g_rt.sup.win_geom = g_win_geom;

    if (g_win_geom.maximized) {
        int border_w = (rc.right - rc.left) - req_phys_w;
        int border_h = (rc.bottom - rc.top) - req_phys_h;
        if (border_w < 0) border_w = 0;
        if (border_h < 0) border_h = 0;
        cw = Max(HOST_WIN_MIN_W, mon_w - border_w);
        ch = Max(HOST_WIN_MIN_H, mon_h - border_h);
    }

    char sw_env[16];
    b32 force_sw = 0;
    if (os_env_get("FASTC_SW_RENDER", sw_env, sizeof(sw_env)) && sw_env[0] == '1') {
        force_sw = 1;
    }
    g_d3d_recovery_attempts = 0;
    if (force_sw) {
        g_sw_mode = 1;
        g_d3d_ready = 0;
        g_has_vsync = 0;
        sw_rebuild_icon_atlas();
    } else if (d3d_init_device(cw, ch)) {
        d3d_flush_idle();
    } else {
        g_sw_mode = 1;
        g_d3d_ready = 0;
        g_has_vsync = 0;
        sw_rebuild_icon_atlas();
    }

    if (g_win_geom.maximized) {
        /* Defer ShowWindow(SW_SHOWMAXIMIZED) until immediately after frame 1 presents
         * so the first visible frame renders with the saved theme and matching DWM titlebar. */
        g_win_shown = 0;
        g_win_pending_show = 1;
        g_win_pending_maximize = 1;
    } else {
        /* Defer ShowWindow until immediately after frame 1 presents to eliminate startup flash. */
        g_win_shown = 0;
        g_win_pending_show = 1;
        g_win_pending_maximize = 0;
    }
    g_phys_w = cw;
    g_phys_h = ch;
    g_rt.win_w = Max(1, (int)floorf((float)cw / g_dpi_scale + 0.5f));
    g_rt.win_h = Max(1, (int)floorf((float)ch / g_dpi_scale + 0.5f));
    return 1;
}

void backend_shutdown(void) {
    g_live_repaint_fn = NULL;
    g_live_repaint_ctx = NULL;
    if (!g_headless) {
        d3d_release_all();
        sw_release_dib();
        win_taskbar_release();
        HWND hwnd = __atomic_exchange_n(&g_hwnd, NULL, __ATOMIC_ACQ_REL);
        if (hwnd) {
            KillTimer(hwnd, WIN_TIMER_LIVE_REPAINT);
            win_drop_target_shutdown(hwnd);
            DestroyWindow(hwnd);
        }
        UnregisterClassW(L"FastCStandaloneWin", GetModuleHandleW(NULL));
        if (g_custom_icon) {
            DestroyIcon(g_custom_icon);
            g_custom_icon = NULL;
        }
        if (g_class_icon) {
            DestroyIcon(g_class_icon);
            g_class_icon = NULL;
        }
        if (g_class_icon_sm) {
            DestroyIcon(g_class_icon_sm);
            g_class_icon_sm = NULL;
        }
        g_has_rc_icon = 0;
        if (g_dwm_mod) {
            FreeLibrary(g_dwm_mod);
            g_dwm_mod = NULL;
            g_dwm_set_attr = NULL;
            g_dwm_dark_applied = -1;
        }
        if (g_imm_mod) {
            FreeLibrary(g_imm_mod);
            g_imm_mod = NULL;
        }
        if (g_com_init) {
            CoUninitialize();
            g_com_init = 0;
        }
    }
    free(g_icon_cpu_r8);
    g_icon_cpu_r8 = NULL;
    g_icon_cpu_cell_px = 0;
    g_icon_cpu_w = g_icon_cpu_h = 0;
    free(g_atlas.atlas_r8);
    free(g_atlas.glyphs);
    memset(&g_atlas, 0, sizeof(g_atlas));
    memset(g_faces, 0, sizeof(g_faces));
    unmap_win_font(&g_ttf_bold);
    unmap_win_font(&g_ttf_mono);
    unmap_win_font(&g_ttf_reg);
    for (int i = 0; i < g_fb_count; ++i) unmap_win_font(&g_fb_maps[i]);
    g_fb_count = 0;
    g_fb_next_idx = 0;
}

int backend_is_minimized(void) {
    if (g_win_pending_show) return 0;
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
    __atomic_store_n(&g_wake_pending, 0, __ATOMIC_RELEASE);
}

int backend_event_fd(void) {
    return -1;
}

i32 backend_wake_fd(void) {
    return -1;
}

void backend_wake(void) {
    if (g_headless) return;
    HWND hwnd = __atomic_load_n(&g_hwnd, __ATOMIC_ACQUIRE);
    if (!hwnd) return;
    if (__atomic_exchange_n(&g_wake_pending, 1, __ATOMIC_ACQ_REL) == 0) {
        PostMessageW(hwnd, WM_FASTC_WAKE, 0, 0);
    }
}

void backend_wait_events(int timeout_ms) {
    if (timeout_ms <= 0) return;
    if (g_headless) {
        Sleep((DWORD)timeout_ms);
        return;
    }
    MsgWaitForMultipleObjectsEx(0, NULL, (DWORD)timeout_ms,
                                QS_ALLINPUT | QS_ALLPOSTMESSAGE,
                                MWMO_INPUTAVAILABLE);
}

int backend_has_vsync(void) {
    return g_has_vsync;
}

void backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    if (g_headless) return;
    if (out) {
        ui_set_theme_preset((UIThemeId)Clamp(0, out->theme_id, UI_THEME_COUNT - 1));
        win_sync_titlebar_theme(g_hwnd, ui_theme()->is_light ? 0 : 1);
        backend_sync_window(out);
        backend_set_cursor(out->cursor_kind);
        g_ime_active = out->ime_active ? 1 : 0;
        g_ime_x = out->ime_x;
        g_ime_y = out->ime_y;
        g_ime_h = out->ime_h;
        if (g_ime_active && g_hwnd) {
            int px = (int)floorf((f32)g_ime_x * g_dpi_scale + 0.5f);
            int py = (int)floorf((f32)g_ime_y * g_dpi_scale + 0.5f);
            int ph = Max(12, (int)floorf((f32)g_ime_h * g_dpi_scale + 0.5f));
            if (px != g_ime_last_px || py != g_ime_last_py || ph != g_ime_last_ph) {
                win_position_ime_window(g_hwnd);
            }
        }
    }
    float font_px = (out && out->font_px > 0.0f) ? out->font_px : 14.0f;
    if (g_sw_mode) {
        sw_render_frame(ds, out, mp, win_w, win_h, font_px);
        win_reveal_if_pending();
        return;
    }
    if (!g_swap || !g_d3d_ready) {
        g_rt.force_redraw = 1;
        win_reveal_if_pending();
        return;
    }
    g_d3d_device_lost = 0;
    render_draw_stream(ds, win_w, win_h, font_px);
    if (g_d3d_device_lost) {
        if (g_sw_mode) {
            sw_render_frame(ds, out, mp, win_w, win_h, font_px);
        } else {
            g_rt.force_redraw = 1;
        }
        win_reveal_if_pending();
        return;
    }
    if (!g_rtv) {
        g_rt.force_redraw = 1;
        win_reveal_if_pending();
        return;
    }
    render_tooltip(out, mp, win_w, win_h);
    HRESULT hr = IDXGISwapChain_Present(g_swap, g_in_live_repaint ? 0 : 1, 0);
    if (hr == DXGI_STATUS_OCCLUDED) {
        g_d3d_recovery_attempts = 0;
        win_reveal_if_pending();
        if (!g_in_live_repaint) Sleep(16);
    } else if (d3d_is_device_lost(hr)) {
        d3d_handle_device_lost(g_phys_w, g_phys_h);
        if (g_sw_mode) {
            sw_render_frame(ds, out, mp, win_w, win_h, font_px);
        } else {
            g_rt.force_redraw = 1;
        }
        win_reveal_if_pending();
    } else if (SUCCEEDED(hr)) {
        g_d3d_recovery_attempts = 0;
        win_reveal_if_pending();
    } else {
        g_rt.force_redraw = 1;
        win_reveal_if_pending();
    }
}
