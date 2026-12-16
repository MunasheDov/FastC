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
import signal
import socket
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
SCRATCH = Path('/tmp/prospero-1000/20261215-183301-2336')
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
 st->held += key_is_held(&app->input, 'a');
 app->text.size = 17 + st->ticks % 9;
 app->window.size.x = 640 + st->ticks;
 app->window.size.y = 480;
 { float samples[8] = {0}; st->audio += app->host->audio_push(samples, 4, 2); }
 if (st->crash) { volatile int index = 100000; st->values[index] = 42; }
}
'''

class Host:
    def __init__(self, directory, split=True):
        self.directory = directory
        parent, child = socket.socketpair()
        self.sock = parent
        self.buf = b''
        self.log = open(directory / ('split.log' if split else 'local.log'), 'wb')
        self.proc = subprocess.Popen([str(ROOT / 'bin/fastc'), '--app', str(directory),
            '--headless', '--no-watch', '--stdio', '--split' if split else '--no-split',
            '--status-out', str(directory / 'status.log')], cwd=ROOT, stdin=child,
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
    result = h.ok('eval sb_s64(out, st->ticks); sb_cstr(out, ","); sb_s64(out, st->presses); sb_cstr(out, ","); sb_s64(out, st->releases); sb_cstr(out, ","); sb_s64(out, st->held); sb_cstr(out, ","); sb_s64(out, st->audio);')
    match = re.search(r'(\d+),(\d+),(\d+),(\d+),(\d+)', result)
    assert match, result
    return tuple(map(int, match.groups()))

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
    finally:
        h.close()

def crash(directory, split):
    (directory / 'app.c').write_text(APP.replace('if (st->crash)', 'if (st->ticks == 4)'))
    h = Host(directory, split)
    try:
        h.ok('step 3')
        state = h.ok('dump state')
        reply = h.command('step 1')
        assert 'ERR ' in reply and 'DONE' not in reply, reply
        if split:
            reply = h.command('guest_restart')
            assert 'ERR ' in reply and 'DONE' not in reply, reply
        else:
            assert h.ok('dump state') == state, 'failed frame leaked partial state'
    finally:
        h.close()

def main():
    SCRATCH.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='recovery-', dir=SCRATCH) as tmp:
        directory = Path(tmp)
        (directory / 'app_state.h').write_text(STATE)
        (directory / 'app.c').write_text(APP)
        normal(directory)
        crash(directory, True)
        crash(directory, False)
    print('recovery integration: PASS')

if __name__ == '__main__':
    main()
