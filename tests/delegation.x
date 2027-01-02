# delegation.x - Kotlin/Ruby/Dart 风格 by 委托与接收者调用（UFCS）
# by 委托（Kotlin/Ruby/Dart 风格）
interface Speakable:
    def speak(self, name):
        pass

class Speaker implements Speakable:
    def __init__(self, tag):
        self.tag = tag
    def speak(self, name):
        return self.tag + ": hi " + name

class Manager(Speakable) by self.sp:
    def __init__(self, sp):
        self.sp = sp

m = Manager(Speaker("A"))
assert m.speak("bob") == "A: hi bob", m.speak("bob")
assert isinstance(m, Speakable)

# 委托对象的属性 getter 也生效
class Counter:
    def __init__(self):
        self.n = 0
    count:
        get:
            self.n += 1
            return self.n

class Proxy(Counter) by self.c:
    def __init__(self):
        self.c = Counter()

p = Proxy()
assert p.count == 1 and p.count == 2, str(p.count)

# 混合：本类方法优先（覆盖）
class Loud(Speakable) by self.sp:
    def __init__(self, sp):
        self.sp = sp
    def speak(self, name):
        return "LOUD " + name

l = Loud(Speaker("B"))
assert l.speak("eve") == "LOUD eve"

# 委托字段尚未初始化时读取缺失属性（观察器惰性初始化）不得自引用递归
class Obs:
    def __init__(self):
        self.log = []
    n = 0:
        didSet(old):
            self.log.append(str(old) + "->" + str(self.n))

class ObsProxy(Obs) by self.helper:
    def __init__(self):
        Obs.__init__(self)
        self.helper = Speaker("H")

op = ObsProxy()
op.n = 1
assert op.n == 1 and op.log == ["0->1"], str(op.log)
assert op.speak("x") == "H: hi x", op.speak("x")

# 接收者调用（UFCS：顶层函数按 obj.f(x) 调用，obj 作首参）
def shout(s, n):
    return s.upper() + "!" * n
assert "hi".shout(3) == "HI!!!", "hi".shout(3)
print("BY PASSED")
