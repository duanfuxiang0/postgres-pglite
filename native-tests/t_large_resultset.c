#include "test_util.h"

#include <stdint.h>
#include <stdio.h>

#include "pglite.h"

typedef struct LargeState
{
	int64_t rows;
} LargeState;

static int
count_cb(void *user_data, int32_t ncols,
		 const char *const *values,
		 const char *const *names)
{
	LargeState *st = (LargeState *) user_data;
	(void) ncols;
	(void) values;
	(void) names;
	st->rows++;
	return 0;
}

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	LargeState st = {.rows = 0};
	char *err = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "large") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	/* Stream a larger result set through the exec callback (does not materialize full result). */
	tu_assert(pglite_exec(conn,
						  "SELECT generate_series(1, 50000) AS n;",
						  count_cb, &st, &err) == PGLITE_SUCCESS,
			  err ? err : "pglite_exec large resultset");
	if (err)
		pglite_free_error(err);

	tu_assert(st.rows == 50000, "expected 50000 callback rows");

	pglite_disconnect(&conn);
	pglite_close(&db);

	tu_rm_rf(prefix);
	return 0;
}
