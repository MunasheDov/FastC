#ifndef FASTC_DECISIONS_H
#define FASTC_DECISIONS_H
#include "base.h"

#include <stddef.h>
#include "project_view.h"
#include "project_store.h"

int decision_scan_diff(const char *diff_text, usize diff_length,
                       const char *commit_messages, usize commit_messages_length,
                       const char *agent_notes, usize agent_notes_length,
                       ProjectDecision *out_decisions, int max_decisions,
                       int *out_total_found);

void decision_apply_triage_store(ProjectDecision *decisions, int count,
                                 const ProjectDecisionStore *store,
                                 int *out_pending, int *out_accepted,
                                 int *out_locked, int *out_rejected,
                                 int *out_explain);

void decision_service_set_root(const char *root, int scope, const char *checkpoint);
void decision_service_request_refresh(int scope, const char *checkpoint);
int decision_service_has_update(u64 applied_sequence);
void decision_service_apply(ProjectView *view, const ProjectDecisionStore *store,
                            u64 *applied_sequence);
int decision_service_sync(int timeout_milliseconds);
void decision_service_shutdown(void);

#endif
