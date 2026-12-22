# limits_implemented.x - 「已知限制」全部实现后的回归测试
#
# 覆盖 FEATURES.md 曾列为「尚未实现」的 8 项能力：
#   1. 仅关键字参数  def f(a, *, k=1)
#   2. 类型别名运行时名  type X = int（X 可作类型对象用）
#   3. 类模式位置参数  case Point(1, 2)
#   4. 模块级前向引用（函数提升）
#   5. del 局部变量（读已删局部 → UnboundLocalError）
#   6. except 类型变量  except E
#   7. boxing 子类混合运算  class Box(Integer)
#   8. 推导式 cell 化  [lambda: x for x in ...] 每轮独立
#
# 全部为确定性断言；无异常时打印 "LIMITS PASSED"。

passed = 0

def ok(cond, label):
    global passed
    assert cond, label
    passed += 1

def section(t):
    print("== " + t + " ==")

# ---------------------------------------------------------------- 1. 仅关键字参数
section("1 仅关键字参数")
def kwfn(a, *, k=1, m=2):
    return a + k + m
ok(kwfn(1) == 4, "kwonly 默认值")
ok(kwfn(1, k=10) == 13, "kwonly 关键字覆盖")
ok(kwfn(1, k=10, m=20) == 31, "kwonly 全部关键字")
kwRejected = False
try:
    kwfn(1, 2)
except TypeError:
    kwRejected = True
ok(kwRejected, "kwonly 不能位置传")
def onlykw(*, k=5):
    return k * 2
ok(onlykw() == 10 and onlykw(k=3) == 6, "纯 kwonly")

# ---------------------------------------------------------------- 2. 类型别名运行时名
section("2 类型别名运行时名")
type MyInt = int
ok(MyInt(7) == 7, "别名作转换函数")
ok(isinstance(5, MyInt), "别名作 isinstance 类型")
ok(str(MyInt) == str(int), "别名绑定到同一类型对象")

# ---------------------------------------------------------------- 3. 类模式位置参数
section("3 类模式位置参数")
class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y
pt = Point(1, 2)
matched = ""
match pt:
    case Point(1, 2):
        matched = "literal"
    case _:
        matched = "no"
ok(matched == "literal", "按 __match_args__ 位置匹配字面量")
bound = -1
match pt:
    case Point(x, 2):
        bound = x
ok(bound == 1, "裸名 + 字面量混合")

# ---------------------------------------------------------------- 4. 模块级前向引用
section("4 模块级前向引用")
ok(forward_helper() == 42, "定义前调用可见")
def forward_helper():
    return 42
ok(even_num(6) and odd_num(7), "互递归前向定义")
def even_num(n):
    return n == 0 or odd_num(n - 1)
def odd_num(n):
    return n != 0 and even_num(n - 1)

# ---------------------------------------------------------------- 5. del 局部变量
section("5 del 局部变量")
def del_test():
    x = 1
    del x
    try:
        print(x)
    except UnboundLocalError:
        return "unbound"
ok(del_test() == "unbound", "删后读抛 UnboundLocalError")
def del_reassign():
    x = 1
    del x
    x = 5
    return x
ok(del_reassign() == 5, "删后重新赋值")

# ---------------------------------------------------------------- 6. except 类型变量
section("6 except 类型变量")
ExcVar = ValueError
caught = ""
try:
    raise ValueError("v")
except ExcVar:
    caught = "E"
ok(caught == "E", "except 变量类型")
caught = ""
try:
    raise TypeError("t")
except ExcVar:
    caught = "wrong"
except Exception:
    caught = "all"
ok(caught == "all", "不匹配时回退后续 except")

# ---------------------------------------------------------------- 7. boxing 子类运算
section("7 boxing 子类运算")
class Box(Integer):
    pass
bx = Box(7)
ok(bx + 1 == 8, "box 子类 + 标量")
ok(bx > 3, "box 子类比较")
isinstance(bx, Box)

# ---------------------------------------------------------------- 8. 推导式 cell 化
section("8 推导式 cell 化")
fns = [lambda: i for i in range(3)]
ok([g() for g in fns] == [0, 1, 2], "每轮迭代独立 cell")
ok([i for i in range(5)] == [0, 1, 2, 3, 4], "普通推导式不受影响")
outer_x = 99
ok([outer_x for _ in range(3)] == [99, 99, 99], "引用外层变量")

print("LIMITS PASSED:", passed, "项")
