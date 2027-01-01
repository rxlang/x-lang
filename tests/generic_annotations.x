# generic_annotations.x - 泛型注解：Frag[] / list[Frag] / unknown[]
#
# 覆盖：
#   1. 三种写法等价并规范化为 list<T> / dict<K, V>（注解元数据、type 别名）
#   2. 容器泛型的运行时检查（satisfies / as / instanceof）：list/set/dict/tuple 逐元素校验
#   3. unknown / any 作为元素类型、自定义类泛型擦除参数按基类型检查
#   4. 嵌套、可空、联合、数组叠加（Frag[][]、(Frag | int)[]）
# 全部为确定性断言；无异常时打印 "GENERIC_ANNOTATIONS PASSED"。

class Frag:
    def __init__(self, text):
        self.text = text

def expect_fail(fn, needle):
    try:
        fn()
    except TypeError as e:
        msg = str(e)
        assert needle in msg, "错误文案缺少 '" + needle + "': " + msg
        return
    raise AssertionError("应当拒绝但通过了: " + needle)

# ---------------------------------------------------------------- 1. 语法与规范化元数据
def render(frags: Frag[], named: list[Frag], angle: list<Frag>, loose: unknown[]) -> list[Frag]:
    return named

anno = render.__annotations__
assert anno["frags"] == "list<Frag>", "Frag[] 规范化为 list<Frag>"
assert anno["named"] == "list<Frag>", "list[Frag] 规范化为 list<Frag>"
assert anno["angle"] == "list<Frag>", "list<Frag> 保持不变"
assert anno["loose"] == "list<unknown>", "unknown[] 规范化为 list<unknown>"
assert anno["return"] == "list<Frag>", "返回注解同样解析"

class Page:
    blocks: Frag[] = []
    index: dict[str, list[Frag]] = {}
    extra: unknown[] = []
    cell: Frag[][] = []

assert Page.__annotations__["blocks"] == "list<Frag>", "类字段 Frag[]"
assert Page.__annotations__["index"] == "dict<str, list<Frag>>", "嵌套 dict[str, list[Frag]]"
assert Page.__annotations__["extra"] == "list<unknown>", "类字段 unknown[]"
assert Page.__annotations__["cell"] == "list<list<Frag>>", "Frag[][] 叠加数组"

def plain(frags: Frag = None) -> Frag:
    return frags
assert plain.__annotations__["frags"] == "Frag" and plain.__annotations__["return"] == "Frag"

# 泛型别名：Frag[] 等价 list<Frag>，可作运行时描述串
type Frags = Frag[]
type AnyList = unknown[]
type AnyValue = unknown
type IntList = int[]
assert Frags == "list<Frag>", "type Frags = Frag[]"
assert AnyList == "list<unknown>", "type AnyList = unknown[]"
assert AnyValue == "unknown", "type AnyValue = unknown 不再 NameError"
assert IntList == "list<int>", "type IntList = int[]"

# ---------------------------------------------------------------- 2. 运行时检查
frags = [Frag("a"), Frag("b")]
assert (frags satisfies Frag[]) == frags, "Frag[] 接受 Frag 列表"
assert len(frags satisfies list[Frag]) == 2, "list[Frag] 接受"
assert len(frags satisfies list<Frag>) == 2, "尖括号写法同样接受"
assert len([] satisfies list[Frag]) == 0, "空列表满足任意元素类型"
mixed = [1, "two", None, Frag("x")]
assert (mixed satisfies unknown[]) == mixed, "unknown[] 接受任意列表"
assert (mixed satisfies list[unknown]) == mixed, "list[unknown] 接受任意列表"
assert (mixed satisfies list[any]) == mixed, "list[any] 接受任意列表"

aliasList = [Frag("a")]
assert (aliasList satisfies Frags) == aliasList, "别名 Frags 用于 satisfies"

d = {"a": [Frag("x")]}
assert (d satisfies dict[str, list[Frag]]) == d, "dict[str, list[Frag]] 逐键值检查"
assert len({"x": 1, "y": 2} satisfies dict[str, int]) == 2, "dict[str, int]"

t = (1, "a", Frag("z"))
assert (t satisfies tuple[int, str, Frag]) == t, "tuple 位置泛型"
assert ((1, 2) satisfies tuple[int]) == (1, 2), "tuple 单参数按同质元组"

assert len(set([1, 2]) satisfies set[int]) == 2, "set[int]"

assert (None satisfies list[int]?) is None, "可空泛型 T?"

u = [Frag("a"), 1]
assert (u satisfies (Frag | int)[]) == u, "(Frag | int)[] 联合元素类型"
assert (["x", 1] satisfies (str | int)[]) == ["x", 1], "(str | int)[]"
assert ([[1], [2]] satisfies list[list[int]]) == [[1], [2]], "list[list[int]]"

assert (1 satisfies int) == 1, "普通标量 satisfies 不受影响"
assert (42 satisfies int | float) == 42, "联合顶层不受影响"
assert (5 satisfies unknown) == 5, "裸 unknown"

# instanceof / as
assert (frags instanceof Frag[]) == True, "instanceof Frag[]"
assert (["a"] instanceof int[]) == False, "instanceof 拒绝错误元素"
assert ([1, 2] as int[]) == [1, 2], "as int[] 通过"
asFailed = False
try:
    _ = ["a"] as int[]
except TypeError:
    asFailed = True
assert asFailed, "as int[] 拒绝错误元素"

# ---------------------------------------------------------------- 3. 拒绝路径
def bad_list(): return ["a"] satisfies int[]
def bad_user(): return [Frag("a"), 1] satisfies Frag[]
def bad_dict(): return {"a": "b"} satisfies dict[str, int]
def bad_tuple(): return (1, "a") satisfies tuple[int, int]
def bad_set(): return set([1, "a"]) satisfies set[int]
def bad_nested(): return [[1], ["a"]] satisfies list[list[int]]
def bad_union(): return [Frag("a"), 1.5] satisfies (Frag | int)[]
def bad_as(): return [1] as str[int]

expect_fail(bad_list, "list<int>")
expect_fail(bad_user, "list<Frag>")
expect_fail(bad_dict, "dict<str, int>")
expect_fail(bad_tuple, "tuple<int, int>")
expect_fail(bad_set, "set<int>")
expect_fail(bad_nested, "list<list<int>>")
expect_fail(bad_union, "list<Frag | int>")
expect_fail(bad_as, "str<int>")

# 泛型参数可擦除：自定义泛型类按基类型检查
class Box:
    pass
b = Box()
assert (b satisfies Box<int>) == b, "自定义泛型类参数擦除按基类检查"

print("GENERIC_ANNOTATIONS PASSED")
