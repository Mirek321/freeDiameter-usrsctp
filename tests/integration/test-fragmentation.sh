#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
it_init_run_dir
trap it_cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
payload=${FD_FRAGMENT_PAYLOAD:-32768}
[[ $payload =~ ^[1-9][0-9]*$ ]] || it_die "FD_FRAGMENT_PAYLOAD must be a positive integer"
cat > "$FD_TEST_RUN_DIR/client-test_app.conf" <<EOF
mode = client;
long-avp-id = 16777214;
long-avp-len = $payload;
EOF
cat > "$FD_TEST_RUN_DIR/server-test_app.conf" <<EOF
mode = server;
long-avp-id = 16777214;
long-avp-len = $payload;
EOF
sed -e "s#doc/localhost/client-test_app.conf#$FD_TEST_RUN_DIR/client-test_app.conf#" \
	-e "s/Port = 3868;/Port = $FD_TEST_SERVER_PORT;/" \
	"$FD_ROOT/doc/localhost/client.conf" > "$FD_TEST_RUN_DIR/client.conf"
sed -e "s#doc/localhost/server-test_app.conf#$FD_TEST_RUN_DIR/server-test_app.conf#" \
	-e "s/Port = 3868;/Port = $FD_TEST_SERVER_PORT;/" \
	"$FD_ROOT/doc/localhost/server.conf" > "$FD_TEST_RUN_DIR/server.conf"
grep -Fq "$FD_TEST_RUN_DIR/client-test_app.conf" "$FD_TEST_RUN_DIR/client.conf" ||
	it_die "generated client config does not load its fragmentation test_app config"
grep -Fq "$FD_TEST_RUN_DIR/server-test_app.conf" "$FD_TEST_RUN_DIR/server.conf" ||
	it_die "generated server config does not load its fragmentation test_app config"
grep -Fq "long-avp-id = 16777214;" "$FD_TEST_RUN_DIR/client-test_app.conf" ||
	it_die "generated client test_app config is missing long-avp-id"
grep -Fq "long-avp-id = 16777214;" "$FD_TEST_RUN_DIR/server-test_app.conf" ||
	it_die "generated server test_app config is missing long-avp-id"
it_start_role server "$FD_TEST_RUN_DIR/server.conf"
it_start_role client "$FD_TEST_RUN_DIR/client.conf"
it_wait_pattern "$FD_TEST_RUN_DIR/server.log" 'Long AVP Id .*: 16777214' "$FD_TEST_TIMEOUT" "server long AVP config" || it_die "server test_app did not parse the fragmentation config"
it_wait_pattern "$FD_TEST_RUN_DIR/client.log" 'Long AVP Id .*: 16777214' "$FD_TEST_TIMEOUT" "client long AVP config" || it_die "client test_app did not parse the fragmentation config"
it_wait_open || it_die "Diameter peer did not reach STATE_OPEN"
it_follow_logs
nonce=$(it_send_and_verify)
grep -Fq "Payload: OK length=$payload" "$FD_TEST_RUN_DIR/client.log" || it_die "fragment payload verification was not logged"
echo "TEST RESULTS"
echo "============"
echo "Fragmentation ($payload-byte AVP): PASS (nonce=$nonce, payload intact)"
