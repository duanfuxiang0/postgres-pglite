#include "test_util.h"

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
	pglite_statement stmt = NULL;
	char *err = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "contract-copy") == 0,
			  "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	/*
	 * RFC 0007:
	 * dedicated copy ABI 落地前，COPY TO/FROM STDOUT/STDIN 必须显式 unsupported。
	 */
	tu_assert(pglite_query_ex(conn, "COPY (SELECT 1) TO STDOUT;", &result, &err) == PGLITE_ERROR,
			  "query_ex COPY TO STDOUT should be unsupported");
	tu_assert(result == NULL, "query_ex COPY returns no result");
	tu_assert(err != NULL && strstr(err, "COPY is not supported") != NULL,
			  "query_ex COPY unsupported message");
	if (err)
	{
		pglite_free_error(err);
		err = NULL;
	}

	tu_assert(pglite_exec(conn, "COPY (SELECT 1) TO STDOUT;", NULL, NULL, &err) == PGLITE_ERROR,
			  "exec COPY TO STDOUT should be unsupported");
	tu_assert(err != NULL && strstr(err, "COPY is not supported") != NULL,
			  "exec COPY unsupported message");
	if (err)
	{
		pglite_free_error(err);
		err = NULL;
	}

	tu_assert(pglite_prepare(conn, "copy_stmt", "COPY (SELECT 1) TO STDOUT;", &stmt) == PGLITE_ERROR,
			  "prepare COPY should be unsupported");
	tu_assert(stmt == NULL, "prepare COPY does not return statement");

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
