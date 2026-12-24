#ifndef FASTC_HOST_UPDATER_H
#define FASTC_HOST_UPDATER_H

#include "updater_view.h"

typedef struct {
    const char *app_name;
    const char *current_version;
    const char *default_feed_url;   /* primary URL or comma-separated URL chain (may be NULL or "") */
    const char *fallback_feed_url;  /* optional secondary fallback (e.g. GitHub Releases manifest URL) */
    const char *access_token;       /* optional per-user revocable access token (never sent to GitHub) */
    const char *pubkey1_hex;        /* primary Ed25519 public key (64 hex chars) */
    const char *pubkey2_hex;        /* optional rotation standby key (64 hex chars or NULL) */
    int         argc;
    char      **argv;
} UpdaterConfig;

/*
 * Call early in main() before heavy UI/audio startup.
 * Handles --updated-from-pid cleanup and automatic crash-loop rollback if the
 * previous boot failed twice before reaching updater_boot_confirm().
 * Returns 1 normally; if a rollback relaunch occurred it exits immediately.
 */
void updater_boot_begin(const char *app_name, const char *current_version,
                        int argc, char **argv);

/* Call once the app has completed healthy startup (e.g. first rendered frame). */
void updater_boot_confirm(void);

/* Initialize / shutdown the optional updater service. */
b32  updater_init(const UpdaterConfig *cfg);
void updater_shutdown(void);
void updater_set_wake_fn(void (*fn)(void));
void updater_set_pre_restart_fn(void (*fn)(void));

const UpdaterAPI  *updater_api(void);
void               updater_fill_view(UpdaterView *out);
u32                updater_revision(void);
b32                updater_needs_redraw(void);

/* Direct C actions (also exposed via UpdaterAPI). */
void updater_check_now(void);
void updater_download(void);
void updater_cancel(void);
void updater_apply_and_restart(void);
void updater_set_feed_url(const char *url);
void updater_set_auto_check(b32 enabled);
void updater_set_access_token(const char *token);

/* Synchronous helpers for tests & CLI tools. */
b32  updater_wait_idle(u32 timeout_ms);
b32  updater_stage_ready(void);
/* Performs atomic swap + writes update_pending.txt; does NOT exec/spawn (used by tests or apply_and_restart). */
b32  updater_commit_staged_swap(char *err_buf, usize err_cap);
/* Parses SemVer "vMAJOR.MINOR.PATCH" or "MAJOR.MINOR.PATCH". Returns <0, 0, >0. */
i32  updater_semver_cmp(const char *a, const char *b);
const char *updater_platform_tag(void);

#endif /* FASTC_HOST_UPDATER_H */
