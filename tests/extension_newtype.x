# extension_newtype.x - 类型扩展块 extension [type] Foo: 与名义新类型 extension type Name = T，
# 以及函数类型注解（含 Kotlin 接收者形式 Recv.(A) -> R、fn(...) -> R）与运行时检查。
#
# 全部为确定性断言；无异常时打印 "EXTENSION_FUNCTYPE PASSED"。

passed = 0
def ok(cond, label):
    global passed
    assert cond, label
    passed += 1

# ---------------------------------------------------------------- 1. 类型扩展块：方法与计算属性、下标
class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y

extension Point:
    def manhattan(self):
        return self.x + self.y

    dist2:
        get:
            return self.x * self.x + self.y * self.y
        set(v):
            self.x = v

    subscript(i):
        get:
            if i == 0:
                return self.x
            return self.y

p = Point(3, 4)
ok(p.manhattan() == 7, "extension 方法")
ok(p.dist2 == 25, "extension 计算属性 get")
p.dist2 = 10
ok(p.x == 10 and p.dist2 == 116, "extension 计算属性 set")
ok(p[0] == 10 and p[1] == 4, "extension 下标 get")

# extension type Foo: 等价拼写，可多次扩展同一类型
extension type Point:
    def scale_x(self, k):
        self.x *= k
        return self.x

ok(Point(2, 5).scale_x(3) == 6, "extension type 块扩展")

# 内建类型扩展方法
extension str:
    def twice_len(self):
        return len(self) * 2

ok("abcd".twice_len() == 8, "内建类型 extension 方法")

# 原有 extend 机制不回归
extend Point:
    def sum_xy(self):
        return self.x + self.y

ok(Point(5, 6).sum_xy() == 11, "原有 extend 不回归")

# ---------------------------------------------------------------- 2. 名义新类型：extension type Name = T
extension type Meters = float

m = Meters(6.0)
ok(m.value == 6.0 and m.unwrap() == 6.0, "newtype 取值")
ok(isinstance(m, Meters) and not isinstance(6.0, Meters), "newtype isinstance 隔离")
ok(Meters(m).value == 6.0, "newtype 构造幂等解包")
ok(Meters(1) != Meters(2), "不同值不相等")

s = m + Meters(2.0)
ok(isinstance(s, Meters) and s.value == 8.0, "newtype + newtype 保持类型")
ok((m + 2).value == 8.0 and (2 + m).value == 8.0, "newtype 与普通值双向加")
ok((20 - m).value == 14.0 and (3 * m).value == 18.0, "newtype 反向减乘")
ok((m / 2).value == 3.0 and (12 / m).value == 2.0, "newtype 除法双向")
ok((m % 4).value == 2.0, "newtype 取模")
ok(m < 10 and m <= 6 and m > 1 and m >= 6 and m == 6.0 and m != 5.0, "newtype 比较透传")

# 新类型上继续做扩展块（方法与计算属性）
extension Meters:
    def half(self):
        return Meters(self.value / 2)
    half_value:
        get:
            return self.value / 2

ok(m.half().value == 3.0 and m.half_value == 3.0, "newtype 上扩展属性与方法")

extension type Tag = str
t = Tag("hi")
ok((t + "!").value == "hi!" and (Tag("a") + "!").value == "a!", "str newtype 拼接")

# ---------------------------------------------------------------- 3. 函数类型注解（含接收者）
type BinOp = (int, int) -> int
ok(BinOp == "(int, int) -> int", "BinOp 规范化描述")

def make_add(a: int, b: int) -> int:
    return a + b

def three(a, b, c):
    return a + b + c

ok((make_add satisfies BinOp) is make_add, "satisfies 匹配函数类型")
ok(make_add instanceof BinOp, "instanceof 函数类型命中")
ok(not (three instanceof BinOp), "参数个数不匹配拒绝")
ok(not (123 instanceof BinOp) and not ("s" instanceof BinOp), "非可调用值拒绝")

type FnForm = fn(x: int, y: int) -> int
ok(FnForm == "(int, int) -> int", "fn(...) 与参数标签规范化")

# 接收者函数类型 str.(int) -> string：可调用值参数为 (str, int) 共 2 个
type StrOp = str.(int) -> string
ok(StrOp == "str.(int) -> string", "StrOp 描述串")

def repeat_str(s: str, times: int) -> str:
    out = ""
    i = 0
    while i < times:
        out += s
        i += 1
    return out

def bad_recv(s):
    return s

ok(repeat_str instanceof StrOp, "接收者函数类型匹配")
ok(not (bad_recv instanceof StrOp), "接收者函数 arity 不符拒绝")

def run_str_op(f: str.(int) -> string, s: str, n: int) -> string:
    return f(s, n)

anno = run_str_op.__annotations__
ok(anno["f"] == "str.(int) -> string", "参数注解元数据")
ok(run_str_op(repeat_str, "ab", 3) == "ababab", "函数类型参数注解函数可运行")

# 联合、可空、嵌套函数类型与 as 断言
type FnOrNone = ((int) -> int) | None
ok(FnOrNone == "((int) -> int) | null", "函数类型与 None 联合描述")
inc = lambda v: v + 1
ok(inc instanceof FnOrNone and None instanceof FnOrNone, "函数联合值检查")

def make_dbl() -> (int) -> int:
    return lambda x: x * 2
ok(make_dbl()(21) == 42, "返回函数类型注解的函数运行")

type RetUnion = (int) -> (int | str)
ok((inc satisfies RetUnion) is inc, "返回联合类型函数描述")
ok((make_add as (int, int) -> int)(3, 4) == 7, "as 函数类型断言")

# 可调用实例（实现 __call__）满足函数类型
class Adder:
    def __call__(self, a):
        return a + 10

ok(Adder() instanceof ((int) -> int), "可调用实例满足函数类型")

print("EXTENSION_FUNCTYPE PASSED (" + str(passed) + " checks)")
