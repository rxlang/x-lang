#!/bin/sh
# 编译 ABI2 测试 .so 并运行 ffi 模块测试
set -e
cd "$(dirname "$0")/.."
ABI_DIR=src
g++ -std=c++17 -shared -fPIC -I"$ABI_DIR" -o tests/ffi_demo.so tests/ffi_demo.cpp
./build/native/xen run tests/ffi_module_test.x
rm -f tests/ffi_demo.so
