#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
it_init_run_dir
trap it_cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
printf 'ALLOW_IPSEC client1.localhost\nALLOW_IPSEC client2.localhost\n' > "$FD_TEST_RUN_DIR/acl.conf"
sed -e "s#doc/localhost/server-acl.conf#$FD_TEST_RUN_DIR/acl.conf#" \
	-e "s/Port = 3868;/Port = $FD_TEST_SERVER_PORT;/" \
	"$FD_ROOT/doc/localhost/server.conf" > "$FD_TEST_RUN_DIR/server.conf"
for n in 1 2; do
	cat > "$FD_TEST_RUN_DIR/client$n-test_app.conf" <<EOF
mode = client;
EOF
	# The localhost cert covers client.localhost, not these per-client identities.
	# TLS is disabled for these peers and SecPort is zero, so omit the unused
	# credentials from these generated configs instead of weakening validation.
	sed -e '/^TLS_Cred[[:space:]]*=/d' -e '/^TLS_CA[[:space:]]*=/d' \
	    -e "s/client.localhost/client$n.localhost/" \
	    -e "s/Port = 3869;/Port = $((3868+n));/" \
	    -e "s/Port = 3868;/Port = $FD_TEST_SERVER_PORT;/" \
	    -e "s#doc/localhost/client-test_app.conf#$FD_TEST_RUN_DIR/client$n-test_app.conf#" \
	    "$FD_ROOT/doc/localhost/client.conf" > "$FD_TEST_RUN_DIR/client$n.conf"
done
it_start_role server "$FD_TEST_RUN_DIR/server.conf"
it_start_role client1 "$FD_TEST_RUN_DIR/client1.conf"
it_start_role client2 "$FD_TEST_RUN_DIR/client2.conf"
it_wait_pattern "$FD_TEST_RUN_DIR/client1.log" "STATE_OPEN" "$FD_TEST_TIMEOUT" "client1 STATE_OPEN" || it_die "client1 did not open"
it_wait_pattern "$FD_TEST_RUN_DIR/client2.log" "STATE_OPEN" "$FD_TEST_TIMEOUT" "client2 STATE_OPEN" || it_die "client2 did not open"
it_follow_role client1
it_follow_role client2
it_follow_role server
for n in 1 2; do
	it_send_and_verify_role "client$n" >/dev/null
done
it_stop_role client1
if ! kill -0 "$(it_pid_is_ours client2)" 2>/dev/null; then it_die "client2 died when client1 disconnected"; fi
it_send_and_verify_role client2 >/dev/null
echo "TEST RESULTS"
echo "============"
echo "Concurrent clients: PASS (independent answers and survivor after disconnect)"
