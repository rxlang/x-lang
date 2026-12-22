# spi_loader.x - 愿望清单第 3 节：SPI util.ServiceLoader
import util
import spi_mod
import spi_mod2

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

concept Storage:
    def put(self, k, v) -> None: pass
    def size(self) -> int: pass

# ---- 空 loader 基础面 ----
ld = util.ServiceLoader(Storage)
ok(ld.count() == 0 and len(ld) == 0, "初始为空")
ok(ld.first() is None, "empty first() 为 None")
ok(ld.get("MemStore") is None, "empty get() 为 None")
ok(ld.names() == [], "empty names() 为空列表")
ok(list(ld) == [], "empty 迭代为空")
ok(ld.service is Storage, "service 属性记录服务类型")

# ---- 扫描模块命名空间 ----
added = ld.load(spi_mod)
ok(added == 3, "扫描 spi_mod 到 3 个提供者（2 类 + 1 实例）")
ok(ld.names() == ["DiskStore", "MemStore", "SHARED"], "按模块内名称稳定排序")
ok(ld.count() == 3 and len(ld) == 3, "count()/len 同步")
provs = ld.providers()
ok(len(provs) == 3, "providers() 返回全部")
ok("Unrelated" not in ld.names(), "不满足概念的类被排除")
ok("_private_store" not in ld.names(), "下划线开头的私有名被跳过")
ok("Storage" not in ld.names(), "概念自身不被当作实现")
# 自动实例化的类可直接使用
first = ld.first()
first.put("k", 1)
ok(first.size() == 1, "first() 返回可用实例")
# 模块级实例被直接登记（同一对象）
shared = ld.get("SHARED")
ok(shared is spi_mod.SHARED, "模块级实例直接登记不复制")
shared.put("a", 9)
ok(spi_mod.SHARED.size() == 1, "登记的是模块实例本身")
# get 按名字取
mem = ld.get("MemStore")
ok(mem is not None and mem.size() == 0, "get(name) 取指定实现")

# 重复 load 幂等
added2 = ld.load(spi_mod)
ok(added2 == 0 and ld.count() == 3, "重复 load 同一模块不重复登记")

# 多模块列表与字典形式
ldm = util.ServiceLoader(Storage)
n1 = ldm.load([spi_mod, spi_mod2])
ok(n1 == 4 and "NetStore" in ldm.names(), "load 接受模块列表")
ldd = util.ServiceLoader(Storage)
n2 = ldd.load({"m": spi_mod, "m2": spi_mod2})
ok(n2 == 4 and ldd.count() == 4, "load 接受字典（取 values）")
# 字符串形式：已知内建模块名可解析但不报错
n3 = ldm.load("util")
ok(n3 == 0, "load(字符串) 无匹配时返回 0")

# 便捷函数 load_services
lds = util.load_services(Storage, spi_mod)
ok(lds.count() == 3 and lds.names() == ["DiskStore", "MemStore", "SHARED"],
   "util.load_services 一步创建并扫描")

# ---- interface 名义匹配 ----
interface Named:
    def label(self) -> str: pass
ldi = util.ServiceLoader(Named)
ni = ldi.load(spi_mod)
ok(ni == 1 and ldi.names() == ["NamedImpl"], "interface 按类链匹配实现")
ok(ldi.first().label() == "named-impl", "接口实现可直接调用")

# ---- 按类型名字符串筛选 ----
ldn = util.ServiceLoader("NamedImpl")
nn = ldn.load(spi_mod)
ok(nn == 1 and ldn.names() == ["NamedImpl"], "字符串类型名筛选")
ldwrong = util.ServiceLoader("NoSuchType")
ok(ldwrong.load(spi_mod) == 0, "不存在的类型名不匹配")

# ---- 手工登记与优先级 ----
ldp = util.ServiceLoader(Storage)
ldp.register("low", "L", 1)
ldp.register("high", "H", 10)
ldp.register("mid", "M", 5)
ok(ldp.names() == ["high", "mid", "low"], "priority 降序")
ok(ldp.first() == "H", "first() 取最高优先级")
ok(ldp.get("mid") == "M", "get 无视优先级按名取")
# 同优先级保持登记顺序
ldp.register("mid2", "M2", 5)
ok(ldp.names() == ["high", "mid", "mid2", "low"], "同优先级稳定按登记顺序")
# 关键字形式
ldp.register("kw", "K", priority=20)
ok(ldp.names()[0] == "kw", "register 支持 priority 关键字")
ok(list(ldp) == ["K", "H", "M", "M2", "L"], "迭代按优先级输出")
ok(len(ldp) == 5, "len 计入手工登记")

# 手工与扫描混合
ldm.register("top", "T", 100)
ok(ldm.first() == "T" and ldm.count() == 5, "手工登记插到扫描结果前")

# clear
ldp.clear()
ok(ldp.count() == 0 and len(ldp) == 0, "clear 清空")

# ---- 错误处理 ----
err = ""
try:
    util.ServiceLoader(123)
except TypeError as e:
    err = "TypeError"
ok(err == "TypeError", "非类/非字符串服务类型抛 TypeError")

print("spi_loader: " + str(npass) + " assertions PASSED")
