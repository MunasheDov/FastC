#!/usr/bin/env python3
"""Verified C token clones. scan writes ManagerC data; check advises on additions.

Minimum 36 contiguous tokens, including punctuation. Comments and whitespace
are ignored. Identifier substitution is lexical, not scope or type analysis.
Counts are union coverage; partial rows are lower bounds on that coverage.
"""
import argparse
from collections import Counter
import os
from pathlib import Path
import re
import subprocess
import tempfile


MIN = 36
OPERATIONS = set("if while for switch return break continue ++ -- = += -= *= /= %= |= ^= &= <<= >>=".split())
BUCKET = 160
MAX_PAIRS = 1_500_000
MAX_STEPS = 16_000_000
MAX_WARNINGS = 20
REPORT = '.fastc-repetition.tsv'
SKIP = set('vendor vendors vendored third_party third-party thirdparty external deps '
           'node_modules build bin dist out generated gen cmakefiles'.split())
GENERATED = re.compile(rb'(?i)\b(?:auto[- ]?generated|generated (?:by|file)|do not edit)\b')
KEYWORDS = set('''auto break case char const continue default do double else enum extern
float for goto if inline int long register restrict return short signed sizeof static
struct switch typedef union unsigned void volatile while _Alignas _Alignof _Atomic
_Bool _Complex _Generic _Imaginary _Noreturn _Static_assert _Thread_local alignas
alignof bool constexpr false nullptr static_assert thread_local true typeof typeof_unqual'''.split())
TOKEN = re.compile(r'''(?P<skip>\s+|//[^\n]*|/\*[\s\S]*?(?:\*/|\Z)|\\\n)
    |(?:u8|[LuU])?(?:"(?:\\[\s\S]|[^"\\\n])*"|'(?:\\[\s\S]|[^'\\\n])*')
    |(?:\.?[0-9])(?:[eEpP][+-]|[\w.])*
    |(?P<id>[a-zA-Z_]\w*)
    |>>=|<<=|\.\.\.|->|\+\+|--|<<|>>|&&|\|\||[+*/%&|^!<>=-]=|\#\#|.''', re.X)


def eligible(path):
    if any(c in path for c in '\t\r\n'):
        return False
    *dirs, name = path.lower().split('/')
    return (name.endswith(('.c', '.h')) and
            not re.search(r'(?:[_.-](?:generated|gen)|\.pb|\.tab)\.[ch]$', name) and
            not any(d in SKIP or d.startswith(('.', 'cmake-build-', 'build-')) for d in dirs))


def sources(root):
    def fail(error):
        raise error
    for folder, dirs, files in os.walk(root, onerror=fail):
        dirs[:] = sorted(d for d in dirs if eligible(d + '/x.c'))
        for name in sorted(files):
            file = Path(folder) / name
            path = file.relative_to(root).as_posix()
            if eligible(path) and not file.is_symlink() and file.is_file():
                data = file.read_bytes()
                if not GENERATED.search(data[:512]):
                    yield path, Source(path, data)


class Source:
    def __init__(self, path, data):
        self.path = path
        self.tokens = []
        self.shape = []
        self.lines = []
        line = 1
        text = data.decode('utf8', 'surrogateescape').replace('\r\n', '\n')
        for m in TOKEN.finditer(text):
            word = m[0]
            if m.lastgroup != 'skip':
                self.lines.append(line)
                self.tokens.append(word)
                self.shape.append(None if m.lastgroup == 'id' and word not in KEYWORDS else word)
            line += word.count('\n')
        # A declaration run can have many distinct field names but no behavior.
        # Require a control/assignment signal in each seed before indexing it.
        self.windows = []
        last_op = -MIN
        for end, token in enumerate(self.tokens):
            if token in OPERATIONS:
                last_op = end
            if end >= MIN-1 and end-last_op < MIN:
                self.windows.append(end-MIN+1)
        self.covered = bytearray(len(self.tokens))
        self.best = (0, False)
        self.location = ('-', 0, 0, 'none')
        self.partial = False

    def record(self, i, peer, j, n, exact):
        self.covered[i:i+n] = b'\1' * n
        if (n, exact) > self.best:
            self.best = n, exact
            self.location = (peer.path, self.lines[i], peer.lines[j], 'exact' if exact else 'renamed')

    def row(self):
        peer, line, other, kind = self.location
        return (self.path, len(self.tokens), sum(self.covered), peer, line, other,
                'partial' if self.partial else kind)


def verify(a, i, b, j, limit):
    """Extend forward with a bijection. Never trust a hash or erased shape."""
    forward, reverse = {}, {}
    exact = True
    for k in range(limit):
        if a.shape[i+k] != b.shape[j+k]:
            return k, exact, k
        if a.shape[i+k] is None:
            x, y = a.tokens[i+k], b.tokens[j+k]
            if x in forward and forward[x][0] != y:
                return k, exact, forward[x][1] + 1
            if y in reverse and reverse[y][0] != x:
                return k, exact, reverse[y][1] + 1
            forward[x] = y, k
            reverse[y] = x, k
            exact &= x == y
    return limit, exact, limit


def detect(files, notify=None):
    # Only skip contained windows when the earlier span ended at a
    # hard boundary. Dropping a binding can resolve an identifier conflict.
    index = {}
    ends = {}
    pairs, steps = MAX_PAIRS, MAX_STEPS
    for path in sorted(files):
        a = files[path]
        for i in a.windows:
            key = hash(tuple(a.shape[i:i+MIN]))
            bucket = index.setdefault(key, [])
            if len(bucket) >= BUCKET:
                if len(bucket) == BUCKET:
                    for b, _ in bucket:
                        b.partial = True
                    bucket.append(None)  # saturated
                a.partial = True
                continue
            for b, j in bucket:
                if a is b and i-j < MIN:
                    continue
                diagonal = a, b, i-j
                if ends.get(diagonal, 0) > i:
                    continue
                if pairs <= 0 or steps <= 0:
                    for source in files.values():
                        source.partial = True
                    return
                limit = min(len(a.tokens)-i, len(b.tokens)-j)
                if a is b:
                    limit = min(limit, i-j)
                n, exact, advance = verify(a, i, b, j, min(limit, steps))
                if n == steps and n < limit:
                    a.partial = b.partial = True
                pairs -= 1
                steps -= n+1
                if n >= MIN:
                    ends[diagonal] = i+advance if a is not b or n < i-j else i+1
                    a.record(i, b, j, n, exact)
                    b.record(j, a, i, n, exact)
                    if notify:
                        notify(a, i, b, j, n, exact)
                        notify(b, j, a, i, n, exact)
            bucket.append((a, i))


def scan(root):
    files = dict(sources(root))
    detect(files)
    with tempfile.NamedTemporaryFile(dir=root, delete=False) as out:
        try:
            for path in sorted(files):
                out.write(os.fsencode('\t'.join(map(str, files[path].row())) + '\n'))
            out.close()
            os.replace(out.name, root / REPORT)
        finally:
            Path(out.name).unlink(missing_ok=True)
    print(f'{len(files)} files, {sum(s.partial for s in files.values())} partial')


def pattern(source, i):
    # Canonical spelling by order of first use, independent of file/scope.
    ids = {}
    return tuple(source.shape[k] or ids.setdefault(source.tokens[k], len(ids))
                 for k in range(i, i+MIN))


def check(root, base):
    def git(*args):
        return subprocess.check_output(['git', '--literal-pathspecs', *args], cwd=root)

    base = git('rev-parse', '--verify', '--end-of-options', base+'^{commit}').strip().decode()
    changed = git('diff', '--no-renames', '--name-only', '-z', base, '--', '.')
    new = git('ls-files', '--others', '--exclude-standard', '-z', '--', '.')
    paths = sorted(p for p in os.fsdecode(changed+new).split('\0') if eligible(p))
    if not paths:
        print('repetition: no C/H changes')
        return
    files = dict(sources(root))
    # Unchanged files cancel. Compare multiplicities, not membership: a
    # move (even across files) cancels, an additional copy does not.
    delta = Counter()
    added = {}
    for p in paths:
        old = git('ls-tree', '-z', base, '--', p)
        if old.startswith(b'100'):
            data = git('cat-file', 'blob', old.split(b'\t', 1)[0].split()[2])
            if not GENERATED.search(data[:512]):
                before = Source(p, data)
                delta.subtract(pattern(before, i) for i in before.windows)
        if p not in files:
            continue
        s = files[p]
        delta.update(pattern(s, i) for i in s.windows)
        if not old:
            added[p] = set(s.lines)
        else:
            diff = git('diff', '--no-ext-diff', '--no-textconv', '-U0', base, '--', p)
            lines = set()
            for start, count in re.findall(rb'^@@ -[0-9,]+ \+(\d+)(?:,(\d+))? @@', diff, re.M):
                lines.update(range(int(start), int(start)+int(count or 1)))
            added[p] = lines

    warnings = {}

    def advise(a, i, b, j, n, exact):
        lines = added.get(a.path)
        if not lines:
            return
        for k in range(i, i+n-MIN+1):
            if delta[pattern(a, k)] <= 0:
                continue
            for t in range(k, k+MIN):
                if a.lines[t] in lines:
                    key = a.path, a.lines[t]
                    if key not in warnings or n > warnings[key][0]:
                        warnings[key] = n, b.path, b.lines[j+t-i], 'exact' if exact else 'renamed'
                    return

    detect(files, advise)
    for (path, line), (n, peer, other, kind) in sorted(warnings.items())[:MAX_WARNINGS]:
        if {path, peer} == {'host/os_linux.c', 'host/os_win32.c'}:
            kind += ' platform-mirror'
        print(f'{path}:{line}: warning: new {kind} repetition ({n} tokens) with {peer}:{other}')
    partial = any(s.partial for s in files.values())
    print(f'repetition: {len(warnings)} warnings (showing up to {MAX_WARNINGS})' +
          ('; partial: candidate limit' if partial else ''))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('scan', 'check'))
    parser.add_argument('root', type=Path)
    parser.add_argument('--base', default='HEAD')
    args = parser.parse_args()
    if args.command == 'scan':
        scan(args.root)
    else:
        check(args.root, args.base)


if __name__ == '__main__':
    main()
