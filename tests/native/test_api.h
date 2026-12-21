#pragma once
#include "base.h"

b32 session_start(const char *app, b32 no_audio, b32 clocked, const char *fixture);
b32 session_mp3_library(char *root, usize cap);
b32 session_has_cache(const char *root);
b32 scenario_restore(void);
b32 scenario_clock(void);
b32 scenario_import(void);
const char *session_root(void);
b32 scenario_no_audio(void);
const char *session_request(const char *cmd);
b32 session_stop(void);
u64 session_us(void);
b32 session_wavs(const char *dir, const char *first, const char *second);
void session_remove_root(char *root);

b32 scenario_demo(void);
b32 scenario_musicplayer(void);
b32 expect_reply(const char *cmd, const char *expected, const char *file, i32 line);
#define CHECK(cmd, text) do { if (!expect_reply(cmd, text, __FILE__, __LINE__)) return 0; } while (0)
#define CLICK(key) CHECK("input click-widget " key, "OK click_widget=")
#define KEY(key) CHECK("input key " key, "OK key=")
#define STEP() CHECK("step 1", "OK steps=1 ")
