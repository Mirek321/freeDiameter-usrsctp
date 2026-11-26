/*********************************************************************************************************
* Error handling of the send, accept and close operations.                                                 *
*                                                                                                          *
* Already covered elsewhere (not repeated): invalid send parameters and send after peer loss               *
* (testcnx_invalid_input_usrsctp), repeated close and close after peer loss (testcnx_disconnect_usrsctp),  *
* close with callbacks active (testcnx_destroy_callback_usrsctp), cleanup after failed connect             *
* (testcnx_repeat_usrsctp), invalid stream IDs (testcnx_streams_usrsctp).                                  *
*                                                                                                          *
* Send:   on a closed socket; on an aborted association (usrsctp_sendv fails) -> error propagated,          *
*         connection marked in error, never healthy again.                                                 *
* Accept: NULL listener; listener already closed; listener closed from another thread while an accept     *
*         waits (must return NULL, no use-after-free); accept thread cancelled as server.c does;           *
*         callback context of accepted sockets initialized and distinct from the listener's.               *
* Close:  NULL / socket-less context; listening socket; live-socket count exact after all of the above.   *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT	3891
#define TEST_MESSAGE	"send-accept-close"

#ifndef DISABLE_SCTP

struct accept_arg {
	struct cnxctx *listener;
	struct cnxctx *result;
	int started;
	pthread_mutex_t lock;
	pthread_cond_t cond;
};

static void *accept_thr(void *arg)
{
	struct accept_arg *a = arg;

	pthread_mutex_lock(&a->lock);
	a->started = 1;
	pthread_cond_broadcast(&a->cond);
	pthread_mutex_unlock(&a->lock);
	a->result = fd_cnx_serv_accept(a->listener);
	return NULL;
}

static void start_accept(struct accept_arg *a, struct cnxctx *listener, pthread_t *thr)
{
	memset(a, 0, sizeof(*a));
	a->listener = listener;
	pthread_mutex_init(&a->lock, NULL);
	pthread_cond_init(&a->cond, NULL);
	CHECK(0, pthread_create(thr, NULL, accept_thr, a));
	pthread_mutex_lock(&a->lock);
	while (!a->started)
		pthread_cond_wait(&a->cond, &a->lock);
	pthread_mutex_unlock(&a->lock);
}

#ifdef TCU_WHITEBOX
/* Wait (bounded) until the accept thread is parked inside fd_usrsctp_accept_wait. */
static void wait_accept_parked(struct cnxctx *listener)
{
	struct timespec pause = { 0, 1000 * 1000 };
	int waited = 0;

	while (tcu_callback_refs(listener->cc_usrsctp_cbctx) == 0 && waited++ < TCU_BOUND_SECONDS * 1000)
		nanosleep(&pause, NULL);
	CHECK(1, tcu_callback_refs(listener->cc_usrsctp_cbctx));
}

static void close_listener_cb(void *arg)
{
	fd_cnx_transport_close(arg);
}
#endif

static void test_accept(void)
{
	struct cnxctx *listener, *server, *client;
	struct accept_arg a;
	pthread_t thr;

	LOG_N("[sac] accept with a NULL listener");
	CHECK(1, fd_cnx_serv_accept(NULL) == NULL ? 1 : 0);

	LOG_N("[sac] accepted socket: callback context initialized and its own");
	listener = tcu_listen();
	tcu_pair(listener, &server, &client);
#ifdef TCU_WHITEBOX
	{
		struct fd_usrsctp_cbctx *ctx = server->cc_usrsctp_cbctx;
		CHECK(1, ctx != NULL ? 1 : 0);
		CHECK(1, ctx->conn == server ? 1 : 0);
		CHECK(0, ctx->closing);
		CHECK(0, ctx->callback_refs);
		CHECK(0, ctx->reader_started);
		CHECK(1, ctx->partials == NULL && ctx->data_head == NULL ? 1 : 0);
		CHECK(1, ctx != listener->cc_usrsctp_cbctx ? 1 : 0);
		CHECK(1, ctx != client->cc_usrsctp_cbctx ? 1 : 0);
		CHECK(1, server->cc_transport.endpoint.usrsctp != listener->cc_transport.endpoint.usrsctp ? 1 : 0);
	}
#endif
	CHECK(0, fd_cnx_start_clear(server, 1));
	CHECK(0, fd_cnx_start_clear(client, 1));
	tcu_transfer(client, server, TEST_MESSAGE, sizeof(TEST_MESSAGE));
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");

#ifdef TCU_WHITEBOX
	LOG_N("[sac] listener closed from another thread while an accept waits");
	start_accept(&a, listener, &thr);
	wait_accept_parked(listener);
	tcu_run_bounded(close_listener_cb, listener, "listener close with pending accept");
	CHECK(0, pthread_join(thr, NULL));
	CHECK(1, a.result == NULL ? 1 : 0);
	CHECK(0, fd_cnx_transport_valid(listener));

	LOG_N("[sac] accept on a closed listener");
	CHECK(1, fd_cnx_serv_accept(listener) == NULL ? 1 : 0);
	tcu_destroy_bounded(listener, "closed listener destroy");
	CHECK(0, tcu_live_sockets());
#else
	tcu_destroy_bounded(listener, "listener destroy");
#endif

	LOG_N("[sac] accept thread cancelled (server shutdown), then listener destroyed");
	listener = tcu_listen();
	start_accept(&a, listener, &thr);
#ifdef TCU_WHITEBOX
	wait_accept_parked(listener);
#endif
	CHECK(0, pthread_cancel(thr));
	CHECK(0, pthread_join(thr, NULL));
#ifdef TCU_WHITEBOX
	CHECK(0, tcu_callback_refs(listener->cc_usrsctp_cbctx));
#endif
	/* the listener still works after a cancelled accept */
	tcu_pair(listener, &server, &client);
	tcu_destroy_bounded(client, "client destroy");
	tcu_destroy_bounded(server, "server destroy");
	tcu_destroy_bounded(listener, "listener destroy after cancelled accept");
}

static void test_send_errors(struct cnxctx *listener)
{
	struct cnxctx *server, *client;
	unsigned char *buf;
	size_t len;
	int ret;

	LOG_N("[sac] send on an aborted association");
	tcu_pair_started(listener, &server, &client);
	tcu_transfer(client, server, TEST_MESSAGE, sizeof(TEST_MESSAGE));
#ifdef TCU_WHITEBOX
	tcu_abort(server);
#else
	tcu_destroy_bounded(server, "server destroy");
	server = NULL;
#endif
	/* the send fails (usrsctp_sendv error) or the loss was already noticed: never success twice */
	ret = fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE));
	if (ret == 0)
		ret = fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE));
	LOG_N("[sac] send after abort returned %d", ret);
	CHECK(ENOTCONN, tcu_receive(client, &buf, &len));
	CHECK(1, fd_cnx_teststate(client, CC_STATUS_ERROR) ? 1 : 0);
	CHECK(EINVAL, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
	tcu_destroy_bounded(client, "client destroy");
	if (server)
		tcu_destroy_bounded(server, "server destroy");

#ifdef TCU_WHITEBOX
	LOG_N("[sac] send on a closed socket");
	tcu_pair_started(listener, &server, &client);
	fd_cnx_transport_close(client);
	errno = 0;
	CHECK(-1, client->cc_transport.ops->send(client, 0, TEST_MESSAGE, 4, 0));
	CHECK(EBADF, errno);
	CHECK(EINVAL, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
	tcu_destroy_bounded(client, "closed client destroy");
	tcu_destroy_bounded(server, "server destroy");
#endif
}

#ifdef TCU_WHITEBOX
static void test_close_variants(void)
{
	struct cnxctx none;

	LOG_N("[sac] close of NULL and of a context without socket");
	fd_usrsctp_ops.close(NULL);
	memset(&none, 0, sizeof(none));
	none.cc_transport.type = FD_CNX_TRANSPORT_USRSCTP;
	fd_usrsctp_ops.close(&none);
	fd_usrsctp_ops.close(&none);
	fd_cnx_destroy(NULL);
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
	tcu_setup(TEST_SCTP_PORT);
	test_accept();
	listener = tcu_listen();
	test_send_errors(listener);
	tcu_destroy_bounded(listener, "listener destroy");
#ifdef TCU_WHITEBOX
	test_close_variants();
	CHECK(0, tcu_live_sockets());
#endif
	PASSTEST();
#endif
}
