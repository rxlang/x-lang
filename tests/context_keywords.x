# context_keywords.x - macro/extend 是语句起始的上下文关键字，不是保留字
# 普通标识符位置（变量、参数、类字段、方法名、属性键、字符串键）都可继续使用。

macro = 5
extend = "e"
def foo(macro, extend=2):
    return macro + extend
assert foo(1) == 3
assert macro == 5 and extend == "e"

class C:
    macro = 1
    def extend(self):
        return self.macro

c = C()
assert c.extend() == 1
assert c.macro == 1
# 属性访问 / 字符串键 / 字典键不受影响
d = {"macro": 1, "extend": 2}
assert d["macro"] == 1 and d["extend"] == 2
assert getattr(c, "macro") == 1
assert hasattr(c, "extend")

# 函数名 / 参数名可用；语句起始的调用表达式不被误判为宏/扩展块
def macro_fn(macro=1):
    return macro
assert macro_fn() == 1
def extend_fn(extend):
    return extend
assert extend_fn(7) == 7
def stmt_calls():
    macro = lambda x: x + 1
    extend = lambda x: x * 2
    macro(1)
    extend(2)
    return macro(2) + extend(3)
assert stmt_calls() == 9

# 标签仍可用
extend:
    for i in range(3):
        break extend
macro:
    for j in range(3):
        break macro

# 语句起始的宏定义 / 扩展块仍按原语法生效
acc = 0
macro inc(v):
    v = v + 1
inc(acc)
assert acc == 1

extend int:
    def tripled(self):
        return self * 3
assert (2).tripled() == 6

print("CONTEXT KEYWORDS PASSED")
