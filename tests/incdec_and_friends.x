# 自增/自减 + re 命名组 + csv.read 列表 + Counter 下标自增 + chan for 迭代
# 与 tests/empty_symbol_rejected.x 一起覆盖本轮补齐的语言/标准库能力。

# ---- 1. ++ / --（前缀、后缀，变量 / 属性 / 下标）----
i = 1
assert i++ == 1 and i == 2
assert ++i == 3 and i == 3
assert i-- == 3 and i == 2
assert --i == 1 and i == 1

class Holder:
    def __init__(self, x): self.x = x
h = Holder(10)
assert h.x++ == 10 and h.x == 11
assert ++h.x == 12 and h.x == 12
assert h.x-- == 12 and h.x == 11
assert --h.x == 10 and h.x == 10

a = [1, 2, 3]
assert a[1]++ == 2 and a[1] == 3
assert --a[2] == 2 and a[2] == 2
assert ++a[0] == 2 and a[0] == 2

# 表达式中混合（C 语义：后缀旧值、前缀新值）
i = 5
j = i++ + ++i
assert j == 12 and i == 7
# 与二元 + 的空格歧义
assert 1 + +2 == 3
assert 5 - -3 == 8

# ---- 2. re 命名组 (?P<name>...) ----
import re
m = re.search(r"(?P<name>\w+)=(?P<val>\d+)", "ada=42")
assert m != None
assert m.group("name") == "ada" and m.group("val") == "42"
assert m.group(1) == "ada" and m.group(2) == "42"
assert m.groupdict() == {"name": "ada", "val": "42"}
assert m.start("val") == 4 and m.span("name") == (0, 3)
assert re.search(r"(?P<w>\w+) \1", "go go") != None
assert re.search(r"(?P<w>\w+) (?P=w)", "go go") != None
mc = re.compile(r"(?P<k>\w+):(?P<n>\d+)")
m2 = mc.search("x:9")
assert m2.group("k") == "x" and m2.groupdict()["n"] == "9"
assert re.findall(r"(?P<d>\d+)", "a1b22") == ["1", "22"]

# ---- 3. csv.read 支持列表 ----
import csv
rows = [["a", "b"], ["1", "2"]]
assert csv.read(rows) == rows
assert csv.read(["a,b", "1,2"]) == rows
assert csv.read(csv.write(rows)) == rows
assert csv.read("a,b\n1,2") == rows

# ---- 4. Counter 空构造 + 下标自增 ----
from collections import Counter
c = Counter()
c["a"] += 1
c["a"] += 1
c["b"] += 1
assert c["a"] == 2 and c["b"] == 1 and c["missing"] == 0
assert c.total() == 3
assert c.most_common(1) == [["a", 2]]

# ---- 5. chan 的 for 迭代 ----
ch = make(chan int, 8)
for k in range(1, 5):
    ch <- k
ch.close()
got = []
for x in ch:
    got.append(x)
assert got == [1, 2, 3, 4]
assert iter(ch) != None

print("incdec_and_friends: PASSED")
