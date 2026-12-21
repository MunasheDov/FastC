#include "treemap_services.h"
#include "fs_index.h"
#include "file_ops.h"
#include "preview.h"
#include "app_store.h"
#include "treemap_ctl.h"
#include "os.h"

static TreemapServices g_services;
static i32 g_services_ready;
static char g_watch_root[TM_INDEX_ROOT_MAX];
static OsFileStamp g_watch_stamp;
static i64 g_watch_check_ms;
static i32 g_watch_valid;
static char g_default_root[OS_PATH_MAX];
static i32 g_default_root_ready;

static void svc_watch_refresh(void) {
    g_watch_valid = 0;
    const char *root = fs_index_current_root();
    if (!root || !root[0]) {
        g_watch_root[0] = '\0';
        return;
    }
    cstr_fmt(g_watch_root, sizeof(g_watch_root), "%s", root);
    if (os_file_stamp(root, &g_watch_stamp)) g_watch_valid = 1;
    g_watch_check_ms = os_now_ms();
}

static i32 svc_set_root(const char *root) {
    if (!g_services_ready || !root || !root[0]) return 0;
    if (!fs_index_api()->set_root(root)) return 0;
    const char *resolved = fs_index_current_root();
    file_ops_set_root(resolved);
    preview_set_root(resolved);
    svc_watch_refresh();
    return 1;
}

static const char *svc_current_root(void) {
    return fs_index_current_root();
}

static const char *svc_default_root(void) {
    if (!g_default_root_ready) {
        g_default_root[0] = '\0';
        if (!os_cwd(g_default_root, sizeof(g_default_root)) || !g_default_root[0]) {
            if (!os_env_get("HOME", g_default_root, sizeof(g_default_root)) || !g_default_root[0]) {
                if (!os_env_get("USERPROFILE", g_default_root, sizeof(g_default_root))) g_default_root[0] = '\0';
            }
        }
        g_default_root_ready = 1;
    }
    return g_default_root;
}

static i32 svc_can_launch(const char *relpath) {
    return file_ops_can_launch(relpath);
}

static void svc_publish_ui(const TreemapUiState *ui) {
    treemap_ctl_set_ui(ui);
}

static i32 svc_get_ui(TreemapUiState *out) {
    return treemap_ctl_get_ui(out);
}

static i32 svc_needs_redraw(void) {
    i32 dirty = 0;
    if (fs_index_api()->needs_redraw()) dirty = 1;
    if (file_ops_needs_redraw()) dirty = 1;
    if (preview_needs_redraw()) dirty = 1;
    if (treemap_ctl_needs_redraw()) dirty = 1;
    i64 now = os_now_ms();
    if (g_watch_valid && now - g_watch_check_ms >= 300) {
        g_watch_check_ms = now;
        OsFileStamp stamp;
        if (os_file_stamp(g_watch_root, &stamp) && !os_file_stamp_eq(stamp, g_watch_stamp)) {
            g_watch_stamp = stamp;
            if (!fs_index_api()->busy()) {
                fs_index_api()->request_rescan();
                dirty = 1;
            }
        }
    }
    return dirty;
}

static i32 svc_quit_requested(void) {
    return treemap_ctl_quit_requested();
}

const TreemapServices *treemap_services_api(void) {
    return g_services_ready ? &g_services : NULL;
}

void treemap_services_init(const char *app_name, i32 headless, i32 stdio_mode,
                           i32 ctl_enabled, const char *socket_override) {
    if (g_services_ready) return;
    if (!app_name || !app_name[0]) app_name = "treemap";
    MemoryZeroStruct(&g_services);
    app_store_init(app_name);
    fs_index_init(app_name);
    g_watch_valid = 0;
    g_watch_root[0] = '\0';
    file_ops_init(app_name);
    preview_init();
    treemap_ctl_init(app_name, headless, stdio_mode, ctl_enabled, socket_override);

    g_services.api_version = TM_SERVICES_API_VERSION;
    g_services.struct_size = (u32)sizeof(TreemapServices);
    g_services.files = fs_index_api();
    g_services.ops = file_ops_api();
    g_services.preview = preview_api();
    g_services.store = app_store_api();
    g_services.set_root = svc_set_root;
    g_services.current_root = svc_current_root;
    g_services.default_root = svc_default_root;
    g_services.can_launch = svc_can_launch;
    g_services.poll_control = treemap_ctl_poll_ui;
    g_services.answer_control = treemap_ctl_answer;
    g_services.control_pending = treemap_ctl_has_pending;
    g_services.needs_redraw = svc_needs_redraw;
    g_services.quit_requested = svc_quit_requested;
    g_services.publish_ui = svc_publish_ui;
    g_services.get_ui = svc_get_ui;
    g_services_ready = 1;
}

void treemap_services_shutdown(void) {
    if (!g_services_ready) return;
    g_services_ready = 0;
    treemap_ctl_shutdown();
    preview_shutdown();
    file_ops_shutdown();
    fs_index_shutdown();
    app_store_shutdown();
    MemoryZeroStruct(&g_services);
}

i32 treemap_services_needs_redraw(void) {
    return svc_needs_redraw();
}

i32 treemap_services_quit_requested(void) {
    return svc_quit_requested();
}

i32 treemap_services_cli(i32 argc, char **argv) {
    return treemap_ctl_cli_main(argc, argv);
}
