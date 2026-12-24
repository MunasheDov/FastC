#!/usr/bin/env bash
# Zero-Python GitHub Actions release status watcher and post-publish verifier.
# Works without auth on public repos via GitHub REST API; automatically uses
# GH_TOKEN or `gh auth token` when available (for higher rate limits / failure logs).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

APP=musicplayer
TAG=""
REPO=""
WAIT=0
TIMEOUT_SEC=1200
POLL_SEC=15
VERIFY=1

usage() {
    cat <<'EOF'
usage: scripts/release_status.sh [--app NAME] [--tag TAG] [--repo OWNER/REPO]
                                 [--wait] [--timeout SEC] [--poll SEC] [--no-verify]

Inspect (or --wait for) the release.yml GitHub Actions run for an applet tag and
verify the published release archives, latest channel manifest, and delta patches.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --app) APP=${2:?missing --app}; shift 2 ;;
        --tag) TAG=${2:?missing --tag}; shift 2 ;;
        --repo) REPO=${2:?missing --repo}; shift 2 ;;
        --wait) WAIT=1; shift ;;
        --timeout) TIMEOUT_SEC=${2:?missing --timeout}; shift 2 ;;
        --poll) POLL_SEC=${2:?missing --poll}; shift 2 ;;
        --no-verify) VERIFY=0; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "ERR unknown argument: $1" >&2; usage >&2; exit 2 ;;
    esac
done

trim() {
    local s=$1
    s=${s#"${s%%[![:space:]]*}"}
    s=${s%"${s##*[![:space:]]}"}
    printf '%s' "$s"
}

CONF="$ROOT/apps/$APP/app.conf"
if [[ ! -f "$CONF" ]]; then
    echo "ERR manifest not found: $CONF" >&2
    exit 1
fi

APP_VERSION=""
APP_TARGETS=""
while IFS= read -r raw || [[ -n "$raw" ]]; do
    line=$(trim "$raw")
    [[ -n "$line" && "${line:0:1}" != "#" && "$line" == *=* ]] || continue
    key=$(trim "${line%%=*}")
    val=$(trim "${line#*=}")
    case "$key" in
        version) APP_VERSION=$val ;;
        targets) APP_TARGETS=$val ;;
    esac
done < "$CONF"

if [[ -z "$TAG" ]]; then
    [[ -n "$APP_VERSION" ]] || { echo "ERR missing version in $CONF" >&2; exit 1; }
    TAG="${APP}-v${APP_VERSION}"
fi
VERSION=${TAG#"${APP}-v"}

if [[ -z "$REPO" ]]; then
    origin_url=$(git remote get-url origin 2>/dev/null || true)
    if [[ "$origin_url" =~ github\.com[:/]([^/]+/[^/.]+)(\.git)?$ ]]; then
        REPO="${BASH_REMATCH[1]}"
    else
        REPO="MunasheDov/FastC"
    fi
fi

GH_BIN=""
if command -v gh >/dev/null 2>&1; then
    GH_BIN=$(command -v gh)
elif [[ -x "$HOME/.local/bin/gh" ]]; then
    GH_BIN="$HOME/.local/bin/gh"
fi

AUTH_TOKEN="${GH_TOKEN:-}"
if [[ -z "$AUTH_TOKEN" && -n "$GH_BIN" ]]; then
    AUTH_TOKEN=$("$GH_BIN" auth token 2>/dev/null || true)
fi

gh_api() {
    local path=$1
    local -a headers=(
        -H "Accept: application/vnd.github+json"
        -H "X-GitHub-Api-Version: 2022-11-28"
    )
    if [[ -n "$AUTH_TOKEN" ]]; then
        headers+=(-H "Authorization: Bearer $AUTH_TOKEN")
    fi
    curl -fsSL "${headers[@]}" "https://api.github.com${path}"
}

head_ok() {
    local url=$1
    curl -fsIL -o /dev/null "$url"
}

# Extract the latest workflow run matching head_branch == TAG from GitHub's
# pretty-printed JSON response without requiring Python or jq.
find_run_for_tag() {
    local json=$1 want=$2
    awk -v want="$want" '
        function flush_run() {
            if (in_run && branch == want && !found) {
                print id "\t" status "\t" conclusion "\t" html_url
                found = 1
            }
            id = ""; branch = ""; status = ""; conclusion = ""; html_url = ""
        }
        /"workflow_runs": \[/ { in_list = 1; next }
        !in_list { next }
        /^    \{$/ { in_run = 1; id = ""; branch = ""; status = ""; conclusion = ""; html_url = ""; next }
        /^    \},?$/ { flush_run(); in_run = 0; next }
        in_run && /^      "id": / {
            v = $2; gsub(/,/, "", v); id = v; next
        }
        in_run && /^      "head_branch": "/ {
            v = $0; sub(/^      "head_branch": "/, "", v); sub(/",?$/, "", v); branch = v; next
        }
        in_run && /^      "status": "/ {
            v = $0; sub(/^      "status": "/, "", v); sub(/",?$/, "", v); status = v; next
        }
        in_run && /^      "conclusion": / {
            v = $2; gsub(/[",]/, "", v); conclusion = v; next
        }
        in_run && /^      "html_url": "/ {
            v = $0; sub(/^      "html_url": "/, "", v); sub(/",?$/, "", v); html_url = v; next
        }
    ' <<< "$json"
}

print_job_steps() {
    local run_id=$1
    local json
    json=$(gh_api "/repos/${REPO}/actions/runs/${run_id}/jobs")
    awk '
        /"steps": \[/ { in_steps = 1; next }
        in_steps && /^      \]/ { in_steps = 0; next }
        in_steps && /^        \{$/ { name = ""; st = ""; conc = ""; num = ""; next }
        in_steps && /^        \},?$/ {
            if (num != "") {
                c = (conc == "" || conc == "null") ? "-" : conc
                printf "  [%2s] %-11s %-9s %s\n", num, st, c, name
            }
            next
        }
        in_steps && /^          "name": "/ {
            v = $0; sub(/^          "name": "/, "", v); sub(/",?$/, "", v); name = v; next
        }
        in_steps && /^          "status": "/ {
            v = $0; sub(/^          "status": "/, "", v); sub(/",?$/, "", v); st = v; next
        }
        in_steps && /^          "conclusion": / {
            v = $2; gsub(/[",]/, "", v); conc = v; next
        }
        in_steps && /^          "number": / {
            v = $2; gsub(/,/, "", v); num = v; next
        }
    ' <<< "$json"
}

start_ts=$(date +%s)
last_state=""
run_id=""
run_status=""
run_conclusion=""
run_url=""

while true; do
    runs_json=$(gh_api "/repos/${REPO}/actions/workflows/release.yml/runs?per_page=10")
    match=$(find_run_for_tag "$runs_json" "$TAG" || true)
    if [[ -n "$match" ]]; then
        IFS=$'\t' read -r run_id run_status run_conclusion run_url <<< "$match"
        state_key="${run_id}:${run_status}:${run_conclusion}"
        if [[ "$state_key" != "$last_state" ]]; then
            echo "[release-status] tag=${TAG} run=${run_id} status=${run_status} conclusion=${run_conclusion} url=${run_url}"
            last_state=$state_key
        fi
        if [[ "$run_status" == "completed" || "$WAIT" -eq 0 ]]; then
            break
        fi
    else
        if [[ "$WAIT" -eq 0 ]]; then
            echo "ERR no release.yml workflow run found for tag ${TAG} in ${REPO}" >&2
            exit 1
        fi
        if [[ -z "$last_state" ]]; then
            echo "[release-status] waiting for release.yml run for tag ${TAG}..."
            last_state="pending"
        fi
    fi

    now_ts=$(date +%s)
    if (( now_ts - start_ts >= TIMEOUT_SEC )); then
        echo "ERR timed out after ${TIMEOUT_SEC}s waiting for ${TAG}" >&2
        exit 1
    fi
    sleep "$POLL_SEC"
done

echo "[release-status] Steps for run ${run_id}:"
print_job_steps "$run_id"

if [[ "$run_status" != "completed" ]]; then
    echo "[release-status] Run still in progress (re-run with --wait to monitor until completion)."
    exit 0
fi

if [[ "$run_conclusion" != "success" ]]; then
    echo "ERR release workflow failed (conclusion=${run_conclusion}): ${run_url}" >&2
    if [[ -n "$AUTH_TOKEN" && -n "$GH_BIN" ]]; then
        GH_TOKEN="$AUTH_TOKEN" "$GH_BIN" run view "$run_id" --repo "$REPO" --log-failed | tail -n 80 >&2 || true
    fi
    exit 1
fi

if [[ "$VERIFY" -eq 0 ]]; then
    exit 0
fi

echo "[release-status] Verifying published release ${TAG} and ${APP}-latest channel..."
tag_rel_json=$(gh_api "/repos/${REPO}/releases/tags/${TAG}")

target_list=()
old_ifs=$IFS
IFS=','
for item in $APP_TARGETS; do
    item=$(trim "$item")
    [[ -n "$item" ]] && target_list+=("$item")
done
IFS=$old_ifs

errors=0
for tgt in "${target_list[@]}"; do
    ext="tar.gz"
    [[ "$tgt" == win-* ]] && ext="zip"
    asset="${APP}-${VERSION}-${tgt}.${ext}"
    dl_url="https://github.com/${REPO}/releases/download/${TAG}/${asset}"
    if grep -Fq "\"name\": \"${asset}\"" <<< "$tag_rel_json" && head_ok "$dl_url"; then
        echo "  [OK] release asset: ${asset}"
    else
        echo "  [FAIL] missing or unreachable release asset: ${dl_url}" >&2
        errors=$((errors + 1))
    fi
done

manifest_url="https://github.com/${REPO}/releases/download/${APP}-latest/${APP}-manifest.txt"
manifest_txt=$(curl -fsSL "$manifest_url")

m_app=$(awk -F= '$1 == "app" {print $2; exit}' <<< "$manifest_txt")
m_ver=$(awk -F= '$1 == "version" {print $2; exit}' <<< "$manifest_txt")
m_seq=$(awk -F= '$1 == "seq" {print $2; exit}' <<< "$manifest_txt")

if [[ "$m_app" != "$APP" || "$m_ver" != "$VERSION" || ! "$m_seq" =~ ^[0-9]+$ ]]; then
    echo "  [FAIL] unexpected manifest header: app=${m_app} version=${m_ver} seq=${m_seq}" >&2
    errors=$((errors + 1))
else
    echo "  [OK] manifest: app=${m_app} version=${m_ver} seq=${m_seq}"
fi

cur_sec=""
delta_count=0
while IFS= read -r line; do
    line=${line%$'\r'}
    if [[ "$line" =~ ^\[(.*)\]$ ]]; then
        cur_sec="${BASH_REMATCH[1]}"
        continue
    fi
    if [[ "$line" == url=* && -n "$cur_sec" ]]; then
        u="${line#url=}"
        if [[ "$u" != http://* && "$u" != https://* ]]; then
            u="https://github.com/${REPO}/releases/download/${APP}-latest/${u}"
        fi
        if head_ok "$u"; then
            echo "  [OK] ${cur_sec}: ${line#url=}"
        else
            echo "  [FAIL] unreachable ${cur_sec}: ${u}" >&2
            errors=$((errors + 1))
        fi
        if [[ "$cur_sec" == delta.* ]]; then
            delta_count=$((delta_count + 1))
        fi
    fi
done <<< "$manifest_txt"

for tgt in "${target_list[@]}"; do
    if ! grep -Fq "[target.${tgt}]" <<< "$manifest_txt"; then
        echo "  [FAIL] manifest missing [target.${tgt}]" >&2
        errors=$((errors + 1))
    fi
done

if [[ "$errors" -gt 0 ]]; then
    echo "ERR release verification failed (${errors} error(s))" >&2
    exit 1
fi

echo "[RELEASE OK] ${TAG} published (seq=${m_seq}, deltas=${delta_count}) — https://github.com/${REPO}/releases/tag/${TAG}"
