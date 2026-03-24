#include "test_util.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "pglite.h"

static int
read_file_text(const char *path, char *buf, size_t buf_len)
{
	FILE *fp;
	size_t nread;

	if (!path || !*path || !buf || buf_len == 0)
		return -1;

	fp = fopen(path, "r");
	if (!fp)
		return -1;

	nread = fread(buf, 1, buf_len - 1, fp);
	if (ferror(fp))
	{
		fclose(fp);
		return -1;
	}
	buf[nread] = '\0';
	fclose(fp);
	return 0;
}

int
main(void)
{
	char prefix[PATH_MAX];
	char boot_expected[128];
	char single_expected[128];
	char boot_actual[256];
	char single_actual[256];
	const char *dist_dir = tu_dist_dir();
	const char *legacy_boot = "/tmp/initdb.boot.txt";
	const char *legacy_single = "/tmp/initdb.single.txt";
	pglite_database db = NULL;
	pglite_connection conn = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "pipe-sec") == 0,
			  "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	snprintf(boot_expected, sizeof(boot_expected),
			 "boot-sentinel-%ld\n", (long) getpid());
	snprintf(single_expected, sizeof(single_expected),
			 "single-sentinel-%ld\n", (long) getpid());

	tu_assert(tu_write_file(legacy_boot, boot_expected) == 0, "write boot sentinel");
	tu_assert(tu_write_file(legacy_single, single_expected) == 0,
			  "write single sentinel");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(read_file_text(legacy_boot, boot_actual, sizeof(boot_actual)) == 0,
			  "read boot sentinel");
	tu_assert(read_file_text(legacy_single, single_actual, sizeof(single_actual)) == 0,
			  "read single sentinel");

	tu_assert(strcmp(boot_actual, boot_expected) == 0,
			  "legacy /tmp initdb.boot.txt unchanged");
	tu_assert(strcmp(single_actual, single_expected) == 0,
			  "legacy /tmp initdb.single.txt unchanged");

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	remove(legacy_boot);
	remove(legacy_single);
	return 0;
}
