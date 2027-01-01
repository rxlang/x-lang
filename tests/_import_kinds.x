# _import_kinds.x - import_decl.x 的辅助模块：覆盖各类声明（class/enum/interface/concept/func/const/typealias）

class Widget:
    def __init__(self, n):
        self.n = n

    def size(self):
        return self.n

enum Color:
    RED = 1
    BLUE = 2

interface Greeter:
    def greet(self, name):
        pass

class GreeterImpl implements Greeter:
    def greet(self, name):
        return "hi " + name

concept Showable:
    def show(self):
        pass

type Meters = int

VALUE = 42
TAG = "kinds"

def double_name(n):
    return n * 2

def hidden():
    return 1

_ONLY = "private"
