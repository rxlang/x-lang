# quote 准引用专项基准：模板渲染 + 标识符重写
import quote
env = {"s": "a\"b\n你", "n": 3, "b": True, "v": [1, "a"]}
tpl = "const s = @{s}; n = @{n}; ok = @{b}; list = @{v};"
code = 'function f(x) { return obj.x + x; } // x in comment\nconst s = "x";'

def work(n):
    total = 0
    i = 0
    while i < n:
        t = quote.template(tpl, env, lang="js")
        total += len(t.text)
        r = quote.rewrite(code, {"x": "x_9"})
        total += len(r)
        i += 1
    return total
print(work(20000))
