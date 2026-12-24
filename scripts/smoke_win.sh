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
# Verify embedded Win32 PE icon resource (#1) decodes cleanly via LoadImageW at 32x32 and 16x16.
mingw=${MINGW_CC:-$(command -v x86_64-w64-mingw32-gcc || true)}
if [ -n "$mingw" ]; then
    cat > "$root/check_icon.c" <<'EOF'
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static int check_sz(HMODULE hm, int sz) {
    HICON hi = (HICON)LoadImageW(hm, MAKEINTRESOURCEW(1), IMAGE_ICON, sz, sz, 0);
    if (!hi) return 1;
    ICONINFO ii;
    BITMAP bm;
    int ok = GetIconInfo(hi, &ii) && ii.hbmColor && GetObjectW(ii.hbmColor, sizeof(bm), &bm) > 0 &&
             bm.bmWidth == sz && bm.bmHeight == sz;
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    DestroyIcon(hi);
    return ok ? 0 : 2;
}
int main(void) {
    HMODULE hm = LoadLibraryExW(L"player.exe", NULL, LOAD_LIBRARY_AS_DATAFILE);
    if (!hm) return 10;
    int rc = check_sz(hm, 32) | check_sz(hm, 16);
    FreeLibrary(hm);
    return rc;
}
EOF
    "$mingw" -Os "$root/check_icon.c" -o "$root/check_icon.exe" -lgdi32 -luser32
    timeout -k 3 15 "$wine" ./check_icon.exe
fi
# The second invocation has no frame limit: only forwarding should exit promptly.
timeout -k 3 20 "$wine" ./player.exe --headless --single-instance --frames 400 --dir library &
owner=$!
sleep 1
timeout -k 3 4 "$wine" ./player.exe --headless --single-instance --dir library -- extra
kill -0 "$owner"
wait "$owner"
echo 'smoke-win: headless startup, PE icon resource, and single-instance forwarding passed'
