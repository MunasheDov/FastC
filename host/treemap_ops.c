#include "treemap.h"

S32 fastc_treemap_layout_tree(const TreemapNode *nodes, S32 node_count, S32 root_index,
                              F32 x, F32 y, F32 width, F32 height, TreemapConfig config,
                              TreemapTile *out_tiles, S32 out_capacity,
                              TreemapTreeScratch *scratch) {
    return treemap_layout_tree(nodes, node_count, root_index,
                               x, y, width, height, config,
                               out_tiles, out_capacity, scratch);
}
