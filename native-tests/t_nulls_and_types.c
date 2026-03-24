#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "pglite.h"

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	pglite_result r = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "nulls") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(pglite_query(conn,
						   "SELECT NULL::int AS a, 123::int AS b, 1.5::float8 AS c;",
						   &r) == PGLITE_SUCCESS,
			  "select");

	tu_assert(pglite_result_row_count(r) == 1, "one row");
	tu_assert(pglite_result_column_count(r) == 3, "three cols");
	tu_assert(strcmp(pglite_result_column_name(r, 0), "a") == 0, "col a");
	tu_assert(strcmp(pglite_result_column_name(r, 1), "b") == 0, "col b");
	tu_assert(strcmp(pglite_result_column_name(r, 2), "c") == 0, "col c");

	tu_assert(pglite_value_is_null(r, 0, 0) == true, "a is null");
	tu_assert(pglite_value_text(r, 0, 0) == NULL, "a text is null");

	tu_assert(pglite_value_is_null(r, 1, 0) == false, "b not null");
	tu_assert(strcmp(pglite_value_text(r, 1, 0), "123") == 0, "b text");
	tu_assert(pglite_value_int32(r, 1, 0) == 123, "b int32");

	tu_assert(pglite_value_is_null(r, 2, 0) == false, "c not null");
	tu_assert(pglite_value_double(r, 2, 0) > 1.4 && pglite_value_double(r, 2, 0) < 1.6,
			  "c double approx");

	pglite_destroy_result(&r);
	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}

