/*
 * Pure-data Marshal-migratable state for the Live-C Tetris plugin.
 * Keep flat Dependable C types (no macros/pointers) so Unravel/Marshal
 * can migrate live state across schema changes automatically.
 */

typedef struct {
    /* 10 columns x 22 rows (rows 0..1 are hidden spawn rows, 2..21 visible) */
    uint8  board[220];

    /* Active falling piece */
    int32  cur_type;        /* 0..6: I, O, T, S, Z, J, L */
    int32  cur_rot;         /* 0..3 */
    int32  cur_x;           /* column of 4x4 bounding box */
    int32  cur_y;           /* row of 4x4 bounding box */

    /* Hold piece */
    int32  hold_type;       /* -1 if empty, else 0..6 */
    int32  hold_used;       /* 1 if already swapped this turn */

    /* 7-bag queue (stores up to 14 upcoming pieces) */
    int32  queue[14];
    int32  queue_len;
    uint32 rng_state;

    /* Game progression & stats */
    int32  score;
    int32  high_score;
    int32  lines;
    int32  level;
    int32  combo;
    int32  b2b_tetris;
    int32  pieces_placed;

    /* Timers (seconds) */
    float  fall_timer;
    float  lock_timer;
    int32  lock_resets;
    int32  is_grounded;

    /* DAS / ARR horizontal repeat & soft drop */
    int32  das_dir;         /* -1 left, 0 none, +1 right */
    float  das_timer;
    float  arr_timer;
    float  soft_timer;

    /* Line-clear flash animation */
    float  clear_timer;
    uint32 clear_row_mask;  /* bit y set if row y is clearing */
    int32  clear_count;

    /* Floating banner (e.g. "TETRIS!", "DOUBLE!") */
    int32  banner_kind;     /* 0=none, 1=single, 2=double, 3=triple, 4=tetris, 5=b2b tetris */
    int32  banner_combo;
    float  banner_timer;

    /* Game status */
    int32  paused;
    int32  game_over;
    int32  initialized;
    float  font_px;
} AppState;
