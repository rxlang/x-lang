# SLJIT JIT 后端语义审计（工作记录）

> 本文件是审计过程的落盘记录，用于跨会话保持上下文。
> 每条都给出「解释器基准 → JIT 现状 → 结论」三段式，避免重复阅读源码。

## 0. 基准事实（一次性确认，后续直接引用）

### Value 布局（`src/value.h`）

```
struct Value { uint64_t tag; union { bool b; int64_t i; double d; Obj* obj; } u; };
```
- 16 字节；`tag` 偏移 0，payload 偏移 8。
- tag: `TAG_NONE=0, TAG_BOOL=1, TAG_INT=2, TAG_FLOAT=3, TAG_OBJ=4`。
- 引用计数为 `std::atomic<uint32_t>`，`Value` 拷贝 incref、析构 decref、`operator=` 先 decref 旧值再接管。

### 解释器语义（`src/obj.cpp` / `src/vm.cpp`）

| 运算 | 解释器行为 |
|---|---|
| `ADD/SUB/MUL` int,int | int64 精确运算，结果 INT |
| `DIV` | **恒为浮点**：`double x = a.isInt()?(double)a.u.i:a.u.d`，`y==0` → `runtimeError("除零错误")` |
| `FLOORDIV/MOD` int,int | C 截断后按 Python 规则修正符号；`y==0` → 除零错误 |
| `POW` int,int 且 `0<=k<62` | 整数快速幂，否则 `pow()` 浮点 |
| `LSHIFT/RSHIFT` | 要求两 int 且 **`0 <= b < 63`**，否则「无效的位移量」 |
| `BAND/BOR/BXOR` | 要求两 int |
| 比较 `EQ/NE` | `equalValue`：同 tag 时按类型精确比较；**跨类型 int/float 走 double 数值比较**（`1 == 1.0` 为 **true**） |
| 比较 `LT/LE/GT/GE` | **两数统一转 double 比较**（`x < y`），NaN 全 false |
| `Value::isTrue()` | NONE→false；BOOL→u.b；INT→`u.i!=0`；FLOAT→`d!=0 && d==d`（NaN 假） |
| 一元 `+` | `isNum()` 才通过，否则「不支持一元 +」 |
| 一元 `-` | INT→`-u.i`，FLOAT→`-u.d`，否则「不支持一元 -」 |
| `OP_JUMP_IF_FALSE/TRUE` | 先 pop 再判真值 |
| `OP_POP` | `stack.pop_back()`（析构 → decref） |
| `OP_DUP` | `push_back(back())`（拷贝 → incref） |

### SLJIT 实测语义（用独立程序 t6/t7/t8 在本机 x86-64 验证）

- `SLJIT_LESS / GREATER / LESS_EQUAL / GREATER_EQUAL` → **无符号**比较（`-1` 被当作 2^64-1）。
- `SLJIT_SIG_LESS / SIG_GREATER / SIG_LESS_EQUAL / SIG_GREATER_EQUAL` → **有符号**比较。**JIT 必须用这一组。**
- `SLJIT_F_EQUAL … SLJIT_F_GREATER_EQUAL` 在 NaN 参与时**行为未定义**（实测 `NaN < 1` 返回 1，违反 IEEE）。
- `SLJIT_ORDERED_*` / `SLJIT_UNORDERED_OR_*` 提供 IEEE 语义（x86 与 ARM64 后端均实现，`sljit_emit_fcmp` 的 type 允许 [16,35]）。
- `SLJIT_DIVMOD_SW` = 64 位有符号除法：R0=商，R1=余，**不破坏 R2/R3/R4**；`(-7)%2 = -1`（C 截断语义）。
- `sljit_emit_icall` 会破坏**全部** scratch 寄存器（R0..R6）；saved 寄存器（S0..S5）存活。
- 调用实参依次放 R0, R1, R2, R3（最多 4 个）；参数类型不能带 `_R` 后缀。

### 各架构寄存器预算（`sljitConfigInternal.h`）

| 架构 | NUMBER_OF_REGISTERS | SAVED | 本后端需求（scratches=7 + saveds=6 = 13） |
|---|---|---|---|
| x86-64 | 13 | 6 | 刚好（S5=8 … R6=7 无重叠） |
| arm64 | 26 | 10 | 充裕 |
| x86-32 | 12 | 7 | **越界**：S5=7 与 R6=7 冲突 |
| arm32 | 12 | 8 | **越界** |

→ 这是审计初期的结论，后来已被推翻：32 位目标虽无法用单个 `sljit_sw` 承载 64 位载荷，但
通过寄存器预算收缩、8 字节位级搬运与标量运算回退 C 助手，**32 位 JIT 已重新启用**。
`createAssembler()` 现在始终返回 `SljitAssembler`，不再降级为纯解释器；详见本文 §6、§7。

---

## 1. 缺陷清单（本轮定位，共 12 项）

| # | 位置 | 现象 | 修复 |
|---|---|---|---|
| 1 | `compareIntOp` | 用无符号比较 → 负数比较全错（`-5 < 0` 为 false） | 改用 `SLJIT_SIG_*` |
| 2 | `compareIntOp` | 解释器 LT/LE/GT/GE 走 **double** 比较（大整数丢精度），JIT 走 int64 → 不一致 | 转 double 后用 `SLJIT_ORDERED_*` 比较 |
| 3 | `compareFloatOp` | `SLJIT_F_*` 在 NaN 下未定义 | 改 `ORDERED_*` / `UNORDERED_OR_NOT_EQUAL` |
| 4 | `binaryIntOp` 移位 | 无符号范围检查，负位移量漏检 | 改 `SLJIT_SIG_LESS` / `SIG_GREATER` |
| 5 | `binaryHelper` | `MOV R0,R_VM` 覆盖了 T0(=R0) 里的 `&a` → 助手收到 `(vm,op,vm,op)` | 先把 `&a/&b` 放进 T4/T5 再写 R0..R3 |
| 6 | `compareHelper` | 同 #5 | 同 #5 |
| 7 | `unaryNegHelper` | `MOV R0,R_VM` 覆盖 T0 后再 `MOV R2,T0` → `&top` 丢失 | 先写 R2，再写 R0/R1 |
| 8 | `boolTop` | `MOV R0,R_VM` 覆盖 T0 后再 `MOV R1,T0` | 调换两条指令顺序 |
| 9 | `pop()` | icall 破坏 T0(=R0) 后仍 `clearSlot(T0)` → 野指针写 | 调用后重新 `topAddr(T0)` |
| 10 | `binaryFloatOp` | `DIV` 无除零检查 → `1/0` 得 inf，解释器报错 | 加位级零检测（`bits<<1 == 0` 涵盖 ±0.0，排除 NaN） |
| 11 | `jit.cpp` 布尔常量 | `pushConstInt(c.b?1:0)` → `True == 1` 为 true、`str(True)` 为 "1" | 用 `pushConstBool`（tag=TAG_BOOL） |
| 12 | `jit.cpp` `OP_UNARY_POS` | `break` 空实现 → `+"abc"` 不报错 | 加 tag 检查，非数值走助手报错 |
| 13 | `jit.cpp` `JitEngine::compile()` | 未写 `slotCache` → `stackSlots()` 返回 0 → `frame.stack` 不 resize → 空 vector 写入 | 补写 `slotCache[&fn] = need` |
| 14 | `binaryDispatch` / `compareDispatch` | `if (...) return;` 提前退出 → 后面 `bind()` 的标签永不绑定 → finalize 报「未绑定的标签」→ **整个函数编译失败**（`==`、`and`、`or` 等全部无法 JIT） | 去掉 return，改为 `jump(...)` 后继续执行到 `bind()` |
| 15 | `binaryIntOp` / `binaryFloatOp` 的 `default: ok = false` | translate 对每条二元指令都**无条件**生成 int/float 两个块；DIV/MOD/SHIFT/POW 会落入 default → `ok=false` → 整个函数编译失败 | default 改为 `jump(helperL)`（回退助手），不再置 `ok=false` |
| 16 | JIT 调用点（`vm.cpp`） | JIT 不经过 `execute()`，未维护 `callStack`/`frame.ip` → 出错时回溯缺少当前帧、行号退化为函数定义行 | 进 JIT 前后压/弹 `callStack`；`translate()` 在可抛错指令前 `setIp(ip+1)` |

> #14/#15 的后果比表面严重得多：它们让**绝大多数函数根本无法被 JIT 编译**。
> 之前「JIT 已跑通」的结论其实只对 `a + b`、`not a` 这类极少数形状成立。

## 2. 后端改动摘要

- 新增 `pushConstBool(bool)`、`unaryPosDispatch(helperL)`、`unaryPosHelper()`、`setIp(uint32_t)`。
- `binaryFloatOp(int op)` → `binaryFloatOp(int op, size_t helperL)`（为了 DIV 除零回退）。
- `createAssembler()` 在 32 位目标返回 `nullptr`（JIT 不可用 → 纯解释器）。
- `translate()` 增加 `if (!a) return nullptr;`。
- `JitEngine` 新增运行时阈值 `threshold`，配合 `--jit-threshold N`（测试用 1 = 首调即编译）。

## 3. 回归验证要点

- `make test` 的「JIT 一致性」目标：`xen run tests/regression.x` 与 `xen run --no-jit tests/regression.x` 输出必须完全一致。
- 历史 bug 不得回归：`None` 常量、`%` / `//`、一元负号。
- 新增覆盖：负数比较、NaN 比较、布尔常量 tag、除零、负位移量、字符串 `+`。

## 4. ASAN / UBSan 验证（2026-12-08）

- ASAN（`detect_leaks=1`）：JIT 与 `--no-jit` 均报 **15238 bytes / 141 allocations** 的泄漏，
  数量完全一致 → 属于编译器/Module 生命周期的既有问题，与 JIT 无关。
- ASAN（`detect_leaks=0`）：无任何 heap-buffer-overflow / use-after-free / SEGV。
- UBSan：发现 `src/compiler.cpp:121` 常量折叠 `base *= base` 有符号溢出。
  根因：解释器 `numericOp` 的 POW 限定 `0 <= k < 62`，而 `foldBinOp` 只检查 `nb >= 0`，
  导致编译期折叠与运行期语义不一致且触发 UB。修复：折叠侧补齐 `< 62` 上界，
  并用 `__int128` 做中间乘积，超出 int64 则回退 `pow(double,double)`。

## 5. 交叉编译实测（2026-12-09）

- `make arm64` 成功：产物 `build/arm64/xen` 为 `ELF 64-bit LSB pie executable, ARM aarch64`，
  使用 `aarch64-linux-gnu-g++ -march=armv8-a`，SLJIT 的 ARM64 后端随 `sljitLir.c` 一并编译。
- 编译时仅有既有的 `-Wswitch` / `-Wparentheses` 警告，无错误。
- `make arm` 成功：产物为 `ELF 32-bit LSB pie executable, ARM, EABI5`，qemu-arm 下运行
  `armtest.x` 输出与 native 一致（当时 32 位 JIT 尚禁用，见 §7 已重新启用）。
- `make x86-32` 成功：产物为 `ELF 32-bit LSB pie executable, Intel 80386`，qemu-i386 下运行一致。
- **交叉编译暴露的移植性 bug**：最初用 `__int128` 修复 POW 溢出，但 32 位 ARM 编译器
  （arm-linux-gnueabihf-g++）不支持 `__int128` → 编译失败。改用 `__builtin_mul_overflow`
  逐次检测乘法溢出，既避免 UB、又兼容 32/64 位全部目标（三平台重编译通过）。

## 6. 32 位目标重新启用 JIT —— 障碍分析（2026-12-09）

### 障碍 A：寄存器预算超出
- 当前 `prologue`：`scratches=7 (R0..R6) + saveds=6 (S0..S5) = 13`
- x86-32：`SLJIT_NUMBER_OF_REGISTERS=12, SAVED=7` → 可用 R0..R6 但 S0..S5 时 R 需 ≤6
- arm32：`SLJIT_NUMBER_OF_REGISTERS=12, SAVED=8` → saveds=6 时 R0..R5 可用
- 需按架构动态计算：`saveds=6, scratches=SLJIT_NUMBER_OF_REGISTERS-6`（x86-32/arm32 均为 6）
- 但 `loadImm64` 用了 T5/T6（R5/R6），32 位下需改用其他临时寄存器或改写。

### 障碍 B：64 位值被截断
- `Value` 的 tag(8B) + payload(8B)；`load64/store64` 用 `SLJIT_MOV`，
  在 32 位目标（`sljit_sw`=4）只搬 4 字节 → int64/double 载荷被截断。
- 而 `loadImm64` 已有 32 位拆半逻辑（说明作者已意识到该问题，但访存未配套）。
- 注意：tag 值恒为 0..4，低 32 位足够，**tag 的 load64/store64 在 32 位安全**；
  危险的是 payload（偏移 8）的 64 位读写。

### 采用方案：保守快路径
- 32 位目标：算术/比较/一元快速路径全部回退 C 助手（助手是 64 位编译，语义正确）；
  JIT 只保留控制流 + Value 整体搬运（tag/payload 按 4 字节逐段拷贝）+ 调用/全局读写助手。
- 这样既消除解释器指令分派开销，又保证 int64/double 语义与解释器一致。

## 7. 32 位 JIT 重新启用 —— 实现与实测（2026-12-09）

已在 x86-32 与 arm32 上真正启用 JIT（此前完全回退解释器）。关键改造：

1. **寄存器预算与重映射**：32 位目标 scratch=6/saved=6（=12，SLJIT 上限）。
   x86-32 的 S3..S8 是虚拟寄存器（ebp 相对寻址）**不能作内存基址**，
   故将 frame/stack/locals 放在 S0/S1/S2（唯一可作 base 的 saved），
   vm/sp/ret 放 S3/S4/S5，`prologue` 里从入口参数 S0/S1/S2 洗牌。
   同理 x86-32 的 R3/R4/R5 也不能作 base —— `ret()` 用 R2 作 base。
2. **8 字节值搬运**：32 位 GPR 只有 4 字节，用两个 32 位寄存器分高低搬运
   payload；tag 高 4 字节显式清零。int64 常量用 `fset64` 构造位模式再整块写入。
3. **标量运算回退助手**：32 位下 `translate` 跳过 int/float 快速路径，
   直接调 `lax_jit_binary/compare/unary`（正常 C++ 编译，int64 语义正确）。
   `Assembler::supportsNative64()` 驱动该分支。
4. **含调用的函数回退解释器**：32 位下 JIT 与嵌套帧/全局助手的交互在 ABI 边界
   尚未完全验证，保守起见 `jitSupports()` 对含 `OP_CALL*` 的函数返回 false；
   纯算术/循环/比较/一元函数仍可 JIT（主要加速场景）。

实测（qemu-user）：
- x86-32：`make x86-32` 成功，JIT 生成机器码，`jit_semantics/regression/smoke` 三模式一致；
  纯算术循环 1.47s（JIT）vs 2.85s（解释器），约 2×（qemu 模拟稀释）。
- arm32：`make arm` 成功，JIT 生成 1512 字节机器码，全部语义测试一致。

排查过程中确认的 SLJIT 32 位约束（独立程序 t32c/t32e/t32f 验证）：
- `sljit_emit_fmem` 用 S5 作 base 会触发 `check_sljit_emit_fmem` 断言失败；
- x86-32 可作内存 base 的寄存器仅 R0/R1/R2 与 S0/S1/S2。
