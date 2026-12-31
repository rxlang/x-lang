# 词法与语法分析实现

对应源码：`src/lexer.h`、`src/lexer.cpp`、`src/parser.h`、`src/parser.cpp`。

## 1. 词法分析（Lexer）

### 1.1 Token 结构

`TokType` 枚举：

| 类型 | 含义 |
|------|------|
| `NAME` | 标识符与关键字（词法层不区分，统一为 NAME） |
| `NUMBER` | 整数/浮点数 |
| `STRING` | 字符串（含三引号、raw、f-string） |
| `NEWLINE` / `INDENT` / `DEDENT` | 换行与缩进变化 |
| `OP` | 运算符与分隔符 |
| `EOF_` | 文件结束 |

`Token` 除类型与原始文本外，还携带：

- `line`、`col`：位置信息；
- 数字：`isFloat`、`intVal`、`floatVal`；
- 字符串：`strVal`（解码后）、`raw`、`fstring`；
- f-string：`fsegs`，每段为 `FStrSeg { isExpr, text, line, col }`——纯文本段或 `{表达式源码}` 段。

### 1.2 扫描流程

`Lexer::tokenize()` 逐字符扫描：

1. `skipSpacesAndComments()` 跳过空格、Tab、CR 与 `#` 注释；
2. 根据当前字符分派：
   - 数字/`.` → `readNumber()`；
   - 引号或 `r`/`f` 前缀 → `readString(prefix)`；
   - 字母/下划线 → `readName()`；
   - 其他 → `readOperator()`；
3. 换行时 `handleNewline()` 处理缩进栈。

### 1.3 数字解析

`readNumber()` 支持：

- `0x` / `0o` / `0b` 前缀，用 `strtoull(digits, nullptr, base)` 转换；
- 十进制整数与浮点（含 `.5`）；
- 科学计数 `e/E`；
- 下划线 `_` 分隔符（读取时跳过）。

解析出的数值直接写入 `Token` 的 `intVal` / `floatVal`。

### 1.4 字符串与 f-string

`readString()` 处理：

- 单引号、双引号、三引号（`"""`/`'''`）；
- 转义序列解码；
- `r` 前缀：保留反斜杠原样；
- `f` 前缀：把字符串切分为文本段与 `{...}` 表达式段，表达式段以源码形式保存于 `fsegs`，由 Parser 的 `parseFString()` 进一步解析为表达式 AST。

`r` 与 `f` 组合由调用方归一化后传入 `prefix`。

### 1.5 缩进栈

`Lexer` 维护 `indentStack{0}`、`parenDepth`、`atLineStart`、`lastWasNewline`：

- `handleNewline()` 在行首计算下一行缩进宽度（Tab 按一定规则处理）；
- 缩进增加 → 发出 `INDENT`；减少 → 发出一个或多个 `DEDENT`；
- 括号内（`parenDepth > 0`）的换行不产生缩进变化；
- 空行与注释行不触发缩进判断（`lastWasNewline` 辅助识别）。

### 1.6 关键字

`KEYWORDS` 表在 `lexer.cpp` 中以字符串数组定义，`isKeyword()` 线性查找。词法层不把关键字单独分类，Parser 用 `checkName()` / `matchName()` 按文本识别。

**上下文关键字**：`macro` / `extend` 不在 `KEYWORDS` 中，而是语句起始形式的上下文关键字（可作变量、参数、类字段、方法名、属性键、字符串键与标签）。`parseStmt` 在语句开头用 `looksLikeMacroDef()`（`macro` 后接 NAME 再后接 `(`）与 `looksLikeExtendDef()`（行内顶层 `:` 之前有目标表达式，遇 `=` `,` `;` 或换行即判否）前瞻决定是否进入宏 / 扩展块解析，避免把 `macro = 1`、`extend(1)`、`extend:` 标签误判为定义。

## 2. 语法分析（Parser）

### 2.1 实现方式

`Parser` 是**递归下降**解析器，持有 token 数组与当前位置 `pos`，所有 AST 节点通过 `make<T>()` 在 `arena`（`vector<unique_ptr<AST>>`）中分配，统一释放。

工具方法：

- `checkOp/checkName/checkType`：窥视；
- `matchOp/matchName`：匹配并前进；
- `expectOp/expectName/expectType/expectNewline`：期望并报错；
- `err()`：抛出带文件/行/列的 `XError`。

### 2.2 语句解析

| 函数 | 处理 |
|------|------|
| `parseStatement()` | 分派到简单语句或复合语句 |
| `parseSimpleStmt()` | 赋值、注解赋值、增强赋值、表达式语句 |
| `parseBlock()` | 一连串语句直到 `DEDENT` |
| `parseIf/While/For()` | 条件与循环（`while`/`for` 体后可选 `else` 块，写入 `orelse`） |
| `parseFunctionDef(decorators)` | `def`，含注解、默认值、泛型参数、装饰器 |
| `parseClassDef/InterfaceDef/EnumDef()` | 类、接口、枚举 |
| `parseMatch()` + `parsePattern()` 系列 | 模式匹配与模式（值/单例/序列/映射（含 `**rest` 剩余绑定）/类/as/或） |
| `parseImport()` | `import` / `from ... import`，支持相对形式前导点（`.m` / `..pkg.m`）与 `import *` |
| `parseReturn/Assert/GlobalNonlocal()` | 返回、断言、作用域声明 |

新特性语句：`parseGo()`、`parseDefer()`、`parseSelect()`、`parseSwitch()`、`parseTypeAlias()`、`parseConceptDef()`、`parseConstexprDecl()`、`parseComprehensions()`、`parseMacroDef()`（`macro name(...):` 语句起始上下文关键字，产出 `MacroDef`）、`parseExtendDef()`（`extend Type:` 语句起始上下文关键字，块内只允许 `def`，产出 `ExtendDef`）。

### 2.3 表达式优先级链

`parseTestInner()` 向下依次调用：

```
parseOr → parseAnd → parseNot → parseComparison
→ parseBitOr → parseBitXor → parseBitAnd → parseShift
→ parseArith → parseTerm → parseFactor → parsePower → parsePostfix → parseAtom
```

- `parseTestInner()` 在 `parseOr()` 之后解析空值合并 `??`（`while (checkOp("??"))` 链式，右侧为 `parseOr()`；因此 `??` 优先级低于 `or`、高于 `as`/`satisfies` 与条件表达式），生成 `Coalesce` 节点；
- `parseComparison()` 解析比较链（`in`、`not in`、`is`、`is not` 作为比较运算符）；
- `parseFactor()` 处理一元 `+ - ~`；
- `parsePower()` 处理右结合的 `**`；
- `parsePostfix()` 处理调用、属性、下标/切片：识别 `?.`、`?(`、`?[`、`?.[` 并给 `Attribute`/`Call`/`Subscript` 打上 `optional` 标志（可选链短路由代码生成实现）；
- `parseAtom()` 处理标识符、常量、括号元组、列表/集合/字典/对象字面量、lambda、yield、f-string；字典字面量支持 `{**d}`（`Dict.keys` 中对应项存 `nullptr` 表示展开）；
- `parseLambda()` 与 `parseYield()` 在最低优先级接入。

`noCmp` 标志用于在 `for` 目标等上下文跳过比较运算，避免 `in` 被误吞。

### 2.4 参数与注解

`parseArguments()` 解析参数列表，支持：

- 位置参数、默认值、类型注解；
- `*args`（`FF_VARARG`）；
- `private` / `public` / `readonly` 可见性修饰符（存入 `arg.visibility`）；
- 泛型参数列表 `<T, U>` 与概念约束 `T: Concept`。

### 2.5 类型表达式

`parseType()` 系列：

```
parseType → parseTypeConditional → parseTypeUnion → parseTypeIntersect
→ parseTypePostfix → parseTypePrimary
```

产出节点包括 `TypeName`、`TypeLiteral`、`TypeOptional`、`TypeUnion`、`TypeIntersect`、`TypeKeyof`、`TypeConditional`、`TypeMapped`、`TypeInfer`、`TypeTemplate`、`ChanType` 等。

### 2.6 f-string 解析

`parseFString(const Token&)` 遍历 `fsegs`：

- 文本段 → `Constant`（字符串）；
- 表达式段 → 调用 `parseSubexpr(src, line, col)`：构造一个临时 Lexer/Parser，解析表达式为 AST；
- 最终组装为字符串拼接表达式（或专用的格式化 AST），由代码生成阶段展开为求值序列。

## 3. 错误定位

Lexer 与 Parser 的错误都通过 `XError(msg, filename, line, col)` 抛出，CLI 在编译阶段捕获并打印。语法错误的行列号直接来自当前 Token。

Parser 在每个节点解析完成后调用 `finishNode()` 回填 `endLine` / `endCol`（1-based 码点列，覆盖节点末尾 token 的范围），供编译器写入 IR 位置表（`IRPos{ip,line,col,endLine,endCol}`），进而驱动反汇编源码范围、运行时错误 `^~~~` 插入符与 sourcemap。
