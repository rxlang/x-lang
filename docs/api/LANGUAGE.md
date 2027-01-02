# 语言参考

本文档描述 x-lang 程序的语法与语义。仅描述语言层面，不含实现细节。

## 1. 词法

### 1.1 注释与缩进

```python
# 单行注释，直到行尾

if True:
    print("缩进用若干空格表示（不支持 tab）")
    if True:
        print("同一代码块内的缩进必须一致")
```

块由缩进划分，进入块产生 `INDENT`，离开块产生 `DEDENT`。

### 1.2 标识符与关键字

标识符由 ASCII 字母或下划线开头，后续只允许 ASCII 字母、数字与下划线（`[A-Za-z_][A-Za-z0-9_]*`）。**中文等非 ASCII 字符不能用作标识符、属性名或字段名**，编译时报「不支持的字符 '…'（U+XXXX）：标识符仅支持 ASCII 字母、数字与下划线」；字符串、注释与输出文本不受此限。属性名同样必须是 ASCII 标识符。

关键字：

```text
import from def class interface enum
if elif else for while in is not and or
pass break continue return yield lambda match case
global nonlocal assert True False None Object as
async await go defer select chan implements
satisfies instanceof switch concept constexpr
try except finally raise with del
xen_cmd
```

上下文关键字（**不是保留字**，仅在语句起始的对应形式生效，可在变量/参数/字段/方法名/属性键/标签等标识符位置继续使用）：

- `macro name(...):` —— 宏定义（区别于 `macro(...)` 调用、`macro = ...` 赋值）；
- `extend Type:` —— 扩展方法块（区别于 `extend = ...`、`extend.foo()`、`extend(1)` 与标签 `extend:`）。

### 1.3 数字

```python
42          # 十进制
1_000       # 下划线分隔
0xFF        # 十六进制
0o17        # 八进制
0b1010      # 二进制
3.14        # 浮点
.5          # 浮点
1e10        # 科学计数
```

### 1.4 字符串

```python
a = "双引号"
b = '单引号'
c = """三引号
多行字符串"""
d = r"\d+"                      # 原始串，不转义
e = f"Hello, {name}! {1+2}"     # 插值串，{} 内为表达式
g = rf"\d+={n}"                 # 原始插值串（rf / fr 均可）
h = `反引号字符串`               # 第三种引号：普通字符串，不是 shell 调用
t = `id-${string}`              # 含 ${...} 时是模板字面量类型（见类型系统）
```

支持常见转义：`\n`、`\t`、`\r`、`\\`、`\"`、`\'` 等。字符串按 UTF-8 Unicode 字符计长、下标与切片（`len("你好") == 2`、`"你好世界"[::-1] == "界世好你"`）；`bytearray` / `bytes` 按字节语义。

反引号字符串与单/双引号同为字符串字面量，只是第三种引号写法；**它不是 shell 调用，也不做命令替换**。反引号内不做 `{}` 插值；当内容含 `${...}` 时按模板字面量类型处理（如 ``q: `id-${string}` = "id-1"``），在表达式位置求值为类型描述串；`${` 缺少匹配 `}` 时编译错误定位在 `${` 所在行列（报「插值未闭合」）。普通单/双引号字符串中的 `${` 是普通文本，原样保留、不触发插值——插值只有 `f"..."` / `rf"..."` 的 `{}` 形式。

### 1.5 字面量容器

```python
lst = [1, 2, 3]
tup = (1, 2)
one = (1,)          # 单元素元组
st = {1, 2, 3}
d = {"a": 1, "b": 2}
obj = Object { name: "test", nested: [1, 2] }
```

## 2. 数据类型

| 类型 | 说明 | 示例 |
|------|------|------|
| `int` | 64 位有符号整数 | `42`、`-7` |
| `float` | 双精度浮点 | `3.14` |
| `bool` | 布尔 | `True`、`False` |
| `NoneType` | 空值 | `None` |
| `str` | 字符串 | `"abc"` |
| `list` | 列表（可变） | `[1, 2]` |
| `tuple` | 元组（不可变） | `(1, 2)` |
| `set` | 集合 | `{1, 2}` |
| `dict` | 字典（键顺序不承诺） | `{"a": 1}` |
| `range` | 整数序列 | `range(5)`、`range(1, 10, 2)` |
| `bytearray` | 字节数组（可变，元素 `0..255`） | `bytearray(8)`、`bytearray("hi")` |
| `bytes` | 字节序列（不可变） | `bytes([65, 66])` |

用 `type(x)` 获取类型对象（`str(type(x))` 形如 `"<class 'int'>"`，`type(x).__name__` 为短名 `"int"`），`typeof x` 直接返回短名字符串（`"int"`），`isinstance(x, T)` 判断类型。

## 3. 运算符与优先级

从高到低：

| 优先级 | 运算符 |
|--------|--------|
| 后缀 | `a[i]`、`a[i:j]`、`a.attr`、`a?.attr`（None 安全属性访问，接收者缺失/为 None 时求值为 None）、`f(...)` |
| 幂 | `**`（右结合） |
| 一元 | `+x` `-x` `~x` `not x` |
| 乘除 | `*` `/` `//` `%` |
| 加减 | `+` `-` |
| 移位 | `<<` `>>` |
| 位与 | `&` |
| 位异或 | `^` |
| 位或 | `\|` |
| 比较 | `==` `!=` `<` `<=` `>` `>=` `is` `is not` `in` `not in`（支持链式比较 `0 <= x < 10`，中间值只求值一次） |
| 布尔与 | `and` |
| 空值合并 | `??`（左值为 None 时取右值，否则取左值，右值短路求值） |
| 布尔或 | `or` |
| 条件/λ | `x if cond else y`、`lambda ...: ...` |

增强赋值：`+=`、`-=`、`*=`、`/=`、`//=`、`%=`、`**=`、`<<=`、`>>=`、`&=`、`^=`、`|=`。

**切片**：`a[lower:upper:step]`，各部分可省略；`a[::-1]` 反转，`a[1:]` 取尾部。

**可选链**：`?.` 用于属性/方法，`?[`（或 `?.[`）用于下标，`?(` 用于调用；接收者为 `None`（或链路已短路）时整条链求值为 `None`，后续后缀不再求值：

```python
cfg?.server?.port              # None 或缺失时得到 None，不抛异常
d?["a"]?["b"]
handler?(1, 2)                 # handler 为 None 时返回 None
```

**空值合并**：`a ?? b` 仅在 `a` 为 `None` 时求值并返回 `b`（`0`、`False`、`""`、空容器都不触发）；可链式书写（`a ?? b ?? c` 取首个非 `None`），右操作数短路（左侧非 `None` 时不求值），优先级低于 `or`、高于 `as` 与条件表达式。

```python
port = cfg ?? 8080             # cfg 为 None 才用默认值
name = a ?? b ?? "anonymous"
```

**字典展开**：字面量 `{**d1, "k": v, **d2}` 按书写顺序合并字典，后面的同名键覆盖前面的；来源字典不被修改。

```python
base = {"host": "localhost", "port": 80}
cfg = {**base, "port": 8080}   # {"host": "localhost", "port": 8080}
```

## 4. 语句

### 4.1 赋值

```python
x = 1
d = {"a": 1, **other, "b": 2}   # 字典展开（后面的键覆盖前面的同名键）
a, b = 1, 2              # 序列解包
x: int = 42              # 带注解
x += 1
lst[0] = 9
obj.field = "value"
```

### 4.2 条件与循环

```python
if x > 10:
    print("big")
elif x > 5:
    print("medium")
else:
    print("small")

for i in range(10):
    if i == 3: continue
    if i == 8: break
    print(i)

while n > 0:
    n -= 1
```

**循环 `else`**：循环体未被 `break` 中断时执行 `else` 分支（与 Python 一致）。

```python
for x in items:
    if x == target:
        break
else:
    print("not found")   # 仅在循环正常结束时执行
```

**标签 break**：

```python
outer:
    for i in range(10):
        for j in range(10):
            if i * j == 6:
                break outer    # 跳出外层循环
```

### 4.3 模式匹配

```python
match value:
    case 1:
        print("one")
    case [a, b]:
        print(a, b)
    case {"key": k}:
        print(k)
    case {"a": v, **rest}:
        print(v, rest)        # rest 为除 "a" 外的剩余键（新字典）
    case Point(x=0, y=y):
        print(y)
    case [1, 2] | [3, 4]:
        print("or")
    case other:
        print(other)
```

支持值模式、单例模式、序列模式（同时匹配 list 与 tuple）、映射模式、类模式、`as` 绑定、`|` 或模式、通配符 `_`。

**映射剩余模式**：`case {"a": v, **rest}` 把除已列出键之外的其余键值收集进新字典 `rest`（不修改原字典；需要目标也是 dict）。

**类模式**：`case Point(x=0, y=yy)` 按属性名匹配（先 `isinstance` 检查，再取属性比对）；
`case Point(x, y)` 中的 `x` / `y` 同样是属性名，匹配成功后把属性值绑定到同名变量。
字面量位置参数（`case Point(1, 2)`）按类 `__init__` 形参顺序推导的 `__match_args__` 依次取属性比对；
`__match_args__` 缺失或长度不足时该 case 不匹配并回落到后续 case（不抛异常）。

**`as` 绑定**：`case [a, b] as pair:` 先按内部模式匹配，再把被匹配对象整体绑定到 `pair`。

### 4.4 switch

```python
switch x:
    case 1:
        return "one"
    case 2, 3:
        return "two or three"
    case "str":
        return "string"
    default:
        return "other"
```

### 4.5 删除（del）

```python
del g                    # 删除全局变量，之后再访问 → NameError
del obj.field            # 删除实例属性 / 模块属性 / 类属性或方法
del d["k"]               # 删除字典键，键不存在 → KeyError
del lst[0]               # 删除列表元素，越界 → IndexError
del lst[1:3]             # 切片删除（支持步长 del lst[::2]）
del a, b[0]              # 一次删多个目标，从左到右
```

规则：

- 属性删除走 `delAttr`：实例属性、模块属性、类属性/方法都能删；删不到抛 `AttributeError`。
- 下标删除走 `delIndex`：列表（下标/切片）、字典；自定义类型实现 `__delitem__(self, k)` 即可支持 `del obj[k]`。
- 名字删除作用于**全局绑定**（模块级变量）：删掉后再读该名字按 `NameError` 处理。
- 局部变量同样支持 `del`：删除后该槽位回到未绑定状态，再次读取抛 `UnboundLocalError`（带变量名与行号）。
- 闭包捕获的局部变量（Cell）不支持 `del`，由编译期拒绝。
- 内建 `delattr(obj, "name")` 与 `del obj.name` 完全等价。

### 4.6 断言与作用域

读取尚未赋值的局部变量不会得到 `None`，而是抛 `UnboundLocalError`（`NameError` 子类），消息包含变量名与出错行号；解释器与 JIT 行为一致。常见触发：函数内先引用后赋值（`g = g + 1`）、分支未覆盖、`del` 之后再次读取。

```python
assert x >= 0, "x must be non-negative"   # 失败抛 AssertionError（可捕获）

g = 0
def f():
    global g
    g = 1

def outer():
    c = 0
    def inner():
        nonlocal c
        c += 1
    return inner
```

### 4.7 注册全局指令（xen_cmd）

`xen_cmd` 把一段脚本注册成 **全局** 的 xen 指令 —— 不需要写 C++ 扩展，也不受项目目录限制，注册后在任意目录都能用 `xen <name>` 调用。

```python
xen_cmd "hello" "打招呼":
    print("hello")
```

| 位置 | 含义 |
|------|------|
| `"hello"` | 指令名（字符串字面量，必填）。不能含空格、斜杠 |
| `"打招呼"` | 说明文本（字符串字面量，可选），显示在 `xen cmd list` 里 |
| 缩进块 | 指令体。执行 `xen hello` 时运行 |

指令体里可以拿到：

| 名字 | 内容 |
|------|------|
| `args` | 指令名之后的参数列表（`xen hello a b` → `["a", "b"]`） |
| `sys.argv` | 完整命令行（`argv[0]` 是指令名本身） |

**执行时机**：脚本每运行一次，就把指令写进全局指令表（`$X_HOME/cmds.json`）：

```bash
$ xen run tools/hello.x
已注册全局指令 xen hello → /abs/path/tools/hello.x

$ xen hello world          # 任意目录
hello
```

- **注册是全局副作用**：`xen run` 会写 `$X_HOME/cmds.json`（默认 `~/.x/cmds.json`）。
- `xen cmd list` 列出全部注册指令（C++ 扩展与脚本指令同表），`xen cmd remove <name>` 移除。
- `xen <name>` 派发时，脚本的**顶层代码也会执行**（与 `xen run` 一致），指令体在顶层之后跑；此时 `__name__` 为**指令名**而非 `"__main__"`，因此脚本里的 `if __name__ == "__main__": main()` 保护块不会与指令体重复执行（顶层其余代码、import 与 `xen_cmd` 注册语句照常执行）。
- `xen_cmd` 只能写在模块顶层；写在函数里是编译错误。

## 5. 函数

### 5.1 定义与调用

```python
def greet(name: str = "world", n: int = 3) -> str:
    """返回问候语"""
    return f"Hello, {name}!" * n

greet()
greet("Alice")
greet(name="Bob", n=2)
```

```python
def f(*args, **kwargs):   # 可变位置/关键字参数
    ...
```

- `*args` 收集多余位置参数，打包为**元组**（没有多余实参时是空元组）；
- `**kwargs` 收集未被形参命中的关键字参数，装进**字典**；
- 两者都只能出现在参数列表末尾；另支持带默认值的仅关键字参数 `def f(a, *, k=1)`（`*` 之后的形参只能用关键字传，必须带默认值；必填的 `def f(a, *, k)` 暂不支持，编译期会拒绝）。

### 5.2 lambda 与闭包

```python
f = lambda a, b=2: a + b

def counter():
    n = 0
    def inc():
        nonlocal n
        n += 1
        return n
    return inc
```

### 5.3 生成器

```python
def gen():
    yield 1
    yield 2
    yield 3

for v in gen():
    print(v)
```

### 5.4 装饰器

```python
@decorator
@decorator2(arg=1)
def f():
    ...
```

装饰器在定义时应用于函数，参数形式与调用一致。

**属性元表**：`@route` / `@inject` / `@serialize` / `@meta` / `@attr("name", value)` / `@attr(name=value)` 是轻量元数据装饰器，不进运行时装饰链，而是写入对象元表：函数与类读 `__attrs__`，类字段读 `__field_attrs__`（字段名→字典），方法读 `__method_attrs__`（方法名→字典；`extend` 扩展方法一并合并）。无参属性值为 `True`，其余属性参数在定义处求值；实例与绑定方法自动转发到类 / 函数的元表。元表键不得使用 `__x__` 形式的内建特殊名，同一目标上同一键不得重复声明（否则报 `编译期展开冲突：…`）。其余装饰器仍按原文法在定义时运行时应用。（`xen help attr` / `xen help conflict`）

### 5.5 推导式与生成器表达式

```python
squares = [x*x for x in range(5)]
evens   = [x for x in range(10) if x % 2 == 0]
uniq    = {x for x in [1, 1, 2]}
mapping = {k: k*2 for k in [1, 2, 3]}
```

生成器表达式（惰性，不建中间容器）：

```python
total = sum(x * x for x in range(10))         # 裸生成器表达式作为唯一实参
first = next(x for x in items if x > 0)       # 与 next 配合，按需计算
lines = (ln.strip() for ln in text.split("\n"))   # 加括号形式，可反复迭代
ok    = any(x > 3 for x in values)            # 短路：命中即停
```

规则：

- `f(x for x in y)` 中生成器表达式必须是**唯一实参**；多个参数要加括号：`f((x for x in y), z)`。
- 编译为一个零参生成器函数并立即调用，`for`/`if` 子句逐层展开，最内层 `yield` 元素：
  因此 `any`/`all`/`next` 能真正短路，生成器也可以只被消费一部分。
- 生成器表达式**自成作用域**，循环变量不泄漏到外层（列表/集合/字典推导式沿用既有行为：与外层共用作用域）。

### 5.6 编译期卫生宏（macro）

```python
macro swap(a, b):
    tmp = a
    a = b
    b = tmp

macro twice(v):
    return v + v

x = 1; y = 2; tmp = 99
swap(x, y)            # x == 2, y == 1, 调用点的 tmp 仍为 99
twice(twice(3))       # 12
```

- 宏在**编译期**做 AST → AST 展开（先于作用域分析），自身不产生运行时绑定（`dir()` 不可见）。
- 语句宏按语句序列展开；宏体为单条 `return expr` 时作为表达式宏。
- **卫生性**：宏体内新绑定的本地名（赋值、循环变量、内层 def/class 等）会重命名为唯一名字，不污染调用点同名变量；形参替换为调用点实参表达式，在调用点作用域求值。
- 宏可调用其它宏，但**禁止直接或间接递归**（编译期报错）；展开深度上限 16。不支持循环/条件生成代码（不做图灵完备宏系统）。
- 宏定义重复、参数个数不符、表达式位置用了语句宏、递归/超深展开均报 `编译期展开冲突：…`，定位到具体行。（`xen help macro` / `xen help conflict`）

## 6. 面向对象

### 6.1 类与继承

```python
class Animal:
    species = "unknown"

    def __init__(self, name: str, legs: int = 4):
        self.name = name
        self.legs = legs

    def speak(self) -> str:
        return f"{self.name} speaks"

class Dog(Animal):
    def speak(self):
        return "woof"
```

#### super()

`super()` 在子类方法里调用父类实现，编译期被改写为 `Base.method(self, ...)`，
没有运行时开销：

```python
class Puppy(Dog):
    def __init__(self, name, breed):
        super().__init__(name)        # 父类构造
        self.breed = breed
    def speak(self):
        return super().speak() + " (baby)"
```

| 形式 | 说明 |
|------|------|
| `super().method(...)` | 目标类 = 直接基类（`class C(Base)` 的第一个基类） |
| `super(Base, self).method(...)` | 显式指定基类与实例，嵌套函数内使用此形式 |
| `super().__init__(msg)` | 异常子类同样可用（基类异常类提供兼容的 `__init__`） |

限制：只按**直接基类**查找（不做 C3 线性化）；多继承请显式写 `Base.method(self, ...)`；
`super()` 只能直接写在方法体内。

### 6.2 接口与实现检查

```python
interface Shape:
    def area(self) -> float:
        pass

class Circle(Shape):
    def area(self):
        return 3.14
```

`class C implements Interface:` 会在编译期检查接口方法是否齐全，缺失则报编译错误；
括号形式的 `class C(Interface):` 只建立基类继承与反射元数据（`C.__bases__` / `interfaces`），
不做方法齐全的编译期检查。

### 6.3 枚举

```python
enum Color:
    RED = 1
    GREEN
    BLUE = 3
```

### 6.4 运算符重载

```python
class Vec:
    def __init__(self, x, y):
        self.x, self.y = x, y
    def __add__(self, other):
        return Vec(self.x + other.x, self.y + other.y)
    def __eq__(self, other):
        return self.x == other.x and self.y == other.y
```

### 6.5 参数属性

```python
class PBox:
    def __init__(self, private id: int, public name: str):
        pass        # id、name 自动赋值为 self.id、self.name
```

### 6.6 动态建类（type 三参）

`type(name, bases, namespace)` 在运行时创建新类，等价于 `class` 语句：

```python
def greet(self):
    return "hi " + self.name

C = type("C", (object,), {"greet": greet, "kind": "demo"})
c = C()
c.name = "bob"
c.greet()            # "hi bob"
isinstance(c, C)     # True
D = type("D", (C,), {})
issubclass(D, C)     # True
```

- `name` 须为字符串，`bases` 为基类元组或列表（元素须为类或 `object`），`namespace` 为字典（函数值成为方法，其余成为类属性）；参数不合法抛 `TypeError`；
- 与 `class` 语句一致，从 `__init__` 形参推导 `__match_args__` 供类模式位置参数使用；
- `type(x)` 单参形式仍返回对象类型；`issubclass` 参数不是类时抛 `TypeError`（`issubclass(C, (A, B))` 支持类元组）。

### 6.7 扩展方法（extend）与 UFCS

```python
class Point:
    def __init__(self, x, y):
        self.x = x; self.y = y

extend Point:
    def norm2(self):
        return self.x * self.x + self.y * self.y

extend str:
    def shout(self):
        return self + "!"

p = Point(3, 4)
p.norm2()             # 25
f = p.norm2; f()      # 25（绑定方法）
"hi".shout()          # "hi!"
```

- `extend Type:` 块内只能定义 `def` 方法；按**类型 id** 注册进方法槽（内建类型与用户类均支持，子类实例继承基类扩展方法），调用按整数 uid + 类型 id O(1) 命中，不扫字符串。
- 扩展方法可带轻量属性装饰器，元数据合并进 `Type.__method_attrs__`。
- 冲突诊断：同一目标类型重复注册同名扩展方法，或与已有类方法（含基类）/ 内建方法同名时，编译期报 `编译期展开冲突：…` 并定位到行，不静默覆盖；编译期无法解析目标类型时（如 `type()` 动态构造的类）运行期拒绝覆盖并抛出 `扩展方法冲突`。
- **UFCS**：若模块顶层存在函数 `f`，调用 `x.f(a)` 编译期标记为方法槽优先的调用：对象有同名方法（类方法 / `extend` 槽 / 内建方法）时按方法调用，否则回退为 `f(x, a)`。例如 `set.add`、`cordis.Context.plugin` 不会被顶层同名函数遮蔽；`*args` 展开路径保持普通方法派发。（`xen help extend` / `xen help ufcs` / `xen help conflict`）

## 7. 类型系统

```python
x: int = 42
z: int | string = 1              # 联合类型
frags: Frag[] = []               # 数组简写，等价 list<Frag>
named: list[Frag] = []           # 方括号泛型，等价 list<Frag>
loose: unknown[] = []            # 等价 list<unknown>
grid: dict[str, list[Frag]] = {} # 方括号泛型可嵌套
maybe: Frag? = None              # 可空

def identity<T>(value: T) -> T:  # 泛型
    return value

s = 42 as string                 # 转换
t = 42 satisfies int             # 运行时满足检查
b = obj instanceof MyClass       # 类型判断
u = typeof 42                    # 类型查询 → "int"
n = value!                       # 非空断言

type MyInt = int                 # 类型别名（编译期展开 + 运行时绑定，可当类型对象使用）
constexpr LIMIT = 10 * 10        # 编译期常量

concept Numeric:
    def check(x) -> bool:
        pass
def f<T: Numeric>(x: T) -> T:
    return x
```

**泛型注解写法（数组与方括号泛型）**：`Frag[]`（数组后缀）与 `list[Frag]`、`list<Frag>` 三种写法等价，后缀可叠加（`Frag[][]` ≡ `list<list<Frag>>`、`(Frag | int)[]` ≡ `list<Frag | int>`）；`dict[str, list[Frag]]`、`tuple[int, str]`、`set[int]` 同理。注解元数据（`__annotations__`）、类型描述串与错误文案中统一规范化为 `list<Frag>` 形式；`type Frags = Frag[]` 的运行时绑定也是该描述串。`satisfies` / `as` / `instanceof` 对泛型做运行时检查：`list` / `set` 逐元素、`dict` 逐键值、`tuple` 逐位置（单参数按同质元组），空容器满足任意元素类型；`unknown` / `any` 为顶端类型、任意值均满足，`unknown[]` 即任意列表；自定义泛型类（如 `Box<int>`）运行时无类型实参，擦除后按基类型检查。注解本身仍是运行时约束描述而非静态推导。

类型注解、泛型参数、接口列表作为元数据保留，可用于反射。`concept` 同时在运行时创建概念类型对象，`isinstance(x, C)` 会按概念声明的方法集做结构化检查。带约束的泛型函数 `def f<T: C>(x: T)` 在调用时校验实参：内置标量/容器类型宽松通过，自定义类型须具备概念要求的方法，否则抛 `TypeError`。`as`、`satisfies`、`instanceof`、`typeof`、`!` 在运行时求值。

类型别名在模块中同样有运行时绑定：`MyInt(5)`、`isinstance(x, MyInt)` 可用，`import`/`dir`/`getattr` 可见；模块运行时命名空间中的 `concept` 同样可经 `dir(mod)`/`getattr(mod, "ConceptName")` 枚举。

x-lang 是动态语言，类型系统的定位是**运行时约束检查**而非静态类型推导。

## 8. 模块与导入

```python
import os
import os.path as osp
import math as m
from sys import argv
from os import getcwd, listdir

print(os.getcwd(), osp.join("a", "b"), argv, m.sqrt(4))
```

- 内置模块（45 个模块名 = 43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名）：`sys`、`os`（含 `os.path`）、`system`、`math`、`json`、`time`、`random`、`re`、`argparse`、`ast`、`tokenize`、`hashlib`、`base64`、`binascii`、`uuid`、`urllib`、`urllib.parse`、`struct`、`csv`、`pathlib`、`collections`、`itertools`、`functools`、`statistics`、`heapq`、`bisect`、`string`、`textwrap`、`datetime`、`shutil`、`sql`、`registry`、`cmd`、`peg`、`quote`、`cordis`、`util`、`proxy`、`buildgraph`、`incremental`、`sourcemap`、`fiso`、`socket`、`openssl`
- 文件模块：`import mymodule` 会在当前目录（及编译搜索目录）查找 `mymodule.x`
- 包模块：未命中内置与源码时，依次查「内嵌包 → 项目 `.x/module/` → 全局 `~/.x/module/`」
- `from` 导入的名单可以用括号包裹并跨行书写（允许尾逗号与 `as` 别名）：

```python
from sandbox import (Game, WALL, DOOR,
                     EXTRACT, ENTRY,)        # 尾逗号可有可无
from sandbox import Game as G
```

支持 `from m import *`：按模块 `__all__` 列表导出，无 `__all__` 时导出所有不以 `_` 开头的顶层名字。

**相对导入**：支持包内相对导入与目录包（带 `__init__.x` 的目录）：

```python
from . import sibling        # 同包模块
from .sibling import fn      # 同包模块的名字
from ..pkg import mod        # 上级包
import .sibling as s         # 相对 import 形式
```

**导出面 `__all__`**：模块定义 `__all__ = ["name", ...]` 时，`from m import *` 与包导出扫描以 `__all__` 为准；未定义时导出所有不以 `_` 开头的顶层绑定。

**目录包与命名空间包**：目录下存在 `__init__.x` 时为常规包（`import pkg` 执行 `__init__.x`，`pkg.a` 对应 `pkg/a.x` 或 `pkg/a/__init__.x`）；目录存在但无 `__init__.x` 时为命名空间包（`import ns.n1` 直接挂接子模块）。点路径 `import pkg.a` 会把顶层包名 `pkg` 绑进当前作用域，并通过属性访问子模块；`from pkg.sub import deep` 直接绑定子模块。

**Swift 风格选择性 import**：`import [import-kind] 模块名.符号名` 只从指定模块引入一个声明符号（绑定到当前作用域，不绑定模块命名空间），并校验符号的实际声明种类与 `import-kind` 一致；支持 `as` 别名与多级模块路径（最后一段是符号，前面是模块名）：

```python
import class demo.Box        # 等价于只从 demo 取类 Box
import func math.sqrt
import var config.VERSION as V
import enum modes.Color      # 只取 modes 模块的枚举 Color
import func os.path.join     # 多级路径：模块 os.path，符号 join
```

`import-kind` 取值：`class` `struct` `enum` `protocol` `interface` `concept` `func` `var` `let` `typealias`。
x-lang 的映射：`struct` 对应普通 `class`；`protocol` 接受 `interface` 与 `concept`（`interface`/`concept` 精确匹配各自的声明）；`typealias` 接受类型对象或类型名；`var`/`let` 接受非类/非函数的绑定值。种类不符或符号不存在时抛 `ImportError`。

**歧义规则**：`import [import-kind]` 后面若没有 `模块名.符号名`（例如换行、分号、逗号结尾，或跟的是 `.`、`as`、`模块名` 而未形成双段点路径），则把它当作导入名为该 `import-kind` 的包——因此 `import struct` 导入内置 `struct` 模块，`import class` 导入名为 `class` 的包，`import class as c` 同样按包别名导入。分号分隔/结尾照常支持：`import struct; import class _mod.Widget; x = 1`。

**循环导入**：模块首次导入时先登记占位模块再执行模块体，双方可在函数体内互相访问对方已完成的绑定。

**模块自省**：`dir(mod)` / `getattr(mod, name)` 可枚举和读取模块中的常量、函数、类、interface、concept 与类型别名。

### 8.1 包与 import 2：导出面与冲突检查

包（`.xe` 安装或内嵌）的导出面由模块的 `src/export.x` 决定：**顶层绑定即导出**，
支持函数、类、接口、boxing 类与常量。

```python
# 模块 demo 的 src/export.x
VERSION = "1.0.0"          # 常量

class Box(Integer):       # boxing（基类为 Integer/Double/Boolean/String）
    pass

interface Greeter:
    def greet(name)

def hello(name):          # 函数
    return "hello " + name
```

```python
# 使用方
from demo import hello, VERSION, Box
import demo as d          # 或整模块导入

assert hello("x") == "hello x"
assert VERSION == "1.0.0"
assert isinstance(Box(7), Box)
```

命名冲突**在编译期直接报错**，不做静默覆盖：

| 场景 | 结果 |
|------|------|
| `export.x` 内两个顶层绑定同名 | 编译错误「导出名冲突」 |
| 作用域已有 `hello`，再 `from demo import hello` | 编译错误「导入名冲突」 |

冲突检查的作用域规则与语言本身一致：函数/类/接口体开新作用域（形参先登记），
`if`/`try`/`for`/`while`/`with`/`match` 子块与所在作用域同级。

详见 [包机制](PACKAGES.md)。

### 8.2 模块自省：__name__ / __file__

```python
print(__name__)      # 主脚本 "__main__"；被导入的模块为模块名（如 "sandbox"）
print(__file__)      # 该模块自身的源码路径

if __name__ == "__main__":
    main()           # 只有被直接运行时才执行
```

| 场景 | `__name__` | `__file__` |
|------|-----------|-----------|
| `xen run agent.x`（主脚本） | `"__main__"` | `agent.x`（运行时的路径） |
| `import sandbox` | `"sandbox"` | `sandbox.x` 的解析后路径 |
| `import sys`（内置模块） | `"sys"` | 无（读它抛 `NameError`） |
| `xen build` 打包后运行 | 仍是 `"__main__"` | 保留编译时的源路径 |

- 两者都是普通的**模块级全局变量**，可在任意函数/类体内读取；也可以赋值覆盖（`__name__ = "x"`）。
- 这是 `if __name__ == "__main__": main()` 能正常工作的基础：被导入时该条件为假，
  直接运行时为真。
- 打包后的可执行文件里 `__file__` 指向编译时记录的源码路径（不是可执行文件自身）。

### 8.3 全局指令管理（`cmd` 模块）

`xen_cmd` 语句（见 [4.7](#47-注册全局指令xen_cmd)）负责**注册**全局指令；内置 `cmd` 模块负责**管理**它们 —— 读写的是同一张全局注册表（`$X_HOME/cmds.json`），C++ 扩展指令（`xen cmd register`）与 x-lang 脚本指令同表。

```python
import cmd

for c in cmd.list():
    print(c["name"], c["kind"], c["help"])

if cmd.exists("old-tool"):
    cmd.remove("old-tool")
```

| 成员 | 说明 |
|------|------|
| `cmd.list()` | 全部已注册指令：`[{name, help, kind, path}, ...]` |
| `cmd.info(name)` | 单条指令的同结构字典；不存在返回 `None` |
| `cmd.exists(name)` | 是否已注册 |
| `cmd.remove(name)` | 移除一条，返回是否成功（`so` 型顺带删掉复制过去的 `.so`） |
| `cmd.registry_path()` | 注册表文件路径 |

`kind` 为 `"so"`（C++ 扩展）或 `"script"`（x-lang 脚本）。CLI 侧的对等命令是 `xen cmd list` / `xen cmd remove`；C++ 扩展侧是扩展 ABI 3 的 `lax_command_*`（见 [扩展文档](EXTENSION.md)）。

## 9. 并发

```python
async def compute(x):
    return x * 2
r = await compute(21)          # 驱动协程到完成

def work(n):
    print(n)

t = go work(1)                 # 新线程执行，返回 Task 句柄
t.join()                       # 等待完成（子线程异常在此重抛）
t.done()                       # 查询是否完成

# 共享可变状态用 Lock 保护
class Counter:
    def __init__(self):
        self.n = 0
        self.lock = Lock()
    def bump(self):
        self.lock.acquire()
        self.n = self.n + 1
        self.lock.release()

ch = make(chan int, 4)         # 缓冲大小为 4 的通道
ch <- 10                       # 发送
v = <-ch                       # 接收
ch.try_send(20)                # 非阻塞发送，成功返回 True
val = ch.try_recv()             # 非阻塞接收：空通道返回 False

def cleanup():
    print("bye")

def run():
    defer cleanup()            # 返回前执行（LIFO）
    return 1
```

`select` 语法见 [特性总览](../FEATURES.md)；通道方法见 [内建类型方法](TYPES.md)。

## 10. 异常处理与回溯

### 10.1 try / except / else / finally

```python
try:
    v = int(text)
except ValueError as e:          # 按类型捕获，e 为异常对象
    print("不是整数:", e)
except (TypeError, KeyError):    # 元组：任一命中即可
    print("类型或键错误")
except:                          # 裸 except：捕获全部
    print("兜底")
else:
    print("仅在无异常时执行")     # 其内部异常不被本 try 捕获
finally:
    print("恒执行")               # 正常 / 异常 / return / break / continue 都会执行
```

| 规则 | 说明 |
|------|------|
| 匹配顺序 | 自上而下，只执行第一个命中的子句 |
| 继承匹配 | `except Exception` 捕获所有；`except ArithmeticError` 可捕获 `ZeroDivisionError` |
| 传播 | 没有匹配的 handler 时异常向外层帧传播，直至被捕获或抵达顶层 |
| 清理 | `finally` 在 `return` / `break` / `continue` 离开 try 时也会执行 |
| 作用域 | `as` 绑定的变量是语句所在的普通变量（不额外建立作用域） |

### 10.2 raise

```python
raise ValueError("坏值")          # 抛出新异常
raise                             # 裸 raise：重新抛出当前异常（仅限 except 内）
raise MyError("自定义")           # 自定义异常类实例
```

内建异常类（均可直接 `except` / `raise`）：

```
Exception ├ ArithmeticError ── ZeroDivisionError / OverflowError
          ├ LookupError ────── IndexError / KeyError
          ├ RuntimeError ───── NotImplementedError / RecursionError
          ├ OSError ────────── IOError
          ├ ValueError ─────── UnicodeError ── UnicodeDecodeError
          ├ NameError ──────── UnboundLocalError
          └ TypeError / AttributeError / AssertionError / ImportError /
            StopIteration / KeyboardInterrupt / SystemExit
```

文本模式下读取非法 UTF-8 抛出 `UnicodeDecodeError`（属 `UnicodeError` / `ValueError`）。

异常对象接口：`str(e)` → 消息、`repr(e)` → `ValueError('坏值')`、
`e.type` / `e.message` / `e.args`、`type(e)` → 异常类、`isinstance(e, ValueError)`。
自定义异常类（继承内建异常）的实例同样提供 `e.type` / `e.message` / `e.args`，
`str(e)` 取其 `message`（不调用自定义 `__str__`），`repr(e)` 返回 `<类名 object>`。

内置的运行时错误（除零、越界、缺键、未定义名、类型错误、断言失败…）与 `raise`
走同一条通路，因此同样可以捕获。

### 10.3 未捕获异常与回溯

未被捕获的异常会终止程序（退出码 1）并打印：

```text
运行时错误: NameError: 名 'strip' 未定义
  ↳ 提示: 管道右侧不是全局函数，写 _.strip()
  1 | print(strip)
    |       ^~~~~
回溯 (最近调用在上):
  File "app.x", line 10, in <module>
```

命中提示表的报错会在错误行下多一行 `↳ 提示: ...`，直接给出对应写法——如上例按出错名字动态生成 `_.strip()`；import-kind 写错会给出正确语句（`kind 是导入筛选器：改成 import func app.ref`）；名义新类型被 `fmap` 会提示「不是容器，取底层值手写 `T(-x.value)`」；中缀运算符（`satisfies` / `as`）被换行拆开时按出错行首词点名并给出 `左 操作符 右` 的写回方式。编译错误同理（如块表达式分支写在一行会提示换行缩进规则）。常见运行时错误也全覆盖：`ZeroDivisionError`（除数保护）、`IndexError`（下标范围）、`KeyError`（`.get()` 兜底）、`TypeError` 不可调用/不可迭代/没有长度（类型能力边界）、`ValueError` 无效字面量（数字格式）、`ImportError` 未知模块（动态建议相近模块名）、`RecursionError`（递归出口）、解包个数不匹配（`*rest`）、`AttributeError`（`dir()` 查属性）。提示文案与匹配规则集中在 `src/error_tips.cpp` 的 `kTips` 表里（表驱动，支持 `{占位}` 从消息提取参数、按出错行上下文动态生成），未命中的报错不加提示行。

运行时错误会按位置表定位到具体列与表达式范围，并打印源码行与 `^~~~` 插入符（单字符错误仅显示 `^`），与 `xen ast --disasm` 的 `; L行:列-行:列` 源码范围、sourcemap 位置表同一口径。

纯运行时错误（不属于任何 x-lang 异常的场景，例如内部错误）打印 `运行时错误: ...`。

### 10.4 with 上下文管理器

```python
with open("data.txt") as f:          # 退出时自动关闭
    text = f.read()

with A() as a, B() as b:             # 多条目：嵌套进入、逆序退出
    ...
```

`with` 按上下文管理器协议执行：

1. 求值上下文表达式得到管理器对象；
2. 调用 `__enter__()`，其返回值绑定给 `as` 目标（无 `as` 时丢弃）；
3. 执行语句体；
4. 无论正常结束、`return`、`break`、`continue` 还是异常，都调用 `__exit__(exc_type, exc, tb)`——
   正常路径参数为 `(None, None, None)`，异常路径为异常类 / 异常对象 / `None`；
5. `__exit__` 返回真值时**吞掉**异常（`with` 语句正常结束），否则异常继续向外传播；
6. `__enter__` 抛异常时不会调用 `__exit__`。

自定义上下文管理器只需实现这两个方法：

```python
class Timer:
    def __enter__(self):
        self.t0 = now()
        return self
    def __exit__(self, et, e, tb):
        print("耗时", now() - self.t0)
        return False        # 不要吞异常
```

内建 `open()` 返回的文件对象支持该协议（`__exit__` 关闭文件，不吞异常）；
`Lock()` 等其它内建对象暂未实现协议，可用 `try/finally` 或手动 `acquire`/`release`。

## 11. 表达式化语法与声明式特性

本节是 Swift / Kotlin / Ruby / F# / Vue 风格特性在 x-lang 中的特化映射：
尽量保留原始语法与语义，落地点都是**语言内核**（词法器、解析器、编译器、VM、内建模块），
而非标准库包。相关用法可查 `xen help unless` / `pipe` / `extension` / `functype` / `app`。

### 11.1 块表达式：if / when / try 都能返回值

`if`、`when`（`match` 的别名）、`try` 作为**表达式**时，取所执行分支的**最后一个表达式语句**的值（访问器与块表达式通用该约定：`ExprStmt` 隐式变为 `return`；显式 `return` 保持不变）。

```python
x = if n > 0:
        a = 10
        a * 2              # 值 = 20（分支最后一个表达式语句）
    elif n == 0:
        0
    else:
        -1

grade = when score:        # when 表达式的分支必须用 case 前缀
    case 90:
        "A"
    case 80:
        "B"
    case _:
        "C"

safe = try:
           int(s)
       except ValueError:
           0
       else:
           "ok"
       finally:
           cleanup()
```

规则与边界：

- `if` 块表达式支持 `elif` 链与可选 `else`；所有分支都未命中且无 `else` 时值为 `None`。
- `when` 表达式**每个分支必须以 `case` 开头**（可带 `if` guard、`as` 绑定、`|` 或模式、通配符 `_`），且至少需要一个 `case`；不写 `case` 会编译报错（`期望块结束，但得到 …`）。`when` 与 `match` 共用模式语义：**精确匹配**（`case 90:` 只匹配 90，不匹配 95）。语句形式的 `when subj:` / `match subj:` 同样要求 `case` 前缀。
- `try` 表达式必须至少有一个 `except` 或 `finally`；`except E as e:` 绑定异常变量，`else:` 在无异常时执行，`finally:` 总执行；`finally` 不改变表达式结果（结果由 `try` / `except` / `else` 分支决定）。
- 块表达式只在**语句级**可用（赋值右侧、函数体、return 等位置）；括号内的 INDENT 被抑制，不能写 `(if c: ... else: ...)` 子表达式。单行三元 `a if c else b` 不受影响，且 `a if c` 缺 `else` 会回退为后缀条件语句（见 11.2）。
- **分支缩进必须同列**：`elif:` / `else:`、`case:`、`except:` / `else:` / `finally:` 必须与对应的 `if:` / `when:` / `try:` **起始行同列缩进**（顶层语句即顶格 0 空格，函数体内则与 `if` 对齐）。缩进多一格会报编译错误 `缩进不匹配：期望 0 空格，得到 2 空格`（数字随起始列变化）；分支体本身仍需相对该关键字再缩进一层。下面的**第一段为错误对照，不可直接运行**，第二段为正确写法：
```python
x = if n > 0:       # 起始行顶格
    "pos"
  else:             # 错：缩进 2 空格 → 缩进不匹配：期望 0 空格，得到 2 空格
    "neg"
```
```python
x = if n > 0:       # 起始行顶格
    "pos"
else:               # 对：与 if 同列（顶格）
    "neg"
```

### 11.2 后缀修饰符：if / unless / while / until

Ruby 风格的语句后缀条件与循环；`unless` 等价 `if not`，`until` 等价 `while not`：

```python
print("ok") if ready
launch() unless done          # = if not done: launch()
tick()   while running
wait()   until ready          # = while not ready: wait()
x += 1 if cond1 unless cond2  # 多个后缀可串联（先 cond1，再 cond2）
```

- `unless` / `until` 也可作普通语句关键字：`unless cond:` / `until cond:` + 缩进块；`unless` 支持 `else:`，`until` 不支持 `else`。
- 后缀修饰的对象是**单条简单语句**（可含分号序列），不支持直接修饰 `if:` / `for:` 等复合块。
- 与三元表达式消歧：语句顶层 `a if c` 缺 `else` 时留给后缀修饰符；带 `else` 则按三元条件表达式 `a if c else b` 解析。推导式等上下文禁用三元与块表达式。

### 11.3 管道运算符 `|>` 与 `_` 占位

`|>` 是左结合的语法糖，按右侧 AST 形态分三种脱糖（解析期完成，左侧只求值一次）：

| 写法 | 脱糖结果 | 说明 |
|------|----------|------|
| `x |> f` | `f(x)` | 右侧是名称/lambda/属性等非调用目标时，左侧作唯一实参 |
| `x |> f(a, b)` | `f(a, b, x)` | 右侧是调用时，**x 追加为最后一个位置参数**（不是首参） |
| `x |> _.upper()` | `(lambda _: _.upper())(x)` | 右侧任何位置含 `_` 占位符时包一层 `lambda(_)`，左侧只求值一次 |

```python
def take(n, xs): return xs[:n]

"  hello " |> _.strip() |> _.upper() # "HELLO"（_.strip() → _.upper()）
"abc" |> _.upper() |> (_ + "!")     # "ABC!"
nums |> sum                         # 正确：sum(nums)
nums |> take(2)                     # = take(2, nums) → [1, 2]（x 追加为尾参）
```

**易错点**：
- `str` / `list` 等类型的方法（`strip`、`upper`、`lower`、`sort` 等）**不是全局函数**，写 `"  hi " |> strip |> upper` 会报 `NameError: 名 'upper' 未定义`；方法调用必须用 `_` 占位：`"  hi " |> _.strip() |> _.upper()`。同样，`reduce` 需 `import functools` 后以 `functools.reduce(...)` 调用，不是全局名。
- `nums |> sum()` 会脱糖成 `sum()(nums)` 而报错；`x |> add(10)` 是 `add(10, x)` 而非 `add(x, 10)`。需要把管道值放在前面时用 `_` 占位：`x |> (_ + 10)`、`nums |> (lambda xs: functools.reduce(lambda a, b: a + b, xs, 0))`（需先 `import functools`）。
- 管道表达式后直接写比较运算符时加括号：`assert (x |> f) == y`。

### 11.4 Swift 属性：计算属性 / 观察器 / 下标 / 属性包装器

类体内支持 Swift 风格属性声明，解析期经 `desugarClassMembers` 脱糖为普通方法（属性读写统一走属性分发，见 11.6 与 `docs/Achieve/OBJECTS.md`）：

```python
class Rect:
    def __init__(self, w, h):
        self.w = w
        self.h = h

    area:                      # 只读计算属性 → __get_area
        get:
            self.w * self.h    # 末表达式隐式返回

    name:                      # 读写计算属性 → __get_name / __set_name
        get:
            return "Rect"
        set(v):
            self.label = v

class Account:
    def __init__(self):
        self.log = []

    balance = 0:               # 存储属性 + 观察器（必须有初值）
        willSet(nv):
            self.log.append("will:" + str(nv))
        didSet(old):
            self.log.append("did:" + str(old))

class Vec:
    def __init__(self):
        self.items = [10, 20, 30]

    subscript(i):              # 直接块 = 只读 get → __getitem__
        self.items[i]

class Bag:
    def __init__(self):
        self.data = {}
    subscript(k):              # get/set 访问器 → __getitem__ / __setitem__
        get:
            return self.data.get(k, None)
        set(v):
            self.data[k] = v
```

精确约定：

- 访问器名与脱糖方法：`get` → `__get_<name>`、`set(v)` → `__set_<name>`、`willSet(nv)` → `__will_<name>`、`didSet(old)` → `__did_<name>`；`subscript` → `__getitem__` / `__setitem__`（`set` 方法参数为下标参数 + 访问器参数）。
- 访问器参数名可自定义，省略时默认值依次为 `set → value`、`willSet → newValue`、`didSet → oldValue`。
- 访问器体内最后一个 `ExprStmt` 隐式转为 `return`；显式 `return` 不受影响。
- 只写 `set` 而不写 `get` 的计算属性，读取时抛 `AttributeError`；只读计算属性（只有 `get`）赋值同样会失败。
- 观察器属性**仍是存储属性**：后端字段为 `self.__<name>_store`，首次读/写时按初值惰性初始化（`if not hasattr(self, "__<name>_store")`）；赋值顺序为 `willSet(new)` → 写后端 → `didSet(old)`；`willSet` / `didSet` 必须提供初值，否则编译报错。
- 下标两种写法：`subscript(i): get: ... set(v): ...` 访问器块，或 `subscript(i): <直接块>`（等价于只读 `get`），下标只支持 `get` / `set`。

**属性包装器**：字段上的非元数据装饰器（即不属于 `@route` / `@inject` / `@serialize` / `@meta` / `@attr` 的装饰器）被识别为包装器；字段替换为惰性构造的包装器实例，读写转发 `wrapper.wrappedValue`：

```python
class Upper:
    def __init__(self, wrappedValue="", tag=""):
        self.stored = wrappedValue
        self.tag = tag
    wrappedValue:
        get:
            return self.stored
        set(v):
            self.stored = v.upper()

class Config:
    @Upper(tag="title")        # 脱糖：self.__title_w = Upper(tag="title", wrappedValue="hello")
    title = "hello"

c = Config()
c.title                        # "hello"
c.title = "world"
c.title                        # "WORLD"（经过包装器 setter）
c.__title_w.tag                # "title"
```

- 包装器实例缓存在 `self.__<name>_w`，每个实例只构造一次；初值以关键字参数 `wrappedValue=初值` 传给包装器构造器，因此包装器类需接受 `wrappedValue` 参数（初值由包装器构造器自行裁剪/校验，不经过 `wrappedValue` setter）。
- **惰性构造发生在首次读**（`__get_<name>`）；若 `__init__` 中首次操作就是写且未先读一次，会因 `self.__<name>_w` 尚未创建而抛 `AttributeError`。处理办法：先读一次触发构造，或不在构造中给包装器字段赋值。
- 包装器属性可再写显式 `get` / `set(v)` 访问器覆盖默认转发；元数据装饰器不会触发包装器逻辑。

### 11.5 类委托 `by`

Kotlin / Dart 风格的接口委托：类头尾部的 `by <self.字段路径>` 把本类与真实基类链中缺失的成员转发给委托对象。

```python
interface Speakable:
    def speak(self, name):
        pass

class Speaker implements Speakable:
    def __init__(self, tag):
        self.tag = tag
    def speak(self, name):
        return self.tag + ": hi " + name

class Manager(Speakable) by self.sp:     # 括号放基类/接口，尾部 by self.<path>
    def __init__(self, sp):
        self.sp = sp

m = Manager(Speaker("A"))
m.speak("bob")                           # "A: hi bob"
isinstance(m, Speakable)                 # True
```

精确约定：

- 语法顺序：`class Name([基类...]) [implements I1, I2] [by self.<路径>]:`；`by` 后**只能是 `self.field` 或 `self.a.b` 路径**，其它表达式在编译期报错（`by 后只能是 self.字段 路径`）。路径被脱糖为类属性 `__delegate__ = ["field", ...]`。
- 属性查找顺序（`loadAttr`）：① 真实成员（自身实例槽 + 非接口基类链，跳过 `interface` stub）→ ② `__get_<name>` 计算属性 → ③ `__delegate__` 逐段解析 `self.<path>` 并在委托对象上查找同名成员（含委托对象的计算属性 getter）→ ④ 全链回退（含接口默认实现）。
- 本类显式定义的方法**优先于**委托对象（覆盖语义），如 `class Loud(Speakable) by self.sp:` 中自定义 `speak` 会覆盖委托。
- 委托转发只发生在**本类与基类链都没有该成员**时：查找顺序是「本类 → 基类链 → 委托对象」，基类定义了同名方法就**不会**转发到委托对象（基类优先）。
- `implements` 后的名字必须是**已定义的 interface**（写成 class 名会报「未找到接口 'X'（需先定义 interface X）」）。
- 赋值（setter）只查找 `__set_<name>` 与实例属性，**不转发到委托对象**；委托仅作用于读取与方法调用。
- 委托路径 `self.<path>` 的解析与转发禁止再次进入委托（防止委托字段未初始化时读取缺失属性触发自引用递归）；因此委托对象自身的链式 `by` 不会 cascading 展开。
- 委托方法中的 `self` 是**委托对象本身**（不是原实例），需要原实例数据时应通过参数传入或在本类覆写。
- `implements` 的编译期"方法齐全"检查对 `by` 委托放行；`isinstance(m, Speakable)` 取决于类声明的继承/接口关系。

### 11.6 函数类型可带接收者（UFCS 调用）

**UFCS（统一函数调用语法）**：`receiver.fn(args)` 在方法槽（`OP_LOAD_METHOD_SOFT`：类方法 / `extend` 扩展槽 / 内建方法，按整数 uid + 类型 id O(1) 命中）未命中时，回退为顶层函数 `fn(receiver, args)`。方法槽始终优先，因此同名方法与顶层函数互不遮蔽；`*args` 展开路径保持普通方法派发。

```python
def shout(s, n):
    return s.upper() + "!" * n

"hi".shout(3)          # "HI!!!" —— 回退 shout("hi", 3)
```

**函数类型注解**（含 Kotlin 接收者形式）与 UFCS 配套，可写在参数、`->` 返回值与 `type` 别名中：

```python
type BinOp = (int, int) -> int          # 规范化 "(int, int) -> int"
type StrOp = str.(int) -> string        # 接收者函数类型，规范化 "str.(int) -> string"
type F = fn(x: int, y: int) -> int      # 显式 fn(...) 前缀，参数标签 name: T 仅作可读提示

def run(f: str.(int) -> string, s: str, n: int) -> string:
    return f(s, n)                       # 接收者函数值仍是普通函数，首参传接收者
```

- `__annotations__` 中统一规范化为 `"(A, B) -> R"` / `"Recv.(A) -> R"`，参数标签会被丢弃，`None` 规范为 `null`。参数列表支持尾逗号。
- `satisfies` / `as` / `instanceof` 对函数类型的检查是**结构化 + arity 检查**：
  - 可调用值包括普通函数、BoundMethod、原生函数、带 `__call__` 的实例；非可调用值一律不满足。
  - 普通字节码函数按**位置参数个数**校验：`expected = len(params) + (接收者 ? 1 : 0)`，要求 `minArgs <= expected <= n_params`（`minArgs = n_params - len(defaults)`）。
  - 默认值、`*args` / `**kwargs` / `FF_KWONLY`、原生函数、BoundMethod、`__call__` 实例采用宽松策略。
  - **不检查参数与返回值的具体类型标注**（`(int) -> str` 只校验「单参可调用」，传入 `(str) -> int` 也会通过）。
- 与联合/可空组合时给函数类型加括号避免歧义：`((int) -> int) | None`；返回联合写作 `(int) -> (int | str)`（返回联合自动加括号）。

### 11.7 类型类：Functor / Applicative / Monad

内建三个**接口类**（`isInterface = true`）与五个组合子，配合 `implements` + `isinstance` 使用：

| 接口 | 约定方法 | 组合子 | 实际分发 |
|------|----------|--------|----------|
| `Functor` | `map(f)` | `fmap(f, box)` | `box.map(f)` |
| `Applicative` | `ap(other)` | `ap(mf, mv)` | `mf.ap(mv)` |
| `Applicative` / `Monad` | 可选 `pure(v)` | `pure(Cls, v)` | `Cls.pure(v)`，否则回退 `Cls(v)` |
| `Monad` | `bind(f)`、`then(f)` | `bind(m, f)` | `m.bind(f)` |
| `Monad` | `then(f)` | `Monad.then_(m, f)` | `m.then(f)` |

```python
class Box implements Functor, Applicative, Monad:
    def __init__(self, v):
        self.v = v
    def map(self, f):
        return Box(f(self.v))
    def ap(self, other):
        return Box(self.v(other.v))
    def bind(self, f):
        return f(self.v)
    def then(self, f):
        return f(self.v)

b = fmap(lambda x: x + 1, Box(1))          # Box(2)
r = bind(Box(5), lambda x: Box(x * 3))     # Box(15)
r = pure(Box, 7)                           # Box(7)
r = Monad.then_(Box(1), lambda x: Box(x + 1))
```

边界：

- `fmap` / `ap` / `bind` / `pure` 是全局内建函数，`then_` **不是全局名**，要写 `Monad.then_(m, f)`（或自定义类的 `.then`）。
- 组合子是**结构化方法分发**（`loadAttr` 查方法），只要对象提供对应方法即可工作，不强制 `implements`；但 `isinstance(x, Monad)` 等接口判断依赖 `implements` 声明。
- `fmap` / `ap` / `bind` / `Monad.then_` / `pure` 均严格要求 2 个位置参数，且 `then_` 走 `then` 方法而非 `bind`。

### 11.8 Vue 响应式原语（语言内核 `app` 模块）

`app` 是**语言内核自带的响应式原语模块**（原生类 + 实例属性分发实现），不是标准库包，不计入 45 个内置模块名。`import class app.*` 是 Swift / Java static import 风格通配导入：把模块内所有不以 `_` 开头的公开符号导入当前作用域，包括函数与类（`Ref` / `Computed` / `Reactive` / `VNode` / `App` 的实际类名分别为 `VueRef` / `VueComputed` / `VueReactive` / `VNode` / `VueApp`）。

```python
import class app.*

n = ref(1)
c = computed(lambda: n.value * 2)
d = reactive({"count": 0})
d.count += 1                           # 点号与下标等价：d["count"] += 1

stop = watch(n, lambda nv, ov: print("changed", nv, ov))
stop2 = watch_effect(lambda: print("n =", n.value))
stop()                                 # 取消订阅
```

公开符号（`app.__all__` 共 13 个）：`ref`、`reactive`、`computed`、`watch`、`watch_effect`、`watchEffect`、`create_app`、`createApp`、`define_model`、`defineModel`、`h`、`is_ref`、`next_tick`，以及类 `Ref`、`Computed`、`Reactive`、`VNode`、`App`。

响应式约定：

- **读时追踪、写时触发**：`ref.value`、`reactive.key`、`computed.value`、模板插值与属性绑定在依赖栈内记录依赖；写入时按依赖键同步触发订阅者与所属 app 重渲染。
- `computed(fn)` 惰性求值 + 脏标记级联；`watch(src, cb)` 的 `src` **只支持 ref / computed**（传 reactive 字典抛 `watch 目前支持 ref/computed 作为 source`），回调收到 `(new, old)`；`watch_effect(fn)` 立即执行一次并收集期间读到的所有依赖。二者都返回 `stop()` 取消函数。
- `is_ref(v)` 判断 ref/computed 类响应值；`define_model(init)` / `defineModel(init)` 是带 `is_model` 标记的 ref，专供组件级 `v-model`。

**组件与模板**：

```python
def make_child():
    m = define_model("")               # 双向绑定模型
    return {"m": m}

parent_state = ref("start")
def make_parent():
    return {"title": parent_state}

a = create_app({
    "setup": make_parent,
    "components": {"MyInput": {"setup": make_child,
                               "template": "<input v-model='m' /><span>{{ m.value }}</span>"}},
    "template": "<div><MyInput v-model='title' /></div>",
})
tree = a.mount("#")                     # 渲染挂载，返回根 VNode
print(a.html)
```

- `create_app(component)` 的 `component` 必须是字典，支持 `setup`、`template`、`components`、`data`；`template` 必填。`setup` 须是**具名函数或 lambda**（字典值里不支持 `def(): ...` 内联语法），返回一个字典作为模板作用域；`setup()` 只执行一次，结果按组件 tag 缓存在 app 上。
- `app.mount(target)` 的 `target` 参数仅作挂载点标注（如 `"#"`），渲染在内存完成；`app.html` 为当前 HTML，`app.tree` 为根 VNode，`app.force_update()` 强制重渲染，`app.__repr__` 为 `<App>...`。
- 模板解析（`parseTpl`）：标签名允许字母/数字/`_`/`-`，支持自闭合 `<input ... />` 与 `<!-- 注释 -->`；属性值支持双引号/单引号/无引号；纯空白文本节点被丢弃；文本中的 `{{ expr }}` 按**表达式模式**（`eval`）求值并 HTML 转义后拼接。模板中的 ref 要写 `.value`，否则 `{{ title }}` 会输出 `<VueRef object>`。
- 指令与绑定：

| 指令/属性 | 语义 |
|-----------|------|
| `{{ expr }}` | 文本插值，表达式求值 + HTML 转义 |
| `:attr` / `v-bind:attr` | 动态绑定单个属性，表达式求值 |
| `v-bind="obj"` | 对象展开，动态绑定多个属性；先于静态/单个动态属性应用 |
| `@evt` / `v-on:evt` | 事件监听，写入 VNode 的 `on_<evt>`（不出现在 HTML）；表达式按**exec 模式**编译，允许赋值 |
| `v-if="expr"` | 为假时节点不渲染；与 `v-for` 同节点时 **v-if 先求值**，不能引用循环变量 |
| `v-for="x in xs"` | 列表迭代，单变量为元素；`(k, v) in xs` 为 `(索引, 元素)`；字典单变量为 value，`(k, v)` 为 `(键, 值)`；迭代目标必须是 list 或 dict |
| `v-model="expr"` | 原生元素绑定 `value` + `on_input`；组件标签与子 `define_model()` ref 双向 wire |

- 其他静态属性按原字符串作为 VNode 属性；`input` / `br` / `img` / `hr` 为 void 标签（自闭合输出 ` />`）。
- 模板表达式使用 **x-lang 语法**（三元写 `a if c else b`，不写 C/JS 的 `c ? a : b`）；普通 `dict` 只能下标 `d["k"]`（不能用 `d.k`），`reactive` 代理才支持点号读键。
- `@evt` 事件处理器捕获**渲染那一刻的 `RenderCtx` 快照**（含 `v-for` 当轮迭代变量）；持有旧 VNode 调 `fire` 会用旧快照，应从当前 `app.tree` 查找节点。
- `v-bind="obj"` 的目标必须是 `dict`（ref 需写 `.value`），普通属性绑定 `:attr` / 插值中的 ref 亦需 `.value`。
- `reactive` 是**键级触发**：`d.key = new_list` 会触发订阅，`d.key.append(...)` 等原地容器变更不会自动通知；需整体写回或改用 `ref(list)` 并写 `items.value = ...`。
- 组件 `v-model` 要求：子 `setup()` 返回的绑定中必须有一个 `define_model()` ref，父模板中的目标表达式必须是 ref/computed；首次 wire 取父目标当前值初始化子模型，之后双向同步且写回前值相等短路（不会形成 fwd/back 回环）；同一 `(modelRef, parentTarget)` 只 wire 一次。
- `h(tag, props=None, children=None)` 构建 VNode；`VNode.fire(event, ...)` 同步调用 `on_<event>` 并刷新所属 app；文本节点在 `children` 中是 `str`，递归查找元素 VNode 需按 `tag` 判断并用 `isinstance(node, VNode)` 过滤。
- `next_tick()` 目前为占位函数（返回 `None`，更新是同步刷新的）；组件暂无 props 机制（数据经 `setup` 闭包或共享 ref 传递）；同一 app 内同 tag 组件共享 `setup` 绑定缓存。
- 字典字面量中的多行模板串需要显式 `+` 拼接（不支持相邻字符串字面量隐式拼接）。

### 11.9 类型扩展与名义新类型（extension / extension type）

两种互补形式（`extension` 是语句起始的上下文关键字，不是保留字，不影响同名标识符）：

**1. 类型扩展块：`extension Foo:` 或 `extension type Foo:`**

Swift 风格重开已有类型，块内支持 `def` 方法、计算属性 `get`/`set(v)`、下标 `subscript`（复用类体脱糖为 `__get_*` / `__set_*` / `__getitem__`）：

```python
extension Point:                      # 或 extension type Point:
    def manhattan(self):
        return self.x + self.y

    dist2:                            # 计算属性：走 __get_dist2 / __set_dist2 分发
        get:
            return self.x * self.x + self.y * self.y
        set(v):
            self.x = v

    subscript(i):                     # 下标：__getitem__ / __setitem__
        get:
            return self.x if i == 0 else self.y

extension str:                        # 内建类型也可扩展方法
    def twice_len(self):
        return len(self) * 2
```

- `looksLikeExtensionDef()` 在语句起始处识别 `extension [type] <Name> ... :`（深度 0 冒号，遇 `=` / `,` / `;` 或换行则让位给其它语法）。
- 用户类成员同时写入 `cls->methods`（属性分发可见）与 `extMethods`；`cls->isBuiltin` 的内建类只写扩展槽。
- 块内只允许 `FunctionDef`（含脱糖出的访问器方法），**不支持新增存储字段**，否则编译报错；对同一类型可多次扩展，同名方法后定义覆盖先定义（与 `extend` 的冲突拒绝策略不同）。
- 与既有 `extend Type:` 的区别：`extend` 按类型 id 注册到方法槽且拒绝同名覆盖，`extension` 写入类方法表、允许计算属性/下标且后定义覆盖先定义。两者可共存。

**2. 名义新类型：`extension type Name = Underlying`**（Scala 3 opaque type / 值类型包装风格）

与 `type X = T`（纯类型别名，编译期展开、无新运行时类型）不同，它生成一个**独立运行时类 `Name`**：

```python
extension type Meters = float

m = Meters(6.0)
m.value                             # 6.0（m.unwrap() 等价）
Meters(m).value                     # 6.0（传入同类型自动解包，幂等构造）
isinstance(m, Meters)               # True；isinstance(6.0, Meters) 为 False（类型隔离）
s = m + Meters(2.0)                 # s 仍是 Meters，s.value == 8.0
(m + 2).value == 8.0                # 与普通标量混合运算亦可（含反向运算）
m < 10 and m == 6.0                 # 比较运算直接作用于底层值，返回 bool
```

- 生成方法集：`__unwrap(self, o)`（同类型解包）、`__init__(self, value)`（幂等解包存入 `self.value`）、`unwrap()`、`__str__` / `__repr__`。
- 算术运算 `+ - * / % ** //`（及 `__radd__` 等反向重载）：先解包操作数，计算后重新包装为 `Name`；比较运算 `__eq__ __ne__ __lt__ __le__ __gt__ __ge__` 直接比较底层值、不包装结果。
- 新类型是真实类，可继续 `extension Meters:` 添加方法与计算属性；底层类型可以是内建类型或其它类型名（如 `extension type Tag = str`）。
- 边界：一元 `-` 不走运行时 dunder 分派（既有规则），请用 `Meters(-m.value)`；`str(obj)` 不回调 `__str__`，需要字符串时用 `.value`。

### 11.10 语言边界速查（错误写法 → 正确写法）

| 场景 | 错误写法 | 正确写法 | 原因 |
|------|----------|----------|------|
| `when` 表达式分支 | `when x: 1: "a"` | `when x: case 1: "a"` | 表达式/语句的 `when` 分支都必须 `case` 前缀 |
| 管道调用目标 | `nums |> sum()` | `nums |> sum` | Call 目标追加尾参，`sum()(nums)` 报错 |
| 管道参数顺序 | `x |> add(10)` 期望 `add(x, 10)` | `x |> (_ + 10)` 或 `add(x, 10)` | `x` 追加为最后一个位置参数 |
| 管道调用对象方法 | `" hi " |> strip |> upper` | `" hi " |> _.strip() |> _.upper()` | 对象方法不是全局函数，直接写名称报 `NameError` |
| 块表达式分支缩进 | `else:` / `case:` / `except:` 缩进多一格 | 与起始 `if:` / `when:` / `try:` 同列（顶层顶格 0 空格） | 报 `缩进不匹配：期望 0 空格，得到 2 空格`（数字随起始列变化） |
| 字典内 setup | `"setup": def(): return {...}` | `"setup": make`（具名函数或 lambda） | 字典值中不支持内联 `def():` 语法 |
| 模板插值 ref | `<div>{{ title }}</div>` | `<div>{{ title.value }}</div>` | 模板不对 ref 自动拆箱，输出 `<VueRef object>` |
| `v-if` + `v-for` | 用 `v-if` 引用循环变量 | 在 v-for 内部包一层元素写 `v-if` | 同节点 v-if 先于 v-for 求值 |
| `watch` 源 | `watch(reactive({...}), cb)` | `watch(ref(...), cb)` / `watch_effect(fn)` | `watch` 只支持 ref / computed |
| 类型类 `then_` | `then_(m, f)` | `Monad.then_(m, f)` | `then_` 未注册为全局内置 |
| 委托赋值 | `class C() by g()` | `class C(Speakable) by self.g:` | `by` 只接受 `self.` 字段路径；setter 不转发 |
| 委托未生效 | 基类定义了同名方法 | 让基类不定义该成员，或在本类覆写 | 读取顺序：本类 → 基类链 → 委托对象，基类同名方法**不转发**委托 |
| `implements` 写 class 名 | `implements` 只接受已定义的 interface | 写成 `interface X:` 再 `implements X` | 报「未找到接口 'X'（需先定义 interface X）」 |
| 模板三元 | `cond ? a : b` | `a if cond else b` | 模板表达式是 x-lang 语法，非 JS |
| 模板普通字典 | `{{ d.key }}` | `{{ d["key"] }}` | 仅 reactive 代理支持点号读键 |
| `v-bind` 目标 | `v-bind="attrs"`（attrs 是 ref） | `v-bind="attrs.value"` | `v-bind` 要求 dict，不自动解包 ref |
| reactive 容器变更 | `d.items.append(x)` | `d.items = d.items + [x]` | reactive 为键级触发，原地变更不通知 |
| 包装器构造中写字段 | `__init__` 直接 `self.x = v` | 先读 `self.x` 或不在 `__init__` 写 | 包装器实例在首次读时惰性构造 |
| 块表达式位置 | `(if c: 1 else: 2)` | `x = if c: 1 else: 2` | 括号内缩进块被抑制 |
| 新类型取负 | `-m` | `Meters(-m.value)` | 一元 `-` 不走运行时 dunder |
| 自定义 `__str__` | `str(obj)` 期望回调 | `obj.__str__()` 或直接拼接 | `str()` 不回调自定义 `__str__` |
| 函数类型标注 | 期望检查参数/返回类型 | 仅校验可调用性与位置 arity | 运行时约束是结构化 + arity 检查 |

### 11.11 综合实战：属性 + 委托 + 管道 + 类型类 + 响应式

下面是一段自包含程序，组合本节多个特性完成「订单小计 → 折扣 → 税费」的规则流水线与响应式汇总（可直接 `xen run`）：

```python
import class app.*

# 1) Swift 计算属性 + 观察器
class Cart:
    def __init__(self):
        self.items = []
        self.log = []
    total = 0.0:
        didSet(old):
            self.log.append(str(old) + "->" + str(self.total))

    subtotal:
        get:
            sum([i["price"] * i["qty"] for i in self.items])

    def add(self, name, price, qty):
        self.items.append({"name": name, "price": price, "qty": qty})
        self.total = self.subtotal

# 2) by 委托：把格式化能力交给 formatter
class Formatter:
    def money(self, v):
        return "¥" + str(v)

class Report(Cart) by self.fmt:       # 注意：Cart 是基类，self.fmt 为委托字段
                                      #  Cart 未定义 money，才转发给 self.fmt.money
    def __init__(self):
        Cart.__init__(self)
        self.fmt = Formatter()

# 3) Functor 容器 + 管道
class Step implements Functor:
    def __init__(self, v): self.v = v
    def map(self, f): return Step(f(self.v))

def discount(rate):
    return lambda v: v * (1 - rate)

def tax(rate):
    return lambda v: v * (1 + rate)

def total_of(c):
    return c.subtotal

# 4) 管道 + Functor：折扣 10% 再加税 5%（x |> fmap(f) = fmap(f, x)）
def checkout(c):
    return Step(total_of(c)) |> fmap(discount(0.1)) |> fmap(tax(0.05))

def fmt_money(v):                    # 按分取整，避免浮点尾差
    c = int(v * 100 + 0.5)
    return "¥" + str(c // 100) + "." + str(c % 100)

r = Report()
r.add("book", 30.0, 2)
assert r.total == 60.0 and r.log == ["0.0->60.0"]
assert r.money(r.total) == "¥60.0"          # 委托给 Formatter.money
assert fmt_money(checkout(r).v) == "¥56.70"

# 5) 响应式展示
def make():
    rep = Report()
    rep.add("book", 30.0, 2)
    state = reactive({"label": fmt_money(checkout(rep).v)})
    def recalc():
        rep.add("pen", 5.0, 1)              # 改状态 → didSet + 响应式刷新
        state.label = fmt_money(checkout(rep).v)
    return {"rep": rep, "state": state, "recalc": recalc}

a = create_app({
    "setup": make,
    "template": "<div><p>{{ state.label }}</p><button @click='recalc()'>calc</button></div>",
})
root = a.mount("#")
assert "¥56.70" in a.html
```
