#include "test_util.h"

#include "pglite.h"

int
main(void)
{
	char prefix_a[PATH_MAX];
	char prefix_b[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_database db_second = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix_a, sizeof(prefix_a), "rfc0002-open-a") == 0,
			  "mkdtemp prefix a");
	tu_assert(tu_make_temp_prefix(prefix_b, sizeof(prefix_b), "rfc0002-open-b") == 0,
			  "mkdtemp prefix b");
	tu_assert(tu_prepare_prefix(prefix_a, dist_dir) == 0, "prepare prefix a");
	tu_assert(tu_prepare_prefix(prefix_b, dist_dir) == 0, "prepare prefix b");

	/*
	 * RFC 0002 AC #8 (host-survival side):
	 * open/bootstrap failure must not terminate the host process.
	 * Current native runtime is single-prefix per process, so opening a second,
	 * different prefix must fail at host boundary without killing process.
	 */
	tu_assert(pglite_open(prefix_a, &db) == PGLITE_SUCCESS, "open prefix a");
	pglite_close(&db);

	tu_assert(pglite_open(prefix_b, &db_second) == PGLITE_ERROR,
			  "open with different prefix returns PGLITE_ERROR");
	tu_assert(db_second == NULL, "open failure does not return live handle");

	return 0;
}
