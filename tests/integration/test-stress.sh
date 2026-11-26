#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "$0")/common.sh"
count=${1:-100}
[[ $count =~ ^[1-9][0-9]*$ ]] || it_die "usage: $0 [positive-message-count]"
it_init_run_dir
it_prepare_run_configs
trap it_cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
it_start_role server "$FD_TEST_RUN_DIR/server.conf"
it_start_role client "$FD_TEST_RUN_DIR/client.conf"
it_wait_open || it_die "Diameter peer did not reach STATE_OPEN"
it_follow_logs
start_ns=$(date +%s%N)
for ((i=1; i<=count; i++)); do
	it_send_and_verify "${FD_MESSAGE_TIMEOUT:-$FD_TEST_TIMEOUT}" >/dev/null
	if (( i % 100 == 0 )); then it_log "verified $i/$count request/answer pairs"; fi
done
end_ns=$(date +%s%N)
elapsed_ns=$((end_ns - start_ns))
elapsed=$(awk -v n="$elapsed_ns" 'BEGIN { printf "%.3f", n/1000000000 }')
rate=$(awk -v n="$count" -v t="$elapsed_ns" 'BEGIN { if (t>0) printf "%.2f", n*1000000000/t; else print "n/a" }')
avg=$(awk '/RECV .*\(Ok\) Status: 2001 .* in [0-9]+\.[0-9]+ sec/ { for (i=1;i<=NF;i++) if ($i=="in") { x=$(i+1); sub(/$/, "", x); sum+=x; n++; break } } END { if (n) printf "%.6f sec", sum/n; else print "unavailable" }' "$FD_TEST_RUN_DIR/client.log")
echo "TEST RESULTS"
echo "============"
echo "Stress ($count): PASS"
echo "Elapsed: ${elapsed}s"
echo "Throughput: $rate messages/s"
echo "Average response time: $avg"
echo "Every request had a server echo and matching nonce with Result-Code 2001."
