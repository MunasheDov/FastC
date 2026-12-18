#ifndef FASTC_GIT_H
#define FASTC_GIT_H
#include "base.h"

#include "project_view.h"

void git_service_set_root(const char *root);
void git_service_request_refresh(void);
int git_service_has_update(u64 applied_sequence);
void git_service_apply(ProjectView *view, u64 *applied_sequence);
int git_service_sync(int timeout_milliseconds);
void git_service_request_diff(const char *root, const char *relative_path);
int git_service_has_diff_update(u64 applied_diff_sequence);
void git_service_apply_diff(ProjectView *view, u64 *applied_diff_sequence);
int git_service_sync_diff(int timeout_milliseconds);
void git_service_request_history(const char *root);
int git_service_has_history_update(u64 applied_history_sequence);
void git_service_apply_history(ProjectView *view, u64 *applied_history_sequence);
int git_service_sync_history(int timeout_milliseconds);
void git_service_shutdown(void);

#endif
