// lexer.h - x-lang 分词器
#pragma once
#include "common.h"

namespace lax {

enum class TokType {
    NAME,      // 标识符与关键字
    NUMBER,    // 整数/浮点
    STRING,    // 字符串（含三引号、r/f 前缀）
    NEWLINE,
    INDENT,
    DEDENT,
    OP,        // 运算符与分隔符
    EOF_,
};

// f-string 段：纯文本 或 {表达式源码}
struct FStrSeg {
    bool isExpr;
    std::string text;
    int line, col;
};

struct Token {
    TokType type;
    std::string text;      // 原始文本（NAME/OP/关键字）
    int line = 0, col = 0;
    // NUMBER
    bool isFloat = false;
    int64_t intVal = 0;
    double floatVal = 0;
    // STRING
    std::string strVal;    // 解码后的内容
    bool raw = false, fstring = false;
    bool tmpl = false;     // 反引号字符串（类型位置含 ${} 时为模板字面量类型）
    std::vector<FStrSeg> fsegs;

    std::string typeName() const {
        switch (type) {
            case TokType::NAME: return "NAME";
            case TokType::NUMBER: return "NUMBER";
            case TokType::STRING: return "STRING";
            case TokType::NEWLINE: return "NEWLINE";
            case TokType::INDENT: return "INDENT";
            case TokType::DEDENT: return "DEDENT";
            case TokType::OP: return "OP";
            default: return "EOF";
        }
    }
};

class Lexer {
public:
    Lexer(const std::string& src, const std::string& filename);
    std::vector<Token> tokenize();

private:
    // 持有源码副本而非引用：避免调用方传入临时 std::string 时产生悬垂引用
    // （单元测试与嵌入 API 常以字面量/临时串构造 Lexer）。
    std::string src;
    std::string filename;
    size_t pos = 0;
    int line = 1, col = 1;
    int parenDepth = 0;
    std::vector<int> indentStack{0};
    bool atLineStart = true;
    bool lastWasNewline = true;   // 上一个有效 token 是否为 NEWLINE（用于缩进判断）

    char cur() const { return pos < src.size() ? src[pos] : '\0'; }
    char peek(size_t n = 1) const { return pos + n < src.size() ? src[pos + n] : '\0'; }
    // 列号按 Unicode 码点计（UTF-8 续字节不增加列），与字符串切片/长度的口径一致，
    // 也让中文源码的报错插入符能对齐。
    void advance() {
        if (pos < src.size()) {
            unsigned char c = (unsigned char)src[pos];
            if (c == '\n') { line++; col = 1; }
            else if ((c & 0xC0) != 0x80) col++;
            pos++;
        }
    }
    [[noreturn]] void err(const std::string& msg) {
        throw XError(strfmt(filename, ":", line, ":", col, ": ", msg), filename, line, col);
    }
    bool atEof() const { return pos >= src.size(); }

    Token make(TokType t, const std::string& text) {
        Token tok; tok.type = t; tok.text = text; tok.line = line; tok.col = col; return tok;
    }
    void skipSpacesAndComments();       // 跳过空格与注释（不跨行）
    Token readNumber();
    Token readString(char prefix);      // prefix: '\0' / 'r' / 'f' / 两者组合由调用方归一
    Token readName();
    Token readOperator();
    void handleNewline(std::vector<Token>& out);
};

// 关键字集合
bool isKeyword(const std::string& s);

} // namespace lax
