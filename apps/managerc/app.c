#include "fastc.h"
#include "project_view.h"
#include "app_state.h"

void setup(App *app, AppState *st) {
    (void)st;
    app->window.title = "FastC Project Manager";
    app->window.size = (Vec2){1160, 800};
    app->text.size = 16;
}

internal void row(App *app, const char *key) {
    UIWidget *w = ui_row(app, key);
    w->width = ui_fill();
    w->height = ui_px(32);
    w->gap = 6;
    ui_begin(app, w);
}

internal void pager(App *app, int *page, int count, int rows) {
    int last = count ? (count - 1) / rows : 0;
    row(app, "pages");
    if (ui_clicked(app, ui_button(app, "first", "|<"))) *page = 0;
    *page = Clamp(0, *page, last);
    if (ui_clicked(app, ui_button(app, "prev", "Prev")) && *page) --*page;
    if (ui_clicked(app, ui_button(app, "next", "Next")) && *page < last) ++*page;
    if (ui_clicked(app, ui_button(app, "last", ">|"))) *page = last;
    ui_label(app, "page", "%d / %d", *page + 1, last + 1);
    ui_end(app);
}

/* Keep commands separate from the editable path: recent roots can be longer. */
internal void request_path(const ProjectAPI *api, const char *prefix,
                           const char *directory, const char *name) {
    char command[8 + 1024 + 256];
    int n = 0;
    while (*prefix) command[n++] = *prefix++;
    if (*directory) {
        while (*directory) command[n++] = *directory++;
        command[n++] = '/';
    }
    while (*name) command[n++] = *name++;
    command[n] = 0;
    if (api->request) api->request(command);
}

internal void up(const ProjectAPI *api) {
    const char *dir = api->view->directory;
    char parent[1024];
    int end = 0;
    for (int i = 0; dir[i]; ++i) {
        parent[i] = dir[i];
        if (dir[i] == '/') end = i;
    }
    parent[end] = 0;
    request_path(api, "cd ", "", end ? parent : ".");
}

internal void files(App *app, AppState *st, const ProjectAPI *api, int rows) {
    const ProjectView *v = api->view;
    row(app, "navigation");
    if (ui_clicked(app, ui_button(app, "root", "Root"))) {
        request_path(api, "cd ", "", ".");
        st->files_page = st->recent = 0;
    }
    if (ui_clicked(app, ui_button(app, "up", "Up"))) {
        up(api);
        st->files_page = st->recent = 0;
    }
    if (ui_clicked(app, ui_button(app, "recent", st->recent ? "Files" : "Recent"))) {
        st->recent = !st->recent;
        st->files_page = 0;
    }
    ui_end(app);
    int count = st->recent ? v->recent_count : v->entry_count;
    ui_label(app, "dir", "%d   %s", count, st->recent ? "Recent projects" :
             (v->directory[0] ? v->directory : "/"))->width = ui_fill();
    pager(app, &st->files_page, count, rows);
    int first = st->files_page * rows;
    for (int i = first; i < count && i < first + rows; ++i) {
        int folder = !st->recent && v->entries[i].directory;
        const char *name = st->recent ? v->recent[i] : v->entries[i].name;
        UIWidget *b = ui_button(app, name, "%s%s", folder ? "[+] " : "", name);
        b->width = ui_fill();
        b->height = ui_px(28);
        if (folder) b->background = (mu_Color){37, 87, 118, 255};
        if (ui_clicked(app, b)) {
            if (st->recent) {
                request_path(api, "open ", "", name);
                st->recent = st->files_page = st->source_page = 0;
            } else {
                request_path(api, folder ? "cd " : "select ", v->directory, name);
                if (folder) st->files_page = 0;
                else st->source_page = 0;
            }
            break;
        }
    }
}

/* Split long lines into accessible continuation rows rather than truncating. */
internal int next_row(const ProjectView *v, int start, int columns) {
    int i = start;
    while (i < (int)v->length && i - start < columns && v->source[i] != '\n') ++i;
    if (i < (int)v->length && v->source[i] == '\n') ++i;
    return i;
}

internal void source(App *app, AppState *st, const ProjectView *v, int rows) {
    ui_label(app, "file", "%s", v->selected[0] ? v->selected : "Select a file to preview")->width = ui_fill();
    if (!v->selected[0]) return;
    int columns = Clamp(12, (app->input.screen_w - 450) / 10, 120);
    int count = 0;
    for (int i = 0; i < (int)v->length; i = next_row(v, i, columns)) ++count;
    pager(app, &st->source_page, count, rows);
    int first = st->source_page * rows;
    int line = 1, pos = 0;
    for (int r = 0; r < count && r < first + rows; ++r) {
        int end = next_row(v, pos, columns);
        if (r >= first) {
            char text[122];
            for (int i = pos; i < end; ++i) {
                unsigned char c = v->source[i];
                text[i - pos] = c < 32 ? ' ' : c;
            }
            text[end - pos] = 0;
            char key[] = {'L', (char)('A' + (r-first)/26), (char)('a' + (r-first)%26), 0};
            UIWidget *w = ui_label(app, key, "%d  %s", line, text);
            w->width = ui_fill();
            w->height = ui_px(20);
        }
        if (v->source[end - 1] == '\n') ++line;
        pos = end;
    }
}

void draw(App *app, AppState *st) {
    const ProjectAPI *api = app->host ? app->host->project : 0;
    UIWidget *root = ui_column(app, "manager");
    root->width = root->height = ui_fill();
    root->padding = 12;
    root->gap = 6;
    ui_begin(app, root);
    if (!api || !api->view) {
        ui_label(app, "offline", "Project service unavailable");
        ui_end(app);
        return;
    }
    const ProjectView *v = api->view;
    row(app, "open-project");
    ui_label(app, "prompt", "Project path");
    st->path[255] = 0;
    ui_textbox(app, "path", (char *)st->path, sizeof(st->path))->width = ui_fill();
    if (ui_clicked(app, ui_button(app, "open", "Open")) && st->path[0]) {
        request_path(api, "open ", "", (char *)st->path);
        st->recent = st->files_page = st->source_page = 0;
    }
    if (ui_clicked(app, ui_button(app, "clear", "Clear"))) st->path[0] = 0;
    ui_end(app);
    ui_label(app, "root", "Root: %s", v->root)->width = ui_fill();
    ui_label(app, "status", "Revision %llu   |   %s", v->revision, v->status)->width = ui_fill();
    UIWidget *body = ui_row(app, "browser");
    body->width = body->height = ui_fill();
    body->gap = 12;
    ui_begin(app, body);
    UIWidget *left = ui_column(app, "files");
    left->width = ui_px(330);
    left->height = ui_fill();
    left->gap = 4;
    ui_begin(app, left);
    files(app, st, api, Clamp(1, (app->input.screen_h - 240) / 32, 64));
    ui_end(app);
    UIWidget *right = ui_column(app, "source");
    right->width = right->height = ui_fill();
    ui_begin(app, right);
    source(app, st, v, Clamp(1, (app->input.screen_h - 210) / 20, 128));
    ui_end(app);
    ui_end(app);
    ui_end(app);
}
