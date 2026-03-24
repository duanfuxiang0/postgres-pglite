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
	pglite_result result = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "smoke") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(pglite_exec(conn,
						  "DROP TABLE IF EXISTS t_smoke;"
						  "CREATE TABLE t_smoke (id INT, name TEXT);"
						  "INSERT INTO t_smoke VALUES (1, 'Alice'), (2, 'Bob');",
						  NULL, NULL, NULL) == PGLITE_SUCCESS,
			  "setup table");

	tu_assert(pglite_query(conn,
						   "SELECT id, name FROM t_smoke ORDER BY id;",
						   &result) == PGLITE_SUCCESS,
			  "select");

	tu_assert(pglite_result_row_count(result) == 2, "row_count == 2");
	tu_assert(pglite_result_column_count(result) == 2, "col_count == 2");
	tu_assert(strcmp(pglite_result_column_name(result, 0), "id") == 0, "col0 name id");
	tu_assert(strcmp(pglite_result_column_name(result, 1), "name") == 0, "col1 name name");

	tu_assert(strcmp(pglite_value_text(result, 0, 0), "1") == 0, "row0 id");
	tu_assert(strcmp(pglite_value_text(result, 1, 0), "Alice") == 0, "row0 name");
	tu_assert(strcmp(pglite_value_text(result, 0, 1), "2") == 0, "row1 id");
	tu_assert(strcmp(pglite_value_text(result, 1, 1), "Bob") == 0, "row1 name");

	pglite_destroy_result(&result);
	pglite_disconnect(&conn);
	pglite_close(&db);

	tu_rm_rf(prefix);
	return 0;
}
