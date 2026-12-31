# VM 实现

对应源码：`src/vm.h`、`src/vm.cpp`。

## 1. 执行帧

```cpp
struct Frame {
    const IRFunc* fn = nullptr;
    vector<Value> locals;      // 局部变量槽（含参数）
    vector<Value> cells;       // 本函数定义的 cell
    vector<Value> derefs;      // 继承的外层 cell
    vector<Value> stack;       // 求值栈
    size_t ip = 0;             // 指令指针
    size_t insnIp = 0;         // 当前指令的起始 ip（异常匹配用，见 §8）
    ModuleObj* module = nullptr;
    Frame* prev = nullptr;
    GeneratorObj* gen = nullptr;                    // 非空：生成器挂起态
    vector<pair<Value, CallArgs>> defers;           // defer 列表（LIFO）
    vector<pair<uint32_t, uint32_t>> tryStack;      // 活动异常条目（hi + 进入时值栈深度）
    Value curExc;                                   // 当前处理中的异常（裸 raise 用）

    uint8_t rdU8(); uint16_t rdU16(); uint32_t rdU32(); int32_t rdI32();
};
```

操作数读取直接推进 `ip`，小端序。生成器挂起时，`locals/cells/derefs/stack/ip/module` 被整体保存到 `GeneratorObj`，恢复时重建帧。

**帧复用。** 每次调用都 `new Frame` 意味着 4 个 vector 的分配与释放。`callFunction` / `callFast` 从 `thread_local` 的空闲帧池取帧（`FrameHold`，RAII 归还），归还时只 `clear()`、保留 capacity。安全性依赖 `execute()` 在**所有**出口（正常返回 / 各类异常）都把 `&frame` 从 `callStack` 弹出——帧归还时不可能还有指针指向它。

## 2. 主循环

`VM::run(prog)`：

1. 设置 `prog`、注册内置函数与模块；
2. 创建模块帧，调用 `execute()` 执行 `main_func`。

`VM::execute(Frame&)` 是核心：

```cpp
callStack.push_back(&frame);
for (;;) {
  try {
    while (true) {
        if (frame.ip >= code.size()) { callStack.pop_back(); return Value(); }
        uint8_t op = code[frame.ip++];
        switch (op) { ... }   // 逐指令分派
    }
  } catch (RaisedException& re) {
    // C++ 助手抛上来的 x-lang 异常：先在本帧找 handler
    if (dispatchException(frame, re.exc)) { lastBacktrace.clear(); continue; }
    return propagateExc(std::move(re.exc));   // 见 §8
  } catch (RuntimeError& e) {
    ...
  } catch (...) {
    if (lastBacktrace.empty()) lastBacktrace = backtrace();
    callStack.pop_back();
    throw;
  }
}
```

- 栈操作 `pop()` / `push()` 带下溢检查；
- 指令分派覆盖 [IR 文档](IR.md) 中全部指令；
- 运算、比较、索引、迭代等委托给 `obj.cpp` 中的通用实现；
- 函数走到代码末尾时隐式返回 `None`；
- `OP_HALT` 结束主程序。

### 2.1 关键指令处理

- `OP_PUSH_CONST`：按 `IRConst` 类型构造 `Value`；
- `OP_LOAD/CELL/DEREF/GLOBAL`：按 `VarKind` 读取，cell 为 `CellObj`，derefs 承接闭包变量；
- `OP_CALL*`：从栈上取出 callable 与参数（栈布局 `[func, self?, pos..., kw...]`）。
  纯位置参数 + 直接调用用户函数时走 `callFast()` 快路径（实参以父帧栈切片的形式
  直接绑定进新帧，不构造 `CallArgs`）；其余情况组装 `CallArgs` 后调
  `callValueImpl()`。两条路径都要检查返回值是不是 `excMark()`（见 §8）；
- `OP_BUILD_*`：构造容器对象，`OP_BUILD_SLICE` 按 flags 设置 lower/upper/step；
- `OP_FOR_ITER` / `OP_GET_ITER`：迭代器推进，耗尽时跳转；
- `OP_YIELD`：检查 `frame.gen` 非空，把当前帧状态保存到生成器，返回 `yieldMark()`；
- `OP_RAISE` / `OP_RERAISE`：先在本帧的 `excTable` 里找 handler（`dispatchException`），
  接不住才走 `propagateExc()` 向上传播，**不再 throw**；
- `OP_RETURN`：先执行 `frame.defers`（LIFO），再返回值；
- `OP_IMPORT_*`：加载模块并压栈/取属性；
- `OP_SET_ATTRS`：按 kind 分派——0 写函数 / 类元表，1 写类字段元表（额外从栈取字段名），2 把扩展方法注册进目标类型的方法槽；扩展槽重复或与类方法 / 内建方法同名时运行期拒绝覆盖并抛 `扩展方法冲突`（编译期已判定的冲突不会走到这里）；
- `OP_LOAD_METHOD_SOFT`：UFCS 方法槽优先——`opLoadMethod(f, nameIdx, /*soft=*/true)` 先在类方法 / 扩展槽 / 内建方法中按整数 uid + 类型 id 查找，命中按方法调用，未命中回退为全局同名函数并把接收者作为首参；
- 新特性指令见 [并发实现](CONCURRENCY.md)。

## 3. 调用

调用链有三层，职责严格分开：

| 函数 | 角色 | 异常语义 |
|------|------|----------|
| `callValueImpl(callable, args)` | 不抛的分派核心 | x-lang 异常以「待传播槽 + `excMark()`」返回 |
| `callValue(callable, args)` | C++ 助手用的入口 | 看到哨兵就 `throw RaisedException(takePendingExc())` |
| `callFast(fn, argv, npos)` | 实参为父帧栈切片的快速路径 | 同 `callValueImpl` |
| `callFunction(fn, args)` | 通用路径（绑定参数 → `execFrame`） | 同 `callValueImpl` |
| `execFrame(fn, frame)` | 参数已绑定后的执行（JIT 分派 / 解释执行） | 同 `callValueImpl` |

### 3.1 `callValueImpl` / `callValue`

`callValueImpl` 按 callable 类型分派：

- `FuncObj`（字节码函数）→ `callFunction()`；
- 内建/原生函数 → 直接调用 `native`；
- `ClassObj` → 构造实例：创建 `InstanceObj`，调 `__init__`（用 `callValueImpl` 而不是
  `callValue` —— `__init__` 里 raise 的异常要以 `excMark` 的形式交回上一层帧，
  而不是在这里变成 C++ 异常）；
- `BoundMethodObj` → 把 `self` 插入参数首位后调用底层函数；
- 实例的 `__call__` → 同样走 `callValueImpl`；
- 内建类型类对象 → 类型转换；
- 不可调用 → `TypeError`。

`callValue` 是它的薄包装：结果是 `excMark()` 时把待传播槽里的异常取出来重新抛成
`RaisedException`。这是**解释器帧链与 C++ 助手之间的边界**——`loadAttr` /
`binaryOpValues` / 原生函数 / 迭代器 / `builtins.cpp` / `obj.cpp` / `stdlib.cpp`
里那些既有调用点一行都不用改，语义完全不变。只有「解释器帧 → 解释器帧」这条
最热的路径上不再有 C++ 栈展开。

### 3.2 `callFast` / `callFunction` / `execFrame`

`callFast` 只覆盖最常见形态：普通用户函数 + 纯位置参数，把父帧栈上的实参
**直接拷进**新帧的 `locals`，跳过 `CallArgs` 的构造与两次搬运。其余情况
（原生函数、`*args`/`**kwargs`、生成器、泛型约束、缺参数需要报错文案）一律
回退 `callFunction`，保证语义只有一份实现。

`callFunction` 与 `callFast` 共用 `execFrame`：

1. `FrameHold` 从帧池取帧，`bindArgs()` 绑定参数；
2. **JIT 接入点**：若 `jit && enabled && !inGoroutine && !(FF_GENERATOR) &&
   excTable.empty()`，走 `jit->resolve()`（`thread_local` 无锁缓存，未编译函数
   不碰互斥锁）；命中则先 `stack.resize(need)` 预分配值栈槽，再 `callStack.push_back`
   → 调生成码 → `callStack.pop_back`；
3. JIT 返回 0 = 正常；1 = 运行时错误（`throw RuntimeError`）；2 = 回退解释执行；
   助手捕获到 x-lang 异常时写进 `jitHasRaised()`（见 [JIT 实现](JIT.md) §5），
   这里同样**不 throw**，而是写进待传播槽并返回 `excMark()`；
4. 未命中 JIT 则 `execute(frame)` 解释执行；
5. 生成器函数在首次调用时创建 `GeneratorObj` 而不立即执行。

### 3.3 `bindArgs(locals, irf, defaults, args, nameStrs)`

- 按 `n_params` 绑定位置参数（含被 `CALL_METHOD` 插入的 self）；
- 关键字参数按名字绑定；
- 缺失参数用 `defaults`（尾部对齐）；
- 多余位置参数在 `FF_VARARG` 时打包为元组；
- 为 cell 变量创建 `CellObj`（通过 `OP_MAKE_FUNCTION` 传入的 cell 列表）；
- ≤64 个形参用位掩码记录绑定情况，避免每次调用一次堆分配。

## 4. 生成器

```cpp
Value VM::generatorNext(GeneratorObj* g);
```

- 首次调用：从 `g->fn` 重建帧并 `execute()`；
- 后续调用：从 `g` 恢复 `locals/cells/derefs/stack/ip`，继续执行；
- `OP_YIELD` 保存状态并返回 yield 值；
- 执行结束抛 `StopIteration`；
- 生成器体内 raise 且本帧接不住时，把生成器标记为 `done`（Python 语义：抛过
  异常的生成器即耗尽），并把异常转回 `RaisedException` 交给调用方——
  `generatorNext` 是 C++ 助手边界，这里必须抛；
- `await` 的实现复用此接口驱动到完成（见 [并发实现](CONCURRENCY.md)）。

## 5. 模块

- `loadModule(idx)`：按 `IRModuleEntry` 加载，结果缓存于 `loadedModules`（按 IR idx）；
  - `IRMOD_BUILTIN` → `builtinModule(name)`，惰性创建；
  - `IRMOD_FILE` → 执行对应模块函数得到 `ModuleObj`；
- `builtinModule(name)`：调用 `createBuiltinModule()` 并缓存于 `builtinModules`；
- 模块加载用 `modMutex` 保护，支持 goroutine 并发导入；文件/包模块加载前先登记占位 `ModuleObj`（循环导入双方可看到模块对象），执行完成后填满导出绑定；
- `OP_IMPORT_STAR`：读取模块 `__all__`（必须为字符串列表，否则 `ImportError`），缺省导出所有不以 `_` 开头的名字；通过 `ModuleObj::getGlobal` 加锁读取；
- 模块运行时命名空间包含常量、函数、类、interface、concept 与类型别名（`dir`/`getattr` 直接读取模块全局表）；
- **包模块回落**：`builtinModule(name)` 未命中内置模块时，依次尝试
  1. `prog->embeddedPkgs`（`xen build .` 焊入的依赖 `export.e` 字节）；
  2. 磁盘安装目录（`pkgFindInstalledExport`：项目 `.x/module/` → 全局 `$X_HOME/module/`）；
  命中后走 `loadPkgModule(bytes, name)`：`deserializeIR` → 程序存进 `pkgProgs`
  （`shared_ptr` 保证函数对象引用的程序不被释放）→ 切 `ProgScope` 执行模块体；
- **跨程序调用的常量池切换**：JIT 把常量内联进生成码，用的是「编译时程序」的常量池。
  `execFrame` 在 `jit->resolve` 前后把 `jit->consts` 指向 `FuncObj::ownerProg->consts`，
  返回前切回——漏掉这步，跨包调用会读到另一个程序的常量，结果静默错误；
- 模块体里 raise 且无人接住时，`loadModule` 把 `excMark()` 转回
  `RaisedException` —— 它的调用方是解释器帧（`OP_IMPORT`），由那里的
  `catch (RaisedException&)` 接着找 handler。

## 6. 内置注册

```cpp
void registerBuiltin(name, fn);             // 全局
void registerBuiltinInModule(m, name, fn);  // 模块内
bool findBuiltin(name, out);
Value makeNative(name, fn);                 // 包装为 FuncObj
```

`NativeFunction = std::function<Value(VM&, CallArgs&)>`，C++ lambda 直接作为内建函数实现。

## 7. 运行时编译

```cpp
Value doCompile(src, filename, mode);   // 调用 Compiler + serializeIR 生成 CodeObj
Value doExec(code, globals);            // 反序列化 IR 并执行模块函数
Value doEval(expr, globals);            // 编译为表达式并取结果
```

`compile` / `exec` / `eval` 内置函数由此实现，代码对象为 `CodeObj`（持有序列化 IR 字节）。
`doExec` 同样是 C++ 助手边界：`execute(frame)` 返回 `excMark()` 时转回
`RaisedException`，并保证 `prog`（thread_local 当前程序）在异常路径上也被正确还原。

## 8. 异常传播与回溯

### 8.1 两级异常模型

x-lang 的异常分两类，语义一致但**传播方式不同**：

| 类型 | 例子 | 传播方式 |
|------|------|----------|
| x-lang 异常对象 | `raise ValueError(...)`、`ZeroDivisionError` | 待传播槽 + `excMark()` 哨兵 |
| C++ 运行时错误 | `RuntimeError`（`runtimeError()`）、栈下溢、`RecursionError` | 仍走 C++ `throw` |

**为什么不用 C++ 异常传 x-lang 异常**：一次 `throw RaisedException` 的代价是
`__cxa_allocate_exception` + 两阶段栈展开（`__gxx_personality_v0` /
`_Unwind_Find_FDE`）。实测 10 万次 `raise`+`except` 要 224ms（CPython 21ms），
且开销与 JIT 无关——全在栈展开上。

**机制**（`src/vm.h` 的 `VM::pendingExc` / `excMark()`，tag `0xDEAE`）：

1. 本帧找不到 handler 时**不抛**，把异常对象写进 thread_local 的待传播槽，
   并返回哨兵值 `excMark()`；调用方看到哨兵就接着在**自己的**异常表里找 handler，
   找不到继续向上。
2. 只有穿过 C++ 助手（`loadAttr` / `binaryOpValues` / 原生函数 / 迭代器 / `callValue`）
   时才转回 `throw RaisedException`，保持那些调用点的既有语义不变。
3. 最外层（`callStack` 只剩本帧且非 goroutine）转成 `UncaughtException` 交给
   main 打印。

`execute()` 里两个 lambda 是这套机制的中枢：

```cpp
auto propagateExc = [&](Value exc) -> Value {
    if (lastBacktrace.empty()) lastBacktrace = backtrace();
    bool outermost = (callStack.size() <= 1) && !inGoroutine;
    callStack.pop_back();
    if (outermost) throw UncaughtException(exceptionToString(exc));
    setPendingExc(std::move(exc));
    return excMark();
};
auto adoptPending = [&]() -> bool {
    Value exc = takePendingExc();
    if (dispatchException(frame, exc)) { lastBacktrace.clear(); return true; }
    propagateExc(std::move(exc));
    return false;   // 调用方必须立刻 return excMark()
};
```

哨兵的产生点与消费点必须一一闭合：`OP_CALL` 的 `callFast` 快路径与
`callValueImpl` 通用路径、`OP_MAKE_CLASS` 的类体、`execFrame` 的 JIT 出口、
`generatorNext` / `loadModule` / `doExec` / `run` 的 `execute(frame)` 返回值，
以及 JIT 助手 `lax_jit_call`。漏掉一处就会把哨兵当成普通 `Value` 传进用户代码。

### 8.2 handler 匹配（`dispatchException`）

```cpp
bool VM::dispatchException(Frame& frame, const Value& exc);
```

每个 `IRFunc` 带一张异常表 `excTable`（见 [IR 文档](IR.md) §1.10），条目为
`{start, end, target, typeIdx}`。`Frame` 维护 `tryStack`（活动条目 + 进入时的
值栈深度）。匹配规则从栈顶向下：

- 只处理**覆盖出错指令**（`frame.insnIp ∈ [start, end)`）的条目；
- `typeIdx` 非 `UINT32_MAX` 时按 `excTypeMatch`（类继承链）匹配类型名；
- handler 自身入口处再抛的异常交给外层，避免同一处理器自我循环；
- 命中则值栈回滚到记录深度、把异常对象压栈供 `except ... as e` 绑定，
  并把 `ip` / `insnIp` 改到 `target`；未命中返回 false。

`finally` 用一条覆盖整个 try 区域的裸条目实现，其 `target` 块末尾是 `OP_RERAISE`。

### 8.3 回溯

- `XError`（含文件/行/列）用于编译期错误；`RuntimeError` 用于运行时；
- `VM::callStack` 是 `thread_local vector<Frame*>`，每帧入栈/出栈；
- `backtrace()` 从栈顶到栈底生成 `File "x", line N, in func` 格式文本；每帧位置取自 `fn->lineTable` 最后一条 `ip <= frame.ip` 的 `IRPos`，同时取出列 `col` 与范围跨度 `endCol-col`（同行为多字符 span），最内层帧的 `file/line/col/span` 供 CLI 打印 `^~~~` 插入符；
  - **文件名取帧所属模块的 `ModuleObj::path`**，不是主脚本名：子模块里的函数
    过去一律显示主脚本，导致「报错指向 `agent.x` 第 105 行，而那一行是空行」
    这类误导（行号来自子模块，文件名却来自主脚本）；
  - 主脚本的 `path` 是 `IRProgram::source_name`；绝对路径落在当前工作目录下时
    显示成相对路径（`world.x` 而不是 `/home/me/box/world.x`）；
- 异常传播时捕获并把最内层回溯存入 `lastBacktrace`，同时把最内层帧的文件/行
  记入 `lastErrorFile` / `lastErrorLine`，供 CLI 在错误消息下面直接打印那一行源码；
- `runtimeError(msg)` 抛出 `RuntimeError`，位置信息取当前帧的 `lineTable`；
- **handler 命中后 `lastBacktrace.clear()`**：异常被接住就不算「出错」，
  后续再出错时回溯要重新生成，不能沿用上一次的。

## 9. 扩展与统计

- `loadExtension(path)` / `loadEmbeddedExtensions(exts)` 见 [打包与扩展实现](PACKAGING.md)；
- `traceMode` 打开时，主循环打印指令跟踪；
- `insnCount`、`jitCompiled`、`jitHits` 记录执行统计；
- `jitRegions` 保存 JIT 分配的可执行内存，析构时释放。
