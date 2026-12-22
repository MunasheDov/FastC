#ifndef FASTC_LINE_COUNT_H
#define FASTC_LINE_COUNT_H

#include "line_count_api.h"

const LineCountAPI *line_count_api(void);
void line_count_init(void);
void line_count_shutdown(void);
i32  line_count_needs_redraw(void);

#endif
