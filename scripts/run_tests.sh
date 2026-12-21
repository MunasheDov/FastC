#!/usr/bin/env bash
# Parallel FastC test & gate runner over CTest with JUnit-derived timing history.
set -euo pipefail

root=$(git rev-parse --show-toplevel 2>/dev/null || pwd)
cd "$root"

jobs=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
only=""
no_build=0
no_log=0
timeout_s=45
tsv="$root/test_timings.tsv"
build="$root/build/native"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --jobs) jobs=${2:?missing jobs}; shift 2 ;;
        --jobs=*) jobs=${1#*=}; shift ;;
        -j) jobs=${2:?missing jobs}; shift 2 ;;
        --only) only=${2:-}; shift 2 ;;
        --only=*) only=${1#*=}; shift ;;
        --no-build) no_build=1; shift ;;
        --no-log) no_log=1; shift ;;
        --timeout) timeout_s=${2:?missing timeout}; shift 2 ;;
        --timeout=*) timeout_s=${1#*=}; shift ;;
        --tsv) tsv=${2:?missing tsv}; shift 2 ;;
        --tsv=*) tsv=${1#*=}; shift ;;
        *) echo "ERR unknown argument: $1" >&2; exit 2 ;;
    esac
done

now_ms() {
    local ns
    ns=$(date +%s%N)
    echo $((ns / 1000000))
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
junit="$work/junit.xml"
ctest_log="$work/ctest.log"
build_log="$work/build.log"
rows="$work/rows.tsv"
start_ms=$(now_ms)
build_ms=""

if [[ $no_build -eq 0 ]]; then
    build_start=$(now_ms)
    if ! cmake --build "$build" --target build_tests -j "$jobs" >"$build_log" 2>&1; then
        echo "[FAIL] build-tests" >&2
        tail -n 80 "$build_log" >&2
        exit 1
    fi
    build_end=$(now_ms)
    build_ms=$((build_end - build_start))
fi

ctest_args=(--test-dir "$build" --no-tests=error --output-on-failure
            --output-junit "$junit" -j "$jobs" --timeout "$timeout_s")
if [[ -z $only && -x "$root/bin/repetition" ]]; then
    base=${BASE:-HEAD}
    if git -C "$root" rev-parse --verify --quiet "$base^{commit}" >/dev/null; then
        echo "repetition advisory (base $base):"
        (cd "$root" && ./bin/repetition check . --base "$base") || true
    else
        echo "repetition advisory skipped (unknown base $base)"
    fi
fi

if [[ -n $only ]]; then
    regex=$(printf '%s' "$only" | awk -F, '{
        out = ""
        for (i = 1; i <= NF; i++) {
            item = $i
            gsub(/^[ \t]+|[ \t]+$/, "", item)
            if (item == "") continue
            out = out (out == "" ? "" : "|") item
        }
        print out
    }')
    ctest_args+=(-R "^($regex)$")
fi

set +e
ctest "${ctest_args[@]}" >"$ctest_log" 2>&1
ctest_rc=$?
set -e

cat >"$work/parse.awk" <<'AWK'
function attr(key, line,    at, rest, end) {
    at = index(line, key "=\"")
    if (at == 0) return ""
    rest = substr(line, at + length(key) + 2)
    end = index(rest, "\"")
    if (end == 0) return ""
    return substr(rest, 1, end - 1)
}
/<testcase / {
    name = attr("name", $0)
    tm = attr("time", $0)
    state = attr("status", $0)
    fail = (state == "fail" || state == "notrun")
    skip = (state == "disabled" || state == "skipped")
    if ($0 ~ /\/>[ \t]*$/) {
        printf "%s\t%.1f\t%s\n", name, tm * 1000.0, fail ? "FAIL" : (skip ? "SKIP" : "PASS")
        name = ""
    }
    next
}
/<failure/ { fail = 1 }
/<skipped/ { skip = 1 }
/<\/testcase>/ {
    if (name != "") {
        st = "PASS"
        if (fail) st = "FAIL"
        else if (skip) st = "SKIP"
        printf "%s\t%.1f\t%s\n", name, tm * 1000.0, st
        name = ""
    }
}
AWK

if [[ -f $junit ]]; then
    awk -f "$work/parse.awk" "$junit" | sort -t $'\t' -k2,2nr > "$rows"
else
    : > "$rows"
fi
end_ms=$(now_ms)
total_ms=$((end_ms - start_ms))

if [[ $no_log -eq 0 ]]; then
    sha=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
    dirty=0
    if [[ -n "$(git status --porcelain 2>/dev/null)" ]]; then dirty=1; fi
    ts=$(date -u +%Y-%m-%dT%H:%M:%SZ)
    if [[ ! -s $tsv ]]; then
        printf 'timestamp\tgit_sha\tdirty\tjobs\ttarget\twall_ms\tstatus\n' >> "$tsv"
    fi
    if [[ -n $build_ms ]]; then
        printf '%s\t%s\t%s\t%s\t%s\t%u\t%s\n' "$ts" "$sha" "$dirty" "$jobs" "build-tests" "$build_ms" "PASS" >> "$tsv"
    fi
    while IFS=$'\t' read -r name wall status; do
        [[ -n $name ]] || continue
        printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$ts" "$sha" "$dirty" "$jobs" "$name" "$wall" "$status" >> "$tsv"
    done < "$rows"
    overall="PASS"
    if [[ $ctest_rc -ne 0 ]]; then overall="FAIL"; fi
    printf '%s\t%s\t%s\t%s\t%s\t%u\t%s\n' "$ts" "$sha" "$dirty" "$jobs" "TOTAL" "$total_ms" "$overall" >> "$tsv"
    echo "Logged timings -> $tsv"
fi

echo "FastC Test Suite (jobs=$jobs)"
printf '%-26s %9s  %-8s %s\n' "Target" "Wall" "Status" "Profile"
echo "--------------------------------------------------------------------"
max_ms=1
while IFS=$'\t' read -r name wall status; do
    [[ -n $name ]] || continue
    if [[ ${wall%.*} -gt $max_ms ]]; then max_ms=${wall%.*}; fi
done < "$rows"
if [[ -n $build_ms && $build_ms -gt $max_ms ]]; then max_ms=$build_ms; fi
{
    if [[ -n $build_ms ]]; then
        printf 'build-tests\t%u\tPASS\n' "$build_ms"
    fi
    cat "$rows"
} | awk -F'\t' -v max="$max_ms" '
{
    wall = $2
    if (wall == "") next
    bars = int((20 * wall + max / 2) / max)
    if (bars < 1) bars = 1
    bar = ""
    for (i = 0; i < bars; i++) bar = bar "#"
    printf "%-26s %6.0f ms  %-8s  %s\n", $1, wall, $3, bar
}'
echo "--------------------------------------------------------------------"
overall_status="PASS"
if [[ $ctest_rc -ne 0 ]]; then overall_status="FAIL"; fi
printf '%-26s %6u ms  %-8s\n' "TOTAL" "$total_ms" "$overall_status"

if [[ $ctest_rc -ne 0 ]]; then
    echo
    echo "FAILURES:"
    tail -n 120 "$ctest_log"
    exit 1
fi
