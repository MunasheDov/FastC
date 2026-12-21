#!/usr/bin/env bash
# Conservative local check: all units, plus only affected native scenario groups.
set -eu -o pipefail
build=${1:?"usage: check.sh <build-dir>"}
base=${BASE:-HEAD}
groups=none
reason=""
paths=$(mktemp)
trap 'rm -f "$paths"' EXIT
if ! git rev-parse --verify --quiet "$base^{commit}" >/dev/null; then
    groups=all
    reason="unknown base $base"
elif ! git diff --no-renames --name-only -z "$base" -- > "$paths" ||
     ! git ls-files --others --exclude-standard -z >> "$paths"; then
    groups=all
    reason="git diff failed for base $base"
elif [[ -n "$(git diff --no-renames --diff-filter=D --name-only -z "$base" --)" ]]; then
    groups=all
    reason="deletion requires broad selection"
else
    while IFS= read -r -d '' path; do
        case "$path" in
            docs/*|*.md|tests/native/scenarios/library.c|tests/native/scenarios/metadata.c)
                continue
                ;;
            apps/demo/*|tests/native/scenarios/demo.c)
                group=demo
                ;;
            apps/musicplayer/*|tests/native/scenarios/musicplayer.c)
                group=musicplayer
                ;;
            *)
                groups=all
                reason="shared path $path"
                break
                ;;
        esac
        if [[ $groups != none && $groups != "$group" ]]; then
            reason="mixed app groups ($groups + $group)"
            groups=all
            break
        fi
        groups=$group
        reason="affected app $group"
    done < "$paths"
    if [[ $groups == none ]]; then
        if [[ -s "$paths" ]]; then
            reason="unit/documentation-only changes"
        else
            reason="no changed paths"
        fi
    fi
fi
jobs=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
ctest_args=(--test-dir "$build" --no-tests=error --output-on-failure -j"$jobs")
if [[ $groups == none ]]; then
    echo "check: units only ($reason); no native scenarios selected; style and repetition included; use make test-all for integration and gates."
    cmake --build "$build" --target check_units
else
    echo "check: units + native scenarios ($groups: $reason); style and repetition included; integration and gates omitted, use make test-all."
    cmake --build "$build" --target check_dev
fi

if git rev-parse --verify --quiet "$base^{commit}" >/dev/null; then
    echo "check: repetition advisory (base $base)"
    ./bin/repetition check . --base "$base" || true
else
    echo "check: repetition advisory skipped (unknown base $base)"
fi

ctest "${ctest_args[@]}" -L '^unit$'
if [[ $groups != none ]]; then
    if [[ $groups == all ]]; then
        ctest "${ctest_args[@]}" -L '^scenarios$'
    else
        ctest "${ctest_args[@]}" -L '^scenarios$' -R "$groups"
    fi
fi
