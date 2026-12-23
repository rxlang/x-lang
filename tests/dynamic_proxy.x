# dynamic_proxy.x - 愿望清单第 3 节：仿 Java 动态代理 / 子类代理 / 拦截调用
import proxy

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# ---- 子类代理（CGLIB 风格）----
class Calc:
    scale = 10
    def __init__(self, base):
        self.base = base
    def add(self, a, b):
        return a + b + self.base
    def mul(self, a, b):
        return a * b

c = Calc(1)
seen = []
def h(pr, m, args, proceed):
    seen.append(m)
    return proceed() * 2

p = proxy.create(c, h)
ok(isinstance(p, Calc), "子类代理 isinstance 原类")
ok(p.add(2, 3) == 12, "proceed 调原方法并叠加拦截")
ok(p.mul(2, 3) == 12, "第二个方法同样被拦截")
ok(seen == ["add", "mul"], "handler 收到方法名与调用顺序")
ok(p.base == 1, "目标实例字段被复制到代理")
ok(p.scale == 10, "类属性可经代理访问")
ok(c.add(2, 3) == 6, "原对象未被修改")

# handler 改写参数：proceed(new_args)
def h2(pr, m, args, proceed):
    if m == "add":
        return proceed([args[0] * 10, args[1]])
    return proceed()
p2 = proxy.create(c, h2)
ok(p2.add(2, 3) == 24, "proceed 传入新参数")
ok(p2.mul(2, 3) == 6, "proceed 无参沿用原参数")

# 未声明方法经 __getattr__ 转发
dyn = []
def h3(pr, m, args, proceed):
    dyn.append((m, len(args)))
    return "dyn:" + m
p3 = proxy.subclass(c, h3)
ok(p3.brand_new(1, 2, 3) == "dyn:brand_new", "未声明方法动态生成并转发")
ok(dyn == [("brand_new", 3)], "动态方法收到正确参数个数")

# 对象 handler：Java InvocationHandler 风格 invoke(proxy, method, args)
class Handler:
    def __init__(self):
        self.calls = []
        self.proxy = None
    def invoke(self, pr, m, args):
        self.calls.append(m)
        self.proxy = pr
        if m == "mul":
            return -1
        return "H:" + m
hh = Handler()
p4 = proxy.create(c, hh)
ok(p4.add(1, 1) == "H:add", "invoke 风格 handler 分派")
ok(p4.mul(1, 1) == -1, "invoke 风格可短路任意方法")
ok(hh.calls == ["add", "mul"], "invoke 记录调用")
ok(hh.proxy is p4, "invoke 收到代理自身")

# ---- 动态代理（JDK Proxy 风格）----
interface Greeter:
    def greet(self, name, times) -> str:
        pass

class GreeterImpl:
    def greet(self, name, times):
        return "hi " + name

def greet_h(pr, m, args, proceed):
    if m == "greet":
        return "greet:" + args[0] + "x" + str(args[1])
    return "other:" + m

g = proxy.dynamic([Greeter], greet_h)
ok(isinstance(g, Greeter), "动态代理满足接口")
ok(g.greet("bob", 2) == "greet:bobx2", "接口方法转发给 handler")
ok(g.extra(1) == "other:extra", "接口外方法也经 __getattr__ 转发")
ok(proxy.create(None, greet_h, [Greeter]).greet("a", 1) == "greet:ax1",
   "create(None, handler, interfaces) 等价于 dynamic")
# 临时实例的方法值在实例本身释放后仍可调用（闭包强持有代理对象，不能悬垂）
saved_proxy_method = proxy.create(None, greet_h, [Greeter]).greet
ok(saved_proxy_method("z", 4) == "greet:zx4", "代理方法值脱离实例后仍可调用")

class Inv:
    def invoke(self, pr, m, args):
        return m + "(" + str(len(args)) + ")"
g2 = proxy.dynamic(Greeter, Inv())
ok(isinstance(g2, Greeter), "单接口（非列表）也可用")
ok(g2.greet("x", 1) == "greet(2)", "接口方法带 self 的参数计数")

# 纯接口方法没有原实现，proceed 报 NotImplementedError
err = ""
def bad_h(pr, m, args, proceed):
    return proceed()
g3 = proxy.dynamic([Greeter], bad_h)
try:
    g3.greet("x", 1)
except NotImplementedError as e:
    err = "NotImplementedError"
ok(err == "NotImplementedError", "无原实现时 proceed 抛 NotImplementedError")

# concept 结构化匹配
concept Speaker:
    def speak(self, who) -> str: pass
sp = proxy.dynamic([Speaker], Inv())
ok(isinstance(sp, Speaker), "动态代理满足 concept")
ok(sp.speak("me") == "speak(1)", "concept 方法被代理")

# 目标为类（非实例）：生成子类但无可移交的原实现
pcls = proxy.create(Calc, h3, None)
err2 = ""
try:
    pcls.new_m(1)
except Exception as e:
    err2 = str(e)
ok(err2 == "", "handler 不调 proceed 时正常分派")
def call_proceed(pr, m, args, proceed):
    return proceed()
pcls2 = proxy.create(Calc, call_proceed, None)
err3 = ""
try:
    pcls2.add(1, 2)
except NotImplementedError as e:
    err3 = "NotImplementedError"
ok(err3 == "NotImplementedError", "类目标无原实现时 proceed 抛错")

# ---- AOP 环绕通知链 ----
class Svc:
    def __init__(self):
        self.v = 0
    def calc(self, x):
        self.v = self.v + 1
        return x + 1

svc = Svc()
trace = []
def a1(m, args, proceed):
    trace.append("a1-before")
    r = proceed()
    trace.append("a1-after")
    return r * 10
def a2(m, args, proceed):
    trace.append("a2-before")
    r = proceed([args[0] + 1])
    trace.append("a2-after")
    return r + 5

ap = proxy.aop(svc, a1, a2)
ok(ap.calc(3) == 100, "多层 advice：a2 改参数得 calc(4)+5=10，a1 外层乘 10")
ok(trace == ["a1-before", "a2-before", "a2-after", "a1-after"], "advice 顺序：先注册在外")
ok(svc.v == 1, "末尾落到原方法一次")

cut = []
def short_circuit(m, args, proceed):
    cut.append(m)
    return 0
ap2 = proxy.aop(svc, short_circuit, a1)
ok(ap2.calc(9) == 0, "advice 可不调 proceed 短路")
ok(cut == ["calc"] and trace[-1] == "a1-after", "短路时后续 advice 不执行")

class Around:
    def invoke(self, m, args, proceed):
        return proceed() + 1000
ap3 = proxy.aop(svc, Around())
ok(ap3.calc(1) == 1002, "对象 advice 走 invoke(m, args, proceed)")

# type() 三参动态建类 + 代理组合
Dyn = type("Dyn", (Svc,), {})
d = Dyn()
ok(d.calc(1) == 2, "type 三参动态建类可继承原方法")
dp = proxy.create(d, lambda pr, m, args, proceed: proceed() * 3)
ok(dp.calc(4) == 15, "动态建类实例可被代理")

print("dynamic_proxy: " + str(npass) + " assertions PASSED")
