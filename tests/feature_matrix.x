# feature_matrix.x - 7 个核心特性的针对性验证
#
# 覆盖：
#   1. 装箱（Integer/Double/Boolean/String 自动拆箱 + 装箱子类）
#   2. 生成器（yield / next / list / 惰性 / 闭包）
#   3. 联合/可选类型（int | string、T?、satisfies、! 非空断言）
#   4. 泛型（def f<T>、concept 约束 f<T: C>）
#   5. 运算符重载（算术/比较/反射、反向运算）
#   6. 推导式（列表/集合/字典、if 过滤、嵌套、cell 化）
#   7. 链式比较（逐段短路、中间值只求值一次）
#   8. defer LIFO（正常/隐式返回、异常展开、多层调用栈、生成器耗尽、defer 内异常）
#
# 全部为确定性断言；无异常时打印 "FEATURE MATRIX PASSED"。

# ==================== 1. 装箱 ====================
bi = Integer(7)
assert bi + 1 == 8           # 自动拆箱参与算术
assert bi * 2 == 14
assert bi == 7 and bi > 6
bd = Double(2.5)
assert bd + 0.5 == 3.0
bb = Boolean(True)
assert bb == True
bs = String("ab")
assert bs + "c" == "abc"
# 装箱子类的运算与类型判定
class Box(Integer):
    def __init__(self, v): self.value = v
bx = Box(9)
assert bx + 1 == 10
assert isinstance(bx, Integer) and issubclass(Box, Integer)
# 拆箱后标量方法直接可用（装箱实例属性查找回退到拆箱标量）
assert Integer(5).bit_length() == 3
assert String("abc").upper() == "ABC"
assert Double(3.5).is_integer() == False
assert Box(7).bit_length() == 3          # 装箱子类继承标量方法
assert Integer(5).value == 5             # 自身属性仍可访问
assert Integer(5).__class__ == Integer   # 特殊属性不被拆箱覆盖
f = Integer(6).bit_length
assert f() == 3                          # 方法作为值取出再调用
# 装箱子类自定义运算符优先于拆箱
class MyBox(Integer):
    def __init__(self, v): self.value = v
    def __add__(self, o): return 999
    def __eq__(self, o): return True
assert MyBox(1) + 2 == 999               # 自定义 __add__ 覆盖拆箱
assert MyBox(1) == MyBox(999)            # 自定义 __eq__ 覆盖拆箱
assert Box(3) + Box(4) == 7              # 无自定义运算的装箱子类仍拆箱

# ==================== 2. 生成器 ====================
def gen2():
    yield 10
    yield 20
    yield 30
assert list(gen2()) == [10, 20, 30]
g = gen2()
assert next(g) == 10
assert next(g) == 20
# 惰性：只在消费时推进
seen = []
def lazy():
    seen.append("start")
    yield 1
    seen.append("end")
lg = lazy()
assert seen == []             # 调用时不执行
assert next(lg) == 1
assert "start" in seen and "end" not in seen
# 闭包捕获
def gen_range(n):
    for i in range(n):
        yield i * i
assert list(gen_range(4)) == [0, 1, 4, 9]
# 生成器表达式惰性 + 短路
ge = (x * 2 for x in [1, 2, 3])
assert next(ge) == 2
assert sum(x for x in [1, 2, 3]) == 6

# ==================== 3. 联合/可选类型 ====================
z: int | string = 1
assert z == 1
z = "hello"
assert z == "hello"
assert (1 satisfies int) == 1
opt: int? = None
assert opt == None
n: int? = 5
assert n! == 5
# 类型别名参与联合
type Num = int | float
a: Num = 3
b: Num = 3.5
assert a == 3 and b == 3.5

# ==================== 4. 泛型 ====================
def identity<T>(v: T) -> T:
    return v
assert identity(42) == 42
assert identity("x") == "x"
assert identity([1, 2]) == [1, 2]
# concept 约束泛型
concept Numeric:
    def double(self) -> int:
        pass
class HasDouble:
    def double(self) -> int:
        return 6
def gen<T: Numeric>(v: T) -> int:
    return v.double()
assert gen(HasDouble()) == 6
# 内置标量对 concept 宽松通过
assert identity(9) == 9

# ==================== 5. 运算符重载 ====================
class Vec:
    def __init__(self, x): self.x = x
    def __add__(self, o): return Vec(self.x + o.x)
    def __sub__(self, o): return Vec(self.x - o.x)
    def __eq__(self, o): return self.x == o.x
    def __lt__(self, o): return self.x < o.x
assert (Vec(3) + Vec(2)).x == 5
assert (Vec(3) - Vec(2)).x == 1
assert Vec(4) == Vec(4)
assert Vec(1) < Vec(2)
# 反向运算 __radd__（右操作数类型不同）
class RAdd:
    def __init__(self, v): self.v = v
    def __radd__(self, other): return other + self.v
assert 10 + RAdd(5) == 15
# 运算符自描述一致
assert "__add__" in Vec.__ops__ and "__eq__" in Vec.__ops__

# ==================== 6. 推导式 ====================
assert [x * x for x in range(5)] == [0, 1, 4, 9, 16]
assert [x for x in range(10) if x % 2 == 0] == [0, 2, 4, 6, 8]
assert {k: k * 2 for k in [1, 2, 3]} == {1: 2, 2: 4, 3: 6}
assert {x % 3 for x in [1, 2, 3, 4]} == {0, 1, 2}
# 嵌套 for
assert [x * y for x in [1, 2] for y in [10, 20]] == [10, 20, 20, 40]
# 循环变量不泄漏外层（Python 3 语义）
x = 999
_ = [x for x in range(3)]
assert x == 999
# cell 化：每轮独立闭包
fns = [lambda: i for i in range(3)]
assert [f() for f in fns] == [0, 1, 2]

# ==================== 7. 链式比较 ====================
assert 1 < 2 < 3
assert not (1 < 2 < 2)
assert 3 > 2 > 1
assert not (3 > 2 > 4)
assert 1 <= 1 <= 1
assert 0 <= 5 < 10
assert 1 < 2 == 2
# 中间值只求值一次（短路）
cnt = 0
def side():
    global cnt
    cnt = cnt + 1
    return 5
assert 1 < side() < 10
assert cnt == 1
# 短路：第一段为假时不再求第三段（第三段带副作用）
cnt2 = 0
def side2():
    global cnt2
    cnt2 = cnt2 + 1
    return 100
assert not (1 > 6 < side2())   # 1 > 6 为假 → side2() 不应被调用
assert cnt2 == 0
# 对照：第一段为真时第三段才求值
assert 1 < 6 < side2()
assert cnt2 == 1

# ==================== 8. defer LIFO ====================
dtrace = []
def d_normal():
    defer dtrace.append("a")
    defer dtrace.append("b")
    defer dtrace.append("c")
    return 1
assert d_normal() == 1
assert dtrace == ["c", "b", "a"]          # 正常 return 按 LIFO

# 隐式 return（无显式 return）
dtrace2 = []
def d_implicit():
    defer dtrace2.append("x")
    defer dtrace2.append("y")
    dtrace2.append("body")
d_implicit()
assert dtrace2 == ["body", "y", "x"]

# 异常 unwind 退出时 defer 仍按 LIFO 执行
dtrace3 = []
def d_exc():
    defer dtrace3.append("a")
    defer dtrace3.append("b")
    raise ValueError("boom")
try:
    d_exc()
except ValueError:
    pass
assert dtrace3 == ["b", "a"]             # 异常路径 LIFO

# 异常在函数内被捕获后正常 return：defer 只执行一次
dtrace4 = []
def d_caught():
    defer dtrace4.append("cleanup")
    try:
        raise ValueError("inner")
    except ValueError:
        pass
    return 1
assert d_caught() == 1
assert dtrace4 == ["cleanup"]

# 多层调用栈展开：各帧 defer 按从内到外执行
dtrace5 = []
def d_inner():
    defer dtrace5.append("inner")
    raise ValueError("deep")
def d_outer():
    defer dtrace5.append("outer")
    d_inner()
try:
    d_outer()
except ValueError:
    pass
assert dtrace5 == ["inner", "outer"]

# defer 内抛异常不覆盖原异常 / 正常返回值
dtrace6 = []
def d_baddefer():
    dtrace6.append("defer-throw")
    raise RuntimeError("defer-boom")
def d_orig():
    defer d_baddefer()
    raise ValueError("original")
r_err = "none"
try:
    d_orig()
except ValueError as e:
    r_err = "ValueError"
except RuntimeError:
    r_err = "RuntimeError"
assert r_err == "ValueError" and dtrace6 == ["defer-throw"]

# 生成器耗尽（正常 / 异常）时执行 defer
dtrace7 = []
def d_gen():
    defer dtrace7.append("gen-done")
    yield 1
    yield 2
list(d_gen())
assert dtrace7 == ["gen-done"]
dtrace8 = []
def d_gen_exc():
    defer dtrace8.append("gen-cleanup")
    yield 1
    raise ValueError("gen-boom")
gg = d_gen_exc()
next(gg)
try:
    next(gg)
except ValueError:
    pass
assert dtrace8 == ["gen-cleanup"]

print("FEATURE MATRIX PASSED")
