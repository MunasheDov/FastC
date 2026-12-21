#!/usr/bin/env python3
"""FastC Chris Wellons C style & platform-boundary static checker.

Lexes C source files (properly skipping comments, string/char literals, and
third_party/) and enforces:
  1. legacy_types   : Only Wellons short types (u8..u64, i8..i64, f32/f64, b32,
                      isize, usize, uptr, byte, s8) — no S32/U64/uint32_t/size_t.
  2. raw_long       : No bare `long` (Win32 LLP64 portability hazard).
  3. cramped_comma  : Space required after `,` in code (no Astra `foo(a,b)`).
  4. multi_stmt     : One statement per line outside `for (...)` headers.
  5. libc_calls     : Track & exterminate libc headers/C-string/heap calls outside OS layer.
  6. posix_includes : Keep POSIX/X11/OS headers quarantined inside OS/backend layer.

Supports a ratcheting baseline (scripts/style_baseline.json) so debt can only
go down and completed rules stay locked at zero permanently.
"""
import argparse
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
BASELINE_PATH = ROOT / "scripts/style_baseline.json"

SCAN_DIRS = ("include", "host", "apps", "plugins", "export", "tools", "tests")
SKIP_PREFIXES = ("export/wasm-shim/",)

LEGACY_TYPE_RE = re.compile(
    r"\b(?:S8|S16|S32|S64|U8|U16|U32|U64|F32|F64|B32|"
    r"int8_t|int16_t|int32_t|int64_t|uint8_t|uint16_t|uint32_t|uint64_t|"
    r"size_t|ssize_t|ptrdiff_t|uintptr_t|intptr_t|"
    r"int8|int16|int32|int64|uint8|uint16|uint32|uint64)\b"
)

LIBC_INCLUDE_RE = re.compile(r'^\s*#\s*include\s*<(?:stdio|stdlib|string|strings|ctype)\.h>')
POSIX_INCLUDE_RE = re.compile(
    r'^\s*#\s*include\s*<(?:unistd|pthread|dirent|dlfcn|fcntl|poll|signal|errno|time|'
    r'sys/[^>\s]+|X11/[^>\s]+|alsa/[^>\s]+|GL/[^>\s]+|ft2build|freetype/[^>\s]+|linux/[^>\s]+)\.h>'
)
LIBC_CALL_RE = re.compile(
    r"\b(?:strlen|strnlen|strcmp|strncmp|strcasecmp|strncasecmp|"
    r"strcpy|strncpy|strcat|strncat|strdup|strndup|"
    r"strchr|strrchr|strstr|strtok|strtok_r|strspn|strcspn|strpbrk|"
    r"memcpy|memmove|memset|memcmp|memchr|"
    r"snprintf|vsnprintf|sprintf|vsprintf|sscanf|"
    r"printf|fprintf|vprintf|vfprintf|puts|fputs|fputc|fgets|fgetc|"
    r"fopen|fclose|fread|fwrite|fflush|setvbuf|open_memstream|fmemopen|"
    r"atoi|atof|atol|strtol|strtoul|strtoll|strtoull|strtod|strtof|qsort|bsearch|"
    r"malloc|calloc|realloc|free|exit|abort)\s*\("
)

OS_LAYER_FILES = {
    "tests/native/pcm_cli.c",
    "tests/native/os_session.c",
    "tests/native/os_standalone.c",
    "tests/native/runner.c",  # test executable CLI and stdio boundary
    "host/os_linux.c",
    "host/os_win32.c",
    "host/backend_x11_gl.c",
    "host/backend_win32_d3d11.c",
    "host/audio.c",
    "export/backend_wasm.c",
    "export/freestanding.c",
    "export/wasm-shim.c",
}

OS_TEST_HARNESS_FILES = {
    "tools/module_probe.c",
    "tests/recovery_fault_test.c",
    "tests/prof_test.c",
}


def strip_comments_and_strings(text):
    """Replace comments and string/char literal bodies with spaces, preserving newlines."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
        elif c in ('"', "'"):
            quote = c
            out.append(quote)
            i += 1
            while i < n:
                ch = text[i]
                if ch == "\\" and i + 1 < n:
                    out.append("  ")
                    i += 2
                    continue
                if ch == quote:
                    out.append(quote)
                    i += 1
                    break
                out.append("\n" if ch == "\n" else " ")
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def collect_files():
    files = []
    for d in SCAN_DIRS:
        base = ROOT / d
        if not base.exists():
            continue
        for p in sorted(base.rglob("*")):
            if p.suffix in (".c", ".h") and p.is_file():
                rel = p.relative_to(ROOT).as_posix()
                if any(rel.startswith(pfx) for pfx in SKIP_PREFIXES):
                    continue
                files.append(p)
    return files


def check_file(path):
    rel = path.relative_to(ROOT).as_posix()
    raw = path.read_text(errors="replace")
    clean = strip_comments_and_strings(raw)
    raw_lines = raw.splitlines()
    clean_lines = clean.splitlines()

    findings = {
        "legacy_types": [],
        "raw_long": [],
        "cramped_comma": [],
        "multi_stmt": [],
        "libc_calls": [],
        "posix_includes": [],
    }

    is_base = (rel == "include/base.h")
    is_os = (rel in OS_LAYER_FILES)
    is_os_test = (rel in OS_TEST_HARNESS_FILES)

    for idx, (rline, cline) in enumerate(zip(raw_lines, clean_lines), start=1):
        stripped = cline.strip()
        if not stripped:
            continue

        # 1. Include checks on raw line (preprocessor directives aren't inside strings)
        if not is_os:
            if LIBC_INCLUDE_RE.match(rline):
                findings["libc_calls"].append((idx, rline.strip()))
            if not is_os_test and POSIX_INCLUDE_RE.match(rline):
                findings["posix_includes"].append((idx, rline.strip()))

        # Skip preprocessor lines for code-body token checks
        if stripped.startswith("#"):
            continue

        # 2. Legacy / non-Wellons types (allow typedef declarations inside include/base.h)
        if not is_base:
            for m in LEGACY_TYPE_RE.finditer(cline):
                findings["legacy_types"].append((idx, m.group(0)))

        # 3. Bare `long` (allow `typedef ... long` inside include/base.h)
        if not is_base and re.search(r"\blong\b", cline):
            findings["raw_long"].append((idx, rline.strip()))

        # 4. Cramped comma (`a,b` with no space after comma)
        if re.search(r",[A-Za-z0-9_\"'&*(]", cline):
            findings["cramped_comma"].append((idx, rline.strip()))

        # 5. Multiple statements on one line (exclude `for (...)`, macro definitions, struct/enum defs)
        if not re.match(r"^(?:for\b|typedef\b|(?:static\s+)?(?:const\s+)?(?:struct|union|enum)\b|case\b|default\b)", stripped):
            # Ignore lines that are just `if (...) stmt;` (single statement after condition)
            # Flag lines with 2+ semicolons where non-whitespace code follows a semicolon
            no_for = re.sub(r"\bfor\s*\([^)]*\)", "", cline)
            if re.search(r";\s*[A-Za-z_*(][^;]*;", no_for):
                findings["multi_stmt"].append((idx, rline.strip()))

        # 6. Libc C-string / heap calls outside OS layer
        if not is_os:
            for m in LIBC_CALL_RE.finditer(cline):
                findings["libc_calls"].append((idx, m.group(0).rstrip("(")))

    return rel, findings


def main():
    ap = argparse.ArgumentParser(description="FastC Chris Wellons style & architecture linter")
    ap.add_argument("--report", action="store_true", help="Print detailed counts per rule and top offending files")
    ap.add_argument("--update-baseline", action="store_true", help="Write current counts to scripts/style_baseline.json")
    ap.add_argument("--rule", default=None, help="Show individual violations for one rule")
    args = ap.parse_args()

    totals = {
        "legacy_types": 0,
        "raw_long": 0,
        "cramped_comma": 0,
        "multi_stmt": 0,
        "libc_calls": 0,
        "posix_includes": 0,
    }
    per_file = {}
    all_violations = {k: [] for k in totals}

    for p in collect_files():
        rel, f = check_file(p)
        if rel.startswith('host/ui/'):
            if p.parent != ROOT / 'host/ui' and p.suffix == '.c':
                print(f'{rel}: nested source outside shared UI build glob', file=sys.stderr)
                return 1
            if len(p.read_bytes().splitlines()) >= 1000:
                print(f'{rel}: keep shared UI owners below 1000 lines', file=sys.stderr)
                return 1
        per_file[rel] = {k: len(v) for k, v in f.items()}
        for k, items in f.items():
            totals[k] += len(items)
            for ln, detail in items:
                all_violations[k].append((rel, ln, detail))

    if args.rule:
        items = all_violations.get(args.rule, [])
        print(f"Rule {args.rule}: {len(items)} occurrence(s)")
        for rel, ln, detail in items[:120]:
            print(f"  {rel}:{ln}: {detail}")
        if len(items) > 120:
            print(f"  ... ({len(items) - 120} more)")
        return 0

    if args.update_baseline:
        BASELINE_PATH.write_text(json.dumps({"totals": totals}, indent=2) + "\n")
        print(f"Updated {BASELINE_PATH.relative_to(ROOT)}: {totals}")
        return 0

    if args.report:
        print("=== FastC Style & Boundary Audit ===")
        for k, v in totals.items():
            print(f"  {k:16s}: {v}")
        print("\nTop files by total findings:")
        ranked = sorted(
            ((sum(counts.values()), rel, counts) for rel, counts in per_file.items()),
            reverse=True,
        )
        for total, rel, counts in ranked[:20]:
            if total == 0:
                continue
            nz = " ".join(f"{k}={v}" for k, v in counts.items() if v > 0)
            print(f"  {total:4d}  {rel:44s}  {nz}")
        return 0

    if not BASELINE_PATH.exists():
        print("ERR missing scripts/style_baseline.json (run with --update-baseline)", file=sys.stderr)
        return 1

    baseline = json.loads(BASELINE_PATH.read_text()).get("totals", {})
    failures = []
    for k, cur in totals.items():
        lim = baseline.get(k, 0)
        if cur > lim:
            failures.append((k, cur, lim))

    summary = " ".join(f"{k}={totals[k]}/{baseline.get(k, 0)}" for k in totals)
    if failures:
        print(f"STYLE LINT FAIL: {summary}", file=sys.stderr)
        for k, cur, lim in failures:
            print(f"  REGRESSION {k}: {cur} > baseline {lim}", file=sys.stderr)
            for rel, ln, detail in all_violations[k][:15]:
                print(f"    {rel}:{ln}: {detail}", file=sys.stderr)
        return 1

    print(f"STYLE LINT OK: {summary}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
