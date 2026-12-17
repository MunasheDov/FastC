#ifndef FASTC_TREEMAP_H
#define FASTC_TREEMAP_H

/* Pure, allocation-free, strictly iterative squarified treemap library.
 *
 * Flat contract (treemap_layout / treemap_layout_aspect):
 *   - Input:  stable IDs + nonnegative weights (+ optional container aspect w/h).
 *   - Output: ID + normalized [0, 1] x [0, 1] rectangles with exact area
 *     proportionality (rect.w * rect.h == weight / total_weight).
 *   - Invalid weights (<= 0, NaN, Inf) are omitted.
 *   - Zero total weight produces 0 rectangles.
 *   - Ties in weight break deterministically by ascending ID.
 *   - Zero recursion: sorting uses iterative heapsort; layout uses an
 *     iterative Bruls-Huizing-van Wijk squarified strip loop.
 *
 * Hierarchical contract (treemap_layout_tree):
 *   - Pure, reentrant, iterative two-pass layout over a parent/child-linked
 *     flat node array with caller-provided bounded scratch buffers (no static
 *     mutable state, no recursion).
 *   - Output tiles are ordered parent-before-child (painter's order).
 */

#include "base.h"

#define TREEMAP_MAX_DEPTH 32

typedef struct {
    U64 id;
    F64 weight;
} TreemapItem;

typedef struct {
    U64 id;
    F32 x, y, w, h; /* normalized [0, 1] x [0, 1] */
} TreemapRect;

typedef struct {
    U64 id;
    S32 parent;       /* -1 for root */
    S32 first_child;  /* -1 if none */
    S32 next_sibling; /* -1 if none */
    B32 is_dir;
    F64 self_weight;
} TreemapNode;

typedef struct {
    U64 id;
    S32 node_index;
    S32 depth;
    B32 is_dir;
    F64 weight;
    F32 x, y, w, h;
    F32 header_h;
} TreemapTile;

typedef struct {
    F32 header_h;
    F32 inset;
    F32 min_size;
    S32 max_depth;
    B32 flat_files;   /* 1 = omit directory wrappers and lay out all visible files flat */
    const U8 *hidden; /* optional array[node_count]; nonzero hides node and its subtree */
} TreemapConfig;

typedef struct {
    S32 node_index;
    S32 depth;
    F32 x, y, w, h;
} TreemapWorkFrame;

typedef struct {
    F64 *agg_weights;       /* capacity >= node_count */
    S32 *visit_order;       /* capacity >= node_count */
    S32 *order_scratch;     /* capacity >= node_count */
    TreemapItem *items;     /* capacity >= node_count */
    TreemapRect *rects;     /* capacity >= node_count */
    TreemapWorkFrame *work; /* capacity >= work_cap */
    S32 work_cap;
} TreemapTreeScratch;

static inline B32 treemap__valid_weight(F64 w) {
    /* Reject <= 0, NaN (w != w), and Inf (w - w != 0). */
    return (w > 0.0) && (w == w) && ((w - w) == 0.0);
}

/* Returns true if item a should sort BEFORE item b (descending weight, ascending id). */
static inline B32 treemap__before(const TreemapItem *items, S32 a, S32 b) {
    F64 wa = items[a].weight;
    F64 wb = items[b].weight;
    if (wa != wb) return wa > wb;
    return items[a].id < items[b].id;
}

/* Iterative heapsort producing descending-weight, ascending-id order in idx[0..n-1]. */
static inline void treemap__sort_indices(const TreemapItem *items, S32 *idx, S32 n) {
    for (S32 start = (n / 2) - 1; start >= 0; --start) {
        S32 root = start;
        for (;;) {
            S32 child = root * 2 + 1;
            if (child >= n) break;
            if (child + 1 < n && treemap__before(items, idx[child], idx[child + 1]))
                child++;
            if (treemap__before(items, idx[root], idx[child])) {
                S32 tmp = idx[root]; idx[root] = idx[child]; idx[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
    for (S32 end = n - 1; end > 0; --end) {
        S32 tmp = idx[0]; idx[0] = idx[end]; idx[end] = tmp;
        S32 root = 0;
        for (;;) {
            S32 child = root * 2 + 1;
            if (child >= end) break;
            if (child + 1 < end && treemap__before(items, idx[child], idx[child + 1]))
                child++;
            if (treemap__before(items, idx[root], idx[child])) {
                S32 t = idx[root]; idx[root] = idx[child]; idx[child] = t;
                root = child;
            } else {
                break;
            }
        }
    }
}

static inline F64 treemap__worst_aspect(F64 row_sum, F64 row_max, F64 row_min,
                                        F64 rem_weight, F64 short_side, F64 long_side) {
    if (!(row_sum > 0.0) || !(rem_weight > 0.0) || !(short_side > 0.0) || !(long_side > 0.0))
        return 1e300;
    F64 thickness = (row_sum / rem_weight) * long_side;
    if (!(thickness > 0.0)) return 1e300;
    F64 len_max = (row_max / row_sum) * short_side;
    F64 len_min = (row_min / row_sum) * short_side;
    if (!(len_min > 0.0)) return 1e300;
    F64 r1 = len_max / thickness;
    F64 r2 = thickness / len_min;
    if (r1 < 1.0) r1 = 1.0 / r1;
    if (r2 < 1.0) r2 = 1.0 / r2;
    return r1 > r2 ? r1 : r2;
}

static inline S32 treemap_layout_aspect(const TreemapItem *items, S32 count, F64 aspect,
                                        TreemapRect *out, S32 *scratch_order) {
    if (!items || !out || !scratch_order || count <= 0) return 0;
    if (!treemap__valid_weight(aspect)) aspect = 1.0;

    S32 valid = 0;
    F64 total = 0.0;
    for (S32 i = 0; i < count; ++i) {
        if (treemap__valid_weight(items[i].weight)) {
            scratch_order[valid++] = i;
            total += items[i].weight;
        }
    }
    if (valid == 0 || !treemap__valid_weight(total)) return 0;

    treemap__sort_indices(items, scratch_order, valid);

    /* Lay out in [0, aspect] x [0, 1] so aspect ratios match screen pixels,
     * then normalize x and w back to [0, 1]. */
    F64 inv_aspect = 1.0 / aspect;
    F64 rx = 0.0, ry = 0.0, rw = aspect, rh = 1.0;
    F64 rem_weight = total;
    S32 out_count = 0;
    S32 pos = 0;

    while (pos < valid && rem_weight > 0.0) {
        B32 vertical_strip = (rw >= rh);
        F64 short_side = vertical_strip ? rh : rw;
        F64 long_side  = vertical_strip ? rw : rh;

        F64 row_max = items[scratch_order[pos]].weight;
        F64 row_min = row_max;
        F64 row_sum = row_max;
        F64 best_worst = treemap__worst_aspect(row_sum, row_max, row_min,
                                               rem_weight, short_side, long_side);
        S32 end = pos + 1;
        while (end < valid) {
            F64 w_next = items[scratch_order[end]].weight;
            F64 next_sum = row_sum + w_next;
            F64 next_worst = treemap__worst_aspect(next_sum, row_max, w_next,
                                                   rem_weight, short_side, long_side);
            if (next_worst <= best_worst) {
                row_sum = next_sum;
                row_min = w_next;
                best_worst = next_worst;
                end++;
            } else {
                break;
            }
        }

        B32 last_strip = (end == valid);
        F64 strip_thick = last_strip ? long_side : (row_sum / rem_weight) * long_side;
        if (strip_thick > long_side) strip_thick = long_side;
        if (strip_thick < 0.0) strip_thick = 0.0;

        F64 cursor = 0.0;
        for (S32 i = pos; i < end; ++i) {
            const TreemapItem *it = &items[scratch_order[i]];
            B32 last_in_row = (i == end - 1);
            F64 span = last_in_row ? (short_side - cursor) : (it->weight / row_sum) * short_side;
            if (span < 0.0) span = 0.0;
            if (cursor + span > short_side) span = short_side - cursor;

            TreemapRect *r = &out[out_count++];
            r->id = it->id;
            if (vertical_strip) {
                r->x = (F32)(rx * inv_aspect);
                r->y = (F32)(ry + cursor);
                r->w = (F32)(strip_thick * inv_aspect);
                r->h = (F32)span;
            } else {
                r->x = (F32)((rx + cursor) * inv_aspect);
                r->y = (F32)ry;
                r->w = (F32)(span * inv_aspect);
                r->h = (F32)strip_thick;
            }
            cursor += span;
        }

        if (vertical_strip) {
            rx += strip_thick;
            rw = rw > strip_thick ? rw - strip_thick : 0.0;
        } else {
            ry += strip_thick;
            rh = rh > strip_thick ? rh - strip_thick : 0.0;
        }
        rem_weight -= row_sum;
        pos = end;
    }
    return out_count;
}

static inline S32 treemap_layout(const TreemapItem *items, S32 count,
                                 TreemapRect *out, S32 *scratch_order) {
    return treemap_layout_aspect(items, count, 1.0, out, scratch_order);
}

static inline S32 treemap_layout_tree(const TreemapNode *nodes, S32 node_count, S32 root_index,
                                      F32 x, F32 y, F32 w, F32 h, TreemapConfig cfg,
                                      TreemapTile *out, S32 out_cap,
                                      TreemapTreeScratch *scratch) {
    if (!nodes || !out || !scratch || node_count <= 0 || out_cap <= 0) return 0;
    if (!scratch->agg_weights || !scratch->visit_order || !scratch->order_scratch ||
        !scratch->items || !scratch->rects || !scratch->work || scratch->work_cap <= 0)
        return 0;
    if (root_index < 0 || root_index >= node_count) return 0;
    if (!(w > 0.0f && h > 0.0f)) return 0;

    S32 max_depth = cfg.max_depth;
    if (max_depth <= 0) max_depth = TREEMAP_MAX_DEPTH;
    if (max_depth > TREEMAP_MAX_DEPTH) max_depth = TREEMAP_MAX_DEPTH;
    F32 inset = cfg.inset > 0.0f ? cfg.inset : 0.0f;
    F32 header_h = cfg.header_h > 0.0f ? cfg.header_h : 0.0f;
    F32 min_size = cfg.min_size > 0.0f ? cfg.min_size : 4.0f;

    /* Pass 1: iterative BFS preorder walk + reverse bottom-up aggregation. */
    if (cfg.hidden && cfg.hidden[root_index]) return 0;
    S32 *visit = scratch->visit_order;
    F64 *agg = scratch->agg_weights;
    for (S32 i = 0; i < node_count; ++i) agg[i] = 0.0;

    S32 head = 0, tail = 0;
    visit[tail++] = root_index;
    while (head < tail) {
        S32 u = visit[head++];
        const TreemapNode *un = &nodes[u];
        agg[u] = (!un->is_dir && treemap__valid_weight(un->self_weight)) ? un->self_weight : 0.0;
        for (S32 c = un->first_child; c >= 0 && c < node_count; c = nodes[c].next_sibling) {
            if (cfg.hidden && cfg.hidden[c]) continue;
            if (tail < node_count) visit[tail++] = c;
        }
    }
    for (S32 i = tail - 1; i > 0; --i) {
        S32 u = visit[i];
        S32 p = nodes[u].parent;
        if (p >= 0 && p < node_count) agg[p] += agg[u];
    }

    if (!treemap__valid_weight(agg[root_index])) return 0;

    /* Flat mode: lay out all visible non-dir files directly with zero wrapper chrome. */
    if (cfg.flat_files) {
        S32 file_count = 0;
        for (S32 i = 0; i < tail; ++i) {
            S32 u = visit[i];
            if (!nodes[u].is_dir && treemap__valid_weight(agg[u]) && file_count < node_count) {
                scratch->items[file_count].id = (U64)(U32)u;
                scratch->items[file_count].weight = agg[u];
                file_count++;
            }
        }
        if (file_count == 0) return 0;
        F64 aspect = (h > 0.0f) ? ((F64)w / (F64)h) : 1.0;
        S32 laid = treemap_layout_aspect(scratch->items, file_count, aspect,
                                         scratch->rects, scratch->order_scratch);
        S32 out_count = 0;
        for (S32 i = 0; i < laid && out_count < out_cap; ++i) {
            S32 ci = (S32)(U32)scratch->rects[i].id;
            F32 tx = x + scratch->rects[i].x * w;
            F32 ty = y + scratch->rects[i].y * h;
            F32 tw = scratch->rects[i].w * w;
            F32 th = scratch->rects[i].h * h;
            if (tw < 1.0f || th < 1.0f) continue;
            out[out_count++] = (TreemapTile){
                .id = nodes[ci].id,
                .node_index = ci,
                .depth = 1,
                .is_dir = 0,
                .weight = agg[ci],
                .x = tx, .y = ty, .w = tw, .h = th,
                .header_h = 0.0f,
            };
        }
        return out_count;
    }

    /* Pass 2: iterative top-down layout using explicit bounded work stack. */
    TreemapWorkFrame *work = scratch->work;
    S32 work_cap = scratch->work_cap;
    S32 sp = 0;
    S32 out_count = 0;

    if (!nodes[root_index].is_dir) {
        out[0] = (TreemapTile){
            .id = nodes[root_index].id,
            .node_index = root_index,
            .depth = 0,
            .is_dir = 0,
            .weight = agg[root_index],
            .x = x, .y = y, .w = w, .h = h,
            .header_h = 0.0f,
        };
        return 1;
    }

    work[sp++] = (TreemapWorkFrame){ root_index, 0, x, y, w, h };

    while (sp > 0 && out_count < out_cap) {
        TreemapWorkFrame frame = work[--sp];
        const TreemapNode *dir = &nodes[frame.node_index];

        S32 child_count = 0;
        for (S32 c = dir->first_child; c >= 0 && c < node_count; c = nodes[c].next_sibling) {
            if (treemap__valid_weight(agg[c]) && child_count < node_count) {
                scratch->items[child_count].id = (U64)(U32)c;
                scratch->items[child_count].weight = agg[c];
                child_count++;
            }
        }
        if (child_count == 0) continue;

        F64 aspect = (frame.h > 0.0f) ? ((F64)frame.w / (F64)frame.h) : 1.0;
        S32 laid = treemap_layout_aspect(scratch->items, child_count, aspect,
                                         scratch->rects, scratch->order_scratch);
        S32 push_start = out_count;
        for (S32 i = 0; i < laid && out_count < out_cap; ++i) {
            S32 ci = (S32)(U32)scratch->rects[i].id;
            const TreemapNode *cn = &nodes[ci];
            F32 tx = frame.x + scratch->rects[i].x * frame.w;
            F32 ty = frame.y + scratch->rects[i].y * frame.h;
            F32 tw = scratch->rects[i].w * frame.w;
            F32 th = scratch->rects[i].h * frame.h;
            if (tw < 1.0f || th < 1.0f) continue;

            F32 dir_hdr = 0.0f;
            if (cn->is_dir && frame.depth + 1 < max_depth &&
                th >= header_h + min_size + inset * 2.0f &&
                tw >= min_size + inset * 2.0f) {
                dir_hdr = header_h;
            }
            out[out_count++] = (TreemapTile){
                .id = cn->id,
                .node_index = ci,
                .depth = frame.depth + 1,
                .is_dir = cn->is_dir,
                .weight = agg[ci],
                .x = tx, .y = ty, .w = tw, .h = th,
                .header_h = dir_hdr,
            };
        }

        for (S32 i = out_count - 1; i >= push_start; --i) {
            const TreemapTile *t = &out[i];
            if (!t->is_dir || t->depth >= max_depth) continue;
            F32 ix = t->x + inset;
            F32 iy = t->y + t->header_h + inset;
            F32 iw = t->w - inset * 2.0f;
            F32 ih = t->h - t->header_h - inset * 2.0f;
            if (iw >= min_size && ih >= min_size && sp < work_cap) {
                work[sp++] = (TreemapWorkFrame){ t->node_index, t->depth, ix, iy, iw, ih };
            }
        }
    }
    return out_count;
}

S32 fastc_treemap_layout_tree(const TreemapNode *nodes, S32 node_count, S32 root_index,
                              F32 x, F32 y, F32 width, F32 height, TreemapConfig config,
                              TreemapTile *out_tiles, S32 out_capacity,
                              TreemapTreeScratch *scratch);

#endif /* FASTC_TREEMAP_H */
