#include "host_internal.h"
#include "os.h"
#include "modules.h"
#ifdef USE_LIBTCC_JIT
#include "plugins.h"
#endif
#include "treemap.h"

void jit_settings_restore(const AppSettingsSnapshot *settings) {
    g_rt.guest.committed_settings = *settings;
    g_rt.guest.committed_settings.title[255] = 0;
    MemoryCopy(g_rt.guest.app_title, g_rt.guest.committed_settings.title, sizeof(g_rt.guest.app_title));
    g_rt.guest.app.window.title = g_rt.guest.app_title;
    g_rt.guest.app.window.size = settings->window_size;
    g_rt.guest.app.window.event_driven = settings->event_driven;
    g_rt.guest.app.text.size = settings->font_size;
}

void jit_settings_commit(void) {
    AppSettingsSnapshot settings = {0};
    cstr_fmt(settings.title, sizeof(settings.title), "%s", g_rt.guest.app.window.title ? g_rt.guest.app.window.title : "FastC");
    settings.window_size = g_rt.guest.app.window.size;
    settings.event_driven = g_rt.guest.app.window.event_driven ? 1 : 0;
    settings.font_size = g_rt.guest.app.text.size;
    jit_settings_restore(&settings);
}

/* ---- Timing & Status ---- */
double platform_now_sec(void) {
    return (double)os_now_ns() * 1e-9;
}

u64 platform_now_ns(void) {
    return os_now_ns();
}

void platform_emit_status(const char *line) {
    /* Guest stdout is inherited by the Host (JSON-RPC pipe in direct mode);
       Guests always report status on stderr. */
    usize n = cstr_len(line);
    if (g_rt.mcp_stdio_on || g_rt.is_guest) {
        os_stderr_write(line, n);
        os_stderr_write("\n", 1);
    } else {
        os_stdout_write(line, n);
        os_stdout_write("\n", 1);
    }
    if (g_rt.status_fd >= 0) {
        os_file_write_handle(g_rt.status_fd, line, n);
        os_file_write_handle(g_rt.status_fd, "\n", 1);
    }
}

/* ---- Guarded Double-Buffered Frame Arenas & HostAPI ---- */
void jit_host_init_arenas(void) {
    g_rt.guest.frame_arenas[0] = (u8 *)os_vm_alloc_guarded(FRAME_ARENA_SIZE, &g_rt.guest.frame_arena_al, &g_rt.guest.frame_arena_tot);
    g_rt.guest.frame_arenas[1] = (u8 *)os_vm_alloc_guarded(FRAME_ARENA_SIZE, &g_rt.guest.frame_arena_al, &g_rt.guest.frame_arena_tot);
    if (g_rt.guest.frame_arenas[1]) os_vm_protect(g_rt.guest.frame_arenas[1], g_rt.guest.frame_arena_al, OS_VM_PROT_NONE);
    g_rt.guest.frame_arena_idx = 0;
    g_rt.guest.frame_arena = arena_from_buffer(g_rt.guest.frame_arenas[0], FRAME_ARENA_SIZE);
}

void jit_host_shutdown_arenas(void) {
    if (g_rt.guest.frame_arenas[0]) os_vm_release(g_rt.guest.frame_arenas[0], g_rt.guest.frame_arena_tot);
    if (g_rt.guest.frame_arenas[1]) os_vm_release(g_rt.guest.frame_arenas[1], g_rt.guest.frame_arena_tot);
    g_rt.guest.frame_arenas[0] = g_rt.guest.frame_arenas[1] = NULL;
}

void jit_host_swap_arena(void) {
    int prev_idx = g_rt.guest.frame_arena_idx;
    g_rt.guest.frame_arena_idx ^= 1;
    os_vm_protect(g_rt.guest.frame_arenas[g_rt.guest.frame_arena_idx], g_rt.guest.frame_arena_al, OS_VM_PROT_RW);
    os_vm_protect(g_rt.guest.frame_arenas[prev_idx],             g_rt.guest.frame_arena_al, OS_VM_PROT_NONE);
    g_rt.guest.frame_arena = arena_from_buffer(g_rt.guest.frame_arenas[g_rt.guest.frame_arena_idx], FRAME_ARENA_SIZE);
}

/* ---- Read-only app asset cache (Guest-side file provider for editable apps) ---- */
enum { HOST_ASSET_MAX = 8, HOST_ASSET_NAME = 64 };
typedef struct {
    char dir[OS_PATH_MAX];
    char name[HOST_ASSET_NAME];
    u8 *data;
    usize len;
} HostAssetCacheEntry;
static HostAssetCacheEntry g_host_assets[HOST_ASSET_MAX];

void jit_asset_cache_clear(void) {
    for (i32 i = 0; i < HOST_ASSET_MAX; i++) {
        os_mem_free(g_host_assets[i].data);
        MemoryZeroStruct(&g_host_assets[i]);
    }
}

static const void *host_asset_get(const char *name, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!name || !name[0] || (usize)cstr_len(name) >= HOST_ASSET_NAME) return NULL;
    for (const char *p = name; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
              *p == '_' || *p == '-' || *p == '.')) return NULL;
    }
    if (cstr_find(name, "..")) return NULL;
    const char *dir = g_rt.app_dir;
    for (i32 i = 0; i < HOST_ASSET_MAX; i++) {
        HostAssetCacheEntry *e = &g_host_assets[i];
        if (!e->data) continue;
        if (cstr_eq(e->dir, dir) && cstr_eq(e->name, name)) {
            if (out_len) *out_len = e->len;
            return e->data;
        }
    }
    char path[OS_PATH_MAX];
    if (cstr_fmt(path, sizeof(path), "%s/%s", dir, name) >= sizeof(path)) return NULL;
    usize len = 0;
    u8 *data = os_file_read_alloc(path, 32u * 1024u * 1024u, &len);
    if (!data) return NULL;
    for (i32 i = 0; i < HOST_ASSET_MAX; i++) {
        HostAssetCacheEntry *e = &g_host_assets[i];
        if (e->data) continue;
        s8_copy_z(s8_from_cstr(dir), e->dir, sizeof(e->dir));
        s8_copy_z(s8_from_cstr(name), e->name, sizeof(e->name));
        e->data = data;
        e->len = len;
        if (out_len) *out_len = len;
        return data;
    }
    os_mem_free(data);
    return NULL;
}

void jit_host_init_host_api(void) {
    MemoryZero(&g_rt.host_api, sizeof(g_rt.host_api));
    g_rt.host_api.api_version    = PLATFORM_PLUGIN_API_VERSION;
    g_rt.host_api.struct_size    = (u32)sizeof(HostAPI);
    g_rt.host_api.measure_text   = backend_measure_text;
    g_rt.host_api.set_clipboard  = backend_set_clipboard;
    g_rt.host_api.audio_push     = host_audio_push;
    g_rt.host_api.audio_tone     = host_audio_tone;
    g_rt.host_api.audio_stats    = host_audio_stats;
    g_rt.host_api.asset_get      = host_asset_get;
#ifdef USE_LIBTCC_JIT
    g_rt.host_api.plugin_count   = plugins_api_count;
    g_rt.host_api.plugin_state_copy = plugins_api_state_copy;
    g_rt.host_api.plugin_send    = plugins_api_send;
    g_rt.host_api.plugin_publish = plugins_api_publish;
    g_rt.host_api.plugin_poll_outbox = plugins_api_poll_outbox;
    g_rt.host_api.plugin_info    = plugins_api_info;
    g_rt.host_api.plugin_draw_pane = plugins_api_draw_pane;
    g_rt.host_api.plugin_query   = plugins_api_query;
    g_rt.host_api.plugin_call    = plugins_api_call;
    g_rt.host_api.plugin_draw_pane_ex = plugins_api_draw_pane_ex;
    g_rt.host_api.plugin_draw_header = plugins_api_draw_header;
    g_rt.host_api.plugin_viewer_caps = plugins_api_viewer_caps;
#endif
    audio_init();
}

/* ---- Source Snippet & Compile-Error Diagnostics ---- */

void jit_load_source_snippet(CrashOverlay *ov, const char *file, int target_line) {
    ov->src_file[0] = '\0';
    ov->src_line = 0;
    ov->snippet_count = 0;
    if (!file || !file[0] || target_line <= 0) return;

    char resolved[512];
    const char *open_path = file;
    usize file_len = 0;
    u8 *buf = os_file_read_alloc(open_path, 4 * 1024 * 1024, &file_len);
    if (!buf && file[0] != '/' && g_rt.app_dir[0]) {
        cstr_fmt(resolved, sizeof(resolved), "%s/%s", g_rt.app_dir, file);
        buf = os_file_read_alloc(resolved, 4 * 1024 * 1024, &file_len);
        if (buf) open_path = resolved;
    }
    cstr_fmt(ov->src_file, sizeof(ov->src_file), "%s", open_path);
    ov->src_line = target_line;
    if (!buf) return;
    int start_ln = target_line > 2 ? target_line - 2 : 1;
    int end_ln   = target_line + 2;
    s8 rem = s8_from_parts(buf, (isize)file_len);
    int cur = 0;
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        rem = ln.tail;
        cur++;
        if (cur >= start_ln && cur <= end_ln && ov->snippet_count < MAX_SNIPPET_LINES) {
            s8 line_s = ln.head;
            while (line_s.len > 0 && (line_s.data[line_s.len - 1] == '\r' || line_s.data[line_s.len - 1] == '\n'))
                line_s.len--;
            char clean[256];
            usize w = 0;
            for (isize i = 0; i < line_s.len && w + 1 < sizeof(clean); i++) {
                if (line_s.data[i] == '\t') {
                    for (int t = 0; t < 4 && w + 1 < sizeof(clean); t++) clean[w++] = ' ';
                } else {
                    clean[w++] = (char)line_s.data[i];
                }
            }
            clean[w] = '\0';
            cstr_fmt(ov->snippet[ov->snippet_count], sizeof(ov->snippet[0]), "%s", clean);
            ov->snippet_line_no[ov->snippet_count] = cur;
            ov->snippet_count++;
        }
        if (cur > end_ln) break;
    }
    os_mem_free(buf);
}

void jit_populate_compile_error(int failed_gen, int kept_gen, const char *err_text) {
    CrashOverlay *ov = &g_rt.sup.overlay;
    MemoryZero(ov, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 0;
    ov->failed_gen = failed_gen;
    ov->kept_gen = kept_gen;
    cstr_fmt(ov->kind, sizeof(ov->kind), "compile");
    cstr_fmt(ov->title, sizeof(ov->title), "COMPILE DIAGNOSTIC   (gen %d  ->  kept gen %d)", failed_gen, kept_gen);

    const char *p = err_text ? err_text : "Unknown compile error";
    char first_file[256] = "";
    int first_line = 0;
    while (*p && ov->bt_count < MAX_BT_FRAMES) {
        const char *nl = (char *)cstr_find_char(p, '\n');
        usize n = nl ? (usize)(nl - p) : (usize)cstr_len(p);
        if (n > 0) {
            if (n >= sizeof(ov->bt_lines[0])) n = sizeof(ov->bt_lines[0]) - 1;
            MemoryCopy(ov->bt_lines[ov->bt_count], p, n);
            ov->bt_lines[ov->bt_count][n] = '\0';
            if (first_line == 0) {
                const char *c1 = (char *)cstr_find_char(ov->bt_lines[ov->bt_count], ':');
                if (c1 && c1 > ov->bt_lines[ov->bt_count]) {
                    int ln = (int)cstr_parse_i64_prefix(c1 + 1, NULL);
                    if (ln > 0 && (char *)cstr_find(ov->bt_lines[ov->bt_count], "error:")) {
                        usize fn = (usize)(c1 - ov->bt_lines[ov->bt_count]);
                        if (fn >= sizeof(first_file)) fn = sizeof(first_file) - 1;
                        MemoryCopy(first_file, ov->bt_lines[ov->bt_count], fn);
                        first_file[fn] = '\0';
                        first_line = ln;
                        cstr_fmt(ov->summary, sizeof(ov->summary), "%s", ov->bt_lines[ov->bt_count]);
                    }
                }
            }
            ov->bt_count++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (!ov->summary[0] && ov->bt_count > 0) {
        cstr_fmt(ov->summary, sizeof(ov->summary), "%s", ov->bt_lines[0]);
    }
    if (first_line > 0) jit_load_source_snippet(ov, first_file, first_line);
}

/* ---- FcSchema AppState Reflection, Wire Codec & Live Migration ---- */
char *jit_read_schema(const char *path) {
    usize got = 0;
    char *b = (char *)os_file_read_alloc(path, 256 * 1024, &got);
    if (!b || got == 0) {
        os_mem_free(b);
        return NULL;
    }
    return b;
}

int schema_text_is_valid(const char *path, char *err, usize ecap) {
    OsStat st;
    if (!os_stat(path, &st) || !st.is_file) {
        cstr_fmt(err, ecap, "schema_unreadable: %s", path);
        return 0;
    }
    if (st.size == 0 || st.size > 65536) {
        cstr_fmt(err, ecap, "schema_size");
        return 0;
    }
    usize got = 0;
    char *b = (char *)os_file_read_alloc(path, 65536, &got);
    if (!b) {
        cstr_fmt(err, ecap, "schema_oom");
        return 0;
    }
    FcSchema parsed;
    b32 ok = fc_schema_parse_c(b, got, NULL, &parsed, err, ecap);
    fc_schema_free(&parsed);
    os_mem_free(b);
    return ok ? 1 : 0;
}

int jit_migrate_state(const FcSchema *old_schema, const void *old_state,
                      const FcSchema *new_schema, void *new_state, u64 new_size,
                      double *out_ms) {
    double t0 = platform_now_sec();
    MemoryZero(new_state, (usize)new_size);
    if (!old_schema || !new_schema || !old_state) return 0;
    int ok = fc_schema_migrate_mem(old_schema, old_state, (usize)old_schema->struct_size,
                                   new_schema, new_state, (usize)new_size, NULL) ? 1 : 0;
    if (out_ms) *out_ms = (platform_now_sec() - t0) * 1000.0;
    return ok;
}

int jit_schema_pack_alloc(const FcSchema *schema, const void *state, usize state_bytes,
                          usize max_bytes, u8 **out_blob, usize *out_len) {
    if (out_blob) *out_blob = NULL;
    if (out_len) *out_len = 0;
    if (!schema || !state || !out_blob || !out_len) return 0;
    OutBuf out;
    out_init(&out, 0);
    if (!fc_schema_pack(schema, state, state_bytes, &out) || out.oom || out.len == 0) {
        out_free(&out);
        return 0;
    }
    if (max_bytes != 0 && out.len > max_bytes) {
        out_free(&out);
        return 0;
    }
    *out_blob = (u8 *)out.data;
    *out_len = out.len;
    return 1;
}

int jit_schema_unpack(const FcSchema *schema, const void *blob, usize blob_len,
                      void *out_state, usize out_bytes, int require_nonempty_struct) {
    if (!blob || blob_len == 0) return 0;
    FcWireHeader hdr;
    if (!fc_schema_validate_blob((const u8 *)blob, blob_len, &hdr, NULL, 0)) return 0;
    if (require_nonempty_struct) {
        if ((hdr.flags & (u16)FC_WIRE_HAS_TABLE) == 0u ||
            blob_len < (usize)FC_WIRE_HEADER_BYTES + 8u) {
            return 0;
        }
        const u8 *tbl = (const u8 *)blob + FC_WIRE_HEADER_BYTES;
        u32 field_count = (u32)tbl[0] | ((u32)tbl[1] << 8) | ((u32)tbl[2] << 16) | ((u32)tbl[3] << 24);
        u32 payload_bytes = (u32)tbl[4] | ((u32)tbl[5] << 8) | ((u32)tbl[6] << 16) | ((u32)tbl[7] << 24);
        if (field_count == 0u || payload_bytes == 0u) return 0;
    }
    if (!out_state) return 1;
    if (!schema) return -1;
    return fc_schema_unpack(schema, (const u8 *)blob, blob_len,
                            out_state, out_bytes, NULL, NULL, 0) ? 1 : -1;
}

/* Publish the comms-readable status snapshot. Called by the frame loop;
   the MCP reader thread answers status/ping from these atomics even when
   the loop is wedged inside app_step. */
void host_publish_status_snapshot(void) {
    int phase = g_rt.sup.guest_dead ? 2 : (g_rt.sup.overlay.active ? 3 : 0);
    __atomic_store_n(&g_rt.sup.snap_phase, phase, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_gen, g_rt.active_gen, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_overlay, g_rt.sup.overlay.active, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_guest_alive,
                     host_supervisor_alive() ? 1 : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_host_outdated, g_rt.sup.host_outdated, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_frame, g_rt.sup.history_total, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_committed_tick, g_rt.committed_tick, __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_recovery_error_tick, g_rt.sup.recovery_error_tick, __ATOMIC_RELAXED);
    for (usize i = 0; i < sizeof(g_rt.sup.snap_recovery_error_stage); i++)
        __atomic_store_n(&g_rt.sup.snap_recovery_error_stage[i], g_rt.sup.recovery_error_stage[i], __ATOMIC_RELAXED);
    __atomic_store_n(&g_rt.sup.snap_phase_since_ns, platform_now_ns(), __ATOMIC_RELAXED);
}

/* (FrameInput prefill/commit moved to host/input.c so standalone exports link zero supervisor code.) */

/* ---- Background Clang Static Checker ---- */
static OsAsyncWorker *g_bg_clang_worker = NULL;

static void bg_clang_worker(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    int gen = *(const int *)raw_req;
    char inc_app[512];
    cstr_fmt(inc_app, sizeof(inc_app), "-I%s", g_rt.app_dir);
    const char *argv[] = {
        "clang", "-fsyntax-only", "-Wall", "-Wextra", "-Wshadow", "-Wconversion", "-Werror=format",
        "-Ithird_party/stb", "-Iinclude", inc_app, g_rt.app_c_path, NULL
    };
    u8 *out_buf = NULL;
    usize out_len = 0;
    i32 exit_code = 0;
    b32 ok = os_exec_capture_merged(NULL, argv, NULL, 15000, 64 * 1024, &out_buf, &out_len, &exit_code);
    int warns = 0, errs = 0;
    int unavailable = 0;
    char sample[2048];
    StrBuf sb = sb_from_buf(sample, sizeof(sample));
    if (!ok) {
        unavailable = 1;
        errs = 1;
        sb_cstr(&sb, "clang unavailable: failed to run static checker\n");
    } else if (exit_code == 127) {
        unavailable = 1;
        errs = 1;
        sb_cstr(&sb, "clang unavailable: 'clang' not found in PATH (exit=127)\n");
    } else {
        s8 rem = s8_from_parts(out_buf, (isize)out_len);
        while (rem.len > 0) {
            s8_cut_result ln = s8_cut(rem, '\n');
            rem = ln.tail;
            b32 is_warn = s8_find(ln.head, s8_lit("warning:")) >= 0;
            b32 is_err  = s8_find(ln.head, s8_lit("error:")) >= 0;
            if (is_warn) warns++;
            if (is_err)  errs++;
            if ((is_warn || is_err) && sb.len + 2 < sb.cap) {
                sb_s8(&sb, ln.head);
                sb_char(&sb, '\n');
            }
        }
        if (exit_code != 0 && errs == 0) {
            errs = 1;
            char hdr[128];
            cstr_fmt(hdr, sizeof(hdr), "clang failed with exit=%d\n", (int)exit_code);
            sb_cstr(&sb, hdr);
            if (out_buf && out_len > 0 && sb.len + 2 < sb.cap) {
                sb_s8(&sb, s8_from_parts(out_buf, (isize)out_len));
                if (sample[sb.len - 1] != '\n') sb_char(&sb, '\n');
            }
        }
    }
    os_mem_free(out_buf);

    if (g_rt.sup.clang_mu) os_mutex_lock(g_rt.sup.clang_mu);
    if (gen >= g_rt.sup.clang_gen) {
        g_rt.sup.clang_gen   = gen;
        g_rt.sup.clang_warns = warns;
        g_rt.sup.clang_errs  = errs;
        g_rt.sup.clang_done  = 1;
        cstr_fmt(g_rt.sup.clang_sample, sizeof(g_rt.sup.clang_sample), "%s", sample);
        g_rt.sup.clang_dirty_redraw = 1;
    }
    if (g_rt.sup.clang_mu) os_mutex_unlock(g_rt.sup.clang_mu);

    char msg[128];
    if (unavailable) {
        cstr_fmt(msg, sizeof(msg), "STATIC_CHECK gen=%d status=unavailable warnings=%d errors=%d", gen, warns, errs);
    } else {
        cstr_fmt(msg, sizeof(msg), "STATIC_CHECK gen=%d warnings=%d errors=%d", gen, warns, errs);
    }
    platform_emit_status(msg);
    if (sample[0] && g_rt.status_fd >= 0) {
        os_file_write_handle(g_rt.status_fd, sample, cstr_len(sample));
    }
}

void jit_start_bg_clang(int gen) {
    if (g_rt.is_guest) return;
    char no_clang[16];
    if (os_env_get("FASTC_NO_CLANG", no_clang, sizeof(no_clang)) && no_clang[0] == '1') {
        if (g_rt.sup.clang_mu) os_mutex_lock(g_rt.sup.clang_mu);
        g_rt.sup.clang_gen = gen;
        g_rt.sup.clang_warns = 0;
        g_rt.sup.clang_errs = 0;
        g_rt.sup.clang_done = 1;
        g_rt.sup.clang_sample[0] = '\0';
        if (g_rt.sup.clang_mu) os_mutex_unlock(g_rt.sup.clang_mu);
        return;
    }
    if (g_rt.sup.clang_mu) os_mutex_lock(g_rt.sup.clang_mu);
    g_rt.sup.clang_gen  = gen;
    g_rt.sup.clang_done = 0;
    if (g_rt.sup.clang_mu) os_mutex_unlock(g_rt.sup.clang_mu);
    if (!g_bg_clang_worker) {
        g_bg_clang_worker = os_worker_create("bg_clang", sizeof(int), bg_clang_worker, NULL);
    }
    if (g_bg_clang_worker) {
        os_worker_submit(g_bg_clang_worker, &gen);
    }
}

static void jit_stop_bg_clang(void) {
    if (g_bg_clang_worker) {
        os_worker_destroy(g_bg_clang_worker);
        g_bg_clang_worker = NULL;
    }
}

/* ---- HostAPI -b Bounds Registration (single source of truth) ---- */
HostApiBoundsSnap host_api_bounds_snap(const HostAPI *host) {
    HostApiBoundsSnap snap;
    MemoryZero(&snap, sizeof(snap));
    if (!host) return snap;
    snap.host = host;
    if (host->project) {
        snap.project = host->project;
        snap.project_view = host->project->view;
    }
    if (host->recorder) {
        snap.recorder = host->recorder;
        snap.recorder_status = host->recorder->status;
    }
    if (host->control) {
        snap.control = host->control;
        snap.control_view = host->control->view;
    }
    if (host->media) {
        snap.media = host->media;
        snap.media_view = host->media->view;
    }
    if (host->updater) {
        snap.updater = host->updater;
        snap.updater_view = host->updater->view;
        snap.server_view = host->updater->server_view;
    }
    return snap;
}

b32 host_api_bounds_snap_eq(const HostApiBoundsSnap *a, const HostApiBoundsSnap *b) {
    if (!a || !b) return a == b;
    return a->host == b->host &&
           a->project == b->project &&
           a->project_view == b->project_view &&
           a->recorder == b->recorder &&
           a->recorder_status == b->recorder_status &&
           a->control == b->control &&
           a->control_view == b->control_view &&
           a->media == b->media &&
           a->media_view == b->media_view &&
           a->updater == b->updater &&
           a->updater_view == b->updater_view &&
           a->server_view == b->server_view;
}

void host_api_register_bounds(const HostAPI *host, ModuleBoundRegFn reg) {
    if (!host || !reg) return;
    HostApiBoundsSnap snap = host_api_bounds_snap(host);
    struct {
        const void *ptr;
        usize size;
    } regions[] = {
        { snap.host,            sizeof(*host) },
        { snap.project,         sizeof(*host->project) },
        { snap.project_view,    sizeof(*host->project->view) },
        { snap.recorder,        sizeof(*host->recorder) },
        { snap.recorder_status, sizeof(*host->recorder->status) },
        { snap.control,         sizeof(*host->control) },
        { snap.control_view,    sizeof(*host->control->view) },
        { snap.media,           sizeof(*host->media) },
        { snap.media_view,      sizeof(*host->media->view) },
        { snap.updater,         sizeof(*host->updater) },
        { snap.updater_view,    sizeof(*host->updater->view) },
        { snap.server_view,     sizeof(*host->updater->server_view) },
    };
    for (usize i = 0; i < (sizeof(regions) / sizeof(regions[0])); ++i) {
        if (regions[i].ptr) reg((void *)regions[i].ptr, regions[i].size);
    }
}

/* ---- Shared Guest Module Loader & Direct App Entry ---- */
#ifdef USE_LIBTCC_JIT
static int g_next_gen = 0;
static LoadedModule g_primary_mod = { .fd = -1 };

/* UIStorage is opaque: the UI implementation registers its own allocation. */
extern void fastc_register_bounds(App *app, void (*reg)(void *, usize));

void loaded_module_release(LoadedModule *mod) {
    if (!mod) return;
    if (mod->handle) os_lib_close(mod->handle);
    if (mod->fd >= 0) os_file_close_handle(mod->fd);
    os_mem_free(mod->state);
    os_mem_free(mod->schema);
    fc_schema_free(&mod->parsed_schema);
    MemoryZero(mod, sizeof(*mod));
    mod->fd = -1;
}

void loaded_module_register_host_bounds(const LoadedModule *mod, const HostAPI *host) {
    if (!mod || !mod->bounds || !mod->bound_reg) return;
    ModuleBoundRegFn reg = mod->bound_reg;
    if (mod->state && mod->state_size > 0) reg(mod->state, mod->state_size);
    host_api_register_bounds(host, reg);
}

int loaded_module_prepare(LoadedModule *out, int fd, const char *schema,
                          const LoadedModule *prev, int require_app_size,
                          int *out_migrated, char *err, usize cap) {
    if (out_migrated) *out_migrated = 0;
    if (!err) cap = 0;
    if (cap) err[0] = '\0';
    MemoryZero(out, sizeof(*out));
    out->fd = fd;
    if (!schema || !*schema) {
        cstr_fmt(err, cap, "missing module schema");
        goto fail;
    }
    out->handle = module_open(fd, err, cap);
    if (!out->handle) goto fail;

    const ModuleDescriptor *desc = (const ModuleDescriptor *)os_lib_sym(out->handle, "fastc_descriptor");
    if (!desc || desc->abi != FASTC_MODULE_ABI || desc->descriptor_size != sizeof(*desc) ||
        (require_app_size && desc->app_size != sizeof(App)) ||
        !desc->state_size || desc->bounds > 1) {
        cstr_fmt(err, cap, "invalid fastc_descriptor or incompatible module ABI");
        goto fail;
    }
    out->bounds = (int)desc->bounds;
    out->capabilities = desc->capabilities;
    cstr_fmt(out->desc_name, sizeof(out->desc_name), "%.*s", (int)sizeof(out->desc_name) - 1, desc->name);
    if (desc->bounds) {
        out->bound_reg = (ModuleBoundRegFn)os_lib_sym(out->handle, "__bound_new_region");
        if (!out->bound_reg) {
            cstr_fmt(err, cap, "module missing __bound_new_region");
            goto fail;
        }
    }

    out->schema = os_strdup(schema);
    if (!out->schema || !fc_schema_parse_c(out->schema, (usize)cstr_len(out->schema), NULL,
                                           &out->parsed_schema, err, cap)) {
        if (cap && !err[0]) cstr_fmt(err, cap, "AppState schema parse failed");
        goto fail;
    }
    usize bytes = (usize)out->parsed_schema.struct_size;
    if (bytes != desc->state_size) {
        cstr_fmt(err, cap, "AppState schema mismatch: schema=%zu module=%u", bytes, desc->state_size);
        goto fail;
    }
    out->state = os_mem_calloc(1, bytes);
    if (!out->state) {
        cstr_fmt(err, cap, "AppState allocation failed");
        goto fail;
    }
    out->state_size = bytes;

    if (prev && prev->state && prev->parsed_schema.fields) {
        if (bytes == prev->state_size &&
            out->parsed_schema.schema_hash == prev->parsed_schema.schema_hash &&
            cstr_eq(out->schema, prev->schema)) {
            MemoryCopy(out->state, prev->state, bytes);
        } else if (!jit_migrate_state(&prev->parsed_schema, prev->state,
                                      &out->parsed_schema, out->state, bytes, NULL)) {
            cstr_fmt(err, cap, "AppState migration failed");
            goto fail;
        }
        if (out_migrated) *out_migrated = 1;
    }
    module_bounds(out->handle, &out->mod_load, &out->mod_lo, &out->mod_hi);
    return 1;

fail:
    loaded_module_release(out);
    return 0;
}

void jit_register_bounds(void *state, u64 sz, DrawStream *ds, const HostAPI *host, Arena *arena) {
    if (!g_rt.use_bounds || !g_primary_mod.bound_reg) return;
    ModuleBoundRegFn reg = g_primary_mod.bound_reg;
    loaded_module_register_host_bounds(&g_primary_mod, host);
    if (state && sz > 0) reg(state, (usize)sz);
    fastc_register_bounds(&g_rt.guest.app, reg);
    reg(&g_rt.guest.app, sizeof(g_rt.guest.app));
    reg(g_rt.guest.app_title, sizeof(g_rt.guest.app_title));
    if (ds)                   reg(ds, sizeof(DrawStream));
    if (arena)                reg(arena, sizeof(Arena));
    if (g_rt.guest.frame_arenas[0]) reg(g_rt.guest.frame_arenas[0], FRAME_ARENA_SIZE);
    if (g_rt.guest.frame_arenas[1]) reg(g_rt.guest.frame_arenas[1], FRAME_ARENA_SIZE);
}

static void jit_guest_init(void *state, DrawStream *ds, const HostAPI *host) {
    draw_stream_reset(ds);
    fastc_init(&g_rt.guest.app, ds, host);
    undo_bind(&g_rt.guest.app, state, g_rt.guest.app_state_sz);
    jit_register_bounds(state, g_rt.guest.app_state_sz, ds, host, &g_rt.guest.frame_arena);
    if (g_rt.guest.procs.setup) g_rt.guest.procs.setup(&g_rt.guest.app, state);
    jit_settings_commit();
}

void jit_guest_reloaded(void) {
    jit_asset_cache_clear();
    if (!g_rt.guest.app.ui) fastc_init(&g_rt.guest.app, &g_rt.draw_stream, &g_rt.host_api);
    draw_stream_reset(&g_rt.draw_stream);
    fastc_reset_ui(&g_rt.guest.app);
    undo_bind(&g_rt.guest.app, g_rt.guest.app_state, g_rt.guest.app_state_sz);
    plugins_rebind_undo();
    jit_register_bounds(g_rt.guest.app_state, g_rt.guest.app_state_sz, &g_rt.draw_stream, &g_rt.host_api, &g_rt.guest.frame_arena);
}

FrameOutput jit_guest_step(const FrameInput *in, int *out_crashed) {
    FrameOutput out;
    MemoryZero(&out, sizeof(out));
    if (out_crashed) *out_crashed = 0;
    if (!g_primary_mod.handle || !g_rt.guest.procs.draw || !in) {
        if (out_crashed) *out_crashed = 1;
        return out;
    }
    jit_host_swap_arena();
    FrameInput copy = *in;
    fastc_begin(&g_rt.guest.app, &copy, &g_rt.guest.frame_arena);
    g_rt.guest.procs.draw(&g_rt.guest.app, g_rt.guest.app_state);
    out = fastc_end(&g_rt.guest.app);
    jit_settings_commit();
    out.window_title = g_rt.guest.app_title;
    return out;
}

void jit_guest_shutdown(void) {
    fastc_shutdown(&g_rt.guest.app);
}

void jit_close_module(void) {
    if (!g_primary_mod.handle) return;
    g_rt.guest.procs = (PluginProcs){0};
    g_rt.guest.mod_load = g_rt.guest.mod_lo = g_rt.guest.mod_hi = 0;
    g_rt.guest.app_state = NULL;
    g_rt.guest.app_state_sz = 0;
    g_rt.guest.state_schema = NULL;
    g_rt.guest.state_parsed = NULL;
    loaded_module_release(&g_primary_mod);
}

int jit_activate_module(int fd, const char *schema, int initial, char *err, usize cap) {
    if (!g_rt.is_guest || !!initial != !g_primary_mod.handle) {
        if (err && cap) cstr_fmt(err, cap, "invalid module activation");
        if (fd >= 0) os_file_close_handle(fd);
        return 0;
    }
    LoadedModule staged;
    if (!loaded_module_prepare(&staged, fd, schema, initial ? NULL : &g_primary_mod, 1, NULL, err, cap)) {
        return 0;
    }
    PluginProcs next = {
        .setup     = (void (*)(App *, void *))os_lib_sym(staged.handle, "setup"),
        .on_reload = (void (*)(App *, void *))os_lib_sym(staged.handle, "on_reload"),
        .draw      = (void (*)(App *, void *))os_lib_sym(staged.handle, "draw"),
    };
    if (!next.draw) {
        if (err && cap) cstr_fmt(err, cap, "module missing draw");
        loaded_module_release(&staged);
        return 0;
    }

    /* Publish only after all fallible work. Guest callback faults are fatal. */
    LoadedModule old = g_primary_mod;
    g_primary_mod = staged;
    g_rt.guest.mod_load = staged.mod_load;
    g_rt.guest.mod_lo   = staged.mod_lo;
    g_rt.guest.mod_hi   = staged.mod_hi;
    cstr_fmt(g_rt.guest.plugin_name, sizeof(g_rt.guest.plugin_name), "%s", staged.desc_name);
    g_rt.guest.plugin_caps = staged.capabilities |
                       (next.setup ? MODULE_CAP_SETUP : 0u) |
                       (next.on_reload ? MODULE_CAP_ON_RELOAD : 0u);
    g_rt.use_bounds = staged.bounds;
    g_rt.guest.procs = next;
    g_rt.active_gen = ++g_next_gen;
    g_rt.guest.app_state = staged.state;
    g_rt.guest.app_state_sz = staged.state_size;
    g_rt.guest.state_schema = staged.schema;
    g_rt.guest.state_parsed = &g_primary_mod.parsed_schema;
    if (initial) {
        jit_guest_init(staged.state, &g_rt.draw_stream, &g_rt.host_api);
    } else {
        UIStateSnapshot saved_ui;
        fastc_ui_state_save(&g_rt.guest.app, &saved_ui);
        jit_guest_reloaded();
        fastc_ui_state_restore(&g_rt.guest.app, &saved_ui);
        if (next.on_reload) {
            next.on_reload(&g_rt.guest.app, staged.state);
            jit_settings_commit();
        }
    }
    if (old.handle) loaded_module_release(&old);
    return 1;
}

void jit_shutdown_all(void) {
    jit_stop_bg_clang();
    jit_asset_cache_clear();
}
#else
void jit_register_bounds(void *state, u64 sz, DrawStream *ds, const HostAPI *host, Arena *arena) {
    (void)state;
    (void)sz;
    (void)ds;
    (void)host;
    (void)arena;
}
void jit_guest_reloaded(void) {}
void jit_asset_cache_clear(void) {}
FrameOutput jit_guest_step(const FrameInput *in, int *out_crashed) {
    (void)in;
    if (out_crashed) *out_crashed = 1;
    FrameOutput out;
    MemoryZero(&out, sizeof(out));
    return out;
}
void jit_guest_shutdown(void) { fastc_shutdown(&g_rt.guest.app); }
void jit_shutdown_all(void) { jit_stop_bg_clang(); }
#endif /* USE_LIBTCC_JIT */
