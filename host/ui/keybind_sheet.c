#include "widget_helpers.h"

/* --- Keyboard Shortcut Cheatsheet Modal --- */

static void uiw_keybind_col(App *app, const char *base, const char *col_tag,
                            const UIKeybindEntry *entries, i32 start, i32 end) {
    const UITheme *th = ui_theme();
    char col_k[64];
    uiw_subkey(col_k, sizeof(col_k), base, col_tag);
    UIWidget *col = ui_column(app, col_k);
    col->width = ui_fill();
    col->height = ui_fill();
    col->padding = 0.0f;
    col->gap = 6.0f;
    ui_begin(app, col);

    for (i32 i = start; i < end; i++) {
        char row_k[64];
        uiw_subkey_idx(row_k, sizeof(row_k), base, "__kb", i);
        UIWidget *row = ui_row(app, row_k);
        row->width = ui_fill();
        row->height = ui_px(24.0f);
        row->padding = 0.0f;
        row->gap = 8.0f;
        ui_begin(app, row);

        char chip_k[64];
        uiw_subkey_idx(chip_k, sizeof(chip_k), base, "__kbc", i);
        UIWidget *chip = ui_label(app, chip_k, "%s",
                                  entries[i].keys ? entries[i].keys : "");
        chip->width = ui_px(96.0f);
        chip->height = ui_fill();
        chip->pad_x = 6.0f;
        chip->pad_y = 2.0f;
        chip->radius = 3.0f;
        chip->flags |= UI_MONO | UI_ALIGN_CENTER | UI_DRAW_BACKGROUND;
        chip->background = th->chrome_bg;
        chip->border = th->border;
        chip->color = th->text;

        char desc_k[64];
        uiw_subkey_idx(desc_k, sizeof(desc_k), base, "__kbd", i);
        UIWidget *desc = ui_label(app, desc_k, "%s",
                                  entries[i].desc ? entries[i].desc : "");
        desc->width = ui_fill();
        desc->height = ui_fill();
        desc->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
        desc->color = th->text_muted;

        ui_end(app);
    }

    ui_end(app);
}

void ui_keybind_sheet(App *app, const char *key, b32 *open_flag,
                      const char *title, const UIKeybindEntry *entries, i32 count) {
    if (!app || !open_flag || !*open_flag) return;
    const char *base = (key && key[0]) ? key : "keybinds";
    const char *hdr = (title && title[0]) ? title : "Keyboard Shortcuts";
    if (!ui_modal_begin(app, base, 560.0f, 400.0f, hdr, open_flag)) {
        return;
    }

    if (!entries || count <= 0) {
        char empty_k[64];
        uiw_subkey(empty_k, sizeof(empty_k), base, "__empty");
        UIWidget *empty = ui_label(app, empty_k, "No shortcuts defined");
        empty->width = ui_fill();
        empty->height = ui_px(28.0f);
        empty->flags |= UI_ALIGN_CENTER;
        empty->color = ui_theme()->text_muted;
    } else if (count <= 4) {
        uiw_keybind_col(app, base, "__col0", entries, 0, count);
    } else {
        char grid_k[64];
        uiw_subkey(grid_k, sizeof(grid_k), base, "__grid");
        UIWidget *grid = ui_row(app, grid_k);
        grid->width = ui_fill();
        grid->height = ui_fill();
        grid->padding = 0.0f;
        grid->gap = 12.0f;
        ui_begin(app, grid);

        i32 half = (count + 1) / 2;
        uiw_keybind_col(app, base, "__col0", entries, 0, half);

        char sep_k[64];
        uiw_subkey(sep_k, sizeof(sep_k), base, "__vsep");
        ui_separator_v(app, sep_k, 0.0f);

        uiw_keybind_col(app, base, "__col1", entries, half, count);
        ui_end(app);
    }

    ui_modal_end(app);
}
