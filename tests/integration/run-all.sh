#!/usr/bin/env bash
set -u
SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
include_lifecycle=1
if [[ ${1:-} == --integration-only ]]; then
	include_lifecycle=0
	shift
fi
stress_count=${1:-${FD_STRESS_COUNT:-100}}
names=("Basic Diameter" "Stress ($stress_count)" "Reconnect" "Fragmentation" "Concurrent clients")
if (( include_lifecycle )); then names+=("Lifecycle"); fi
results=()
failed=0

run_case() {
	local name=$1; shift
	printf '\n--- %s ---\n' "$name"
	if "$@"; then results+=("PASS"); else results+=("FAIL"); failed=$((failed + 1)); fi
}

run_case "${names[0]}" bash "$SCRIPT_DIR/test-basic.sh"
run_case "${names[1]}" bash "$SCRIPT_DIR/test-stress.sh" "$stress_count"
run_case "${names[2]}" bash "$SCRIPT_DIR/test-reconnect.sh"
run_case "${names[3]}" bash "$SCRIPT_DIR/test-fragmentation.sh"
run_case "${names[4]}" bash "$SCRIPT_DIR/test-concurrent.sh"

if (( include_lifecycle )); then
	printf '\n--- %s ---\n' "${names[5]}"
	if [[ ! -f "${FD_BUILD_DIR:-$(cd "$SCRIPT_DIR/../.." && pwd)/build-usrsctp}/CTestTestfile.cmake" ]]; then
		echo "No configured CTest build found for lifecycle tests. Configure/build with USE_USRSCTP=ON first."
		results+=("FAIL"); failed=$((failed + 1))
	elif ctest --test-dir "${FD_BUILD_DIR:-$(cd "$SCRIPT_DIR/../.." && pwd)/build-usrsctp}" --output-on-failure -R '^testcnx_.*_usrsctp$'; then
		results+=("PASS")
	else
		results+=("FAIL"); failed=$((failed + 1))
	fi
fi

printf '\nTEST RESULTS\n============\n'
for i in "${!names[@]}"; do printf '%-22s %s\n' "${names[$i]}:" "${results[$i]}"; done
printf '\nTotal: %d\nPassed: %d\nFailed: %d\n' "${#names[@]}" "$(( ${#names[@]} - failed ))" "$failed"
(( failed == 0 ))
