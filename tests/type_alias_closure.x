# type_alias_closure.x - 类型别名编译期展开 + nonlocal 跨类作用域 cell 链
#
# 覆盖两项修复：
#   1. `type X = T` 除运行时名外，在编译期把类型注解/断言中的 X 展开为 T
#      （链式别名、联合别名、前向引用、注解、循环别名保护）
#   2. 方法与类体词法父跳过类作用域后，闭包 cell 仍沿物理父链透传
#      （nonlocal 跨类、类体内嵌函数读外层、多层函数/类嵌套、同名属性不冲突）
#
# 全部为确定性断言；无异常时打印 "TYPE_ALIAS_CLOSURE PASSED"。

# ---------------------------------------------------------------- 1. 类型别名编译期展开
type MyInt = int
assert (42 satisfies MyInt) == 42
assert (3.7 as MyInt) == 3
assert (7 instanceof MyInt)
assert MyInt(7) == 7
assert isinstance(5, MyInt)
satFailed = False
try:
    _ = 3.7 satisfies MyInt
except TypeError:
    satFailed = True
assert satFailed

# 链式别名
type Int2 = MyInt
assert (9 satisfies Int2) == 9
assert (8 instanceof Int2)

# 联合别名
type Num = int | float
assert (3.7 satisfies Num) == 3.7
assert (7 satisfies Num) == 7
assert ("x" instanceof Num) == False

# 前向引用别名（预收集保证全模块可见）
assert (13 satisfies LaterInt) == 13
type LaterInt = int

# 注解中的别名同样展开
def f(x: MyInt) -> Num:
    return x + 1
assert f(2) == 3

# 循环别名不得无限递归（编译期 seen 保护 + 复杂类型退化为字符串描述）
type LoopA = LoopB | int
type LoopB = LoopA | float
assert (3 satisfies LoopA) == 3

# ---------------------------------------------------------------- 2. nonlocal 跨类作用域
def outer():
    v = 10
    class Inner:
        def bump(self):
            nonlocal v
            v = v + 1
            return v
    return Inner()
i = outer()
assert i.bump() == 11
assert i.bump() == 12

# 无 nonlocal 声明，类体内嵌函数直接读外层变量
def outer2():
    v = 42
    class Inner:
        def show(self):
            return v
    return Inner()
assert outer2().show() == 42

# 多层函数 + 类
def outer3():
    v = 100
    def mid():
        class Inner:
            def bump(self):
                nonlocal v
                v += 5
                return v
        return Inner()
    return mid()
j = outer3()
assert j.bump() == 105
assert j.bump() == 110

# 多层类嵌套
def outer4():
    v = 1
    class A:
        class B:
            def bump(self):
                nonlocal v
                v *= 3
                return v
    return A.B()
k = outer4()
assert k.bump() == 3
assert k.bump() == 9

# 类属性与外层同名不冲突
def outer5():
    v = 7
    class Inner:
        v = 99
        def getv(self):
            nonlocal v
            return v
    return Inner()
assert outer5().getv() == 7

print("TYPE_ALIAS_CLOSURE PASSED")
