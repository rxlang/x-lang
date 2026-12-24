// jit_intrinsics.cpp - JIT 内建函数 / 类型构造器 / 容器方法的特化快路径
//
// 触发条件（由 jit_sljit.cpp 在调用点生成）：
//   被调对象是 Obj 且 `Obj::jitIntrinsic` 非 0（内建函数、内建类型类、内建
//   容器方法的 stub FuncObj 在注册时打标）。生成码据此跳到本文件的
//   `lax_jit_intrinsic(vm, frame, sp, (ipOff<<8)|op)`，避开通用调用路径的
//   CallArgs 构造、callValue 分派与 std::function 间接调用。
//
// 语义一致性的硬约束：
//   · 所有无法确认安全的形态（关键字参数、参数个数不符、非预期类型、
//     会抛错的边界，如 list.pop 越界 / range 步长为 0 / 字典键不可哈希）
//     一律在修改栈之前 `return lax_jit_call(...)`，由解释器同一份实现
//     给出结果或错误信息 —— 这里绝不复制第二套错误文案。
//   · 快路径成功时栈形态必须与 generic 完全一致：结果写回 funcIdx，
//     self 槽与实参槽清空（释放各自引用），返回 (funcIdx+1)*16。
//     CallArgs 路径的拷贝语义（结果持有独立引用、实参槽被释放）在这里
//     用「先取值/移动，再统一 commit」等价实现。
#include "jit.h"
#include "vm.h"
#include <charconv>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace lax {

namespace {

struct CallCtx {
    VM* vm;
    Frame* frame;
    size_t funcIdx;
    size_t posBase;
    size_t npos;
    bool isMethod;
};

// 提交一次成功的内建调用：结果覆盖 callable 槽（释放 callable 引用），
// 清空 self 槽与全部实参槽（释放其引用）。
inline JitWord commitCall(CallCtx& c, Value result) {
    auto& st = c.frame->stack;
    st[c.funcIdx] = std::move(result);
    if (c.isMethod) st[c.funcIdx + 1] = Value();
    for (size_t i = 0; i < c.npos; i++) st[c.posBase + i] = Value();
    return (JitWord)((c.funcIdx + 1) * 16);
}

inline double numAsDouble(const Value& v) {
    return v.isInt() ? (double)v.u.i : v.u.d;
}

// 与 obj.cpp 的 compareValues 对标量分支逐条一致（那里是 static，未导出）。
// 调用点已保证参与比较的元素同属 {数值} / {Str} / {Bool} 之一，不会走到抛错分支。
inline int jitCompareScalars(const Value& a, const Value& b) {
    if (a.tag == TAG_INT && b.tag == TAG_INT)
        return a.u.i < b.u.i ? -1 : (a.u.i > b.u.i ? 1 : 0);
    if (a.isNum() && b.isNum()) {
        double x = a.isInt() ? (double)a.u.i : a.u.d;
        double y = b.isInt() ? (double)b.u.i : b.u.d;
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    if (a.isBool() && b.isBool())
        return a.u.b == b.u.b ? 0 : (a.u.b ? 1 : -1);
    if (a.isObj() && b.isObj() && a.u.obj->type == ObjType::Str &&
        b.u.obj->type == ObjType::Str) {
        int c = static_cast<StrObj*>(a.u.obj)->s.compare(
            static_cast<StrObj*>(b.u.obj)->s);
        return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    return 0;
}

// 与 obj.cpp 的 sliceRange 同口径：start/end 缺省（或非整数）按 0 / len，
// 负数从尾部折算并夹紧到 [0, len]。
inline void jitSliceRange(int64_t len, const Value& bv, const Value& ev,
                          int64_t& b, int64_t& e) {
    b = bv.isInt() ? bv.u.i : 0;
    e = ev.isInt() ? ev.u.i : len;
    if (b < 0) b += len;
    if (e < 0) e += len;
    if (b < 0) b = 0;
    if (e < 0) e = 0;
    if (b > len) b = len;
    if (e > len) e = len;
}

inline Value makeUtf8String(int64_t c) {
    std::string out;
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) {
        out += (char)(0xC0 | (c >> 6));
        out += (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += (char)(0xE0 | (c >> 12));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    } else {
        out += (char)(0xF0 | (c >> 18));
        out += (char)(0x80 | ((c >> 12) & 0x3F));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    }
    return Value(new StrObj(std::move(out)));
}

} // namespace

static JitWord jitIntrinsicSlow(VM* vm, Frame* frame, JitWord spBytes, JitWord packed) {
    const uint8_t op = (uint8_t)(packed & 0xFF);
    const uint32_t ipOff = (uint32_t)((uint64_t)packed >> 8);
    try {
        const IRFunc& fn = *frame->fn;
        const uint8_t* code = fn.code.data();
        const uint16_t npos = (uint16_t)(code[ipOff + 1] | (code[ipOff + 2] << 8));
        const uint16_t nkw = (uint16_t)(code[ipOff + 3] | (code[ipOff + 4] << 8));
        const size_t n = (size_t)(spBytes / 16);
        const bool isCall = (op == OP_CALL);
        const bool isMethod = (op == OP_CALL_METHOD);
        const size_t extra = isMethod ? 2 : 1;
        const size_t need = (size_t)npos + nkw + extra;
        if ((!isCall && !isMethod) || n < need || frame->stack.size() < n)
            return lax_jit_call(vm, frame, spBytes, packed);
        // 关键字参数形态不特化：直接交回通用路径。
        if (nkw != 0) return lax_jit_call(vm, frame, spBytes, packed);

        auto& st = frame->stack;
        const size_t funcIdx = n - need;
        const size_t posBase = funcIdx + extra;
        const Value& callee = st[funcIdx];
        if (!callee.isObj()) return lax_jit_call(vm, frame, spBytes, packed);
        const uint8_t id = callee.u.obj->jitIntrinsic;
        if (id == 0 || id >= (uint8_t)JI__COUNT)
            return lax_jit_call(vm, frame, spBytes, packed);

        CallCtx ctx{vm, frame, funcIdx, posBase, (size_t)npos, isMethod};
        auto fallback = [&]() -> JitWord {
            return lax_jit_call(vm, frame, spBytes, packed);
        };
        const bool isClassOrFunc = !isMethod && id < (uint8_t)JI_LIST_APPEND;
        const bool isMethodId = isMethod && id >= (uint8_t)JI_LIST_APPEND;
        if (!isClassOrFunc && !isMethodId)
            return fallback();

        // ============================ 全局内建函数 ============================
        if (isCall) {
            switch (id) {
                case JI_LEN: {
                    if (npos != 1) return fallback();
                    const Value& a = st[posBase];
                    if (!a.isObj()) return fallback();
                    Obj* o = a.u.obj;
                    int64_t len = 0;
                    switch (o->type) {
                        case ObjType::Str:
                            len = (int64_t)utf8CharCount(static_cast<StrObj*>(o)->s);
                            break;
                        case ObjType::List:
                            len = (int64_t)static_cast<ListObj*>(o)->items.size();
                            break;
                        case ObjType::Tuple:
                            len = (int64_t)static_cast<TupleObj*>(o)->items.size();
                            break;
                        case ObjType::Dict:
                            len = (int64_t)static_cast<DictObj*>(o)->entries.size();
                            break;
                        case ObjType::Set:
                            len = (int64_t)static_cast<SetObj*>(o)->items.size();
                            break;
                        case ObjType::ByteArray:
                            len = (int64_t)static_cast<ByteArrayObj*>(o)->d.size();
                            break;
                        case ObjType::Module:
                            len = (int64_t)static_cast<ModuleObj*>(o)->globals.size();
                            break;
                        default:
                            // Instance（__len__）等交给通用路径
                            return fallback();
                    }
                    return commitCall(ctx, Value(len));
                }
                case JI_ABS: {
                    if (npos != 1) return fallback();
                    const Value& a = st[posBase];
                    if (a.isInt()) {
                        int64_t v = a.u.i;
                        if (v < 0) v = (int64_t)(0 - (uint64_t)v);   // 与 -v 的二进制补码一致
                        return commitCall(ctx, Value(v));
                    }
                    if (a.isFloat()) return commitCall(ctx, Value(std::fabs(a.u.d)));
                    return fallback();
                }
                case JI_MIN:
                case JI_MAX: {
                    if (npos == 2) {
                        const Value& a = st[posBase];
                        const Value& b = st[posBase + 1];
                        if (!a.isNum() || !b.isNum()) return fallback();
                        double x = numAsDouble(a), y = numAsDouble(b);
                        bool pickB = (id == JI_MIN) ? (y < x) : (y > x);
                        Value result = st[posBase + (pickB ? 1 : 0)];
                        return commitCall(ctx, std::move(result));
                    }
                    if (npos != 1) return fallback();
                    const Value& src = st[posBase];
                    if (!src.isObj()) return fallback();
                    const std::vector<Value>* items = nullptr;
                    if (src.u.obj->type == ObjType::List)
                        items = &static_cast<ListObj*>(src.u.obj)->items;
                    else if (src.u.obj->type == ObjType::Tuple)
                        items = &static_cast<TupleObj*>(src.u.obj)->items;
                    else
                        return fallback();
                    // 空序列/含非数值元素：交给通用路径（错误文案或异质比较）
                    if (items->empty()) return fallback();
                    for (const auto& x : *items)
                        if (!x.isNum()) return fallback();
                    size_t best = 0;
                    double bestV = numAsDouble((*items)[0]);
                    for (size_t i = 1; i < items->size(); i++) {
                        double d = numAsDouble((*items)[i]);
                        bool pick = (id == JI_MIN) ? (d < bestV) : (d > bestV);
                        if (pick) { best = i; bestV = d; }
                    }
                    Value result = (*items)[best];
                    return commitCall(ctx, std::move(result));
                }
                case JI_SUM: {
                    if (npos < 1 || npos > 2) return fallback();
                    int64_t acc = 0;
                    if (npos == 2) {
                        if (!st[posBase + 1].isInt()) return fallback();
                        acc = st[posBase + 1].u.i;
                    }
                    const Value& srcv = st[posBase];
                    if (!srcv.isObj()) return fallback();
                    Obj* o = srcv.u.obj;
                    if (o->type == ObjType::List) {
                        for (const auto& it : static_cast<ListObj*>(o)->items) {
                            if (!it.isInt()) return fallback();
                            acc = (int64_t)((uint64_t)acc + (uint64_t)it.u.i);
                        }
                    } else if (o->type == ObjType::Tuple) {
                        for (const auto& it : static_cast<TupleObj*>(o)->items) {
                            if (!it.isInt()) return fallback();
                            acc = (int64_t)((uint64_t)acc + (uint64_t)it.u.i);
                        }
                    } else {
                        return fallback();
                    }
                    return commitCall(ctx, Value(acc));
                }
                case JI_CHR: {
                    if (npos != 1) return fallback();
                    const Value& a = st[posBase];
                    if (!a.isInt()) return fallback();
                    int64_t c = a.u.i;
                    if (c < 0 || c > 0x10FFFF) return fallback();
                    return commitCall(ctx, makeUtf8String(c));
                }
                case JI_ORD: {
                    if (npos != 1) return fallback();
                    const Value& a = st[posBase];
                    if (!a.isObj() || a.u.obj->type != ObjType::Str) return fallback();
                    const std::string& s = static_cast<StrObj*>(a.u.obj)->s;
                    if (s.size() != 1) return fallback();
                    return commitCall(ctx, Value((int64_t)(unsigned char)s[0]));
                }
                case JI_HEX:
                case JI_OCT:
                case JI_BIN: {
                    // 原实现直接取 argAt(...).u.i；非整数交给通用路径，避免读错联合体成员。
                    if (npos != 1) return fallback();
                    const Value& a = st[posBase];
                    if (!a.isInt()) return fallback();
                    int64_t v = a.u.i;
                    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
                    char buf[32];
                    if (id == JI_HEX) {
                        snprintf(buf, sizeof buf, "%llx", (unsigned long long)u);
                        std::string s = v < 0 ? "-0x" : "0x";
                        s += buf;
                        return commitCall(ctx, Value(makeStr(s)));
                    }
                    if (id == JI_OCT) {
                        snprintf(buf, sizeof buf, "%llo", (unsigned long long)u);
                        std::string s = v < 0 ? "-0o" : "0o";
                        s += buf;
                        return commitCall(ctx, Value(makeStr(s)));
                    }
                    if (v == 0) return commitCall(ctx, Value(makeStr("0b0")));
                    {
                        std::string s = v < 0 ? "-0b" : "0b";
                        bool started = false;
                        for (int i = 63; i >= 0; i--) {
                            bool bit = (u >> i) & 1;
                            if (bit) started = true;
                            if (started) s += bit ? '1' : '0';
                        }
                        return commitCall(ctx, Value(makeStr(s)));
                    }
                }
                case JI_ID: {
                    if (npos != 1) return fallback();
                    const Value& v = st[posBase];
                    if (v.isObj())
                        return commitCall(ctx, Value((int64_t)(uintptr_t)v.u.obj));
                    if (v.isInt()) return commitCall(ctx, v);
                    if (v.isFloat()) {
                        int64_t bits;
                        memcpy(&bits, &v.u.d, 8);
                        return commitCall(ctx, Value(bits));
                    }
                    return commitCall(ctx, Value((int64_t)0));
                }
                case JI_CALLABLE: {
                    if (npos != 1) return fallback();
                    const Value& v = st[posBase];
                    bool r = false;
                    if (v.isObj()) {
                        const ObjType t = v.u.obj->type;
                        if (t == ObjType::Func || t == ObjType::BoundMethod ||
                            t == ObjType::Class)
                            r = true;
                        else if (t == ObjType::Instance) {
                            auto* inst = v.as<InstanceObj>();
                            if (inst->cls && inst->cls->methods.count(LAX_UID("__call__")))
                                r = true;
                        }
                    }
                    return commitCall(ctx, Value(r));
                }
                case JI_HASH: {
                    if (npos != 1) return fallback();
                    return commitCall(ctx, Value((int64_t)hashValue(st[posBase])));
                }
                case JI_REPR: {
                    if (npos != 0 && npos != 1) return fallback();
                    Value v = npos ? st[posBase] : Value();
                    return commitCall(ctx, Value(makeStr(reprValue(v))));
                }
                case JI_TYPE: {
                    if (npos != 1) return fallback();
                    const Value& v = st[posBase];
                    if (!v.isObj()) {
                        if (v.isInt()) return commitCall(ctx, builtinTypeClass(ObjType::Int));
                        if (v.isFloat()) return commitCall(ctx, builtinTypeClass(ObjType::Float));
                        if (v.isBool()) return commitCall(ctx, builtinTypeClass(ObjType::Bool));
                        if (v.isNone()) return commitCall(ctx, builtinTypeClass(ObjType::NoneType));
                        return fallback();
                    }
                    Obj* o = v.u.obj;
                    if (o->type == ObjType::ExceptionObj) return fallback();
                    if (o->type == ObjType::Instance) {
                        // 实例的 type() 就是它的类（无需进入通用 CallArgs 路径）
                        ClassObj* c = static_cast<InstanceObj*>(o)->cls;
                        if (!c) return commitCall(ctx, builtinTypeClass(ObjType::Instance));
                        c->incref();   // shared object: Value(Obj*) takes ownership without incref
                        return commitCall(ctx, Value(c));
                    }
                    if (o->type == ObjType::ByteArray) {
                        Value cls;
                        const char* n = static_cast<ByteArrayObj*>(o)->frozen ? "bytes" : "bytearray";
                        if (!vm->findBuiltin(n, cls)) return fallback();
                        return commitCall(ctx, std::move(cls));
                    }
                    return commitCall(ctx, builtinTypeClass(o->type));
                }
                case JI_ISINSTANCE: {
                    if (npos != 2) return fallback();
                    bool r = isInstanceValue(*vm, st[posBase], st[posBase + 1]);
                    return commitCall(ctx, Value(r));
                }
                case JI_HASATTR: {
                    if (npos != 2) return fallback();
                    const Value& nameV = st[posBase + 1];
                    if (!nameV.isObj() || nameV.u.obj->type != ObjType::Str) return fallback();
                    const std::string& nm = static_cast<StrObj*>(nameV.u.obj)->s;
                    Value out;
                    bool found = loadAttr(*vm, st[posBase], nm, out, nullptr, internUid(nm));
                    return commitCall(ctx, Value(found));
                }
                case JI_GETATTR: {
                    if (npos < 2 || npos > 3) return fallback();
                    const Value& nameV = st[posBase + 1];
                    if (!nameV.isObj() || nameV.u.obj->type != ObjType::Str) return fallback();
                    const std::string& nm = static_cast<StrObj*>(nameV.u.obj)->s;
                    Value out;
                    if (loadAttr(*vm, st[posBase], nm, out, nullptr, internUid(nm)))
                        return commitCall(ctx, std::move(out));
                    if (npos == 3) {
                        Value def = st[posBase + 2];
                        return commitCall(ctx, std::move(def));
                    }
                    return fallback();   // 缺失且无默认：交回通用路径给统一 AttributeError
                }
                case JI_DIR: {
                    if (npos != 1) return fallback();
                    return commitCall(ctx, makeDirList(st[posBase]));
                }
                case JI_ITER: {
                    if (npos != 1) return fallback();
                    Value it = makeIterator(*vm, st[posBase]);
                    return commitCall(ctx, std::move(it));
                }
                case JI_ENUMERATE: {
                    if (npos < 1 || npos > 2) return fallback();
                    int64_t start = 0;
                    if (npos == 2) {
                        if (!st[posBase + 1].isInt()) return fallback();
                        start = st[posBase + 1].u.i;
                    }
                    Value src = st[posBase];
                    auto* it = new IteratorObj(IteratorObj::EnumIt);
                    it->src = std::move(src);
                    it->enumStart = start;
                    return commitCall(ctx, Value(it));
                }
                case JI_ZIP: {
                    if (npos < 1 || npos > 2) return fallback();
                    if (npos == 1) {
                        auto* it = new IteratorObj(IteratorObj::EnumIt);
                        it->src = st[posBase];
                        return commitCall(ctx, Value(it));
                    }
                    auto* it = new IteratorObj(IteratorObj::ZipIt);
                    it->src = st[posBase];
                    it->zipOther = st[posBase + 1];
                    return commitCall(ctx, Value(it));
                }
                case JI_REVERSED: {
                    if (npos != 1) return fallback();
                    Value inner = makeIterator(*vm, st[posBase]);
                    auto* it = new IteratorObj(IteratorObj::ReversedIt);
                    it->src = std::move(inner);
                    return commitCall(ctx, Value(it));
                }
                case JI_ALL:
                case JI_ANY: {
                    if (npos != 1) return fallback();
                    Value it = makeIterator(*vm, st[posBase]);
                    Value v;
                    bool has = false;
                    if (id == JI_ALL) {
                        while (iterNext(*vm, it, v, has))
                            if (!vm->truthyOf(v)) return commitCall(ctx, Value(false));
                        return commitCall(ctx, Value(true));
                    }
                    while (iterNext(*vm, it, v, has))
                        if (vm->truthyOf(v)) return commitCall(ctx, Value(true));
                    return commitCall(ctx, Value(false));
                }
                case JI_OBJECT: {
                    if (npos != 0) return fallback();
                    return commitCall(ctx, Value(new InstanceObj()));
                }

                // ============================ 内建类型构造器 ============================
                case JI_CLASS_RANGE: {
                    if (npos < 1 || npos > 3) return fallback();
                    for (uint16_t i = 0; i < npos; i++)
                        if (!st[posBase + i].isInt()) return fallback();
                    int64_t start = 0, stop = 0, step = 1;
                    if (npos == 1) {
                        stop = st[posBase].u.i;
                    } else {
                        start = st[posBase].u.i;
                        stop = st[posBase + 1].u.i;
                        if (npos >= 3) step = st[posBase + 2].u.i;
                    }
                    if (step == 0) return fallback();   // 交给通用路径报「步长不能为 0」
                    auto* r = new RangeObj();
                    r->start = start;
                    r->stop = stop;
                    r->step = step;
                    return commitCall(ctx, Value(r));
                }
                case JI_CLASS_INT: {
                    if (npos < 1 || npos > 2) return fallback();
                    const Value& a = st[posBase];
                    if (a.isInt()) return commitCall(ctx, a);
                    if (a.isFloat()) {
                        double d = a.u.d;
                        // NaN / 超出 int64 范围：回退通用路径给出统一错误信息，
                        // 避免 C++ 浮点转整数未定义行为。
                        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0))
                            return fallback();
                        return commitCall(ctx, Value((int64_t)d));
                    }
                    if (a.isBool()) return commitCall(ctx, Value((int64_t)(a.u.b ? 1 : 0)));
                    if (a.isObj() && a.u.obj->type == ObjType::Str) {
                        const std::string& s = static_cast<StrObj*>(a.u.obj)->s;
                        int base = 10;
                        if (npos >= 2) {
                            if (!st[posBase + 1].isInt()) return fallback();
                            base = (int)st[posBase + 1].u.i;
                        }
                        try {
                            size_t pos = 0;
                            long long v = std::stoll(s, &pos, base);
                            if (pos != s.size()) return fallback();
                            return commitCall(ctx, Value((int64_t)v));
                        } catch (...) {
                            return fallback();   // 通用路径给准确 ValueError 文案
                        }
                    }
                    return fallback();
                }
                case JI_CLASS_FLOAT: {
                    if (npos != 1) return fallback();
                    const Value& a = st[posBase];
                    if (a.isFloat()) return commitCall(ctx, a);
                    if (a.isInt()) return commitCall(ctx, Value((double)a.u.i));
                    if (a.isBool()) return commitCall(ctx, Value(a.u.b ? 1.0 : 0.0));
                    if (a.isObj() && a.u.obj->type == ObjType::Str) {
                        const std::string& s = static_cast<StrObj*>(a.u.obj)->s;
                        try {
                            size_t pos = 0;
                            double v = std::stod(s, &pos);
                            if (pos != s.size()) return fallback();
                            return commitCall(ctx, Value(v));
                        } catch (...) {
                            return fallback();
                        }
                    }
                    return fallback();
                }
                case JI_CLASS_BOOL: {
                    if (npos > 1) return fallback();
                    Value arg = npos ? st[posBase] : Value();
                    bool b = vm->truthyOf(arg);
                    return commitCall(ctx, Value(b));
                }
                case JI_CLASS_STR: {
                    if (npos > 1) return fallback();
                    Value result;
                    if (npos == 0) {
                        result = Value(new StrObj(strValue(Value())));
                    } else {
                        const Value& a = st[posBase];
                        if (a.isObj() && a.u.obj->type == ObjType::Str)
                            result = a;
                        else
                            result = Value(new StrObj(strValue(a)));
                    }
                    return commitCall(ctx, std::move(result));
                }
                case JI_CLASS_LIST: {
                    if (npos > 1) return fallback();
                    const Value arg = npos ? st[posBase] : Value();
                    if (arg.isNone()) return commitCall(ctx, Value(new ListObj()));
                    if (!arg.isObj()) return fallback();
                    auto* r = new ListObj();
                    if (arg.u.obj->type == ObjType::List) {
                        r->items = static_cast<ListObj*>(arg.u.obj)->items;
                    } else if (arg.u.obj->type == ObjType::Tuple) {
                        r->items = static_cast<TupleObj*>(arg.u.obj)->items;
                    } else {
                        delete r;
                        return fallback();
                    }
                    return commitCall(ctx, Value(r));
                }
                case JI_CLASS_TUPLE: {
                    if (npos > 1) return fallback();
                    const Value arg = npos ? st[posBase] : Value();
                    if (arg.isNone()) return commitCall(ctx, Value(new TupleObj()));
                    if (!arg.isObj()) return fallback();
                    auto* r = new TupleObj();
                    if (arg.u.obj->type == ObjType::Tuple) {
                        r->items = static_cast<TupleObj*>(arg.u.obj)->items;
                    } else if (arg.u.obj->type == ObjType::List) {
                        r->items = static_cast<ListObj*>(arg.u.obj)->items;
                    } else {
                        delete r;
                        return fallback();
                    }
                    return commitCall(ctx, Value(r));
                }
                case JI_CLASS_SET: {
                    if (npos > 1) return fallback();
                    const Value arg = npos ? st[posBase] : Value();
                    auto* r = new SetObj();
                    if (arg.isNone()) return commitCall(ctx, Value(r));
                    if (!arg.isObj()) { delete r; return fallback(); }
                    if (arg.u.obj->type == ObjType::Set) {
                        for (const auto& x : static_cast<SetObj*>(arg.u.obj)->items) r->add(x);
                    } else if (arg.u.obj->type == ObjType::List) {
                        for (const auto& x : static_cast<ListObj*>(arg.u.obj)->items) r->add(x);
                    } else if (arg.u.obj->type == ObjType::Tuple) {
                        for (const auto& x : static_cast<TupleObj*>(arg.u.obj)->items) r->add(x);
                    } else {
                        delete r;
                        return fallback();
                    }
                    return commitCall(ctx, Value(r));
                }
                case JI_CLASS_DICT: {
                    if (npos > 1) return fallback();
                    const Value arg = npos ? st[posBase] : Value();
                    auto* r = new DictObj();
                    if (arg.isNone()) return commitCall(ctx, Value(r));
                    if (arg.isObj() && arg.u.obj->type == ObjType::Dict) {
                        for (const auto& e : static_cast<DictObj*>(arg.u.obj)->entries)
                            r->set(e.first, e.second);
                        return commitCall(ctx, Value(r));
                    }
                    delete r;
                    return fallback();
                }
                case JI_CLASS_BYTEARRAY:
                case JI_CLASS_BYTES: {
                    if (npos > 1) return fallback();
                    const bool frozen = (id == JI_CLASS_BYTES);
                    const Value arg = npos ? st[posBase] : Value();
                    if (arg.isNone()) {
                        auto* b = new ByteArrayObj();
                        b->frozen = frozen;
                        return commitCall(ctx, Value(b));
                    }
                    if (arg.isInt()) {
                        if (arg.u.i < 0) return fallback();   // 通用路径报「长度不能为负」
                        auto* b = new ByteArrayObj();
                        b->frozen = frozen;
                        b->d.assign((size_t)arg.u.i, 0);
                        return commitCall(ctx, Value(b));
                    }
                    if (arg.isObj() && arg.u.obj->type == ObjType::ByteArray) {
                        auto* b = new ByteArrayObj();
                        b->frozen = frozen;
                        b->d = static_cast<ByteArrayObj*>(arg.u.obj)->d;
                        return commitCall(ctx, Value(b));
                    }
                    // 其它可迭代源（appendBytesFrom 会逐元素校验并可能抛错）交给通用路径
                    return fallback();
                }
                default:
                    return fallback();
            }
        }

        // ============================ 内建容器方法 ============================
        // CALL_METHOD 栈布局：[func, self, pos..., kw...]
        const Value& self = st[funcIdx + 1];
        if (!self.isObj()) return fallback();
        Obj* so = self.u.obj;
        switch (id) {
            case JI_LIST_APPEND: {
                if (npos > 1 || so->type != ObjType::List) return fallback();
                auto* l = static_cast<ListObj*>(so);
                if (npos == 1) {
                    Value item = std::move(st[posBase]);
                    l->items.push_back(std::move(item));
                } else {
                    l->items.push_back(Value());
                }
                return commitCall(ctx, Value());
            }
            case JI_LIST_POP: {
                if (npos > 1 || so->type != ObjType::List) return fallback();
                auto* l = static_cast<ListObj*>(so);
                if (l->items.empty()) return fallback();
                size_t idx;
                if (npos == 0) {
                    idx = l->items.size() - 1;
                } else {
                    if (!st[posBase].isInt()) return fallback();
                    int64_t i = st[posBase].u.i;
                    if (i < 0) i += (int64_t)l->items.size();
                    if (i < 0 || i >= (int64_t)l->items.size()) return fallback();
                    idx = (size_t)i;
                }
                Value popped = std::move(l->items[idx]);
                l->items.erase(l->items.begin() + (ptrdiff_t)idx);
                return commitCall(ctx, std::move(popped));
            }
            case JI_LIST_EXTEND: {
                if (npos != 1 || so->type != ObjType::List) return fallback();
                const Value& arg = st[posBase];
                if (!arg.isObj() || arg.u.obj == so) return fallback();
                auto* l = static_cast<ListObj*>(so);
                if (arg.u.obj->type == ObjType::List) {
                    for (const auto& x : static_cast<ListObj*>(arg.u.obj)->items)
                        l->items.push_back(x);
                } else if (arg.u.obj->type == ObjType::Tuple) {
                    for (const auto& x : static_cast<TupleObj*>(arg.u.obj)->items)
                        l->items.push_back(x);
                } else {
                    return fallback();
                }
                return commitCall(ctx, Value());
            }
            case JI_LIST_CLEAR: {
                if (npos != 0 || so->type != ObjType::List) return fallback();
                static_cast<ListObj*>(so)->items.clear();
                return commitCall(ctx, Value());
            }
            case JI_LIST_COPY: {
                if (npos != 0 || so->type != ObjType::List) return fallback();
                auto* r = new ListObj();
                r->items = static_cast<ListObj*>(so)->items;
                return commitCall(ctx, Value(r));
            }
            case JI_DICT_GET: {
                if (npos < 1 || npos > 2 || so->type != ObjType::Dict) return fallback();
                auto* d = static_cast<DictObj*>(so);
                Value found;
                if (d->get(st[posBase], found)) {
                    return commitCall(ctx, std::move(found));
                }
                if (npos == 2) {
                    Value def = st[posBase + 1];
                    return commitCall(ctx, std::move(def));
                }
                return commitCall(ctx, Value());
            }
            case JI_DICT_KEYS: {
                if (npos != 0 || so->type != ObjType::Dict) return fallback();
                auto* r = new ListObj();
                for (const auto& e : static_cast<DictObj*>(so)->entries)
                    r->items.push_back(e.first);
                return commitCall(ctx, Value(r));
            }
            case JI_DICT_VALUES: {
                if (npos != 0 || so->type != ObjType::Dict) return fallback();
                auto* r = new ListObj();
                for (const auto& e : static_cast<DictObj*>(so)->entries)
                    r->items.push_back(e.second);
                return commitCall(ctx, Value(r));
            }
            case JI_DICT_ITEMS: {
                if (npos != 0 || so->type != ObjType::Dict) return fallback();
                auto* r = new ListObj();
                for (const auto& e : static_cast<DictObj*>(so)->entries) {
                    auto* t = new TupleObj();
                    t->items.push_back(e.first);
                    t->items.push_back(e.second);
                    r->items.push_back(Value(t));
                }
                return commitCall(ctx, Value(r));
            }
            case JI_SET_ADD: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                static_cast<SetObj*>(so)->add(st[posBase]);
                return commitCall(ctx, Value());
            }
            case JI_SET_REMOVE: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                auto* s = static_cast<SetObj*>(so);
                if (!s->contains(st[posBase])) return fallback();   // 通用路径报 KeyError
                s->remove(st[posBase]);
                return commitCall(ctx, Value());
            }
            case JI_SET_DISCARD: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                static_cast<SetObj*>(so)->remove(st[posBase]);
                return commitCall(ctx, Value());
            }
            case JI_LIST_INSERT: {
                if (npos > 2 || so->type != ObjType::List) return fallback();
                auto* l = static_cast<ListObj*>(so);
                int64_t idx = (npos >= 1 && st[posBase].isInt()) ? st[posBase].u.i : 0;
                Value item = (npos >= 2) ? st[posBase + 1] : Value();
                auto& items = l->items;
                if (idx < 0) idx += (int64_t)items.size();
                if (idx < 0) idx = 0;
                if (idx > (int64_t)items.size()) idx = (int64_t)items.size();
                items.insert(items.begin() + (ptrdiff_t)idx, std::move(item));
                return commitCall(ctx, Value());
            }
            case JI_LIST_REMOVE: {
                if (npos > 1 || so->type != ObjType::List) return fallback();
                Value item = npos ? st[posBase] : Value();
                auto& items = static_cast<ListObj*>(so)->items;
                for (size_t i = 0; i < items.size(); i++) {
                    if (equalValue(items[i], item)) {
                        items.erase(items.begin() + (ptrdiff_t)i);
                        return commitCall(ctx, Value());
                    }
                }
                return fallback();   // 未找到：通用路径给出 list.remove 错误
            }
            case JI_LIST_INDEX: {
                if (npos > 2 || so->type != ObjType::List) return fallback();
                Value item = npos >= 1 ? st[posBase] : Value();
                int64_t start = 0;
                if (npos >= 2 && st[posBase + 1].isInt())
                    start = st[posBase + 1].u.i;
                auto& items = static_cast<ListObj*>(so)->items;
                if (start < 0) start += (int64_t)items.size();
                if (start < 0) start = 0;   // 与 list.index 实现同口径（夹紧到 0）
                for (int64_t i = start; i < (int64_t)items.size(); i++)
                    if (equalValue(items[(size_t)i], item))
                        return commitCall(ctx, Value(i));
                return fallback();   // 未找到：通用路径报 ValueError
            }
            case JI_LIST_COUNT: {
                if (npos > 1 || so->type != ObjType::List) return fallback();
                Value item = npos ? st[posBase] : Value();
                int64_t cnt = 0;
                for (const auto& x : static_cast<ListObj*>(so)->items)
                    if (equalValue(x, item)) cnt++;
                return commitCall(ctx, Value(cnt));
            }
            case JI_LIST_REVERSE: {
                if (npos != 0 || so->type != ObjType::List) return fallback();
                auto& items = static_cast<ListObj*>(so)->items;
                std::reverse(items.begin(), items.end());
                return commitCall(ctx, Value());
            }
            case JI_LIST_SORT: {
                if (npos != 0 || so->type != ObjType::List) return fallback();
                auto& items = static_cast<ListObj*>(so)->items;
                bool allNum = true, allStr = true, allBool = true;
                for (const auto& x : items) {
                    if (!x.isNum()) allNum = false;
                    if (!(x.isObj() && x.u.obj->type == ObjType::Str)) allStr = false;
                    if (!x.isBool()) allBool = false;
                }
                if (!allNum && !allStr && !allBool) return fallback();
                std::stable_sort(items.begin(), items.end(),
                                 [](const Value& x, const Value& y) {
                                     return jitCompareScalars(x, y) < 0;
                                 });
                return commitCall(ctx, Value());
            }
            case JI_DICT_POP: {
                if (npos < 1 || npos > 2 || so->type != ObjType::Dict) return fallback();
                auto* d = static_cast<DictObj*>(so);
                Value key = st[posBase];
                Value out;
                if (d->get(key, out)) {
                    d->remove(key);
                    return commitCall(ctx, std::move(out));
                }
                if (npos == 2) {
                    Value def = st[posBase + 1];
                    return commitCall(ctx, std::move(def));
                }
                return fallback();   // KeyError
            }
            case JI_DICT_POPITEM: {
                if (npos != 0 || so->type != ObjType::Dict) return fallback();
                auto* d = static_cast<DictObj*>(so);
                if (d->entries.empty()) return fallback();
                auto* t = new TupleObj();
                t->items.push_back(d->entries.back().first);
                t->items.push_back(d->entries.back().second);
                Value k = d->entries.back().first;
                d->remove(k);
                return commitCall(ctx, Value(t));
            }
            case JI_DICT_SETDEFAULT: {
                if (npos < 1 || npos > 2 || so->type != ObjType::Dict) return fallback();
                auto* d = static_cast<DictObj*>(so);
                Value key = st[posBase];
                Value out;
                if (d->get(key, out)) return commitCall(ctx, std::move(out));
                Value def = (npos == 2) ? st[posBase + 1] : Value();
                d->set(key, def);
                return commitCall(ctx, std::move(def));
            }
            case JI_DICT_UPDATE: {
                if (npos != 1 || so->type != ObjType::Dict) return fallback();
                const Value& other = st[posBase];
                if (!other.isObj() || other.u.obj->type != ObjType::Dict ||
                    other.u.obj == so)
                    return fallback();
                auto* d = static_cast<DictObj*>(so);
                for (const auto& e : static_cast<DictObj*>(other.u.obj)->entries)
                    d->set(e.first, e.second);
                return commitCall(ctx, Value());
            }
            case JI_DICT_CLEAR: {
                if (npos != 0 || so->type != ObjType::Dict) return fallback();
                auto* d = static_cast<DictObj*>(so);
                d->entries.clear();
                d->index.clear();
                return commitCall(ctx, Value());
            }
            case JI_DICT_COPY: {
                if (npos != 0 || so->type != ObjType::Dict) return fallback();
                auto* r = new DictObj();
                for (const auto& e : static_cast<DictObj*>(so)->entries)
                    r->set(e.first, e.second);
                return commitCall(ctx, Value(r));
            }
            case JI_SET_POP: {
                if (npos != 0 || so->type != ObjType::Set) return fallback();
                auto* s = static_cast<SetObj*>(so);
                if (s->items.empty()) return fallback();
                Value v = s->items.back();
                s->remove(v);
                return commitCall(ctx, std::move(v));
            }
            case JI_SET_CLEAR: {
                if (npos != 0 || so->type != ObjType::Set) return fallback();
                auto* s = static_cast<SetObj*>(so);
                s->items.clear();
                s->index.clear();
                return commitCall(ctx, Value());
            }
            case JI_SET_COPY: {
                if (npos != 0 || so->type != ObjType::Set) return fallback();
                auto* r = new SetObj();
                for (const auto& x : static_cast<SetObj*>(so)->items) r->add(x);
                return commitCall(ctx, Value(r));
            }
            case JI_SET_UPDATE: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                const Value& other = st[posBase];
                if (!other.isObj() || other.u.obj->type != ObjType::Set ||
                    other.u.obj == so)
                    return fallback();
                auto* s = static_cast<SetObj*>(so);
                for (const auto& x : static_cast<SetObj*>(other.u.obj)->items) s->add(x);
                return commitCall(ctx, Value());
            }
            case JI_SET_UNION: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                const Value& other = st[posBase];
                if (!other.isObj() || other.u.obj->type != ObjType::Set) return fallback();
                auto* r = new SetObj();
                for (const auto& x : static_cast<SetObj*>(so)->items) r->add(x);
                for (const auto& x : static_cast<SetObj*>(other.u.obj)->items) r->add(x);
                return commitCall(ctx, Value(r));
            }
            case JI_SET_INTERSECTION: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                const Value& other = st[posBase];
                if (!other.isObj() || other.u.obj->type != ObjType::Set) return fallback();
                auto* o = static_cast<SetObj*>(other.u.obj);
                auto* r = new SetObj();
                for (const auto& x : static_cast<SetObj*>(so)->items)
                    if (o->contains(x)) r->add(x);
                return commitCall(ctx, Value(r));
            }
            case JI_SET_DIFFERENCE: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                const Value& other = st[posBase];
                if (!other.isObj() || other.u.obj->type != ObjType::Set) return fallback();
                auto* o = static_cast<SetObj*>(other.u.obj);
                auto* r = new SetObj();
                for (const auto& x : static_cast<SetObj*>(so)->items)
                    if (!o->contains(x)) r->add(x);
                return commitCall(ctx, Value(r));
            }
            case JI_SET_ISSUBSET: {
                if (npos != 1 || so->type != ObjType::Set) return fallback();
                const Value& other = st[posBase];
                if (!other.isObj() || other.u.obj->type != ObjType::Set)
                    return commitCall(ctx, Value(false));
                auto* o = static_cast<SetObj*>(other.u.obj);
                bool ok = true;
                for (const auto& x : static_cast<SetObj*>(so)->items) {
                    if (!o->contains(x)) { ok = false; break; }
                }
                return commitCall(ctx, Value(ok));
            }
            case JI_TUPLE_COUNT: {
                if (npos > 1 || so->type != ObjType::Tuple) return fallback();
                Value item = npos ? st[posBase] : Value();
                int64_t cnt = 0;
                for (const auto& x : static_cast<TupleObj*>(so)->items)
                    if (equalValue(x, item)) cnt++;
                return commitCall(ctx, Value(cnt));
            }
            case JI_TUPLE_INDEX: {
                if (npos > 1 || so->type != ObjType::Tuple) return fallback();
                Value item = npos ? st[posBase] : Value();
                auto& items = static_cast<TupleObj*>(so)->items;
                for (size_t i = 0; i < items.size(); i++)
                    if (equalValue(items[i], item))
                        return commitCall(ctx, Value((int64_t)i));
                return commitCall(ctx, Value((int64_t)-1));
            }
            // ============================ str 方法 ============================
            case JI_STR_UPPER:
            case JI_STR_LOWER:
            case JI_STR_TITLE:
            case JI_STR_CAPITALIZE: {
                if (npos != 0 || so->type != ObjType::Str) return fallback();
                std::string r = static_cast<StrObj*>(so)->s;
                if (id == JI_STR_UPPER) {
                    for (auto& c : r) c = (char)toupper((unsigned char)c);
                } else if (id == JI_STR_LOWER) {
                    for (auto& c : r) c = (char)tolower((unsigned char)c);
                } else if (id == JI_STR_TITLE) {
                    bool start = true;
                    for (auto& c : r) {
                        if (isalpha((unsigned char)c)) {
                            c = (char)(start ? toupper((unsigned char)c) : tolower((unsigned char)c));
                            start = false;
                        } else {
                            start = true;
                        }
                    }
                } else {
                    for (auto& c : r) c = (char)tolower((unsigned char)c);
                    if (!r.empty()) r[0] = (char)toupper((unsigned char)r[0]);
                }
                return commitCall(ctx, Value(makeStr(r)));
            }
            case JI_STR_STRIP:
            case JI_STR_LSTRIP:
            case JI_STR_RSTRIP: {
                if (npos > 1 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value cv = npos ? st[posBase] : Value();
                std::string set = cv.isNone() ? std::string(" \t\n\r\f\v") : strValue(cv);
                if (id == JI_STR_STRIP) {
                    size_t b = str.find_first_not_of(set);
                    if (b == std::string::npos) return commitCall(ctx, Value(makeStr("")));
                    size_t e = str.find_last_not_of(set);
                    return commitCall(ctx, Value(makeStr(str.substr(b, e - b + 1))));
                }
                if (id == JI_STR_LSTRIP) {
                    size_t b = str.find_first_not_of(set);
                    return commitCall(ctx, Value(makeStr(
                        b == std::string::npos ? std::string() : str.substr(b))));
                }
                size_t e = str.find_last_not_of(set);
                return commitCall(ctx, Value(makeStr(
                    e == std::string::npos ? std::string() : str.substr(0, e + 1))));
            }
            case JI_STR_STARTSWITH:
            case JI_STR_ENDSWITH: {
                if (npos > 1 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value pv = npos ? st[posBase] : Value();
                std::string sub = strValue(pv);
                bool r;
                if (id == JI_STR_STARTSWITH) {
                    r = str.rfind(sub, 0) == 0;
                } else {
                    r = sub.size() <= str.size() &&
                        str.compare(str.size() - sub.size(), sub.size(), sub) == 0;
                }
                return commitCall(ctx, Value(r));
            }
            case JI_STR_FIND:
            case JI_STR_RFIND:
            case JI_STR_INDEX: {
                if (npos > 3 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value sv = npos >= 1 ? st[posBase] : Value();
                std::string sub = strValue(sv);
                Value bv = npos >= 2 ? st[posBase + 1] : Value();
                Value ev = npos >= 3 ? st[posBase + 2] : Value();
                int64_t b, e;
                jitSliceRange((int64_t)utf8CharCount(str), bv, ev, b, e);
                if (id == JI_STR_FIND) {
                    if (b > e) return commitCall(ctx, Value((int64_t)-1));
                    size_t bb = utf8ByteOffset(str, b);
                    size_t be = utf8ByteOffset(str, e);
                    if (sub.size() > be - bb) return commitCall(ctx, Value((int64_t)-1));
                    size_t p = str.find(sub, bb);
                    if (p == std::string::npos || p + sub.size() > be)
                        return commitCall(ctx, Value((int64_t)-1));
                    return commitCall(ctx, Value((int64_t)utf8CharIndex(str, p)));
                }
                if (id == JI_STR_RFIND) {
                    if (b > e) return commitCall(ctx, Value((int64_t)-1));
                    size_t bb = utf8ByteOffset(str, b);
                    size_t be = utf8ByteOffset(str, e);
                    if (sub.size() > be - bb) return commitCall(ctx, Value((int64_t)-1));
                    size_t p = str.rfind(sub, be - sub.size());
                    if (p == std::string::npos || p < bb || p + sub.size() > be)
                        return commitCall(ctx, Value((int64_t)-1));
                    return commitCall(ctx, Value((int64_t)utf8CharIndex(str, p)));
                }
                size_t bb = utf8ByteOffset(str, b);
                size_t be = utf8ByteOffset(str, e);
                size_t p = (b > e || sub.size() > be - bb)
                               ? std::string::npos
                               : str.find(sub, bb);
                if (p == std::string::npos || p + sub.size() > be)
                    return fallback();   // 通用路径报「ValueError: substring not found」
                return commitCall(ctx, Value((int64_t)utf8CharIndex(str, p)));
            }
            case JI_STR_COUNT: {
                if (npos > 1 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value sv = npos ? st[posBase] : Value();
                std::string sub = strValue(sv);
                if (sub.empty())
                    return commitCall(ctx, Value((int64_t)str.size() + 1));
                int64_t n = 0;
                size_t pos = 0;
                while (true) {
                    size_t p = str.find(sub, pos);
                    if (p == std::string::npos) break;
                    n++;
                    pos = p + sub.size();
                }
                return commitCall(ctx, Value(n));
            }
            case JI_STR_ISDIGIT:
            case JI_STR_ISALPHA:
            case JI_STR_ISALNUM:
            case JI_STR_ISSPACE:
            case JI_STR_ISUPPER:
            case JI_STR_ISLOWER: {
                if (npos != 0 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                bool r;
                if (id == JI_STR_ISUPPER || id == JI_STR_ISLOWER) {
                    bool has = false;
                    r = true;
                    for (char c : str) {
                        unsigned char uc = (unsigned char)c;
                        if (id == JI_STR_ISUPPER) {
                            if (islower(uc)) { r = false; break; }
                            if (isupper(uc)) has = true;
                        } else {
                            if (isupper(uc)) { r = false; break; }
                            if (islower(uc)) has = true;
                        }
                    }
                    r = r && has;
                } else {
                    if (str.empty()) {
                        r = false;
                    } else {
                        r = true;
                        for (char c : str) {
                            unsigned char uc = (unsigned char)c;
                            bool okc;
                            if (id == JI_STR_ISDIGIT) okc = isdigit(uc);
                            else if (id == JI_STR_ISALPHA) okc = isalpha(uc);
                            else if (id == JI_STR_ISALNUM) okc = isalnum(uc);
                            else okc = isspace(uc);
                            if (!okc) { r = false; break; }
                        }
                    }
                }
                return commitCall(ctx, Value(r));
            }
            case JI_STR_REPLACE: {
                if (npos > 3 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value ov = npos >= 1 ? st[posBase] : Value();
                Value nv = npos >= 2 ? st[posBase + 1] : Value();
                std::string oldS = strValue(ov);
                std::string newS = strValue(nv);
                int64_t count = -1;
                if (npos >= 3 && st[posBase + 2].isInt()) count = st[posBase + 2].u.i;
                if (oldS.empty()) return commitCall(ctx, Value(makeStr(str)));
                std::string r;
                size_t pos = 0;
                int64_t n = 0;
                while (true) {
                    size_t p = str.find(oldS, pos);
                    if (p == std::string::npos || (count >= 0 && n >= count)) {
                        r += str.substr(pos);
                        break;
                    }
                    r += str.substr(pos, p - pos);
                    r += newS;
                    pos = p + oldS.size();
                    n++;
                }
                return commitCall(ctx, Value(makeStr(r)));
            }
            case JI_STR_SPLITLINES: {
                if (npos != 0 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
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
                return commitCall(ctx, Value(result));
            }
            case JI_STR_SPLIT: {
                if (npos > 2 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value sepV = npos >= 1 ? st[posBase] : Value();
                Value maxV = npos >= 2 ? st[posBase + 1] : Value();
                std::string sep;
                const bool spaceMode = sepV.isNone();
                if (!spaceMode) {
                    sep = strValue(sepV);
                    if (sep.empty()) return fallback();   // 通用路径报「分隔符不能为空」
                }
                const int64_t max = maxV.isInt() ? maxV.u.i : -1;
                auto* result = new ListObj();
                if (spaceMode) {
                    size_t i = 0;
                    int64_t count = 0;
                    while (i < str.size()) {
                        while (i < str.size() && isspace((unsigned char)str[i])) i++;
                        if (i >= str.size()) break;
                        if (max >= 0 && count >= max) {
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
                } else {
                    size_t pos = 0;
                    int64_t count = 0;
                    while (true) {
                        if (max >= 0 && count >= max) {
                            result->items.push_back(Value(makeStr(str.substr(pos))));
                            break;
                        }
                        size_t p = str.find(sep, pos);
                        if (p == std::string::npos) {
                            result->items.push_back(Value(makeStr(str.substr(pos))));
                            break;
                        }
                        result->items.push_back(Value(makeStr(str.substr(pos, p - pos))));
                        pos = p + sep.size();
                        count++;
                    }
                }
                return commitCall(ctx, Value(result));
            }
            case JI_STR_RSPLIT: {
                if (npos > 2 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value sepV = npos >= 1 ? st[posBase] : Value();
                Value maxV = npos >= 2 ? st[posBase + 1] : Value();
                const int64_t maxsplit = maxV.isInt() ? maxV.u.i : -1;
                std::string sep;
                const bool spaceMode = sepV.isNone();
                if (!spaceMode) {
                    sep = strValue(sepV);
                    if (sep.empty()) return fallback();   // 通用路径报「空分隔符」
                }
                auto* result = new ListObj();
                std::vector<std::string> parts;
                if (spaceMode) {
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
                return commitCall(ctx, Value(result));
            }
            case JI_STR_PARTITION: {
                if (npos > 1 || so->type != ObjType::Str) return fallback();
                const std::string& str = static_cast<StrObj*>(so)->s;
                Value sv = npos ? st[posBase] : Value();
                std::string sep = strValue(sv);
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
                return commitCall(ctx, Value(t));
            }
            case JI_STR_JOIN: {
                if (npos != 1 || so->type != ObjType::Str) return fallback();
                const Value& arg = st[posBase];
                if (!arg.isObj()) return fallback();
                const std::vector<Value>* items = nullptr;
                if (arg.u.obj->type == ObjType::List)
                    items = &static_cast<ListObj*>(arg.u.obj)->items;
                else if (arg.u.obj->type == ObjType::Tuple)
                    items = &static_cast<TupleObj*>(arg.u.obj)->items;
                else
                    return fallback();
                const std::string& sep = static_cast<StrObj*>(so)->s;
                std::string out;
                bool first = true;
                for (const auto& item : *items) {
                    if (!first) out += sep;
                    out += strValue(item);
                    first = false;
                }
                return commitCall(ctx, Value(makeStr(out)));
            }
            // ============================ bytearray 方法 ============================
            case JI_BA_APPEND: {
                if (npos > 1 || so->type != ObjType::ByteArray) return fallback();
                auto* b = static_cast<ByteArrayObj*>(so);
                if (b->frozen) return fallback();
                Value x = npos ? st[posBase] : Value();
                if (!x.isInt()) return fallback();
                if (x.u.i < 0 || x.u.i > 255) return fallback();
                b->d.push_back((uint8_t)x.u.i);
                return commitCall(ctx, Value());
            }
            case JI_BA_POP: {
                if (npos > 1 || so->type != ObjType::ByteArray) return fallback();
                auto* b = static_cast<ByteArrayObj*>(so);
                if (b->frozen || b->d.empty()) return fallback();
                int64_t idx = -1;
                if (npos == 1 && st[posBase].isInt()) idx = st[posBase].u.i;
                if (idx < 0) idx += (int64_t)b->d.size();
                if (idx < 0 || idx >= (int64_t)b->d.size()) return fallback();
                uint8_t v = b->d[(size_t)idx];
                b->d.erase(b->d.begin() + (ptrdiff_t)idx);
                return commitCall(ctx, Value((int64_t)v));
            }
            case JI_BA_CLEAR: {
                if (npos != 0 || so->type != ObjType::ByteArray) return fallback();
                auto* b = static_cast<ByteArrayObj*>(so);
                if (b->frozen) return fallback();
                b->d.clear();
                return commitCall(ctx, Value());
            }
            case JI_BA_COPY: {
                if (npos != 0 || so->type != ObjType::ByteArray) return fallback();
                auto* r = new ByteArrayObj();
                r->d = static_cast<ByteArrayObj*>(so)->d;
                return commitCall(ctx, Value(r));
            }
            case JI_BA_REVERSE: {
                if (npos != 0 || so->type != ObjType::ByteArray) return fallback();
                auto* b = static_cast<ByteArrayObj*>(so);
                if (b->frozen) return fallback();
                std::reverse(b->d.begin(), b->d.end());
                return commitCall(ctx, Value());
            }
            case JI_BA_COUNT: {
                if (npos > 1 || so->type != ObjType::ByteArray) return fallback();
                Value x = npos ? st[posBase] : Value();
                if (!x.isInt()) return commitCall(ctx, Value((int64_t)0));
                int64_t n = 0;
                for (uint8_t bv : static_cast<ByteArrayObj*>(so)->d)
                    if (bv == (uint8_t)x.u.i) n++;
                return commitCall(ctx, Value(n));
            }
            case JI_BA_HEX: {
                if (npos != 0 || so->type != ObjType::ByteArray) return fallback();
                static const char* H = "0123456789abcdef";
                std::string out;
                for (uint8_t bv : static_cast<ByteArrayObj*>(so)->d) {
                    out += H[bv >> 4];
                    out += H[bv & 0xf];
                }
                return commitCall(ctx, Value(makeStr(out)));
            }
            case JI_BA_DECODE: {
                if (npos != 0 || so->type != ObjType::ByteArray) return fallback();
                const auto& d = static_cast<ByteArrayObj*>(so)->d;
                return commitCall(ctx, Value(makeStr(std::string(d.begin(), d.end()))));
            }
            case JI_BA_TO_LIST: {
                if (npos != 0 || so->type != ObjType::ByteArray) return fallback();
                auto* r = new ListObj();
                for (uint8_t bv : static_cast<ByteArrayObj*>(so)->d)
                    r->items.push_back(Value((int64_t)bv));
                return commitCall(ctx, Value(r));
            }
            case JI_BA_EXTEND: {
                if (npos != 1 || so->type != ObjType::ByteArray) return fallback();
                auto* b = static_cast<ByteArrayObj*>(so);
                if (b->frozen) return fallback();
                const Value& arg = st[posBase];
                if (arg.isObj() && arg.u.obj->type == ObjType::ByteArray) {
                    if (arg.u.obj == so) return fallback();   // 自身快照逻辑交给通用路径
                    const auto& od = static_cast<ByteArrayObj*>(arg.u.obj)->d;
                    b->d.insert(b->d.end(), od.begin(), od.end());
                    return commitCall(ctx, Value());
                }
                if (arg.isObj() && arg.u.obj->type == ObjType::Str) {
                    const std::string& s = static_cast<StrObj*>(arg.u.obj)->s;
                    b->d.insert(b->d.end(), s.begin(), s.end());
                    return commitCall(ctx, Value());
                }
                return fallback();   // 其它可迭代源逐元素校验（可能抛错）
            }
            case JI_BA_INSERT: {
                if (npos > 2 || so->type != ObjType::ByteArray) return fallback();
                auto* b = static_cast<ByteArrayObj*>(so);
                if (b->frozen) return fallback();
                int64_t idx = (npos >= 1 && st[posBase].isInt()) ? st[posBase].u.i : 0;
                Value x = (npos >= 2) ? st[posBase + 1] : Value();
                if (!x.isInt()) return fallback();
                if (x.u.i < 0 || x.u.i > 255) return fallback();
                if (idx < 0) idx += (int64_t)b->d.size();
                if (idx < 0) idx = 0;
                if (idx > (int64_t)b->d.size()) idx = (int64_t)b->d.size();
                b->d.insert(b->d.begin() + (ptrdiff_t)idx, (uint8_t)x.u.i);
                return commitCall(ctx, Value());
            }
            case JI_BA_FIND: {
                if (npos > 1 || so->type != ObjType::ByteArray) return fallback();
                const auto& d = static_cast<ByteArrayObj*>(so)->d;
                Value sv = npos ? st[posBase] : Value();
                std::vector<uint8_t> sub;
                if (sv.isInt()) {
                    sub.push_back((uint8_t)sv.u.i);
                } else if (sv.isObj() && sv.u.obj->type == ObjType::ByteArray) {
                    sub = static_cast<ByteArrayObj*>(sv.u.obj)->d;
                } else if (sv.isObj() && sv.u.obj->type == ObjType::Str) {
                    const std::string& s = static_cast<StrObj*>(sv.u.obj)->s;
                    sub.assign(s.begin(), s.end());
                } else {
                    return commitCall(ctx, Value((int64_t)-1));
                }
                if (sub.empty()) return commitCall(ctx, Value((int64_t)0));
                auto it = std::search(d.begin(), d.end(), sub.begin(), sub.end());
                if (it == d.end()) return commitCall(ctx, Value((int64_t)-1));
                return commitCall(ctx, Value((int64_t)(it - d.begin())));
            }
            case JI_BA_STARTSWITH:
            case JI_BA_ENDSWITH: {
                if (npos > 1 || so->type != ObjType::ByteArray) return fallback();
                const auto& d = static_cast<ByteArrayObj*>(so)->d;
                Value sv = npos ? st[posBase] : Value();
                std::vector<uint8_t> pat;
                if (sv.isObj() && sv.u.obj->type == ObjType::ByteArray)
                    pat = static_cast<ByteArrayObj*>(sv.u.obj)->d;
                else if (sv.isObj() && sv.u.obj->type == ObjType::Str) {
                    const std::string& s = static_cast<StrObj*>(sv.u.obj)->s;
                    pat.assign(s.begin(), s.end());
                }
                bool r;
                if (id == JI_BA_STARTSWITH) {
                    r = pat.size() <= d.size() &&
                        std::equal(pat.begin(), pat.end(), d.begin());
                } else {
                    r = pat.size() <= d.size() &&
                        std::equal(pat.begin(), pat.end(),
                                   d.end() - (ptrdiff_t)pat.size());
                }
                return commitCall(ctx, Value(r));
            }
            case JI_BA_INDEX: {
                if (npos > 2 || so->type != ObjType::ByteArray) return fallback();
                const auto& d = static_cast<ByteArrayObj*>(so)->d;
                Value x = npos >= 1 ? st[posBase] : Value();
                if (!x.isInt()) return fallback();   // 通用路径报「index 需要整数」
                int64_t start = 0;
                if (npos >= 2 && st[posBase + 1].isInt()) start = st[posBase + 1].u.i;
                if (start < 0) start += (int64_t)d.size();
                if (start < 0) start = 0;
                for (int64_t i = start; i < (int64_t)d.size(); i++)
                    if (d[(size_t)i] == (uint8_t)x.u.i)
                        return commitCall(ctx, Value(i));
                return fallback();   // 通用路径报「字节 ... 不在 bytearray 中」
            }
            default:
                return fallback();
        }
    } catch (RaisedException& e) {
        jitReportRaised(e.exc, e.text);
        return -1;
    } catch (XError& e) {
        jitReportError(e.what());
        return -1;
    }
}

// 薄入口：最常见的 list.append（列表推导式/循环建表每次迭代一次）在这里
// 直接处理，避免进入下面上千行的通用特化函数（大函数栈帧 + 全量分派）。
extern "C" JitWord lax_jit_intrinsic(VM* vm, Frame* frame, JitWord spBytes, JitWord packed) {
    const uint8_t op = (uint8_t)(packed & 0xFF);
    if (op == OP_CALL_METHOD) {
        const uint32_t ipOff = (uint32_t)((uint64_t)packed >> 8);
        const uint8_t* code = frame->fn->code.data();
        const uint16_t npos = (uint16_t)(code[ipOff + 1] | (code[ipOff + 2] << 8));
        const uint16_t nkw  = (uint16_t)(code[ipOff + 3] | (code[ipOff + 4] << 8));
        if (nkw == 0 && npos <= 1) {
            const size_t n = (size_t)(spBytes / 16);
            const size_t need = (size_t)npos + 2;
            if (n >= need && n <= frame->stack.size()) {
                auto& st = frame->stack;
                const size_t funcIdx = n - need;
                const Value& callee = st[funcIdx];
                if (callee.isObj() &&
                    callee.u.obj->jitIntrinsic == (uint8_t)JI_LIST_APPEND) {
                    const Value& self = st[funcIdx + 1];
                    if (self.isObj() && self.u.obj->type == ObjType::List) {
                        auto* l = static_cast<ListObj*>(self.u.obj);
                        if (npos == 1)
                            l->items.push_back(std::move(st[funcIdx + 2]));
                        else
                            l->items.push_back(Value());
                        st[funcIdx] = Value();
                        st[funcIdx + 1] = Value();
                        if (npos == 1) st[funcIdx + 2] = Value();
                        return (JitWord)((funcIdx + 1) * 16);
                    }
                }
            }
        }
    }
    return jitIntrinsicSlow(vm, frame, spBytes, packed);
}


// OP_CALL 且 nkw==0 的内建 intrinsic 直连入口（机器码已确认被调槽为 TAG_OBJ 且 jitIntrinsic!=0）。
// 与 lax_jit_intrinsic 的区别：无需 spBytes/R_SP 来回传递，str(int) 直接 to_chars 进栈上缓冲，
// 免去 strValue -> std::to_string 的 locale 格式化与临时 std::string，也不进入上千行的大分派函数。
// 返回 0 = 成功（结果已写回被调槽并清空实参槽），-1 = 失败（错误已写入 JIT 状态）。
extern "C" JitWord lax_jit_call_intr(VM* vm, Frame* frame, const Value* argv, JitWord packed) {
    const uint64_t p = (uint64_t)packed;
    const uint16_t npos = (uint16_t)(p & 0xffffu);
    const size_t funcIdx = (size_t)((p >> 16) & 0xffffu);
    const uint32_t ipOff = (uint32_t)(p >> 32);
    const uint8_t id = argv[-1].u.obj->jitIntrinsic;

    if (id == (uint8_t)JI_CLASS_STR && npos <= 1) {
        try {
            Value result;
            if (npos == 0) {
                result = Value(new StrObj(std::string()));
            } else if (argv[0].tag == TAG_INT) {
                char buf[24];
                auto r = std::to_chars(buf, buf + sizeof(buf), argv[0].u.i);
                if (r.ec != std::errc()) return -1;
                result = Value(new StrObj(std::string(buf, (size_t)(r.ptr - buf))));
            } else if (argv[0].tag == TAG_OBJ && argv[0].u.obj->type == ObjType::Str) {
                result = Value::acquire(argv[0].u.obj);
            } else {
                goto slowPath;   // 非整数/非字符串：交回原 intrinsic 完整语义
            }
            auto& st = frame->stack;
            // 提交结果：清实参槽、释放旧被调槽引用、把 result 所有权搬进被调槽
            for (size_t i = funcIdx + 1; i < funcIdx + (size_t)npos + 1; i++) {
                if (st[i].tag == TAG_OBJ) { st[i].u.obj->decref(); st[i].tag = TAG_NONE; }
            }
            Value& dst = st[funcIdx];
            if (dst.tag == TAG_OBJ) dst.u.obj->decref();
            dst.tag = result.tag;
            dst.u = result.u;
            result.tag = TAG_NONE;
            result.u.i = 0;
            return 0;
        } catch (RaisedException& e) {
            jitReportRaised(e.exc, e.text);
            return -1;
        } catch (const std::exception& e) {
            jitReportError(e.what());
            return -1;
        }
    }

slowPath: {
        const JitWord spBytes = (JitWord)((funcIdx + (size_t)npos + 1) * 16);
        JitWord r = lax_jit_intrinsic(vm, frame, spBytes,
                                      ((JitWord)(uint64_t)ipOff << 8) | (JitWord)OP_CALL);
        return r < 0 ? -1 : 0;
    }
}

} // namespace lax
