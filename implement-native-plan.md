<!-- bb9fe265-2567-4e19-ad96-88478bc70368 9abce98e-20bc-4b26-86fd-e3170763e93c -->
# 实现原生 libpglite.so 完整功能

## 1. 分析源文件结构

pg_main.c 的组织方式：

- 包含多个辅助文件：`pgl_os.h`, `pgl_mains.c`, `pgl_stubs.h`, `pgl_tools.h`, `pgl_initdb.c`, `pgl_interactive_one.c`
- 直接 `#include` PostgreSQL 后端源码：`../backend/tcop/postgres.c`
- 使用 `EMSCRIPTEN_KEEPALIVE` 导出函数

需要处理的 emscripten 依赖：

- `#include <emscripten.h>` (第 28 行)
- `EMSCRIPTEN_KEEPALIVE` 宏（用于导出函数）
- 可能的 `EM_ASM` 等内联 JS 调用

## 2. pg_main.c 原生实现现状

- `pglite-native/pg_main.c` 直接复用了 WASM 入口组织方式，在非 emscripten 环境下将 `EMSCRIPTEN_KEEPALIVE` 定义为 `__attribute__((visibility("default")))`，其余 include（`pgl_os.h`, `pgl_mains.c`, `pgl_stubs.h`, `pgl_tools.h`, `pgl_initdb.c`, `pgl_interactive_one.c`）保持一致。
- 文件同样 `#include "../../src/backend/tcop/postgres.c"`，并额外 `#include "../pglite/includes/pglite-native.h"` 暴露对外 ABI。
- `pgl_startup()`、`pgl_initdb()`、`pgl_backend()`、`pgl_interactive_one()`、`pgl_shutdown()`、`pgl_closed()` 均已经在该链路中实现：其中 `pgl_initdb()` 使用 `setjmp/longjmp` 捕获 `pg_proc_exit()`，串联 initdb → bootstrap → single 三阶段，并复用 `IDB_PIPE_BOOT` / `IDB_PIPE_SINGLE` 管道文件。
- 新增原生导出函数：
  - `pgl_native_startup(prefix, dbname)`：封装环境变量后调用 `pgl_startup()`。
  - `pgl_native_initdb_if_needed()`：简单转调 `pgl_initdb()`。
  - `pgl_native_start_backend(dbname)`：设置 `PGDATABASE` 后执行 `pgl_backend()`。
  - `pgl_run_sql_stream` / `pgl_run_sql_file` / `pgl_native_run_sql_file`：通过 `pgl_run_single_user_session()` + `pgl_process_sql_stream()` 读取 FILE* 流并走标准 I/O。

## 3. 平台差异处理

- `pg_main.c` 顶部用 `#ifndef __EMSCRIPTEN__` 改写 `EMSCRIPTEN_KEEPALIVE`，`pglite/includes/pglite-native.h` 也提供兜底定义，保证静态/动态链接场景都能导出符号。
- `pgl_interactive_one.c` 仍保留 wasm 时代的 wire/pipe 逻辑，但在 native 构建里默认走 `pq_init` + `MyProcPort` 路径，日志统一改用 `fprintf`/`puts`。
- `pgl_mains.c` 的 `pgl_run_single_user_session()` 现在可以注入自定义 `FILE *`，当 stream 为空时回落到 `IDB_PIPE_SINGLE`，这也是 `pgl_run_sql_file()` 的核心差异化实现。
- 信号/异常沿用 `pgl_sjlj.c` 中的 SJLJ 实现；本地模式通过 `setjmp` 捕获 initdb 期间的 `pg_proc_exit`，避免直接终止进程。

## 4. I/O 实际实现

- `pgl_process_sql_stream()`（`pgl_mains.c`）负责读取 FILE*，按照 stand-alone backend 规则拆分 SQL，最终在 `pgl_run_single_user_session()` 中注入到 `pg_proto.c` 的循环。
- 当没有外部 stream 时仍使用 `IDB_PIPE_SINGLE`，这样 initdb 输出可以直接回放；`pgl_run_sql_stream`/`pgl_run_sql_file` 则允许外部测试注入任意 SQL。
- `pgl_interactive_one()` 继续负责 wire 模式（pq protocol）和 `ReadyForQuery` 回写，native 版在 `MyProcPort` 建立时走 `pq_init`，stdout/stderr 自然映射到终端，省去 wasm 回调。

## 5. 测试程序设计

- `native-example/test_sql_minimal.c` 已经覆盖“加载动态库 → 初始化 → initdb → 执行 SQL 文件”的端到端流程。
- 程序逻辑：
  1. 复制 `dist` 内容到 `/tmp/mini-test` 并写入简单 SQL。
  2. 通过 `dlopen` 加载 `dist/lib/pglite.so`，`dlsym` 获取 `pgl_native_startup` / `pgl_native_initdb_if_needed` / `pgl_native_run_sql_file`。
  3. 顺序调用三个入口，打印返回码，验证 `pgl_run_sql_file` 能输出查询结果。
- 该示例还预加载了 `libxml2/libxslt/libz`，避免运行时缺依赖。

## 6. 构建与验证流程

1. 构建原生发行物  
   在仓库根目录执行 `native-example/REDME.md` 中的 docker 命令：  
   `docker run --rm -v $(pwd):/workspace -v $(pwd)/dist:/install/pglite -w /workspace -e INSTALL_PREFIX=/install/libs -e INSTALL_FOLDER=/install/pglite libpglite-builder bash -c "./build-libpglite.sh" > build_native.log 2>&1`

2. 运行最小 SQL 测试  
   ```
   cd /home/ubuntu/pglite/postgres-pglite/native-example
   make            # 编译 test_sql_minimal（会链接 -ldl）
   ./test_sql_minimal
   ```
   期望看到：
   - `pgl_native_startup`/`pgl_native_initdb_if_needed` 调用返回 `0x...` 状态；
   - `pgl_native_run_sql_file` 打印 SQL 执行日志与返回码。

## 实现顺序回顾

1. ✅ `pglite-native/pg_main.c` 去除 `<emscripten.h>`，保持原 include 链并引入 `pglite-native.h`。
2. ✅ `EMSCRIPTEN_KEEPALIVE` 在 native 模式下使用 `__attribute__((visibility("default")))`，头文件兜底。
3. ✅ `pgl_startup()` / `pgl_initdb()` / `pgl_backend()` 沿用 wasm 逻辑，额外加入 setjmp + 管道处理。
4. ✅ `pgl_interactive_one()`、`pgl_run_single_user_session()` 支持 FILE 流，从而支撑 `pgl_run_sql_file()`。
5. ✅ `pgl_shutdown()`（`proc_exit(66)`）与 `pgl_closed()`（基于 `pgl_idb_status`）已经实现，后续可细化状态。
6. ✅ `native-example/test_sql_minimal.c` + `Makefile` 提供端到端测试，确保 SQL 能顺利执行。

### To-dos

- [x] 移除 emscripten.h 依赖，定义替代宏
- [x] 添加所有必要的 include 文件
- [x] 实现/保留 `pgl_startup()` 逻辑
- [x] 实现 `pgl_initdb()`（含 bootstrap + single）
- [x] 实现 `pgl_backend()` 并暴露 `pgl_native_start_backend()`
- [x] 让 `pgl_interactive_one()`/`pgl_run_single_user_session()` 支持文件流
- [x] 实现 `pgl_shutdown()` 和 `pgl_closed()`
- [x] 创建 `native-example/test_sql_minimal.c`
- [x] 通过 `make && ./test_sql_minimal` 验证完整路径