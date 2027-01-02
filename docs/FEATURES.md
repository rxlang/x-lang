# 特性总览

本文档列出 x-lang 语言与运行时的全部能力。语法与接口细节见 [API 文档](api/README.md)，实现原理见 [实现文档](Achieve/README.md)。

## 1. 语言基础

### 1.1 词法与字面量

| 能力 | 说明 |
|------|------|
| 缩进块 | Python 风格，`INDENT` / `DEDENT` 由缩进栈产生 |
| 注释 | `#` 到行尾 |
| 整数 | 十进制、`0x` 十六进制、`0o` 八进制、`0b` 二进制，支持 `_` 分隔（如 `1_000`） |
| 浮点 | `3.14`、`.5`、`1e10` |
| 字符串 | 单引号/双引号、三引号多行串、`r"..."` 原始串、`f"..."` 插值串、反引号字符串（普通文本，含 `${...}` 时作模板字面量类型，非 shell 调用） |
| 常量 | `None`、`True`、`False` |

### 1.2 运算符

| 类别 | 运算符 |
|------|--------|
| 算术 | `+` `-` `*` `/` `//` `%` `**` |
| 位运算 | `<<` `>>` `&` `\|` `^` `~` |
| 比较 | `==` `!=` `<` `<=` `>` `>=` `is` `is not` `in` `not in` |
| 链式比较 | `0 <= x < 10`（Python 语义：逐段短路，中间值只求值一次） |
| 布尔 | `and` `or` `not` |
| 可选链 | `a?.b`、`a?[i]`、`a?(...)`：接收者为 `None`（或链已短路）时整条链求值为 `None`，不抛 `AttributeError`/`TypeError` |
| 空值合并 | `a ?? b`：仅当 `a` 为 `None` 时求值并返回 `b`（`0`/`False`/`""` 不触发；可链式 `a ?? b ?? c` 取首个非 `None`；优先级低于 `or`、高于 `as`/条件表达式，右值短路） |
| 增强赋值 | `+=` `-=` `*=` `/=` `//=` `%=` `**=` `<<=` `>>=` `&=` `\|=` `^=` |
| 自增/自减 | `++x` / `--x` / `x++` / `x--`（C 语义：前缀返回新值、后缀返回旧值；可作用于变量、属性、下标；`++`/`--` 为词法层独立运算符，`a + +b` 无歧义） |
| 下标/切片 | `a[i]`、`a[1:]`、`a[::2]`、`a[1:5:2]` |

### 1.3 数据结构

- 标量：`int`（64 位）、`float`（double）、`bool`、`None`
- 容器：`str`、`list`、`tuple`、`set`、`dict`（常规写入保插入序，键顺序不承诺）、`range`、`bytearray` / `bytes`（字节数组）
- 字典展开：`{**d1, "k": v, **d2}` 按书写顺序合并（后者覆盖同名键；不修改来源字典）
- 对象字面量：`Object { name: "test", nested: [1, 2] }`
- 切片表达式：`a[lower:upper:step]`（三段均可省略，支持负步长，如 `a[::-1]`）

## 2. 控制流

| 特性 | 示例 |
|------|------|
| 条件 | `if x > 10: ... elif x > 5: ... else: ...` |
| 循环 | `for i in items: ...`、`while x > 0: ...`；支持循环 `else:`（未被 `break` 中断时执行；`else` 内 `break`/`continue` 作用于外层循环） |
| 中断 | `break`、`continue`、标签 break（`outer:` + `break outer`） |
| 模式匹配 | `match x:` + `case 1:` / `case [a, b]:` / `case {"key": k}:` / `case {"key": k, **rest}:`（剩余键收集进新字典）/ `case _:` |
| 多分支 | `switch x:` + `case 1, 2:` / `default:` |
| 断言 | `assert cond, "message"`（失败抛 `AssertionError`，可被捕获） |
| 异常 | `try:` / `except T as e:` / `else:` / `finally:`、`raise X("msg")`、裸 `raise` 重抛 |
| 上下文管理 | `with EXPR as N:`、`with A() as a, B() as b:`（`__enter__` / `__exit__` 协议） |
| 删除 | `del name`（全局）、`del x`（局部，删后访问抛 `UnboundLocalError`）、`del obj.attr`、`del obj[key]`、`del a, b[0]`（闭包 cell/free 变量暂不支持） |
| 其他 | `pass`、`return`、`yield` |

### 2.1 异常处理

异常是语言级一等对象：`try/except/else/finally` 语义与 Python 一致，
`raise` 抛出异常对象，未捕获时由顶层打印 `未捕获的异常: <类型>: <消息>` 并附调用回溯
（退出码 1）。

```python
def parse(text):
    try:
        return int(text)
    except ValueError as e:
        print("不是整数:", e)
        return 0
    finally:
        print("解析完成")
```

| 能力 | 说明 |
|------|------|
| 捕获 | `except ValueError:`、`except ValueError as e:`（`e` 为异常对象） |
| 类型匹配 | 按类继承链匹配：`except ArithmeticError` 能抓到 `ZeroDivisionError`；类型可用运行时变量：`E = ValueError; except E:` |
| 多有分支 | 依次匹配，只执行第一个命中的子句；`except (ValueError, TypeError):` 支持元组；类型变量、元组变量同样支持 |
| 兜底 | 裸 `except:` 捕获所有异常（等价于 `except Exception:`） |
| 正常路径 | `else:` 仅在 try 体无异常时执行，且其内部异常不被本 try 捕获 |
| 清理 | `finally:` 恒执行（正常 / 异常 / `return` / `break` / `continue` 路径都会展开） |
| 抛出 | `raise ValueError("坏值")`、`raise MyError(...)`；裸 `raise` 重新抛出当前异常 |
| 运行时错误可捕获 | `ZeroDivisionError` / `IndexError` / `KeyError` / `NameError` / `UnboundLocalError` / `TypeError` / `AttributeError` / `AssertionError` 等统一进入异常机制 |
| 自定义异常 | `class AppError(Exception): pass`，支持多层继承与额外属性 |
| 跨帧传播 | 异常穿过任意层函数调用 / 生成器 / JIT 帧后由最近的匹配 handler 接手 |
| 传播开销 | 帧间传播走「状态位 + 显式回退」而非 C++ 栈展开，`raise`+`except` 热路径 10 万次约 24ms（与 CPython 同量级） |

### 2.2 上下文管理器（with）

`with` 用 `__enter__` / `__exit__` 协议封装"进入—使用—清理"，清理在正常结束、
`return`、`break`、`continue` 与异常路径上都会执行；`__exit__` 返回真值可吞掉异常。

```python
with open("config.txt") as f:
    text = f.read()          # 退出块时文件自动关闭

with lock, open(p) as f:     # 多条目嵌套，逆序退出
    ...
```

| 能力 | 说明 |
|------|------|
| 绑定 | `as` 拿到 `__enter__()` 的返回值（不写 `as` 则丢弃） |
| 多条目 | 依次进入、逆序退出 |
| 异常语义 | `__exit__` 收到 `(exc_type, exc, None)`；返回假值则异常继续传播，真值则吞掉 |
| 提前离开 | `return` / `break` / `continue` 离开时以 `(None, None, None)` 调用 `__exit__` |
| 内建支持 | `open()` 返回的文件对象可直接用于 `with` |

内建异常层次（`except` 按此链匹配）：

```
Exception
├── ArithmeticError ├── ZeroDivisionError └── OverflowError
├── LookupError     ├── IndexError        └── KeyError
├── TypeError  ValueError  NameError  AttributeError  AssertionError
│   └── UnboundLocalError（NameError 子类，删后访问局部变量时抛出）
├── RuntimeError    ├── NotImplementedError  └── RecursionError
└── OSError ├── IOError   ├── ImportError  ├── StopIteration
    ├── KeyboardInterrupt  └── SystemExit
```

异常对象接口：`str(e)` 取消息、`repr(e)` 形如 `ValueError('坏值')`、
`e.type` / `e.message` / `e.args`、`type(e)` 返回对应异常类、
`isinstance(e, ValueError)` 按继承链判断。

## 3. 函数与作用域

- `def` 定义函数，支持默认参数、关键字参数、`*args`（打包为元组）、`**kwargs`（收集为字典）、类型注解、返回注解
- 仅关键字参数：`def f(a, *, k=1, m=2)`——`*` 之后的形参只能用关键字传；**当前要求必须有默认值**，必填的仅关键字参数（如 `def f(a, *, k)`）暂不支持，编译期会拒绝，可写成 `def f(a, *, k=None)` 并在函数体内检查
- 函数提升：模块顶层的普通函数在模块开始处先绑定，允许定义前调用（`print(helper()); def helper(): ...`）；有默认值/装饰器/重名的函数保持顺序语义
- `lambda` 匿名函数
- 闭包：内层函数捕获外层变量，由编译器 `cell` / `free` 机制实现
- `global` / `nonlocal` 声明
- 生成器：`yield` 产出值，函数标记为生成器后惰性执行
- 装饰器：`@decorator`、`@decorator2(arg=1)`
- 文档字符串：函数/类首条字符串表达式作为 `doc` 元数据
- 推导式：`[x*x for x in range(5)]`、`{k: k*2 for k in keys}`、`{x for x in xs if ...}`——自成作用域，循环变量不泄漏到外层
- 推导式 cell 化：推导式内定义的函数捕获循环变量时，每轮迭代生成独立 cell，符合 Python 3 语义（`[lambda: i for i in range(3)]` 得到 `[0,1,2]`）
- 生成器表达式：`sum(x*x for x in range(10))`、`(x for x in xs)`、`any(v > 0 for v in vs)`（惰性 + 可短路，自成作用域）
- 条件表达式：`a if cond else b`（等价于 Python 三元表达式）

## 4. 面向对象

- `class` 定义类，支持继承、实例属性、方法、`self`
- `interface` 定义接口；`class C implements I:` 由编译器在编译期检查接口方法是否存在（括号形式的 `class C(I):` 仅建立继承与反射元数据，不做方法齐全检查）
- `enum` 定义枚举，成员自动/显式赋值
- 特殊方法：`__init__`、`__add__`、`__eq__` 等运算符重载
- 装箱子类：`class Box(Integer)` 等继承内建标量类的实例自动拆箱，可与基础类型混合运算/比较（`Box(7) + 1 == 8`）；`isinstance(Box(7), Integer)` / `issubclass(Box, Integer)` 亦成立（类型别名指向内建标量时同样识别）。标量方法可直接调用（`Integer(5).bit_length() == 3`、`String("abc").upper() == "ABC"`），属性查找在自身与类层次未命中时回退到拆箱后的标量；自身同名成员优先，`__class__`/`__ops__`/`__dict__` 等特殊属性不被拆箱覆盖；子类自定义的 `__add__`/`__eq__` 等运算符优先于自动拆箱（无自定义运算时仍自动拆箱）
- **运行时自描述**：`C.__ops__` 返回类重载的运算符名列表（自身及祖先显式定义的 `__add__`/`__eq__`/`__lt__` 等 dunder + 内建标量类型 `Integer`/`Double`/`Boolean`/`String` 及小写 `int`/`float`/`bool`/`str` 靠拆箱支持的隐式标量运算）；`dir(C)` 可见，实例同样可查（`x.__ops__` / `x.__class__.__ops__` / `getattr` 等价）
- 类模式位置参数：`case Point(1, 2)` 按 `__init__` 形参推导的 `__match_args__` 顺序匹配属性；`case Point(x, y)` 按属性名匹配并绑定
- `super()` 调用父类实现：`super().__init__(...)`、`super().method(...)`（编译期改写为
  `Base.method(self, ...)`，零运行时开销）；嵌套函数内可用显式两参形式 `super(Base, self)`
- 参数属性：构造方法参数可标注 `private` / `public` / `readonly`，自动赋值给 `self`
- 类变量注解与反射信息（`__annotations__` 风格）
- 动态建类：`type(name, bases, dict)`（`bases` 为基类元组/列表，`dict` 中函数成为方法、其余成为类属性；继承基类并参与 `isinstance`/`issubclass`；`__init__` 形参自动推导 `__match_args__`）

## 5. 类型系统

| 特性 | 示例 |
|------|------|
| 类型注解 | `x: int = 42`、`def f(a: str) -> int:` |
| 泛型 | `def identity<T>(value: T) -> T:`；注解支持 `Frag[]` / `list[Frag]` / `list<Frag>`（等价，规范化为 `list<Frag>`）、`dict[K, V]`、`unknown[]`、`Frag[][]`，运行时按元素/键值/位置检查 |
| 类型转换 | `s = n as string` |
| 运行时检查 | `n satisfies int`、`obj instanceof Class` |
| 类型查询 | `typeof n` → `"int"` / `"float"` / `"str"` / `"bool"` / `"NoneType"` / `"list"` / `"tuple"` / `"dict"` / `"set"` |
| 非空断言 | `u = n!` |
| 联合/可选类型 | `z: int \| string = 1`、`T?` |
| 类型别名 | `type MyInt = int`（编译期展开 + 运行时绑定：可作注解，也可当类型对象用于 `MyInt(5)` / `isinstance(x, MyInt)`；`import`/`dir`/`getattr` 可见） |
| 高级类型 | `keyof`、`infer`、条件类型、映射类型、类型模板（AST/反射层） |
| 概念约束 | `concept Numeric:` + `def f<T: Numeric>(x: T)`；`Numeric.__methods__` 返回概念要求的方法名列表（运行时自描述） |
| 常量 | `constexpr LIMIT = 10 * 10`、`constexpr def ...` |

**实现层级说明**：注解、泛型参数、接口列表以元数据形式保存在 IR 中供反射使用；`concept` 除元数据外，还会在运行时创建"概念类型对象"，使 `isinstance(x, C)` 可执行方法集检查。带约束的泛型函数（如 `def f<T: C>(x: T)`）在**调用时**对实参做运行时约束校验：内置标量/容器类型宽松通过，自定义类型须满足 concept 方法集。`as` / `satisfies` / `instanceof` / `typeof` / `!` 有对应字节码指令并在运行时求值。

> 定位说明：x-lang 是动态语言，类型系统的目标是**运行时结构化约束与方法集检查**，而非静态类型推导。

## 6. 并发

| 特性 | 示例 |
|------|------|
| 协程 | `async def f(): ...` + `await f()` |
| goroutine | `go f(args)` — 新线程异步执行，**返回可 `join()` 的 Task 句柄**（结构化并发） |
| 任务等待 | `t.join()` 等待完成并取回返回值、`t.done()` 查询状态；子线程异常在 `join()` 处重抛 |
| 同步原语 | `Lock()` 提供 `acquire()` / `release()` / `try_acquire()`，保护 goroutine 间共享可变状态 |
| 通道 | `ch = make(chan int, 4)`、`ch <- v`、`<-ch` |
| 非阻塞收发 | `ch.try_send(v)`、`ch.try_recv()` |
| 多路选择 | `select` + `case ch <- v:`（发送）/ `case v := <-ch:`（接收并绑定）/ `case <-ch:`（接收不绑定）/ `default:` |
| 延迟执行 | `defer f()` — 函数退出前按 LIFO 执行（正常/隐式返回、未捕获异常展开、生成器耗尽均触发；defer 内异常打印后吞掉，不覆盖原异常或返回值；生成器提前丢弃不触发） |

**线程安全**：对象引用计数为原子操作；全局命名空间 `ModuleObj.attrs` 加锁保护；JIT 引擎状态加锁；goroutine 标志为 `thread_local`。共享可变对象由使用者通过 `Lock` 显式同步。

## 7. 模块与 I/O

- `import os`、`import os.path`、`from sys import argv`、`from m import (a, b)`（括号可跨行）、`import urllib.parse`
- **Swift 风格选择性 import**：`import [import-kind] 模块名.符号名`（`kind` 为 `class`/`struct`/`enum`/`protocol`/`interface`/`concept`/`func`/`var`/`let`/`typealias`）：只绑定指定符号并校验符号种类（不符抛 `ImportError`），支持 `as` 与多级模块路径；若无 `模块名.符号名` 则按同名包导入（`import struct` 仍为内置 `struct` 模块，`import class` 为名为 `class` 的包），支持 `;` 分隔
- **import 2**：`from m import a, b` 精确导入包/模块的导出面；`src/export.x` 可导出函数、
  类、接口、boxing 类（`class Box(Integer)`）与常量；`export.x` 内重名报「导出名冲突」，
  与当前作用域已有名字冲突报「导入名冲突」——都在编译期直接失败，不做静默覆盖
- **包/命名空间模型**：相对导入 `from . import m`、`from .m import x`、`import .m`、`..` 上跳；
  目录包 `<pkg>/__init__.x` 与无 `__init__.x` 的命名空间包；`import a.b` 逐级挂接命名空间；
  循环导入用占位模块支持；支持 `from m import *`（优先 `__all__`，缺省导出不以 `_` 开头的公开名）
- 模块自省：`__name__`（主脚本 `"__main__"`，被导入模块为模块名）、`__file__`（自身源码路径）、
  `dir(mod)`/`getattr(mod, name)` 枚举模块常量、函数、类、concept 与类型别名，
  因此 `if __name__ == "__main__": main()` 可直接使用
- **45 个内置模块名**（43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名，见 [标准库](api/STDLIB.md)）：
  - 基础与内核：`sys`、`os`、`system`、`math`、`json`、`time`、`random`、`re`、`argparse`、`ast`、`tokenize`、`cmd`（全局指令管理）（12 个），另含 `os.path` 命名空间别名（1 个子模块名）
  - 编码/哈希：`hashlib`（MD5/SHA1/SHA256/SHA512）、`base64`、`binascii`、`uuid`、`urllib`、`urllib.parse`（6 个，其中 `urllib.parse` 为子模块名）
  - 数据结构与算法：`struct`、`csv`、`pathlib`、`collections`、`heapq`、`bisect`（6 个）
  - 函数式与文本：`itertools`、`functools`、`statistics`、`string`、`textwrap`、`datetime`、`shutil`（7 个）
  - 数据与配置：`sql`（内嵌 SQLite 3.49，Connection/Statement）、`registry`（类 Windows
    根/子键/值树，global / project / `x-uid:` 临时注册表，SQLite WAL + 每进程独立连接）（2 个）
  - 能力层：`peg`、`quote`、`cordis`、`util`、`proxy`、`buildgraph`（`incremental`）、`sourcemap`（8 个模块名 / 7 个实现）
  - 内嵌原生库：`fiso`、`socket`、`openssl`（与 `xen` 一体编译，无需 `xen add`，仅位置参数）（3 个）
  - 合计：12 + 别名 1 + 编码/哈希 6 + 数据结构 6 + 函数式与文本 7 + 数据与配置 2 + 能力层 8 + 原生库 3 = **45 个模块名**（43 个顶层 + 2 个子模块名）
- 文件：`open()` 返回文件对象，支持 `read` / `readline` / `readlines` / `write` / `close` / `flush` / `tell` / `seek`
- 标准输入输出：`print`、`input`

## 8. 内置函数与反射

- 类型转换：`int`、`float`、`str`、`bool`、`list`、`tuple`、`set`、`dict`、`range`、`bytearray`、`bytes`、`object`
- 数学：`abs`、`round`、`pow`、`min`、`max`、`sum`
- 序列：`sorted`、`reversed`、`enumerate`、`zip`、`map`、`filter`、`iter`、`next`、`all`、`any`
- 反射：`type`（1 参返回类型对象，3 参 `type(name, bases, dict)` 动态建类）、`isinstance`、`issubclass`、`hasattr`、`getattr`、`setattr`、`delattr`、`dir`、`callable`、`len`、`hash`、`repr`、`id`
  - `isinstance(x, object)` / `issubclass(C, object)` 恒为真（`object` 作根类，虽然 `object()` 本身是造空实例的内置函数）
  - `isinstance` / `issubclass` 沿继承链识别装箱子类：`isinstance(Box(7), Integer)`、`issubclass(Box, Integer)` 成立；布尔与整数仍严格区分（`isinstance(True, int)` 为假）
  - `issubclass(C, (A, B))` 支持类元组；非类参数一律抛 `TypeError`（不再静默返回 `False`）
  - `type(name, bases, dict)`：`name` 须为字符串、`bases` 为类元组/列表、`dict` 为命名空间字典，否则 `TypeError`；等价于动态定义 `class`（含方法/属性/继承/`__match_args__`）
  - `dir(mod)` / `getattr(mod, name)` 枚举模块导出面：常量、函数、类、interface、concept、类型别名
- 类自描述属性：`C.__name__`、`C.__doc__`、`C.__annotations__`，以及 `C.__methods__`（仅 concept，方法名列表）、`C.__ops__`（任意类，重载运算符名列表）、`C.__attrs__` / `C.__field_attrs__` / `C.__method_attrs__`（属性元表，见 §12.1）——均可经 `getattr` / `hasattr` 查询，`dir(C)` 可见
- 字符串：`chr`、`ord`、`hex`、`oct`、`bin`、`format`
- 元编程：`compile`、`exec`、`eval`、`locals`（当前帧局部变量快照字典）、`globals`（当前模块全局命名空间快照字典）、`ast.parse/dump/walk`、`tokenize.tokenize`
- 其他：`open`、`input`、`make`、`sleep1ms`

完整签名见 [内置函数](api/BUILTINS.md)、[标准库](api/STDLIB.md)、[内建类型方法](api/TYPES.md)。

## 9. 执行引擎与工程能力

| 能力 | 说明 |
|------|------|
| 字节码 IR | 每条指令有固定/变长编码，可 `xen ast --disasm` 查看 |
| 栈式 VM | 每帧含局部变量槽、cell、栈、指令指针、defer 列表、异常表栈 |
| JIT | 基于内嵌 SLJIT；x86-64 / x86-32 / arm64 / arm32 单后端（全平台可 JIT；32 位标量运算回退助手）；循环函数首调即编译、其余阈值可配（默认 8）；支持调用、全局读写、属性读写、下标、容器、迭代、整数/浮点运算与比较的本地代码生成（属性/全局读走单态 IC，引用计数内联）；三模式语义一致性测试 |
| IR 序列化 | 二进制格式 `LAXIR\0` + 版本（当前 **v6**）+ 常量池/名字池/函数表等；v4 新增导出面、注册表种子、包名/版本、内嵌包段，v5 增加仅关键字参数槽 `kwonlyStart`，v6 位置表记录 `(ip, line, col, endLine, endCol)`（反汇编/回溯/sourcemap 共用）；反序列化兼容 v3–v6 |
| 独立打包 | `xen build` 将自身可执行文件 + IR + `LAXTRAIL` trailer 拼接；项目模式内嵌依赖与注册表种子 |
| 包管理（xen） | `xen init/pack/install/add/search/info/publish/unpublish`：x.json / x.mod.json / x.lock.json 清单（npm 式 scripts/dependencies/registry）、`.xe` 二进制容器（元信息 + `.e` + 各平台 C++ 扩展按 arch 标记）、全局 `~/.x/module/` 安装、sha256 integrity 锁定、`.xgit/` 本地版本历史 |
| import 2 | `from m import a, b` 精确导入与 `from m import *`（按 `__all__` / 公开名）；`src/export.x` 导出面支持函数/类/接口/boxing/常量；相对 import、目录包（`__init__.x`）、命名空间包与循环导入；命名冲突（导出重名 / 导入与作用域冲突）直接编译报错；解析顺序：内置模块 → 内嵌包 → 项目源码 → 项目 `.x/module/` → 全局 `$X_HOME/module/` |
| `_x_` 缓存 | 编译产物缓存在源码旁 `_x_/<entry>.e`（指纹 = 路径+mtime+size），全命中直接复用 |
| SQL API | `sql` 模块（SQLite 3.49 内嵌单文件）：Connection/Statement、exec/query/prepare/bind/step |
| 注册表 API | `registry` 模块（类 Windows 根/子键/值树）：global / project（x.json `registry` 段编译期焊入种子）/ `create_temp()` 临时 `x-uid:`；SQLite WAL + 每进程独立连接 |
| 扩展 CLI | `lax_register_command` 注册全局指令，`xen cmd` 管理，`xen <name>` dlopen 派发 `lax_cmd_main` |
| 脚本全局指令 | `xen_cmd "name" ["help"]:` + 缩进块，把脚本注册成**全局** `xen` 指令（不限于项目目录，不必写 C++ 扩展）；指令体拿到 `args` 与 `sys.argv`；与 C++ 扩展指令同表（`$X_HOME/cmds.json`），`xen cmd list/remove` 一并管理 |
| 全局指令管理 | 注册表（`$X_HOME/cmds.json`）三侧互通：CLI `xen cmd list/remove`；x 侧内置 `cmd` 模块（`list/info/exists/remove/registry_path`）；C++ 侧扩展 ABI 3 的 `lax_command_count/name_at/help_at/kind_at/path_at/exists/remove` |
| 发行版 | `x.install.sh` 一键安装（多镜像 + sha256）、`xen update` 自更新、CI 六平台自动发布 release（含 `latest.json` 清单） |
| 错误诊断 | 带文件/行/列的 `XError`；运行时错误附调用回溯，并按位置表列范围用 `^~~~` 标出出错 span（与反汇编源码范围、sourcemap 同一口径） |
| 调试 | `--trace` 执行跟踪、`LAX_JIT_STATS=1` 编译统计（成功/失败原因）、`--jit-threshold N` 阈值调节、`LAX_JIT_DUMP` 编译诊断、`LAX_SAMPLE=1` 采样剖析、`LAX_PROF=1` 指令频次统计 |

详见 [架构文档](ARCHITECTURE.md)。

## 10. 愿望清单新增能力（收口 / 语法 / 解析与准引用 / 框架层 / 工程化）

| 方向 | 能力 |
|------|------|
| 收口层 | `re` 偏移统一为码点（`byte_start/end/span` 并存）；`os.path` 子对象与 `import os.path`；`dict.pop(k, default)` 位置默认；`concept` 与类型别名可被 `dir/getattr` 枚举；IR 位置表统一 `(ip, line, col, span)`，反汇编与运行时错误插入符共用 |
| 语法层 | `?.` 可选链、`??` 空值合并、`{**d}` 字典展开、`case {"a": v, **rest}` 字典剩余模式、`for/while ... else`、相对 import（`from . import m` / `import .m` / `..`）、目录包与命名空间包、`__all__` 导出控制、循环导入、`type(name, bases, dict)` 动态建类、`issubclass(非类, T)` 抛 `TypeError` |
| 4.1 解析基础设施 | `peg` 解析组合子（回溯、命名捕获、最远失败点带 file:line:col 与偏移 span）；**可组合语法**：错误边界 `cut`/`commit` + `label` + `recover` + `parse_report`（一次给出最远失败点与完整期望集合，每条期望带行列/码点/字节区间）；grammar 一等值 `grammar`/`compose`/`extend`/`override`/`scoped` + `rule`/`named` 命名引用（整份继承、单条覆盖、按域挂子语法）；符号原语 `scope`/`declare`/`resolve`/`symbol`（parse 期绑定 symbol id 与引用位置）；缩进词法层 `indent`/`dedent`/`line`；左递归种子增长 + packrat memo（按规则 id/位置/上下文记忆，语义动作只执行一次）；`state(rule, text)` / `state.update(text)` 增量重解析（复用公共前缀内安全 memo，结果与全量一致、旧快照不可变）；诊断/节点/`ast.line_col`/sourcemap 共用同一份位置账本 `SourceLedger`；带位置通用节点 `GenericNode`（`line/col/end_*/start/end/span/text/filename/source/byte_start/byte_end`）；`ast.parse(src, filename=..., grammar=...)` 可插拔 grammar（`ast.register_grammar` / `ast.grammars`） |
| 4.2 准引用 / codegen | `quote`：`Fragment` 一等片段值、`template`（`@{name[:filter]}`、`:lit/:raw/:ident/:json`、多行自动缩进、语言转义）、`Scope`/`gensym`/`rewrite`/`prefix_idents`/`rename`、`join`/`concat`/`unquote`/`text` |
| 3 + 4.3 框架层 | `cordis`（Context 服务/事件/插件/依赖注入/fork 回收/effect/logger）；`util.ServiceLoader`（按 concept/接口/类型名发现实现、模块命名空间扫描、优先级排序）；`proxy`（子类代理、动态代理、InvocationHandler 风格、`__getattr__` 动态方法、AOP 环绕链）；三者可组合为可插拔处理器 |
| 4.5 增量构建 | `buildgraph` / `incremental`：节点/依赖边/拓扑排序/环路诊断、节点指纹摘要传播、JSON 账本原子落盘、`plan`（dirty/clean/原因）、`build(executor)`、`prune`/`clean` 产物回收；与 `XECCH` 共用 `mtime+size` 与 `build_id` 口径 |
| 4.6 sourcemap | `sourcemap`：Source Map v3 生成（VLQ mappings、sourcesContent、file/sourceRoot）、`add_node`/`emit_node` 直接消费 AST/通用节点、代码生成器模式自动跟踪行列、`decode_mappings`/`vlq_encode`/`vlq_decode`/`position(node)` |

## 11. 近期落地的能力

下列能力此前列为「尚未实现」，现已全部落地并纳入回归测试（`tests/limits_implemented.x`）：

| 能力 | 说明 |
|------|------|
| 仅关键字参数 | `def f(a, *, k=1)`，`*` 后的形参只能用关键字传（须带默认值；必填的 `def f(a, *, k)` 暂不支持） |
| 类型别名运行时名 | `type X = int` 除编译期展开外，还提供运行时类型对象（`X(5)` / `isinstance(x, X)`） |
| 类模式位置参数 | `case Point(1, 2)` 按 `__init__` 形参推导的 `__match_args__` 顺序匹配属性 |
| 模块级前向引用 | 顶层普通函数提升，可在定义前调用 |
| `del` 局部变量 | `del x` 删除局部绑定，之后访问抛 `UnboundLocalError` |
| `except` 类型变量 | `except E`（E 为变量）与 `(A, B)` 元组变量均支持 |
| boxing 类运算 | `class Box(Integer)` 子类实例自动拆箱，可与标量混合运算/比较 |
| 推导式 cell 化 | 推导式自成作用域，内部函数捕获循环变量时每轮迭代独立 cell（Python 3 语义） |

少数边界仍按设计保留：闭包 `cell` / `free` 变量的 `del`（栈槽模型限制）；有默认值/装饰器/重名的顶层函数不参与提升（保持求值/覆盖顺序）；**必填的仅关键字参数**（`def f(a, *, k)`，无默认值）由编译器显式拒绝，目前仅支持带默认值的 `def f(a, *, k=1)`，需要必填语义时可用 `def f(a, *, k=None)` 并在函数体内校验。

另补齐了下列标准库/语法能力（回归测试 `tests/incdec_and_friends.x`）：

| 能力 | 说明 |
|------|------|
| `++` / `--` | 前缀/后缀自增自减，作用于变量/属性/下标 |
| `re` 命名组 | `(?P<name>...)` 与 `(?P=name)`，`m.group("name")` / `m.groupdict()` / `m.start("name")` 等 |
| `csv.read` 列表 | 接受行列表、文本行列表或 CSV 文本，统一返回行列表 |
| `Counter` 下标自增 | 可 `Counter()` 空构造后 `c[k] += 1`（实现 `__getitem__`/`__setitem__`） |
| `chan` 迭代 | `for x in ch:` 阻塞接收，直到 `ch.close()` 且缓冲空时结束 |
| 可读语法错误 | 结构性 token（换行/缩进）报错显示 `<换行>` 等名字而非空串 `''`，并定位到行尾 |

## 12. 属性 / 卫生宏 / 方法扩展（已落地）

> **关键字收窄口径**：`macro` / `extend` 均为**语句起始的上下文关键字**，不进入保留字表；变量、参数、类字段、方法名、属性键、字符串键与标签位置均可继续使用同名单词。
>
> **统一冲突诊断**：宏展开问题、`extend` 方法槽冲突、属性元表键冲突统一使用 `编译期展开冲突：…` 文案并定位到行，不静默覆盖已有方法分派 / 元表键；运行期无法静态判定的 `extend` 冲突同样拒绝覆盖（`扩展方法冲突`）。


三项均按既定口径实现并纳入回归测试（`tests/attributes.x`、`tests/hygienic_macros.x`、`tests/methods_extend.x`、`tests/context_keywords.x`、`tests/expansion_conflicts.x` 与 `tests/conflicts/` 编译期冲突夹具）。原则一致：**轻量、编译期可判定、不引入重量级机制，不破坏快反射与 DI 框架的性能模型**。用法表已登记 `xen help attr` / `xen help macro` / `xen help extend` / `xen help ufcs` / `xen help conflict`。

### 12.1 属性 attributes：轻量元表

- 走**轻量元数据**，不走 Java 注解处理器那套重家伙。
- 元数据装饰器：`@route` / `@inject` / `@serialize` / `@meta` / `@attr("name", value)` / `@attr(name=value)`；无参形式值为 `True`，单参形式求值后入表。挂到函数、类或类字段上，编译期直接生成 `OP_SET_ATTRS` 写入对象元表，**无独立处理阶段、不执行用户处理器**。
- 普通装饰器（未命中上述名字）仍保持原有运行时装饰语义，可与属性混用。
- 查询入口全部是直接查表：
  - 函数 / 类：`f.__attrs__`、`C.__attrs__`；
  - 类字段：`C.__field_attrs__`（字段名 → 属性字典）；
  - 方法：`C.__method_attrs__`（方法名 → 属性字典，含 `extend` 扩展方法元数据）；
  - 实例与绑定方法自动转发到其类 / 函数元表，`dir()` 可见这些名字。
- 反射、`cordis`、`util.ServiceLoader`、`proxy` 直接读上述字典，无需额外接口。
- 定位：给现有快反射和 DI 框架补一张**正式身份证**。

### 12.2 宏定义：AST 级卫生宏

- **AST 级就够**，复用现有 AST 反射（`fields()` / `getField` / `setField`）与 `cloneAST` 做编译期 **AST → AST** 模板替换；不做图灵完备宏系统，宏体不支持循环/条件生成代码。
- 语法：

```python
macro swap(a, b):
    tmp = a
    a = b
    b = tmp

macro twice(v):
    return v + v
```

- 语句宏按语句序列展开；宏体为单条 `return expr` 时作为表达式宏。
- **卫生性**：宏体内新绑定的本地名（赋值目标、循环变量、内层 def/class 等）按 gensym 风格重命名为唯一名字，调用点的同名变量不受污染；形参替换为调用点实参 AST，并在调用点作用域求值。
- 宏自身不产生运行时绑定（`dir()` 中不可见）；宏可以调用其它宏，但**禁止直接/间接递归**（编译期报错），展开深度上限 16，避免编译期死循环。
- 展开发生在作用域分析之前，展开结果参与正常的作用域/闭包/命名检查。

### 12.3 方法 method：不整套抄 Java

- 现有类方法 / 继承 / `super` 保持原样，**不引入** Java 式重载决议、检查异常、注解处理。
- **方法元数据**：方法上的 `@route` / `@inject` / `@serialize` / `@attr` 进入函数对象元表，`C.__method_attrs__` / `instance.m.__attrs__` 直接查；`extend` 注册的扩展方法元数据一并合并。
- **扩展方法协议**：

```python
extend Point:
    def norm2(self):
        return self.x * self.x + self.y * self.y

extend str:
    def shout(self):
        return self + "!"
```

  编译期把扩展方法按**类型 id** 注册进方法槽（内建类型用 `ObjType` 小整数，用户类用类指针 + 标记位），调用点仍走 `OP_LOAD_METHOD`，按整数 uid + 类型 id O(1) 命中，支持内建类型、用户类与子类继承，**零反射、零字符串扫描**；`x.m` 读取返回绑定方法。
- **UFCS**（统一函数调用语法）：`x.f(a)` 且 `f` 是模块顶层函数时，编译期在调用点打标记，生成 `OP_LOAD_METHOD_SOFT`——**方法槽优先**（类方法 / `extend` 槽 / 内建方法，按整数 uid 与类型 id 查表），未命中才回退到全局同名函数并把 `x` 作为首参。全程不扫字符串，因此 `set.add`、`cordis.Context.plugin` 等同名方法与顶层函数互不遮蔽，也保住快反射性能。`*args` 展开路径保持普通方法派发。

## 13. 表达式化语法与声明式特性（Swift / Kotlin / Ruby / F# / Vue 风格，已落地）

| 特性 | 示例 | 出处 |
|------|------|------|
| 块表达式 | `x = if c: ... else: ...`、`when subj: case 90: "A" case _: "C"`、`try: ... except: ...`（值为分支末表达式，仅语句级） | Swift / Kotlin |
| 后缀修饰符 | `stmt if cond`、`stmt unless cond`（= if not）、`stmt while cond`、`stmt until cond`（= while not）；unless/until 也有语句形式 | Ruby |
| 管道 | `x \|> f`（x 追加为最后位置参数）、`x \|> _.upper()`（`_` 占位，左侧只求值一次） | F# / Elixir |
| 计算属性 | `area: get: self.w * self.h`（`set(v)` 可选，脱糖为 `__get_x`/`__set_x` 方法） | Swift |
| 属性观察器 | `name = "": willSet(nv): ... didSet(old): ...`（存储属性 + 惰性初始化 + `old`） | Swift |
| 下标 | `subscript(i): get: ... set(v): ...`（→ `__getitem__`/`__setitem__`） | Swift |
| 属性包装器 | `@Ctx(timeout=30) conn = "db"`（惰性构造包装器，读写转发 `wrapper.wrappedValue`） | Swift |
| 类委托 | `class C(Base) by self.g:`（只接受 `self.` 字段路径；`implements` 必须是已定义的 interface；读取顺序为本类 → 基类链 → 委托对象，基类同名方法不转发委托；setter 不转发） | Kotlin / Dart |
| 函数类型带接收者 | `"hi".shout()` 接收者回退 `shout("hi")`（`OP_LOAD_METHOD_SOFT` UFCS） | Kotlin |
| 类型类 | `class Box implements Functor, Applicative, Monad` + 全局 `fmap`/`ap`/`bind`/`pure` 与 `Monad.then_`（走 `then` 方法） | Haskell / Swift 协议 |
| Vue 响应式原语 | `ref` / `reactive` / `computed` / `watch` / `watch_effect` / `define_model` / `create_app().mount()` / `h()` —— 语言内核 `app` 模块（非标准库包），模板支持 `{{}}`、`:attr`、`@evt`、`v-if`/`v-for`/`v-bind` 展开/`v-model`（组件级与 `define_model` 双向 wire）/子组件/`VNode.fire` | Vue |
| 通配导入 | `import class app.*` 导入模块全部公开符号（跳过 `_` 开头，含函数与类） | Swift / Java static import |
| 类型扩展块 | `extension [type] Foo:`（`def`、计算属性 `get`/`set`、`subscript` 写入类方法表，后定义可覆盖） | Swift |
| 名义新类型 | `extension type Name = T`（独立包装类 `.value`/`unwrap()`，isinstance 隔离，算术透传重包装） | Scala 3 opaque type |
| 函数类型注解 | `(A, B) -> R`、`fn(A, B) -> R`、接收者形式 `Recv.(A) -> R`；`satisfies`/`as`/`instanceof` 运行时可调用性与 arity 检查（不校验参数/返回类型） | Kotlin |

**主要边界（完整清单见 [语言参考 · 11.10](api/LANGUAGE.md#1110-语言边界速查错误写法--正确写法)）**：

- 块表达式仅语句级；`when` 表达式分支必须 `case` 前缀；管道右侧调用把左侧值追加为**最后**位置参数（用 `_` 控制参数位置）。
- `by` 委托只作用读取与方法调用，不转发赋值；`watch` 只支持 ref/computed；`then_` 不是全局内置名（写 `Monad.then_`）。
- 模板中 ref 需写 `.value`；同节点 `v-if` 先于 `v-for` 求值；`setup` 须为具名函数或 lambda；`next_tick()` 为占位。
- 函数类型只校验可调用性与位置 arity；一元 `-` 与 `str(obj)` 不走运行时 dunder。

详见 [语言参考 · 第 11 节](api/LANGUAGE.md#11-表达式化语法与声明式特性)（含 11.11 综合实战）；`app` 模块 API 见 [标准库参考 · app](api/STDLIB.md#38-app--vue-风格响应式原语语言内核)，AI 结构化技能见 [x.skills · 14-reactive-syntax](https://github.com/rxlang/x.skills)。
