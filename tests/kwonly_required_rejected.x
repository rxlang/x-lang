# kwonly_required_rejected.x - 实现限制：必填仅关键字参数暂不支持
# 见 docs/FEATURES.md「函数与作用域」：* 之后的形参必须带默认值。
# 需必填语义时可写 def g(a, *, k=None) 并在函数体内检查。
def g(a, *, k):
    return a + k
