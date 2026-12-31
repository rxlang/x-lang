// stdlib.cpp - 满血标准库（单文件 C++ 库包装）
// ---------------------------------------------------------------------------
// 用 header-only 单文件库快速包装出功能完整的内置模块：
//   - nlohmann/json v3.11.3  → json（缩进/sort_keys/ensure_ascii/文件 load/dump）
//   - xhash.h（自写单文件）   → hashlib / base64 / binascii（MD5/SHA1/SHA256/SHA512/CRC32）
//   - C++17 标准库           → math / random / os / time / struct / csv / pathlib /
//                              collections / itertools / functools / statistics /
//                              heapq / bisect / string / textwrap / datetime / shutil
// 设计约束：不改动 ObjType 枚举与 VM 分派（保持 JIT 无关）；「类」式模块用
// InstanceObj + 方法闭包捕获 shared_ptr 状态实现，避免 self 注入歧义与循环引用。
#include "vm.h"
#include "obj.h"
#include <nlohmann/json.hpp>
#include "xhash.h"
#include <cmath>
#include <chrono>
#include <random>
#include <algorithm>
#include <numeric>
#include <functional>
#include <sstream>
#include <iomanip>
#include <cctype>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <fstream>
#include <sys/statvfs.h>

namespace lax {

using json = nlohmann::json;
using ojson = nlohmann::ordered_json;

// ===========================================================================
// 通用辅助
// ===========================================================================
static void setMod(ModuleObj* m, const std::string& k, const Value& v) { m->setGlobal(k, v); }

static double num(const Value& v) {
    if (v.isInt()) return (double)v.u.i;
    if (v.isFloat()) return v.u.d;
    if (v.isBool()) return v.u.b ? 1.0 : 0.0;
    return 0.0;
}
static Value listOf(std::vector<Value> items) {
    auto* l = new ListObj();
    l->items = std::move(items);
    return Value(l);
}
static Value arg(CallArgs& a, int idx, const char* name, Value def = Value()) {
    return a.get(name, idx, def);
}
// 收集任意可迭代 Value（复用 VM 迭代器协议）
static std::vector<Value> collect(VM& vm, const Value& v) {
    std::vector<Value> out;
    Value it = makeIterator(vm, v);
    Value x; bool has = false;
    while (iterNext(vm, it, x, has)) out.push_back(x);
    return out;
}
// 比较两值：-1/0/1（复用语言比较语义）
static int cmpValues(VM& vm, const Value& x, const Value& y) {
    Value o;
    if (compareOpValues(OP_COMPARE_LT, x, y, o, vm) && truthy(o)) return -1;
    if (compareOpValues(OP_COMPARE_GT, x, y, o, vm) && truthy(o)) return 1;
    return 0;
}
// 相等（复用语言 == 语义）
static bool eqValues(VM& vm, const Value& x, const Value& y) {
    Value o;
    return compareOpValues(OP_COMPARE_EQ, x, y, o, vm) && truthy(o);
}

// 建一个带 native 方法表的 ClassObj 单例（进程级），用于实例 type() 显示
struct NativeClass {
    ClassObj* cls;
    explicit NativeClass(const char* name) {
        cls = new ClassObj();
        cls->name = name;
        cls->isBuiltin = true;
    }
};

// ===========================================================================
// 模块前置声明
// ===========================================================================
static ModuleObj* modJson(VM&);
static ModuleObj* modBase64(VM&);
static ModuleObj* modBinascii(VM&);
static ModuleObj* modHashlib(VM&);
static ModuleObj* modUuid(VM&);
static ModuleObj* modUrllib(VM&);
static ModuleObj* modUrllibParse(VM&);
static ModuleObj* modMath(VM&);
static ModuleObj* modRandom(VM&);
static ModuleObj* modTime(VM&);
static ModuleObj* modOs(VM&);
static ModuleObj* modOsPath(VM&);
static ModuleObj* modStruct(VM&);
static ModuleObj* modCsv(VM&);
static ModuleObj* modPathlib(VM&);
static ModuleObj* modCollections(VM&);
static ModuleObj* modItertools(VM&);
static ModuleObj* modFunctools(VM&);
static ModuleObj* modStatistics(VM&);
static ModuleObj* modHeapq(VM&);
static ModuleObj* modBisect(VM&);
static ModuleObj* modString(VM&);
static ModuleObj* modTextwrap(VM&);
static ModuleObj* modDatetime(VM&);
static ModuleObj* modShutil(VM&);
// system 模块提供的 popen 实现（os.popen 为其别名）
NativeFunction systemPopenFunction();
NativeFunction systemSystemFunction();
// 内部辅助（定义在模块实现后，前置声明以便互相调用）
static Value modTextwrapWrapHelper(VM& vm, CallArgs& a);
static Value modShutilCopyHelper(VM& vm, CallArgs& a);

// ===========================================================================
// Value <-> nlohmann json（保序 ordered_json 输出，loads 用普通 json）
// ===========================================================================
static ojson valueToJson(const Value& v, int depth = 0) {
    if (depth > 128) return nullptr;
    if (v.isNone()) return nullptr;
    if (v.isBool()) return v.u.b;
    if (v.isInt()) return v.u.i;
    if (v.isFloat()) return v.u.d;
    if (v.isObj()) {
        Obj* o = v.u.obj;
        switch (o->type) {
            case ObjType::Str: return ojson(v.as<StrObj>()->s);
            case ObjType::List: {
                ojson j = ojson::array();
                for (auto& x : v.as<ListObj>()->items) j.push_back(valueToJson(x, depth + 1));
                return j;
            }
            case ObjType::Tuple: {
                ojson j = ojson::array();
                for (auto& x : v.as<TupleObj>()->items) j.push_back(valueToJson(x, depth + 1));
                return j;
            }
            case ObjType::Set: {
                ojson j = ojson::array();
                for (auto& x : v.as<SetObj>()->items) j.push_back(valueToJson(x, depth + 1));
                return j;
            }
            case ObjType::Dict: {
                ojson j = ojson::object();
                for (auto& [k, val] : v.as<DictObj>()->entries)
                    j[strValue(k)] = valueToJson(val, depth + 1);
                return j;
            }
            default: break;
        }
    }
    return ojson(strValue(v));
}
static Value jsonToValue(const json& j) {
    if (j.is_null()) return Value();
    if (j.is_boolean()) return Value(j.get<bool>());
    if (j.is_number_integer()) return Value((int64_t)j.get<int64_t>());
    if (j.is_number_unsigned()) return Value((int64_t)j.get<uint64_t>());
    if (j.is_number_float()) return Value(j.get<double>());
    if (j.is_string()) return Value(new StrObj(j.get<std::string>()));
    if (j.is_array()) {
        auto* l = new ListObj();
        for (auto& x : j) l->items.push_back(jsonToValue(x));
        return Value(l);
    }
    if (j.is_object()) {
        auto* d = new DictObj();
        for (auto it = j.begin(); it != j.end(); ++it)
            d->set(Value(new StrObj(it.key())), jsonToValue(it.value()));
        return Value(d);
    }
    return Value();
}

// ===========================================================================
// json
// ===========================================================================
// JSON 嵌套深度预检。
// nlohmann::json 的解析器对数组/对象是递归下降：10 万层嵌套的 "[[[[…" 会
// 直接把 C++ 栈打穿（SIGSEGV，且无法被脚本捕获）。Python 的 json 模块同样
// 会在这种情况抛 RecursionError，这里提前给出可读的 JSONDecodeError。
static void checkJsonDepth(const std::string& s, int maxDepth = 1000) {
    int depth = 0;
    bool inStr = false, esc = false;
    for (char c : s) {
        if (inStr) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; continue; }
        if (c == '[' || c == '{') {
            if (++depth > maxDepth)
                throw RuntimeError(strfmt("JSONDecodeError: 嵌套层数超过上限 ", maxDepth));
        } else if (c == ']' || c == '}') {
            if (depth > 0) depth--;
        }
    }
}

static ModuleObj* modJson(VM& vm) {
    auto* m = new ModuleObj("json");
    vm.registerBuiltinInModule(m, "dumps", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value(new StrObj("null"));
        ojson j = valueToJson(a.pos[0]);
        int indent = -1;
        bool ensureAscii = true;
        if (a.has("indent") && a.get("indent", 1).isInt()) indent = (int)a.get("indent", 1).u.i;
        else if (a.pos.size() >= 2 && a.pos[1].isInt()) indent = (int)a.pos[1].u.i;
        if (a.has("ensure_ascii")) ensureAscii = truthy(a.get("ensure_ascii", 2));
        char space = ' ';
        if (a.has("indent") && a.get("indent", 1).isObj() &&
            a.get("indent", 1).u.obj->type == ObjType::Str) {
            std::string sp = strValue(a.get("indent", 1));
            space = sp.empty() ? ' ' : sp[0];
        }
        std::string s = j.dump(indent, space, ensureAscii,
                               nlohmann::json::error_handler_t::replace);
        return Value(new StrObj(s));
    });
    vm.registerBuiltinInModule(m, "loads", [](VM&, CallArgs& a) -> Value {
        std::string s = strValue(arg(a, 0, "s"));
        checkJsonDepth(s);
        try {
            return jsonToValue(json::parse(s));
        } catch (std::exception& e) {
            throw RuntimeError(strfmt("JSONDecodeError: ", e.what()));
        }
    });
    vm.registerBuiltinInModule(m, "load", [](VM&, CallArgs& a) -> Value {
        Value f = arg(a, 0, "fp");
        std::string data;
        if (f.isObj() && f.u.obj->type == ObjType::File) {
            auto* fo = f.as<FileObj>();
            char buf[4096]; size_t n;
            while ((n = fread(buf, 1, sizeof buf, fo->fp)) > 0) data.append(buf, n);
        } else data = strValue(f);
        checkJsonDepth(data);
        try { return jsonToValue(json::parse(data)); }
        catch (std::exception& e) { throw RuntimeError(strfmt("JSONDecodeError: ", e.what())); }
    });
    vm.registerBuiltinInModule(m, "dump", [&vm](VM&, CallArgs& a) -> Value {
        Value obj = arg(a, 0, "obj");
        Value f = arg(a, 1, "fp");
        int indent = -1;
        if (a.has("indent") && a.get("indent", 2).isInt()) indent = (int)a.get("indent", 2).u.i;
        else if (a.pos.size() >= 3 && a.pos[2].isInt()) indent = (int)a.pos[2].u.i;
        std::string s = valueToJson(obj).dump(indent);
        if (f.isObj() && f.u.obj->type == ObjType::File) {
            auto* fo = f.as<FileObj>();
            fwrite(s.data(), 1, s.size(), fo->fp);
        } else {
            // 第二参数不是文件对象时，返回序列化字符串（便利用法）
            return Value(new StrObj(s));
        }
        return Value();
    });
    return m;
}

// ===========================================================================
// base64
// ===========================================================================
static ModuleObj* modBase64(VM& vm) {
    auto* m = new ModuleObj("base64");
    vm.registerBuiltinInModule(m, "b64encode", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::b64encode(strValue(arg(a, 0, "s"))))); });
    vm.registerBuiltinInModule(m, "b64decode", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::b64decode(strValue(arg(a, 0, "s"))))); });
    vm.registerBuiltinInModule(m, "urlsafe_b64encode", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::b64urlencode(strValue(arg(a, 0, "s"))))); });
    vm.registerBuiltinInModule(m, "urlsafe_b64decode", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::b64urldecode(strValue(arg(a, 0, "s"))))); });
    vm.registerBuiltinInModule(m, "b16encode", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::hexEncode(strValue(arg(a, 0, "s"))))); });
    vm.registerBuiltinInModule(m, "b16decode", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::hexDecode(strValue(arg(a, 0, "s"))))); });
    return m;
}

// ===========================================================================
// binascii
// ===========================================================================
static ModuleObj* modBinascii(VM& vm) {
    auto* m = new ModuleObj("binascii");
    vm.registerBuiltinInModule(m, "hexlify", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::hexEncode(strValue(arg(a, 0, "s"))))); });
    vm.registerBuiltinInModule(m, "unhexlify", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::hexDecode(strValue(arg(a, 0, "s"))))); });
    vm.registerBuiltinInModule(m, "crc32", [](VM&, CallArgs& a) -> Value {
        return Value((int64_t)(uint32_t)xhash::detail::crc32(strValue(arg(a, 0, "s")))); });
    return m;
}

// ===========================================================================
// hashlib —— 增量对象：h = hashlib.sha256(); h.update(x); h.hexdigest()
//   也支持一次性 hashlib.sha256(data).hexdigest()
// 状态用 shared_ptr<string> 存在闭包；实例方法由闭包捕获，无需 self 注入。
// ===========================================================================
enum HKind { H_MD5, H_SHA1, H_SHA256, H_SHA512 };
// hashlib 的输入按原始字节处理：str 取 UTF-8 内容，bytearray/bytes 直接取其字节，
// 避免把 bytearray 转成 "bytearray(b'...')" 调试串导致摘要错误。
static std::string hashInputBytes(const Value& v) {
    if (v.isObj() && v.u.obj->type == ObjType::ByteArray) {
        auto& d = v.as<ByteArrayObj>()->d;
        return std::string(d.begin(), d.end());
    }
    return strValue(v);
}
static std::string hashDigest(HKind kind, const std::string& s) {
    switch (kind) {
        case H_MD5:    { xhash::detail::MD5 h; h.update(s); return h.hexdigest(); }
        case H_SHA1:   { xhash::detail::SHA1 h; h.update(s); return h.hexdigest(); }
        case H_SHA256: { xhash::detail::SHA256 h; h.update(s); return h.hexdigest(); }
        case H_SHA512: { xhash::detail::SHA512 h; h.update(s); return h.hexdigest(); }
    }
    return "";
}
static Value makeHashObject(ClassObj* cls, HKind kind, const std::string& init) {
    auto* inst = new InstanceObj();
    inst->setClass(cls);
    auto state = std::make_shared<std::string>(init);
    auto digest = [kind, state]() { return hashDigest(kind, *state); };
    auto add = [&](const char* n, NativeFunction f) {
        auto* fn = new FuncObj(); fn->name = n; fn->native = std::move(f);
        inst->setAttr(internUid(n), Value(fn));
    };
    add("update", [state](VM&, CallArgs& a) -> Value {
        *state += hashInputBytes(arg(a, 0, "data")); return Value(); });
    add("hexdigest", [digest](VM&, CallArgs&) -> Value {
        return Value(new StrObj(digest())); });
    add("digest", [digest](VM&, CallArgs&) -> Value {
        return Value(new StrObj(xhash::detail::hexDecode(digest()))); });
    add("copy", [state, kind, cls](VM&, CallArgs&) -> Value {
        return makeHashObject(cls, kind, *state); });
    return Value(inst);
}
static ModuleObj* modHashlib(VM& vm) {
    auto* m = new ModuleObj("hashlib");
    static NativeClass md5c("md5"), sha1c("sha1"), sha256c("sha256"), sha512c("sha512");
    auto mk = [&](const char* n, HKind k, ClassObj* cls) {
        vm.registerBuiltinInModule(m, n, [k, cls](VM&, CallArgs& a) -> Value {
            std::string init = a.pos.empty() ? std::string() : hashInputBytes(a.pos[0]);
            return makeHashObject(cls, k, init);
        });
    };
    mk("md5", H_MD5, md5c.cls);
    mk("sha1", H_SHA1, sha1c.cls);
    mk("sha256", H_SHA256, sha256c.cls);
    mk("sha512", H_SHA512, sha512c.cls);
    // 便利：hashlib.sha256_hex(data) 直接返回十六进制串
    auto mkhex = [&](const char* n, HKind k) {
        vm.registerBuiltinInModule(m, n, [k](VM&, CallArgs& a) -> Value {
            return Value(new StrObj(hashDigest(k, hashInputBytes(arg(a, 0, "data"))))); });
    };
    mkhex("md5_hex", H_MD5);
    mkhex("sha1_hex", H_SHA1);
    mkhex("sha256_hex", H_SHA256);
    mkhex("sha512_hex", H_SHA512);
    setMod(m, "algorithms_available", listOf({
        Value(new StrObj("md5")), Value(new StrObj("sha1")),
        Value(new StrObj("sha256")), Value(new StrObj("sha512"))}));
    return m;
}

// ===========================================================================
// uuid
// ===========================================================================
static ModuleObj* modUuid(VM& vm) {
    auto* m = new ModuleObj("uuid");
    auto uuid4 = [](VM&, CallArgs&) -> Value {
        static std::mt19937_64 g(std::random_device{}());
        uint64_t a = g(), b = g();
        uint8_t by[16];
        for (int i = 0; i < 8; i++) by[i] = (a >> (i * 8)) & 0xff;
        for (int i = 0; i < 8; i++) by[8 + i] = (b >> (i * 8)) & 0xff;
        by[6] = (by[6] & 0x0f) | 0x40;   // version 4
        by[8] = (by[8] & 0x3f) | 0x80;   // variant
        char buf[37];
        snprintf(buf, sizeof buf,
            "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            by[0],by[1],by[2],by[3],by[4],by[5],by[6],by[7],
            by[8],by[9],by[10],by[11],by[12],by[13],by[14],by[15]);
        return Value(new StrObj(buf));
    };
    vm.registerBuiltinInModule(m, "uuid4", uuid4);
    vm.registerBuiltinInModule(m, "uuid1", uuid4);  // 简化（无 MAC/时间语义保证）
    vm.registerBuiltinInModule(m, "uuid5", [](VM&, CallArgs& a) -> Value {
        std::string ns = strValue(arg(a, 0, "ns")), name = strValue(arg(a, 1, "name"));
        std::string hex = hashDigest(H_SHA1, ns + name);
        std::string out = hex.substr(0,8)+"-"+hex.substr(8,4)+"-5"+hex.substr(13,3)
                          +"-a"+hex.substr(17,3)+"-"+hex.substr(20,12);
        return Value(new StrObj(out));
    });
    setMod(m, "NAMESPACE_DNS", Value(new StrObj("6ba7b810-9dad-11d1-80b4-00c04fd430c8")));
    setMod(m, "NAMESPACE_URL", Value(new StrObj("6ba7b811-9dad-11d1-80b4-00c04fd430c8")));
    return m;
}

// ===========================================================================
// urllib.parse
// ===========================================================================
// 百分号解码：plusAsSpace=true 时把 '+' 视作空格（表单编码）
static std::string pctDecode(const std::string& in, bool plusAsSpace) {
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '+' && plusAsSpace) { out += ' '; continue; }
        if (in[i] == '%' && i + 2 < in.size()) {
            int hi = hexVal(in[i + 1]), lo = hexVal(in[i + 2]);
            if (hi >= 0 && lo >= 0) { out += char((hi << 4) | lo); i += 2; continue; }
        }
        out += in[i];
    }
    return out;
}

static ModuleObj* modUrllibParse(VM& vm) {
    // 子模块 urllib.parse（父包 urllib 由 modUrllib 组装）
    auto* sub = new ModuleObj("urllib.parse");
    auto reg = [&](const char* n, NativeFunction f) { vm.registerBuiltinInModule(sub, n, f); };
    reg("quote", [](VM&, CallArgs& a) -> Value {
        // Python 语义：quote 用 %20 编码空格；urlEncode 产生的是 + （表单编码）
        std::string enc = xhash::detail::urlEncode(strValue(arg(a, 0, "s")));
        std::string out;
        for (char c : enc) {
            if (c == '+') out += "%20";
            else out += c;
        }
        return Value(new StrObj(out)); });
    reg("quote_plus", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(xhash::detail::urlEncode(strValue(arg(a, 0, "s"))))); });
    reg("unquote_plus", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(pctDecode(strValue(arg(a, 0, "s")), true))); });
    reg("unquote", [](VM&, CallArgs& a) -> Value {
        // Python 语义：unquote 不把 '+' 当空格（那是 unquote_plus）
        return Value(new StrObj(pctDecode(strValue(arg(a, 0, "s")), false))); });
    reg("urlencode", [](VM&, CallArgs& a) -> Value {
        Value d = arg(a, 0, "d");
        std::string out;
        if (d.isObj() && d.u.obj->type == ObjType::Dict) {
            bool first = true;
            for (auto& [k, v] : d.as<DictObj>()->entries) {
                if (!first) out += '&'; first = false;
                out += xhash::detail::urlEncode(strValue(k)) + "=" + xhash::detail::urlEncode(strValue(v));
            }
        }
        return Value(new StrObj(out));
    });
    return sub;
}

static ModuleObj* modUrllib(VM& vm) {
    // 父包 urllib：暴露 .parse 子模块；同时把函数平铺到顶层（from urllib import quote）
    auto* m = new ModuleObj("urllib");
    ModuleObj* sub = vm.builtinModule("urllib.parse");
    for (auto* n : {"quote", "quote_plus", "unquote_plus", "unquote", "urlencode"}) {
        Value f;
        if (sub->getGlobal(n, f)) setMod(m, n, f);
    }
    setMod(m, "parse", Value(sub));
    return m;
}

// ===========================================================================
// 入口（其余模块实现见 stdlib_extra.cpp 的原始声明弱链接）
// ===========================================================================
ModuleObj* createExtendedModule(VM& vm, const std::string& name) {
    if (name == "json") return modJson(vm);
    if (name == "base64") return modBase64(vm);
    if (name == "binascii") return modBinascii(vm);
    if (name == "hashlib") return modHashlib(vm);
    if (name == "uuid") return modUuid(vm);
    if (name == "urllib.parse") return modUrllibParse(vm);
    if (name == "urllib") return modUrllib(vm);
    if (name == "math") return modMath(vm);
    if (name == "random") return modRandom(vm);
    if (name == "time") return modTime(vm);
    if (name == "os") return modOs(vm);
    if (name == "os.path") return modOsPath(vm);
    if (name == "struct") return modStruct(vm);
    if (name == "csv") return modCsv(vm);
    if (name == "pathlib") return modPathlib(vm);
    if (name == "collections") return modCollections(vm);
    if (name == "itertools") return modItertools(vm);
    if (name == "functools") return modFunctools(vm);
    if (name == "statistics") return modStatistics(vm);
    if (name == "heapq") return modHeapq(vm);
    if (name == "bisect") return modBisect(vm);
    if (name == "string") return modString(vm);
    if (name == "textwrap") return modTextwrap(vm);
    if (name == "datetime") return modDatetime(vm);
    if (name == "shutil") return modShutil(vm);
    return nullptr;
}

// ===========================================================================
// math —— 全量数学函数 + 常量
// ===========================================================================
static ModuleObj* modMath(VM& vm) {
    auto* m = new ModuleObj("math");
    auto reg1 = [&](const char* n, double (*f)(double)) {
        vm.registerBuiltinInModule(m, n, [f](VM&, CallArgs& a) -> Value {
            return Value(f(num(arg(a, 0, "x", Value())))); });
    };
    reg1("sqrt", sqrt); reg1("sin", sin); reg1("cos", cos); reg1("tan", tan);
    reg1("asin", asin); reg1("acos", acos); reg1("atan", atan);
    reg1("sinh", sinh); reg1("cosh", cosh); reg1("tanh", tanh);
    reg1("asinh", asinh); reg1("acosh", acosh); reg1("atanh", atanh);
    reg1("log", log); reg1("log2", log2); reg1("log10", log10); reg1("exp", exp);
    reg1("fabs", fabs); reg1("ceil", ceil); reg1("floor", floor);
    reg1("erf", erf); reg1("erfc", erfc); reg1("lgamma", lgamma); reg1("tgamma", tgamma);
    vm.registerBuiltinInModule(m, "log1p", [](VM&, CallArgs& a) -> Value {
        return Value(log1p(num(arg(a, 0, "x")))); });
    vm.registerBuiltinInModule(m, "expm1", [](VM&, CallArgs& a) -> Value {
        return Value(expm1(num(arg(a, 0, "x")))); });
    vm.registerBuiltinInModule(m, "log", [](VM&, CallArgs& a) -> Value {
        double x = num(arg(a, 0, "x"));
        if (a.pos.size() >= 2) return Value(log(x) / log(num(a.pos[1])));
        return Value(log(x));
    });
    vm.registerBuiltinInModule(m, "pow", [](VM&, CallArgs& a) -> Value {
        return Value(pow(num(arg(a, 0, "x")), num(arg(a, 1, "y")))); });
    vm.registerBuiltinInModule(m, "atan2", [](VM&, CallArgs& a) -> Value {
        return Value(atan2(num(arg(a, 0, "y")), num(arg(a, 1, "x")))); });
    vm.registerBuiltinInModule(m, "hypot", [](VM&, CallArgs& a) -> Value {
        return Value(hypot(num(arg(a, 0, "x")), num(arg(a, 1, "y")))); });
    vm.registerBuiltinInModule(m, "fmod", [](VM&, CallArgs& a) -> Value {
        return Value(laxFmod(num(arg(a, 0, "x")), num(arg(a, 1, "y")))); });
    vm.registerBuiltinInModule(m, "trunc", [](VM&, CallArgs& a) -> Value {
        return Value((int64_t)trunc(num(arg(a, 0, "x")))); });
    vm.registerBuiltinInModule(m, "copysign", [](VM&, CallArgs& a) -> Value {
        return Value(copysign(num(arg(a, 0, "x")), num(arg(a, 1, "y")))); });
    vm.registerBuiltinInModule(m, "degrees", [](VM&, CallArgs& a) -> Value {
        return Value(num(arg(a, 0, "x")) * 180.0 / M_PI); });
    vm.registerBuiltinInModule(m, "radians", [](VM&, CallArgs& a) -> Value {
        return Value(num(arg(a, 0, "x")) * M_PI / 180.0); });
    vm.registerBuiltinInModule(m, "factorial", [](VM&, CallArgs& a) -> Value {
        int64_t n = (int64_t)num(arg(a, 0, "n"));
        if (n < 0) throw RuntimeError("factorial() 需要非负整数");
        long double r = 1; for (int64_t i = 2; i <= n; i++) r *= i;
        return Value((double)r); });
    vm.registerBuiltinInModule(m, "gcd", [](VM&, CallArgs& a) -> Value {
        // 先限幅再转 int64，并用无符号取绝对值（llabs(INT64_MIN) 是 UB）
        auto toAbs = [](const Value& v) -> uint64_t {
            double d = num(v);
            int64_t i = (d >= -9223372036854775808.0 && d < 9223372036854775808.0)
                            ? (int64_t)d : 0;
            return i < 0 ? (uint64_t)0 - (uint64_t)i : (uint64_t)i;
        };
        uint64_t x = toAbs(arg(a, 0, "x")), y = toAbs(arg(a, 1, "y"));
        return Value((int64_t)std::gcd(x, y)); });
    vm.registerBuiltinInModule(m, "lcm", [](VM&, CallArgs& a) -> Value {
        auto toAbs = [](const Value& v) -> uint64_t {
            double d = num(v);
            int64_t i = (d >= -9223372036854775808.0 && d < 9223372036854775808.0)
                            ? (int64_t)d : 0;
            return i < 0 ? (uint64_t)0 - (uint64_t)i : (uint64_t)i;
        };
        uint64_t x = toAbs(arg(a, 0, "x")), y = toAbs(arg(a, 1, "y"));
        if (!x || !y) return Value((int64_t)0);
        uint64_t g = std::gcd(x, y);
        return Value((int64_t)((x / g) * y)); });
    vm.registerBuiltinInModule(m, "prod", [&vm](VM&, CallArgs& a) -> Value {
        double r = 1; for (auto& x : collect(vm, arg(a, 0, "it"))) r *= num(x); return Value(r); });
    vm.registerBuiltinInModule(m, "fsum", [&vm](VM&, CallArgs& a) -> Value {
        double r = 0; for (auto& x : collect(vm, arg(a, 0, "it"))) r += num(x); return Value(r); });
    vm.registerBuiltinInModule(m, "isclose", [](VM&, CallArgs& a) -> Value {
        double x = num(arg(a, 0, "x")), y = num(arg(a, 1, "y"));
        double rel = a.pos.size() >= 2 && a.has("rel_tol") ? num(a.get("rel_tol", 2)) : 1e-9;
        double absT = a.has("abs_tol") ? num(a.get("abs_tol", 3)) : 0.0;
        return Value(fabs(x - y) <= fmax(rel * fmax(fabs(x), fabs(y)), absT)); });
    vm.registerBuiltinInModule(m, "isfinite", [](VM&, CallArgs& a) -> Value {
        return Value(std::isfinite(num(arg(a, 0, "x")))); });
    vm.registerBuiltinInModule(m, "isinf", [](VM&, CallArgs& a) -> Value {
        return Value(std::isinf(num(arg(a, 0, "x")))); });
    vm.registerBuiltinInModule(m, "isnan", [](VM&, CallArgs& a) -> Value {
        return Value(std::isnan(num(arg(a, 0, "x")))); });
    setMod(m, "pi", Value(M_PI));
    setMod(m, "e", Value(M_E));
    setMod(m, "tau", Value(2 * M_PI));
    setMod(m, "inf", Value(INFINITY));
    setMod(m, "nan", Value(NAN));
    return m;
}

// ===========================================================================
// random —— 全量随机数
// ===========================================================================
static int64_t rvInt(const Value& v) {
    if (v.isInt()) return v.u.i;
    if (v.isFloat()) {
        double d = v.u.d;
        if (!std::isfinite(d) || d < -9223372036854775808.0 || d >= 9223372036854775808.0)
            return 0;
        return (int64_t)d;
    }
    if (v.isBool()) return v.u.b ? 1 : 0;
    return 0;
}

// 熵种子：时间 + 自增序号 —— 同一微秒内创建多个 Random 也拿到不同序列
static uint64_t entropySeed() {
    static std::atomic<uint64_t> seq{0};
    uint64_t t = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
    return (t * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)++seq * 0xD1B54A32D192ED03ull);
}

// seed 参数 → 64 位种子：int/float/bool 取数值，字符串走 FNV-1a（跨平台稳定），
// None / 省略则用系统熵
static uint64_t seedKey(const Value& v) {
    if (v.isInt()) return (uint64_t)v.u.i;
    if (v.isFloat()) {
        double d = v.u.d;
        if (!std::isfinite(d) || d < -9223372036854775808.0 || d >= 9223372036854775808.0)
            return entropySeed();
        return (uint64_t)(int64_t)d;
    }
    if (v.isBool()) return (uint64_t)(v.u.b ? 1 : 0);
    if (v.isObj() && v.u.obj->type == ObjType::Str) {
        uint64_t h = 1469598103934665603ull;
        for (unsigned char c : v.as<StrObj>()->s) { h ^= c; h *= 1099511628211ull; }
        return h;
    }
    return entropySeed();
}

// 模块级函数共用的默认随机源（random.seed 只影响它）
static RandomObj* defaultRng() {
    static RandomObj* r = new RandomObj(entropySeed());
    return r;
}

// 实例方法：从 self 取随机源
static RandomObj* selfRng(VM& vm, CallArgs& a, const char* who) {
    if (!a.pos.empty() && a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Instance) {
        auto* inst = a.pos[0].as<InstanceObj>();
        Value* rv = inst->attr(LAX_UID("_rng"));
        if (rv && rv->isObj() && rv->u.obj->type == ObjType::Random)
            return rv->as<RandomObj>();
    }
    vm.runtimeError(strfmt("TypeError: ", who, "() 需要一个 random.Random 实例"));
    return nullptr;
}

static int64_t rInt(RandomObj* r, int64_t lo, int64_t hi) {
    return std::uniform_int_distribution<int64_t>(lo, hi)(r->eng);
}

static double rReal(RandomObj* r) {
    return std::uniform_real_distribution<double>(0.0, 1.0)(r->eng);
}

// 每个操作统一写成 fn(VM&, 随机源, 实参, 实参起始下标)：
// 模块级函数从 0 开始，Random 实例方法从 1 开始（下标 0 是 self）。
static Value opRandom(VM&, RandomObj* r, CallArgs&, size_t) {
    return Value(rReal(r));
}

static Value opRandint(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() < b + 2) vm.runtimeError("randint() 需要 a, b 两个参数");
    int64_t lo = rvInt(a.pos[b]), hi = rvInt(a.pos[b + 1]);
    if (lo > hi) throw RuntimeError(strfmt("ValueError: randint() 空范围 ", lo, " > ", hi));
    return Value(rInt(r, lo, hi));
}

static Value opRandrange(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() <= b) vm.runtimeError("randrange() 需要参数");
    size_t n = a.pos.size() - b;
    int64_t start = 0, stop = 0, step = 1;
    if (n == 1) {
        stop = rvInt(a.pos[b]);
    } else {
        start = rvInt(a.pos[b]);
        stop = rvInt(a.pos[b + 1]);
        if (n >= 3) step = rvInt(a.pos[b + 2]);
    }
    if (step == 0) throw RuntimeError("ValueError: randrange() step 不能为 0");
    int64_t cnt;
    if (step > 0) cnt = (stop > start) ? (stop - start + step - 1) / step : 0;
    else cnt = (stop < start) ? (start - stop - step - 1) / (-step) : 0;
    if (cnt <= 0)
        throw RuntimeError(strfmt("ValueError: randrange() 空范围 (", start, ", ", stop, ", ", step, ")"));
    return Value(start + step * rInt(r, 0, cnt - 1));
}

static Value opUniform(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() < b + 2) vm.runtimeError("uniform() 需要 a, b 两个参数");
    double lo = num(a.pos[b]), hi = num(a.pos[b + 1]);
    return Value(lo + (hi - lo) * rReal(r));
}

static Value opGauss(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    double mu = a.pos.size() > b ? num(a.pos[b]) : 0.0;
    double sigma = a.pos.size() > b + 1 ? num(a.pos[b + 1]) : 1.0;
    return Value(std::normal_distribution<double>(mu, sigma)(r->eng));
}

static Value opChoice(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() <= b) vm.runtimeError("choice() 需要序列参数");
    auto items = collect(vm, a.pos[b]);
    if (items.empty()) throw RuntimeError("IndexError: choice() 空序列");
    return items[(size_t)rInt(r, 0, (int64_t)items.size() - 1)];
}

static Value opChoices(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() <= b) vm.runtimeError("choices() 需要序列参数");
    auto items = collect(vm, a.pos[b]);
    int64_t k = 1;
    if (a.has("k")) k = rvInt(a.get("k", 1));
    else if (a.pos.size() > b + 1) k = rvInt(a.pos[b + 1]);
    if (k < 0) throw RuntimeError("ValueError: choices() k 不能为负");
    std::vector<Value> out;
    if (items.empty()) {
        if (k > 0) throw RuntimeError("IndexError: choices() 空序列");
        return listOf(std::move(out));
    }
    for (int64_t i = 0; i < k; i++)
        out.push_back(items[(size_t)rInt(r, 0, (int64_t)items.size() - 1)]);
    return listOf(std::move(out));
}

static Value opSample(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() < b + 2 && !a.has("k")) vm.runtimeError("sample() 需要 (序列, k)");
    auto items = collect(vm, a.pos[b]);
    int64_t k = a.has("k") ? rvInt(a.get("k", 1)) : rvInt(a.pos[b + 1]);
    if (k < 0 || k > (int64_t)items.size())
        throw RuntimeError(strfmt("ValueError: sample() k=", k, " 超出总体 ", items.size()));
    // 部分洗牌：只对前 k 个位置做选择，避免整体打乱
    for (int64_t i = 0; i < k; i++) {
        int64_t j = rInt(r, i, (int64_t)items.size() - 1);
        std::swap(items[(size_t)i], items[(size_t)j]);
    }
    items.resize((size_t)k);
    return listOf(std::move(items));
}

static Value opShuffle(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() <= b) vm.runtimeError("shuffle() 需要列表参数");
    Value seq = a.pos[b];
    if (!seq.isObj() || seq.u.obj->type != ObjType::List)
        throw RuntimeError("TypeError: shuffle() 只支持 list（原地打乱）");
    auto& v = seq.as<ListObj>()->items;
    for (size_t i = v.size(); i > 1; i--) {
        size_t j = (size_t)rInt(r, 0, (int64_t)i - 1);
        std::swap(v[i - 1], v[j]);
    }
    return Value();
}

static Value opSeed(VM&, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() > b) r->eng.seed(seedKey(a.pos[b]));
    else r->eng.seed(entropySeed());
    return Value();
}

static Value opGetrandbits(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() <= b) vm.runtimeError("getrandbits() 需要位数");
    int64_t k = rvInt(a.pos[b]);
    if (k <= 0 || k > 64) throw RuntimeError("ValueError: getrandbits() k 需在 1..64");
    uint64_t x = r->eng();
    if (k < 64) x &= ((uint64_t)1 << k) - 1;
    return Value((int64_t)x);
}

static Value opRandbytes(VM& vm, RandomObj* r, CallArgs& a, size_t b) {
    if (a.pos.size() <= b) vm.runtimeError("randbytes() 需要长度");
    int64_t n = rvInt(a.pos[b]);
    if (n < 0) throw RuntimeError("ValueError: randbytes() 长度不能为负");
    std::string out;
    out.reserve((size_t)n);
    for (int64_t i = 0; i < n; i++) out += (char)(r->eng() & 0xff);
    return Value(new StrObj(out));
}

// 同一套操作同时挂到模块（默认随机源）与 Random 类（实例自己的随机源）
static void bindRandomOps(VM& vm, ModuleObj* m, ClassObj* cls) {
    using Op = Value (*)(VM&, RandomObj*, CallArgs&, size_t);
    struct Entry { const char* name; Op fn; };
    static const Entry table[] = {
        {"random", opRandom},       {"randint", opRandint},
        {"randrange", opRandrange}, {"uniform", opUniform},
        {"gauss", opGauss},         {"choice", opChoice},
        {"choices", opChoices},     {"sample", opSample},
        {"shuffle", opShuffle},     {"seed", opSeed},
        {"getrandbits", opGetrandbits}, {"randbytes", opRandbytes},
    };
    for (const auto& e : table) {
        Op fn = e.fn;
        std::string name = e.name;
        vm.registerBuiltinInModule(m, name, [fn](VM& vm2, CallArgs& a) -> Value {
            return fn(vm2, defaultRng(), a, 0);
        });
        auto* f = new FuncObj();
        f->name = name;
        f->native = [fn, name](VM& vm2, CallArgs& a) -> Value {
            return fn(vm2, selfRng(vm2, a, name.c_str()), a, 1);
        };
        cls->setMethod(name, Value(f));
    }
}

static ModuleObj* modRandom(VM& vm) {
    auto* m = new ModuleObj("random");
    auto* cls = new ClassObj();
    cls->name = "Random";
    auto* initFn = new FuncObj();
    initFn->name = "__init__";
    initFn->native = [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.empty() || !a.pos[0].isObj() || a.pos[0].u.obj->type != ObjType::Instance)
            vm2.runtimeError("Random() 需要实例");
        auto* inst = a.pos[0].as<InstanceObj>();
        // seed 可以位置传，也可以关键字传：Random(10) / Random(seed=10)
        Value seedArg;
        bool hasSeed = false;
        if (a.pos.size() >= 2) { seedArg = a.pos[1]; hasSeed = true; }
        else {
            for (auto& [k, v] : a.kw)
                if (k == "seed") { seedArg = v; hasSeed = true; break; }
        }
        uint64_t key = hasSeed ? seedKey(seedArg) : entropySeed();
        inst->setAttr(LAX_UID("_rng"), Value(new RandomObj(key)));
        return Value();
    };
    cls->methods[LAX_UID("__init__")] = Value(initFn);
    bindRandomOps(vm, m, cls);
    setMod(m, "Random", Value(cls));
    return m;
}

// ===========================================================================
// time
// ===========================================================================
static ModuleObj* modTime(VM& vm) {
    auto* m = new ModuleObj("time");
    vm.registerBuiltinInModule(m, "time", [](VM&, CallArgs&) -> Value {
        auto d = std::chrono::system_clock::now().time_since_epoch();
        return Value(std::chrono::duration<double>(d).count()); });
    vm.registerBuiltinInModule(m, "sleep", [](VM&, CallArgs& a) -> Value {
        double sec = num(arg(a, 0, "secs"));
        std::this_thread::sleep_for(std::chrono::duration<double>(sec));
        return Value(); });
    vm.registerBuiltinInModule(m, "perf_counter", [](VM&, CallArgs&) -> Value {
        auto d = std::chrono::steady_clock::now().time_since_epoch();
        return Value(std::chrono::duration<double>(d).count()); });
    vm.registerBuiltinInModule(m, "monotonic", [](VM&, CallArgs&) -> Value {
        auto d = std::chrono::steady_clock::now().time_since_epoch();
        return Value(std::chrono::duration<double>(d).count()); });
    vm.registerBuiltinInModule(m, "ctime", [](VM&, CallArgs& a) -> Value {
        time_t t = a.pos.empty() ? std::time(nullptr) : (time_t)num(a.pos[0]);
        return Value(new StrObj(ctime(&t))); });
    vm.registerBuiltinInModule(m, "strftime", [](VM&, CallArgs& a) -> Value {
        std::string fmt = strValue(arg(a, 0, "format"));
        time_t t = a.pos.size() >= 2 ? (time_t)num(a.pos[1]) : std::time(nullptr);
        struct tm* tmv = localtime(&t);
        char buf[1024];
        strftime(buf, sizeof buf, fmt.c_str(), tmv);
        return Value(new StrObj(buf)); });
    vm.registerBuiltinInModule(m, "localtime", [](VM&, CallArgs& a) -> Value {
        time_t t = a.pos.empty() ? std::time(nullptr) : (time_t)num(a.pos[0]);
        struct tm* tm = localtime(&t);
        auto* l = new ListObj();
        for (int v : {tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour,
                      tm->tm_min, tm->tm_sec, tm->tm_wday, tm->tm_yday})
            l->items.push_back(Value((int64_t)v));
        return Value(l); });
    vm.registerBuiltinInModule(m, "gmtime", [](VM&, CallArgs& a) -> Value {
        time_t t = a.pos.empty() ? std::time(nullptr) : (time_t)num(a.pos[0]);
        struct tm* tm = gmtime(&t);
        auto* l = new ListObj();
        for (int v : {tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour,
                      tm->tm_min, tm->tm_sec, tm->tm_wday, tm->tm_yday})
            l->items.push_back(Value((int64_t)v));
        return Value(l); });
    vm.registerBuiltinInModule(m, "process_time", [](VM&, CallArgs&) -> Value {
        return Value((double)clock() / CLOCKS_PER_SEC); });
    return m;
}

// ===========================================================================
// os —— 文件系统与进程
// ===========================================================================
// ===========================================================================
// os.path —— 路径命名空间（os.path.join / basename / dirname / ...）
// 与 os 的扁平别名（os.path_join 等）共享同一批实现，避免两种口径漂移。
// ===========================================================================
static std::string osNormPathStr(const std::string& p) {
    bool abs = !p.empty() && p[0] == '/';
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < p.size()) {
        while (i < p.size() && p[i] == '/') i++;
        size_t j = i;
        while (j < p.size() && p[j] != '/') j++;
        std::string seg = p.substr(i, j - i);
        i = j;
        if (seg.empty() || seg == ".") continue;
        if (seg == "..") {
            if (!parts.empty() && parts.back() != "..") parts.pop_back();
            else if (!abs) parts.push_back("..");
        } else parts.push_back(seg);
    }
    std::string out = abs ? "/" : "";
    for (size_t k = 0; k < parts.size(); k++) {
        if (k) out += "/";
        out += parts[k];
    }
    if (out.empty()) out = ".";
    return out;
}

static ModuleObj* modOsPath(VM& vm) {
    auto* pm = new ModuleObj("os.path");
    vm.registerBuiltinInModule(pm, "join", [](VM&, CallArgs& a) -> Value {
        // 绝对路径段会丢弃之前的部分（与 posixpath.join 一致）
        std::string out;
        for (size_t i = 0; i < a.pos.size(); i++) {
            std::string seg = strValue(a.pos[i]);
            if (!seg.empty() && seg[0] == '/') { out = seg; continue; }
            if (out.empty()) { out = seg; continue; }
            if (out.back() != '/') out += "/";
            out += seg;
        }
        return Value(new StrObj(out));
    });
    vm.registerBuiltinInModule(pm, "basename", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        size_t pos = p.find_last_of('/');
        return Value(new StrObj(pos == std::string::npos ? p : p.substr(pos + 1)));
    });
    vm.registerBuiltinInModule(pm, "dirname", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        size_t pos = p.find_last_of('/');
        return Value(new StrObj(pos == std::string::npos ? "" : p.substr(0, pos)));
    });
    vm.registerBuiltinInModule(pm, "splitext", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        size_t slash = p.find_last_of('/');
        size_t baseStart = slash == std::string::npos ? 0 : slash + 1;
        size_t pos = p.find_last_of('.');
        if (pos == std::string::npos || pos <= baseStart)
            return listOf({Value(new StrObj(p)), Value(new StrObj(""))});
        return listOf({Value(new StrObj(p.substr(0, pos))), Value(new StrObj(p.substr(pos)))});
    });
    auto normpath = [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(osNormPathStr(strValue(arg(a, 0, "path")))));
    };
    vm.registerBuiltinInModule(pm, "normpath", normpath);
    vm.registerBuiltinInModule(pm, "normalize", normpath);
    vm.registerBuiltinInModule(pm, "isabs", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        return Value(!p.empty() && p[0] == '/');
    });
    vm.registerBuiltinInModule(pm, "abspath", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        if (!p.empty() && p[0] == '/') return Value(new StrObj(osNormPathStr(p)));
        char buf[4096];
        std::string cwd = getcwd(buf, sizeof buf) ? buf : ".";
        return Value(new StrObj(osNormPathStr(cwd + "/" + p)));
    });
    vm.registerBuiltinInModule(pm, "realpath", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        char* rp = realpath(p.c_str(), nullptr);
        if (!rp) {
            char buf[4096];
            std::string cwd = getcwd(buf, sizeof buf) ? buf : ".";
            return Value(new StrObj(osNormPathStr((!p.empty() && p[0] == '/') ? p : cwd + "/" + p)));
        }
        std::string out = rp;
        free(rp);
        return Value(new StrObj(out));
    });
    vm.registerBuiltinInModule(pm, "relpath", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        std::string start = a.pos.size() >= 2 ? strValue(a.pos[1]) : std::string();
        if (start.empty()) { char buf[4096]; start = getcwd(buf, sizeof buf) ? buf : "."; }
        std::vector<std::string> ps = utf8Chars(osNormPathStr(p));
        std::vector<std::string> ss = utf8Chars(osNormPathStr(start));
        // 按目录段比较公共前缀（用 split('/') 的等价实现）
        auto segs = [](const std::string& path) {
            std::vector<std::string> out;
            std::string cur;
            for (char c : path) {
                if (c == '/') { if (!cur.empty()) out.push_back(cur); cur.clear(); }
                else cur += c;
            }
            if (!cur.empty()) out.push_back(cur);
            return out;
        };
        auto a1 = segs(osNormPathStr(p)), a2 = segs(osNormPathStr(start));
        bool abs1 = !p.empty() && p[0] == '/', abs2 = !start.empty() && start[0] == '/';
        size_t k = 0;
        while (k < a1.size() && k < a2.size() && a1[k] == a2[k]) k++;
        if (abs1 != abs2) return Value(new StrObj(osNormPathStr(p)));
        std::string out;
        for (size_t i = k; i < a2.size(); i++) { if (!out.empty()) out += "/"; out += ".."; }
        for (size_t i = k; i < a1.size(); i++) { if (!out.empty()) out += "/"; out += a1[i]; }
        if (out.empty()) out = ".";
        return Value(new StrObj(out));
    });
    return pm;
}

static ModuleObj* modOs(VM& vm) {
    auto* m = new ModuleObj("os");
    vm.registerBuiltinInModule(m, "getcwd", [](VM&, CallArgs&) -> Value {
        char buf[4096];
        return Value(new StrObj(getcwd(buf, sizeof buf) ? buf : "")); });
    vm.registerBuiltinInModule(m, "chdir", [](VM&, CallArgs& a) -> Value {
        return Value(chdir(strValue(arg(a, 0, "path")).c_str()) == 0); });
    vm.registerBuiltinInModule(m, "listdir", [](VM&, CallArgs& a) -> Value {
        std::string path = a.pos.empty() ? "." : strValue(a.pos[0]);
        auto* r = new ListObj();
        DIR* d = opendir(path.c_str());
        if (d) {
            while (struct dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n == "." || n == "..") continue;
                r->items.push_back(Value(new StrObj(n)));
            }
            closedir(d);
        }
        return Value(r);
    });
    vm.registerBuiltinInModule(m, "remove", [](VM&, CallArgs& a) -> Value {
        return Value(remove(strValue(arg(a, 0, "path")).c_str()) == 0); });
    vm.registerBuiltinInModule(m, "unlink", [](VM&, CallArgs& a) -> Value {
        return Value(unlink(strValue(arg(a, 0, "path")).c_str()) == 0); });
    vm.registerBuiltinInModule(m, "rename", [](VM&, CallArgs& a) -> Value {
        return Value(rename(strValue(arg(a, 0, "src")).c_str(),
                            strValue(arg(a, 1, "dst")).c_str()) == 0); });
    vm.registerBuiltinInModule(m, "mkdir", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        mode_t mode = a.pos.size() >= 2 ? (mode_t)num(a.pos[1]) : 0755;
        return Value(mkdir(p.c_str(), mode) == 0); });
    vm.registerBuiltinInModule(m, "rmdir", [](VM&, CallArgs& a) -> Value {
        return Value(rmdir(strValue(arg(a, 0, "path")).c_str()) == 0); });
    vm.registerBuiltinInModule(m, "makedirs", [](VM&, CallArgs& a) -> Value {
        std::string p = strValue(arg(a, 0, "path"));
        std::string cur;
        for (size_t i = 0; i <= p.size(); i++) {
            if (i == p.size() || p[i] == '/') {
                if (!cur.empty() && cur != "/") mkdir(cur.c_str(), 0755);
                if (i < p.size()) cur += p[i];
            } else cur += p[i];
        }
        return Value(true); });
    vm.registerBuiltinInModule(m, "exists", [](VM&, CallArgs& a) -> Value {
        return Value(access(strValue(arg(a, 0, "path")).c_str(), F_OK) == 0); });
    vm.registerBuiltinInModule(m, "isfile", [](VM&, CallArgs& a) -> Value {
        struct stat st;
        return Value(stat(strValue(arg(a, 0, "path")).c_str(), &st) == 0 && S_ISREG(st.st_mode)); });
    vm.registerBuiltinInModule(m, "isdir", [](VM&, CallArgs& a) -> Value {
        struct stat st;
        return Value(stat(strValue(arg(a, 0, "path")).c_str(), &st) == 0 && S_ISDIR(st.st_mode)); });
    vm.registerBuiltinInModule(m, "getsize", [](VM&, CallArgs& a) -> Value {
        struct stat st;
        return Value(stat(strValue(arg(a, 0, "path")).c_str(), &st) == 0
                     ? (int64_t)st.st_size : (int64_t)-1); });
    vm.registerBuiltinInModule(m, "getenv", [](VM&, CallArgs& a) -> Value {
        const char* v = getenv(strValue(arg(a, 0, "key")).c_str());
        return v ? Value(new StrObj(v)) : arg(a, 1, "default");
    });
    vm.registerBuiltinInModule(m, "putenv", [](VM&, CallArgs& a) -> Value {
        return Value(setenv(strValue(arg(a, 0, "key")).c_str(),
                            strValue(arg(a, 1, "value")).c_str(), 1) == 0); });
    vm.registerBuiltinInModule(m, "getpid", [](VM&, CallArgs&) -> Value {
        return Value((int64_t)getpid()); });
    vm.registerBuiltinInModule(m, "cpu_count", [](VM&, CallArgs&) -> Value {
        return Value((int64_t)sysconf(_SC_NPROCESSORS_ONLN)); });
    vm.registerBuiltinInModule(m, "popen", systemPopenFunction());
    vm.registerBuiltinInModule(m, "system", systemSystemFunction());
    vm.registerBuiltinInModule(m, "urandom", [](VM&, CallArgs& a) -> Value {
        int n = (int)num(arg(a, 0, "n"));
        std::string out;
        std::ifstream f("/dev/urandom", std::ios::binary);
        if (f) { out.resize(n); f.read(&out[0], n); }
        return Value(new StrObj(out)); });
    // ---- os.path 子命名空间：扁平别名与子对象共享同一批函数 ----
    ModuleObj* pm = vm.builtinModule("os.path");
    {
        // 把已在 os 上注册的文件谓词同步到 os.path（同一函数值，行为一致）
        for (auto* nm : {"exists", "isfile", "isdir", "getsize"}) {
            Value f;
            if (m->getGlobal(nm, f)) pm->setGlobal(nm, f);
        }
        auto alias = [&](const char* flat, const char* name) {
            Value f;
            if (pm->getGlobal(name, f)) setMod(m, flat, f);
        };
        alias("path_join", "join");
        alias("path_basename", "basename");
        alias("path_dirname", "dirname");
        alias("path_splitext", "splitext");
        alias("path_normpath", "normpath");
        alias("path_normalize", "normalize");
        alias("path_abspath", "abspath");
        alias("path_realpath", "realpath");
        alias("path_relpath", "relpath");
        alias("path_isabs", "isabs");
        setMod(m, "path", Value(pm));   // 接管 builtinModule 返回的调用方引用
    }
    // 目录树遍历：返回 [(root, dirnames, filenames), ...]，名字已排序，不跟随符号链接目录
    vm.registerBuiltinInModule(m, "walk", [](VM&, CallArgs& a) -> Value {
        std::string top = strValue(arg(a, 0, "top"));
        auto* result = new ListObj();
        std::function<void(const std::string&)> rec = [&](const std::string& dir) {
            std::vector<std::string> dirs, files;
            if (DIR* d = opendir(dir.c_str())) {
                while (struct dirent* e = readdir(d)) {
                    std::string n = e->d_name;
                    if (n == "." || n == "..") continue;
                    std::string full = (!dir.empty() && dir.back() == '/') ? dir + n : dir + "/" + n;
                    struct stat st;
                    if (lstat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) dirs.push_back(n);
                    else files.push_back(n);
                }
                closedir(d);
            }
            std::sort(dirs.begin(), dirs.end());
            std::sort(files.begin(), files.end());
            auto* dirList = new ListObj();
            for (auto& n : dirs) dirList->items.push_back(Value(new StrObj(n)));
            auto* fileList = new ListObj();
            for (auto& n : files) fileList->items.push_back(Value(new StrObj(n)));
            auto* tup = new TupleObj();
            tup->items.push_back(Value(new StrObj(dir)));
            tup->items.push_back(Value(dirList));
            tup->items.push_back(Value(fileList));
            result->items.push_back(Value(tup));
            for (auto& n : dirs) rec((!dir.empty() && dir.back() == '/') ? dir + n : dir + "/" + n);
        };
        rec(top);
        return Value(result);
    });
    setMod(m, "sep", Value(new StrObj("/")));
    setMod(m, "linesep", Value(new StrObj("\n")));
    setMod(m, "name", Value(new StrObj("posix")));
    return m;
}

// ===========================================================================
// struct —— 二进制打包解包
// ===========================================================================
static ModuleObj* modStruct(VM& vm) {
    auto* m = new ModuleObj("struct");
    vm.registerBuiltinInModule(m, "pack", [](VM&, CallArgs& a) -> Value {
        std::string fmt = strValue(arg(a, 0, "format"));
        bool big = false;
        std::string codes;
        for (char c : fmt) {
            if (c == '>' || c == '!') big = true;
            else if (c == '<' || c == '=' || c == '@' || c == ' ' || c == '\t') { /* native/endian */ }
            else codes += c;
        }
        std::string out;
        auto put16 = [&](uint16_t v) {
            if (big) { out += char(v >> 8); out += char(v); }
            else { out += char(v); out += char(v >> 8); }
        };
        auto put32 = [&](uint32_t v) {
            for (int i = 0; i < 4; i++) out += char(big ? (v >> ((3 - i) * 8)) : (v >> (i * 8)));
        };
        auto put64 = [&](uint64_t v) {
            for (int i = 0; i < 8; i++) out += char(big ? (v >> ((7 - i) * 8)) : (v >> (i * 8)));
        };
        size_t ai = 1;
        for (size_t i = 0; i < codes.size(); i++) {
            char c = codes[i];
            // 解析前导重复次数（Python 风格：2s / 3i）
            int count = 0;
            while (i < codes.size() && isdigit((unsigned char)codes[i])) {
                count = count * 10 + (codes[i] - '0'); i++;
            }
            if (i >= codes.size()) break;
            c = codes[i];
            if (count == 0) count = 1;
            Value v = ai < a.pos.size() ? a.pos[ai++] : Value();
            if (c == 's') {
                std::string s = strValue(v);
                if ((int)s.size() > count) s.resize(count);
                out += s; out.append(count - s.size(), char(0));
            } else if (c == 'c') {
                out += strValue(v).empty() ? char(0) : strValue(v)[0];
            } else if (c == '?') {
                out += truthy(v) ? char(1) : char(0);
            } else for (int k = 0; k < count; k++) {
                switch (c) {
                    case 'b': out += char((int8_t)num(v)); break;
                    case 'B': out += char((uint8_t)num(v)); break;
                    case 'h': put16((uint16_t)(int16_t)num(v)); break;
                    case 'H': put16((uint16_t)num(v)); break;
                    case 'i': case 'l': put32((uint32_t)(int32_t)num(v)); break;
                    case 'I': case 'L': put32((uint32_t)num(v)); break;
                    case 'q': case 'Q': put64((uint64_t)num(v)); break;
                    case 'f': {
                        float f = (float)num(v); uint32_t bits; memcpy(&bits, &f, 4); put32(bits); break; }
                    case 'd': {
                        double d = num(v); uint64_t bits; memcpy(&bits, &d, 8); put64(bits); break; }
                    default: throw RuntimeError(strfmt("struct: 不支持的格式码 '", c, "'"));
                }
            }
        }
        return Value(new StrObj(out));
    });
    vm.registerBuiltinInModule(m, "unpack", [](VM&, CallArgs& a) -> Value {
        std::string fmt = strValue(arg(a, 0, "format"));
        std::string buf = strValue(arg(a, 1, "buffer"));
        bool big = false;
        std::string codes;
        for (char c : fmt) {
            if (c == '>' || c == '!') big = true;
            else if (c == '<' || c == '=' || c == '@' || c == ' ' || c == '\t') { }
            else codes += c;
        }
        size_t off = 0;
        // 长度校验：此前完全没有边界检查，struct.unpack(">Q", "a") 会从堆上
        // 越界读 8 字节并返回垃圾值（实测 [6989586621679009792]）。
        auto require = [&](size_t n) {
            if (n > buf.size() || off > buf.size() - n)
                throw RuntimeError(strfmt("struct.error: 缓冲区不足（需要 ", off + n,
                                          " 字节，实际 ", buf.size(), " 字节）"));
        };
        auto get16 = [&]() -> uint16_t {
            require(2);
            uint16_t v = big ? (uint16_t)((uint8_t)buf[off] << 8 | (uint8_t)buf[off+1])
                             : (uint16_t)((uint8_t)buf[off] | (uint8_t)buf[off+1] << 8);
            off += 2; return v; };
        auto get32 = [&]() -> uint32_t {
            require(4);
            uint32_t v = 0;
            for (int i = 0; i < 4; i++)
                v |= (uint32_t)(uint8_t)buf[off + i] << ((big ? 3 - i : i) * 8);
            off += 4; return v; };
        auto get64 = [&]() -> uint64_t {
            require(8);
            uint64_t v = 0;
            for (int i = 0; i < 8; i++)
                v |= (uint64_t)(uint8_t)buf[off + i] << ((big ? 7 - i : i) * 8);
            off += 8; return v; };
        std::vector<Value> out;
        for (size_t i = 0; i < codes.size(); i++) {
            char c = codes[i];
            // 解析前导重复次数（Python 风格：2s / 3i）
            int count = 0;
            while (i < codes.size() && isdigit((unsigned char)codes[i])) {
                count = count * 10 + (codes[i] - '0'); i++;
            }
            if (i >= codes.size()) break;
            c = codes[i];
            if (count == 0) count = 1;
            if (c == 's') { require((size_t)count); out.push_back(Value(new StrObj(buf.substr(off, count)))); off += count; }
            else if (c == 'c') { require(1); out.push_back(Value(new StrObj(std::string(1, buf[off])))); off += 1; }
            else if (c == '?') { require(1); out.push_back(Value((uint8_t)buf[off] != 0)); off += 1; }
            else for (int k = 0; k < count; k++) {
                switch (c) {
                    case 'b': require(1); out.push_back(Value((int64_t)(int8_t)buf[off++])); break;
                    case 'B': require(1); out.push_back(Value((int64_t)(uint8_t)buf[off++])); break;
                    case 'h': out.push_back(Value((int64_t)(int16_t)get16())); break;
                    case 'H': out.push_back(Value((int64_t)get16())); break;
                    case 'i': case 'l': out.push_back(Value((int64_t)(int32_t)get32())); break;
                    case 'I': case 'L': out.push_back(Value((int64_t)get32())); break;
                    case 'q': out.push_back(Value((int64_t)get64())); break;
                    case 'Q': out.push_back(Value((int64_t)get64())); break;
                    case 'f': { uint32_t b = get32(); float f; memcpy(&f, &b, 4); out.push_back(Value((double)f)); break; }
                    case 'd': { uint64_t b = get64(); double d; memcpy(&d, &b, 8); out.push_back(Value(d)); break; }
                    default: throw RuntimeError(strfmt("struct: 不支持的格式码 '", c, "'"));
                }
            }
        }
        return listOf(std::move(out));
    });
    vm.registerBuiltinInModule(m, "calcsize", [](VM&, CallArgs& a) -> Value {
        std::string fmt = strValue(arg(a, 0, "format"));
        int n = 0, count = 0;
        for (char c : fmt) {
            if (isdigit((unsigned char)c)) { count = count * 10 + (c - '0'); continue; }
            if (c == '<' || c == '>' || c == '!' || c == '=' || c == '@' || c == ' ') continue;
            int rep = count ? count : 1; count = 0;
            switch (c) {
                case 'b': case 'B': case '?': case 'c': n += rep; break;
                case 'h': case 'H': n += 2 * rep; break;
                case 'i': case 'I': case 'l': case 'L': case 'f': n += 4 * rep; break;
                case 'q': case 'Q': case 'd': n += 8 * rep; break;
                case 's': n += rep; break;
                default: break;
            }
        }
        return Value((int64_t)n); });
    return m;
}

// ===========================================================================
// csv
// ===========================================================================
static ModuleObj* modCsv(VM& vm) {
    auto parseLine = [](const std::string& line, char delim, char quote) -> std::vector<std::string> {
        std::vector<std::string> fields;
        std::string field; bool inQuote = false;
        for (size_t i = 0; i < line.size(); i++) {
            char c = line[i];
            if (c == quote) {
                if (inQuote && i + 1 < line.size() && line[i + 1] == quote) { field += quote; i++; }
                else inQuote = !inQuote;
            } else if (c == delim && !inQuote) { fields.push_back(field); field.clear(); }
            else field += c;
        }
        fields.push_back(field);
        return fields;
    };
    auto* m = new ModuleObj("csv");
    vm.registerBuiltinInModule(m, "read", [parseLine](VM& vm, CallArgs& a) -> Value {
        Value src = arg(a, 0, "text");
        char delim = ',';
        if (a.has("delimiter") && strValue(a.get("delimiter", 1)).size())
            delim = strValue(a.get("delimiter", 1))[0];
        char quote = '"';
        auto* rows = new ListObj();
        // 行列表输入：每个元素要么已是字段序列（如 csv.write 的 rows），
        // 要么是一行 CSV 文本（如 ["a,b", "1,2"]）；与字符串输入统一输出行列表。
        if (src.isObj() && (src.u.obj->type == ObjType::List || src.u.obj->type == ObjType::Tuple)) {
            for (auto& item : collect(vm, src)) {
                std::vector<std::string> fields;
                if (item.isObj() && (item.u.obj->type == ObjType::List || item.u.obj->type == ObjType::Tuple)) {
                    for (auto& f : collect(vm, item)) fields.push_back(strValue(f));
                } else {
                    std::string line = strValue(item);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    fields = parseLine(line, delim, quote);
                }
                auto* row = new ListObj();
                for (auto& f : fields) row->items.push_back(Value(new StrObj(f)));
                rows->items.push_back(Value(row));
            }
            return Value(rows);
        }
        std::string text = strValue(src);
        std::istringstream is(text);
        std::string line;
        while (std::getline(is, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            auto fields = parseLine(line, delim, quote);
            auto* row = new ListObj();
            for (auto& f : fields) row->items.push_back(Value(new StrObj(f)));
            rows->items.push_back(Value(row));
        }
        return Value(rows);
    });
    vm.registerBuiltinInModule(m, "write", [&vm](VM&, CallArgs& a) -> Value {
        auto rows = collect(vm, arg(a, 0, "rows"));
        char delim = ',';
        std::ostringstream os;
        for (auto& row : rows) {
            auto fields = collect(vm, row);
            for (size_t i = 0; i < fields.size(); i++) {
                if (i) os << delim;
                std::string s = strValue(fields[i]);
                bool needQuote = s.find(delim) != std::string::npos ||
                                 s.find('"') != std::string::npos ||
                                 s.find('\n') != std::string::npos;
                if (needQuote) {
                    os << '"';
                    for (char c : s) { if (c == '"') os << "\"\""; else os << c; }
                    os << '"';
                } else os << s;
            }
            os << '\n';
        }
        return Value(new StrObj(os.str()));
    });
    return m;
}

// ===========================================================================
// pathlib —— Path 对象（InstanceObj + 闭包状态）
// ===========================================================================
static ModuleObj* modPathlib(VM& vm) {
    auto* m = new ModuleObj("pathlib");
    static NativeClass pathCls("Path");
    auto makePath = [&](VM&, CallArgs& a) -> Value {
        std::string path = strValue(arg(a, 0, "path"));
        auto* inst = new InstanceObj();
        inst->setClass(pathCls.cls);
        auto state = std::make_shared<std::string>(path);
        auto add = [&](const char* n, NativeFunction f) {
            auto* fn = new FuncObj(); fn->name = n; fn->native = std::move(f);
            inst->setAttr(internUid(n), Value(fn));
        };
        add("__str__", [state](VM&, CallArgs&) -> Value { return Value(new StrObj(*state)); });
        add("exists", [state](VM&, CallArgs&) -> Value {
            return Value(access(state->c_str(), F_OK) == 0); });
        add("is_file", [state](VM&, CallArgs&) -> Value {
            struct stat st; return Value(stat(state->c_str(), &st) == 0 && S_ISREG(st.st_mode)); });
        add("is_dir", [state](VM&, CallArgs&) -> Value {
            struct stat st; return Value(stat(state->c_str(), &st) == 0 && S_ISDIR(st.st_mode)); });
        // 路径分量作为属性（Python Path 风格）
        {
            std::string p = *state;
            size_t slash = p.find_last_of('/');
            std::string base = slash == std::string::npos ? p : p.substr(slash + 1);
            size_t dot = base.find_last_of('.');
            inst->setAttr(LAX_UID("name"), Value(new StrObj(base)));
            inst->setAttr(LAX_UID("stem"), Value(new StrObj(
                (dot == std::string::npos || dot == 0) ? base : base.substr(0, dot))));
            inst->setAttr(LAX_UID("suffix"), Value(new StrObj(
                (dot == std::string::npos || dot == 0) ? "" : base.substr(dot))));
            size_t pos = p.find_last_of('/');
            std::string parent = pos == std::string::npos ? "." : pos == 0 ? "/" : p.substr(0, pos);
            inst->setAttr(LAX_UID("parent"), Value(new StrObj(parent)));
        }
        {
            std::vector<Value> out; std::string p = *state, cur;
            for (size_t i = 0; i <= p.size(); i++) {
                if (i == p.size() || p[i] == '/') { if (!cur.empty()) out.push_back(Value(new StrObj(cur))); cur.clear(); }
                else cur += p[i];
            }
            inst->setAttr(LAX_UID("parts"), listOf(std::move(out)));
        }
        add("joinpath", [state](VM&, CallArgs& a) -> Value {
            std::string p = *state;
            for (size_t i = 0; i < a.pos.size(); i++) {
                if (!p.empty() && p.back() != '/') p += "/";
                p += strValue(a.pos[i]);
            }
            return Value(new StrObj(p)); });
        add("read_text", [state](VM&, CallArgs&) -> Value {
            std::ifstream f(*state, std::ios::binary);
            std::ostringstream ss; ss << f.rdbuf();
            return Value(new StrObj(ss.str())); });
        add("write_text", [state](VM&, CallArgs& a) -> Value {
            std::ofstream f(*state, std::ios::binary);
            std::string s = strValue(arg(a, 0, "data"));
            f.write(s.data(), s.size());
            return Value((int64_t)s.size()); });
        add("mkdir", [state](VM&, CallArgs& a) -> Value {
            bool parents = a.has("parents") && truthy(a.get("parents", 0));
            std::string p = *state;
            if (parents) {
                std::string cur;
                for (size_t i = 0; i <= p.size(); i++) {
                    if (i == p.size() || p[i] == '/') {
                        if (!cur.empty() && cur != "/") mkdir(cur.c_str(), 0755);
                        if (i < p.size()) cur += p[i];
                    } else cur += p[i];
                }
                return Value(true);
            }
            return Value(mkdir(p.c_str(), 0755) == 0); });
        add("unlink", [state](VM&, CallArgs&) -> Value {
            return Value(unlink(state->c_str()) == 0); });
        return Value(inst);
    };
    vm.registerBuiltinInModule(m, "Path", makePath);
    return m;
}

// ===========================================================================
// collections —— Counter / deque / defaultdict / OrderedDict
// ===========================================================================
static ModuleObj* modCollections(VM& vm) {
    auto* m = new ModuleObj("collections");
    static NativeClass counterCls("Counter"), dequeCls("deque"), oddCls("OrderedDict");
    vm.registerBuiltinInModule(m, "Counter", [&vm](VM&, CallArgs& a) -> Value {
        auto counts = std::make_shared<std::vector<std::pair<Value, Value>>>();
        // Counter() 允许无参构造空计数器，随后可用 c[k] += 1 逐个累加
        if (!a.pos.empty() || a.has("iterable")) {
            for (auto& x : collect(vm, arg(a, 0, "iterable"))) {
                bool found = false;
                for (auto& [k, v] : *counts) if (eqValues(vm, k, x)) { v = Value(v.u.i + 1); found = true; break; }
                if (!found) counts->push_back({x, Value((int64_t)1)});
            }
        }
        auto* inst = new InstanceObj(); inst->setClass(counterCls.cls);
        auto add = [&](const char* n, NativeFunction f) {
            auto* fn = new FuncObj(); fn->name = n; fn->native = std::move(f); inst->setAttr(internUid(n), Value(fn)); };
        add("get", [counts, &vm](VM&, CallArgs& a) -> Value {
            for (auto& [k, v] : *counts) if (eqValues(vm, k, arg(a, 0, "key"))) return v;
            return arg(a, 1, "default"); });
        add("__len__", [counts](VM&, CallArgs&) -> Value { return Value((int64_t)counts->size()); });
        add("keys", [counts](VM&, CallArgs&) -> Value {
            std::vector<Value> ks; for (auto& [k, v] : *counts) ks.push_back(k); return listOf(std::move(ks)); });
        add("values", [counts](VM&, CallArgs&) -> Value {
            std::vector<Value> vs; for (auto& [k, v] : *counts) vs.push_back(v); return listOf(std::move(vs)); });
        add("items", [counts](VM&, CallArgs&) -> Value {
            std::vector<Value> its; for (auto& [k, v] : *counts) its.push_back(listOf({k, v})); return listOf(std::move(its)); });
        add("most_common", [counts, &vm](VM&, CallArgs& a) -> Value {
            int64_t n = a.pos.empty() ? -1 : (int64_t)num(a.pos[0]);
            auto cs = *counts;
            std::stable_sort(cs.begin(), cs.end(), [&](auto& x, auto& y) { return x.second.u.i > y.second.u.i; });
            if (n >= 0 && (size_t)n < cs.size()) cs.resize((size_t)n);
            std::vector<Value> out; for (auto& [k, v] : cs) out.push_back(listOf({k, v}));
            return listOf(std::move(out)); });
        add("total", [counts](VM&, CallArgs&) -> Value {
            int64_t t = 0; for (auto& [k, v] : *counts) t += v.u.i; return Value(t); });
        add("__getitem__", [counts, &vm](VM&, CallArgs& a) -> Value {
            for (auto& [k, v] : *counts) if (eqValues(vm, k, arg(a, 0, "key"))) return v;
            return Value((int64_t)0); });
        add("__setitem__", [counts, &vm](VM&, CallArgs& a) -> Value {
            Value key = arg(a, 0, "key");
            Value val = arg(a, 1, "value");
            for (auto& [k, v] : *counts) if (eqValues(vm, k, key)) { v = val; return Value(); }
            counts->push_back({key, val});
            return Value(); });
        return Value(inst);
    });
    vm.registerBuiltinInModule(m, "deque", [&vm](VM&, CallArgs& a) -> Value {
        std::vector<Value> init;
        Value src0 = a.get("iterable", 0);
        if (!src0.isNone()) init = collect(vm, src0);
        // 用 std::deque 而不是 std::vector：popleft 必须是 O(1)
        //（BFS 里 vector 的 erase(begin()) 会把整个队列搬一遍 → O(n²)）
        auto items = std::make_shared<std::deque<Value>>(init.begin(), init.end());
        int64_t maxlen = a.has("maxlen") ? (int64_t)num(a.get("maxlen", 1)) : -1;
        while (maxlen > 0 && (int64_t)items->size() > maxlen) items->pop_front();
        auto* inst = new InstanceObj(); inst->setClass(dequeCls.cls);
        auto add = [&](const char* n, NativeFunction f) {
            auto* fn = new FuncObj(); fn->name = n; fn->native = std::move(f); inst->setAttr(internUid(n), Value(fn)); };
        auto trim = [items, maxlen](bool fromBack) {
            if (maxlen > 0 && (int64_t)items->size() > maxlen) {
                if (fromBack) items->pop_front();
                else items->pop_back();
            }
        };
        add("append", [items, trim](VM&, CallArgs& a) -> Value {
            items->push_back(arg(a, 0, "x"));
            trim(true);
            return Value(); });
        add("appendleft", [items, trim](VM&, CallArgs& a) -> Value {
            items->push_front(arg(a, 0, "x"));
            trim(false);
            return Value(); });
        add("extend", [items, trim](VM& vm2, CallArgs& a) -> Value {
            for (auto& x : collect(vm2, arg(a, 0, "iterable"))) { items->push_back(x); trim(true); }
            return Value(); });
        add("extendleft", [items, trim](VM& vm2, CallArgs& a) -> Value {
            for (auto& x : collect(vm2, arg(a, 0, "iterable"))) { items->push_front(x); trim(false); }
            return Value(); });
        add("pop", [items](VM&, CallArgs&) -> Value {
            if (items->empty()) throw RuntimeError("pop from empty deque");
            Value v = items->back(); items->pop_back(); return v; });
        add("popleft", [items](VM&, CallArgs&) -> Value {
            if (items->empty()) throw RuntimeError("popleft from empty deque");
            Value v = items->front(); items->pop_front(); return v; });
        add("clear", [items](VM&, CallArgs&) -> Value { items->clear(); return Value(); });
        add("reverse", [items](VM&, CallArgs&) -> Value {
            std::reverse(items->begin(), items->end()); return Value(); });
        add("rotate", [items](VM&, CallArgs& a) -> Value {
            if (items->empty()) return Value();
            int64_t n = (int64_t)num(arg(a, 0, "n", Value((int64_t)1)));
            int64_t sz = (int64_t)items->size();
            n %= sz;
            if (n < 0) n += sz;
            if (n) std::rotate(items->begin(), items->end() - n, items->end());
            return Value(); });
        add("remove", [items, &vm](VM& vm2, CallArgs& a) -> Value {
            Value x = arg(a, 0, "x");
            for (auto it = items->begin(); it != items->end(); ++it)
                if (eqValues(vm2, *it, x)) { items->erase(it); return Value(); }
            throw RuntimeError(strfmt("ValueError: deque.remove(", reprValue(x), "): 元素不存在")); });
        add("count", [items, &vm](VM& vm2, CallArgs& a) -> Value {
            Value x = arg(a, 0, "x");
            int64_t n = 0;
            for (auto& v : *items) if (eqValues(vm2, v, x)) n++;
            return Value(n); });
        add("index", [items, &vm](VM& vm2, CallArgs& a) -> Value {
            Value x = arg(a, 0, "x");
            for (size_t i = 0; i < items->size(); i++)
                if (eqValues(vm2, (*items)[i], x)) return Value((int64_t)i);
            throw RuntimeError(strfmt("ValueError: deque.index(", reprValue(x), "): 元素不存在")); });

        add("to_list", [items](VM&, CallArgs&) -> Value {
            return listOf(std::vector<Value>(items->begin(), items->end())); });
        add("__len__", [items](VM&, CallArgs&) -> Value { return Value((int64_t)items->size()); });
        add("__iter__", [items](VM&, CallArgs&) -> Value {
            return listOf(std::vector<Value>(items->begin(), items->end())); });
        add("__getitem__", [items](VM&, CallArgs& a) -> Value {
            int64_t raw = (int64_t)num(arg(a, 0, "i"));
            int64_t n = (int64_t)items->size();
            int64_t i = raw < 0 ? raw + n : raw;
            if (i < 0 || i >= n)
                throw RuntimeError(strfmt("IndexError: deque 下标越界: ", raw));
            return (*items)[(size_t)i]; });
        add("maxlen", [maxlen](VM&, CallArgs&) -> Value {
            return maxlen > 0 ? Value(maxlen) : Value(); });
        add("__repr__", [items, &vm](VM& vm2, CallArgs&) -> Value {
            std::string out = "deque([";
            for (size_t i = 0; i < items->size(); i++) {
                if (i) out += ", ";
                out += reprValue((*items)[i]);
            }
            out += "])";
            return Value(new StrObj(out)); });
        return Value(inst);
    });
    return m;
}

// ===========================================================================
// itertools
// ===========================================================================
static ModuleObj* modItertools(VM& vm) {
    auto* m = new ModuleObj("itertools");
    vm.registerBuiltinInModule(m, "chain", [&vm](VM&, CallArgs& a) -> Value {
        std::vector<Value> out;
        for (auto& x : a.pos) for (auto& v : collect(vm, x)) out.push_back(v);
        return listOf(std::move(out)); });
    vm.registerBuiltinInModule(m, "repeat", [](VM&, CallArgs& a) -> Value {
        int64_t n = (int64_t)num(arg(a, 1, "times"));
        std::vector<Value> out; for (int64_t i = 0; i < n; i++) out.push_back(arg(a, 0, "elem"));
        return listOf(std::move(out)); });
    vm.registerBuiltinInModule(m, "accumulate", [&vm](VM&, CallArgs& a) -> Value {
        auto items = collect(vm, arg(a, 0, "it"));
        std::vector<Value> out;
        if (items.empty()) return listOf({});
        Value acc = items[0]; out.push_back(acc);
        for (size_t i = 1; i < items.size(); i++) {
            Value r;
            binaryOpValues(OP_BINARY_ADD, acc, items[i], r, vm);
            acc = r; out.push_back(acc);
        }
        return listOf(std::move(out)); });
    vm.registerBuiltinInModule(m, "combinations", [&vm](VM&, CallArgs& a) -> Value {
        auto items = collect(vm, arg(a, 0, "it"));
        int r = (int)num(arg(a, 1, "r"));
        std::vector<Value> out;
        std::vector<int> idx(r); for (int i = 0; i < r; i++) idx[i] = i;
        bool valid = r >= 0 && r <= (int)items.size();
        while (valid) {
            std::vector<Value> combo; for (int i : idx) combo.push_back(items[i]);
            out.push_back(listOf(std::move(combo)));
            int i = r - 1;
            while (i >= 0 && idx[i] == (int)items.size() - r + i) i--;
            if (i < 0) break;
            idx[i]++;
            for (int j = i + 1; j < r; j++) idx[j] = idx[j - 1] + 1;
        }
        return listOf(std::move(out)); });
    vm.registerBuiltinInModule(m, "permutations", [&vm](VM&, CallArgs& a) -> Value {
        auto items = collect(vm, arg(a, 0, "it"));
        int r = a.pos.size() >= 2 ? (int)num(a.pos[1]) : (int)items.size();
        std::vector<Value> out;
        std::vector<int> idx(items.size()); for (size_t i = 0; i < idx.size(); i++) idx[i] = i;
        std::vector<bool> used(items.size(), false);
        std::vector<int> cur;
        std::function<void()> dfs = [&]() {
            if ((int)cur.size() == r) {
                std::vector<Value> p; for (int i : cur) p.push_back(items[i]);
                out.push_back(listOf(std::move(p))); return;
            }
            for (size_t i = 0; i < items.size(); i++) if (!used[i]) {
                used[i] = true; cur.push_back(idx[i]); dfs(); cur.pop_back(); used[i] = false;
            }
        };
        if (r >= 0 && r <= (int)items.size()) dfs();
        return listOf(std::move(out)); });
    vm.registerBuiltinInModule(m, "product", [&vm](VM&, CallArgs& a) -> Value {
        std::vector<std::vector<Value>> pools;
        for (auto& x : a.pos) pools.push_back(collect(vm, x));
        std::vector<Value> out;
        int64_t repeat = 1;
        for (auto& p : pools) repeat *= (p.empty() ? 0 : (int64_t)p.size());
        std::vector<Value> cur;
        std::function<void(size_t)> dfs = [&](size_t i) {
            if (i == pools.size()) { out.push_back(listOf(cur)); return; }
            for (auto& v : pools[i]) { cur.push_back(v); dfs(i + 1); cur.pop_back(); }
        };
        if (repeat > 0 && repeat < 100000) dfs(0);
        return listOf(std::move(out)); });
    return m;
}

// ===========================================================================
// functools
// ===========================================================================
static ModuleObj* modFunctools(VM& vm) {
    auto* m = new ModuleObj("functools");
    vm.registerBuiltinInModule(m, "reduce", [&vm](VM&, CallArgs& a) -> Value {
        auto items = collect(vm, arg(a, 1, "iterable"));
        Value fn = arg(a, 0, "function");
        if (a.pos.size() >= 3) {
            Value acc = a.pos[2];
            for (auto& x : items) { CallArgs ca; ca.pos = {acc, x}; acc = vm.callValue(fn, ca); }
            return acc;
        }
        if (items.empty()) throw RuntimeError("reduce() 空序列且无初始值");
        Value acc = items[0];
        for (size_t i = 1; i < items.size(); i++) {
            CallArgs ca; ca.pos = {acc, items[i]}; acc = vm.callValue(fn, ca);
        }
        return acc;
    });
    vm.registerBuiltinInModule(m, "partial", [&vm](VM&, CallArgs& a) -> Value {
        Value fn = arg(a, 0, "func");
        auto bound = std::make_shared<std::vector<Value>>();
        for (size_t i = 1; i < a.pos.size(); i++) bound->push_back(a.pos[i]);
        auto kw = std::make_shared<std::vector<std::pair<std::string, Value>>>(a.kw);
        auto* pf = new FuncObj(); pf->name = "partial";
        pf->native = [fn, bound, kw, &vm](VM&, CallArgs& a2) -> Value {
            CallArgs ca; ca.pos = *bound;
            for (auto& x : a2.pos) ca.pos.push_back(x);
            ca.kw = *kw; for (auto& kv : a2.kw) ca.kw.push_back(kv);
            return vm.callValue(fn, ca);
        };
        return Value(pf);
    });
    return m;
}

// ===========================================================================
// statistics
// ===========================================================================
static ModuleObj* modStatistics(VM& vm) {
    auto* m = new ModuleObj("statistics");
    auto nums = [&vm](CallArgs& a) {
        std::vector<double> v; for (auto& x : collect(vm, arg(a, 0, "data"))) v.push_back(num(x)); return v; };
    vm.registerBuiltinInModule(m, "mean", [&vm, nums](VM&, CallArgs& a) -> Value {
        auto v = nums(a); if (v.empty()) throw RuntimeError("mean() 空数据");
        return Value(std::accumulate(v.begin(), v.end(), 0.0) / v.size()); });
    vm.registerBuiltinInModule(m, "fmean", [&vm, nums](VM&, CallArgs& a) -> Value {
        auto v = nums(a); if (v.empty()) throw RuntimeError("fmean() 空数据");
        return Value(std::accumulate(v.begin(), v.end(), 0.0) / v.size()); });
    vm.registerBuiltinInModule(m, "median", [&vm, nums](VM&, CallArgs& a) -> Value {
        auto v = nums(a); if (v.empty()) throw RuntimeError("median() 空数据");
        std::sort(v.begin(), v.end()); size_t n = v.size();
        return Value(n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0); });
    vm.registerBuiltinInModule(m, "mode", [&vm, nums](VM&, CallArgs& a) -> Value {
        auto v = nums(a); if (v.empty()) throw RuntimeError("mode() 空数据");
        std::sort(v.begin(), v.end());
        double best = v[0], bestN = 1, cur = v[0], curN = 1;
        for (size_t i = 1; i < v.size(); i++) {
            if (v[i] == cur) curN++; else { cur = v[i]; curN = 1; }
            if (curN > bestN) { bestN = curN; best = cur; }
        }
        return Value(best); });
    auto varianceImpl = [&vm, nums](CallArgs& a, bool sample) -> Value {
        auto v = nums(a); if (v.size() < (sample ? 2u : 1u)) throw RuntimeError("variance() 数据不足");
        double mean = std::accumulate(v.begin(), v.end(), 0.0) / v.size();
        double s = 0; for (double x : v) s += (x - mean) * (x - mean);
        return Value(s / (v.size() - (sample ? 1 : 0)));
    };
    vm.registerBuiltinInModule(m, "variance", [&vm, varianceImpl](VM&, CallArgs& a) -> Value {
        return varianceImpl(a, true); });
    vm.registerBuiltinInModule(m, "pvariance", [&vm, varianceImpl](VM&, CallArgs& a) -> Value {
        return varianceImpl(a, false); });
    vm.registerBuiltinInModule(m, "stdev", [&vm, varianceImpl](VM&, CallArgs& a) -> Value {
        return Value(sqrt(num(varianceImpl(a, true)))); });
    vm.registerBuiltinInModule(m, "pstdev", [&vm, varianceImpl](VM&, CallArgs& a) -> Value {
        return Value(sqrt(num(varianceImpl(a, false)))); });
    vm.registerBuiltinInModule(m, "min", [&vm, nums](VM&, CallArgs& a) -> Value {
        auto v = nums(a); if (v.empty()) throw RuntimeError("min() 空数据");
        return Value(*std::min_element(v.begin(), v.end())); });
    vm.registerBuiltinInModule(m, "max", [&vm, nums](VM&, CallArgs& a) -> Value {
        auto v = nums(a); if (v.empty()) throw RuntimeError("max() 空数据");
        return Value(*std::max_element(v.begin(), v.end())); });
    return m;
}

// ===========================================================================
// heapq
// ===========================================================================
static ModuleObj* modHeapq(VM& vm) {
    auto* m = new ModuleObj("heapq");
    vm.registerBuiltinInModule(m, "heapify", [&vm](VM&, CallArgs& a) -> Value {
        Value x = arg(a, 0, "x");
        if (x.isObj() && x.u.obj->type == ObjType::List) {
            auto& v = x.as<ListObj>()->items;
            std::make_heap(v.begin(), v.end(), [&](const Value& p, const Value& q) {
                return cmpValues(vm, p, q) > 0; });
        }
        return Value(); });
    vm.registerBuiltinInModule(m, "heappush", [&vm](VM&, CallArgs& a) -> Value {
        Value x = arg(a, 0, "heap");
        if (x.isObj() && x.u.obj->type == ObjType::List) {
            auto& v = x.as<ListObj>()->items;
            v.push_back(arg(a, 1, "item"));
            std::push_heap(v.begin(), v.end(), [&](const Value& p, const Value& q) {
                return cmpValues(vm, p, q) > 0; });
        }
        return Value(); });
    vm.registerBuiltinInModule(m, "heappop", [&vm](VM&, CallArgs& a) -> Value {
        Value x = arg(a, 0, "heap");
        if (x.isObj() && x.u.obj->type == ObjType::List) {
            auto& v = x.as<ListObj>()->items;
            if (v.empty()) throw RuntimeError("heappop from empty heap");
            std::pop_heap(v.begin(), v.end(), [&](const Value& p, const Value& q) {
                return cmpValues(vm, p, q) > 0; });
            Value r = v.back(); v.pop_back(); return r;
        }
        return Value(); });
    auto nlargest = [&vm](CallArgs& a, bool largest) -> Value {
        auto v = collect(vm, arg(a, 1, "iterable"));
        int n = (int)num(arg(a, 0, "n"));
        std::sort(v.begin(), v.end(), [&](const Value& p, const Value& q) {
            return largest ? cmpValues(vm, p, q) > 0 : cmpValues(vm, p, q) < 0; });
        if (n < (int)v.size()) v.resize(n);
        return listOf(std::move(v));
    };
    vm.registerBuiltinInModule(m, "nlargest", [&vm, nlargest](VM&, CallArgs& a) -> Value {
        return nlargest(a, true); });
    vm.registerBuiltinInModule(m, "nsmallest", [&vm, nlargest](VM&, CallArgs& a) -> Value {
        return nlargest(a, false); });
    return m;
}

// ===========================================================================
// bisect
// ===========================================================================
static ModuleObj* modBisect(VM& vm) {
    auto* m = new ModuleObj("bisect");
    auto bisect = [&vm](CallArgs& a, bool right) -> Value {
        auto v = collect(vm, arg(a, 0, "a"));
        Value x = arg(a, 1, "x");
        int lo = 0, hi = (int)v.size();
        if (a.pos.size() >= 4) { lo = std::max(lo, (int)num(a.pos[2])); hi = std::min(hi, (int)num(a.pos[3])); }
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            int c = cmpValues(vm, x, v[mid]);
            if (c > 0 || (right && c == 0)) lo = mid + 1; else hi = mid;
        }
        return Value((int64_t)lo);
    };
    vm.registerBuiltinInModule(m, "bisect_left", [&vm, bisect](VM&, CallArgs& a) -> Value {
        return bisect(a, false); });
    vm.registerBuiltinInModule(m, "bisect_right", [&vm, bisect](VM&, CallArgs& a) -> Value {
        return bisect(a, true); });
    auto insort = [&vm, bisect](CallArgs& a, bool right) -> Value {
        Value list = arg(a, 0, "a");
        Value x = arg(a, 1, "x");
        CallArgs b; b.pos = {list, x};
        int pos = (int)num(bisect(b, right));
        if (list.isObj() && list.u.obj->type == ObjType::List) {
            auto& v = list.as<ListObj>()->items;
            v.insert(v.begin() + pos, x);
        }
        return Value();
    };
    vm.registerBuiltinInModule(m, "insort_left", [&vm, insort](VM&, CallArgs& a) -> Value {
        return insort(a, false); });
    vm.registerBuiltinInModule(m, "insort_right", [&vm, insort](VM&, CallArgs& a) -> Value {
        return insort(a, true); });
    return m;
}

// ===========================================================================
// string
// ===========================================================================
static ModuleObj* modString(VM& vm) {
    auto* m = new ModuleObj("string");
    setMod(m, "ascii_lowercase", Value(new StrObj("abcdefghijklmnopqrstuvwxyz")));
    setMod(m, "ascii_uppercase", Value(new StrObj("ABCDEFGHIJKLMNOPQRSTUVWXYZ")));
    setMod(m, "ascii_letters", Value(new StrObj("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ")));
    setMod(m, "digits", Value(new StrObj("0123456789")));
    setMod(m, "hexdigits", Value(new StrObj("0123456789abcdefABCDEF")));
    setMod(m, "octdigits", Value(new StrObj("01234567")));
    setMod(m, "punctuation", Value(new StrObj("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~")));
    setMod(m, "whitespace", Value(new StrObj(" \t\n\r\x0b\x0c")));
    vm.registerBuiltinInModule(m, "capwords", [](VM&, CallArgs& a) -> Value {
        std::string s = strValue(arg(a, 0, "s"));
        for (size_t i = 0; i < s.size(); i++) {
            if (i == 0 || isspace((unsigned char)s[i - 1])) s[i] = toupper((unsigned char)s[i]);
            else s[i] = tolower((unsigned char)s[i]);
        }
        return Value(new StrObj(s)); });
    return m;
}

// ===========================================================================
// textwrap
// ===========================================================================
static ModuleObj* modTextwrap(VM& vm) {
    auto* m = new ModuleObj("textwrap");
    vm.registerBuiltinInModule(m, "dedent", [](VM&, CallArgs& a) -> Value {
        std::string text = strValue(arg(a, 0, "text"));
        std::istringstream is(text); std::vector<std::string> lines; std::string line;
        size_t margin = std::string::npos;
        while (std::getline(is, line)) {
            size_t i = 0; while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
            if (i < line.size() && margin > i) margin = i;
            lines.push_back(line);
        }
        std::ostringstream os;
        for (size_t k = 0; k < lines.size(); k++) {
            std::string l = lines[k];
            if (margin != std::string::npos && l.size() >= margin) l = l.substr(margin);
            os << l << (k + 1 < lines.size() ? "\n" : "");
        }
        return Value(new StrObj(os.str())); });
    vm.registerBuiltinInModule(m, "indent", [](VM&, CallArgs& a) -> Value {
        std::string text = strValue(arg(a, 0, "text"));
        std::string prefix = strValue(arg(a, 1, "prefix"));
        std::istringstream is(text); std::ostringstream os; std::string line; bool first = true;
        while (std::getline(is, line)) {
            if (!first) os << '\n'; first = false;
            if (!line.empty()) os << prefix << line; else os << line;
        }
        return Value(new StrObj(os.str())); });
    vm.registerBuiltinInModule(m, "wrap", [](VM&, CallArgs& a) -> Value {
        std::string text = strValue(arg(a, 0, "text"));
        int width = a.pos.size() >= 2 ? (int)num(a.pos[1]) : 70;
        std::vector<Value> out; std::string cur;
        std::istringstream is(text); std::string word;
        while (is >> word) {
            if (!cur.empty() && utf8CharCount(cur) + 1 + utf8CharCount(word) > (size_t)width) {
                out.push_back(Value(new StrObj(cur))); cur = word;
            } else { if (!cur.empty()) cur += ' '; cur += word; }
        }
        if (!cur.empty()) out.push_back(Value(new StrObj(cur)));
        return listOf(std::move(out)); });
    vm.registerBuiltinInModule(m, "fill", [&vm](VM&, CallArgs& a) -> Value {
        CallArgs ca = a;
        Value lines = modTextwrapWrapHelper(vm, ca);
        std::string out;
        for (auto& l : collect(vm, lines)) { if (!out.empty()) out += '\n'; out += strValue(l); }
        return Value(new StrObj(out)); });
    return m;
}
// fill 复用的 wrap 辅助
static Value modTextwrapWrapHelper(VM& vm, CallArgs& a) {
    std::string text = strValue(arg(a, 0, "text"));
    int width = a.pos.size() >= 2 ? (int)num(a.pos[1]) : 70;
    std::vector<Value> out; std::string cur;
    std::istringstream is(text); std::string word;
    while (is >> word) {
        if (!cur.empty() && utf8CharCount(cur) + 1 + utf8CharCount(word) > (size_t)width) {
            out.push_back(Value(new StrObj(cur))); cur = word;
        } else { if (!cur.empty()) cur += ' '; cur += word; }
    }
    if (!cur.empty()) out.push_back(Value(new StrObj(cur)));
    return listOf(std::move(out));
}

// ===========================================================================
// datetime
// ===========================================================================
static ModuleObj* modDatetime(VM& vm) {
    auto* m = new ModuleObj("datetime");
    static NativeClass dateCls("date"), dtCls("datetime"), tdCls("timedelta");
    auto mkDate = [&](VM&, CallArgs& a, bool withTime) -> Value {
        time_t t;
        if (a.pos.empty()) t = std::time(nullptr);
        else {
            struct tm tmv = {};
            tmv.tm_year = (int)num(arg(a, 0, "year")) - 1900;
            tmv.tm_mon = (int)num(arg(a, 1, "month")) - 1;
            tmv.tm_mday = (int)num(arg(a, 2, "day"));
            if (withTime) {
                tmv.tm_hour = (int)num(arg(a, 3, "hour"));
                tmv.tm_min = (int)num(arg(a, 4, "minute"));
                tmv.tm_sec = (int)num(arg(a, 5, "second"));
            }
            t = mktime(&tmv);
        }
        auto tsp = std::make_shared<time_t>(t);
        auto* inst = new InstanceObj(); inst->setClass(withTime ? dtCls.cls : dateCls.cls);
        auto add = [&](const char* n, NativeFunction f) {
            auto* fn = new FuncObj(); fn->name = n; fn->native = std::move(f); inst->setAttr(internUid(n), Value(fn)); };
        // 字段作为属性（Python datetime 风格：dt.year 而非 dt.year()）
        struct tm* tm = localtime(&*tsp);
        inst->setAttr(LAX_UID("year"), Value((int64_t)(tm->tm_year + 1900)));
        inst->setAttr(LAX_UID("month"), Value((int64_t)(tm->tm_mon + 1)));
        inst->setAttr(LAX_UID("day"), Value((int64_t)tm->tm_mday));
        inst->setAttr(LAX_UID("hour"), Value((int64_t)tm->tm_hour));
        inst->setAttr(LAX_UID("minute"), Value((int64_t)tm->tm_min));
        inst->setAttr(LAX_UID("second"), Value((int64_t)tm->tm_sec));
        add("timestamp", [tsp](VM&, CallArgs&) -> Value { return Value((double)*tsp); });
        add("strftime", [tsp](VM&, CallArgs& a) -> Value {
            std::string fmt = strValue(arg(a, 0, "format"));
            struct tm* tm = localtime(&*tsp);
            char buf[1024]; strftime(buf, sizeof buf, fmt.c_str(), tm);
            return Value(new StrObj(buf)); });
        add("isoformat", [tsp](VM&, CallArgs&) -> Value {
            struct tm* tm = localtime(&*tsp);
            char buf[64]; strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S", tm);
            return Value(new StrObj(buf)); });
        return Value(inst);
    };
    vm.registerBuiltinInModule(m, "date", [&](VM& v, CallArgs& a) -> Value { return mkDate(v, a, false); });
    vm.registerBuiltinInModule(m, "datetime", [&](VM& v, CallArgs& a) -> Value { return mkDate(v, a, true); });
    vm.registerBuiltinInModule(m, "today", [&](VM& v, CallArgs& a) -> Value { return mkDate(v, a, true); });
    vm.registerBuiltinInModule(m, "now", [&](VM& v, CallArgs& a) -> Value { return mkDate(v, a, true); });
    vm.registerBuiltinInModule(m, "timedelta", [](VM&, CallArgs& a) -> Value {
        double days = num(arg(a, 0, "days")), seconds = num(arg(a, 1, "seconds"));
        auto secs = std::make_shared<double>(days * 86400 + seconds);
        auto* inst = new InstanceObj(); inst->setClass(tdCls.cls);
        auto add = [&](const char* n, NativeFunction f) {
            auto* fn = new FuncObj(); fn->name = n; fn->native = std::move(f); inst->setAttr(internUid(n), Value(fn)); };
        add("total_seconds", [secs](VM&, CallArgs&) -> Value { return Value(*secs); });
        inst->setAttr(LAX_UID("days"), Value((int64_t)(*secs / 86400)));
        inst->setAttr(LAX_UID("seconds"), Value((int64_t)laxFmod(*secs, 86400)));
        return Value(inst);
    });
    return m;
}

// ===========================================================================
// shutil
// ===========================================================================
static ModuleObj* modShutil(VM& vm) {
    auto* m = new ModuleObj("shutil");
    vm.registerBuiltinInModule(m, "copyfile", [](VM&, CallArgs& a) -> Value {
        std::string src = strValue(arg(a, 0, "src")), dst = strValue(arg(a, 1, "dst"));
        std::ifstream in(src, std::ios::binary); std::ofstream out(dst, std::ios::binary);
        if (!in || !out) return Value(new StrObj(""));
        out << in.rdbuf();
        return Value(new StrObj(dst)); });
    vm.registerBuiltinInModule(m, "copy", [&vm](VM&, CallArgs& a) -> Value {
        CallArgs ca; ca.pos = {arg(a, 0, "src"), arg(a, 1, "dst")};
        return modShutilCopyHelper(vm, ca); });
    vm.registerBuiltinInModule(m, "move", [&vm](VM&, CallArgs& a) -> Value {
        std::string src = strValue(arg(a, 0, "src")), dst = strValue(arg(a, 1, "dst"));
        bool ok = rename(src.c_str(), dst.c_str()) == 0;
        if (!ok) {
            CallArgs ca; ca.pos = {arg(a, 0, "src"), arg(a, 1, "dst")};
            modShutilCopyHelper(vm, ca);
            remove(src.c_str());
            ok = true;
        }
        return Value(new StrObj(dst)); (void)ok; });
    vm.registerBuiltinInModule(m, "rmtree", [](VM&, CallArgs& a) -> Value {
        std::string path = strValue(arg(a, 0, "path"));
        // 递归删除。原实现只对子目录调一次 rmdir —— 非空目录删不掉，
        // 随后父目录的 rmdir 也失败，却只返回 false，文件原封不动留着。
        std::function<bool(const std::string&)> rmAll = [&](const std::string& p) -> bool {
            struct stat st;
            if (lstat(p.c_str(), &st) != 0) return false;
            if (!S_ISDIR(st.st_mode)) return unlink(p.c_str()) == 0;
            DIR* d = opendir(p.c_str());
            if (!d) return false;
            bool ok = true;
            while (struct dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n == "." || n == "..") continue;
                if (!rmAll(p + "/" + n)) ok = false;
            }
            closedir(d);
            if (!ok) return false;
            return rmdir(p.c_str()) == 0;
        };
        if (!rmAll(path))
            throw RuntimeError(strfmt("OSError: 无法删除目录 ", path));
        return Value(); });
    vm.registerBuiltinInModule(m, "disk_usage", [](VM&, CallArgs& a) -> Value {
        struct statvfs fs;
        std::string p = a.pos.empty() ? "." : strValue(a.pos[0]);
        if (statvfs(p.c_str(), &fs) != 0) return listOf({Value((int64_t)0), Value((int64_t)0), Value((int64_t)0)});
        uint64_t total = fs.f_blocks * fs.f_frsize;
        uint64_t free = fs.f_bfree * fs.f_frsize;
        uint64_t avail = fs.f_bavail * fs.f_frsize;
        return listOf({Value((int64_t)total), Value((int64_t)free), Value((int64_t)avail)});
    });
    return m;
}
static Value modShutilCopyHelper(VM& vm, CallArgs& a) {
    std::string src = strValue(arg(a, 0, "src")), dst = strValue(arg(a, 1, "dst"));
    struct stat st;
    if (stat(src.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        mkdir(dst.c_str(), 0755);
        DIR* d = opendir(src.c_str());
        if (d) {
            while (struct dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n == "." || n == "..") continue;
                CallArgs ca; ca.pos = {Value(new StrObj(src + "/" + n)), Value(new StrObj(dst + "/" + n))};
                modShutilCopyHelper(vm, ca);
            }
            closedir(d);
        }
    } else {
        std::ifstream in(src, std::ios::binary); std::ofstream out(dst, std::ios::binary);
        if (in && out) out << in.rdbuf();
    }
    return Value(new StrObj(dst));
}

} // namespace lax
