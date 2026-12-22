# closure_layer.x - 愿望清单第 1 节收口层回归测试
# 1.1 re 偏移口径（码点偏移 + byte_* 并存）
# 1.2 os.path 命名空间
# 1.3 dict.pop(k, default) 位置默认值
# 1.4 concept / 类型别名的模块导出面
import re
import os
import cl_mod

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# ---- 1.1 re 偏移口径 ----
s = "你abc"
m = re.search("b", s)
ok(s.find("b") == 2, "str.find 走码点偏移")
ok(len(s) == 4, "len 走码点")
ok(m.start() == 2 and m.end() == 3, "match.start/end 走码点偏移")
ok(m.span() == (2, 3), "match.span 走码点")
ok(m.byte_start() == 4 and m.byte_end() == 5, "byte_start/end 走字节偏移")
ok(m.byte_span() == (4, 5), "byte_span 走字节偏移")
ok(s[m.start():m.end()] == "b", "码点偏移可直接切片")
ok(s[0:m.start()] == "你a", "码点前缀切片")
# finditer / findall / sub 同族一致
ms = list(re.finditer("a", s))
ok(len(ms) == 1 and ms[0].start() == 1, "finditer 偏移为码点")
ok(re.sub("b", "X", s) == "你aXc", "sub 在中文串上正确替换")
ok(re.findall(".[c]", s) == ["bc"], "findall 正常")
# 多字节 + 多个匹配
s2 = "上海-北京-广州"
ms2 = list(re.finditer("-", s2))
ok([x.start() for x in ms2] == [2, 5], "多个匹配的码点偏移")
ok([x.byte_start() for x in ms2] == [6, 13], "多个匹配的字节偏移")
# 分组
m3 = re.search("(北.)", s2)
ok(m3.start(1) == 3 and m3.end(1) == 5, "分组 start/end 走码点")
ok(s2[m3.start(1):m3.end(1)] == "北京", "分组偏移可切片")
ok(m3.byte_start(1) == 7, "分组 byte_start 走字节")

# ---- 1.2 os.path 命名空间 ----
ok(os.path.join("a", "b") == "a/b", "os.path.join")
ok(os.path.join("a", "b", "c") == "a/b/c", "os.path.join 多参")
ok(os.path.basename("/x/y/z.txt") == "z.txt", "os.path.basename")
ok(os.path.dirname("/x/y/z.txt") == "/x/y", "os.path.dirname")
ok(os.path.exists("tests/closure_layer.x"), "os.path.exists 相对路径")
ok(os.path.isfile("tests/closure_layer.x"), "os.path.isfile")
ok(not os.path.isdir("tests/closure_layer.x"), "os.path.isdir")
# 与扁平别名同一批实现
ok(os.path_join("a", "b") == os.path.join("a", "b"), "path_join 与 os.path.join 一致")
ok(os.path_basename("/x/y") == os.path.basename("/x/y"), "path_basename 一致")
# import os.path 也能拿到同一命名空间
import os.path as osp
ok(osp.join("p", "q") == "p/q", "import os.path as osp")

# ---- 1.3 pop 位置默认值 ----
d = {"a": 1}
ok(d.pop("zz", 77) == 77, "pop 位置默认值")
ok(d.pop("zz", default=78) == 78, "pop 关键字默认值")
ok(d.pop("a") == 1 and len(d) == 0, "pop 正常删除")
hit = False
try:
    d.pop("missing")
except KeyError:
    hit = True
ok(hit, "pop 缺键无默认抛 KeyError")

# ---- 1.4 concept / 类型别名模块导出面 ----
dm = dir(cl_mod)
ok("Shape" in dm, "dir(mod) 含 concept")
ok("MyInt" in dm, "dir(mod) 含类型别名")
ok("VALUE" in dm, "dir(mod) 含普通常量")
cs = getattr(cl_mod, "Shape")
ok(cs is not None, "getattr 取到 concept 对象")
ok(hasattr(cl_mod, "Shape"), "hasattr concept")
ok(getattr(cl_mod, "MyInt") is int, "类型别名导出为运行时类型")
ok(cl_mod.VALUE == 42, "模块常量访问")

print("closure_layer: " + str(npass) + " assertions PASSED")
