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
#define PROJECT_GIT_AUTHORS_MAX 64

enum {
    PROJECT_GIT_NONE = 0,
    PROJECT_GIT_MODIFIED = 1,
    PROJECT_GIT_ADDED = 2,
    PROJECT_GIT_UNTRACKED = 3,
    PROJECT_GIT_CONFLICT = 4,
};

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
    unsigned char git_status;
    unsigned char reserved_pad;
    unsigned short git_commits;
    unsigned short git_author_index;
    unsigned short git_dirty_files;
    unsigned git_last_commit;
    unsigned short fan_in;
    unsigned short fan_out;
} ProjectTreeNode;

#define PROJECT_META_PAGE_BYTES (140u * 4096u)
#define PROJECT_TREE_PAGE_BYTES (340u * 4096u)
#define PROJECT_VIEW_MAP_BYTES  (PROJECT_META_PAGE_BYTES + PROJECT_TREE_PAGE_BYTES)

#define PROJECT_VIEW_META_FIELDS \
    unsigned long long revision; \
    unsigned long long tree_revision; \
    unsigned long long source_revision; \
    unsigned long long prefs_revision; \
    unsigned long long git_revision; \
    unsigned long long diff_revision; \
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
    int git_available; \
    int git_scanning; \
    char git_branch[64]; \
    unsigned git_now; \
    unsigned git_max_commits; \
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
    int diff_scanning; \
    int diff_truncated; \
    char diff_target[1024]; \
    unsigned diff_length; \
    char diff_text[PROJECT_DIFF_MAX + 1];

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
