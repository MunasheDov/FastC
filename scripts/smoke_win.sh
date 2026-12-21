#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
app=${1:-musicplayer}
[ "$app" = musicplayer ] || { echo 'smoke-win supports APP=musicplayer' >&2; exit 2; }
wine=${WINE:-$(command -v wine64 || command -v wine || echo /usr/lib/wine/wine64)}
server=${WINESERVER:-$(command -v wineserver || echo /usr/lib/wine/wineserver64)}
for tool in "$wine" "$server" timeout; do
    command -v "$tool" >/dev/null || { echo "smoke-win: missing $tool" >&2; exit 1; }
done

tmp=$(cd "${TMPDIR:-/tmp}" && pwd -P)
root=$(mktemp -d "$tmp/fastc-wine.XXXXXXXX")
export WINEPREFIX="$root/prefix" WINEARCH=win64 HOME="$root"
export XDG_CONFIG_HOME="$root/config" XDG_DATA_HOME="$root/data" XDG_CACHE_HOME="$root/cache"
export XDG_RUNTIME_DIR="$root" WINEDLLOVERRIDES='winemenubuilder.exe,mscoree,mshtml='
unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS FASTC_AUDIO
cleanup() {
    timeout -k 2 5 "$server" -k || :
    timeout -k 2 5 "$server" -w || :
    rm -rf "$root"
}
trap cleanup EXIT
trap 'exit 1' INT TERM HUP
cp "bin/$app.exe" "$root/player.exe"
cd "$root"
mkdir library extra
# Warm the disposable prefix before timing the single-instance check.
timeout -k 3 90 "$wine" ./player.exe --headless --frames 3 --dir library
# The second invocation has no frame limit: only forwarding should exit promptly.
timeout -k 3 20 "$wine" ./player.exe --headless --single-instance --frames 400 --dir library &
owner=$!
sleep 1
timeout -k 3 4 "$wine" ./player.exe --headless --single-instance --dir library -- extra
kill -0 "$owner"
wait "$owner"
echo 'smoke-win: headless startup and single-instance forwarding passed'
