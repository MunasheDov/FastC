#include "fastc.h"
#include "project_view.h"
#include "app_state.h"
#include "source.h"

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
    if (!locked) {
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
    if (hovered && app->input.wheel_y != 0) {
        int step = (int)(app->input.wheel_y*3);
        if (!step) step = app->input.wheel_y > 0 ? 1 : -1;
        st->files_offset -= step;
    }
    st->cursor = Clamp(0,st->cursor+move,Max(0,count-1));
    if (move || activate) st->files_offset = Clamp(st->cursor-rows+1,st->files_offset,st->cursor);
    st->files_offset = Clamp(0,st->files_offset,last);
    int first = st->files_offset, end = Min(count,first+rows);
    UIWidget *list = ui_column(app,"list");
    style(list,0,0,0,PANEL_BG);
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
            if (folder) st->cursor = st->files_offset = 0;
            else { st->cursor = i; st->source_offset = 0; }
            activate = 0;
        }
    }
    ui_end(app);
    UIWidget *range = ui_label(app,"range"," %d-%d of %d",count ? first+1 : 0,end,count);
    style(range,0,22,3,PANEL_BG);
    range->color = MUTED_FG;
}

static void floating(App *app, UIWidget *w, int width, int height, int pad, mu_Color bg) {
    style(w,width,height,pad,bg);
    w->flags |= UI_FLOATING;
    w->x = ((int)app->input.screen_w-width)/2;
    w->y = ((int)app->input.screen_h-height)/2;
}

static void dialog(App *app, AppState *st, const ProjectAPI *api) {
    const ProjectView *v = api->view;
    int sw = app->input.screen_w, sh = app->input.screen_h;
    int width = Clamp(1,sw-20,620), height = Clamp(1,sh-20,368);
    floating(app,ui_column(app,"shade"),sw,sh,0,(mu_Color){0,3,9,174});
    UIWidget *frame = ui_column(app,"frame");
    floating(app,frame,width,height,1,EDGE_BG);
    ui_begin(app,frame);
    UIWidget *box = ui_column(app,"dialog");
    style(box,0,0,12,PANEL_BG);
    box->gap = 6;
    ui_begin(app,box);
    band(app,"title",26,0);
    UIWidget *title = ui_label(app,"title","Open project");
    style(title,0,26,4,PANEL_BG);
    int cancel = action(app,ui_button(app,"cancel","Cancel  Esc"),98,0,0);
    int enter = action(app,ui_button(app,"submit","Open"),58,1,st->pending);
    ui_end(app);
    char *path = (char *)st->path;
    UIWidget *edit = ui_textbox(app,"path",path,sizeof(st->path));
    style(edit,0,30,6,EDGE_BG);
    ui_focus(app,edit);
    int changed = ui_signal(app,edit).changed;
    int recent = !path[0];
    if (changed) { st->choice = recent ? 0 : -1; st->failed = 0; }
    int count = recent ? v->recent_count : (cstr_match(path,v->query) ? v->suggestion_count : 0);
    int delta = pressed(app,KEY_DOWN)-pressed(app,KEY_UP);
    if (st->choice >= count) st->choice = recent ? 0 : -1;
    if (count && delta) {
        if (st->choice < 0) st->choice = delta > 0 ? 0 : count-1;
        else st->choice = (st->choice+delta+count)%count;
    }
    const char *hint = recent ? "Recent projects    Up/Down to select   Enter to open" : "Folders    Tab to complete    Enter to open";
    if (st->failed) hint = st->failed == 2 ? "Path too long to edit. Press Enter to open." : v->status;
    UIWidget *meta = ui_label(app,"hint","%s",hint);
    style(meta,0,22,2,PANEL_BG);
    meta->color = MUTED_FG;
    int rows = Max(1,(height-122)/30);
    int first = Max(0,st->choice-rows+1);
    int tab = key_went_down(&app->input,KEY_TAB);
    for (int i = first; i < Min(count,first+rows); ++i) {
        const char *item = recent ? v->recent[i] : v->suggestions[i];
        String8 s = str8_cstring(item);
        while (s.size > 1 && s.str[s.size-1] == '/') --s.size;
        int base = s.size > 1 ? basename_at(s) : 0;
        UIWidget *b = ui_button(app,item,"%.*s    %.*s",(int)s.size-base,item+base,base,item);
        if (action(app,b,0,i == st->choice,st->pending)) {
            st->choice = i;
            if (recent) enter = 1;
            else tab = 1;
        }
    }
    ui_end(app);
    ui_end(app);
    if (cancel || key_went_down(&app->input,KEY_ESCAPE)) { st->modal = 0; return; }
    if (st->pending) return;
    const char *choice = path;
    if (count && (tab || st->choice >= 0)) {
        int index = Max(0,st->choice);
        choice = recent ? v->recent[index] : v->suggestions[index];
    }
    if (enter || key_went_down(&app->input,KEY_ENTER)) {
        if (*choice) {
            st->open_revision = v->revision;
            st->pending = 1;
            send_path(api,"open ",str8_cstring(choice));
        }
        return;
    }
    if (tab && count) {
        if (cstring8_length(choice) >= sizeof(st->path)) { st->failed = 2; return; }
        StrBuf buf = sb_from_buf(path,sizeof(st->path));
        sb_cstr(&buf,choice);
        if (buf.len && path[buf.len-1] != '/') sb_char(&buf,'/');
        st->choice = -1;
        st->failed = 0;
        changed = 1;
    }
    if (changed) send_path(api,"complete ",str8_cstring(path));
}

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
        st->modal = 1;
        st->path[0] = st->choice = st->failed = 0;
    }
    int width = app->input.screen_w;
    int height = Max(1,(int)app->input.screen_h-82);
    int split = Min(332,Max(1,width/3));
    int inside = !st->modal && app->input.mouse_y >= 47 && app->input.mouse_y < (float)(47+height);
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
    UIWidget *status = ui_label(app,"status"," %s",*v->status ? v->status : "Up/Down  Navigate     Enter  Open     Wheel  Scroll");
    style(status,0,24,4,PANEL_BG);
    status->color = MUTED_FG;
    UIWidget *rev = ui_label(app,"revision","rev %llu  ",v->revision);
    rev->padding = 4;
    rev->color = MUTED_FG;
    ui_end(app);
    if (st->modal) dialog(app,st,api);
    ui_end(app);
}
