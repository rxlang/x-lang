# 标准库与能力层实现

对应源码：`src/stdlib.cpp`、`src/builtins.cpp`、`src/systemmod.cpp`、`src/sqlmod.cpp`、`src/pegmod.cpp`、`src/quotemod.cpp`、`src/cordismod.cpp`、`src/utilmod.cpp`、`src/proxymod.cpp`、`src/buildgraphmod.cpp`、`src/sourcemapmod.cpp`、`src/native_builtins.cpp`、`src/native/`、`third_party/nlohmann/json.hpp`、`third_party/xhash/xhash.h`。对外接口见 [标准库 API](../api/STDLIB.md)。

## 1. 设计动机

初版标准库是"能跑就行"的简化实现：手写 JSON 解析（转义不全、无缩进）、math 仅 14 个函数、os 仅 4 个函数、无 hashlib/base64/uuid 等常见模块。本轮按"满血版"目标重构：**复用成熟单文件 C++ 库 + C++17 标准库快速包装**，把标准库扩展到 23 个满血模块（与内核模块 `sys`/`argparse`/`ast`/`tokenize`/`re` 及 `sql`/`registry` 合计 30 个可导入模块），同时保持 JIT 无关、四平台可编译、JIT/解释器语义一致。

后续愿望清单能力层把可导入模块名扩展到 **40 个**：在 30 个基础上新增 `os.path` 别名、`urllib` 顶层模块，以及 7 个能力模块 `peg`、`quote`、`cordis`、`util`、`proxy`、`buildgraph`（别名 `incremental`）、`sourcemap`。实现要点见本文 §8。

再往后补上 `cmd`（全局指令管理，读写 `$X_HOME/cmds.json`）、`system`（进程调用），以及与 `xen` 一体编译的三个内嵌原生库 `fiso` / `socket` / `openssl`，当前可导入模块名共 **45 个**（43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名）。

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

`createExtendedModule`（stdlib.cpp）按名字分派到 23 个满血顶层标准库模块（另有 `os.path` / `urllib.parse` 两个子模块名，合计 25 个分支），每个函数用 `vm.registerBuiltinInModule(m, name, fn)` 注册 native 函数。`createBuiltinModule`（builtins.cpp）随后分派能力层与语言内核模块：`peg` / `quote` / `cordis` / `util` / `proxy` / `buildgraph`（`incremental` 同实现，模块名不同）/ `sourcemap`，以及 `system` 进程调用、`cmd` 全局指令管理、`os.path` 子对象、`urllib` 顶层转发等。`VM::builtinModule` 负责惰性创建与缓存（引用计数 + 模块表）；`fiso` / `socket` / `openssl` 三个内嵌原生库由 `native_builtins.cpp` 的 `registerNativeBuiltin(vm, name)` 直接注册（`src/native/` 的实现经 `xwrap.hpp` 包装为宿主 `NativeFunction`，表格 `native_usage_table.h` 与 `cli_text.h` 共用同一张 `xen help` 用法表）。

编译器侧 `isBuiltinModuleName` 维护 45 个内置模块名清单（43 个顶层 + `os.path` / `urllib.parse`），`import urllib.parse` 走 `IRMOD_BUILTIN`；`urllib.parse` 绑定名为 `urllib`，故 `modUrllib` 返回的模块暴露 `.parse` 子模块属性；`import os.path` 同理绑定 `os` 并暴露 `.path`。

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
1. **状态捕获而非 self 注入**：方法 lambda 捕获 `shared_ptr` 状态，调用时 `loadAttr` 从 `inst->attrs` 找到 FuncObj 直接返回，`callValue` 对 native 函数不注入 self —— 与 VM 现有约定一致，避免 self 参数歧义。**lambda 绝不能捕获裸 `InstanceObj*` 或临时 `Value`**：例如 `sourcemap.Builder().map_node(...)` 的临时 Builder 会在方法调用前释放，`buildgraph` 的 `g.get("x")` 也可能先释放临时 Graph；别名方法与其辅助函数只捕获 `shared_ptr` 状态（必要时把状态指针存进 `FuncObj::data`）。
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

- `tests/stdlib.x`：约 170 条断言覆盖全部 23 个满血模块，确定性输出（随机只测范围/长度，不测具体值）。
- 能力层与收口/语法/包模型测试：`tests/closure_layer.x`、`syntax_wishes.x`、`pkgmodel/main.x`、`peg_parser.x`、`quote_codegen.x`、`dynamic_proxy.x`、`spi_loader.x`、`cordis.x`、`buildgraph.x`、`sourcemap.x`（全部纳入功能测试与 JIT 三模式一致性循环）。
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


## 8. 能力层模块实现要点（愿望清单 3 + 4.x）

### peg（解析组合子 + GenericNode）
- 规则以 `Rule` 树表示（`lit/token/regex/seq/choice/many/optional/not_/and_/ref/map/capture/node/any/eof/empty/const`），解析用递归下降 + 位置保存/回滚实现回溯；`token` 带词边界检查，`regex` 按码点边界匹配，`any` 按码点消费。
- 记录**最远失败位置**及期望集合，失败抛 `SyntaxError: 文件名:行:列: 期望 ...（偏移 a..b）`；行列由码点偏移换算（1-based）。
- `node(type, fields, **captures)` 构造 `GenericNode`：继承 `AST`，但字段动态存于 `fieldNames/fieldValues`（保序），`source` 为 `shared_ptr<string>` 共享原文，`startOffset/endOffset` 为 0-based 码点偏移，`filename` 记录源文件名；`GenericNode` 可直接经 `ast.dump/walk/NodeVisitor` 消费。
- `ast.parse(grammar=...)` 维护进程级（每 VM）语法注册表：默认注册 `"x"` → 内置 `parseX`；支持已注册名、函数 `(src, filename)`、带 `parse` 方法的规则对象；未知语法名抛 `ValueError`，非法 grammar 参数抛 `TypeError`。`bindings` 侧在 `builtins.cpp` 的 `ast` 模块里实现。

### quote（准引用 / hygienic codegen）
- `Fragment` 为 `InstanceObj` + `shared_ptr` 状态（`text/lang/kind`），支持 `+`、`==`、`len`、`render/indent/lines/rewrite`，可在语言侧 `match`/`isinstance`/入容器。
- `template(tpl, values, lang=..., rename=..., scope=...)` 解析 `@{name[:filter]}` 占位符：`@@` 转义为 `@`；`:lit`（默认，按语言字面量转义，x 语言布尔/None 为 `True`/`False`/`None`，js 为 `true`/`null`）、`:raw`、`:ident`（清洗为合法标识符）、`:json`；支持点路径取值与多行值按当前缩进续行缩进。
- `Scope` 维护 `orig -> fresh` 映射与已用名集合，`gensym` 用单调计数器生成唯一名；`rewrite/prefix_idents` 只重写标识符 token，跳过字符串、注释与模板字面量中的内容。

### cordis（插件框架）
- `Context` 状态 `shared_ptr<CtxState>`：服务表（沿父链查找、本地覆盖）、事件表（事件名 → 监听器数组，记录 owner 作用域）、effect 清理栈、子上下文列表、注入等待表、插件记录。
- 事件派发顺序：自身 → 父链 → 子树 BFS（按子作用域注册顺序展开，`seen` 去重）；`serial/parallel` 收集返回值列表，`bail` 遇到首个非 `None` 即停止；`on` 返回可 `dispose()` 的句柄（`prepend` 插到最前）。
- `plugin(fn/object/class, cfg, deps)`：在 fork 图中运行；`deps` 未齐备时挂起，依赖服务就绪后触发；`inject(deps, cb)` 同样按服务齐备触发且只触发一次。`fork` 构造动态子类实例，其 `ctx` 属性经类级 `__getattr__` 动态读取父状态中的 `child`（延迟注入满足前返回 None，满足后返回子上下文）。
- `dispose`：先派发 `dispose` 事件 → 逆序执行 effect 清理器 → 递归释放子上下文/注入 → 摘除事件表；插件体抛错时回收已登记的监听与 effect。

### util（SPI）
- `ServiceLoader` 状态 `shared_ptr<LoaderState>`（条目 `{name, provider, instance, priority}` + 服务类型描述）。`load` 扫描模块全局命名空间（`dir` 口径，跳过 `_` 开头），按匹配规则决定类是否无参实例化或实例直接登记；支持单个模块、列表、字典 values 或模块名字符串；同名条目去重保证重复 load 幂等。
- 匹配：concept 按方法集合结构化匹配（`isinstance`/方法集检查），interface 按类链，普通类按 `issubclass`，字符串按类型名（`typeof`）匹配。
- 排序：`priority` 降序稳定排序，同优先级保持登记顺序。

### proxy（动态代理 / AOP）
- 子类代理：基于目标实例的类构造子类实例并复制字段槽，重写目标方法（按实例类方法表遍历）为转发到 handler；动态代理：根据 interfaces 的方法名集合（interface/concept/类）合并目标方法名，用 `type(name, bases, dict)` 等价的 `ClassObj` 动态建类，方法体经 `__getattr__`/生成原生方法转发给 handler。
- handler 支持函数 `(proxy, method, args_list, proceed)` 与对象 `.invoke(proxy, method, args_list)`；`proceed()` 沿用原参数、`proceed(a, b, ...)` 或 `proceed([a, b])`（单列表展开）调用原方法；无原实现（纯接口/类目标）时 `proceed` 抛 `NotImplementedError`。
- `aop(instance, *advices)` 把 advice 串成链：advice 可为 `(method, args, proceed)` 函数或带 `invoke(method, args, proceed)` 的对象，`next(...)` 同样支持单列表展开，链尾落到原方法；不调用 `proceed` 即短路。
- 类级 `__getattr__` 回退在 `vm.cpp::opLoadAttr/opLoadMethod` 已支持，使未在类上声明的方法也能动态转发。

### buildgraph / incremental（增量构建 DAG）
- 状态：`GraphState{nodes(保序), byId}`，`NodeDef{id, inputs, outputs, deps, stamp, meta, action}`；`LedgerState{path, buildId, entries}` 以 JSON 文件持久化（version/build_id/nodes）。
- 指纹：`buildgraph-fp-1` 前缀拼接 `id/stamp/action/outputs（排序去重）/inputs（fileRecStr 排序去重）/meta 规范串/deps=name:fp...` 后取 sha256；文件指纹为 `F|path|mtime|size`（缺失为 `M|path`），`build_id` 取 `pkgBuildId()`，与 `XECCH` 缓存同口径。
- 拓扑排序用优先队列按声明顺序稳定输出；未知依赖报 `ValueError: 节点 'X' 依赖未知节点 'Y'`；DFS 找环并输出完整环路径。
- `plan` 原因优先级：`forced` → `no_record` → `build_id_changed` → `missing_output` → `fingerprint_changed` → `dependency_dirty`；`build` 只执行脏节点，executor 支持 callable(node) 或对象 `.build(node)`，缺省用节点 `action`；`verify=true` 校验声明 outputs 存在；每节点构建后以临时文件 + rename 原子更新账本。
- `prune` 回收账本中已删除节点输出与缩小输出清单的旧产物，`clean` 删除全部声明输出与账本条目；`pkg.h` 暴露 `pkgBuildId()`/`pkgFileStat()` 供本模块与缓存共用。

### sourcemap（Source Map v3）
- 标准 Source Map v3：`Mapping{genLine, genCol, srcLine, srcCol, source, name, order}`，行列 API 1-based，另提供 0-based `add_mapping0`；`encodeMappings` 按生成行列稳定排序并做 Base64 VLQ 增量编码（跨行保留 prev source/srcLine/srcCol/prevName），输出 `version=3/file/sourceRoot/sources/names/mappings/sourcesContent`。
- `Builder` 状态 `SMState` 累积生成代码与当前 1-based 行列（按码点推进），`emit/emit_node/emit_line/mark` 同时打映射；`add_node/map_node` 直接读取 AST/`GenericNode` 的 `line/col/source|filename`。
- `position(node)` 统一读取位置（line/col/end_*/source/start/end/byte_*/kind）；`decode_mappings` 把 VLQ 串解回 1-based 结构化列表；非法 VLQ 或多余字符抛 `ValueError`。
