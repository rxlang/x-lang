# AST 实现

对应源码：`src/ast.h`、`src/ast.cpp`。

## 1. 设计目标

AST 层承担三项职责：

1. 为 Parser 提供带位置信息的语法节点；
2. 为 Compiler 提供稳定的遍历与访问接口；
3. 提供类 Python `ast` 模块的反射能力（`_fields`、`_field_types`、Visitor、`dump()`），供 `xen ast` 与 `ast` 标准库模块使用。

## 2. AST 基类

```cpp
class AST {
public:
    int line = 0, col = 0;
    int endLine = 0, endCol = 0;   // 节点覆盖范围的结束位置（1-based 码点列，parser 回填）
    virtual const char* clsName() const = 0;
    virtual void accept(Visitor& v) = 0;
    virtual std::vector<std::string> fields() const = 0;
    virtual std::vector<std::string> fieldTypes() const = 0;
    virtual std::vector<AST*> children() const = 0;
    virtual bool getField(const std::string& name, FieldValue& out) const = 0;
    virtual bool setField(const std::string& name, const FieldValue& v) = 0;
    std::string dump(int indent = 0) const;
    std::string repr() const;
    std::vector<const AST*> walk() const;
};
```

- `line` / `col` / `endLine` / `endCol`：源码范围（1-based 码点，`finishNode()` 回填）；
- `clsName()`：节点类名（如 `"FunctionDef"`）；
- `fields()` / `fieldTypes()`：类似 Python 的 `_fields` / `_field_types`；
- `children()`：子节点列表，供遍历；
- `getField/setField`：按名字读写字段，统一通过 `FieldValue` 类型擦除；
- `dump()`：JSON 输出，`xen ast` 使用；
- `walk()`：深度优先收集所有节点。

## 3. FieldValue 与反射

```cpp
using FieldValue = std::variant<
    std::nullptr_t, AST*, std::vector<AST*>, std::string,
    int64_t, double, bool, std::vector<std::string>, std::vector<int64_t>>;
```

`toFieldValue()` / `assignField()` 重载负责在 C++ 类型与 `FieldValue` 之间转换：

- 指针、容器直接匹配 variant 类型；
- `const char*` 转 `std::string`；
- `int` 转 `int64_t`；
- `assignField` 模板用 `std::get_if` 按目标类型取回值，并用 `if constexpr` 处理可赋值/可转换类型。

反射接口让 `ast` 模块与 `dump()` 无需为每个节点写特化逻辑。

## 4. 节点清单（X 宏）

`LAX_AST_NODES(X)` 宏集中列出全部节点，避免前向声明、Visitor 方法、访问器注册三处遗漏：

```
Module, ExprStmt, Assign, AugAssign, AnnAssign, FunctionDef,
ClassDef, InterfaceDef, EnumDef, Return, Assert, For, While, If,
Match, MatchCase, Import, ImportFrom, Global, Nonlocal, Pass, Break, Continue,
Constant, Name, BinOp, UnaryOp, IncDec, BoolOp, Compare, Call, Attribute,
Subscript, Slice, Lambda, List, Tuple, Set, Dict, ObjectLit, Yield, arguments,
arg, Alias, IfExp,
MatchValue, MatchSingleton, MatchSequence, MatchMapping, MatchAs, MatchOr,
MatchClass, Coalesce,
TypeAlias, TypeAssert, TypeNonNull, TypeQuery, Await, Go, Defer, Select,
SelectCase, ChanType, Switch, SwitchCase, Labeled, ListComp, DictComp, SetComp,
GenExpr, Comprehension, Instanceof, ConceptDef, ConstexprDecl, XenCmdStmt,
MacroDef, ExtendDef,
TypeName, TypeLiteral, TypeOptional, TypeUnion, TypeIntersect, TypeKeyof,
TypeConditional, TypeMapped, TypeInfer, TypeTemplate, ChanRecv, ChanSend,
Try, ExceptHandler, Raise, With, WithItem, Del
```

新语法相关字段：`For`/`While` 增加 `orelse`（循环 `else` 块）；`Attribute`/`Subscript`/`Call` 增加 `optional` 标志（`?.` 可选链）；`Dict.keys[i] == nullptr` 表示该条目是 `**` 展开；`MatchMapping` 增加 `rest`（`**rest` 绑定名）；`Coalesce` 表示 `??`；`IncDec` 表示前缀/后缀 `++`/`--`；`Call` 增加 `ufcs` 标志（`x.f(...)` 且 `f` 为模块顶层函数时由 `desugarUFCS` 在编译期置位）；`MacroDef` 保存宏名、形参列表与宏体语句，`ExtendDef` 保存目标类型表达式与扩展方法列表（两者是 `macro` / `extend` 语句起始上下文关键字对应的节点）。

通过不同的宏参数展开：

- `LAX_FWD(T)` → `class T;`（前向声明）；
- `LAX_VISIT_DEFAULT(T)` → `virtual void visitT(T& n);`（Visitor 方法声明）；
- 节点类自身用 `LAX_ACCEPT(ClassName)` 实现 `accept()`。

## 5. 节点定义模式

每个节点类按统一模式定义，例如：

```cpp
class Assign : public AST {
public:
    std::vector<AST*> targets;
    AST* value = nullptr;
    const char* clsName() const override { return "Assign"; }
    LAX_ACCEPT(Assign)
    std::vector<std::string> fields() const override { return {"targets", "value"}; }
    std::vector<std::string> fieldTypes() const override { return {"expr*", "expr"}; }
    std::vector<AST*> children() const override {
        std::vector<AST*> c = targets; c.push_back(value); return c;
    }
    LAX_GETFIELD_BEGIN
        LAX_GETFIELD("targets", targets)
        LAX_GETFIELD("value", value)
    LAX_GETFIELD_END
    LAX_SETFIELD_BEGIN
        LAX_SETFIELD("targets", targets)
        LAX_SETFIELD("value", value)
    LAX_SETFIELD_END
};
```

宏 `LAX_GETFIELD_BEGIN/END` 与 `LAX_SETFIELD_BEGIN/END` 生成函数框架，中间的 `LAX_GETFIELD/LAX_SETFIELD` 列出字段。

## 6. 操作符枚举

```cpp
enum BinOpType : int64_t { Add, Sub, Mult, Div, FloorDiv, Mod, Pow,
                           LShift, RShift, BitOr, BitXor, BitAnd };
enum UnaryOpType : int64_t { UAdd, USub, Not, Invert };
enum CmpOpType : int64_t { Eq, NotEq, Lt, LtE, Gt, GtE, Is, IsNot, In, NotIn };
enum BoolOpType : int64_t { And, Or };
```

以 `int64_t` 存储，便于与常量值统一；`binOpName()` 等函数提供名称映射，用于 `dump()` 与反汇编。

## 7. Visitor

`Visitor` 为每个节点提供默认实现 `visitXxx(T&)`（定义在 `ast.cpp`，需完整类型）。节点通过 `accept()` 双分发：

```cpp
void Assign::accept(Visitor& v) override { v.visitAssign(*this); }
```

`Visitor::visit(AST*)` 与 `visit(const vector<AST*>&)` 提供便捷入口。

## 8. JSON dump

`AST::dump()` 递归输出 JSON：

```json
{
  "node": "FunctionDef",
  "line": 1,
  "name": "greet",
  "args": { "node": "arguments", ... },
  "body": [ ... ]
}
```

- 字符串用 `jsonEscape()` 转义；
- `AST*` 字段递归 `dump()`；
- `vector<AST*>` 输出数组；
- 标量按类型输出。

`repr()` 提供 Python 风格的紧凑表示。`xen ast <file>` 直接打印 `mod->dump()`。

## 9. 通用节点 GenericNode（PEG 解析产出）

`peg` 模块不依赖编译期节点类，而是构造 `ast::GenericNode`（继承 `AST`）：

```cpp
class GenericNode : public AST {
public:
    std::string tag;                                   // 节点类型名（如 "Let"、"Call"）
    std::vector<std::string> fieldNames;               // 字段顺序
    std::map<std::string, FieldValue> fieldValues;     // 动态字段
    std::shared_ptr<std::string> source;               // 原文（共享，.text/.byte_* 用）
    std::string filename;                              // 源文件名
    int64_t startOffset = -1, endOffset = -1;          // 0-based 码点偏移
    ...
    void addField(const std::string& name, const FieldValue& v);
};
```

- `clsName()` 返回 `tag`，`fields()/children()/getField()/setField()` 按动态字段实现，因此可直接被 `ast.dump/walk/NodeVisitor` 等脚本侧 AST 接口消费；
- `Visitor::visitGeneric` 默认遍历子节点，脚本侧 `NodeVisitor.visit_<tag>` 可处理自定义类型；
- 脚本对象（`ObjType::AstNode`）暴露统一位置属性：`type/kind`、`line/col/end_line/end_col`、`start/end/span`、`text`、`filename/source`（`GenericNode` 返回源文件名，普通 AST 节点为 `None`）、`byte_start/byte_end`（按 `utf8ByteOffset` 换算）、`_fields/_field_types`、`children`、`dump()`、`repr()`，以及任意字段名读取；
- 行列 1-based 按码点，`start/end/span` 0-based 按码点，`byte_*` 按 UTF-8 字节——与 `re` 偏移、IR 位置表、`sourcemap` 同一口径。
