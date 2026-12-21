#!/bin/sh
# 编译 ABI2 测试 .so 并运行 ffi 模块测试
# 用法: sh tests/run_ffi.sh [xen 路径]（默认 build/native/xen）
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
XEN="${1:-$ROOT/build/native/xen}"
case "$XEN" in /*) ;; *) XEN="$ROOT/$XEN" ;; esac
[ -x "$XEN" ] || { echo "找不到 xen: $XEN" >&2; exit 1; }
cd "$ROOT"
ABI_DIR=src
g++ -std=c++17 -shared -fPIC -I"$ABI_DIR" -o tests/ffi_demo.so tests/ffi_demo.cpp
"$XEN" run tests/ffi_module_test.x
rm -f tests/ffi_demo.so
