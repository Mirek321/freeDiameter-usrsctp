#!/usr/bin/env bash
set -euo pipefail

FD_IT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
FD_ROOT=$(cd "$FD_IT_DIR/../.." && pwd)
FD_BUILD_DIR=${FD_BUILD_DIR:-$FD_ROOT/build-usrsctp}
FD_DAEMON=${FD_DAEMON:-$FD_BUILD_DIR/freeDiameterd/freeDiameterd}
FD_TEST_TIMEOUT=${FD_TEST_TIMEOUT:-45}
FD_POLL_INTERVAL=${FD_POLL_INTERVAL:-0.1}
FD_TEST_RUN_DIR=${FD_TEST_RUN_DIR:-}
FD_TEST_SERVER_PORT=${FD_TEST_SERVER_PORT:-}
FD_IT_OWN_RUN_DIR=0

it_die() { echo "FAIL: $*" >&2; exit 1; }
it_log() { echo "[integration] $*" >&2; }

it_init_run_dir() {
	if [[ -z "$FD_TEST_RUN_DIR" ]]; then
		FD_TEST_RUN_DIR=$(mktemp -d "${TMPDIR:-/tmp}/fd-usrsctp-it.XXXXXX")
		FD_IT_OWN_RUN_DIR=1
	fi
	if [[ -z "$FD_TEST_SERVER_PORT" ]]; then
		FD_TEST_SERVER_PORT=$((20000 + (RANDOM % 20000)))
	fi
	[[ $FD_TEST_SERVER_PORT =~ ^[0-9]+$ ]] &&
		(( FD_TEST_SERVER_PORT > 0 && FD_TEST_SERVER_PORT <= 65535 )) ||
		it_die "FD_TEST_SERVER_PORT must be between 1 and 65535"
	mkdir -p "$FD_TEST_RUN_DIR"
	export FD_TEST_RUN_DIR
	export FD_TEST_SERVER_PORT
	[[ -x "$FD_DAEMON" ]] || it_die "daemon not executable: $FD_DAEMON (build with USE_USRSCTP=ON)"
}

# Give each integration run its own SCTP destination port. This prevents a
# leftover/manual server on the documented port from receiving test traffic.
it_prepare_run_configs() {
	local server_conf=${1:-${FD_SERVER_CONF:-$FD_ROOT/doc/localhost/server.conf}}
	local client_conf=${2:-${FD_CLIENT_CONF:-$FD_ROOT/doc/localhost/client.conf}}
	[[ -f "$server_conf" ]] || it_die "server config not found: $server_conf"
	[[ -f "$client_conf" ]] || it_die "client config not found: $client_conf"
	sed "s/Port = 3868;/Port = $FD_TEST_SERVER_PORT;/" \
		"$server_conf" > "$FD_TEST_RUN_DIR/server.conf"
	sed "s/Port = 3868;/Port = $FD_TEST_SERVER_PORT;/" \
		"$client_conf" > "$FD_TEST_RUN_DIR/client.conf"
}

it_pid_is_ours() {
	local role=$1 pidfile="$FD_TEST_RUN_DIR/$1.pid" pid config
	[[ -s "$pidfile" ]] || return 1
	read -r pid config < "$pidfile" || return 1
	[[ -r "/proc/$pid/cmdline" ]] || return 1
	tr '\0' ' ' < "/proc/$pid/cmdline" | grep -Fq -- "$config" || return 1
	case "$role" in server|client|client[0-9]*) printf '%s\n' "$pid";; *) return 1;; esac
}

it_start_role() {
	local role=$1 config=${2:-} pidfile="$FD_TEST_RUN_DIR/$1.pid" logfile="$FD_TEST_RUN_DIR/$1.log"
	local pid i
	[[ -n "$config" ]] || { [[ $role == server ]] && config=${FD_SERVER_CONF:-$FD_ROOT/doc/localhost/server.conf} || config=${FD_CLIENT_CONF:-$FD_ROOT/doc/localhost/client.conf}; }
	[[ -f "$config" ]] || it_die "$role config not found: $config"
	if it_pid_is_ours "$role" >/dev/null; then it_die "$role is already running from this run directory"; fi
	rm -f "$pidfile"
	(
		cd "$FD_ROOT"
		exec "$FD_DAEMON" -d -d -c "$config"
	) >"$logfile" 2>&1 &
	pid=$!
	printf '%s %s\n' "$pid" "$config" > "$pidfile"
	for ((i=0; i<FD_TEST_TIMEOUT*10; i++)); do
		kill -0 "$pid" 2>/dev/null || { cat "$logfile" >&2; it_die "$role exited during startup"; }
		if grep -q 'freeDiameterd daemon initialized' "$logfile"; then
			it_log "$role started (pid=$pid, log=$logfile)"
			return 0
		fi
		sleep "$FD_POLL_INTERVAL"
	done
	cat "$logfile" >&2
	it_die "$timed out starting $role"
}

it_stop_role() {
	local role=$1 pid i
	pid=$(it_pid_is_ours "$role") || return 0
	kill -TERM "$pid" 2>/dev/null || true
	for ((i=0; i<100; i++)); do
		kill -0 "$pid" 2>/dev/null || break
		sleep 0.1
	done
	if kill -0 "$pid" 2>/dev/null; then
		# Revalidate the command line immediately before signaling a process.
		if it_pid_is_ours "$role" >/dev/null; then kill -KILL "$pid" 2>/dev/null || true; fi
	fi
	rm -f "$FD_TEST_RUN_DIR/$role.pid"
}

it_stop_all() {
	[[ -n "$FD_TEST_RUN_DIR" ]] || return 0
	it_stop_role client2
	it_stop_role client1
	it_stop_role client
	it_stop_role server
}

# Preserve complete logs on failure; remove only the unique directory created by
# this test on success. A caller-supplied run directory is always retained.
it_cleanup() {
	local status=$?
	it_close_followers
	it_stop_all
	if (( FD_IT_OWN_RUN_DIR )); then
		if (( status == 0 )); then
			rm -rf -- "$FD_TEST_RUN_DIR"
		else
			it_log "failure logs preserved in $FD_TEST_RUN_DIR"
		fi
	fi
	return "$status"
}

it_wait_pattern() {
	local file=$1 pattern=$2 timeout=${3:-$FD_TEST_TIMEOUT} desc=${4:-pattern}
	local end=$((SECONDS + timeout))
	while (( SECONDS < end )); do
		grep -Eq -- "$pattern" "$file" 2>/dev/null && return 0
		[[ -f "$file" ]] || :
		sleep "$FD_POLL_INTERVAL"
	done
	echo "Timed out waiting for $desc in $file" >&2
	cat "$file" >&2 2>/dev/null || true
	return 1
}

it_count_pattern() {
	local file=$1 pattern=$2
	grep -Ec -- "$pattern" "$file" 2>/dev/null || true
}

it_wait_pattern_count() {
	local file=$1 pattern=$2 minimum=$3 timeout=${4:-$FD_TEST_TIMEOUT} desc=${5:-pattern count}
	local end=$((SECONDS + timeout)) count=0
	while (( SECONDS < end )); do
		count=$(it_count_pattern "$file" "$pattern")
		if (( count >= minimum )); then return 0; fi
		sleep "$FD_POLL_INTERVAL"
	done
	echo "Timed out waiting for $desc (wanted $minimum, saw $count) in $file" >&2
	cat "$file" >&2 2>/dev/null || true
	return 1
}

it_wait_open() {
	it_wait_pattern "$FD_TEST_RUN_DIR/client.log" "STATE_(WAITCEA|OPEN_NEW).*->[[:space:]]*'?STATE_OPEN" "$FD_TEST_TIMEOUT" "client peer transition into STATE_OPEN"
}

# Follow logs from the current end to avoid matching stale events from startup/retry.
it_follow_role() {
	local role=$1
	case "$role" in
		client)  exec {IT_CLIENT_FD}< <(tail -n 0 -F "$FD_TEST_RUN_DIR/client.log"); IT_CLIENT_TAIL_PID=$! ;;
		client1) exec {IT_CLIENT1_FD}< <(tail -n 0 -F "$FD_TEST_RUN_DIR/client1.log"); IT_CLIENT1_TAIL_PID=$! ;;
		client2) exec {IT_CLIENT2_FD}< <(tail -n 0 -F "$FD_TEST_RUN_DIR/client2.log"); IT_CLIENT2_TAIL_PID=$! ;;
		server)  exec {IT_SERVER_FD}< <(tail -n 0 -F "$FD_TEST_RUN_DIR/server.log"); IT_SERVER_TAIL_PID=$! ;;
		*) it_die "unknown log role: $role" ;;
	esac
}

it_follow_logs() {
	it_follow_role client
	it_follow_role server
}

it_close_followers() {
	local role fdvar pidvar fd pid
	for role in client client1 client2 server; do
		fdvar="IT_${role^^}_FD"; pidvar="IT_${role^^}_TAIL_PID"
		fd=${!fdvar:-}; pid=${!pidvar:-}
		[[ -n "$pid" ]] && kill "$pid" 2>/dev/null || true
		if [[ -n "$fd" ]]; then exec {fd}<&- || true; fi
	done
}

it_send_and_verify_role() {
	local role=$1 client_pid nonce send_line recv_line server_line timeout=${2:-$FD_TEST_TIMEOUT} end
	local client_fdvar="IT_${role^^}_FD" client_fd server_fd=${IT_SERVER_FD:-}
	client_fd=${!client_fdvar:-}
	[[ -n "$client_fd" && -n "$server_fd" ]] || it_die "log followers missing for $role/server"
	client_pid=$(it_pid_is_ours "$role") || it_die "$role process is not running"
	it_log "using isolated SCTP server port $FD_TEST_SERVER_PORT"
	kill -USR1 "$client_pid" || it_die "could not signal client test_app"
	end=$((SECONDS + timeout))
	nonce=
	while (( SECONDS < end )); do
		if IFS= read -r -t "$FD_POLL_INTERVAL" -u "$client_fd" send_line; then
			if [[ $send_line =~ SEND[[:space:]]+([[:xdigit:]]+) ]]; then nonce=${BASH_REMATCH[1],,}; break; fi
		fi
		kill -0 "$client_pid" 2>/dev/null || it_die "client exited while waiting for SEND"
	done
	[[ -n "$nonce" ]] || it_die "timed out waiting for client SEND"
	end=$((SECONDS + timeout))
	local got_server=0 got_answer=0
	while (( SECONDS < end )); do
		if (( ! got_server )) && IFS= read -r -t "$FD_POLL_INTERVAL" -u "$server_fd" server_line; then
			if [[ ${server_line,,} =~ echo[[:space:]]+test-request.*nonce=${nonce}([^[:xdigit:]]|$) ]]; then got_server=1; fi
		fi
		if (( ! got_answer )) && IFS= read -r -t "$FD_POLL_INTERVAL" -u "$client_fd" recv_line; then
			if [[ ${recv_line,,} =~ recv[[:space:]]+no_test-avp[[:space:]]+status:[[:space:]]*([0-9]+) ]]; then
				it_die "client got local/error answer Status: ${BASH_REMATCH[1]} while waiting for nonce $nonce: $recv_line"
			fi
			if [[ ${recv_line,,} =~ recv[[:space:]]+${nonce}([[:space:]]|$) ]]; then
				if [[ ${recv_line,,} =~ recv[[:space:]]+${nonce}[[:space:]]+\(ok\).*status:[[:space:]]*2001 ]]; then
					# Whenever the test app reports a payload check, require that
					# check to have succeeded. Tests that require a payload can set
					# FD_EXPECT_PAYLOAD_LEN to also require its presence and length.
					if [[ ${recv_line,,} =~ payload: ]] && [[ ! ${recv_line,,} =~ payload:[[:space:]]+ok[[:space:]]+length=[0-9]+([[:space:]]|$) ]]; then
						it_die "payload check failed for nonce $nonce: $recv_line"
					fi
					if [[ -n ${FD_EXPECT_PAYLOAD_LEN:-} && ! ${recv_line,,} =~ payload:[[:space:]]+ok[[:space:]]+length=${FD_EXPECT_PAYLOAD_LEN}([[:space:]]|$) ]]; then
						it_die "payload check failed for nonce $nonce: $recv_line"
					fi
					got_answer=1
				else
					it_die "invalid Test-Answer for nonce $nonce: $recv_line"
				fi
			fi
		fi
		(( got_server && got_answer )) && { echo "$nonce"; return 0; }
	done
	cat "$FD_TEST_RUN_DIR/client.log" "$FD_TEST_RUN_DIR/server.log" >&2
	it_die "nonce $nonce did not receive matching server echo and successful answer"
}

it_send_and_verify() { it_send_and_verify_role client "${1:-$FD_TEST_TIMEOUT}"; }
