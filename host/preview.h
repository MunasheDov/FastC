#ifndef FASTC_PREVIEW_H
#define FASTC_PREVIEW_H

#include "preview_api.h"

const PreviewAPI *preview_api(void);
void preview_init(void);
void preview_shutdown(void);
void preview_set_root(const char *root);
void preview_request(const char *relpath, i32 want_diff, u64 root_generation);
void preview_cancel(void);
i32  preview_needs_redraw(void);
i32  preview_repo_busy(void);
void preview_poll(void);

#endif
