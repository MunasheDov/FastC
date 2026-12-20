#ifndef FASTC_PROJECT_H
#define FASTC_PROJECT_H

#include "project_view.h"

/* Host-owned snapshot. directory and selected are relative to root. */
const ProjectView *project_current(void);
int project_tree_lookup(const ProjectView *view, s8 path);
int project_request(const char *command);

#endif
