/*********************************************************************************************************
* Scenario 3: repeated connection creation and closure.                                                    *
*                                                                                                          *
*  - sequential connect / echo / destroy cycles, alternating which side is destroyed first;                *
*  - several clients connecting concurrently, each with its own callback context;                          *
*  - failed connection attempts (no listener, no endpoint) and destroying unstarted connections;           *
*  - start_clear called twice (no second reader);                                                          *
*  - cycles with abrupt peer loss, then a normal echo to show the backend still works;                     *
*  - fds and live usrsctp sockets return to their baseline (leaks are reported by LSan).                   *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT		3887
#define TEST_UNUSED_PORT	3899	/* nothing listens here */
#define TEST_CYCLES		25
#define TEST_CONCURRENT		6
#define TEST_MESSAGE		"repeat"

#ifndef DISABLE_SCTP

static void echo(struct cnxctx *server, struct cnxctx *client)
{
	tcu_transfer(client, server, TEST_MESSAGE, sizeof(TEST_MESSAGE));
	tcu_transfer(server, client, TEST_MESSAGE, sizeof(TEST_MESSAGE));
}

static void test_sequential(struct cnxctx *listener)
{
	struct cnxctx *server, *client;
	int i;

	LOG_N("[repeat] %d sequential connect/echo/destroy cycles", TEST_CYCLES);
	for (i = 0; i < TEST_CYCLES; i++) {
		tcu_pair_started(listener, &server, &client);
		echo(server, client);
		if (i & 1) {
			tcu_destroy_bounded(server, "server destroy");
			tcu_destroy_bounded(client, "client destroy");
		} else {
			tcu_destroy_bounded(client, "client destroy");
			tcu_destroy_bounded(server, "server destroy");
		}
	}
}

static void test_concurrent(struct cnxctx *listener)
{
	struct cnxctx *server[TEST_CONCURRENT], *client[TEST_CONCURRENT];
	pthread_t thr[TEST_CONCURRENT];
	void *res;
	int i, j;

	LOG_N("[repeat] %d clients connecting concurrently", TEST_CONCURRENT);
	for (i = 0; i < TEST_CONCURRENT; i++)
		CHECK(0, pthread_create(&thr[i], NULL, tcu_connect_thr, NULL));
	for (i = 0; i < TEST_CONCURRENT; i++) {
		server[i] = fd_cnx_serv_accept(listener);
		CHECK(1, server[i] ? 1 : 0);
	}
	for (i = 0; i < TEST_CONCURRENT; i++) {
		CHECK(0, pthread_join(thr[i], &res));
		client[i] = res;
		CHECK(1, client[i] ? 1 : 0);
	}
#ifdef TCU_WHITEBOX
	for (i = 0; i < TEST_CONCURRENT; i++)
		for (j = 0; j < TEST_CONCURRENT; j++) {
			CHECK(1, server[i]->cc_usrsctp_cbctx != client[j]->cc_usrsctp_cbctx ? 1 : 0);
			if (i != j) {
				CHECK(1, server[i]->cc_usrsctp_cbctx != server[j]->cc_usrsctp_cbctx ? 1 : 0);
				CHECK(1, client[i]->cc_usrsctp_cbctx != client[j]->cc_usrsctp_cbctx ? 1 : 0);
			}
		}
	CHECK(1 + 2 * TEST_CONCURRENT, tcu_live_sockets());
#else
	(void)j;
#endif
	for (i = 0; i < TEST_CONCURRENT; i++) {
		CHECK(0, fd_cnx_start_clear(server[i], 1));
		CHECK(0, fd_cnx_start_clear(client[i], 1));
	}
	/* Clients and servers were paired by accept order: find each client's server by echo. */
	for (i = 0; i < TEST_CONCURRENT; i++) {
		unsigned char *buf;
		size_t len;
		char msg[32];
		int n = snprintf(msg, sizeof(msg), "client %d", i);

		CHECK(0, fd_cnx_send(client[i], (unsigned char *)msg, n));
		for (j = 0; j < TEST_CONCURRENT; j++) {
			struct timespec ts;
			CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
			ts.tv_nsec += 100 * 1000 * 1000;
			if (ts.tv_nsec >= 1000000000) {
				ts.tv_sec++;
				ts.tv_nsec -= 1000000000;
			}
			if (server[j] && fd_cnx_receive(server[j], &ts, &buf, &len) == 0)
				break;
		}
		CHECK(1, j < TEST_CONCURRENT ? 1 : 0);
		CHECK((size_t)n, len);
		CHECK(0, memcmp(buf, msg, n));
		CHECK(0, fd_cnx_send(server[j], buf, len));
		free(buf);
		CHECK(0, tcu_receive(client[i], &buf, &len));
		CHECK((size_t)n, len);
		free(buf);
		tcu_destroy_bounded(server[j], "concurrent server destroy");
		server[j] = NULL;
		tcu_destroy_bounded(client[i], "concurrent client destroy");
	}
}

static void test_failed_init(struct cnxctx *listener)
{
	struct fd_list empty = FD_LIST_INITIALIZER(empty);
	struct cnxctx *server, *client;
	int i;

	LOG_N("[repeat] failed connection attempts");
	for (i = 0; i < 5; i++) {
		CHECK(1, fd_cnx_cli_connect_sctp(1, TEST_UNUSED_PORT, &tcu_endpoints, NULL) == NULL ? 1 : 0);
		CHECK(1, fd_cnx_cli_connect_sctp(1, tcu_port, &empty, NULL) == NULL ? 1 : 0);
	}

	LOG_N("[repeat] connections destroyed before their receivers were started");
	for (i = 0; i < 5; i++) {
		tcu_pair(listener, &server, &client);
		if (i & 1) {
			tcu_destroy_bounded(server, "unstarted server destroy");
			tcu_destroy_bounded(client, "unstarted client destroy");
		} else {
			tcu_destroy_bounded(client, "unstarted client destroy");
			tcu_destroy_bounded(server, "unstarted server destroy");
		}
	}

	LOG_N("[repeat] start_clear called twice");
	tcu_pair(listener, &server, &client);
	/* loop=0 (first message only, as for a CER): fd_cnx_start_clear accepts a second call */
	CHECK(0, fd_cnx_start_clear(server, 0));
#ifdef TCU_WHITEBOX
	{
		pthread_t reader = server->cc_usrsctp_cbctx->reader;
		CHECK(0, server->cc_transport.ops->start_clear(server, 0));
		CHECK(0, fd_cnx_start_clear(server, 0));
		CHECK(1, pthread_equal(reader, server->cc_usrsctp_cbctx->reader) ? 1 : 0);
	}
#endif
	CHECK(0, fd_cnx_start_clear(client, 1));
	echo(server, client);
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");
}

static void test_cycles_after_peer_loss(struct cnxctx *listener)
{
	struct cnxctx *server, *client;
	unsigned char *buf;
	size_t len;
	int i;

	LOG_N("[repeat] cycles ending with peer loss");
	for (i = 0; i < 10; i++) {
		tcu_pair_started(listener, &server, &client);
		CHECK(0, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
#ifdef TCU_WHITEBOX
		if (i & 1)
			tcu_abort(client);
#endif
		tcu_destroy_bounded(client, "client destroy");
		/* the message may or may not beat an abort, but the loss must be reported */
		while (tcu_receive(server, &buf, &len) == 0)
			free(buf);
		CHECK(1, fd_cnx_teststate(server, CC_STATUS_ERROR) ? 1 : 0);
		tcu_destroy_bounded(server, "server destroy");
	}
	tcu_pair_started(listener, &server, &client);
	echo(server, client);
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");
}

#endif /* DISABLE_SCTP */

int main(int argc, char *argv[])
{
#ifdef DISABLE_SCTP
	INIT_FD();
	PASSTEST();
#else
	struct cnxctx *listener;
	int fds;

	INIT_FD();
	tcu_setup(TEST_SCTP_PORT);
	listener = tcu_listen();
	fds = tcu_open_fds();

	test_sequential(listener);
	test_concurrent(listener);
	test_failed_init(listener);
	test_cycles_after_peer_loss(listener);

	CHECK(fds, tcu_open_fds());
#ifdef TCU_WHITEBOX
	CHECK(1, tcu_live_sockets());
#endif
	tcu_destroy_bounded(listener, "listener destroy");
#ifdef TCU_WHITEBOX
	CHECK(0, tcu_live_sockets());
#endif
	PASSTEST();
#endif
}
