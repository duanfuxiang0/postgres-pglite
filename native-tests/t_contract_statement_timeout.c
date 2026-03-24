#include "test_util.h"

#include "pglite.h"

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	pglite_result result = NULL;
	char *err = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "contract-stmt-timeout") == 0,
			  "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	/*
	 * RFC 0005:
	 * statement_timeout 必须真实生效并把长查询打断为 OPERATION_ERROR。
	 */
	tu_assert(
		pglite_query_ex(conn,
						"SET statement_timeout='50ms'; SELECT pg_sleep(0.2);",
						&result,
						&err) == PGLITE_ERROR,
		"statement_timeout should cancel long query");
	tu_assert(result == NULL, "no result on timeout error");
	if (err)
	{
		pglite_free_error(err);
		err = NULL;
	}

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
