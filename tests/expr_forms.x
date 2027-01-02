# expr_forms.x - 表达式化与后缀修饰符：if/unless/while/until 后缀、块 if/when/try 表达式、|> 管道与 _.Prop 简写
# 后缀修饰符
x = 1 if True
assert x == 1
fired = []
def fire(t):
    fired.append(t)
fire("a") if True
fire("b") if False
assert fired == ["a"], str(fired)
fire("c") unless True
assert fired == ["a"]
fire("d") unless False
assert fired == ["a", "d"]
n = 0
n += 1 while n < 5
assert n == 5, str(n)
m = 0
m += 1 until m >= 3
assert m == 3
unless False:
    assert True
k = 0
until k >= 4:
    k += 1
assert k == 4

# 管道 |> 与 _.Prop
def double(v):
    return v * 2
r = 5 |> double
assert r == 10, str(r)
r = 5 |> double |> double
assert r == 20
r = "abc" |> _.upper() if False else "z"
assert r == "z"
class Box:
    def __init__(self):
        self.v = 3
    def bump(self, d):
        self.v += d
        return self.v
r = Box() |> _.v
assert r == 3, str(r)
r = Box() |> _.bump(4)
assert r == 7, str(r)
r = "abc" |> _.upper()
assert r == "ABC", str(r)

# 块 if 表达式
v = if 2 > 1:
    a = 10
    a * 2
else:
    99
assert v == 20, str(v)
v = if 1 > 2:
    1
elif 2 > 1:
    22
else:
    33
assert v == 22, str(v)
v = if 1 > 2:
    1
assert v == None, str(v)

# 块 when 表达式 + when 语句别名
def cls(c):
    return when c:
        case 1:
            "one"
        case 2:
            "two"
        case _:
            "many"
assert cls(1) == "one" and cls(3) == "many", cls(3)
when 2:
    case 2:
        assert True

# 块 try 表达式
t = try:
    raise ValueError("x")
    1
except ValueError as e:
    str(e) == "x"
    "caught"
else:
    "no"
finally:
    pass
assert t == "caught", str(t)
t = try:
    7
except ValueError:
    0
assert t == 7, str(t)
print("EXPR_FORMS PASSED")
