# 标准库实现（满血版）

对应源码：`src/stdlib.cpp`、`src/builtins.cpp`、`third_party/nlohmann/json.hpp`、`third_party/xhash/xhash.h`。对外接口见 [标准库 API](../api/STDLIB.md)。

## 1. 设计动机

初版标准库是"能跑就行"的简化实现：手写 JSON 解析（转义不全、无缩进）、math 仅 14 个函数、os 仅 4 个函数、无 hashlib/base64/uuid 等常见模块。本轮按"满血版"目标重构：**复用成熟单文件 C++ 库 + C++17 标准库快速包装**，把标准库扩展到 23 个满血模块（与内核模块 `sys`/`argparse`/`ast`/`tokenize`/`re` 及 `sql`/`registry` 合计 30 个可导入模块），同时保持 JIT 无关、四平台可编译、JIT/解释器语义一致。

## 2. 单文件库选型

| 库 | 形式 | 许可证 | 用途 |
|----|------|--------|------|
| nlohmann/json v3.11.3 | 单头文件 `json.hpp`（919KB） | MIT | `json.dumps/loads/load/dump`，完整转义、缩进、ensure_ascii |
| xhash.h（自写） | 单头文件 | MIT | `hashlib`/`base64`/`binascii`：MD5/SHA1/SHA256/SHA512/CRC32/Base64/URL |
| C++17 标准库 | — | — | `math`/`random`/`time`/`struct` 等 20 个模块 |

**为何自写 xhash 而非引入第三方 SHA 库**：32 位目标（arm32/x86-32）兼容性要求高，自写纯整数实现（无 `__int128`、无平台汇编）最稳。K 常量由 Python `decimal`（90 位精度）生成并用标准测试向量校验：

```
md5("abc")    = 900150983cd24fb0d6963f7d28e17f72
sha1("abc")   = a9993e364706816aba3e25717850c26c9cd0d89d
sha256("abc") = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
sha512("abc") = ddaf35a193617abacc...54ca49f
```

xhash 为 header-only：静态 K 表以 `const T Cls::K[]` 类外定义，避免多编译单元重复符号；C++11 起兼容。

## 3. 模块接入机制

`createBuiltinModule(vm, name)`（builtins.cpp）开头调用扩展钩子：

```cpp
ModuleObj* createExtendedModule(VM& vm, const std::string& name);
ModuleObj* createBuiltinModule(VM& vm, const std::string& name) {
    if (ModuleObj* ext = createExtendedModule(vm, name)) return ext;  // 优先
    ...  // 原有 sys/re/argparse/ast/tokenize
}
```

`createExtendedModule`（stdlib.cpp）按名字分派到 23 个 `modXxx(vm)` 创建函数，每个函数用 `vm.registerBuiltinInModule(m, name, fn)` 注册 native 函数。`VM::builtinModule` 负责惰性创建与缓存（引用计数 + 模块表）。

编译器侧 `isBuiltinModuleName` 维护内置模块名清单，`import urllib.parse` 走 `IRMOD_BUILTIN`；`urllib.parse` 绑定名为 `urllib`，故 `modUrllib` 返回的模块暴露 `.parse` 子模块属性。

## 4. "类"式对象的实现（不改动对象模型）

标准库里有若干"看起来像类"的东西：`hashlib.sha256(...)` 的哈希对象、`pathlib.Path(...)` 的路径对象、`collections.Counter/deque`。**没有新增 ObjType**，而是复用 `InstanceObj`：

```cpp
auto* inst = new InstanceObj();
inst->cls = <进程级 ClassObj 单例>;        // 仅用于 type() 显示，避免循环引用
auto state = std::make_shared<...>();      // 状态放闭包
auto* fn = new FuncObj();
fn->native = [state](VM&, CallArgs& a) -> Value { /* 用 state */ };
inst->attrs["method"] = Value(fn);
```

关键点：
1. **状态捕获而非 self 注入**：方法 lambda 捕获 `shared_ptr` 状态，调用时 `loadAttr` 从 `inst->attrs` 找到 FuncObj 直接返回，`callValue` 对 native 函数不注入 self —— 与 VM 现有约定一致，避免 self 参数歧义。
2. **属性 vs 方法**：Python 风格属性（`dt.year`、`p.name`、`td.days`）直接存 `Value` 到 `inst->attrs`；方法存 `FuncObj`。
3. **引用计数安全**：`inst->cls` 是裸指针（进程级单例，不参与引用计数），避免 `实例 ↔ 类` 循环引用导致的内存泄漏。
4. **JIT 无关**：这些对象只在 native 函数内部创建与访问，不进入字节码/JIT 路径。

> 已知限制：VM 的 `str(instance)` 不回调 `__str__`（见 `strValue` 中注释），故路径对象提供 `__str__()` 方法供显式调用。

## 5. 各模块实现要点

### json（nlohmann/json）
- `Value → ojson`：`valueToJson` 递归转换，None/Bool/Int/Float/Str/List/Tuple/Set/Dict，`ordered_json` 保序输出，`depth>128` 截断防栈溢出。
- `json → Value`：`jsonToValue` 按 JSON 类型构造对应运行时 Value。
- `dumps` 支持 `indent`（int 或 str）、`ensure_ascii`（默认 `true`，与 Python 一致）；`ensure_ascii=true` 时非 ASCII 转 `\uXXXX`。
- `dump/load` 接受 `FileObj`（读写 `FILE*`）或字符串，便于文件与命令行两种用法。

### hashlib / base64 / binascii（xhash.h）
- `hashlib.sha256(data)` 返回增量哈希对象；`update/hexdigest/digest/copy` 由闭包捕获 `shared_ptr<string>` 状态。
- `digest()` 返回二进制字符串（hex 解码后的字节）。
- base64 支持标准与 URL-safe 变体；`binascii.crc32` 用静态表。

### math / random / time / os
- `math` 提供 40+ 函数与 5 常量；`factorial` 用 long double 累乘避免 int 溢出；`gcd/lcm` 用 `std::gcd`。
- `random` 用单个 `mt19937`，`sample` 走 shuffle + resize，`getrandbits(k)` 拼接两次 `rng()` 得 64 位再掩码。
- `time.strftime/localtime/gmtime` 用 `<ctime>`；`perf_counter/monotonic` 用 `steady_clock`。
- `os` 全部用 POSIX（`stat`/`opendir`/`getenv`/`sysconf` 等），`urandom` 读 `/dev/urandom`。

### struct
- 格式前缀 `< > ! = @` 决定大小端；**前导数字**为重复次数（`2s`/`3i`）——注意不是 Python 文档中"码后跟数字"的误读，实现按前导解析。
- `pack` 用 `memcpy` 处理 float/double 位模式，避免类型双关 UB。
- `calcsize` 按格式码宽度 × 重复次数累加。

### csv / pathlib / collections / itertools / functools / statistics / heapq / bisect / string / textwrap / datetime / shutil
- `csv`：手写状态机解析引号与分隔符（含 `""` 转义），`write` 自动加引号。
- `pathlib`：路径分量（name/stem/suffix/parent/parts）存为属性，文件操作走 `<fstream>` 与 POSIX。
- `collections.Counter` 用 `vector<pair<Value,Value>>` 保序计数，复用语言 `==` 语义比较键；`deque` 用 `vector` + maxlen 截断。
- `itertools` 均返回列表（非惰性）：`combinations/permutations/product` 用回溯/迭代生成，`product` 有 10 万组合上限防爆炸。
- `functools.reduce` 用 `vm.callValue` 回调；`partial` 用 `FuncObj` 闭包绑定前缀参数。
- `statistics` 全部先转 `double` 再算；`variance` 用样本分母 n-1，`pvariance` 用 n。
- `heapq` 用 `std::make_heap/push_heap/pop_heap` + 自定义比较器（复用 `cmpValues`）。
- `bisect` 手写二分（左/右边界），`insort` 复用 `bisect` 定位后 `vector::insert`。
- `datetime` 用 `<ctime>` 的 `mktime/localtime/strftime`，字段存为属性；`timedelta` 以秒数存储。
- `shutil.copy` 递归目录，`move` 先 `rename` 失败则复制+删除。

## 6. 测试与验证

- `tests/stdlib.x`：约 170 条断言覆盖全部 23 模块，确定性输出（随机只测范围/长度，不测具体值）。
- 已接入 `make test`（功能测试 + JIT 三模式一致性）与 `make test-cross`（arm/arm64/x86-32 的 qemu JIT 一致性）。
- 结果：`make test` 全绿；`make test-cross` 三平台 × 三测试文件全部 JIT 一致。
- xhash 算法正确性由标准测试向量在独立小程序中验证（见本文 §2）。

## 7. 工程约束与已知限制

1. **32 位兼容**：全部代码避免 `__int128` 与平台汇编；四目标交叉编译通过。
2. **JIT 无关**：新模块不引入新字节码/ObjType，JIT 与解释器输出天然一致。
3. `Value` 无 `isStr()`，字符串判断用 `isObj() && type == ObjType::Str`。
4. `str(instance)` 不回调 `__str__`（VM 限制），路径对象用 `__str__()` 显式方法。
5. `uuid1()` 为简化实现（无 MAC/时间戳语义保证）；`uuid5()/uuid3()` 基于 SHA1 命名空间拼接。
6. `itertools` 返回物化列表而非惰性迭代器，超大 `product` 有 10 万组合上限。
