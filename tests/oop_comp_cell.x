# oop_comp_cell.x - 面向对象与推导式 cell 化边界回归
#
# 覆盖三处修复：
#   1. 推导式 cell 化：解包目标（for a, b in pairs）与生成器表达式也每轮独立 cell
#   2. 局部类（函数内定义）里的 super() 能解析外层基类 cell/free 变量
#
# 全部为确定性断言；无异常时打印 "OOP COMP CELL PASSED"。

# ---- 1. 推导式 / 生成器表达式 cell 化 ----
# 列表推导式简单目标
f1 = [lambda: i for i in range(3)]
assert [f() for f in f1] == [0, 1, 2]

# 列表推导式解包目标（曾得 [3,3,3]）
pairs = [(1, 10), (2, 20), (3, 30)]
f2 = [lambda: a for a, b in pairs]
assert [f() for f in f2] == [1, 2, 3]
f2b = [lambda: (a, b) for a, b in pairs]
assert [f() for f in f2b] == [(1, 10), (2, 20), (3, 30)]

# 集合 / 字典推导式 cell 化
f3 = {(lambda: i) for i in range(3)}
assert sorted([f() for f in f3]) == [0, 1, 2]
d4 = {i: (lambda: i) for i in range(3)}
assert [d4[k]() for k in range(3)] == [0, 1, 2]

# 嵌套 for 的 cell 化
f5 = [lambda: (i, j) for i in range(2) for j in range(3)]
assert [f() for f in f5] == [(0, 0), (0, 1), (0, 2), (1, 0), (1, 1), (1, 2)]

# 生成器表达式 cell 化（曾得 [2,2,2]）
f6 = list(lambda: i for i in range(3))
assert [f() for f in f6] == [0, 1, 2]
# 生成器表达式解包目标
f7 = list(lambda: a for a, b in pairs)
assert [f() for f in f7] == [1, 2, 3]

# 普通推导式与外层变量不受影响
assert [i for i in range(5)] == [0, 1, 2, 3, 4]
outer_x = 99
assert [outer_x for _ in range(3)] == [99, 99, 99]

# ---- 2. 局部类内 super() ----
def make_dog():
    class Animal:
        def __init__(self, name):
            self.name = name
        def speak(self):
            return self.name + " ..."
    class Dog(Animal):
        def __init__(self, name, breed):
            super().__init__(name)
            self.breed = breed
        def speak(self):
            return super().speak() + " woof"
    return Dog("Rex", "lab")
dg = make_dog()
assert dg.name == "Rex" and dg.breed == "lab"
assert dg.speak() == "Rex ... woof"

# 两层函数嵌套 + 三层继承的局部类 super()
def outer_factory(tag):
    class A:
        def f(self):
            return "A"
    class B(A):
        def f(self):
            return "B" + super().f()
    class C(B):
        def f(self):
            return "C" + super().f()
    return tag + C().f()
assert outer_factory(">") == ">CBA"

print("OOP COMP CELL PASSED")
