#ifndef FASTC_PROJECT_VIEW_H
#define FASTC_PROJECT_VIEW_H
#define PROJECT_SOURCE_MAX 262144
#define PROJECT_DIFF_MAX 131072
#define PROJECT_TREE_MAX 16384
#define PROJECT_TREE_DEPTH_MAX 24
#define PROJECT_TREE_NAMES_MAX 524288
#define PROJECT_HUE_RULES_MAX 64
#define PROJECT_HIDDEN_MAX 32
#define PROJECT_HIDDEN_PATH_MAX 256
#include "base.h"
#define PROJECT_GIT_AUTHORS_MAX 64
#define PROJECT_DECISIONS_MAX 64
#define PROJECT_DECISION_NOTE_MAX 128
#define PROJECT_DECISION_RAW_DIFF_MAX 131072
#define PROJECT_DECISION_RAW_LOG_MAX 16384
#define PROJECT_DECISION_RAW_NOTES_MAX 8192
#define PROJECT_LINT_DETAIL_MAX 4096

enum {
    PROJECT_LINT_LEGACY_TYPES = 0,
    PROJECT_LINT_RAW_LONG = 1,
    PROJECT_LINT_CRAMPED_COMMA = 2,
    PROJECT_LINT_MULTI_STMT = 3,
    PROJECT_LINT_LIBC_CALLS = 4,
    PROJECT_LINT_POSIX_INCLUDES = 5,
    PROJECT_LINT_RULE_COUNT = 6,
};

enum {
    PROJECT_LINT_STATUS_UNCHECKED   = 0, /* non-C/H file or binary */
    PROJECT_LINT_STATUS_CHECKED     = 1, /* C/H file checked with all 6 rules */
    PROJECT_LINT_STATUS_OS_LAYER    = 2, /* OS boundary file (libc/POSIX checks excluded) */
    PROJECT_LINT_STATUS_EXCLUDED    = 3, /* C/H file excluded by SKIP_DIRS (third_party/, wasm-shim/, build/, bin/) */
    PROJECT_LINT_STATUS_BASE_EXEMPT = 4, /* base typedef header (legacy_types/raw_long excluded) */
    PROJECT_LINT_STATUS_OS_TEST     = 5, /* Linux process-isolation harness (POSIX includes exempt) */
};

enum {
    PROJECT_GIT_NONE = 0,
    PROJECT_GIT_MODIFIED = 1,
    PROJECT_GIT_ADDED = 2,
    PROJECT_GIT_UNTRACKED = 3,
    PROJECT_GIT_CONFLICT = 4,
};

enum {
    PROJECT_DECISION_CAP = 0,
    PROJECT_DECISION_FALLBACK = 1,
    PROJECT_DECISION_FOOTPRINT = 2,
    PROJECT_DECISION_SCHEMA = 3,
    PROJECT_DECISION_TEST = 4,
    PROJECT_DECISION_NOTE = 5,
    PROJECT_DECISION_DEP = 6,
    PROJECT_DECISION_CATEGORY_COUNT = 7,
};

enum {
    PROJECT_DECISION_SEVERITY_INFO = 0,
    PROJECT_DECISION_SEVERITY_MEDIUM = 1,
    PROJECT_DECISION_SEVERITY_HIGH = 2,
};

enum {
    PROJECT_DECISION_PENDING = 0,
    PROJECT_DECISION_ACCEPTED = 1,
    PROJECT_DECISION_LOCKED = 2,
    PROJECT_DECISION_REJECTED = 3,
    PROJECT_DECISION_EXPLAIN = 4,
};

enum {
    PROJECT_DECISION_SCOPE_WORKING = 0,
    PROJECT_DECISION_SCOPE_LAST_COMMIT = 1,
    PROJECT_DECISION_SCOPE_LAST_5 = 2,
    PROJECT_DECISION_SCOPE_CHECKPOINT = 3,
    PROJECT_DECISION_SCOPE_COUNT = 4,
};

typedef struct {
    u64 fingerprint;
    unsigned line;
    unsigned char category;
    unsigned char severity;
    unsigned char status;
    unsigned char reserved_pad;
    char path[128];
    char title[96];
    char detail[160];
    char note[PROJECT_DECISION_NOTE_MAX];
} ProjectDecision;

enum {
    GIT_DIFF_STYLE_INTENSITY = 0,
    GIT_DIFF_STYLE_MAGNITUDE = 1,
    GIT_DIFF_STYLE_DIVERGING = 2,
    GIT_DIFF_STYLE_COUNT = 3,
};

enum {
    PANEL_CHROME_CLASSIC = 0,
    PANEL_CHROME_OKLAB_TINT = 1,
    PANEL_CHROME_ESSENCE_FRAME = 2,
    PANEL_CHROME_COUNT = 3,
};

#define PROJECT_VIEWER_RULES_MAX 16

typedef struct {
    char ext[24];    /* lowercase extension (".spall", ".md") or "*" */
    char scheme[32]; /* preferred viewer scheme ("spall", "source", "diff", ...) */
} ProjectViewerRule;

typedef struct {
    int   loaded;
    int   git_diff_style;        /* 0=intensity, 1=magnitude ramp, 2=diverging +/- ramp */
    int   git_diff_log_scale;    /* 1=log1p relative, 0=linear relative */
    float git_diff_intensity;    /* 0.50..1.50 */
    float git_diff_center_hue;   /* 0..360 deg (distinct non-gray ramp midpoint) */
    float git_diff_center_chroma;/* 0.05..0.18 */
    int   default_metric;        /* 0..3 */
    int   default_color_mode;    /* 0..7 */
    int   hide_wrappers;         /* 0|1 */
    int   hide_binaries;         /* 0|1 */
    float chroma_boost;          /* 0.60..1.50 */
    float font_size;             /* 11.0..20.0 */
    float anim_speed;            /* 0.25..3.00 */
    int   panel_chrome_style;    /* 0=classic, 1=oklab_tint, 2=essence_frame */
    int   theme_id;              /* UIThemeId: 0=slate_dark, 1=paper_light, 2=midnight, 3=high_contrast */
    int   viewer_rule_count;
    ProjectViewerRule viewer_rules[PROJECT_VIEWER_RULES_MAX];
} ProjectOptions;

typedef struct {
    int loaded;
    int metric;
    int color_mode;
    int hide_wrappers;
    int hide_binaries;
    int hidden_count;
    char hidden_paths[PROJECT_HIDDEN_MAX][PROJECT_HIDDEN_PATH_MAX];
} ProjectPreferences;

typedef struct {
    char ext[24];    /* lowercase extension (".c") or exact basename ("makefile") */
    float hue_deg;   /* Oklch hue in degrees [0, 360) */
    float chroma;    /* > 0 overrides default chroma; 0 uses default */
} ProjectHueRule;

typedef struct {
    int parent;          /* -1 for root (index 0); parent < self invariant */
    int first_child;     /* -1 if none */
    int next_sibling;    /* -1 if none */
    unsigned name_off;   /* NUL-terminated basename offset inside tree_names */
    unsigned short name_len;
    unsigned char is_dir;
    unsigned char is_binary;
    unsigned bytes;
    unsigned lines;
    unsigned code_lines;
    unsigned statements;
    unsigned repeat_total, repeat_tokens, repeat_line, repeat_peer_line;
    int repeat_peer;       /* tree index or -1 */
    unsigned repeat_kind;  /* 0 unknown, 1 clean, 2 exact, 3 renamed, 4 partial */
    unsigned char git_status;
    unsigned char lint_checked;
    unsigned short git_commits;
    unsigned short git_author_index;
    unsigned short git_dirty_files;
    unsigned git_last_commit;
    unsigned short git_lines_added;
    unsigned short git_lines_deleted;
    unsigned short fan_in;
    unsigned short fan_out;
    unsigned short lint_total;
    unsigned char lint_counts[PROJECT_LINT_RULE_COUNT];
} ProjectTreeNode;

#define PROJECT_HISTORY_MAX 256
#define PROJECT_HISTORY_SERIES_MAX 16

typedef struct {
    unsigned timestamp;
    unsigned total_lines;
    unsigned own_lines;
    unsigned dep_lines;
    unsigned added_lines;
    unsigned deleted_lines;
    char hash[12];
    char subject[64];
} ProjectHistoryPoint;

typedef struct {
    char name[48];
    unsigned char is_dep;
    unsigned char pad[3];
    unsigned max_lines;
    unsigned current_lines;
    unsigned lines[PROJECT_HISTORY_MAX];
} ProjectHistorySeries;

#define PROJECT_META_PAGE_BYTES (208u * 4096u)
#define PROJECT_TREE_PAGE_BYTES (488u * 4096u)
#define PROJECT_VIEW_MAP_BYTES  (PROJECT_META_PAGE_BYTES + PROJECT_TREE_PAGE_BYTES)

#define PROJECT_VIEW_META_FIELDS \
    u64 revision; \
    u64 tree_revision; \
    u64 source_revision; \
    u64 prefs_revision; \
    u64 options_revision; \
    u64 git_revision; \
    u64 diff_revision; \
    u64 decision_revision; \
    u64 history_revision; \
    u64 lint_revision; \
    char root[1024], directory[1024], selected[1024], status[256]; \
    int recent_count, entry_count; \
    char recent[8][1024]; \
    struct { char name[256]; int directory; } entries[512]; \
    unsigned length; \
    char source[PROJECT_SOURCE_MAX+1]; \
    int suggestion_count; \
    char suggestions[8][1024]; \
    char query[256]; \
    int open_result; \
    int hue_rule_count; \
    ProjectHueRule hue_rules[PROJECT_HUE_RULES_MAX]; \
    ProjectPreferences prefs; \
    ProjectOptions options; \
    char options_path[256]; \
    char options_diag[256]; \
    int git_available; \
    int git_scanning; \
    char git_branch[64]; \
    unsigned git_now; \
    unsigned git_max_commits; \
    unsigned git_max_diff_lines; \
    unsigned git_oldest_commit; \
    unsigned git_newest_commit; \
    int git_modified_files; \
    int git_added_files; \
    int git_untracked_files; \
    int git_conflict_files; \
    int git_author_count; \
    char git_authors[PROJECT_GIT_AUTHORS_MAX][48]; \
    unsigned max_fan_in; \
    unsigned max_fan_out; \
    unsigned lint_max_file; \
    unsigned lint_total_violations; \
    unsigned lint_files_with_issues; \
    unsigned lint_rule_totals[PROJECT_LINT_RULE_COUNT]; \
    char lint_target[1024]; \
    unsigned lint_detail_len; \
    char lint_detail[PROJECT_LINT_DETAIL_MAX + 1]; \
    int diff_scanning; \
    int diff_truncated; \
    char diff_target[1024]; \
    unsigned diff_length; \
    char diff_text[PROJECT_DIFF_MAX + 1]; \
    int decision_scanning; \
    int decision_scope; \
    int decision_count; \
    int decision_total_found; \
    int decision_pending_count; \
    int decision_rejected_count; \
    int decision_explain_count; \
    int decision_locked_count; \
    int decision_accepted_count; \
    int decision_tx; \
    char decision_checkpoint[48]; \
    char decision_head[48]; \
    ProjectDecision decisions[PROJECT_DECISIONS_MAX]; \
    unsigned decision_raw_diff_len; \
    unsigned decision_raw_log_len; \
    unsigned decision_raw_notes_len; \
    int decision_raw_truncated; \
    char decision_raw_diff[PROJECT_DECISION_RAW_DIFF_MAX + 1]; \
    char decision_raw_log[PROJECT_DECISION_RAW_LOG_MAX + 1]; \
    char decision_raw_notes[PROJECT_DECISION_RAW_NOTES_MAX + 1]; \
    char decision_raw_pad[5]; \
    int history_available; \
    int history_scanning; \
    int history_total_commits; \
    int history_count; \
    int history_series_count; \
    int history_pad; \
    ProjectHistoryPoint history_points[PROJECT_HISTORY_MAX]; \
    ProjectHistorySeries history_series[PROJECT_HISTORY_SERIES_MAX]; \

typedef struct {
    PROJECT_VIEW_META_FIELDS
} ProjectViewMetaLayout;

typedef struct {
    PROJECT_VIEW_META_FIELDS
    unsigned char meta_page_padding[PROJECT_META_PAGE_BYTES - sizeof(ProjectViewMetaLayout)];
    int tree_count;
    int tree_truncated;
    int tree_scanning;
    unsigned tree_names_used;
    ProjectTreeNode tree[PROJECT_TREE_MAX];
    char tree_names[PROJECT_TREE_NAMES_MAX];
} ProjectView;
/* Requests: complete <path prefix>, open <root>, cd <relative directory>,
 * select <relative file>, prefs <metric> <color> <wrappers> <binaries>[\t<hidden>...]. */
typedef struct {
    const ProjectView *view;
    void (*request)(const char *command);
} ProjectAPI;
#endif
