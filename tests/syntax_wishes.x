# syntax_wishes.x - 愿望清单第 2 节语法层回归测试
# 2.1 可选链 ?. / ?[ / ?(   2.2 空值合并 ??   2.3 字典展开 {**d}
# 2.4 映射模式 **rest        2.5 for/while else  2.7 type(name,bases,dict)
# 2.8 issubclass 非类参数抛 TypeError
npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# ---- 2.1 可选链 ----
class Box:
    def __init__(self, v):
        self.v = v
b = Box(Box(7))
ok(b?.v?.v == 7, "可选链嵌套访问")
n = None
ok(n?.v == None, "None 访问短路")
ok(n?.v.missing == None, "短路后整条链不再求值")
ok(n?[0] == None, "None 下标短路")
ok(n?.[0] == None, "None 点下标短路")
d = {"a": {"b": 41}}
ok(d?["a"]?["b"] + 1 == 42, "字典可选下标")
ok(n?.v?.x?.y == None, "长链短路")
f = None
ok(f?(1) == None, "None 调用短路")
g = Box(None)
ok(g.v?.v == None, "中间节点为 None")
ok(b?.v.v == 7, "非可选后缀正常访问")
ok(n?.upper() == None, "None 方法调用短路")
s = "abc"
ok(s?.upper() == "ABC", "非 None 方法调用")

# ---- 2.2 空值合并 ----
ok((None ?? 3) == 3, "None 取右")
ok((0 ?? 3) == 0, "0 不取右")
ok((False ?? 3) == False, "False 不取右")
ok(("" ?? 3) == "", "空串不取右")
cnt = [0]
def side():
    cnt[0] = cnt[0] + 1
    return 9
ok((5 ?? side()) == 5 and cnt[0] == 0, "?? 左非空短路不求右")
ok((None ?? side()) == 9 and cnt[0] == 1, "?? 左为空求右")
ok((None ?? None ?? 8) == 8, "?? 右结合")

# ---- 2.3 字典展开 ----
d1 = {"a": 1, "b": 2}
d2 = {"b": 20, "c": 3}
ok({**d1} == {"a": 1, "b": 2}, "单展开")
ok({**d1, **d2} == {"a": 1, "b": 20, "c": 3}, "多展开后者覆盖")
ok({"z": 0, **d1, "b": 99, **d2} == {"z": 0, "a": 1, "b": 20, "c": 3}, "展开与键值混排")
ok({**{}, "k": 1} == {"k": 1}, "空展开")
ok(d1 == {"a": 1, "b": 2}, "展开不污染来源")

# ---- 2.4 映射模式 **rest ----
def f1(r):
    match r:
        case {"a": v, **rest}:
            return [v, rest]
        case _:
            return None
r = f1({"a": 1, "b": 2, "c": 3})
ok(r[0] == 1 and r[1] == {"b": 2, "c": 3}, "**rest 收剩余键")
r2 = f1({"a": 5})
ok(r2[0] == 5 and r2[1] == {}, "**rest 为空字典")
ok(f1(3) == None, "非字典不匹配")
ok(f1({"b": 1}) == None, "缺必需键不匹配")
def f2(x):
    match x:
        case {**all}:
            return all
    return None
ok(f2({"x": 1}) == {"x": 1}, "纯 **all 匹配任意字典")

# ---- 2.5 for/while else ----
out = []
for i in range(3):
    out.append(i)
else:
    out.append(99)
ok(out == [0, 1, 2, 99], "for 正常结束执行 else")
out2 = []
for i in range(5):
    if i == 2:
        break
    out2.append(i)
else:
    out2.append(100)
ok(out2 == [0, 1], "for break 跳过 else")
out3 = []
w = 0
while w < 2:
    out3.append(w)
    w += 1
else:
    out3.append(7)
ok(out3 == [0, 1, 7], "while 正常结束执行 else")
out4 = []
w = 0
while True:
    if w == 1:
        break
    out4.append(w)
    w += 1
else:
    out4.append(500)
ok(out4 == [0], "while break 跳过 else")
# else 内的 break / continue 属于外层循环
res5 = []
for i in range(3):
    for j in range(1):
        pass
    else:
        res5.append("inner-else")
    res5.append(i)
    break
ok(res5 == ["inner-else", 0], "内层 else 中的 break 作用于外层")

# ---- 2.7 type(name, bases, dict) ----
def greet(self):
    return "hi " + self.name
C = type("C", (object,), {"greet": greet, "kind": "demo"})
c = C()
c.name = "bob"
ok(C.__name__ == "C", "动态类名")
ok(c.greet() == "hi bob", "动态类方法")
ok(c.kind == "demo", "动态类属性")
ok(type(c) == C, "type(实例) 是动态类")
D = type("D", (C,), {})
d = D()
d.name = "x"
ok(d.greet() == "hi x", "动态类继承方法")
ok(isinstance(d, C), "isinstance 识别继承")
ok(issubclass(D, C), "issubclass 识别继承")

# ---- 2.8 issubclass 参数校验 ----
flag = False
try:
    issubclass(3, int)
except TypeError:
    flag = True
ok(flag, "issubclass(3, int) 抛 TypeError")
flag2 = False
try:
    issubclass(int, 3)
except TypeError:
    flag2 = True
ok(flag2, "issubclass(int, 3) 抛 TypeError")
ok(issubclass(int, object), "issubclass(int, object)")

print("syntax_wishes: " + str(npass) + " assertions PASSED")
