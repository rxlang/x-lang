// cli_style.h - xen CLI 终端颜色
//
// 规则：非 TTY（管道 / 重定向）或设置了 NO_COLOR / TERM=dumb 时自动关闭颜色，
// 保证日志、CI、Windows 控制台不被 ANSI 转义序列污染。颜色只作用于 CLI 输出，
// 不进入编译器 / VM 的错误信息。
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

}  // namespace cli_style
