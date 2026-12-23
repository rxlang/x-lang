# buildgraph 专项基准：图构建 + 拓扑排序
import buildgraph

def work(n):
    acc = 0
    i = 0
    while i < n:
        g = buildgraph.Graph("demo")
        j = 0
        while j < 40:
            if j == 0:
                g.add("n0", inputs=["a"], outputs=["o0"])
            else:
                g.add("n" + str(j), inputs=["a"], outputs=["o" + str(j)], deps=["n" + str(j - 1)])
            j += 1
        t = g.topo()
        acc += len(t)
        i += 1
    return acc
print(work(1500))
