# 文件/路径/UTF-8 AST/tokenize/元编程 回归

import os
import ast
import tokenize
from pathlib import Path

root = "/tmp/__xen_fmprobe__"
import shutil
if os.exists(root):
    shutil.rmtree(root)
os.makedirs(root + "/sub/deep")
fp = root + "/sub/deep/a.txt"

# ---------------------------------------------------------------- 1. open / with / UTF-8 读取
with open(fp, "w") as f:
    assert f.write("hello\n世界\n") == 13
with open(fp, "r") as f:
    assert f.readline() == "hello\n"
    assert f.read(2) == "世界"        # 文本模式按 UTF-8 字符读，不截断多字节
    assert f.read() == "\n"
    assert f.tell() == 13
    assert f.seek(0) == 0
    assert f.read(1) == "h"
try:
    f.read()
    assert False
except Exception as e:
    assert "文件已关闭" in str(e)
with open(fp, "rb") as f:
    assert len(f.read(2)) == 2        # 二进制模式按字节读
    assert f.read().decode() == "llo\n世界\n"   # 返回 bytearray，decode() 还原文本
with open(fp, "a") as f:
    f.write("tail\n")
with open(fp) as f:
    assert f.readlines() == ["hello\n", "世界\n", "tail\n"]
with open(fp) as f:
    assert [l for l in f] == ["hello\n", "世界\n", "tail\n"]

# with 异常关闭与多条目逆序退出
try:
    with open(fp) as f:
        raise ValueError("boom")
except Exception as e:
    assert e.message == "boom"
log = []
class CM:
    def __init__(self, n): self.n = n
    def __enter__(self): log.append("enter" + self.n); return self
    def __exit__(self, et, ev, tb): log.append("exit" + self.n); return False
with CM("1") as a, CM("2") as b:
    log.append("body")
assert log == ["enter1", "enter2", "body", "exit2", "exit1"]

# ---------------------------------------------------------------- 2. file / dir / path
assert os.exists(fp) and os.isfile(fp) and os.isdir(root)
assert os.path_join(root, "sub", "b.txt") == root + "/sub/b.txt"
assert os.path_basename(fp) == "a.txt"
assert os.path_dirname(fp) == root + "/sub/deep"
assert os.path_splitext(fp) == [root + "/sub/deep/a", ".txt"]
assert os.path_splitext(".hidden") == [".hidden", ""]     # 首位点不是扩展名
assert os.path_splitext("/a.b/c") == ["/a.b/c", ""]        # 不跨目录分隔符找点
assert os.path_splitext("a.tar.gz") == ["a.tar", ".gz"]
# normalize / normpath
assert os.path_normpath("/a/b/../c//./d/") == "/a/c/d"
assert os.path_normpath("a/./b/../c") == "a/c"
assert os.path_normpath("../../a/../b") == "../../b"
assert os.path_normpath("/../../a") == "/a"
assert os.path_normpath("") == "."
assert os.path_normalize("/a//b/../c") == "/a/c"
# walk
Path(root + "/top.txt").write_text("t")
rows = os.walk(root)
assert len(rows) == 3
assert rows[0][0] == root and rows[0][1] == ["sub"] and rows[0][2] == ["top.txt"]
assert rows[1][0] == root + "/sub" and rows[1][1] == ["deep"]
assert rows[2][0] == root + "/sub/deep" and rows[2][2] == ["a.txt"]

# pathlib.Path
p = Path(fp)
assert p.exists() and p.is_file() and not p.is_dir()
assert p.read_text() == "hello\n世界\ntail\n"
assert Path(root + "/w.txt").write_text("你好世界") == 12
assert Path(root + "/w.txt").read_text() == "你好世界"
assert p.name == "a.txt" and p.stem == "a" and p.suffix == ".txt"
assert p.parent == root + "/sub/deep"
assert p.parts == ["tmp", "__xen_fmprobe__", "sub", "deep", "a.txt"]
assert p.joinpath("x", "y") == fp + "/x/y"

# ---------------------------------------------------------------- 3. UTF-8 ast / tokenize
tree = ast.parse("x = '你好'\ndef f(a, b):\n    return a + b\n", "test.x")
assert tree.type == "Module"
dump = ast.dump(tree)
assert "你好" in dump
nodes = ast.walk(tree)
assert nodes[0].type == "Module"
types = [n.type for n in nodes]
assert "Assign" in types and "FunctionDef" in types
consts = [n.value for n in nodes if n.type == "Constant"]
assert "你好" in consts

class V(ast.NodeVisitor):
    def __init__(self):
        self.names = []
        self.generic_count = 0
    def visit_Name(self, node):
        self.names.append(node.id)
    def generic_visit(self, node):
        self.generic_count += 1
        ast.NodeVisitor.generic_visit(self, node)
v = V()
v.visit(tree)
assert sorted(v.names) == ["a", "b", "x"], v.names
assert v.generic_count > 0

toks = tokenize.tokenize("s = '你好世界' + y\n")
strs = [t.string for t in toks if t.type == "STRING"]
assert strs == ["你好世界"]
assert any(t.text == "y" for t in toks)
assert all(t.type not in ("NAME", "NUMBER") for t in tokenize.tokenize(""))
try:
    tokenize.tokenize("'unterminated")
    assert False
except Exception as e:
    assert "tokenize" in str(e)
try:
    ast.parse("def (")
    assert False
except Exception as e:
    assert "SyntaxError" in str(e)

# ---------------------------------------------------------------- 4. compile / exec / eval / locals / globals
assert eval("1 + 2") == 3
assert eval("'你好' + '世界'") == "你好世界"
g = {"x": 10, "y": 20}
assert eval("x + y", g) == 30
assert eval("len('abc') + x", g) == 13
exec(compile("z = x + y", "<c>", "exec"), g)
assert g["z"] == 30
assert "z" not in globals()
assert eval(compile("a * 2", "<c>", "eval"), {"a": 21}) == 42
exec(compile("s = '你好'", "<c>", "exec"))
assert s == "你好"
assert eval("(\n1 +\n2\n)") == 3
try:
    compile("def (", "<s>", "exec")
    assert False
except Exception as e:
    assert "SyntaxError" in str(e)

def fn(p):
    q = p + 1
    return locals(), globals()
loc, glo = fn(5)
assert loc["p"] == 5 and loc["q"] == 6
assert glo["fn"] == fn

# 清理
os.remove(fp)
os.remove(root + "/top.txt")
os.remove(root + "/w.txt")
os.rmdir(root + "/sub/deep")
os.rmdir(root + "/sub")
os.rmdir(root)
print("file_metaprogramming PASSED")
