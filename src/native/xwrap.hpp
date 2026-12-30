// xwrap.hpp - 内嵌原生库直连宿主 VM 的公共辅助头（无 ABI 间接层）
// fiso / socket / openssl 与 xen 一并编译：LaxValue* 就是 lax::Value*，LaxVM* 就是
// lax::VM*，所有 lax_* 均为内联函数，直接读写宿主对象、抛出宿主异常。
// 不经过 abi.h 的 LaxApi 函数指针表、lax_set_api 注入或 dlopen 扩展入口。
#pragma once
#include "../vm.h"
#include "../obj.h"
#include <nlohmann/json.hpp>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

// 保留三个原生库的函数签名写法，但类型是宿主真实类型而非不透明 ABI 句柄。
using LaxVM = lax::VM;
using LaxValue = lax::Value;
using LaxNativeFn = LaxValue* (*)(LaxVM*, LaxValue**, int, void*);

// ---------------- 宿主值直连层（内联，取代 ABI2 的 lax_api 函数指针表）----------------
namespace xw {

template <class T> T* objAs(LaxValue* v) {
    return (v && v->isObj() && v->isType<T>()) ? v->as<T>() : nullptr;
}
inline lax::Value takeVal(LaxValue* v) {
    lax::Value x = v ? std::move(*v) : lax::Value();
    delete v;
    return x;
}

} // namespace xw

inline LaxValue* lax_value_none(void) { return new lax::Value(); }
inline LaxValue* lax_value_int(int64_t v) { return new lax::Value(v); }
inline LaxValue* lax_value_float(double v) { return new lax::Value(v); }
inline LaxValue* lax_value_bool(int v) { return new lax::Value(v != 0); }
inline LaxValue* lax_value_string(const char* s) { return new lax::Value(new lax::StrObj(s ? s : "")); }
inline LaxValue* lax_value_string_len(const char* s, int len) {
    return new lax::Value(new lax::StrObj(std::string(s ? s : "", len > 0 ? (size_t)len : 0)));
}
inline int lax_value_type(LaxValue* v) { return v ? (int)v->tag : 0; }
inline int64_t lax_value_as_int(LaxValue* v) {
    if (!v) return 0;
    if (v->isBool()) return v->u.b ? 1 : 0;
    if (v->isInt()) return v->u.i;
    if (v->isFloat()) return (int64_t)v->u.d;
    return 0;
}
inline double lax_value_as_float(LaxValue* v) {
    if (!v) return 0;
    if (v->isInt()) return (double)v->u.i;
    if (v->isFloat()) return v->u.d;
    if (v->isBool()) return v->u.b ? 1.0 : 0.0;
    return 0;
}
inline int lax_value_truthy(LaxValue* v) { return v && v->isTrue() ? 1 : 0; }
inline const char* lax_value_string_data(LaxValue* v, int* len) {
    if (len) *len = 0;
    auto* s = xw::objAs<lax::StrObj>(v);
    if (!s) return "";
    if (len) *len = (int)s->s.size();
    return s->s.c_str();
}
inline const char* lax_value_type_name(LaxValue* v) {
    static thread_local std::string buf;
    buf = v ? lax::typeNameOf(*v) : "none";
    return buf.c_str();
}
inline LaxValue* lax_value_list(void) { return new lax::Value(new lax::ListObj()); }
inline LaxValue* lax_value_dict(void) { return new lax::Value(new lax::DictObj()); }
inline LaxValue* lax_value_bytes(const uint8_t* data, int len) {
    auto* b = new lax::ByteArrayObj();
    if (data && len > 0) b->d.assign(data, data + len);
    return new lax::Value(b);
}
inline int lax_list_len(LaxValue* v) {
    auto* o = xw::objAs<lax::ListObj>(v);
    return o ? (int)o->items.size() : 0;
}
inline LaxValue* lax_list_get(LaxValue* v, int i) {
    auto* o = xw::objAs<lax::ListObj>(v);
    if (!o || i < 0 || (size_t)i >= o->items.size()) return nullptr;
    return new lax::Value(o->items[(size_t)i]);
}
inline void lax_list_append(LaxValue* v, LaxValue* item) {
    if (auto* o = xw::objAs<lax::ListObj>(v)) o->items.push_back(xw::takeVal(item));
}
inline int lax_dict_len(LaxValue* v) {
    auto* o = xw::objAs<lax::DictObj>(v);
    return o ? (int)o->size() : 0;
}
inline LaxValue* lax_dict_get(LaxValue* v, const char* key) {
    auto* o = xw::objAs<lax::DictObj>(v);
    if (!o || !key) return nullptr;
    lax::Value out;
    return o->get(lax::Value(new lax::StrObj(key)), out) ? new lax::Value(out) : nullptr;
}
inline void lax_dict_set(LaxValue* v, const char* key, LaxValue* val) {
    if (auto* o = xw::objAs<lax::DictObj>(v))
        if (key) o->set(lax::Value(new lax::StrObj(key)), xw::takeVal(val));
}
inline LaxValue* lax_dict_keys(LaxValue* v) {
    auto* o = xw::objAs<lax::DictObj>(v);
    auto* l = new lax::ListObj();
    if (o) for (auto& [k, _] : o->entries) l->items.push_back(k);
    return new lax::Value(l);
}
inline int lax_tuple_len(LaxValue* v) {
    auto* o = xw::objAs<lax::TupleObj>(v);
    return o ? (int)o->items.size() : 0;
}
inline LaxValue* lax_tuple_get(LaxValue* v, int i) {
    auto* o = xw::objAs<lax::TupleObj>(v);
    if (!o || i < 0 || (size_t)i >= o->items.size()) return nullptr;
    return new lax::Value(o->items[(size_t)i]);
}
inline int lax_bytes_len(LaxValue* v) {
    auto* o = xw::objAs<lax::ByteArrayObj>(v);
    return o ? (int)o->d.size() : 0;
}
inline const uint8_t* lax_bytes_data(LaxValue* v, int* len) {
    auto* o = xw::objAs<lax::ByteArrayObj>(v);
    if (!o) { if (len) *len = 0; return nullptr; }
    if (len) *len = (int)o->d.size();
    return o->d.empty() ? nullptr : o->d.data();
}
inline int lax_is_none(LaxValue* v) { return !v || v->isNone() ? 1 : 0; }
inline int lax_is_bool(LaxValue* v) { return v && v->isBool() ? 1 : 0; }
inline int lax_is_int(LaxValue* v) { return v && v->isInt() ? 1 : 0; }
inline int lax_is_float(LaxValue* v) { return v && v->isFloat() ? 1 : 0; }
inline int lax_is_string(LaxValue* v) { return xw::objAs<lax::StrObj>(v) ? 1 : 0; }
inline int lax_is_callable(LaxValue* v) {
    if (!v || !v->isObj()) return 0;
    lax::ObjType t = v->u.obj->type;
    return t == lax::ObjType::Func || t == lax::ObjType::NativeFunc ||
           t == lax::ObjType::Class || t == lax::ObjType::BoundMethod ||
           t == lax::ObjType::BoundProperty ? 1 : 0;
}
inline void lax_value_incref(LaxValue* v) {
    if (v && v->tag == lax::TAG_OBJ) v->u.obj->incref();
}
inline void lax_value_release(LaxValue* v) { delete v; }
inline lax::Value nativeAbiJsonToValue(const nlohmann::json& j, int depth = 0) {
    using nlohmann::json;
    using lax::Value;
    if (depth > 128) return Value();
    if (j.is_null()) return Value();
    if (j.is_boolean()) return Value(j.get<bool>());
    if (j.is_number_integer()) return Value((int64_t)j.get<int64_t>());
    if (j.is_number_unsigned()) return Value((int64_t)j.get<uint64_t>());
    if (j.is_number_float()) return Value(j.get<double>());
    if (j.is_string()) return Value(new lax::StrObj(j.get<std::string>()));
    if (j.is_array()) {
        auto* l = new lax::ListObj();
        for (auto& x : j) l->items.push_back(nativeAbiJsonToValue(x, depth + 1));
        return Value(l);
    }
    if (j.is_object()) {
        auto* d = new lax::DictObj();
        for (auto it = j.begin(); it != j.end(); ++it)
            d->set(Value(new lax::StrObj(it.key())), nativeAbiJsonToValue(it.value(), depth + 1));
        return Value(d);
    }
    return Value();
}
inline LaxValue* lax_value_from_json(const char* s, int len) {
    try {
        std::string text = s ? (len >= 0 ? std::string(s, (size_t)len) : std::string(s)) : "null";
        return new lax::Value(nativeAbiJsonToValue(nlohmann::json::parse(text)));
    } catch (...) {
        return new lax::Value();
    }
}
inline void lax_raise(LaxVM*, const char* type, const char* message) {
    throw lax::RuntimeError(lax::strfmt(type && *type ? type : "RuntimeError", ": ",
                                        message ? message : ""));
}
inline LaxValue* lax_call(LaxVM* vm, LaxValue* fn, LaxValue** args, int argc, const char** err) {
    if (!vm || !fn) { if (err) *err = "call: fn 为空"; return nullptr; }
    lax::CallArgs ca;
    for (int i = 0; i < argc; i++) ca.pos.push_back(args[i] ? *args[i] : lax::Value());
    try {
        return new lax::Value(vm->callValue(*fn, ca));
    } catch (const std::exception& e) {
        if (err) {
            static thread_local std::string eb;
            eb = e.what();
            *err = eb.c_str();
        }
        return nullptr;
    }
}

namespace xw {

// 期望中的错误：guarded 捕获后调用 lax_raise，转为 x 侧对应异常类实例。
struct XFail {
    std::string type;
    std::string msg;
};

[[noreturn]] inline void fail(const std::string& type, const std::string& msg) {
    throw XFail{type, msg};
}

[[noreturn]] inline void failOSError(const std::string& prefix, int errNo = errno) {
    fail("OSError", prefix + ": " + std::strerror(errNo) + " (errno=" + std::to_string(errNo) + ")");
}

template <class F>
LaxValue* guarded(LaxVM* vm, F&& fn) {
    try {
        return fn();
    } catch (const XFail& f) {
        // 在 catch 块内抛出宿主异常，不会被下面其它 catch 捕获。
        lax_raise(vm, f.type.c_str(), f.msg.c_str());
        return nullptr;
    } catch (const std::exception& e) {
        lax_raise(vm, "RuntimeError", e.what());
        return nullptr;
    } catch (...) {
        lax_raise(vm, "RuntimeError", "native unknown exception");
        return nullptr;
    }
}

#define XW_FN(fnName) \
    static LaxValue* fnName(LaxVM* vm, LaxValue** args, int argc, void*) { \
        return ::xw::guarded(vm, [&]() -> LaxValue* {

#define XW_END } ); }

// ---------------- 参数读取 ----------------
inline void need(int argc, int n, const char* fnName) {
    if (argc < n) fail("TypeError", std::string(fnName) + " 参数不足：需要至少 " + std::to_string(n) + " 个");
}

inline bool isNone(LaxValue* v) { return !v || lax_is_none(v); }

inline bool typeIs(LaxValue* v, const char* name) {
    if (!v) return false;
    const char* tn = lax_value_type_name(v);
    return tn && std::strcmp(tn, name) == 0;
}
inline bool isBytesVal(LaxValue* v) {
    return typeIs(v, "bytes") || typeIs(v, "bytearray");
}
inline bool isListVal(LaxValue* v) {
    return typeIs(v, "list") || typeIs(v, "tuple");
}

inline int64_t toInt(LaxValue* v, const char* what = "int") {
    if (!v) fail("TypeError", std::string("参数应为整数 (") + what + ")");
    if (lax_is_int(v) || lax_is_bool(v)) return lax_value_as_int(v);
    if (lax_is_float(v)) return (int64_t)lax_value_as_float(v);
    fail("TypeError", std::string("参数应为整数 (") + what + ")，实际为 " + lax_value_type_name(v));
}

inline double toFloat(LaxValue* v) {
    if (!v) fail("TypeError", "参数应为数字");
    return lax_value_as_float(v);
}

inline int64_t optInt(LaxValue** args, int argc, int idx, int64_t def) {
    if (idx >= argc || isNone(args[idx])) return def;
    return toInt(args[idx]);
}

inline bool optBool(LaxValue** args, int argc, int idx, bool def) {
    if (idx >= argc || isNone(args[idx])) return def;
    return lax_value_truthy(args[idx]) != 0;
}

inline double optFloat(LaxValue** args, int argc, int idx, double def) {
    if (idx >= argc || isNone(args[idx])) return def;
    return toFloat(args[idx]);
}

// 字符串参数（String 原样；Bytes 按字节构造）
inline std::string toStr(LaxValue* v) {
    if (!v) return "";
    if (lax_is_string(v)) {
        int len = 0;
        const char* p = lax_value_string_data(v, &len);
        return std::string(p ? p : "", len > 0 ? (size_t)len : 0);
    }
    if (isBytesVal(v)) {
        int len = 0;
        const uint8_t* p = lax_bytes_data(v, &len);
        return std::string((const char*)p, len > 0 ? (size_t)len : 0);
    }
    fail("TypeError", std::string("参数应为字符串，实际为 ") + lax_value_type_name(v));
}

inline std::string optStr(LaxValue** args, int argc, int idx, const std::string& def) {
    if (idx >= argc || isNone(args[idx])) return def;
    return toStr(args[idx]);
}

// 二进制数据参数：接受 bytes / str / list(int) / tuple(int)
inline std::string toBytes(LaxValue* v) {
    if (!v || lax_is_none(v)) return "";
    if (lax_is_string(v)) {
        int len = 0;
        const char* p = lax_value_string_data(v, &len);
        return std::string(p ? p : "", len > 0 ? (size_t)len : 0);
    }
    if (isBytesVal(v)) {
        int len = 0;
        const uint8_t* p = lax_bytes_data(v, &len);
        return std::string((const char*)(p ? p : (const uint8_t*)""), len > 0 ? (size_t)len : 0);
    }
    if (isListVal(v)) {
        int t = lax_value_type(v); (void)t;
        int n = typeIs(v, "list") ? lax_list_len(v) : lax_tuple_len(v);
        std::string out;
        out.reserve((size_t)n);
        for (int i = 0; i < n; i++) {
            LaxValue* it = typeIs(v, "list") ? lax_list_get(v, i) : lax_tuple_get(v, i);
            int64_t x = it ? toInt(it) : 0;
            if (it) lax_value_release(it);
            out.push_back((char)(x & 0xff));
        }
        return out;
    }
    fail("TypeError", std::string("参数应为 bytes/str/list[int]，实际为 ") + lax_value_type_name(v));
}

inline std::vector<int64_t> toIntList(LaxValue* v) {
    std::vector<int64_t> out;
    if (!v || lax_is_none(v)) return out;
    bool isL = typeIs(v, "list"), isT = typeIs(v, "tuple");
    if (!isL && !isT) fail("TypeError", "参数应为列表/元组");
    int n = isL ? lax_list_len(v) : lax_tuple_len(v);
    for (int i = 0; i < n; i++) {
        LaxValue* it = isL ? lax_list_get(v, i) : lax_tuple_get(v, i);
        int64_t x = it ? toInt(it) : 0;
        if (it) lax_value_release(it);
        out.push_back(x);
    }
    return out;
}

inline std::vector<std::string> toStrList(LaxValue* v) {
    std::vector<std::string> out;
    if (!v || lax_is_none(v)) return out;
    bool isL = typeIs(v, "list"), isT = typeIs(v, "tuple");
    if (!isL && !isT) fail("TypeError", "参数应为字符串列表");
    int n = isL ? lax_list_len(v) : lax_tuple_len(v);
    for (int i = 0; i < n; i++) {
        LaxValue* it = isL ? lax_list_get(v, i) : lax_tuple_get(v, i);
        if (it) { out.push_back(toStr(it)); lax_value_release(it); }
        else out.push_back("");
    }
    return out;
}

// ---------------- 返回值构造 ----------------
inline LaxValue* retInt(int64_t v) { return lax_value_int(v); }
inline LaxValue* retBool(bool v) { return lax_value_bool(v ? 1 : 0); }
inline LaxValue* retFloat(double v) { return lax_value_float(v); }
inline LaxValue* retStr(const std::string& s) { return lax_value_string_len(s.data(), (int)s.size()); }
inline LaxValue* retBytes(const void* p, size_t n) { return lax_value_bytes((const uint8_t*)p, (int)n); }
inline LaxValue* retBytes(const std::string& s) { return retBytes(s.data(), s.size()); }

// RAII dict 构造器：析构自动释放（若已移交所有权则不再释放）
class DictB {
    LaxValue* d_ = nullptr;
public:
    DictB() : d_(lax_value_dict()) {}
    ~DictB() { if (d_) lax_value_release(d_); }
    DictB(const DictB&) = delete;
    DictB& operator=(const DictB&) = delete;
    DictB(DictB&& o) noexcept : d_(o.d_) { o.d_ = nullptr; }
    DictB& operator=(DictB&& o) noexcept { if (this != &o) { if (d_) lax_value_release(d_); d_ = o.d_; o.d_ = nullptr; } return *this; }
    void set(const char* k, LaxValue* v) { lax_dict_set(d_, k, v ? v : lax_value_none()); }
    void setI(const char* k, int64_t v) { set(k, lax_value_int(v)); }
    void setB(const char* k, bool v) { set(k, lax_value_bool(v ? 1 : 0)); }
    void setF(const char* k, double v) { set(k, lax_value_float(v)); }
    void setS(const char* k, const std::string& v) { set(k, lax_value_string_len(v.data(), (int)v.size())); }
    void setBytes(const char* k, const void* p, size_t n) { set(k, lax_value_bytes((const uint8_t*)p, (int)n)); }
    LaxValue* raw() { LaxValue* r = d_; d_ = nullptr; return r; }
};

class ListB {
    LaxValue* l_ = nullptr;
public:
    ListB() : l_(lax_value_list()) {}
    ~ListB() { if (l_) lax_value_release(l_); }
    ListB(const ListB&) = delete;
    ListB& operator=(const ListB&) = delete;
    ListB(ListB&& o) noexcept : l_(o.l_) { o.l_ = nullptr; }
    ListB& operator=(ListB&& o) noexcept { if (this != &o) { if (l_) lax_value_release(l_); l_ = o.l_; o.l_ = nullptr; } return *this; }
    void add(LaxValue* v) { lax_list_append(l_, v ? v : lax_value_none()); }
    void addI(int64_t v) { add(lax_value_int(v)); }
    void addB(bool v) { add(lax_value_bool(v ? 1 : 0)); }
    void addF(double v) { add(lax_value_float(v)); }
    void addS(const std::string& v) { add(lax_value_string_len(v.data(), (int)v.size())); }
    void addBytes(const void* p, size_t n) { add(lax_value_bytes((const uint8_t*)p, (int)n)); }
    void addBytes(const std::string& s) { addBytes(s.data(), s.size()); }
    LaxValue* raw() { LaxValue* r = l_; l_ = nullptr; return r; }
};

// 从 dict 读取整型字段（带默认值，缺省字段释放临时值）
inline int64_t dictGetInt(LaxValue* d, const char* key, int64_t def = 0) {
    LaxValue* v = lax_dict_get(d, key);
    int64_t r = (v && !lax_is_none(v)) ? lax_value_as_int(v) : def;
    if (v) lax_value_release(v);
    return r;
}

inline std::string dictGetStr(LaxValue* d, const char* key, const std::string& def = "") {
    LaxValue* v = lax_dict_get(d, key);
    std::string r = (v && !lax_is_none(v)) ? toStr(v) : def;
    if (v) lax_value_release(v);
    return r;
}

// ---------------- 句柄表（shared_ptr 生命周期 + 类型安全 + 并发安全） ----------------
struct HandleBase {
    virtual ~HandleBase() = default;
};

class HandleTable {
    mutable std::mutex mu_;
    std::unordered_map<int64_t, std::shared_ptr<HandleBase>> map_;
    int64_t next_ = 1;
public:
    int64_t add(const std::shared_ptr<HandleBase>& p) {
        std::lock_guard<std::mutex> lk(mu_);
        int64_t id = next_++;
        map_.emplace(id, p);
        return id;
    }
    std::shared_ptr<HandleBase> get(int64_t id) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = map_.find(id);
        if (it == map_.end()) return nullptr;
        return it->second;
    }
    bool remove(int64_t id) {
        std::lock_guard<std::mutex> lk(mu_);
        return map_.erase(id) > 0;
    }
    size_t size() const {
        std::lock_guard<std::mutex> lk(mu_);
        return map_.size();
    }
    template <class T>
    std::shared_ptr<T> getAs(int64_t id, const char* kind) {
        auto p = std::dynamic_pointer_cast<T>(get(id));
        if (!p) fail("ValueError", std::string("无效的") + kind + "句柄: " + std::to_string(id));
        return p;
    }
};

// ---------------- fd / 超时工具 ----------------
inline void setNonblockFd(int fd, bool nb) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) failOSError("fcntl(F_GETFL)");
    if (fcntl(fd, F_SETFL, nb ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) < 0) failOSError("fcntl(F_SETFL)");
}

inline void setCloexecFd(int fd) {
    int fl = fcntl(fd, F_GETFD, 0);
    if (fl >= 0) fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

// 等待 fd 事件（POLLIN/POLLOUT 等）。返回 revents 掩码；超时返回 0；EINTR 内按截止时间续等。
inline int waitFdEvents(int fd, short events, int timeoutMs) {
    auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = events;
        int remain = -1;
        if (timeoutMs >= 0) {
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - t0).count();
            int64_t r = (int64_t)timeoutMs - elapsed;
            if (r < 0) r = 0;
            remain = (int)(r > 2147483647 ? 2147483647 : r);
        }
        int rc = poll(&pfd, 1, remain);
        if (rc < 0) {
            if (errno == EINTR) continue;
            failOSError("poll");
        }
        if (rc == 0) return 0;
        return pfd.revents;
    }
}

// 判断 dict/list 类型
inline bool isDict(LaxValue* v) { return typeIs(v, "dict"); }
inline bool isList(LaxValue* v) { return isListVal(v); }

// 调用 x 回调：errMsg 非空表示 x 侧抛了异常
inline LaxValue* callCallback(LaxVM* vm, LaxValue* fn, LaxValue** args, int argc, std::string& errMsg) {
    const char* err = nullptr;
    LaxValue* r = lax_call(vm, fn, args, argc, &err);
    if (!r && err && *err) errMsg = err;
    return r;
}

} // namespace xw
