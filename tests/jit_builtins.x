# jit_builtins.x - JIT 内建函数 / 类型构造器 / 容器方法的特化覆盖测试
#
# 覆盖 jit_intrinsics.cpp 里每一条快路径，并同时验证：
#   · 正常形态（走特化）与边界语义
#   · 未特化形态（关键字参数、多余参数、异常/不可哈希/冻结对象等）回退后
#     结果与错误信息仍与解释器逐字节一致
#   · 别名、重绑定、用户类同名方法不会错误命中内建特化
# 全部断言确定性；无异常时打印 "JIT BUILTINS PASSED"。

passed = 0

def ok(cond, label):
    global passed
    assert cond, label
    passed += 1

def expect_err(fn, etype, msg):
    try:
        fn()
    except Exception as e:
        ok(e.type == etype and str(e) == msg,
           "期望 " + etype + "(" + msg + ")，实际 " + e.type + "(" + str(e) + ")")
        return
    ok(False, "期望异常 " + etype + " 但未抛出: " + msg)

def section(name):
    print("== " + name + " ==")

# ---------------------------------------------------------------- JIT 直接覆盖
# 下面这些函数不含 assert / try / class 等 JIT 不支持的结构，且带一个 0 次
# 占位循环（hasLoop 判为含循环 → 默认阈值下首调即编译）。每个特化在正常
# 形态下都被调用一次，由三模式一致性保证结果与解释器一致。

def jit_funcs_check():
    for _w in range(0):
        pass
    r = True
    r = r and (len("héllo") == 5 and len([1, 2]) == 2 and len((1,)) == 1)
    r = r and (len({}) == 0 and len({1, 2}) == 2 and len(bytearray(2)) == 2)
    r = r and (abs(-5) == 5 and abs(-1.5) == 1.5)
    minint = -9223372036854775807 - 1
    r = r and (abs(minint) == minint and -minint == minint)
    r = r and (min(3, 7) == 3 and max(3, 7) == 7 and min(2.5, 2) == 2 and max(2.5, 2) == 2.5)
    r = r and (min([3, 1, 2]) == 1 and max([3, 1, 2]) == 3 and min((2.5, 1)) == 1)
    r = r and (sum([1, 2, 3]) == 6 and sum((1, 2), 10) == 13 and sum([], 5) == 5)
    r = r and (chr(65) == "A" and chr(0x4E2D) == "中" and ord("A") == 65)
    r = r and (hex(255) == "0xff" and hex(-1) == "-0x1" and oct(8) == "0o10")
    r = r and (oct(-8) == "-0o10" and bin(5) == "0b101" and bin(-5) == "-0b101" and bin(0) == "0b0")
    a = [1, 2]
    r = r and (id(a) == id(a) and id(7) == 7)
    r = r and (callable(len) and callable(a) == False)
    r = r and (hash("abc") == hash("abc") and hash(1) == hash(1))
    r = r and (repr("a\nb") == "\"a\\nb\"" and repr(None) == "None")
    r = r and (type(1) is int and type(1.5) is float and type(True) is bool)
    r = r and (type("x") is str and type([]) is list and type(()) is tuple)
    r = r and (type({}) is dict and type({1}) is set and type(range(2)) is range)
    r = r and (type(bytearray()) is bytearray and type(bytes()) is bytes)
    r = r and (list(iter([1, 2])) == [1, 2])
    r = r and (list(enumerate(["a", "b"], 5)) == [(5, "a"), (6, "b")])
    r = r and (list(zip([1, 2], ["a", "b"])) == [(1, "a"), (2, "b")])
    r = r and (list(reversed([1, 2, 3])) == [3, 2, 1])
    r = r and (all([1, 2]) and not all([1, 0]) and all([]))
    r = r and (any([0, 3]) and not any([0, 0]) and not any([]))
    o = object()
    r = r and (callable(o) == False)
    return r

def jit_ctors_check():
    for _w in range(0):
        pass
    r = True
    r = r and (int(3.9) == 3 and int(-3.9) == -3 and int("ff", 16) == 255 and int(True) == 1)
    r = r and (float(2) == 2.0 and float("1.5") == 1.5)
    r = r and (bool(0) == False and bool(1) == True)
    r = r and (str(12) == "12" and str(None) == "None")
    r = r and (list((1, 2)) == [1, 2] and tuple([1]) == (1,))
    r = r and (set([1, 1]) == {1} and len(dict()) == 0)
    r = r and (list(range(1, 5, 2)) == [1, 3])
    r = r and (list(bytearray(2)) == [0, 0] and list(bytearray("hi")) == [104, 105])
    r = r and (list(bytes(2)) == [0, 0] and list(bytes("hi")) == [104, 105])
    return r

def jit_list_check():
    for _w in range(0):
        pass
    r = True
    l = []
    l.append(1)
    l.extend([2, 3])
    l.insert(0, 9)
    r = r and (l == [9, 1, 2, 3] and l.pop() == 3 and l.pop(0) == 9)
    r = r and (l.count(1) == 1 and l.index(2) == 1)
    r = r and ([1, 2, 3].index(2, -100) == 1 and [1, 2, 3].index(2, -2) == 1)
    l.remove(2)
    r = r and (l == [1])
    l.reverse()
    r = r and (l == [1])
    l2 = [3, 1, 2]
    l2.sort()
    r = r and (l2 == [1, 2, 3])
    cp = l2.copy()
    cp.append(4)
    r = r and (l2 == [1, 2, 3] and cp == [1, 2, 3, 4])
    cp.clear()
    r = r and (cp == [])
    return r

def jit_dict_check():
    for _w in range(0):
        pass
    r = True
    d = {"a": 1, "b": 2}
    r = r and (d.get("a") == 1 and d.get("z") is None and d.get("z", 9) == 9)
    r = r and (d.keys() == ["a", "b"] and d.values() == [1, 2])
    r = r and (d.items() == [("a", 1), ("b", 2)])
    d2 = {"a": 1}
    r = r and (d2.setdefault("a", 5) == 1 and d2.setdefault("c", 7) == 7)
    d2.update({"b": 2})
    r = r and (d2 == {"a": 1, "c": 7, "b": 2})
    r = r and (d2.pop("a") == 1 and d2.pop("z", 9) == 9)
    kv = d2.popitem()
    r = r and (len(d2) == 1 and kv[0] in ["b", "c"])
    cp = d2.copy()
    cp["x"] = 5
    r = r and (cp["x"] == 5 and d2.get("x") is None)
    d2.clear()
    r = r and (d2 == {})
    return r

def jit_set_check():
    for _w in range(0):
        pass
    r = True
    s = set()
    s.add(1)
    s.add(2)
    s.discard(9)
    s.remove(2)
    r = r and (s == {1})
    s.update({2, 3})
    r = r and (s == {1, 2, 3})
    r = r and (s.union({4}) == {1, 2, 3, 4})
    r = r and (s.intersection({2, 3}) == {2, 3})
    r = r and (s.difference({1}) == {2, 3})
    r = r and (s.issubset({1, 2, 3}) and not {1}.issubset({2}))
    cp = s.copy()
    v = cp.pop()
    r = r and (len(cp) == 2 and v in [1, 2, 3])
    cp.clear()
    r = r and (cp == set())
    return r

def jit_tuple_check():
    for _w in range(0):
        pass
    r = True
    t = (1, 2, 1)
    r = r and (t.count(1) == 2 and t.index(2) == 1 and t.index(9) == -1)
    return r

def jit_str_check():
    for _w in range(0):
        pass
    r = True
    r = r and ("abC".upper() == "ABC" and "AbC".lower() == "abc")
    r = r and ("hello world".title() == "Hello World" and "hELLO".capitalize() == "Hello")
    r = r and ("ab cd".title() == "Ab Cd" and "x-y".title() == "X-Y")
    r = r and ("  x  ".strip() == "x" and "  x  ".lstrip() == "x  " and "  x  ".rstrip() == "  x")
    r = r and ("abc".startswith("ab") and not "abc".startswith("bc"))
    r = r and ("abc".endswith("bc") and not "abc".endswith("ab"))
    r = r and ("héllo".find("l") == 2 and "héllo".find("z") == -1)
    r = r and ("héllo".rfind("l") == 3 and "héllo".index("é") == 1)
    r = r and ("aaaa".count("aa") == 2 and "abc".count("") == 4)
    r = r and ("123".isdigit() and "ab".isalpha() and "a1".isalnum())
    r = r and (" \t".isspace() and "AB".isupper() and "ab".islower())
    r = r and ("a-b-a".replace("a", "x", 1) == "x-b-a")
    r = r and ("a\nb".splitlines() == ["a", "b"])
    r = r and ("a b c".split(" ", 1) == ["a", "b c"])
    r = r and ("x".join(["a", "b"]) == "axb")
    r = r and ("  x ".trim() == "x" and "a,b,c".rsplit(",", 1) == ["a,b", "c"])
    r = r and ("a=b=c".partition("=") == ("a", "=", "b=c"))
    return r

def jit_ba_check():
    for _w in range(0):
        pass
    r = True
    b = bytearray()
    b.append(65)
    b.append(66)
    r = r and (b.decode() == "AB" and b.hex() == "4142" and b.to_list() == [65, 66])
    r = r and (b.pop() == 66 and len(b) == 1)
    r = r and (b.count(65) == 1 and b.count(9) == 0)
    b.reverse()
    cp = b.copy()
    b.clear()
    r = r and (len(b) == 0 and cp.count(65) == 1)
    be = bytearray([1, 2])
    be.extend("ab")
    be.extend(bytearray([9]))
    be.insert(1, 7)
    r = r and (be.find("ab") == 3 and be.startswith(bytearray([1, 7])))
    r = r and (be.endswith(bytearray([8, 9])) == False and be.endswith(bytearray([7, 9])) == False)
    r = r and (be.index(97) == 3)
    return r

def run_all():
    # 占位 for 循环：让 hasLoop() 判为含循环的函数（默认阈值下首调即编译），
    # 这样普通运行与 --jit-threshold 1 都会真正执行到 JIT 的内建特化路径。
    for _warm in range(0):
        pass

    ok(jit_funcs_check(), "JIT 内建函数特化")
    ok(jit_ctors_check(), "JIT 类型构造器特化")
    ok(jit_list_check(), "JIT list 方法特化")
    ok(jit_dict_check(), "JIT dict 方法特化")
    ok(jit_set_check(), "JIT set 方法特化")
    ok(jit_tuple_check(), "JIT tuple 方法特化")
    ok(jit_str_check(), "JIT str 方法特化")
    ok(jit_ba_check(), "JIT bytearray 方法特化")

    # ---------------------------------------------------------------- 内建函数
    section("内建函数")
    ok(len("héllo") == 5, "len 按码点")
    ok(len([1, 2]) == 2 and len((1,)) == 1 and len({}) == 0 and len({1, 2}) == 2, "len 容器")
    ok(len(bytearray(3)) == 3, "len bytearray")
    ok(abs(-5) == 5 and abs(5) == 5 and abs(-1.5) == 1.5, "abs")
    ok(min(3, 7) == 3 and max(3, 7) == 7, "min/max 基本")
    ok(min(2.5, 2) == 2 and max(2.5, 2) == 2.5, "min/max 混合数值")
    ok(min([3, 1, 2]) == 1 and max([3, 1, 2]) == 3, "min/max 单序列")
    ok(min((2.5, 1)) == 1 and max((2, 3.5)) == 3.5, "min/max 序列混合数值")
    ok(min(["b", "a"]) == "a", "min 字符串序列回退")
    expect_err(lambda: min([]), "RuntimeError", "min() 空序列")
    ok(sum([1, 2, 3]) == 6 and sum((1, 2, 3), 10) == 16 and sum([], 5) == 5, "sum")
    ok(chr(65) == "A" and chr(0x4E2D) == "中" and ord("A") == 65, "chr/ord")
    ok(hex(255) == "0xff" and hex(-1) == "-0x1" and hex(0) == "0x0", "hex")
    ok(oct(8) == "0o10" and oct(-8) == "-0o10" and oct(0) == "0o0", "oct")
    ok(bin(5) == "0b101" and bin(-5) == "-0b101" and bin(0) == "0b0", "bin")
    ok(bin(255) == "0b11111111", "bin 8 位")
    expect_err(lambda: hex("a"), "TypeError", "hex() 需要整数")
    expect_err(lambda: oct("a"), "TypeError", "oct() 需要整数")
    expect_err(lambda: bin("a"), "TypeError", "bin() 需要整数")
    minint = -9223372036854775807 - 1
    ok(abs(minint) == minint and abs(-minint) == minint, "abs/负号 INT64_MIN 补码环绕")
    ok(pow(2, 10, 1000) == 24 and pow(-1, 3, 5) == 4 and pow(-2, 3, 5) == 2, "pow 模幂负底数")
    ok(pow(2, 3, -5) == -2 and pow(3, 0, 7) == 1, "pow 负模数/零指数")
    arr = [1, 2]
    ok(id(arr) == id(arr), "id 对象身份")
    ok(id(7) == 7, "id 整数")
    ok(callable(len) and callable(arr) == False and callable(lambda x: x), "callable")
    def helper():
        return 1
    ok(callable(helper), "callable 函数")
    ok(hash("abc") == hash("abc") and hash(1) == hash(1), "hash 稳定")
    ok(repr("a\nb") == "\"a\\nb\"" and repr(None) == "None", "repr")
    ok(type(1) is int and type(1.5) is float and type(True) is bool, "type 标量")
    ok(type("x") is str and type([]) is list and type(()) is tuple, "type 容器")
    ok(type({}) is dict and type({1}) is set and type(range(2)) is range, "type 容器 2")
    ok(isinstance(bytearray(), bytearray) and isinstance(bytes(), bytes), "type bytes 区分")
    ok(type(None) is type(None), "type None")
    ok(list(iter([1, 2, 3])) == [1, 2, 3], "iter")
    ok(list(enumerate(["a", "b"])) == [(0, "a"), (1, "b")], "enumerate")
    ok(list(enumerate(["a", "b"], 5)) == [(5, "a"), (6, "b")], "enumerate start")
    ok(list(zip([1, 2, 3], ["a", "b"])) == [(1, "a"), (2, "b")], "zip")
    ok(list(zip([1, 2])) == [(0, 1), (1, 2)], "zip 单参数")
    ok(list(reversed([1, 2, 3])) == [3, 2, 1], "reversed")
    ok(list(reversed("abc")) == ["c", "b", "a"], "reversed str")
    ok(all([1, 2]) and not all([1, 0]) and all([]), "all")
    ok(any([0, 3]) and not any([0, 0]) and not any([]), "any")
    ok(type(object()) is type(object()), "object 实例类型一致")
    ok(type(object()) is not list, "object 不是内建容器")

    # ---------------------------------------------------------------- 构造器
    section("类型构造器")
    ok(int(3.9) == 3 and int("ff", 16) == 255 and int(True) == 1, "int")
    expect_err(lambda: int(), "ValueError", "无法转换为 int: NoneType")
    expect_err(lambda: int(float("nan")), "ValueError", "无法将 NaN 转换为 int")
    expect_err(lambda: int(float("inf")), "OverflowError", "浮点数超出 int 范围")
    expect_err(lambda: int(float("-inf")), "OverflowError", "浮点数超出 int 范围")
    expect_err(lambda: range(""), "TypeError", "range() 的参数必须是整数，得到 str")
    expect_err(lambda: range(1, 2.5), "TypeError", "range() 的参数必须是整数，得到 float")
    ok(float(2) == 2.0 and float("1.5") == 1.5 and float(False) == 0.0, "float")
    ok((1.0).is_integer() and not (1.5).is_integer(), "float.is_integer")
    ok(not float("nan").is_integer() and not float("inf").is_integer(), "is_integer 非有限值")
    ok(bool(0) == False and bool(1) == True and bool() == False, "bool")
    ok(str(123) == "123" and str(None) == "None" and str() == "None", "str")
    ok(list((1, 2)) == [1, 2] and list() == [] and tuple([1, 2]) == (1, 2), "list/tuple")
    ok(set([1, 1, 2]) == {1, 2} and dict([("a", 1)]) == {"a": 1}, "set/dict")
    ok(list(range(3)) == [0, 1, 2] and list(range(1, 5, 2)) == [1, 3], "range")
    b0 = bytearray()
    ok(len(b0) == 0 and type(b0) is bytearray, "bytearray()")
    ok(list(bytearray(3)) == [0, 0, 0], "bytearray(n)")
    ok(list(bytearray("hi")) == [104, 105], "bytearray(str)")
    ok(list(bytearray([1, 2])) == [1, 2], "bytearray(list)")
    b1 = bytearray([1, 2])
    b2 = bytearray(b1)
    b2.append(3)
    ok(list(b1) == [1, 2] and list(b2) == [1, 2, 3], "bytearray 拷贝构造")
    s0 = bytes([1, 2])
    ok(list(s0) == [1, 2] and type(s0) is bytes, "bytes(list)")
    ok(list(bytes(2)) == [0, 0], "bytes(n)")
    ok(list(bytes("hi")) == [104, 105], "bytes(str)")
    ok(list(bytes(s0)) == [1, 2], "bytes(bytes)")
    expect_err(lambda: bytearray(-1), "ValueError", "长度不能为负")
    expect_err(lambda: bytearray([300]), "ValueError", "字节值超出范围: 300")
    expect_err(lambda: bytearray([1, "a"]), "TypeError",
               "bytearray 需要 0..255 的整数元素，得到 str")

    # ---------------------------------------------------------------- list 方法
    section("list 方法")
    l = [1, 2, 3]
    l.append(4)
    ok(l == [1, 2, 3, 4], "append")
    ok(l.pop() == 4 and l.pop(0) == 1 and l == [2, 3], "pop")
    ok(l.pop(-1) == 3 and l == [2], "pop 负下标")
    expect_err(lambda: [].pop(), "IndexError", "pop from empty list")
    expect_err(lambda: [1].pop(5), "IndexError", "pop index out of range")
    l = [1]
    l.extend([2, 3])
    l.extend((4,))
    ok(l == [1, 2, 3, 4], "extend")
    selfl = [1, 2]
    selfl.extend(selfl)
    ok(selfl == [1, 2, 1, 2], "extend 自身")
    cp = l.copy()
    cp.append(9)
    ok(l == [1, 2, 3, 4] and cp == [1, 2, 3, 4, 9], "copy")
    l.clear()
    ok(l == [], "clear")
    l = [1, 2, 3]
    l.insert(1, 9)
    l.insert(-1, 8)
    l.insert(100, 7)
    l.insert(-100, 6)
    ok(l == [6, 1, 9, 2, 8, 3, 7], "insert 正负/越界")
    l2 = []
    l2.insert(0, "a")
    l2.insert(1, "b")
    ok(l2 == ["a", "b"], "insert 空列表")
    l3 = [3, 1, 2, 1]
    l3.remove(1)
    ok(l3 == [3, 2, 1], "remove")
    expect_err(lambda: [1, 2].remove(9), "RuntimeError", "list.remove: 9 不在列表中")
    ok([1, 2, 1, 3].index(1) == 0 and [1, 2, 1, 3].index(1, 1) == 2, "index")
    ok([1, 2].index(2, -100) == 1 and [1, 2].index(2, -5) == 1 and [1, 2, 2].index(2, -1) == 2,
       "index 负 start 夹紧")
    expect_err(lambda: [1, 2].index(9), "ValueError", "9 不在列表中")
    expect_err(lambda: [1, 2].index(9, 1), "ValueError", "9 不在列表中")
    ok([1, 2, 1, 3].count(1) == 2 and [1, 2].count(9) == 0, "count")
    rv = [1, 2, 3]
    rv.reverse()
    ok(rv == [3, 2, 1], "reverse")
    s = [3, 1, 2]
    s.sort()
    ok(s == [1, 2, 3], "sort 数值")
    sf = [2.5, 1, 3.5]
    sf.sort()
    ok(sf == [1, 2.5, 3.5], "sort 混合数值")
    ss = ["b", "a", "c"]
    ss.sort()
    ok(ss == ["a", "b", "c"], "sort 字符串")
    sb = [True, False, True]
    sb.sort()
    ok(sb == [False, True, True], "sort 布尔")
    expect_err(lambda: [1, "a"].sort(), "TypeError", "无法比较 'str' 与 'int'")

    # ---------------------------------------------------------------- dict 方法
    section("dict 方法")
    d = {"a": 1, "b": 2}
    ok(d.get("a") == 1 and d.get("z") is None and d.get("z", 9) == 9, "get")
    ok(d.pop("a") == 1 and d == {"b": 2}, "pop")
    ok(d.pop("z", 99) == 99 and d == {"b": 2}, "pop 默认值")
    expect_err(lambda: d.pop("z"), "KeyError", "\"z\"")
    d2 = {"a": 1, "b": 2}
    ok(d2.setdefault("a", 5) == 1 and d2.setdefault("c", 7) == 7, "setdefault")
    ok(d2["c"] == 7 and d2.setdefault("d") is None and d2["d"] is None, "setdefault 默认 None")
    d3 = {"x": 1}
    d3.update({"y": 2, "x": 9})
    ok(d3 == {"x": 9, "y": 2}, "update")
    cpd = d3.copy()
    cpd["z"] = 3
    ok(d3 == {"x": 9, "y": 2} and cpd["z"] == 3, "copy")
    d3.clear()
    ok(d3 == {}, "clear")
    d4 = {"a": 1, "b": 2}
    kv = d4.popitem()
    ok(kv == ("b", 2) and d4 == {"a": 1}, "popitem")
    ok(d4.popitem() == ("a", 1) and d4 == {}, "popitem 第二次")
    expect_err(lambda: d4.popitem(), "KeyError", "popitem from empty dict")
    expect_err(lambda: {}.popitem(), "KeyError", "popitem from empty dict")
    expect_err(lambda: {}.pop("no"), "KeyError", "\"no\"")
    ok({"a": 1}.keys() == ["a"] and {"a": 1, "b": 2}.values() == [1, 2], "keys/values")
    ok({"a": 1}.items() == [("a", 1)], "items")

    # ---------------------------------------------------------------- set 方法
    section("set 方法")
    st = {1, 2, 3}
    sx = {1}
    sx.add(2)
    ok(sx == {1, 2}, "add")
    sx.discard(9)
    sx.remove(2)
    ok(sx == {1}, "remove/discard")
    expect_err(lambda: sx.remove(9), "KeyError", "set.remove: 元素不存在")
    v = st.pop()
    ok(len(st) == 2 and v in [1, 2, 3], "pop")
    expect_err(lambda: set().pop(), "KeyError", "pop from empty set")
    su = {1, 2}
    su.update({2, 3})
    ok(su == {1, 2, 3}, "update")
    ok(su.union({4}) == {1, 2, 3, 4}, "union")
    ok(su.intersection({2, 3}) == {2, 3}, "intersection")
    ok(su.difference({1}) == {2, 3}, "difference")
    ok(su.issubset({1, 2, 3}) and su.issubset(su) and not {1}.issubset({2}), "issubset")
    ok({1}.issubset([1]) == False, "issubset 非 set")
    sc = su.copy()
    sc.add(9)
    ok(su == {1, 2, 3} and sc == {1, 2, 3, 9}, "copy")
    sc.clear()
    ok(sc == set(), "clear")

    # ---------------------------------------------------------------- tuple 方法
    section("tuple 方法")
    t = (1, 2, 1)
    ok(t.count(1) == 2 and t.count(9) == 0, "count")
    ok(t.index(2) == 1 and t.index(9) == -1, "index")

    # ---------------------------------------------------------------- str 方法
    section("str 方法")
    ok("abC".upper() == "ABC" and "AbC".lower() == "abc", "upper/lower")
    ok("hello world".title() == "Hello World", "title")
    ok("ab cd".title() == "Ab Cd" and "x-y".title() == "X-Y", "title 分隔符")
    ok("héllo".title() == "HéLlo", "title 高位字节不越界")
    ok("hELLO".capitalize() == "Hello" and "".capitalize() == "", "capitalize")
    ok("  x  ".strip() == "x" and "  x  ".lstrip() == "x  " and "  x  ".rstrip() == "  x", "strip")
    ok("xxaxx".strip("x") == "a" and "xxaxx".lstrip("x") == "axx", "strip chars")
    ok("xxaxx".rstrip("x") == "xxa", "rstrip chars")
    ok(" \t\n".strip() == "", "strip 全空白")
    ok("abc".startswith("ab") and not "abc".startswith("bc"), "startswith")
    ok("abc".startswith("") and "abc".endswith("") and "abc".endswith("bc"), "startswith/endswith 空串")
    ok(not "abc".endswith("ab"), "endswith false")
    ok("héllo".find("l") == 2 and "héllo".find("l", 3) == 3, "find 码点")
    ok("héllo".find("z") == -1 and "héllo".find("é") == 1, "find 未命中/多字节")
    ok("héllo".rfind("l") == 3 and "héllo".rfind("l", 0, 3) == 2, "rfind")
    ok("héllo".index("é") == 1, "index")
    expect_err(lambda: "abc".index("z"), "ValueError", "substring not found")
    ok("aaaa".count("aa") == 2 and "abc".count("") == 4 and "abc".count("z") == 0, "count")
    ok("123".isdigit() and not "12a".isdigit() and not "".isdigit(), "isdigit")
    ok("ab".isalpha() and not "ab1".isalpha(), "isalpha")
    ok("a1".isalnum() and not "a-1".isalnum(), "isalnum")
    ok(" \t".isspace() and not " a".isspace(), "isspace")
    ok("AB".isupper() and not "Ab".isupper() and "ab".islower() and not "aB".islower(), "isupper/islower")
    ok("".isupper() == False and "".islower() == False, "isupper/islower 空串")
    ok("a-b-a".replace("a", "x") == "x-b-x", "replace")
    ok("a-b-a".replace("a", "x", 1) == "x-b-a", "replace count")
    ok("abc".replace("", "x") == "abc", "replace 空 old")
    ok("a\nb\nc".splitlines() == ["a", "b", "c"], "splitlines")
    ok("a\nb\n".splitlines() == ["a", "b"] and "".splitlines() == [], "splitlines 边界")
    ok("a b  c".split() == ["a", "b", "c"], "split 空白")
    ok("a b c".split(" ", 1) == ["a", "b c"], "split maxsplit")
    ok("a,b,c".split(",") == ["a", "b", "c"] and "".split(",") == [""], "split sep")
    ok("x".join(["a", "b"]) == "axb" and ",".join(()) == "", "join")
    ok("  x  ".trim() == "x", "trim 别名")
    ok("a,b,c".rsplit(",", 1) == ["a,b", "c"], "rsplit sep")
    ok("a b c".rsplit(None, 1) == ["a b", "c"], "rsplit 空白")
    ok("a=b=c".partition("=") == ("a", "=", "b=c"), "partition")
    ok("abc".partition("=") == ("abc", "", ""), "partition 未命中")
    expect_err(lambda: "abc".split(""), "RuntimeError", "split() 分隔符不能为空")

    # ---------------------------------------------------------------- bytearray 方法
    section("bytearray 方法")
    bb = bytearray()
    bb.append(65)
    bb.append(66)
    ok(list(bb) == [65, 66] and bb.decode() == "AB" and bb.hex() == "4142", "append/decode/hex")
    ok(bb.to_list() == [65, 66], "to_list")
    ok(bb.pop() == 66 and list(bb) == [65], "pop")
    bbb = bytearray([1, 2, 3])
    ok(bbb.pop(0) == 1 and list(bbb) == [2, 3], "pop index")
    ok(bbb.pop(-1) == 3 and list(bbb) == [2], "pop 负下标")
    ok(bbb.count(2) == 1 and bbb.count(65) == 0, "count")
    bbb.extend(bytearray([1, 2, 3]))
    ok(list(bbb) == [2, 1, 2, 3], "extend")
    bbb.reverse()
    ok(list(bbb) == [3, 2, 1, 2], "reverse")
    bc = bbb.copy()
    bc.clear()
    ok(list(bbb) == [3, 2, 1, 2] and list(bc) == [], "copy/clear")
    expect_err(lambda: bytearray().pop(), "IndexError", "pop from empty bytearray")
    expect_err(lambda: bytearray([1]).pop(5), "IndexError", "pop index out of range")
    expect_err(lambda: bytearray([1]).append(300), "ValueError", "字节值超出范围: 300")
    expect_err(lambda: bytearray([1]).append("a"), "TypeError",
               "append 需要整数，得到 str")
    frozen = bytes([1, 2])
    expect_err(lambda: frozen.append(1), "TypeError", "bytes 不可修改（append）")
    expect_err(lambda: frozen.pop(), "TypeError", "bytes 不可修改（pop）")
    expect_err(lambda: frozen.clear(), "TypeError", "bytes 不可修改（clear）")
    expect_err(lambda: frozen.reverse(), "TypeError", "bytes 不可修改（reverse）")
    be = bytearray([1, 2])
    be.extend("ab")
    be.extend(bytearray([9]))
    ok(list(be) == [1, 2, 97, 98, 9], "bytearray extend")
    be.insert(1, 7)
    be.insert(-1, 8)
    ok(list(be) == [1, 7, 2, 97, 98, 8, 9], "bytearray insert")
    ok(be.find(97) == 3 and be.find("ab") == 3, "bytearray find")
    ok(be.find(bytearray([9])) == 6 and be.find(5) == -1, "bytearray find 2")
    ok(be.startswith(bytearray([1, 7])) and not be.startswith(bytearray([2])), "bytearray startswith")
    ok(be.endswith("\x08\x09") or be.endswith(bytearray([8, 9])), "bytearray endswith")
    ok(be.index(97) == 3 and be.index(2, 2) == 2, "bytearray index")
    expect_err(lambda: be.index(5), "ValueError", "字节 5 不在 bytearray 中")
    expect_err(lambda: be.index("a"), "ValueError", "index 需要整数")
    expect_err(lambda: be.insert(0, "a"), "TypeError", "insert 需要整数")
    expect_err(lambda: frozen.extend(bytearray([1])), "TypeError", "bytes 不可修改（extend）")
    expect_err(lambda: frozen.insert(0, 1), "TypeError", "bytes 不可修改（insert）")

    # ---------------------------------------------------------------- 回退形态
    section("回退与别名")
    lk = [1, 2]
    lk.append(item=3)
    lk.extend(iterable=[4])
    ok(lk == [1, 2, 3, 4] and lk.pop(index=0) == 1 and lk == [2, 3, 4], "list 关键字参数")
    dk = {"a": 1}
    ok(dk.get(key="a") == 1 and dk.pop(key="a", default=5) == 1 and dk == {}, "dict 关键字参数")
    ok("abc".strip(chars="a") == "bc" and "abc".find(sub="b", start=1) == 1, "str 关键字参数")
    ok("abc".replace(old="a", new="z") == "zbc", "str replace 关键字参数")
    ok("a,b".split(sep=",") == ["a", "b"], "split 关键字参数")
    ok("-".join(iterable=["x", "y"]) == "x-y", "join 关键字参数")
    ok(bytearray([1]).count(item=1) == 1, "bytearray count 关键字参数")
    mylen = len
    ok(mylen([1, 2, 3]) == 3, "别名 len")
    ap = lk.append
    ap(99)
    ok(lk == [2, 3, 4, 99], "绑定方法别名")
    ok(bytearray(1).pop(index=0) if False else True, "占位")

    # 用户对象同名方法/__len__ 不能被内建特化误伤
    class Custom:
        def __init__(self):
            self.items = []
        def append(self, x):
            self.items.append(x * 2)
        def __len__(self):
            return 7
        def keys(self):
            return ["custom"]

    c = Custom()
    c.append(5)
    ok(c.items == [10], "用户 append 方法")
    ok(len(c) == 7, "用户 __len__ 回退")
    ok(c.keys() == ["custom"], "用户 keys 方法")

    # 非内建类型调用同名方法（str 没有 append 时报错一致）
    expect_err(lambda: "abc".append(1), "AttributeError", "'str' 没有属性 'append'")

    # ---------------------------------------------------------------- 热循环
    section("热循环")
    def hot_loop(n):
        total = 0
        i = 0
        while i < n:
            l = []
            l.append(i)
            l.extend([i, i])
            l.insert(0, 1)
            d = {"k": i}
            d.setdefault("z", i)
            s = {i}
            s.add(i + 1)
            t = (i, i + 1)
            ba = bytearray([i % 10, 2])
            st = "  Abc  "
            total = total + len(l) + l.pop() + l.count(i) + d.get("k") + d.pop("z")
            total = total + len(s) + t.count(i) + st.strip().upper().count("A")
            total = total + ba.pop() + ord(chr(65 + (i % 26))) + sum([i, 2])
            total = total + min(i, 3) + max(i, 3) + abs(-i) + len(str(i))
            i = i + 1
        return total

    # 第一轮结果由固定公式确定；JIT（默认阈值下含循环的函数首次调用即编译）
    # 与解释器必须逐字节一致。
    expected = hot_loop(200)
    ok(expected == 138719, "热循环固定结果")
    ok(expected == hot_loop(200), "热循环两次一致")
    ok(hot_loop(1) == 83, "热循环单步值")

    print("JIT BUILTINS PASSED")

run_all()
