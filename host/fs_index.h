#ifndef FASTC_FS_INDEX_H
#define FASTC_FS_INDEX_H

#include "file_index_api.h"

const FileIndexAPI *fs_index_api(void);
void fs_index_init(const char *app_name);
void fs_index_shutdown(void);
i32  fs_index_lookup(const FileIndexSnapshot *snap, const char *relpath, u32 *out_node);
u32  fs_index_node_path(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap);
u32  fs_index_node_name(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap);
const char *fs_index_current_root(void);
i64  fs_index_publish_count(void);

#endif
