# peg_composable.x - PEG 可组合语法：错误边界/恢复、grammar 一等值、符号绑定、
# 缩进词法层、左递归+packrat memo、增量重解析与统一位置账本
import peg
import ast
import sourcemap

passed = 0
def ok(cond, msg):
    global passed
    assert cond, msg
    passed += 1
def section(t):
    print("== " + t + " ==")

ident = peg.regex("[A-Za-z_][A-Za-z0-9_]*")
num = peg.regex("[0-9]+")
ws = peg.regex("[ \t\r\n]*")

# ================================================================ 1. 错误边界
section("cut / commit + label + recover")
# cut 锁定回滚：命中 if 后括号缺失，不再尝试其他分支
cutRule = peg.choice(
    peg.seq(peg.token("if"), peg.cut(peg.seq(peg.literal("("), ident, peg.literal(")")))),
    peg.token("ifx"))
cutErr = None
try:
    peg.parse(cutRule, "if x")
except Exception as e:
    cutErr = str(e)
ok(cutErr != None and "期望 '('" in cutErr, "cut 失败锁定分支，不再尝试后续 choice")
ok(peg.parse(peg.commit(peg.literal("a")), "a") == "a", "commit 是 cut 的别名")

# cut 失败不穿透 optional / many
try:
    peg.parse(peg.optional(peg.seq(peg.literal("a"), peg.cut(peg.literal("b")))), "ac")
    ok(False, "optional 内的 cut 失败必须向上传播")
except Exception as e:
    ok("期望 'b'" in str(e), "optional 内的 cut 失败向上传播")
try:
    peg.parse(peg.many(peg.seq(peg.literal("a"), peg.cut(peg.literal("b")))), "ac")
    ok(False, "many 内的 cut 失败必须向上传播")
except Exception as e:
    ok("期望 'b'" in str(e), "many 内的 cut 失败向上传播")

# label 两种参数顺序 + 期望名替代底层细节
le1 = None
try:
    peg.parse(peg.label(peg.literal("xy"), "目标"), "z")
except Exception as e:
    le1 = str(e)
ok(le1 != None and "期望 目标" in le1 and "'xy'" not in le1, "label(rule, name) 命名期望")
le2 = None
try:
    peg.parse(peg.label("目标", peg.seq(peg.literal("x"), peg.literal("y"))), "z")
except Exception as e:
    le2 = str(e)
ok(le2 != None and "期望 目标" in le2, "label(name, rule) 同义")

# recover：多条错误跨行收集，一次给出完整期望集合（含行列区间）
stmt = peg.node("Stmt", {
    "kw": peg.choice(peg.token("let"), peg.token("print")),
    "sp": peg.literal(" "),
    "name": peg.map(peg.seq(ident, peg.regex("[^\n]*")), lambda x: x[0]),
})
nl = peg.literal("\n")
prog = peg.map(peg.seq(peg.node("Prog", {
    "body": peg.many(peg.map(peg.seq(peg.recover(stmt), peg.optional(nl)), lambda x: x[0])),
}), peg.eof()), lambda x: x[0])
srcBad = "let x = 1\nprint 9\nprint ok yes\nlet 7\n"
rep = peg.parse_report(prog, srcBad, filename="multi.tt")
ok(rep["ok"] == True, "recover 后整体解析成功")
ok(len(rep["errors"]) == 2, "跨行收集两条错误而非撞第一行就停")
ok(rep["errors"][0]["line"] == 2 and rep["errors"][0]["col"] == 7, "第一条错误定位到第 2 行第 7 列")
ok(rep["errors"][1]["line"] == 4 and rep["errors"][1]["col"] == 5, "第二条错误定位到第 4 行第 5 列")
types = []
for n in rep["value"].body:
    types.append(n.type)
ok(types == ["Stmt", "Error", "Stmt", "Error"], "恢复点产出 Error 节点并继续解析后续语句")
en = rep["value"].body[1]
ok(en.type == "Error" and en.message != None and len(en.expected) >= 1, "Error 节点带 message/expected")
ok(en.diagnostic["line"] == 2 and en.diagnostic["col"] == 7, "Error 节点内嵌诊断与错误表同点")
# parse_report 顶层失败不抛异常，返回最远失败点与完整期望集合
repTop = peg.parse_report(
    peg.choice(peg.literal("let"), peg.literal("print"), peg.token("if")),
    "varxxxx", filename="top.tt")
ok(repTop["ok"] == False and repTop["value"] is None, "解析失败时 parse_report 返回 ok=False/value=None")
ok(len(repTop["errors"]) == 1, "顶层失败给出 1 条主诊断")
eTop = repTop["errors"][0]
ok(eTop["line"] == 1 and eTop["col"] == 1 and eTop["offset"] == 0, "最远失败点行列/偏移正确")
ok(len(eTop["expected"]) == 3, "完整期望集合含 3 个分支")
lenOff = []
for ex in eTop["expected"]:
    lenOff.append(ex["end_offset"])
ok(lenOff == [3, 5, 2], "每条期望按各自长度给出码点区间")
ok(eTop["expected"][1]["end_col"] == 6 and eTop["expected"][2]["end_col"] == 3, "期望区间含行列终点")
ok(eTop["expected"][0]["byte_end"] == 3 and eTop["expected"][1]["byte_end"] == 5, "期望区间含字节终点")

# recover + 同步规则：跳到分隔符前，分隔符留给后续语法消费
seqRule = peg.seq(
    peg.recover(peg.seq(peg.token("ok"), peg.literal(" "), ident), peg.literal(";")),
    peg.literal(";"),
    peg.token("ok"), peg.literal(" "), ident)
repSync = peg.parse_report(seqRule, "ok ;ok y", filename="sync.tt")
ok(repSync["ok"] == True and len(repSync["errors"]) == 1, "sync 恢复后继续消费后续语法")
ok(repSync["errors"][0]["col"] == 4, "sync 模式的失败点在最远失败处")
# clean parse 不应因 many(recover(...)) 在 EOF 生成幽灵错误
clean = peg.parse_report(prog, "let a b\nprint c d\n")
ok(clean["ok"] == True and len(clean["errors"]) == 0, "恢复语法在干净输入上零错误")

# ================================================================ 2. grammar 一等值
section("grammar / compose / extend / override / scoped")
numNode = peg.node("Num", {"v": peg.map(num, lambda s: int(s))})
base = peg.grammar("Base", {
    "start": peg.rule("expr"),
    "expr": peg.rule("term"),
    "term": numNode,
})
ok(isinstance(base, peg.Grammar), "Grammar 是一等值并支持 isinstance")
ok(base.name == "Base" and base.entry == "start", "grammar 带 name/entry")
ok(base.names() == ["start", "expr", "term"], "grammar.names 按声明顺序")
ok(peg.parse(base, "42").v == 42, "parse(grammar) 走入口规则")
ok(base.rule("term").parse("7").v == 7, "grammar.rule(name) 取出绑定语法的规则")
# ast.parse 接受 grammar 与 visitor
ast.register_grammar("composable_base", base)
ok(peg.parse(base, "5").type == "Num", "grammar 产出节点类型")
class CountNum(ast.NodeVisitor):
    def __init__(self):
        self.n = 0
    def visit_Num(self, node):
        self.n += 1
        self.generic_visit(node)
cv = CountNum()
cv.visit(ast.parse("6", grammar="composable_base"))
ok(cv.n == 1, "grammar 节点可被 ast.NodeVisitor 访问")

# override 单条规则覆盖
over = peg.override(base, "term", peg.node("Hex", {"h": peg.regex("[0-9a-f]+")}))
ok(peg.parse(over, "ff").type == "Hex", "override 替换单条规则")
ok(peg.parse(base, "12").type == "Num", "override 不改变原语法")
# extend 整份继承 + 多份覆盖
ext = peg.extend(base, {"term": peg.node("Num2", {"v": peg.map(peg.regex("[0-9]+"), lambda s: int(s) + 1)})},
                 {"expr": peg.map(peg.seq(peg.literal("#"), peg.rule("term")), lambda x: x[1])})
ok(peg.parse(ext, "#41").type == "Num2" and peg.parse(ext, "#41").v == 42, "extend 多份声明合并+整份继承")
ok("start" in ext.names() and "expr" in ext.names() and "term" in ext.names(), "extend 保留基础规则表")
# compose 合并多语法并允许跨语法引用
ga = peg.grammar("A", {"start": peg.rule("expr"),
    "expr": peg.map(peg.seq(peg.literal("a"), peg.rule("term")), lambda x: "E(" + x[1] + ")")})
gb = peg.grammar("B", {"term": peg.map(peg.literal("b"), lambda s: "T(" + s + ")")})
comp = peg.compose(ga, gb)
ok(comp.name == "A" and peg.parse(comp, "ab") == "E(T(b))", "compose 合并规则并解析跨语法命名引用")
# compose 后者覆盖前者同名规则
gc = peg.grammar("C", {"start": peg.map(peg.literal("c"), lambda s: "C")})
ok(peg.parse(peg.compose(ga, gb, gc), "c") == "C", "compose 后者覆盖同名 start")
ok(peg.parse(peg.extend(ga, gb), "ab") == "E(T(b))", "extend 也能挂接跨语法规则")
# scoped 按域挂子语法：子规则命名空间 + 回退基础语法
sub = peg.grammar("JS", {
    "start": peg.node("Sum", {
        "a": peg.map(peg.seq(peg.rule("atom"), peg.literal(" ")), lambda x: x[0]),
        "b": peg.rule("term"),
    }),
    "atom": peg.node("Atom", {"name": ident}),
    "term": numNode,
})
scopedG = peg.scoped(base, "js", sub)
sn = peg.parse(scopedG.rule("js"), "foo 7")
ok(sn.type == "Sum" and sn.a.name == "foo" and sn.b.v == 7, "scoped 子语法入口可解析")
ok(scopedG.names() == ["start", "expr", "term", "js", "js.start", "js.atom", "js.term"],
   "scoped 把子规则挂到命名空间下")
ok(peg.parse(scopedG.rule("js.atom"), "bar").name == "bar", "scoped 命名空间规则可寻址")
# 子语法未定义的命名引用回退基础语法
sub2 = peg.grammar("Sub2", {"start": peg.node("Pair", {
    "x": peg.map(peg.seq(peg.literal("x"), peg.rule("term")), lambda v: v[1])})})
scoped2 = peg.scoped(base, "q", sub2)
pn = peg.parse(scoped2.rule("q"), "x9")
ok(pn.type == "Pair" and pn.x.v == 9, "scoped 命名引用回退基础语法")
ok(peg.parse(base, "3").type == "Num", "scoped 不改写基础语法")

# 组合语法产出节点仍共用统一位置模型（line/col/span/byte_* + sourcemap）
posSrc = "第一行\n  x 23"
posRule = peg.node("Doc", {
    "head": peg.map(peg.seq(peg.literal("第一行"), peg.literal("\n")), lambda x: x[0]),
    "body": peg.node("Line", {"x": peg.literal("  x "), "n": peg.rule("term")}),
})
posG = peg.extend(base, {"start": posRule})
pd = peg.parse(posG, posSrc, filename="pos.dsl")
ln = pd.body
lcN = ast.line_col(posSrc, ln.start)
spN = sourcemap.position(ln)
ok(ln.line == 2 and ln.col == 1 and ln.end_line == 2 and ln.end_col == 7, "组合语法节点行列为 1-based 码点")
ok(ln.start == 4 and ln.end == 10, "组合语法节点码点 span")
ok(lcN["line"] == ln.line and lcN["col"] == ln.col and lcN["offset"] == ln.start,
   "ast.line_col 与节点位置一致")
ok(spN["line"] == ln.line and spN["col"] == ln.col and spN["start"] == ln.start and
   spN["end"] == ln.end, "sourcemap.position 与节点位置一致")
ok(ln.byte_start == 10 and ln.byte_end == 16, "组合语法节点 byte_start/byte_end 与码点换算一致")

# ================================================================ 3. 符号原语
section("scope / declare / resolve / symbol")
decl = peg.node("Decl", {"sym": peg.declare(ident)})
ref = peg.node("Ref", {"sym": peg.resolve(ident)})
# 同一作用域：声明与引用同 id；节点字段里是结构化 symbol
same = peg.parse(peg.node("Same", {
    "d": peg.seq(decl, peg.literal(" ")),
    "r": ref,
}), "xx xx")
dSym = same.d[0].sym
rSym = same.r.sym
ok(dSym["name"] == "xx" and dSym["id"] == 0 and dSym["resolved"] == True, "declare 产出 symbol（id/name/resolved）")
ok(rSym["name"] == "xx" and rSym["id"] == 0 and rSym["resolved"] == True, "resolve 绑定到同一 symbol id")
ok(same.d[0].line == 1 and same.d[0].col == 1, "symbol 声明带位置")
# 嵌套作用域：同名遮蔽分得不同 id，退出作用域后回指外层
sh = peg.scope(peg.seq(
    decl, peg.literal(" "),
    peg.scope(peg.seq(decl, peg.literal(" "), ref), name="inner"), peg.literal(" "),
    ref))
shNode = peg.parse(sh, "a a a a")
outerDecl = shNode[0].sym
innerDecl = shNode[2][0].sym
innerRef = shNode[2][2].sym
outerRef = shNode[4].sym
ok(outerDecl["id"] == 0 and innerDecl["id"] == 1, "内层同名声明分得新的 symbol id")
ok(innerRef["id"] == innerDecl["id"], "内层引用绑定内层声明")
ok(outerRef["id"] == outerDecl["id"] and outerRef["id"] != innerRef["id"],
   "退出作用域后引用回指外层 symbol id")
ok(outerDecl["scope"] != innerDecl["scope"], "作用域 id 区分定义域")
# resolve 未命中产出 unresolved；required=True 当普通期望失败
un = peg.parse(peg.node("U", {"s": peg.resolve(ident)}), "missing")
ok(un.s["id"] == -1 and un.s["resolved"] == False, "未解析符号 resolved=False/id=-1")
reqErr = None
try:
    peg.parse(peg.resolve(ident, required=True), "zzz")
except Exception as e:
    reqErr = str(e)
ok(reqErr != None and "声明的名字 'zzz'" in reqErr and "偏移 3..6" in reqErr,
   "required=True 时按名字长度报期望失败")
# refs 记录引用位置（改写按 id 走）
rr = peg.parse(peg.node("R", {"d": peg.seq(decl, peg.literal(" ")), "r": peg.seq(ref, peg.literal(" "), ref)}), "k k k k")
ok(len(rr.r[0].sym["refs"]) >= 1 and rr.r[0].sym["refs"][0]["col"] == 3, "resolve 记录引用位置 refs")
ok(rr.d[0].sym["id"] == rr.r[0].sym["id"] and rr.r[0].sym["id"] == rr.r[2].sym["id"],
   "多处引用共享同一 symbol id（可按 id 改写）")
# symbol(name, id) 固定符号
sy = peg.parse(peg.node("Y", {"p": peg.seq(peg.symbol("builtin", 7), peg.symbol("free"))}), "")
ok(sy.p[0]["name"] == "builtin" and sy.p[0]["id"] == 7 and sy.p[0]["resolved"] == True,
   "symbol(name, id) 产出固定符号")
ok(sy.p[1]["id"] == -1 and sy.p[1]["resolved"] == False, "symbol(name) 未指定 id 为未解析")

# ================================================================ 4. 缩进词法层
section("indent / dedent / line")
ws1 = peg.regex("[ \t]+")
stmtLine = peg.node("LI", {"name": peg.map(peg.seq(ident, peg.line()), lambda x: x[0])})
# 两层缩进：indent 压栈，dedent 逐级弹栈对齐
ws0 = peg.regex("[ \t]*")
indProg = peg.seq(
    peg.indent(), ws1, stmtLine,
    peg.literal("\n"), peg.indent(), ws1, stmtLine,
    peg.literal("\n"), peg.dedent(), ws0, stmtLine,
    peg.literal("\n"), peg.dedent(), ws0, stmtLine,
    peg.eof())
indSrc = "    a\n        b\n    c\nd"
ir = peg.parse(indProg, indSrc)
ok(ir[0] == 4 and ir[2].name == "a", "indent 产出缩进宽度并匹配首行")
ok(ir[4] == 8 and ir[6].name == "b", "第二层 indent 压栈到 8")
ok(ir[8] == 1 and ir[10].name == "c", "dedent 弹回 4 对齐第三行")
ok(ir[12] == 1 and ir[14].name == "d", "dedent 回到第 0 层")
# tab 宽度
tabR = peg.parse(peg.seq(peg.indent(tab=8), ws1, stmtLine), "\ta b")
ok(tabR[0] == 8 and tabR[2].name == "a", "indent(tab=8) 按制表宽度计量")
# indent 子规则失败回滚栈与位置
try:
    peg.parse(peg.indent(peg.seq(ws1, peg.literal("zzz"))), "    aaa")
    ok(False, "indent 子规则失败应报错")
except Exception:
    ok(True, "indent 子规则失败报错")
ok(peg.parse(peg.choice(peg.indent(peg.seq(ws1, peg.literal("zzz"))),
                        peg.seq(ws1, peg.literal("aaa"))), "    aaa")[1] == "aaa",
   "indent 子规则失败后位置/栈回滚，choice 可走备选")
# 失败姿态
try:
    peg.parse(peg.indent(), "abc")
    ok(False, "无缩进时 indent 应失败")
except Exception as e:
    ok("期望 缩进块" in str(e), "indent 无缩进失败期望")
try:
    peg.parse(peg.dedent(), "abc")
    ok(False, "顶层 dedent 应失败")
except Exception as e:
    ok("期望 缩进块内" in str(e), "dedent 在无缩进块时报错")
# line()：整行文本（不含换行）；line(rule) 不跨行、失败回滚
ok(peg.parse(peg.line(), "abc\ndef") == "abc", "line() 匹配整行不含换行")
q = peg.node("Q", {"s": peg.seq(peg.literal("\""), peg.line(peg.regex("[^\"\n]*")), peg.literal("\""))})
ok(peg.parse(q, "\"hello world\"\n").s[1] == "hello world", "行内引号骨架可直接组合")
ok(peg.parse(peg.seq(peg.line(ident), peg.literal("\n"), peg.line()), "abc\ndef")[2] == "def",
   "line(rule) 停在本行并可继续下一行")
ok(peg.parse(peg.choice(peg.line(peg.literal("zz")), peg.line()), "abc") == "abc",
   "line(rule) 失败回滚后可由备选匹配整行")
try:
    peg.parse(peg.line(peg.seq(peg.literal("abc"), peg.literal("de"))), "abc\ndef")
    ok(False, "line(rule) 不得跨越行尾")
except Exception:
    ok(True, "line(rule) 不跨行边界")

# ================================================================ 5. 左递归 + memo
section("左递归 + packrat memo")
arith = peg.grammar("Arith", {
    "expr": peg.choice(
        peg.node("Add", {"l": peg.rule("expr"), "op": peg.literal("+"), "r": peg.rule("term")}),
        peg.rule("term")),
    "term": numNode,
}, start="expr")
ae = peg.parse(arith, "1+2+3")
ok(ae.type == "Add" and ae.l.type == "Add" and ae.l.l.v == 1 and ae.l.r.v == 2 and ae.r.v == 3,
   "直接左递归生成左结合 Add 树")
ok(ae.text == "1+2+3" and ae.span == (0, 5) and ae.l.span == (0, 3) and ae.r.span == (4, 5),
   "左递归节点仍共用同一位置模型")
mul = peg.grammar("Mul", {
    "expr": peg.choice(
        peg.node("Add", {"l": peg.rule("expr"), "op": peg.literal("+"), "r": peg.rule("mul")}),
        peg.rule("mul")),
    "mul": peg.choice(
        peg.node("Mul", {"l": peg.rule("mul"), "op": peg.literal("*"), "r": peg.rule("atom")}),
        peg.rule("atom")),
    "atom": peg.choice(numNode,
        peg.map(peg.seq(peg.literal("("), peg.rule("expr"), peg.literal(")")), lambda x: x[1])),
}, start="expr")
md = peg.parse(mul, "1+2*3+4")
mdDump = ast.dump(md)
ok(mdDump.count('"type": "Add"') == 2 and mdDump.count('"type": "Mul"') == 1,
   "双优先级左递归（+/*）与括号正确结合")
# 间接左递归
ind = peg.grammar("Ind", {
    "a": peg.choice(peg.map(peg.seq(peg.rule("b"), peg.literal("x")), lambda v: "a(" + v[0] + "x)"), peg.const("a0")),
    "b": peg.choice(peg.map(peg.seq(peg.rule("a"), peg.literal("y")), lambda v: "b(" + v[0] + "y)"), peg.literal("z")),
}, start="a")
indVal = peg.parse(ind, "zxy")
ok(indVal == "a(zx)", "间接左递归经种子增长收敛到正确结果")
# packrat memo：同一规则同一位置的回溯重放不重复调用语义动作
calls = 0
def bump(s):
    global calls
    calls = calls + 1
    return s
rWord = peg.map(ident, bump)
memoG = peg.seq(peg.choice(peg.seq(rWord, peg.literal("!")), rWord), peg.literal("?"))
mv = peg.parse(memoG, "ab?")
ok(mv[0] == "ab" and calls == 1, "packrat memo 让回溯重放不再重复求值源动作")
# 可复现：同一输入重复解析产出完全一致的 dump
d1 = ast.dump(peg.parse(arith, "1+2+3"))
d2 = ast.dump(peg.parse(arith, "1+2+3"))
ok(d1 == d2, "重复解析结果可复现、可 diff")

# ================================================================ 6. 增量重解析
section("state.update 增量重解析")
row = peg.node("Row", {
    "name": ident,
    "v": peg.map(peg.seq(peg.literal(" "), peg.regex("[0-9]+"), peg.literal("\n")), lambda x: x[1]),
})
doc = peg.map(peg.seq(peg.node("Doc", {"rows": peg.many(row)}), peg.eof()), lambda x: x[0])
src1 = "a 1\nb 2\nc 3\nd 4\ne 5\n"
st1 = peg.state(doc, src1)
ok(st1.ok == True and len(st1.errors) == 0 and len(st1.value.rows) == 5, "state 初始全量解析")
ok(st1.value.rows[2].v == "3" and st1.value.rows[2].line == 3 and st1.value.rows[2].col == 1,
   "state 节点位置正确")
src2 = "a 1\nb 2\nc 9\nd 4\ne 5\n"
st2 = st1.update(src2)
full2 = peg.parse(doc, src2)
ok(st2.ok == True and ast.dump(st2.value) == ast.dump(full2), "改一处后增量结果与全量一致可 diff")
ok(st2.reused > 0 and st2.reused_until == 10, "只重解析受影响区间，公共前缀 memo 复用")
ok(st2.value.rows[2].v == "9" and st2.value.rows[2].line == 3, "改动处节点值更新且位置不变")
ok(st2.value.rows[4].v == "5" and st2.value.rows[4].line == 5, "未改动尾部节点仍正确")
# 旧状态不被 mutate
ok(ast.dump(st1.value) == ast.dump(peg.parse(doc, src1)), "旧 state 保持可复现快照")
# 改末尾、删除、行首插入、追加
edits = []
edits.append("a 1\nb 2\nc 9\nd 4\ne 50\n")
edits.append("a 1\nb 2\nc 9\nd 4\n")
edits.append("x 0\na 1\nb 2\nc 9\nd 4\ne 50\n")
edits.append("a 1\nb 2\nc 9\nd 4\ne 50\nf 6\n")
cur = st2
okInc = 0
for t in edits:
    cur = cur.update(t)
    if cur.ok and ast.dump(cur.value) == ast.dump(peg.parse(doc, t)):
        okInc += 1
ok(okInc == len(edits), "多次增删改后增量结果始终与全量一致")
# 错误编辑 → 修复
badSrc = "a 1\nb 2\nc 9\nd 4\ne x\n"
stBad = cur.update("a 1\nb 2\nc 9\nd 4\ne x\n")
fullBad = peg.parse_report(doc, badSrc)
ok(stBad.ok == False and len(stBad.errors) == 1 and fullBad["ok"] == False,
   "增量遇到非法输入同样报错")
ok(stBad.errors[0]["line"] == 5 and stBad.errors[0]["col"] == 3 and stBad.errors[0]["offset"] == 18,
   "增量错误位置与全量同口径")
stFix = stBad.update("a 1\nb 2\nc 9\nd 4\ne 6\n")
ok(stFix.ok == True and len(stFix.errors) == 0 and stFix.value.rows[4].v == "6" and
   ast.dump(stFix.value) == ast.dump(peg.parse(doc, "a 1\nb 2\nc 9\nd 4\ne 6\n")),
   "修复后的增量重解析与全量一致且清空旧错误")
# 带符号副作用的语法退化为全量重算但结果仍与全量一致
symState = peg.state(peg.node("S", {"nm": peg.declare(ident)}), "aa")
symState2 = symState.update("bbbb")
ok(symState2.ok == True and symState2.value.nm["name"] == "bbbb" and symState2.value.nm["id"] == 0,
   "带符号语法的 state.update 与全量解析一致")
# recover 语法增量：错误随后修正
recDoc = peg.map(peg.seq(peg.node("RecDoc", {"rows": peg.many(
    peg.map(peg.seq(peg.recover(row), peg.optional(peg.literal("\n"))), lambda x: x[0]))}), peg.eof()),
    lambda x: x[0])
rs1 = peg.state(recDoc, "a 1\nb 2\n")
ok(rs1.ok == True and len(rs1.errors) == 0 and len(rs1.value.rows) == 2, "恢复语法 state 初始正确")
rs2 = rs1.update("a 1\nb x\n")
ok(rs2.ok == True and len(rs2.errors) == 1 and rs2.errors[0]["line"] == 2 and
   rs2.errors[0]["col"] == 3, "恢复语法增量收集错误并继续")
rs3 = rs2.update("a 1\nb 2\n")
ok(rs3.ok == True and len(rs3.errors) == 0 and len(rs3.value.rows) == 2, "恢复语法增量修复后无错误")

# ================================================================ 7. 位置账本一致性
section("统一位置账本（诊断/节点/sourcemap 同口径）")
cnSrc = "注: 42\n第二行"
cnRule = peg.node("Note", {
    "k": peg.literal("注"),
    "v": peg.map(peg.seq(peg.literal(": "), num), lambda x: x[1]),
})
cn = peg.parse(cnRule, cnSrc, filename="cn.dsl")
ok(cn.line == 1 and cn.col == 1 and cn.end_line == 1 and cn.end_col == 6, "中文节点行列按码点")
ok(cn.start == 0 and cn.end == 5 and cn.byte_start == 0 and cn.byte_end == 7,
   "中文节点码点 span 与字节区间并存")
cnLc = ast.line_col(cnSrc, cn.end)
cnSp = sourcemap.position(cn)
ok(cnLc["line"] == cn.end_line and cnLc["col"] == cn.end_col, "ast.line_col 与节点终列一致")
ok(cnSp["line"] == cn.line and cnSp["col"] == cn.col and cnSp["byte_end"] == cn.byte_end,
   "sourcemap.position 与节点位置/字节一致")
# 诊断：最远失败点与期望区间同账本，UTF-8 字节不切半
repCn = peg.parse_report(peg.seq(peg.literal("注"), peg.literal("中"), peg.literal("文")),
                         "注中", filename="cn2.dsl")
ecn = repCn["errors"][0]
lcE = ast.line_col("注中", ecn["offset"])
ok(ecn["line"] == 1 and ecn["col"] == 3 and ecn["offset"] == 2, "EOF 失败点按码点计列")
ok(ecn["byte_start"] == 6 and ecn["byte_end"] == 6, "UTF-8 EOF 字节偏移不切字符")
ok(ecn["expected"][0]["text"] == "'文'" and ecn["expected"][0]["col"] == 3 and
   ecn["expected"][0]["end_col"] == 4, "期望自带行列区间（中文按码点）")
ok(lcE["line"] == ecn["line"] and lcE["col"] == ecn["col"], "诊断与 ast.line_col 同口径")
# 多行中文错误位置
multiSrc = "注\n第二行 坏"
repMulti = peg.parse_report(peg.seq(peg.literal("注\n"), peg.literal("第二行 "),
                                   peg.choice(peg.literal("值"), peg.literal("文本"))),
                            multiSrc, filename="cn3.dsl")
em = repMulti["errors"][0]
ok(em["line"] == 2 and em["col"] == 5 and em["offset"] == 6, "多行中文失败点行列/偏移")
ok(em["byte_start"] == 14 and em["byte_end"] == 17, "多行中文字节偏移")
lcM = ast.line_col(multiSrc, em["offset"])
ok(lcM["line"] == em["line"] and lcM["col"] == em["col"], "多行诊断与 ast.line_col 一致")
ok(em["expected"][0]["col"] == 5 and em["expected"][1]["end_col"] == 7,
   "多条期望各自带行列区间（同一失败点不同长度）")
# Error 节点与诊断共享同一账本
nodeErr = peg.parse(prog, "let x 1\nprint 9\nprint ok\n", filename="errnode.tt")
enode = nodeErr.body[1]
spErr = sourcemap.position(enode)
ok(enode.type == "Error" and spErr["line"] == 2 and spErr["col"] == 1, "Error 节点覆盖恢复区间")
ok(enode.diagnostic["line"] == 2 and enode.diagnostic["col"] == 7, "Error 节点内嵌诊断列")
ok(enode.line == 2 and enode.diagnostic["line"] == 2, "Error 节点起行与诊断位置同源")
# 反汇编/运行时插入符所用的 ast.diagnostic 消息与 peg 位置前缀一致
astMsg = ast.diagnostic(cnSrc, 1, "值", "cn.dsl", 2)
lcAst = ast.line_col(cnSrc, 1)
ok("cn.dsl:" + str(lcAst["line"]) + ":" + str(lcAst["col"]) in astMsg,
   "ast.diagnostic 与位置账本前缀一致")

print("peg_composable: " + str(passed) + " assertions PASSED")
