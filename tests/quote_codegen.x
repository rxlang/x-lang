# quote_codegen.x - 愿望清单 4.2 准引用 / hygienic codegen 回归测试
import quote
from quote import Fragment

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# ---- 一等片段值 ----
f = quote.fragment("const x = 1;", "js")
ok(f.text == "const x = 1;", "Fragment.text")
ok(f.lang == "js", "Fragment.lang")
ok(f.kind == "fragment", "Fragment.kind")
ok(len(f) == 12, "len(fragment)")
ok(f.render(1) == "    const x = 1;", "render 缩进")
ok(f.render("> ") == "> const x = 1;", "render 自定义前缀")
ok(f.indent(2).text == "        const x = 1;", "Fragment.indent")
ok(f == quote.fragment("const x = 1;", "js"), "Fragment 相等")
ok((f + " // tail").text == "const x = 1; // tail", "片段 + 原文")
ok((f + quote.fragment("x();")).text == "const x = 1;x();", "片段 + 片段")
ok(isinstance(f, quote.Fragment), "isinstance Fragment")
match f:
    case Fragment():
        ok(True, "match 按 Fragment 分派")
    case _:
        ok(False, "match 按 Fragment 分派")

# 可放进容器 / 被反射表返回
reg = {"js": f, "other": quote.fragment("body{}", "css")}
ok(reg["js"].text == "const x = 1;", "片段可作为值存取")
ok(len(reg["other"].lines()) == 1, "Fragment.lines")

# ---- 准引用模板：自动转义 ----
t = quote.template("const s = @{s}; n = @{n}; ok = @{b}; raw = @{s:raw};",
                   {"s": "a\"b\n你", "n": 3, "b": True}, lang="js")
ok(t.text == 'const s = "a\\"b\\n你"; n = 3; ok = true; raw = a"b\n你;', "JS 默认字面量转义")
ok(quote.template("x = @{v}", {"v": None}, lang="js").text == "x = null", "None → null")
ok(quote.template("x = @{v}", {"v": [1, "a"]}, lang="js").text == 'x = [1, "a"]', "列表字面量")
ok(quote.template("x = @{v}", {"v": {"k": 1}}, lang="js").text == 'x = {"k": 1}', "字典字面量")
# html 转义
h = quote.template("<div class=@{c}>@{v}</div>", {"c": 'a"b', "v": "<b>&\"'"}, lang="html")
ok(h.text == '<div class=a&quot;b>&lt;b&gt;&amp;&quot;&#39;</div>', "HTML 转义")
ok(quote.escape("a<b>", "html") == "a&lt;b&gt;", "escape html")
ok(quote.escape("a\nb", "json") == "\"a\\nb\"", "escape json")
# x 语言
ok(quote.template("v = @{v}", {"v": True}, lang="x").text == "v = True", "x 语言布尔")
ok(quote.template("v = @{v}", {"v": None}, lang="x").text == "v = None", "x 语言 None")
# 标识符清洗与 @@
ok(quote.template("let @{n:ident} = 1;", {"n": "1 a-b"}).text == "let _1_a_b = 1;", ":ident 清洗")
ok(quote.template("a@@b", {}).text == "a@b", "@@ 转义为字面 @")
# 嵌套取值
ok(quote.template("@{a.b}", {"a": {"b": 7}}).text == "7", "点路径取值")
# 缺失变量报错
hit = False
try:
    quote.template("@{missing}", {})
except KeyError:
    hit = True
ok(hit, "缺少插值变量抛 KeyError")
hit2 = False
try:
    quote.template("@{unclosed", {})
except ValueError:
    hit2 = True
ok(hit2, "未闭合占位符抛 ValueError")

# ---- 自动缩进：多行片段按插入点行缩进对齐 ----
body = quote.fragment("if (x) {\n  y();\n}")
t2 = quote.template("function f() {\n  @{body}\n}", {"body": body}, lang="js")
ok(t2.text == "function f() {\n  if (x) {\n    y();\n  }\n}", "多行片段自动缩进")
# 嵌套组合：片段里再拼片段仍保持相对缩进
inner = quote.template("  const z = @{v};", {"v": "s"}, lang="js")
outer = quote.template("function g() {\n  @{inner}\n}", {"inner": inner}, lang="js")
ok(outer.text == "function g() {\n    const z = \"s\";\n}", "模板嵌套缩进")

# ---- hygienic：标识符级作用域重写 ----
code = 'function f(x) { return obj.x + x; } // x in comment\nconst s = "x";'
rw = quote.rewrite(code, {"x": "x_9"})
ok("function f(x_9)" in rw and "obj.x + x_9" in rw, "rewrite 只改标识符，不改属性访问")
ok('// x in comment' in rw and '"x"' in rw, "rewrite 跳过注释与字符串")
sc = quote.Scope()
v1 = sc.fresh("tmp")
v2 = sc.fresh("tmp")
ok(v1 != v2 and v1.startswith("tmp_"), "Scope.fresh 唯一")
bound = sc.bind("x")
ok(bound != "x" and bound.startswith("x_"), "Scope.bind 生成新名")
out = sc.rewrite("let y = x + obj.x;")
ok(("let y = " + bound + " + obj.x;") == out, "Scope.rewrite 按绑定重写")
# 模板卫生：rename / scope 只改模板字面代码，不动插值键和插值值
tr = quote.template("let v = @{val}; return v;", {"val": 10}, rename={"v": "v_9"})
ok(tr.text == "let v_9 = 10; return v_9;", "template rename 重写模板代码")
ts = quote.template("let v = @{val}; return v;", {"val": 10}, scope=sc)
ok(ts.text == "let v = 10; return v;", "template scope 未绑定名字保持")
# prefix_idents：按跳过表给自由标识符加前缀（vjs 的 _ctx. 风格）
p = quote.prefix_idents("return a + obj.b + if", "$ctx_", skip=["a"])
ok(p == "return a + $ctx_obj.b + if", "prefix_idents 跳过属性/关键字/显式名单")
ok(quote.gensym("g") != quote.gensym("g"), "gensym 唯一")

# ---- 组合与反插值 ----
j = quote.join([quote.fragment("a();"), quote.fragment("b();")], "\n")
ok(j.text == "a();\nb();", "join 多行")
ok(j.lang == "js", "join 继承语言")
c = quote.concat("start", f, 1)
ok(c.text == "startconst x = 1;1", "concat 原样拼片段")
ok(quote.unquote(f) == "const x = 1;", "unquote 取文本")
ok(quote.text(h) == h.text, "text 与 .text 一致")
# rewrite 对 Fragment 返回 Fragment
rf = quote.rewrite(quote.fragment("x + y"), {"x": "a"})
ok(isinstance(rf, quote.Fragment) and rf.text == "a + y", "rewrite 保持 Fragment 类型")

print("quote_codegen: " + str(npass) + " assertions PASSED")
