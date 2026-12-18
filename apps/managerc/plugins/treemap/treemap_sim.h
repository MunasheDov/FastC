#ifndef MANAGERC_PLUGIN_TREEMAP_SIM_H
#define MANAGERC_PLUGIN_TREEMAP_SIM_H

/* Fake-event Git simulation & showcase sequencer for testing/recording treemap
 * edit/commit animations without touching the real Git repository. */

static i32 tm_sim_find_slot(i32 node_idx) {
    if (!g_tm_sim.active || node_idx <= 0) return -1;
    for (i32 i = 0; i < g_tm_sim.slot_count; ++i) {
        if (g_tm_sim.node_idx[i] == node_idx) return i;
    }
    return -1;
}

static i32 tm_sim_get_or_add_slot(const ProjectView *v, i32 node_idx) {
    if (!v || node_idx <= 0 || node_idx >= v->tree_count) return -1;
    u64 rh = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    if (g_tm_sim.root_hash != rh) {
        g_tm_sim.slot_count = 0;
        g_tm_sim.script_active = 0;
        g_tm_sim.root_hash = rh;
    }
    for (i32 i = 0; i < g_tm_sim.slot_count; ++i) {
        if (g_tm_sim.node_idx[i] == node_idx) return i;
    }
    i32 slot = g_tm_sim.slot_count;
    if (slot >= TM_SIM_SLOTS) {
        for (i32 i = 1; i < TM_SIM_SLOTS; ++i) {
            g_tm_sim.node_idx[i - 1] = g_tm_sim.node_idx[i];
            g_tm_sim.git_status[i - 1] = g_tm_sim.git_status[i];
            g_tm_sim.extra_commits[i - 1] = g_tm_sim.extra_commits[i];
            g_tm_sim.extra_edits[i - 1] = g_tm_sim.extra_edits[i];
        }
        slot = TM_SIM_SLOTS - 1;
    } else {
        g_tm_sim.slot_count++;
    }
    g_tm_sim.node_idx[slot] = node_idx;
    g_tm_sim.git_status[slot] = v->tree[node_idx].git_status;
    g_tm_sim.extra_commits[slot] = 0;
    g_tm_sim.extra_edits[slot] = 0;
    return slot;
}

static i32 tm_effective_git_available(const ProjectView *v) {
    return (v && v->git_available) || g_tm_sim.active;
}

static u8 tm_effective_file_status(const ProjectView *v, i32 node_idx) {
    if (!v || node_idx < 0 || node_idx >= v->tree_count) return PROJECT_GIT_NONE;
    if (g_tm_sim.active) {
        i32 slot = tm_sim_find_slot(node_idx);
        if (slot >= 0) return g_tm_sim.git_status[slot];
    }
    return v->tree[node_idx].git_status;
}

static u32 tm_effective_commits(const ProjectView *v, i32 node_idx) {
    if (!v || node_idx < 0 || node_idx >= v->tree_count) return 0;
    u32 base = v->tree[node_idx].git_commits;
    if (g_tm_sim.active) {
        i32 slot = tm_sim_find_slot(node_idx);
        if (slot >= 0) return base + g_tm_sim.extra_commits[slot];
    }
    return base;
}

static u32 tm_effective_edit_token(const ProjectView *v, i32 node_idx) {
    if (!v || node_idx < 0 || node_idx >= v->tree_count) return 0;
    u32 tok = v->tree[node_idx].bytes ^ (v->tree[node_idx].lines * 2654435761u);
    if (g_tm_sim.active) {
        i32 slot = tm_sim_find_slot(node_idx);
        if (slot >= 0) tok ^= (g_tm_sim.extra_edits[slot] * 1597334677u);
    }
    return tok;
}

static void tm_effective_dir_git(const ProjectView *v, i32 dir_idx,
                                 i32 *out_dirty_files, u8 *out_status, u32 *out_commit_bump) {
    i32 dirty = (v && dir_idx >= 0 && dir_idx < v->tree_count) ? (i32)v->tree[dir_idx].git_dirty_files : 0;
    u8 status = (v && dir_idx >= 0 && dir_idx < v->tree_count) ? v->tree[dir_idx].git_status : PROJECT_GIT_NONE;
    u32 cbump = 0;
    if (g_tm_sim.active && v && dir_idx >= 0 && dir_idx < v->tree_count) {
        for (i32 s = 0; s < g_tm_sim.slot_count; ++s) {
            i32 ni = g_tm_sim.node_idx[s];
            if (ni <= 0 || ni >= v->tree_count) continue;
            i32 cur = v->tree[ni].parent;
            i32 guard = 0;
            i32 inside_dir = 0;
            while (cur >= 0 && cur < v->tree_count && guard++ < PROJECT_TREE_DEPTH_MAX + 2) {
                if (cur == dir_idx) {
                    inside_dir = 1;
                    break;
                }
                if (cur == 0) break;
                i32 next_p = v->tree[cur].parent;
                if (next_p < 0 || next_p >= cur) break;
                cur = next_p;
            }
            if (!inside_dir) continue;
            i32 real_dirty = (v->tree[ni].git_status != PROJECT_GIT_NONE);
            i32 sim_dirty = (g_tm_sim.git_status[s] != PROJECT_GIT_NONE);
            dirty += sim_dirty - real_dirty;
            if (sim_dirty && g_tm_sim.git_status[s] > status) status = g_tm_sim.git_status[s];
            cbump += g_tm_sim.extra_commits[s];
        }
        if (dirty < 0) dirty = 0;
        if (dirty == 0) status = PROJECT_GIT_NONE;
        else if (status == PROJECT_GIT_NONE) status = PROJECT_GIT_MODIFIED;
    }
    if (out_dirty_files) *out_dirty_files = dirty;
    if (out_status) *out_status = status;
    if (out_commit_bump) *out_commit_bump = cbump;
}

static void tm_sim_clear(void) {
    if (!g_tm_sim.active && !g_tm_sim.script_active && g_tm_sim.slot_count == 0) return;
    g_tm_sim.active = 0;
    g_tm_sim.slot_count = 0;
    g_tm_sim.script_active = 0;
    g_tm_sim.script_stage = 0;
    g_tm_sim.script_timer = 0.0f;
    g_tm_sim.sim_rev++;
}

static i32 tm_sim_primary_slot(const AppState *st) {
    if (!st) return 0;
    return Clamp(0, st->primary_pane, TM_INSTANCES_MAX - 1);
}

static i32 tm_sim_pick_visible_file(const AppState *st, const ProjectView *v, i32 avoid_dirty) {
    if (!v || v->tree_count <= 1) return -1;
    i32 primary = tm_sim_primary_slot(st);
    if (st && st->pane_hover[primary] > 0 && st->pane_hover[primary] < v->tree_count &&
        !v->tree[st->pane_hover[primary]].is_dir) {
        return st->pane_hover[primary];
    }
    TreemapCache *tm = tm_slot_for_pane(primary);
    i32 candidates[64];
    i32 count = 0;
    for (i32 pass = 0; pass < 2 && count == 0; ++pass) {
        if (pass == 1 && !avoid_dirty) break;
        for (i32 i = 0; i < tm->tile_count && count < 64; ++i) {
            const TreemapTile *t = &tm->tiles[i];
            if (t->is_dir || t->node_index <= 0 || t->node_index >= v->tree_count) continue;
            if (pass == 0 && (t->w < 36.0f || t->h < 22.0f)) continue;
            if (pass == 0 && avoid_dirty && tm_effective_file_status(v, t->node_index) != PROJECT_GIT_NONE) continue;
            candidates[count++] = t->node_index;
        }
    }
    if (count <= 0) return -1;
    i32 pick = candidates[g_tm_sim.cursor_pick % count];
    g_tm_sim.cursor_pick = (g_tm_sim.cursor_pick + 1) % Max(1, count);
    return pick;
}

static void tm_sim_ensure_git_lens(AppState *st) {
    if (!st) return;
    i32 primary = tm_sim_primary_slot(st);
    if (st->pane_color[primary] == COLOR_GIT_DIFF) return;
    st->pane_color[primary] = COLOR_GIT_DIFF;
    st->pane_preview_color[primary] = COLOR_GIT_DIFF;
}

static void tm_sim_mark_target(const ProjectView *v, i32 target_idx, u8 status_kind) {
    if (target_idx < 0 || target_idx >= g_tm_sim.script_target_count) return;
    i32 s = tm_sim_get_or_add_slot(v, g_tm_sim.script_targets[target_idx]);
    if (s >= 0) {
        if (status_kind != 0xffu) g_tm_sim.git_status[s] = status_kind;
        g_tm_sim.extra_edits[s]++;
    }
}

static void tm_sim_fake_edit(AppState *st, const ProjectView *v, u8 status_kind) {
    i32 primary = tm_sim_primary_slot(st);
    if (st && st->pane_color[primary] != COLOR_GIT_DIFF) {
        tm_sim_ensure_git_lens(st);
        g_tm_sim.active = 1;
        g_tm_sim.root_hash = v ? tm_hash_cstr(FNV1A_64_OFFSET, v->root) : 0;
        g_tm_sim.pending_edit_status = status_kind;
        g_tm_any_animating = 1;
        return;
    }
    i32 target = tm_sim_pick_visible_file(st, v, 1);
    if (target <= 0) return;
    g_tm_sim.active = 1;
    i32 slot = tm_sim_get_or_add_slot(v, target);
    if (slot < 0) return;
    g_tm_sim.git_status[slot] = status_kind;
    g_tm_sim.extra_edits[slot]++;
    g_tm_sim.sim_rev++;
}

static void tm_sim_fake_commit_or_discard(AppState *st, const ProjectView *v, i32 is_commit) {
    i32 primary = tm_sim_primary_slot(st);
    if (st && st->pane_color[primary] != COLOR_GIT_DIFF) {
        tm_sim_ensure_git_lens(st);
        g_tm_sim.active = 1;
        g_tm_sim.root_hash = v ? tm_hash_cstr(FNV1A_64_OFFSET, v->root) : 0;
        g_tm_sim.pending_commit_mode = is_commit ? 1 : 2;
        g_tm_any_animating = 1;
        return;
    }
    treemap_init_palettes();
    i32 affected = 0;
    if (g_tm_sim.active) {
        for (i32 i = 0; i < g_tm_sim.slot_count; ++i) {
            if (g_tm_sim.git_status[i] != PROJECT_GIT_NONE) {
                g_tm_sim.git_status[i] = PROJECT_GIT_NONE;
                if (is_commit) g_tm_sim.extra_commits[i]++;
                affected++;
            }
        }
    }
    if (affected == 0 && v) {
        g_tm_sim.active = 1;
        for (i32 ni = 1; ni < v->tree_count && affected < 8; ++ni) {
            if (!v->tree[ni].is_dir && v->tree[ni].git_status != PROJECT_GIT_NONE) {
                i32 slot = tm_sim_get_or_add_slot(v, ni);
                if (slot >= 0) {
                    g_tm_sim.git_status[slot] = PROJECT_GIT_NONE;
                    if (is_commit) g_tm_sim.extra_commits[slot]++;
                    affected++;
                }
            }
        }
    }
    if (affected == 0 && v && is_commit) {
        TreemapCache *tm = tm_slot_for_pane(primary);
        i32 targets[3];
        i32 tcount = 0;
        if (st && st->pane_hover[primary] > 0 && st->pane_hover[primary] < v->tree_count &&
            !v->tree[st->pane_hover[primary]].is_dir) {
            targets[tcount++] = st->pane_hover[primary];
        }
        for (i32 i = 0; i < tm->tile_count && tcount < 3; ++i) {
            const TreemapTile *t = &tm->tiles[i];
            if (t->is_dir || t->node_index <= 0 || t->node_index >= v->tree_count) continue;
            if (t->w < 44.0f || t->h < 24.0f) continue;
            i32 dup = 0;
            for (i32 k = 0; k < tcount; ++k) {
                if (targets[k] == t->node_index) dup = 1;
            }
            if (!dup) targets[tcount++] = t->node_index;
        }
        for (i32 k = 0; k < tcount; ++k) {
            TreemapAnimEntry *entry = tm_anim_lookup(tm->slot_index, tm->node_path_hash[targets[k]], 1);
            if (!entry) continue;
            entry->current = tm_oklab_from_srgb_cached(g_tm_palettes.git_diff_colors[PROJECT_GIT_MODIFIED]);
            entry->target = tm_oklab_from_srgb_cached(g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE]);
            entry->target_srgb = g_tm_palettes.git_diff_colors[PROJECT_GIT_NONE];
            entry->flash = 0.0f;
            entry->commit_seal = 1.0f;
            entry->speed = 5.0f;
            entry->active = 1;
            entry->just_started = 1;
            entry->initialized = 1;
            affected++;
        }
    }
    if (affected > 0) g_tm_sim.sim_rev++;
}

static void tm_sim_start_showcase(AppState *st, const ProjectView *v) {
    if (!v || v->tree_count <= 1) return;
    tm_sim_clear();
    tm_sim_ensure_git_lens(st);
    i32 primary = tm_sim_primary_slot(st);
    TreemapCache *tm = tm_slot_for_pane(primary);

    i32 pool[96];
    i32 pool_count = 0;
    for (i32 i = 0; i < tm->tile_count && pool_count < 96; ++i) {
        const TreemapTile *t = &tm->tiles[i];
        if (t->is_dir || t->node_index <= 0 || t->node_index >= v->tree_count) continue;
        if (t->w < 38.0f || t->h < 22.0f) continue;
        pool[pool_count++] = t->node_index;
    }
    if (pool_count == 0) {
        for (i32 ni = 1; ni < v->tree_count && pool_count < 16; ++ni) {
            if (!v->tree[ni].is_dir) pool[pool_count++] = ni;
        }
    }
    if (pool_count == 0) return;

    i32 want = Min(5, pool_count);
    g_tm_sim.script_target_count = 0;
    for (i32 k = 0; k < want; ++k) {
        g_tm_sim.script_targets[g_tm_sim.script_target_count++] = pool[(k * pool_count) / want];
    }
    g_tm_sim.active = 1;
    g_tm_sim.script_active = 1;
    g_tm_sim.script_stage = 0;
    g_tm_sim.script_just_started = 1;
    g_tm_sim.script_timer = 0.0f;
    g_tm_sim.root_hash = tm_hash_cstr(FNV1A_64_OFFSET, v->root);
    g_tm_sim.sim_rev++;
}

static void tm_sim_tick(AppState *st, const ProjectView *v, f32 raw_dt) {
    if (!g_tm_sim.active) return;
    u64 rh = v ? tm_hash_cstr(FNV1A_64_OFFSET, v->root) : 0;
    if (rh && g_tm_sim.root_hash != rh) {
        tm_sim_clear();
        return;
    }
    if (g_tm_sim.pending_edit_status) {
        u8 status = g_tm_sim.pending_edit_status;
        g_tm_sim.pending_edit_status = 0;
        tm_sim_fake_edit(st, v, status);
    }
    if (g_tm_sim.pending_commit_mode) {
        i32 mode = g_tm_sim.pending_commit_mode;
        g_tm_sim.pending_commit_mode = 0;
        tm_sim_fake_commit_or_discard(st, v, mode == 1);
    }
    if (!g_tm_sim.script_active) return;

    f32 step_dt = g_tm_sim.script_just_started ? 0.016f : Clamp(0.001f, raw_dt, 0.05f);
    g_tm_sim.script_just_started = 0;
    g_tm_sim.script_timer += step_dt;
    g_tm_any_animating = 1;

    i32 n = g_tm_sim.script_target_count;
    if (n <= 0) {
        tm_sim_clear();
        return;
    }

    if (g_tm_sim.script_stage == 0 && g_tm_sim.script_timer >= 0.02f) {
        tm_sim_mark_target(v, 0, PROJECT_GIT_MODIFIED);
        g_tm_sim.script_stage = 1;
        g_tm_sim.sim_rev++;
    } else if (g_tm_sim.script_stage == 1 && g_tm_sim.script_timer >= 0.60f) {
        tm_sim_mark_target(v, 1, PROJECT_GIT_ADDED);
        tm_sim_mark_target(v, 2, PROJECT_GIT_MODIFIED);
        g_tm_sim.script_stage = 2;
        g_tm_sim.sim_rev++;
    } else if (g_tm_sim.script_stage == 2 && g_tm_sim.script_timer >= 1.25f) {
        tm_sim_mark_target(v, 0, 0xffu);
        tm_sim_mark_target(v, 3, PROJECT_GIT_UNTRACKED);
        g_tm_sim.script_stage = 3;
        g_tm_sim.sim_rev++;
    } else if (g_tm_sim.script_stage == 3 && g_tm_sim.script_timer >= 1.90f) {
        tm_sim_mark_target(v, 4, PROJECT_GIT_MODIFIED);
        g_tm_sim.script_stage = 4;
        g_tm_sim.sim_rev++;
    } else if (g_tm_sim.script_stage == 4 && g_tm_sim.script_timer >= 7.40f) {
        if (n > 3) {
            i32 s3 = tm_sim_find_slot(g_tm_sim.script_targets[3]);
            if (s3 >= 0) g_tm_sim.git_status[s3] = PROJECT_GIT_NONE;
        }
        g_tm_sim.script_stage = 5;
        g_tm_sim.sim_rev++;
    } else if (g_tm_sim.script_stage == 5 && g_tm_sim.script_timer >= 8.90f) {
        for (i32 k = 0; k < n; ++k) {
            if (k == 3 && n > 3) continue;
            i32 s = tm_sim_find_slot(g_tm_sim.script_targets[k]);
            if (s >= 0) {
                g_tm_sim.git_status[s] = PROJECT_GIT_NONE;
                g_tm_sim.extra_commits[s]++;
            }
        }
        g_tm_sim.script_stage = 6;
        g_tm_sim.sim_rev++;
    } else if (g_tm_sim.script_stage == 6 && g_tm_sim.script_timer >= 10.50f) {
        tm_sim_clear();
        (void)st;
    }
}

#endif /* MANAGERC_PLUGIN_TREEMAP_SIM_H */
