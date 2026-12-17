#define _XOPEN_SOURCE 700
#include "project.h"
#include "project_store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Build changes off to the side so unsuccessful requests keep the last view. */
static ProjectView current, next;
static long long deadline;
static int poll_error;

static int fail(const char *message)
{
    snprintf(current.status, sizeof current.status, "%s", message);
    ++current.revision;
    return 0;
}

static void publish(void)
{
    next.revision = current.revision + 1;
    current = next;
}

/* Resolve again on refresh: a path component may have become a symlink. */
static int resolve(const char *relative, char path[2048], char normalized[1024])
{
    if (!*next.root || *relative == '/' || strlen(relative) >= 1024) return 0;
    snprintf(path, 2048, "%s/%s", next.root, relative);
    char *full = realpath(path, NULL);
    if (!full) return 0;
    size_t n = strlen(next.root);
    int ok = !strncmp(full, next.root, n) &&
             (n == 1 || !full[n] || full[n] == '/');
    if (ok) {
        const char *suffix = full + n;
        if (*suffix == '/') ++suffix;
        ok = strlen(suffix) < 1024;
        if (ok) {
            strcpy(path, full);
            memset(normalized, 0, 1024);
            strcpy(normalized, suffix);
        }
    }
    free(full);
    return ok;
}

static int compare_entries(const void *a, const void *b)
{
    const __typeof__(next.entries[0]) *left = a, *right = b;
    if (left->directory != right->directory)
        return right->directory - left->directory;
    return strcmp(left->name, right->name);
}

static int browse(const char *relative)
{
    char path[2048], directory[1024];
    if (!resolve(relative, path, directory)) return 0;
    DIR *dir = opendir(path);
    if (!dir) return 0;
    memcpy(next.directory, directory, sizeof directory);
    memset(next.entries, 0, sizeof next.entries);
    next.entry_count = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) break;
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || strlen(name) >= 256) continue;
        struct stat st;
        if (fstatat(dirfd(dir), name, &st, AT_SYMLINK_NOFOLLOW) ||
            (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) continue;
        if (next.entry_count == 512) {
            strcpy(next.status, "Directory limited to 512 entries");
            errno = 0;
            break;
        }
        int i = next.entry_count++;
        strcpy(next.entries[i].name, name);
        next.entries[i].directory = S_ISDIR(st.st_mode) != 0;
    }
    int ok = !errno;
    closedir(dir);
    qsort(next.entries, next.entry_count, sizeof next.entries[0], compare_entries);
    return ok;
}

static int read_source(const char *relative)
{
    char path[2048], selected[1024];
    if (!resolve(relative, path, selected)) return 0;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return 0;
    struct stat st;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode);
    memset(next.source, 0, sizeof next.source);
    size_t length = 0;
    while (ok && length < sizeof next.source) {
        ssize_t n = read(fd, next.source + length, sizeof next.source - length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        length += n;
    }
    close(fd);
    if (!ok || memchr(next.source, 0, length)) return 0;
    if (length > PROJECT_SOURCE_MAX) {
        length = PROJECT_SOURCE_MAX;
        next.source[length] = 0;
        strcpy(next.status, "Source truncated to 256 KiB");
    }
    next.length = length;
    memcpy(next.selected, selected, sizeof selected);
    return 1;
}

static void persist(void)
{
    if (!project_store_save(next.root, next.selected))
        strcpy(next.status, "Could not save project state");
    memset(next.recent, 0, sizeof next.recent);
    next.recent_count = project_store_recent(next.recent);
}

static int open_project(const char *path, int initial)
{
    char *root = realpath(path, NULL);
    if (!root || strlen(root) >= sizeof next.root) {
        free(root);
        return 0;
    }
    memset(&next, 0, sizeof next);
    strcpy(next.root, root);
    free(root);
    if (!browse("")) return 0;
    char selected[1024] = "";
    int saved = project_store_load(next.root, selected);
    if (!saved && initial) strcpy(selected, "apps/demo/app.c");
    if (*selected && !read_source(selected)) {
        memset(next.source, 0, sizeof next.source);
        if (saved) strcpy(next.status, "Saved source unavailable");
    }
    persist();
    publish();
    poll_error = 0;
    return 1;
}

static void refresh(void)
{
    next = current;
    memset(next.status, 0, sizeof next.status);
    int error = 0;
    if (!browse(current.directory)) {
        next.entry_count = 0;
        memset(next.entries, 0, sizeof next.entries);
        error = 1;
        strcpy(next.status, "Directory unavailable");
    }
    if (*current.selected && !read_source(current.selected)) {
        next.length = 0;
        memset(next.source, 0, sizeof next.source);
        error = 1;
        strcpy(next.status, "Selected source unavailable");
    }
    /* Keep request diagnostics until the underlying view changes. */
    if (!error && !poll_error && !*next.status) {
        memcpy(next.status, current.status, sizeof next.status);
        if (!memcmp(&next, &current, sizeof next)) return;
        memset(next.status, 0, sizeof next.status);
    }
    poll_error = error;
    if (memcmp(&next, &current, sizeof next)) publish();
}

const ProjectView *project_current(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long long ms = now.tv_sec * 1000LL + now.tv_nsec / 1000000;
    if (!current.revision) {
        char paths[8][1024];
        if ((project_store_recent(paths) <= 0 || !open_project(paths[0], 0)) &&
            !open_project(".", 1)) fail("Cannot open working directory");
    } else if (ms < deadline) return &current;
    else if (*current.root) refresh();
    deadline = ms + 200;
    return &current;
}

/* Keep the first eight matches in lexical order, independent of readdir order. */
static void complete(const char *query)
{
    next.open_result = 0;
    next.suggestion_count = 0;
    memset(next.suggestions, 0, sizeof next.suggestions);
    memset(next.query, 0, sizeof next.query);
    if (snprintf(next.query, sizeof next.query, "%s", query) >= (int)sizeof next.query) return;

    const char *slash = strrchr(query, '/');
    const char *prefix = slash ? slash + 1 : query;
    int base = (int)(prefix - query);
    int length = (int)strlen(prefix);
    char parent[256] = ".";
    if (base) snprintf(parent, sizeof parent, "%.*s", base, query);
    char *full = realpath(parent, NULL);
    if (!full) return;
    DIR *dir = opendir(full);
    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            const char *name = entry->d_name;
            if (strncmp(name, prefix, length) || !strcmp(name, ".") || !strcmp(name, "..")) continue;
            struct stat st;
            if (fstatat(dirfd(dir), name, &st, 0) || !S_ISDIR(st.st_mode)) continue;
            char path[1024];
            int n = snprintf(path, sizeof path, "%s%s%s/", full, full[1] ? "/" : "", name);
            if (n < 0 || n >= (int)sizeof path) continue;
            int i = 0;
            while (i < next.suggestion_count && strcmp(next.suggestions[i], path) < 0) ++i;
            if (i == 8) continue;
            if (next.suggestion_count < 8) ++next.suggestion_count;
            for (int j = next.suggestion_count - 1; j > i; --j)
                strcpy(next.suggestions[j], next.suggestions[j - 1]);
            strcpy(next.suggestions[i], path);
        }
        closedir(dir);
    }
    free(full);
}

int project_request(const char *command)
{
    if (!current.revision) project_current();
    if (!command) return fail("Missing project request");
    if (!strncmp(command, "open ", 5) || !strcmp(command, "open")) {
        if (command[4] && open_project(command + 5, 0)) {
            current.open_result = 1;
            return 1;
        }
        current.open_result = -1;
        return fail("Cannot open project directory");
    }
    next = current;
    memset(next.status, 0, sizeof next.status);
    if (!strncmp(command, "complete ", 9) || !strcmp(command, "complete")) {
        complete(command[8] ? command + 9 : "");
    } else if (!strncmp(command, "cd ", 3)) {
        if (!browse(command + 3)) return fail("Cannot browse directory within project");
    } else if (!strncmp(command, "select ", 7)) {
        if (!read_source(command + 7)) return fail("Cannot read text file within project");
        persist();
    } else return fail("Unknown project request");
    publish();
    return 1;
}
