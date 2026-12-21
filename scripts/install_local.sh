#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
[ "$1" = musicplayer ] || { echo 'install-local supports APP=musicplayer' >&2; exit 2; }
prefix=${PREFIX:-$HOME/.local}
case "$prefix" in /*) ;; *) prefix=$PWD/$prefix ;; esac
case "$prefix" in *[![:alnum:]_./\ -]*) echo 'Unsupported desktop path character in PREFIX' >&2; exit 2 ;; esac
bin=$prefix/bin
icons=$prefix/share/icons/hicolor/256x256/apps
apps=$prefix/share/applications
mkdir -p "$bin" "$icons" "$apps"
exe=$(mktemp "$bin/.player.XXXXXX")
icon= desktop=
trap 'rm -f "$exe" "$icon" "$desktop"' EXIT
icon=$(mktemp "$icons/.icon.XXXXXX")
desktop=$(mktemp "$apps/.desktop.XXXXXX")
install -m755 bin/musicplayer "$exe"
# Reuse the 256px PNG already embedded in the checked-in Windows icon.
ico=apps/musicplayer/icon.ico
set -- $(od -An -tu1 -j70 -N16 "$ico")
[ "$#" = 16 ] && [ "$1$2" = 00 ] || exit 1
shift 8
size=$(($1 + 256*$2 + 65536*$3 + 16777216*$4))
offset=$(($5 + 256*$6 + 65536*$7 + 16777216*$8))
dd if="$ico" of="$icon" bs=1 skip="$offset" count="$size" status=none
[ "$(wc -c < "$icon")" -eq "$size" ] && [ "$(od -An -tx1 -N8 "$icon" | tr -d ' ')" = 89504e470d0a1a0a ] || exit 1
cat > "$desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Music Player
Exec="$bin/musicplayer" -- %F
Icon=$icons/musicplayer.png
Terminal=false
Categories=AudioVideo;Audio;Player;
EOF
chmod 644 "$icon" "$desktop"
mv -f "$exe" "$bin/musicplayer"
mv -f "$icon" "$icons/musicplayer.png"
mv -f "$desktop" "$apps/musicplayer.desktop"
if command -v update-desktop-database >/dev/null; then update-desktop-database "$apps"; fi
