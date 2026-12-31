# IR 与序列化实现

对应源码：`src/ir.h`、`src/ir.cpp`。

## 1. 指令集

`enum Op : uint8_t` 定义全部字节码。按用途分组：

### 1.1 栈与常量

| 指令 | 操作数 | 说明 |
|------|--------|------|
| `OP_NOP` | — | 空操作 |
| `OP_POP` / `OP_DUP` / `OP_DUP2` | — | 弹栈/复制栈顶/复制次顶与栈顶 |
| `OP_PUSH_CONST` | u32 const_idx | 压入常量 |

### 1.2 变量

| 指令 | 操作数 |
|------|--------|
| `OP_LOAD_LOCAL` / `OP_STORE_LOCAL` | u16 slot |
| `OP_LOAD_CELL` / `OP_STORE_CELL` | u16 idx |
| `OP_LOAD_DEREF` / `OP_STORE_DEREF` | u16 idx |
| `OP_LOAD_GLOBAL` / `OP_STORE_GLOBAL` | u32 name_idx |

### 1.3 属性与下标

`OP_LOAD_ATTR`、`OP_STORE_ATTR`、`OP_LOAD_METHOD`（u32 name_idx）、`OP_LOAD_INDEX`、`OP_STORE_INDEX`。

UFCS 方法调用用 `OP_LOAD_METHOD_SOFT`（u32 name_idx，栈: obj → func, self）：先查方法槽（类方法 / `extend` 扩展槽 / 内建方法，按整数 uid + 类型 id 查表），未命中才回退全局同名函数并把 `obj` 作为首参；`*args` 展开路径与普通方法派发仍走 `OP_LOAD_METHOD`。

删除（`del`）用三条对称指令：`OP_DELETE_NAME`（u32 name_idx，删全局绑定）、
`OP_DELETE_ATTR`（u32 name_idx，栈上为对象）、`OP_DELETE_INDEX`（栈上为容器与下标）。

### 1.4 调用与构造

| 指令 | 操作数 |
|------|--------|
| `OP_CALL` | u16 npos, u16 nkw, nkw*u32 kw_name_idx |
| `OP_CALL_METHOD` | 同上，栈上多一个 self |
| `OP_CALL_EXPAND` | u16 n_fixed, u16 nkw, nkw*u32（展开可迭代对象） |
| `OP_MAKE_FUNCTION` | u32 func_idx, u16 n_defaults, u16 n_free, n_free*u32 name_idx |
| `OP_MAKE_CLASS` | u32 class_idx, u16 n_bases, u16 n_free, n_free*u32 |
| `OP_MAKE_INTERFACE` | u32 class_idx, u16 n_free, n_free*u32 |

### 1.5 容器构建

`OP_BUILD_LIST/TUPLE/SET/DICT`（u16 n）、`OP_BUILD_OBJECT`（u16 n + n*u32 name_idx）、`OP_BUILD_SLICE`（u8 flags：bit0 lower / bit1 upper / bit2 step）、`OP_UNPACK_SEQUENCE`（u16 n）。

### 1.6 控制流

`OP_JUMP`、`OP_JUMP_IF_FALSE`、`OP_JUMP_IF_TRUE`、`OP_JUMP_IF_FALSE_OR_POP`、`OP_JUMP_IF_TRUE_OR_POP`（i32 相对偏移）。

### 1.7 运算与比较

- 二元：`OP_BINARY_ADD/SUB/MUL/DIV/MOD/POW/FLOORDIV`、`OP_BINARY_LSHIFT/RSHIFT`、`OP_BINARY_BAND/BOR/BXOR`；
- 一元：`OP_UNARY_NEG/POS/NOT/INVERT`；
- 比较：`OP_COMPARE_EQ/NE/LT/LE/GT/GE/IS/IS_NOT/IN/NOT_IN`。

### 1.8 迭代、返回、其他

`OP_GET_ITER`、`OP_FOR_ITER`（i32 rel）、`OP_RETURN`、`OP_YIELD`、`OP_ASSERT`（u8 has_msg）、`OP_IMPORT_MODULE`（u32 module_idx）、`OP_IMPORT_ATTR`（u32 name_idx）、`OP_LOAD_LOCALS`、`OP_HALT`。

### 1.9 新特性指令

| 指令 | 操作数 | 说明 |
|------|--------|------|
| `OP_TYPE_CHECK` | u32 desc_idx, u8 mode | mode 0=`as`，1=`satisfies`，2=`instanceof` |
| `OP_NON_NULL` | — | `x!` |
| `OP_TYPEOF` | — | 类型名字符串 |
| `OP_CHAN_SEND` / `OP_CHAN_RECV` | — | 阻塞收发 |
| `OP_CHAN_TRY_RECV` / `OP_CHAN_TRY_SEND` | — | 非阻塞，select 用 |
| `OP_GO` / `OP_DEFER` | u8 isMethod, u16 npos, u16 nkw, nkw*u32 | 新线程/延迟调用 |
| `OP_PUSH_TRY` | u32 handler_idx | 压入活动异常处理器（同时记录当前值栈深度） |
| `OP_POP_TRY` | — | 弹出活动异常处理器 |
| `OP_RAISE` | — | 抛出栈顶异常对象 |
| `OP_RERAISE` | — | 重新抛出当前异常（裸 `raise` / finally 结束时） |
| `OP_DELETE_NAME` | u32 name_idx | 删除全局绑定，不存在抛 `NameError` |
| `OP_DELETE_ATTR` | u32 name_idx | `del obj.attr`（栈：对象） |
| `OP_DELETE_INDEX` | — | `del obj[idx]`（栈：容器、下标） |
| `OP_DELETE_LOCAL` | u16 slot | 删除局部绑定（置未绑定哨兵，之后访问抛 `UnboundLocalError`；闭包 cell/free 由编译期拒绝） |
| `OP_RESET_CELL` | u16 idx | 新建空 `CellObj` 放回 cell 槽，供推导式每轮迭代独立 cell |
| `OP_AWAIT` | — | 协程驱动（`await`） |
| `OP_MAKE_CONCEPT` | u32 name_idx, u32 methods_const_idx | 构造概念类型对象（供 `isinstance` 方法集检查） |
| `OP_IMPORT_STAR` | u32 module_idx | `from m import *`：按模块 `__all__`（缺省跳过 `_` 私有名）拷入当前模块 |
| `OP_EXC_MATCH` | — | 栈: exc, cls → bool；`except` 子句类型匹配，等价 `isinstance` |
| `OP_SET_ATTRS` | u8 kind, u16 n | 属性元表 / 扩展方法登记：kind 0=函数/类、1=类字段（多一个字段名）、2=extend 扩展方法（栈: 类型对象, 方法名, 方法函数，n=1）；kind 0/1 栈: target, [field_name], name1, value1, …, nameN, valueN |
| `OP_LOAD_METHOD_SOFT` | u32 name_idx | UFCS：栈 obj → func, self；方法槽优先，未命中回退全局同名函数、obj 作首参 |

### 1.10 异常表（excTable）

每个 `IRFunc` 带一张异常处理器表，条目为
`ExcHandlerEntry { start, end, target, typeIdx }`：

| 字段 | 含义 |
|------|------|
| `start` / `end` | 该条目覆盖的字节码区间 `[start, end)` |
| `target` | 命中后跳转的 handler 起始 ip |
| `typeIdx` | `except` 类型名的名字池下标；`UINT32_MAX` = 裸 `except` |

运行时 `Frame` 维护 `tryStack`（活动条目 + 进入时的值栈深度）。异常发生时
VM 从栈顶向下查找「区间覆盖出错指令且类型匹配」的条目，命中则把值栈回滚到
记录深度、把异常对象压栈并跳到 `target`；未命中则**写进待传播槽并返回
`excMark()`**，由调用者帧接着找自己的 handler（不再用 C++ `throw` 传 x-lang
异常，见 [VM 实现](VM.md) §8.1）。
`finally` 用一条覆盖整个 try 区域的裸条目实现，其 `target` 块末尾是 `OP_RERAISE`。
含异常表的函数不进入 JIT（`OP_RAISE` 等指令也不在 JIT 支持子集内）。

## 2. 操作数编码与解码

`OpInfo { name, fmt }` 描述每条指令的操作数格式（`"none"`、`"u16"`、`"u32"`、`"i32"`、`"u32,u16,u16,var-u32"` 等），由 `opInfo(op)` 返回。

`DecodedInsn` 统一承载解码结果：

```cpp
struct DecodedInsn {
    uint8_t op;
    size_t length;          // 指令总字节数（含操作数）
    uint32_t u32a = 0, u32b = 0;
    uint16_t u16a = 0, u16b = 0;
    int32_t i32a = 0;
    uint8_t u8a = 0;
    vector<uint32_t> varU32;
};
```

`decodeInsn(code, size, ip)` 按 `fmt` 读取操作数并计算长度。VM 主循环直接用 `Frame::rdU8/rdU16/rdU32/rdI32` 顺序读取，而 JIT 支持性检查与反汇编用 `decodeInsn`，三者共享同一编码定义。

## 3. IR 数据结构

### 3.1 IRConst

```cpp
enum IRConstType : uint8_t { KC_NONE, KC_BOOL, KC_INT, KC_FLOAT, KC_STR };
struct IRConst { uint8_t type; union { bool b; int64_t i; double d; }; string s; };
```

### 3.2 IRFunc

```cpp
struct IRPos {                 // 源码位置条目（二进制 v6 起完整保存）
    uint32_t ip = 0;           // 指令起始字节偏移
    uint32_t line = 0, col = 0;          // 1-based 码点
    uint32_t endLine = 0, endCol = 0;    // 覆盖范围的结束位置
};

struct IRFunc {
    string name;
    uint32_t name_idx;
    uint8_t flags;            // FF_GENERATOR / FF_METHOD / FF_LAMBDA /
                              // FF_MODULE / FF_CLASSBODY / FF_VARARG
    uint16_t n_params, n_locals, n_cells, n_free;
    uint16_t kwonlyStart;     // 仅关键字参数起始 slot（二进制 v5 起）
    vector<uint32_t> free_names, cell_names, local_names;
    vector<uint8_t> code;
    vector<uint32_t> param_anno_idx;
    uint32_t return_anno_idx, doc_idx;
    vector<string> type_params;
    vector<IRPos> lineTable;
};
```

`lineTable` 由 `Compiler::markPos()` 在语句/表达式生成时写入（同一行列去重），是反汇编源码范围、运行时错误插入符与 `sourcemap` 的统一位置来源。

`n_locals` 即帧大小；`local_names` 中 `UINT32_MAX` 表示隐藏临时槽。

### 3.3 IRClass

```cpp
struct IRClass {
    string name;
    uint32_t name_idx, body_func;
    uint8_t flags;            // CF_INTERFACE / CF_ENUM
    vector<string> interfaces;
    vector<pair<uint32_t, uint32_t>> varAnnots;
    uint32_t doc_idx;
};
```

### 3.4 IRProgram

见 [架构文档](../ARCHITECTURE.md#3-ir-设计)：常量池、名字池、函数表、类表、模块表、扩展表、概念表、`main_func` 等。

`addConst()` / `addName()` / `addFunc()` 负责去重与索引分配。

## 4. 二进制序列化

### 4.1 格式

```
magic(6)  "LAXIR\0"
u16       version（当前为 6）
u32       flags
str       source_name
u32       main_func

u32       consts.size()
  per const: u8 type + 按类型写入（KC_NONE 无载荷 / u8 bool / i64 / f64 / str）

u32       names.size()          per: str
u32       funcs.size()          per: 见下
u32       classes.size()        per: 见下
u32       moduleVarAnnots.size() per: u32,u32
u32       extensions.size()     per: str name + bytes
u32       concepts.size()       per: str name + str methods
u32       modules.size()        per: u8 kind + u32 func_idx + str name + str path

-- v4 起（包机制）--
u32       exports.size()        per: str name + u8 kind
u32       registrySeed.size()   per: str path + str name + u8 type + i64/f64/str 载荷
str       pkg_name
str       pkg_version
u32       embeddedPkgs.size()   per: str name + bytes（该包的 export.e）
```

函数表条目内的位置表与仅关键字槽按版本区分：v5 在条目尾部多一个 `u16 kwonlyStart`；v6 把 `lineTable` 每条从 `(ip, line)` 扩展为 `(ip, line, col, endLine, endCol)`。

`str` 编码为 `u32 长度 + 字节`；`bytes` 同理。

**v4 四个新段的作用**：

| 段 | 写入方 | 消费方 |
|----|--------|--------|
| `exports` | `export.x` 严格导出模式编译（`Compiler::checkNameConflicts`） | `xen pack build` 统计导出面；`import` 冲突诊断 |
| `registrySeed` | `xen run` / `xen build .` 从 `x.json` 的 `registry` 段读取 | `registry.open("project")` 首次打开时播种 |
| `pkgName` / `pkgVersion` | 同上 | 运行时自省、错误信息 |
| `embeddedPkgs` | `xen build .` 焊入 `dependencies` 的 `export.e` | `VM::builtinModule()` 解析 `import` |

### 4.2 函数表条目

```
u32 name_idx
u8  flags
u16 n_params, n_locals, n_cells, n_free
u32 free_names.size()   + n*u32
u32 cell_names.size()   + n*u32
u32 local_names.size()  + n*u32
u32 line
u32 code.size()         + bytes
u32 param_anno_idx.size() + n*u32
u32 return_anno_idx
u32 doc_idx
u32 type_params.size()  + n*str
u32 lineTable.size()    + n*(u32,u32,u32,u32,u32)   // v6+；旧版 n*(u32,u32)，col/end* 置 0
u32 excTable.size()     + n*(u32,u32,u32,u32)       // v2+
u16 kwonlyStart                                     // v5+
```

### 4.3 类表条目

```
u32 name_idx
u8  flags
u32 body_func
u32 line
u32 interfaces.size()   + n*str
u32 varAnnots.size()    + n*(u32,u32)
u32 doc_idx
```

### 4.4 实现要点

- `W` / `R` 辅助类封装 `u8/u16/u32/i64/f64/str/bytes` 的读写与边界检查（`R::need()`）；
- `serializeIR()` 顺序写入各表；`deserializeIR()` 按相同顺序读取并校验魔数；
- 版本历史：
  - **1** = 初版；
  - **2** = 函数表增加异常处理器表（`excTable`）；
  - **3** = 模块表增加 `path`；
  - **4** = 尾部新增导出面（`exports`）、注册表种子（`registrySeed`）、包标识
    （`pkgName`/`pkgVersion`）与内嵌包（`embeddedPkgs`）四段；
  - **5** = 函数表增加 `u16 kwonlyStart`（仅关键字参数起始槽）；
  - **6** = 位置表每条扩展为 `(ip, line, col, endLine, endCol)`（支持列与范围插入符/sourcemap）。
- **向后兼容**：`deserializeIR()` 接受 v1–v6；读端按版本条件读取（`ver >= 2` 读 excTable，
  `ver >= 3` 读 path，`ver >= 4` 读包机制段，`ver >= 5` 读 kwonlyStart，`ver >= 6` 读完整位置表），
  旧版本缺失字段用默认值；`ver > 6` 直接报「不支持的 IR 版本」，避免误读未知格式。

此格式同时用于 `xen build` 的独立程序与嵌入模式加载，见 [打包与扩展实现](PACKAGING.md)。

## 5. 反汇编

`disassemble(prog)` 输出：

```
; lax IR disassembly — <source_name>
; constants: N, names: N, funcs: N, classes: N

func[0] <module> (params=0, locals=0, cells=0, free=0, module)
     0: MAKE_FUNCTION func=1 defaults=0 free=0
     9: STORE_GLOBAL fib (0)
    ...
```

实现遍历每个函数，用 `decodeInsn()` 逐条解码，先输出固定字段（opcode 名与数字操作数），再按 `OpInfo::fmt` 解析变长操作数（如 `var-u32`）与 name/const 引用（附注释显示值）。跳转目标由相对偏移计算后以 `-> target` 形式显示；每条指令末尾查 `lineTable` 取最后一条 `ip <= 当前ip` 的位置，输出 `; L行:列-行:列` 源码范围（与运行时错误插入符、sourcemap 共用同一份位置表）。

`xen ast --disasm` 调用此函数。
