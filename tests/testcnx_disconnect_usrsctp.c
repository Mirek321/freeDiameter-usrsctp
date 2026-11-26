/*********************************************************************************************************
* Scenario 1: connection interruption and unexpected peer disconnection.                                   *
*                                                                                                          *
*  - peer closes normally: the survivor gets ENOTCONN, is in error, and refuses to send;                   *
*  - peer closes with data in flight: queued messages are delivered first, then the error;                  *
*  - peer aborts (usrsctp): ABORT instead of SHUTDOWN is reported the same way;                             *
*  - shutdown / error notifications, repeated: at most one FDEVP_CNX_ERROR, no unknown events;              *
*  - transport close called several times before fd_cnx_destroy: released exactly once;                     *
*  - live usrsctp sockets and process fds return to their baseline.                                         *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT	3885
#define TEST_MESSAGE	"disconnect"

#ifndef DISABLE_SCTP

/* The survivor of a lost association: the error is reported, sending is refused. */
static void check_peer_lost(struct cnxctx *survivor)
{
	unsigned char *buf;
	size_t len;

	CHECK(ENOTCONN, tcu_receive(survivor, &buf, &len));
	CHECK(1, fd_cnx_teststate(survivor, CC_STATUS_ERROR) ? 1 : 0);
	CHECK(EINVAL, fd_cnx_send(survivor, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
}

static void test_peer_closes(struct cnxctx *listener)
{
	struct cnxctx *server, *client;

	LOG_N("[disconnect] peer closes normally");
	tcu_pair_started(listener, &server, &client);
	tcu_transfer(client, server, TEST_MESSAGE, sizeof(TEST_MESSAGE));
	tcu_destroy_bounded(client, "client destroy");
	check_peer_lost(server);
	tcu_destroy_bounded(server, "server destroy after peer close");

	LOG_N("[disconnect] server side closes, client survives");
	tcu_pair_started(listener, &server, &client);
	tcu_destroy_bounded(server, "server destroy");
	check_peer_lost(client);
	tcu_destroy_bounded(client, "client destroy after peer close");
}

static void test_peer_closes_with_data(struct cnxctx *listener)
{
	struct cnxctx *server, *client;
	unsigned char *buf;
	size_t len;
	int i;

	LOG_N("[disconnect] peer closes right after sending 3 messages");
	tcu_pair_started(listener, &server, &client);
	for (i = 0; i < 3; i++)
		CHECK(0, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
	tcu_destroy_bounded(client, "client destroy with data in flight");
	for (i = 0; i < 3; i++) {
		CHECK(0, tcu_receive(server, &buf, &len));
		CHECK(sizeof(TEST_MESSAGE), len);
		CHECK(0, memcmp(buf, TEST_MESSAGE, len));
		free(buf);
	}
	check_peer_lost(server);
	tcu_destroy_bounded(server, "server destroy");
}

#ifdef TCU_WHITEBOX
/* Close the transport several times (as error paths may), then destroy the object. usrsctp only:
 * the usrsctp close joins its reader, whereas the kernel receiver thread must be stopped by
 * fd_cnx_destroy() before the fd is closed (it would otherwise read a recycled fd). */
static void test_repeated_close(struct cnxctx *listener)
{
	struct cnxctx *server, *client;

	LOG_N("[disconnect] transport closed twice before fd_cnx_destroy");
	tcu_pair_started(listener, &server, &client);
	fd_cnx_transport_close(client);
	fd_cnx_transport_close(client);
	CHECK(0, fd_cnx_transport_valid(client));
	CHECK(EINVAL, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
	tcu_destroy_bounded(client, "destroy of a closed client");
	check_peer_lost(server);
	tcu_destroy_bounded(server, "server destroy");
}

static void test_peer_aborts(struct cnxctx *listener)
{
	struct cnxctx *server, *client;

	LOG_N("[disconnect] peer aborts the association");
	tcu_pair_started(listener, &server, &client);
	tcu_transfer(client, server, TEST_MESSAGE, sizeof(TEST_MESSAGE));
	tcu_abort(client);
	check_peer_lost(server);
	check_peer_lost(client);
	tcu_destroy_bounded(server, "server destroy after abort");
	tcu_destroy_bounded(client, "client destroy after abort");
}

/* Notifications handed to the receive callback, several times each. */
static void test_notifications(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	int i;

	LOG_N("[disconnect] repeated shutdown notifications are not delivered as events");
	for (i = 0; i < 3; i++)
		tcu_inject_notification(ctx, SCTP_SHUTDOWN_EVENT);
	CHECK(0, tcu_fifo_count(conn));
	CHECK(0, fd_cnx_teststate(conn, CC_STATUS_ERROR) ? 1 : 0);

	LOG_N("[disconnect] address change notifications are reported");
	tcu_inject_notification(ctx, SCTP_PEER_ADDR_CHANGE);
	tcu_expect_event(conn, FDEVP_CNX_EP_CHANGE, NULL, 0);

	LOG_N("[disconnect] repeated error notifications signal one error");
	tcu_inject_notification(ctx, SCTP_REMOTE_ERROR);
	tcu_inject_notification(ctx, SCTP_SEND_FAILED_EVENT);
	tcu_inject_notification(ctx, SCTP_REMOTE_ERROR);
	CHECK(1, fd_cnx_teststate(conn, CC_STATUS_ERROR) ? 1 : 0);
	CHECK(1, fd_cnx_teststate(conn, CC_STATUS_SIGNALED) ? 1 : 0);
	tcu_expect_event(conn, FDEVP_CNX_ERROR, NULL, 0);

	LOG_N("[disconnect] no data is delivered once the connection is in error");
	tcu_inject(ctx, TEST_MESSAGE, sizeof(TEST_MESSAGE), 0, 0, MSG_EOR);
	CHECK(0, tcu_fifo_count(conn));
	CHECK(0, tcu_callback_refs(ctx));

	tcu_fake_free(conn);
}
#endif /* TCU_WHITEBOX */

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
#ifdef TCU_WHITEBOX
	CHECK(1, tcu_live_sockets());
#endif

	test_peer_closes(listener);
	test_peer_closes_with_data(listener);
#ifdef TCU_WHITEBOX
	test_repeated_close(listener);
	test_peer_aborts(listener);
	test_notifications();
	CHECK(1, tcu_live_sockets());
#endif
	CHECK(fds, tcu_open_fds());

	tcu_destroy_bounded(listener, "listener destroy");
#ifdef TCU_WHITEBOX
	CHECK(0, tcu_live_sockets());
#endif
	PASSTEST();
#endif
}
