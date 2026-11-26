#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
it_init_run_dir
trap it_cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
it_prepare_run_configs
server_conf=$FD_TEST_RUN_DIR/server.conf
client_conf=$FD_TEST_RUN_DIR/client.conf
it_start_role server "$server_conf"
it_start_role client "$client_conf"
it_wait_open || it_die "initial connection did not reach STATE_OPEN"
it_follow_logs
it_send_and_verify >/dev/null
it_log "restarting client"
it_stop_role client
it_start_role client "$client_conf"
it_wait_open || it_die "client restart did not reconnect"
it_close_followers; it_follow_logs
it_send_and_verify >/dev/null
it_log "restarting server"
open_pattern="STATE_(WAITCEA|OPEN_NEW).*->[[:space:]]*'?STATE_OPEN"
open_count=$(it_count_pattern "$FD_TEST_RUN_DIR/client.log" "$open_pattern")
it_stop_role server
it_start_role server "$server_conf"
it_wait_pattern_count "$FD_TEST_RUN_DIR/client.log" "$open_pattern" "$((open_count + 1))" "$FD_TEST_TIMEOUT" "client reconnection after server restart" || it_die "client did not reconnect after server restart"
it_close_followers; it_follow_logs
it_send_and_verify >/dev/null
echo "TEST RESULTS"
echo "============"
echo "Reconnect: PASS (client restart, server restart, post-reconnect request/answer)"
