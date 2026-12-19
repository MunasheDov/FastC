#include "fastc.h"
#include "app_state.h"

/*
 * Update Server Plugin (ManagerC auxiliary pane):
 * Self-hosted HTTP/1.1 update endpoint (configurable port) + Ed25519 keygen
 * and one-click zstd / zstd --patch-from release publisher.
 *
 * Manifests use relative `files/...` URLs so your personal IP or DDNS domain
 * is never hardcoded into signed files or the repository.
 */

static void us_fmt_bytes(u64 b, char out[32]) {
    if (b >= 1024u * 1024u) {
        cstr_fmt(out, 32, "%.1f MB", (f64)b / (1024.0 * 1024.0));
    } else if (b >= 1024u) {
        cstr_fmt(out, 32, "%.1f KB", (f64)b / 1024.0);
    } else {
        cstr_fmt(out, 32, "%llu B", b);
    }
}

static u16 us_parsed_port(const AppState *state, const UpdateServerView *sv) {
    if (state && state->port_buf[0]) {
        i64 p = cstr_parse_i64_prefix(state->port_buf, NULL);
        if (p > 0 && p <= 65535) return (u16)p;
    }
    return (sv && sv->port > 0) ? sv->port : (u16)UPDATER_SERVER_DEFAULT_PORT;
}

void plugin_setup(AppState *state, const HostAPI *host) {
    (void)host;
    if (!state) return;
    state->port_loaded = 0;
    state->target_idx = 0;
    state->scroll_y = 0;
    cstr_fmt(state->port_buf, sizeof(state->port_buf), "%u", (u32)UPDATER_SERVER_DEFAULT_PORT);
    s8_copy_z(s8_lit("0.2.0"), state->pub_version, sizeof(state->pub_version));
    s8_copy_z(s8_lit("Maintenance release"), state->pub_notes, sizeof(state->pub_notes));
}

i32 plugin_viewer_caps(ViewerCap *out_cap) {
    if (!out_cap) return 0;
    MemoryZero(out_cap, sizeof(*out_cap));
    s8_copy_z(s8_lit("update_server"), out_cap->scheme, sizeof(out_cap->scheme));
    s8_copy_z(s8_lit("Update Server"), out_cap->label, sizeof(out_cap->label));
    out_cap->accepts = VIEWER_CAP_PROJECT_ROOT;
    out_cap->base_priority = 10;
    return 1;
}

i32 plugin_draw_header(AppState *state, App *app, PluginPaneHeaderParams *params) {
    if (!app || !params) return 0;
    const UpdaterAPI *upd = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdateServerView *sv = upd ? upd->server_view : NULL;
    i32 locked = params->locked;

    char key[64];
    StrBuf kb = sb_from_buf(key, sizeof(key));
    sb_fmt(&kb, "us_hdr_%u", params->instance_id);
    UIWidget *row = ui_row(app, sb_cstr_out(&kb));
    row->width = ui_children_size();
    row->height = ui_px(24);
    row->gap = 6;
    ui_begin(app, row);

    if (sv) {
        if (state && !state->port_loaded && sv->port > 0) {
            cstr_fmt(state->port_buf, sizeof(state->port_buf), "%u", (u32)sv->port);
            state->port_loaded = 1;
        }
        u16 show_port = sv->running && sv->port > 0 ? sv->port : us_parsed_port(state, sv);
        UIWidget *pill = ui_label(app, "us_hdr_pill",
                                  sv->running ? "Listening :%u" : "Stopped (:%u)", (u32)show_port);
        ui_apply_role(pill, UI_ROLE_PILL);
        pill->color = sv->running ? draw_color(134, 226, 162, 255) : draw_color(168, 174, 186, 255);

        if (!locked && upd->server_start && upd->server_stop) {
            UIWidget *btn = ui_button(app, "us_hdr_toggle", "%s", sv->running ? "Stop" : "Start");
            ui_apply_role(btn, sv->running ? UI_ROLE_SECONDARY : UI_ROLE_PRIMARY);
            btn->height = ui_px(22);
            if (ui_clicked(app, btn)) {
                if (sv->running) {
                    upd->server_stop();
                } else {
                    upd->server_start(us_parsed_port(state, sv), "0.0.0.0", sv->root_dir);
                }
            }
        }
    }

    ui_end(app);
    return 1;
}

void plugin_draw_pane_ex(AppState *state, App *app, PluginPaneParams *params) {
    if (!state || !app || !params) return;
    const UITheme *th = ui_theme();
    const UpdaterAPI *upd = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdateServerView *sv = upd ? upd->server_view : NULL;

    if (params->hovered && params->can_interact) {
        f32 wy = get_mouse_wheel_delta(&app->input);
        if (wy != 0.0f) {
            state->scroll_y = Clamp(0, state->scroll_y - (i32)(wy * 36.0f), 640);
        }
    }

    char rkey[64];
    StrBuf rk = sb_from_buf(rkey, sizeof(rkey));
    sb_fmt(&rk, "us_root_%u", params->instance_id);
    UIWidget *root = ui_column(app, sb_cstr_out(&rk));
    root->width = ui_px((f32)params->w);
    root->height = ui_px((f32)params->h);
    root->padding = 12;
    root->gap = 10;
    root->scroll_y = state->scroll_y;
    root->flags |= UI_DRAW_BACKGROUND;
    root->background = th->canvas_bg;
    ui_begin(app, root);

    if (!upd || !sv) {
        UIWidget *na = ui_label(app, "us_na", "Update Server service is unavailable in this host.");
        na->color = th->text_muted;
        ui_end(app);
        return;
    }

    if (!state->port_loaded && sv->port > 0) {
        cstr_fmt(state->port_buf, sizeof(state->port_buf), "%u", (u32)sv->port);
        state->port_loaded = 1;
    }
    u16 show_port = sv->running && sv->port > 0 ? sv->port : us_parsed_port(state, sv);

    /* 1. Endpoint Status & Controls Row */
    UIWidget *top = ui_row(app, "us_top");
    top->width = ui_fill();
    top->height = ui_px(28);
    top->gap = 8;
    ui_begin(app, top);
    {
        UIWidget *tl = ui_label(app, "us_title", "Self-Hosted Update Endpoint  (%s)",
                                sv->running ? "LIVE" : "STOPPED");
        tl->flags |= UI_BOLD;
        tl->color = sv->running ? draw_color(134, 226, 162, 255) : th->text;
        tl->width = ui_fill();

        UIWidget *plbl = ui_label(app, "us_port_lbl", "Port:");
        plbl->font_px = 12.0f;
        plbl->color = th->text_muted;
        UIWidget *ptb = ui_textbox(app, "us_port_tb", state->port_buf, (i32)sizeof(state->port_buf));
        ptb->width = ui_px(72);
        ptb->height = ui_px(24);
        ptb->font_px = 12.5f;

        if (!params->locked) {
            UIWidget *b_ref = ui_button(app, "us_ref", "Refresh");
            ui_apply_role(b_ref, UI_ROLE_QUIET);
            b_ref->height = ui_px(24);
            if (ui_clicked(app, b_ref) && upd->server_refresh) upd->server_refresh();

            UIWidget *b_tog = ui_button(app, "us_tog", "%s", sv->running ? "Stop Server" : "Start Server");
            ui_apply_role(b_tog, sv->running ? UI_ROLE_DANGER : UI_ROLE_PRIMARY);
            b_tog->height = ui_px(24);
            if (ui_clicked(app, b_tog)) {
                if (sv->running && upd->server_stop) upd->server_stop();
                else if (!sv->running && upd->server_start) {
                    upd->server_start(us_parsed_port(state, sv), "0.0.0.0", sv->root_dir);
                }
            }
        }
    }
    ui_end(app);

    /* 2. Connection & Key Info Card */
    UIWidget *info = ui_column(app, "us_info");
    info->width = ui_fill();
    info->height = ui_children_size();
    info->padding = 10;
    info->gap = 5;
    info->flags |= UI_DRAW_BACKGROUND;
    info->background = th->panel_bg;
    info->border = th->seam;
    ui_begin(app, info);
    {
        UIWidget *l1 = ui_label(app, "us_dir", "Releases Dir: %s", sv->root_dir[0] ? sv->root_dir : "(unset)");
        l1->flags |= UI_MONO;
        l1->font_px = 12.0f;
        l1->color = th->text_muted;

        char lan_url[160];
        const char *host_preview = sv->lan_ip[0] ? sv->lan_ip : "127.0.0.1";
        cstr_fmt(lan_url, sizeof(lan_url), "http://%s:%u/musicplayer/manifest.txt",
                 host_preview, (u32)show_port);

        UIWidget *url_row = ui_row(app, "us_url_row");
        url_row->width = ui_fill();
        url_row->height = ui_px(24);
        url_row->gap = 8;
        ui_begin(app, url_row);
        {
            UIWidget *ul = ui_label(app, "us_lan_url", "LAN Feed URL: %s  (swap host for public IP/DDNS)", lan_url);
            ul->flags |= UI_MONO;
            ul->font_px = 12.0f;
            ul->color = th->text;
            ul->width = ui_fill();

            UIWidget *cp = ui_button(app, "us_copy_url", "Copy URL");
            ui_apply_role(cp, UI_ROLE_QUIET);
            cp->height = ui_px(22);
            if (ui_clicked(app, cp) && app->host && app->host->set_clipboard) {
                app->host->set_clipboard(lan_url);
            }
        }
        ui_end(app);

        UIWidget *key_row = ui_row(app, "us_key_row");
        key_row->width = ui_fill();
        key_row->height = ui_px(24);
        key_row->gap = 8;
        ui_begin(app, key_row);
        {
            UIWidget *kl = NULL;
            if (sv->pubkey_hex[0]) {
                kl = ui_label(app, "us_pk_lbl", "Ed25519 Pubkey: %.24s...%.12s",
                              sv->pubkey_hex, sv->pubkey_hex + 52);
            } else {
                kl = ui_label(app, "us_pk_lbl", "Ed25519 Key: (none yet at %s)", sv->key_path);
            }
            kl->flags |= UI_MONO;
            kl->font_px = 12.0f;
            kl->color = sv->pubkey_hex[0] ? draw_color(142, 200, 255, 255) : draw_color(240, 185, 110, 255);
            kl->width = ui_fill();

            if (sv->pubkey_hex[0]) {
                UIWidget *cpk = ui_button(app, "us_copy_pk", "Copy Pubkey");
                ui_apply_role(cpk, UI_ROLE_QUIET);
                cpk->height = ui_px(22);
                if (ui_clicked(app, cpk) && app->host && app->host->set_clipboard) {
                    app->host->set_clipboard(sv->pubkey_hex);
                }
            } else if (!params->locked && upd->server_keygen) {
                UIWidget *gen = ui_button(app, "us_gen_pk", "Generate Keypair");
                ui_apply_role(gen, UI_ROLE_PRIMARY);
                gen->height = ui_px(22);
                if (ui_clicked(app, gen)) upd->server_keygen(sv->key_path);
            }
        }
        ui_end(app);

        if (sv->last_error[0]) {
            UIWidget *el = ui_label(app, "us_err", "%s", sv->last_error);
            el->font_px = 12.0f;
            el->color = draw_color(255, 148, 138, 255);
        } else if (sv->last_status[0]) {
            UIWidget *sl = ui_label(app, "us_st", "%s", sv->last_status);
            sl->font_px = 12.0f;
            sl->color = th->text_dim;
        }
    }
    ui_end(app);

    /* 3. Quick Publish & Sign Card */
    static const char *const k_pub_labels[3] = {
        "musicplayer (win-x64)",
        "musicplayer (linux-x64)",
        "fastc (linux-x64)",
    };
    static const char *const k_pub_apps[3]    = { "musicplayer", "musicplayer", "fastc" };
    static const char *const k_pub_targets[3] = { "win-x64", "linux-x64", "linux-x64" };
    static const char *const k_pub_bins[3]    = { "bin/musicplayer.exe", "bin/musicplayer-standalone", "bin/fastc" };

    UIWidget *pub_card = ui_column(app, "us_pub_card");
    pub_card->width = ui_fill();
    pub_card->height = ui_children_size();
    pub_card->padding = 10;
    pub_card->gap = 6;
    pub_card->flags |= UI_DRAW_BACKGROUND;
    pub_card->background = th->panel_bg;
    pub_card->border = th->seam;
    ui_begin(app, pub_card);
    {
        UIWidget *ph = ui_label(app, "us_pub_hdr", "Publish & Sign Build (auto zstd + --patch-from deltas)");
        ph->flags |= UI_BOLD;
        ph->font_px = 12.5f;
        ph->color = th->text;

        UIWidget *trow = ui_row(app, "us_pub_targets");
        trow->width = ui_fill();
        trow->height = ui_px(24);
        trow->gap = 6;
        ui_begin(app, trow);
        for (i32 i = 0; i < 3; ++i) {
            char tk[32];
            cstr_fmt(tk, sizeof(tk), "us_tgt_%d", i);
            UIWidget *tb = ui_button(app, tk, "%s", k_pub_labels[i]);
            ui_apply_role(tb, state->target_idx == i ? UI_ROLE_PRIMARY : UI_ROLE_QUIET);
            tb->height = ui_px(22);
            if (ui_clicked(app, tb)) state->target_idx = i;
        }
        ui_end(app);

        UIWidget *frow = ui_row(app, "us_pub_fields");
        frow->width = ui_fill();
        frow->height = ui_px(28);
        frow->gap = 8;
        ui_begin(app, frow);
        {
            UIWidget *vl = ui_label(app, "us_ver_lbl", "Version:");
            vl->font_px = 12.0f;
            vl->color = th->text_muted;
            UIWidget *vtb = ui_textbox(app, "us_ver_tb", state->pub_version, (i32)sizeof(state->pub_version));
            vtb->width = ui_px(92);
            vtb->height = ui_px(26);
            vtb->font_px = 13.0f;

            UIWidget *nl = ui_label(app, "us_notes_lbl", "Notes:");
            nl->font_px = 12.0f;
            nl->color = th->text_muted;
            UIWidget *ntb = ui_textbox(app, "us_notes_tb", state->pub_notes, (i32)sizeof(state->pub_notes));
            ntb->width = ui_fill();
            ntb->height = ui_px(26);
            ntb->font_px = 13.0f;

            if (!params->locked && upd->server_publish) {
                UIWidget *pb = ui_button(app, "us_do_pub", "Sign & Publish");
                ui_apply_role(pb, UI_ROLE_PRIMARY);
                pb->height = ui_px(26);
                if (ui_clicked(app, pb)) {
                    i32 idx = Clamp(0, state->target_idx, 2);
                    upd->server_publish(k_pub_apps[idx], state->pub_version, k_pub_targets[idx],
                                        k_pub_bins[idx], state->pub_notes, sv->key_path);
                }
            }
        }
        ui_end(app);
    }
    ui_end(app);

    /* 4. Users & Revocable Access Keys Card */
    UIWidget *usr_card = ui_column(app, "us_usr_card");
    usr_card->width = ui_fill();
    usr_card->height = ui_children_size();
    usr_card->padding = 10;
    usr_card->gap = 6;
    usr_card->flags |= UI_DRAW_BACKGROUND;
    usr_card->background = th->panel_bg;
    usr_card->border = th->seam;
    ui_begin(app, usr_card);
    {
        UIWidget *uh = ui_row(app, "us_usr_hdr_row");
        uh->width = ui_fill();
        uh->height = ui_px(24);
        uh->gap = 8;
        ui_begin(app, uh);
        {
            UIWidget *ut = ui_label(app, "us_usr_title", "Users & Revocable Keys  (%u)", sv->user_count);
            ut->flags |= UI_BOLD;
            ut->font_px = 12.5f;
            ut->color = th->text;
            ut->width = ui_fill();

            b32 req_tok = sv->require_token;
            UIWidget *rcb = ui_checkbox(app, "us_req_tok_cb", &req_tok, "Require user key (403 without key)");
            rcb->font_px = 12.0f;
            if (!params->locked && req_tok != sv->require_token && upd->server_set_require_token) {
                upd->server_set_require_token(req_tok);
            }
        }
        ui_end(app);

        UIWidget *add_row = ui_row(app, "us_usr_add_row");
        add_row->width = ui_fill();
        add_row->height = ui_px(26);
        add_row->gap = 8;
        ui_begin(app, add_row);
        {
            UIWidget *unl = ui_label(app, "us_usr_nl", "New User:");
            unl->font_px = 12.0f;
            unl->color = th->text_muted;
            UIWidget *untb = ui_textbox(app, "us_usr_ntb", state->new_user_name, (i32)sizeof(state->new_user_name));
            untb->width = ui_fill();
            untb->height = ui_px(24);
            untb->font_px = 12.5f;
            if (!params->locked && upd->server_user_add) {
                UIWidget *add_b = ui_button(app, "us_usr_add_btn", "+ Add User");
                ui_apply_role(add_b, UI_ROLE_PRIMARY);
                add_b->height = ui_px(24);
                if (ui_clicked(app, add_b) && state->new_user_name[0]) {
                    upd->server_user_add(state->new_user_name);
                    state->new_user_name[0] = '\0';
                }
            }
        }
        ui_end(app);

        if (sv->user_count == 0) {
            UIWidget *ue = ui_label(app, "us_usr_empty", "No user keys issued yet. Add a user above to track updates & transfer stats.");
            ue->font_px = 12.0f;
            ue->color = th->text_dim;
        } else {
            u32 show_u = Min(sv->user_count, (u32)8);
            for (u32 i = 0; i < show_u; ++i) {
                const UpdateServerUserInfo *u = &sv->users[i];
                char urow_k[32];
                cstr_fmt(urow_k, sizeof(urow_k), "us_ur_%u", i);
                UIWidget *ur = ui_row(app, urow_k);
                ur->width = ui_fill();
                ur->height = ui_px(24);
                ur->gap = 8;
                ui_begin(app, ur);
                {
                    char xb[32];
                    us_fmt_bytes(u->bytes_transferred, xb);
                    const char *st_tag = "Never seen";
                    DrawColor st_col = th->text_dim;
                    if (u->revoked) {
                        st_tag = "REVOKED";
                        st_col = draw_color(255, 134, 126, 255);
                    } else if (u->last_version[0]) {
                        st_tag = u->up_to_date ? "Up to date" : "Behind";
                        st_col = u->up_to_date
                            ? draw_color(134, 226, 162, 255)
                            : draw_color(240, 196, 118, 255);
                    }
                    char lk[32];
                    cstr_fmt(lk, sizeof(lk), "us_ul_%u", i);
                    UIWidget *ul = ui_label(app, lk, "%-14s  %-10s  v%-8s  %-8s  (%u dl / %u chk)",
                                            u->name, st_tag,
                                            u->last_version[0] ? u->last_version : "-",
                                            xb, u->download_count, u->check_count);
                    ul->flags |= UI_MONO;
                    ul->font_px = 11.5f;
                    ul->color = st_col;
                    ul->width = ui_fill();

                    char ck[32];
                    cstr_fmt(ck, sizeof(ck), "us_ucp_%u", i);
                    UIWidget *cp = ui_button(app, ck, "Copy Key");
                    ui_apply_role(cp, UI_ROLE_QUIET);
                    cp->height = ui_px(21);
                    if (ui_clicked(app, cp) && app->host && app->host->set_clipboard) {
                        app->host->set_clipboard(u->token);
                    }

                    if (!params->locked && upd->server_user_set_revoked) {
                        char rk3[32];
                        cstr_fmt(rk3, sizeof(rk3), "us_urv_%u", i);
                        UIWidget *rb = ui_button(app, rk3, "%s", u->revoked ? "Restore" : "Revoke");
                        ui_apply_role(rb, u->revoked ? UI_ROLE_SECONDARY : UI_ROLE_DANGER);
                        rb->height = ui_px(21);
                        if (ui_clicked(app, rb)) {
                            upd->server_user_set_revoked(u->name, !u->revoked);
                        }
                    }
                }
                ui_end(app);
            }
        }
    }
    ui_end(app);

    /* 5. Published Releases Table */
    UIWidget *rel_hdr = ui_label(app, "us_rel_hdr", "Published Manifests");
    rel_hdr->flags |= UI_BOLD;
    rel_hdr->font_px = 12.5f;
    rel_hdr->color = th->text_muted;

    UIWidget *rel_box = ui_column(app, "us_rel_box");
    rel_box->width = ui_fill();
    rel_box->height = ui_children_size();
    rel_box->padding = 8;
    rel_box->gap = 4;
    rel_box->flags |= UI_DRAW_BACKGROUND;
    rel_box->background = th->panel_bg;
    rel_box->border = th->seam;
    ui_begin(app, rel_box);
    if (sv->app_count == 0) {
        UIWidget *empty = ui_label(app, "us_rel_empty", "No signed manifests published yet.");
        empty->font_px = 12.0f;
        empty->color = th->text_dim;
    } else {
        for (u32 i = 0; i < sv->app_count; ++i) {
            const UpdateServerAppInfo *a = &sv->apps[i];
            char ws[32], ls[32];
            us_fmt_bytes(a->win_wire_size, ws);
            us_fmt_bytes(a->linux_wire_size, ls);
            char rk2[32];
            cstr_fmt(rk2, sizeof(rk2), "us_app_%u", i);
            UIWidget *rl = ui_label(app, rk2, "/%s/manifest.txt   v%s   seq=%llu   win:%s  linux:%s",
                                    a->app_name, a->version, a->seq,
                                    a->has_win64 ? ws : "-",
                                    a->has_linux64 ? ls : "-");
            rl->flags |= UI_MONO;
            rl->font_px = 12.0f;
            rl->color = th->text;
        }
    }
    ui_end(app);

    /* 5. Live Request Log */
    char tot_b[32];
    us_fmt_bytes(sv->total_bytes_sent, tot_b);
    UIWidget *lh = ui_label(app, "us_log_hdr", "Recent Requests  (%llu total, %s served)",
                            sv->total_requests, tot_b);
    lh->flags |= UI_BOLD;
    lh->font_px = 12.5f;
    lh->color = th->text_muted;

    UIWidget *log_box = ui_column(app, "us_log_box");
    log_box->width = ui_fill();
    log_box->height = ui_children_size();
    log_box->padding = 8;
    log_box->gap = 3;
    log_box->flags |= UI_DRAW_BACKGROUND;
    log_box->background = th->panel_bg;
    log_box->border = th->seam;
    ui_begin(app, log_box);
    if (sv->log_count == 0) {
        UIWidget *le = ui_label(app, "us_log_empty", "No HTTP requests received yet.");
        le->font_px = 12.0f;
        le->color = th->text_dim;
    } else {
        i32 shown = 0;
        for (i32 i = (i32)sv->log_count - 1; i >= 0 && shown < 14; --i, ++shown) {
            const UpdateServerLogEntry *e = &sv->logs[i];
            char bs[32];
            us_fmt_bytes(e->bytes_sent, bs);
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "us_lg_%d", shown);
            UIWidget *ll = ui_label(app, lk, "#%llu  %-12s  %-15s  %-4s  %3d  %-9s  %s",
                                    e->seq, e->user_name[0] ? e->user_name : "-",
                                    e->peer_ip, e->method, e->status, bs, e->path);
            ll->flags |= UI_MONO;
            ll->font_px = 11.5f;
            ll->color = (e->status >= 200 && e->status < 300)
                ? draw_color(176, 214, 186, 255)
                : draw_color(240, 174, 130, 255);
        }
    }
    ui_end(app);

    ui_end(app);
}
