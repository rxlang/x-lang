# properties.x - Swift 属性与下标：get/set 计算属性、willSet/didSet 观察器、subscript、属性包装器
# 计算属性
class Rect:
    def __init__(self, w, h):
        self.w = w
        self.h = h
    area:
        get:
            return self.w * self.h
    name:
        get:
            return "Rect"
        set(v):
            self.label = v

r = Rect(3, 4)
assert r.area == 12, str(r.area)
assert r.name == "Rect"
r.name = "R2"
assert r.label == "R2"

# 存储属性 + willSet/didSet
class Account:
    def __init__(self):
        self.log = []
    balance = 0:
        willSet(nv):
            self.log.append("will:" + str(nv))
        didSet(old):
            self.log.append("did:" + str(old))

a = Account()
assert a.balance == 0
a.balance = 100
assert a.balance == 100
assert a.log == ["will:100", "did:0"], str(a.log)
a.balance = 50
assert a.log == ["will:100", "did:0", "will:50", "did:100"], str(a.log)

# 下标
class Bag:
    def __init__(self):
        self.data = {}
    def __init2(self):
        pass
    subscript(k):
        get:
            return self.data.get(k, None)
        set(v):
            self.data[k] = v

b = Bag()
b["x"] = 1
assert b["x"] == 1
assert b["missing"] == None

# 只读下标（直接块）
class Vec:
    def __init__(self):
        self.items = [10, 20, 30]
    subscript(i):
        return self.items[i]

v = Vec()
assert v[1] == 20

# 属性包装器
class Upper:
    def __init__(self, wrappedValue=""):
        self.stored = wrappedValue
    wrappedValue:
        get:
            return self.stored
        set(val):
            self.stored = val.upper()

class Config:
    @Upper()
    title = "hello"

c = Config()
assert c.title == "hello", str(c.title)
c.title = "world"
assert c.title == "WORLD", str(c.title)
print("PROPERTIES PASSED")
