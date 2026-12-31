# sourcemap.x - 愿望清单 4.6：Source Map v3 生成 / VLQ / 节点位置模型
import os
import shutil
import json
import sourcemap
import peg
import ast

npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# ---- VLQ 编码 / 解码 ----
ok(sourcemap.vlq_encode(0) == "A", "VLQ 0 → A")
ok(sourcemap.vlq_encode(1) == "C", "VLQ 1 → C")
ok(sourcemap.vlq_encode(-1) == "D", "VLQ -1 → D")
ok(sourcemap.vlq_encode(15) == "e", "VLQ 15 → e")
ok(sourcemap.vlq_encode(16) == "gB", "VLQ 16 → gB")
for v in [0, 1, -1, 2, -2, 15, 16, -16, 31, 32, 1023, -1024, 123456, -987654]:
    ok(sourcemap.vlq_decode(sourcemap.vlq_encode(v)) == v, "VLQ 往返 " + str(v))
err = ""
try:
    sourcemap.vlq_decode("!")
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "非法 VLQ 字符报 ValueError")
err = ""
try:
    sourcemap.vlq_decode("g")
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "截断 VLQ 报 ValueError")

# ---- 原始映射与标准编码 ----
b = sourcemap.SourceMap(file="out.js", source="a.js")
ok(len(b) == 0, "初始无映射")
b.add_mapping(1, 1, 1, 1, "a.js", "foo")
b.add_mapping(1, 6, 2, 3, "a.js")
b.add_mapping(2, 1, 2, 3, "a.js")
ok(len(b) == 3, "映射计数")
ok(b.encode() == "AAAAA,KACE;AAAA", "标准 VLQ mappings 串")
ok(b.mappings() == b.encode(), "mappings() 别名")
ok(b.sources() == ["a.js"], "sources 去重按首次出现")
ok(b.names() == ["foo"], "names 去重按首次出现")

j = json.loads(b.to_json())
ok(j["version"] == 3, "JSON version=3")
ok(j["file"] == "out.js", "JSON file")
ok(j["sources"] == ["a.js"] and j["names"] == ["foo"], "JSON sources/names")
ok(j["mappings"] == "AAAAA,KACE;AAAA", "JSON mappings")
ok("sourcesContent" not in j, "未设置内容时不输出 sourcesContent")

d = b.to_dict()
ok(d["version"] == 3 and d["mappings"] == "AAAAA,KACE;AAAA", "to_dict 返回同内容")

# 解码往返
segs = sourcemap.decode_mappings(b.encode(), b.sources(), b.names())
ok(len(segs) == 3, "解码段数")
ok(segs[0]["gen_line"] == 1 and segs[0]["gen_col"] == 1, "解码生成位置 1-based")
ok(segs[0]["src_line"] == 1 and segs[0]["src_col"] == 1, "解码源位置 1-based")
ok(segs[0]["source"] == "a.js" and segs[0]["name"] == "foo", "解码 source/name")
ok(segs[1]["gen_col"] == 6 and segs[1]["src_line"] == 2 and segs[1]["src_col"] == 3,
   "解码第二段")
ok(segs[1]["name"] is None, "无名段 name 为 None")
ok(segs[2]["gen_line"] == 2 and segs[2]["gen_col"] == 1, "解码跨行生成位置")
ok(sourcemap.decode_mappings("", []) == [], "空 mappings 解码为空列表")

# 未按顺序添加的映射按生成位置排序
bo = sourcemap.SourceMap(file="o.js")
bo.add_mapping(2, 5, 10, 2, "x.js")
bo.add_mapping(1, 8, 3, 4, "x.js")
bo.add_mapping(1, 2, 2, 1, "x.js")
segs2 = sourcemap.decode_mappings(bo.encode(), bo.sources(), bo.names())
ok([s["gen_col"] for s in segs2] == [2, 8, 5], "生成列升序编码")
ok([s["gen_line"] for s in segs2] == [1, 1, 2], "生成行升序")

# 0-based 接口
b0 = sourcemap.SourceMap(source="z.js")
b0.add_mapping0(0, 0, 0, 0, "z.js")
ok(b0.encode() == "AAAA", "add_mapping0 0-based")
sg0 = sourcemap.decode_mappings(b0.encode(), ["z.js"], [])
ok(sg0[0]["gen_line"] == 1 and sg0[0]["gen_col"] == 1, "0-based 转 1-based 存储")

# 校验 1-based 与必填 source
err = ""
try:
    b0.add_mapping(0, 1, 1, 1, "z.js")
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "行列 <1 报 ValueError")
err = ""
try:
    sourcemap.SourceMap().add_mapping(1, 1, 1, 1, "")
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "source 为空报 ValueError")
err = ""
try:
    b0.add_mapping0(-1, 0, 0, 0, "z.js")
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "add_mapping0 负数报 ValueError")
err = ""
try:
    sourcemap.SourceMap().add_mapping(1, 1, 1, 1)
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "未指定 source 且无默认 source 报 ValueError")

# ---- 多 source / 关键字参数 / 内容 / sourceRoot / save ----
D = "/tmp/__xen_sourcemap_test__"
if os.path.exists(D):
    shutil.rmtree(D)
os.makedirs(D)

bm = sourcemap.Builder(file="bundle.js")
bm.add_mapping(gen_line=1, gen_col=1, src_line=2, src_col=3, source="one.x", name="alpha")
bm.add_mapping(gen_line=1, gen_col=5, src_line=4, src_col=1, source="two.x")
bm.add_mapping(gen_line=2, gen_col=1, src_line=6, src_col=2, source="one.x", name="beta")
bm.add_mapping(gen_line=2, gen_col=9, src_line=7, src_col=1, source="one.x", name="alpha")
ok(bm.sources() == ["one.x", "two.x"], "多 source 按首次出现")
ok(bm.names() == ["alpha", "beta"], "多 name 去重")
segs3 = sourcemap.decode_mappings(bm.encode(), bm.sources(), bm.names())
ok(len(segs3) == 4, "多 source 解码段数")
ok(segs3[1]["source"] == "two.x" and segs3[1]["src_line"] == 4, "跨文件映射解码")
ok(segs3[3]["name"] == "alpha", "name 索引增量跨行解码")
bm.set_source_content("one.x", "line1\nline2\n")
bm.set_source_content("three.x", "extra")
bm.set_file("bundle.js")
bm.set_source_root("/src")
jm = json.loads(bm.to_json(2))
ok(jm["file"] == "bundle.js" and jm["sourceRoot"] == "/src", "set_file/set_source_root")
ok(jm["sources"] == ["one.x", "two.x", "three.x"], "set_content 也登记 sources")
ok(jm["sourcesContent"][0] == "line1\nline2\n", "sourcesContent 对齐")
ok(jm["sourcesContent"][1] is None, "未提供内容的 source 为 null")
ok(jm["sourcesContent"][2] == "extra", "额外 source 内容保留")

saved = bm.save(D + "/bundle.js.map", 2)
ok(saved == D + "/bundle.js.map" and os.path.exists(saved), "save 写出文件")
with open(saved) as f:
    parsed = json.load(f)
ok(parsed["version"] == 3 and parsed["mappings"] == bm.encode(), "save 内容为合法 JSON")
ok(parsed["sourcesContent"][0] == "line1\nline2\n", "save 保留 sourcesContent")

# ---- 代码生成器模式：emit / emit_node / emit_line ----
bc = sourcemap.Builder(file="gen.js", source="HelloWorld.vue")
ok(bc.line() == 1 and bc.col() == 1, "初始生成位置 1:1")
bc.emit("const ")
ok(bc.line() == 1 and bc.col() == 7, "emit 推进列")
bc.emit_node("x", {"line": 3, "col": 5})
ok(bc.code() == "const x", "emit_node 追加代码")
ok(bc.col() == 8, "emit_node 后列推进")
bc.emit_line(" = 1;", {"line": 3, "col": 9})
ok(bc.code() == "const x = 1;\n", "emit_line 带换行")
ok(bc.line() == 2 and bc.col() == 1, "换行后回到 1 列")
bc.emit_node("// 中文", {"line": 8, "col": 1, "source": "other.vue"})
ok(bc.col() == 6, "中文按码点计列（/ / 空格 中 文 = 6 列）")
bc.newline()
bc.emit_line("last()")
ok(bc.line() == 4 and bc.col() == 1, "newline/emit_line 行号列号")
segs4 = sourcemap.decode_mappings(bc.encode(), bc.sources(), bc.names())
ok(len(segs4) == 3, "代码生成器产生 3 条映射")
ok(segs4[0]["gen_line"] == 1 and segs4[0]["gen_col"] == 7, "emit_node 映射位置为代码列")
ok(segs4[0]["src_line"] == 3 and segs4[0]["src_col"] == 5, "emit_node 源位置来自节点")
ok(segs4[0]["source"] == "HelloWorld.vue", "未给 source 时用 Builder 默认 source")
ok(segs4[1]["gen_line"] == 1 and segs4[1]["gen_col"] == 8, "emit_line 映射位置")
ok(segs4[2]["gen_line"] == 2 and segs4[2]["gen_col"] == 1, "emit_node 跨 source")
ok(segs4[2]["source"] == "other.vue", "节点自带 source 覆盖默认")
ok(bc.sources() == ["HelloWorld.vue", "other.vue"], "两个 source 均登记")

# mark 在当前生成位置打点（不追加代码）
bmk = sourcemap.Builder(file="m.js", source="m.x")
bmk.emit("abc")
bmk.mark({"line": 2, "col": 4})
bmk.emit("def")
smk = sourcemap.decode_mappings(bmk.encode(), bmk.sources(), [])
ok(len(smk) == 1 and smk[0]["gen_col"] == 4, "mark 记录当前位置")
ok(smk[0]["src_line"] == 2 and smk[0]["src_col"] == 4, "mark 源位置")

# ---- 与 4.1 通用节点 / 1.5 位置模型打通 ----
ident = peg.regex("[a-z]+")
num = peg.regex("[0-9]+")
ws = peg.regex("[ \\t]+")
call = peg.node("Call", {"callee": ident, "arg": peg.map(peg.seq(ws, num), lambda x: x[1])})
n = peg.parse(call, "foo 42", filename="HelloWorld.vue")
ok(n.line == 1 and n.col == 1 and n.end_col == 7, "通用节点行列")
ok(n.source == "HelloWorld.vue" and n.filename == "HelloWorld.vue", "通用节点 source/filename 为源文件名")
ok(n.byte_start == 0 and n.byte_end == 6, "通用节点字节偏移")
pos = sourcemap.position(n)
ok(pos["line"] == 1 and pos["col"] == 1 and pos["end_line"] == 1 and pos["end_col"] == 7, "position 行列")
ok(pos["source"] == "HelloWorld.vue", "position source")
ok(pos["start"] == 0 and pos["end"] == 6, "position 码点偏移")
ok(pos["byte_start"] == 0 and pos["byte_end"] == 6 and pos["kind"] == "Call", "position 字节与 kind")

# 中文节点：码点列与字节列并存
cn = peg.node("Note", {"k": peg.literal("注"), "v": peg.map(peg.seq(peg.literal(": "), num), lambda x: x[1])})
nc = peg.parse(cn, "注: 42", filename="中文.vue")
posc = sourcemap.position(nc)
ok(posc["col"] == 1 and posc["end_col"] == 6, "中文节点列按码点")
ok(posc["byte_end"] == 7, "中文节点字节偏移 7")
bp = sourcemap.SourceMap(file="cn.js")
bp.emit_node("/*注*/", nc)
sc = sourcemap.decode_mappings(bp.encode(), bp.sources(), [])
ok(len(sc) == 1 and sc[0]["source"] == "中文.vue", "中文文件名进入 sourcemap")
ok(sc[0]["src_line"] == 1 and sc[0]["src_col"] == 1, "通用节点可直接生成映射")
ok(bp.sources() == ["中文.vue"], "节点 source 自动登记")

# 普通 x 语法 AST 节点（无 filename，需默认 source 或显式 source）
tree = ast.parse("x = 1\n")
stmt = tree.body[0]
ok(stmt.line == 1 and stmt.col >= 1, "ast.parse 节点位置")
ba = sourcemap.SourceMap(file="app.js", source="app.x")
ba.add_node(2, 3, stmt)
ba.add_node(4, 1, stmt, source="override.x", name="assign")
sega = sourcemap.decode_mappings(ba.encode(), ba.sources(), ba.names())
ok(len(sega) == 2, "add_node 接受普通 AST 节点")
ok(sega[0]["src_line"] == stmt.line and sega[0]["src_col"] == stmt.col, "add_node 取节点行列")
ok(sega[0]["source"] == "app.x", "add_node 使用默认 source")
ok(sega[1]["source"] == "override.x" and sega[1]["name"] == "assign", "add_node 覆盖 source/name")

# add_node 的 loader 别名 / 缺位置属性报错
ok(sourcemap.Builder().map_node(1, 1, {"line": 1, "col": 1, "source": "x"}) is None,
   "map_node 别名可用")
err = ""
try:
    sourcemap.Builder().add_node(1, 1, {"source": "x"})
except TypeError:
    err = "TypeError"
ok(err == "TypeError", "节点缺少 line/col 抛 TypeError")
err = ""
try:
    sourcemap.Builder().add_node(1, 1, {"line": 1, "col": 1})
except ValueError:
    err = "ValueError"
ok(err == "ValueError", "节点和 Builder 都无 source 抛 ValueError")

# position 缺失位置报错
err = ""
try:
    sourcemap.position({"x": 1})
except TypeError:
    err = "TypeError"
ok(err == "TypeError", "position 缺位置抛 TypeError")

# emit_line 之后 line() 指向下一行；last_line() 与 gen_line=-1 取发射前行号
bl = sourcemap.Builder(source="line.x")
n1 = {"line": 7, "col": 3}
before = bl.line()
bl.emit_line("let x = 1;", n1)
ok(bl.line() == before + 1, "emit_line 后 line() 指向下一行")
ok(bl.last_line() == before and bl.last_col() == 1, "last_line/last_col 记发射前位置")
bl.add_node(-1, 1, n1)
segl = sourcemap.decode_mappings(bl.encode(), bl.sources(), bl.names())
ok(len(segl) == 2 and segl[0]["gen_line"] == before and segl[1]["gen_line"] == before,
   "add_node 用 -1 或发射前行号不偏一行")
ok(segl[0]["name"] is None and segl[1]["name"] is None, "无名字段 name 为 None 而非空串")

shutil.rmtree(D)
print("sourcemap: " + str(npass) + " assertions PASSED")
