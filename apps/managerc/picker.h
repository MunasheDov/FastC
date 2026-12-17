#ifndef MANAGERC_PICKER_H
#define MANAGERC_PICKER_H

static void floating(App *app, UIWidget *w, int width, int height, int pad, mu_Color bg) {
    style(w,width,height,pad,bg);
    w->flags |= UI_FLOATING;
    w->x = ((int)app->input.screen_w-width)/2;
    w->y = ((int)app->input.screen_h-height)/2;
}

/* Cursor positions are byte offsets at UTF-8 boundaries. */
static int picker_step(const char *path, int at, int dir) {
    if (dir < 0 && at) {
        --at;
        while (at && (path[at]&0xc0) == 0x80) --at;
    } else if (dir > 0 && path[at]) {
        ++at;
        while ((path[at]&0xc0) == 0x80) ++at;
    }
    return at;
}

static int picker_edit(App *app, AppState *st) {
    char *path = (char *)st->path;
    int len = (int)cstring8_length(path);
    int pos = Clamp(0,st->edit_cursor,len);
    int ctrl = key_is_held(&app->input,KEY_CTRL);
    int dir = pressed(app,KEY_RIGHT)-pressed(app,KEY_LEFT);
    int changed = 0;
    if (ctrl && pressed(app,'c') && st->select_all && app->host->set_clipboard)
        app->host->set_clipboard(path);
    if (ctrl && (pressed(app,'l') || pressed(app,'a'))) {
        st->select_all = len != 0;
        pos = len;
        st->choice = -1;
    } else if (dir) {
        if (st->select_all || ctrl) pos = dir < 0 ? 0 : len;
        else pos = picker_step(path,pos,dir);
        st->select_all = 0;
        st->choice = -1;
    }
    if (pressed(app,KEY_BACKSPACE) && (pos || st->select_all || ctrl)) {
        undo_push(app,path,sizeof(st->path));
        if (ctrl) {
            pos = len;
            while (pos > 1 && path[pos-1] == '/') --pos;
            while (pos && path[pos-1] != '/') --pos;
            path[pos] = 0;
        } else if (st->select_all) {
            pos = path[0] = 0;
        } else {
            int prev = picker_step(path,pos,-1);
            MemoryMove(path+prev,path+pos,(U64)(len-pos+1));
            pos = prev;
        }
        len = (int)cstring8_length(path);
        st->select_all = 0;
        changed = 1;
    }
    if (changed) st->failed = 0;
    int bytes = (int)Min(app->input.text_len,(U32)HOST_TEXT_INPUT_MAX);
    const U8 *text = (const U8 *)app->input.text;
    for (int i = 0; i < bytes;) {
        U8 c = text[i];
        if (c < 32 || (c >= 127 && c < 194) || c > 244) { ++i; continue; }
        int n = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        if (i+n > bytes) break;
        int j = 1;
        while (j < n && (text[i+j]&0xc0) == 0x80) ++j;
        if (j != n) { i += j; continue; }
        if (!changed) undo_push(app,path,sizeof(st->path));
        if (st->select_all) {
            path[0] = 0;
            pos = len = st->select_all = 0;
        }
        if (len+n >= (int)sizeof(st->path)) { st->failed = 3; break; }
        MemoryMove(path+pos+n,path+pos,(U64)(len-pos+1));
        MemoryMove(path+pos,text+i,(U64)n);
        pos += n;
        len += n;
        i += n;
        changed = 1;
        st->failed = 0;
    }
    st->edit_cursor = pos;
    if (changed) {
        st->choice = len ? -1 : 0;
        st->picker_first = 0;
    }
    return changed;
}

static void picker_field(App *app, AppState *st, int width) {
    const char *path = (const char *)st->path;
    int pos = st->edit_cursor, start = pos;
    float cell = app->text.size*FONT_MONO_ADVANCE;
    int room = Max(1,(int)((float)(width-16)/cell));
    while (start && room-- > 0) start = picker_step(path,start,-1);
    UIWidget *field = ui_row(app,"path");
    style(field,0,30,6,st->select_all ? ACTIVE_BG : SUNKEN_BG);
    field->flags |= UI_INTERACTIVE | UI_SUNKEN;
    if (!st->pending && ui_clicked(app,field)) {
        int cells = (int)((app->input.mouse_x-(float)((app->input.screen_w-width)/2+6))/cell+0.5f);
        pos = start;
        while (path[pos] && cells-- > 0) pos = picker_step(path,pos,1);
        st->edit_cursor = pos;
        st->select_all = 0;
        st->choice = -1;
    }
    ui_begin(app,field);
    if (pos > start) {
        UIWidget *left = ui_label(app,"prefix","%.*s",pos-start,path+start);
        left->flags |= UI_MONO;
        left->width = ui_text_size();
        left->color = LIGHT_FG;
    }
    if (!st->pending) style(ui_column(app,"caret"),2,18,0,LIGHT_FG);
    UIWidget *right = ui_label(app,"suffix","%s",*path ? path+pos : " Type a project folder");
    right->flags |= UI_MONO;
    right->color = *path ? LIGHT_FG : MUTED_FG;
    ui_end(app);
}

static void dialog(App *app, AppState *st, const ProjectAPI *api) {
    const ProjectView *v = api->view;
    char *path = (char *)st->path;
    if (key_went_down(&app->input,KEY_ESCAPE)) { st->modal = 0; return; }
    if (st->picker_init) {
        st->picker_init = st->picker_first = st->select_all = 0;
        st->edit_cursor = (int)cstring8_length(path);
        st->choice = *path ? -1 : 0;
    }
    int restored = !cstr_match(path,(char *)st->last_path);
    if (restored) {
        st->edit_cursor = (int)cstring8_length(path);
        st->choice = *path ? -1 : 0;
        st->select_all = st->failed = 0;
    }
    int changed = !st->pending && picker_edit(app,st);
    if (changed) undo_commit(app);
    int recent = !*path;
    int count = recent ? v->recent_count : (cstr_match(path,v->query) ? v->suggestion_count : 0);
    int delta = st->pending ? 0 : pressed(app,KEY_DOWN)-pressed(app,KEY_UP);
    if (st->choice >= count) st->choice = recent ? 0 : -1;
    if (count && delta) {
        if (st->choice < 0) st->choice = delta > 0 ? 0 : count-1;
        else st->choice = (st->choice+delta+count)%count;
        st->select_all = 0;
        st->failed = 0;
    }
    int sw = app->input.screen_w, sh = app->input.screen_h;
    int width = Clamp(1,sw-20,570);
    /* Border + inset + title + field + hint + two gaps, then 24px rows. */
    int rows = Clamp(0,(sh-20-106)/28,count);
    int height = Clamp(1,sh-20,106+rows*28);
    int focus = Max(0,st->choice);
    if (rows) st->picker_first = Clamp(0,Clamp(focus-rows+1,st->picker_first,focus),count-rows);
    else st->picker_first = 0;
    floating(app,ui_column(app,"shade"),sw,sh,0,(mu_Color){0,3,9,174});
    UIWidget *frame = ui_column(app,"frame");
    floating(app,frame,width,height,1,SEAM_BG);
    frame->flags |= UI_SHADOW;
    frame->radius = 5.0f;
    frame->border = (mu_Color){72,82,100,255};
    ui_begin(app,frame);
    UIWidget *box = ui_column(app,"dialog");
    style(box,0,0,10,PANEL_BG);
    box->radius = 4.0f;
    box->gap = 5;
    ui_begin(app,box);
    UIWidget *trow = ui_row(app,"title");
    style(trow,0,26,0,PANEL_BG);
    trow->gap = 6;
    ui_begin(app,trow);
    UIWidget *tlbl = ui_label(app,"title","Open project");
    style(tlbl,0,26,2,PANEL_BG);
    tlbl->flags |= UI_BOLD;
    int cancel = action(app,ui_button(app,"cancel","Cancel  Esc"),98,0,0);
    int enter = action(app,ui_button(app,"submit","Open"),62,1,st->pending || (!count && recent));
    ui_end(app);
    picker_field(app,st,width-22);
    const char *hint = recent ? (count ? "Recent projects    Up/Down to select    Enter to open" : "No recent projects")
                              : "Folders    Tab to complete    Up/Down to select    Enter to open";
    if (st->pending) hint = "Opening project...";
    else if (st->failed == 1) hint = *v->status ? v->status : "Could not open project";
    else if (st->failed == 2) hint = "Path too long to edit. Press Enter to open.";
    else if (st->failed == 3) hint = "Path too long. Shorten it before opening.";
    UIWidget *meta = ui_label(app,"hint","%s",hint);
    style(meta,0,20,2,PANEL_BG);
    meta->color = st->failed ? (mu_Color){255,144,127,255} : MUTED_FG;
    int tab = key_went_down(&app->input,KEY_TAB);
    for (int i = st->picker_first; i < st->picker_first+rows; ++i) {
        const char *item = recent ? v->recent[i] : v->suggestions[i];
        String8 s = str8_cstring(item);
        while (s.size > 1 && s.str[s.size-1] == '/') --s.size;
        int base = s.size > 1 ? basename_at(s) : 0;
        UIWidget *b = ui_button(app,item,"%.*s    %.*s",(int)s.size-base,item+base,base,item);
        style(b,0,24,4,i == st->choice ? ACTIVE_BG : EDGE_BG);
        if (st->pending) b->flags |= UI_DISABLED;
        if (ui_clicked(app,b)) {
            st->choice = i;
            if (recent) enter = 1;
            else tab = 1;
        }
    }
    ui_end(app);
    ui_end(app);
    if (cancel) { st->modal = 0; return; }
    if (st->pending) return;
    const char *choice = path;
    if (count && (tab || st->choice >= 0)) {
        int i = Max(0,st->choice);
        choice = recent ? v->recent[i] : v->suggestions[i];
    }
    if (enter || key_went_down(&app->input,KEY_ENTER)) {
        if (*choice && !(choice == path && st->failed == 3)) {
            st->open_revision = v->revision;
            st->pending = 1;
            send_path(api,"open ",str8_cstring(choice));
            return;
        }
    } else if (tab && count) {
        int len = (int)cstring8_length(choice);
        int slash = len && choice[len-1] != '/';
        if (len+slash >= (int)sizeof(st->path)) {
            st->choice = Max(0,st->choice);
            st->failed = 2;
            return;
        }
        undo_push(app,path,sizeof(st->path));
        MemoryMove(path,choice,(U64)len);
        if (slash) path[len++] = '/';
        path[len] = 0;
        undo_commit(app);
        st->edit_cursor = len;
        st->choice = -1;
        st->picker_first = st->select_all = st->failed = 0;
        changed = 1;
    }
    MemoryMove(st->last_path,path,sizeof(st->path));
    if (changed || restored) send_path(api,"complete ",str8_cstring(path));
}
#endif
