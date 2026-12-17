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
    int ok = write(fd, blob, size) == (ssize_t)size;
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

static void preferences_filename(const char *root, char name[40]) {
    unsigned long long hash = 14695981039346656037ULL;
    while (*root) hash = (hash ^ (unsigned char)*root++) * 1099511628211ULL;
    snprintf(name, 40, "prefs-%016llx.conf", hash);
}

static int valid_hidden_path(const char *path) {
    if (!path || !*path || path[0] == '/') return 0;
    size_t length = 0;
    while (path[length]) {
        unsigned char byte = (unsigned char)path[length];
        if (byte < 32 || byte == 127) return 0;
        if (length + 1 >= PROJECT_HIDDEN_PATH_MAX) return 0;
        if (path[length] == '.' && path[length + 1] == '.' &&
            (length == 0 || path[length - 1] == '/') &&
            (path[length + 2] == '\0' || path[length + 2] == '/'))
            return 0;
        length++;
    }
    return length > 0;
}

static int clamp_int(int value, int low, int high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

static int write_all(int file_descriptor, const char *buffer, size_t length) {
    size_t written = 0;
    while (written < length) {
        ssize_t count = write(file_descriptor, buffer + written, length - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        written += (size_t)count;
    }
    return 1;
}

int project_store_save_preferences(const char *root, const ProjectPreferences *preferences) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char temp_path[PATH_MAX];
    char destination_path[PATH_MAX];
    char file_name[40];
    if (!preferences || !canonical(root, canonical_root) || !directory(state_directory, 1)) return 0;
    preferences_filename(canonical_root, file_name);
    if (snprintf(destination_path, sizeof destination_path, "%s/%s", state_directory, file_name) >= PATH_MAX ||
        snprintf(temp_path, sizeof temp_path, "%s/.prefs-XXXXXX", state_directory) >= PATH_MAX)
        return 0;

    char output[16384];
    int used = snprintf(output, sizeof output,
                        "root=%s\nmetric=%d\ncolor_mode=%d\nhide_wrappers=%d\nhide_binaries=%d\n",
                        canonical_root,
                        clamp_int(preferences->metric, 0, 3),
                        clamp_int(preferences->color_mode, 0, 5),
                        preferences->hide_wrappers ? 1 : 0,
                        preferences->hide_binaries ? 1 : 0);
    if (used < 0 || (size_t)used >= sizeof output) return 0;

    int hidden_count = clamp_int(preferences->hidden_count, 0, PROJECT_HIDDEN_MAX);
    for (int index = 0; index < hidden_count; ++index) {
        if (!valid_hidden_path(preferences->hidden_paths[index])) continue;
        int added = snprintf(output + used, sizeof output - (size_t)used,
                             "hidden=%s\n", preferences->hidden_paths[index]);
        if (added < 0 || (size_t)(used + added) >= sizeof output) return 0;
        used += added;
    }

    int file_descriptor = mkstemp(temp_path);
    if (file_descriptor < 0) return 0;
    int ok = write_all(file_descriptor, output, (size_t)used);
    if (close(file_descriptor) || !ok || rename(temp_path, destination_path)) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

int project_store_load_preferences(const char *root, ProjectPreferences *preferences) {
    if (!preferences) return 0;
    memset(preferences, 0, sizeof *preferences);

    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[40];
    if (!canonical(root, canonical_root) || !directory(state_directory, 0)) return 0;
    preferences_filename(canonical_root, file_name);
    if (snprintf(file_path, sizeof file_path, "%s/%s", state_directory, file_name) >= PATH_MAX)
        return 0;

    int file_descriptor = open(file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return 0;
    struct stat file_stat;
    char buffer[16384];
    size_t total = 0;
    int ok = !fstat(file_descriptor, &file_stat) && S_ISREG(file_stat.st_mode) &&
             file_stat.st_uid == geteuid() && file_stat.st_size > 0 &&
             file_stat.st_size < (off_t)sizeof buffer;
    while (ok && total + 1 < sizeof buffer) {
        ssize_t count = read(file_descriptor, buffer + total, sizeof buffer - 1 - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (size_t)count;
    }
    close(file_descriptor);
    if (!ok || total == 0) return 0;
    buffer[total] = '\0';

    ProjectPreferences parsed = {0};
    int root_matched = 0;
    char *cursor = buffer;
    while (*cursor) {
        char *line_end = strchr(cursor, '\n');
        if (line_end) *line_end = '\0';
        if (!strncmp(cursor, "root=", 5)) {
            root_matched = !strcmp(cursor + 5, canonical_root);
        } else if (!strncmp(cursor, "metric=", 7)) {
            parsed.metric = clamp_int(atoi(cursor + 7), 0, 3);
        } else if (!strncmp(cursor, "color_mode=", 11)) {
            parsed.color_mode = clamp_int(atoi(cursor + 11), 0, 5);
        } else if (!strncmp(cursor, "hide_wrappers=", 14)) {
            parsed.hide_wrappers = atoi(cursor + 14) != 0;
        } else if (!strncmp(cursor, "hide_binaries=", 14)) {
            parsed.hide_binaries = atoi(cursor + 14) != 0;
        } else if (!strncmp(cursor, "hidden=", 7)) {
            const char *hidden = cursor + 7;
            if (parsed.hidden_count < PROJECT_HIDDEN_MAX && valid_hidden_path(hidden)) {
                size_t length = strlen(hidden);
                memcpy(parsed.hidden_paths[parsed.hidden_count++], hidden, length + 1);
            }
        }
        if (!line_end) break;
        cursor = line_end + 1;
    }
    if (!root_matched) return 0;
    parsed.loaded = 1;
    *preferences = parsed;
    return 1;
}

enum {
    METRICS_DISK_MAGIC = 0x4d434d32u,
    METRICS_DISK_VERSION = 1u,
    METRICS_DISK_MAX_BYTES = 16 * 1024 * 1024,
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t record_count;
    uint32_t reserved;
} MetricsDiskHeader;

typedef struct {
    uint64_t dev;
    uint64_t ino;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    uint64_t size;
    uint32_t lines;
    uint32_t code_lines;
    uint32_t statements;
    uint8_t is_binary;
    uint8_t import_count;
    uint16_t reserved;
} MetricsDiskFixed;

static void metrics_filename(const char *root, char name[40]) {
    unsigned long long hash = 14695981039346656037ULL;
    while (*root) hash = (hash ^ (unsigned char)*root++) * 1099511628211ULL;
    snprintf(name, 40, "metrics-%016llx.bin", hash);
}

int project_store_save_metrics(const char *root, const ProjectMetricRecord *records, int record_count) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char temp_path[PATH_MAX];
    char destination_path[PATH_MAX];
    char file_name[40];
    if (!records || record_count < 0 || !canonical(root, canonical_root) ||
        !directory(state_directory, 1)) return 0;
    metrics_filename(canonical_root, file_name);
    if (snprintf(destination_path, sizeof destination_path, "%s/%s", state_directory, file_name) >= PATH_MAX ||
        snprintf(temp_path, sizeof temp_path, "%s/.metrics-XXXXXX", state_directory) >= PATH_MAX)
        return 0;

    size_t total_bytes = sizeof(MetricsDiskHeader);
    for (int index = 0; index < record_count; ++index) {
        uint8_t imports = records[index].import_count;
        if (imports > PROJECT_FILE_IMPORTS_MAX) imports = PROJECT_FILE_IMPORTS_MAX;
        total_bytes += sizeof(MetricsDiskFixed) + (size_t)imports * sizeof(uint64_t);
        if (total_bytes > METRICS_DISK_MAX_BYTES) return 0;
    }

    char *buffer = (char *)malloc(total_bytes);
    if (!buffer) return 0;
    size_t offset = 0;
    MetricsDiskHeader header = {
        .magic = METRICS_DISK_MAGIC,
        .version = METRICS_DISK_VERSION,
        .record_count = (uint32_t)record_count,
        .reserved = 0,
    };
    memcpy(buffer + offset, &header, sizeof header);
    offset += sizeof header;

    for (int index = 0; index < record_count; ++index) {
        const ProjectMetricRecord *record = &records[index];
        uint8_t imports = record->import_count;
        if (imports > PROJECT_FILE_IMPORTS_MAX) imports = PROJECT_FILE_IMPORTS_MAX;
        MetricsDiskFixed fixed = {
            .dev = record->dev,
            .ino = record->ino,
            .mtime_sec = record->mtime_sec,
            .mtime_nsec = record->mtime_nsec,
            .size = record->size,
            .lines = record->lines,
            .code_lines = record->code_lines,
            .statements = record->statements,
            .is_binary = record->is_binary,
            .import_count = imports,
            .reserved = 0,
        };
        memcpy(buffer + offset, &fixed, sizeof fixed);
        offset += sizeof fixed;
        if (imports > 0) {
            size_t hash_bytes = (size_t)imports * sizeof(uint64_t);
            memcpy(buffer + offset, record->import_hashes, hash_bytes);
            offset += hash_bytes;
        }
    }

    int file_descriptor = mkstemp(temp_path);
    if (file_descriptor < 0) {
        free(buffer);
        return 0;
    }
    int ok = write_all(file_descriptor, buffer, offset);
    free(buffer);
    if (close(file_descriptor) || !ok || rename(temp_path, destination_path)) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

int project_store_load_metrics(const char *root, ProjectMetricRecord *records, int max_records) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[40];
    if (!records || max_records <= 0 || !canonical(root, canonical_root) ||
        !directory(state_directory, 0)) return 0;
    metrics_filename(canonical_root, file_name);
    if (snprintf(file_path, sizeof file_path, "%s/%s", state_directory, file_name) >= PATH_MAX)
        return 0;

    int file_descriptor = open(file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return 0;
    struct stat file_stat;
    if (fstat(file_descriptor, &file_stat) != 0 || !S_ISREG(file_stat.st_mode) ||
        file_stat.st_uid != geteuid() || file_stat.st_size < (off_t)sizeof(MetricsDiskHeader) ||
        file_stat.st_size > METRICS_DISK_MAX_BYTES) {
        close(file_descriptor);
        return 0;
    }

    size_t file_bytes = (size_t)file_stat.st_size;
    char *buffer = (char *)malloc(file_bytes);
    if (!buffer) {
        close(file_descriptor);
        return 0;
    }
    size_t total_read = 0;
    int read_ok = 1;
    while (total_read < file_bytes) {
        ssize_t count = read(file_descriptor, buffer + total_read, file_bytes - total_read);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { read_ok = 0; break; }
        total_read += (size_t)count;
    }
    close(file_descriptor);
    if (!read_ok || total_read != file_bytes) {
        free(buffer);
        return 0;
    }

    MetricsDiskHeader header;
    memcpy(&header, buffer, sizeof header);
    if (header.magic != METRICS_DISK_MAGIC || header.version != METRICS_DISK_VERSION) {
        free(buffer);
        return 0;
    }

    size_t offset = sizeof header;
    int loaded = 0;
    uint32_t expected = header.record_count;
    for (uint32_t index = 0; index < expected && loaded < max_records; ++index) {
        if (offset + sizeof(MetricsDiskFixed) > file_bytes) break;
        MetricsDiskFixed fixed;
        memcpy(&fixed, buffer + offset, sizeof fixed);
        offset += sizeof fixed;
        uint8_t imports = fixed.import_count;
        if (imports > PROJECT_FILE_IMPORTS_MAX) break;
        size_t hash_bytes = (size_t)imports * sizeof(uint64_t);
        if (offset + hash_bytes > file_bytes) break;

        ProjectMetricRecord *out = &records[loaded++];
        memset(out, 0, sizeof *out);
        out->dev = fixed.dev;
        out->ino = fixed.ino;
        out->mtime_sec = fixed.mtime_sec;
        out->mtime_nsec = fixed.mtime_nsec;
        out->size = fixed.size;
        out->is_binary = fixed.is_binary;
        out->import_count = imports;
        out->lines = fixed.lines;
        out->code_lines = fixed.code_lines;
        out->statements = fixed.statements;
        if (imports > 0) {
            memcpy(out->import_hashes, buffer + offset, hash_bytes);
            offset += hash_bytes;
        }
    }
    free(buffer);
    return loaded;
}
