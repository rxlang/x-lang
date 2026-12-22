# 反射函数、特殊属性、match/switch、标签 break/continue、if/for/while 回归

# ---------------------------------------------------------------- 1. 反射函数
class Base:
    def __init__(self, x, y):
        self.x = x
        self.y = y
    def foo(self): return self.x

class Sub(Base):
    def bar(self): return self.y

s = Sub(3, 4)
assert type(1).__name__ == "int"
assert type(1.5).__name__ == "float"
assert type(True).__name__ == "bool"
assert type(None).__name__ == "NoneType"
assert type("s").__name__ == "str"
assert type(s).__name__ == "Sub"
assert isinstance(s, Sub) and isinstance(s, Base)
assert isinstance(1, (int, str)) and not isinstance(1, (str, float))
assert isinstance(1, ()) == False
assert isinstance(1, object)
assert isinstance(True, int) == False
assert issubclass(Sub, Base) and issubclass(Sub, Sub)
assert issubclass(Sub, (Base, int)) and issubclass(Sub, (str, float)) == False
assert issubclass(Sub, ()) == False
assert issubclass(Sub, object)
assert hasattr(s, "x") and not hasattr(s, "nope")
assert getattr(s, "x") == 3
assert getattr(s, "nope", 99) == 99
assert getattr(s, "nope", default=77) == 77
assert getattr(s, "nope", None) == None
setattr(s, "z", 10)
assert s.z == 10 and getattr(s, "z") == 10
assert callable(lambda: 1) and callable(Sub) and callable(s.foo) and callable(len)
assert not callable(1) and not callable("s")
assert id(s) == id(s) and id(1) == id(1)
assert "foo" in dir(s) and "bar" in dir(s) and "__class__" in dir(s)

# ---------------------------------------------------------------- 2. 特殊属性
class Doc:
    a: int
    b: str = "hi"
    def __init__(self, p: int, q: int = 2) -> int:
        self.p = p
        self.q = q
        return p
    def __add__(self, o):
        return Doc(self.p + o.p)

assert Doc.__annotations__ == {"a": "int", "b": "str"}
assert Doc.__init__.__annotations__ == {"p": "int", "q": "int", "return": "int"}
assert Doc.__match_args__ == ("p", "q")
assert "__add__" in Doc.__ops__ and "__add__" in Doc(1).__ops__
concept Greeter:
    def greet(self) -> str:
        pass
assert "greet" in Greeter.__methods__
assert "__methods__" not in dir(Doc)

# ---------------------------------------------------------------- 3. match/case
class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y

def match_all(v):
    match v:
        case [a, b]:
            return ("seq", a, b)
        case {"key": k}:
            return ("map", k)
        case Point(1, 2):
            return ("point12",)
        case Point(x, y) if x == 9:
            return ("point-guard", x, y)
        case _:
            return ("other",)

assert match_all([10, 20]) == ("seq", 10, 20)
assert match_all((10, 20)) == ("seq", 10, 20)
assert match_all({"key": 99}) == ("map", 99)
assert match_all(Point(1, 2)) == ("point12",)
assert match_all(Point(9, 8)) == ("point-guard", 9, 8)
assert match_all(Point(1, 3)) == ("other",)
assert match_all(42) == ("other",)

# 序列长度必须一致
match [1, 2, 3]:
    case [a, b]:
        assert False
    case [a, b, c]:
        assert a == 1 and c == 3

# as / | 模式与 subject 单次求值
calls = 0
def once():
    global calls
    calls += 1
    return [7, 8]
match once():
    case [a, b] if a > 10:
        assert False
    case [a, b] as pair:
        assert pair == [7, 8] and a == 7 and b == 8
assert calls == 1
match 5:
    case 1 | 2 | 5:
        ok_or = True
assert ok_or

# __match_args__ 缺失时优雅回落到后续 case（不抛 AttributeError）
class Plain:
    pass
pl = Plain()
pl.x = 1
pl.y = 2
res = ""
match pl:
    case Plain(1, 2):
        res = "bad"
    case Plain(x, y):
        res = ("attrs", x, y)
assert res == ("attrs", 1, 2)

# ---------------------------------------------------------------- 4. switch/case
def sw(x):
    switch x:
        case 1, 2:
            return "one-two"
        case "s":
            return "str"
        default:
            return "other"
assert sw(1) == "one-two" and sw(2) == "one-two"
assert sw("s") == "str" and sw(99) == "other"

# switch 内 continue 作用于外层循环
acc = []
for i in range(4):
    switch i:
        case 1:
            continue
        case 2:
            acc.append("two")
            break
        default:
            acc.append(str(i))
assert acc == ["0", "two", "3"]

# ---------------------------------------------------------------- 5. 标签 break / continue
out = []
outer:
for i in range(3):
    for j in range(2):
        out.append((i, j))
        continue outer
assert out == [(0, 0), (1, 0), (2, 0)]

log = []
outer2:
for i in range(3):
    try:
        for j in range(3):
            if j == 1:
                break outer2
            log.append((i, j))
    finally:
        log.append("fin")
assert log == [(0, 0), "fin"]

wlog = []
lab_while:
while True:
    for k in range(3):
        if k == 2:
            break lab_while
        wlog.append(k)
assert wlog == [0, 1]

# 标签附着 switch
swlabel = False
lab_sw:
switch 1:
    case 1:
        swlabel = True
        break lab_sw
assert swlabel

# ---------------------------------------------------------------- 6. if/elif/else、for/while
def classify(x):
    if x < 0:
        return "neg"
    elif x == 0:
        return "zero"
    elif x < 10:
        return "small"
    else:
        return "big"
assert [classify(-1), classify(0), classify(5), classify(99)] == ["neg", "zero", "small", "big"]
n = 0
for a, b in [(1, 2), (3, 4)]:
    n += a + b
assert n == 10
m = 0
while m < 5:
    m += 1
    if m == 3:
        break
assert m == 3

print("reflect_control PASSED")
