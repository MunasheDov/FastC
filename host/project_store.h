#ifndef MANAGERC_PROJECT_STORE_H
#define MANAGERC_PROJECT_STORE_H

#include "project_view.h"

/* Load/save return 1 on success, 0 on failure. Selection may be empty. */
int project_store_load(const char *root, char selected[1024]);
int project_store_save(const char *root, const char *selected);
int project_store_load_preferences(const char *root, ProjectPreferences *preferences);
int project_store_save_preferences(const char *root, const ProjectPreferences *preferences);
/* Returns 0..8 existing canonical roots, newest save first. */
int project_store_recent(char paths[8][1024]);

#endif
