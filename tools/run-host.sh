#!/bin/sh
# Usage: tools/run-host.sh [app-dir] [extra host flags...]
# Foreground process: commands on stdin, replies on stdout, diagnostics on stderr.
set -eu
cd "$(dirname "$0")/.."
APP="${1:-apps/controlpad}"
if [ "$#" -gt 0 ]; then shift; fi
exec ./bin/fastc --split --app "$APP" --stdio "$@"
