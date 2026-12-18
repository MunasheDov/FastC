#ifndef MANAGERC_PROJECT_STORE_H
#define MANAGERC_PROJECT_STORE_H

#include <stddef.h>
#include <stdint.h>
#include "project_view.h"

enum {
    PROJECT_FILE_IMPORTS_MAX = 24,
    PROJECT_DECISION_TRIAGE_MAX = 256,
};

typedef struct {
    uint64_t fingerprint;
    unsigned char status;
    char note[PROJECT_DECISION_NOTE_MAX];
} ProjectDecisionTriageEntry;

typedef struct {
    int loaded;
    int scope;
    char checkpoint[48];
    int entry_count;
    ProjectDecisionTriageEntry entries[PROJECT_DECISION_TRIAGE_MAX];
} ProjectDecisionStore;

typedef struct {
    uint64_t dev;
    uint64_t ino;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    uint64_t size;
    unsigned char is_binary;
    unsigned char import_count;
    unsigned lines;
    unsigned code_lines;
    unsigned statements;
    uint64_t import_hashes[PROJECT_FILE_IMPORTS_MAX];
} ProjectMetricRecord;

/* Load/save return 1 on success, 0 on failure. Selection may be empty. */
int project_store_load(const char *root, char selected[1024]);
int project_store_save(const char *root, const char *selected);
int project_store_load_preferences(const char *root, ProjectPreferences *preferences);
int project_store_save_preferences(const char *root, const ProjectPreferences *preferences);
int project_store_load_metrics(const char *root, ProjectMetricRecord *records, int max_records);
int project_store_save_metrics(const char *root, const ProjectMetricRecord *records, int record_count);
int project_store_load_decisions(const char *root, ProjectDecisionStore *store);
int project_store_save_decisions(const char *root, const ProjectDecisionStore *store);
int project_store_append_contract(const char *root, const ProjectDecision *decision);
int project_store_save_redirects(const char *root, const ProjectDecision *decisions, int count);
int project_store_read_redirects(const char *root, char *buffer, size_t capacity, size_t *out_length);
int project_store_read_contracts(const char *root, char *buffer, size_t capacity, size_t *out_length);
/* Returns 0..8 existing canonical roots, newest save first. */
int project_store_recent(char paths[8][1024]);

#endif
