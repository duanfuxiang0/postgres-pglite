#ifndef PGLITE_NATIVE_TEST_UTIL_H
#define PGLITE_NATIVE_TEST_UTIL_H

#include <stddef.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

const char *tu_dist_dir(void);
void tu_die(const char *msg);
void tu_assert(int condition, const char *msg);
int tu_ensure_dynshmem_dir(void);
int tu_make_temp_prefix(char *out_prefix, size_t out_prefix_len,
						const char *tag);
int tu_prepare_prefix(const char *prefix, const char *dist_dir);
int tu_write_file(const char *path, const char *contents);
int tu_rm_rf(const char *path);

#endif /* PGLITE_NATIVE_TEST_UTIL_H */
