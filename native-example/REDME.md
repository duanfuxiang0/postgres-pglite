1. build native
```
cd /home/ubuntu/pglite/postgres-pglite/ && docker run --rm -v $(pwd):/workspace -v $(pwd)/dist:/install/pglite -w /workspace -e INSTALL_PREFIX=/install/libs -e INSTALL_FOLDER=/install/pglite libpglite-builder bash -c "./build-libpglite.sh" 2>&1 > build_native.log
```

2. run native test
```
cd /home/ubuntu/pglite/postgres-pglite/native-example && make && ./test_sql_minimal
```
