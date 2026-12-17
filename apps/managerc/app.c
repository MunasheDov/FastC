#include "fastc.h"
#include "project_view.h"
#include "app_state.h"


#define PANEL_BG (mu_Color){19,22,28,255}
#define EDGE_BG (mu_Color){48,54,65,255}
#define ACTIVE_BG (mu_Color){32,76,139,255}
#define MUTED_FG (mu_Color){151,163,181,255}
#define LIGHT_FG (mu_Color){227,233,242,255}

void setup(App *app, AppState *st) {
    (void)st;
    app->window.title = "FastC Project Manager";
    app->window.size = (Vec2){1160,800};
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
    style(w,0,height,pad,PANEL_BG);
    w->gap = 5;
    ui_begin(app,w);
}

static int action(App *app, UIWidget *b, int width, int active, int disabled) {
    style(b,width,26,5,EDGE_BG);
    if (active) b->background = ACTIVE_BG;
    if (disabled) b->flags |= UI_DISABLED;
    return ui_clicked(app,b);
}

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

static void files(App *app, AppState *st, const ProjectAPI *api, int height, int hovered) {
    const ProjectView *v = api->view;
    int locked = st->modal;
    String8 dir = str8_cstring(v->directory);
    band(app,"navigation",34,4);
    int root = action(app,ui_button(app,"root","Root"),48,0,locked);
    int up = action(app,ui_button(app,"up","Up"),33,0,locked);
    UIWidget *cwd = ui_label(app,"dir","/%s",v->directory);
    style(cwd,0,26,5,PANEL_BG);
    cwd->color = MUTED_FG;
    ui_end(app);
    int count = v->entry_count;
    int rows = Clamp(1,(height-56)/24,96);
    int last = Max(0,count-rows);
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
    if (!locked) {
        float speed = st->files_velocity;
        float wheel = hovered ? app->input.wheel_y : 0;
        if (speed * wheel > 0) speed = 0;
        speed -= wheel * 800;
        float next = speed * .09f / (.09f + Clamp(0.f,app->input.dt,.1f));
        if (next > -1 && next < 1) next = 0;
        st->files_px += (speed-next)*.09f;
        st->files_velocity = next;
        int whole = (int)(st->files_px/24);
        if (st->files_px < (float)(whole*24)) --whole;
        st->files_offset += whole;
        st->files_px -= (float)(whole*24);
    }
    if (move || activate || root || up || st->files_offset < 0 || st->files_offset >= last)
        st->files_px = st->files_velocity = 0;
    st->cursor = Clamp(0,st->cursor+move,Max(0,count-1));
    if (move || activate) st->files_offset = Clamp(st->cursor-rows+1,st->files_offset,st->cursor);
    st->files_offset = Clamp(0,st->files_offset,last);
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
        UIWidget *b = ui_button(app,path,"%s %s",folder ? " >" : "   ",name);
        style(b,0,24,4,PANEL_BG);
        if (folder) b->color = (mu_Color){139,193,255,255};
        if (i == st->cursor) b->background = EDGE_BG;
        if (selected) b->background = ACTIVE_BG;
        if (locked) b->flags |= UI_DISABLED;
        if (ui_clicked(app,b) || (activate && i == st->cursor && (folder || !pressed(app,KEY_RIGHT)))) {
            send_path(api,folder ? "cd " : "select ",sb_str(&buf));
            if (folder) { st->cursor = st->files_offset = 0; st->files_px = st->files_velocity = 0; }
            else { st->cursor = i; st->source_offset = 0; st->source_px = st->source_velocity = 0; }
            activate = 0;
        }
    }
    ui_end(app);
    UIWidget *range = ui_label(app,"range"," %d-%d of %d",count ? first+1 : 0,end,count);
    style(range,0,22,3,PANEL_BG);
    range->color = MUTED_FG;
}

#include "source.h"
#include "picker.h"

void draw(App *app, AppState *st) {
    const ProjectAPI *api = app->host ? app->host->project : 0;
    UIWidget *root = ui_column(app,"manager");
    style(root,0,0,0,EDGE_BG);
    root->gap = 1;
    ui_begin(app,root);
    if (!api || !api->view || !api->request) {
        ui_label(app,"offline","Project service unavailable");
        ui_end(app);
        return;
    }
    const ProjectView *v = api->view;
    if (st->pending && v->revision != st->open_revision && v->open_result) {
        st->pending = 0;
        st->failed = v->open_result < 0;
        if (!st->failed) {
            st->modal = st->cursor = st->files_offset = st->source_offset = 0;
        }
    }
    band(app,"toolbar",36,5);
    int open = action(app,ui_button(app,"open","Open   Ctrl+O"),112,1,st->modal);
    int recent = action(app,ui_button(app,"recent","Recent"),65,0,st->modal);
    UIWidget *path = ui_label(app,"root","%s",v->root);
    style(path,0,26,5,PANEL_BG);
    path->color = MUTED_FG;
    ui_end(app);
    if (!st->modal && (open || recent || (key_is_held(&app->input,KEY_CTRL) && key_went_down(&app->input,'o')))) {
        st->picker_init = st->modal = 1;
        st->path[0] = st->choice = st->failed = 0;
    }
    int width = app->input.screen_w;
    int height = Max(1,(int)app->input.screen_h-82);
    int split = Min(332,Max(1,width/3));
    int inside = !st->modal && app->input.mouse_y >= 47 && app->input.mouse_y < (float)(47+height);
    if (inside && mouse_button_went_down(&app->input,MOUSE_BUTTON_LEFT))
        st->source_focus = app->input.mouse_x > (float)(10+split);
    if (!st->modal && pressed(app,KEY_TAB)) st->source_focus = !st->source_focus;
    UIWidget *body = ui_row(app,"workspace");
    style(body,0,0,0,EDGE_BG);
    body->gap = 1;
    if (st->modal) body->flags |= UI_DISABLED;
    ui_begin(app,body);
    UIWidget *left = ui_column(app,"files");
    style(left,split,0,0,PANEL_BG);
    ui_begin(app,left);
    files(app,st,api,height,inside && app->input.mouse_x >= 0 && app->input.mouse_x < (float)(10+split));
    ui_end(app);
    UIWidget *right = ui_column(app,"source");
    style(right,0,0,0,(mu_Color){12,14,18,255});
    ui_begin(app,right);
    source(app,st,v,Max(1,width-split-21),height,inside && app->input.mouse_x > (float)(10+split) && app->input.mouse_x < (float)(width-10));
    ui_end(app);
    ui_end(app);
    band(app,"footer",24,0);
    UIWidget *status = ui_label(app,"status"," %s",*v->status ? v->status : "Tab  Switch pane     PgUp/PgDn  Scroll     Home/End  Jump");
    style(status,0,24,4,PANEL_BG);
    status->color = MUTED_FG;
    UIWidget *rev = ui_label(app,"revision","rev %llu  ",v->revision);
    rev->padding = 4;
    rev->color = MUTED_FG;
    ui_end(app);
    if (st->modal) dialog(app,st,api);
    ui_end(app);
}
