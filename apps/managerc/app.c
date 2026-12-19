#include "fastc.h"
#include "fastc_widgets.h"
#include "project_view.h"
#include "app_state.h"


#define CHROME_BG (ui_theme()->chrome_bg)
#define PANEL_BG  (ui_theme()->panel_bg)
#define SUNKEN_BG (ui_theme()->sunken_bg)
#define SEAM_BG   (ui_theme()->seam)
#define EDGE_BG   (ui_theme()->control_bg)
#define ACTIVE_BG (ui_theme()->accent_fill)
#define MUTED_FG  (ui_theme()->text_muted)
#define DIM_FG    (ui_theme()->text_dim)
#define LIGHT_FG  (ui_theme()->text)

static b32 g_drew_files_this_frame = 0;
static b32 g_drew_source_this_frame = 0;

void setup(App *app, AppState *st) {
    (void)st;
    app->window.title = "FastC Project Manager";
    app->window.size = (Vec2){1160, 800};
    app->window.event_driven = 1;
    app->text.size = 14;
}

static void style(UIWidget *w, int width, int height, int pad, DrawColor bg) {
    w->width = width ? ui_px((float)width) : ui_fill();
    w->height = height ? ui_px((float)height) : ui_fill();
    w->gap = 0;
    w->padding = (float)pad;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = bg;
    w->color = LIGHT_FG;
}

static void band(App *app, const char *key, int height, int pad) {
    UIWidget *w = ui_row(app, key);
    style(w, 0, height, pad, CHROME_BG);
    w->gap = 6;
    ui_begin(app, w);
}

static void dropdown_size(UIWidget *dd, int width) {
    dd->width = width ? ui_px((float)width) : ui_fill();
    dd->height = ui_px(24.0f);
    dd->pad_x = 7.0f;
    dd->pad_y = 2.0f;
}

static int btn_role(App *app, UIWidget *b, UIRole role, int width, int disabled) {
    ui_apply_role(b, role);
    b->width = width ? ui_px((float)width) : ui_fill();
    b->height = ui_px(24.0f);
    b->pad_x = (width > 0 && width <= 28) ? 0.0f : 7.0f;
    b->pad_y = 2.0f;
    b->flags |= UI_ELLIPSIS;
    if (disabled) {
        b->flags |= UI_DISABLED;
        b->color = ui_theme()->text_dim;
    }
    return ui_clicked(app, b);
}

static int btn_quiet(App *app, UIWidget *b, int width, int active, int disabled) {
    ui_apply_role(b, UI_ROLE_QUIET);
    b->width = width ? ui_px((float)width) : ui_fill();
    b->height = ui_px(24.0f);
    b->pad_x = (width > 0 && width <= 28) ? 0.0f : 7.0f;
    b->pad_y = 2.0f;
    b->flags |= UI_ELLIPSIS;
    if (active) {
        const UITheme *t = ui_theme();
        b->background = t->control_bg;
        b->border = t->border;
        b->color = t->text;
    }
    if (disabled) {
        b->flags |= UI_DISABLED;
        b->color = ui_theme()->text_dim;
    }
    return ui_clicked(app, b);
}

static int btn_secondary(App *app, UIWidget *b, int width, int disabled) {
    return btn_role(app, b, UI_ROLE_SECONDARY, width, disabled);
}

static int btn_primary(App *app, UIWidget *b, int width, int disabled) {
    return btn_role(app, b, UI_ROLE_PRIMARY, width, disabled);
}

static int checkbox_btn(App *app, UIWidget *b, int width, int checked, int disabled) {
    ui_apply_role(b, UI_ROLE_CHECKBOX);
    b->width = width ? ui_px((float)width) : ui_fill();
    b->height = ui_px(24.0f);
    b->pad_x = 5.0f;
    b->pad_y = 2.0f;
    b->flags |= UI_ELLIPSIS;
    if (checked) b->flags |= UI_CHECKED;
    else b->flags &= ~(u32)UI_CHECKED;
    if (disabled) {
        b->flags |= UI_DISABLED;
        b->color = ui_theme()->text_dim;
    }
    return ui_clicked(app, b);
}

static void splitter_draw(App *app, DrawRect b, void *data) {
    int hot = *(int *)data;
    const UITheme *t = ui_theme();
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, (f32)b.h, t->panel_bg);
    int cx = b.x + b.w / 2;
    DrawColor line = hot ? t->focus_border : t->seam;
    app_rect(app, (f32)cx, (f32)b.y, hot ? 2.0f : 1.0f, (f32)b.h, line);
    /* Subtle classic desktop grip dots at vertical center. */
    int mid_y = b.y + b.h / 2;
    DrawColor dot = hot ? t->text_on_accent : t->border_hot;
    for (int i = -2; i <= 2; ++i) {
        app_rect(app, (f32)(cx - 1), (f32)(mid_y + i * 5), 2.0f, 2.0f, dot);
    }
}
static int g_tm_options_pane = -1;
static int g_tm_options_just_opened;
static int g_tm_find_active;
static u32 g_tm_pane_overflow_mask[15];

static int pressed(App *app, int key) {
    return key_went_down(&app->input, key) || key_repeat(&app->input, key);
}

static void send_path(const ProjectAPI *api, const char *op, String8 path) {
    char cmd[1312];
    StrBuf buf = sb_from_buf(cmd, sizeof(cmd));
    sb_cstr(&buf, op);
    sb_str8(&buf, path);
    if (api->request) api->request(cmd);
}

static int basename_at(String8 s) {
    int i = (int)s.size;
    while (i && s.str[i-1] != '/') --i;
    return i;
}

enum { Bar = 12, Divider = 8, FilesDrag = 1, SourceDrag, SplitDrag, SelectDrag, SourceSplitDrag };
typedef struct { int top, size, hot; } Thumb;

static Thumb scroll(App *app, AppState *st, int id, int right, int y, int view,
                    int total, int pitch, int hovered, int *offset, float *px, float *velocity) {
    int limit = Max(0, total - view);
    int raw_size = limit ? (int)((f32)view * (f32)view / (f32)total) : view;
    int size = limit ? Min(view, Max(28, raw_size)) : view;
    int travel = view - size;
    f32 pos = (f32)(*offset * pitch) + *px;
    int top = limit ? (int)((f32)travel * Clamp(0.0f, pos, (f32)limit) / (f32)limit + 0.5f) : 0;
    int my = (int)app->input.mouse_y - y;
    if (hovered && !st->drag && travel && app->input.mouse_x >= (f32)(right - Bar) &&
        my >= 0 && my < view && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        st->drag = id;
        st->grab = my >= top && my < top + size ? my - top : size / 2;
    }
    if (st->drag == id && travel) {
        pos = (f32)Clamp(0, my - st->grab, travel) * (f32)limit / (f32)travel;
        *velocity = 0.0f;
    } else if (!st->modal) {
        f32 wheel = hovered && !st->drag ? app->input.wheel_y : 0.0f;
        if (*velocity * wheel > 0.0f) *velocity = 0.0f;
        f32 lines = get_scroll_lines(&app->input, Max(1, view / Max(1, pitch)));
        f32 speed = *velocity - wheel * lines * (f32)pitch / 0.09f;
        f32 next = speed * 0.09f / (0.09f + Clamp(0.0f, app->input.dt, 0.1f));
        if (next > -1.0f && next < 1.0f) next = 0.0f;
        pos += (speed - next) * 0.09f;
        *velocity = next;
    }
    if (pos <= 0.0f || pos >= (f32)limit) *velocity = 0.0f;
    pos = Clamp(0.0f, pos, (f32)limit);
    *offset = (int)pos / pitch;
    *px = pos - (f32)(*offset * pitch);
    int over_bar = hovered && my >= 0 && my < view && app->input.mouse_x >= (f32)(right - Bar);
    int final_top = limit ? (int)((f32)travel * pos / (f32)limit + 0.5f) : 0;
    return (Thumb){ final_top, size, (st->drag == id) || over_bar };
}

#include "ui_scroll.h"

static void scrollbar(App *app, Thumb t) {
    UIScrollThumb st = { t.top, t.size, t.hot, 0, 1 };
    ui_scrollbar_draw(app, "sb", Bar, 0, st);
}

#include "views.h"
#include "doc_cache.h"
#include "view_uri.h"
#include "actions.h"
#include "keymap.h"
#include "miller_view.h"

static void files(App *app, AppState *st, const ProjectAPI *api,
                  int pane_x, int pane_y, int width, int height,
                  int hovered, int locked, int include_pane_header,
                  int pane_index, PaneHeaderAction *out_action) {
    const ProjectView *v = api->view;
    String8 dir = str8_cstring(v->directory);
    int root = 0, up = 0;
    if (include_pane_header) {
        int inline_splits = pane_show_inline_splits(st, pane_index, width);
        int nav_needed = 44 + 4 + 34 + 4 + 68 + 4;
        int show_nav = inline_splits && (pane_middle_budget(st, width, 0) >= nav_needed);
        int has_view_overflow = !show_nav;
        pane_header_begin(app, st, pane_index, width, locked);
        if (show_nav) {
            UIWidget *root_btn = ui_button(app, "root", "Root");
            root_btn->tooltip = "Return to project root directory";
            root = btn_quiet(app, root_btn, 44, 0, locked);
            UIWidget *up_btn = ui_button(app, "up", "Up");
            up_btn->tooltip = dir.size ? "Go to parent directory" : "Already at project root";
            up = btn_quiet(app, up_btn, 34, 0, locked || !dir.size);
            UIWidget *m_cb = ui_button(app, "files_miller", "Miller");
            m_cb->tooltip = "Toggle Ranger-style 3-column Miller file browser (miller://)";
            if (checkbox_btn(app, m_cb, 68, st->files_miller_mode, locked)) {
                undo_push(app, &st->files_miller_mode, sizeof(st->files_miller_mode));
                st->files_miller_mode = !st->files_miller_mode;
                undo_commit(app);
            }
        }
        UIWidget *cwd = ui_label(app, "dir", "/%s", v->directory);
        style(cwd, 0, 24, 6, CHROME_BG);
        cwd->flags &= ~(u32)UI_DRAW_BACKGROUND;
        cwd->flags |= UI_ELLIPSIS;
        cwd->color = MUTED_FG;
        ui_tooltip(app, cwd, "Current folder: /%s", v->directory);
        PaneHeaderAction act = pane_header_end(app, st, pane_index, width, locked, has_view_overflow);
        if (act.overflow_open) {
            PaneOverflowMenu ov = pane_overflow_begin(app, st, pane_index, pane_x, pane_y, width, !show_nav ? 3 : 0);
            if (!show_nav) {
                if (pane_overflow_item(app, &ov, "ov_root", "Go to project root", 0, !dir.size)) root = 1;
                if (pane_overflow_item(app, &ov, "ov_up", "Go to parent folder", 0, !dir.size)) up = 1;
                if (pane_overflow_item(app, &ov, "ov_miller",
                                       st->files_miller_mode ? "Mode: List view" : "Mode: Miller columns",
                                       st->files_miller_mode, 0)) {
                    undo_push(app, &st->files_miller_mode, sizeof(st->files_miller_mode));
                    st->files_miller_mode = !st->files_miller_mode;
                    undo_commit(app);
                }
            }
            pane_overflow_end(app, st, &ov, &act);
        }
        if (out_action) *out_action = act;
        if (st->files_miller_mode) {
            if (root || (up && dir.size)) {
                int end_pos = basename_at(dir) - 1;
                String8 target = str8_lit(".");
                if (!root && end_pos > 0) target = str8(dir.str, (u64)end_pos);
                send_path(api, "cd ", target);
                st->miller_col_cursor = 0;
                st->pane_scroll[pane_index] = 0;
            }
            miller_view_body(app, st, api, pane_index, pane_x, pane_y, width, height, hovered, locked);
            return;
        }
    } else {
        band(app, "navigation", 32, 4);
        int compact_nav = width < 150;
        UIWidget *root_btn = ui_button(app, "root", "Root");
        root_btn->tooltip = "Return to project root directory";
        root = btn_quiet(app, root_btn, compact_nav ? 40 : 44, 0, locked);
        UIWidget *up_btn = ui_button(app, "up", "Up");
        up_btn->tooltip = dir.size ? "Go to parent directory" : "Already at project root";
        up = btn_quiet(app, up_btn, compact_nav ? 30 : 34, 0, locked || !dir.size);
        UIWidget *cwd = ui_label(app, "dir", "/%s", v->directory);
        style(cwd, 0, 24, 6, CHROME_BG);
        cwd->flags |= UI_ELLIPSIS;
        cwd->color = MUTED_FG;
        ui_tooltip(app, cwd, "Current folder: /%s", v->directory);
        ui_end(app);
    }
    int count = v->entry_count;
    int rows = Clamp(1, (height-56)/24, 96);

    int move = 0, activate = 0;
    if (!locked && !st->source_focus && !g_tm_find_active && !include_pane_header) {
        up |= pressed(app, KEY_BACKSPACE) || pressed(app, KEY_LEFT);
        move = pressed(app, KEY_DOWN)-pressed(app, KEY_UP);
        activate = key_went_down(&app->input, KEY_ENTER) || key_went_down(&app->input, KEY_RIGHT);
    }
    if (root || (up && dir.size)) {
        int end = basename_at(dir)-1;
        String8 target = str8_lit(".");
        if (!root && end > 0) target = str8(dir.str, (u64)end);
        send_path(api, "cd ", target);
        st->cursor = st->files_offset = activate = move = 0;
    }
    if (move || activate || root || up) st->files_px = st->files_velocity = 0;
    if (move != 0) {
        if (st->cursor < 0) st->cursor = (move > 0) ? 0 : Max(0, count - 1);
        else st->cursor = Clamp(0, st->cursor + move, Max(0, count - 1));
    } else if (st->cursor >= count) {
        st->cursor = count > 0 ? count - 1 : -1;
    }
    if ((move || activate) && st->cursor >= 0) st->files_offset = Clamp(st->cursor-rows+1, st->files_offset, st->cursor);
    Thumb thumb = scroll(app, st, FilesDrag, pane_x+width, pane_y+34, Max(1, height-56), count*24, 24,
                         hovered, &st->files_offset, &st->files_px, &st->files_velocity);
    UIWidget *area = ui_row(app, "area");
    style(area, 0, 0, 0, PANEL_BG);
    ui_begin(app, area);
    int first = st->files_offset, end = Min(count, first+rows+2);
    UIWidget *list = ui_column(app, "list");
    style(list, 0, 0, 0, PANEL_BG);
    list->scroll_y = (int)st->files_px;
    ui_begin(app, list);
    int clicked_any_row = 0;
    if (!count) ui_label(app, "empty", "  Empty folder")->color = MUTED_FG;
    for (int i = first; i < end; ++i) {
        const char *name = v->entries[i].name;
        int folder = v->entries[i].directory;
        char path[1281];
        StrBuf buf = sb_from_buf(path, sizeof(path));
        if (dir.size) {
            sb_str8(&buf, dir);
            sb_char(&buf, '/');
        }
        sb_cstr(&buf, name);
        int selected = !folder && v->selected[0] && cstr_match(path, v->selected);
        UIWidget *b = ui_button(app, path, "%s %s", folder ? "\xe2\x96\xb8" : "  ", name);
        style(b, 0, 24, 6, PANEL_BG);
        b->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
        const UITheme *t = ui_theme();
        if (folder) b->color = t->focus_border;
        if (i == st->cursor) b->background = t->row_hover;
        if (selected) {
            b->background = t->accent_fill;
            b->color = t->text_on_accent;
        }
        if (locked) b->flags |= UI_DISABLED;
        if (ui_clicked(app, b) || (activate && i == st->cursor && (folder || !pressed(app, KEY_RIGHT)))) {
            clicked_any_row = 1;
            send_path(api, folder ? "cd " : "select ", sb_str(&buf));
            if (folder) {
                st->cursor = st->files_offset = 0;
                st->files_px = st->files_velocity = 0;
            }
            else {
                st->anchor = st->caret = st->finding = 0;
                st->cursor = i;
                st->source_offset = 0;
                st->source_px = st->source_velocity = 0;
            }
            activate = 0;
        }
    }
    if (hovered && !locked && !clicked_any_row &&
        mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) &&
        app->input.mouse_x >= (f32)pane_x && app->input.mouse_x < (f32)(pane_x + width - Bar) &&
        app->input.mouse_y >= (f32)(pane_y + 34) && app->input.mouse_y < (f32)(pane_y + height - 22)) {
        st->cursor = -1;
    }
    ui_end(app);
    scrollbar(app, thumb);
    ui_end(app);
    UIWidget *range = ui_label(app, "range", " %d-%d of %d", count ? first+1 : 0, end, count);
    style(range, 0, 22, 3, PANEL_BG);
    range->color = MUTED_FG;
}

enum {
    MODAL_NONE = 0,
    MODAL_OPEN_PROJECT = 1,
    MODAL_QUICK_JUMP = 2,
    MODAL_COMMAND_PALETTE = 3,
    MODAL_CONFIRM = 4,
};
enum {
    CONFIRM_ACTION_NONE = 0,
    CONFIRM_ACTION_RESET_INI = 1,
};
static void confirm_modal_open(AppState *st, int action_id);
static void palette_open_with_query(AppState *state, int modal_mode, const char *initial_query);

#include "modal_input.h"
#include "picker.h"
#include "tokenize.h"
#include "source.h"
#include "treemap_bridge.h"
#include "settings_schema.h"
#include "options_drawer.h"
#include "diff_view.h"
#include "table_view.h"
#include "decision_view.h"
#include "palette.h"
#include "confirm_modal.h"
#include "action_dispatch.h"

static void sync_tokens(AppState *st, const ProjectView *v) {
    int len = v->selected[0] ? (int)v->length : 0;
    tok_rebuild(v);
    if (st->tok_revision != v->revision || !len) {
        st->tok_revision = len ? v->revision : 0;
        st->tok_total    = g_tokens.stats.total;
        st->tok_keywords = g_tokens.stats.keywords;
        st->tok_idents   = g_tokens.stats.idents;
        st->tok_numbers  = g_tokens.stats.numbers;
        st->tok_strings  = g_tokens.stats.strings;
        st->tok_comments = g_tokens.stats.comments;
        st->tok_preproc  = g_tokens.stats.preproc;
        st->tok_punct    = g_tokens.stats.punct;
    }
}

static void handle_project_open_result(App *app, AppState *st, const ProjectView *v) {
    if (!st->pending || v->revision == st->open_revision || !v->open_result) return;
    st->pending = 0;
    st->failed = v->open_result < 0;
    if (st->failed) return;
    st->anchor = st->caret = st->finding = 0;
    st->modal = st->cursor = st->files_offset = st->source_offset = 0;
    st->treemap_zoom = 0;
    st->treemap_hover = -1;
    st->hidden_count = 0;
    st->nav_len = 0;
    st->nav_pos = 0;
    st->decision_selected = -1;
    st->decision_anchor = -1;
    st->decision_editing = 0;
    st->decision_sel_mask = 0;
    st->decision_scope_synced = 0;
    st->decision_tx = 0;
    st->decision_tx_seq = 0;
    g_dec_tx_last_state = 0;
    g_dec_tx_last_view = 0;
    st->pending_source_line = 0;
    st->pending_source_path[0] = '\0';
    g_dec_live_scope_sent = -1;
    for (int index = 0; index < PANE_MAX; ++index) {
        st->pane_zoom[index] = 0;
        st->pane_scroll[index] = 0;
        tm_rpc_sync_pane(app, index, -1, -1, 0, -1, -1, 0);
    }
    tm_rpc_set_hidden(app, 0, st->hidden_nodes, 0);
}

static void draw_top_toolbar_and_shortcuts(App *app, AppState *st, const ProjectAPI *api) {
    const ProjectView *v = api->view;
    int toolbar_w = app->input.screen_w;
    int compact_tb = toolbar_w < 860;
    int narrow_tb = toolbar_w < 640;

    band(app, "toolbar", 36, 6);
    UIWidget *open_btn = ui_button(app, "open", compact_tb ? "Open" : "Open  Ctrl+O");
    open_btn->tooltip = "Open a project folder (Ctrl+O)";
    int open = btn_secondary(app, open_btn, compact_tb ? 56 : 108, st->modal);
    int recent = 0;
    if (!narrow_tb) {
        UIWidget *recent_btn = ui_button(app, "recent", "Recent");
        recent_btn->tooltip = "Switch to a recently opened project (Ctrl+O)";
        recent = btn_quiet(app, recent_btn, 62, 0, st->modal);
    }
    UIWidget *path = ui_label(app, "root", "%s", v->root);
    style(path, 0, 24, 6, CHROME_BG);
    path->flags &= ~(u32)UI_DRAW_BACKGROUND;
    path->flags |= UI_ELLIPSIS;
    path->color = MUTED_FG;
    ui_tooltip(app, path, "Project root: %s", v->root);

    int decisions_open = pane_find_view(st, VIEW_DECISIONS) >= 0;
    DecisionDataSource top_dec;
    decision_resolve_source(app, v, &top_dec);
    char inbox_label[32];
    if (top_dec.pending_count > 0) cstr_fmt(inbox_label, sizeof inbox_label, "Inbox (%d)", top_dec.pending_count);
    else cstr_fmt(inbox_label, sizeof inbox_label, "Inbox");
    UIWidget *inbox_btn = ui_button(app, "decisions_toggle", "%s", inbox_label);
    ui_tooltip(app, inbox_btn,
               "Toggle Agent Decision & Assumption Inbox (Ctrl+D)\n%d pending \xc2\xb7 %d redir \xc2\xb7 %d explain \xc2\xb7 %d locked",
               top_dec.pending_count, top_dec.rejected_count,
               top_dec.explain_count, top_dec.locked_count);
    int toggle_inbox = btn_quiet(app, inbox_btn, narrow_tb ? 72 : 84, decisions_open, st->modal);
    if (top_dec.pending_count > 0 && !st->modal) {
        inbox_btn->color = ui_theme()->warn;
    }

    const HostControlView *hcv = (app->host && app->host->control) ? app->host->control->view : NULL;
    int hc_open = view_find_plugin_kind("host_control") >= 0 &&
                  pane_find_view(st, view_find_plugin_kind("host_control")) >= 0;
    int hc_has_err = (hcv && (hcv->last_error_detail[0] || hcv->preview_error[0]));
    UIWidget *host_btn = ui_button(app, "host_control_toggle", hc_has_err ? "Host !" : "Host");
    host_btn->tooltip = "Host Control Panel: apps, live preview, new OS windows & event log\nShift+Click: Host Overlay (Ctrl+Alt+P)";
    int toggle_host = btn_quiet(app, host_btn, narrow_tb ? 46 : 56, hc_open, st->modal);
    if (hc_has_err && !st->modal) {
        host_btn->color = ui_theme()->err;
    }

    const UpdaterAPI *uapi = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdaterView *uview = uapi ? uapi->view : NULL;
    const UpdateServerView *usview = uapi ? uapi->server_view : NULL;
    int toggle_upd_pill = 0;
    if (uview && (uview->state == UPDATER_AVAILABLE || uview->state == UPDATER_DOWNLOADING ||
                  uview->state == UPDATER_READY_RESTART)) {
        char ulbl[48];
        if (uview->state == UPDATER_READY_RESTART) {
            cstr_fmt(ulbl, sizeof(ulbl), "Restart v%s", uview->available_version);
        } else if (uview->state == UPDATER_DOWNLOADING) {
            i32 pct = uview->download_total > 0
                ? (i32)((uview->download_bytes * 100u) / uview->download_total)
                : 0;
            cstr_fmt(ulbl, sizeof(ulbl), "Updating %d%%", pct);
        } else {
            cstr_fmt(ulbl, sizeof(ulbl), "Update v%s", uview->available_version);
        }
        UIWidget *upd_btn = ui_button(app, "updater_pill", "%s", ulbl);
        upd_btn->tooltip = "Click to download or apply signed update";
        toggle_upd_pill = btn_quiet(app, upd_btn, 96, uview->state == UPDATER_READY_RESTART, st->modal);
        upd_btn->color = ui_theme()->ok;
    }
    int toggle_srv_pill = 0;
    if (usview && usview->running) {
        UIWidget *srv_btn = ui_button(app, "update_srv_pill", ":%u", (u32)usview->port);
        srv_btn->tooltip = "Self-hosted Update Server is live — click to open panel";
        toggle_srv_pill = btn_quiet(app, srv_btn, 58, 0, st->modal);
        srv_btn->color = ui_theme()->ok;
    }

    UIWidget *opt_btn = ui_button(app, "options_toggle", narrow_tb ? "Opt" : "Options");
    opt_btn->tooltip = "Live options & managerc.ini settings (Ctrl+,)";
    int toggle_opt = btn_quiet(app, opt_btn, narrow_tb ? 46 : 68, st->options_open, st->modal);
    ui_end(app);

    u32 ctx = action_build_context(st, v, st->active_pane, target_none());
    if (app->host && app->host->control && app->host->control->preview_is_focused &&
        app->host->control->preview_is_focused()) {
        ctx |= CTX_EMBEDDED_FOCUS;
    }
    if (toggle_upd_pill && uapi && uview) {
        if (uview->state == UPDATER_READY_RESTART && uapi->apply_and_restart) uapi->apply_and_restart();
        else if (uview->state == UPDATER_AVAILABLE && uapi->download) uapi->download();
    } else if (toggle_srv_pill) {
        pane_open_or_focus_plugin(app, st, api, "update_server");
    } else if (toggle_host) {
        if ((app->input.modifiers & MODIFIER_SHIFT) && app->host && app->host->control &&
            app->host->control->open_overlay) {
            app->host->control->open_overlay();
        } else {
            pane_open_or_focus_plugin(app, st, api, "host_control");
        }
    } else if (toggle_opt) {
        action_dispatch(app, st, api, ctx, (ActionInvocation){ .verb = ACT_TOGGLE_OPTIONS, .source_pane = st->active_pane });
    } else if (toggle_inbox) {
        action_dispatch(app, st, api, ctx, (ActionInvocation){ .verb = ACT_TOGGLE_DECISIONS, .source_pane = st->active_pane });
    } else if (open || recent) {
        action_dispatch(app, st, api, ctx, (ActionInvocation){ .verb = ACT_OPEN_PROJECT, .source_pane = st->active_pane });
    } else {
        KeymapBinding kb;
        if (keymap_resolve(app, ctx, &kb)) {
            ActionInvocation inv = {
                .verb = (ActionId)kb.verb,
                .placement = (ActionPlacement)kb.placement,
                .target = target_none(),
                .source_pane = st->active_pane,
                .arg = kb.arg,
            };
            action_dispatch(app, st, api, ctx, inv);
        }
    }
}

static void handle_workspace_splits_and_focus(App *app, AppState *st,
                                              int width, int height, int workspace_locked,
                                              int pointer_blocked, int inside, int mx, int my,
                                              int *out_split, int *out_div1_x,
                                              int *out_divider_hit, int *out_hit_split_node) {
    int inner_w = Max(1, width - 20);
    int maximum = Max(1, inner_w - Divider - 220), minimum = Min(120, maximum);
    int split = st->hide_file_rail ? 0 : Clamp(minimum, st->split ? st->split : Min(280, width / 4), maximum);
    int remain = st->hide_file_rail ? inner_w : Max(1, inner_w - split - Divider);

    int down = mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
    int held = mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
    if (st->modal || (!down && !held)) {
        if (st->drag == SplitDrag || st->drag == SourceSplitDrag || st->float_drag_mode != 0) undo_commit(app);
        st->drag = 0;
        st->pane_drag_node = -1;
        st->float_drag_pane = -1;
        st->float_drag_mode = 0;
    }
    int div1_x = st->hide_file_rail ? 10 : (10 + split);
    int ws_x = st->hide_file_rail ? 10 : (div1_x + Divider);
    pane_compute_layout(st, ws_x, 47, remain, height);
    pane_clamp_floating(st, 10, 47, inner_w, height);

    int hit_float = (!workspace_locked && !pointer_blocked && inside) ? pane_hit_floating(st, mx, my) : -1;
    int tiled_occluded = (hit_float >= 0) || (st->float_drag_mode != 0);

    if (hit_float >= 0 && down && !pointer_blocked && g_pane_overflow_open < 0) {
        pane_raise_floating(st, hit_float);
        st->active_pane = hit_float;
        st->source_focus = (st->pane_view[hit_float] == VIEW_SOURCE);
        int fx = st->pane_float_x[hit_float];
        int fy = st->pane_float_y[hit_float];
        int fw = st->pane_float_w[hit_float];
        int fh = st->pane_float_h[hit_float];
        int top_h = PANE_HEADER_HEIGHT + (pane_tab_count(st, hit_float) >= 2 ? PANE_TAB_HEIGHT : 0) + 2;
        int on_r = (mx >= fx + fw - 8);
        int on_b = (my >= fy + fh - 8);
        int mode = 0;
        if (on_r && on_b) mode = 4;
        else if (on_r) mode = 2;
        else if (on_b) mode = 3;
        else if (my < fy + top_h && !ui_has_hover(app)) mode = 1;
        if (mode != 0) {
            undo_push(app, &st->pane_float_x[hit_float], sizeof(st->pane_float_x[hit_float]));
            undo_push(app, &st->pane_float_y[hit_float], sizeof(st->pane_float_y[hit_float]));
            undo_push(app, &st->pane_float_w[hit_float], sizeof(st->pane_float_w[hit_float]));
            undo_push(app, &st->pane_float_h[hit_float], sizeof(st->pane_float_h[hit_float]));
            st->float_drag_pane = hit_float;
            st->float_drag_mode = mode;
            st->float_drag_ox = mx - fx;
            st->float_drag_oy = my - fy;
            st->float_drag_ow = fw - mx;
            st->float_drag_oh = fh - my;
        }
    }

    if (st->float_drag_mode != 0 && st->float_drag_pane >= 0 && st->float_drag_pane < PANE_MAX &&
        st->pane_kind[st->float_drag_pane] == PANE_FLOATING) {
        int fp = st->float_drag_pane;
        int max_w = Max(260, inner_w - 16);
        int max_h = Max(180, height - 16);
        if (st->float_drag_mode == 1) {
            int fw = st->pane_float_w[fp];
            int fh = st->pane_float_h[fp];
            st->pane_float_x[fp] = Clamp(14, mx - st->float_drag_ox, Max(14, 10 + inner_w - fw - 4));
            st->pane_float_y[fp] = Clamp(51, my - st->float_drag_oy, Max(51, 47 + height - fh - 4));
        } else {
            if (st->float_drag_mode == 2 || st->float_drag_mode == 4) {
                int nw = Clamp(260, mx + st->float_drag_ow, Min(max_w, 10 + inner_w - st->pane_float_x[fp] - 4));
                st->pane_float_w[fp] = nw;
            }
            if (st->float_drag_mode == 3 || st->float_drag_mode == 4) {
                int nh = Clamp(180, my + st->float_drag_oh, Min(max_h, 47 + height - st->pane_float_y[fp] - 4));
                st->pane_float_h[fp] = nh;
            }
        }
    }

    int divider = !st->hide_file_rail && inside && !tiled_occluded && mx >= div1_x && mx < div1_x + Divider;
    int hit_split_node = -1;
    if (!tiled_occluded) {
        for (int index = 0; index < g_workspace.split_count; ++index) {
            int snode = g_workspace.split_order[index];
            if (inside &&
                mx >= g_workspace.div_x[snode] && mx < g_workspace.div_x[snode] + g_workspace.div_w[snode] &&
                my >= g_workspace.div_y[snode] && my < g_workspace.div_y[snode] + g_workspace.div_h[snode]) {
                hit_split_node = snode;
                break;
            }
        }
    }

    if (divider && down) {
        st->drag = SplitDrag;
        st->grab = mx - split;
        undo_push(app, &st->split, sizeof(st->split));
    } else if (hit_split_node >= 0 && down) {
        st->drag = SourceSplitDrag;
        st->pane_drag_node = hit_split_node;
        undo_push(app, &st->pane_ratio[hit_split_node], sizeof(st->pane_ratio[hit_split_node]));
        undo_push(app, &st->source_split, sizeof(st->source_split));
    }

    if (st->drag == SplitDrag) {
        int next = Clamp(minimum, mx - st->grab, maximum);
        if (next != split) {
            split = st->split = next;
            remain = Max(1, inner_w - split - Divider);
            div1_x = 10 + split;
            ws_x = div1_x + Divider;
            pane_compute_layout(st, ws_x, 47, remain, height);
        }
    } else if (st->drag == SourceSplitDrag && st->pane_drag_node >= 0 && st->pane_drag_node < PANE_MAX) {
        int snode = st->pane_drag_node;
        int skind = st->pane_kind[snode];
        if (skind == PANE_SPLIT_H) {
            int usable = Max(2, g_workspace.rect_w[snode] - Divider);
            int rel_x = mx - g_workspace.rect_x[snode] - Divider / 2;
            st->pane_ratio[snode] = Clamp(0.15f, (float)rel_x / (float)usable, 0.85f);
            int right_child = st->pane_right[snode];
            if (snode == st->pane_root && right_child >= 0 && right_child < PANE_MAX &&
                st->pane_kind[right_child] == PANE_LEAF && st->pane_view[right_child] == VIEW_SOURCE) {
                int left_w = (int)((float)usable * st->pane_ratio[snode] + 0.5f);
                st->source_split = Max(200, usable - left_w);
            }
            pane_compute_layout(st, ws_x, 47, remain, height);
        } else if (skind == PANE_SPLIT_V) {
            int usable = Max(2, g_workspace.rect_h[snode] - Divider);
            int rel_y = my - g_workspace.rect_y[snode] - Divider / 2;
            st->pane_ratio[snode] = Clamp(0.15f, (float)rel_y / (float)usable, 0.85f);
            pane_compute_layout(st, ws_x, 47, remain, height);
        }
    }

    if (st->float_drag_mode != 0) {
        if (st->float_drag_mode == 1) ui_set_cursor(app, UI_CURSOR_MOVE);
        else if (st->float_drag_mode == 2) ui_set_cursor(app, UI_CURSOR_RESIZE_EW);
        else if (st->float_drag_mode == 3) ui_set_cursor(app, UI_CURSOR_RESIZE_NS);
        else if (st->float_drag_mode == 4) ui_set_cursor(app, UI_CURSOR_RESIZE_NWSE);
    } else if (hit_float >= 0 && !pointer_blocked && g_pane_overflow_open < 0) {
        int fx = st->pane_float_x[hit_float];
        int fy = st->pane_float_y[hit_float];
        int fw = st->pane_float_w[hit_float];
        int fh = st->pane_float_h[hit_float];
        int on_r = (mx >= fx + fw - 8);
        int on_b = (my >= fy + fh - 8);
        if (on_r && on_b) ui_set_cursor(app, UI_CURSOR_RESIZE_NWSE);
        else if (on_r) ui_set_cursor(app, UI_CURSOR_RESIZE_EW);
        else if (on_b) ui_set_cursor(app, UI_CURSOR_RESIZE_NS);
    } else if (st->drag == SplitDrag || divider) {
        ui_set_cursor(app, UI_CURSOR_RESIZE_EW);
    } else if (st->drag == SourceSplitDrag && st->pane_drag_node >= 0 && st->pane_drag_node < PANE_MAX) {
        ui_set_cursor(app, st->pane_kind[st->pane_drag_node] == PANE_SPLIT_H
                               ? UI_CURSOR_RESIZE_EW : UI_CURSOR_RESIZE_NS);
    } else if (hit_split_node >= 0 && hit_split_node < PANE_MAX) {
        ui_set_cursor(app, st->pane_kind[hit_split_node] == PANE_SPLIT_H
                               ? UI_CURSOR_RESIZE_EW : UI_CURSOR_RESIZE_NS);
    }

    if (!workspace_locked && !pointer_blocked && down && g_pane_overflow_open < 0) {
        if (inside && (hit_float >= 0 || (mx >= div1_x && !divider && hit_split_node < 0))) st->cursor = -1;
    }
    if (inside && !tiled_occluded && down && !divider && hit_split_node < 0) {
        if (mx < div1_x) {
            st->source_focus = 0;
        } else {
            for (int index = 0; index < g_workspace.leaf_count; ++index) {
                int leaf = g_workspace.leaf_order[index];
                if (mx >= g_workspace.rect_x[leaf] && mx < g_workspace.rect_x[leaf] + g_workspace.rect_w[leaf] &&
                    my >= g_workspace.rect_y[leaf] && my < g_workspace.rect_y[leaf] + g_workspace.rect_h[leaf]) {
                    st->active_pane = leaf;
                    st->source_focus = (st->pane_view[leaf] == VIEW_SOURCE);
                    break;
                }
            }
        }
    }
    *out_split = split;
    *out_div1_x = div1_x;
    *out_divider_hit = divider;
    *out_hit_split_node = hit_split_node;
}

static void draw_pane_leaf_content(App *app, AppState *st, const ProjectAPI *api,
                                   int node, int px, int py, int pw, int ph,
                                   int is_floating, int pane_hov, int workspace_locked,
                                   int pointer_blocked, int primary_tm,
                                   PaneHeaderAction *out_act, PaneTabStripAction *out_tab_act,
                                   int *io_any_plugin_redraw) {
    int live_view = Clamp(0, st->pane_preview_view[node], Max(VIEW_KIND_COUNT, g_view_registry.total_views) - 1);
    int is_active = (st->active_pane == node && (st->pane_leaf_count > 1 || is_floating));
    PanelChromeColors chrome = panel_chrome_resolve(g_panel_chrome_live, is_active, is_floating);
    int pad = chrome.frame_pad;

    char pkey[64];
    pane_make_key(pkey, node, is_floating ? "float" : "leaf");
    UIWidget *leaf_box = ui_column(app, pkey);
    style(leaf_box, pw, ph, pad, live_view == VIEW_SOURCE ? SUNKEN_BG : PANEL_BG);
    leaf_box->border = chrome.frame_border;
    if (is_floating) {
        leaf_box->flags |= UI_FLOATING | UI_SHADOW;
        leaf_box->x = px;
        leaf_box->y = py;
        leaf_box->radius = 4.0f;
        ui_custom_draw(app, leaf_box, pane_floating_grip_draw, &is_active, sizeof is_active);
    }
    ui_begin(app, leaf_box);

    int ix = px + pad;
    int iy = py + pad;
    int iw = Max(1, pw - pad * 2);
    int ih = Max(1, ph - pad * 2);
    int tab_h = (pane_tab_count(st, node) >= 2) ? PANE_TAB_HEIGHT : 0;
    PaneTabStripAction tab_act = pane_draw_tab_strip(app, st, api, node, ix, iw, workspace_locked);
    int cy = iy + tab_h;
    int ch = Max(1, ih - tab_h);

    PaneHeaderAction act = {0};
    if (live_view >= VIEW_KIND_COUNT) {
        const char *pname = view_plugin_name_for_kind(live_view);
        int is_tm = pname && cstr_match(pname, "treemap");
        pane_header_begin(app, st, node, iw, workspace_locked);
        int drew_hdr = 0;
        if (pname && app->host && app->host->plugin_draw_header) {
            int inline_splits = pane_show_inline_splits(st, node, iw);
            int need_ov = pane_overflow_std_count(st, node, iw) > 0;
            PluginPaneHeaderParams hp = {
                .instance_id = (u32)node,
                .pane_x = ix,
                .pane_y = cy,
                .pane_w = iw,
                .middle_budget = pane_plugin_middle_budget(app, st, node, iw, live_view, need_ov),
                .locked = workspace_locked,
                .is_primary = (node == primary_tm),
                .inline_splits = inline_splits,
            };
            drew_hdr = app->host->plugin_draw_header(pname, app, &hp);
        }
        if (!drew_hdr) {
            UIWidget *plg_spacer = ui_label(app, "plg_sp", "");
            plg_spacer->width = ui_fill();
            plg_spacer->height = ui_px(24);
        }
        act = pane_header_end(app, st, node, iw, workspace_locked, 0);
        if (act.overflow_open) {
            PaneOverflowMenu ov = pane_overflow_begin(app, st, node, ix, cy, iw, 0);
            pane_overflow_end(app, st, &ov, &act);
        }
        if (pname && app->host) {
            if (app->host->plugin_draw_pane_ex) {
                PluginPaneParams pp = {
                    .x = ix,
                    .y = cy + PANE_HEADER_HEIGHT,
                    .w = iw,
                    .h = Max(1, ch - PANE_HEADER_HEIGHT),
                    .instance_id = (u32)node,
                    .hovered = pane_hov,
                    .locked = workspace_locked,
                    .is_primary = (node == primary_tm),
                    .can_interact = (pane_hov && !workspace_locked && !pointer_blocked && !st->drag && !st->float_drag_mode) ? 1 : 0,
                    .want_redraw = 0,
                };
                app->host->plugin_draw_pane_ex(pname, app, &pp);
                if (pp.want_redraw && io_any_plugin_redraw) *io_any_plugin_redraw = 1;
            } else if (app->host->plugin_draw_pane) {
                app->host->plugin_draw_pane(pname, app, ix, cy + PANE_HEADER_HEIGHT,
                                            iw, Max(1, ch - PANE_HEADER_HEIGHT), pane_hov, workspace_locked);
            }
            if (is_tm) {
                tm_bridge_consume_pane(app, st, api, node, node == primary_tm);
            }
        }
    } else if (live_view == VIEW_SOURCE) {
        g_drew_source_this_frame = 1;
        act = source(app, st, api, node, ix, cy, iw, ch, pane_hov, workspace_locked);
    } else if (live_view == VIEW_GIT_DIFF) {
        act = diff_view_pane(app, st, api, node, ix, cy, iw, ch, pane_hov, workspace_locked);
    } else if (live_view == VIEW_METRICS_TABLE) {
        act = table_view_pane(app, st, api, node, ix, cy, iw, ch, pane_hov, workspace_locked);
    } else if (live_view == VIEW_DECISIONS) {
        act = decision_view_pane(app, st, api, node, ix, cy, iw, ch, pane_hov, workspace_locked);
    } else {
        g_drew_files_this_frame = 1;
        files(app, st, api, ix, cy, iw, ch, pane_hov, workspace_locked, 1, node, &act);
    }
    ui_end(app);
    if (out_act) *out_act = act;
    if (out_tab_act) *out_tab_act = tab_act;
}

static void draw_pane_tree(App *app, AppState *st, const ProjectAPI *api,
                           int primary_tm, int hit_split_node,
                           int inside, int mx, int my,
                           int workspace_locked, int pointer_blocked,
                           int *out_any_plugin_redraw) {
    int any_plugin_redraw = 0;
    int pending_action_pane = -1;
    PaneHeaderAction pending_action = {0};
    int pending_tab_pane = -1;
    PaneTabStripAction pending_tab_act = { .activate_tab = -1, .close_tab = -1, .new_tab = 0, .reorder_tab = -1, .reorder_pos = -1 };
    int hit_float = (!workspace_locked && !pointer_blocked && inside) ? pane_hit_floating(st, mx, my) : -1;

    int emit_node[PANE_MAX * 4];
    u8 emit_phase[PANE_MAX * 4];
    int emit_top = 0;
    emit_node[emit_top] = st->pane_root;
    emit_phase[emit_top++] = 0;

    int emit_guard = 0;
    while (emit_top > 0) {
        FASTC_ASSERT(emit_guard++ < PANE_MAX * 8);
        int node = emit_node[--emit_top];
        u8 phase = emit_phase[emit_top];
        FASTC_ASSERT(node >= 0 && node < PANE_MAX);
        int kind = st->pane_kind[node];

        if (phase == 2) {
            ui_end(app);
            continue;
        }
        if (phase == 1) {
            char dkey[64];
            pane_make_key(dkey, node, "div");
            int is_vert = (kind == PANE_SPLIT_H);
            PaneSplitterDraw split_draw = {
                .hot = (hit_split_node == node) || (st->drag == SourceSplitDrag && st->pane_drag_node == node),
                .vertical = is_vert,
            };
            UIWidget *div_widget = ui_column(app, dkey);
            style(div_widget, is_vert ? Divider : g_workspace.rect_w[node],
                  is_vert ? g_workspace.rect_h[node] : Divider, 0, PANEL_BG);
            ui_custom_draw(app, div_widget, pane_splitter_draw, &split_draw, sizeof(split_draw));
            continue;
        }

        if (kind == PANE_LEAF) {
            int px = g_workspace.rect_x[node], py = g_workspace.rect_y[node];
            int pw = g_workspace.rect_w[node], ph = g_workspace.rect_h[node];
            int pane_hov = inside && hit_float < 0 && mx >= px && mx < px + pw && my >= py && my < py + ph;
            PaneHeaderAction act = {0};
            PaneTabStripAction tact = { .activate_tab = -1, .close_tab = -1, .new_tab = 0, .reorder_tab = -1, .reorder_pos = -1 };
            draw_pane_leaf_content(app, st, api, node, px, py, pw, ph, 0, pane_hov,
                                   workspace_locked, pointer_blocked, primary_tm,
                                   &act, &tact, &any_plugin_redraw);
            if ((act.split_h || act.split_v || act.close_pane || act.new_tab || act.float_or_dock) && pending_action_pane < 0) {
                pending_action_pane = node;
                pending_action = act;
            }
            if ((tact.activate_tab >= 0 || tact.close_tab >= 0 || tact.new_tab || tact.reorder_tab >= 0) && pending_tab_pane < 0) {
                pending_tab_pane = node;
                pending_tab_act = tact;
            }
        } else if (kind == PANE_SPLIT_H || kind == PANE_SPLIT_V) {
            char skey[64];
            pane_make_key(skey, node, "split");
            UIWidget *split_box = (kind == PANE_SPLIT_H) ? ui_row(app, skey) : ui_column(app, skey);
            style(split_box, g_workspace.rect_w[node], g_workspace.rect_h[node], 0, SEAM_BG);
            split_box->gap = 0;
            ui_begin(app, split_box);
            FASTC_ASSERT(emit_top + 4 <= PANE_MAX * 4);
            emit_node[emit_top] = node;
            emit_phase[emit_top++] = 2;
            emit_node[emit_top] = st->pane_right[node];
            emit_phase[emit_top++] = 0;
            emit_node[emit_top] = node;
            emit_phase[emit_top++] = 1;
            emit_node[emit_top] = st->pane_left[node];
            emit_phase[emit_top++] = 0;
        }
    }

    /* Emit Layer-1 floating workspace panes in ascending z-order (frontmost last). */
    int fpanes[PANE_MAX];
    int fcnt = pane_collect_floating_sorted(st, fpanes);
    for (int i = 0; i < fcnt; ++i) {
        int fp = fpanes[i];
        int fx = st->pane_float_x[fp], fy = st->pane_float_y[fp];
        int fw = st->pane_float_w[fp], fh = st->pane_float_h[fp];
        int pane_hov = inside && (hit_float == fp);
        PaneHeaderAction act = {0};
        PaneTabStripAction tact = { .activate_tab = -1, .close_tab = -1, .new_tab = 0, .reorder_tab = -1, .reorder_pos = -1 };
        draw_pane_leaf_content(app, st, api, fp, fx, fy, fw, fh, 1, pane_hov,
                               workspace_locked, pointer_blocked, primary_tm,
                               &act, &tact, &any_plugin_redraw);
        if ((act.split_h || act.split_v || act.close_pane || act.new_tab || act.float_or_dock) && pending_action_pane < 0) {
            pending_action_pane = fp;
            pending_action = act;
        }
        if ((tact.activate_tab >= 0 || tact.close_tab >= 0 || tact.new_tab || tact.reorder_tab >= 0) && pending_tab_pane < 0) {
            pending_tab_pane = fp;
            pending_tab_act = tact;
        }
    }

    if (pending_action_pane >= 0) {
        pane_apply_header_action(app, st, api, pending_action_pane, pending_action);
    } else if (pending_tab_pane >= 0) {
        if (pending_tab_act.close_tab >= 0) {
            tab_close(app, st, api, pending_tab_pane, pending_tab_act.close_tab);
        } else if (pending_tab_act.new_tab) {
            tab_open_default_in_pane(app, st, api, pending_tab_pane);
        } else if (pending_tab_act.reorder_tab >= 0) {
            tab_reorder_to(app, st, pending_tab_pane, pending_tab_act.reorder_tab, pending_tab_act.reorder_pos);
        } else if (pending_tab_act.activate_tab >= 0) {
            tab_activate(app, st, api, pending_tab_pane, pending_tab_act.activate_tab, 1);
        }
        pane_sync_flags(st);
    } else {
        tm_bridge_apply_deferred(app, st, api);
        pane_sync_flags(st);
    }
    if (g_tab_drag_pane >= 0 && g_tab_drag_tab >= 0) {
        int held = mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
        if (workspace_locked) {
            g_tab_drag_pane = -1;
            g_tab_drag_tab = -1;
            g_tab_drag_detached = 0;
        } else if (g_tab_drag_detached) {
            int dp = -1, dz = TAB_DROP_NONE;
            DrawRect drect = draw_rect(0, 0, 0, 0);
            tab_drag_resolve_drop(st, mx, my, &dp, &dz, &drect);
            if (held) {
                if (dz != TAB_DROP_NONE && drect.w > 4 && drect.h > 4) {
                    UIWidget *ov = ui_column(app, "tab_drop_preview");
                    ov->flags |= UI_FLOATING | UI_POPUP | UI_PASS_THROUGH;
                    ov->x = drect.x;
                    ov->y = drect.y;
                    ov->width = ui_px((f32)drect.w);
                    ov->height = ui_px((f32)drect.h);
                    ui_custom_draw(app, ov, tab_drop_zone_draw, NULL, 0);
                }
            } else {
                tab_drop_execute(app, st, api, g_tab_drag_pane, g_tab_drag_tab, dp, dz);
                g_tab_drag_pane = -1;
                g_tab_drag_tab = -1;
                g_tab_drag_detached = 0;
            }
        } else if (!held) {
            g_tab_drag_pane = -1;
            g_tab_drag_tab = -1;
            g_tab_drag_detached = 0;
        }
    }

    if (out_any_plugin_redraw) *out_any_plugin_redraw = any_plugin_redraw;
}

static void draw_footer_bar(App *app, const AppState *st, const ProjectView *v) {
    band(app, "footer", 24, 0);
    if (app->host && app->host->recorder && app->host->recorder->status &&
        app->host->recorder->status->active) {
        const RecorderStatus *rs = app->host->recorder->status;
        unsigned secs = rs->elapsed_ms / 1000u;
        UIWidget *rec_badge = ui_label(app, "rec_badge", " \xe2\x97\x8f REC %02u:%02u ", secs / 60u, secs % 60u);
        rec_badge->width = ui_text_size();
        rec_badge->height = ui_px(24);
        rec_badge->padding = 6;
        rec_badge->flags |= UI_BOLD;
        rec_badge->color = ui_theme()->err;
        ui_tooltip(app, rec_badge, "Recording %s (%u frames)", rs->output_path, rs->frames_captured);
    }
    char footer_hints[192];
    keymap_format_footer_hints(action_build_context(st, v, st->active_pane, target_none()),
                               footer_hints, (i32)sizeof footer_hints);
    const char *status_msg = *v->status ? v->status
                           : g_tm_bridge.active_readout[0] ? g_tm_bridge.active_readout
                           : footer_hints;
    UIWidget *status = ui_label(app, "status", " %s", status_msg);
    style(status, 0, 24, 6, CHROME_BG);
    status->flags &= ~(u32)UI_DRAW_BACKGROUND;
    status->flags |= UI_ELLIPSIS;
    status->color = g_tm_bridge.active_hover_valid ? LIGHT_FG : MUTED_FG;
    ui_tooltip(app, status, "%s", status_msg);

    if (app->input.screen_w >= 540 && g_tm_bridge.active_git_badge[0]) {
        UIWidget *git_badge = ui_label(app, "footer_git", "%s", g_tm_bridge.active_git_badge);
        git_badge->width = ui_text_size();
        git_badge->height = ui_px(24);
        git_badge->padding = 6;
        git_badge->color = v->git_available ? MUTED_FG : DIM_FG;
    }

    UIWidget *rev = ui_label(app, "revision", "rev %llu  ", v->revision);
    rev->width = ui_text_size();
    rev->height = ui_px(24);
    rev->padding = 6;
    rev->color = DIM_FG;
    ui_tooltip(app, rev, "Snapshot revision %llu\ntree rev %llu  \xc2\xb7  source rev %llu  \xc2\xb7  diff rev %llu",
               v->revision, v->tree_revision, v->source_revision, v->diff_revision);
    ui_end(app);
}

void draw(App *app, AppState *st) {
    const ProjectAPI *api = app->host ? app->host->project : 0;
    UIWidget *root = ui_column(app, "manager");
    style(root, 0, 0, 0, SEAM_BG);
    root->gap = 1;
    ui_begin(app, root);
    if (!api || !api->view || !api->request) {
        ui_label(app, "offline", "Project service unavailable");
        ui_end(app);
        return;
    }

    g_pane_overflow_just_opened = 0;
    if (st->modal) {
        g_pane_overflow_open = -1;
        target_ctx_menu_close();
    }
    const ProjectView *v = api->view;
    sync_tokens(st, v);
    views_refresh_plugins(app);
    viewer_caps_refresh(app);
    pane_ensure_init(st);
    int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
    int def_view = view_default_kind();
    for (int index = 0; index < PANE_MAX; ++index) {
        if (st->pane_kind[index] == PANE_LEAF) {
            if (st->pane_view[index] >= max_views) st->pane_view[index] = def_view;
            if (st->pane_preview_view[index] >= max_views) st->pane_preview_view[index] = st->pane_view[index];
        }
    }
    handle_project_open_result(app, st, v);
    doc_cache_sync_from_view(v);
    decision_tx_sync(st, api);
    options_sync_from_view(app, st, v);
    treemap_preferences_hydrate(app, st, v);

    draw_top_toolbar_and_shortcuts(app, st, api);

    i32 live_metric = st->metric;
    i32 live_color = st->color_mode;
    int modal_was_open = st->modal != MODAL_NONE;
    palette_update_input(app, st, api, &live_metric, &live_color);
    int palette_preview = (st->modal == MODAL_COMMAND_PALETTE) &&
                          (live_metric != st->metric || live_color != st->color_mode);
    int workspace_locked = modal_was_open || (st->modal != MODAL_NONE);
    options_drawer_draw(app, st, api, workspace_locked);
    target_ctx_menu_draw(app, st, api, workspace_locked);

    int width = app->input.screen_w;
    int height = Max(1, (int)app->input.screen_h - 82);
    int mx = (int)app->input.mouse_x, my = (int)app->input.mouse_y;
    int pointer_blocked = options_drawer_contains(app, st, mx, my) ||
                          target_ctx_menu_contains(app, mx, my) || ui_pointer_in_popup(app);
    int inside = !workspace_locked && !pointer_blocked &&
                 app->input.mouse_y >= 47 && app->input.mouse_y < (float)(47 + height);

    int split = 0, div1_x = 0, divider = 0, hit_split_node = -1;
    handle_workspace_splits_and_focus(app, st, width, height, workspace_locked,
                                      pointer_blocked, inside, mx, my,
                                      &split, &div1_x, &divider, &hit_split_node);

    st->treemap_click_age = Min(10.0f, st->treemap_click_age + Clamp(0.0f, app->input.dt, 0.1f));
    int primary_tm = pane_primary_treemap(st);
    tm_bridge_begin_frame(app, st, primary_tm, palette_preview,
                          palette_preview ? live_metric : -1,
                          palette_preview ? live_color : -1,
                          g_pane_overflow_open >= 0 || g_target_ctx_menu.active);

    UIWidget *body = ui_row(app, "workspace");
    style(body, 0, 0, 0, SEAM_BG);
    body->gap = 0;
    if (workspace_locked) body->flags |= UI_DISABLED;
    ui_begin(app, body);
    g_drew_files_this_frame = 0;
    g_drew_source_this_frame = 0;
    if (!st->hide_file_rail) {
        UIWidget *left = ui_column(app, "files");
        style(left, split, 0, 0, PANEL_BG);
        ui_begin(app, left);
        int files_occluded = (!workspace_locked && !pointer_blocked && inside && pane_hit_floating(st, mx, my) >= 0);
        g_drew_files_this_frame = 1;
        files(app, st, api, 10, 47, split, height, inside && !files_occluded && mx >= 10 && mx < div1_x, workspace_locked, 0, -1, 0);
        ui_end(app);
        int div1_hot = divider || st->drag == SplitDrag;
        UIWidget *div1 = ui_column(app, "divider");
        style(div1, Divider, 0, 0, PANEL_BG);
        ui_custom_draw(app, div1, splitter_draw, &div1_hot, sizeof(div1_hot));
    }

    int any_plugin_redraw = 0;
    draw_pane_tree(app, st, api, primary_tm, hit_split_node,
                   inside, mx, my, workspace_locked, pointer_blocked,
                   &any_plugin_redraw);
    if (app->host && app->host->plugin_poll_outbox) {
        char hc_msg[64];
        while (app->host->plugin_poll_outbox("host_control", hc_msg, sizeof(hc_msg))) {
            if (cstr_match(hc_msg, "open_preview")) {
                pane_open_or_focus_plugin(app, st, api, "applet_preview");
            }
        }
    }
    g_tm_find_active = g_tm_bridge.find_active;
    ui_end(app);

    draw_footer_bar(app, st, v);

    int palette_needs_settle = 0;
    if (st->modal == MODAL_OPEN_PROJECT) {
        dialog(app, st, api);
    } else if (st->modal == MODAL_CONFIRM) {
        confirm_modal_draw(app, st, api);
    } else if (st->modal == MODAL_QUICK_JUMP || st->modal == MODAL_COMMAND_PALETTE) {
        int prev_mouse_choice = g_palette.mouse_choice;
        palette_draw(app, st, api);
        palette_needs_settle = (g_palette.mouse_choice != prev_mouse_choice);
    }
    treemap_preferences_flush(st, api);
    if (!g_drew_files_this_frame) st->files_velocity = 0.0f;
    if (!g_drew_source_this_frame) st->source_velocity = 0.0f;
    app->window.event_driven = (st->files_velocity == 0.0f && st->source_velocity == 0.0f &&
                                !st->pending && st->drag == 0 && st->float_drag_mode == 0 &&
                                !palette_needs_settle && st->decision_copied_flash == 0 &&
                                !any_plugin_redraw && !g_theme_changed_frame);
    ui_end(app);
}
