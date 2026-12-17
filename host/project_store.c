#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "project_store.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "marshal.h"

typedef struct {
    char root[1024];
    char selected[1024];
} Project;

static char schema[] =
    "typedef struct {"
    " uint8 root0[256]; uint8 root1[256]; uint8 root2[256]; uint8 root3[256];"
    " uint8 selected0[256]; uint8 selected1[256]; uint8 selected2[256]; uint8 selected3[256];"
    "} ManagerProject;";

static size_t encode(Project *project, uint8 blob[4096]) {
    MarshalHandleHeader *mem = marshal_parser_from_c_code(schema, 0, TRUE);
    MarshalHandleHeader *wire = marshal_parser_from_c_code(schema, 0, FALSE);
    void *cache = mem && wire ? marshal_transform_create(mem, wire, TRUE, FALSE) : NULL;
    size_t size = 0;
    if (cache && marshal_transform(cache, mem, wire, (uint8 *)project, NULL)) {
        size = marshal_handle_write_buffer_size(wire);
        if (size <= 4096) marshal_handle_write_buffer(wire, blob);
        else size = 0;
    }
    if (cache) marshal_transform_destroy(cache);
    if (wire) marshal_handle_free(wire);
    if (mem) marshal_handle_free(mem);
    return size;
}

static int canonical(const char *root, char out[1024]) {
    char *path = root ? realpath(root, NULL) : NULL;
    struct stat st;
    int ok = path && strlen(path) < 1024 && !stat(path, &st) && S_ISDIR(st.st_mode);
    if (ok) strcpy(out, path);
    free(path);
    return ok;
}

static int directory(char path[PATH_MAX], int create) {
    const char *base = getenv("XDG_STATE_HOME");
    int fallback = !base || *base != '/';
    if (fallback) base = getenv("HOME");
    if (!base || *base != '/') return 0;
    int n = snprintf(path, PATH_MAX, "%s%s/managerc", base, fallback ? "/.local/state" : "");
    if (n < 0 || n >= PATH_MAX) return 0;
    if (create) {
        for (char *p = path + 1; ; p++) {
            if (*p && *p != '/') continue;
            char sep = *p;
            *p = 0;
            if (mkdir(path, 0700) && errno != EEXIST) return 0;
            *p = sep;
            if (!sep) break;
        }
    }
    struct stat st;
    return !lstat(path, &st) && S_ISDIR(st.st_mode) && st.st_uid == geteuid();
}

static void filename(const char *root, char name[40]) {
    unsigned long long hash = 14695981039346656037ULL;
    while (*root) hash = (hash ^ (unsigned char)*root++) * 1099511628211ULL;
    snprintf(name, 40, "project-%016llx.marshal", hash);
}

int project_store_save(const char *root, const char *selected) {
    Project project = {0};
    char dir[PATH_MAX], tmp[PATH_MAX], dest[PATH_MAX], name[40];
    uint8 blob[4096];
    if (!selected || strnlen(selected, 1024) == 1024 || !canonical(root, project.root)) return 0;
    strcpy(project.selected, selected);
    size_t size = encode(&project, blob);
    if (!size || !directory(dir, 1)) return 0;
    filename(project.root, name);
    if (snprintf(dest, sizeof dest, "%s/%s", dir, name) >= PATH_MAX ||
        snprintf(tmp, sizeof tmp, "%s/.project-XXXXXX", dir) >= PATH_MAX) return 0;
    int fd = mkstemp(tmp);
    if (fd < 0) return 0;
    int ok = write(fd, blob, size) == (ssize_t)size && !fsync(fd);
    if (close(fd) || !ok || rename(tmp, dest)) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

/* This schema contains only byte arrays, so Marshal's payload is contiguous.
 * Match its entire generated header before exposing any bytes to the verifier. */
static int read_project(DIR *dir, const char *name, Project *project, struct timespec *time) {
    uint8 blob[4096], expected[4096];
    struct stat st;
    int fd = openat(dirfd(dir), name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
             st.st_size > (off_t)sizeof(Project) && st.st_size <= (off_t)sizeof blob &&
             read(fd, blob, st.st_size) == st.st_size;
    close(fd);
    if (!ok) return 0;
    Project empty = {0};
    size_t size = encode(&empty, expected);
    MarshalHandleHeader handle;
    if (size != (size_t)st.st_size || memcmp(expected, blob, size - sizeof(Project)) ||
        !marshal_handle_create_static(&handle, blob, size, MARSHAL_VL_VERIFY)) return 0;
    MarshalHandleHeader *mem = marshal_parser_from_c_code(schema, 0, TRUE);
    void *cache = mem ? marshal_transform_create(&handle, mem, FALSE, TRUE) : NULL;
    ok = cache && marshal_transform(cache, &handle, mem, NULL, (uint8 *)project);
    if (cache) marshal_transform_destroy(cache);
    if (mem) marshal_handle_free(mem);
    if (!ok) return 0;
    if (project->root[1023] || project->selected[1023] || project->root[0] != '/') return 0;
    char key[40], path[1024];
    filename(project->root, key);
    *time = st.st_mtim;
    return !strcmp(name, key) && canonical(project->root, path) && !strcmp(project->root, path);
}

int project_store_load(const char *root, char selected[1024]) {
    char path[1024], dir[PATH_MAX], name[40];
    Project project;
    struct timespec time;
    if (!selected || !canonical(root, path) || !directory(dir, 0)) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    filename(path, name);
    int ok = read_project(d, name, &project, &time) && !strcmp(path, project.root);
    closedir(d);
    if (ok) strcpy(selected, project.selected);
    return ok;
}

int project_store_recent(char paths[8][1024]) {
    char dir[PATH_MAX];
    if (!paths || !directory(dir, 0)) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct timespec times[8];
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(d))) {
        const char *name = entry->d_name;
        Project project;
        struct timespec t;
        if (strlen(name) != 32 || strncmp(name, "project-", 8) || strcmp(name + 24, ".marshal") ||
            !read_project(d, name, &project, &t)) continue;
        int i = 0;
        while (i < count && (times[i].tv_sec > t.tv_sec ||
               (times[i].tv_sec == t.tv_sec && times[i].tv_nsec >= t.tv_nsec))) i++;
        if (i == 8) continue;
        if (count < 8) count++;
        for (int j = count - 1; j > i; j--) {
            times[j] = times[j-1];
            strcpy(paths[j], paths[j-1]);
        }
        times[i] = t;
        strcpy(paths[i], project.root);
    }
    closedir(d);
    return count;
}
