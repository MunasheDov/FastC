#!/usr/bin/env bash
# Per-applet monorepo release orchestrator for FastC (Python-free).
# Reads apps/<name>/app.conf manifests, builds configured targets, signs and
# packages artifacts with bin/fc_release, and publishes with gh (on PATH or ~/.local/bin/gh).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
JOBS=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)

APP=""
APP_TITLE=""
APP_VERSION=""
APP_RELEASE=0
APP_TARGETS=""
APP_SERVICES=""
APP_TESTS=""
APP_DESC=""
APP_PUBKEY=""
TMP_ROOT=""
PREV_VERSION=""
BUILT_PLATS=()
BUILT_PATHS=()
GH_BIN=""

usage() {
    cat <<'EOF'
usage: scripts/release_ci.sh [--list-due | --list-all | --publish --app NAME [options]]
  --list-due          Print JSON list of releasable apps missing their version tag
  --list-all          Print JSON list of all opt-in releasable apps
  --publish           Build, sign, package and optionally publish one app
  --app NAME          App directory name under apps/
  --repo OWNER/REPO   GitHub repository (default: GITHUB_REPOSITORY)
  --key PATH          Ed25519 signing key file (optional)
  --primary-url URL   Optional self-hosted primary manifest URL
  --dry-run           Build and package locally without calling gh
EOF
}

trim() {
    local s=$1
    s=${s#"${s%%[![:space:]]*}"}
    s=${s%"${s##*[![:space:]]}"}
    printf '%s' "$s"
}

json_escape() {
    local s=$1
    s=${s//\\/\\\\}
    s=${s//\"/\\\"}
    printf '%s' "$s"
}

log_cmd() {
    printf '+'
    printf ' %q' "$@"
    printf '\n'
}

run() {
    log_cmd "$@"
    "$@"
}

resolve_gh() {
    if command -v gh >/dev/null 2>&1; then
        command -v gh
        return 0
    fi
    if [[ -x ${HOME:-}/.local/bin/gh ]]; then
        printf '%s\n' "${HOME}/.local/bin/gh"
        return 0
    fi
    return 1
}

sha256_file() {
    local path=$1
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$path" | awk '{print $1}'
    else
        shasum -a 256 "$path" | awk '{print $1}'
    fi
}

parse_app_conf() {
    local conf=$1 app=$2 raw line key val lower
    APP=$app
    APP_TITLE=$app
    APP_VERSION="0.1.0"
    APP_RELEASE=0
    APP_TARGETS=""
    APP_SERVICES=""
    APP_TESTS=""
    APP_DESC=""
    APP_PUBKEY=""
    while IFS= read -r raw || [[ -n $raw ]]; do
        line=$(trim "$raw")
        [[ -z $line || $line == \#* || $line != *=* ]] && continue
        key=$(trim "${line%%=*}")
        key=${key,,}
        val=$(trim "${line#*=}")
        case $key in
            name) APP_TITLE=$val ;;
            version) APP_VERSION=$val ;;
            release)
                lower=${val,,}
                case $lower in true|1|yes|on) APP_RELEASE=1 ;; *) APP_RELEASE=0 ;; esac
                ;;
            targets) APP_TARGETS=$val ;;
            services) APP_SERVICES=$val ;;
            test) APP_TESTS=$val ;;
            description) APP_DESC=$val ;;
            update_pubkey) APP_PUBKEY=$val ;;
        esac
    done < "$conf"
}

has_target() {
    local want=$1 item
    local old_ifs=$IFS
    IFS=','
    for item in $APP_TARGETS; do
        item=$(trim "$item")
        if [[ $item == "$want" ]]; then
            IFS=$old_ifs
            return 0
        fi
    done
    IFS=$old_ifs
    return 1
}

app_tests() {
    local old_ifs=$IFS item
    IFS=','
    for item in $APP_TESTS; do
        printf '%s\n' "$(trim "$item")"
    done
    IFS=$old_ifs
}

set_built() {
    BUILT_PLATS+=("$1")
    BUILT_PATHS+=("$2")
}

get_built() {
    local want=$1 i
    for ((i = 0; i < ${#BUILT_PLATS[@]}; i++)); do
        if [[ ${BUILT_PLATS[$i]} == "$want" ]]; then
            printf '%s' "${BUILT_PATHS[$i]}"
            return 0
        fi
    done
    return 1
}

version_ge() {
    local a=$1 b=$2
    [[ $a == "$b" ]] && return 0
    [[ $(printf '%s\n%s\n' "$a" "$b" | sort -V | tail -n 1) == "$a" ]]
}

list_apps() {
    local due_only=$1 conf app first=1
    printf '['
    for conf in apps/*/app.conf; do
        [[ -f $conf ]] || continue
        app=${conf#apps/}
        app=${app%/app.conf}
        parse_app_conf "$conf" "$app"
        [[ $APP_RELEASE -eq 1 ]] || continue
        if [[ $due_only -eq 1 ]]; then
            git rev-parse -q --verify "refs/tags/${app}-v${APP_VERSION}" >/dev/null 2>&1 && continue
        fi
        if [[ $first -eq 1 ]]; then
            first=0
        else
            printf ','
        fi
        printf '"%s"' "$(json_escape "$app")"
    done
    printf ']\n'
}

read_pubkey() {
    local key_path=$1 raw line pub=""
    while IFS= read -r raw || [[ -n $raw ]]; do
        line=$(trim "$raw")
        if [[ $line == public=* ]]; then
            pub=$(trim "${line#public=}")
            if [[ ${#pub} -eq 64 ]]; then
                printf '%s' "$pub"
                return 0
            fi
        fi
    done < "$key_path"
    return 1
}

build_linux_in_container() {
    local container=$1 sub
    mkdir -p build/linux-glibc217 bin
    local cmd=(docker run --rm --user "$(id -u):$(id -g)" -v "$ROOT:/work" -w /work)
    for sub in X11 GL KHR freetype2; do
        if [[ -d /usr/include/$sub ]]; then
            cmd+=(-v "/usr/include/$sub:/ext_inc/$sub:ro")
        fi
    done
    mkdir -p "$HOME/.cache/ccache-linux"
    cmd+=(-v "$HOME/.cache/ccache-linux:/ccache" -e CCACHE_DIR=/ccache
          -e CCACHE_COMPRESS=1 -e CCACHE_MAXSIZE=1G)
    local -a cmake_args=(
        cmake -S . -B build/linux-glibc217 -G "Unix Makefiles"
        -DCMAKE_C_COMPILER=gcc
        -DFASTC_EXTRA_INC=/ext_inc
        "-DFASTC_APP_VERSION=$APP_VERSION"
        "-DFASTC_UPDATE_URL=$UPDATE_URL"
        "-DFASTC_UPDATE_FALLBACK_URL=$FALLBACK_URL"
        "-DFASTC_UPDATE_PUBKEY=$PUBKEY"
    )
    local inner="cc_arg=(); if command -v ccache >/dev/null 2>&1; then cc_arg=(-DCMAKE_C_COMPILER_LAUNCHER=ccache); fi; " a
    for a in "${cmake_args[@]}"; do
        inner+="$(printf '%q ' "$a")"
    done
    inner+="\"\${cc_arg[@]}\" && cmake --build build/linux-glibc217 --target app_${APP} -j${JOBS}"
    cmd+=("$container" bash -ec "$inner")
    run "${cmd[@]}"
    run "$ROOT/scripts/portability_check.sh" --elf "$ROOT/bin/$APP" --max-glibc 2.17
    set_built linux-x64 "$ROOT/bin/$APP"
}

build_targets() {
    local update_url=$1 fallback_url=$2 pubkey=$3
    UPDATE_URL=$update_url
    FALLBACK_URL=$fallback_url
    PUBKEY=$pubkey
    local native_preset=native
    command -v clang >/dev/null 2>&1 || native_preset=native-cc
    local -a ccache_defs=()
    if command -v ccache >/dev/null 2>&1; then
        ccache_defs+=("-DCMAKE_C_COMPILER_LAUNCHER=ccache")
    fi
    local -a cmake_defs=(
        "-DFASTC_APP_VERSION=$APP_VERSION"
        "-DFASTC_UPDATE_URL=$update_url"
        "-DFASTC_UPDATE_FALLBACK_URL=$fallback_url"
        "-DFASTC_UPDATE_PUBKEY=$pubkey"
        "${ccache_defs[@]}"
    )

    run cmake --preset "$native_preset" "${cmake_defs[@]}"
    local -a native_targets=(fc_release)
    if has_target linux-x64 && [[ -z ${FASTC_LINUX_CONTAINER:-} ]]; then
        native_targets+=("app_$APP")
    fi
    local test_name have_player=0
    while IFS= read -r test_name; do
        [[ -n $test_name ]] || continue
        if [[ $test_name == test-musicplayer* ]]; then
            have_player=1
        fi
    done < <(app_tests)
    if [[ $have_player -eq 1 ]]; then
        native_targets+=(fc_pcm fc_standalone_test fc_scenarios library-test metadata-test
                         gen_i18n gen_musicplayer_icon musicplayer-core-test
                         musicplayer-media-test musicplayer-tags-test)
    fi
    while IFS= read -r test_name; do
        [[ -n $test_name ]] || continue
        local tgt=build_tests
        case $test_name in
            test-recovery|test-musicplayer*|test-project|test-plugins) tgt=fastc ;;
        esac
        local found=0 t
        for t in "${native_targets[@]}"; do
            [[ $t == "$tgt" ]] && found=1
        done
        if [[ $found -eq 0 ]]; then
            native_targets+=("$tgt")
        fi
    done < <(app_tests)
    run cmake --build build/native --target "${native_targets[@]}" -j"$JOBS"

    if has_target linux-x64; then
        if [[ -n ${FASTC_LINUX_CONTAINER:-} ]]; then
            build_linux_in_container "$FASTC_LINUX_CONTAINER"
        else
            local out_path="$ROOT/bin/$APP"
            run "$ROOT/scripts/portability_check.sh" --elf "$out_path"
            set_built linux-x64 "$out_path"
        fi
    fi

    if has_target win-x64; then
        run cmake --preset win64 "${cmake_defs[@]}"
        run cmake --build build/win64 --target "app_$APP" -j"$JOBS"
        local exe_path="$ROOT/bin/$APP.exe"
        if command -v x86_64-w64-mingw32-objdump >/dev/null 2>&1; then
            local -a pe_args=(--pe "$exe_path")
            if [[ ! -f "$ROOT/apps/$APP/icon.rc" ]]; then
                pe_args+=(--no-rsrc)
            fi
            run "$ROOT/scripts/portability_check.sh" "${pe_args[@]}"
        fi
        set_built win-x64 "$exe_path"
    fi

    if has_target wasm; then
        run cmake --preset wasm32 "${ccache_defs[@]}"
        run cmake --build build/wasm32 --target "app_$APP" -j"$JOBS"
        set_built wasm "$ROOT/bin/$APP.wasm"
    fi

    while IFS= read -r test_name; do
        [[ -n $test_name ]] || continue
        local escaped pattern
        escaped=$(printf '%s' "$test_name" | sed 's/[][\\.^$*+?(){}|]/\\&/g')
        printf -v pattern '^%s(-|$)' "$escaped"
        run ctest --preset native --output-on-failure --no-tests=error -R "$pattern" -j"$JOBS"
    done < <(app_tests)
}

seed_previous_channel() {
    local repo=$1 app=$2 rel_dir=$3 pubkey=$4
    local app_dir="$rel_dir/$app"
    local archive_dir="$app_dir/.archive"
    mkdir -p "$app_dir" "$archive_dir"
    local base_url="https://github.com/$repo/releases/download/${app}-latest"
    local manifest="$app_dir/${app}-manifest.txt"
    run curl -fsSL --max-time 20 -o "$manifest" "$base_url/${app}-manifest.txt"
    run "$ROOT/bin/fc_release" verify --manifest "$manifest" --pubkey "$pubkey"
    cp "$manifest" "$app_dir/manifest.txt"
    local prev_ver="" cur_plat="" line raw url fname zst arch_out want got
    while IFS= read -r raw || [[ -n $raw ]]; do
        line=$(trim "$raw")
        if [[ $line == version=* ]]; then
            prev_ver=$(trim "${line#version=}")
        elif [[ $line == \[target.*\] ]]; then
            cur_plat=${line#\[target.}
            cur_plat=${cur_plat%\]}
            cur_plat=$(trim "$cur_plat")
        elif [[ $line == \[* ]]; then
            cur_plat=""
        elif [[ -n $cur_plat && $line == url=* && -n $prev_ver ]]; then
            url=$(trim "${line#url=}")
            fname=${url##*/}
            zst="$app_dir/$fname"
            run curl -fsSL --max-time 120 -o "$zst" "$base_url/$fname"
            arch_out="$archive_dir/${cur_plat}-${prev_ver}.bin"
            run zstd -d -q -f "$zst" -o "$arch_out"
            rm -f "$zst"
        elif [[ -n $cur_plat && $line == raw_sha256=* && -n $prev_ver ]]; then
            want=$(trim "${line#raw_sha256=}")
            got=$(sha256_file "$archive_dir/${cur_plat}-${prev_ver}.bin")
            if [[ $got != "$want" ]]; then
                echo "ERR Wrong patch base for $cur_plat" >&2
                return 1
            fi
        fi
    done < "$manifest"
    PREV_VERSION=$prev_ver
}

publish_github() {
    local repo=$1 staging_app_dir=$2 signed=$3
    local ver=$APP_VERSION app=$APP
    local tag="${app}-v${ver}"
    local channel_tag="${app}-latest"
    local -a channel_assets=() version_assets=()
    local p
    while IFS= read -r p; do
        [[ -n $p ]] && channel_assets+=("$p")
    done < <(find "$staging_app_dir" -maxdepth 1 -type f ! -name '.*' -print | LC_ALL=C sort)
    for p in "${EXTRA_RAW[@]}"; do
        [[ -f $p ]] && version_assets+=("$p")
    done
    if [[ ${#version_assets[@]} -eq 0 ]]; then
        version_assets=("${channel_assets[@]}")
    fi
    local sha_lines="" h
    for p in "${version_assets[@]}"; do
        h=$(sha256_file "$p")
        sha_lines+="- \`$(basename "$p")\` — \`$h\`"$'\n'
    done
    local sha_block=""
    if [[ -n $sha_lines ]]; then
        sha_block=$'\n### SHA-256\n'"$sha_lines"
    fi
    local signed_label="Unsigned (configure FC_UPDATE_SIGNING_KEY secret to enable signed auto-updates)"
    if [[ $signed -eq 1 ]]; then
        signed_label="Ed25519 verified"
    fi
    local notes
    notes=$(printf '## %s v%s\n\n%s\n\n- **Auto-Update Manifest:** `https://github.com/%s/releases/download/%s/%s-manifest.txt`\n- **Signed:** %s\n%s' \
        "$APP_TITLE" "$ver" "$APP_DESC" "$repo" "$channel_tag" "$app" "$signed_label" "$sha_block")

    if "$GH_BIN" release view "$tag" --repo "$repo" >/dev/null 2>&1; then
        run "$GH_BIN" release upload "$tag" --repo "$repo" --clobber "${version_assets[@]}"
    else
        run "$GH_BIN" release create "$tag" --repo "$repo" --title "$APP_TITLE v$ver" \
            --notes "$notes" "${version_assets[@]}"
    fi

    if [[ ${#channel_assets[@]} -gt 0 ]]; then
        if "$GH_BIN" release view "$channel_tag" --repo "$repo" >/dev/null 2>&1; then
            local -a payloads=() manifests=()
            for p in "${channel_assets[@]}"; do
                case $p in *.txt) manifests+=("$p") ;; *) payloads+=("$p") ;; esac
            done
            if [[ ${#payloads[@]} -gt 0 ]]; then
                run "$GH_BIN" release upload "$channel_tag" --repo "$repo" --clobber "${payloads[@]}"
            fi
            if [[ ${#manifests[@]} -gt 0 ]]; then
                run "$GH_BIN" release upload "$channel_tag" --repo "$repo" --clobber "${manifests[@]}"
            fi
            run "$GH_BIN" release edit "$channel_tag" --repo "$repo" \
                --title "$APP_TITLE (Latest Channel — v$ver)" --notes "$notes" --latest=false
        else
            run "$GH_BIN" release create "$channel_tag" --repo "$repo" \
                --title "$APP_TITLE (Latest Channel — v$ver)" --notes "$notes" \
                --prerelease --latest=false "${channel_assets[@]}"
        fi
    fi
}

publish_app() {
    local key=$1 primary_url=$2 dry_run=$3 repo_arg=$4
    local conf="apps/$APP/app.conf"
    if [[ ! -f $conf ]]; then
        echo "ERR apps/$APP/app.conf not found" >&2
        return 2
    fi
    local app=$APP
    parse_app_conf "$conf" "$app"
    if [[ $APP_RELEASE -ne 1 ]]; then
        echo "SKIP $app: release=false in apps/$app/app.conf"
        return 0
    fi
    local repo=${repo_arg:-owner/repo}
    local github_manifest_url="https://github.com/$repo/releases/download/${app}-latest/${app}-manifest.txt"
    local update_url=$primary_url
    local fallback_url=$github_manifest_url
    local pubkey=""
    if [[ -n $key && -f $key ]]; then
        pubkey=$(read_pubkey "$key") || {
            echo "ERR Could not find 64-hex public= key in $key" >&2
            return 1
        }
    fi
    if [[ $dry_run -eq 0 && $app == musicplayer ]]; then
        if [[ -z $pubkey || $pubkey != "$APP_PUBKEY" ]]; then
            echo "ERR Music Player requires the existing updater signing key" >&2
            return 1
        fi
    fi

    build_targets "$update_url" "$fallback_url" "$pubkey"

    TMP_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/fc-rel-${app}-XXXXXX")
    local rel_dir="$TMP_ROOT/releases"
    mkdir -p "$rel_dir"
    if [[ $dry_run -eq 0 && -n $repo_arg && -n $pubkey ]]; then
        seed_previous_channel "$repo_arg" "$app" "$rel_dir" "$pubkey"
        if version_ge "$PREV_VERSION" "$APP_VERSION"; then
            echo "ERR Release version must advance the update channel" >&2
            return 1
        fi
    fi
    local staging_app_dir="$rel_dir/$app"
    mkdir -p "$staging_app_dir"
    local signed=0
    if [[ -n $key && -f $key ]]; then
        local notes="${APP_TITLE} v${APP_VERSION} — ${APP_DESC}"
        local plat path
        for plat in linux-x64 win-x64; do
            path=$(get_built "$plat" || true)
            [[ -n $path ]] || continue
            run "$ROOT/bin/fc_release" publish --app "$app" --version "$APP_VERSION" \
                --target "$plat" --bin "$path" --dir "$rel_dir" --key "$key" --notes "$notes"
        done
        run "$ROOT/bin/fc_release" verify \
            --manifest "$staging_app_dir/${app}-manifest.txt" --pubkey "$pubkey"
        signed=1
    fi

    EXTRA_RAW=()
    local pkg_dir="$TMP_ROOT/pkg"
    mkdir -p "$pkg_dir"
    local i plat path arch stage
    for ((i = 0; i < ${#BUILT_PLATS[@]}; i++)); do
        plat=${BUILT_PLATS[$i]}
        path=${BUILT_PATHS[$i]}
        [[ -f $path ]] || continue
        case $plat in
            win-*)
                arch="$pkg_dir/${app}-${APP_VERSION}-${plat}.zip"
                stage="$pkg_dir/.stage_${plat}"
                mkdir -p "$stage"
                cp "$path" "$stage/${app}.exe"
                (cd "$stage" && zip -q -9 -X "$arch" "${app}.exe")
                rm -rf "$stage"
                EXTRA_RAW+=("$arch")
                ;;
            linux-*|freebsd-*)
                arch="$pkg_dir/${app}-${APP_VERSION}-${plat}.tar.gz"
                stage="$pkg_dir/.stage_${plat}"
                mkdir -p "$stage"
                cp "$path" "$stage/${app}"
                tar -C "$stage" --owner=0 --group=0 --numeric-owner --mode=0755 \
                    -cf - "$app" | gzip -9 -n > "$arch"
                rm -rf "$stage"
                EXTRA_RAW+=("$arch")
                ;;
            wasm)
                arch="$pkg_dir/${app}-${APP_VERSION}-wasm.zip"
                stage="$pkg_dir/.stage_wasm"
                mkdir -p "$stage"
                cp "$path" "$stage/${app}.wasm"
                (cd "$stage" && zip -q -9 -X "$arch" "${app}.wasm")
                rm -rf "$stage"
                EXTRA_RAW+=("$arch")
                ;;
            *)
                arch="$pkg_dir/${app}-${APP_VERSION}-${plat}"
                cp -p "$path" "$arch"
                EXTRA_RAW+=("$arch")
                ;;
        esac
    done

    if [[ $dry_run -eq 1 ]]; then
        echo "[dry-run] Ready to publish $app v$APP_VERSION (signed=$signed):"
        for p in $(find "$staging_app_dir" -maxdepth 1 -type f ! -name '.*' -print | LC_ALL=C sort); do
            echo "  channel: $(basename "$p") ($(wc -c < "$p" | tr -d ' ') B)"
        done
        for p in "${EXTRA_RAW[@]}"; do
            echo "  release: $(basename "$p") ($(wc -c < "$p" | tr -d ' ') B)"
        done
    else
        if [[ -z $repo_arg ]]; then
            echo "ERR --repo (or GITHUB_REPOSITORY) required when not in --dry-run" >&2
            return 2
        fi
        GH_BIN=$(resolve_gh) || {
            echo "ERR GitHub CLI (gh) not found on PATH or at ~/.local/bin/gh" >&2
            return 1
        }
        publish_github "$repo_arg" "$staging_app_dir" "$signed"
    fi
    return 0
}

main() {
    local mode="" app="" repo="${GITHUB_REPOSITORY:-}" key="" primary_url="" dry_run=0
    while [[ $# -gt 0 ]]; do
        case $1 in
            --list-due) mode=list-due; shift ;;
            --list-all) mode=list-all; shift ;;
            --publish) mode=publish; shift ;;
            --app)
                [[ $# -ge 2 ]] || { echo "ERR --app requires a value" >&2; return 2; }
                app=$2
                shift 2
                ;;
            --repo)
                [[ $# -ge 2 ]] || { echo "ERR --repo requires a value" >&2; return 2; }
                repo=$2
                shift 2
                ;;
            --key)
                [[ $# -ge 2 ]] || { echo "ERR --key requires a value" >&2; return 2; }
                key=$2
                shift 2
                ;;
            --primary-url)
                [[ $# -ge 2 ]] || { echo "ERR --primary-url requires a value" >&2; return 2; }
                primary_url=$2
                shift 2
                ;;
            --dry-run) dry_run=1; shift ;;
            -h|--help) usage; return 0 ;;
            *)
                echo "ERR unknown argument: $1" >&2
                usage >&2
                return 2
                ;;
        esac
    done

    case $mode in
        list-all) list_apps 0; return 0 ;;
        list-due) list_apps 1; return 0 ;;
        publish)
            if [[ -z $app ]]; then
                echo "ERR --app is required with --publish" >&2
                return 2
            fi
            APP=$app
            publish_app "$key" "$primary_url" "$dry_run" "$repo"
            return $?
            ;;
        *) usage; return 0 ;;
    esac
}

cleanup() {
    if [[ -n $TMP_ROOT && -d $TMP_ROOT ]]; then
        rm -rf "$TMP_ROOT"
    fi
}
trap cleanup EXIT

main "$@"
