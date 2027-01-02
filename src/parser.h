// parser.h - x-lang 语法分析器（递归下降）
#pragma once
#include "common.h"
#include "lexer.h"
#include "ast.h"

namespace lax {

class Parser {
public:
    Parser(std::vector<Token> toks, const std::string& filename);

    ast::Module* parseModule();                       // 解析整个文件
    std::vector<std::unique_ptr<ast::AST>> takeArena() { return std::move(arena); }

private:
    std::vector<Token> toks;
    size_t pos = 0;
    std::string filename;
    std::vector<std::unique_ptr<ast::AST>> arena;
    bool noCmp = false;   // for target 等上下文跳过比较运算（避免吞掉 in）
    bool noCondExpr = false;   // 推导式上下文跳过条件表达式（避免吞掉过滤 if）
    // 简单语句顶层上下文：允许「缺 else 的 a if cond」（后缀修饰符 if/unless/while/until）
    bool openTernaryOK = false;
    // 块表达式（if/when/try 表达式）已消费掉缩进块的 DEDENT，语句结尾不再有 NEWLINE
    bool blockExprEnd = false;
    // 类体上下文：允许属性（x = 0: willSet... / x: get...）与 subscript 定义
    bool inClassBody = false;

    // ---- token 工具 ----
    const Token& cur() const { return toks[pos]; }
    const Token& peek(size_t n = 1) const {
        return toks[pos + n < toks.size() ? pos + n : toks.size() - 1];
    }
    bool atEnd() const { return cur().type == TokType::EOF_; }
    bool checkOp(const char* op) const {
        return cur().type == TokType::OP && cur().text == op;
    }
    bool checkName(const char* name) const {
        return cur().type == TokType::NAME && cur().text == name;
    }
    bool checkType(TokType t) const { return cur().type == t; }
    bool matchOp(const char* op) {
        if (checkOp(op)) { pos++; return true; }
        return false;
    }
    bool matchName(const char* name) {
        if (checkName(name)) { pos++; return true; }
        return false;
    }
    Token expectOp(const char* op);
    Token expectName(const char* what = "标识符");
    Token expectType(TokType t, const char* what);
    void expectNewline();

    [[noreturn]] void err(const std::string& msg) {
        const Token& t = cur();
        throw XError(strfmt(filename, ":", t.line, ":", t.col, ": ", msg),
                     filename, t.line, t.col);
    }

    // ---- 节点创建（arena 分配） ----
    template <class T, class... Args>
    T* make(Args&&... args) {
        auto p = std::make_unique<T>(std::forward<Args>(args)...);
        T* raw = p.get();
        raw->line = cur().line;
        raw->col = cur().col;
        arena.push_back(std::move(p));
        return raw;
    }

    // ---- 语句 ----
    // 上下文关键字前瞻：仅语句起始的 `macro name(...):` / `extend <target>:` 形式生效
    bool looksLikeMacroDef() const;
    bool looksLikeExtendDef() const;
    std::vector<ast::AST*> parseStmtList(bool allowDedentEnd = false);
    std::vector<ast::AST*> parseStatement();
    std::vector<ast::AST*> parseStatementInner();
    void finishNode(ast::AST* n);
    ast::AST* parseSimpleStmt();
    ast::AST* parseSimpleStmtInner();
    ast::AST* makePipe(ast::AST* val, ast::AST* rhs);
    std::vector<ast::AST*> parseBlock();
    ast::AST* parseIf();
    ast::AST* parseWhile();
    ast::AST* parseFor();
    ast::AST* parseFunctionDef(std::vector<ast::AST*> decorators);
    ast::AST* parseMacroDef();
    ast::AST* parseExtendDef();
    ast::AST* parseClassDef(std::vector<ast::AST*> decorators);
    ast::AST* parseInterfaceDef();
    ast::AST* parseEnumDef();
    ast::AST* parseMatch();
    ast::AST* parseMatchCore(bool asExpr);
    ast::AST* parseBlockIfExp();
    ast::AST* parseTryExp();
    ast::AST* parseClassProperty(const std::string& name, ast::AST* anno,
                                 ast::AST* init, std::vector<ast::AST*> decorators);
    ast::AST* parseSubscriptDef();
    bool looksLikeExtensionDef() const;
    ast::AST* parseExtensionDef();
    ast::AST* parseExtensionNewtype();
    ast::AST* parseTypeFuncList(ast::AST* recv, bool forceArrow);
    void desugarClassMembers(ast::ClassDef* cls);
    ast::FunctionDef* makeMethod(const std::string& name, std::vector<std::string> params,
                                 std::vector<ast::AST*> body);
    ast::AST* attrSelf(const std::string& attr);
    ast::AST* parseImport();
    ast::AST* parseReturn();
    ast::AST* parseAssert();
    ast::AST* parseRaise();
    ast::AST* parseTry();
    ast::AST* parseWith();
    ast::AST* parseDel();
    ast::AST* parseGlobalNonlocal(bool isGlobal);

    // ---- 表达式 ----
    ast::AST* parseExprList();          // 表达式或元组（逗号分隔）
    ast::AST* parseTest();              // 赋值右侧 / 条件表达式（lambda 优先级最低）
    ast::AST* parseTestInner();
    ast::AST* parseOr();
    ast::AST* parseAnd();
    ast::AST* parseNot();
    ast::AST* parseComparison();
    ast::AST* parseBitOr();
    ast::AST* parseBitXor();
    ast::AST* parseBitAnd();
    ast::AST* parseShift();
    ast::AST* parseArith();
    ast::AST* parseTerm();
    ast::AST* parseFactor();            // 一元 + - ~
    ast::AST* parsePower();
    ast::AST* parsePostfix();           // 调用/属性/下标
    ast::AST* parseAtom();
    ast::AST* parseLambda();
    ast::AST* parseYield();

    // ---- 参数 / f-string ----
    ast::AST* parseArguments(bool allowDefaults, bool allowAnnotations);
    ast::AST* parseFString(const Token& tok);
    ast::AST* parseSubexpr(const std::string& src, int line, int col);
    // 反引号模板字面量类型 `a${T}b`：统一做 `${` 配对检查（未闭合时报在 `${` 行列）
    ast::AST* parseTemplateLiteral(const Token& t);
    ast::TypeTemplate* parseTypeTemplate(const Token& t);

    // ---- 新特性语句 ----
    ast::AST* parseGo();
    ast::AST* parseDefer();
    ast::AST* parseSelect();
    ast::AST* parseSwitch();
    ast::AST* parseTypeAlias();
    ast::AST* parseConceptDef();
    ast::AST* parseConstexprDecl();
    ast::AST* parseXenCmd();
    std::vector<ast::AST*> parseComprehensions();

    // ---- 类型表达式 ----
    ast::AST* parseType();
    ast::AST* parseTypeConditional();
    ast::AST* parseTypeUnion();
    ast::AST* parseTypeIntersect();
    ast::AST* parseTypePostfix(bool allowOptional = true);
    ast::AST* parseTypePrimary();

    // ---- match 模式 ----
    ast::AST* parsePattern();
    ast::AST* parseClosedPatternInner();
    ast::AST* parseOrPattern();
    ast::AST* parseClosedPattern();
};

} // namespace lax
