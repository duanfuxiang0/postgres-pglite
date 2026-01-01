# PGLite-Native: Embedded PostgreSQL as a Library

> 将 PostgreSQL 编译为可嵌入的原生动态库，无需独立进程即可在应用内直接执行 SQL

---

## 1. 项目背景

### 1.1 什么是 PGLite？

[PGLite](https://github.com/electric-sql/pglite) 是由 ElectricSQL 团队开发的项目，将 PostgreSQL 编译为 **WebAssembly (WASM)**，使其能在浏览器和 Node.js 环境中运行。这是一个革命性的尝试，让开发者可以在前端直接使用完整的 PostgreSQL 功能。

**原始 PGLite 架构：**
```
┌─────────────────────────────────────────────┐
│           JavaScript Runtime               │
│  (Browser / Node.js)                       │
├─────────────────────────────────────────────┤
│           Emscripten Runtime               │
│  (WASM → JS Glue Code)                     │
├─────────────────────────────────────────────┤
│        PostgreSQL (WASM Binary)            │
│  (libpglite.wasm)                          │
└─────────────────────────────────────────────┘
```

### 1.2 为什么需要 PGLite-Native？

WASM 版本存在以下限制：
- **性能开销**：WASM 运行时解释执行带来 ~2-5x 性能损耗
- **平台限制**：仅支持 JavaScript 生态
- **内存限制**：受限于 WASM 的内存模型
- **调试困难**：WASM 调试工具链不成熟

**PGLite-Native 的目标**：将 PostgreSQL 编译为 **原生动态库 (`.so`/`.dylib`)**，提供 C API，使其可嵌入任何原生应用，同时保持单进程、无服务器的嵌入式特性。

---

## 2. 技术架构

### 2.1 整体架构

```
┌────────────────────────────────────────────────────────────┐
│                    Host Application                        │
│                  (C/C++/Rust/Go/...)                       │
├────────────────────────────────────────────────────────────┤
│                      PGLite C API                          │
│   pglite_open() → pglite_connect() → pglite_query()       │
├────────────────────────────────────────────────────────────┤
│                   libpglite.so                             │
│  ┌──────────────────────────────────────────────────────┐ │
│  │  pgl_capi.c          - C API Implementation          │ │
│  │  pgl_mains.c         - Entry Points & Session Mgmt   │ │
│  │  pg_proto.c          - Protocol Hook System          │ │
│  │  pgl_interactive_one - Query Execution Loop          │ │
│  │  pgl_initdb.c        - Database Initialization       │ │
│  │  pgl_sjlj.c          - Exception Handling (setjmp)   │ │
│  ├──────────────────────────────────────────────────────┤ │
│  │            PostgreSQL Backend Core                   │ │
│  │         (Modified src/backend/*)                     │ │
│  └──────────────────────────────────────────────────────┘ │
└────────────────────────────────────────────────────────────┘
                            │
                            ▼
                    ┌───────────────┐
                    │   Data Files  │
                    │   (PGDATA)    │
                    └───────────────┘
```

### 2.2 核心模块说明

| 模块 | 文件 | 功能 |
|------|------|------|
| **C API Layer** | `pgl_capi.c` | 对外暴露的公共 API，包括连接管理、查询执行、结果集处理 |
| **Entry Points** | `pgl_mains.c` | 引擎初始化、backend 启动、SQL 执行入口 |
| **Protocol Hook** | `pg_proto.c` + `result_hook.h` | 拦截 PostgreSQL 查询结果，重定向到 C API |
| **Query Loop** | `pgl_interactive_one.c` | 单用户模式查询循环，处理 SQL 解析与执行 |
| **Init System** | `pgl_initdb.c` | 数据库初始化 (bootstrap → single-user) |
| **Exception Handling** | `pgl_sjlj.c` | 使用 setjmp/longjmp 捕获 PostgreSQL 的 ereport() |

---

## 3. 关键技术实现

### 3.1 从 WASM 到 Native 的移植策略

原始 WASM 版本大量使用 Emscripten 特性：

```c
// WASM 版本
#include <emscripten.h>
EMSCRIPTEN_KEEPALIVE
int pgl_startup(const char *prefix, const char *dbname) { ... }
```

**Native 移植方案**：

```c
// Native 版本 - pglite-native/pg_main.c
#ifndef __EMSCRIPTEN__
#define EMSCRIPTEN_KEEPALIVE __attribute__((visibility("default")))
#endif

EMSCRIPTEN_KEEPALIVE  // 编译为符号导出
int pgl_startup(const char *prefix, const char *dbname) { ... }
```

**关键改动**：
- 替换 `EMSCRIPTEN_KEEPALIVE` 为 GCC 可见性属性
- 移除 `EM_ASM` 等内联 JavaScript 调用
- 重新实现 I/O 层（从 Emscripten VFS 改为标准 POSIX）

### 3.2 查询结果拦截机制 (Protocol Hook)

PostgreSQL 通过 `printtup.c` 发送查询结果。我们在此处注入 Hook：

```c
// src/include/pglite/result_hook.h
typedef struct PgliteProtoHook {
    void (*on_row_description)(void *arg, int field_count, 
                               const PgliteResultField *fields);
    void (*on_data_row)(void *arg, int field_count, 
                        const char *const *values,
                        const int *lengths, 
                        const int16_t *formats);
    void (*on_error_message)(void *arg, const char *message);
    void *arg;
} PgliteProtoHook;
```

**在 `printtup.c` 中注入拦截点**：

```c
// src/backend/access/common/printtup.c (修改部分)
#ifdef PGLITE_NATIVE_BUILD
    if (pglite_proto_hook_active()) {
        // 构建字段描述
        pgl_fields = palloc0(natts * sizeof(PgliteResultField));
        for (int i = 0; i < natts; i++) {
            pgl_fields[i].name = NameStr(att->attname);
            pgl_fields[i].type_oid = att->atttypid;
            // ...
        }
        pglite_proto_emit_row_description(natts, pgl_fields);
    }
#endif
```

**数据流**：
```
SQL Query
    │
    ▼
PostgreSQL Executor
    │
    ▼
printtup.c::printtup()
    │
    ├──► 原始路径: pq_sendmessage() → 网络
    │
    └──► Hook 路径: pglite_proto_emit_data_row()
                        │
                        ▼
                  pgl_capi.c (构建结果集)
                        │
                        ▼
                  返回给调用方
```

### 3.3 异常处理架构

PostgreSQL 使用 `ereport(ERROR, ...)` 进行错误处理，会触发 `longjmp`。我们需要捕获这些异常：

```c
// pglite-native/pgl_sjlj.c
if (sigsetjmp(*(sigjmp_buf*)&local_sigjmp_buf, 1) != 0) {
    // 错误恢复逻辑
    error_context_stack = NULL;
    HOLD_INTERRUPTS();
    
    pq_comm_reset();
    EmitErrorReport();
    AbortCurrentTransaction();
    
    MemoryContextSwitchTo(TopMemoryContext);
    FlushErrorState();
    RESUME_INTERRUPTS();
}

PG_exception_stack = (sigjmp_buf *)&local_sigjmp_buf;
```

**在 C API 层使用 PG_TRY/PG_CATCH**：

```c
// pglite-native/pgl_capi.c
static pglite_state
pglite_run_sql_with_hook(pglite_connection conn, const char *sql,
                         PgliteProtoHook *hook, char **out_error)
{
    PG_TRY();
    {
        if (hook)
            pglite_proto_install_hook(hook);
        int rc = pgl_run_sql_stream(stream, conn->dbname, conn->username);
        state = (rc == 0) ? PGLITE_SUCCESS : PGLITE_ERROR;
    }
    PG_CATCH();
    {
        ErrorData *edata = CopyErrorData();
        if (out_error && edata->message)
            *out_error = MemoryContextStrdup(pglite_api_context(), 
                                              edata->message);
        FlushErrorState();
        FreeErrorData(edata);
        state = PGLITE_ERROR;
    }
    PG_END_TRY();
    
    return state;
}
```

### 3.4 数据库初始化流程

`initdb` 在 PostgreSQL 中是独立工具，我们将其嵌入库中：

```c
// pglite-native/pgl_initdb.c
int pgl_initdb(void) {
    // Phase 1: Bootstrap (创建系统表)
    BootstrapModeMain(argc, argv, IDB_PIPE_BOOT);
    
    // Phase 2: Single-user mode (执行初始化 SQL)
    pgl_run_single_user_session(IDB_PIPE_SINGLE);
    
    return 0;
}
```

**三阶段初始化**：
1. **Bootstrap**: 创建 pg_class, pg_type 等核心系统表
2. **Single-user SQL**: 执行 postgres.bki 脚本
3. **Post-bootstrap**: 创建默认数据库和角色

---

## 4. 公共 API 设计

### 4.1 API 头文件

```c
// pglite/includes/pglite.h

// === 生命周期管理 ===
pglite_state pglite_open(const char *path, pglite_database *out_db);
void pglite_close(pglite_database *db);

// === 连接管理 ===
pglite_state pglite_connect(pglite_database db, pglite_connection *out_conn);
void pglite_disconnect(pglite_connection *conn);

// === 查询执行 ===
pglite_state pglite_query(pglite_connection conn, const char *sql, 
                          pglite_result *out_result);
pglite_state pglite_exec(pglite_connection conn, const char *sql,
                         pglite_exec_callback callback, void *user_data,
                         char **out_error);

// === Prepared Statements ===
pglite_state pglite_prepare(pglite_connection conn, const char *name,
                            const char *sql, pglite_statement *out_stmt);
pglite_state pglite_execute_prepared(pglite_statement stmt,
                                     const char *const *params,
                                     size_t param_count,
                                     pglite_result *out_result);

// === 结果集访问 ===
int64_t pglite_result_row_count(pglite_result result);
int32_t pglite_result_column_count(pglite_result result);
const char *pglite_result_column_name(pglite_result result, int32_t col);
const char *pglite_value_text(pglite_result result, int32_t col, int64_t row);
bool pglite_value_is_null(pglite_result result, int32_t col, int64_t row);
```

### 4.2 使用示例

```c
// native-example/test_pglite_capi.c
#include "pglite.h"

int main(void) {
    pglite_database db = NULL;
    pglite_connection conn = NULL;
    pglite_result result = NULL;
    
    // 打开数据库（自动初始化）
    pglite_open("/tmp/mydb", &db);
    pglite_connect(db, &conn);
    
    // 执行 DDL
    pglite_exec(conn, "CREATE TABLE users (id INT, name TEXT);", 
                NULL, NULL, NULL);
    
    // 插入数据
    pglite_exec(conn, "INSERT INTO users VALUES (1, 'Alice'), (2, 'Bob');",
                NULL, NULL, NULL);
    
    // 查询并获取结果
    pglite_query(conn, "SELECT * FROM users;", &result);
    
    int64_t rows = pglite_result_row_count(result);
    for (int64_t r = 0; r < rows; r++) {
        const char *name = pglite_value_text(result, 1, r);
        printf("User: %s\n", name);
    }
    
    // 清理
    pglite_destroy_result(&result);
    pglite_disconnect(&conn);
    pglite_close(&db);
    
    return 0;
}
```

---

## 5. 构建系统

### 5.1 修改的 Makefile

为支持原生构建，修改了多个 Makefile：

```makefile
# src/backend/Makefile (新增部分)
ifdef PGLITE_NATIVE_BUILD
CFLAGS += -DPGLITE_NATIVE_BUILD -fPIC
LDFLAGS += -shared
endif
```

### 5.2 Docker 构建环境

```dockerfile
# pglite-native/builder/Dockerfile
FROM ubuntu:22.04

RUN apt-get update && apt-get install -y \
    build-essential gcc g++ make \
    libreadline-dev zlib1g-dev libxml2-dev libxslt1-dev \
    bison flex perl python3

# 配置与构建
RUN ./configure --prefix=/install/pglite \
    --without-icu --without-openssl --without-pam \
    && make -j$(nproc) \
    && make install
```

---

## 6. 代码量统计

```
 pglite-native/pg_main.c               | 616 lines   # 主入口
 pglite-native/pgl_capi.c              | 780 lines   # C API 实现
 pglite-native/pgl_mains.c             | 464 lines   # 会话管理
 pglite-native/pgl_interactive_one.c   | 404 lines   # 查询循环
 pglite-native/pg_proto.c              | 342 lines   # 协议层
 pglite-native/pgl_initdb.c            |  53 lines   # 初始化
 pglite-native/pgl_sjlj.c              |  67 lines   # 异常处理
 ──────────────────────────────────────────────────────
 Total New Code                        | ~2,700 lines
 Modified PostgreSQL Source            | ~200 lines
```

---

## 7. 技术亮点

### 7.1 零拷贝结果集传递

通过 Protocol Hook 直接在 PostgreSQL 内部捕获结果，避免序列化/反序列化开销：

```c
// 直接在 printtup 中拦截，无需经过 libpq 协议层
pglite_proto_emit_data_row(natts, pgl_values, pgl_lengths, pgl_formats);
```

### 7.2 内存上下文隔离

使用 PostgreSQL 的 MemoryContext 系统管理 API 对象生命周期：

```c
static MemoryContext pglite_api_context(void) {
    static MemoryContext api_ctx = NULL;
    if (api_ctx == NULL)
        api_ctx = AllocSetContextCreate(TopMemoryContext,
                                        "pglite_api",
                                        ALLOCSET_DEFAULT_SIZES);
    return api_ctx;
}
```

### 7.3 平台无关的符号导出

```c
#ifndef PGLITE_API
#if defined(_WIN32)
    #define PGLITE_API __declspec(dllexport)
#else
    #define PGLITE_API __attribute__((visibility("default")))
#endif
#endif
```

---

## 8. 与同类项目对比

| 特性 | PGLite-Native | SQLite | DuckDB | libpq |
|------|--------------|--------|--------|-------|
| PostgreSQL 兼容 | ✅ 完全 | ❌ | 部分 | ✅ |
| 嵌入式 | ✅ | ✅ | ✅ | ❌ (需服务器) |
| ACID 事务 | ✅ | ✅ | ✅ | ✅ |
| 扩展支持 | ✅ | 有限 | 有限 | ✅ |
| JSONB | ✅ | 有限 | ✅ | ✅ |
| 全文搜索 | ✅ | 插件 | ❌ | ✅ |
| 单进程 | ✅ | ✅ | ✅ | ❌ |

---

## 9. 未来规划

- [ ] **多连接支持**：当前为单连接模型，计划支持连接池
- [ ] **事务嵌套**：SAVEPOINT 支持
- [ ] **扩展加载**：动态加载 .so 扩展
- [ ] **跨语言绑定**：Rust/Go/Python FFI wrapper
- [ ] **WAL 优化**：针对嵌入式场景的 WAL 策略

---

## 10. 总结

PGLite-Native 项目成功将 PostgreSQL 从 WASM 移植到原生平台，核心工作包括：

1. **移植抽象层**：消除 Emscripten 依赖，实现跨平台符号导出
2. **结果集拦截**：设计 Protocol Hook 系统，在执行器内部捕获结果
3. **异常安全**：使用 setjmp/longjmp + PG_TRY 机制处理 PostgreSQL 错误
4. **干净的 C API**：设计类 SQLite 风格的现代 C 接口
5. **构建系统**：修改 PostgreSQL 构建流程支持动态库输出

**技术栈**：C, PostgreSQL Internals, POSIX, Memory Management, Compiler Extensions

---

*Author: [Your Name]*  
*Date: 2025-12*  
*Based on PostgreSQL 17 and PGLite*
