# peg_parser.x - 愿望清单 4.1 外部语法解析基础设施回归测试
# PEG / 解析组合子（回溯、命名捕获、错误 span、带位置通用节点）+ ast 可插拔 grammar
import peg
import ast

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# ---- 基础组合子与回溯 ----
ws = peg.regex("[ \t\r\n]*")
ident = peg.regex("[A-Za-z_][A-Za-z0-9_]*")
num = peg.regex("[0-9]+")
kw_let = peg.token("let")
kw_if = peg.token("if")

ok(peg.parse(peg.literal("ab"), "abc") == "ab", "literal")
ok(peg.parse(ident, "abc123") == "abc123", "regex")
# token 词边界：if 不匹配 iffy，但匹配 if 后跟空格
try:
    peg.parse(kw_if, "iffy")
    ok(False, "token 应拒绝 iffy")
except Exception:
    ok(True, "token 词边界拒绝 iffy")
ok(peg.parse(peg.seq(kw_if, ws, ident), "if x")[2] == "x", "token 命中关键字")
ok(peg.parse(peg.choice(peg.seq(peg.literal("ab"), peg.literal("x")),
                        peg.seq(peg.literal("ab"), peg.literal("c"))), "abc") == ["ab", "c"],
   "choice 回溯")
ok(peg.parse(peg.seq(peg.optional(peg.literal("a")), peg.literal("b")), "b") == [None, "b"],
   "optional 回退")
ok(peg.parse(peg.many(peg.regex("[0-9]")), "123") == ["1", "2", "3"], "many")
ok(peg.parse(peg.many1(num), "42") == ["42"], "many1")
ok(peg.parse(peg.seq(peg.not_(peg.literal("x")), peg.any()), "a") == [None, "a"], "not_ 前瞻")
ok(peg.parse(peg.seq(peg.and_(peg.literal("a")), peg.any()), "a") == ["a", "a"], "and_ 前瞻")
ok(peg.parse(peg.seq(peg.literal("a"), peg.eof()), "a") == ["a", None], "eof")
ok(peg.parse(peg.any(), "你") == "你", "any 按码点消费")

# ---- 递归语法 + 命名捕获 + 带位置节点 ----
expr = peg.ref(lambda: expr_rule)
atom = peg.choice(num, ident, peg.seq(peg.literal("("), ws, expr, ws, peg.literal(")")))
expr_rule = peg.node("Expr", {"first": atom})
stmt = peg.node("Let",
    peg.capture("kw", kw_let),
    peg.capture("name", peg.map(peg.seq(ws, ident, ws), lambda x: x[1])),
    peg.capture("value", peg.map(peg.seq(peg.literal("="), ws, expr), lambda x: x[2])))
stmt_ws = peg.map(peg.seq(ws, stmt), lambda x: x[1])
mod = peg.node("Module", {"body": peg.many(stmt_ws)})
root_rule = peg.map(peg.seq(mod, ws, peg.eof()), lambda x: x[0])
doc = peg.parse(root_rule, "  let a = 1 let b = 2 ", "demo.x")
ok(doc.type == "Module", "节点类型")
ok(doc.line == 1 and doc.col == 1, "节点起始行列")
ok(doc.end_line == 1 and doc.end_col == 22, "节点结束行列")
ok(len(doc.body) == 2, "many 字段为列表")
it = doc.body[0]
ok(it.type == "Let" and it.kw == "let" and it.name == "a", "命名捕获字段")
ok(it.value.type == "Expr" and it.value.first == "1", "嵌套节点与叶子文本")
ok(it.span == (2, 11), "节点码点偏移 span")
ok(it.text == "let a = 1", "节点原文 text")
ok(it.value.span == (10, 11), "子节点 span")
ok(doc.text == "  let a = 1 let b = 2", "根节点原文（不含尾部未消费空白）")

# 中文源码的列/偏移按码点计（与 1.1/1.5 同口径）
cn = peg.node("Note", {"k": peg.literal("注"), "v": peg.map(peg.seq(peg.literal(": "), num), lambda x: x[1])})
c = peg.parse(cn, "注: 42")
ok(c.k == "注" and c.v == "42", "中文字面量匹配")
ok(c.col == 1 and c.end_col == 6, "中文节点列号按码点")
ok(c.span == (0, 5), "中文节点偏移按码点")
ok(c.text == "注: 42", "中文 text 切片")

# ---- 错误 span 与期望 ----
err = None
try:
    peg.parse(peg.seq(peg.literal("ok"), peg.literal("!")), "ok?", "bad.x")
except Exception as e:
    err = str(e)
ok(err != None and "SyntaxError" in err, "解析失败抛 SyntaxError")
ok("bad.x:1:3" in err, "错误带文件名行列")
ok("偏移 2..3" in err, "错误带码点偏移范围")
ok("'!'" in err, "错误带期望 token")
ok("期望" in err, "错误消息说明期望")
err2 = None
try:
    peg.parse(peg.seq(ident, ws, peg.literal("=")), "abc")

except Exception as e2:
    err2 = str(e2)
ok(err2 != None and "偏移 3..4" in err2, "EOF 失败位置在输入末尾")

# ---- 语义动作 map ----
sumpair = peg.map(peg.seq(num, peg.literal("+"), num),
                  lambda x: int(x[0]) + int(x[2]))
ok(peg.parse(sumpair, "20+22") == 42, "map 语义动作")

# ---- 与 ast 模块共用节点模型 ----
d = ast.dump(it)
ok('"type": "Let"' in d and '"name": "a"' in d, "ast.dump 可用")
allnodes = ast.walk(doc)
ok(len(allnodes) >= 5, "ast.walk 遍历通用节点")
ok(any(n.type == "Expr" for n in allnodes), "ast.walk 含子节点")

class Counter(ast.NodeVisitor):
    def __init__(self):
        self.n = 0
    def visit_Let(self, node):
        self.n = self.n + 1
        self.generic_visit(node)
ctr = Counter()
ctr.visit(doc)
ok(ctr.n == 2, "NodeVisitor 可访问通用节点类型")

# ---- ast.parse 可插拔 grammar ----
ok("x" in ast.grammars(), "默认注册 x 语法")
mini_rule = peg.node("Mini", {"names": peg.many1(peg.seq(ident, ws))})
ast.register_grammar("mini", lambda src, fn: peg.parse(mini_rule, src, fn))
ok("mini" in ast.grammars(), "register_grammar 注册")
mn = ast.parse("aa bb ", grammar="mini")
ok(mn.type == "Mini", "ast.parse 按语法名解析")
ok(len(mn.names) == 2 and mn.names[0][0] == "aa", "自定义语法结果字段")
# 直接传函数
mn2 = ast.parse("cc ", grammar=lambda src, fn: peg.parse(mini_rule, src, fn))
ok(mn2.names[0][0] == "cc", "ast.parse 传解析函数")
# 直接传带 parse() 的规则对象
mn3 = ast.parse("dd ", grammar=mini_rule)
ok(mn3.names[0][0] == "dd", "ast.parse 传规则对象")
# 传文件名
try:
    ast.parse("?", grammar="mini", filename="custom.vue")
    ok(False, "非法输入应报错")
except Exception as e3:
    ok("custom.vue:1:1" in str(e3), "自定义语法错误带文件名")
# 默认 x 语法仍可用
xnode = ast.parse("a = 1\n")
ok(xnode.type == "Module", "默认 x 语法不受影响")
ok(xnode.line == 1, "x AST 节点也暴露位置属性")

print("peg_parser: " + str(npass) + " assertions PASSED")
