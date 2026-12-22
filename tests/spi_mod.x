# spi_mod.x - spi_loader.x / cordis.x 的服务发现辅助模块
# 提供一个 concept、一个 interface 与若干实现，供 util.ServiceLoader 枚举。
concept Storage:
    def put(self, k, v) -> None: pass
    def size(self) -> int: pass

interface Named:
    def label(self) -> str: pass

class MemStore:
    def __init__(self):
        self.items = {}
    def put(self, k, v):
        self.items[k] = v
    def size(self):
        return len(self.items)

class DiskStore:
    def __init__(self):
        self.items = []
    def put(self, k, v):
        self.items.append((k, v))
    def size(self):
        return len(self.items)

# 模块级实例：满足 concept，应被直接登记而非实例化
SHARED = MemStore()

class NamedImpl(Named):
    def label(self):
        return "named-impl"

class Unrelated:
    def hello(self):
        return "hi"

_private_store = MemStore()
