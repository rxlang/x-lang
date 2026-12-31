# 对象模型实现

对应源码：`src/value.h`、`src/obj.h`、`src/obj.cpp`、`src/builtins.cpp`。

## 1. 值表示

```cpp
enum : uint64_t { TAG_NONE = 0, TAG_BOOL = 1, TAG_INT = 2, TAG_FLOAT = 3, TAG_OBJ = 4 };

struct Value {
    uint64_t tag;
    union Payload { bool b; int64_t i; double d; Obj* obj; } u;
};
```

- `Value` 为 16 字节（tag + 8 字节载荷），JIT 友好；
- 标量（None/bool/int/float）直接内联，无需堆分配；
- 对象通过 `Obj*` 表示，侵入式引用计数；
- 类型判断：`isInt()` / `isFloat()` / `isBool()` / `isNone()` / `isObj()` / `isNum()` / `isTrue()`；
- `as<T>()` 模板按 `ObjType::T` 转换指针。

**控制流哨兵（不进入用户数据）。** 两个 tag 值被借用作内部信号，它们不是合法的
语言级值，绝不能出现在值栈或变量里：

| 哨兵 | tag | 含义 | 产生点 / 消费点 |
|------|-----|------|----------------|
| `yieldMark()` | `0xDEAD` | `OP_YIELD` 的返回标记 | 生成器挂起；`generatorNext` 收到后取 `g_yieldedValue` |
| `excMark()` | `0xDEAE` | 待传播异常标记 | `execute` / `execFrame` 产生；`adoptPending` / `callValue` / 各边界消费 |

`yieldMark` 早已存在；`excMark` 是异常传播改为「状态位 + 显式回退」后新增的，
见 [VM 实现](VM.md) §8.1。`Value(Obj*)` 的析构只在 `tag == TAG_OBJ` 时
`decref`，所以哨兵值被误销毁也不会崩——但它会被当成普通值流进用户代码，
是必须闭合的 bug，产生点与消费点的清单见 VM.md。

## 2. 对象基类与引用计数

```cpp
struct Obj {
    ObjType type;
    std::atomic<uint32_t> refcount;
    void incref() { refcount.fetch_add(1, std::memory_order_relaxed); }
    void decref() {
        if (refcount.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this;
    }
};
```

`refcount` 类型是 `std::atomic<uint32_t>`，但**加减走哪条路径由 `g_sharedRefs`
决定**：

- 单线程程序（`g_sharedRefs` 未置位，绝大多数脚本）用非原子加减——这正是
  CPython 的成本模型，x86 的 `lock` 前缀 RMW 实测占运行时间 10% 以上；
- 一旦 `OP_GO` 创建线程，就在**创建之前**把 `g_sharedRefs` 置位，此后所有
  incref/decref 切换到原子路径且永不回退——切换不会丢失任何一次计数修改；
- JIT 生成码里已内联「读 `g_sharedRefs` → 非原子 inc/dec」的快路径
  （`emitIncrefInline` / `emitReleaseInline`），`lax_jit_incref` / `lax_jit_release`
  只在 `g_sharedRefs` 置位时才会被调到；`lax_jit_destroy` 只做析构（计数已被
  内联代码减过，不能再减一次）。

`Value(Obj*)` 构造**不自动 incref**（接管语义）；从别处读出来的裸指针必须用
`Value::acquire()`（自动 incref 后接管一份新引用），否则 Value 析构时会多减一次
→ 悬垂指针 / UAF。`InstanceObj::cls`、`ClassObj::bases[i]`、容器内部元素都是
借用指针，一律走 `acquire()`。

## 3. ObjType

```cpp
enum class ObjType : uint8_t {
    Str, List, Tuple, Dict, Set, Range,
    Func, NativeFunc, Class, Instance, BoundMethod,
    Cell, Generator, Iterator, File, Module, Code, Slice,
    Pattern, RegexMatch, ExceptionObj, Token, AstNode, ArgParser, ArgNamespace,
    BoundProperty, EnumItem, Channel, Code2,
    Task,      // 结构化并发：go 返回的可 join 任务句柄
    Lock,      // 同步原语：互斥锁（with lock: / acquire / release）
    Random,    // 独立随机源：random.Random(seed) 实例
    ByteArray, // 字节数组：bytearray / bytes（uint8_t 连续存储，frozen 区分 bytes）
    // 标量类型标记（仅用于内建类型类对象，不用于实际对象）
    Int, Float, Bool, NoneType
};
```

## 4. 主要对象结构

| 对象 | 关键字段 |
|------|----------|
| `StrObj` | `std::string s` |
| `ListObj` / `TupleObj` | `vector<Value> items` |
| `DictObj` | `vector<pair<Value,Value>> entries`（保序）+ `HashIndex index`（开放寻址，见下） |
| `SetObj` | `vector<Value> items` + `HashIndex index`，支持 `add/contains/remove` |
| `RangeObj` | `start, stop, step` |
| `SliceObj` | `lower, upper, step`（Value） |
| `ModuleObj` | `name`、`path`、`GlobalTable globals`（键是名字 id，见下） |
| `CellObj` | `Value v`（闭包捕获变量） |
| `FuncObj` | `const IRFunc* fn` 或 `NativeFunction native`、`defaults`、`cells`、`module`、反射元数据（参数名/注解、doc、typeParams） |
| `ClassObj` | `name`、`bases`、`methods`、`attrs`、isInterface/isEnum/isBuiltin、interfaces、注解 |
| `InstanceObj` | `ClassObj* cls`、`Shape* shape`、`vector<Value> slots`（隐藏类，见下） |
| `BoundMethodObj` | `Value self`、`Value func` |
| `GeneratorObj` | `FuncObj* fn`、started/done、挂起的帧状态（locals/cells/derefs/stack/ip/module） |
| `IteratorObj` | `Kind`（ListIt/StrIt/DictIt/SetIt/RangeIt/GenIt/MapIt/FilterIt/ZipIt/EnumIt/ReversedIt/CustomIt）、`Value src`、`index` |
| `ChanObj` | 缓冲队列、互斥量/条件变量（见 [并发实现](CONCURRENCY.md)） |
| `TaskObj` | `shared_ptr<TaskState>`（结果/错误/异常/条件变量）+ `std::thread` |
| `CodeObj` | 序列化 IR 字节（compile 产物） |

`ClassObj` 的 `isBuiltin` / `builtinType` 标记内建类型类对象（`int`/`str`/...），供 `isinstance` 与类型转换使用。

### 4.1 字典 / 集合：`HashIndex` 开放寻址

`DictObj` / `SetObj` 的哈希索引不是 `unordered_map`，而是开放寻址的
`HashIndex`：

```cpp
struct Slot { uint32_t fp; uint32_t idx; };   // 8 字节/槽：指纹 + entries 下标
```

- **保序**：`entries` 是 `vector<pair<Value,Value>>`，插入序即遍历序（Python 惯例）；
- **指纹**（`fpOf(h)`）只用于快速排除与定位探测起点，真正的相等判定仍由调用方
  的 `eq(i)` 对 key 做——指纹碰撞不会串键；
- 线性探测，空槽 `kEmptyIdx` / 墓碑 `kTombIdx`；`remove` 只立墓碑，存活比例过低
  时压实重建；
- `clear()` **只重置槽、不释放数组**：调用点（删除后重建索引）马上就要重新填满，
  释放掉反而要再分配一次；
- 字典 / 集合字面量在编译期已知元素个数，`OP_BUILD_DICT` / `OP_BUILD_SET`
  直接 `reserve`，避免反复扩容。

### 4.2 模块全局表：`GlobalTable` 分页稠密数组

键是全局名字 id（`internUid`），不是字符串，也不是 `unordered_map` 的节点：

```cpp
struct GlobalPage {
    static constexpr uint32_t kShift = 6;      // 64 项/页
    Value v[64];
    uint64_t present = 0;                      // 页内位图
};
struct GlobalTable {
    vector<GlobalPage*> pages;   // pages[uid >> 6]，空页 = nullptr
    vector<uint32_t> keys;       // 已定义键，保持插入序
};
```

- 命中路径 = `pages[uid>>6]` 取页 + 页内一次下标，两次访存、零比较、零哈希；
- 页按需分配（1KB/页）：模块只会用到自己名字所跨的那几页；
- 存在性用位图而不是值的 tag —— 全局值允许是 `None`，tag 说明不了
  「未定义」与「值为 None」；
- 页一旦分配就不移动、不释放（模块销毁才释放），所以 JIT 的全局读 IC 可以把
  页指针直接当缓存键比较（见 [JIT 实现](JIT.md) §5）。

### 4.3 实例布局：隐藏类（Shape）

实例不是哈希表，而是 `Shape* + 值槽数组`：

```cpp
struct Shape {
    vector<uint32_t> uids;                        // 槽 i 的字段名 id
    unordered_map<uint32_t, uint32_t> idx;        // uid → 槽下标（一次算好）
};
struct InstanceObj {
    ClassObj* cls;
    Shape* shape;
    vector<Value> slots;                          // 与 shape->uids 严格平行
};
```

- `Shape` 不可变、全进程唯一（同一组字段、同一顺序只有一个 `Shape` 对象），
  因此「`Shape` 指针相同 ⇒ 布局相同」，可以直接拿指针当缓存键；
- 加字段沿 `shapeAddField` 的转移边换新 `Shape`；删字段重建（`shapeRemoveField`）；
- 槽查找前有线程本地 inline cache（形状 + 字段名 → 槽，两次比较即命中）；
- **不变量**：实例布局完全由它的 `Shape` 决定，任何字段增删都必须换成新
  `Shape`，绝不原地改字段集合——否则同名不同布局的实例会共用 `Shape`，
  属性读写错位。`__dict__` / `dir()` / 反射按 `shape->uids` + `slots` 重建。

## 5. 通用操作

`obj.cpp` 提供 VM 指令依赖的通用函数：

| 函数族 | 职责 |
|--------|------|
| `strValue/reprValue/typeNameOf` | 字符串化、可读表示、类型名 |
| `binaryOp/vm2` | 二元运算：数值快路径、字符串/列表/元组拼接与重复、容器运算、自定义 `__add__` 等 |
| `compare` | 比较运算：数值、字符串、容器、身份（is）、成员（in） |
| `loadAttr/storeAttr/delAttr` | 属性访问：实例槽 → 类 → 基类 → 内建方法表，含 `BoundProperty` |
| `getIndex/setIndex` | 下标访问：字符串、列表、元组、字典、自定义 `__getitem__` |
| `makeIterator/iterNext` | 迭代器构造与推进（各 Kind 分支） |
| `nativeMethodsFor(ObjType)` | 返回该类型的方法表 |
| `methodByUid(ObjType, uid)` | 按名字 id 查方法（见 §6） |
| `builtinTypeClass(ObjType)` | 获取/创建内建类型类对象 |

## 6. 方法表

每种内建类型的方法以静态 `unordered_map<string, NativeMethod>` **定义**：

```cpp
using NativeMethod = std::function<Value(VM&, Value self, CallArgs&)>;
```

但**查找按名字 id（uid）索引**，不是每次按字符串哈希：

```cpp
const NativeMethod* methodByUid(ObjType t, uint32_t uid);
```

- uid 在编译期就算好（`IRProgram::nameIds`），`LOAD_METHOD` 运行期只碰整数；
- 二级缓存：线程本地的「(类型, 方法) → NativeMethod 节点」单态缓存，命中只
  两次比较；
- `LOAD_METHOD` 在「方法调用」语义下**不分配绑定对象**：`loadAttr` 回传
  `(派发函数, self)`，`CALL_METHOD` 把 `self` 作为第 0 个位置参数压入，派发函数
  取回后转调真实实现。派发函数按 `(类型, 方法)` 在全局开放寻址表里缓存（键是
  主表 `NativeMethod` 节点的地址，读路径无锁），一次分配、永久复用；
- 值的取值语义（`x.append` 存下来再调用）仍走每次分配的 `BoundMethod`。

`NativeMethod` 的第一个参数是 `self`（`Value`），后续参数通过 `CallArgs` 传递。

标量类型（int/float）的方法在 `loadAttr()` 中特判（`ObjType::Int/Float` 返回
`nullptr`，走标量分支），方法如 `bit_length()`、`is_integer()`。

**扩展方法槽（`extend`）**：每个类型的方法查找还会检查 `VM::extMethods` 槽——键为
`typeKeyOf(obj)`（内建类型为 `ObjType` 小整数，用户类为类指针 `| 1<<63`）→ `uid → FuncObj`。
`extend Type:` 在编译期通过 `OP_SET_ATTRS` kind 2 注册，调用按整数 uid + 类型 id O(1) 命中，
不扫字符串；实例沿 `cls->bases` 查一次基类扩展槽（有限 hop）。`OP_LOAD_METHOD_SOFT`
（UFCS）先查常规方法表与 `extMethods`，未命中才回退全局同名函数。

**属性元表**：`OP_SET_ATTRS` 把属性装饰器写入 `FuncObj::metaAttrs` / `ClassObj::metaAttrs` /
字段元表。对外查询由 `metaDictValue`（字典拷贝）、`fieldMetaDictValue(cls)`（字段名 → 字典）、
`methodMetaDictValue(cls, &vm)`（方法名 → 字典，直接查方法表与 `extMethods` 槽、不扫字符串）
实现；函数 / 类读 `__attrs__`，类字段读 `__field_attrs__`，方法读 `__method_attrs__`，
实例与绑定方法自动转发到类 / 函数元表，并出现在 `dir()` 中。

## 7. 调用协议

```cpp
struct CallArgs {
    vector<Value> pos;
    vector<pair<string, Value>> kw;
    Value get(const string& name, int idx, Value def = Value()) const; // 先 kw 后 pos
    int argc() const;
    bool has(const string& name) const;
};
```

内建函数签名 `NativeFunction = std::function<Value(VM&, CallArgs&)>`，通过 `VM::registerBuiltin()` 注册。

## 8. 内置函数实现

`builtins.cpp` 的 `registerBuiltins(vm)` 注册约 50 个全局函数：

- 输出/输入：`print`（支持 `sep`/`end`）、`input`；
- 反射：`type`、`len`、`isinstance`、`issubclass`、`hasattr/getattr/setattr/delattr`、`dir`、`callable`、`hash`、`repr`、`id`、`locals/globals`；
- 转换：`int`（另有 `str/float/bool/list/tuple/set/dict/range` 作为内建类型类对象注册）；
- 数学/聚合：`abs/round/pow/min/max/sum`；
- 序列：`sorted/reversed/enumerate/zip/map/filter/iter/next/all/any`；
- 字符串：`chr/ord/hex/oct/bin/format`；
- 文件/元编程：`open`、`compile/exec/eval`、`sleep1ms`、`make`。

### 8.1 装箱类型

`makeBoxClass(name, scalar)` 创建 `isBuiltin=true` 的 `ClassObj`，`__init__` 把值存入实例字段 `value`（隐藏类槽），`Integer/Double/Boolean/String` 由此产生，支持与标量的转换/比较。

### 8.2 内建类型类对象

```cpp
vm.builtins["str"]   = builtinTypeClass(ObjType::Str);
vm.builtins["int"]   = builtinTypeClass(ObjType::Int);
// ... float/bool/list/tuple/set/dict/range
```

这些对象可调用（执行转换）、可用于 `isinstance` 判断。`type(name, bases, dict)` 三参形式在运行时新建 `ClassObj`：校验参数类型后按 Python 语义把 `dict` 中函数值放入 `methods`、其余放入 `attrs`，并像 `class` 语句一样从 `__init__` 形参推导 `__match_args__`；`issubclass` 对非类参数抛 `TypeError` 并支持类元组。

## 9. 内置模块注册

`createBuiltinModule(vm, name)` 按模块名创建 `ModuleObj` 并注册函数。当前共 45 个内置模块名（43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名）：

- 基础/内核模块（`sys` / `os` / `os.path` / `math` / `json` / `time` / `random` / `re` / `argparse` / `ast` / `tokenize` / `cmd`）在 `builtins.cpp`；`system`（`popen`）在 `systemmod.cpp`；
- 满血模块（`hashlib` / `base64` / `binascii` / `uuid` / `urllib` / `urllib.parse` / `pathlib` / `collections` / `itertools` / `datetime` …）在 `stdlib.cpp`；
- `sql` / `registry` 在 `sqlmod.cpp`；
- 能力层 `peg` / `quote` / `cordis` / `util` / `proxy` / `buildgraph`（`incremental` 别名）/ `sourcemap` 分别在 `pegmod.cpp` / `quotemod.cpp` / `cordismod.cpp` / `utilmod.cpp` / `proxymod.cpp` / `buildgraphmod.cpp` / `sourcemapmod.cpp`；
- 内嵌原生库 `fiso` / `socket` / `openssl` 由 `native_builtins.cpp` 注册（实现位于 `src/native/`），无需 `xen add`。

实现要点见 [标准库与能力层实现](STDLIB.md)。类式 API 统一采用 `InstanceObj` + `shared_ptr` 状态 + 闭包捕获，不新增 `ObjType`，与 JIT 解耦。

模块由 `VM::builtinModule()` 惰性创建并缓存于 `builtinModules`。

## 10. 名称解析

`getGlobal/setGlobal` 查当前帧的 `module->globals`（`GlobalTable`，键是名字
id），找不到再查 `vm.builtins`。`OP_LOAD_GLOBAL` 走此路径；编译期已算好的
`nameIdOf(nameIdx)` 让运行期不必再 intern 字符串。慢路径（反射、`getattr`、
内建模块注册）仍按字符串调用，内部 intern 一次。
