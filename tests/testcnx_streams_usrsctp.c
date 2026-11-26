/*********************************************************************************************************
* Multiple SCTP streams in one association (usrsctp only).                                                 *
*                                                                                                          *
* The cnxctx receive API does not report the stream of a message (streams only key the reassembly), so    *
* stream preservation is checked on the wire: the server socket is read with usrsctp_recvv() before its   *
* reader is started, which gives the sctp_rcvinfo of every message.                                        *
*                                                                                                          *
*  - negotiated stream counts are reported through the get_streams op / cc_sctp_para;                     *
*  - stream 0, a middle stream and the highest valid stream keep their ID; data is not mixed;             *
*  - several messages on one stream arrive in order (increasing SSN);                                      *
*  - unordered sends are flagged SCTP_UNORDERED on reception;                                              *
*  - an unavailable stream ID is refused without breaking the association;                                *
*  - fd_cnx_send with unordered delivery rotates over all outbound streams;                                *
*  - concurrent senders on different streams: per-stream order kept, no cross-stream contamination;       *
*  - fewer streams negotiated than requested: the lower count is reported and enforced;                   *
*  - finally, the reader thread reassembles and delivers messages of all streams.                         *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT		3890
#define TEST_STREAMS		4
#define TEST_PER_STREAM		25

#ifdef TCU_WHITEBOX

/* Read one complete message from <conn>'s socket (reader not started). */
static size_t wire_recv(struct cnxctx *conn, char *buf, size_t size, struct sctp_rcvinfo *rcv)
{
	size_t total = 0;
	int flags;

	do {
		socklen_t infolen = sizeof(*rcv);
		unsigned int infotype = 0;
		ssize_t n;

		flags = 0;
		n = usrsctp_recvv(conn->cc_transport.endpoint.usrsctp, buf + total, size - total,
				  NULL, NULL, rcv, &infolen, &infotype, &flags);
		CHECK(1, n > 0 ? 1 : 0);
		CHECK(SCTP_RECVV_RCVINFO, infotype);
		CHECK(0, flags & MSG_NOTIFICATION);
		total += (size_t)n;
	} while (!(flags & MSG_EOR));
	return total;
}

static void op_send(struct cnxctx *conn, uint16_t sid, const char *msg, int unordered)
{
	size_t len = strlen(msg);
	CHECK((ssize_t)len, conn->cc_transport.ops->send(conn, sid, msg, len, unordered));
}

static void expect_wire(struct cnxctx *conn, uint16_t sid, const char *msg, int unordered)
{
	struct sctp_rcvinfo rcv;
	char buf[256];
	size_t len = wire_recv(conn, buf, sizeof(buf), &rcv);

	CHECK(strlen(msg), len);
	CHECK(0, memcmp(buf, msg, len));
	CHECK(sid, rcv.rcv_sid);
	CHECK(unordered ? SCTP_UNORDERED : 0, rcv.rcv_flags & SCTP_UNORDERED);
}

static void test_stream_ids(struct cnxctx *server, struct cnxctx *client)
{
	struct sctp_rcvinfo rcv;
	char buf[64], msg[64];
	uint16_t ssn0 = 0;
	int i;

	LOG_N("[streams] negotiated %u/%u (client in/out), %u/%u (server in/out)",
	      client->cc_sctp_para.str_in, client->cc_sctp_para.str_out,
	      server->cc_sctp_para.str_in, server->cc_sctp_para.str_out);
	CHECK(TEST_STREAMS, client->cc_sctp_para.str_out);
	CHECK(TEST_STREAMS, client->cc_sctp_para.str_in);
	CHECK(TEST_STREAMS, server->cc_sctp_para.str_in);
	CHECK(TEST_STREAMS, client->cc_sctp_para.pairs);

	LOG_N("[streams] stream 0, a middle stream and the highest stream keep their ID");
	op_send(client, 0, "on stream zero", 0);
	op_send(client, 2, "on stream two", 0);
	op_send(client, TEST_STREAMS - 1, "on the last stream", 0);
	expect_wire(server, 0, "on stream zero", 0);
	expect_wire(server, 2, "on stream two", 0);
	expect_wire(server, TEST_STREAMS - 1, "on the last stream", 0);

	LOG_N("[streams] sequential messages on one stream stay in order");
	for (i = 0; i < 5; i++) {
		snprintf(msg, sizeof(msg), "stream1 #%d", i);
		op_send(client, 1, msg, 0);
	}
	for (i = 0; i < 5; i++) {
		size_t len = wire_recv(server, buf, sizeof(buf), &rcv);
		snprintf(msg, sizeof(msg), "stream1 #%d", i);
		CHECK(strlen(msg), len);
		CHECK(0, memcmp(buf, msg, len));
		CHECK(1, rcv.rcv_sid);
		if (i == 0)
			ssn0 = rcv.rcv_ssn;
		CHECK((uint16_t)(ssn0 + i), rcv.rcv_ssn);
	}

	LOG_N("[streams] unordered send is flagged unordered");
	op_send(client, 1, "unordered", 1);
	expect_wire(server, 1, "unordered", 1);

	LOG_N("[streams] unavailable stream ID is refused, association still usable");
	errno = 0;
	CHECK(-1, client->cc_transport.ops->send(client, TEST_STREAMS, "x", 1, 0));
	CHECK(1, errno != 0 ? 1 : 0);
	CHECK(-1, client->cc_transport.ops->send(client, 0xffff, "x", 1, 0));
	CHECK(0, fd_cnx_teststate(client, CC_STATUS_ERROR) ? 1 : 0);
	op_send(client, 3, "after invalid stream", 0);
	expect_wire(server, 3, "after invalid stream", 0);
}

static void test_rotation(struct cnxctx *server, struct cnxctx *client)
{
	struct sctp_rcvinfo rcv;
	unsigned seen = 0;
	char buf[64];
	int i;

	LOG_N("[streams] fd_cnx_send with unordered delivery uses every outbound stream");
	CHECK(0, fd_cnx_unordered_delivery(client, 1));
	for (i = 0; i < TEST_STREAMS; i++)
		CHECK(0, fd_cnx_send(client, (unsigned char *)"rotating", 8));
	for (i = 0; i < TEST_STREAMS; i++) {
		CHECK(8, wire_recv(server, buf, sizeof(buf), &rcv));
		CHECK(0, memcmp(buf, "rotating", 8));
		seen |= 1u << rcv.rcv_sid;
	}
	CHECK((1u << TEST_STREAMS) - 1, seen);
	CHECK(0, fd_cnx_unordered_delivery(client, 0));
}

struct sender {
	struct cnxctx *client;
	uint16_t sid;
	pthread_barrier_t *start;
};

static void *sender_thr(void *arg)
{
	struct sender *s = arg;
	char msg[64];
	int i;

	pthread_barrier_wait(s->start);
	for (i = 0; i < TEST_PER_STREAM; i++) {
		int n = snprintf(msg, sizeof(msg), "sid=%u seq=%d", s->sid, i);
		if (s->client->cc_transport.ops->send(s->client, s->sid, msg, n, 0) != n)
			return (void *)1;
	}
	return NULL;
}

static void test_concurrent_streams(struct cnxctx *server, struct cnxctx *client)
{
	struct sender senders[TEST_STREAMS];
	pthread_t thr[TEST_STREAMS];
	pthread_barrier_t start;
	int next[TEST_STREAMS] = { 0 };
	int i;

	LOG_N("[streams] %d concurrent senders, one per stream", TEST_STREAMS);
	CHECK(0, pthread_barrier_init(&start, NULL, TEST_STREAMS));
	for (i = 0; i < TEST_STREAMS; i++) {
		senders[i].client = client;
		senders[i].sid = (uint16_t)i;
		senders[i].start = &start;
		CHECK(0, pthread_create(&thr[i], NULL, sender_thr, &senders[i]));
	}
	for (i = 0; i < TEST_STREAMS * TEST_PER_STREAM; i++) {
		struct sctp_rcvinfo rcv;
		char buf[64], expect[64];
		size_t len = wire_recv(server, buf, sizeof(buf) - 1, &rcv);
		int n;

		CHECK(1, rcv.rcv_sid < TEST_STREAMS ? 1 : 0);
		n = snprintf(expect, sizeof(expect), "sid=%u seq=%d", rcv.rcv_sid, next[rcv.rcv_sid]);
		buf[len] = 0;
		if ((size_t)n != len || memcmp(buf, expect, len))
			FAILTEST("stream %u: got '%s', expected '%s'", rcv.rcv_sid, buf, expect);
		next[rcv.rcv_sid]++;
	}
	for (i = 0; i < TEST_STREAMS; i++) {
		void *res;
		CHECK(0, pthread_join(thr[i], &res));
		CHECK(1, res == NULL ? 1 : 0);
		CHECK(TEST_PER_STREAM, next[i]);
	}
	pthread_barrier_destroy(&start);
}

/* The reader thread on a multi-stream association: everything reaches the cnxctx FIFO. */
static void test_reader_all_streams(struct cnxctx *server, struct cnxctx *client)
{
	unsigned char *buf;
	size_t len;
	unsigned seen = 0;
	int i;

	LOG_N("[streams] reader thread delivers the messages of every stream");
	CHECK(0, fd_cnx_start_clear(server, 1));
	CHECK(0, fd_cnx_start_clear(client, 1));
	for (i = 0; i < TEST_STREAMS; i++) {
		char msg[16];
		snprintf(msg, sizeof(msg), "via %d", i);
		op_send(client, (uint16_t)i, msg, 0);
	}
	for (i = 0; i < TEST_STREAMS; i++) {
		CHECK(0, tcu_receive(server, &buf, &len));
		CHECK(5, len);
		CHECK(0, memcmp(buf, "via ", 4));
		seen |= 1u << (buf[4] - '0');
		free(buf);
	}
	CHECK((1u << TEST_STREAMS) - 1, seen);
}

/* The listener accepts fewer inbound streams than the client asks for. */
static void test_fewer_streams(void)
{
	struct sctp_initmsg init;
	struct cnxctx *listener, *server, *client;

	LOG_N("[streams] peer accepts 2 inbound streams, client requests %d", TEST_STREAMS);
	listener = tcu_listen();
	memset(&init, 0, sizeof(init));
	init.sinit_num_ostreams = 2;
	init.sinit_max_instreams = 2;
	CHECK(0, usrsctp_setsockopt(listener->cc_transport.endpoint.usrsctp, IPPROTO_SCTP,
				    SCTP_INITMSG, &init, sizeof(init)));
	tcu_pair(listener, &server, &client);
	CHECK(2, client->cc_sctp_para.str_out);
	CHECK(2, client->cc_sctp_para.str_in);
	CHECK(2, client->cc_sctp_para.pairs);
	CHECK(2, server->cc_sctp_para.str_in);
	CHECK(-1, client->cc_transport.ops->send(client, 2, "x", 1, 0));
	op_send(client, 1, "within limit", 0);
	expect_wire(server, 1, "within limit", 0);
	/* fd_cnx_send rotation stays within the negotiated streams */
	CHECK(0, fd_cnx_unordered_delivery(client, 1));
	CHECK(0, fd_cnx_send(client, (unsigned char *)"rot", 3));
	CHECK(0, fd_cnx_send(client, (unsigned char *)"rot", 3));
	{
		struct sctp_rcvinfo rcv;
		char buf[8];
		CHECK(3, wire_recv(server, buf, sizeof(buf), &rcv));
		CHECK(1, rcv.rcv_sid < 2 ? 1 : 0);
		CHECK(3, wire_recv(server, buf, sizeof(buf), &rcv));
		CHECK(1, rcv.rcv_sid < 2 ? 1 : 0);
	}
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");
	tcu_destroy_bounded(listener, "listener destroy");
}

#endif /* TCU_WHITEBOX */

int main(int argc, char *argv[])
{
#ifndef TCU_WHITEBOX
	/* Reads the usrsctp socket directly to see stream IDs. */
	INIT_FD();
	PASSTEST();
#else
	struct cnxctx *listener, *server, *client;

	INIT_FD();
	tcu_setup(TEST_SCTP_PORT);
	fd_g_config->cnf_sctp_str = TEST_STREAMS;
	listener = tcu_listen();
	tcu_pair(listener, &server, &client);
	test_stream_ids(server, client);
	test_rotation(server, client);
	test_concurrent_streams(server, client);
	test_reader_all_streams(server, client);
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");
	tcu_destroy_bounded(listener, "listener destroy");

	test_fewer_streams();
	CHECK(0, tcu_live_sockets());
	PASSTEST();
#endif
}
