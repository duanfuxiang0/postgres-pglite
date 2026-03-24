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
	pglite_statement stmt = NULL;
	pglite_result result = NULL;

	const char *params[] = {"10", "32"};

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "prepare") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(pglite_prepare(conn,
							 "sum_stmt",
							 "SELECT ($1::int + $2::int) AS sum;",
							 &stmt) == PGLITE_SUCCESS,
			  "prepare");

	tu_assert(pglite_execute_prepared(stmt, params, 2, &result) == PGLITE_SUCCESS,
			  "execute prepared");

	tu_assert(pglite_result_row_count(result) == 1, "row_count == 1");
	tu_assert(pglite_result_column_count(result) == 1, "col_count == 1");
	tu_assert(strcmp(pglite_result_column_name(result, 0), "sum") == 0, "col name sum");
	tu_assert(strcmp(pglite_value_text(result, 0, 0), "42") == 0, "sum == 42");

	pglite_destroy_result(&result);
	pglite_statement_close(&stmt);
	pglite_disconnect(&conn);
	pglite_close(&db);

	tu_rm_rf(prefix);
	return 0;
}
