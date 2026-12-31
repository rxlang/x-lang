# system_popen.x — system.popen 与错误用法的参数说明
import system
import os

def expect_err(fn, typ, needle):
    got = ""
    kind = ""
    try:
        fn()
    except TypeError as e:
        kind = "TypeError"
        got = str(e)
    except ValueError as e:
        kind = "ValueError"
        got = str(e)
    assert kind == typ, "期望 " + typ + "，实际 " + kind + ": " + got
    assert needle in got, "期望含 '" + needle + "'，实际: " + got
    return got

u = "system.popen(cmd[, mode=\"r\"[, data=None]])"

# mode="r"：读取 stdout 为 str
assert system.popen("printf hello-from-shell") == "hello-from-shell"
assert os.popen("printf alias-ok") == "alias-ok"

# mode="w"：写入 stdin 并返回退出码
assert system.popen("cat > /tmp/xen_popen_test.txt", "w", "line1\n") == 0
assert system.popen("cat /tmp/xen_popen_test.txt") == "line1\n"
assert system.popen("exit 7", "w", "") == 7
os.remove("/tmp/xen_popen_test.txt")

# 错误用法全部返回统一用法表中的准确参数说明
expect_err(lambda: system.popen(), "TypeError", u)
expect_err(lambda: system.popen("echo", "r", None, "extra"), "TypeError", u)
expect_err(lambda: system.popen(cmd="echo hi"), "TypeError", "仅接受位置参数")
expect_err(lambda: system.popen(123), "TypeError", "cmd 须为字符串")
expect_err(lambda: system.popen(""), "ValueError", "cmd 不能为空")
expect_err(lambda: system.popen("echo hi", "x"), "ValueError", "mode 仅支持")

print("system.popen: PASSED")
