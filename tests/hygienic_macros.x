# 编译期 AST→AST 卫生宏（FEATURES §12.2）
# 复用 AST 反射 / cloneAST / gensym 风格重命名；宏体绑定与调用点隔离。

# ---- 1. 语句宏 + 卫生性（调用点也有 tmp，不能冲突）----
macro swap(a, b):
    tmp = a
    a = b
    b = tmp

x = 1
y = 2
tmp = 99
swap(x, y)
assert x == 2 and y == 1
assert tmp == 99          # 调用点的 tmp 未被宏体污染

# 同一宏多次展开：每次的 gensym 名字都不同
swap(x, y)
assert x == 1 and y == 2
assert tmp == 99

# ---- 2. 表达式宏（宏体为单条 Return）----
macro twice(v):
    return v + v

assert twice(21) == 42
assert twice(twice(3)) == 12

# ---- 3. 形参替换为调用点 AST（含表达式与调用点局部名）----
macro set_to(obj, expr):
    obj = expr

def compute():
    local = 7
    val = 0
    set_to(val, local + 3)
    return val
assert compute() == 10

# ---- 4. 宏在函数体 / if / for 中展开，参与正常作用域分析 ----
macro accumulate(total, item):
    total = total + item

def sum_n(n):
    s = 0
    for i in range(n):
        accumulate(s, i)
    return s
assert sum_n(5) == 10

def choose(flag):
    r = 0
    if flag:
        accumulate(r, 100)
    else:
        accumulate(r, 1)
    return r
assert choose(True) == 100 and choose(False) == 1

# ---- 5. 宏可调用其它宏（非自身），深度受控 ----
macro inc(v):
    v = v + 1

macro inc2(v):
    inc(v)
    inc(v)

n = 0
inc2(n)
assert n == 2

# ---- 6. 宏不生成运行时绑定 ----
assert "swap" not in dir()
assert "twice" not in dir()

print("PASSED hygienic_macros")
