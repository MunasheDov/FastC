#!/bin/sh
# run-host.sh - launch a persistent FastC host driven over a FIFO.
#
# Usage: tools/run-host.sh [app-dir] [extra host flags...]
#   app-dir defaults to apps/controlpad
#   FIFO  : /tmp/fastc-in.fifo   (agent writes commands here, one per line)
#   OUT   : /tmp/fastc-out.txt   (replies, END-terminated batches)
#   LOG   : /tmp/fastc-host.err  (status/probe/crash lines)
#
# The host opens the FIFO O_RDWR itself (see host/stdio_transport.c
# stdio_open_fifo_rdwr), so writer opens/closes never EOF the session.
# Stop with: echo host_stop > /tmp/fastc-in.fifo   (or kill the job)
set -eu
cd "$(dirname "$0")/.."
APP="${1:-apps/controlpad}"
shift || true
rm -f /tmp/fastc-in.fifo /tmp/fastc-out.txt
mkfifo /tmp/fastc-in.fifo
# --stdio-fifo: the host opens the FIFO O_RDWR itself at startup (never
# blocks for a writer, never EOFs on writer close). Drive it with shell
# appends from any later shell/agent call:
#   printf 'status\n' >> /tmp/fastc-in.fifo; cat /tmp/fastc-out.txt
# NOTE: do NOT use generic file-write tools on the FIFO path — they unlink
# and recreate it as a regular file, orphaning the host's open fd.
exec ./bin/fastc --split --app "$APP" --stdio-fifo /tmp/fastc-in.fifo "$@" > /tmp/fastc-out.txt 2> /tmp/fastc-host.err
