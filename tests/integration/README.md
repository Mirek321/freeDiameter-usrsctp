# usrsctp end-to-end tests

These scripts run the built freeDiameter daemon as the current user, using the
localhost configurations and the existing `test_app.fdx` extension. They do
not invoke `sudo`, change firewall rules, or terminate processes they did not
start. Each test gets a unique temporary log/config directory; logs are removed
after a passing test and retained with their path after a failure.

Build first with the userspace SCTP backend and `test_app.fdx` enabled:

```sh
cmake --build build-usrsctp -j2
```

Run all tests (stress defaults to 100 verified request/answer pairs):

```sh
bash tests/integration/run-all.sh
```

Run only the daemon integration cases, without the lifecycle CTests:

```sh
bash tests/integration/run-all.sh --integration-only
```

The same run is available through `./manage.sh integration usrsctp`; unit
CTest cases remain available through `./manage.sh test usrsctp`.

Choose a stress count with the first argument:

```sh
bash tests/integration/test-stress.sh 1000
bash tests/integration/run-all.sh 1000
```

Individual tests are `test-basic.sh`, `test-stress.sh`, `test-reconnect.sh`,
`test-fragmentation.sh`, and `test-concurrent.sh`. `start-server.sh` and
`start-client.sh` launch a daemon into a persistent run directory; pass the
same run directory to `stop-all.sh` when finished. The test scripts manage
their own PIDs and temporary directories.

Useful environment variables:

* `FD_BUILD_DIR`: build directory (default `build-usrsctp`).
* `FD_DAEMON`: daemon binary override.
* `FD_TEST_SERVER_PORT`: server port override. By default, each test uses a
  per-run port to avoid talking to a leftover daemon on port 3868.
* `FD_TEST_TIMEOUT`: startup, connect, and response timeout in seconds (default
  45).
* `FD_MESSAGE_TIMEOUT`: per-request stress timeout (defaults to
  `FD_TEST_TIMEOUT`).
* `FD_FRAGMENT_PAYLOAD`: large AVP payload size in bytes (default 32768).
* `FD_STRESS_COUNT`: default stress count used by `run-all.sh` (default 100).
* `FD_TEST_RUN_DIR`: caller-chosen directory; logs there are retained.

The integration tests require SCTP packets to pass between the two local
processes. This usrsctp build emits raw IP SCTP packets; some Linux setups need
`CAP_NET_RAW`, and a loaded kernel SCTP implementation can interfere by
responding to userspace packets. The scripts deliberately do not change
capabilities, firewall rules, or kernel modules. Configure the host's userspace
SCTP networking separately, then run the tests as an unprivileged user. A
failure retains logs and prints their location.

The fragmentation case sends a 32 KiB AVP through `test_app.fdx` and checks its
length and every byte after echo. Transport-level SCTP reassembly, association
teardown, callback lifetime, and repeated-connection behavior are covered by
the existing `testcnx_*_usrsctp` CTests, which `run-all.sh` runs as its lifecycle
group.

CTest registration is opt-in because these tests start local daemons and rely
on host usrsctp packet permissions/setup:

```sh
cmake -S . -B build-usrsctp -DUSE_USRSCTP=ON \
  -DFD_USRSCTP_INTEGRATION_TESTS=ON
cmake --build build-usrsctp -j2
ctest --test-dir build-usrsctp --output-on-failure
```

The daemon tests are serialized and have a 900-second timeout.
`FD_USRSCTP_STRESS_COUNT` sets the CTest stress count (default 100).
