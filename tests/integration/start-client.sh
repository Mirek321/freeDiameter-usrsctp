#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
FD_TEST_RUN_DIR=${1:-${FD_TEST_RUN_DIR:-$FD_ROOT/tests/integration/run}}
config=${2:-${FD_CLIENT_CONF:-$FD_ROOT/doc/localhost/client.conf}}
it_init_run_dir
it_start_role client "$config"
echo "$FD_TEST_RUN_DIR/client.log"
