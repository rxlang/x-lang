# bytearray.x - bytearray / bytes（字节数组）
#
# 覆盖：构造（长度 / 字符串 / 可迭代 / 拷贝）、下标读写、负下标、切片读、
# 切片赋值、追加/扩展/插入/弹出/清空/反转、count/index/find/hex/decode/copy、
# 迭代与 in、+ 与 *、相等与哈希、bytes 不可变、类型与 isinstance、错误分支。
#
# 无异常时打印 "BYTEARRAY PASSED"。

passed = 0

def ok(cond, label):
    global passed
    assert cond, label
    passed += 1

def section(t):
    print("== " + t + " ==")

# ---------------------------------------------------------------- 构造
section("构造")

a = bytearray(5)
ok(len(a) == 5, "bytearray(n) 长度为 n")
ok(a[0] == 0 and a[4] == 0, "bytearray(n) 全零")
ok(len(bytearray()) == 0, "bytearray() 为空")

ok(list(bytearray("abc")) == [97, 98, 99], "bytearray(str) 按字节展开")
ok(list(bytearray([1, 2, 3])) == [1, 2, 3], "bytearray(list of int)")
ok(list(bytearray((7, 8))) == [7, 8], "bytearray(tuple)")
ok(list(bytearray(range(3))) == [0, 1, 2], "bytearray(range)")
ok(list(bytearray(bytearray([9]))) == [9], "bytearray(bytearray) 拷贝")

b = bytes(3)
ok(len(b) == 3 and b[0] == 0, "bytes(n)")
ok(list(bytes("hi")) == [104, 105], "bytes(str)")
ok(type(b) == bytes, "type(bytes) 是 bytes")
ok(type(bytearray(1)) == bytearray, "type(bytearray) 是 bytearray")
ok(isinstance(b, bytes) and not isinstance(b, bytearray), "bytes 不是 bytearray")
ok(isinstance(bytearray(1), bytearray) and not isinstance(bytearray(1), bytes),
   "bytearray 不是 bytes")
ok(isinstance(bytearray(1), (int, bytearray)), "isinstance 元组形式")

# ---------------------------------------------------------------- 下标与切片
section("下标与切片")

m = bytearray(4)
m[0] = 10
m[1] = 200
m[3] = 255
ok(list(m) == [10, 200, 0, 255], "下标赋值")
ok(m[0] == 10 and m[-1] == 255, "负下标读取")
ok(list(m[1:3]) == [200, 0], "切片读取")
ok(list(m[::-1]) == [255, 0, 200, 10], "反向切片")
ok(list(m[1:1]) == [], "空切片")
ok(type(m[0:1]) == bytearray, "切片结果是 bytearray")

m[0] = 1 + 2
ok(m[0] == 3, "右值为表达式")
x = 1
x += 0
m[1] = x * 5
ok(m[1] == 5, "右值为变量")

s = bytearray([1, 2, 3, 4])
s[1:3] = bytearray([9, 9, 9])
ok(list(s) == [1, 9, 9, 9, 4], "切片赋值可改变长度")
s[0:2] = []
ok(list(s) == [9, 9, 4], "切片赋空可删除")

# ---------------------------------------------------------------- 方法
section("方法")

v = bytearray()
v.append(1)
v.append(2)
v.extend([3, 4])
v.extend(bytearray([5]))
v.extend("ab")
ok(list(v) == [1, 2, 3, 4, 5, 97, 98], "append / extend")

v.insert(0, 0)
ok(v[0] == 0 and len(v) == 8, "insert 头部")
v.insert(-1, 7)
ok(v[-2] == 7, "insert 负下标")

last = v.pop()
ok(last == 98 and len(v) == 8, "pop 末尾")
first = v.pop(0)
ok(first == 0 and len(v) == 7, "pop 指定下标")

w = bytearray([1, 2, 1, 1])
ok(w.count(1) == 3, "count")
ok(w.index(2) == 1, "index")
ok(w.find(1) == 0 and w.find(2) == 1, "find")

r = bytearray([1, 2, 3])
r.reverse()
ok(list(r) == [3, 2, 1], "reverse")

r.clear()
ok(len(r) == 0, "clear")

ok(bytearray("hello").hex() == "68656c6c6f", "hex")
ok(bytearray("hello").decode() == "hello", "decode")
ok(bytearray("hello").startswith("he"), "startswith")
ok(bytearray("hello").endswith(bytearray("lo")), "endswith")
cp = bytearray([1, 2]).copy()
cp[0] = 9
ok(list(bytearray([1, 2])) == [1, 2] and cp[0] == 9, "copy 是深拷贝")
ok(bytearray([3, 1]).to_list() == [3, 1], "to_list")

# ---------------------------------------------------------------- 迭代与运算
section("迭代与运算")

total = 0
for byte in bytearray([1, 2, 3]):
    total += byte
ok(total == 6, "for 迭代得到整数")

ok(sum(bytearray([1, 2, 3])) == 6, "sum")
ok(max(bytearray([1, 5, 3])) == 5, "max")
ok(list(reversed(bytearray([1, 2]))) == [2, 1], "reversed")
ok(list(bytearray([1, 2])) == [1, 2], "list()")

ok(1 in bytearray([1, 2]), "in 整数")
ok(not (9 in bytearray([1, 2])), "not in")
ok(bytearray("bc") in bytearray("abcd"), "bytes 子串 in")
ok(list(bytearray([1]) + bytearray([2])) == [1, 2], "+")
ok(list(bytearray([1, 2]) * 2) == [1, 2, 1, 2], "*")
ok(len(bytearray([1]) * 0) == 0, "* 0")

ok(bytearray([1, 2]) == bytearray([1, 2]), "相等")
ok(bytearray([1]) == bytes([1]), "bytes 与 bytearray 内容相等即相等")
ok(bytearray([1]) != bytearray([2]), "不等")
ok(bool(bytearray(1)) and not bool(bytearray()), "真值")
d = {bytes([1, 2]): "hit"}
ok(d[bytes([1, 2])] == "hit", "可作为 dict 键")

# ---------------------------------------------------------------- 不可变
section("bytes 不可变")

fz = bytes([1, 2, 3])
try:
    fz[0] = 9
    ok(False, "bytes 元素赋值应抛 TypeError")
except TypeError:
    ok(True, "bytes 元素赋值抛 TypeError")
try:
    fz.append(4)
    ok(False, "bytes.append 应抛 TypeError")
except TypeError:
    ok(True, "bytes.append 抛 TypeError")

# ---------------------------------------------------------------- 错误分支
section("错误分支")

try:
    bytearray(-1)
    ok(False, "负长度应抛 ValueError")
except ValueError:
    ok(True, "负长度抛 ValueError")

try:
    bytearray([300])
    ok(False, "超出 0..255 应抛 ValueError")
except ValueError:
    ok(True, "超出 0..255 抛 ValueError")

try:
    bytearray(2)[5]
    ok(False, "越界下标应抛 IndexError")
except IndexError:
    ok(True, "越界下标抛 IndexError")

try:
    bytearray(2)[0] = 300
    ok(False, "赋值超出范围应抛 ValueError")
except ValueError:
    ok(True, "赋值超出范围抛 ValueError")

# 二进制文件读写 + str.decode/encode + hashlib 对 bytearray 的原始字节语义
import hashlib

tmp = "/tmp/xlang_bytearray_io.bin"
text = "hello 世界"
with open(tmp, "wb") as f:
    f.write(text.encode())
with open(tmp, "rb") as f:
    raw = f.read()
ok(type(raw) == bytearray, "二进制 read() 返回 bytearray")
ok(raw.decode() == text, "bytearray.decode() 还原 UTF-8")
ok(text.decode() == text and text.decode("utf-8") == text, "str.decode() 幂等")
ok(text.encode().hex() == bytearray(text).hex(), "str.encode() 与 bytearray(str) 一致")
ok(hashlib.sha256(raw).hexdigest() == hashlib.sha256(text).hexdigest(),
   "hashlib 对 bytearray 取原始字节")
with open(tmp, "r") as f:
    ok(f.read() == text, "文本 read() 仍返回 str")

print("BYTEARRAY PASSED (" + str(passed) + " 项)")
