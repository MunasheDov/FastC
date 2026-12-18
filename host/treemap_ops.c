#include "treemap.h"

i32 fastc_treemap_layout_tree(const TreemapNode *nodes, i32 node_count, i32 root_index,
                              f32 x, f32 y, f32 width, f32 height, TreemapConfig config,
                              TreemapTile *out_tiles, i32 out_capacity,
                              TreemapTreeScratch *scratch) {
    return treemap_layout_tree(nodes, node_count, root_index,
                               x, y, width, height, config,
                               out_tiles, out_capacity, scratch);
}
