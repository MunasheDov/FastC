"""Find existing C entry points before adding helpers. Lexical hints, not ABI checks."""
import argparse
from pathlib import Path
import re
from repetition import eligible, GENERATED

ROOT = Path(__file__).resolve().parents[1]
# Ordinary prototypes/definitions and service-table function pointer fields.
DECL = re.compile(r'^(?:[ \t]+(?=[\w *]+\(\s*\*)|)(?!return\b|typedef\b|else\b)'
                  r'(?:\w+[ \t*]+)+(?:\(\s*\*\s*)?(\w+)\s*\)?\s*'
                  r'\(([^;{}()]*)\)\s*[;{]', re.M)
ALIASES = {'list': 'vlist', 'keyboard': 'key keys', 'picker': 'browse browser',
           'scroll': 'scrollbar vlist', 'search': 'find fuzzy filter', 'shortcut': 'hotkey keymap'}


def lookup(root, terms, scope):
    groups = [{word, *ALIASES.get(word, '').split()} for word in terms]
    for folder in dict.fromkeys(['include', scope]):
        for path in sorted((root / folder).rglob('*')):
            rel = path.relative_to(root).as_posix()
            if not eligible(rel) or path.is_symlink() or not path.is_file():
                continue
            data = path.read_bytes()
            if GENERATED.search(data[:512]):
                continue
            text = data.decode(errors='replace')
            for m in DECL.finditer(text):
                name = m[1].lower()
                words = set(name.split('_'))
                score = sum(4 if terms[i] in words else 3 if g & words else
                            1 if any(len(w) >= 4 and w in name for w in g) else 0
                            for i, g in enumerate(groups))
                if score:
                    sig = ' '.join(m[0][:-1].split())
                    yield -score, folder != 'include', rel, text.count('\n', 0, m.start())+1, sig


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('scope', help='host, include, apps/musicplayer, etc.')
    ap.add_argument('terms', nargs='+')
    args = ap.parse_args()
    scope = (ROOT / args.scope).resolve()
    if scope.is_file():
        scope = scope.parent
    if not scope.is_relative_to(ROOT) or not scope.is_dir():
        ap.error('expected a project directory or file, e.g. host/media_scan.c track')
    terms = sorted(set(re.findall('[a-z0-9]+', ' '.join(args.terms).lower())))
    hits = sorted(lookup(ROOT, terms, scope.relative_to(ROOT).as_posix()))
    for _, _, path, line, sig in hits[:10]:
        print(f'{path}:{line}: {sig[:180]}')
    if not hits:
        print('No name matches. Try synonyms and search call sites before adding an API.')
