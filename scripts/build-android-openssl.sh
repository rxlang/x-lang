#!/usr/bin/env bash
# build-android-openssl.sh — 用 Android NDK 交叉编译静态 OpenSSL，供 xen 的
# arm-bionic / arm64-bionic 目标内嵌 fiso / socket / openssl 原生库使用。
#
# NDK 自带 libc++/zlib 等库，但不附带 OpenSSL 开发头文件与静态库；本脚本从
# OpenSSL 官方源码构建 libssl.a / libcrypto.a + openssl/opensslconf.h。
#
# 用法：
#   ./scripts/build-android-openssl.sh --ndk ~/android-ndk-r27c \
#       --arch aarch64 --out /path/to/openssl-android-aarch64
#   ./scripts/build-android-openssl.sh --ndk ~/android-ndk-r27c \
#       --arch armv7 --out /path/to/openssl-android-armv7
#
# 产物目录结构（通过 BIONIC_OPENSSL_DIR 传给 make）：
#   $OUT/include/openssl/opensslconf.h
#   $OUT/lib/libssl.a
#   $OUT/lib/libcrypto.a

set -euo pipefail

OPENSSL_VER="${OPENSSL_VER:-3.0.16}"
ANDROID_API="${ANDROID_API:-24}"
NDK=""
ARCH=""
OUT=""

while [ $# -gt 0 ]; do
  case "$1" in
    --ndk)  NDK="$2"; shift 2 ;;
    --arch) ARCH="$2"; shift 2 ;;
    --out)  OUT="$2"; shift 2 ;;
    --version) OPENSSL_VER="$2"; shift 2 ;;
    --api)  ANDROID_API="$2"; shift 2 ;;
    *) echo "未知参数: $1" >&2; exit 2 ;;
  esac
done

if [ -z "$NDK" ] || [ -z "$ARCH" ] || [ -z "$OUT" ]; then
  echo "用法: $0 --ndk <NDK根> --arch <aarch64|armv7> --out <输出前缀>" >&2
  exit 2
fi
[ -d "$NDK/toolchains/llvm/prebuilt" ] || { echo "NDK 路径无效: $NDK" >&2; exit 1; }

case "$ARCH" in
  aarch64|arm64) TARGET=android-arm64 ;;
  armv7|arm)     TARGET=android-arm ;;
  *) echo "不支持的架构: $ARCH（仅 aarch64 / armv7）" >&2; exit 2 ;;
esac

export ANDROID_NDK_ROOT="$NDK"
export PATH="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH"
OUT="$(mkdir -p "$OUT" && cd "$OUT" && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

TARBALL="openssl-${OPENSSL_VER}.tar.gz"
URL="https://github.com/openssl/openssl/releases/download/openssl-${OPENSSL_VER}/${TARBALL}"
echo "== 下载 OpenSSL ${OPENSSL_VER} =="
curl -fsSL -o "$WORK/$TARBALL" "$URL"
expected="$(curl -fsSL "${URL}.sha256" | awk '{print $1}')"
actual="$(sha256sum "$WORK/$TARBALL" | awk '{print $1}')"
[ -n "$expected" ] && [ "$expected" = "$actual" ] || {
  echo "OpenSSL 源码 sha256 校验失败（期望 $expected，实际 $actual）" >&2; exit 1; }

echo "== 解压 =="
tar -xzf "$WORK/$TARBALL" -C "$WORK"
cd "$WORK/openssl-${OPENSSL_VER}"

echo "== Configure ${TARGET} (API ${ANDROID_API}) =="
./Configure "$TARGET" "-D__ANDROID_API__=${ANDROID_API}" \
  --prefix="$OUT" --libdir=lib no-shared no-tests no-docs

echo "== 编译与安装静态库 =="
make -j"$(nproc)" build_sw
make install_sw

test -f "$OUT/include/openssl/opensslconf.h"
test -f "$OUT/lib/libssl.a"
test -f "$OUT/lib/libcrypto.a"
echo "== 完成: $OUT =="
ls -lh "$OUT/lib/libssl.a" "$OUT/lib/libcrypto.a"
