// cmd_api_demo.cpp - ABI 3「全局指令管理」接口的测试扩展
//
// 编译（见 Makefile 的 make test）：
//   g++ -std=c++17 -shared -fPIC -Isrc -o tests/cmd_api_demo.so tests/cmd_api_demo.cpp
// 运行：
//   xen run --ext tests/cmd_api_demo.so tests/cmd_api_test.x
//
// 扩展通过 ABI 3 的 command_* 接口读/改全局指令表（$X_HOME/cmds.json）——
// 与 x 侧的 cmd 模块、CLI 的 xen cmd 共用同一张表。
#include "abi2.h"
#include <string>

// dump() -> str：导出注册表快照（JSON 文本，x 侧用 json.loads 解析）
static std::string dump() {
    int n = lax_command_count();
    std::string s = "[";
    for (int i = 0; i < n; i++) {
        if (i) s += ",";
        s += "{\"name\":\"";
        s += lax_command_name_at(i);
        s += "\",\"help\":\"";
        s += lax_command_help_at(i);
        s += "\",\"kind\":\"";
        s += lax_command_kind_at(i);
        s += "\",\"path\":\"";
        s += lax_command_path_at(i);
        s += "\"}";
    }
    s += "]";
    return s;
}

// has(name) -> int：是否已注册该指令（对应 x 侧 cmd.exists）
static int has(std::string name) {
    return lax_command_exists(name.c_str());
}

// drop(name) -> int：移除一条（1 成功 / 0 不存在；对应 x 侧 cmd.remove）
static int drop(std::string name) {
    return lax_command_remove(name.c_str());
}

extern "C" void lax_extension_register(LaxVM* vm) {
    XEN_EXPORT_FN("cmddemo", dump)
    XEN_EXPORT_FN("cmddemo", has)
    XEN_EXPORT_FN("cmddemo", drop)
}
