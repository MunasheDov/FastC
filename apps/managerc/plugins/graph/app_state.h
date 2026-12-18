typedef struct {
    int32 style_mode;       /* 0=Horizon, 1=Linear, 2=Layered */
    int32 preview_style;
    int32 filter_mode;      /* 0=All (Own + Deps), 1=Own code only, 2=Deps only */
    int32 preview_filter;
    int32 hide_deps;        /* mirrored with filter_mode == 1 */
    int32 x_mode;           /* 0=By commit, 1=By time */
    int32 bands;            /* 3 or 4 horizon brightness bands */
    int32 shared_scale;     /* 1=shared scale across strips, 0=per-strip auto */
    int32 scroll_px;        /* vertical scroll offset for small-multiples list */
    int32 hovered_point;    /* -1 or [0..history_count-1] */
    uint64 requested_root_hash;
} AppState;
