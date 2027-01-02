// compiler.cpp - x-lang 编译器实现（AST → 字节码 IR）
#include "compiler.h"
#include "lexer.h"
#include "obj.h"   // isBuiltinExceptionName：判定 except 类型能否静态匹配
#include "pkg.h"   // pkgFindInstalledExport/So：命名空间目录不得遮蔽已安装包
#include <cmath>
#include <dirent.h>
#include <sys/stat.h>

namespace lax {

using namespace ast;

// ---------------------------------------------------------------- 内置模块名单
bool isBuiltinModuleName(const std::string& name) {
    static const char* builtins[] = {
        // 原有模块
        "re", "sys", "os", "os.path", "system", "argparse", "ast", "tokenize", "peg", "quote",
        "cordis", "util", "proxy", "buildgraph", "incremental", "sourcemap",
        "math", "json", "time", "random",
        // 全局指令管理（cmd 模块）
        "cmd",
        // 满血标准库（stdlib.cpp，单文件 C++ 库包装）
        "base64", "binascii", "hashlib", "uuid", "urllib", "urllib.parse",
        "struct", "csv", "pathlib", "collections", "itertools",
        "functools", "statistics", "heapq", "bisect", "string",
        "textwrap", "datetime", "shutil",
        // SQL 与注册表（sqlmod.cpp：SQLite WAL + 类 Windows 注册表）
        "sql", "registry",
        // 与 xen 一体编译的原生标准库（native_builtins.cpp，无需安装包）
        "fiso", "socket", "openssl",
    };
    for (auto* b : builtins)
        if (name == b) return true;
    return false;
}

Compiler::Compiler(CompileOptions o) : opts(std::move(o)) {
    if (!opts.readFile) {
        opts.readFile = [](const std::string& path) -> std::string {
            FILE* f = fopen(path.c_str(), "rb");
            if (!f) throw XError(strfmt("无法读取文件: ", path), path);
            std::string s;
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
            fclose(f);
            return s;
        };
    }
}

// ---------------------------------------------------------------- emit 工具
void Compiler::emit(Gen& g, uint8_t op) { g.code.push_back(op); }
void Compiler::emitU8(Gen& g, uint8_t v) { g.code.push_back(v); }
void Compiler::emitU16(Gen& g, uint16_t v) {
    g.code.push_back(v & 0xFF);
    g.code.push_back((v >> 8) & 0xFF);
}
void Compiler::emitU32(Gen& g, uint32_t v) {
    g.code.push_back(v & 0xFF);
    g.code.push_back((v >> 8) & 0xFF);
    g.code.push_back((v >> 16) & 0xFF);
    g.code.push_back((v >> 24) & 0xFF);
}
void Compiler::emitI32(Gen& g, int32_t v) { emitU32(g, (uint32_t)v); }

size_t Compiler::emitJump(Gen& g, uint8_t op) {
    emit(g, op);
    size_t at = g.code.size();
    emitI32(g, 0);
    return at;
}
void Compiler::patchTo(Gen& g, size_t operandPos, size_t target) {
    int32_t rel = (int32_t)((int64_t)target - (int64_t)(operandPos + 4));
    g.code[operandPos] = rel & 0xFF;
    g.code[operandPos + 1] = (rel >> 8) & 0xFF;
    g.code[operandPos + 2] = (rel >> 16) & 0xFF;
    g.code[operandPos + 3] = (rel >> 24) & 0xFF;
}

uint32_t Compiler::addStrConst(const std::string& s) {
    IRConst c;
    c.type = KC_STR;
    c.s = s;
    return prog.addConst(c);
}

void Compiler::emitConst(Gen& g, const FieldValue& v) {
    IRConst c;
    if (auto* p = std::get_if<std::nullptr_t>(&v)) { (void)p; c.type = KC_NONE; }
    else if (auto* p = std::get_if<bool>(&v)) { c.type = KC_BOOL; c.b = *p; }
    else if (auto* p = std::get_if<int64_t>(&v)) { c.type = KC_INT; c.i = *p; }
    else if (auto* p = std::get_if<double>(&v)) { c.type = KC_FLOAT; c.d = *p; }
    else if (auto* p = std::get_if<std::string>(&v)) { c.type = KC_STR; c.s = *p; }
    else { c.type = KC_NONE; }
    emit(g, OP_PUSH_CONST);
    emitU32(g, prog.addConst(c));
}

// ---------------------------------------------------------------- 常量折叠
// 与运行时 obj.cpp 的 wrapXxx 同义：有符号溢出是 UB，折叠阶段也必须用
// 无符号位模式算，否则「折叠结果」与「运行结果」会不一致。
static inline int64_t foldWrapAdd(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
static inline int64_t foldWrapSub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
static inline int64_t foldWrapMul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }
static inline int64_t foldWrapNeg(int64_t a)            { return (int64_t)(0u - (uint64_t)a); }
static inline int64_t foldWrapShl(int64_t a, int64_t n) { return (int64_t)((uint64_t)a << (unsigned)n); }
static constexpr int64_t kFoldIntMin = (int64_t)(-9223372036854775807LL - 1);

static bool foldBinOp(int64_t op, const FieldValue& a, const FieldValue& b, FieldValue& out) {
    auto asNum = [](const FieldValue& v, double& d, bool& isInt, int64_t& i) -> bool {
        if (auto* p = std::get_if<int64_t>(&v)) { d = (double)*p; isInt = true; i = *p; return true; }
        if (auto* p = std::get_if<double>(&v)) { d = *p; isInt = false; i = 0; return true; }
        return false;
    };
    double da, db; bool ia, ib; int64_t na, nb;
    if (op == Add && std::holds_alternative<std::string>(a) && std::holds_alternative<std::string>(b)) {
        out = std::get<std::string>(a) + std::get<std::string>(b);
        return true;
    }
    if (!asNum(a, da, ia, na) || !asNum(b, db, ib, nb)) return false;
    bool bothInt = ia && ib;
    switch (op) {
        case Add: if (bothInt) { out = foldWrapAdd(na, nb); return true; } out = da + db; return true;
        case Sub: if (bothInt) { out = foldWrapSub(na, nb); return true; } out = da - db; return true;
        case Mult: if (bothInt) { out = foldWrapMul(na, nb); return true; } out = da * db; return true;
        case Div:
            if (db == 0) return false;
            out = da / db; return true;
        case FloorDiv:
            if (db == 0) return false;
            if (bothInt) {
                // 曾经走 double：9223372036854775807 // 3 折叠出 …432，
                // 运行期却是 …602（差 170）—— 63 位整数放不进 double 的 53 位尾数。
                // 必须用整数除法 + 向负无穷修正。
                if (nb == -1) {
                    // INT64_MIN // -1 溢出：不折叠，交给运行时报 OverflowError，
                    // 顺便避开 C++ 里的 SIGFPE。
                    if (na == kFoldIntMin) return false;
                    out = foldWrapNeg(na); return true;
                }
                int64_t q = na / nb;
                if ((na % nb != 0) && ((na < 0) != (nb < 0))) q--;
                out = q; return true;
            }
            out = floor(da / db); return true;
        case Mod:
            if (db == 0) return false;
            if (bothInt) {
                // na % -1 恒为 0；先前这里只判 db==0，INT64_MIN % -1 会让
                // **编译器进程** SIGFPE（rc=136），一个源文件即可打死编译器。
                if (nb == -1) { out = (int64_t)0; return true; }
                int64_t r = na % nb;
                if (r != 0 && ((r < 0) != (nb < 0))) r += nb;
                out = r; return true;
            }
            { double r = laxFmod(da, db);
              if (r != 0 && ((r < 0) != (db < 0))) r += db;
              out = r; return true; }
        case Pow: if (bothInt && nb >= 0 && nb < 62) {
                // 与运行时 numericOp 的 POW 语义保持一致（指数必须 < 62）。
                // 用 __builtin_mul_overflow 检测溢出（31/32 位平台不支持 __int128），
                // 一旦溢出就回退浮点 pow；避免 base*=base 在 int64 上有符号溢出。
                int64_t r = 1, base = na, k = nb;
                bool overflow = false;
                while (k) {
                    if (k & 1) { if (__builtin_mul_overflow(r, base, &r)) { overflow = true; break; } }
                    k >>= 1;
                    if (k) { if (__builtin_mul_overflow(base, base, &base)) { overflow = true; break; } }
                }
                if (!overflow) { out = r; return true; }
              }
              // 负数底数 + 非整数指数没有实数结果：不折叠，留给运行时
              // 抛 ValueError。否则折叠出来的 NaN 会直接写进常量池。
              if (da < 0 && db != std::floor(db)) return false;
              out = pow(da, db); return true;
        case LShift: if (bothInt && nb >= 0 && nb < 63) { out = foldWrapShl(na, nb); return true; } return false;
        case RShift: if (bothInt && nb >= 0 && nb < 63) { out = na >> nb; return true; } return false;
        case BitAnd: if (bothInt) { out = na & nb; return true; } return false;
        case BitOr: if (bothInt) { out = na | nb; return true; } return false;
        case BitXor: if (bothInt) { out = na ^ nb; return true; } return false;
    }
    return false;
}

static bool foldUnary(int64_t op, const FieldValue& a, FieldValue& out) {
    if (op == Not) {
        bool t;
        if (auto* p = std::get_if<bool>(&a)) t = *p;
        else if (auto* p = std::get_if<std::nullptr_t>(&a)) { (void)p; t = false; }
        else if (auto* p = std::get_if<int64_t>(&a)) t = (*p != 0);
        else if (auto* p = std::get_if<double>(&a)) t = (*p != 0);
        else return false;
        out = !t;
        return true;
    }
    if (op == UAdd || op == USub) {
        // -INT64_MIN 是有符号溢出 UB：用位模式取负，得到确定的补码结果
        if (auto* p = std::get_if<int64_t>(&a)) { out = op == UAdd ? *p : foldWrapNeg(*p); return true; }
        if (auto* p = std::get_if<double>(&a)) { out = op == UAdd ? *p : -*p; return true; }
        return false;
    }
    if (op == Invert) {
        if (auto* p = std::get_if<int64_t>(&a)) { out = ~*p; return true; }
        return false;
    }
    return false;
}

static bool foldCmp(int64_t op, const FieldValue& a, const FieldValue& b, FieldValue& out) {
    auto numCmp = [](int64_t op, double x, double y) -> bool {
        switch (op) {
            case Eq: return x == y;
            case NotEq: return x != y;
            case Lt: return x < y;
            case LtE: return x <= y;
            case Gt: return x > y;
            case GtE: return x >= y;
        }
        return false;
    };
    double da, db; bool ia, ib; int64_t na, nb;
    auto asNum = [](const FieldValue& v, double& d, bool& isInt, int64_t& i) -> bool {
        if (auto* p = std::get_if<int64_t>(&v)) { d = (double)*p; isInt = true; i = *p; return true; }
        if (auto* p = std::get_if<double>(&v)) { d = *p; isInt = false; i = 0; return true; }
        return false;
    };
    bool bothNum = asNum(a, da, ia, na) && asNum(b, db, ib, nb);
    if (op == Eq || op == NotEq) {
        if (bothNum) { out = (op == Eq) ? (da == db) : (da != db); return true; }
        if (std::holds_alternative<std::string>(a) && std::holds_alternative<std::string>(b)) {
            bool eq = std::get<std::string>(a) == std::get<std::string>(b);
            out = (op == Eq) ? eq : !eq;
            return true;
        }
        if (std::holds_alternative<bool>(a) && std::holds_alternative<bool>(b)) {
            bool eq = std::get<bool>(a) == std::get<bool>(b);
            out = (op == Eq) ? eq : !eq;
            return true;
        }
        if (std::holds_alternative<std::nullptr_t>(a) && std::holds_alternative<std::nullptr_t>(b)) {
            out = (op == Eq); return true;
        }
        return false;
    }
    if (op == Lt || op == LtE || op == Gt || op == GtE) {
        if (bothNum) { out = numCmp(op, da, db); return true; }
        if (std::holds_alternative<std::string>(a) && std::holds_alternative<std::string>(b)) {
            int c = std::get<std::string>(a).compare(std::get<std::string>(b));
            switch (op) {
                case Lt: out = c < 0; break;
                case LtE: out = c <= 0; break;
                case Gt: out = c > 0; break;
                default: out = c >= 0; break;
            }
            return true;
        }
        return false;
    }
    return false;
}

// 带参数环境的常量求值（constexpr 折叠）：Name 匹配函数参数名 → 取常量参数
bool Compiler::constFoldExprWithArgs(AST* node, const std::vector<FieldValue>& args,
                                     FunctionDef* fn, FieldValue& out) {
    if (!node) return false;
    if (auto* nm = dynamic_cast<Name*>(node)) {
        auto* fargs = dynamic_cast<arguments*>(fn->args);
        if (fargs) {
            for (size_t i = 0; i < fargs->args.size(); i++) {
                auto* A = dynamic_cast<arg*>(fargs->args[i]);
                if (A && A->name == nm->id && i < args.size()) {
                    out = args[i];
                    return true;
                }
            }
        }
        return false;
    }
    if (auto* c = dynamic_cast<Constant*>(node)) { out = c->value; return true; }
    if (auto* b = dynamic_cast<BinOp*>(node)) {
        FieldValue lv, rv;
        if (!constFoldExprWithArgs(b->left, args, fn, lv) ||
            !constFoldExprWithArgs(b->right, args, fn, rv)) return false;
        return foldBinOp(b->op, lv, rv, out);
    }
    if (auto* u = dynamic_cast<UnaryOp*>(node)) {
        FieldValue v;
        if (!constFoldExprWithArgs(u->operand, args, fn, v)) return false;
        return foldUnary(u->op, v, out);
    }
    if (auto* cmp = dynamic_cast<Compare*>(node)) {
        if (cmp->ops.size() != 1) return false;
        FieldValue lv, rv;
        if (!constFoldExprWithArgs(cmp->left, args, fn, lv) ||
            !constFoldExprWithArgs(cmp->comparators[0], args, fn, rv)) return false;
        return foldCmp(cmp->ops[0], lv, rv, out);
    }
    return false;
}

bool Compiler::constFoldExpr(AST* node, FieldValue& out) {
    if (!opts.foldConstants) return false;
    if (auto* c = dynamic_cast<Constant*>(node)) { out = c->value; return true; }
    if (auto* b = dynamic_cast<BinOp*>(node)) {
        FieldValue lv, rv;
        if (!constFoldExpr(b->left, lv) || !constFoldExpr(b->right, rv)) return false;
        return foldBinOp(b->op, lv, rv, out);
    }
    if (auto* u = dynamic_cast<UnaryOp*>(node)) {
        FieldValue v;
        if (!constFoldExpr(u->operand, v)) return false;
        return foldUnary(u->op, v, out);
    }
    if (auto* cmp = dynamic_cast<Compare*>(node)) {
        if (cmp->ops.size() != 1) return false;
        FieldValue lv, rv;
        if (!constFoldExpr(cmp->left, lv) || !constFoldExpr(cmp->comparators[0], rv)) return false;
        return foldCmp(cmp->ops[0], lv, rv, out);
    }
    return false;
}

// ---------------------------------------------------------------- 作用域收集
// 绑定/读取收集器（friend 类，可访问 Compiler 私有类型）
class ScopeBuilder : public Visitor {
public:
    Compiler& c;
    Compiler::FnCtx* cur;
    ScopeBuilder(Compiler& comp, Compiler::FnCtx* ctx) : c(comp), cur(ctx) {}

    Compiler::Scope* S() { return cur->scope; }

    void bind(const std::string& name) {
        auto* s = S();
        if (s->kind == Compiler::Scope::Kind::Module) return;   // 模块级 = 全局，不占 slot
        if (s->globalDecl.count(name)) return;
        if (s->vars.count(name)) return;
        Compiler::VarInfo vi;
        vi.kind = Compiler::VarKind::Local;
        vi.index = s->allocSlot();
        s->vars[name] = vi;
    }

    void bindTarget(AST* t) {
        if (auto* nm = dynamic_cast<Name*>(t)) { bind(nm->id); return; }
        if (auto* at = dynamic_cast<Attribute*>(t)) { visit(at->value); return; }
        if (auto* sb = dynamic_cast<Subscript*>(t)) { visit(sb->value); visit(sb->index); return; }
        if (auto* tup = dynamic_cast<Tuple*>(t)) { for (auto* e : tup->elts) bindTarget(e); return; }
        if (auto* lst = dynamic_cast<List*>(t)) { for (auto* e : lst->elts) bindTarget(e); return; }
        visit(t);
    }

    // ---- 语句 ----
    void visitName(Name& n) override { S()->reads.insert(n.id); }

    void visitAssign(Assign& n) override {
        for (auto* d : n.decorator_list) visit(d);
        for (auto* t : n.targets) bindTarget(t);
        visit(n.value);
    }
    void visitAugAssign(AugAssign& n) override {
        bindTarget(n.target);
        visit(n.target);   // 也读取
        visit(n.value);
    }
    void visitIncDec(IncDec& n) override {
        bindTarget(n.target);
        visit(n.target);   // 同时读旧值
    }
    void visitAnnAssign(AnnAssign& n) override {
        for (auto* d : n.decorator_list) visit(d);
        bindTarget(n.target);
        visit(n.annotation);
        if (n.value) visit(n.value);
    }
    void visitFor(For& n) override {
        bindTarget(n.target);
        visit(n.iter);
        visit(n.body);
        visit(n.orelse);
    }
    void visitImport(Import& n) override {
        for (auto* a : n.names) {
            if (auto* al = dynamic_cast<Alias*>(a)) {
                std::string bound;
                if (!al->asname.empty()) bound = al->asname;
                else {
                    // 绑定顶层包名：相对名 ".pkg.m" / ".m" 去掉前导点后再取第一段
                    std::string nm = al->name;
                    size_t d = 0;
                    while (d < nm.size() && nm[d] == '.') d++;
                    size_t dot = nm.find('.', d);
                    bound = dot == std::string::npos ? nm.substr(d) : nm.substr(d, dot - d);
                }
                bind(bound);
            }
        }
    }
    void visitImportFrom(ImportFrom& n) override {
        for (auto* a : n.names) {
            if (auto* al = dynamic_cast<Alias*>(a)) {
                if (al->name == "*") continue;   // import * 的名字编译期未知
                std::string bound = al->asname.empty() ? al->name : al->asname;
                bind(bound);
            }
        }
    }
    void visitGlobal(Global& n) override {
        for (auto& x : n.names) S()->globalDecl.insert(x);
    }
    void visitNonlocal(Nonlocal& n) override {
        for (auto& x : n.names) S()->nonlocalDecl.insert(x);
    }
    void visitYield(Yield& n) override {
        if (n.value) visit(n.value);
        if (cur->isModule || cur->isClassBody)
            c.err("yield 只能出现在函数内", n.line);
        cur->isGenerator = true;
    }

    // ---- 函数 / 类（作用域边界）----
    Compiler::FnCtx* makeChild(AST* node, Compiler::Scope::Kind kind, const std::string& name) {
        auto* ch = new Compiler::FnCtx();
        ch->node = node;
        ch->parent = cur;
        ch->name = name;
        ch->line = node->line;
        ch->scope = new Compiler::Scope();
        ch->scope->kind = kind;
        if (kind == Compiler::Scope::Kind::Function) {
            if (cur->isClassBody) {
                // 方法：跳过类作用域
                ch->scope->parent = cur->scope->parent;
                ch->parentScopeCtx = cur->parentScopeCtx;
            } else {
                ch->scope->parent = cur->scope;
                ch->parentScopeCtx = cur;
            }
        } else {
            ch->scope->parent = cur->scope;
            ch->parentScopeCtx = cur;
        }
        if (kind == Compiler::Scope::Kind::Class) ch->isClassBody = true;
        cur->children.push_back(ch);
        return ch;
    }

    void bindParams(Compiler::Scope* s, AST* argsNode) {
        auto* args = dynamic_cast<arguments*>(argsNode);
        if (!args) return;
        for (auto* a : args->args) {
            auto* A = dynamic_cast<arg*>(a);
            if (!A) continue;
            s->params.push_back(A->name);
            Compiler::VarInfo vi;
            vi.kind = Compiler::VarKind::Local;
            vi.index = s->allocSlot();
            s->vars[A->name] = vi;
        }
    }

    void visitFunctionDef(FunctionDef& n) override {
        bind(n.name);
        for (auto* d : n.decorator_list) visit(d);
        if (n.returns) visit(n.returns);
        auto* args = dynamic_cast<arguments*>(n.args);
        if (args) {
            for (auto* d : args->defaults) visit(d);
            for (auto* a : args->args)
                if (auto* A = dynamic_cast<arg*>(a))
                    if (A->annotation) visit(A->annotation);
        }
        auto* child = makeChild(&n, Compiler::Scope::Kind::Function, n.name);
        bindParams(child->scope, n.args);
        auto* prev = cur;
        cur = child;
        visit(n.body);
        cur = prev;
    }

    // xen_cmd：指令体是解析期合成的 FunctionDef。
    // 这里为它建一个函数作用域（形参 args），但不把函数名绑进外层作用域
    // —— 指令体不是模块可见的名字，它只作为函数对象交给注册内建。
    void visitXenCmdStmt(XenCmdStmt& n) override {
        auto* fd = dynamic_cast<FunctionDef*>(n.handler);
        if (!fd) return;
        auto* args = dynamic_cast<arguments*>(fd->args);
        if (args) {
            for (auto* d : args->defaults) visit(d);
            for (auto* a : args->args)
                if (auto* A = dynamic_cast<arg*>(a))
                    if (A->annotation) visit(A->annotation);
        }
        auto* child = makeChild(fd, Compiler::Scope::Kind::Function, fd->name);
        bindParams(child->scope, fd->args);
        auto* prev = cur;
        cur = child;
        visit(fd->body);
        cur = prev;
    }

    void visitGenExpr(GenExpr& n) override {
        // 生成器表达式自成作用域（函数级），目标变量是它的局部变量
        auto* child = makeChild(&n, Compiler::Scope::Kind::Function, "<genexpr>");
        child->isGenerator = true;
        auto* prev = cur;
        cur = child;
        for (auto* g0 : n.generators) {
            auto* cg = dynamic_cast<Comprehension*>(g0);
            if (cg && cg->target) bindTarget(cg->target);
        }
        visit(n.generators);
        visit(n.elt);
        cur = prev;
    }

    // 推导式自成作用域（函数级）：循环变量绑定在其中，内部 lambda 可捕获它。
    // 这是 Python 3 语义——推导式循环变量私有，且每轮迭代的 cell 独立。
    void visitComp(AST& n, AST* elt, const std::vector<AST*>& gens, AST* key = nullptr) {
        auto* child = makeChild(&n, Compiler::Scope::Kind::Function, "<listcomp>");
        auto* prev = cur;
        cur = child;
        for (auto* g0 : gens) {
            auto* cg = dynamic_cast<Comprehension*>(g0);
            if (cg && cg->target) bindTarget(cg->target);
        }
        visit(gens);
        if (key) visit(key);
        if (elt) visit(elt);
        cur = prev;
    }
    void visitListComp(ListComp& n) override { visitComp(n, n.elt, n.generators); }
    void visitSetComp(SetComp& n) override { visitComp(n, n.elt, n.generators); }
    void visitDictComp(DictComp& n) override { visitComp(n, n.value, n.generators, n.key); }

    void visitLambda(Lambda& n) override {
        auto* args = dynamic_cast<arguments*>(n.args);
        if (args)
            for (auto* d : args->defaults) visit(d);   // 默认值在定义处求值
        auto* child = makeChild(&n, Compiler::Scope::Kind::Function, "<lambda>");
        bindParams(child->scope, n.args);
        auto* prev = cur;
        cur = child;
        visit(n.body);
        cur = prev;
    }

    // 检测函数体内是否含零参 super() 调用（`super` / `super()` 后跟成员访问）；
    // 这类调用在 genSuperCall 里被编译期改写为 `Base.method(self, ...)`，
    // 其中的 Base 是 AST 隐式引用（源码里没有对应的 Name 节点）。
    static bool usesZeroArgSuper(const ast::AST* root) {
        if (!root) return false;
        for (const ast::AST* p : root->walk()) {
            auto* at = dynamic_cast<const ast::Attribute*>(p);
            if (!at) continue;
            const ast::AST* v = at->value;
            if (auto* nm = dynamic_cast<const ast::Name*>(v)) {
                if (nm->id == "super") return true;
            } else if (auto* cl = dynamic_cast<const ast::Call*>(v)) {
                if (auto* fn = dynamic_cast<const ast::Name*>(cl->func))
                    if (fn->id == "super" && cl->kw_names.empty() && cl->args.size() <= 2)
                        return true;
            }
        }
        return false;
    }

    void visitClassDef(ClassDef& n) override {
        bind(n.name);
        for (auto* d : n.decorator_list) visit(d);
        for (auto* b : n.bases) visit(b);
        auto* child = makeChild(&n, Compiler::Scope::Kind::Class, n.name);
        // 类字段属性元表隐藏局部槽：类体初始化为空 dict，OP_MAKE_CLASS 时转存到 ClassObj
        if (!child->scope->vars.count("__field_attrs_meta__")) {
            Compiler::VarInfo vi;
            vi.kind = Compiler::VarKind::Local;
            vi.index = child->scope->allocSlot();
            child->scope->vars["__field_attrs_meta__"] = vi;
        }
        auto* prev = cur;
        cur = child;
        visit(n.body);
        // 若方法使用零参 super()，把直接基类的名字登记进方法作用域的 reads，
        // 使 resolveInScope 能把外层局部基类解析为 cell/free（类定义在函数内时）。
        // 否则 genSuperCall 的 emitLoadName 找不到基类，退化为全局查找而 NameError。
        if (!n.bases.empty()) {
            if (auto* bn = dynamic_cast<Name*>(n.bases[0])) {
                for (auto* fc : child->children) {
                    if (fc->scope && dynamic_cast<FunctionDef*>(fc->node) &&
                        usesZeroArgSuper(fc->node))
                        fc->scope->reads.insert(bn->id);
                }
            }
        }
        cur = prev;
    }

    void visitExtendDef(ExtendDef& n) override {
        visit(n.target);
        auto* child = makeChild(&n, Compiler::Scope::Kind::Class, "<extend>");
        auto* prev = cur;
        cur = child;
        visit(n.body);
        cur = prev;
    }

    void visitInterfaceDef(InterfaceDef& n) override {
        bind(n.name);
        auto* child = makeChild(&n, Compiler::Scope::Kind::Class, n.name);
        auto* prev = cur;
        cur = child;
        visit(n.body);
        cur = prev;
    }

    void visitEnumDef(EnumDef& n) override {
        bind(n.name);
        auto* child = makeChild(&n, Compiler::Scope::Kind::Class, n.name);
        auto* prev = cur;
        cur = child;
        for (auto* s : n.body) {
            // 枚举裸成员（ExprStmt(Name)）是类属性绑定
            if (auto* es = dynamic_cast<ExprStmt*>(s)) {
                if (auto* nm = dynamic_cast<Name*>(es->value)) {
                    bind(nm->id);
                    continue;
                }
            }
            visit(s);
        }
        cur = prev;
    }

    // ---- match 模式绑定 ----
    void collectPattern(AST* p) {
        if (!p) return;
        if (auto* as = dynamic_cast<MatchAs*>(p)) {
            if (!as->pattern && as->name != "_") bind(as->name);
            if (as->pattern) {
                collectPattern(as->pattern);
                if (as->name != "_" && !as->name.empty()) bind(as->name);
            }
            return;
        }
        if (auto* mc = dynamic_cast<MatchClass*>(p)) {
            for (auto* x : mc->patterns) collectPattern(x);
            for (auto* x : mc->kwPatterns) collectPattern(x);
            return;
        }
        if (auto* seq = dynamic_cast<MatchSequence*>(p)) {
            for (auto* x : seq->patterns) collectPattern(x);
            return;
        }
        if (auto* mp = dynamic_cast<MatchMapping*>(p)) {
            for (auto* x : mp->patterns) collectPattern(x);
            if (!mp->rest.empty() && mp->rest != "_") bind(mp->rest);
            return;
        }
        if (auto* mo = dynamic_cast<MatchOr*>(p)) {
            for (auto* x : mo->patterns) collectPattern(x);
            return;
        }
        visit(p);   // MatchValue 的表达式是读取
    }

    void visitMatchCase(MatchCase& n) override {
        collectPattern(n.pattern);
        if (n.guard) visit(n.guard);
        visit(n.body);
    }
};

// ---------------------------------------------------------------- 作用域解析
void Compiler::resolveInScope(Scope* s) {
    // 读取的名字
    for (auto& name : s->reads) {
        if (s->globalDecl.count(name)) continue;
        if (s->vars.count(name)) continue;   // 本作用域绑定
        bool found = false;
        for (Scope* p = s->parent; p; p = p->parent) {
            if (p->kind == Scope::Kind::Class) continue;   // 类作用域对嵌套函数不可见
            auto it = p->vars.find(name);
            if (it == p->vars.end()) continue;
            if (it->second.kind == VarKind::Global) {
                VarInfo vi;
                vi.kind = VarKind::Global;
                s->vars[name] = vi;
            } else {
                if (it->second.kind == VarKind::Local) {
                    it->second.kind = VarKind::Cell;
                    it->second.index = (int)p->cellvars.size();
                    p->cellvars.push_back(name);
                }
                VarInfo vi;
                vi.kind = VarKind::Free;
                vi.index = (int)s->freevars.size();
                s->freevars.push_back(name);
                s->vars[name] = vi;
            }
            found = true;
            break;
        }
        if (!found) {
            VarInfo vi;
            vi.kind = VarKind::Global;   // 运行时回退到内建
            s->vars[name] = vi;
        }
    }
    // nonlocal 声明
    for (auto& name : s->nonlocalDecl) {
        bool found = false;
        for (Scope* p = s->parent; p; p = p->parent) {
            if (p->kind == Scope::Kind::Class) continue;
            auto it = p->vars.find(name);
            if (it == p->vars.end() || it->second.kind == VarKind::Global) continue;
            if (it->second.kind == VarKind::Local) {
                it->second.kind = VarKind::Cell;
                it->second.index = (int)p->cellvars.size();
                p->cellvars.push_back(name);
            }
            VarInfo vi;
            vi.kind = VarKind::Free;
            vi.index = (int)s->freevars.size();
            s->freevars.push_back(name);
            s->vars[name] = vi;
            found = true;
            break;
        }
        if (!found) err(strfmt("nonlocal '", name, "'：外层作用域没有该绑定"));
    }
}

// 方法与类体的词法父（Scope::parent）跳过类作用域，但运行时闭包 cell 沿
// FnCtx::parent 物理嵌套链逐层传递：outer(cell) → class body(derefs) → 方法(derefs)。
// 因此把每个 freevar 沿物理父链补到真正持有 cell 的祖先之前，否则 collectCells
// 会在类体帧/中间函数帧里找不到该 cell，报「闭包变量绑定失败」。
void Compiler::propagateFreeVars(FnCtx* ctx) {
    for (auto& fv : ctx->scope->freevars) {
        for (FnCtx* p = ctx->parent; p; p = p->parent) {
            bool ownsCell = false;
            for (auto& cv : p->scope->cellvars) if (cv == fv) { ownsCell = true; break; }
            if (ownsCell) break;   // cell 已在此作用域，透传链到此为止
            bool has = false;
            for (auto& existing : p->scope->freevars) if (existing == fv) { has = true; break; }
            if (!has) {
                VarInfo vi;
                vi.kind = VarKind::Free;
                vi.index = (int)p->scope->freevars.size();
                p->scope->freevars.push_back(fv);
                if (!p->scope->vars.count(fv)) p->scope->vars[fv] = vi;
            }
        }
    }
}

void Compiler::resolveScope(FnCtx* ctx) {
    resolveInScope(ctx->scope);
    propagateFreeVars(ctx);
    for (auto* ch : ctx->children) resolveScope(ch);
}

// 两遍：先自顶向下 global 覆盖（passG），再解析

// ---------------------------------------------------------------- FnCtx 树
Compiler::FnCtx* Compiler::buildCtxTree(Module* mod) {
    auto* root = new FnCtx();
    root->node = mod;
    root->isModule = true;
    root->name = "<module>";
    root->scope = new Scope();
    root->scope->kind = Scope::Kind::Module;
    ScopeBuilder sb(*this, root);
    sb.visit(mod->body);
    return root;
}

// ---------------------------------------------------------------- IR 索引分配
void Compiler::assignIRIndices(FnCtx* ctx) {
    IRFunc f;
    f.name = ctx->name;
    f.line = ctx->line;
    if (ctx->name != "<module>" && ctx->name != "<lambda>" && !ctx->name.empty())
        f.name_idx = prog.addName(ctx->name);
    if (ctx->isModule) f.flags |= FF_MODULE;
    if (ctx->isClassBody) f.flags |= FF_CLASSBODY;
    if (ctx->isGenerator) f.flags |= FF_GENERATOR;
    if (auto* ld = dynamic_cast<Lambda*>(ctx->node)) { (void)ld; f.flags |= FF_LAMBDA; }
    if (auto* fd = dynamic_cast<FunctionDef*>(ctx->node)) {
        f.n_params = (uint16_t)ctx->scope->params.size();
        if (ctx->parentScopeCtx && ctx->parentScopeCtx->isClassBody) f.flags |= FF_METHOD;
        // *args / **kwargs：两者可以同时出现（def g(a, *b, **c)），
        // 因此必须分别扫描所有形参 —— 之前只看 args.back()，
        // `def g(a, *b, **c)` 会丢掉 FF_VARARG，g(1,2,3) 被误报「最多 2 个参数」。
        if (auto* args = dynamic_cast<arguments*>(fd->args)) {
            for (size_t pi = 0; pi < args->args.size(); pi++) {
                auto* aa = dynamic_cast<arg*>(args->args[pi]);
                if (!aa) continue;
                if (aa->vararg) f.flags |= FF_VARARG;
                if (aa->kwargs) f.flags |= FF_KWARGS;
                if (aa->kwonly) {
                    f.flags |= FF_KWONLY;
                    if (f.kwonlyStart == 0) f.kwonlyStart = (uint16_t)pi;
                }
            }
        }
    }
    if (auto* la = dynamic_cast<Lambda*>(ctx->node)) { (void)la; f.n_params = (uint16_t)ctx->scope->params.size(); }
    if (dynamic_cast<GenExpr*>(ctx->node)) f.n_params = 0;
    ctx->irIdx = prog.addFunc(std::move(f));

    // ClassDef / EnumDef / InterfaceDef → IRClass
    uint8_t cflags = 0;
    bool isClassLike = false;
    if (dynamic_cast<InterfaceDef*>(ctx->node)) { cflags |= CF_INTERFACE; isClassLike = true; }
    if (dynamic_cast<EnumDef*>(ctx->node)) { cflags |= CF_ENUM; isClassLike = true; }
    if (dynamic_cast<ClassDef*>(ctx->node)) isClassLike = true;
    if (ctx->isClassBody && isClassLike) {
        IRClass ic;
        ic.name = ctx->name;
        ic.name_idx = prog.addName(ctx->name);
        ic.body_func = ctx->irIdx;
        ic.flags = cflags;
        ic.line = ctx->line;
        if (auto* cd = dynamic_cast<ClassDef*>(ctx->node)) ic.interfaces = cd->implements;
        ctx->classIdx = (uint32_t)prog.classes.size();
        prog.classes.push_back(ic);
    }

    for (auto* ch : ctx->children) assignIRIndices(ch);
}

// ---------------------------------------------------------------- 名字加载/存储
Compiler::VarInfo Compiler::lookupName(Scope* s, const std::string& name, int line, bool forStore) {
    (void)line;
    (void)forStore;
    auto it = s->vars.find(name);
    if (it != s->vars.end()) return it->second;
    VarInfo vi;
    vi.kind = VarKind::Global;
    vi.index = -1;
    return vi;
}

void Compiler::emitLoadName(Gen& g, const std::string& name, int line) {
    VarInfo vi = lookupName(g.scope, name, line, false);
    switch (vi.kind) {
        case VarKind::Local:
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)vi.index); break;
        case VarKind::Cell:
            emit(g, OP_LOAD_CELL); emitU16(g, (uint16_t)vi.index); break;
        case VarKind::Free:
            emit(g, OP_LOAD_DEREF); emitU16(g, (uint16_t)vi.index); break;
        default:
            emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName(name)); break;
    }
}

void Compiler::emitStoreName(Gen& g, const std::string& name, int line) {
    VarInfo vi = lookupName(g.scope, name, line, true);
    switch (vi.kind) {
        case VarKind::Local:
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)vi.index); break;
        case VarKind::Cell:
            emit(g, OP_STORE_CELL); emitU16(g, (uint16_t)vi.index); break;
        case VarKind::Free:
            emit(g, OP_STORE_DEREF); emitU16(g, (uint16_t)vi.index); break;
        default:
            emit(g, OP_STORE_GLOBAL); emitU32(g, prog.addName(name)); break;
    }
}

// 值在栈顶 → 存入 target（Attribute/Subscript 用临时 slot 重排）
void Compiler::bindTargetStore(AST* target, Gen& g) {
    if (auto* nm = dynamic_cast<Name*>(target)) {
        emitStoreName(g, nm->id, nm->line);
        return;
    }
    if (auto* at = dynamic_cast<Attribute*>(target)) {
        int tmp = g.scope->allocSlot();
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)tmp);
        genExpr(at->value, g, true);
        emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)tmp);
        emit(g, OP_STORE_ATTR); emitU32(g, prog.addName(at->attr));
        return;
    }
    if (auto* sb = dynamic_cast<Subscript*>(target)) {
        int tmp = g.scope->allocSlot();
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)tmp);
        genExpr(sb->value, g, true);
        genExpr(sb->index, g, true);
        emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)tmp);
        emit(g, OP_STORE_INDEX);
        return;
    }
    if (auto* tup = dynamic_cast<Tuple*>(target)) {
        emit(g, OP_UNPACK_SEQUENCE); emitU16(g, (uint16_t)tup->elts.size());
        for (auto* e : tup->elts) bindTargetStore(e, g);
        return;
    }
    if (auto* lst = dynamic_cast<List*>(target)) {
        emit(g, OP_UNPACK_SEQUENCE); emitU16(g, (uint16_t)lst->elts.size());
        for (auto* e : lst->elts) bindTargetStore(e, g);
        return;
    }
    err(strfmt("无效的赋值目标: ", target->clsName()), target->line);
}

// ---------------------------------------------------------------- 异常处理
void Compiler::collectExceptTypes(AST* t, std::vector<std::string>& out, int line) {
    if (auto* n = dynamic_cast<Name*>(t)) { out.push_back(n->id); return; }
    if (auto* tp = dynamic_cast<Tuple*>(t)) {
        for (auto* e : tp->elts) collectExceptTypes(e, out, line);
        return;
    }
    if (auto* at = dynamic_cast<Attribute*>(t)) { out.push_back(at->attr); return; }
    err("except 的类型必须是异常类名、属性名或它们的元组", line);
}

// except 类型能否在编译期静态按名字匹配。
// 已知内建异常名、属性名、及全由它们组成的元组可静态解析；
// 其余（如 `except E`——E 是运行时变量）需要运行时求值类型对象再检查。
static bool isStaticExcType(AST* t) {
    if (!t) return true;                              // 裸 except
    if (auto* n = dynamic_cast<Name*>(t)) return isBuiltinExceptionName(n->id);
    if (auto* at = dynamic_cast<Attribute*>(t)) { (void)at; return true; }
    if (auto* tp = dynamic_cast<Tuple*>(t)) {
        for (auto* e : tp->elts) if (!isStaticExcType(e)) return false;
        return true;
    }
    return false;
}

void Compiler::emitFinallyInline(Gen& g, size_t loopDepth, bool isReturn) {
    // 由内向外：越靠内的 try 越先执行 finally
    std::vector<Gen::FinallyScope> pending;
    for (auto it = g.finallys.rbegin(); it != g.finallys.rend(); ++it) {
        if (!isReturn && it->loopDepth <= loopDepth) break;
        pending.push_back(*it);
    }
    if (pending.empty()) return;
    // 展开期间屏蔽 finally 栈：finally 体内部的 return/break 不应再次展开
    // （否则 finally 里有 return 会无限递归展开）
    std::vector<Gen::FinallyScope> saved = std::move(g.finallys);
    g.finallys.clear();
    for (auto& sc : pending) {
        if (sc.withSlot >= 0) { emitWithExit(g, sc.withSlot); continue; }   // with 的清理
        for (auto* s : *sc.body) genStmt(s, g);
    }
    g.finallys = std::move(saved);
}

// 调用管理器槽里的 __exit__(None, None, None) 并丢弃结果（正常离开 with 时使用）
void Compiler::emitWithExit(Gen& g, int mgrSlot) {
    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)mgrSlot);
    emit(g, OP_LOAD_METHOD); emitU32(g, prog.addName("__exit__"));
    for (int k = 0; k < 3; k++) {
        IRConst c; c.type = KC_NONE;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(c));
    }
    emit(g, OP_CALL_METHOD); emitU16(g, 3); emitU16(g, 0);
    emit(g, OP_POP);
}

// super().method(args) → Base.method(self, args)
// 编译期完成改写：不需要运行时的 __class__ 单元格，也不引入新的对象类型。
// 限制：只支持单一具名基类（`class C(Base)`），多继承请显式写 Base.method(self, ...)。
// 判定 `super` / `super()` 这两种零参引用形式
bool Compiler::isSuperRef(AST* n) {
    if (auto* nm = dynamic_cast<Name*>(n)) return nm->id == "super";
    if (auto* cl = dynamic_cast<Call*>(n)) {
        if (auto* f = dynamic_cast<Name*>(cl->func))
            return f->id == "super" && cl->kw_names.empty() && cl->args.size() <= 2;
    }
    return false;
}

void Compiler::genSuperCall(AST* callNode, AST* attrNode, Gen& g, bool needValue) {
    auto* call = dynamic_cast<Call*>(callNode);
    auto* attr = dynamic_cast<Attribute*>(attrNode);
    // 0) 显式两参形式 super(Base, self).method(...)：直接按给定的基类与 self 展开
    auto* refCall = dynamic_cast<Call*>(attr->value);
    if (refCall && refCall->args.size() == 2) {
        int line2 = call->line;
        genExpr(refCall->args[0], g, true);              // 基类值
        emit(g, OP_LOAD_ATTR); emitU32(g, prog.addName(attr->attr));
        genExpr(refCall->args[1], g, true);              // self
        for (auto* a : call->args) genExpr(a, g, true);
        for (auto* k : call->kw_values) genExpr(k, g, true);
        emit(g, OP_CALL);
        emitU16(g, (uint16_t)(call->args.size() + 1));
        emitU16(g, (uint16_t)call->kw_names.size());
        for (auto& k : call->kw_names) emitU32(g, prog.addName(k));
        if (!needValue) emit(g, OP_POP);
        (void)line2;
        return;
    }
    // 1) 所在类（方法 → 类体的 FnCtx）
    FnCtx* clsCtx = nullptr;
    for (FnCtx* c = g.ctx; c; c = c->parent)
        if (c->isClassBody) { clsCtx = c; break; }
    if (!clsCtx) err("super() 只能出现在类的方法中", call->line);
    auto* cd = clsCtx->node ? dynamic_cast<ClassDef*>(clsCtx->node) : nullptr;
    if (!cd) err("super(): 内部错误：找不到类定义", call->line);
    if (cd->bases.empty())
        err(strfmt("super(): 类 ", cd->name, " 没有基类"), call->line);
    auto* baseName = dynamic_cast<Name*>(cd->bases[0]);
    if (!baseName)
        err("super(): 目前只支持单一具名基类，多继承请显式写 Base.method(self, ...)", call->line);

    // 2) self 参数名：必须是本方法的形参（嵌套函数里的 self 是闭包变量，
    //    名字解析在 AST 阶段完成，改写生成的引用拿不到 cell，故直接报错）
    FnCtx* fnCtx = nullptr;
    for (FnCtx* c = g.ctx; c && c != clsCtx; c = c->parent)
        if (dynamic_cast<FunctionDef*>(c->node) || dynamic_cast<Lambda*>(c->node)) { fnCtx = c; break; }
    if (!fnCtx || fnCtx->parent != clsCtx)
        err("super() 只能直接写在方法体里（嵌套函数内请改用 super(Base, self)", call->line);
    std::string selfName;
    AST* fnNode = fnCtx->node;
    AST* argList = nullptr;
    if (auto* fd = dynamic_cast<FunctionDef*>(fnNode)) argList = fd->args;
    else if (auto* lm = dynamic_cast<Lambda*>(fnNode)) argList = lm->args;
    if (auto* ag = argList ? dynamic_cast<arguments*>(argList) : nullptr)
        if (!ag->args.empty())
            if (auto* a0 = dynamic_cast<arg*>(ag->args[0])) selfName = a0->name;
    if (selfName.empty()) err("super(): 方法没有 self 参数", call->line);

    // 3) Base.method + self + 其余实参 → 普通函数调用（未绑定方法）
    int line = call->line;
    emitLoadName(g, baseName->id, line);
    emit(g, OP_LOAD_ATTR); emitU32(g, prog.addName(attr->attr));
    emitLoadName(g, selfName, line);
    for (auto* a : call->args) genExpr(a, g, true);
    for (auto* k : call->kw_values) genExpr(k, g, true);
    emit(g, OP_CALL);
    emitU16(g, (uint16_t)(call->args.size() + 1));
    emitU16(g, (uint16_t)call->kw_names.size());
    for (auto& k : call->kw_names) emitU32(g, prog.addName(k));
    if (!needValue) emit(g, OP_POP);
}

// with 的字节码布局（多个条目按嵌套展开，与 Python 一致：先进入的后退出）：
//
//   <ctx>  STORE_LOCAL mgr
//   LOAD_LOCAL mgr; LOAD_METHOD __enter__; CALL_METHOD 0; <绑定 as 目标 / POP>
//   PUSH_TRY h                 ; 覆盖 [bodyStart, POP_TRY)
//   <body>                     ; 可能是下一个 with 条目
//   POP_TRY
//   LOAD_LOCAL mgr; LOAD_METHOD __exit__; None×3; CALL_METHOD 3; POP   ; 正常出口
//   JUMP end
// h:                           ; dispatch 已弹出条目并把异常压栈
//   STORE_LOCAL exc
//   LOAD_LOCAL mgr; LOAD_METHOD __exit__; exc.__class__; exc; None; CALL_METHOD 3
//   JUMP_IF_FALSE reraise      ; 返回假值 → 继续抛
//   JUMP end                   ; 返回真值 → 吞掉异常
// reraise: RERAISE
// end:
void Compiler::genWith(AST* node, Gen& g) {
    auto* w = dynamic_cast<With*>(node);
    if (!w || w->items.empty()) return;
    std::vector<int> slots;
    for (size_t i = 0; i < w->items.size(); i++) {
        slots.push_back(g.scope->allocSlot());   // mgr
        slots.push_back(g.scope->allocSlot());   // exc
    }
    genWithItem(node, g, 0, slots);
}

void Compiler::genWithItem(AST* wnode, Gen& g, size_t index, const std::vector<int>& slots) {
    auto* w = dynamic_cast<With*>(wnode);
    auto* it = dynamic_cast<WithItem*>(w->items[index]);
    if (!it) err("无效的 with 条目", wnode->line);
    int mgrSlot = slots[2 * index];
    int excSlot = slots[2 * index + 1];

    genExpr(it->context, g, true);
    emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)mgrSlot);
    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)mgrSlot);
    emit(g, OP_LOAD_METHOD); emitU32(g, prog.addName("__enter__"));
    emit(g, OP_CALL_METHOD); emitU16(g, 0); emitU16(g, 0);
    if (it->target) bindTargetStore(it->target, g);
    else emit(g, OP_POP);

    size_t bodyStart = g.code.size();
    int hidx = (int)g.excTable.size();
    ExcHandlerEntry e;
    e.start = (uint32_t)bodyStart;
    g.excTable.push_back(e);
    emit(g, OP_PUSH_TRY); emitU32(g, (uint32_t)hidx);

    g.finallys.push_back({nullptr, g.loops.size(), mgrSlot});
    if (index + 1 < w->items.size()) genWithItem(wnode, g, index + 1, slots);
    else for (auto* s : w->body) genStmt(s, g);
    g.finallys.pop_back();

    g.excTable[hidx].end = (uint32_t)g.code.size();
    emit(g, OP_POP_TRY);
    emitWithExit(g, mgrSlot);                 // 正常出口
    size_t endJmp = emitJump(g, OP_JUMP);

    // 异常出口
    g.excTable[hidx].target = (uint32_t)g.code.size();
    emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)excSlot);
    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)mgrSlot);
    emit(g, OP_LOAD_METHOD); emitU32(g, prog.addName("__exit__"));
    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)excSlot);
    emit(g, OP_LOAD_ATTR); emitU32(g, prog.addName("__class__"));
    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)excSlot);
    { IRConst c; c.type = KC_NONE; emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(c)); }
    emit(g, OP_CALL_METHOD); emitU16(g, 3); emitU16(g, 0);
    size_t noSuppress = emitJump(g, OP_JUMP_IF_FALSE);
    size_t skipReraise = emitJump(g, OP_JUMP);
    patchTo(g, noSuppress, g.code.size());
    emit(g, OP_RERAISE);
    patchTo(g, skipReraise, g.code.size());
    patchTo(g, endJmp, g.code.size());
}

void Compiler::genDel(AST* node, Gen& g) {
    auto* d = dynamic_cast<Del*>(node);
    if (!d) return;
    for (AST* t : d->targets) {
        if (auto* nm = dynamic_cast<Name*>(t)) {
            VarInfo vi = lookupName(g.scope, nm->id, nm->line, true);
            if (vi.kind == VarKind::Local) {
                // 局部栈槽：置为未绑定哨兵，之后读取抛 UnboundLocalError
                emit(g, OP_DELETE_LOCAL); emitU16(g, (uint16_t)vi.index);
            } else if (vi.kind == VarKind::Global || vi.kind == VarKind::Builtin) {
                emit(g, OP_DELETE_NAME); emitU32(g, prog.addName(nm->id));
            } else {
                err(strfmt("del 暂不支持删除闭包变量 '", nm->id,
                           "'（cell / free 变量）"), nm->line);
            }
        } else if (auto* at = dynamic_cast<Attribute*>(t)) {
            genExpr(at->value, g, true);
            emit(g, OP_DELETE_ATTR); emitU32(g, prog.addName(at->attr));
        } else if (auto* sb = dynamic_cast<Subscript*>(t)) {
            genExpr(sb->value, g, true);
            genIndexValue(sb->index, g);
            emit(g, OP_DELETE_INDEX);
        } else {
            err(strfmt("del 的目标必须是变量名、属性或下标元素，但得到 ", t->clsName()),
                t->line);
        }
    }
}

void Compiler::genRaise(AST* node, Gen& g) {
    auto* r = dynamic_cast<Raise*>(node);
    if (!r) return;
    if (!r->exc) { emit(g, OP_RERAISE); return; }   // 裸 raise：重新抛出当前异常
    genExpr(r->exc, g, true);
    emit(g, OP_RAISE);
}

// try/except/else/finally 的字节码布局：
//
//   PUSH_TRY fin            ; 覆盖 [bodyStart, finallyNorm)，target=finallyExc
//   PUSH_TRY cN ... PUSH_TRY c0   ; except 条目倒序压栈 → 栈顶是第一个子句
//   <body>
//   POP_TRY × n             ; 弹出 except 条目（保留 fin）
//   JUMP else/finallyNorm
// handler_0: <绑定 as 名字> <body> JUMP finallyNorm
// ...
// else:      <orelse>                    ; 正常路径，不经过 handler
// finallyNorm:
//   POP_TRY                 ; 统一弹掉 fin
//   <finalbody>
//   JUMP end
// finallyExc:               ; 异常路径：fin 已被 dispatch 弹出
//   <finalbody>
//   RERAISE
// end:
// 块表达式取值辅助：编译语句列表，最后一个表达式语句的值存入 slot
// （最后一个语句不是表达式语句、或列表为空时存 None；其余语句照常执行）
void Compiler::genBodyCapture(std::vector<ast::AST*>& body, int slot, Gen& g) {
    auto storeNone = [&]() {
        IRConst nc; nc.type = KC_NONE;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
    };
    if (body.empty()) { storeNone(); return; }
    for (size_t i = 0; i < body.size(); i++) {
        AST* s = body[i];
        if (i + 1 < body.size()) { genStmt(s, g); continue; }
        if (auto* es = dynamic_cast<ExprStmt*>(s)) {
            genExpr(es->value, g, true);
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
        } else {
            genStmt(s, g);
            storeNone();
        }
    }
}

void Compiler::genTry(AST* node, Gen& g, int captureSlot) {
    auto* t = dynamic_cast<Try*>(node);
    auto* te = dynamic_cast<TryExp*>(node);   // 块 try 表达式与 Try 语句共用布局
    if (!t && !te) return;
    std::vector<AST*>& bodyV     = t ? t->body     : te->body;
    std::vector<AST*>& handlersV = t ? t->handlers : te->handlers;
    std::vector<AST*>& orelseV   = t ? t->orelse   : te->orelse;
    std::vector<AST*>& finalbodyV= t ? t->finalbody: te->finalbody;
    bool hasFinally = !finalbodyV.empty();
    bool hasElse = !orelseV.empty();

    // 1) finally 保护条目
    size_t bodyStart = g.code.size();
    int finIdx = -1;
    if (hasFinally) {
        finIdx = (int)g.excTable.size();
        ExcHandlerEntry e;
        e.start = (uint32_t)bodyStart;
        g.excTable.push_back(e);
        emit(g, OP_PUSH_TRY);
        emitU32(g, (uint32_t)finIdx);
    }

    // 2) except 条目：统一一个裸 handler 覆盖整个 try 体。
    //    类型匹配在 handler 入口用 isinstance 依次进行——这样 `except E`（E 为运行时
    //    变量）、元组、自定义异常类都能正确匹配，且多 except 的回退顺序与 Python 一致
    //    （不再依赖 excTable 的编译期名字匹配）。
    struct Clause { ExceptHandler* h = nullptr; AST* typeExpr = nullptr; };
    std::vector<Clause> clauses;
    for (auto* hn : handlersV) {
        auto* h = dynamic_cast<ExceptHandler*>(hn);
        if (!h) continue;
        clauses.push_back({h, h->type});
    }
    int exceptEntry = -1;
    if (!clauses.empty()) {
        exceptEntry = (int)g.excTable.size();
        ExcHandlerEntry e;
        e.start = (uint32_t)bodyStart;
        g.excTable.push_back(e);   // typeIdx 保持 UINT32_MAX = 裸，入口处自行判断类型
        emit(g, OP_PUSH_TRY);
        emitU32(g, (uint32_t)exceptEntry);
    }

    // 3) try 体
    g.finallys.push_back({&finalbodyV, g.loops.size()});
    if (captureSlot >= 0) genBodyCapture(bodyV, captureSlot, g);
    else for (auto* s : bodyV) genStmt(s, g);
    g.finallys.pop_back();

    uint32_t bodyEnd = (uint32_t)g.code.size();
    if (exceptEntry >= 0) {
        g.excTable[exceptEntry].end = bodyEnd;
        emit(g, OP_POP_TRY);
    }
    size_t jumpAfterBody = emitJump(g, OP_JUMP);

    // 4) handler 代码：统一入口，入口处依次做 isinstance 检查
    std::vector<size_t> handlerJumps;
    if (exceptEntry >= 0) {
        size_t hip = g.code.size();
        g.excTable[exceptEntry].target = (uint32_t)hip;
        // dispatch 已把异常对象压栈 → 暂存到隐藏槽，供后续检查/绑定复用
        int excSlot = g.scope->allocSlot();
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)excSlot);
        std::vector<size_t> nextClauseJumps;   // 类型不匹配 → 跳到下一子句
        for (size_t ci = 0; ci < clauses.size(); ci++) {
            // 类型检查：裸 except 无条件匹配；否则 isinstance(exc, typeexpr)
            if (clauses[ci].typeExpr) {
                // EXC_MATCH 等价 isinstance(exc, <type>)：handler 入口每个
                // 子句都要做类型匹配，直接调 isInstanceValue 省掉一次全局
                // isinstance 查找和内建调用（CallArgs 分配）。
                emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)excSlot);
                genExpr(clauses[ci].typeExpr, g, true);
                emit(g, OP_EXC_MATCH);
                nextClauseJumps.push_back(emitJump(g, OP_JUMP_IF_FALSE));
            }
            // 匹配：绑定异常对象（或丢弃）
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)excSlot);
            if (!clauses[ci].h->name.empty())
                emitStoreName(g, clauses[ci].h->name, clauses[ci].h->line);
            else
                emit(g, OP_POP);
            g.finallys.push_back({&finalbodyV, g.loops.size()});
            if (captureSlot >= 0) genBodyCapture(clauses[ci].h->body, captureSlot, g);
            else for (auto* s : clauses[ci].h->body) genStmt(s, g);
            g.finallys.pop_back();
            handlerJumps.push_back(emitJump(g, OP_JUMP));
            // 所有指向本子句"下一个"的失败跳转，落到下一条子句检查处
            for (size_t j : nextClauseJumps) patchTo(g, j, g.code.size());
            nextClauseJumps.clear();
        }
        // 所有子句均未匹配：reraise（本裸 handler 已从 tryStack 弹出 → 交外层）
        emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)excSlot);
        emit(g, OP_RERAISE);
    }

    // 5) else：正常出口（此处 except 条目已弹出，异常不再被本 try 捕获）
    if (hasElse) {
        patchTo(g, jumpAfterBody, g.code.size());
        g.finallys.push_back({&finalbodyV, g.loops.size()});
        if (captureSlot >= 0) genBodyCapture(orelseV, captureSlot, g);
        else for (auto* s : orelseV) genStmt(s, g);
        g.finallys.pop_back();
    }

    size_t finallyNorm = g.code.size();
    for (size_t j : handlerJumps) patchTo(g, j, finallyNorm);
    if (!hasElse) patchTo(g, jumpAfterBody, finallyNorm);

    // 6) finally
    if (hasFinally) {
        g.excTable[finIdx].end = (uint32_t)finallyNorm;
        emit(g, OP_POP_TRY);
        for (auto* s : finalbodyV) genStmt(s, g);
        size_t jumpOver = emitJump(g, OP_JUMP);
        size_t finallyExc = g.code.size();
        g.excTable[finIdx].target = (uint32_t)finallyExc;
        for (auto* s : finalbodyV) genStmt(s, g);
        emit(g, OP_RERAISE);
        patchTo(g, jumpOver, g.code.size());
    }
}

// ---------------------------------------------------------------- 语句生成
void Compiler::markPos(Gen& g, AST* node) {
    if (!node || node->line <= 0) return;
    if (node->line == g.lastLine && node->col == g.lastCol) return;
    IRPos p;
    p.ip = (uint32_t)g.code.size();
    p.line = (uint32_t)node->line;
    p.col = (uint32_t)(node->col > 0 ? node->col : 1);
    p.endLine = (uint32_t)(node->endLine > 0 ? node->endLine : node->line);
    p.endCol = (uint32_t)(node->endCol > 0 ? node->endCol : (int)p.col + 1);
    if (p.endLine < p.line || (p.endLine == p.line && p.endCol <= p.col)) {
        p.endLine = p.line;
        p.endCol = p.col + 1;
    }
    g.lineTable.push_back(p);
    g.lastLine = node->line;
    g.lastCol = node->col;
}

// ---------------------------------------------------------------- 轻量属性元表
// 内置属性名走编译期元表登记，不生成运行时装饰器调用；其余 @decorator 保持
// 原有运行时调用语义。自定义属性用通用形式 @attr("name", value)。
bool Compiler::isMetadataAttr(AST* decor, std::string& attrName, AST*& valueExpr) {
    valueExpr = nullptr;
    if (auto* nm = dynamic_cast<Name*>(decor)) {
        if (nm->id == "route" || nm->id == "inject" || nm->id == "serialize" ||
            nm->id == "meta" || nm->id == "attr") {
            attrName = nm->id;
            return true;
        }
        return false;
    }
    auto* cl = dynamic_cast<Call*>(decor);
    if (!cl) return false;
    auto* fn = dynamic_cast<Name*>(cl->func);
    if (!fn) return false;
    const std::string& base = fn->id;
    if (base == "attr") {
        if (cl->args.size() >= 2 && cl->kw_names.empty()) {
            if (auto* c = dynamic_cast<Constant*>(cl->args[0])) {
                if (auto* s = std::get_if<std::string>(&c->value)) {
                    attrName = *s;
                    valueExpr = cl->args[1];
                    return true;
                }
            }
            err("@attr 的第一个参数必须是编译期字符串常量", cl->line);
        }
        if (cl->args.empty() && cl->kw_names.size() == 1 && cl->kw_values.size() == 1) {
            attrName = cl->kw_names[0];
            valueExpr = cl->kw_values[0];
            return true;
        }
        err("@attr 用法：@attr(\"name\", value) 或 @attr(name=value)", cl->line);
    }
    if (base != "route" && base != "inject" && base != "serialize" && base != "meta")
        return false;
    attrName = base;
    if (cl->args.size() == 1 && cl->kw_names.empty()) valueExpr = cl->args[0];
    else if (!cl->args.empty() || !cl->kw_names.empty())
        err(strfmt("@", base, " 仅支持单个位置参数（轻量元数据，不做注解处理器）"), cl->line);
    return true;
}

// 元表键保留口径：对象模型/反射的 `__x__` 特殊名不得作为属性键，
// 否则元表键会与内建特殊属性同名、在读取时分派不清。
static bool isReservedMetaKey(const std::string& n) {
    if (n.size() >= 4 && n.compare(0, 2, "__") == 0 &&
        n.compare(n.size() - 2, 2, "__") == 0)
        return true;
    static const std::unordered_set<std::string> reserved = {
        "__name__", "__file__", "__class__", "__doc__", "__annotations__",
        "__methods__", "__ops__", "__match_args__", "__attrs__",
        "__field_attrs__", "__method_attrs__", "__bases__", "__dict__", "__module__",
    };
    return reserved.count(n) != 0;
}

std::vector<AST*> Compiler::emitAttrMeta(Gen& g, const std::vector<AST*>& decorators,
                                         const std::function<void(Gen&)>& loadTarget,
                                         uint8_t kind, const std::string& fieldName) {
    struct Entry { std::string name; AST* value; int line; };
    std::vector<Entry> metas;
    std::vector<AST*> normal;
    for (auto* d : decorators) {
        std::string nm; AST* ve = nullptr;
        if (isMetadataAttr(d, nm, ve)) metas.push_back({nm, ve, d->line});
        else normal.push_back(d);
    }
    // 编译期校验：元表键不得撞内建特殊名，同一目标上不得重复声明（不静默覆盖）
    std::unordered_map<std::string, int> seenKeys;
    for (auto& e : metas) {
        if (isReservedMetaKey(e.name))
            errConflict(strfmt("元表键 '", e.name,
                               "' 与内建特殊名冲突（'__x__' 形式保留给对象模型与反射），不静默覆盖"),
                        e.line);
        auto ins = seenKeys.emplace(e.name, e.line);
        if (!ins.second)
            errConflict(strfmt("元表键 '", e.name, "' 重复声明（第 ", ins.first->second,
                               " 行已声明），不静默覆盖"), e.line);
    }
    if (!metas.empty()) {
        loadTarget(g);
        if (kind) { emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(fieldName)); }
        for (auto& e : metas) {
            emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(e.name));
            if (e.value) genExpr(e.value, g, true);
            else {
                IRConst c; c.type = KC_BOOL; c.b = true;
                emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(c));
            }
        }
        emit(g, OP_SET_ATTRS); emitU8(g, kind); emitU16(g, (uint16_t)metas.size());
    }
    return normal;
}

void Compiler::emitFieldAttrs(Gen& g, const std::vector<AST*>& decorators,
                              const std::string& fieldName) {
    if (decorators.empty()) return;
    if (!g.ctx->isClassBody)
        err("属性只能挂在类字段、函数或类上", decorators[0]->line);
    auto it = g.scope->vars.find("__field_attrs_meta__");
    if (it == g.scope->vars.end() || it->second.kind != VarKind::Local)
        err("内部错误：类体缺少属性元表槽", decorators[0]->line);
    int slot = it->second.index;
    auto normal = emitAttrMeta(g, decorators, [this, slot](Gen& gg) {
        emit(gg, OP_LOAD_LOCAL); emitU16(gg, (uint16_t)slot);
    }, 1, fieldName);
    if (!normal.empty())
        err("字段属性仅支持 @route / @inject / @serialize / @attr，不支持运行时装饰器",
            normal[0]->line);
}

void Compiler::genStmt(AST* node, Gen& g) {
    markPos(g, node);
    if (auto* s = dynamic_cast<ExprStmt*>(node)) {
        genExpr(s->value, g, false);
        return;
    }
    if (auto* s = dynamic_cast<Pass*>(node)) { emit(g, OP_NOP); return; }
    if (auto* s = dynamic_cast<Break*>(node)) {
        if (g.loops.empty()) err("break 只能出现在循环/switch 内", s->line);
        // break 要跨越的循环（含目标本身）：从最内层往外，逐个弹掉 for 的迭代器
        auto popIters = [&](size_t from) {
            for (size_t i = g.loops.size(); i-- > from;)
                if (g.loops[i]->isFor) emit(g, OP_POP);
        };
        if (!s->label.empty()) {
            // 带标签：查找命名循环
            LoopCtx* target = nullptr;
            size_t depth = 0;
            for (size_t i = g.loops.size(); i-- > 0;)
                if (g.loops[i]->label == s->label) { target = g.loops[i]; depth = i; break; }
            if (!target) err(strfmt("未找到标签 '", s->label, "'"), s->line);
            popIters(depth);
            emitFinallyInline(g, depth, false);
            target->breakJumps.push_back(emitJump(g, OP_JUMP));
        } else {
            popIters(g.loops.size() - 1);
            emitFinallyInline(g, g.loops.size() - 1, false);
            g.loops.back()->breakJumps.push_back(emitJump(g, OP_JUMP));
        }
        return;
    }
    if (auto* s = dynamic_cast<Continue*>(node)) {
        if (g.loops.empty()) err("continue 只能出现在循环内", s->line);
        if (!s->label.empty()) {
            LoopCtx* target = nullptr;
            size_t depth = 0;
            for (size_t i = g.loops.size(); i-- > 0;)
                if (g.loops[i]->label == s->label) { target = g.loops[i]; depth = i; break; }
            if (!target) err(strfmt("未找到标签 '", s->label, "'"), s->line);
            // 带标签 continue 跳到目标循环的下一次迭代，必须弹出所有比目标更内层的
            // for 迭代器（保留目标自身的迭代器，它要继续 FOR_ITER）。否则求值栈上
            // 残留内层迭代器，FOR_ITER 会消费错对象导致死循环 / 栈泄漏。
            auto popIters = [&](size_t from) {
                for (size_t i = g.loops.size(); i-- > from;)
                    if (g.loops[i]->isFor) emit(g, OP_POP);
            };
            popIters(depth + 1);
            emitFinallyInline(g, depth, false);
            target->continueJumps.push_back(emitJump(g, OP_JUMP));
        } else {
            emitFinallyInline(g, g.loops.size() - 1, false);
            g.loops.back()->continueJumps.push_back(emitJump(g, OP_JUMP));
        }
        return;
    }
    if (auto* s = dynamic_cast<Return*>(node)) {
        if (s->value) genExpr(s->value, g, true);
        else { IRConst c; c.type = KC_NONE; emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(c)); }
        // 值已在栈上；就地执行 finally（不能先弹，否则返回值丢失）
        if (!g.finallys.empty()) {
            // 先把返回值挪到临时 slot，跑完 finally 再放回栈顶
            int tmp = g.scope->allocSlot();
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)tmp);
            emitFinallyInline(g, 0, true);
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)tmp);
        }
        emit(g, OP_RETURN);
        return;
    }
    if (auto* s = dynamic_cast<Raise*>(node)) { genRaise(node, g); return; }
    if (auto* s = dynamic_cast<Try*>(node)) { genTry(node, g); return; }
    if (auto* s = dynamic_cast<With*>(node)) { genWith(node, g); return; }
    if (auto* s = dynamic_cast<Del*>(node)) { genDel(node, g); return; }
    if (auto* s = dynamic_cast<Assert*>(node)) {
        genExpr(s->test, g, true);
        if (s->msg) { genExpr(s->msg, g, true); emit(g, OP_ASSERT); emitU8(g, 1); }
        else { emit(g, OP_ASSERT); emitU8(g, 0); }
        return;
    }
    if (auto* s = dynamic_cast<Global*>(node)) { return; }
    if (auto* s = dynamic_cast<Nonlocal*>(node)) { return; }

    if (auto* s = dynamic_cast<Assign*>(node)) {
        if (s->targets.size() == 1) {
            AST* t = s->targets[0];
            if (auto* nm = dynamic_cast<Name*>(t)) {
                genExpr(s->value, g, true);
                emitStoreName(g, nm->id, nm->line);
            } else if (auto* at = dynamic_cast<Attribute*>(t)) {
                genExpr(at->value, g, true);
                genExpr(s->value, g, true);
                emit(g, OP_STORE_ATTR); emitU32(g, prog.addName(at->attr));
            } else if (auto* sb = dynamic_cast<Subscript*>(t)) {
                genExpr(sb->value, g, true);
                genIndexValue(sb->index, g);
                genExpr(s->value, g, true);
                emit(g, OP_STORE_INDEX);
            } else if (auto* setT = dynamic_cast<Set*>(t)) {
                // 结构化绑定：{a, b} = expr → a = expr.a / expr["a"]
                int tmp = g.scope->allocSlot();
                genExpr(s->value, g, true);
                emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)tmp);
                for (auto* e : setT->elts) {
                    auto* nm = dynamic_cast<Name*>(e);
                    if (!nm) err("结构化绑定的目标必须是名字", e->line);
                    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)tmp);
                    // 优先属性访问，失败回退下标——用 LOAD_ATTR（对象）——字典用下标
                    // 统一：尝试属性（对象）→ 由运行时属性失败时报错；字典场景用下标
                    // 简化：LOAD_ATTR（Instance/对象）；若是 Dict 运行时会失败——
                    // 用 OP_LOAD_INDEX 更通用：压名字常量作键
                    emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(nm->id));
                    emit(g, OP_LOAD_INDEX);
                    emitStoreName(g, nm->id, nm->line);
                }
                return;
            } else if (auto* tup = dynamic_cast<Tuple*>(t)) {
                genExpr(s->value, g, true);
                emit(g, OP_UNPACK_SEQUENCE); emitU16(g, (uint16_t)tup->elts.size());
                for (auto* e : tup->elts) bindTargetStore(e, g);
            } else if (auto* lst = dynamic_cast<List*>(t)) {
                genExpr(s->value, g, true);
                emit(g, OP_UNPACK_SEQUENCE); emitU16(g, (uint16_t)lst->elts.size());
                for (auto* e : lst->elts) bindTargetStore(e, g);
            } else {
                err(strfmt("无效的赋值目标: ", t->clsName()), t->line);
            }
            if (!s->decorator_list.empty()) {
                if (auto* nm = dynamic_cast<Name*>(t))
                    emitFieldAttrs(g, s->decorator_list, nm->id);
                else
                    err("字段属性只能挂在单个名字目标上", s->line);
            }
            return;
        }
        // 链式赋值 a = b = c：值先存临时 slot
        int tmp = g.scope->allocSlot();
        genExpr(s->value, g, true);
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)tmp);
        for (size_t i = 0; i < s->targets.size(); i++) {
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)tmp);
            bindTargetStore(s->targets[i], g);
        }
        return;
    }

    if (auto* s = dynamic_cast<AugAssign*>(node)) {
        int binOp = 0;
        switch ((int64_t)s->op) {
            case Add: binOp = OP_BINARY_ADD; break;
            case Sub: binOp = OP_BINARY_SUB; break;
            case Mult: binOp = OP_BINARY_MUL; break;
            case Div: binOp = OP_BINARY_DIV; break;
            case FloorDiv: binOp = OP_BINARY_FLOORDIV; break;
            case Mod: binOp = OP_BINARY_MOD; break;
            case Pow: binOp = OP_BINARY_POW; break;
            case LShift: binOp = OP_BINARY_LSHIFT; break;
            case RShift: binOp = OP_BINARY_RSHIFT; break;
            case BitAnd: binOp = OP_BINARY_BAND; break;
            case BitOr: binOp = OP_BINARY_BOR; break;
            case BitXor: binOp = OP_BINARY_BXOR; break;
            default: err("无效的增强赋值运算符", s->line);
        }
        if (auto* nm = dynamic_cast<Name*>(s->target)) {
            emitLoadName(g, nm->id, nm->line);
            genExpr(s->value, g, true);
            emit(g, (uint8_t)binOp);
            emitStoreName(g, nm->id, nm->line);
        } else if (auto* at = dynamic_cast<Attribute*>(s->target)) {
            genExpr(at->value, g, true);
            emit(g, OP_DUP);
            emit(g, OP_LOAD_ATTR); emitU32(g, prog.addName(at->attr));
            genExpr(s->value, g, true);
            emit(g, (uint8_t)binOp);
            emit(g, OP_STORE_ATTR); emitU32(g, prog.addName(at->attr));
        } else if (auto* sb = dynamic_cast<Subscript*>(s->target)) {
            genExpr(sb->value, g, true);
            genIndexValue(sb->index, g);
            emit(g, OP_DUP2);
            emit(g, OP_LOAD_INDEX);
            genExpr(s->value, g, true);
            emit(g, (uint8_t)binOp);
            emit(g, OP_STORE_INDEX);
        } else {
            err("无效的增强赋值目标", s->line);
        }
        return;
    }

    if (auto* s = dynamic_cast<AnnAssign*>(node)) {
        if (s->value) {
            if (auto* nm = dynamic_cast<Name*>(s->target)) {
                genExpr(s->value, g, true);
                emitStoreName(g, nm->id, nm->line);
            } else {
                AST* t = s->target;
                // 复用 Assign 单目标逻辑
                Assign fake;
                fake.targets.push_back(t);
                fake.value = s->value;
                fake.line = s->line;
                genStmt(&fake, g);
            }
        }
        // 注解存元数据（编译期字符串化）
        if (auto* nm = dynamic_cast<Name*>(s->target)) {
            std::string anno = typeReprStr(s->annotation, &typeAliases);
            uint32_t annoIdx = addStrConst(anno);
            uint32_t nameIdx = prog.addName(nm->id);
            if (g.ctx->isModule) prog.moduleVarAnnots.push_back({nameIdx, annoIdx});
            else if (g.ctx->isClassBody && g.ctx->classIdx != UINT32_MAX)
                prog.classes[g.ctx->classIdx].varAnnots.push_back({nameIdx, annoIdx});
            if (!s->decorator_list.empty())
                emitFieldAttrs(g, s->decorator_list, nm->id);
        }
        return;
    }

    if (auto* s = dynamic_cast<If*>(node)) {
        genExpr(s->test, g, true);
        size_t elseJmp = emitJump(g, OP_JUMP_IF_FALSE);
        for (auto* b : s->body) genStmt(b, g);
        if (!s->orelse.empty()) {
            size_t endJmp = emitJump(g, OP_JUMP);
            patchTo(g, elseJmp, g.code.size());
            for (auto* b : s->orelse) genStmt(b, g);
            patchTo(g, endJmp, g.code.size());
        } else {
            patchTo(g, elseJmp, g.code.size());
        }
        return;
    }

    if (auto* s = dynamic_cast<While*>(node)) {
        size_t loopStart = g.code.size();
        genExpr(s->test, g, true);
        size_t exitJmp = emitJump(g, OP_JUMP_IF_FALSE);
        LoopCtx lc;
        lc.continueTarget = loopStart;
        lc.label = g.pendingLabel;
        g.pendingLabel.clear();
        g.loops.push_back(&lc);
        for (auto* b : s->body) genStmt(b, g);
        // 回到循环开始
        size_t backJmp = emitJump(g, OP_JUMP);
        patchTo(g, backJmp, loopStart);
        // 正常退出（条件为假）→ 进入 else 子句；break 则跳过 else
        size_t normalExit = g.code.size();
        patchTo(g, exitJmp, normalExit);
        g.loops.pop_back();   // else 里的 break/continue 属于外层循环
        for (auto* b : s->orelse) genStmt(b, g);
        size_t end = g.code.size();
        for (auto j : lc.breakJumps) patchTo(g, j, end);
        for (auto j : lc.continueJumps) patchTo(g, j, lc.continueTarget);
        return;
    }

    if (auto* s = dynamic_cast<For*>(node)) {
        genExpr(s->iter, g, true);
        emit(g, OP_GET_ITER);
        size_t loopStart = g.code.size();
        size_t exitJmp = emitJump(g, OP_FOR_ITER);
        // 存储循环变量
        AST* t = s->target;
        if (auto* nm = dynamic_cast<Name*>(t)) emitStoreName(g, nm->id, nm->line);
        else if (auto* tup = dynamic_cast<Tuple*>(t)) {
            emit(g, OP_UNPACK_SEQUENCE); emitU16(g, (uint16_t)tup->elts.size());
            for (auto* e : tup->elts) bindTargetStore(e, g);
        } else if (auto* lst = dynamic_cast<List*>(t)) {
            emit(g, OP_UNPACK_SEQUENCE); emitU16(g, (uint16_t)lst->elts.size());
            for (auto* e : lst->elts) bindTargetStore(e, g);
        } else bindTargetStore(t, g);

        LoopCtx lc;
        lc.isFor = true;
        lc.continueTarget = loopStart;
        lc.label = g.pendingLabel;
        g.pendingLabel.clear();
        g.loops.push_back(&lc);
        for (auto* b : s->body) genStmt(b, g);
        // continue → 回到 FOR_ITER
        size_t backJmp = emitJump(g, OP_JUMP);
        patchTo(g, backJmp, loopStart);
        // 迭代正常耗尽 → 进入 else 子句；break 则跳过 else
        size_t normalExit = g.code.size();
        patchTo(g, exitJmp, normalExit);
        g.loops.pop_back();   // else 里的 break/continue 属于外层循环
        for (auto* b : s->orelse) genStmt(b, g);
        size_t end = g.code.size();
        for (auto j : lc.breakJumps) patchTo(g, j, end);
        for (auto j : lc.continueJumps) patchTo(g, j, lc.continueTarget);
        return;
    }

    if (auto* s = dynamic_cast<Match*>(node)) {
        int subjSlot = g.scope->allocSlot();
        genExpr(s->subject, g, true);
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)subjSlot);
        auto loader = [this, subjSlot](Gen& gg) {
            emit(gg, OP_LOAD_LOCAL); emitU16(gg, (uint16_t)subjSlot);
        };
        std::vector<size_t> endJumps;
        for (auto* cs : s->cases) {
            auto* cse = dynamic_cast<MatchCase*>(cs);
            std::vector<size_t> fails;
            genPatternTest(cse->pattern, g, fails, loader);
            // 先绑定模式变量再求值 guard：guard 需要能引用模式中绑定的名字
            // （如 `case [a, b] if a > 10:`），否则会 NameError。
            genPatternBind(cse->pattern, g, loader);
            if (cse->guard) {
                genExpr(cse->guard, g, true);
                fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
            }
            for (auto* b : cse->body) genStmt(b, g);
            endJumps.push_back(emitJump(g, OP_JUMP));
            size_t nextCase = g.code.size();
            for (auto f : fails) patchTo(g, f, nextCase);
        }
        // 全部未匹配 → 静默通过（Python 抛 MatchError；我们无异常 → 不做处理）
        size_t end = g.code.size();
        for (auto e : endJumps) patchTo(g, e, end);
        return;
    }

    if (auto* s = dynamic_cast<Import*>(node)) {
        for (auto* a : s->names) {
            auto* al = dynamic_cast<Alias*>(a);
            if (!al) continue;
            auto prefixes = modulePrefixes(al->name);
            if (prefixes.empty()) continue;
            // `import a.b.c` 绑定顶层名 a，并逐级把子模块挂到父模块的命名空间上；
            // 带 as 时直接绑定别名到最末级模块（Python 语义）。
            // 相对形式 `.pkg.m` / `.m` 同理，绑定的顶层名是去掉前导点后的第一段。
            auto loadMod = [&](const std::string& mn) {
                uint32_t idx = 0;
                if (pendingImportMap) {
                    auto it = pendingImportMap->find(al);
                    if (it != pendingImportMap->end() && mn == al->name) idx = it->second;
                    else idx = registerModule(mn, curFile, s->line);
                } else {
                    idx = registerModule(mn, curFile, s->line);
                }
                emit(g, OP_IMPORT_MODULE);
                emitU32(g, idx);
            };
            auto topSegment = [](const std::string& nm) {
                size_t d = 0;
                while (d < nm.size() && nm[d] == '.') d++;
                size_t end = nm.find('.', d);
                return end == std::string::npos ? nm.substr(d) : nm.substr(d, end - d);
            };
            if (!al->asname.empty()) {
                loadMod(al->name);
                emitStoreName(g, al->asname, al->line);
            } else if (prefixes.size() == 1) {
                loadMod(prefixes[0]);
                emitStoreName(g, topSegment(prefixes[0]), al->line);
            } else {
                // 先绑定顶层模块
                std::string first = prefixes[0];
                loadMod(first);
                emitStoreName(g, topSegment(first), al->line);
                // 逐级挂接： parent 载入 → child 载入 → STORE_ATTR
                std::string prev = first;
                for (size_t i = 1; i < prefixes.size(); i++) {
                    loadMod(prev);
                    loadMod(prefixes[i]);
                    std::string seg = prefixes[i].substr(prefixes[i].find_last_of('.') + 1);
                    emit(g, OP_STORE_ATTR);
                    emitU32(g, prog.addName(seg));
                    prev = prefixes[i];
                }
            }
        }
        return;
    }
    if (auto* s = dynamic_cast<ImportFrom*>(node)) {
        for (auto* a : s->names) {
            auto* al = dynamic_cast<Alias*>(a);
            if (!al) continue;
            uint32_t modIdx = 0;
            if (pendingImportMap) {
                auto it = pendingImportMap->find(al);
                modIdx = it != pendingImportMap->end() ? it->second : registerModule(s->module, curFile, s->line);
            } else {
                modIdx = registerModule(s->module, curFile, s->line);
            }
            if (al->name == "*" && !s->kind.empty()) {
                // import kind mod.*：按种类过滤拷入全部公开符号
                uint8_t ik = IK_NONE;
                if (!importKindFromName(s->kind, ik))
                    err(strfmt("未知 import 种类 '", s->kind, "'"), s->line);
                emit(g, OP_IMPORT_MODULE);
                emitU32(g, modIdx);
                emit(g, OP_IMPORT_KIND_STAR);
                emitU8(g, ik);
                continue;
            }
            if (al->name == "*") {
                // from m import *：按模块 __all__ / 公开名拷入当前模块命名空间
                emit(g, OP_IMPORT_STAR);
                emitU32(g, modIdx);
                continue;
            }
            // 选择性 import（import kind mod.Sym）：只取声明符号，不做子模块直绑
            if (!s->kind.empty()) {
                uint8_t ik = IK_NONE;
                if (!importKindFromName(s->kind, ik))
                    err(strfmt("未知 import 种类 '", s->kind, "'"), s->line);
                emit(g, OP_IMPORT_MODULE);
                emitU32(g, modIdx);
                emit(g, OP_IMPORT_KIND);
                emitU32(g, prog.addName(al->name));
                emitU8(g, ik);
                std::string bound = al->asname.empty() ? al->name : al->asname;
                emitStoreName(g, bound, al->line);
                continue;
            }
            // from pkg import sub / from . import sub：子模块直绑（并挂到包命名空间）
            auto bindIt = directModuleBind.find(al);
            if (bindIt != directModuleBind.end()) {
                uint32_t subIdx = bindIt->second;
                auto pkgIt = directModulePkg.find(al);
                if (pkgIt != directModulePkg.end()) {
                    emit(g, OP_IMPORT_MODULE); emitU32(g, pkgIt->second);
                    emit(g, OP_IMPORT_MODULE); emitU32(g, subIdx);
                    emit(g, OP_STORE_ATTR);
                    emitU32(g, prog.addName(al->name));
                }
                emit(g, OP_IMPORT_MODULE);
                emitU32(g, subIdx);
                std::string bound = al->asname.empty() ? al->name : al->asname;
                emitStoreName(g, bound, al->line);
                continue;
            }
            std::string bound = al->asname.empty() ? al->name : al->asname;
            emit(g, OP_IMPORT_MODULE);
            emitU32(g, modIdx);
            emit(g, OP_IMPORT_ATTR);
            emitU32(g, prog.addName(al->name));
            emitStoreName(g, bound, al->line);
        }
        return;
    }

    if (auto* s = dynamic_cast<FunctionDef*>(node)) {
        auto* ctx = findCtxFor(g.ctx, s);
        if (!ctx) err("内部错误：找不到函数上下文", s->line);
        // 默认值在定义处求值
        auto* args = dynamic_cast<arguments*>(s->args);
        uint16_t nDefaults = 0;
        if (args) {
            for (auto* d : args->defaults) { genExpr(d, g, true); nDefaults++; }
        }
        // MAKE_FUNCTION（含闭包自由变量）
        auto& fnScope = *ctx->scope;
        emit(g, OP_MAKE_FUNCTION);
        emitU32(g, ctx->irIdx);
        emitU16(g, nDefaults);
        emitU16(g, (uint16_t)fnScope.freevars.size());
        for (auto& fv : fnScope.freevars) emitU32(g, prog.addName(fv));
        emitStoreName(g, s->name, s->line);
        // 普通装饰器仍按逆序运行时应用；属性元表登记到最终函数对象
        std::vector<AST*> normal;
        for (auto* d : s->decorator_list) {
            std::string nm; AST* ve = nullptr;
            if (!isMetadataAttr(d, nm, ve)) normal.push_back(d);
        }
        for (auto it = normal.rbegin(); it != normal.rend(); ++it) {
            genExpr(*it, g, true);            // 装饰器函数（callable 在栈底）
            emitLoadName(g, s->name, s->line); // 被装饰的函数（参数）
            emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);
            emitStoreName(g, s->name, s->line);
        }
        emitAttrMeta(g, s->decorator_list, [&](Gen& gg) {
            emitLoadName(gg, s->name, s->line);
        }, 0);
        return;
    }

    if (auto* s = dynamic_cast<ClassDef*>(node)) {
        auto* ctx = findCtxFor(g.ctx, s);
        if (!ctx) err("内部错误：找不到类上下文", s->line);
        // implements：编译期检查接口方法在类中存在（桥方法：同名即可）
        for (auto& iface : s->implements) {
            auto it = interfaceMethods.find(iface);
            if (it == interfaceMethods.end()) {
                // 内置类型类协议（Functor/Applicative/Monad）：运行时按 isinstance 校验
                if (iface == "Functor" || iface == "Applicative" || iface == "Monad") continue;
                err(strfmt("未找到接口 '", iface, "'（需先定义 interface ", iface, "）"), s->line);
            }
            for (auto& m : it->second) {
                bool found = false;
                for (auto* stmt : s->body) {
                    if (auto* mfd = dynamic_cast<FunctionDef*>(stmt)) {
                        if (mfd->name == m) { found = true; break; }
                    }
                }
                // by 委托：缺失方法运行时转发到委托对象，视为已实现
                if (!found && s->delegateBy) found = true;
                if (!found)
                    err(strfmt("类 ", s->name, " 未实现接口 ", iface, " 的方法 '", m, "'"), s->line);
            }
        }
        for (auto* b : s->bases) genExpr(b, g, true);
        emit(g, OP_MAKE_CLASS);
        emitU32(g, ctx->classIdx);
        emitU16(g, (uint16_t)s->bases.size());
        emitU16(g, (uint16_t)ctx->scope->freevars.size());
        for (auto& fv : ctx->scope->freevars) emitU32(g, prog.addName(fv));
        emitStoreName(g, s->name, s->line);
        std::vector<AST*> normal;
        for (auto* d : s->decorator_list) {
            std::string nm; AST* ve = nullptr;
            if (!isMetadataAttr(d, nm, ve)) normal.push_back(d);
        }
        for (auto it = normal.rbegin(); it != normal.rend(); ++it) {
            genExpr(*it, g, true);            // 装饰器函数（callable 在栈底）
            emitLoadName(g, s->name, s->line); // 被装饰的函数（参数）
            emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);
            emitStoreName(g, s->name, s->line);
        }
        emitAttrMeta(g, s->decorator_list, [&](Gen& gg) {
            emitLoadName(gg, s->name, s->line);
        }, 0);
        return;
    }

    if (auto* s = dynamic_cast<ExtendDef*>(node)) {
        auto* ctx = findCtxFor(g.ctx, s);
        if (!ctx) err("内部错误：找不到 extend 上下文", s->line);
        auto& fnScope = *ctx->scope;
        emit(g, OP_MAKE_FUNCTION);
        emitU32(g, ctx->irIdx);
        emitU16(g, 0);
        emitU16(g, (uint16_t)fnScope.freevars.size());
        for (auto& fv : fnScope.freevars) emitU32(g, prog.addName(fv));
        emit(g, OP_CALL); emitU16(g, 0); emitU16(g, 0);
        emit(g, OP_POP);
        return;
    }

    if (auto* s = dynamic_cast<InterfaceDef*>(node)) {
        auto* ctx = findCtxFor(g.ctx, s);
        if (!ctx) err("内部错误：找不到接口上下文", s->line);
        emit(g, OP_MAKE_INTERFACE);
        emitU32(g, ctx->classIdx);
        emitU16(g, (uint16_t)ctx->scope->freevars.size());
        for (auto& fv : ctx->scope->freevars) emitU32(g, prog.addName(fv));
        emitStoreName(g, s->name, s->line);
        return;
    }

    if (auto* s = dynamic_cast<EnumDef*>(node)) {
        auto* ctx = findCtxFor(g.ctx, s);
        if (!ctx) err("内部错误：找不到枚举上下文", s->line);
        emit(g, OP_MAKE_CLASS);
        emitU32(g, ctx->classIdx);
        emitU16(g, 0);
        emitU16(g, (uint16_t)ctx->scope->freevars.size());
        for (auto& fv : ctx->scope->freevars) emitU32(g, prog.addName(fv));
        emitStoreName(g, s->name, s->line);
        return;
    }

    // ==================== 新特性语句 ====================
    if (auto* s = dynamic_cast<Go*>(node)) {
        // go f(args)：求值 func+args 后由 OP_GO 在新线程执行
        auto* call = dynamic_cast<Call*>(s->call);
        if (!call) err("go 需要调用表达式", s->line);
        bool isMethod = dynamic_cast<Attribute*>(call->func) != nullptr;
        if (isMethod) {
            auto* attr = dynamic_cast<Attribute*>(call->func);
            genExpr(attr->value, g, true);
            emit(g, OP_LOAD_METHOD); emitU32(g, prog.addName(attr->attr));
        } else {
            genExpr(call->func, g, true);
        }
        for (auto* a : call->args) genExpr(a, g, true);
        for (auto* k : call->kw_values) genExpr(k, g, true);
        emit(g, OP_GO);
        emitU8(g, isMethod ? 1 : 0);
        emitU16(g, (uint16_t)call->args.size());
        emitU16(g, (uint16_t)call->kw_names.size());
        for (auto& k : call->kw_names) emitU32(g, prog.addName(k));
        emit(g, OP_POP);   // 语句位置：OP_GO 压入的 Task 句柄未使用，丢弃（任务仍后台运行）
        return;
    }

    if (auto* s = dynamic_cast<Defer*>(node)) {
        // defer call：func+args 求值后压入帧 defer 列表
        auto* call = dynamic_cast<Call*>(s->value);
        if (!call) err("defer 需要调用表达式", s->line);
        bool isMethod = dynamic_cast<Attribute*>(call->func) != nullptr;
        if (isMethod) {
            auto* attr = dynamic_cast<Attribute*>(call->func);
            genExpr(attr->value, g, true);
            emit(g, OP_LOAD_METHOD); emitU32(g, prog.addName(attr->attr));
        } else {
            genExpr(call->func, g, true);
        }
        for (auto* a : call->args) genExpr(a, g, true);
        for (auto* k : call->kw_values) genExpr(k, g, true);
        emit(g, OP_DEFER);
        emitU8(g, isMethod ? 1 : 0);
        emitU16(g, (uint16_t)call->args.size());
        emitU16(g, (uint16_t)call->kw_names.size());
        for (auto& k : call->kw_names) emitU32(g, prog.addName(k));
        return;
    }

    if (auto* s = dynamic_cast<ChanSend*>(node)) {
        genExpr(s->chan, g, true);
        genExpr(s->value, g, true);
        emit(g, OP_CHAN_SEND);
        return;
    }

    if (auto* s = dynamic_cast<Select*>(node)) {
        // select：循环尝试各 case（非阻塞）；全部未就绪时**真正阻塞**等待
        // 通道活动（__chan_seq / __chan_wait），不再 1ms 轮询。
        // default 分支存在时整个 select 不阻塞（立即执行 default）。
        bool hasDefault = false;
        for (auto* cs : s->cases) {
            auto* sc = dynamic_cast<SelectCase*>(cs);
            if (sc && sc->isDefault) { hasDefault = true; break; }
        }
        // 无 default：循环入口先采样「通道代数」，再逐个尝试 case。
        // 采样必须在尝试之前，否则变化落在"尝试后、等待前"就会丢唤醒。
        int snapSlot = -1;
        size_t loopStart = g.code.size();
        if (!hasDefault) {
            snapSlot = g.scope->allocSlot();
            emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("__chan_seq"));
            emit(g, OP_CALL); emitU16(g, 0); emitU16(g, 0);
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)snapSlot);
        }
        std::vector<size_t> endJumps;
        for (auto* cs : s->cases) {
            auto* sc = dynamic_cast<SelectCase*>(cs);
            if (!sc) continue;
            if (sc->isDefault) {
                for (auto* b : sc->body) genStmt(b, g);
                endJumps.push_back(emitJump(g, OP_JUMP));
                continue;
            }
            if (sc->isRecv) {
                // case [target :=] <-ch:
                genExpr(sc->chan, g, true);
                emit(g, OP_CHAN_TRY_RECV);   // → [value, ok]
                size_t fail = emitJump(g, OP_JUMP_IF_FALSE);
                if (sc->target) bindTargetStore(sc->target, g);
                else emit(g, OP_POP);
                for (auto* b : sc->body) genStmt(b, g);
                endJumps.push_back(emitJump(g, OP_JUMP));
                patchTo(g, fail, g.code.size());
            } else {
                // case ch <- v:
                genExpr(sc->chan, g, true);
                genExpr(sc->value, g, true);
                emit(g, OP_CHAN_TRY_SEND);   // → [ok]
                size_t fail = emitJump(g, OP_JUMP_IF_FALSE);
                for (auto* b : sc->body) genStmt(b, g);
                endJumps.push_back(emitJump(g, OP_JUMP));
                patchTo(g, fail, g.code.size());
            }
        }
        if (!hasDefault) {
            // 全部未就绪：等「通道代数」变化后重试（对端收发/关闭即唤醒）
            emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("__chan_wait"));
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)snapSlot);
            emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);
            emit(g, OP_POP);
            // 必须走 patchTo：它按 "operandPos+4" 为基准算相对偏移。
            // 手算 loopStart - code.size() 少 3 字节，落点会偏到首条指令中间，
            // 第一次重试就执行错位字节（未定义行为）。
            size_t backJmp = emitJump(g, OP_JUMP);
            patchTo(g, backJmp, loopStart);
        }
        size_t end = g.code.size();
        for (auto e : endJumps) patchTo(g, e, end);
        return;
    }

    if (auto* s = dynamic_cast<Switch*>(node)) {
        // switch：subject 存隐藏 slot；逐 case 匹配链（default 最后）
        int subjSlot = g.scope->allocSlot();
        genExpr(s->subject, g, true);
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)subjSlot);
        LoopCtx lc;   // switch 支持 break / 带标签 break
        lc.label = g.pendingLabel;
        g.pendingLabel.clear();
        g.loops.push_back(&lc);
        std::vector<size_t> endJumps;
        // 收集 default（放最后执行）
        SwitchCase* defaultCase = nullptr;
        for (auto* cs : s->cases) {
            auto* sc = dynamic_cast<SwitchCase*>(cs);
            if (sc && sc->isDefault) defaultCase = sc;
        }
        for (auto* cs : s->cases) {
            auto* sc = dynamic_cast<SwitchCase*>(cs);
            if (!sc || sc->isDefault) continue;
            // 任一 test 匹配 → 进入 body；全不匹配 → 下一 case
            std::vector<size_t> matchJumps;
            for (auto* t : sc->tests) {
                emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)subjSlot);
                genExpr(t, g, true);
                emit(g, OP_COMPARE_EQ);
                matchJumps.push_back(emitJump(g, OP_JUMP_IF_TRUE));
            }
            // 未匹配：跳到 case末尾（body 之前是匹配落点——结构：匹配跳转指向 body 起始）
            // 正确结构：
            //   [tests...] JUMP_IF_TRUE bodyStart ×n
            //   JUMP nextCase
            //   bodyStart: [body] JUMP end
            //   nextCase:
            // 实现：先发射跳转占位，bodyStart=当前位置（但未匹配路径需跳过 body）
            size_t skipJmp = emitJump(g, OP_JUMP);   // 未匹配 → nextCase（先占位）
            size_t bodyStart = g.code.size();
            for (auto f : matchJumps) patchTo(g, f, bodyStart);
            for (auto* b : sc->body) genStmt(b, g);
            endJumps.push_back(emitJump(g, OP_JUMP));
            patchTo(g, skipJmp, g.code.size());      // 未匹配 → 下一 case
        }
        if (defaultCase) {
            for (auto* b : defaultCase->body) genStmt(b, g);
            endJumps.push_back(emitJump(g, OP_JUMP));
        }
        size_t end = g.code.size();
        for (auto e : endJumps) patchTo(g, e, end);
        for (auto b : lc.breakJumps) patchTo(g, b, end);
        g.loops.pop_back();
        // switch 里的 continue 作用于外层循环：把收集到的 continueJumps
        // 转交给外层（此前从不回填 → continue 变成 no-op，循环体继续往下走）。
        if (!lc.continueJumps.empty()) {
            if (g.loops.empty())
                for (auto j : lc.continueJumps) patchTo(g, j, end);   // 没有外层循环：等同 break
            else
                for (auto j : lc.continueJumps)
                    g.loops.back()->continueJumps.push_back(j);
        }
        return;
    }

    if (auto* s = dynamic_cast<TypeAlias*>(node)) {
        // 类型别名：注册到编译器别名表（编译期展开）
        typeAliases[s->name] = s->type;
        // 同时产生运行时名字：让 `type X = int` 后的 X 可像类型对象一样使用
        // （X(v) 转换、isinstance(x, X)、作为值传递）。对简单类型名直接绑定
        // 对应的内建/自定义类对象；复杂类型（泛型/联合/映射等）退化为类型名
        // 字符串，保证有运行时名字、不抛 NameError。
        {
            AST* ty = s->type;
            std::string bindName;
            bool simple = false;
            if (auto* tn = dynamic_cast<TypeName*>(ty)) {
                if (tn->typeArgs.empty()) { bindName = tn->name; simple = true; }
            } else if (auto* nm = dynamic_cast<Name*>(ty)) {
                bindName = nm->id; simple = true;
            } else if (auto* at = dynamic_cast<Attribute*>(ty)) {
                // 形如 module.Type：加载属性作为运行时值
                genExpr(at, g, true);
                emitStoreName(g, s->name, s->line);
                return;
            }
            // 伪类型（any / unknown / void / never / number / string / boolean /
            // function / array 等）没有对应运行时类对象，直接绑定类型描述串；
            // 否则 `type A = unknown` 会在运行时抛 NameError: 名 'unknown' 未定义。
            bool pseudoType = false;
            if (simple) {
                static const char* kPseudo[] = {
                    "any", "unknown", "void", "never", "undefined",
                    "number", "string", "boolean", "function", "array",
                };
                for (auto* kn : kPseudo)
                    if (bindName == kn) { pseudoType = true; break; }
            }
            if (simple && !pseudoType) {
                emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName(bindName));
            } else {
                emitConst(g, typeReprStr(ty, &typeAliases));
            }
            emitStoreName(g, s->name, s->line);
        }
        return;
    }
    if (auto* s = dynamic_cast<ConceptDef*>(node)) {
        // 概念：记录方法名（反射/约束元数据）→ 存入 IR 常量供运行时
        std::string methods;
        for (auto* m : s->body) {
            if (auto* fd = dynamic_cast<FunctionDef*>(m)) {
                if (!methods.empty()) methods += ",";
                methods += fd->name;
            }
        }
        conceptRegistry[s->name] = methods;
        prog.concepts.push_back({s->name, methods});
        // 运行时把概念类型对象绑定到当前模块的命名空间（供 dir(mod) /
        // getattr(mod, "Cls") 与 from mod import Cls 使用）。
        emit(g, OP_MAKE_CONCEPT);
        emitU32(g, prog.addName(s->name));
        emitU32(g, addStrConst(methods));
        emitStoreName(g, s->name, s->line);
        return;
    }
    if (auto* s = dynamic_cast<ConstexprDecl*>(node)) {
        if (s->isFunction) {
            // constexpr def：记录（调用时常量折叠）
            if (auto* fd = dynamic_cast<FunctionDef*>(s->value)) {
                constexprFuncs[s->name] = fd;
                // 同时按普通函数定义处理
                genStmt(s->value, g);
            }
            return;
        }
        // constexpr v = expr：必须编译期可求值
        FieldValue fv;
        if (!constFoldExpr(s->value, fv))
            err(strfmt("constexpr '", s->name, "' 必须是编译期常量表达式"), s->line);
        emitConst(g, fv);
        emitStoreName(g, s->name, s->line);
        return;
    }

    if (auto* s = dynamic_cast<XenCmdStmt*>(node)) {
        // xen_cmd 只能出现在模块顶层：它要往全局注册表里写一条指令
        if (!g.ctx->isModule)
            err("xen_cmd 只能在模块顶层使用", s->line);
        auto* fd = dynamic_cast<FunctionDef*>(s->handler);
        if (!fd) err("内部错误：xen_cmd 缺少指令体", s->line);
        auto* ctx = findCtxFor(g.ctx, fd);
        if (!ctx) err("内部错误：找不到 xen_cmd 指令体上下文", s->line);
        // 调用约定 [func, pos...]：先压可调用对象与常量参数，最后压指令体函数对象
        emitLoadName(g, "__xen_cmd_register", s->line);
        emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(s->name));
        emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(s->help));
        emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(curFile));
        emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(fd->name));
        // 指令体函数对象（闭包自由变量处理同普通 def）
        auto& fnScope = *ctx->scope;
        emit(g, OP_MAKE_FUNCTION);
        emitU32(g, ctx->irIdx);
        emitU16(g, 0);   // nDefaults = 0
        emitU16(g, (uint16_t)fnScope.freevars.size());
        for (auto& fv : fnScope.freevars) emitU32(g, prog.addName(fv));
        emit(g, OP_CALL); emitU16(g, 5); emitU16(g, 0);
        emit(g, OP_POP);   // 语句位置：注册结果不用
        return;
    }

    if (auto* s = dynamic_cast<Labeled*>(node)) {
        // 标签附着循环：编译循环前设置 pendingLabel
        std::string saved = g.pendingLabel;
        g.pendingLabel = s->label;
        if (!s->stmts.empty()) {
            // 缩进块：整块编译（标签给块内第一条循环用，其余语句照常执行）
            for (auto* st : s->stmts) genStmt(st, g);
        } else if (s->body) {
            genStmt(s->body, g);
        }
        g.pendingLabel = saved;
        return;
    }

    err(strfmt("未实现的语句: ", node->clsName()), node->line);
}

// 查找节点对应的 FnCtx
Compiler::FnCtx* Compiler::findCtxFor(FnCtx* from, AST* node) {
    for (FnCtx* c = from; c; c = c->parent)
        for (auto* ch : c->children)
            if (ch->node == node) return ch;
    std::function<FnCtx*(FnCtx*)> dfs = [&](FnCtx* c) -> FnCtx* {
        if (c->node == node) return c;
        for (auto* ch : c->children) {
            auto* r = dfs(ch);
            if (r) return r;
        }
        return nullptr;
    };
    return dfs(from);
}

// ---------------------------------------------------------------- 类型注解字符串化
// aliases 非空时，把 `type X = T` 定义的别名在编译期展开为 T 的字符串表示；
// seen 记录已展开的别名，防止 type A = B / type B = A 循环展开。
static std::string typeReprStrImpl(AST* n,
                                   const std::unordered_map<std::string, AST*>* aliases,
                                   std::unordered_set<std::string> seen) {
    if (!n) return "";
    auto expandAlias = [&](const std::string& name, std::string& out) -> bool {
        if (!aliases) return false;
        auto it = aliases->find(name);
        if (it == aliases->end() || seen.count(name)) return false;
        auto nextSeen = seen;
        nextSeen.insert(name);
        out = typeReprStrImpl(it->second, aliases, nextSeen);
        return true;
    };
    // ---- 新类型节点 ----
    if (auto* tn = dynamic_cast<TypeName*>(n)) {
        std::string expanded;
        if (tn->typeArgs.empty() && expandAlias(tn->name, expanded)) return expanded;
        std::string s = tn->name;
        if (!tn->typeArgs.empty()) {
            s += "<";
            for (size_t i = 0; i < tn->typeArgs.size(); i++) {
                if (i) s += ", ";
                s += typeReprStrImpl(tn->typeArgs[i], aliases, seen);
            }
            s += ">";
        }
        return s;
    }
    if (auto* tl = dynamic_cast<TypeLiteral*>(n)) {
        if (auto* p = std::get_if<std::string>(&tl->value)) return *p;
        if (auto* p = std::get_if<int64_t>(&tl->value)) return std::to_string(*p);
        if (auto* p = std::get_if<double>(&tl->value)) {
            std::ostringstream os; os << *p; return os.str();
        }
        if (auto* p = std::get_if<bool>(&tl->value)) return *p ? "true" : "false";
        return "null";
    }
    if (auto* to = dynamic_cast<TypeOptional*>(n))
        return typeReprStrImpl(to->inner, aliases, seen) + "?";
    if (auto* tf = dynamic_cast<TypeFunc*>(n)) {
        std::string s = "(";
        for (size_t i = 0; i < tf->params.size(); i++) {
            if (i) s += ", ";
            s += typeReprStrImpl(tf->params[i], aliases, seen);
        }
        s += ") -> ";
        std::string rs = typeReprStrImpl(tf->ret, aliases, seen);
        // 返回联合类型包括号，避免在 satisfies/instanceof 联合拆分时被外层 '|' 切走
        if (dynamic_cast<TypeUnion*>(tf->ret)) s += "(" + rs + ")";
        else s += rs;
        if (tf->receiver)
            s = typeReprStrImpl(tf->receiver, aliases, seen) + "." + s;
        return s;
    }
    if (auto* tu = dynamic_cast<TypeUnion*>(n)) {
        std::string s;
        for (size_t i = 0; i < tu->types.size(); i++) {
            if (i) s += " | ";
            std::string p = typeReprStrImpl(tu->types[i], aliases, seen);
            if (dynamic_cast<TypeFunc*>(tu->types[i])) p = "(" + p + ")";
            s += p;
        }
        return s;
    }
    if (auto* ti = dynamic_cast<TypeIntersect*>(n)) {
        std::string s;
        for (size_t i = 0; i < ti->types.size(); i++) {
            if (i) s += " & ";
            std::string p = typeReprStrImpl(ti->types[i], aliases, seen);
            if (dynamic_cast<TypeFunc*>(ti->types[i])) p = "(" + p + ")";
            s += p;
        }
        return s;
    }
    if (auto* tk = dynamic_cast<TypeKeyof*>(n))
        return "keyof " + typeReprStrImpl(tk->inner, aliases, seen);
    if (auto* tq = dynamic_cast<TypeQuery*>(n)) {
        return "typeof " + (tq->expr ? tq->expr->repr() : std::string("?"));
    }
    if (auto* tc = dynamic_cast<TypeConditional*>(n)) {
        // 编译期简化：无法判定时返回 then 分支（宽松）
        return typeReprStrImpl(tc->thenType, aliases, seen);
    }
    if (auto* tm = dynamic_cast<TypeMapped*>(n)) {
        return "{[" + tm->keyVar + " in " + typeReprStrImpl(tm->sourceType, aliases, seen) + "]: " +
               typeReprStrImpl(tm->valueType, aliases, seen) + "}";
    }
    if (auto* ti2 = dynamic_cast<TypeInfer*>(n)) return "infer " + ti2->name;
    if (auto* tt = dynamic_cast<TypeTemplate*>(n)) {
        std::string s = "`";
        for (size_t i = 0; i < tt->literals.size(); i++) {
            s += tt->literals[i];
            if (i < tt->types.size()) s += "${" + typeReprStrImpl(tt->types[i], aliases, seen) + "}";
        }
        return s + "`";
    }
    if (auto* ct = dynamic_cast<ChanType*>(n))
        return "chan " + typeReprStrImpl(ct->elem, aliases, seen);
    if (auto* nm = dynamic_cast<Name*>(n)) {
        std::string expanded;
        if (expandAlias(nm->id, expanded)) return expanded;
        return nm->id;
    }
    if (auto* at = dynamic_cast<Attribute*>(n))
        return typeReprStrImpl(at->value, aliases, seen) + "." + at->attr;
    if (auto* c = dynamic_cast<Constant*>(n)) {
        if (auto* p = std::get_if<std::string>(&c->value)) return *p;
        if (auto* p = std::get_if<int64_t>(&c->value)) return std::to_string(*p);
        if (auto* p = std::get_if<double>(&c->value)) {
            std::ostringstream os; os << *p; return os.str();
        }
        if (auto* p = std::get_if<bool>(&c->value)) return *p ? "True" : "False";
        return "None";
    }
    if (auto* sb = dynamic_cast<Subscript*>(n)) {
        std::string base = typeReprStrImpl(sb->value, aliases, seen);
        if (auto* t = dynamic_cast<Tuple*>(sb->index)) {
            std::string inner;
            for (size_t i = 0; i < t->elts.size(); i++) {
                if (i) inner += ", ";
                inner += typeReprStrImpl(t->elts[i], aliases, seen);
            }
            return base + "[" + inner + "]";
        }
        return base + "[" + typeReprStrImpl(sb->index, aliases, seen) + "]";
    }
    if (auto* t = dynamic_cast<Tuple*>(n)) {
        std::string s;
        for (size_t i = 0; i < t->elts.size(); i++) {
            if (i) s += ", ";
            s += typeReprStrImpl(t->elts[i], aliases, seen);
        }
        return "(" + s + (t->elts.size() == 1 ? "," : "") + ")";
    }
    return n->repr();
}

std::string typeReprStr(AST* n,
                        const std::unordered_map<std::string, AST*>* aliases,
                        std::unordered_set<std::string>* seen) {
    return typeReprStrImpl(n, aliases, seen ? *seen : std::unordered_set<std::string>{});
}

// 下标/切片值生成
void Compiler::genIndexValue(AST* index, Gen& g) {
    if (auto* sl = dynamic_cast<Slice*>(index)) {
        uint8_t flags = 0;
        if (sl->lower) flags |= 1;
        if (sl->upper) flags |= 2;
        if (sl->step) flags |= 4;
        if (sl->lower) genExpr(sl->lower, g, true);
        else { IRConst nc; nc.type = KC_NONE; emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc)); }
        if (sl->upper) genExpr(sl->upper, g, true);
        else { IRConst nc; nc.type = KC_NONE; emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc)); }
        if (sl->step) genExpr(sl->step, g, true);
        else { IRConst nc; nc.type = KC_NONE; emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc)); }
        emit(g, OP_BUILD_SLICE); emitU8(g, flags);
        return;
    }
    genExpr(index, g, true);
}

// ---------------------------------------------------------------- 表达式生成
// 可选链（?. / ?[ / ?(）：链中一旦出现 optional 标记，之后任一步取值为 None
// 就短路，整条表达式返回 None（后续步骤与参数表达式都不再求值）。
void Compiler::genOptionalChain(ast::AST* node, Gen& g, bool needValue) {
    std::vector<AST*> ops;
    AST* base = node;
    while (base) {
        if (auto* at = dynamic_cast<Attribute*>(base)) { ops.push_back(base); base = at->value; }
        else if (auto* sb = dynamic_cast<Subscript*>(base)) { ops.push_back(base); base = sb->value; }
        else if (auto* c = dynamic_cast<Call*>(base)) { ops.push_back(base); base = c->func; }
        else break;
    }
    std::reverse(ops.begin(), ops.end());
    int slot = g.scope->allocSlot();
    genExpr(base, g, true);
    emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
    std::vector<size_t> noneJumps;
    bool optSeen = false;
    auto emitNoneConst = [&]() {
        IRConst nc; nc.type = KC_NONE;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
    };
    for (AST* op : ops) {
        bool isOpt = false;
        if (auto* at = dynamic_cast<Attribute*>(op)) isOpt = at->optional;
        else if (auto* sb = dynamic_cast<Subscript*>(op)) isOpt = sb->optional;
        else if (auto* c = dynamic_cast<Call*>(op)) isOpt = c->optional;
        if (isOpt) optSeen = true;
        if (optSeen) {
            // 当前槽值为 None → 跳到末尾返回 None
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
            emitNoneConst();
            emit(g, OP_COMPARE_IS);
            noneJumps.push_back(emitJump(g, OP_JUMP_IF_TRUE));
        }
        if (auto* at = dynamic_cast<Attribute*>(op)) {
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
            emit(g, OP_LOAD_ATTR); emitU32(g, prog.addName(at->attr));
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
        } else if (auto* sb = dynamic_cast<Subscript*>(op)) {
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
            genIndexValue(sb->index, g);
            emit(g, OP_LOAD_INDEX);
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
        } else if (auto* c = dynamic_cast<Call*>(op)) {
            bool expand = c->expandLast && !c->args.empty();
            size_t nFixed = expand ? c->args.size() - 1 : c->args.size();
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
            for (size_t i = 0; i < nFixed; i++) genExpr(c->args[i], g, true);
            if (expand) genExpr(c->args.back(), g, true);
            for (auto* k : c->kw_values) genExpr(k, g, true);
            if (expand) emit(g, OP_CALL_EXPAND); else emit(g, OP_CALL);
            emitU16(g, (uint16_t)nFixed);
            emitU16(g, (uint16_t)c->kw_names.size());
            for (auto& k : c->kw_names) emitU32(g, prog.addName(k));
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
        }
    }
    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
    size_t endJmp = emitJump(g, OP_JUMP);
    size_t noneLabel = g.code.size();
    for (auto j : noneJumps) patchTo(g, j, noneLabel);
    emitNoneConst();
    size_t end = g.code.size();
    patchTo(g, endJmp, end);
    if (!needValue) emit(g, OP_POP);
}

void Compiler::genExpr(AST* node, Gen& g, bool needValue) {
    if (!node) return;
    markPos(g, node);
    // 常量折叠
    FieldValue folded;
    if (constFoldExpr(node, folded)) {
        if (needValue) emitConst(g, folded);
        return;
    }

    // 自增/自减：++x / --x / x++ / x--
    // 栈上先保留返回值（后缀=旧值，前缀=新值），再由 bindTargetStore 写回新值。
    if (auto* id = dynamic_cast<IncDec*>(node)) {
        AST* t = id->target;
        if (auto* nm = dynamic_cast<Name*>(t)) {
            emitLoadName(g, nm->id, nm->line);
        } else if (auto* at = dynamic_cast<Attribute*>(t)) {
            genExpr(at->value, g, true);
            emit(g, OP_LOAD_ATTR); emitU32(g, prog.addName(at->attr));
        } else if (auto* sb = dynamic_cast<Subscript*>(t)) {
            genExpr(sb->value, g, true);
            genIndexValue(sb->index, g);
            emit(g, OP_LOAD_INDEX);
        } else {
            err(strfmt("无效的 ++/-- 目标: ", t->clsName()), id->line);
        }
        if (!id->prefix) emit(g, OP_DUP);
        IRConst one; one.type = KC_INT; one.i = 1;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(one));
        emit(g, id->inc ? (uint8_t)OP_BINARY_ADD : (uint8_t)OP_BINARY_SUB);
        if (id->prefix) emit(g, OP_DUP);
        bindTargetStore(t, g);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    // 空值合并 ??：左值非 None 时保留左值，否则求右值（短路）
    if (auto* co = dynamic_cast<Coalesce*>(node)) {
        genExpr(co->left, g, true);
        emit(g, OP_DUP);
        { IRConst nc; nc.type = KC_NONE; emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc)); }
        emit(g, OP_COMPARE_IS);
        size_t keep = emitJump(g, OP_JUMP_IF_FALSE);
        emit(g, OP_POP);
        genExpr(co->right, g, true);
        size_t end = g.code.size();
        patchTo(g, keep, end);
        if (!needValue) emit(g, OP_POP);
        return;
    }
    // 可选链：postfix 链上带 ?. / ?[ / ?( 标记 → 走短路生成
    if (dynamic_cast<Attribute*>(node) || dynamic_cast<Subscript*>(node) ||
        dynamic_cast<Call*>(node)) {
        bool hasOpt = false;
        for (AST* cur = node; cur;) {
            if (auto* at = dynamic_cast<Attribute*>(cur)) {
                if (at->optional) { hasOpt = true; break; }
                cur = at->value;
            } else if (auto* sb = dynamic_cast<Subscript*>(cur)) {
                if (sb->optional) { hasOpt = true; break; }
                cur = sb->value;
            } else if (auto* c = dynamic_cast<Call*>(cur)) {
                if (c->optional) { hasOpt = true; break; }
                cur = c->func;
            } else break;
        }
        if (hasOpt) { genOptionalChain(node, g, needValue); return; }
    }

    if (auto* c = dynamic_cast<Constant*>(node)) {
        if (needValue) emitConst(g, c->value);
        return;
    }
    if (auto* nm = dynamic_cast<Name*>(node)) {
        // 语句位置也要真正求值一次：未定义名字应抛 NameError（与 Python 一致）
        emitLoadName(g, nm->id, nm->line);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* b = dynamic_cast<BinOp*>(node)) {
        // 二元运算可能抛异常（除零、类型不匹配…）：语句位置也必须真正求值
        genExpr(b->left, g, true);
        genExpr(b->right, g, true);
        uint8_t op;
        switch ((int64_t)b->op) {
            case Add: op = OP_BINARY_ADD; break;
            case Sub: op = OP_BINARY_SUB; break;
            case Mult: op = OP_BINARY_MUL; break;
            case Div: op = OP_BINARY_DIV; break;
            case FloorDiv: op = OP_BINARY_FLOORDIV; break;
            case Mod: op = OP_BINARY_MOD; break;
            case Pow: op = OP_BINARY_POW; break;
            case LShift: op = OP_BINARY_LSHIFT; break;
            case RShift: op = OP_BINARY_RSHIFT; break;
            case BitOr: op = OP_BINARY_BOR; break;
            case BitXor: op = OP_BINARY_BXOR; break;
            case BitAnd: op = OP_BINARY_BAND; break;
            default: err("无效的二元运算符", b->line);
        }
        emit(g, op);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* u = dynamic_cast<UnaryOp*>(node)) {
        genExpr(u->operand, g, true);
        uint8_t op;
        switch ((int64_t)u->op) {
            case USub: op = OP_UNARY_NEG; break;
            case UAdd: op = OP_UNARY_POS; break;
            case Not: op = OP_UNARY_NOT; break;
            case Invert: op = OP_UNARY_INVERT; break;
            default: err("无效的一元运算符", u->line);
        }
        emit(g, op);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* bo = dynamic_cast<BoolOp*>(node)) {
        // 短路：and → JUMP_IF_FALSE(_OR_POP)，or → JUMP_IF_TRUE(_OR_POP)
        uint8_t jmpOp = (bo->op == And) ? (needValue ? OP_JUMP_IF_FALSE_OR_POP : OP_JUMP_IF_FALSE)
                                        : (needValue ? OP_JUMP_IF_TRUE_OR_POP : OP_JUMP_IF_TRUE);
        std::vector<size_t> jumps;
        for (size_t i = 0; i < bo->values.size(); i++) {
            genExpr(bo->values[i], g, true);
            if (i + 1 < bo->values.size()) jumps.push_back(emitJump(g, jmpOp));
        }
        if (!needValue) emit(g, OP_POP);
        size_t end = g.code.size();
        for (auto j : jumps) patchTo(g, j, end);
        return;
    }

    if (auto* bie = dynamic_cast<BlockIfExp*>(node)) {
        // 块 if 表达式：值为所选分支最后一个表达式语句
        int slot = g.scope->allocSlot();
        std::vector<size_t> endJumps;
        for (auto* an : bie->arms) {
            auto* arm = dynamic_cast<BlockIfArm*>(an);
            if (!arm) err("无效的块 if 分支", bie->line);
            genExpr(arm->test, g, true);
            size_t jNext = emitJump(g, OP_JUMP_IF_FALSE);
            genBodyCapture(arm->body, slot, g);
            endJumps.push_back(emitJump(g, OP_JUMP));
            patchTo(g, jNext, g.code.size());
        }
        genBodyCapture(bie->orelse, slot, g);
        size_t end = g.code.size();
        for (auto j : endJumps) patchTo(g, j, end);
        if (needValue) { emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot); }
        else emit(g, OP_POP);
        return;
    }

    if (auto* me = dynamic_cast<MatchExp*>(node)) {
        // 块 when/match 表达式：值为匹配分支最后一个表达式语句；未匹配为 None
        int slot = g.scope->allocSlot();
        int subjSlot = g.scope->allocSlot();
        genExpr(me->subject, g, true);
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)subjSlot);
        auto loader = [this, subjSlot](Gen& gg) {
            emit(gg, OP_LOAD_LOCAL); emitU16(gg, (uint16_t)subjSlot);
        };
        std::vector<size_t> endJumps;
        for (auto* cs : me->cases) {
            auto* cse = dynamic_cast<MatchCase*>(cs);
            if (!cse) continue;
            std::vector<size_t> fails;
            genPatternTest(cse->pattern, g, fails, loader);
            genPatternBind(cse->pattern, g, loader);
            if (cse->guard) {
                genExpr(cse->guard, g, true);
                fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
            }
            genBodyCapture(cse->body, slot, g);
            endJumps.push_back(emitJump(g, OP_JUMP));
            size_t nextCase = g.code.size();
            for (auto f : fails) patchTo(g, f, nextCase);
        }
        {
            IRConst nc; nc.type = KC_NONE;
            emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
        }
        size_t end = g.code.size();
        for (auto e : endJumps) patchTo(g, e, end);
        if (needValue) { emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot); }
        else emit(g, OP_POP);
        return;
    }

    if (auto* te = dynamic_cast<TryExp*>(node)) {
        // 块 try 表达式：值为正常路径或命中的 except 分支最后一个表达式语句
        int slot = g.scope->allocSlot();
        genTry(node, g, slot);
        if (needValue) { emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot); }
        else emit(g, OP_POP);
        return;
    }

    if (auto* ie = dynamic_cast<IfExp*>(node)) {
        // 条件表达式：test 为真取 body，否则取 orelse
        genExpr(ie->test, g, true);
        size_t jElse = emitJump(g, OP_JUMP_IF_FALSE);
        genExpr(ie->body, g, true);
        size_t jEnd = emitJump(g, OP_JUMP);
        size_t elsePos = g.code.size();
        patchTo(g, jElse, elsePos);
        genExpr(ie->orelse, g, true);
        size_t end = g.code.size();
        patchTo(g, jEnd, end);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* cmp = dynamic_cast<Compare*>(node)) {
        auto cmpOpcode = [&](int64_t op) -> uint8_t {
            switch (op) {
                case Eq: return OP_COMPARE_EQ;
                case NotEq: return OP_COMPARE_NE;
                case Lt: return OP_COMPARE_LT;
                case LtE: return OP_COMPARE_LE;
                case Gt: return OP_COMPARE_GT;
                case GtE: return OP_COMPARE_GE;
                case Is: return OP_COMPARE_IS;
                case IsNot: return OP_COMPARE_IS_NOT;
                case In: return OP_COMPARE_IN;
                case NotIn: return OP_COMPARE_NOT_IN;
                default: err("无效的比较运算符", cmp->line);
            }
        };
        if (cmp->ops.size() == 1) {
            genExpr(cmp->left, g, true);
            genExpr(cmp->comparators[0], g, true);
            emit(g, cmpOpcode(cmp->ops[0]));
            if (!needValue) emit(g, OP_POP);
            return;
        }
        // 链式比较 a op1 b op2 c（Python 语义：逐段短路，中间值只求值一次）
        int slotVal = g.scope->allocSlot();
        int slotCmp = g.scope->allocSlot();
        int slotRes = g.scope->allocSlot();
        genExpr(cmp->left, g, true);
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slotVal);
        std::vector<size_t> falseJumps;
        for (size_t i = 0; i < cmp->ops.size(); i++) {
            genExpr(cmp->comparators[i], g, true);
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slotCmp);
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slotVal);
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slotCmp);
            emit(g, cmpOpcode(cmp->ops[i]));
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slotRes);
            if (i + 1 < cmp->ops.size()) {
                // 结果为假 → 短路，栈上保留 false
                emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slotRes);
                falseJumps.push_back(emitJump(g, OP_JUMP_IF_FALSE_OR_POP));
                // 进入下一段：中间值推进
                emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slotCmp);
                emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slotVal);
            }
        }
        emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slotRes);
        size_t jEnd = emitJump(g, OP_JUMP);
        size_t falseLabel = g.code.size();
        for (auto j : falseJumps) patchTo(g, j, falseLabel);
        size_t end = g.code.size();
        patchTo(g, jEnd, end);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* at = dynamic_cast<Attribute*>(node)) {
        genExpr(at->value, g, true);
        emit(g, OP_LOAD_ATTR);
        emitU32(g, prog.addName(at->attr));
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* sb = dynamic_cast<Subscript*>(node)) {
        genExpr(sb->value, g, true);
        genIndexValue(sb->index, g);
        emit(g, OP_LOAD_INDEX);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* call = dynamic_cast<Call*>(node)) {
        // super().method(...) / super.method(...)：编译期改写为 Base.method(self, ...)
        if (auto* attr = dynamic_cast<Attribute*>(call->func)) {
            if (isSuperRef(attr->value)) {
                genSuperCall(call, attr, g, needValue);
                return;
            }
        } else if (auto* cf = dynamic_cast<Name*>(call->func); cf && cf->id == "super") {
            err("super() 必须紧跟成员调用：super().method(...)", call->line);
        }
        // constexpr 函数 + 全常量参数 → 编译期求值
        if (auto* fn = dynamic_cast<Name*>(call->func)) {
            auto it = constexprFuncs.find(fn->id);
            if (it != constexprFuncs.end() && call->kw_names.empty()) {
                std::vector<FieldValue> cargs;
                bool allConst = true;
                for (auto* a : call->args) {
                    FieldValue fv;
                    if (constFoldExpr(a, fv)) cargs.push_back(fv);
                    else { allConst = false; break; }
                }
                if (allConst) {
                    // 函数体应为单 return 表达式
                    auto* fd = it->second;
                    AST* retExpr = nullptr;
                    for (auto* s : fd->body) {
                        if (auto* r = dynamic_cast<Return*>(s)) { retExpr = r->value; break; }
                    }
                    if (retExpr) {
                        FieldValue fv;
                        if (constFoldExprWithArgs(retExpr, cargs, fd, fv)) {
                            if (needValue) emitConst(g, fv);
                            return;
                        }
                    }
                }
            }
        }
        bool isMethod = dynamic_cast<Attribute*>(call->func) != nullptr;
        bool expand = call->expandLast && !call->args.empty();
        size_t nFixed = expand ? call->args.size() - 1 : call->args.size();
        if (isMethod && !expand) {
            auto* attr = dynamic_cast<Attribute*>(call->func);
            genExpr(attr->value, g, true);
            // UFCS 标记：方法槽优先，未命中回退全局同名函数（全程整数 uid / 类型 id）
            emit(g, call->ufcs ? OP_LOAD_METHOD_SOFT : OP_LOAD_METHOD);
            emitU32(g, prog.addName(attr->attr));
        } else if (isMethod) {
            // *展开时用普通属性访问（bound method 自带 self）
            auto* attr = dynamic_cast<Attribute*>(call->func);
            genExpr(attr->value, g, true);
            emit(g, OP_LOAD_ATTR);
            emitU32(g, prog.addName(attr->attr));
            isMethod = false;
        } else {
            genExpr(call->func, g, true);
        }
        for (size_t i = 0; i < nFixed; i++) genExpr(call->args[i], g, true);
        if (expand) genExpr(call->args.back(), g, true);
        for (auto* k : call->kw_values) genExpr(k, g, true);
        if (expand) emit(g, OP_CALL_EXPAND);
        else emit(g, isMethod ? OP_CALL_METHOD : OP_CALL);
        emitU16(g, (uint16_t)nFixed);
        emitU16(g, (uint16_t)call->kw_names.size());
        for (auto& k : call->kw_names) emitU32(g, prog.addName(k));
        if (!needValue) emit(g, OP_POP);
        return;
    }

    if (auto* l = dynamic_cast<List*>(node)) {
        if (!needValue) { for (auto* e : l->elts) genExpr(e, g, false); return; }
        for (auto* e : l->elts) genExpr(e, g, true);
        emit(g, OP_BUILD_LIST); emitU16(g, (uint16_t)l->elts.size());
        return;
    }
    if (auto* t = dynamic_cast<Tuple*>(node)) {
        if (!needValue) { for (auto* e : t->elts) genExpr(e, g, false); return; }
        for (auto* e : t->elts) genExpr(e, g, true);
        emit(g, OP_BUILD_TUPLE); emitU16(g, (uint16_t)t->elts.size());
        return;
    }
    if (auto* st = dynamic_cast<Set*>(node)) {
        if (!needValue) { for (auto* e : st->elts) genExpr(e, g, false); return; }
        for (auto* e : st->elts) genExpr(e, g, true);
        emit(g, OP_BUILD_SET); emitU16(g, (uint16_t)st->elts.size());
        return;
    }
    if (auto* d = dynamic_cast<Dict*>(node)) {
        bool hasSpread = false;
        for (auto* k : d->keys) if (!k) { hasSpread = true; break; }
        if (!needValue) {
            for (size_t i = 0; i < d->keys.size(); i++) {
                if (d->keys[i]) genExpr(d->keys[i], g, false);
                genExpr(d->values[i], g, false);
            }
            return;
        }
        if (!hasSpread) {
            for (size_t i = 0; i < d->keys.size(); i++) {
                genExpr(d->keys[i], g, true);
                genExpr(d->values[i], g, true);
            }
            emit(g, OP_BUILD_DICT); emitU16(g, (uint16_t)d->keys.size());
            return;
        }
        // 含 ** 展开：先建空字典，再逐项写入 / 合并（后者覆盖前者）
        int slot = g.scope->allocSlot();
        emit(g, OP_BUILD_DICT); emitU16(g, 0);
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)slot);
        for (size_t i = 0; i < d->keys.size(); i++) {
            if (d->keys[i]) {
                emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
                genExpr(d->keys[i], g, true);
                genExpr(d->values[i], g, true);
                emit(g, OP_STORE_INDEX);
            } else {
                emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("__dict_merge__"));
                emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
                genExpr(d->values[i], g, true);
                emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
                emit(g, OP_POP);
            }
        }
        emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)slot);
        return;
    }
    if (auto* ol = dynamic_cast<ObjectLit*>(node)) {
        if (!needValue) { for (auto* v : ol->values) genExpr(v, g, false); return; }
        for (auto* v : ol->values) genExpr(v, g, true);
        emit(g, OP_BUILD_OBJECT);
        emitU16(g, (uint16_t)ol->names.size());
        for (auto& n : ol->names) emitU32(g, prog.addName(n));
        return;
    }
    if (auto* gx = dynamic_cast<GenExpr*>(node)) { genGenExpr(gx, g, needValue); return; }
    if (auto* lam = dynamic_cast<Lambda*>(node)) {
        auto* ctx = findCtxFor(g.ctx, lam);
        if (!ctx) err("内部错误：找不到 lambda 上下文", lam->line);
        auto* args = dynamic_cast<arguments*>(lam->args);
        uint16_t nDefaults = 0;
        if (args) for (auto* d : args->defaults) { genExpr(d, g, true); nDefaults++; }
        emit(g, OP_MAKE_FUNCTION);
        emitU32(g, ctx->irIdx);
        emitU16(g, nDefaults);
        emitU16(g, (uint16_t)ctx->scope->freevars.size());
        for (auto& fv : ctx->scope->freevars) emitU32(g, prog.addName(fv));
        if (!needValue) emit(g, OP_POP);
        return;
    }
    if (auto* y = dynamic_cast<Yield*>(node)) {
        if (y->value) genExpr(y->value, g, true);
        else { IRConst nc; nc.type = KC_NONE; emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc)); }
        emit(g, OP_YIELD);
        if (!needValue) emit(g, OP_POP);
        return;
    }

    // ==================== 新特性表达式 ====================
    if (auto* ta = dynamic_cast<TypeAssert*>(node)) {
        genExpr(ta->value, g, true);
        std::string desc = typeReprStr(ta->type, &typeAliases);
        emit(g, OP_TYPE_CHECK);
        emitU32(g, addStrConst(desc));
        emitU8(g, ta->satisfies ? 1 : 0);
        if (!needValue) emit(g, OP_POP);
        return;
    }
    if (auto* nn = dynamic_cast<TypeNonNull*>(node)) {
        genExpr(nn->value, g, true);
        emit(g, OP_NON_NULL);
        if (!needValue) emit(g, OP_POP);
        return;
    }
    if (auto* tq = dynamic_cast<TypeQuery*>(node)) {
        genExpr(tq->expr, g, true);
        emit(g, OP_TYPEOF);
        if (!needValue) emit(g, OP_POP);
        return;
    }
    if (auto* aw = dynamic_cast<Await*>(node)) {
        genExpr(aw->value, g, true);
        emit(g, OP_AWAIT);
        if (!needValue) emit(g, OP_POP);
        return;
    }
    if (auto* cr = dynamic_cast<ChanRecv*>(node)) {
        genExpr(cr->chan, g, true);
        emit(g, OP_CHAN_RECV);
        if (!needValue) emit(g, OP_POP);
        return;
    }
    if (auto* io = dynamic_cast<Instanceof*>(node)) {
        genExpr(io->value, g, true);
        std::string desc = typeReprStr(io->type, &typeAliases);
        emit(g, OP_TYPE_CHECK);
        emitU32(g, addStrConst(desc));
        emitU8(g, 2);   // instanceof
        if (!needValue) emit(g, OP_POP);
        return;
    }
    if (auto* tn = dynamic_cast<TypeName*>(node)) {
        // 类型字面量（表达式上下文）→ 类型描述字符串
        if (needValue) emitConst(g, typeReprStr(tn, &typeAliases));
        return;
    }
    if (dynamic_cast<TypeUnion*>(node) || dynamic_cast<TypeIntersect*>(node) ||
        dynamic_cast<TypeOptional*>(node) || dynamic_cast<TypeLiteral*>(node) ||
        dynamic_cast<TypeKeyof*>(node) || dynamic_cast<TypeTemplate*>(node) ||
        dynamic_cast<ChanType*>(node) || dynamic_cast<TypeQuery*>(node) ||
        dynamic_cast<TypeFunc*>(node)) {
        if (needValue) emitConst(g, typeReprStr(node, &typeAliases));
        return;
    }
    if (auto* lc = dynamic_cast<ListComp*>(node)) {
        genListComp(lc, g, needValue);
        return;
    }
    if (auto* sc = dynamic_cast<SetComp*>(node)) {
        genSetComp(sc, g, needValue);
        return;
    }
    if (auto* dc = dynamic_cast<DictComp*>(node)) {
        genDictComp(dc, g, needValue);
        return;
    }

    // go 作为表达式：生成 OP_GO（压入 Task 句柄），供 t = go f() 使用
    if (auto* goNode = dynamic_cast<Go*>(node)) {
        auto* call = dynamic_cast<Call*>(goNode->call);
        if (!call) err("go 需要调用表达式", goNode->line);
        bool isMethod = dynamic_cast<Attribute*>(call->func) != nullptr;
        if (isMethod) {
            auto* attr = dynamic_cast<Attribute*>(call->func);
            genExpr(attr->value, g, true);
            emit(g, OP_LOAD_METHOD); emitU32(g, prog.addName(attr->attr));
        } else {
            genExpr(call->func, g, true);
        }
        for (auto* a : call->args) genExpr(a, g, true);
        for (auto* k : call->kw_values) genExpr(k, g, true);
        emit(g, OP_GO);
        emitU8(g, isMethod ? 1 : 0);
        emitU16(g, (uint16_t)call->args.size());
        emitU16(g, (uint16_t)call->kw_names.size());
        for (auto& k : call->kw_names) emitU32(g, prog.addName(k));
        if (!needValue) emit(g, OP_POP);   // 语句位置丢弃句柄（任务仍后台运行）
        return;
    }

    err(strfmt("未实现的表达式: ", node->clsName()), node->line);
}

// ---------------------------------------------------------------- 模式匹配生成
// 取 subject 类型的 __match_args__[index]（属性名字符串）压栈。
// 生成：getattr(type(subject), "__match_args__")[index]
void Compiler::emitMatchArgName(Gen& g, const SubjectLoader& load, size_t index) {
    emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("getattr"));
    emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("type"));
    load(g);
    emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);           // type(subject)
    emitConst(g, std::string("__match_args__"));
    emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);           // getattr(type(subject), "__match_args__")
    emitConst(g, (int64_t)index);
    emit(g, OP_LOAD_INDEX);                                   // [index]
}

void Compiler::emitMatchArgsAvailable(Gen& g, const SubjectLoader& load, size_t need,
                                      std::vector<size_t>& fails) {
    // hasattr(type(subject), "__match_args__")
    emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("hasattr"));
    emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("type"));
    load(g);
    emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);
    emitConst(g, std::string("__match_args__"));
    emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
    fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
    // len(getattr(type(subject), "__match_args__")) >= need
    emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("len"));
    emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("getattr"));
    emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("type"));
    load(g);
    emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);
    emitConst(g, std::string("__match_args__"));
    emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
    emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);
    emitConst(g, (int64_t)need);
    emit(g, OP_COMPARE_GE);
    fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
}

void Compiler::genPatternTest(AST* p, Gen& g, std::vector<size_t>& fails, const SubjectLoader& load) {
    if (auto* mv = dynamic_cast<MatchValue*>(p)) {
        load(g);
        genExpr(mv->value, g, true);
        emit(g, OP_COMPARE_EQ);
        fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
        return;
    }
    if (auto* ms = dynamic_cast<MatchSingleton*>(p)) {
        load(g);
        FieldValue v;
        if (ms->value == "True") v = true;
        else if (ms->value == "False") v = false;
        else v = nullptr;
        emitConst(g, v);
        emit(g, OP_COMPARE_EQ);
        fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
        return;
    }
    if (auto* ma = dynamic_cast<MatchAs*>(p)) {
        if (ma->pattern) genPatternTest(ma->pattern, g, fails, load);
        return;   // 纯绑定 / 通配符：无条件通过
    }
    if (auto* seq = dynamic_cast<MatchSequence*>(p)) {
        // isinstance(subject, (list, tuple))
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("isinstance"));
        load(g);
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("list"));
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("tuple"));
        emit(g, OP_BUILD_TUPLE); emitU16(g, 2);
        emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
        fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
        // len(subject) == n
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("len"));
        load(g);
        emit(g, OP_CALL); emitU16(g, 1); emitU16(g, 0);
        emitConst(g, (int64_t)seq->patterns.size());
        emit(g, OP_COMPARE_EQ);
        fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
        // 逐元素递归
        for (size_t i = 0; i < seq->patterns.size(); i++) {
            SubjectLoader elem = [this, load, i](Gen& gg) {
                load(gg);
                emitConst(gg, (int64_t)i);
                emit(gg, OP_LOAD_INDEX);
            };
            genPatternTest(seq->patterns[i], g, fails, elem);
        }
        return;
    }
    if (auto* mp = dynamic_cast<MatchMapping*>(p)) {
        // isinstance(subject, dict)
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("isinstance"));
        load(g);
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("dict"));
        emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
        fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
        // 每个 key 存在
        for (size_t i = 0; i < mp->keys.size(); i++) {
            genExpr(mp->keys[i], g, true);   // key
            load(g);                          // subject
            emit(g, OP_COMPARE_IN);
            fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
        }
        for (size_t i = 0; i < mp->patterns.size(); i++) {
            auto* kc = dynamic_cast<Constant*>(mp->keys[i]);
            std::string keyStr = (kc && std::holds_alternative<std::string>(kc->value))
                                     ? std::get<std::string>(kc->value) : std::string();
            SubjectLoader valLoader = [this, load, keyStr](Gen& gg) {
                load(gg);
                emitConst(gg, keyStr);
                emit(gg, OP_LOAD_INDEX);
            };
            genPatternTest(mp->patterns[i], g, fails, valLoader);
        }
        return;
    }
    if (auto* mc = dynamic_cast<MatchClass*>(p)) {
        // isinstance(subject, Class)
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("isinstance"));
        load(g);
        emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName(mc->className));
        emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
        fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
        // 若位置参数含非裸名模式（如 Point(1, 2) / Point(x, 2)），需要按
        // __match_args__[i] 映射属性名。缺失或过短时不能抛 AttributeError，
        // 应让本 case 失败并回落到后续 case。
        bool needsMatchArgs = false;
        for (auto* pat : mc->patterns) {
            auto* sub = dynamic_cast<MatchAs*>(pat);
            bool bareName = sub && !sub->pattern && !sub->name.empty() && sub->name != "_";
            if (!bareName) { needsMatchArgs = true; break; }
        }
        if (needsMatchArgs)
            emitMatchArgsAvailable(g, load, mc->patterns.size(), fails);
        // 位置参数：裸名（Point(x, y)）按属性名匹配；其它模式（Point(1, 2)）
        // 按 __match_args__[i] 取属性名（由类 __init__ 形参推导）。
        for (size_t i = 0; i < mc->patterns.size(); i++) {
            AST* pat = mc->patterns[i];
            auto* sub = dynamic_cast<MatchAs*>(pat);
            bool bareName = sub && !sub->pattern && !sub->name.empty() && sub->name != "_";
            // 属性名放入局部槽：裸名用常量，否则运行时从 __match_args__ 取
            int nameSlot = g.scope->allocSlot();
            if (bareName) {
                emitConst(g, sub->name);
            } else {
                emitMatchArgName(g, load, i);
            }
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)nameSlot);
            // 属性必须存在
            emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("hasattr"));
            load(g);
            emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)nameSlot);
            emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
            fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
            SubjectLoader attrLoader = [this, load, nameSlot](Gen& gg) {
                emit(gg, OP_LOAD_GLOBAL); emitU32(gg, prog.addName("getattr"));
                load(gg);
                emit(gg, OP_LOAD_LOCAL); emitU16(gg, (uint16_t)nameSlot);
                emit(gg, OP_CALL); emitU16(gg, 2); emitU16(gg, 0);
            };
            genPatternTest(pat, g, fails, attrLoader);
        }
        // 关键字参数：getattr(subject, name)
        for (size_t i = 0; i < mc->kwPatterns.size(); i++) {
            std::string kn = mc->kwNames[i];
            emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("hasattr"));
            load(g);
            emitConst(g, kn);
            emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
            fails.push_back(emitJump(g, OP_JUMP_IF_FALSE));
            SubjectLoader attrLoader = [this, load, kn](Gen& gg) {
                emit(gg, OP_LOAD_GLOBAL); emitU32(gg, prog.addName("getattr"));
                load(gg);
                emitConst(gg, kn);
                emit(gg, OP_CALL); emitU16(gg, 2); emitU16(gg, 0);
            };
            genPatternTest(mc->kwPatterns[i], g, fails, attrLoader);
        }
        return;
    }
    if (auto* mo = dynamic_cast<MatchOr*>(p)) {
        std::vector<size_t> branchEnds;
        for (size_t i = 0; i < mo->patterns.size(); i++) {
            std::vector<size_t> branchFails;
            genPatternTest(mo->patterns[i], g, branchFails, load);
            branchEnds.push_back(emitJump(g, OP_JUMP));
            if (i + 1 == mo->patterns.size()) {
                // 最后分支的失败 → 传播给外层
                for (auto f : branchFails) fails.push_back(f);
            } else {
                size_t nextBranch = g.code.size();
                for (auto f : branchFails) patchTo(g, f, nextBranch);
            }
        }
        size_t end = g.code.size();
        for (auto e : branchEnds) patchTo(g, e, end);
        return;
    }
    err(strfmt("未实现的模式: ", p->clsName()), p->line);
}

void Compiler::genPatternBind(AST* p, Gen& g, const SubjectLoader& load) {
    if (dynamic_cast<MatchValue*>(p)) return;
    if (dynamic_cast<MatchSingleton*>(p)) return;
    if (auto* ma = dynamic_cast<MatchAs*>(p)) {
        if (ma->pattern) {
            // as 绑定：先绑定内部结构，再把整体绑定到名字
            genPatternBind(ma->pattern, g, load);
            if (ma->name != "_" && !ma->name.empty()) {
                load(g);
                emitStoreName(g, ma->name, p->line);
            }
            return;
        }
        if (ma->name != "_" && !ma->name.empty()) {
            load(g);
            emitStoreName(g, ma->name, p->line);
        }
        return;
    }
    if (auto* seq = dynamic_cast<MatchSequence*>(p)) {
        for (size_t i = 0; i < seq->patterns.size(); i++) {
            SubjectLoader elem = [this, load, i](Gen& gg) {
                load(gg);
                emitConst(gg, (int64_t)i);
                emit(gg, OP_LOAD_INDEX);
            };
            genPatternBind(seq->patterns[i], g, elem);
        }
        return;
    }
    if (auto* mp = dynamic_cast<MatchMapping*>(p)) {
        for (size_t i = 0; i < mp->patterns.size(); i++) {
            auto* kc = dynamic_cast<Constant*>(mp->keys[i]);
            std::string keyStr = (kc && std::holds_alternative<std::string>(kc->value))
                                     ? std::get<std::string>(kc->value) : std::string();
            SubjectLoader valLoader = [this, load, keyStr](Gen& gg) {
                load(gg);
                emitConst(gg, keyStr);
                emit(gg, OP_LOAD_INDEX);
            };
            genPatternBind(mp->patterns[i], g, valLoader);
        }
        // **rest：绑定「去掉已匹配键后的剩余字典」
        if (!mp->rest.empty() && mp->rest != "_") {
            emit(g, OP_LOAD_GLOBAL); emitU32(g, prog.addName("__match_rest__"));
            load(g);
            for (auto* k : mp->keys) {
                auto* kc = dynamic_cast<Constant*>(k);
                std::string keyStr = (kc && std::holds_alternative<std::string>(kc->value))
                                         ? std::get<std::string>(kc->value) : std::string();
                emitConst(g, keyStr);
            }
            emit(g, OP_BUILD_TUPLE); emitU16(g, (uint16_t)mp->keys.size());
            emit(g, OP_CALL); emitU16(g, 2); emitU16(g, 0);
            emitStoreName(g, mp->rest, p->line);
        }
        return;
    }
    if (auto* mo = dynamic_cast<MatchOr*>(p)) {
        if (!mo->patterns.empty()) genPatternBind(mo->patterns[0], g, load);
        return;
    }
    if (auto* mc = dynamic_cast<MatchClass*>(p)) {
        for (size_t i = 0; i < mc->patterns.size(); i++) {
            AST* pat = mc->patterns[i];
            auto* sub = dynamic_cast<MatchAs*>(pat);
            bool bareName = sub && !sub->pattern && !sub->name.empty() && sub->name != "_";
            // 属性名：裸名用常量，否则从 __match_args__[i] 运行时取（与 test 阶段一致）
            int nameSlot = g.scope->allocSlot();
            if (bareName) {
                emitConst(g, sub->name);
            } else {
                emitMatchArgName(g, load, i);
            }
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)nameSlot);
            SubjectLoader attrLoader = [this, load, nameSlot](Gen& gg) {
                emit(gg, OP_LOAD_GLOBAL); emitU32(gg, prog.addName("getattr"));
                load(gg);
                emit(gg, OP_LOAD_LOCAL); emitU16(gg, (uint16_t)nameSlot);
                emit(gg, OP_CALL); emitU16(gg, 2); emitU16(gg, 0);
            };
            genPatternBind(pat, g, attrLoader);
        }
        for (size_t i = 0; i < mc->kwPatterns.size(); i++) {
            std::string kn = mc->kwNames[i];
            SubjectLoader attrLoader = [this, load, kn](Gen& gg) {
                emit(gg, OP_LOAD_GLOBAL); emitU32(gg, prog.addName("getattr"));
                load(gg);
                emitConst(gg, kn);
                emit(gg, OP_CALL); emitU16(gg, 2); emitU16(gg, 0);
            };
            genPatternBind(mc->kwPatterns[i], g, attrLoader);
        }
        return;
    }
}

// ---------------------------------------------------------------- 函数生成
static bool endsWithReturn(const std::vector<uint8_t>& code) {
    return !code.empty() && code.back() == OP_RETURN;
}

void Compiler::genFunction(FnCtx* ctx) {
    uint32_t idx = ctx->irIdx;
    Gen g;
    g.ctx = ctx;
    g.scope = ctx->scope;
    auto* node = ctx->node;

    // docstring（首个语句是字符串表达式）
    auto extractDoc = [&](const std::vector<AST*>& body) -> uint32_t {
        if (!body.empty()) {
            if (auto* es = dynamic_cast<ExprStmt*>(body[0])) {
                if (auto* c = dynamic_cast<Constant*>(es->value)) {
                    if (auto* s = std::get_if<std::string>(&c->value))
                        return addStrConst(*s);
                }
            }
        }
        return UINT32_MAX;
    };

    if (ctx->isModule) {
        auto* m = dynamic_cast<Module*>(node);
        // 函数提升（hoisting）：模块顶层「无装饰器、无默认值、名字唯一」的函数在模块
        // 开始处先绑定到全局，使模块顶层代码可以前向引用后面定义的函数。
        //   - 有默认值（需在定义处求值）/ 装饰器（需按顺序应用）→ 不提升；
        //   - 重名函数（同名多次定义）→ 不提升，保持「后定义覆盖先定义」的顺序语义。
        std::unordered_map<std::string, int> fnCounts;
        for (auto* s : m->body)
            if (auto* fd = dynamic_cast<FunctionDef*>(s)) fnCounts[fd->name]++;
        std::unordered_set<AST*> hoisted;
        for (auto* s : m->body) {
            auto* fd = dynamic_cast<FunctionDef*>(s);
            if (!fd || !fd->decorator_list.empty()) continue;
            if (fnCounts[fd->name] != 1) continue;
            auto* args = dynamic_cast<arguments*>(fd->args);
            if (args && !args->defaults.empty()) continue;
            auto* fctx = findCtxFor(g.ctx, fd);
            if (!fctx) continue;
            auto& fnScope = *fctx->scope;
            markPos(g, fd);
            emit(g, OP_MAKE_FUNCTION);
            emitU32(g, fctx->irIdx);
            emitU16(g, 0);   // nDefaults = 0
            emitU16(g, (uint16_t)fnScope.freevars.size());
            for (auto& fv : fnScope.freevars) emitU32(g, prog.addName(fv));
            emitStoreName(g, fd->name, fd->line);
            hoisted.insert(fd);
        }
        for (auto* s : m->body) {
            if (hoisted.count(s)) continue;
            genStmt(s, g);
        }
    } else if (auto* fd = dynamic_cast<FunctionDef*>(node)) {
        // 参数注解 / 返回注解 / 泛型 / docstring
        auto& f = prog.funcs[idx];
        f.doc_idx = extractDoc(fd->body);
        f.type_params = fd->type_params;
        if (fd->returns) f.return_anno_idx = addStrConst(typeReprStr(fd->returns, &typeAliases));
        auto* args = dynamic_cast<arguments*>(fd->args);
        if (args) {
            for (auto* a : args->args) {
                auto* A = dynamic_cast<arg*>(a);
                if (A && A->annotation) f.param_anno_idx.push_back(addStrConst(typeReprStr(A->annotation, &typeAliases)));
                else f.param_anno_idx.push_back(UINT32_MAX);
            }
        }
        // 参数属性：方法中标记 private/public/readonly 的参数 → self.<name> = <name>
        // 注意：方法的 parentScopeCtx 会跳过类体作用域，类体要用 ctx->parent 判断
        if (ctx->parent && ctx->parent->isClassBody) {
            auto* fargs = dynamic_cast<arguments*>(fd->args);
            if (fargs) {
                for (size_t i = 0; i < fargs->args.size(); i++) {
                    auto* A = dynamic_cast<arg*>(fargs->args[i]);
                    if (A && !A->visibility.empty()) {
                        // self = param0，本参数 = slot i
                        emit(g, OP_LOAD_LOCAL); emitU16(g, 0);
                        emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)i);
                        emit(g, OP_STORE_ATTR); emitU32(g, prog.addName(A->name));
                    }
                }
            }
        }
        for (auto* s : fd->body) genStmt(s, g);
        if (!endsWithReturn(g.code)) {
            IRConst nc; nc.type = KC_NONE;
            emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
            emit(g, OP_RETURN);
        }
    } else if (auto* gx = dynamic_cast<GenExpr*>(node)) {
        genGenExprBody(gx, g);
    } else if (std::string(node->clsName()) == "ListComp" ||
               std::string(node->clsName()) == "SetComp" ||
               std::string(node->clsName()) == "DictComp") {
        // 注意：clsName() 返回 const char*，不能直接 == "ListComp"（那是指针
        // 比较，依赖字面量合并；ASan/-O1 下不合并，推导式会整片编译失败）。
        genCompBody(node, g);
    } else if (auto* la = dynamic_cast<Lambda*>(node)) {
        genExpr(la->body, g, true);
        emit(g, OP_RETURN);
    } else if (auto* cd = dynamic_cast<ClassDef*>(node)) {
        if (ctx->classIdx != UINT32_MAX)
            prog.classes[ctx->classIdx].doc_idx = extractDoc(cd->body);
        // 初始化类字段属性元表（不进入类成员命名空间）
        if (auto it = ctx->scope->vars.find("__field_attrs_meta__");
            it != ctx->scope->vars.end() && it->second.kind == VarKind::Local) {
            emit(g, OP_BUILD_DICT); emitU16(g, 0);
            emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)it->second.index);
        }
        for (auto* s : cd->body) genStmt(s, g);
        IRConst nc; nc.type = KC_NONE;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
        emit(g, OP_RETURN);
    } else if (auto* xd = dynamic_cast<ExtendDef*>(node)) {
        // 扩展方法块：类型对象 → 方法函数 → 带类型 id 的方法槽
        genExpr(xd->target, g, true);
        int tmpType = g.scope->allocSlot();
        emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)tmpType);
        for (auto* s : xd->body) {
            if (auto* fd = dynamic_cast<FunctionDef*>(s)) {
                genStmt(fd, g);
                emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)tmpType);
                emit(g, OP_PUSH_CONST); emitU32(g, addStrConst(fd->name));
                emitLoadName(g, fd->name, fd->line);
                emit(g, OP_SET_ATTRS); emitU8(g, xd->intoClass ? 3 : 2); emitU16(g, 1);
            }
        }
        IRConst nc; nc.type = KC_NONE;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
        emit(g, OP_RETURN);
    } else if (auto* ed = dynamic_cast<EnumDef*>(node)) {
        // 枚举成员：编译期计算自动编号
        if (ctx->classIdx != UINT32_MAX)
            prog.classes[ctx->classIdx].doc_idx = extractDoc(ed->body);
        int64_t nextVal = 0;
        for (auto* s : ed->body) {
            if (auto* as = dynamic_cast<Assign*>(s)) {
                genExpr(as->value, g, true);
                FieldValue fv;
                if (constFoldExpr(as->value, fv)) {
                    if (auto* pi = std::get_if<int64_t>(&fv)) nextVal = *pi + 1;
                }
                if (as->targets.size() == 1) {
                    if (auto* nm = dynamic_cast<Name*>(as->targets[0]))
                        emitStoreName(g, nm->id, nm->line);
                }
            } else if (auto* es = dynamic_cast<ExprStmt*>(s)) {
                if (auto* nm = dynamic_cast<Name*>(es->value)) {
                    emitConst(g, nextVal);
                    nextVal++;
                    emitStoreName(g, nm->id, nm->line);
                }
            }
        }
        IRConst nc; nc.type = KC_NONE;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
        emit(g, OP_RETURN);
    } else if (auto* ide = dynamic_cast<InterfaceDef*>(node)) {
        if (ctx->classIdx != UINT32_MAX)
            prog.classes[ctx->classIdx].doc_idx = extractDoc(ide->body);
        for (auto* s : ide->body) genStmt(s, g);
        IRConst nc; nc.type = KC_NONE;
        emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
        emit(g, OP_RETURN);
    } else {
        err(strfmt("无法生成代码: ", node ? node->clsName() : "?"));
    }

    auto& f = prog.funcs[idx];
    f.n_locals = (uint16_t)ctx->scope->n_slots;
    f.n_cells = (uint16_t)ctx->scope->cellvars.size();
    f.n_free = (uint16_t)ctx->scope->freevars.size();
    f.free_names.clear();
    for (auto& fv : ctx->scope->freevars) f.free_names.push_back(prog.addName(fv));
    f.cell_names.clear();
    for (auto& cv : ctx->scope->cellvars) f.cell_names.push_back(prog.addName(cv));
    // slot → 名字（类属性收集 / 参数绑定用）
    f.local_names.assign(ctx->scope->n_slots, UINT32_MAX);
    for (auto& [nm, vi] : ctx->scope->vars) {
        if (vi.kind == VarKind::Local && vi.index >= 0 &&
            vi.index < (int)f.local_names.size())
            f.local_names[vi.index] = prog.addName(nm);
    }
    // 参数名始终按 slot 填充（即使参数被 cell 化——其 vars.index 已改为 cell 下标）
    for (size_t i = 0; i < ctx->scope->params.size() && i < f.local_names.size(); i++)
        f.local_names[i] = prog.addName(ctx->scope->params[i]);
    f.code = std::move(g.code);
    f.lineTable = std::move(g.lineTable);
    f.excTable = std::move(g.excTable);
}

// ---------------------------------------------------------------- import 2 命名检查
// 按出现顺序收集作用域内的绑定名：
//   * exportMode 的导出面（export.x 顶层）：任何重复绑定 → 「导出名冲突」，
//     并把 (名字, 种类) 记入 prog.exports —— 函数/类/接口/装箱/常量都可导出；
//   * from-import 绑定与「当前作用域已有名字」冲突 → 「导入名冲突」（严格模式）。
// 函数/类/接口体是新作用域（形参先入集合，名字在 def 处绑定）；
// if/try/for/while/with/match 的子块与外层同作用域。
static void collectTargetNames(ast::AST* t, std::vector<std::pair<std::string, int>>& out) {
    using namespace ast;
    if (auto* nm = dynamic_cast<Name*>(t)) out.push_back({nm->id, nm->line});
    else if (auto* tu = dynamic_cast<Tuple*>(t))
        for (auto* e : tu->elts) collectTargetNames(e, out);
    else if (auto* ls = dynamic_cast<List*>(t))
        for (auto* e : ls->elts) collectTargetNames(e, out);
}

void Compiler::checkNameConflicts(ast::AST* node, std::unordered_set<std::string>& bound,
                                  int depth) {
    using namespace ast;
    if (!node) return;
    const bool exportTop = depth == 0 && opts.exportMode && !exportEntry.empty() &&
                           curFile == exportEntry;
    auto addBinding = [&](const std::string& n, int line, uint8_t kind, bool isFromImport) {
        if (n.empty() || n == "_") return;
        if (exportTop && bound.count(n))
            err(strfmt("导出名冲突: '", n, "' 在导出面中重复定义（import 2 不允许重名导出）"), line);
        if (!exportTop && isFromImport && bound.count(n))
            err(strfmt("导入名冲突: '", n, "' 已在当前作用域定义（import 2 严格模式）"), line);
        bound.insert(n);
        if (exportTop) prog.exports.push_back({n, kind});
    };

    if (auto* imf = dynamic_cast<ImportFrom*>(node)) {
        for (auto* a : imf->names) {
            auto* al = dynamic_cast<Alias*>(a);
            if (!al) continue;
            if (al->name == "*") continue;   // import * 的名字编译期未知
            addBinding(al->asname.empty() ? al->name : al->asname, al->line, EXK_ANY, true);
        }
        return;
    }
    if (auto* im = dynamic_cast<Import*>(node)) {
        for (auto* a : im->names) {
            auto* al = dynamic_cast<Alias*>(a);
            if (!al) continue;
            std::string bn;
            if (!al->asname.empty()) bn = al->asname;
            else {
                std::string nm = al->name;
                size_t d = 0;
                while (d < nm.size() && nm[d] == '.') d++;
                size_t dot = nm.find('.', d);
                bn = dot == std::string::npos ? nm.substr(d) : nm.substr(d, dot - d);
            }
            addBinding(bn, al->line, EXK_ANY, false);
        }
        return;
    }
    if (auto* fd = dynamic_cast<FunctionDef*>(node)) {
        // 函数名在 def 处绑定；函数体是新作用域，形参先入集合
        addBinding(fd->name, fd->line, EXK_FUNC, false);
        std::unordered_set<std::string> inner;
        if (auto* ag = dynamic_cast<arguments*>(fd->args)) {
            for (auto* a : ag->args) {
                auto* ap = dynamic_cast<arg*>(a);
                if (ap) inner.insert(ap->name);
            }
        }
        for (auto* s : fd->body) checkNameConflicts(s, inner, depth + 1);
        return;
    }
    if (auto* cd = dynamic_cast<ClassDef*>(node)) {
        uint8_t kind = EXK_CLASS;
        for (auto* b : cd->bases) {
            if (auto* nm = dynamic_cast<Name*>(b)) {
                const std::string& bn = nm->id;
                if (bn == "Integer" || bn == "Double" || bn == "Boolean" || bn == "String")
                    kind = EXK_BOX;
            }
        }
        addBinding(cd->name, cd->line, kind, false);
        std::unordered_set<std::string> inner;
        for (auto* s : cd->body) checkNameConflicts(s, inner, depth + 1);
        return;
    }
    if (auto* id = dynamic_cast<InterfaceDef*>(node)) {
        addBinding(id->name, id->line, EXK_IFACE, false);
        std::unordered_set<std::string> inner;
        for (auto* s : id->body) checkNameConflicts(s, inner, depth + 1);
        return;
    }
    if (auto* as = dynamic_cast<Assign*>(node)) {
        for (auto* t : as->targets) {
            std::vector<std::pair<std::string, int>> names;
            collectTargetNames(t, names);
            for (auto& [n, ln] : names) addBinding(n, ln, EXK_CONST, false);
        }
        return;   // value 是表达式，不含可绑定语句
    }
    if (auto* aas = dynamic_cast<AnnAssign*>(node)) {
        std::vector<std::pair<std::string, int>> names;
        collectTargetNames(aas->target, names);
        for (auto& [n, ln] : names) addBinding(n, ln, EXK_CONST, false);
        return;
    }
    if (auto* fs = dynamic_cast<For*>(node)) {
        std::vector<std::pair<std::string, int>> names;
        collectTargetNames(fs->target, names);
        for (auto& [n, ln] : names) addBinding(n, ln, EXK_ANY, false);
        for (auto* s : fs->body) checkNameConflicts(s, bound, depth);
        return;
    }
    if (auto* ws = dynamic_cast<With*>(node)) {
        for (auto* it : ws->items) {
            auto* wi = dynamic_cast<WithItem*>(it);
            if (wi && wi->target) {
                std::vector<std::pair<std::string, int>> names;
                collectTargetNames(wi->target, names);
                for (auto& [n, ln] : names) addBinding(n, ln, EXK_ANY, false);
            }
        }
        for (auto* s : ws->body) checkNameConflicts(s, bound, depth);
        return;
    }
    if (auto* tr = dynamic_cast<Try*>(node)) {
        for (auto* s : tr->body) checkNameConflicts(s, bound, depth);
        for (auto* h : tr->handlers) {
            auto* eh = dynamic_cast<ExceptHandler*>(h);
            if (eh && !eh->name.empty()) addBinding(eh->name, eh->line, EXK_ANY, false);
            if (eh) for (auto* s : eh->body) checkNameConflicts(s, bound, depth);
        }
        for (auto* s : tr->orelse) checkNameConflicts(s, bound, depth);
        for (auto* s : tr->finalbody) checkNameConflicts(s, bound, depth);
        return;
    }
    if (auto* ma = dynamic_cast<MatchAs*>(node)) {
        if (!ma->name.empty() && ma->name != "_") addBinding(ma->name, ma->line, EXK_ANY, false);
        if (ma->pattern) checkNameConflicts(ma->pattern, bound, depth);
        return;
    }
    if (dynamic_cast<Lambda*>(node)) return;   // lambda 体是表达式，无绑定语句

    // 其余节点（if/while/match/switch 等语句与各种表达式）：
    // 子块与外层同作用域，递归下潜即可 —— 表达式里不会有 import/赋值绑定。
    for (auto* c : node->children()) checkNameConflicts(c, bound, depth);
}

// ---------------------------------------------------------------- import 注册

// 拆分前导点：".m" → dots=1, rest="m"；"..pkg.m" → dots=2, rest="pkg.m"；"a.b" → dots=0
void Compiler::splitModuleDots(const std::string& name, size_t& dots, std::string& rest) {
    dots = 0;
    while (dots < name.size() && name[dots] == '.') dots++;
    rest = name.substr(dots);
}

std::vector<std::string> Compiler::modulePrefixes(const std::string& modName) {
    size_t dots = 0;
    std::string rest;
    splitModuleDots(modName, dots, rest);
    std::vector<std::string> out;
    if (rest.empty()) return out;
    std::string acc = modName.substr(0, dots);
    size_t start = 0;
    while (true) {
        size_t d = rest.find('.', start);
        if (d == std::string::npos) {
            out.push_back(acc + rest.substr(start));
            break;
        }
        acc += rest.substr(start, d - start);
        out.push_back(acc);
        acc += ".";
        start = d + 1;
    }
    return out;
}

// 解析模块名 → 文件系统路径。
// 规则：
//   · 相对名（前导点）：从 fromFile 目录起步，每多一个点向上一级；rest 为空表示包自身
//     （找 <dir>/__init__.x）。
//   · 绝对名：先查 fromFile 目录，再查 searchDirs；按 <name>.x → <name>/__init__.x 顺序。
//   · 目录存在但无 __init__.x → 命名空间包（isNamespace=true，返回目录路径）。
std::string Compiler::resolveModuleFile(const std::string& modName, const std::string& fromFile,
                                        bool& isPackage, bool& isNamespace) {
    isPackage = false;
    isNamespace = false;
    size_t dots = 0;
    std::string rest;
    splitModuleDots(modName, dots, rest);

    std::vector<std::string> roots;
    if (dots > 0) {
        std::string base;
        auto slash = fromFile.find_last_of('/');
        if (slash != std::string::npos) base = fromFile.substr(0, slash);
        for (size_t i = 1; i < dots; i++) {
            if (base.empty()) return std::string();
            auto s2 = base.find_last_of('/');
            base = (s2 == std::string::npos) ? std::string() : base.substr(0, s2);
        }
        roots.push_back(base);
        if (rest.empty()) {
            std::string p = base.empty() ? "__init__.x" : base + "/__init__.x";
            FILE* f = fopen(p.c_str(), "rb");
            if (f) { fclose(f); isPackage = true; return p; }
            return std::string();
        }
    } else {
        auto slash = fromFile.find_last_of('/');
        roots.push_back(slash == std::string::npos ? std::string() : fromFile.substr(0, slash));
        for (auto& d : opts.searchDirs) roots.push_back(d);
    }

    std::string rel = rest;
    for (char& c : rel)
        if (c == '.') c = '/';   // 点路径 → 目录分隔（"." 不能写成 +=，否则是 46+47）
    auto existsFile = [](const std::string& p) {
        FILE* f = fopen(p.c_str(), "rb");
        if (f) { fclose(f); return true; }
        return false;
    };
    auto joinPath = [](const std::string& dir, const std::string& relp) {
        return dir.empty() ? relp : dir + "/" + relp;
    };
    for (auto& root : roots) {
        std::string cand = joinPath(root, rel + ".x");
        if (existsFile(cand)) return cand;
        std::string pkgInit = joinPath(root, rel + "/__init__.x");
        if (existsFile(pkgInit)) { isPackage = true; return pkgInit; }
    }
    // 目录当且仅当"看起来像子模块容器"时才算命名空间包：直接含 .x 文件，或
    // 含子包/命名空间子目录；纯资源/工程目录（如 `xen init demo` 的脚手架或
    // 装 .so 的扩展目录）不算，否则会遮蔽同名已安装包/扩展。
    std::function<bool(const std::string&)> looksLikeNs = [&](const std::string& dirp) -> bool {
        DIR* d = opendir(dirp.c_str());
        if (!d) return false;
        bool hit = false;
        struct dirent* ent;
        while ((ent = readdir(d)) != nullptr) {
            std::string nm = ent->d_name;
            if (nm == "." || nm == "..") continue;
            std::string p = dirp + "/" + nm;
            struct stat st;
            if (stat(p.c_str(), &st) != 0) continue;
            if (S_ISREG(st.st_mode)) {
                if (nm.size() > 2 && nm.compare(nm.size() - 2, 2, ".x") == 0) { hit = true; break; }
            } else if (S_ISDIR(st.st_mode)) {
                if (existsFile(p + "/__init__.x") || looksLikeNs(p)) { hit = true; break; }
            }
        }
        closedir(d);
        return hit;
    };
    for (auto& root : roots) {
        std::string rp = joinPath(root, rel);
        struct stat st;
        if (stat(rp.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            // 既是工程根（x.mod.json/x.json）又不含子模块的，不作为命名空间包
            bool projectRoot = existsFile(rp + "/x.mod.json") || existsFile(rp + "/x.json");
            if (!projectRoot && looksLikeNs(rp)) {
                isNamespace = true;
                return rp;
            }
        }
    }
    return std::string();
}

uint32_t Compiler::registerModule(const std::string& modName, const std::string& fromFile, int line) {
    size_t dots = 0;
    std::string rest;
    splitModuleDots(modName, dots, rest);

    // 相对名以「起点目录 + 原名」作缓存键，避免不同目录的 ".m" 互相串
    std::string cacheKey = modName;
    if (dots > 0) {
        auto slash = fromFile.find_last_of('/');
        std::string dir = slash == std::string::npos ? std::string() : fromFile.substr(0, slash);
        cacheKey = "@rel:" + dir + "|" + modName;
    }
    auto it = opts.moduleNameCache.find(cacheKey);
    if (it != opts.moduleNameCache.end()) return it->second;

    if (dots == 0 && isBuiltinModuleName(modName)) {
        IRModuleEntry e;
        e.name = modName;
        e.kind = IRMOD_BUILTIN;
        prog.modules.push_back(e);
        uint32_t idx = (uint32_t)(prog.modules.size() - 1);
        opts.moduleNameCache[cacheKey] = idx;
        return idx;
    }

    bool isPkg = false, isNs = false;
    std::string found = resolveModuleFile(modName, fromFile, isPkg, isNs);

    // 命名空间目录（无 __init__.x 的目录）不得遮蔽同名已安装包/原生包：
    // 例如 `xen init demo` 会在当前目录留下 demo/ 脚手架目录，若仅凭
    // "目录存在" 就判为命名空间包，已安装的 demo 包会变成空模块。
    if (isNs && dots == 0) {
        std::vector<uint8_t> pkBytes;
        std::string soPath;
        if (pkgFindInstalledExport(modName, pkBytes) || pkgFindInstalledSo(modName, &soPath)) {
            found.clear();
            isNs = false;
        }
    }

    // 同一文件（绝对路径）经不同名字导入时共享同一模块条目
    if (!found.empty() && !isNs) {
        auto pit = modulePathCache.find(found);
        if (pit != modulePathCache.end()) {
            opts.moduleNameCache[cacheKey] = pit->second;
            return pit->second;
        }
    } else if (isNs) {
        auto pit = modulePathCache.find(found);
        if (pit != modulePathCache.end()) {
            opts.moduleNameCache[cacheKey] = pit->second;
            return pit->second;
        }
    }

    if (found.empty()) {
        // 未知模块 → 按内置模块处理（运行时由扩展或注册表提供；否则 ImportError）
        IRModuleEntry e;
        e.name = modName;
        e.kind = IRMOD_BUILTIN;
        prog.modules.push_back(e);
        uint32_t idx = (uint32_t)(prog.modules.size() - 1);
        opts.moduleNameCache[cacheKey] = idx;
        return idx;
    }
    if (opts.sourceLog && !isNs) opts.sourceLog->push_back(found);

    // 先占位（防循环 import），编译后填充 func_idx
    IRModuleEntry e;
    e.name = modName;
    e.kind = IRMOD_FILE;
    e.path = isNs ? std::string() : found;
    prog.modules.push_back(e);
    uint32_t modIdx = (uint32_t)(prog.modules.size() - 1);
    opts.moduleNameCache[cacheKey] = modIdx;
    modulePathCache[found] = modIdx;

    std::string prevFile = curFile;
    // 子模块编译失败时标注「是在哪个文件的哪一行导入的」——否则用户只看到一个
    // 陌生文件的错误行号，会误以为是自己正在看的那份源码。
    std::string viaSite = fromFile + ":" + std::to_string(line);
    uint32_t fnIdx = 0;
    try {
        if (isNs) {
            // 命名空间包：目录存在但没有 __init__.x，合成空模块
            curFile = fromFile;
            fnIdx = compileModuleSource("", modName);
        } else {
            std::string src = opts.readFile(found);
            curFile = found;
            fnIdx = compileModuleSource(src, found);
        }
    } catch (XError& ex) {
        if (ex.via.empty()) ex.via = viaSite;
        curFile = prevFile;
        throw;
    }
    curFile = prevFile;
    prog.modules[modIdx].func_idx = fnIdx;
    return modIdx;
}

// ---------------------------------------------------------------- 编译期 AST→AST 卫生宏
// 复用 AST 反射（_fields / getField / setField）与 cloneAST 做模板替换；
// 宏体自有绑定名用 gensym 风格重命名，参数 AST 原样插入调用点作用域。
// 限制展开深度 16 且禁止宏自身递归，杜绝编译期死循环。
void Compiler::expandMacros(Module* mod) {
    using namespace ast;
    struct MacroInfo {
        std::string name;
        std::vector<std::string> params;
        std::vector<AST*> body;
        int line = 0;
    };
    std::unordered_map<std::string, MacroInfo> macros;
    std::vector<std::string> active;
    int gensymCounter = 0;

    auto paramsOf = [](AST* argsNode) {
        std::vector<std::string> out;
        if (auto* a = dynamic_cast<arguments*>(argsNode))
            for (auto* x : a->args)
                if (auto* p = dynamic_cast<arg*>(x)) out.push_back(p->name);
        return out;
    };

    // 收集宏体内新绑定的名字（排除形参），用于卫生重命名
    std::function<void(AST*, const std::unordered_set<std::string>&,
                       std::unordered_set<std::string>&)> collectBindings;
    collectBindings = [&](AST* n, const std::unordered_set<std::string>& params,
                          std::unordered_set<std::string>& out) {
        if (!n) return;
        auto addName = [&](const std::string& s) { if (!params.count(s)) out.insert(s); };
        if (auto* x = dynamic_cast<Assign*>(n)) {
            for (auto* t : x->targets) if (auto* nm = dynamic_cast<Name*>(t)) addName(nm->id);
        } else if (auto* x = dynamic_cast<AnnAssign*>(n)) {
            if (auto* nm = dynamic_cast<Name*>(x->target)) addName(nm->id);
        } else if (auto* x = dynamic_cast<AugAssign*>(n)) {
            if (auto* nm = dynamic_cast<Name*>(x->target)) addName(nm->id);
        } else if (auto* x = dynamic_cast<IncDec*>(n)) {
            if (auto* nm = dynamic_cast<Name*>(x->target)) addName(nm->id);
        } else if (auto* x = dynamic_cast<For*>(n)) {
            if (auto* nm = dynamic_cast<Name*>(x->target)) addName(nm->id);
        } else if (auto* x = dynamic_cast<FunctionDef*>(n)) addName(x->name);
        else if (auto* x = dynamic_cast<ClassDef*>(n)) addName(x->name);
        else if (auto* x = dynamic_cast<arg*>(n)) addName(x->name);
        else if (auto* x = dynamic_cast<ExceptHandler*>(n)) addName(x->name);
        else if (auto* x = dynamic_cast<WithItem*>(n)) {
            if (auto* nm = dynamic_cast<Name*>(x->target)) addName(nm->id);
        } else if (auto* x = dynamic_cast<Comprehension*>(n)) {
            if (auto* nm = dynamic_cast<Name*>(x->target)) addName(nm->id);
        }
        for (auto& f : n->fields()) {
            FieldValue v;
            if (!n->getField(f, v)) continue;
            if (auto* p = std::get_if<AST*>(&v)) collectBindings(*p, params, out);
            else if (auto* pv = std::get_if<std::vector<AST*>>(&v))
                for (auto* c : *pv) collectBindings(c, params, out);
        }
    };

    std::function<AST*(AST*, int)> expandNode;
    std::function<void(std::vector<AST*>&, int)> expandStmts;

    std::function<std::vector<AST*>(const MacroInfo&, Call*, int)> instantiate =
        [&](const MacroInfo& mi, Call* c, int depth) -> std::vector<AST*> {
        if (c->args.size() != mi.params.size())
            errConflict(strfmt("宏 '", mi.name, "' 需要 ", mi.params.size(),
                               " 个参数，实际传入 ", c->args.size()), c->line);
        // 实参在调用点展开：允许同一宏的嵌套调用（如 twice(twice(3))），
        // 递归禁令只针对宏体内部，深度由 depth 上限兜底。
        auto savedActive = active;
        active.clear();
        std::unordered_map<std::string, AST*> paramMap;
        for (size_t i = 0; i < mi.params.size(); i++) {
            AST* argNode = c->args[i];
            // 实参在调用点作用域中先展开（参数卫生）
            if (auto* nm = dynamic_cast<Name*>(argNode)) {
                auto it = macros.find(nm->id);
                if (it != macros.end() &&
                    std::find(active.begin(), active.end(), nm->id) == active.end()) {
                    active.push_back(nm->id);
                    auto body = instantiate(it->second, static_cast<Call*>(argNode), depth + 1);
                    active.pop_back();
                    AST* ex = nullptr;
                    if (body.size() == 1) {
                        if (auto* r = dynamic_cast<Return*>(body[0])) ex = r->value;
                        else if (auto* es = dynamic_cast<ExprStmt*>(body[0])) ex = es->value;
                    }
                    if (!ex)
                        errConflict("宏 '" + nm->id + "' 不能用作表达式（宏体不是单表达式）",
                                    argNode->line);
                    argNode = ex;
                }
            }
            paramMap[mi.params[i]] = expandNode(argNode, depth + 1);
        }
        active = savedActive;
        std::unordered_set<std::string> pset(mi.params.begin(), mi.params.end());
        std::unordered_set<std::string> bindings;
        for (auto* s : mi.body) collectBindings(s, pset, bindings);
        std::unordered_map<std::string, std::string> rename;
        for (auto& b : bindings)
            rename[b] = "__macro_" + std::to_string(++gensymCounter) + "_" + b;

        std::function<AST*(AST*)> subst = [&](AST* n) -> AST* {
            if (!n) return nullptr;
            if (auto* nm = dynamic_cast<Name*>(n)) {
                auto pit = paramMap.find(nm->id);
                if (pit != paramMap.end()) return cloneAST(pit->second);
                auto rit = rename.find(nm->id);
                if (rit != rename.end()) {
                    auto* c2 = static_cast<Name*>(cloneAST(nm));
                    c2->id = rit->second;
                    return c2;
                }
                return cloneAST(nm);
            }
            AST* out = cloneAST(n);
            if (!out) return nullptr;
            for (auto& f : out->fields()) {
                FieldValue v;
                if (!out->getField(f, v)) continue;
                if (auto* p = std::get_if<AST*>(&v)) {
                    out->setField(f, FieldValue(subst(*p)));
                } else if (auto* pv = std::get_if<std::vector<AST*>>(&v)) {
                    std::vector<AST*> ns;
                    for (auto* x : *pv) ns.push_back(subst(x));
                    out->setField(f, FieldValue(ns));
                } else if (auto* s = std::get_if<std::string>(&v)) {
                    bool bindingName = f == "name" &&
                        (dynamic_cast<arg*>(out) || dynamic_cast<FunctionDef*>(out) ||
                         dynamic_cast<ClassDef*>(out) || dynamic_cast<ExceptHandler*>(out));
                    if (bindingName) {
                        auto rit = rename.find(*s);
                        if (rit != rename.end()) out->setField(f, FieldValue(rit->second));
                    }
                }
            }
            return out;
        };
        std::vector<AST*> out;
        for (auto* s : mi.body) out.push_back(subst(s));
        return out;
    };

    expandStmts = [&](std::vector<AST*>& list, int depth) {
        if (depth > 16)
            errConflict("宏展开超过最大深度 16（可能存在循环展开）",
                        list.empty() ? 0 : list[0]->line);
        std::vector<AST*> out;
        for (auto* s : list) {
            if (auto* es = dynamic_cast<ExprStmt*>(s)) {
                if (auto* c = dynamic_cast<Call*>(es->value)) {
                    if (auto* nm = dynamic_cast<Name*>(c->func)) {
                        auto it = macros.find(nm->id);
                        if (it != macros.end()) {
                            if (std::find(active.begin(), active.end(), nm->id) != active.end())
                                errConflict("宏 '" + nm->id + "' 不能递归调用自身（会无限展开）",
                                            c->line);
                            active.push_back(nm->id);
                            auto body = instantiate(it->second, c, depth);
                            expandStmts(body, depth + 1);   // 保留 active，直接递归在这里报冲突
                            active.pop_back();
                            for (auto* bs : body) out.push_back(bs);
                            continue;
                        }
                    }
                }
            }
            out.push_back(expandNode(s, depth));
        }
        list = std::move(out);
    };

    expandNode = [&](AST* n, int depth) -> AST* {
        if (!n) return nullptr;
        if (depth > 16)
            errConflict("宏展开超过最大深度 16（可能存在循环展开）", n->line);
        // 表达式位置的宏调用：要求宏体为单条 Return / ExprStmt
        if (auto* c = dynamic_cast<Call*>(n)) {
            if (auto* nm = dynamic_cast<Name*>(c->func)) {
                auto it = macros.find(nm->id);
                if (it != macros.end()) {
                    if (std::find(active.begin(), active.end(), nm->id) != active.end())
                        errConflict("宏 '" + nm->id + "' 不能递归调用自身（会无限展开）",
                                    c->line);
                    active.push_back(nm->id);
                    auto body = instantiate(it->second, c, depth);
                    AST* ex = nullptr;
                    if (body.size() == 1) {
                        if (auto* r = dynamic_cast<Return*>(body[0])) ex = r->value;
                        else if (auto* es = dynamic_cast<ExprStmt*>(body[0])) ex = es->value;
                    }
                    if (!ex)
                        errConflict("宏 '" + nm->id + "' 不能用作表达式（宏体不是单表达式）",
                                    c->line);
                    AST* res = expandNode(ex, depth + 1);   // 保留 active，直接递归报冲突
                    active.pop_back();
                    return res;
                }
            }
        }
        AST* out = cloneAST(n);
        if (!out) return nullptr;
        auto fs = out->fields();
        auto fts = out->fieldTypes();
        for (size_t i = 0; i < fs.size(); i++) {
            FieldValue v;
            if (!out->getField(fs[i], v)) continue;
            bool stmtField = i < fts.size() && (fts[i] == "stmt" || fts[i] == "stmt*");
            if (auto* p = std::get_if<AST*>(&v)) {
                AST* nv = stmtField ? expandNode(*p, depth + 1) : expandNode(*p, depth);
                out->setField(fs[i], FieldValue(nv));
            } else if (auto* pv = std::get_if<std::vector<AST*>>(&v)) {
                if (stmtField) {
                    expandStmts(*pv, depth + 1);
                    out->setField(fs[i], FieldValue(*pv));
                } else {
                    std::vector<AST*> ns;
                    for (auto* x : *pv) ns.push_back(expandNode(x, depth));
                    out->setField(fs[i], FieldValue(ns));
                }
            }
        }
        return out;
    };

    // 1) 收集宏定义；2) 从 AST 中移除 MacroDef（宏不生成运行时代码）
    std::function<void(AST*)> collect = [&](AST* n) {
        if (!n) return;
        if (auto* md = dynamic_cast<MacroDef*>(n)) {
            if (macros.count(md->name))
                errConflict(strfmt("宏 '", md->name, "' 重复定义（第 ",
                                   macros[md->name].line, " 行已定义）"), md->line);
            macros[md->name] = MacroInfo{md->name, paramsOf(md->args), md->body, md->line};
        }
        for (auto& f : n->fields()) {
            FieldValue v;
            if (!n->getField(f, v)) continue;
            if (auto* p = std::get_if<AST*>(&v)) collect(*p);
            else if (auto* pv = std::get_if<std::vector<AST*>>(&v)) {
                std::vector<AST*> kept;
                for (auto* c : *pv) {
                    if (dynamic_cast<MacroDef*>(c)) { collect(c); continue; }
                    collect(c);
                    kept.push_back(c);
                }
                if (kept.size() != pv->size()) n->setField(f, FieldValue(kept));
            }
        }
    };
    collect(mod);
    if (macros.empty()) return;

    // 3) 编译期展开全模块 AST（作用域分析之前，展开结果参与正常作用域解析）
    expandStmts(mod->body, 0);
}

// ---------------------------------------------------------------- UFCS 编译期脱糖
// x.f(a, b) → f(x, a, b)，仅当 f 是当前模块顶层函数（编译期词法判定）。
// 落成普通函数调用，零运行时反射、零方法名字符串扫描。
void Compiler::desugarUFCS(Module* mod) {
    using namespace ast;
    std::unordered_set<std::string> topFns;
    for (auto* s : mod->body)
        if (auto* fd = dynamic_cast<FunctionDef*>(s)) topFns.insert(fd->name);
    if (topFns.empty()) return;

    // 编译期标记调用点：x.f(...) 且 f 是模块顶层函数时打 ufcs 标记。
    // 运行期由 OP_LOAD_METHOD_SOFT 做「方法槽优先、全局函数兜底」：
    // 类方法 / extend 槽 / 内建方法全部按整数 uid 与类型 id 查表，不扫字符串，
    // 因此 `set.add`、`cordis.Context.plugin` 之类同名方法与顶层函数互不遮蔽。
    std::function<void(AST*)> visit = [&](AST* n) {
        if (!n) return;
        for (auto& f : n->fields()) {
            FieldValue v;
            if (!n->getField(f, v)) continue;
            if (auto* p = std::get_if<AST*>(&v)) {
                visit(*p);
            } else if (auto* pv = std::get_if<std::vector<AST*>>(&v)) {
                for (auto* x : *pv) visit(x);
            }
        }
        if (auto* c = dynamic_cast<Call*>(n)) {
            if (c->expandLast) return;   // *args 展开路径保持方法派发
            if (auto* at = dynamic_cast<Attribute*>(c->func))
                if (topFns.count(at->attr)) c->ufcs = true;
        }
    };
    for (auto* s : mod->body) visit(s);
}

// ---------------------------------------------------------------- 编译期展开冲突检查
// extend 扩展方法：同一目标类型重复注册、与已有类方法/内建方法同名时
// 编译期直接报「编译期展开冲突」，不静默落到已有方法分派上。
// 目标类型无法在编译期解析（如动态构造的类）时，由运行期 OP_SET_ATTRS 兜底拒绝覆盖。
void Compiler::checkExpansionConflicts(Module* mod) {
    struct ClassInfo {
        std::string name;
        std::unordered_map<std::string, int> methods;   // 方法名 -> 行号
        std::vector<std::string> bases;
    };
    std::unordered_map<std::string, ClassInfo> classes;
    for (auto* cn : mod->walk()) {
        auto* n = const_cast<AST*>(cn);
        if (auto* cd = dynamic_cast<ClassDef*>(n)) {
            ClassInfo ci;
            ci.name = cd->name;
            for (auto* st : cd->body)
                if (auto* fd = dynamic_cast<FunctionDef*>(st))
                    ci.methods[fd->name] = fd->line;
            for (auto* b : cd->bases)
                if (auto* bn = dynamic_cast<Name*>(b)) ci.bases.push_back(bn->id);
            classes[cd->name] = ci;
        } else if (auto* ide = dynamic_cast<InterfaceDef*>(n)) {
            ClassInfo ci;
            ci.name = ide->name;
            for (auto* st : ide->body)
                if (auto* fd = dynamic_cast<FunctionDef*>(st))
                    ci.methods[fd->name] = fd->line;
            classes.emplace(ide->name, ci);
        }
    }

    // 目标表达式的可读渲染（用于冲突文案与重复注册判定）
    std::function<std::string(AST*)> render = [&](AST* t) -> std::string {
        if (!t) return "";
        if (auto* nm = dynamic_cast<Name*>(t)) return nm->id;
        if (auto* at = dynamic_cast<Attribute*>(t)) {
            std::string b = render(at->value);
            return b.empty() ? "" : b + "." + at->attr;
        }
        if (auto* su = dynamic_cast<Subscript*>(t)) {
            std::string b = render(su->value), ix = render(su->index);
            return (b.empty() || ix.empty()) ? "" : b + "[" + ix + "]";
        }
        if (auto* c = dynamic_cast<Constant*>(t)) {
            if (auto* pi = std::get_if<int64_t>(&c->value)) return std::to_string(*pi);
            if (auto* ps = std::get_if<std::string>(&c->value)) return *ps;
            if (auto* pb = std::get_if<bool>(&c->value)) return *pb ? "True" : "False";
            return "None";
        }
        return "";
    };

    // 沿模块内类继承链查已有方法（返回所属类名与行号）
    std::function<bool(const std::string&, const std::string&,
                       std::unordered_set<std::string>&,
                       std::string&, int&)> lookupClassMethod;
    lookupClassMethod = [&](const std::string& cname, const std::string& mname,
                            std::unordered_set<std::string>& seen,
                            std::string& owner, int& mline) -> bool {
        if (!seen.insert(cname).second) return false;
        auto it = classes.find(cname);
        if (it == classes.end()) return false;
        auto mit = it->second.methods.find(mname);
        if (mit != it->second.methods.end()) {
            owner = cname;
            mline = mit->second;
            return true;
        }
        for (auto& b : it->second.bases)
            if (lookupClassMethod(b, mname, seen, owner, mline)) return true;
        return false;
    };

    // 同一目标类型（按目标表达式标识）→ 方法名 -> 首次注册行号
    std::unordered_map<std::string, std::unordered_map<std::string, int>> seenByType;
    for (auto* cn : mod->walk()) {
        auto* xd = dynamic_cast<ExtendDef*>(const_cast<AST*>(cn));
        if (!xd || xd->intoClass) continue;   // extension type 允许重开类型补充成员
        std::string label = render(xd->target);
        if (label.empty()) label = xd->target ? xd->target->clsName() : "<expr>";
        std::string key = render(xd->target);
        if (key.empty())
            key = "@" + std::to_string(xd->line) + ":" + std::to_string(xd->col);

        const ClassInfo* ci = nullptr;
        int btid = -1;
        if (auto* nm = dynamic_cast<Name*>(xd->target)) {
            auto cit = classes.find(nm->id);
            if (cit != classes.end()) ci = &cit->second;
            else btid = builtinTypeIdByName(nm->id);
        }

        for (auto* st : xd->body) {
            auto* fd = dynamic_cast<FunctionDef*>(st);
            if (!fd) continue;
            auto& mt = seenByType[key];
            auto pit = mt.find(fd->name);
            if (pit != mt.end())
                errConflict(strfmt("extend ", label, " 的方法 '", fd->name,
                                   "' 重复注册（第 ", pit->second, " 行已定义），不静默覆盖"),
                            fd->line);
            mt[fd->name] = fd->line;

            if (ci) {
                std::unordered_set<std::string> seen;
                std::string owner;
                int mline = 0;
                if (lookupClassMethod(ci->name, fd->name, seen, owner, mline))
                    errConflict(strfmt("extend ", label, " 定义的方法 '", fd->name,
                                       "' 与类 '", owner, "' 已有的方法同名（第 ", mline,
                                       " 行定义），不静默覆盖"), fd->line);
            } else if (btid >= 0) {
                if (builtinTypeHasMethod(btid, fd->name))
                    errConflict(strfmt("extend ", label, " 定义的方法 '", fd->name,
                                       "' 与内建类型 '", label, "' 的已有方法同名，不静默覆盖"),
                                fd->line);
            }
        }
    }
}

// ---------------------------------------------------------------- 模块编译
uint32_t Compiler::compileModuleSource(const std::string& src, const std::string& name) {
    Lexer lx(src, name);
    Parser p(lx.tokenize(), name);
    Module* mod = p.parseModule();

    // 编译期 AST→AST 卫生宏展开 + 冲突检查 + UFCS 脱糖（先于作用域分析与命名检查）
    expandMacros(mod);
    checkExpansionConflicts(mod);
    desugarUFCS(mod);

    // import 2 命名检查（导出面重名 / from-import 与作用域已有名冲突）
    {
        std::unordered_set<std::string> bound0;
        for (auto* s : mod->body) checkNameConflicts(s, bound0, 0);
    }

    FnCtx* prevRoot = rootCtx;
    auto savedAliases = typeAliases;   // 模块级别名表隔离，避免递归 import 互相污染
    FnCtx* ctx = buildCtxTree(mod);
    rootCtx = ctx;

    // 类型别名预收集：使 `type X = T` 在编译期对全模块可见（含先使用后定义）
    for (auto* cn : mod->walk()) {
        if (auto* ta = dynamic_cast<TypeAlias*>(const_cast<AST*>(cn)))
            typeAliases[ta->name] = ta->type;
    }

    // pass1：global 声明覆盖（自顶向下）
    std::function<void(FnCtx*)> passG = [&](FnCtx* c) {
        for (auto& gname : c->scope->globalDecl) {
            VarInfo vi;
            vi.kind = VarKind::Global;
            c->scope->vars[gname] = vi;
        }
        for (auto* ch : c->children) passG(ch);
    };
    passG(ctx);

    resolveScope(ctx);

    // 接口方法预收集（implements 检查用）
    for (auto* cn : mod->walk()) {
        auto* n = const_cast<AST*>(cn);
        if (auto* ide = dynamic_cast<InterfaceDef*>(n)) {
            std::vector<std::string> methods;
            for (auto* stmt : ide->body) {
                if (auto* fd = dynamic_cast<FunctionDef*>(stmt)) methods.push_back(fd->name);
            }
            interfaceMethods[ide->name] = methods;
        }
    }

    // import 预处理：注册模块（递归编译），避免代码生成期间 prog.funcs 增长。
    // 嵌套 import 会递归进入该函数，先保存/清空本层状态，退出时恢复。
    auto savedImportMap = std::move(importMapStorage);
    auto* savedPending = pendingImportMap;
    auto savedDirectBind = std::move(directModuleBind);
    auto savedDirectPkg = std::move(directModulePkg);
    importMapStorage.clear();
    directModuleBind.clear();
    directModulePkg.clear();
    pendingImportMap = nullptr;

    auto isRealModule = [&](uint32_t idx) {
        return idx < prog.modules.size() && prog.modules[idx].kind != IRMOD_BUILTIN;
    };

    for (auto* cn : mod->walk()) {
        auto* n = const_cast<AST*>(cn);
        if (auto* im = dynamic_cast<Import*>(n)) {
            for (auto* a : im->names) {
                if (auto* al = dynamic_cast<Alias*>(a)) {
                    // 点路径/相对路径模块的各级前缀也注册（import a.b 需要绑定顶层包 a，
                    // 并把子模块挂到父包命名空间上）。
                    for (auto& pfx : modulePrefixes(al->name))
                        registerModule(pfx, name, im->line);
                    importMapStorage[al] = registerModule(al->name, name, im->line);
                }
            }
        } else if (auto* imf = dynamic_cast<ImportFrom*>(n)) {
            size_t dots = 0;
            std::string rest;
            splitModuleDots(imf->module, dots, rest);
            if (dots > 0 && rest.empty()) {
                // from . import m / from .. import m：
                // 包自身可能没有 __init__.x；每个导入名优先解析为同目录/上跳目录下的子模块
                uint32_t pkgIdx = registerModule(imf->module, name, imf->line);
                bool pkgValid = isRealModule(pkgIdx);
                for (auto* a : imf->names) {
                    auto* al = dynamic_cast<Alias*>(a);
                    if (!al) continue;
                    if (al->name == "*") { importMapStorage[al] = pkgIdx; continue; }
                    std::string subName = imf->module + al->name;
                    uint32_t subIdx = registerModule(subName, name, imf->line);
                    if (isRealModule(subIdx)) {
                        directModuleBind[al] = subIdx;
                        if (pkgValid) directModulePkg[al] = pkgIdx;
                        importMapStorage[al] = subIdx;
                    } else {
                        importMapStorage[al] = pkgIdx;
                    }
                }
            } else {
                uint32_t midx = registerModule(imf->module, name, imf->line);
                for (auto* a : imf->names) {
                    auto* al = dynamic_cast<Alias*>(a);
                    if (!al) continue;
                    importMapStorage[a] = midx;
                    if (al->name == "*") continue;
                    // from pkg import sub：若 pkg 下的 sub 是真实子模块，直接绑定模块对象
                    // （与 Python 一致地自动导入子模块并挂到包命名空间）
                    if (imf->kind.empty() && dots == 0 && midx < prog.modules.size() &&
                        prog.modules[midx].kind == IRMOD_FILE) {
                        uint32_t subIdx = registerModule(imf->module + "." + al->name, name, imf->line);
                        if (isRealModule(subIdx)) {
                            directModuleBind[al] = subIdx;
                            directModulePkg[al] = midx;
                            importMapStorage[al] = subIdx;
                        }
                    }
                }
            }
        }
    }
    pendingImportMap = &importMapStorage;

    assignIRIndices(ctx);

    std::function<void(FnCtx*)> genAll = [&](FnCtx* c) {
        genFunction(c);
        for (auto* ch : c->children) genAll(ch);
    };
    genAll(ctx);

    pendingImportMap = savedPending;
    importMapStorage = std::move(savedImportMap);
    directModuleBind = std::move(savedDirectBind);
    directModulePkg = std::move(savedDirectPkg);
    uint32_t mainIdx = ctx->irIdx;
    rootCtx = prevRoot;
    typeAliases = savedAliases;
    return mainIdx;
}

// ---------------------------------------------------------------- 优化
void Compiler::optimize() {
    if (!opts.optimize) return;
    // 1) 跳转链合并：跳转目标是 JUMP 时直接指向链尾
    for (auto& f : prog.funcs) {
        auto& code = f.code;
        for (size_t ip = 0; ip < code.size();) {
            DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
            if (d.op == OP__COUNT) break;
            if (d.op == OP_JUMP || d.op == OP_JUMP_IF_FALSE || d.op == OP_JUMP_IF_TRUE ||
                d.op == OP_JUMP_IF_FALSE_OR_POP || d.op == OP_JUMP_IF_TRUE_OR_POP ||
                d.op == OP_FOR_ITER) {
                size_t opPos = ip + 1;   // i32 操作数位置
                int32_t rel = d.i32a;
                size_t target = opPos + 4 + rel;
                // 跟随纯 JUMP 链（限 64 步）
                for (int step = 0; step < 64 && target < code.size() && code[target] == OP_JUMP;) {
                    int32_t r2;
                    memcpy(&r2, &code[target + 1], 4);
                    target = target + 5 + r2;
                }
                int32_t newRel = (int32_t)((int64_t)target - (int64_t)(opPos + 4));
                if (newRel != rel) memcpy(&code[opPos], &newRel, 4);
            }
            ip += d.length;
        }
    }
    // 2) 常量池/名字池已在构建时去重
    // 注意：不做指令删除类优化（会破坏相对跳转偏移）
}

// ---------------------------------------------------------------- 入口
IRProgram Compiler::compileSource(const std::string& src, const std::string& sourceName) {
    prog = IRProgram{};
    opts.moduleNameCache.clear();
    opts.moduleCache.clear();
    modulePathCache.clear();
    directModuleBind.clear();
    directModulePkg.clear();
    curFile = sourceName;
    prog.source_name = sourceName;
    // exportMode：重名检查只针对导出面文件本身（被 import 的子模块不查）
    exportEntry = opts.exportMode ? sourceName : std::string();
    if (opts.sourceLog) opts.sourceLog->push_back(sourceName);
    uint32_t mainIdx = compileModuleSource(src, sourceName);
    prog.main_func = mainIdx;
    optimize();
    return std::move(prog);
}

IRProgram Compiler::compileFile(const std::string& path) {
    std::string src = opts.readFile(path);
    return compileSource(src, path);
}


// ==================== 推导式编译 ====================
// 收集循环目标中的所有绑定名（Name / Tuple / List 解包），对其中被 cell 化的变量
// 发 OP_RESET_CELL，使每轮迭代的 cell 独立（Python 3 语义）。
// FOR_ITER 成功时迭代器与 item 留在求值栈上；OP_RESET_CELL 只改写 cell 槽、
// 不触碰求值栈，故可安全插在 FOR_ITER 与 bindTargetStore 之间。
void Compiler::resetTargetCells(ast::AST* target, Gen& g) {
    std::vector<std::string> names;
    std::function<void(ast::AST*)> collect = [&](ast::AST* t) {
        if (!t) return;
        if (auto* nm = dynamic_cast<ast::Name*>(t)) { names.push_back(nm->id); return; }
        if (auto* tup = dynamic_cast<ast::Tuple*>(t)) { for (auto* e : tup->elts) collect(e); return; }
        if (auto* lst = dynamic_cast<ast::List*>(t)) { for (auto* e : lst->elts) collect(e); return; }
    };
    collect(target);
    for (auto& nm : names) {
        auto it = g.scope->vars.find(nm);
        if (it != g.scope->vars.end() && it->second.kind == VarKind::Cell) {
            emit(g, OP_RESET_CELL); emitU16(g, (uint16_t)it->second.index);
        }
    }
}

// 结构（单层）：
//   BUILD_LIST 0 → slot C；<iter> GET_ITER → slot I
// loop:
//   LOAD I; FOR_ITER end; STORE target
//   <ifs 失败 → JUMP loop>
//   LOAD C; LOAD_METHOD append; <elt>; CALL_METHOD 1; POP
//   JUMP loop
// end: LOAD C
// 多层生成器：内层作为外层 body 递归展开。
void Compiler::genCompLevel(Gen& g, const std::vector<AST*>& gens, size_t level,
                            AST* elt, uint8_t buildOp, const char* methodName,
                            const std::vector<AST*>& extraKeys) {
    auto* gen = dynamic_cast<Comprehension*>(gens[level]);
    if (!gen) err("推导式子句无效");
    bool last = level + 1 >= gens.size();

    genExpr(gen->iter, g, true);
    emit(g, OP_GET_ITER);
    // 迭代器直接留在求值栈上（与普通 for 循环一致）：FOR_ITER 成功时保留
    // 迭代器并压入 item，失败时弹出迭代器。绝不能每轮 LOAD_LOCAL 重复压入，
    // 否则迭代器在栈上不断累积，污染外层 CALL 的栈布局。
    size_t loopStart = g.code.size();
    size_t exitJmp = emitJump(g, OP_FOR_ITER);
    // 推导式是独立作用域（见 visitComp），循环变量是该作用域的私有局部变量，
    // 不泄漏到外层。若被体内 lambda 捕获，resolve 阶段已把它标为 Cell。
    // 每轮迭代先重置这些 cell（新 CellObj），使每个 lambda 捕获到独立的迭代值——
    // 这正是 Python 3 的 `[lambda: x for x in range(3)] == [0,1,2]` 语义；
    // 解包目标（如 `for a, b in pairs`）同样对其中每个 cell 变量重置。
    resetTargetCells(gen->target, g);
    bindTargetStore(gen->target, g);

    // ifs 过滤（失败 → 回到循环开始）
    std::vector<size_t> contJumps;
    for (auto* cond : gen->ifs) {
        genExpr(cond, g, true);
        contJumps.push_back(emitJump(g, OP_JUMP_IF_FALSE));
    }

    if (last) {
        emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)g.compContainerSlot);
        if (buildOp == OP_BUILD_DICT) {
            genExpr(extraKeys[0], g, true);
            genExpr(elt, g, true);
            emit(g, OP_STORE_INDEX);
        } else {
            emit(g, OP_LOAD_METHOD);
            emitU32(g, prog.addName(methodName));
            genExpr(elt, g, true);
            emit(g, OP_CALL_METHOD);
            emitU16(g, 1); emitU16(g, 0);
            emit(g, OP_POP);
        }
    } else {
        genCompLevel(g, gens, level + 1, elt, buildOp, methodName, extraKeys);
    }

    size_t contTarget = g.code.size();
    for (auto c : contJumps) patchTo(g, c, contTarget);
    size_t back = emitJump(g, OP_JUMP);
    patchTo(g, back, loopStart);
    patchTo(g, exitJmp, g.code.size());
}

// 生成器表达式：合成一个零参生成器函数，定义处立即调用得到生成器对象。
//   MAKE_FUNCTION <genexpr> 0 <nfree> <free names...>
//   CALL 0 0                       → 生成器对象（惰性，逐项 yield）
void Compiler::genGenExpr(ast::AST* node, Gen& g, bool needValue) {
    auto* gx = dynamic_cast<GenExpr*>(node);
    if (!gx || gx->generators.empty()) err("无效的生成器表达式", node->line);
    auto* ctx = findCtxFor(g.ctx, gx);
    if (!ctx) err("内部错误：找不到生成器表达式上下文", gx->line);
    emit(g, OP_MAKE_FUNCTION);
    emitU32(g, ctx->irIdx);
    emitU16(g, 0);   // 无默认值
    emitU16(g, (uint16_t)ctx->scope->freevars.size());
    for (auto& fv : ctx->scope->freevars) emitU32(g, prog.addName(fv));
    emit(g, OP_CALL); emitU16(g, 0); emitU16(g, 0);
    if (!needValue) emit(g, OP_POP);
}

// 函数体：逐层展开 for 子句，最内层 yield elt
void Compiler::genGenExprLevel(Gen& g, const std::vector<AST*>& gens, size_t level, AST* elt) {
    auto* gen = dynamic_cast<Comprehension*>(gens[level]);
    if (!gen) err("生成器表达式子句无效");
    bool last = level + 1 >= gens.size();

    genExpr(gen->iter, g, true);
    emit(g, OP_GET_ITER);
    size_t loopStart = g.code.size();
    size_t exitJmp = emitJump(g, OP_FOR_ITER);
    // 生成器表达式与推导式同为 Python 3 独立 cell 语义：
    // `list(lambda: i for i in range(3))` 应得 [0,1,2]，每轮重置循环目标的 cell。
    resetTargetCells(gen->target, g);
    bindTargetStore(gen->target, g);

    std::vector<size_t> contJumps;
    for (auto* cond : gen->ifs) {
        genExpr(cond, g, true);
        contJumps.push_back(emitJump(g, OP_JUMP_IF_FALSE));
    }

    if (last) {
        genExpr(elt, g, true);
        emit(g, OP_YIELD);
        emit(g, OP_POP);          // 丢弃 send 进来的值（本语言不支持 send）
    } else {
        genGenExprLevel(g, gens, level + 1, elt);
    }

    size_t contTarget = g.code.size();
    for (auto c : contJumps) patchTo(g, c, contTarget);
    patchTo(g, emitJump(g, OP_JUMP), loopStart);
    patchTo(g, exitJmp, g.code.size());
}

void Compiler::genGenExprBody(ast::AST* node, Gen& g) {
    auto* gx = dynamic_cast<GenExpr*>(node);
    if (!gx) return;
    genGenExprLevel(g, gx->generators, 0, gx->elt);
    IRConst nc; nc.type = KC_NONE;
    emit(g, OP_PUSH_CONST); emitU32(g, prog.addConst(nc));
    emit(g, OP_RETURN);
}

// 在父函数里创建并调用推导式子函数（独立作用域，循环变量可 cell 化）
void Compiler::emitCompCall(ast::AST* node, Gen& g, bool needValue) {
    auto* ctx = findCtxFor(g.ctx, node);
    if (!ctx) err("内部错误：找不到推导式上下文", node->line);
    emit(g, OP_MAKE_FUNCTION);
    emitU32(g, ctx->irIdx);
    emitU16(g, 0);   // 无默认值
    emitU16(g, (uint16_t)ctx->scope->freevars.size());
    for (auto& fv : ctx->scope->freevars) emitU32(g, prog.addName(fv));
    emit(g, OP_CALL); emitU16(g, 0); emitU16(g, 0);
    if (!needValue) emit(g, OP_POP);
}

// 推导式子函数体：建容器 → 展开循环 → 返回容器
void Compiler::genCompBody(ast::AST* node, Gen& g) {
    uint8_t buildOp;
    const char* method;
    AST* elt;
    std::vector<AST*> extraKeys;
    const std::vector<AST*>* gens = nullptr;
    if (auto* lc = dynamic_cast<ListComp*>(node)) {
        buildOp = OP_BUILD_LIST; method = "append"; elt = lc->elt; gens = &lc->generators;
    } else if (auto* sc = dynamic_cast<SetComp*>(node)) {
        buildOp = OP_BUILD_SET; method = "add"; elt = sc->elt; gens = &sc->generators;
    } else if (auto* dc = dynamic_cast<DictComp*>(node)) {
        buildOp = OP_BUILD_DICT; method = ""; elt = dc->value; gens = &dc->generators;
        extraKeys.push_back(dc->key);
    } else { err("无效的推导式", node->line); return; }
    emit(g, buildOp); emitU16(g, 0);
    int cSlot = g.scope->allocSlot();
    emit(g, OP_STORE_LOCAL); emitU16(g, (uint16_t)cSlot);
    int saved = g.compContainerSlot;
    g.compContainerSlot = cSlot;
    genCompLevel(g, *gens, 0, elt, buildOp, method, extraKeys);
    g.compContainerSlot = saved;
    emit(g, OP_LOAD_LOCAL); emitU16(g, (uint16_t)cSlot);
    emit(g, OP_RETURN);
}

void Compiler::genListComp(ast::AST* node, Gen& g, bool needValue) {
    emitCompCall(node, g, needValue);
}
void Compiler::genSetComp(ast::AST* node, Gen& g, bool needValue) {
    emitCompCall(node, g, needValue);
}
void Compiler::genDictComp(ast::AST* node, Gen& g, bool needValue) {
    emitCompCall(node, g, needValue);
}

} // namespace lax