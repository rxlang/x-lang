# typeclasses.x - Functor/Applicative/Monad 类型类协议（implements + fmap/ap/bind/pure 组合子）
# Functor / Applicative / Monad 类型类
class Box implements Functor, Applicative, Monad:
    def __init__(self, v):
        self.v = v
    def map(self, f):
        return Box(f(self.v))
    def ap(self, other):
        # Box<函数> 应用到 Box<值>
        return Box(self.v(other.v))
    def bind(self, f):
        return f(self.v)
    def __repr__(self):
        return "Box(" + str(self.v) + ")"

class Half implements Functor, Applicative, Monad:
    pass

b = Box(21)
assert isinstance(b, Monad)
r = fmap(lambda x: x * 2, b)
assert isinstance(r, Box) and r.v == 42, str(r)
r = b.map(lambda x: x + 1)
assert r.v == 22
bf = Box(lambda x: x + 1)
r = ap(bf, Box(1))
assert r.v == 2, str(r)
r = bind(Box(5), lambda x: Box(x * 3))
assert r.v == 15, str(r)
r = pure(Box, 7)
assert isinstance(r, Box) and r.v == 7, str(r)
# 链式：Monad 定律风味（bind 返回链）
r = bind(Box(1), lambda x: Box(x + 1))
r = bind(r, lambda x: Box(x * 10))
assert r.v == 20, str(r)
print("TYPECLASS PASSED")
