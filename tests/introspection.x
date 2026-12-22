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

# ---- 6. 实例级自描述（与类级一致）----
class Vec2:
    def __init__(self): pass
    def __add__(self, o): return self
v2 = Vec2()
assert v2.__ops__ == Vec2.__ops__
assert getattr(v2, "__ops__") == Vec2.__ops__
assert "__ops__" in dir(v2)
assert hasattr(v2, "__ops__")
# 小写转换类型对象也能问出运算（与装箱类同名入口）
assert "__add__" in int.__ops__
assert "__mul__" in float.__ops__
assert "__add__" in str.__ops__

# ---- 7. 装箱子类的 isinstance / issubclass ----
class BoxI(Integer):
    def __init__(self, v): self.value = v
assert isinstance(BoxI(7), Integer)
assert isinstance(BoxI(7), int)
assert issubclass(BoxI, Integer)
assert not isinstance(BoxI(7), Double)
class BoxD(Double):
    def __init__(self, v): self.value = v
assert isinstance(BoxD(1.5), Double)
class BoxB(Boolean):
    def __init__(self, v): self.value = v
assert isinstance(BoxB(True), Boolean)
class BoxS(String):
    def __init__(self, v): self.value = v
assert isinstance(BoxS("a"), String)
# 类型别名也是运行时类型对象，指向内建标量 → 认装箱子类
type AliasInt = int
assert isinstance(BoxI(7), AliasInt)
# 布尔/整数区分不被破坏
assert not isinstance(True, int)
assert not isinstance(7, bool)

# ---- 8. object 根类 ----
assert isinstance(7, object)
assert isinstance("x", object)
assert isinstance(None, object)
assert isinstance([1], object)
assert issubclass(int, object)
assert issubclass(BoxI, object)
class PlainObj: pass
assert issubclass(PlainObj, object)

print("INTROSPECTION PASSED")
