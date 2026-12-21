#!/bin/sh
# 把 x-lang 的 docs/ 同步到官网仓库 rxlang/rxlang.github.io 的 src/content/docs/。
# 用法（在 x-lang 仓库根执行）：
#   sh scripts/sync-docs.sh <官网仓库本地路径>
# 例：
#   sh scripts/sync-docs.sh ../rxlang-site
#
# 映射规则：
#   docs/**/*.md                       →  src/content/docs/**/*.md
#   docs/REGISTRY_PROTOCOL.md          →  src/content/registry/PROTOCOL.md（registry 独立页）
# 只同步 .md，不删除官网独有文件；同步后由调用方（人或 CI）commit + push。
set -eu

SRC_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DOCS="$SRC_ROOT/docs"
SITE="${1:-}"

if [ -z "$SITE" ]; then
    echo "用法: sh scripts/sync-docs.sh <官网仓库本地路径>" >&2
    exit 2
fi
if [ ! -d "$SITE/src/content/docs" ]; then
    echo "错误: $SITE 不是官网仓库（缺少 src/content/docs/）" >&2
    exit 1
fi

# 1) 镜像 docs/ 下所有 .md（保留目录结构，不删多余文件）
find "$DOCS" -type f -name '*.md' | while IFS= read -r f; do
    rel="${f#$DOCS/}"
    dst="$SITE/src/content/docs/$rel"
    mkdir -p "$(dirname "$dst")"
    cp "$f" "$dst"
    printf '  %s\n' "$rel"
done

# 2) registry 独立页：用最新协议文档覆盖过时的独立副本
if [ -f "$DOCS/REGISTRY_PROTOCOL.md" ]; then
    cp "$DOCS/REGISTRY_PROTOCOL.md" "$SITE/src/content/registry/PROTOCOL.md"
    echo "  registry/PROTOCOL.md（同步自 REGISTRY_PROTOCOL.md）"
fi

echo "文档同步完成：$SITE"
