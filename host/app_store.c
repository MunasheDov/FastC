#include "app_store.h"
#include "os.h"

static char g_store_dir[OS_PATH_MAX];
static i32 g_store_ready;

static i32 store_valid_name(const char *name) {
    if (!name || !name[0]) return 0;
    usize len = (usize)cstr_len(name);
    if (len >= TM_APP_STORE_NAME_MAX) return 0;
    if (cstr_eq(name, ".") || cstr_eq(name, "..")) return 0;
    for (usize i = 0; i < len; ++i) {
        u8 c = (u8)name[i];
        i32 ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        if (!ok) return 0;
    }
    return 1;
}

static i32 store_path(const char *name, char *out, usize cap) {
    if (!g_store_ready || !store_valid_name(name)) return 0;
    return cstr_fmt(out, cap, "%s/%s", g_store_dir, name) < cap;
}

static i32 store_load(const char *name, void *dst, usize cap, usize *out_len) {
    if (out_len) *out_len = 0;
    char path[OS_PATH_MAX];
    if (!store_path(name, path, sizeof(path))) return 0;
    OsStat st;
    if (!os_stat(path, &st) || !st.is_file || st.size > cap) return 0;
    usize len = 0;
    if (!os_file_read(path, dst, cap, &len)) return 0;
    if (out_len) *out_len = len;
    return 1;
}

static i32 store_save(const char *name, const void *data, usize len) {
    if (len > TM_APP_STORE_MAX) return 0;
    if (len > 0 && !data) return 0;
    char path[OS_PATH_MAX];
    if (!store_path(name, path, sizeof(path))) return 0;
    return os_file_write_atomic(path, data, len);
}

static i32 store_remove(const char *name) {
    char path[OS_PATH_MAX];
    if (!store_path(name, path, sizeof(path))) return 0;
    if (!os_file_exists(path)) return 1;
    return os_file_remove(path);
}

static const char *store_dir(void) {
    return g_store_dir;
}

static AppStoreAPI g_app_store_api = {
    .api_version = 1u,
    .struct_size = (u32)sizeof(AppStoreAPI),
    .load = store_load,
    .save = store_save,
    .remove = store_remove,
    .dir = store_dir,
};

const AppStoreAPI *app_store_api(void) {
    return &g_app_store_api;
}

void app_store_init(const char *app_name) {
    g_store_dir[0] = '\0';
    g_store_ready = 0;
    if (!app_name || !app_name[0]) return;
    if (!os_app_data_dir(app_name, g_store_dir, sizeof(g_store_dir))) {
        g_store_dir[0] = '\0';
        return;
    }
    g_store_ready = 1;
}

void app_store_shutdown(void) {
    g_store_ready = 0;
    g_store_dir[0] = '\0';
}
