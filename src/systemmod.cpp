// systemmod.cpp — system 内置模块（shell 进程调用）
//
// 用法表在 cli_text.h / native_usage_table.h，错误提示统一由 usage.h 查表：
//   system.popen(cmd[, mode="r"[, data=None]]) -> str | int
//   system.system(cmd) -> int（os.system 别名）
//   仅位置参数；可选参数必须从前往后连续传入。
#include "vm.h"
#include "obj.h"
#include "usage.h"
#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>

namespace lax {

static std::string systemPopenUsage() {
    std::string u = usagetbl::usageOf("system.popen");
    return u.empty() ? "system.popen(cmd[, mode=\"r\"[, data=None]])" : u;
}

static std::string systemSystemUsage() {
    std::string u = usagetbl::usageOf("system.system");
    return u.empty() ? "system.system(cmd) -> int" : u;
}

static std::string rawArgString(const Value& v) {
    if (v.isObj() && v.u.obj->type == ObjType::ByteArray) {
        const auto& d = v.as<ByteArrayObj>()->d;
        return std::string(reinterpret_cast<const char*>(d.data()), d.size());
    }
    return strValue(v);
}

NativeFunction systemPopenFunction() {
    return [](VM&, CallArgs& a) -> Value {
        const std::string usage = systemPopenUsage();
        if (!a.kw.empty())
            throw RuntimeError("TypeError: system.popen 仅接受位置参数；用法: " + usage);
        if (a.pos.empty() || a.pos.size() > 3)
            throw RuntimeError("TypeError: system.popen 参数个数错误；用法: " + usage);

        if (!a.pos[0].isObj() || a.pos[0].u.obj->type != ObjType::Str)
            throw RuntimeError("TypeError: system.popen 的 cmd 须为字符串；用法: " + usage);
        std::string cmd = a.pos[0].as<StrObj>()->s;
        if (cmd.empty())
            throw RuntimeError("ValueError: system.popen 的 cmd 不能为空；用法: " + usage);

        std::string mode = "r";
        if (a.pos.size() >= 2 && !a.pos[1].isNone()) {
            if (!a.pos[1].isObj() || a.pos[1].u.obj->type != ObjType::Str)
                throw RuntimeError("TypeError: system.popen 的 mode 须为 \"r\" 或 \"w\"；用法: " + usage);
            mode = a.pos[1].as<StrObj>()->s;
        }
        if (mode != "r" && mode != "w")
            throw RuntimeError("ValueError: system.popen 的 mode 仅支持 \"r\" / \"w\"；用法: " + usage);

        std::string input;
        if (a.pos.size() >= 3 && !a.pos[2].isNone())
            input = rawArgString(a.pos[2]);

        FILE* f = popen(cmd.c_str(), mode.c_str());
        if (!f) throw RuntimeError("OSError: system.popen 启动命令失败: " + cmd);
        if (mode == "w") {
            if (!input.empty() && fwrite(input.data(), 1, input.size(), f) != input.size()) {
                pclose(f);
                throw RuntimeError("OSError: system.popen 写入 stdin 失败: " + cmd);
            }
            int st = pclose(f);
            int code = (st >= 0 && WIFEXITED(st)) ? WEXITSTATUS(st) : -1;
            return Value((int64_t)code);
        }
        std::string out;
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        pclose(f);
        return Value(new StrObj(out));
    };
}

// system.system(cmd) -> int：经 /bin/sh -c 执行命令，返回退出码（0 成功）；
// 异常终止或无法启动返回 -1。
NativeFunction systemSystemFunction() {
    return [](VM&, CallArgs& a) -> Value {
        const std::string usage = systemSystemUsage();
        if (!a.kw.empty())
            throw RuntimeError("TypeError: system.system 仅接受位置参数；用法: " + usage);
        if (a.pos.size() != 1)
            throw RuntimeError("TypeError: system.system 参数个数错误；用法: " + usage);
        if (!a.pos[0].isObj() || a.pos[0].u.obj->type != ObjType::Str)
            throw RuntimeError("TypeError: system.system 的 cmd 须为字符串；用法: " + usage);
        std::string cmd = a.pos[0].as<StrObj>()->s;
        if (cmd.empty())
            throw RuntimeError("ValueError: system.system 的 cmd 不能为空；用法: " + usage);
        int st = std::system(cmd.c_str());
        if (st < 0) return Value((int64_t)-1);
        if (WIFEXITED(st)) return Value((int64_t)WEXITSTATUS(st));
        if (WIFSIGNALED(st)) return Value((int64_t)(128 + WTERMSIG(st)));
        return Value((int64_t)-1);
    };
}

ModuleObj* createSystemModule(VM& vm) {
    auto* m = new ModuleObj("system");
    vm.registerBuiltinInModule(m, "popen", systemPopenFunction());
    vm.registerBuiltinInModule(m, "system", systemSystemFunction());
    return m;
}

} // namespace lax
