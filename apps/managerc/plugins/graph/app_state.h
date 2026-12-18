typedef struct {
    i32 style_mode;       /* 0=Horizon, 1=Linear, 2=Layered */
    i32 preview_style;
    i32 filter_mode;      /* 0=All (Own + Deps), 1=Own code only, 2=Deps only */
    i32 preview_filter;
    i32 hide_deps;        /* mirrored with filter_mode == 1 */
    i32 x_mode;           /* 0=By commit, 1=By time */
    i32 bands;            /* 3 or 4 horizon brightness bands */
    i32 shared_scale;     /* 1=shared scale across strips, 0=per-strip auto */
    i32 scroll_px;        /* vertical scroll offset for small-multiples list */
    i32 hovered_point;    /* -1 or [0..history_count-1] */
    u64 requested_root_hash;
} AppState;
