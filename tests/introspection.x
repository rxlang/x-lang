# 运行时自描述：concept 问「你接受哪些方法」、装箱/类问「你重载了哪些运算」
# 接口：Class.__methods__ / Class.__ops__（字符串列表），dir(Class) 可见

# ---- 1. concept 自描述 ----
concept Greeter:
    def greet(self) -> str:
        pass
    def name(self) -> str:
        pass

m = Greeter.__methods__
assert isinstance(m, list)
assert len(m) == 2
assert "greet" in m
assert "name" in m
# getattr 通道等价
assert "greet" in getattr(Greeter, "__methods__")
# hasattr 可见
assert hasattr(Greeter, "__methods__")

# ---- 2. 自定义类 __ops__：扫描自身定义的 dunder 运算符 ----
class Vec:
    def __init__(self, x):
        self.x = x
    def __add__(self, o):
        return Vec(self.x + o.x)
    def __eq__(self, o):
        return self.x == o.x
    def __lt__(self, o):
        return self.x < o.x
    def scale(self, k):
        return self.x * k

ops = Vec.__ops__
assert isinstance(ops, list)
assert "__add__" in ops
assert "__eq__" in ops
assert "__lt__" in ops
assert "scale" not in ops          # 普通方法不算运算
assert "__init__" not in ops       # 构造不算运算

# 继承：子类报告父类定义的运算符
class Vec3(Vec):
    def __mul__(self, k):
        return Vec(self.x * k)
ops3 = Vec3.__ops__
assert "__add__" in ops3           # 来自父类
assert "__eq__" in ops3
assert "__mul__" in ops3           # 自身

# ---- 3. 内建装箱类 __ops__：报告隐式标量运算 ----
iops = Integer.__ops__
assert "__add__" in iops
assert "__sub__" in iops
assert "__mod__" in iops
assert "__eq__" in iops
assert "__lt__" in iops
assert "__pow__" in iops

dops = Double.__ops__
assert "__mul__" in dops
assert "__div__" in dops

sops = String.__ops__
assert "__add__" in sops
assert "__contains__" in sops

# 装箱子类：既继承内建标量运算，也报告自身 dunder
class Box(Integer):
    def __neg__(self):
        return Box(-self.value)
bops = Box.__ops__
assert "__add__" in bops           # 来自内建 Integer 的隐式运算
assert "__neg__" in bops           # 自身定义

# ---- 4. dir() 可见性 ----
assert "__ops__" in dir(Vec)
assert "__methods__" in dir(Greeter)
assert "__methods__" not in dir(Vec)   # 非 concept 无 __methods__

# ---- 5. 实例经 __class__ 间接查询 ----
v = Vec(1)
assert "__add__" in v.__class__.__ops__
assert Box(5).__class__ == Box

print("INTROSPECTION PASSED")
