# 正则 flags（跨行 DOTALL / IGNORECASE / MULTILINE）、{{ }} 与转义回归测试
import re

# ---------- 1. 常规匹配与转义 ----------
assert re.findall(r"\d+", "a12b34") == ["12", "34"]
m = re.search(r"(\d+)-(\d+)", "x 10-20 y")
assert m and m.group(1) == "10" and m.group(2) == "20" and m.groups() == ["10", "20"]
assert re.match(r"ab", "abc") and not re.match(r"bc", "abc")
assert re.fullmatch(r"abc", "abc") and not re.fullmatch(r"ab", "abc")
assert re.search(r"\.", "a.b") and not re.search(r"\.", "axb")
assert re.findall(r"\\", "a\\b") == ["\\"]
assert re.search(r"\n", "a\nb")
assert re.search(r"\d+\s+\w+", "12 abc")
assert re.sub(r"(\w+)-(\w+)", r"\2-\1", "foo-bar") == "bar-foo"
assert re.sub(r"(\w+)", "$1!", "ab") == "ab!"

# ---------- 2. 认 {{ }} 与量词互不干扰 ----------
s_tpl = "Hello {{name}}, welcome to {{place}}!"
assert re.findall(r"\{\{(\w+)\}\}", s_tpl) == ["name", "place"]
assert re.findall(r"\{\{|\}\}", s_tpl) == ["{{", "}}", "{{", "}}"]
assert re.search(r"a{2,3}", "aaaa").group() == "aaa"
# UTF-8
assert re.search("你好", "说你好呀").group() == "你好"
assert re.sub("你好", "Hi", "你好世界") == "Hi世界"

# ---------- 3. DOTALL：'.' 跨行 ----------
assert not re.compile(r"a.b").search("a\nb")
assert re.compile(r"a.b", re.DOTALL).search("a\nb")
assert re.search(r"a.b", "a\nb", re.DOTALL)
assert re.search(r"a.b", "a\nb", flags=re.DOTALL)
assert re.findall(r"a.+b", "a\nx\nb", re.DOTALL) == ["a\nx\nb"]
# 字符类与转义点不受 DOTALL 影响
assert re.findall(r"[.]+", "a.b..") == [".", ".."]
assert re.search(r"a\.b", "a\nb", re.DOTALL) is None

# ---------- 4. IGNORECASE ----------
assert re.search(r"hello", "HELLO", re.IGNORECASE)
assert re.compile("hello", re.IGNORECASE).fullmatch("HeLLo")
assert re.sub(r"foo", "X", "FoO foo", re.IGNORECASE) == "X X"

# ---------- 5. MULTILINE：^ / $ 逐行 ----------
s = "line1\nline2\nline3"
assert re.findall(r"^line\d", s) == ["line1"]   # 默认仅锚定串首
assert re.findall(r"^line\d", s, re.MULTILINE) == ["line1", "line2", "line3"]
assert re.findall(r"line\d$", s, re.MULTILINE) == ["line1", "line2", "line3"]
assert re.compile(r"^line\d", re.MULTILINE).findall(s) == ["line1", "line2", "line3"]
# finditer 的绝对偏移与组
ms = re.finditer(r"^line(\d)", s, re.MULTILINE)
assert [m.group(1) for m in ms] == ["1", "2", "3"]
assert [m.start() for m in re.finditer(r"^line(\d)", s, re.MULTILINE)] == [0, 6, 12]
assert [m.end() for m in re.finditer(r"^line(\d)", s, re.MULTILINE)] == [5, 11, 17]
assert re.sub(r"^line", "L", s, re.MULTILINE) == "L1\nL2\nL3"
assert re.split(r"^line\d", s, re.MULTILINE) == ["", "\n", "\n", ""]
# 组合 flags
assert re.findall(r"^L.*\d", "L1\nl2\nL3", re.MULTILINE | re.IGNORECASE | re.DOTALL) == ["L1", "l2", "L3"]
# Pattern 对象方法与模块对齐
p = re.compile(r"ab", re.IGNORECASE)
assert p.fullmatch("AB") and p.search("xABy").group() == "AB"
assert p.findall("ab AB") == ["ab", "AB"]

print("regex_flags PASSED")
