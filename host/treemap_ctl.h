#ifndef FASTC_TREEMAP_CTL_H
#define FASTC_TREEMAP_CTL_H

#include "base.h"
#include "treemap_services.h"

void treemap_ctl_init(const char *app_name, i32 headless, i32 stdio_mode,
                      i32 enabled, const char *socket_override);
void treemap_ctl_shutdown(void);
i32  treemap_ctl_poll_ui(char *out, u32 cap, u64 *out_seq);
void treemap_ctl_answer(u64 seq, const char *json);
i32  treemap_ctl_has_pending(void);
i32  treemap_ctl_needs_redraw(void);
i32  treemap_ctl_quit_requested(void);
/* Returns -1 when argv does not request the ctl/query CLI. */
i32  treemap_ctl_cli_main(i32 argc, char **argv);
void treemap_ctl_set_ui(const TreemapUiState *ui);
i32  treemap_ctl_get_ui(TreemapUiState *out);

#endif
