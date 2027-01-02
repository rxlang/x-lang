// parser.cpp - x-lang 语法分析器实现（递归下降）
#include "parser.h"

namespace lax {

using namespace ast;

// ---------------------------------------------------------------- token 工具
// 结构性 token（NEWLINE/INDENT/DEDENT）的 text 为空，直接拼进错误会被显示成 ''（空气）。
static std::string tokenDisplay(const Token& t) {
    switch (t.type) {
        case TokType::NEWLINE: return "<换行>";
        case TokType::INDENT: return "<缩进>";
        case TokType::DEDENT: return "<结束缩进>";
        case TokType::EOF_: return "<EOF>";
        default: return t.text.empty() ? t.typeName() : t.text;
    }
}

Token Parser::expectOp(const char* op) {
    if (!checkOp(op)) err(strfmt("期望 '", op, "'，但得到 '", tokenDisplay(cur()), "'"));
    return toks[pos++];
}
Token Parser::expectName(const char* what) {
    if (cur().type != TokType::NAME) err(strfmt("期望", what, "，但得到 ", cur().typeName()));
    if (isKeyword(cur().text) && cur().text != "Object")
        err(strfmt("'", cur().text, "' 是关键字，不能作为标识符"));
    return toks[pos++];
}
Token Parser::expectType(TokType t, const char* what) {
    if (cur().type != t) err(strfmt("期望", what, "，但得到 ", cur().typeName()));
    return toks[pos++];
}
void Parser::expectNewline() {
    if (cur().type == TokType::NEWLINE) { pos++; return; }
    if (atEnd()) return;
    err(strfmt("期望语句结束（换行），但得到 '", tokenDisplay(cur()), "'"));
}

Parser::Parser(std::vector<Token> toks, const std::string& filename)
    : toks(std::move(toks)), filename(filename) {}

// ---- 管道 |> ：检测右侧子表达式是否使用 F# 风格占位符 `_` ----
static bool astContainsUnderscore(ast::AST* n) {
    if (!n) return false;
    if (auto* nm = dynamic_cast<ast::Name*>(n)) return nm->id == "_";
    for (auto* c : n->children())
        if (astContainsUnderscore(c)) return true;
    return false;
}

// x |> rhs 的脱糖：
//   rhs 含 `_`        → Call(lambda(_): rhs, [x])   （`_` 绑定为管道值，值只求值一次）
//   rhs 是调用 f(a,b) → f(a, b, x)                  （x 追加为最后一个位置参数）
//   其余（f / obj.m / _.m）→ Call(rhs, [x])
ast::AST* Parser::makePipe(ast::AST* val, ast::AST* rhs) {
    if (astContainsUnderscore(rhs)) {
        Lambda* l = make<Lambda>();
        arguments* as = make<arguments>();
        arg* a = make<arg>();
        a->name = "_";
        as->args.push_back(a);
        l->args = as;
        l->body = rhs;
        Call* c = make<Call>();
        c->func = l;
        c->args.push_back(val);
        return c;
    }
    if (auto* call = dynamic_cast<Call*>(rhs)) {
        call->args.push_back(val);
        return call;
    }
    Call* c = make<Call>();
    c->func = rhs;
    c->args.push_back(val);
    return c;
}

// ---------------------------------------------------------------- 模块
Module* Parser::parseModule() {
    Module* m = make<Module>();
    while (!atEnd()) {
        if (checkType(TokType::NEWLINE)) { pos++; continue; }
        auto stmts = parseStatement();
        for (auto* s : stmts) m->body.push_back(s);
    }
    return m;
}

// ---------------------------------------------------------------- 语句
std::vector<AST*> Parser::parseStmtList(bool) {
    std::vector<AST*> out;
    while (!checkType(TokType::DEDENT) && !atEnd()) {
        auto stmts = parseStatement();
        out.insert(out.end(), stmts.begin(), stmts.end());
    }
    return out;
}

std::vector<AST*> Parser::parseBlock() {
    expectOp(":");
    if (!checkType(TokType::NEWLINE)) {
        // 单行块：if x: pass
        std::vector<AST*> body;
        while (true) {
            body.push_back(parseSimpleStmt());
            if (matchOp(";")) {
                if (checkType(TokType::NEWLINE) || atEnd()) break;
                continue;
            }
            break;
        }
        // 块表达式已消费掉结尾 NEWLINE
        if (blockExprEnd) {
            blockExprEnd = false;
            if (checkType(TokType::NEWLINE)) pos++;
            return body;
        }
        expectNewline();
        return body;
    }
    expectType(TokType::NEWLINE, "换行");
    expectType(TokType::INDENT, "缩进块");
    auto body = parseStmtList();
    expectType(TokType::DEDENT, "块结束");
    if (body.empty()) err("块不能为空（可用 pass）");
    return body;
}

void Parser::finishNode(AST* n) {
    if (!n) return;
    // 用最后一个有实义（非换行/缩进/EOF）的 token 估算节点结束位置（1-based 码点列）。
    size_t i = pos;
    while (i > 0) {
        const Token& t = toks[i - 1];
        if (t.type == TokType::NEWLINE || t.type == TokType::INDENT ||
            t.type == TokType::DEDENT || t.type == TokType::EOF_)
            { i--; continue; }
        n->endLine = t.line;
        int w = t.type == TokType::STRING && !t.text.empty()
                    ? (int)utf8CharCount(t.text)
                    : (t.text.empty() ? 1 : (int)utf8CharCount(t.text));
        n->endCol = t.col + w;
        if (n->endLine < n->line) { n->endLine = n->line; n->endCol = n->col + 1; }
        return;
    }
    n->endLine = n->line;
    n->endCol = n->col + 1;
}

std::vector<AST*> Parser::parseStatement() {
    auto nodes = parseStatementInner();
    for (auto* n : nodes) finishNode(n);
    return nodes;
}

std::vector<AST*> Parser::parseStatementInner() {
    // 装饰器
    if (checkOp("@")) {
        std::vector<AST*> decorators;
        while (matchOp("@")) {
            decorators.push_back(parseTest());
            expectNewline();
        }
        if (checkName("def") || checkName("async"))
            return {parseFunctionDef(decorators)};
        if (checkName("class")) return {parseClassDef(decorators)};
        // 字段属性：@serialize / @route(...) 等挂到类字段声明（x: T = v / x = v）
        if (!atEnd() && cur().type == TokType::NAME && !isKeyword(cur().text)) {
            AST* stmt = parseSimpleStmt();
            if (auto* a = dynamic_cast<AnnAssign*>(stmt)) a->decorator_list = decorators;
            else if (auto* a = dynamic_cast<Assign*>(stmt)) a->decorator_list = decorators;
            else if (auto* pd = dynamic_cast<PropertyDef*>(stmt)) pd->decorator_list = decorators;
            else err("装饰器后面必须是 def、class 或字段声明");
            expectNewline();
            return {stmt};
        }
        err("装饰器后面必须是 def、class 或字段声明");
    }
    if (checkName("def") || checkName("async")) return {parseFunctionDef({})};
    if (checkName("class")) return {parseClassDef({})};
    if (checkName("interface")) return {parseInterfaceDef()};
    if (checkName("enum")) return {parseEnumDef()};
    if (checkName("if")) return {parseIf()};
    // unless（= if not）/ until（= while not）：语句形式（后缀修饰符在 parseSimpleStmt 里处理）
    if (checkName("unless")) {
        pos++;
        UnaryOp* notn = make<UnaryOp>();
        notn->op = Not;
        notn->operand = parseExprList();
        If* n = make<If>();
        n->test = notn;
        n->body = parseBlock();
        if (checkName("else")) { pos++; n->orelse = parseBlock(); }
        return {n};
    }
    if (checkName("until")) {
        pos++;
        UnaryOp* notn = make<UnaryOp>();
        notn->op = Not;
        notn->operand = parseExprList();
        While* n = make<While>();
        n->test = notn;
        n->body = parseBlock();
        return {n};
    }
    if (checkName("while")) return {parseWhile()};
    if (checkName("for")) return {parseFor()};
    if (checkName("match")) return {parseMatch()};
    if (checkName("when")) return {parseMatch()};   // when = match 别名（Kotlin 风格）
    if (checkName("try")) return {parseTry()};
    if (checkName("with")) return {parseWith()};
    if (checkName("go")) {
        AST* n = parseGo();
        expectNewline();
        return {n};
    }
    if (checkName("defer")) {
        AST* n = parseDefer();
        expectNewline();
        return {n};
    }
    if (checkName("select")) return {parseSelect()};
    if (checkName("switch")) return {parseSwitch()};
    if (checkName("concept")) return {parseConceptDef()};
    // 类体内 subscript：Swift 风格下标（subscript(i): get: ... / set(v): ...）
    if (inClassBody && checkName("subscript") &&
        peek().type == TokType::OP && peek().text == "(")
        return {parseSubscriptDef()};
    if (checkName("constexpr")) return {parseConstexprDecl()};
    if (looksLikeMacroDef()) return {parseMacroDef()};
    if (looksLikeExtendDef()) return {parseExtendDef()};
    // extension type Name = Underlying：名义新类型（opaque newtype，区别于 type 别名）
    if (checkName("extension") && peek().type == TokType::NAME &&
        peek().text == "type" && peek(2).type == TokType::NAME &&
        peek(3).type == TokType::OP && peek(3).text == "=")
        return {parseExtensionNewtype()};
    if (looksLikeExtensionDef()) return {parseExtensionDef()};
    if (checkName("xen_cmd")) return {parseXenCmd()};
    // type Name = ...（类型别名；type 后必须跟 NAME 且其后为 '='）
    if (checkName("type") && peek().type == TokType::NAME &&
        peek(2).type == TokType::OP && peek(2).text == "=") {
        return {parseTypeAlias()};
    }
    // 标签语句：name:（行尾）。类体中 x: 是计算属性，标签让路
    if (!inClassBody && cur().type == TokType::NAME && !isKeyword(cur().text) &&
        peek().type == TokType::OP && peek().text == ":" &&
        (peek(2).type == TokType::NEWLINE || peek(2).type == TokType::INDENT)) {
        Labeled* lab = make<Labeled>();
        lab->label = cur().text;
        pos += 2;   // name :
        if (checkType(TokType::NEWLINE)) pos++;
        if (checkType(TokType::INDENT)) {
            // 缩进块：标签附着块内语句（通常为循环）
            pos++;
            auto stmts = parseStmtList();
            expectType(TokType::DEDENT, "块结束");
            if (stmts.empty()) err("标签块不能为空");
            // 整块作为 body 保留（原来只取 stmts[0]，块内其余语句被静默丢掉）
            lab->stmts = stmts;
        } else {
            auto stmts = parseStatement();
            if (!stmts.empty()) lab->body = stmts[0];
        }
        return {lab};
    }
    if (checkName("case")) err("case 只能出现在 match/switch 语句中");
    if (checkName("except") || checkName("finally"))
        err("意外的 'except'/'finally'（没有匹配的 try）");
    if (checkName("elif") || checkName("else")) err("意外的 'else'/'elif'（没有匹配的 if）");

    // 简单语句行（可含分号）
    std::vector<AST*> out;
    while (true) {
        out.push_back(parseSimpleStmt());
        if (matchOp(";")) {
            if (checkType(TokType::NEWLINE) || atEnd()) break;
            continue;
        }
        break;
    }
    // 块表达式（x = if c: ... 等）已消费掉结尾的 NEWLINE / 缩进块 DEDENT
    if (blockExprEnd) {
        blockExprEnd = false;
        if (checkType(TokType::NEWLINE)) pos++;
        return out;
    }
    expectNewline();
    return out;
}

AST* Parser::parseSimpleStmt() {
    openTernaryOK = true;
    AST* stmt = parseSimpleStmtInner();
    openTernaryOK = false;
    // 后缀修饰符（Ruby 风格）：stmt if cond / stmt unless cond / stmt while cond / stmt until cond
    // 条件表达式缺 else 时会回退到这里的 `if`，因此两种写法天然互补
    while (checkName("if") || checkName("unless") ||
           checkName("while") || checkName("until")) {
        std::string kw = cur().text;
        Token kwTok = cur();
        pos++;
        AST* cond = parseExprList();
        if (kw == "if") {
            If* n = make<If>(); n->line = kwTok.line; n->col = kwTok.col;
            n->test = cond; n->body.push_back(stmt); stmt = n;
        } else if (kw == "unless") {
            UnaryOp* notn = make<UnaryOp>(); notn->op = Not; notn->operand = cond;
            If* n = make<If>(); n->line = kwTok.line; n->col = kwTok.col;
            n->test = notn; n->body.push_back(stmt); stmt = n;
        } else if (kw == "while") {
            While* n = make<While>(); n->line = kwTok.line; n->col = kwTok.col;
            n->test = cond; n->body.push_back(stmt); stmt = n;
        } else {
            UnaryOp* notn = make<UnaryOp>(); notn->op = Not; notn->operand = cond;
            While* n = make<While>(); n->line = kwTok.line; n->col = kwTok.col;
            n->test = notn; n->body.push_back(stmt); stmt = n;
        }
    }
    return stmt;
}

AST* Parser::parseSimpleStmtInner() {
    if (checkName("return")) return parseReturn();
    if (checkName("pass")) { AST* n = make<Pass>(); pos++; return n; }
    if (checkName("break")) {
        Break* n = make<Break>(); pos++;
        if (cur().type == TokType::NAME && !isKeyword(cur().text)) {
            n->label = cur().text; pos++;
        }
        return n;
    }
    if (checkName("continue")) {
        Continue* n = make<Continue>(); pos++;
        if (cur().type == TokType::NAME && !isKeyword(cur().text)) {
            n->label = cur().text; pos++;
        }
        return n;
    }
    if (checkName("global")) return parseGlobalNonlocal(true);
    if (checkName("nonlocal")) return parseGlobalNonlocal(false);
    if (checkName("assert")) return parseAssert();
    if (checkName("raise")) return parseRaise();
    if (checkName("del")) return parseDel();
    if (checkName("import")) return parseImport();
    if (checkName("from")) return parseImport();

    // 通道发送语句：ch <- v
    //（先按普通表达式解析左边；若见 <- 则为发送）
    // —— 在此处先行探测：解析表达式后判断
    AST* first = parseExprList();
    // Go 短声明：v := expr
    if (checkOp(":=")) {
        Assign* n = make<Assign>();
        n->targets.push_back(first);
        pos++;
        n->value = parseExprList();
        return n;
    }
    if (checkOp("<-")) {
        ChanSend* cs = make<ChanSend>();
        pos++;
        cs->chan = first;
        cs->value = parseExprList();
        return cs;
    }

    // 增强赋值
    static const std::unordered_map<std::string, int64_t> augOps = {
        {"+=", Add}, {"-=", Sub}, {"*=", Mult}, {"/=", Div}, {"//=", FloorDiv},
        {"%=", Mod}, {"**=", Pow}, {"<<=", LShift}, {">>=", RShift},
        {"&=", BitAnd}, {"|=", BitOr}, {"^=", BitXor},
    };
    if (checkOp("+=") || checkOp("-=") || checkOp("*=") || checkOp("/=") ||
        checkOp("//=") || checkOp("%=") || checkOp("**=") || checkOp("<<=") ||
        checkOp(">>=") || checkOp("&=") || checkOp("|=") || checkOp("^=")) {
        AugAssign* n = make<AugAssign>();
        n->target = first;
        auto it = augOps.find(cur().text);
        n->op = it->second;
        pos++;
        n->value = parseExprList();
        return n;
    }

    // 注解赋值：x: T = v 或 x: T（T 为类型表达式）
    if (checkOp(":") && first->clsName() == std::string("Name")) {
        // 类体计算属性：x:（裸冒号 + 换行）→ 访问器块
        if (inClassBody && peek().type == TokType::NEWLINE) {
            std::string nm = static_cast<Name*>(first)->id;
            return parseClassProperty(nm, nullptr, nullptr, {});
        }
        pos++;
        AnnAssign* n = make<AnnAssign>();
        n->target = first;
        n->annotation = parseType();
        if (matchOp("=")) n->value = parseExprList();
        // 类体注解属性带尾随访问器块：x: T = v: willSet(...) / x: T: get(...)
        if (inClassBody && checkOp(":") &&
            peek().type == TokType::NEWLINE) {
            std::string nm = static_cast<Name*>(first)->id;
            return parseClassProperty(nm, n->annotation, n->value, n->decorator_list);
        }
        return n;
    }

    // 赋值（支持链式 a = b = c）
    if (checkOp("=")) {
        Assign* n = make<Assign>();
        n->targets.push_back(first);
        AST* value = nullptr;
        while (matchOp("=")) {
            value = parseExprList();
            if (checkOp("=")) { n->targets.push_back(value); continue; }
            break;
        }
        n->value = value;
        // 类体存储属性带尾随访问器块：x = v: willSet(...) / didSet(...)
        if (inClassBody && checkOp(":") && peek().type == TokType::NEWLINE &&
            first->clsName() == std::string("Name")) {
            std::string nm = static_cast<Name*>(first)->id;
            return parseClassProperty(nm, nullptr, n->value, n->decorator_list);
        }
        return n;
    }

    ExprStmt* n = make<ExprStmt>();
    n->value = first;
    return n;
}

AST* Parser::parseReturn() {
    Return* n = make<Return>();
    pos++;
    if (!checkType(TokType::NEWLINE) && !checkOp(";") && !atEnd() &&
        !checkType(TokType::DEDENT)) {
        n->value = parseExprList();
    }
    return n;
}

AST* Parser::parseAssert() {
    Assert* n = make<Assert>();
    pos++;
    n->test = parseTest();
    if (matchOp(",")) n->msg = parseTest();
    return n;
}

AST* Parser::parseRaise() {
    Raise* n = make<Raise>();
    pos++;   // raise
    // 裸 raise：后面无表达式（行尾/分号/EOF）
    if (!checkType(TokType::NEWLINE) && !atEnd() && !checkOp(";")) {
        n->exc = parseTest();
        if (matchName("from")) n->cause = parseTest();
    }
    return n;
}

AST* Parser::parseDel() {
    Del* n = make<Del>();
    pos++;   // del
    while (true) {
        AST* t = parseOr();   // 目标表达式（不含逗号）：Name / Attribute / Subscript
        std::string cls = t->clsName();
        if (cls != "Name" && cls != "Attribute" && cls != "Subscript")
            err(strfmt("del 的目标必须是变量名、属性或下标元素，但得到 ", cls));
        n->targets.push_back(t);
        if (!matchOp(",")) break;
        if (checkType(TokType::NEWLINE) || atEnd()) err("del 后面缺少目标");
    }
    return n;
}

AST* Parser::parseWith() {
    With* n = make<With>();
    pos++;   // with
    bool paren = false;
    if (checkOp("(")) { paren = true; pos++; }
    while (true) {
        WithItem* it = make<WithItem>();
        // 与 except 同理：不走 parseTest，否则上下文表达式里的 "as" 会被当成类型断言吞掉
        it->context = parseOr();
        if (matchName("as")) {
            if (cur().type != TokType::NAME) err("with ... as 后需要变量名");
            Name* t = make<Name>();
            t->id = cur().text;
            t->line = cur().line;
            pos++;
            it->target = t;
        }
        n->items.push_back(it);
        if (!checkOp(",")) break;
        pos++;
    }
    if (paren) expectOp(")");
    n->body = parseBlock();
    return n;
}

AST* Parser::parseTry() {
    Try* n = make<Try>();
    pos++;   // try
    n->body = parseBlock();

    while (checkName("except")) {
        pos++;   // except
        ExceptHandler* h = make<ExceptHandler>();
        if (!checkOp(":")) {
            // 类型可以是元组：except (A, B):  注意不能走 parseTest——
            // 那会把 "A as e" 里的 as 当成类型断言吃掉。
            h->type = parseOr();
            if (matchName("as")) {
                if (cur().type != TokType::NAME) err("except ... as 后需要变量名");
                h->name = cur().text;
                pos++;
            }
        }
        h->body = parseBlock();
        n->handlers.push_back(h);
    }
    if (n->handlers.empty() && !checkName("finally") && !checkName("else"))
        err("try 块必须至少有一个 except 或 finally");

    if (checkName("else")) { pos++; n->orelse = parseBlock(); }
    if (checkName("finally")) { pos++; n->finalbody = parseBlock(); }
    return n;
}

AST* Parser::parseGlobalNonlocal(bool isGlobal) {
    if (isGlobal) { Global* n = make<Global>(); pos++;
        while (true) { n->names.push_back(expectName().text); if (!checkOp(",")) break; pos++; }
        return n;
    } else { Nonlocal* n = make<Nonlocal>(); pos++;
        while (true) { n->names.push_back(expectName().text); if (!checkOp(",")) break; pos++; }
        return n;
    }
}

AST* Parser::parseIf() {
    If* n = make<If>();
    pos++;   // if
    n->test = parseTest();
    n->body = parseBlock();
    if (checkName("elif")) n->orelse = {parseIf()};
    else if (checkName("else")) { pos++; n->orelse = parseBlock(); }
    return n;
}

AST* Parser::parseWhile() {
    While* n = make<While>();
    pos++;
    n->test = parseTest();
    n->body = parseBlock();
    if (checkName("else")) { pos++; n->orelse = parseBlock(); }
    return n;
}

AST* Parser::parseFor() {
    For* n = make<For>();
    pos++;
    noCmp = true;
    n->target = parseExprList();
    noCmp = false;
    if (!checkName("in")) err("for 语句缺少 in");
    pos++;
    n->iter = parseTest();
    n->body = parseBlock();
    if (checkName("else")) { pos++; n->orelse = parseBlock(); }
    return n;
}

// ---- 参数解析 ----
AST* Parser::parseArguments(bool allowDefaults, bool /*allowAnnotations*/) {
    expectOp("(");
    arguments* res = make<arguments>();
    bool seenDefault = false;
    bool afterKwonly = false;   // 见过裸 `*`：之后的参数为仅关键字参数
    while (!checkOp(")")) {
        // *args 可变参数 / **kwargs 关键字参数 / 裸 *（仅关键字分隔符）
        bool isVararg = false;
        bool isKwargs = false;
        if (checkOp("**")) { pos++; isKwargs = true; }
        else if (checkOp("*")) {
            pos++;
            // 裸 `*`：`*` 后紧跟 `,` 或 `)`，本身不是参数，标记后续为仅关键字
            if (checkOp(",") || checkOp(")")) afterKwonly = true;
            else isVararg = true;
        }
        // 裸 * 后可能留下一个 ','（如 `*, k`）——消费它再继续
        if (afterKwonly && checkOp(",")) { pos++; continue; }
        if (checkOp(")")) break;
        // 参数属性：private / public / readonly
        std::string visibility;
        if (cur().type == TokType::NAME &&
            (cur().text == "private" || cur().text == "public" || cur().text == "readonly") &&
            peek().type == TokType::NAME) {
            visibility = cur().text;
            pos++;
        }
        Token name = expectName("参数名");
        arg* a = make<arg>();
        a->name = name.text;
        a->vararg = isVararg;
        a->kwargs = isKwargs;
        a->kwonly = afterKwonly;
        a->visibility = visibility;
        if (matchOp(":")) a->annotation = parseType();
        AST* def = nullptr;
        if (allowDefaults && matchOp("=")) {
            def = parseTest();
            seenDefault = true;
        }
        // 仅关键字参数必须有默认值（当前默认值按尾部对齐，无默认值会破坏对齐）
        if (afterKwonly && !def)
            err(strfmt("仅关键字参数 '", name.text, "' 必须有默认值"));
        // *args / 仅关键字参数不受“默认值之后不可无默认值”限制
        if (seenDefault && !def && !isVararg && !afterKwonly)
            err(strfmt("参数 '", name.text, "'：有默认值的参数之后不能出现无默认值参数"));
        res->args.push_back(a);
        if (def) res->defaults.push_back(def);
        if (!checkOp(",")) break;
        pos++;
    }
    expectOp(")");
    return res;
}

bool Parser::looksLikeMacroDef() const {
    if (!checkName("macro")) return false;
    const Token& n = peek();          // 宏名必须是合法标识符
    if (n.type != TokType::NAME || isKeyword(n.text)) return false;
    const Token& p = peek(2);         // 后接形参列表 '('，区别于 `macro(x)` 调用
    return p.type == TokType::OP && p.text == "(";
}

bool Parser::looksLikeExtendDef() const {
    if (!checkName("extend")) return false;
    size_t i = pos + 1;
    int depth = 0;
    bool sawTarget = false;
    while (i < toks.size()) {
        const Token& t = toks[i];
        if (t.type == TokType::NEWLINE || t.type == TokType::EOF_ ||
            t.type == TokType::INDENT || t.type == TokType::DEDENT)
            return false;
        if (t.type == TokType::OP) {
            if (t.text == "(" || t.text == "[" || t.text == "{") {
                depth++;
                sawTarget = true;
            } else if (t.text == ")" || t.text == "]" || t.text == "}") {
                depth--;
            } else if (depth == 0 && t.text == ":") {
                // `extend Type:` 需要类型表达式；`extend:` 是标签、`extend: T = ...` 是注解赋值
                return sawTarget;
            } else if (depth == 0 && (t.text == "=" || t.text == "," || t.text == ";")) {
                // 赋值/逗号/分号开头的语句不是扩展块（extend 作为普通标识符）
                return false;
            }
        }
        if (depth == 0 && (t.type == TokType::NAME || t.type == TokType::NUMBER ||
                           t.type == TokType::STRING))
            sawTarget = true;
        i++;
    }
    return false;
}

AST* Parser::parseMacroDef() {
    MacroDef* n = make<MacroDef>();
    pos++;   // macro
    n->name = expectName("宏名").text;
    n->args = parseArguments(false, false);
    n->body = parseBlock();
    return n;
}

AST* Parser::parseExtendDef() {
    ExtendDef* n = make<ExtendDef>();
    pos++;   // extend
    n->target = parseTest();
    n->body = parseBlock();
    for (auto* s : n->body)
        if (!dynamic_cast<FunctionDef*>(s))
            err("extend 块内只能定义方法（def）");
    return n;
}

// Swift 风格类型扩展块：extension Foo: ... / extension type Foo: ...
// 支持 def 方法、Swift 计算属性（name: get:/set(v):）与下标 subscript(i)。
// 方法同时写入类方法表（cls->methods，使 __get_*/__set_* 属性分发可见）与扩展方法槽。
bool Parser::looksLikeExtensionDef() const {
    if (!checkName("extension")) return false;
    size_t i = pos + 1;
    if (i < toks.size() && toks[i].type == TokType::NAME && toks[i].text == "type") i++;
    if (i >= toks.size() || toks[i].type != TokType::NAME || isKeyword(toks[i].text))
        return false;
    int depth = 0;
    for (; i < toks.size(); i++) {
        const Token& t = toks[i];
        if (t.type == TokType::NEWLINE || t.type == TokType::EOF_ ||
            t.type == TokType::INDENT || t.type == TokType::DEDENT)
            return false;
        if (t.type == TokType::OP) {
            if (t.text == "(" || t.text == "[" || t.text == "{") depth++;
            else if (t.text == ")" || t.text == "]" || t.text == "}") depth--;
            else if (depth == 0 && t.text == ":") return true;
            else if (depth == 0 && (t.text == "=" || t.text == "," || t.text == ";"))
                return false;
        }
    }
    return false;
}

AST* Parser::parseExtensionDef() {
    pos++;   // extension
    if (checkName("type") && peek().type == TokType::NAME)
        pos++;   // 可选的 type 关键字：extension type Foo:
    AST* target = parseTest();
    ExtendDef* n = make<ExtendDef>();
    n->target = target;
    n->intoClass = true;
    bool prevCB = inClassBody;
    inClassBody = true;
    std::vector<AST*> raw = parseBlock();
    inClassBody = prevCB;
    // 复用类体成员脱糖：PropertyDef/SubscriptDef → __get_* / __set_* / __getitem__ 方法
    ClassDef* tmp = make<ClassDef>();
    tmp->body = std::move(raw);
    desugarClassMembers(tmp);
    for (auto* st : tmp->body) {
        auto* fd = dynamic_cast<FunctionDef*>(st);
        if (!fd)
            err("extension 块只支持方法 def、计算属性 get/set 与下标 subscript（不支持新增存储字段）");
        n->body.push_back(fd);
    }
    return n;
}

// 名义新类型：extension type Meters = float
// 脱糖为独立包装类 Name（持有 .value），isinstance 与普通类型隔离；
// 算术运算透传底层值并重新包装结果，比较运算直接作用于底层值。
AST* Parser::parseExtensionNewtype() {
    pos++;   // extension
    pos++;   // type
    std::string typeName = expectName("新类型名").text;
    expectOp("=");
    AST* underlying = parseTest();   // 底层类型表达式（消费并校验语法）
    (void)underlying;
    expectNewline();

    ClassDef* cd = make<ClassDef>();
    cd->name = typeName;

    auto mkN = [&](const std::string& id) -> AST* {
        Name* n = make<Name>(); n->id = id; return n;
    };
    auto mkSelfField = [&](const std::string& f) -> AST* {
        Attribute* a = make<Attribute>();
        a->value = mkN("self"); a->attr = f; return a;
    };
    auto mkClassRef = [&]() -> AST* { return mkN(typeName); };
    auto mkIsInstName = [&](AST* valExpr) -> AST* {
        Call* c = make<Call>();
        c->func = mkN("isinstance");
        c->args.push_back(valExpr);
        c->args.push_back(mkClassRef());
        return c;
    };
    auto mkRet = [&](AST* expr) -> AST* {
        Return* r = make<Return>(); r->value = expr; return r;
    };
    auto mkCall1 = [&](AST* fnExpr, AST* arg) -> AST* {
        Call* c = make<Call>(); c->func = fnExpr; c->args.push_back(arg); return c;
    };

    // __unwrap(self, o)：o 若是本类型实例则取 .value，否则原样返回
    {
        If* iff = make<If>();
        iff->test = mkIsInstName(mkN("o"));
        Attribute* va = make<Attribute>();
        va->value = mkN("o"); va->attr = "value";
        iff->body.push_back(mkRet(va));
        std::vector<AST*> body = {iff, mkRet(mkN("o"))};
        cd->body.push_back(makeMethod("__unwrap", {"self", "o"}, body));
    }

    // __init__(self, value)：幂等解包后存入 self.value
    {
        If* iff = make<If>();
        iff->test = mkIsInstName(mkN("value"));
        Attribute* va = make<Attribute>();
        va->value = mkN("value"); va->attr = "value";
        Assign* asgV = make<Assign>();
        asgV->targets.push_back(mkN("value"));
        asgV->value = va;
        iff->body.push_back(asgV);
        Assign* asgS = make<Assign>();
        asgS->targets.push_back(mkSelfField("value"));
        asgS->value = mkN("value");
        std::vector<AST*> body = {iff, asgS};
        cd->body.push_back(makeMethod("__init__", {"self", "value"}, body));
    }

    // __unwrap_self 辅助：直接 self.value 的调用表达式 self.__unwrap(x)
    auto uvOther = [&]() -> AST* {
        Attribute* m = make<Attribute>();
        m->value = mkN("self"); m->attr = "__unwrap";
        return mkCall1(m, mkN("o"));
    };
    auto selfVal = [&]() -> AST* { return mkSelfField("value"); };

    // unwrap(self) 公开取值方法
    cd->body.push_back(makeMethod("unwrap", {"self"}, {mkRet(selfVal())}));

    // __str__ / __repr__
    for (const char* dn : {"__str__", "__repr__"}) {
        cd->body.push_back(makeMethod(dn, {"self"},
            {mkRet(mkCall1(mkN("str"), selfVal()))}));
    }

    // 算术运算（前向与反向）：结果重新包装为本类型
    struct ArithSpec { const char* name; int64_t op; bool rev; };
    const ArithSpec ariths[] = {
        {"__add__", Add, false}, {"__radd__", Add, true},
        {"__sub__", Sub, false}, {"__rsub__", Sub, true},
        {"__mul__", Mult, false}, {"__rmul__", Mult, true},
        {"__div__", Div, false}, {"__rdiv__", Div, true},
        {"__mod__", Mod, false}, {"__rmod__", Mod, true},
        {"__pow__", Pow, false}, {"__rpow__", Pow, true},
        {"__floordiv__", FloorDiv, false}, {"__rfloordiv__", FloorDiv, true},
    };
    for (auto& sp : ariths) {
        BinOp* b = make<BinOp>();
        b->op = sp.op;
        b->left = sp.rev ? uvOther() : selfVal();
        b->right = sp.rev ? selfVal() : uvOther();
        cd->body.push_back(makeMethod(sp.name, {"self", "o"},
                                      {mkRet(mkCall1(mkClassRef(), b))}));
    }

    // 比较运算：直接比较底层值（不包装结果）
    struct CmpSpec { const char* name; int64_t op; };
    const CmpSpec cmps[] = {
        {"__eq__", Eq}, {"__ne__", NotEq},
        {"__lt__", Lt}, {"__le__", LtE}, {"__gt__", Gt}, {"__ge__", GtE},
    };
    for (auto& sp : cmps) {
        Compare* c = make<Compare>();
        c->left = selfVal();
        c->ops.push_back(sp.op);
        c->comparators.push_back(uvOther());
        cd->body.push_back(makeMethod(sp.name, {"self", "o"}, {mkRet(c)}));
    }

    return cd;
}

AST* Parser::parseFunctionDef(std::vector<AST*> decorators) {
    FunctionDef* n = make<FunctionDef>();
    if (checkName("async")) { n->isAsync = true; pos++; }
    pos++;   // def
    n->name = expectName("函数名").text;
    // 泛型参数 <T, U> 或带约束 <T: Numeric>
    if (checkOp("<")) {
        pos++;
        while (true) {
            std::string tp = expectName("泛型参数").text;
            if (matchOp(":")) tp += ":" + expectName("约束概念").text;
            n->type_params.push_back(tp);
            if (matchOp(",")) continue;
            break;
        }
        expectOp(">");
    }
    n->args = parseArguments(true, true);
    if (matchOp("->")) n->returns = parseType();
    n->body = parseBlock();
    n->decorator_list = std::move(decorators);
    return n;
}

AST* Parser::parseClassDef(std::vector<AST*> decorators) {
    ClassDef* n = make<ClassDef>();
    pos++;   // class
    n->name = expectName("类名").text;
    if (checkOp("<")) {
        pos++;
        while (true) {
            n->type_params.push_back(expectName("泛型参数").text);
            if (matchOp(",")) continue;
            break;
        }
        expectOp(">");
    }
    if (matchOp("(")) {
        while (!checkOp(")")) {
            n->bases.push_back(parseTest());
            if (!checkOp(",")) break;
            pos++;
        }
        expectOp(")");
    }
    // implements I1, I2
    if (checkName("implements")) {
        pos++;
        while (true) {
            n->implements.push_back(expectName("接口名").text);
            if (!checkOp(",")) break;
            pos++;
        }
    }
    // Kotlin/Ruby/Dart 风格委托：class C(Base) by self.g（未定义的成员转发到 self.g）
    if (checkName("by")) {
        pos++;
        n->delegateBy = parseExprList();
    }
    inClassBody = true;
    n->body = parseBlock();
    inClassBody = false;
    desugarClassMembers(n);
    n->decorator_list = std::move(decorators);
    return n;
}

AST* Parser::parseInterfaceDef() {
    InterfaceDef* n = make<InterfaceDef>();
    pos++;   // interface
    n->name = expectName("接口名").text;
    n->body = parseBlock();
    return n;
}

AST* Parser::parseEnumDef() {
    EnumDef* n = make<EnumDef>();
    pos++;   // enum
    n->name = expectName("枚举名").text;
    expectOp(":");
    expectType(TokType::NEWLINE, "换行");
    expectType(TokType::INDENT, "缩进块");
    while (!checkType(TokType::DEDENT) && !atEnd()) {
        Token name = expectName("枚举成员名");
        if (matchOp("=")) {
            Assign* a = make<Assign>();
            Name* target = make<Name>();
            target->id = name.text;
            a->targets.push_back(target);
            a->value = parseTest();
            n->body.push_back(a);
        } else {
            Name* nm = make<Name>();
            nm->id = name.text;
            ExprStmt* s = make<ExprStmt>();
            s->value = nm;
            n->body.push_back(s);
        }
        expectNewline();
    }
    expectType(TokType::DEDENT, "块结束");
    if (n->body.empty()) err("枚举不能为空");
    return n;
}

AST* Parser::parseImport() {
    if (checkName("from")) {
        ImportFrom* n = make<ImportFrom>();
        pos++;
        // 模块路径（支持前导点的相对形式，如 from . import x）
        std::string modName;
        while (matchOp(".")) modName += ".";
        if (cur().type == TokType::NAME && !isKeyword(cur().text)) {
            modName += expectName().text;
            while (matchOp(".")) modName += "." + expectName().text;
        }
        n->module = modName;
        if (!checkName("import")) err("期望 'import'");
        pos++;
        // 支持括号包裹的跨行列表：from m import (a, b,
        //                                    c)
        bool paren = false;
        if (checkOp("(")) { paren = true; pos++; }
        while (true) {
            Alias* a = make<Alias>();
            if (checkOp("*")) {
                // from m import *：导入模块的公开名字（遵循 __all__）
                pos++;
                a->name = "*";
                n->names.push_back(a);
                break;
            }
            a->name = expectName("导入名").text;
            if (matchName("as")) a->asname = expectName().text;
            n->names.push_back(a);
            if (!checkOp(",")) break;
            pos++;
            if (paren && checkOp(")")) break;   // 允许尾逗号
        }
        if (paren) expectOp(")");
        return n;
    }
    // Swift 风格选择性导入：import [import-kind] 模块名.符号名
    // 仅当「种类词 + 非关键字模块名 + '.'」同时成立时按选择性导入解析；
    // 否则（import struct / import class; / import struct as s / import class.foo）
    // 仍走普通模块导入，把种类词当作名为该词的包（x-lang 有内置模块 struct 等）。
    pos++;   // import
    if (cur().type == TokType::NAME && isImportKindWord(cur().text) &&
        peek().type == TokType::NAME && !isKeyword(peek().text) &&
        peek(2).type == TokType::OP && peek(2).text == ".") {
        std::string kind = cur().text;
        pos++;   // import-kind
        std::vector<std::string> segs;
        segs.push_back(expectName("模块名").text);
        while (matchOp(".")) {
            if (checkOp("*")) { pos++; segs.push_back("*"); break; }   // mod.* 通配
            segs.push_back(expectName("符号名").text);
        }
        if (segs.size() < 2) err("选择性 import 需要 模块名.符号名 形式");
        ImportFrom* sel = make<ImportFrom>();
        sel->kind = kind;
        for (size_t i = 0; i + 1 < segs.size(); i++) {
            if (i) sel->module += ".";
            sel->module += segs[i];
        }
        Alias* a = make<Alias>();
        a->name = segs.back();
        if (matchName("as")) a->asname = expectName().text;
        sel->names.push_back(a);
        return sel;
    }
    Import* n = make<Import>();
    while (true) {
        Alias* a = make<Alias>();
        // 支持前导点的相对形式：import .m / import ..pkg.m
        while (matchOp(".")) a->name += ".";
        // `import class` / `import enum` 等：种类词没有跟 模块名.符号名 时，
        // 视为导入名为该种类词的包（关键字也可作模块名）
        if (cur().type == TokType::NAME && isImportKindWord(cur().text))
            a->name += toks[pos++].text;
        else
            a->name += expectName("模块名").text;
        while (matchOp(".")) {
            if (cur().type == TokType::NAME && isImportKindWord(cur().text))
                a->name += "." + toks[pos++].text;
            else
                a->name += "." + expectName().text;
        }
        if (matchName("as")) a->asname = expectName().text;
        n->names.push_back(a);
        if (!checkOp(",")) break;
        pos++;
    }
    return n;
}

// ---------------------------------------------------------------- match
AST* Parser::parseMatch() { return parseMatchCore(false); }

// match/when 共用解析；asExpr=true 时产出 MatchExp（块 when/match 表达式）
AST* Parser::parseMatchCore(bool asExpr) {
    AST* n = asExpr ? static_cast<AST*>(make<MatchExp>()) : static_cast<AST*>(make<Match>());
    pos++;   // match / when
    AST* subject = parseExprList();
    expectOp(":");
    expectType(TokType::NEWLINE, "换行");
    expectType(TokType::INDENT, "缩进块");
    while (checkName("case")) {
        pos++;
        MatchCase* c = make<MatchCase>();
        c->pattern = parsePattern();
        if (matchName("if")) c->guard = parseTest();
        c->body = parseBlock();
        if (asExpr) static_cast<MatchExp*>(n)->cases.push_back(c);
        else static_cast<Match*>(n)->cases.push_back(c);
    }
    expectType(TokType::DEDENT, "块结束");
    if ((asExpr ? static_cast<MatchExp*>(n)->cases : static_cast<Match*>(n)->cases).empty())
        err(asExpr ? "when 表达式至少需要一个 case" : "match 语句至少需要一个 case");
    if (asExpr) {
        static_cast<MatchExp*>(n)->subject = subject;
        blockExprEnd = true;   // 缩进块的 DEDENT 已消费
    } else {
        static_cast<Match*>(n)->subject = subject;
    }
    return n;
}

AST* Parser::parsePattern() { return parseOrPattern(); }

AST* Parser::parseOrPattern() {
    AST* first = parseClosedPattern();
    if (!checkOp("|")) return first;
    MatchOr* n = make<MatchOr>();
    n->patterns.push_back(first);
    while (matchOp("|")) n->patterns.push_back(parseClosedPattern());
    return n;
}

AST* Parser::parseClosedPattern() {
    AST* p = parseClosedPatternInner();
    // as 绑定：pattern as name
    if (checkName("as")) {
        pos++;
        MatchAs* n = make<MatchAs>();
        n->pattern = p;
        n->name = expectName("绑定名").text;
        return n;
    }
    return p;
}

AST* Parser::parseClosedPatternInner() {
    // 字面量
    if (checkType(TokType::NUMBER)) {
        MatchValue* n = make<MatchValue>();
        const Token& t = cur();
        Constant* c = make<Constant>();
        if (t.isFloat) c->value = t.floatVal; else c->value = t.intVal;
        n->value = c;
        pos++;
        return n;
    }
    if (checkType(TokType::STRING)) {
        MatchValue* n = make<MatchValue>();
        Constant* c = make<Constant>();
        c->value = cur().strVal;
        n->value = c;
        pos++;
        return n;
    }
    if (checkName("True") || checkName("False") || checkName("None")) {
        MatchSingleton* n = make<MatchSingleton>();
        n->value = cur().text;
        pos++;
        return n;
    }
    // 序列模式 [a, b] / (a, b)
    if (checkOp("[") || checkOp("(")) {
        char close = checkOp("[") ? ']' : ')';
        pos++;
        MatchSequence* n = make<MatchSequence>();
        while (true) {
            if (checkOp(std::string(1, close).c_str())) break;
            n->patterns.push_back(parsePattern());
            if (!checkOp(",")) break;
            pos++;
            if (checkOp(std::string(1, close).c_str())) break;   // 尾随逗号
        }
        expectOp(std::string(1, close).c_str());
        return n;
    }
    // 字典模式 {"k": p}
    if (checkOp("{")) {
        pos++;
        MatchMapping* n = make<MatchMapping>();
        while (!checkOp("}")) {
            if (checkOp("**")) {
                pos++;
                n->rest = expectName("剩余绑定名").text;
                if (checkOp(",")) pos++;
                break;   // **rest 必须是最后一项
            }
            if (checkType(TokType::STRING)) {
                Constant* k = make<Constant>();
                k->value = cur().strVal;
                n->keys.push_back(k);
                pos++;
            } else if (checkType(TokType::NAME)) {
                Constant* k = make<Constant>();
                k->value = cur().text;
                n->keys.push_back(k);
                pos++;
            } else {
                err("字典模式的键必须是字符串");
            }
            expectOp(":");
            n->patterns.push_back(parsePattern());
            if (!checkOp(",")) break;
            pos++;
        }
        expectOp("}");
        return n;
    }
    // 通配符 / 绑定 / 消费模式
    if (checkType(TokType::NAME)) {
        std::string name = cur().text;
        pos++;
        if (name == "_") {
            MatchAs* n = make<MatchAs>();
            n->name = "_";
            return n;
        }
        // 类模式 Name(p1, p2, k=v)：匹配实例类型并按位置/关键字匹配成员
        if (checkOp("(")) {
            pos++;
            MatchClass* n = make<MatchClass>();
            n->className = name;
            while (!checkOp(")")) {
                // 关键字参数：name = pattern
                if (cur().type == TokType::NAME && peek().type == TokType::OP &&
                    peek().text == "=") {
                    n->kwNames.push_back(cur().text);
                    pos += 2;
                    n->kwPatterns.push_back(parsePattern());
                } else {
                    n->patterns.push_back(parsePattern());
                }
                if (!checkOp(",")) break;
                pos++;
            }
            expectOp(")");
            return n;
        }
        MatchAs* n = make<MatchAs>();
        n->name = name;
        return n;
    }
    // 负数字面量
    if (checkOp("-") && peek().type == TokType::NUMBER) {
        pos++;
        MatchValue* n = make<MatchValue>();
        UnaryOp* u = make<UnaryOp>();
        u->op = USub;
        Constant* c = make<Constant>();
        if (cur().isFloat) c->value = cur().floatVal; else c->value = cur().intVal;
        u->operand = c;
        n->value = u;
        pos++;
        return n;
    }
    err("无法识别的模式");
}

// ---------------------------------------------------------------- 表达式
AST* Parser::parseExprList() {
    AST* first = parseTest();
    if (!checkOp(",")) return first;
    Tuple* t = make<Tuple>();
    t->elts.push_back(first);
    while (matchOp(",")) {
        if (checkOp("=") || checkOp(")") || checkOp("]") || checkOp("}") ||
            checkOp(":") || checkType(TokType::NEWLINE) || atEnd())
            break;
        t->elts.push_back(parseTest());
    }
    return t;
}

AST* Parser::parseTest() {
    AST* e = parseTestInner();
    finishNode(e);
    return e;
}

AST* Parser::parseTestInner() {
    if (checkName("yield")) return parseYield();
    if (checkName("await")) {
        Await* n = make<Await>();
        pos++;
        n->value = parseTest();
        return n;
    }
    if (checkName("lambda")) return parseLambda();
    // 块表达式：表达式位置的 if / when / try（后跟缩进块，值为块内最后一个表达式语句）
    if (!noCondExpr) {
        if (checkName("if")) return parseBlockIfExp();
        if (checkName("when")) return parseMatchCore(true);
        if (checkName("try")) return parseTryExp();
    }
    AST* e = parseOr();
    // 空值合并 ??（仅左值为 None 时取右值；优先级低于 or，高于 as/条件表达式）
    while (checkOp("??")) {
        pos++;
        Coalesce* co = make<Coalesce>();
        co->left = e;
        co->right = parseOr();
        e = co;
    }
    // as / satisfies 类型断言链（低优先级）
    while (checkName("as") || checkName("satisfies")) {
        bool sat = checkName("satisfies");
        pos++;
        TypeAssert* ta = make<TypeAssert>();
        ta->value = e;
        ta->type = parseType();
        ta->satisfies = sat;
        e = ta;
    }
    // 管道 |>（F#/Elixir 风格）：x |> f(a) → f(a, x)；x |> _.name → x.name
    while (checkOp("|>")) {
        Token pipeTok = cur();
        pos++;
        AST* rhs = parsePostfix();
        AST* p = makePipe(e, rhs);
        p->line = pipeTok.line; p->col = pipeTok.col;
        e = p;
    }
    // 条件表达式：a if cond else b（推导式等上下文禁用）
    if (!noCondExpr && checkName("if")) {
        if (!openTernaryOK) {
            pos++;
            IfExp* ie = make<IfExp>();
            ie->body = e;
            ie->test = parseTest();
            if (!matchName("else")) err("条件表达式缺少 else");
            ie->orelse = parseTest();
            e = ie;
        } else {
            // 语句顶层允许缺 else：剩下的 `if cond` 交给后缀修饰符处理（Ruby 风格）
            size_t save = pos;
            pos++;
            AST* test = parseTest();
            if (matchName("else")) {
                IfExp* ie = make<IfExp>();
                ie->body = e;
                ie->test = test;
                ie->orelse = parseTest();
                e = ie;
            } else {
                pos = save;   // 回退：`if` 留给 parseSimpleStmt 的后缀修饰符
            }
        }
    }
    return e;
}

AST* Parser::parseYield() {
    Yield* n = make<Yield>();
    pos++;   // yield
    if (!checkType(TokType::NEWLINE) && !checkOp(")") && !checkOp(",") &&
        !checkOp("]") && !checkOp("}") && !checkOp(":") && !checkOp(";") && !atEnd() &&
        !checkType(TokType::DEDENT)) {
        n->value = parseTest();
    }
    return n;
}

AST* Parser::parseLambda() {
    Lambda* n = make<Lambda>();
    pos++;   // lambda
    arguments* args = make<arguments>();
    if (checkOp("(")) {
        pos++;
        bool seenDefault = false;
        while (!checkOp(")")) {
            Token name = expectName("lambda 参数");
            arg* a = make<arg>();
            a->name = name.text;
            AST* def = nullptr;
            if (matchOp("=")) { def = parseTest(); seenDefault = true; }
            if (seenDefault && !def)
                err(strfmt("lambda 参数 '", name.text, "'：默认值参数后不能有无默认值参数"));
            args->args.push_back(a);
            if (def) args->defaults.push_back(def);
            if (!checkOp(",")) break;
            pos++;
        }
        expectOp(")");
    } else if (cur().type == TokType::NAME && peek().type == TokType::OP &&
               (peek().text == ":" || peek().text == "=" || peek().text == ",")) {
        // 无括号参数：lambda x: ... / lambda x, y=1: ...
        bool seenDefault = false;
        while (cur().type == TokType::NAME) {
            Token name = cur();
            pos++;
            arg* a = make<arg>();
            a->name = name.text;
            AST* def = nullptr;
            if (matchOp("=")) { def = parseTest(); seenDefault = true; }
            if (seenDefault && !def)
                err(strfmt("lambda 参数 '", name.text, "'：默认值参数后不能有无默认值参数"));
            args->args.push_back(a);
            if (def) args->defaults.push_back(def);
            if (!checkOp(",")) break;
            pos++;
        }
    }
    n->args = args;
    expectOp(":");
    n->body = parseTest();
    return n;
}

AST* Parser::parseOr() {
    AST* first = parseAnd();
    if (!checkName("or")) return first;
    BoolOp* n = make<BoolOp>();
    n->op = Or;
    n->values.push_back(first);
    while (matchName("or")) n->values.push_back(parseAnd());
    return n;
}

AST* Parser::parseAnd() {
    AST* first = parseNot();
    if (!checkName("and")) return first;
    BoolOp* n = make<BoolOp>();
    n->op = And;
    n->values.push_back(first);
    while (matchName("and")) n->values.push_back(parseNot());
    return n;
}

// 类体属性：进入时 cur 是尾随的 ':'（或裸 ':'），后跟 get/set/willSet/didSet 访问器块
AST* Parser::parseClassProperty(const std::string& name, ast::AST* anno,
                                ast::AST* init, std::vector<ast::AST*> decorators) {
    PropertyDef* n = make<PropertyDef>();
    n->name = name;
    n->annotation = anno;
    n->initValue = init;
    n->decorator_list = std::move(decorators);
    expectOp(":");
    expectType(TokType::NEWLINE, "换行");
    expectType(TokType::INDENT, "属性访问器块");
    auto atAccessor = [&]() {
        if (!(checkName("get") || checkName("set") ||
              checkName("willSet") || checkName("didSet")))
            return false;
        if (peek().type == TokType::OP && peek().text == ":") return true;
        // set(v) / willSet(nv) / didSet(old) 带参形式
        return (checkName("set") || checkName("willSet") || checkName("didSet")) &&
               peek().type == TokType::OP && peek().text == "(";
    };
    while (atAccessor()) {
        std::string kind = cur().text;
        pos++;
        AccessorDef* a = make<AccessorDef>();
        a->kind = kind;
        if (kind == "get") {
            matchOp("(");
            if (checkOp(")")) { pos++; }
        } else {
            if (matchOp("(")) {
                if (cur().type == TokType::NAME && !isKeyword(cur().text) &&
                    peek().type == TokType::OP && peek().text == ")") {
                    a->param = cur().text;
                    pos++;
                }
                expectOp(")");
            }
            if (a->param.empty())
                a->param = (kind == "set") ? "value"
                         : (kind == "willSet" ? "newValue" : "oldValue");
        }
        a->body = parseBlock();
        n->accessors.push_back(a);
    }
    expectType(TokType::DEDENT, "属性访问器块结束");
    if (n->accessors.empty())
        err(strfmt("属性 '", name, "' 的块至少需要一个 get/set/willSet/didSet"));
    blockExprEnd = true;   // 属性块已消费语句结尾
    return n;
}

// 类体下标：subscript(i): <直接块 = 只读 get> 或 get/set 访问器块
AST* Parser::parseSubscriptDef() {
    SubscriptDef* n = make<SubscriptDef>();
    pos++;   // subscript
    n->params = parseArguments(true, false);
    size_t save = pos;   // 位于 ':'
    expectOp(":");
    bool accessorForm = checkType(TokType::NEWLINE) &&
                        peek().type == TokType::INDENT &&
                        ((peek(2).type == TokType::NAME &&
                          (peek(2).text == "get" || peek(2).text == "set" ||
                           peek(2).text == "willSet" || peek(2).text == "didSet")) ||
                         peek(2).type == TokType::INDENT);
    if (accessorForm) {
        expectType(TokType::NEWLINE, "换行");
        expectType(TokType::INDENT, "缩进块");
        // 跳过空行/注释后 peek(2) 可能仍不精确，进入后再确认一次
        bool innerAccessor = (checkName("get") || checkName("set") ||
                              checkName("willSet") || checkName("didSet")) &&
                             peek().type == TokType::OP && peek().text == ":";
        if (!innerAccessor) {
            // 直接块 = 只读 get
            pos = save;
            AccessorDef* a = make<AccessorDef>();
            a->kind = "get";
            a->body = parseBlock();
            n->accessors.push_back(a);
            return n;
        }
        auto atAccessor = [&]() {
            if (!(checkName("get") || checkName("set") ||
                  checkName("willSet") || checkName("didSet")))
                return false;
            if (peek().type == TokType::OP && peek().text == ":") return true;
            return (checkName("set") || checkName("willSet") || checkName("didSet")) &&
                   peek().type == TokType::OP && peek().text == "(";
        };
        while (atAccessor()) {
            std::string kind = cur().text;
            pos++;
            AccessorDef* a = make<AccessorDef>();
            a->kind = kind;
            if (kind != "get") {
                if (matchOp("(")) {
                    if (cur().type == TokType::NAME && !isKeyword(cur().text) &&
                        peek().type == TokType::OP && peek().text == ")") {
                        a->param = cur().text;
                        pos++;
                    }
                    expectOp(")");
                }
                if (a->param.empty())
                    a->param = (kind == "set") ? "value"
                             : (kind == "willSet" ? "newValue" : "oldValue");
            } else {
                matchOp("(");
                if (checkOp(")")) { pos++; }
            }
            a->body = parseBlock();
            n->accessors.push_back(a);
        }
        expectType(TokType::DEDENT, "下标访问器块结束");
        if (n->accessors.empty())
            err("subscript 块至少需要一个 get/set");
        return n;
    }
    // 直接块：只读下标
    pos = save;
    AccessorDef* a = make<AccessorDef>();
    a->kind = "get";
    a->body = parseBlock();
    n->accessors.push_back(a);
    return n;
}

// ---- 类体成员脱糖：PropertyDef/SubscriptDef/包装器字段 → 普通方法与字段 ----
ast::AST* Parser::attrSelf(const std::string& attr) {
    Attribute* at = make<Attribute>();
    Name* b = make<Name>();
    b->id = "self";
    at->value = b;
    at->attr = attr;
    return at;
}

ast::FunctionDef* Parser::makeMethod(const std::string& name, std::vector<std::string> params,
                                     std::vector<ast::AST*> body) {
    FunctionDef* fd = make<FunctionDef>();
    fd->name = name;
    arguments* as = make<arguments>();
    for (auto& p : params) {
        arg* a = make<arg>();
        a->name = p;
        as->args.push_back(a);
    }
    fd->args = as;
    fd->body = std::move(body);
    return fd;
}

void Parser::desugarClassMembers(ast::ClassDef* cls) {
    // 元数据装饰器名单（与 compiler 的 isMetadataAttr 保持一致）；其余字段装饰器 = 属性包装器
    auto isMetaName = [](const std::string& n) {
        return n == "route" || n == "inject" || n == "serialize" ||
               n == "meta" || n == "attr";
    };
    auto decoratorName = [](ast::AST* d) -> std::string {
        if (auto* nm = dynamic_cast<Name*>(d)) return nm->id;
        if (auto* cl = dynamic_cast<Call*>(d))
            if (auto* fn = dynamic_cast<Name*>(cl->func)) return fn->id;
        return "";
    };
    // 访问器隐式返回：块内最后一个表达式语句 → return <expr>（显式 return 不受影响）
    auto returnify = [&](std::vector<ast::AST*>& body) {
        if (!body.empty()) {
            if (auto* es = dynamic_cast<ExprStmt*>(body.back())) {
                Return* r = make<Return>();
                r->line = es->line; r->col = es->col;
                r->value = es->value;
                body.back() = r;
            }
        }
    };
    auto mkName = [&](const std::string& id) -> ast::AST* {
        Name* n = make<Name>(); n->id = id; return n;
    };
    auto mkAttr = [&](ast::AST* base, const std::string& attr) -> ast::AST* {
        Attribute* a = make<Attribute>(); a->value = base; a->attr = attr; return a;
    };
    // not hasattr(self, "<attr>")
    auto mkNotHasAttr = [&](const std::string& attr) -> ast::AST* {
        Call* has = make<Call>();
        Name* haf = make<Name>(); haf->id = "hasattr";
        has->func = haf;
        Constant* cs = make<Constant>();
        cs->value = attr;
        has->args.push_back(mkName("self"));
        has->args.push_back(cs);
        UnaryOp* notn = make<UnaryOp>();
        notn->op = Not;
        notn->operand = has;
        return notn;
    };
    // if not hasattr(self, b): self.<b> = <init>
    auto mkLazyInit = [&](const std::string& backing, ast::AST* init) -> ast::AST* {
        If* iff = make<If>();
        iff->test = mkNotHasAttr(backing);
        Assign* asg = make<Assign>();
        asg->targets.push_back(mkAttr(mkName("self"), backing));
        asg->value = init;
        iff->body.push_back(asg);
        return iff;
    };
    auto mkRetSelf = [&](const std::string& attr) -> ast::AST* {
        Return* r = make<Return>();
        r->value = mkAttr(mkName("self"), attr);
        return r;
    };
    auto mkCallSelf = [&](const std::string& meth, std::vector<ast::AST*> args) -> ast::AST* {
        Call* c = make<Call>();
        c->func = mkAttr(mkName("self"), meth);
        for (auto* a : args) c->args.push_back(a);
        ExprStmt* es = make<ExprStmt>();
        es->value = c;
        return es;
    };

    // 单个属性的脱糖（PropertyDef 语句与包装器字段共用）
    auto desugarProp = [&](PropertyDef* pd, std::vector<ast::AST*>& out) {
        const std::string nm = pd->name;
        const std::string backing = "__" + nm + "_store";
        AccessorDef* getA = nullptr; AccessorDef* setA = nullptr;
        AccessorDef* willA = nullptr; AccessorDef* didA = nullptr;
        for (auto* an : pd->accessors) {
            auto* a = dynamic_cast<AccessorDef*>(an);
            if (!a) continue;
            if (a->kind == "get") getA = a;
            else if (a->kind == "set") setA = a;
            else if (a->kind == "willSet") willA = a;
            else if (a->kind == "didSet") didA = a;
        }
        // 属性包装器：存在非元数据装饰器
        ast::AST* ctorExpr = nullptr;
        bool hasWrapper = false;
        for (auto* d : pd->decorator_list) {
            std::string dn = decoratorName(d);
            if (!dn.empty() && isMetaName(dn)) continue;
            hasWrapper = true;
            if (!ctorExpr) ctorExpr = d;
        }
        if (hasWrapper && ctorExpr) {
            const std::string wrapField = "__" + nm + "_w";
            std::vector<ast::AST*> getBody;
            // 惰性建包装实例（每实例一次）：@Ctx(args) x = v → self.__x_w = Ctx(args, wrappedValue=v)
            {
                If* iff = make<If>();
                iff->test = mkNotHasAttr(wrapField);
                Call* ctorCall;
                if (auto* ct = dynamic_cast<Call*>(ctorExpr)) {
                    ctorCall = ct;   // 复用装饰器调用节点
                } else {
                    ctorCall = make<Call>();
                    ctorCall->func = ctorExpr;
                }
                if (pd->initValue) {
                    ctorCall->kw_names.push_back("wrappedValue");
                    ctorCall->kw_values.push_back(pd->initValue);
                }
                Assign* asg = make<Assign>();
                asg->targets.push_back(mkAttr(mkName("self"), wrapField));
                asg->value = ctorCall;
                iff->body.push_back(asg);
                getBody.push_back(iff);
            }
            if (getA) {
                // 显式 get：插入惰性构造后再执行访问器体
                returnify(getA->body);
                getBody.insert(getBody.end(), getA->body.begin(), getA->body.end());
            } else {
                getBody.push_back(mkRetSelf(wrapField + ".wrappedValue"));
                // mkRetSelf 只支持一层属性 → 用通用形式替换
                getBody.pop_back();
                Return* r = make<Return>();
                r->value = mkAttr(mkAttr(mkName("self"), wrapField), "wrappedValue");
                getBody.push_back(r);
            }
            out.push_back(makeMethod("__get_" + nm, {"self"}, getBody));
            // setter：显式 set 优先；否则默认写 wrappedValue
            std::vector<ast::AST*> setBody;
            if (setA) {
                returnify(setA->body);
                setBody = setA->body;
            } else {
                Assign* asg = make<Assign>();
                asg->targets.push_back(mkAttr(mkAttr(mkName("self"), wrapField), "wrappedValue"));
                asg->value = mkName("value");
                setBody.push_back(asg);
            }
            out.push_back(makeMethod("__set_" + nm, {"self", setA ? setA->param : "value"}, setBody));
            return;
        }
        // 计算属性：get/set 访问器
        if (getA) {
            returnify(getA->body);
            out.push_back(makeMethod("__get_" + nm, {"self"}, getA->body));
        }
        if (setA) {
            returnify(setA->body);
            out.push_back(makeMethod("__set_" + nm, {"self", setA->param}, setA->body));
            return;
        }
        if (getA) return;   // 只读计算属性已完成
        // 存储属性 + 观察器
        if (willA || didA) {
            if (!pd->initValue)
                err(strfmt("属性 '", nm, "'：带 willSet/didSet 的存储属性需要初值"));
            if (willA) {
                returnify(willA->body);
                out.push_back(makeMethod("__will_" + nm, {"self", willA->param}, willA->body));
            }
            if (didA) {
                returnify(didA->body);
                out.push_back(makeMethod("__did_" + nm, {"self", didA->param}, didA->body));
            }
            std::vector<ast::AST*> getBody;
            getBody.push_back(mkLazyInit(backing, pd->initValue));
            getBody.push_back(mkRetSelf(backing));
            out.push_back(makeMethod("__get_" + nm, {"self"}, getBody));
            // setter：willSet(new) → 惰性兜底 → 写入 → didSet(old)
            std::vector<ast::AST*> setBody;
            if (willA)
                setBody.push_back(mkCallSelf("__will_" + nm, {mkName("value")}));
            setBody.push_back(mkLazyInit(backing, pd->initValue));
            {
                Assign* oldAsg = make<Assign>();
                Name* on = make<Name>(); on->id = "__old_" + nm;
                oldAsg->targets.push_back(on);
                oldAsg->value = mkAttr(mkName("self"), backing);
                setBody.push_back(oldAsg);
            }
            {
                Assign* store = make<Assign>();
                store->targets.push_back(mkAttr(mkName("self"), backing));
                store->value = mkName("value");
                setBody.push_back(store);
            }
            if (didA)
                setBody.push_back(mkCallSelf("__did_" + nm, {mkName("__old_" + nm)}));
            out.push_back(makeMethod("__set_" + nm, {"self", "value"}, setBody));
            return;
        }
        err(strfmt("属性 '", nm, "' 的块至少需要一个 get/set/willSet/didSet"));
    };

    std::vector<ast::AST*> out;
    // by 委托：__delegate__ = ["g", ...]（self 字段路径）
    if (cls->delegateBy) {
        std::vector<ast::AST*> segs;
        ast::AST* e = cls->delegateBy;
        while (auto* at = dynamic_cast<Attribute*>(e)) {
            Constant* cs = make<Constant>();
            cs->value = at->attr;
            segs.push_back(cs);
            e = at->value;
        }
        auto* root = dynamic_cast<Name*>(e);
        if (!root || root->id != "self" || segs.empty())
            err("by 后只能是 self.字段 路径（如 class C(Base) by self.g）");
        List* lst = make<List>();
        for (size_t i = segs.size(); i-- > 0;) lst->elts.push_back(segs[i]);
        Assign* asg = make<Assign>();
        Name* dn = make<Name>();
        dn->id = "__delegate__";
        asg->targets.push_back(dn);
        asg->value = lst;
        out.push_back(asg);
    }
    for (auto* stmt : cls->body) {
        if (auto* pd = dynamic_cast<PropertyDef*>(stmt)) {
            desugarProp(pd, out);
            continue;
        }
        // 下标：__getitem__ / __setitem__
        if (auto* sd = dynamic_cast<SubscriptDef*>(stmt)) {
            std::vector<std::string> idxParams = {"self"};
            if (auto* ags = dynamic_cast<arguments*>(sd->params))
                for (auto* an : ags->args)
                    if (auto* a = dynamic_cast<arg*>(an)) idxParams.push_back(a->name);
            for (auto* an : sd->accessors) {
                auto* a = dynamic_cast<AccessorDef*>(an);
                if (!a) continue;
                if (a->kind == "get") {
                    returnify(a->body);
                    out.push_back(makeMethod("__getitem__", idxParams, a->body));
                } else if (a->kind == "set") {
                    returnify(a->body);
                    std::vector<std::string> ps = idxParams;
                    ps.push_back(a->param);
                    out.push_back(makeMethod("__setitem__", ps, a->body));
                } else {
                    err("subscript 只支持 get/set 访问器");
                }
            }
            continue;
        }
        // 字段装饰器（非元数据）→ 属性包装器：@Ctx() x = v
        auto wrapperFromField = [&](ast::AST* nameNode, ast::AST* anno, ast::AST* init,
                                    const std::vector<ast::AST*>& decos,
                                    std::vector<ast::AST*>& outList) -> bool {
            ast::AST* ctor = nullptr;
            for (auto* d : decos) {
                std::string dn = decoratorName(d);
                if (!dn.empty() && isMetaName(dn)) continue;
                if (!ctor) ctor = d;
            }
            if (!ctor) return false;
            auto* pd = make<PropertyDef>();
            if (auto* nm = dynamic_cast<Name*>(nameNode)) {
                pd->name = nm->id;
                pd->annotation = anno;
                pd->initValue = init;
                pd->decorator_list.push_back(ctor);
                desugarProp(pd, outList);
                return true;
            }
            return false;
        };
        if (auto* as = dynamic_cast<Assign*>(stmt);
            as && !as->decorator_list.empty() && as->targets.size() == 1) {
            if (wrapperFromField(as->targets[0], nullptr, as->value, as->decorator_list, out))
                continue;
        }
        if (auto* aa = dynamic_cast<AnnAssign*>(stmt); aa && !aa->decorator_list.empty()) {
            if (wrapperFromField(aa->target, aa->annotation, aa->value, aa->decorator_list, out))
                continue;
        }
        out.push_back(stmt);
    }
    cls->body = std::move(out);
}

AST* Parser::parseBlockIfExp() {
    BlockIfExp* n = make<BlockIfExp>();
    pos++;   // if
    while (true) {
        BlockIfArm* arm = make<BlockIfArm>();
        arm->test = parseExprList();
        arm->body = parseBlock();
        n->arms.push_back(arm);
        if (!checkName("elif")) break;
        pos++;
    }
    if (checkName("else")) { pos++; n->orelse = parseBlock(); }
    blockExprEnd = true;
    return n;
}

// 块 try 表达式：x = try: <block> except E as e: <block> else: <block> finally: <block>
AST* Parser::parseTryExp() {
    TryExp* n = make<TryExp>();
    pos++;   // try
    n->body = parseBlock();
    while (checkName("except")) {
        pos++;
        ExceptHandler* h = make<ExceptHandler>();
        if (!checkOp(":")) {
            h->type = parseOr();
            if (matchName("as")) {
                if (cur().type != TokType::NAME) err("except ... as 后需要变量名");
                h->name = cur().text;
                pos++;
            }
        }
        h->body = parseBlock();
        n->handlers.push_back(h);
    }
    if (n->handlers.empty() && !checkName("finally") && !checkName("else"))
        err("try 表达式必须至少有一个 except 或 finally");
    if (checkName("else")) { pos++; n->orelse = parseBlock(); }
    if (checkName("finally")) { pos++; n->finalbody = parseBlock(); }
    blockExprEnd = true;
    return n;
}

AST* Parser::parseNot() {
    if (checkName("not")) {
        UnaryOp* n = make<UnaryOp>();
        n->op = Not;
        pos++;
        n->operand = parseNot();
        return n;
    }
    return parseComparison();
}

AST* Parser::parseComparison() {
    if (noCmp) return parseBitOr();
    AST* left = parseBitOr();
    auto isCmpStart = [&]() -> bool {
        if (checkOp("==") || checkOp("!=") || checkOp("<") || checkOp(">") ||
            checkOp("<=") || checkOp(">="))
            return true;
        if (checkName("in") || checkName("is")) return true;
        if (checkName("instanceof")) return true;
        if (checkName("not") && peek().type == TokType::NAME && peek().text == "in")
            return true;
        return false;
    };
    if (!isCmpStart()) return left;
    Compare* n = make<Compare>();
    n->left = left;
    while (isCmpStart()) {
        int64_t op;
        if (checkOp("==")) { op = Eq; pos++; }
        else if (checkOp("!=")) { op = NotEq; pos++; }
        else if (checkOp("<")) { op = Lt; pos++; }
        else if (checkOp(">")) { op = Gt; pos++; }
        else if (checkOp("<=")) { op = LtE; pos++; }
        else if (checkOp(">=")) { op = GtE; pos++; }
        else if (checkName("instanceof")) {
            // instanceof 单独处理：不走 ops/comparators（结构不同）
            pos++;
            Instanceof* io = make<Instanceof>();
            io->value = left;
            io->type = parseType();
            // 继续链（把已有 ops 合并——简化：instanceof 结束链）
            return io;
        }
        else if (checkName("in")) { op = In; pos++; }
        else if (checkName("is")) { pos++; op = matchName("not") ? IsNot : Is; }
        else if (checkName("not")) {
            pos++;
            if (!checkName("in")) err("期望 'in'");
            pos++;
            op = NotIn;
        }
        else err("无效的比较运算符");
        n->ops.push_back(op);
        n->comparators.push_back(parseBitOr());
    }
    return n;
}

AST* Parser::parseBitOr() {
    AST* left = parseBitXor();
    while (checkOp("|")) {
        pos++;
        BinOp* n = make<BinOp>();
        n->left = left; n->op = BitOr; n->right = parseBitXor();
        left = n;
    }
    return left;
}
AST* Parser::parseBitXor() {
    AST* left = parseBitAnd();
    while (checkOp("^")) {
        pos++;
        BinOp* n = make<BinOp>();
        n->left = left; n->op = BitXor; n->right = parseBitAnd();
        left = n;
    }
    return left;
}
AST* Parser::parseBitAnd() {
    AST* left = parseShift();
    while (checkOp("&")) {
        pos++;
        BinOp* n = make<BinOp>();
        n->left = left; n->op = BitAnd; n->right = parseShift();
        left = n;
    }
    return left;
}
AST* Parser::parseShift() {
    AST* left = parseArith();
    while (checkOp("<<") || checkOp(">>")) {
        int64_t op = checkOp("<<") ? LShift : RShift;
        pos++;
        BinOp* n = make<BinOp>();
        n->left = left; n->op = op; n->right = parseArith();
        left = n;
    }
    return left;
}
AST* Parser::parseArith() {
    AST* left = parseTerm();
    while (checkOp("+") || checkOp("-")) {
        int64_t op = checkOp("+") ? Add : Sub;
        pos++;
        BinOp* n = make<BinOp>();
        n->left = left; n->op = op; n->right = parseTerm();
        left = n;
    }
    return left;
}
AST* Parser::parseTerm() {
    AST* left = parseFactor();
    while (checkOp("*") || checkOp("/") || checkOp("//") || checkOp("%")) {
        int64_t op;
        if (checkOp("*")) op = Mult;
        else if (checkOp("/")) op = Div;
        else if (checkOp("//")) op = FloorDiv;
        else op = Mod;
        pos++;
        BinOp* n = make<BinOp>();
        n->left = left; n->op = op; n->right = parseFactor();
        left = n;
    }
    return left;
}
AST* Parser::parseFactor() {
    if (checkOp("++") || checkOp("--")) {
        bool inc = checkOp("++");
        IncDec* n = make<IncDec>();
        n->prefix = true; n->inc = inc;
        pos++;
        n->target = parseFactor();
        return n;
    }
    if (checkOp("-")) {
        UnaryOp* n = make<UnaryOp>(); n->op = USub; pos++;
        n->operand = parseFactor(); return n;
    }
    if (checkOp("+")) {
        UnaryOp* n = make<UnaryOp>(); n->op = UAdd; pos++;
        n->operand = parseFactor(); return n;
    }
    if (checkOp("~")) {
        UnaryOp* n = make<UnaryOp>(); n->op = Invert; pos++;
        n->operand = parseFactor(); return n;
    }
    if (checkOp("!")) {
        // 逻辑非（前缀）——与后缀非空断言 x! 区分
        UnaryOp* n = make<UnaryOp>(); n->op = Not; pos++;
        n->operand = parseFactor(); return n;
    }
    return parsePower();
}
AST* Parser::parsePower() {
    AST* base = parsePostfix();
    if (checkOp("**")) {
        pos++;
        BinOp* n = make<BinOp>();
        n->left = base; n->op = Pow; n->right = parseFactor();
        return n;
    }
    return base;
}

// 前瞻：NAME < ... > 形式是否为类型参数化（内部仅含 名称/,/尖括号/字符串/数字）
static bool looksLikeTypeArgs(const std::vector<Token>& toks, size_t pos) {
    if (pos >= toks.size() || toks[pos].type != TokType::OP || toks[pos].text != "<")
        return false;
    int depth = 0;
    size_t i = pos;
    for (; i < toks.size(); i++) {
        const Token& t = toks[i];
        if (t.type == TokType::OP && t.text == "<") depth++;
        else if (t.type == TokType::OP && t.text == ">") { depth--; if (depth == 0) break; }
        else if (t.type == TokType::OP && t.text == ">>") {
            depth -= 2;
            if (depth <= 0) { depth = 0; break; }
        }
        else if (t.type == TokType::NAME || (t.type == TokType::OP && t.text == ",") ||
                 t.type == TokType::STRING || t.type == TokType::NUMBER) {
            // 允许
        }
        else return false;
    }
    if (depth != 0) return false;
    // 结束符必须是 > 或 >>，且下一个 token 是运算符/分隔符（非 NAME/NUMBER——避免 a < b > c）
    if (i >= toks.size()) return false;
    bool endOk = (toks[i].type == TokType::OP && (toks[i].text == ">" || toks[i].text == ">>"));
    if (!endOk) return false;
    // < 后必须是 NAME（类型参数起始）
    if (pos + 1 >= toks.size() || toks[pos + 1].type != TokType::NAME) return false;
    return true;
}

AST* Parser::parsePostfix() {
    AST* e = parseAtom();
    // 类型参数化字面量：name<Args> → TypeName
    if (e->clsName() == std::string("Name") && pos < toks.size() &&
        toks[pos].type == TokType::OP && toks[pos].text == "<" &&
        looksLikeTypeArgs(toks, pos)) {
        TypeName* tn = make<TypeName>();
        tn->name = static_cast<Name*>(e)->id;
        pos++;   // <
        while (true) {
            tn->typeArgs.push_back(parseType());
            if (matchOp(",")) continue;
            if (checkOp(">>")) {
                // 拆 >> 为单个 >
                Token gt = cur();
                gt.text = ">";
                toks[pos] = gt;
                break;
            }
            break;
        }
        expectOp(">");
        e = tn;
    }
    // 调用 / 下标解析（与可选链共用，optional=true 表示空值短路）
    auto parseCall = [&](bool optional) {
        pos++;   // (
        Call* n = make<Call>();
        n->func = e;
        n->optional = optional;
        while (!checkOp(")")) {
            // *展开（必须是最后一个位置参数）
            if (checkOp("*")) {
                pos++;
                n->args.push_back(parseTest());
                n->expandLast = true;
                if (!checkOp(",")) break;
                pos++;
                continue;
            }
            // 关键字参数 name=value
            if (cur().type == TokType::NAME &&
                peek().type == TokType::OP && peek().text == "=") {
                Token name = cur();
                pos++; pos++;
                n->kw_names.push_back(name.text);
                n->kw_values.push_back(parseTest());
            } else {
                AST* argVal = parseTest();
                // 裸生成器表达式：f(x for x in y) —— 必须是唯一实参
                if (checkName("for")) {
                    GenExpr* gx = make<GenExpr>();
                    gx->elt = argVal;
                    gx->generators = parseComprehensions();
                    n->args.push_back(gx);
                    if (checkOp(","))
                        err("生成器表达式只能是唯一实参，多个参数请加括号：f((x for x in y), z)");
                    break;
                }
                n->args.push_back(argVal);
            }
            if (!checkOp(",")) break;
            pos++;
        }
        expectOp(")");
        e = n;
    };
    auto parseSubscript = [&](bool optional) {
        pos++;   // [
        Subscript* n = make<Subscript>();
        n->value = e;
        n->optional = optional;
        // 切片或索引
        AST* lower = nullptr;
        if (!checkOp(":")) lower = parseTest();
        if (checkOp(":")) {
            Slice* sl = make<Slice>();
            sl->lower = lower;
            pos++;
            if (!checkOp(":") && !checkOp("]")) sl->upper = parseTest();
            if (checkOp(":")) {
                pos++;
                if (!checkOp("]")) sl->step = parseTest();
            }
            expectOp("]");
            n->index = sl;
        } else {
            if (lower && checkOp(",")) {
                Tuple* t = make<Tuple>();
                t->elts.push_back(lower);
                while (matchOp(",")) {
                    if (checkOp("]")) break;
                    t->elts.push_back(parseTest());
                }
                n->index = t;
            } else {
                n->index = lower;
            }
            expectOp("]");
        }
        e = n;
    };
    while (true) {
        bool optDot = checkOp("?.");
        bool optBare = !optDot && checkOp("?") && peek().type == TokType::OP &&
                       (peek().text == "(" || peek().text == "[");
        if (checkOp(".") || optDot || optBare) {
            bool opt = optDot || optBare;
            pos++;   // 吃掉 . / ?. / ?
            if (opt && checkOp("(")) { parseCall(true); continue; }
            if (opt && checkOp("[")) { parseSubscript(true); continue; }
            // 属性名允许关键字（如 re.match、obj.in）
            if (cur().type != TokType::NAME) err("期望属性名（须为 ASCII 标识符）");
            Token name = cur();
            pos++;
            Attribute* n = make<Attribute>();
            n->value = e; n->attr = name.text; n->optional = opt;
            e = n;
        } else if (checkOp("(")) {
            parseCall(false);
        } else if (checkOp("[")) {
            parseSubscript(false);
        } else if (checkOp("!")) {
            // 非空断言 x!
            pos++;
            TypeNonNull* nn = make<TypeNonNull>();
            nn->value = e;
            e = nn;
        } else if (checkOp("++") || checkOp("--")) {
            // 后缀自增/自减（作用于 Name / Attribute / Subscript）
            bool inc = checkOp("++");
            IncDec* n = make<IncDec>();
            n->prefix = false; n->inc = inc; n->target = e;
            pos++;
            e = n;
        } else break;
    }
    return e;
}

AST* Parser::parseSubexpr(const std::string& src, int line, int col) {
    try {
        Lexer lx(src, filename);
        auto ts = lx.tokenize();
        Parser sub(std::move(ts), filename);
        AST* e = sub.parseTest();
        if (!sub.atEnd() && !sub.checkType(TokType::NEWLINE))
            throw XError(strfmt(filename, ":", line, ":", col, ": f-string 表达式后有多余内容: ", src),
                         filename, line, col);
        auto subArena = sub.takeArena();
        for (auto& p : subArena) arena.push_back(std::move(p));
        return e;
    } catch (XError& e) {
        throw;
    }
}

TypeTemplate* Parser::parseTypeTemplate(const Token& t) {
    TypeTemplate* tt = make<TypeTemplate>();
    const std::string& s = t.strVal;
    // 源码位置：t.line/t.col 是开引号位置，内容第一个码点在 col+1；
    // 逐码点推进并在换行处重置列，保证多行反引号里的 `${` 也指到准确行列。
    auto posAt = [&](size_t idx, int& ln, int& cl) {
        ln = t.line;
        cl = t.col + 1;
        for (size_t k = 0; k < idx && k < s.size(); k++) {
            unsigned char c = (unsigned char)s[k];
            if (c == '\n') { ln++; cl = 1; }
            else if ((c & 0xC0) != 0x80) cl++;
        }
    };
    std::string buf;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '$' && i + 1 < s.size() && s[i + 1] == '{') {
            int line = 1, col = 1;
            posAt(i, line, col);
            tt->literals.push_back(buf);
            buf.clear();
            size_t exprStart = i + 2;
            std::string inner;
            i += 2;
            int depth = 0;
            bool closed = false;
            for (; i < s.size(); i++) {
                if (s[i] == '{') depth++;
                else if (s[i] == '}') {
                    if (depth == 0) { closed = true; break; }
                    depth--;
                }
                inner += s[i];
            }
            if (!closed) {
                throw XError(strfmt(filename, ":", line, ":", col,
                                    ": 插值未闭合：'${' 缺少匹配的 '}'"),
                             filename, line, col);
            }
            if (inner.empty()) {
                throw XError(strfmt(filename, ":", line, ":", col, ": 插值表达式为空"),
                             filename, line, col);
            }
            int eline = 1, ecol = 1;
            posAt(exprStart, eline, ecol);
            tt->types.push_back(parseSubexpr(inner, eline, ecol));
            continue;
        }
        buf += s[i];
    }
    tt->literals.push_back(buf);
    return tt;
}

AST* Parser::parseTemplateLiteral(const Token& t) {
    return parseTypeTemplate(t);
}

AST* Parser::parseFString(const Token& tok) {
    AST* result = nullptr;
    for (const auto& seg : tok.fsegs) {
        AST* piece = nullptr;
        if (seg.isExpr) {
            AST* e = parseSubexpr(seg.text, seg.line, seg.col);
            Call* c = make<Call>();
            Name* fn = make<Name>();
            fn->id = "str";
            c->func = fn;
            c->args.push_back(e);
            piece = c;
        } else {
            Constant* cst = make<Constant>();
            cst->value = seg.text;
            piece = cst;
        }
        if (!result) { result = piece; continue; }
        BinOp* b = make<BinOp>();
        b->left = result; b->op = Add; b->right = piece;
        result = b;
    }
    if (!result) {
        Constant* c = make<Constant>();
        c->value = std::string("");
        result = c;
    }
    return result;
}

AST* Parser::parseAtom() {
    const Token& t = cur();

    // go 作为表达式：t = go f() 返回可 join 的任务句柄。
    // 语句位置的 go 仍由 parseStatement 处理（语义一致，仅解析入口不同）。
    if (checkName("go")) return parseGo();

    // 字面量
    if (t.type == TokType::NUMBER) {
        Constant* n = make<Constant>();
        if (t.isFloat) n->value = t.floatVal; else n->value = t.intVal;
        pos++;
        return n;
    }
    if (t.type == TokType::STRING) {
        if (t.fstring) { pos++; return parseFString(t); }
        // 反引号模板（含 ${}）→ 模板字面量类型；普通字符串里的 `${` 就是字面量
        if (t.tmpl && t.strVal.find("${") != std::string::npos) {
            pos++;
            return parseTemplateLiteral(t);
        }
        Constant* n = make<Constant>();
        n->value = t.strVal;
        pos++;
        return n;
    }
    // 关键字常量（含 Go 风格 true/false/null 别名）
    if (checkName("True") || checkName("False") || checkName("None") ||
        (t.type == TokType::NAME && (t.text == "true" || t.text == "false" || t.text == "null"))) {
        Constant* n = make<Constant>();
        if (t.text == "True" || t.text == "true") n->value = true;
        else if (t.text == "False" || t.text == "false") n->value = false;
        else n->value = nullptr;
        pos++;
        return n;
    }
    // 对象字面量 Object { k: v }
    if (checkName("Object") && peek().type == TokType::OP && peek().text == "{") {
        pos++; pos++;
        ObjectLit* n = make<ObjectLit>();
        while (!checkOp("}")) {
            Token name = expectName("对象字段名");
            expectOp(":");
            n->names.push_back(name.text);
            n->values.push_back(parseTest());
            if (!checkOp(",")) break;
            pos++;
        }
        expectOp("}");
        return n;
    }
    // typeof x（类型查询，表达式上下文）
    if (checkName("typeof")) {
        TypeQuery* q = make<TypeQuery>();
        pos++;
        q->expr = parsePostfix();
        return q;
    }
    // chan T（通道类型，表达式上下文：make(chan int)）
    if (checkName("chan")) {
        ChanType* ct = make<ChanType>();
        pos++;
        ct->elem = parseTypePostfix();
        return ct;
    }
    // <-ch（通道接收表达式）
    if (checkOp("<-")) {
        ChanRecv* cr = make<ChanRecv>();
        pos++;
        cr->chan = parsePostfix();
        return cr;
    }
    // 名称
    if (t.type == TokType::NAME) {
        Name* n = make<Name>();
        n->id = t.text;
        pos++;
        return n;
    }
    // 分组 / 元组
    if (checkOp("(")) {
        pos++;
        if (checkOp(")")) { pos++; Tuple* n = make<Tuple>(); return n; }
        AST* e = parseTest();
        // 加括号的生成器表达式：(x for x in y)
        if (checkName("for")) {
            GenExpr* gx = make<GenExpr>();
            gx->elt = e;
            gx->generators = parseComprehensions();
            expectOp(")");
            return gx;
        }
        if (checkOp(",")) {
            Tuple* n = make<Tuple>();
            n->elts.push_back(e);
            while (matchOp(",")) {
                if (checkOp(")")) break;
                n->elts.push_back(parseTest());
            }
            expectOp(")");
            return n;
        }
        expectOp(")");
        return e;
    }
    // 列表 / 列表推导式
    if (checkOp("[")) {
        pos++;
        if (checkOp("]")) { pos++; List* e = make<List>(); return e; }
        AST* first = parseTest();
        if (checkName("for")) {
            ListComp* lc = make<ListComp>();
            lc->elt = first;
            lc->generators = parseComprehensions();
            expectOp("]");
            return lc;
        }
        List* n = make<List>();
        n->elts.push_back(first);
        while (matchOp(",")) {
            if (checkOp("]")) break;
            n->elts.push_back(parseTest());
        }
        expectOp("]");
        return n;
    }
    // 字典 / 集合
    if (checkOp("{")) {
        pos++;
        if (checkOp("}")) { pos++; Dict* n = make<Dict>(); return n; }
        // 首项即 ** 展开：{**d, ...}
        if (checkOp("**")) {
            Dict* n = make<Dict>();
            while (true) {
                if (checkOp("**")) {
                    pos++;
                    n->keys.push_back(nullptr);
                    n->values.push_back(parseTest());
                } else {
                    n->keys.push_back(parseTest());
                    expectOp(":");
                    n->values.push_back(parseTest());
                }
                if (!checkOp(",")) break;
                pos++;
                if (checkOp("}")) break;
            }
            expectOp("}");
            return n;
        }
        AST* first = parseTest();
        if (checkOp(":")) {
            pos++;
            AST* firstVal = parseTest();
            if (checkName("for")) {
                DictComp* dc = make<DictComp>();
                dc->key = first;
                dc->value = firstVal;
                dc->generators = parseComprehensions();
                expectOp("}");
                return dc;
            }
            Dict* n = make<Dict>();
            n->keys.push_back(first);
            n->values.push_back(firstVal);
            while (checkOp(",")) {
                pos++;
                if (checkOp("}")) break;
                if (checkOp("**")) {
                    pos++;
                    n->keys.push_back(nullptr);
                    n->values.push_back(parseTest());
                    continue;
                }
                n->keys.push_back(parseTest());
                expectOp(":");
                n->values.push_back(parseTest());
            }
            expectOp("}");
            return n;
        }
        // 集合 / 集合推导式
        if (checkName("for")) {
            SetComp* sc = make<SetComp>();
            sc->elt = first;
            sc->generators = parseComprehensions();
            expectOp("}");
            return sc;
        }
        Set* n = make<Set>();
        n->elts.push_back(first);
        while (matchOp(",")) {
            if (checkOp("}")) break;
            n->elts.push_back(parseTest());
        }
        expectOp("}");
        return n;
    }

    // 结构性 token 的 col 恒为 1、text 为空：把位置与符号都落到可读的上一个真实 token 之后
    int line = t.line, col = t.col;
    if ((t.type == TokType::NEWLINE || t.type == TokType::DEDENT ||
         t.type == TokType::INDENT) && pos > 0) {
        const Token& prev = toks[pos - 1];
        line = prev.line;
        col = prev.col + (int)prev.text.size();
    }
    throw XError(strfmt(filename, ":", line, ":", col, ": 意外的符号 '", tokenDisplay(t), "'"),
                 filename, line, col);
}


// ==================== 新特性语句 ====================
AST* Parser::parseGo() {
    Go* n = make<Go>();
    pos++;   // go
    AST* e = parsePostfix();
    if (auto* c = dynamic_cast<Call*>(e)) n->call = c;
    else {
        Call* wrap = make<Call>();
        wrap->func = e;
        n->call = wrap;
    }
    return n;
}

AST* Parser::parseDefer() {
    Defer* n = make<Defer>();
    pos++;   // defer
    n->value = parsePostfix();
    if (!dynamic_cast<Call*>(n->value)) {
        Call* c = make<Call>();
        c->func = n->value;
        n->value = c;
    }
    return n;
}

AST* Parser::parseSelect() {
    Select* n = make<Select>();
    pos++;   // select
    expectOp(":");
    expectType(TokType::NEWLINE, "换行");
    expectType(TokType::INDENT, "缩进块");
    while (checkName("case")) {
        pos++;
        SelectCase* sc = make<SelectCase>();
        // case <-ch:  /  case ch <- v:  /  case v := <-ch:
        if (checkName("default")) {
            err("default 不带 case 关键字");
        }
        AST* lhs = parseTest();
        if (checkOp(":=")) {
            pos++;
            if (auto* nm = dynamic_cast<Name*>(lhs)) sc->target = nm;
            if (!checkOp("<-")) err("select case 期望 <-");
            pos++;
            sc->isRecv = true;
            sc->chan = parseTest();
        } else if (auto* cr = dynamic_cast<ChanRecv*>(lhs)) {
            // case <-ch:（parseTest 已把 <-ch 解析为 ChanRecv）
            sc->isRecv = true;
            sc->chan = cr->chan;
        } else if (auto* cs = dynamic_cast<ChanSend*>(lhs)) {
            // case ch <- v:（parseTest 已经把整条解析成 ChanSend）
            sc->isRecv = false;
            sc->chan = cs->chan;
            sc->value = cs->value;
        } else if (checkOp("<-")) {
            // case ch <- v: 发送分支。
            // 这里必须先判断 lhs 是不是 ChanRecv —— 否则 `ch <- v` 会被当成
            // 「接收 v」，方向丢掉，运行时报「不是通道」。
            pos++;
            sc->isRecv = false;
            sc->chan = lhs;
            sc->value = parseTest();
        } else {
            err("select case 需要 <- 形式");
        }
        sc->body = parseBlock();
        n->cases.push_back(sc);
    }
    // default 分支
    if (checkName("default")) {
        pos++;
        SelectCase* sc = make<SelectCase>();
        sc->isDefault = true;
        sc->isRecv = false;
        sc->body = parseBlock();
        n->cases.push_back(sc);
    }
    expectType(TokType::DEDENT, "块结束");
    return n;
}

AST* Parser::parseSwitch() {
    Switch* n = make<Switch>();
    pos++;   // switch
    n->subject = parseExprList();
    expectOp(":");
    expectType(TokType::NEWLINE, "换行");
    expectType(TokType::INDENT, "缩进块");
    while (checkName("case") || checkName("default")) {
        SwitchCase* sc = make<SwitchCase>();
        if (checkName("default")) {
            pos++;
            sc->isDefault = true;
        } else {
            pos++;   // case
            while (true) {
                sc->tests.push_back(parseTest());
                if (!checkOp(",")) break;
                pos++;
            }
        }
        sc->body = parseBlock();
        n->cases.push_back(sc);
    }
    expectType(TokType::DEDENT, "块结束");
    if (n->cases.empty()) err("switch 至少需要一个 case");
    return n;
}

AST* Parser::parseTypeAlias() {
    TypeAlias* n = make<TypeAlias>();
    pos++;   // type
    n->name = expectName("类型名").text;
    expectOp("=");
    n->type = parseType();
    expectNewline();
    return n;
}

AST* Parser::parseConceptDef() {
    ConceptDef* n = make<ConceptDef>();
    pos++;   // concept
    n->name = expectName("概念名").text;
    expectOp(":");
    expectType(TokType::NEWLINE, "换行");
    expectType(TokType::INDENT, "缩进块");
    while (!checkType(TokType::DEDENT) && !atEnd()) {
        if (checkName("def") || checkName("async")) {
            n->body.push_back(parseFunctionDef({}));
        } else {
            err("concept 体内只允许 def 签名");
        }
    }
    expectType(TokType::DEDENT, "块结束");
    return n;
}

AST* Parser::parseConstexprDecl() {
    ConstexprDecl* n = make<ConstexprDecl>();
    pos++;   // constexpr
    if (checkName("def") || checkName("async")) {
        n->isFunction = true;
        n->value = parseFunctionDef({});
        if (auto* fd = dynamic_cast<FunctionDef*>(n->value)) n->name = fd->name;
        // 函数体块已消耗行尾换行（与普通 def 一致），此处不可再 expectNewline
        return n;
    }
    n->name = expectName("常量名").text;
    expectOp("=");
    n->value = parseTest();
    expectNewline();
    return n;
}

// ==================== xen_cmd（注册全局 xen 指令） ====================
// 语法：
//     xen_cmd "name" ["help"]:
//         <指令体>
// 指令体被解析成一个合成函数（形参固定为 args），注册时把函数对象交给内建
// __xen_cmd_register；真正被调用时由内建回调该函数。
static std::string sanitizeCmdName(const std::string& s) {
    std::string out;
    for (char c : s) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_';
        out += ok ? c : '_';
    }
    return out;
}

AST* Parser::parseXenCmd() {
    XenCmdStmt* n = make<XenCmdStmt>();
    pos++;   // xen_cmd
    if (!checkType(TokType::STRING) || cur().fstring)
        err("xen_cmd 后面必须是字符串字面量（指令名）");
    n->name = cur().strVal;
    if (n->name.empty()) err("xen_cmd 指令名不能为空");
    if (n->name.find_first_of(" \t/\\") != std::string::npos)
        err("xen_cmd 指令名不能包含空格、斜杠或反斜杠");
    pos++;
    if (checkType(TokType::STRING) && !cur().fstring) {
        n->help = cur().strVal;
        pos++;
    }
    // 合成处理函数：形参 args（命令名之后的参数列表），函数体即指令体
    FunctionDef* fd = make<FunctionDef>();
    fd->line = n->line;
    fd->col = n->col;
    fd->name = "__xen_cmd_" + sanitizeCmdName(n->name);
    arguments* args = make<arguments>();
    arg* a = make<arg>();
    a->name = "args";
    args->args.push_back(a);
    fd->args = args;
    fd->body = parseBlock();
    n->handler = fd;
    return n;
}

// ==================== 推导式 ====================
std::vector<AST*> Parser::parseComprehensions() {
    std::vector<AST*> gens;
    while (checkName("for")) {
        pos++;
        Comprehension* c = make<Comprehension>();
        bool saved = noCmp;
        noCmp = true;
        c->target = parseExprList();
        noCmp = saved;
        if (!checkName("in")) err("推导式缺少 in");
        pos++;
        bool savedCond = noCondExpr;
        noCondExpr = true;
        c->iter = parseTest();
        while (checkName("if")) {
            pos++;
            c->ifs.push_back(parseTest());
        }
        noCondExpr = savedCond;
        gens.push_back(c);
    }
    return gens;
}

// ==================== 类型表达式 ====================
AST* Parser::parseType() {
    AST* t = parseTypeConditional();
    return t;
}

AST* Parser::parseTypeConditional() {
    AST* check = parseTypeUnion();
    if (checkName("extends")) {
        pos++;
        TypeConditional* tc = make<TypeConditional>();
        tc->checkType = check;
        // extends 目标不含 ? 后缀（? 是条件分隔符）
        tc->extendsType = parseTypePostfix(false);
        expectOp("?");
        tc->thenType = parseType();
        expectOp(":");
        tc->elseType = parseType();
        return tc;
    }
    return check;
}

AST* Parser::parseTypeUnion() {
    AST* first = parseTypeIntersect();
    if (!checkOp("|")) return first;
    TypeUnion* u = make<TypeUnion>();
    u->types.push_back(first);
    while (matchOp("|")) u->types.push_back(parseTypeIntersect());
    return u;
}

AST* Parser::parseTypeIntersect() {
    AST* first = parseTypePostfix();
    if (!checkOp("&")) return first;
    TypeIntersect* it = make<TypeIntersect>();
    it->types.push_back(first);
    while (matchOp("&")) it->types.push_back(parseTypePostfix());
    return it;
}

AST* Parser::parseTypePostfix(bool allowOptional) {
    AST* t = parseTypePrimary();
    // 后缀可叠加：T?（可空）、T[]（数组简写 ≡ list<T>）、T[Arg, ...]（方括号泛型 ≡ T<Arg, ...>）
    while (true) {
        if (allowOptional && checkOp("?")) {
            pos++;
            TypeOptional* o = make<TypeOptional>();
            o->inner = t;
            t = o;
            continue;
        }
        if (checkOp("[")) {
            if (peek(1).type == TokType::OP && peek(1).text == "]") {
                // T[]：数组类型简写，规范化为 list<T>
                pos += 2;
                TypeName* ln = make<TypeName>();
                ln->name = "list";
                ln->typeArgs.push_back(t);
                t = ln;
                continue;
            }
            // list[Frag] / dict[str, int]：方括号泛型参数，仅作用于裸类型名
            TypeName* tn = dynamic_cast<TypeName*>(t);
            if (tn && tn->typeArgs.empty()) {
                pos++;   // '['
                while (true) {
                    tn->typeArgs.push_back(parseType());
                    if (matchOp(",")) continue;
                    break;
                }
                expectOp("]");
                continue;
            }
        }
        break;
    }
    return t;
}

// 函数类型参数列表：调用时 cur() 为 '('。
// 支持 (A, B) -> R、fn(A, B) -> R、Recv.(A) -> R 与可选参数标签 `(name: T) -> R`。
AST* Parser::parseTypeFuncList(AST* recv, bool forceArrow) {
    expectOp("(");
    std::vector<AST*> params;
    if (!checkOp(")")) {
        while (true) {
            if (cur().type == TokType::NAME && !isKeyword(cur().text) &&
                peek().type == TokType::OP && peek().text == ":") {
                pos++;   // 参数标签名（仅文档/可读性用途）
                expectOp(":");
            }
            params.push_back(parseType());
            if (matchOp(",")) {
                if (checkOp(")")) break;   // 允许尾逗号
                continue;
            }
            break;
        }
    }
    expectOp(")");
    if (!matchOp("->")) {
        if (!forceArrow && !recv && params.size() == 1) return params[0];
        err("函数类型缺少 '->' 返回类型");
    }
    TypeFunc* tf = make<TypeFunc>();
    tf->receiver = recv;
    tf->params = std::move(params);
    tf->ret = parseType();
    return tf;
}

AST* Parser::parseTypePrimary() {
    // typeof expr
    if (checkName("typeof")) {
        TypeQuery* q = make<TypeQuery>();
        pos++;
        q->expr = parsePostfix();
        return q;
    }
    // keyof T
    if (checkName("keyof")) {
        TypeKeyof* k = make<TypeKeyof>();
        pos++;
        k->inner = parseTypePostfix();
        return k;
    }
    // infer U
    if (checkName("infer")) {
        TypeInfer* inf = make<TypeInfer>();
        pos++;
        inf->name = expectName("推断变量").text;
        return inf;
    }
    // chan T
    if (checkName("chan")) {
        ChanType* ct = make<ChanType>();
        pos++;
        ct->elem = parseTypePostfix();
        return ct;
    }
    // fn(A, B) -> R（显式 fn 前缀函数类型）
    if (checkName("fn") && peek().type == TokType::OP && peek().text == "(") {
        pos++;
        return parseTypeFuncList(nullptr, true);
    }
    // (A, B) -> R 函数类型 或 ( type ) 括号类型
    if (checkOp("(")) {
        return parseTypeFuncList(nullptr, false);
    }
    // 模板字面量类型 `a${T}b`（仅反引号字符串；未闭合的 `${` 报在其所在行列）
    if (cur().type == TokType::STRING && cur().tmpl &&
        cur().strVal.find("${") != std::string::npos) {
        Token t = cur();
        pos++;
        return parseTypeTemplate(t);
    }
    // 字面量类型
    if (cur().type == TokType::STRING) {
        TypeLiteral* tl = make<TypeLiteral>();
        tl->value = cur().strVal;
        pos++;
        return tl;
    }
    if (cur().type == TokType::NUMBER) {
        TypeLiteral* tl = make<TypeLiteral>();
        if (cur().isFloat) tl->value = cur().floatVal;
        else tl->value = cur().intVal;
        pos++;
        return tl;
    }
    if (checkName("True") || checkName("False") || checkName("None")) {
        TypeLiteral* tl = make<TypeLiteral>();
        if (cur().text == "True") tl->value = true;
        else if (cur().text == "False") tl->value = false;
        else tl->value = nullptr;
        pos++;
        return tl;
    }
    // 映射类型 {[K in keyof T]: V}
    if (checkOp("{")) {
        pos++;
        TypeMapped* tm = make<TypeMapped>();
        expectOp("[");
        tm->keyVar = expectName("映射键变量").text;
        if (!checkName("in")) err("映射类型缺少 in");
        pos++;
        tm->sourceType = parseType();
        expectOp("]");
        expectOp(":");
        tm->valueType = parseType();
        expectOp("}");
        return tm;
    }
    // 名称类型（含泛型参数）
    if (cur().type == TokType::NAME) {
        TypeName* tn = make<TypeName>();
        tn->name = cur().text;
        pos++;
        if (checkOp("<")) {
            pos++;
            while (true) {
                tn->typeArgs.push_back(parseType());
                if (matchOp(",")) continue;
                // 兼容 >> 结束（嵌套泛型 List<List<int>>）
                if (checkOp(">>")) {
                    // 拆成两个 '>'：手动消费一个
                    Token gt = cur();
                    gt.text = ">";
                    toks[pos] = gt;   // 原地改为单个 >（下次消费）
                    break;
                }
                break;
            }
            expectOp(">");
        }
        // Kotlin 接收者函数类型：Recv.(A, B) -> R（含 list<int>.(A) -> R）
        if (checkOp(".") && peek(1).type == TokType::OP && peek(1).text == "(") {
            pos++;   // '.'
            return parseTypeFuncList(tn, true);
        }
        return tn;
    }
    err(strfmt("意外的类型起始符号 '", cur().text, "'"));
}

} // namespace lax
