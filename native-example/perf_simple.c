#define _GNU_SOURCE
#include <pglite.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PATH_MAX 4096

static double get_time_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

int main(void)
{
    const char *prefix = "/tmp/pglite-perf-test2";
    const char *dist_dir = "/home/ubuntu/pglite/postgres-pglite/dist";

    printf("=== PGLite-Native 性能测试 ===\n");

    char cmd[PATH_MAX * 4];
    snprintf(cmd, sizeof(cmd),
             "rm -rf \"%s\" && mkdir -p \"%s\" && cp -R \"%s/.\" \"%s/\" && echo postgres > \"%s/password\"",
             prefix, prefix, dist_dir, prefix, prefix);
    (void)system(cmd);

    pglite_database db = NULL;
    pglite_connection conn = NULL;

    double start_total = get_time_ms();

    if (pglite_open(prefix, &db) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "pglite_open failed\n");
        return EXIT_FAILURE;
    }
    printf("✓ pglite_open 完成\n");

    if (pglite_connect(db, &conn) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "pglite_connect failed\n");
        pglite_close(&db);
        return EXIT_FAILURE;
    }
    printf("✓ pglite_connect 完成\n");

    double setup_end = get_time_ms();
    printf("\n启动耗时: %.2f ms\n\n", setup_end - start_total);

    int sizes[] = {100, 1000, 10000, 50000};
    int num_sizes = sizeof(sizes) / sizeof(sizes[0]);
    double t1, t2;

    for (int i = 0; i < num_sizes; i++)
    {
        int n = sizes[i];

        t1 = get_time_ms();
        char sql[512];
        snprintf(sql, sizeof(sql), "DROP TABLE IF EXISTS t%d; CREATE TABLE t%d(id INT, name TEXT);", n, n);
        pglite_exec(conn, sql, NULL, NULL, NULL);

        snprintf(sql, sizeof(sql), "INSERT INTO t%d SELECT id, 'value-' || id FROM generate_series(1, %d);", n, n);
        pglite_exec(conn, sql, NULL, NULL, NULL);
        t2 = get_time_ms();

        double insert_time = t2 - t1;
        printf("[%4d 行] 插入: %6.2f ms  (%8.2f 行/秒)\n", n, insert_time, (n * 1000.0) / insert_time);

        t1 = get_time_ms();
        snprintf(sql, sizeof(sql), "SELECT COUNT(*), MAX(id), MIN(id) FROM t%d;", n);
        pglite_result r = NULL;
        pglite_query(conn, sql, &r);
        t2 = get_time_ms();

        if (r)
        {
            printf("         COUNT=%s, MAX=%s, MIN=%s\n",
                   pglite_value_text(r, 0, 0),
                   pglite_value_text(r, 1, 0),
                   pglite_value_text(r, 2, 0));
            pglite_destroy_result(&r);
        }

        double agg_time = t2 - t1;
        printf("         聚合: %6.2f ms\n\n", agg_time);
    }

    t1 = get_time_ms();
    for (int i = 0; i < 1000; i++)
    {
        pglite_exec(conn, "SELECT 1;", NULL, NULL, NULL);
    }
    t2 = get_time_ms();

    printf("[1000 次简单查询] 总耗时: %.2f ms  平均: %.4f ms/次\n", t2 - t1, (t2 - t1) / 1000.0);

    double end_total = get_time_ms();
    printf("\n总耗时: %.2f ms (%.2f 秒)\n", end_total - start_total, (end_total - start_total) / 1000.0);

    pglite_disconnect(&conn);
    pglite_close(&db);

    return 0;
}
