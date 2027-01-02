// lexer.cpp - x-lang 分词器实现
#include "lexer.h"
#include <cerrno>
#include <cstdlib>

namespace lax {

// 从字节序列 pos 处解码一个 UTF-8 字符（用于把非 ASCII 字符的可读原文与码点
// 放进错误消息）。非法序列按单字节处理，保证报错路径绝不抛异常。
static void decodeUtf8CharAt(const std::string& s, size_t pos, std::string& out, uint32_t& cp) {
    unsigned char c = pos < s.size() ? (unsigned char)s[pos] : 0;
    if (c < 0x80) { out.assign(1, (char)c); cp = c; return; }
    size_t extra = 0;
    uint32_t v = 0;
    if ((c & 0xE0) == 0xC0) { extra = 1; v = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { extra = 2; v = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { extra = 3; v = c & 0x07; }
    else { out.assign(1, (char)c); cp = c; return; }
    if (pos + extra >= s.size()) { out.assign(1, (char)c); cp = c; return; }
    for (size_t k = 1; k <= extra; k++) {
        unsigned char cc = (unsigned char)s[pos + k];
        if ((cc & 0xC0) != 0x80) { out.assign(1, (char)c); cp = c; return; }
        v = (v << 6) | (cc & 0x3F);
    }
    out = s.substr(pos, extra + 1);
    cp = v;
}

static const std::vector<std::string> KEYWORDS = {
    "import", "from", "def", "class", "interface", "enum",
    "if", "elif", "else", "for", "while", "with", "in", "is", "not",
    "and", "or", "pass", "break", "continue", "return", "yield",
    "lambda", "match", "case", "global", "nonlocal", "assert",
    "when", "unless", "until",
    "True", "False", "None", "Object", "as",
    // 新特性关键字
    "async", "await", "go", "defer", "select", "chan", "implements",
    "satisfies", "instanceof", "switch", "concept", "constexpr",
    // macro / extend 是语句起始形式的上下文关键字，不作为保留字（可用作标识符）
    // 异常处理
    "try", "except", "finally", "raise",
    // 删除语句
    "del",
    // 全局指令注册（xen_cmd）
    "xen_cmd",
};

bool isKeyword(const std::string& s) {
    for (auto& k : KEYWORDS) if (k == s) return true;
    return false;
}

Lexer::Lexer(const std::string& src, const std::string& filename)
    : src(src), filename(filename) {}

void Lexer::skipSpacesAndComments() {
    while (!atEof()) {
        char c = cur();
        if (c == ' ' || c == '\t' || c == '\r') { advance(); continue; }
        if (c == '#') { while (!atEof() && cur() != '\n') advance(); continue; }
        break;
    }
}

// 解析数字：123, 1.5, .5, 1e10, 0xFF, 0o17, 0b1010, 1_000
Token Lexer::readNumber() {
    int startLine = line, startCol = col;
    std::string text;
    bool isFloat = false;
    int64_t intVal = 0;
    double floatVal = 0;

    // strtoull 溢出时返回 ULLONG_MAX 并置 errno=ERANGE。
    // 之前完全不查 errno：18446744073709551616 / 0xFFFF…F 这类字面量
    // 会静默变成 -1（或 0x7FFF…），脚本拿到一个完全不相干的值。
    auto parseUInt = [&](const std::string& digits, int base) -> int64_t {
        errno = 0;
        char* endp = nullptr;
        unsigned long long v = strtoull(digits.c_str(), &endp, base);
        if (errno == ERANGE || v > 0x7FFFFFFFFFFFFFFFULL)
            err("整数常量超出 64 位有符号范围: " + digits);
        return (int64_t)v;
    };

    auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
    auto isHex = [&](char c) {
        return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    };

    if (cur() == '0' && (peek() == 'x' || peek() == 'X')) {
        text += "0x"; advance(); advance();
        std::string digits;
        while (!atEof() && (isHex(cur()) || cur() == '_')) {
            if (cur() != '_') digits += cur();
            advance();
        }
        if (digits.empty()) err("无效的十六进制数字");
        intVal = parseUInt(digits, 16);
    } else if (cur() == '0' && (peek() == 'o' || peek() == 'O')) {
        text += "0o"; advance(); advance();
        std::string digits;
        while (!atEof() && ((cur() >= '0' && cur() <= '7') || cur() == '_')) {
            if (cur() != '_') digits += cur();
            advance();
        }
        if (digits.empty()) err("无效的八进制数字");
        intVal = parseUInt(digits, 8);
    } else if (cur() == '0' && (peek() == 'b' || peek() == 'B')) {
        text += "0b"; advance(); advance();
        std::string digits;
        while (!atEof() && (cur() == '0' || cur() == '1' || cur() == '_')) {
            if (cur() != '_') digits += cur();
            advance();
        }
        if (digits.empty()) err("无效的二进制数字");
        intVal = parseUInt(digits, 2);
    } else {
        std::string num;
        while (!atEof() && (isDigit(cur()) || cur() == '_')) {
            if (cur() != '_') num += cur();
            advance();
        }
        if (cur() == '.' && isDigit(peek())) {
            isFloat = true;
            num += '.';
            advance();
            while (!atEof() && (isDigit(cur()) || cur() == '_')) {
                if (cur() != '_') num += cur();
                advance();
            }
        } else if (cur() == '.' && !isalpha((unsigned char)peek()) && peek() != '_' && !isdigit((unsigned char)peek())) {
            // "1." 形式（其后不是标识符）
            isFloat = true;
            num += '.';
            advance();
        }
        if (cur() == 'e' || cur() == 'E') {
            size_t savePos = pos; int saveLine = line, saveCol = col;
            std::string exp;
            exp += cur(); advance();
            if (cur() == '+' || cur() == '-') { exp += cur(); advance(); }
            if (isDigit(cur())) {
                isFloat = true;
                while (!atEof() && (isDigit(cur()) || cur() == '_')) {
                    if (cur() != '_') exp += cur();
                    advance();
                }
                num += exp;
            } else {
                pos = savePos; line = saveLine; col = saveCol;   // 回退：e 属于后续标识符
            }
        }
        if (num.empty()) err("无效的数字");
        if (isFloat) floatVal = strtod(num.c_str(), nullptr);
        else intVal = parseUInt(num, 10);
        text = num;
    }

    Token t;
    t.type = TokType::NUMBER; t.text = text;
    t.line = startLine; t.col = startCol;
    t.isFloat = isFloat; t.intVal = intVal; t.floatVal = floatVal;
    return t;
}

// 解析字符串字面量（从引号开始）；raw 时保留转义
Token Lexer::readString(char /*prefix*/) {
    int startLine = line, startCol = col;
    // raw 状态由调用方写入返回值后回填——这里先按处理转义解析，
    // raw 模式下调用方会用原始文本覆盖 strVal（见 tokenize）
    bool raw = false;

    char quote = cur();
    bool triple = (peek() == quote && peek(2) == quote);
    std::string content;
    std::string rawText;   // 原始文本（raw 字符串用，不含引号）

    auto decodeEscape = [&](char e) -> std::string {
        switch (e) {
            case 'n': return "\n";
            case 't': return "\t";
            case 'r': return "\r";
            case '0': return "\0";
            case '\\': return "\\";
            case '\'': return "'";
            case '"': return "\"";
            default: return std::string("\\") + e;
        }
    };

    if (triple) {
        advance(); advance(); advance();
        if (cur() == '\n') advance();   // 三引号后紧跟的换行丢弃
        while (true) {
            if (atEof()) err("未闭合的三引号字符串");
            if (cur() == '\\') {
                if (pos + 1 >= src.size()) err("字符串转义不完整");
                if (raw) { rawText += cur(); advance(); rawText += cur(); advance(); continue; }
                advance();
                char e = cur();
                if (e == 'x') {
                    advance();
                    if (!isxdigit((unsigned char)cur()) || !isxdigit((unsigned char)peek()))
                        err("\\x 后需要两位十六进制数");
                    std::string hex; hex += cur(); hex += peek();
                    content += (char)strtol(hex.c_str(), nullptr, 16);
                    rawText += "\\x"; rawText += hex;
                    advance(); advance();
                    continue;
                }
                content += decodeEscape(e);
                rawText += '\\';
                rawText += e;
                advance();
                continue;
            }
            if (cur() == quote && peek() == quote && peek(2) == quote) {
                advance(); advance(); advance();
                break;
            }
            content += cur();
            rawText += cur();
            advance();
        }
    } else {
        advance();
        while (true) {
            if (atEof() || cur() == '\n') err("未闭合的字符串");
            if (cur() == '\\') {
                if (pos + 1 >= src.size()) err("字符串转义不完整");
                if (raw) { rawText += cur(); advance(); rawText += cur(); advance(); continue; }
                advance();
                char e = cur();
                if (e == 'x') {
                    advance();
                    if (!isxdigit((unsigned char)cur()) || !isxdigit((unsigned char)peek()))
                        err("\\x 后需要两位十六进制数");
                    std::string hex; hex += cur(); hex += peek();
                    content += (char)strtol(hex.c_str(), nullptr, 16);
                    rawText += "\\x"; rawText += hex;
                    advance(); advance();
                    continue;
                }
                content += decodeEscape(e);
                rawText += '\\';
                rawText += e;
                advance();
                continue;
            }
            if (cur() == quote) { advance(); break; }
            content += cur();
            rawText += cur();
            advance();
        }
    }

    Token t;
    t.type = TokType::STRING;
    t.line = startLine; t.col = startCol;
    t.strVal = content;
    t.text = rawText;   // raw 模式下 tokenize 会用 rawText 覆盖 strVal
    t.raw = raw;
    (void)raw;
    return t;
}

Token Lexer::readName() {
    int startLine = line, startCol = col;
    std::string text;
    auto isNameChar = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '_';
    };
    while (!atEof() && isNameChar(cur())) {
        text += cur(); advance();
    }
    // 标识符仅 ASCII：紧跟非 ASCII 字符（如 `a信`）时立即报错，不把它漏给后续分词
    if (!atEof() && (unsigned char)cur() >= 0x80) {
        std::string ch;
        uint32_t cp = 0;
        decodeUtf8CharAt(src, pos, ch, cp);
        char hexbuf[16];
        snprintf(hexbuf, sizeof hexbuf, "U+%04X", (unsigned)cp);
        err(strfmt("标识符不能包含非 ASCII 字符 '", ch, "'（", hexbuf,
                   "）：仅支持 ASCII 字母、数字与下划线"));
    }
    Token t; t.type = TokType::NAME; t.text = text;
    t.line = startLine; t.col = startCol;
    return t;
}

Token Lexer::readOperator() {
    int startLine = line, startCol = col;
    std::string text;
    char c = cur();

    auto startsWith = [&](const char* s) {
        size_t n = strlen(s);
        if (pos + n > src.size()) return false;
        return src.compare(pos, n, s) == 0;
    };
    auto take = [&](const char* s) {
        for (const char* p = s; *p; p++) advance();
        text += s;
    };

    if (startsWith("++")) take("++");
    else if (startsWith("--")) take("--");
    else if (startsWith("<-")) take("<-");
    else if (startsWith("??")) take("??");
    else if (startsWith("?.")) take("?.");
    else if (startsWith(":=")) take(":=");
    else if (startsWith("//=")) take("//=");
    else if (startsWith("**=")) take("**=");
    else if (startsWith("<<=")) take("<<=");
    else if (startsWith(">>=")) take(">>=");
    else if (startsWith("==")) take("==");
    else if (startsWith("!=")) take("!=");
    else if (startsWith("<=")) take("<=");
    else if (startsWith(">=")) take(">=");
    else if (startsWith("+=")) take("+=");
    else if (startsWith("-=")) take("-=");
    else if (startsWith("*=")) take("*=");
    else if (startsWith("/=")) take("/=");
    else if (startsWith("%=")) take("%=");
    else if (startsWith("&=")) take("&=");
    else if (startsWith("|>")) take("|>");
    else if (startsWith("|=")) take("|=");
    else if (startsWith("^=")) take("^=");
    else if (startsWith("->")) take("->");
    else if (startsWith("**")) take("**");
    else if (startsWith("//")) take("//");
    else if (startsWith("<<")) take("<<");
    else if (startsWith(">>")) take(">>");
    else { text += c; advance(); }

    Token t; t.type = TokType::OP; t.text = text;
    t.line = startLine; t.col = startCol;
    return t;
}

void Lexer::handleNewline(std::vector<Token>&) {}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> out;
    auto emitNewline = [&](int lineNo) {
        Token t; t.type = TokType::NEWLINE; t.text = "";
        t.line = lineNo; t.col = 1;
        out.push_back(t);
    };
    auto emitDedent = [&](int lineNo, int target) {
        while (indentStack.size() > 1 && indentStack.back() > target) {
            Token t; t.type = TokType::DEDENT; t.text = "";
            t.line = lineNo; t.col = 1;
            out.push_back(t);
            indentStack.pop_back();
        }
    };

    lastWasNewline = true;   // 文件开头视为行首

    while (true) {
        // ---- 行首处理：缩进 / 空行 / 注释行 ----
        if (parenDepth == 0 && lastWasNewline) {
            int indent = 0;
            while (!atEof() && (cur() == ' ' || cur() == '\t')) {
                if (cur() == '\t') err("不支持制表符缩进，请使用空格");
                indent++;
                advance();
            }
            if (atEof()) break;
            if (cur() == '\r') { advance(); continue; }
            if (cur() == '\n') { advance(); continue; }        // 空行：保持行首状态
            if (cur() == '#') {                                 // 注释行：整行跳过
                while (!atEof() && cur() != '\n') advance();
                continue;
            }
            // 有效行：产出 INDENT / DEDENT
            if (indent > indentStack.back()) {
                Token t; t.type = TokType::INDENT; t.text = "";
                t.line = line; t.col = 1;
                out.push_back(t);
                indentStack.push_back(indent);
            } else if (indent < indentStack.back()) {
                emitDedent(line, indent);
                if (indentStack.back() != indent)
                    err(strfmt("缩进不匹配：期望 ", indentStack.back(), " 空格，得到 ", indent, " 空格"));
            }
            lastWasNewline = false;
            continue;
        }

        skipSpacesAndComments();
        if (atEof()) break;

        char c = cur();

        // ---- 换行 ----
        if (c == '\n') {
            if (parenDepth == 0) {
                emitNewline(line);
                lastWasNewline = true;
            }
            advance();
            continue;
        }
        if (c == '\r') { advance(); continue; }

        // ---- 显式行连接 ----
        if (c == '\\' && peek() == '\n') { advance(); advance(); continue; }

        // ---- 数字 ----
        if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)peek()))) {
            out.push_back(readNumber());
            lastWasNewline = false;
            continue;
        }

        // ---- 反引号模板字符串（单行，模板字面量类型/字符串）----
        if (c == '`') {
            Token t;
            t.type = TokType::STRING;
            t.line = line; t.col = col;
            advance();
            std::string content;
            while (true) {
                if (atEof() || cur() == '\n') err("未闭合的反引号字符串");
                if (cur() == '\\') {
                    advance();
                    if (atEof()) err("转义不完整");
                    char e = cur();
                    if (e == 'n') content += '\n';
                    else if (e == 't') content += '\t';
                    else if (e == '`') content += '`';
                    else if (e == '\\') content += '\\';
                    else content += e;
                    advance();
                    continue;
                }
                if (cur() == '`') { advance(); break; }
                content += cur();
                advance();
            }
            t.strVal = content;
            t.text = content;
            t.tmpl = true;
            out.push_back(t);
            lastWasNewline = false;
            continue;
        }
        // ---- 字符串（含 r / f / rf 前缀）----
        if (c == '"' || c == '\'') {
            out.push_back(readString('\0'));
            lastWasNewline = false;
            continue;
        }
        if (c == 'r' || c == 'R' || c == 'f' || c == 'F') {
            bool raw = (c == 'r' || c == 'R');
            bool fstr = (c == 'f' || c == 'F');
            char p1 = peek();
            int quoteOff = 1;
            if (p1 == 'r' || p1 == 'R' || p1 == 'f' || p1 == 'F') {
                // 双前缀 rf / fr：仅当第二前缀后紧跟引号时生效，否则按普通标识符
                char p2 = peek(2);
                if (p2 != '"' && p2 != '\'') {
                    out.push_back(readName());
                    lastWasNewline = false;
                    continue;
                }
                if (p1 == 'r' || p1 == 'R') raw = true;
                if (p1 == 'f' || p1 == 'F') fstr = true;
                quoteOff = 2;
            } else if (p1 != '"' && p1 != '\'') {
                out.push_back(readName());
                lastWasNewline = false;
                continue;
            }
            for (int k = 0; k < quoteOff; k++) advance();
            Token t = readString('\0');
            t.raw = raw; t.fstring = fstr;
            if (raw) t.strVal = t.text;   // raw：保留原始内容
            if (fstr) {
                // 解析 f-string 模板为 segments（纯文本 / {表达式}）
                std::vector<FStrSeg> segs;
                const std::string& s = t.strVal;
                std::string buf;
                int sl = t.line, sc = t.col;
                for (size_t i = 0; i < s.size(); i++) {
                    if (s[i] == '{') {
                        if (i + 1 < s.size() && s[i + 1] == '{') { buf += '{'; i++; continue; }
                        if (!buf.empty()) { segs.push_back({false, buf, sl, sc}); buf.clear(); }
                        std::string expr;
                        int depth = 0;
                        i++;
                        for (; i < s.size(); i++) {
                            if (s[i] == '{') depth++;
                            else if (s[i] == '}') {
                                if (depth == 0) break;
                                depth--;
                            }
                            expr += s[i];
                        }
                        if (i >= s.size()) err("f-string 表达式未闭合");
                        segs.push_back({true, expr, sl, sc});
                        continue;
                    }
                    if (s[i] == '}' && i + 1 < s.size() && s[i + 1] == '}') { buf += '}'; i++; continue; }
                    buf += s[i];
                }
                if (!buf.empty()) segs.push_back({false, buf, sl, sc});
                t.fsegs = std::move(segs);
            }
            out.push_back(t);
            lastWasNewline = false;
            continue;
        }

        // ---- 非 ASCII 字符（字符串/注释之外）----
        if ((unsigned char)c >= 0x80) {
            std::string ch;
            uint32_t cp = 0;
            decodeUtf8CharAt(src, pos, ch, cp);
            char hexbuf[16];
            snprintf(hexbuf, sizeof hexbuf, "U+%04X", (unsigned)cp);
            err(strfmt("不支持的字符 '", ch, "'（", hexbuf,
                       "）：标识符仅支持 ASCII 字母、数字与下划线，中文不能直接作标识符或属性名"));
        }

        // ---- 标识符 / 关键字 ----
        if (isalpha((unsigned char)c) || c == '_') {
            out.push_back(readName());
            lastWasNewline = false;
            continue;
        }

        // ---- 运算符 ----
        if (c == '(' || c == '[' || c == '{') parenDepth++;
        if (c == ')' || c == ']' || c == '}') { if (parenDepth > 0) parenDepth--; }
        out.push_back(readOperator());
        lastWasNewline = false;
    }

    // ---- 收尾：行尾 NEWLINE + 补齐 DEDENT ----
    if (!out.empty() && out.back().type != TokType::NEWLINE && parenDepth == 0) {
        emitNewline(line);
    }
    while (indentStack.size() > 1) {
        Token t; t.type = TokType::DEDENT; t.text = "";
        t.line = line; t.col = 1;
        out.push_back(t);
        indentStack.pop_back();
    }
    Token eof; eof.type = TokType::EOF_; eof.text = "<EOF>";
    eof.line = line; eof.col = col;
    out.push_back(eof);
    return out;
}

} // namespace lax
