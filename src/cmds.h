// cmds.h - 全局注册指令表（~/.x/cmds.json）
//
// 与 C++ 扩展注册（xen cmd register <name> <so>）共用同一张表：
//   { "hello": { "so": "<路径>", "help": "..." },
//     "mytool": { "kind": "script", "script": "<绝对路径>",
//                 "func": "__xen_cmd_mytool", "help": "..." } }
//
// 脚本指令由 x-lang 的 xen_cmd 语句注册（见 builtins.cpp 的 __xen_cmd_register），
// C++ 指令由 xen cmd register 注册；两者都能被 xen <name> 派发。
#pragma once
#include "common.h"
#include <string>
#include <vector>

namespace lax {

// 一条注册指令
struct CmdEntry {
    std::string name;
    std::string kind;      // "so"（C++ 扩展）| "script"（x-lang 脚本）
    std::string so;        // kind=="so"：扩展 .so 的绝对路径
    std::string script;    // kind=="script"：脚本的绝对路径
    std::string func;      // kind=="script"：脚本内处理函数名
    std::string help;      // 说明文本
};

std::string cmdsPath();                                  // ~/.x/cmds.json
std::string cmdsAbsPath(const std::string& p);                // 转绝对路径（失败则原样返回）
bool cmdsLoad(std::vector<CmdEntry>& out);                // 读全表（不存在 → 空表）
bool cmdsFind(const std::string& name, CmdEntry& out);    // 查一条
bool cmdsExists(const std::string& name);             // 是否已注册
bool cmdsSave(const std::vector<CmdEntry>& entries);      // 覆盖写回
// 注册 C++ 扩展指令：so 复制到 ~/.x/cmds/<name>.so
bool cmdsRegisterSo(const std::string& name, const std::string& so,
                    const std::string& help, std::string* err);
// 注册脚本指令（xen_cmd 语句用）
bool cmdsRegisterScript(const std::string& name, const std::string& script,
                        const std::string& func, const std::string& help,
                        std::string* err);
// 移除一条；返回是否找到。so 型会顺带删掉复制过去的 .so
bool cmdsRemove(const std::string& name, std::string* err);

} // namespace lax
