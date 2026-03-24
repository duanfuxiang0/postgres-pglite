#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "pglite.h"

typedef struct AbortState
{
	int called;
} AbortState;

static int
abort_after_first_row(void *user_data, int32_t column_count,
					  const char *const *column_values,
					  const char *const *column_names)
{
	(void) column_count;
	(void) column_values;
	(void) column_names;

	AbortState *st = (AbortState *) user_data;
	st->called++;
	return 1; /* request abort */
}

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	char *err = NULL;
	AbortState st = {0};

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "cbabort") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(pglite_exec(conn,
						  "SELECT 1 AS n UNION ALL SELECT 2 AS n;",
						  abort_after_first_row, &st, &err) == PGLITE_ERROR,
			  "exec should fail after callback abort");
	tu_assert(st.called == 1, "callback called once");
	tu_assert(err != NULL && *err, "out_error set");
	tu_assert(strstr(err, "callback") != NULL || strstr(err, "abort") != NULL,
			  "out_error mentions callback abort");
	pglite_free_error(err);

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}

