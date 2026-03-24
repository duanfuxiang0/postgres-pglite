#include "test_util.h"

#include "pglite.h"

#include <string.h>

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn_old = NULL;
	pglite_connection conn_new = NULL;
	pglite_result r = NULL;
	char *err = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "genguard") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "open #1");
	tu_assert(pglite_connect(db, &conn_old) == PGLITE_SUCCESS, "connect old");
	tu_assert(pglite_query(conn_old, "SELECT 1;", &r) == PGLITE_SUCCESS, "old query before close");
	pglite_destroy_result(&r);

	pglite_close(&db);

	tu_assert(pglite_query_ex(conn_old, "SELECT 1;", &r, &err) == PGLITE_ERROR,
			  "old connection rejected after close");
	tu_assert(r == NULL, "no result on rejected old connection");
	if (err)
	{
		tu_assert(strstr(err, "READY") || strstr(err, "active") || strstr(err, "runtime"),
				  "error message indicates runtime/handle rejection");
		pglite_free_error(err);
		err = NULL;
	}

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "open #2");
	tu_assert(pglite_connect(db, &conn_new) == PGLITE_SUCCESS, "connect new");

	tu_assert(pglite_query_ex(conn_old, "SELECT 1;", &r, &err) == PGLITE_ERROR,
			  "old connection rejected after reopen");
	tu_assert(r == NULL, "no result on stale generation handle");
	if (err)
	{
		tu_assert(strstr(err, "active") || strstr(err, "runtime"),
				  "stale generation rejection message");
		pglite_free_error(err);
		err = NULL;
	}

	tu_assert(pglite_query(conn_new, "SELECT 1;", &r) == PGLITE_SUCCESS,
			  "new connection works");
	pglite_destroy_result(&r);

	pglite_disconnect(&conn_old);
	pglite_disconnect(&conn_new);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
