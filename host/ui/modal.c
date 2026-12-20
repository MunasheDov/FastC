#include "widget_helpers.h"

typedef struct {
    b32 *open_flag;
    UIWidget *scrim;
    UIWidget *card;
} UIModalFrame;

static UIModalFrame g_modal_stack[FASTC_MODAL_MAX_DEPTH];
static i32 g_modal_depth = 0;
UIWidget *uiw_modal_scrim(void) {
    return g_modal_depth > 0 ? g_modal_stack[g_modal_depth - 1].scrim : NULL;
}

/* --- Modal Dialogs --- */

static const char *g_modal_close_tip = NULL;

void ui_widgets_set_close_tooltip(const char *tooltip) {
    g_modal_close_tip = (tooltip && tooltip[0]) ? tooltip : NULL;
}

b32 ui_modal_begin(App *app, const char *key, f32 width_px, f32 max_height_px,
                   const char *title, b32 *open_flag) {
    if (!app || !open_flag || !*open_flag) return 0;
    if (g_modal_depth >= FASTC_MODAL_MAX_DEPTH) return 0;

    const UITheme *th = ui_theme();
    const char *base = (key && key[0]) ? key : "modal";
    i32 sw = Max(0, app->input.screen_w);
    i32 sh = Max(0, app->input.screen_h);

    f32 cw = Min(width_px > 0.0f ? width_px : 460.0f,
                 Max(120.0f, (f32)sw - 32.0f));
    f32 ch = Min(max_height_px > 0.0f ? max_height_px : 360.0f,
                 Max(120.0f, (f32)sh - 32.0f));
    if (sw > 0 && cw > (f32)sw) cw = (f32)sw;
    if (sh > 0 && ch > (f32)sh) ch = (f32)sh;
    i32 cx = (i32)(((f32)sw - cw) * 0.5f);
    i32 cy = (i32)(((f32)sh - ch) * 0.5f);
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;

    char scrim_k[64];
    uiw_subkey(scrim_k, sizeof(scrim_k), base, "__scrim");
    UIWidget *scrim = ui_box(app, scrim_k,
                             UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_INTERACTIVE);
    if (!scrim) return 0;
    scrim->x = 0;
    scrim->y = 0;
    scrim->width = ui_px((f32)sw);
    scrim->height = ui_px((f32)sh);
    scrim->padding = 0.0f;
    scrim->gap = 0.0f;
    scrim->background = th->scrim;

    b32 ptr_in_card = (app->input.mouse_x >= (f32)cx && app->input.mouse_x < (f32)cx + cw &&
                       app->input.mouse_y >= (f32)cy && app->input.mouse_y < (f32)cy + ch) ? 1 : 0;
    if (ui_signal(app, scrim).clicked && !ptr_in_card && !ui_dropdown_is_open(app)) {
        *open_flag = 0;
        scrim->flags |= UI_DISABLED;
        scrim->flags &= ~(u32)UI_DRAW_BACKGROUND;
        scrim->width = ui_px(0.0f);
        scrim->height = ui_px(0.0f);
        return 0;
    }

    ui_begin(app, scrim);

    char card_k[64];
    uiw_subkey(card_k, sizeof(card_k), base, "__card");
    UIWidget *card = ui_box(app, card_k,
                            UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW);
    if (!card) {
        ui_end(app);
        return 0;
    }
    card->x = cx;
    card->y = cy;
    card->width = ui_px(cw);
    card->height = ui_px(ch);
    card->padding = 0.0f;
    card->gap = 0.0f;
    card->radius = 6.0f;
    card->background = th->popup_bg;
    card->border = th->popup_border;
    ui_begin(app, card);

    char hdr_k[64];
    uiw_subkey(hdr_k, sizeof(hdr_k), base, "__hdr");
    UIWidget *hdr = ui_row(app, hdr_k);
    hdr->width = ui_fill();
    hdr->height = ui_px(36.0f);
    hdr->pad_x = 12.0f;
    hdr->pad_y = 4.0f;
    hdr->gap = 8.0f;
    hdr->flags |= UI_DRAW_BACKGROUND;
    hdr->background = th->chrome_bg;
    ui_begin(app, hdr);

    char title_k[64];
    uiw_subkey(title_k, sizeof(title_k), base, "__title");
    UIWidget *tlbl = ui_label(app, title_k, "%s", (title && title[0]) ? title : "");
    tlbl->width = ui_fill();
    tlbl->height = ui_fill();
    tlbl->flags |= UI_BOLD | UI_ELLIPSIS | UI_ALIGN_LEFT;
    tlbl->color = th->text;

    char close_k[64];
    uiw_subkey(close_k, sizeof(close_k), base, "__close");
    const char *close_tip = (g_modal_close_tip && g_modal_close_tip[0]) ? g_modal_close_tip : "Close (Esc)";
    UIWidget *close_btn = ui_icon_button(app, close_k, UI_ICON_CLOSE, UI_ROLE_QUIET, close_tip);
    if (close_btn) {
        close_btn->width = ui_px(26.0f);
        close_btn->height = ui_px(26.0f);
    }

    if (close_btn && ui_clicked(app, close_btn)) {
        *open_flag = 0;
        ui_end(app); /* hdr */
        ui_end(app); /* card */
        ui_end(app); /* scrim */
        scrim->flags |= UI_DISABLED;
        scrim->flags &= ~(u32)UI_DRAW_BACKGROUND;
        scrim->width = ui_px(0.0f);
        scrim->height = ui_px(0.0f);
        card->flags |= UI_DISABLED;
        card->flags &= ~(u32)(UI_DRAW_BACKGROUND | UI_SHADOW);
        card->width = ui_px(0.0f);
        card->height = ui_px(0.0f);
        return 0;
    }

    ui_end(app); /* hdr */

    char sep_k[64];
    uiw_subkey(sep_k, sizeof(sep_k), base, "__sep");
    ui_separator_h(app, sep_k);

    char body_k[64];
    uiw_subkey(body_k, sizeof(body_k), base, "__body");
    UIWidget *body = ui_column(app, body_k);
    body->width = ui_fill();
    body->height = ui_fill();
    body->padding = 12.0f;
    body->gap = 8.0f;
    ui_begin(app, body);

    g_modal_stack[g_modal_depth].open_flag = open_flag;
    g_modal_stack[g_modal_depth].scrim = scrim;
    g_modal_stack[g_modal_depth].card = card;
    g_modal_depth++;
    return 1;
}

void ui_modal_end(App *app) {
    if (!app || g_modal_depth <= 0) return;
    g_modal_depth--;
    UIModalFrame mf = g_modal_stack[g_modal_depth];
    ui_end(app); /* body */
    ui_end(app); /* card */
    ui_end(app); /* scrim */
    if (mf.open_flag && *mf.open_flag && key_went_down(&app->input, KEY_ESCAPE)) {
        uiw_clear_key_down(app, KEY_ESCAPE);
        *mf.open_flag = 0;
        if (mf.scrim) {
            mf.scrim->flags |= UI_DISABLED;
            mf.scrim->flags &= ~(u32)UI_DRAW_BACKGROUND;
            mf.scrim->width = ui_px(0.0f);
            mf.scrim->height = ui_px(0.0f);
        }
        if (mf.card) {
            mf.card->flags |= UI_DISABLED;
            mf.card->flags &= ~(u32)(UI_DRAW_BACKGROUND | UI_SHADOW);
            mf.card->width = ui_px(0.0f);
            mf.card->height = ui_px(0.0f);
        }
    }
}
