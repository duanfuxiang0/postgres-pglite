# pglite-native 架构文档

本文档描述 `pglite-native`（`postgres-pglite/pglite-native/`）的整体架构、核心模块、执行流程与设计约束。

## 1. 设计目标

pglite-native 将 PostgreSQL 嵌入为一个 **单进程、单实例、单会话** 的 C 共享库（`libpglite.so`），目标形态类似 SQLite：

- 调用方通过 C API 打开数据库、执行 SQL、获取结果，无需启动独立的 PostgreSQL 服务进程。
- 不支持多进程、多用户并发、网络监听。
- 代码从 `pglite-wasm`（Emscripten 构建）复制改造而来，PostgreSQL 原始代码仅做极少量必要修改。

## 2. 构建

构建脚本：`postgres-pglite/build-libpglite.sh`

关键编译宏：

- `__PGLITE__`：标记所有 pglite 改造路径（WASM + Native 共用）。
- `PGLITE_NATIVE_BUILD`：仅 native 构建时定义，用于区分 native 与 WASM 的差异逻辑。
- `PGLITE_BUILD_MODE=so`：指示 Makefile 生成 `.so` 而非 WASM 产物。

构建流程：

1. `./configure` 使用 `--with-template=emscripten` 模板（复用 pglite-wasm 的 Makefile 路径）。
2. `make PORTNAME=emscripten -j` 编译所有后端对象。
3. `make -C src/backend/ install-pglite` 链接为 `pglite.so` 并安装到 `$INSTALL_FOLDER`。

产物目录结构（`dist/`）：

```
dist/
├── bin/postgres          # 不实际运行，仅作为 progname 占位
├── lib/pglite.so         # 核心共享库
└── share/                # PostgreSQL 数据文件（timezone, SQL 脚本等）
```

## 3. 源文件结构

```
pglite-native/
├── pg_main.c              # 顶层入口，#include 组装所有模块
├── pgl_mains.c            # 单用户会话管理（初始化 + SQL 流处理）
├── pgl_capi.c             # C API 实现（pglite_open/exec/query 等）
├── pgl_initdb.c           # 嵌入式 initdb（#include initdb.c + popen 重定向）
├── pgl_interactive_one.c  # wire-protocol 交互循环（用于 pgl_interactive_one）
├── pg_proto.c             # 协议消息分发（switch on firstchar）
├── pgl_sjlj.c             # setjmp/longjmp 错误恢复片段
├── pgl_os.h               # popen/pclose 重定向（initdb 管道模拟）
├── pgl_tools.h            # 字符串/目录工具函数
├── pgl_stubs.h            # 前端函数桩（pg_malloc, simple_prompt 等）
├── builder/Dockerfile     # 构建环境容器
└── docs/                  # 本文档
```

### 3.1 编译组装方式

`pg_main.c` 是唯一的编译单元入口，通过 `#include` 将其他 `.c` 文件内联组装：

```c
// pg_main.c
#include "../../src/backend/tcop/postgres.c"   // PostgreSQL 主循环
#include "pgl_mains.c"                         // 会话管理
#include "pgl_stubs.h"                         // 前端桩
#include "pgl_tools.h"                         // 工具函数
#include "pgl_initdb.c"                        // 嵌入式 initdb
#include "./pgl_interactive_one.c"             // wire 交互
#include "./pgl_capi.c"                        // C API
```

这种方式使所有模块共享 `postgres.c` 的 static 变量和函数（如 `exec_simple_query`、`MessageContext` 等），避免了符号导出/链接问题。

## 4. 核心执行流程

### 4.1 启动与初始化

```
pglite_open(path)
  └─ pglite_bootstrap_engine(path)
       ├─ pglite_apply_prefix(path)        # 设置 PREFIX/PGDATA/PGUSER 等环境变量
       ├─ pgl_native_startup(path, dbname) # 初始化 locale、progname、全局 argv
       │    └─ pgl_startup(argc, argv)     # MemoryContextInit, set_pglocale_pgservice
       └─ pgl_native_initdb_if_needed()    # 若 PGDATA 不存在则执行 initdb
            └─ pgl_initdb()
                 ├─ pgl_initdb_main()      # 生成 boot/single SQL 到临时文件
                 └─ BootstrapModeMain()    # 执行 bootstrap SQL
```

关键保护：

- `pgl_native_startup` 和 `pgl_native_initdb_if_needed` 均有 **once-guard**，同一进程只执行一次。
- 若第二次调用传入不同的 `prefix`，直接返回错误。

### 4.2 会话建立

```
pglite_connect(db)
  └─ 分配 pglite_conn_internal，记录 dbname/username
```

连接对象是轻量级的元数据容器。真正的 PostgreSQL 后端初始化（`InitPostgres`）发生在首次执行 SQL 时。

### 4.3 SQL 执行

```
pglite_exec(conn, sql, callback, user_data, &error)
  └─ pglite_run_sql_with_hook(conn, sql, &hook, &error)
       ├─ tmpfile() → 写入 SQL → rewind
       ├─ pglite_proto_install_hook(&hook)     # 安装结果拦截 hook
       ├─ pgl_run_sql_stream(stream, db, user) # 进入单用户会话
       │    └─ pgl_run_single_user_session_internal()
       │         ├─ [首次] InitPostgres → 创建 MessageContext
       │         └─ pgl_process_sql_stream(stream)
       │              └─ 逐行读取 SQL → exec_simple_query()
       │                   └─ printtup / debugtup
       │                        └─ pglite_proto_emit_*()  # 触发 hook 回调
       └─ pglite_proto_clear_hook(&hook)
```

`pglite_query` 与 `pglite_exec` 的区别：

- `pglite_query`：hook 回调将行数据累积到 `pglite_result_internal`，调用方通过 `pglite_result_*` 系列函数访问。
- `pglite_exec`：hook 回调逐行调用用户提供的 `pglite_exec_callback`，不缓存结果。

### 4.4 Prepared Statement

```
pglite_prepare(conn, name, sql)
  └─ 生成 "PREPARE <name> AS <sql>" → pglite_run_sql_with_hook()

pglite_execute_prepared(stmt, params, count)
  └─ 生成 "EXECUTE <name>(<params>)" → pglite_query() 或 pglite_run_sql_with_hook()
```

Prepared statement 通过 SQL 层面的 `PREPARE/EXECUTE` 实现，不走 extended query protocol。

## 5. 关键子系统

### 5.1 Protocol Hook（结果拦截）

位置：`src/backend/utils/pglite_proto_hook.c` + `src/include/pglite/result_hook.h`

pglite-native 运行在 PostgreSQL 的 **单用户模式**（`--single`），输出目标为 `DestDebug`。原始的 `DestDebug` 路径只向 stdout 打印文本，不产生结构化结果。

Protocol Hook 机制在 `printtup.c` 和 `debugtup` 路径中注入了 `pglite_proto_emit_*` 调用，将行描述和行数据以结构化方式传递给 C API 层。

```c
typedef struct PgliteProtoHook {
    void (*on_row_description)(void *arg, int field_count, const PgliteResultField *fields);
    void (*on_data_row)(void *arg, int field_count, const char *const *values,
                        const int *lengths, const int16_t *formats);
    void (*on_command_complete)(void *arg, const char *command_tag);
    void (*on_error_message)(void *arg, const char *message);
    void *arg;
} PgliteProtoHook;
```

约束：

- 全局单例，同一时刻只允许一个 hook 活跃。`pglite_proto_install_hook` 在已有 hook 时返回 0（拒绝）。
- v1 仅支持 TEXT 格式；遇到 binary format_code 直接 `ereport(ERROR)`。

### 5.2 proc_exit 拦截（setjmp/longjmp）

位置：`src/backend/storage/ipc/ipc.c`

PostgreSQL 的错误模型依赖 `FATAL → proc_exit() → exit()` 终止进程。嵌入式场景不能真正退出进程，因此 pglite-native 通过 setjmp/longjmp 拦截 `proc_exit`：

```c
// 调用方设置跳转目标
pglite_set_proc_exit_jump(&jmp_buf, &exit_code);
if (sigsetjmp(jmp_buf, 1) == 0) {
    // 正常执行路径
    pgl_initdb_main();
} else {
    // proc_exit 被拦截，exit_code 中保存退出码
}
pglite_clear_proc_exit_jump();
```

`proc_exit` 内部逻辑（`ipc.c:134`）：

- `code == 66`（fake shutdown）：执行部分清理（shmem exit callbacks），但不终止进程。
- 其他 code（`PGLITE_NATIVE_BUILD`）：调用 `proc_exit_prepare(code)` 后 `siglongjmp` 回调用方。
- 若无跳转目标，fallback 到 `exit(code)`。

### 5.3 单用户会话管理

位置：`pglite-native/pgl_mains.c`

`pgl_run_single_user_session_internal` 是所有 SQL 执行的入口：

- **首次调用**：执行完整的 PostgreSQL 后端初始化（`process_postgres_switches` → `InitPostgres` → 创建 `MessageContext`），并锁定 `dbname/username`。
- **后续调用**：跳过初始化，直接调用 `pgl_process_sql_stream` 处理新的 SQL 流。
- **身份锁定**：首次初始化后，`dbname` 和 `username` 被锁定。后续调用若传入不同值，直接返回错误（不静默忽略）。

### 5.4 嵌入式 initdb

位置：`pglite-native/pgl_initdb.c` + `pglite-native/pgl_os.h`

initdb 通过 `#include "bin/initdb/initdb.c"` 直接内联编译。`popen`/`pclose` 被重定向到文件：

1. `pgl_initdb_main()` 生成 bootstrap SQL，通过重定向的 `popen` 写入 `/tmp/initdb.boot.txt`。
2. `BootstrapModeMain()` 从该文件读取并执行 bootstrap SQL。
3. 后续的 single-mode SQL 写入 `/tmp/initdb.single.txt`。

### 5.5 错误处理

pglite-native 的错误处理分为两层：

1. **PostgreSQL 层**：`ereport(ERROR)` 通过 `PG_exception_stack`（sigsetjmp）跳转到最近的 `PG_TRY/PG_CATCH`。

   - `pgl_sjlj.c` 在单用户会话初始化时设置 `PG_exception_stack`，捕获 ERROR 后执行 `AbortCurrentTransaction` + `FlushErrorState`。
   - 当 protocol hook 活跃时，跳过 `pgl_sjlj.c` 的 setjmp，让 ERROR 传播到 C API 层的 `PG_CATCH`。

2. **C API 层**：`pglite_run_sql_with_hook` 用 `PG_TRY/PG_CATCH` 包裹整个执行流程。
   - 捕获到 ERROR 后：`CopyErrorData` → 清理 hook → `clear_error()` → 返回 `PGLITE_ERROR`。
   - `clear_error()`（`pgl_interactive_one.c:111`）负责重置后端状态（abort transaction, flush error state, reset memory context）。

## 6. 公开 C API

头文件：`pglite/includes/pglite.h`

### 6.1 生命周期

```c
pglite_state pglite_open(const char *path, pglite_database *out_db);
void         pglite_close(pglite_database *db);

pglite_state pglite_connect(pglite_database db, pglite_connection *out_conn);
void         pglite_disconnect(pglite_connection *conn);
```

- `pglite_open`：指定数据目录前缀，触发 startup + initdb（如需要）。同一进程只能打开一个前缀。
- `pglite_connect`：创建逻辑连接（轻量级，不触发后端初始化）。
- 关闭顺序：先 `pglite_disconnect`，再 `pglite_close`。

### 6.2 查询

```c
// 回调式（逐行）
pglite_state pglite_exec(pglite_connection conn, const char *sql,
                          pglite_exec_callback callback, void *user_data,
                          char **out_error);

// 结果集式（全量缓存）
pglite_state pglite_query(pglite_connection conn, const char *sql,
                           pglite_result *out_result);
```

### 6.3 Prepared Statement

```c
pglite_state pglite_prepare(pglite_connection conn, const char *name,
                             const char *sql, pglite_statement *out_stmt);
pglite_state pglite_execute_prepared(pglite_statement stmt,
                                      const char *const *params, size_t count,
                                      pglite_result *out_result);
void         pglite_statement_close(pglite_statement *stmt);
```

### 6.4 结果访问

```c
int64_t      pglite_result_row_count(pglite_result result);
int32_t      pglite_result_column_count(pglite_result result);
const char  *pglite_result_column_name(pglite_result result, int32_t col);
uint32_t     pglite_result_column_type(pglite_result result, int32_t col);

bool         pglite_value_is_null(pglite_result result, int32_t col, int64_t row);
const char  *pglite_value_text(pglite_result result, int32_t col, int64_t row);
int32_t      pglite_value_int32(pglite_result result, int32_t col, int64_t row);
int64_t      pglite_value_int64(pglite_result result, int32_t col, int64_t row);
double       pglite_value_double(pglite_result result, int32_t col, int64_t row);

void         pglite_destroy_result(pglite_result *result);
```

注意：`pglite_value_int32/int64/double` 内部通过 `strtol/strtoll/strtod` 解析文本值，不走 binary 协议。

## 7. 内存管理

pglite-native 使用 PostgreSQL 的 MemoryContext 体系：

- `TopMemoryContext`：进程级，生命周期最长。
- `pglite_api_context`（`pgl_capi.c:72`）：C API 层的持久上下文，挂在 `TopMemoryContext` 下。`pglite_db_internal`、`pglite_conn_internal` 等结构体在此分配。
- `pglite_result` 的 `ctx`：每个 result 有独立的 `AllocSetContext`，`pglite_destroy_result` 通过 `MemoryContextDelete` 一次性释放。
- `MessageContext`：每条 SQL 命令执行前重置。

## 8. 测试

测试位于 `postgres-pglite/native-tests/`，每个测试是独立的 C 程序，链接 `pglite.so`。

```bash
cd postgres-pglite/native-tests && make && make test
```

测试覆盖：

| 测试文件                      | 覆盖场景                                                         |
| ----------------------------- | ---------------------------------------------------------------- |
| `t_smoke.c`                   | 基本流程：open → connect → exec(CREATE/INSERT/SELECT) → 验证结果 |
| `t_multi_result_sets.c`       | 同一 SQL 多结果集（列数变化）                                    |
| `t_large_resultset.c`         | 大结果集内存行为                                                 |
| `t_session_identity.c`        | 会话身份锁定（拒绝 dbname/username 变更）                        |
| `t_hook_guard.c`              | Protocol hook install/clear 语义                                 |
| `t_reentrant_exec_rejected.c` | C API 重入拒绝                                                   |
| `t_api_surface.c`             | API 表面检查（枚举值、TEXT-only）                                |
| `t_prepare_execute.c`         | Prepared statement 流程                                          |
| `t_exec_error.c`              | SQL 错误捕获与恢复                                               |
| `t_exec_callback_abort.c`     | exec callback 中止                                               |
| `t_txn_rollback.c`            | 事务回滚                                                         |
| `t_nulls_and_types.c`         | NULL 值与类型转换                                                |

## 9. 已知约束与限制（v1）

1. **单进程单实例**：同一进程只能打开一个数据目录前缀，不支持多实例。
2. **单会话语义**：`dbname/username` 在首次 SQL 执行时锁定，后续不可变更。
3. **仅 TEXT 格式**：不支持 binary result format，遇到 binary 直接报错。
4. **无并发**：所有 SQL 执行是同步阻塞的，不支持多线程并发调用。
5. **initdb 一次性**：initdb 只能执行一次，不支持重新初始化。
6. **proc_exit 拦截**：依赖 setjmp/longjmp，FATAL 级别错误会跳回调用方而非终止进程，但后端状态可能不完全干净。
