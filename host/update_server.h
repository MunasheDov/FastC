#ifndef FASTC_UPDATE_SERVER_H
#define FASTC_UPDATE_SERVER_H

#include "updater_view.h"

/*
 * Self-hosted HTTP/1.1 update server & Ed25519 release publisher.
 *
 * Default port: 8080 (configurable via CLI --port, UI Port field, and <root>/.server.conf).
 * Serves strictly `<root>/<app>/manifest.txt` and `<root>/<app>/files/<name>`
 * with GET, HEAD, and HTTP Range (206 Partial Content).
 * Manifests use relative URLs so no IP/domain is ever baked into signed files.
 */

b32  update_server_init(const char *default_root_dir, const char *default_key_path);
void update_server_shutdown(void);

b32  update_server_start(u16 port, const char *bind_ip, const char *root_dir,
                         char *err_buf, usize err_cap);
void update_server_stop(void);
void update_server_refresh(void);

b32  update_server_is_running(void);
u16  update_server_bound_port(void);
u32  update_server_revision(void);
void update_server_fill_view(UpdateServerView *out);

/* Keygen, manifest signing, and full + zstd --patch-from delta publishing. */
b32  update_server_keygen(const char *key_path, char pubkey_hex_out[65],
                          char *err_buf, usize err_cap);
b32  update_server_read_key(const char *key_path, u8 secret_out[64], u8 pub_out[32],
                            i64 *key_id_out, char *err_buf, usize err_cap);
b32  update_server_sign_body(const u8 *body, usize body_len,
                             const u8 secret_key[64], i64 key_id,
                             u8 **out_signed, usize *out_len);
b32  update_server_publish(const char *root_dir, const char *app_name,
                           const char *version, const char *target,
                           const char *bin_path, const char *notes,
                           const char *key_path, i64 expires_days,
                           char *status_buf, usize status_cap,
                           char *err_buf, usize err_cap);

/* Per-user revocable access keys & telemetry (stored in <root>/.users.tsv). */
b32  update_server_user_add(const char *root_dir, const char *name,
                            char token_out[40], char *err_buf, usize err_cap);
b32  update_server_user_set_revoked(const char *root_dir, const char *name_or_token,
                                    b32 revoked, char *err_buf, usize err_cap);
b32  update_server_user_rename(const char *root_dir, const char *old_name,
                               const char *new_name, char *err_buf, usize err_cap);
void update_server_set_require_token(b32 require_token);
b32  update_server_load_users_file(const char *root_dir, UpdateServerUserInfo *out_users,
                                   u32 max_users, u32 *out_count);

#endif /* FASTC_UPDATE_SERVER_H */
