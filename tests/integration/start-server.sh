#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
FD_TEST_RUN_DIR=${1:-${FD_TEST_RUN_DIR:-$FD_ROOT/tests/integration/run}}
config=${2:-${FD_SERVER_CONF:-$FD_ROOT/doc/localhost/server.conf}}
it_init_run_dir
it_start_role server "$config"
echo "$FD_TEST_RUN_DIR/server.log"
