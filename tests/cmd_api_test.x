# tests/cmd_api_test.x - ABI 3「全局指令管理」接口测试（C++ 侧）
#
# 前置：先编译测试扩展（见 Makefile）：
#   g++ -std=c++17 -shared -fPIC -Isrc -o tests/cmd_api_demo.so tests/cmd_api_demo.cpp
# 运行：
#   xen run --ext tests/cmd_api_demo.so tests/cmd_api_test.x
#
# 验证三件事：
#   1. x 侧的 cmd 模块与 C++ 侧的 ABI 3 看到的是同一张全局指令表
#   2. 脚本里的 xen_cmd 注册的条目，C++ 侧能读到（名字/说明/类型/路径）
#   3. 任一侧移除，另一侧立刻看不到
import json
import cmd
import cmddemo

# 本脚本的 xen_cmd：运行脚本时注册一条全局指令
xen_cmd "cmd-api-selftest" "ABI3 自检":
    print("这段在 x 侧不会执行（自检脚本只验证注册表）")

# ---- x 侧 ----
assert cmd.exists("cmd-api-selftest")
info = cmd.info("cmd-api-selftest")
assert info["name"] == "cmd-api-selftest"
assert info["kind"] == "script"
assert info["help"] == "ABI3 自检"
assert len(info["path"]) > 0

# ---- C++ 侧（ABI 3）看到同一条 ----
assert cmddemo.has("cmd-api-selftest") == 1
snap = json.loads(cmddemo.dump())
names = [c["name"] for c in snap]
assert "cmd-api-selftest" in names
hit = [c for c in snap if c["name"] == "cmd-api-selftest"][0]
assert hit["kind"] == "script"
assert hit["help"] == "ABI3 自检"
assert len(hit["path"]) > 0

# ---- C++ 侧移除 → x 侧立刻看不到 ----
assert cmddemo.drop("cmd-api-selftest") == 1
assert not cmd.exists("cmd-api-selftest")
assert cmddemo.has("cmd-api-selftest") == 0
# 移除不存在的条目返回 0
assert cmddemo.drop("cmd-api-selftest") == 0

# ---- x 侧移除 → C++ 侧立刻看不到 ----
xen_cmd "cmd-api-selftest2" "ABI3 自检 2":
    print("同上")

assert cmd.exists("cmd-api-selftest2")
assert cmddemo.has("cmd-api-selftest2") == 1
assert cmd.remove("cmd-api-selftest2")
assert not cmd.exists("cmd-api-selftest2")
assert cmddemo.has("cmd-api-selftest2") == 0

print("PASSED")
