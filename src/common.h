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


// Swift 风格选择性 import 的声明种类：
//   import [import-kind] 模块名.符号名
// 既是语法标记（区别于 `import 模块.子模块`），也用于运行时校验导入符号的实际种类。
// `interface` / `concept` 是 x-lang 对 Swift `protocol` 的本地对应（protocol 同时接受两者）。
enum ImportKind : uint8_t {
    IK_CLASS = 0,
    IK_STRUCT,
    IK_ENUM,
    IK_PROTOCOL,
    IK_FUNC,
    IK_VAR,
    IK_LET,
    IK_TYPEALIAS,
    IK_INTERFACE,
    IK_CONCEPT,
    IK_NONE = 255,
};

inline bool importKindFromName(const std::string& n, uint8_t& out) {
    if (n == "class") { out = IK_CLASS; return true; }
    if (n == "struct") { out = IK_STRUCT; return true; }
    if (n == "enum") { out = IK_ENUM; return true; }
    if (n == "protocol") { out = IK_PROTOCOL; return true; }
    if (n == "func") { out = IK_FUNC; return true; }
    if (n == "var") { out = IK_VAR; return true; }
    if (n == "let") { out = IK_LET; return true; }
    if (n == "typealias") { out = IK_TYPEALIAS; return true; }
    if (n == "interface") { out = IK_INTERFACE; return true; }
    if (n == "concept") { out = IK_CONCEPT; return true; }
    return false;
}

inline bool isImportKindWord(const std::string& n) {
    uint8_t k;
    return importKindFromName(n, k);
}

inline const char* importKindName(uint8_t k) {
    switch (k) {
        case IK_CLASS: return "class";
        case IK_STRUCT: return "struct";
        case IK_ENUM: return "enum";
        case IK_PROTOCOL: return "protocol";
        case IK_FUNC: return "func";
        case IK_VAR: return "var";
        case IK_LET: return "let";
        case IK_TYPEALIAS: return "typealias";
        case IK_INTERFACE: return "interface";
        case IK_CONCEPT: return "concept";
        default: return "value";
    }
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

// ---------------------------------------------------------------- 统一位置账本
// 一份源码的「字节偏移 ↔ 码点偏移 ↔ 行列」映射只建一次，解析、诊断、sourcemap
// 与运行时插入符都从同一份账本取数，避免各算出不同的行列。
struct SourcePos {
    int line = 1;             // 1-based 行
    int col = 1;              // 1-based 列（按码点）
    int64_t offset = 0;       // 0-based 码点偏移
    int64_t byteOffset = 0;   // 0-based UTF-8 字节偏移
};

struct SourceLedger {
    std::vector<size_t> lineStarts;    // 各行起始字节偏移
    std::vector<uint32_t> charPrefix;  // 字节偏移 -> 其之前已开始的码点数
    std::vector<size_t> charBytes;     // 码点下标 -> 字节偏移（末尾附总字节数）
    size_t srcSize = 0;

    void build(const std::string& src) {
        lineStarts.clear();
        charBytes.clear();
        srcSize = src.size();
        lineStarts.push_back(0);
        charBytes.push_back(0);
        charPrefix.assign(src.size() + 1, 0);
        uint32_t cnt = 0;
        for (size_t i = 0; i < src.size(); i++) {
            unsigned char ch = (unsigned char)src[i];
            if (ch == '\n') lineStarts.push_back(i + 1);
            if ((ch & 0xC0) != 0x80) {
                if (cnt > 0) charBytes.push_back(i);
                cnt++;
            }
            charPrefix[i + 1] = cnt;
        }
        if (src.empty()) charBytes.clear();
    }

    size_t charCount() const { return charBytes.size(); }

    SourcePos atByte(size_t bytePos) const {
        if (bytePos > srcSize) bytePos = srcSize;
        auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), bytePos);
        size_t li = (size_t)(it - lineStarts.begin());
        if (li == 0) li = 1;
        SourcePos p;
        p.line = (int)li;
        size_t ls = lineStarts[li - 1];
        p.offset = (int64_t)charPrefix[bytePos];
        p.col = (int)(charPrefix[bytePos] - charPrefix[ls]) + 1;
        p.byteOffset = (int64_t)bytePos;
        return p;
    }

    SourcePos atChar(int64_t charIdx) const {
        if (charIdx < 0) charIdx = 0;
        size_t cidx = (size_t)charIdx;
        size_t nChars = charCount();
        if (cidx < nChars) {
            SourcePos p = atByte(charBytes[cidx]);
            p.offset = charIdx;
            return p;
        }
        // 越过末尾（EOF 之后的虚拟位置）：按行列继续递增一列，保持区间可比
        SourcePos p = atByte(srcSize);
        p.col = p.col + (int)(cidx - nChars);
        p.offset = charIdx;
        return p;
    }
};

} // namespace lax
