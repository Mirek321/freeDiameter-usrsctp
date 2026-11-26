/*********************************************************************************************************
* Scenario 2: destroying a connection while a receive callback is active (usrsctp only).                   *
*                                                                                                          *
* The receive callback is fd_usrsctp_handle_message(); the HOOK_DATA_RECEIVED hook it calls while holding  *
* a callback reference is used to keep it in flight at a known point.                                      *
*                                                                                                          *
*  - fd_cnx_destroy() from another thread while the reader thread is inside the callback: destroy waits,   *
*    new callbacks are refused once closing is set, destroy completes after the callback returns;          *
*  - several callbacks in flight while the callback context is freed: the free waits for all references,   *
*    callers arriving after closing are refused without touching the connection, nothing is delivered      *
*    after closing, and no deadlock occurs.                                                                *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT	3886
#define TEST_MESSAGE	"in-flight"
#define TEST_CALLBACKS	4

#ifdef TCU_WHITEBOX

static void *destroy_thr(void *arg)
{
	fd_cnx_destroy(arg);
	return NULL;
}

/* fd_cnx_destroy() races with the reader thread blocked inside the receive callback. */
static void test_destroy_during_reader_callback(struct cnxctx *listener)
{
	struct cnxctx *server, *client, *probe;
	struct fd_usrsctp_cbctx *ctx;
	struct timespec ts;
	pthread_t thr;
	int i;

	for (i = 0; i < 3; i++) {
		LOG_N("[destroy-cb] round %d: destroy while the reader is in the callback", i + 1);
		tcu_pair_started(listener, &server, &client);
		ctx = server->cc_usrsctp_cbctx;

		tcu_hook_reset();
		tcu_hook_set_blocking(1);
		CHECK(0, fd_cnx_send(client, (unsigned char *)TEST_MESSAGE, sizeof(TEST_MESSAGE)));
		tcu_hook_wait_entered(1);
		CHECK(1, tcu_callback_refs(ctx));

		CHECK(0, pthread_create(&thr, NULL, destroy_thr, server));
		tcu_wait_closing(ctx, &ctx->acceptable);

		/* Destruction has begun: it must still be waiting for the callback. */
		CHECK(EBUSY, pthread_tryjoin_np(thr, NULL));
		CHECK(1, tcu_callback_refs(ctx));
		probe = NULL;
		CHECK(0, fd_usrsctp_cbctx_acquire(ctx, &probe));
		CHECK(1, probe == NULL ? 1 : 0);
		/* A callback that starts now is refused and frees its data (checked by LSan). */
		CHECK(1, tcu_inject(ctx, TEST_MESSAGE, sizeof(TEST_MESSAGE), 0, 1, MSG_EOR));
		CHECK(1, tcu_callback_refs(ctx));

		tcu_hook_set_blocking(0);
		CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
		ts.tv_sec += TCU_BOUND_SECONDS;
		if (pthread_timedjoin_np(thr, NULL, &ts) == ETIMEDOUT)
			FAILTEST("fd_cnx_destroy did not return after the callback finished");
		tcu_hook_wait_idle();
		tcu_destroy_bounded(client, "client destroy");
	}
}

struct inject_arg {
	struct fd_usrsctp_cbctx *ctx;
	uint16_t ssn;
};

static void *inject_thr(void *arg)
{
	struct inject_arg *a = arg;
	tcu_inject(a->ctx, TEST_MESSAGE, sizeof(TEST_MESSAGE), 0, a->ssn, MSG_EOR);
	return NULL;
}

static void *cbctx_free_thr(void *arg)
{
	fd_usrsctp_cbctx_free(arg);
	return NULL;
}

/* Several callbacks in flight while the callback context is being freed. */
static void test_free_with_concurrent_callbacks(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;
	struct inject_arg args[TEST_CALLBACKS];
	pthread_t thr[TEST_CALLBACKS], freer;
	struct timespec ts;
	int i;

	LOG_N("[destroy-cb] %d concurrent callbacks while the callback context is freed", TEST_CALLBACKS);
	tcu_hook_reset();
	tcu_hook_set_blocking(1);
	for (i = 0; i < TEST_CALLBACKS; i++) {
		args[i].ctx = ctx;
		args[i].ssn = (uint16_t)i;	/* distinct messages, so no shared partial */
		CHECK(0, pthread_create(&thr[i], NULL, inject_thr, &args[i]));
	}
	tcu_hook_wait_entered(TEST_CALLBACKS);
	CHECK(TEST_CALLBACKS, tcu_callback_refs(ctx));

	CHECK(0, pthread_create(&freer, NULL, cbctx_free_thr, ctx));
	tcu_wait_closing(ctx, &ctx->idle);
	CHECK(EBUSY, pthread_tryjoin_np(freer, NULL));
	CHECK(TEST_CALLBACKS, tcu_callback_refs(ctx));

	/* Late callers: refused without a reference and without touching the connection. */
	for (i = 0; i < 3; i++)
		CHECK(1, tcu_inject(ctx, TEST_MESSAGE, sizeof(TEST_MESSAGE), 1, (uint16_t)i, MSG_EOR));
	CHECK(TEST_CALLBACKS, tcu_callback_refs(ctx));

	/* Release all held callbacks at once. */
	tcu_hook_set_blocking(0);
	for (i = 0; i < TEST_CALLBACKS; i++)
		CHECK(0, pthread_join(thr[i], NULL));
	CHECK(0, clock_gettime(CLOCK_REALTIME, &ts));
	ts.tv_sec += TCU_BOUND_SECONDS;
	if (pthread_timedjoin_np(freer, NULL, &ts) == ETIMEDOUT)
		FAILTEST("callback context free did not return after the callbacks finished");
	tcu_hook_wait_idle();

	/* The callbacks were already past the hook: nothing may be delivered once closing is set. */
	CHECK(0, tcu_fifo_count(conn));
	conn->cc_usrsctp_cbctx = NULL;
	tcu_fake_free(conn);
}

/* A callback that starts after closing was set is refused before it takes a reference. */
static void test_callback_after_closing(void)
{
	struct cnxctx *conn = tcu_fake_conn(0);
	struct fd_usrsctp_cbctx *ctx = conn->cc_usrsctp_cbctx;

	LOG_N("[destroy-cb] callback arriving right after closing is set");
	pthread_mutex_lock(&ctx->lock);
	ctx->closing = 1;
	pthread_mutex_unlock(&ctx->lock);
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE, sizeof(TEST_MESSAGE), 0, 0, MSG_EOR));
	CHECK(1, tcu_inject(ctx, TEST_MESSAGE, 4, 0, 0, 0));	/* a first fragment */
	CHECK(0, tcu_callback_refs(ctx));
	CHECK(0, tcu_fifo_count(conn));
	CHECK(1, ctx->partials == NULL ? 1 : 0);
	tcu_fake_free(conn);
}

#endif /* TCU_WHITEBOX */

int main(int argc, char *argv[])
{
#ifndef TCU_WHITEBOX
	/* Needs the usrsctp callback context; nothing to test with kernel SCTP. */
	INIT_FD();
	PASSTEST();
#else
	struct cnxctx *listener;

	INIT_FD();
	tcu_hook_install();
	test_callback_after_closing();
	test_free_with_concurrent_callbacks();

	tcu_setup(TEST_SCTP_PORT);
	listener = tcu_listen();
	test_destroy_during_reader_callback(listener);
	tcu_destroy_bounded(listener, "listener destroy");
	CHECK(0, tcu_live_sockets());
	PASSTEST();
#endif
}
