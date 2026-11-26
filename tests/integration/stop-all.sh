#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
FD_TEST_RUN_DIR=${1:-${FD_TEST_RUN_DIR:-}}
if [[ -z "$FD_TEST_RUN_DIR" ]]; then
	echo "usage: $0 RUN_DIR" >&2
	exit 2
fi
it_stop_all
for pidfile in "$FD_TEST_RUN_DIR"/*.pid; do
	[[ -e "$pidfile" ]] && { echo "stale PID file remains: $pidfile" >&2; exit 1; }
done
