#ifndef HOST_RECORDER_H
#define HOST_RECORDER_H
#include "base.h"

#include "recorder_view.h"

/* Host-owned asynchronous framebuffer video recorder (WebM via ffmpeg or gst-launch-1.0). */
int recorder_start(const char *path, int fps, int win_w, int win_h);
void recorder_stop(void);
void recorder_shutdown(void);
int recorder_is_active(void);
int recorder_target_fps(void);
void recorder_get_status(RecorderStatus *out_status);

/* Called from backend_present() before glXSwapBuffers when recording is active.
 * Returns 1 if this frame should be captured; out_w/out_h are the locked even capture dimensions. */
int recorder_want_frame(int win_w, int win_h, double now_sec, int *out_w, int *out_h);

/* Acquire a ring slot buffer (size = w * h * 4 bytes, bottom-up GL_RGBA written by caller),
 * then submit it to the encoder thread (flips vertically and draws software cursor). */
unsigned char *recorder_begin_capture(int w, int h);
void recorder_submit_capture(unsigned char *buffer, int w, int h, int cursor_x, int cursor_y);

#endif /* HOST_RECORDER_H */
