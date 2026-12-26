// cmds.cpp - 全局注册指令表实现
#include "cmds.h"
#include "pkg.h"
#include <nlohmann/json.hpp>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace lax {

namespace {
using json = nlohmann::json;

json loadJson() {
    std::vector<uint8_t> bytes;
    if (!pkgReadFile(cmdsPath(), bytes) || bytes.empty()) return json::object();
    try {
        json j = json::parse(bytes.begin(), bytes.end());
        if (!j.is_object()) return json::object();
        return j;
    } catch (...) {
        return json::object();
    }
}

bool saveJson(const json& j) {
    pkgMkdirs(pkgHome());
    std::string s = j.dump(2);
    return pkgWriteFile(cmdsPath(), s.data(), s.size());
}

CmdEntry entryFromJson(const std::string& name, const json& v) {
    CmdEntry e;
    e.name = name;
    e.so = v.value("so", "");
    e.script = v.value("script", "");
    e.func = v.value("func", "");
    e.help = v.value("help", "");
    // 老版本只写 "so"，没有 "kind"；脚本型以 "script" 判定
    e.kind = v.value("kind", e.script.empty() ? (e.so.empty() ? "" : "so") : "");
    if (e.kind.empty() && !e.script.empty()) e.kind = "script";
    return e;
}

json entryToJson(const CmdEntry& e) {
    json j = json::object();
    j["kind"] = e.kind;
    if (!e.so.empty()) j["so"] = e.so;
    if (!e.script.empty()) {
        j["script"] = e.script;
        j["func"] = e.func;
    }
    j["help"] = e.help;
    return j;
}

} // namespace

std::string cmdsPath() {
    return pkgHome() + "/cmds.json";
}

std::string cmdsAbsPath(const std::string& p) {
    if (p.empty()) return p;
    char buf[4096];
    if (realpath(p.c_str(), buf)) return std::string(buf);
    return p;
}

bool cmdsLoad(std::vector<CmdEntry>& out) {
    out.clear();
    json j = loadJson();
    for (auto it = j.begin(); it != j.end(); ++it)
        out.push_back(entryFromJson(it.key(), it.value()));
    return true;
}

bool cmdsFind(const std::string& name, CmdEntry& out) {
    json j = loadJson();
    if (!j.contains(name)) return false;
    out = entryFromJson(name, j[name]);
    return true;
}

bool cmdsExists(const std::string& name) {
    CmdEntry e;
    return cmdsFind(name, e);
}

bool cmdsSave(const std::vector<CmdEntry>& entries) {
    json j = json::object();
    for (const auto& e : entries) j[e.name] = entryToJson(e);
    return saveJson(j);
}

bool cmdsRegisterSo(const std::string& name, const std::string& so,
                    const std::string& help, std::string* err) {
    if (name.empty()) { if (err) *err = "指令名不能为空"; return false; }
    // 复制到 ~/.x/cmds/ 以便全局使用（与原 xen cmd register 行为一致）
    std::string destDir = pkgHome() + "/cmds";
    if (!pkgMkdirs(destDir)) { if (err) *err = "无法创建目录 " + destDir; return false; }
    std::string dest = destDir + "/" + name + ".so";
    // 源与目标是同一个文件（或同 inode）时跳过复制：派发 xen <name> 时扩展的
    // lax_extension_register 会再次注册，此时源就是已 dlopen 映射的
    // cmds/<name>.so，原地截断重写会破坏其内存映射（SIGSEGV）。
    bool sameFile = (dest == so);
    if (!sameFile) {
        struct stat sa{}, sb{};
        if (::stat(so.c_str(), &sa) == 0 && ::stat(dest.c_str(), &sb) == 0)
            sameFile = (sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino);
    }
    if (!sameFile) {
        // 原子替换：写临时文件后 rename。rename 不破坏已映射旧 inode 的
        // 内存映射（即使目标 .so 正被 dlopen 使用）。
        std::vector<uint8_t> bytes;
        if (pkgReadFile(so, bytes)) {
            std::string tmp = dest + ".tmp";
            if (pkgWriteFile(tmp, bytes.data(), bytes.size())) {
                if (::rename(tmp.c_str(), dest.c_str()) != 0) {
                    pkgWriteFile(dest, bytes.data(), bytes.size());
                    ::unlink(tmp.c_str());
                }
            } else {
                if (err) *err = "无法写入 " + dest;
                return false;
            }
        } else {
            dest = so;   // 源读不到：直接登记原路径
        }
    }
    json j = loadJson();
    CmdEntry e;
    e.name = name;
    e.kind = "so";
    e.so = dest;
    e.help = help;
    j[name] = entryToJson(e);
    if (!saveJson(j)) { if (err) *err = "无法写入 " + cmdsPath(); return false; }
    return true;
}

bool cmdsRegisterScript(const std::string& name, const std::string& script,
                        const std::string& func, const std::string& help,
                        std::string* err) {
    if (name.empty()) { if (err) *err = "指令名不能为空"; return false; }
    json j = loadJson();
    CmdEntry e;
    e.name = name;
    e.kind = "script";
    e.script = script;
    e.func = func;
    e.help = help;
    // 同名旧条目若是 .so 型，把复制过去的 .so 删掉（换成脚本指令）
    if (j.contains(name)) {
        std::string oldSo = j[name].value("so", "");
        if (!oldSo.empty()) unlink(oldSo.c_str());
    }
    j[name] = entryToJson(e);
    if (!saveJson(j)) { if (err) *err = "无法写入 " + cmdsPath(); return false; }
    return true;
}

bool cmdsRemove(const std::string& name, std::string* err) {
    json j = loadJson();
    if (!j.contains(name)) {
        if (err) *err = "没有注册指令 '" + name + "'";
        return false;
    }
    std::string so = j[name].value("so", "");
    j.erase(name);
    if (!saveJson(j)) { if (err) *err = "无法写入 " + cmdsPath(); return false; }
    if (!so.empty()) unlink(so.c_str());
    return true;
}

} // namespace lax
