# diagnostics_contract.x - 诊断口径与报错位置契约回归
#
# 覆盖：字符串字面量里的 ${、re.sub 回调、未绑定局部变量、文本/二进制模式、
# UnicodeDecodeError、ast 统一诊断出口、os.system / system.system。
# 全部为确定性断言；无异常时打印 "DIAG CONTRACT PASSED"。

import os
import re
import ast
import peg
import system

passed = 0
def ok(cond, label):
    global passed
    assert cond, label
    passed += 1

def section(t):
    print("== " + t + " ==")

# ---------------------------------------------------------------- 1. 字符串字面量里的 ${
section("字符串字面量里的 ${")
ok("${" == "${", "双引号里的 ${ 是字面量")
ok('${a}' == "${a}", "单引号里的 ${ 是字面量")
ok(type(`plain`) == str and `plain` == "plain", "反引号普通字符串")
tmpl = `id-${string}`
ok("id-" in tmpl and "${string}" in tmpl, "反引号模板字面量类型描述")

# ---------------------------------------------------------------- 2. re.sub 回调
section("re.sub 回调")
ok(re.sub(r"[a-z]+", lambda m: "[" + m.group(0) + "]", "abc123def") == "[abc]123[def]",
   "re.sub 回调替换")
ok(re.sub(r"\d", lambda m: "<" + m.group(0) + ">", "a1b2") == "a<1>b<2>",
   "re.sub 回调多次匹配")
badRepl = None
try:
    re.sub(r"a", 42, "a")
except TypeError as e:
    badRepl = str(e)
ok(badRepl != None and "str" in badRepl and "可调用" in badRepl,
   "re.sub 非法替换类型抛 TypeError")
badRet = None
try:
    re.sub(r"a", lambda m: 7, "a")
except TypeError as e:
    badRet = str(e)
ok(badRet != None and "str" in badRet, "re.sub 回调返回非 str 抛 TypeError")

# ---------------------------------------------------------------- 3. 未绑定局部变量
section("未绑定局部变量")
def ub_self():
    g = g + 1

ubErr = None
try:
    ub_self()
except UnboundLocalError as e:
    ubErr = str(e)
ok(ubErr != None and "'g'" in ubErr and "未绑定" in ubErr, "先引用后赋值报 UnboundLocalError")
ok(ubErr != None and "第 " in ubErr and " 行" in ubErr, "UnboundLocalError 带行号")

# 多次调用触发 JIT 路径，结果必须与解释器一致（仍抛 UnboundLocalError）
ubLoop = 0
for i in range(12):
    try:
        ub_self()
    except UnboundLocalError:
        ubLoop += 1
ok(ubLoop == 12, "JIT/解释器均抛 UnboundLocalError")

def ub_branch(flag):
    if flag:
        x = 1
    return x
ok(ub_branch(True) == 1, "分支已赋值时正常")
ubBranchErr = None
try:
    ub_branch(False)
except UnboundLocalError as e:
    ubBranchErr = str(e)
ok(ubBranchErr != None and "'x'" in ubBranchErr, "分支未覆盖报 UnboundLocalError")

def ub_del():
    x = 5
    del x
    return x
ubDelErr = None
try:
    ub_del()
except UnboundLocalError as e:
    ubDelErr = str(e)
ok(ubDelErr != None and "'x'" in ubDelErr, "del 后读取报 UnboundLocalError")

# locals() 不包含未绑定槽
def ub_locals(flag):
    if flag:
        y = 1
    return locals()
ok("y" not in ub_locals(False), "locals() 跳过未绑定槽")

# ---------------------------------------------------------------- 4. 文本 / 二进制模式
section("文本 / 二进制模式")
path = "/tmp/xen_diag_contract.bin"
raw = bytearray([0x77, 0x4F, 0x46, 0x32, 0xFF, 0xFE, 0x80, 0x61])
with open(path, "wb") as f:
    f.write(raw)
with open(path, "rb") as f:
    b = f.read()
ok(type(b) == bytearray, "rb 返回 bytearray")
ok(len(b) == 8 and b[0] == 0x77 and b[4] == 0xFF, "rb 原始字节完整")
decErr = None
try:
    with open(path, "r") as f:
        f.read()
except UnicodeDecodeError as e:
    decErr = str(e)
ok(decErr != None, "文本模式读非 UTF-8 抛 UnicodeDecodeError")
ok(decErr != None and "UTF-8" in decErr, "解码错误说明 UTF-8")
ok(decErr != None and "字节偏移 4" in decErr, "解码错误带字节偏移")
ok(decErr != None and '"rb"' in decErr, "解码错误提示改用 rb")
ok(isinstance(UnicodeDecodeError("x"), ValueError), "UnicodeDecodeError 是 ValueError 子类")
os.remove(path)

# ---------------------------------------------------------------- 5. ast 统一诊断出口
section("ast 统一诊断出口")
src = "let x = 1 +\n"
lc = ast.line_col(src, 10)
ok(lc["line"] == 1 and lc["col"] == 11 and lc["offset"] == 10, "ast.line_col 行列与偏移")
cn = ast.line_col("注: 42", 2)
ok(cn["line"] == 1 and cn["col"] == 3 and cn["offset"] == 2, "ast.line_col 按码点计")
msg = ast.diagnostic("var x", 0, "关键字 let", "demo.dsl", 3)
ok(msg == "SyntaxError: demo.dsl:1:1: 期望 关键字 let（行 1 列 1，偏移 0..3）",
   "ast.diagnostic 与 peg 同格式")
failMsg = None
try:
    ast.fail("var x", 0, "关键字 let", "demo.dsl", 3)
except Exception as e:
    failMsg = str(e)
ok(failMsg == msg, "ast.fail 抛出同格式诊断")

def parse_mini(source, filename):
    if not source.startswith("let"):
        ast.fail(source, 0, "关键字 let", filename, 3)
    return peg.node("MiniStmt", {})

ast.register_grammar("contract_mini", parse_mini)
gmErr = None
try:
    ast.parse("var x", "m.dsl", grammar="contract_mini")
except Exception as e:
    gmErr = str(e)
ok(gmErr != None and "SyntaxError: m.dsl:1:1" in gmErr and "期望 关键字 let" in gmErr,
   "自定义 grammar 经 ast.fail 统一报错")
ok("contract_mini" in ast.grammars(), "自定义 grammar 已注册")

# ---------------------------------------------------------------- 6. os.system / system.system
section("os.system / system.system")
ok("system" in dir(os), "os.system 存在")
ok(os.system("true") == 0, "os.system 成功返回 0")
ok(os.system("exit 3") == 3, "os.system 返回退出码")
ok(system.system("true") == 0, "system.system 别名一致")
sysErr = None
try:
    os.system("")
except ValueError as e:
    sysErr = str(e)
ok(sysErr != None and "不能为空" in sysErr, "os.system 空命令抛 ValueError")

print("DIAG CONTRACT PASSED", passed)
