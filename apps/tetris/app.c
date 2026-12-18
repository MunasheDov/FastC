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

    MemoryZeroStruct(st);
    st->high_score = best;
    st->rng_state = seed ^ 0x9E3779B9u;
    st->font_px = fpx;
    st->cfg_board_w = keep_w;
    st->cfg_board_h = keep_h;
    st->cfg_board_hidden = keep_hidden;
    st->cfg_next_preview = keep_preview;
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
    (void)st;
    if (!app->host || !app->host->audio_tone || vol <= 0.0f) return;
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
            if (st->is_grounded && st->lock_resets < st->cfg_max_lock_resets) {
                st->lock_timer = 0.0f;
                st->lock_resets++;
            }
            return 1;
        }
    }
    return 0;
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
        i32 pts = BASE_PTS[Clamp(0, cleared, 4)] * st->level;
        b32 is_tetris = (cleared == 4);
        if (is_tetris && st->b2b_tetris) {
            pts = (pts * 3) / 2;
            st->banner_kind = 5;
        } else {
            st->banner_kind = cleared;
        }
        st->b2b_tetris = is_tetris ? 1 : 0;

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
        st->clear_row_mask = mask;
        st->clear_count = count;
        st->clear_timer = st->cfg_clear_flash_dur;
    } else {
        sfx_lock(app, st);
        st->combo = -1;
        st->hold_used = 0;
        i32 next = bag_pop(app, st);
        spawn_piece(app, st, next);
    }
}

internal void do_hard_drop(App *app, AppState *st) {
    i32 gy = compute_ghost_y(app, st);
    i32 dist = gy - st->cur_y;
    if (dist > 0) {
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

    /* Global hotkeys */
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

internal DrawColor piece_color(i32 type, b32 dim) {
    const DrawColor colors[7] = {
        {46, 213, 232, 255}, {246, 211, 45, 255}, {176, 92, 240, 255},
        {62, 212, 114, 255}, {238, 75, 88, 255}, {66, 128, 245, 255}, {247, 148, 48, 255}
    };
    DrawColor c = colors[Clamp(0, type, 6)];
    if (dim) {
        c.r /= 3;
        c.g /= 3;
        c.b /= 3;
    }
    return c;
}

/* Flat colored cells replace the old canvas bevels and overlay drawing. */
void draw(App *app, AppState *st) {
    FrameInput *in = &app->input;
    f32 font_px = st->font_px;
    if (in->font_inc) font_px = Clamp(12, font_px + 2, 26);
    if (in->font_dec) font_px = Clamp(12, font_px - 2, 26);
    if (in->font_reset) font_px = 16;
    if (font_px != st->font_px) {
        undo_push(app, &st->font_px, sizeof(st->font_px));
        st->font_px = font_px;
    }
    app->text.size = st->font_px;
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
    if (root) {
        root->width = ui_fill();
        root->height = ui_fill();
        root->padding = 10;
        root->gap = 6;
    }
    ui_begin(app, root);
    ui_label(app, "title", "TETRIS  %s", st->game_over ? "GAME OVER" : st->paused ? "PAUSED" : "");
    UIWidget *body = ui_row(app, "body");
    if (body) {
        body->width = ui_fill();
        body->height = ui_fill();
        body->gap = 12;
    }
    ui_begin(app, body);
    UIWidget *board = ui_column(app, "board");
    i32 cell_i = Max(2, Min((in->screen_h - 80) / board_vis_h(app, st), (in->screen_w - 260) / board_w(app, st)));
    f32 cell = (f32)cell_i;
    if (board) {
        board->width = ui_px(cell * (f32)board_w(app, st));
        board->height = ui_px(cell * (f32)board_vis_h(app, st));
        board->gap = 0;
        board->padding = 0;
    }
    ui_begin(app, board);
    i32 ghost = compute_ghost_y(app, st);
    for (i32 y = board_hidden(app, st); y < board_h(app, st); y++) {
        char rk[4] = {'r', (char)('A' + y), 0};
        UIWidget *row = ui_row(app, rk);
        if (row) {
            row->width = ui_fill();
            row->height = ui_px(cell);
            row->gap = 1;
            row->padding = 0;
        }
        ui_begin(app, row);
        for (i32 x = 0; x < board_w(app, st); x++) {
            char ck[4] = {'c', (char)('A' + x), 0};
            i32 value = CELL(st, y * board_w(app, st) + x);
            DrawColor color = value ? piece_color(value - 1, 0) : draw_color(24, 28, 38, 255);
            if (!st->game_over && st->clear_timer <= 0) {
                if (piece_cell(st->cur_type, st->cur_rot, x - st->cur_x, y - ghost)) color = piece_color(st->cur_type, 1);
                if (piece_cell(st->cur_type, st->cur_rot, x - st->cur_x, y - st->cur_y)) color = piece_color(st->cur_type, 0);
            }
            if (st->clear_timer > 0 && (st->clear_row_mask & (1u << y))) color = draw_color(245, 248, 255, 255);
            UIWidget *tile = ui_label(app, ck, "");
            if (tile) {
                tile->width = ui_fill();
                tile->height = ui_px(cell - 1);
                tile->background = color;
                tile->flags |= UI_DRAW_BACKGROUND;
            }
        }
        ui_end(app);
    }
    ui_end(app);
    UIWidget *side = ui_column(app, "sidebar");
    if (side) {
        side->width = ui_fill();
        side->height = ui_fill();
        side->gap = 6;
    }
    ui_begin(app, side);
    const char *pieces[7] = {"I", "O", "T", "S", "Z", "J", "L"};
    ui_label(app, "hold", "Hold: %s%s", st->hold_type < 0 ? "-" : pieces[Clamp(0, st->hold_type, 6)], st->hold_used ? " (used)" : "");
    ui_label(app, "score", "Score %d / Best %d", st->score, st->high_score);
    ui_label(app, "level", "Level %d / Lines %d", st->level, st->lines);
    ui_label(app, "combo", "Combo %d", Max(0, st->combo));
    ui_progress(app, "progress", (st->lines % 10) / 10.0f);
    ui_label(app, "next", "NEXT");
    for (i32 i = 0; i < Min(next_preview(app, st), st->queue_len); i++) {
        char key[3] = {'n', (char)('0'+i), 0};
        ui_label(app, key, "%s", pieces[Clamp(0, st->queue[i], 6)]);
    }
    if (st->banner_timer > 0) {
        const char *banners[6] = {"", "SINGLE", "DOUBLE", "TRIPLE", "TETRIS", "B2B TETRIS"};
        ui_label(app, "banner", "%s x%d", banners[Clamp(0, st->banner_kind, 5)], st->banner_combo + 1);
    }
    if (ui_signal(app, ui_button(app, "pause", "%s", st->paused ? "Resume" : "Pause")).pressed) st->paused = !st->paused;
    if (ui_signal(app, ui_button(app, "restart", "New game")).pressed) reset_game(app, st);
    ui_label(app, "keys1", "Arrows / A,D: move");
    ui_label(app, "keys2", "Up / X / W, Z: rotate");
    ui_label(app, "keys3", "Down / S: soft drop");
    ui_label(app, "keys4", "Space: hard drop");
    ui_label(app, "keys5", "C / Shift: hold");
    ui_label(app, "keys6", "P / Esc: pause; R: new");
    ui_end(app);
    ui_end(app);
    ui_end(app);
}
