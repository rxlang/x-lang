# spi_mod2.x - spi_loader.x 的第二个实现模块（测试多模块扫描）
import spi_mod

class NetStore:
    def __init__(self):
        self.items = []
    def put(self, k, v):
        self.items.append((k, v))
    def size(self):
        return len(self.items)
