// native_builtins.cpp — 把 fiso / socket / openssl 直接收进 xen 内置标准库
//
// 三个库的源码在 src/native/ 下，与 xen 一并编译：不生成/加载 .so，不经过
// abi.h 的 LaxApi 函数指针表、lax_set_api 注入或 dlopen 扩展入口。
// 它们直接操作宿主 lax::Value / lax::VM（见 src/native/xwrap.hpp），
// 这里把各自的原生导出表直接注册为 VM::builtinModules[name]。

#include "vm.h"
#include "obj.h"
#include "native/consts.h"
#include "native/xwrap.hpp"

#include <string>
#include <utility>
#include <vector>

using NativeEntry = std::pair<const char*, LaxNativeFn>;

const std::vector<NativeEntry>& fisoNativeEntries();
const std::vector<NativeEntry>& socketNativeEntries();
const std::vector<NativeEntry>& opensslNativeEntries();
void socketNativeInit();
void opensslNativeInit();

namespace lax {

// 把 ABI 风格的原生函数包成宿主 NativeFunction：直接转发 Value <-> LaxValue*，
// 零函数指针表、零 dlopen、零外部动态符号。
static NativeFunction wrapNative(LaxNativeFn fn) {
    return [fn](VM& vm, CallArgs& a) -> Value {
        std::vector<Value*> tmp;
        tmp.reserve(a.pos.size() + a.kw.size());
        for (auto& x : a.pos) tmp.push_back(new Value(x));
        for (auto& [k, x] : a.kw) tmp.push_back(new Value(x));
        LaxValue* ret = fn((LaxVM*)&vm, (LaxValue**)tmp.data(), (int)tmp.size(), nullptr);
        for (auto* p : tmp) delete p;
        if (!ret) return Value();
        Value out = std::move(*ret);
        delete ret;
        return out;
    };
}

static void registerNativeModule(VM& vm, const std::string& name,
                                 const std::vector<NativeEntry>& entries,
                                 const char* const* consts) {
    auto* mod = new ModuleObj(name);
    vm.builtinModules[name] = Value(mod);   // 缓存持有 refcount=1
    LaxNativeFn getConst = nullptr;
    for (const auto& [fnName, fn] : entries) {
        mod->setGlobal(fnName, vm.makeNative(fnName, wrapNative(fn)));
        if (fnName && std::string(fnName) == "get_const") getConst = fn;
    }
    mod->setGlobal("VERSION", Value(makeStr("0.1.0")));
    // 复刻原 export.x 的 `<NAME> = get_const("<NAME>")` 导出面
    if (getConst) {
        for (int i = 0; consts && consts[i]; i++) {
            LaxValue* arg = lax_value_string(consts[i]);
            LaxValue* ret = getConst((LaxVM*)&vm, &arg, 1, nullptr);
            lax_value_release(arg);
            if (!ret) break;
            mod->setGlobal(consts[i], std::move(*ret));
            delete ret;
        }
    }
}

void registerNativeBuiltin(VM& vm, const std::string& name) {
    if (vm.builtinModules.count(name)) return;
    if (name == "fiso") {
        registerNativeModule(vm, name, fisoNativeEntries(), kNativeConsts_fiso);
    } else if (name == "socket") {
        socketNativeInit();
        registerNativeModule(vm, name, socketNativeEntries(), kNativeConsts_socket);
    } else if (name == "openssl") {
        opensslNativeInit();
        registerNativeModule(vm, name, opensslNativeEntries(), kNativeConsts_openssl);
    }
}

bool isNativeBuiltinModule(const std::string& name) {
    return name == "fiso" || name == "socket" || name == "openssl";
}

} // namespace lax
