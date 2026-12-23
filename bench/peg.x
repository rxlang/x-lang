# PEG 组合子专项基准：正则/字面量/回溯/命名捕获/带位置节点
import peg
ws = peg.regex("[ \t\r\n]*")
ident = peg.regex("[A-Za-z_][A-Za-z0-9_]*")
num = peg.regex("[0-9]+")
kw_let = peg.token("let")
expr = peg.ref(lambda: expr_rule)
atom = peg.choice(num, ident, peg.seq(peg.literal("("), ws, expr, ws, peg.literal(")")))
expr_rule = peg.map(peg.seq(atom, ws, peg.literal("+"), ws, atom), lambda x: x[0])
stmt = peg.node("Let",
    peg.capture("kw", kw_let),
    peg.capture("name", peg.map(peg.seq(ws, ident, ws), lambda x: x[1])),
    peg.capture("value", peg.map(peg.seq(peg.literal("="), ws, expr), lambda x: x[2])))
stmt_ws = peg.map(peg.seq(ws, stmt), lambda x: x[1])
mod = peg.node("Module", {"body": peg.many(stmt_ws)})
root_rule = peg.map(peg.seq(mod, ws, peg.eof()), lambda x: x[0])

src = ""
i = 0
while i < 200:
    src += "let x" + str(i) + " = foo + 123 "
    i += 1

def work(n):
    total = 0
    i = 0
    while i < n:
        d = peg.parse(root_rule, src)
        total += len(d.body)
        i += 1
    return total
print(work(40))
