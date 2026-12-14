# 并发实现

对应源码：`compiler.cpp`（代码生成）、`vm.cpp`（运行时）、`obj.h/.cpp`（通道对象）。

x-lang 的并发由五个特性组成：`go`、`chan`、`select`、`await`、`defer`，另有同步原语 `Lock`。它们共享一套指令扩展，但实现机制各不相同。

**线程安全基线**（改造后，经 TSAN 验证无 data race）：
- `Obj::refcount` 为 `std::atomic<uint32_t>`；`incref/decref` 默认走非原子快路径，第一个
  `go` 创建线程前把 `g_sharedRefs` 置位，此后统一切到 `fetch_add/fetch_sub` 原子路径，且永不回退；
- `ModuleObj::attrs` 由 `std::mutex` 保护，全局读写走 `getGlobal/setGlobal`；
- `VM::callStack` 与 `VM::inGoroutine` 均为 `thread_local`；
- `JitEngine` 状态由互斥锁保护，goroutine 内禁用 JIT。

## 1. `go` — goroutine

### 1.1 编译

`go f(args)` 编译为：求值 callable 与参数 → `OP_GO`，操作数 `u8 isMethod, u16 npos, u16 nkw, nkw*u32 kw_name_idx`。栈布局 `[func, self?, pos..., kw...]`，与普通调用一致。

### 1.2 运行时

`go` 现在是**结构化并发**：`OP_GO` 压入一个可 `join()` 的 `TaskObj` 句柄。语句形式 `go f()` 会丢弃该句柄（任务仍后台运行），表达式形式 `t = go f()` 保留句柄。

`VM::execute()` 的 `OP_GO` 分支：

```cpp
auto state = std::make_shared<TaskState>();   // 共享状态：mutex/cv/done/result/error/exc
auto* task = new TaskObj(state);
task->thread = std::thread([this, callable, args, state]() mutable {
    inGoroutine = true;                       // thread_local：子线程禁用 JIT
    Value result; std::string error; Value raised;
    try { result = callValue(callable, args); }
    catch (RaisedException& e) { raised = e.exc; error = e.text; }  // 保留异常对象
    catch (XError& e) { error = e.what(); }
    catch (std::exception& e) { error = e.what(); }
    { std::lock_guard<std::mutex> lk(state->mu);
      state->result = std::move(result); state->error = std::move(error);
      state->exc = std::move(raised); state->done = true; }
    state->cv.notify_all();
});
push(Value(task));                            // 句柄压栈供表达式使用
```

- `TaskObj::join()` 等待 `done` 并返回结果；若子线程有错误，在**调用线程重新抛出**——
  x-lang 异常按**原类型**重抛（`RaisedException`，调用方可用同样的 `except` 捕获），
  其余错误抛 `RuntimeError`；
- `TaskObj::done()` 查询完成状态；
- `TaskObj::join()` 内部用 RAII 保证 `std::thread::join()`（只等 cv 不 join 会让
  线程句柄与栈滞留，TSAN 报 thread leak，任务数量大时耗光地址空间）；
- `callStack`、`inGoroutine`、`prog` 均为 `thread_local`，每个 goroutine 有独立
  回溯栈与 JIT 标志；待传播异常槽（`VM::pendingExc`）同理，见
  [VM 实现](VM.md) §8.1。

## 2. `chan` — 通道

### 2.1 对象

`ChanObj` 持有：

- 缓冲队列（容量由 `make(chan T, cap)` 指定，默认 0）；
- 互斥量与条件变量，支持阻塞与超时；
- 方法：`send`、`recv`、`try_send`、`try_recv`、`close`、`__len__`、`__iter__`。

### 2.2 创建

`make(chan T, cap)` 由 `builtins.cpp` 注册：检查第一个参数为以 `"chan"` 开头的字符串，取第二个整数参数为容量，构造 `ChanObj(cap)`。

### 2.3 指令

| 指令 | 行为 |
|------|------|
| `OP_CHAN_SEND` | 弹出 value 与 channel，调用 `ChanObj::send()`（阻塞） |
| `OP_CHAN_RECV` | 弹出 channel，调用 `recv()`；通道关闭且空时压 `None` |
| `OP_CHAN_TRY_RECV` | 非阻塞：成功压 `[value, true]`，失败压 `[None, false]` |
| `OP_CHAN_TRY_SEND` | 非阻塞：压入 `bool` 表示成功与否 |

## 3. `select` — 多路选择

`select` 编译为对多个通道的**非阻塞尝试序列**：

- 每个 `case ch <- v:` → `OP_CHAN_TRY_SEND` + 成功跳转；
- 每个 `case v <- ch:` → `OP_CHAN_TRY_RECV` + 成功跳转；
- 全部失败 → 有 `default` 则立即执行；否则**事件驱动等待**：循环体开头先读一次
  进程级「通道代数」（`__chan_seq()`），尝试完所有 case 仍无就绪时调
  `__chan_wait(snap)` 阻塞到代数变化（任何通道的收发/关闭都会推进代数并唤醒）。
  采样在尝试之前，因此不会丢失"变化发生在尝试之后、等待之前"的唤醒。
  早期实现是 `sleep(1ms)` 轮询：等待期间空转 CPU，且有最高 1ms 的响应延迟。

它不使用操作系统级的 `select()` 调用，而是基于通道的非阻塞原语 + 通道活动通知。

无缓冲通道（`make(chan T)`）的语义是「在途槽容量为 1，发送方等到对端取走才返回」：
发送方仍然是同步的（值没被取走就不返回），而接收方（含 `select` 的非阻塞尝试）
只需看槽里有没有值。早先要求"先有接收者在等待"才允许入队，导致
`select` 与阻塞发送方互相等待（select 只做非阻塞尝试，不会登记为等待者）。

## 4. `await` — 协程

### 4.1 编译

`await expr` 编译为：生成 `expr` 的值 → `OP_AWAIT`。

### 4.2 运行时

`OP_AWAIT` 分支：

```cpp
Value v = pop();
if (v.isObj() && v.u.obj->type == ObjType::Generator) {
    auto* g = v.as<GeneratorObj>();
    Value last;
    try {
        while (true) last = generatorNext(g);   // 驱动到完成
    } catch (StopIterationSignal&) { /* 正常耗尽 */ }
    // 只接住 StopIterationSignal：生成器体内真正的运行时
    // 错误必须照常向上抛（catch(XError&) 会吞掉它）
    push(last);
} else {
    push(v);                                     // 非生成器直接返回
}
```

- 被 `await` 的值若是生成器，被驱动到完成，取最后一个 `yield` 值作为结果；
- 非生成器值原样返回；
- `async def` 本质上是生成器函数（含 `await` 的函数被标记为生成器以支持挂起），`await` 负责驱动其执行；
- 生成器体内 raise 时 `generatorNext` 把生成器标记为 `done` 并转回
  `RaisedException`（它是 C++ 助手边界，必须抛），由本分支的外层 `catch`
  接着找 handler。

### 4.3 生成器挂起

`OP_YIELD` 在 `frame.gen` 非空时，把当前帧的 `locals/cells/derefs/stack/ip/module` 保存到 `GeneratorObj`；`generatorNext()` 恢复这些状态继续执行。`await` 复用此机制。

## 5. `defer` — 延迟执行

### 5.1 编译

`defer f(args)` 与 `go` 类似，编译为 `OP_DEFER`（共用 `isMethod/npos/nkw` 操作数格式）。

### 5.2 运行时

- `OP_DEFER` 分支：把 `(callable, args)` 压入当前帧的 `defers` 向量；
- `OP_RETURN` 分支：**逆序（LIFO）**遍历 `frame.defers`，逐个 `callValue()`；单个 defer 抛错只打印到 stderr，不影响返回值；执行后清空 `defers`。

```cpp
for (auto it = frame.defers.rbegin(); it != frame.defers.rend(); ++it) {
    try { callValue(it->first, it->second); }
    catch (XError& e) { fprintf(stderr, "defer 执行错误: %s\n", e.what()); }
}
frame.defers.clear();
```

## 6. `Lock` — 同步原语

`Lock()` 创建基于 `std::recursive_mutex` 的锁对象，方法：`acquire()`、`release()`、`try_acquire()`。用户用它保护 goroutine 间的共享可变状态：

```python
class Counter:
    def __init__(self):
        self.n = 0
        self.lock = Lock()
    def bump(self, k):
        for i in range(k):
            self.lock.acquire()
            self.n = self.n + 1
            self.lock.release()
```

## 7. 线程安全

| 机制 | 说明 |
|------|------|
| `thread_local callStack` | 每个线程独立回溯栈，避免并发执行时帧指针串扰 |
| `thread_local inGoroutine` | 子线程独立标志，禁用 JIT；避免普通成员跨线程读写竞态 |
| `std::atomic refcount` | 引用计数字段为原子类型；单线程走非原子快路径，`go` 置位 `g_sharedRefs` 后切到 `fetch_add/fetch_sub(acq_rel)` 原子路径 |
| `ModuleObj::mu` | 全局命名空间 `attrs` 加锁，`getGlobal/setGlobal` 线程安全 |
| `JitEngine::mu` | JIT 引擎 `counts/cache/disabled/regions` 加锁 |
| `modMutex` | 模块加载/创建加锁，避免重复创建 |
| `ChanObj` 内部锁 | 通道队列用互斥量 + 条件变量保护，支持多生产者/消费者 |
| `TaskState` 锁 | 任务完成状态与结果由互斥量 + 条件变量保护 |

以上机制经 TSAN（`make test-san`）验证：`tests/regression.x` 中的多 goroutine + Lock 场景无 data race。

## 8. 与解释器的集成

所有并发指令都直接嵌入 `VM::execute()` 的主 `switch`，与其他指令共用求值栈与帧结构。`go` 创建新线程但复用 `callValue()`，因此 goroutine 可以调用任意函数（包括用户函数、内建函数、类构造）。

## 9. 限制

- `go` 的返回值为 Task 句柄，可通过 `join()` 取回结果；不 join 则任务在后台运行（句柄丢弃时线程 detach）；
- `await` 是"驱动到完成"的协程，不是可挂起的多任务调度；
- `select` 就绪顺序按 case 书写顺序线性尝试，公平性不作保证（与 Go 的随机选择不同）；
- 用户级共享可变对象需通过 `Lock` 显式同步——VM 保证自身数据结构线程安全，但不替用户同步语言级对象属性。
