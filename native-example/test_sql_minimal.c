/*
 * test_sql_minimal.c - 最小SQL测试（完整流程）
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef PGLITE_NATIVE_DIST_DEFAULT
#define PGLITE_NATIVE_DIST_DEFAULT "../dist"
#endif

static const char *resolve_dist_dir(void) {
    const char *env = getenv("PGLITE_NATIVE_DIST");
    if (env && *env) {
        return env;
    }
    return PGLITE_NATIVE_DIST_DEFAULT;
}

typedef int (*pgl_native_startup_fn)(const char *, const char *);
typedef int (*pgl_native_initdb_if_needed_fn)(void);
typedef int (*pgl_native_run_sql_file_fn)(const char *, const char *, const char *);

int main(void) {
    const char *dist_dir = resolve_dist_dir();
    const char *prefix = "/tmp/mini-test";
    const char *base_dir = "/tmp/mini-test/base";
    const char *password_file = "/tmp/mini-test/password";
    const char *sql_file = "/tmp/mini-test/test.sql";

    printf("=== 最小 SQL 测试 ===\n\n");
    printf("dist 目录: %s\n\n", dist_dir);
    
    // 预加载依赖
    dlopen("libxml2.so.2", RTLD_NOW | RTLD_GLOBAL);
    dlopen("libxslt.so.1", RTLD_NOW | RTLD_GLOBAL);
    dlopen("libz.so.1", RTLD_NOW | RTLD_GLOBAL);
    
    // 设置环境变量
    setenv("PREFIX", prefix, 1);
    setenv("PGDATA", base_dir, 1);
    setenv("PGUSER", "postgres", 1);
    setenv("PGDATABASE", "template1", 1);
    setenv("PGCLIENTENCODING", "UTF8", 1);
    setenv("LC_ALL", "C", 1);
    setenv("PGSYSCONFDIR", prefix, 1);
    
    // 准备目录
    char setup_cmd[PATH_MAX * 4];
    int setup_len = snprintf(
        setup_cmd,
        sizeof(setup_cmd),
        "rm -rf \"%s\" && mkdir -p \"%s\" && cp -R \"%s/.\" \"%s/\" && echo postgres > \"%s\"",
        prefix,
        base_dir,
        dist_dir,
        prefix,
        password_file
    );
    if (setup_len < 0 || (size_t)setup_len >= sizeof(setup_cmd)) {
        fprintf(stderr, "初始化命令过长，无法继续\n");
        return 1;
    }

    if (system(setup_cmd) != 0) {
        fprintf(stderr, "警告: 环境准备可能未完全成功\n");
    }
    
    // 加载库
    char so_path[PATH_MAX];
    int so_len = snprintf(so_path, sizeof(so_path), "%s/lib/pglite.so", dist_dir);
    if (so_len < 0 || (size_t)so_len >= sizeof(so_path)) {
        fprintf(stderr, "pglite.so 路径过长\n");
        return 1;
    }

    printf("加载库: %s\n", so_path);
    void *handle = dlopen(so_path, RTLD_NOW | RTLD_GLOBAL);
    if (!handle) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    
    pgl_native_startup_fn pgl_native_startup = dlsym(handle, "pgl_native_startup");
    pgl_native_initdb_if_needed_fn pgl_native_initdb_if_needed = dlsym(handle, "pgl_native_initdb_if_needed");
    pgl_native_run_sql_file_fn pgl_native_run_sql_file = dlsym(handle, "pgl_native_run_sql_file");

    if (!pgl_native_startup || !pgl_native_initdb_if_needed || !pgl_native_run_sql_file) {
        fprintf(stderr, "缺少必要符号: %s\n", dlerror());
        dlclose(handle);
        return 1;
    }

    // 写SQL
    FILE *fp = fopen(sql_file, "w");
    if (!fp) {
        perror("fopen test.sql");
        dlclose(handle);
        return 1;
    }
    fprintf(fp, "CREATE TABLE test (id INT, name TEXT);\n");
    fprintf(fp, "INSERT INTO test VALUES (1, 'Alice'), (2, 'Bob');\n");
    fprintf(fp, "SELECT * FROM test;\n");
    fclose(fp);
    
    printf("[1] pgl_native_startup\n");
    pgl_native_startup(prefix, "template1");
    
    printf("[2] pgl_native_initdb_if_needed\n");
    fflush(stdout);
    int rc = pgl_native_initdb_if_needed();
    printf("    返回: 0x%x\n", rc);
    
    printf("[3] 执行 SQL 文件\n");
    fflush(stdout);
    int exec_rc = pgl_native_run_sql_file(sql_file, "template1", "postgres");
    printf("    pgl_run_sql_file 返回: %d\n", exec_rc);
    
    return 0;
}
