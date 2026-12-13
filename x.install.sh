#!/bin/sh
# x.install.sh - x 语言（xen）一键安装脚本
#
# 用法:
#   curl -fsSL https://raw.githubusercontent.com/chinartcn/x-lang/master/x.install.sh | sh
#   curl -fsSL https://gitee.com/gitrtcn/x-lang/raw/master/x.install.sh | sh   # 国内镜像
#   sh x.install.sh [选项]
#
# 选项:
#   --prefix DIR      安装目录（默认 ~/.local；--system 时 /usr/local）
#   --system          装到 /usr/local（可能需要 sudo）
#   --with-docs       同时下载并安装 docs/（默认不装）
#   --tag TAG         release 标签（默认 latest）
#   --mirrors "A B"   额外镜像前缀（空格分隔，前置到默认镜像之前）
#   --no-gitee        不使用 Gitee 国内镜像源（默认优先尝试）
#   --gitee-base URL  覆盖 Gitee 仓库地址（默认 https://gitee.com/gitrtcn/x-lang）
#   --no-path         不自动把安装目录写进 shell PATH
#   --print-sources   打印将要尝试的下载源后退出
#   -h, --help        帮助
#
# 环境变量:
#   XEN_INSTALL_DIR   覆盖安装目录
#   XEN_MIRRORS       镜像前缀列表（默认 ghfast.top / gh-proxy.com / ghproxy.net）
#   XEN_GITEE_REPO    Gitee 镜像仓库（默认 gitrtcn/x-lang）
#   XEN_GITEE_BASE    覆盖 Gitee 仓库基址（默认 https://gitee.com/<XEN_GITEE_REPO>）
#   XEN_GITEE_REF     资产所在分支/标签（默认 assets，由 CI 推送）
#   XEN_NO_GITEE      设为 1 时跳过 Gitee 源
#   XEN_TAG           覆盖 release 标签
#   XEN_CONNECT_TIMEOUT / XEN_MAX_TIME   网络超时（秒，默认 6 / 60）
#
# 发行版内容：x 语言二进制 + xen CLI（同一可执行文件 xen），可选 docs/。
# 安装后全局可用 `xen`（并注册 `x` 别名），运行 `xen help` 查看用法；
# 扩展全局指令由 xen 自身管理（xen cmd register ...）。
set -eu

TAG="${XEN_TAG:-latest}"
REPO="chinartcn/x-lang"
# TAG=latest 用 releases/latest/download/（跟随最新 release）；指定标签用 releases/download/<tag>
release_base() {
    if [ "$1" = latest ]; then
        echo "https://github.com/${REPO}/releases/latest/download"
    else
        echo "https://github.com/${REPO}/releases/download/$1"
    fi
}
BASE_URL="${XEN_BASE_URL:-$(release_base "$TAG")}"
MIRRORS="${XEN_MIRRORS:-https://ghfast.top/ https://gh-proxy.com/ https://ghproxy.net/}"
# Gitee 国内镜像：资产放在仓库 assets 分支的 dist/ 目录（CI 推送），无需 release 附件。
# 用分支而非 tag：GitHub→Gitee 的镜像同步会覆盖同名 tag，分支不受影响。
GITEE_REPO="${XEN_GITEE_REPO:-gitrtcn/x-lang}"
GITEE_BASE="${XEN_GITEE_BASE:-https://gitee.com/${GITEE_REPO}}"
GITEE_REF="${XEN_GITEE_REF:-assets}"
USE_GITEE=1
if [ "${XEN_NO_GITEE:-0}" = 1 ]; then USE_GITEE=0; fi
CONNECT_TIMEOUT="${XEN_CONNECT_TIMEOUT:-6}"
MAX_TIME="${XEN_MAX_TIME:-60}"
WITH_DOCS=0
NO_PATH=0
PRINT_SOURCES=0
PREFIX="${XEN_INSTALL_DIR:-}"
SYSTEM=0

usage() { sed -n '2,/^[^#]/p' "$0" | grep '^#' | sed 's/^# \?//'; }

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix)      PREFIX="${2:?--prefix 需要目录}"; shift ;;
        --system)      SYSTEM=1 ;;
        --with-docs)   WITH_DOCS=1 ;;
        --tag)         TAG="${2:?--tag 需要标签}"; BASE_URL="${XEN_BASE_URL:-$(release_base "$TAG")}"; shift ;;
        --mirrors)     MIRRORS="${2:?--mirrors 需要列表} $MIRRORS"; shift ;;
        --no-gitee)    USE_GITEE=0 ;;
        --gitee-base)  GITEE_BASE="${2:?--gitee-base 需要地址}"; USE_GITEE=1; shift ;;
        --no-path)     NO_PATH=1 ;;
        --print-sources) PRINT_SOURCES=1 ;;
        -h|--help)     usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

# assets 分支只承载 latest 的产物：指定其它 tag 且没显式给 XEN_GITEE_REF 时，
# 不要拿 Gitee 的资产冒充那个 tag（否则装了错版本）
if [ -z "${XEN_GITEE_REF:-}" ] && [ "$TAG" != latest ]; then USE_GITEE=0; fi

if [ -z "$PREFIX" ]; then
    if [ "$SYSTEM" = 1 ]; then PREFIX=/usr/local; else PREFIX="$HOME/.local"; fi
fi
BIN_DIR="$PREFIX/bin"

# ---- 平台检测：uname -m → release 资产名（与 CI 命名一致） ----
detect_libc() {
    if [ -n "${XEN_LIBC:-}" ]; then
        case "$XEN_LIBC" in glibc|bionic) echo "$XEN_LIBC"; return 0 ;; esac
    fi
    case "${PREFIX:-}" in *com.termux*) echo bionic; return 0 ;; esac
    if [ -e /system/bin ] || [ -e /system/bin/linker ] || [ -e /system/bin/linker64 ]; then
        echo bionic
    else
        echo glibc
    fi
}

arch_to_asset() {
    arch="$1"; libc="${2:-glibc}"; suffix=""
    [ "$libc" = bionic ] && suffix="-bionic"
    case "$arch" in
        x86_64|amd64)               echo "xen-linux-x86_64" ;;
        aarch64|arm64)              echo "xen-linux-aarch64${suffix}" ;;
        armv7l|armv7*|armv8l|armhf) echo "xen-linux-armv7${suffix}" ;;
        i386|i486|i586|i686)        echo "xen-linux-i686" ;;
        *) return 1 ;;
    esac
}

ARCH="$(uname -m)"
LIBC="$(detect_libc)"
ASSET="$(arch_to_asset "$ARCH" "$LIBC")" || {
    echo "错误: 不支持的 CPU 架构 $ARCH（支持 x86_64/aarch64/armv7l/i686）" >&2
    exit 1
}

# ---- 源顺序：Gitee 国内镜像 → 镜像前缀（用户指定在前）→ 官方 ----
# Gitee 仓库里的资产布局：<GITEE_BASE>/raw/<ref>/dist/<asset>（CI 推到 assets 分支）
build_urls() {
    suffix="$1"
    urls=""
    if [ "$USE_GITEE" = 1 ]; then
        urls="${GITEE_BASE}/raw/${GITEE_REF}/dist/${suffix}"
    fi
    for m in $MIRRORS; do
        case "$m" in */) ;; *) m="${m}/" ;; esac
        urls="$urls ${m}${BASE_URL}/${suffix}"
    done
    urls="$urls ${BASE_URL}/${suffix}"
    echo "$urls"
}

if [ "$PRINT_SOURCES" = 1 ]; then
    echo "平台: $ARCH / $LIBC -> $ASSET"
    echo "下载源:"
    for u in $(build_urls "${ASSET}.tar.gz"); do echo "  $u"; done
    exit 0
fi

for tool in curl tar sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || { echo "缺少依赖: $tool" >&2; exit 1; }
done

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

# 按源顺序下载，第一个成功者胜出
fetch() {
    name="$1"; out="$2"
    for u in $(build_urls "$name"); do
        echo "  → $u"
        if curl -fsSL --connect-timeout "$CONNECT_TIMEOUT" --max-time "$MAX_TIME" -o "$out" "$u"; then
            echo "  ✓ $name 下载成功"
            return 0
        fi
    done
    echo "  ✗ $name 所有来源均失败" >&2
    return 1
}

echo "== 安装 x 语言（xen）=="
echo "平台: $ARCH / $LIBC -> $ASSET"
echo "安装目录: $BIN_DIR"
echo "== 下载 ${ASSET}.tar.gz =="
fetch "${ASSET}.tar.gz" "$TMPDIR/${ASSET}.tar.gz" || exit 1
fetch "${ASSET}.tar.gz.sha256" "$TMPDIR/${ASSET}.tar.gz.sha256" || exit 1

echo "== 校验 SHA256 =="
if ! (cd "$TMPDIR" && sha256sum -c "${ASSET}.tar.gz.sha256" >/dev/null 2>&1); then
    echo "错误: SHA256 校验失败，文件可能被篡改或截断" >&2
    exit 1
fi
echo "  ✓ 校验通过"

tar -xzf "$TMPDIR/${ASSET}.tar.gz" -C "$TMPDIR"
if [ -x "$TMPDIR/xen" ]; then
    NEW_BIN="$TMPDIR/xen"
elif [ -x "$TMPDIR/lax" ]; then
    NEW_BIN="$TMPDIR/lax"   # 兼容旧命名
else
    echo "错误: 包里没有 xen 可执行文件" >&2
    exit 1
fi

mkdir -p "$BIN_DIR"
if [ -w "$BIN_DIR" ]; then
    install -m 0755 "$NEW_BIN" "$BIN_DIR/xen"
else
    echo "（$BIN_DIR 不可写，尝试 sudo）"
    sudo install -m 0755 "$NEW_BIN" "$BIN_DIR/xen"
fi
# `x` 短别名（xen = npm + node 合体；`x run` / `xen run` 等价）
ln -sf xen "$BIN_DIR/x" 2>/dev/null || true

# 可选：docs/
if [ "$WITH_DOCS" = 1 ]; then
    echo "== 安装 docs/ =="
    DOC_DIR="$PREFIX/share/xen"
    mkdir -p "$DOC_DIR" 2>/dev/null || sudo mkdir -p "$DOC_DIR"
    if fetch "xen-docs.tar.gz" "$TMPDIR/xen-docs.tar.gz"; then
        tar -xzf "$TMPDIR/xen-docs.tar.gz" -C "$TMPDIR"
        if [ -d "$TMPDIR/docs" ]; then
            rm -rf "$DOC_DIR/docs"
            cp -r "$TMPDIR/docs" "$DOC_DIR/docs" 2>/dev/null || sudo cp -r "$TMPDIR/docs" "$DOC_DIR/docs"
            echo "  ✓ 文档已装到 $DOC_DIR/docs"
        fi
    else
        echo "  ✗ 文档下载失败（跳过，语言本体已安装）"
    fi
fi

# 自动把 BIN_DIR 写进 shell PATH（已存在则跳过）
if [ "$NO_PATH" != 1 ]; then
    case ":$PATH:" in
        *":$BIN_DIR:"*) : ;;
        *)
            for rc in "$HOME/.zshenv" "$HOME/.profile" "$HOME/.bashrc"; do
                [ -f "$rc" ] || continue
                if ! grep -qF "$BIN_DIR" "$rc" 2>/dev/null; then
                    printf '\n# x 语言（xen）\nexport PATH="%s:$PATH"\n' "$BIN_DIR" >> "$rc"
                    echo "  ✓ 已写入 PATH 到 $rc"
                fi
            done
            export PATH="$BIN_DIR:$PATH"
            ;;
    esac
fi

echo "== 完成 =="
"$BIN_DIR/xen" version 2>/dev/null || true
echo
echo "全局指令已就绪：xen（别名 x）。常用命令："
echo "  xen run app.x        运行脚本"
echo "  xen init myapp       创建应用项目"
echo "  xen init mymod --module  创建模块"
echo "  xen pack build .     打包模块为 .xe"
echo "  xen install pkg.xe   安装 .xe 包"
echo "  xen build .          打包为独立可执行文件"
echo "  xen update           更新到最新 release"
echo "  xen help             完整帮助"
