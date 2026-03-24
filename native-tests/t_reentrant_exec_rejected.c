#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "pglite.h"

typedef struct ReenterState
{
	pglite_connection conn;
	int saw_row;
	int inner_failed;
} ReenterState;

static int
reenter_on_first_row(void *user_data,
					 int32_t column_count,
					 const char *const *column_values,
					 const char *const *column_names)
{
	(void) column_count;
	(void) column_values;
	(void) column_names;

	ReenterState *st = (ReenterState *) user_data;

	if (st->saw_row == 0)
	{
		char *err = NULL;
		st->saw_row = 1;

		/*
		 * Inner pglite_exec would try to install another protocol hook while
		 * the outer hook is still active. This must be rejected (P2-1).
		 */
		if (pglite_exec(st->conn, "SELECT 1;", NULL, NULL, &err) == PGLITE_ERROR)
			st->inner_failed = 1;
		if (err)
			pglite_free_error(err);
	}

	return 0;
}

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	ReenterState st = {0};

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "reenter") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	st.conn = conn;

	tu_assert(pglite_exec(conn,
						  "SELECT 1 AS n UNION ALL SELECT 2 AS n;",
						  reenter_on_first_row, &st, NULL) == PGLITE_SUCCESS,
			  "outer exec succeeds");
	tu_assert(st.saw_row == 1, "saw at least one row");
	tu_assert(st.inner_failed == 1, "inner exec rejected while hook active");

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}

