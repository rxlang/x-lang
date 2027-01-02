// jit.cpp - JIT 翻译层、帮助函数与引擎
#include "jit.h"
#include "vm.h"
#include <cstring>

namespace lax {

// JIT 内调用的错误状态
static thread_local std::string g_jitError;
// 助手内部捕获到的 x-lang 异常（跨 JIT 帧无法用 C++ 展开直接传递）
static thread_local Value g_jitRaised;
// 各助手的异常出口统一走这里：x-lang 异常暂存，其它错误记入 g_jitError
static void jitCatchRaised(const RaisedException& e) {
    g_jitRaised = e.exc;
    g_jitError = e.text;
}
// 子帧用「待传播槽 + excMark()」把异常交上来（VM 不再 throw）时的出口：
// 从 VM 的 thread_local 槽里取出来，转成与 jitCatchRaised 相同的状态。
// 返回 -1，调用方直接 `return jitAdoptPending();`。
static int64_t jitAdoptPending() {
    Value ex = VM::takePendingExc();
    g_jitRaised = ex;
    g_jitError = exceptionToString(ex);
    return -1;
}

void jitStoreRaisedError(const Value& exc, const std::string& text) {
    g_jitRaised = exc;
    g_jitError = text;
}
int64_t jitAdoptPendingExc() { return jitAdoptPending(); }
void jitStorePlainError(const std::string& msg) { g_jitError = msg; }


// ---------------------------------------------------------------------------
// 帮助函数
//
// 约定（与 jit_sljit.cpp 的调用序列严格对应）：
//   · 参数里的 Value* 指向值栈上的槽（16 字节：tag + payload）
//   · 助手负责"消费"这些槽：释放对象引用、清空槽、把结果写回指定槽
//   · 助手最多 4 个参数（SLJIT 的硬限制）
// ---------------------------------------------------------------------------

// 二元运算：结果写入 *a；*a/*b 的旧引用被释放，*b 被清空
// JIT 二元/比较助手的装箱数值直连：拆箱槽指针直接内联取出并计算，
// 不经过 binaryOpValues/compareOpValues 的多层分派（Box(i)+1 等每轮命中）。
static inline const Value* jitUnboxScalarFast(const Value& v) {
    if (v.tag != TAG_OBJ || v.u.obj->type != ObjType::Instance) return &v;
    auto* inst = v.as<InstanceObj>();
    if (!inst->cls) return nullptr;
    const int bt = inst->cls->boxScalar.load(std::memory_order_relaxed);
    if (bt < 0) return nullptr;   // 非装箱或尚未解析缓存：走通用入口（顺便回填缓存）
    if (inst->cls->opsMask.load(std::memory_order_relaxed) != 0) return nullptr; // 0xFFFFFFFF 未算/有位 -> 通用
    if (inst->shape->opsMask != 0) return nullptr;
    const int32_t slot = inst->shape->valueSlot;
    if (slot < 0 || (size_t)slot >= inst->slots.size()) return nullptr;
    const Value& sv = inst->slots[(size_t)slot];
    if (sv.tag == TAG_OBJ && sv.u.obj == v.u.obj) return nullptr;
    return &sv;
}

extern "C" int lax_jit_binary(VM* vm, int op, Value* a, Value* b) {
    try {
        Value out;
        const Value* x = jitUnboxScalarFast(*a);
        const Value* y = x ? jitUnboxScalarFast(*b) : nullptr;
        bool ok = false;
        if (y && (x->tag == TAG_INT || x->tag == TAG_FLOAT) &&
            (y->tag == TAG_INT || y->tag == TAG_FLOAT)) {
            if (x->tag == TAG_INT && y->tag == TAG_INT &&
                (op == OP_BINARY_ADD || op == OP_BINARY_SUB || op == OP_BINARY_MUL)) {
                const int64_t xi = x->u.i, yi = y->u.i;
                out = Value(op == OP_BINARY_ADD ? (int64_t)((uint64_t)xi + (uint64_t)yi)
                           : op == OP_BINARY_SUB ? (int64_t)((uint64_t)xi - (uint64_t)yi)
                                                 : (int64_t)((uint64_t)xi * (uint64_t)yi));
                ok = true;
            } else if (op == OP_BINARY_ADD || op == OP_BINARY_SUB ||
                       op == OP_BINARY_MUL || op == OP_BINARY_DIV) {
                const double xd = x->tag == TAG_INT ? (double)x->u.i : x->u.d;
                const double yd = y->tag == TAG_INT ? (double)y->u.i : y->u.d;
                if (op != OP_BINARY_DIV || yd != 0.0) {
                    double r = op == OP_BINARY_ADD ? xd + yd
                             : op == OP_BINARY_SUB ? xd - yd
                             : op == OP_BINARY_MUL ? xd * yd : xd / yd;
                    out = Value(r);
                    ok = true;
                }
            }
        }
        if (!ok) binaryOpValues(op, *a, *b, out, *vm);
        *a = std::move(out);   // move 赋值内部一次释放原 a 对象引用
        *b = Value();
        return 0;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        (void)vm;
        return 1;
    } catch (XError& e) {
        g_jitError = e.what();
        (void)vm;
        return 1;
    }
}

extern "C" int lax_jit_compare(VM* vm, int op, Value* a, Value* b) {
    try {
        Value out;
        bool ok = false;
        const Value* x = jitUnboxScalarFast(*a);
        const Value* y = x ? jitUnboxScalarFast(*b) : nullptr;
        if (y && (x->tag == TAG_INT || x->tag == TAG_FLOAT) &&
            (y->tag == TAG_INT || y->tag == TAG_FLOAT) &&
            (op == OP_COMPARE_LT || op == OP_COMPARE_LE ||
             op == OP_COMPARE_GT || op == OP_COMPARE_GE)) {
            // 与 compareOpValues 一致：大小比较统一转 double 比较
            const double xd = x->tag == TAG_INT ? (double)x->u.i : x->u.d;
            const double yd = y->tag == TAG_INT ? (double)y->u.i : y->u.d;
            out = Value(op == OP_COMPARE_LT ? xd < yd
                       : op == OP_COMPARE_LE ? xd <= yd
                       : op == OP_COMPARE_GT ? xd > yd : xd >= yd);
            ok = true;
        }
        if (!ok) compareOpValues(op, *a, *b, out, *vm);
        *a = std::move(out);
        *b = Value();
        return 0;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        (void)vm;
        return 1;
    } catch (XError& e) {
        g_jitError = e.what();
        (void)vm;
        return 1;
    }
}

// 一元运算：结果写入 *a（栈顶槽）
extern "C" int lax_jit_unary(VM* vm, int op, Value* a) {
    try {
        Value out;
        if (op == OP_UNARY_NOT) {
            out = Value(!vm->truthyOf(*a));
        } else if (op == OP_UNARY_POS) {
            if (a->isNum()) out = *a;
            else throw RuntimeError(strfmt("不支持一元 +: ", typeNameOf(*a)));
        } else if (op == OP_UNARY_NEG) {
            if (a->isInt()) out = Value((int64_t)(0u - (uint64_t)a->u.i));   // 补码环绕，避开 -INT64_MIN 溢出 UB
            else if (a->isFloat()) out = Value(-a->u.d);
            else throw RuntimeError(strfmt("不支持一元 -: ", typeNameOf(*a)));
        } else {
            throw RuntimeError(strfmt("不支持的一元运算: ", op));
        }
        *a = Value();      // 释放旧引用
        *a = std::move(out);
        return 0;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        (void)vm;
        return 1;
    } catch (XError& e) {
        g_jitError = e.what();
        (void)vm;
        return 1;
    }
}

// 真值判断（不改变槽）
// 走 VM::truthyOf 而不是 Value::isTrue：实例的 __bool__ / __len__ 要能生效
//
// 返回值：1 = 真，0 = 假，-1 = 出错（错误已记录：x-lang 异常进 g_jitRaised，
// 其余进 g_jitError）。调用方必须把 -1 当错误跳错误出口，不能当布尔值用。
//
// 必须同时捕获 RaisedException：用户的 __bool__ / __len__ 完全可以 raise，
// 它是以 C++ 异常形式抛出的，而 JIT 生成的机器码没有 unwind 信息，
// 让它穿过去就是 std::terminate（进程 abort），不是可捕获的 x-lang 异常。
extern "C" JitWord lax_jit_truthy(VM* vm, Value* v) {
    try {
        return vm->truthyOf(*v) ? 1 : 0;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

// 真值判断并消费该槽：释放对象引用并清空槽。返回值语义同 lax_jit_truthy。
extern "C" JitWord lax_jit_truthy_pop(VM* vm, Value* v) {
    int64_t r = 0;
    try {
        r = vm->truthyOf(*v) ? 1 : 0;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        r = -1;
    } catch (XError& e) {
        g_jitError = e.what();
        r = -1;
    }
    if (v->tag == TAG_OBJ) v->u.obj->decref();
    v->tag = TAG_NONE;
    v->u.i = 0;
    return r;
}

// 引用计数。生成码已内联非原子快路径（emitIncrefInline / emitReleaseInline），
// 这两个助手只在 g_sharedRefs 置位（多线程）时才会被调到。
extern "C" void lax_jit_incref(Obj* o) { if (o) o->incref(); }
extern "C" void lax_jit_release(Obj* o) { if (o) o->decref(); }
// 计数已由内联代码减到 0，这里只负责析构（不要再减一次）
extern "C" void lax_jit_destroy(Obj* o) { if (o) delete o; }
extern "C" void lax_jit_release2(Obj* a, Obj* b) {
    if (a) a->decref();
    if (b) b->decref();
}

// 函数调用：语义完全对齐解释器的 OP_CALL / OP_CALL_METHOD / OP_CALL_EXPAND。
//   spBytes : 当前值栈高度（字节），即 JIT 的 R_SP
//   packed  : (ipOff << 8) | opcode
// 返回新的栈高度（字节）；出错返回 -1。
//
// 关键：不改动 frame->stack 的 size()（只就地搬运/赋值）。
// JIT 把 stack.data() 缓存在 saved 寄存器里，一次 realloc 就会让指针失效；
// 容量由 VM 在进入 JIT 前一次性 resize 到上界，足够本次与后续调用使用。
extern "C" JitWord lax_jit_push_str_const(VM* vm, Frame* f, JitWord spBytes, JitWord idx) {
    (void)vm;
    // 与 opPushStrConst 相同的缓存逻辑，但直接写 JIT 定长栈槽，不动 spHint，
    // 也不经过 lax_jit_op 的 opcode switch。
    try {
        const size_t n = (size_t)(spBytes / 16);
        if (n >= f->stack.size()) {
            g_jitError = "内部错误：值栈未预分配";
            return -1;
        }
        const IRProgram* p = VM::prog;
        const uint32_t ci = (uint32_t)idx;
        if (!p || ci >= p->consts.size() || p->consts[ci].type != KC_STR) {
            g_jitError = "内部错误：字符串常量下标越界";
            return -1;
        }
        StrObj* s = nullptr;
        if (ci < p->strCache.size()) {
            void*& slot = p->strCache[ci];
            s = (StrObj*)__atomic_load_n(&slot, __ATOMIC_ACQUIRE);
            if (!s) {
                StrObj* nw = new StrObj(p->consts[ci].s);
                nw->incref();                  // 缓存常驻引用
                void* expected = nullptr;
                if (__atomic_compare_exchange_n(&slot, &expected, (void*)nw, false,
                                                __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
                    s = nw;
                } else {
                    nw->decref();
                    s = (StrObj*)expected;
                }
            }
        }
        if (s) {
            s->incref();                       // 本次入栈的一份引用
            Value v(s);                        // 接管刚 incref 的那一份
            f->stack[n] = std::move(v);
        } else {
            f->stack[n] = Value(new StrObj(p->consts[ci].s));
        }
        return (JitWord)((n + 1) * 16);
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

extern "C" JitWord lax_jit_call(VM* vm, Frame* frame, JitWord spBytes, JitWord packed) {
    const uint8_t op = (uint8_t)(packed & 0xFF);
    const uint32_t ipOff = (uint32_t)((uint64_t)packed >> 8);
    try {
        // 直接从字节码取操作数：调用是极热的路径，decodeInsn 会构造
        // DecodedInsn（含 std::vector）→ 每次调用一次堆分配，实测显著拖慢。
        const IRFunc& fn = *frame->fn;
        const uint8_t* code = fn.code.data();
        const uint16_t npos = (uint16_t)(code[ipOff + 1] | (code[ipOff + 2] << 8));
        const uint16_t nkw  = (uint16_t)(code[ipOff + 3] | (code[ipOff + 4] << 8));
        const size_t n = (size_t)(spBytes / 16);
        const size_t extra = (op == OP_CALL_METHOD) ? 2 : ((op == OP_CALL_EXPAND) ? 2 : 1);
        const size_t need = (size_t)npos + nkw + extra;
        if (n < need) { g_jitError = "内部错误：栈下溢"; return -1; }

        auto& st = frame->stack;
        if (st.size() < n) { g_jitError = "内部错误：值栈未预分配"; return -1; }

        const size_t funcIdx = n - need;
        Value callable = std::move(st[funcIdx]);
        Value selfMarker;
        if (op == OP_CALL_METHOD) selfMarker = std::move(st[funcIdx + 1]);
        const size_t posBase = funcIdx + ((op == OP_CALL_METHOD) ? 2 : 1);

        // 最常见形态：直接调用用户函数、纯位置参数。走 callFast ——
        // 实参直接以父帧栈切片的形式绑定进新帧，不构造 CallArgs。
        if (op == OP_CALL && nkw == 0 && callable.isObj() &&
            callable.u.obj->type == ObjType::Func) {
            auto* f = callable.as<FuncObj>();
            if (f->fn) {
                Value result = vm->callFast(f, st.data() + posBase, npos);
                for (uint16_t i = 0; i < npos; i++) st[posBase + i] = Value();  // 归还实参槽
                // 子帧接不住异常时会返回 excMark()（不再 throw）：JIT 帧没有
                // unwind table，这里就地转成 g_jitRaised + -1，与助手捕获
                // C++ 异常的出口完全一致。
                if (isExcMark(result)) return jitAdoptPending();
                st[funcIdx] = std::move(result);
                return (int64_t)((funcIdx + 1) * 16);
            }
        }

        // 装箱类构造快路径：Box(i) 每轮都走这里，直接建实例而不构造 CallArgs。
        if (op == OP_CALL && nkw == 0 && callable.isObj() &&
            callable.u.obj->type == ObjType::Class) {
            Value boxed;
            if (vm->tryBoxConstruct(callable.as<ClassObj>(), st.data() + posBase, npos,
                                    false, boxed)) {
                for (uint16_t i = 0; i < npos; i++) st[posBase + i] = Value();
                st[funcIdx] = std::move(boxed);
                return (int64_t)((funcIdx + 1) * 16);
            }
        }

        PooledCallArgs ap;
        CallArgs& args = *ap;
        args.pos.reserve((size_t)npos + 1);
        for (uint16_t i = 0; i < npos; i++) args.pos.push_back(std::move(st[posBase + i]));
        if (op == OP_CALL_EXPAND) {
            Value iterable = std::move(st[posBase + npos]);
            Value it = makeIterator(*vm, iterable);
            Value item;
            bool has = false;
            while (iterNext(*vm, it, item, has)) args.pos.push_back(item);
        }
        if (nkw) {
            const size_t kwOff = (size_t)ipOff + 5;
            for (uint16_t i = 0; i < nkw; i++) {
                const uint8_t* q = code + kwOff + (size_t)i * 4;
                uint32_t ni = (uint32_t)q[0] | ((uint32_t)q[1] << 8) |
                              ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24);
                args.kw.emplace_back(vm->names()[ni], std::move(st[n - nkw + i]));
            }
        }
        if (op == OP_CALL_METHOD && !selfMarker.isNone())
            args.pos.insert(args.pos.begin(), selfMarker);

        // 原生函数直接调用（callValueImpl 的 Func/native 分支就是这一行），
        // 省掉 callValue -> callValueImpl 的 switch 层。
        Value result;
        if (callable.isObj() && callable.u.obj->type == ObjType::Func &&
            callable.as<FuncObj>()->native) {
            result = callable.as<FuncObj>()->native(*vm, args);
            if (isExcMark(result)) return jitAdoptPending();
        } else {
            result = vm->callValue(callable, args);
        }
        st[funcIdx] = std::move(result);      // 结果落在原 callable 的位置
        return (int64_t)((funcIdx + 1) * 16);
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

// 全局变量读写：LOAD_GLOBAL / STORE_GLOBAL。
// 结果就地写入 frame->stack[sp]（容量由 VM 预分配），不改变 vector 的 size()。
extern "C" JitWord lax_jit_load_global(VM* vm, Frame* frame, JitWord spBytes, JitWord nameIdx) {
    try {
        const size_t n = (size_t)(spBytes / 16);
        auto& st = frame->stack;
        if (st.size() <= n) { g_jitError = "内部错误：值栈未预分配"; return -1; }
        const std::string& name = vm->names()[(size_t)nameIdx];
        Value out;
        // 模块全局表的键是名字 id（编译期已算好）。这里若走 getGlobal(name)
        // 会每次 intern 一遍 —— 一把全局互斥锁 + 一次字符串哈希，实测
        // 4M 次调用，是整份脚本里最大的单项开销。
        if (frame->module && frame->module->getGlobalUid(vm->nameIdOf((uint32_t)nameIdx), out)) {
            st[n] = std::move(out);
            return (int64_t)((n + 1) * 16);
        }
        if (vm->findBuiltinUid(vm->nameIdOf((uint32_t)nameIdx), out)) {
            st[n] = std::move(out);
            return (int64_t)((n + 1) * 16);
        }
        g_jitError = strfmt("NameError: 名 '", name, "' 未定义");
        return -1;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

extern "C" JitWord lax_jit_store_global(VM* vm, Frame* frame, JitWord spBytes, JitWord nameIdx) {
    try {
        const size_t n = (size_t)(spBytes / 16);
        if (n == 0) { g_jitError = "内部错误：栈下溢"; return -1; }
        auto& st = frame->stack;
        if (st.size() < n) { g_jitError = "内部错误：值栈未预分配"; return -1; }
        if (!frame->module) { g_jitError = "内部错误：无模块上下文"; return -1; }
        Value v = std::move(st[n - 1]);
        st[n - 1] = Value();                 // 所有权已转移，清空槽
        frame->module->setGlobalUid(vm->nameIdOf((uint32_t)nameIdx), v);
        return (int64_t)((n - 1) * 16);
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

// 通用辅助指令：语义直接复用 VM::opXxx（和解释器同一份实现）。
// 约定：sp 为字节偏移；返回新的 sp（<0 = 出错）。
//
// 关键（性能）：frame->stack 在进入 JIT 前已被 VM resize 成定长槽区，
// 这里**绝不 resize** —— 早先的实现每次助手调用都 resize(spN) + resize(cap)，
// 那会把 spN 以上的所有槽析构/重建一遍，O(maxStack)/条指令，属性访问这种
// 高频指令直接慢到比解释器还差。现在只设 frame->spHint = spN，让 VM::opXxx
// 里的 stackPush/stackPop 直接按下标读写（O(1)），退出时恢复 -1。
namespace {
struct SpScope {
    Frame* f;
    explicit SpScope(Frame* fr, int64_t spN) : f(fr) { f->spHint = spN; }
    ~SpScope() { f->spHint = -1; }
};
}   // namespace

// 同一个函数体按指令特化成独立实例：直连版本（lax_jit_load_attr 等）调用时
// OP 是编译期常量，整个 switch 会被折叠掉一条分支都不剩；通用入口
// lax_jit_op 仍然保留，给不常用的指令用。
template <uint32_t OP>
static inline int64_t jitAux(VM* vm, Frame* f, int64_t sp, uint32_t operand) {

    try {
        const size_t cap = f->stack.size();
        const int64_t spN = sp / 16;
        if (spN < 0 || (size_t)spN > cap) {
            g_jitError = "内部错误：值栈溢出";
            return -1;
        }
        SpScope scope(f, spN);
        switch (OP) {
            case OP_PUSH_CONST: vm->opPushStrConst(*f, operand); break;
            case OP_LOAD_ATTR: vm->opLoadAttr(*f, operand); break;
            case OP_STORE_ATTR: vm->opStoreAttr(*f, operand); break;
            case OP_LOAD_METHOD: vm->opLoadMethod(*f, operand); break;
            case OP_LOAD_METHOD_SOFT: vm->opLoadMethod(*f, operand, true); break;
            case OP_LOAD_INDEX: vm->opLoadIndex(*f); break;
            case OP_STORE_INDEX: vm->opStoreIndex(*f); break;
            case OP_LOAD_CELL: vm->opLoadCell(*f, (uint16_t)operand); break;
            case OP_STORE_CELL: vm->opStoreCell(*f, (uint16_t)operand); break;
            case OP_LOAD_DEREF: vm->opLoadDeref(*f, (uint16_t)operand); break;
            case OP_STORE_DEREF: vm->opStoreDeref(*f, (uint16_t)operand); break;
            case OP_GET_ITER: vm->opGetIter(*f); break;
            case OP_BUILD_LIST: case OP_BUILD_TUPLE:
            case OP_BUILD_SET: case OP_BUILD_DICT:
                vm->opBuildContainer(*f, (uint8_t)OP, (uint16_t)operand);
                break;
            case OP_UNPACK_SEQUENCE: vm->opUnpack(*f, (uint16_t)operand); break;
            // operand 这里是"指令起始偏移"：nDefaults/nFree 是变长操作数，
            // 由助手按 ipOff 重新解码（和 lax_jit_call 同一套做法）。
            case OP_MAKE_FUNCTION: vm->opMakeFunction(*f, (uint32_t)operand); break;
            case OP_DUP2: {
                if (spN < 2) throw RuntimeError("内部错误：栈下溢");
                Value a = f->stack[(size_t)spN - 2];
                Value b = f->stack[(size_t)spN - 1];
                f->stackPush(a);
                f->stackPush(b);
                break;
            }
            case OP_DELETE_INDEX: {
                Value idx = f->stackPop();
                Value container = f->stackPop();
                delIndex(*vm, container, idx);
                break;
            }
            case OP_DELETE_ATTR: {
                Value obj = f->stackPop();
                delAttr(*vm, obj, vm->names()[operand]);
                break;
            }
            default:
                g_jitError = "内部错误：JIT 不支持的辅助指令";
                return -1;
        }
        if ((size_t)f->spHint > cap) { g_jitError = "内部错误：值栈溢出"; return -1; }
        return (int64_t)f->spHint * 16;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

// 直连助手：属性/下标访问是 JIT 里最频繁的非标量指令，走这里可以省掉
// lax_jit_op 的 switch 分派和操作数拆包。
#define LAX_JIT_AUX_ENTRY(name, opcode)                                     \
    extern "C" JitWord name(VM * vm, Frame * f, JitWord sp, JitWord operand) { \
        return jitAux<opcode>(vm, f, sp, (uint32_t)(uint64_t)operand);       \
    }
LAX_JIT_AUX_ENTRY(lax_jit_load_attr, OP_LOAD_ATTR)
LAX_JIT_AUX_ENTRY(lax_jit_store_attr, OP_STORE_ATTR)
LAX_JIT_AUX_ENTRY(lax_jit_load_method, OP_LOAD_METHOD)
LAX_JIT_AUX_ENTRY(lax_jit_get_iter, OP_GET_ITER)
#undef LAX_JIT_AUX_ENTRY

// 下标读写直连助手：dict[int] 是极常见形态（JIT 里每次读写都走
// lax_jit_load_index/store_index），直接操作槽位与 DictObj，跳过
// opLoadIndex/opStoreIndex 的 pop/push 与 getIndex/setIndex 分派；
// 其余容器/索引类型原样回退通用实现，错误文案只保留一份。
extern "C" JitWord lax_jit_load_index(VM* vm, Frame* f, JitWord sp, JitWord) {
    if (sp >= 0) {
        const size_t n = (size_t)(sp / 16);
        if (n >= 2 && n <= f->stack.size()) {
            Value& cont = f->stack[n - 2];
            Value& idx = f->stack[n - 1];
            if (cont.tag == TAG_OBJ && cont.u.obj->type == ObjType::Dict &&
                idx.tag == TAG_INT) {
                Value out;
                if (static_cast<DictObj*>(cont.u.obj)->get(idx, out)) {
                    f->stack[n - 2] = std::move(out);
                    f->stack[n - 1] = Value();
                    return (JitWord)((n - 1) * 16);
                }
            }
        }
    }
    return jitAux<OP_LOAD_INDEX>(vm, f, sp, 0);
}
extern "C" JitWord lax_jit_store_index(VM* vm, Frame* f, JitWord sp, JitWord) {
    if (sp >= 0) {
        const size_t n = (size_t)(sp / 16);
        if (n >= 3 && n <= f->stack.size()) {
            Value& cont = f->stack[n - 3];
            Value& idx = f->stack[n - 2];
            Value& val = f->stack[n - 1];
            if (cont.tag == TAG_OBJ && cont.u.obj->type == ObjType::Dict &&
                idx.tag == TAG_INT) {
                static_cast<DictObj*>(cont.u.obj)->set(idx, val);
                f->stack[n - 1] = Value();
                f->stack[n - 2] = Value();
                f->stack[n - 3] = Value();
                return (JitWord)((n - 3) * 16);
            }
        }
    }
    return jitAux<OP_STORE_INDEX>(vm, f, sp, 0);
}

// ---------------------------------------------------------------- 方法 IC
// 生成码里的快路径只处理「接收者是已缓存类型的内建容器」这一种情形；
// 首次/类型不符/其它对象落到这里。慢路径执行完整的 OP_LOAD_METHOD 语义，
// 成功后若接收者是 method table 派发的内建容器，把 (ObjType, stub) 回填
// 进 IC，下一次同一条 LOAD_METHOD 就走机器码里的「两次读 + 写两槽」。
//
// 缓存键是 ObjType（不是具体对象）：内建容器类型的方法表在进程内不可变，
// 同类型的方法 stub 唯一。用户类/实例/模块不缓存（方法可被动态改写）。
extern "C" JitWord lax_jit_load_method_ic(VM* vm, Frame* f, JitWord sp, JitWord icPtr) {
    auto* ic = (JitMethodIC*)(uintptr_t)icPtr;
    if (!ic) {
        // translate 只在 IC 槽已分配时才会走本入口；缺失 IC 属于内部错误
        g_jitError = "内部错误：方法 IC 缺失";
        return -1;
    }
    try {
        const size_t n = (size_t)(sp / 16);
        if (n == 0 || n > f->stack.size()) {
            g_jitError = strfmt("内部错误：栈下溢(load_method sp=", sp, " size=", f->stack.size(),
                                " ip=", f->ip, " fn=", f->fn ? f->fn->name : "?");
            return -1;
        }
        Value recv = f->stack[n - 1];   // 借用拷贝（incref），回调后仍可用
        if (ic->instFunc && ic->instShape &&
            !g_sharedRefs.load(std::memory_order_relaxed) &&
            recv.isObj() && recv.u.obj->type == ObjType::Instance &&
            n + 1 <= f->stack.size()) {
            auto* inst = recv.as<InstanceObj>();
            if (inst->shape == ic->instShape && ic->instSlot >= 0 &&
                (size_t)ic->instSlot < inst->slots.size()) {
                const Value& sv = inst->slots[(size_t)ic->instSlot];
                if (sv.isObj() && sv.u.obj == ic->instFunc) {
                    // [recv] -> [func, None]（原生属性闭包 self 为 None）
                    ic->instFunc->incref();
                    f->stack[n - 1] = Value(ic->instFunc);
                    f->stack[n] = Value();
                    return (JitWord)((n + 1) * 16);
                }
            }
        }
        JitWord r = jitAux<OP_LOAD_METHOD>(vm, f, sp, ic->nameIdx);
        if (r < 0) return r;
        if (!g_sharedRefs.load(std::memory_order_relaxed) && recv.isObj() &&
            recv.u.obj->type == ObjType::Instance && (size_t)(r / 16) >= n + 1) {
            auto* inst = recv.as<InstanceObj>();
            Value& fv = f->stack[n - 1];
            if (f->stack[n].isNone() && fv.isObj() &&
                fv.u.obj->type == ObjType::Func) {
                auto* fo = fv.as<FuncObj>();
                const int32_t slot = inst->shape->find((uint32_t)vm->nameIdOf(ic->nameIdx));
                if (fo->fn == nullptr && fo->native && slot >= 0 &&
                    (size_t)slot < inst->slots.size() &&
                    inst->slots[(size_t)slot].isObj() &&
                    inst->slots[(size_t)slot].u.obj == fo) {
                    if (ic->instFunc != fo) {
                        if (ic->instFunc) ic->instFunc->decref();
                        fo->incref();
                        ic->instFunc = fo;
                    }
                    ic->instShape = inst->shape;
                    ic->instSlot = slot;
                }
            }
        }
        if (ic->func == nullptr &&
            !g_sharedRefs.load(std::memory_order_relaxed) &&
            recv.isObj()) {
            const ObjType rt = recv.u.obj->type;
            bool cacheable = false;
            switch (rt) {
                case ObjType::Str: case ObjType::List: case ObjType::Tuple:
                case ObjType::Dict: case ObjType::Set: case ObjType::ByteArray:
                case ObjType::Range:
                    cacheable = true;
                    break;
                default:
                    break;
            }
            if (cacheable) {
                // LOAD_METHOD 执行后：[func, self] 位于原接收者槽起的两个槽
                const size_t newn = (size_t)(r / 16);
                if (newn >= n + 1) {
                    Value& fv = f->stack[n - 1];
                    if (fv.isObj() && fv.u.obj->type == ObjType::Func) {
                        auto* fo = static_cast<FuncObj*>(fv.u.obj);
                        if (fo->fn == nullptr) {
                            // stub 由全局 stub 表长期持有；IC 自己也持一份引用，
                            // 生命周期与引擎一致（析构时逐个 decref）
                            fo->incref();
                            ic->func = fo;
                            ic->type = (uint32_t)rt;
                        }
                    }
                }
            }
        }
        return r;
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

// ---------------------------------------------------------------- 属性 IC
// 生成码里的内联快路径只处理「实例 + Shape 未变 + 槽号合法」这一种情形；
// 其余（首次执行 / 非实例 / 字段增删导致换 Shape / __class__ / 方法绑定 /
// __getattr__）全部落到下面这两个助手。二者在命中实例槽时**顺手回填 IC**，
// 于是同一处属性访问第二次起就走机器码里的「两次比较 + 一次数组下标」。
extern "C" JitWord lax_jit_load_attr_ic(VM* vm, Frame* f, JitWord sp, JitWord icPtr) {
    auto* ic = (JitAttrIC*)(uintptr_t)icPtr;
    try {
        const size_t n = (size_t)(sp / 16);
        if (n == 0 || n > f->stack.size()) {
            g_jitError = strfmt("内部错误：栈下溢(load_ic sp=", sp, " size=", f->stack.size(),
                                " ip=", f->ip, " fn=", f->fn ? f->fn->name : "?");
            return -1;
        }
        Value& top = f->stack[n - 1];
        if (top.isObj() && top.u.obj->type == ObjType::Instance) {
            auto* inst = static_cast<InstanceObj*>(top.u.obj);
            const int32_t slot = inst->shape->find(vm->nameIdOf(ic->nameIdx));
            if (slot >= 0 && (size_t)slot < inst->slots.size()) {
                ic->shape = inst->shape;
                ic->slot = slot;
                Value v = inst->slots[(size_t)slot];   // 拷贝（incref）
                top = std::move(v);                    // 替换实例本身（旧引用一并释放）
                return sp;
            }
        }
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
    // 慢路径：完整语义（__class__ / __dict__ / 方法绑定 / __getattr__ / 报错）
    return jitAux<OP_LOAD_ATTR>(vm, f, sp, ic->nameIdx);
}

extern "C" JitWord lax_jit_store_attr_ic(VM* vm, Frame* f, JitWord sp, JitWord icPtr) {
    auto* ic = (JitAttrIC*)(uintptr_t)icPtr;
    try {
        const size_t n = (size_t)(sp / 16);
        if (n < 2 || n > f->stack.size()) {
            g_jitError = strfmt("内部错误：栈下溢(store_ic sp=", sp, " size=", f->stack.size(),
                                " ip=", f->ip, " fn=", f->fn ? f->fn->name : "?");
            return -1;
        }
        Value& objv = f->stack[n - 2];
        Value& valv = f->stack[n - 1];
        if (objv.isObj() && objv.u.obj->type == ObjType::Instance) {
            auto* inst = static_cast<InstanceObj*>(objv.u.obj);
            const int32_t slot = inst->shape->find(vm->nameIdOf(ic->nameIdx));
            if (slot >= 0 && (size_t)slot < inst->slots.size()) {
                ic->shape = inst->shape;
                ic->slot = slot;
                inst->slots[(size_t)slot] = std::move(valv);   // 所有权转移进字段
                valv = Value();                                // value 槽已空
                objv = Value();                                // obj 槽也要释放（本指令消耗它）
                return (int64_t)((n - 2) * 16);                // obj + value 两个槽都被消耗
            }
        }
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
    return jitAux<OP_STORE_ATTR>(vm, f, sp, ic->nameIdx);
}

// ---------------------------------------------------------------- 全局读 IC
// 生成码里的快路径只处理「同一模块 + 页已分配 + uid 未 del」这一种情形；
// 其余（首次执行 / 换了模块 / 名字是内建 / 已删除 / 多线程）落到这里。
// 命中模块全局时**顺手回填 IC 的四个字段**，之后同一处的读变成生成码里的
// 「比较模块 + 比较页 + 测位图 + 搬 16 字节」。
extern "C" JitWord lax_jit_load_global_ic(VM* vm, Frame* f, JitWord sp, JitWord icPtr) {
    auto* ic = (JitGlobalIC*)(uintptr_t)icPtr;
    try {
        const size_t n = (size_t)(sp / 16);
        if (n > f->stack.size()) {
            g_jitError = "内部错误：值栈未预分配";
            return -1;
        }
        const uint32_t uid = vm->nameIdOf(ic->nameIdx);
        if (f->module) {
            Value out;
            if (f->module->getGlobalUid(uid, out)) {
                // 只有单线程才回填：多线程下页表会被并发扩容，无锁读不安全
                if (!g_sharedRefs.load(std::memory_order_relaxed)) {
                    if (ic->builtinVal.isObj()) ic->builtinVal = Value();
                    if (GlobalPage* p = f->module->globals.pageOf(uid)) {
                        const uint32_t off = uid & GlobalPage::kMask;
                        ic->module = f->module;
                        ic->page = p;
                        ic->slot = &p->v[off];
                        ic->pageIdx = uid >> GlobalPage::kShift;
                        ic->mask = (uint64_t)1 << off;
                    }
                }
                f->stack[n] = std::move(out);
                return (int64_t)((n + 1) * 16);
            }
        }
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
    // 内建名回退的单态缓存：模块页位图仍为空时生成码内联压入，模块后来定义同名
    // 全局变量时位图置位 -> 生成码判定不命中自动回慢路径，语义与逐次查找一致。
    if (!g_sharedRefs.load(std::memory_order_relaxed)) {
        const uint32_t uid = vm->nameIdOf(ic->nameIdx);
        Value bOut;
        if (vm->findBuiltinUid(uid, bOut) && bOut.isObj()) {
            const size_t n = (size_t)(sp / 16);
            if (n < f->stack.size()) {
                ic->builtinVal = bOut;
                ic->module = nullptr;
                ic->page = nullptr;
                ic->slot = nullptr;
                ic->pageIdx = uid >> GlobalPage::kShift;
                ic->mask = (uint64_t)1 << (uid & GlobalPage::kMask);
                f->stack[n] = std::move(bOut);
                return (int64_t)((n + 1) * 16);
            }
        }
    }
    // 慢路径：内建名查找 / NameError 的完整语义
    return lax_jit_load_global(vm, f, sp, (int64_t)ic->nameIdx);
}

extern "C" JitWord lax_jit_op(VM* vm, Frame* f, JitWord sp, JitWord opAndOperand) {
    const uint32_t op = (uint32_t)(opAndOperand & 0xFF);
    const uint32_t operand = (uint32_t)((uint64_t)opAndOperand >> 8);
    switch (op) {
        case OP_PUSH_CONST: return jitAux<OP_PUSH_CONST>(vm, f, sp, operand);
        case OP_LOAD_ATTR: return jitAux<OP_LOAD_ATTR>(vm, f, sp, operand);
        case OP_STORE_ATTR: return jitAux<OP_STORE_ATTR>(vm, f, sp, operand);
        case OP_LOAD_METHOD: return jitAux<OP_LOAD_METHOD>(vm, f, sp, operand);
        case OP_LOAD_METHOD_SOFT: return jitAux<OP_LOAD_METHOD_SOFT>(vm, f, sp, operand);
        case OP_LOAD_INDEX: return jitAux<OP_LOAD_INDEX>(vm, f, sp, operand);
        case OP_STORE_INDEX: return jitAux<OP_STORE_INDEX>(vm, f, sp, operand);
        case OP_LOAD_CELL: return jitAux<OP_LOAD_CELL>(vm, f, sp, operand);
        case OP_STORE_CELL: return jitAux<OP_STORE_CELL>(vm, f, sp, operand);
        case OP_LOAD_DEREF: return jitAux<OP_LOAD_DEREF>(vm, f, sp, operand);
        case OP_STORE_DEREF: return jitAux<OP_STORE_DEREF>(vm, f, sp, operand);
        case OP_GET_ITER: return jitAux<OP_GET_ITER>(vm, f, sp, operand);
        case OP_BUILD_LIST: return jitAux<OP_BUILD_LIST>(vm, f, sp, operand);
        case OP_BUILD_TUPLE: return jitAux<OP_BUILD_TUPLE>(vm, f, sp, operand);
        case OP_BUILD_SET: return jitAux<OP_BUILD_SET>(vm, f, sp, operand);
        case OP_BUILD_DICT: return jitAux<OP_BUILD_DICT>(vm, f, sp, operand);
        case OP_UNPACK_SEQUENCE: return jitAux<OP_UNPACK_SEQUENCE>(vm, f, sp, operand);
        case OP_MAKE_FUNCTION: return jitAux<OP_MAKE_FUNCTION>(vm, f, sp, operand);
        case OP_DUP2: return jitAux<OP_DUP2>(vm, f, sp, operand);
        case OP_DELETE_INDEX: return jitAux<OP_DELETE_INDEX>(vm, f, sp, operand);
        case OP_DELETE_ATTR: return jitAux<OP_DELETE_ATTR>(vm, f, sp, operand);
        default:
            g_jitError = "内部错误：JIT 不支持的辅助指令";
            return -1;
    }
}

// for 循环迭代：返回 (newsp << 1) | hasMore；-1 表示出错
extern "C" JitWord lax_jit_for_iter(VM* vm, Frame* f, JitWord sp) {
    // 热路径：list/tuple/range 的迭代器直接读写定长栈槽与 IteratorObj 字段，
    // 跳过 opForIter / iterNext 的通用分派（list 推导式与 for 循环每次
    // 迭代都要走一遍）。其余迭代器类型（str/dict/set/generator/map/…）
    // 仍落到原来的通用实现，语义只有一份。
    const int64_t spN = sp / 16;
    const size_t cap = f->stack.size();
    if (sp >= 0 && spN > 0 && (size_t)spN <= cap) {
        Value& itv = f->stack[(size_t)spN - 1];
        if (itv.tag == TAG_OBJ && itv.u.obj->type == ObjType::Iterator) {
            auto* it = static_cast<IteratorObj*>(itv.u.obj);
            if (it->kind == IteratorObj::ListIt && it->src.tag == TAG_OBJ) {
                Obj* src = it->src.u.obj;
                if (src->type == ObjType::List) {
                    auto& items = static_cast<ListObj*>(src)->items;
                    if (it->index < items.size()) {
                        if ((size_t)spN < cap) {
                            f->stack[(size_t)spN] = items[it->index++];
                            return (((JitWord)spN + 1) * 16 << 1) | 1;
                        }
                    } else {
                        f->stack[(size_t)spN - 1] = Value();
                        return ((JitWord)spN - 1) * 16 << 1;
                    }
                } else if (src->type == ObjType::Tuple) {
                    auto& items = static_cast<TupleObj*>(src)->items;
                    if (it->index < items.size()) {
                        if ((size_t)spN < cap) {
                            f->stack[(size_t)spN] = items[it->index++];
                            return (((JitWord)spN + 1) * 16 << 1) | 1;
                        }
                    } else {
                        f->stack[(size_t)spN - 1] = Value();
                        return ((JitWord)spN - 1) * 16 << 1;
                    }
                }
            } else if (it->kind == IteratorObj::RangeIt && it->src.tag == TAG_OBJ &&
                       it->src.u.obj->type == ObjType::Range) {
                auto* r = static_cast<RangeObj*>(it->src.u.obj);
                int64_t cur = r->start + (int64_t)it->index * r->step;
                bool inRange = r->step > 0 ? cur < r->stop
                              : (r->step < 0 ? cur > r->stop : false);
                if (inRange) {
                    if ((size_t)spN < cap) {
                        it->index++;
                        f->stack[(size_t)spN] = Value(cur);
                        return (((JitWord)spN + 1) * 16 << 1) | 1;
                    }
                } else {
                    f->stack[(size_t)spN - 1] = Value();
                    return ((JitWord)spN - 1) * 16 << 1;
                }
            }
        }
    }
    try {
        if (spN < 0 || (size_t)spN > cap) { g_jitError = "内部错误：值栈溢出"; return -1; }
        SpScope scope(f, spN);
        const bool more = vm->opForIter(*f);
        if ((size_t)f->spHint > cap) { g_jitError = "内部错误：值栈溢出"; return -1; }
        return (((int64_t)f->spHint * 16) << 1) | (more ? 1 : 0);
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

// cell / 闭包自由变量读写：闭包热路径（每次调用都读/写外层变量）直接
// 操作定长栈槽与 CellObj，省掉 lax_jit_op 的 switch 与 SpScope。
extern "C" JitWord lax_jit_load_deref(VM*, Frame* f, JitWord sp, JitWord idx) {
    const size_t n = (size_t)(sp / 16);
    const size_t dsz = f->extDerefs ? (size_t)f->fn->n_free : f->derefs.size();
    Value* darr = f->extDerefs ? f->extDerefs : (f->derefs.empty() ? nullptr : f->derefs.data());
    if (sp < 0 || n >= f->stack.size()) { g_jitError = "内部错误：值栈溢出"; return -1; }
    if ((size_t)idx >= dsz || !darr) { g_jitError = "内部错误：自由变量越界"; return -1; }
    const Value& c = darr[(size_t)idx];
    const Value& val = (c.tag == TAG_OBJ && c.u.obj->type == ObjType::Cell)
                           ? static_cast<CellObj*>(c.u.obj)->v : c;
    f->stack[n] = val;
    return (JitWord)((n + 1) * 16);
}
extern "C" JitWord lax_jit_store_deref(VM*, Frame* f, JitWord sp, JitWord idx) {
    const size_t n = (size_t)(sp / 16);
    const size_t dsz = f->extDerefs ? (size_t)f->fn->n_free : f->derefs.size();
    Value* darr = f->extDerefs ? f->extDerefs : (f->derefs.empty() ? nullptr : f->derefs.data());
    if (sp < 0 || n == 0 || n > f->stack.size()) { g_jitError = "内部错误：栈下溢"; return -1; }
    if ((size_t)idx >= dsz || !darr) { g_jitError = "内部错误：自由变量越界"; return -1; }
    Value v = std::move(f->stack[n - 1]);
    Value& c = darr[(size_t)idx];
    if (c.tag == TAG_OBJ && c.u.obj->type == ObjType::Cell)
        static_cast<CellObj*>(c.u.obj)->v = std::move(v);
    else
        c = std::move(v);
    return (JitWord)((n - 1) * 16);
}
extern "C" JitWord lax_jit_load_cell(VM*, Frame* f, JitWord sp, JitWord idx) {
    const size_t n = (size_t)(sp / 16);
    if (sp < 0 || n >= f->stack.size()) { g_jitError = "内部错误：值栈溢出"; return -1; }
    if ((size_t)idx >= f->cells.size()) { g_jitError = "内部错误：cell 越界"; return -1; }
    const Value& c = f->cells[(size_t)idx];
    const Value& val = (c.tag == TAG_OBJ && c.u.obj->type == ObjType::Cell)
                           ? static_cast<CellObj*>(c.u.obj)->v : c;
    f->stack[n] = val;
    return (JitWord)((n + 1) * 16);
}
extern "C" JitWord lax_jit_store_cell(VM*, Frame* f, JitWord sp, JitWord idx) {
    const size_t n = (size_t)(sp / 16);
    if (sp < 0 || n == 0 || n > f->stack.size()) { g_jitError = "内部错误：栈下溢"; return -1; }
    if ((size_t)idx >= f->cells.size()) { g_jitError = "内部错误：cell 越界"; return -1; }
    Value v = std::move(f->stack[n - 1]);
    Value& c = f->cells[(size_t)idx];
    if (c.tag == TAG_OBJ && c.u.obj->type == ObjType::Cell)
        static_cast<CellObj*>(c.u.obj)->v = std::move(v);
    else
        c = std::move(v);
    return (JitWord)((n - 1) * 16);
}

// 丢弃栈顶槽（`and`/`or` 未走分支时）
extern "C" void lax_jit_drop(Value* v) { *v = Value(); }

extern "C" const char* jitLastError() { return g_jitError.c_str(); }

void jitReportRaised(const Value& exc, const std::string& text) {
    g_jitRaised = exc;
    g_jitError = text;
}
void jitReportError(const std::string& text) { g_jitError = text; }

bool jitHasRaised() { return !g_jitRaised.isNone(); }
void jitTakeRaised(Value* out) {
    *out = std::move(g_jitRaised);
    g_jitRaised = Value();
}

namespace {
// 把已命中的 handler c 提交到 JIT 帧：值栈回滚到 base、设置 curExc 并把 exc 放在 stack[base]。
static void jitCommitHandler(Frame* f, const JitExcCand& c, const Value& exc, int curD) noexcept {
    const size_t cap = f->stack.size();
    const size_t base = c.base;
    const size_t end = (size_t)(curD > 0 ? curD : 0) < cap ? (size_t)(curD > 0 ? curD : 0) : cap;
    for (size_t j = base; j < end; j++) f->stack[j] = Value();
    f->curExc = exc;
    f->stack[base] = exc;
    f->insnIp = c.targetIp;
    f->ip = c.targetIp;
}

// 按 desc 候选顺序（内层→外层）找第一个类型匹配的 handler；找到返回下标（并把 exc 写入 handler 槽）。
static JitWord jitFindHandler(Frame* f, const JitExcDesc* d, const Value& exc, int curD) noexcept {
    if (curD < 0) return -1;
    const IRProgram* p = VM::prog;
    for (uint32_t k = 0; k < d->count; k++) {
        const JitExcCand& c = d->cands[k];
        if (c.typeIdx != UINT32_MAX) {
            if (!p || c.typeIdx >= p->names.size() ||
                !excTypeMatch(exc, p->names[c.typeIdx]))
                continue;
        }
        if ((size_t)c.base >= f->stack.size()) return -1;
        jitCommitHandler(f, c, exc, curD);
        return (JitWord)k;
    }
    return -1;
}
}   // namespace

extern "C" JitWord lax_jit_catch_err(VM* vm, Frame* f, JitWord descPtr, JitWord curD) {
    (void)vm;
    const JitExcDesc* d = (const JitExcDesc*)(uintptr_t)descPtr;
    if (!d || curD < 0) return -1;
    if (!g_jitRaised.isNone()) {
        const Value exc = g_jitRaised;   // 借用拷贝，未命中时原槽保留不动
        JitWord k = jitFindHandler(f, d, exc, (int)curD);
        if (k < 0) return -1;
        g_jitRaised = Value();
        g_jitError.clear();
        VM::lastBacktrace.clear();   // 本帧已就地接住：与解释器 dispatchException 成功分支一致
        return k;
    }
    // 普通 RuntimeError 文本（g_jitError）：先转 ExceptionObj 尝试匹配；未命中保持原文本原样外抛
    const std::string saved = g_jitError;
    try {
        const Value exc = runtimeErrorToException(RuntimeError(saved));
        JitWord k = jitFindHandler(f, d, exc, (int)curD);
        if (k < 0) return -1;
        g_jitError.clear();
        VM::lastBacktrace.clear();
        return k;
    } catch (...) {
        g_jitError = saved;
        return -1;
    }
}

extern "C" JitWord lax_jit_raise_val(VM* vm, Frame* f, JitWord descPtr, JitWord curD) {
    (void)vm;
    const JitExcDesc* d = (const JitExcDesc*)(uintptr_t)descPtr;
    if (!d || curD < 0 || f->stack.size() < (size_t)curD) return -1;
    f->ip = d->ipOff + 1;
    f->insnIp = d->ipOff;
    std::string plainFallback;   // 非空：若本帧无 handler 接住，应按 RuntimeError 原文本外抛
    Value exc;
    try {
        if (d->mode == 0) {
            if (curD < 1) throw RuntimeError("内部错误：值栈下溢(raise)");
            exc = std::move(f->stack[(size_t)curD - 1]);   // 先移出栈顶槽（槽 tag 已置 NONE）
            if (!exc.isObj() || exc.u.obj->type != ObjType::ExceptionObj)
                exc = normalizeExceptionValue(exc);
        } else {
            exc = f->curExc;
            if (exc.isNone()) {
                plainFallback = "RuntimeError: 没有活动的异常可重新抛出";
                exc = runtimeErrorToException(RuntimeError(plainFallback));
            }
        }
    } catch (RaisedException& re) {
        exc = re.exc;
    } catch (RuntimeError& e) {
        plainFallback = e.what();
        exc = runtimeErrorToException(e);
    }
    JitWord k = jitFindHandler(f, d, exc, (int)curD);
    if (k >= 0) { VM::lastBacktrace.clear(); return k; }
    if (!plainFallback.empty()) {
        g_jitRaised = Value();
        g_jitError = plainFallback;
        return -1;
    }
    jitStoreRaisedError(exc, exceptionToString(exc));
    return -1;
}

extern "C" JitWord lax_jit_exc_match(VM* vm, Frame* f, JitWord sp, JitWord unused) {
    (void)unused;
    const int64_t sn = sp / 16;
    if (sp < 0 || sn < 2 || (size_t)sn > f->stack.size()) {
        g_jitError = "内部错误：栈下溢(EXC_MATCH)";
        return -1;
    }
    const size_t n = (size_t)sn;
    const Value& cv = f->stack[n - 1];
    const Value& ev = f->stack[n - 2];
    try {
        bool m;
        if (cv.isObj() && cv.u.obj->type == ObjType::Class &&
            cv.as<ClassObj>()->isException &&
            ev.isObj() && ev.u.obj->type == ObjType::ExceptionObj) {
            m = excTypeMatch(ev, cv.as<ClassObj>()->name);
        } else {
            m = isInstanceValue(*vm, ev, cv);
        }
        f->stack[n - 2] = Value(m);
        f->stack[n - 1] = Value();
        return (JitWord)((n - 1) * 16);
    } catch (RaisedException& e) {
        jitCatchRaised(e);
        return -1;
    } catch (XError& e) {
        g_jitError = e.what();
        return -1;
    }
}

extern "C" int lax_jit_concat_str(Value* a, Value* b) {
    if (a->tag != TAG_OBJ || b->tag != TAG_OBJ ||
        a->u.obj->type != ObjType::Str || b->u.obj->type != ObjType::Str)
        return 2;
    try {
        const std::string& sa = static_cast<StrObj*>(a->u.obj)->s;
        const std::string& sb = static_cast<StrObj*>(b->u.obj)->s;
        auto* ns = new StrObj(std::string());
        ns->s.reserve(sa.size() + sb.size());
        ns->s.append(sa.data(), sa.size());
        ns->s.append(sb.data(), sb.size());
        *a = Value(ns);
        *b = Value();
        return 0;
    } catch (XError& e) {
        g_jitError = e.what();
        return 1;
    } catch (const std::exception& e) {
        g_jitError = e.what();
        return 1;
    }
}


// ---------------------------------------------------------------- 支持的指令子集
// 调试用：LAX_JIT_DENY=OP_XXX,OP_YYY 让这些指令不进 JIT（用于二分定位）
static bool jitDenied(uint8_t op) {
    static const char* deny = getenv("LAX_JIT_DENY");
    if (!deny) return false;
    std::string want = opName(op);
    std::string list = deny;
    size_t p = 0;
    while (p <= list.size()) {
        size_t q = list.find(',', p);
        std::string tok = list.substr(p, q == std::string::npos ? std::string::npos : q - p);
        if (tok == want) return true;
        if (q == std::string::npos) break;
        p = q + 1;
    }
    return false;
}

// 静态「可能读取未绑定局部」判定（用于把这类函数留在解释器里）。
//
// 解释器把未赋值的局部槽初始化为 TAG_UNBOUND，读取时抛 UnboundLocalError；
// JIT 的 pushLocal 是直接搬 16 字节槽位的内联快路径，不检查哨兵。若把
// 「某条路径上读到尚未赋值的局部」的函数编进 JIT，就会绕过该诊断。这里用
// 字节码级必达赋值分析（交集数据流）保守判定：任一可达 LOAD_LOCAL 不保证
// 已赋值 → 不参与 JIT。
static bool fnMayReadUnboundLocal(const IRFunc& fn) {
    const auto& code = fn.code;
    const size_t nLoc = (size_t)fn.n_locals;
    if (nLoc <= (size_t)fn.n_params || code.empty()) return false;

    struct Ins { size_t ip; DecodedInsn d; };
    std::vector<Ins> ins;
    std::unordered_map<size_t, size_t> ipToIdx;
    for (size_t ip = 0; ip < code.size();) {
        DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
        if (d.op == OP__COUNT || d.length == 0) break;
        ipToIdx[ip] = ins.size();
        ins.push_back({ip, d});
        ip += d.length;
    }
    const size_t n = ins.size();
    if (n == 0) return false;

    struct Edge { size_t to; bool exc; };
    std::vector<std::vector<Edge>> succ(n);
    auto addEdge = [&](size_t from, size_t to, bool exc) {
        auto it = ipToIdx.find(to);
        if (it == ipToIdx.end()) return;
        for (auto& e : succ[from])
            if (e.to == it->second && e.exc == exc) return;
        succ[from].push_back({it->second, exc});
    };
    for (size_t i = 0; i < n; i++) {
        const auto& in = ins[i];
        size_t next = in.ip + in.d.length;
        auto target = [&]() -> size_t {
            int64_t t = (int64_t)next + (int64_t)in.d.i32a;
            return t < 0 ? (size_t)-1 : (size_t)t;
        };
        switch (in.d.op) {
            case OP_JUMP:
                addEdge(i, target(), false);
                break;
            case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
            case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP:
            case OP_FOR_ITER:
                addEdge(i, target(), false);
                addEdge(i, next, false);
                break;
            case OP_RETURN: case OP_RAISE: case OP_RERAISE: case OP_HALT:
                break;
            default:
                addEdge(i, next, false);
                break;
        }
    }
    for (const auto& e : fn.excTable) {
        for (size_t i = 0; i < n; i++) {
            if (ins[i].ip >= e.start && ins[i].ip < e.end)
                addEdge(i, e.target, true);
        }
    }

    std::vector<uint8_t> reach(n, 0);
    std::vector<size_t> work;
    reach[0] = 1;
    work.push_back(0);
    while (!work.empty()) {
        size_t u = work.back();
        work.pop_back();
        for (auto& e : succ[u])
            if (!reach[e.to]) { reach[e.to] = 1; work.push_back(e.to); }
    }

    const size_t words = (nLoc + 63) / 64;
    std::vector<std::vector<uint64_t>> in(n, std::vector<uint64_t>(words, ~0ULL));
    auto clearBit = [](std::vector<uint64_t>& b, size_t i) {
        b[i >> 6] &= ~((uint64_t)1 << (i & 63));
    };
    auto setBit = [](std::vector<uint64_t>& b, size_t i) {
        b[i >> 6] |= (uint64_t)1 << (i & 63);
    };
    auto hasBit = [](const std::vector<uint64_t>& b, size_t i) {
        return (b[i >> 6] >> (i & 63)) & 1u;
    };
    // 入口：仅形参槽已绑定
    in[0].assign(words, 0);
    for (size_t i = 0; i < (size_t)fn.n_params && i < nLoc; i++) setBit(in[0], i);

    auto outOf = [&](size_t i) {
        std::vector<uint64_t> out = in[i];
        const auto& d = ins[i].d;
        if (d.op == OP_STORE_LOCAL && (size_t)d.u16a < nLoc) setBit(out, d.u16a);
        else if (d.op == OP_DELETE_LOCAL && (size_t)d.u16a < nLoc) clearBit(out, d.u16a);
        return out;
    };
    bool changed = true;
    int rounds = 0;
    while (changed && rounds < 1000) {
        changed = false;
        ++rounds;
        for (size_t u = 0; u < n; u++) {
            if (!reach[u]) continue;
            std::vector<uint64_t> out = outOf(u);
            for (auto& e : succ[u]) {
                if (e.to == 0 || !reach[e.to]) continue;
                const auto& src = e.exc ? in[u] : out;
                auto& dst = in[e.to];
                for (size_t w = 0; w < words; w++) {
                    uint64_t nv = dst[w] & src[w];
                    if (nv != dst[w]) { dst[w] = nv; changed = true; }
                }
            }
        }
    }
    if (changed) return true;   // 未收敛（异常复杂 CFG）→ 保守不编 JIT
    for (size_t i = 0; i < n; i++) {
        if (!reach[i] || ins[i].d.op != OP_LOAD_LOCAL) continue;
        size_t idx = ins[i].d.u16a;
        if (idx >= nLoc) continue;
        if (idx < (size_t)fn.n_params) continue;
        if (!hasBit(in[i], idx)) return true;
    }
    return false;
}

bool jitSupports(const IRFunc& fn) {
    if (fnMayReadUnboundLocal(fn)) return false;
    const auto& code = fn.code;
    size_t ip = 0;
    while (ip < code.size()) {
        DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
        if (d.op == OP__COUNT) return false;
        if (jitDenied(d.op)) return false;
        switch (d.op) {
            case OP_PUSH_CONST: {
                if (d.u32a == UINT32_MAX) return false;
                break;
            }
            case OP_LOAD_LOCAL:
            case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL:
            case OP_POP: case OP_DUP:
            case OP_BINARY_ADD: case OP_BINARY_SUB: case OP_BINARY_MUL:
            case OP_BINARY_DIV: case OP_BINARY_MOD: case OP_BINARY_FLOORDIV:
            case OP_BINARY_LSHIFT: case OP_BINARY_RSHIFT:
            case OP_BINARY_BAND: case OP_BINARY_BOR: case OP_BINARY_BXOR:
            case OP_BINARY_POW:
            case OP_COMPARE_EQ: case OP_COMPARE_NE:
            case OP_COMPARE_LT: case OP_COMPARE_LE:
            case OP_COMPARE_GT: case OP_COMPARE_GE:
            case OP_COMPARE_IS: case OP_COMPARE_IS_NOT:
            case OP_COMPARE_IN: case OP_COMPARE_NOT_IN:
            case OP_UNARY_NEG: case OP_UNARY_POS: case OP_UNARY_NOT:
            case OP_STORE_LOCAL:
            case OP_NOP:
            // 以下走"通用辅助指令"：属性/下标/cell/容器/解包/迭代，
            // 每一步都调 VM::opXxx（解释器同一份语义），不会与解释器漂移。
            case OP_LOAD_ATTR: case OP_STORE_ATTR: case OP_LOAD_METHOD:
            case OP_LOAD_METHOD_SOFT:
            case OP_LOAD_INDEX: case OP_STORE_INDEX:
            case OP_LOAD_CELL: case OP_STORE_CELL:
            case OP_LOAD_DEREF: case OP_STORE_DEREF:
            case OP_GET_ITER: case OP_FOR_ITER:
            case OP_BUILD_LIST: case OP_BUILD_TUPLE:
            case OP_BUILD_SET: case OP_BUILD_DICT:
            case OP_UNPACK_SEQUENCE:
            case OP_MAKE_FUNCTION:
            case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP:
            case OP_DUP2: case OP_DELETE_INDEX: case OP_DELETE_ATTR:
            // 异常处理：PUSH_TRY/POP_TRY 在编译期按 excTable 区间静态解析，机器码零指令；
            // RAISE/RERAISE/EXC_MATCH 与 try 内助手错误均由本帧静态候选表分发。
            case OP_PUSH_TRY: case OP_POP_TRY:
            case OP_RAISE: case OP_RERAISE: case OP_EXC_MATCH:
                break;
            // 函数调用。CALL_EXPAND 会按可迭代对象展开参数，实际个数运行期
            // 才确定，栈上界无法静态计算 → 不进入 JIT（留给解释器）。
            // 32 位目标：JIT 调用助手与嵌套帧的交互在 32 位 ABI 下尚未验证可靠，
            // 保守起见含调用的函数全部交给解释器（纯算术/循环函数仍可 JIT 加速）。
            case OP_CALL: case OP_CALL_METHOD: case OP_CALL_EXPAND:
                if (sizeof(void*) < 8) return false;
                break;
            case OP_JUMP: case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
            case OP_RETURN:
                break;
            default:
                if (getenv("LAX_JIT_STATS"))
                    fprintf(stderr, "[jit] %s 含不支持的指令 %s\n",
                            fn.name.c_str(), opName(d.op));
                return false;
        }
        ip += d.length;
    }
    return true;
}

// 函数体内是否含有"向后跳转"（即循环）。
//
// 为什么需要这个判断：
// 热点阈值只统计**调用次数**，于是 `main` 里只调用一次、但内部跑五百万次
// 循环的函数永远不会被编译 —— 而这恰恰是最该 JIT 的形状。
// 含循环的函数在首次调用时就编译（编译一次约几十微秒，远小于循环收益）。
static bool hasLoop(const IRFunc& fn) {
    const auto& code = fn.code;
    size_t ip = 0;
    while (ip < code.size()) {
        DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
        if (d.op == OP__COUNT) break;
        // for 循环编译成 FOR_ITER（跳转目标是出口，方向向前），
        // 只看 JUMP/IF 的话「只含 for 的热点函数」永远判不出循环，
        // 于是首调不编译、永远走解释器。
        if (d.op == OP_FOR_ITER) return true;
        if (d.op == OP_JUMP || d.op == OP_JUMP_IF_FALSE || d.op == OP_JUMP_IF_TRUE) {
            // 目标偏移 <= 当前偏移 → 向后跳（循环）
            int64_t target = (int64_t)ip + (int64_t)d.length + (int64_t)d.i32a;
            if (target <= (int64_t)ip) return true;
        }
        ip += d.length;
    }
    return false;
}

// ---------------------------------------------------------------- 栈深计算
// 沿控制流做数据流分析求"最大栈深"（JIT 用它预留 frame->stack 的槽位）。
// 早先的实现只是线性累加，遇到分支/循环就会低估，助手一 push_back 就可能让
// vector 重新分配、JIT 缓存的 R_STACK 变悬空指针 —— 这里按 CFG 正确求解。
static int insnStackEffect(const DecodedInsn& d, const uint8_t* code, size_t ip) {
    switch (d.op) {
        case OP_PUSH_CONST: case OP_LOAD_LOCAL: case OP_LOAD_GLOBAL:
        case OP_LOAD_CELL: case OP_LOAD_DEREF:
            return 1;
        case OP_DUP: return 1;
        case OP_DUP2: return 2;
        case OP_STORE_GLOBAL: case OP_STORE_LOCAL:
        case OP_STORE_CELL: case OP_STORE_DEREF:
        case OP_POP: case OP_RETURN:
            return -1;
        case OP_DELETE_LOCAL: case OP_RESET_CELL:
            return 0;
        case OP_MAKE_CONCEPT: return 1;
        case OP_IMPORT_STAR: return 0;
        case OP_BINARY_ADD: case OP_BINARY_SUB: case OP_BINARY_MUL:
        case OP_BINARY_DIV: case OP_BINARY_MOD: case OP_BINARY_FLOORDIV:
        case OP_BINARY_LSHIFT: case OP_BINARY_RSHIFT:
        case OP_BINARY_BAND: case OP_BINARY_BOR: case OP_BINARY_BXOR:
        case OP_BINARY_POW:
            return -1;
        case OP_COMPARE_EQ: case OP_COMPARE_NE:
        case OP_COMPARE_LT: case OP_COMPARE_LE:
        case OP_COMPARE_GT: case OP_COMPARE_GE:
        case OP_COMPARE_IS: case OP_COMPARE_IS_NOT:
        case OP_COMPARE_IN: case OP_COMPARE_NOT_IN:
            return -1;
        case OP_EXC_MATCH: return -1;           // exc, cls → bool
        case OP_SET_ATTRS:                       // target, [field], n*(name, value) → 无
            return -1 - (d.u8a == 1 ? 1 : 0) - 2 * (int)d.u16a;
        case OP_RAISE: return -1;               // 终结指令（无 fall-through，后继走 handler 边）
        case OP_RERAISE: case OP_PUSH_TRY: case OP_POP_TRY: return 0;
        case OP_UNARY_NEG: case OP_UNARY_POS: case OP_UNARY_NOT:
            return 0;
        case OP_LOAD_ATTR: return 0;
        case OP_IMPORT_KIND: return 0;
        case OP_IMPORT_KIND_STAR: return -1;
        case OP_STORE_ATTR: return -2;
        case OP_LOAD_METHOD: return 1;         // obj → (func, self)
        case OP_LOAD_METHOD_SOFT: return 1;    // UFCS：方法优先，全局函数兜底
        case OP_LOAD_INDEX: return -1;
        case OP_STORE_INDEX: return -3;
        case OP_DELETE_INDEX: return -2;
        case OP_DELETE_ATTR: return -1;
        case OP_GET_ITER: return 0;
        case OP_FOR_ITER: return 1;            // 取到值时 +1（跳转边单独处理）
        case OP_BUILD_LIST: case OP_BUILD_TUPLE: case OP_BUILD_SET:
            return 1 - (int)d.u16a;
        case OP_BUILD_DICT:
            return 1 - 2 * (int)d.u16a;
        case OP_BUILD_SLICE: return -2;
        case OP_UNPACK_SEQUENCE: return (int)d.u16a - 1;
        case OP_MAKE_FUNCTION:                    // 弹出 nDefaults 个默认值，压入闭包
            return 1 - (int)(uint16_t)(code[ip + 5] | (code[ip + 6] << 8));
        case OP_CALL: case OP_CALL_METHOD: {
            int extra = (d.op == OP_CALL_METHOD) ? 2 : 1;
            return -(int)d.u16a - (int)d.u16b - extra + 1;
        }
        case OP_CALL_EXPAND: return -(int)d.u16a - (int)d.u16b - 1;   // 保守估计
        case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
        case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP:
            return -1;
        case OP_JUMP: return 0;
        default: return 0;
    }
}

static int computeMaxStack(const IRFunc& fn) {
    const auto& code = fn.code;
    const int UNSEEN = -2147483647 - 1;
    std::vector<int> depth(code.size() + 1, UNSEEN);
    depth[0] = 0;
    std::vector<size_t> work{0};
    int maxDepth = 0;
    auto drain = [&]() {
        while (!work.empty()) {
            size_t ip = work.back();
            work.pop_back();
            int cur = depth[ip];              // 该入口处的栈深
            while (ip < code.size()) {
                DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
                if (d.op == OP__COUNT) break;
                int after = cur + insnStackEffect(d, code.data(), ip);
                if (after < 0) after = 0;
                if (after > maxDepth) maxDepth = after;
                size_t fall = ip + d.length;
                bool isCond = (d.op == OP_JUMP_IF_FALSE || d.op == OP_JUMP_IF_TRUE ||
                               d.op == OP_JUMP_IF_FALSE_OR_POP || d.op == OP_JUMP_IF_TRUE_OR_POP ||
                               d.op == OP_FOR_ITER);
                if (isCond) {
                    size_t tgt = fall + (size_t)d.i32a;
                    int tgtDepth = after;
                    if (d.op == OP_FOR_ITER) tgtDepth = cur - 1;   // 退出边：迭代器已弹出
                    if (d.op == OP_JUMP_IF_FALSE_OR_POP || d.op == OP_JUMP_IF_TRUE_OR_POP)
                        tgtDepth = cur;                            // 分支边：保留栈顶值
                    if (tgtDepth < 0) tgtDepth = 0;
                    if (tgt < depth.size() && (depth[tgt] == UNSEEN || tgtDepth > depth[tgt])) {
                        depth[tgt] = tgtDepth;
                        work.push_back(tgt);
                    }
                } else if (d.op == OP_RETURN || d.op == OP_RAISE || d.op == OP_RERAISE) {
                    break;                                          // 终结指令：无 fall-through 后继
                } else if (d.op == OP_JUMP) {
                    size_t tgt = fall + (size_t)d.i32a;
                    if (tgt < depth.size() && (depth[tgt] == UNSEEN || after > depth[tgt])) {
                        depth[tgt] = after;
                        work.push_back(tgt);
                    }
                    break;
                }
                // 顺序执行：继续沿 fall 走
                ip = fall;
                cur = after;
                if (ip < depth.size() && depth[ip] != UNSEEN && cur <= depth[ip]) break;
                if (ip < depth.size()) depth[ip] = cur;
            }
        }
    };
    drain();
    // 异常边：handler 入口栈深 = 对应 PUSH_TRY（e.start）处的栈深 + 1（dispatch 压入 exc）。
    for (int pass = 0; pass < 4 && !fn.excTable.empty(); pass++) {
        bool changed = false;
        for (const auto& e : fn.excTable) {
            if (e.start >= depth.size() || depth[e.start] == UNSEEN) continue;
            const int hd = depth[e.start] + 1;
            if (e.target < depth.size() &&
                (depth[e.target] == UNSEEN || hd > depth[e.target])) {
                depth[e.target] = hd;
                work.push_back(e.target);
                changed = true;
            }
        }
        if (!changed) break;
        drain();
    }
    drain();
    return maxDepth + 8;   // 余量
}

size_t JitEngine::exactMaxStack(const IRFunc* fn) { return computeMaxStack(*fn) - 8; }

// 计算每条字节码指令入口处的精确栈深（不可达字节位置为 -1）。
// 合法栈式字节码在同一指令的所有前驱边栈深一致，因此可直接下发给后端
// 折叠槽寻址；未知（-1）时后端退回动态 R_SP。
static std::vector<int> computeStackDepths(const IRFunc& fn) {
    const auto& code = fn.code;
    std::vector<int> depth(code.size() + 1, -1);
    depth[0] = 0;
    std::vector<size_t> work{0};
    auto drain = [&]() {
        while (!work.empty()) {
            size_t ip = work.back();
            work.pop_back();
            int cur = depth[ip];
            while (ip < code.size()) {
                DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
                if (d.op == OP__COUNT) break;
                int after = cur + insnStackEffect(d, code.data(), ip);
                if (after < 0) after = 0;
                size_t fall = ip + d.length;
                bool isCond = (d.op == OP_JUMP_IF_FALSE || d.op == OP_JUMP_IF_TRUE ||
                               d.op == OP_JUMP_IF_FALSE_OR_POP || d.op == OP_JUMP_IF_TRUE_OR_POP ||
                               d.op == OP_FOR_ITER);
                auto visit = [&](size_t tgt, int tdepth) {
                    if (tdepth < 0 || tdepth > 4096) return;
                    if (tgt < depth.size() && depth[tgt] == -1) {
                        depth[tgt] = tdepth;
                        work.push_back(tgt);
                    }
                };
                if (isCond) {
                    int tgtDepth = after;
                    if (d.op == OP_FOR_ITER) tgtDepth = cur - 1;
                    if (d.op == OP_JUMP_IF_FALSE_OR_POP || d.op == OP_JUMP_IF_TRUE_OR_POP) tgtDepth = cur;
                    visit(fall + (size_t)d.i32a, tgtDepth);
                    visit(fall, after);
                } else if (d.op == OP_RETURN) {
                    visit(fall, 0);
                    break;
                } else if (d.op == OP_RAISE || d.op == OP_RERAISE) {
                    break;              // 无 fall-through（handler 目标由下方异常边播种）
                } else if (d.op == OP_JUMP) {
                    visit(fall + (size_t)d.i32a, after);
                    break;
                }
                ip = fall;
                cur = after;
                if (ip < depth.size() && depth[ip] != -1) break;
                if (ip < depth.size()) depth[ip] = cur;
            }
        }
    };
    drain();
    // 异常边：handler 入口栈深 = e.start 处栈深 + 1（与其余可达路径汇合；合法栈式代码各边一致）。
    for (const auto& e : fn.excTable) {
        if (e.start >= depth.size() || depth[e.start] < 0) continue;
        const int hd = depth[e.start] + 1;
        if (e.target < depth.size() && depth[e.target] == -1) {
            depth[e.target] = hd;
            work.push_back(e.target);
        }
    }
    drain();
    return depth;
}

// ---------------------------------------------------------------- 编译
namespace {

// 把 IR 函数翻译成机器码。返回可执行代码指针（失败 nullptr）。
// 返回的指针由调用方（JitEngine）登记并最终释放。
JitFn translate(const IRFunc& fn, const std::vector<IRConst>* consts, size_t* stackNeed,
                JitAttrIC** icOut, JitGlobalIC** gicOut,
                JitMethodIC** micOut, size_t* micCountOut,
                std::vector<void*>* excDescOut = nullptr) {
    if (!jitSupports(fn)) return nullptr;
    // 属性 inline cache：一条属性指令一份，必须**先**全部分配好 —— 它们的地
    // 址会被编进机器码（作为立即数常量），之后不能再移动或重新分配。
    // 用 unique_ptr 持有，翻译失败时自动回收；成功时转交引擎。
    size_t nAttrIC = 0, nGlobalIC = 0, nMethodIC = 0;
    {
        const auto& code = fn.code;
        size_t ip = 0;
        while (ip < code.size()) {
            DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
            if (d.op == OP__COUNT) break;
            if (d.op == OP_LOAD_ATTR || d.op == OP_STORE_ATTR) nAttrIC++;
            else if (d.op == OP_LOAD_GLOBAL) nGlobalIC++;
            else if (d.op == OP_LOAD_METHOD) nMethodIC++;
            ip += d.length;
        }
    }
    std::unique_ptr<JitAttrIC[]> ics(nAttrIC ? new JitAttrIC[nAttrIC]() : nullptr);
    size_t icNext = 0;
    std::unique_ptr<JitGlobalIC[]> gics(nGlobalIC ? new JitGlobalIC[nGlobalIC]() : nullptr);
    size_t gicNext = 0;
    std::unique_ptr<JitMethodIC[]> mics(nMethodIC ? new JitMethodIC[nMethodIC]() : nullptr);
    size_t micNext = 0;
    if (consts) {
        // 只校验常量下标合法。字符串常量也走 JIT（由 lax_jit_op 建对象）：
        // 之前"含字符串常量就整函数放弃"这一条，等于把几乎所有真实代码
        // 挡在 JIT 外面（任何一条提示字符串、字典键都会命中）。
        const auto& code = fn.code;
        size_t ip = 0;
        while (ip < code.size()) {
            DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
            if (d.op == OP__COUNT) return nullptr;
            if (d.op == OP_PUSH_CONST && d.u32a >= consts->size()) return nullptr;
            ip += d.length;
        }
    }

    int maxStack = computeMaxStack(fn);
    std::vector<int> depthAt = computeStackDepths(fn);

    // 本帧静态异常候选描述块（变长 JitExcDesc，所有权在成功生成代码后移交 JitEngine）
    std::vector<std::unique_ptr<uint8_t[]>> descOwners;
    auto makeDesc = [&](uint32_t ipOff, const std::vector<JitExcCand>& cands,
                        uint32_t mode) -> JitExcDesc* {
        const size_t n = cands.size();
        const size_t bytes = sizeof(JitExcDesc) + (n ? (n - 1) * sizeof(JitExcCand) : 0);
        auto buf = std::make_unique<uint8_t[]>(bytes);
        auto* d = reinterpret_cast<JitExcDesc*>(buf.get());
        d->ipOff = ipOff;
        d->count = (uint32_t)n;
        d->mode = mode;
        d->pad = 0;
        for (size_t i = 0; i < n; i++) d->cands[i] = cands[i];
        descOwners.push_back(std::move(buf));
        return d;
    };
    // 某 ip 处的活动 handler（excTable 区间覆盖该 ip 且 handler 不在同一 ip），
    // 按 PUSH_TRY 顺序逆序（内层→外层）排列；首个裸 handler 之后的候选不可达直接裁剪。
    auto activeCandsAt = [&](uint32_t ipOff) -> std::vector<JitExcCand> {
        std::vector<size_t> idxs;
        for (size_t i = 0; i < fn.excTable.size(); i++) {
            const auto& e = fn.excTable[i];
            if (e.start <= ipOff && ipOff < e.end && e.target != ipOff)
                idxs.push_back(i);
        }
        std::sort(idxs.begin(), idxs.end(), [&](size_t a, size_t b) {
            if (fn.excTable[a].start != fn.excTable[b].start)
                return fn.excTable[a].start > fn.excTable[b].start;
            return a > b;   // 同 start 时后发射的 PUSH_TRY（更高 excTable 下标）更内层
        });
        std::vector<JitExcCand> out;
        for (size_t idx : idxs) {
            const auto& e = fn.excTable[idx];
            const int base = (e.start < depthAt.size()) ? depthAt[e.start] : -1;
            if (base < 0) continue;
            out.push_back({e.target, e.typeIdx, (uint32_t)base});
            if (e.typeIdx == UINT32_MAX) break;   // 裸 handler 必接住，外层不再可达
        }
        return out;
    };
    if (getenv("LAX_JIT_DUMP"))
        fprintf(stderr, "[jit] %s code=%zu maxStack=%d\n", fn.name.c_str(), fn.code.size(), maxStack);
    Assembler* a = createAssembler();
    if (!a) return nullptr;          // 该目标不支持 JIT（如 32 位平台）
    std::unique_ptr<Assembler> holder(a);
    a->prologue((maxStack + 1) * 16);

    // 跳转目标 → 标签
    std::unordered_map<size_t, size_t> ipLabel;   // ip → label id
    {
        const auto& code = fn.code;
        size_t ip = 0;
        std::vector<size_t> targets;
        while (ip < code.size()) {
            DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
            if (d.op == OP__COUNT) break;
            if (d.op == OP_JUMP || d.op == OP_JUMP_IF_FALSE || d.op == OP_JUMP_IF_TRUE ||
                d.op == OP_JUMP_IF_FALSE_OR_POP || d.op == OP_JUMP_IF_TRUE_OR_POP ||
                d.op == OP_FOR_ITER)
                targets.push_back(ip + d.length + d.i32a);
            ip += d.length;
        }
        for (const auto& e : fn.excTable) targets.push_back(e.target);
        for (size_t t : targets) {
            if (t < code.size()) ipLabel[t] = a->newLabel();
        }
        ipLabel[code.size()] = a->newLabel();   // 末尾
    }

    const auto& code = fn.code;
    size_t ip = 0;
    bool ok = true;
    while (ip < code.size()) {
        auto it = ipLabel.find(ip);
        if (it != ipLabel.end()) a->bind(it->second);
        a->setStackDepth(depthAt[ip]);

        // 本指令的错误出口：若被某个异常 handler 保护，跳到本指令专属的本帧捕获冷块，
        // 由冷块调用 lax_jit_catch_err 尝试就地分发；未命中再由冷块跳全局 a->errLabel 退出。
        size_t ipErrL = a->errLabel;
        if (depthAt[ip] >= 0 && !fn.excTable.empty()) {
            std::vector<JitExcCand> cands = activeCandsAt((uint32_t)ip);
            if (!cands.empty()) {
                JitExcDesc* desc = makeDesc((uint32_t)ip, cands, 2);
                std::vector<size_t> tlabels;
                tlabels.reserve(cands.size());
                for (const auto& c : cands) {
                    auto ti = ipLabel.find(c.targetIp);
                    if (ti == ipLabel.end()) { ok = false; break; }
                    tlabels.push_back(ti->second);
                }
                if (!ok) break;
                const size_t catchL = a->newLabel();
                ipErrL = catchL;
                a->deferCold([a, catchL, desc, curD = depthAt[ip], tlabels, ip]() {
                    a->bind(catchL);
                    a->excHelperJump((void*)&lax_jit_catch_err, (void*)desc, curD,
                                     tlabels, a->errLabel, (uint32_t)ip);
                });
            }
        }
        a->setErrTarget(ipErrL);

        DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
        if (d.op == OP__COUNT) { ok = false; break; }
        size_t advance = d.length;

        switch (d.op) {
            case OP_PUSH_CONST: {
                if (!consts) { ok = false; break; }
                const auto& c = (*consts)[d.u32a];
                if (c.type == KC_STR) {
                    a->setIp((uint32_t)(ip + 1));
                    a->auxCall((void*)&lax_jit_push_str_const, d.u32a,
                               (uint32_t)(ip + 1), ipErrL);
                }
                else if (c.type == KC_INT) a->pushConstInt(c.i);
                else if (c.type == KC_FLOAT) a->pushConstFloat(c.d);
                else if (c.type == KC_BOOL) a->pushConstBool(c.b);
                else if (c.type == KC_NONE) a->pushConstNone();
                else ok = false;
                break;
            }
            case OP_LOAD_LOCAL: a->pushLocal(d.u16a); break;
            case OP_LOAD_GLOBAL: {
                // 快路径：生成码内联「模块 + 页 + 位图」三连判定后直接取值；
                // 慢路径/IC 回填助手与 miss 落空共用同一个 doneL，错误直接跳全局 errLabel。
                JitGlobalIC* gic = nGlobalIC ? &gics[gicNext++] : nullptr;
                size_t doneL = a->newLabel();
                if (gic) {
                    gic->nameIdx = d.u32a;
                    size_t missL = a->newLabel();
                    a->loadGlobalIC(d.u32a, gic, missL, doneL);
                    a->bind(missL);
                    a->setStackDepth(depthAt[ip]);
                    a->auxCall((void*)&lax_jit_load_global_ic, (uint64_t)(uintptr_t)gic,
                               (uint32_t)(ip + 1), ipErrL);
                } else {
                    a->setIp((uint32_t)(ip + 1));
                    a->loadGlobal(d.u32a, ipErrL);
                }
                a->bind(doneL);
                a->setStackDepth(depthAt[ip] < 0 ? -1 : depthAt[ip] + 1);
                break;
            }
            case OP_STORE_GLOBAL: {
                a->setIp((uint32_t)(ip + 1));
                a->storeGlobal(d.u32a, ipErrL);
                a->setStackDepth(depthAt[ip] < 0 ? -1 : depthAt[ip] - 1);
                break;
            }
            case OP_STORE_LOCAL: a->storeLocal(d.u16a); break;
            case OP_POP: a->pop(); break;
            case OP_DUP: a->dup(); break;

            case OP_BINARY_ADD: case OP_BINARY_SUB: case OP_BINARY_MUL: {
                if (a->binaryArithFast(d.op, (uint32_t)(ip + 1))) break;
                [[fallthrough]];
            }
            case OP_BINARY_DIV: case OP_BINARY_MOD: case OP_BINARY_FLOORDIV:
            case OP_BINARY_LSHIFT: case OP_BINARY_RSHIFT:
            case OP_BINARY_BAND: case OP_BINARY_BOR: case OP_BINARY_BXOR:
            case OP_BINARY_POW: {
                if (a->supportsNative64()) {
                    size_t intL = a->newLabel(), floatL = a->newLabel();
                    size_t helperL = a->newLabel(), doneL = a->newLabel();
                    const int curD = depthAt[ip], afterD = (curD < 0 ? -1 : curD - 1);
                    a->binaryDispatch(d.op, intL, floatL, helperL);
                    a->bind(intL); a->setStackDepth(curD);
                    a->binaryIntOp(d.op, helperL); a->jump(doneL);
                    a->bind(floatL); a->setStackDepth(curD);
                    a->binaryFloatOp(d.op, helperL); a->jump(doneL);
                    a->bind(helperL); a->setStackDepth(curD);
                    a->setIp((uint32_t)(ip + 1)); a->binaryHelper(d.op);
                    a->bind(doneL); a->setStackDepth(afterD);
                } else {
                    // 32 位：寄存器无法承载 int64/double，直接走 C 助手
                    a->binaryHelper(d.op);
                }
                break;
            }
            case OP_COMPARE_EQ: case OP_COMPARE_NE:
            case OP_COMPARE_LT: case OP_COMPARE_LE:
            case OP_COMPARE_GT: case OP_COMPARE_GE: {
                // 融合紧随其后的条件跳转：不物化 TAG_BOOL 栈槽，直接按比较结果跳转
                size_t nextIp = ip + d.length;
                if (a->supportsNative64() && depthAt[ip] >= 2 && nextIp < code.size()) {
                    DecodedInsn nd = decodeInsn(code.data(), code.size(), nextIp);
                    if (nd.op == OP_JUMP_IF_FALSE || nd.op == OP_JUMP_IF_TRUE) {
                        auto lit = ipLabel.find(nextIp + nd.length + nd.i32a);
                        if (lit != ipLabel.end() &&
                            a->compareBranchFused(d.op, nd.op == OP_JUMP_IF_TRUE,
                                                  lit->second, (uint32_t)(ip + 1))) {
                            advance = nextIp + nd.length - ip;
                            break;
                        }
                    }
                }
                if (a->supportsNative64()) {
                    size_t intL = a->newLabel(), floatL = a->newLabel();
                    size_t helperL = a->newLabel(), doneL = a->newLabel();
                    const int curD = depthAt[ip], afterD = (curD < 0 ? -1 : curD - 1);
                    a->compareDispatch(d.op, intL, floatL, helperL);
                    a->bind(intL); a->setStackDepth(curD);
                    a->compareIntOp(d.op); a->jump(doneL);
                    a->bind(floatL); a->setStackDepth(curD);
                    a->compareFloatOp(d.op); a->jump(doneL);
                    a->bind(helperL); a->setStackDepth(curD);
                    a->setIp((uint32_t)(ip + 1)); a->compareHelper(d.op);
                    a->bind(doneL); a->setStackDepth(afterD);
                } else {
                    a->compareHelper(d.op);
                }
                break;
            }
            case OP_UNARY_NEG: {
                a->setIp((uint32_t)(ip + 1));
                if (a->supportsNative64()) {
                    size_t intL = a->newLabel(), floatL = a->newLabel();
                    size_t helperL = a->newLabel(), doneL = a->newLabel();
                    a->unaryNegDispatch(intL, floatL, helperL);
                    const int curD = depthAt[ip];
                    a->bind(intL); a->setStackDepth(curD); a->unaryNegIntOp(); a->jump(doneL);
                    a->bind(floatL); a->setStackDepth(curD); a->unaryNegFloatOp(); a->jump(doneL);
                    a->bind(helperL); a->setStackDepth(curD); a->unaryNegHelper();
                    a->bind(doneL); a->setStackDepth(curD);
                } else {
                    a->unaryNegHelper();
                }
                break;
            }
            case OP_UNARY_POS: {
                // 解释器只在 isNum() 时通过，否则抛「不支持一元 +」。
                // 数值路径无需任何操作（值已在栈上）。
                a->setIp((uint32_t)(ip + 1));
                if (a->supportsNative64()) {
                    size_t helperL = a->newLabel(), doneL = a->newLabel();
                    a->unaryPosDispatch(helperL);
                    a->jump(doneL);
                    a->bind(helperL); a->setStackDepth(depthAt[ip]); a->unaryPosHelper();
                    a->bind(doneL); a->setStackDepth(depthAt[ip]);
                } else {
                    a->unaryPosHelper();
                }
                break;
            }
            case OP_UNARY_NOT: a->unaryNot(); break;

            case OP_JUMP: {
                auto lit = ipLabel.find(ip + d.length + d.i32a);
                if (lit == ipLabel.end()) { ok = false; break; }
                a->jump(lit->second);
                break;
            }
            case OP_JUMP_IF_FALSE: {
                auto lit = ipLabel.find(ip + d.length + d.i32a);
                if (lit == ipLabel.end()) { ok = false; break; }
                a->truthyBranch(false, lit->second);
                break;
            }
            case OP_JUMP_IF_TRUE: {
                auto lit = ipLabel.find(ip + d.length + d.i32a);
                if (lit == ipLabel.end()) { ok = false; break; }
                a->truthyBranch(true, lit->second);
                break;
            }
            case OP_NOP: break;
            // ---- 通用辅助指令（语义 = VM::opXxx，与解释器同一份实现）----
            // 高频指令：直连专用助手（省掉 lax_jit_op 的分派）
            case OP_LOAD_ATTR: {
                // 快路径：生成码内联单态隐藏类 IC；未命中落到助手（会回填 IC）
                JitAttrIC* ic = nAttrIC ? &ics[icNext++] : nullptr;
                if (ic) {
                    ic->nameIdx = d.u32a;
                    size_t missL = a->newLabel(), doneL = a->newLabel();
                    a->loadAttrIC(d.u32a, ic, missL, doneL);
                    a->bind(missL); a->setStackDepth(depthAt[ip]);
                    a->auxCall((void*)&lax_jit_load_attr_ic, (uint64_t)(uintptr_t)ic,
                               (uint32_t)(ip + 1), ipErrL);
                    a->bind(doneL); a->setStackDepth(depthAt[ip]);
                } else {
                    a->auxCall((void*)&lax_jit_load_attr, d.u32a, (uint32_t)(ip + 1), ipErrL);
                }
                break;
            }
            case OP_STORE_ATTR: {
                JitAttrIC* ic = nAttrIC ? &ics[icNext++] : nullptr;
                if (ic) {
                    ic->nameIdx = d.u32a;
                    size_t missL = a->newLabel(), doneL = a->newLabel();
                    a->storeAttrIC(d.u32a, ic, missL, doneL);
                    a->bind(missL); a->setStackDepth(depthAt[ip]);
                    a->auxCall((void*)&lax_jit_store_attr_ic, (uint64_t)(uintptr_t)ic,
                               (uint32_t)(ip + 1), ipErrL);
                    a->bind(doneL); a->setStackDepth(depthAt[ip] < 0 ? -1 : depthAt[ip] - 2);
                } else {
                    a->auxCall((void*)&lax_jit_store_attr, d.u32a, (uint32_t)(ip + 1), ipErrL);
                }
                break;
            }
            case OP_LOAD_METHOD_SOFT:
                a->auxOp(d.op, d.u32a, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_LOAD_METHOD: {
                JitMethodIC* mic = nMethodIC ? &mics[micNext++] : nullptr;
                if (mic) {
                    mic->nameIdx = d.u32a;
                    size_t missL = a->newLabel(), doneL = a->newLabel();
                    a->loadMethodIC(d.u32a, mic, missL, doneL);
                    a->bind(missL); a->setStackDepth(depthAt[ip]);
                    a->auxCall((void*)&lax_jit_load_method_ic, (uint64_t)(uintptr_t)mic,
                               (uint32_t)(ip + 1), ipErrL);
                    a->bind(doneL); a->setStackDepth(depthAt[ip] < 0 ? -1 : depthAt[ip] + 1);
                } else {
                    // 未分配 IC（理论上不会出现：计数阶段必然已分配）时退回通用入口
                    a->auxCall((void*)&lax_jit_load_method, d.u32a, (uint32_t)(ip + 1),
                               a->errLabel);
                }
                break;
            }
            case OP_DELETE_ATTR:
                a->auxOp(d.op, d.u32a, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_LOAD_INDEX:
                a->auxCall((void*)&lax_jit_load_index, 0, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_STORE_INDEX:
                a->auxCall((void*)&lax_jit_store_index, 0, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_GET_ITER:
                a->auxCall((void*)&lax_jit_get_iter, 0, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_DUP2: case OP_DELETE_INDEX:
                a->auxOp(d.op, 0, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_LOAD_CELL:
                a->auxCall((void*)&lax_jit_load_cell, d.u16a, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_STORE_CELL:
                a->auxCall((void*)&lax_jit_store_cell, d.u16a, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_LOAD_DEREF:
                if (d.u16a < fn.n_free &&
                    a->loadDerefFast(d.u16a, (uint32_t)(ip + 1), ipErrL))
                    break;
                a->auxCall((void*)&lax_jit_load_deref, d.u16a, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_STORE_DEREF:
                if (d.u16a < fn.n_free &&
                    a->storeDerefFast(d.u16a, (uint32_t)(ip + 1), ipErrL))
                    break;
                a->auxCall((void*)&lax_jit_store_deref, d.u16a, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_BUILD_LIST: case OP_BUILD_TUPLE:
            case OP_BUILD_SET: case OP_BUILD_DICT:
            case OP_UNPACK_SEQUENCE:
                a->auxOp(d.op, d.u16a, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_MAKE_FUNCTION:   // 变长操作数：把指令偏移交给助手
                a->auxOp(d.op, (uint64_t)ip, (uint32_t)(ip + 1), ipErrL);
                break;
            case OP_COMPARE_IS: case OP_COMPARE_IS_NOT:
            case OP_COMPARE_IN: case OP_COMPARE_NOT_IN: {
                // 这四种没有标量快路径，直接交给 C 助手（compareOpValues 同一份语义）
                a->setIp((uint32_t)(ip + 1));
                a->compareHelper(d.op);
                break;
            }
            case OP_FOR_ITER: {
                auto lit = ipLabel.find(ip + d.length + d.i32a);
                if (lit == ipLabel.end()) { ok = false; break; }
                a->forIter((uint32_t)(ip + 1), lit->second, ipErrL);
                break;
            }
            case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP: {
                auto lit = ipLabel.find(ip + d.length + d.i32a);
                if (lit == ipLabel.end()) { ok = false; break; }
                a->setIp((uint32_t)(ip + 1));
                a->truthyPeekBranch(d.op == OP_JUMP_IF_TRUE_OR_POP, lit->second);
                break;
            }
            case OP_CALL: case OP_CALL_METHOD: {
                a->setIp((uint32_t)(ip + 1));
                a->callInsn(d.op, (uint32_t)ip, d.u16a, d.u16b, ipErrL);
                a->setStackDepth(depthAt[ip] < 0 ? -1 :
                                 depthAt[ip] + insnStackEffect(d, code.data(), ip));
                break;
            }
            case OP_RETURN: a->ret(); break;
            // ---- 异常处理指令 ----
            case OP_PUSH_TRY: case OP_POP_TRY:
                break;   // 活动 handler 与 base 深度已在编译期解析，运行期零指令
            case OP_RAISE: case OP_RERAISE: {
                std::vector<JitExcCand> cands = activeCandsAt((uint32_t)ip);
                JitExcDesc* desc = makeDesc((uint32_t)ip, cands,
                                            d.op == OP_RAISE ? 0u : 1u);
                std::vector<size_t> tlabels;
                tlabels.reserve(cands.size());
                for (const auto& c : cands) {
                    auto ti = ipLabel.find(c.targetIp);
                    if (ti == ipLabel.end()) { ok = false; break; }
                    tlabels.push_back(ti->second);
                }
                if (!ok) break;
                // 未命中时 raise_val 已写好外抛状态（g_jitRaised 或 g_jitError），
                // 必须直接跳全局 a->errLabel 退出本帧，不能回本 ip 的 catch_err 造成死循环。
                a->excHelperJump((void*)&lax_jit_raise_val, (void*)desc,
                                 depthAt[ip] < 0 ? 0 : depthAt[ip], tlabels,
                                 a->errLabel, (uint32_t)ip);
                break;
            }
            case OP_EXC_MATCH:
                a->auxCall((void*)&lax_jit_exc_match, 0, (uint32_t)(ip + 1), ipErrL);
                break;
            default: ok = false; break;
        }
        if (!ok) {
            if (getenv("LAX_JIT_STATS"))
                fprintf(stderr, "[jit] %s 翻译失败于 ip=%zu op=%s\n",
                        fn.name.c_str(), ip, opName(d.op));
            break;
        }
        ip += advance;
    }
    if (!ok) return nullptr;

    // 末尾标签（隐式返回）
    //
    // 函数体以 `if cond: return x` 结尾（无 else、无末尾 return）时，条件不成立
    // 的那条边沿会跳到 code.size()。解释器走到这里隐式返回 None；JIT 若只 bind
    // 标签不生成返回代码，执行会直接落进 finalize() 紧跟其后的 errLabel →
    // errorExit，把正常的隐式返回误报成「运行时错误」，退出码 1。
    {
        auto it = ipLabel.find(code.size());
        if (it != ipLabel.end()) {
            a->bind(it->second);
            a->setStackDepth(0);
            a->pushConstNone();
            a->ret();               // *ret = None; return 0
        }
    }

    a->setErrTarget(a->errLabel);
    void* mem = a->finalize();
    if (!mem) return nullptr;
    if (stackNeed) *stackNeed = (size_t)(maxStack + 4);
    if (icOut) *icOut = ics.release();     // 转交引擎（随代码一起释放）
    if (gicOut) *gicOut = gics.release();
    if (micOut) *micOut = mics.release();
    if (micCountOut) *micCountOut = nMethodIC;
    if (excDescOut) {
        for (auto& o : descOwners) excDescOut->push_back((void*)o.release());
    }
    return (JitFn)mem;
}

} // namespace

JitFn JitEngine::compile(const IRFunc& fn) {
    attempted++;
    size_t need = 0;
    JitAttrIC* ics = nullptr;
    JitGlobalIC* gics = nullptr;
    JitMethodIC* mics = nullptr;
    size_t micN = 0;
    std::vector<void*> excDescs;
    JitFn f = translate(fn, nullptr, &need, &ics, &gics, &mics, &micN, &excDescs);
    if (!f) return nullptr;
    std::lock_guard<std::mutex> lk(mu);
    for (void* p : excDescs) excDescBlocks.push_back(p);
    regions.push_back((void*)f);
    if (ics) icBlocks.push_back(ics);
    if (gics) gicBlocks.push_back(gics);
    if (mics) micBlocks.push_back({mics, micN});
    slotCache[&fn] = need;          // 必须登记：VM 依赖 stackSlots() 来 resize frame.stack
    compiledCount++;
    return f;
}

JitFn JitEngine::compileWithConsts(const IRFunc& fn, const std::vector<IRConst>& consts) {
    attempted++;
    size_t need = 0;
    JitAttrIC* ics = nullptr;
    JitGlobalIC* gics = nullptr;
    JitMethodIC* mics = nullptr;
    size_t micN = 0;
    std::vector<void*> excDescs;
    JitFn f = translate(fn, &consts, &need, &ics, &gics, &mics, &micN, &excDescs);
    if (!f) return nullptr;
    std::lock_guard<std::mutex> lk(mu);
    for (void* p : excDescs) excDescBlocks.push_back(p);
    if (ics) icBlocks.push_back(ics);
    if (gics) gicBlocks.push_back(gics);
    if (mics) micBlocks.push_back({mics, micN});
    regions.push_back((void*)f);
    slotCache[&fn] = need;
    compiledCount++;
    return f;
}

// ---------------------------------------------------------------- 引擎
//
// JIT 命中的无锁快速路径。
// 每次函数调用都会问「这个 IRFunc 编译过吗」；若每次都拿引擎的互斥锁，
// 递归函数（fib 等）的调用开销会超过 JIT 省下的解释开销 —— 实测反而更慢。
// 这里用 thread_local 小表缓存最近命中的 (fn → 代码指针, 栈槽数)，
// 热路径完全不碰锁；条目只会因编译新增而不会失效（代码在引擎析构时才释放）。
namespace {
struct JitHit {
    const IRFunc* fn = nullptr;
    JitFn code = nullptr;      // nullptr + disabled=true → 已判定不可 JIT
    size_t slots = 0;
    bool disabled = false;
};
constexpr int JIT_TL_SLOTS = 16;

// 代际号：JitEngine 析构（代码被 munmap）时自增，使所有线程的 tl 缓存整体失效。
// 没有它的话，同一进程里先后创建多个 VM（REPL / exec / 单元测试）时，
// 新 VM 的 IRFunc 很可能复用刚被释放的地址，于是命中已释放的机器码 → 崩溃。
std::atomic<uint64_t> g_jitGen{1};

struct JitTlCache {
    JitHit e[JIT_TL_SLOTS];
    int n = 0;
    uint64_t gen = 0;
    void checkGen() {
        uint64_t g = g_jitGen.load(std::memory_order_relaxed);
        if (g != gen) { n = 0; gen = g; }
    }
    JitHit* find(const IRFunc* fn) {
        checkGen();
        // 最近命中的那条放最前面：热循环里反复解析的是同几个函数，
        // 稳定命中第一条，省掉平均 8 次指针比较（采样里 resolve 占 3%）。
        if (n > 0 && e[0].fn == fn) return &e[0];
        for (int i = 1; i < n; i++) {
            if (e[i].fn == fn) {
                std::swap(e[0], e[i]);
                return &e[0];
            }
        }
        return nullptr;
    }
    void insert(const IRFunc* fn, JitFn code, size_t slots, bool disabled) {
        checkGen();
        int idx = n < JIT_TL_SLOTS ? n++ : JIT_TL_SLOTS - 1;
        // 已满：整体后移，丢弃最旧的一条
        for (int i = idx; i > 0; i--) e[i] = e[i - 1];
        e[0] = {fn, code, slots, disabled};
    }
};
thread_local JitTlCache tlJit;
} // namespace

JitFn JitEngine::lookup(const IRFunc* fn) {
    if (JitHit* h = tlJit.find(fn)) return h->code;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(fn);
    if (it == cache.end()) return nullptr;
    size_t slots = 0;
    auto sit = slotCache.find(fn);
    if (sit != slotCache.end()) slots = sit->second;
    tlJit.insert(fn, it->second, slots, false);
    return it->second;
}

JitFn JitEngine::resolve(const IRFunc* fn, size_t* outSlots) {
    if (JitHit* h = tlJit.find(fn)) {
        if (outSlots) *outSlots = h->slots;
        return h->code;                  // 可能是 nullptr（已判定不可 JIT）
    }
    JitFn jf = lookup(fn);               // 内部会写 tl 缓存
    if (jf) {
        if (outSlots) *outSlots = stackSlots(fn);
        return jf;
    }
    recordCall(fn);                      // 按阈值尝试编译
    jf = lookup(fn);
    if (jf) {
        if (outSlots) *outSlots = stackSlots(fn);
        return jf;
    }
    // 仍未编译：只有在"已禁用"时才缓存负结果，否则还没到阈值，
    // 必须下次继续计数。
    {
        std::lock_guard<std::mutex> lk(mu);
        if (disabled.count(fn)) tlJit.insert(fn, nullptr, 0, true);
    }
    return nullptr;
}

bool JitEngine::isDisabled(const IRFunc* fn) {
    std::lock_guard<std::mutex> lk(mu);
    return disabled.count(fn) > 0;
}

size_t JitEngine::stackSlots(const IRFunc* fn) {
    std::lock_guard<std::mutex> lk(mu);
    auto it = slotCache.find(fn);
    return it != slotCache.end() ? it->second : 0;
}

void JitEngine::recordCall(const IRFunc* fn) {
    // 先在锁内判断是否已缓存/已禁用并递增计数；编译放在锁外，
    // 避免长时间持锁阻塞其他线程（编译本身不访问引擎的可变状态）。
    {
        std::lock_guard<std::mutex> lk(mu);
        if (!enabled || cache.count(fn) || disabled.count(fn)) return;
        uint32_t& c = counts[fn];
        // 含循环的函数首次调用即编译（见 hasLoop 注释）
        uint32_t need = hasLoop(*fn) ? 1u : threshold;
        if (++c < need) return;
    }
    // 达到阈值：编译（consts 由 VM 在执行前设置，运行期不变）
    const std::vector<IRConst>* cp = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu);
        cp = consts;
    }
    if (!cp) return;
    size_t need = 0;
    JitAttrIC* ics = nullptr;
    JitGlobalIC* gics = nullptr;
    JitMethodIC* mics = nullptr;
    size_t micN = 0;
    std::vector<void*> excDescs;
    JitFn f = translate(*fn, cp, &need, &ics, &gics, &mics, &micN, &excDescs);
    std::lock_guard<std::mutex> lk(mu);
    if (f) {
        for (void* p : excDescs) excDescBlocks.push_back(p);
        cache[fn] = f;
        slotCache[fn] = need;
        if (ics) icBlocks.push_back(ics);
        if (gics) gicBlocks.push_back(gics);
        if (mics) micBlocks.push_back({mics, micN});
        regions.push_back((void*)f);
        compiledCount++;
        if (getenv("LAX_JIT_STATS"))
            fprintf(stderr, "[jit] 编译成功 %s (%zu 槽)\n", fn->name.c_str(), need);
    } else {
        counts[fn] = 0;
        disabled.insert(fn);
        if (getenv("LAX_JIT_STATS"))
            fprintf(stderr, "[jit] 放弃编译 %s\n", fn->name.c_str());
    }
}

JitEngine::~JitEngine() {
    {
        std::lock_guard<std::mutex> lk(mu);
        for (auto* p : regions) jitFreeCode(p);
        regions.clear();
        cache.clear();
        slotCache.clear();
        for (auto* b : icBlocks) delete[] b;   // 属性 IC 块随代码一起释放
        icBlocks.clear();
        for (auto* b : gicBlocks) delete[] b;  // 全局读 IC 块同上
        gicBlocks.clear();
        // 方法 IC 块：先把缓存的 stub 引用还回去，再释放块本身
        for (auto& e : micBlocks) {
            for (size_t i = 0; i < e.second; i++) {
                if (e.first[i].func) e.first[i].func->decref();
                if (e.first[i].instFunc) e.first[i].instFunc->decref();
            }
            delete[] e.first;
        }
        micBlocks.clear();
        for (void* p : excDescBlocks) delete[] (uint8_t*)p;
        excDescBlocks.clear();
    }
    // 让所有线程的 thread_local 命中缓存失效：代码已经还给系统了
    g_jitGen.fetch_add(1, std::memory_order_relaxed);
}

} // namespace lax
