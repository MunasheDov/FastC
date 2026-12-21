#!/usr/bin/env bash
# Read-only cross-target (-fsyntax-only) compile checks: win64, wasm32, node --check.
set -euo pipefail
jobs=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
while [[ $# -gt 0 ]]; do
    case "$1" in
        --jobs) jobs=${2:?}; shift 2 ;;
        --jobs=*) jobs=${1#*=}; shift ;;
        *) echo "ERR unknown argument: $1" >&2; exit 2 ;;
    esac
done
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0
checks=0
all_pids=()

launch_chunks() {
    local label=$1; shift
    local -a srcs=("$@")
    local n=${#srcs[@]}
    [[ $n -gt 0 ]] || return 0
    local -a cmd_copy=("${CMD[@]}")
    local workers=$jobs
    [[ $workers -gt $n ]] && workers=$n
    local -a pids=()
    for ((i = 0; i < workers; i++)); do
        local -a chunk=()
        for ((k = i; k < n; k += workers)); do chunk+=("${srcs[$k]}"); done
        local log="$work/${label}_${i}.log"
        ( "${cmd_copy[@]}" "${chunk[@]}" >"$log" 2>&1; echo $? >"$log.rc" ) &
        pids+=("$!")
    done
    for pid in "${pids[@]}"; do all_pids+=("$pid"); done
}

have_win=0
if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    have_win=1
    ui_sources=()
    while IFS= read -r f; do [[ -n $f ]] && ui_sources+=("$f"); done < <(ls host/ui/*.c 2>/dev/null | sort)
    CMD=(x86_64-w64-mingw32-gcc -Os -D_WIN32_WINNT=0x0601 -DFASTC_STANDALONE -DFASTC_EXPORT_MEDIA -DFASTC_EXPORT_UPDATER '-DFASTC_APP_NAME="musicplayer"' -Wall -Wextra -Werror=format -Wno-format-zero-length -fsyntax-only -Ithird_party -Ithird_party/stb -Ithird_party/updater -Iinclude -Ihost -Iapps/musicplayer)
    win_srcs=(export/main.c export/guest_adapter.c apps/musicplayer/app.c host/os_win32.c host/window_state.c host/input.c "${ui_sources[@]}" host/text_ops.c host/audio.c host/backend_win32_d3d11.c host/media.c host/media_state.c host/media_scan.c host/media_playback.c host/media_soundfont.c host/updater.c)
    launch_chunks win64 "${win_srcs[@]}"
fi

have_wasm=0
if command -v clang >/dev/null 2>&1; then
    have_wasm=1
    ui_sources=()
    while IFS= read -r f; do [[ -n $f ]] && ui_sources+=("$f"); done < <(ls host/ui/*.c 2>/dev/null | sort)
    CMD=(clang --target=wasm32 -nostdlib -ffreestanding -fno-builtin -O2 -Wall -fsyntax-only -Iexport/wasm-shim -Iinclude -Ihost -Ithird_party/stb -Iapps/tetris)
    wasm_srcs=(export/wasm_main.c export/backend_wasm.c export/freestanding.c export/wasm-shim.c apps/tetris/app.c export/guest_adapter.c "${ui_sources[@]}" host/text_ops.c host/treemap_ops.c)
    launch_chunks wasm32 "${wasm_srcs[@]}"
fi

have_node=0
if command -v node >/dev/null 2>&1; then
    have_node=1
    ( node --check export/wasm_host.js >"$work/node.log" 2>&1; echo $? >"$work/node.log.rc" ) &
    all_pids+=("$!")
fi

for pid in "${all_pids[@]}"; do wait "$pid" || true; done

check_rc() {
    local pattern=$1 bad=0 f
    for f in $pattern; do
        [[ -e $f ]] || continue
        if [[ $(cat "$f") -ne 0 ]]; then bad=1; fi
    done
    echo "$bad"
}

if [[ $have_win -eq 1 ]]; then
    if [[ $(check_rc "$work/win64_*.log.rc") -ne 0 ]]; then
        fail=1
        echo "[FAIL] cross:win64 mingw diagnostics:" >&2
        cat "$work"/win64_*.log >&2
    else
        checks=$((checks + 1))
        echo "cross:win64 (${#win_srcs[@]} TUs ok)"
    fi
else
    echo "cross:win64 SKIP (mingw not installed)"
fi

if [[ $have_wasm -eq 1 ]]; then
    if [[ $(check_rc "$work/wasm32_*.log.rc") -ne 0 ]]; then
        fail=1
        echo "[FAIL] cross:wasm32 clang wasm32 diagnostics:" >&2
        cat "$work"/wasm32_*.log >&2
    else
        checks=$((checks + 1))
        echo "cross:wasm32 (${#wasm_srcs[@]} TUs ok)"
    fi
else
    echo "cross:wasm32 SKIP (clang not installed)"
fi

if [[ $have_node -eq 1 ]]; then
    if [[ $(cat "$work/node.log.rc") -ne 0 ]]; then
        fail=1
        echo "[FAIL] cross:wasm_host_js node --check diagnostics:" >&2
        cat "$work/node.log" >&2
    else
        checks=$((checks + 1))
        echo "cross:wasm_host_js (ok)"
    fi
else
    echo "cross:wasm_host_js SKIP (node not installed)"
fi

if [[ $fail -ne 0 ]]; then exit 1; fi
echo "cross: $checks checks ok"
