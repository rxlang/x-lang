# 架构文档

本文档描述 x-lang 的整体架构、编译管线、执行引擎与模块关系。各模块的细节见 [实现文档总览](Achieve/README.md)。

## 1. 总体视图

x-lang 是一个「**编译到字节码 + 虚拟机解释 + 热点 JIT**」三段式运行时。编译器与运行时被链接进同一个可执行文件 `xen`；`xen build` 利用这一点，把自身二进制与序列化后的 IR 拼接成独立程序。

```
                     编译期（Compiler）                              运行期（VM）
  ┌────────┐  token  ┌────────┐   AST   ┌──────────┐  IRProgram  ┌─────────┐
  │ 源码.x │ ───────▶│ Lexer  │ ───────▶│  Parser  │ ──────────▶│ Compiler│
  └────────┘         └────────┘         └──────────┘             └────┬────┘
                                                                     │ 序列化
                                                                     ▼
                                                       ┌───────────────────────┐
                                                       │ IRProgram（常量/名字/  │
                                                       │ 函数/类/模块/扩展表）  │
                                                       └───────────┬───────────┘
                                                                   │
                        ┌──────────────────────────────────────────┼──────────────┐
                        │                                          │              │
                        ▼                                          ▼              ▼
              ┌──────────────────┐                    ┌─────────────────┐  ┌────────────┐
              │ xen build 自拼接 │                    │ VM::run → execute│  │ ast --disasm│
              │ → 独立可执行文件 │                    │ （逐指令分派）   │  │ 反汇编查看 │
              └──────────────────┘                    └────────┬────────┘  └────────────┘
                                                               │ 热点调用
                                                               ▼
                                                      ┌────────────────────┐
                                                      │ JitEngine → 本地代码│
                                                      │ （SLJIT 单后端，四架构）  │
                                                      └────────────────────┘
```

## 2. 编译管线

### 2.1 阶段划分

| 阶段 | 输入 → 输出 | 主要文件 | 职责 |
|------|------------|----------|------|
| 词法分析 | 源码文本 → `Token` 流 | `lexer.cpp` | 标识符、数字、字符串（含 f-string 分段）、运算符、缩进栈、注释 |
| 语法分析 | `Token` 流 → AST | `parser.cpp` | 递归下降，表达式优先级链，语句/类型/match 模式解析 |
| AST 构建 | AST 节点 | `ast.h/.cpp` | 节点基类、`Visitor` 双分发、`_fields` 反射、JSON dump |
| 作用域分析 | AST → 作用域树 | `compiler.cpp` | `Local/Cell/Free/Global/Builtin` 变量分类，闭包捕获分析 |
| 代码生成 | AST → 字节码 | `compiler.cpp` | 语句/表达式生成、跳转回填、行号表、import 预处理 |
| 优化 | IR → IR | `compiler.cpp` | 跳转链合并、常量/名字池去重（构建期完成） |
| 序列化（可选） | IR → 字节流 | `ir.cpp` | 二进制持久化，供打包与嵌入模式使用 |

### 2.2 编译入口

`Compiler::compileSource(src, sourceName)` 与 `Compiler::compileFile(path)` 是对外入口。流程为：

1. `Lexer::tokenize()` 产生 token；
2. `Parser::parseModule()` 产生 AST；
3. `expandMacros()` 编译期 AST → AST 卫生宏展开（gensym 重命名、禁止递归、深度上限 16，先于作用域分析）；
4. `checkExpansionConflicts()` 检查宏 / `extend` / 属性元表的编译期展开冲突（`编译期展开冲突：…` 定位到行）；
5. `desugarUFCS()` 给「模块顶层有同名函数」的 `x.f(...)` 调用打 `Call.ufcs` 标记（不改调用结构，运行期走 `OP_LOAD_METHOD_SOFT`）；
6. `buildCtxTree()` / `collectScopes()` / `resolveScope()` 建立函数上下文与作用域树；
7. `assignIRIndices()` 给函数/类分配 IR 索引；
8. `genFunction()` 逐函数生成字节码；
9. `optimize()` 做跳转链合并；
10. 返回 `IRProgram`。

`CompileOptions` 控制 import 查找目录、优化开关、文件读取回调与模块缓存。

**统一位置模型**：每条指令在 `IRFunc::lineTable` 里记录 `IRPos{ip, line, col, endLine, endCol}`（1-based 行列按码点），反汇编 `; L行:列-行:列` 注释、运行时错误回溯的 `^~~~` 插入符与 `sourcemap` 模块共享这一份数据。`peg` 产出的 `GenericNode` 复用同一口径（另有 0-based `start/end/span` 与 UTF-8 `byte_start/byte_end`），并可直接被 `ast.dump/walk/NodeVisitor` 消费。

**属性 / 宏 / 方法扩展（已落地）**：扩展仍复用现有管线，不另起重机制——属性进轻量元表（`__attrs__` / `__field_attrs__` / `__method_attrs__`）供反射 / `cordis` / `util.ServiceLoader` / `proxy` 直接查；宏为编译期 AST → AST 的卫生宏（`expandMacros`，gensym 重命名 + 深度上限，先于作用域分析）；`extend` 把扩展方法按类型 id 注册进方法槽，UFCS 在编译期标记调用点并由 `OP_LOAD_METHOD_SOFT` 按「方法槽优先、全局同名函数兜底」以整数 uid / 类型 id 分派，不扫字符串。详见 [FEATURES §12](FEATURES.md#12-属性--卫生宏--方法扩展已落地)。

## 3. IR 设计

`IRProgram` 是编译产物的数据结构，包含：

| 表 | 内容 |
|----|------|
| `consts` | 常量池：`None` / bool / int / double / string，构建时去重 |
| `names` | 名字池：全局变量名、属性名、关键字参数名 |
| `nameIds` | 与 `names` 平行：每个名字的**全局 id**（`internUid`，进程内唯一小整数），编译期填好 |
| `funcs` | 函数表：字节码、参数/局部/cell/free 数量、反射元数据、行号表 |
| `classes` | 类表：类体函数索引、标志（`CF_INTERFACE` / `CF_ENUM`）、接口列表、注解 |
| `modules` | 模块表：内置模块或文件模块入口函数 |
| `extensions` | 内嵌扩展（`.so` 字节） |
| `concepts` | 概念注册表 |
| `exports` | 导出面（v4）：名字 + 种类（FUNC/CLASS/IFACE/BOX/CONST），export 模式编译时登记 |
| `registrySeed` | 项目级注册表种子（v4）：x.json `registry` 段编译期焊入，运行时首开播种 |
| `pkgName` / `pkgVersion` | 包标识（v4） |
| `embeddedPkgs` | 内嵌包（v4）：包名 → `export.e` 字节，`xen build` 项目模式焊入依赖 |
| `funcs[].kwonlyStart` | 仅关键字参数起始槽（v5） |
| `funcs[].lineTable` | 源码位置表：`(ip, line, col, endLine, endCol)`（v6 起含列与结束位置） |
| `main_func` | 主模块函数索引 |

指令按用途分为：栈操作、常量/变量读写、属性/下标、调用/构造、容器构建、控制流、运算与比较、迭代与返回、生成器与断言、import、新特性（类型检查、通道、并发、await）等。每条指令的操作数编码由 `opInfo()` 描述，`decodeInsn()` 统一解码，供 VM、JIT 和反汇编共用。

序列化格式以 `LAXIR\0` 魔数开头，后跟 u16 版本（**当前 v6**，反序列化兼容 v1–v6）与各表的长度前缀数据；v4 在尾部新增 exports / registrySeed / pkgName / embeddedPkgs 四段，v5 在函数表增加 `kwonlyStart`，v6 把行号表扩展为 `(ip, line, col, endLine, endCol)`。详见 [IR 实现文档](Achieve/IR.md)。

## 4. 执行引擎

### 4.1 虚拟机

`VM::run(prog)` 建立主帧并调用 `execute()`。`execute(Frame&)` 是核心分派循环：

- 每帧持有 `locals`（局部变量槽）、`cells`、`derefs`、`stack`、`ip`、`module`、`gen`（生成器挂起态）、`defers`（延迟调用）、`tryStack`（活动异常条目）；
- 指令从 `fn->code[frame.ip++]` 取出，操作数由 `rdU8/rdU16/rdU32/rdI32` 读取；
- 运算、比较、属性访问、下标等委托给 `obj.cpp` 中的通用函数；
- 调用分三层：`callValueImpl`（不抛的分派核心）/ `callFast`（实参为父帧栈切片的快速路径）/ `callFunction` → `execFrame`（JIT 分派或解释执行）；`callValue` 是 `callValueImpl` 的薄包装，供 C++ 助手使用；
- **x-lang 异常不走 C++ `throw`**：本帧找不到 handler 时把异常写进 `thread_local` 的待传播槽并返回哨兵 `excMark()`，由上一层帧接着找 handler；只有穿过 C++ 助手（`loadAttr` / `binaryOpValues` / 原生函数…）时才转回 `throw RaisedException`。理由见 [VM 实现](Achieve/VM.md) §8.1：一次 `throw` 的两阶段栈展开实测 10 万次要 224ms，改成状态位后 24ms；
- `callStack`（`thread_local`）记录活动帧用于回溯；
- `OP_RETURN` 前按 LIFO 执行 `defer` 列表。

**帧复用。** 每次调用都新建 `Frame` 意味着 4 个 vector 的分配与释放。`callFunction` 改为从线程本地空闲帧池取帧，归还时只 `clear()`、保留 capacity（`FrameHold` 用 RAII 保证 bindArgs 抛错、JIT 报错、执行中抛异常等所有路径都会归还）。安全性依赖 `execute()` 在所有出口都把 `&frame` 从 `callStack` 弹出——帧归还时不可能还有指针指向它。

### 4.2 对象模型

运行时值 `Value` 是 16 字节的 tagged union：`tag`（`NONE/BOOL/INT/FLOAT/OBJ`）+ 8 字节载荷（bool / int64 / double / `Obj*`）。标量直接内联，对象通过侵入式引用计数管理。另有两个内部哨兵 tag：`yieldMark()`（`0xDEAD`，生成器挂起）与 `excMark()`（`0xDEAE`，待传播异常），它们不是合法的语言级值，绝不能出现在值栈或变量里。

`ObjType` 定义了 str、list、tuple、dict、set、range、func、class、instance、bound method、cell、generator、iterator、file、module、code、slice、pattern、regex match、exception、token、ast node、arg parser、channel、task、lock、random、bytearray/bytes（`ByteArrayObj`，`uint8_t` 连续存储）等对象类型。容器方法以静态表形式注册（`obj.cpp`），属性访问走统一路径。

**名字 id。** 实例属性表与模块全局表的键不是 `std::string`，而是 `internUid(name)` 得到的 32 位整数。名字在编译期就知道，`IRProgram::nameIds` 在构建/反序列化时一次性翻译，运行期 `LOAD_ATTR` / `STORE_ATTR` / `LOAD_GLOBAL` 只碰整数——不再每次重算字符串哈希、不再比较字符串。这是属性/全局访问的主要成本所在，采样证实占原运行时间 10% 以上。慢路径（反射、`getattr`、内建模块注册）仍按字符串调用，内部 intern 一次。

**内建方法的单例派发。** `lst.append` 这类方法在"方法调用"语义下（`LOAD_METHOD`）不分配绑定对象：`loadAttr` 回传 `(派发函数, self)`，`CALL_METHOD` 把 `self` 作为第 0 个位置参数压入，派发函数取回后转调真实实现。派发函数按 `(类型, 方法)` 在全局开放寻址表里缓存（键是主表 `NativeMethod` 节点的地址，读路径无锁），一次分配、永久复用。值的取值语义（`x.append` 存下来再调用）仍走每次分配的 `BoundMethod`。

**字典 / 集合索引：`HashIndex` 开放寻址。** `DictObj` / `SetObj` 的哈希索引不是 `unordered_map`，而是 8 字节/槽的开放寻址表（`{指纹 fp, entries 下标 idx}`），线性探测 + 墓碑。`entries` 是保序的 `vector`，插入序即遍历序（Python 惯例）。指纹只用于快速排除与定位探测起点，真正的相等判定仍对 key 做——指纹碰撞不会串键。字典/集合字面量在编译期已知元素个数，直接 `reserve`。

**模块全局表：`GlobalTable` 分页稠密数组。** 键是名字 id，值放在按 uid 分页的数组里（64 项/页，页内位图区分「未定义」与「值为 None」）：命中路径 = `pages[uid>>6]` 取页 + 页内一次下标，两次访存、零比较、零哈希，且页一旦分配就不移动/不释放，所以 JIT 的全局读 IC 可以把页指针直接当缓存键比较。

**实例布局：隐藏类（Shape）。** 实例不是哈希表，而是 `Shape* + 值槽数组`：

- `Shape` 不可变、全进程唯一（同一组字段、同一顺序只有一个 `Shape` 对象），字段名 id → 槽下标的映射一次算好；因此「`Shape` 指针相同 ⇒ 布局相同」，可以直接拿指针当缓存键。
- 加字段沿 `Shape` 的转移边换一个新 `Shape`，转移边按 `(父 Shape, uid)` 缓存；删字段重建一个不含该字段的 `Shape`（罕见，按内容 intern 复用）。
- 槽查找前有线程本地 inline cache（形状 + 字段名 → 槽，两次比较即命中），`self.x` 最终落到一次数组下标。
- **不变量**：实例布局完全由它的 `Shape` 决定，任何字段增删都必须换成新 `Shape`，绝不原地改字段集合——否则同名不同布局的实例会共用 `Shape`，属性读写错位。`__dict__` / `dir()` / 反射按 `shape->uids` + `slots` 重建。

`ClassObj::methods` / `attrs` 的键同样是名字 id：方法解析是「先查实例槽、未命中再查类」的第二跳，每次方法调用都要走一遍。

**小对象分配器（`alloc.cpp`）。** 同一份脚本一次运行有千万级 `new/delete`，其中 ≤64 字节占八成。分配器起步 `mmap` 1GiB 虚拟地址（`MAP_NORESERVE`，物理页按需提交），按 64KiB 切 chunk，每个 chunk 只服务一个尺寸类，chunk 首字节记下类编号——释放时用「地址 & ~(64K-1)」直接取回，**不需要对象头**，也就不会给每个对象多付 16 字节。每线程每尺寸类一条侵入式空闲链表，分配 = 弹链表 / 指针加法，释放 = 压链表，全程无锁无系统调用。区域外的指针一律交回 `free()`，所以大对象和区域耗尽后的退路（普通 malloc）不会被误判。sanitizer 构建（ASAN/TSAN）下自动关闭，否则它们看不到真实的 malloc/free。

**字符串常量缓存。** `IRProgram::strCache` 为每个字符串常量留一个 `void*` 槽（元素是 `StrObj*`），首次推送时 `new` 并在槽内用 CAS 发布；缓存持有一份常驻引用，所以已发布对象永不释放，goroutine 并发读也安全。

### 4.3 JIT

JIT 基于内嵌的 **SLJIT**（`third_party/sljit/`，BSD-2-Clause）。一套 `SljitAssembler` 实现覆盖 x86-64 / x86-32 / arm64 / arm32，不再有平台专属的手写汇编后端。

触发与缓存：

- `recordCall(fn)` 统计调用次数；**含向后跳转（循环）的函数首次调用即编译**，其余达到可配置阈值（默认 8，`--jit-threshold N` 可调）后编译；
- `jitSupports(fn)` 检查函数字节码是否落在可编译子集。除了标量运算/比较/跳转，属性读写、下标读写、cell/闭包变量、容器构造、解包、`for` 迭代、`and`/`or` 短路、`MAKE_FUNCTION` 都已放行——它们统一走「通用辅助指令」`lax_jit_op`，内部直接调用解释器那份 `VM::opXxx`，因此不可能与解释器语义漂移。字符串常量也参与编译（早先"含字符串常量就整函数放弃"等于把几乎所有真实代码挡在 JIT 外）。仍不支持：`CALL_EXPAND`、`YIELD`、异常表非空的函数；
- 热路径通过 `resolve()` 的 `thread_local` 无锁缓存命中，未编译函数不碰互斥锁；
- `compileWithConsts()` 由 `SljitAssembler` 生成机器码，`sljit_generate_code()` 分配可执行内存，`JitEngine` 析构时统一释放；
- 生成的 `JitFn` 签名为 `int (*)(VM*, Frame*, Value*)`，返回 0 正常、1 错误、2 回退解释执行；
- 值栈：进入 JIT 前把 `frame->stack` 一次性 `resize` 到 `computeMaxStack()` 的上界，JIT 用 `sp`（字节偏移）单独跟踪高度，并把 `stack.data()` 缓存在 saved 寄存器里。因此**助手绝不能让 `stack` 重新分配**；`computeMaxStack()` 沿 CFG 做数据流分析（分支/循环正确取上界），低估会导致缓冲区溢出。

代码生成：

- 整数/浮点标量运算、比较走 SLJIT 内联快速路径（有符号比较用 `SLJIT_SIG_*`，浮点比较用 `SLJIT_ORDERED_*` 保证 NaN 语义与解释器一致）；
- 其余类型/对象操作通过 `lax_jit_binary` / `lax_jit_compare` 等 `extern "C"` 助手走慢速路径；
- **属性读写走隐藏类单态 IC**（`JitAttrIC`：Shape 指针 + 槽下标），命中直接数组下标，未命中退到 `lax_jit_op` 慢路径回填；**全局读走单态 IC**（`JitGlobalIC`：模块 + 页指针 + 槽址），把 `GlobalTable` 的页指针直接当缓存键比较；
- **IC 快路径的所有权顺序**：属性读快路径先拷贝新值、给新值 incref，再 release 旧值——旧对象可能是该槽值的唯一持有者（链式临时实例 `f().field` 常见），先释放会 use-after-free；`g_sharedRefs` 非零时属性 IC 直接跳慢路径，保证多线程下引用计数走原子路径；
- **引用计数内联**：生成码里直接做「读 `g_sharedRefs` → 非原子 inc/dec」的快路径，只有多线程才回调 `lax_jit_incref` / `lax_jit_release`；
- **x-lang 异常不穿生成码**：JIT 帧没有 unwind table，助手捕获到 `RaisedException` 时写进 `g_jitRaised` 并返回 -1，生成码退出后由 `execFrame` 写进待传播槽（见 [JIT 实现](Achieve/JIT.md) §5.1）；
- 出错时通过 `frame->ip` 查行表生成与解释器一致的回溯；
- 32 位目标已启用 JIT：寄存器重映射 + 8 字节安全搬运 + 标量运算回退助手；仅含函数调用的函数回退解释器（ABI 交互保守处理）。goroutine 内、生成器函数、含异常表的函数同样禁用，保证正确性优先。

语义一致性由 `make test` 的「JIT 三模式一致性」保证：同一脚本在强制 JIT（`--jit-threshold 1`）、默认、禁用 JIT 下输出必须逐字节相同。审计细节见 [JIT-AUDIT.md](Achieve/JIT-AUDIT.md)。

### 4.4 性能剖析工具

都是环境变量开关，关闭时不装计时器、不打日志，遗留代码里也没有每指令一次 `getenv` 的调用。

| 变量 | 作用 |
|------|------|
| `LAX_SAMPLE=1` | 1ms 一次 `SIGPROF` 采 PC，退出时按符号聚合打印自身时间占比（JIT 代码归到 `[JIT/未知]`）。回答"时间花在哪"用这个，不受 JIT 影响 |
| `LAX_PROF=1` | 按函数统计**解释执行**的指令数与指令频次（JIT 帧不计） |
| `LAX_JIT_STATS=1` | 打印哪些函数编译成功/失败及原因（编译期一次性输出） |
| `LAX_JIT_DENY=OP_XXX,OP_YYY` | 让指定指令不进 JIT，用于二分定位"JIT 与解释器结果不一致" |
| `LAX_JIT_DUMP=1` | 打印每个函数的 `maxStack`、生成代码长度、未绑定标签等 |

派生工具：`sljit` 后端新增一条指令时，先用 `LAX_JIT_DENY` 单独禁用它跑 `tests/jit_semantics.x`，再放开跑三模式一致性。

## 5. 并发模型

| 特性 | 实现要点 |
|------|----------|
| `go` | `OP_GO` 在新线程调用目标函数，返回可 `join()` 的 Task 句柄（结构化并发） |
| `chan` | `ChanObj` 带缓冲队列与互斥量/条件变量，支持阻塞 `send/recv` 与非阻塞 `try_send/try_recv` |
| `select` | 编译为对多个通道的 `try_recv/try_send` 尝试序列；全部未就绪时等待通道活动（事件驱动，非 1ms 轮询） |
| `await` | `OP_AWAIT` 驱动生成器执行到完成，取最后一个 `yield` 值；非生成器直接返回 |
| `defer` | 调用与参数压入当前帧的 `defers`，`OP_RETURN` 时逆序执行 |

线程安全方面：对象引用计数默认走**非原子**加减（单线程程序的成本与 CPython 相同），`OP_GO` 在创建线程之前把 `g_sharedRefs` 置位，此后所有 incref/decref 切换到原子路径，且永不回退——所以切换不会丢失任何一次计数修改。`callStack`、`inGoroutine`、`prog` 均为 `thread_local`；`ModuleObj.attrs` 与 `JitEngine` 状态均加锁保护；模块加载使用 `modMutex`；用户级共享可变状态通过 `Lock()` 同步原语显式保护。

**「当前程序」（`VM::prog`）为什么必须是 `thread_local`。** `exec`/`eval` 会动态编译新程序，被调用的函数可能属于另一个 `IRProgram`，于是 `callFunction` 用 `ProgScope` 在调用期间切换「当前程序」以取对常量池/名字池。它原本是 VM 的普通成员，goroutine 线程里的 `ProgScope` 与主线程同时写同一字段，是 TSAN 直接报出的数据竞争（子线程可能读到主线程切换后的错误常量池）。改成每线程一份后，主线程与每个 goroutine 各有一份「当前程序」：子线程在入口继承创建者的值（`OP_GO` 里取出 `prog` 再带进新线程），此后各自的切换互不可见。

注意 `counter += 1` 是「读-改-写」三步，语言不提供原子自增，跨 goroutine 的共享累加必须显式 `Lock()`——`tests/concurrency_api.x` 早期就因此随机失败。

## 6. 模块与扩展

### 6.1 模块

`import` 在编译期解析为 `IRModuleEntry`：内置模块（`IRMOD_BUILTIN`）在运行时由 `createBuiltinModule()` 惰性创建并缓存；文件模块（`IRMOD_FILE`）编译为独立入口函数，运行时执行其模块函数得到 `ModuleObj`。模块缓存防止循环导入。

**包解析（import 2）**：内置模块未命中时回落包机制——先查 `prog->embeddedPkgs`（`xen build` 内嵌的依赖），再查磁盘安装目录（项目源码 → 项目 `.x/module/` → 全局 `~/.x/module/`，`$X_HOME` 可覆盖），命中后 `loadPkgModule` 反序列化 `export.e` 并在临时 `ProgScope` 中执行模块体，导出面即顶层绑定。`from m import a, b` 精确导入；命名冲突（`export.x` 内重名、导入名与作用域冲突）在编译期报错。跨 IRProgram 调用通过 `FuncObj::ownerProg` 保持所属常量池（JIT 编译期常量内联在 execFrame 中切换 `jit->consts`）。

**包/命名空间模型**：编译期模块解析同时支持文件模块 `<name>.x`、目录包 `<pkg>/__init__.x`、无 `__init__.x` 的命名空间包与相对导入（`from . import m` / `from .m import x` / `import .m` / `..`）。`import a.b` 逐级绑定顶层包并挂接子模块；`from m import *` 在运行时按模块 `__all__`（缺省跳过 `_` 私有名）执行 `OP_IMPORT_STAR`；循环导入先登记占位模块再执行模块体。模块运行时命名空间（`dir`/`getattr`）包含常量、函数、类、interface、concept 与类型别名。

**`_x_` 缓存**：`xen run` 把编译产物缓存在源码旁 `_x_/<entry>.e`（`XECCH` 魔数 + 源码指纹 + IR 字节），入口及依赖的路径/mtime/size 全命中才复用。`buildgraph` 的 `build_id()` 与 `XECCH` 共用 `pkgBuildId()`（`xen` 可执行文件 mtime+size）与 `pkgFileStat()`（文件 mtime+size）口径，编译器变化时增量构建图整体失效。

**SQL / 注册表**：`sql` 与 `registry` 为内置模块（`sqlmod.cpp`）：SQLite 3.49 amalgamation（公有领域，`third_party/sqlite/`）按 C 编译；注册表为类 Windows 的根/子键/值树，SQLite WAL 存储、每进程独立连接，支持 global / project（registrySeed 播种）/ `x-uid:` 临时注册表。

`createBuiltinModule()` 开头调用扩展钩子 `createExtendedModule()`（`stdlib.cpp`），提供 23 个满血顶层标准库模块（另有 `os.path` / `urllib.parse` 两个子模块名）；连同内核模块（`sys`/`argparse`/`ast`/`tokenize`/`re`/`cmd`）、`system` 进程调用模块、`sqlmod.cpp` 的 `sql`/`registry`、能力层 8 个模块名（`pegmod.cpp` 的 `peg` 与 `ast.parse(grammar=)` 支撑、`quotemod.cpp` 的 `quote`、`cordismod.cpp` 的 `cordis`、`utilmod.cpp` 的 `util`、`proxymod.cpp` 的 `proxy`、`buildgraphmod.cpp` 的 `buildgraph`/`incremental`、`sourcemapmod.cpp` 的 `sourcemap`）以及 `native_builtins.cpp` 内嵌的三个原生库（`fiso`/`socket`/`openssl`），合计 **45 个可导入模块名**（43 个顶层 + 2 个子模块名）。其中 json / hashlib / base64 / binascii 由 header-only 单文件库（nlohmann/json、自写 xhash）实现，其余由 C++17 标准库包装。类式对象（哈希对象、Path、Counter/deque、SourceMap Builder、Cordis Context、ServiceLoader、Proxy 等）复用 `InstanceObj` + `shared_ptr` 状态实现，不新增 ObjType，因此与 JIT 完全解耦。详见 [标准库实现](Achieve/STDLIB.md)。

### 6.2 扩展 ABI

扩展为动态库，导出 `extern "C" void lax_extension_register(LaxVM*)`，通过 `lax_register_function()` 注册全局函数或模块函数。ABI 提供 `LaxValue` 的构造与读取函数，屏蔽内部 `Value` 布局。详见 [扩展 ABI 文档](api/EXTENSION.md) 与 [打包与扩展实现](Achieve/PACKAGING.md)。

## 7. 打包格式

`xen build file.x -o out` 的产物布局：

```
┌──────────────────────────────────┐
│ xen 自身可执行文件（VM + JIT +  │
│ 内置函数 + 标准库）               │
├──────────────────────────────────┤
│ 序列化 IR（serializeIR 输出）     │
├──────────────────────────────────┤
│ "LAXTRAIL"（8 字节魔数）          │
├──────────────────────────────────┤
│ u64 IR 长度（8 字节）             │
└──────────────────────────────────┘
```

启动时 `main()` 通过 `/proc/self/exe` 读取自身，检查尾部 16 字节的 `LAXTRAIL` 魔数；若存在则反序列化 IR 并直接运行，跳过 CLI 解析。这就是独立可执行文件的原理。

**`.xe` 包容器**（`xen pack build` 产物，非 zip）：

```
┌──────────────────────────────────┐
│ "XEPKG\0\0\0"（8 字节魔数）        │
├──────────────────────────────────┤
│ u32 版本                          │
├──────────────────────────────────┤
│ manifest JSON（清单 + 文件表）     │
├──────────────────────────────────┤
│ 文件段序列：path|arch|kind|data   │
│ （module.e / export.e / so / meta）│
└──────────────────────────────────┘
```

C++ 扩展按 arch 标记（ANY/x86_64/x86/aarch64/armv7）；`xen install` 只解出当前平台产物，缺平台 `.so` 报错。

## 8. 模块依赖图

```
common.h ──▶ lexer.h ──▶ parser.h ──▶ ast.h
    │                                    │
    └──▶ value.h ◀── obj.h ◀── ir.h ◀────┘
                        │        │
                        │        ├──▶ compiler.h（AST → IR）
                        │        │
                        ▼        ▼
                     vm.h ──▶ jit.h ──▶ jit_sljit.cpp ──▶ sljit/
                        │
                        ├──▶ builtins.cpp
                        ├──▶ stdlib.cpp（满血模块） / sqlmod.cpp（SQL + 注册表）
                        ├──▶ pegmod.cpp / quotemod.cpp（解析基础设施 / 准引用）
                        ├──▶ cordismod.cpp / utilmod.cpp / proxymod.cpp（插件框架 / SPI / 代理）
                        ├──▶ buildgraphmod.cpp / sourcemapmod.cpp（增量构建 / sourcemap）
                        ├──▶ ext_api.cpp
                        ├──▶ pkg.cpp（包机制：.xe 容器 / 清单 / _x_ 缓存）
                        └──▶ main.cpp（xen CLI）
```

- `common.h`：基础类型、错误、格式化
- `value.h` / `obj.h`：运行时值与对象
- `ir.h`：字节码与程序结构
- `lexer/parser/ast`：前端
- `compiler`：中端
- `vm/jit/jit_sljit.cpp`：SLJIT 单后端（third_party/sljit/）
- `alloc`：小对象分配器（mmap 区域 + 尺寸类空闲链表，sanitizer 构建下自动关闭）
- `stdlib`：满血标准库模块（nlohmann/json、xhash）；能力层模块见 `pegmod` / `quotemod` / `cordismod` / `utilmod` / `proxymod` / `buildgraphmod` / `sourcemapmod`
- `builtins/ext_api/main`：外围设施
- `sampler`：`LAX_SAMPLE=1` 的 1ms PC 采样剖析
