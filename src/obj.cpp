// obj.cpp - 运行时对象系统：表示辅助、方法表、属性、迭代
#include "obj.h"
#include "vm.h"
#include "ast.h"
#include <cmath>
#include <regex>
#include <algorithm>
#include <unistd.h>   // isatty / fileno

namespace lax {

// 见 value.h：单线程走非原子引用计数，出现 go 之后切成原子
std::atomic<bool> g_sharedRefs{false};


// ---------------------------------------------------------------- 基础辅助
std::string typeNameOf(const Value& v) {
    switch (v.tag) {
        case TAG_NONE: return "NoneType";
        case TAG_BOOL: return "bool";
        case TAG_INT: return "int";
        case TAG_FLOAT: return "float";
        case TAG_OBJ: {
            switch (v.u.obj->type) {
                case ObjType::Str: return "str";
                case ObjType::List: return "list";
                case ObjType::Tuple: return "tuple";
                case ObjType::Dict: return "dict";
                case ObjType::Set: return "set";
                case ObjType::Range: return "range";
                case ObjType::Func: return "function";
                case ObjType::Class: return "type";
                case ObjType::Instance: return v.as<InstanceObj>()->cls
                                          ? v.as<InstanceObj>()->cls->name : "object";
                case ObjType::BoundMethod: return "method";
                case ObjType::Generator: return "generator";
                case ObjType::Iterator: return "iterator";
                case ObjType::File: return "file";
                case ObjType::Module: return "module";
                case ObjType::Code: return "code";
                case ObjType::Slice: return "slice";
                case ObjType::Cell: return "cell";
                case ObjType::Pattern: return "pattern";
                case ObjType::RegexMatch: return "match";
                case ObjType::ExceptionObj: return v.as<ExceptionObj>()->type;
                case ObjType::Token: return "token";
                case ObjType::AstNode: return "ast." + v.as<AstNodeObj>()->typeName;
                case ObjType::Channel: return "chan";
                case ObjType::ArgParser: return "ArgumentParser";
                case ObjType::ArgNamespace: return "Namespace";
                case ObjType::BoundProperty: return "property";
                case ObjType::EnumItem: return "enumitem";
                case ObjType::Task: return "task";
                case ObjType::Lock: return "lock";
                case ObjType::Random: return "random.Random";
                case ObjType::ByteArray:
                    return v.as<ByteArrayObj>()->frozen ? "bytes" : "bytearray";
            }
            return "object";
        }
    }
    return "object";
}

bool truthy(const Value& v) { return v.isTrue(); }

bool Value::isTrue() const {
    switch (tag) {
        case TAG_NONE: return false;
        case TAG_BOOL: return u.b;
        case TAG_INT: return u.i != 0;
        case TAG_FLOAT: return u.d != 0.0 && u.d == u.d;
        case TAG_OBJ: {
            switch (u.obj->type) {
                case ObjType::Str: return static_cast<StrObj*>(u.obj)->s.size() > 0;
                case ObjType::List: return static_cast<ListObj*>(u.obj)->items.size() > 0;
                case ObjType::Tuple: return static_cast<TupleObj*>(u.obj)->items.size() > 0;
                case ObjType::Dict: return static_cast<DictObj*>(u.obj)->entries.size() > 0;
                case ObjType::Set: return static_cast<SetObj*>(u.obj)->items.size() > 0;
                case ObjType::ByteArray: return static_cast<ByteArrayObj*>(u.obj)->d.size() > 0;
                default: return true;
            }
        }
        default: return true;
    }
}

// ---------------------------------------------------------------- 生命周期
// 实例/类的裸指针字段改为强引用，见 obj.h 的说明。
void InstanceObj::setClass(ClassObj* c) {
    if (c) c->incref();
    if (cls) cls->decref();
    cls = c;
}
InstanceObj::~InstanceObj() {
    if (cls) cls->decref();
}
ClassObj::~ClassObj() {
    for (auto* b : bases)
        if (b) b->decref();
}

// 拆箱标量类型缓存：-2 未计算 / -1 非装箱类 / 其余为 ObjType。
// 装箱判定只看「内建 Integer/Double/Boolean/String 类及其子类」，与
// unboxValue 的语义一一对应；递归只在首次调用发生，之后一次原子读。
int ClassObj::boxedScalarType() const {
    int cached = boxScalar.load(std::memory_order_relaxed);
    if (cached != -2) return cached;
    int r = -1;
    if (isBuiltin) {
        if (name == "Integer") r = (int)ObjType::Int;
        else if (name == "Double") r = (int)ObjType::Float;
        else if (name == "Boolean") r = (int)ObjType::Bool;
        else if (name == "String") r = (int)ObjType::Str;
    }
    if (r < 0) {
        for (auto* b : bases) {
            if (!b) continue;
            int br = b->boxedScalarType();
            if (br >= 0) { r = br; break; }
        }
    }
    boxScalar.store(r, std::memory_order_relaxed);
    return r;
}

// ---------------------------------------------------------------- 相等比较
//
// 递归比较容器的辅助状态：检测自引用/互相引用造成的无限递归。
// `l = []; l.append(l); l == m` 之前会一路递归到栈溢出（SIGSEGV）。
// 这里记录「正在比较的 (x, y) 指针对」，再次遇到同一对说明进了环，
// 按「相等」返回（与 CPython 的处理一致：自引用结构可以自等）。
namespace {
struct EqualityGuard {
    std::vector<std::pair<const void*, const void*>> active;
    int depth = 0;
    // 纯深度上限：非环但极深的嵌套（如 10 万层 list）同样会爆栈。
    // 超过后抛可捕获的 RuntimeError，而不是让进程段错误。
    static constexpr int kMaxDepth = 20000;
};
thread_local EqualityGuard g_eqGuard;

inline bool eqPairActive(const void* x, const void* y) {
    for (auto& p : g_eqGuard.active)
        if (p.first == x && p.second == y) return true;
    return false;
}

// RAII：进入一层容器比较
struct EqScope {
    bool entered = false;
    bool cycle = false;      // 该 (x,y) 已在比较栈里 → 成环
    EqScope(Obj* x, Obj* y, bool enable) {
        if (!enable) return;
        if (g_eqGuard.depth >= EqualityGuard::kMaxDepth)
            throw RuntimeError("递归比较层数过深（可能是无限嵌套的容器结构）");
        if (eqPairActive(x, y)) { cycle = true; return; }
        g_eqGuard.active.emplace_back(x, y);
        g_eqGuard.depth++;
        entered = true;
    }
    ~EqScope() {
        if (entered) {
            g_eqGuard.active.pop_back();
            g_eqGuard.depth--;
        }
    }
};
} // namespace

bool equalValue(const Value& a, const Value& b) {
    if (a.tag == b.tag) {
        switch (a.tag) {
            case TAG_NONE: return true;
            case TAG_BOOL: return a.u.b == b.u.b;
            case TAG_INT: return a.u.i == b.u.i;
            case TAG_FLOAT: return a.u.d == b.u.d;
            case TAG_OBJ: {
                Obj* x = a.u.obj;
                Obj* y = b.u.obj;
                if (x == y) return true;
                if (x->type != y->type) {
                    // 容器与非容器不等
                    return false;
                }
                // 只有容器类比较才需要环检测（标量比较不会递归，进入守卫纯属浪费）
                bool isContainer = (x->type == ObjType::List || x->type == ObjType::Tuple ||
                                    x->type == ObjType::Set  || x->type == ObjType::Dict);
                EqScope scope(x, y, isContainer);
                if (scope.cycle) return true;   // 已在比较栈里 → 环，按相等处理
                switch (x->type) {
                    case ObjType::Str: return a.as<StrObj>()->s == b.as<StrObj>()->s;
                    case ObjType::ByteArray:
                        // bytes 与 bytearray 内容相同即相等（Python 语义）
                        return a.as<ByteArrayObj>()->d == b.as<ByteArrayObj>()->d;
                    case ObjType::List: {
                        auto& xi = a.as<ListObj>()->items;
                        auto& yi = b.as<ListObj>()->items;
                        if (xi.size() != yi.size()) return false;
                        for (size_t i = 0; i < xi.size(); i++)
                            if (!equalValue(xi[i], yi[i])) return false;
                        return true;
                    }
                    case ObjType::Tuple: {
                        auto& xi = a.as<TupleObj>()->items;
                        auto& yi = b.as<TupleObj>()->items;
                        if (xi.size() != yi.size()) return false;
                        for (size_t i = 0; i < xi.size(); i++)
                            if (!equalValue(xi[i], yi[i])) return false;
                        return true;
                    }
                    case ObjType::Set: {
                        auto& xi = a.as<SetObj>()->items;
                        auto& yi = b.as<SetObj>()->items;
                        if (xi.size() != yi.size()) return false;
                        for (auto& v : xi)
                            if (!b.as<SetObj>()->contains(v)) return false;
                        (void)yi;
                        return true;
                    }
                    case ObjType::Dict: {
                        auto* xd = a.as<DictObj>();
                        auto* yd = b.as<DictObj>();
                        if (xd->entries.size() != yd->entries.size()) return false;
                        for (auto& e : xd->entries) {
                            Value out;
                            if (!yd->get(e.first, out)) return false;
                            if (!equalValue(e.second, out)) return false;
                        }
                        return true;
                    }
                    default: return false;
                }
            }
        }
        return false;
    }
    // 跨类型：int/float 数值比较
    if (a.isNum() && b.isNum()) {
        double x = a.isInt() ? (double)a.u.i : a.u.d;
        double y = b.isInt() ? (double)b.u.i : b.u.d;
        return x == y;
    }
    return false;
}

// 整数 hash（finalizer 风格的位混合）
static inline uint64_t hashInt64(int64_t iv) {
    // 有符号 32 位范围内的整数直接用自身作哈希：顺序/稠密整数键在 dict/set
    // 里落进连续桶，探测数组和 entries 都是顺序访问，缓存局部性与 CPython
    // 一致（原先是全量 murmur 混合，500k 顺序键把访问完全打散成随机 miss）。
    // 越界的大整数仍走混合，避免低位有规律的大 ID（如全为 4096 倍数）聚簇。
    if ((uint64_t)(iv + 0x80000000LL) <= 0xFFFFFFFFULL) return (uint64_t)iv;
    uint64_t u = (uint64_t)iv;
    u ^= u >> 33; u *= 0xff51afd7ed558ccdULL;
    u ^= u >> 33; u *= 0xc4ceb9fe1a85ec53ULL;
    u ^= u >> 33;
    return u;
}

uint64_t hashValue(const Value& v) {
    switch (v.tag) {
        case TAG_NONE: return 0x9e3779b97f4a7c15ULL;
        case TAG_BOOL: return v.u.b ? 1231 : 1237;
        case TAG_INT:
            return hashInt64(v.u.i);
        case TAG_FLOAT: {
            double d = v.u.d;
            if (d == 0) d = 0;   // -0.0 == 0.0
            // 整数值的 float 必须与同值 int 落在同一个桶。
            // 曾经只有 |x| < 2^53 走 float 路径，2**53 == 2.0**53 为真但
            // hash 不同 → dict/set 查不到。这里反过来：无损整数按整数算。
            if (d >= -9223372036854775808.0 && d < 9223372036854775808.0 &&
                d == std::floor(d))
                return hashInt64((int64_t)d);
            uint64_t fu;
            memcpy(&fu, &d, 8);
            fu ^= fu >> 33; fu *= 0xff51afd7ed558ccdULL;
            fu ^= fu >> 33;
            return fu;
        }
        case TAG_OBJ: {
            Obj* o = v.u.obj;
            uint64_t h = 14695981039346656037ULL;
            auto mix = [&](const void* data, size_t n) {
                const uint8_t* p = (const uint8_t*)data;
                for (size_t i = 0; i < n; i++) {
                    h ^= p[i];
                    h *= 1099511628211ULL;
                }
            };
            switch (o->type) {
                case ObjType::Str: {
                    auto& s = v.as<StrObj>()->s;
                    mix(s.data(), s.size());
                    return h;
                }
                case ObjType::Tuple: {
                    for (auto& x : v.as<TupleObj>()->items) {
                        uint64_t hx = hashValue(x);
                        mix(&hx, 8);
                    }
                    return h;
                }
                case ObjType::ByteArray: {
                    auto& d = v.as<ByteArrayObj>()->d;
                    if (!d.empty()) mix(d.data(), d.size());
                    return h;
                }
                default: {
                    uint64_t u = (uint64_t)(uintptr_t)o;
                    return u * 0x9e3779b97f4a7c15ULL;
                }
            }
        }
    }
    return 0;
}

// ---------------------------------------------------------------- repr / str
static void reprInto(const Value& v, std::string& out, int depth);

static void reprString(const std::string& s, std::string& out) {
    bool useSingle = s.find('\'') != std::string::npos && s.find('"') == std::string::npos;
    out += useSingle ? "'" : "\"";
    for (char c : s) {
        switch (c) {
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            case '\\': out += "\\\\"; break;
            default:
                if (useSingle && c == '\'') out += "\\'";
                else if (!useSingle && c == '"') out += "\\\"";
                else if ((unsigned char)c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\x%02x", (unsigned char)c);
                    out += buf;
                } else out += c;
        }
    }
    out += useSingle ? "'" : "\"";
}

// bytes / bytearray 的字面量：b'...'，不可打印字节写成 \xNN
static void reprBytesLiteral(const std::vector<uint8_t>& d, std::string& out) {
    out += "b'";
    for (uint8_t c : d) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '\'': out += "\\'"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            default:
                if (c >= 0x20 && c < 0x7f) out += (char)c;
                else {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\x%02x", c);
                    out += buf;
                }
        }
    }
    out += "'";
}

static void reprInto(const Value& v, std::string& out, int depth) {
    if (depth > 32) { out += "..."; return; }
    switch (v.tag) {
        case TAG_NONE: out += "None"; return;
        case TAG_BOOL: out += v.u.b ? "True" : "False"; return;
        case TAG_INT: out += std::to_string(v.u.i); return;
        case TAG_FLOAT: {
            double d = v.u.d;
            if (d != d) { out += "nan"; return; }
            if (d == INFINITY) { out += "inf"; return; }
            if (d == -INFINITY) { out += "-inf"; return; }
            char buf[64];
            if (fabs(d) < 1e16 && d == (double)(int64_t)d) {   // 先判范围再转型，避免越界浮点转整数 UB
                snprintf(buf, sizeof buf, "%.1f", d);
                out += buf;
            } else {
                snprintf(buf, sizeof buf, "%.17g", d);
                // 精简尾零
                std::string s(buf);
                if (s.find('.') != std::string::npos && s.find('e') == std::string::npos) {
                    while (!s.empty() && s.back() == '0') s.pop_back();
                    if (!s.empty() && s.back() == '.') s.pop_back();
                    if (s.empty()) s = "0";
                }
                out += s;
            }
            return;
        }
        case TAG_OBJ: {
            Obj* o = v.u.obj;
            switch (o->type) {
                case ObjType::Str: reprString(v.as<StrObj>()->s, out); return;
                case ObjType::List: {
                    auto& items = v.as<ListObj>()->items;
                    out += "[";
                    for (size_t i = 0; i < items.size(); i++) {
                        if (i) out += ", ";
                        reprInto(items[i], out, depth + 1);
                    }
                    out += "]";
                    return;
                }
                case ObjType::Tuple: {
                    auto& items = v.as<TupleObj>()->items;
                    out += "(";
                    for (size_t i = 0; i < items.size(); i++) {
                        if (i) out += ", ";
                        reprInto(items[i], out, depth + 1);
                    }
                    if (items.size() == 1) out += ",";
                    out += ")";
                    return;
                }
                case ObjType::ByteArray: {
                    auto* b = v.as<ByteArrayObj>();
                    if (!b->frozen) out += "bytearray(";
                    reprBytesLiteral(b->d, out);
                    if (!b->frozen) out += ")";
                    return;
                }
                case ObjType::Set: {
                    auto& items = v.as<SetObj>()->items;
                    if (items.empty()) { out += "set()"; return; }
                    out += "{";
                    for (size_t i = 0; i < items.size(); i++) {
                        if (i) out += ", ";
                        reprInto(items[i], out, depth + 1);
                    }
                    out += "}";
                    return;
                }
                case ObjType::Dict: {
                    auto& es = v.as<DictObj>()->entries;
                    out += "{";
                    for (size_t i = 0; i < es.size(); i++) {
                        if (i) out += ", ";
                        reprInto(es[i].first, out, depth + 1);
                        out += ": ";
                        reprInto(es[i].second, out, depth + 1);
                    }
                    out += "}";
                    return;
                }
                case ObjType::Range: {
                    auto* r = v.as<RangeObj>();
                    out += "range(" + std::to_string(r->start) + ", " +
                           std::to_string(r->stop) + ", " + std::to_string(r->step) + ")";
                    return;
                }
                case ObjType::Func: {
                    auto* f = v.as<FuncObj>();
                    out += "<function " + (f->name.empty() ? std::string("<lambda>") : f->name) + ">";
                    return;
                }
                case ObjType::Class: {
                    out += "<class '" + v.as<ClassObj>()->name + "'>";
                    return;
                }
                case ObjType::Instance: {
                    auto* inst = v.as<InstanceObj>();
                    // __repr__ 方法？
                    out += "<" + (inst->cls ? inst->cls->name : std::string("object")) + " object>";
                    return;
                }
                case ObjType::BoundMethod: {
                    auto* bm = v.as<BoundMethodObj>();
                    std::string fnName = "unknown";
                    if (bm->func.tag == TAG_OBJ && bm->func.u.obj->type == ObjType::Func)
                        fnName = bm->func.as<FuncObj>()->name;
                    out += "<bound method " + fnName + ">";
                    return;
                }
                case ObjType::Module:
                    out += "<module '" + v.as<ModuleObj>()->name + "'>";
                    return;
                case ObjType::Random: out += "<random.Random object>"; return;
                case ObjType::Generator: out += "<generator>"; return;
                case ObjType::Iterator: out += "<iterator>"; return;
                case ObjType::File: {
                    auto* f = v.as<FileObj>();
                    out += "<file '" + f->path + "' (" + f->mode + ")>";
                    return;
                }
                case ObjType::Code: out += "<code object>"; return;
                case ObjType::Slice: {
                    auto* s = v.as<SliceObj>();
                    out += "slice(";
                    if (s->lower.tag == TAG_NONE) out += "None"; else reprInto(s->lower, out, depth + 1);
                    out += ", ";
                    if (s->upper.tag == TAG_NONE) out += "None"; else reprInto(s->upper, out, depth + 1);
                    out += ")";
                    return;
                }
                case ObjType::ExceptionObj: {
                    auto* e = v.as<ExceptionObj>();
                    out += e->type + "('" + e->message + "')";
                    return;
                }
                case ObjType::AstNode: {
                    auto* n = v.as<AstNodeObj>();
                    out += "<ast." + n->typeName + ">";
                    return;
                }
                case ObjType::Token: {
                    auto* t = v.as<TokenObj>();
                    out += "<token " + t->type + " '" + t->text + "'>";
                    return;
                }
                case ObjType::Pattern: {
                    out += "re.compile('" + v.as<PatternObj>()->pattern + "')";
                    return;
                }
                case ObjType::RegexMatch: out += "<match>"; return;
                case ObjType::Cell: {
                    out += "<cell ";
                    reprInto(v.as<CellObj>()->v, out, depth + 1);
                    out += ">";
                    return;
                }
                case ObjType::ArgParser: out += "<ArgumentParser>"; return;
                case ObjType::ArgNamespace: out += "<Namespace>"; return;
                case ObjType::BoundProperty: out += "<property>"; return;
                case ObjType::EnumItem: out += "<enumitem>"; return;
                case ObjType::Task: out += "<task>"; return;
                case ObjType::Lock: out += "<lock>"; return;
            }
            out += "<object>";
            return;
        }
    }
}

std::string reprValue(const Value& v) {
    std::string out;
    reprInto(v, out, 0);
    return out;
}

std::string strValue(const Value& v) {
    switch (v.tag) {
        case TAG_NONE: return "None";
        case TAG_BOOL: return v.u.b ? "True" : "False";
        case TAG_INT: return std::to_string(v.u.i);
        case TAG_FLOAT: {
            double d = v.u.d;
            if (d != d) return "nan";
            if (d == INFINITY) return "inf";
            if (d == -INFINITY) return "-inf";
            char buf[64];
            if (fabs(d) < 1e16 && d == (double)(int64_t)d) {   // 先判范围再转型，避免越界浮点转整数 UB
                snprintf(buf, sizeof buf, "%.1f", d);
                return buf;
            }
            snprintf(buf, sizeof buf, "%.17g", d);
            std::string s(buf);
            if (s.find('.') != std::string::npos && s.find('e') == std::string::npos) {
                while (!s.empty() && s.back() == '0') s.pop_back();
                if (!s.empty() && s.back() == '.') s.pop_back();
                if (s.empty()) s = "0";
            }
            return s;
        }
        case TAG_OBJ: {
            // 实例的 __str__ 方法？
            Obj* o = v.u.obj;
            if (o->type == ObjType::Str) return v.as<StrObj>()->s;
            // 异常对象：str(e) 只给消息（与 Python 一致）
            if (o->type == ObjType::ExceptionObj) {
                auto* e = v.as<ExceptionObj>();
                return e->message.empty() ? e->type : e->message;
            }
            if (o->type == ObjType::Instance) {
                auto* inst = v.as<InstanceObj>();
                if (inst->cls && inst->cls->isException) {
                    if (Value* mv = inst->attr(LAX_UID("message")))
                        return strValue(*mv);
                }
                if (inst->cls) {
                    auto it = inst->cls->methods.find(LAX_UID("__str__"));
                    if (it != inst->cls->methods.end()) {
                        // 需要 VM 调用——通过全局回退：简单实现 __str__ 不回调（避免依赖）
                    }
                }
            }
            std::string out;
            reprInto(v, out, 0);
            return out;
        }
    }
    return "";
}

StrObj* makeStr(const std::string& s) { return new StrObj(s); }

// ---------------------------------------------------------------- 模块全局表
void GlobalTable::set(uint32_t uid, const Value& v) {
    const size_t pi = (size_t)uid >> GlobalPage::kShift;
    if (pi >= pages.size()) pages.resize(pi + 1, nullptr);
    GlobalPage* p = pages[pi];
    if (!p) {
        p = new GlobalPage();
        pages[pi] = p;
    }
    const uint32_t off = uid & GlobalPage::kMask;
    p->v[off] = v;
    if (!p->has(off)) {
        p->present |= (uint64_t)1 << off;
        keys.push_back(uid);
    }
}

bool GlobalTable::erase(uint32_t uid) {
    GlobalPage* p = pageOf(uid);
    if (!p) return false;
    const uint32_t off = uid & GlobalPage::kMask;
    if (!p->has(off)) return false;
    p->present &= ~((uint64_t)1 << off);
    p->v[off] = Value();
    // del 全局是冷路径（模块级 `del name`），线性找一次即可
    for (size_t i = 0; i < keys.size(); i++)
        if (keys[i] == uid) {
            keys.erase(keys.begin() + (ptrdiff_t)i);
            break;
        }
    return true;
}

// ---------------------------------------------------------------- Dict
void DictObj::set(const Value& k, const Value& v) {
    const size_t newIdx = entries.size();
    if (newIdx == entries.capacity())
        entries.reserve(newIdx ? newIdx * 4 : 8);
    if (k.tag == TAG_INT) {
        const int64_t key = k.u.i;
        const uint64_t h = hashInt64(key);
        size_t hit = index.findOrInsert(h, newIdx, [&](size_t i) {
            const Value& ek = entries[i].first;
            return ek.tag == TAG_INT && ek.u.i == key;
        });
        if (hit != HashIndex::kEmpty) {
            entries[hit].second = v;
            return;
        }
        entries.push_back({k, v});
        return;
    }
    uint64_t h = hashValue(k);
    size_t hit = index.findOrInsert(h, newIdx, [&](size_t i) {
        return equalValue(entries[i].first, k);
    });
    if (hit != HashIndex::kEmpty) {
        entries[hit].second = v;
        return;
    }
    entries.push_back({k, v});
}
bool DictObj::get(const Value& k, Value& out) const {
    if (k.tag == TAG_INT) {
        // 整数键热路径：直接按 hashInt64 + 整数比较探测，省掉 hashValue 的
        // 标签分派与 equalValue 的跨类型检查（dict 读写基准里占大头）。
        const auto& slots = index.slots;
        if (slots.empty()) return false;
        const int64_t key = k.u.i;
        const uint32_t fp = HashIndex::fpOf(hashInt64(key));
        const size_t mask = slots.size() - 1;
        for (size_t i = (size_t)fp & mask;; i = (i + 1) & mask) {
            const HashIndex::Slot& s = slots[i];
            if (s.idx == HashIndex::kEmptyIdx) return false;
            if (s.idx != HashIndex::kTombIdx && s.fp == fp) {
                const auto& e = entries[s.idx];
                if (e.first.tag == TAG_INT && e.first.u.i == key) {
                    out = e.second;
                    return true;
                }
            }
        }
    }
    uint64_t h = hashValue(k);
    size_t hit = index.find(h, [&](size_t i) { return equalValue(entries[i].first, k); });
    if (hit == HashIndex::kEmpty) return false;
    out = entries[hit].second;
    return true;
}
// 字符串键哈希：与 hashValue(StrObj) 的 FNV-1a 逐字节一致（空串也落到偏移基）。
static inline uint64_t hashStringKey(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    const uint8_t* p = (const uint8_t*)s.data();
    for (size_t i = 0; i < s.size(); i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

void DictObj::setStr(const std::string& k, const Value& v) {
    const size_t newIdx = entries.size();
    if (newIdx == entries.capacity())
        entries.reserve(newIdx ? newIdx * 4 : 8);
    uint64_t h = hashStringKey(k);
    size_t hit = index.findOrInsert(h, newIdx, [&](size_t i) {
        const Value& key = entries[i].first;
        return key.isObj() && key.u.obj->type == ObjType::Str &&
               key.as<StrObj>()->s == k;
    });
    if (hit != HashIndex::kEmpty) {
        entries[hit].second = v;
        return;
    }
    entries.push_back({Value(new StrObj(k)), v});
}

bool DictObj::getStr(const std::string& k, Value& out) const {
    uint64_t h = hashStringKey(k);
    size_t hit = index.find(h, [&](size_t i) {
        const Value& key = entries[i].first;
        return key.isObj() && key.u.obj->type == ObjType::Str &&
               key.as<StrObj>()->s == k;
    });
    if (hit == HashIndex::kEmpty) return false;
    out = entries[hit].second;
    return true;
}

bool DictObj::remove(const Value& k) {
    uint64_t h = hashValue(k);
    size_t hit = index.find(h, [&](size_t i) { return equalValue(entries[i].first, k); });
    if (hit == HashIndex::kEmpty) return false;
    // 删除要保序：entries 从中间移除后，后面所有下标都要前移，
    // 索引只能整体重建（重建比 unordered_map 版本便宜一个数量级：
    // 现在只是往一块连续数组里重新探测，没有任何堆分配）
    entries.erase(entries.begin() + (ptrdiff_t)hit);
    index.clear();
    index.reserve(entries.size());
    for (size_t i = 0; i < entries.size(); i++)
        index.insert(hashValue(entries[i].first), i);
    return true;
}

// ---------------------------------------------------------------- Set
bool SetObj::add(const Value& v) {
    const size_t newIdx = items.size();
    if (newIdx == items.capacity()) items.reserve(newIdx ? newIdx * 4 : 8);
    uint64_t h = hashValue(v);
    size_t hit = index.findOrInsert(h, newIdx, [&](size_t i) {
        return equalValue(items[i], v);
    });
    if (hit != HashIndex::kEmpty) return false;
    items.push_back(v);
    return true;
}
bool SetObj::contains(const Value& v) const {
    uint64_t h = hashValue(v);
    return index.find(h, [&](size_t i) { return equalValue(items[i], v); }) != HashIndex::kEmpty;
}
bool SetObj::remove(const Value& v) {
    uint64_t h = hashValue(v);
    size_t hit = index.find(h, [&](size_t i) { return equalValue(items[i], v); });
    if (hit == HashIndex::kEmpty) return false;
    items.erase(items.begin() + (ptrdiff_t)hit);
    index.clear();
    for (size_t i = 0; i < items.size(); i++) index.insert(hashValue(items[i]), i);
    return true;
}

PatternObj::~PatternObj() { if (regex) delete (std::regex*)regex; }
RegexMatchObj::~RegexMatchObj() {
    // makeRegexMatch / finditer 构造时 incref 过 pattern（match 对象需要保证
    // 模式活着），这里必须对称释放 —— 之前漏了，每次成功匹配泄漏一个 Pattern。
    if (pattern) pattern->decref();
}

// 提取命名组名表：names[i] 是第 i+1 个捕获组的名字（空串表示匿名）。
// 与 C++ std::regex 编译后的组编号一一对应，供 m.group("name") / m.groupdict() 使用。
std::vector<std::string> extractRegexGroupNames(const std::string& pat) {
    std::vector<std::string> names;
    bool inClass = false;
    size_t gidx = 0;   // 捕获组序号（0-based）
    for (size_t i = 0; i < pat.size(); i++) {
        char c = pat[i];
        if (c == '\\' && i + 1 < pat.size()) { i++; continue; }
        if (inClass) { if (c == ']') inClass = false; continue; }
        if (c == '[') { inClass = true; continue; }
        if (c != '(') continue;
        if (i + 1 < pat.size() && pat[i + 1] == '?') {
            if (pat.compare(i, 4, "(?P<") == 0) {
                size_t j = i + 4;
                std::string name;
                while (j < pat.size() && pat[j] != '>') name += pat[j++];
                if (j < pat.size()) {
                    if (names.size() <= gidx) names.resize(gidx + 1);
                    names[gidx] = name;
                }
                gidx++;
                i = j;
                continue;
            }
            char k = (i + 2 < pat.size()) ? pat[i + 2] : 0;
            if (k == ':' || k == '=' || k == '!') continue;   // 非捕获 / 前瞻
            if (k == '<' && i + 3 < pat.size() && (pat[i + 3] == '=' || pat[i + 3] == '!')) continue;
            if (k == 'P' && i + 3 < pat.size() && pat[i + 3] == '=') continue;   // 反向引用
        }
        gidx++;   // 普通捕获组
    }
    return names;
}

// 模式预处理：
//   1) C++ std::regex 的 ECMAScript 引擎不支持命名组，把 (?P<name>...) 降级为普通
//      捕获组 (...)，(?P=name) 降级为数字反向引用 \N；组名映射保留在 PatternObj::groupNames，
//      由 m.group("name") / m.groupdict() 按编号读取。
//   2) DOTALL：ECMAScript 无 dotall 选项，把未转义、不在字符类内的 '.' 换成 [\s\S]。
static std::string preprocessRegexPattern(const std::string& pat, int flags) {
    bool needDotall = (flags & 1) != 0;
    bool needNamed = pat.find("(?P<") != std::string::npos ||
                     pat.find("(?P=") != std::string::npos;
    if (!needDotall && !needNamed) return pat;
    std::vector<std::string> names = needNamed ? extractRegexGroupNames(pat)
                                               : std::vector<std::string>{};
    auto groupIndexOf = [&](const std::string& name) -> int {
        for (size_t k = 0; k < names.size(); k++)
            if (names[k] == name) return (int)k + 1;
        return -1;
    };
    std::string out;
    bool inClass = false;
    for (size_t i = 0; i < pat.size(); i++) {
        char c = pat[i];
        if (c == '\\' && i + 1 < pat.size()) { out += c; out += pat[++i]; continue; }
        if (c == '[') inClass = true;
        else if (c == ']') inClass = false;
        if (!inClass && pat.compare(i, 4, "(?P<") == 0) {
            out += '(';
            i += 4;
            while (i < pat.size() && pat[i] != '>') i++;
            if (i < pat.size()) i++;   // 消耗 '>'
            i--;                       // for 循环会 ++i
            continue;
        }
        if (!inClass && pat.compare(i, 4, "(?P=") == 0) {
            size_t j = i + 4;
            std::string name;
            while (j < pat.size() && pat[j] != ')') name += pat[j++];
            int idx = groupIndexOf(name);
            if (idx > 0) out += "\\" + std::to_string(idx);
            else out += "(?";          // 未知组名 → 交给 std::regex 报语法错
            i = j;                     // 消耗 ')'
            continue;
        }
        if (c == '.' && needDotall && !inClass) out += "[\\s\\S]";
        else out += c;
    }
    return out;
}

void* compileRegexWithFlags(const std::string& pat, int flags) {
    try {
        auto opt = std::regex_constants::ECMAScript;
        if (flags & 2) opt |= std::regex_constants::icase;   // re.IGNORECASE
        return new std::regex(preprocessRegexPattern(pat, flags), opt);
    } catch (std::regex_error& e) {
        throw RuntimeError(strfmt("re.error: 无效的正则 '", pat, "': ", e.what()));
    }
}

static void collectRegexGroups(const std::smatch& sm, size_t base, RegexHit& hit) {
    for (size_t i = 0; i < sm.size(); i++)
        hit.groups.push_back({sm[i].matched,
                              {base + (size_t)sm.position(i), (size_t)sm.length(i)}});
}

std::vector<RegexHit> regexFindAll(PatternObj* p, const std::string& subj, int mode) {
    std::vector<RegexHit> out;
    auto* re = static_cast<std::regex*>(p->regex);
    bool multiline = (p->flags & 4) != 0;   // re.MULTILINE：^/$ 逐行生效

    // 非多行只有一行（整串）；多行按 '\n' 拆行，保留各行起始绝对偏移，
    // 行内容不含 '\n'，于是 std::regex 默认的 ^/$ 正好锚定每行首尾。
    std::vector<std::pair<size_t, std::string>> lines;
    if (multiline) {
        size_t start = 0;
        while (true) {
            size_t nl = subj.find('\n', start);
            if (nl == std::string::npos) { lines.push_back({start, subj.substr(start)}); break; }
            lines.push_back({start, subj.substr(start, nl - start)});
            start = nl + 1;
        }
    } else {
        lines.push_back({0, subj});
    }

    try {
        for (auto& [base, line] : lines) {
            if (mode == 2) {   // fullmatch：整行（非多行即整串）
                std::smatch sm;
                if (std::regex_match(line, sm, *re)) {
                    RegexHit h; collectRegexGroups(sm, base, h); out.push_back(std::move(h));
                }
                continue;
            }
            if (mode == 1) {   // match：锚定行/串首
                std::smatch sm;
                if (std::regex_search(line, sm, *re, std::regex_constants::match_continuous)) {
                    RegexHit h; collectRegexGroups(sm, base, h); out.push_back(std::move(h));
                }
                continue;
            }
            // mode 0 (search 首命中) / 3 (findall 全部命中)
            for (auto it = std::sregex_iterator(line.begin(), line.end(), *re);
                 it != std::sregex_iterator(); ++it) {
                RegexHit h; collectRegexGroups(*it, base, h); out.push_back(std::move(h));
                if (mode == 0) break;
            }
            if (mode == 0 && !out.empty()) break;
        }
    } catch (std::regex_error& e) {
        throw RuntimeError(strfmt("re.error: ", e.what()));
    }
    return out;
}

Value makeRegexMatch(PatternObj* p, const std::string& subj, int mode) {
    auto hits = regexFindAll(p, subj, mode);
    if (hits.empty()) return Value();
    auto* m = new RegexMatchObj();
    m->subject = subj;
    m->pattern = p;
    p->incref();
    m->spans = std::move(hits[0].groups);
    return Value(m);
}

// ---------------------------------------------------------------- 比较（排序用）
static int compareValues(const Value& a, const Value& b) {
    // 两边都是整数时走整数比较：先转 double 再比，2**53 以上会把相邻的
    // 两个整数压成同一个值，排序结果出现「相等」的假象。
    if (a.tag == TAG_INT && b.tag == TAG_INT)
        return a.u.i < b.u.i ? -1 : (a.u.i > b.u.i ? 1 : 0);
    if (a.isNum() && b.isNum()) {
        double x = a.isInt() ? (double)a.u.i : a.u.d;
        double y = b.isInt() ? (double)b.u.i : b.u.d;
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    if (a.tag == TAG_OBJ && b.tag == TAG_OBJ && a.u.obj->type == ObjType::Str &&
        b.u.obj->type == ObjType::Str) {
        int c = a.as<StrObj>()->s.compare(b.as<StrObj>()->s);
        return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    if (a.tag == TAG_BOOL && b.tag == TAG_BOOL)
        return a.u.b == b.u.b ? 0 : (a.u.b ? 1 : -1);
    // 不可比较的类型必须报错。
    // 原来 fallback 按 repr 字符串排，于是 sorted([3,"a",2]) 静默返回
    // ["a", 2, 3] —— 一个看起来成功、实际毫无意义的顺序。
    throw RuntimeError(strfmt("TypeError: 无法比较 '", typeNameOf(a),
                              "' 与 '", typeNameOf(b), "'"));
}

// ---------------------------------------------------------------- 下标
static bool normalizeIndex(int64_t i, size_t len, size_t& out) {
    if (i < 0) i += (int64_t)len;
    if (i < 0 || i >= (int64_t)len) return false;
    out = (size_t)i;
    return true;
}

bool getIndex(VM& vm, const Value& container, const Value& idx, Value& out) {
    (void)vm;
    if (container.isObj() && container.u.obj->type == ObjType::Str) {
        // 字符串按 UTF-8 码点索引/切片（Python 语义）；bytearray/bytes 才按字节。
        std::vector<std::string> chars = utf8Chars(container.as<StrObj>()->s);
        int64_t len = (int64_t)chars.size();
        if (idx.isInt()) {
            int64_t i = idx.u.i;
            if (i < 0) i += len;
            if (i < 0 || i >= len) {
                vm.runtimeError(strfmt("IndexError: 字符串下标越界: ", idx.u.i));
            }
            out = Value(makeStr(chars[(size_t)i]));
            return true;
        }
        if (idx.isObj() && idx.u.obj->type == ObjType::Slice) {
            auto* sl = idx.as<SliceObj>();
            int64_t step = sl->step.tag == TAG_INT ? sl->step.u.i : 1;
            if (step == 0) vm.runtimeError("ValueError: 切片步长不能为 0");
            int64_t start = sl->lower.tag == TAG_INT ? sl->lower.u.i
                          : (sl->lower.tag == TAG_NONE ? (step > 0 ? 0 : len - 1) : -1);
            int64_t stop = sl->upper.tag == TAG_INT ? sl->upper.u.i
                         : (sl->upper.tag == TAG_NONE ? (step > 0 ? len : -len - 1)
                                                        : (step > 0 ? len : -len - 1));
            auto fix = [&](int64_t x) {
                if (x < 0) x += len;
                if (x < 0) x = step > 0 ? 0 : -1;
                if (x > len) x = step > 0 ? len : len - 1;
                return x;
            };
            start = fix(start);
            stop = fix(stop);
            std::string r;
            if (step > 0)
                for (int64_t i = start; i < stop; i += step) r += chars[(size_t)i];
            else
                for (int64_t i = start; i > stop; i += step) r += chars[(size_t)i];
            out = Value(makeStr(r));
            return true;
        }
        vm.runtimeError("TypeError: 字符串下标必须是整数或切片");
    }
    if (container.isObj() && container.u.obj->type == ObjType::List) {
        auto& items = container.as<ListObj>()->items;
        if (idx.isInt()) {
            size_t i;
            if (!normalizeIndex(idx.u.i, items.size(), i))
                vm.runtimeError(strfmt("IndexError: 列表下标越界: ", idx.u.i));
            out = items[i];
            return true;
        }
        if (idx.isObj() && idx.u.obj->type == ObjType::Slice) {
            auto* sl = idx.as<SliceObj>();
            int64_t len = (int64_t)items.size();
            int64_t step = sl->step.tag == TAG_INT ? sl->step.u.i : 1;
            if (step == 0) vm.runtimeError("ValueError: 切片步长不能为 0");
            int64_t start = sl->lower.tag == TAG_INT ? sl->lower.u.i
                          : (sl->lower.tag == TAG_NONE ? (step > 0 ? 0 : len - 1) : -1);
            int64_t stop = sl->upper.tag == TAG_INT ? sl->upper.u.i
                         : (sl->upper.tag == TAG_NONE ? (step > 0 ? len : -len - 1)
                                                        : (step > 0 ? len : -len - 1));
            auto fix = [&](int64_t x) {
                if (x < 0) x += len;
                if (x < 0) x = step > 0 ? 0 : -1;
                if (x > len) x = step > 0 ? len : len - 1;
                return x;
            };
            start = fix(start); stop = fix(stop);
            auto* r = new ListObj();
            if (step > 0)
                for (int64_t i = start; i < stop; i += step) r->items.push_back(items[i]);
            else
                for (int64_t i = start; i > stop; i += step) r->items.push_back(items[i]);
            out = Value(r);
            return true;
        }
        vm.runtimeError("TypeError: 列表下标必须是整数或切片");
    }
    if (container.isObj() && container.u.obj->type == ObjType::Tuple) {
        auto& items = container.as<TupleObj>()->items;
        if (idx.isInt()) {
            size_t i;
            if (!normalizeIndex(idx.u.i, items.size(), i))
                vm.runtimeError(strfmt("IndexError: 元组下标越界: ", idx.u.i));
            out = items[i];
            return true;
        }
        if (idx.isObj() && idx.u.obj->type == ObjType::Slice) {
            auto* sl = idx.as<SliceObj>();
            int64_t len = (int64_t)items.size();
            int64_t step = sl->step.tag == TAG_INT ? sl->step.u.i : 1;
            int64_t start = sl->lower.tag == TAG_INT ? sl->lower.u.i : (step > 0 ? 0 : len - 1);
            int64_t stop = sl->upper.tag == TAG_INT ? sl->upper.u.i : (step > 0 ? len : -len - 1);
            auto fix = [&](int64_t x) {
                if (x < 0) x += len;
                if (x < 0) x = step > 0 ? 0 : -1;
                if (x > len) x = step > 0 ? len : len - 1;
                return x;
            };
            start = fix(start); stop = fix(stop);
            auto* r = new TupleObj();
            if (step > 0)
                for (int64_t i = start; i < stop; i += step) r->items.push_back(items[i]);
            else
                for (int64_t i = start; i > stop; i += step) r->items.push_back(items[i]);
            out = Value(r);
            return true;
        }
        vm.runtimeError("TypeError: 元组下标必须是整数或切片");
    }
    if (container.isObj() && container.u.obj->type == ObjType::ByteArray) {
        auto* ba = container.as<ByteArrayObj>();
        auto& d = ba->d;
        if (idx.isInt()) {
            size_t i;
            if (!normalizeIndex(idx.u.i, d.size(), i))
                vm.runtimeError(strfmt("IndexError: ", typeNameOf(container),
                                       " 下标越界: ", idx.u.i));
            out = Value((int64_t)d[i]);
            return true;
        }
        if (idx.isObj() && idx.u.obj->type == ObjType::Slice) {
            auto* sl = idx.as<SliceObj>();
            int64_t len = (int64_t)d.size();
            int64_t step = sl->step.tag == TAG_INT ? sl->step.u.i : 1;
            if (step == 0) vm.runtimeError("ValueError: 切片步长不能为 0");
            int64_t start = sl->lower.tag == TAG_INT ? sl->lower.u.i
                          : (sl->lower.tag == TAG_NONE ? (step > 0 ? 0 : len - 1) : -1);
            int64_t stop = sl->upper.tag == TAG_INT ? sl->upper.u.i
                         : (sl->upper.tag == TAG_NONE ? (step > 0 ? len : -len - 1)
                                                        : (step > 0 ? len : -len - 1));
            auto fix = [&](int64_t x) {
                if (x < 0) x += len;
                if (x < 0) x = step > 0 ? 0 : -1;
                if (x > len) x = step > 0 ? len : len - 1;
                return x;
            };
            start = fix(start); stop = fix(stop);
            auto* r = new ByteArrayObj();
            r->frozen = ba->frozen;
            if (step > 0)
                for (int64_t i = start; i < stop; i += step) r->d.push_back(d[i]);
            else
                for (int64_t i = start; i > stop; i += step) r->d.push_back(d[i]);
            out = Value(r);
            return true;
        }
        vm.runtimeError(strfmt("TypeError: ", typeNameOf(container), " 下标必须是整数或切片"));
    }
    if (container.isObj() && container.u.obj->type == ObjType::Dict) {
        if (!container.as<DictObj>()->get(idx, out))
            vm.runtimeError(strfmt("KeyError: ", reprValue(idx)));
        return true;
    }
    if (container.isObj() && container.u.obj->type == ObjType::Instance) {
        auto* inst = container.as<InstanceObj>();
        // 结构化绑定/通用键访问：Instance 的 attrs 作为下标目标
        if (idx.isObj() && idx.u.obj->type == ObjType::Str) {
            if (Value* fv = inst->attr(internUid(idx.as<StrObj>()->s))) { out = *fv; return true; }

        }
        // __getitem__ 方法（类方法或实例属性上注册的）
        // 类方法需要注入 self；实例属性上挂的 native 方法已闭包捕获状态、只收 key。
        Value getter;
        bool hasGetter = false;
        bool fromClass = false;
        if (inst->cls) {
            auto it = inst->cls->methods.find(LAX_UID("__getitem__"));
            if (it != inst->cls->methods.end()) {
                getter = it->second;
                hasGetter = true;
                fromClass = true;
            }
        }
        if (!hasGetter) {
            if (Value* fv = inst->attr(LAX_UID("__getitem__"))) {
                getter = *fv;
                hasGetter = true;
            }
        }
        if (hasGetter) {
            CallArgs a;
            if (fromClass) {
                a.pos.reserve(2);
                a.pos.push_back(container);
            }
            a.pos.push_back(idx);
            out = vm.callValue(getter, a);
            return true;
        }
        vm.runtimeError("TypeError: 对象不支持下标访问");
    }
    vm.runtimeError(strfmt("类型 '", typeNameOf(container), "' 不支持下标访问"));
}

void appendBytesFrom(VM& vm, std::vector<uint8_t>& out, const Value& src, const char* who) {
    if (src.isNone()) return;
    if (src.isObj() && src.u.obj->type == ObjType::ByteArray) {
        auto& d = src.as<ByteArrayObj>()->d;
        if (&d == &out) {
            // ba.extend(ba)：out.insert 的区间来自 out 自己，容量不足时
            // 重新分配会让区间指针失效（UB）。先快照。
            std::vector<uint8_t> snap = d;
            out.insert(out.end(), snap.begin(), snap.end());
            return;
        }
        out.insert(out.end(), d.begin(), d.end());
        return;
    }
    if (src.isObj() && src.u.obj->type == ObjType::Str) {
        auto& s = src.as<StrObj>()->s;
        out.insert(out.end(), s.begin(), s.end());
        return;
    }
    Value it = makeIterator(vm, src);
    Value item;
    bool has = false;
    while (iterNext(vm, it, item, has)) {
        int64_t b;
        if (item.isInt()) b = item.u.i;
        else if (item.isBool()) b = item.u.b ? 1 : 0;
        else vm.runtimeError(strfmt("TypeError: ", who, " 需要 0..255 的整数元素，得到 ",
                                    typeNameOf(item)));
        if (b < 0 || b > 255) vm.runtimeError(strfmt("ValueError: 字节值超出范围: ", b));
        out.push_back((uint8_t)b);
    }
}

void setIndex(VM& vm, const Value& container, const Value& idx, const Value& v) {
    if (container.isObj() && container.u.obj->type == ObjType::ByteArray) {
        auto* ba = container.as<ByteArrayObj>();
        if (ba->frozen) vm.runtimeError("TypeError: bytes 对象不可修改");
        auto& d = ba->d;
        if (idx.isInt()) {
            size_t i;
            if (!normalizeIndex(idx.u.i, d.size(), i))
                vm.runtimeError(strfmt("IndexError: bytearray 下标越界: ", idx.u.i));
            int64_t b = v.isInt() ? v.u.i : (v.isBool() ? (v.u.b ? 1 : 0) : -1);
            if (b < 0 || b > 255) {
                if (!v.isInt() && !v.isBool())
                    vm.runtimeError(strfmt("TypeError: 字节值必须是整数，得到 ", typeNameOf(v)));
                vm.runtimeError(strfmt("ValueError: 字节值超出范围: ", b));
            }
            d[i] = (uint8_t)b;
            return;
        }
        if (idx.isObj() && idx.u.obj->type == ObjType::Slice) {
            auto* sl = idx.as<SliceObj>();
            int64_t len = (int64_t)d.size();
            int64_t step = sl->step.tag == TAG_INT ? sl->step.u.i : 1;
            if (step != 1) vm.runtimeError("ValueError: bytearray 切片赋值仅支持步长 1");
            int64_t start = sl->lower.tag == TAG_INT ? sl->lower.u.i : 0;
            int64_t stop = sl->upper.tag == TAG_INT ? sl->upper.u.i : len;
            if (start < 0) start += len;
            if (stop < 0) stop += len;
            if (start < 0) start = 0;
            if (stop > len) stop = len;
            if (stop < start) stop = start;
            std::vector<uint8_t> repl;
            appendBytesFrom(vm, repl, v, "bytearray 切片赋值");
            d.erase(d.begin() + start, d.begin() + stop);
            d.insert(d.begin() + start, repl.begin(), repl.end());
            return;
        }
        vm.runtimeError("TypeError: bytearray 下标必须是整数或切片");
    }
    if (container.isObj() && container.u.obj->type == ObjType::List) {
        auto* list = container.as<ListObj>();
        if (idx.isInt()) {
            size_t i;
            int64_t n = idx.u.i;
            if (n < 0) n += (int64_t)list->items.size();
            if (n < 0 || n >= (int64_t)list->items.size())
                vm.runtimeError(strfmt("IndexError: 列表下标越界: ", idx.u.i));
            list->items[n] = v;
            return;
        }
        if (idx.isObj() && idx.u.obj->type == ObjType::Slice) {
            auto* sl = idx.as<SliceObj>();
            // 切片赋值：仅支持等长替换（简单实现）
            auto& items = list->items;
            int64_t len = (int64_t)items.size();
            int64_t step = sl->step.tag == TAG_INT ? sl->step.u.i : 1;
            int64_t start = sl->lower.tag == TAG_INT ? sl->lower.u.i : (step > 0 ? 0 : len - 1);
            int64_t stop = sl->upper.tag == TAG_INT ? sl->upper.u.i : (step > 0 ? len : -len - 1);
            auto fix = [&](int64_t x) {
                if (x < 0) x += len;
                if (x < 0) x = step > 0 ? 0 : -1;
                if (x > len) x = step > 0 ? len : len - 1;
                return x;
            };
            start = fix(start); stop = fix(stop);
            std::vector<size_t> positions;
            if (step > 0) for (int64_t i = start; i < stop; i += step) positions.push_back(i);
            else for (int64_t i = start; i > stop; i += step) positions.push_back(i);
            if (v.isObj() && v.u.obj->type == ObjType::List) {
                auto& src = v.as<ListObj>()->items;
                if (src.size() != positions.size())
                    vm.runtimeError("ValueError: 切片赋值长度不匹配");
                for (size_t i = 0; i < positions.size(); i++) items[positions[i]] = src[i];
                return;
            }
            if (v.isObj() && v.u.obj->type == ObjType::Tuple) {
                auto& src = v.as<TupleObj>()->items;
                if (src.size() != positions.size())
                    vm.runtimeError("ValueError: 切片赋值长度不匹配");
                for (size_t i = 0; i < positions.size(); i++) items[positions[i]] = src[i];
                return;
            }
            vm.runtimeError("TypeError: 切片赋值需要列表或元组");
        }
        vm.runtimeError("TypeError: 列表下标必须是整数或切片");
    }
    if (container.isObj() && container.u.obj->type == ObjType::Dict) {
        container.as<DictObj>()->set(idx, v);
        return;
    }
    if (container.isObj() && container.u.obj->type == ObjType::Instance) {
        auto* inst = container.as<InstanceObj>();
        // 与 getIndex 一致：类方法需要注入 self；实例属性上挂的 native 方法
        // 已闭包捕获状态、只收 (key, value)。
        Value setter;
        bool hasSetter = false;
        bool fromClass = false;
        if (inst->cls) {
            auto it = inst->cls->methods.find(LAX_UID("__setitem__"));
            if (it != inst->cls->methods.end()) {
                setter = it->second;
                hasSetter = true;
                fromClass = true;
            }
        }
        if (!hasSetter) {
            if (Value* fv = inst->attr(LAX_UID("__setitem__"))) {
                setter = *fv;
                hasSetter = true;
            }
        }
        if (hasSetter) {
            CallArgs a;
            if (fromClass) a.pos.push_back(container);
            a.pos.push_back(idx);
            a.pos.push_back(v);
            vm.callValue(setter, a);
            return;
        }
        vm.runtimeError("TypeError: 对象不支持下标赋值");
    }
    vm.runtimeError(strfmt("类型 '", typeNameOf(container), "' 不支持下标赋值"));
}

void delIndex(VM& vm, const Value& container, const Value& idx) {
    if (container.isObj() && container.u.obj->type == ObjType::List) {
        auto* list = container.as<ListObj>();
        if (idx.isInt()) {
            int64_t n = idx.u.i;
            if (n < 0) n += (int64_t)list->items.size();
            if (n < 0 || n >= (int64_t)list->items.size())
                vm.runtimeError(strfmt("IndexError: 列表下标越界: ", idx.u.i));
            list->items.erase(list->items.begin() + n);
            return;
        }
        if (idx.isObj() && idx.u.obj->type == ObjType::Slice) {
            auto* sl = idx.as<SliceObj>();
            auto& items = list->items;
            int64_t len = (int64_t)items.size();
            int64_t step = sl->step.tag == TAG_INT ? sl->step.u.i : 1;
            if (step == 0) vm.runtimeError("ValueError: 切片步长不能为 0");
            int64_t start = sl->lower.tag == TAG_INT ? sl->lower.u.i : (step > 0 ? 0 : len - 1);
            int64_t stop = sl->upper.tag == TAG_INT ? sl->upper.u.i : (step > 0 ? len : -len - 1);
            auto fix = [&](int64_t x) {
                if (x < 0) x += len;
                if (x < 0) x = step > 0 ? 0 : -1;
                if (x > len) x = step > 0 ? len : len - 1;
                return x;
            };
            start = fix(start); stop = fix(stop);
            std::vector<int64_t> positions;
            if (step > 0) for (int64_t i = start; i < stop; i += step) positions.push_back(i);
            else for (int64_t i = start; i > stop; i += step) positions.push_back(i);
            std::sort(positions.begin(), positions.end(), std::greater<int64_t>());
            for (int64_t i : positions) items.erase(items.begin() + i);
            return;
        }
        vm.runtimeError("TypeError: 列表下标必须是整数或切片");
    }
    if (container.isObj() && container.u.obj->type == ObjType::Dict) {
        if (!container.as<DictObj>()->remove(idx))
            vm.runtimeError(strfmt("KeyError: ", reprValue(idx)));
        return;
    }
    if (container.isObj() && container.u.obj->type == ObjType::Instance) {
        auto* inst = container.as<InstanceObj>();
        if (inst->cls) {
            auto it = inst->cls->methods.find(LAX_UID("__delitem__"));
            if (it != inst->cls->methods.end()) {
                CallArgs a;
                a.pos.push_back(idx);
                BoundMethodObj* bm = new BoundMethodObj();
                bm->self = container;
                bm->func = it->second;
                Value bmv(bm);
                vm.callValue(bmv, a);
                return;
            }
        }
        vm.runtimeError("TypeError: 对象不支持 del obj[key]（未定义 __delitem__）");
    }
    vm.runtimeError(strfmt("TypeError: 类型 '", typeNameOf(container),
                               "' 不支持下标删除"));
}

// ---------------------------------------------------------------- 数值运算辅助
bool binaryOpValues(int op, const Value& a, const Value& b, Value& out, VM& vm);
// op 编码与 Op 枚举一致（OP_BINARY_ADD 等）

// ---------------------------------------------------------------- 字符串方法表
static Value selfStr(VM& vm, Value self, CallArgs& args) {
    (void)vm; (void)args;
    return self;
}

// 把 find/rfind/index 的 start/end 归一化成 [b, e)：
// 负数从尾部算，越界夹紧。原来这三个方法完全忽略 start/end，
// "abcabc".find("c", 2) 与 "abcabc".find("c") 结果一样。
static void sliceRange(CallArgs& a, int64_t len, int64_t& b, int64_t& e) {
    Value bv = a.get("start", 1, Value());
    Value ev = a.get("end", 2, Value());
    b = bv.isInt() ? bv.u.i : 0;
    e = ev.isInt() ? ev.u.i : len;
    if (b < 0) b += len;
    if (e < 0) e += len;
    if (b < 0) b = 0;
    if (e < 0) e = 0;
    if (b > len) b = len;
    if (e > len) e = len;
}

const std::unordered_map<std::string, NativeMethod>& strMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"upper", [](VM&, Value s, CallArgs&) -> Value {
            std::string r = s.as<StrObj>()->s;
            for (auto& c : r) c = toupper((unsigned char)c);
            return Value(makeStr(r));
        }},
        {"lower", [](VM&, Value s, CallArgs&) -> Value {
            std::string r = s.as<StrObj>()->s;
            for (auto& c : r) c = tolower((unsigned char)c);
            return Value(makeStr(r));
        }},
        {"title", [](VM&, Value s, CallArgs&) -> Value {
            std::string r = s.as<StrObj>()->s;
            bool start = true;
            for (auto& c : r) {
                unsigned char uc = (unsigned char)c;
                if (isalpha(uc)) {
                    c = (char)(start ? toupper(uc) : tolower(uc));
                    start = false;
                } else start = true;
            }
            return Value(makeStr(r));
        }},
        {"capitalize", [](VM&, Value s, CallArgs&) -> Value {
            std::string r = s.as<StrObj>()->s;
            for (auto& c : r) c = tolower((unsigned char)c);
            if (!r.empty()) r[0] = toupper((unsigned char)r[0]);
            return Value(makeStr(r));
        }},
        {"strip", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            // chars 为 None 按空白；显式给出时按「字符集合」剥离（Python 语义）
            Value cv = a.get("chars", 0, Value());
            std::string set = cv.isNone() ? std::string(" \t\n\r\f\v") : strValue(cv);
            size_t b = str.find_first_not_of(set);
            if (b == std::string::npos) return Value(makeStr(""));
            size_t e = str.find_last_not_of(set);
            return Value(makeStr(str.substr(b, e - b + 1)));
        }},
        {"trim", [](VM& vm, Value s, CallArgs& a) -> Value {
            return strMethods().at("strip")(vm, s, a);
        }},
        {"lstrip", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            Value cv = a.get("chars", 0, Value());
            std::string set = cv.isNone() ? std::string(" \t\n\r\f\v") : strValue(cv);
            size_t b = str.find_first_not_of(set);
            return Value(makeStr(b == std::string::npos ? "" : str.substr(b)));
        }},
        {"rstrip", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            Value cv = a.get("chars", 0, Value());
            std::string set = cv.isNone() ? std::string(" \t\n\r\f\v") : strValue(cv);
            size_t e = str.find_last_not_of(set);
            return Value(makeStr(e == std::string::npos ? "" : str.substr(0, e + 1)));
        }},
        {"split", [](VM& vm, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            Value sepV = a.get("sep", 0, Value());
            Value maxV = a.get("maxsplit", 1, Value());
            auto* result = new ListObj();
            if (sepV.isNone()) {
                // 按空白分割 + 压缩
                size_t i = 0;
                int64_t max = maxV.isInt() ? maxV.u.i : -1;
                int64_t count = 0;
                while (i < str.size()) {
                    while (i < str.size() && isspace((unsigned char)str[i])) i++;
                    if (i >= str.size()) break;
                    if (max >= 0 && count >= max) {
                        // 剩余作为最后一段
                        std::string rest;
                        while (i < str.size()) rest += str[i++];
                        result->items.push_back(Value(makeStr(rest)));
                        break;
                    }
                    size_t j = i;
                    while (j < str.size() && !isspace((unsigned char)str[j])) j++;
                    result->items.push_back(Value(makeStr(str.substr(i, j - i))));
                    count++;
                    i = j;
                }
                return Value(result);
            }
            std::string sep = strValue(sepV);
            if (sep.empty()) vm.runtimeError("split() 分隔符不能为空");
            int64_t max = maxV.isInt() ? maxV.u.i : -1;
            size_t pos = 0;
            int64_t count = 0;
            while (true) {
                if (max >= 0 && count >= max) {
                    result->items.push_back(Value(makeStr(str.substr(pos))));
                    break;
                }
                size_t npos = str.find(sep, pos);
                if (npos == std::string::npos) {
                    result->items.push_back(Value(makeStr(str.substr(pos))));
                    break;
                }
                result->items.push_back(Value(makeStr(str.substr(pos, npos - pos))));
                pos = npos + sep.size();
                count++;
            }
            return Value(result);
        }},
        {"rsplit", [](VM& vm, Value s, CallArgs& a) -> Value {
            // 从右往左切，最多 maxsplit 次（<0 不限）。
            // 原来是「简化：等同 split」，既忽略 maxsplit 又从左边切，
            // 于是 "a,b,c".rsplit(",", 1) 得到 ["a","b","c"]。
            auto& str = s.as<StrObj>()->s;
            Value sepV = a.get("sep", 0, Value());
            Value maxV = a.get("maxsplit", 1, Value());
            int64_t maxsplit = maxV.isInt() ? maxV.u.i : -1;
            auto* result = new ListObj();
            std::vector<std::string> parts;
            if (sepV.isNone()) {
                // 空白模式：从右数 maxsplit 段，左侧剩余整体作为一段
                size_t i = str.size();
                int64_t cnt = 0;
                while (i > 0 && (maxsplit < 0 || cnt < maxsplit)) {
                    while (i > 0 && isspace((unsigned char)str[i - 1])) i--;
                    if (i == 0) break;
                    size_t j = i;
                    while (j > 0 && !isspace((unsigned char)str[j - 1])) j--;
                    parts.push_back(str.substr(j, i - j));
                    i = j;
                    cnt++;
                }
                if (i > 0) {
                    size_t e = i;
                    while (e > 0 && isspace((unsigned char)str[e - 1])) e--;
                    if (e > 0) parts.push_back(str.substr(0, e));
                }
            } else {
                std::string sep = strValue(sepV);
                if (sep.empty()) vm.runtimeError("ValueError: 空分隔符");
                size_t end = str.size();
                int64_t cnt = 0;
                while (maxsplit < 0 || cnt < maxsplit) {
                    if (end < sep.size()) break;
                    size_t p = str.rfind(sep, end - 1);
                    if (p == std::string::npos) break;
                    if (p + sep.size() > end) break;
                    parts.push_back(str.substr(p + sep.size(), end - p - sep.size()));
                    end = p;
                    cnt++;
                }
                parts.push_back(str.substr(0, end));
            }
            for (auto it = parts.rbegin(); it != parts.rend(); ++it)
                result->items.push_back(Value(makeStr(*it)));
            return Value(result);
        }},
        {"splitlines", [](VM&, Value s, CallArgs&) -> Value {
            auto& str = s.as<StrObj>()->s;
            auto* result = new ListObj();
            size_t start = 0;
            for (size_t i = 0; i < str.size(); i++) {
                if (str[i] == '\n') {
                    result->items.push_back(Value(makeStr(str.substr(start, i - start))));
                    start = i + 1;
                }
            }
            if (start < str.size())
                result->items.push_back(Value(makeStr(str.substr(start))));
            return Value(result);
        }},
        {"join", [](VM& vm, Value s, CallArgs& a) -> Value {
            std::string sep = s.as<StrObj>()->s;
            Value it = a.get("iterable", 0, Value());
            std::string out;
            Value iter = makeIterator(vm, it);
            Value item;
            bool has = false;
            bool first = true;
            while (iterNext(vm, iter, item, has)) {
                if (!first) out += sep;
                out += strValue(item);
                first = false;
            }
            return Value(makeStr(out));
        }},
        {"replace", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string oldS = strValue(a.get("old", 0, Value()));
            std::string newS = strValue(a.get("new", 1, Value()));
            int64_t count = a.get("count", 2, Value(-1)).isInt() ? a.get("count", 2, Value(-1)).u.i : -1;
            if (oldS.empty()) return Value(makeStr(str));
            std::string r;
            size_t pos = 0;
            int64_t n = 0;
            while (true) {
                size_t npos = str.find(oldS, pos);
                if (npos == std::string::npos || (count >= 0 && n >= count)) {
                    r += str.substr(pos);
                    break;
                }
                r += str.substr(pos, npos - pos);
                r += newS;
                pos = npos + oldS.size();
                n++;
            }
            return Value(makeStr(r));
        }},
        /// find / rfind / index 统一码点口径（与 len / 切片 / 正则 match 对齐）：
        /// 参数 start/end 按码点解释，返回值也是码点下标。内部搜索仍按字节做，
        /// 边界处用 utf8ByteOffset / utf8CharIndex 换算。
        {"find", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string sub = strValue(a.get("sub", 0, Value()));
            int64_t b, e;
            sliceRange(a, (int64_t)utf8CharCount(str), b, e);
            if (b > e) return Value((int64_t)-1);
            size_t bb = utf8ByteOffset(str, b);
            size_t be = utf8ByteOffset(str, e);
            if (sub.size() > be - bb) return Value((int64_t)-1);
            size_t p = str.find(sub, bb);
            if (p == std::string::npos || p + sub.size() > be) return Value((int64_t)-1);
            return Value((int64_t)utf8CharIndex(str, p));
        }},
        {"rfind", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string sub = strValue(a.get("sub", 0, Value()));
            int64_t b, e;
            sliceRange(a, (int64_t)utf8CharCount(str), b, e);
            if (b > e) return Value((int64_t)-1);
            size_t bb = utf8ByteOffset(str, b);
            size_t be = utf8ByteOffset(str, e);
            if (sub.size() > be - bb) return Value((int64_t)-1);
            // 搜索起点不能超过 be - sub.size()，否则会命中窗口右侧之外的子串；
            // 找到后再确认起始字节不早于 bb。
            size_t p = str.rfind(sub, be - sub.size());
            if (p == std::string::npos || p < bb || p + sub.size() > be)
                return Value((int64_t)-1);
            return Value((int64_t)utf8CharIndex(str, p));
        }},
        {"index", [](VM& vm, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string sub = strValue(a.get("sub", 0, Value()));
            int64_t b, e;
            sliceRange(a, (int64_t)utf8CharCount(str), b, e);
            size_t bb = utf8ByteOffset(str, b);
            size_t be = utf8ByteOffset(str, e);
            size_t p = (b > e || sub.size() > be - bb) ? std::string::npos : str.find(sub, bb);
            if (p == std::string::npos || p + sub.size() > be)
                vm.runtimeError("ValueError: substring not found");
            return Value((int64_t)utf8CharIndex(str, p));
        }},
        {"byte_len", [](VM&, Value s, CallArgs&) -> Value {
            return Value((int64_t)s.as<StrObj>()->s.size());
        }},
        {"byte_offset", [](VM&, Value s, CallArgs& a) -> Value {
            // 码点下标 → UTF-8 字节偏移
            int64_t ci = a.pos.empty() ? 0 : (a.pos[0].isInt() ? a.pos[0].u.i : 0);
            return Value((int64_t)utf8ByteOffset(s.as<StrObj>()->s, ci));
        }},
        {"char_offset", [](VM&, Value s, CallArgs& a) -> Value {
            // UTF-8 字节偏移 → 码点下标（落在多字节字符中间归到该字符起点）
            int64_t bi = a.pos.empty() ? 0 : (a.pos[0].isInt() ? a.pos[0].u.i : 0);
            if (bi < 0) bi = 0;
            return Value((int64_t)utf8CharIndex(s.as<StrObj>()->s, (size_t)bi));
        }},
        {"count", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string sub = strValue(a.get("sub", 0, Value()));
            if (sub.empty()) return Value((int64_t)str.size() + 1);
            int64_t n = 0;
            size_t pos = 0;
            while (true) {
                size_t p = str.find(sub, pos);
                if (p == std::string::npos) break;
                n++;
                pos = p + sub.size();
            }
            return Value(n);
        }},
        {"startswith", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string sub = strValue(a.get("prefix", 0, Value()));
            return Value(str.rfind(sub, 0) == 0);
        }},
        {"endswith", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string sub = strValue(a.get("suffix", 0, Value()));
            return Value(sub.size() <= str.size() &&
                         str.compare(str.size() - sub.size(), sub.size(), sub) == 0);
        }},
        {"format", [](VM& vm, Value s, CallArgs& a) -> Value {
            // 简化：{0} {1} 或 {} 按位置替换 + {name} 按关键字
            std::string tmpl = s.as<StrObj>()->s;
            std::string out;
            size_t pos = 0;
            size_t autoIdx = 0;
            while (true) {
                size_t p = tmpl.find('{', pos);
                if (p == std::string::npos) { out += tmpl.substr(pos); break; }
                if (p + 1 < tmpl.size() && tmpl[p + 1] == '{') { out += tmpl.substr(pos, p - pos + 1); out += '{'; pos = p + 2; continue; }
                out += tmpl.substr(pos, p - pos);
                size_t e = tmpl.find('}', p);
                if (e == std::string::npos) { out += tmpl.substr(p); break; }
                std::string spec = tmpl.substr(p + 1, e - p - 1);
                // 跳过格式说明 :...（简化：保留）
                std::string key = spec;
                auto colon = spec.find(':');
                if (colon != std::string::npos) key = spec.substr(0, colon);
                Value v;
                bool found = false;
                if (key.empty()) {
                    if (autoIdx < a.pos.size()) { v = a.pos[autoIdx++]; found = true; }
                } else {
                    // 数字索引
                    bool isNum = !key.empty();
                    for (char c : key) if (!isdigit((unsigned char)c)) { isNum = false; break; }
                    if (isNum) {
                        size_t idx = strtoul(key.c_str(), nullptr, 10);
                        if (idx < a.pos.size()) { v = a.pos[idx]; found = true; }
                    } else {
                        for (auto& [k, val] : a.kw)
                            if (k == key) { v = val; found = true; break; }
                    }
                }
                if (found) {
                    // 简单格式说明
                    if (colon != std::string::npos) {
                        std::string fspec = spec.substr(colon + 1);
                        if (fspec == "d" || fspec == "f" || fspec == ".2f" || fspec == ".1f" ||
                            fspec == ".3f" || fspec == ".4f" || fspec == ".6f") {
                            double d = v.isNum() ? (v.isInt() ? (double)v.u.i : v.u.d)
                                                 : strtod(strValue(v).c_str(), nullptr);
                            char buf[128];
                            int prec = 2;
                            if (fspec.size() > 1 && fspec[0] == '.') prec = atoi(fspec.c_str() + 1);
                            snprintf(buf, sizeof buf, "%.*f", prec, d);
                            out += buf;
                        } else if (fspec == "x") {
                            char buf[32];
                            snprintf(buf, sizeof buf, "%llx",
                                     (unsigned long long)(v.isInt() ? v.u.i : 0));
                            out += buf;
                        } else if (fspec == "s" || fspec.empty()) {
                            out += strValue(v);
                        } else {
                            out += strValue(v);
                        }
                    } else {
                        out += strValue(v);
                    }
                } else {
                    out += tmpl.substr(p, e - p + 1);
                }
                pos = e + 1;
            }
            (void)vm;
            return Value(makeStr(out));
        }},
        {"center", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            int64_t width = a.get("width", 0, Value(0)).u.i;
            std::string fill = strValue(a.get("fillchar", 1, Value(makeStr(" "))));
            if ((int64_t)str.size() >= width) return Value(makeStr(str));
            int64_t pad = width - (int64_t)str.size();
            int64_t left = pad / 2;
            char fc = fill.empty() ? ' ' : fill[0];
            std::string r;
            for (int64_t i = 0; i < left; i++) r += fc;
            r += str;
            for (int64_t i = left; i < pad; i++) r += fc;
            return Value(makeStr(r));
        }},
        {"zfill", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            int64_t width = a.get("width", 0, Value(0)).u.i;
            if ((int64_t)str.size() >= width) return Value(makeStr(str));
            std::string r((size_t)(width - str.size()), '0');
            if (!str.empty() && (str[0] == '-' || str[0] == '+')) {
                r = str[0] + std::string((size_t)(width - str.size() - 1), '0') + str.substr(1);
            } else r += str;
            return Value(makeStr(r));
        }},
        {"partition", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            std::string sep = strValue(a.get("sep", 0, Value()));
            auto* t = new TupleObj();
            size_t p = sep.empty() ? std::string::npos : str.find(sep);
            if (p == std::string::npos) {
                t->items.push_back(Value(makeStr(str)));
                t->items.push_back(Value(makeStr("")));
                t->items.push_back(Value(makeStr("")));
            } else {
                t->items.push_back(Value(makeStr(str.substr(0, p))));
                t->items.push_back(Value(makeStr(sep)));
                t->items.push_back(Value(makeStr(str.substr(p + sep.size()))));
            }
            return Value(t);
        }},
        {"isalpha", [](VM&, Value s, CallArgs&) -> Value {
            auto& str = s.as<StrObj>()->s;
            if (str.empty()) return Value(false);
            for (char c : str) if (!isalpha((unsigned char)c)) return Value(false);
            return Value(true);
        }},
        {"isdigit", [](VM&, Value s, CallArgs&) -> Value {
            auto& str = s.as<StrObj>()->s;
            if (str.empty()) return Value(false);
            for (char c : str) if (!isdigit((unsigned char)c)) return Value(false);
            return Value(true);
        }},
        {"isalnum", [](VM&, Value s, CallArgs&) -> Value {
            auto& str = s.as<StrObj>()->s;
            if (str.empty()) return Value(false);
            for (char c : str) if (!isalnum((unsigned char)c)) return Value(false);
            return Value(true);
        }},
        {"isspace", [](VM&, Value s, CallArgs&) -> Value {
            auto& str = s.as<StrObj>()->s;
            if (str.empty()) return Value(false);
            for (char c : str) if (!isspace((unsigned char)c)) return Value(false);
            return Value(true);
        }},
        {"isupper", [](VM&, Value s, CallArgs&) -> Value {
            auto& str = s.as<StrObj>()->s;
            bool has = false;
            for (char c : str) {
                if (islower((unsigned char)c)) return Value(false);
                if (isupper((unsigned char)c)) has = true;
            }
            return Value(has);
        }},
        {"islower", [](VM&, Value s, CallArgs&) -> Value {
            auto& str = s.as<StrObj>()->s;
            bool has = false;
            for (char c : str) {
                if (isupper((unsigned char)c)) return Value(false);
                if (islower((unsigned char)c)) has = true;
            }
            return Value(has);
        }},
        {"expandtabs", [](VM&, Value s, CallArgs& a) -> Value {
            auto& str = s.as<StrObj>()->s;
            int64_t tab = a.get("tabsize", 0, Value(8)).isInt() ? a.get("tabsize", 0, Value(8)).u.i : 8;
            std::string r;
            int64_t col = 0;
            for (char c : str) {
                if (c == '\t') {
                    int64_t n = tab - (col % tab);
                    for (int64_t i = 0; i < n; i++) r += ' ';
                    col += n;
                } else {
                    r += c;
                    col++;
                }
            }
            return Value(makeStr(r));
        }},
        {"decode", [](VM& vm, Value s, CallArgs& a) -> Value {
            // str 已是文本：decode 幂等，避免把二进制读回来的 str 再强转 bytearray
            Value encV = a.get("encoding", 0, Value());
            if (encV.isObj() && encV.u.obj->type == ObjType::Str) {
                std::string enc = encV.as<StrObj>()->s;
                for (char& c : enc) c = (char)tolower((unsigned char)c);
                if (!enc.empty() && enc != "utf-8" && enc != "utf8" && enc != "utf_8" &&
                    enc != "ascii" && enc != "latin-1" && enc != "latin1")
                    vm.runtimeError(strfmt("LookupError: 未知编码 '", enc, "'"));
            }
            return s;
        }},
        {"encode", [](VM& vm, Value s, CallArgs& a) -> Value {
            Value encV = a.get("encoding", 0, Value());
            if (encV.isObj() && encV.u.obj->type == ObjType::Str) {
                std::string enc = encV.as<StrObj>()->s;
                for (char& c : enc) c = (char)tolower((unsigned char)c);
                if (!enc.empty() && enc != "utf-8" && enc != "utf8" && enc != "utf_8" &&
                    enc != "ascii" && enc != "latin-1" && enc != "latin1")
                    vm.runtimeError(strfmt("LookupError: 未知编码 '", enc, "'"));
            }
            auto* b = new ByteArrayObj();
            auto& src = s.as<StrObj>()->s;
            b->d.assign(src.begin(), src.end());
            return Value(b);
        }},
        {"__len__", [](VM&, Value s, CallArgs&) -> Value {
            return Value((int64_t)s.as<StrObj>()->s.size());
        }},
    };
    return m;
}

// ---------------------------------------------------------------- 列表方法表
const std::unordered_map<std::string, NativeMethod>& listMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"append", [](VM&, Value self, CallArgs& a) -> Value {
            self.as<ListObj>()->items.push_back(a.get("item", 0, Value()));
            return Value();
        }},
        {"extend", [](VM& vm, Value self, CallArgs& a) -> Value {
            Value it = a.get("iterable", 0, Value());
            auto* list = self.as<ListObj>();
            if (it.isObj() && it.u.obj->type == ObjType::List) {
                if (it.as<ListObj>() == list) {
                    // l.extend(l)：边遍历自己的 vector 边 push_back，
                    // 一旦重新分配迭代器就失效（UB）。先快照。
                    std::vector<Value> snap = list->items;
                    list->items.reserve(snap.size() * 2);
                    for (auto& x : snap) list->items.push_back(x);
                } else {
                    for (auto& x : it.as<ListObj>()->items) list->items.push_back(x);
                }
                return Value();
            }
            if (it.isObj() && it.u.obj->type == ObjType::Tuple) {
                for (auto& x : it.as<TupleObj>()->items) list->items.push_back(x);
                return Value();
            }
            if (it.isObj() && it.u.obj->type == ObjType::Str) {
                for (char c : it.as<StrObj>()->s)
                    list->items.push_back(Value(makeStr(std::string(1, c))));
                return Value();
            }
            // 通用迭代
            Value iter = makeIterator(vm, it);
            Value item;
            bool has;
            while (iterNext(vm, iter, item, has)) {
                if (!has) break;
                list->items.push_back(item);
            }
            return Value();
        }},
        {"insert", [](VM&, Value self, CallArgs& a) -> Value {
            int64_t idx = a.get("index", 0, Value(0)).isInt() ? a.get("index", 0, Value(0)).u.i : 0;
            Value item = a.get("item", 1, Value());
            auto& items = self.as<ListObj>()->items;
            if (idx < 0) idx += (int64_t)items.size();
            if (idx < 0) idx = 0;
            if (idx > (int64_t)items.size()) idx = (int64_t)items.size();
            items.insert(items.begin() + idx, item);
            return Value();
        }},
        {"remove", [](VM& vm, Value self, CallArgs& a) -> Value {
            Value item = a.get("item", 0, Value());
            auto& items = self.as<ListObj>()->items;
            for (size_t i = 0; i < items.size(); i++) {
                if (equalValue(items[i], item)) {
                    items.erase(items.begin() + i);
                    return Value();
                }
            }
            vm.runtimeError(strfmt("list.remove: ", reprValue(item), " 不在列表中"));
        }},
        {"pop", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto& items = self.as<ListObj>()->items;
            if (items.empty()) vm.runtimeError("IndexError: pop from empty list");
            if (a.get("index", 0, Value()).isInt()) {
                int64_t idx = a.get("index", 0, Value()).u.i;
                if (idx < 0) idx += (int64_t)items.size();
                if (idx < 0 || idx >= (int64_t)items.size())
                    vm.runtimeError("IndexError: pop index out of range");
                Value v = items[idx];
                items.erase(items.begin() + idx);
                return v;
            }
            Value v = items.back();
            items.pop_back();
            return v;
        }},
        {"index", [](VM& vm, Value self, CallArgs& a) -> Value {
            Value item = a.get("item", 0, Value());
            auto& items = self.as<ListObj>()->items;
            int64_t start = a.get("start", 1, Value(0)).isInt() ? a.get("start", 1, Value(0)).u.i : 0;
            if (start < 0) start += (int64_t)items.size();
            if (start < 0) start = 0;   // 与 bytearray.index 同口径，避免负下标越界读
            for (int64_t i = start; i < (int64_t)items.size(); i++)
                if (equalValue(items[i], item)) return Value(i);
            // 未命中必须报 ValueError（Python 语义）。
            // 之前返回 -1，调用方拿来当下标就会静默取到最后一个元素。
            vm.runtimeError(strfmt("ValueError: ", reprValue(item), " 不在列表中"));
        }},
        {"count", [](VM&, Value self, CallArgs& a) -> Value {
            Value item = a.get("item", 0, Value());
            int64_t n = 0;
            for (auto& x : self.as<ListObj>()->items)
                if (equalValue(x, item)) n++;
            return Value(n);
        }},
        {"sort", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto& items = self.as<ListObj>()->items;
            Value keyFn = a.get("key", 0, Value());
            bool reverse = truthy(a.get("reverse", 1, Value(false)));
            // 反向排序必须用「反向比较器」，不能排完再 std::reverse：
            // 后者会把相等的元素整体翻转，稳定性（stable_sort 的唯一意义）被抹掉。
            if (keyFn.isNone()) {
                std::stable_sort(items.begin(), items.end(), [reverse](const Value& x, const Value& y) {
                    int c = compareValues(x, y);
                    return reverse ? c > 0 : c < 0;
                });
            } else {
                // 带 key：装饰-排序-解装饰
                std::vector<std::pair<Value, Value>> dec;
                for (auto& x : items) {
                    CallArgs ca;
                    ca.pos.push_back(x);
                    Value k = vm.callValue(keyFn, ca);
                    dec.push_back({k, x});
                }
                std::stable_sort(dec.begin(), dec.end(), [reverse](const auto& p, const auto& q) {
                    int c = compareValues(p.first, q.first);
                    return reverse ? c > 0 : c < 0;
                });
                items.clear();
                for (auto& p : dec) items.push_back(p.second);
            }
            return Value();
        }},
        {"reverse", [](VM&, Value self, CallArgs&) -> Value {
            auto& items = self.as<ListObj>()->items;
            std::reverse(items.begin(), items.end());
            return Value();
        }},
        {"clear", [](VM&, Value self, CallArgs&) -> Value {
            self.as<ListObj>()->items.clear();
            return Value();
        }},
        {"copy", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new ListObj();
            r->items = self.as<ListObj>()->items;
            return Value(r);
        }},
        {"__len__", [](VM&, Value self, CallArgs&) -> Value {
            return Value((int64_t)self.as<ListObj>()->items.size());
        }},
    };
    return m;
}

// ---------------------------------------------------------------- 元组方法表
const std::unordered_map<std::string, NativeMethod>& tupleMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"count", [](VM&, Value self, CallArgs& a) -> Value {
            Value item = a.get("item", 0, Value());
            int64_t n = 0;
            for (auto& x : self.as<TupleObj>()->items)
                if (equalValue(x, item)) n++;
            return Value(n);
        }},
        {"index", [](VM& vm, Value self, CallArgs& a) -> Value {
            Value item = a.get("item", 0, Value());
            auto& items = self.as<TupleObj>()->items;
            for (size_t i = 0; i < items.size(); i++)
                if (equalValue(items[i], item)) return Value((int64_t)i);
            return Value((int64_t)-1);
        }},
        {"__len__", [](VM&, Value self, CallArgs&) -> Value {
            return Value((int64_t)self.as<TupleObj>()->items.size());
        }},
    };
    return m;
}

// ---------------------------------------------------------------- 字节数组方法表
// bytes（frozen）只读：改动类方法统一先过 byteArrayMutGuard。
static void byteArrayMutGuard(VM& vm, const Value& self, const char* who) {
    if (self.as<ByteArrayObj>()->frozen)
        vm.runtimeError(strfmt("TypeError: bytes 不可修改（", who, "）"));
}

const std::unordered_map<std::string, NativeMethod>& byteArrayMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"append", [](VM& vm, Value self, CallArgs& a) -> Value {
            byteArrayMutGuard(vm, self, "append");
            Value x = a.get("item", 0, Value());
            if (!x.isInt()) vm.runtimeError(strfmt("TypeError: append 需要整数，得到 ", typeNameOf(x)));
            if (x.u.i < 0 || x.u.i > 255)
                vm.runtimeError(strfmt("ValueError: 字节值超出范围: ", x.u.i));
            self.as<ByteArrayObj>()->d.push_back((uint8_t)x.u.i);
            return Value();
        }},
        {"extend", [](VM& vm, Value self, CallArgs& a) -> Value {
            byteArrayMutGuard(vm, self, "extend");
            appendBytesFrom(vm, self.as<ByteArrayObj>()->d, a.get("iterable", 0, Value()), "extend");
            return Value();
        }},
        {"insert", [](VM& vm, Value self, CallArgs& a) -> Value {
            byteArrayMutGuard(vm, self, "insert");
            auto& d = self.as<ByteArrayObj>()->d;
            Value iv = a.get("index", 0, Value(0));
            int64_t idx = iv.isInt() ? iv.u.i : 0;
            Value x = a.get("item", 1, Value());
            if (!x.isInt()) vm.runtimeError("TypeError: insert 需要整数");
            if (x.u.i < 0 || x.u.i > 255) vm.runtimeError(strfmt("ValueError: 字节值超出范围: ", x.u.i));
            if (idx < 0) idx += (int64_t)d.size();
            if (idx < 0) idx = 0;
            if (idx > (int64_t)d.size()) idx = (int64_t)d.size();
            d.insert(d.begin() + idx, (uint8_t)x.u.i);
            return Value();
        }},
        {"pop", [](VM& vm, Value self, CallArgs& a) -> Value {
            byteArrayMutGuard(vm, self, "pop");
            auto& d = self.as<ByteArrayObj>()->d;
            if (d.empty()) vm.runtimeError("IndexError: pop from empty bytearray");
            int64_t idx = -1;
            Value iv = a.get("index", 0, Value());
            if (iv.isInt()) idx = iv.u.i;
            if (idx < 0) idx += (int64_t)d.size();
            if (idx < 0 || idx >= (int64_t)d.size())
                vm.runtimeError("IndexError: pop index out of range");
            uint8_t b = d[(size_t)idx];
            d.erase(d.begin() + idx);
            return Value((int64_t)b);
        }},
        {"clear", [](VM& vm, Value self, CallArgs&) -> Value {
            byteArrayMutGuard(vm, self, "clear");
            self.as<ByteArrayObj>()->d.clear();
            return Value();
        }},
        {"reverse", [](VM& vm, Value self, CallArgs&) -> Value {
            byteArrayMutGuard(vm, self, "reverse");
            auto& d = self.as<ByteArrayObj>()->d;
            std::reverse(d.begin(), d.end());
            return Value();
        }},
        {"count", [](VM&, Value self, CallArgs& a) -> Value {
            Value x = a.get("item", 0, Value());
            if (!x.isInt()) return Value((int64_t)0);
            auto& d = self.as<ByteArrayObj>()->d;
            int64_t n = 0;
            for (uint8_t b : d) if (b == (uint8_t)x.u.i) n++;
            return Value(n);
        }},
        {"index", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto& d = self.as<ByteArrayObj>()->d;
            Value x = a.get("item", 0, Value());
            if (!x.isInt()) vm.runtimeError("ValueError: index 需要整数");
            int64_t start = a.get("start", 1, Value(0)).isInt() ? a.get("start", 1, Value(0)).u.i : 0;
            if (start < 0) start += (int64_t)d.size();
            if (start < 0) start = 0;
            for (int64_t i = start; i < (int64_t)d.size(); i++)
                if (d[(size_t)i] == (uint8_t)x.u.i) return Value(i);
            vm.runtimeError(strfmt("ValueError: 字节 ", x.u.i, " 不在 bytearray 中"));
        }},
        {"find", [](VM&, Value self, CallArgs& a) -> Value {
            auto& d = self.as<ByteArrayObj>()->d;
            std::vector<uint8_t> sub;
            Value sv = a.get("sub", 0, Value());
            if (sv.isInt()) sub.push_back((uint8_t)sv.u.i);
            else if (sv.isObj() && sv.u.obj->type == ObjType::ByteArray)
                sub = sv.as<ByteArrayObj>()->d;
            else if (sv.isObj() && sv.u.obj->type == ObjType::Str) {
                auto& s = sv.as<StrObj>()->s;
                sub.assign(s.begin(), s.end());
            } else return Value((int64_t)-1);
            if (sub.empty()) return Value((int64_t)0);
            auto it = std::search(d.begin(), d.end(), sub.begin(), sub.end());
            if (it == d.end()) return Value((int64_t)-1);
            return Value((int64_t)(it - d.begin()));
        }},
        {"startswith", [](VM&, Value self, CallArgs& a) -> Value {
            auto& d = self.as<ByteArrayObj>()->d;
            std::vector<uint8_t> pre;
            Value sv = a.get("prefix", 0, Value());
            if (sv.isObj() && sv.u.obj->type == ObjType::ByteArray) pre = sv.as<ByteArrayObj>()->d;
            else if (sv.isObj() && sv.u.obj->type == ObjType::Str) {
                auto& s = sv.as<StrObj>()->s;
                pre.assign(s.begin(), s.end());
            }
            if (pre.size() > d.size()) return Value(false);
            return Value(std::equal(pre.begin(), pre.end(), d.begin()));
        }},
        {"endswith", [](VM&, Value self, CallArgs& a) -> Value {
            auto& d = self.as<ByteArrayObj>()->d;
            std::vector<uint8_t> suf;
            Value sv = a.get("suffix", 0, Value());
            if (sv.isObj() && sv.u.obj->type == ObjType::ByteArray) suf = sv.as<ByteArrayObj>()->d;
            else if (sv.isObj() && sv.u.obj->type == ObjType::Str) {
                auto& s = sv.as<StrObj>()->s;
                suf.assign(s.begin(), s.end());
            }
            if (suf.size() > d.size()) return Value(false);
            return Value(std::equal(suf.begin(), suf.end(), d.end() - (int64_t)suf.size()));
        }},
        {"hex", [](VM&, Value self, CallArgs&) -> Value {
            static const char* H = "0123456789abcdef";
            std::string out;
            for (uint8_t b : self.as<ByteArrayObj>()->d) {
                out += H[b >> 4];
                out += H[b & 0xf];
            }
            return Value(makeStr(out));
        }},
        {"decode", [](VM&, Value self, CallArgs&) -> Value {
            auto& d = self.as<ByteArrayObj>()->d;
            return Value(makeStr(std::string(d.begin(), d.end())));
        }},
        {"copy", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new ByteArrayObj();
            r->d = self.as<ByteArrayObj>()->d;
            return Value(r);
        }},
        {"to_list", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new ListObj();
            for (uint8_t b : self.as<ByteArrayObj>()->d) r->items.push_back(Value((int64_t)b));
            return Value(r);
        }},
    };
    return m;
}

// ---------------------------------------------------------------- 字典方法表
const std::unordered_map<std::string, NativeMethod>& dictMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"get", [](VM&, Value self, CallArgs& a) -> Value {
            Value out;
            if (self.as<DictObj>()->get(a.get("key", 0, Value()), out)) return out;
            return a.get("default", 1, Value());
        }},
        {"keys", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new ListObj();
            for (auto& e : self.as<DictObj>()->entries) r->items.push_back(e.first);
            return Value(r);
        }},
        {"values", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new ListObj();
            for (auto& e : self.as<DictObj>()->entries) r->items.push_back(e.second);
            return Value(r);
        }},
        {"items", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new ListObj();
            for (auto& e : self.as<DictObj>()->entries) {
                auto* t = new TupleObj();
                t->items.push_back(e.first);
                t->items.push_back(e.second);
                r->items.push_back(Value(t));
            }
            return Value(r);
        }},
        {"pop", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* d = self.as<DictObj>();
            Value key = a.get("key", 0, Value());
            Value out;
            if (d->get(key, out)) {
                d->remove(key);
                return out;
            }
            // 与 get 同口径：默认值既可走关键字 default=，也可走位置参数 2（pop(k, d)）。
            if (a.has("default")) return a.get("default", 1, Value());
            if (a.pos.size() >= 2) return a.pos[1];
            vm.runtimeError(strfmt("KeyError: ", reprValue(key)));
        }},
        {"popitem", [](VM& vm, Value self, CallArgs&) -> Value {
            auto* d = self.as<DictObj>();
            if (d->entries.empty()) vm.runtimeError("KeyError: popitem from empty dict");
            auto* t = new TupleObj();
            t->items.push_back(d->entries.back().first);
            t->items.push_back(d->entries.back().second);
            Value k = d->entries.back().first;
            d->remove(k);
            return Value(t);
        }},
        {"update", [](VM&, Value self, CallArgs& a) -> Value {
            auto* d = self.as<DictObj>();
            Value other = a.get("other", 0, Value());
            if (other.isObj() && other.u.obj->type == ObjType::Dict) {
                for (auto& e : other.as<DictObj>()->entries) d->set(e.first, e.second);
            }
            return Value();
        }},
        {"setdefault", [](VM&, Value self, CallArgs& a) -> Value {
            auto* d = self.as<DictObj>();
            Value key = a.get("key", 0, Value());
            Value out;
            if (d->get(key, out)) return out;
            Value def = a.get("default", 1, Value());
            d->set(key, def);
            return def;
        }},
        {"clear", [](VM&, Value self, CallArgs&) -> Value {
            auto* d = self.as<DictObj>();
            d->entries.clear();
            d->index.clear();
            return Value();
        }},
        {"copy", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new DictObj();
            for (auto& e : self.as<DictObj>()->entries) r->set(e.first, e.second);
            return Value(r);
        }},
        {"__len__", [](VM&, Value self, CallArgs&) -> Value {
            return Value((int64_t)self.as<DictObj>()->entries.size());
        }},
    };
    return m;
}

// ---------------------------------------------------------------- 集合方法表
const std::unordered_map<std::string, NativeMethod>& setMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"add", [](VM&, Value self, CallArgs& a) -> Value {
            self.as<SetObj>()->add(a.get("item", 0, Value()));
            return Value();
        }},
        {"remove", [](VM& vm, Value self, CallArgs& a) -> Value {
            if (!self.as<SetObj>()->remove(a.get("item", 0, Value())))
                vm.runtimeError("KeyError: set.remove: 元素不存在");
            return Value();
        }},
        {"discard", [](VM&, Value self, CallArgs& a) -> Value {
            self.as<SetObj>()->remove(a.get("item", 0, Value()));
            return Value();
        }},
        {"pop", [](VM& vm, Value self, CallArgs&) -> Value {
            auto* s = self.as<SetObj>();
            if (s->items.empty()) vm.runtimeError("KeyError: pop from empty set");
            Value v = s->items.back();
            s->remove(v);
            return v;
        }},
        {"clear", [](VM&, Value self, CallArgs&) -> Value {
            auto* s = self.as<SetObj>();
            s->items.clear();
            s->index.clear();
            return Value();
        }},
        {"union", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* r = new SetObj();
            for (auto& x : self.as<SetObj>()->items) r->add(x);
            Value it = makeIterator(vm, a.get("other", 0, Value()));
            Value item;
            bool has = false;
            while (iterNext(vm, it, item, has)) r->add(item);
            return Value(r);
        }},
        {"intersection", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* r = new SetObj();
            Value other = a.get("other", 0, Value());
            for (auto& x : self.as<SetObj>()->items) {
                if (other.isObj() && other.u.obj->type == ObjType::Set) {
                    if (other.as<SetObj>()->contains(x)) r->add(x);
                } else {
                    Value it = makeIterator(vm, other);
                    Value item;
                    bool has = false;
                    bool found = false;
                    while (iterNext(vm, it, item, has)) {
                        if (equalValue(item, x)) { found = true; break; }
                    }
                    if (found) r->add(x);
                }
            }
            return Value(r);
        }},
        {"difference", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* r = new SetObj();
            Value other = a.get("other", 0, Value());
            for (auto& x : self.as<SetObj>()->items) {
                if (other.isObj() && other.u.obj->type == ObjType::Set) {
                    if (!other.as<SetObj>()->contains(x)) r->add(x);
                } else {
                    Value it = makeIterator(vm, other);
                    Value item;
                    bool has = false;
                    bool found = false;
                    while (iterNext(vm, it, item, has)) {
                        if (equalValue(item, x)) { found = true; break; }
                    }
                    if (!found) r->add(x);
                }
            }
            return Value(r);
        }},
        {"issubset", [](VM&, Value self, CallArgs& a) -> Value {
            Value other = a.get("other", 0, Value());
            if (!(other.isObj() && other.u.obj->type == ObjType::Set)) return Value(false);
            auto* o = other.as<SetObj>();
            for (auto& x : self.as<SetObj>()->items)
                if (!o->contains(x)) return Value(false);
            return Value(true);
        }},
        {"update", [](VM& vm, Value self, CallArgs& a) -> Value {
            Value it = makeIterator(vm, a.get("other", 0, Value()));
            Value item;
            bool has = false;
            while (iterNext(vm, it, item, has)) self.as<SetObj>()->add(item);
            return Value();
        }},
        {"copy", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new SetObj();
            for (auto& x : self.as<SetObj>()->items) r->add(x);
            return Value(r);
        }},
        {"__len__", [](VM&, Value self, CallArgs&) -> Value {
            return Value((int64_t)self.as<SetObj>()->items.size());
        }},
    };
    return m;
}

// ---------------------------------------------------------------- 其他方法表
const std::unordered_map<std::string, NativeMethod>& funcMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"__call__", [](VM& vm, Value self, CallArgs& a) -> Value {
            return vm.callValue(self, a);
        }},
    };
    return m;
}

const std::unordered_map<std::string, NativeMethod>& genMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"__iter__", [](VM&, Value self, CallArgs&) -> Value { return self; }},
        {"__next__", [](VM& vm, Value self, CallArgs&) -> Value {
            return vm.generatorNext(self.as<GeneratorObj>());
        }},
    };
    return m;
}

// 严格 UTF-8 校验：返回 false 时 badPos 为第一个非法字节的偏移。
// 文本模式读文件必须过这一关——否则文本 API 会把二进制内容当普通字符串
// 交出去，len/切片按"码点"计数得到不可用的乱码，且没有任何提示。
static bool utf8Validate(const std::string& s, size_t& badPos) {
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { i++; continue; }
        int need = 0;
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c >= 0xE0 && c <= 0xEF) need = 2;
        else if (c >= 0xF0 && c <= 0xF4) need = 3;
        else { badPos = i; return false; }
        if (i + (size_t)need >= n) { badPos = i; return false; }
        for (int k = 1; k <= need; k++) {
            unsigned char cc = (unsigned char)s[i + k];
            if ((cc & 0xC0) != 0x80) { badPos = i; return false; }
        }
        // 过长编码与代理区（U+D800..DFFF）也是非法 UTF-8
        if (c == 0xE0 && (unsigned char)s[i + 1] < 0xA0) { badPos = i; return false; }
        if (c == 0xED && (unsigned char)s[i + 1] > 0x9F) { badPos = i; return false; }
        if (c == 0xF0 && (unsigned char)s[i + 1] < 0x90) { badPos = i; return false; }
        if (c == 0xF4 && (unsigned char)s[i + 1] > 0x8F) { badPos = i; return false; }
        i += (size_t)need + 1;
    }
    return true;
}

// 文本模式读写回报：解码失败时给出文件名、字节偏移与首字节，并提示二进制模式。
static void checkTextUtf8(VM& vm, const FileObj* f, const std::string& data, long baseOffset) {
    size_t bad = 0;
    if (utf8Validate(data, bad)) return;
    unsigned char b = bad < data.size() ? (unsigned char)data[bad] : 0;
    char hexbuf[16];
    snprintf(hexbuf, sizeof hexbuf, "0x%02X", (unsigned)b);
    vm.runtimeError(strfmt(
        "UnicodeDecodeError: 文本模式按 UTF-8 解码失败（文件 '", f->path, "'，字节偏移 ",
        baseOffset + (long)bad, "，首字节 ", hexbuf,
        "）；二进制数据请用 open(path, \"rb\") 读取为 bytearray"));
}

// 文本模式 read(n)：按 UTF-8 码点读取 n 个字符（不截断多字节字符）
static std::string readTextChars(FILE* fp, size_t n) {
    std::string out;
    size_t chars = 0;
    while (chars < n) {
        int c = fgetc(fp);
        if (c == EOF) break;
        out.push_back((char)c);
        unsigned char uc = (unsigned char)c;
        size_t extra = 0;
        if ((uc & 0xE0) == 0xC0) extra = 1;
        else if ((uc & 0xF0) == 0xE0) extra = 2;
        else if ((uc & 0xF8) == 0xF0) extra = 3;
        for (size_t k = 0; k < extra; k++) {
            int cc = fgetc(fp);
            if (cc == EOF) break;
            out.push_back((char)cc);
        }
        chars++;
    }
    return out;
}

const std::unordered_map<std::string, NativeMethod>& fileMethods() {
    // 二进制模式返回/写入 ByteArrayObj，与 bytearray.decode() / encode() 配套
    auto makeFileBytes = [](const std::string& s) -> Value {
        auto* b = new ByteArrayObj();
        b->d.assign(s.begin(), s.end());
        return Value(b);
    };
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"read", [makeFileBytes](VM& vm, Value self, CallArgs& a) -> Value {
            auto* f = self.as<FileObj>();
            if (f->closed || !f->fp) vm.runtimeError("ValueError: 文件已关闭");
            bool bin = f->mode.find('b') != std::string::npos;
            if (a.get("size", 0, Value()).isInt()) {
                size_t n = (size_t)a.get("size", 0, Value()).u.i;
                if (!bin) {
                    long base = ftell(f->fp);
                    std::string t = readTextChars(f->fp, n);
                    checkTextUtf8(vm, f, t, base >= 0 ? base : 0);
                    return Value(makeStr(t));
                }
                std::string buf(n, '\0');
                size_t got = n ? fread(&buf[0], 1, n, f->fp) : 0;
                buf.resize(got);
                return makeFileBytes(buf);
            }
            long base = ftell(f->fp);
            std::string out;
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f->fp)) > 0) out.append(buf, n);
            if (!bin) checkTextUtf8(vm, f, out, base >= 0 ? base : 0);
            return bin ? makeFileBytes(out) : Value(makeStr(out));
        }},
        {"readline", [makeFileBytes](VM& vm, Value self, CallArgs&) -> Value {
            auto* f = self.as<FileObj>();
            if (f->closed || !f->fp) vm.runtimeError("ValueError: 文件已关闭");
            bool bin = f->mode.find('b') != std::string::npos;
            long base = ftell(f->fp);
            std::string line;
            int c = 0;
            while ((c = fgetc(f->fp)) != EOF) {
                line += (char)c;
                if (c == '\n') break;
            }
            if (!bin) checkTextUtf8(vm, f, line, base >= 0 ? base : 0);
            return bin ? makeFileBytes(line) : Value(makeStr(line));
        }},
        {"readlines", [makeFileBytes](VM& vm, Value self, CallArgs&) -> Value {
            auto* f = self.as<FileObj>();
            if (f->closed || !f->fp) vm.runtimeError("ValueError: 文件已关闭");
            bool bin = f->mode.find('b') != std::string::npos;
            auto* r = new ListObj();
            std::string line;
            long lineStart = ftell(f->fp);
            int c;
            while ((c = fgetc(f->fp)) != EOF) {
                line += (char)c;
                if (c == '\n') {
                    if (!bin) checkTextUtf8(vm, f, line, lineStart >= 0 ? lineStart : 0);
                    r->items.push_back(bin ? makeFileBytes(line) : Value(makeStr(line)));
                    line.clear();
                    lineStart = ftell(f->fp);
                }
            }
            if (!line.empty()) {
                if (!bin) checkTextUtf8(vm, f, line, lineStart >= 0 ? lineStart : 0);
                r->items.push_back(bin ? makeFileBytes(line) : Value(makeStr(line)));
            }
            return Value(r);
        }},
        {"write", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* f = self.as<FileObj>();
            if (f->closed || !f->fp) vm.runtimeError("ValueError: 文件已关闭");
            Value dv = a.get("data", 0, Value());
            std::string s;
            if (dv.isObj() && dv.u.obj->type == ObjType::ByteArray) {
                auto& d = dv.as<ByteArrayObj>()->d;
                s.assign(d.begin(), d.end());
            } else {
                s = strValue(dv);
            }
            size_t n = fwrite(s.data(), 1, s.size(), f->fp);
            return Value((int64_t)n);
        }},
        {"close", [](VM&, Value self, CallArgs&) -> Value {
            auto* f = self.as<FileObj>();
            if (f->fp && !f->closed) { fclose(f->fp); f->closed = true; }
            return Value();
        }},
        {"flush", [](VM&, Value self, CallArgs&) -> Value {
            auto* f = self.as<FileObj>();
            if (f->fp && !f->closed) fflush(f->fp);
            return Value();
        }},
        // 上下文管理器协议：with open(p) as f: ...
        {"__enter__", [](VM&, Value self, CallArgs&) -> Value { return self; }},
        {"__exit__", [](VM&, Value self, CallArgs&) -> Value {
            auto* f = self.as<FileObj>();
            if (f->fp && !f->closed) { fclose(f->fp); f->closed = true; }
            return Value(false);   // 不吞异常
        }},
        {"tell", [](VM& vm, Value self, CallArgs&) -> Value {
            auto* f = self.as<FileObj>();
            if (f->closed || !f->fp) vm.runtimeError("ValueError: 文件已关闭");
            return Value((int64_t)ftell(f->fp));
        }},
        {"seek", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* f = self.as<FileObj>();
            if (f->closed || !f->fp) vm.runtimeError("ValueError: 文件已关闭");
            int64_t off = a.get("offset", 0, Value(0)).isInt() ? a.get("offset", 0, Value(0)).u.i : 0;
            int whence = a.get("whence", 1, Value(0)).isInt() ? (int)a.get("whence", 1, Value(0)).u.i : 0;
            fseek(f->fp, (long)off, whence);
            return Value((int64_t)ftell(f->fp));
        }},
        {"isatty", [](VM&, Value self, CallArgs&) -> Value {
            auto* f = self.as<FileObj>();
            if (f->closed || !f->fp) return Value(false);
            return Value(isatty(fileno(f->fp)) != 0);
        }},
        {"__iter__", [](VM&, Value self, CallArgs&) -> Value {
            auto* it = new IteratorObj(IteratorObj::ListIt);
            it->src = self;
            return Value(it);
        }},
    };
    return m;
}

const std::unordered_map<std::string, NativeMethod>& objMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"get", [](VM&, Value self, CallArgs& a) -> Value {
            auto* inst = self.as<InstanceObj>();
            if (Value* fv = inst->attr(internUid(strValue(a.get("name", 0, Value())))))
                return *fv;
            return a.get("default", 1, Value());
        }},
        {"set", [](VM&, Value self, CallArgs& a) -> Value {
            auto* inst = self.as<InstanceObj>();
            inst->setAttr(internUid(strValue(a.get("name", 0, Value()))), a.get("value", 1, Value()));
            return Value();
        }},
        {"keys", [](VM&, Value self, CallArgs&) -> Value {
            auto* r = new ListObj();
            for (uint32_t k : self.as<InstanceObj>()->shape->uids)
                r->items.push_back(Value(makeStr(uidName(k))));
            return Value(r);
        }},
    };
    return m;
}

const std::unordered_map<std::string, NativeMethod>& moduleMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"__len__", [](VM&, Value self, CallArgs&) -> Value {
            return Value((int64_t)self.as<ModuleObj>()->globals.size());
        }},
    };
    return m;
}

const std::unordered_map<std::string, NativeMethod>& intMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"bit_length", [](VM&, Value self, CallArgs&) -> Value {
            uint64_t u = (uint64_t)(self.u.i < 0 ? -self.u.i : self.u.i);
            int n = 0;
            while (u) { n++; u >>= 1; }
            return Value((int64_t)n);
        }},
        {"to_bytes", [](VM&, Value self, CallArgs& a) -> Value {
            int64_t len = a.get("length", 0, Value(8)).isInt() ? a.get("length", 0, Value(8)).u.i : 8;
            auto* r = new ListObj();
            uint64_t u = (uint64_t)self.u.i;
            for (int64_t i = 0; i < len; i++) {
                r->items.push_back(Value((int64_t)(u & 0xFF)));
                u >>= 8;
            }
            return Value(r);
        }},
    };
    return m;
}

const std::unordered_map<std::string, NativeMethod>& floatMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"is_integer", [](VM&, Value self, CallArgs&) -> Value {
            double d = self.u.d;
            // 非有限值（nan/inf）返回 False；用 trunc 比较避免越界浮点转整数 UB
            return Value(std::isfinite(d) && d == std::trunc(d));
        }},
    };
    return m;
}

// 特殊类型方法表（定义见下方）
const std::unordered_map<std::string, NativeMethod>& patternMethods();
const std::unordered_map<std::string, NativeMethod>& regexMatchMethods();
const std::unordered_map<std::string, NativeMethod>& tokenMethods();
const std::unordered_map<std::string, NativeMethod>& parserMethods();
const std::unordered_map<std::string, NativeMethod>& chanMethods();
const std::unordered_map<std::string, NativeMethod>& taskMethods();
const std::unordered_map<std::string, NativeMethod>& lockMethods();

const std::unordered_map<std::string, NativeMethod>* methodsForType(ObjType t) {
    switch (t) {
        case ObjType::Str: return &strMethods();
        case ObjType::List: return &listMethods();
        case ObjType::ByteArray: return &byteArrayMethods();
        case ObjType::Dict: return &dictMethods();
        case ObjType::Set: return &setMethods();
        case ObjType::Tuple: return &tupleMethods();
        case ObjType::Func: return &funcMethods();
        case ObjType::Generator: return &genMethods();
        case ObjType::File: return &fileMethods();
        case ObjType::Instance: return &objMethods();
        case ObjType::Module: return &moduleMethods();
        case ObjType::Pattern: return &patternMethods();
        case ObjType::RegexMatch: return &regexMatchMethods();
        case ObjType::Token: return &tokenMethods();
        case ObjType::ArgParser: return &parserMethods();
        case ObjType::Channel: return &chanMethods();
        case ObjType::Task: return &taskMethods();
        case ObjType::Lock: return &lockMethods();
        case ObjType::Int: return nullptr;   // 标量类型方法在 loadAttr 特判
        case ObjType::Float: return nullptr;
        case ObjType::Bool: return nullptr;
        case ObjType::NoneType: return nullptr;
        default: return nullptr;
    }
}

// 内建方法表的扁平 uid 索引：键是 (ObjType << 32) | uid，值指向表内条目。
// 所有方法表都是函数内 static const（进程内唯一、构造后不再变化），
// 因此这份指针索引与表同寿命。首次访问时一次性建好，之后每次方法解析
// 只是「一次 64 位整数哈希」，不再为方法名算字符串哈希。
namespace {
const std::unordered_map<uint64_t, const NativeMethod*>& allMethodMap() {
    static const std::unordered_map<uint64_t, const NativeMethod*> m = [] {
        std::unordered_map<uint64_t, const NativeMethod*> r;
        r.reserve(512);
        auto add = [&](ObjType t, const std::unordered_map<std::string, NativeMethod>& tb) {
            const uint64_t base = (uint64_t)(uint32_t)t << 32;
            for (const auto& kv : tb) r.emplace(base | internUid(kv.first), &kv.second);
        };
        add(ObjType::Str, strMethods());
        add(ObjType::List, listMethods());
        add(ObjType::ByteArray, byteArrayMethods());
        add(ObjType::Dict, dictMethods());
        add(ObjType::Set, setMethods());
        add(ObjType::Tuple, tupleMethods());
        add(ObjType::Func, funcMethods());
        add(ObjType::Generator, genMethods());
        add(ObjType::File, fileMethods());
        add(ObjType::Instance, objMethods());
        add(ObjType::Module, moduleMethods());
        add(ObjType::Pattern, patternMethods());
        add(ObjType::RegexMatch, regexMatchMethods());
        add(ObjType::Token, tokenMethods());
        add(ObjType::ArgParser, parserMethods());
        add(ObjType::Channel, chanMethods());
        add(ObjType::Task, taskMethods());
        add(ObjType::Lock, lockMethods());
        add(ObjType::Int, intMethods());
        add(ObjType::Float, floatMethods());
        return r;
    }();
    return m;
}
}  // namespace

const NativeMethod* methodByUid(ObjType t, uint32_t uid) {
    // 小型线程本地直接映射缓存：热循环里同一条属性指令总是查同一个
    // (类型, 方法名)，命中率极高。命中路径 = 一次 TLS 访问 + 一次比较，
    // 比 unordered_map 少一次哈希与一次随机访存（采样里 5.3%）。
    // 8 项足够覆盖「一个函数里交替调用的几种方法」，冲突时退化为查表。
    struct Ent {
        uint64_t key;   // 存 (type<<32|uid)+1，0 表示空槽
        const NativeMethod* p;
    };
    static thread_local Ent cache[8];
    const uint64_t key = ((uint64_t)(uint32_t)t << 32) | uid;
    Ent& e = cache[(size_t)(uid & 7u)];
    if (e.key == key + 1) return e.p;
    const auto& m = allMethodMap();
    auto it = m.find(key);
    const NativeMethod* r = (it == m.end() ? nullptr : it->second);
    e.key = key + 1;
    e.p = r;
    return r;
}

// ---------------------------------------------------------------- 实例布局（隐藏类）
// 见 obj.h 的说明。三个要点：
//   1. Shape 不可变 + 全进程唯一：同一组字段、同一顺序只有一个 Shape 对象，
//      于是「Shape 指针相同 ⇒ 布局相同」，可以直接拿指针当缓存键。
//   2. 转移边按 (父 Shape, uid) 缓存：`self.x = v` 第一次走哈希表建新 Shape，
//      之后同一条语句都命中缓存。
//   3. 槽查找走线程本地 inline cache：形状 + 字段名 → 槽下标，两次比较就够。
//      采样里属性访问是最大单项，省下这趟哈希表查找是主要收益。
namespace {

constexpr size_t kShapeBands = 256;   // 转移缓存的分段数（减少锁竞争用不到，仅散列）

struct ShapeKey {
    const Shape* parent;
    uint32_t uid;
    bool operator==(const ShapeKey& o) const { return parent == o.parent && uid == o.uid; }
};
struct ShapeKeyHash {
    size_t operator()(const ShapeKey& k) const {
        uint64_t x = (uint64_t)(uintptr_t)k.parent ^ ((uint64_t)k.uid * 0x9E3779B97F4A7C15ull);
        x ^= x >> 29;
        return (size_t)x;
    }
};

std::mutex g_shapeMu;
std::unordered_map<ShapeKey, Shape*, ShapeKeyHash> g_shapeTrans;      // (父, uid) → 子
std::unordered_map<std::string, Shape*> g_shapeByContent;             // 删除重建用
std::vector<Shape*> g_allShapes;                                      // 只增不减（进程级常量）
Shape g_rootShape;

std::string shapeContentKey(const std::vector<uint32_t>& uids) {
    std::string k(reinterpret_cast<const char*>(uids.data()), uids.size() * sizeof(uint32_t));
    return k;
}

// 线程本地 inline cache：形状 + 字段名 → 槽下标。
// 形状不可变，所以「没找到」的结论也可以缓存（该形状永远不会再有这个字段）。
struct ShapeICEntry {
    const Shape* s = nullptr;
    uint32_t uid = 0;
    int32_t slot = -1;
};
constexpr size_t kICSize = 1024;
thread_local ShapeICEntry g_shapeIC[kICSize];

// 转移边缓存（线程本地）：(base, uid) → 已存在的子 Shape。
// 装箱 Box(i) / 图节点 makeNode 之类的高频构造每次都从空 Shape 加同一个字段，
// 原先要 shapeSlotOf（未命中）→ 抢 g_shapeMu → 哈希查 g_shapeTrans。
// Shape 全局唯一且只增不减，缓存里的 next 指针永久有效，读路径完全无锁。
struct ShapeTransEntry {
    const Shape* base = nullptr;
    Shape* next = nullptr;
    uint32_t uid = 0;
    int32_t slot = -1;
};
constexpr size_t kTransSize = 256;
thread_local ShapeTransEntry g_shapeTransIC[kTransSize];

}   // namespace

Shape* emptyShape() { return &g_rootShape; }

// 定义在下方（运算符 uid 表处）：字段名 uid 对应的可重载运算符位（无则 0）。
static uint32_t opBitForFieldUid(uint32_t uid);
static uint32_t valueFieldUid();

// 槽查找：先在 IC 里试，未命中再查 Shape 自带的映射表
static inline int32_t shapeSlotOf(const Shape* s, uint32_t uid) {
    const size_t h = ((size_t)uid * 2654435761u) >> 22;
    ShapeICEntry& e = g_shapeIC[h & (kICSize - 1)];
    if (e.s == s && e.uid == uid) return e.slot;
    const int32_t slot = s->find(uid);
    e.s = s;
    e.uid = uid;
    e.slot = slot;
    return slot;
}

Shape* shapeAddField(Shape* base, uint32_t uid, int32_t& slotOut) {
    if (!base) base = &g_rootShape;
    // 1) 转移缓存：命中即说明该字段不存在于 base、且 next 含它（构造时保证）
    {
        const size_t th = (((size_t)(uintptr_t)base >> 4) * 31u + uid) & (kTransSize - 1);
        ShapeTransEntry& te = g_shapeTransIC[th];
        if (te.base == base && te.uid == uid) {
            slotOut = te.slot;
            return te.next;
        }
    }
    const int32_t have = shapeSlotOf(base, uid);
    if (have >= 0) { slotOut = have; return base; }
    const ShapeKey key{base, uid};
    {
        std::lock_guard<std::mutex> lk(g_shapeMu);
        auto it = g_shapeTrans.find(key);
        if (it != g_shapeTrans.end()) {
            int32_t sl = (int32_t)it->second->uids.size() - 1;
            slotOut = sl;
            const size_t th = (((size_t)(uintptr_t)base >> 4) * 31u + uid) & (kTransSize - 1);
            g_shapeTransIC[th] = ShapeTransEntry{base, it->second, uid, sl};
            return it->second;
        }
        auto* sh = new Shape();
        sh->uids = base->uids;
        sh->uids.push_back(uid);
        sh->idx = base->idx;
        sh->idx.emplace(uid, (uint32_t)(sh->uids.size() - 1));
        const int32_t newSlot = (int32_t)sh->uids.size() - 1;
        sh->valueSlot = base->valueSlot >= 0 ? base->valueSlot
                                             : (uid == valueFieldUid() ? newSlot : -1);
        sh->opsMask = base->opsMask | opBitForFieldUid(uid);
        g_shapeTrans.emplace(key, sh);
        g_allShapes.push_back(sh);
        slotOut = (int32_t)sh->uids.size() - 1;
        {
            const size_t th = (((size_t)(uintptr_t)base >> 4) * 31u + uid) & (kTransSize - 1);
            g_shapeTransIC[th] = ShapeTransEntry{base, sh, uid, slotOut};
        }
        return sh;
    }
}

Shape* shapeRemoveField(Shape* base, uint32_t uid, int32_t& removedOut) {
    if (!base) base = &g_rootShape;
    removedOut = shapeSlotOf(base, uid);
    if (removedOut < 0) return base;   // 本来就没有
    std::vector<uint32_t> uids;
    uids.reserve(base->uids.size() ? base->uids.size() - 1 : 0);
    for (size_t i = 0; i < base->uids.size(); i++)
        if ((int32_t)i != removedOut) uids.push_back(base->uids[i]);
    std::string ck = shapeContentKey(uids);
    std::lock_guard<std::mutex> lk(g_shapeMu);
    auto it = g_shapeByContent.find(ck);
    if (it != g_shapeByContent.end()) return it->second;
    auto* sh = new Shape();
    sh->uids = std::move(uids);
    const uint32_t vUid = valueFieldUid();
    for (size_t i = 0; i < sh->uids.size(); i++) {
        sh->idx.emplace(sh->uids[i], (uint32_t)i);
        if (sh->uids[i] == vUid) sh->valueSlot = (int32_t)i;
        sh->opsMask |= opBitForFieldUid(sh->uids[i]);
    }
    g_shapeByContent.emplace(std::move(ck), sh);
    g_allShapes.push_back(sh);
    return sh;
}

Value* InstanceObj::attr(uint32_t uid) {
    const int32_t slot = shapeSlotOf(shape, uid);
    return slot < 0 ? nullptr : &slots[(size_t)slot];
}

bool InstanceObj::setAttr(uint32_t uid, const Value& v) {
    const int32_t slot = shapeSlotOf(shape, uid);
    if (slot >= 0) { slots[(size_t)slot] = v; return false; }
    int32_t ns = -1;
    Shape* next = shapeAddField(shape, uid, ns);
    shape = next;
    slots.push_back(v);            // 新字段的槽下标 == 原来的字段数
    (void)ns;
    return true;
}

bool InstanceObj::delAttrField(uint32_t uid) {
    int32_t removed = -1;
    Shape* next = shapeRemoveField(shape, uid, removed);
    if (removed < 0) return false;
    shape = next;
    // 删掉一个槽：把后面的值往前挪，保持与 uids 平行（字段数一般很小）
    for (size_t i = (size_t)removed; i + 1 < slots.size(); i++) slots[i] = std::move(slots[i + 1]);
    if (!slots.empty()) slots.pop_back();
    return true;
}

// ---------------------------------------------------------------- 名字表
// 属性名/全局名 → 进程内唯一小整数（uid）。编译期名字已知，程序加载时
// 一次性翻译（IRProgram::nameIds），运行期属性访问只碰整数 —— 不再
// 重算字符串哈希、不再比较字符串。采样里这部分原本占 10% 以上。
namespace {
constexpr uint32_t kMaxUid = 1u << 16;
std::mutex g_uidMu;
std::unordered_map<std::string, uint32_t> g_uidMap;
std::deque<std::string> g_uidNames;        // deque：push_back 不搬元素，引用稳定
const std::string* g_uidArr[kMaxUid];      // 发布后的只读视图（读路径无锁）
std::atomic<uint32_t> g_uidCount{0};
}   // namespace

namespace {
// 线程本地高速缓存：getattr/hasattr/setattr/delattr 等运行期按字符串查名字时，
// 同一个名字会被反复 intern。原先每次都抢 g_uidMu -> 一次字符串哈希；这里按
// std::hash 直接映射 64 槽，只做一次字符串比较（名字对应规范串永不释放）。
struct UidCacheEntry {
    const std::string* canon = nullptr;
    uint32_t id = 0;
};
constexpr size_t kUidCacheSize = 64;
thread_local UidCacheEntry g_uidTL[kUidCacheSize];

uint32_t internUidSlow(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_uidMu);
    auto it = g_uidMap.find(s);
    if (it != g_uidMap.end()) return it->second;
    uint32_t id = g_uidCount.load(std::memory_order_relaxed);
    if (id >= kMaxUid) return 0;           // 不可能发生（>6 万个不同名字）
    g_uidNames.push_back(s);
    const std::string* p = &g_uidNames.back();
    g_uidMap.emplace(*p, id);
    g_uidArr[id] = p;
    // 最后发布计数：读者看到 count > id 时，g_uidArr[id] 一定已就绪
    g_uidCount.store(id + 1, std::memory_order_release);
    return id;
}
}  // namespace

uint32_t internUid(const std::string& s) {
    size_t h = std::hash<std::string>{}(s);
    UidCacheEntry& e = g_uidTL[h & (kUidCacheSize - 1)];
    if (e.canon && *e.canon == s) return e.id;
    uint32_t id = internUidSlow(s);
    // 只有已发布进 uid 表的串才适合作为规范指针（id==0 可能是失败哨兵）
    if (id != 0 || !uidName(0).empty()) {
        if (id < g_uidCount.load(std::memory_order_acquire) && g_uidArr[id]) {
            e.canon = g_uidArr[id];
            e.id = id;
        }
    }
    return id;
}

const std::string& uidName(uint32_t id) {
    static const std::string kEmpty;
    if (id >= g_uidCount.load(std::memory_order_acquire)) return kEmpty;
    const std::string* p = g_uidArr[id];
    return p ? *p : kEmpty;
}

// 名字 uid → 进程级共享的不可变 StrObj（refcount 永驻的缓存 + 返回一份引用）。
// x-lang 字符串不可变，dir() 之类的反射结果可安全复用同一 StrObj，省掉每次
// 构造列表时的逐名字符串对象分配。
static Value uidNameValue(uint32_t id) {
    static std::mutex mu;
    static std::vector<Value>* cache = new std::vector<Value>();  // 进程级缓存，不析构
    {
        std::lock_guard<std::mutex> lk(mu);
        if (id < cache->size()) {
            const Value& v = (*cache)[id];
            if (v.isObj()) return v;   // 拷贝增加引用
        }
    }
    const std::string& name = uidName(id);
    Value nv(new StrObj(name));
    std::lock_guard<std::mutex> lk(mu);
    if (id >= cache->size()) cache->resize((size_t)id + 1);
    Value& slot = (*cache)[id];
    if (!slot.isObj()) slot = nv;   // 缓存持有一份
    return slot;
}

// ---------------------------------------------------------------- 内建方法的单例派发
// `lst.append` 这类内建方法，旧实现每次 LOAD_METHOD 都要 new 一个 FuncObj，
// 并把 self 捕获进 std::function（捕获量 > 16 字节 → 一次堆分配 + 一次释放）。
// 采样里 malloc/free 合计 6.3%，几乎全来自这里。
//
// 现在改成：每种 (类型, 方法) 只造一个派发函数对象，调用约定为
//   LOAD_METHOD 压 (派发函数, self) + CALL_METHOD 把 self 当第 0 个位置参数
// 派发函数把第 0 个参数取回当 self，再转调真实实现 —— 与原"捕获 self 的
// 闭包"语义逐位等价（原来 CALL_METHOD 传的 self 标记是 None，不进参数表；
// 现在 self 进参数表后立刻被取出，真实实现看到的 CallArgs 一模一样）。
//
// 缓存键用主表里 NativeMethod 节点的地址：unordered_map 的节点独立分配、
// rehash 不动它，而每个 (类型, 方法) 的节点地址唯一且稳定。这样查缓存
// 不需要任何字符串哈希 —— 只做一次指针散列 + 一次比较。
namespace {

constexpr size_t kStubCap = 8192;

struct StubEntry {
    std::atomic<const void*> key{nullptr};
    std::atomic<FuncObj*> val{nullptr};
};

StubEntry g_stubTable[kStubCap];
std::mutex g_stubMu;

inline size_t stubHash(const void* p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x *= 0x9E3779B97F4A7C15ull;
    return (size_t)(x >> 45) & (kStubCap - 1);
}

FuncObj* makeStub(const std::string& name, const NativeMethod& m, ObjType ownerType) {
    auto* nf = new FuncObj();
    nf->name = name;
    nf->jitIntrinsic = (uint8_t)jitIntrinsicForMethod(ownerType, name);
    nf->native = [m](VM& v, CallArgs& ca) -> Value {
        if (ca.pos.empty())
            throw RuntimeError(strfmt("TypeError: 内建方法调用缺少 self"));
        Value self = std::move(ca.pos.front());
        ca.pos.erase(ca.pos.begin());
        return m(v, self, ca);
    };
    return nf;
}

// nodeKey：主表里该方法的 NativeMethod 节点地址（调用方已 find 到）
// 返回的指针是「交给调用方接管」的一份引用（配合 Value(Obj*) 的接管语义），
// 缓存表自己另外长期持有一份。少了这一步，调用方的 Value 一析构就把对象删掉，
// 表里留下悬垂指针 —— 第二次访问同一条方法就会拿到已释放的内存。
FuncObj* stubFor(const void* nodeKey, const std::string& name, const NativeMethod& m, ObjType ownerType) {
    const size_t h = stubHash(nodeKey);
    for (size_t i = 0; i < kStubCap; i++) {
        size_t idx = (h + i) & (kStubCap - 1);
        const void* k = g_stubTable[idx].key.load(std::memory_order_acquire);
        if (k == nodeKey) {
            FuncObj* f = g_stubTable[idx].val.load(std::memory_order_relaxed);
            f->incref();
            return f;
        }
        if (!k) break;   // 空槽：没命中，转去插入
    }
    std::lock_guard<std::mutex> lk(g_stubMu);
    for (size_t i = 0; i < kStubCap; i++) {
        size_t idx = (h + i) & (kStubCap - 1);
        const void* k = g_stubTable[idx].key.load(std::memory_order_relaxed);
        if (k == nodeKey) {
            FuncObj* f = g_stubTable[idx].val.load(std::memory_order_relaxed);
            f->incref();
            return f;
        }
        if (!k) {
            FuncObj* f = makeStub(name, m, ownerType);   // rc=1：给调用方
            f->incref();                      // rc=2：缓存表长期持有
            g_stubTable[idx].val.store(f, std::memory_order_relaxed);
            g_stubTable[idx].key.store(nodeKey, std::memory_order_release);
            return f;
        }
    }
    return makeStub(name, m, ownerType);   // 表满：退化成每次新建（不致错）
}

}   // namespace

// ---------------------------------------------------------------- 特殊类型方法表
// 正则 Pattern
// findall 的单项结果：单组取该组，多组取元组，无组取整体
Value regexFindallItem(const RegexHit& h, const std::string& subj) {
    auto groupStr = [&](size_t i) -> Value {
        if (i >= h.groups.size() || !h.groups[i].first) return Value(new StrObj(""));
        auto [pos, len] = h.groups[i].second;
        return Value(new StrObj(subj.substr(pos, len)));
    };
    if (h.groups.size() == 2) return groupStr(1);
    if (h.groups.size() > 1) {
        auto* t = new TupleObj();
        for (size_t i = 1; i < h.groups.size(); i++) t->items.push_back(groupStr(i));
        return Value(t);
    }
    return groupStr(0);
}

// sub 替换模板展开：支持 \1..\9 与 $1..$9 组引用
std::string expandRegexReplacement(const std::string& repl,
                                   const RegexHit& h, const std::string& subj) {
    std::string r;
    for (size_t i = 0; i < repl.size(); i++) {
        if ((repl[i] == '\\' || repl[i] == '$') && i + 1 < repl.size() &&
            isdigit((unsigned char)repl[i + 1])) {
            size_t g = (size_t)(repl[i + 1] - '0');
            if (g < h.groups.size() && h.groups[g].first) {
                auto [pos, len] = h.groups[g].second;
                r += subj.substr(pos, len);
            }
            i++;
        } else r += repl[i];
    }
    return r;
}

const std::unordered_map<std::string, NativeMethod>& patternMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"match", [](VM&, Value self, CallArgs& a) -> Value {
            auto* p = self.as<PatternObj>();
            return makeRegexMatch(p, strValue(a.get("string", 0, Value())), 1);
        }},
        {"search", [](VM&, Value self, CallArgs& a) -> Value {
            auto* p = self.as<PatternObj>();
            return makeRegexMatch(p, strValue(a.get("string", 0, Value())), 0);
        }},
        {"fullmatch", [](VM&, Value self, CallArgs& a) -> Value {
            auto* p = self.as<PatternObj>();
            return makeRegexMatch(p, strValue(a.get("string", 0, Value())), 2);
        }},
        {"findall", [](VM&, Value self, CallArgs& a) -> Value {
            auto* p = self.as<PatternObj>();
            std::string subj = strValue(a.get("string", 0, Value()));
            auto* r = new ListObj();
            for (auto& h : regexFindAll(p, subj, 3))
                r->items.push_back(regexFindallItem(h, subj));
            return Value(r);
        }},
        {"sub", [](VM&, Value self, CallArgs& a) -> Value {
            auto* p = self.as<PatternObj>();
            std::string repl = strValue(a.get("repl", 0, Value()));
            std::string subj = strValue(a.get("string", 1, Value()));
            std::string result;
            size_t last = 0;
            for (auto& h : regexFindAll(p, subj, 3)) {
                auto [pos, len] = h.groups[0].second;
                result += subj.substr(last, pos - last);
                result += expandRegexReplacement(repl, h, subj);
                last = pos + len;
            }
            result += subj.substr(last);
            return Value(new StrObj(result));
        }},
        {"split", [](VM&, Value self, CallArgs& a) -> Value {
            auto* p = self.as<PatternObj>();
            std::string subj = strValue(a.get("string", 0, Value()));
            auto* r = new ListObj();
            size_t last = 0;
            for (auto& h : regexFindAll(p, subj, 3)) {
                auto [pos, len] = h.groups[0].second;
                r->items.push_back(Value(new StrObj(subj.substr(last, pos - last))));
                last = pos + len;
            }
            r->items.push_back(Value(new StrObj(subj.substr(last))));
            return Value(r);
        }},
    };
    return m;
}

// 正则匹配结果
// group/start/end/span 等方法的组参数：整数直接用，字符串按 pattern 的命名组表查组号
static int regexGroupIndex(const RegexMatchObj* m2, const Value& arg) {
    if (arg.isObj() && arg.u.obj->type == ObjType::Str) {
        std::string name = strValue(arg);
        if (m2->pattern) {
            auto& names = m2->pattern->groupNames;
            for (size_t i = 0; i < names.size(); i++)
                if (names[i] == name) return (int)i + 1;
        }
        return -1;
    }
    return (int)arg.u.i;
}

const std::unordered_map<std::string, NativeMethod>& regexMatchMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"group", [](VM&, Value self, CallArgs& a) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            int g = a.pos.empty() ? 0 : regexGroupIndex(m2, a.pos[0]);
            if (g < 0 || g >= (int)m2->spans.size()) return Value();
            if (!m2->spans[g].first) return Value();
            auto [pos, len] = m2->spans[g].second;
            return Value(new StrObj(m2->subject.substr(pos, len)));
        }},
        {"groupdict", [](VM&, Value self, CallArgs&) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            auto* d = new DictObj();
            if (m2->pattern) {
                auto& names = m2->pattern->groupNames;
                for (size_t i = 0; i < names.size(); i++) {
                    if (names[i].empty()) continue;
                    int g = (int)i + 1;
                    Value v;
                    if (g < (int)m2->spans.size() && m2->spans[g].first) {
                        auto [pos, len] = m2->spans[g].second;
                        v = Value(new StrObj(m2->subject.substr(pos, len)));
                    }
                    d->set(Value(new StrObj(names[i])), v);
                }
            }
            return Value(d);
        }},
        {"groups", [](VM&, Value self, CallArgs&) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            auto* r = new ListObj();
            for (size_t i = 1; i < m2->spans.size(); i++) {
                if (!m2->spans[i].first) { r->items.push_back(Value()); continue; }
                auto [pos, len] = m2->spans[i].second;
                r->items.push_back(Value(new StrObj(m2->subject.substr(pos, len))));
            }
            return Value(r);
        }},
        // 偏移口径：start/end/span 一律返回「码点下标」，与字符串切片、len、
        // str.find 一致；需要原始 UTF-8 字节偏移时用 byte_start/byte_end/byte_span。
        {"start", [](VM&, Value self, CallArgs& a) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            int g = a.pos.empty() ? 0 : regexGroupIndex(m2, a.pos[0]);
            if (g < 0 || g >= (int)m2->spans.size()) return Value((int64_t)-1);
            if (!m2->spans[g].first) return Value((int64_t)-1);
            return Value((int64_t)utf8CharIndex(m2->subject, m2->spans[g].second.first));
        }},
        {"end", [](VM&, Value self, CallArgs& a) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            int g = a.pos.empty() ? 0 : regexGroupIndex(m2, a.pos[0]);
            if (g < 0 || g >= (int)m2->spans.size()) return Value((int64_t)-1);
            if (!m2->spans[g].first) return Value((int64_t)-1);
            auto [pos, len] = m2->spans[g].second;
            return Value((int64_t)utf8CharIndex(m2->subject, pos + len));
        }},
        {"span", [](VM&, Value self, CallArgs& a) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            int g = a.pos.empty() ? 0 : regexGroupIndex(m2, a.pos[0]);
            if (g < 0 || g >= (int)m2->spans.size() || !m2->spans[g].first) {
                auto* t = new TupleObj();
                t->items.push_back(Value((int64_t)-1));
                t->items.push_back(Value((int64_t)-1));
                return Value(t);
            }
            auto [pos, len] = m2->spans[g].second;
            auto* t = new TupleObj();
            t->items.push_back(Value((int64_t)utf8CharIndex(m2->subject, pos)));
            t->items.push_back(Value((int64_t)utf8CharIndex(m2->subject, pos + len)));
            return Value(t);
        }},
        {"byte_start", [](VM&, Value self, CallArgs& a) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            int g = a.pos.empty() ? 0 : regexGroupIndex(m2, a.pos[0]);
            if (g < 0 || g >= (int)m2->spans.size()) return Value((int64_t)-1);
            if (!m2->spans[g].first) return Value((int64_t)-1);
            return Value((int64_t)m2->spans[g].second.first);
        }},
        {"byte_end", [](VM&, Value self, CallArgs& a) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            int g = a.pos.empty() ? 0 : regexGroupIndex(m2, a.pos[0]);
            if (g < 0 || g >= (int)m2->spans.size()) return Value((int64_t)-1);
            if (!m2->spans[g].first) return Value((int64_t)-1);
            auto [pos, len] = m2->spans[g].second;
            return Value((int64_t)(pos + len));
        }},
        {"byte_span", [](VM&, Value self, CallArgs& a) -> Value {
            auto* m2 = self.as<RegexMatchObj>();
            int g = a.pos.empty() ? 0 : regexGroupIndex(m2, a.pos[0]);
            auto* t = new TupleObj();
            if (g < 0 || g >= (int)m2->spans.size() || !m2->spans[g].first) {
                t->items.push_back(Value((int64_t)-1));
                t->items.push_back(Value((int64_t)-1));
                return Value(t);
            }
            auto [pos, len] = m2->spans[g].second;
            t->items.push_back(Value((int64_t)pos));
            t->items.push_back(Value((int64_t)(pos + len)));
            return Value(t);
        }},
    };
    return m;
}

// Token
const std::unordered_map<std::string, NativeMethod>& tokenMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"__len__", [](VM&, Value self, CallArgs&) -> Value {
            return Value((int64_t)self.as<TokenObj>()->text.size());
        }},
    };
    return m;
}

// ArgumentParser
const std::unordered_map<std::string, NativeMethod>& parserMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"add_argument", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* p = self.as<ArgParserObj>();
            ArgSpec spec;
            // 位置参数是 flag 字符串（"--name", "-n"）
            for (auto& v : a.pos) {
                std::string s = strValue(v);
                if (!spec.flags.empty()) spec.flags += ", ";
                spec.flags += s;
                if (s.rfind("--", 0) == 0) {
                    spec.dest = s.substr(2);
                    for (char& c : spec.dest) if (c == '-') c = '_';
                } else if (s.rfind("-", 0) == 0 && s.size() == 2) {
                    if (spec.dest.empty()) spec.dest = s.substr(1);
                } else {
                    spec.isPositional = true;
                    spec.dest = s;
                }
            }
            for (auto& [k, v] : a.kw) {
                if (k == "help") spec.help = strValue(v);
                else if (k == "type") {
                    if (v.isObj() && v.u.obj->type == ObjType::Class)
                        spec.type = v.as<ClassObj>()->name;
                    else spec.type = strValue(v);
                }
                else if (k == "default") { spec.defaultValue = v; spec.hasDefault = true; }
                else if (k == "action") { if (strValue(v) == "store_true") spec.isFlag = true; }
                else if (k == "required") spec.required = truthy(v);
                else if (k == "choices") spec.choices = strValue(v);
                else if (k == "dest") spec.dest = strValue(v);
            }
            if (spec.dest.empty() && !spec.flags.empty()) {
                spec.dest = spec.flags;
                for (char& c : spec.dest) if (c == '-') c = '_';
            }
            p->specs.push_back(spec);
            return self;
        }},
        {"parse_args", [](VM& vm, Value self, CallArgs& a) -> Value {
            auto* p = self.as<ArgParserObj>();
            // 参数来源：a.pos[0] 是列表（可选）或使用 vm.argv
            std::vector<std::string> args;
            if (!a.pos.empty() && a.pos[0].isObj() &&
                a.pos[0].u.obj->type == ObjType::List) {
                for (auto& v : a.pos[0].as<ListObj>()->items) args.push_back(strValue(v));
            } else {
                for (size_t i = 1; i < vm.argv.size(); i++) args.push_back(vm.argv[i]);
            }
            auto* ns = new ArgNamespaceObj();
            // 初始化默认值
            for (auto& s : p->specs)
                if (s.hasDefault) ns->attrs[s.dest] = s.defaultValue;
                else if (s.isFlag) ns->attrs[s.dest] = Value(false);
                else if (s.isPositional) ns->attrs[s.dest] = Value();

            size_t posIdx = 0;   // 已消费的位置参数
            for (size_t i = 0; i < args.size(); i++) {
                const std::string& tok = args[i];
                if (tok.rfind("--", 0) == 0) {
                    std::string key = tok.substr(2);
                    std::string val;
                    bool hasVal = false;
                    auto eq = key.find('=');
                    if (eq != std::string::npos) {
                        val = key.substr(eq + 1);
                        key = key.substr(0, eq);
                        hasVal = true;
                    }
                    for (char& c : key) if (c == '-') c = '_';
                    const ArgSpec* spec = nullptr;
                    for (auto& s : p->specs)
                        if (s.dest == key) { spec = &s; break; }
                    if (!spec) {
                        fprintf(stderr, "%s: 未定义的参数 --%s\n",
                                p->prog.c_str(), key.c_str());
                        exit(2);
                    }
                    if (spec->isFlag) {
                        ns->attrs[spec->dest] = Value(true);
                        continue;
                    }
                    if (!hasVal) {
                        if (i + 1 >= args.size()) {
                            fprintf(stderr, "%s: 参数 --%s 需要值\n", p->prog.c_str(), key.c_str());
                            exit(2);
                        }
                        val = args[++i];
                    }
                    Value cv;
                    if (spec->type == "int") cv = Value((int64_t)strtoll(val.c_str(), nullptr, 10));
                    else if (spec->type == "float") cv = Value(strtod(val.c_str(), nullptr));
                    else cv = Value(new StrObj(val));
                    ns->attrs[spec->dest] = cv;
                } else if (!tok.empty() && tok[0] == '-' && tok.size() == 2) {
                    std::string key(1, tok[1]);
                    const ArgSpec* spec = nullptr;
                    for (auto& s : p->specs)
                        if (s.dest == key) { spec = &s; break; }
                    if (!spec) {
                        fprintf(stderr, "%s: 未定义的参数 -%s\n", p->prog.c_str(), key.c_str());
                        exit(2);
                    }
                    if (spec->isFlag) { ns->attrs[spec->dest] = Value(true); continue; }
                    if (i + 1 >= args.size()) {
                        fprintf(stderr, "%s: 参数 -%s 需要值\n", p->prog.c_str(), key.c_str());
                        exit(2);
                    }
                    std::string val = args[++i];
                    Value cv;
                    if (spec->type == "int") cv = Value((int64_t)strtoll(val.c_str(), nullptr, 10));
                    else if (spec->type == "float") cv = Value(strtod(val.c_str(), nullptr));
                    else cv = Value(new StrObj(val));
                    ns->attrs[spec->dest] = cv;
                } else {
                    // 位置参数
                    const ArgSpec* spec = nullptr;
                    for (auto& s : p->specs)
                        if (s.isPositional) {
                            auto it = ns->attrs.find(s.dest);
                            if (it == ns->attrs.end() || it->second.isNone()) { spec = &s; break; }
                        }
                    if (!spec) {
                        fprintf(stderr, "%s: 多余的位置参数 '%s'\n", p->prog.c_str(), tok.c_str());
                        exit(2);
                    }
                    Value cv;
                    if (spec->type == "int") cv = Value((int64_t)strtoll(tok.c_str(), nullptr, 10));
                    else if (spec->type == "float") cv = Value(strtod(tok.c_str(), nullptr));
                    else cv = Value(new StrObj(tok));
                    ns->attrs[spec->dest] = cv;
                    (void)posIdx;
                }
            }
            // required 检查
            for (auto& s : p->specs) {
                if (!s.required) continue;
                auto it = ns->attrs.find(s.dest);
                if (it == ns->attrs.end() || it->second.isNone()) {
                    fprintf(stderr, "%s: 缺少必需参数 %s\n", p->prog.c_str(),
                            s.flags.empty() ? s.dest.c_str() : s.flags.c_str());
                    exit(2);
                }
            }
            return Value(ns);
        }},
        {"parse_known_args", [](VM& vm, Value self, CallArgs& a) -> Value {
            // 简化：同 parse_args，返回 (ns, [])
            Value r = parserMethods().at("parse_args")(vm, self, a);
            auto* t = new TupleObj();
            t->items.push_back(r);
            auto* empty = new ListObj();
            t->items.push_back(Value(empty));
            return Value(t);
        }},
    };
    return m;
}

int builtinTypeIdByName(const std::string& name) {
    static const std::unordered_map<std::string, int> m = {
        {"int", (int)ObjType::Int}, {"float", (int)ObjType::Float},
        {"bool", (int)ObjType::Bool}, {"NoneType", (int)ObjType::NoneType},
        {"str", (int)ObjType::Str}, {"String", (int)ObjType::Str},
        {"list", (int)ObjType::List}, {"tuple", (int)ObjType::Tuple},
        {"dict", (int)ObjType::Dict}, {"set", (int)ObjType::Set},
        {"range", (int)ObjType::Range},
        {"bytearray", (int)ObjType::ByteArray}, {"bytes", (int)ObjType::ByteArray},
        {"function", (int)ObjType::Func}, {"generator", (int)ObjType::Generator},
        {"iterator", (int)ObjType::Iterator}, {"file", (int)ObjType::File},
        {"module", (int)ObjType::Module}, {"code", (int)ObjType::Code},
        {"slice", (int)ObjType::Slice}, {"cell", (int)ObjType::Cell},
        {"pattern", (int)ObjType::Pattern}, {"match", (int)ObjType::RegexMatch},
        {"token", (int)ObjType::Token}, {"astnode", (int)ObjType::AstNode},
        {"ArgumentParser", (int)ObjType::ArgParser},
        {"Namespace", (int)ObjType::ArgNamespace},
        {"Exception", (int)ObjType::ExceptionObj},
        {"method", (int)ObjType::BoundMethod},
        {"Integer", (int)ObjType::Int}, {"Double", (int)ObjType::Float},
        {"Boolean", (int)ObjType::Bool},
    };
    auto it = m.find(name);
    return it == m.end() ? -1 : it->second;
}

bool builtinTypeHasMethod(int builtinType, const std::string& name) {
    if (builtinType < 0) return false;
    return methodByUid((ObjType)builtinType, internUid(name)) != nullptr;
}

// ---------------------------------------------------------------- 内建类型类对象（单例）
Value builtinTypeClass(ObjType t) {
    static std::unordered_map<int, Value> cache;
    int key = (int)t;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;   // Value 拷贝 → incref
    auto* c = new ClassObj();
    c->isBuiltin = true;
    c->builtinType = key;
    c->jitIntrinsic = (uint8_t)jitIntrinsicForBuiltinType(t);
    switch (t) {
        case ObjType::Int: c->name = "int"; break;
        case ObjType::Float: c->name = "float"; break;
        case ObjType::Bool: c->name = "bool"; break;
        case ObjType::NoneType: c->name = "NoneType"; break;
        case ObjType::Str: c->name = "str"; break;
        case ObjType::List: c->name = "list"; break;
        case ObjType::Tuple: c->name = "tuple"; break;
        case ObjType::Dict: c->name = "dict"; break;
        case ObjType::Set: c->name = "set"; break;
        case ObjType::ByteArray: c->name = "bytearray"; break;
        case ObjType::Range: c->name = "range"; break;
        case ObjType::Func: c->name = "function"; break;
        case ObjType::Generator: c->name = "generator"; break;
        case ObjType::Iterator: c->name = "iterator"; break;
        case ObjType::File: c->name = "file"; break;
        case ObjType::Module: c->name = "module"; break;
        case ObjType::Code: c->name = "code"; break;
        case ObjType::Slice: c->name = "slice"; break;
        case ObjType::Cell: c->name = "cell"; break;
        case ObjType::Pattern: c->name = "pattern"; break;
        case ObjType::RegexMatch: c->name = "match"; break;
        case ObjType::Token: c->name = "token"; break;
        case ObjType::AstNode: c->name = "astnode"; break;
        case ObjType::ArgParser: c->name = "ArgumentParser"; break;
        case ObjType::ArgNamespace: c->name = "Namespace"; break;
        case ObjType::ExceptionObj: c->name = "Exception"; break;
        case ObjType::BoundMethod: c->name = "method"; break;
        default: c->name = "object"; break;
    }
    cache[key] = Value(c);
    return cache[key];   // Value 拷贝 → incref
}

// ---------------------------------------------------------------- 属性查找
// 沿继承链查方法。
// 原来用 std::function 递归：每次方法调用都要构造一个 std::function
// （≥32 字节的堆分配 + 间接调用），而方法查找是最高频的路径之一。
// 换成普通递归后这些分配全部消失。
static bool findMethodIn(ClassObj* c, uint32_t uid, Value& out,
                         const Value* selfForBind) {
    auto it = c->methods.find(uid);
    if (it != c->methods.end()) {
        if (selfForBind) {
            auto* bm = new BoundMethodObj();
            bm->self = *selfForBind;
            bm->func = it->second;
            out = Value(bm);
        } else {
            out = it->second;
        }
        return true;
    }
    for (auto* b : c->bases)
        if (findMethodIn(b, uid, out, selfForBind)) return true;
    return false;
}

bool lookupMethod(VM& vm, const Value& obj, const std::string& name, Value& out) {
    (void)vm;
    if (!obj.isObj()) return false;
    const uint32_t uid = internUid(name);   // 类表键是名字 id
    Obj* o = obj.u.obj;
    if (o->type == ObjType::Instance) {
        auto* inst = static_cast<InstanceObj*>(o);
        return inst->cls ? findMethodIn(inst->cls, uid, out, &obj) : false;
    }
    if (o->type == ObjType::Class)
        return findMethodIn(static_cast<ClassObj*>(o), uid, out, nullptr);
    return loadAttr(vm, obj, name, out);
}

// AST 字段值 → 运行时值（节点包装共享 arena 保活）
static Value fieldValueToValue(const ast::FieldValue& v, std::shared_ptr<void> arena) {
    if (auto* p = std::get_if<std::shared_ptr<ast::FieldList>>(&v)) {
        auto* r = new ListObj();
        if (*p)
            for (auto& item : (*p)->items)
                r->items.push_back(fieldValueToValue(item, arena));
        return Value(r);
    }
    if (auto* p = std::get_if<std::shared_ptr<ast::FieldDict>>(&v)) {
        auto* d = new DictObj();
        if (*p)
            for (auto& kv : (*p)->entries)
                d->set(Value(new StrObj(kv.first)), fieldValueToValue(kv.second, arena));
        return Value(d);
    }
    if (auto* p = std::get_if<ast::AST*>(&v)) {
        if (!*p) return Value();
        auto* o = new AstNodeObj();
        o->node = *p;
        o->typeName = (*p)->clsName();
        o->arena = arena;
        return Value(o);
    }
    if (auto* p = std::get_if<std::vector<ast::AST*>>(&v)) {
        auto* r = new ListObj();
        for (auto* n : *p) {
            if (!n) { r->items.push_back(Value()); continue; }
            auto* o = new AstNodeObj();
            o->node = n;
            o->typeName = n->clsName();
            o->arena = arena;
            r->items.push_back(Value(o));
        }
        return Value(r);
    }
    if (auto* p = std::get_if<std::string>(&v)) return Value(new StrObj(*p));
    if (auto* p = std::get_if<int64_t>(&v)) return Value(*p);
    if (auto* p = std::get_if<double>(&v)) return Value(*p);
    if (auto* p = std::get_if<bool>(&v)) return Value(*p);
    if (auto* p = std::get_if<std::vector<std::string>>(&v)) {
        auto* r = new ListObj();
        for (auto& s : *p) r->items.push_back(Value(new StrObj(s)));
        return Value(r);
    }
    if (auto* p = std::get_if<std::vector<int64_t>>(&v)) {
        auto* r = new ListObj();
        for (auto i : *p) r->items.push_back(Value(i));
        return Value(r);
    }
    return Value();
}

// 沿类层次查找成员：方法优先，其次类属性，深度优先遍历 bases。
//
// 重构前这里是 `std::function<bool(ClassObj*)>` 的递归 lambda：每次属性
// 未命中槽位就构造一个 ≥32 字节的 std::function（闭包捕获 vm/out/methodSelf
// 等，可能直接堆分配），再逐层 find。改成普通递归函数后这一层开销归零，
// 语义（方法优先于类属性、bases 按声明顺序深度优先）保持不变。
// 与 findClassMember 相同，但基类链跳过 interface（其方法是 stub，不算实现）。
// by 委托要在接口 stub 之前命中。
static bool findClassMemberNI(ClassObj* c, uint32_t uid, const Value& self,
                              Value& out, Value* methodSelf) {
    auto mit = c->methods.find(uid);
    if (mit != c->methods.end()) {
        if (methodSelf) {
            out = mit->second;
            *methodSelf = self;
            return true;
        }
        auto* bm = new BoundMethodObj();
        bm->self = self;
        bm->func = mit->second;
        out = Value(bm);
        return true;
    }
    auto ait = c->attrs.find(uid);
    if (ait != c->attrs.end()) {
        out = ait->second;
        return true;
    }
    for (auto* b : c->bases)
        if (!b->isInterface && findClassMemberNI(b, uid, self, out, methodSelf)) return true;
    return false;
}

static bool findClassMember(ClassObj* c, uint32_t uid, const Value& self,
                            Value& out, Value* methodSelf) {
    auto mit = c->methods.find(uid);
    if (mit != c->methods.end()) {
        if (methodSelf) {
            // 方法调用：直接 (func, self)，省掉一次 BoundMethod 分配
            out = mit->second;
            *methodSelf = self;
            return true;
        }
        auto* bm = new BoundMethodObj();
        bm->self = self;
        bm->func = mit->second;
        out = Value(bm);
        return true;
    }
    auto ait = c->attrs.find(uid);
    if (ait != c->attrs.end()) {
        out = ait->second;
        return true;
    }
    for (auto* b : c->bases)
        if (findClassMember(b, uid, self, out, methodSelf)) return true;
    return false;
}

// 沿类层次查找某个方法（不做绑定）：找到返回 true 并把方法值写入 out。
static bool findClassMethod(ClassObj* c, uint32_t uid, Value& out) {
    if (!c) return false;
    auto mit = c->methods.find(uid);
    if (mit != c->methods.end()) { out = mit->second; return true; }
    for (auto* b : c->bases)
        if (findClassMethod(b, uid, out)) return true;
    return false;
}

bool findClassMethodUid(ClassObj* c, uint32_t uid, Value& out) {
    return findClassMethod(c, uid, out);
}

// ---- isinstance / issubclass 核心（内建与 JIT 内建特化共用同一份实现）----
// 原先 builtins.cpp 里用 std::function 递归 + 元组分支经 vm.callValue 回调自身，
// 每次 isinstance 都要构造闭包；这里改成普通递归函数与直接递归，语义逐条保留。
static bool classInheritsBuiltin(const ClassObj* c, int builtinType) {
    if (!c) return false;
    if (c->isBuiltin && c->builtinType == builtinType) return true;
    for (const ClassObj* b : c->bases)
        if (classInheritsBuiltin(b, builtinType)) return true;
    return false;
}

static bool instanceInheritsBuiltin(const Value& obj, int builtinType) {
    if (!obj.isObj() || obj.u.obj->type != ObjType::Instance) return false;
    return classInheritsBuiltin(obj.as<InstanceObj>()->cls, builtinType);
}

static bool classIsOrInherits(const ClassObj* c, const ClassObj* target) {
    if (!c) return false;
    if (c == target) return true;
    for (const ClassObj* b : c->bases)
        if (classIsOrInherits(b, target)) return true;
    return false;
}

static bool interfaceMatch(const ClassObj* c, const ClassObj* target) {
    if (!c) return false;
    for (const auto& in : c->interfaces)
        if (in == target->name) return true;
    for (const ClassObj* b : c->bases)
        if (b == target || interfaceMatch(b, target)) return true;
    return false;
}

bool isInstanceValue(VM& vm, const Value& obj, const Value& clsV) {
    // 元组形式 isinstance(x, (a, b))
    if (clsV.isObj() && clsV.u.obj->type == ObjType::Tuple) {
        for (const auto& c : clsV.as<TupleObj>()->items)
            if (isInstanceValue(vm, obj, c)) return true;
        return false;
    }
    // object 作为根类
    if (clsV.isObj() && clsV.u.obj->type == ObjType::Func &&
        clsV.as<FuncObj>()->name == "object") return true;
    if (!clsV.isObj() || clsV.u.obj->type != ObjType::Class)
        throw RuntimeError("isinstance() 的第二个参数必须是类型");
    auto* target = clsV.as<ClassObj>();
    if (target->isException && obj.isObj() && obj.u.obj->type == ObjType::ExceptionObj)
        return excTypeMatch(obj, target->name);
    if (target->isConcept)
        return typeCheckDesc(vm, target->name, obj);
    if (target->isBuiltin) {
        switch (target->builtinType) {
            case (int)ObjType::Int:
                return (obj.isInt() && !obj.isBool()) ||
                       instanceInheritsBuiltin(obj, (int)ObjType::Int);
            case (int)ObjType::Float:
                return obj.isFloat() || instanceInheritsBuiltin(obj, (int)ObjType::Float);
            case (int)ObjType::Bool:
                return obj.isBool() || instanceInheritsBuiltin(obj, (int)ObjType::Bool);
            case (int)ObjType::NoneType: return obj.isNone();
            case (int)ObjType::Str:
                return (obj.isObj() && obj.u.obj->type == ObjType::Str) ||
                       instanceInheritsBuiltin(obj, (int)ObjType::Str);
            case (int)ObjType::List:
                return obj.isObj() && obj.u.obj->type == ObjType::List;
            case (int)ObjType::Tuple:
                return obj.isObj() && obj.u.obj->type == ObjType::Tuple;
            case (int)ObjType::Dict:
                return obj.isObj() && obj.u.obj->type == ObjType::Dict;
            case (int)ObjType::Set:
                return obj.isObj() && obj.u.obj->type == ObjType::Set;
            case (int)ObjType::ByteArray: {
                if (!obj.isObj() || obj.u.obj->type != ObjType::ByteArray) return false;
                return target->name == "bytes" ? obj.as<ByteArrayObj>()->frozen
                                               : !obj.as<ByteArrayObj>()->frozen;
            }
            case (int)ObjType::Func:
                return obj.isObj() && obj.u.obj->type == ObjType::Func;
            case (int)ObjType::Module:
                return obj.isObj() && obj.u.obj->type == ObjType::Module;
            default: return false;
        }
    }
    if (obj.isObj() && obj.u.obj->type == ObjType::Instance) {
        auto* inst = obj.as<InstanceObj>();
        if (!inst->cls) return false;
        if (target->isInterface) return interfaceMatch(inst->cls, target);
        return classIsOrInherits(inst->cls, target);
    }
    return false;
}

bool isSubclassValue(VM& vm, const Value& cV, const Value& tV) {
    if (!cV.isObj() || cV.u.obj->type != ObjType::Class)
        throw RuntimeError("TypeError: issubclass() 的第一个参数必须是类");
    // 元组形式 issubclass(C, (A, B))
    if (tV.isObj() && tV.u.obj->type == ObjType::Tuple) {
        for (const auto& e : tV.as<TupleObj>()->items) {
            bool elemOk = (e.isObj() && e.u.obj->type == ObjType::Class) ||
                          (e.isObj() && e.u.obj->type == ObjType::Func &&
                           e.as<FuncObj>()->name == "object");
            if (!elemOk)
                throw RuntimeError("TypeError: issubclass() 的第二个参数必须是类或类的元组");
            if (isSubclassValue(vm, cV, e)) return true;
        }
        return false;
    }
    if (tV.isObj() && tV.u.obj->type == ObjType::Func &&
        tV.as<FuncObj>()->name == "object") return true;
    if (!tV.isObj() || tV.u.obj->type != ObjType::Class)
        throw RuntimeError("TypeError: issubclass() 的第二个参数必须是类或类的元组");
    auto* cls = cV.as<ClassObj>();
    auto* target = tV.as<ClassObj>();
    if (target->isBuiltin) {
        if (cls == target) return true;
        if (target->builtinType >= 0)
            return classInheritsBuiltin(cls, target->builtinType);
        return false;
    }
    if (cls->isBuiltin) return false;
    return classIsOrInherits(cls, target);
}

// 轻量属性元表 → DictObj（供反射 / cordis / ServiceLoader / proxy 直接查）。
static Value metaDictValue(const std::unordered_map<std::string, Value>& m) {
    auto* d = new DictObj();
    for (auto& [k, v] : m) d->set(Value(makeStr(k)), v);
    return Value(d);
}

static Value fieldMetaDictValue(ClassObj* cls) {
    auto* d = new DictObj();
    for (auto& [field, attrs] : cls->fieldMetaAttrs)
        d->set(Value(makeStr(field)), metaDictValue(attrs));
    return Value(d);
}

// 方法元数据：{method_name: method.__attrs__}（直接查方法表与扩展方法槽，不扫字符串）
static Value methodMetaDictValue(ClassObj* cls, VM* vm) {
    auto* d = new DictObj();
    for (auto& [k, v] : cls->methods) {
        if (v.isObj() && v.u.obj->type == ObjType::Func)
            d->set(uidNameValue(k), metaDictValue(v.as<FuncObj>()->metaAttrs));
    }
    if (vm) {
        // 合并 extend 块注册到类型 id 方法槽里的扩展方法元数据
        auto merge = [&](ClassObj* c) {
            uint64_t key = (c->isBuiltin && c->builtinType >= 0)
                               ? (uint64_t)c->builtinType
                               : ((uint64_t)(uintptr_t)c | (1ULL << 63));
            auto it = vm->extMethods.find(key);
            if (it == vm->extMethods.end()) return;
            for (auto& [uid, fn] : it->second)
                if (fn.isObj() && fn.u.obj->type == ObjType::Func)
                    d->set(uidNameValue(uid), metaDictValue(fn.as<FuncObj>()->metaAttrs));
        };
        for (ClassObj* c = cls; c; c = c->bases.empty() ? nullptr : c->bases[0]) {
            merge(c);
            if (c->bases.size() <= 1) break;
            for (size_t i = 1; i < c->bases.size(); i++) merge(c->bases[i]);
        }
    }
    return Value(d);
}

// 一个名字是否为运算符重载魔术方法（用于 Class.__ops__ 自描述）。
// 与 overloadingMethod() 的二元/比较集合保持一致，并补齐一元与反向运算。
static bool isOperatorMethodName(const std::string& s) {
    static const std::unordered_set<std::string> ops = {
        "__add__", "__sub__", "__mul__", "__div__", "__mod__", "__pow__", "__floordiv__",
        "__radd__", "__rsub__", "__rmul__", "__rdiv__", "__rmod__", "__rpow__", "__rfloordiv__",
        "__eq__", "__ne__", "__lt__", "__le__", "__gt__", "__ge__",
        "__neg__", "__pos__", "__invert__", "__abs__",
        "__len__", "__getitem__", "__setitem__", "__delitem__", "__contains__",
        "__iter__", "__next__", "__call__", "__bool__", "__hash__", "__str__", "__repr__",
    };
    return ops.count(s) != 0;
}

// 内建装箱标量类型（Integer/Double/Boolean/String）经 unboxValue 自动拆箱后
// 支持的运算集——这些运算没有以 __xxx__ 方法形式存在于类方法表里，但确实
// 可用，故在 __ops__ 自描述中显式报告。
static std::vector<std::string> builtinBoxOps(ObjType t) {
    std::vector<std::string> v = {"__add__", "__eq__", "__ne__", "__lt__", "__le__", "__gt__", "__ge__"};
    if (t == ObjType::Int || t == ObjType::Float || t == ObjType::Bool) {
        for (auto* n : {"__sub__", "__mul__", "__div__", "__mod__", "__pow__", "__floordiv__",
                        "__neg__", "__pos__", "__abs__"})
            v.push_back(n);
    }
    if (t == ObjType::Str) {
        for (auto* n : {"__mul__", "__len__", "__getitem__", "__contains__"})
            v.push_back(n);
    }
    return v;
}

// 组装 Class.__ops__ 的字符串列表：类层次里显式定义的 dunder 运算符 +
// 内建装箱类型的隐式标量运算。去重并排序，结果稳定。
static Value classOpsValue(ClassObj* cls) {
    std::vector<std::string> names;
    std::function<void(ClassObj*)> walk = [&](ClassObj* c) {
        for (auto& [k, x] : c->methods) {
            std::string n = uidName(k);
            if (isOperatorMethodName(n)) names.push_back(n);
        }
        // 标量类型对象靠 unboxValue 支持运算，方法表里没有对应 dunder；
        // 沿继承链遇到它们时补报隐式运算集。覆盖装箱类（Integer/Double/
        // Boolean/String）与小写转换类型（int/float/bool/str），两者 builtinType
        // 相同。这样 class Box(Integer) 也能问出继承的运算，int.__ops__ 亦非空。
        if (c->isBuiltin && (c->builtinType == (int)ObjType::Int ||
                             c->builtinType == (int)ObjType::Float ||
                             c->builtinType == (int)ObjType::Bool ||
                             c->builtinType == (int)ObjType::Str)) {
            for (auto& n : builtinBoxOps(static_cast<ObjType>(c->builtinType))) names.push_back(n);
        }
        for (auto* b : c->bases) walk(b);
    };
    walk(cls);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    auto* l = new ListObj();
    for (auto& n : names) l->items.push_back(Value(makeStr(n)));
    return Value(l);
}

// concept 的方法集 → 字符串列表（供类与实例共用）
static Value conceptMethodsValue(ClassObj* cls) {
    auto* l = new ListObj();
    size_t start = 0;
    while (start <= cls->conceptMethods.size()) {
        size_t comma = cls->conceptMethods.find(',', start);
        std::string m = cls->conceptMethods.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        size_t a = m.find_first_not_of(" \t\r\n");
        size_t b = m.find_last_not_of(" \t\r\n");
        if (a != std::string::npos)
            l->items.push_back(Value(makeStr(m.substr(a, b - a + 1))));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return Value(l);
}

// 装箱值拆箱（定义见下方）；返回实例 value 槽的只读指针（不拷贝、不增减引用）。
// 自引用（b.value = b）视为不可拆箱，避免 loadAttr / 运算符递归无限循环。
static bool unboxValue(const Value& v, const Value*& out);

bool loadAttr(VM& vm, const Value& obj, const std::string& name, Value& out,
              Value* methodSelf, uint32_t uid, bool allowDelegate) {
    // 名字 id：热路径由调用方预计算（VM::nameIdOf），这里只兜底慢路径。
    // 下面所有"是不是 __class__ / __dict__"的判断都用整数比较 ——
    // 它们是每次属性访问都要过的第一道关，字符串比较会白白吃掉几个百分点。
    if (uid == 0xFFFFFFFFu) uid = internUid(name);
    static const uint32_t kUidClass = LAX_UID("__class__");
    static const uint32_t kUidDict = LAX_UID("__dict__");
    // ---- 实例快路径优先 ----
    // 实例属性访问占绝对多数（attr 基准里 100%）。原先要先过 __class__ /
    // __dict__ 判断、再进 switch，才到实例槽查找；把实例判断提到最前面，
    // 命中时只需要「一次类型比较 + 一次 IC 槽查找 + 一次数组下标」。
    if (obj.isObj() && obj.u.obj->type == ObjType::Instance) {
        auto* inst = static_cast<InstanceObj*>(obj.u.obj);
        const int32_t slot = shapeSlotOf(inst->shape, uid);
        if (slot >= 0) {
            out = inst->slots[(size_t)slot];
            return true;
        }
        // 原生响应式代理（app.reactive）：动态属性 = 底层字典的键（track 订阅）
        if (inst->cls && inst->cls->name == "VueReactive") {
            Value* data = inst->attr(internUid("data"));
            if (data && data->isObj() && data->u.obj->type == ObjType::Dict) {
                Value out2;
                if (data->as<DictObj>()->getStr(name, out2)) {
                    // track 由键订阅表负责：读取即订阅
                    extern void appTrackKey(uint64_t key);
                    extern uint64_t appDepKey(const void* obj, const std::string& key);
                    appTrackKey(appDepKey(inst, name));
                    out = out2;
                    return true;
                }
            }
        }
        // 先找「真实实现」（自身 + 非接口基类），接口 stub 不算
        if (inst->cls && findClassMemberNI(inst->cls, uid, obj, out, methodSelf)) return true;
        // Swift 风格属性 getter：类（含基类链）定义了 __get_<name> → 调用 getter(self)
        // 方法调用上下文（obj.x(...)）时，getter 结果按 UFCS 调用（self 由调用点补上）
        if (inst->cls) {
            Value getter;
            if (findClassMethod(inst->cls, internUid("__get_" + name), getter)) {
                CallArgs a;
                a.pos.push_back(obj);
                out = vm.callValue(getter, a);
                if (methodSelf) *methodSelf = obj;
                return true;
            }
        }
        // Kotlin/Dart 风格委托：类属性 __delegate__ = ["g", ...] →
        // 成员（含属性 getter）在本类缺失时转发到 self.<path> 委托对象。
        // 路径解析与转发本身禁止再次进入委托（allowDelegate=false），
        // 否则委托字段尚未初始化时读取任意缺失属性会自引用无限递归。
        if (allowDelegate && inst->cls) {
            Value del;
            if (findClassMember(inst->cls, LAX_UID("__delegate__"), obj, del, nullptr) &&
                del.isObj() && del.u.obj->type == ObjType::List) {
                auto* lst = del.as<ListObj>();
                if (!lst->items.empty()) {
                    Value target = obj;
                    bool ok = true;
                    for (auto& seg : lst->items) {
                        std::string segName = strValue(seg);
                        Value next;
                        if (!loadAttr(vm, target, segName, next, nullptr,
                                      0xFFFFFFFFu, false)) { ok = false; break; }
                        target = next;
                    }
                    if (ok) {
                        if (name == "__delegate__") { out = del; return true; }
                        if (loadAttr(vm, target, name, out, methodSelf,
                                     0xFFFFFFFFu, false)) return true;
                    }
                }
            }
        }
        // 最后回退全链（含接口基类的默认实现）
        if (inst->cls && findClassMember(inst->cls, uid, obj, out, methodSelf)) return true;
        // 自描述属性转发到实例的类：x.__ops__ / x.__methods__ 与 X.__ops__ 一致
        if (name == "__ops__" && inst->cls) { out = classOpsValue(inst->cls); return true; }
        if (name == "__methods__" && inst->cls && inst->cls->isConcept) {
            out = conceptMethodsValue(inst->cls); return true;
        }
        // 轻量属性元表转发到实例的类：x.__attrs__ / x.__field_attrs__
        if ((name == "__attrs__" || name == "__field_attrs__" ||
             name == "__method_attrs__") && inst->cls) {
            if (loadAttr(vm, Value::acquire(inst->cls), name, out)) return true;
        }
        // 自定义异常类实例：与内建 ExceptionObj 对齐的 e.type / e.args 接口
        // （e.message 由用户 __init__ 自行设置；实例槽已在上面优先命中）
        if (inst->cls && inst->cls->isException) {
            if (name == "type" || name == "exc_type" || name == "__name__") {
                out = Value(makeStr(inst->cls->name));
                return true;
            }
            if (name == "args") {
                auto* l = new ListObj();
                Value* mv = inst->attr(LAX_UID("message"));
                if (mv && !mv->isNone()) l->items.push_back(*mv);
                out = Value(l);
                return true;
            }
        }
        if (uid == kUidClass) {
            // cls 是借来的裸指针，必须 acquire（incref）后再交给 Value，
            // 否则 Value 析构时会把类的引用计数减到 0 —— 第二次访问 __class__ 即 UAF。
            out = Value::acquire(inst->cls);
            return true;
        }
        // __dict__ 等特殊属性继续走下面的通用分支
    }
    if (!obj.isObj()) {
        if (uid == kUidClass) {
            if (obj.isInt()) { out = builtinTypeClass(ObjType::Int); return true; }
            if (obj.isFloat()) { out = builtinTypeClass(ObjType::Float); return true; }
            if (obj.isBool()) { out = builtinTypeClass(ObjType::Bool); return true; }
            if (obj.isNone()) { out = builtinTypeClass(ObjType::NoneType); return true; }  // NoneType
        }
        // 标量类型方法
        if (obj.isInt()) {
            if (const NativeMethod* mp = methodByUid(ObjType::Int, uid)) {
                if (methodSelf) {
                    // 方法调用：复用单例派发函数（self 由调用方压栈传入）
                    out = Value(stubFor(mp, name, *mp, ObjType::Int));
                    *methodSelf = obj;
                    return true;
                }
                NativeMethod m = *mp;
                auto* nf = new FuncObj();
                nf->name = name;
                nf->native = [m, obj](VM& v, CallArgs& ca) -> Value { return m(v, obj, ca); };
                out = Value(nf);
                return true;
            }
        }
        if (obj.isFloat()) {
            if (const NativeMethod* mp = methodByUid(ObjType::Float, uid)) {
                if (methodSelf) {
                    out = Value(stubFor(mp, name, *mp, ObjType::Float));
                    *methodSelf = obj;
                    return true;
                }
                NativeMethod m = *mp;
                auto* nf = new FuncObj();
                nf->name = name;
                nf->native = [m, obj](VM& v, CallArgs& ca) -> Value { return m(v, obj, ca); };
                out = Value(nf);
                return true;
            }
        }
        return false;
    }
    Obj* o = obj.u.obj;
    if (uid == kUidClass) {
        // 实例的 __class__ 已在上面快路径处理；这里只剩异常对象与内建类型
        if (o->type == ObjType::ExceptionObj) {
            if (vm.findBuiltin(static_cast<ExceptionObj*>(o)->type, out)) return true;
        }
        out = builtinTypeClass(o->type);
        return true;
    }
    switch (o->type) {
        case ObjType::Instance:
            // 实例槽与类层次都没命中（快路径已试过）：落到尾部的
            // __dict__ / 方法表处理，行为与重构前一致。
            break;
        case ObjType::ExceptionObj: {
            auto* e = static_cast<ExceptionObj*>(o);
            if (name == "type" || name == "exc_type" || name == "__name__") {
                out = Value(makeStr(e->type));
                return true;
            }
            if (name == "message" || name == "msg") {
                out = Value(makeStr(e->message));
                return true;
            }
            if (name == "args") {
                auto* l = new ListObj();
                if (!e->message.empty()) l->items.push_back(Value(makeStr(e->message)));
                out = Value(l);
                return true;
            }
            if (name == "str" || name == "text") {
                out = Value(makeStr(exceptionToString(obj)));
                return true;
            }
            if (name == "with_traceback" || name == "add_note") return false;
            return false;
        }
        case ObjType::Class: {
            auto* cls = static_cast<ClassObj*>(o);
            auto it = cls->attrs.find(uid);
            if (it != cls->attrs.end()) { out = it->second; return true; }
            auto mit = cls->methods.find(uid);
            if (mit != cls->methods.end()) { out = mit->second; return true; }
            // 异常类：提供兼容的 __init__(self, msg)，子类里的 super().__init__(msg) 可用
            if (cls->isException && name == "__init__") {
                auto* nf = new FuncObj();
                nf->name = "__init__";
                nf->native = [](VM&, CallArgs& a) -> Value {
                    Value self = a.get("self", 0, Value());
                    Value msg = a.get("msg", 1, Value());
                    if (!msg.isNone() && self.isObj()) {
                        if (self.u.obj->type == ObjType::ExceptionObj)
                            self.as<ExceptionObj>()->message = strValue(msg);
                        else if (self.u.obj->type == ObjType::Instance)
                            self.as<InstanceObj>()->setAttr(LAX_UID("message"), Value(makeStr(strValue(msg))));
                    }
                    return Value();
                };
                out = Value(nf);
                return true;
            }
            // 反射元数据：类文档字符串与类级变量注解
            if (name == "__name__") { out = Value(makeStr(cls->name)); return true; }
            if (name == "__doc__") { out = Value(makeStr(cls->doc)); return true; }
            if (name == "__annotations__") {
                auto* d = new DictObj();
                for (size_t i = 0; i < cls->varAnnotsKeys.size() && i < cls->varAnnotsVals.size(); i++)
                    d->set(Value(makeStr(cls->varAnnotsKeys[i])), Value(makeStr(cls->varAnnotsVals[i])));
                out = Value(d);
                return true;
            }
            // 运行时自描述：concept 要求的方法集（"m1,m2" → 字符串列表）
            if (name == "__methods__" && cls->isConcept) {
                out = conceptMethodsValue(cls);
                return true;
            }
            // 运行时自描述：重载的运算符（自定义 dunder + 内建装箱标量运算）
            if (name == "__ops__") {
                out = classOpsValue(cls);
                return true;
            }
            // 轻量属性元表（类自身与字段；自身为空时沿基类链查，代理子类可用）
            if (name == "__method_attrs__") { out = methodMetaDictValue(cls, &vm); return true; }
            if (name == "__attrs__" || name == "__field_attrs__") {
                bool own = name == "__attrs__" ? !cls->metaAttrs.empty()
                                               : !cls->fieldMetaAttrs.empty();
                if (own) {
                    out = name == "__attrs__" ? metaDictValue(cls->metaAttrs)
                                              : fieldMetaDictValue(cls);
                    return true;
                }
                for (auto* b : cls->bases) {
                    Value bv = Value::acquire(b);
                    Value r;
                    if (loadAttr(vm, bv, name, r) && r.isObj() && r.u.obj->type == ObjType::Dict &&
                        r.as<DictObj>()->size() > 0) {
                        out = r;
                        return true;
                    }
                }
                out = name == "__attrs__" ? metaDictValue(cls->metaAttrs)
                                          : fieldMetaDictValue(cls);
                return true;
            }
            for (auto* b : cls->bases) {
                // 同上：bases 里的指针是类持有的，不是 V 的，必须 acquire
                Value bv = Value::acquire(b);
                if (loadAttr(vm, bv, name, out)) return true;
            }
            return false;
        }
        case ObjType::Module: {
            auto* mod = static_cast<ModuleObj*>(o);
            // 走 getGlobal：加锁读，避免与 goroutine 里的 OP_LOAD_GLOBAL 竞争
            return mod->getGlobal(name, out);
        }
        case ObjType::Func: {
            auto* f = static_cast<FuncObj*>(o);
            if (name == "__name__") { out = Value(makeStr(f->name)); return true; }
            if (name == "__doc__") { out = Value(makeStr(f->doc)); return true; }
            if (name == "__module__") {
                out = Value(makeStr(f->module ? f->module->name : ""));
                return true;
            }
            if (name == "__annotations__") {
                auto* d = new DictObj();
                for (size_t i = 0; i < f->paramNames.size() && i < f->paramAnnos.size(); i++) {
                    if (f->paramAnnos[i].empty()) continue;
                    d->set(Value(makeStr(f->paramNames[i])), Value(makeStr(f->paramAnnos[i])));
                }
                if (!f->returnAnno.empty())
                    d->set(Value(makeStr("return")), Value(makeStr(f->returnAnno)));
                out = Value(d);
                return true;
            }
            if (name == "__defaults__") {
                auto* t = new TupleObj();
                t->items = f->defaults;
                out = Value(t);
                return true;
            }
            if (name == "__kwdefaults__") { out = Value(); return true; }
            if (name == "__attrs__") { out = metaDictValue(f->metaAttrs); return true; }
            return false;
        }
        case ObjType::BoundMethod: {
            auto* bm = static_cast<BoundMethodObj*>(o);
            if (name == "__self__") { out = bm->self; return true; }
            if (name == "__func__") { out = bm->func; return true; }
            if (name == "__name__") {
                if (bm->func.isObj() && bm->func.u.obj->type == ObjType::Func)
                    out = Value(makeStr(bm->func.as<FuncObj>()->name));
                else out = Value(makeStr(""));
                return true;
            }
            if (name == "__attrs__" && bm->func.isObj() &&
                bm->func.u.obj->type == ObjType::Func) {
                out = metaDictValue(bm->func.as<FuncObj>()->metaAttrs);
                return true;
            }
            return false;
        }
        case ObjType::AstNode: {
            auto* n = static_cast<AstNodeObj*>(o);
            auto* node = static_cast<ast::AST*>(n->node);
            if (name == "type" || name == "_type" || name == "kind") {
                out = Value(makeStr(n->typeName));
                return true;
            }
            // 统一位置模型（与 1.5 位置表 / 4.6 sourcemap 同一口径：行/列 1-based 按码点，
            // 偏移 0-based 按码点）。普通编译期 AST 只有 line/col/end_*；PEG 节点另有 start/end/span/text。
            if (name == "line") { out = Value((int64_t)node->line); return true; }
            if (name == "col") { out = Value((int64_t)node->col); return true; }
            if (name == "end_line") { out = Value((int64_t)node->endLine); return true; }
            if (name == "end_col") { out = Value((int64_t)node->endCol); return true; }
            if (name == "filename" || name == "source") {
                // 节点来源文件名（source 是常见 AST 约定叫法；源码文本用 .text）
                auto* g = dynamic_cast<ast::GenericNode*>(node);
                if (g && !g->filename.empty()) out = Value(new StrObj(g->filename));
                else out = Value();
                return true;
            }
            if (name == "byte_start" || name == "byte_end") {
                auto* g = dynamic_cast<ast::GenericNode*>(node);
                bool startB = name == "byte_start";
                if (g && startB && g->byteStart >= 0) {
                    out = Value(g->byteStart);
                } else if (g && !startB && g->byteEnd >= 0) {
                    out = Value(g->byteEnd);
                } else if (!g || g->startOffset < 0 || !g->source) {
                    out = Value((int64_t)-1);
                } else {
                    out = Value((int64_t)utf8ByteOffset(
                        *g->source, startB ? g->startOffset : g->endOffset));
                }
                return true;
            }
            if (name == "start" || name == "end" || name == "span" || name == "text") {
                auto* g = dynamic_cast<ast::GenericNode*>(node);
                if (!g || g->startOffset < 0) {
                    if (name == "text") out = Value();
                    else if (name == "span") out = Value();
                    else out = Value((int64_t)-1);
                    return true;
                }
                if (name == "start") { out = Value(g->startOffset); return true; }
                if (name == "end") { out = Value(g->endOffset); return true; }
                if (name == "span") {
                    auto* t = new TupleObj();
                    t->items.push_back(Value(g->startOffset));
                    t->items.push_back(Value(g->endOffset));
                    out = Value(t);
                    return true;
                }
                if (!g->source) { out = Value(); return true; }
                size_t b0 = utf8ByteOffset(*g->source, g->startOffset);
                size_t b1 = utf8ByteOffset(*g->source, g->endOffset);
                out = Value(new StrObj(g->source->substr(b0, b1 > b0 ? b1 - b0 : 0)));
                return true;
            }
            if (name == "_fields") {
                auto* r = new ListObj();
                for (auto& f : node->fields()) r->items.push_back(Value(makeStr(f)));
                out = Value(r);
                return true;
            }
            if (name == "_field_types") {
                auto* r = new ListObj();
                for (auto& f : node->fieldTypes()) r->items.push_back(Value(makeStr(f)));
                out = Value(r);
                return true;
            }
            if (name == "dump") {
                out = Value(makeStr(node->dump()));
                return true;
            }
            if (name == "repr") {
                out = Value(makeStr(node->repr()));
                return true;
            }
            if (name == "children") {
                auto* r = new ListObj();
                for (auto* c : node->children()) {
                    auto* o2 = new AstNodeObj();
                    o2->node = c;
                    o2->typeName = c->clsName();
                    o2->arena = n->arena;
                    r->items.push_back(Value(o2));
                }
                out = Value(r);
                return true;
            }
            ast::FieldValue fv;
            if (node->getField(name, fv)) {
                out = fieldValueToValue(fv, n->arena);
                return true;
            }
            return false;
        }
        case ObjType::ArgNamespace: {
            auto* ns = static_cast<ArgNamespaceObj*>(o);
            auto it = ns->attrs.find(name);
            if (it != ns->attrs.end()) { out = it->second; return true; }
            return false;
        }
        case ObjType::File: {
            auto* f = static_cast<FileObj*>(o);
            if (name == "closed") { out = Value(f->closed); return true; }
            if (name == "name") { out = Value(makeStr(f->path)); return true; }
            if (name == "mode") { out = Value(makeStr(f->mode)); return true; }
            break;   // 属性没命中 → 落到尾部方法表回退（read/write/isatty 等）
        }
        case ObjType::Token: {
            auto* t = static_cast<TokenObj*>(o);
            if (name == "type") { out = Value(makeStr(t->type)); return true; }
            if (name == "text") { out = Value(makeStr(t->text)); return true; }
            if (name == "string") { out = Value(makeStr(t->string)); return true; }
            if (name == "line") { out = Value((int64_t)t->line); return true; }
            if (name == "col") { out = Value((int64_t)t->col); return true; }
            if (name == "int") { out = Value(t->intVal); return true; }
            if (name == "float") { out = Value(t->floatVal); return true; }
            return false;
        }
        default: break;
    }
    if (uid == kUidDict && o->type == ObjType::Instance) {
        auto* d = new DictObj();
        auto* inst = static_cast<InstanceObj*>(o);
        // slots 与 shape->uids 严格平行；取 min 只是为了在极端情况下（不该
        // 发生）不越界，而不是兜底某种合法状态。
        const size_t n = std::min(inst->slots.size(), inst->shape->uids.size());
        for (size_t i = 0; i < n; i++)
            d->set(Value(makeStr(uidName(inst->shape->uids[i]))), inst->slots[i]);
        out = Value(d);
        return true;
    }
    if (const NativeMethod* mp = methodByUid(o->type, uid)) {
        if (methodSelf) {
            // 方法调用：复用单例派发函数，省掉每次 new FuncObj + 闭包捕获
            out = Value(stubFor(mp, name, *mp, o->type));
            *methodSelf = obj;
            return true;
        }
        NativeMethod m = *mp;
        auto* nf = new FuncObj();
        nf->name = name;
        nf->native = [m, obj](VM& v, CallArgs& ca) -> Value { return m(v, obj, ca); };
        out = Value(nf);
        return true;
    }
    // 装箱实例（Integer(5) / class Box(Integer) 等）：自身的类方法与内建方法表
    // 都没有该成员时，回退到拆箱后的标量再查一次，让 Integer(5).bit_length()
    // 这类标量原生方法对装箱实例可用。methodSelf 透传，保证方法调用时 self
    // 是拆箱后的标量（原生方法按标量 self 实现）。uid 已解析，直接透传避免重复 intern。
    const Value* unboxed = nullptr;
    if (unboxValue(obj, unboxed)) {
        // 防止用户把 .value 改成自引用（b.value = b）导致无限递归
        if (!unboxed->isObj() || unboxed->u.obj != obj.u.obj)
            return loadAttr(vm, *unboxed, name, out, methodSelf, uid);
    }
    return false;
}

void storeAttr(VM& vm, const Value& obj, const std::string& name, const Value& v,
               uint32_t uid) {
    if (uid == 0xFFFFFFFFu) uid = internUid(name);
    if (obj.isObj() && obj.u.obj->type == ObjType::Instance) {
        auto* inst = obj.as<InstanceObj>();
        // 原生响应式代理（app.reactive）：写 = 底层字典 set + 触发订阅
        if (inst->cls && inst->cls->name == "VueReactive") {
            Value* data = inst->attr(internUid("data"));
            if (data && data->isObj() && data->u.obj->type == ObjType::Dict) {
                data->as<DictObj>()->setStr(name, v);
                extern void appTriggerKey(VM& vm, uint64_t key);
                extern uint64_t appDepKey(const void* obj, const std::string& key);
                appTriggerKey(vm, appDepKey(inst, name));
                return;
            }
        }
        // Swift 风格属性 setter：类（含基类链）定义了 __set_<name> → 调用 setter(self, v)
        if (inst->cls) {
            Value setter;
            if (findClassMethod(inst->cls, internUid("__set_" + name), setter)) {
                CallArgs a;
                a.pos.push_back(obj);
                a.pos.push_back(v);
                vm.callValue(setter, a);
                return;
            }
        }
        inst->setAttr(uid, v);
        return;
    }
    if (obj.isObj() && obj.u.obj->type == ObjType::Module) {
        obj.as<ModuleObj>()->setGlobalUid(uid, v);
        return;
    }
    if (obj.isObj() && obj.u.obj->type == ObjType::Class) {
        obj.as<ClassObj>()->setClassAttr(name, v);
        return;
    }
    vm.runtimeError(strfmt("类型 '", typeNameOf(obj), "' 的属性不可赋值"));
}

void delAttr(VM& vm, const Value& obj, const std::string& name, uint32_t uid) {
    if (obj.isObj()) {
        if (obj.u.obj->type == ObjType::Instance) {
            auto* inst = obj.as<InstanceObj>();
            const uint32_t key = (uid != 0xFFFFFFFFu) ? uid : internUid(name);
            if (inst->delAttrField(key)) return;
            vm.runtimeError(strfmt("AttributeError: '", typeNameOf(obj),
                                   "' 没有属性 '", name, "'"));
        }
        if (obj.u.obj->type == ObjType::Module) {
            if (obj.as<ModuleObj>()->delGlobal(name)) return;
            vm.runtimeError(strfmt("AttributeError: 模块 '", obj.as<ModuleObj>()->name,
                                   "' 没有属性 '", name, "'"));
        }
        if (obj.u.obj->type == ObjType::Class) {
            auto* cls = obj.as<ClassObj>();
            // 类属性 / 方法都可以删；基类上的不算（与 Python 一致）
            if (cls->attrs.erase(internUid(name))) { cls->invalidateMemberCaches(); return; }
            if (cls->methods.erase(internUid(name))) { cls->invalidateMemberCaches(); return; }
            vm.runtimeError(strfmt("AttributeError: 类 '", cls->name,
                                   "' 没有属性 '", name, "'"));
        }
    }
    vm.runtimeError(strfmt("AttributeError: 类型 '", typeNameOf(obj),
                               "' 的属性不可删除"));
}

// dir(C)/dir(inst) 的类侧名字缓存：成员增删时由 ClassObj::invalidateMemberCaches 失效。
// 名字按「方法→属性→基类」收集，排序去重后连同 "__ops__"/"__class__" 一起缓存；
// 缓存值是共享不可变 StrObj 的 Value 列表，dir() 热路径只做一次 shared_ptr 读 +
// 列表项拷贝（无需每次重新分配名字字符串对象）。
static std::vector<Value> collectClassDirSorted(ClassObj* cls, bool forInstance) {
    std::vector<Value> out;
    if (forInstance) {
        std::function<void(ClassObj*)> walk = [&](ClassObj* c) {
            for (auto& [k, x] : c->methods) out.push_back(uidNameValue(k));
            for (auto& [k, x] : c->attrs) out.push_back(uidNameValue(k));
            for (auto* b : c->bases) walk(b);
        };
        walk(cls);
        out.push_back(uidNameValue(internUid("__ops__")));
        out.push_back(uidNameValue(internUid("__attrs__")));
        out.push_back(uidNameValue(internUid("__field_attrs__")));
        out.push_back(uidNameValue(internUid("__method_attrs__")));
        if (cls->isConcept) out.push_back(uidNameValue(internUid("__methods__")));
    } else {
        for (auto& [k, x] : cls->methods) out.push_back(uidNameValue(k));
        for (auto& [k, x] : cls->attrs) out.push_back(uidNameValue(k));
        for (auto* b : cls->bases)
            for (auto& [k, x] : b->methods) out.push_back(uidNameValue(k));
        out.push_back(uidNameValue(internUid("__ops__")));
        out.push_back(uidNameValue(internUid("__attrs__")));
        out.push_back(uidNameValue(internUid("__field_attrs__")));
        out.push_back(uidNameValue(internUid("__method_attrs__")));
        if (cls->isConcept) out.push_back(uidNameValue(internUid("__methods__")));
    }
    out.push_back(uidNameValue(internUid("__class__")));
    std::sort(out.begin(), out.end(), [](const Value& a, const Value& b) {
        return a.as<StrObj>()->s < b.as<StrObj>()->s;
    });
    out.erase(std::unique(out.begin(), out.end(), [](const Value& a, const Value& b) {
        return a.as<StrObj>()->s == b.as<StrObj>()->s;
    }), out.end());
    return out;
}

Value makeDirList(const Value& v) {
    auto* l = new ListObj();
    if (!v.isObj()) {
        if (v.isInt()) {
            l->items = {Value(new StrObj("bit_length")), Value(new StrObj("to_bytes")),
                        Value(new StrObj("__class__"))};
        } else if (v.isFloat()) {
            l->items = {Value(new StrObj("is_integer")), Value(new StrObj("__class__"))};
        }
        return Value(l);
    }
    Obj* o = v.u.obj;
    if (o->type == ObjType::Instance) {
        auto* inst = v.as<InstanceObj>();
        ClassObj* cls = inst->cls;
        if (cls) {
            auto cache = std::atomic_load(&cls->instDirCache);
            if (!cache) {
                cache = std::make_shared<const std::vector<Value>>(
                    collectClassDirSorted(cls, true));
                std::atomic_store(&cls->instDirCache, cache);
            }
            l->items = *cache;
        }
        // 实例自身字段（通常 0~2 个）：追加后保序排序去重
        if (inst->shape && !inst->shape->uids.empty()) {
            for (uint32_t k : inst->shape->uids) l->items.push_back(uidNameValue(k));
            std::sort(l->items.begin(), l->items.end(), [](const Value& a, const Value& b) {
                return a.as<StrObj>()->s < b.as<StrObj>()->s;
            });
            l->items.erase(std::unique(l->items.begin(), l->items.end(),
                                       [](const Value& a, const Value& b) {
                                           return a.as<StrObj>()->s == b.as<StrObj>()->s;
                                       }), l->items.end());
        } else if (!cls) {
            l->items.push_back(uidNameValue(internUid("__class__")));
        }
        return Value(l);
    }
    if (o->type == ObjType::Class) {
        auto* cls = v.as<ClassObj>();
        auto cache = std::atomic_load(&cls->dirCache);
        if (!cache) {
            cache = std::make_shared<const std::vector<Value>>(
                collectClassDirSorted(cls, false));
            std::atomic_store(&cls->dirCache, cache);
        }
        l->items = *cache;
        return Value(l);
    }
    if (o->type == ObjType::Module) {
        v.as<ModuleObj>()->globals.forEach([&](uint32_t k, const Value&) {
            l->items.push_back(uidNameValue(k));
        });
    } else if (auto* table = methodsForType(o->type)) {
        l->items.reserve(table->size() + 1);
        for (auto& [k, x] : *table) l->items.push_back(Value(new StrObj(k)));
    }
    if (o->type == ObjType::Func) l->items.push_back(Value(new StrObj("__attrs__")));
    l->items.push_back(Value(new StrObj("__class__")));
    std::sort(l->items.begin(), l->items.end(), [](const Value& a, const Value& b) {
        return a.as<StrObj>()->s < b.as<StrObj>()->s;
    });
    l->items.erase(std::unique(l->items.begin(), l->items.end(),
                               [](const Value& a, const Value& b) {
                                   return a.as<StrObj>()->s == b.as<StrObj>()->s;
                               }), l->items.end());
    return Value(l);
}

// ---------------------------------------------------------------- 二元运算
static bool numericOp(int op, const Value& a, const Value& b, Value& out, VM& vm);

// 运算符重载位图：bit i 对应下表的第 i 个可重载运算符。
// 类层次里没有任何自定义运算符的类（绝大多数，包括装箱类 Box(Integer)）
// 位图为 0，二元/比较运算可直接跳过逐次 loadAttr 查找。
struct OpUidTable {
    uint32_t direct[13];
    uint32_t rev[13];
};
static const OpUidTable& opUidTable() {
    static const OpUidTable t = [] {
        OpUidTable x{};
        static const int ops[13] = {
            OP_BINARY_ADD, OP_BINARY_SUB, OP_BINARY_MUL, OP_BINARY_DIV,
            OP_BINARY_MOD, OP_BINARY_POW, OP_BINARY_FLOORDIV,
            OP_COMPARE_EQ, OP_COMPARE_NE, OP_COMPARE_LT, OP_COMPARE_LE,
            OP_COMPARE_GT, OP_COMPARE_GE,
        };
        for (int i = 0; i < 13; i++) {
            const char* n = overloadingMethod(ops[i]);
            x.direct[i] = internUid(n);
            std::string rn = std::string("__r") + (n + 2);
            x.rev[i] = internUid(rn);
        }
        return x;
    }();
    return t;
}

static uint32_t valueFieldUid() {
    static const uint32_t u = internUid("value");
    return u;
}

static uint32_t opBitForFieldUid(uint32_t uid) {
    const OpUidTable& t = opUidTable();
    for (int i = 0; i < 13; i++)
        if (uid == t.direct[i] || uid == t.rev[i]) return 1u << i;
    return 0;
}

// 指令 -> 位图下标；不可重载返回 -1
static inline int overloadOpIndex(int op) {
    switch (op) {
        case OP_BINARY_ADD: return 0;
        case OP_BINARY_SUB: return 1;
        case OP_BINARY_MUL: return 2;
        case OP_BINARY_DIV: return 3;
        case OP_BINARY_MOD: return 4;
        case OP_BINARY_POW: return 5;
        case OP_BINARY_FLOORDIV: return 6;
        case OP_COMPARE_EQ: return 7;
        case OP_COMPARE_NE: return 8;
        case OP_COMPARE_LT: return 9;
        case OP_COMPARE_LE: return 10;
        case OP_COMPARE_GT: return 11;
        case OP_COMPARE_GE: return 12;
        default: return -1;
    }
}

static uint32_t classOpsMask(ClassObj* c) {
    if (!c) return 0;
    uint32_t m = c->opsMask.load(std::memory_order_relaxed);
    if (m != 0xFFFFFFFFu) return m;
    m = 0;
    const OpUidTable& t = opUidTable();
    auto scan = [&](const std::unordered_map<uint32_t, Value>& mp) {
        for (auto& [k, x] : mp) {
            for (int i = 0; i < 13; i++)
                if (k == t.direct[i] || k == t.rev[i]) { m |= (1u << i); break; }
        }
    };
    scan(c->methods);
    scan(c->attrs);
    for (auto* b : c->bases) m |= classOpsMask(b);
    c->opsMask.store(m, std::memory_order_relaxed);
    return m;
}

static inline uint32_t fastClassOpsMask(ClassObj* c) {
    if (!c) return 0;
    uint32_t m = c->opsMask.load(std::memory_order_relaxed);
    return m != 0xFFFFFFFFu ? m : classOpsMask(c);
}

bool ClassObj::resolveBoxCtor() const {
    if (ctorInitState == 0) {
        static const uint32_t kInitUid = LAX_UID("__init__");
        Value fn;
        bool found = findClassMethodUid(const_cast<ClassObj*>(this), kInitUid, fn);
        bool box = found && fn.isObj() && fn.u.obj->type == ObjType::Func &&
                   fn.as<FuncObj>()->boxInit;
        ctorInit = found ? fn : Value();
        ctorInitState = box ? 2 : 1;
        return box;
    }
    return ctorInitState == 2;
}

// 装箱值拆箱（若为箱类实例或其子类实例）；返回指向 value 槽的指针。
static bool unboxValue(const Value& v, const Value*& out) {
    if (v.isObj() && v.u.obj->type == ObjType::Instance) {
        auto* inst = static_cast<InstanceObj*>(v.u.obj);
        // 沿继承链查找（结果缓存在 ClassObj::boxedScalarType）：
        // class Box(Integer) 的祖先是内建 Integer，也应参与拆箱运算
        int bt = inst->cls ? inst->cls->boxScalar.load(std::memory_order_relaxed) : -1;
        if (bt == -2) bt = inst->cls->boxedScalarType();
        if (bt >= 0) {
            const int32_t slot = inst->shape->valueSlot;
            if (slot >= 0 && (size_t)slot < inst->slots.size()) {
                const Value& sv = inst->slots[(size_t)slot];
                // 自引用不可拆箱：否则 binaryOpValues 递归会无限循环
                if (sv.isObj() && sv.u.obj == v.u.obj) return false;
                out = &sv;
                return true;
            }
        }
    }
    return false;
}

bool binaryOpValues(int op, const Value& a0, const Value& b0, Value& out, VM& vm) {
        // 运算符重载优先：a.__op__(b)
    // 必须先于自动拆箱，否则继承内建标量类的子类（class Box(Integer)）自定义的
    // __add__ 等会被拆箱静默绕过。普通装箱类没有自定义 dunder：位图为 0 时
    // 直接跳过查找（仍检查实例槽是否存在同名 dunder，保持原语义），
    // 自然落到下方的拆箱路径，行为不变。
    const int opIdx = overloadOpIndex(op);
    if (opIdx >= 0) {
        const OpUidTable& ot = opUidTable();
        const uint32_t bit = 1u << opIdx;
        if (a0.isObj() && a0.u.obj->type == ObjType::Instance) {
            auto* inst = a0.as<InstanceObj>();
            if (((fastClassOpsMask(inst->cls) | inst->shape->opsMask) & bit)) {
                Value m;
                if (loadAttr(vm, a0, uidName(ot.direct[opIdx]), m, nullptr, ot.direct[opIdx])) {
                    CallArgs ca;
                    ca.pos.push_back(b0);
                    out = vm.callValue(m, ca);
                    return true;
                }
            }
        }
        // 反向：b.__rop__(a)
        if (b0.isObj() && b0.u.obj->type == ObjType::Instance) {
            auto* inst = b0.as<InstanceObj>();
            if (((fastClassOpsMask(inst->cls) | inst->shape->opsMask) & bit)) {
                Value m;
                if (loadAttr(vm, b0, uidName(ot.rev[opIdx]), m, nullptr, ot.rev[opIdx])) {
                    CallArgs ca;
                    ca.pos.push_back(a0);
                    out = vm.callValue(m, ca);
                    return true;
                }
            }
        }
    }
    // 自动拆箱（装箱类型参与运算）——放在自定义运算符之后。
    // 迭代拆箱替代递归重入：Box(i)+1 等拆出裸标量后直接落到本函数后段的
    // 数值分派，不再走第二遍 dunder 位图与 unbox 判断。
    const Value* pa = &a0;
    const Value* pb = &b0;
    for (int depth = 0; depth < 8; depth++) {
        const Value* ua = nullptr;
        const Value* ub = nullptr;
        const bool aBox = unboxValue(*pa, ua), bBox = unboxValue(*pb, ub);
        if (!aBox && !bBox) break;
        pa = aBox ? ua : pa;
        pb = bBox ? ub : pb;
        // 拆出的是实例（可能在 value 里另存了自定义对象）：交回完整入口检查 dunder
        if ((pa->isObj() && pa->u.obj->type == ObjType::Instance) ||
            (pb->isObj() && pb->u.obj->type == ObjType::Instance))
            return binaryOpValues(op, *pa, *pb, out, vm);
    }
    const Value& a = *pa;
    const Value& b = *pb;
    // 字符串拼接/重复
    if (op == OP_BINARY_ADD) {
        if (a.isObj() && a.u.obj->type == ObjType::Str &&
            b.isObj() && b.u.obj->type == ObjType::Str) {
            out = Value(makeStr(a.as<StrObj>()->s + b.as<StrObj>()->s));
            return true;
        }
        if (a.isObj() && a.u.obj->type == ObjType::List &&
            b.isObj() && b.u.obj->type == ObjType::List) {
            auto* r = new ListObj();
            r->items = a.as<ListObj>()->items;
            for (auto& x : b.as<ListObj>()->items) r->items.push_back(x);
            out = Value(r);
            return true;
        }
        if (a.isObj() && a.u.obj->type == ObjType::Tuple &&
            b.isObj() && b.u.obj->type == ObjType::Tuple) {
            auto* r = new TupleObj();
            r->items = a.as<TupleObj>()->items;
            for (auto& x : b.as<TupleObj>()->items) r->items.push_back(x);
            out = Value(r);
            return true;
        }
        if (a.isObj() && a.u.obj->type == ObjType::ByteArray &&
            b.isObj() && b.u.obj->type == ObjType::ByteArray) {
            auto* r = new ByteArrayObj();
            r->d = a.as<ByteArrayObj>()->d;
            auto& bd = b.as<ByteArrayObj>()->d;
            r->d.insert(r->d.end(), bd.begin(), bd.end());
            out = Value(r);
            return true;
        }
    }
    if (op == OP_BINARY_MUL) {
        // str * int / list * int
        if (a.isObj() && a.u.obj->type == ObjType::Str && b.isInt()) {
            int64_t n = b.u.i;
            if (n < 0) n = 0;
            std::string r;
            for (int64_t i = 0; i < n; i++) r += a.as<StrObj>()->s;
            out = Value(makeStr(r));
            return true;
        }
        if (b.isObj() && b.u.obj->type == ObjType::Str && a.isInt()) {
            int64_t n = a.u.i;
            if (n < 0) n = 0;
            std::string r;
            for (int64_t i = 0; i < n; i++) r += b.as<StrObj>()->s;
            out = Value(makeStr(r));
            return true;
        }
        if (a.isObj() && a.u.obj->type == ObjType::List && b.isInt()) {
            int64_t n = b.u.i;
            if (n < 0) n = 0;
            auto* r = new ListObj();
            for (int64_t i = 0; i < n; i++)
                for (auto& x : a.as<ListObj>()->items) r->items.push_back(x);
            out = Value(r);
            return true;
        }
        if (a.isObj() && a.u.obj->type == ObjType::Tuple && b.isInt()) {
            int64_t n = b.u.i;
            if (n < 0) n = 0;
            auto* r = new TupleObj();
            for (int64_t i = 0; i < n; i++)
                for (auto& x : a.as<TupleObj>()->items) r->items.push_back(x);
            out = Value(r);
            return true;
        }
        if (a.isObj() && a.u.obj->type == ObjType::ByteArray && b.isInt()) {
            int64_t n = b.u.i;
            if (n < 0) n = 0;
            auto* r = new ByteArrayObj();
            auto& d = a.as<ByteArrayObj>()->d;
            r->d.reserve(d.size() * (size_t)n);
            for (int64_t i = 0; i < n; i++) r->d.insert(r->d.end(), d.begin(), d.end());
            out = Value(r);
            return true;
        }
    }
    // 集合运算
    if ((a.isObj() && a.u.obj->type == ObjType::Set) ||
        (b.isObj() && b.u.obj->type == ObjType::Set)) {
        auto asSet = [&](const Value& v, std::vector<Value>& outv) {
            if (v.isObj() && v.u.obj->type == ObjType::Set)
                for (auto& x : v.as<SetObj>()->items) outv.push_back(x);
            else {
                Value it = makeIterator(vm, v);
                Value item;
                bool has = false;
                while (iterNext(vm, it, item, has)) outv.push_back(item);
            }
        };
        if (op == OP_BINARY_ADD || op == OP_BINARY_BOR) {
            auto* r = new SetObj();
            std::vector<Value> xs;
            asSet(a, xs);
            for (auto& x : xs) r->add(x);
            asSet(b, xs);
            for (auto& x : xs) r->add(x);
            out = Value(r);
            return true;
        }
        if (op == OP_BINARY_MUL || op == OP_BINARY_BAND) {
            // 交集
            auto* r = new SetObj();
            if (a.isObj() && a.u.obj->type == ObjType::Set &&
                b.isObj() && b.u.obj->type == ObjType::Set)
                for (auto& x : a.as<SetObj>()->items)
                    if (b.as<SetObj>()->contains(x)) r->add(x);
            out = Value(r);
            return true;
        }
        if (op == OP_BINARY_SUB) {
            auto* r = new SetObj();
            if (a.isObj() && a.u.obj->type == ObjType::Set) {
                for (auto& x : a.as<SetObj>()->items) {
                    bool inB = false;
                    if (b.isObj() && b.u.obj->type == ObjType::Set)
                        inB = b.as<SetObj>()->contains(x);
                    if (!inB) r->add(x);
                }
            }
            out = Value(r);
            return true;
        }
    }
    // 字典合并 |
    if (op == OP_BINARY_BOR && a.isObj() && a.u.obj->type == ObjType::Dict &&
        b.isObj() && b.u.obj->type == ObjType::Dict) {
        auto* r = new DictObj();
        for (auto& e : a.as<DictObj>()->entries) r->set(e.first, e.second);
        for (auto& e : b.as<DictObj>()->entries) r->set(e.first, e.second);
        out = Value(r);
        return true;
    }
    return numericOp(op, a, b, out, vm);
}

// 整数环绕（wrap）语义：C++ 的有符号溢出是 UB，-O2 下编译器可以据此做
// 任意优化（例如把溢出分支当成不可达）。x-lang 的整数是固定 64 位补码，
// 这里统一用无符号位模式算再转回，行为确定且与 JIT 生成的机器码一致。
static inline int64_t wrapAdd(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
static inline int64_t wrapSub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
static inline int64_t wrapMul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }
static inline int64_t wrapNeg(int64_t a)           { return (int64_t)(0u - (uint64_t)a); }
static inline int64_t wrapShl(int64_t a, int64_t n) { return (int64_t)((uint64_t)a << (unsigned)n); }
static constexpr int64_t kIntMin = (int64_t)(-9223372036854775807LL - 1);

static bool numericOp(int op, const Value& a, const Value& b, Value& out, VM& vm) {
    bool bothInt = a.isInt() && b.isInt();
    if (a.isNum() && b.isNum()) {
        double x = a.isInt() ? (double)a.u.i : a.u.d;
        double y = b.isInt() ? (double)b.u.i : b.u.d;
        switch (op) {
            case OP_BINARY_ADD:
                if (bothInt) { out = Value(wrapAdd(a.u.i, b.u.i)); return true; }
                out = Value(x + y); return true;
            case OP_BINARY_SUB:
                if (bothInt) { out = Value(wrapSub(a.u.i, b.u.i)); return true; }
                out = Value(x - y); return true;
            case OP_BINARY_MUL:
                if (bothInt) { out = Value(wrapMul(a.u.i, b.u.i)); return true; }
                out = Value(x * y); return true;
            case OP_BINARY_DIV:
                if (y == 0) vm.runtimeError("ZeroDivisionError: 除零错误");
                out = Value(x / y); return true;
            case OP_BINARY_FLOORDIV:
                if (y == 0) vm.runtimeError("ZeroDivisionError: 除零错误");
                if (bothInt) {
                    // INT64_MIN / -1 在 C++ 是有符号溢出（UB），x86 上直接 SIGFPE。
                    // 结果的数学值 2^63 超出 int64 表示范围，按 Python 的做法报溢出。
                    if (b.u.i == -1) {
                        if (a.u.i == kIntMin)
                            vm.runtimeError("OverflowError: 整数除法结果超出 int64 范围");
                        out = Value(wrapNeg(a.u.i));
                        return true;
                    }
                    int64_t q = a.u.i / b.u.i;
                    if ((a.u.i % b.u.i != 0) && ((a.u.i < 0) != (b.u.i < 0))) q--;
                    out = Value(q);
                    return true;
                }
                out = Value(floor(x / y)); return true;
            case OP_BINARY_MOD:
                if (y == 0) vm.runtimeError("ZeroDivisionError: 除零错误");
                if (bothInt) {
                    // a % -1 恒为 0，且必须绕开 INT64_MIN % -1（同为 UB/SIGFPE）
                    if (b.u.i == -1) { out = Value((int64_t)0); return true; }
                    int64_t r = a.u.i % b.u.i;
                    if (r != 0 && ((r < 0) != (b.u.i < 0))) r += b.u.i;
                    out = Value(r);
                    return true;
                }
                { double r = laxFmod(x, y);
                  if (r != 0 && ((r < 0) != (y < 0))) r += y;
                  out = Value(r); return true; }
            case OP_BINARY_POW:
                if (bothInt && b.u.i >= 0 && b.u.i < 62) {
                    // 用 __builtin_mul_overflow 检测溢出（32 位平台无 __int128），
                    // 越界退化为浮点，与常量折叠保持一致。
                    int64_t r = 1, base = a.u.i, k = b.u.i;
                    bool overflow = false;
                    while (k) {
                        if (k & 1) { if (__builtin_mul_overflow(r, base, &r)) { overflow = true; break; } }
                        k >>= 1;
                        if (k) { if (__builtin_mul_overflow(base, base, &base)) { overflow = true; break; } }
                    }
                    if (!overflow) { out = Value(r); return true; }
                }
                // 负数底数 + 非整数指数在实数域无定义，C 的 pow 会静默返回
                // NaN。Python 在这里返回复数；本语言没有复数类型，明确报错
                // 好过让 NaN 一路传播到结果里。
                if (x < 0 && y != std::floor(y))
                    vm.runtimeError("ValueError: 负数的非整数次幂为复数，当前不支持复数类型");
                out = Value(std::pow(x, y)); return true;
            case OP_BINARY_LSHIFT:
                if (!bothInt) vm.runtimeError("TypeError: 位移运算需要整数");
                if (b.u.i < 0 || b.u.i >= 63) vm.runtimeError("ValueError: 无效的位移量");
                out = Value(wrapShl(a.u.i, b.u.i)); return true;
            case OP_BINARY_RSHIFT:
                if (!bothInt) vm.runtimeError("TypeError: 位移运算需要整数");
                if (b.u.i < 0 || b.u.i >= 63) vm.runtimeError("ValueError: 无效的位移量");
                out = Value(a.u.i >> b.u.i); return true;
            case OP_BINARY_BAND:
                if (!bothInt) vm.runtimeError("TypeError: 位运算需要整数");
                out = Value(a.u.i & b.u.i); return true;
            case OP_BINARY_BOR:
                if (!bothInt) vm.runtimeError("TypeError: 位运算需要整数");
                out = Value(a.u.i | b.u.i); return true;
            case OP_BINARY_BXOR:
                if (!bothInt) vm.runtimeError("TypeError: 位运算需要整数");
                out = Value(a.u.i ^ b.u.i); return true;
        }
    }
    vm.runtimeError(strfmt("TypeError: 不支持的二元运算: ", typeNameOf(a), " 和 ", typeNameOf(b)));
}

// ---------------------------------------------------------------- 比较
bool compareOpValues(int op, const Value& a0, const Value& b0, Value& out, VM& vm) {
    // 比较运算符重载优先：a.__eq__(b) 等，必须先于自动拆箱（理由同 binaryOpValues）。
    const int opIdx = overloadOpIndex(op);
    if (opIdx >= 0) {
        const OpUidTable& ot = opUidTable();
        const uint32_t bit = 1u << opIdx;
        if (a0.isObj() && a0.u.obj->type == ObjType::Instance) {
            auto* inst = a0.as<InstanceObj>();
            if (((fastClassOpsMask(inst->cls) | inst->shape->opsMask) & bit)) {
                Value m;
                if (loadAttr(vm, a0, uidName(ot.direct[opIdx]), m, nullptr, ot.direct[opIdx])) {
                    CallArgs ca;
                    ca.pos.push_back(b0);
                    out = vm.callValue(m, ca);
                    return true;
                }
            }
        }
        if (b0.isObj() && b0.u.obj->type == ObjType::Instance &&
            (op == OP_COMPARE_EQ || op == OP_COMPARE_NE)) {
            auto* inst = b0.as<InstanceObj>();
            if (((fastClassOpsMask(inst->cls) | inst->shape->opsMask) & bit)) {
                Value m;
                if (loadAttr(vm, b0, uidName(ot.rev[opIdx]), m, nullptr, ot.rev[opIdx])) {
                    CallArgs ca;
                    ca.pos.push_back(a0);
                    out = vm.callValue(m, ca);
                    return true;
                }
            }
        }
    }
    // 自动拆箱（迭代展开，裸标量直接落到下方 switch）
    const Value* pa = &a0;
    const Value* pb = &b0;
    for (int depth = 0; depth < 8; depth++) {
        const Value* ua = nullptr;
        const Value* ub = nullptr;
        const bool aBox = unboxValue(*pa, ua), bBox = unboxValue(*pb, ub);
        if (!aBox && !bBox) break;
        pa = aBox ? ua : pa;
        pb = bBox ? ub : pb;
        if ((pa->isObj() && pa->u.obj->type == ObjType::Instance) ||
            (pb->isObj() && pb->u.obj->type == ObjType::Instance))
            return compareOpValues(op, *pa, *pb, out, vm);
    }
    const Value& a = *pa;
    const Value& b = *pb;
    switch (op) {
        case OP_COMPARE_EQ: out = Value(equalValue(a, b)); return true;
        case OP_COMPARE_NE: out = Value(!equalValue(a, b)); return true;
        case OP_COMPARE_IS: out = Value(&a == &b || (a.tag == b.tag &&
            (a.tag != TAG_OBJ || a.u.obj == b.u.obj) &&
            (a.tag == TAG_NONE || a.tag == TAG_BOOL || a.tag == TAG_INT || a.tag == TAG_FLOAT
             ? true : a.u.obj == b.u.obj))); return true;
        case OP_COMPARE_IS_NOT: {
            bool same = (a.tag == TAG_NONE && b.tag == TAG_NONE) ||
                        (a.isBool() && b.isBool() && a.u.b == b.u.b) ||
                        (a.isInt() && b.isInt() && a.u.i == b.u.i) ||
                        (a.isFloat() && b.isFloat() && a.u.d == b.u.d) ||
                        (a.isObj() && b.isObj() && a.u.obj == b.u.obj);
            out = Value(!same);
            return true;
        }
        case OP_COMPARE_IN:
        case OP_COMPARE_NOT_IN: {
            bool found = false;
            if (b.isObj() && b.u.obj->type == ObjType::List) {
                for (auto& x : b.as<ListObj>()->items)
                    if (equalValue(x, a)) { found = true; break; }
            } else if (b.isObj() && b.u.obj->type == ObjType::Tuple) {
                for (auto& x : b.as<TupleObj>()->items)
                    if (equalValue(x, a)) { found = true; break; }
            } else if (b.isObj() && b.u.obj->type == ObjType::Dict) {
                Value tmp;
                found = b.as<DictObj>()->get(a, tmp);
            } else if (b.isObj() && b.u.obj->type == ObjType::Set) {
                found = b.as<SetObj>()->contains(a);
            } else if (b.isObj() && b.u.obj->type == ObjType::ByteArray) {
                auto& d = b.as<ByteArrayObj>()->d;
                if (a.isInt())
                    found = std::find(d.begin(), d.end(), (uint8_t)a.u.i) != d.end();
                else if (a.isObj() && a.u.obj->type == ObjType::ByteArray) {
                    auto& sub = a.as<ByteArrayObj>()->d;
                    found = std::search(d.begin(), d.end(), sub.begin(), sub.end()) != d.end();
                }
            } else if (b.isObj() && b.u.obj->type == ObjType::Str &&
                       a.isObj() && a.u.obj->type == ObjType::Str) {
                found = b.as<StrObj>()->s.find(a.as<StrObj>()->s) != std::string::npos;
            } else if (b.isObj() && b.u.obj->type == ObjType::Range) {
                auto* r = b.as<RangeObj>();
                if (a.isInt()) {
                    int64_t v = a.u.i;
                    if (r->step > 0) found = v >= r->start && v < r->stop;
                    else found = v <= r->start && v > r->stop;
                }
            } else {
                // 通用迭代查找
                Value it = makeIterator(vm, b);
                Value item;
                bool has = false;
                while (iterNext(vm, it, item, has)) {
                    if (equalValue(item, a)) { found = true; break; }
                }
            }
            out = Value(op == OP_COMPARE_IN ? found : !found);
            return true;
        }
        // 大小比较
        case OP_COMPARE_LT: case OP_COMPARE_LE:
        case OP_COMPARE_GT: case OP_COMPARE_GE: {
            if (a.isNum() && b.isNum()) {
                double x = a.isInt() ? (double)a.u.i : a.u.d;
                double y = b.isInt() ? (double)b.u.i : b.u.d;
                switch (op) {
                    case OP_COMPARE_LT: out = Value(x < y); break;
                    case OP_COMPARE_LE: out = Value(x <= y); break;
                    case OP_COMPARE_GT: out = Value(x > y); break;
                    default: out = Value(x >= y); break;
                }
                return true;
            }
            if (a.isObj() && b.isObj() && a.u.obj->type == ObjType::Str &&
                b.u.obj->type == ObjType::Str) {
                int c = a.as<StrObj>()->s.compare(b.as<StrObj>()->s);
                switch (op) {
                    case OP_COMPARE_LT: out = Value(c < 0); break;
                    case OP_COMPARE_LE: out = Value(c <= 0); break;
                    case OP_COMPARE_GT: out = Value(c > 0); break;
                    default: out = Value(c >= 0); break;
                }
                return true;
            }
            if (a.isObj() && b.isObj() && a.u.obj->type == ObjType::List &&
                b.u.obj->type == ObjType::List) {
                auto& x = a.as<ListObj>()->items;
                auto& y = b.as<ListObj>()->items;
                size_t n = std::min(x.size(), y.size());
                int c = 0;
                for (size_t i = 0; i < n && c == 0; i++) c = compareValues(x[i], y[i]);
                if (c == 0) c = x.size() < y.size() ? -1 : (x.size() > y.size() ? 1 : 0);
                switch (op) {
                    case OP_COMPARE_LT: out = Value(c < 0); break;
                    case OP_COMPARE_LE: out = Value(c <= 0); break;
                    case OP_COMPARE_GT: out = Value(c > 0); break;
                    default: out = Value(c >= 0); break;
                }
                return true;
            }
            vm.runtimeError(strfmt("不支持比较: ", typeNameOf(a), " 和 ", typeNameOf(b)));
        }
    }
    vm.runtimeError("TypeError: 无效的比较操作");
}

// ---------------------------------------------------------------- 迭代
Value makeIterator(VM& vm, const Value& v) {
    if (v.isObj()) {
        Obj* o = v.u.obj;
        switch (o->type) {
            case ObjType::Iterator: return v;
            case ObjType::List: {
                auto* it = new IteratorObj(IteratorObj::ListIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::Tuple: {
                auto* it = new IteratorObj(IteratorObj::ListIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::ByteArray: {
                auto* it = new IteratorObj(IteratorObj::ListIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::Str: {
                auto* it = new IteratorObj(IteratorObj::StrIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::Dict: {
                auto* it = new IteratorObj(IteratorObj::DictIt);
                it->src = v;
                it->snapSize = v.as<DictObj>()->entries.size();
                return Value(it);
            }
            case ObjType::Set: {
                auto* it = new IteratorObj(IteratorObj::SetIt);
                it->src = v;
                it->snapSize = v.as<SetObj>()->items.size();
                return Value(it);
            }
            case ObjType::Range: {
                auto* it = new IteratorObj(IteratorObj::RangeIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::Generator: {
                auto* it = new IteratorObj(IteratorObj::GenIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::Channel: {
                auto* it = new IteratorObj(IteratorObj::ChanIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::File: {
                auto* it = new IteratorObj(IteratorObj::ListIt);
                it->src = v;
                return Value(it);
            }
            case ObjType::Instance: {
                // __iter__：类方法链优先，其次实例上的 native 方法（collections.deque 等）
                auto* inst = v.as<InstanceObj>();
                Value fn;
                if (inst->cls) {
                    std::function<Value(ClassObj*)> find = [&](ClassObj* c) -> Value {
                        auto it2 = c->methods.find(LAX_UID("__iter__"));
                        if (it2 != c->methods.end()) {
                            BoundMethodObj* bm = new BoundMethodObj();
                            bm->self = v;
                            bm->func = it2->second;
                            return Value(bm);
                        }
                        for (auto* b : c->bases) {
                            Value r = find(b);
                            if (!r.isNone()) return r;
                        }
                        return Value();
                    };
                    fn = find(inst->cls);
                }
                if (fn.isNone()) {
                    if (Value* fv = inst->attr(LAX_UID("__iter__"))) fn = *fv;

                }
                if (!fn.isNone()) {
                    CallArgs ca;
                    Value r = vm.callValue(fn, ca);
                    if (r.isObj() && r.u.obj == v.u.obj)
                        vm.runtimeError(strfmt("TypeError: ", typeNameOf(v), " 的 __iter__ 返回了自身"));
                    return makeIterator(vm, r);
                }
                // fallback：报错
                vm.runtimeError(strfmt("类型 '", typeNameOf(v), "' 不可迭代"));
            }
            default:
                vm.runtimeError(strfmt("类型 '", typeNameOf(v), "' 不可迭代"));
        }
    }
    vm.runtimeError(strfmt("类型 '", typeNameOf(v), "' 不可迭代"));
}

bool iterNext(VM& vm, const Value& iter, Value& out, bool& hasValue) {
    hasValue = false;
    if (!iter.isObj()) return false;
    // 非迭代器对象：先包装（list/str/dict/...）
    if (iter.u.obj->type != ObjType::Iterator) {
        Value it = makeIterator(vm, iter);
        return iterNext(vm, it, out, hasValue);
    }
    auto* it = iter.as<IteratorObj>();
    // 包装型迭代器：src 若为原始可迭代对象 → 转换为迭代器（保持推进状态）
    if ((it->kind == IteratorObj::MapIt || it->kind == IteratorObj::FilterIt ||
         it->kind == IteratorObj::ZipIt || it->kind == IteratorObj::EnumIt ||
         it->kind == IteratorObj::ReversedIt) &&
        it->src.isObj() && it->src.u.obj->type != ObjType::Iterator &&
        it->src.u.obj->type != ObjType::Generator) {
        it->src = makeIterator(vm, it->src);
    }
    if (it->kind == IteratorObj::ZipIt && it->zipOther.isObj() &&
        it->zipOther.u.obj->type != ObjType::Iterator &&
        it->zipOther.u.obj->type != ObjType::Generator) {
        it->zipOther = makeIterator(vm, it->zipOther);
    }
    switch (it->kind) {
        case IteratorObj::ListIt: {
            Value src = it->src;
            if (src.isObj() && src.u.obj->type == ObjType::List) {
                auto& items = src.as<ListObj>()->items;
                if (it->index >= items.size()) return false;
                out = items[it->index++];
                hasValue = true;
                return true;
            }
            if (src.isObj() && src.u.obj->type == ObjType::Tuple) {
                auto& items = src.as<TupleObj>()->items;
                if (it->index >= items.size()) return false;
                out = items[it->index++];
                hasValue = true;
                return true;
            }
            if (src.isObj() && src.u.obj->type == ObjType::ByteArray) {
                auto& d = src.as<ByteArrayObj>()->d;
                if (it->index >= d.size()) return false;
                out = Value((int64_t)d[it->index++]);
                hasValue = true;
                return true;
            }
            if (src.isObj() && src.u.obj->type == ObjType::File) {
                auto* f = src.as<FileObj>();
                if (f->closed || !f->fp) return false;
                long base = ftell(f->fp);
                std::string line;
                int c;
                while ((c = fgetc(f->fp)) != EOF) {
                    line += (char)c;
                    if (c == '\n') break;
                }
                if (line.empty() && c == EOF) return false;
                checkTextUtf8(vm, f, line, base >= 0 ? base : 0);
                out = Value(makeStr(line));
                hasValue = true;
                return true;
            }
            return false;
        }
        case IteratorObj::StrIt: {
            auto& s = it->src.as<StrObj>()->s;
            if (it->index >= s.size()) return false;
            size_t next = utf8Next(s, it->index);
            out = Value(makeStr(s.substr(it->index, next - it->index)));
            it->index = next;
            hasValue = true;
            return true;
        }
        case IteratorObj::DictIt: {
            auto* d = it->src.as<DictObj>();
            auto& es = d->entries;
            if (es.size() != it->snapSize)
                throw RuntimeError("RuntimeError: 迭代期间字典大小发生变化");
            if (it->index >= es.size()) return false;
            out = es[it->index++].first;
            hasValue = true;
            return true;
        }
        case IteratorObj::SetIt: {
            auto& items = it->src.as<SetObj>()->items;
            if (items.size() != it->snapSize)
                throw RuntimeError("RuntimeError: 迭代期间集合大小发生变化");
            if (it->index >= items.size()) return false;
            out = items[it->index++];
            hasValue = true;
            return true;
        }
        case IteratorObj::RangeIt: {
            auto* r = it->src.as<RangeObj>();
            int64_t cur = r->start + (int64_t)it->index * r->step;
            if (r->step > 0 && cur >= r->stop) return false;
            if (r->step < 0 && cur <= r->stop) return false;
            it->index++;
            out = Value(cur);
            hasValue = true;
            return true;
        }
        case IteratorObj::GenIt: {
            auto* g = it->src.as<GeneratorObj>();
            try {
                out = vm.generatorNext(g);
                hasValue = true;
                return true;
            } catch (StopIterationSignal&) {
                return false;   // 正常耗尽；其它运行时错误照常上抛
            }
        }
        case IteratorObj::MapIt: {
            // src 是源迭代器，mapFunc 是函数
            Value item;
            bool has = false;
            if (!iterNext(vm, it->src, item, has)) return false;
            CallArgs ca;
            ca.pos.push_back(item);
            out = vm.callValue(it->mapFunc, ca);
            hasValue = true;
            return true;
        }
        case IteratorObj::FilterIt: {
            while (true) {
                Value item;
                bool has = false;
                if (!iterNext(vm, it->src, item, has)) return false;
                CallArgs ca;
                ca.pos.push_back(item);
                Value keep = vm.callValue(it->mapFunc, ca);
                if (truthy(keep)) {
                    out = item;
                    hasValue = true;
                    return true;
                }
            }
        }
        case IteratorObj::ZipIt: {
            Value a, b;
            bool ha = false, hb = false;
            if (!iterNext(vm, it->src, a, ha)) return false;
            if (!iterNext(vm, it->zipOther, b, hb)) return false;
            auto* t = new TupleObj();
            t->items.push_back(a);
            t->items.push_back(b);
            out = Value(t);
            hasValue = true;
            return true;
        }
        case IteratorObj::EnumIt: {
            Value item;
            bool has = false;
            if (!iterNext(vm, it->src, item, has)) return false;
            auto* t = new TupleObj();
            t->items.push_back(Value(it->enumStart + (int64_t)it->index));
            t->items.push_back(item);
            it->index++;
            out = Value(t);
            hasValue = true;
            return true;
        }
        case IteratorObj::ReversedIt: {
            // 简化：预取到列表（首次调用时物化）
            if (it->index == 0) {
                auto* buf = new ListObj();
                Value item;
                bool has = false;
                while (iterNext(vm, it->src, item, has)) buf->items.push_back(item);
                std::reverse(buf->items.begin(), buf->items.end());
                it->src = Value(buf);
                it->kind = IteratorObj::ListIt;
                return iterNext(vm, iter, out, hasValue);
            }
            return false;
        }
        case IteratorObj::CustomIt: {
            // __next__ 方法
            auto* inst = it->src.as<InstanceObj>();
            if (inst && inst->cls) {
                std::function<bool(ClassObj*)> find = [&](ClassObj* c) -> bool {
                    auto nit = c->methods.find(LAX_UID("__next__"));
                    if (nit != c->methods.end()) {
                        BoundMethodObj* bm = new BoundMethodObj();
                        bm->self = it->src;
                        bm->func = nit->second;
                        Value bmv(bm);
                        CallArgs ca;
                        out = vm.callValue(bmv, ca);
                        hasValue = true;
                        return true;
                    }
                    for (auto* b : c->bases) if (find(b)) return true;
                    return false;
                };
                if (inst->cls && find(inst->cls)) return true;
            }
            return false;
        }
        case IteratorObj::ChanIt: {
            auto* ch = it->src.as<ChanObj>();
            if (!ch->recv(vm, out)) return false;   // 已关闭且空 → 迭代结束
            hasValue = true;
            return true;
        }
    }
    return false;
}


// ==================== 结构化并发任务 ====================
Value TaskObj::join() {
    // 真正回收线程：只等 cv 不 join 会让线程句柄与栈滞留（TSAN thread leak），
    // 任务数量大时直接把地址空间耗光。
    struct ThreadJoiner {
        std::thread& t;
        ~ThreadJoiner() { if (t.joinable()) t.join(); }
    } joiner{thread};
    {
        std::unique_lock<std::mutex> lk(state->mu);
        state->cv.wait(lk, [&] { return state->done.load(std::memory_order_acquire); });
        if (!state->error.empty()) {
            std::string err = state->error;   // 拷出，避免持锁抛异常
            Value exc = state->exc;
            lk.unlock();
            // 任务内的 x-lang 异常按原类型重抛，调用方可用同样的 except 捕获
            if (exc.isObj()) throw RaisedException(std::move(exc));
            throw RuntimeError("goroutine 错误: " + err);
        }
        Value out = state->result;   // 拷贝（incref）
        return out;
    }
}

// ==================== 通道（Go 风格 chan）====================
// 进程级「通道代数」计数器：任何通道的状态变化（发/收/关闭）都自增它并
// 唤醒所有等待者。select 之前是 sleep(1ms) 轮询——对端在另一个 goroutine
// 里、数据几十毫秒后才来时，既白烧 CPU 又有最高 1ms 的响应延迟。
// select 在**尝试各 case 之前**先读一次代数，全失败后等「代数变化」，
// 因此不存在变化发生在"尝试之后、等待之前"的丢失唤醒。
static std::mutex g_chanMu;
static std::condition_variable g_chanCv;
static uint64_t g_chanSeqCounter = 0;

void chanBumpSeq() {
    {
        std::lock_guard<std::mutex> lk(g_chanMu);
        g_chanSeqCounter++;
    }
    g_chanCv.notify_all();
}
uint64_t chanSeq() {
    std::lock_guard<std::mutex> lk(g_chanMu);
    return g_chanSeqCounter;
}
// 等待代数变化。带 200ms 兜底超时：正常路径由 chanBumpSeq 唤醒，
// 超时只用于"某条通道操作路径漏了 bump"的极端情况——此时退回轮询语义，
// 正确性不受影响，只是变慢。
void chanWaitChange(uint64_t snap) {
    std::unique_lock<std::mutex> lk(g_chanMu);
    g_chanCv.wait_for(lk, std::chrono::milliseconds(200),
                      [&] { return g_chanSeqCounter != snap; });
}

void ChanObj::send(VM& vm, const Value& v) {
    std::unique_lock<std::mutex> lock(mu);
    if (closed) throw RuntimeError("send on closed channel");
    const size_t cap = inflightCap(capacity);
    cv.wait(lock, [&] { return buf.size() < cap || closed; });
    if (closed) throw RuntimeError("send on closed channel");
    buf.push_back(v);
    cv.notify_all();                     // 唤醒接收者（含 select 重试）
    lock.unlock();
    chanBumpSeq();
    if (capacity == 0) {
        // 无缓冲通道：必须等对端把值取走才算送达（真正的同步交接）。
        // 允许"在途一个值"而不是"先等到接收者"—— 见 inflightCap 的注释。
        std::unique_lock<std::mutex> lk2(mu);
        cv.wait(lk2, [&] { return buf.empty() || closed; });
    }
}

bool ChanObj::recv(VM& vm, Value& out) {
    std::unique_lock<std::mutex> lock(mu);
    cv.wait(lock, [&] { return !buf.empty() || closed; });
    if (buf.empty()) return false;   // closed 且空
    out = buf.front();
    buf.pop_front();
    lock.unlock();
    cv.notify_all();                 // 唤醒阻塞中的发送方 / select
    chanBumpSeq();
    return true;
}

bool ChanObj::trySend(const Value& v) {
    {
        std::lock_guard<std::mutex> lock(mu);
        if (closed) return false;
        if (buf.size() >= inflightCap(capacity)) return false;
        buf.push_back(v);
        cv.notify_all();
    }
    chanBumpSeq();
    return true;
}

bool ChanObj::tryRecv(Value& out) {
    {
        std::lock_guard<std::mutex> lock(mu);
        if (buf.empty()) return false;
        out = buf.front();
        buf.pop_front();
        cv.notify_all();
    }
    chanBumpSeq();
    return true;
}

// ==================== 类型描述检查 ====================
static std::vector<std::string> splitTop(const std::string& s, char sep) {
    std::vector<std::string> parts;
    int depth = 0;
    std::string cur;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '<' || c == '(' || c == '[') depth++;
        else if (c == ')' || c == ']' || (c == '>' && (i == 0 || s[i - 1] != '-'))) depth--;
        if (c == sep && depth == 0) { parts.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}

static std::string trimStr(const std::string& s) {
    size_t b = s.find_first_not_of(" \t");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t");
    return s.substr(b, e - b + 1);
}

// 解析函数类型描述串："(A, B) -> R" 或 "Recv.(A) -> R"（允许最外层冗余括号）。
// 返回 false 表示不是函数类型描述。
static bool parseFuncTypeDesc(const std::string& descIn,
                              std::string& recv, std::vector<std::string>& params,
                              std::string& ret) {
    std::string desc = trimStr(descIn);
    while (desc.size() >= 2 && desc.front() == '(') {
        int depth = 0;
        size_t closePos = std::string::npos;
        for (size_t i = 0; i < desc.size(); i++) {
            char c = desc[i];
            if (c == '(' || c == '<' || c == '[') depth++;
            else if (c == ')' || c == ']' || (c == '>' && (i == 0 || desc[i - 1] != '-'))) depth--;
            if (c == ')' && depth == 0) { closePos = i; break; }
        }
        if (closePos == desc.size() - 1) desc = trimStr(desc.substr(1, desc.size() - 2));
        else break;
    }
    int depth = 0;
    size_t arrow = std::string::npos;
    for (size_t i = 0; i < desc.size(); i++) {
        char c = desc[i];
        if (c == '(' || c == '<' || c == '[') depth++;
        else if (c == ')' || c == ']' || (c == '>' && (i == 0 || desc[i - 1] != '-'))) depth--;
        if (depth == 0 && c == '-' && i + 1 < desc.size() && desc[i + 1] == '>') {
            arrow = i;
            break;
        }
    }
    if (arrow == std::string::npos) return false;
    std::string lhs = trimStr(desc.substr(0, arrow));
    ret = trimStr(desc.substr(arrow + 2));
    if (lhs.empty() || ret.empty()) return false;
    std::string paramsIn;
    if (lhs.front() == '(') {
        if (lhs.back() != ')') return false;
        paramsIn = lhs.substr(1, lhs.size() - 2);
    } else {
        size_t lp = lhs.rfind('(');
        if (lp == std::string::npos || lp == 0 || lhs.back() != ')') return false;
        if (lhs[lp - 1] != '.') return false;
        recv = trimStr(lhs.substr(0, lp - 1));
        paramsIn = lhs.substr(lp + 1, lhs.size() - lp - 2);
    }
    params.clear();
    if (!trimStr(paramsIn).empty())
        for (auto& p : splitTop(paramsIn, ',')) params.push_back(trimStr(p));
    return true;
}

// 函数类型值检查：须可调用；普通字节码函数按接收者+参数个数校验位置参数 arity
// （默认值 / *args / **kwargs / 原生函数 / 已绑定方法采用宽松策略，避免误杀）。
static bool checkFuncTypeValue(const Value& v,
                               const std::vector<std::string>& params,
                               const std::string& recv) {
    if (!v.isObj()) return false;
    ObjType ot = v.u.obj->type;
    if (ot == ObjType::NativeFunc || ot == ObjType::BoundMethod) return true;
    if (ot == ObjType::Instance) {
        auto* inst = v.as<InstanceObj>();
        Value callM;
        return inst->cls && findClassMethod(inst->cls, internUid("__call__"), callM);
    }
    if (ot != ObjType::Func) return false;
    auto* f = v.as<FuncObj>();
    if (!f->fn) return true;
    const IRFunc* fn = f->fn;
    if (fn->flags & (FF_VARARG | FF_KWONLY | FF_KWARGS)) return true;
    size_t expected = params.size() + (recv.empty() ? 0 : 1);
    size_t n = fn->n_params;
    size_t nDef = f->defaults.size();
    size_t minArgs = (n >= nDef) ? (n - nDef) : 0;
    return expected >= minArgs && expected <= n;
}

static bool typeCheckOne(VM& vm, const std::string& desc0, const Value& v);

// 实例是否满足"方法集"概念（concept 描述 "m1,m2"）
static bool satisfyConcept(VM& vm, const Value& v, const std::string& methods) {
    // 内置标量类型：其方法集由内建类型对象提供，concept 在动态语言中对标量
    // 采用宽松语义（视为满足），避免 int/float/str 因无用户方法而被误判。
    // 这样既保留对自定义类型的结构化检查，又符合动态语言的实用性。
    if (v.isInt() || v.isFloat() || v.isBool() || v.isNone() ||
        (v.isObj() && (v.u.obj->type == ObjType::Str ||
                       v.u.obj->type == ObjType::List ||
                       v.u.obj->type == ObjType::Dict ||
                       v.u.obj->type == ObjType::Set ||
                       v.u.obj->type == ObjType::Tuple ||
                       v.u.obj->type == ObjType::Range)))
        return true;
    auto names = splitTop(methods, ',');
    for (auto& m : names) {
        Value tmp;
        std::string mn = trimStr(m);
        if (mn.empty()) continue;
        if (!loadAttr(vm, v, mn, tmp)) return false;
    }
    return true;
}

// 拆出外层泛型描述 "Name<Arg1, Arg2>"；不是泛型形式返回 false。
static bool splitGenericDesc(const std::string& desc, std::string& base,
                             std::vector<std::string>& args) {
    if (desc.size() < 3 || desc.back() != '>') return false;
    int depth = 0;
    size_t open = std::string::npos;
    for (size_t i = 0; i < desc.size(); i++) {
        char c = desc[i];
        if (c == '<') {
            if (depth == 0) open = i;
            depth++;
        } else if (c == '>') {
            depth--;
            if (depth < 0) return false;
            if (depth == 0 && i != desc.size() - 1) return false;   // 末尾还有 "> ..." → 非单一泛型
        }
    }
    if (open == std::string::npos || depth != 0) return false;
    base = trimStr(desc.substr(0, open));
    if (base.empty()) return false;
    std::string inside = desc.substr(open + 1, desc.size() - open - 2);
    args = splitTop(inside, ',');
    for (auto& a : args) {
        a = trimStr(a);
        if (a.empty()) return false;
    }
    return !args.empty();
}

static bool typeCheckOne(VM& vm, const std::string& desc0In, const Value& v) {
    std::string desc = trimStr(desc0In);
    if (desc.empty() || desc == "any" || desc == "object" || desc == "unknown") return true;
    // 函数类型：(A, B) -> R / fn(...) / 接收者函数类型 Recv.(A) -> R
    {
        std::string frecv, fret;
        std::vector<std::string> fparams;
        if (parseFuncTypeDesc(desc, frecv, fparams, fret))
            return checkFuncTypeValue(v, fparams, frecv);
    }
    // 可空 T?
    if (!desc.empty() && desc.back() == '?') {
        if (v.isNone()) return true;
        return typeCheckOne(vm, desc.substr(0, desc.size() - 1), v);
    }
    // 泛型类型 Name<Arg1, ...>：容器按元素/键值检查，其余类型擦除参数按基类型检查
    {
        std::string gbase;
        std::vector<std::string> gargs;
        if (splitGenericDesc(desc, gbase, gargs)) {
            if (gbase == "list" || gbase == "array") {
                if (!(v.isObj() && v.u.obj->type == ObjType::List)) return false;
                if (gargs.size() == 1) {
                    for (auto& el : v.as<ListObj>()->items)
                        if (!typeCheckDesc(vm, gargs[0], el)) return false;
                }
                return true;
            }
            if (gbase == "set") {
                if (!(v.isObj() && v.u.obj->type == ObjType::Set)) return false;
                if (gargs.size() == 1) {
                    for (auto& el : v.as<SetObj>()->items)
                        if (!typeCheckDesc(vm, gargs[0], el)) return false;
                }
                return true;
            }
            if (gbase == "tuple") {
                if (!(v.isObj() && v.u.obj->type == ObjType::Tuple)) return false;
                auto& items = v.as<TupleObj>()->items;
                if (gargs.size() == items.size()) {
                    for (size_t i = 0; i < items.size(); i++)
                        if (!typeCheckDesc(vm, gargs[i], items[i])) return false;
                    return true;
                }
                // 单个参数视作同质元组（tuple<int>）
                if (gargs.size() == 1) {
                    for (auto& el : items)
                        if (!typeCheckDesc(vm, gargs[0], el)) return false;
                    return true;
                }
                return false;
            }
            if (gbase == "dict") {
                if (!(v.isObj() && v.u.obj->type == ObjType::Dict)) return false;
                if (gargs.size() == 2) {
                    for (auto& e : v.as<DictObj>()->entries) {
                        if (!typeCheckDesc(vm, gargs[0], e.first)) return false;
                        if (!typeCheckDesc(vm, gargs[1], e.second)) return false;
                    }
                }
                return true;
            }
            // 自定义泛型类等：运行时无类型实参，擦除后按基类型检查
            return typeCheckOne(vm, gbase, v);
        }
    }
    // 字面量类型（引号字符串/数字/true/false/null）
    if (desc.size() >= 2 && (desc.front() == '"' || desc.front() == char(39))) {
        std::string lit = desc.substr(1, desc.size() - 2);
        return v.isObj() && v.u.obj->type == ObjType::Str && v.as<StrObj>()->s == lit;
    }
    if (desc == "true" || desc == "false") {
        return v.isBool() && v.u.b == (desc == "true");
    }
    if (desc == "null" || desc == "None" || desc == "undefined") return v.isNone();
    if (!desc.empty() && (isdigit((unsigned char)desc[0]) || desc[0] == '-')) {
        // 数字字面量
        if (v.isInt()) return std::to_string(v.u.i) == desc;
        if (v.isFloat()) {
            std::ostringstream os; os << v.u.d;
            return os.str() == desc;
        }
        return false;
    }
    // typeof 查询描述："typeof X" → 与运行时类型名比较（宽松：跳过）
    if (desc.rfind("typeof ", 0) == 0) return true;   // 编译期查询宽松通过
    if (desc.rfind("keyof ", 0) == 0) return true;
    if (desc.rfind("infer ", 0) == 0) return true;
    if (desc.find(" in ") != std::string::npos && desc.front() == '{') return true;   // 映射类型
    if (desc.find("extends") != std::string::npos) return true;                       // 条件类型
    // chan T
    if (desc.rfind("chan ", 0) == 0) {
        return v.isObj() && v.u.obj->type == ObjType::Channel;
    }
    // 概念约束 "T:Concept" 或裸概念名（在 conceptRegistry）
    {
        auto it = vm.conceptMethods.find(desc);
        if (it != vm.conceptMethods.end())
            return satisfyConcept(vm, v, it->second);
        // "T:Concept" 形式
        auto colon = desc.find(':');
        if (colon != std::string::npos) {
            std::string cname = trimStr(desc.substr(colon + 1));
            auto it2 = vm.conceptMethods.find(cname);
            if (it2 != vm.conceptMethods.end())
                return satisfyConcept(vm, v, it2->second);
        }
    }
    // 模板字面量 `...`：宽松
    if (desc.size() >= 2 && desc.front() == '`') return true;
    // 交叉 A & B：全部满足
    if (desc.find(" & ") != std::string::npos) {
        auto parts = splitTop(desc, '&');
        for (auto& p : parts) if (!typeCheckOne(vm, p, v)) return false;
        return true;
    }
    // 联合 A | B：任一满足（在调用方递归处理——此处处理单个）
    // 标量类型
    if (desc == "int") return v.isInt() && !v.isBool();
    if (desc == "float") return v.isFloat();
    if (desc == "number") return v.isNum();
    if (desc == "string") return v.isObj() && v.u.obj->type == ObjType::Str;
    if (desc == "bool") return v.isBool();
    if (desc == "boolean") return v.isBool();
    if (desc == "none" || desc == "None") return v.isNone();
    if (desc == "void") return v.isNone();
    if (desc == "list" || desc == "array")
        return v.isObj() && v.u.obj->type == ObjType::List;
    if (desc == "tuple")
        return v.isObj() && v.u.obj->type == ObjType::Tuple;
    if (desc == "dict")
        return v.isObj() && v.u.obj->type == ObjType::Dict;
    // "object" 是所有值的基类型：任何值都满足（之前写成
    // `desc == "dict" || desc == "object" && false`，object 分支恒为假，
    // 是段死代码，`x as object` 永远失败）。
    if (desc == "object")
        return true;
    if (desc == "set")
        return v.isObj() && v.u.obj->type == ObjType::Set;
    if (desc == "function")
        return v.isObj() && (v.u.obj->type == ObjType::Func ||
                             v.u.obj->type == ObjType::BoundMethod);
    if (desc == "any") return true;
    // 类名（用户类/接口/内建类对象名）
    if (v.isObj()) {
        if (v.u.obj->type == ObjType::Instance) {
            auto* inst = v.as<InstanceObj>();
            std::function<bool(ClassObj*)> find = [&](ClassObj* c) -> bool {
                if (c->name == desc) return true;
                for (auto& in : c->interfaces) if (in == desc) return true;
                for (auto* b : c->bases) if (find(b)) return true;
                return false;
            };
            if (inst->cls && find(inst->cls)) return true;
            // 接口/概念（方法集）
            auto it = vm.conceptMethods.find(desc);
            if (it != vm.conceptMethods.end())
                return satisfyConcept(vm, v, it->second);
        }
        // 类型对象名匹配
        std::string tn = typeNameOf(v);
        if (tn == desc) return true;
    } else {
        std::string tn = typeNameOf(v);
        if (tn == desc) return true;
        // 装箱类型（未拆箱的箱实例）
        if (v.isObj() && v.u.obj->type == ObjType::Instance) {
            auto* bi = v.as<InstanceObj>();
            if (bi->cls && bi->cls->isBuiltin && bi->cls->name == desc) {
                if (Value* fv = bi->attr(LAX_UID("value")))
                    return typeCheckOne(vm, desc, *fv);
            }
        }
        if (desc == "Integer" && v.isInt()) return true;
        if (desc == "Double" && v.isFloat()) return true;
        if (desc == "Boolean" && v.isBool()) return true;
        if (desc == "String" && v.isObj() && v.u.obj->type == ObjType::Str) return true;
    }
    return false;
}

bool typeCheckDesc(VM& vm, const std::string& desc, const Value& v) {
    // 联合类型 A | B
    if (desc.find(" | ") != std::string::npos) {
        auto parts = splitTop(desc, '|');
        for (auto& p : parts) if (typeCheckOne(vm, p, v)) return true;
        return false;
    }
    return typeCheckOne(vm, desc, v);
}

// ==================== 运算符重载魔术方法名 ====================
const char* overloadingMethod(int op) {
    switch (op) {
        case OP_BINARY_ADD: return "__add__";
        case OP_BINARY_SUB: return "__sub__";
        case OP_BINARY_MUL: return "__mul__";
        case OP_BINARY_DIV: return "__div__";
        case OP_BINARY_MOD: return "__mod__";
        case OP_BINARY_POW: return "__pow__";
        case OP_BINARY_FLOORDIV: return "__floordiv__";
        case OP_COMPARE_EQ: return "__eq__";
        case OP_COMPARE_NE: return "__ne__";
        case OP_COMPARE_LT: return "__lt__";
        case OP_COMPARE_LE: return "__le__";
        case OP_COMPARE_GT: return "__gt__";
        case OP_COMPARE_GE: return "__ge__";
        default: return nullptr;
    }
}

// 运算符重载方法名的 uid（一次算好；运算符派发在实例比较/算术上很热，
// 每次都 intern 一遍等于每次一把全局互斥锁 + 一次字符串哈希）
uint32_t overloadingMethodUid(int op) {
    static const std::vector<uint32_t> t = [] {
        std::vector<uint32_t> a(256, 0xFFFFFFFFu);
        for (int i = 0; i < 256; i++)
            if (const char* n = overloadingMethod(i)) a[(size_t)i] = internUid(n);
        return a;
    }();
    return (op >= 0 && op < 256) ? t[(size_t)op] : 0xFFFFFFFFu;
}

// ==================== chan 元方法（lua 风格）====================
const std::unordered_map<std::string, NativeMethod>& chanMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"send", [](VM& vm, Value self, CallArgs& a) -> Value {
            self.as<ChanObj>()->send(vm, a.get("value", 0, Value()));
            return Value();
        }},
        {"recv", [](VM& vm, Value self, CallArgs&) -> Value {
            Value out;
            bool ok = self.as<ChanObj>()->recv(vm, out);
            return ok ? out : Value();
        }},
        {"try_send", [](VM&, Value self, CallArgs& a) -> Value {
            return Value(self.as<ChanObj>()->trySend(a.get("value", 0, Value())));
        }},
        {"try_recv", [](VM&, Value self, CallArgs&) -> Value {
            Value out;
            if (self.as<ChanObj>()->tryRecv(out)) return out;
            return Value(false);   // 无值 → False
        }},
        {"close", [](VM&, Value self, CallArgs&) -> Value {
            auto* c = self.as<ChanObj>();
            { std::lock_guard<std::mutex> lk(c->mu); c->closed = true; }
            c->cv.notify_all();
            chanBumpSeq();   // 阻塞在 select 里的等待者需要醒来看到"已关闭"
            return Value();
        }},
        {"__len__", [](VM&, Value self, CallArgs&) -> Value {
            auto* c = self.as<ChanObj>();
            std::lock_guard<std::mutex> lk(c->mu);
            return Value((int64_t)c->buf.size());
        }},
        {"__iter__", [](VM&, Value self, CallArgs&) -> Value {
            auto* it = new IteratorObj(IteratorObj::ChanIt);
            it->src = self;
            return Value(it);
        }},
    };
    return m;
}

// ==================== lock 元方法（同步原语）====================
const std::unordered_map<std::string, NativeMethod>& lockMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"acquire", [](VM&, Value self, CallArgs&) -> Value {
            auto* l = self.as<LockObj>();
            l->mu.lock();
            std::lock_guard<std::mutex> lk(l->meta);
            l->owner = std::this_thread::get_id();
            l->depth++;
            return Value();
        }},
        {"release", [](VM& vm, Value self, CallArgs&) -> Value {
            auto* l = self.as<LockObj>();
            {
                std::lock_guard<std::mutex> lk(l->meta);
                if (l->depth <= 0 || l->owner != std::this_thread::get_id())
                    vm.runtimeError("RuntimeError: release 一个当前线程未持有的锁");
                l->depth--;
            }
            l->mu.unlock();
            return Value();
        }},
        {"try_acquire", [](VM&, Value self, CallArgs&) -> Value {
            auto* l = self.as<LockObj>();
            if (!l->mu.try_lock()) return Value(false);
            std::lock_guard<std::mutex> lk(l->meta);
            l->owner = std::this_thread::get_id();
            l->depth++;
            return Value(true);
        }},
    };
    return m;
}

// ==================== task 元方法（结构化并发）====================
const std::unordered_map<std::string, NativeMethod>& taskMethods() {
    static const std::unordered_map<std::string, NativeMethod> m = {
        {"join", [](VM&, Value self, CallArgs&) -> Value {
            return self.as<TaskObj>()->join();
        }},
        {"done", [](VM&, Value self, CallArgs&) -> Value {
            return Value(self.as<TaskObj>()->done());
        }},
    };
    return m;
}

// ==================== 异常层次与匹配 ====================
//
// 内建异常类层次（对齐 Python 常用集合）：
//
//   Exception
//   ├── ArithmeticError ── ZeroDivisionError / OverflowError
//   ├── LookupError     ── IndexError / KeyError
//   ├── TypeError / ValueError / NameError / UnboundLocalError / AttributeError
//   ├── RuntimeError    ── NotImplementedError / RecursionError
//   ├── AssertionError / OSError / ImportError / StopIteration
//   └── KeyboardInterrupt / SystemExit
struct ExcClsDef { const char* name; const char* parent; };
static const ExcClsDef kExcClasses[] = {
    {"Exception", ""},
    {"ArithmeticError", "Exception"},
    {"ZeroDivisionError", "ArithmeticError"},
    {"OverflowError", "ArithmeticError"},
    {"LookupError", "Exception"},
    {"IndexError", "LookupError"},
    {"KeyError", "LookupError"},
    {"TypeError", "Exception"},
    {"ValueError", "Exception"},
    {"UnicodeError", "ValueError"},
    {"UnicodeDecodeError", "UnicodeError"},
    {"NameError", "Exception"},
    {"UnboundLocalError", "NameError"},
    {"AttributeError", "Exception"},
    {"RuntimeError", "Exception"},
    {"NotImplementedError", "RuntimeError"},
    {"RecursionError", "RuntimeError"},
    {"AssertionError", "Exception"},
    {"OSError", "Exception"},
    {"IOError", "OSError"},
    {"ImportError", "Exception"},
    {"StopIteration", "Exception"},
    {"EOFError", "Exception"},
    {"KeyboardInterrupt", "Exception"},
    {"SystemExit", "Exception"},
};

const char* exceptionParent(const std::string& type) {
    for (auto& d : kExcClasses)
        if (type == d.name) return d.parent[0] ? d.parent : nullptr;
    return nullptr;
}

// const char* 版本：沿父链比较时避免构造临时 std::string（异常命中热路径）。
static const char* exceptionParentCStr(const char* name) {
    for (auto& d : kExcClasses)
        if (std::strcmp(name, d.name) == 0) return d.parent[0] ? d.parent : nullptr;
    return nullptr;
}

bool isBuiltinExceptionName(const std::string& name) {
    for (auto& d : kExcClasses)
        if (name == d.name) return true;
    return false;
}

std::vector<std::string> exceptionChainOf(const std::string& type) {
    std::vector<std::string> chain;
    std::string cur = type;
    while (!cur.empty()) {
        chain.push_back(cur);
        const char* p = exceptionParent(cur);
        if (!p) break;
        cur = p;
    }
    return chain;
}

// 类对象 → 由内到外的类名链（含自身）
static void classChainInto(ClassObj* c, std::vector<std::string>& out, int depth = 0) {
    if (!c || depth > 32) return;
    for (auto& s : out) if (s == c->name) return;
    out.push_back(c->name);
    for (auto* b : c->bases) classChainInto(b, out, depth + 1);
    // 用户类继承内建异常类后，链上补全内建祖先（如 Exception）
    if (c->bases.empty() && isBuiltinExceptionName(c->name))
        for (auto& s : exceptionChainOf(c->name))
            if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
}

std::vector<std::string> excTypeChain(const Value& exc) {
    std::vector<std::string> chain;
    if (!exc.isObj()) return chain;
    Obj* o = exc.u.obj;
    if (o->type == ObjType::ExceptionObj) {
        return exceptionChainOf(exc.as<ExceptionObj>()->type);
    }
    if (o->type == ObjType::Instance) {
        classChainInto(exc.as<InstanceObj>()->cls, chain);
        return chain;
    }
    if (o->type == ObjType::Class) {
        classChainInto(exc.as<ClassObj>(), chain);
        return chain;
    }
    return chain;
}

bool isExceptionValue(const Value& v) {
    if (!v.isObj()) return false;
    Obj* o = v.u.obj;
    if (o->type == ObjType::ExceptionObj) return true;
    if (o->type == ObjType::Class) return v.as<ClassObj>()->isException;
    if (o->type == ObjType::Instance) {
        auto* inst = v.as<InstanceObj>();
        if (!inst->cls) return false;
        if (inst->cls->isException) return true;
        // 兜底：类链中包含内建异常名
        for (auto& n : excTypeChain(v))
            if (isBuiltinExceptionName(n)) return true;
        return false;
    }
    return false;
}

Value makeException(const std::string& type, const std::string& msg) {
    return Value(new ExceptionObj(type, msg));
}

bool excTypeMatch(const Value& exc, const std::string& want) {
    if (want.empty() || want == "Exception") return true;   // 裸 except / 基类全捕获
    // ExceptionObj 热路径（绝大多数 raise/except 都是内建异常）：沿静态父链
    // 逐级比较，不构造 excTypeChain 的 vector<string> —— 原实现每次
    // 匹配都做一次堆分配 + 若干字符串拷贝。
    if (exc.isObj() && exc.u.obj->type == ObjType::ExceptionObj) {
        const std::string& t = exc.as<ExceptionObj>()->type;
        if (t == want) return true;
        const char* w = want.c_str();
        for (const char* p = exceptionParentCStr(t.c_str()); p;
             p = exceptionParentCStr(p))
            if (std::strcmp(p, w) == 0) return true;
        return false;
    }
    for (auto& n : excTypeChain(exc))
        if (n == want) return true;
    return false;
}

std::string exceptionToString(const Value& exc) {
    if (!exc.isObj()) return "Exception: " + strValue(exc);
    Obj* o = exc.u.obj;
    if (o->type == ObjType::ExceptionObj) {
        auto* e = exc.as<ExceptionObj>();
        if (e->message.empty()) return e->type;
        return e->type + ": " + e->message;
    }
    if (o->type == ObjType::Instance) {
        auto* inst = exc.as<InstanceObj>();
        std::string tn = inst->cls ? inst->cls->name : "Exception";
        Value* mv = inst->attr(LAX_UID("message"));
        std::string m = mv ? strValue(*mv) : "";
        return m.empty() ? tn : tn + ": " + m;
    }
    if (o->type == ObjType::Class) return exc.as<ClassObj>()->name;
    return strValue(exc);
}

void registerExceptionClasses(VM& vm) {
    std::unordered_map<std::string, ClassObj*> made;
    for (auto& d : kExcClasses) {
        auto* c = new ClassObj();
        c->name = d.name;
        c->isException = true;
        c->builtinExc = true;
        c->doc = "内建异常类型";
        made[d.name] = c;   // 表持有裸指针，VM 全局持有引用
    }
    for (auto& d : kExcClasses) {
        ClassObj* c = made[d.name];
        if (d.parent[0]) {
            auto it = made.find(d.parent);
            if (it != made.end()) c->addBase(it->second);
        }
        vm.builtins.set(internUid(d.name), Value(c));
    }
}

} // namespace lax

// ---------------------------------------------------------------- 字典方法表
