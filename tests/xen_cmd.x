# tests/xen_cmd.x - xen_cmd 语句：把脚本注册成全局 xen 指令
#
# 语法：
#     xen_cmd "name" ["help"]:
#         <指令体>
#
# 运行本文件会把 xlang-selftest 注册进全局指令表（$X_HOME/cmds.json）；
# 之后在任意目录执行 `xen xlang-selftest foo` 都会跑下面的指令体：
#   - 指令体里的 args 是命令名之后的参数列表（这里是 ["foo"]）
#   - sys.argv[0] 是指令名本身
#   - 脚本顶层代码也会执行（与 `xen run` 一致），指令体在顶层之后跑
#
# 注意：注册是全局副作用，测试时用独立的 X_HOME 隔离（见 Makefile）。

xen_cmd "xlang-selftest" "自检命令":
    print("SELFTEST-OK", args)
    if len(args) > 0:
        print("SELFTEST-ARG", args[0])

# 派发模式下 __name__ 是指令名，不是 "__main__"：
# 顶层这段保护块只在 `xen run` 时跑，不会与指令体重复执行。
if __name__ == "__main__":
    print("MAIN-RAN")

print("PASSED")
