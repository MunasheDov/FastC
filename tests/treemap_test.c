#include "os.h"
#include "treemap.h"
#include "oklab.h"
#include <assert.h>
#include <math.h>

static int approx(f64 a, f64 b, f64 eps) {
    return fabs(a - b) <= eps;
}

static void check_non_overlapping_unit(const TreemapRect *r, i32 n) {
    f64 area = 0.0;
    for (i32 i = 0; i < n; ++i) {
        assert(r[i].x >= -1e-5f && r[i].y >= -1e-5f);
        assert(r[i].w > 0.0f && r[i].h > 0.0f);
        assert(r[i].x + r[i].w <= 1.0001f);
        assert(r[i].y + r[i].h <= 1.0001f);
        area += (f64)r[i].w * (f64)r[i].h;
        for (i32 j = i + 1; j < n; ++j) {
            f32 ox = Min(r[i].x + r[i].w, r[j].x + r[j].w) - Max(r[i].x, r[j].x);
            f32 oy = Min(r[i].y + r[i].h, r[j].y + r[j].h) - Max(r[i].y, r[j].y);
            assert(ox <= 1e-4f || oy <= 1e-4f);
        }
    }
    assert(approx(area, 1.0, 1e-3));
}

int main(void) {
    /* 1. Classic Bruls-Huizing-van Wijk example: 6, 6, 4, 3, 2, 2, 1 (total 24). */
    {
        TreemapItem items[] = {
            {7, 1.0}, {1, 6.0}, {5, 2.0}, {3, 4.0}, {2, 6.0}, {6, 2.0}, {4, 3.0}
        };
        TreemapRect out[7];
        i32 scratch[7];
        i32 n = treemap_layout_aspect(items, 7, 6.0 / 4.0, out, scratch);
        assert(n == 7);
        check_non_overlapping_unit(out, n);
        /* Ties broken by ascending ID: id 1 before id 2; id 5 before id 6. */
        assert(out[0].id == 1 && out[1].id == 2);
        assert(out[2].id == 3 && out[3].id == 4);
        assert(out[4].id == 5 && out[5].id == 6 && out[6].id == 7);
        /* Area proportionality check for every item. */
        f64 weights[8] = {0, 6, 6, 4, 3, 2, 2, 1};
        for (i32 i = 0; i < n; ++i) {
            f64 expected = weights[out[i].id] / 24.0;
            f64 got = (f64)out[i].w * (f64)out[i].h;
            assert(approx(got, expected, 1e-4));
        }
    }

    /* 2. Invalid weights (0, negative, NaN, Inf) filtered cleanly; zero total -> 0. */
    {
        TreemapItem bad[] = {
            {1, 0.0}, {2, -5.0}, {3, NAN}, {4, INFINITY}, {5, -INFINITY}
        };
        TreemapRect out[5];
        i32 scratch[5];
        assert(treemap_layout(bad, 5, out, scratch) == 0);

        TreemapItem mixed[] = {
            {10, 0.0}, {20, -1.0}, {30, 3.0}, {40, NAN}, {50, 1.0}, {60, INFINITY}
        };
        i32 n = treemap_layout(mixed, 6, out, scratch);
        assert(n == 2);
        assert(out[0].id == 30 && out[1].id == 50);
        assert(approx((f64)out[0].w * (f64)out[0].h, 0.75, 1e-4));
        assert(approx((f64)out[1].w * (f64)out[1].h, 0.25, 1e-4));
    }

    /* 3. Iterative hierarchical tree layout + bottom-up weight aggregation. */
    {
        /* Tree:
         * 0: root (dir)
         *   1: host (dir) -> children: 3 (100), 4 (50)
         *   2: apps (dir) -> children: 5 (50)
         *   6: README.md (file, 25)
         */
        TreemapNode nodes[7] = {
            {.id = 100, .parent = -1, .first_child = 1,  .next_sibling = -1, .is_dir = 1, .self_weight = 0},
            {.id = 101, .parent = 0,  .first_child = 3,  .next_sibling = 2,  .is_dir = 1, .self_weight = 0},
            {.id = 102, .parent = 0,  .first_child = 5,  .next_sibling = 6,  .is_dir = 1, .self_weight = 0},
            {.id = 103, .parent = 1,  .first_child = -1, .next_sibling = 4,  .is_dir = 0, .self_weight = 100},
            {.id = 104, .parent = 1,  .first_child = -1, .next_sibling = -1, .is_dir = 0, .self_weight = 50},
            {.id = 105, .parent = 2,  .first_child = -1, .next_sibling = -1, .is_dir = 0, .self_weight = 50},
            {.id = 106, .parent = 0,  .first_child = -1, .next_sibling = -1, .is_dir = 0, .self_weight = 25},
        };
        f64 agg[7];
        i32 visit[7], ord[7];
        TreemapItem items[7];
        TreemapRect rects[7];
        TreemapWorkFrame work[16];
        TreemapTile tiles[16];
        TreemapTreeScratch sc = {agg, visit, ord, items, rects, work, 16};
        TreemapConfig cfg = {.header_h = 18.0f, .inset = 2.0f, .min_size = 6.0f, .max_depth = 8};

        i32 count = treemap_layout_tree(nodes, 7, 0, 0, 0, 800, 400, cfg, tiles, 16, &sc);
        /* Expect 6 tiles: 3 top-level (host=150, apps=50, README=25) + 3 nested files. */
        assert(count == 6);
        assert(approx(agg[0], 225.0, 1e-6));
        assert(approx(agg[1], 150.0, 1e-6));
        assert(approx(agg[2], 50.0, 1e-6));
        /* Painter's order: depth-1 siblings emitted before depth-2 children. */
        assert(tiles[0].node_index == 1 && tiles[0].depth == 1 && tiles[0].is_dir);
        assert(tiles[1].node_index == 2 && tiles[1].depth == 1 && tiles[1].is_dir);
        assert(tiles[2].node_index == 6 && tiles[2].depth == 1 && !tiles[2].is_dir);
        /* Top-level areas strictly proportional to 150 : 50 : 25 inside 800x400. */
        f64 total_px = 800.0 * 400.0;
        assert(approx((f64)tiles[0].w * tiles[0].h, total_px * (150.0 / 225.0), 1.0));
        assert(approx((f64)tiles[1].w * tiles[1].h, total_px * (50.0 / 225.0), 1.0));
        assert(approx((f64)tiles[2].w * tiles[2].h, total_px * (25.0 / 225.0), 1.0));

        /* Zoomed into node 1 (host): shows only its 2 files filling the whole 800x400. */
        i32 zoomed = treemap_layout_tree(nodes, 7, 1, 0, 0, 800, 400, cfg, tiles, 16, &sc);
        assert(zoomed == 2);
        assert(tiles[0].node_index == 3 && tiles[1].node_index == 4);
        assert(approx((f64)tiles[0].w * tiles[0].h, total_px * (100.0 / 150.0), 1.0));

        /* Hidden directory mask: hide node 1 (host=150) -> remaining total is 75 (apps=50 + README=25). */
        u8 hidden[7] = {0};
        hidden[1] = 1;
        cfg.hidden = hidden;
        i32 filtered = treemap_layout_tree(nodes, 7, 0, 0, 0, 800, 400, cfg, tiles, 16, &sc);
        assert(filtered == 3); /* apps dir + apps/file + README */
        assert(approx(agg[0], 75.0, 1e-6));
        assert(approx((f64)tiles[0].w * tiles[0].h, total_px * (50.0 / 75.0), 1.0));

        /* Flat mode (wrappers hidden) with hidden mask: emits only the 2 remaining files directly. */
        cfg.flat_files = 1;
        i32 flat = treemap_layout_tree(nodes, 7, 0, 0, 0, 800, 400, cfg, tiles, 16, &sc);
        assert(flat == 2);
        assert(!tiles[0].is_dir && !tiles[1].is_dir);
        assert(tiles[0].node_index == 5 && tiles[1].node_index == 6);
        assert(approx((f64)tiles[0].w * tiles[0].h, total_px * (50.0 / 75.0), 1.0));
        assert(approx((f64)tiles[1].w * tiles[1].h, total_px * (25.0 / 75.0), 1.0));
    }

    /* Deep chains expand while a header and usable child area both fit. */
    {
        enum { N = 12 };
        TreemapNode nodes[N];
        for (i32 i = 0; i < N; ++i) {
            b32 dir = i + 1 < N;
            nodes[i] = (TreemapNode){ (u64)i, i - 1, dir ? i + 1 : -1, -1, dir, dir ? 0 : 42 };
        }
        f64 agg[N];
        i32 visit[N], ord[N];
        TreemapItem items[N];
        TreemapRect rects[N];
        TreemapWorkFrame work[N];
        TreemapTile tiles[N];
        TreemapTreeScratch sc = {agg, visit, ord, items, rects, work, N};
        TreemapConfig cfg = {.header_h = 21, .inset = 3, .min_size = 24};
        i32 count = treemap_layout_tree(nodes, N, 0, 0, 0, 400, 400, cfg, tiles, N, &sc);
        assert(count == N - 1 && tiles[count - 1].depth == N - 1 && !tiles[count - 1].is_dir);
        for (i32 i = 0; i < count - 1; ++i) {
            assert(tiles[i].header_h == cfg.header_h);
            assert(tiles[i + 1].y == tiles[i].y + cfg.header_h + cfg.inset);
        }
        /* No headerless descent when the height misses the threshold by one pixel. */
        count = treemap_layout_tree(nodes, N, 0, 0, 0, 400, 50, cfg, tiles, N, &sc);
        assert(count == 1 && tiles[0].is_dir && tiles[0].header_h == 0 && tiles[0].weight == 42);
        count = treemap_layout_tree(nodes, N, 0, 0, 0, 400, 51, cfg, tiles, N, &sc);
        assert(count == 2 && tiles[0].header_h == 21 && tiles[1].header_h == 0);
        count = treemap_layout_tree(nodes, N, 0, 0, 0, 400, 400, cfg, tiles, 1, &sc);
        assert(count == 1 && tiles[0].header_h == 0);
        cfg.max_depth = 3;
        count = treemap_layout_tree(nodes, N, 0, 0, 0, 400, 400, cfg, tiles, N, &sc);
        assert(count == 3 && tiles[2].is_dir && tiles[2].header_h == 0);
    }

    /* 4. Oklab round-trip accuracy and perceptual interpolation sanity. */
    {
        for (int r = 0; r <= 255; r += 17) {
            for (int g = 0; g <= 255; g += 17) {
                for (int b = 0; b <= 255; b += 17) {
                    DrawColor orig = {(u8)r, (u8)g, (u8)b, 255};
                    DrawColor rt = oklab_to_srgb(oklab_from_srgb(orig), 255);
                    int dr = (int)rt.r - (int)orig.r;
                    int dg = (int)rt.g - (int)orig.g;
                    int db = (int)rt.b - (int)orig.b;
                    assert(dr >= -1 && dr <= 1);
                    assert(dg >= -1 && dg <= 1);
                    assert(db >= -1 && db <= 1);
                }
            }
        }
        DrawColor c0 = oklch_to_srgb(0.48f, 0.11f, 0.4f, 255);
        DrawColor c1 = oklch_to_srgb(0.48f, 0.11f, 2.5f, 255);
        DrawColor mid = oklab_lerp(c0, c1, 0.5f);
        Oklab lmid = oklab_from_srgb(mid);
        /* Oklab blend preserves lightness rather than dipping muddy dark. */
        assert(approx(lmid.L, 0.48, 0.03));
    }

    os_stdout_fmt("treemap tests passed\n");
    return 0;
}
