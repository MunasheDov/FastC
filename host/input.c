#include "host_internal.h"
#include "os.h"

void platform_key_mask_set(u32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] |= (1u << (k & 31));
}
void platform_key_mask_clear(u32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] &= ~(1u << (k & 31));
}
int platform_key_mask_get(const u32 mask[4], int k) {
    if (k <= 0 || k >= 128) return 0;
    return (mask[k >> 5] & (1u << (k & 31))) != 0;
}

/* ---- FrameInput Prefill (single snapshot path for live/step/replay/export) ---- */
static int input_mask_nonzero(const u32 mask[4]) {
    return (mask[0] | mask[1] | mask[2] | mask[3]) != 0;
}

static void input_clear_pending(void) {
    MemoryZero(g_rt.in.pending_keys_down, sizeof(g_rt.in.pending_keys_down));
    MemoryZero(g_rt.in.pending_keys_up, sizeof(g_rt.in.pending_keys_up));
    MemoryZero(g_rt.in.pending_keys_repeat, sizeof(g_rt.in.pending_keys_repeat));
    g_rt.in.pending_mouse_down = 0;
    g_rt.in.pending_mouse_up = 0;
    g_rt.in.pending_nav_back = 0;
    g_rt.in.pending_nav_forward = 0;
    g_rt.in.pending_font_inc = 0;
    g_rt.in.pending_font_dec = 0;
    g_rt.in.pending_font_reset = 0;
    g_rt.in.pending_resized = 0;
    g_rt.in.pending_wheel_x = 0.0f;
    g_rt.in.pending_wheel_y = 0.0f;
    MemoryZero(g_rt.in.pending_text, sizeof(g_rt.in.pending_text));
    g_rt.in.pending_text_len = 0;
    g_rt.in.pending_modifiers = 0;
}

void input_append_text(FrameInput *in, const char *txt, int tlen) {
    if (!in || !txt || tlen <= 0) return;
    u32 room = (u32)HOST_TEXT_INPUT_MAX - Min(in->text_len, (u32)HOST_TEXT_INPUT_MAX);
    u32 n = Min((u32)tlen, room);
    if (n == 0) return;
    MemoryCopy(in->text + in->text_len, txt, n);
    in->text_len += n;
    if (in->text_len < (u32)HOST_TEXT_INPUT_MAX) in->text[in->text_len] = '\0';
    in->has_events = 1;
}

void input_prefill_frame(FrameInput *in, float dt) {
    if (!in) return;
    FrameInput *prev = g_rt.in.has_prev_input ? &g_rt.in.prev_input : NULL;

    in->struct_size = (u32)sizeof(FrameInput);
    in->screen_w = g_rt.win_w;
    in->screen_h = g_rt.win_h;
    in->dt = dt;
    in->time_ns = os_now_ns() - g_rt.start_time_ns;
    in->mouse_x = g_rt.in.mouse_pos.x;
    in->mouse_y = g_rt.in.mouse_pos.y;
    in->mouse_dx = prev ? (in->mouse_x - prev->mouse_x) : 0.0f;
    in->mouse_dy = prev ? (in->mouse_y - prev->mouse_y) : 0.0f;

    /* Merge queued ctl/backend-edge events, then consume them exactly once. */
    for (int i = 0; i < 4; i++) {
        in->keys_went_down[i] |= g_rt.in.pending_keys_down[i];
        in->keys_went_up[i] |= g_rt.in.pending_keys_up[i];
        in->keys_repeat[i] |= g_rt.in.pending_keys_repeat[i];
    }
    in->mouse_went_down |= g_rt.in.pending_mouse_down;
    in->mouse_went_up |= g_rt.in.pending_mouse_up;
    if (g_rt.in.pending_nav_back) in->nav_back = 1;
    if (g_rt.in.pending_nav_forward) in->nav_forward = 1;
    if (g_rt.in.pending_font_inc) in->font_inc = 1;
    if (g_rt.in.pending_font_dec) in->font_dec = 1;
    if (g_rt.in.pending_font_reset) in->font_reset = 1;
    if (g_rt.in.pending_resized) in->resized = 1;
    in->wheel_x += g_rt.in.pending_wheel_x;
    in->wheel_y += g_rt.in.pending_wheel_y;
    if (g_rt.in.scroll_lines == 0.0f) {
        g_rt.in.scroll_lines = os_system_scroll_lines();
    }
    in->scroll_lines = g_rt.in.scroll_lines;
    if (g_rt.in.pending_text_len > 0) {
        input_append_text(in, (const char *)g_rt.in.pending_text, (int)g_rt.in.pending_text_len);
    }
    u32 pending_mods = g_rt.in.pending_modifiers;
    input_clear_pending();

    MemoryCopy(in->keys_held, g_rt.in.held_keys, sizeof(in->keys_held));
    in->mouse_held = g_rt.in.held_mouse;
    in->modifiers = pending_mods;
    if (platform_key_mask_get(in->keys_held, KEY_SHIFT)) in->modifiers |= MODIFIER_SHIFT;
    if (platform_key_mask_get(in->keys_held, KEY_CTRL))  in->modifiers |= MODIFIER_CTRL;
    if (platform_key_mask_get(in->keys_held, KEY_ALT))   in->modifiers |= MODIFIER_ALT;

    if (input_mask_nonzero(in->keys_went_down) || input_mask_nonzero(in->keys_went_up) ||
        input_mask_nonzero(in->keys_repeat) || in->mouse_went_down || in->mouse_went_up ||
        in->wheel_x != 0.0f || in->wheel_y != 0.0f || in->text_len > 0 ||
        in->nav_back || in->nav_forward || in->font_inc || in->font_dec || in->font_reset ||
        in->resized ||
        in->mouse_dx != 0.0f || in->mouse_dy != 0.0f) {
        in->has_events = 1;
    }
    if (g_rt.force_redraw) in->has_events = 1;
}

void input_commit_frame(const FrameInput *in) {
    if (!in) return;
    g_rt.in.prev_input = *in;
    g_rt.in.has_prev_input = 1;
}

static char *g_dropped_paths[HOST_DROP_MAX];
static u32   g_dropped_count = 0;
static int   g_drop_has_pos = 0;
static f32   g_drop_x = 0.0f;
static f32   g_drop_y = 0.0f;

void host_set_drop_pos(f32 x, f32 y) {
    g_drop_has_pos = 1;
    g_drop_x = x;
    g_drop_y = y;
}

int host_take_drop_pos(f32 *out_x, f32 *out_y) {
    int has = g_drop_has_pos;
    if (out_x) *out_x = g_drop_x;
    if (out_y) *out_y = g_drop_y;
    g_drop_has_pos = 0;
    return has;
}

void host_push_dropped_path(const char *path) {
    if (!path || !path[0]) return;
    if (g_dropped_count >= HOST_DROP_MAX) return;
    char *copy = os_strdup(path);
    if (!copy) return;
    g_dropped_paths[g_dropped_count++] = copy;
    g_rt.force_redraw = 1;
}

u32 host_take_dropped_paths(char **out_paths, u32 cap) {
    u32 n = g_dropped_count;
    if (n == 0) return 0;
    u32 take = (out_paths && cap > 0) ? Min(n, cap) : 0u;
    for (u32 i = 0; i < take; ++i) {
        out_paths[i] = g_dropped_paths[i];
        g_dropped_paths[i] = NULL;
    }
    for (u32 i = take; i < n; ++i) {
        os_mem_free(g_dropped_paths[i]);
        g_dropped_paths[i] = NULL;
    }
    g_dropped_count = 0;
    return take;
}

void host_clear_dropped_paths(void) {
    for (u32 i = 0; i < g_dropped_count; ++i) {
        os_mem_free(g_dropped_paths[i]);
        g_dropped_paths[i] = NULL;
    }
    g_dropped_count = 0;
}

static char *g_hover_paths[HOST_DROP_MAX];
static u32   g_hover_count = 0;
static b32   g_hover_active = 0;
static b32   g_hover_dirty = 0;
static b32   g_hover_paths_changed = 0;
static f32   g_hover_x = 0.0f;
static f32   g_hover_y = 0.0f;

static void host_drag_hover_free_paths(void) {
    for (u32 i = 0; i < g_hover_count; ++i) {
        os_mem_free(g_hover_paths[i]);
        g_hover_paths[i] = NULL;
    }
    g_hover_count = 0;
}

void host_drag_hover_begin(const char *const *paths, u32 count, f32 x, f32 y) {
    host_drag_hover_free_paths();
    if (paths && count > 0u) {
        u32 n = Min(count, (u32)HOST_DROP_MAX);
        for (u32 i = 0; i < n; ++i) {
            if (!paths[i] || !paths[i][0]) continue;
            char *dup = os_strdup(paths[i]);
            if (dup) g_hover_paths[g_hover_count++] = dup;
        }
    }
    g_hover_active = 1;
    g_hover_x = x;
    g_hover_y = y;
    g_hover_paths_changed = 1;
    g_hover_dirty = 1;
    g_rt.force_redraw = 1;
}

void host_drag_hover_move(f32 x, f32 y) {
    if (!g_hover_active) {
        g_hover_active = 1;
        g_hover_paths_changed = 1;
    }
    if (g_hover_x != x || g_hover_y != y || g_hover_paths_changed) {
        g_hover_x = x;
        g_hover_y = y;
        g_hover_dirty = 1;
        g_rt.force_redraw = 1;
    }
}

void host_drag_hover_end(void) {
    if (!g_hover_active && g_hover_count == 0u) return;
    host_drag_hover_free_paths();
    g_hover_active = 0;
    g_hover_paths_changed = 0;
    g_hover_dirty = 1;
    g_rt.force_redraw = 1;
}

b32 host_poll_drag_hover(b32 *out_active, b32 *out_paths_changed,
                         f32 *out_x, f32 *out_y,
                         const char *const **out_paths, u32 *out_count) {
    if (!g_hover_dirty) return 0;
    g_hover_dirty = 0;
    b32 pc = g_hover_paths_changed;
    g_hover_paths_changed = 0;
    if (out_active) *out_active = g_hover_active;
    if (out_paths_changed) *out_paths_changed = pc;
    if (out_x) *out_x = g_hover_x;
    if (out_y) *out_y = g_hover_y;
    if (out_paths) *out_paths = (const char *const *)g_hover_paths;
    if (out_count) *out_count = g_hover_count;
    return 1;
}

static int g_window_focus_gained = 0;
static volatile i32 g_os_theme_changed = 0;

void host_note_window_focus(void) {
    g_window_focus_gained = 1;
}

int host_take_window_focus(void) {
    int f = g_window_focus_gained;
    g_window_focus_gained = 0;
    return f;
}

void host_note_os_theme_changed(void) {
    __atomic_store_n(&g_os_theme_changed, 1, __ATOMIC_RELEASE);
}

b32 host_take_os_theme_changed(void) {
    return __atomic_exchange_n(&g_os_theme_changed, 0, __ATOMIC_ACQ_REL) ? 1 : 0;
}
