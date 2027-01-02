// ast.h - x-lang AST 节点类体系（ast.AST / _fields / _field_types / Visitor）
#pragma once
#include "common.h"
#include <map>

namespace lax {
namespace ast {

class AST;
class Visitor;

// 统一字段值（供反射与 dump 使用）
struct FieldList;
struct FieldDict;
using FieldValue = std::variant<std::nullptr_t, AST*, std::vector<AST*>, std::string,
                                int64_t, double, bool, std::vector<std::string>,
                                std::vector<int64_t>, std::shared_ptr<FieldList>,
                                std::shared_ptr<FieldDict>>;
// 嵌套列表（外部语法节点字段可能是列表的列表/混合列表）
struct FieldList {
    std::vector<FieldValue> items;
};
// 嵌套字典（有序键值，外部语法节点的结构化字段）
struct FieldDict {
    std::vector<std::pair<std::string, FieldValue>> entries;
};

// 操作符枚举
enum BinOpType : int64_t {
    Add, Sub, Mult, Div, FloorDiv, Mod, Pow, LShift, RShift, BitOr, BitXor, BitAnd,
};
enum UnaryOpType : int64_t { UAdd, USub, Not, Invert };
enum CmpOpType : int64_t { Eq, NotEq, Lt, LtE, Gt, GtE, Is, IsNot, In, NotIn };
enum BoolOpType : int64_t { And, Or };

const char* binOpName(int64_t op);
const char* unaryOpName(int64_t op);
const char* cmpOpName(int64_t op);

// ---------------------------------------------------------------- AST 基类
class AST {
public:
    int line = 0, col = 0;
    int endLine = 0, endCol = 0;   // 节点覆盖范围的结束位置（1-based 码点列；由 parser 回填）
    virtual ~AST() = default;

    virtual const char* clsName() const = 0;            // 类名（如 "FunctionDef"）
    virtual void accept(Visitor& v) = 0;                // visitor 双分发
    virtual std::vector<std::string> fields() const = 0;       // _fields
    virtual std::vector<std::string> fieldTypes() const = 0;   // _field_types
    virtual std::vector<AST*> children() const = 0;            // 子节点（遍历用）

    // 统一字段访问（反射）
    virtual bool getField(const std::string& name, FieldValue& out) const = 0;
    virtual bool setField(const std::string& name, const FieldValue& v) = 0;

    std::string dump(int indent = 0) const;   // JSON 输出（lax ast 用）
    std::string repr() const;                 // Python 风格 repr
    std::vector<const AST*> walk() const;     // 深度优先收集所有节点
};

// ---------------------------------------------------------------- 节点定义
// 用 X 宏声明前向类型
#define LAX_AST_NODES(X) \
    X(Module) X(ExprStmt) X(Assign) X(AugAssign) X(AnnAssign) X(FunctionDef) \
    X(ClassDef) X(InterfaceDef) X(EnumDef) X(Return) X(Assert) X(For) X(While) \
    X(If) X(Match) X(MatchCase) X(Import) X(ImportFrom) X(Global) X(Nonlocal) \
    X(Pass) X(Break) X(Continue) X(Constant) X(Name) X(BinOp) X(UnaryOp) X(IncDec) \
    X(BoolOp) X(Compare) X(Call) X(Attribute) X(Subscript) X(Slice) X(Lambda) \
    X(IfExp) \
    X(List) X(Tuple) X(Set) X(Dict) X(ObjectLit) X(Yield) X(arguments) X(arg) \
    X(Alias) X(MatchValue) X(MatchSingleton) X(MatchSequence) X(MatchMapping) \
    X(MatchAs) X(MatchOr) X(MatchClass) X(Coalesce) \
    X(TypeAlias) X(TypeAssert) X(TypeNonNull) X(TypeQuery) X(Await) X(Go) \
    X(Defer) X(Select) X(SelectCase) X(ChanType) X(Switch) X(SwitchCase) \
    X(Labeled) X(ListComp) X(DictComp) X(SetComp) X(GenExpr) X(Comprehension) \
    X(Instanceof) X(ConceptDef) X(ConstexprDecl) X(XenCmdStmt) X(MacroDef) X(ExtendDef) \
    X(TypeName) X(TypeLiteral) X(TypeOptional) X(TypeUnion) X(TypeIntersect) \
    X(TypeKeyof) X(TypeConditional) X(TypeMapped) X(TypeInfer) X(TypeTemplate) X(TypeFunc) \
    X(ChanRecv) X(ChanSend) \
    X(BlockIfArm) X(BlockIfExp) X(MatchExp) X(TryExp) \
    X(AccessorDef) X(PropertyDef) X(SubscriptDef) \
    X(Try) X(ExceptHandler) X(Raise) X(With) X(WithItem) X(Del)

#define LAX_FWD(T) class T;
LAX_AST_NODES(LAX_FWD)
#undef LAX_FWD

// ---------------------------------------------------------------- 访问者
class Visitor {
public:
    virtual ~Visitor() = default;
    void visit(AST* n) { if (n) n->accept(*this); }
    void visit(const std::vector<AST*>& ns) { for (auto* n : ns) visit(n); }

    // 每个节点的默认实现（定义见文件末尾，需要完整类型）
#define LAX_VISIT_DEFAULT(T) virtual void visit##T(T& n);
    LAX_VISIT_DEFAULT(Module) LAX_VISIT_DEFAULT(ExprStmt) LAX_VISIT_DEFAULT(Assign)
    LAX_VISIT_DEFAULT(AugAssign) LAX_VISIT_DEFAULT(AnnAssign) LAX_VISIT_DEFAULT(FunctionDef)
    LAX_VISIT_DEFAULT(ClassDef) LAX_VISIT_DEFAULT(InterfaceDef) LAX_VISIT_DEFAULT(EnumDef)
    LAX_VISIT_DEFAULT(Return) LAX_VISIT_DEFAULT(Assert) LAX_VISIT_DEFAULT(For)
    LAX_VISIT_DEFAULT(While) LAX_VISIT_DEFAULT(If) LAX_VISIT_DEFAULT(Match)
    LAX_VISIT_DEFAULT(MatchCase) LAX_VISIT_DEFAULT(Import) LAX_VISIT_DEFAULT(ImportFrom)
    LAX_VISIT_DEFAULT(Global) LAX_VISIT_DEFAULT(Nonlocal) LAX_VISIT_DEFAULT(Pass)
    LAX_VISIT_DEFAULT(Break) LAX_VISIT_DEFAULT(Continue) LAX_VISIT_DEFAULT(Constant)
    LAX_VISIT_DEFAULT(Name) LAX_VISIT_DEFAULT(BinOp) LAX_VISIT_DEFAULT(UnaryOp)
    LAX_VISIT_DEFAULT(IncDec)
    LAX_VISIT_DEFAULT(BoolOp) LAX_VISIT_DEFAULT(Compare) LAX_VISIT_DEFAULT(Call)
    LAX_VISIT_DEFAULT(IfExp)
    LAX_VISIT_DEFAULT(Attribute) LAX_VISIT_DEFAULT(Subscript) LAX_VISIT_DEFAULT(Slice)
    LAX_VISIT_DEFAULT(Lambda) LAX_VISIT_DEFAULT(List) LAX_VISIT_DEFAULT(Tuple)
    LAX_VISIT_DEFAULT(Set) LAX_VISIT_DEFAULT(Dict) LAX_VISIT_DEFAULT(ObjectLit)
    LAX_VISIT_DEFAULT(Yield) LAX_VISIT_DEFAULT(arguments) LAX_VISIT_DEFAULT(arg)
    LAX_VISIT_DEFAULT(Alias) LAX_VISIT_DEFAULT(MatchValue) LAX_VISIT_DEFAULT(MatchSingleton)
    LAX_VISIT_DEFAULT(MatchSequence) LAX_VISIT_DEFAULT(MatchMapping)
    LAX_VISIT_DEFAULT(MatchAs) LAX_VISIT_DEFAULT(MatchOr) LAX_VISIT_DEFAULT(MatchClass)
    LAX_VISIT_DEFAULT(Coalesce)
    LAX_VISIT_DEFAULT(TypeAlias) LAX_VISIT_DEFAULT(TypeAssert) LAX_VISIT_DEFAULT(TypeNonNull)
    LAX_VISIT_DEFAULT(TypeQuery) LAX_VISIT_DEFAULT(Await) LAX_VISIT_DEFAULT(Go)
    LAX_VISIT_DEFAULT(Defer) LAX_VISIT_DEFAULT(Select) LAX_VISIT_DEFAULT(SelectCase)
    LAX_VISIT_DEFAULT(ChanType) LAX_VISIT_DEFAULT(Switch) LAX_VISIT_DEFAULT(SwitchCase)
    LAX_VISIT_DEFAULT(Labeled) LAX_VISIT_DEFAULT(ListComp) LAX_VISIT_DEFAULT(DictComp)
    LAX_VISIT_DEFAULT(SetComp) LAX_VISIT_DEFAULT(GenExpr) LAX_VISIT_DEFAULT(Comprehension)
    LAX_VISIT_DEFAULT(Instanceof) LAX_VISIT_DEFAULT(ConceptDef) LAX_VISIT_DEFAULT(ConstexprDecl)
    LAX_VISIT_DEFAULT(XenCmdStmt) LAX_VISIT_DEFAULT(MacroDef) LAX_VISIT_DEFAULT(ExtendDef)
    LAX_VISIT_DEFAULT(TypeName) LAX_VISIT_DEFAULT(TypeLiteral) LAX_VISIT_DEFAULT(TypeOptional)
    LAX_VISIT_DEFAULT(TypeUnion) LAX_VISIT_DEFAULT(TypeIntersect)
    LAX_VISIT_DEFAULT(TypeKeyof) LAX_VISIT_DEFAULT(TypeConditional) LAX_VISIT_DEFAULT(TypeMapped)
    LAX_VISIT_DEFAULT(TypeInfer) LAX_VISIT_DEFAULT(TypeTemplate) LAX_VISIT_DEFAULT(TypeFunc)
    LAX_VISIT_DEFAULT(ChanRecv) LAX_VISIT_DEFAULT(ChanSend)
    LAX_VISIT_DEFAULT(BlockIfArm) LAX_VISIT_DEFAULT(BlockIfExp)
    LAX_VISIT_DEFAULT(MatchExp) LAX_VISIT_DEFAULT(TryExp)
    LAX_VISIT_DEFAULT(AccessorDef) LAX_VISIT_DEFAULT(PropertyDef) LAX_VISIT_DEFAULT(SubscriptDef)
    LAX_VISIT_DEFAULT(Try) LAX_VISIT_DEFAULT(ExceptHandler) LAX_VISIT_DEFAULT(Raise)
    LAX_VISIT_DEFAULT(With) LAX_VISIT_DEFAULT(WithItem) LAX_VISIT_DEFAULT(Del)
    // 外部语法（PEG 等）产出的通用带位置节点
    virtual void visitGeneric(class GenericNode& n);
#undef LAX_VISIT_DEFAULT
};

// ---------------------------------------------------------------- 辅助宏
#define LAX_ACCEPT(ClassName)                      \
    void accept(::lax::ast::Visitor& v) override { v.visit##ClassName(*this); }

#define LAX_GETFIELD_BEGIN                          \
    bool getField(const std::string& n, FieldValue& o) const override {
#define LAX_GETFIELD(nm, member)                 \
    if (n == nm) { o = toFieldValue(member); return true; }
#define LAX_GETFIELD_END                             \
    (void)n; (void)o; return false;               \
}

#define LAX_SETFIELD_BEGIN                          \
    bool setField(const std::string& n, const FieldValue& v) override {
#define LAX_SETFIELD(nm, member)                 \
    if (n == nm) { assignField(member, v); return true; }
#define LAX_SETFIELD_END                             \
    (void)n; (void)v; return false;               \
}

// toFieldValue / assignField 重载
inline FieldValue toFieldValue(const FieldValue& v) { return v; }
inline void assignField(FieldValue& member, const FieldValue& v) { member = v; }
inline FieldValue toFieldValue(std::nullptr_t) { return nullptr; }
inline FieldValue toFieldValue(AST* p) { return p; }
inline FieldValue toFieldValue(const std::vector<AST*>& v) { return v; }
inline FieldValue toFieldValue(const std::string& s) { return s; }
inline FieldValue toFieldValue(const char* s) { return std::string(s); }
inline FieldValue toFieldValue(int64_t i) { return i; }
inline FieldValue toFieldValue(int i) { return (int64_t)i; }
inline FieldValue toFieldValue(bool b) { return b; }
inline FieldValue toFieldValue(double d) { return d; }
inline FieldValue toFieldValue(const std::vector<std::string>& v) { return v; }
inline FieldValue toFieldValue(const std::vector<int64_t>& v) { return v; }

template <typename T>
void assignField(T& member, const FieldValue& v) {
    using D = std::decay_t<T>;
    if (auto* p = std::get_if<D>(&v)) { member = *p; return; }
    if constexpr (std::is_assignable_v<T&, const std::string&>) {
        if (auto* s = std::get_if<std::string>(&v)) { member = *s; return; }
    }
    if constexpr (std::is_convertible_v<const int64_t&, T>) {
        if (auto* i = std::get_if<int64_t>(&v)) { member = (T)*i; return; }
    }
    if constexpr (std::is_convertible_v<const bool&, T>) {
        if (auto* b = std::get_if<bool>(&v)) { member = (T)*b; return; }
    }
    if constexpr (std::is_convertible_v<const double&, T>) {
        if (auto* d = std::get_if<double>(&v)) { member = (T)*d; return; }
    }
}
// AST* / vector<AST*> 直接匹配

// ---- 语句 ----
class Module : public AST {
public:
    std::vector<AST*> body;
    const char* clsName() const override { return "Module"; }
    LAX_ACCEPT(Module)
    std::vector<std::string> fields() const override { return {"body"}; }
    std::vector<std::string> fieldTypes() const override { return {"stmt*"}; }
    std::vector<AST*> children() const override { return body; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

class ExprStmt : public AST {
public:
    AST* value = nullptr;
    const char* clsName() const override { return "ExprStmt"; }
    LAX_ACCEPT(ExprStmt)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

class Assign : public AST {
public:
    std::vector<AST*> targets;
    AST* value = nullptr;
    std::vector<AST*> decorator_list;    // 字段属性（仅非空时参与 _fields）
    const char* clsName() const override { return "Assign"; }
    LAX_ACCEPT(Assign)
    std::vector<std::string> fields() const override {
        if (decorator_list.empty()) return {"targets", "value"};
        return {"targets", "value", "decorator_list"};
    }
    std::vector<std::string> fieldTypes() const override {
        if (decorator_list.empty()) return {"expr*", "expr"};
        return {"expr*", "expr", "expr*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = targets; c.push_back(value);
        c.insert(c.end(), decorator_list.begin(), decorator_list.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("targets", targets) LAX_GETFIELD("value", value)
    LAX_GETFIELD("decorator_list", decorator_list) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("targets", targets) LAX_SETFIELD("value", value)
    LAX_SETFIELD("decorator_list", decorator_list) LAX_SETFIELD_END
};

class AugAssign : public AST {
public:
    AST* target = nullptr;
    int64_t op = 0;   // BinOpType
    AST* value = nullptr;
    const char* clsName() const override { return "AugAssign"; }
    LAX_ACCEPT(AugAssign)
    std::vector<std::string> fields() const override { return {"target", "op", "value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "operator", "expr"}; }
    std::vector<AST*> children() const override { return {target, value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("target", target) LAX_GETFIELD("op", op)
    LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("target", target) LAX_SETFIELD("op", op)
    LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

class AnnAssign : public AST {
public:
    AST* target = nullptr;
    AST* annotation = nullptr;
    AST* value = nullptr;   // 可空
    std::vector<AST*> decorator_list;    // 字段属性（仅非空时参与 _fields）
    const char* clsName() const override { return "AnnAssign"; }
    LAX_ACCEPT(AnnAssign)
    std::vector<std::string> fields() const override {
        if (decorator_list.empty()) return {"target", "annotation", "value"};
        return {"target", "annotation", "value", "decorator_list"};
    }
    std::vector<std::string> fieldTypes() const override {
        if (decorator_list.empty()) return {"expr", "expr", "expr?"};
        return {"expr", "expr", "expr?", "expr*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (value) c = {target, annotation, value};
        else c = {target, annotation};
        c.insert(c.end(), decorator_list.begin(), decorator_list.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("target", target) LAX_GETFIELD("annotation", annotation)
    LAX_GETFIELD("value", value) LAX_GETFIELD("decorator_list", decorator_list) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("target", target) LAX_SETFIELD("annotation", annotation)
    LAX_SETFIELD("value", value) LAX_SETFIELD("decorator_list", decorator_list) LAX_SETFIELD_END
};

class arguments : public AST {
public:
    std::vector<AST*> args;       // arg*
    std::vector<AST*> defaults;   // expr*（与 args 尾部对齐）
    const char* clsName() const override { return "arguments"; }
    LAX_ACCEPT(arguments)
    std::vector<std::string> fields() const override { return {"args", "defaults"}; }
    std::vector<std::string> fieldTypes() const override { return {"arg*", "expr*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = args;
        c.insert(c.end(), defaults.begin(), defaults.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("args", args) LAX_GETFIELD("defaults", defaults) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("args", args) LAX_SETFIELD("defaults", defaults) LAX_SETFIELD_END
};

class arg : public AST {
public:
    std::string name;
    AST* annotation = nullptr;
    bool vararg = false;   // *args
    bool kwargs = false;   // **kwargs
    bool kwonly = false;   // * 之后的仅关键字参数
    std::string visibility;   // 参数属性：private/public/readonly
    const char* clsName() const override { return "arg"; }
    LAX_ACCEPT(arg)
    std::vector<std::string> fields() const override { return {"name", "annotation", "is_vararg"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "expr?", "bool"}; }
    std::vector<AST*> children() const override { return annotation ? std::vector<AST*>{annotation} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("annotation", annotation)
    LAX_GETFIELD("is_vararg", vararg) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("annotation", annotation)
    LAX_SETFIELD("is_vararg", vararg) LAX_SETFIELD_END
};

class FunctionDef : public AST {
public:
    std::string name;
    AST* args = nullptr;                 // arguments*
    AST* returns = nullptr;              // expr?
    std::vector<AST*> body;              // stmt*
    std::vector<AST*> decorator_list;    // expr*
    std::vector<std::string> type_params; // 泛型参数 <T, U>
    bool isAsync = false;                  // async def
    const char* clsName() const override { return "FunctionDef"; }
    LAX_ACCEPT(FunctionDef)
    std::vector<std::string> fields() const override {
        return {"name", "args", "returns", "body", "decorator_list", "type_params", "is_async"};
    }
    std::vector<std::string> fieldTypes() const override {
        return {"identifier", "arguments", "expr?", "stmt*", "expr*", "identifier*", "bool"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (args) c.push_back(args);
        if (returns) c.push_back(returns);
        c.insert(c.end(), body.begin(), body.end());
        c.insert(c.end(), decorator_list.begin(), decorator_list.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("args", args)
    LAX_GETFIELD("returns", returns) LAX_GETFIELD("body", body)
    LAX_GETFIELD("decorator_list", decorator_list) LAX_GETFIELD("type_params", type_params)
    LAX_GETFIELD("is_async", isAsync) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("args", args)
    LAX_SETFIELD("returns", returns) LAX_SETFIELD("body", body)
    LAX_SETFIELD("decorator_list", decorator_list) LAX_SETFIELD("type_params", type_params)
    LAX_SETFIELD("is_async", isAsync) LAX_SETFIELD_END
};

class ClassDef : public AST {
public:
    std::string name;
    std::vector<AST*> bases;             // expr*
    std::vector<AST*> body;              // stmt*
    std::vector<AST*> decorator_list;    // expr*
    std::vector<std::string> type_params;
    std::vector<std::string> implements;   // implements I1, I2
    AST* delegateBy = nullptr;             // Kotlin/Dart 委托：class C(B) by self.g
    const char* clsName() const override { return "ClassDef"; }
    LAX_ACCEPT(ClassDef)
    std::vector<std::string> fields() const override {
        return {"name", "bases", "body", "decorator_list", "type_params", "implements"};
    }
    std::vector<AST*> delegateChildren() const {
        std::vector<AST*> c;
        if (delegateBy) c.push_back(delegateBy);
        return c;
    }
    std::vector<std::string> fieldTypes() const override {
        return {"identifier", "expr*", "stmt*", "expr*", "identifier*", "identifier*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = bases;
        c.insert(c.end(), body.begin(), body.end());
        c.insert(c.end(), decorator_list.begin(), decorator_list.end());
        if (delegateBy) c.push_back(delegateBy);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("bases", bases)
    LAX_GETFIELD("body", body) LAX_GETFIELD("decorator_list", decorator_list)
    LAX_GETFIELD("type_params", type_params) LAX_GETFIELD("implements", implements) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("bases", bases)
    LAX_SETFIELD("body", body) LAX_SETFIELD("decorator_list", decorator_list)
    LAX_SETFIELD("type_params", type_params) LAX_SETFIELD("implements", implements) LAX_SETFIELD_END
};

class InterfaceDef : public AST {
public:
    std::string name;
    std::vector<AST*> body;   // stmt*（只有 FunctionDef 声明）
    const char* clsName() const override { return "InterfaceDef"; }
    LAX_ACCEPT(InterfaceDef)
    std::vector<std::string> fields() const override { return {"name", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "stmt*"}; }
    std::vector<AST*> children() const override { return body; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

class EnumDef : public AST {
public:
    std::string name;
    std::vector<AST*> body;   // stmt*（Assign 或 ExprStmt(name)）
    const char* clsName() const override { return "EnumDef"; }
    LAX_ACCEPT(EnumDef)
    std::vector<std::string> fields() const override { return {"name", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "stmt*"}; }
    std::vector<AST*> children() const override { return body; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

class Return : public AST {
public:
    AST* value = nullptr;
    const char* clsName() const override { return "Return"; }
    LAX_ACCEPT(Return)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr?"}; }
    std::vector<AST*> children() const override { return value ? std::vector<AST*>{value} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

class Assert : public AST {
public:
    AST* test = nullptr;
    AST* msg = nullptr;
    const char* clsName() const override { return "Assert"; }
    LAX_ACCEPT(Assert)
    std::vector<std::string> fields() const override { return {"test", "msg"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr?"}; }
    std::vector<AST*> children() const override {
        if (msg) return {test, msg};
        return {test};
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("test", test) LAX_GETFIELD("msg", msg) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("test", test) LAX_SETFIELD("msg", msg) LAX_SETFIELD_END
};

class For : public AST {
public:
    AST* target = nullptr;
    AST* iter = nullptr;
    std::vector<AST*> body;
    std::vector<AST*> orelse;   // 循环正常结束（未 break）时执行
    const char* clsName() const override { return "For"; }
    LAX_ACCEPT(For)
    std::vector<std::string> fields() const override { return {"target", "iter", "body", "orelse"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr", "stmt*", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{target, iter};
        c.insert(c.end(), body.begin(), body.end());
        c.insert(c.end(), orelse.begin(), orelse.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("target", target) LAX_GETFIELD("iter", iter)
    LAX_GETFIELD("body", body) LAX_GETFIELD("orelse", orelse) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("target", target) LAX_SETFIELD("iter", iter)
    LAX_SETFIELD("body", body) LAX_SETFIELD("orelse", orelse) LAX_SETFIELD_END
};

class While : public AST {
public:
    AST* test = nullptr;
    std::vector<AST*> body;
    std::vector<AST*> orelse;   // 循环正常结束（未 break）时执行
    const char* clsName() const override { return "While"; }
    LAX_ACCEPT(While)
    std::vector<std::string> fields() const override { return {"test", "body", "orelse"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "stmt*", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{test};
        c.insert(c.end(), body.begin(), body.end());
        c.insert(c.end(), orelse.begin(), orelse.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("test", test) LAX_GETFIELD("body", body)
    LAX_GETFIELD("orelse", orelse) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("test", test) LAX_SETFIELD("body", body)
    LAX_SETFIELD("orelse", orelse) LAX_SETFIELD_END
};

class If : public AST {
public:
    AST* test = nullptr;
    std::vector<AST*> body;
    std::vector<AST*> orelse;
    const char* clsName() const override { return "If"; }
    LAX_ACCEPT(If)
    std::vector<std::string> fields() const override { return {"test", "body", "orelse"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "stmt*", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{test};
        c.insert(c.end(), body.begin(), body.end());
        c.insert(c.end(), orelse.begin(), orelse.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("test", test) LAX_GETFIELD("body", body)
    LAX_GETFIELD("orelse", orelse) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("test", test) LAX_SETFIELD("body", body)
    LAX_SETFIELD("orelse", orelse) LAX_SETFIELD_END
};

class MatchCase : public AST {
public:
    AST* pattern = nullptr;
    AST* guard = nullptr;   // case p if cond:
    std::vector<AST*> body;
    const char* clsName() const override { return "MatchCase"; }
    LAX_ACCEPT(MatchCase)
    std::vector<std::string> fields() const override { return {"pattern", "guard", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"pattern", "expr?", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{pattern};
        if (guard) c.push_back(guard);
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("pattern", pattern) LAX_GETFIELD("guard", guard)
    LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("pattern", pattern) LAX_SETFIELD("guard", guard)
    LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

class Match : public AST {
public:
    AST* subject = nullptr;
    std::vector<AST*> cases;   // MatchCase*
    const char* clsName() const override { return "Match"; }
    LAX_ACCEPT(Match)
    std::vector<std::string> fields() const override { return {"subject", "cases"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "match_case*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{subject};
        c.insert(c.end(), cases.begin(), cases.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("subject", subject) LAX_GETFIELD("cases", cases) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("subject", subject) LAX_SETFIELD("cases", cases) LAX_SETFIELD_END
};

class Alias : public AST {
public:
    std::string name;
    std::string asname;
    const char* clsName() const override { return "Alias"; }
    LAX_ACCEPT(Alias)
    std::vector<std::string> fields() const override { return {"name", "asname"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "identifier?"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("asname", asname) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("asname", asname) LAX_SETFIELD_END
};

class Import : public AST {
public:
    std::vector<AST*> names;   // Alias*
    const char* clsName() const override { return "Import"; }
    LAX_ACCEPT(Import)
    std::vector<std::string> fields() const override { return {"names"}; }
    std::vector<std::string> fieldTypes() const override { return {"alias*"}; }
    std::vector<AST*> children() const override { return names; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("names", names) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("names", names) LAX_SETFIELD_END
};

class ImportFrom : public AST {
public:
    std::string module;
    std::vector<AST*> names;   // Alias*
    // 非空表示 Swift 风格选择性导入 `import kind module.symbol`（空 = 普通 from-import）
    std::string kind;
    const char* clsName() const override { return "ImportFrom"; }
    LAX_ACCEPT(ImportFrom)
    std::vector<std::string> fields() const override { return {"module", "names", "kind"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "alias*", "identifier"}; }
    std::vector<AST*> children() const override { return names; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("module", module) LAX_GETFIELD("names", names) LAX_GETFIELD("kind", kind) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("module", module) LAX_SETFIELD("names", names) LAX_SETFIELD("kind", kind) LAX_SETFIELD_END
};

class Global : public AST {
public:
    std::vector<std::string> names;
    const char* clsName() const override { return "Global"; }
    LAX_ACCEPT(Global)
    std::vector<std::string> fields() const override { return {"names"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier*"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("names", names) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("names", names) LAX_SETFIELD_END
};

class Nonlocal : public AST {
public:
    std::vector<std::string> names;
    const char* clsName() const override { return "Nonlocal"; }
    LAX_ACCEPT(Nonlocal)
    std::vector<std::string> fields() const override { return {"names"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier*"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("names", names) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("names", names) LAX_SETFIELD_END
};

#define LAX_SIMPLE_STMT(T)                                          \
    class T : public AST {                                          \
    public:                                                         \
        const char* clsName() const override { return #T; }         \
        LAX_ACCEPT(T)                                               \
        std::vector<std::string> fields() const override { return {}; } \
        std::vector<std::string> fieldTypes() const override { return {}; } \
        std::vector<AST*> children() const override { return {}; }  \
        LAX_GETFIELD_BEGIN LAX_GETFIELD_END                          \
        LAX_SETFIELD_BEGIN LAX_SETFIELD_END                          \
    };
LAX_SIMPLE_STMT(Pass)
#undef LAX_SIMPLE_STMT

// Break/Continue 支持标签（break outer）
class Break : public AST {
public:
    std::string label;
    const char* clsName() const override { return "Break"; }
    LAX_ACCEPT(Break)
    std::vector<std::string> fields() const override { return {"label"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier?"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("label", label) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("label", label) LAX_SETFIELD_END
};

class Continue : public AST {
public:
    std::string label;
    const char* clsName() const override { return "Continue"; }
    LAX_ACCEPT(Continue)
    std::vector<std::string> fields() const override { return {"label"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier?"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("label", label) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("label", label) LAX_SETFIELD_END
};

// ---- 异常处理 ----
class ExceptHandler : public AST {
public:
    AST* type = nullptr;        // 类型表达式，nullptr = 裸 except
    std::string name;           // as 绑定的变量名（空 = 不绑定）
    std::vector<AST*> body;
    const char* clsName() const override { return "ExceptHandler"; }
    LAX_ACCEPT(ExceptHandler)
    std::vector<std::string> fields() const override { return {"type", "name", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr?", "identifier", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (type) c.push_back(type);
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("type", type) LAX_GETFIELD("name", name)
    LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("type", type) LAX_SETFIELD("name", name)
    LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

class Try : public AST {
public:
    std::vector<AST*> body;
    std::vector<AST*> handlers;   // ExceptHandler*
    std::vector<AST*> orelse;
    std::vector<AST*> finalbody;
    const char* clsName() const override { return "Try"; }
    LAX_ACCEPT(Try)
    std::vector<std::string> fields() const override {
        return {"body", "handlers", "orelse", "finalbody"};
    }
    std::vector<std::string> fieldTypes() const override {
        return {"stmt*", "excepthandler*", "stmt*", "stmt*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        c.insert(c.end(), body.begin(), body.end());
        c.insert(c.end(), handlers.begin(), handlers.end());
        c.insert(c.end(), orelse.begin(), orelse.end());
        c.insert(c.end(), finalbody.begin(), finalbody.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("body", body) LAX_GETFIELD("handlers", handlers)
    LAX_GETFIELD("orelse", orelse) LAX_GETFIELD("finalbody", finalbody) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("body", body) LAX_SETFIELD("handlers", handlers)
    LAX_SETFIELD("orelse", orelse) LAX_SETFIELD("finalbody", finalbody) LAX_SETFIELD_END
};

class Raise : public AST {
public:
    AST* exc = nullptr;         // 抛出的表达式，nullptr = 裸 raise（重新抛出）
    AST* cause = nullptr;       // from cause（预留）
    const char* clsName() const override { return "Raise"; }
    LAX_ACCEPT(Raise)
    std::vector<std::string> fields() const override { return {"exc", "cause"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr?", "expr?"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (exc) c.push_back(exc);
        if (cause) c.push_back(cause);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("exc", exc) LAX_GETFIELD("cause", cause) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("exc", exc) LAX_SETFIELD("cause", cause) LAX_SETFIELD_END
};

// 上下文管理器条目：`with EXPR as TARGET`
class WithItem : public AST {
public:
    AST* context = nullptr;     // 上下文管理器表达式
    AST* target = nullptr;      // as 绑定的目标，nullptr = 不绑定
    const char* clsName() const override { return "WithItem"; }
    LAX_ACCEPT(WithItem)
    std::vector<std::string> fields() const override { return {"context", "target"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr?"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{context};
        if (target) c.push_back(target);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("context", context) LAX_GETFIELD("target", target)
    LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("context", context) LAX_SETFIELD("target", target)
    LAX_SETFIELD_END
};

class With : public AST {
public:
    std::vector<AST*> items;    // WithItem*
    std::vector<AST*> body;
    const char* clsName() const override { return "With"; }
    LAX_ACCEPT(With)
    std::vector<std::string> fields() const override { return {"items", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"withitem*", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        c.insert(c.end(), items.begin(), items.end());
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("items", items) LAX_GETFIELD("body", body)
    LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("items", items) LAX_SETFIELD("body", body)
    LAX_SETFIELD_END
};

// 删除语句：`del a` / `del obj.attr` / `del obj[key]`，可逗号分隔多个目标
class Del : public AST {
public:
    std::vector<AST*> targets;   // Name / Attribute / Subscript
    const char* clsName() const override { return "Del"; }
    LAX_ACCEPT(Del)
    std::vector<std::string> fields() const override { return {"targets"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr*"}; }
    std::vector<AST*> children() const override { return targets; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("targets", targets) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("targets", targets) LAX_SETFIELD_END
};

// ---- 表达式 ----
class Constant : public AST {
public:
    FieldValue value;   // nullptr / int64 / double / string / bool
    const char* clsName() const override { return "Constant"; }
    LAX_ACCEPT(Constant)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"constant"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

class Name : public AST {
public:
    std::string id;
    const char* clsName() const override { return "Name"; }
    LAX_ACCEPT(Name)
    std::vector<std::string> fields() const override { return {"id"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("id", id) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("id", id) LAX_SETFIELD_END
};

class BinOp : public AST {
public:
    AST* left = nullptr;
    int64_t op = 0;
    AST* right = nullptr;
    const char* clsName() const override { return "BinOp"; }
    LAX_ACCEPT(BinOp)
    std::vector<std::string> fields() const override { return {"left", "op", "right"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "operator", "expr"}; }
    std::vector<AST*> children() const override { return {left, right}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("left", left) LAX_GETFIELD("op", op)
    LAX_GETFIELD("right", right) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("left", left) LAX_SETFIELD("op", op)
    LAX_SETFIELD("right", right) LAX_SETFIELD_END
};

class UnaryOp : public AST {
public:
    int64_t op = 0;   // UnaryOpType
    AST* operand = nullptr;
    const char* clsName() const override { return "UnaryOp"; }
    LAX_ACCEPT(UnaryOp)
    std::vector<std::string> fields() const override { return {"op", "operand"}; }
    std::vector<std::string> fieldTypes() const override { return {"operator", "expr"}; }
    std::vector<AST*> children() const override { return {operand}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("op", op) LAX_GETFIELD("operand", operand) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("op", op) LAX_SETFIELD("operand", operand) LAX_SETFIELD_END
};

// 自增/自减：++x / --x / x++ / x--（作用于 Name / Attribute / Subscript）
class IncDec : public AST {
public:
    AST* target = nullptr;
    bool prefix = false;   // true: 前缀（返回新值）；false: 后缀（返回旧值）
    bool inc = true;       // true: ++；false: --
    const char* clsName() const override { return "IncDec"; }
    LAX_ACCEPT(IncDec)
    std::vector<std::string> fields() const override { return {"prefix", "inc", "target"}; }
    std::vector<std::string> fieldTypes() const override { return {"bool", "bool", "expr"}; }
    std::vector<AST*> children() const override { return {target}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("prefix", prefix) LAX_GETFIELD("inc", inc)
        LAX_GETFIELD("target", target) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("prefix", prefix) LAX_SETFIELD("inc", inc)
        LAX_SETFIELD("target", target) LAX_SETFIELD_END
};

class BoolOp : public AST {
public:
    int64_t op = 0;   // BoolOpType
    std::vector<AST*> values;
    const char* clsName() const override { return "BoolOp"; }
    LAX_ACCEPT(BoolOp)
    std::vector<std::string> fields() const override { return {"op", "values"}; }
    std::vector<std::string> fieldTypes() const override { return {"boolop", "expr*"}; }
    std::vector<AST*> children() const override { return values; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("op", op) LAX_GETFIELD("values", values) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("op", op) LAX_SETFIELD("values", values) LAX_SETFIELD_END
};

// 块表达式的分支：if <test> : <body>（elif 链的每一段）
// Swift 风格属性访问器：get / set / willSet / didSet
class AccessorDef : public AST {
public:
    std::string kind;    // "get" / "set" / "willSet" / "didSet"
    std::string param;   // set/willSet/didSet 的参数名（空 = 默认名）
    std::vector<AST*> body;
    const char* clsName() const override { return "AccessorDef"; }
    LAX_ACCEPT(AccessorDef)
    std::vector<std::string> fields() const override { return {"kind", "param", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "identifier", "stmt*"}; }
    std::vector<AST*> children() const override { return body; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("kind", kind) LAX_GETFIELD("param", param)
    LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("kind", kind) LAX_SETFIELD("param", param)
    LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

// Swift 风格属性（类体内，x-lang 特化为缩进块语法）：
//   x = 0:            → 存储属性 + willSet/didSet 观察器
//       willSet(v): ...
//       didSet(old): ...
//   x:                → 计算属性（get 必需，set 可选）
//       get: ...
//       set(v): ...
// 配合字段装饰器（非元数据装饰器）即属性包装器：@Ctx() x = 0
class PropertyDef : public AST {
public:
    std::string name;
    AST* annotation = nullptr;   // 可空（x: T = 0: 形式）
    AST* initValue = nullptr;    // 可空（计算属性无初值）
    std::vector<AST*> accessors; // AccessorDef*
    std::vector<AST*> decorator_list; // 属性包装器（非元数据装饰器）
    const char* clsName() const override { return "PropertyDef"; }
    LAX_ACCEPT(PropertyDef)
    std::vector<std::string> fields() const override {
        return {"name", "annotation", "initValue", "accessors", "decorator_list"};
    }
    std::vector<std::string> fieldTypes() const override {
        return {"identifier", "expr?", "expr?", "accessor*", "expr*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (annotation) c.push_back(annotation);
        if (initValue) c.push_back(initValue);
        c.insert(c.end(), accessors.begin(), accessors.end());
        c.insert(c.end(), decorator_list.begin(), decorator_list.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("annotation", annotation)
    LAX_GETFIELD("initValue", initValue) LAX_GETFIELD("accessors", accessors)
    LAX_GETFIELD("decorator_list", decorator_list) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("annotation", annotation)
    LAX_SETFIELD("initValue", initValue) LAX_SETFIELD("accessors", accessors)
    LAX_SETFIELD("decorator_list", decorator_list) LAX_SETFIELD_END
};

// Swift 风格下标：subscript(i): get: ... / set(v): ...（或直接块 = 只读 get）
class SubscriptDef : public AST {
public:
    AST* params = nullptr;       // arguments*
    std::vector<AST*> accessors; // AccessorDef*（空 = 直接块，即只读 get，存入 body0）
    const char* clsName() const override { return "SubscriptDef"; }
    LAX_ACCEPT(SubscriptDef)
    std::vector<std::string> fields() const override { return {"params", "accessors"}; }
    std::vector<std::string> fieldTypes() const override { return {"arguments", "accessor*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (params) c.push_back(params);
        c.insert(c.end(), accessors.begin(), accessors.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("params", params) LAX_GETFIELD("accessors", accessors) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("params", params) LAX_SETFIELD("accessors", accessors) LAX_SETFIELD_END
};

class BlockIfArm : public AST {
public:
    AST* test = nullptr;
    std::vector<AST*> body;
    const char* clsName() const override { return "BlockIfArm"; }
    LAX_ACCEPT(BlockIfArm)
    std::vector<std::string> fields() const override { return {"test", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{test};
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("test", test) LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("test", test) LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

// 块 if 表达式（if/elif/else 以块形式作为表达式取值）：
//   x = if a: <block> elif b: <block> else: <block>
// 值 = 所选中分支最后一个表达式语句的值（其余语句照常执行；无 else 且全不匹配时为 None）
class BlockIfExp : public AST {
public:
    std::vector<AST*> arms;   // BlockIfArm*
    std::vector<AST*> orelse;
    const char* clsName() const override { return "BlockIfExp"; }
    LAX_ACCEPT(BlockIfExp)
    std::vector<std::string> fields() const override { return {"arms", "orelse"}; }
    std::vector<std::string> fieldTypes() const override { return {"block_if_arm*", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = arms;
        c.insert(c.end(), orelse.begin(), orelse.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("arms", arms) LAX_GETFIELD("orelse", orelse) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("arms", arms) LAX_SETFIELD("orelse", orelse) LAX_SETFIELD_END
};

// 块 when/match 表达式：
//   x = when subj: <INDENT case p: <block> DEDENT>
// 值 = 匹配分支最后一个表达式语句的值（未匹配时为 None）
class MatchExp : public AST {
public:
    AST* subject = nullptr;
    std::vector<AST*> cases;   // MatchCase*
    const char* clsName() const override { return "MatchExp"; }
    LAX_ACCEPT(MatchExp)
    std::vector<std::string> fields() const override { return {"subject", "cases"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "match_case*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{subject};
        c.insert(c.end(), cases.begin(), cases.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("subject", subject) LAX_GETFIELD("cases", cases) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("subject", subject) LAX_SETFIELD("cases", cases) LAX_SETFIELD_END
};

// 块 try 表达式：
//   x = try: <block> except E as e: <block> else: <block> finally: <block>
// 值 = 正常路径（body 或 else）或命中的 except 分支最后一个表达式语句的值
class TryExp : public AST {
public:
    std::vector<AST*> body;
    std::vector<AST*> handlers;   // ExceptHandler*
    std::vector<AST*> orelse;
    std::vector<AST*> finalbody;
    const char* clsName() const override { return "TryExp"; }
    LAX_ACCEPT(TryExp)
    std::vector<std::string> fields() const override {
        return {"body", "handlers", "orelse", "finalbody"};
    }
    std::vector<std::string> fieldTypes() const override {
        return {"stmt*", "excepthandler*", "stmt*", "stmt*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        c.insert(c.end(), body.begin(), body.end());
        c.insert(c.end(), handlers.begin(), handlers.end());
        c.insert(c.end(), orelse.begin(), orelse.end());
        c.insert(c.end(), finalbody.begin(), finalbody.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("body", body) LAX_GETFIELD("handlers", handlers)
    LAX_GETFIELD("orelse", orelse) LAX_GETFIELD("finalbody", finalbody) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("body", body) LAX_SETFIELD("handlers", handlers)
    LAX_SETFIELD("orelse", orelse) LAX_SETFIELD("finalbody", finalbody) LAX_SETFIELD_END
};

class IfExp : public AST {
public:
    AST* body = nullptr;      // 条件为真时的取值
    AST* test = nullptr;      // 条件表达式
    AST* orelse = nullptr;    // 条件为假时的取值
    const char* clsName() const override { return "IfExp"; }
    LAX_ACCEPT(IfExp)
    std::vector<std::string> fields() const override { return {"body", "test", "orelse"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr", "expr"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{body, test};
        if (orelse) c.push_back(orelse);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("body", body) LAX_GETFIELD("test", test)
    LAX_GETFIELD("orelse", orelse) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("body", body) LAX_SETFIELD("test", test)
    LAX_SETFIELD("orelse", orelse) LAX_SETFIELD_END
};

class Compare : public AST {
public:
    AST* left = nullptr;
    std::vector<int64_t> ops;      // CmpOpType*
    std::vector<AST*> comparators;
    const char* clsName() const override { return "Compare"; }
    LAX_ACCEPT(Compare)
    std::vector<std::string> fields() const override { return {"left", "ops", "comparators"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "cmpop*", "expr*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{left};
        c.insert(c.end(), comparators.begin(), comparators.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("left", left) LAX_GETFIELD("ops", ops)
    LAX_GETFIELD("comparators", comparators) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("left", left) LAX_SETFIELD("ops", ops)
    LAX_SETFIELD("comparators", comparators) LAX_SETFIELD_END
};

class Call : public AST {
public:
    AST* func = nullptr;
    std::vector<AST*> args;          // 位置参数
    std::vector<std::string> kw_names;   // 关键字参数名
    std::vector<AST*> kw_values;         // 关键字参数值
    bool expandLast = false;             // 最后一个位置参数是 *展开
    bool optional = false;               // 可选链调用 f?(...)（空值短路）
    bool ufcs = false;                   // 编译期标记：x.f(...) 且 f 为顶层函数，方法槽优先、全局函数兜底
    const char* clsName() const override { return "Call"; }
    LAX_ACCEPT(Call)
    std::vector<std::string> fields() const override { return {"func", "args", "kw_names", "kw_values"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr*", "identifier*", "expr*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{func};
        c.insert(c.end(), args.begin(), args.end());
        c.insert(c.end(), kw_values.begin(), kw_values.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("func", func) LAX_GETFIELD("args", args)
    LAX_GETFIELD("kw_names", kw_names) LAX_GETFIELD("kw_values", kw_values)
    LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("func", func) LAX_SETFIELD("args", args)
    LAX_SETFIELD("kw_names", kw_names) LAX_SETFIELD("kw_values", kw_values)
    LAX_SETFIELD_END
};

class Attribute : public AST {
public:
    AST* value = nullptr;
    std::string attr;
    bool optional = false;   // 可选链访问 a?.b（a 为 None 时短路为 None）
    const char* clsName() const override { return "Attribute"; }
    LAX_ACCEPT(Attribute)
    std::vector<std::string> fields() const override { return {"value", "attr"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "identifier"}; }
    std::vector<AST*> children() const override { return {value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD("attr", attr) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD("attr", attr) LAX_SETFIELD_END
};

class Subscript : public AST {
public:
    AST* value = nullptr;
    AST* index = nullptr;
    bool optional = false;   // 可选链下标 a?[i] / a?.[i]
    const char* clsName() const override { return "Subscript"; }
    LAX_ACCEPT(Subscript)
    std::vector<std::string> fields() const override { return {"value", "index"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr"}; }
    std::vector<AST*> children() const override { return {value, index}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD("index", index) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD("index", index) LAX_SETFIELD_END
};

// 空值合并 a ?? b（仅当左值为 None 时取右值；短路求值）
class Coalesce : public AST {
public:
    AST* left = nullptr;
    AST* right = nullptr;
    const char* clsName() const override { return "Coalesce"; }
    LAX_ACCEPT(Coalesce)
    std::vector<std::string> fields() const override { return {"left", "right"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr"}; }
    std::vector<AST*> children() const override { return {left, right}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("left", left) LAX_GETFIELD("right", right) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("left", left) LAX_SETFIELD("right", right) LAX_SETFIELD_END
};

class Slice : public AST {
public:
    AST* lower = nullptr;
    AST* upper = nullptr;
    AST* step = nullptr;
    const char* clsName() const override { return "Slice"; }
    LAX_ACCEPT(Slice)
    std::vector<std::string> fields() const override { return {"lower", "upper", "step"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr?", "expr?", "expr?"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (lower) c.push_back(lower);
        if (upper) c.push_back(upper);
        if (step) c.push_back(step);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("lower", lower) LAX_GETFIELD("upper", upper)
    LAX_GETFIELD("step", step) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("lower", lower) LAX_SETFIELD("upper", upper)
    LAX_SETFIELD("step", step) LAX_SETFIELD_END
};

class Lambda : public AST {
public:
    AST* args = nullptr;   // arguments*
    AST* body = nullptr;   // expr
    const char* clsName() const override { return "Lambda"; }
    LAX_ACCEPT(Lambda)
    std::vector<std::string> fields() const override { return {"args", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"arguments", "expr"}; }
    std::vector<AST*> children() const override { return {args, body}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("args", args) LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("args", args) LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

#define LAX_SEQ_EXPR(T, field, ftype)                               \
    class T : public AST {                                          \
    public:                                                         \
        std::vector<AST*> field;                                    \
        const char* clsName() const override { return #T; }         \
        LAX_ACCEPT(T)                                               \
        std::vector<std::string> fields() const override { return {#field}; } \
        std::vector<std::string> fieldTypes() const override { return {ftype}; } \
        std::vector<AST*> children() const override { return field; } \
        LAX_GETFIELD_BEGIN LAX_GETFIELD(#field, field) LAX_GETFIELD_END \
        LAX_SETFIELD_BEGIN LAX_SETFIELD(#field, field) LAX_SETFIELD_END \
    };
LAX_SEQ_EXPR(List, elts, "expr*")
LAX_SEQ_EXPR(Tuple, elts, "expr*")
LAX_SEQ_EXPR(Set, elts, "expr*")
#undef LAX_SEQ_EXPR

class Dict : public AST {
public:
    // keys[i] 为 nullptr 表示该条目是 ** 展开（values[i] 为被展开的映射）。
    std::vector<AST*> keys;
    std::vector<AST*> values;
    const char* clsName() const override { return "Dict"; }
    LAX_ACCEPT(Dict)
    std::vector<std::string> fields() const override { return {"keys", "values"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr*", "expr*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        for (auto* k : keys) if (k) c.push_back(k);
        for (auto* v : values) if (v) c.push_back(v);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("keys", keys) LAX_GETFIELD("values", values) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("keys", keys) LAX_SETFIELD("values", values) LAX_SETFIELD_END
};

// 对象字面量 Object { key: value, ... } —— key 为裸标识符
class ObjectLit : public AST {
public:
    std::vector<std::string> names;
    std::vector<AST*> values;
    const char* clsName() const override { return "ObjectLit"; }
    LAX_ACCEPT(ObjectLit)
    std::vector<std::string> fields() const override { return {"names", "values"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier*", "expr*"}; }
    std::vector<AST*> children() const override { return values; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("names", names) LAX_GETFIELD("values", values) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("names", names) LAX_SETFIELD("values", values) LAX_SETFIELD_END
};

class Yield : public AST {
public:
    AST* value = nullptr;
    const char* clsName() const override { return "Yield"; }
    LAX_ACCEPT(Yield)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr?"}; }
    std::vector<AST*> children() const override { return value ? std::vector<AST*>{value} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

// ---- match 模式 ----
class MatchValue : public AST {
public:
    AST* value = nullptr;   // 字面量或表达式
    const char* clsName() const override { return "MatchValue"; }
    LAX_ACCEPT(MatchValue)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

class MatchSingleton : public AST {
public:
    std::string value;   // "True" / "False" / "None"
    const char* clsName() const override { return "MatchSingleton"; }
    LAX_ACCEPT(MatchSingleton)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"singleton"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

class MatchSequence : public AST {
public:
    std::vector<AST*> patterns;
    const char* clsName() const override { return "MatchSequence"; }
    LAX_ACCEPT(MatchSequence)
    std::vector<std::string> fields() const override { return {"patterns"}; }
    std::vector<std::string> fieldTypes() const override { return {"pattern*"}; }
    std::vector<AST*> children() const override { return patterns; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("patterns", patterns) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("patterns", patterns) LAX_SETFIELD_END
};

class MatchMapping : public AST {
public:
    std::vector<AST*> keys;      // Constant* (字符串键)
    std::vector<AST*> patterns;
    std::string rest;            // **rest 剩余绑定名（空表示未声明）
    const char* clsName() const override { return "MatchMapping"; }
    LAX_ACCEPT(MatchMapping)
    std::vector<std::string> fields() const override { return {"keys", "patterns", "rest"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr*", "pattern*", "identifier?"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = keys;
        c.insert(c.end(), patterns.begin(), patterns.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("keys", keys) LAX_GETFIELD("patterns", patterns)
    LAX_GETFIELD("rest", rest) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("keys", keys) LAX_SETFIELD("patterns", patterns)
    LAX_SETFIELD("rest", rest) LAX_SETFIELD_END
};

class MatchClass : public AST {
public:
    std::string className;               // 类名
    std::vector<AST*> patterns;          // 位置参数模式
    std::vector<std::string> kwNames;    // 关键字参数名
    std::vector<AST*> kwPatterns;        // 关键字参数模式
    const char* clsName() const override { return "MatchClass"; }
    LAX_ACCEPT(MatchClass)
    std::vector<std::string> fields() const override {
        // 必须和下面 GETFIELD/SETFIELD 的名字一致（都是 "class"），
        // 否则 dump / 反射按 fields() 取字段时拿不到类名。
        return {"class", "patterns", "kw_names", "kw_patterns"};
    }
    std::vector<std::string> fieldTypes() const override {
        return {"identifier", "expr*", "identifier*", "expr*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = patterns;
        c.insert(c.end(), kwPatterns.begin(), kwPatterns.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("class", className)
    LAX_GETFIELD("patterns", patterns) LAX_GETFIELD("kw_names", kwNames)
    LAX_GETFIELD("kw_patterns", kwPatterns) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("class", className)
    LAX_SETFIELD("patterns", patterns) LAX_SETFIELD("kw_names", kwNames)
    LAX_SETFIELD("kw_patterns", kwPatterns) LAX_SETFIELD_END
};

class MatchAs : public AST {
public:
    AST* pattern = nullptr;   // 可空：纯绑定或 _
    std::string name;         // 绑定名；"_" 表示通配符（pattern 为空）
    const char* clsName() const override { return "MatchAs"; }
    LAX_ACCEPT(MatchAs)
    std::vector<std::string> fields() const override { return {"pattern", "name"}; }
    std::vector<std::string> fieldTypes() const override { return {"pattern?", "identifier"}; }
    std::vector<AST*> children() const override { return pattern ? std::vector<AST*>{pattern} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("pattern", pattern) LAX_GETFIELD("name", name) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("pattern", pattern) LAX_SETFIELD("name", name) LAX_SETFIELD_END
};

class MatchOr : public AST {
public:
    std::vector<AST*> patterns;
    const char* clsName() const override { return "MatchOr"; }
    LAX_ACCEPT(MatchOr)
    std::vector<std::string> fields() const override { return {"patterns"}; }
    std::vector<std::string> fieldTypes() const override { return {"pattern*"}; }
    std::vector<AST*> children() const override { return patterns; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("patterns", patterns) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("patterns", patterns) LAX_SETFIELD_END
};

// ==================== 新特性节点 ====================
// 类型别名：type Name = <type>
class TypeAlias : public AST {
public:
    std::string name;
    AST* type = nullptr;
    const char* clsName() const override { return "TypeAlias"; }
    LAX_ACCEPT(TypeAlias)
    std::vector<std::string> fields() const override { return {"name", "type_ref"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "type"}; }
    std::vector<AST*> children() const override { return type ? std::vector<AST*>{type} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("type_ref", type) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("type_ref", type) LAX_SETFIELD_END
};

// 类型断言：expr as T / expr satisfies T
class TypeAssert : public AST {
public:
    AST* value = nullptr;
    AST* type = nullptr;
    bool satisfies = false;
    const char* clsName() const override { return "TypeAssert"; }
    LAX_ACCEPT(TypeAssert)
    std::vector<std::string> fields() const override { return {"value", "type_ref", "satisfies"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "type", "bool"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{value};
        if (type) c.push_back(type);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD("type_ref", type)
    LAX_GETFIELD("satisfies", satisfies) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD("type_ref", type)
    LAX_SETFIELD("satisfies", satisfies) LAX_SETFIELD_END
};

// 非空断言：expr!
class TypeNonNull : public AST {
public:
    AST* value = nullptr;
    const char* clsName() const override { return "TypeNonNull"; }
    LAX_ACCEPT(TypeNonNull)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

// typeof 类型查询
class TypeQuery : public AST {
public:
    AST* expr = nullptr;
    const char* clsName() const override { return "TypeQuery"; }
    LAX_ACCEPT(TypeQuery)
    std::vector<std::string> fields() const override { return {"expr"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {expr}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("expr", expr) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("expr", expr) LAX_SETFIELD_END
};

// await expr
class Await : public AST {
public:
    AST* value = nullptr;
    const char* clsName() const override { return "Await"; }
    LAX_ACCEPT(Await)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

// go f(args)
class Go : public AST {
public:
    AST* call = nullptr;
    const char* clsName() const override { return "Go"; }
    LAX_ACCEPT(Go)
    std::vector<std::string> fields() const override { return {"call"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {call}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("call", call) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("call", call) LAX_SETFIELD_END
};

// defer expr
class Defer : public AST {
public:
    AST* value = nullptr;
    const char* clsName() const override { return "Defer"; }
    LAX_ACCEPT(Defer)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

// select 语句子句
class SelectCase : public AST {
public:
    AST* chan = nullptr;
    AST* target = nullptr;
    AST* value = nullptr;
    bool isRecv = true;
    bool isDefault = false;
    std::vector<AST*> body;
    const char* clsName() const override { return "SelectCase"; }
    LAX_ACCEPT(SelectCase)
    std::vector<std::string> fields() const override {
        return {"chan", "target", "value", "is_recv", "is_default", "body"};
    }
    std::vector<std::string> fieldTypes() const override {
        return {"expr?", "expr?", "expr?", "bool", "bool", "stmt*"};
    }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (chan) c.push_back(chan);
        if (target) c.push_back(target);
        if (value) c.push_back(value);
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("chan", chan) LAX_GETFIELD("target", target)
    LAX_GETFIELD("value", value) LAX_GETFIELD("is_recv", isRecv)
    LAX_GETFIELD("is_default", isDefault) LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("chan", chan) LAX_SETFIELD("target", target)
    LAX_SETFIELD("value", value) LAX_SETFIELD("is_recv", isRecv)
    LAX_SETFIELD("is_default", isDefault) LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

class Select : public AST {
public:
    std::vector<AST*> cases;
    const char* clsName() const override { return "Select"; }
    LAX_ACCEPT(Select)
    std::vector<std::string> fields() const override { return {"cases"}; }
    std::vector<std::string> fieldTypes() const override { return {"select_case*"}; }
    std::vector<AST*> children() const override { return cases; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("cases", cases) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("cases", cases) LAX_SETFIELD_END
};

// chan T
class ChanType : public AST {
public:
    AST* elem = nullptr;
    const char* clsName() const override { return "ChanType"; }
    LAX_ACCEPT(ChanType)
    std::vector<std::string> fields() const override { return {"elem"}; }
    std::vector<std::string> fieldTypes() const override { return {"type"}; }
    std::vector<AST*> children() const override { return elem ? std::vector<AST*>{elem} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("elem", elem) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("elem", elem) LAX_SETFIELD_END
};

// switch
class SwitchCase : public AST {
public:
    std::vector<AST*> tests;
    bool isDefault = false;
    std::vector<AST*> body;
    const char* clsName() const override { return "SwitchCase"; }
    LAX_ACCEPT(SwitchCase)
    std::vector<std::string> fields() const override { return {"tests", "is_default", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr*", "bool", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = tests;
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("tests", tests) LAX_GETFIELD("is_default", isDefault)
    LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("tests", tests) LAX_SETFIELD("is_default", isDefault)
    LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

class Switch : public AST {
public:
    AST* subject = nullptr;
    std::vector<AST*> cases;
    const char* clsName() const override { return "Switch"; }
    LAX_ACCEPT(Switch)
    std::vector<std::string> fields() const override { return {"subject", "cases"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "switch_case*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{subject};
        c.insert(c.end(), cases.begin(), cases.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("subject", subject) LAX_GETFIELD("cases", cases) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("subject", subject) LAX_SETFIELD("cases", cases) LAX_SETFIELD_END
};

// label: stmt / label:\n    块
class Labeled : public AST {
public:
    std::string label;
    // 单语句形式（`label: stmt`）用 body；
    // 缩进块形式（`label:` + 一段缩进代码）用 stmts —— 过去只把 stmts[0]
    // 塞进 body，块内其余语句被静默丢弃（`outer:` 后的 for 整段消失）。
    AST* body = nullptr;
    std::vector<AST*> stmts;
    const char* clsName() const override { return "Labeled"; }
    LAX_ACCEPT(Labeled)
    std::vector<std::string> fields() const override { return {"label", "body", "stmts"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "stmt", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> out = stmts;
        if (body) out.push_back(body);
        return out;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("label", label) LAX_GETFIELD("body", body)
    LAX_GETFIELD("stmts", stmts) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("label", label) LAX_SETFIELD("body", body)
    LAX_SETFIELD("stmts", stmts) LAX_SETFIELD_END
};

// 推导式子句
class Comprehension : public AST {
public:
    AST* target = nullptr;
    AST* iter = nullptr;
    std::vector<AST*> ifs;
    const char* clsName() const override { return "Comprehension"; }
    LAX_ACCEPT(Comprehension)
    std::vector<std::string> fields() const override { return {"target", "iter", "ifs"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr", "expr*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{target, iter};
        c.insert(c.end(), ifs.begin(), ifs.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("target", target) LAX_GETFIELD("iter", iter)
    LAX_GETFIELD("ifs", ifs) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("target", target) LAX_SETFIELD("iter", iter)
    LAX_SETFIELD("ifs", ifs) LAX_SETFIELD_END
};

class ListComp : public AST {
public:
    AST* elt = nullptr;
    std::vector<AST*> generators;
    const char* clsName() const override { return "ListComp"; }
    LAX_ACCEPT(ListComp)
    std::vector<std::string> fields() const override { return {"elt", "generators"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "comprehension*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{elt};
        c.insert(c.end(), generators.begin(), generators.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("elt", elt) LAX_GETFIELD("generators", generators) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("elt", elt) LAX_SETFIELD("generators", generators) LAX_SETFIELD_END
};

// 生成器表达式：`f(x for x in y)` 里的 `x for x in y`（惰性求值）
class GenExpr : public AST {
public:
    AST* elt = nullptr;
    std::vector<AST*> generators;   // Comprehension*
    const char* clsName() const override { return "GenExpr"; }
    LAX_ACCEPT(GenExpr)
    std::vector<std::string> fields() const override { return {"elt", "generators"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "comprehension*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{elt};
        c.insert(c.end(), generators.begin(), generators.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("elt", elt) LAX_GETFIELD("generators", generators)
    LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("elt", elt) LAX_SETFIELD("generators", generators)
    LAX_SETFIELD_END
};

class SetComp : public AST {
public:
    AST* elt = nullptr;
    std::vector<AST*> generators;
    const char* clsName() const override { return "SetComp"; }
    LAX_ACCEPT(SetComp)
    std::vector<std::string> fields() const override { return {"elt", "generators"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "comprehension*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{elt};
        c.insert(c.end(), generators.begin(), generators.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("elt", elt) LAX_GETFIELD("generators", generators) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("elt", elt) LAX_SETFIELD("generators", generators) LAX_SETFIELD_END
};

class DictComp : public AST {
public:
    AST* key = nullptr;
    AST* value = nullptr;
    std::vector<AST*> generators;
    const char* clsName() const override { return "DictComp"; }
    LAX_ACCEPT(DictComp)
    std::vector<std::string> fields() const override { return {"key", "value", "generators"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr", "comprehension*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{key, value};
        c.insert(c.end(), generators.begin(), generators.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("key", key) LAX_GETFIELD("value", value)
    LAX_GETFIELD("generators", generators) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("key", key) LAX_SETFIELD("value", value)
    LAX_SETFIELD("generators", generators) LAX_SETFIELD_END
};

// expr instanceof T
class Instanceof : public AST {
public:
    AST* value = nullptr;
    AST* type = nullptr;
    const char* clsName() const override { return "Instanceof"; }
    LAX_ACCEPT(Instanceof)
    std::vector<std::string> fields() const override { return {"value", "type_ref"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "type"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c{value};
        if (type) c.push_back(type);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD("type_ref", type) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD("type_ref", type) LAX_SETFIELD_END
};

// concept 定义
class ConceptDef : public AST {
public:
    std::string name;
    std::vector<AST*> body;
    const char* clsName() const override { return "ConceptDef"; }
    LAX_ACCEPT(ConceptDef)
    std::vector<std::string> fields() const override { return {"name", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "stmt*"}; }
    std::vector<AST*> children() const override { return body; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

// constexpr 声明
class ConstexprDecl : public AST {
public:
    std::string name;
    AST* value = nullptr;
    bool isFunction = false;
    const char* clsName() const override { return "ConstexprDecl"; }
    LAX_ACCEPT(ConstexprDecl)
    std::vector<std::string> fields() const override { return {"name", "value", "is_function"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "expr", "bool"}; }
    std::vector<AST*> children() const override { return value ? std::vector<AST*>{value} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("value", value)
    LAX_GETFIELD("is_function", isFunction) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("value", value)
    LAX_SETFIELD("is_function", isFunction) LAX_SETFIELD_END
};

// 卫生宏定义：编译期 AST → AST 模板，不生成运行时代码。
// 宏体中的形参名在展开时替换为调用点实参 AST；宏体自我绑定的名字由 gensym 重命名。
class MacroDef : public AST {
public:
    std::string name;
    AST* args = nullptr;                 // arguments*
    std::vector<AST*> body;              // stmt*
    const char* clsName() const override { return "MacroDef"; }
    LAX_ACCEPT(MacroDef)
    std::vector<std::string> fields() const override { return {"name", "args", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "arguments", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (args) c.push_back(args);
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("args", args)
    LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("args", args)
    LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

// 扩展方法块：extend Type: def m(self, ...): ...
// 编译期注册到带类型 id 的方法槽，不运行时反射扫字符串。
class ExtendDef : public AST {
public:
    AST* target = nullptr;               // 类型表达式（Name 等）
    std::vector<AST*> body;              // stmt*（方法定义）
    bool intoClass = false;              // extension type：写入类方法表（支持计算属性 getter/setter）
    const char* clsName() const override { return "ExtendDef"; }
    LAX_ACCEPT(ExtendDef)
    std::vector<std::string> fields() const override { return {"target", "body"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "stmt*"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (target) c.push_back(target);
        c.insert(c.end(), body.begin(), body.end());
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("target", target) LAX_GETFIELD("body", body) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("target", target) LAX_SETFIELD("body", body) LAX_SETFIELD_END
};

// xen_cmd 语句：把一段脚本注册为全局 xen 指令。
// handler 是解析期合成的 FunctionDef（函数体即指令体，形参固定为 args）。
class XenCmdStmt : public AST {
public:
    std::string name;              // 指令名（xen 之后的那个名字）
    std::string help;              // 说明文本（xen cmd list 里显示）
    AST* handler = nullptr;        // handler*：合成的处理函数
    const char* clsName() const override { return "XenCmdStmt"; }
    LAX_ACCEPT(XenCmdStmt)
    std::vector<std::string> fields() const override { return {"name", "help", "handler"}; }
    std::vector<std::string> fieldTypes() const override {
        return {"identifier", "string", "stmt*"};
    }
    std::vector<AST*> children() const override {
        return handler ? std::vector<AST*>{handler} : std::vector<AST*>{};
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("help", help)
    LAX_GETFIELD("handler", handler) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("help", help)
    LAX_SETFIELD("handler", handler) LAX_SETFIELD_END
};

// ==================== 类型表达式节点 ====================
class TypeName : public AST {
public:
    std::string name;
    std::vector<AST*> typeArgs;
    const char* clsName() const override { return "TypeName"; }
    LAX_ACCEPT(TypeName)
    std::vector<std::string> fields() const override { return {"name", "type_args"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "type*"}; }
    std::vector<AST*> children() const override { return typeArgs; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD("type_args", typeArgs) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD("type_args", typeArgs) LAX_SETFIELD_END
};

class TypeLiteral : public AST {
public:
    FieldValue value;
    const char* clsName() const override { return "TypeLiteral"; }
    LAX_ACCEPT(TypeLiteral)
    std::vector<std::string> fields() const override { return {"value"}; }
    std::vector<std::string> fieldTypes() const override { return {"constant"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("value", value) LAX_SETFIELD_END
};

class TypeOptional : public AST {
public:
    AST* inner = nullptr;
    const char* clsName() const override { return "TypeOptional"; }
    LAX_ACCEPT(TypeOptional)
    std::vector<std::string> fields() const override { return {"inner"}; }
    std::vector<std::string> fieldTypes() const override { return {"type"}; }
    std::vector<AST*> children() const override { return inner ? std::vector<AST*>{inner} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("inner", inner) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("inner", inner) LAX_SETFIELD_END
};

class TypeUnion : public AST {
public:
    std::vector<AST*> types;
    const char* clsName() const override { return "TypeUnion"; }
    LAX_ACCEPT(TypeUnion)
    std::vector<std::string> fields() const override { return {"types"}; }
    std::vector<std::string> fieldTypes() const override { return {"type*"}; }
    std::vector<AST*> children() const override { return types; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("types", types) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("types", types) LAX_SETFIELD_END
};

class TypeIntersect : public AST {
public:
    std::vector<AST*> types;
    const char* clsName() const override { return "TypeIntersect"; }
    LAX_ACCEPT(TypeIntersect)
    std::vector<std::string> fields() const override { return {"types"}; }
    std::vector<std::string> fieldTypes() const override { return {"type*"}; }
    std::vector<AST*> children() const override { return types; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("types", types) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("types", types) LAX_SETFIELD_END
};

class TypeKeyof : public AST {
public:
    AST* inner = nullptr;
    const char* clsName() const override { return "TypeKeyof"; }
    LAX_ACCEPT(TypeKeyof)
    std::vector<std::string> fields() const override { return {"inner"}; }
    std::vector<std::string> fieldTypes() const override { return {"type"}; }
    std::vector<AST*> children() const override { return inner ? std::vector<AST*>{inner} : std::vector<AST*>{}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("inner", inner) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("inner", inner) LAX_SETFIELD_END
};

class TypeConditional : public AST {
public:
    AST* checkType = nullptr;
    AST* extendsType = nullptr;
    AST* thenType = nullptr;
    AST* elseType = nullptr;
    const char* clsName() const override { return "TypeConditional"; }
    LAX_ACCEPT(TypeConditional)
    std::vector<std::string> fields() const override { return {"check", "extends", "then", "else"}; }
    std::vector<std::string> fieldTypes() const override { return {"type", "type", "type", "type"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (checkType) c.push_back(checkType);
        if (extendsType) c.push_back(extendsType);
        if (thenType) c.push_back(thenType);
        if (elseType) c.push_back(elseType);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("check", checkType) LAX_GETFIELD("extends", extendsType)
    LAX_GETFIELD("then", thenType) LAX_GETFIELD("else", elseType) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("check", checkType) LAX_SETFIELD("extends", extendsType)
    LAX_SETFIELD("then", thenType) LAX_SETFIELD("else", elseType) LAX_SETFIELD_END
};

class TypeMapped : public AST {
public:
    std::string keyVar;
    AST* sourceType = nullptr;
    AST* valueType = nullptr;
    const char* clsName() const override { return "TypeMapped"; }
    LAX_ACCEPT(TypeMapped)
    std::vector<std::string> fields() const override { return {"key_var", "source", "value"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier", "type", "type"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (sourceType) c.push_back(sourceType);
        if (valueType) c.push_back(valueType);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("key_var", keyVar) LAX_GETFIELD("source", sourceType)
    LAX_GETFIELD("value", valueType) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("key_var", keyVar) LAX_SETFIELD("source", sourceType)
    LAX_SETFIELD("value", valueType) LAX_SETFIELD_END
};

class TypeInfer : public AST {
public:
    std::string name;
    const char* clsName() const override { return "TypeInfer"; }
    LAX_ACCEPT(TypeInfer)
    std::vector<std::string> fields() const override { return {"name"}; }
    std::vector<std::string> fieldTypes() const override { return {"identifier"}; }
    std::vector<AST*> children() const override { return {}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("name", name) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("name", name) LAX_SETFIELD_END
};

// 函数类型：(A, B) -> R、fn(A, B) -> R、接收者函数类型 Recv.(A) -> R
class TypeFunc : public AST {
public:
    AST* receiver = nullptr;               // 可空：接收者类型（Kotlin Recv.(A) -> R）
    std::vector<AST*> params;              // 参数类型列表
    AST* ret = nullptr;                    // 返回类型
    const char* clsName() const override { return "TypeFunc"; }
    LAX_ACCEPT(TypeFunc)
    std::vector<std::string> fields() const override { return {"receiver", "params", "ret"}; }
    std::vector<std::string> fieldTypes() const override { return {"type", "type*", "type"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c;
        if (receiver) c.push_back(receiver);
        for (auto* p : params) c.push_back(p);
        if (ret) c.push_back(ret);
        return c;
    }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("receiver", receiver) LAX_GETFIELD("params", params) LAX_GETFIELD("ret", ret) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("receiver", receiver) LAX_SETFIELD("params", params) LAX_SETFIELD("ret", ret) LAX_SETFIELD_END
};

class TypeTemplate : public AST {
public:
    std::vector<std::string> literals;
    std::vector<AST*> types;
    const char* clsName() const override { return "TypeTemplate"; }
    LAX_ACCEPT(TypeTemplate)
    std::vector<std::string> fields() const override { return {"literals", "types"}; }
    std::vector<std::string> fieldTypes() const override { return {"string*", "type*"}; }
    std::vector<AST*> children() const override { return types; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("literals", literals) LAX_GETFIELD("types", types) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("literals", literals) LAX_SETFIELD("types", types) LAX_SETFIELD_END
};

// <-ch（接收表达式）
class ChanRecv : public AST {
public:
    AST* chan = nullptr;
    const char* clsName() const override { return "ChanRecv"; }
    LAX_ACCEPT(ChanRecv)
    std::vector<std::string> fields() const override { return {"chan"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr"}; }
    std::vector<AST*> children() const override { return {chan}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("chan", chan) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("chan", chan) LAX_SETFIELD_END
};

// ch <- v（发送语句）
class ChanSend : public AST {
public:
    AST* chan = nullptr;
    AST* value = nullptr;
    const char* clsName() const override { return "ChanSend"; }
    LAX_ACCEPT(ChanSend)
    std::vector<std::string> fields() const override { return {"chan", "value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr", "expr"}; }
    std::vector<AST*> children() const override { return {chan, value}; }
    LAX_GETFIELD_BEGIN LAX_GETFIELD("chan", chan) LAX_GETFIELD("value", value) LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN LAX_SETFIELD("chan", chan) LAX_SETFIELD("value", value) LAX_SETFIELD_END
};


// ---------------------------------------------------------------- 通用节点
// 外部语法（PEG / 解析组合子）与运行时构造的语法节点：字段表动态、
// 自带位置与源码范围（startOffset/endOffset 为码点偏移，-1 表示未知）。
// 与内建 AST 共用同一套 dump / repr / walk / ast.walk / 反射接口。
class GenericNode : public AST {
public:
    std::string tag;
    std::vector<std::string> fieldNames;
    std::map<std::string, FieldValue> fieldValues;
    std::shared_ptr<std::string> source;   // 产出时的源码文本（.text / byte_* 用）
    std::string filename;                  // 产出该节点的源文件名（.filename / .source）
    int64_t startOffset = -1;              // 码点偏移（含）
    int64_t endOffset = -1;                // 码点偏移（不含）
    int64_t byteStart = -1;                // UTF-8 字节偏移（含，来自统一位置账本）
    int64_t byteEnd = -1;                  // UTF-8 字节偏移（不含）

    const char* clsName() const override { return tag.c_str(); }
    void accept(Visitor& v) override { v.visitGeneric(*this); }
    std::vector<std::string> fields() const override { return fieldNames; }
    std::vector<std::string> fieldTypes() const override;
    std::vector<AST*> children() const override;
    bool getField(const std::string& name, FieldValue& out) const override;
    bool setField(const std::string& name, const FieldValue& v) override;

    // 追加/覆盖字段（首次出现时登记到 fieldNames，保持声明顺序）
    void addField(const std::string& name, const FieldValue& v);
};

// Visitor 默认实现（需要完整节点类型）
#define LAX_VISIT_IMPL(T) inline void Visitor::visit##T(T& n) { visit(n.children()); }
LAX_VISIT_IMPL(Module) LAX_VISIT_IMPL(ExprStmt) LAX_VISIT_IMPL(Assign)
LAX_VISIT_IMPL(AugAssign) LAX_VISIT_IMPL(AnnAssign) LAX_VISIT_IMPL(FunctionDef)
LAX_VISIT_IMPL(ClassDef) LAX_VISIT_IMPL(InterfaceDef) LAX_VISIT_IMPL(EnumDef)
LAX_VISIT_IMPL(Return) LAX_VISIT_IMPL(Assert) LAX_VISIT_IMPL(For)
LAX_VISIT_IMPL(While) LAX_VISIT_IMPL(If) LAX_VISIT_IMPL(Match)
LAX_VISIT_IMPL(MatchCase) LAX_VISIT_IMPL(Import) LAX_VISIT_IMPL(ImportFrom)
LAX_VISIT_IMPL(Global) LAX_VISIT_IMPL(Nonlocal) LAX_VISIT_IMPL(Pass)
LAX_VISIT_IMPL(Break) LAX_VISIT_IMPL(Continue) LAX_VISIT_IMPL(Constant)
LAX_VISIT_IMPL(Name) LAX_VISIT_IMPL(BinOp) LAX_VISIT_IMPL(UnaryOp) LAX_VISIT_IMPL(IncDec)
LAX_VISIT_IMPL(BoolOp) LAX_VISIT_IMPL(Compare) LAX_VISIT_IMPL(IfExp) LAX_VISIT_IMPL(Call)
LAX_VISIT_IMPL(Attribute) LAX_VISIT_IMPL(Subscript) LAX_VISIT_IMPL(Slice)
LAX_VISIT_IMPL(Lambda) LAX_VISIT_IMPL(List) LAX_VISIT_IMPL(Tuple)
LAX_VISIT_IMPL(Set) LAX_VISIT_IMPL(Dict) LAX_VISIT_IMPL(ObjectLit)
LAX_VISIT_IMPL(Yield) LAX_VISIT_IMPL(arguments) LAX_VISIT_IMPL(arg)
LAX_VISIT_IMPL(Alias) LAX_VISIT_IMPL(MatchValue) LAX_VISIT_IMPL(MatchSingleton)
LAX_VISIT_IMPL(MatchSequence) LAX_VISIT_IMPL(MatchMapping)
LAX_VISIT_IMPL(MatchAs) LAX_VISIT_IMPL(MatchOr) LAX_VISIT_IMPL(MatchClass)
LAX_VISIT_IMPL(Coalesce)
LAX_VISIT_IMPL(TypeAlias) LAX_VISIT_IMPL(TypeAssert) LAX_VISIT_IMPL(TypeNonNull)
LAX_VISIT_IMPL(TypeQuery) LAX_VISIT_IMPL(Await) LAX_VISIT_IMPL(Go)
LAX_VISIT_IMPL(Defer) LAX_VISIT_IMPL(Select) LAX_VISIT_IMPL(SelectCase)
LAX_VISIT_IMPL(ChanType) LAX_VISIT_IMPL(Switch) LAX_VISIT_IMPL(SwitchCase)
LAX_VISIT_IMPL(Labeled) LAX_VISIT_IMPL(ListComp) LAX_VISIT_IMPL(DictComp)
LAX_VISIT_IMPL(SetComp) LAX_VISIT_IMPL(GenExpr) LAX_VISIT_IMPL(Comprehension)
LAX_VISIT_IMPL(Instanceof) LAX_VISIT_IMPL(ConceptDef) LAX_VISIT_IMPL(ConstexprDecl)
LAX_VISIT_IMPL(XenCmdStmt) LAX_VISIT_IMPL(MacroDef) LAX_VISIT_IMPL(ExtendDef)
LAX_VISIT_IMPL(TypeName) LAX_VISIT_IMPL(TypeLiteral) LAX_VISIT_IMPL(TypeOptional)
LAX_VISIT_IMPL(TypeUnion) LAX_VISIT_IMPL(TypeIntersect)
LAX_VISIT_IMPL(TypeKeyof) LAX_VISIT_IMPL(TypeConditional) LAX_VISIT_IMPL(TypeMapped)
LAX_VISIT_IMPL(TypeInfer) LAX_VISIT_IMPL(TypeTemplate) LAX_VISIT_IMPL(TypeFunc)
LAX_VISIT_IMPL(ChanRecv) LAX_VISIT_IMPL(ChanSend)
LAX_VISIT_IMPL(BlockIfArm) LAX_VISIT_IMPL(BlockIfExp)
LAX_VISIT_IMPL(MatchExp) LAX_VISIT_IMPL(TryExp)
LAX_VISIT_IMPL(AccessorDef) LAX_VISIT_IMPL(PropertyDef) LAX_VISIT_IMPL(SubscriptDef)
LAX_VISIT_IMPL(Try) LAX_VISIT_IMPL(ExceptHandler) LAX_VISIT_IMPL(Raise)
LAX_VISIT_IMPL(With) LAX_VISIT_IMPL(WithItem) LAX_VISIT_IMPL(Del)
inline void Visitor::visitGeneric(GenericNode& n) { visit(n.children()); }
#undef LAX_VISIT_IMPL

// AST 深拷贝（卫生宏展开用）：复用 _fields / getField / setField 反射。
inline AST* cloneAST(AST* n) {
    if (!n) return nullptr;
    std::string cn = n->clsName();
    AST* out = nullptr;
#define LAX_CLONE_ONE(T) if (cn == #T) out = new T();
    LAX_AST_NODES(LAX_CLONE_ONE)
#undef LAX_CLONE_ONE
    if (!out) return nullptr;
    out->line = n->line; out->col = n->col;
    out->endLine = n->endLine; out->endCol = n->endCol;
    for (auto& f : n->fields()) {
        FieldValue v;
        if (!n->getField(f, v)) continue;
        if (auto* p = std::get_if<AST*>(&v)) {
            out->setField(f, FieldValue(cloneAST(*p)));
        } else if (auto* pv = std::get_if<std::vector<AST*>>(&v)) {
            std::vector<AST*> cs;
            for (auto* x : *pv) cs.push_back(cloneAST(x));
            out->setField(f, FieldValue(cs));
        } else {
            out->setField(f, v);
        }
    }
    return out;
}

// 所有节点类型名列表（反射用）
std::vector<std::string> allNodeTypes();

} // namespace ast
} // namespace lax
