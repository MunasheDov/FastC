#ifndef MANAGERC_DOC_CACHE_H
#define MANAGERC_DOC_CACHE_H

#include "fastc_text.h"

/* 4-slot LRU multi-document & multi-diff cache in Guest module memory.
 * Enables genuinely independent side-by-side Source and Git Diff panes/tabs
 * without bloating ProjectView's 256-slot Host shared-memory pool. */

enum {
    DOC_CACHE_SLOTS = 4,
    DIFF_CACHE_SLOTS = 4,
};

typedef struct {
    i32 valid;
    u32 lru_tick;
    u64 source_revision;
    u64 root_hash;
    u32 length;
    char path[256];
    char text[PROJECT_SOURCE_MAX + 1];
} DocCacheSlot;

typedef struct {
    i32 valid;
    u32 lru_tick;
    u64 diff_revision;
    u64 root_hash;
    u32 length;
    i32 truncated;
    char target[256];
    char text[PROJECT_DIFF_MAX + 1];
} DiffCacheSlot;

static DocCacheSlot g_doc_cache[DOC_CACHE_SLOTS];
static DiffCacheSlot g_diff_cache[DIFF_CACHE_SLOTS];
static u32 g_doc_cache_clock;
static u64 g_doc_cache_root_hash;
static char g_doc_inflight_path[256];
static u64 g_doc_inflight_rev;
static char g_diff_inflight_target[256];
static u64 g_diff_inflight_rev;

static void doc_cache_sync_from_view(const ProjectView *v) {
    if (!v) return;
    u64 rh = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    if (g_doc_cache_root_hash != 0 && g_doc_cache_root_hash != rh) {
        fastc_mem_zero(g_doc_cache, sizeof g_doc_cache);
        fastc_mem_zero(g_diff_cache, sizeof g_diff_cache);
        g_doc_inflight_path[0] = '\0';
        g_diff_inflight_target[0] = '\0';
    }
    g_doc_cache_root_hash = rh;

    if (v->selected[0] && v->source_revision > 0) {
        int slot = -1;
        for (int i = 0; i < DOC_CACHE_SLOTS; ++i) {
            if (g_doc_cache[i].valid && cstr_match(g_doc_cache[i].path, v->selected)) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            u32 best_lru = 0xffffffffu;
            slot = 0;
            for (int i = 0; i < DOC_CACHE_SLOTS; ++i) {
                if (!g_doc_cache[i].valid) {
                    slot = i;
                    break;
                }
                if (g_doc_cache[i].lru_tick < best_lru) {
                    best_lru = g_doc_cache[i].lru_tick;
                    slot = i;
                }
            }
        }
        DocCacheSlot *s = &g_doc_cache[slot];
        if (!s->valid || s->source_revision != v->source_revision || !cstr_match(s->path, v->selected)) {
            u32 len = (u32)Min((usize)v->length, (usize)PROJECT_SOURCE_MAX);
            s->valid = 1;
            s->source_revision = v->source_revision;
            s->root_hash = rh;
            s->length = len;
            cstr_fmt(s->path, sizeof s->path, "%s", v->selected);
            if (len > 0) {
                s->text[0] = v->source[0];
                s->text[len - 1] = v->source[len - 1];
                fastc_mem_copy(s->text, v->source, len);
            }
            s->text[len] = '\0';
        }
        s->lru_tick = ++g_doc_cache_clock;
        if (cstr_match(g_doc_inflight_path, v->selected)) {
            g_doc_inflight_path[0] = '\0';
        }
    }

    if (v->diff_revision > 0 && !v->diff_scanning) {
        const char *tgt = v->diff_target;
        int slot = -1;
        for (int i = 0; i < DIFF_CACHE_SLOTS; ++i) {
            if (g_diff_cache[i].valid && cstr_match(g_diff_cache[i].target, tgt)) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            u32 best_lru = 0xffffffffu;
            slot = 0;
            for (int i = 0; i < DIFF_CACHE_SLOTS; ++i) {
                if (!g_diff_cache[i].valid) {
                    slot = i;
                    break;
                }
                if (g_diff_cache[i].lru_tick < best_lru) {
                    best_lru = g_diff_cache[i].lru_tick;
                    slot = i;
                }
            }
        }
        DiffCacheSlot *d = &g_diff_cache[slot];
        if (!d->valid || d->diff_revision != v->diff_revision || !cstr_match(d->target, tgt)) {
            u32 len = (u32)Min((usize)v->diff_length, (usize)PROJECT_DIFF_MAX);
            d->valid = 1;
            d->diff_revision = v->diff_revision;
            d->root_hash = rh;
            d->length = len;
            d->truncated = v->diff_truncated;
            cstr_fmt(d->target, sizeof d->target, "%s", tgt);
            if (len > 0) {
                d->text[0] = v->diff_text[0];
                d->text[len - 1] = v->diff_text[len - 1];
                fastc_mem_copy(d->text, v->diff_text, len);
            }
            d->text[len] = '\0';
        }
        d->lru_tick = ++g_doc_cache_clock;
        if (cstr_match(g_diff_inflight_target, tgt)) {
            g_diff_inflight_target[0] = '\0';
        }
    }
}

static const DocCacheSlot *doc_cache_find(const char *path) {
    if (!path || !path[0]) return NULL;
    for (int i = 0; i < DOC_CACHE_SLOTS; ++i) {
        if (g_doc_cache[i].valid && cstr_match(g_doc_cache[i].path, path)) {
            g_doc_cache[i].lru_tick = ++g_doc_cache_clock;
            return &g_doc_cache[i];
        }
    }
    return NULL;
}

static const DiffCacheSlot *diff_cache_find(const char *target) {
    const char *tgt = target ? target : "";
    for (int i = 0; i < DIFF_CACHE_SLOTS; ++i) {
        if (g_diff_cache[i].valid && cstr_match(g_diff_cache[i].target, tgt)) {
            g_diff_cache[i].lru_tick = ++g_doc_cache_clock;
            return &g_diff_cache[i];
        }
    }
    return NULL;
}

/* Request missing cached doc at most once per revision to avoid per-frame spam. */
static void doc_cache_request_if_missing(const ProjectAPI *api, const char *path) {
    if (!api || !api->view || !api->request || !path || !path[0]) return;
    if (cstr_match(api->view->selected, path)) return;
    if (cstr_match(g_doc_inflight_path, path) && g_doc_inflight_rev == api->view->source_revision) return;
    cstr_fmt(g_doc_inflight_path, sizeof g_doc_inflight_path, "%s", path);
    g_doc_inflight_rev = api->view->source_revision;
    send_path(api, "select ", str8_cstring(path));
}

static void diff_cache_request_if_missing(const ProjectAPI *api, const char *target) {
    if (!api || !api->view || !api->request) return;
    const char *tgt = target ? target : "";
    if (!api->view->git_available || api->view->diff_scanning) return;
    if (cstr_match(api->view->diff_target, tgt)) return;
    if (cstr_match(g_diff_inflight_target, tgt) && g_diff_inflight_rev == api->view->diff_revision) return;
    cstr_fmt(g_diff_inflight_target, sizeof g_diff_inflight_target, "%s", tgt);
    g_diff_inflight_rev = api->view->diff_revision;
    if (tgt[0]) send_path(api, "diff ", str8_cstring(tgt));
    else api->request("diff");
}

#endif /* MANAGERC_DOC_CACHE_H */
