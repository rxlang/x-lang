// value.h - 运行时值表示（tagged union + 引用计数对象）
#pragma once
#include "common.h"

namespace lax {

struct Obj;

// 值标签（JIT 快速路径按 tag 分支）
enum : uint64_t {
    TAG_NONE  = 0,
    TAG_BOOL  = 1,
    TAG_INT   = 2,
    TAG_FLOAT = 3,
    TAG_OBJ   = 4,
    TAG_UNBOUND = 5,  // del 后的局部变量槽：读取时抛 UnboundLocalError
};

// 对象类型
enum class ObjType : uint8_t {
    Str, List, Tuple, Dict, Set, Range,
    Func, NativeFunc, Class, Instance, BoundMethod,
    Cell, Generator, Iterator, File, Module, Code, Slice,
    Pattern, RegexMatch, ExceptionObj, Token, AstNode, ArgParser, ArgNamespace,
    BoundProperty, EnumItem, Channel, Code2,
    Task,  // 结构化并发：go 返回的可 join 任务句柄
    Lock,  // 同步原语：互斥锁（with lock: / acquire / release）
    Random, // 独立随机源：random.Random(seed) 实例
    ByteArray, // 字节数组：bytearray / bytes
    // 标量类型标记（仅用于内建类型类对象，不用于实际对象）
    Int, Float, Bool, NoneType,
};

// 所有堆对象基类：侵入式引用计数
// goroutine 之间可能共享对象（如把同一个 list 传给多个 go），此时引用计数
// 必须是原子的，否则 TSAN 能稳定复现 incref/decref 数据竞争。
// 全局开关：程序里一旦出现 go（真线程），引用计数必须切换到原子操作。
// 单线程程序（绝大多数脚本）用普通加减就够 —— 这正是 CPython 的成本模型；
// 而 x86 的 lock 前缀 RMW 实测占运行时间 10% 以上。
// 写入时机：OP_GO 在创建线程**之前**置位，此后不再回退，因此
// "先单线程非原子、后多线程原子" 的切换不会丢失任何一次计数修改。
extern std::atomic<bool> g_sharedRefs;

struct Obj {
    ObjType type;
    // JIT 内建特化标识（JitIntrinsic，见 jit_intrinsics.h）：0 = 普通对象。
    // 放在 type 后正好填进原有对齐空隙，Obj 仍是 16 字节，不改变对象布局。
    uint8_t jitIntrinsic = 0;
    std::atomic<uint32_t> refcount;
    explicit Obj(ObjType t) : type(t), refcount(1) {}
    virtual ~Obj() = default;
    void incref() {
        if (!g_sharedRefs.load(std::memory_order_relaxed)) {
            refcount.store(refcount.load(std::memory_order_relaxed) + 1,
                           std::memory_order_relaxed);
            return;
        }
        refcount.fetch_add(1, std::memory_order_relaxed);
    }
    void decref() {
        if (!g_sharedRefs.load(std::memory_order_relaxed)) {
            uint32_t n = refcount.load(std::memory_order_relaxed) - 1;
            refcount.store(n, std::memory_order_relaxed);
            if (n == 0) delete this;
            return;
        }
        // acq_rel：确保最后一个持有者看到其它线程对该对象的所有写入
        if (refcount.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete this;
    }
    uint32_t useCount() const { return refcount.load(std::memory_order_acquire); }
};

// 运行时值：8 字节 tag + 8 字节载荷（JIT 友好）
struct Value {
    uint64_t tag;
    union Payload {
        bool b;
        int64_t i;
        double d;
        Obj* obj;
        Payload() : i(0) {}
    } u;

    Value() : tag(TAG_NONE) { u.i = 0; }
    explicit Value(bool v) : tag(TAG_BOOL) { u.b = v; }
    explicit Value(int64_t v) : tag(TAG_INT) { u.i = v; }
    explicit Value(int v) : tag(TAG_INT) { u.i = v; }
    explicit Value(size_t v) : tag(TAG_INT) { u.i = (int64_t)v; }
    explicit Value(double v) : tag(TAG_FLOAT) { u.d = v; }
    explicit Value(Obj* o) : tag(TAG_OBJ) { u.obj = o; }

    // 从「借用」的裸指针构造（自动 incref，接 handing over 一份新引用）。
    //
    // Value(Obj*) 是**接管**语义（不 incref）：它假定调用方已经持有一份
    // 属于自己的引用并且正在转移所有权。如果指针是从别处读出来的
    // （InstanceObj::cls、ClassObj::bases[i]、容器内部元素……），那就是借用，
    // 直接塞进 Value 会在 Value 析构时多减一次引用计数 → 悬垂指针 / UAF。
    // 这类地方一律改用 Value::acquire()。
    static Value acquire(Obj* o) {
        if (o) o->incref();
        return Value(o);
    }

    // 引用计数管理
    Value(const Value& o) noexcept : tag(o.tag), u(o.u) { if (tag == TAG_OBJ) u.obj->incref(); }
    Value(Value&& o) noexcept : tag(o.tag), u(o.u) { o.tag = TAG_NONE; o.u.i = 0; }
    Value& operator=(const Value& o) noexcept {
        if (this == &o) return *this;
        if (tag == TAG_OBJ) u.obj->decref();
        tag = o.tag; u = o.u;
        if (tag == TAG_OBJ) u.obj->incref();
        return *this;
    }
    Value& operator=(Value&& o) noexcept {
        if (this == &o) return *this;
        if (tag == TAG_OBJ) u.obj->decref();
        tag = o.tag; u = o.u;
        o.tag = TAG_NONE; o.u.i = 0;
        return *this;
    }
    ~Value() { if (tag == TAG_OBJ) u.obj->decref(); }

    // 释放但不析构内部值（供 VM 栈弹出等场景直接搬移）
    Value release() { Value tmp(std::move(*this)); return tmp; }

    bool isNone() const { return tag == TAG_NONE; }
    bool isUnbound() const { return tag == TAG_UNBOUND; }
    bool isBool() const { return tag == TAG_BOOL; }
    bool isInt() const { return tag == TAG_INT; }
    bool isFloat() const { return tag == TAG_FLOAT; }
    bool isNum() const { return tag == TAG_INT || tag == TAG_FLOAT; }
    bool isObj() const { return tag == TAG_OBJ; }
    // 真值判断（定义在 obj.cpp，需要完整对象类型）
    bool isTrue() const;
    template <typename T> T* as() const { return static_cast<T*>(u.obj); }
    template <typename T> bool isType() const { return tag == TAG_OBJ && u.obj->type == T::TYPE; }
};

// 临时根：C++ 辅助函数持有 Value 期间防引用计数误删（单线程无需，仅清晰起见）
// 由于引用计数是确定性的，这里不需要额外机制。

// 快速构造
inline Value vnone() { return Value(); }
inline Value vunbound() { Value v; v.tag = TAG_UNBOUND; v.u.i = 0; return v; }
inline Value vbool(bool b) { return Value(b); }
inline Value vint(int64_t i) { return Value(i); }
inline Value vfloat(double d) { return Value(d); }
inline Value vobj(Obj* o) { return Value(o); }

} // namespace lax
