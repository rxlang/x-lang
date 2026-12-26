// ext_api.cpp - 扩展 ABI 实现（C 接口 + dlopen 加载 + 内嵌 abi.h 供 build 使用）
#define LAX_ABI_HOST  // 宿主侧：保留真实函数定义，不启用扩展用的重定向宏
#include "abi.h"
#include "vm.h"
#include "pkg.h"
#include "cmds.h"
#include <nlohmann/json.hpp>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/stat.h>
#include <cstdlib>

using namespace lax;

namespace lax {
// dlopen 加载扩展期间的 .so 路径：register_command 用它把全局指令记到该扩展上
std::string g_currentExtPath;
// ffi.load 捕获器：dlopen 期间 lax_register_function 把注册的函数记到这里，
// 供 ffi.load 打包成一个可直接调用的模块对象返回。thread_local 以支持并发。
struct FfiCapture {
    bool active = false;
    std::vector<std::pair<std::string, Value>> funcs;
};
thread_local FfiCapture g_ffiCapture;
// 全局注册指令（xen 管理：~/.x/cmds.json + ~/.x/cmds/<name>.so）
void registerGlobalCommand(const std::string& name, const std::string& help,
                           const std::string& soPath);
// ---------------------------------------------------------------- 全局指令表快照
// 扩展侧通过 ABI 3 的 command_* 接口读注册表。返回的字符串指针必须活到下一次
// command_count() 为止 —— 用线程局部快照持有，别名指向快照里的 std::string。
namespace {
thread_local std::vector<CmdEntry> g_cmdSnap;
thread_local bool g_cmdSnapLoaded = false;

void refreshCmdSnapshot() {
    g_cmdSnap.clear();
    cmdsLoad(g_cmdSnap);
    g_cmdSnapLoaded = true;
}

// 取快照第 i 条；快照还没加载时先加载一次。
const CmdEntry* cmdSnapAt(int i) {
    if (!g_cmdSnapLoaded) refreshCmdSnapshot();
    if (i < 0 || i >= (int)g_cmdSnap.size()) return nullptr;
    return &g_cmdSnap[i];
}
} // namespace
// ffi 内建模块构造（builtins.cpp 转发调用）
ModuleObj* createFfiModule(VM& vm);
}

// ---- ABI 2：辅助（C++ 模板，须在 extern "C" 之外）----
namespace {
// 返回类型匹配的具体对象指针（用法：ListObj* l = objAs<ListObj>(v);）
template <class T> T* objAs(LaxValue* v) {
    if (!v || !((Value*)v)->isObj()) return nullptr;
    Value* p = (Value*)v;
    return p->isType<T>() ? p->as<T>() : nullptr;
}
Value takeVal(LaxValue* v) {           // 接管并释放包装
    Value x = v ? std::move(*(Value*)v) : Value();
    delete (Value*)v;
    return x;
}
} // namespace

// ---------------------------------------------------------------- C 值接口
extern "C" {

LaxValue* lax_value_none(void) { return (LaxValue*)new Value(); }
LaxValue* lax_value_int(int64_t v) { return (LaxValue*)new Value(v); }
LaxValue* lax_value_float(double v) { return (LaxValue*)new Value(v); }
LaxValue* lax_value_bool(int v) { return (LaxValue*)new Value(v != 0); }
LaxValue* lax_value_string(const char* s) {
    return (LaxValue*)new Value(new StrObj(s ? s : ""));
}
LaxValue* lax_value_string_len(const char* s, int len) {
    return (LaxValue*)new Value(new StrObj(std::string(s ? s : "", len < 0 ? 0 : (size_t)len)));
}

int lax_value_type(LaxValue* v) {
    return v ? (int)((Value*)v)->tag : LAX_T_NONE;
}
int64_t lax_value_as_int(LaxValue* v) {
    if (!v) return 0;
    Value* p = (Value*)v;
    if (p->isBool()) return p->u.b ? 1 : 0;
    if (p->isInt()) return p->u.i;
    if (p->isFloat()) return (int64_t)p->u.d;
    return 0;
}
double lax_value_as_float(LaxValue* v) {
    if (!v) return 0;
    Value* p = (Value*)v;
    if (p->isInt()) return (double)p->u.i;
    if (p->isFloat()) return p->u.d;
    if (p->isBool()) return p->u.b ? 1.0 : 0.0;
    return 0;
}
int lax_value_truthy(LaxValue* v) {
    return v && ((Value*)v)->isTrue() ? 1 : 0;
}
const char* lax_value_string_data(LaxValue* v, int* len) {
    if (!v) { if (len) *len = 0; return ""; }
    Value* p = (Value*)v;
    if (p->isObj() && p->u.obj->type == ObjType::Str) {
        auto& s = p->as<StrObj>()->s;
        if (len) *len = (int)s.size();
        return s.c_str();
    }
    if (len) *len = 0;
    return "";
}
const char* lax_value_type_name(LaxValue* v) {
    if (!v) return "none";
    static thread_local std::string buf;
    buf = typeNameOf(*(Value*)v);
    return buf.c_str();
}

// ---- ABI 2：容器构造 ----
LaxValue* lax_value_list(void) { return (LaxValue*)new Value(new ListObj()); }
LaxValue* lax_value_dict(void) { return (LaxValue*)new Value(new DictObj()); }
LaxValue* lax_value_set(void) { return (LaxValue*)new Value(new SetObj()); }
LaxValue* lax_value_tuple(LaxValue** items, int n) {
    auto* t = new TupleObj();
    if (items) for (int i = 0; i < n; i++) t->items.push_back(takeVal(items[i]));
    return (LaxValue*)new Value(t);
}
LaxValue* lax_value_bytes(const uint8_t* data, int len) {
    auto* b = new ByteArrayObj();
    if (data && len > 0) b->d.assign(data, data + len);
    return (LaxValue*)new Value(b);
}

// ---- ABI 2：list ----
int lax_list_len(LaxValue* v) {
    ListObj* o = objAs<ListObj>(v);
    return o ? (int)o->items.size() : 0;
}
LaxValue* lax_list_get(LaxValue* v, int i) {
    ListObj* o = objAs<ListObj>(v);
    if (!o) return nullptr;
    auto& items = o->items;
    return (i >= 0 && (size_t)i < items.size()) ? (LaxValue*)new Value(items[(size_t)i]) : nullptr;
}
void lax_list_append(LaxValue* v, LaxValue* item) {
    if (ListObj* o = objAs<ListObj>(v)) o->items.push_back(takeVal(item));
}

// ---- ABI 2：dict ----
int lax_dict_len(LaxValue* v) {
    DictObj* o = objAs<DictObj>(v);
    return o ? (int)o->size() : 0;
}
LaxValue* lax_dict_get(LaxValue* v, const char* key) {
    DictObj* o = objAs<DictObj>(v);
    if (!o || !key) return nullptr;
    Value out;
    return o->get(Value(new StrObj(key)), out) ? (LaxValue*)new Value(out) : nullptr;
}
void lax_dict_set(LaxValue* v, const char* key, LaxValue* val) {
    if (DictObj* o = objAs<DictObj>(v))
        if (key) o->set(Value(new StrObj(key)), takeVal(val));
}
LaxValue* lax_dict_keys(LaxValue* v) {
    DictObj* o = objAs<DictObj>(v);
    auto* l = new ListObj();
    if (o) for (auto& [k, _] : o->entries) l->items.push_back(k);
    return (LaxValue*)new Value(l);
}

// ---- ABI 2：tuple / set / bytes ----
int lax_tuple_len(LaxValue* v) {
    TupleObj* o = objAs<TupleObj>(v);
    return o ? (int)o->items.size() : 0;
}
LaxValue* lax_tuple_get(LaxValue* v, int i) {
    TupleObj* o = objAs<TupleObj>(v);
    if (!o) return nullptr;
    auto& items = o->items;
    return (i >= 0 && (size_t)i < items.size()) ? (LaxValue*)new Value(items[(size_t)i]) : nullptr;
}
int lax_set_len(LaxValue* v) {
    SetObj* o = objAs<SetObj>(v);
    return o ? (int)o->items.size() : 0;
}
int lax_set_contains(LaxValue* v, LaxValue* item) {
    SetObj* o = objAs<SetObj>(v);
    return (o && item) ? (o->contains(*(Value*)item) ? 1 : 0) : 0;
}
void lax_set_add(LaxValue* v, LaxValue* item) {
    if (SetObj* o = objAs<SetObj>(v)) o->add(takeVal(item));
}
int lax_bytes_len(LaxValue* v) {
    ByteArrayObj* o = objAs<ByteArrayObj>(v);
    return o ? (int)o->d.size() : 0;
}
const uint8_t* lax_bytes_data(LaxValue* v, int* len) {
    ByteArrayObj* o = objAs<ByteArrayObj>(v);
    if (!o) { if (len) *len = 0; return nullptr; }
    auto& d = o->d;
    if (len) *len = (int)d.size();
    return d.empty() ? nullptr : d.data();
}

// ---- ABI 2：类型谓词 ----
int lax_is_none(LaxValue* v) { return !v || ((Value*)v)->isNone() ? 1 : 0; }
int lax_is_bool(LaxValue* v) { return v && ((Value*)v)->isBool() ? 1 : 0; }
int lax_is_int(LaxValue* v) { return v && ((Value*)v)->isInt() ? 1 : 0; }
int lax_is_float(LaxValue* v) { return v && ((Value*)v)->isFloat() ? 1 : 0; }
int lax_is_string(LaxValue* v) { return objAs<StrObj>(v) ? 1 : 0; }
int lax_is_callable(LaxValue* v) {
    if (!v || !((Value*)v)->isObj()) return 0;
    ObjType t = ((Value*)v)->u.obj->type;
    return t == ObjType::Func || t == ObjType::NativeFunc ||
           t == ObjType::Class || t == ObjType::BoundMethod ||
           t == ObjType::BoundProperty ? 1 : 0;
}

// ---- ABI 2：引用管理 ----
void lax_value_incref(LaxValue* v) { if (v && ((Value*)v)->tag == TAG_OBJ) ((Value*)v)->u.obj->incref(); }
void lax_value_release(LaxValue* v) { delete (Value*)v; }

// ---- ABI 2：调用回调 ----
LaxValue* lax_call(LaxVM* vm, LaxValue* fn, LaxValue** args, int argc, const char** err) {
    if (!vm || !fn) { if (err) *err = "call: fn 为空"; return nullptr; }
    CallArgs ca;
    for (int i = 0; i < argc; i++) ca.pos.push_back(args[i] ? *(Value*)args[i] : Value());
    try {
        Value r = ((VM*)vm)->callValue(*(Value*)fn, ca);
        return (LaxValue*)new Value(std::move(r));
    } catch (const std::exception& e) {
        if (err) {
            static thread_local std::string eb;
            eb = e.what();
            *err = eb.c_str();
        }
        return nullptr;
    }
}

// ---- ABI 2：迭代 ----
LaxValue* lax_value_iter(LaxVM* vm, LaxValue* iterable) {
    if (!vm || !iterable) return nullptr;
    try {
        Value it = makeIterator(*(VM*)vm, *(Value*)iterable);
        return (LaxValue*)new Value(std::move(it));
    } catch (...) {
        return nullptr;
    }
}
LaxValue* lax_iter_next(LaxVM* vm, LaxValue* iter, const char** err) {
    if (!vm || !iter) { if (err) *err = "iter_next: iter 为空"; return nullptr; }
    try {
        Value out; bool has = false;
        // iterNext 就地推进迭代器对象内部游标；iter 指向的对象会被修改
        iterNext(*(VM*)vm, *(Value*)iter, out, has);
        return has ? (LaxValue*)new Value(std::move(out)) : nullptr;
    } catch (const std::exception& e) {
        if (err) {
            static thread_local std::string eb;
            eb = e.what();
            *err = eb.c_str();
        }
        return nullptr;
    }
}

// ---- ABI 2：异常 ----
void lax_raise(LaxVM* vm, const char* type, const char* message) {
    std::string t = type && *type ? type : "RuntimeError";
    throw RuntimeError(strfmt(t, ": ", message ? message : ""));
}

// Value <-> nlohmann json（与 stdlib 的 json 模块语义一致）
static nlohmann::ordered_json abiValueToJson(const Value& v, int depth = 0) {
    using nlohmann::ordered_json;
    if (depth > 128) return nullptr;
    if (v.isNone()) return nullptr;
    if (v.isBool()) return v.u.b;
    if (v.isInt()) return v.u.i;
    if (v.isFloat()) return v.u.d;
    if (v.isObj()) {
        switch (v.u.obj->type) {
            case ObjType::Str: return ordered_json(v.as<StrObj>()->s);
            case ObjType::List: {
                ordered_json j = ordered_json::array();
                for (auto& x : v.as<ListObj>()->items) j.push_back(abiValueToJson(x, depth + 1));
                return j;
            }
            case ObjType::Dict: {
                ordered_json j = ordered_json::object();
                for (auto& [k, val] : v.as<DictObj>()->entries)
                    j[strValue(k)] = abiValueToJson(val, depth + 1);
                return j;
            }
            case ObjType::Tuple: {
                ordered_json j = ordered_json::array();
                for (auto& x : v.as<TupleObj>()->items) j.push_back(abiValueToJson(x, depth + 1));
                return j;
            }
            case ObjType::Set: {
                ordered_json j = ordered_json::array();
                for (auto& x : v.as<SetObj>()->items) j.push_back(abiValueToJson(x, depth + 1));
                return j;
            }
            case ObjType::ByteArray: {
                auto& d = v.as<ByteArrayObj>()->d;
                ordered_json j = ordered_json::array();
                for (uint8_t b : d) j.push_back((int64_t)b);
                return j;
            }
            default: break;
        }
    }
    return ordered_json(strValue(v));
}
static Value abiJsonToValue(const nlohmann::json& j, int depth = 0) {
    using nlohmann::json;
    if (depth > 128) return Value();
    if (j.is_null()) return Value();
    if (j.is_boolean()) return Value(j.get<bool>());
    if (j.is_number_integer()) return Value((int64_t)j.get<int64_t>());
    if (j.is_number_unsigned()) return Value((int64_t)j.get<uint64_t>());
    if (j.is_number_float()) return Value(j.get<double>());
    if (j.is_string()) return Value(new StrObj(j.get<std::string>()));
    if (j.is_array()) {
        auto* l = new ListObj();
        for (auto& x : j) l->items.push_back(abiJsonToValue(x, depth + 1));
        return Value(l);
    }
    if (j.is_object()) {
        auto* d = new DictObj();
        for (auto it = j.begin(); it != j.end(); ++it)
            d->set(Value(new StrObj(it.key())), abiJsonToValue(it.value(), depth + 1));
        return Value(d);
    }
    return Value();
}
LaxValue* lax_value_from_json(const char* s, int len) {
    try {
        std::string text = s ? (len >= 0 ? std::string(s, (size_t)len) : std::string(s)) : "null";
        return (LaxValue*)new Value(abiJsonToValue(nlohmann::json::parse(text)));
    } catch (...) {
        return (LaxValue*)new Value();   // 解析失败 → None
    }
}
const char* lax_value_to_json(LaxValue* v, int* len) {
    static thread_local std::string buf;
    buf = v ? abiValueToJson(*(Value*)v).dump() : "null";
    if (len) *len = (int)buf.size();
    return buf.c_str();
}

void lax_register_function(LaxVM* vm, const char* module, const char* name,
                           LaxNativeFn fn, void* userdata) {
    VM* v = (VM*)vm;
    if (!v || !fn) return;
    ModuleObj* mod = nullptr;
    if (module && *module) {
        // 已有内置/扩展模块 → 复用；否则创建扩展模块并缓存
        auto it = v->builtinModules.find(module);
        if (it != v->builtinModules.end()) {
            mod = it->second.as<ModuleObj>();
        } else {
            mod = new ModuleObj(module);
            v->builtinModules[module] = Value(mod);
        }
    }
    NativeFunction wrapper = [fn, userdata](VM& vm2, CallArgs& a) -> Value {
        std::vector<Value*> tmp;
        tmp.reserve(a.pos.size() + a.kw.size());
        for (auto& x : a.pos) tmp.push_back(new Value(x));
        for (auto& [k, x] : a.kw) tmp.push_back(new Value(x));
        LaxValue* ret = fn((LaxVM*)&vm2, (LaxValue**)tmp.data(), (int)tmp.size(), userdata);
        for (auto* p : tmp) delete (Value*)p;
        if (ret) {
            Value* rv = (Value*)ret;
            Value out = std::move(*rv);
            delete rv;
            return out;
        }
        return Value();
    };
    Value f = v->makeNative(name ? name : "ext_fn", wrapper);
    if (mod) {
        mod->setGlobal(name ? name : "ext_fn", f);
    } else {
        v->builtins.set(internUid(name ? name : "ext_fn"), f);
    }
    // ffi.load 捕获：记录本次 dlopen 注册的函数（含 module 名前缀），
    // 由 ffi.load 收进返回的模块对象。值语义拷贝，引用计数安全。
    if (lax::g_ffiCapture.active) {
        std::string key = name ? name : "ext_fn";
        if (module && *module) key = std::string(module) + "." + key;
        lax::g_ffiCapture.funcs.emplace_back(std::move(key), f);
    }
}

// 全局注册指令（由 xen 统一管理）：记录 name → 扩展 .so，
// 之后 `xen <name> [args]` 会加载该 .so 并调用 lax_cmd_main。
// 当前加载中的 .so 路径由 loadExtension 设置。
void lax_register_command(LaxVM* vm, const char* name, const char* help,
                          LaxCommandFn fn, void* userdata) {
    (void)vm; (void)fn; (void)userdata;
    if (!name || !*name) return;
    lax::registerGlobalCommand(name, help ? help : "", lax::g_currentExtPath);
}

// ---------------------------------------------------------------- ABI 3：全局指令管理
// 注册表 = $X_HOME/cmds.json（C++ 扩展指令与 x-lang 的 xen_cmd 脚本指令同表）。
// 遍历协议：先调 lax_command_count()，再用 lax_command_name_at(i) 等按下标取。
int lax_command_count(void) {
    refreshCmdSnapshot();
    return (int)g_cmdSnap.size();
}
const char* lax_command_name_at(int i) {
    const CmdEntry* e = cmdSnapAt(i);
    return e ? e->name.c_str() : "";
}
const char* lax_command_help_at(int i) {
    const CmdEntry* e = cmdSnapAt(i);
    return e ? e->help.c_str() : "";
}
const char* lax_command_kind_at(int i) {
    const CmdEntry* e = cmdSnapAt(i);
    return e ? e->kind.c_str() : "";
}
const char* lax_command_path_at(int i) {
    const CmdEntry* e = cmdSnapAt(i);
    if (!e) return "";
    return e->kind == "script" ? e->script.c_str() : e->so.c_str();
}
int lax_command_exists(const char* name) {
    if (!name || !*name) return 0;
    return cmdsExists(name) ? 1 : 0;
}
int lax_command_remove(const char* name) {
    if (!name || !*name) return 0;
    std::string err;
    return cmdsRemove(name, &err) ? 1 : 0;
}

} // extern "C"

// ---------------------------------------------------------------- dlopen 加载
namespace lax {

// 注入给扩展的 API 函数指针表。函数指针指向本模块里的 extern "C" 实现，
// 进程生命周期内有效。静态链接时扩展 .so 不再引用这些符号，因此无需宿主
// 导出动态符号表即可加载（解决 "undefined symbol: lax_value_int"）。
static LaxApi g_extApi = {
    &lax_value_none,
    &lax_value_int,
    &lax_value_float,
    &lax_value_bool,
    &lax_value_string,
    &lax_value_string_len,
    &lax_value_type,
    &lax_value_as_int,
    &lax_value_as_float,
    &lax_value_truthy,
    &lax_value_string_data,
    &lax_value_type_name,
    &lax_register_function,
    &lax_register_command,
    // ABI 2：容器构造
    &lax_value_list,
    &lax_value_dict,
    &lax_value_tuple,
    &lax_value_set,
    &lax_value_bytes,
    // list
    &lax_list_len,
    &lax_list_get,
    &lax_list_append,
    // dict
    &lax_dict_len,
    &lax_dict_get,
    &lax_dict_set,
    &lax_dict_keys,
    // tuple
    &lax_tuple_len,
    &lax_tuple_get,
    // set
    &lax_set_len,
    &lax_set_contains,
    &lax_set_add,
    // bytes
    &lax_bytes_len,
    &lax_bytes_data,
    // 类型谓词
    &lax_is_none,
    &lax_is_bool,
    &lax_is_int,
    &lax_is_float,
    &lax_is_string,
    &lax_is_callable,
    // 调用 / 迭代 / 异常 / 引用
    &lax_call,
    &lax_value_iter,
    &lax_iter_next,
    &lax_raise,
    &lax_value_incref,
    &lax_value_release,
    // JSON
    &lax_value_from_json,
    &lax_value_to_json,
    // ABI 3：全局指令管理
    &lax_command_count,
    &lax_command_name_at,
    &lax_command_help_at,
    &lax_command_kind_at,
    &lax_command_path_at,
    &lax_command_exists,
    &lax_command_remove
};

void VM::loadExtension(const std::string& path) {
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* err = dlerror();
        throw RuntimeError(strfmt("扩展加载失败: ", path, " - ", err ? err : "未知错误"));
    }
    // 新 ABI：把 API 表注入扩展。老扩展没有 lax_set_api 则跳过，保持兼容。
    using SetApiFn = void (*)(LaxApi*);
    if (auto setApi = (SetApiFn)dlsym(handle, "lax_set_api")) {
        setApi(&g_extApi);
    }
    using RegFn = void (*)(LaxVM*);
    auto reg = (RegFn)dlsym(handle, "lax_extension_register");
    if (!reg) {
        dlclose(handle);
        throw RuntimeError(strfmt("扩展缺少 lax_extension_register 入口: ", path));
    }
    g_currentExtPath = path;   // register_command 记录全局指令时使用
    reg((LaxVM*)this);
    g_currentExtPath.clear();
    extHandles.push_back(handle);
}

// 从 IR 内嵌的扩展字节加载（build 产物）
void VM::loadEmbeddedExtensions(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& exts) {
    for (auto& [name, bytes] : exts) {
        if (bytes.empty()) continue;
        char tmpl[] = "/tmp/lax_ext_XXXXXX.so";
        int fd = mkstemps(tmpl, 3);
        if (fd < 0) throw RuntimeError("无法创建临时扩展文件");
        size_t off = 0;
        while (off < bytes.size()) {
            ssize_t n = write(fd, bytes.data() + off, bytes.size() - off);
            if (n <= 0) { close(fd); throw RuntimeError("写入扩展失败"); }
            off += (size_t)n;
        }
        close(fd);
        try {
            loadExtension(tmpl);
        } catch (...) {
            unlink(tmpl);
            throw;
        }
        unlink(tmpl);   // dlopen 后可删除（映射仍有效）
    }
}

// ---------------------------------------------------------------- 全局注册指令
// 由 xen 统一管理：写 ~/.x/cmds.json（name → {so, help}），.so 复制到 ~/.x/cmds/。
void registerGlobalCommand(const std::string& name, const std::string& help,
                           const std::string& soPath) {
    if (name.empty() || soPath.empty()) return;
    // 注册表的读写统一在 cmds.cpp（$X_HOME/cmds.json）：
    // C++ 扩展指令与 x-lang 的 xen_cmd 脚本指令同表。
    // .so 的复制走原子替换（临时文件 + rename），不原地截断 ——
    // 派发 xen <name> 时扩展会再次注册，此时源就是正被 dlopen 映射的
    // cmds/<name>.so，截断重写会破坏映射（SIGSEGV）。
    std::string err;
    cmdsRegisterSo(name, soPath, help, &err);
}

// 扩展 CLI 指令派发：加载 .so → 注入 API → 初始化注册表 → 调 lax_cmd_main
int runExtCommand(VM& vm, const std::string& soPath, int argc, const char** argv) {
    void* handle = dlopen(soPath.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* e = dlerror();
        throw RuntimeError(strfmt("扩展加载失败: ", soPath, " - ", e ? e : "未知错误"));
    }
    // 先把符号一次性解析完（注册代码会分配/构造，避开之后再 dlsym 的路径）
    auto setApi = (void (*)(LaxApi*))dlsym(handle, "lax_set_api");
    auto reg = (void (*)(LaxVM*))dlsym(handle, "lax_extension_register");
    using CmdFn = int (*)(LaxVM*, int, const char**);
    auto cmd = (CmdFn)dlsym(handle, "lax_cmd_main");
    if (!cmd) {
        dlclose(handle);
        throw RuntimeError(strfmt("扩展缺少 lax_cmd_main 入口: ", soPath));
    }
    if (setApi) setApi(&g_extApi);
    if (reg) {
        g_currentExtPath = soPath;
        reg((LaxVM*)&vm);
        g_currentExtPath.clear();
    }
    int rc = cmd((LaxVM*)&vm, argc, argv);
    // 不 dlclose：扩展注册的函数对象仍可能被 VM 引用（析构时也不该卸载代码段）
    return rc;
}

// ---------------------------------------------------------------- ffi 模块
// 轻量动态链接：运行时 dlopen 任意 ABI2 .so，把导出函数作为可调用对象返回。
// 与 import 原生包的区别：ffi.load 面向任意路径的 .so，不要求先 xen add，
// 也不需要 x.mod.json；适合插件、即时编译产物（如 tcc 包编译出的 .so）。
ModuleObj* createFfiModule(VM& vm) {
    auto* m = new ModuleObj("ffi");

    // ffi.load(path) -> ModuleObj（函数容器）
    vm.registerBuiltinInModule(m, "load", [](VM& v, CallArgs& a) -> Value {
        if (a.pos.empty())
            v.runtimeError("ffi.load: 需要 .so 路径");
        std::string path = strValue(a.pos[0]);
        if (path.empty())
            v.runtimeError("ffi.load: 路径不能为空");

        // 相对路径按当前工作目录解析为绝对路径（dlopen 对不含 '/' 的名字会去系统库路径找）
        std::string full = path;
        if (path.find('/') == std::string::npos) {
            char cwd[4096];
            if (getcwd(cwd, sizeof cwd)) full = std::string(cwd) + "/" + path;
        }

        // 激活捕获器后加载；无论成功失败都复位（thread_local 异常安全）
        struct Guard {
            FfiCapture& cap;
            ~Guard() { cap.active = false; cap.funcs.clear(); }
        } guard{g_ffiCapture};
        g_ffiCapture.funcs.clear();
        g_ffiCapture.active = true;
        v.loadExtension(full);            // dlopen + 注入 API + lax_extension_register
        g_ffiCapture.active = false;      // guard 会再清一次 func 列表

        auto* lib = new ModuleObj(path);
        for (auto& [key, fn] : g_ffiCapture.funcs) {
            lib->setGlobal(key, fn);       // "module.name" 形式
            auto dot = key.rfind('.');
            if (dot != std::string::npos)
                lib->setGlobal(key.substr(dot + 1), fn);  // 纯名，方便直接调用
        }
        lib->setGlobal("__path__", Value(new StrObj(full)));
        return Value(lib);
    });

    // ffi.loaded() -> list[str]：已 dlopen 的扩展路径（含 import 加载的原生包）
    vm.registerBuiltinInModule(m, "loaded", [](VM& v, CallArgs&) -> Value {
        // 路径不随句柄保存，这里返回数量语义的字符串列表由 extHandles 大小占位，
        // 主要给调试用；真实路径见各模块 __path__。
        auto* lst = new ListObj();
        for (size_t i = 0; i < v.extHandles.size(); ++i)
            lst->items.push_back(Value(new StrObj(strfmt("#", (int64_t)i))));
        return Value(lst);
    });

    return m;
}

// build/pack 时写入临时目录的 abi.h / abi2.h 文本（单一数据源：src/abi.h、src/abi2.h）。
// 扩展不引用宿主符号；VM 加载时注入函数指针表。
const char* embeddedAbiHeader() {
    return R"LAXABI(// abi.h - x-lang 扩展 ABI 2（稳定 C 接口，支持用 C/C++ 对 .x 扩展）
//
// 扩展通过「函数指针表」与 VM 通信：扩展源码保持老式写法（lax_value_int 等），
// abi.h 用宏把这些名字重定向到 VM 加载时注入的函数指针表。因此扩展 .so 不引用
// 宿主程序的任何符号 —— 静态链接的 lax 也能 dlopen 加载扩展。
//
// ABI 1（v1）：标量构造与读取（表前 14 项，布局永久固定）。
// ABI 2（v2）：追加容器/字节/可调用类型、类型谓词、调用回调、迭代、异常与 JSON。
// ABI 3（v3）：追加全局指令管理（注册表列举 / 查询 / 移除）。
//             所有新增字段追加在 LaxApi 末尾，v1/v2 扩展只访问前缀，二进制兼容。
//
//   #include "abi.h"
//   static LaxValue* my_fn(LaxVM* vm, LaxValue** args, int argc, void* ud) {
//       return lax_value_int(42);
//   }
//   extern "C" void lax_extension_register(LaxVM* vm) {
//       lax_register_function(vm, "mymod", "answer", my_fn, NULL);
//   }
//
// 编译：g++ -shared -fPIC -O2 -std=c++17 -I<abi目录> -o mymod.so mymod.cpp
#pragma once
#include <stdint.h>

#define LAX_ABI_VERSION 3

#ifdef __cplusplus
extern "C" {
#endif

// 不透明句柄
typedef struct LaxVM LaxVM;
typedef struct LaxValue LaxValue;

// 值类型标签（与运行时标签一致；v1 只用前 5 个）
enum {
    LAX_T_NONE  = 0,
    LAX_T_BOOL  = 1,
    LAX_T_INT   = 2,
    LAX_T_FLOAT = 3,
    LAX_T_OBJ   = 4,   // 字符串等对象（v1）
    // ABI 2 精确标签
    LAX_T_LIST  = 5,
    LAX_T_DICT  = 6,
    LAX_T_TUPLE = 7,
    LAX_T_SET   = 8,
    LAX_T_BYTES = 9,
    LAX_T_FUNC  = 10
};

// 扩展函数签名：args 为位置参数数组（VM 拥有，只读）；
// 返回值：若返回非 NULL，VM 接管该值（转移引用）；返回 NULL 表示 None。
typedef LaxValue* (*LaxNativeFn)(LaxVM* vm, LaxValue** args, int argc, void* userdata);

// 扩展 CLI 指令签名（xen <name> 派发）。返回进程退出码。
typedef int (*LaxCommandFn)(LaxVM* vm, int argc, const char** argv, void* userdata);

// ---- API 函数指针表 ----
// VM 加载扩展时通过 dlsym("lax_set_api") 把自己的 API 表注入进来。
typedef struct LaxApi {
    // ===== ABI 1：前 14 项，布局永久固定 =====
    LaxValue* (*value_none)(void);
    LaxValue* (*value_int)(int64_t v);
    LaxValue* (*value_float)(double v);
    LaxValue* (*value_bool)(int v);
    LaxValue* (*value_string)(const char* s);
    LaxValue* (*value_string_len)(const char* s, int len);
    int (*value_type)(LaxValue* v);
    int64_t (*value_as_int)(LaxValue* v);
    double (*value_as_float)(LaxValue* v);
    int (*value_truthy)(LaxValue* v);
    const char* (*value_string_data)(LaxValue* v, int* len);
    const char* (*value_type_name)(LaxValue* v);
    void (*register_function)(LaxVM* vm, const char* module, const char* name,
                              LaxNativeFn fn, void* userdata);
    void (*register_command)(LaxVM* vm, const char* name, const char* help,
                             LaxCommandFn fn, void* userdata);
    // ===== ABI 2：追加，v1 前缀不变 =====
    // 容器构造
    LaxValue* (*value_list)(void);
    LaxValue* (*value_dict)(void);
    LaxValue* (*value_tuple)(LaxValue** items, int n);
    LaxValue* (*value_set)(void);
    LaxValue* (*value_bytes)(const uint8_t* data, int len);
    // 容器读取（get 返回新引用，调用方用 value_release 释放；缺失返回 NULL）
    int (*list_len)(LaxValue* v);
    LaxValue* (*list_get)(LaxValue* v, int i);
    void (*list_append)(LaxValue* v, LaxValue* item);        // 接管 item
    int (*dict_len)(LaxValue* v);
    LaxValue* (*dict_get)(LaxValue* v, const char* key);     // 新引用 / NULL
    void (*dict_set)(LaxValue* v, const char* key, LaxValue* val); // 接管 val
    LaxValue* (*dict_keys)(LaxValue* v);                     // 新引用：字符串 list
    int (*tuple_len)(LaxValue* v);
    LaxValue* (*tuple_get)(LaxValue* v, int i);              // 新引用
    int (*set_len)(LaxValue* v);
    int (*set_contains)(LaxValue* v, LaxValue* item);
    void (*set_add)(LaxValue* v, LaxValue* item);            // 接管 item
    int (*bytes_len)(LaxValue* v);
    const uint8_t* (*bytes_data)(LaxValue* v, int* len);     // 借用，生命周期随 v
    // 类型谓词
    int (*is_none)(LaxValue* v);
    int (*is_bool)(LaxValue* v);
    int (*is_int)(LaxValue* v);
    int (*is_float)(LaxValue* v);
    int (*is_string)(LaxValue* v);
    int (*is_callable)(LaxValue* v);
    // 调用回调与迭代扩展点
    // call: 调用一个 x 函数/可调用对象，返回新值；失败返回 NULL 并置 err（可 NULL）
    LaxValue* (*call)(LaxVM* vm, LaxValue* fn, LaxValue** args, int argc, const char** err);
    // value_iter: 为可迭代对象创建迭代器（新引用，调用方 release）；失败返回 NULL
    LaxValue* (*value_iter)(LaxVM* vm, LaxValue* iterable);
    // iter_next: 推进一步；iter 为 value_iter 返回的迭代器（内部游标就地推进）；
    //           返回新引用，调用方释放；迭代结束返回 NULL
    LaxValue* (*iter_next)(LaxVM* vm, LaxValue* iter, const char** err);
    // 异常扩展点：在 x 侧抛出 RuntimeError（调用后不应继续返回）
    void (*raise)(LaxVM* vm, const char* type, const char* message);
    // 引用管理：扩展长期持有某值时 incref，释放时 decref
    void (*value_incref)(LaxValue* v);
    void (*value_release)(LaxValue* v);
    // JSON
    LaxValue* (*value_from_json)(const char* s, int len);    // JSON 文本 → Value
    const char* (*value_to_json)(LaxValue* v, int* len);     // Value → JSON 文本（线程局部缓冲）
    // ===== ABI 3：全局指令管理 =====
    // 注册表 = $X_HOME/cmds.json（C++ 扩展指令与 x-lang 的 xen_cmd 脚本指令同表）。
    // 遍历协议：先调 command_count()，再用 command_name_at(i) 等按下标取。
    // 返回的字符串在下一次 command_count() 之前有效（线程局部快照）。
    int (*command_count)(void);                       // 已注册指令数
    const char* (*command_name_at)(int i);            // 第 i 条的指令名
    const char* (*command_help_at)(int i);            // 第 i 条的说明
    const char* (*command_kind_at)(int i);            // "so"（C++ 扩展）/ "script"（x-lang 脚本）
    const char* (*command_path_at)(int i);            // .so 路径 / 脚本路径
    int (*command_exists)(const char* name);          // 是否已注册
    int (*command_remove)(const char* name);          // 移除一条（1 成功 / 0 不存在）
} LaxApi;

// 宿主（实现这些 API 的 VM 侧代码）在 include 前定义 LAX_ABI_HOST，
// 以关闭下面的重定向宏，保留真实函数声明/定义。扩展侧默认启用重定向。
#ifndef LAX_ABI_HOST
#ifdef __cplusplus
#if defined(__GNUC__)
#define LAX_USED __attribute__((used))
#else
#define LAX_USED
#endif
// 扩展持有的 API 表指针；VM 通过 lax_set_api 注入。
inline LAX_USED LaxApi* lax_api = nullptr;
inline LAX_USED void lax_set_api(LaxApi* api) { lax_api = api; }
#endif

// ---- 兼容宏：自由函数名重定向到函数指针表 ----
#define lax_value_none         (lax_api->value_none)
#define lax_value_int          (lax_api->value_int)
#define lax_value_float        (lax_api->value_float)
#define lax_value_bool         (lax_api->value_bool)
#define lax_value_string       (lax_api->value_string)
#define lax_value_string_len   (lax_api->value_string_len)
#define lax_value_type         (lax_api->value_type)
#define lax_value_as_int       (lax_api->value_as_int)
#define lax_value_as_float     (lax_api->value_as_float)
#define lax_value_truthy       (lax_api->value_truthy)
#define lax_value_string_data  (lax_api->value_string_data)
#define lax_value_type_name    (lax_api->value_type_name)
#define lax_register_function  (lax_api->register_function)
#define lax_register_command   (lax_api->register_command)
// ABI 2
#define lax_value_list         (lax_api->value_list)
#define lax_value_dict         (lax_api->value_dict)
#define lax_value_tuple        (lax_api->value_tuple)
#define lax_value_set          (lax_api->value_set)
#define lax_value_bytes        (lax_api->value_bytes)
#define lax_list_len           (lax_api->list_len)
#define lax_list_get           (lax_api->list_get)
#define lax_list_append        (lax_api->list_append)
#define lax_dict_len           (lax_api->dict_len)
#define lax_dict_get           (lax_api->dict_get)
#define lax_dict_set           (lax_api->dict_set)
#define lax_dict_keys          (lax_api->dict_keys)
#define lax_tuple_len          (lax_api->tuple_len)
#define lax_tuple_get          (lax_api->tuple_get)
#define lax_set_len            (lax_api->set_len)
#define lax_set_contains       (lax_api->set_contains)
#define lax_set_add            (lax_api->set_add)
#define lax_bytes_len          (lax_api->bytes_len)
#define lax_bytes_data         (lax_api->bytes_data)
#define lax_is_none            (lax_api->is_none)
#define lax_is_bool            (lax_api->is_bool)
#define lax_is_int             (lax_api->is_int)
#define lax_is_float           (lax_api->is_float)
#define lax_is_string          (lax_api->is_string)
#define lax_is_callable        (lax_api->is_callable)
#define lax_call               (lax_api->call)
#define lax_value_iter         (lax_api->value_iter)
#define lax_iter_next          (lax_api->iter_next)
#define lax_raise              (lax_api->raise)
#define lax_value_incref       (lax_api->value_incref)
#define lax_value_release      (lax_api->value_release)
#define lax_value_from_json    (lax_api->value_from_json)
#define lax_value_to_json      (lax_api->value_to_json)
// ABI 3
#define lax_command_count      (lax_api->command_count)
#define lax_command_name_at    (lax_api->command_name_at)
#define lax_command_help_at    (lax_api->command_help_at)
#define lax_command_kind_at    (lax_api->command_kind_at)
#define lax_command_path_at    (lax_api->command_path_at)
#define lax_command_exists     (lax_api->command_exists)
#define lax_command_remove     (lax_api->command_remove)
#endif // !LAX_ABI_HOST

// ---- 扩展入口（每个扩展必须导出）----
// extern "C" void lax_extension_register(LaxVM* vm);

#ifdef __cplusplus
} // extern "C"
#endif
)LAXABI";
}
const char* embeddedAbi2Header() {
    return R"LAXABI2(// abi2.h - x-lang 扩展 ABI 2 高层助手：一键导出普通 C++ 函数
//
// 目标：写普通 C++ 函数，无需手写 LaxValue* 包装。编译器从 &fn 自动推导签名。
//
//   #include "abi2.h"
//   int add(int a, int b) { return a + b; }
//   std::string greet(std::string name) { return "hi " + name; }
//   extern "C" void lax_extension_register(LaxVM* vm) {
//       XEN_EXPORT_FN("mathx", add)
//       XEN_EXPORT_FN("mathx", greet)
//   }
//
// 纯 C++ 模块（x.mod.json: native:true, cpp:true）由 `xen pack` 自动扫描
// .c++/*.cpp 的顶层函数并生成上面的注册桩，用户连 lax_extension_register 都不写。
//
// 自动映射类型：
//   参数：整数 / 浮点 / bool / std::string / const char* / LaxValue*（原样，任意值/JSON）
//   返回：上述标量、std::string、const char*、LaxValue*、void
//   容器/JSON：用 LaxValue* 收发，配合 lax_list_get / lax_dict_get / lax_value_from_json。
#pragma once
#include "abi.h"

#ifdef __cplusplus
#include <string>
#include <type_traits>
#include <utility>

namespace XenABI {

// ---- 参数转换：LaxValue* → C++ 值（模板特化，规避整数类型别名冲突）----
template <class T> struct From;
template <> struct From<bool>    { static bool    get(LaxValue* v) { return lax_value_truthy(v) != 0; } };
template <> struct From<float>  { static float   get(LaxValue* v) { return (float)lax_value_as_float(v); } };
template <> struct From<double> { static double  get(LaxValue* v) { return lax_value_as_float(v); } };
template <> struct From<std::string> {
    static std::string get(LaxValue* v) {
        int len = 0; const char* p = lax_value_string_data(v, &len);
        return std::string(p ? p : "", len < 0 ? 0 : (size_t)len);
    }
};
template <> struct From<const char*> {
    static const char* get(LaxValue* v) {
        static thread_local std::string buf;
        int len = 0; const char* p = lax_value_string_data(v, &len);
        buf = std::string(p ? p : "", len < 0 ? 0 : (size_t)len);
        return buf.c_str();
    }
};
template <> struct From<LaxValue*> { static LaxValue* get(LaxValue* v) { return v; } };
// 所有整型（含 int/long/int64_t/short 等别名）统一走整数转换
template <class T>
struct FromInt { static T get(LaxValue* v) { return (T)lax_value_as_int(v); } };
template <> struct From<int>          : FromInt<int> {};
template <> struct From<unsigned>     : FromInt<unsigned> {};
template <> struct From<long>          : FromInt<long> {};
template <> struct From<unsigned long> : FromInt<unsigned long> {};
template <> struct From<short>         : FromInt<short> {};
template <> struct From<unsigned short>: FromInt<unsigned short> {};

// ---- 返回转换：C++ 值 → 新建 LaxValue*（所有权交给 VM）----
template <class T> struct To { static LaxValue* put(T v) { return lax_value_int((int64_t)v); } };
template <> struct To<bool> { static LaxValue* put(bool v) { return lax_value_bool(v ? 1 : 0); } };
template <> struct To<double> { static LaxValue* put(double v) { return lax_value_float(v); } };
template <> struct To<float> { static LaxValue* put(float v) { return lax_value_float((double)v); } };
template <> struct To<std::string> {
    static LaxValue* put(const std::string& s) { return lax_value_string_len(s.c_str(), (int)s.size()); }
};
template <> struct To<const char*> { static LaxValue* put(const char* s) { return lax_value_string(s ? s : ""); } };
template <> struct To<LaxValue*> { static LaxValue* put(LaxValue* v) { return v; } };
// 移除引用/const 后取底层类型
template <class T> using Bare = typename std::remove_cv<typename std::remove_reference<T>::type>::type;

// ---- 通用包装：从函数指针类型推导参数/返回 ----
template <class T> T argAt(LaxValue** args, int argc, size_t i) {
    if (i >= (size_t)argc) return From<Bare<T>>::get(nullptr);
    return From<Bare<T>>::get(args[i]);
}

// 调用辅助：R fn(Args...) —— 参数全部来自 x 调用
template <class R, class... Args, size_t... I>
LaxValue* invokePlain(R (*fn)(Args...), LaxVM*, LaxValue** args, int argc, std::index_sequence<I...>) {
    if constexpr (std::is_void_v<R>) {
        fn(argAt<Args>(args, argc, I)...);
        return nullptr;
    } else {
        return To<Bare<R>>::put(fn(argAt<Args>(args, argc, I)...));
    }
}
// 调用辅助：R fn(LaxVM*, Args...) —— 首参注入 VM，其余来自 x 调用
template <class R, class... Args, size_t... I>
LaxValue* invokeVm(R (*fn)(LaxVM*, Args...), LaxVM* vm, LaxValue** args, int argc, std::index_sequence<I...>) {
    if constexpr (std::is_void_v<R>) {
        fn(vm, argAt<Args>(args, argc, I)...);
        return nullptr;
    } else {
        return To<Bare<R>>::put(fn(vm, argAt<Args>(args, argc, I)...));
    }
}

// 包装器工厂：按函数首参是否为 LaxVM* 分派（部分特化，vm 版更特化）
template <class F> struct WrapperMaker;
template <class R, class... Args>
struct WrapperMaker<R (*)(Args...)> {
    static LaxNativeFn make(R (*fn)(Args...)) {
        (void)fn;
        return [](LaxVM* vm, LaxValue** args, int argc, void* ud) -> LaxValue* {
            return invokePlain((R (*)(Args...))ud, vm, args, argc, std::index_sequence_for<Args...>{});
        };
    }
};
template <class R, class... Args>
struct WrapperMaker<R (*)(LaxVM*, Args...)> {
    static LaxNativeFn make(R (*fn)(LaxVM*, Args...)) {
        (void)fn;
        return [](LaxVM* vm, LaxValue** args, int argc, void* ud) -> LaxValue* {
            return invokeVm((R (*)(LaxVM*, Args...))ud, vm, args, argc, std::index_sequence_for<Args...>{});
        };
    }
};

// 注册一个普通函数到模块（module 为空串 → 全局函数）
template <class R, class... Args>
void exportFn(LaxVM* vm, const char* module, const char* name, R (*fn)(Args...)) {
    lax_register_function(vm, module, name, WrapperMaker<R (*)(Args...)>::make(fn), (void*)fn);
}

} // namespace XenABI

// 显式导出一个普通函数（在函数所在 TU 的 lax_extension_register 内调用）
#define XEN_EXPORT_FN(module, name) \
    XenABI::exportFn(vm, (module), #name, &name);

#endif // __cplusplus
)LAXABI2";
}

} // namespace lax
