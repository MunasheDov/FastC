/*
 * Live-C Tetris Plugin (100% libc-free, Marshal-migratable, libtcc -b safe).
 * Controls:
 *   Left / Right (or A / D) : Move piece (with DAS/ARR)
 *   Up / X / W              : Rotate clockwise (SRS wall kicks)
 *   Z                       : Rotate counter-clockwise
 *   Down / S                : Soft drop (+1/cell)
 *   Space                   : Hard drop (+2/cell)
 *   C / Shift               : Hold piece
 *   P / Esc                 : Pause / Resume
 *   R / Enter (on Game Over): New game
 *
 * No #defines: board geometry and gameplay tunables live in AppState
 * (cfg_board and cfg fields, initialized in reset_game, migrated and
 * inspectable live, resizable at runtime within array capacity). Only
 * array maxima remain compile-time literals in app_state.h.
 */

#include "fastc.h"
#include "oklab.h"
#include "app_state.h"

/* Preserve const and lvalue access without crossing array boundaries.
   Pass only side-effect-free indices. */
#define CELL(s, i) (*((i) < 256 ? &(s)->board[i] : (i) < 512 ? \
                      &(s)->board_mid[(i)-256] : &(s)->board_end[(i)-512]))

/* ============================ RNG & 7-Bag ============================ */
internal u32 xorshift32(u32 *state) {
    u32 x = *state;
    if (x == 0u) x = 0xA341316Cu;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

internal void bag_refill(App *app, AppState *st) {
    (void)app;
    while (st->queue_len <= 7) {
        i32 bag[7] = { 0, 1, 2, 3, 4, 5, 6 };
        for (i32 i = 6; i > 0; i--) {
            i32 j = (i32)(xorshift32(&st->rng_state) % (u32)(i + 1));
            i32 tmp = bag[i];
            bag[i] = bag[j];
            bag[j] = tmp;
        }
        for (i32 i = 0; i < 7 && st->queue_len < 32; i++) {
            st->queue[st->queue_len++] = bag[i];
        }
    }
}

internal void spawn_piece(App *app, AppState *st, i32 type);
internal void sfx_gameover(App *app, AppState *st);

internal i32 bag_pop(App *app, AppState *st) {
    if (st->queue_len <= 0) bag_refill(app, st);
    i32 piece = st->queue[0];
    for (i32 i = 1; i < st->queue_len; i++) {
        st->queue[i - 1] = st->queue[i];
    }
    st->queue_len--;
    bag_refill(app, st);
    return piece;
}

/* ============================ Live Board Geometry ============================ */
/* Dimensions are AppState fields (cfg_board_*), defaulted in reset_game and
   refilled in app_reloaded when zero (fresh migration). board_apply_resize()
   is the ONLY path that re-lays-out cells; it clamps to capacity, keeps the
   visible stack bottom-anchored, and resets transient piece/clear state. */
internal i32 board_w(App *app, const AppState *st) {
    (void)app;
    return Clamp(4, st->cfg_board_w, 20);
}
internal i32 board_h(App *app, const AppState *st) {
    (void)app;
    return Clamp(6, st->cfg_board_h, 32);
}
internal i32 board_hidden(App *app, const AppState *st) {
    i32 h = board_h(app, st);
    return Clamp(0, st->cfg_board_hidden, h - 4);
}
internal i32 board_vis_h(App *app, const AppState *st) { return board_h(app, st) - board_hidden(app, st); }
internal i32 next_preview(App *app, const AppState *st) {
    (void)app;
    return Clamp(1, st->cfg_next_preview, 8);
}

internal void board_cfg_defaults(App *app, AppState *st) {
    if (st->cfg_board_w <= 0) st->cfg_board_w = 10;
    if (st->cfg_board_h <= 0) st->cfg_board_h = 22;
    /* Zero-filled migration reads as 0 hidden rows; treat 0 as unset only
       for the untouched default board (explicit 0 after a resize sticks
       because cfg_board_vis_h is then already maintained > 0 alongside). */
    if (st->cfg_board_hidden <= 0 && st->cfg_board_vis_h <= 0) st->cfg_board_hidden = 2;
    else if (st->cfg_board_hidden < 0) st->cfg_board_hidden = 2;
    if (st->cfg_board_vis_h <= 0) st->cfg_board_vis_h = st->cfg_board_h - st->cfg_board_hidden;
    if (st->cfg_next_preview <= 0) st->cfg_next_preview = 4;
    st->cfg_board_w = board_w(app, st);
    st->cfg_board_h = board_h(app, st);
    st->cfg_board_hidden = board_hidden(app, st);
    st->cfg_board_vis_h = board_vis_h(app, st);
    st->cfg_next_preview = next_preview(app, st);
}

/* Re-layout board cells for new dims (bottom-anchored copy, clamped).
   Resets live piece/clear/hold-adjacent transient state; score/lines/level
   and the input queue survive. Caller must clamp st->cfg_* first or rely on
   board_cfg_defaults() having run. Returns 1 if geometry changed. */
internal b32 board_apply_resize(App *app, AppState *st, i32 new_w, i32 new_h, i32 new_hidden) {
    i32 old_w = board_w(app, st), old_h = board_h(app, st), old_hidden = board_hidden(app, st);
    new_w = Clamp(4, new_w, 20);
    new_h = Clamp(6, new_h, 32);
    new_hidden = Clamp(0, new_hidden, new_h - 4);
    if (new_w == old_w && new_h == old_h && new_hidden == old_hidden) return 0;

    u8 next[640];
    for (i32 i = 0; i < 640; i++) next[i] = 0;
    i32 copy_w = Min(old_w, new_w);
    i32 copy_h = Min(old_h, new_h);
    for (i32 y = old_h - copy_h; y < old_h; y++) {
        i32 sy = new_h - old_h + y; /* bottom-anchor both boards */
        if (sy < 0) continue;
        for (i32 x = 0; x < copy_w; x++) {
            next[sy * new_w + x] = CELL(st, y * old_w + x);
        }
    }
    for (i32 i = 0; i < 640; i++) CELL(st, i) = next[i];

    st->cfg_board_w = new_w;
    st->cfg_board_h = new_h;
    st->cfg_board_hidden = new_hidden;
    st->cfg_board_vis_h = new_h - new_hidden;

    /* Transient state referenced the old geometry: reset it. */
    st->clear_row_mask = 0;
    st->clear_count = 0;
    st->clear_timer = 0.0f;
    st->fall_timer = 0.0f;
    st->lock_timer = 0.0f;
    st->lock_resets = 0;
    st->is_grounded = 0;
    st->das_dir = 0;
    st->das_timer = 0.0f;
    st->arr_timer = 0.0f;
    st->soft_timer = 0.0f;
    if (!st->game_over) {
        spawn_piece(app, st, bag_pop(app, st));
    }
    return 1;
}

/* ============================ Board & Piece Logic ============================ */
internal b32 piece_cell(i32 type, i32 rot, i32 rx, i32 ry) {
const u16 TETRO_MASKS[7][4] = {
    /* I */ { 0x0F00u, 0x2222u, 0x00F0u, 0x4444u },
    /* O */ { 0x6600u, 0x6600u, 0x6600u, 0x6600u },
    /* T */ { 0x4E00u, 0x4640u, 0x0E40u, 0x4C40u },
    /* S */ { 0x6C00u, 0x4620u, 0x06C0u, 0x8C40u },
    /* Z */ { 0xC600u, 0x2640u, 0x0C60u, 0x4C80u },
    /* J */ { 0x8E00u, 0x6440u, 0x0E20u, 0x44C0u },
    /* L */ { 0x2E00u, 0x4460u, 0x0E80u, 0xC440u }
};
    if (type < 0 || type >= 7 || rx < 0 || rx >= 4 || ry < 0 || ry >= 4) return 0;
    i32 r = rot & 3;
    u16 mask = TETRO_MASKS[type][r];
    i32 bit = 15 - (ry * 4 + rx);
    return ((mask >> bit) & 1u) != 0;
}

internal b32 piece_fits(App *app, const AppState *st, i32 type, i32 rot, i32 px, i32 py) {
    for (i32 ry = 0; ry < 4; ry++) {
        for (i32 rx = 0; rx < 4; rx++) {
            if (!piece_cell(type, rot, rx, ry)) continue;
            i32 bx = px + rx;
            i32 by = py + ry;
            if (bx < 0 || bx >= board_w(app, st) || by >= board_h(app, st)) return 0;
            if (by >= 0 && CELL(st, by * board_w(app, st) + bx) != 0) return 0;
        }
    }
    return 1;
}

internal f32 gravity_interval(i32 level) {
    /* Smooth speed curve from 0.80s at level 1 down to 0.05s at level 15+ */
    const f32 SPEEDS[15] = {
        0.80f, 0.70f, 0.60f, 0.50f, 0.42f,
        0.35f, 0.28f, 0.22f, 0.17f, 0.13f,
        0.10f, 0.08f, 0.07f, 0.06f, 0.05f
    };
    i32 idx = Clamp(0, level - 1, 14);
    return SPEEDS[idx];
}

internal void spawn_piece(App *app, AppState *st, i32 type) {
    st->cur_type = type;
    st->cur_rot = 0;
    /* Center the 4-wide spawn box on the live board width (O is 2-wide at
       cols 1..2 of its box, hence +1). */
    st->cur_x = (board_w(app, st) - 4) / 2 + ((type == 1) ? 1 : 0);
    st->cur_y = 0;
    st->fall_timer = 0.0f;
    st->lock_timer = 0.0f;
    st->lock_resets = 0;
    st->is_grounded = 0;
    st->last_was_rotate = 0;

    if (!piece_fits(app, st, st->cur_type, st->cur_rot, st->cur_x, st->cur_y)) {
        st->game_over = 1;
        sfx_gameover(app, st);
        if (st->score > st->high_score) st->high_score = st->score;
    }
}

internal void reset_game(App *app, AppState *st) {
    /* Only explicit restarts are reversible, not setup or gameplay ticks. */
    if (st->initialized) undo_push(app, st, sizeof(*st));
    i32 best = st->high_score;
    u32 seed = st->rng_state ? st->rng_state : 0x5EED1234u;
    f32 fpx = (st->font_px > 0.0f) ? st->font_px : 16.0f;
    /* Preserve live geometry across restarts (board size survives New Game;
       change it explicitly via eval cfg_board_*). */
    i32 keep_w = st->cfg_board_w, keep_h = st->cfg_board_h;
    i32 keep_hidden = st->cfg_board_hidden, keep_preview = st->cfg_next_preview;
    i32 keep_muted = st->muted, keep_hide_ghost = st->hide_ghost;

    MemoryZeroStruct(st);
    st->high_score = best;
    st->rng_state = seed ^ 0x9E3779B9u;
    st->font_px = fpx;
    st->cfg_board_w = keep_w;
    st->cfg_board_h = keep_h;
    st->cfg_board_hidden = keep_hidden;
    st->cfg_next_preview = keep_preview;
    st->muted = keep_muted;
    st->hide_ghost = keep_hide_ghost;
    board_cfg_defaults(app, st);
    st->applied_board_w = st->cfg_board_w;
    st->applied_board_h = st->cfg_board_h;
    st->applied_board_hidden = st->cfg_board_hidden;
    /* Gameplay tunables: defaults on (re)start; preserved across hot reload
       by Marshal migration (appended fields zero-fill, refilled below). */
    st->cfg_das_delay        = 0.150f;
    st->cfg_arr_rate         = 0.040f;
    st->cfg_soft_drop_rate   = 0.040f;
    st->cfg_lock_delay       = 0.500f;
    st->cfg_max_lock_resets  = 15;
    st->cfg_clear_flash_dur  = 0.180f;
    /* SFX volumes (0 = muted; tweak live via eval cfg_vol_*). */
    st->cfg_vol_move     = 0.15f;
    st->cfg_vol_rotate   = 0.20f;
    st->cfg_vol_drop     = 0.35f;
    st->cfg_vol_lock     = 0.25f;
    st->cfg_vol_clear    = 0.40f;
    st->cfg_vol_gameover = 0.40f;
    st->cfg_vol_hold     = 0.20f;
    st->sfx_frames = 0;
    st->hold_type = -1;
    st->level = 1;
    st->combo = -1;
    st->initialized = 1;

    bag_refill(app, st);
    i32 first = bag_pop(app, st);
    spawn_piece(app, st, first);
}

/* ---- SFX (audio_tone blips; volumes in AppState, 0 = mute) ---- */
internal void sfx_tone(App *app, AppState *st, f32 vol, f32 freq, i32 ms) {
    if (!app->host || !app->host->audio_tone || !st || st->muted || vol <= 0.0f) return;
    if (vol > 1.0f) vol = 1.0f;
    app->host->audio_tone(freq, ms, vol);
}
internal void sfx_move(App *app, AppState *st) {
    /* Rate-limit lateral ticks to ~every 3 frames (DAS walk). */
    if (st->sfx_frames < 3) return;
    st->sfx_frames = 0;
    sfx_tone(app, st, st->cfg_vol_move, 220.0f, 30);
}
internal void sfx_rotate(App *app, AppState *st) { sfx_tone(app, st, st->cfg_vol_rotate, 330.0f, 40); }
internal void sfx_hold(App *app, AppState *st) { sfx_tone(app, st, st->cfg_vol_hold, 520.0f, 50); }
internal void sfx_drop(App *app, AppState *st) {
    sfx_tone(app, st, st->cfg_vol_drop, 110.0f, 90);
    sfx_tone(app, st, st->cfg_vol_drop * 0.6f, 82.0f, 120);
}
internal void sfx_lock(App *app, AppState *st) { sfx_tone(app, st, st->cfg_vol_lock, 180.0f, 45); }
internal void sfx_clear(App *app, AppState *st, i32 lines) {
    /* Ascending arpeggio scaled by lines cleared (1..4). */
    const f32 NOTES[4] = { 523.25f, 659.25f, 783.99f, 1046.5f };
    i32 n = Clamp(0, lines, 4);
    for (i32 i = 0; i < n; i++)
        sfx_tone(app, st, st->cfg_vol_clear, NOTES[i], 70);
    if (lines >= 4) sfx_tone(app, st, st->cfg_vol_clear, 1318.5f, 120);
}
internal void sfx_gameover(App *app, AppState *st) {
    sfx_tone(app, st, st->cfg_vol_gameover, 392.0f, 160);
    sfx_tone(app, st, st->cfg_vol_gameover, 311.0f, 160);
    sfx_tone(app, st, st->cfg_vol_gameover, 233.0f, 280);
}

internal b32 try_move(App *app, AppState *st, i32 dx, i32 dy) {
    if (piece_fits(app, st, st->cur_type, st->cur_rot, st->cur_x + dx, st->cur_y + dy)) {
        st->cur_x += dx;
        st->cur_y += dy;
        st->last_was_rotate = 0;
        if (dy == 0 && st->is_grounded && st->lock_resets < st->cfg_max_lock_resets) {
            st->lock_timer = 0.0f;
            st->lock_resets++;
        }
        return 1;
    }
    return 0;
}

internal b32 try_rotate(App *app, AppState *st, i32 dir) {
const i8 KICKS_I[8][5][2] = {
    { { 0, 0}, {-2, 0}, { 1, 0}, {-2, 1}, { 1,-2} }, /* 0->1 */
    { { 0, 0}, {-1, 0}, { 2, 0}, {-1,-2}, { 2, 1} }, /* 1->2 */
    { { 0, 0}, { 2, 0}, {-1, 0}, { 2,-1}, {-1, 2} }, /* 2->3 */
    { { 0, 0}, { 1, 0}, {-2, 0}, { 1, 2}, {-2,-1} }, /* 3->0 */
    { { 0, 0}, { 2, 0}, {-1, 0}, { 2,-1}, {-1, 2} }, /* 1->0 */
    { { 0, 0}, { 1, 0}, {-2, 0}, { 1, 2}, {-2,-1} }, /* 2->1 */
    { { 0, 0}, {-2, 0}, { 1, 0}, {-2, 1}, { 1,-2} }, /* 3->2 */
    { { 0, 0}, {-1, 0}, { 2, 0}, {-1,-2}, { 2, 1} }  /* 0->3 */
};
const i8 KICKS_JLSTZ[8][5][2] = {
    { { 0, 0}, {-1, 0}, {-1,-1}, { 0, 2}, {-1, 2} }, /* 0->1 */
    { { 0, 0}, { 1, 0}, { 1, 1}, { 0,-2}, { 1,-2} }, /* 1->2 */
    { { 0, 0}, { 1, 0}, { 1,-1}, { 0, 2}, { 1, 2} }, /* 2->3 */
    { { 0, 0}, {-1, 0}, {-1, 1}, { 0,-2}, {-1,-2} }, /* 3->0 */
    { { 0, 0}, { 1, 0}, { 1, 1}, { 0,-2}, { 1,-2} }, /* 1->0 */
    { { 0, 0}, {-1, 0}, {-1,-1}, { 0, 2}, {-1, 2} }, /* 2->1 */
    { { 0, 0}, {-1, 0}, {-1, 1}, { 0,-2}, {-1,-2} }, /* 3->2 */
    { { 0, 0}, { 1, 0}, { 1,-1}, { 0, 2}, { 1, 2} }  /* 0->3 */
};
    /* dir: +1 CW, -1 CCW */
    if (st->cur_type == 1) return 1; /* O piece does not kick */
    i32 old_rot = st->cur_rot & 3;
    i32 new_rot = (old_rot + (dir > 0 ? 1 : 3)) & 3;
    i32 trans = (dir > 0) ? old_rot : (4 + new_rot);

    for (i32 k = 0; k < 5; k++) {
        i32 kx = (st->cur_type == 0) ? (i32)KICKS_I[trans][k][0] : (i32)KICKS_JLSTZ[trans][k][0];
        i32 ky = (st->cur_type == 0) ? (i32)KICKS_I[trans][k][1] : (i32)KICKS_JLSTZ[trans][k][1];
        if (piece_fits(app, st, st->cur_type, new_rot, st->cur_x + kx, st->cur_y + ky)) {
            st->cur_rot = new_rot;
            st->cur_x += kx;
            st->cur_y += ky;
            st->last_was_rotate = 1;
            if (st->is_grounded && st->lock_resets < st->cfg_max_lock_resets) {
                st->lock_timer = 0.0f;
                st->lock_resets++;
            }
            return 1;
        }
    }
    return 0;
}

internal b32 try_rotate_180(App *app, AppState *st) {
    if (st->cur_type == 1) return 1;
    i32 new_rot = (st->cur_rot + 2) & 3;
    const i8 KICKS_180[5][2] = { {0, 0}, {0, -1}, {1, 0}, {-1, 0}, {0, 1} };
    for (i32 k = 0; k < 5; ++k) {
        i32 kx = (i32)KICKS_180[k][0];
        i32 ky = (i32)KICKS_180[k][1];
        if (piece_fits(app, st, st->cur_type, new_rot, st->cur_x + kx, st->cur_y + ky)) {
            st->cur_rot = new_rot;
            st->cur_x += kx;
            st->cur_y += ky;
            st->last_was_rotate = 1;
            if (st->is_grounded && st->lock_resets < st->cfg_max_lock_resets) {
                st->lock_timer = 0.0f;
                st->lock_resets++;
            }
            return 1;
        }
    }
    return 0;
}

internal b32 detect_tspin(App *app, const AppState *st) {
    if (st->cur_type != 2 || !st->last_was_rotate) return 0;
    i32 bw = board_w(app, st);
    i32 bh = board_h(app, st);
    i32 cx = st->cur_x + 1;
    i32 cy = st->cur_y + 1;
    const i32 CORNERS[4][2] = { {-1, -1}, {1, -1}, {-1, 1}, {1, 1} };
    i32 blocked = 0;
    for (i32 i = 0; i < 4; ++i) {
        i32 x = cx + CORNERS[i][0];
        i32 y = cy + CORNERS[i][1];
        if (x < 0 || x >= bw || y < 0 || y >= bh || CELL(st, y * bw + x) != 0) blocked++;
    }
    return blocked >= 3;
}

internal i32 compute_ghost_y(App *app, const AppState *st) {
    i32 gy = st->cur_y;
    while (piece_fits(app, st, st->cur_type, st->cur_rot, st->cur_x, gy + 1)) {
        gy++;
    }
    return gy;
}

internal void commit_line_clear(App *app, AppState *st) {
    i32 bw = board_w(app, st), bh = board_h(app, st);
    i32 dst_y = bh - 1;
    for (i32 y = bh - 1; y >= 0; y--) {
        if ((st->clear_row_mask & (1u << y)) != 0u) continue;
        if (dst_y != y) {
            for (i32 x = 0; x < bw; x++) {
                CELL(st, dst_y * bw + x) = CELL(st, y * bw + x);
            }
        }
        dst_y--;
    }
    while (dst_y >= 0) {
        for (i32 x = 0; x < bw; x++) {
            CELL(st, dst_y * bw + x) = 0;
        }
        dst_y--;
    }

    i32 cleared = st->clear_count;
    st->clear_row_mask = 0u;
    st->clear_count = 0;
    st->clear_timer = 0.0f;

    if (cleared > 0) {
        sfx_clear(app, st, cleared);
        const i32 BASE_PTS[5] = { 0, 100, 300, 500, 800 };
        const i32 TSPIN_PTS[4] = { 400, 800, 1200, 1600 };
        b32 is_tspin = st->last_tspin != 0;
        b32 is_tetris = (cleared == 4);
        b32 is_difficult = is_tetris || is_tspin;
        i32 pts = is_tspin ? (TSPIN_PTS[Clamp(0, cleared, 3)] * st->level)
                           : (BASE_PTS[Clamp(0, cleared, 4)] * st->level);
        if (is_difficult && st->b2b_tetris) {
            pts = (pts * 3) / 2;
            st->banner_kind = is_tspin ? 6 : 5;
        } else {
            st->banner_kind = is_tspin ? 6 : cleared;
        }
        st->b2b_tetris = is_difficult ? 1 : 0;
        st->last_tspin = 0;

        st->combo++;
        if (st->combo > 0) {
            pts += 50 * st->combo * st->level;
        }
        st->banner_combo = st->combo;
        st->banner_timer = 1.2f;

        st->score += pts;
        st->lines += cleared;
        st->level = 1 + (st->lines / 10);
        if (st->score > st->high_score) st->high_score = st->score;
    }

    st->hold_used = 0;
    i32 next = bag_pop(app, st);
    spawn_piece(app, st, next);
}

internal void lock_piece(App *app, AppState *st) {
    b32 tspin = detect_tspin(app, st);
    st->lock_flash_timer = 0.14f;
    st->lock_flash_type = st->cur_type;
    st->lock_flash_rot = st->cur_rot;
    st->lock_flash_x = st->cur_x;
    st->lock_flash_y = st->cur_y;

    b32 any_visible = 0;
    for (i32 ry = 0; ry < 4; ry++) {
        for (i32 rx = 0; rx < 4; rx++) {
            if (!piece_cell(st->cur_type, st->cur_rot, rx, ry)) continue;
            i32 bx = st->cur_x + rx;
            i32 by = st->cur_y + ry;
            if (bx >= 0 && bx < board_w(app, st) && by >= 0 && by < board_h(app, st)) {
                CELL(st, by * board_w(app, st) + bx) = (u8)(st->cur_type + 1);
                if (by >= board_hidden(app, st)) any_visible = 1;
            }
        }
    }
    st->pieces_placed++;

    if (!any_visible) {
        st->game_over = 1;
        sfx_gameover(app, st);
        if (st->score > st->high_score) st->high_score = st->score;
        return;
    }

    /* Check for full rows */
    u32 mask = 0u;
    i32 count = 0;
    for (i32 y = 0; y < board_h(app, st); y++) {
        b32 full = 1;
        for (i32 x = 0; x < board_w(app, st); x++) {
            if (CELL(st, y * board_w(app, st) + x) == 0) {
                full = 0;
                break;
            }
        }
        if (full) {
            mask |= (1u << y);
            count++;
        }
    }

    if (count > 0) {
        sfx_lock(app, st);
        st->last_tspin = tspin ? 1 : 0;
        st->clear_row_mask = mask;
        st->clear_count = count;
        st->clear_timer = st->cfg_clear_flash_dur;
    } else {
        sfx_lock(app, st);
        st->last_tspin = 0;
        st->combo = -1;
        st->hold_used = 0;
        i32 next = bag_pop(app, st);
        spawn_piece(app, st, next);
    }
}

internal void do_hard_drop(App *app, AppState *st) {
    i32 start_y = st->cur_y;
    i32 gy = compute_ghost_y(app, st);
    i32 dist = gy - start_y;
    if (dist > 0) {
        st->drop_trail_timer = 0.16f;
        st->drop_trail_type = st->cur_type;
        st->drop_trail_rot = st->cur_rot;
        st->drop_trail_x = st->cur_x;
        st->drop_trail_y0 = start_y;
        st->drop_trail_y1 = gy;
        st->cur_y = gy;
        st->score += dist * 2;
        if (st->score > st->high_score) st->high_score = st->score;
    }
    lock_piece(app, st);
}

internal void do_hold(App *app, AppState *st) {
    if (st->hold_used) return;
    st->hold_used = 1;
    if (st->hold_type < 0) {
        st->hold_type = st->cur_type;
        i32 next = bag_pop(app, st);
        spawn_piece(app, st, next);
    } else {
        i32 swap = st->hold_type;
        st->hold_type = st->cur_type;
        spawn_piece(app, st, swap);
    }
}

/* ============================ Simulation Step ============================ */
internal void update_game(App *app, AppState *st, const FrameInput *in) {
    st->sfx_frames++;
    f32 dt = in->dt;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.05f) dt = 0.05f;

    if (st->banner_timer > 0.0f) {
        st->banner_timer -= dt;
        if (st->banner_timer < 0.0f) st->banner_timer = 0.0f;
    }
    if (st->drop_trail_timer > 0.0f) {
        st->drop_trail_timer -= dt;
        if (st->drop_trail_timer < 0.0f) st->drop_trail_timer = 0.0f;
    }
    if (st->lock_flash_timer > 0.0f) {
        st->lock_flash_timer -= dt;
        if (st->lock_flash_timer < 0.0f) st->lock_flash_timer = 0.0f;
    }

    /* Global hotkeys */
    if (key_went_down(in, 'm')) {
        st->muted = !st->muted;
    }
    if (key_went_down(in, 'r')) {
        reset_game(app, st);
        return;
    }
    if (st->game_over) {
        if (key_went_down(in, KEY_ENTER) || key_went_down(in, KEY_SPACE)) {
            reset_game(app, st);
        }
        return;
    }
    if (key_went_down(in, 'p') || key_went_down(in, KEY_ESCAPE)) {
        st->paused = !st->paused;
        return;
    }
    if (st->paused) return;
    st->elapsed_sec += dt;

    /* Line clear flash pause */
    if (st->clear_timer > 0.0f) {
        st->clear_timer -= dt;
        if (st->clear_timer <= 0.0f) {
            commit_line_clear(app, st);
        }
        return;
    }

    /* Hold piece */
    if (key_went_down(in, 'c') || key_went_down(in, KEY_SHIFT)) {
        do_hold(app, st);
        sfx_hold(app, st);
    }

    /* Rotation */
    if (key_went_down(in, KEY_UP) || key_went_down(in, 'x') || key_went_down(in, 'w')) {
        if (try_rotate(app, st, 1)) sfx_rotate(app, st);
    }
    if (!get_held_modifier_ctrl(in) && key_went_down(in, 'z')) {
        if (try_rotate(app, st, -1)) sfx_rotate(app, st);
    }
    if (key_went_down(in, 'q') || key_went_down(in, 'e')) {
        if (try_rotate_180(app, st)) sfx_rotate(app, st);
    }

    /* Hard drop */
    if (key_went_down(in, KEY_SPACE)) {
        do_hard_drop(app, st);
        sfx_drop(app, st);
        return;
    }

    /* Horizontal movement + DAS/ARR */
    b32 press_left  = key_went_down(in, KEY_LEFT)  || key_went_down(in, 'a');
    b32 press_right = key_went_down(in, KEY_RIGHT) || key_went_down(in, 'd');
    b32 down_left   = key_is_held(in, KEY_LEFT)     || key_is_held(in, 'a');
    b32 down_right  = key_is_held(in, KEY_RIGHT)    || key_is_held(in, 'd');

    if (press_left) {
        if (try_move(app, st, -1, 0)) sfx_move(app, st);
        st->das_dir = -1;
        st->das_timer = 0.0f;
        st->arr_timer = 0.0f;
    } else if (press_right) {
        if (try_move(app, st, 1, 0)) sfx_move(app, st);
        st->das_dir = 1;
        st->das_timer = 0.0f;
        st->arr_timer = 0.0f;
    } else if (st->das_dir == -1 && down_left) {
        st->das_timer += dt;
        if (st->das_timer >= st->cfg_das_delay) {
            st->arr_timer += dt;
            while (st->arr_timer >= st->cfg_arr_rate) {
                st->arr_timer -= st->cfg_arr_rate;
                if (!try_move(app, st, -1, 0)) break;
                sfx_move(app, st);
            }
        }
    } else if (st->das_dir == 1 && down_right) {
        st->das_timer += dt;
        if (st->das_timer >= st->cfg_das_delay) {
            st->arr_timer += dt;
            while (st->arr_timer >= st->cfg_arr_rate) {
                st->arr_timer -= st->cfg_arr_rate;
                if (!try_move(app, st, 1, 0)) break;
                sfx_move(app, st);
            }
        }
    } else {
        st->das_dir = 0;
        st->das_timer = 0.0f;
        st->arr_timer = 0.0f;
    }

    /* Soft drop */
    b32 press_down = key_went_down(in, KEY_DOWN) || key_went_down(in, 's');
    b32 hold_down  = key_is_held(in, KEY_DOWN)    || key_is_held(in, 's');
    if (press_down) {
        if (try_move(app, st, 0, 1)) {
            st->score += 1;
            if (st->score > st->high_score) st->high_score = st->score;
            st->fall_timer = 0.0f;
        }
        st->soft_timer = 0.0f;
    } else if (hold_down) {
        st->soft_timer += dt;
        while (st->soft_timer >= st->cfg_soft_drop_rate) {
            st->soft_timer -= st->cfg_soft_drop_rate;
            if (try_move(app, st, 0, 1)) {
                st->score += 1;
                if (st->score > st->high_score) st->high_score = st->score;
                st->fall_timer = 0.0f;
            } else {
                break;
            }
        }
    } else {
        st->soft_timer = 0.0f;
    }

    /* Gravity & lock delay */
    b32 can_fall = piece_fits(app, st, st->cur_type, st->cur_rot, st->cur_x, st->cur_y + 1);
    if (can_fall) {
        st->is_grounded = 0;
        st->lock_timer = 0.0f;
        st->fall_timer += dt;
        f32 interval = gravity_interval(st->level);
        while (st->fall_timer >= interval) {
            st->fall_timer -= interval;
            if (!try_move(app, st, 0, 1)) {
                st->is_grounded = 1;
                break;
            }
        }
    } else {
        st->is_grounded = 1;
        st->lock_timer += dt;
        if (st->lock_timer >= st->cfg_lock_delay) {
            lock_piece(app, st);
        }
    }
}


void setup(App *app, AppState *st) {
    app->window.title = "FastC Tetris";
    app->window.size = (Vec2){960, 800};
    app->text.size = st->font_px > 0 ? st->font_px : 16;
    if (!st->initialized) {
        st->rng_state = 0x12345678u;
        reset_game(app, st);
    }
    board_cfg_defaults(app, st);
}

/* ============================ Oklab Palette & Custom Draw ============================ */

internal DrawColor piece_color(i32 type) {
    /* Perceptually balanced Oklch hues (L~0.68, C~0.145) for crisp distinction on dark canvas. */
    const f32 HUES[7] = {
        3.56f, /* I: cyan */
        1.64f, /* O: warm yellow */
        5.32f, /* T: violet */
        2.52f, /* S: emerald */
        0.44f, /* Z: coral red */
        4.48f, /* J: cobalt blue */
        1.04f, /* L: amber orange */
    };
    const f32 LUMS[7] = { 0.72f, 0.79f, 0.62f, 0.71f, 0.63f, 0.60f, 0.71f };
    const f32 CHRS[7] = { 0.135f, 0.145f, 0.165f, 0.155f, 0.175f, 0.165f, 0.155f };
    i32 idx = Clamp(0, type, 6);
    return oklch_to_srgb(LUMS[idx], CHRS[idx], HUES[idx], 255);
}

internal void draw_mino(App *app, f32 x, f32 y, f32 sz, DrawColor base, f32 light_boost) {
    if (sz < 2.0f) return;
    DrawColor body = light_boost != 0.0f ? oklab_adjust(base, light_boost, 1.0f) : base;
    DrawColor hi   = oklab_adjust(body, +0.16f, 0.92f);
    DrawColor lo   = oklab_adjust(body, -0.17f, 0.96f);
    DrawColor core = oklab_adjust(body, +0.04f, 1.04f);
    f32 inset = sz >= 10.0f ? 1.0f : 0.0f;
    f32 bx = x + inset;
    f32 by = y + inset;
    f32 bw = sz - inset * 2.0f;
    f32 bh = sz - inset * 2.0f;
    if (bw < 1.0f || bh < 1.0f) return;

    app_rect(app, bx, by, bw, bh, body);
    if (bw >= 6.0f && bh >= 6.0f) {
        f32 edge = bw >= 18.0f ? 2.0f : 1.0f;
        app_rect(app, bx, by, bw, edge, hi);
        app_rect(app, bx, by, edge, bh, hi);
        app_rect(app, bx, by + bh - edge, bw, edge, lo);
        app_rect(app, bx + bw - edge, by, edge, bh, lo);
        if (bw >= 12.0f) {
            f32 pad = edge + 2.0f;
            app_rect(app, bx + pad, by + pad, bw - pad * 2.0f, bh - pad * 2.0f, core);
        }
    }
}

internal void draw_ghost_mino(App *app, f32 x, f32 y, f32 sz, DrawColor base) {
    if (sz < 3.0f) return;
    f32 bx = x + 1.0f;
    f32 by = y + 1.0f;
    f32 bw = sz - 2.0f;
    f32 bh = sz - 2.0f;
    DrawColor fill = base;
    fill.a = 38;
    DrawColor edge = oklab_adjust(base, +0.08f, 0.90f);
    edge.a = 175;
    app_rect(app, bx, by, bw, bh, fill);
    app_rect(app, bx, by, bw, 1.0f, edge);
    app_rect(app, bx, by + bh - 1.0f, bw, 1.0f, edge);
    app_rect(app, bx, by, 1.0f, bh, edge);
    app_rect(app, bx + bw - 1.0f, by, 1.0f, bh, edge);
}

internal void draw_mini_piece(App *app, i32 type, f32 cx, f32 cy, f32 cell, b32 muted) {
    if (type < 0 || type >= 7) return;
    i32 min_x = 4, max_x = -1, min_y = 4, max_y = -1;
    for (i32 ry = 0; ry < 4; ++ry) {
        for (i32 rx = 0; rx < 4; ++rx) {
            if (!piece_cell(type, 0, rx, ry)) continue;
            if (rx < min_x) min_x = rx;
            if (rx > max_x) max_x = rx;
            if (ry < min_y) min_y = ry;
            if (ry > max_y) max_y = ry;
        }
    }
    if (max_x < min_x) return;
    f32 pw = (f32)(max_x - min_x + 1) * cell;
    f32 ph = (f32)(max_y - min_y + 1) * cell;
    f32 ox = cx - pw * 0.5f;
    f32 oy = cy - ph * 0.5f;
    DrawColor col = piece_color(type);
    if (muted) col = oklab_adjust(col, -0.18f, 0.22f);
    for (i32 ry = min_y; ry <= max_y; ++ry) {
        for (i32 rx = min_x; rx <= max_x; ++rx) {
            if (!piece_cell(type, 0, rx, ry)) continue;
            draw_mino(app, ox + (f32)(rx - min_x) * cell, oy + (f32)(ry - min_y) * cell, cell, col, 0.0f);
        }
    }
}

typedef struct {
    const AppState *st;
    i32 bw;
    i32 bh;
    i32 hidden;
    i32 vis_h;
    i32 ghost_y;
} TetrisBoardDrawCtx;

internal void tetris_board_draw(App *app, DrawRect bounds, void *data) {
    const TetrisBoardDrawCtx *ctx = (const TetrisBoardDrawCtx *)data;
    if (!ctx || !ctx->st || bounds.w < 16 || bounds.h < 16) return;
    const AppState *st = ctx->st;
    const UITheme *th = ui_theme();

    f32 cell_w = (f32)(bounds.w - 4) / (f32)ctx->bw;
    f32 cell_h = (f32)(bounds.h - 4) / (f32)ctx->vis_h;
    f32 cell = (f32)(i32)Min(cell_w, cell_h);
    if (cell < 3.0f) cell = 3.0f;
    f32 gw = cell * (f32)ctx->bw;
    f32 gh = cell * (f32)ctx->vis_h;
    f32 ox = (f32)bounds.x + ((f32)bounds.w - gw) * 0.5f;
    f32 oy = (f32)bounds.y + ((f32)bounds.h - gh) * 0.5f;

    /* Outer sunken playfield frame */
    DrawColor bg = (DrawColor){14, 17, 23, 255};
    DrawColor frame = th->border;
    app_rect(app, ox - 2.0f, oy - 2.0f, gw + 4.0f, gh + 4.0f, frame);
    app_rect(app, ox, oy, gw, gh, bg);

    /* Subtle Tufte hairline grid */
    DrawColor grid = (DrawColor){24, 29, 39, 255};
    for (i32 x = 1; x < ctx->bw; ++x) {
        app_rect(app, ox + (f32)x * cell, oy, 1.0f, gh, grid);
    }
    for (i32 y = 1; y < ctx->vis_h; ++y) {
        app_rect(app, ox, oy + (f32)y * cell, gw, 1.0f, grid);
    }

    /* Subtle danger-zone hairline near top 4 rows when stack is high */
    b32 danger = 0;
    for (i32 y = ctx->hidden; y < Min(ctx->bh, ctx->hidden + 4); ++y) {
        for (i32 x = 0; x < ctx->bw; ++x) {
            if (CELL(st, y * ctx->bw + x) != 0) {
                danger = 1;
                break;
            }
        }
        if (danger) break;
    }
    if (danger) {
        app_rect(app, ox, oy, gw, 2.0f, (DrawColor){220, 88, 96, 170});
    }

    /* Hard-drop vertical light trail */
    if (st->drop_trail_timer > 0.0f && st->drop_trail_y1 > st->drop_trail_y0) {
        f32 t = Clamp(0.0f, st->drop_trail_timer / 0.16f, 1.0f);
        DrawColor tc = piece_color(st->drop_trail_type);
        tc.a = (u8)(58.0f * t);
        for (i32 rx = 0; rx < 4; ++rx) {
            i32 top_ry = 4;
            i32 bot_ry = -1;
            for (i32 ry = 0; ry < 4; ++ry) {
                if (piece_cell(st->drop_trail_type, st->drop_trail_rot, rx, ry)) {
                    if (ry < top_ry) top_ry = ry;
                    if (ry > bot_ry) bot_ry = ry;
                }
            }
            if (bot_ry < top_ry) continue;
            i32 bx = st->drop_trail_x + rx;
            if (bx < 0 || bx >= ctx->bw) continue;
            i32 y0 = Max(ctx->hidden, st->drop_trail_y0 + top_ry);
            i32 y1 = Min(ctx->bh, st->drop_trail_y1 + bot_ry + 1);
            if (y1 > y0) {
                app_rect(app, ox + (f32)bx * cell + 2.0f,
                         oy + (f32)(y0 - ctx->hidden) * cell,
                         Max(1.0f, cell - 4.0f),
                         (f32)(y1 - y0) * cell, tc);
            }
        }
    }

    /* Locked board cells */
    f32 clear_frac = (st->clear_timer > 0.0f && st->cfg_clear_flash_dur > 0.0f)
                     ? Clamp(0.0f, st->clear_timer / st->cfg_clear_flash_dur, 1.0f) : 0.0f;
    for (i32 y = ctx->hidden; y < ctx->bh; ++y) {
        f32 cy = oy + (f32)(y - ctx->hidden) * cell;
        if (st->clear_timer > 0.0f && (st->clear_row_mask & (1u << y))) {
            f32 shrink = (1.0f - clear_frac) * (cell * 0.42f);
            DrawColor flash = oklab_lerp((DrawColor){132, 224, 255, 255},
                                         (DrawColor){250, 252, 255, 255}, clear_frac);
            app_rect(app, ox + 1.0f, cy + shrink, gw - 2.0f, Max(2.0f, cell - shrink * 2.0f), flash);
            continue;
        }
        for (i32 x = 0; x < ctx->bw; ++x) {
            i32 val = CELL(st, y * ctx->bw + x);
            if (val <= 0) continue;
            f32 boost = 0.0f;
            if (st->lock_flash_timer > 0.0f &&
                piece_cell(st->lock_flash_type, st->lock_flash_rot, x - st->lock_flash_x, y - st->lock_flash_y)) {
                boost = 0.22f * Clamp(0.0f, st->lock_flash_timer / 0.14f, 1.0f);
            }
            DrawColor col = piece_color(val - 1);
            if (st->game_over) col = oklab_adjust(col, -0.16f, 0.25f);
            draw_mino(app, ox + (f32)x * cell, cy, cell, col, boost);
        }
    }

    /* Ghost + active falling piece */
    if (!st->game_over && st->clear_timer <= 0.0f) {
        DrawColor cur_col = piece_color(st->cur_type);
        if (!st->hide_ghost && ctx->ghost_y > st->cur_y) {
            for (i32 ry = 0; ry < 4; ++ry) {
                for (i32 rx = 0; rx < 4; ++rx) {
                    if (!piece_cell(st->cur_type, st->cur_rot, rx, ry)) continue;
                    i32 bx = st->cur_x + rx;
                    i32 by = ctx->ghost_y + ry;
                    if (by < ctx->hidden || by >= ctx->bh || bx < 0 || bx >= ctx->bw) continue;
                    draw_ghost_mino(app, ox + (f32)bx * cell, oy + (f32)(by - ctx->hidden) * cell, cell, cur_col);
                }
            }
        }
        f32 lock_frac = (st->is_grounded && st->cfg_lock_delay > 0.0f)
                        ? Clamp(0.0f, st->lock_timer / st->cfg_lock_delay, 1.0f) : 0.0f;
        f32 lock_boost = st->is_grounded ? (-0.08f * lock_frac) : 0.0f;
        for (i32 ry = 0; ry < 4; ++ry) {
            for (i32 rx = 0; rx < 4; ++rx) {
                if (!piece_cell(st->cur_type, st->cur_rot, rx, ry)) continue;
                i32 bx = st->cur_x + rx;
                i32 by = st->cur_y + ry;
                if (by < ctx->hidden || by >= ctx->bh || bx < 0 || bx >= ctx->bw) continue;
                draw_mino(app, ox + (f32)bx * cell, oy + (f32)(by - ctx->hidden) * cell, cell, cur_col, lock_boost);
            }
        }
        if (st->is_grounded && lock_frac > 0.01f) {
            app_rect(app, ox, oy + gh - 3.0f, gw * (1.0f - lock_frac), 3.0f,
                     oklab_adjust(cur_col, +0.12f, 1.0f));
        }
    }

    /* Floating in-board clear banner (never shifts layout!) */
    if (st->banner_timer > 0.0f && !st->game_over && !st->paused) {
        const char *BANNERS[7] = { "", "SINGLE", "DOUBLE", "TRIPLE", "TETRIS!", "B2B TETRIS!", "T-SPIN!" };
        const char *btxt = BANNERS[Clamp(0, st->banner_kind, 6)];
        if (btxt[0]) {
            char msg[64];
            if (st->banner_combo > 0) cstr_fmt(msg, sizeof msg, "%s  \xc2\xb7  COMBO x%d", btxt, st->banner_combo + 1);
            else cstr_fmt(msg, sizeof msg, "%s", btxt);
            f32 alpha = Clamp(0.0f, st->banner_timer / 0.45f, 1.0f);
            f32 tw = ui_measure_text(app, FONT_BOLD, msg, -1);
            f32 pw = tw + 20.0f;
            f32 ph = 28.0f;
            f32 px = ox + (gw - pw) * 0.5f;
            f32 py = oy + gh * 0.22f - (1.0f - alpha) * 10.0f;
            DrawColor pill = (DrawColor){20, 26, 38, (u8)(224.0f * alpha)};
            DrawColor bdr  = (st->banner_kind >= 4) ? (DrawColor){246, 206, 108, (u8)(230.0f * alpha)}
                                                    : (DrawColor){122, 192, 248, (u8)(210.0f * alpha)};
            DrawColor fg   = (DrawColor){246, 250, 255, (u8)(255.0f * alpha)};
            app_rect(app, px, py, pw, ph, pill);
            app_rect(app, px, py, pw, 1.0f, bdr);
            app_rect(app, px, py + ph - 1.0f, pw, 1.0f, bdr);
            app_rect(app, px, py, 1.0f, ph, bdr);
            app_rect(app, px + pw - 1.0f, py, 1.0f, ph, bdr);
            DrawRect clip = draw_rect((i32)px, (i32)py, (i32)pw, (i32)ph);
            app_text(app, px + 10.0f, py + 6.0f, clip, fg, UI_BOLD, "%s", msg);
        }
    }

    /* Paused or Game Over dimmed playfield overlay */
    if (st->paused || st->game_over) {
        app_rect(app, ox, oy, gw, gh, (DrawColor){10, 12, 18, 186});
        const char *heading = st->game_over ? "GAME OVER" : "PAUSED";
        const char *sub     = st->game_over ? "Press Enter or Space for New Game" : "Press P or Esc to Resume";
        f32 hw = ui_measure_text(app, FONT_BOLD, heading, -1);
        f32 sw = ui_measure_text(app, FONT_REGULAR, sub, -1);
        f32 mid_y = oy + gh * 0.44f;
        DrawRect clip = draw_rect((i32)ox + 4, (i32)oy + 4, Max(1, (i32)gw - 8), Max(1, (i32)gh - 8));
        app_text(app, ox + (gw - hw) * 0.5f, mid_y, clip,
                 st->game_over ? (DrawColor){248, 138, 144, 255} : th->text, UI_BOLD, "%s", heading);
        if (st->game_over) {
            char sc[64];
            cstr_fmt(sc, sizeof sc, "Score %d  \xc2\xb7  Best %d", st->score, st->high_score);
            f32 scw = ui_measure_text(app, FONT_REGULAR, sc, -1);
            app_text(app, ox + (gw - scw) * 0.5f, mid_y + 24.0f, clip, th->text_muted, 0, "%s", sc);
        }
        app_text(app, ox + (gw - sw) * 0.5f, mid_y + (st->game_over ? 48.0f : 26.0f), clip, th->text_dim, 0, "%s", sub);
    }
}

typedef struct {
    i32 hold_type;
    i32 hold_used;
} TetrisHoldDrawCtx;

internal void tetris_hold_draw(App *app, DrawRect b, void *data) {
    const TetrisHoldDrawCtx *ctx = (const TetrisHoldDrawCtx *)data;
    const UITheme *th = ui_theme();
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, (f32)b.h, (DrawColor){16, 19, 26, 255});
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, 1.0f, th->border);
    app_rect(app, (f32)b.x, (f32)(b.y + b.h - 1), (f32)b.w, 1.0f, th->border);
    app_rect(app, (f32)b.x, (f32)b.y, 1.0f, (f32)b.h, th->border);
    app_rect(app, (f32)(b.x + b.w - 1), (f32)b.y, 1.0f, (f32)b.h, th->border);
    if (!ctx || ctx->hold_type < 0) {
        const char *empty = "Empty";
        f32 ew = ui_measure_text(app, FONT_REGULAR, empty, -1);
        app_text(app, (f32)b.x + ((f32)b.w - ew) * 0.5f, (f32)b.y + (f32)b.h * 0.5f - 7.0f,
                 b, th->text_dim, 0, "%s", empty);
        return;
    }
    f32 cell = Clamp(10.0f, Min((f32)(b.w - 20) / 4.2f, (f32)(b.h - 16) / 2.6f), 22.0f);
    draw_mini_piece(app, ctx->hold_type, (f32)b.x + (f32)b.w * 0.5f, (f32)b.y + (f32)b.h * 0.5f,
                    cell, ctx->hold_used != 0);
}

typedef struct {
    i32 count;
    i32 pieces[8];
} TetrisNextDrawCtx;

internal void tetris_next_draw(App *app, DrawRect b, void *data) {
    const TetrisNextDrawCtx *ctx = (const TetrisNextDrawCtx *)data;
    const UITheme *th = ui_theme();
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, (f32)b.h, (DrawColor){16, 19, 26, 255});
    app_rect(app, (f32)b.x, (f32)b.y, (f32)b.w, 1.0f, th->border);
    app_rect(app, (f32)b.x, (f32)(b.y + b.h - 1), (f32)b.w, 1.0f, th->border);
    app_rect(app, (f32)b.x, (f32)b.y, 1.0f, (f32)b.h, th->border);
    app_rect(app, (f32)(b.x + b.w - 1), (f32)b.y, 1.0f, (f32)b.h, th->border);
    if (!ctx || ctx->count <= 0) return;

    f32 slot_h = (f32)(b.h - 12) / (f32)ctx->count;
    f32 cell = Clamp(9.0f, Min((f32)(b.w - 20) / 4.4f, (slot_h - 10.0f) / 2.4f), 20.0f);
    for (i32 i = 0; i < ctx->count; ++i) {
        f32 cy = (f32)b.y + 6.0f + ((f32)i + 0.5f) * slot_h;
        if (i > 0) {
            app_rect(app, (f32)(b.x + 10), (f32)b.y + 6.0f + (f32)i * slot_h,
                     (f32)Max(1, b.w - 20), 1.0f, (DrawColor){28, 34, 44, 255});
        }
        draw_mini_piece(app, ctx->pieces[i], (f32)b.x + (f32)b.w * 0.5f, cy,
                        i == 0 ? cell : cell * 0.88f, 0);
    }
}

internal void tetris_stat_row(App *app, const char *key_base, const char *label, const char *value) {
    const UITheme *th = ui_theme();
    char rk[32], lk[32], vk[32];
    cstr_fmt(rk, sizeof rk, "sr_%s", key_base);
    cstr_fmt(lk, sizeof lk, "sl_%s", key_base);
    cstr_fmt(vk, sizeof vk, "sv_%s", key_base);
    UIWidget *row = ui_row(app, rk);
    row->width = ui_fill();
    row->height = ui_px(22.0f);
    row->gap = 6;
    ui_begin(app, row);
    UIWidget *l = ui_label(app, lk, "%s", label);
    l->width = ui_fill();
    l->height = ui_px(22.0f);
    l->color = th->text_muted;
    UIWidget *v = ui_label(app, vk, "%s", value);
    v->width = ui_text_size();
    v->height = ui_px(22.0f);
    v->flags |= UI_MONO | UI_BOLD;
    v->color = th->text;
    ui_end(app);
}

void draw(App *app, AppState *st) {
    FrameInput *in = &app->input;
    const UITheme *th = ui_theme();
    f32 font_px = st->font_px > 0.0f ? st->font_px : 15.0f;
    if (in->font_inc) font_px = Clamp(12.0f, font_px + 2.0f, 22.0f);
    if (in->font_dec) font_px = Clamp(12.0f, font_px - 2.0f, 22.0f);
    if (in->font_reset) font_px = 15.0f;
    if (font_px != st->font_px) {
        undo_push(app, &st->font_px, sizeof(st->font_px));
        st->font_px = font_px;
    }
    app->text.size = Clamp(12.0f, st->font_px, 22.0f);

    i32 target_w = Clamp(4, st->cfg_board_w, 20);
    i32 target_h = Clamp(6, st->cfg_board_h, 32);
    i32 target_hidden = Clamp(0, st->cfg_board_hidden, target_h - 4);
    if (st->applied_board_w > 0 && st->applied_board_h > 0) {
        st->cfg_board_w = st->applied_board_w;
        st->cfg_board_h = st->applied_board_h;
        st->cfg_board_hidden = st->applied_board_hidden;
        board_apply_resize(app, st, target_w, target_h, target_hidden);
    }
    board_cfg_defaults(app, st);
    st->applied_board_w = st->cfg_board_w;
    st->applied_board_h = st->cfg_board_h;
    st->applied_board_hidden = st->cfg_board_hidden;
    update_game(app, st, in);

    UIWidget *root = ui_column(app, "tetris");
    root->width = ui_fill();
    root->height = ui_fill();
    root->padding = 14.0f;
    root->gap = 10.0f;
    root->flags |= UI_DRAW_BACKGROUND;
    root->background = th->sunken_bg;
    ui_begin(app, root);

    /* Compact header bar */
    UIWidget *hdr = ui_row(app, "hdr");
    hdr->width = ui_fill();
    hdr->height = ui_px(28.0f);
    hdr->gap = 10.0f;
    ui_begin(app, hdr);
    UIWidget *title = ui_label(app, "title", "TETRIS");
    title->width = ui_text_size();
    title->height = ui_px(28.0f);
    title->flags |= UI_BOLD;
    title->color = th->text;
    UIWidget *state_lbl = ui_label(app, "status", "%s",
                                   st->game_over ? "GAME OVER"
                                   : st->paused ? "PAUSED"
                                   : st->b2b_tetris ? "B2B ACTIVE" : "");
    state_lbl->width = ui_fill();
    state_lbl->height = ui_px(28.0f);
    state_lbl->color = st->game_over ? (DrawColor){248, 138, 144, 255}
                     : st->b2b_tetris ? (DrawColor){246, 206, 108, 255} : th->text_muted;

    UIWidget *pause_btn = ui_button(app, "pause", "%s", st->paused ? "Resume" : "Pause");
    ui_apply_role(pause_btn, UI_ROLE_SECONDARY);
    pause_btn->width = ui_px(76.0f);
    pause_btn->height = ui_px(26.0f);
    if (ui_clicked(app, pause_btn) && !st->game_over) st->paused = !st->paused;

    UIWidget *new_btn = ui_button(app, "restart", "New Game");
    ui_apply_role(new_btn, UI_ROLE_SECONDARY);
    new_btn->width = ui_px(92.0f);
    new_btn->height = ui_px(26.0f);
    if (ui_clicked(app, new_btn)) reset_game(app, st);
    ui_end(app);

    /* 3-column arcade workspace: Left (Hold + Stats) | Center (Playfield) | Right (Next + Options) */
    UIWidget *body = ui_row(app, "body");
    body->width = ui_fill();
    body->height = ui_fill();
    body->gap = 14.0f;
    ui_begin(app, body);

    i32 rail_w = in->screen_w >= 860 ? 196 : 164;

    /* Left rail: HOLD preview + stats */
    UIWidget *left = ui_column(app, "left_rail");
    left->width = ui_px((f32)rail_w);
    left->height = ui_fill();
    left->padding = 10.0f;
    left->gap = 8.0f;
    left->flags |= UI_DRAW_BACKGROUND;
    left->background = th->panel_bg;
    left->border = th->seam;
    left->radius = 4.0f;
    ui_begin(app, left);

    UIWidget *hlbl = ui_label(app, "hold_lbl", "HOLD");
    hlbl->width = ui_fill();
    hlbl->height = ui_px(18.0f);
    hlbl->flags |= UI_BOLD;
    hlbl->color = th->text_muted;

    TetrisHoldDrawCtx hold_ctx = { .hold_type = st->hold_type, .hold_used = st->hold_used };
    UIWidget *hold_box = ui_column(app, "hold_box");
    hold_box->width = ui_fill();
    hold_box->height = ui_px(82.0f);
    ui_custom_draw(app, hold_box, tetris_hold_draw, &hold_ctx, sizeof hold_ctx);

    char num[32];
    cstr_fmt(num, sizeof num, "%d", st->score);
    tetris_stat_row(app, "score", "Score", num);
    cstr_fmt(num, sizeof num, "%d", st->high_score);
    tetris_stat_row(app, "best", "Best", num);
    cstr_fmt(num, sizeof num, "%d", st->level);
    tetris_stat_row(app, "level", "Level", num);
    cstr_fmt(num, sizeof num, "%d", st->lines);
    tetris_stat_row(app, "lines", "Lines", num);
    if (st->combo > 0) {
        cstr_fmt(num, sizeof num, "x%d", st->combo + 1);
        tetris_stat_row(app, "combo", "Combo", num);
    }
    f32 pps = st->elapsed_sec > 0.5f ? ((f32)st->pieces_placed / st->elapsed_sec) : 0.0f;
    cstr_fmt(num, sizeof num, "%.2f", (f64)pps);
    tetris_stat_row(app, "pps", "Pieces/s", num);

    UIWidget *plbl = ui_label(app, "prog_lbl", "Next level (%d/10)", st->lines % 10);
    plbl->width = ui_fill();
    plbl->height = ui_px(18.0f);
    plbl->color = th->text_dim;
    UIWidget *prog = ui_progress(app, "progress", (f32)(st->lines % 10) / 10.0f);
    prog->width = ui_fill();
    prog->height = ui_px(12.0f);
    ui_end(app);

    /* Center playfield canvas */
    TetrisBoardDrawCtx bctx = {
        .st = st,
        .bw = board_w(app, st),
        .bh = board_h(app, st),
        .hidden = board_hidden(app, st),
        .vis_h = board_vis_h(app, st),
        .ghost_y = compute_ghost_y(app, st),
    };
    UIWidget *board = ui_column(app, "board");
    board->width = ui_fill();
    board->height = ui_fill();
    ui_custom_draw(app, board, tetris_board_draw, &bctx, sizeof bctx);

    /* Right rail: NEXT queue + toggles + controls */
    UIWidget *right = ui_column(app, "right_rail");
    right->width = ui_px((f32)rail_w);
    right->height = ui_fill();
    right->padding = 10.0f;
    right->gap = 8.0f;
    right->flags |= UI_DRAW_BACKGROUND;
    right->background = th->panel_bg;
    right->border = th->seam;
    right->radius = 4.0f;
    ui_begin(app, right);

    UIWidget *nlbl = ui_label(app, "next_lbl", "NEXT");
    nlbl->width = ui_fill();
    nlbl->height = ui_px(18.0f);
    nlbl->flags |= UI_BOLD;
    nlbl->color = th->text_muted;

    TetrisNextDrawCtx nctx;
    MemoryZeroStruct(&nctx);
    nctx.count = Min(next_preview(app, st), Min(st->queue_len, 8));
    for (i32 i = 0; i < nctx.count; ++i) nctx.pieces[i] = Clamp(0, st->queue[i], 6);

    UIWidget *next_box = ui_column(app, "next_box");
    next_box->width = ui_fill();
    next_box->height = ui_px((f32)Clamp(140, nctx.count * 62, 270));
    ui_custom_draw(app, next_box, tetris_next_draw, &nctx, sizeof nctx);

    UIWidget *snd_cb = ui_button(app, "sound_cb", "Sound effects");
    ui_apply_role(snd_cb, UI_ROLE_CHECKBOX);
    snd_cb->width = ui_fill();
    snd_cb->height = ui_px(24.0f);
    if (!st->muted) snd_cb->flags |= UI_CHECKED;
    if (ui_clicked(app, snd_cb)) {
        undo_push(app, &st->muted, sizeof(st->muted));
        st->muted = !st->muted;
        undo_commit(app);
    }

    UIWidget *gh_cb = ui_button(app, "ghost_cb", "Ghost piece");
    ui_apply_role(gh_cb, UI_ROLE_CHECKBOX);
    gh_cb->width = ui_fill();
    gh_cb->height = ui_px(24.0f);
    if (!st->hide_ghost) gh_cb->flags |= UI_CHECKED;
    if (ui_clicked(app, gh_cb)) {
        undo_push(app, &st->hide_ghost, sizeof(st->hide_ghost));
        st->hide_ghost = !st->hide_ghost;
        undo_commit(app);
    }

    const char *KEY_HINTS[7] = {
        "Left/Right  Move",
        "Up / X / Z  Rotate",
        "Q / E       180 flip",
        "Down / S    Soft drop",
        "Space       Hard drop",
        "C / Shift   Hold",
        "P / R / M   Pause/New/Mute",
    };
    for (i32 i = 0; i < 7; ++i) {
        char kk[16];
        cstr_fmt(kk, sizeof kk, "kh_%d", i);
        UIWidget *kl = ui_label(app, kk, "%s", KEY_HINTS[i]);
        kl->width = ui_fill();
        kl->height = ui_px(18.0f);
        kl->flags |= UI_ELLIPSIS;
        kl->color = th->text_dim;
    }

    ui_end(app);
    ui_end(app);
    ui_end(app);
}
