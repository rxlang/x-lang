#!/usr/bin/env bash
# update.sh - 更新仓库并下载与本机 CPU 匹配的最新预编译 xen
#
# 用法:
#   scripts/update.sh                 # git pull + 下载最新构建覆盖 build/native/xen
#   scripts/update.sh --check-only    # 只检查是否有新构建，不下载、不覆盖
#   scripts/update.sh --no-pull       # 不执行 git pull，仅下载构建
#   scripts/update.sh --force         # 即使本地已是该版本也重新下载
#   scripts/update.sh --show-sources  # 打印本次会使用的源顺序（不联网）
#   scripts/update.sh --reset-source  # 清除「上次可用源」记忆，回到官方优先
#   scripts/update.sh --self-test     # 仅自测架构映射，不联网
#   scripts/update.sh --test-mirrors  # 测试 GitHub 官方与各镜像的连通性
#
# 环境适配：
#   Termux / Android 自动改下 bionic 构建（glibc 二进制在 Android 上被 seccomp
#   以 SIGSYS 杀掉，静态/动态都跑不了）；其余平台下 glibc 构建。可用 LAX_LIBC
#   =glibc|bionic 强制指定。
#
# 构建一致性：下载后比对包内 BUILD_INFO.txt 的 commit 与源码 HEAD。release 资产
#   是同名覆盖的，CDN / 运营商代理可能缓存旧文件（连 .sha256 一起旧，校验仍通过），
#   因此不一致时会带一次性参数绕过缓存重下；仍不一致则提示 CI 尚未出包。
#
# 源选择（带记忆）：首次运行按「官方 → 镜像」回退，谁成功就把谁记到
#   ~/.cache/x-lang/source-cache；之后运行直接用它排在最前面，不再为已知不通
#   的官方源白等十几秒。记忆默认 6 小时过期，过期后重新从官方源试起。
#   官方源单次请求超时比镜像短（LAX_OFFICIAL_MAX_TIME），失败只留一行摘要。
# 可用环境变量调整：
#   LAX_MIRRORS           镜像前缀列表，空格分隔（默认 ghfast.top / gh-proxy.com / ghproxy.net）
#   LAX_GITEE_REPO        Gitee 国内镜像仓库（默认 gitrtcn/x-lang）
#   LAX_GITEE_BASE        覆盖 Gitee 基址（默认 https://gitee.com/<LAX_GITEE_REPO>）
#   LAX_GITEE_REF         资产所在分支/标签（默认 assets，由 CI 推送）
#   LAX_NO_GITEE=1        跳过 Gitee 源
#   LAX_CONNECT_TIMEOUT   连接超时秒数（默认 6）
#   LAX_MAX_TIME          镜像单次请求总超时秒数（默认 60）
#   LAX_OFFICIAL_MAX_TIME 官方源单次请求总超时秒数（默认 12）
#   LAX_GIT_TIMEOUT       git pull 超时秒数（默认 20）
#   LAX_GIT_LOW_TIME      git 低速判定秒数（默认 5，官方源卡住 5 秒就切镜像）
#   LAX_CACHE_TTL         源记忆有效期秒数（默认 21600 = 6 小时；0 = 禁用记忆）
#   LAX_LIBC              glibc|bionic 强制 libc 类型（默认自动检测）
#   LAX_DEBUG             1 = 打印网络失败的原始报错
#   LAX_BASE_URL / LAX_API_URL  覆盖官方地址（便于测试或自托管）
set -euo pipefail

REPO="chinartcn/x-lang"
RELEASE_TAG="latest"
BASE_URL="${LAX_BASE_URL:-https://github.com/${REPO}/releases/download/${RELEASE_TAG}}"
API_URL="${LAX_API_URL:-https://api.github.com/repos/${REPO}/releases/tags/${RELEASE_TAG}}"
read -r -a MIRRORS <<< "${LAX_MIRRORS:-https://ghfast.top/ https://gh-proxy.com/ https://ghproxy.net/}"
GITEE_REPO="${LAX_GITEE_REPO:-gitrtcn/x-lang}"
GITEE_BASE="${LAX_GITEE_BASE:-https://gitee.com/${GITEE_REPO}}"
GITEE_REF="${LAX_GITEE_REF:-assets}"
USE_GITEE=1
if [[ "${LAX_NO_GITEE:-0}" == "1" ]]; then USE_GITEE=0; fi
CONNECT_TIMEOUT="${LAX_CONNECT_TIMEOUT:-6}"
MAX_TIME="${LAX_MAX_TIME:-60}"
OFFICIAL_MAX_TIME="${LAX_OFFICIAL_MAX_TIME:-12}"
GIT_TIMEOUT="${LAX_GIT_TIMEOUT:-20}"
GIT_LOW_TIME="${LAX_GIT_LOW_TIME:-5}"
CACHE_TTL="${LAX_CACHE_TTL:-21600}"
DEBUG="${LAX_DEBUG:-0}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
BIN_PATH="${REPO_ROOT}/build/native/xen"
STATE_FILE="${REPO_ROOT}/.xen-build-commit"
CACHE_FILE="${XDG_CACHE_HOME:-$HOME/.cache}/x-lang/source-cache"

ORIG_ORIGIN=""          # 被临时改写的 remote.origin.url（中断时兜底恢复）
TMPDIR=""
DO_PULL=1
CHECK_ONLY=0
FORCE=0
SHOW_SOURCES=0
RESET_SOURCE=0

usage() { sed -n '2,/^[^#]/p' "$0" | grep '^#' | sed 's/^# \?//'; }

# 检测是否 bionic 环境（Termux / Android）。glibc 二进制在 Android 上会被
# seccomp 以 SIGSYS(Bad system call) 杀掉，静态/动态都不行，必须下 bionic 版。
detect_libc() {
    if [[ -n "${LAX_LIBC:-}" ]]; then
        case "$LAX_LIBC" in
            glibc|bionic) echo "$LAX_LIBC"; return 0 ;;
            *) echo "LAX_LIBC 只能是 glibc 或 bionic" >&2; return 1 ;;
        esac
    fi
    if [[ -n "${PREFIX:-}" && "$PREFIX" == *com.termux* ]] || \
       [[ "$(uname -o 2>/dev/null || true)" == "Android" ]] || \
       [[ -f /system/bin/linker64 || -f /system/bin/linker ]]; then
        echo "bionic"
    else
        echo "glibc"
    fi
}

# 把 uname -m + libc 类型映射到 CI 产物名（x86 无 bionic 版）
arch_to_asset() {
    local arch="$1" libc="${2:-glibc}" suffix=""
    [[ "$libc" == "bionic" ]] && suffix="-bionic"
    case "$arch" in
        x86_64|amd64)                echo "xen-linux-x86_64" ;;
        aarch64|arm64)               echo "xen-linux-aarch64${suffix}" ;;
        armv7l|armv7*|armv8l|armhf)  echo "xen-linux-armv7${suffix}" ;;
        i386|i486|i586|i686)         echo "xen-linux-i686" ;;
        *) return 1 ;;
    esac
}

self_test() {
    local got want fail=0 libc arch c
    # 每条：arch:libc:期望产物
    local cases=(
        "x86_64:glibc:xen-linux-x86_64"
        "aarch64:glibc:xen-linux-aarch64"
        "armv7l:glibc:xen-linux-armv7"
        "armv8l:glibc:xen-linux-armv7"
        "i686:glibc:xen-linux-i686"
        "aarch64:bionic:xen-linux-aarch64-bionic"
        "arm64:bionic:xen-linux-aarch64-bionic"
        "armv7l:bionic:xen-linux-armv7-bionic"
        "armv8l:bionic:xen-linux-armv7-bionic"
        "x86_64:bionic:xen-linux-x86_64"
    )
    for c in "${cases[@]}"; do
        arch="${c%%:*}"; c="${c#*:}"; libc="${c%%:*}"; want="${c#*:}"
        got="$(arch_to_asset "$arch" "$libc")"
        if [[ "$got" == "$want" ]]; then
            printf '  [PASS] %-10s/%-6s -> %s\n' "$arch" "$libc" "$got"
        else
            printf '  [FAIL] %-10s/%-6s -> %s (期望 %s)\n' "$arch" "$libc" "$got" "$want"
            fail=1
        fi
    done
    if arch_to_asset "mips64" >/dev/null 2>&1; then
        echo "  [FAIL] 未知架构未被拒绝"; fail=1
    else
        echo "  [PASS] 未知架构被正确拒绝"
    fi
    echo "当前机器: $(uname -m)/$(detect_libc) -> $(arch_to_asset "$(uname -m)" "$(detect_libc)")"
    exit "$fail"
}

# ---------------------------------------------------------------- 源记忆
# 记忆文件内容：kind=official|mirror / mirror=<前缀> / ts=<unix 秒>
CACHE_KIND=""
CACHE_MIRROR=""
CACHE_TS=0
SOURCE_ORDER=()

load_source_cache() {
    (( CACHE_TTL > 0 )) || return 0
    [[ -f "$CACHE_FILE" ]] || return 0
    local k v
    while IFS='=' read -r k v; do
        case "$k" in
            kind)   CACHE_KIND="$v" ;;
            mirror) CACHE_MIRROR="$v" ;;
            ts)     CACHE_TS="$v" ;;
        esac
    done < "$CACHE_FILE"
    if [[ "$CACHE_TS" =~ ^[0-9]+$ ]] && (( $(date +%s) - CACHE_TS > CACHE_TTL )); then
        CACHE_KIND=""; CACHE_MIRROR=""
    fi
    # 用户显式改了 LAX_MIRRORS：缓存的镜像可能已不在列表里，不再优先
    if [[ -n "${LAX_MIRRORS:-}" && "$CACHE_KIND" == "mirror" ]]; then
        CACHE_MIRROR=""
    fi
}

save_source_cache() {
    local kind="$1" mirror="${2:-}"
    (( CACHE_TTL > 0 )) || return 0
    mkdir -p "$(dirname "$CACHE_FILE")" 2>/dev/null || return 0
    { echo "kind=${kind}"; echo "mirror=${mirror}"; echo "ts=$(date +%s)"; } \
        > "$CACHE_FILE" 2>/dev/null || true
}

# 按记忆生成有序源列表：元素为 "official" / "gitee" / 镜像前缀
build_source_order() {
    local p
    SOURCE_ORDER=()
    # Gitee 国内镜像优先（资产在仓库 assets 分支的 dist/ 目录，CI 推送）
    if [[ "$USE_GITEE" == 1 ]]; then SOURCE_ORDER+=("gitee"); fi
    if [[ "$CACHE_KIND" == "mirror" && "$CACHE_MIRROR" != "gitee" ]]; then
        if [[ -n "$CACHE_MIRROR" ]]; then SOURCE_ORDER+=("$CACHE_MIRROR"); fi
        for p in "${MIRRORS[@]}"; do
            [[ "$p" == "$CACHE_MIRROR" ]] || SOURCE_ORDER+=("$p")
        done
        SOURCE_ORDER+=("official")
    else
        for p in "${MIRRORS[@]}"; do SOURCE_ORDER+=("$p"); done
        SOURCE_ORDER+=("official")
    fi
    (( ${#SOURCE_ORDER[@]} > 0 )) || SOURCE_ORDER=("official")
}

# 某个源成功了 → 记下来（下次直接用它）
promote_source() {
    local src="$1"
    if [[ "$src" == "official" ]]; then
        [[ "$CACHE_KIND" == "official" ]] && return 0
        CACHE_KIND="official"; CACHE_MIRROR=""
        save_source_cache official ""
    else
        [[ "$CACHE_KIND" == "mirror" && "$CACHE_MIRROR" == "$src" ]] && return 0
        CACHE_KIND="mirror"; CACHE_MIRROR="$src"
        save_source_cache mirror "$src"
    fi
}

source_label() {
    case "$1" in
        official) echo "官方源" ;;
        gitee)    echo "Gitee 国内镜像" ;;
        *)        echo "镜像 $1" ;;
    esac
}

source_url() {
    local src="$1" url="$2" f
    case "$src" in
        official) echo "$url" ;;
        gitee)
            # Gitee 资产布局：<base>/raw/<ref>/dist/<文件名>（丢弃 ?no-cache 之类的查询串）
            f="${url##*/}"; f="${f%%\?*}"
            echo "${GITEE_BASE}/raw/${GITEE_REF}/dist/${f}"
            ;;
        *) echo "${src}${url}" ;;
    esac
}

# 官方源超时更短（已知常不通，别耽误时间）；镜像给足下载时间
source_max_time() {
    case "$1" in
        official) echo "$OFFICIAL_MAX_TIME" ;;
        gitee)    echo "$MAX_TIME" ;;
        *)        echo "$MAX_TIME" ;;
    esac
}

# 从失败日志里摘一句人话（默认不外泄完整 fatal 文本）
short_err() {
    local f="$1" line
    line="$(grep -m1 -E 'fatal|error|Failed|失败' "$f" 2>/dev/null || true)"
    [[ -z "$line" ]] && line="$(tail -n 1 "$f" 2>/dev/null || true)"
    line="$(printf '%s' "$line" | tr -s ' ' | cut -c1-90)"
    if [[ -z "$line" ]]; then echo "超时/无法连接"; else echo "$line"; fi
}

# 测试官方与各镜像连通性（取一个小文件，正好验证 release 资源是否真的能拿）
test_mirrors() {
    local probe="${BASE_URL}/xen-linux-x86_64.tar.gz.sha256" src target code
    echo "== 连通性测试（源记忆: $(describe_cache)） =="
    for src in "${SOURCE_ORDER[@]}"; do
        target="$(source_url "$src" "$probe")"
        printf '  %-30s : ' "$(source_label "$src")"
        code="$(curl -fsSL --connect-timeout "$CONNECT_TIMEOUT" \
                 --max-time "$(source_max_time "$src")" -o /dev/null \
                 -w '%{http_code}' "$target" 2>/dev/null || true)"
        if [[ "$code" == "200" ]]; then
            echo "OK"
        elif [[ -n "$code" ]]; then
            echo "HTTP $code"
        else
            echo "超时/失败"
        fi
    done
}

describe_cache() {
    if [[ "$CACHE_KIND" == "mirror" && "$CACHE_MIRROR" == "gitee" ]]; then
        echo "Gitee 镜像优先"
    elif [[ "$CACHE_KIND" == "mirror" && -n "$CACHE_MIRROR" ]]; then
        echo "镜像优先 ${CACHE_MIRROR}"
    elif [[ "$CACHE_KIND" == "official" ]]; then
        echo "官方优先"
    else
        echo "未记录（默认官方优先）"
    fi
}

print_sources() {
    local src i=0
    echo "== 源顺序（记忆: $(describe_cache)） =="
    for src in "${SOURCE_ORDER[@]}"; do
        i=$((i + 1))
        printf '  %d. %s\n' "$i" "$(source_label "$src")"
    done
    echo "记忆文件: ${CACHE_FILE}（LAX_CACHE_TTL=${CACHE_TTL}s，0 表示不用记忆）"
}

# ---------------------------------------------------------------- 网络访问
# 通用下载：按源顺序尝试；$1=URL $2=输出文件 $3=描述
fetch_file() {
    local url="$1" out="$2" desc="$3" src target log err
    log="$(mktemp)"
    for src in "${SOURCE_ORDER[@]}"; do
        target="$(source_url "$src" "$url")"
        echo "  → $(source_label "$src"): ${target}"
        if curl -fL --connect-timeout "$CONNECT_TIMEOUT" \
             --max-time "$(source_max_time "$src")" -o "$out" "$target" >"$log" 2>&1; then
            echo "  ✓ ${desc}下载成功（$(source_label "$src")）"
            promote_source "$src"
            rm -f "$log"
            return 0
        fi
        err="$(short_err "$log")"
        [[ "$DEBUG" == "1" ]] && err="${err} ｜ $(tail -n 1 "$log" 2>/dev/null)"
        echo "  ✗ $(source_label "$src")不可用：${err}"
        rm -f "$out"
    done
    rm -f "$log"
    local where="官方 + ${#MIRRORS[@]} 个镜像"
    if [[ "$USE_GITEE" == 1 ]]; then where="Gitee + ${where}"; fi
    echo "  ✗ ${desc}：所有来源均失败（${where}）" >&2
    return 1
}

# 绕过 CDN / 运营商代理缓存重新下载：URL 追加一次性参数 + no-cache 头。
# 用于「服务端已发布新构建，本地却拿到旧文件」这种缓存穿透失败的情况。
fetch_file_nocache() {
    local url="$1" out="$2" desc="$3" src target log err sep cb
    log="$(mktemp)"
    for src in "${SOURCE_ORDER[@]}"; do
        cb="cb=$(date +%s)-${RANDOM}"
        target="$(source_url "$src" "$url")"
        case "$target" in *"?"*) sep="&" ;; *) sep="?" ;; esac
        target="${target}${sep}${cb}"
        echo "  → $(source_label "$src")（已加缓存穿透参数）"
        if curl -fL --connect-timeout "$CONNECT_TIMEOUT" \
             --max-time "$(source_max_time "$src")" \
             -H 'Cache-Control: no-cache' -H 'Pragma: no-cache' \
             -o "$out" "$target" >"$log" 2>&1; then
            echo "  ✓ ${desc}下载成功（$(source_label "$src")）"
            promote_source "$src"
            rm -f "$log"
            return 0
        fi
        err="$(short_err "$log")"
        [[ "$DEBUG" == "1" ]] && err="${err} ｜ $(tail -n 1 "$log" 2>/dev/null)"
        echo "  ✗ $(source_label "$src")不可用：${err}"
        rm -f "$out"
    done
    rm -f "$log"
    return 1
}

# 从构建包里读出编译时的 commit（不解压二进制）
read_build_commit() {
    local tgz="$1" dir
    dir="$(mktemp -d)"
    if ! tar -xzf "$tgz" -C "$dir" BUILD_INFO.txt 2>/dev/null; then
        rm -rf "$dir"
        return 0
    fi
    grep '^commit=' "$dir/BUILD_INFO.txt" 2>/dev/null | cut -d= -f2 || true
    rm -rf "$dir"
}

# API 查询：优先 gh（有认证、不受匿名限流）→ 之后按源顺序
fetch_json() {
    local url="$1" out="$2" api_path src target log err
    if command -v gh >/dev/null 2>&1; then
        api_path="${url#https://api.github.com/}"
        if timeout "$MAX_TIME" gh api "$api_path" >"$out" 2>/dev/null && [[ -s "$out" ]]; then
            echo "  ✓ API 来源: gh（已认证）"
            return 0
        fi
    fi
    log="$(mktemp)"
    for src in "${SOURCE_ORDER[@]}"; do
        # Gitee 镜像不提供 GitHub API，只有资产下载
        if [[ "$src" == "gitee" ]]; then continue; fi
        target="$(source_url "$src" "$url")"
        echo "  → API $(source_label "$src"): ${target}"
        if curl -fsSL --connect-timeout "$CONNECT_TIMEOUT" \
             --max-time "$(source_max_time "$src")" -o "$out" "$target" >"$log" 2>&1 && \
           [[ -s "$out" ]]; then
            echo "  ✓ API 来源: $(source_label "$src")"
            promote_source "$src"
            rm -f "$log"
            return 0
        fi
        err="$(short_err "$log")"
        echo "  ✗ API $(source_label "$src")不可用：${err}"
    done
    rm -f "$log"
    echo "  ✗ API：gh / 官方 / 所有镜像均失败" >&2
    return 1
}

# git pull：单个源，输出进日志（失败才摘要，不再刷 fatal 原文）
git_pull_once() {
    local log="$1"
    local low=(-c http.lowSpeedLimit=1024 -c "http.lowSpeedTime=${GIT_LOW_TIME}")
    if command -v timeout >/dev/null 2>&1; then
        GIT_TERMINAL_PROMPT=0 timeout "$GIT_TIMEOUT" git "${low[@]}" pull --ff-only >"$log" 2>&1
    else
        GIT_TERMINAL_PROMPT=0 git "${low[@]}" pull --ff-only >"$log" 2>&1
    fi
}

git_pull_with_fallback() {
    cd "$REPO_ROOT"
    local orig_url src mirror_url log err
    orig_url="$(git config --get remote.origin.url || echo "https://github.com/${REPO}")"
    log="$(mktemp)"
    for src in "${SOURCE_ORDER[@]}"; do
        if [[ "$src" == "official" ]]; then
            echo "  → 官方源: ${orig_url}"
            git remote set-url origin "$orig_url"
        elif [[ "$src" == "gitee" ]]; then
            # Gitee 镜像仓库（源码与 GitHub 同步，pub 可直接匿名拉取）
            mirror_url="https://gitee.com/${GITEE_REPO}.git"
            echo "  → $(source_label "$src"): ${mirror_url}"
            ORIG_ORIGIN="$orig_url"
            git remote set-url origin "$mirror_url"
        else
            case "$orig_url" in
                https://github.com/*) mirror_url="${src}${orig_url}" ;;
                git@github.com:*)     mirror_url="${src}https://github.com/${orig_url#git@github.com:}" ;;
                *)                    mirror_url="${src}https://github.com/${REPO}" ;;
            esac
            echo "  → $(source_label "$src"): ${mirror_url}"
            ORIG_ORIGIN="$orig_url"
            git remote set-url origin "$mirror_url"
        fi
        if git_pull_once "$log"; then
            git remote set-url origin "$orig_url"
            ORIG_ORIGIN=""
            echo "  ✓ 源码已通过$(source_label "$src")更新"
            promote_source "$src"
            rm -f "$log"
            return 0
        fi
        err="$(short_err "$log")"
        [[ "$DEBUG" == "1" ]] && err="${err} ｜ $(tail -n 2 "$log" 2>/dev/null | tr '\n' ' ')"
        echo "  ✗ $(source_label "$src")不可用：${err}（已用 ${GIT_TIMEOUT}s 上限 / 低速 ${GIT_LOW_TIME}s 判定）"
    done
    git remote set-url origin "$orig_url"
    ORIG_ORIGIN=""
    rm -f "$log"
    echo "  ✗ git pull：官方与所有镜像均失败" >&2
    return 1
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --check-only)   CHECK_ONLY=1 ;;
        --no-pull)      DO_PULL=0 ;;
        --force)        FORCE=1 ;;
        --show-sources) SHOW_SOURCES=1 ;;
        --reset-source) RESET_SOURCE=1 ;;
        --self-test)    self_test ;;
        --test-mirrors) TEST_MIRRORS=1 ;;
        -h|--help)      usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

cleanup() {
    [[ -n "${TMPDIR:-}" && -d "${TMPDIR:-}" ]] && rm -rf "$TMPDIR"
    if [[ -n "${ORIG_ORIGIN:-}" ]]; then
        git -C "$REPO_ROOT" remote set-url origin "$ORIG_ORIGIN" 2>/dev/null || true
    fi
}
trap cleanup EXIT

for tool in curl tar sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || { echo "缺少依赖: $tool" >&2; exit 1; }
done

if (( RESET_SOURCE )); then
    rm -f "$CACHE_FILE"
    CACHE_KIND=""; CACHE_MIRROR=""; CACHE_TS=0
    echo "已清除源记忆: ${CACHE_FILE}"
    (( SHOW_SOURCES )) || exit 0
fi

load_source_cache
build_source_order

if (( SHOW_SOURCES )); then
    print_sources
    exit 0
fi
if [[ "${TEST_MIRRORS:-0}" == "1" ]]; then
    test_mirrors
    exit 0
fi

ARCH="$(uname -m)"
LIBC="$(detect_libc)" || exit 1
ASSET="$(arch_to_asset "$ARCH" "$LIBC")" || {
    echo "不支持的 CPU 架构: $ARCH（支持的架构: x86_64/aarch64/armv7l/armv8l/i686）" >&2
    exit 1
}
# 状态文件按 libc 区分：从 glibc 切到 bionic 时强制重新下载（旧的坏二进制不能复用）
STATE_FILE="${REPO_ROOT}/.xen-build-commit-${LIBC}"
echo "== 架构: $ARCH / $LIBC -> $ASSET =="
echo "== 网络源: $(describe_cache) =="

# ---- 1. 更新源码 ----
if (( DO_PULL )); then
    echo "== 更新源码 =="
    BEFORE="$(git rev-parse HEAD)"
    if ! git_pull_with_fallback; then
        echo "警告: 源码更新失败，继续尝试下载预编译构建" >&2
    fi
    AFTER="$(git rev-parse HEAD)"
    if [[ "$BEFORE" != "$AFTER" ]]; then
        echo "仓库已更新: ${BEFORE:0:7} -> ${AFTER:0:7}"
    else
        echo "源码已是最新 (${AFTER:0:7})"
    fi
fi

LOCAL_COMMIT="$(cat "$STATE_FILE" 2>/dev/null || echo '')"

# ---- 2. 本地已装构建 == 当前源码 → 不必联网 ----
HEAD_COMMIT="$(git rev-parse HEAD 2>/dev/null || echo '')"
if (( ! FORCE )) && [[ -n "$LOCAL_COMMIT" && -n "$HEAD_COMMIT" ]] && \
   [[ "$HEAD_COMMIT" == "$LOCAL_COMMIT"* ]] && [[ -x "$BIN_PATH" ]]; then
    echo "== 完成（无需下载）=="
    echo "本地构建已是当前源码 (${LOCAL_COMMIT:0:12})，跳过网络请求（--force 可强制重下）"
    echo "二进制: $BIN_PATH"
    "$BIN_PATH" version 2>/dev/null || true
    exit 0
fi

# ---- 3. 检查更新 ----
check_update() {
    local tmpjson remote_commit=""
    tmpjson="$(mktemp)"
    if ! fetch_json "$API_URL" "$tmpjson"; then
        rm -f "$tmpjson"
        return 2
    fi
    remote_commit="$(python3 -c '
import json, re, sys
try:
    d = json.load(open(sys.argv[1]))
except Exception:
    sys.exit(0)
body = d.get("body") or ""
m = re.search(r"commit\s+[`\s]*([0-9a-f]{7,40})", body, re.I)
print(m.group(1) if m else "")
' "$tmpjson" 2>/dev/null || true)"

    rm -f "$tmpjson"
    if [[ -z "$remote_commit" ]]; then
        echo "无法从 release notes 解析 commit，跳过版本比较"
        return 0
    fi
    echo "最新构建 commit : ${remote_commit:0:12}"
    echo "本地构建 commit : ${LOCAL_COMMIT:-（未安装预编译版）}"
    if [[ -n "$LOCAL_COMMIT" && "$remote_commit" == "$LOCAL_COMMIT"* ]]; then
        echo "结果: 已是最新构建，无需下载"
        return 0
    fi
    echo "结果: 有新构建可下载"
    return 1
}

if (( CHECK_ONLY )); then
    check_update || true
    exit 0
fi

# ---- 4. 下载并校验 ----
TMPDIR="$(mktemp -d)"

echo "== 下载 ${ASSET} =="
fetch_file "${BASE_URL}/${ASSET}.tar.gz" "${TMPDIR}/${ASSET}.tar.gz" "构建包" || exit 1
fetch_file "${BASE_URL}/${ASSET}.tar.gz.sha256" "${TMPDIR}/${ASSET}.tar.gz.sha256" "校验文件" || exit 1

echo "== 校验 SHA256 =="
if ! (cd "$TMPDIR" && sha256sum -c "${ASSET}.tar.gz.sha256"); then
    echo "  ✗ 校验失败：下载内容与 .sha256 不符（可能是代理截断），请重试" >&2
    exit 1
fi

echo "== 解压并检查版本 =="
tar -xzf "${TMPDIR}/${ASSET}.tar.gz" -C "$TMPDIR" xen BUILD_INFO.txt
REMOTE_COMMIT="$(grep '^commit=' "$TMPDIR/BUILD_INFO.txt" | cut -d= -f2 || true)"

# ---- 4.5 构建是否真的对应当前源码 ----
# 坑：release 资产是「同名覆盖」的，而 github.com/releases/download 会 302 到 CDN，
# 中间任何一层（CDN / 运营商 / 公司代理）都可能缓存着旧文件，连 .sha256 也是旧的，
# 所以 SHA256 校验通过 ≠ 拿到了新构建。这里用 BUILD_INFO 里的 commit 做最终判定。
EXPECT_COMMIT="$(git -C "$REPO_ROOT" rev-parse HEAD 2>/dev/null || echo '')"
if [[ -n "$EXPECT_COMMIT" && -n "$REMOTE_COMMIT" && "$REMOTE_COMMIT" != "$EXPECT_COMMIT"* ]]; then
    echo "  下载到的构建 ${REMOTE_COMMIT:0:7} 与源码 ${EXPECT_COMMIT:0:7} 不一致"
    echo "  疑似被 CDN/代理缓存了旧文件，绕过缓存重新下载…"
    RETRY_DIR="${TMPDIR}/retry"
    mkdir -p "$RETRY_DIR"
    if fetch_file_nocache "${BASE_URL}/${ASSET}.tar.gz" "${RETRY_DIR}/${ASSET}.tar.gz" "构建包" &&
       fetch_file_nocache "${BASE_URL}/${ASSET}.tar.gz.sha256" "${RETRY_DIR}/${ASSET}.tar.gz.sha256" "校验文件"; then
        if (cd "$RETRY_DIR" && sha256sum -c "${ASSET}.tar.gz.sha256" >/dev/null 2>&1); then
            NEW_COMMIT="$(read_build_commit "${RETRY_DIR}/${ASSET}.tar.gz")"
            if [[ -n "$NEW_COMMIT" ]]; then
                tar -xzf "${RETRY_DIR}/${ASSET}.tar.gz" -C "$TMPDIR" xen BUILD_INFO.txt
                REMOTE_COMMIT="$NEW_COMMIT"
                echo "  ✓ 重新下载后构建版本: ${REMOTE_COMMIT:0:12}"
            fi
        else
            echo "  ✗ 重新下载的包 SHA256 校验失败，沿用先前的包"
        fi
    fi
    if [[ "$REMOTE_COMMIT" != "$EXPECT_COMMIT"* ]]; then
        echo "  仍为 ${REMOTE_COMMIT:0:7}：服务端可能还没发布该提交的构建"
        echo "  （CI 推送后通常 2~5 分钟出包，稍后重跑本脚本即可）"
    fi
fi

if (( ! FORCE )) && [[ -n "$LOCAL_COMMIT" && -n "$REMOTE_COMMIT" && "$REMOTE_COMMIT" == "$LOCAL_COMMIT"* && -x "$BIN_PATH" ]]; then
    echo "本地已是最新可用构建 (${REMOTE_COMMIT:0:7})，跳过覆盖（用 --force 强制）"
    if [[ -n "$EXPECT_COMMIT" && "$REMOTE_COMMIT" != "$EXPECT_COMMIT"* ]]; then
        echo "提示: 该构建对应 ${REMOTE_COMMIT:0:7}，源码为 ${EXPECT_COMMIT:0:7}（等 CI 出包后再跑一次）"
    fi
    exit 0
fi

# ---- 5. 覆盖本地二进制 ----
mkdir -p "$(dirname "$BIN_PATH")"
install -m 0755 "${TMPDIR}/xen" "$BIN_PATH"
[[ -n "$REMOTE_COMMIT" ]] && echo "$REMOTE_COMMIT" > "$STATE_FILE"

echo "== 完成 =="
echo "二进制: $BIN_PATH"
echo "构建版本: ${REMOTE_COMMIT:0:12}"
if [[ -n "$EXPECT_COMMIT" && "$REMOTE_COMMIT" != "$EXPECT_COMMIT"* ]]; then
    echo "提示: 该构建对应 ${REMOTE_COMMIT:0:7}，源码为 ${EXPECT_COMMIT:0:7}"
    echo "      源码比构建新（CI 可能仍在构建），出包后重跑本脚本即可"
fi
# 自检：装好的二进制自报的 commit 是否与包内 BUILD_INFO 一致。
# BUILD_INFO 说什么是一回事，文件有没有真被换掉是另一回事（BIN_PATH 指错、
# 旧文件没覆盖、或 PATH 上还有另一个 xen 时，这一行立刻暴露）。
SELF_COMMIT="$("$BIN_PATH" version 2>/dev/null | sed -n 's/^构建: \([0-9a-f]\{7,40\}\).*/\1/p' | head -1)"
if [[ -n "$SELF_COMMIT" && -n "$REMOTE_COMMIT" ]]; then
    if [[ "$REMOTE_COMMIT" == "$SELF_COMMIT"* ]]; then
        echo "自检: 二进制自报构建 ${SELF_COMMIT} ✓"
    else
        echo "⚠ 自检异常: 二进制自报 ${SELF_COMMIT}，包内记录 ${REMOTE_COMMIT:0:7}" >&2
    fi
fi
"$BIN_PATH" version 2>/dev/null || true
