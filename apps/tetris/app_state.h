/*
 * Pure-data Marshal-migratable state for the Live-C Tetris plugin.
 * Keep flat Dependable C types (no macros/pointers) so Unravel/Marshal
 * can migrate live state across schema changes automatically.
 *
 * Constant placement (no #defines in app logic):
 *  - Array capacities below are MAXIMA (compile-time, sized for the largest
 *    supported board/queue). Live dimensions are AppState cfg_board_*
 *    fields: changing them at runtime (eval) resizes the playfield within
 *    capacity — contents are re-laid out (bottom-anchored), live pieces and
 *    clear state reset. Marshal migrates both dims and contents.
 *  - Gameplay tunables (DAS/ARR/lock/clear timing) also live as AppState
 *    fields: Marshal-migrated across reloads, inspectable via `dump state`,
 *    tweakable live via `eval`.
 */

typedef struct {
    /* Board cells, row-major at LIVE width (cfg_board_w). Capacity is the
       max board (20x32=640); only w*h cells are live. Default 10x22 with
       2 hidden spawn rows (cfg_board_hidden). */
    /* Marshal inline members are limited to 256 bytes each. */
    u8 board[256];
    u8 board_mid[256];
    u8 board_end[128];

    /* Active falling piece */
    i32  cur_type;        /* 0..6: I, O, T, S, Z, J, L */
    i32  cur_rot;         /* 0..3 */
    i32  cur_x;           /* column of 4x4 bounding box */
    i32  cur_y;           /* row of 4x4 bounding box */

    /* Hold piece */
    i32  hold_type;       /* -1 if empty, else 0..6 */
    i32  hold_used;       /* 1 if already swapped this turn */

    /* 7-bag queue. Capacity 32; live length in queue_len (refills keep a
       full bag buffered, so NEXT preview count is dynamic too). */
    i32  queue[32];
    i32  queue_len;
    u32 rng_state;

    /* Game progression & stats */
    i32  score;
    i32  high_score;
    i32  lines;
    i32  level;
    i32  combo;
    i32  b2b_tetris;
    i32  pieces_placed;

    /* Timers (seconds) */
    float  fall_timer;
    float  lock_timer;
    i32  lock_resets;
    i32  is_grounded;

    /* DAS / ARR horizontal repeat & soft drop */
    i32  das_dir;         /* -1 left, 0 none, +1 right */
    float  das_timer;
    float  arr_timer;
    float  soft_timer;

    /* Line-clear flash animation */
    float  clear_timer;
    u32 clear_row_mask;  /* bit y set if row y is clearing */
    i32  clear_count;

    /* Floating banner (e.g. "TETRIS!", "DOUBLE!") */
    i32  banner_kind;     /* 0=none, 1=single, 2=double, 3=triple, 4=tetris, 5=b2b tetris */
    i32  banner_combo;
    float  banner_timer;

    /* Game status */
    i32  paused;
    i32  game_over;
    i32  initialized;
    float  font_px;

    /* Gameplay tunables (initialized in reset_game; migrated live).
       Append-only: never reorder/insert above existing fields. */
    float  cfg_das_delay;        /* DAS delay seconds (default 0.150) */
    float  cfg_arr_rate;         /* ARR repeat interval seconds (default 0.040) */
    float  cfg_soft_drop_rate;   /* soft-drop interval seconds (default 0.040) */
    float  cfg_lock_delay;       /* grounded lock delay seconds (default 0.500) */
    i32  cfg_max_lock_resets;  /* move/rotate lock-reset budget (default 15) */
    float  cfg_clear_flash_dur;  /* line-clear flash seconds (default 0.180) */

    /* Live board geometry (change via eval; next step resizes the board).
       Constraints: 4<=cfg_board_w<=20, 6<=cfg_board_h<=32,
       0<=cfg_board_hidden<cfg_board_h, cfg_board_vis_h=cfg_board_h-hidden.
       Append-only: never reorder/insert above existing fields. */
    i32  cfg_board_w;          /* columns (default 10, max 20) */
    i32  cfg_board_h;          /* total rows incl. hidden (default 22, max 32) */
    i32  cfg_board_hidden;     /* hidden spawn rows (default 2) */
    i32  cfg_board_vis_h;      /* visible rows = h - hidden (maintained host-side) */
    i32  cfg_next_preview;     /* NEXT panel entries (default 4, max 8) */

    /* SFX state (appended; defaults in reset_game/app_reloaded).
       Volumes are 0..1 multipliers on audio_tone blips (0 = muted). */
    float  cfg_vol_move;         /* lateral move tick (default 0.15) */
    float  cfg_vol_rotate;       /* rotate tick (default 0.20) */
    float  cfg_vol_drop;         /* hard-drop thud (default 0.35) */
    float  cfg_vol_lock;         /* lock click (default 0.25) */
    float  cfg_vol_clear;        /* line-clear jingle base (default 0.40) */
    float  cfg_vol_gameover;     /* game-over descend (default 0.40) */
    float  cfg_vol_hold;         /* hold swap tick (default 0.20) */
    i32  sfx_frames;           /* frames since last move tick (rate limit) */
    /* Last applied geometry distinguishes live edits from the board layout. */
    i32  applied_board_w;
    i32  applied_board_h;
    i32  applied_board_hidden;
    /* Visual polish & QoL (appended; zero-defaults work cleanly on migration). */
    i32  muted;
    i32  hide_ghost;
    i32  last_was_rotate;
    i32  last_tspin;
    float elapsed_sec;
    float drop_trail_timer;
    i32  drop_trail_type;
    i32  drop_trail_rot;
    i32  drop_trail_x;
    i32  drop_trail_y0;
    i32  drop_trail_y1;
    float lock_flash_timer;
    i32  lock_flash_type;
    i32  lock_flash_rot;
    i32  lock_flash_x;
    i32  lock_flash_y;
} AppState;
