/*********************************************************************************************************
* Scenario 4: empty messages and invalid input data.                                                       *
*                                                                                                          *
* Receive side (usrsctp, injected into the receive callback):                                              *
*  - empty message, empty fragment, NULL data (with and without a length), NULL callback context;          *
*  - truncated notification, fragments of two streams interleaved;                                         *
*  - oversized message: reported as an error, and no truncated tail is delivered afterwards.               *
* Send side and API (both flavours where applicable):                                                      *
*  - invalid parameters to fd_cnx_send / fd_cnx_receive and to the usrsctp send / recv ops;                *
*  - sending on a connection whose peer is gone; a real oversized message over the network.                *
* Note: a zero-length SCTP message cannot cross the network (DATA chunks carry at least one byte, and      *
* usrsctp_recvv() returning 0 means EOF), so empty messages can only be tested by injection.               *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT	3888
#define TEST_MESSAGE	"valid"

#ifdef TCU_WHITEBOX

static void test_empty_and_null(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	char empty = 0;

	LOG_N("[invalid] empty complete message is dropped");
	CHECK(1, tcu_inject(ctx, &empty, 0, 0, 0, MSG_EOR));
	CHECK(0, tcu_fifo_count(conn));

	LOG_N("[invalid] NULL data without length is dropped");
	CHECK(1, tcu_inject(ctx, NULL, 0, 0, 0, MSG_EOR));
	CHECK(0, tcu_fifo_count(conn));

	LOG_N("[invalid] NULL data with a length is rejected");
	CHECK(1, tcu_inject(ctx, NULL, 16, 0, 0, MSG_EOR));
	CHECK(0, tcu_fifo_count(conn));
	CHECK(0, fd_cnx_teststate(conn, CC_STATUS_ERROR) ? 1 : 0);

	LOG_N("[invalid] empty first fragment does not corrupt the message");
	CHECK(1, tcu_inject(ctx, &empty, 0, 0, 1, 0));
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE, sizeof(TEST_MESSAGE), 0, 1, MSG_EOR));
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, TEST_MESSAGE, sizeof(TEST_MESSAGE));

	LOG_N("[invalid] NULL callback context (no ulp_info)");
	CHECK(1, tcu_inject(NULL, TEST_MESSAGE, sizeof(TEST_MESSAGE), 0, 0, MSG_EOR));

	CHECK(0, tcu_fifo_count(conn));
	CHECK(0, tcu_callback_refs(ctx));
	CHECK(1, ctx->partials == NULL ? 1 : 0);
	tcu_fake_free(conn);
}

static void test_malformed_fragments(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	static const char a[] = "stream-one-message", b[] = "stream-two";
	uint16_t type = SCTP_SHUTDOWN_EVENT;

	LOG_N("[invalid] fragments of two streams interleaved");
	CHECK(1, tcu_inject(ctx, a, 6, 1, 7, 0));
	CHECK(1, tcu_inject(ctx, b, 3, 2, 7, 0));
	CHECK(1, tcu_inject(ctx, a + 6, 4, 1, 7, 0));
	CHECK(1, tcu_inject(ctx, b + 3, sizeof(b) - 3, 2, 7, MSG_EOR));
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, b, sizeof(b));
	CHECK(0, tcu_fifo_count(conn));
	CHECK(1, tcu_inject(ctx, a + 10, sizeof(a) - 10, 1, 7, MSG_EOR));
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, a, sizeof(a));

	LOG_N("[invalid] notification shorter than its header");
	CHECK(1, tcu_inject(ctx, &type, sizeof(type), 0, 0, MSG_NOTIFICATION | MSG_EOR));
	tcu_expect_event(conn, FDEVP_CNX_ERROR, NULL, 0);
	CHECK(0, tcu_callback_refs(ctx));
	tcu_fake_free(conn);
}

static void test_oversized_fragments(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	uint8_t *chunk = calloc(1, FD_USRSCTP_MAX_MESSAGE);

	CHECK(1, chunk ? 1 : 0);
	LOG_N("[invalid] message larger than FD_USRSCTP_MAX_MESSAGE, in three fragments");
	CHECK(1, tcu_inject(ctx, chunk, FD_USRSCTP_MAX_MESSAGE, 0, 3, 0));
	CHECK(0, tcu_fifo_count(conn));
	CHECK(1, tcu_inject(ctx, chunk, FD_USRSCTP_MAX_MESSAGE, 0, 3, 0));
	tcu_expect_event(conn, FDEVP_CNX_ERROR, NULL, 0);
	/* The tail of the dropped message must not be delivered as a message of its own. */
	CHECK(1, tcu_inject(ctx, chunk, 100, 0, 3, MSG_EOR));
	CHECK(0, tcu_fifo_count(conn));
	CHECK(0, tcu_callback_refs(ctx));
	free(chunk);
	tcu_fake_free(conn);
}

static void test_ops_invalid_params(struct cnxctx *conn)
{
	const struct fd_cnx_transport_ops *ops = conn->cc_transport.ops;
	struct cnxctx none;
	char buf[8];

	LOG_N("[invalid] usrsctp send/recv ops with invalid parameters");
	errno = 0;
	CHECK(-1, ops->send(NULL, 0, TEST_MESSAGE, 1, 0));
	CHECK(EINVAL, errno);
	CHECK(-1, ops->send(conn, 0, NULL, 1, 0));
	CHECK(EINVAL, errno);
	CHECK(-1, ops->send(conn, 0, TEST_MESSAGE, 0, 0));
	CHECK(EINVAL, errno);
	CHECK(-1, ops->recv(conn, NULL, sizeof(buf)));
	CHECK(EINVAL, errno);
	CHECK(-1, ops->recv(conn, buf, 0));
	CHECK(EINVAL, errno);

	memset(&none, 0, sizeof(none));
	none.cc_transport.type = FD_CNX_TRANSPORT_USRSCTP;
	CHECK(-1, ops->send(&none, 0, TEST_MESSAGE, 1, 0));
	CHECK(EBADF, errno);
	CHECK(-1, ops->recv(&none, buf, sizeof(buf)));
	CHECK(EINVAL, errno);
	CHECK(EINVAL, ops->start_clear(&none, 0));
	CHECK(EINVAL, ops->get_remote_eps(&none, &tcu_endpoints));
	ops->close(&none);	/* no socket, no context: nothing to do */
}

#endif /* TCU_WHITEBOX */

#ifndef DISABLE_SCTP
static void test_api_invalid_params(struct cnxctx *listener)
{
	struct cnxctx *server, *client;
	unsigned char *buf;
	size_t len;

	LOG_N("[invalid] fd_cnx_send / fd_cnx_receive with invalid parameters");
	tcu_pair(listener, &server, &client);
	/* receivers not started yet */
	CHECK(EINVAL, fd_cnx_receive(server, NULL, &buf, &len));
	CHECK(0, fd_cnx_start_clear(server, 1));
	CHECK(0, fd_cnx_start_clear(client, 1));

	CHECK(EINVAL, fd_cnx_send(NULL, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
	CHECK(EINVAL, fd_cnx_send(client, NULL, sizeof(TEST_MESSAGE)));
	CHECK(EINVAL, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, 0));
	CHECK(EINVAL, fd_cnx_receive(NULL, NULL, &buf, &len));
	CHECK(EINVAL, fd_cnx_receive(server, NULL, NULL, &len));
	CHECK(EINVAL, fd_cnx_receive(server, NULL, &buf, NULL));
#ifdef TCU_WHITEBOX
	test_ops_invalid_params(client);
#endif
	/* the connection is still usable after all of that */
	tcu_transfer(client, server, TEST_MESSAGE, sizeof(TEST_MESSAGE));

	LOG_N("[invalid] sending to a peer that is gone");
	tcu_destroy_bounded(server, "server destroy");
	CHECK(ENOTCONN, tcu_receive(client, &buf, &len));
	CHECK(EINVAL, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
	tcu_destroy_bounded(client, "client destroy");
}

#ifdef TCU_WHITEBOX
static void test_oversized_over_network(struct cnxctx *listener)
{
	struct cnxctx *server, *client;
	size_t big = FD_USRSCTP_MAX_MESSAGE + 1000;
	unsigned char *payload = calloc(1, big), *buf;
	size_t len;

	CHECK(1, payload ? 1 : 0);
	LOG_N("[invalid] %zu-byte message over the network (receive limit %u)", big, FD_USRSCTP_MAX_MESSAGE);
	tcu_pair_started(listener, &server, &client);
	CHECK(0, fd_cnx_send(client, payload, big));
	CHECK(ENOTCONN, tcu_receive(server, &buf, &len));
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");
	free(payload);
}
#endif
#endif /* DISABLE_SCTP */

int main(int argc, char *argv[])
{
#ifdef DISABLE_SCTP
	INIT_FD();
	PASSTEST();
#else
	struct cnxctx *listener;

	INIT_FD();
#ifdef TCU_WHITEBOX
	test_empty_and_null();
	test_malformed_fragments();
	test_oversized_fragments();
#endif
	tcu_setup(TEST_SCTP_PORT);
	listener = tcu_listen();
	test_api_invalid_params(listener);
#ifdef TCU_WHITEBOX
	test_oversized_over_network(listener);
#endif
	tcu_destroy_bounded(listener, "listener destroy");
#ifdef TCU_WHITEBOX
	CHECK(0, tcu_live_sockets());
#endif
	PASSTEST();
#endif
}
