# 可靠性改造记录

本文档记录一次针对并发安全、类型系统语义、JIT 正确性与测试覆盖的系统性改造。**外部 API 的变更见 [API 文档](../api/README.md)**；这里只描述内部改动的动机与做法。

## 1. 背景与目标

改造前经 TSAN 实测发现多个真实数据竞争，JIT 与解释器在若干语义上不一致，测试覆盖零散。目标：

1. 消除 VM 内部数据竞争；
2. 在动态语言定位下完善运行时类型语义；
3. 修复 JIT 正确性问题并提升覆盖率；
4. 建立可重复运行的测试体系。

## 2. 并发安全

| 问题 | 修复 |
|------|------|
| `Obj::refcount` 为非原子 `uint32_t`，goroutine 共享对象时 TSAN 报竞态 | 改为 `std::atomic<uint32_t>`；单线程仍走非原子快路径（与 CPython 同成本），`go` 创建线程前置位 `g_sharedRefs`，此后 `incref/decref` 统一走 `fetch_add/fetch_sub(acq_rel)` 原子路径且不回退 |
| `VM::inGoroutine` 为普通成员，跨线程读写本身即竞态，且子线程会误读主线程值而错误启用 JIT | 改为 `static thread_local bool`，子线程入口置 `true` |
| `JitEngine` 的 `counts/cache/disabled/regions` 无锁，TSAN 报哈希桶竞态 | 加 `std::mutex mu`，`lookup/recordCall/allocExec/析构` 全部加锁；编译在锁外执行 |
| `ModuleObj::attrs` 全局读写无锁，goroutine 导入/赋值与主线程 rehash 竞态 | 加 `mu` 与 `getGlobal/setGlobal` 线程安全方法 |
| `go` 只能 fire-and-forget，异常仅打印，无法取回结果 | 引入 `TaskState` + `TaskObj`，`go` 返回可 `join()` 的句柄，子线程异常在 `join()` 处重抛 |
| 用户共享可变对象无同步手段 | 新增 `Lock()` 内建类型（`std::recursive_mutex`），`acquire/release/try_acquire` |

验证：`make test-san`（TSAN 构建）下运行 `tests/regression.x`（含多 goroutine + Lock 计数）无任何 data race。

## 3. 类型系统（动态语言定位）

明确 x-lang 是动态语言，类型系统不做静态推导，而是强化运行时语义：

- **concept 名字解析**：改造前 `isinstance(x, Concept)` 报 `NameError`——concept 只进 `conceptMethods` 字符串表，没有运行时值。现在 `VM::run` 为每个 concept 创建 `isConcept` 的 `ClassObj` 并注册为全局变量，`isinstance` 据此做方法集检查。
- **泛型约束校验**：改造前 `def f<T: C>(x: T)` 的约束纯粹是元数据，任何实参都能传入。现在 `callFunction` 入口解析 `type_params` 中的 `T:C` 与参数注解，对实参执行 `typeCheckDesc` 检查。内置标量/容器类型宽松通过（动态语言惯例），自定义类型须满足方法集。
- **联合类型**：`typeCheckDesc` 已支持 `A | B` 任一满足、`A & B` 全部满足、`T?` 可选、字面量类型。

## 4. JIT 正确性

JIT 产生错误结果比不 JIT 更糟。实测发现并修复三个严重 bug：

| Bug | 现象 | 修复 |
|-----|------|------|
| None 常量用 `pushConstInt(0)` | `return None` 在 JIT 下变成整数 0，`is None` 为 False | 新增 `Assembler::pushConstNone()`，四平台生成 tag=NONE 的 Value |
| MOD/DIV/FLOORDIV/位运算走内联快路径 | `29 % 7` 返回 29（左操作数），因 `binaryIntOp` 只实现 ADD/SUB/MUL | `binaryDispatch` 对非 `inlineArith` 运算强制走 helper |
| 一元负号/取反读错 tag 偏移 | `-x` 报"不支持一元 -"，因从 `sp-8`(payload) 读 tag 而非 `sp-16` | 修正 tag 偏移与 helper 参数指针 |
| 属性 IC 读快路径先释放旧值再 incref 新值 | 链式临时实例 `g.get("x").outputs[0]`、`Builder().map_node(...)` 偶发 SIGSEGV（旧对象释放后新字段值悬垂） | `loadAttrIC` 重排为「拷新值 → incref 新值 → release 旧对象」；`g_sharedRefs` 非零时快路径退慢路径，并加入 `buildgraph.x` 热循环回归 |

其他：热点阈值 20 → 8（真实程序更快受益）；引擎加锁；降低阈值后纯算术热点实测约 20% 加速。

## 5. 编译器/词法健壮性

- **Lexer 悬垂引用**：`Lexer` 原持有 `const std::string& src`，调用方传入临时串（字面量/嵌入 API）时产生悬垂引用，解析出乱码符号。改为持有 `std::string` 副本。
- **推导式栈污染**：`print([x for x in ...])` 报错"'iterator' 不可调用"——推导式每轮 `LOAD_LOCAL` 重复压入迭代器副本，而 `OP_FOR_ITER` 保留迭代器，导致栈上迭代器累积污染外层 CALL 的栈布局。改为迭代器直接留在栈上（与普通 for 一致），不再每轮重复加载。

## 6. 测试体系

| 入口 | 内容 |
|------|------|
| `make test` | 单元测试 + 全部 .x 功能测试 + JIT 三模式一致性比对 |
| `make test-unit` | 仅 C++ 单元测试（词法/解析/编译器/IR/运行时） |
| `make test-asan` | ASAN + UBSan 构建下运行回归测试，检测内存错误与 UB |
| `make test-san` | TSAN 构建下运行回归测试，检测数据竞争 |
| `tests/unit_tests.cpp` | 无外部依赖的单元测试 |
| `tests/regression.x` | 覆盖并发/类型/JIT 修复的回归脚本 |
| `tests/fixes.x` | 历轮修复（属性 IC、字典索引、全局表、推导式作用域…）的回归 |
| 愿望清单测试集 | `closure_layer.x`（收口层）、`syntax_wishes.x`（语法层）、`pkgmodel/main.x`（包模型）、`peg_parser.x`、`quote_codegen.x`、`dynamic_proxy.x`、`spi_loader.x`、`cordis.x`、`buildgraph.x`、`sourcemap.x`，均在功能与 JIT 一致性两侧回归 |

JIT 一致性测试会对同一脚本在**强制 JIT（`--jit-threshold 1`）/ 默认 / 禁用**
三种模式下运行并逐字节比对输出，防止语义漂移。

性能基准与 CPython 对照见 [性能记录](../PERF.md)，含 11 项 `bench/*.x` 与
`bench/compare_py.sh` 驱动。
