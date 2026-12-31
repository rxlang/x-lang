# expansion_conflicts.x - 运行期兜底：编译期无法解析目标类型时，extend 冲突拒绝静默覆盖

# 1) 动态类的已有方法冲突（class 由 type() 构造，编译期看不到方法）
P = type("P", (object,), {"f": lambda self: 1})
p = P()
assert p.f() == 1

caught = False
try:
    extend P:
        def f(self):
            return 2
except Exception as e:
    caught = True
    assert "扩展方法冲突" in str(e)
    assert "不静默覆盖" in str(e)
assert caught
assert P().f() == 1

# 2) 同一动态类的重复注册（别名不同名，编译期按名字无法判同）
Q = type("Q", (object,), {})
R = Q
extend Q:
    def g(self):
        return 1
caught2 = False
try:
    extend R:
        def g(self):
            return 2
except Exception as e:
    caught2 = True
    assert "扩展方法冲突" in str(e)
    assert "不静默覆盖" in str(e)
assert caught2
assert Q().g() == 1

print("EXPANSION CONFLICTS PASSED")
