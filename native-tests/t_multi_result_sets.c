#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "pglite.h"

typedef struct ExecState
{
	int row_index;
} ExecState;

static int
row_cb(void *user_data, int32_t ncols,
	   const char *const *values,
	   const char *const *names)
{
	ExecState *st = (ExecState *) user_data;

	if (st->row_index == 0)
	{
		tu_assert(ncols == 1, "stmt1 ncols == 1");
		tu_assert(names && names[0] && strcmp(names[0], "a") == 0, "stmt1 col a");
		tu_assert(values && values[0] && strcmp(values[0], "1") == 0, "stmt1 val 1");
	}
	else if (st->row_index == 1)
	{
		tu_assert(ncols == 2, "stmt2 ncols == 2");
		tu_assert(names && names[0] && strcmp(names[0], "b") == 0, "stmt2 col b");
		tu_assert(names && names[1] && strcmp(names[1], "c") == 0, "stmt2 col c");
		tu_assert(values && values[0] && strcmp(values[0], "2") == 0, "stmt2 val b");
		tu_assert(values && values[1] && strcmp(values[1], "3") == 0, "stmt2 val c");
	}
	else if (st->row_index == 2)
	{
		tu_assert(ncols == 1, "stmt3 ncols == 1");
		tu_assert(names && names[0] && strcmp(names[0], "d") == 0, "stmt3 col d");
		tu_assert(values && values[0] && strcmp(values[0], "4") == 0, "stmt3 val 4");
	}
	else
	{
		tu_die("unexpected extra row callback");
	}

	st->row_index++;
	return 0;
}

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	ExecState st = {.row_index = 0};
	char *err = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "multi") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(pglite_exec(conn,
						  "SELECT 1 AS a; "
						  "SELECT 2 AS b, 3 AS c; "
						  "SELECT 4 AS d;",
						  row_cb, &st, &err) == PGLITE_SUCCESS,
			  err ? err : "pglite_exec multi result sets");
	if (err)
		pglite_free_error(err);

	tu_assert(st.row_index == 3, "expected 3 row callbacks");

	pglite_disconnect(&conn);
	pglite_close(&db);

	tu_rm_rf(prefix);
	return 0;
}
