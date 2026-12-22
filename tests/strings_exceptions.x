# 字符串字面量 / UTF-8 切片 / 文本方法 / textwrap / 异常处理回归测试

# ---------- 1. 三引号、f-string、r/rf/fr ----------
t1 = """第一行
第二行 "quoted" 'single'
第三行"""
assert t1 == "第一行\n第二行 \"quoted\" 'single'\n第三行"
assert '''单三引号
多行''' == "单三引号\n多行"
assert """a\nb\tc""" == "a\nb\tc"
assert """
hello""" == "hello"

name = "世界"
n = 10
assert f"Hello, {name}! {1+2}" == "Hello, 世界! 3"
assert f"{{字面花括号}}" == "{字面花括号}"
assert f"a\nb{n}" == "a\nb10"
assert f"" == ""
assert f"outer {f'inner {n}'}" == "outer inner 10"
d = {"k": 5}
assert f"v={d['k']}, l={[1,2][1]}" == "v=5, l=2"

assert r"\d+\n\t" == "\\d+\\n\\t"
assert r"结尾\\" == "结尾\\\\"
assert r"""\n\d+
第二行\n""" == "\\n\\d+\n第二行\\n"
assert rf"\d+={n}" == "\\d+=10"
assert fr"\d+={n}" == "\\d+=10"

# ---------- 2. UTF-8 字符串下标 / 切片 / len / 迭代 ----------
s = "你好世界abc"
assert len(s) == 7
assert s[0] == "你" and s[3] == "界" and s[-1] == "c"
assert s[0:2] == "你好"
assert s[2:5] == "世界a"
assert s[:] == s
assert s[::2] == "你世ac"
assert s[::-1] == "cba界世好你"
assert s[-3:] == "abc" and s[:-3] == "你好世界"
assert s[1:1] == "" and s[10:20] == ""
assert "abc"[5:1:-1] == "c"
assert [c for c in "你好"] == ["你", "好"]
assert "".join(c for c in "你好世界") == "你好世界"
assert len("") == 0 and ""[::-1] == ""
# bytearray/bytes 仍按字节语义
assert len(bytearray("你好")) == 6
assert list(bytearray("你好")[0:3]) == [228, 189, 160]

# ---------- 3. 切片（list/tuple）与 split/join/replace/trim ----------
lst = [0, 1, 2, 3, 4, 5]
assert lst[::2] == [0, 2, 4] and lst[::-1] == [5, 4, 3, 2, 1, 0]
assert lst[1:5:2] == [1, 3] and lst[-2:] == [4, 5]
assert (10, 20, 30, 40)[1:3] == (20, 30)
assert "  a b c  ".split() == ["a", "b", "c"]
assert "  a  b  c  ".split(None, 1) == ["a", "b  c  "]
assert "a,b,c".split(",", 1) == ["a", "b,c"]
assert "a,b,c".rsplit(",", 1) == ["a,b", "c"]
assert ",".join(["a", "b", "c"]) == "a,b,c"
assert "abc".replace("b", "XY") == "aXYc"
assert "aaa".replace("a", "b", 2) == "bba"
assert "  hi \t\n".strip() == "hi"
assert "  hi \t\n".trim() == "hi"
assert "xxhixx".trim("x") == "hi"
assert "xxhixx".lstrip("x") == "hixx" and "xxhixx".rstrip("x") == "xxhi"

# ---------- 4. textwrap ----------
import textwrap
assert textwrap.dedent("    hello world\n      foo bar") == "hello world\n  foo bar"
assert textwrap.indent("a\n\nb", "> ") == "> a\n\n> b"
assert textwrap.wrap("one two three four five", 9) == ["one two", "three", "four five"]
assert textwrap.fill("one two three four five", 9) == "one two\nthree\nfour five"
# 宽度按 Unicode 字符计，中文不再按字节误折行
assert textwrap.wrap("你好 世界 测试", 7) == ["你好 世界", "测试"]
assert textwrap.fill("你好 世界 测试", 7) == "你好 世界\n测试"

# ---------- 5. try/except/else/finally + except E + raise/裸 raise + 自定义异常 ----------
class MyError(Exception):
    def __init__(self, msg):
        self.message = msg
class SubError(MyError):
    pass

log = []
def handle(x, E):
    try:
        if x == 1: raise ValueError("bad1")
        if x == 2: raise MyError("mine")
        if x == 3: raise SubError("sub")
        if x == 4: raise KeyError("k")
        log.append("body")
    except ValueError as e:
        log.append("ve:" + str(e))
    except E as e:
        log.append("E:" + str(e))
    except KeyError:
        log.append("ke")
    else:
        log.append("else")
    finally:
        log.append("fin")

handle(1, MyError)
handle(2, MyError)
handle(3, MyError)
handle(4, MyError)
handle(5, MyError)
assert log == ["ve:bad1", "fin", "E:mine", "fin", "E:sub", "fin",
               "ke", "fin", "body", "else", "fin"], log

# 元组含运行时类型变量
E = MyError
hit = []
for kind in [0, 1, 2]:
    try:
        if kind == 0: raise ValueError("v")
        if kind == 1: raise MyError("m")
        if kind == 2: raise KeyError("k")
    except (E, ValueError) as e:
        hit.append(type(e).__name__)
    except KeyError:
        hit.append("miss")
assert hit == ["ValueError", "MyError", "miss"], hit

# 裸 raise 跨层重抛
outer = []
try:
    try:
        raise MyError("orig")
    except MyError as e:
        outer.append("inner:" + e.message)
        raise
except MyError as e:
    outer.append("outer:" + e.message)
assert outer == ["inner:orig", "outer:orig"], outer

# 自定义异常对象接口：e.type / e.message / e.args / type(e) / isinstance
err = MyError("hi")
assert err.type == "MyError" and err.message == "hi" and err.args == ["hi"]
assert type(err).__name__ == "MyError"
assert isinstance(err, MyError) and isinstance(err, Exception)
try:
    raise MyError("boom")
except Exception as e:
    assert isinstance(e, SubError) == False
    assert str(e) == "boom"
# raise 异常类（非实例）
try:
    raise ValueError
except ValueError as e:
    assert type(e).__name__ == "ValueError"

print("strings_exceptions PASSED")
