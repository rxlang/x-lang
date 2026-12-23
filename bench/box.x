# 装箱类（boxing）专项基准：Box(i) 构造、自动拆箱算术与比较
class Box(Integer):
    pass

def work(n):
    s = 0
    i = 0
    while i < n:
        b = Box(i)
        s = s + (b + 1) + (b * 2) - (b / 1)
        if b > 50000:
            s += 1
        i += 1
    return s
print(work(200000))
