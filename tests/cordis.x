# cordis.x - 愿望清单第 3 节 + 4.3：Cordis 插件框架与可插拔处理器组合
import cordis
import util
import proxy
import spi_mod

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# ---- 服务注册表与继承 ----
ctx = cordis.Context()
ok(ctx.has("a") == False, "初始没有服务")
ctx.set("a", 1)
ok(ctx.get("a") == 1, "set/get")
ok(ctx.has("a"), "has")
ok(ctx.get("missing", 99) == 99, "get(name, default)")
ok(ctx.get("missing", default=98) == 98, "get 支持 default 关键字")
ok(ctx.get("missing") is None, "无默认返回 None")
ctx.provide("flag")
ok(ctx.has("flag"), "provide 仅声明存在")
ok(ctx.get("flag") is None, "provide 无名值")
err = ""
try:
    ctx.require("nope")
except LookupError:
    err = "LookupError"
ok(err == "LookupError", "require 缺失抛 LookupError")
ok(ctx.require("a") == 1, "require 取到服务")

# 子上下文继承服务并可在本地覆盖
child = ctx.fork()
ok(child.get("a") == 1, "子上下文继承父服务")
child.set("a", 100)
ok(child.get("a") == 100 and ctx.get("a") == 1, "子覆盖不影响父")
child.dispose()
ok(ctx.get("a") == 1, "子 dispose 后父仍正常")

# ---- 事件系统 ----
evs = []
def h1(v):
    evs.append(("h1", v))
def h2(v):
    evs.append(("h2", v))
d1 = ctx.on("ev", h1)
ctx.on("ev", h2)
ctx.emit("ev", 3)
ok(evs == [("h1", 3), ("h2", 3)], "on/emit 顺序")
ok(ctx.emit("none") is None, "emit 无监听不报错")

# prepend
evs2 = []
def p1():
    evs2.append("p1")
def p2():
    evs2.append("p2")
def n1():
    evs2.append("n1")
ctx.on("ord", n1)
ctx.on("ord", p1, True)
ctx.on("ord", p2, prepend=True)
ctx.emit("ord")
ok(evs2 == ["p2", "p1", "n1"], "prepend 监听排在前面（逆注册顺序）")

# once
onc = []
ctx.once("o", lambda: onc.append(1))
ctx.emit("o")
ctx.emit("o")
ok(onc == [1], "once 只触发一次")

# off 按函数、按事件、清空
ctx.off("ev", h1)
evs.clear()
ctx.emit("ev", 4)
ok(evs == [("h2", 4)], "off(event, fn) 移除指定监听")
ctx.off("ev")
evs.clear()
ctx.emit("ev", 5)
ok(evs == [], "off(event) 移除该事件全部监听")

# on 返回可释放句柄
evs.clear()
d1 = ctx.on("ev", h1)
ok(d1.disposed() == False, "Disposable.disposed 初始为 False")
d1.dispose()
ok(d1.disposed(), "Disposable.dispose 后标记 True")
ctx.emit("ev", 6)
ok(evs == [], "释放后监听不再触发")
d1.dispose()
ok(d1.disposed(), "重复 dispose 幂等")

# serial / parallel / bail
c3 = cordis.Context()
c3.on("p", lambda v: v + 1)
c3.on("p", lambda v: v * 2)
ok(c3.serial("p", 3) == [4, 6], "serial 按顺序收集返回值")
ok(c3.parallel("p", 3) == [4, 6], "parallel 收集返回值")
ok(c3.bail("p", 3) == 4, "bail 返回首个非 None")
c3.on("p", lambda v: None)
ok(c3.bail("p", 5) == 6, "bail 跳过 None 返回值")
cb = cordis.Context()
ok(cb.bail("p", 3) is None, "bail 无监听返回 None")

# 事件总线：父→子与子→父，兄弟隔离
croot = cordis.Context()
cA = croot.fork()
cB = croot.fork()
log = []
croot.on("t", lambda: log.append("root"))
cA.on("t", lambda: log.append("A"))
cB.on("t", lambda: log.append("B"))
croot.emit("t")
ok("root" in log and "A" in log and "B" in log, "父 emit 抵达子作用域监听")
log.clear()
cA.emit("t")
ok(log == ["A", "root"], "子 emit 冒泡到父且不波及兄弟")
log.clear()
croot.emit("t")
ok(log == ["root", "A", "B"], "根 emit 顺序：自身→子树")

# ---- effect 与 dispose ----
c4 = cordis.Context()
cleaned = []
c4.effect(lambda: lambda: cleaned.append("fn"))
class Res:
    def __init__(self):
        self.closed = False
    def dispose(self):
        self.closed = True
        cleaned.append("obj")
res = Res()
c4.effect(lambda: res)
c4.dispose()
ok(cleaned == ["obj", "fn"], "effect 逆序清理：支持对象 .dispose 与函数")
ok(res.closed, "对象型 disposer 被调用")

# ---- 插件 ----
c5 = cordis.Context()
plog = []
def plugin(c, cfg):
    plog.append(("start", cfg))
    c.on("x", lambda v: plog.append(("x", v)))
    c.on("dispose", lambda: plog.append(("bye",)))
    c.effect(lambda: lambda: plog.append(("effect",)))
f = c5.plugin(plugin, {"k": 1})
ok(f.is_active(), "新插件 fork 处于活动状态")
ok(f.ctx is not None, "fork.ctx 暴露子上下文")
ok(f.ctx.get("x_missing", 7) == 7 and f.ctx.has("a") == False, "fork.ctx 共享父服务链")
c5.set("rootv", 5)
ok(f.ctx.get("rootv") == 5, "父后续注册的服务对子上下文可见")
c5.emit("x", 7)
ok(plog == [("start", {"k": 1}), ("x", 7)], "插件在子上下文注册监听")
f.dispose()
ok(not f.is_active(), "dispose 后 fork 不活动")
plog.clear()
c5.emit("x", 8)
ok(plog == [], "插件监听随 fork 一起回收")

# dispose 事件与 effect 清理按序触发
c6 = cordis.Context()
order = []
def plugin2(c, cfg):
    c.on("dispose", lambda: order.append("event"))
    c.effect(lambda: lambda: order.append("effect1"))
    c.effect(lambda: lambda: order.append("effect2"))
f2 = c6.plugin(plugin2)
f2.dispose()
ok(order[0] == "event", "dispose 事件先触发")
ok(set(order) == {"event", "effect1", "effect2"}, "三个清理都执行")
f2.dispose()
ok(len(order) == 3, "重复 fork.dispose 幂等")

# 对象插件 apply(ctx, config)
class ObjPlugin:
    def __init__(self):
        self.started = False
    def apply(self, c, cfg):
        self.started = True
        c.set("obj_plugin", cfg)
op = ObjPlugin()
f3 = c6.plugin(op, "cfg1")
ok(op.started and f3.ctx.get("obj_plugin") == "cfg1", "对象插件 apply 生效")

# 类插件
class ClassPlugin:
    def apply(self, c, cfg):
        c.set("cls_plugin", cfg)
f4 = c6.plugin(ClassPlugin, 123)
ok(f4.ctx.get("cls_plugin") == 123, "类插件自动实例化后 apply")

# 插件注册失败：清理子上下文并向上传播
c7 = cordis.Context()
clean = []
def bad_plugin(c, cfg):
    c.on("boom", lambda: clean.append("boom"))
    c.effect(lambda: lambda: clean.append("cleanup"))
    raise ValueError("fail")
err = ""
try:
    c7.plugin(bad_plugin)
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "插件异常向上传播")
ok(clean == ["cleanup"], "失败插件的 effect 被回收")
clean.clear()
c7.emit("boom")
ok(clean == [], "失败插件的监听被回收")

# ---- 依赖注入 ----
c8 = cordis.Context()
injected = []
def needs(c, cfg):
    injected.append(c.require("svc"))
c8.inject(["svc"], needs)
ok(injected == [], "服务未就绪时 inject 不运行")
c8.set("svc", "S1")
ok(injected == ["S1"], "服务就绪后自动运行")
c8.set("svc", "S2")
ok(injected == ["S1"], "已运行的注入不重复触发")

# 多依赖
c9 = cordis.Context()
multi = []
c9.inject(["a", "b"], lambda c, cfg: multi.append((c.get("a"), c.get("b"))))
c9.set("a", 1)
ok(multi == [], "多依赖缺一不运行")
c9.set("b", 2)
ok(multi == [(1, 2)], "多依赖齐备后运行")

# plugin deps 延迟 + fork.ctx 动态解析
c10 = cordis.Context()
late = []
def late_plugin(c, cfg):
    late.append(cfg)
    c.set("result", cfg)
f5 = c10.plugin(late_plugin, "go", ["token"])
ok(f5.is_active(), "延迟插件 fork 先返回")
ok(f5.ctx is None, "依赖未满足时 fork.ctx 为 None")
ok(late == [], "依赖未满足不启动")
c10.set("token", "t")
ok(late == ["go"], "服务到达后启动")
ok(f5.ctx is not None and f5.ctx.get("result") == "go", "fork.ctx 延迟后可见")
# 未触发前 dispose 取消注入
c11 = cordis.Context()
f6 = c11.plugin(lambda c, cfg: None, None, ["never"])
f6.dispose()
c11.set("never", 1)
ok(not f6.is_active(), "取消的注入不再触发")

# logger 对象
lg = ctx.logger("demo")
ok(hasattr(lg, "info") and hasattr(lg, "warn"), "logger 提供分级方法")

# ---- 4.3 组合：SPI 发现 → Cordis 服务 → 代理拦截 → 事件派发 ----
concept Storage:
    def put(self, k, v) -> None: pass
    def size(self) -> int: pass

loader = util.ServiceLoader(Storage)
loader.load(spi_mod)
ok(loader.count() == 3, "SPI 发现 3 个 Storage 实现")

app = cordis.Context()
names = loader.names()
provs = loader.providers()
for i in range(len(names)):
    app.set("store." + names[i], provs[i])
ok(app.has("store.MemStore") and app.has("store.DiskStore"), "实现注册为 Cordis 服务")

# 代理拦截 MemStore：审计每次 put
audit = []
def audit_advice(m, args, proceed):
    audit.append(m)
    return proceed()
mem = app.get("store.MemStore")
wrapped = proxy.aop(mem, audit_advice)
app.provide("store.audited", wrapped)

# 插件依赖代理服务：监听 put 事件转发到被代理的 store
handler_log = []
def audit_plugin(c, cfg):
    st = c.require("store.audited")
    c.on("put", lambda k, v: handler_log.append((k, v, st.put(k, v))))
fp = app.plugin(audit_plugin, None, ["store.audited"])
ok(fp.ctx is not None, "组合插件注入成功")
app.emit("put", "x", 1)
ok(audit == ["put"], "代理 advice 被触发")
ok(mem.size() == 1, "调用落到真实 MemStore")
ok(handler_log == [("x", 1, None)], "事件携带参数抵达插件")
# 收尾回收
fp.dispose()
app.emit("put", "y", 2)
ok(mem.size() == 1, "插件释放后事件不再转发")

print("cordis: " + str(npass) + " assertions PASSED")
