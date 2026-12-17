#ifndef FASTC_PROJECT_VIEW_H
#define FASTC_PROJECT_VIEW_H
#define PROJECT_SOURCE_MAX 262144
typedef struct {
    unsigned long long revision;
    char root[1024], directory[1024], selected[1024], status[256];
    int recent_count, entry_count;
    char recent[8][1024];
    struct { char name[256]; int directory; } entries[512];
    unsigned length;
    char source[PROJECT_SOURCE_MAX+1];
    int suggestion_count;
    char suggestions[8][1024];
    char query[256];
    int open_result;
} ProjectView;
/* Requests: complete <path prefix>, open <root>, cd <relative directory>, select <relative file>. */
typedef struct {
    const ProjectView *view;
    void (*request)(const char *command);
} ProjectAPI;
#endif
