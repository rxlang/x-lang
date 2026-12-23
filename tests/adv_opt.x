# 高级特性专项优化回归（box / 反射 / PEG 正则引擎 / quote / sourcemap /
# proxy / cordis / buildgraph 的类级方法共享与快速路径，以及顺手修复的问题）
import random, peg, quote, sourcemap, proxy, cordis, buildgraph

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass += 1

# ---- BoundMethod：原生类方法取成值再调用仍需带上 self ----
r1 = random.Random(123)
bound = r1.randint
a = bound(1, 100)
r2 = random.Random(123)
b = r2.randint(1, 100)
ok(a == b and 1 <= a <= 100, "原生类方法值调用保留 self")

class Adder:
    def __init__(self, k):
        self.k = k
    def add(self, x):
        return x + self.k

ad = Adder(5)
g = ad.add
ok(g(3) == 8, "用户类方法值调用")

# ---- 装箱自引用：不能递归拆箱死循环 ----
class B(Integer):
    pass
bx = B(1)
bx.value = bx
err = ""
try:
    y = bx + 1
except TypeError:
    err = "ok"
except Exception:
    err = "bad"
ok(err == "ok", "自引用装箱 + 运算报 TypeError")
ok(bx == bx, "自引用装箱比较不崩")
by = B(3)
ok(by + 2 == 5 and isinstance(by, Integer), "正常装箱拆箱与 isinstance")

# ---- 反射核心（含 JIT 特化路径）----
class P:
    def __init__(self):
        self.x = 1
        self.y = 2
    def m(self):
        return self.x + self.y

p = P()
ok(isinstance(p, P) and isinstance(p, object) and not isinstance(p, int), "isinstance 基本语义")
ok(isinstance(p, (int, P)) and not isinstance(p, (int, str)), "isinstance 元组")
ok(hasattr(p, "x") and hasattr(p, "m") and not hasattr(p, "zz"), "hasattr")
ok(getattr(p, "x") == 1 and getattr(p, "zz", 99) == 99, "getattr 默认值")
err = ""
try:
    getattr(p, "zz")
except AttributeError:
    err = "ok"
except Exception:
    err = "bad"
ok(err == "ok", "getattr 缺失报 AttributeError")
err = ""
try:
    isinstance(p, 123)
except Exception:
    err = "ok"
ok(err == "ok", "isinstance 非类型参数报错")
d = dir(p)
ok("x" in d and "m" in d and "__class__" in d, "dir 实例")
ok(type(p) is P and type(1) is int, "type")

def refl_hot(n):
    q = P()
    s = 0
    i = 0
    while i < n:
        if isinstance(q, P) and hasattr(q, "x") and getattr(q, "x") == 1 and len(dir(q)) > 2:
            s += 1
        i += 1
    return s
ok(refl_hot(50) == 50, "反射热循环（JIT 特化）")

# ---- PEG：轻量正则引擎与 std::regex 回退语义 ----
anchored = peg.regex("^a[0-9]+$")
ok(peg.parse(anchored, "a123") == "a123", "PEG 正则锚点匹配")
err = ""
try:
    peg.parse(anchored, "xa1")
except Exception:
    err = "ok"
ok(err == "ok", "PEG 正则锚点拒绝前缀错位")
lazy = peg.regex("(?:ab|cd)+?")
ok(peg.parse(lazy, "abcd") == "ab", "PEG 懒惰量词/分组")
cls = peg.regex("[^ \\t]+")
ok(peg.parse(cls, "你好世界") == "你好世界", "PEG 字符类与 UTF-8")
la = peg.regex("a(?=b)")
ok(peg.parse(la, "ab") == "a", "PEG 不支持语法回退 std::regex")
wb = peg.regex("\\bfoo\\b")
ok(peg.parse(wb, "foo") == "foo", "PEG 词边界")
# 带位置节点
nd_rule = peg.node("Pair", peg.capture("l", peg.regex("[a-z]+")), peg.literal(":"), peg.capture("r", peg.regex("[0-9]+")))
nd = peg.parse(nd_rule, "abc:42")
ok(nd.kind == "Pair" and nd.l == "abc" and nd.r == "42", "PEG 节点捕获")
ok(nd.line == 1 and nd.col == 1 and nd.end_col == 7, "PEG 节点位置")

# ---- quote：Fragment 类级方法共享 ----
f1 = quote.fragment("line1\nline2", "js")
ok(f1.render() == "line1\nline2" and f1.render(1) == "    line1\n    line2", "Fragment.render")
ok(len(f1) == 11 and f1.lines() == ["line1", "line2"], "Fragment len/lines")
f2 = quote.fragment("x();", "js")
f3 = f1 + f2
ok(f3.text == "line1\nline2x();" and f3 == quote.fragment("line1\nline2x();", "js"), "Fragment 拼接/相等")
ok(quote.fragment("a + b").rewrite({"b": "B"}).text == "a + B", "Fragment.rewrite")
ok(isinstance(f1, quote.Fragment), "Fragment isinstance")
ok(quote.template("v=@{x}", {"x": 3}, lang="js").text == "v=3", "quote.template 渲染")

# ---- sourcemap：Builder 类级方法 / 共享键解码 ----
sm = sourcemap.SourceMap(file="out.js", source="a.js")
sm.add_mapping(1, 1, 1, 1, "a.js", "foo")
sm.add_mapping(2, 1, 2, 3, "a.js", "bar")
enc = sm.encode()
seg = sourcemap.decode_mappings(enc, sm.sources(), sm.names())
ok(len(seg) == 2 and seg[0]["name"] == "foo" and seg[1]["src_col"] == 3, "sourcemap 往返")
ok(seg[1]["source"] == "a.js" and sm.names() == ["foo", "bar"], "sourcemap 共享键与名字表")

# ---- proxy：方法转发与 proceed ----
class Calc:
    def __init__(self, base):
        self.base = base
    def add(self, x, y):
        return x + y + self.base

calc = Calc(1)
def handler(pr, m, args, proceed):
    return proceed() + 10
pr = proxy.create(calc, handler)
ok(pr.add(2, 3) == 16, "proxy 方法转发 + proceed")
ok(isinstance(pr, Calc), "proxy 保持 isinstance")

# ---- cordis：事件派发 / once / 服务 ----
ctx = cordis.Context()
seen = []
def on_ev(v):
    seen.append(v)
    return v + 1
ctx.on("e", on_ev)
ok(ctx.emit("e", 5) == None and seen == [5], "cordis emit")
r = ctx.serial("e", 7)
ok(r == [8] and seen == [5, 7], "cordis serial 收集返回值")
ctx.provide("svc", 42)
ok(ctx.get("svc") == 42 and ctx.get("nope", -1) == -1 and ctx.has("svc"), "cordis 服务表")

# ---- buildgraph：Graph/Node 类级方法与拓扑 ----
g2 = buildgraph.Graph("opt")
g2.add("n0", inputs=["a"], outputs=["o0"])
g2.add("n1", inputs=["a"], outputs=["o1"], deps=["n0"])
ok(g2.topo() == ["n0", "n1"], "buildgraph topo")
n0 = g2.get("n0")
ok(n0.id == "n0" and n0.inputs == ["a"] and n0.outputs == ["o0"] and n0.deps == [], "Node 属性")
ok(n0.__repr__() == "<Node n0>", "Node __repr__ 类级方法")
ok(g2.has("n1") and g2.dependencies("n1") == ["n0"] and g2.dependents("n0") == ["n1"], "Graph 查询")

print("ADV OPT", npass, "assertions PASSED")
