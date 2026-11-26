/*********************************************************************************************************
* Reassembly of SCTP user messages received in several reads (MSG_EOR), usrsctp only.                      *
*                                                                                                          *
* Callback boundaries are not message boundaries: fragments are injected into the receive callback the    *
* way the reader thread hands over usrsctp_recvv() results.                                                 *
*                                                                                                          *
* Already covered (not repeated): empty message / empty first fragment / NULL data, interleaved streams    *
* and oversized messages (testcnx_invalid_input_usrsctp); close with a stored partial and final fragment  *
* after closing (testcnx_close_receiving_usrsctp).                                                          *
*                                                                                                          *
*  - one complete message; two fragments; one-byte fragments; several fragments then the final one;        *
*  - zero-length final fragment carrying MSG_EOR;                                                           *
*  - a Diameter message split inside its header, then the rest: delivered whole and parseable;             *
*  - consecutive complete messages, and a fragmented message followed by a complete one: independent,     *
*    in order, the partial buffer is released after each delivery;                                         *
*  - two messages of the same stream (different SSN) are never combined;                                   *
*  - fragmented message then shutdown/EOF: the partial is never delivered and is freed;                    *
*  - a real multi-chunk message over the network, read back through the reader thread.                     *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT	3892

#ifdef TCU_WHITEBOX

static void check_idle(struct cnxctx *conn)
{
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	CHECK(0, tcu_fifo_count(conn));
	CHECK(1, ctx->partials == NULL ? 1 : 0);
	CHECK(0, tcu_callback_refs(ctx));
}

static void test_split_patterns(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	char msg[100];
	size_t i;

	for (i = 0; i < sizeof(msg); i++)
		msg[i] = (char)('A' + i % 26);

	LOG_N("[frag] one complete message");
	tcu_inject(ctx, msg, sizeof(msg), 0, 1, MSG_EOR);
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, msg, sizeof(msg));
	check_idle(conn);

	LOG_N("[frag] two fragments");
	tcu_inject(ctx, msg, 40, 0, 2, 0);
	CHECK(0, tcu_fifo_count(conn));
	tcu_inject(ctx, msg + 40, sizeof(msg) - 40, 0, 2, MSG_EOR);
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, msg, sizeof(msg));
	check_idle(conn);

	LOG_N("[frag] one-byte fragments");
	for (i = 0; i < sizeof(msg); i++) {
		tcu_inject(ctx, msg + i, 1, 0, 3, i + 1 == sizeof(msg) ? MSG_EOR : 0);
		if (i + 1 < sizeof(msg))
			CHECK(0, tcu_fifo_count(conn));
	}
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, msg, sizeof(msg));
	check_idle(conn);

	LOG_N("[frag] several fragments, then a zero-length final fragment with MSG_EOR");
	tcu_inject(ctx, msg, 30, 0, 4, 0);
	tcu_inject(ctx, msg + 30, 30, 0, 4, 0);
	tcu_inject(ctx, msg + 60, 40, 0, 4, 0);
	CHECK(0, tcu_fifo_count(conn));
	tcu_inject(ctx, msg, 0, 0, 4, MSG_EOR);
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, msg, sizeof(msg));
	check_idle(conn);

	LOG_N("[frag] consecutive complete messages");
	for (i = 0; i < 3; i++)
		tcu_inject(ctx, msg + i, 10, 0, (uint16_t)(5 + i), MSG_EOR);
	for (i = 0; i < 3; i++)
		tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, msg + i, 10);
	check_idle(conn);

	LOG_N("[frag] fragmented message followed by a complete one");
	tcu_inject(ctx, msg, 50, 0, 8, 0);
	tcu_inject(ctx, msg + 50, 50, 0, 8, MSG_EOR);
	tcu_inject(ctx, "next", 4, 0, 9, MSG_EOR);
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, msg, sizeof(msg));
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, "next", 4);
	check_idle(conn);

	LOG_N("[frag] two messages of one stream are not combined (different SSN)");
	tcu_inject(ctx, "first-", 6, 1, 10, 0);
	tcu_inject(ctx, "second-", 7, 1, 11, 0);
	tcu_inject(ctx, "end2", 4, 1, 11, MSG_EOR);
	tcu_inject(ctx, "end1", 4, 1, 10, MSG_EOR);
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, "second-end2", 11);
	tcu_expect_event(conn, FDEVP_CNX_MSG_RECV, "first-end1", 10);
	check_idle(conn);

	tcu_fake_free(conn);
}

/* A real Diameter message split in the middle of its 20-byte header. */
static void test_diameter_header_split(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	struct msg *msg = NULL, *parsed = NULL;
	struct dict_object *cmd;
	uint8_t *buf;
	size_t len, size;
	void *data;

	LOG_N("[frag] Diameter message split inside its header");
	CHECK(0, fd_dict_search(fd_g_config->cnf_dict, DICT_COMMAND, CMD_BY_NAME,
				"Device-Watchdog-Request", &cmd, ENOENT));
	CHECK(0, fd_msg_new(cmd, MSGFL_ALLOC_ETEID, &msg));
	CHECK(0, fd_msg_bufferize(msg, &buf, &len));
	CHECK(1, len >= 20 ? 1 : 0);

	tcu_inject(ctx, buf, 7, 0, 1, 0);		/* version, length, part of the flags */
	CHECK(0, tcu_fifo_count(conn));
	tcu_inject(ctx, buf + 7, 9, 0, 1, 0);		/* still inside the header */
	CHECK(0, tcu_fifo_count(conn));
	tcu_inject(ctx, buf + 16, len - 16, 0, 1, MSG_EOR);
	CHECK(FDEVP_CNX_MSG_RECV, tcu_pop_event(conn, &size, &data));
	CHECK(len, size);
	CHECK(0, memcmp(data, buf, len));
	CHECK(0, fd_msg_parse_buffer((unsigned char **)&data, size, &parsed));
	CHECK(0, fd_msg_free(parsed));
	check_idle(conn);

	free(buf);
	CHECK(0, fd_msg_free(msg));
	tcu_fake_free(conn);
}

static void test_fragment_then_shutdown(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	struct cnxctx *live = NULL;

	LOG_N("[frag] fragmented message, then shutdown notification and EOF");
	tcu_inject(ctx, "incomplete", 10, 0, 1, 0);
	tcu_inject_notification(ctx, SCTP_SHUTDOWN_EVENT);
	CHECK(0, tcu_fifo_count(conn));
	/* EOF as the reader reports it */
	CHECK(1, fd_usrsctp_cbctx_acquire(ctx, &live));
	fd_usrsctp_markerror(ctx, live);
	fd_usrsctp_cbctx_release(ctx);
	tcu_expect_event(conn, FDEVP_CNX_ERROR, NULL, 0);
	/* the tail arriving now is not completed into a message */
	tcu_inject(ctx, "-tail", 5, 0, 1, MSG_EOR);
	CHECK(0, tcu_fifo_count(conn));
	CHECK(1, ctx->partials != NULL ? 1 : 0);	/* freed with the context (LSan) */
	tcu_fake_free(conn);
}

/* A message large enough to be split into several DATA chunks / reads on the real path. */
static void test_network_multichunk(void)
{
	struct cnxctx *listener, *server, *client;
	size_t len = 60000, i;
	unsigned char *payload = malloc(len);

	LOG_N("[frag] %zu-byte messages over the network, reassembled by the reader", len);
	CHECK(1, payload ? 1 : 0);
	for (i = 0; i < len; i++)
		payload[i] = (unsigned char)(i * 7 + 3);
	listener = tcu_listen();
	tcu_pair_started(listener, &server, &client);
	for (i = 0; i < 3; i++) {
		payload[0] = (unsigned char)i;
		tcu_transfer(client, server, payload, len);
	}
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");
	tcu_destroy_bounded(listener, "listener destroy");
	free(payload);
}

#endif /* TCU_WHITEBOX */

int main(int argc, char *argv[])
{
#ifndef TCU_WHITEBOX
	INIT_FD();
	PASSTEST();
#else
	INIT_FD();
	test_split_patterns();
	test_diameter_header_split();
	test_fragment_then_shutdown();
	tcu_setup(TEST_SCTP_PORT);
	test_network_multichunk();
	CHECK(0, tcu_live_sockets());
	PASSTEST();
#endif
}
