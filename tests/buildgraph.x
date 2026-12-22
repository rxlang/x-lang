# buildgraph.x - 愿望清单 4.5：增量构建 DAG / 账本 / 计划 / 产物回收
import os
import shutil
import json
import buildgraph
import incremental

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

D = "/tmp/__xen_buildgraph_test__"
if os.path.exists(D):
    shutil.rmtree(D)
os.makedirs(D)

def wf(path, text):
    with open(path, "w") as f:
        f.write(text)

def rf(path):
    with open(path) as f:
        return f.read()

# ---- 指纹工具与 XECCH 同口径 ----
A = D + "/a.txt"
B = D + "/b.txt"
L = D + "/graph.json"
wf(A, "aa")
wf(B, "bb")
st = buildgraph.file_stat(A)
ok(st["exists"] == True and st["size"] == 2, "file_stat 读取 size")
ok(st["mtime"] > 0, "file_stat 读取 mtime")
stm = buildgraph.file_stat(D + "/nope.txt")
ok(stm["exists"] == False and stm["size"] == 0, "file_stat 缺失文件")
fpA = buildgraph.file_fingerprint(A)
ok(fpA.startswith("F|") and A in fpA and fpA.endswith("|2"), "file_fingerprint 含 path/mtime/size")
ok(buildgraph.file_fingerprint(D + "/nope.txt") == "M|" + D + "/nope.txt", "缺失文件指纹")
f1 = buildgraph.fingerprints([A, B])
f2 = buildgraph.fingerprints([B, A, B])
ok(f1 == f2 and len(f1) == 64, "fingerprints 排序去重且稳定")
ok(buildgraph.hash_file(A) != buildgraph.hash_file(B), "hash_file 内容哈希不同")
ok(buildgraph.hash_file(D + "/nope.txt") is None, "hash_file 缺失返回 None")
ok(len(buildgraph.hash_file(A)) == 64, "hash_file 返回 sha256 十六进制")
bid = buildgraph.build_id()
ok(bid != "" and bid == buildgraph.xcache_build_id(), "build_id 与 XECCH 的 buildId 一致")
ok(incremental.build_id() == bid, "incremental 模块导出同一实现")
ok(buildgraph.DEFAULT_LEDGER == ".xen-build.json", "默认账本路径常量")

# ---- 声明节点 / 边 / 拓扑 ----
g = buildgraph.Graph("demo")
ok(g.name == "demo", "Graph 名称")
na = g.add("compile_a", inputs=[A], outputs=[D + "/a.out"], stamp="v1")
nb = g.add("compile_b", inputs=[B], outputs=[D + "/b.out"], stamp="v1")
nc = g.add("bundle", inputs=[], outputs=[D + "/bundle.out"], deps=["compile_a", "compile_b"], stamp="v1")
ok(na.id == "compile_a" and na.inputs == [A] and na.stamp == "v1", "add 返回 Node 元信息")
ok(g.has("bundle") and g.get("bundle").id == "bundle", "has/get")
ok(g.get("none") is None, "get 不存在返回 None")
ok(g.ids() == ["compile_a", "compile_b", "bundle"], "ids 保持声明顺序")
ok(len(g.nodes()) == 3, "nodes() 返回 Node 列表")
ok(g.edges() == [("compile_a", "bundle"), ("compile_b", "bundle")], "edges 为 (依赖->节点) 对")
ok(g.dependencies("bundle") == ["compile_a", "compile_b"], "dependencies")
ok(g.dependents("compile_a") == ["bundle"], "dependents")
ok(g.topo() == ["compile_a", "compile_b", "bundle"], "拓扑排序")
ok(g.topo(targets=["compile_a"]) == ["compile_a"], "targets 仅取祖先闭包")
ok(g.topo(targets=["bundle"]) == ["compile_a", "compile_b", "bundle"], "targets 包含全部祖先")

# 独立节点按声明顺序
gind = buildgraph.Graph()
gind.add("x", inputs=[A], outputs=[])
gind.add("y", inputs=[B], outputs=[])
ok(gind.topo() == ["x", "y"], "独立节点保持声明顺序")

# 重复 / 空 id
err = ""
try:
    g.add("compile_a")
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "重复节点 id 抛 ValueError")
err = ""
try:
    g.add("")
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "空节点 id 抛 ValueError")

# 未定义依赖
gbad = buildgraph.Graph()
gbad.add("a", deps=["ghost"])
err = ""
try:
    gbad.topo()
except Exception as e:
    err = str(e)
ok("ghost" in err, "依赖未知节点报错含节点名")
try:
    gbad.plan(D + "/bad.json")
except Exception as e:
    err = str(e)
ok("ghost" in err, "plan 同样校验未知依赖")

# 循环依赖
gc = buildgraph.Graph()
gc.add("a", deps=["b"])
gc.add("b", deps=["c"])
gc.add("c", deps=["a"])
err = ""
try:
    gc.topo()
except Exception as e:
    err = str(e)
ok("循环依赖" in err and "a" in err and "b" in err and "c" in err,
   "循环依赖报错含环节点: " + err)

# ---- plan / build 基本流程 ----
built_log = []
def executor(node):
    built_log.append(node.id)
    parts = []
    for p in node.inputs:
        parts.append(rf(p))
    for d in node.deps:
        parts.append(rf(g.get(d).outputs[0]))
    wf(node.outputs[0], "+".join(parts) + ":" + node.stamp)

p1 = g.plan(L)
ok(p1.dirty == ["compile_a", "compile_b", "bundle"], "首次 plan 全脏（拓扑序）")
ok(p1.clean == [], "首次无干净节点")
ok(p1.reasons["compile_a"] == "no_record", "无账本记录原因 no_record")
ok(p1.up_to_date == False and len(p1) == 3, "plan 未就绪 / len 为脏数")
ok(list(p1) == p1.dirty, "plan 可迭代脏节点")
ok(p1.is_dirty("bundle") and not p1.is_clean("bundle"), "is_dirty/is_clean")
ok(p1.reason("bundle") == "no_record", "reason 取原因")
ok(p1.reason("compile_a") != None, "reason 返回字符串")
d_plan = p1.to_dict()
ok(d_plan["dirty"] == p1.dirty and d_plan["up_to_date"] == False, "to_dict 可序列化")

r1 = g.build(executor, L)
ok(r1.built == ["compile_a", "compile_b", "bundle"], "首次构建按拓扑执行全部节点")
ok(r1.skipped == [], "首次无跳过")
ok(len(r1) == 3 and list(r1) == r1.built, "BuildResult len/迭代")
ok(r1.up_to_date == False, "有构建动作时 up_to_date=False")
ok(r1.plan is not None and r1.plan.up_to_date == False, "BuildResult 带 plan")
ok(os.path.exists(D + "/a.out") and os.path.exists(D + "/bundle.out"), "产出文件生成")
ok(rf(D + "/a.out") == "aa:v1", "a.out 内容")
ok(rf(D + "/bundle.out") == "aa:v1+bb:v1:v1", "bundle 汇总上游产出")
ok(os.path.exists(L), "账本落盘")

p2 = g.plan(L)
ok(p2.dirty == [] and p2.up_to_date == True, "二次 plan 全部干净")
ok(len(p2) == 0 and list(p2) == [], "干净 plan 长度为 0")
ok(p2.clean == ["compile_a", "compile_b", "bundle"], "clean 列表")
ok(p2.reason("compile_a") is None, "干净节点无原因")
ok(p2.is_clean("bundle") and not p2.is_dirty("bundle"), "is_clean")
built_log.clear()
r2 = g.build(executor, L)
ok(r2.built == [] and len(r2) == 0, "二次构建无动作")
ok(r2.skipped == ["compile_a", "compile_b", "bundle"], "全部跳过")
ok(r2.up_to_date == True, "无动作时 up_to_date=True")
ok(built_log == [], "干净时 executor 不被调用")

# ---- 输入变化与摘要传播 ----
wf(A, "aa-changed")   # 长度变化 → mtime+size 指纹变化
p3 = g.plan(L)
ok(p3.dirty == ["compile_a", "bundle"], "输入变化只影响自身及下游")
ok(p3.is_clean("compile_b"), "无关分支保持干净")
ok(p3.reasons["compile_a"] == "fingerprint_changed", "输入变化原因")
ok(p3.reasons["bundle"] == "fingerprint_changed", "下游指纹随依赖摘要传播")
built_log.clear()
r3 = g.build(executor, L)
ok(r3.built == ["compile_a", "bundle"], "只重建脏分支")
ok(built_log == ["compile_a", "bundle"], "执行顺序为拓扑序")
ok(r3.skipped == ["compile_b"], "干净节点跳过")
ok("aa-changed" in rf(D + "/bundle.out"), "新内容传播到下游产出")

# ---- 产出缺失 ----
os.remove(D + "/bundle.out")
p4 = g.plan(L)
ok(p4.dirty == ["bundle"] and p4.reasons["bundle"] == "missing_output", "产出缺失原因")
r4 = g.build(executor, L)
ok(r4.built == ["bundle"] and r4.skipped == ["compile_a", "compile_b"], "只补建缺失产出")

# ---- stamp / meta / action 参与指纹 ----
g.remove("bundle")
ok(not g.has("bundle") and g.get("bundle") is None, "remove 删除节点")
g.add("bundle", outputs=[D + "/bundle.out"], deps=["compile_a", "compile_b"], stamp="v2")
p5 = g.plan(L)
ok(p5.dirty == ["bundle"] and p5.reasons["bundle"] == "fingerprint_changed", "stamp 变化触发重建")
g.build(executor, L)
ok(rf(D + "/bundle.out").endswith(":v2"), "stamp 更新进产出")

g.remove("bundle")
g.add("bundle", outputs=[D + "/bundle.out"], deps=["compile_a", "compile_b"], stamp="v2", meta={"minify": True})
p6 = g.plan(L)
ok(p6.dirty == ["bundle"], "meta 变化触发重建")
g.build(executor, L)
g.remove("bundle")
g.add("bundle", outputs=[D + "/bundle.out"], deps=["compile_a", "compile_b"], stamp="v2",
      meta={"minify": True}, action="bundle-cmd")
p6b = g.plan(L)
ok(p6b.dirty == ["bundle"], "action 字符串身份变化触发重建")

# ---- build_id 变化整体失效（模拟编译器升级）----
with open(L) as f:
    led = json.load(f)
led["build_id"] = "exe:0:0"
with open(L, "w") as f:
    f.write(json.dumps(led))
p7 = g.plan(L)
ok(p7.dirty == ["compile_a", "compile_b", "bundle"], "build_id 变化使全图失效")
ok(p7.reasons["compile_a"] == "build_id_changed", "build_id 变化原因")
g.build(executor, L)
with open(L) as f:
    led2 = json.load(f)
ok(led2["build_id"] == buildgraph.build_id(), "构建后账本记录当前 build_id")
ok(g.plan(L).up_to_date, "重建后恢复干净")

# ---- force / targets ----
pf = g.plan(L, force=True)
ok(pf.dirty == ["compile_a", "compile_b", "bundle"] and pf.reasons["compile_a"] == "forced",
   "force=True 强制全脏")

# targets 限定构建范围（独立分支）
gt = buildgraph.Graph()
gt.add("x", inputs=[A], outputs=[D + "/x.out"], stamp="v1")
gt.add("y", inputs=[B], outputs=[D + "/y.out"], stamp="v1")
LT = D + "/t.json"
def ex2(node):
    wf(node.outputs[0], rf(node.inputs[0]) + "!" + node.stamp)
gt.build(ex2, LT)
ok(os.path.exists(D + "/x.out") and os.path.exists(D + "/y.out"), "双节点构建完成")
wf(A, "aa-changed-more")
pt = gt.plan(LT, targets=["y"])
ok(pt.order == ["y"] and pt.dirty == [], "targets 限定 plan 范围")
rt = gt.build(ex2, LT, targets=["y"])
ok(rt.built == [] and rt.skipped == ["y"], "targets 不构建范围外脏节点")
rx = gt.build(ex2, LT, targets=["x"])
ok(rx.built == ["x"], "targets 构建指定节点")
ok(gt.plan(LT).up_to_date, "全部重新干净")

# ---- 可调用 action（无需 executor）与对象 executor ----
ga = buildgraph.Graph()
def action_fn(node):
    wf(node.outputs[0], "from-action:" + node.stamp)
ga.add("act", inputs=[A], outputs=[D + "/act.out"], stamp="s1", action=action_fn)
LA = D + "/a_ledger.json"
ra = ga.build(None, LA)
ok(ra.built == ["act"] and rf(D + "/act.out") == "from-action:s1", "节点 action 直接作为执行器")

class ExecObj:
    def __init__(self):
        self.calls = []
    def build(self, node):
        self.calls.append(node.id)
        wf(node.outputs[0], "obj:" + node.stamp)
eo = ExecObj()
gb = buildgraph.Graph()
gb.add("o1", inputs=[A], outputs=[D + "/o1.out"], stamp="s1")
ok(gb.build(eo, D + "/o.json").built == ["o1"], "executor 对象带 build(node)")
ok(eo.calls == ["o1"] and rf(D + "/o1.out") == "obj:s1", "build(node) 被调用")

# ---- 产出校验失败 ----
gv = buildgraph.Graph()
gv.add("v", inputs=[A], outputs=[D + "/never.out"], stamp="v1")
err = ""
try:
    gv.build(lambda node: None, D + "/v.json")
except Exception as e:
    err = str(e)
ok("never.out" in err and "v" in err, "未产出声明文件报错含节点与路径: " + err)
pv = gv.plan(D + "/v.json")
ok(pv.reasons["v"] == "no_record", "校验失败的节点不写入账本")
err = ""
try:
    gv.build(None, D + "/v.json")
except Exception as e:
    err = str(e)
ok("executor" in err or "action" in err, "无 executor 且无 action 报错")

# ---- 缺少 executor 之外：节点没有任何输出允许 ----
gn = buildgraph.Graph()
gn.add("noop", inputs=[], outputs=[], stamp="v1")
resn = gn.build(lambda node: None, D + "/n.json")
ok(resn.built == ["noop"], "无声明产出的节点也可构建")
ok(gn.plan(D + "/n.json").up_to_date, "无产出节点账本仍记录指纹")

# ---- 账本对象 API ----
lb = buildgraph.Ledger(L)
ok(len(lb) == 3 and "bundle" in list(lb), "Ledger 可 len/迭代")
rec = lb.get("bundle")
ok(rec["fingerprint"] != "" and rec["outputs"][0] == D + "/bundle.out", "Ledger.get 记录")
ok(lb.build_id() == buildgraph.build_id(), "Ledger.build_id")
ent = lb.entries()
ok("compile_a" in ent and ent["compile_a"]["stamp"] == "v1", "Ledger.entries")
ok(lb.remove("compile_a"), "Ledger.remove")
ok(len(lb) == 2, "remove 后条目减少")
lb.save()
ok(len(buildgraph.Ledger(L)) == 2, "Ledger.save 落盘可重载")
lb.clear()
ok(len(lb) == 0 and len(buildgraph.Ledger(L)) == 0, "Ledger.clear 后落盘为空")

# 缺失账本初始化
lnew = buildgraph.Ledger(D + "/missing.json")
ok(len(lnew) == 0, "缺失账本按空处理")
ok(lnew.build_id() == buildgraph.build_id(), "新账本 build_id 取当前")

# 损坏账本
with open(D + "/broken.json", "w") as f:
    f.write("{not json")
err = ""
try:
    buildgraph.Graph().plan(D + "/broken.json")
except Exception as e:
    err = str(e)
ok("损坏" in err, "损坏账本抛 ValueError 含提示")

# ---- prune / clean 产物回收 ----
gp = buildgraph.Graph()
gp.add("p1", inputs=[A], outputs=[D + "/p1.out", D + "/p1.extra"], stamp="v1")
gp.add("p2", inputs=[B], outputs=[D + "/p2.out"], deps=["p1"], stamp="v1")
LP = D + "/p.json"
def exp(node):
    for o in node.outputs:
        wf(o, "out")
gp.build(exp, LP)
ok(os.path.exists(D + "/p1.out") and os.path.exists(D + "/p1.extra") and os.path.exists(D + "/p2.out"),
   "prune 前置产出齐全")
# p2 被移出图 → 产物应被回收
gp.remove("p2")
removed = gp.prune(LP)
ok(D + "/p2.out" in removed, "prune 回收已删除节点的产物")
ok(not os.path.exists(D + "/p2.out"), "删除节点产物文件已删")
ok(os.path.exists(D + "/p1.out") and os.path.exists(D + "/p1.extra"), "仍在图中的产物保留")
ok(gp.prune(LP) == [], "重复 prune 无动作")
ok("p2" not in list(buildgraph.Ledger(LP)), "账本删除已回收节点条目")
# 输出清单缩小：p1 去掉 p1.extra
gp.remove("p1")
gp.add("p1", inputs=[A], outputs=[D + "/p1.out"], stamp="v1")
removed2 = gp.prune(LP)
ok(D + "/p1.extra" in removed2 and not os.path.exists(D + "/p1.extra"), "prune 回收缩小的旧输出")
ok(os.path.exists(D + "/p1.out"), "保留仍声明的输出")
# clean 清空全部产物与账本
gp.build(exp, LP)
removed3 = gp.clean(LP)
ok(D + "/p1.out" in removed3 and not os.path.exists(D + "/p1.out"), "clean 删除全部产物")
ok(len(buildgraph.Ledger(LP)) == 0, "clean 清空账本条目")
ok(gp.plan(LP).dirty == ["p1"], "clean 后 plan 全部重建")

# ---- 模块级函数 / incremental 别名 ----
gi = incremental.Graph("inc")
gi.add("one", inputs=[A], outputs=[D + "/one.out"], stamp="v1")
LI = D + "/inc.json"
def exi(node):
    wf(node.outputs[0], "inc:" + rf(node.inputs[0]))
ri = incremental.build(gi, executor=exi, ledger=LI)
ok(ri.built == ["one"], "incremental.build 模块级函数 + 关键字参数")
ok(incremental.plan(gi, ledger=LI).up_to_date, "incremental.plan 模块级函数")
ok(incremental.prune(gi, ledger=LI) == [], "incremental.prune 模块级函数")
inc_clean = incremental.clean(gi, ledger=LI)
ok(D + "/one.out" in inc_clean, "incremental.clean 模块级函数")

# ---- 回归：JIT 属性 IC 链式临时实例访问（f().field 的引用计数顺序）----
gh = buildgraph.Graph()
gh.add("hot", inputs=[A], outputs=[D + "/hot.out"], stamp="v1")
def hot_loop(n):
    r = ""
    for i in range(n):
        r = gh.get("hot").outputs[0]
    return r
ok(hot_loop(3) == D + "/hot.out", "链式临时实例属性访问（首次调用）")
ok(hot_loop(200) == D + "/hot.out", "链式临时实例属性访问（热循环，JIT 路径）")

shutil.rmtree(D)
print("buildgraph: " + str(npass) + " assertions PASSED")
