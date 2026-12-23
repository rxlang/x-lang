# cordis 专项基准：事件派发 + 服务查询
import cordis
ctx = cordis.Context()
def h1(v):
    return v + 1
def h2(v):
    return v + 2
ctx.on("ev", h1)
ctx.on("ev", h2)

def work(n):
    s = 0
    i = 0
    while i < n:
        ctx.emit("ev", i)
        s += ctx.get("missing", i)
        i += 1
    return s
print(work(200000))
