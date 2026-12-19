#!/usr/bin/env python3
"""Multi-plugin manifest, copy-out state, messaging, independent hot-reload, and fault-isolation test."""
import os
import re
import subprocess
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIN = ROOT / 'bin' / 'fastc'


def run_test():
    with tempfile.TemporaryDirectory() as tmp:
        app_dir = Path(tmp) / 'multi_app'
        alpha_dir = app_dir / 'plugins' / 'alpha'
        beta_dir = app_dir / 'plugins' / 'beta'
        alpha_dir.mkdir(parents=True)
        beta_dir.mkdir(parents=True)

        (app_dir / 'plugins.conf').write_text(
            '# Co-loaded auxiliary plugins\n'
            'plugin alpha plugins/alpha\n'
            'plugin beta plugins/beta\n'
        )

        # Plugin alpha: ticks counter, handles "boost" command, publishes outbox events.
        (alpha_dir / 'app_state.h').write_text(
            'typedef struct {\n'
            '    int32 ticks;\n'
            '    int32 boosts;\n'
            '} AppState;\n'
        )
        (alpha_dir / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'void plugin_setup(AppState *st, const HostAPI *host) {\n'
            '    st->ticks = 10;\n'
            '    st->boosts = 0;\n'
            '    if (host && host->plugin_publish) host->plugin_publish("alpha", "ready");\n'
            '}\n'
            'void plugin_tick(AppState *st, const HostAPI *host) {\n'
            '    (void)host;\n'
            '    st->ticks += 1;\n'
            '}\n'
            'void plugin_command(AppState *st, const HostAPI *host, const char *cmd) {\n'
            '    if (cmd && cmd[0] == \'b\') {\n'
            '        st->boosts += 5;\n'
            '        if (host && host->plugin_publish) host->plugin_publish("alpha", "boosted");\n'
            '    }\n'
            '}\n'
        )

        # Plugin beta: reads alpha via copy-out API and tracks cumulative sum.
        (beta_dir / 'app_state.h').write_text(
            'typedef struct {\n'
            '    int32 seen_alpha;\n'
            '    int32 reloads;\n'
            '} AppState;\n'
        )
        (beta_dir / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'typedef struct { int32 ticks; int32 boosts; } AlphaSnapshot;\n'
            'void plugin_setup(AppState *st, const HostAPI *host) {\n'
            '    (void)host;\n'
            '    st->seen_alpha = 0;\n'
            '    st->reloads = 0;\n'
            '}\n'
            'void plugin_on_reload(AppState *st, const HostAPI *host) {\n'
            '    (void)host;\n'
            '    st->reloads += 1;\n'
            '}\n'
            'void plugin_tick(AppState *st, const HostAPI *host) {\n'
            '    AlphaSnapshot snap = {0};\n'
            '    u64 sz = 0;\n'
            '    if (host && host->plugin_state_copy && host->plugin_state_copy("alpha", &snap, sizeof(snap), &sz)) {\n'
            '        st->seen_alpha = snap.ticks + snap.boosts;\n'
            '    }\n'
            '}\n'
        )

        # Primary app: queries both plugins via copy-out, sends command on button click, polls outbox.
        (app_dir / 'app_state.h').write_text(
            'typedef struct {\n'
            '    int32 plugin_total;\n'
            '    int32 alpha_ticks;\n'
            '    int32 alpha_boosts;\n'
            '    int32 beta_seen;\n'
            '    int32 beta_reloads;\n'
            '    int32 outbox_events;\n'
            '    int32 beta_bonus;\n'
            '    int32 gamma_value;\n'
            '} AppState;\n'
        )
        (app_dir / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'typedef struct { int32 ticks; int32 boosts; } AlphaSnap;\n'
            'typedef struct { int32 seen_alpha; int32 reloads; int32 bonus; } BetaSnapV2;\n'
            'void setup(App *app, AppState *st) {\n'
            '    (void)st;\n'
            '    app->window.event_driven = 1;\n'
            '}\n'
            'void draw(App *app, AppState *st) {\n'
            '    const HostAPI *h = app->host;\n'
            '    if (h && h->plugin_count) st->plugin_total = h->plugin_count();\n'
            '    UIWidget *root = ui_column(app, "root");\n'
            '    ui_begin(app, root);\n'
            '    UIWidget *btn = ui_button(app, "boost", "Boost Alpha");\n'
            '    btn->width = ui_px(120); btn->height = ui_px(28);\n'
            '    if (ui_clicked(app, btn) && h && h->plugin_send) {\n'
            '        h->plugin_send("alpha", "boost");\n'
            '    }\n'
            '    if (h && h->plugin_poll_outbox) {\n'
            '        char msg[64];\n'
            '        while (h->plugin_poll_outbox("alpha", msg, sizeof(msg))) {\n'
            '            st->outbox_events += 1;\n'
            '        }\n'
            '    }\n'
            '    AlphaSnap a = {0}; u64 asz = 0;\n'
            '    if (h && h->plugin_state_copy && h->plugin_state_copy("alpha", &a, sizeof(a), &asz)) {\n'
            '        st->alpha_ticks = a.ticks;\n'
            '        st->alpha_boosts = a.boosts;\n'
            '    }\n'
            '    BetaSnapV2 b = {0}; u64 bsz = 0;\n'
            '    if (h && h->plugin_state_copy && h->plugin_state_copy("beta", &b, sizeof(b), &bsz)) {\n'
            '        st->beta_seen = b.seen_alpha;\n'
            '        st->beta_reloads = b.reloads;\n'
            '        st->beta_bonus = bsz >= sizeof(BetaSnapV2) ? b.bonus : 0;\n'
            '    }\n'
            '    static i32 gval = 0; static u64 gsz = 0;\n'
            '    if (h && h->plugin_query && h->plugin_query("gamma", "val", &gval, sizeof(gval), &gsz) && gsz == sizeof(i32)) {\n'
            '        st->gamma_value = gval;\n'
            '    } else {\n'
            '        st->gamma_value = 0;\n'
            '    }\n'
            '    if (h && h->plugin_draw_pane) {\n'
            '        h->plugin_draw_pane("gamma", app, 0, 60, 200, 40, 0, 0);\n'
            '    }\n'
            '    ui_label(app, "status", "a=%d+%d b=%d r=%d bonus=%d ev=%d",\n'
            '             st->alpha_ticks, st->alpha_boosts, st->beta_seen,\n'
            '             st->beta_reloads, st->beta_bonus, st->outbox_events);\n'
            '    ui_end(app);\n'
            '}\n'
        )

        env = dict(os.environ, FASTC_NO_PROF='1')
        proc = subprocess.Popen(
            [str(BIN), '--app', str(app_dir), '--headless', '--no-watch'],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, env=env,
        )

        def cmd(line, expected='OK'):
            proc.stdin.write(line + '\n')
            proc.stdin.flush()
            lines = []
            while True:
                out = proc.stdout.readline()
                if not out or out == 'END\n':
                    break
                lines.append(out)
            res = ''.join(lines)
            assert res.startswith(expected), (line, res)
            return res

        def state_fields():
            return dict(re.findall(r'(\w+) = (-?\d+)', cmd('dump state')))

        try:
            # 1. Manifest loaded all 3 plugins.
            plist = cmd('plugins')
            assert 'OK plugins=3' in plist, plist
            assert 'PLUGIN slot=1 name=alpha abi=2 gen=1 state_bytes=8' in plist, plist
            assert 'PLUGIN slot=2 name=beta abi=2 gen=1 state_bytes=8' in plist, plist
            assert 'caps=setup,tick,command,bounds' in plist, plist
            assert 'caps=setup,on_reload,tick,bounds' in plist, plist

            # 2. Step 3 frames: alpha advances by +3, beta observes alpha via copy-out, outbox received "ready".
            cmd('step 1')
            base_ticks = int(state_fields()['alpha_ticks'])
            cmd('step 3')
            st = state_fields()
            assert st['plugin_total'] == '3', st
            assert int(st['alpha_ticks']) == base_ticks + 3 and st['alpha_boosts'] == '0', st
            assert int(st['beta_seen']) == base_ticks + 3 and st['beta_reloads'] == '0', st
            assert st['outbox_events'] == '1', st

            # 3. Click "Boost Alpha": sends command to alpha (+5 boosts), publishes "boosted" to outbox.
            cmd('input click-widget boost')
            cmd('step 1')
            st = state_fields()
            assert int(st['alpha_ticks']) >= base_ticks + 4 and st['alpha_boosts'] == '5', st
            assert st['outbox_events'] == '2', st
            cmd('step 1')
            st = state_fields()
            pre_reload_alpha = int(st['alpha_ticks'])
            assert int(st['beta_seen']) == pre_reload_alpha + 5, st

            # 4. Independently hot-reload ONLY plugin beta with a schema extension (+bonus field).
            (beta_dir / 'app_state.h').write_text(
                'typedef struct {\n'
                '    int32 seen_alpha;\n'
                '    int32 reloads;\n'
                '    int32 bonus;\n'
                '} AppState;\n'
            )
            (beta_dir / 'app.c').write_text(
                '#include "fastc.h"\n'
                '#include "app_state.h"\n'
                'typedef struct { int32 ticks; int32 boosts; } AlphaSnapshot;\n'
                'void plugin_setup(AppState *st, const HostAPI *host) { (void)st; (void)host; }\n'
                'void plugin_on_reload(AppState *st, const HostAPI *host) {\n'
                '    (void)host;\n'
                '    st->reloads += 1;\n'
                '    st->bonus = 100;\n'
                '}\n'
                'void plugin_tick(AppState *st, const HostAPI *host) {\n'
                '    AlphaSnapshot snap = {0};\n'
                '    u64 sz = 0;\n'
                '    if (host && host->plugin_state_copy && host->plugin_state_copy("alpha", &snap, sizeof(snap), &sz)) {\n'
                '        st->seen_alpha = snap.ticks + snap.boosts;\n'
                '    }\n'
                '}\n'
            )

            rel = cmd('reload plugin beta')
            assert 'OK plugin=beta slot=2 gen=2 state_migrated=1 state_bytes=12' in rel, rel

            plist2 = cmd('plugins')
            assert 'PLUGIN slot=0 name=multi_app abi=2 gen=1' in plist2, plist2
            assert 'PLUGIN slot=1 name=alpha abi=2 gen=1 state_bytes=8' in plist2, plist2
            assert 'PLUGIN slot=2 name=beta abi=2 gen=2 state_bytes=12' in plist2, plist2

            cmd('step 1')
            st2 = state_fields()
            # Alpha kept its state unbroken (no reset); beta migrated + got bonus=100, reloads=1.
            assert int(st2['alpha_ticks']) >= pre_reload_alpha + 1 and st2['alpha_boosts'] == '5', st2
            assert int(st2['beta_seen']) == int(st2['alpha_ticks']) + 5 and st2['beta_reloads'] == '1' and st2['beta_bonus'] == '100', st2

            # 5. Fault isolation: inject bounds OOB in alpha -> Guest dies, Host stays alive -> fix + reload recovers.
            (alpha_dir / 'app.c').write_text(
                '#include "fastc.h"\n'
                '#include "app_state.h"\n'
                'void plugin_setup(AppState *st, const HostAPI *host) { (void)st; (void)host; }\n'
                'void plugin_tick(AppState *st, const HostAPI *host) {\n'
                '    (void)host;\n'
                '    int arr[2] = {1, 2};\n'
                '    st->ticks += arr[st->ticks];\n'
                '}\n'
            )
            cmd('reload plugin alpha')
            crash = cmd('step 1', 'ERR')
            assert 'ERR runtime_crash' in crash and ('kind=bounds' in crash or 'TCC bounds INVALID_POINTER' in crash), crash
            st_line = cmd('status')
            assert 'guest_alive=0' in st_line and 'overlay=1' in st_line, st_line

            # Fix alpha and respawn/recover via reload.
            (alpha_dir / 'app.c').write_text(
                '#include "fastc.h"\n'
                '#include "app_state.h"\n'
                'void plugin_setup(AppState *st, const HostAPI *host) { (void)host; st->ticks = 10; st->boosts = 0; }\n'
                'void plugin_tick(AppState *st, const HostAPI *host) { (void)host; st->ticks += 1; }\n'
                'void plugin_command(AppState *st, const HostAPI *host, const char *cmd) {\n'
                '    (void)host;\n'
                '    if (cmd && cmd[0] == \'b\') st->boosts += 5;\n'
                '}\n'
            )
            respawn = cmd('reload')
            assert 'OK guest_respawned' in respawn, respawn
            plist3 = cmd('plugins')
            assert 'OK plugins=3' in plist3, plist3

            # 6. Dynamic live plugin load/query/draw_pane/reload/unload (Moldable Workbench contract).
            gamma_dir = app_dir / 'plugins' / 'gamma'
            gamma_dir.mkdir(parents=True)
            (gamma_dir / 'app_state.h').write_text(
                'typedef struct {\n'
                '    int32 answer;\n'
                '    int32 pad;\n'
                '} AppState;\n'
            )
            (gamma_dir / 'app.c').write_text(
                '#include "fastc.h"\n'
                '#include "app_state.h"\n'
                'void plugin_setup(AppState *st, const HostAPI *host) { (void)host; st->answer = 42; }\n'
                'void plugin_draw_pane(AppState *st, App *app, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked) {\n'
                '    (void)x; (void)y; (void)w; (void)h; (void)hovered; (void)locked;\n'
                '    ui_label(app, "gamma_pane", "Gamma pane answer=%d", st->answer);\n'
                '}\n'
                'i32 plugin_query(AppState *st, const HostAPI *host, const char *topic, void *dst, u64 cap, u64 *out_size) {\n'
                '    (void)host;\n'
                '    if (!topic || topic[0] != \'v\' || !dst || cap < sizeof(i32)) return 0;\n'
                '    *(i32 *)dst = st->answer;\n'
                '    if (out_size) *out_size = sizeof(i32);\n'
                '    return 1;\n'
                '}\n'
            )
            load_res = cmd('plugin load gamma plugins/gamma')
            assert 'OK plugin=gamma slot=3 gen=1' in load_res, load_res
            plist4 = cmd('plugins')
            assert 'OK plugins=4' in plist4 and 'draw_pane' in plist4 and 'query' in plist4, plist4
            cmd('step 1')
            assert state_fields()['gamma_value'] == '42', state_fields()
            layout_g = cmd('dump layout text')
            assert 'Gamma pane answer=42' in layout_g, layout_g

            # Live edit & reload gamma without touching primary app.
            (gamma_dir / 'app.c').write_text(
                '#include "fastc.h"\n'
                '#include "app_state.h"\n'
                'void plugin_setup(AppState *st, const HostAPI *host) { (void)host; st->answer = 42; }\n'
                'void plugin_on_reload(AppState *st, const HostAPI *host) { (void)host; st->answer = 99; }\n'
                'void plugin_draw_pane(AppState *st, App *app, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked) {\n'
                '    (void)x; (void)y; (void)w; (void)h; (void)hovered; (void)locked;\n'
                '    ui_label(app, "gamma_pane", "Gamma pane answer=%d", st->answer);\n'
                '}\n'
                'i32 plugin_query(AppState *st, const HostAPI *host, const char *topic, void *dst, u64 cap, u64 *out_size) {\n'
                '    (void)host;\n'
                '    if (!topic || topic[0] != \'v\' || !dst || cap < sizeof(i32)) return 0;\n'
                '    *(i32 *)dst = st->answer;\n'
                '    if (out_size) *out_size = sizeof(i32);\n'
                '    return 1;\n'
                '}\n'
            )
            rel_g = cmd('reload plugin gamma')
            assert 'OK plugin=gamma slot=3 gen=2 state_migrated=1' in rel_g, rel_g
            cmd('step 1')
            assert state_fields()['gamma_value'] == '99', state_fields()
            assert 'Gamma pane answer=99' in cmd('dump layout text')

            # Unload gamma dynamically; primary app gracefully clears gamma_value -> 0.
            unload_res = cmd('plugin unload gamma')
            assert 'OK unloaded slot=3' in unload_res, unload_res
            cmd('step 1')
            assert state_fields()['gamma_value'] == '0', state_fields()
            assert 'OK plugins=3' in cmd('plugins')
            cmd('host_stop')
        finally:
            try:
                proc.stdin.write('host_stop\n')
                proc.stdin.flush()
            except Exception:
                pass
            proc.stdin.close()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
            stderr = proc.stderr.read()
            assert proc.returncode == 0, stderr

    run_plugin_ui_restore_and_isolation_test()
    print('Multi-plugin manifest runtime: PASS')


def _start_fastc(app_dir, extra_env=None, extra_args=None):
    env = dict(os.environ)
    env['FASTC_NO_PROF'] = '1'
    if extra_env:
        env.update(extra_env)
    args = [str(BIN), '--app', str(app_dir), '--headless', '--no-watch', '--stdio']
    if extra_args:
        args.extend(extra_args)
    return subprocess.Popen(
        args,
        cwd=str(ROOT),
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        bufsize=1,
        env=env,
    )


def _send_cmd(proc, line):
    proc.stdin.write(line + '\n')
    proc.stdin.flush()
    out = []
    while True:
        ln = proc.stdout.readline()
        if not ln:
            raise AssertionError(f'EOF waiting for {line!r}; got={out}')
        if ln == 'END\n':
            break
        out.append(ln)
    return ''.join(out)


def _stop_fastc(proc):
    try:
        proc.stdin.write('host_stop\n')
        proc.stdin.flush()
    except Exception:
        pass
    try:
        proc.stdin.close()
    except Exception:
        pass
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
    stderr = proc.stderr.read()
    assert proc.returncode == 0, stderr


def run_plugin_ui_restore_and_isolation_test():
    """Verify plugin UI state (selected dropdown values + open dropdown menus)
    survives plugin reload, primary reload, guest_restart, and host_restart,
    and that two apps reusing the same plugin maintain isolated per-app state."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        shared_dir = tmp_path / 'shared_panel'
        app_a_dir = tmp_path / 'app_a'
        app_b_dir = tmp_path / 'app_b'
        shared_dir.mkdir(parents=True)
        (app_a_dir / 'plugins').mkdir(parents=True)
        (app_b_dir / 'plugins').mkdir(parents=True)

        # Shared reusable UI plugin with two live-preview dropdowns.
        (shared_dir / 'app_state.h').write_text(
            'typedef struct {\n'
            '    i32 mode;\n'
            '    i32 level;\n'
            '    i32 preview_mode;\n'
            '    i32 preview_level;\n'
            '} AppState;\n'
        )
        (shared_dir / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'static const char *const MODES[3] = { "Alpha", "Beta", "Gamma" };\n'
            'static const char *const LEVELS[2] = { "Low", "High" };\n'
            'void plugin_setup(AppState *st, const HostAPI *host) {\n'
            '    (void)host;\n'
            '    st->mode = 0;\n'
            '    st->level = 0;\n'
            '    st->preview_mode = 0;\n'
            '    st->preview_level = 0;\n'
            '}\n'
            'void plugin_draw_pane(AppState *st, App *app, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked) {\n'
            '    (void)x; (void)y; (void)w; (void)h; (void)hovered; (void)locked;\n'
            '    UIWidget *root = ui_column(app, "sp_root");\n'
            '    root->width = ui_fill(); root->height = ui_fill(); root->gap = 8;\n'
            '    ui_begin(app, root);\n'
            '    i32 live_m = Clamp(0, st->mode, 2);\n'
            '    UIWidget *mdd = ui_dropdown(app, "sp_mode", &st->mode, &live_m, MODES, 3);\n'
            '    mdd->width = ui_px(140); mdd->height = ui_px(26);\n'
            '    st->preview_mode = live_m;\n'
            '    i32 live_l = Clamp(0, st->level, 1);\n'
            '    UIWidget *ldd = ui_dropdown(app, "sp_level", &st->level, &live_l, LEVELS, 2);\n'
            '    ldd->width = ui_px(140); ldd->height = ui_px(26);\n'
            '    st->preview_level = live_l;\n'
            '    ui_label(app, "sp_summary", "Mode=%s Level=%s", MODES[Clamp(0, st->mode, 2)], LEVELS[Clamp(0, st->level, 1)]);\n'
            '    ui_end(app);\n'
            '}\n'
        )

        # Both apps link to the exact same shared plugin directory.
        os.symlink(shared_dir, app_a_dir / 'plugins' / 'shared_panel')
        os.symlink(shared_dir, app_b_dir / 'plugins' / 'shared_panel')

        for app_dir, title in ((app_a_dir, 'App A'), (app_b_dir, 'App B')):
            (app_dir / 'plugins.conf').write_text('plugin shared_panel plugins/shared_panel\n')
            (app_dir / 'app_state.h').write_text(
                'typedef struct {\n'
                '    i32 app_mode;\n'
                '    i32 app_level;\n'
                '} AppState;\n'
            )
            (app_dir / 'app.c').write_text(
                '#include "fastc.h"\n'
                '#include "app_state.h"\n'
                'typedef struct { i32 mode; i32 level; i32 preview_mode; i32 preview_level; } PanelSnap;\n'
                f'void setup(App *app, AppState *st) {{ (void)st; app->window.title = "{title}"; app->window.event_driven = 1; }}\n'
                'void draw(App *app, AppState *st) {\n'
                '    const HostAPI *h = app->host;\n'
                '    UIWidget *root = ui_column(app, "app_root");\n'
                '    root->width = ui_fill(); root->height = ui_fill();\n'
                '    ui_begin(app, root);\n'
                '    if (h && h->plugin_draw_pane) h->plugin_draw_pane("shared_panel", app, 10, 10, 300, 200, 1, 0);\n'
                '    ui_end(app);\n'
                '    PanelSnap ps = {0}; u64 psz = 0;\n'
                '    if (h && h->plugin_state_copy && h->plugin_state_copy("shared_panel", &ps, sizeof(ps), &psz)) {\n'
                '        st->app_mode = ps.mode;\n'
                '        st->app_level = ps.level;\n'
                '    }\n'
                '}\n'
            )

        # 1. App A: select Mode=Gamma (2), Level=High (1), then leave sp_mode dropdown OPEN.
        proc_a = _start_fastc(app_a_dir)
        try:
            _send_cmd(proc_a, 'step 2')
            assert 'Mode=Alpha Level=Low' in _send_cmd(proc_a, 'dump layout text')

            # Pick Gamma in sp_mode.
            assert _send_cmd(proc_a, 'input click-widget sp_mode').startswith('OK')
            _send_cmd(proc_a, 'step 1')
            assert _send_cmd(proc_a, 'input click-widget sp_mode:Gamma').startswith('OK')
            _send_cmd(proc_a, 'step 1')

            # Pick High in sp_level.
            assert _send_cmd(proc_a, 'input click-widget sp_level').startswith('OK')
            _send_cmd(proc_a, 'step 1')
            assert _send_cmd(proc_a, 'input click-widget sp_level:High').startswith('OK')
            _send_cmd(proc_a, 'step 1')
            assert 'Mode=Gamma Level=High' in _send_cmd(proc_a, 'dump layout text')

            # Re-open sp_mode dropdown and leave it open with keyboard highlight on option 1 (Beta).
            assert _send_cmd(proc_a, 'input click-widget sp_mode').startswith('OK')
            _send_cmd(proc_a, 'step 1')
            assert 'WIDGET "sp_mode:Beta"' in _send_cmd(proc_a, 'dump layout widgets')

            # 1a. Auxiliary plugin hot-reload must keep selected values AND keep sp_mode open!
            rel_p = _send_cmd(proc_a, 'reload plugin shared_panel')
            assert 'OK plugin=shared_panel slot=1 gen=2 state_migrated=1' in rel_p, rel_p
            _send_cmd(proc_a, 'step 1')
            assert 'Mode=Gamma Level=High' in _send_cmd(proc_a, 'dump layout text')
            assert 'WIDGET "sp_mode:Beta"' in _send_cmd(proc_a, 'dump layout widgets')

            # 1b. Primary app hot-reload must keep plugin state AND keep sp_mode open!
            rel_app = _send_cmd(proc_a, 'reload force')
            assert 'OK gen=2' in rel_app, rel_app
            _send_cmd(proc_a, 'step 1')
            assert 'Mode=Gamma Level=High' in _send_cmd(proc_a, 'dump layout text')
            assert 'WIDGET "sp_mode:Beta"' in _send_cmd(proc_a, 'dump layout widgets')

            # 1c. Guest restart (full snapshot restore + replay) must preserve plugin state AND open dropdown!
            gr = _send_cmd(proc_a, 'guest_restart')
            assert 'OK guest_restarted' in gr, gr
            _send_cmd(proc_a, 'step 1')
            assert 'Mode=Gamma Level=High' in _send_cmd(proc_a, 'dump layout text')
            assert 'WIDGET "sp_mode:Beta"' in _send_cmd(proc_a, 'dump layout widgets')

            # 1d. Host restart (execv handoff save + restore) must preserve plugin state AND open dropdown!
            hr = _send_cmd(proc_a, 'host_restart')
            assert 'OK host_restarting' in hr, hr
            # After execv, stdin/stdout stay connected to the new Host instance!
            _send_cmd(proc_a, 'step 1')
            txt_after_hr = _send_cmd(proc_a, 'dump layout text')
            w_after_hr = _send_cmd(proc_a, 'dump layout widgets')
            assert 'Mode=Gamma Level=High' in txt_after_hr, txt_after_hr
            assert 'WIDGET "sp_mode:Beta"' in w_after_hr, w_after_hr
        finally:
            _stop_fastc(proc_a)

        # 2. App B reusing the EXACT SAME shared_panel plugin starts clean (no pollution from App A)
        #    and maintains its own independent state (Mode=Beta, Level=Low, sp_level open).
        proc_b = _start_fastc(app_b_dir)
        try:
            _send_cmd(proc_b, 'step 2')
            txt_b0 = _send_cmd(proc_b, 'dump layout text')
            assert 'Mode=Alpha Level=Low' in txt_b0, txt_b0

            assert _send_cmd(proc_b, 'input click-widget sp_mode').startswith('OK')
            _send_cmd(proc_b, 'step 1')
            assert _send_cmd(proc_b, 'input click-widget sp_mode:Beta').startswith('OK')
            _send_cmd(proc_b, 'step 1')
            assert _send_cmd(proc_b, 'input click-widget sp_level').startswith('OK')
            _send_cmd(proc_b, 'step 1')
            assert 'Mode=Beta Level=Low' in _send_cmd(proc_b, 'dump layout text')
            assert 'WIDGET "sp_level:High"' in _send_cmd(proc_b, 'dump layout widgets')

            # Host restart on App B restores App B's own state, never App A's.
            assert 'OK host_restarting' in _send_cmd(proc_b, 'host_restart')
            _send_cmd(proc_b, 'step 1')
            assert 'Mode=Beta Level=Low' in _send_cmd(proc_b, 'dump layout text')
            assert 'WIDGET "sp_level:High"' in _send_cmd(proc_b, 'dump layout widgets')
        finally:
            _stop_fastc(proc_b)

    # 3. Real ManagerC graph plugin: dropdown choice + open dropdown survive guest_restart and host_restart.
    proc_m = _start_fastc(ROOT / 'apps' / 'managerc')
    try:
        _send_cmd(proc_m, 'step 3')
        # Open the pane view dropdown and select Graph.
        assert _send_cmd(proc_m, 'input click-widget p0_view').startswith('OK')
        _send_cmd(proc_m, 'step 1')
        assert _send_cmd(proc_m, 'input click-widget p0_view:Graph').startswith('OK')
        _send_cmd(proc_m, 'step 2')

        # In Graph plugin, switch style to Layered and leave gr_filter dropdown open.
        assert _send_cmd(proc_m, 'input click-widget gr_style').startswith('OK')
        _send_cmd(proc_m, 'step 1')
        assert _send_cmd(proc_m, 'input click-widget gr_style:Layered').startswith('OK')
        _send_cmd(proc_m, 'step 1')
        assert _send_cmd(proc_m, 'input click-widget gr_filter').startswith('OK')
        _send_cmd(proc_m, 'step 1')
        w0 = _send_cmd(proc_m, 'dump layout widgets')
        assert 'WIDGET "gr_style"' in w0 and 'label="Layered"' in w0, w0
        assert 'WIDGET "gr_filter:Own code only"' in w0, w0

        # Host restart ManagerC -> Graph must STILL be on Layered with gr_filter open
        # AND automatically re-request commit size history from the fresh Host!
        assert 'OK host_restarting' in _send_cmd(proc_m, 'host_restart')
        _send_cmd(proc_m, 'step 1')
        w1 = _send_cmd(proc_m, 'dump layout widgets')
        assert 'WIDGET "gr_style"' in w1 and 'label="Layered"' in w1, w1
        assert 'WIDGET "gr_filter:Own code only"' in w1, w1
        # Wait briefly for async git metadata + Graph's auto-triggered history scan.
        hist_ok = False
        for _ in range(40):
            _send_cmd(proc_m, 'step 1')
            h = _send_cmd(proc_m, 'project history')
            if 'available=1' in h or 'scanning=1' in h:
                hist_ok = True
                break
            time.sleep(0.05)
        assert hist_ok, f'Graph plugin did not re-request history after host_restart: {h}'
    finally:
        _stop_fastc(proc_m)

    # 4. Typed plugin_call, plugin_draw_header, plugin_draw_pane_ex (instance_id + want_redraw),
    #    and native multi-slot plugin Ctrl+Z/Ctrl+Y surviving guest_restart.
    with tempfile.TemporaryDirectory() as tmp2:
        t2 = Path(tmp2)
        plug_dir = t2 / 'plugins' / 'counter'
        plug_dir.mkdir(parents=True)
        (t2 / 'plugins.conf').write_text('plugin counter plugins/counter\n')
        (t2 / 'app_state.h').write_text(
            'typedef struct {\n'
            '    int32 last_rpc_sum;\n'
            '    int32 last_redraw;\n'
            '    int32 header_drawn;\n'
            '    int32 pad;\n'
            '} AppState;\n'
        )
        (t2 / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'void draw(App *app, AppState *st) {\n'
            '    UIWidget *root = ui_column(app, "root");\n'
            '    ui_begin(app, root);\n'
            '    if (app->host && app->host->plugin_call) {\n'
            '        i32 pair[2] = { 17, 25 };\n'
            '        i32 out = 0;\n'
            '        u64 out_sz = 0;\n'
            '        if (app->host->plugin_call("counter", 1, pair, sizeof pair, &out, sizeof out, &out_sz) && out_sz == sizeof out) {\n'
            '            st->last_rpc_sum = out;\n'
            '        }\n'
            '    }\n'
            '    UIWidget *hdr = ui_row(app, "hdr");\n'
            '    hdr->height = ui_px(32);\n'
            '    ui_begin(app, hdr);\n'
            '    if (app->host && app->host->plugin_draw_header) {\n'
            '        PluginPaneHeaderParams hp = { .instance_id = 3, .pane_x = 0, .pane_y = 0, .pane_w = 400, .middle_budget = 300, .is_primary = 1 };\n'
            '        st->header_drawn = app->host->plugin_draw_header("counter", app, &hp);\n'
            '    }\n'
            '    ui_end(app);\n'
            '    if (app->host && app->host->plugin_draw_pane_ex) {\n'
            '        PluginPaneParams pp = { .x = 0, .y = 32, .w = 400, .h = 200, .instance_id = 3, .is_primary = 1, .can_interact = 1 };\n'
            '        app->host->plugin_draw_pane_ex("counter", app, &pp);\n'
            '        st->last_redraw = pp.want_redraw;\n'
            '    }\n'
            '    ui_end(app);\n'
            '}\n'
        )
        (plug_dir / 'app_state.h').write_text(
            'typedef struct {\n'
            '    int32 inst_val[8];\n'
            '} AppState;\n'
        )
        (plug_dir / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'void plugin_setup(AppState *st, const HostAPI *host) {\n'
            '    (void)host;\n'
            '    st->inst_val[3] = 5;\n'
            '}\n'
            'i32 plugin_call(AppState *st, const HostAPI *host, u32 op, const void *in, u64 in_sz, void *out, u64 out_cap, u64 *out_sz) {\n'
            '    (void)st; (void)host;\n'
            '    if (op == 1 && in && in_sz == sizeof(i32) * 2 && out && out_cap >= sizeof(i32)) {\n'
            '        const i32 *p = (const i32 *)in;\n'
            '        *(i32 *)out = p[0] + p[1];\n'
            '        if (out_sz) *out_sz = sizeof(i32);\n'
            '        return 1;\n'
            '    }\n'
            '    return 0;\n'
            '}\n'
            'i32 plugin_draw_header(AppState *st, App *app, PluginPaneHeaderParams *p) {\n'
            '    u32 id = p->instance_id < 8 ? p->instance_id : 0;\n'
            '    UIWidget *btn = ui_button(app, "cnt_inc", "Inc (%d)", st->inst_val[id]);\n'
            '    btn->width = ui_px(100);\n'
            '    btn->height = ui_px(24);\n'
            '    if (ui_clicked(app, btn)) {\n'
            '        undo_push(app, &st->inst_val[id], sizeof(st->inst_val[id]));\n'
            '        st->inst_val[id] += 1;\n'
            '        undo_commit(app);\n'
            '    }\n'
            '    return 1;\n'
            '}\n'
            'void plugin_draw_pane_ex(AppState *st, App *app, PluginPaneParams *p) {\n'
            '    u32 id = p->instance_id < 8 ? p->instance_id : 0;\n'
            '    ui_label(app, "cnt_lbl", "Instance %u val=%d", id, st->inst_val[id]);\n'
            '    p->want_redraw = (st->inst_val[id] > 5) ? 1 : 0;\n'
            '}\n'
        )
        proc_c = _start_fastc(t2)
        try:
            _send_cmd(proc_c, 'step 2')
            st_txt = _send_cmd(proc_c, 'dump state')
            assert 'last_rpc_sum = 42' in st_txt, st_txt
            assert 'header_drawn = 1' in st_txt, st_txt
            assert 'last_redraw = 0' in st_txt, st_txt
            assert 'Instance 3 val=5' in _send_cmd(proc_c, 'dump layout text')
            assert 'caps=setup,call,draw_pane,draw_header,bounds' in _send_cmd(proc_c, 'plugins')

            # Click inline header button -> plugin increments inst_val[3] to 6 & sets want_redraw=1.
            assert _send_cmd(proc_c, 'input click-widget cnt_inc').startswith('OK')
            _send_cmd(proc_c, 'step 1')
            assert 'Instance 3 val=6' in _send_cmd(proc_c, 'dump layout text')
            assert 'last_redraw = 1' in _send_cmd(proc_c, 'dump state')

            # Restart Guest -> plugin undo history must survive and Ctrl+Z must undo back to 5!
            assert 'OK guest_restarted' in _send_cmd(proc_c, 'guest_restart')
            _send_cmd(proc_c, 'step 1')
            assert 'Instance 3 val=6' in _send_cmd(proc_c, 'dump layout text')
            _send_cmd(proc_c, 'input keydown ctrl')
            _send_cmd(proc_c, 'input key z')
            _send_cmd(proc_c, 'step 1')
            _send_cmd(proc_c, 'input keyup ctrl')
            _send_cmd(proc_c, 'step 1')
            assert 'Instance 3 val=5' in _send_cmd(proc_c, 'dump layout text')
            assert 'last_redraw = 0' in _send_cmd(proc_c, 'dump state')

            # Ctrl+Y redoes back to 6!
            _send_cmd(proc_c, 'input keydown ctrl')
            _send_cmd(proc_c, 'input key y')
            _send_cmd(proc_c, 'step 1')
            _send_cmd(proc_c, 'input keyup ctrl')
            _send_cmd(proc_c, 'step 1')
            assert 'Instance 3 val=6' in _send_cmd(proc_c, 'dump layout text')
        finally:
            _stop_fastc(proc_c)

    # 8. Dynamic plugin scaling past the legacy 7-plugin cap (load 10 plugins dynamically!).
    with tempfile.TemporaryDirectory(prefix='fastc_many_plugins_') as tmp3:
        t3 = Path(tmp3)
        (t3 / 'app_state.h').write_text('typedef struct { int32 count; int32 pad; } AppState;\n')
        (t3 / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'void draw(App *app, AppState *st) {\n'
            '    st->count = (app->host && app->host->plugin_count) ? app->host->plugin_count() : 0;\n'
            '    ui_label(app, "lbl", "Plugins: %d", st->count);\n'
            '}\n'
        )
        pdir = t3 / 'plugins' / 'tiny'
        pdir.mkdir(parents=True)
        (pdir / 'app_state.h').write_text('typedef struct { int32 v; int32 p; } AppState;\n')
        (pdir / 'app.c').write_text(
            '#include "fastc.h"\n'
            '#include "app_state.h"\n'
            'void plugin_setup(AppState *st, const HostAPI *host) { (void)host; st->v = 1; }\n'
        )
        proc_d = _start_fastc(t3)
        try:
            _send_cmd(proc_d, 'step 1')
            for i in range(10):
                res = _send_cmd(proc_d, f'plugin load p{i} {pdir}')
                assert res.startswith('OK '), f'failed loading p{i}: {res}'
            plist_many = _send_cmd(proc_d, 'plugins')
            assert 'OK plugins=11' in plist_many, plist_many
            _send_cmd(proc_d, 'step 1')
            assert 'count = 11' in _send_cmd(proc_d, 'dump state')
        finally:
            _stop_fastc(proc_d)

    # 9. Host Control panel, structured event log, exact diagnostics, live embedded Tetris preview,
    #    and Command Palette app entries in ManagerC.
    proc_m = _start_fastc(ROOT / 'apps' / 'managerc')
    try:
        _send_cmd(proc_m, 'step 2')
        apps_txt = _send_cmd(proc_m, 'apps')
        assert 'apps/tetris' in apps_txt and 'apps/demo' in apps_txt, apps_txt

        # Exact error diagnostic for nonexistent preview path (never "Something went wrong").
        bad_pv = _send_cmd(proc_m, 'apps preview apps/does_not_exist_xyz')
        assert 'ERR preview_failed' in bad_pv and 'does_not_exist_xyz' in bad_pv, bad_pv
        assert 'something went wrong' not in bad_pv.lower(), bad_pv

        # Event log records plugin loads, launch, and exact error.
        log_txt = _send_cmd(proc_m, 'apps log')
        assert '[INFO] plugin:' in log_txt and '[ERROR] preview:' in log_txt, log_txt

        # Open Host Control panel via toolbar button -> 0 layout issues, lists tetris.
        assert _send_cmd(proc_m, 'input click-widget host_control_toggle').startswith('OK')
        _send_cmd(proc_m, 'step 2')
        audit_hc = _send_cmd(proc_m, 'audit layout')
        assert 'OK issues=0' in audit_hc, audit_hc
        hc_text = _send_cmd(proc_m, 'dump layout text')
        assert 'Host Event Log' in hc_text and 'tetris' in hc_text, hc_text

        # Load Tetris live into embedded preview panel and switch to Applet Preview tab -> 0 layout issues.
        ok_pv = _send_cmd(proc_m, 'apps preview apps/tetris')
        assert 'OK preview_loaded' in ok_pv, ok_pv
        # Open Command Palette (Ctrl+Shift+P), search "Preview tetris", activate it.
        _send_cmd(proc_m, 'input keydown ctrl')
        _send_cmd(proc_m, 'input keydown shift')
        _send_cmd(proc_m, 'input key p')
        _send_cmd(proc_m, 'step 1')
        _send_cmd(proc_m, 'input keyup shift')
        _send_cmd(proc_m, 'input keyup ctrl')
        _send_cmd(proc_m, 'input text Preview tetris')
        _send_cmd(proc_m, 'step 1')
        pal_text = _send_cmd(proc_m, 'dump layout text')
        assert 'App: Preview tetris in Live Panel' in pal_text, pal_text
        _send_cmd(proc_m, 'input key enter')
        step_pv = _send_cmd(proc_m, 'step 3')
        assert step_pv.startswith('OK'), f'step 3 failed: {step_pv}\nfault: {_send_cmd(proc_m, "fault")}'
        audit_pv = _send_cmd(proc_m, 'audit layout')
        assert 'OK issues=0' in audit_pv, f'{audit_pv}\nfault: {_send_cmd(proc_m, "fault")}'
        pv_text = _send_cmd(proc_m, 'dump layout text')
        assert 'TETRIS' in pv_text and 'HOLD' in pv_text and 'NEXT' in pv_text, pv_text

        # Preview apps/demo, click + Increment inside the live panel, then Restart -> counter resets to 0.
        assert 'OK preview_loaded' in _send_cmd(proc_m, 'apps preview apps/demo')
        _send_cmd(proc_m, 'step 2')
        demo_txt = _send_cmd(proc_m, 'dump layout text')
        assert 'Counter: 0' in demo_txt, demo_txt
        # Find '+ Increment' coordinates inside the composited preview and click it.
        inc_pos = None
        for line in demo_txt.splitlines():
            if '"+ Increment"' in line:
                parts = line.split()
                inc_pos = (int(parts[1]) + 20, int(parts[2]) + 6)
                break
        assert inc_pos is not None, demo_txt
        _send_cmd(proc_m, f'input click {inc_pos[0]} {inc_pos[1]}')
        _send_cmd(proc_m, 'step 2')
        assert 'Counter: 1' in _send_cmd(proc_m, 'dump layout text')
        # Restart via header button -> resets AppState fresh back to Counter: 0.
        assert _send_cmd(proc_m, 'input click-widget Restart').startswith('OK')
        _send_cmd(proc_m, 'step 2')
        assert 'Counter: 0' in _send_cmd(proc_m, 'dump layout text')
        log_after = _send_cmd(proc_m, 'apps log')
        assert "Restarted live preview 'demo'" in log_after, log_after
    finally:
        _stop_fastc(proc_m)


if __name__ == '__main__':
    run_test()
