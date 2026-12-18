#include "decisions.h"
#include "decision_scan.h"
#include "os.h"
#include "scratch.h"
#include "fastc_prof.h"

enum {
    DECISION_CMD_TIMEOUT_MS  = 3500,
    DECISION_DIFF_MAX_BYTES  = 4 * 1024 * 1024,
    DECISION_LOG_MAX_BYTES   = 256 * 1024,
    DECISION_NOTES_MAX_BYTES = 64 * 1024,
};

typedef struct {
    u64 sequence;
    char root[1024];
    int scope;
    char checkpoint[48];
    char head_revision[48];
    int count;
    int total_found;
    ProjectDecision items[PROJECT_DECISIONS_MAX];
    unsigned raw_diff_len;
    unsigned raw_log_len;
    unsigned raw_notes_len;
    int raw_truncated;
    char raw_diff[PROJECT_DECISION_RAW_DIFF_MAX + 1];
    char raw_log[PROJECT_DECISION_RAW_LOG_MAX + 1];
    char raw_notes[PROJECT_DECISION_RAW_NOTES_MAX + 1];
} DecisionSnapshot;

typedef struct {
    char root[1024];
    int scope;
    char checkpoint[48];
    u64 generation;
} DecisionRequest;

static OsMutex *decision_mutex = NULL;
static OsAsyncWorker *decision_worker = NULL;
static char requested_root[1024];
static u64 requested_generation = 0;
static DecisionSnapshot published_snapshot;

static void read_vendor_readme_cb(void *ctx, const char *dep_root, char out[160]) {
    const char *repo_root = (const char *)ctx;
    out[0] = '\0';
    if (!repo_root || !*repo_root || !dep_root || !*dep_root) return;
    static const char *const candidates[] = {
        "README.md", "readme.md", "README.txt", "README", "Readme.md",
    };
    Scratch sc = scratch_begin(NULL, 0);
    char *path = scratch_push_array(sc.arena, char, OS_PATH_MAX);
    char *buffer = scratch_push_array(sc.arena, char, 4096);
    if (!path || !buffer) {
        scratch_end(sc);
        return;
    }
    usize total = 0;
    b32 loaded = 0;
    for (usize index = 0; index < ArrayCount(candidates); ++index) {
        StrBuf psb = sb_from_buf(path, OS_PATH_MAX);
        sb_cstr(&psb, repo_root);
        sb_char(&psb, '/');
        sb_cstr(&psb, dep_root);
        sb_char(&psb, '/');
        sb_cstr(&psb, candidates[index]);
        if (psb.len + 1 >= psb.cap) continue;
        if (os_file_read_prefix(path, buffer, 4095, &total, NULL)) {
            loaded = 1;
            break;
        }
    }
    if (!loaded) {
        /* Single-file library (e.g. third_party/spall.h): inspect top comment block. */
        StrBuf psb = sb_from_buf(path, OS_PATH_MAX);
        sb_cstr(&psb, repo_root);
        sb_char(&psb, '/');
        sb_cstr(&psb, dep_root);
        if (psb.len + 1 >= psb.cap || !os_file_read_prefix(path, buffer, 4095, &total, NULL)) {
            scratch_end(sc);
            return;
        }
    }
    buffer[total] = '\0';

    usize pos = 0;
    int scanned_lines = 0;
    while (pos < total && scanned_lines < 48) {
        usize end = pos;
        while (end < total && buffer[end] != '\n') end++;
        dscan_extract_sentence(buffer + pos, end - pos, out);
        if (out[0]) break;
        pos = (end < total) ? end + 1 : total;
        scanned_lines++;
    }
    scratch_end(sc);
}

static int decision_scan_diff_at(const char *repo_root,
                                 const char *diff_text, usize diff_length,
                                 const char *commit_messages, usize commit_messages_length,
                                 const char *agent_notes, usize agent_notes_length,
                                 ProjectDecision *out_decisions, int max_decisions,
                                 int *out_total_found) {
    if (out_total_found) *out_total_found = 0;
    if (!out_decisions || max_decisions <= 0) return 0;

    Scratch sc = scratch_begin(NULL, 0);
    DecisionCollector *collector = scratch_push_array_zero(sc.arena, DecisionCollector, 1);
    DecisionVendorDepSummary *vendor_deps = scratch_push_array_zero(sc.arena, DecisionVendorDepSummary,
                                                                    DECISION_VENDOR_DEPS_MAX);
    if (!collector || !vendor_deps) {
        scratch_end(sc);
        return 0;
    }

    dscan_run(collector, vendor_deps,
              diff_text, diff_length,
              commit_messages, commit_messages_length,
              agent_notes, agent_notes_length,
              (repo_root && *repo_root) ? read_vendor_readme_cb : NULL,
              (void *)repo_root);

    int copy_count = collector->count < max_decisions ? collector->count : max_decisions;
    if (copy_count > 0) {
        MemoryCopy(out_decisions, collector->items, (usize)copy_count * sizeof(ProjectDecision));
    }
    if (out_total_found) *out_total_found = collector->total_found;
    scratch_end(sc);
    return copy_count;
}

int decision_scan_diff(const char *diff_text, usize diff_length,
                       const char *commit_messages, usize commit_messages_length,
                       const char *agent_notes, usize agent_notes_length,
                       ProjectDecision *out_decisions, int max_decisions,
                       int *out_total_found) {
    return decision_scan_diff_at(NULL, diff_text, diff_length,
                                 commit_messages, commit_messages_length,
                                 agent_notes, agent_notes_length,
                                 out_decisions, max_decisions, out_total_found);
}

void decision_apply_triage_store(ProjectDecision *decisions, int count,
                                 const ProjectDecisionStore *store,
                                 int *out_pending, int *out_accepted,
                                 int *out_locked, int *out_rejected,
                                 int *out_explain) {
    int pending = 0;
    int accepted = 0;
    int locked = 0;
    int rejected = 0;
    int explain = 0;
    for (int index = 0; index < count; ++index) {
        ProjectDecision *item = &decisions[index];
        item->status = PROJECT_DECISION_PENDING;
        item->note[0] = '\0';
        if (store) {
            for (int entry_index = 0; entry_index < store->entry_count; ++entry_index) {
                if (store->entries[entry_index].fingerprint == item->fingerprint) {
                    item->status = store->entries[entry_index].status;
                    cstr_fmt(item->note, sizeof item->note, "%s", store->entries[entry_index].note);
                    break;
                }
            }
        }
        if (item->status == PROJECT_DECISION_ACCEPTED) accepted++;
        else if (item->status == PROJECT_DECISION_LOCKED) locked++;
        else if (item->status == PROJECT_DECISION_REJECTED) rejected++;
        else if (item->status == PROJECT_DECISION_EXPLAIN) explain++;
        else pending++;
    }
    dscan_sort_decisions(decisions, count);
    if (out_pending) *out_pending = pending;
    if (out_accepted) *out_accepted = accepted;
    if (out_locked) *out_locked = locked;
    if (out_rejected) *out_rejected = rejected;
    if (out_explain) *out_explain = explain;
}

static int run_git_command(const char *root, char *const argv[],
                           char **out_buffer, usize *out_length,
                           usize max_bytes, int timeout_ms) {
    static const char *const git_env[] = {
        "GIT_TERMINAL_PROMPT=0",
        "GIT_OPTIONAL_LOCKS=0",
        NULL
    };
    u8 *buf = NULL;
    usize len = 0;
    i32 exit_code = -1;
    if (!os_exec_capture(root, (const char *const *)argv, git_env,
                         (u32)(timeout_ms > 0 ? timeout_ms : 1000),
                         max_bytes, &buf, &len, &exit_code)) {
        *out_buffer = NULL;
        *out_length = 0;
        return -1;
    }
    if (exit_code != 0) {
        os_mem_free(buf);
        *out_buffer = NULL;
        *out_length = 0;
        return -1;
    }
    *out_buffer = (char *)buf;
    *out_length = len;
    return 0;
}

static int git_verify_revision(const char *root, const char *revision, char out_short[48]) {
    if (out_short) out_short[0] = '\0';
    if (!root || !*root || !revision || !*revision) return 0;
    char *argv[] = {
        "git", "--no-optional-locks", "rev-parse", "--verify", "--short=12",
        (char *)revision, NULL
    };
    char *output = NULL;
    usize length = 0;
    if (run_git_command(root, argv, &output, &length, 256, 1500) != 0) return 0;
    if (out_short) dscan_trim_copy(output, length, out_short, 48);
    os_mem_free(output);
    return !out_short || out_short[0] != '\0';
}

static void read_agent_notes_file(const char *root, char **out_buffer, usize *out_length) {
    *out_buffer = NULL;
    *out_length = 0;
    if (!root || !*root) return;
    char path[OS_PATH_MAX];
    StrBuf psb = sb_from_buf(path, sizeof(path));
    sb_cstr(&psb, root);
    sb_cstr(&psb, "/.managerc_decisions");
    if (psb.len + 1 >= psb.cap) return;
    usize total = 0;
    u8 *buffer = os_file_read_alloc(path, DECISION_NOTES_MAX_BYTES, &total);
    if (!buffer || total == 0) {
        os_mem_free(buffer);
        return;
    }
    *out_buffer = (char *)buffer;
    *out_length = total;
}

static void run_decision_scan(const char *root, int scope, const char *checkpoint,
                              DecisionSnapshot *out_snapshot) {
    fastc_prof_begin("decision_scan");
    MemoryZero(out_snapshot, sizeof *out_snapshot);
    cstr_fmt(out_snapshot->root, sizeof out_snapshot->root, "%s", root ? root : "");
    out_snapshot->scope = scope;
    cstr_fmt(out_snapshot->checkpoint, sizeof out_snapshot->checkpoint, "%s",
             checkpoint ? checkpoint : "");

    char *notes_buffer = NULL;
    usize notes_length = 0;
    read_agent_notes_file(root, &notes_buffer, &notes_length);

    int has_head = git_verify_revision(root, "HEAD", out_snapshot->head_revision);
    char *diff_buffer = NULL;
    usize diff_length = 0;
    char *log_buffer = NULL;
    usize log_length = 0;

    if (has_head) {
        char base_revision[64] = "";
        int use_show_head = 0;
        int effective_scope = scope;

        if (effective_scope == PROJECT_DECISION_SCOPE_CHECKPOINT) {
            if (checkpoint && *checkpoint && git_verify_revision(root, checkpoint, NULL)) {
                cstr_fmt(base_revision, sizeof base_revision, "%s", checkpoint);
            } else {
                effective_scope = PROJECT_DECISION_SCOPE_LAST_5;
            }
        }

        if (effective_scope == PROJECT_DECISION_SCOPE_WORKING) {
            cstr_fmt(base_revision, sizeof base_revision, "HEAD");
        } else if (effective_scope == PROJECT_DECISION_SCOPE_LAST_COMMIT) {
            if (git_verify_revision(root, "HEAD~1", NULL)) {
                cstr_fmt(base_revision, sizeof base_revision, "HEAD~1");
            } else {
                use_show_head = 1;
            }
            char *log_argv[] = {
                "git", "--no-optional-locks", "log", "-n", "1", "--format=%B", NULL
            };
            run_git_command(root, log_argv, &log_buffer, &log_length,
                            DECISION_LOG_MAX_BYTES, 2000);
        } else if (effective_scope == PROJECT_DECISION_SCOPE_LAST_5) {
            char *rev_argv[] = {
                "git", "--no-optional-locks", "rev-list", "--first-parent", "--max-count=6", "HEAD", NULL
            };
            char *rev_output = NULL;
            usize rev_length = 0;
            if (run_git_command(root, rev_argv, &rev_output, &rev_length, 1024, 1500) == 0 &&
                rev_length > 0) {
                int line_count = 0;
                char last_sha[64] = "";
                usize scan = 0;
                while (scan < rev_length) {
                    usize line_end = scan;
                    while (line_end < rev_length && rev_output[line_end] != '\n') line_end++;
                    char line_sha[64];
                    dscan_trim_copy(rev_output + scan, line_end - scan, line_sha, sizeof line_sha);
                    if (line_sha[0]) {
                        cstr_fmt(last_sha, sizeof last_sha, "%s", line_sha);
                        line_count++;
                    }
                    scan = (line_end < rev_length) ? line_end + 1 : rev_length;
                }
                if (line_count <= 1) use_show_head = 1;
                else cstr_fmt(base_revision, sizeof base_revision, "%s", last_sha);
                os_mem_free(rev_output);
            } else {
                use_show_head = 1;
            }
            char *log_argv[] = {
                "git", "--no-optional-locks", "log", "-n", "5", "--format=%B", NULL
            };
            run_git_command(root, log_argv, &log_buffer, &log_length,
                            DECISION_LOG_MAX_BYTES, 2000);
        } else if (effective_scope == PROJECT_DECISION_SCOPE_CHECKPOINT && base_revision[0]) {
            char range[112];
            cstr_fmt(range, sizeof range, "%s..HEAD", base_revision);
            char *log_argv[] = {
                "git", "--no-optional-locks", "log", "-n", "32", "--format=%B", range, NULL
            };
            run_git_command(root, log_argv, &log_buffer, &log_length,
                            DECISION_LOG_MAX_BYTES, 2000);
        }

        if (use_show_head) {
            char *show_argv[] = {
                "git", "--no-optional-locks", "show", "--no-ext-diff", "--no-color",
                "--format=", "-U1", "HEAD", NULL
            };
            run_git_command(root, show_argv, &diff_buffer, &diff_length,
                            DECISION_DIFF_MAX_BYTES, DECISION_CMD_TIMEOUT_MS);
        } else if (base_revision[0]) {
            char *diff_argv[] = {
                "git", "--no-optional-locks", "diff", "--no-ext-diff", "--no-color",
                "-U1", base_revision, NULL
            };
            run_git_command(root, diff_argv, &diff_buffer, &diff_length,
                            DECISION_DIFF_MAX_BYTES, DECISION_CMD_TIMEOUT_MS);
        }
    }

    if (diff_buffer && diff_length > 0) {
        usize copy_len = diff_length;
        if (copy_len > PROJECT_DECISION_RAW_DIFF_MAX) {
            copy_len = PROJECT_DECISION_RAW_DIFF_MAX;
            out_snapshot->raw_truncated = 1;
        }
        MemoryCopy(out_snapshot->raw_diff, diff_buffer, copy_len);
        out_snapshot->raw_diff[copy_len] = '\0';
        out_snapshot->raw_diff_len = (unsigned)copy_len;
    }
    if (log_buffer && log_length > 0) {
        usize copy_len = log_length;
        if (copy_len > PROJECT_DECISION_RAW_LOG_MAX) {
            copy_len = PROJECT_DECISION_RAW_LOG_MAX;
            out_snapshot->raw_truncated = 1;
        }
        MemoryCopy(out_snapshot->raw_log, log_buffer, copy_len);
        out_snapshot->raw_log[copy_len] = '\0';
        out_snapshot->raw_log_len = (unsigned)copy_len;
    }
    if (notes_buffer && notes_length > 0) {
        usize copy_len = notes_length;
        if (copy_len > PROJECT_DECISION_RAW_NOTES_MAX) {
            copy_len = PROJECT_DECISION_RAW_NOTES_MAX;
            out_snapshot->raw_truncated = 1;
        }
        MemoryCopy(out_snapshot->raw_notes, notes_buffer, copy_len);
        out_snapshot->raw_notes[copy_len] = '\0';
        out_snapshot->raw_notes_len = (unsigned)copy_len;
    }

    out_snapshot->count = decision_scan_diff_at(root, diff_buffer, diff_length,
                                                log_buffer, log_length,
                                                notes_buffer, notes_length,
                                                out_snapshot->items, PROJECT_DECISIONS_MAX,
                                                &out_snapshot->total_found);
    os_mem_free(diff_buffer);
    os_mem_free(log_buffer);
    os_mem_free(notes_buffer);
    fastc_prof_end();
}

static void decision_worker_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const DecisionRequest *req = (const DecisionRequest *)raw_req;
    Scratch sc = scratch_begin(NULL, 0);
    DecisionSnapshot *local_snapshot = scratch_push_array_zero(sc.arena, DecisionSnapshot, 1);
    if (local_snapshot && req && req->root[0]) {
        run_decision_scan(req->root, req->scope, req->checkpoint, local_snapshot);
    }

    os_mutex_lock(decision_mutex);
    if (local_snapshot && req) {
        local_snapshot->sequence = req->generation;
        published_snapshot = *local_snapshot;
    }
    os_mutex_unlock(decision_mutex);
    scratch_end(sc);
}

static int decision_atexit_registered = 0;

static void ensure_decision_worker_started(void) {
    if (!decision_mutex) decision_mutex = os_mutex_create();
    if (!decision_worker) {
        decision_worker = os_worker_create("decision_worker", sizeof(DecisionRequest), decision_worker_job, NULL);
        if (decision_worker && !decision_atexit_registered) {
            decision_atexit_registered = 1;
            os_atexit(decision_service_shutdown);
        }
    }
}

void decision_service_set_root(const char *root, int scope, const char *checkpoint) {
    ensure_decision_worker_started();
    DecisionRequest req = {0};
    s8_copy_z(s8_from_cstr(root ? root : ""), req.root, sizeof(req.root));
    req.scope = (scope >= 0 && scope < PROJECT_DECISION_SCOPE_COUNT)
        ? scope : PROJECT_DECISION_SCOPE_LAST_5;
    s8_copy_z(s8_from_cstr(checkpoint ? checkpoint : ""), req.checkpoint, sizeof(req.checkpoint));
    os_mutex_lock(decision_mutex);
    s8_copy_z(s8_from_cstr(req.root), requested_root, sizeof(requested_root));
    req.generation = ++requested_generation;
    os_mutex_unlock(decision_mutex);
    os_worker_submit(decision_worker, &req);
}

void decision_service_request_refresh(int scope, const char *checkpoint) {
    if (!decision_mutex) return;
    DecisionRequest req = {0};
    os_mutex_lock(decision_mutex);
    if (!requested_root[0]) {
        os_mutex_unlock(decision_mutex);
        return;
    }
    s8_copy_z(s8_from_cstr(requested_root), req.root, sizeof(req.root));
    req.scope = (scope >= 0 && scope < PROJECT_DECISION_SCOPE_COUNT)
        ? scope : PROJECT_DECISION_SCOPE_LAST_5;
    s8_copy_z(s8_from_cstr(checkpoint ? checkpoint : ""), req.checkpoint, sizeof(req.checkpoint));
    req.generation = ++requested_generation;
    os_mutex_unlock(decision_mutex);
    ensure_decision_worker_started();
    os_worker_submit(decision_worker, &req);
}

int decision_service_has_update(u64 applied_sequence) {
    if (!decision_mutex) return 0;
    os_mutex_lock(decision_mutex);
    int updated = (published_snapshot.sequence > applied_sequence);
    os_mutex_unlock(decision_mutex);
    return updated;
}

void decision_service_apply(ProjectView *view, const ProjectDecisionStore *store,
                            u64 *applied_sequence) {
    if (!view) return;
    if (!decision_mutex) {
        view->decision_scanning = 0;
        return;
    }
    os_mutex_lock(decision_mutex);
    view->decision_scanning = os_worker_busy(decision_worker) ? 1 : 0;
    if (published_snapshot.sequence == 0 ||
        !s8_eq(s8_from_cstr(published_snapshot.root), s8_from_cstr(view->root))) {
        os_mutex_unlock(decision_mutex);
        return;
    }
    u64 sequence = published_snapshot.sequence;
    view->decision_scope = published_snapshot.scope;
    view->decision_count = published_snapshot.count;
    view->decision_total_found = published_snapshot.total_found;
    s8_copy_z(s8_from_cstr(published_snapshot.head_revision),
              view->decision_head, sizeof view->decision_head);
    if (store && store->checkpoint[0]) {
        s8_copy_z(s8_from_cstr(store->checkpoint),
                  view->decision_checkpoint, sizeof view->decision_checkpoint);
    } else {
        view->decision_checkpoint[0] = '\0';
    }
    if (published_snapshot.count > 0) {
        MemoryCopy(view->decisions, published_snapshot.items,
                   (usize)published_snapshot.count * sizeof(ProjectDecision));
    }
    if (published_snapshot.count < PROJECT_DECISIONS_MAX) {
        MemoryZero(&view->decisions[published_snapshot.count],
                   (usize)(PROJECT_DECISIONS_MAX - published_snapshot.count) * sizeof(ProjectDecision));
    }
    view->decision_raw_diff_len = published_snapshot.raw_diff_len;
    view->decision_raw_log_len = published_snapshot.raw_log_len;
    view->decision_raw_notes_len = published_snapshot.raw_notes_len;
    view->decision_raw_truncated = published_snapshot.raw_truncated;
    if (published_snapshot.raw_diff_len > 0) {
        MemoryCopy(view->decision_raw_diff, published_snapshot.raw_diff,
                   (usize)published_snapshot.raw_diff_len + 1);
    } else {
        view->decision_raw_diff[0] = '\0';
    }
    if (published_snapshot.raw_log_len > 0) {
        MemoryCopy(view->decision_raw_log, published_snapshot.raw_log,
                   (usize)published_snapshot.raw_log_len + 1);
    } else {
        view->decision_raw_log[0] = '\0';
    }
    if (published_snapshot.raw_notes_len > 0) {
        MemoryCopy(view->decision_raw_notes, published_snapshot.raw_notes,
                   (usize)published_snapshot.raw_notes_len + 1);
    } else {
        view->decision_raw_notes[0] = '\0';
    }
    os_mutex_unlock(decision_mutex);

    decision_apply_triage_store(view->decisions, view->decision_count, store,
                                &view->decision_pending_count,
                                &view->decision_accepted_count,
                                &view->decision_locked_count,
                                &view->decision_rejected_count,
                                &view->decision_explain_count);
    if (applied_sequence && sequence > *applied_sequence) {
        *applied_sequence = sequence;
    }
}

int decision_service_sync(int timeout_milliseconds) {
    if (!decision_worker) return 1;
    return os_worker_wait_timeout(decision_worker, (u32)(timeout_milliseconds > 0 ? timeout_milliseconds : 1)) ? 1 : 0;
}

void decision_service_shutdown(void) {
    if (decision_worker) {
        os_worker_destroy(decision_worker);
        decision_worker = NULL;
    }
    if (decision_mutex) {
        os_mutex_destroy(decision_mutex);
        decision_mutex = NULL;
    }
}
