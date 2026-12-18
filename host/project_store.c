#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "project_store.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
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

static int join_path(char out[PATH_MAX], const char *dir, const char *name) {
    StrBuf sb = sb_from_buf(out, PATH_MAX);
    sb_cstr(&sb, dir);
    sb_char(&sb, '/');
    sb_cstr(&sb, name);
    return sb.len > 0 && sb.len + 1 < sb.cap;
}

static void hashed_filename(const char *root, const char *prefix, const char *suffix,
                            char *out, usize cap) {
    u64 hash = s8_hash(s8_from_cstr(root));
    StrBuf sb = sb_from_buf(out, cap);
    sb_cstr(&sb, prefix);
    sb_hex64(&sb, hash);
    sb_cstr(&sb, suffix);
}

static usize encode(Project *project, u8 blob[4096]) {
    MarshalHandleHeader *mem = marshal_parser_from_c_code(schema, 0, TRUE);
    MarshalHandleHeader *wire = marshal_parser_from_c_code(schema, 0, FALSE);
    void *cache = mem && wire ? marshal_transform_create(mem, wire, TRUE, FALSE) : NULL;
    usize size = 0;
    if (cache && marshal_transform(cache, mem, wire, (u8 *)project, NULL)) {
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
    isize len = path ? cstr_len(path) : 0;
    int ok = path && len < 1024 && !stat(path, &st) && S_ISDIR(st.st_mode);
    if (ok) s8_copy_z(s8_from_parts(path, len), out, 1024);
    free(path);
    return ok;
}

static int directory(char path[PATH_MAX], int create) {
    const char *base = getenv("XDG_STATE_HOME");
    int fallback = !base || *base != '/';
    if (fallback) base = getenv("HOME");
    if (!base || *base != '/') return 0;
    StrBuf sb = sb_from_buf(path, PATH_MAX);
    sb_cstr(&sb, base);
    if (fallback) sb_cstr(&sb, "/.local/state");
    sb_cstr(&sb, "/managerc");
    if (sb.len == 0 || sb.len + 1 >= sb.cap) return 0;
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

static int write_all(int file_descriptor, const void *buffer, usize length) {
    const u8 *bytes = (const u8 *)buffer;
    usize written = 0;
    while (written < length) {
        isize count = write(file_descriptor, bytes + written, length - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        written += (usize)count;
    }
    return 1;
}

static int write_atomic_in_dir(const char *dir, const char *dest_path,
                               const char *tmp_template_name,
                               const void *data, usize length) {
    char temp_path[PATH_MAX];
    if (!join_path(temp_path, dir, tmp_template_name)) return 0;
    int fd = mkstemp(temp_path);
    if (fd < 0) return 0;
    int ok = write_all(fd, data, length);
    if (close(fd) || !ok || rename(temp_path, dest_path)) {
        unlink(temp_path);
        return 0;
    }
    return 1;
}

static int read_small_text_file(const char *file_path, char *buffer, usize capacity, usize *out_length) {
    if (out_length) *out_length = 0;
    if (!file_path || !buffer || capacity == 0) return 0;
    buffer[0] = '\0';
    int file_descriptor = open(file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return 0;
    struct stat file_stat;
    if (fstat(file_descriptor, &file_stat) != 0 || !S_ISREG(file_stat.st_mode) ||
        file_stat.st_size < 0 || (usize)file_stat.st_size >= capacity) {
        close(file_descriptor);
        return 0;
    }
    usize total = 0;
    while (total + 1 < capacity) {
        isize count = read(file_descriptor, buffer + total, capacity - 1 - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (usize)count;
    }
    close(file_descriptor);
    buffer[total] = '\0';
    if (out_length) *out_length = total;
    return total > 0;
}

int project_store_save(const char *root, const char *selected) {
    Project project = {0};
    char dir[PATH_MAX], dest[PATH_MAX], name[40];
    u8 blob[4096];
    s8 sel = s8_from_cstr(selected);
    if (!selected || sel.len >= 1024 || !canonical(root, project.root)) return 0;
    s8_copy_z(sel, project.selected, sizeof(project.selected));
    usize size = encode(&project, blob);
    if (!size || !directory(dir, 1)) return 0;
    hashed_filename(project.root, "project-", ".marshal", name, sizeof(name));
    if (!join_path(dest, dir, name)) return 0;
    return write_atomic_in_dir(dir, dest, ".project-XXXXXX", blob, size);
}

/* This schema contains only byte arrays, so Marshal's payload is contiguous.
 * Match its entire generated header before exposing any bytes to the verifier. */
static int read_project(DIR *dir, const char *name, Project *project, struct timespec *time) {
    u8 blob[4096], expected[4096];
    struct stat st;
    int fd = openat(dirfd(dir), name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
             st.st_size > (off_t)sizeof(Project) && st.st_size <= (off_t)sizeof blob &&
             read(fd, blob, (usize)st.st_size) == st.st_size;
    close(fd);
    if (!ok) return 0;
    Project empty = {0};
    usize size = encode(&empty, expected);
    MarshalHandleHeader handle;
    if (size != (usize)st.st_size || !MemoryMatch(expected, blob, size - sizeof(Project)) ||
        !marshal_handle_create_static(&handle, blob, size, MARSHAL_VL_VERIFY)) return 0;
    MarshalHandleHeader *mem = marshal_parser_from_c_code(schema, 0, TRUE);
    void *cache = mem ? marshal_transform_create(&handle, mem, FALSE, TRUE) : NULL;
    ok = cache && marshal_transform(cache, &handle, mem, NULL, (u8 *)project);
    if (cache) marshal_transform_destroy(cache);
    if (mem) marshal_handle_free(mem);
    if (!ok) return 0;
    if (project->root[1023] || project->selected[1023] || project->root[0] != '/') return 0;
    char key[40], path[1024];
    hashed_filename(project->root, "project-", ".marshal", key, sizeof(key));
    *time = st.st_mtim;
    return s8_eq(s8_from_cstr(name), s8_from_cstr(key)) &&
           canonical(project->root, path) &&
           s8_eq(s8_from_cstr(project->root), s8_from_cstr(path));
}

int project_store_load(const char *root, char selected[1024]) {
    char path[1024], dir[PATH_MAX], name[40];
    Project project;
    struct timespec time;
    if (!selected || !canonical(root, path) || !directory(dir, 0)) return 0;
    DIR *d = opendir(dir);
    if (!d) return 0;
    hashed_filename(path, "project-", ".marshal", name, sizeof(name));
    int ok = read_project(d, name, &project, &time) &&
             s8_eq(s8_from_cstr(path), s8_from_cstr(project.root));
    closedir(d);
    if (ok) s8_copy_z(s8_from_cstr(project.selected), selected, 1024);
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
        s8 name = s8_from_cstr(entry->d_name);
        Project project;
        struct timespec t;
        if (name.len != 32 || !s8_starts_with(name, s8_lit("project-")) ||
            !s8_ends_with(name, s8_lit(".marshal")) ||
            !read_project(d, entry->d_name, &project, &t)) continue;
        int i = 0;
        while (i < count && (times[i].tv_sec > t.tv_sec ||
               (times[i].tv_sec == t.tv_sec && times[i].tv_nsec >= t.tv_nsec))) i++;
        if (i == 8) continue;
        if (count < 8) count++;
        for (int j = count - 1; j > i; j--) {
            times[j] = times[j - 1];
            s8_copy_z(s8_from_cstr(paths[j - 1]), paths[j], 1024);
        }
        times[i] = t;
        s8_copy_z(s8_from_cstr(project.root), paths[i], 1024);
    }
    closedir(d);
    return count;
}

static int valid_hidden_path(s8 path) {
    if (path.len <= 0 || path.len >= PROJECT_HIDDEN_PATH_MAX || path.data[0] == '/') return 0;
    for (isize i = 0; i < path.len; ++i) {
        u8 ch = path.data[i];
        if (ch < 32 || ch == 127) return 0;
        if (ch == '.' && i + 1 < path.len && path.data[i + 1] == '.' &&
            (i == 0 || path.data[i - 1] == '/') &&
            (i + 2 == path.len || path.data[i + 2] == '/'))
            return 0;
    }
    return 1;
}

static int clamp_int(int value, int low, int high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

int project_store_save_preferences(const char *root, const ProjectPreferences *preferences) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char destination_path[PATH_MAX];
    char file_name[40];
    if (!preferences || !canonical(root, canonical_root) || !directory(state_directory, 1)) return 0;
    hashed_filename(canonical_root, "prefs-", ".conf", file_name, sizeof(file_name));
    if (!join_path(destination_path, state_directory, file_name)) return 0;

    char output[16384];
    StrBuf sb = sb_from_buf(output, sizeof(output));
    sb_cstr(&sb, "root=");
    sb_cstr(&sb, canonical_root);
    sb_cstr(&sb, "\nmetric=");
    sb_s64(&sb, clamp_int(preferences->metric, 0, 3));
    sb_cstr(&sb, "\ncolor_mode=");
    sb_s64(&sb, clamp_int(preferences->color_mode, 0, 5));
    sb_cstr(&sb, "\nhide_wrappers=");
    sb_s64(&sb, preferences->hide_wrappers ? 1 : 0);
    sb_cstr(&sb, "\nhide_binaries=");
    sb_s64(&sb, preferences->hide_binaries ? 1 : 0);
    sb_char(&sb, '\n');

    int hidden_count = clamp_int(preferences->hidden_count, 0, PROJECT_HIDDEN_MAX);
    for (int index = 0; index < hidden_count; ++index) {
        s8 hp = s8_from_cstr(preferences->hidden_paths[index]);
        if (!valid_hidden_path(hp)) continue;
        sb_cstr(&sb, "hidden=");
        sb_s8(&sb, hp);
        sb_char(&sb, '\n');
    }
    if (sb.len + 1 >= sb.cap) return 0;
    return write_atomic_in_dir(state_directory, destination_path, ".prefs-XXXXXX", output, (usize)sb.len);
}

int project_store_load_preferences(const char *root, ProjectPreferences *preferences) {
    if (!preferences) return 0;
    MemoryZero(preferences, sizeof *preferences);

    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[40];
    if (!canonical(root, canonical_root) || !directory(state_directory, 0)) return 0;
    hashed_filename(canonical_root, "prefs-", ".conf", file_name, sizeof(file_name));
    if (!join_path(file_path, state_directory, file_name)) return 0;

    int file_descriptor = open(file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return 0;
    struct stat file_stat;
    char buffer[16384];
    usize total = 0;
    int ok = !fstat(file_descriptor, &file_stat) && S_ISREG(file_stat.st_mode) &&
             file_stat.st_uid == geteuid() && file_stat.st_size > 0 &&
             file_stat.st_size < (off_t)sizeof buffer;
    while (ok && total + 1 < sizeof buffer) {
        isize count = read(file_descriptor, buffer + total, sizeof buffer - 1 - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (usize)count;
    }
    close(file_descriptor);
    if (!ok || total == 0) return 0;
    buffer[total] = '\0';

    ProjectPreferences parsed = {0};
    int root_matched = 0;
    s8 root_s = s8_from_cstr(canonical_root);
    s8 rest = s8_from_parts(buffer, (isize)total);
    while (rest.len > 0) {
        s8_cut_result line_cut = s8_cut(rest, '\n');
        s8 line = line_cut.head;
        rest = line_cut.tail;
        if (line.len > 0 && line.data[line.len - 1] == '\r') line.len--;
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        i64 num = 0;
        if (s8_eq(kv.head, s8_lit("root"))) {
            root_matched = s8_eq(kv.tail, root_s);
        } else if (s8_eq(kv.head, s8_lit("metric")) && s8_parse_i64(kv.tail, &num)) {
            parsed.metric = clamp_int((int)num, 0, 3);
        } else if (s8_eq(kv.head, s8_lit("color_mode")) && s8_parse_i64(kv.tail, &num)) {
            parsed.color_mode = clamp_int((int)num, 0, 5);
        } else if (s8_eq(kv.head, s8_lit("hide_wrappers")) && s8_parse_i64(kv.tail, &num)) {
            parsed.hide_wrappers = num != 0;
        } else if (s8_eq(kv.head, s8_lit("hide_binaries")) && s8_parse_i64(kv.tail, &num)) {
            parsed.hide_binaries = num != 0;
        } else if (s8_eq(kv.head, s8_lit("hidden"))) {
            if (parsed.hidden_count < PROJECT_HIDDEN_MAX && valid_hidden_path(kv.tail)) {
                s8_copy_z(kv.tail, parsed.hidden_paths[parsed.hidden_count++], PROJECT_HIDDEN_PATH_MAX);
            }
        }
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
    u32 magic;
    u32 version;
    u32 record_count;
    u32 reserved;
} MetricsDiskHeader;

typedef struct {
    u64 dev;
    u64 ino;
    i64 mtime_sec;
    i64 mtime_nsec;
    u64 size;
    u32 lines;
    u32 code_lines;
    u32 statements;
    u8 is_binary;
    u8 import_count;
    u16 reserved;
} MetricsDiskFixed;

int project_store_save_metrics(const char *root, const ProjectMetricRecord *records, int record_count) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char destination_path[PATH_MAX];
    char file_name[40];
    if (!records || record_count < 0 || !canonical(root, canonical_root) ||
        !directory(state_directory, 1)) return 0;
    hashed_filename(canonical_root, "metrics-", ".bin", file_name, sizeof(file_name));
    if (!join_path(destination_path, state_directory, file_name)) return 0;

    usize total_bytes = sizeof(MetricsDiskHeader);
    for (int index = 0; index < record_count; ++index) {
        u8 imports = records[index].import_count;
        if (imports > PROJECT_FILE_IMPORTS_MAX) imports = PROJECT_FILE_IMPORTS_MAX;
        total_bytes += sizeof(MetricsDiskFixed) + (usize)imports * sizeof(u64);
        if (total_bytes > METRICS_DISK_MAX_BYTES) return 0;
    }

    char *buffer = (char *)malloc(total_bytes);
    if (!buffer) return 0;
    usize offset = 0;
    MetricsDiskHeader header = {
        .magic = METRICS_DISK_MAGIC,
        .version = METRICS_DISK_VERSION,
        .record_count = (u32)record_count,
        .reserved = 0,
    };
    MemoryCopy(buffer + offset, &header, sizeof header);
    offset += sizeof header;

    for (int index = 0; index < record_count; ++index) {
        const ProjectMetricRecord *record = &records[index];
        u8 imports = record->import_count;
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
        MemoryCopy(buffer + offset, &fixed, sizeof fixed);
        offset += sizeof fixed;
        if (imports > 0) {
            usize hash_bytes = (usize)imports * sizeof(u64);
            MemoryCopy(buffer + offset, record->import_hashes, hash_bytes);
            offset += hash_bytes;
        }
    }

    int ok = write_atomic_in_dir(state_directory, destination_path, ".metrics-XXXXXX", buffer, offset);
    free(buffer);
    return ok;
}

int project_store_load_metrics(const char *root, ProjectMetricRecord *records, int max_records) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[40];
    if (!records || max_records <= 0 || !canonical(root, canonical_root) ||
        !directory(state_directory, 0)) return 0;
    hashed_filename(canonical_root, "metrics-", ".bin", file_name, sizeof(file_name));
    if (!join_path(file_path, state_directory, file_name)) return 0;

    int file_descriptor = open(file_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file_descriptor < 0) return 0;
    struct stat file_stat;
    if (fstat(file_descriptor, &file_stat) != 0 || !S_ISREG(file_stat.st_mode) ||
        file_stat.st_uid != geteuid() || file_stat.st_size < (off_t)sizeof(MetricsDiskHeader) ||
        file_stat.st_size > METRICS_DISK_MAX_BYTES) {
        close(file_descriptor);
        return 0;
    }

    usize file_bytes = (usize)file_stat.st_size;
    char *buffer = (char *)malloc(file_bytes);
    if (!buffer) {
        close(file_descriptor);
        return 0;
    }
    usize total_read = 0;
    int read_ok = 1;
    while (total_read < file_bytes) {
        isize count = read(file_descriptor, buffer + total_read, file_bytes - total_read);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            read_ok = 0;
            break;
        }
        total_read += (usize)count;
    }
    close(file_descriptor);
    if (!read_ok || total_read != file_bytes) {
        free(buffer);
        return 0;
    }

    MetricsDiskHeader header;
    MemoryCopy(&header, buffer, sizeof header);
    if (header.magic != METRICS_DISK_MAGIC || header.version != METRICS_DISK_VERSION) {
        free(buffer);
        return 0;
    }

    usize offset = sizeof header;
    int loaded = 0;
    u32 expected = header.record_count;
    for (u32 index = 0; index < expected && loaded < max_records; ++index) {
        if (offset + sizeof(MetricsDiskFixed) > file_bytes) break;
        MetricsDiskFixed fixed;
        MemoryCopy(&fixed, buffer + offset, sizeof fixed);
        offset += sizeof fixed;
        u8 imports = fixed.import_count;
        if (imports > PROJECT_FILE_IMPORTS_MAX) break;
        usize hash_bytes = (usize)imports * sizeof(u64);
        if (offset + hash_bytes > file_bytes) break;

        ProjectMetricRecord *out = &records[loaded++];
        MemoryZero(out, sizeof *out);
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
            MemoryCopy(out->import_hashes, buffer + offset, hash_bytes);
            offset += hash_bytes;
        }
    }
    free(buffer);
    return loaded;
}

static int valid_git_revision(s8 revision) {
    if (revision.len < 7 || revision.len > 40) return 0;
    for (isize i = 0; i < revision.len; ++i) {
        u8 ch = revision.data[i];
        int is_hex = (ch >= '0' && ch <= '9') ||
                     (ch >= 'a' && ch <= 'f') ||
                     (ch >= 'A' && ch <= 'F');
        if (!is_hex) return 0;
    }
    return 1;
}

static void sanitize_single_line(s8 source, char *destination, usize capacity) {
    if (!destination || capacity == 0) return;
    usize out_index = 0;
    for (isize index = 0; index < source.len && out_index + 1 < capacity; ++index) {
        u8 byte = source.data[index];
        if (byte == '\r' || byte == '\n' || byte == '\t') {
            destination[out_index++] = ' ';
        } else if (byte >= 32 && byte != 127) {
            destination[out_index++] = (char)byte;
        }
    }
    while (out_index > 0 && destination[out_index - 1] == ' ') out_index--;
    destination[out_index] = '\0';
}

int project_store_save_decisions(const char *root, const ProjectDecisionStore *store) {
    enum { DECISION_STORE_BUFFER_BYTES = 65536 };
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char destination_path[PATH_MAX];
    char file_name[40];
    if (!store || !canonical(root, canonical_root) || !directory(state_directory, 1)) return 0;
    hashed_filename(canonical_root, "decisions-", ".conf", file_name, sizeof(file_name));
    if (!join_path(destination_path, state_directory, file_name)) return 0;

    char *output = (char *)malloc(DECISION_STORE_BUFFER_BYTES);
    if (!output) return 0;

    StrBuf sb = sb_from_buf(output, DECISION_STORE_BUFFER_BYTES);
    sb_cstr(&sb, "root=");
    sb_cstr(&sb, canonical_root);
    sb_cstr(&sb, "\nscope=");
    sb_s64(&sb, clamp_int(store->scope, 0, PROJECT_DECISION_SCOPE_COUNT - 1));
    sb_char(&sb, '\n');

    s8 ckpt = s8_from_cstr(store->checkpoint);
    if (valid_git_revision(ckpt)) {
        sb_cstr(&sb, "checkpoint=");
        sb_s8(&sb, ckpt);
        sb_char(&sb, '\n');
    }

    int entry_count = clamp_int(store->entry_count, 0, PROJECT_DECISION_TRIAGE_MAX);
    for (int index = 0; index < entry_count; ++index) {
        const ProjectDecisionTriageEntry *entry = &store->entries[index];
        if (!entry->fingerprint) continue;
        if (entry->status == PROJECT_DECISION_PENDING && !entry->note[0]) continue;
        unsigned status = entry->status <= PROJECT_DECISION_EXPLAIN ? entry->status : PROJECT_DECISION_PENDING;
        char clean_note[PROJECT_DECISION_NOTE_MAX];
        sanitize_single_line(s8_from_cstr(entry->note), clean_note, sizeof clean_note);
        sb_cstr(&sb, "entry=");
        sb_hex64(&sb, (u64)entry->fingerprint);
        sb_char(&sb, ' ');
        sb_u64(&sb, (u64)status);
        sb_char(&sb, ' ');
        sb_cstr(&sb, clean_note);
        sb_char(&sb, '\n');
    }

    int ok = write_atomic_in_dir(state_directory, destination_path, ".decisions-XXXXXX", output, (usize)sb.len);
    free(output);
    return ok;
}

int project_store_load_decisions(const char *root, ProjectDecisionStore *store) {
    enum { DECISION_STORE_BUFFER_BYTES = 65536 };
    if (!store) return 0;
    MemoryZero(store, sizeof *store);
    store->scope = PROJECT_DECISION_SCOPE_LAST_5;

    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[40];
    if (!canonical(root, canonical_root) || !directory(state_directory, 0)) return 0;
    hashed_filename(canonical_root, "decisions-", ".conf", file_name, sizeof(file_name));
    if (!join_path(file_path, state_directory, file_name)) return 0;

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
    usize total = 0;
    while (total + 1 < DECISION_STORE_BUFFER_BYTES) {
        isize count = read(file_descriptor, buffer + total, DECISION_STORE_BUFFER_BYTES - 1 - total);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        total += (usize)count;
    }
    close(file_descriptor);
    if (total == 0) {
        free(buffer);
        return 0;
    }
    buffer[total] = '\0';

    ProjectDecisionStore parsed;
    MemoryZero(&parsed, sizeof parsed);
    parsed.scope = PROJECT_DECISION_SCOPE_LAST_5;
    int root_matched = 0;
    s8 root_s = s8_from_cstr(canonical_root);
    s8 rest = s8_from_parts(buffer, (isize)total);
    while (rest.len > 0) {
        s8_cut_result line_cut = s8_cut(rest, '\n');
        s8 line = line_cut.head;
        rest = line_cut.tail;
        if (line.len > 0 && line.data[line.len - 1] == '\r') line.len--;
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        i64 num = 0;
        if (s8_eq(kv.head, s8_lit("root"))) {
            root_matched = s8_eq(kv.tail, root_s);
        } else if (s8_eq(kv.head, s8_lit("scope")) && s8_parse_i64(kv.tail, &num)) {
            parsed.scope = clamp_int((int)num, 0, PROJECT_DECISION_SCOPE_COUNT - 1);
        } else if (s8_eq(kv.head, s8_lit("checkpoint"))) {
            if (valid_git_revision(kv.tail)) {
                s8_copy_z(kv.tail, parsed.checkpoint, sizeof parsed.checkpoint);
            }
        } else if (s8_eq(kv.head, s8_lit("entry")) && parsed.entry_count < PROJECT_DECISION_TRIAGE_MAX) {
            s8_cut_result sp1 = s8_cut(kv.tail, ' ');
            u64 fingerprint = 0;
            if (sp1.ok && s8_parse_hex64(sp1.head, &fingerprint) && fingerprint != 0) {
                s8_cut_result sp2 = s8_cut(sp1.tail, ' ');
                i64 status_value = 0;
                if (s8_parse_i64(sp2.head, &status_value) &&
                    status_value >= PROJECT_DECISION_PENDING &&
                    status_value <= PROJECT_DECISION_EXPLAIN) {
                    ProjectDecisionTriageEntry *entry = &parsed.entries[parsed.entry_count++];
                    MemoryZero(entry, sizeof *entry);
                    entry->fingerprint = fingerprint;
                    entry->status = (u8)status_value;
                    sanitize_single_line(sp2.ok ? sp2.tail : s8_lit(""), entry->note, sizeof entry->note);
                }
            }
        }
    }
    free(buffer);
    if (!root_matched) return 0;
    parsed.loaded = 1;
    *store = parsed;
    return 1;
}

static const char *decision_category_token(u8 category) {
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
    if (!decision || !decision->fingerprint || !canonical(root, canonical_root)) return 0;
    if (!join_path(destination_path, canonical_root, ".managerc_contracts")) return 0;

    char *existing = NULL;
    usize existing_length = 0;
    int read_fd = open(destination_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (read_fd >= 0) {
        struct stat file_stat;
        if (fstat(read_fd, &file_stat) == 0 && S_ISREG(file_stat.st_mode) &&
            file_stat.st_size > 0 && file_stat.st_size < CONTRACTS_FILE_MAX_BYTES) {
            existing = (char *)malloc((usize)file_stat.st_size + 1);
            if (existing) {
                while (existing_length < (usize)file_stat.st_size) {
                    isize count = read(read_fd, existing + existing_length,
                                       (usize)file_stat.st_size - existing_length);
                    if (count < 0 && errno == EINTR) continue;
                    if (count <= 0) break;
                    existing_length += (usize)count;
                }
                existing[existing_length] = '\0';
            }
        }
        close(read_fd);
    }

    char fingerprint_tag[32];
    StrBuf tag_sb = sb_from_buf(fingerprint_tag, sizeof(fingerprint_tag));
    sb_cstr(&tag_sb, "lock ");
    sb_hex64(&tag_sb, (u64)decision->fingerprint);
    sb_char(&tag_sb, ' ');
    if (existing && s8_find(s8_from_parts(existing, (isize)existing_length), sb_s8_view(&tag_sb)) >= 0) {
        free(existing);
        return 1;
    }

    char clean_path[128];
    char clean_title[96];
    char clean_note[160];
    sanitize_single_line(s8_from_cstr(decision->path), clean_path, sizeof clean_path);
    sanitize_single_line(s8_from_cstr(decision->title), clean_title, sizeof clean_title);
    sanitize_single_line(s8_from_cstr(decision->note[0] ? decision->note : decision->detail),
                         clean_note, sizeof clean_note);

    static const char header[] =
        "# ManagerC locked architectural contracts\n"
        "# format: lock <fingerprint> <category> <path>:<line> | <title> | <rule>\n";
    char new_line[512];
    StrBuf lb = sb_from_buf(new_line, sizeof(new_line));
    sb_cstr(&lb, "lock ");
    sb_hex64(&lb, (u64)decision->fingerprint);
    sb_char(&lb, ' ');
    sb_cstr(&lb, decision_category_token(decision->category));
    sb_char(&lb, ' ');
    sb_cstr(&lb, clean_path[0] ? clean_path : ".");
    sb_char(&lb, ':');
    sb_u64(&lb, (u64)decision->line);
    sb_cstr(&lb, " | ");
    sb_cstr(&lb, clean_title[0] ? clean_title : "Locked decision");
    sb_cstr(&lb, " | ");
    sb_cstr(&lb, clean_note);
    sb_char(&lb, '\n');

    usize out_cap = (existing ? existing_length : (sizeof(header) - 1)) + (usize)lb.len + 4;
    char *combined = (char *)malloc(out_cap);
    if (!combined) {
        free(existing);
        return 0;
    }
    StrBuf cb = sb_from_buf(combined, out_cap);
    if (existing && existing_length > 0) {
        sb_s8(&cb, s8_from_parts(existing, (isize)existing_length));
        if (existing[existing_length - 1] != '\n') sb_char(&cb, '\n');
    } else {
        sb_cstr(&cb, header);
    }
    sb_s8(&cb, sb_s8_view(&lb));
    free(existing);

    int ok = write_atomic_in_dir(canonical_root, destination_path, ".managerc_contracts.XXXXXX",
                                 combined, (usize)cb.len);
    free(combined);
    return ok;
}

static void append_feedback_section(StrBuf *sb, const char *heading, const char *label,
                                    const char *fallback, u8 target_status,
                                    const ProjectDecision *decisions, int safe_count, int section_count) {
    if (section_count <= 0) return;
    sb_cstr(sb, "\n## ");
    sb_cstr(sb, heading);
    sb_cstr(sb, " (");
    sb_s64(sb, section_count);
    sb_cstr(sb, ")\n");
    int number = 0;
    for (int index = 0; index < safe_count; ++index) {
        const ProjectDecision *item = &decisions[index];
        if (item->status != target_status) continue;
        number++;
        char clean_note[PROJECT_DECISION_NOTE_MAX];
        sanitize_single_line(s8_from_cstr(item->note), clean_note, sizeof clean_note);
        sb_s64(sb, number);
        sb_cstr(sb, ". [");
        sb_cstr(sb, decision_category_token(item->category));
        sb_cstr(sb, "] `");
        sb_cstr(sb, item->path);
        sb_char(sb, ':');
        sb_u64(sb, (u64)item->line);
        sb_cstr(sb, "` -- ");
        sb_cstr(sb, item->title);
        sb_cstr(sb, "\n   Detail: `");
        sb_cstr(sb, item->detail[0] ? item->detail : "-");
        sb_cstr(sb, "`\n   ");
        sb_cstr(sb, label);
        sb_cstr(sb, ": ");
        sb_cstr(sb, clean_note[0] ? clean_note : fallback);
        sb_char(sb, '\n');
    }
}

int project_store_save_redirects(const char *root, const ProjectDecision *decisions, int count) {
    enum { REDIRECTS_BUFFER_BYTES = 65536 };
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char destination_path[PATH_MAX];
    char file_name[44];
    if (!canonical(root, canonical_root) || !directory(state_directory, 1)) return 0;
    hashed_filename(canonical_root, "redirects-", ".md", file_name, sizeof(file_name));
    if (!join_path(destination_path, state_directory, file_name)) return 0;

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
    StrBuf sb = sb_from_buf(output, REDIRECTS_BUFFER_BYTES);
    sb_cstr(&sb, "# ManagerC Agent Feedback (");
    sb_cstr(&sb, canonical_root);
    sb_cstr(&sb, ")\n");

    append_feedback_section(&sb, "Redirects", "Directive",
                            "Reconsider or revise this decision",
                            PROJECT_DECISION_REJECTED, decisions, safe_count, redirect_count);
    append_feedback_section(&sb, "Explain", "Question",
                            "Explain why this was chosen and what alternatives were considered",
                            PROJECT_DECISION_EXPLAIN, decisions, safe_count, explain_count);

    int ok = write_atomic_in_dir(state_directory, destination_path, ".redirects-XXXXXX",
                                 output, (usize)sb.len);
    free(output);
    return ok;
}

int project_store_read_redirects(const char *root, char *buffer, usize capacity, usize *out_length) {
    char canonical_root[1024];
    char state_directory[PATH_MAX];
    char file_path[PATH_MAX];
    char file_name[44];
    if (!canonical(root, canonical_root) || !directory(state_directory, 0)) return 0;
    hashed_filename(canonical_root, "redirects-", ".md", file_name, sizeof(file_name));
    if (!join_path(file_path, state_directory, file_name)) return 0;
    return read_small_text_file(file_path, buffer, capacity, out_length);
}

int project_store_read_contracts(const char *root, char *buffer, usize capacity, usize *out_length) {
    char canonical_root[1024];
    char file_path[PATH_MAX];
    if (!canonical(root, canonical_root)) return 0;
    if (!join_path(file_path, canonical_root, ".managerc_contracts")) return 0;
    return read_small_text_file(file_path, buffer, capacity, out_length);
}
