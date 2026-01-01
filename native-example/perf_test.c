#define _GNU_SOURCE
#include <pglite.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PATH_MAX 4096

static double
get_time_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static void
run_insert_test(pglite_connection conn, int rows)
{
    printf("\n=== 插入测试: %d 行 ===\n", rows);

    char create_sql[256];
    snprintf(create_sql, sizeof(create_sql),
             "CREATE TABLE perf_test_%d (id INT, value TEXT);", rows);

    if (pglite_exec(conn, create_sql, NULL, NULL, NULL) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "CREATE TABLE failed\n");
        return;
    }

    double start = get_time_ms();

    char insert_sql[1024];
    snprintf(insert_sql, sizeof(insert_sql),
             "INSERT INTO perf_test_%d SELECT id, 'value-' || id FROM generate_series(1, %d) AS id;",
             rows, rows);

    pglite_exec(conn, insert_sql, NULL, NULL, NULL);

    double end = get_time_ms();
    double elapsed = end - start;

    printf("插入 %d 行耗时: %.2f ms\n", rows, elapsed);
    printf("平均每行: %.4f ms\n", elapsed / rows);
    printf("插入速度: %.2f 行/秒\n", (rows * 1000.0) / elapsed);
}

static void
run_select_test(pglite_connection conn, int rows)
{
    printf("\n=== 查询测试: %d 行 ===\n", rows);

    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT * FROM perf_test_%d WHERE id < %d;",
             rows, rows);

    pglite_result result = NULL;

    double start = get_time_ms();
    pglite_query(conn, sql, &result);
    double end = get_time_ms();

    double elapsed = end - start;

    if (result)
    {
        int64_t rcount = pglite_result_row_count(result);
        printf("查询返回 %" PRId64 " 行\n", rcount);
        pglite_destroy_result(&result);
    }

    printf("查询耗时: %.2f ms\n", elapsed);
    printf("平均每行: %.4f ms\n", elapsed / rows);
    printf("查询速度: %.2f 行/秒\n", (rows * 1000.0) / elapsed);
}

static void
run_aggregation_test(pglite_connection conn, int rows)
{
    printf("\n=== 聚合测试: %d 行 ===\n", rows);

    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT COUNT(*), MAX(id), MIN(id), AVG(id) FROM perf_test_%d;",
             rows);

    pglite_result result = NULL;

    double start = get_time_ms();
    pglite_query(conn, sql, &result);
    double end = get_time_ms();

    double elapsed = end - start;

    if (result)
    {
        printf("COUNT = %s\n", pglite_value_text(result, 0, 0));
        printf("MAX = %s\n", pglite_value_text(result, 1, 0));
        printf("MIN = %s\n", pglite_value_text(result, 2, 0));
        printf("AVG = %s\n", pglite_value_text(result, 3, 0));
        pglite_destroy_result(&result);
    }

    printf("聚合耗时: %.2f ms\n", elapsed);
}

static void
run_batch_query_test(pglite_connection conn, int iterations)
{
    printf("\n=== 批量查询测试: %d 次 ===\n", iterations);

    double start = get_time_ms();

    for (int i = 0; i < iterations; i++)
    {
        char sql[256];
        snprintf(sql, sizeof(sql),
                 "SELECT COUNT(*) FROM perf_test_1000;");
        pglite_exec(conn, sql, NULL, NULL, NULL);
    }

    double end = get_time_ms();
    double elapsed = end - start;

    printf("%d 次查询耗时: %.2f ms\n", iterations, elapsed);
    printf("平均每次查询: %.4f ms\n", elapsed / iterations);
    printf("查询吞吐量: %.2f 次/秒\n", (iterations * 1000.0) / elapsed);
}

int
main(void)
{
    const char *prefix = "/tmp/pglite-perf-test";
    const char *dist_dir = "/home/ubuntu/pglite/postgres-pglite/dist";

    printf("=== PGLite-Native 性能测试 ===\n");
    printf("数据目录: %s\n\n", prefix);

    char cmd[PATH_MAX * 4];
    snprintf(cmd, sizeof(cmd),
             "rm -rf \"%s\" && mkdir -p \"%s\" && cp -R \"%s/.\" \"%s/\" && echo postgres > \"%s/password\"",
             prefix,
             prefix,
             dist_dir,
             prefix,
             prefix);
    system(cmd);

    pglite_database db = NULL;
    pglite_connection conn = NULL;

    if (pglite_open(prefix, &db) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "pglite_open failed\n");
        return EXIT_FAILURE;
    }

    printf("pglite_open 成功\n");

    if (pglite_connect(db, &conn) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "pglite_connect failed\n");
        pglite_close(&db);
        return EXIT_FAILURE;
    }

    printf("pglite_connect 成功\n");

    double total_start = get_time_ms();

    int test_sizes[] = {100, 1000, 10000, 50000};
    int num_tests = sizeof(test_sizes) / sizeof(test_sizes[0]);

    for (int i = 0; i < num_tests; i++)
    {
        int rows = test_sizes[i];
        run_insert_test(conn, rows);
        run_select_test(conn, rows);
        run_aggregation_test(conn, rows);
    }

    run_batch_query_test(conn, 1000);

    double total_end = get_time_ms();
    double total_elapsed = total_end - total_start;

    printf("\n=== 测试总结 ===\n");
    printf("总耗时: %.2f ms (%.2f 秒)\n", total_elapsed, total_elapsed / 1000.0);

    pglite_disconnect(&conn);
    pglite_close(&db);

    return EXIT_SUCCESS;
}
