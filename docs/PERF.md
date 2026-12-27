# 性能整改记录（对应《性能与 JIT 优化探索》）

本文档记录该优化提案中**已落地**的部分、实测收益、未落地部分的判断依据，以及
可复现的基准方法。所有数字都是本机实测（best-of-3，毫秒），基准源码在 `bench/`。

## 1. 基准与复现

```bash
make -j                                   # 构建 build/native/xen
bench/run.sh                              # 6 个基准，各跑 3 次取最小墙钟
bench/run.sh --no-jit                     # 只看解释器路径
LAX_SAMPLE=1 ./build/native/xen run bench/attr.x          # 1ms PC 采样
LAX_JIT_STATS=1 ./build/native/xen run --jit-threshold 1 bench/call.x
```

同一台机器、同一时段背靠背跑的两轮（避免「早上 vs 晚上」的机器噪声），
best-of-3 毫秒：

| 基准     | 测什么                   | 解释器前 → 后    | JIT 前 → 后     | 提速    |
| ------ | --------------------- | ------------ | ------------- | ----- |
| arith  | 纯整数 `while` 运算        | 351 → 364    | 42 → 42       | —     |
| attr   | `p.x` / `p.y` 读写      | 317 → 317    | **142 → 51**  | 2.8×  |
| call   | `s = add(s, i)`       | 314 → 274    | **175 → 138** | 1.27× |
| dict   | 500k 次 dict 写入 + 读取   | 523 → 252    | **453 → 175** | 2.6×  |
| method | `l.append(i)`         | 316 → 306    | 193 → 184     | 1.05× |
| str    | `str(i)` + `len`      | 108 → 105    | 56 → 56       | —     |

「前」是本轮整改开始时的构建（已包含上一轮缺陷修复），「后」是本次提交。
dict 的 JIT 数在 152–175ms 之间波动（50 万条目对内存布局/分配器状态敏感），
attr 在 40–52ms 之间波动；表里取同批次的一次运行。arith（解释器 351→364 属 ±4%
噪声）与 str 没有实质变化，说明这些改动只作用于它们该作用的路径。

### 1.1 第二轮（三个杠杆落地之后，按残余热点再挖）

第一轮把 attr / call / dict 的大头拿掉之后，热点已经换了位置：`dict` 变成
「探测数组随机访存」、`method` 变成「方法名哈希 + std::function 拷贝」、`call`
变成「每调用一次 resolve 抢一把锁」。第二轮对着新采样继续做（毫秒，测量方法
见表下说明）：

| 基准     | 测什么              | 前 → 后         | 提速    | 手段                                |
| ------ | ---------------- | ------------- | ----- | --------------------------------- |
| call   | `s = add(s, i)`  | **139 → 127** | 1.09× | 去掉每调用的 `isDisabled` 加锁；tl 缓存命中前移 |
| method | `l.append(i)`    | **190 → 164** | 1.16× | 方法表按 uid 索引 + 线程本地单态缓存            |
| dict   | 500k 写入 + 500k 读取 | **188 → 144** | 1.31× | 探测槽 16B → 8B；墓碑多于存活时同尺寸压实        |

arith / attr / str 在这个精度上没有变化（attr 50–54ms 波动，改动不在其路径上）。
这三个数用「基线二进制与新二进制交替跑 4 轮取中位」测得：`dict` / `method` 对
内存布局与页状态很敏感，连续跑同一个二进制的波动能到 25%，交替跑才可比。

### 1.2 第三轮（把提案里剩下的 C1 / C2 / D2 / E6 全部做完）

前两轮之后 `call` 基准的采样还剩两块：`lax_jit_load_global`（全局读走助手）与
`decref`/`incref`（引用计数走助手）。这一轮把它们连同 C1 / C2 / D2 / E6 一起落地，
测量方法同 §1.1（基线二进制与新二进制交替跑 5~6 轮，毫秒）：

| 基准     | 测什么              | 解释器 前 → 后   | JIT 前 → 后      | 手段                                     |
| ------ | ---------------- | ----------- | -------------- | -------------------------------------- |
| call   | `s = add(s, i)`  | 274 → 270   | **126 → 113**  | C1 全局表分页稠密数组 + C2 JIT 全局 IC + E6 refcount 内联 |
| str    | `str(i)` + `len` | **105 → 96** | **56 → 52**    | 同上（`str` / `len` 每次都要读全局内建）               |
| dict   | 500k 写入 + 读取     | **181 → 168** | 80 → 80        | D2 字面量 reserve（构造点已知容量）                 |

arith / attr / method 在这个精度上没有变化（改动不在其路径上）。

### 1.3 第四轮（JIT 内建特化 + `LOAD_METHOD` 方法 IC）

把调用点的内建函数 / 类型构造器 / 容器方法做成 `Obj::jitIntrinsic` 标记 + 专用快路径
`lax_jit_intrinsic`（生成码在调用点检查标记），并给 `OP_LOAD_METHOD` 加按接收者
`ObjType` 缓存 stub 的单态 IC（详见 [JIT 实现](Achieve/JIT.md) §5.2）。本机实测
（`bench/run.sh` best-of-3，毫秒）：

| 基准 | 测什么 | 解释器 | JIT | 提速 |
| --- | --- | --- | --- | --- |
| arith | 纯整数 `while` 运算 | 363 | 41 | 8.9× |
| attr | `p.x` / `p.y` 读写 | 325 | 45 | 7.2× |
| call | `s = add(s, i)` | 284 | 120 | 2.4× |
| dict | 500k 次 dict 写入 + 读取 | 185 | 78 | 2.4× |
| method | `l.append(i)` | 310 | **67** | **4.6×** |
| str | `str(i)` + `len` | 98 | 40 | 2.5× |

`method` 受益最直接（`l.append` 从「方法查找 → stub 调用 → CallArgs 构造」变为
生成码内联的方法 IC + `lax_jit_intrinsic` 快路径）；arith/attr/call/str 不在本次
改动路径上，数值与上一轮持平（波动范围内）；dict 基准走的是下标读写而非方法调用，
同样不受影响。覆盖范围与语义回退约束见 `tests/jit_builtins.x`（107 个特化点）。

## 2. 已落地

### 2.1 属性访问：JIT 内联隐藏类单态 IC（提案 B1，收益最大）

现状问题：`LOAD_ATTR` / `STORE_ATTR` 全走 `auxCall → lax_jit_*_attr → VM::opLoadAttr
→ loadAttr`。采样显示 `attr` 基准里 **55%** 的时间在「助手 → 解释器指令 → 属性查找」
这条链上，JIT 只占 41%。

实现（`jit.h` 的 `JitAttrIC`、`jit.cpp` 的 `lax_jit_*_attr_ic`、`jit_sljit.cpp` 的
`loadAttrIC/storeAttrIC`）：

- 编译期为函数的每条属性指令分配一份 `JitAttrIC{shape, slot, nameIdx}`，
  地址以立即数编进机器码（块由 `JitEngine` 持有，随代码释放）。
- 生成码内联判定：`tag==OBJ` ∧ `*(u8*)(obj+type)==Instance` ∧ `obj->shape == ic->shape`
  ∧ `ic->slot*16 < slots 字节长度` → 直接从 `slots[slot]` 取值/写值。
  命中路径只有「两次比较 + 一次数组下标 + 一次 incref/decref 调用」。
- 任一条不满足 → 跳通用助手 `lax_jit_*_attr_ic`，它在命中实例槽时**回填 IC**，
  于是同一处属性访问从第二次起走机器码。
- 所有权：LOAD 先把新值拷入栈顶槽、给新值 incref，再释放旧对象（旧对象可能是槽值的唯一持有者，
  顺序颠倒会在链式临时实例上产生悬垂读取；实现同时检测 `g_sharedRefs`，多线程直接退慢路径）；
  STORE 先读旧值 → 搬入字段槽 → 清空栈槽 → 释放旧值，顺序与解释器一致。

Shape 一经创建不可变且进程内永不释放，因此「Shape 指针相同 ⇒ 槽号相同」是硬保证。
32 位目标没有这条快路径（载荷要走浮点寄存器中转，收益抵不上复杂度）。

`attr` 基准 142ms → **51ms**（提案估算 40–60ms，实测落在区间内；重复运行在 40–52ms
间波动）。

### 2.2 字典 / 集合：索引去 `vector` 化（提案 D1）

原实现 `std::unordered_map<uint64_t, std::vector<size_t>>`：每个哈希桶一个
`std::vector`，零冲突时也要为桶单独堆分配，rehash 时逐个析构/搬运。
500k 元素 dict = 500k 次桶分配，采样里 22% 时间耗在 `_M_rehash / clear / 桶分配`。

改为 `HashIndex`（`obj.h`）：单块连续数组 + 线性探测 + 墓碑删除，同哈希不同 key
的条目各占一个槽（探测序列天然把它们串起来）。`dict` 基准 453ms → **175ms**，
解释器路径 523ms → 252ms。

### 2.3 函数调用：父帧栈切片直接绑定（提案 A1/A2/A4）

采样显示调用开销分散在 `callFunction` / `bindArgs` / `CallArgs` 增长 /
`locals.resize` / `derefs` 拷贝上，没有单一热点。改动：

- 新增 `VM::callFast(fn, argv, npos)`：实参是父帧值栈上的连续切片，直接绑定进
  新帧 `locals`，**完全跳过 `CallArgs`**。只覆盖「普通用户函数 + 纯位置参数」，
  其余形态（内建函数、`*args`/`**kwargs`、生成器、泛型约束、缺参数需要报错文案）
  回退通用路径，语义只有一份实现。
- `callFunction` 里的 JIT 分派 / 调用栈维护抽成 `VM::execFrame`，两条路径共用。
- 通用路径补 `args.pos.reserve(npos+1)`（方法调用还要插 self，不预留必然重新分配）。
- `frame.derefs = fn->cells` 在 `fn->cells` 为空（绝大多数函数）时整体跳过。
- `n_cells == 0` 时不再走 cell 分配与 `syncCellParams` 循环。

`call` 基准 175ms → **138ms**（解释器 314 → 274）。

### 2.4 select：事件驱动等待替代 1ms 轮询（提案外，缺陷清单遗留项）

原实现「全部 case 未就绪 → `sleep(1ms)` → 重试」：等待期间空转 CPU，且有最高
1ms 的响应延迟。

现在：循环体开头先采样进程级「通道代数」（`__chan_seq()`），尝试完所有 case 仍
无就绪时 `__chan_wait(snap)` 阻塞到代数变化；任何通道的收发/关闭都会推进代数并
唤醒等待者（`ChanObj::send/recv/trySend/tryRecv/close` 全部 `chanBumpSeq()`）。
采样在尝试**之前**，因此不存在「变化发生在尝试之后、等待之前」的丢失唤醒；
另有 200ms 兜底超时，仅用于「某条路径漏了通知」时退回轮询语义。

顺带修正了无缓冲通道的握手语义：改为「在途槽容量 1、发送方等对端取走才返回」，
发送方仍然同步，而接收方（含 select 的非阻塞尝试）只需看槽里有没有值。
原语义要求"先有接收者在等待"，select 只做非阻塞尝试、不会登记为等待者，于是
`select` + 阻塞发送方会双双挂死。

实测：等待 0.3s 的 select，进程 CPU 占用从 ~30%（1ms 轮询）降到 0%。

### 2.5 推导式变量作用域（缺陷清单遗留项）

`[x for x in ...]` 的循环变量此前泄漏到外层作用域。现在每个 target 名字在**当前
函数**里另分配一个匿名 slot，并把「名字 → 变量信息」表临时指向它，推导式结束
（含嵌套）后还原。不重建 `Scope`：cellvars/freevars 在 resolve 阶段已定稿。
已知局限（已在代码注释标注）：外层同名变量已被 cell 化时，推导式体内的嵌套函数
仍捕获外层 cell —— 该捕获关系在 resolve 阶段就已确定。

### 2.6 其他已落地项

| 提案 | 内容 |
| --- | --- |
| B3 | 类层次成员查找去掉 `std::function` 递归（每次未命中都会构造一个 ≥32B 的 `std::function`），改为普通递归函数；实例快路径提到 `loadAttr` 最前面，命中时只碰「类型比较 + IC 槽查找 + 数组下标」 |
| C1' | 模块全局表的键早就是编译期算好的 uid（无字符串哈希）；本轮未改成稠密数组，见 §4 |
| E2/E3 | `hasLoop` 计入 `OP_FOR_ITER` 回边；`CALL_EXPAND` 不再进 JIT 白名单（此前放行但无 `translate` 分支，每次翻译失败并**永久 disabled**） |
| E4 | `JitTlCache` 带代际号，`~JitEngine` 自增使所有线程的命中缓存整体失效 |
| E5 | 只为「可能抛错」的指令写 `frame->ip`；属性 IC 快路径不写（助手带 ipOff） |
| F1–F3 | 分配器区域耗尽标志（避免每次分配抢锁）、`classOf(0)` 归入最小类、释放时类号越界校验 |
| 并发门禁 | `TaskState::done` 改 `std::atomic<bool>`：`t.done()` 是无锁窥视、任务线程在另一把锁内置位，普通 `bool` 构成数据竞争（TSAN 报 `vm.cpp:1224` 写 / `1194` 读）。同时 `make test-san` / `test-asan` 补上失败判定——此前只 grep 打印、不看退出状态，断言中途失败也只是"少打印一行 PASSED"，门禁形同虚设 |

### 2.7 字典索引：探测槽 16B → 8B（第一轮 D1 的延续）

第一轮把桶去 `vector` 化之后，`dict` 的采样变成了「50% 在 `DictObj::get`、
17% 在 `set`，JIT 代码只占 11%」——算法已经不是瓶颈，剩下全是对探测数组的
**随机访存**：500k 条目的表是 2^20 个槽，`{uint64 hash, size_t idx}` 每槽 16 字节
就是 16MB，远超 LLC。

改成 `{uint32 fp, uint32 idx}`（8 字节）后表只有 8MB：

- 探测起点、快速排除都用 32 位指纹（`fpOf(h) = (uint32)(h ^ h>>32)`）。指纹
  碰撞只是让两个 key 共用探测序列，仍由 `equalValue` 区分，正确性不受影响。
- 空槽/墓碑用 `idx` 的哨兵值（`0xFFFFFFFF` / `0xFFFFFFFE`）标记，不再占 hash 字段。
- 顺手补上第一轮注释里承诺但没做的「墓碑压实」：`insert` 发现墓碑多于存活条目
  时同尺寸重排，而不是无脑扩容——大量 `del` 之后又插入时不会把表撑大。

`dict` 188ms → **144ms**。回归用例覆盖了「建 800 条、删掉四分之三再全部补回」
（压实路径）、int/str/tuple 混合键（指纹碰撞）与 set 的删除重插。

### 2.8 内建方法表：按 uid 查找 + 线程本地单态缓存

`method` 基准（2M 次 `l.append(i)`）的采样里，`unordered_map<std::string,
NativeMethod>::find` 占 5.2%：每次方法调用都要给 `"append"` 算一遍字符串哈希、
再比一次字符串。而 `loadAttr` 的调用方手里**早就有名字的 uid**（编译期算好的）。

- `methodByUid(ObjType, uint32)`：首次调用时把所有内建方法表（20 张）摊平成
  一张 `(type<<32)|uid → const NativeMethod*` 的索引，之后一次 64 位整数哈希。
- 再加一层 8 项的**线程本地直接映射缓存**（`idx = uid & 7`）：热循环里同一条
  属性指令反复查同一个方法，命中路径变成「一次 TLS 访问 + 一次比较」，采样里
  这个函数从 5.3% 降到 1% 以下。
- 值取指针后不再拷贝 `std::function`，`stubFor` 的缓存键仍是表内节点地址
  （与原来 `&it->second` 完全一致），单例派发行为不变。

`method` 190ms → **164ms**。

### 2.9 JIT resolve：去掉每调用的锁

`execFrame` 每次调用都先 `jit->isDisabled(&irf)` 再 `resolve` —— 前者是一把
`std::mutex`（采样 2.3% + 3.2% 的 `pthread_mutex_lock/unlock`）。但 `resolve`
自己的 `thread_local` 缓存里**已经**有「已判定不可 JIT」的负结果，这次加锁纯属
多余：删掉 `isDisabled` 前置判断，热路径全程无锁。

同时把 tl 缓存从「线性扫描 16 条」改成「命中项前移 + 首项优先比较」：热循环里
反复解析的是同几个函数，稳定命中第一条，省掉平均 8 次指针比较
（`resolve` 3.1% → 0.8%）。

`call` 139ms → **127ms**。

### 2.10 模块全局表：`unordered_map` → 按 uid 分页的稠密数组（提案 C1）

`ModuleObj::attrs` 原来是 `unordered_map<uint32_t, Value>`。全局名在编译期就
算好了 uid（`internUid`），所以字符串哈希早就没了，剩下的开销是**节点跳转**：
一次 `find` 要先取桶数组、再取节点、再比 key，三次依赖内存访问，而全局读
（`OP_LOAD_GLOBAL`）在模块级代码里几乎每几条指令就有一次。

改成 `GlobalTable`（`obj.h`）：`pages[uid >> 6]` 指向一个 `GlobalPage{ Value v[64];
uint64_t present; }`。取值是「一次下标 + 一次位测试 + 一次取值」，没有指针追逐：

- **存在性用位图而不是 tag 判断**：全局值本身可以是 `None`，不能用 `Value` 的
  tag 区分「未定义」与「已定义为 None」。
- uid 在进程内唯一但**稀疏**（内建模块与用户模块共用一张名字表），所以按 uid
  分页而不是直接开一个大数组 —— 只为真正用到的 uid 段分配页。
- `keys` 保留插入序，供 `vars()` / `dir()` 遍历，语义与原 `unordered_map` 的
  遍历一致（原来也不保证顺序，现在反而稳定了）。
- 并发语义不变：单线程（`g_sharedRefs` 未置位）不加锁，多线程下仍在
  `ModuleObj::mu` 内完成「拷贝 + incref」。

顺带把 `VM::builtins` 也换成同一套 `GlobalTable`：`findBuiltin` 原来要
`unordered_map<std::string, Value>::find`，每次未命中模块全局就要算一遍字符串
哈希；现在 `findBuiltinUid(uid)` 直接整数下标。

### 2.11 JIT 内联全局单态 IC（提案 C2）

与 §2.1 的属性 IC 同一套机制，编译期为每条 `OP_LOAD_GLOBAL` 分配一个
`JitGlobalIC{module, page, slot, pageIdx, mask, nameIdx}`，地址作立即数编进机器码。
命中条件全部在生成码里判定，任一条不满足就跳 `missL` 走通用助手：

```
frame->module == ic->module          // 单态模块
∧ !g_sharedRefs                      // 多线程下页表会被并发扩容，不走快路径
∧ pageIdx*8 < pages 的字节长度        // 页表可能还没长到这一段
∧ pages[pageIdx] == ic->page         // 页没有被换掉
∧ (page->present & ic->mask) != 0    // 这个名字没有被 del
```

命中后把 `page->v[off]` 搬到新栈顶槽并补一次内联 incref。慢路径助手
`lax_jit_load_global_ic` 在单线程下回填 IC（多线程不回填，避免无锁读页表）。

`STORE_GLOBAL` 没有做 IC：写全局在热循环里远少于读，而写路径要处理「旧值释放 +
新值搬入 + 页可能刚被分配」三件事，内联后代码体积明显变大，收益抵不上。

### 2.12 引用计数内联（提案 E6）

`lax_jit_incref` / `lax_jit_release` 原来每次都是一次 C 函数调用。JIT 生成的
代码里这两个调用非常密集（每次属性读写、每次调用返回都要各来一次）。

现在生成码直接内联「读 `g_sharedRefs` → 非原子 inc/dec 或跳助手」：

- `g_sharedRefs` 是**运行期**切换的（第一次 `go` 之前为 false），所以每处都读一次
  这个字节（一次 `MOV_U8`，命中时预测良好），而不是在编译期二选一。
- 切换只会从 false 变 true，且置位发生在线程创建之前 —— 因此**已经编译好的代码
  在切换后同样会走原子路径**，不需要让旧代码失效。
- `dec` 减到 0 时跳 `lax_jit_destroy` 只做析构（计数已经减过了，不能再减一次）。
- 调用点传入的 `SLJIT_R0` 约定不变，内部只用 R0/R1，不破坏 T0..T6 里的活值。

### 2.13 字典 / 集合字面量预增长（提案 D2）

`OP_BUILD_DICT` / `OP_BUILD_SET` 的元素个数在编译期已知，直接
`index.reserve(n)` + `entries.reserve(n)`；`DictObj::remove` 之后重建索引时同样
先 reserve。`HashIndex::clear()` 也改成「只重置槽、不释放数组」—— 调用点
（删除后重建）马上就要重新填满，释放掉反而要再分配一次。

### 2.14 异常传播：`throw` → 跨帧状态位 + 显式回退

§6.2 里点名的「独立的一轮改造」，本轮做完了。

**问题**：`raise` 一律走 C++ 异常（`throw RaisedException`）。一次 throw 的代价是
`__cxa_allocate_exception` + 两阶段栈展开（`__gxx_personality_v0` /
`_Unwind_Find_FDE`），10 万次 `raise`+`except` 要 224ms（CPython 21ms）。而且它
**与 JIT 无关** —— JIT 224ms / 解释器 228ms，采样里开销全在展开上。

**做法**：本帧没有可用 handler 时**不抛**，而是把异常对象写进 thread_local 的
待传播槽 `VM::pendingExc`，并返回哨兵值 `excMark()`（tag `0xDEAE`，与
`yieldMark()` 的 `0xDEAD` 同一手法）。上一层看到哨兵就接着在自己的异常表里找
handler，找不到继续向上。

- `execute` 里新增两个 lambda：`propagateExc`（记回溯、弹本帧 `callStack`、最外层
  转 `UncaughtException`、否则写槽返回哨兵）与 `adoptPending`（取槽 → 本帧
  `dispatchException` → 接不住再 `propagateExc`）。
- `OP_RAISE` / `OP_RERAISE` 改为「先本帧 `dispatchException`，接不住才
  `propagateExc`」；`catch (RaisedException&)` 同样改成 `return propagateExc(...)`。
- 传播点补齐：`OP_CALL` 的 `callFast` 快路径与 `callValueImpl` 通用路径、
  `OP_MAKE_CLASS` 的类体、`execFrame` 的 JIT 出口（`jitHasRaised()` → 写槽返回
  哨兵，不再 `throw`）、`generatorNext` / `loadModule` / `doExec` / `run` 的
  `execute(frame)` 返回值。
- **C++ 助手边界保持原语义**：`callValue` 拆成不抛的 `callValueImpl` + 会抛的
  包装（看到哨兵就 `throw RaisedException(takePendingExc())`）。于是
  `loadAttr` / `binaryOpValues` / 原生函数 / 迭代器 / `builtins.cpp` /
  `obj.cpp` / `stdlib.cpp` 里那几十处既有调用点**一行都不用改**，语义完全不变。
  只有「解释器帧 → 解释器帧」这条最热的路径不再有栈展开。
- JIT 侧：`lax_jit_call` 的 `callFast` 结果加哨兵检查，命中就调新增的
  `jitAdoptPending()`（取槽 → 写 `g_jitRaised` / `g_jitError` → 返回 -1），与助手
  捕获 C++ 异常的出口完全一致。

**实测**（`bench/exc.x`，10 万次 `raise`+`except`）：224ms → **24ms**，约 9.3×；
单次 2240ns → 240ns。JIT 与解释器仍然相同（都是 24ms）—— 这条路径本来就不经过
JIT，现在也不经过 C++ 栈展开。与 CPython 的比值从 0.09× 变成 **0.79×**。

**验证**：跨 3 帧传播、逐层 handler、`reraise`、生成器内 raise（抛过异常的生成器
按 Python 语义作废）、类体内 raise、`__init__` / `__call__` 内 raise、`finally`
嵌套、`except` 类型不匹配继续向上、goroutine 内 raise 后 `join()` 重抛、模块导入、
未捕获异常的多层回溯 —— 默认 / `--jit-threshold 1` / `--no-jit` 三种模式输出逐字节
相同；`make test` / `make test-asan` / `make test-san` 全绿。

**残留开销**：现在 240ns/次 里主要是 `makeException` 构造异常对象 +
`exceptionToString` 拼文本 + `dispatchException` 线性扫异常表，与 CPython 的
190ns 同一量级。要再往下就得让异常对象惰性格式化（`text` 只在真要打印时才拼），
属于另一条线。

## 3. 验证

- `make test`：ALL TESTS PASSED，含 20 个用例的**三模式一致性**（`--jit-threshold 1`
  / 默认 / `--no-jit` 逐字节相同）。
- `tests/fixes.x` 新增回归：推导式作用域（模块级/函数级/嵌套）、select 与无缓冲
  通道握手、select 的 default 分支、属性 IC 的形状变化/删字段/同类不同序/
  类属性回落/`__class__`/`__dict__`；第二轮补上字典索引的墓碑压实（删一半再补回）、
  int/str/tuple 混合键（指纹碰撞不能串键）与 set 的删除重插；第三轮补上全局表的
  `del` 后重建（位图清除 → 重新赋值）、跨模块同名全局不串（IC 的模块判定）、
  全局 IC 在 `g_sharedRefs` 置位后退回慢路径。
- `tests/regression.x` 的 `assert not t.done()` 原本依赖调度：任务函数是纯计算，
  TSAN 构建下子线程常在 `go` 返回前就跑完，断言必失败（与本次改动无关，改动前的
  基线同样失败）。改为任务函数先 `time.sleep(0.05)`，断言强度不变。
- `make test-asan`（ASAN+UBSan）、`make test-san`（TSAN）：`regression.x` /
  `concurrency_api.x` / `fixes.x` 三份用例零 UAF / 越界 / UB / 数据竞争，两个门禁
  现在都会在「缺 PASSED 标记」或「出现 sanitizer 警告」时直接失败。
  LSan 残留 30767 / 16898 / 89151 字节，JIT 与 `--no-jit` 逐字节相同。这些都是
  进程退出时的全局常量池与编译期作用域残留，不在门禁内。相对第二轮的
  26647 / 15602 / 75663 涨了约 4KB / 1KB / 13KB，来源是 `GlobalTable` 的页
  （每页 `64 × 16B + 8B`）与 `keys` 数组 —— 模块对象本身在退出时不释放，它的
  全局表自然也跟着残留，属于同一类「故意不释放」。用 ASAN 的泄漏栈核对过：
  残留项里 `GlobalTable::set` 只有 1 处（页指针数组扩容），没有「分配了页但
  模块已析构」这种真泄漏。

## 4. 未落地项与判断

| 提案 | 状态 | 理由 |
| --- | --- | --- |
| A3 resolve 结果挂到 FuncObj | 部分 | 实际做的是「tl 缓存无锁命中 + 首项优先」，`resolve` 已从 3.1% 降到 0.8%。再往 `FuncObj` 上挂一份缓存，要多一次原子读 + 两处失效同步（引擎析构、动态编译），换不到 1%，不值得 |
| G1 计算 goto | **实测后回退** | 见下方 §4.1 |
| method 基准 | 部分 | 方法查表这条线已在 §2.8 做掉（190→164ms）。剩下的 2M 次 `append` 里有 6% 是 `vector` 扩容搬移、7% 是 JIT→`callFast`→内建派发的固定开销，与调用/属性两条主线不重叠 |

### 4.1 G1（计算 goto）：做了，实测更慢，已回退

提案把 G1 列为「需实测才有结论」的实验项，这一轮真的做了：

- 先确认前提：`objdump` 反汇编 `VM::execute` 可见编译器**已经**为
  `switch (op)` 生成了跳转表（`cmp $0x57,%bl; ja default; movslq (%rdi,%rdx,4);
  notrack jmp *%rdx`），88 个 opcode 全部有 case、取值连续。
- 用脚本把主 `switch` 精确改写成计算 goto：88 个 case 标签 + 256 项派发表
  （`static const void* const dispatchTable[256]`，未知 opcode 落到 `L_DEFAULT`），
  64 处属于主 switch 的 `break` 换成 `LAX_DISPATCH()`，5 处属于内层
  `switch (c.type)` 的 `break` 保留 —— 归属用 token 级块栈扫描判定，不靠缩进猜。
- 功能验证：`fixes.x` / `regression.x` / `concurrency_api.x` 全绿。

实测（解释器路径，基线与新版交替跑 4 轮，毫秒）：

| 基准     | switch 派发 | 计算 goto | 变化    |
| ------ | --------- | ------- | ----- |
| arith  | 357       | 370     | −3.6% |
| attr   | 317       | 332     | −4.7% |
| method | 285       | 315     | −10%  |
| str    | 96        | 105     | −9%   |
| dict   | 231       | 227     | ±2%   |

**结论：回退。** 原因大概是 `execute` 的每个 handler 体量都不小（要访问
`frame`/`stack`/常量的多个字段），跳转表版本让编译器把「取指 + 派发」放在一处，
所有 handler 共享同一段代码，I-cache 与分支预测都更友好；计算 goto 把派发复制
到 64 个位置后，指令 footprint 变大，反而更慢。这类改造在「handler 很短」的
解释器上才稳定占优。

代码已回退到 switch 版本，本节只保留数据。

## 5. 基准源码

`bench/arith.x`、`attr.x`、`call.x`、`dict.x`、`method.x`、`str.x`，驱动脚本
`bench/run.sh`。

## 6. 与 CPython 的对照

`bench/compare_py.sh` 把同一份 `.x` 源码同时喂给 xen（JIT / 解释器）和 CPython，
三方**交替**运行（默认 5 轮，可 `ROUNDS=9`），取最小墙钟，并分别扣除各自
的启动开销（xen 约 2ms，CPython 约 47ms）。基准文件本身就是合法 Python，
两边输出逐字节相同（已逐个核对），所以比的是纯粹的执行速度。

环境：AMD EPYC 9K65，g++ 13.3.0 -O2，x-lang 1.0.0，CPython 3.11.1
（该版本已带自适应特化解释器），无 PyPy 可比。

下表是第五轮优化（dict / fib / foriter / closure / exc 专项，见 §8）之后的快照。
净耗时（毫秒，已扣启动），`py/jit` > 1 表示 xen 更快（最新第六轮 `fib`/`exc`
已进一步降到净 23ms / 17ms，见 §9）：

| 基准      | 测什么                        | xen JIT | xen 解释器 | CPython | py/jit | py/nojit |
| ------- | ------------------------- | ------: | -----: | ------: | -----: | -------: |
| arith   | 300 万次 `while` 整数运算       |  **40** |    383 |     163 |  4.08× |    0.43× |
| attr    | 200 万次 `p.x` / `p.y` 读写   |  **44** |    336 |     178 |  4.05× |    0.53× |
| dict    | 50 万次写入 + 50 万次读取          |  **37** |    126 |      79 |  2.14× |    0.63× |
| str     | 50 万次 `str(i)` + `len`     |  **41** |     97 |      67 |  1.63× |    0.69× |
| method  | 200 万次 `l.append(i)`       |  **66** |    300 |     106 |  1.61× |    0.35× |
| strcat  | 20 万次 `str(i) + "-x"` 入列表  |  **28** |     60 |      40 |  1.43× |    0.67× |
| foriter | 100 万次推导式 + `for` 遍历       |  **40** |    175 |      54 |  1.35× |    0.31× |
| call    | 200 万次 `s = add(s, i)`     |    102 |    291 |     118 |  1.16× |    0.41× |
| closure | 20 万次闭包调用（`nonlocal` 写）   |     11 |     29 |      12 |  1.09× |    0.41× |
| exc     | 10 万次 `raise` + `except`   |     24 |     25 |      22 |  0.92× |    0.88× |
| fib     | `fib(27)`，63.6 万次调用        |     32 |     79 |      21 |  0.66× |    0.27× |

- **几何平均：xen JIT 相当于 CPython 的 1.56×**（11 项），解释器路径 0.48×。
  JIT 相对自己的解释器是 4.09×。
- 总耗时（11 项相加）：xen JIT 465ms，CPython 860ms，xen 解释器 1901ms。

### 6.1 单操作耗时（纳秒/次）

| 基准      | 循环次数    | xen JIT | xen 解释器 | CPython |
| ------- | ------- | ------: | -----: | ------: |
| arith   | 300 万   |    13.3 |  127.7 |    54.3 |
| attr    | 200 万   |    22.0 |  168.0 |    89.0 |
| call    | 200 万   |    51.0 |  145.5 |    59.0 |
| fib     | 63.6 万  |    50.3 |  124.2 |    33.0 |
| method  | 200 万   |    33.0 |  150.0 |    53.0 |
| closure | 20 万    |    55.0 |  145.0 |    60.0 |
| dict    | 100 万   |    37.0 |  126.0 |    79.0 |
| foriter | 100 万   |    40.0 |  175.0 |    54.0 |
| str     | 50 万    |    82.0 |  194.0 |   134.0 |
| strcat  | 20 万    |   140.0 |  300.0 |   200.0 |
| exc     | 10 万    |   240.0 |  250.0 |   220.0 |

### 6.2 读法

**xen 赢在「JIT 内联掉的纯语言级操作 + 容器就地快路径」**：arith（4.08×）与 attr（4.05×）的循环体
完全落在 JIT 生成的机器码里 —— 整数运算不装箱、属性读写走内联单态 IC，
CPython 3.11 的特化解释器仍要每轮过一次字节码派发与对象装箱。dict（2.14×）得益于
整数键 identity 哈希（顺序键落在连续桶）与合并探测；method（1.61×）与 foriter（1.35×）
分别受益于 `list.append` 薄入口与 `for_iter` 的 List/Tuple/Range 直连迭代。

**接近或在追平**：

- `closure`（1.09×）、`call`（1.16×）：单次调用 51–55ns vs 59–60ns，
  xen 的 `callFast` 每次要取帧、绑定参数与维护 `callStack`，与 CPython 3.11
  内联帧的框架调用已在同一量级。
- `exc`（0.92×）：单次 240ns vs 220ns。`raise` 不走 C++ 栈展开（§2.14），
  本轮又去掉了 `ValueError("x")` 的 `CallArgs` 分配、`except` 类型匹配的
  `vector<string>` 构造和 `isinstance` 调用；剩余主要是异常对象生命周期与主循环派发。
- `fib`（0.66×）：单次调用 50ns vs 33ns。CPython 3.11 的递归调用是「栈帧内联 +
  一次 C 递归」，xen 的每次递归仍要经过 `lax_jit_call` → `callFast` → `tryExecJit`
  的帧获取/绑定/JIT 入口。本轮已缓存 `FuncObj::jitEntry` 并让热函数直连 JIT，
  剩余差距主要在分层调用与帧生命周期，非单点优化可抹平。

### 6.3 复现

```bash
bench/compare_py.sh                        # 11 项，三方交替 5 轮
ROUNDS=9 bench/compare_py.sh               # 更多轮次
PY=/path/to/python3.12 bench/compare_py.sh # 换 Python 版本
```

新增基准：`bench/fib.x`、`foriter.x`、`strcat.x`、`closure.x`、`exc.x`
（前 6 项沿用 §1 的 `arith`/`attr`/`call`/`dict`/`method`/`str`）。

## 7. 高级特性专项优化（box / 反射 / PEG / quote / proxy / sourcemap / cordis / buildgraph）

前几轮优化集中在解释器主干（属性 IC、调用、字典、JIT 内建），这一轮对高级特性
模块做专项采样与优化，同时修正优化过程中暴露的语义缺陷。基准驱动为新增的
`bench/run_adv.sh`（8 个基准，各跑 3 次取最小墙钟，毫秒），源码在 `bench/`。

### 7.1 前后对比

同一台机器、同一时段背靠背测量的 best-of-3 墙钟（毫秒）：

| 基准 | 测什么 | 解释器 前 → 后 | JIT 前 → 后 | 解释器提速 | JIT 提速 |
| --- | --- | --- | --- | --- | --- |
| box | `Box(i)` 构造 + 自动拆箱算术/比较 | 126 → **79** | 94 → **46** | 1.59× | 2.04× |
| refl | `isinstance/type/hasattr/getattr/dir` | 111 → **73** | 89 → **36** | 1.52× | 2.47× |
| peg | 组合子解析（正则/回溯/命名捕获/节点） | 63 → **13** | 64 → **13** | 4.85× | 4.92× |
| quote | 模板渲染 + 标识符重写 | 65 → **45** | 59 → **39** | 1.44× | 1.51× |
| proxy | 子类代理拦截 + `proceed()` | 102 → **75** | 71 → **53** | 1.36× | 1.34× |
| smap | 映射收集 / VLQ 编码 / 解码往返 | 119 → **83** | 92 → **59** | 1.43× | 1.56× |
| cordis | 事件派发 + 服务查询 | 111 → **87** | 73 → **58** | 1.28× | 1.26× |
| bgraph | 图构建 + 拓扑排序 | 113 → **90** | 98 → **78** | 1.26× | 1.26× |

基础基准（`bench/run.sh`）复测无回退：arith 386/42ms、attr 337/46ms、call 289/116ms、
dict 189/78ms、method 299/69ms、str 99/41ms（解释器 / JIT）。

### 7.2 各项优化

- **boxing / 反射（`obj.{h,cpp}`、`builtins.cpp`、`vm.cpp`、`proxymod.cpp`、`cordismod.cpp`、`jit_intrinsics.{h,cpp}`）**：`ClassObj` 缓存拆箱标量类型、类层次运算符重载位图、`dir(C)`/`dir(inst)` 排序结果（成员变更时失效），装箱运算与 `dir()` 热路径不再每次重建 `std::function` 或反复查祖先；`unboxValue` 改为返回指针并带自引用防护；`isInstanceValue`/`isSubclassValue` 抽出共享核心，`findClassMethodUid` 去 `std::function`；`internUid` 加线程本地缓存；`DictObj` 新增按 `std::string` 查找/写入的 `setStr`/`getStr`（免临时 `StrObj`）；`CallArgs::get/has` 增加 `const char*` 重载；反射内建共用核心与 uid 热路径，JIT 新增 `JI_ISINSTANCE/JI_HASATTR/JI_GETATTR/JI_DIR` 特化，`JI_TYPE` 支持 `Instance`。`BoundMethod` 统一注入 self，修复原生类方法取成值再调用的参数错位。
- **PEG（`pegmod.cpp` + 新增 `fast_regex.h`）**：新增轻量 ECMAScript 子集正则引擎 `FastRegex`（字节码 + 线程本地回溯栈零堆分配），`Rule::Rx` 同时保留 `std::regex` 回退；不支持的特性（反向引用、前后瞻、POSIX 类、`\c`、非 ASCII `\u`、超大计数等）编译时返回 `nullptr` 自动回退。与 libstdc++ `std::regex(ECMAScript)` 做了 17750 次差分测试，0 差异（对齐了 `.` 不匹配 `\r`、子区间 `\b`/`\B` 左边界、`\c` 行为）。`ParseCtx` 改为惰性构建行列/码点前缀数组，`srcPtr`/`arena` 按需创建；`seq`/`many` 预留容量并修正失败路径泄漏；`node` 捕获直写字段；递归深度守卫改 RAII；源码按引用传递。
- **quote（`quotemod.cpp`）**：`Fragment` 的 7 个方法提升为类级共享 `FuncObj`，每次 `makeFrag` 只建实例与必要字符串，`kind` 用进程级共享只读值；模板参数解析在无额外 kwargs 时不复制字典；`getStr`/`string_view` 重写热路径，`renderTemplate` 仅在含换行时计算缩进，`rewriteWithMap` 小映射（≤8 项）走线性比较免临时字符串。
- **proxy（`proxymod.cpp`）**：代理方法共享方法名字符串与 uid，`CallArgs`/参数列表预留容量；`callTargetMethod` 正确携带目标方法的 `methodSelf`（转发到原生目标方法时不丢 self），`aop` 链复用方法名字符串。
- **sourcemap（`sourcemapmod.cpp`）**：`Mapping` 改存 `sourceIdx`/`nameIdx`，`SMState` 用哈希表去重并共享只读 `StrObj`；VLQ 编码改为 256 项查表，已有序映射不复制直接输出；解码器共享 6 个字典键并预留容器容量；`SourceMap`/`Builder` 全部方法提升为类级共享。
- **cordis（`cordismod.cpp`）**：小容量内联监听器缓冲 `ListenerBuf`（8 槽内联）；`emitLocal` 在单次加锁内按 prepend 逆序/普通顺序收集并顺手失活 once 监听器，不再复制整份监听器数组；`dispatch` 复用一份 `CallArgs`，叶节点走无 `order/seen` 分配的父链快路径；字符串参数免拷贝。
- **buildgraph（`buildgraphmod.cpp`）**：`GraphState` 增加 id→下标索引并预留容量；`Node.__repr__` 与 `Graph` 全部方法提升为类级共享；`NodeDef` 缓存 id/时间戳/输入输出依赖的字符串 `Value` 供 `makeNode` 复用；拓扑排序重写为下标数组 + 前向星 + 最小堆，去掉 `std::set<std::string>` 与字符串拷贝；环检测同样改用下标。

### 7.3 顺手修复

- `getIndex` 此前对实例属性上的 native `__getitem__` 也包 `BoundMethod` 并注入 self，导致 `collections.Counter` 下标取值错误；现仅对来自类方法表的 `__getitem__` 注入 self。
- 装箱实例自引用（`b.value = b`）在拆箱路径中可能死循环，`unboxValue` 加自引用防护。
- 代理原生方法闭包悬垂与 `BoundMethod` 原生方法 self 丢失（见前序审查修复，本轮补回归断言）。

### 7.4 验证与复现

```bash
make -j                                   # 构建
make test                                 # 单元 + 功能 + JIT 三模式一致性（含 tests/adv_opt.x）
bench/run_adv.sh                          # 高级特性基准（best-of-3）
bench/run_adv.sh --no-jit                 # 只测解释器
```

新增 `tests/adv_opt.x`（39 条断言）覆盖：BoundMethod 原生/用户方法值调用、装箱自引用、
反射热循环与 JIT 一致性、FastRegex 锚点/懒惰量词/UTF-8 字符类/前后瞻回退/词边界、
PEG 捕获与位置、quote 类级方法与模板、sourcemap 往返共享键、proxy 转发/proceed、
cordis 事件/序列化/服务、buildgraph 拓扑与节点属性。三模式（默认 / `--jit-threshold 1` /
`--no-jit`）全部通过；ASan/UBSan 抽检高级特性测试无内存与未定义行为报告。

## 8. 五基准专项优化（dict / fib / foriter / closure / exc）

第五轮针对与 CPython 差距最大的五个基准做专项采样与优化。基准文件沿用
`bench/{dict,fib,foriter,closure,exc}.x`，测量为扣除 xen 启动（约 2ms）后的
净耗时 best-of-5（毫秒，机器有 ±10% 波动）；对比数据见 §6。

### 8.1 前后对比

| 基准 | 测什么 | 解释器 前 → 后 | JIT 前 → 后 | JIT 提速 |
| --- | --- | --- | --- | --- |
| dict | 50 万次写入 + 50 万次读取 | 173 → **126** | 79 → **36** | 2.19× |
| fib | `fib(27)`，63.6 万次调用 | 79 → **79** | 36 → **32** | 1.13× |
| foriter | 100 万次推导式 + `for` 遍历 | 168 → **169** | 53 → **38** | 1.39× |
| closure | 20 万次闭包调用（`nonlocal` 写） | 28 → **28** | 15 → **11** | 1.36× |
| exc | 10 万次 `raise` + `except` | 35 → **23** | 35 → **23** | 1.52× |

基础基准（`bench/run.sh`）与高级特性基准（`bench/run_adv.sh`）复测无回退。

### 8.2 各项优化

- **dict（`obj.{h,cpp}`、`jit.cpp`）**
  - `hashInt64`：有符号 32 位范围内的整数直接以自身为哈希（与 CPython 的
    `hash(int) == int` 同口径），500k 顺序键落进连续桶，探测数组与 entries
    都变成顺序访问；越界大整数仍走原 murmur 混合避免低位聚簇。顺序键的随机
    cache miss 是此前 dict 慢于 CPython 的主因。
  - `HashIndex::findOrInsert` 把「查找 + 插入」合并为一次探测；`rehashTo` 用
    `memset(0xFF)` 一次清槽（`fp` 对空槽无意义，只保留 `idx == kEmptyIdx`）。
  - `DictObj::set/get/setStr` 增加整数键快路径：直接 `hashInt64` + `TAG_INT`
    整数值比较，跳过 `hashValue` 标签分派与 `equalValue` 跨类型检查；
    `entries` / `SetObj::items` 扩容改为 4 倍减少大字典搬移次数。
  - JIT 的 `OP_LOAD_INDEX` / `OP_STORE_INDEX` 走直连助手
    `lax_jit_load_index` / `lax_jit_store_index`，`Dict` + 整数下标直接调用
    `DictObj::get/set` 并操作定长栈槽，其余情况回退通用助手。
- **fib / closure / 调用路径（`vm.{h,cpp}`、`obj.h`、`jit.{h,cpp}`、`value.h`）**
  - `FuncObj` 缓存 `jitEntry` / `jitSlots`：递归与闭包内层调用不再每次走
    `JitEngine::resolve` 的 thread_local 缓存查找；`ProgScope` 在目标程序与当前
    程序相同时跳过 TLS 写入；`FramePool` 对 JIT 帧保留 `stack` 的 size 并只把
    槽位重置为空，仅在进入解释器前 `clear()`，省掉每次调用的 `resize`。
  - 抽出 `VM::tryExecJit`，`callFast` 命中已编译函数时直接调用 JIT 入口，
    省掉 `execFrame` 的通用判定与栈重置。
  - JIT 的 `LOAD_CELL/STORE_CELL/LOAD_DEREF/STORE_DEREF` 改为直连助手
    `lax_jit_load_cell/deref` 等，直接读写定长栈槽与 `CellObj::v`，跳过
    `lax_jit_op` 的 switch 与 `SpScope`（closure 热循环每轮读写 cell）。
  - `Value` 拷贝构造/赋值标 `noexcept`，化简值栈 `vector` 操作生成的异常处理路径。
- **foriter（`jit.cpp`、`jit_intrinsics.cpp`）**
  - `lax_jit_for_iter` 增加热路径：`IteratorObj::ListIt`（源为 `List`/`Tuple`）
    与 `RangeIt` 直接读源数组、递增 `it->index`、写 JIT 栈槽，其余迭代器
    （str/dict/set/generator/…）仍走 `opForIter` 通用实现，语义只有一份。
  - `lax_jit_intrinsic` 增加薄入口：`list.append` 且位置参数 ≤ 1、接收者为
    `List` 时直接 `items.push_back` 并清槽返回，省掉特化表的 `SpScope` 与分派
    （列表推导式每轮都调 append）。
- **exc（`vm.cpp`、`compiler.cpp`、`obj.cpp`、`ir.{h,cpp}`）**
  - 新增指令 `OP_EXC_MATCH`：`except` handler 入口的类型匹配从
    `LOAD_GLOBAL isinstance` + `CALL` 改为直接 `isInstanceValue`，省掉每个
    子句的全局查找与内建调用（`CallArgs` 堆分配）。解码/反汇编/编译端同步更新。
  - `OP_CALL` 对内建异常类（`cls->isException && isBuiltinExceptionName`）增加
    直接构造快路径：单参直接取 `StrObj` 内容、多参按 `repr` 拼接，生成
    `ExceptionObj`，省掉 `CallArgs` 与参数搬运；语义与 `callValueImpl` 的
    Class 分支一致。
  - `excTypeMatch` 对 `ExceptionObj` 沿静态父链用 `strcmp` 匹配（`exceptionParentCStr`），
    不再构造 `exceptionChainOf` 的 `vector<string>` 临时堆对象。

### 8.3 验证与复现

```bash
make -j                                     # 构建
make test                                   # 单元 + 功能 + 包机制 + JIT 三模式一致性
bench/run.sh                                # 基础 6 项（含 dict）
bench/run_adv.sh                            # 高级特性 8 项
ROUNDS=5 bench/compare_py.sh                # 与 CPython 的 11 项对照
```

`make test` 全绿（全部功能测试 + 41 个文件的 JIT 三模式逐字节一致，含
`tests/exceptions.x` 对多子句/自定义异常/tuple/裸 except 的覆盖）。

## 9. 五基准继续专项优化（fib / exc / bgraph / cordis / box）

第六轮在前两轮基础上对 `fib` / `exc` / `bgraph` / `cordis` / `box` 做第二轮深挖。
对比方式为**同机交替**跑基线提交 `3e707d6` 的独立二进制与新版二进制（11 轮取最小，
各自扣除约 1ms 启动开销）；机器存在 ±2–3ms 的宿主负载与代码对齐波动，表中数据经
多轮复测稳定复现。

### 9.1 前后对比

| 基准 | 解释器 前 → 后 | 解释器提速 | JIT 前 → 后 | JIT 提速 |
| --- | --- | --- | --- | --- |
| fib | 78 → **58** | 1.34× | 32 → **23** | 1.39× |
| exc | 23 → **17** | 1.35× | 23 → **17** | 1.35× |
| bgraph | 87 → **61** | 1.43× | 78 → **46** | 1.70× |
| cordis | 86 → **65** | 1.32× | 51 → **34** | 1.50× |
| box | 74 → **56** | 1.32× | 42 → **21** | 2.00× |

注：`exc` 含 `try/except`，`excTable` 非空使 `work` 不进入 JIT，因此 JIT 与解释器
时间基本一致；本轮通过解释器 `OP_RAISE` / `OP_EXC_MATCH` / `OP_CALL` 快路径把它从
23ms 降到 17ms。同机交替测得 CPython 3.11 在 `exc` 上净耗时约 19ms、`fib` 约 20ms，
即 `exc` 已超过 CPython（17ms vs 19ms），`fib` JIT 追到 CPython 的约 0.87×（23ms vs 20ms）。

其余基准：全 19 个基准（`bench/*.x`）新版输出与基线逐字节一致；`call`（JIT 102→77ms，
1.32×）、`str`（39→30ms，1.30×）、`proxy`（42→29ms，1.45×）、`refl`（34→26ms，1.31×）、
`smap`（53→47ms，1.13×）、`quote`（37→33ms，1.12×）等同步受益，解释器侧 `arith`
379→211ms、`dict` 124→87ms、`attr` 342→236ms。`arith`/`dict`/`foriter` 的 JIT 时间
与基线持平（纯容器/循环内联代码路径未变），`attr`/`method` 的 JIT 有 ±3ms 的对齐波动
（热路径生成码指令序列与基线一致）。

### 9.2 各项优化

- **box：装箱构造直连 + JIT 拆箱运算重写（`obj.{h,cpp}`、`builtins.cpp`、`vm.{h,cpp}`、`jit.cpp`、`jit_sljit.cpp`）**
  - `Shape` 新增 `valueSlot` 与 `opsMask`（字段名对应的运算符位图），`Shape::shapeAddField`
    增加 256 槽线程局部转移缓存（键 `(base, uid)`，命中免锁直接返回下一 shape 和槽号）。
  - `ClassObj` 缓存 `__init__` 解析结果（`resolveBoxCtor()`，`boxInit` 标记内建装箱类的
    `__init__`），`tryBoxConstruct` 直接建实例并写 `value` 槽，跳过 `CallArgs` 与一次
    native `__init__` 调用；接入解释器 `OP_CALL`、JIT `callNoKwSlow` 与 `callValueImpl`。
  - `unboxValue` 直接走 `boxScalar`/`valueSlot`；`fastClassOpsMask` 免去有效缓存时重复调
    `classOpsMask`；`binaryOpValues` / `compareOpValues` 自动拆箱改为最多 8 层的迭代循环，
    拆出标量后直接进入标量路径而不二次递归查 dunder（自定义 dunder 优先级保持不变）。
  - `lax_jit_binary` / `lax_jit_compare` 自带内联拆箱：按 `boxScalar` / `opsMask` /
    `valueSlot` 取出内层标量后直接算整数加减乘（补码环绕）、double 四则与 `LT/LE/GT/GE`
    比较，结果写回 `*a = move(out)` 并清空 `*b`；不支持的形态交回 `binaryOpValues`。
- **JIT 内联 IC 扩展（`jit.{h,cpp}`、`jit_sljit.cpp`）**
  - 实例原生属性方法 IC：`ctx.emit` / `ctx.get` 这类存放在实例 `slots` 里的原生闭包
    （`self` 为 `None`）原先每轮都要经 C 助手查找并压入；现在 `lax_jit_load_method_ic`
    首次回填 `instFunc`/`instShape`/`instSlot`，生成码 `instL` 分支核对实例类型、`shape`、
    槽下标边界与槽对象指针，命中后内联 release 旧 `recv`、写 `[func, None]` 并 incref `func`。
  - 内建全局 IC：`str` 等内建名在模块全局表查不到时缓存进 `JitGlobalIC::builtinVal`
    （`Value` 成员随 IC 数组析构自动释放），并记下 `pageIdx`/`mask`；生成码核对当前模块
    该页为空或页位图 `present & mask == 0` 才直接内联压入并 incref —— 模块后来定义同名
    全局变量时自动 miss 回退，不会遮蔽新定义。
  - `lax_jit_push_str_const`：JIT 字符串常量直接查/填 `IRProgram::strCache` 并写
    `f->stack[n]`，替代 `auxOp(OP_PUSH_CONST)`（经 `lax_jit_op` switch + `spHint` 往返）。
- **JIT 调用胶水精简与代码体积治理（`vm.{h,cpp}`、`obj.h`、`jit.cpp`、`jit_sljit.cpp`）**
  - 新增线程局部 `CallArgsPool` 与 RAII `PooledCallArgs`：池里借出的是**不同**的
    `CallArgs*` 并保留 `pos`/`kw` capacity，原生函数回调脚本再调原生函数的重入安全，
    常规原生调用零 vector 堆分配。
  - `nkw == 0` 的 `OP_CALL` / `OP_CALL_METHOD` 改调直连 C 助手 `lax_jit_call_pos` /
    `lax_jit_call_method`：原生 `FuncObj` 用池化 `CallArgs` 直接调 `f->native`；用户字节码
    函数先试新的 `VM::callJitEntry`（满足无 cell/无异常表/定参等条件时直接取池化帧、
    绑定参数并调用 `fn->jitEntry`，跳过 `bindArgs`/`callFast`/`tryExecJit` 多层包装），
    未命中再回退 `callFast`。`OP_CALL_METHOD` 且 `self` 非 `None` 时实参在 JIT 栈槽中
    物理相邻，直接以 `st.data() + selfIdx` 连续切片传给被调方。
  - **教训：慎用 `__attribute__((flatten))`**：第一版 `lax_jit_call_pos` 标了 `flatten`
    且把原生/装箱/通用 `callValue` 写在一起，`callValueImpl` 与 `callFast` 被内联进去，
    两个助手分别膨胀到 6.6KB 和 7.4KB（反汇编实测），I-cache 压力显著。随后把原生慢回退、
    通用 `callValue`、装箱、`callFast` 回退拆成 `noinline` 小函数，按模板参数
    `IsMethod` 实例化紧凑核心（`callNoKwCore<false/true>`），体积回落到约 600–800B；
    普通函数调用的原生分支单独放小型 `noinline` 助手，避免 `PooledCallArgs` 栈帧与
    TLS 池守卫污染 `fib` 递归热代码（而方法调用中原生方法占比高，保留内联）。
  - `callJitEntry` 本身也按冷尾拆分：`backtrace()` / `jitHasRaised` / `throw` 全部移到
    `noinline` 的 `callJitEntryColdExit`；热路径只在 `locals.size() != n_locals` 时
    `resize`（`FramePool::put` 改为把 `locals` 槽值清空但保留 size，配合所有取帧点的
    `resize(n_locals)` 使热路径 `resize` 成为空操作）；参数写入因目标槽已全为 `TAG_NONE`
    直接写 tag/payload + 内联 incref，省掉非内联 `Value::operator=` 调用；返回值的
    `jret` 原始字段转移，TLS `callStack`/`g_framePool` 地址只计算一次。反汇编确认热路径
    原先每次调用多达 7 次辅助函数调用（含 3 次 `__tls_init` 守卫调用）降至仅必要项。
  - `callNoKwCore` 借用 `st[funcIdx]` 引用（直到 `finish` 才覆盖该槽）省去每次调用一次
    多余的 `callable` incref/decref；`finishJitCall` 只对 `TAG_OBJ` 槽做 decref 并清 tag。
  - `VM::callValueImpl` 对 `FuncObj::native` 直连 `f->native`，无关键字参数的用户函数先试
    `callJitEntry` 再回退 `callFast`，让 cordis 派发监听器 `h1`/`h2` 这类「原生 → 脚本」
    回调也走极简 JIT 帧入口。
- **解释器主循环与异常路径（`vm.cpp`）**
  - `OP_CALL` / `OP_CALL_METHOD` / `OP_CALL_EXPAND` 去掉每次调用的 `vector<uint32_t> kwIdx`
    堆分配：只记录关键字名字下标在字节码中的起始偏移 `kwIp`，通用分支直接从
    `frame.fn->code` 读 4 字节小端索引；通用 `CallArgs` 改 `PooledCallArgs`，原生 `FuncObj`
    直接调 `f->native(*this, args)`。这对带关键字参数的原生调用（`g.add(inputs=..., ...)`
    在解释器模式下）消除了一次每次必做的堆分配。
  - 新增内联快路径：两槽均为 `TAG_INT` 的 `OP_BINARY_ADD/SUB/MUL` 与 `OP_COMPARE_LT..GE`；
    内建异常 `ExceptionObj` 对异常 `Class` 的 `OP_EXC_MATCH` 直接 `excTypeMatch`；`OP_RAISE`
    在栈顶 try handler 满足无类型过滤且覆盖当前指令时直接回滚值栈、弹 `tryStack`、跳转到
    `e.target`（不经过 `dispatchException`/`propagateExc` 与 `lastBacktrace` 拼接）。
- **cordis（`cordismod.cpp`、`obj.h`）**
  - `InstanceObj` 新增 `std::shared_ptr<void> nativeData` 存放原生侧共享状态，替代原先
    挂在实例属性上的 dummy `FuncObj` marker（`Context` 构造不再多分配一个 `FuncObj` 和
    一次 `setAttr`）；`getCtxState` 优先读 `nativeData`，保留旧 marker 回退兼容。
  - `findService` 与 `dispatch` 叶节点沿父链上溯时，只有真正走向父节点才拷贝 `shared_ptr`，
    原实现每轮循环与每跳都复制 `shared_ptr`（两次原子加减）；`dispatch` 的 `CallArgs`
    改用 `PooledCallArgs` 复用缓冲。
- **buildgraph（`buildgraphmod.cpp`）**
  - `topoSort` 预先把所有节点依赖字符串一次性解析成节点下标 `depIdx`（下标即
    `NodeDef::order`，删掉了冗余的 `indexById` 哈希表及其增删重建），前向星
    `indeg/head/to/nxt` 一次性 `reserve` 边数后按下标构建，最小堆顺序与错误消息保持原样。
  - `NodeDef` 的输入/输出/依赖列表改为缓存 `Value inputsList/outputsList/depsList`：
    入参已是纯字符串 `List` 时直接共享该 `ListObj`（这些字段只读），否则只建一次列表；
    `makeNode` 直接铺共享的 7 字段 `nodeWrapperShape()`、写 `nativeData` 并顺序压入 7 个槽位，
    不再为每个包装节点新建 3 个 `ListObj` 并复制 3 份 vector（基准中 `g.add` 的返回值
    随即丢弃，原来这些列表分配纯属浪费）。

### 9.3 验证与复现

- `make test`：全绿（单元 + 功能 + 包机制 + 41 个文件的 JIT 三模式逐字节一致）。
- `make test-asan`：官方门禁通过（无内存错误/UB，仅有门禁说明中预期的退出残留泄漏）。
- 补充 ASan+UBSan 覆盖（`UBSAN_OPTIONS=halt_on_error=1`、`detect_leaks=0`）：对
  `buildgraph.x`、`cordis.x`、`adv_opt.x`、`exceptions.x`、`jit_semantics.x`、
  `jit_builtins.x`、`advanced_features.x`、`oop_types.x`、`closure_layer.x`、
  `strings_exceptions.x`、`concurrency_api.x`、`peg_parser.x` 以及 5 个专项基准，
  在默认 JIT、`--no-jit`、`--jit-threshold 1`、`--jit-threshold 0` 四种模式下共运行
  68 次，0 失败。

## 10. fib 递归调用专项继续优化（2026-12-24）

目标：在 `09ae816`（`fib` JIT 净约 23.5ms）基础上继续压缩 `fib(27)` 纯递归（约 63.5 万次
调用，无异常表、全部走 JIT）的调用胶水与生成码开销。

### 10.1 前后基准（同机交替对比基线 `09ae816`）

`fib J` 为扣除约 1.3ms 启动开销后的 `fib(27)` 净耗时；`fib30` 为 `/tmp` 放大脚本连续执行
30 次 `fib(27)` 的总 wall 时间（降低毫秒级测量噪声）。

| 指标 | 基线 `09ae816` | 本轮 | 提升 |
| --- | --- | --- | --- |
| `fib(27)` JIT 净耗时（min） | 23.5 ms | **12.8 ms**（原始 wall 25.0→14.1ms） | **1.84×** |
| `fib30` JIT 总耗时 | 683 ms | **353 ms** | **1.93×** |
| `fib(27)` 解释器 `--no-jit` | ~58.4 ms | ~59 ms（±1–2% 布局波动） | 1.0× |
| 与 CPython 对比（`fib(27)` 净 / `fib30`） | 净约 19.5ms，约为 CPython 0.85× | 净约 12.8ms（**快 1.5×**）；`fib30` 353ms vs CPython 586ms（**快 1.66×**） | — |

顺带收益（同一套 JIT 生成码与调用快路径作用于所有可 JIT 函数，全 19 个基准输出在基线、
默认 JIT、`--jit-threshold 1`、`--no-jit` 下逐字节一致）：

- `arith` JIT：41.8 → 17.1ms（**2.44×**）；`call` JIT：78.8 → 43.7ms（**1.80×**）。
- `attr` 1.38×、`method` 1.19×、`cordis` 1.17×、`closure` 1.14×、`dict` 1.12×、`box` 1.10×、
  `foriter` 1.10×，其余 JIT 基准无回退，解释器模式整体持平。

### 10.2 主要实现

- **生成码静态值栈深度跟踪（`jit.cpp` / `jit_sljit.cpp`）**
  - 新增 `computeStackDepths` 在编译期传播每条字节码入口的精确栈深（`depthAt[ip]`），经
    `Assembler::setStackDepth` 下发给后端；`SljitAssembler` 用 `spSlots` 跟踪当前编译期槽深，
    只有调用 C 助手前才由 `ensureSpReg()` 把 `R_SP` 懒同步为 `spSlots*16`。
  - 静态模式下 `pushSlot`/`popSlot` 零机器指令，`topAddr`/`aAddr` 直接单条 `R_STACK + 常量`
    `lea`；`clearSlot` 只写 `tag = TAG_NONE`（`Value` 析构只看 `tag`）。
  - **内联整数算术快路径 `binaryArithFast`**（`ADD/SUB/MUL`）：主代码只读两槽 tag 判
    `TAG_INT`、一次算术指令并只写结果 tag 未变的 payload，不满足条件才跳到 `deferredCold`
    延迟到函数尾部集中发射的冷块（`setIp` + 原完整慢路径）。热路径不再被慢路径块与
    `frame->ip` 写入打断。
  - **融合比较跳转 `compareBranchFused`**：`COMPARE` 紧邻 `JUMP_IF_FALSE`/`JUMP_IF_TRUE`
    时合并为一次内联两整数判 tag + 比较跳转（EQ/NE 直接整数 cmp，大小比较与解释器
    `compareIntOp` 一致转 double 后按 IEEE `fcmp` 条件码比较），结果不再落布尔对象回读再判。
  - `LOAD_GLOBAL`/`STORE_GLOBAL`/`OP_CALL` 去掉每点独立的 `errorExit` 与冗余跳转/重读，统一跳
    `a->errLabel`；`setIp` 从标量二元/比较主路径移入冷助手分支；IC 命中加载去掉 `moveValue`
    已读出的冗余 tag/payload 重读。
- **极简 JIT 调用专用帧池与 `jitSimple` 快路径（`obj.h` / `vm.cpp`）**
  - `FuncObj` 缓存 `jitSimple`（`n_cells==0`、`n_free==0`、无泛型参数/异常表/vararg/kwonly/
    generator，且 `nkw` 参数匹配等静态条件满足）与 `jitLiveStack`（精确峰值栈深，
    `JitEngine::exactMaxStack`）。
  - 专用极简帧池用 **POD 裸指针数组 + 标量计数** 的 `local-exec` TLS（`g_jitFreeFrames` /
    `g_jitFreeCount`）：零常量初始化，无 `__tls_init` 守卫与 TLS 初始化包装函数调用；归还帧
    只扫描 `jitLiveStack` 个栈槽与 `locals` 中的 `TAG_OBJ` 项，非对象槽零写内存，不做通用
    `FramePool::put` 的 6 个 vector 清理。
  - `lax_jit_call_args(vm, frame, argv, packedIdxNpos)`：**单层 `noinline` `noexcept`**
    专用入口（参数打包进第 4 个参数以适配 SLJIT 4 参数上限），静态栈深下由机器码直接算
    `argv` 地址传入（无需物化 `R_SP`），成功时结果直接写回 `argv[-1]` 被调槽并清理实参槽。
    热层整体 `noexcept` + `no_stack_protector`，把 `try/catch`、`RecursionError`、原生
    `FuncObj`/`callFast` 回退与 `backtrace` 全部隔离进独立 `noinline` 冷函数，消除 EH 栈展开
    元数据、canary 与大栈帧溢出。`OP_CALL` 机器码内联完成 `TAG_OBJ` + `jitIntrinsic` 判定后，
    非内建函数直连该入口。
  - `VM::callDepth`/`VM::prog`/`VM::inGoroutine` 等 3 个平凡初始化标量 TLS 用
    `tls_model("local-exec")` 消除 `-fPIC` 默认 general-dynamic 的 GOT 寻址（非平凡构造的
    `VM::callStack` 保持原模型以免扰动解释器巨型 `execute` 布局）。
- **修复：IC 兄弟分支内部标签的编译期栈深恢复**
  - `loadGlobalIC` 的模块命中分支会执行 `pushSlot()`（`spSlots + 1`），随后的内建回退分支
    标签 `bLtL` 和 `loadMethodIC` 的实例属性缓存标签 `instL` 若未重置 `spSlots` 到入口深度，
    内联 `pushSlot`/`topAddr` 会把值写到错误的栈槽（表现为 `len`/`print` 第二次调用时栈顶残留
    `None` 报 `'NoneType' 不可调用`）。修复为入口保存 `entryD`，在两个兄弟分支标签 `bind` 后
    立即 `setStackDepth(entryD)`；并在 `tests/jit_semantics.x` 加入多轮内建全局 IC 调用与
    双形态方法 IC 交替回归用例（纳入 JIT 三模式逐字节一致性门禁）。

### 10.3 验证

- `make test`：全绿（单元测试 + 48 个功能测试 + 包机制/ffi/回溯/反汇编位置表 + 41 个文件的
  默认 JIT / `--jit-threshold 1` / `--no-jit` 三模式输出逐字节一致）。
- 独立 ASan+UBSan（`address,undefined`，`-O1`）构建下对 9 个测试脚本与 5 个基准在
  默认 JIT / `--no-jit` / `--jit-threshold 1` / `--jit-threshold 0` 下运行：默认 JIT 模式全部
  通过且无 ASan/UBSan 报告（`fixes.x --no-jit` 纯解释器深递归在 ASan 单帧放大下触发既有栈上限
  溢出，与本改动无关，`make test-asan` 默认 JIT 门禁项全通过）。

## 11. exc / strcat / closure 专项继续优化（2026-12-24）

目标：第二轮与 CPython 对比中落后或持平的三项——`exc`（当时为 CPython 3.12 的 0.65×）、
`strcat`（0.85×）、`closure`（0.97×）。根因分别是：含异常表的函数整体被 `tryExecJit` 拒之
JIT 门外、每次抛错走 C++ 异常/解释器分发；`str(i)` 内建转换走通用 intrinsic 与 `std::to_string`
（底层 `vsnprintf`/locale）；闭包内层函数因 `n_free > 0` 不满足 `jitSimple` 而每次调用走
`callJitFallbackGuarded → vm->callFast`（`locals.resize` + `frame.derefs` vector 深拷贝），
且 `LOAD_DEREF`/`STORE_DEREF` 每次调用 C 助手。对比基线为提交 `9c10334` 的独立 worktree 二进制。

### 11.1 前后基准与 CPython 3.12 三方对比

同机随机交替 31 轮取中位数、扣除各自启动中位数（xen 1.32ms，CPython 3.12 8.24ms）后的净耗时：

| 基准 | 基线 `9c10334` 净 | 本轮净 | 较基线提速 | CPython 3.12 净 | 本轮 / CPython 速度比 |
| --- | --- | --- | --- | --- | --- |
| `exc` | 18.84 ms | **6.88 ms** | **2.74×** | 12.42 ms | **1.81×**（原 0.65×） |
| `strcat` | 24.31 ms | **17.44 ms** | **1.39×** | 22.16 ms | **1.27×**（原 0.85×） |
| `closure` | 9.11 ms | **5.07 ms** | **1.80×** | 9.56 ms | **1.88×**（原 0.97×） |

连带收益与回退控制：

- `str` 同样受益于 `str(x)` 整数快路径：净耗时约 1.24×（原始 wall 中位 30.07→24.41ms），对
  CPython 3.12 净速度比达 1.57×。
- 极简调用热路径完全隔离（见 11.2），非目标基准全部在 ±2% 噪声内：中位净耗时比值
  `arith` 0.98×（原始 min 15.69 vs 15.70ms 持平）、`call` 1.00×、`dict` 1.00×、`method` 0.99×、
  `foriter` 1.01×、`fib` 0.98×（min 比值 1.03 内）。
- **11 个纯 Python 兼容且输出逐字节一致的基准，扣除启动净耗时对 CPython 3.12 取得 11/11 全胜**
  （上一轮为 8 胜 1 平 2 负），净耗时几何平均由约 1.68× 提升至 **2.06×**（计入启动更是全胜且更高）。
  19 个 `bench/*.x` 输出在基线、默认 JIT、`--jit-threshold 1`、`--no-jit` 下全部逐字节一致。

#### 复现环境差异（引用 2.06× 时请连同此段一起看）

**2.06× 是特定环境、特定计时口径下的实测值，不是跨平台固定结论。** 不同机器复现出
不同倍数属正常现象，引用时建议同时给出下列条件：

| 条件 | §11（2.06×） | §6（1.56×） |
| --- | --- | --- |
| CPU | AMD EPYC 9K65（虚拟化，受宿主负载与频率影响） | 同机 |
| 编译器 / 构建 | g++ 13.3.0 `-O2`，x-lang 本轮优化提交 | g++ 13.3.0 `-O2`，x-lang 1.0.0 |
| 对照解释器 | CPython 3.12（自适应特化解释器） | CPython 3.11.1 |
| 轮次与统计量 | 同机随机交替 **31 轮取中位数** | 交替 **5 轮取最小** |
| 启动扣除 | xen 1.32ms / CPython 3.12 8.24ms | xen 约 2ms / CPython 约 47ms |
| 口径 | 11 项纯 Python 兼容基准净耗时几何平均 | 同 11 项净耗时几何平均 |

因此 §6 与 §11 的 1.56× / 2.06× 差异来自**对照的 CPython 版本、轮次统计量与优化轮次**
不同，不可混引；跨机对比时也不应把本机绝对毫秒数直接与表中数字相减。

影响复现结果的环境因素：CPU 架构（x86-64 / aarch64 / 32 位）、glibc 与 Android bionic、
容器 cgroup CPU 配额、电源策略/降频、后台邻居负载，以及 CPython 次版本（3.11 / 3.12 的
自适应特化解释器对 `fib`、`method`、`foriter` 等 C 实现较强的项目提速明显，这些项在
较弱的平台上可能从领先变为持平）。相对比值比绝对耗时更可比，但只在**同机、同轮次**下成立。

复现命令：`make && ROUNDS=31 bench/compare_py.sh`（同一份 `.x` 源码交替喂给 xen JIT /
解释器与 CPython，逐字节校验输出后再扣启动）。取决于本机 CPython 版本，结果更接近 §11
或 §6；请以同机同脚本三方对照的相对比值为准。

### 11.2 主要实现

- **JIT 异常表函数入 JIT 与运行期零 PUSH_TRY/POP_TRY 的静态分发（`jit.cpp` / `jit_sljit.cpp` / `jit.h`）**
  - `jitSupports` 放行 `OP_PUSH_TRY/OP_POP_TRY/OP_RAISE/OP_RERAISE/OP_EXC_MATCH`，`tryExecJit`
    不再拒绝含 `excTable` 的函数。`PUSH_TRY`/`POP_TRY` 编译为空操作、不触碰 `frame->tryStack`
    （池帧 `tryStack` 恒空）；活动 handler 在编译期按字节码区间 `[e.start, e.end)` 静态求候选：
    `(e.start DESC, index DESC)` 排序并在首个裸 `except:`（`typeIdx == UINT32_MAX`）处截断外层。
  - `computeMaxStack`/`computeStackDepths` 额外把 `depth[e.start] + 1` 作为异常边种子传播到
    `e.target`，`OP_RAISE/OP_RERAISE` 视为无 fall-through 终结指令；`ipLabel` 纳入全部 handler
    目标。handler 入口栈基址 `base = depth[e.start]`，异常值放在 `stack[base]`、入口栈深 `base+1`。
  - **两类本帧异常路径共用 `excHelperJump` 冷块机器码**：
    - `OP_RAISE`/`OP_RERAISE`：调 `lax_jit_raise_val`（`RAISE` 直接 `std::move` 移出栈顶并归一化
      非实例/异常类；`RERAISE` 读 `frame->curExc`）。命中候选后由 `jitCommitHandler` 释放
      `stack[base .. curD)` 槽引用、写入 `curExc` 与 `stack[base]` 并跳 handler 标签；未命中
      保留原错误状态跳**全局 `errLabel`** 退出本帧（不跳本 ip 的捕获冷块以免死循环）。
    - try 保护区内普通助手抛错：`translate` 循环顶部按当前 ip 的活动 handler 生成专属 `curErrL`
      （不在 try 内则为全局 `errLabel`），所有内部助手错误跳转（含 `binaryArithFast`/
      `compareBranchFused` 延迟冷块 lambda 捕获恢复的 `savedErrL`）改跳 `curErrL`。冷块调
      `lax_jit_catch_err` 读 `g_jitRaised`/`g_jitError` 尝试本帧类型匹配；命中才清错误槽、清
      `VM::lastBacktrace` 并跳对应 handler，未命中保持错误原状跳 `errLabel`，向外抛出的异常
      类型与文本逐字节不变。
  - **内联 `str + str` 拼接**：`binaryArithFast` 的 `OP_BINARY_ADD` 冷块先调 `lax_jit_concat_str`
    （一次性 `reserve` + 两段 `append` 新 `StrObj`，移交引用并释放旧右操作数），非字符串返回
    慢路径继续原 `binaryDispatch`。
  - **内建异常类构造直连**：`ClassObj` 缓存 `builtinExc` 标记，`lax_jit_call_args` 非 `Func`
    尾部识别后经 `callBuiltinExcGuarded` 直接构造实例并写回被调槽，绕过通用类实例化与参数展平。
- **闭包内联 deref 与独立扩展池化帧入口 `callJitExtended`（`vm.cpp` / `vm.h` / `jit_sljit.cpp`）**
  - `Frame` 新增裸指针 `extDerefs`：`LOAD_DEREF`/`STORE_DEREF` 在 64 位静态栈深下直接内联经
    `frame->extDerefs[idx]` 读写 `CellObj::v`——读时内联 incref，写时把栈顶所有权直接搬进
    `cell->v`（零 incref、栈槽 tag 置 `TAG_NONE`）再内联释放旧值；非 Cell 类型回退直连助手
    （助手同样优先读 `extDerefs`）。`tryExecJit` 把 `extDerefs` 指向栈上 `frame.derefs.data()`
    并在 `jf` 返回后立即复位；`callJitExtended` 直接指向 `FuncObj::cells.data()` 免 vector 拷贝。
  - **极简热路径与扩展路径隔离**：`jitSimple`、`jitPoolPut`、`lax_jit_call_args` 的 `jitSimple`
    分支保持逐字节原样。新增 `FuncObj::jitExt`（`n_cells==0`、无 vararg/kwargs/kwonly/generator/
    type_params，允许 `n_free` 与 `excTable`），闭包/异常函数的池化调用走独立 `noinline`
    `callJitExtended`（复用 TLS 极简帧池，归还时经 `jitPoolPutExt` 额外清 `extDerefs` 与 `curExc`）。
    这样 `fib`/`call` 的极简热层指令布局不被闭包/异常分支拉长，避免了首轮集成时的 ~6.5% 回退。
- **`str(i)` 内建快路径（`jit_intrinsics.cpp` / `jit_sljit.cpp`）**
  - `callInsn` 静态 `OP_CALL` 的内建 intrinsic 分支改调 `lax_jit_call_intr`（参数打包，无需
    物化 `R_SP`），直接写回被调槽。`JI_CLASS_STR` 且 `npos<=1` 时整数用栈上 `char buf[24]` +
    `std::to_chars` 格式化（无 locale/`vsnprintf` 开销），已是 Str 直接 `Value::acquire`，
    其它类型回退原 `lax_jit_intrinsic`。
- **修复：本帧就地捕获异常后残留陈旧回溯**
  - 子 JIT 帧 `r != 0` 退出时 `tryExecJit` 暂存了 `lastBacktrace`；若异常随后被外层 JIT 帧的
    handler 就地捕获，旧 `lastBacktrace` 不清会导致后续真正未捕获异常被 `lastBacktrace.empty()`
    误判为已带回溯而打印旧位置。在 `lax_jit_catch_err` 与 `lax_jit_raise_val` 本帧匹配成功处
    统一 `VM::lastBacktrace.clear()`。修复后 `finally`/嵌套重抛/未捕获异常（含回溯行号、源码
    片段与 `^` 列对齐）三模式输出逐字节一致。

### 11.3 验证

- `tests/jit_semantics.x` 新增约 220 行永久回归断言：多分支 except 优先级、无匹配 `RERAISE`
  外层传播、`else`/`finally`/循环 `break`/`continue`、8 类本帧助手抛错捕获、属性/`__bool__`/
  比较错误捕获、裸 raise 与非异常值 raise、异常类被参数遮蔽、双闭包共享可变 cell、非整数 cell
  对象与字符串拼接、关键字/默认参数及闭包内嵌异常表。默认 / `--jit-threshold 1` / `--no-jit`
  三模式逐字节一致。
- `make test` 全绿（单元测试 + 42 个功能测试 + 包机制/ffi/回溯/位置表 + 38 个文件 JIT 三模式
  逐字节一致）。
- 独立 ASan+UBSan（`address,undefined`，`-O1 -g -fno-omit-frame-pointer`）构建下对 10 个测试与
  压力脚本（异常/字符串异常/闭包层/类型别名闭包/回归/并发/动态代理/修复/8 组异常闭包综合压力）
  在默认 JIT、`--jit-threshold 1`、`--no-jit` 三模式共 30 次运行全部 0 ASan/UBSan 报告
  （仅 `fixes.x --no-jit` 纯解释器深递归触发与 §10.3 相同的既有 ASan 栈放大溢出）。
