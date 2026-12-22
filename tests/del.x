# del.x - x-lang 删除语句测试（del 变量 / 属性 / 下标元素）
#
# 覆盖：全局名删除（删后再访问 → NameError）、实例属性删除、
# 类属性/方法删除、字典键删除（缺失 → KeyError）、列表按下标/切片删除、
# 多目标删除、del 与 try/except 配合、__delitem__ 协议。
# 局部变量删除（含删后读触发 UnboundLocalError、Cell 变量限制）见
# tests/limits_implemented.x 与 docs/FEATURES.md。
#
# 全部为确定性断言；无异常时打印 "DEL PASSED"。

passed = 0

def ok(cond, label):
    global passed
    assert cond, label
    passed += 1

def section(t):
    print("== " + t + " ==")

# ---------------------------------------------------------------- 1. 全局变量
section("全局变量")
g = 1
del g
ok(True, "del 全局变量不报错")
try:
    print(g)
    ok(False, "删除后访问应报 NameError")
except NameError:
    ok(True, "删除后访问 → NameError")

# 删除后可以重新赋值
g = 2
ok(g == 2, "删除后可重新赋值")

# 删除不存在的全局名 → NameError
try:
    del never_defined_name
    ok(False, "删除未定义名应报错")
except NameError:
    ok(True, "删除未定义名 → NameError")

# ---------------------------------------------------------------- 2. 实例属性
section("实例属性")

class Box:
    def __init__(self):
        self.mem = {}
        self.ghost = {}
        self.w = 4

    def mark(self, pos, reason):
        if pos is None: return
        px, py = pos
        idx = py * self.w + px
        self.mem[idx] = 99
        self.ghost[pos] = reason

    def clear(self, pos):
        px, py = pos
        idx = py * self.w + px
        del self.mem[idx]
        del self.ghost[pos]

b = Box()
b.mark((1, 2), "wall")
ok(b.mem == {9: 99}, "mark 写入 mem")
ok(b.ghost == {(1, 2): "wall"}, "mark 写入 ghost")
b.clear((1, 2))
ok(b.mem == {}, "clear 删除 mem 元素")
ok(b.ghost == {}, "clear 删除 ghost 元素")

b.tmp = 5
del b.tmp
ok(not hasattr(b, "tmp"), "del 删除实例属性")
try:
    del b.missing
    ok(False, "删除不存在的属性应报错")
except AttributeError:
    ok(True, "删除不存在的属性 → AttributeError")

# 方法首参是 self 时，del 目标表达式里的 self 正常工作（回归：解析器曾把 self 当多余 token）
b.deep = {"k": 1}
del b.deep["k"]
ok(b.deep == {}, "self 表达式上的 del 下标")

# ---------------------------------------------------------------- 3. 字典 / 列表
section("字典与列表")
d = {"a": 1, "b": 2, "c": 3}
del d["b"]
ok(d == {"a": 1, "c": 3}, "del 删除字典键")
try:
    del d["zzz"]
    ok(False, "删除不存在的键应报错")
except KeyError:
    ok(True, "删除不存在的键 → KeyError")
ok(len(d) == 2, "字典长度减少")

lst = [1, 2, 3, 4, 5]
del lst[0]
ok(lst == [2, 3, 4, 5], "del 列表下标")
del lst[-1]
ok(lst == [2, 3, 4], "del 负数下标")
try:
    del lst[99]
    ok(False, "越界删除应报错")
except IndexError:
    ok(True, "越界删除 → IndexError")

lst2 = [0, 1, 2, 3, 4, 5]
del lst2[1:3]
ok(lst2 == [0, 3, 4, 5], "del 列表切片")
del lst2[::2]
ok(lst2 == [3, 5], "del 带步长切片")

# 多目标
m = [10, 20, 30]
del m[0], m[0]
ok(m == [30], "del 多目标按下标")
dd = {"x": 1, "y": 2}
del dd["x"], dd["y"]
ok(dd == {}, "del 多目标删键")

# ---------------------------------------------------------------- 4. 类属性 / 方法
section("类属性与方法")

class Cfg:
    level = 3
    def name(self):
        return "cfg"

ok(Cfg.level == 3, "类属性存在")
del Cfg.level
ok(not hasattr(Cfg, "level"), "del 类属性")
del Cfg.name
ok(not hasattr(Cfg, "name"), "del 类方法")
try:
    del Cfg.nope
    ok(False, "删除不存在的类属性应报错")
except AttributeError:
    ok(True, "删除不存在的类属性 → AttributeError")

# ---------------------------------------------------------------- 5. 协议与异常
section("__delitem__ 与异常")

class Bag:
    def __init__(self):
        self.items = {"a": 1}
        self.log = []
    def __delitem__(self, k):
        self.log.append(k)
        if k in self.items:
            del self.items[k]
        else:
            raise KeyError(k)

bag = Bag()
del bag["a"]
ok(bag.items == {} and bag.log == ["a"], "del 调用 __delitem__")

try:
    del bag["nope"]
    ok(False, "自定义 __delitem__ 抛出的 KeyError 应可捕获")
except KeyError:
    ok(True, "__delitem__ 内 raise 可被捕获")

# del 在 try 里失败不影响后续
try:
    del bag["zzz"]
except KeyError:
    pass
bag.items["b"] = 2
ok(bag.items == {"b": 2}, "异常后对象状态正常")

# 不可删除的类型
try:
    del "abc"[0]
    ok(False, "字符串不支持下标删除")
except TypeError:
    ok(True, "字符串下标删除 → TypeError")

print("DEL PASSED: " + str(passed) + " 项")
