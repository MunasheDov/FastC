#include "instance.h"

enum {
    INSTANCE_HEADER_SIZE = 16,
    INSTANCE_MAGIC       = 0x46434950u, /* "FCIP" */
    INSTANCE_VERSION     = 1u,
};

static void instance_put_u16(u8 *dst, u16 value) {
    dst[0] = (u8)(value & 0xFFu);
    dst[1] = (u8)((value >> 8) & 0xFFu);
}

static void instance_put_u32(u8 *dst, u32 value) {
    dst[0] = (u8)(value & 0xFFu);
    dst[1] = (u8)((value >> 8) & 0xFFu);
    dst[2] = (u8)((value >> 16) & 0xFFu);
    dst[3] = (u8)((value >> 24) & 0xFFu);
}

static u16 instance_get_u16(const u8 *src) {
    return (u16)((u16)src[0] | ((u16)src[1] << 8));
}

static u32 instance_get_u32(const u8 *src) {
    return (u32)src[0] | ((u32)src[1] << 8) | ((u32)src[2] << 16) | ((u32)src[3] << 24);
}

usize instance_encode(u8 *dst, usize cap, const char *dir,
                      const char *const *paths, u32 count) {
    if (count > (u32)INSTANCE_MAX_PATHS) return 0;
    const char *dir_str = dir ? dir : "";
    usize dir_len = (usize)cstr_len(dir_str);
    if (dir_len >= OS_PATH_MAX) return 0;
    usize total = INSTANCE_HEADER_SIZE + dir_len + 1;
    for (u32 i = 0; i < count; ++i) {
        if (!paths || !paths[i] || !paths[i][0]) return 0;
        usize path_len = (usize)cstr_len(paths[i]);
        if (path_len >= OS_PATH_MAX || path_len > (usize)OS_INSTANCE_MSG_MAX - total - 1) return 0;
        total += path_len + 1;
        if (total > (usize)OS_INSTANCE_MSG_MAX) return 0;
    }
    if (total > (usize)OS_INSTANCE_MSG_MAX) return 0;
    if (!dst) return total;
    if (cap < total) return 0;
    MemoryZero(dst, INSTANCE_HEADER_SIZE);
    instance_put_u32(dst, INSTANCE_MAGIC);
    instance_put_u16(dst + 4, INSTANCE_VERSION);
    instance_put_u16(dst + 6, 0u);
    instance_put_u32(dst + 8, count);
    instance_put_u32(dst + 12, 0u);
    usize pos = INSTANCE_HEADER_SIZE;
    MemoryCopy(dst + pos, dir_str, dir_len + 1);
    pos += dir_len + 1;
    for (u32 i = 0; i < count; ++i) {
        usize path_len = (usize)cstr_len(paths[i]);
        MemoryCopy(dst + pos, paths[i], path_len + 1);
        pos += path_len + 1;
    }
    return total;
}

b32 instance_decode(const char *msg, usize len, InstanceRequest *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    if (!msg || len < INSTANCE_HEADER_SIZE || len > (usize)OS_INSTANCE_MSG_MAX) return 0;
    const u8 *raw = (const u8 *)msg;
    if (instance_get_u32(raw) != INSTANCE_MAGIC) return 0;
    if (instance_get_u16(raw + 4) != INSTANCE_VERSION) return 0;
    if (instance_get_u16(raw + 6) != 0u || instance_get_u32(raw + 12) != 0u) return 0;
    u32 count = instance_get_u32(raw + 8);
    if (count > (u32)INSTANCE_MAX_PATHS) return 0;
    usize pos = INSTANCE_HEADER_SIZE;
    usize start = pos;
    while (pos < len && msg[pos] != '\0') pos++;
    if (pos >= len) return 0;
    if (pos - start >= OS_PATH_MAX) return 0;
    out->dir = msg + start;
    pos++;
    for (u32 i = 0; i < count; ++i) {
        start = pos;
        while (pos < len && msg[pos] != '\0') pos++;
        if (pos >= len) return 0;
        if (pos == start || pos - start >= OS_PATH_MAX) return 0;
        out->paths[out->path_count++] = msg + start;
        pos++;
    }
    if (pos != len) return 0;
    return 1;
}
