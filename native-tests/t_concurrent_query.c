#include "test_util.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "pglite.h"

typedef struct ConcurrentState
{
	pglite_connection conn;
	pthread_mutex_t mutex;
	pthread_cond_t cond;
	int callback_entered;

	pglite_state thread_a_state;
	pglite_state thread_b_state;
	int saw_expected_b_error;
} ConcurrentState;

static int
hold_on_first_row(void *user_data,
				  int32_t column_count,
				  const char *const *column_values,
				  const char *const *column_names)
{
	ConcurrentState *st = (ConcurrentState *) user_data;

	(void) column_count;
	(void) column_values;
	(void) column_names;

	pthread_mutex_lock(&st->mutex);
	if (!st->callback_entered)
	{
		st->callback_entered = 1;
		pthread_cond_broadcast(&st->cond);
	}
	pthread_mutex_unlock(&st->mutex);

	/* Keep operation A in-flight long enough for operation B to race in. */
	usleep(250000);
	return 0;
}

static void *
thread_a_exec(void *arg)
{
	ConcurrentState *st = (ConcurrentState *) arg;
	char *err = NULL;

	st->thread_a_state = pglite_exec(
		st->conn,
		"SELECT generate_series(1, 8);",
		hold_on_first_row,
		st,
		&err);

	if (err)
		pglite_free_error(err);

	return NULL;
}

static void *
thread_b_query(void *arg)
{
	ConcurrentState *st = (ConcurrentState *) arg;
	pglite_result result = NULL;
	char *err = NULL;

	pthread_mutex_lock(&st->mutex);
	while (!st->callback_entered)
		pthread_cond_wait(&st->cond, &st->mutex);
	pthread_mutex_unlock(&st->mutex);

	st->thread_b_state = pglite_query_ex(st->conn, "SELECT 42;", &result, &err);

	if (st->thread_b_state == PGLITE_ERROR &&
		err != NULL &&
		strstr(err, "already in progress") != NULL)
		st->saw_expected_b_error = 1;

	if (result)
		pglite_destroy_result(&result);
	if (err)
		pglite_free_error(err);

	return NULL;
}

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	pthread_t ta;
	pthread_t tb;
	ConcurrentState st = {0};

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "concurrent") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	st.conn = conn;
	tu_assert(pthread_mutex_init(&st.mutex, NULL) == 0, "pthread_mutex_init");
	tu_assert(pthread_cond_init(&st.cond, NULL) == 0, "pthread_cond_init");

	tu_assert(pthread_create(&ta, NULL, thread_a_exec, &st) == 0, "pthread_create A");
	tu_assert(pthread_create(&tb, NULL, thread_b_query, &st) == 0, "pthread_create B");
	tu_assert(pthread_join(ta, NULL) == 0, "pthread_join A");
	tu_assert(pthread_join(tb, NULL) == 0, "pthread_join B");

	tu_assert(st.thread_a_state == PGLITE_SUCCESS, "thread A exec succeeds");
	tu_assert(st.thread_b_state == PGLITE_ERROR, "thread B concurrent query rejected");
	tu_assert(st.saw_expected_b_error == 1, "thread B rejected by in-flight boundary gate");

	pthread_cond_destroy(&st.cond);
	pthread_mutex_destroy(&st.mutex);

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
