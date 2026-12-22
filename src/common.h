// common.h - x-lang 基础定义与工具
#pragma once
#include <cstdint>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cctype>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <memory>
#include <stdexcept>
#include <sstream>
#include <functional>
#include <algorithm>
#include <initializer_list>
#include <variant>
#include <type_traits>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>

namespace lax {

// 跨平台 fmod。
// 32 位 x86 的 glibc 静态 libm.a 里没有 double 版 fmod 符号（只有 fmodl 与内部的
// __ieee754_fmod），静态链接 i686 构建时会 undefined reference to `fmod'。
// long double 精度不低于 double，用 fmodl 桥接在语义与结果上完全一致。
inline double laxFmod(double x, double y) {
#if defined(__i386__)
    return (double)fmodl((long double)x, (long double)y);
#else
    return std::fmod(x, y);
#endif
}


// 语言级错误（带位置信息）
struct XError : std::runtime_error {
    std::string filename;
    int line = 0, col = 0;
    std::string via;        // 该文件是由谁导入的（"agent.x:3"），编译子模块出错时填写
    XError(const std::string& msg, const std::string& file = "", int l = 0, int c = 0)
        : std::runtime_error(msg), filename(file), line(l), col(c) {}
};

// 未被任何 try/except 接住的 x-lang 异常（顶层打印用）
struct UncaughtException : XError {
    UncaughtException(const std::string& msg, const std::string& file = "", int l = 0, int c = 0)
        : XError(msg, file, l, c) {}
};

// 运行时错误（在 VM 中抛出，携带回溯）
struct RuntimeError : XError {
    RuntimeError(const std::string& msg, const std::string& file = "", int l = 0, int c = 0)
        : XError(msg, file, l, c) {}
};

// 生成器耗尽信号（内部专用，不会呈现给脚本）。
// 必须与 RuntimeError 区分开：过去 OP_AWAIT / 迭代器用 `catch (XError&)`
// 冒充 StopIteration，结果生成器体内真实的 RuntimeError 被当成"迭代结束"
// 静默吞掉（for 循环悄悄少跑几轮，await 返回旧值）。
struct StopIterationSignal : RuntimeError {
    StopIterationSignal() : RuntimeError("StopIteration") {}
};

// 工具：字符串格式化
template <typename... Args>
std::string strfmt(Args&&... args) {
    std::ostringstream os;
    (os << ... << std::forward<Args>(args));
    return os.str();
}

// JSON 字符串转义（用于 lax ast 输出）
inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else out += (char)c;
        }
    }
    return out;
}

// UTF-8 码点推进：给定码点起始字节偏移 i，返回下一个码点的起始偏移。
// 非法/孤立的续字节或截断的多字节序列按单字节推进，避免死循环与越界读取。
inline size_t utf8Next(const std::string& s, size_t i) {
    if (i >= s.size()) return s.size();
    unsigned char c = (unsigned char)s[i];
    size_t extra = 0;
    if ((c & 0xE0) == 0xC0) extra = 1;
    else if ((c & 0xF0) == 0xE0) extra = 2;
    else if ((c & 0xF8) == 0xF0) extra = 3;
    else return i + 1;   // ASCII 或孤立续字节
    if (i + 1 + extra > s.size()) return i + 1;   // 尾部截断
    for (size_t k = 1; k <= extra; k++)
        if (((unsigned char)s[i + k] & 0xC0) != 0x80) return i + 1;   // 非法续字节
    return i + 1 + extra;
}

inline size_t utf8CharCount(const std::string& s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size(); i = utf8Next(s, i)) n++;
    return n;
}

inline std::vector<std::string> utf8Chars(const std::string& s) {
    std::vector<std::string> out;
    for (size_t i = 0; i < s.size();) {
        size_t j = utf8Next(s, i);
        out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

// 码点下标 → 字节偏移。下标超出范围时夹到 [0, 字节长度]。
// 语义：charIndex 是「第几个码点」，与 len() / 切片 / match.start() 同一口径。
inline size_t utf8ByteOffset(const std::string& s, int64_t charIndex) {
    if (charIndex <= 0) return 0;
    size_t i = 0;
    for (int64_t n = 0; n < charIndex && i < s.size(); n++) i = utf8Next(s, i);
    return i;
}

// 字节偏移 → 码点下标（落在多字节序列中间时返回该字符的起始码点下标）。
inline size_t utf8CharIndex(const std::string& s, size_t byteOffset) {
    if (byteOffset == 0) return 0;
    size_t i = 0, n = 0;
    while (i < s.size() && i < byteOffset) {
        i = utf8Next(s, i);
        n++;
    }
    return n;
}

} // namespace lax
