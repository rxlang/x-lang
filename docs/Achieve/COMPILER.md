# 编译器实现

对应源码：`src/compiler.h`、`src/compiler.cpp`。

## 1. 职责与入口

`Compiler` 把 AST 编译为 `IRProgram`。对外入口：

- `compileSource(src, sourceName)`：编译源码字符串；
- `compileFile(path)`：通过 `CompileOptions::readFile` 读取文件后调用前者。

`CompileOptions` 提供：

| 字段 | 用途 |
|------|------|
| `searchDirs` | import 文件模块查找目录 |
| `optimize` / `foldConstants` | 优化开关 |
| `readFile` | 可注入的文件读取回调 |
| `moduleCache` / `moduleNameCache` | 模块缓存，防止循环 import |

## 2. 编译流程

```
compileSource
  ├─ Lexer::tokenize() → Parser::parseModule() → AST
  ├─ expandMacros(mod)         编译期 AST→AST 卫生宏展开（先于作用域分析）
  ├─ checkExpansionConflicts(mod)  宏 / extend / 属性元表编译期冲突检查
  ├─ desugarUFCS(mod)          给顶层函数同名调用打 Call.ufcs 标记
  ├─ buildCtxTree(mod)       构建函数上下文树
  ├─ collectScopes(node, ctx) 收集作用域
  ├─ resolveScope(ctx)        解析变量归属（Local/Cell/Free/Global/Builtin）
  ├─ assignIRIndices(ctx)     分配函数/类 IR 索引
  ├─ genFunction(ctx)         逐函数生成字节码
  └─ optimize()               跳转链合并
```

## 3. 函数上下文树

`FnCtx` 表示 AST 嵌套与作用域的对应关系：

```cpp
struct FnCtx {
    ast::AST* node;          // Module / FunctionDef / Lambda / ClassDef
    Scope* scope;
    FnCtx* parent;
    FnCtx* parentScopeCtx;   // 作用域级父（方法跳过类体）
    bool isModule, isClassBody, isGenerator;
    std::vector<FnCtx*> children;
    uint32_t irIdx;          // IRFunc 索引
    uint32_t classIdx;       // ClassDef → IRClass 索引
};
```

`buildCtxTree()` 遍历 AST 建立这棵树；`findCtxFor()` 从给定上下文查找某个 AST 节点对应的上下文。

**方法跳过类体**：`parentScopeCtx` 与 `scope->parent` 在方法场景中跳过类作用域，直接指向外层函数/模块作用域，符合 Python 作用域语义。

## 4. 作用域与闭包分析

### 4.1 Scope

```cpp
enum class VarKind { Local, Cell, Free, Global, Builtin };
struct Scope {
    enum class Kind { Module, Function, Class } kind;
    Scope* parent;
    unordered_map<string, VarInfo> vars;
    unordered_set<string> reads, globalDecl, nonlocalDecl;
    vector<string> cellvars, freevars, params;
    int n_slots = 0;   // 局部变量槽计数（含参数）
};
```

`allocSlot()` 分配局部变量槽。

### 4.2 解析过程

`collectScopes()` 遍历 AST：

- 函数/模块/类体各建一个 `Scope`；
- 记录参数、赋值目标为 Local；
- 记录 `global` / `nonlocal` 声明；
- 记录所有名字读取到 `reads`。

`resolveScope(ctx)` 递归解析：

1. `resolveInScope(s)` 对当前作用域：
   - 在 `reads` 中但不在本地定义、也不在 `globalDecl` 的名字 → 向上查找；
   - 若在外层作用域被定义为 Local 且被内层读取 → 外层标记为 **Cell**，内层标记为 **Free**；
   - `globalDecl` → Global；`nonlocalDecl` → 继承外层 Free/Cell；
   - 找不到 → 假定运行时从 Builtin/Global 查找。
2. 递归处理子上下文。

结果写入 `VarInfo { kind, index }`，`index` 对 Local/Cell/Free 是槽索引。

### 4.3 代码生成中的变量访问

- Local → `OP_LOAD_LOCAL` / `OP_STORE_LOCAL`（u16 slot）；
- Cell（本函数定义的捕获变量）→ `OP_LOAD_CELL` / `OP_STORE_CELL`；
- Free（继承的捕获变量）→ `OP_LOAD_DEREF` / `OP_STORE_DEREF`；
- Global → `OP_LOAD_GLOBAL` / `OP_STORE_GLOBAL`（u32 name_idx）。

`FuncObj` 构造时，闭包通过 `OP_MAKE_FUNCTION` 的 `n_free` 与名字索引表绑定 cell。

## 5. 代码生成

### 5.1 Gen 结构

```cpp
struct Gen {
    FnCtx* ctx;
    Scope* scope;
    vector<uint8_t> code;
    vector<pair<size_t, size_t>> patches;   // 操作数位置 → 目标位置
    vector<LoopCtx*> loops;
    int nTemps;                              // 隐藏临时槽计数
    int lastLine;
    vector<pair<uint32_t, uint32_t>> lineTable;
    int compContainerSlot;                   // 推导式容器槽
    string pendingLabel;                     // 标签 break 用
};
```

`emit/emitU8/emitU16/emitU32/emitI32` 写指令与操作数；`emitJump()` 返回操作数位置，`patchTo()` 回填；`emitConst()` / `addStrConst()` 维护常量池（去重）。

### 5.2 语句生成

`genStmt()` 用 `dynamic_cast` 分派各节点：

- 赋值/增强赋值/注解赋值：先生成右侧值，再按目标类型（`Name`、`Attribute`、`Subscript`、解包）调用 `bindTargetStore()`；
- `if/elif/else`、`while`、`for`：生成条件/迭代代码与跳转，`LoopCtx` 记录 `breakJumps` / `continueJumps`；
- 标签 break：`pendingLabel` 与 `LoopCtx::label` 配合，`break outer` 回填到外层循环的跳转列表；
- `match`：调用 `genPatternTest()` 与 `genPatternBind()`，失败跳转收集到 `fails` 并回填；
- `switch`：编译为等值比较链；
- `return`：生成值 + `OP_RETURN`；`OP_RETURN` 前由 VM 执行 defer；
- `yield`：要求函数是生成器，生成 `OP_YIELD`；
- `global/nonlocal/import` 等按作用域与模块表生成对应操作。

函数末尾若无 `return`，自动补 `PUSH_CONST None; RETURN`。

### 5.3 表达式生成

`genExpr(node, g, needValue)`：

- 常量 → `OP_PUSH_CONST`；
- 名字 → `emitLoadName()`；
- 二元/一元/比较 → 生成操作数 + 对应运算指令；
- 调用 → `OP_CALL` / `OP_CALL_METHOD` / `OP_CALL_EXPAND`，`u16 npos, u16 nkw` 后跟 `nkw*u32` 关键字名索引；
- 容器字面量 → `OP_BUILD_LIST/TUPLE/SET/DICT/OBJECT`；
- 下标/切片 → `genIndexValue()`，切片生成 `OP_BUILD_SLICE`（flags 位标记 lower/upper/step 是否存在）；
- lambda → `OP_MAKE_FUNCTION`，标记 `FF_LAMBDA`；
- 生成器函数 → 标记 `FF_GENERATOR`；
- `as` / `satisfies` → `OP_TYPE_CHECK`（mode 0/1）；`instanceof` → mode 2；`!` → `OP_NON_NULL`；`typeof` → `OP_TYPEOF`；
- `await` → `OP_AWAIT`；`go` / `defer` → `OP_GO` / `OP_DEFER`（含 `isMethod`、`npos`、`nkw`）；
- 通道发送/接收 → `OP_CHAN_SEND` / `OP_CHAN_RECV` / `OP_CHAN_TRY_RECV` / `OP_CHAN_TRY_SEND`。

### 5.4 import 处理

`isBuiltinModuleName()` 判断 45 个内置模块名（43 个顶层 + `os.path` / `urllib.parse`）；文件模块按源码位置查找并调用 `compileModuleSource()`，结果缓存于 `moduleCache`（path → func idx）与 `moduleNameCache`（name → func idx，相对名以「起点目录 + 原名」为键避免同名串扰）。编译期把 AST 节点映射到模块表索引，生成 `OP_IMPORT_MODULE`（u32 module_idx）、`OP_IMPORT_ATTR`（u32 name_idx）与 `OP_IMPORT_STAR`（u32 module_idx）。

**解析算法（2.6 / 4.4 包模型）**：

- `splitModuleDots()` 把模块名拆成前导点数 `dots` 与余下路径 `rest`：`dots > 0` 为相对形式（`.m` / `..pkg.m`），从当前文件目录起步，每多一个点向上一级；`rest` 为空表示包自身（找 `<dir>/__init__.x`）；
- 绝对名先查当前目录再查 `searchDirs`，按 `<name>.x` → `<name>/__init__.x` 顺序命中；目录存在但无 `__init__.x` 时按命名空间包生成空模块（且不得遮蔽同名已安装包/原生包）；
- 点路径 `import a.b` 逐级注册前缀（顶层包 `a` 绑定进作用域、子模块挂到 `a.b` 属性）；`from . import m` 在包内解析同目录/上跳目录子模块；
- `from m import *` 编译为 `OP_IMPORT_STAR`，运行时读取模块 `__all__`（须为字符串列表，否则抛 `ImportError`）或回退公开名（跳过 `_` 开头）；
- 循环导入先登记占位模块再执行模块体，函数体内可延迟访问对方绑定。

### 5.5 推导式

`genListComp/genSetComp/genDictComp` 共用 `genCompLevel()`。单层结构：

```
BUILD_LIST 0 → slot C
<iter> GET_ITER → slot I
loop:
  LOAD I; FOR_ITER end; STORE target
  <ifs 失败 → JUMP loop>
  LOAD C; LOAD_METHOD append; <elt>; CALL_METHOD 1; POP
  JUMP loop
end:
  LOAD C
```

多层通过递归 `genCompLevel()` 实现，字典推导式额外生成 key 表达式。

### 5.6 类与接口

- `class` 生成 `OP_MAKE_CLASS`（u32 class_idx, u16 n_bases, u16 n_free + 名字索引）；
- `interface` 生成 `OP_MAKE_INTERFACE`，`IRClass.flags` 带 `CF_INTERFACE`；
- `enum` 带 `CF_ENUM`；
- `implements` 检查：编译期预收集 `interfaceMethods`（接口名 → 方法名列表），类定义处逐一验证方法存在；接口名同时写入 `IRClass.interfaces` 作反射元数据。

### 5.7 参数属性

若方法参数带 `private` / `public` / `readonly` 修饰，且所在函数为类方法，则在函数体开头生成：

```
LOAD_LOCAL 0        # self
LOAD_LOCAL i        # 参数
STORE_ATTR name
```

### 5.8 异常处理（try / except / else / finally）

`try` 体**不产生独立的块作用域**，`except ... as e` 的绑定是普通变量。编译产物由
两部分组成：

1. **异常表条目** `ExcHandlerEntry {start, end, target, typeIdx}` 追加到
   `g.excTable`（见 [IR 文档](IR.md) §1.10），覆盖 `[start, end)` 的字节码区间；
2. **运行时配对指令**：`OP_PUSH_TRY handler_idx`（压入活动条目 + 记录值栈深度）/
   `OP_POP_TRY`（离开 try 区间时弹出）。

`try` 复合语句的生成：

- 每个 `except` 子句一条独立条目（`typeIdx` 为类型名下标，裸 `except` 是
  `UINT32_MAX`）；多类型元组 `except (A, B)` 拆成多条条目、共用同一 `target`；
- `except` 子句各自先 `OP_PUSH_TRY`，try 体结束统一 `OP_POP_TRY`；
- `else` 块生成在所有 handler 之后（因此其内部异常不被本 try 捕获）；
- `finally` 单独一条**覆盖整个 try 区域**的裸条目（`typeIdx = UINT32_MAX`），
  `target` 块末尾是 `OP_RERAISE` —— 正常路径与异常路径都必须穿过 finally 块。

`raise exc` → 求值后 `OP_RAISE`；裸 `raise`（仅限 `except` 内）→ `OP_RERAISE`，
用 `frame.curExc` 重抛当前异常。运行时的 handler 匹配与传播见
[VM 实现](VM.md) §8。

### 5.9 新增语法与收口层代码生成

- **可选链 `?.` / `?[` / `?(`**：`Attribute`/`Subscript`/`Call.optional` 为真时，先复制接收者判断是否为 `None`；是则丢弃后续后缀并压 `None`（整条链不再求值），否则正常执行访问/下标/调用；
- **空值合并 `??`**：生成左侧求值 → `DUP` → 判 `None` → 非 `None` 跳过右侧并保留左值；为 `None` 时弹出并求右侧（右值短路）；
- **字典展开 `{**d}`**：`Dict.keys[i] == nullptr` 的条目先构造目标字典再按序合并来源映射（后者覆盖前者，不修改来源）；
- **映射剩余模式 `**rest`**：`MatchMapping.rest` 非空时，匹配所需键后把未消费键收集成新字典绑定到变量；
- **`for`/`while ... else`**：`orelse` 块在循环正常结束后执行；`break` 的目标指向循环出口（跳过 `else`）；`else` 内的 `break`/`continue` 继续由外层循环的 `LoopCtx` 处理；
- **类型别名与导出面**：`TypeAlias` 预收集到别名表（支持先使用后定义），同时生成运行时绑定；严格导出模式下 `checkNameConflicts()` 收集顶层绑定并检查重名/导入冲突；
- **动态建类**：`type(name, bases, dict)` 由内建函数在运行时创建 `ClassObj`（见 [对象模型](OBJECTS.md) §8）；
- **位置表**：`markPos()` 在每个语句/表达式起始记录 `IRPos{ip,line,col,endLine,endCol}`（与上一项同行列去重），生成结束写入 `IRFunc::lineTable`，供反汇编、运行时错误范围与 sourcemap 使用。

### 5.10 宏展开、属性元表与扩展方法

- **卫生宏（`expandMacros`）**：在 `buildCtxTree` 之前执行。先收集模块顶层 `MacroDef`（重复定义报 `编译期展开冲突`），再逐语句 / 表达式匹配调用并做 AST → AST 替换：形参替换为实参 AST（`cloneAST`），宏体内新绑定的本地名（赋值目标、`for` 变量、内层 `def` / `class`、`except` / `with` / 推导式绑定等，排除形参）按 gensym 风格重命名为唯一名字；宏体为单条 `return expr` 时作为表达式宏。宏可调用其他宏，但 `active` 栈检测到直接 / 间接递归即报冲突；展开深度上限 16；宏自身不生成运行时绑定。展开结果直接参与后续作用域 / 闭包 / 命名检查。
- **属性元表（`emitAttrMeta` / `emitFieldAttrs`）**：`isMetadataAttr` 识别 `@route` / `@inject` / `@serialize` / `@meta` / `@attr(...)`（无参值 `True`，`@attr(name, value)` 与 `@attr(name=value)` 等价），其余装饰器走原运行时装饰链。编译期用 `isReservedMetaKey` 拒绝 `__x__` 形式的保留键并检查同一目标重复键（均 `errConflict`）；随后生成 `OP_SET_ATTRS`（kind 0=函数 / 类，kind 1=类字段并附带字段名），由 VM 写入 `__attrs__` / `__field_attrs__`。类体方法装饰器分别写入 `__method_attrs__`。
- **扩展方法与 UFCS（`ExtendDef` / `desugarUFCS`）**：`ExtendDef` 块内只允许 `FunctionDef`（其它语句编译期报错）；每个方法先生成为普通函数，再用 `OP_SET_ATTRS` kind 2 把 `(类型对象, 方法名, 方法函数)` 注册进类型方法槽（内建类型由 `builtinTypeIdByName` 得小整数 id，用户类按类指针标记；子类实例继承基类扩展方法）。`checkExpansionConflicts` 编译期拒绝同一目标重复注册、与已有类方法（含基类）或内建类型方法同名（`errConflict`）；目标无法静态解析时（如 `type()` 动态类）由 VM 在 `OP_SET_ATTRS` 运行期拒绝并抛 `扩展方法冲突`。`desugarUFCS` 只给「模块顶层存在同名函数」的 `x.f(...)` 置 `Call.ufcs`（不删除调用、不改实参）；`genExpr` 据此发射 `OP_LOAD_METHOD_SOFT`，`*args` 展开路径（`expandLast`）保持普通 `OP_LOAD_METHOD`。详见 [FEATURES §12](../FEATURES.md#12-属性--卫生宏--方法扩展已落地)。

## 6. 常量折叠与优化

- `constFoldExpr()` / `constFoldExprWithArgs()` 对二元/一元运算的字面量表达式做编译期求值；
- `constexpr` 常量与函数注册到 `typeAliases` / `constexprFuncs` 等表，调用时尝试折叠；
- `optimize()` 做**跳转链合并**：对 `OP_JUMP`、`OP_JUMP_IF_*`、`OP_FOR_ITER`，若跳转目标是纯 `OP_JUMP`，递归跟随（最多 64 步）到链尾并回填相对偏移；
- 常量池与名字池在 `IRProgram::addConst/addName` 时去重；
- 明确**不做指令删除类优化**，以免破坏相对跳转偏移。

## 7. 反射元数据

`IRFunc` 保存：

- `param_anno_idx`：参数注解常量索引；
- `return_anno_idx`：返回注解；
- `doc_idx`：文档字符串；
- `type_params`：泛型参数名；
- `lineTable`：`(code_offset, line)` 行号表，仅行号变化时记录。

`IRClass` 保存接口名、类级变量注解与文档字符串。这些数据供运行时反射（`__doc__`、`__annotations__` 等）使用。

属性元表不占用 IR 字段：它由 `OP_SET_ATTRS` 在运行时写入对象元表（`__attrs__` / `__field_attrs__` / `__method_attrs__`），与上述 IR 反射元数据一起构成完整反射面。
