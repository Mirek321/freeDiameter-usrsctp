/*********************************************************************************************************
* Several concurrent SCTP associations on one listener.                                                     *
*                                                                                                          *
* Already covered (not repeated): concurrent connects with distinct callback contexts and sequential      *
* create/close cycles (testcnx_repeat_usrsctp).                                                            *
*                                                                                                          *
*  - traffic on all associations at once, both directions, over several streams: every message reaches    *
*    the peer of its own association, none is lost or duplicated;                                          *
*  - one association disconnected while the others carry traffic: the others complete normally;          *
*  - one association aborted (error) while the others keep working;                                        *
*  - all remaining contexts destroyed concurrently from separate threads;                                  *
*  - repeated rounds of the above; sockets and fds back to baseline.                                       *
*********************************************************************************************************/

#include "testcnx_usrsctp.h"

#define TEST_SCTP_PORT	3893
#define TEST_ASSOC	4
#define TEST_MSGS	40
#define TEST_ROUNDS	3

#ifndef DISABLE_SCTP

struct assoc {
	int id;
	struct cnxctx *server, *client;
};

struct flow {
	struct cnxctx *from, *to;
	int id;			/* association id carried in every payload */
	int dir;		/* 0 client->server, 1 server->client */
	pthread_barrier_t *start;
	int failed;
};

static void *send_thr(void *arg)
{
	struct flow *f = arg;
	char msg[64];
	int i;

	pthread_barrier_wait(f->start);
	for (i = 0; i < TEST_MSGS; i++) {
		int n = snprintf(msg, sizeof(msg), "assoc=%d dir=%d seq=%d", f->id, f->dir, i);
		if (fd_cnx_send(f->from, (unsigned char *)msg, n)) {
			f->failed = 1;
			break;
		}
	}
	return NULL;
}

static void *recv_thr(void *arg)
{
	struct flow *f = arg;
	char seen[TEST_MSGS] = { 0 };
	int i;

	pthread_barrier_wait(f->start);
	for (i = 0; i < TEST_MSGS; i++) {
		unsigned char *buf;
		size_t len;
		int id, dir, seq;
		char text[64];

		if (tcu_receive(f->to, &buf, &len)) {
			f->failed = 1;
			return NULL;
		}
		len = len < sizeof(text) - 1 ? len : sizeof(text) - 1;
		memcpy(text, buf, len);
		text[len] = 0;
		free(buf);
		/* a message of another association, another direction, or a duplicate is an error */
		if (sscanf(text, "assoc=%d dir=%d seq=%d", &id, &dir, &seq) != 3 || id != f->id ||
		    dir != f->dir || seq < 0 || seq >= TEST_MSGS || seen[seq]++) {
			LOG_E("[assoc] association %d received unexpected '%s'", f->id, text);
			f->failed = 1;
			return NULL;
		}
	}
	return NULL;
}

/* Run both directions of every listed association at the same time. */
static void run_traffic(struct assoc **list, int n)
{
	struct flow flows[TEST_ASSOC * 2];
	pthread_t thr[TEST_ASSOC * 4];
	pthread_barrier_t start;
	int i, t = 0;

	CHECK(0, pthread_barrier_init(&start, NULL, n * 4));
	for (i = 0; i < n; i++) {
		struct flow *up = &flows[2 * i], *down = &flows[2 * i + 1];
		*up = (struct flow){ list[i]->client, list[i]->server, list[i]->id, 0, &start, 0 };
		*down = (struct flow){ list[i]->server, list[i]->client, list[i]->id, 1, &start, 0 };
		CHECK(0, pthread_create(&thr[t++], NULL, send_thr, up));
		CHECK(0, pthread_create(&thr[t++], NULL, recv_thr, up));
		CHECK(0, pthread_create(&thr[t++], NULL, send_thr, down));
		CHECK(0, pthread_create(&thr[t++], NULL, recv_thr, down));
	}
	for (i = 0; i < t; i++)
		CHECK(0, pthread_join(thr[i], NULL));
	pthread_barrier_destroy(&start);
	for (i = 0; i < 2 * n; i++)
		if (flows[i].failed)
			FAILTEST("traffic failed on association %d, direction %d", flows[i].id, flows[i].dir);
}

static void open_assocs(struct cnxctx *listener, struct assoc *a)
{
	int i;

	for (i = 0; i < TEST_ASSOC; i++) {
		a[i].id = i;
		tcu_pair_started(listener, &a[i].server, &a[i].client);
		/* spread messages over all streams of the association */
		CHECK(0, fd_cnx_unordered_delivery(a[i].server, 1));
		CHECK(0, fd_cnx_unordered_delivery(a[i].client, 1));
	}
#ifdef TCU_WHITEBOX
	for (i = 0; i < TEST_ASSOC; i++) {
		int j;
		CHECK(1, a[i].server->cc_usrsctp_cbctx->conn == a[i].server ? 1 : 0);
		for (j = 0; j < TEST_ASSOC; j++)
			if (i != j)
				CHECK(1, a[i].server->cc_usrsctp_cbctx != a[j].server->cc_usrsctp_cbctx ? 1 : 0);
	}
#endif
}

struct disconnect_arg {
	struct assoc *victim;
	pthread_barrier_t *start;
};

static void *disconnect_thr(void *arg)
{
	struct disconnect_arg *d = arg;
	pthread_barrier_wait(d->start);
	fd_cnx_destroy(d->victim->client);
	d->victim->client = NULL;
	return NULL;
}

static void check_lost(struct cnxctx *survivor)
{
	unsigned char *buf;
	size_t len;
	int ret;

	while ((ret = tcu_receive(survivor, &buf, &len)) == 0)
		free(buf);
	CHECK(ENOTCONN, ret);
}

static void *destroy_thr(void *arg)
{
	fd_cnx_destroy(arg);
	return NULL;
}

static void destroy_concurrently(struct cnxctx **list, int n)
{
	pthread_t thr[TEST_ASSOC * 2];
	int i;

	for (i = 0; i < n; i++)
		CHECK(0, pthread_create(&thr[i], NULL, destroy_thr, list[i]));
	for (i = 0; i < n; i++)
		CHECK(0, pthread_join(thr[i], NULL));
}

static void destroy_all_cb(void *arg)
{
	struct assoc *a = arg;
	struct cnxctx *list[TEST_ASSOC * 2];
	int i, n = 0;

	for (i = 0; i < TEST_ASSOC; i++) {
		if (a[i].server)
			list[n++] = a[i].server;
		if (a[i].client)
			list[n++] = a[i].client;
	}
	destroy_concurrently(list, n);
}

static void round_trip(struct cnxctx *listener, int round)
{
	struct assoc a[TEST_ASSOC];
	struct assoc *active[TEST_ASSOC];
	struct disconnect_arg d;
	pthread_barrier_t start;
	pthread_t thr;
	int i;

	LOG_N("[assoc] round %d: %d associations, traffic on all at once", round, TEST_ASSOC);
	open_assocs(listener, a);
	for (i = 0; i < TEST_ASSOC; i++)
		active[i] = &a[i];
	run_traffic(active, TEST_ASSOC);

	LOG_N("[assoc] round %d: association 0 disconnects while the others carry traffic", round);
	CHECK(0, pthread_barrier_init(&start, NULL, 2));
	d.victim = &a[0];
	d.start = &start;
	CHECK(0, pthread_create(&thr, NULL, disconnect_thr, &d));
	pthread_barrier_wait(&start);
	run_traffic(active + 1, TEST_ASSOC - 1);
	CHECK(0, pthread_join(thr, NULL));
	pthread_barrier_destroy(&start);
	check_lost(a[0].server);

#ifdef TCU_WHITEBOX
	LOG_N("[assoc] round %d: association 1 is aborted, the others keep working", round);
	tcu_abort(a[1].client);
	check_lost(a[1].server);
	run_traffic(active + 2, TEST_ASSOC - 2);
#endif

	LOG_N("[assoc] round %d: all contexts destroyed concurrently", round);
	tcu_run_bounded(destroy_all_cb, a, "concurrent destroy");
}

#endif /* DISABLE_SCTP */

int main(int argc, char *argv[])
{
#ifdef DISABLE_SCTP
	INIT_FD();
	PASSTEST();
#else
	struct cnxctx *listener;
	int fds, round;

	INIT_FD();
	tcu_setup(TEST_SCTP_PORT);
	listener = tcu_listen();
	fds = tcu_open_fds();
	for (round = 1; round <= TEST_ROUNDS; round++)
		round_trip(listener, round);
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
