/*********************************************************************************************************
* Shared helpers for the testcnx_*_usrsctp connection-context tests.                                       *
*                                                                                                          *
* The network helpers (tcu_*) work with both SCTP flavours. With USE_USRSCTP the backend source is         *
* included here so the tests can reach its static internals (fd_usrsctp_handle_message, the callback      *
* context, the live-socket counter). The executable then interposes libfdcore's copy of fd_usrsctp_ops,   *
* so every connection in the test runs through this same compiled copy.                                    *
*                                                                                                          *
* Network tests need CAP_NET_RAW in the usrsctp flavour (raw SCTP sockets).                                *
*********************************************************************************************************/

#ifndef _TESTCNX_USRSCTP_H
#define _TESTCNX_USRSCTP_H

#include "tests.h"

#include <cnxctx.h>
#include <dirent.h>

#if defined(USE_USRSCTP) && !defined(DISABLE_SCTP)
#include "sctp_usrsctp.c"
#define TCU_WHITEBOX 1
#endif

#ifndef DISABLE_SCTP

#define TCU_BOUND_SECONDS	15	/* upper bound for an operation that must not deadlock */

static struct fd_list tcu_endpoints = FD_LIST_INITIALIZER(tcu_endpoints);
static uint16_t tcu_port;

/* Configure the daemon for loopback IPv4 SCTP on <port> and build the endpoint list. */
static inline void tcu_setup(uint16_t port)
{
	struct addrinfo hints, *addresses, *address;
	char service[8];

	tcu_port = port;
	fd_g_config->cnf_flags.no_ip6 = 1;
	fd_g_config->cnf_sctp_str = 4;

	memset(&hints, 0, sizeof(hints));
	hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
	hints.ai_family = AF_INET;
	snprintf(service, sizeof(service), "%u", port);
	CHECK(0, getaddrinfo("127.0.0.1", service, &hints, &addresses));
	for (address = addresses; address; address = address->ai_next)
		CHECK(0, fd_ep_add_merge(&tcu_endpoints, address->ai_addr,
					address->ai_addrlen, EP_FL_CONF | EP_ACCEPTALL));
	freeaddrinfo(addresses);
}

static inline struct cnxctx *tcu_listen(void)
{
	struct cnxctx *listener = fd_cnx_serv_sctp(tcu_port, &tcu_endpoints);
	CHECK(1, listener ? 1 : 0);
	CHECK(0, fd_cnx_serv_listen(listener));
	return listener;
}

static inline void *tcu_connect_thr(void *arg)
{
	(void)arg;
	fd_log_threadname("testcnx_usrsctp:connect");
	return fd_cnx_cli_connect_sctp(1, tcu_port, &tcu_endpoints, NULL);
}

/* Connect a client to <listener> and accept it; both ends are returned without receivers. */
static inline void tcu_pair(struct cnxctx *listener, struct cnxctx **server, struct cnxctx **client)
{
	pthread_t thr;
	void *res;

	CHECK(0, pthread_create(&thr, NULL, tcu_connect_thr, NULL));
	*server = fd_cnx_serv_accept(listener);
	CHECK(0, pthread_join(thr, &res));
	CHECK(1, *server ? 1 : 0);
	*client = res;
	CHECK(1, *client ? 1 : 0);
}

/* Connected pair with clear-text receivers started on both sides. */
static inline void tcu_pair_started(struct cnxctx *listener, struct cnxctx **server, struct cnxctx **client)
{
	tcu_pair(listener, server, client);
	CHECK(0, fd_cnx_start_clear(*server, 1));
	CHECK(0, fd_cnx_start_clear(*client, 1));
}

/* <from> sends <len> bytes, <to> must receive exactly them. */
static inline void tcu_transfer(struct cnxctx *from, struct cnxctx *to, const void *data, size_t len)
{
	unsigned char *received;
	size_t received_len;

	CHECK(0, fd_cnx_send(from, (unsigned char *)data, len));
	CHECK(0, fd_cnx_receive(to, NULL, &received, &received_len));
	CHECK(len, received_len);
	CHECK(0, memcmp(received, data, len));
	free(received);
}

/* Receive on <conn> with a timeout, so a missing event fails instead of hanging the test. */
static inline int tcu_receive(struct cnxctx *conn, unsigned char **buf, size_t *len)
{
	struct timespec ts;

	CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
	ts.tv_sec += TCU_BOUND_SECONDS;
	return fd_cnx_receive(conn, &ts, buf, len);
}

/* Run fn(arg) in a thread and fail the test if it does not return within TCU_BOUND_SECONDS. */
struct tcu_bounded {
	void (*fn)(void *);
	void *arg;
};

static inline void *tcu_bounded_thr(void *arg)
{
	struct tcu_bounded *b = arg;
	b->fn(b->arg);
	return NULL;
}

static inline void tcu_run_bounded(void (*fn)(void *), void *arg, const char *what)
{
	struct tcu_bounded b = { fn, arg };
	struct timespec ts;
	pthread_t thr;
	int ret;

	CHECK(0, pthread_create(&thr, NULL, tcu_bounded_thr, &b));
	CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
	ts.tv_sec += TCU_BOUND_SECONDS;
	ret = pthread_timedjoin_np(thr, NULL, &ts);
	if (ret == ETIMEDOUT)
		FAILTEST("%s did not complete within %d s (deadlock)", what, TCU_BOUND_SECONDS);
	CHECK(0, ret);
}

static inline void tcu_destroy_cb(void *arg)
{
	fd_cnx_destroy(arg);
}

/* fd_cnx_destroy() that must not hang. */
static inline void tcu_destroy_bounded(struct cnxctx *conn, const char *what)
{
	tcu_run_bounded(tcu_destroy_cb, conn, what);
}

/* Number of open file descriptors of the process. */
static inline int tcu_open_fds(void)
{
	DIR *dir = opendir("/proc/self/fd");
	struct dirent *entry;
	int count = 0;

	CHECK(1, dir ? 1 : 0);
	while ((entry = readdir(dir)) != NULL)
		if (entry->d_name[0] != '.')
			count++;
	closedir(dir);
	return count - 1;	/* the DIR itself */
}

/*
 * HOOK_DATA_RECEIVED is called by the receive path of both backends for each complete message,
 * after the message has been reassembled and before it is posted to the connection FIFO. In the
 * usrsctp backend that is inside fd_usrsctp_handle_message() while it holds a callback reference,
 * so the hook is used to observe and to hold a receive callback in flight.
 */
static struct {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	int blocking;		/* hook callers wait while set */
	int entered;		/* calls that reached the hook */
	int waiting;		/* calls currently held */
	struct fd_hook_hdl *hdl;
} tcu_hook = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0, NULL };

static inline void tcu_hook_cb(enum fd_hook_type type, struct msg *msg, struct peer_hdr *peer,
			void *other, struct fd_hook_permsgdata *pmd, void *regdata)
{
	(void)type; (void)msg; (void)peer; (void)other; (void)pmd; (void)regdata;
	pthread_mutex_lock(&tcu_hook.lock);
	tcu_hook.entered++;
	tcu_hook.waiting++;
	pthread_cond_broadcast(&tcu_hook.cond);
	while (tcu_hook.blocking)
		pthread_cond_wait(&tcu_hook.cond, &tcu_hook.lock);
	tcu_hook.waiting--;
	pthread_cond_broadcast(&tcu_hook.cond);
	pthread_mutex_unlock(&tcu_hook.lock);
}

static inline void tcu_hook_install(void)
{
	if (!tcu_hook.hdl)
		CHECK(0, fd_hook_register(HOOK_MASK(HOOK_DATA_RECEIVED), tcu_hook_cb,
					  NULL, NULL, &tcu_hook.hdl));
}

static inline void tcu_hook_set_blocking(int blocking)
{
	pthread_mutex_lock(&tcu_hook.lock);
	tcu_hook.blocking = blocking;
	pthread_cond_broadcast(&tcu_hook.cond);
	pthread_mutex_unlock(&tcu_hook.lock);
}

static inline void tcu_hook_reset(void)
{
	pthread_mutex_lock(&tcu_hook.lock);
	tcu_hook.entered = 0;
	pthread_mutex_unlock(&tcu_hook.lock);
}

/* Wait (bounded) until <n> calls have reached the hook in total. */
static inline void tcu_hook_wait_entered(int n)
{
	struct timespec ts;
	int ret = 0;

	CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
	ts.tv_sec += TCU_BOUND_SECONDS;
	pthread_mutex_lock(&tcu_hook.lock);
	while (tcu_hook.entered < n && ret != ETIMEDOUT)
		ret = pthread_cond_timedwait(&tcu_hook.cond, &tcu_hook.lock, &ts);
	pthread_mutex_unlock(&tcu_hook.lock);
	if (ret == ETIMEDOUT)
		FAILTEST("only %d of %d receive callbacks reached the hook", tcu_hook.entered, n);
}

/* Wait (bounded) until no call is held in the hook. */
static inline void tcu_hook_wait_idle(void)
{
	struct timespec ts;
	int ret = 0;

	CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
	ts.tv_sec += TCU_BOUND_SECONDS;
	pthread_mutex_lock(&tcu_hook.lock);
	while (tcu_hook.waiting && ret != ETIMEDOUT)
		ret = pthread_cond_timedwait(&tcu_hook.cond, &tcu_hook.lock, &ts);
	pthread_mutex_unlock(&tcu_hook.lock);
	CHECK(0, ret);
}

#endif /* DISABLE_SCTP */

#ifdef TCU_WHITEBOX

/* A dummy, never dereferenced, socket identity for messages injected into a fake connection. */
static int tcu_dummy_socket_storage;
#define TCU_DUMMY_SOCKET	((struct socket *)&tcu_dummy_socket_storage)

static inline int tcu_live_sockets(void)
{
	int n;
	pthread_mutex_lock(&fd_usrsctp_counter_lock);
	n = fd_usrsctp_live_sockets;
	pthread_mutex_unlock(&fd_usrsctp_counter_lock);
	return n;
}

/*
 * A connection object with a callback context and an event FIFO of <fifo_max> entries, but no
 * socket: messages are injected with tcu_inject() as the reader thread would hand them over.
 */
static inline struct cnxctx *tcu_fake_conn(int fifo_max)
{
	struct cnxctx *conn = calloc(1, sizeof(*conn));

	CHECK(1, conn ? 1 : 0);
	conn->cc_socket = -1;
	conn->cc_proto = IPPROTO_SCTP;
	conn->cc_family = AF_INET;
	conn->cc_transport.type = FD_CNX_TRANSPORT_USRSCTP;
	conn->cc_transport.ops = &fd_usrsctp_ops;
	conn->cc_transport.endpoint.usrsctp = TCU_DUMMY_SOCKET;
	snprintf(conn->cc_id, sizeof(conn->cc_id), "fake usrsctp connection");
	CHECK(0, fd_fifo_new(&conn->cc_incoming, fifo_max));
	conn->cc_usrsctp_cbctx = fd_usrsctp_cbctx_new(conn);
	CHECK(1, conn->cc_usrsctp_cbctx ? 1 : 0);
	return conn;
}

/* Free the callback context (as fd_usrsctp_close does) unless already done, then the rest. */
static inline void tcu_fake_free(struct cnxctx *conn)
{
	fd_usrsctp_cbctx_free(conn->cc_usrsctp_cbctx);
	conn->cc_usrsctp_cbctx = NULL;
	fd_event_destroy(&conn->cc_incoming, free);
	free(conn);
}

/* Hand a copy of <len> bytes to the receive callback, as the reader thread does. */
static inline int tcu_inject(struct fd_usrsctp_cbctx *ctx, const void *bytes, size_t len,
		      uint16_t sid, uint16_t ssn, int flags)
{
	struct sctp_rcvinfo rcv;
	void *data = NULL;

	memset(&rcv, 0, sizeof(rcv));
	rcv.rcv_sid = sid;
	rcv.rcv_ssn = ssn;
	if (bytes) {
		data = malloc(len ? len : 1);
		CHECK(1, data ? 1 : 0);
		memcpy(data, bytes, len);
	}
	return fd_usrsctp_handle_message(ctx, TCU_DUMMY_SOCKET, data, len, rcv, flags);
}

/* Inject an SCTP notification of <type> (a complete, header-only notification). */
static inline void tcu_inject_notification(struct fd_usrsctp_cbctx *ctx, uint16_t type)
{
	union sctp_notification n;

	memset(&n, 0, sizeof(n));
	n.sn_header.sn_type = type;
	n.sn_header.sn_length = sizeof(n.sn_header);
	tcu_inject(ctx, &n, sizeof(n.sn_header), 0, 0, MSG_NOTIFICATION | MSG_EOR);
}

static inline int tcu_fifo_count(struct cnxctx *conn)
{
	return fd_fifo_length(conn->cc_incoming);
}

/* Pop one event that must be present now (fails instead of blocking). */
static inline int tcu_pop_event(struct cnxctx *conn, size_t *size, void **data)
{
	struct timespec ts;
	int code;

	CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
	ts.tv_sec += 1;
	CHECK(0, fd_event_timedget(conn->cc_incoming, &ts, FDEVP_PSM_TIMEOUT, &code, size, data));
	return code;
}

/* Pop one event, check its code (and payload for FDEVP_CNX_MSG_RECV), and free it. */
static inline void tcu_expect_event(struct cnxctx *conn, int code, const void *bytes, size_t len)
{
	size_t size = 0;
	void *data = NULL;
	int got = tcu_pop_event(conn, &size, &data);

	CHECK(code, got);
	if (code == FDEVP_CNX_MSG_RECV) {
		CHECK(len, size);
		CHECK(0, memcmp(data, bytes, len));
	}
	free(data);
}

/* Wait (bounded) for ctx->closing, i.e. fd_usrsctp_close() or fd_usrsctp_cbctx_free() has begun. */
static inline void tcu_wait_closing(struct fd_usrsctp_cbctx *ctx, pthread_cond_t *cond)
{
	struct timespec ts;
	int ret = 0;

	CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
	ts.tv_sec += TCU_BOUND_SECONDS;
	pthread_mutex_lock(&ctx->lock);
	while (!ctx->closing && ret != ETIMEDOUT)
		ret = pthread_cond_timedwait(cond, &ctx->lock, &ts);
	pthread_mutex_unlock(&ctx->lock);
	CHECK(0, ret);
}

static inline unsigned int tcu_callback_refs(struct fd_usrsctp_cbctx *ctx)
{
	unsigned int refs;
	pthread_mutex_lock(&ctx->lock);
	refs = ctx->callback_refs;
	pthread_mutex_unlock(&ctx->lock);
	return refs;
}

/* Abort the association of <conn> (ABORT chunk instead of SHUTDOWN): an abrupt peer loss. */
static inline void tcu_abort(struct cnxctx *conn)
{
	struct sctp_sndinfo snd;
	char byte = 0;

	memset(&snd, 0, sizeof(snd));
	snd.snd_flags = SCTP_ABORT;
	usrsctp_sendv(conn->cc_transport.endpoint.usrsctp, &byte, 0, NULL, 0,
		      &snd, sizeof(snd), SCTP_SENDV_SNDINFO, 0);
}

#endif /* TCU_WHITEBOX */

#endif /* _TESTCNX_USRSCTP_H */
