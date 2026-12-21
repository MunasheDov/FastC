#ifndef FASTC_TREEMAP_LENS_H
#define FASTC_TREEMAP_LENS_H

/* Shared treemap lens identifiers and labels (ManagerC plugin + standalone app). */
enum {
    TREEMAP_LENS_FILE_TYPE = 0,
    TREEMAP_LENS_DIRECTORY = 1,
    TREEMAP_LENS_ACTIVITY = 2,
    TREEMAP_LENS_RECENCY = 3,
    TREEMAP_LENS_GIT_DIFF = 4,
    TREEMAP_LENS_COUPLING = 5,
    TREEMAP_LENS_LINTER = 6,
    TREEMAP_LENS_REPETITION = 7,
    TREEMAP_LENS_COUNT = 8,
};

static const char *const TREEMAP_LENS_LABELS[TREEMAP_LENS_COUNT] = {
    "File type",
    "Directory",
    "Activity heat",
    "Recency",
    "Git diff",
    "Coupling",
    "Linter",
    "Repetition",
};

#endif
