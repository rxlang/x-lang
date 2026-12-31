# 方法元数据 + 扩展方法协议 + 编译期 UFCS 脱糖（FEATURES §12.3）
# 原则：方法元数据挂方法表；扩展方法按类型 id 注册方法槽；UFCS 编译期脱糖为普通调用。

# ---- 1. 方法元数据 ----
class Service:
    @route("/svc")
    @inject
    def start(self):
        return "started"

    @serialize("json")
    @attr("cache", True)
    def stop(self):
        return "stopped"

ma = Service.__method_attrs__
assert isinstance(ma, dict)
assert ma["start"]["route"] == "/svc"
assert ma["start"]["inject"] == True
assert ma["stop"]["serialize"] == "json"
assert ma["stop"]["cache"] == True
# 实例可读；绑定方法也能直接读元表
svc = Service()
assert svc.__method_attrs__["start"]["route"] == "/svc"
assert svc.start.__attrs__["route"] == "/svc"
assert svc.start() == "started"
assert "__method_attrs__" in dir(Service)

# ---- 2. 扩展方法（extend 块）：按类型 id 落槽 ----
class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y

extend Point:
    def norm2(self):
        return self.x * self.x + self.y * self.y

    @route("/pt/label")
    def label(self):
        return "pt"

p = Point(3, 4)
assert p.norm2() == 25
# 方法读取为绑定方法，可独立调用
f = p.norm2
assert f() == 25
# 扩展方法同样进入方法元数据
assert Point.__method_attrs__["label"]["route"] == "/pt/label"
assert p.label() == "pt"

# 子类实例继承基类的扩展方法
class Point3D(Point):
    def __init__(self, x, y, z):
        super().__init__(x, y)
        self.z = z

p3 = Point3D(1, 2, 3)
assert p3.norm2() == 5

# 内建类型扩展
extend str:
    def shout(self):
        return self + "!"

extend int:
    def doubled(self):
        return self * 2

assert "hi".shout() == "hi!"
assert (21).doubled() == 42

# 类型隔离：不同内建类型的同名扩展互不影响
extend list:
    def doubled(self):
        return [x * 2 for x in self]
assert [1, 2].doubled() == [2, 4]
assert (3).doubled() == 6

# ---- 3. UFCS 编译期脱糖 ----
def twice(x):
    return x * 2

v = 21
assert v.twice() == 42
# 嵌套链式调用
assert "ab".shout().shout() == "ab!!"

# 同名方法优先：类方法不会被改写成顶层同名函数
def describe(x):
    return "fn"

class Animal:
    def __init__(self, name):
        self.name = name
    def describe(self):
        return "method:" + self.name

assert Animal("cat").describe() == "method:cat"
assert describe(1) == "fn"

print("PASSED methods_extend")
