/*
 * Host-side crash analysis, Marshal AppState field decoding, backtrace
 * symbolization, and compact agent-facing fault report formatting.
 */
#include "host_internal.h"
#include "marshal.h"
#ifdef USE_LIBTCC_JIT
#include "modules.h"
#endif

static const char *crash_kind_name(int kind) {
    switch (kind) {
        case 1:  return "bounds";
        case 2:  return "SIGSEGV";
        case 3:  return "SIGBUS";
        case 4:  return "SIGABRT";
        case 5:  return "SIGFPE";
        case 6:  return "SIGILL";
        default: return "exit";
    }
}

typedef struct {
    const char *name;
    u64 addr;
    u64 size;
} KnownCrashRegion;

static void crash_known_regions(const CrashReport *cr, KnownCrashRegion out[3]) {
    out[0] = (KnownCrashRegion){ "AppState",   cr->state_addr, cr->state_bytes };
    out[1] = (KnownCrashRegion){ "App",        cr->app_addr,   cr->app_bytes   };
    out[2] = (KnownCrashRegion){ "FrameArena", cr->arena_addr, cr->arena_bytes };
}

static void describe_appstate_field(const char *schema, u64 state_bytes, i64 off,
                                    char *out, usize cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    if (!schema || !schema[0] || state_bytes == 0) return;
    MarshalHandleHeader *h = marshal_parser_from_c_code((char *)schema, 0, TRUE);
    if (!h) return;
    usize offset = 0, total = 0;
    uint count = 0;
    MarshalStructMembersHandle mh;
    marshal_struct_iterator(h, &offset, NULL, NULL, &total, NULL, &count, &mh);
    if (count == 0 || total != (usize)state_bytes) {
        marshal_handle_free(h);
        return;
    }
    Scratch sc = scratch_begin(NULL, 0);
    MarshalStructMember *fields = scratch_push_array_zero(sc.arena, MarshalStructMember, count);
    marshal_struct_members(mh, fields, count, 0);

    usize pos = 0;
    const MarshalStructMember *picked = NULL;
    usize picked_lo = 0, picked_hi = 0, picked_elem = 0;
    const char *label = "field";
    for (uint i = 0; i < count; i++) {
        usize w = marshal_type_sizeof(h, fields[i].type);
        if (!w || !fields[i].vector || fields[i].vector > ((usize)state_bytes - pos) / w) {
            picked = NULL;
            break;
        }
        usize lo = pos;
        usize hi = pos + w * fields[i].vector;
        if (off >= (i64)lo && off < (i64)hi) {
            picked = &fields[i];
            picked_lo = lo;
            picked_hi = hi;
            picked_elem = w;
            label = "field";
            break;
        }
        if (off < 0 && i == 0) {
            picked = &fields[i];
            picked_lo = lo;
            picked_hi = hi;
            picked_elem = w;
            label = "first_field";
            break;
        }
        if (off >= (i64)state_bytes && i + 1 == count) {
            picked = &fields[i];
            picked_lo = lo;
            picked_hi = hi;
            picked_elem = w;
            label = "last_field";
        }
        pos = hi;
    }
    if (picked) {
        if (picked->vector > 1) {
            if (cstr_eq(label, "field") && picked_elem > 0) {
                usize idx = (usize)(off - (i64)picked_lo) / picked_elem;
                cstr_fmt(out, cap, "%s=%s[%zu/%u] @%zu..%zu", label, picked->name, idx,
                         (unsigned)picked->vector, picked_lo, picked_hi);
            } else {
                cstr_fmt(out, cap, "%s=%s[%u] @%zu..%zu", label, picked->name,
                         (unsigned)picked->vector, picked_lo, picked_hi);
            }
        } else {
            cstr_fmt(out, cap, "%s=%s @%zu..%zu", label, picked->name, picked_lo, picked_hi);
        }
    }
    scratch_end(sc);
    marshal_handle_free(h);
}

static const char *match_known_region(const CrashReport *cr, u64 lo, u64 hi,
                                      u64 *base_out, u64 *size_out) {
    KnownCrashRegion known[3];
    crash_known_regions(cr, known);
    for (int i = 0; i < 3; i++) {
        if (!known[i].addr || !known[i].size) continue;
        u64 klo = known[i].addr, khi = klo + known[i].size - 1;
        if (lo >= klo && hi <= khi) {
            if (base_out) *base_out = klo;
            if (size_out) *size_out = known[i].size;
            return known[i].name;
        }
    }
    return NULL;
}

static void format_fault_analysis(const CrashReport *cr, const char *runner_schema,
                                  char *out, usize cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    if (!cr || cr->magic != CRASH_REPORT_MAGIC) return;

    if (cr->kind == 1) {
        if (cr->region_lo && cr->region_hi >= cr->region_lo) {
            u64 reg_size = cr->region_hi - cr->region_lo + 1;
            u64 kbase = 0, ksize = 0;
            const char *rname = match_known_region(cr, cr->region_lo, cr->region_hi, &kbase, &ksize);
            if (!rname) rname = "local/other";
            i64 off = (i64)(cr->fault_addr - cr->region_lo);
            char oob[96] = "";
            if (cr->fault_addr > cr->region_hi) {
                u64 past = cr->fault_addr - (cr->region_hi + 1);
                cstr_fmt(oob, sizeof(oob), "+%lluB past end", (u64)past);
            } else if (cr->fault_addr < cr->region_lo) {
                u64 before = cr->region_lo - cr->fault_addr;
                cstr_fmt(oob, sizeof(oob), "-%lluB before start", (u64)before);
            } else if (cr->access_size > 0 && cr->fault_addr + cr->access_size - 1 > cr->region_hi) {
                u64 past = (cr->fault_addr + cr->access_size - 1) - cr->region_hi;
                cstr_fmt(oob, sizeof(oob), "straddles end by %lluB", (u64)past);
            }
            char fhint[128] = "";
            if (cstr_eq(rname, "AppState")) {
                describe_appstate_field(runner_schema, cr->state_bytes,
                                        (i64)(cr->fault_addr - cr->state_addr), fhint, sizeof(fhint));
            }
            if (fhint[0] && oob[0])
                cstr_fmt(out, cap, "region=%s (%lluB) access=%lluB offset=%+lld (%s; %s)",
                         rname, (u64)reg_size, (u64)cr->access_size, (i64)off, oob, fhint);
            else if (oob[0])
                cstr_fmt(out, cap, "region=%s (%lluB) access=%lluB offset=%+lld (%s)",
                         rname, (u64)reg_size, (u64)cr->access_size, (i64)off, oob);
            else
                cstr_fmt(out, cap, "region=%s (%lluB) access=%lluB offset=%+lld",
                         rname, (u64)reg_size, (u64)cr->access_size, (i64)off);
        } else if (cr->fault_addr < 4096) {
            cstr_fmt(out, cap, "invalid/NULL pointer 0x%llx (access=%lluB)",
                     (u64)cr->fault_addr, (u64)cr->access_size);
        } else {
            cstr_fmt(out, cap, "invalid pointer 0x%llx (access=%lluB)",
                     (u64)cr->fault_addr, (u64)cr->access_size);
        }
        return;
    }

    const char *reason = os_crash_si_code_desc(cr->sig, cr->si_code);
    char addr_desc[160] = "";
    if (cr->kind == 2 || cr->kind == 3) {
        if (cr->fault_addr == 0) {
            cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0x0 (NULL dereference)");
        } else if (cr->fault_addr == (u64)-2) {
            cstr_fmt(addr_desc, sizeof(addr_desc),
                     "addr=0xfffffffffffffffe (TCC bounds INVALID_POINTER on out-of-bounds access)");
        } else if (cr->fault_addr < 4096) {
            cstr_fmt(addr_desc, sizeof(addr_desc),
                     "addr=0x%llx (NULL+%llu struct/array offset)",
                     (u64)cr->fault_addr, (u64)cr->fault_addr);
        } else {
            const char *near = NULL;
            i64 rel = 0;
            u64 rsz = 0;
            KnownCrashRegion known[3];
            crash_known_regions(cr, known);
            for (int i = 0; i < 3; i++) {
                if (!known[i].addr || !known[i].size) continue;
                i64 d = (i64)(cr->fault_addr - known[i].addr);
                if (d >= -(i64)MB(1) && d <= (i64)(known[i].size + MB(1))) {
                    near = known[i].name;
                    rel = d;
                    rsz = known[i].size;
                    break;
                }
            }
            if (near) {
                cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0x%llx (%s%+lld, region=%lluB)",
                         (u64)cr->fault_addr, near, (i64)rel, (u64)rsz);
            } else {
                cstr_fmt(addr_desc, sizeof(addr_desc), "addr=0x%llx", (u64)cr->fault_addr);
            }
        }
    }
    if (reason && addr_desc[0]) cstr_fmt(out, cap, "%s; %s", reason, addr_desc);
    else if (reason) cstr_fmt(out, cap, "%s", reason);
    else if (addr_desc[0]) cstr_fmt(out, cap, "%s", addr_desc);
}

static void format_trigger_context(u64 tick, char *out, usize cap) {
    if (!out || !cap) return;
    out[0] = '\0';
    if (g_rt.sup.history_len <= 0 || g_rt.sup.history_total == 0) {
        if (tick) cstr_fmt(out, cap, "tick=%llu", (u64)tick);
        return;
    }
    int last = (g_rt.sup.history_head + INPUT_HISTORY_MAX - 1) % INPUT_HISTORY_MAX;
    const FrameInput *in = &g_rt.sup.history_ring[last];
    u64 t = tick ? tick : g_rt.sup.history_total;
    int pos = cstr_fmt(out, cap, "tick=%llu dt=%.1fms", (u64)t, (double)in->dt * 1000.0);
    int any = 0;
    if (in->mouse_went_down || in->mouse_went_up || in->mouse_held) {
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0,
                        " mouse=(%.0f,%.0f) down=0x%x held=0x%x",
                        (double)in->mouse_x, (double)in->mouse_y,
                        (unsigned)in->mouse_went_down, (unsigned)in->mouse_held);
        any = 1;
    }
    if (in->wheel_x != 0.0f || in->wheel_y != 0.0f) {
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0,
                        " wheel=(%.1f,%.1f)", (double)in->wheel_x, (double)in->wheel_y);
        any = 1;
    }
    char keys[48] = "";
    usize kw = 0;
    for (int k = 1; k < 128 && kw + 4 < sizeof(keys); k++) {
        if (!platform_key_mask_get(in->keys_went_down, k)) continue;
        if (kw) keys[kw++] = ',';
        if (k >= 33 && k <= 126) keys[kw++] = (char)k;
        else kw += (usize)cstr_fmt(keys + kw, sizeof(keys) - kw, "#%d", k);
    }
    if (kw) {
        keys[kw] = '\0';
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " keys_down=%s", keys);
        any = 1;
    }
    if (in->text_len > 0) {
        u32 n = in->text_len < 24 ? in->text_len : 24;
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0,
                        " text=\"%.*s\"", (int)n, (const char *)in->text);
        any = 1;
    }
    if (in->resized) {
        pos += cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0,
                        " resized=%dx%d", in->screen_w, in->screen_h);
        any = 1;
    }
    if (!any) {
        cstr_fmt(out + pos, pos < (int)cap ? cap - (usize)pos : 0, " input=none");
    }
}

void host_format_fault_report(OutBuf *out, const char *header_line) {
    CrashOverlay *ov = &g_rt.sup.overlay;
    ov->reported = 1;
    if (header_line && header_line[0]) out_fmt(out, "%s\n", header_line);
    if (ov->raw_msg[0]) out_fmt(out, "  msg: %s\n", ov->raw_msg);
    else if (ov->summary[0]) out_fmt(out, "  msg: %s\n", ov->summary);
    if (ov->analysis[0]) out_fmt(out, "  analysis: %s\n", ov->analysis);
    if (ov->trigger[0]) out_fmt(out, "  trigger: %s\n", ov->trigger);
    if (ov->snippet_count > 0) {
        out_fmt(out, "  code:\n");
        for (int i = 0; i < ov->snippet_count; i++) {
            int ln = ov->snippet_line_no[i];
            out_fmt(out, "  %s %4d | %s\n",
                    ln == ov->src_line ? ">" : " ", ln, ov->snippet[i]);
        }
    }
    if (ov->bt_count > 0) {
        out_fmt(out, "  bt:\n");
        int limit = ov->bt_count < 8 ? ov->bt_count : 8;
        for (int i = 0; i < limit; i++) {
            out_fmt(out, "    %s\n", ov->bt_lines[i]);
        }
    }
    if (ov->is_runtime_crash) {
        if (ov->src_file[0] && ov->src_line > 0)
            out_fmt(out, "  next: inspect state | diff state | edit %s:%d then reload\n",
                    ov->src_file, ov->src_line);
        else
            out_fmt(out, "  next: inspect state | diff state | edit %s then reload\n",
                    g_rt.app_c_path[0] ? g_rt.app_c_path : "app.c");
    }
}

void host_fill_overlay_from_report(const CrashReport *cr, int status, const char *runner_schema) {
    CrashOverlay *ov = &g_rt.sup.overlay;
    MemoryZero(ov, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 1;
    ov->failed_gen = (cr && cr->gen) ? (int)cr->gen : g_rt.active_gen;
    ov->kept_gen = g_rt.active_gen;
    ov->tick = (cr && cr->tick) ? cr->tick : g_rt.sup.history_total;
    cstr_fmt(ov->kind, sizeof(ov->kind), "%s",
             (cr && cr->magic == CRASH_REPORT_MAGIC) ? crash_kind_name(cr->kind) : "exit");
    cstr_fmt(ov->title, sizeof(ov->title), "GUEST CRASH (exit %d) — host alive", status);

    const char *best_file = (cr && cr->file[0]) ? cr->file : g_rt.app_c_path;
    const char *best_func = (cr && cr->func[0]) ? cr->func : "?";
    int best_line = (cr && cr->line > 0) ? cr->line : 0;

    if (cr && cr->magic == CRASH_REPORT_MAGIC) {
        int fc = cr->frame_count;
        if (fc > CRASH_BT_MAX) fc = CRASH_BT_MAX;
#ifdef USE_LIBTCC_JIT
        u64 mod_offs[CRASH_BT_MAX];
        int mod_idx[CRASH_BT_MAX];
        int mod_count = 0;
        ModuleLocation locs[CRASH_BT_MAX];
        MemoryZero(locs, sizeof(locs));
        for (int i = 0; i < fc; i++) {
            if (cr->frames[i].is_module && cr->frames[i].module_offset != 0) {
                mod_offs[mod_count] = cr->frames[i].module_offset;
                mod_idx[mod_count]  = i;
                mod_count++;
            }
        }
        ModuleLocation sym_by_frame[CRASH_BT_MAX];
        MemoryZero(sym_by_frame, sizeof(sym_by_frame));
        if (mod_count > 0) {
            int gen_for_sym = cr->gen ? (int)cr->gen : g_rt.active_gen;
            module_symbolize(gen_for_sym, mod_offs, mod_count, locs);
            for (int m = 0; m < mod_count; m++) {
                sym_by_frame[mod_idx[m]] = locs[m];
            }
        }
#endif
        int have_primary = 0;
        int saw_module = 0;
        for (int i = 0; i < fc && ov->bt_count < MAX_BT_FRAMES; i++) {
            const CrashFrame *cf = &cr->frames[i];
            if (saw_module && !cf->is_module) break;
            if (cf->is_module) saw_module = 1;
            const char *fn = cf->func[0] ? cf->func : "?";
            const char *fl = cf->file[0] ? cf->file : "";
            int ln = cf->line;
#ifdef USE_LIBTCC_JIT
            if (sym_by_frame[i].func[0]) fn = sym_by_frame[i].func;
            if (sym_by_frame[i].file[0] && sym_by_frame[i].line > 0) {
                fl = sym_by_frame[i].file;
                ln = sym_by_frame[i].line;
            }
#endif
            if (!have_primary && cf->is_module && (ln > 0 || (fn[0] && cstr_cmp(fn, "?") != 0))) {
                if (fl[0] && ln > 0) {
                    best_file = fl;
                    best_line = ln;
                }
                if (fn[0] && cstr_cmp(fn, "?") != 0) best_func = fn;
                have_primary = 1;
            }
            if (cf->is_module) {
                if (fl[0] && ln > 0)
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]),
                             "#%d %.64s() at %.120s:%d (mod+0x%llx)", i, fn, fl, ln, (u64)cf->module_offset);
                else
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]),
                             "#%d %.64s() (mod+0x%llx)", i, fn, (u64)cf->module_offset);
            } else {
                if (fl[0] && ln > 0)
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]),
                             "#%d %.64s() at %.120s:%d (0x%llx)", i, fn, fl, ln, (u64)cf->raw_pc);
                else if (fn[0] && cstr_cmp(fn, "?") != 0)
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]),
                             "#%d %.120s (0x%llx)", i, fn, (u64)cf->raw_pc);
                else
                    cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]),
                             "#%d 0x%llx", i, (u64)cf->raw_pc);
            }
        }
        if (ov->bt_count == 0) {
            for (int i = 0; i < cr->bt_count && i < CRASH_BT_MAX && ov->bt_count < MAX_BT_FRAMES; i++) {
                cstr_fmt(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "%s", cr->bt[i]);
            }
        }

        cstr_fmt(ov->func, sizeof(ov->func), "%s", best_func);
        if (best_file[0] && best_line > 0) {
            jit_load_source_snippet(ov, best_file, best_line);
        } else {
            cstr_fmt(ov->src_file, sizeof(ov->src_file), "%s", best_file);
            ov->src_line = best_line;
        }
        format_fault_analysis(cr, runner_schema, ov->analysis, sizeof(ov->analysis));
        format_trigger_context(ov->tick, ov->trigger, sizeof(ov->trigger));

        const char *msg = cr->msg[0] ? cr->msg : crash_kind_name(cr->kind);
        cstr_fmt(ov->raw_msg, sizeof(ov->raw_msg), "%s", msg);
        if (ov->src_line > 0)
            cstr_fmt(ov->summary, sizeof(ov->summary), "%.220s in %.48s() at %.90s:%d",
                     msg, ov->func, ov->src_file, ov->src_line);
        else
            cstr_fmt(ov->summary, sizeof(ov->summary), "%.220s in %.48s() at %.90s",
                     msg, ov->func, ov->src_file);
    } else {
        cstr_fmt(ov->summary, sizeof(ov->summary), "Guest exited (status %d) — no crash report", status);
        format_trigger_context(ov->tick, ov->trigger, sizeof(ov->trigger));
    }

    char line[768];
    if (ov->analysis[0]) {
        cstr_fmt(line, sizeof(line),
                 "GUEST_CRASH gen=%d kind=%s tick=%llu loc=%s:%d func=%s analysis=\"%s\" msg=%s",
                 ov->failed_gen, ov->kind, (u64)ov->tick,
                 ov->src_file[0] ? ov->src_file : "?", ov->src_line,
                 ov->func[0] ? ov->func : "?", ov->analysis,
                 (cr && cr->msg[0]) ? cr->msg : ov->summary);
    } else {
        cstr_fmt(line, sizeof(line),
                 "GUEST_CRASH gen=%d kind=%s tick=%llu loc=%s:%d func=%s msg=%s",
                 ov->failed_gen, ov->kind, (u64)ov->tick,
                 ov->src_file[0] ? ov->src_file : "?", ov->src_line,
                 ov->func[0] ? ov->func : "?",
                 (cr && cr->msg[0]) ? cr->msg : ov->summary);
    }
    platform_emit_status(line);
}
