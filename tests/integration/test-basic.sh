#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
it_init_run_dir
it_prepare_run_configs
trap it_cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
it_start_role server "$FD_TEST_RUN_DIR/server.conf"
it_start_role client "$FD_TEST_RUN_DIR/client.conf"
it_wait_open || it_die "Diameter peer did not reach STATE_OPEN"
it_follow_logs
nonce=$(it_send_and_verify)
echo "TEST RESULTS"
echo "============"
echo "Basic Diameter: PASS (nonce=$nonce, Result-Code=2001)"
