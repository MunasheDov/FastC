#!/usr/bin/env python3
"""Local, trusted-code FastC pilot. Run prepare, serve, then check from a trial or grade ROOT ID."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import select
import shlex
import signal
import socket
import subprocess
import tempfile
import time

HERE = Path(__file__).resolve()
REPO = HERE.parents[1]
FIX = REPO / 'tests/agent_pilot'
IDS = [n + arm for n in '1234' for arm in 'ABC']
PROMPTS = {
    '1': 'Demo: append a button keyed step to the actions row. Each press cycles step_size '
         '1 -> 2 -> 5 -> 1 as one undoable/redoable edit without changing counter. Keep '
         'increment/decrement using this step, and Reset clearing only counter, all independently undoable.',
    '2': 'ControlPad regression: changing a checkbox loses other settings. Fix the checkbox loop '
         'so sound/grid/labels change only their own bit, count one click, and undo/redo restores '
         'the complete mask without changing the click count. Preserve other behavior.',
    '3': 'ManagerC tokenize.h excerpt: make tok_color theme-relative for comments and punctuation '
         'in both themes. Blend text_muted toward text by 25% for comments and 75% for punctuation '
         '(RGB channels, floor final values; use text alpha). Preserve all other colors.',
    '4': 'MusicPlayer playlist sort excerpt: make mp_set_sort ignore redundant requests entirely '
         '(no undo or media call). Compare effective column, direction and date_mode. Negative '
         'set_date_mode keeps current mode. Same-column toggle_same still flips direction. '
         'For any real change preserve one undoable operation and notify set_sort once if present.',
}
# Each sequence runs from initial state. Expectations are literal, not computed by reference edits.
PUBLIC = {
    '1': [('increment step increment', dict(counter=3, step_size=2)),
          ('back', dict(counter=1, step_size=2)), ('back', dict(counter=1, step_size=1))],
    '2': [('labels', dict(toggles=7, clicks=1)), ('grid', dict(toggles=5, clicks=2)),
          ('back', dict(toggles=7, clicks=2))],
    '3': [('k0', dict(red=80, green=100, blue=120, alpha=200)),
          ('k1', dict(red=40, green=60, blue=80, alpha=200))],
    '4': [('date date', dict(sort_col=2, sort_desc=1, date_mode=1, calls=1, sent=21)),
          ('back', dict(sort_col=0, sort_desc=0, date_mode=0))],
}
EDGE = {
    '1': [('step step decrement', dict(counter=-5, step_size=5)),
          ('reset', dict(counter=0, step_size=5)), ('back', dict(counter=-5, step_size=5)),
          ('step', dict(counter=-5, step_size=1)), ('back forward', dict(counter=-5, step_size=1))],
    '2': [('sound', dict(toggles=2, clicks=1)), ('labels', dict(toggles=6, clicks=2)),
          ('sound back back', dict(toggles=2, clicks=3)), ('forward', dict(toggles=6, clicks=3))],
    '3': [('k3', dict(red=125, green=115, blue=109, alpha=255)),
          ('k4', dict(red=175, green=106, blue=47, alpha=255)),
          ('k2', dict(red=130, green=175, blue=255, alpha=255)),
          ('k5', dict(red=201, green=102, blue=17, alpha=255))],
    '4': [('mode', dict(date_mode=1, calls=1, sent=0)), ('name', dict(calls=1, date_mode=1)),
          ('header', dict(sort_desc=1, calls=2, sent=1)),
          ('header date name', dict(sort_col=0, sort_desc=0, calls=5, sent=0, date_mode=1))],
}


def fixture(n, ext):
    return (FIX / f'{n}.{ext}').read_text()


def editable(n):
    return 'app.c' if n in '12' else 'solution.h'


def files(n):
    result = {editable(n): fixture(n, 'c.in'), 'app_state.h': fixture(n, 'state')}
    if n in '34':
        result['app.c'] = fixture(n, 'driver')
    result['TASK'] = (PROMPTS[n] + '\nEdit only ' + editable(n) + '. Keep signatures and keys. '
                      'Work only in this directory; do not inspect runner, other trials or tests. '
                      'Use this command here for feedback:\npython3 ' + shlex.quote(str(HERE)) + ' check\n')
    return result


def prepare(root):
    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    if any(root.iterdir()):
        raise ValueError('need empty ROOT')
    for trial in IDS:
        folder = root / trial
        folder.mkdir()
        for name, text in files(trial[0]).items():
            (folder / name).write_text(text)


class Failed(Exception):
    pass


class Host:
    def __init__(self, root, n):
        self.tmp = tempfile.TemporaryDirectory(dir=root)
        self.dir = Path(self.tmp.name)
        self.n = n
        self.proc = None
        self.buffer = b''
        self.install(fixture(n, 'c.in'))

    def install(self, source):
        bundle = files(self.n)
        bundle[editable(self.n)] = source
        # Fresh AppState per generation, including when the host migrates old state.
        bundle['app.c'] = ('#define setup trial_setup\n#define draw trial_draw\n' +
                           bundle['app.c'] + '\n' + (FIX / 'reset.inc').read_text())
        for name, text in bundle.items():
            if name != 'TASK':
                (self.dir / name).write_text(text)

    def start(self):
        env = dict(os.environ, HOME=str(self.dir), XDG_STATE_HOME=str(self.dir), TMPDIR=str(self.dir))
        self.proc = subprocess.Popen([REPO / 'bin/fastc', '--headless', '--stdio', '--no-watch',
                                      '--app', self.dir, '--status-out', self.dir / 'status'],
                                     cwd=REPO, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, start_new_session=True)
        self.command('step 2')

    def command(self, cmd):
        p = self.proc
        p.stdin.write((cmd + '\n').encode())
        p.stdin.flush()
        while b'\nEND\n' not in self.buffer:
            left = self.deadline - time.monotonic()
            if left <= 0 or not select.select([p.stdout], [], [], left)[0]:
                raise TimeoutError
            chunk = os.read(p.stdout.fileno(), 65536)
            if not chunk or len(self.buffer) > 262144:
                raise OSError
            self.buffer += chunk
        data, _, self.buffer = self.buffer.partition(b'\nEND\n')
        text = data.decode(errors='replace')
        if not text.startswith('OK'):
            raise Failed(cmd + ': ' + text.replace(str(self.dir) + '/', '')[:400])
        return text

    def run(self, source, plan, row):
        self.deadline = time.monotonic() + 10
        if self.proc is None:
            start = time.monotonic()
            self.start()
            row['startup_ms'] = ms(start)
        self.install(source)
        start = time.monotonic()
        try:
            reply = self.command('reload force')
        finally:
            row['reload_ms'] = ms(start)
        row['reload'] = dict(re.findall(r'\b(gen|cached|bounds|state_migrated|migrate_ms)=([\d.]+)', reply))
        self.command('step 2')
        for keys, expected in plan:
            for key in keys.split():
                action = 'mouse-' + key if key in ('back', 'forward') else 'click-widget ' + key
                self.command('input ' + action)
                self.command('step 2')
            state = dict(re.findall(r'^(\w+) = (-?\d+)$', self.command('dump state'), re.M))
            for field, value in expected.items():
                actual = state.get(field, 'missing')
                if actual != str(value):
                    raise Failed(f'after {keys}: {field} expected {value}, got {actual}')
            row['passed'] += 1

    def close(self):
        p = self.proc
        if p:
            try:
                p.stdin.write(b'host_stop\n')
                p.stdin.flush()
                p.wait(timeout=1)
            except (OSError, subprocess.TimeoutExpired):
                if p.poll() is None:
                    os.killpg(p.pid, signal.SIGKILL)
                    p.wait()
            p.stdin.close()
            p.stdout.close()
        self.tmp.cleanup()


def ms(start):
    return round((time.monotonic() - start) * 1000, 3)


def snapshot(folder, n):
    base = files(n)
    if folder.is_symlink() or set(os.listdir(folder)) != set(base):
        raise Failed('unexpected trial files')
    for name, text in base.items():
        path = folder / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size > 65536:
            raise Failed('invalid trial file')
        data = path.read_bytes()
        if name == editable(n):
            source = data.decode()
        elif data != text.encode():
            raise Failed('changed protected file')
    return source


def run(root, trial, hosts=None, stage='check'):
    start = time.monotonic()
    n = trial[0]
    warm = hosts is not None
    host = hosts.get(trial) if warm else None
    row = dict(time_ns=time.time_ns(), trial=trial, stage=stage, persistent=warm,
               reused=bool(host), passed=0, outcome='error')
    message = 'PASS'
    try:
        source = snapshot(root / trial, n)
        row['sha256'] = hashlib.sha256(source.encode()).hexdigest()
        if not host:
            host = Host(root, n)
        host.run(source, EDGE[n] if stage == 'edge' else PUBLIC[n], row)
        row['outcome'] = 'pass'
    except Failed as exc:
        row['outcome'] = 'fail'
        detail = str(exc)
        row['failure'] = ('assertion' if detail.startswith('after ') else
                          'compile' if 'ERR compile_error' in detail else
                          'widget' if 'ERR widget_not_found' in detail else
                          'protocol' if ': ERR' in detail else 'restricted_diff')
        message = 'FAIL ' + re.sub(r'kept_gen=\d+ ', '', detail)
    except (OSError, UnicodeError) as exc:
        row['outcome'] = 'timeout' if isinstance(exc, TimeoutError) else 'error'
        message = 'ERROR ' + type(exc).__name__
    finally:
        if host:
            if warm and row['outcome'] in ('pass', 'fail'):
                hosts[trial] = host
            else:
                host.close()
                if warm:
                    hosts.pop(trial, None)
        row['elapsed_ms'] = ms(start)
        with (root / 'checks.jsonl').open('a') as log:
            log.write(json.dumps(row) + '\n')
    return message if stage != 'edge' or message == 'PASS' else 'FAIL'


def address(root):
    return b'\0fastc-pilot-' + hashlib.sha256(os.fsencode(root)).hexdigest().encode()


def serve(root, minutes):
    hosts = {}
    end = time.monotonic() + minutes * 60
    def stop(*_):
        nonlocal end
        end = 0
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    try:
        with socket.socket(socket.AF_UNIX) as server:
            server.bind(address(root))
            server.listen(12)
            server.settimeout(0.5)
            print('READY', flush=True)
            while time.monotonic() < end:
                try:
                    conn, _ = server.accept()
                    with conn:
                        conn.settimeout(2)
                        trial = conn.recv(8).decode('ascii')
                        if trial == 'stop':
                            conn.sendall(b'PASS')
                            break
                        if trial in IDS and trial[1] != 'A':
                            conn.sendall(run(root, trial, hosts).encode())
                except (OSError, UnicodeError):
                    continue
    finally:
        for host in hosts.values():
            host.close()


def request(root, trial):
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(20)
        client.connect(address(root))
        client.sendall(trial.encode())
        return client.recv(4096).decode()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='cmd', required=True)
    commands.add_parser('check')
    for name in ('prepare', 'serve', 'stop', 'grade'):
        sub = commands.add_parser(name)
        sub.add_argument('root', type=Path)
        if name == 'serve':
            sub.add_argument('--minutes', type=int, choices=range(1, 101), default=100, metavar='1..100')
        if name == 'grade':
            sub.add_argument('trial', choices=IDS)
    args = parser.parse_args()
    if args.cmd == 'check':
        root, trial = Path.cwd().parent, Path.cwd().name
        if trial not in IDS:
            parser.error('check from a trial directory')
        result = run(root, trial) if trial[1] == 'A' else request(root, trial)
        print(result)
        return result != 'PASS'
    if not args.root.is_absolute():
        parser.error('absolute ROOT required')
    root = args.root.resolve()
    if args.cmd == 'prepare':
        prepare(root)
    elif args.cmd == 'serve':
        serve(root, args.minutes)
    elif args.cmd == 'stop':
        request(root, 'stop')
    else:
        results = {stage: run(root, args.trial, stage=stage) for stage in ('grade', 'edge')}
        print(json.dumps(results))
        return any(v != 'PASS' for v in results.values())


if __name__ == '__main__':
    raise SystemExit(main())
