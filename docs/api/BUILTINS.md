# 内置函数

本文档列出全局命名空间中可直接调用的函数与类型对象。模块内函数见 [标准库](STDLIB.md)，对象方法见 [内建类型方法](TYPES.md)。

## 1. 输出与输入

### `print(*values, sep=" ", end="\n") -> None`

将各值转为字符串后输出，默认以空格分隔、以换行结尾。

```python
print("a", 1, True)             # a 1 True
print("x", "y", sep="-")        # x-y
print("no newline", end="")
```

### `input([prompt]) -> str`

向 stdout 输出可选提示，从 stdin 读取一行并返回（去掉行尾换行）。纯 EOF（没有读到任何字符）抛 `EOFError`；管道无尾换行时返回已读内容。

## 2. 类型对象

以下名称是内建类型对象，可直接调用作类型转换，也可用于 `isinstance` / `type` 比较：

| 名称 | 调用行为 |
|------|----------|
| `int(x)` | 转整数；支持整数、浮点、布尔、数字字符串 |
| `float(x)` | 转浮点数 |
| `str(x)` | 转字符串 |
| `bool(x)` | 转布尔（按真值规则） |
| `list(x)` | 由可迭代对象构造列表 |
| `tuple(x)` | 由可迭代对象构造元组 |
| `set(x)` | 由可迭代对象构造集合 |
| `dict(x)` | 构造字典 |
| `range(stop)` / `range(start, stop[, step])` | 构造整数序列 |
| `object()` | 构造空对象 |

```python
int("7")        # 7
float("1.5")    # 1.5
str(42)         # "42"
list(range(3))  # [0, 1, 2]
range(1, 10, 2) # 1,3,5,7,9
```

装箱类型：`Integer(x)`、`Double(x)`、`Boolean(x)`、`String(x)` 创建带 `.value` 属性的包装实例，可与标量互转/比较。

### 2.1 内建异常类

以下名称是异常类对象，可 `raise`、可作 `except` 的类型、可 `isinstance` 判断，
也可被用户类继承（`class MyError(ValueError): ...`）：

| 类 | 父类 |
|----|------|
| `Exception` | —（根） |
| `ArithmeticError` | `Exception` |
| `ZeroDivisionError` / `OverflowError` | `ArithmeticError` |
| `LookupError` | `Exception` |
| `IndexError` / `KeyError` | `LookupError` |
| `TypeError` / `ValueError` / `NameError` / `AttributeError` / `AssertionError` | `Exception` |
| `UnicodeError` | `ValueError` |
| `UnicodeDecodeError` | `UnicodeError` |
| `UnboundLocalError` | `NameError` |
| `RuntimeError` | `Exception` |
| `NotImplementedError` / `RecursionError` | `RuntimeError` |
| `OSError` / `ImportError` / `StopIteration` / `KeyboardInterrupt` / `SystemExit` | `Exception` |
| `IOError` | `OSError` |

```python
try:
    raise ValueError("坏值")
except ArithmeticError:      # 不命中
    pass
except ValueError as e:      # 命中
    print(e.type, str(e))    # ValueError 坏值
```

异常对象接口：`e.type`、`e.message`、`e.args`、`str(e)`、`repr(e)`；
`type(e)` 返回对应异常类；`isinstance(e, Exception)` 沿继承链判断。

## 3. 反射与类型检查

| 函数 | 说明 |
|------|------|
| `type(x) -> type` | 1 参：返回类型对象 |
| `type(name, bases, dict) -> type` | 3 参：动态建类（`name` 字符串、`bases` 类元组/列表、`dict` 命名空间字典；等价 `class` 语句） |
| `len(x) -> int` | 字符串/列表/元组/字典/集合/模块的元素数；实例调用 `__len__` |
| `isinstance(obj, T) -> bool` | 类型/子类判断（`T` 可为类或类元组） |
| `issubclass(C, B) -> bool` | 类继承判断；`B` 可为类或类元组，`object` 为根类；参数不是类时抛 `TypeError` |
| `hasattr(obj, name) -> bool` | 属性是否存在 |
| `getattr(obj, name[, default]) -> value` | 读取属性 |
| `setattr(obj, name, value) -> None` | 设置属性 |
| `delattr(obj, name) -> None` | 删除属性（等价 `del obj.name`，属性不存在抛 `AttributeError`） |
| `dir([obj]) -> list` | 可用名字/属性列表；对模块包含常量、函数、类、interface、concept 与类型别名 |
| `callable(x) -> bool` | 是否可调用 |
| `hash(x) -> int` | 哈希值 |
| `repr(x) -> str` | 可读表示 |
| `id(x) -> int` | 对象标识 |
| `locals() -> dict` | 当前局部变量 |
| `globals() -> dict` | 全局/模块变量 |

```python
type(1) == int                  # True
isinstance("a", str)            # True
len({"a": 1, "b": 2})           # 2
getattr(obj, "x", 0)            # 不存在时返回 0
issubclass(True, int)           # False（布尔与整数严格区分）
issubclass(3, int)              # TypeError: issubclass() 的第一个参数必须是类
```

动态建类：

```python
def greet(self):
    return "hi " + self.name

C = type("C", (object,), {"greet": greet, "kind": "demo"})
c = C()
c.name = "bob"
c.greet()                       # "hi bob"
c.kind                          # "demo"
D = type("D", (C,), {})
issubclass(D, C)                # True
```

参数校验（均抛 `TypeError`）：类名不是字符串、`bases` 不是类元组/列表、基类元素不是类（或 `object`）、
`dict` 不是字典、参数个数不是 1 或 3。`namespace` 中的函数值成为方法，其余成为类属性；
继承关系与 `__match_args__` 推导与 `class` 语句一致。

反射对象还可读取属性元表：函数 / 类的 `__attrs__`、类字段的 `__field_attrs__`、方法的 `__method_attrs__`（`extend` 扩展方法一并合并），实例与绑定方法自动转发；详见 [内建类型方法 §14](TYPES.md#14-用户定义类型) 与 `xen help attr`。

## 4. 数学与聚合

| 函数 | 说明 |
|------|------|
| `abs(x)` | 绝对值 |
| `round(x[, n])` | 四舍五入 |
| `pow(a, b[, mod])` | 幂运算 |
| `min(iterable)` / `min(a, b, ...)` | 最小值 |
| `max(...)` | 最大值 |
| `sum(iterable[, start])` | 求和 |

## 5. 序列与迭代器

| 函数 | 说明 |
|------|------|
| `sorted(iterable[, key][, reverse]) -> list` | 排序 |
| `reversed(iterable) -> iterator` | 逆序迭代器 |
| `enumerate(iterable[, start]) -> iterator` | 产生 `(index, value)` |
| `zip(*iterables) -> iterator` | 并行打包 |
| `map(fn, *iterables) -> iterator` | 映射 |
| `filter(fn, iterable) -> iterator` | 过滤 |
| `iter(x) -> iterator` | 构造迭代器 |
| `next(it[, default])` | 取下一项；耗尽时抛 `StopIteration` 或返回默认值 |
| `all(iterable) -> bool` | 全部为真 |
| `any(iterable) -> bool` | 任一为真 |

```python
list(map(lambda v: v*2, [1, 2, 3]))       # [2, 4, 6]
list(filter(lambda v: v > 1, [1, 2, 3]))  # [2, 3]
list(enumerate("ab", 1))                  # [(1, "a"), (2, "b")]
sorted([3, 1, 2], reverse=True)           # [3, 2, 1]
```

## 6. 字符串与进制

| 函数 | 说明 |
|------|------|
| `chr(n) -> str` | 码点转字符 |
| `ord(c) -> int` | 字符转码点 |
| `hex(n) -> str` | 十六进制字符串 |
| `oct(n) -> str` | 八进制字符串 |
| `bin(n) -> str` | 二进制字符串 |
| `format(value[, spec]) -> str` | 格式化 |

## 7. 文件

### `open(path, mode="r") -> file`

打开文件，返回文件对象；方法见 [内建类型方法](TYPES.md#10-文件对象)。

```python
f = open("data.txt", "w")
f.write("hello")
f.close()
```

## 8. 元编程

| 函数 | 说明 |
|------|------|
| `compile(src, filename, mode) -> code` | 把源码编译为代码对象；`mode` 为 `"exec"` 或 `"eval"` |
| `exec(code[, globals]) -> None` | 执行代码对象 |
| `eval(expr[, globals]) -> value` | 求值表达式并返回结果 |

```python
code = compile("1 + 2", "<str>", "eval")
eval(code)          # 3
exec(compile("x = 5", "<str>", "exec"))
```

`ast` 与 `tokenize` 模块提供更细的解析接口，见 [标准库 · ast](STDLIB.md#34-ast--语法树接口与可插拔-grammar) 与 [标准库 · tokenize](STDLIB.md#35-tokenize--词法切分)。`ast.parse` 支持 `grammar=` 可插拔语法（已注册语法名、解析函数或带 `parse()` 的规则对象），`ast.register_grammar` / `ast.grammars()` 管理注册表。

## 9. 并发与运行时

| 函数 | 说明 |
|------|------|
| `make(chan T[, cap]) -> chan` | 创建通道；`T` 为类型描述（如 `int`），`cap` 为缓冲容量，默认 0 |
| `Lock() -> lock` | 创建可重入互斥锁，用于保护 goroutine 间的共享可变状态 |
| `sleep1ms(ms) -> None` | 睡眠指定毫秒数 |

```python
ch = make(chan int, 4)
ch <- 1
v = <-ch

lock = Lock()
lock.acquire()
lock.release()
```

## 10. 装箱示例

```python
box = Integer(7)
box.value            # 7
box as int           # 7
```

## 实现说明

各函数的具体注册位置与行为实现见 [内置函数实现](../Achieve/OBJECTS.md) 与 [VM 实现](../Achieve/VM.md)。
