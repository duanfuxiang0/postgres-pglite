CC ?= gcc
CFLAGS ?= -Wall -Wextra -O2 -g
INCLUDES ?=

PGLITE_ROOT ?= ..
PGLITE_ROOT_ABS := $(abspath $(PGLITE_ROOT))
PGLITE_DIST_DIR ?= $(PGLITE_ROOT)/dist
PGLITE_DIST_ABS := $(abspath $(PGLITE_DIST_DIR))
PGLITE_LIBDIR := $(PGLITE_DIST_ABS)/lib
PGLITE_SO := $(PGLITE_LIBDIR)/pglite.so
PGLITE_BUILD_SCRIPT ?= $(PGLITE_ROOT_ABS)/build-libpglite.sh

CFLAGS += -DPGLITE_NATIVE_DIST_DEFAULT=\"$(PGLITE_DIST_ABS)\"
CFLAGS += -I$(PGLITE_ROOT_ABS)/pglite/includes $(INCLUDES)
LDFLAGS ?=
LDFLAGS += -L$(PGLITE_LIBDIR) -ldl -rdynamic -Wl,-rpath,$(PGLITE_LIBDIR)

.RECIPEPREFIX = >
TEST_BINS = test_sql_minimal test_pglite_capi perf_test

.PHONY: all clean test_minimal help

all: $(TEST_BINS)

test_sql_minimal: test_sql_minimal.c $(PGLITE_SO)
>$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

test_pglite_capi: test_pglite_capi.c $(PGLITE_SO)
>$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS) $(PGLITE_SO) -lxslt -lxml2 -lz -lm

perf_test: perf_test.c $(PGLITE_SO)
>$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS) $(PGLITE_SO) -lxslt -lxml2 -lz -lm

$(PGLITE_SO):
>@cd $(PGLITE_ROOT_ABS) && $(PGLITE_BUILD_SCRIPT)

test_minimal: test_sql_minimal
>@./test_sql_minimal

clean:
>@rm -f $(TEST_BINS)
>@rm -rf /tmp/mini-test

help:
>@echo "make               - 编译 test_sql_minimal"
>@echo "make test_minimal  - 运行最小 SQL 测试"
>@echo "make clean         - 清理构建产物和 /tmp/mini-test"
