#!/usr/bin/env bash
# Native POSIX portability validator for Linux ELF and Win64 PE release binaries.
set -euo pipefail

ELF=""
PE=""
MAX_GLIBC=""
REQUIRE_RSRC=1
while [[ $# -gt 0 ]]; do
    case "$1" in
        --elf) ELF=${2:?}; shift 2 ;;
        --pe) PE=${2:?}; shift 2 ;;
        --max-glibc) MAX_GLIBC=${2:?}; shift 2 ;;
        --no-rsrc) REQUIRE_RSRC=0; shift ;;
        *) echo "[PORTABILITY FAIL] unknown argument: $1" >&2; exit 2 ;;
    esac
done
if [[ -z $ELF && -z $PE ]]; then
    echo "[PORTABILITY FAIL] specify --elf and/or --pe" >&2
    exit 2
fi

errors=0
ok=1

quoted_list() {
    local sep="" item
    printf '['
    for item in "$@"; do
        printf "%s'%s'" "$sep" "$item"
        sep=", "
    done
    printf ']'
}

check_elf() {
    local path=$1 errs=0 needed=() bad=() syms versions too_new=() offenders=()
    local lib line symbol version raw max_found="none"
    if [[ ! -f $path ]]; then
        echo "[PORTABILITY FAIL] ELF binary not found: $path" >&2
        errors=$((errors + 1))
        return 1
    fi
    local dyn
    if ! dyn=$(readelf -d "$path" 2>/dev/null); then
        echo "[PORTABILITY FAIL] $path: readelf -d failed" >&2
        errors=$((errors + 1))
        return 1
    fi
    while IFS= read -r lib; do
        [[ -n $lib ]] || continue
        needed+=("$lib")
        case " libc.so.6 libm.so.6 libpthread.so.0 libdl.so.2 librt.so.1 " in
            *" $lib "*) ;;
            *) bad+=("$lib") ;;
        esac
    done < <(sed -n 's/.*(NEEDED).*Shared library: \[\([^]]*\)\].*/\1/p' <<< "$dyn")
    if [[ ${#bad[@]} -gt 0 ]]; then
        echo "[PORTABILITY FAIL] $path: unexpected DT_NEEDED libraries: $(quoted_list "${bad[@]}") (allowed: ['libc.so.6', 'libdl.so.2', 'libm.so.6', 'libpthread.so.0', 'librt.so.1'])" >&2
        errors=$((errors + 1))
    fi
    if ! syms=$(objdump -T "$path" 2>/dev/null); then
        echo "[PORTABILITY FAIL] $path: objdump -T failed" >&2
        errors=$((errors + 1))
        return 1
    fi
    while IFS= read -r symbol; do
        case "$symbol" in
            statx|memfd_create)
                echo "[PORTABILITY FAIL] $path: forbidden glibc wrapper symbol bound: $symbol" >&2
                errors=$((errors + 1))
                ;;
        esac
    done < <(awk 'NF {print $NF}' <<< "$syms")
    versions=($(grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' <<< "$syms" | sed 's/^GLIBC_//' | sort -uV))
    if [[ ${#versions[@]} -gt 0 ]]; then max_found=${versions[${#versions[@]}-1]}; fi
    if [[ -n $MAX_GLIBC && ${#versions[@]} -gt 0 ]]; then
        for version in "${versions[@]}"; do
            if [[ "$version" != "$MAX_GLIBC" ]] &&
               [[ "$(printf '%s\n%s\n' "$MAX_GLIBC" "$version" | sort -V | tail -n 1)" == "$version" ]]; then
                too_new+=("$version")
            fi
        done
    fi
    if [[ ${#too_new[@]} -gt 0 ]]; then
        for version in "${too_new[@]}"; do
            while IFS= read -r symbol; do
                [[ ${#offenders[@]} -lt 12 ]] || break
                offenders+=("$symbol")
            done < <(awk -v v="GLIBC_$version" 'index($0, v) {print $NF "@" v}' <<< "$syms")
        done
        printf '[PORTABILITY FAIL] %s: requires GLIBC > %s: ' "$path" "$MAX_GLIBC" >&2
        quoted_list "${too_new[@]}" >&2
        printf ' (' >&2
        local sep=""
        for symbol in "${offenders[@]}"; do
            printf '%s%s' "$sep" "$symbol" >&2
            sep=", "
        done
        printf ')\n' >&2
        errors=$((errors + 1))
    fi
    if [[ $errors -eq 0 ]]; then
        printf '[PORTABILITY OK] ELF %s: DT_NEEDED=' "$(basename "$path")"
        quoted_list "${needed[@]}"
        printf ', max_glibc=%s\n' "$max_found"
    else
        ok=0
    fi
}

check_pe() {
    local path=$1 errs=0 hdrs pe dlls=() bad=() symbols=() raw dc missing=() name bit pair
    if [[ ! -f $path ]]; then
        echo "[PORTABILITY FAIL] PE binary not found: $path" >&2
        errors=$((errors + 1))
        return 1
    fi
    local od="x86_64-w64-mingw32-objdump"
    if ! hdrs=$("$od" -h "$path" 2>/dev/null) || ! pe=$("$od" -p "$path" 2>/dev/null); then
        echo "[PORTABILITY FAIL] $path: $od failed" >&2
        errors=$((errors + 1))
        return 1
    fi
    local has_rsrc=0
    if grep -q '\.rsrc' <<< "$hdrs"; then has_rsrc=1; fi
    if [[ $REQUIRE_RSRC -eq 1 && $has_rsrc -eq 0 ]]; then
        echo "[PORTABILITY FAIL] $path: missing PE .rsrc section (icon/VERSIONINFO/manifest)" >&2
        errors=$((errors + 1))
    fi
    while IFS= read -r name; do
        [[ -n $name ]] || continue
        dlls+=("$name")
        case "$(tr '[:upper:]' '[:lower:]' <<< "$name")" in
            d3d11.dll|dxgi.dll|d3dcompiler_47.dll) bad+=("$name") ;;
        esac
    done < <(awk '/DLL Name:/ {print $3}' <<< "$pe")
    if [[ ${#bad[@]} -gt 0 ]]; then
        echo "[PORTABILITY FAIL] $path: forbidden static DLL imports: $(quoted_list "${bad[@]}")" >&2
        errors=$((errors + 1))
    fi
    for symbol in D3D11CreateDeviceAndSwapChain SetProcessDPIAware; do
        if grep -qw "$symbol" <<< "$pe"; then
            echo "[PORTABILITY FAIL] $path: forbidden static Win32 import: $symbol" >&2
            errors=$((errors + 1))
        fi
    done
    raw=$(awk '/DllCharacteristics/ {print $2; exit}' <<< "$pe")
    if [[ -z $raw ]]; then
        echo "[PORTABILITY FAIL] $path: could not parse DllCharacteristics" >&2
        errors=$((errors + 1))
    else
        raw=${raw#0x}; raw=${raw#0X}
        dc=$((16#$raw))
        for pair in 0020:HIGH_ENTROPY_VA 0040:DYNAMIC_BASE 0100:NX_COMPAT 8000:TERMINAL_SERVICE_AWARE; do
            bit=${pair%%:*}; name=${pair#*:}
            if (( (dc & 16#$bit) == 0 )); then missing+=("$name"); fi
        done
        if [[ ${#missing[@]} -gt 0 ]]; then
            printf '[PORTABILITY FAIL] %s: missing PE hardening DllCharacteristics: ' "$path" >&2
            quoted_list "${missing[@]}" >&2
            printf ' (0x%04x)\n' "$dc" >&2
            errors=$((errors + 1))
        fi
    fi
    if [[ $errors -eq 0 ]]; then
        printf '[PORTABILITY OK] PE %s: DLLs=' "$(basename "$path")"
        quoted_list "${dlls[@]}"
        printf ', .rsrc=%s\n' "$([[ $has_rsrc -eq 1 ]] && echo yes || echo no)"
    else
        ok=0
    fi
}

if [[ -n $ELF ]]; then check_elf "$ELF" || true; fi
if [[ -n $PE ]]; then check_pe "$PE" || true; fi
[[ $errors -eq 0 ]]
