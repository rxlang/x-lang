# 内建类型方法

本文档列出各内建类型实例可调用的方法与协议。函数式接口见 [内置函数](BUILTINS.md)。

## 1. 字符串 `str`

字符串以 UTF-8 存储，`len` / 下标 / 切片 / 迭代均按 Unicode 字符（码点）计；`bytearray` / `bytes` 按字节计。

### 大小写与空白

| 方法 | 说明 |
|------|------|
| `upper()` / `lower()` | 转大写/小写 |
| `title()` / `capitalize()` | 标题化/首字母大写 |
| `strip([chars])` / `trim([chars])` / `lstrip([chars])` / `rstrip([chars])` | 去除两端/左/右空白或指定字符（`trim` 为 `strip` 别名） |
| `center(width[, fill])` / `zfill(width)` | 居中填充/左补零 |
| `expandtabs([tabsize])` | 展开制表符，默认 8 |

### 查找与判断

| 方法 | 说明 |
|------|------|
| `find(sub)` / `rfind(sub)` | 子串位置，未找到返回 -1 |
| `index(sub)` | 子串位置，未找到报错 |
| `count(sub)` | 出现次数 |
| `startswith(s)` / `endswith(s)` | 前缀/后缀判断 |
| `isalpha()` / `isdigit()` / `isalnum()` | 字符类别判断 |
| `isspace()` / `isupper()` / `islower()` | 空白/大小写判断 |

### 编码与解码

| 方法 | 说明 |
|------|------|
| `decode([encoding])` | 幂等返回自身（str 已是文本；便于与 `bytearray.decode()` 统一写法，兼容 `encoding="utf-8"` / `"ascii"` 等） |
| `encode([encoding])` | 按 UTF-8 返回 `bytearray`（等同 `bytearray(s)`） |

### 分割与替换

| 方法 | 说明 |
|------|------|
| `split([sep])` / `rsplit([sep])` | 分割为列表 |
| `splitlines()` | 按行分割 |
| `join(iterable)` | 用字符串连接可迭代对象 |
| `replace(old, new[, count])` | 替换 |
| `partition(sep)` | 分割为 `(before, sep, after)` |
| `format(*args, **kwargs)` | 格式化 |

```python
"  Hello  ".strip().lower()      # "hello"
"a,b,c".split(",")               # ["a", "b", "c"]
"-".join(["a", "b"])             # "a-b"
"abc".replace("b", "X")          # "aXc"
"a=1".partition("=")             # ["a", "=", "1"]
```

## 2. 列表 `list`

| 方法 | 说明 |
|------|------|
| `append(x)` | 追加元素 |
| `extend(iterable)` | 追加可迭代对象全部元素 |
| `insert(i, x)` | 在位置 i 插入 |
| `remove(x)` | 删除首个匹配值 |
| `pop([i])` | 弹出并返回元素，默认末尾 |
| `clear()` | 清空 |
| `copy()` | 浅拷贝 |
| `count(x)` / `index(x[, start])` | 计数/定位 |
| `sort([key][, reverse])` | 原地排序 |
| `reverse()` | 原地反转 |
| `__len__()` | 长度 |

```python
xs = [3, 1, 2]
xs.sort()
xs.append(4)
xs.pop()          # 4
```

## 3. 元组 `tuple`

| 方法 | 说明 |
|------|------|
| `count(x)` / `index(x[, start])` | 计数/定位 |
| `__len__()` | 长度 |

## 4. 字节数组 `bytearray` / `bytes`

`bytearray(n)` 创建 n 个零字节；`bytearray(str | iterable)` 按字节展开（字符串按 UTF-8 原始字节）。
`bytes(...)` 参数相同，但构造出的是**不可变**对象：元素赋值、`append` 等一律抛 `TypeError`。
元素是 `0..255` 的 `int`，`len` / 迭代 / `in` / `+` / `*` / 切片都按字节语义工作。

| 方法 | 说明 |
|------|------|
| `append(b)` / `extend(iterable)` | 追加一个字节 / 追加多个（元素须在 0..255） |
| `insert(i, b)` | 在 i 处插入（下标越界自动夹到两端） |
| `pop([i])` | 移除并返回字节（默认末尾） |
| `clear()` / `reverse()` | 清空 / 原地反转 |
| `count(b)` / `index(b[, start])` | 计数 / 首次出现位置（找不到抛 `ValueError`） |
| `find(sub)` | 子序列首次出现位置，找不到返回 `-1` |
| `startswith(p)` / `endswith(s)` | 前缀 / 后缀判断（参数可为 `str` 或 `bytes`） |
| `hex()` / `decode()` | 十六进制串 / 按 UTF-8 解码为 `str` |
| `copy()` / `to_list()` | 拷贝 / 转成 `list[int]` |

```python
mask = bytearray(9)              # 9 个 0
mask[4] = 1
print(len(mask), mask[4], sum(mask))   # 9 1 1
print(bytearray("hi").hex())          # 6869
print(bytes([65, 66]))                # b'AB'
```

`del b[i]` 不支持（与 Python 一致）；要删字节用切片赋值 `b[i:j] = bytearray()`。

## 5. 字典 `dict`

| 方法 | 说明 |
|------|------|
| `get(key[, default])` | 取值，不存在返回默认值 |
| `keys()` / `values()` / `items()` | 键/值/键值对视图 |
| `pop(key[, default])` / `popitem()` | 删除并返回；`default` 可位置传参或 `default=` 关键字传入，缺省且键不存在时抛 `KeyError` |
| `update(other)` | 批量更新 |
| `setdefault(key[, default])` | 不存在时设置默认值 |
| `clear()` / `copy()` | 清空/浅拷贝 |
| `__len__()` | 键值对数 |

字典对常规写入（字面量、下标赋值）保留插入顺序，但**键顺序不承诺**：不同接口可能给出不同顺序（例如 `json.loads` 按解码库的键名顺序输出，不保留源文本书写顺序）。需要稳定顺序时显式 `sorted(d.keys())` / `sorted(d.items())`。

```python
d = {"a": 1}
d.get("b", 0)     # 0
d.setdefault("b", 2)
list(d.items())   # [("a", 1), ("b", 2)]
```

## 6. 集合 `set`

| 方法 | 说明 |
|------|------|
| `add(x)` / `remove(x)` / `discard(x)` / `pop()` | 增删元素 |
| `clear()` / `copy()` | 清空/拷贝 |
| `union(...)` / `intersection(...)` / `difference(...)` | 集合运算 |
| `issubset(other)` | 子集判断 |
| `update(other)` | 并集更新 |
| `__len__()` | 元素数 |

## 7. 任务 `task` 与锁 `lock`

### 任务（由 `go f()` 返回）

| 方法 | 说明 |
|------|------|
| `join()` | 等待任务完成并返回其结果；子线程抛出的异常在此处重新抛出 |
| `done() -> bool` | 任务是否已完成 |

```python
t = go compute(21)
if not t.done():
    print(t.join())
```

### 锁（由 `Lock()` 创建）

| 方法 | 说明 |
|------|------|
| `acquire()` | 获取锁（可重入；若已被当前线程持有则递归计数） |
| `release()` | 释放锁 |
| `try_acquire() -> bool` | 非阻塞尝试获取，成功返回 True |

```python
lock = Lock()
lock.acquire()
shared.n = shared.n + 1
lock.release()
```

> x-lang 支持 `try` / `except` / `finally`（见 [语言参考](LANGUAGE.md)），共享状态可用 `try/finally` 确保 `release()` 被调用。

## 8. 数值

| 类型 | 方法 | 说明 |
|------|------|------|
| `int` | `bit_length()` | 二进制位数 |
| `int` | `to_bytes(length[, byteorder])` | 转字节序列 |
| `float` | `is_integer()` | 是否为整数值 |

## 9. 通道 `chan`

由 `make(chan T[, cap])` 创建。

| 方法 | 说明 |
|------|------|
| `send(v)` / `v <- ch` 的发送侧 | 阻塞发送 |
| `recv()` / `<-ch` | 阻塞接收 |
| `try_send(v) -> bool` | 非阻塞发送，成功返回 True |
| `try_recv() -> value` | 非阻塞接收，空时返回 `False` |
| `close()` | 关闭通道 |
| `__len__()` | 当前排队元素数 |
| `__iter__()` | 迭代接收 |

```python
ch = make(chan int, 2)
ch.send(1)
ch.try_send(2)
ch.recv()
```

## 10. 文件对象

由 `open(path[, mode])` 创建。**文本模式与二进制模式分工明确**：

- **文本模式**（默认 / `"r"` / `"w"` / `"a"` / `"rt"` / `"wt"`）：`read` / `readline` / `readlines` 返回 `str`，按 UTF-8 严格解码；遇到非法 UTF-8 字节序列抛 `UnicodeDecodeError`（消息含文件路径、出错字节偏移与首字节值，并提示改用 `"rb"`），不会静默产出乱码码点串。
- **二进制模式**（模式串含 `"b"`，如 `"rb"` / `"wb"`）：`read` / `readline` / `readlines` 返回 `bytearray`；`write` 接受 `bytearray` / `bytes` 按原始字节写入（也接受 `str`，按 UTF-8 原始字节写入）。

| 方法 | 说明 |
|------|------|
| `read([size])` | 读取内容（可选字节数）；**含 `'b'` 的二进制模式返回 `bytearray`，文本模式返回 `str`** |
| `readline()` / `readlines()` | 读一行/全部行；二进制模式同样返回 `bytearray` |
| `write(data)` | 写入 `str`；传入 `bytearray` / `bytes` 时按**原始字节**写入（可直接写二进制下载内容） |

```python
with open("data.bin", "wb") as f:
    f.write(b"hello".encode())
with open("data.bin", "rb") as f:
    assert f.read().decode() == "hello"   # 二进制读返回 bytearray，可 .decode()
```
| `close()` / `flush()` | 关闭/刷新缓冲 |
| `tell()` / `seek(offset[, whence])` | 位置查询/设置 |
| `__iter__()` | 按行迭代 |

## 11. 正则匹配对象

由 `re.match/search/fullmatch/finditer` 返回。

| 方法 | 说明 |
|------|------|
| `group([n])` | 第 n 个捕获组（默认 0 为整体） |
| `groups()` | 全部捕获组 |
| `start([n])` / `end([n])` / `span([n])` | 第 n 组的起止位置（**码点**偏移，可直接切片，与 `str.find`/`len` 一致） |
| `byte_start([n])` / `byte_end([n])` / `byte_span([n])` | 第 n 组的起止位置（**UTF-8 字节**偏移） |
| `__len__()` | 捕获组数量 |

```python
m = re.search("b", "你abc")
m.start(), m.end(), m.span()          # 2, 3, (2, 3)
m.byte_start(), m.byte_end()          # 4, 5
"你abc"[m.start():m.end()]            # "b"
```

## 12. 参数命名空间

由 `argparse` 的 `parse_args()` 返回。

| 方法 | 说明 |
|------|------|
| `get(key[, default])` / `set(key, value)` | 读写选项 |
| `keys()` | 选项名列表 |

```python
args = p.parse_args()
args.name          # 属性访问
args.get("name")
```

## 13. 生成器与迭代器

- 生成器由含 `yield` 的函数调用产生，可通过 `for` 迭代或由 `await` 驱动到完成。
- 迭代器由 `iter()`、`map()`、`filter()`、`zip()`、`enumerate()`、`reversed()` 及部分容器方法返回，用 `next(it)` 取下一项，耗尽时抛 `StopIteration`。

## 14. 用户定义类型

实例可通过 `class`（或运行时 `type(name, bases, dict)`）定义属性与方法；`__init__` 在构造时调用；`__add__`、`__eq__` 等特殊方法用于运算符重载；`__len__` 供 `len()` 调用。

**属性元表**：`@route` / `@inject` / `@serialize` / `@meta` / `@attr("name", value)` / `@attr(name=value)` 是轻量元数据装饰器，编译期直接写入对象元表（无注解处理器、不改变运行时装饰语义）：

| 属性 | 说明 |
|------|------|
| `f.__attrs__` / `C.__attrs__` | 函数 / 类元数据字典；无参属性值为 `True`，其余属性参数在定义处求值 |
| `C.__field_attrs__` | 类字段元数据：字段名 → 字典（如 `@serialize(skip=True)` → `C.__field_attrs__["password"]`） |
| `C.__method_attrs__` | 方法元数据：方法名 → 字典；`extend` 扩展方法的元数据一并合并 |
| `instance.__attrs__` / `bound.__attrs__` | 实例与绑定方法自动转发到类 / 函数元表 |

元表键不得使用 `__x__` 形式的内建特殊名；同一目标重复声明同一键、`extend` 方法重名等冲突编译期报 `编译期展开冲突：…` 并定位到行。`dir()` 可见上述特殊属性名。语法见 [语言参考 §5.4](LANGUAGE.md#54-装饰器)，`xen help attr` 可查用法。

## 15. 模块对象

由 `import` 得到的模块对象可通过属性访问其顶层绑定，也可反射读写：

| 操作 | 说明 |
|------|------|
| `mod.name` / `getattr(mod, "name")` | 读取常量、函数、类、interface、concept、类型别名等；`from mod import *` 按 `__all__`（缺省跳过 `_` 开头） |
| `dir(mod)` | 列出模块导出面名字 |
| `mod.name = v` / `setattr(mod, "name", v)` | 写入模块全局 |
| `mod.__name__` / `mod.__file__` | 模块名与源文件路径（内置模块无 `__file__`） |

方法表的注册方式见 [对象模型实现](../Achieve/OBJECTS.md)。

## 16. 类型描述串与泛型检查

类型注解在运行时以描述串形式保存（`__annotations__` 与 `type X = ...` 的绑定值），`satisfies` / `as` / `instanceof` 按描述串做检查：

| 写法 | 规范化描述串 | 运行时检查 |
|------|--------------|------------|
| `Frag[]`、`list[Frag]`、`list<Frag>` | `list<Frag>` | 值为 `list`，且每个元素满足 `Frag` |
| `unknown[]` | `list<unknown>` | 值为 `list`（`unknown` 任意值均满足） |
| `Frag[][]` | `list<list<Frag>>` | 每个元素本身也满足 `Frag[]`；空容器恒满足 |
| `dict[str, int]` | `dict<str, int>` | 值为 `dict`，逐键/值检查 |
| `tuple[int, str]` | `tuple<int, str>` | 值为 `tuple`，长度与各位置匹配；单参数按同质元组 |
| `set[int]` | `set<int>` | 值为 `set`，逐元素检查 |
| `Box<int>`（自定义类） | `Box<int>` | 擦除类型实参，按基类型 `Box` 检查 |

`unknown` / `any` 是顶端类型，任意值均满足；`type A = unknown` 运行时绑定描述串 `"unknown"`。数组简写与方括号泛型都只是解析期语法糖，编译器统一改写为 `list<T>` / `dict<K, V>` 等规范形式。
