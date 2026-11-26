# Localhost SCTP example

This example connects two freeDiameter processes on one host using SCTP. The
server listens on
`127.0.0.1:3868`; the client listens on `127.0.0.1:3869` and initiates the
connection. Both load `test_app`. TCP and IPv6 are disabled, and the peer
connection uses `No_TLS`.

Run the commands below from the repository root.

## Build and create a local certificate

Configure the userspace backend and enable `test_app`. The userspace backend
uses raw SCTP sockets, which may require `CAP_NET_RAW`:

```sh
cmake -S . -B build-usrsctp -DUSE_USRSCTP=ON -DBUILD_TEST_APP=ON
cmake --build build-usrsctp -j
```

Grant the daemon binary permission to open raw sockets, or run it as root:

```sh
sudo setcap cap_net_raw+ep ./build-usrsctp/freeDiameterd/freeDiameterd
```

Reapply `setcap` after rebuilding the binary. If `setcap` is unavailable, start
each daemon command below with `sudo` instead.

The configuration parser still requires `TLS_Cred` and `TLS_CA` entries even
though this example disables TLS for the peer connection. Create a self-signed
credential for local use:

```sh
mkdir -p doc/localhost/certs
openssl req -x509 -newkey rsa:2048 -nodes -days 3650 \
  -keyout doc/localhost/certs/localhost.key \
  -out doc/localhost/certs/localhost.pem \
  -subj "/CN=server.localhost" \
  -addext "subjectAltName=DNS:server.localhost,DNS:client.localhost,IP:127.0.0.1"
```

The generated files are local credentials and are kept out of version control.

## Start the peers

Open two terminals. Start the server first:

```sh
./build-usrsctp/freeDiameterd/freeDiameterd -c doc/localhost/server.conf
```

Then start the client in the other terminal:

```sh
./build-usrsctp/freeDiameterd/freeDiameterd -c doc/localhost/client.conf
```

## Request/answer test (`test_app`)

`client.conf` and `server.conf` both load `test_app` (see
`client-test_app.conf`/`server-test_app.conf`), freeDiameter's built-in
"ping"-like test application: the client builds and sends a real Diameter
request (`Test-Request`, with a random `Test-AVP` value and a session) over
the usrsctp association, and the server echoes it back as a `Test-Answer`
with `Result-Code = DIAMETER_SUCCESS`. This is the simplest way to confirm a
full Diameter request/answer exchange actually works over usrsctp, not just
that the SCTP association comes up.

With both daemons from "Start the peers" above running, trigger one request
from the client by sending it `SIGUSR1` (the client builds the message and
sends it from its signal handler, see `extensions/test_app/ta_cli.c`):

```sh
kill -SIGUSR1 <client-freeDiameterd-pid>
```

The client's stderr shows `SEND <hex> to 'localhost' (-)`, and shortly after,
`RECV <hex> (Ok) Status: 2001 From 'server.localhost' ('localhost') in
<seconds> sec` — confirming the request went out and the matching answer came
back on the same usrsctp association. The server's stderr shows `ECHO
Test-Request received from 'client.localhost', replying...`. Both daemons also
log periodic statistics (sent/received/echoed counts) via `test_app`'s
background stats thread.

Note: the configuration parser used here was previously documented as also
supporting a separate `test_peercnx` extension; that extension does not exist
in this repository (no sources, not registered in `extensions/CMakeLists.txt`),
so that section has been replaced with the working `test_app` flow above.
