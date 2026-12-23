# 动态代理专项基准：子类代理拦截 + proceed 派发
import proxy
class Calc:
    def __init__(self, base):
        self.base = base
    def add(self, a, b):
        return a + b + self.base
calc = Calc(1)
def h(pr, m, args, proceed):
    return proceed() + 1
p = proxy.create(calc, h)

def work(n):
    s = 0
    i = 0
    while i < n:
        s += p.add(1, 2)
        i += 1
    return s
print(work(150000))
