# 轻量属性元表（FEATURES §12.1）：@route / @inject / @serialize / @attr
# 挂函数 / 类 / 字段，编译或加载时进元表；反射、cordis、ServiceLoader、proxy 直接查。

# ---- 1. 函数属性 ----
@route("/users")
@inject
@serialize("json")
@attr("tag", "v1")
def get_users():
    return [1, 2, 3]

a = get_users.__attrs__
assert isinstance(a, dict)
assert a["route"] == "/users"
assert a["inject"] == True
assert a["serialize"] == "json"
assert a["tag"] == "v1"
assert getattr(get_users, "__attrs__")["route"] == "/users"
assert hasattr(get_users, "__attrs__")
assert "__attrs__" in dir(get_users)
assert get_users() == [1, 2, 3]

# 属性参数可以是定义处求值的表达式（加载时进元表，不执行用户处理器）
PREFIX = "/api"
@route(PREFIX + "/health")
def health():
    return "ok"
assert health.__attrs__["route"] == "/api/health"

# 通用 @attr(name=value) 形式
@attr(priority=9)
def worker():
    return 42
assert worker.__attrs__["priority"] == 9

# ---- 2. 普通运行时装饰器仍保持原有语义 ----
def wrap(fn):
    def inner():
        return fn() + 1
    return inner

@wrap
@route("/wrapped")
def base():
    return 10
assert base() == 11
assert base.__attrs__["route"] == "/wrapped"

# ---- 3. 类属性与字段属性 ----
@inject
@route("/svc")
@serialize
class Service:
    @serialize("json")
    @attr("required", True)
    name: str = "demo"

    @inject
    def run(self):
        return self.name

ca = Service.__attrs__
assert ca["inject"] == True
assert ca["route"] == "/svc"
assert ca["serialize"] == True
assert "__attrs__" in dir(Service)
assert "__field_attrs__" in dir(Service)

fa = Service.__field_attrs__
assert isinstance(fa, dict)
assert fa["name"]["serialize"] == "json"
assert fa["name"]["required"] == True
# 实例可读到类与字段元表
s = Service()
assert s.__attrs__["route"] == "/svc"
assert s.__field_attrs__["name"]["serialize"] == "json"
assert s.run.__attrs__["inject"] == True

# 无类型注解的字段同样支持
class Model:
    @serialize("csv")
    title = "t"
assert Model.__field_attrs__["title"]["serialize"] == "csv"

# ---- 4. 元表直接供反射 / cordis / ServiceLoader / proxy 查询 ----
import cordis
import util
import proxy

ctx = cordis.Context()
ctx.set("svc", Service())
assert ctx.get("svc").__attrs__["route"] == "/svc"

loader = util.ServiceLoader(Service)
loader.register("svc_impl", Service(), priority=1)
items = loader.providers()
assert len(items) == 1
assert items[0].__attrs__["route"] == "/svc"

p = proxy.create(Service(), lambda pr, m, args, proceed: proceed())
assert p.__attrs__["route"] == "/svc"

print("PASSED attributes")
