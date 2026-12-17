#include "fastc.h"
#include "project_view.h"
#include "app_state.h"


#define CHROME_BG (mu_Color){30,35,44,255}
#define PANEL_BG  (mu_Color){22,26,33,255}
#define SUNKEN_BG (mu_Color){14,17,22,255}
#define SEAM_BG   (mu_Color){44,51,63,255}
#define EDGE_BG   (mu_Color){42,49,61,255}
#define ACTIVE_BG (mu_Color){44,96,166,255}
#define MUTED_FG  (mu_Color){148,160,178,255}
#define DIM_FG    (mu_Color){98,109,126,255}
#define LIGHT_FG  (mu_Color){230,235,242,255}

void setup(App *app, AppState *st) {
    (void)st;
    app->window.title = "FastC Project Manager";
    app->window.size = (Vec2){1160,800};
    app->window.event_driven = 1;
    app->text.size = 14;
}

static void style(UIWidget *w, int width, int height, int pad, mu_Color bg) {
    w->width = width ? ui_px((float)width) : ui_fill();
    w->height = height ? ui_px((float)height) : ui_fill();
    w->gap = 0;
    w->padding = (float)pad;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = bg;
    w->color = LIGHT_FG;
}

static void band(App *app, const char *key, int height, int pad) {
    UIWidget *w = ui_row(app,key);
    style(w,0,height,pad,CHROME_BG);
    w->gap = 6;
    ui_begin(app,w);
}

static int action(App *app, UIWidget *b, int width, int active, int disabled) {
    style(b,width,24,8,active ? ACTIVE_BG : EDGE_BG);
    b->flags |= UI_RAISED | UI_ELLIPSIS;
    if (active) b->border = (mu_Color){84,142,216,255};
    if (disabled) {
        b->flags |= UI_DISABLED;
        b->color = DIM_FG;
    }
    return ui_clicked(app,b);
}

static void splitter_draw(App *app, mu_Rect b, void *data) {
    int hot = *(int *)data;
    app_rect(app, (F32)b.x, (F32)b.y, (F32)b.w, (F32)b.h, PANEL_BG);
    int cx = b.x + b.w / 2;
    mu_Color line = hot ? (mu_Color){82, 146, 224, 255} : SEAM_BG;
    app_rect(app, (F32)cx, (F32)b.y, hot ? 2.0f : 1.0f, (F32)b.h, line);
    /* Subtle classic desktop grip dots at vertical center. */
    int mid_y = b.y + b.h / 2;
    mu_Color dot = hot ? (mu_Color){164, 206, 250, 255} : (mu_Color){74, 84, 100, 255};
    for (int i = -2; i <= 2; ++i) {
        app_rect(app, (F32)(cx - 1), (F32)(mid_y + i * 5), 2.0f, 2.0f, dot);
    }
}
static int g_div1_hot, g_div2_hot;

static int pressed(App *app, int key) {
    return key_went_down(&app->input,key) || key_repeat(&app->input,key);
}

static void send_path(const ProjectAPI *api, const char *op, String8 path) {
    char cmd[1312];
    StrBuf buf = sb_from_buf(cmd,sizeof(cmd));
    sb_cstr(&buf,op);
    sb_str8(&buf,path);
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
    int limit = Max(0,total-view);
    int size = limit ? Min(view,Max(28,(int)((float)view*view/total))) : view;
    int travel = view-size;
    float pos = *offset*pitch + *px;
    int top = limit ? (int)(travel*Clamp(0.f,pos,(float)limit)/limit+.5f) : 0;
    int my = (int)app->input.mouse_y-y;
    if (hovered && !st->drag && travel && app->input.mouse_x >= right-Bar &&
        my >= 0 && my < view && mouse_button_went_down(&app->input,MOUSE_BUTTON_LEFT)) {
        st->drag = id;
        st->grab = my >= top && my < top+size ? my-top : size/2;
    }
    if (st->drag == id && travel) {
        pos = (float)Clamp(0,my-st->grab,travel)*limit/travel;
        *velocity = 0;
    } else if (!st->modal) {
        float wheel = hovered && !st->drag ? app->input.wheel_y : 0;
        if (*velocity * wheel > 0) *velocity = 0;
        float speed = *velocity-wheel*6*pitch/.09f;
        float next = speed*.09f/(.09f+Clamp(0.f,app->input.dt,.1f));
        if (next > -1 && next < 1) next = 0;
        pos += (speed-next)*.09f;
        *velocity = next;
    }
    if (pos <= 0 || pos >= limit) *velocity = 0;
    pos = Clamp(0.f,pos,(float)limit);
    *offset = (int)pos/pitch;
    *px = pos-*offset*pitch;
    int over_bar = hovered && my >= 0 && my < view && app->input.mouse_x >= right - Bar;
    return (Thumb){limit ? (int)(travel*pos/limit+.5f) : 0, size, (st->drag == id) || over_bar};
}

static void scrollbar(App *app, Thumb t) {
    UIWidget *track = ui_column(app,"track");
    style(track,Bar,0,2,SUNKEN_BG);
    track->border = (mu_Color){34,40,50,255};
    ui_begin(app,track);
    if (t.top) ui_column(app,"before")->height = ui_px(t.top);
    UIWidget *thumb = ui_column(app,"thumb");
    style(thumb,0,Max(16,t.size-4),0,t.hot ? (mu_Color){108,122,144,255} : (mu_Color){68,78,94,255});
    thumb->radius = 3.5f;
    ui_end(app);
}

static void files(App *app, AppState *st, const ProjectAPI *api, int width, int height, int hovered, int locked) {
    const ProjectView *v = api->view;
    String8 dir = str8_cstring(v->directory);
    band(app,"navigation",32,4);
    int root = action(app,ui_button(app,"root","Root"),48,0,locked);
    int up = action(app,ui_button(app,"up","Up"),36,0,locked);
    UIWidget *cwd = ui_label(app,"dir","/%s",v->directory);
    style(cwd,0,24,6,CHROME_BG);
    cwd->flags |= UI_ELLIPSIS;
    cwd->color = MUTED_FG;
    ui_end(app);
    int count = v->entry_count;
    int rows = Clamp(1,(height-56)/24,96);

    int move = 0, activate = 0;
    if (!locked && !st->source_focus) {
        up |= pressed(app,KEY_BACKSPACE) || pressed(app,KEY_LEFT);
        move = pressed(app,KEY_DOWN)-pressed(app,KEY_UP);
        activate = key_went_down(&app->input,KEY_ENTER) || key_went_down(&app->input,KEY_RIGHT);
    }
    if (root || (up && dir.size)) {
        int end = basename_at(dir)-1;
        String8 target = str8_lit(".");
        if (!root && end > 0) target = str8(dir.str,(U64)end);
        send_path(api,"cd ",target);
        st->cursor = st->files_offset = activate = move = 0;
    }
    if (move || activate || root || up) st->files_px = st->files_velocity = 0;
    st->cursor = Clamp(0,st->cursor+move,Max(0,count-1));
    if (move || activate) st->files_offset = Clamp(st->cursor-rows+1,st->files_offset,st->cursor);
    Thumb thumb = scroll(app,st,FilesDrag,10+width,81,Max(1,height-56),count*24,24,
                         hovered,&st->files_offset,&st->files_px,&st->files_velocity);
    UIWidget *area = ui_row(app,"area");
    style(area,0,0,0,PANEL_BG);
    ui_begin(app,area);
    int first = st->files_offset, end = Min(count,first+rows+2);
    UIWidget *list = ui_column(app,"list");
    style(list,0,0,0,PANEL_BG);
    list->scroll_y = (int)st->files_px;
    ui_begin(app,list);
    if (!count) ui_label(app,"empty","  Empty folder")->color = MUTED_FG;
    for (int i = first; i < end; ++i) {
        const char *name = v->entries[i].name;
        int folder = v->entries[i].directory;
        char path[1281];
        StrBuf buf = sb_from_buf(path,sizeof(path));
        if (dir.size) { sb_str8(&buf,dir); sb_char(&buf,'/'); }
        sb_cstr(&buf,name);
        int selected = !folder && cstr_match(path,v->selected);
        UIWidget *b = ui_button(app,path,"%s %s",folder ? "\xe2\x96\xb8" : "  ",name);
        style(b,0,24,6,PANEL_BG);
        b->flags |= UI_ELLIPSIS;
        if (folder) b->color = (mu_Color){142,196,248,255};
        if (i == st->cursor) b->background = (mu_Color){34,40,51,255};
        if (selected) { b->background = ACTIVE_BG; b->color = (mu_Color){244,248,255,255}; }
        if (locked) b->flags |= UI_DISABLED;
        if (ui_clicked(app,b) || (activate && i == st->cursor && (folder || !pressed(app,KEY_RIGHT)))) {
            send_path(api,folder ? "cd " : "select ",sb_str(&buf));
            if (folder) { st->cursor = st->files_offset = 0; st->files_px = st->files_velocity = 0; }
            else { st->anchor = st->caret = st->finding = 0; st->cursor = i; st->source_offset = 0; st->source_px = st->source_velocity = 0; }
            activate = 0;
        }
    }
    ui_end(app);
    scrollbar(app,thumb);
    ui_end(app);
    UIWidget *range = ui_label(app,"range"," %d-%d of %d",count ? first+1 : 0,end,count);
    style(range,0,22,3,PANEL_BG);
    range->color = MUTED_FG;
}

#include "modal_input.h"
#include "picker.h"
#include "tokenize.h"
#include "source.h"
#include "treemap_view.h"
#include "palette.h"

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

void draw(App *app, AppState *st) {
    const ProjectAPI *api = app->host ? app->host->project : 0;
    UIWidget *root = ui_column(app,"manager");
    style(root,0,0,0,SEAM_BG);
    root->gap = 1;
    ui_begin(app,root);
    if (!api || !api->view || !api->request) {
        ui_label(app,"offline","Project service unavailable");
        ui_end(app);
        return;
    }
    const ProjectView *v = api->view;
    sync_tokens(st, v);
    if (st->pending && v->revision != st->open_revision && v->open_result) {
        st->pending = 0;
        st->failed = v->open_result < 0;
        if (!st->failed) {
            st->anchor = st->caret = st->finding = 0;
            st->modal = st->cursor = st->files_offset = st->source_offset = 0;
            st->treemap_zoom = 0;
            st->treemap_hover = -1;
            st->hidden_count = 0;
            st->nav_len = 0;
            st->nav_pos = 0;
        }
    }
    treemap_preferences_hydrate(st, v);
    band(app,"toolbar",36,6);
    int open = action(app,ui_button(app,"open","Open  Ctrl+O"),108,1,st->modal);
    int recent = action(app,ui_button(app,"recent","Recent"),64,0,st->modal);
    UIWidget *path = ui_label(app,"root","%s",v->root);
    style(path,0,24,6,CHROME_BG);
    path->flags |= UI_ELLIPSIS;
    path->color = MUTED_FG;
    UIWidget *clbl = ui_label(app,"color_lbl","Color");
    clbl->width = ui_text_size();
    clbl->height = ui_px(24);
    clbl->padding = 4;
    clbl->color = MUTED_FG;
    S32 live_color = st->color_mode;
    UIWidget *cdd = ui_dropdown(app,"color_mode",&st->color_mode,&live_color,COLOR_LABELS,COLOR_MODE_COUNT);
    style(cdd,126,24,8,EDGE_BG);
    if (st->modal) cdd->flags |= UI_DISABLED;
    st->preview_color = live_color;
    UIWidget *mlbl = ui_label(app,"metric_lbl","Metric");
    mlbl->width = ui_text_size();
    mlbl->height = ui_px(24);
    mlbl->padding = 4;
    mlbl->color = MUTED_FG;
    S32 live_metric = st->metric;
    UIWidget *mdd = ui_dropdown(app,"metric",&st->metric,&live_metric,METRIC_LABELS,METRIC_COUNT);
    style(mdd,126,24,8,EDGE_BG);
    if (st->modal) mdd->flags |= UI_DISABLED;
    st->preview_metric = live_metric;
    int toggle_src = action(app,ui_button(app,"source_toggle",st->show_source ? "Source: On" : "Source"),90,st->show_source,st->modal);
    ui_end(app);

    if (!st->modal && (toggle_src || (key_is_held(&app->input,KEY_CTRL) && key_went_down(&app->input,'e')))) {
        manager_execute_command(app, st, api, CMD_TOGGLE_SOURCE, 0);
    }
    if (!st->modal && (open || recent || (key_is_held(&app->input,KEY_CTRL) && key_went_down(&app->input,'o')))) {
        manager_execute_command(app, st, api, CMD_OPEN_PROJECT, 0);
    }
    int modal_was_open = st->modal != MODAL_NONE;
    if (st->modal != MODAL_OPEN_PROJECT && key_is_held(&app->input, KEY_CTRL) && key_went_down(&app->input, 'p')) {
        int want_mode = key_is_held(&app->input, KEY_SHIFT) ? MODAL_COMMAND_PALETTE : MODAL_QUICK_JUMP;
        palette_open(st, want_mode);
    }
    palette_update_input(app, st, api, &live_metric, &live_color);
    int workspace_locked = modal_was_open || (st->modal != MODAL_NONE);

    int width = app->input.screen_w;
    int height = Max(1,(int)app->input.screen_h-82);
    int inner_w = Max(1,width-20);
    int maximum = Max(1,inner_w-Divider-220), minimum = Min(120,maximum);
    int split = Clamp(minimum,st->split ? st->split : Min(280,width/4),maximum);
    int remain = Max(1,inner_w-split-Divider);

    int src_w = 0, tm_w = remain;
    if (st->show_source) {
        int src_max = Max(1,remain-Divider-200);
        int src_min = Min(200,src_max);
        src_w = Clamp(src_min,st->source_split ? st->source_split : Max(src_min,remain*42/100),src_max);
        tm_w = Max(1,remain-Divider-src_w);
    }

    int inside = !workspace_locked && app->input.mouse_y >= 47 && app->input.mouse_y < (float)(47+height);
    int mx = (int)app->input.mouse_x;
    int down = mouse_button_went_down(&app->input,MOUSE_BUTTON_LEFT);
    if (st->modal || (!down && !mouse_button_is_held(&app->input,MOUSE_BUTTON_LEFT))) {
        if (st->drag == SplitDrag || st->drag == SourceSplitDrag) undo_commit(app);
        st->drag = 0;
    }
    int div1_x = 10+split;
    int div2_x = 10+split+Divider+tm_w;
    int divider = inside && mx >= div1_x && mx < div1_x+Divider;
    int divider2 = st->show_source && inside && mx >= div2_x && mx < div2_x+Divider;
    if (divider && down) {
        st->drag = SplitDrag;
        st->grab = mx-split;
        undo_push(app,&st->split,sizeof(st->split));
    } else if (divider2 && down) {
        st->drag = SourceSplitDrag;
        st->grab = (width-10-mx)-src_w;
        undo_push(app,&st->source_split,sizeof(st->source_split));
    }
    if (st->drag == SplitDrag) {
        int next = Clamp(minimum,mx-st->grab,maximum);
        if (next != split) {
            split = st->split = next;
            remain = Max(1,inner_w-split-Divider);
            if (st->show_source) {
                int src_max = Max(1,remain-Divider-200);
                int src_min = Min(200,src_max);
                src_w = Clamp(src_min,st->source_split ? st->source_split : Max(src_min,remain*42/100),src_max);
                tm_w = Max(1,remain-Divider-src_w);
            } else {
                tm_w = remain;
            }
        }
    } else if (st->drag == SourceSplitDrag && st->show_source) {
        int src_max = Max(1,remain-Divider-200);
        int src_min = Min(200,src_max);
        int next = Clamp(src_min,(width-10-mx)-st->grab,src_max);
        if (next != src_w) {
            src_w = st->source_split = next;
            tm_w = Max(1,remain-Divider-src_w);
        }
    }
    if (inside && down && !divider && !divider2) {
        st->source_focus = st->show_source && mx >= 10+split+Divider+tm_w+Divider;
    }
    if (!workspace_locked && pressed(app,KEY_TAB) && st->show_source) st->source_focus = !st->source_focus;
    if (!workspace_locked && key_is_held(&app->input,KEY_CTRL) && pressed(app,'f')) {
        int was_shown = st->show_source;
        manager_execute_command(app, st, api, CMD_FIND_IN_FILE, 0);
        if (!was_shown && st->show_source) {
            int src_max = Max(1,remain-Divider-200);
            int src_min = Min(200,src_max);
            src_w = Clamp(src_min,st->source_split ? st->source_split : Max(src_min,remain*42/100),src_max);
            tm_w = Max(1,remain-Divider-src_w);
        }
    }

    UIWidget *body = ui_row(app,"workspace");
    style(body,0,0,0,SEAM_BG);
    body->gap = 0;
    if (workspace_locked) body->flags |= UI_DISABLED;
    ui_begin(app,body);
    UIWidget *left = ui_column(app,"files");
    style(left,split,0,0,PANEL_BG);
    ui_begin(app,left);
    files(app,st,api,split,height,inside && mx >= 10 && mx < div1_x,workspace_locked);
    ui_end(app);
    g_div1_hot = divider || st->drag == SplitDrag;
    UIWidget *div1 = ui_column(app,"divider");
    style(div1,Divider,0,0,PANEL_BG);
    div1->custom_draw = splitter_draw;
    div1->draw_data = &g_div1_hot;

    UIWidget *center = ui_column(app,"treemap");
    style(center,st->show_source ? tm_w : 0,0,0,PANEL_BG);
    ui_begin(app,center);
    treemap_pane(app,st,api,10+split+Divider,47,tm_w,height,live_metric,live_color,!workspace_locked && !st->drag);
    ui_end(app);

    if (st->show_source) {
        g_div2_hot = divider2 || st->drag == SourceSplitDrag;
        UIWidget *div2 = ui_column(app,"source_divider");
        style(div2,Divider,0,0,PANEL_BG);
        div2->custom_draw = splitter_draw;
        div2->draw_data = &g_div2_hot;
        UIWidget *right = ui_column(app,"source");
        style(right,0,0,0,SUNKEN_BG);
        ui_begin(app,right);
        int src_left = 10+split+Divider+tm_w+Divider;
        source(app,st,v,src_w,height,inside && mx >= src_left && mx < width-10);
        ui_end(app);
    }
    ui_end(app);
    band(app,"footer",24,0);
    UIWidget *status = ui_label(app,"status"," %s",*v->status ? v->status : "Ctrl+P Jump  \xc2\xb7  Ctrl+Shift+P Commands  \xc2\xb7  Ctrl+E Source  \xc2\xb7  Ctrl+F Find  \xc2\xb7  Right-click / H Hide");
    style(status,0,24,6,CHROME_BG);
    status->flags |= UI_ELLIPSIS;
    status->color = MUTED_FG;
    UIWidget *rev = ui_label(app,"revision","rev %llu  ",v->revision);
    rev->width = ui_text_size();
    rev->height = ui_px(24);
    rev->padding = 6;
    rev->color = DIM_FG;
    ui_end(app);
    int palette_needs_settle = 0;
    if (st->modal == MODAL_OPEN_PROJECT) {
        dialog(app, st, api);
    } else if (st->modal == MODAL_QUICK_JUMP || st->modal == MODAL_COMMAND_PALETTE) {
        int prev_mouse_choice = g_palette.mouse_choice;
        palette_draw(app, st, api);
        palette_needs_settle = (g_palette.mouse_choice != prev_mouse_choice);
    }
    treemap_preferences_flush(st, api);
    app->window.event_driven = (st->files_velocity == 0.0f && st->source_velocity == 0.0f &&
                                !st->pending && st->drag == 0 && !palette_needs_settle);
    ui_end(app);
}
