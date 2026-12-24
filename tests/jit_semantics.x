# jit_semantics.x - JIT 与解释器语义一致性测试
#
# 本文件覆盖 SLJIT 后端最容易与解释器产生分歧的点。它在 JIT 开启与
# `--no-jit` 两种模式下必须输出完全一致（Makefile 的 test 目标会做 diff）。
#
# 每条断言都对应 docs/Achieve/JIT-AUDIT.md 里的一个缺陷编号。

# ---------- [11] 布尔常量的 tag ----------
# 解释器的 equalValue 在 tag 不同时直接判不等，因此 True != 1。
# 若 JIT 把布尔常量压成 TAG_INT，这里就会失败。
assert True == True
assert not (True == 1)
assert not (False == 0)
assert True is True
assert str(True) == "True"
assert str(False) == "False"
# 真值语义：布尔参与条件判断
assert (True and 1) == 1
assert (False or 2) == 2

# ---------- [1][2] 整数比较必须有符号 ----------
# SLJIT_LESS/GREATER 是无符号比较，-5 会被当成 2^64-5。
assert -5 < 0
assert 0 > -5
assert -5 <= -5
assert -5 >= -5
assert not (-5 > 0)
assert not (0 < -5)
assert -9223372036854775807 < 0
assert 0 > -9223372036854775807
# 负数相等/不等
assert (-7 == -7)
assert (-7 != 7)

# ---------- [2] 大小比较走 double（与解释器一致）----------
# 解释器把两个 int 都转成 double 再比较，因此 2^53 与 2^53+1 相等。
assert not (9007199254740992 < 9007199254740993)
assert not (9007199254740993 > 9007199254740992)
assert 9007199254740992 < 9007199254740994

# ---------- [3] 浮点比较的 IEEE 语义 ----------
assert 1.5 < 2.5
assert 2.5 > 1.5
assert 1.5 <= 1.5
assert 1.5 >= 1.5
assert 1.5 == 1.5
assert 1.5 != 2.5
nan = float("nan")
assert not (nan == nan)
assert nan != nan
assert not (nan < 1.0)
assert not (nan > 1.0)
assert not (nan <= 1.0)
assert not (nan >= 1.0)
# 混合 int/float 的大小比较（解释器同样转 double）
assert 1 < 1.5
assert 2 > 1.5
# equalValue 对跨类型 int/float 走 double 数值比较 → 相等
assert 1 == 1.0
assert not (1 != 1.0)
assert 1 != 1.5

# ---------- [10] DIV 除零 / [4] 位移量范围 ----------
# 错误路径（除零、非法位移量、非数值一元运算）会终止进程，
# 无法在本文件内断言，统一由 tests/jit_errors.sh 覆盖：
# 该脚本在 JIT 与 --no-jit 两种模式下逐条运行错误用例，
# 要求「退出码 + stderr 文本」完全一致。

# 正常路径仍需验证
assert (1 << 4) == 16
assert (16 >> 2) == 4
assert (1 << 62) > 0
assert (1 / 2) == 0.5
assert (1.0 / 2.0) == 0.5
assert (4 / 2) == 2.0

# ---------- 取模 / 整除的 Python 语义（历史 bug）----------
assert (7 % 3) == 1
assert (-7 % 3) == 2
assert (7 % -3) == -2
assert (-7 % -3) == -1
assert (7 // 3) == 2
assert (-7 // 3) == -3
assert (7 // -3) == -3
assert (-7 // -3) == 2

# ---------- [7] 一元负号（历史 bug：读错 tag 偏移）----------
assert (-5) == 0 - 5
assert (-(-5)) == 5
assert (-1.5) == 0 - 1.5
assert (-0.0) == 0.0

# ---------- [12] 一元正号 ----------
assert (+5) == 5
assert (+1.5) == 1.5

# ---------- 一元 not ----------
assert not 0
assert not 0.0
assert not None
assert not ""
assert not []
assert (not 5) == false
assert (not 5.5) == false
assert (not nan) == true

# ---------- None 常量（历史 bug：被编译成整数 0）----------
def maybe_none(x):
    if x > 0:
        return x
    return None
assert maybe_none(1) == 1
assert maybe_none(-1) is None
assert maybe_none(0) is None
assert str(None) == "None"
assert (None == None)
assert not (None == 0)
assert not (None == false)

# ---------- [5][6][8][9] 助手路径与引用计数 ----------
# 这些调用会走 lax_jit_binary / lax_jit_compare，若参数寄存器被覆盖
# 或 pop 后写了野指针，会崩溃或产生垃圾值。
def chain_add(a, b, c, d):
    return a + b + c + d
assert chain_add(1, 2, 3, 4) == 10
def chain_mixed(a, b):
    return a + b
assert chain_mixed("x", "y") == "xy"
assert chain_mixed([1], [2]) == [1, 2]
assert chain_mixed(1.5, 2) == 3.5
assert chain_mixed(2, 1.5) == 3.5

# 对象在 pop / dup / 比较中必须正确释放（否则崩溃或 use-after-free）
def strings():
    s = "hello " + "world"
    t = s
    u = [s, t]
    return u
assert strings() == ["hello world", "hello world"]
def cmp_strings():
    return "abc" < "abd"
assert cmp_strings()
def eq_strings():
    return "abc" == "abc"
assert eq_strings()
def in_list():
    return 2 in [1, 2, 3]
assert in_list()

# 循环内反复产生/释放对象（压力测试引用计数）
def loop_strings(n):
    total = 0
    i = 0
    while i < n:
        s = "abc" + "def"
        if s == "abcdef":
            total = total + 1
        i = i + 1
    return total
assert loop_strings(2000) == 2000

# dup：对象栈槽被复制时必须 incref
def dup_test():
    a = [1, 2, 3]
    b = a
    c = b
    return c[0] + a[1] + b[2]
assert dup_test() == 6

# ---------- 返回值所有权 ----------
def ret_obj():
    return "payload"
assert ret_obj() == "payload"
def ret_none():
    return
assert ret_none() is None

# ---------- 幂运算 ----------
assert (2 ** 10) == 1024
assert (2 ** 0) == 1
assert ((-2) ** 3) == -8
assert (2.0 ** 0.5) > 1.4
assert (2 ** 62) > 0

# ---------- 位运算 ----------
assert (12 & 10) == 8
assert (12 | 10) == 14
assert (12 ^ 10) == 6
assert (~5) == -6


# ---------- IC 兄弟分支静态栈深回归（内建全局 IC 与双形态方法 IC） ----------
# 全局内建名（不在模块字典中）首次 miss 后命中内建回退快路径，不得因兄弟分支
# 先前编译期的 pushSlot 而把被调函数写到错误的值栈槽。
def ic_global_builtin(n):
    total = 0
    i = 0
    while i < n:
        total = total + len("abcd") + ord("A")
        i = i + 1
    return total
assert ic_global_builtin(50) == 69 * 50
assert ic_global_builtin(50) == 69 * 50

def ic_global_print(tag):
    print("== " + tag + " ==")
ic_global_print("ic-a")
ic_global_print("ic-b")
ic_global_print("ic-c")

# 同一函数内同时存在容器方法分支与实例原生属性方法分支，触发 loadMethodIC
# 两条分支的栈深布局交替，验证静态栈深跟踪下两次分支均访问正确栈槽。
class IcCtx:
    def __init__(self):
        self.base = 10
    def emit(self, v):
        return self.base + v

def ic_method_mix(ctx, xs, useInst, n):
    acc = 0
    i = 0
    while i < n:
        if useInst:
            acc = acc + ctx.emit(i % 3)
        else:
            xs.append(i)
            acc = acc + len(xs)
        i = i + 1
    return acc

ctx_ic = IcCtx()
xs_ic = []
r_ic1 = ic_method_mix(ctx_ic, xs_ic, True, 30)
r_ic2 = ic_method_mix(ctx_ic, xs_ic, False, 30)
r_ic3 = ic_method_mix(ctx_ic, xs_ic, True, 30)
assert r_ic1 == 30 * 10 + (0 + 1 + 2) * 10
assert r_ic2 > 0 and len(xs_ic) == 30
assert r_ic3 == r_ic1

print("JIT SEMANTICS PASSED")
