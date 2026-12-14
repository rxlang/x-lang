// cli_style.h - xen CLI 终端颜色
//
// 规则：非 TTY（管道 / 重定向）或设置了 NO_COLOR / TERM=dumb 时自动关闭颜色，
// 保证日志、CI、Windows 控制台不被 ANSI 转义序列污染。
//
// 语义化输出 helper（err/warn/hint/note/ok 等）给"错误/警告/提示/成功"标签上色，
// 消息正文原样输出。所有 helper 自动按目标流判断是否上色，调用方无需关心。
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <unistd.h>

namespace cli_style {

constexpr const char* RESET  = "\033[0m";
constexpr const char* BOLD   = "\033[1m";
constexpr const char* DIM    = "\033[2m";
constexpr const char* RED    = "\033[31m";
constexpr const char* GREEN  = "\033[32m";
constexpr const char* YELLOW = "\033[33m";
constexpr const char* CYAN   = "\033[36m";
constexpr const char* GRAY   = "\033[90m";

inline bool enabled(FILE* f) {
    if (getenv("NO_COLOR")) return false;                       // https://no-color.org
    const char* term = getenv("TERM");
    if (term && std::strcmp(term, "dumb") == 0) return false;
    return isatty(fileno(f)) != 0;
}

// 需要颜色时返回转义码，否则返回空串（可直接用于 printf 的 %s）
inline const char* c(FILE* f, const char* code) {
    return enabled(f) ? code : "";
}

// ---- 语义化输出 helper ----
// 统一格式：<着色标签> <消息>。标签上色，正文原样；前缀文字与旧版保持一致
// （"错误:"/"警告:"/"提示:"），保证脚本 grep 与非 TTY 行为不变。

namespace detail {
inline void labeled(FILE* f, const char* label, const char* labelCode,
                    const char* fmt, va_list ap) {
    fputs(c(f, labelCode), f);
    fputs(c(f, BOLD), f);
    fputs(label, f);
    fputs(c(f, RESET), f);
    fputc(' ', f);
    vfprintf(f, fmt, ap);
}
}  // namespace detail

// 错误（红）→ stderr
inline void err(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    detail::labeled(stderr, "错误:", RED, fmt, ap);
    va_end(ap);
}
// 编译错误（红）→ stderr
inline void cerr(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    detail::labeled(stderr, "编译错误:", RED, fmt, ap);
    va_end(ap);
}
// 警告（黄）→ stderr
inline void warn(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    detail::labeled(stderr, "警告:", YELLOW, fmt, ap);
    va_end(ap);
}
// 提示（青）→ stderr
inline void hint(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    detail::labeled(stderr, "提示:", CYAN, fmt, ap);
    va_end(ap);
}
// 进度/信息（暗色前缀符号 ›）→ stderr，用于"下载 xxx""sha256 校验通过"等。
// 无颜色时不输出符号，保证非 TTY 下的输出与旧版逐字节一致。
inline void note(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    if (enabled(stderr)) {
        fputs(DIM, stderr);
        fputs("› ", stderr);
        fputs(RESET, stderr);
    }
    vfprintf(stderr, fmt, ap);
}
// 成功（绿勾）→ stdout，用于"已打包/已安装/已发布"等。
// 无颜色时不输出勾号，保证非 TTY 下的输出与旧版逐字节一致。
inline void ok(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    if (enabled(stdout)) {
        fputs(GREEN, stdout);
        fputs(BOLD, stdout);
        fputs("✓ ", stdout);
        fputs(RESET, stdout);
    }
    vfprintf(stdout, fmt, ap);
}

}  // namespace cli_style
