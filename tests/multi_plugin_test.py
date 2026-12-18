#!/usr/bin/env python3
"""Multi-plugin manifest, copy-out state, messaging, independent hot-reload, and fault-isolation test."""
import os
import re
import subprocess
import tempfile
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

    print('Multi-plugin manifest runtime: PASS')


if __name__ == '__main__':
    run_test()
