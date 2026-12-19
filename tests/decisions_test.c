#include "os.h"
#include <assert.h>

#include "decisions.h"

static int find_category(const ProjectDecision *items, int count, unsigned char category,
                         const char *title_substr) {
    for (int index = 0; index < count; ++index) {
        if (items[index].category != category) continue;
        if (title_substr && !(char *)cstr_find(items[index].title, title_substr)) continue;
        return index;
    }
    return -1;
}

static void test_synthetic_diff(void) {
    const char *sample_diff =
        "diff --git a/include/project_view.h b/include/project_view.h\n"
        "--- a/include/project_view.h\n"
        "+++ b/include/project_view.h\n"
        "@@ -58,2 +58,4 @@\n"
        "-#define PROJECT_META_PAGE_BYTES (140u * 4096u)\n"
        "+#define PROJECT_META_PAGE_BYTES (152u * 4096u)\n"
        "+#define PROJECT_DECISIONS_MAX 64\n"
        "+    int decision_count;\n"
        "diff --git a/host/ui.c b/host/ui.c\n"
        "--- a/host/ui.c\n"
        "+++ b/host/ui.c\n"
        "@@ -100,2 +100,6 @@\n"
        "+    if (overlay_count >= UI_MAX_OVERLAYS) return;\n"
        "+    if (snprintf(path, sizeof path, \"%s\", root) >= PATH_MAX) return;\n"
        "+    char *override = getenv(\"FASTC_OVERLAY\");\n"
        "+    execvp(\"xdg-open\", args);\n"
        "diff --git a/tests/project_test.py b/tests/project_test.py\n"
        "--- a/tests/project_test.py\n"
        "+++ b/tests/project_test.py\n"
        "@@ -250,4 +250,2 @@\n"
        "-        self.assertIn(\"host/\", labels)\n"
        "-        self.assertEqual(count, 42)\n"
        "+        # relaxed assertion\n"
        "diff --git a/third_party/spall/README.md b/third_party/spall/README.md\n"
        "new file mode 100644\n"
        "--- /dev/null\n"
        "+++ b/third_party/spall/README.md\n"
        "@@ -0,0 +1,3 @@\n"
        "+# Spall\n"
        "+Single-header binary tracing profiler for C and C++ applications. Fast and lock-free.\n"
        "+See docs.\n"
        "diff --git a/third_party/spall/spall.h b/third_party/spall/spall.h\n"
        "new file mode 100644\n"
        "--- /dev/null\n"
        "+++ b/third_party/spall/spall.h\n"
        "@@ -0,0 +1,2 @@\n"
        "+#define SPALL_BUFFER_MAX 65536\n"
        "+int spall_init(void);\n"
        "diff --git a/third_party/microui/microui.c b/third_party/microui/microui.c\n"
        "deleted file mode 100644\n"
        "--- a/third_party/microui/microui.c\n"
        "+++ /dev/null\n"
        "@@ -1,3 +0,0 @@\n"
        "-/* Tiny portable immediate-mode UI library written in ANSI C. */\n"
        "-void mu_init(void) {}\n"
        "-void mu_end(void) {}\n"
        "diff --git a/Makefile b/Makefile\n"
        "--- a/Makefile\n"
        "+++ b/Makefile\n"
        "@@ -6,1 +6,1 @@\n"
        "-LIBS := -lX11 -lGL -loldlib\n"
        "+LIBS := -lX11 -lGL -lfreetype\n"
        "diff --git a/docs/NOTES.md b/docs/NOTES.md\n"
        "--- a/docs/NOTES.md\n"
        "+++ b/docs/NOTES.md\n"
        "@@ -1,0 +1,3 @@\n"
        "+#define FAKE_MAX 999\n"
        "+execvp should not trigger in docs\n";

    const char *commit_messages =
        "Add feature X\n"
        "\n"
        "Tradeoff: Skipped fsync to eliminate 100ms click stall\n"
        "Decision: Bound inbox at 64 entries sorted by severity\n";

    const char *agent_notes =
        "# comment line\n"
        "cap | host/cache.c:44 | Cache capped at 32768 | Avoid unbounded memory growth\n";

    ProjectDecision items[PROJECT_DECISIONS_MAX];
    int total_found = 0;
    int count = decision_scan_diff(sample_diff, (usize)cstr_len(sample_diff),
                                   commit_messages, (usize)cstr_len(commit_messages),
                                   agent_notes, (usize)cstr_len(agent_notes),
                                   items, PROJECT_DECISIONS_MAX, &total_found);
    assert(count >= 8);
    assert(total_found == count);

    /* Ensure docs/NOTES.md was ignored completely. */
    for (int index = 0; index < count; ++index) {
        assert(cstr_cmp(items[index].path, "docs/NOTES.md") != 0);
    }

    int cap_changed = find_category(items, count, PROJECT_DECISION_CAP, "Limit changed: PROJECT_META_PAGE_BYTES");
    assert(cap_changed >= 0);
    assert((char *)cstr_find(items[cap_changed].detail, "(140u * 4096u) -> (152u * 4096u)") != NULL);
    assert(items[cap_changed].severity == PROJECT_DECISION_SEVERITY_HIGH);

    int cap_added = find_category(items, count, PROJECT_DECISION_CAP, "PROJECT_DECISIONS_MAX");
    assert(cap_added >= 0);
    assert(items[cap_added].line == 59);

    int schema_item = find_category(items, count, PROJECT_DECISION_SCHEMA, "ABI/state layout");
    assert(schema_item >= 0);
    assert(cstr_eq(items[schema_item].path, "include/project_view.h"));

    int fallback_item = find_category(items, count, PROJECT_DECISION_FALLBACK, "Silent drop");
    assert(fallback_item >= 0);
    assert(cstr_eq(items[fallback_item].path, "host/ui.c"));
    /* Ensure snprintf/PATH_MAX bounds hygiene did not produce a second fallback card. */
    int fallback_count = 0;
    for (int index = 0; index < count; ++index) {
        if (items[index].category == PROJECT_DECISION_FALLBACK) fallback_count++;
    }
    assert(fallback_count == 1);

    int footprint_env = find_category(items, count, PROJECT_DECISION_FOOTPRINT, "getenv");
    assert(footprint_env >= 0);
    int footprint_exec = find_category(items, count, PROJECT_DECISION_FOOTPRINT, "execvp");
    assert(footprint_exec >= 0);

    int test_item = find_category(items, count, PROJECT_DECISION_TEST, "Test assertions removed");
    assert(test_item >= 0);
    assert(items[test_item].severity == PROJECT_DECISION_SEVERITY_HIGH);

    int note_item = find_category(items, count, PROJECT_DECISION_NOTE, "Tradeoff:");
    assert(note_item >= 0);

    int dep_vendor_add = find_category(items, count, PROJECT_DECISION_DEP, "Dependency added: third_party/spall (5 ln,");
    assert(dep_vendor_add >= 0);
    assert((char *)cstr_find(items[dep_vendor_add].detail, "Single-header binary tracing profiler for C and C++ applications.") != NULL);
    /* Internal vendored macro SPALL_BUFFER_MAX must not spam a separate Cap card. */
    assert(find_category(items, count, PROJECT_DECISION_CAP, "SPALL_BUFFER_MAX") < 0);

    int dep_vendor_rem = find_category(items, count, PROJECT_DECISION_DEP, "Dependency removed: third_party/microui (3 ln,");
    assert(dep_vendor_rem >= 0);
    assert((char *)cstr_find(items[dep_vendor_rem].detail, "Tiny portable immediate-mode UI library written in ANSI C.") != NULL);

    int dep_lib_add = find_category(items, count, PROJECT_DECISION_DEP, "Dependency added: -lfreetype");
    assert(dep_lib_add >= 0);
    int dep_lib_rem = find_category(items, count, PROJECT_DECISION_DEP, "Dependency removed: -loldlib");
    assert(dep_lib_rem >= 0);

    int custom_cap = find_category(items, count, PROJECT_DECISION_CAP, "Cache capped at 32768");
    assert(custom_cap >= 0);
    assert(items[custom_cap].line == 44);

    /* Apply triage store and verify sorting puts pending/rejected/explain before accepted. */
    ProjectDecisionStore store;
    MemoryZero(&store, sizeof store);
    store.entry_count = 3;
    store.entries[0].fingerprint = items[test_item].fingerprint;
    store.entries[0].status = PROJECT_DECISION_REJECTED;
    cstr_fmt(store.entries[0].note, sizeof store.entries[0].note, "Restore assertion");
    store.entries[1].fingerprint = items[cap_added].fingerprint;
    store.entries[1].status = PROJECT_DECISION_ACCEPTED;
    store.entries[2].fingerprint = items[fallback_item].fingerprint;
    store.entries[2].status = PROJECT_DECISION_EXPLAIN;
    cstr_fmt(store.entries[2].note, sizeof store.entries[2].note, "Why drop silently?");

    int pending = 0, accepted = 0, locked = 0, rejected = 0, explain = 0;
    decision_apply_triage_store(items, count, &store, &pending, &accepted, &locked, &rejected, &explain);
    assert(accepted == 1);
    assert(rejected == 1);
    assert(explain == 1);
    assert(locked == 0);
    assert(pending == count - 3);
    assert(items[count - 1].status == PROJECT_DECISION_ACCEPTED);
}

static void run_git_ok(const char *cwd, const char *const *argv) {
    char *out = NULL;
    usize len = 0;
    i32 rc = os_exec_git(cwd, argv, &out, &len, 65536, 5000);
    os_mem_free(out);
    assert(rc == 0);
}

static void remove_temp_tree(const char *path) {
    const char *const rm_argv[] = { "rm", "-rf", path, NULL };
    u8 *out = NULL;
    usize len = 0;
    i32 rc = -1;
    os_exec_capture(".", rm_argv, NULL, 5000, 4096, &out, &len, &rc);
    os_mem_free(out);
}

static void test_live_repo_scan(void) {
    char tmp_root[256];
    char fixture_dir[320];
    char file_path[384];
    if (!os_env_get("TMPDIR", tmp_root, sizeof tmp_root) || tmp_root[0] == '\0') {
        cstr_fmt(tmp_root, sizeof tmp_root, "/tmp");
    }
    cstr_fmt(fixture_dir, sizeof fixture_dir, "%s/fastc-decisions-test-%llu-%llx",
             tmp_root, (u64)os_pid(), (u64)os_random_u64());
    assert(os_dir_ensure(fixture_dir));

    /* Initialize a deterministic 2-commit git repo: 1 clean commit + 1 risky commit. */
    const char *const git_init[] = { "git", "init", "-q", NULL };
    const char *const git_name[] = { "git", "config", "user.name", "FastC Test", NULL };
    const char *const git_mail[] = { "git", "config", "user.email", "test@fastc.local", NULL };
    const char *const git_add_all[] = { "git", "add", "-A", NULL };
    const char *const git_commit_1[] = { "git", "commit", "-q", "-m", "Add clean helper", NULL };
    const char *const git_commit_2[] = {
        "git", "commit", "-q", "-m",
        "Add UI cache cap\n\nTradeoff: Skip retry to keep frame time flat\n",
        NULL
    };

    run_git_ok(fixture_dir, git_init);
    run_git_ok(fixture_dir, git_name);
    run_git_ok(fixture_dir, git_mail);

    /* Commit 1 (clean): pure arithmetic helper, zero decision triggers. */
    cstr_fmt(file_path, sizeof file_path, "%s/src/clean.c", fixture_dir);
    assert(os_dir_ensure_parent(file_path));
    const char *clean_src = "int add_values(int a, int b) {\n    return a + b;\n}\n";
    assert(os_file_write_all(file_path, clean_src, (usize)cstr_len(clean_src)));
    run_git_ok(fixture_dir, git_add_all);
    run_git_ok(fixture_dir, git_commit_1);

    /* Commit 2 (risky): cap macro + silent drop + getenv + commit Tradeoff note. */
    cstr_fmt(file_path, sizeof file_path, "%s/host/ui.c", fixture_dir);
    assert(os_dir_ensure_parent(file_path));
    const char *risky_src =
        "#define DEMO_CACHE_MAX 256\n"
        "void push_item(int count) {\n"
        "    if (count >= DEMO_CACHE_MAX) return;\n"
        "    char *mode = getenv(\"FASTC_DEMO\");\n"
        "    (void)mode;\n"
        "}\n";
    assert(os_file_write_all(file_path, risky_src, (usize)cstr_len(risky_src)));
    run_git_ok(fixture_dir, git_add_all);
    run_git_ok(fixture_dir, git_commit_2);

    decision_service_set_root(fixture_dir, PROJECT_DECISION_SCOPE_LAST_5, "");
    assert(decision_service_sync(5000));

    ProjectView *view = (ProjectView *)os_mem_calloc(1, sizeof(ProjectView));
    assert(view != NULL);
    cstr_fmt(view->root, sizeof view->root, "%s", fixture_dir);
    u64 applied = 0;
    decision_service_apply(view, NULL, &applied);
    assert(applied > 0);
    assert(view->decision_head[0] != '\0');
    assert(view->decision_count == 4);
    assert(view->decision_total_found == 4);

    /* Clean file must produce zero cards. */
    for (int index = 0; index < view->decision_count; ++index) {
        assert(cstr_cmp(view->decisions[index].path, "src/clean.c") != 0);
    }

    assert(find_category(view->decisions, view->decision_count,
                         PROJECT_DECISION_CAP, "DEMO_CACHE_MAX") >= 0);
    assert(find_category(view->decisions, view->decision_count,
                         PROJECT_DECISION_FALLBACK, "Silent drop") >= 0);
    assert(find_category(view->decisions, view->decision_count,
                         PROJECT_DECISION_FOOTPRINT, "getenv") >= 0);
    assert(find_category(view->decisions, view->decision_count,
                         PROJECT_DECISION_NOTE, "Tradeoff:") >= 0);

    os_stdout_fmt("Fixture scan (HEAD=%s): %d cards (total=%d)\n",
                  view->decision_head, view->decision_count, view->decision_total_found);

    os_mem_free(view);
    decision_service_shutdown();
    remove_temp_tree(fixture_dir);
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    test_synthetic_diff();
    test_live_repo_scan();
    os_stdout_fmt("decisions_test OK\n");
    return 0;
}
