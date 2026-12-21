#!/usr/bin/env python3
"""Bounded stdio/socketpair recovery integration tests. Run: make test-recovery.

The headless loop also draws autonomously; only explicitly stepped 125ms frames
mutate counters/settings/audio, while key edges are counted on every frame.
This makes exact snapshots independent of scheduling without sleeps.
History exhaustion and malformed restore IPC are not covered by this suite.
"""
import os
from pathlib import Path
import re
import select
import shutil
import signal
import socket
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
STATE = '''typedef struct AppState { int ticks; int presses; int releases; int held; int audio; int crash; int values[2]; } AppState;
'''
APP = '''#include "fastc.h"
#include "app_state.h"
void setup(App *app, AppState *st) { app->window.title = "recovery fixture"; app->text.size = 17; }
void draw(App *app, AppState *st) {
 st->presses += key_went_down(&app->input, 'a');
 st->releases += key_went_up(&app->input, 'a');
 if (app->input.dt < 0.12f || app->input.dt > 0.13f) return;
 st->ticks++;
 st->values[1] = -st->ticks;
 st->held += key_is_held(&app->input, 'a');
 app->text.size = 17 + st->ticks % 9;
 app->window.size.x = 640 + st->ticks;
 app->window.size.y = 480;
 { float samples[8] = {0}; st->audio += app->host->audio_push(samples, 4, 2); }
 if (st->crash) { volatile int index = 100000; st->values[index] = 42; }
}
'''

class Host:
    def __init__(self, directory, bounds=True, env=None, exe=None):
        self.directory = directory
        parent, child = socket.socketpair()
        self.sock = parent
        self.buf = b''
        self.log = open(directory / 'split.log', 'wb')
        args = [str(exe or (ROOT / 'bin/fastc')), '--app', str(directory),
                '--headless', '--no-watch', '--stdio',
                '--status-out', str(directory / 'status.log')]
        if not bounds:
            args.append('--no-bounds')
        proc_env = dict(os.environ)
        if env:
            proc_env.update(env)
        self.proc = subprocess.Popen(args, cwd=ROOT, stdin=child, env=proc_env,
            stdout=subprocess.PIPE, stderr=self.log, start_new_session=True)
        child.close()
    def command(self, text):
        if re.fullmatch(r'step \d+', text):
            text += ' 125'
        self.sock.sendall((text + '\n').encode())
        deadline = time.monotonic() + 20
        while b'\nEND\n' not in self.buf:
            remaining = deadline - time.monotonic()
            assert remaining > 0, 'timeout: ' + text
            ready, _, _ = select.select([self.proc.stdout], [], [], remaining)
            assert ready, 'timeout: ' + text
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            if not chunk:
                self.log.flush()
                raise AssertionError('host exited: ' + text + '\n' + Path(self.log.name).read_text(errors='replace'))
            self.buf += chunk
        reply, self.buf = self.buf.split(b'\nEND\n', 1)
        result = reply.decode(errors='replace')
        print(text, '=>', result, flush=True)
        return result
    def ok(self, text):
        result = self.command(text)
        assert 'ERR ' not in result, result
        return result
    def close(self):
        self.sock.close()
        if self.proc.poll() is None:
            os.killpg(self.proc.pid, signal.SIGTERM)
            try:
                self.proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                os.killpg(self.proc.pid, signal.SIGKILL)
                self.proc.wait(timeout=3)
        self.proc.stdout.close()
        self.log.close()

def values(h):
    fields = dict(re.findall(r'(\w+) = (\d+)', h.ok('dump state')))
    return tuple(int(fields[k]) for k in ('ticks', 'presses', 'releases', 'held', 'audio'))

def inspect_state(h, state, command='inspect'):
    header, body = h.ok(command).split('\n', 1)
    assert re.search(r'\btick=\d+ gen=\d+\b', header), header
    assert body == state.split('\n', 1)[1], body
    return header

def normal(directory):
    h = Host(directory)
    try:
        h.ok('step 64')
        h.ok('input keydown a')
        h.ok('step 3')
        before = values(h)
        settings = h.ok('dump settings')
        state = h.ok('dump state')
        h.ok('guest_restart')
        assert h.ok('dump state') == state
        assert h.ok('dump settings') == settings
        assert values(h) == before
        assert before[4] == before[0] * 4, before
        h.ok('step 1')
        after = values(h)
        assert after[1] == before[1] and after[3] == before[3] + 1, (before, after)
        h.ok('input keyup a')
        h.ok('step 1')
        assert values(h)[2] == before[2] + 1
        status = h.ok('status')
        assert 'committed_tick=' in status and 'recovery_error_stage=none' in status
        plugs = h.ok('plugins')
        assert 'OK plugins=1' in plugs and 'abi=2' in plugs and 'caps=setup,bounds' in plugs, plugs
        assert 'ERR unknown_cmd' in h.command('eval st->ticks = 0;')
        h.ok('probe set 0 1 sb_cstr(out, "observed"); return st->ticks > 0;')
        h.ok('step 1')
        assert 'hits=1' in h.command('probe list')
        baseline = values(h)
        try:
            (directory / 'app.c').write_text('int invalid( {')
            assert 'compile_error' in h.command('reload force')
            h.ok('step 1')
            assert values(h)[0] == baseline[0] + 1
            (directory / 'app.c').write_text(APP)
            for bad_field, expect_err in (
                ('u8 *ptr_field', 'schema_has_pointer'),
                ('union { int a; float b; } bad_u', 'schema_has_union'),
            ):
                (directory / 'app_state.h').write_text(STATE.replace('int ticks;', bad_field + '; int ticks;'))
                assert expect_err in h.command('reload force')
            # Large arrays (>256B) and nested POD structs now validate and migrate cleanly.
            (directory / 'app_state.h').write_text(
                'typedef struct { u16 x; u16 y; } Pair;\n'
                + STATE.replace('int ticks;', 'int added; int ticks; u8 big[1024]; i32 big_i32[256]; Pair pair;')
            )
            h.ok('reload force')
            assert values(h)[0] == baseline[0] + 1
            migrated = h.ok('dump state')
            assert 'added = 0' in migrated and 'big[1024]' in migrated and 'pair.x = 0' in migrated, migrated
            inspect_state(h, migrated, 'inspect state')
        finally:
            (directory / 'app.c').write_text(APP)
            (directory / 'app_state.h').write_text(STATE)
    finally:
        h.close()

def crash(directory):
    (directory / 'app.c').write_text(APP.replace('if (st->crash)', 'if (st->ticks == 4)'))
    h = Host(directory)
    try:
        assert 'OK fault none' in h.ok('fault')
        h.ok('step 3')
        state = h.ok('dump state')
        reply = h.command('step 1')
        assert 'ERR ' in reply and 'DONE' not in reply, reply
        assert 'app.c:15' in reply and 'func=draw' in reply and 'kind=bounds' in reply, reply
        assert '^bcheck.c^' not in reply, reply
        assert '>   15 |' in reply, reply
        assert 'region=AppState (32B)' in reply and 'last_field=values[2]' in reply, reply
        assert '#0 draw() at ' in reply and 'app.c:15' in reply, reply
        assert 'guest_run' not in reply, reply
        # Subsequent step while Guest is already dead returns a terse 1-line error (no duplicate dump).
        dead_reply = h.command('step 1')
        assert dead_reply.startswith('ERR guest_dead') and 'code:' not in dead_reply, dead_reply
        assert 'hint=fault' in h.ok('status')
        fault_reply = h.ok('fault')
        assert 'OK fault kind=bounds' in fault_reply and 'app.c:15' in fault_reply, fault_reply
        assert 'region=AppState (32B)' in fault_reply and '>   15 |' in fault_reply, fault_reply
        committed = inspect_state(h, state)
        reply = h.command('guest_restart')
        assert 'ERR ' in reply and 'DONE' not in reply, reply
        assert 'region=AppState (32B)' in reply and '>   15 |' in reply, reply
        assert inspect_state(h, state, 'inspect state') == committed
    finally:
        h.close()

def fault_diagnostics(directory):
    (directory / 'app_state.h').write_text(
        'typedef struct AppState { int mode; int count; } AppState;\n'
    )
    # 1) Nested helper stack-array bounds fault + post-reload gen 2 symbolization.
    src_v1 = (
        '#include "fastc.h"\n'
        '#include "app_state.h"\n'
        'static int stack_helper(int idx) {\n'
        '    int local[2] = {1, 2};\n'
        '    return local[idx];\n'  # line 5
        '}\n'
        'void draw(App *app, AppState *st) {\n'
        '    if (key_went_down(&app->input, \'s\')) {\n'
        '        st->count = stack_helper(10);\n'  # line 9
        '    }\n'
        '}\n'
    )
    (directory / 'app.c').write_text(src_v1)
    h = Host(directory, bounds=True)
    try:
        h.ok('input key s')
        reply = h.command('step 1')
        assert 'ERR runtime_crash' in reply and 'kind=bounds' in reply, reply
        assert 'app.c:5' in reply and 'func=stack_helper' in reply, reply
        assert 'region=local/other (8B) access=4B offset=+40 (+32B past end)' in reply, reply
        assert 'keys_down=s' in reply, reply
        assert '>    5 |' in reply, reply
        assert '#0 stack_helper() at ' in reply and 'app.c:5' in reply, reply
        assert '#1 draw() at ' in reply and 'app.c:9' in reply, reply
        assert 'jit_safe_step' not in reply, reply
    finally:
        h.close()

    # 2) Post-reload gen 2 symbolization: shift lines and verify gen 2 reports NEW line.
    src_v2 = (
        '#include "fastc.h"\n'
        '#include "app_state.h"\n'
        'void draw(App *app, AppState *st) {\n'
        '    st->count++;\n'
        '}\n'
    )
    src_v3 = (
        '#include "fastc.h"\n'
        '#include "app_state.h"\n'
        '/* padding 1 */\n'
        '/* padding 2 */\n'
        '/* padding 3 */\n'
        'static int div_helper(int d) {\n'
        '    volatile int num = 42;\n'
        '    return num / d;\n'  # line 8
        '}\n'
        'void draw(App *app, AppState *st) {\n'
        '    if (key_went_down(&app->input, \'f\')) {\n'
        '        st->count = div_helper(0);\n'  # line 12
        '    }\n'
        '}\n'
    )
    (directory / 'app.c').write_text(src_v2)
    h = Host(directory, bounds=True)
    try:
        h.ok('step 1')
        (directory / 'app.c').write_text(src_v3)
        assert 'OK gen=2' in h.ok('reload force')
        h.ok('input key f')
        reply = h.command('step 1')
        assert 'ERR runtime_crash gen=2' in reply and 'kind=SIGFPE' in reply, reply
        assert 'app.c:8' in reply and 'func=div_helper' in reply, reply
        assert 'integer divide by zero (FPE_INTDIV)' in reply, reply
        assert '>    8 |' in reply, reply
        assert '#0 div_helper() at ' in reply and 'app.c:8' in reply, reply
        assert '#1 draw() at ' in reply and 'app.c:12' in reply, reply
    finally:
        h.close()

    # 3) SIGSEGV NULL+offset dereference with --no-bounds (verifies -g without -b).
    src_segv = (
        '#include "fastc.h"\n'
        '#include "app_state.h"\n'
        'static int deref_null(volatile int *p) {\n'
        '    return p[4];\n'  # line 4
        '}\n'
        'void draw(App *app, AppState *st) {\n'
        '    if (key_went_down(&app->input, \'n\')) {\n'
        '        st->count = deref_null((volatile int *)0);\n'  # line 8
        '    }\n'
        '}\n'
    )
    (directory / 'app.c').write_text(src_segv)
    h = Host(directory, bounds=False)
    try:
        h.ok('input key n')
        reply = h.command('step 1')
        assert 'ERR runtime_crash' in reply and 'kind=SIGSEGV' in reply, reply
        assert 'app.c:4' in reply and 'func=deref_null' in reply, reply
        assert 'SEGV_MAPERR' in reply and 'NULL+16' in reply, reply
        assert '>    4 |' in reply, reply
        assert '#0 deref_null() at ' in reply and 'app.c:4' in reply, reply
        assert '#1 draw() at ' in reply and 'app.c:8' in reply, reply
    finally:
        h.close()

    # 4) dump layout widgets + input click-widget tracks shifting button layouts cleanly.
    src_widget = (
        '#include "fastc.h"\n'
        '#include "app_state.h"\n'
        'void draw(App *app, AppState *st) {\n'
        '    UIWidget *root = ui_column(app, "root");\n'
        '    ui_begin(app, root);\n'
        '    for (int i = 0; i < st->count; i++) {\n'
        '        char k[8] = {\'p\', (char)(\'0\' + i), 0};\n'
        '        ui_label(app, k, "Line %d", i);\n'
        '    }\n'
        '    if (ui_clicked(app, ui_button(app, "bump", "Bump %d", st->count))) st->count++;\n'
        '    ui_end(app);\n'
        '}\n'
    )
    (directory / 'app.c').write_text(src_widget)
    h = Host(directory, bounds=True)
    try:
        h.ok('step 1')
        w = h.ok('dump layout widgets')
        assert 'WIDGET "bump"' in w and 'label="Bump 0"' in w, w
        for expected in (1, 2, 3):
            r = h.ok('input click-widget bump')
            assert 'OK click_widget=bump' in r, r
            h.ok('step 1')
            assert f'count = {expected}' in h.ok('dump state')
        assert 'ERR widget_not_found' in h.command('input click-widget nonexistent')
    finally:
        h.close()
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)

def undo_split(directory):
    (directory / 'app_state.h').write_text(
        'typedef struct AppState { int value; int extra; } AppState;\n'
    )
    (directory / 'app.c').write_text('''#include "fastc.h"
#include "app_state.h"
void draw(App *app, AppState *st) {
    if (key_went_down(&app->input, '1')) {
        undo_push(app, &st->value, sizeof(st->value));
        st->value += 10;
        undo_commit(app);
    }
    if (key_went_down(&app->input, '2')) {
        undo_push(app, &st->value, sizeof(st->value));
        st->value += 100;
        undo_commit(app);
    }
}
''')
    h = Host(directory)
    try:
        def val():
            return int(re.search(r'value = (-?\d+)', h.ok('dump state'))[1])
        def chord(key, shift=False):
            h.ok('input keydown ctrl')
            if shift:
                h.ok('input keydown shift')
            h.ok('input key ' + key)
            h.ok('step 1')
            if shift:
                h.ok('input keyup shift')
            h.ok('input keyup ctrl')
            h.ok('step 1')

        # Pre-checkpoint edits, cross checkpoint boundary, then post-checkpoint edit.
        h.ok('input key 1'); h.ok('step 1')
        h.ok('input key 2'); h.ok('step 1')
        assert val() == 110
        h.ok('step 64')
        h.ok('input key 1'); h.ok('step 1')
        assert val() == 120

        # Restart restores checkpoint + undo sidecar and replays post-checkpoint input.
        h.ok('guest_restart')
        assert val() == 120
        chord('z')
        assert val() == 110, 'post-checkpoint undo failed after guest_restart'
        chord('z')
        assert val() == 10, 'pre-checkpoint undo failed after guest_restart'
        chord('z')
        assert val() == 0
        chord('y')
        assert val() == 10
        chord('z', shift=True)
        assert val() == 110

        # Pause/rewind/replay preserves checkpoint undo sidecar.
        h.ok('pause')
        h.ok('rewind')
        h.ok('replay')
        h.ok('resume')
        assert val() == 110
        chord('z')
        assert val() == 10

        # Reload clears undo history; new edits after reload still undo cleanly.
        h.ok('reload force')
        assert val() == 10
        chord('z')
        assert val() == 10, 'undo history survived reload'
        h.ok('input key 2'); h.ok('step 1')
        assert val() == 110
        chord('z')
        assert val() == 10
    finally:
        h.close()
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)

def history_gap(directory):
    (directory / 'app_state.h').write_text('typedef struct AppState { int ticks; } AppState;\n')
    (directory / 'app.c').write_text('''#include "fastc.h"
#include "app_state.h"
void draw(App *app, AppState *st) { (void)app; st->ticks++; }
''')
    h = Host(directory, env={'FASTC_SNAPSHOT_INTERVAL': '2000'})
    try:
        # Initial snapshot is captured on tick 1; stepping 1205 frames overflows INPUT_HISTORY_MAX (1200).
        h.ok('step 1205')
        reply = h.command('guest_restart')
        assert 'ERR guest_restart_failed stage=history_gap' in reply, reply
        assert 'recovery_error_stage=history_gap' in h.ok('status')
    finally:
        h.close()
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)

def guest_api_polish(directory):
    (directory / 'app_state.h').write_text(
        'typedef struct AppState { int draws; int reloads; } AppState;\n'
    )
    (directory / 'app.c').write_text('''#include "fastc.h"
#include "app_state.h"
void setup(App *app, AppState *st) {
    (void)st;
    app->window.title = "Event Driven";
    app->window.event_driven = 1;
    app->text.size = 19;
}
void on_reload(App *app, AppState *st) {
    (void)app;
    st->reloads++;
}
void draw(App *app, AppState *st) {
    (void)app;
    st->draws++;
}
''')
    h = Host(directory)
    try:
        def fields():
            return dict(re.findall(r'(\w+) = (-?\d+)', h.ok('dump state')))
        assert 'caps=setup,on_reload,bounds' in h.ok('plugins')
        h.ok('step 1')
        before = int(fields()['draws'])
        assert int(fields()['reloads']) == 0
        # Event-driven app must stay idle without autonomous ticks.
        time.sleep(0.15)
        assert int(fields()['draws']) == before, 'event_driven app spun while idle'
        # Explicit step advances exactly once.
        h.ok('step 1')
        assert int(fields()['draws']) == before + 1
        # Live settings editing via set settings.
        s = h.ok('set settings text.size 24')
        assert 'text.size=24' in s and 'window.event_driven=1' in s, s
        s = h.ok('set settings window.size 900,700')
        assert 'window.size=900,700' in s, s
        s = h.ok('set settings window.title "Edited Title"')
        assert 'window.title=Edited Title' in s, s
        assert 'ERR invalid_setting' in h.command('set settings text.size -5')
        # on_reload fires on hot reload, not on guest_restart.
        h.ok('reload force')
        assert int(fields()['reloads']) == 1
        h.ok('guest_restart')
        assert int(fields()['reloads']) == 1
    finally:
        h.close()
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)

def host_binary_restart(directory):
    (directory / 'app_state.h').write_text('typedef struct AppState { int value; } AppState;\n')
    (directory / 'app.c').write_text('''#include "fastc.h"
#include "app_state.h"
void setup(App *app, AppState *st) { (void)st; app->window.event_driven = 1; }
void draw(App *app, AppState *st) {
    if (key_went_down(&app->input, '1')) {
        undo_push(app, &st->value, sizeof(st->value));
        st->value += 10;
    }
}
''')
    temp_exe = ROOT / 'bin' / f'.fastc-restart-test-{os.getpid()}'
    temp_new = ROOT / 'bin' / f'.fastc-restart-test-new-{os.getpid()}'
    state_home = directory / 'xdg_state'
    state_home.mkdir(exist_ok=True)
    shutil.copy2(ROOT / 'bin/fastc', temp_exe)
    h = Host(directory, exe=temp_exe, env={'XDG_STATE_HOME': str(state_home)})
    try:
        def val():
            return int(re.search(r'value = (-?\d+)', h.ok('dump state'))[1])
        orig_pid = h.proc.pid
        assert 'host_outdated=0' in h.ok('status')
        h.ok('input key 1'); h.ok('step 1')
        h.ok('input key 1'); h.ok('step 1')
        assert val() == 20

        # Atomically replace the running Host binary on disk (new inode).
        shutil.copy2(ROOT / 'bin/fastc', temp_new)
        os.replace(temp_new, temp_exe)
        deadline = time.monotonic() + 2.0
        st = ''
        while time.monotonic() < deadline:
            st = h.ok('status')
            if 'host_outdated=1' in st:
                break
            time.sleep(0.05)
        assert 'host_outdated=1' in st, st

        # Trigger state-preserving execv restart; same PID comes back with live state + undo.
        reply = h.ok('host_restart')
        assert 'OK host_restarting' in reply, reply
        deadline = time.monotonic() + 5.0
        st2 = ''
        while time.monotonic() < deadline:
            time.sleep(0.05)
            assert h.proc.poll() is None, 'restarted host exited unexpectedly'
            st2 = h.ok('status')
            if 'guest_alive=1' in st2 and 'host_outdated=0' in st2:
                break
        assert h.proc.pid == orig_pid
        assert 'host_outdated=0' in st2 and 'guest_alive=1' in st2, st2
        assert val() == 20, 'AppState did not survive host_restart'

        # Undo stack must also survive execv.
        h.ok('input keydown ctrl'); h.ok('input key z'); h.ok('step 1'); h.ok('input keyup ctrl')
        assert val() == 10, 'undo history did not survive host_restart'

        handoffs = list((state_home / 'fastc').glob('handoff-*.bin')) if (state_home / 'fastc').exists() else []
        assert not handoffs, f'stale handoff files left behind: {handoffs}'
    finally:
        h.close()
        for p in (temp_exe, temp_new):
            if p.exists():
                p.unlink()
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)

def layout_audit_and_hash(directory):
    (directory / 'app_state.h').write_text('typedef struct AppState { int mode; } AppState;\n')
    (directory / 'app.c').write_text('''#include "fastc.h"
#include "app_state.h"
void setup(App *app, AppState *st) { (void)st; app->window.event_driven = 1; }
void draw(App *app, AppState *st) {
    if (key_went_down(&app->input, '1')) st->mode = 1;
    if (key_went_down(&app->input, '2')) st->mode = 2;
    if (key_went_down(&app->input, '3')) st->mode = 3;
    DrawRect noclip = draw_rect(0, 0, 0, 0);
    app_rect(app, 0, 0, 1280, 800, draw_color(20, 22, 26, 255));
    if (st->mode == 0) {
        app_text(app, 20, 20, noclip, draw_color(230, 230, 230, 255), 0, "Clean A");
        app_text(app, 20, 50, noclip, draw_color(230, 230, 230, 255), 0, "Clean B");
    } else if (st->mode == 1) {
        /* Intentional overlapping text on the same layer */
        app_text(app, 20, 20, noclip, draw_color(230, 230, 230, 255), 0, "Overlap Alpha");
        app_text(app, 30, 22, noclip, draw_color(230, 230, 230, 255), 0, "Overlap Beta");
    } else if (st->mode == 2) {
        /* Covered by an opaque modal surface -> must NOT flag overlap */
        app_text(app, 20, 20, noclip, draw_color(230, 230, 230, 255), 0, "Under Modal");
        app_rect(app, 10, 10, 220, 80, draw_color(30, 34, 42, 255));
        app_text(app, 25, 22, noclip, draw_color(240, 240, 240, 255), 0, "Modal Title");
    } else if (st->mode == 3) {
        /* Duplicate sibling widget keys */
        ui_button(app, "dup_btn", "First");
        ui_button(app, "dup_btn", "Second");
    }
}
''')
    h = Host(directory)
    try:
        h.ok('step 1')
        h0 = h.ok('dump layout hash')
        h.ok('step 1')
        assert h.ok('dump layout hash') == h0, 'identical frame hash drifted'
        a0 = h.ok('audit layout')
        assert 'issues=0 ' in a0, a0

        h.ok('input key 1'); h.ok('step 1')
        h1 = h.ok('dump layout hash')
        assert h1 != h0, 'hash did not change on visual change'
        a1 = h.ok('audit layout')
        assert 'text_overlaps=1' in a1 and 'ISSUE text_overlap' in a1, a1

        h.ok('input key 2'); h.ok('step 1')
        a2 = h.ok('audit layout')
        assert 'issues=0 ' in a2 and 'text_overlaps=0' in a2, a2

        h.ok('input key 3'); h.ok('step 1')
        a3 = h.ok('audit layout')
        assert 'duplicates=1' in a3, a3
    finally:
        h.close()
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)

def window_geometry_persistence(directory):
    # This checks a real window manager's geometry, not headless layout.
    # Never use the developer's display implicitly during ordinary verification.
    if os.environ.get('FASTC_TEST_WINDOW_GEOMETRY') != '1':
        print('window geometry: SKIP (opt-in: FASTC_TEST_WINDOW_GEOMETRY=1)')
        return
    if not os.environ.get('DISPLAY'):
        raise RuntimeError('window geometry test requires an X11 DISPLAY')
    state_home = directory / 'xdg_win'
    wconf = state_home / 'fastc' / 'window.conf'
    wconf.parent.mkdir(parents=True, exist_ok=True)
    # Out-of-desktop & oversized geometry must clamp cleanly onto the workarea.
    wconf.write_text('x=-9999\ny=99999\nw=9999\nh=9999\nhas_pos=1\nmaximized=0\n')
    env = dict(os.environ, XDG_STATE_HOME=str(state_home), FASTC_NO_PROF='1')
    def run_gui(args, commands):
        p = subprocess.Popen(
            args, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, env=env,
        )
        replies = []
        try:
            def send(cmd):
                p.stdin.write((cmd + '\n').encode())
                p.stdin.flush()
                lines = []
                while True:
                    line = p.stdout.readline().decode()
                    if not line:
                        raise AssertionError(f'EOF on {cmd}')
                    if line.strip() == 'END':
                        break
                    lines.append(line)
                return ''.join(lines)
            for _ in range(50):
                if 'guest_alive=1' in send('status'):
                    break
                time.sleep(0.05)
            time.sleep(0.25)
            for cmd in commands:
                if cmd == '__WAIT_RESTART__':
                    for _ in range(60):
                        time.sleep(0.05)
                        st = send('status')
                        if 'guest_alive=1' in st and 'host_outdated=0' in st:
                            break
                    time.sleep(0.25)
                else:
                    replies.append(send(cmd))
            send('host_stop')
            p.wait(timeout=5)
        finally:
            if p.poll() is None:
                p.kill()
                p.wait(timeout=3)
        return replies

    run_gui([str(ROOT / 'bin/fastc'), '--app', 'apps/demo', '--no-host-watch', '--stdio'], ['step 1'])
    clamped = dict(line.split('=', 1) for line in wconf.read_text().splitlines() if '=' in line)
    assert int(clamped['x']) >= 0 and int(clamped['y']) >= 0, clamped
    assert 320 <= int(clamped['w']) <= 4096 and 240 <= int(clamped['h']) <= 4096, clamped

    # Normal geometry + maximized flag must survive host_restart without drift.
    wconf.write_text('x=140\ny=90\nw=960\nh=620\nhas_pos=1\nmaximized=3\n')
    run_gui([str(ROOT / 'bin/fastc'), '--app', 'apps/demo', '--no-host-watch', '--stdio'],
            ['step 1', 'host_restart', '__WAIT_RESTART__', 'step 1'])
    persisted = dict(line.split('=', 1) for line in wconf.read_text().splitlines() if '=' in line)
    assert persisted['maximized'] == '3', persisted
    assert persisted['w'] == '960' and persisted['h'] == '620', persisted
    assert persisted['x'] == '140' and persisted['y'] == '90', persisted

def main():
    with tempfile.TemporaryDirectory(prefix='fastc-recovery-') as tmp:
        directory = Path(tmp)
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)
        normal(directory)
        undo_split(directory)
        history_gap(directory)
        guest_api_polish(directory)
        host_binary_restart(directory)
        layout_audit_and_hash(directory)
        window_geometry_persistence(directory)
        # Autonomous ticks also advance between commands. Change on every tick.
        (directory / 'app.c').write_text('''#include "fastc.h"
#include "app_state.h"
void draw(App *app, AppState *st) { st->ticks++; st->values[1] = -st->ticks; }
''')
        h = Host(directory)
        try:
            h.ok('step 3')
            changes = h.ok('diff state')
            tick = int(re.search(r'to=(\d+)', changes)[1])
            assert f'ticks: {tick-1} -> {tick}' in changes, changes
            assert f'values[1]: {1-tick} -> {-tick}' in changes, changes
            assert 'values[0]' not in changes
            b = h.ok('pause')
            base, tip = map(int, re.search(r'base=(\d+) cursor=\d+ tip=(\d+)', b).groups())
            saved = h.ok('inspect')
            assert 'ERR' in h.command('step 1')
            assert 'ERR' in h.command(f'rewind {base-1}')
            assert f'cursor={base} tip={tip}' in h.ok('rewind')
            assert f'ticks = {base}\n' in h.ok('inspect')
            h.ok(f'replay {base+1}')
            assert f'ticks = {base+1}\n' in h.ok('inspect')
            h.ok('replay')
            assert h.ok('inspect') == saved
            h.ok('rewind')
            assert f'cursor={base} tip={base}' in h.ok('resume')
            h.ok('step 2')
            h.ok('guest_restart')
        finally:
            h.close()
        crash(directory)
        fault_diagnostics(directory)
    print('recovery integration: PASS')

if __name__ == '__main__':
    main()
