#define _GNU_SOURCE

#include "test_util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PGLITE_NATIVE_DIST_DEFAULT
#define PGLITE_NATIVE_DIST_DEFAULT "../dist"
#endif

static void
tu_maybe_flatten_share_layout(const char *prefix)
{
	/*
	 * Some native builds expect initdb support files to be directly under
	 * $PREFIX/share (files directly in that directory). A standard Postgres
	 * install places them under $PREFIX/share/postgresql.
	 *
	 * To make tests robust across layouts, flatten share/postgresql into share.
	 */
	char cmd[PATH_MAX * 3];
	char src_dir[PATH_MAX];
	struct stat st;

	if (!prefix || !*prefix)
		return;

	if (snprintf(src_dir, sizeof(src_dir), "%s/share/postgresql", prefix) < 0)
		return;

	if (stat(src_dir, &st) != 0 || !S_ISDIR(st.st_mode))
		return;

	/* Best-effort: copy everything into share/; ignore failures. */
	if (snprintf(cmd, sizeof(cmd),
				 "cp -R \"%s/.\" \"%s/share/\" >/dev/null 2>&1",
				 src_dir, prefix) < 0)
		return;

	/* best-effort */
	(void) (system(cmd) == 0);
}

const char *
tu_dist_dir(void)
{
	const char *env = getenv("PGLITE_NATIVE_DIST");

	if (env && *env)
		return env;

	env = getenv("PGLITE_DIST_DIR");
	if (env && *env)
		return env;

	return PGLITE_NATIVE_DIST_DEFAULT;
}

void
tu_die(const char *msg)
{
	fprintf(stderr, "FAIL: %s\n", msg ? msg : "(null)");
	exit(1);
}

void
tu_assert(int condition, const char *msg)
{
	if (!condition)
		tu_die(msg);
}

int
tu_ensure_dynshmem_dir(void)
{
	if (mkdir("/tmp/pglite", 0777) != 0 && errno != EEXIST)
		return -1;
	return 0;
}

int
tu_make_temp_prefix(char *out_prefix, size_t out_prefix_len, const char *tag)
{
	char tmpl[PATH_MAX];
	const char *safe_tag = (tag && *tag) ? tag : "test";
	int len;

	len = snprintf(tmpl, sizeof(tmpl), "/tmp/pglite-native-%s-XXXXXX", safe_tag);
	if (len < 0 || (size_t) len >= sizeof(tmpl))
		return -1;

	if (out_prefix_len <= (size_t) len)
		return -1;

	memcpy(out_prefix, tmpl, (size_t) len + 1);
	if (mkdtemp(out_prefix) == NULL)
		return -1;
	return 0;
}

int
tu_prepare_prefix(const char *prefix, const char *dist_dir)
{
	char cmd[PATH_MAX * 4];
	char base_dir[PATH_MAX];
	char password_file[PATH_MAX];
	int len;

	if (!prefix || !*prefix || !dist_dir || !*dist_dir)
		return -1;

	len = snprintf(base_dir, sizeof(base_dir), "%s/base", prefix);
	if (len < 0 || (size_t) len >= sizeof(base_dir))
		return -1;

	len = snprintf(password_file, sizeof(password_file), "%s/password", prefix);
	if (len < 0 || (size_t) len >= sizeof(password_file))
		return -1;

	len = snprintf(cmd, sizeof(cmd),
				   "rm -rf \"%s\" && mkdir -p \"%s\" && "
				   "cp -R \"%s/.\" \"%s/\" && echo postgres > \"%s\"",
				   prefix,
				   base_dir,
				   dist_dir,
				   prefix,
				   password_file);
	if (len < 0 || (size_t) len >= sizeof(cmd))
		return -1;

	if (system(cmd) != 0)
		return -1;

	tu_maybe_flatten_share_layout(prefix);
	return 0;
}

int
tu_write_file(const char *path, const char *contents)
{
	FILE *fp;

	if (!path || !*path)
		return -1;

	fp = fopen(path, "w");
	if (!fp)
		return -1;

	if (contents && *contents)
	{
		if (fwrite(contents, 1, strlen(contents), fp) != strlen(contents))
		{
			fclose(fp);
			return -1;
		}
	}

	if (fclose(fp) != 0)
		return -1;

	return 0;
}

int
tu_rm_rf(const char *path)
{
	char cmd[PATH_MAX * 2];
	int len;

	if (!path || !*path)
		return -1;

	len = snprintf(cmd, sizeof(cmd), "rm -rf \"%s\"", path);
	if (len < 0 || (size_t) len >= sizeof(cmd))
		return -1;

	return system(cmd) == 0 ? 0 : -1;
}
