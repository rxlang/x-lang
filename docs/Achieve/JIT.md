# JIT 实现（SLJIT 后端）

对应源码：`src/jit.h`、`src/jit.cpp`、`src/jit_sljit.cpp`、`third_party/sljit/`。
审计与缺陷记录见 [JIT-AUDIT.md](JIT-AUDIT.md)。

## 1. 总体设计

x-lang 的 JIT 是**函数级、热点触发、部分指令集**的本地代码生成器。自 2026-12 起，全部手写汇编后端（`jit_backends.cpp` / `jit_backends2.cpp`，约 2000 行）已被 **SLJIT** 单后端取代。

- 一套 `SljitAssembler` 通过 SLJIT 抽象层覆盖 x86-64 / x86-32 / arm64 / arm32；
- 只编译字节码中的可支持子集，其余指令回退解释器；
- 不做完整 SSA/优化管线，重点加速标量运算、比较、调用与循环；
- 语义一致性是硬性要求：JIT 与解释器在全部测试脚本上输出必须逐字节相同（含错误回溯）。

**为什么选 SLJIT**：BSD-2-Clause 的运行时代码生成库，C 实现，跨架构机器码发射抽象（寄存器分配、调用约定、指令选择由库负责）。代码量从 4 份后端压缩为 1 份；新增架构只需 SLJIT 上游支持；避免各后端 ABI/指令细节不一致导致的语义偏差。

## 2. JitEngine

```cpp
class JitEngine {
public:
    static constexpr uint32_t THRESHOLD = 8;          // 默认热点阈值
    uint32_t threshold = THRESHOLD;                   // 可由 --jit-threshold 覆盖
    JitFn lookup(const IRFunc* fn);                   // 查缓存（内部写 thread_local 缓存）
    JitFn resolve(const IRFunc* fn, size_t* outSlots);// 热路径无锁解析，含按阈值触发编译
    size_t stackSlots(const IRFunc* fn);              // 已编译函数所需值栈槽数
    bool isDisabled(const IRFunc* fn);                // 是否已被标记为"无法 JIT"
    void recordCall(const IRFunc* fn);                // 计数 + 触发编译
    JitFn compile(const IRFunc& fn);
    JitFn compileWithConsts(const IRFunc& fn, const vector<IRConst>& consts);
    bool enabled = true;
    uint64_t compiledCount = 0, attempted = 0;
    const vector<IRConst>* consts = nullptr;          // VM 设置的当前常量池
    unordered_set<const IRFunc*> disabled;            // 编译失败/不可编译的函数
    ~JitEngine();                                     // 释放可执行内存与 IC 块
private:
    mutable std::mutex mu;                            // counts/cache 的哈希桶须加锁
    unordered_map<const IRFunc*, uint32_t> counts;
    unordered_map<const IRFunc*, JitFn> cache;
    unordered_map<const IRFunc*, size_t> slotCache;   // 各函数所需值栈槽数
    vector<void*> regions;                            // 可执行内存
    vector<JitAttrIC*> icBlocks;                      // 属性 IC 块（随引擎释放）
    vector<JitGlobalIC*> gicBlocks;                   // 全局读 IC 块（同上）
    vector<pair<JitMethodIC*, size_t>> micBlocks;     // 方法 IC 块与长度（析构时先释放缓存的 stub 引用）
};
```

- **循环感知**：含向后跳转（循环）的函数首次调用即编译——热点阈值只统计调用次数，否则「只调用一次但内部跑数百万次循环」的函数永远不会编译。
- **无锁热路径**：`resolve()` 先查 `thread_local` 的 16 项小缓存（已判定不可编译的函数也缓存**负结果**），命中即返回、全程无锁；未命中才加锁查全局缓存。采样显示每调用抢一次互斥锁要占 2% + 3%。
- **栈槽登记**：`compile()` 与 `compileWithConsts()` 都写 `slotCache`；VM 在进入 JIT 前按 `stackSlots()` 预分配 `frame.stack`，避免写入空 vector（`stack.data()` 为空时会段错误）。
- **内联缓存槽**：属性 IC（`JitAttrIC`）与全局 IC（`JitGlobalIC`）在编译期为每条指令一次性分配，地址被当作立即数编进机器码，**之后不能再移动或重新分配**（引擎用 `unique_ptr` 持有，翻译失败时自动回收，成功时转交引擎随代码一起释放）。

生成函数签名：

```cpp
using JitFn = int (*)(VM* vm, Frame* frame, Value* ret);
```

| 返回值 | 含义 |
|--------|------|
| 0 | 正常完成，返回值写入 `*ret` |
| 1 | 运行时错误（信息取自 `jitLastError()`） |
| 2 | 回退解释器 |

## 3. 可编译指令子集

`jitSupports()` 白名单分三类：

**标量内联**（生成码里直接做，不碰助手）：`OP_PUSH_CONST`（含字符串常量）、
`OP_LOAD_LOCAL` / `OP_STORE_LOCAL`、`OP_LOAD_GLOBAL` / `OP_STORE_GLOBAL`、
`OP_POP` / `OP_DUP` / `OP_DUP2` / `OP_NOP`、全部二元算术（`ADD/SUB/MUL/DIV/MOD/
FLOORDIV/LSHIFT/RSHIFT/BAND/BOR/BXOR/POW`）、全部比较（`EQ/NE/LT/LE/GT/GE/
IS/IS_NOT/IN/NOT_IN`）、`OP_UNARY_NEG/POS/NOT`、`OP_JUMP` / `OP_JUMP_IF_FALSE` /
`OP_JUMP_IF_TRUE` / `OP_JUMP_IF_*_OR_POP`、`OP_RETURN`。

**通用辅助指令**（走 `lax_jit_op`，内部直接调解释器那份 `VM::opXxx`，语义只有一份）：
`OP_LOAD_ATTR` / `OP_STORE_ATTR` / `OP_DELETE_ATTR` / `OP_LOAD_METHOD` / `OP_LOAD_METHOD_SOFT`、
`OP_LOAD_INDEX` / `OP_STORE_INDEX` / `OP_DELETE_INDEX`、
`OP_LOAD_CELL` / `OP_STORE_CELL` / `OP_LOAD_DEREF` / `OP_STORE_DEREF`、
`OP_GET_ITER` / `OP_FOR_ITER`、`OP_BUILD_LIST/TUPLE/SET/DICT`、
`OP_UNPACK_SEQUENCE`、`OP_MAKE_FUNCTION`。

**专用助手**（比 `lax_jit_op` 的 switch 分派更省一次往返）：
`OP_CALL` / `OP_CALL_METHOD` → 生成码先检查被调槽对象 `Obj::jitIntrinsic`，非 0 走
`lax_jit_intrinsic`（内建函数 / 类型构造器 / 容器方法特化，见 §5.2），否则走
`lax_jit_call`；属性读写 → `lax_jit_load_attr_ic` / `lax_jit_store_attr_ic`
（隐藏类单态 IC）；全局读 → `lax_jit_load_global_ic`（单态 IC，慢路径退到
`lax_jit_load_global`）；`OP_LOAD_METHOD` → 内建容器方法单态 IC（`JitMethodIC`：
按接收者 ObjType 缓存方法 stub，命中时生成码直接压 `(stub, self)`，未命中走
`lax_jit_load_method_ic` 并回填）；`OP_LOAD_METHOD_SOFT` 不走 IC，统一走
`lax_jit_op` / `jitAux`（`opDepth` 记为 1，栈净效果 obj → func, self）；`OP_FOR_ITER` → `lax_jit_for_iter`。

有意不纳入：`OP_CALL_EXPAND`（参数个数运行期才定，栈上界无法静态计算）、
`OP_YIELD`（控制流跨 yield）、`OP_RAISE` / `OP_RERAISE`、`DEFER`、以及
**异常表非空的整个函数**（`jitSupports` 入口直接判定 `fn.excTable.empty()`，
JIT 帧没有 unwind table，无法在生成码里就地分发 handler）。`OP_SET_ATTRS` 等定义期
元表 / 扩展方法登记指令也不纳入白名单：含这些指令的函数回退解释执行，语义与 VM 一致。

新增指令进 JIT 的流程见 [架构文档](../ARCHITECTURE.md) §4.4 的 `LAX_JIT_DENY`。

## 4. 寄存器与值布局

`sljit_emit_enter(c, 0, SLJIT_ARGS3(W,W,W,W), 7 | SLJIT_ENTER_FLOAT(2), 6, 0)`：

| 角色 | SLJIT 寄存器 |
| --- | --- |
| `vm` / `frame` / `ret` | S0 / S1 / S2（saved，跨调用存活） |
| `stack` / `sp` / `locals` | S3 / S4 / S5 |
| 临时 | T0..T6 = R0..R6（scratch，icall 后全部失效） |
| 浮点临时 | F0 = FR0，F1 = FR1 |

**32 位目标特殊处理**：x86-32 下 S3..S8 与 R3..R5 是虚拟寄存器（ebp 相对寻址）不能作内存基址，故 `prologue` 把 frame/stack/locals 重映射到 S0/S1/S2，vm/sp/ret 放 S3/S4/S5；payload 用两个 32 位寄存器分高低搬运，int64 常量用 `fset64` 构造位模式。标量运算回退 C 助手（`supportsNative64()==false`）。细节见 [JIT-AUDIT.md](JIT-AUDIT.md) §7。

`Value` 为 16 字节：`tag`（偏移 0）+ `payload`（偏移 8）。槽顶地址 = `stackBase + sp - 16`，次栈顶 a = `-32`，再次 b = `-48`。Frame 内 `ip` / `locals` / `stack` 的偏移在 `initLayout()` 运行时探测，避免硬编码 `std::vector` 内部布局。

**所有权规则**：二元运算结果写入 a 槽后 `sp -= 16`；凡释放对象必须把槽清空（`tag=TAG_NONE`），所有权转移给 `*ret`/`locals[i]` 时同样清空源槽，否则 Frame 析构会二次 decref（use-after-free）。**引用计数在生成码里已内联**非原子快路径（`emitIncrefInline` / `emitReleaseInline`，读 `g_sharedRefs` 决定走原子还是非原子），`lax_jit_incref` / `lax_jit_release` 只在 `g_sharedRefs` 置位（多线程）时才被调到；`lax_jit_destroy` 只做析构，计数已由内联代码减过、不能再减一次。

## 5. 助手函数（慢速路径）

`extern "C"` 助手定义在 `src/jit.cpp`，声明在 `src/jit.h`（**SLJIT 最多 4 个调用参数**，故全部助手都 ≤4 参，结果直接写回调用方指定的栈槽）：

| 助手 | 用途 |
| --- | --- |
| `lax_jit_binary(vm, op, &a, &b)` | 通用二元运算（对象重载、字符串/列表拼接、POW/MOD/FLOORDIV 等），结果写回 a 槽并释放 b |
| `lax_jit_compare(vm, op, &a, &b)` | 通用比较（IS/IN、跨类型等） |
| `lax_jit_unary(vm, op, &top)` | 通用一元运算（负号/正号的非标量路径） |
| `lax_jit_truthy_pop` / `lax_jit_truthy` | 真值判断（含 OBJ 类型） |
| `lax_jit_incref` / `lax_jit_release` / `lax_jit_destroy` / `lax_jit_release2` | 原子引用计数与析构（只在 `g_sharedRefs` 置位时被调到） |
| `lax_jit_call(vm, frame, spBytes, packed)` | 函数调用（直接读字节码取参数，避免 `decodeInsn` 的堆分配；返回新 spBytes） |
| `lax_jit_load_global` / `lax_jit_store_global` | 全局读写的慢路径，返回新 spBytes |
| `lax_jit_load_global_ic` | 全局读的单态 IC（`JitGlobalIC`：模块 + 页指针 + 槽址），命中跳过助手 |
| `lax_jit_load_attr_ic` / `lax_jit_store_attr_ic` | 属性读写的隐藏类单态 IC（`JitAttrIC`：Shape 指针 + 槽下标），未命中退到 `lax_jit_op` 的 `OP_LOAD_ATTR` / `OP_STORE_ATTR`；`loadAttrIC` 快路径先检测 `g_sharedRefs`，多线程直接退慢路径 |
| `lax_jit_op(vm, frame, spBytes, packed)` | 通用辅助指令分派（`packed = (ipOff << 8) \| op`），内部直接调 `VM::opXxx` |
| `lax_jit_intrinsic(vm, frame, spBytes, packed)` | 内建调用特化快路径（§5.2）：被调对象带 `Obj::jitIntrinsic` 标记时由生成码转入；无法确认安全的形态在改栈前回退 `lax_jit_call` |
| `lax_jit_load_method_ic(vm, frame, spBytes, icPtr)` | `OP_LOAD_METHOD` 方法 IC 的慢路径与回填（缓存接收者 `ObjType` 与对应 stub） |
| `jitReportRaised(exc, text)` / `jitReportError(text)` | 助手捕获 x-lang 异常 / 运行时错误后写入统一错误通道（配合 `g_jitRaised` / `g_jitError`） |
| `lax_jit_for_iter(vm, frame, spBytes)` | `for` 迭代，返回 `(newsp << 1) \| hasMore`，-1 出错 |
| `lax_jit_drop(&v)` | 丢弃栈顶槽（`and`/`or` 未走分支时） |
| `jitLastError()` | 最近一次 JIT 错误信息 |
| `jitHasRaised()` / `jitTakeRaised(&v)` | 助手捕获到的 x-lang 异常（见下） |

### 5.1 异常通道

JIT 生成码**没有 unwind table**，C++ 异常不能穿过生成的机器码展开。因此所有
助手的异常出口统一走 `g_jitRaised`（thread_local）：

```cpp
static void jitCatchRaised(const RaisedException& e) {
    g_jitRaised = e.exc;      // x-lang 异常对象暂存
    g_jitError = e.text;
}
```

- 助手 `catch (RaisedException&)` → `jitCatchRaised` → 返回 -1（生成码跳错误出口）；
- 子帧用「待传播槽 + `excMark()`」把异常交上来时（`callFast` 不再 throw），
  `lax_jit_call` 调 `jitAdoptPending()`：从 `VM::takePendingExc()` 取出，写进
  同一套 `g_jitRaised` / `g_jitError`，返回 -1 —— 与捕获 C++ 异常的出口完全一致；
- 生成码退出后由 `execFrame` 读 `jitHasRaised()`，把异常写进 `VM::pendingExc`
  并返回 `excMark()`，交给解释器帧链继续找 handler（见 [VM 实现](VM.md) §8）。

助手都是 `SLJIT_CALL` 调用，遵循 SLJIT 调用约定：整数实参依次放 R0..R3，icall 会破坏全部 scratch 寄存器，saved 寄存器存活。

### 5.2 内建调用特化与方法 IC

`OP_CALL` / `OP_CALL_METHOD` 在生成码里的调用点做一次轻量检查：被调槽是对象且
`Obj::jitIntrinsic != 0` 时转入 `lax_jit_intrinsic`，否则保持原路径 `lax_jit_call`。
标记挂在**对象自身**（`src/jit_intrinsics.{h,cpp}`）：

- 全局内建函数（`len`/`abs`/`min`/`max`/`sum`/`chr`/`ord`/`hex`/`oct`/`bin`/`id`/
  `callable`/`hash`/`repr`/`type`/`iter`/`enumerate`/`zip`/`reversed`/`all`/`any`/
  `object`）在 `VM::registerBuiltin` 创建 `FuncObj` 时打标；
- 内建类型构造器（`int`/`float`/`bool`/`str`/`list`/`tuple`/`set`/`dict`/`range`/
  `bytearray`/`bytes`）在 `builtinTypeClass`（及 `builtins.cpp` 的 `bytes`/`bytearray`
  类对象）上打标；
- 容器方法（`list` 11 个、`dict` 10 个、`set` 11 个、`tuple` 2 个、`str` 25 个、
  `bytearray` 15 个，共 107 个特化点）在 `obj.cpp` 的 `makeStub` 生成方法 stub 时按
  `(ownerType, name)` 打标。

语义安全的两条硬约束：

1. **回退而非复制错误**：快路径只处理能确认结果的形态（参数个数/类型确定、不会抛错、
   不涉及用户重载）；关键字参数、`nkw != 0`、不可哈希/冻结/空容器越界/类型不符等
   一律在**修改栈之前** `return lax_jit_call(...)`，由解释器同一份实现给出结果或错误
   文案。用户把 `len` 覆盖成自己的函数、把 `l.append` 存成变量重新绑定、或用户类
   定义同名方法时，被调对象上的标记为 0（或类型检查不匹配），自动走通用路径。
2. **提交前不动栈**：成功时 `commitCall` 才把结果写回 callable 槽并清空 self 与实参槽
   （语义与 `CallArgs` 拷贝路径一致）；可能抛错的容器操作要么先检查并回退，要么在
   捕获块里经 `jitReportRaised`/`jitReportError` 上报。

**方法 IC（`JitMethodIC`）**：内建容器的方法 stub 由全局 stub 表长期持有且同类型
唯一，因此 `OP_LOAD_METHOD` 可按「接收者 ObjType」缓存 stub：`loadMethodIC` 在生成码
里检查 `!g_sharedRefs`、栈顶为 OBJ、`ic->func != nullptr` 且 `ic->type == 对象类型`，
命中时把原槽改写为 `(stub, TAG_OBJ)` 并补一次 incref、新槽继承接收者所有权作为
`self`、`sp += 16`；未命中/首次执行走 `lax_jit_load_method_ic` 执行完整语义并回填。
`JitMethodIC` 由 IC 持有一份 stub 强引用（引擎析构时 `decref` 后释放 `micBlocks`）。
用户类/实例/模块不缓存（方法可被动态改写）。

覆盖测试：`tests/jit_builtins.x`（语义断言 + 回退形态 + 错误文案 + 别名/遮蔽 +
可被 JIT 编译的检查函数）；实测 107 个特化 id 全部被触发，三模式输出逐字节一致。

## 6. 语义一致性关键点

以下都是实测发现的 JIT/解释器差异，均已修复（详见 JIT-AUDIT.md）：

1. **有符号比较**：大小比较必须用 `SLJIT_SIG_LESS/GREATER/...`；`SLJIT_LESS/GREATER` 是无符号，负数会被当成巨大正数。
2. **NaN 比较**：`SLJIT_F_*` 在 NaN 参与时行为未定义（x86 实测 NaN/1 返回 1）；改用 `SLJIT_ORDERED_*` / `SLJIT_UNORDERED_OR_*` 获得 IEEE 语义，与解释器一致。
3. **位移范围**：解释器要求 `0 <= b < 63`，快速路径用有符号比较拦截负移位量。
4. **除零**：DIV 快速路径检查除零（-0.0 也算 0），错误回退助手以保证与解释器「除零错误」一致。
5. **布尔常量**：用 `pushConstBool` 压 `TAG_BOOL`，不能复用 `TAG_INT`（否则 `True == 1` 语义错误）。
6. **助手参数寄存器**：调用前先写 R2/R3（&a/&b），再写 R0/R1（vm/op），避免后写覆盖先写。
7. **一元正号**：必须校验数值类型，非数值回退助手报错。
8. **错误回溯**：JIT 执行期间维护 `frame->ip` 与 `callStack`，出错时用 `frame->ip` 查行表，回溯与解释器逐帧一致。`callStack.push_back` 必须在 `jf()` **之前**——函数内部抛错时 `backtrace()` 要能看到"当前帧"这一层，否则回溯会比解释器少一行。
9. **异常不穿生成码**：C++ 异常绝不能穿过 JIT 生成的机器码（无 unwind table）。所有助手的 `catch` 都在助手内部完成，通过 `g_jitRaised` + 返回 -1 走错误出口（见 §5.1）。
10. **引用计数内联**：`emitIncrefInline` / `emitReleaseInline` 必须与 `Obj::incref/decref` 的语义一致，且在 `g_sharedRefs` 置位后切换到原子路径；`dec` 减到 0 时跳 `lax_jit_destroy` 只做析构（计数已经减过了，不能再减一次）。
11. **属性 IC 的所有权顺序**：`loadAttrIC` 命中快路径时，旧对象必须先保留在临时寄存器，**先把新值拷入槽并给新值 incref，再释放旧对象**。旧对象可能是该字段值（乃至槽本身）的唯一持有者——链式临时实例 `f().field`、`Builder().map_node(...)` 会在属性读取前释放实例，若先 release 旧对象再 incref 新值，新值已是悬垂指针，运行时表现为后续访问随机段错误。多线程下 `g_sharedRefs != 0` 时 IC 快路径直接跳慢路径，避免非原子计数与慢路径回填竞争。

## 7. 禁用 JIT 的场景

| 场景 | 原因 |
| --- | --- |
| 32 位目标（含调用的函数） | 32 位下 JIT 与嵌套帧/全局助手的 ABI 交互尚未完全验证，含 `OP_CALL*` 的函数回退解释器；纯算术/循环/比较函数仍可 JIT |
| goroutine 内（`thread_local inGoroutine`） | 避免并发编译/执行的线程安全问题 |
| 生成器函数 | 控制流跨 yield，不在可编译子集 |
| 含异常表的函数（`fn.excTable` 非空） | JIT 帧没有 unwind table，无法在生成码里就地分发 handler（见 §5.1） |
| 含不可编译指令的函数 | 白名单未覆盖 |
| `--no-jit` | CLI 总开关；另有 `LAX_JIT_DENY=OP_XXX` 做二分定位 |

## 8. 调试与验证

- `LAX_JIT_DUMP=1`：打印编译成功/失败与原因（含未绑定标签诊断）；
- `LAX_JIT_STATS=1`：打印各函数的 JIT 编译成功/失败结果；
- `make test`：功能测试 + JIT 三模式一致性（强制 JIT / 默认 / 禁用），覆盖 `tests/jit_semantics.x`（13 类语义点）、`tests/jit_builtins.x`（107 个内建特化点，含回退形态）与全部历史回归脚本；
- `--jit-threshold 1`：让每个函数首次调用即编译，用于强制走 JIT 代码路径的测试。
