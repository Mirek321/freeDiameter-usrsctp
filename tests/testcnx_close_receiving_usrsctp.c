/*********************************************************************************************************
* Scenario 5: closing a connection while data is being received.                                           *
*                                                                                                          *
*  - close with an incomplete message (MSG_EOR not seen yet): nothing delivered, partial buffer freed;     *
*  - final fragment arriving after closing began: the message is not completed;                            *
*  - destroy while the reader is blocked delivering into a full connection FIFO (the application stopped   *
*    reading): must not deadlock, both for a data message and for the end-of-association error;            *
*  - destroy while the peer keeps streaming large messages.                                                *
* Closing with several receive callbacks active is covered by testcnx_destroy_callback_usrsctp.            *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT	3889
#define TEST_MESSAGE	"close-while-receiving"
#define TEST_FIFO_MAX	5	/* fd_cnx_init() creates cc_incoming with this limit */

#ifdef TCU_WHITEBOX

static void test_close_with_partial(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;

	LOG_N("[close-rx] close with incomplete messages on two streams");
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE, 5, 0, 1, 0));
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE, 8, 1, 1, 0));
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE + 5, 5, 0, 1, 0));
	CHECK(0, tcu_fifo_count(conn));
	CHECK(1, ctx->partials != NULL ? 1 : 0);
	/* fd_usrsctp_cbctx_free must release both partial buffers (checked by LSan) */
	tcu_fake_free(conn);
}

static void test_final_fragment_after_closing(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;

	LOG_N("[close-rx] final fragment arrives after closing began");
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE, 4, 0, 2, 0));
	pthread_mutex_lock(&ctx->lock);
	ctx->closing = 1;
	pthread_mutex_unlock(&ctx->lock);
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE + 4, sizeof(TEST_MESSAGE) - 4, 0, 2, MSG_EOR));
	CHECK(0, tcu_fifo_count(conn));
	tcu_fake_free(conn);
}

/* The application stops reading: the server FIFO fills up and the reader blocks delivering. */
static void test_destroy_with_full_fifo(struct cnxctx *listener, int peer_closes)
{
	struct cnxctx *server, *client;
	int i, n = peer_closes ? TEST_FIFO_MAX : TEST_FIFO_MAX + 1;

	LOG_N("[close-rx] destroy while the reader waits on a full FIFO (%s)",
	      peer_closes ? "end-of-association error pending" : "data message pending");
	tcu_pair_started(listener, &server, &client);
	tcu_hook_reset();
	for (i = 0; i < n; i++)
		CHECK(0, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
	/* Each message passes the hook just before it is posted: after <n>, the FIFO is full and
	 * the reader is (about to be) blocked posting the last message or the error. */
	tcu_hook_wait_entered(n);
	if (peer_closes) {
		struct timespec pause = { 0, 1000 * 1000 };
		int waited = 0;

		tcu_destroy_bounded(client, "client destroy");
		/* fd_cnx_markerror sets the flag right before it posts the (blocking) error event */
		while (!fd_cnx_teststate(server, CC_STATUS_ERROR) && waited++ < TCU_BOUND_SECONDS * 1000)
			nanosleep(&pause, NULL);
		CHECK(1, fd_cnx_teststate(server, CC_STATUS_ERROR) ? 1 : 0);
	}
	tcu_destroy_bounded(server, "server destroy with a full FIFO");
	if (!peer_closes)
		tcu_destroy_bounded(client, "client destroy");
}

struct streamer {
	struct cnxctx *client;
	unsigned char *payload;
	size_t len;
	int sent;
};

static void *streamer_thr(void *arg)
{
	struct streamer *s = arg;
	while (fd_cnx_send(s->client, s->payload, s->len) == 0)
		s->sent++;
	return NULL;
}

/* The peer streams large (multi-chunk) messages while the receiving side is destroyed. */
static void test_destroy_while_streaming(struct cnxctx *listener)
{
	struct streamer s;
	struct cnxctx *server;
	unsigned char *buf;
	size_t len;
	pthread_t thr;
	int round;

	s.len = 60000;
	s.payload = malloc(s.len);
	CHECK(1, s.payload ? 1 : 0);
	memset(s.payload, 0x5a, s.len);
	for (round = 0; round < 5; round++) {
		LOG_N("[close-rx] round %d: destroy while the peer streams %zu-byte messages", round + 1, s.len);
		tcu_pair_started(listener, &server, &s.client);
		s.sent = 0;
		CHECK(0, pthread_create(&thr, NULL, streamer_thr, &s));
		/* take a couple of complete messages, then destroy mid-stream */
		CHECK(0, tcu_receive(server, &buf, &len));
		CHECK(s.len, len);
		CHECK(0, memcmp(buf, s.payload, len));
		free(buf);
		tcu_destroy_bounded(server, "server destroy mid-stream");
		/* the streamer stops when the client notices the loss */
		CHECK(0, pthread_join(thr, NULL));
		tcu_destroy_bounded(s.client, "client destroy");
	}
	free(s.payload);
}

#endif /* TCU_WHITEBOX */

int main(int argc, char *argv[])
{
#ifndef TCU_WHITEBOX
	/* Uses the usrsctp callback context and the receive hook; kernel SCTP terminates its
	 * receiver thread by cancellation instead. */
	INIT_FD();
	PASSTEST();
#else
	struct cnxctx *listener;

	INIT_FD();
	tcu_hook_install();
	test_close_with_partial();
	test_final_fragment_after_closing();

	tcu_setup(TEST_SCTP_PORT);
	listener = tcu_listen();
	test_destroy_with_full_fifo(listener, 0);
	test_destroy_with_full_fifo(listener, 1);
	test_destroy_while_streaming(listener);
	tcu_destroy_bounded(listener, "listener destroy");
	CHECK(0, tcu_live_sockets());
	PASSTEST();
#endif
}
