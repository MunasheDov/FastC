#ifndef FASTC_FILE_OPS_H
#define FASTC_FILE_OPS_H

#include "file_ops_api.h"

const FileOpsAPI *file_ops_api(void);
void file_ops_init(const char *app_name);
void file_ops_shutdown(void);
void file_ops_set_root(const char *root);
i32  file_ops_can_launch(const char *relpath);
i32  file_ops_needs_redraw(void);
const char *file_ops_dir(void);

#endif
