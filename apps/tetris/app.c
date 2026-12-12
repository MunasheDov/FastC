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

#include "plugin_api.h"
#include "app_state.h"

/* Array maxima — MUST match app_state.h capacities (board[640], queue[32]).
   Live dimensions are AppState.cfg_board_* (see board_* helpers below). */
global const S32 BOARD_MAX_W      = 20;
global const S32 BOARD_MAX_H      = 32;
global const S32 QUEUE_CAP        = 32;

global const HostAPI *g_host = NULL;
global F32 g_font_px = 16.0f;

/* 7 Tetrominoes: 0=I, 1=O, 2=T, 3=S, 4=Z, 5=J, 6=L
 * Each rotation state is a 16-bit mask over a 4x4 grid:
 * bit (row * 4 + col) from MSB (15 - (r*4 + c)).
 */
global const U16 TETRO_MASKS[7][4] = {
    /* I */ { 0x0F00u, 0x2222u, 0x00F0u, 0x4444u },
    /* O */ { 0x6600u, 0x6600u, 0x6600u, 0x6600u },
    /* T */ { 0x4E00u, 0x4640u, 0x0E40u, 0x4C40u },
    /* S */ { 0x6C00u, 0x4620u, 0x06C0u, 0x8C40u },
    /* Z */ { 0xC600u, 0x2640u, 0x0C60u, 0x4C80u },
    /* J */ { 0x8E00u, 0x6440u, 0x0E20u, 0x44C0u },
    /* L */ { 0x2E00u, 0x4460u, 0x0E80u, 0xC440u }
};

/* SRS wall-kick offsets (dx, dy in screen coords where +y is down):
 * transitions: 0: 0->1, 1: 1->2, 2: 2->3, 3: 3->0 (CW)
 *              4: 1->0, 5: 2->1, 6: 3->2, 7: 0->3 (CCW)
 */
global const S8 KICKS_JLSTZ[8][5][2] = {
    { { 0, 0}, {-1, 0}, {-1,-1}, { 0, 2}, {-1, 2} }, /* 0->1 */
    { { 0, 0}, { 1, 0}, { 1, 1}, { 0,-2}, { 1,-2} }, /* 1->2 */
    { { 0, 0}, { 1, 0}, { 1,-1}, { 0, 2}, { 1, 2} }, /* 2->3 */
    { { 0, 0}, {-1, 0}, {-1, 1}, { 0,-2}, {-1,-2} }, /* 3->0 */
    { { 0, 0}, { 1, 0}, { 1, 1}, { 0,-2}, { 1,-2} }, /* 1->0 */
    { { 0, 0}, {-1, 0}, {-1,-1}, { 0, 2}, {-1, 2} }, /* 2->1 */
    { { 0, 0}, {-1, 0}, {-1, 1}, { 0,-2}, {-1,-2} }, /* 3->2 */
    { { 0, 0}, { 1, 0}, { 1,-1}, { 0, 2}, { 1, 2} }  /* 0->3 */
};

global const S8 KICKS_I[8][5][2] = {
    { { 0, 0}, {-2, 0}, { 1, 0}, {-2, 1}, { 1,-2} }, /* 0->1 */
    { { 0, 0}, {-1, 0}, { 2, 0}, {-1,-2}, { 2, 1} }, /* 1->2 */
    { { 0, 0}, { 2, 0}, {-1, 0}, { 2,-1}, {-1, 2} }, /* 2->3 */
    { { 0, 0}, { 1, 0}, {-2, 0}, { 1, 2}, {-2,-1} }, /* 3->0 */
    { { 0, 0}, { 2, 0}, {-1, 0}, { 2,-1}, {-1, 2} }, /* 1->0 */
    { { 0, 0}, { 1, 0}, {-2, 0}, { 1, 2}, {-2,-1} }, /* 2->1 */
    { { 0, 0}, {-2, 0}, { 1, 0}, {-2, 1}, { 1,-2} }, /* 3->2 */
    { { 0, 0}, {-1, 0}, { 2, 0}, {-1,-2}, { 2, 1} }  /* 0->3 */
};

typedef struct {
    U8 r, g, b;
} RGB;

/* Modern vibrant Tetris guideline palette */
global const RGB PIECE_COLORS[7] = {
    {  46, 213, 232 }, /* 0: I - Cyan   */
    { 246, 211,  45 }, /* 1: O - Yellow */
    { 176,  92, 240 }, /* 2: T - Purple */
    {  62, 212, 114 }, /* 3: S - Green  */
    { 238,  75,  88 }, /* 4: Z - Red    */
    {  66, 128, 245 }, /* 5: J - Blue   */
    { 247, 148,  48 }  /* 6: L - Orange */
};

/* ============================ Text Measurement ============================ */
/* Pass the full font tag through (cast to S32) so SMALL/LARGE/TITLE keep
   their backend scales (0.8x/1.35x/1.75x); collapsing to bold==1 loses them
   and breaks centering/layout for those tags. */
internal int tetris_text_w(mu_Font font, const char *str, int len) {
    if (!g_host || !str) return 0;
    if (len < 0) len = (int)cstring8_length(str);
    return (int)f32_ceil(g_host->measure_text((S32)(usize)font, g_font_px, str, len));
}

internal float tetris_font_scale(mu_Font font) {
    switch ((S32)(usize)font) {
        case 2: return 0.80f; /* FONT_SMALL_TAG */
        case 3: return 1.35f; /* FONT_LARGE_TAG */
        case 4: return 1.75f; /* FONT_TITLE_TAG */
        default: return 1.00f;
    }
}

internal int tetris_text_h(mu_Font font) {
    return (int)f32_ceil(g_font_px * tetris_font_scale(font));
}

/* ============================ RNG & 7-Bag ============================ */
internal U32 xorshift32(U32 *state) {
    U32 x = *state;
    if (x == 0u) x = 0xA341316Cu;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

internal void bag_refill(AppState *st) {
    while (st->queue_len <= 7) {
        S32 bag[7] = { 0, 1, 2, 3, 4, 5, 6 };
        for (S32 i = 6; i > 0; i--) {
            S32 j = (S32)(xorshift32(&st->rng_state) % (U32)(i + 1));
            S32 tmp = bag[i];
            bag[i] = bag[j];
            bag[j] = tmp;
        }
        for (S32 i = 0; i < 7 && st->queue_len < QUEUE_CAP; i++) {
            st->queue[st->queue_len++] = bag[i];
        }
    }
}

internal void spawn_piece(AppState *st, S32 type);
internal void sfx_gameover(AppState *st);

internal S32 bag_pop(AppState *st) {
    if (st->queue_len <= 0) bag_refill(st);
    S32 piece = st->queue[0];
    for (S32 i = 1; i < st->queue_len; i++) {
        st->queue[i - 1] = st->queue[i];
    }
    st->queue_len--;
    bag_refill(st);
    return piece;
}

/* ============================ Live Board Geometry ============================ */
/* Dimensions are AppState fields (cfg_board_*), defaulted in reset_game and
   refilled in app_reloaded when zero (fresh migration). board_apply_resize()
   is the ONLY path that re-lays-out cells; it clamps to capacity, keeps the
   visible stack bottom-anchored, and resets transient piece/clear state. */
internal S32 board_w(const AppState *st) { return Clamp(4, st->cfg_board_w, BOARD_MAX_W); }
internal S32 board_h(const AppState *st) { return Clamp(6, st->cfg_board_h, BOARD_MAX_H); }
internal S32 board_hidden(const AppState *st) {
    S32 h = board_h(st);
    return Clamp(0, st->cfg_board_hidden, h - 4);
}
internal S32 board_vis_h(const AppState *st) { return board_h(st) - board_hidden(st); }
internal S32 next_preview(const AppState *st) { return Clamp(1, st->cfg_next_preview, 8); }

internal void board_cfg_defaults(AppState *st) {
    if (st->cfg_board_w <= 0) st->cfg_board_w = 10;
    if (st->cfg_board_h <= 0) st->cfg_board_h = 22;
    /* Zero-filled migration reads as 0 hidden rows; treat 0 as unset only
       for the untouched default board (explicit 0 after a resize sticks
       because cfg_board_vis_h is then already maintained > 0 alongside). */
    if (st->cfg_board_hidden <= 0 && st->cfg_board_vis_h <= 0) st->cfg_board_hidden = 2;
    else if (st->cfg_board_hidden < 0) st->cfg_board_hidden = 2;
    if (st->cfg_board_vis_h <= 0) st->cfg_board_vis_h = st->cfg_board_h - st->cfg_board_hidden;
    if (st->cfg_next_preview <= 0) st->cfg_next_preview = 4;
    st->cfg_board_w = board_w(st);
    st->cfg_board_h = board_h(st);
    st->cfg_board_hidden = board_hidden(st);
    st->cfg_board_vis_h = board_vis_h(st);
    st->cfg_next_preview = next_preview(st);
}

/* Re-layout board cells for new dims (bottom-anchored copy, clamped).
   Resets live piece/clear/hold-adjacent transient state; score/lines/level
   and the input queue survive. Caller must clamp st->cfg_* first or rely on
   board_cfg_defaults() having run. Returns 1 if geometry changed. */
internal B32 board_apply_resize(AppState *st, S32 new_w, S32 new_h, S32 new_hidden) {
    S32 old_w = board_w(st), old_h = board_h(st), old_hidden = board_hidden(st);
    new_w = Clamp(4, new_w, BOARD_MAX_W);
    new_h = Clamp(6, new_h, BOARD_MAX_H);
    new_hidden = Clamp(0, new_hidden, new_h - 4);
    if (new_w == old_w && new_h == old_h && new_hidden == old_hidden) return 0;

    U8 next[640];
    for (S32 i = 0; i < 640; i++) next[i] = 0;
    S32 copy_w = Min(old_w, new_w);
    S32 copy_h = Min(old_h, new_h);
    for (S32 y = 0; y < copy_h; y++) {
        S32 sy = new_h - 1 - (old_h - 1 - y); /* bottom-anchor both boards */
        if (sy < 0) continue;
        for (S32 x = 0; x < copy_w; x++) {
            next[sy * new_w + x] = st->board[y * old_w + x];
        }
    }
    for (S32 i = 0; i < 640; i++) st->board[i] = next[i];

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
        spawn_piece(st, bag_pop(st));
    }
    return 1;
}

/* ============================ Board & Piece Logic ============================ */
internal B32 piece_cell(S32 type, S32 rot, S32 rx, S32 ry) {
    if (type < 0 || type >= 7 || rx < 0 || rx >= 4 || ry < 0 || ry >= 4) return 0;
    S32 r = rot & 3;
    U16 mask = TETRO_MASKS[type][r];
    S32 bit = 15 - (ry * 4 + rx);
    return ((mask >> bit) & 1u) != 0;
}

internal B32 piece_fits(const AppState *st, S32 type, S32 rot, S32 px, S32 py) {
    for (S32 ry = 0; ry < 4; ry++) {
        for (S32 rx = 0; rx < 4; rx++) {
            if (!piece_cell(type, rot, rx, ry)) continue;
            S32 bx = px + rx;
            S32 by = py + ry;
            if (bx < 0 || bx >= board_w(st) || by >= board_h(st)) return 0;
            if (by >= 0 && st->board[by * board_w(st) + bx] != 0) return 0;
        }
    }
    return 1;
}

internal F32 gravity_interval(S32 level) {
    /* Smooth speed curve from 0.80s at level 1 down to 0.05s at level 15+ */
    global const F32 SPEEDS[15] = {
        0.80f, 0.70f, 0.60f, 0.50f, 0.42f,
        0.35f, 0.28f, 0.22f, 0.17f, 0.13f,
        0.10f, 0.08f, 0.07f, 0.06f, 0.05f
    };
    S32 idx = Clamp(0, level - 1, 14);
    return SPEEDS[idx];
}

internal void spawn_piece(AppState *st, S32 type) {
    st->cur_type = type;
    st->cur_rot = 0;
    /* Center the 4-wide spawn box on the live board width (O is 2-wide at
       cols 1..2 of its box, hence +1). */
    st->cur_x = (board_w(st) - 4) / 2 + ((type == 1) ? 1 : 0);
    st->cur_y = 0;
    st->fall_timer = 0.0f;
    st->lock_timer = 0.0f;
    st->lock_resets = 0;
    st->is_grounded = 0;

    if (!piece_fits(st, st->cur_type, st->cur_rot, st->cur_x, st->cur_y)) {
        st->game_over = 1;
        sfx_gameover(st);
        if (st->score > st->high_score) st->high_score = st->score;
    }
}

internal void reset_game(AppState *st) {
    S32 best = st->high_score;
    U32 seed = st->rng_state ? st->rng_state : 0x5EED1234u;
    F32 fpx = (st->font_px > 0.0f) ? st->font_px : 16.0f;
    /* Preserve live geometry across restarts (board size survives New Game;
       change it explicitly via eval cfg_board_*). */
    S32 keep_w = st->cfg_board_w, keep_h = st->cfg_board_h;
    S32 keep_hidden = st->cfg_board_hidden, keep_preview = st->cfg_next_preview;

    MemoryZeroStruct(st);
    st->high_score = best;
    st->rng_state = seed ^ 0x9E3779B9u;
    st->font_px = fpx;
    st->cfg_board_w = keep_w;
    st->cfg_board_h = keep_h;
    st->cfg_board_hidden = keep_hidden;
    st->cfg_next_preview = keep_preview;
    board_cfg_defaults(st);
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

    bag_refill(st);
    S32 first = bag_pop(st);
    spawn_piece(st, first);
}

/* ---- SFX (audio_tone blips; volumes in AppState, 0 = mute) ---- */
internal void sfx_tone(AppState *st, F32 vol, F32 freq, S32 ms) {
    (void)st;
    if (!g_host || !g_host->audio_tone || vol <= 0.0f) return;
    if (vol > 1.0f) vol = 1.0f;
    g_host->audio_tone(freq, ms, vol);
}
internal void sfx_move(AppState *st) {
    /* Rate-limit lateral ticks to ~every 3 frames (DAS walk). */
    if (st->sfx_frames < 3) return;
    st->sfx_frames = 0;
    sfx_tone(st, st->cfg_vol_move, 220.0f, 30);
}
internal void sfx_rotate(AppState *st) { sfx_tone(st, st->cfg_vol_rotate, 330.0f, 40); }
internal void sfx_hold(AppState *st) { sfx_tone(st, st->cfg_vol_hold, 520.0f, 50); }
internal void sfx_drop(AppState *st) {
    sfx_tone(st, st->cfg_vol_drop, 110.0f, 90);
    sfx_tone(st, st->cfg_vol_drop * 0.6f, 82.0f, 120);
}
internal void sfx_lock(AppState *st) { sfx_tone(st, st->cfg_vol_lock, 180.0f, 45); }
internal void sfx_clear(AppState *st, S32 lines) {
    /* Ascending arpeggio scaled by lines cleared (1..4). */
    static const F32 NOTES[4] = { 523.25f, 659.25f, 783.99f, 1046.5f };
    S32 n = Clamp(0, lines, 4);
    for (S32 i = 0; i < n; i++)
        sfx_tone(st, st->cfg_vol_clear, NOTES[i], 70);
    if (lines >= 4) sfx_tone(st, st->cfg_vol_clear, 1318.5f, 120);
}
internal void sfx_gameover(AppState *st) {
    sfx_tone(st, st->cfg_vol_gameover, 392.0f, 160);
    sfx_tone(st, st->cfg_vol_gameover, 311.0f, 160);
    sfx_tone(st, st->cfg_vol_gameover, 233.0f, 280);
}

internal B32 try_move(AppState *st, S32 dx, S32 dy) {
    if (piece_fits(st, st->cur_type, st->cur_rot, st->cur_x + dx, st->cur_y + dy)) {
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

internal B32 try_rotate(AppState *st, S32 dir) {
    /* dir: +1 CW, -1 CCW */
    if (st->cur_type == 1) return 1; /* O piece does not kick */
    S32 old_rot = st->cur_rot & 3;
    S32 new_rot = (old_rot + (dir > 0 ? 1 : 3)) & 3;
    S32 trans = (dir > 0) ? old_rot : (4 + new_rot);

    for (S32 k = 0; k < 5; k++) {
        S32 kx = (st->cur_type == 0) ? (S32)KICKS_I[trans][k][0] : (S32)KICKS_JLSTZ[trans][k][0];
        S32 ky = (st->cur_type == 0) ? (S32)KICKS_I[trans][k][1] : (S32)KICKS_JLSTZ[trans][k][1];
        if (piece_fits(st, st->cur_type, new_rot, st->cur_x + kx, st->cur_y + ky)) {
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

internal S32 compute_ghost_y(const AppState *st) {
    S32 gy = st->cur_y;
    while (piece_fits(st, st->cur_type, st->cur_rot, st->cur_x, gy + 1)) {
        gy++;
    }
    return gy;
}

internal void commit_line_clear(AppState *st) {
    S32 bw = board_w(st), bh = board_h(st);
    S32 dst_y = bh - 1;
    for (S32 y = bh - 1; y >= 0; y--) {
        if ((st->clear_row_mask & (1u << y)) != 0u) continue;
        if (dst_y != y) {
            for (S32 x = 0; x < bw; x++) {
                st->board[dst_y * bw + x] = st->board[y * bw + x];
            }
        }
        dst_y--;
    }
    while (dst_y >= 0) {
        for (S32 x = 0; x < bw; x++) {
            st->board[dst_y * bw + x] = 0;
        }
        dst_y--;
    }

    S32 cleared = st->clear_count;
    st->clear_row_mask = 0u;
    st->clear_count = 0;
    st->clear_timer = 0.0f;

    if (cleared > 0) {
        sfx_clear(st, cleared);
        global const S32 BASE_PTS[5] = { 0, 100, 300, 500, 800 };
        S32 pts = BASE_PTS[Clamp(0, cleared, 4)] * st->level;
        B32 is_tetris = (cleared == 4);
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
    S32 next = bag_pop(st);
    spawn_piece(st, next);
}

internal void lock_piece(AppState *st) {
    B32 any_visible = 0;
    for (S32 ry = 0; ry < 4; ry++) {
        for (S32 rx = 0; rx < 4; rx++) {
            if (!piece_cell(st->cur_type, st->cur_rot, rx, ry)) continue;
            S32 bx = st->cur_x + rx;
            S32 by = st->cur_y + ry;
            if (bx >= 0 && bx < board_w(st) && by >= 0 && by < board_h(st)) {
                st->board[by * board_w(st) + bx] = (U8)(st->cur_type + 1);
                if (by >= board_hidden(st)) any_visible = 1;
            }
        }
    }
    st->pieces_placed++;

    if (!any_visible) {
        st->game_over = 1;
        sfx_gameover(st);
        if (st->score > st->high_score) st->high_score = st->score;
        return;
    }

    /* Check for full rows */
    U32 mask = 0u;
    S32 count = 0;
    for (S32 y = 0; y < board_h(st); y++) {
        B32 full = 1;
        for (S32 x = 0; x < board_w(st); x++) {
            if (st->board[y * board_w(st) + x] == 0) { full = 0; break; }
        }
        if (full) {
            mask |= (1u << y);
            count++;
        }
    }

    if (count > 0) {
        sfx_lock(st);
        st->clear_row_mask = mask;
        st->clear_count = count;
        st->clear_timer = st->cfg_clear_flash_dur;
    } else {
        sfx_lock(st);
        st->combo = -1;
        st->hold_used = 0;
        S32 next = bag_pop(st);
        spawn_piece(st, next);
    }
}

internal void do_hard_drop(AppState *st) {
    S32 gy = compute_ghost_y(st);
    S32 dist = gy - st->cur_y;
    if (dist > 0) {
        st->cur_y = gy;
        st->score += dist * 2;
        if (st->score > st->high_score) st->high_score = st->score;
    }
    lock_piece(st);
}

internal void do_hold(AppState *st) {
    if (st->hold_used) return;
    st->hold_used = 1;
    if (st->hold_type < 0) {
        st->hold_type = st->cur_type;
        S32 next = bag_pop(st);
        spawn_piece(st, next);
    } else {
        S32 swap = st->hold_type;
        st->hold_type = st->cur_type;
        spawn_piece(st, swap);
    }
}

/* ============================ Drawing Helpers ============================ */
internal U8 clamp_u8(S32 v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (U8)v;
}

internal mu_Color color_rgb(RGB c, U8 alpha) {
    return mu_color((int)c.r, (int)c.g, (int)c.b, (int)alpha);
}

internal mu_Color color_shade(RGB c, S32 delta, U8 alpha) {
    return mu_color((int)clamp_u8((S32)c.r + delta),
                    (int)clamp_u8((S32)c.g + delta),
                    (int)clamp_u8((S32)c.b + delta),
                    (int)alpha);
}

internal void draw_bevel_block(mu_Context *ctx, S32 x, S32 y, S32 sz, RGB col, B32 dimmed) {
    RGB c = col;
    if (dimmed) {
        c.r = (U8)((S32)c.r / 2 + 24);
        c.g = (U8)((S32)c.g / 2 + 24);
        c.b = (U8)((S32)c.b / 2 + 28);
    }
    S32 pad = 0; /* flush cells: bevels meet edge-to-edge, no gaps */
    S32 bx = x + pad;
    S32 by = y + pad;
    S32 bw = sz - pad * 2;
    S32 bh = sz - pad * 2;
    if (bw < 2 || bh < 2) return;

    S32 b = (sz >= 22) ? 3 : 2;
    /* Main body */
    mu_draw_rect(ctx, mu_rect(bx, by, bw, bh), color_rgb(c, 255));
    /* Top & left bright bevel */
    mu_draw_rect(ctx, mu_rect(bx, by, bw, b), color_shade(c, 55, 255));
    mu_draw_rect(ctx, mu_rect(bx, by, b, bh), color_shade(c, 35, 255));
    /* Bottom & right dark bevel */
    mu_draw_rect(ctx, mu_rect(bx, by + bh - b, bw, b), color_shade(c, -65, 255));
    mu_draw_rect(ctx, mu_rect(bx + bw - b, by, b, bh), color_shade(c, -45, 255));
    /* Subtle inner shine */
    if (bw >= 14) {
        mu_draw_rect(ctx, mu_rect(bx + b + 1, by + b + 1, bw - (b + 1) * 2, 2), color_shade(c, 30, 140));
    }
}

internal void draw_ghost_block(mu_Context *ctx, S32 x, S32 y, S32 sz, RGB col) {
    S32 pad = (sz >= 18) ? 2 : 1;
    mu_Rect r = mu_rect(x + pad, y + pad, sz - pad * 2, sz - pad * 2);
    if (r.w < 2 || r.h < 2) return;
    mu_draw_rect(ctx, r, color_rgb(col, 72));
    mu_draw_box(ctx, r, color_rgb(col, 230));
}

internal void draw_mini_piece(mu_Context *ctx, S32 type, mu_Rect box, B32 dimmed) {
    if (type < 0 || type >= 7) return;
    /* Find tight bounding box of piece in rotation 0 */
    S32 min_x = 4, max_x = -1, min_y = 4, max_y = -1;
    for (S32 ry = 0; ry < 4; ry++) {
        for (S32 rx = 0; rx < 4; rx++) {
            if (piece_cell(type, 0, rx, ry)) {
                if (rx < min_x) min_x = rx;
                if (rx > max_x) max_x = rx;
                if (ry < min_y) min_y = ry;
                if (ry > max_y) max_y = ry;
            }
        }
    }
    S32 pw = max_x - min_x + 1;
    S32 ph = max_y - min_y + 1;
    S32 cell = Min((box.w - 12) / Max(pw, 1), (box.h - 8) / Max(ph, 1));
    cell = Clamp(10, cell, 26);
    S32 ox = box.x + (box.w - pw * cell) / 2;
    S32 oy = box.y + (box.h - ph * cell) / 2;

    for (S32 ry = min_y; ry <= max_y; ry++) {
        for (S32 rx = min_x; rx <= max_x; rx++) {
            if (piece_cell(type, 0, rx, ry)) {
                draw_bevel_block(ctx, ox + (rx - min_x) * cell, oy + (ry - min_y) * cell,
                                 cell, PIECE_COLORS[type], dimmed);
            }
        }
    }
}

internal void draw_centered_text(mu_Context *ctx, mu_Font font, const char *str, mu_Rect r, mu_Color col) {
    S32 tw = (S32)tetris_text_w(font, str, -1);
    S32 th = (S32)tetris_text_h(font);
    S32 tx = r.x + (r.w - tw) / 2;
    S32 ty = r.y + (r.h - th) / 2;
    mu_draw_text(ctx, font, str, -1, mu_vec2(tx, ty), col);
}

internal void draw_panel_box(mu_Context *ctx, mu_Rect r, const char *title) {
    mu_draw_rect(ctx, r, mu_color(24, 28, 38, 255));
    mu_draw_box(ctx, r, mu_color(58, 66, 86, 255));
    /* Soft outer shadow lifts panels off the background. */
    mu_draw_rect(ctx, mu_rect(r.x + 3, r.y + r.h, r.w, 3), mu_color(0, 0, 0, 70));
    if (title && title[0]) {
        mu_Rect hdr = mu_rect(r.x + 1, r.y + 1, r.w - 2, 28);
        mu_draw_rect(ctx, hdr, mu_color(33, 39, 54, 255));
        /* Letter-spaced feel via small tag; centered in the header band. */
        draw_centered_text(ctx, FONT_SMALL_TAG, title, hdr, mu_color(175, 190, 220, 255));
        mu_draw_rect(ctx, mu_rect(r.x + 10, hdr.y + hdr.h, r.w - 20, 1),
                     mu_color(48, 57, 78, 255));
    }
}

/* ============================ Simulation Step ============================ */
internal void update_game(AppState *st, const FrameInput *in) {
    st->sfx_frames++;
    F32 dt = in->dt;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.05f) dt = 0.05f;

    if (st->banner_timer > 0.0f) {
        st->banner_timer -= dt;
        if (st->banner_timer < 0.0f) st->banner_timer = 0.0f;
    }

    /* Global hotkeys */
    if (key_went_down(in, 'r')) {
        reset_game(st);
        return;
    }
    if (st->game_over) {
        if (key_went_down(in, KEY_ENTER) || key_went_down(in, KEY_SPACE)) {
            reset_game(st);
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
            commit_line_clear(st);
        }
        return;
    }

    /* Hold piece */
    if (key_went_down(in, 'c') || key_went_down(in, KEY_SHIFT)) {
        do_hold(st);
        sfx_hold(st);
    }

    /* Rotation */
    if (key_went_down(in, KEY_UP) || key_went_down(in, 'x') || key_went_down(in, 'w')) {
        if (try_rotate(st, 1)) sfx_rotate(st);
    }
    if (key_went_down(in, 'z')) {
        if (try_rotate(st, -1)) sfx_rotate(st);
    }

    /* Hard drop */
    if (key_went_down(in, KEY_SPACE)) {
        do_hard_drop(st);
        sfx_drop(st);
        return;
    }

    /* Horizontal movement + DAS/ARR */
    B32 press_left  = key_went_down(in, KEY_LEFT)  || key_went_down(in, 'a');
    B32 press_right = key_went_down(in, KEY_RIGHT) || key_went_down(in, 'd');
    B32 down_left   = key_is_held(in, KEY_LEFT)     || key_is_held(in, 'a');
    B32 down_right  = key_is_held(in, KEY_RIGHT)    || key_is_held(in, 'd');

    if (press_left) {
        if (try_move(st, -1, 0)) sfx_move(st);
        st->das_dir = -1;
        st->das_timer = 0.0f;
        st->arr_timer = 0.0f;
    } else if (press_right) {
        if (try_move(st, 1, 0)) sfx_move(st);
        st->das_dir = 1;
        st->das_timer = 0.0f;
        st->arr_timer = 0.0f;
    } else if (st->das_dir == -1 && down_left) {
        st->das_timer += dt;
        if (st->das_timer >= st->cfg_das_delay) {
            st->arr_timer += dt;
            while (st->arr_timer >= st->cfg_arr_rate) {
                st->arr_timer -= st->cfg_arr_rate;
                if (!try_move(st, -1, 0)) break;
                sfx_move(st);
            }
        }
    } else if (st->das_dir == 1 && down_right) {
        st->das_timer += dt;
        if (st->das_timer >= st->cfg_das_delay) {
            st->arr_timer += dt;
            while (st->arr_timer >= st->cfg_arr_rate) {
                st->arr_timer -= st->cfg_arr_rate;
                if (!try_move(st, 1, 0)) break;
                sfx_move(st);
            }
        }
    } else {
        st->das_dir = 0;
        st->das_timer = 0.0f;
        st->arr_timer = 0.0f;
    }

    /* Soft drop */
    B32 press_down = key_went_down(in, KEY_DOWN) || key_went_down(in, 's');
    B32 hold_down  = key_is_held(in, KEY_DOWN)    || key_is_held(in, 's');
    if (press_down) {
        if (try_move(st, 0, 1)) {
            st->score += 1;
            if (st->score > st->high_score) st->high_score = st->score;
            st->fall_timer = 0.0f;
        }
        st->soft_timer = 0.0f;
    } else if (hold_down) {
        st->soft_timer += dt;
        while (st->soft_timer >= st->cfg_soft_drop_rate) {
            st->soft_timer -= st->cfg_soft_drop_rate;
            if (try_move(st, 0, 1)) {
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
    B32 can_fall = piece_fits(st, st->cur_type, st->cur_rot, st->cur_x, st->cur_y + 1);
    if (can_fall) {
        st->is_grounded = 0;
        st->lock_timer = 0.0f;
        st->fall_timer += dt;
        F32 interval = gravity_interval(st->level);
        while (st->fall_timer >= interval) {
            st->fall_timer -= interval;
            if (!try_move(st, 0, 1)) {
                st->is_grounded = 1;
                break;
            }
        }
    } else {
        st->is_grounded = 1;
        st->lock_timer += dt;
        if (st->lock_timer >= st->cfg_lock_delay) {
            lock_piece(st);
        }
    }
}

/* ============================ Plugin Entry Points ============================ */
U32 app_api_version(void) { return PLATFORM_PLUGIN_API_VERSION; }
U64 app_state_size(void)  { return (U64)sizeof(AppState); }

void app_init(void *raw, mu_Context *ctx, const HostAPI *host) {
    AppState *st = (AppState *)raw;
    g_host = host;
    MemoryZeroStruct(st);
    st->rng_state = 0x12345678u;
    st->font_px = 16.0f;
    reset_game(st);

    mu_init(ctx);
    ctx->text_width = tetris_text_w;
    ctx->text_height = tetris_text_h;
}

void app_reloaded(void *raw, mu_Context *ctx, const HostAPI *host) {
    AppState *st = (AppState *)raw;
    g_host = host;
    mu_init(ctx);
    ctx->text_width = tetris_text_w;
    ctx->text_height = tetris_text_h;
    if (st->font_px <= 0.0f) st->font_px = 16.0f;
    /* Appended cfg_* fields zero-fill on first migration; refill defaults
       only when unset (never clobber live-tweaked values). */
    if (st->cfg_das_delay <= 0.0f)        st->cfg_das_delay = 0.150f;
    if (st->cfg_arr_rate <= 0.0f)         st->cfg_arr_rate = 0.040f;
    if (st->cfg_soft_drop_rate <= 0.0f)   st->cfg_soft_drop_rate = 0.040f;
    if (st->cfg_lock_delay <= 0.0f)       st->cfg_lock_delay = 0.500f;
    if (st->cfg_max_lock_resets <= 0)     st->cfg_max_lock_resets = 15;
    if (st->cfg_clear_flash_dur <= 0.0f)  st->cfg_clear_flash_dur = 0.180f;
    /* SFX volumes: zero-fill on first migration after append. NOTE: an
       explicit 0 (muted) is indistinguishable from unset here — muting a
       channel therefore takes effect only until the next reload. */
    if (st->cfg_vol_move <= 0.0f)     st->cfg_vol_move = 0.15f;
    if (st->cfg_vol_rotate <= 0.0f)   st->cfg_vol_rotate = 0.20f;
    if (st->cfg_vol_drop <= 0.0f)     st->cfg_vol_drop = 0.35f;
    if (st->cfg_vol_lock <= 0.0f)     st->cfg_vol_lock = 0.25f;
    if (st->cfg_vol_clear <= 0.0f)    st->cfg_vol_clear = 0.40f;
    if (st->cfg_vol_gameover <= 0.0f) st->cfg_vol_gameover = 0.40f;
    if (st->cfg_vol_hold <= 0.0f)     st->cfg_vol_hold = 0.20f;
    /* First migration after adding cfg_board_*: zero-filled dims get
       defaults and the (previously 10x22-laid-out, now 640-capacity) board
       is re-laid out once. Idempotent afterwards. */
    board_cfg_defaults(st);
    if (!st->initialized || st->level <= 0) {
        reset_game(st);
    }
}

FrameOutput app_step(void *raw, Arena *arena, mu_Context *ctx, FrameInput in, InputPrev prev) {
    (void)prev;
    AppState *st = (AppState *)raw;
    FrameOutput out;
    MemoryZeroStruct(&out);
    arena_clear(arena);

    if (in.font_inc)   st->font_px = Clamp(12.0f, st->font_px + 2.0f, 26.0f);
    if (in.font_dec)   st->font_px = Clamp(12.0f, st->font_px - 2.0f, 26.0f);
    if (in.font_reset) st->font_px = 16.0f;

    /* Live board resize: if cfg_board_* were changed (eval), re-layout now
       on the step thread (single-writer, -b safe). Clamp first so garbage
       values can never index outside capacity. */
    {
        S32 tw = Clamp(4, st->cfg_board_w, BOARD_MAX_W);
        S32 th = Clamp(6, st->cfg_board_h, BOARD_MAX_H);
        S32 thid = Clamp(0, st->cfg_board_hidden, th - 4);
        st->cfg_board_w = tw;
        st->cfg_board_h = th;
        st->cfg_board_hidden = thid;
        st->cfg_board_vis_h = th - thid;
        st->cfg_next_preview = Clamp(1, st->cfg_next_preview, 8);
        (void)board_apply_resize(st, tw, th, thid); /* no-op when unchanged */
    }

    update_game(st, &in);

    /* Always draw at 60fps so gravity, timers, and flash animations stay smooth */
    out.did_draw = 1;
    g_font_px = st->font_px > 0.0f ? st->font_px : 16.0f;
    ctx->style->size.y = (int)g_font_px + 8;

    /* Apply clean dark palette to microui buttons */
    ctx->style->colors[MU_COLOR_WINDOWBG]    = mu_color(15, 18, 25, 255);
    ctx->style->colors[MU_COLOR_BUTTON]      = mu_color(44, 52, 72, 255);
    ctx->style->colors[MU_COLOR_BUTTONHOVER] = mu_color(60, 72, 100, 255);
    ctx->style->colors[MU_COLOR_BUTTONFOCUS] = mu_color(76, 94, 130, 255);
    ctx->style->colors[MU_COLOR_BORDER]      = mu_color(68, 78, 102, 255);
    ctx->style->colors[MU_COLOR_TEXT]        = mu_color(230, 236, 248, 255);

    mu_begin(ctx);
    int opt = MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOCLOSE | MU_OPT_NOSCROLL | MU_OPT_NOFRAME;
    if (mu_begin_window_ex(ctx, "TetrisRoot", mu_rect(0, 0, in.screen_w, in.screen_h), opt)) {
        mu_get_current_container(ctx)->rect = mu_rect(0, 0, in.screen_w, in.screen_h);

        /* Background */
        mu_draw_rect(ctx, mu_rect(0, 0, in.screen_w, in.screen_h), mu_color(15, 18, 25, 255));

        /* Compute responsive board cell size. Fit BOTH axes so the full
           three-column playfield (side panels included) stays on screen on
           narrow windows instead of clipping the sidebars. */
        S32 top_margin = 64;
        S32 bot_margin = 20;
        S32 avail_h = in.screen_h - top_margin - bot_margin;
        S32 gap = 22;
        /* Side width from cell below; first bound cell by height, then by
           the width left for board + 2*gap + 2*side(=6*cell clamped). */
        S32 bw = board_w(st), bh = board_h(st), bhidden = board_hidden(st), bvis = board_vis_h(st);
        S32 cell = avail_h / Max(bvis, 1);
        cell = Clamp(14, cell, 36);
        S32 side_w0 = Clamp(170, cell * 6, 220);
        S32 width_budget = in.screen_w - 24 - 2 * gap - 2 * side_w0;
        if (width_budget < cell * bw) {
            cell = Max(12, width_budget / Max(bw, 1));
            side_w0 = Clamp(140, cell * 6, 220);
        }
        S32 board_px_w = cell * bw;
        S32 board_px_h = cell * bvis;
        S32 side_w = side_w0;
        S32 total_w = side_w + gap + board_px_w + gap + side_w;

        S32 start_x = (in.screen_w - total_w) / 2;
        if (start_x < 12) start_x = 12;
        S32 board_x = start_x + side_w + gap;
        S32 board_y = top_margin + (avail_h - board_px_h) / 2;
        if (board_y < top_margin) board_y = top_margin;

        /* Top Title Header: title-scale type, centered over the playfield.
           Also surfaces the window title host-side (out.window_title). */
        out.window_title = "FastC Tetris";
        mu_Rect title_r = mu_rect(board_x, 8, board_px_w, 44);
        draw_centered_text(ctx, FONT_TITLE_TAG, "TETRIS", title_r, mu_color(235, 242, 255, 255));

        /* ==================== LEFT SIDEBAR: HOLD + STATS + CONTROLS ====================
           Carved top-to-bottom with rect_cut (see microui.h). */
        S32 left_x = start_x;
        mu_Rect side = mu_rect(left_x, board_y, side_w, board_px_h);
        mu_Rect hold_r = mu_rect_cut_top_gap(&side, 114, 16);
        draw_panel_box(ctx, hold_r, "HOLD");
        if (st->hold_type >= 0) {
            mu_Rect inner = mu_rect_inset(mu_rect_cut_top(&hold_r, 30), 0);
            inner = mu_rect_cut_top(&hold_r, hold_r.h - 4);
            inner.x += 4; inner.w -= 8;
            draw_mini_piece(ctx, st->hold_type, inner, st->hold_used);
        } else {
            mu_Rect inner = mu_rect(hold_r.x, hold_r.y + 30, hold_r.w, hold_r.h - 34);
            draw_centered_text(ctx, NULL, "C / Shift", inner, mu_color(95, 106, 130, 255));
        }

        /* Stats panel (height hugs its rows + level progress) */
        mu_Rect stats_r = mu_rect_cut_top_gap(&side, 242, 16);
        draw_panel_box(ctx, stats_r, "STATS");
        {
            mu_Rect body = stats_r;
            mu_rect_cut_top(&body, 42); /* header */
            global const char *LABELS[5] = { "SCORE", "BEST", "LEVEL", "LINES", "COMBO" };
            S32 vals[5];
            vals[0] = st->score;
            vals[1] = st->high_score;
            vals[2] = st->level;
            vals[3] = st->lines;
            vals[4] = (st->combo > 0) ? st->combo : 0;

            for (S32 i = 0; i < 5; i++) {
                mu_Rect row = mu_rect_cut_top(&body, 35);
                mu_draw_text(ctx, NULL, LABELS[i], -1,
                             mu_vec2(row.x + 14, row.y + 4),
                             mu_color(130, 144, 175, 255));
                StrBuf sb = sb_from_arena(arena, 32);
                sb_s64(&sb, vals[i]);
                const char *vstr = sb_cstr_out(&sb);
                S32 vw = (S32)tetris_text_w(FONT_BOLD_TAG, vstr, -1);
                mu_Color vcol = (i == 0) ? mu_color(246, 211, 45, 255) : mu_color(235, 242, 255, 255);
                mu_draw_text(ctx, FONT_BOLD_TAG, vstr, -1,
                             mu_vec2(row.x + row.w - 14 - vw, row.y + 4), vcol);
                /* Thin separator under each stat row except the last. */
                if (i < 4) {
                    mu_draw_rect(ctx, mu_rect(row.x + 12, row.y + 31, row.w - 24, 1),
                                 mu_color(36, 42, 58, 255));
                }
            }
            /* Level progress: lines into next level (10 per level). */
            {
                F32 frac = (F32)(st->lines % 10) / 10.0f;
                mu_Rect track = mu_rect_cut_top(&body, 16);
                track = mu_rect_inset(track, 0);
                track.x += 14; track.w -= 28;
                mu_draw_rect(ctx, track, mu_color(28, 33, 46, 255));
                mu_draw_rect(ctx, mu_rect(track.x, track.y, (S32)(track.w * frac), track.h),
                             mu_color(70, 60, 140, 255));
                mu_draw_box(ctx, track, mu_color(58, 66, 86, 255));
            }
        }

        /* Controls panel: carved from sidebar remainder, hug-height. */
        S32 ctrl_h = 34 + 7 * 25 + 10;
        if (ctrl_h >= 120) {
            mu_Rect ctrl_r = mu_rect_cut_top(&side, ctrl_h);
            draw_panel_box(ctx, ctrl_r, "CONTROLS");
            global const char *KEYS[7] = {
                "Left / Right", "Up / X / W", "Z", "Down / S", "Space", "C / Shift", "P / R"
            };
            global const char *ACTS[7] = {
                "Move", "Rotate CW", "Rotate CCW", "Soft Drop", "Hard Drop", "Hold", "Pause / New"
            };
            S32 hy = ctrl_r.y + 38;
            S32 step_y = 25;
            for (S32 i = 0; i < 7; i++) {
                mu_draw_text(ctx, FONT_BOLD_TAG, KEYS[i], -1,
                             mu_vec2(ctrl_r.x + 12, hy + i * step_y),
                             mu_color(195, 208, 232, 255));
                S32 aw = (S32)tetris_text_w(NULL, ACTS[i], -1);
                mu_draw_text(ctx, NULL, ACTS[i], -1,
                             mu_vec2(ctrl_r.x + ctrl_r.w - 12 - aw, hy + i * step_y),
                             mu_color(130, 144, 175, 255));
            }
            /* Input hint: mouse wheel + buttons now reach the app directly. */
            S32 hint_y = ctrl_r.y + ctrl_r.h + 10;
            if (hint_y + 18 <= board_y + board_px_h) {
                const char *hint = "Wheel / mouse buttons also work";
                S32 hw = (S32)tetris_text_w(FONT_SMALL_TAG, hint, -1);
                mu_draw_text(ctx, FONT_SMALL_TAG, hint, -1,
                             mu_vec2(ctrl_r.x + (ctrl_r.w - hw) / 2, hint_y),
                             mu_color(110, 122, 148, 255));
            }
        }

        /* ==================== CENTER: 10x20 PLAYFIELD ==================== */
        mu_Rect frame_r = mu_rect(board_x - 3, board_y - 3, board_px_w + 6, board_px_h + 6);
        mu_draw_rect(ctx, frame_r, mu_color(20, 24, 34, 255));
        mu_draw_box(ctx, frame_r, mu_color(84, 98, 130, 255));

        /* Subtle playfield grid */
        for (S32 gx = 1; gx < bw; gx++) {
            mu_draw_rect(ctx, mu_rect(board_x + gx * cell, board_y, 1, board_px_h),
                         mu_color(30, 36, 48, 255));
        }
        for (S32 gy = 1; gy < bvis; gy++) {
            mu_draw_rect(ctx, mu_rect(board_x, board_y + gy * cell, board_px_w, 1),
                         mu_color(30, 36, 48, 255));
        }

        /* Locked blocks */
        for (S32 y = bhidden; y < bh; y++) {
            B32 flashing = (st->clear_timer > 0.0f) && ((st->clear_row_mask & (1u << y)) != 0u);
            S32 sy = board_y + (y - bhidden) * cell;
            if (flashing) {
                mu_draw_rect(ctx, mu_rect(board_x, sy, board_px_w, cell), mu_color(245, 248, 255, 220));
                continue;
            }
            for (S32 x = 0; x < bw; x++) {
                U8 v = st->board[y * bw + x];
                if (v >= 1 && v <= 7) {
                    draw_bevel_block(ctx, board_x + x * cell, sy, cell, PIECE_COLORS[v - 1], 0);
                }
            }
        }

        /* Ghost piece & Active piece */
        if (!st->game_over && st->clear_timer <= 0.0f) {
            S32 gy = compute_ghost_y(st);
            RGB col = PIECE_COLORS[Clamp(0, st->cur_type, 6)];
            if (gy != st->cur_y) {
                for (S32 ry = 0; ry < 4; ry++) {
                    for (S32 rx = 0; rx < 4; rx++) {
                        if (!piece_cell(st->cur_type, st->cur_rot, rx, ry)) continue;
                        S32 bx = st->cur_x + rx;
                        S32 by = gy + ry;
                        if (by >= bhidden && by < bh && bx >= 0 && bx < bw) {
                            draw_ghost_block(ctx, board_x + bx * cell,
                                             board_y + (by - bhidden) * cell, cell, col);
                        }
                    }
                }
            }
            for (S32 ry = 0; ry < 4; ry++) {
                for (S32 rx = 0; rx < 4; rx++) {
                    if (!piece_cell(st->cur_type, st->cur_rot, rx, ry)) continue;
                    S32 bx = st->cur_x + rx;
                    S32 by = st->cur_y + ry;
                    if (by >= bhidden && by < bh && bx >= 0 && bx < bw) {
                        draw_bevel_block(ctx, board_x + bx * cell,
                                         board_y + (by - bhidden) * cell, cell, col, 0);
                    }
                }
            }
        }

        /* Floating action banner (SINGLE / DOUBLE / TRIPLE / TETRIS!) */
        if (st->banner_timer > 0.0f && st->banner_kind > 0) {
            global const char *BANNER_TXT[6] = {
                "", "SINGLE", "DOUBLE!", "TRIPLE!", "TETRIS!!", "B2B TETRIS!!"
            };
            StrBuf sb = sb_from_arena(arena, 64);
            sb_cstr(&sb, BANNER_TXT[Clamp(0, st->banner_kind, 5)]);
            if (st->banner_combo > 0) {
                sb_cstr(&sb, "  x");
                sb_s64(&sb, st->banner_combo + 1);
            }
            mu_Rect br = mu_rect(board_x + 20, board_y + 18, board_px_w - 40, 34);
            mu_draw_rect(ctx, br, mu_color(18, 22, 34, 215));
            mu_draw_box(ctx, br, mu_color(246, 211, 45, 220));
            draw_centered_text(ctx, FONT_BOLD_TAG, sb_cstr_out(&sb), br, mu_color(246, 211, 45, 255));
        }

        /* Paused / Game Over overlay */
        if (st->paused || st->game_over) {
            mu_draw_rect(ctx, mu_rect(board_x, board_y, board_px_w, board_px_h), mu_color(10, 12, 18, 185));
            mu_Rect card = mu_rect(board_x + 24, board_y + board_px_h / 2 - 62, board_px_w - 48, 124);
            mu_draw_rect(ctx, card, mu_color(26, 31, 44, 245));
            mu_draw_box(ctx, card, st->game_over ? mu_color(238, 75, 88, 255) : mu_color(100, 160, 255, 255));
            draw_centered_text(ctx, FONT_TITLE_TAG,
                               st->game_over ? "GAME OVER" : "PAUSED",
                               mu_rect(card.x, card.y + 10, card.w, 40),
                               st->game_over ? mu_color(245, 95, 105, 255) : mu_color(130, 190, 255, 255));
            if (st->game_over) {
                StrBuf sb = sb_from_arena(arena, 64);
                sb_cstr(&sb, "Score ");
                sb_s64(&sb, st->score);
                sb_cstr(&sb, "  Best ");
                sb_s64(&sb, st->high_score);
                draw_centered_text(ctx, FONT_BOLD_TAG, sb_cstr_out(&sb),
                                   mu_rect(card.x, card.y + 52, card.w, 26),
                                   mu_color(246, 211, 45, 255));
            }
            draw_centered_text(ctx, NULL,
                               st->game_over ? "Press Enter or R to restart" : "Press P or Esc to resume",
                               mu_rect(card.x, card.y + 84, card.w, 28),
                               mu_color(190, 200, 220, 255));
        }

        /* ==================== RIGHT SIDEBAR: NEXT QUEUE + BUTTONS ==================== */
        S32 right_x = board_x + board_px_w + gap;
        S32 next_n = next_preview(st);
        S32 next_h = 34 + next_n * 74;
        mu_Rect rcol = mu_rect(right_x, board_y, side_w, board_px_h);
        mu_Rect next_r = mu_rect_cut_top_gap(&rcol, next_h, 18);
        draw_panel_box(ctx, next_r, "NEXT");
        for (S32 i = 0; i < next_n && i < st->queue_len; i++) {
            mu_Rect slot = mu_rect(next_r.x + 6, next_r.y + 32 + i * 74, next_r.w - 12, 68);
            if (i > 0) {
                mu_draw_rect(ctx, mu_rect(slot.x + 8, slot.y - 3, slot.w - 16, 1), mu_color(42, 48, 66, 255));
            }
            draw_mini_piece(ctx, st->queue[i], slot, 0);
        }

        /* Clickable buttons below NEXT panel */
        S32 btn_y = next_r.y + next_r.h + 18;
        mu_layout_set_next(ctx, mu_rect(right_x, btn_y, side_w, 36), 0);
        if (mu_button_ex2(ctx, st->paused ? "Resume (P)" : "Pause (P)", -1, 0)) {
            if (!st->game_over) st->paused = !st->paused;
        }
        mu_layout_set_next(ctx, mu_rect(right_x, btn_y + 46, side_w, 36), 0);
        if (mu_button_ex2(ctx, "New Game (R)", -1, 0)) {
            reset_game(st);
        }

        mu_end_window(ctx);
    }
    mu_end(ctx);

    out.font_px = g_font_px;
    out.tooltip_text = "";
    return out;
}

void app_shutdown(void *raw) { (void)raw; }
