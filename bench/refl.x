# 反射专项基准：isinstance / type / hasattr / getattr / dir
class P:
    def __init__(self, x, y):
        self.x = x
        self.y = y

def work(n):
    p = P(1, 2)
    s = 0
    i = 0
    while i < n:
        if isinstance(p, P):
            s += 1
        t = type(p)
        if t == P:
            s += 1
        if hasattr(p, "x"):
            s += getattr(p, "x")
        s += len(dir(p))
        i += 1
    return s
print(work(100000))
