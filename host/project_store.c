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

static void decisions_filename(const char *root, char name[40]) {
    unsigned long long hash = 14695981039346656037ULL;
    while (*root) hash = (hash ^ (unsigned char)*root++) * 1099511628211ULL;
    snprintf(name, 40, "decisions-%016llx.conf", hash);
}

static int valid_git_revision(const char *revision) {
    if (!revision || !*revision) return 0;
    size_t length = 0;
    while (revision[length]) {
        char character = revision[length];
        int is_hex = (character >= '0' && character <= '9') ||
                     (character >= 'a' && character <= 'f') ||
                     (character >= 'A' && character <= 'F');
        if (!is_hex || length >= 40) return 0;
        length++;
    }
    return length >= 7;
}

static void sanitize_single_line(const char *source, char *destination, size_t capacity) {
    if (!destination || capacity == 0) return;
    size_t out_index = 0;
    if (source) {
        for (size_t index = 0; source[index] && out_index + 1 < capacity; ++index) {
            unsigned char byte = (unsigned char)source[index];
            if (byte == '\r' || byte == '\n' || byte == '\t') {
                destination[out_index++] = ' ';
            } else if (byte >= 32 && byte != 127) {
                destination[out_index++] = (char)byte;
            }
        }
    }
    while (out_index > 0 && destination[out_index - 1] == ' ') out_index--;
    destination[out_index] = '\0';
}

int project_store_save_decisions(const char *root, const ProjectDecisionStore *store) {
    enum { DECISION_STORE_BUFFER_BYTES = 65536 };
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char temp_path[PATH_MAX];
    char destination_path[PATH_MAX];
    char file_name[40];
    if (!store || !canonical(root, canonical_root) || !directory(state_directory, 1)) return 0;
    decisions_filename(canonical_root, file_name);
    if (snprintf(destination_path, sizeof destination_path, "%s/%s", state_directory, file_name) >= PATH_MAX ||
        snprintf(temp_path, sizeof temp_path, "%s/.decisions-XXXXXX", state_directory) >= PATH_MAX)
        return 0;

    char *output = (char *)malloc(DECISION_STORE_BUFFER_BYTES);
    if (!output) return 0;

    int scope = clamp_int(store->scope, 0, PROJECT_DECISION_SCOPE_COUNT - 1);
    int used = snprintf(output, DECISION_STORE_BUFFER_BYTES,
                        "root=%s\nscope=%d\n", canonical_root, scope);
    if (used < 0 || used >= DECISION_STORE_BUFFER_BYTES) {
        free(output);
        return 0;
    }

    if (valid_git_revision(store->checkpoint)) {
        int added = snprintf(output + used, (size_t)(DECISION_STORE_BUFFER_BYTES - used),
                             "checkpoint=%s\n", store->checkpoint);
        if (added < 0 || used + added >= DECISION_STORE_BUFFER_BYTES) {
            free(output);
            return 0;
        }
        used += added;
    }

    int entry_count = clamp_int(store->entry_count, 0, PROJECT_DECISION_TRIAGE_MAX);
    for (int index = 0; index < entry_count; ++index) {
        const ProjectDecisionTriageEntry *entry = &store->entries[index];
        if (!entry->fingerprint) continue;
        if (entry->status == PROJECT_DECISION_PENDING && !entry->note[0]) continue;
        unsigned status = entry->status <= PROJECT_DECISION_EXPLAIN ? entry->status : PROJECT_DECISION_PENDING;
        char clean_note[PROJECT_DECISION_NOTE_MAX];
        sanitize_single_line(entry->note, clean_note, sizeof clean_note);
        int added = snprintf(output + used, (size_t)(DECISION_STORE_BUFFER_BYTES - used),
                             "entry=%016llx %u %s\n",
                             (unsigned long long)entry->fingerprint, status, clean_note);
        if (added < 0 || used + added >= DECISION_STORE_BUFFER_BYTES) break;
        used += added;
    }

    int file_descriptor = mkstemp(temp_path);
    if (file_descriptor < 0) {
        free(output);
        return 0;
    }
    int write_ok = write_all(file_descriptor, output, (size_t)used);
    free(output);
    if (close(file_descriptor) || !write_ok || rename(temp_path, destination_path)) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

int project_store_load_decisions(const char *root, ProjectDecisionStore *store) {
    enum { DECISION_STORE_BUFFER_BYTES = 65536 };
    if (!store) return 0;
    memset(store, 0, sizeof *store);
    store->scope = PROJECT_DECISION_SCOPE_LAST_5;

    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[40];
    if (!canonical(root, canonical_root) || !directory(state_directory, 0)) return 0;
    decisions_filename(canonical_root, file_name);
    if (snprintf(file_path, sizeof file_path, "%s/%s", state_directory, file_name) >= PATH_MAX)
        return 0;

    int file_descriptor = open(file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return 0;
    struct stat file_stat;
    if (fstat(file_descriptor, &file_stat) != 0 || !S_ISREG(file_stat.st_mode) ||
        file_stat.st_uid != geteuid() || file_stat.st_size <= 0 ||
        file_stat.st_size >= DECISION_STORE_BUFFER_BYTES) {
        close(file_descriptor);
        return 0;
    }

    char *buffer = (char *)malloc(DECISION_STORE_BUFFER_BYTES);
    if (!buffer) {
        close(file_descriptor);
        return 0;
    }
    size_t total = 0;
    while (total + 1 < DECISION_STORE_BUFFER_BYTES) {
        ssize_t count = read(file_descriptor, buffer + total, DECISION_STORE_BUFFER_BYTES - 1 - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (size_t)count;
    }
    close(file_descriptor);
    if (total == 0) {
        free(buffer);
        return 0;
    }
    buffer[total] = '\0';

    ProjectDecisionStore parsed;
    memset(&parsed, 0, sizeof parsed);
    parsed.scope = PROJECT_DECISION_SCOPE_LAST_5;
    int root_matched = 0;
    char *cursor = buffer;
    while (*cursor) {
        char *line_end = strchr(cursor, '\n');
        if (line_end) *line_end = '\0';
        if (!strncmp(cursor, "root=", 5)) {
            root_matched = !strcmp(cursor + 5, canonical_root);
        } else if (!strncmp(cursor, "scope=", 6)) {
            parsed.scope = clamp_int(atoi(cursor + 6), 0, PROJECT_DECISION_SCOPE_COUNT - 1);
        } else if (!strncmp(cursor, "checkpoint=", 11)) {
            if (valid_git_revision(cursor + 11)) {
                snprintf(parsed.checkpoint, sizeof parsed.checkpoint, "%s", cursor + 11);
            }
        } else if (!strncmp(cursor, "entry=", 6) && parsed.entry_count < PROJECT_DECISION_TRIAGE_MAX) {
            char *after_hash = NULL;
            unsigned long long fingerprint = strtoull(cursor + 6, &after_hash, 16);
            if (fingerprint && after_hash && *after_hash == ' ') {
                char *after_status = NULL;
                long status_value = strtol(after_hash + 1, &after_status, 10);
                if (after_status && after_status > after_hash + 1 &&
                    status_value >= PROJECT_DECISION_PENDING && status_value <= PROJECT_DECISION_EXPLAIN) {
                    const char *note_start = (*after_status == ' ') ? after_status + 1 : "";
                    ProjectDecisionTriageEntry *entry = &parsed.entries[parsed.entry_count++];
                    memset(entry, 0, sizeof *entry);
                    entry->fingerprint = (uint64_t)fingerprint;
                    entry->status = (unsigned char)status_value;
                    sanitize_single_line(note_start, entry->note, sizeof entry->note);
                }
            }
        }
        if (!line_end) break;
        cursor = line_end + 1;
    }
    free(buffer);
    if (!root_matched) return 0;
    parsed.loaded = 1;
    *store = parsed;
    return 1;
}

static const char *decision_category_token(unsigned char category) {
    static const char *const names[PROJECT_DECISION_CATEGORY_COUNT] = {
        "cap", "fallback", "footprint", "schema", "test", "note", "dep"
    };
    return category < PROJECT_DECISION_CATEGORY_COUNT ? names[category] : "other";
}

/* Record a locked decision in <project_root>/.managerc_contracts without duplicating
 * existing fingerprints so programmatic contract runners can consume the file directly. */
int project_store_append_contract(const char *root, const ProjectDecision *decision) {
    enum { CONTRACTS_FILE_MAX_BYTES = 262144 };
    char canonical_root[1024];
    char destination_path[PATH_MAX];
    char temp_path[PATH_MAX];
    if (!decision || !decision->fingerprint || !canonical(root, canonical_root)) return 0;
    if (snprintf(destination_path, sizeof destination_path, "%s/.managerc_contracts", canonical_root) >= PATH_MAX ||
        snprintf(temp_path, sizeof temp_path, "%s/.managerc_contracts.XXXXXX", canonical_root) >= PATH_MAX)
        return 0;

    char *existing = NULL;
    size_t existing_length = 0;
    int read_fd = open(destination_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (read_fd >= 0) {
        struct stat file_stat;
        if (fstat(read_fd, &file_stat) == 0 && S_ISREG(file_stat.st_mode) &&
            file_stat.st_size > 0 && file_stat.st_size < CONTRACTS_FILE_MAX_BYTES) {
            existing = (char *)malloc((size_t)file_stat.st_size + 1);
            if (existing) {
                while (existing_length < (size_t)file_stat.st_size) {
                    ssize_t count = read(read_fd, existing + existing_length,
                                         (size_t)file_stat.st_size - existing_length);
                    if (count < 0 && errno == EINTR) continue;
                    if (count <= 0) break;
                    existing_length += (size_t)count;
                }
                existing[existing_length] = '\0';
            }
        }
        close(read_fd);
    }

    char fingerprint_tag[32];
    snprintf(fingerprint_tag, sizeof fingerprint_tag, "lock %016llx ",
             (unsigned long long)decision->fingerprint);
    if (existing && strstr(existing, fingerprint_tag)) {
        free(existing);
        return 1;
    }

    char clean_path[128];
    char clean_title[96];
    char clean_note[160];
    sanitize_single_line(decision->path, clean_path, sizeof clean_path);
    sanitize_single_line(decision->title, clean_title, sizeof clean_title);
    sanitize_single_line(decision->note[0] ? decision->note : decision->detail,
                         clean_note, sizeof clean_note);

    const char *header =
        "# ManagerC locked architectural contracts\n"
        "# format: lock <fingerprint> <category> <path>:<line> | <title> | <rule>\n";
    char new_line[512];
    int new_line_length = snprintf(new_line, sizeof new_line,
                                   "lock %016llx %s %s:%u | %s | %s\n",
                                   (unsigned long long)decision->fingerprint,
                                   decision_category_token(decision->category),
                                   clean_path[0] ? clean_path : ".",
                                   decision->line,
                                   clean_title[0] ? clean_title : "Locked decision",
                                   clean_note);
    if (new_line_length < 0 || new_line_length >= (int)sizeof new_line) {
        free(existing);
        return 0;
    }

    int write_fd = mkstemp(temp_path);
    if (write_fd < 0) {
        free(existing);
        return 0;
    }
    int write_ok = 1;
    if (existing && existing_length > 0) {
        write_ok = write_all(write_fd, existing, existing_length);
        if (write_ok && existing[existing_length - 1] != '\n') {
            write_ok = write_all(write_fd, "\n", 1);
        }
    } else {
        write_ok = write_all(write_fd, header, strlen(header));
    }
    if (write_ok) {
        write_ok = write_all(write_fd, new_line, (size_t)new_line_length);
    }
    free(existing);
    if (close(write_fd) || !write_ok || rename(temp_path, destination_path)) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

static void redirects_filename(const char *root, char name[44]) {
    unsigned long long hash = 14695981039346656037ULL;
    while (*root) hash = (hash ^ (unsigned char)*root++) * 1099511628211ULL;
    snprintf(name, 44, "redirects-%016llx.md", hash);
}

static int read_small_text_file(const char *file_path, char *buffer, size_t capacity, size_t *out_length) {
    if (out_length) *out_length = 0;
    if (!file_path || !buffer || capacity == 0) return 0;
    buffer[0] = '\0';
    int file_descriptor = open(file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return 0;
    struct stat file_stat;
    if (fstat(file_descriptor, &file_stat) != 0 || !S_ISREG(file_stat.st_mode) ||
        file_stat.st_size < 0 || (size_t)file_stat.st_size >= capacity) {
        close(file_descriptor);
        return 0;
    }
    size_t total = 0;
    while (total + 1 < capacity) {
        ssize_t count = read(file_descriptor, buffer + total, capacity - 1 - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (size_t)count;
    }
    close(file_descriptor);
    buffer[total] = '\0';
    if (out_length) *out_length = total;
    return total > 0;
}

int project_store_save_redirects(const char *root, const ProjectDecision *decisions, int count) {
    enum { REDIRECTS_BUFFER_BYTES = 65536 };
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char destination_path[PATH_MAX];
    char temp_path[PATH_MAX];
    char file_name[44];
    if (!canonical(root, canonical_root) || !directory(state_directory, 1)) return 0;
    redirects_filename(canonical_root, file_name);
    if (snprintf(destination_path, sizeof destination_path, "%s/%s", state_directory, file_name) >= PATH_MAX ||
        snprintf(temp_path, sizeof temp_path, "%s/.redirects-XXXXXX", state_directory) >= PATH_MAX)
        return 0;

    int safe_count = clamp_int(count, 0, PROJECT_DECISIONS_MAX);
    int redirect_count = 0;
    int explain_count = 0;
    for (int index = 0; index < safe_count; ++index) {
        if (decisions[index].status == PROJECT_DECISION_REJECTED) redirect_count++;
        else if (decisions[index].status == PROJECT_DECISION_EXPLAIN) explain_count++;
    }

    if (redirect_count == 0 && explain_count == 0) {
        unlink(destination_path);
        return 1;
    }

    char *output = (char *)malloc(REDIRECTS_BUFFER_BYTES);
    if (!output) return 0;
    int used = snprintf(output, REDIRECTS_BUFFER_BYTES,
                        "# ManagerC Agent Feedback (%s)\n", canonical_root);
    if (used < 0 || used >= REDIRECTS_BUFFER_BYTES) {
        free(output);
        return 0;
    }

    if (redirect_count > 0) {
        int added = snprintf(output + used, (size_t)(REDIRECTS_BUFFER_BYTES - used),
                             "\n## Redirects (%d)\n", redirect_count);
        if (added > 0 && used + added < REDIRECTS_BUFFER_BYTES) used += added;
        int number = 0;
        for (int index = 0; index < safe_count; ++index) {
            const ProjectDecision *item = &decisions[index];
            if (item->status != PROJECT_DECISION_REJECTED) continue;
            number++;
            char clean_note[PROJECT_DECISION_NOTE_MAX];
            sanitize_single_line(item->note, clean_note, sizeof clean_note);
            added = snprintf(output + used, (size_t)(REDIRECTS_BUFFER_BYTES - used),
                             "%d. [%s] `%s:%u` -- %s\n   Detail: `%s`\n   Directive: %s\n",
                             number, decision_category_token(item->category),
                             item->path, item->line, item->title,
                             item->detail[0] ? item->detail : "-",
                             clean_note[0] ? clean_note : "Reconsider or revise this decision");
            if (added < 0 || used + added >= REDIRECTS_BUFFER_BYTES) break;
            used += added;
        }
    }

    if (explain_count > 0) {
        int added = snprintf(output + used, (size_t)(REDIRECTS_BUFFER_BYTES - used),
                             "\n## Explain (%d)\n", explain_count);
        if (added > 0 && used + added < REDIRECTS_BUFFER_BYTES) used += added;
        int number = 0;
        for (int index = 0; index < safe_count; ++index) {
            const ProjectDecision *item = &decisions[index];
            if (item->status != PROJECT_DECISION_EXPLAIN) continue;
            number++;
            char clean_note[PROJECT_DECISION_NOTE_MAX];
            sanitize_single_line(item->note, clean_note, sizeof clean_note);
            added = snprintf(output + used, (size_t)(REDIRECTS_BUFFER_BYTES - used),
                             "%d. [%s] `%s:%u` -- %s\n   Detail: `%s`\n   Question: %s\n",
                             number, decision_category_token(item->category),
                             item->path, item->line, item->title,
                             item->detail[0] ? item->detail : "-",
                             clean_note[0] ? clean_note : "Explain why this was chosen and what alternatives were considered");
            if (added < 0 || used + added >= REDIRECTS_BUFFER_BYTES) break;
            used += added;
        }
    }

    int write_fd = mkstemp(temp_path);
    if (write_fd < 0) {
        free(output);
        return 0;
    }
    int write_ok = write_all(write_fd, output, (size_t)used);
    free(output);
    if (close(write_fd) || !write_ok || rename(temp_path, destination_path)) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

int project_store_read_redirects(const char *root, char *buffer, size_t capacity, size_t *out_length) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[44];
    if (!canonical(root, canonical_root) || !directory(state_directory, 0)) return 0;
    redirects_filename(canonical_root, file_name);
    if (snprintf(file_path, sizeof file_path, "%s/%s", state_directory, file_name) >= PATH_MAX)
        return 0;
    return read_small_text_file(file_path, buffer, capacity, out_length);
}

int project_store_read_contracts(const char *root, char *buffer, size_t capacity, size_t *out_length) {
    char canonical_root[1024];
    char file_path[PATH_MAX];
    if (!canonical(root, canonical_root)) return 0;
    if (snprintf(file_path, sizeof file_path, "%s/.managerc_contracts", canonical_root) >= PATH_MAX)
        return 0;
    return read_small_text_file(file_path, buffer, capacity, out_length);
}
