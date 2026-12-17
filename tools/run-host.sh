#!/bin/sh
# Usage: tools/run-host.sh [app-dir] [extra host flags...]
# Foreground process: commands on stdin, replies on stdout, diagnostics on stderr.
set -eu
cd "$(dirname "$0")/.."
case "${1:-}" in
  ''|-*) ;;
  *) app=$1; shift; set -- --app "$app" "$@" ;;
esac
exec ./bin/fastc --split --stdio "$@"
