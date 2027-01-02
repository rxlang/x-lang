// vm.cpp - x-lang 虚拟机实现（栈式解释器）
#include "vm.h"
#include "compiler.h"
#include "pkg.h"
#include <cmath>
#include <unistd.h>   // getcwd（回溯里把绝对路径显示成相对路径）

namespace lax {

static inline void initUnboundLocals(std::vector<Value>& locals, size_t from, size_t n);

// 调用期间临时切换 VM 的 program 上下文，退出作用域自动恢复。
// exec/eval 会动态编译新程序，而被调用的函数可能定义在另一个 IRProgram 中；
// 此时 execute/bindArgs 必须使用函数所属程序的常量池与名字池。
struct ProgScope {
    const IRProgram*& ref;
    const IRProgram* saved;
    bool changed;
    explicit ProgScope(const IRProgram*& r, const IRProgram* target)
        : ref(r), saved(r), changed(target && r != target) {
        if (changed) ref = target;
    }
    ~ProgScope() { if (changed) ref = saved; }
    ProgScope(const ProgScope&) = delete;
    ProgScope& operator=(const ProgScope&) = delete;
};

// 选择性 import（import [import-kind] mod.Sym）的运行时种类校验。
// x-lang 没有独立 struct/let 声明：struct 对应普通 class，protocol 接受
// interface/concept，typealias 接受类型对象或类型名（复杂类型别名退化为字符串），
// var/let 接受非类/非函数的任意绑定值。
static bool importKindMatches(const Value& v, uint8_t k, std::string& actual) {
    bool isCls = v.isObj() && v.u.obj->type == ObjType::Class;
    bool isFunc = v.isObj() && (v.u.obj->type == ObjType::Func ||
                                v.u.obj->type == ObjType::NativeFunc ||
                                v.u.obj->type == ObjType::BoundMethod);
    ClassObj* c = isCls ? v.as<ClassObj>() : nullptr;
    if (isCls) {
        if (c->isEnum) actual = "enum";
        else if (c->isInterface) actual = "interface";
        else if (c->isConcept) actual = "concept";
        else actual = "class";
    } else if (isFunc) {
        actual = "func";
    } else {
        actual = typeNameOf(v);
    }
    switch (k) {
        case IK_CLASS:
        case IK_STRUCT:
            return isCls && !c->isEnum && !c->isInterface && !c->isConcept;
        case IK_ENUM: return isCls && c->isEnum;
        case IK_PROTOCOL: return isCls && (c->isInterface || c->isConcept);
        case IK_INTERFACE: return isCls && c->isInterface;
        case IK_CONCEPT: return isCls && c->isConcept;
        case IK_FUNC: return isFunc;
        case IK_TYPEALIAS:
            return isCls || (v.isObj() && v.u.obj->type == ObjType::Str);
        case IK_VAR:
        case IK_LET: return !isCls && !isFunc;
        default: return false;
    }
}

// builtins.cpp 提供
void registerBuiltins(VM& vm);
ModuleObj* createBuiltinModule(VM& vm, const std::string& name);
void registerNativeBuiltin(VM& vm, const std::string& name);
bool isNativeBuiltinModule(const std::string& name);

// YIELD 返回的值（跨 execute 边界传递）
thread_local Value g_yieldedValue;

// ---------------------------------------------------------------- 帧复用
// 每次函数调用都新建一个 Frame 意味着 4 个 vector 的分配（locals / cells /
// derefs / stack）+ 一次 tryStack，返回时再全部释放。采样里 malloc+free
// 合计 7%，大头就在这里。
//
// 这里按线程维护一个空闲帧池：归还时只清空元素、**保留 capacity**，
// 下次调用直接复用同一批缓冲区。帧不跨线程流转（thread_local），
// 所以不需要任何同步。
//
// 安全性：execute() 在所有出口（正常返回 / 各类异常）都会把 &frame 从
// callStack 弹出，因此帧归还时不会再有指针指向它。
namespace {
struct FramePool {
    std::vector<Frame*> free;
    // 池里缓存的是裸指针：线程退出时若不 delete，LeakSanitizer 会把这些
    // 「复用的缓冲区」全部报成泄漏（实测深递归后正好 N 个，N = 递归上限）。
    // 此刻它们都已归还（在用的帧不在 free 里），可以安全释放。
    ~FramePool() {
        for (auto* f : free) delete f;
        free.clear();
    }
    Frame* get() {
        if (free.empty()) return new Frame();
        Frame* f = free.back();
        free.pop_back();
        return f;
    }
    void put(Frame* f) noexcept {
        f->fn = nullptr;
        // 槽值清空但保留 size：调用方接帧后第一件事就是 resize(n_locals)，
        // size 已相等时 resize 是空操作，不再触发 _M_default_append 构造循环。
        for (auto& v : f->locals) v = Value();
        f->cells.clear();
        f->derefs.clear();
        f->extDerefs = nullptr;
        // 值栈保留 size 并把槽重置为空：JIT 帧把 stack 当定长槽区用，
        // 每次调用 resize(need) 会逐个默认构造成员（采样里 fib/closure
        // 的 _M_default_append 占 6~10%）。保留 size 后 execFrame 直接跳过
        // resize；解释器入口会再 clear() 成语义要求的空栈（见 execFrame）。
        for (auto& v : f->stack) v = Value();
        f->ip = 0;
        f->insnIp = 0;
        f->tryStack.clear();
        f->curExc = Value();
        f->module = nullptr;
        f->progRef.reset();
        f->gen = nullptr;
        f->defers.clear();
        f->spHint = -1;
        free.push_back(f);
    }
};
thread_local FramePool g_framePool;

// RAII：保证 bindArgs 抛错、JIT 报错、执行中抛异常等所有路径都归还
struct FrameHold {
    Frame* f;
    FrameHold() : f(g_framePool.get()) {}
    ~FrameHold() { g_framePool.put(f); }
    FrameHold(const FrameHold&) = delete;
    FrameHold& operator=(const FrameHold&) = delete;
    Frame& operator*() { return *f; }
};
}   // namespace

// 活动帧（每线程独立——goroutine 支持）
thread_local std::vector<Frame*> VM::callStack;
thread_local LAX_TLS_IE int VM::callDepth = 0;
thread_local std::string VM::lastBacktrace;
thread_local std::string VM::lastErrorFile;
thread_local int VM::lastErrorLine = 0;
thread_local int VM::lastErrorCol = 0;
thread_local int VM::lastErrorSpan = 0;
// 当前程序（每线程独立——见 vm.h 的说明）
thread_local LAX_TLS_IE const IRProgram* VM::prog = nullptr;
// goroutine 标志（每线程独立）；主线程初值 false，子线程在入口置 true
thread_local LAX_TLS_IE bool VM::inGoroutine = false;
// 待传播异常槽（每线程独立——见 vm.h 的说明）
thread_local Value VM::pendingExc;
thread_local bool VM::hasPendingExc = false;

VM::VM() {
    registerBuiltins(*this);
    jit = std::make_unique<JitEngine>();
}
void VM::joinAllTasks() {
    std::vector<std::shared_ptr<TaskState>> ts;
    {
        std::lock_guard<std::mutex> lk(taskMu);
        ts.swap(liveTasks);
    }
    for (auto& st : ts) {
        if (!st) continue;
        std::unique_lock<std::mutex> lk(st->mu);
        st->cv.wait(lk, [&] { return st->done.load(std::memory_order_acquire); });
    }
}

VM::~VM() {
    // 必须先等 goroutine 全部结束：它们持有本 VM 的裸指针
    joinAllTasks();
    for (auto* r : jitRegions) {
        // 由 JIT 模块释放（munmap）
        (void)r;
    }
}

void VM::registerBuiltin(const std::string& name, NativeFunction fn) {
    auto* f = new FuncObj();
    f->name = name;
    f->native = std::move(fn);
    f->jitIntrinsic = (uint8_t)jitIntrinsicForBuiltinName(name);
    builtins.set(internUid(name), Value(f));
}
Value VM::makeNative(const std::string& name, NativeFunction fn) {
    auto* f = new FuncObj();
    f->name = name;
    f->native = std::move(fn);
    return Value(f);
}
void VM::registerBuiltinInModule(ModuleObj* m, const std::string& name, NativeFunction fn) {
    m->setGlobal(name, makeNative(name, std::move(fn)));
}
bool VM::findBuiltinUid(uint32_t uid, Value& out) {
    return builtins.get(uid, out);
}
bool VM::findBuiltin(const std::string& name, Value& out) {
    return findBuiltinUid(internUid(name), out);
}

// ---------------------------------------------------------------- 错误
void VM::runtimeError(const std::string& msg) {
    throw RuntimeError(msg);
}

// 回溯里的路径：绝对路径且在当前工作目录下时显示相对路径，
// 与用户传进来的 "agent.x" 风格一致（"world.x" 而不是 "/home/me/box/world.x"）。
static std::string displayPath(const std::string& p) {
    if (p.empty() || p[0] != '/') return p;
    char buf[4096];
    if (!getcwd(buf, sizeof buf)) return p;
    std::string cwd(buf);
    if (cwd == "/" || cwd.empty()) return p;
    if (p.size() > cwd.size() + 1 && p.compare(0, cwd.size(), cwd) == 0 && p[cwd.size()] == '/')
        return p.substr(cwd.size() + 1);
    return p;
}

std::string VM::backtrace() {
    std::string out;
    bool innermost = true;
    // 深递归（2000 层）时逐帧打印会刷出几十万字符，把真正的错误信息冲没。
    // 只保留最内层 8 层 + 最外层 8 层，中间折叠成一行。
    const size_t kKeepHead = 8, kKeepTail = 8;
    std::vector<std::string> lines;
    for (auto it = callStack.rbegin(); it != callStack.rend(); ++it) {
        Frame* f = *it;
        if (!f || !f->fn) continue;
        std::string fnName = f->fn->name.empty() ? "<module>" : f->fn->name;
        // 用位置表定位当前指令行列（取最后一条 ip <= frame.ip 的项）
        int lineNo = f->fn->line;
        int colNo = 0, span = 1;
        if (!f->fn->lineTable.empty()) {
            const IRPos* best = nullptr;
            for (const auto& pos : f->fn->lineTable) {
                if (pos.ip <= f->ip) best = &pos;
                else break;
            }
            if (best && best->line) {
                lineNo = (int)best->line;
                colNo = (int)best->col;
                if (best->col > 0) {
                    if (best->endLine == best->line && best->endCol > best->col)
                        span = (int)(best->endCol - best->col);
                    else
                        span = 1;
                }
            }
        }
        // 帧所属模块自带源码路径：子模块里的函数过去一律显示主脚本名，
        // 导致「报错指向 agent.x 第 105 行，而那一行是空行」这种误导。
        std::string file = prog ? prog->source_name : "?";
        if (f->module && !f->module->path.empty()) file = f->module->path;
        file = displayPath(file);
        if (innermost) {
            lastErrorFile = file; lastErrorLine = lineNo;
            lastErrorCol = colNo; lastErrorSpan = span;
            innermost = false;
        }
        lines.push_back(strfmt("  File \"", file,
                               "\", line ", std::to_string(lineNo),
                               ", in ", fnName, "\n"));
    }
    if (lines.size() <= kKeepHead + kKeepTail + 1) {
        for (auto& l : lines) out += l;
        return out;
    }
    for (size_t i = 0; i < kKeepHead; i++) out += lines[i];
    out += strfmt("  ... 省略 ", std::to_string(lines.size() - kKeepHead - kKeepTail), " 层 ...\n");
    for (size_t i = lines.size() - kKeepTail; i < lines.size(); i++) out += lines[i];
    return out;
}

// ---------------------------------------------------------------- 闭包 cells 收集
static std::vector<Value> collectCells(Frame& frame, const std::vector<uint32_t>& freeNames,
                                       const IRProgram& prog) {
    std::vector<Value> cells;
    // cell_names / free_names / freeNames 里存的都是名字池下标，直接比整数即可。
    // 原来是 prog.names[a] == name（字符串逐字符比较），每创建一次闭包就是
    // O(自由变量数 × 名字长度)，嵌套闭包/循环里建闭包时非常可观。
    for (uint32_t nameIdx : freeNames) {
        bool found = false;
        const auto& fn = *frame.fn;
        for (size_t i = 0; i < fn.cell_names.size(); i++) {
            if (fn.cell_names[i] == nameIdx) {
                cells.push_back(frame.cells[i]);
                found = true;
                break;
            }
        }
        if (found) continue;
        for (size_t i = 0; i < fn.free_names.size(); i++) {
            if (fn.free_names[i] == nameIdx) {
                cells.push_back(frame.derefs[i]);
                found = true;
                break;
            }
        }
        if (!found)
            throw RuntimeError(strfmt("闭包变量 '", prog.names[nameIdx], "' 绑定失败"));
    }
    return cells;
}

// ---------------------------------------------------------------- 主循环
// 运行时错误消息通常已带 "TypeError: ..." 前缀；没有可识别前缀的归为 RuntimeError
Value runtimeErrorToException(const RuntimeError& e) {
    std::string msg = e.what();
    size_t p = msg.find(':');
    if (p != std::string::npos && p > 0 && p < 40) {
        std::string prefix = msg.substr(0, p);
        while (!prefix.empty() && prefix.back() == ' ') prefix.pop_back();
        if (isBuiltinExceptionName(prefix)) {
            size_t b = p + 1;
            while (b < msg.size() && msg[b] == ' ') b++;
            return makeException(prefix, msg.substr(b));
        }
    }
    return makeException("RuntimeError", msg);
}

void VM::profDump() const {
    std::vector<std::pair<uint64_t, std::string>> rows;
    for (auto& [fn, e] : profData)
        rows.push_back({e.insns, strfmt(fn->name.empty() ? "<module>" : fn->name,
                                        "  calls=", e.calls, " insns=", e.insns)});
    std::sort(rows.begin(), rows.end(), [](auto& a, auto& b) { return a.first > b.first; });
    uint64_t total = 0;
    for (auto& r : rows) total += r.first;
    fprintf(stderr, "\n== 指令数剖析（总计 %llu）==\n", (unsigned long long)total);
    for (size_t i = 0; i < rows.size() && i < 20; i++)
        fprintf(stderr, "%5.1f%%  %s\n", 100.0 * rows[i].first / (total ? total : 1),
                rows[i].second.c_str());
    std::vector<std::pair<uint64_t, int>> ops;
    for (int i = 0; i < 256; i++) if (profOps[i]) ops.push_back({profOps[i], i});
    std::sort(ops.begin(), ops.end(), [](auto& a, auto& b) { return a.first > b.first; });
    fprintf(stderr, "\n== 指令频次 ==\n");
    for (auto& [cnt, opc] : ops) {
        if (cnt * 1000 < total) break;
        fprintf(stderr, "%5.1f%%  %s\n", 100.0 * cnt / total, opName((uint8_t)opc));
    }
}

bool VM::truthyOf(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return v.isTrue();
    auto* inst = v.as<InstanceObj>();
    // 实例：__bool__ → __len__ → 默认真
    if (inst->attrCount() == 0 && !inst->cls) return true;
    // 名字 id 缓存成函数内 static：真值判断在 `if obj:` 上极热，
    // 每次 intern 一遍等于每次一把全局锁 + 一次字符串哈希。
    static const uint32_t kUidBool = LAX_UID("__bool__");
    static const uint32_t kUidLen = LAX_UID("__len__");
    Value fn;
    if (loadAttr(*this, v, "__bool__", fn, nullptr, kUidBool) &&
        fn.isObj() && fn.u.obj->type != ObjType::NoneType) {
        CallArgs ca;
        return callValue(fn, ca).isTrue();
    }
    fn = Value();
    if (loadAttr(*this, v, "__len__", fn, nullptr, kUidLen) &&
        fn.isObj() && fn.u.obj->type != ObjType::NoneType) {
        CallArgs ca;
        return callValue(fn, ca).isTrue();
    }
    return true;
}

void VM::throwException(const Value& exc) {
    throw RaisedException(exc);
}

bool VM::dispatchException(Frame& frame, const Value& exc) {
    const IRFunc* fn = frame.fn;
    if (!fn || fn->excTable.empty() || frame.tryStack.empty()) return false;
    const auto& nm = prog->names;
    for (int i = (int)frame.tryStack.size() - 1; i >= 0; --i) {
        uint32_t hi = frame.tryStack[i].first;
        if (hi >= fn->excTable.size()) continue;
        const ExcHandlerEntry& e = fn->excTable[hi];
        // 只处理覆盖「出错指令」的条目
        if (frame.insnIp < e.start || frame.insnIp >= e.end) continue;
        // handler 自身入口处再抛 → 交给外层，避免同一处理器自我循环
        if (e.target == frame.insnIp) continue;
        if (e.typeIdx != UINT32_MAX && e.typeIdx < nm.size() &&
            !excTypeMatch(exc, nm[e.typeIdx]))
            continue;
        // 值栈回滚到进入 try 时的深度，并把异常对象压栈供 handler 绑定
        uint32_t base = frame.tryStack[i].second;
        if (base <= frame.stack.size()) frame.stack.resize(base);
        frame.tryStack.resize(i);
        frame.curExc = exc;
        frame.ip = e.target;
        frame.insnIp = e.target;
        frame.stack.push_back(exc);
        return true;
    }
    return false;
}

// raise 的取值归一化：允许异常对象 / 异常类（类 → 无消息实例）
Value normalizeExceptionValue(const Value& v) {
    if (v.isObj() && v.u.obj->type == ObjType::Class && v.as<ClassObj>()->isException)
        return makeException(v.as<ClassObj>()->name, "");
    if (isExceptionValue(v)) return v;
    throw RuntimeError(strfmt("TypeError: 只能抛出异常对象（ExceptionObj / 异常类实例），得到 ",
                              typeNameOf(v)));
}


// ---------------------------------------------------------------- 单条指令语义
// 解释器主循环与 JIT 助手共用这些函数：语义只写一份，避免两边行为漂移
// （JIT 里每条"辅助指令"都是直接调这里，和解释器逐条执行完全等价）。
namespace {
// 解释器路径内联（JIT 路径的实现在 vm.h 的 Frame::stackPop/stackPush 里）。
// 这两个包装只是省掉调用方的 f. 前缀，语义完全一样。
inline Value opPop(Frame& f) { return f.stackPop(); }
inline void opPush(Frame& f, const Value& v) { f.stackPush(v); }
inline Value& opPeek(Frame& f) { return f.stackPeek(); }
}   // namespace

static bool findExtMethod(VM& vm, const Value& obj, uint32_t uid, Value& out);

void VM::opPushStrConst(Frame& f, uint32_t idx) {
    // 字符串常量按常量下标缓存：同一处 `"rifle"` 在循环里被推上栈几万次，
    // 每次都 new StrObj + 拷贝 std::string，再 free —— 采样里 malloc/free
    // 合计 5.4%，大半来自这里。
    //
    // 线程安全靠"槽内原子发布"：槽本身是 vector 里一个固定的 void*，
    // publish 用 CAS，失败的一方把自建的对象退掉；缓存持有常驻引用，
    // 因此已发布的 StrObj 永不释放，读者拿到的指针一直有效。
    if (idx < prog->strCache.size()) {
        void*& slot = prog->strCache[idx];
        StrObj* s = (StrObj*)__atomic_load_n(&slot, __ATOMIC_ACQUIRE);
        if (!s) {
            StrObj* n = new StrObj(prog->consts[idx].s);
            n->incref();                      // 缓存持有一份（常驻）
            void* expected = nullptr;
            if (__atomic_compare_exchange_n(&slot, &expected, (void*)n, false,
                                            __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
                s = n;
            } else {
                n->decref();                  // 别的线程抢先发布了
                s = (StrObj*)expected;
            }
        }
        s->incref();                          // 给这次 Value（Value(Obj*) 接管语义）
        opPush(f, Value(s));
        return;
    }
    opPush(f, Value(new StrObj(prog->consts[idx].s)));
}

void VM::opLoadAttr(Frame& f, uint32_t nameIdx) {
    const std::string& name = prog->names[nameIdx];
    Value obj = opPop(f);
    Value out;
    // 名字 id 在编译期就算好了：Instance 属性查找只碰整数，不再算字符串哈希
    if (!loadAttr(*this, obj, name, out, nullptr, nameIdOf(nameIdx))) {
        // 扩展方法槽：`x.m` 读取返回绑定方法（调用点走 OP_LOAD_METHOD 同样命中）
        Value extFn;
        if (findExtMethod(*this, obj, nameIdOf(nameIdx), extFn)) {
            BoundMethodObj* bm = new BoundMethodObj();
            bm->self = obj;
            bm->func = extFn;
            opPush(f, Value(bm));
            return;
        }
        // __getattr__ fallback：实例的自定义类可定义 __getattr__
        if (obj.isObj() && obj.u.obj->type == ObjType::Instance) {
            auto* inst = obj.as<InstanceObj>();
            if (inst->cls) {
                Value ga;
                if (findClassMethodUid(inst->cls, LAX_UID("__getattr__"), ga)) {
                    BoundMethodObj* bm = new BoundMethodObj();
                    bm->self = obj;
                    bm->func = ga;
                    Value bmv(bm);
                    CallArgs ca;
                    ca.pos.push_back(Value(makeStr(name)));
                    out = callValue(bmv, ca);
                    opPush(f, out);
                    return;
                }
            }
        }
        throw RuntimeError(strfmt("AttributeError: '", typeNameOf(obj),
                                  "' 没有属性 '", name, "'"));
    }
    opPush(f, out);
}

void VM::opStoreAttr(Frame& f, uint32_t nameIdx) {
    Value v = opPop(f);
    Value obj = opPop(f);
    storeAttr(*this, obj, prog->names[nameIdx], v, nameIdOf(nameIdx));
}

// 扩展方法槽的类型 id：内建类型用 ObjType 小整数，用户类用 ClassObj* 指针 + 高位标记。
// 统一 target（类型类对象）与实例/标量的 key，使扩展方法可按类型 id O(1) 命中。
uint64_t VM::typeKeyOf(const Value& v) {
    if (v.isObj() && v.u.obj->type == ObjType::Class) {
        auto* c = static_cast<ClassObj*>(v.u.obj);
        if (c->isBuiltin && c->builtinType >= 0) return (uint64_t)c->builtinType;
        return (uint64_t)(uintptr_t)c | (1ULL << 63);
    }
    if (!v.isObj()) {
        if (v.isInt()) return (uint64_t)ObjType::Int;
        if (v.isFloat()) return (uint64_t)ObjType::Float;
        if (v.isBool()) return (uint64_t)ObjType::Bool;
        return (uint64_t)ObjType::NoneType;
    }
    Obj* o = v.u.obj;
    if (o->type == ObjType::Instance) {
        auto* inst = static_cast<InstanceObj*>(o);
        return inst->cls ? ((uint64_t)(uintptr_t)inst->cls | (1ULL << 63))
                         : (uint64_t)ObjType::Instance;
    }
    return (uint64_t)o->type;
}

static bool findExtMethod(VM& vm, const Value& obj, uint32_t uid, Value& out) {
    auto it = vm.extMethods.find(VM::typeKeyOf(obj));
    if (it != vm.extMethods.end()) {
        auto mit = it->second.find(uid);
        if (mit != it->second.end()) { out = mit->second; return true; }
    }
    // 用户类实例沿基类链查一次（有限 hop，不扫字符串）
    if (obj.isObj() && obj.u.obj->type == ObjType::Instance) {
        auto* inst = static_cast<InstanceObj*>(obj.u.obj);
        if (inst->cls) {
            for (auto* b : inst->cls->bases) {
                auto bit = vm.extMethods.find(
                    (uint64_t)(uintptr_t)b | (1ULL << 63));
                if (bit != vm.extMethods.end()) {
                    auto m = bit->second.find(uid);
                    if (m != bit->second.end()) { out = m->second; return true; }
                }
            }
        }
    }
    return false;
}

void VM::opLoadMethod(Frame& f, uint32_t nameIdx, bool softFallback) {
    const std::string& name = prog->names[nameIdx];
    Value obj = opPop(f);
    Value out;
    Value self;   // 免分配的 self 回传（类的实例方法）
    if (!loadAttr(*this, obj, name, out, &self, nameIdOf(nameIdx))) {
        // 扩展方法槽（带类型 id，编译期注册）：命中即压 (func, obj)，
        // 第一个参数 self 由调用点压入，零反射、零字符串扫描。
        Value extFn;
        if (findExtMethod(*this, obj, nameIdOf(nameIdx), extFn)) {
            opPush(f, extFn);
            opPush(f, obj);
            return;
        }
        // __getattr__ fallback（动态方法解析）：代理等对象按需吐出一个可调用值
        if (obj.isObj() && obj.u.obj->type == ObjType::Instance) {
            auto* inst = obj.as<InstanceObj>();
            if (inst->cls) {
                Value ga;
                if (findClassMethodUid(inst->cls, LAX_UID("__getattr__"), ga)) {
                    BoundMethodObj* bm = new BoundMethodObj();
                    bm->self = obj;
                    bm->func = ga;
                    Value bmv(bm);
                    CallArgs ca;
                    ca.pos.push_back(Value(makeStr(name)));
                    out = callValue(bmv, ca);
                    if (out.isObj() && out.u.obj->type == ObjType::BoundMethod) {
                        auto* bm2 = out.as<BoundMethodObj>();
                        opPush(f, bm2->func);
                        opPush(f, bm2->self);
                    } else {
                        opPush(f, out);
                        opPush(f, Value());
                    }
                    return;
                }
            }
        }
        // UFCS 兜底：对象没有同名方法时，取其全局同名函数并把接收者作为首参
        if (softFallback) {
            Value fn;
            uint32_t uid = nameIdOf(nameIdx);
            bool found = f.module && f.module->getGlobalUid(uid, fn);
            if (!found) found = findBuiltinUid(uid, fn);
            if (found) {
                opPush(f, fn);
                opPush(f, obj);
                return;
            }
        }
        throw RuntimeError(strfmt("AttributeError: '", typeNameOf(obj),
                                  "' 没有属性 '", name, "'"));
    }
    if (!self.isNone()) {
        // 类方法：直接把 (函数, self) 压栈，跳过 BoundMethodObj 的分配
        opPush(f, out);
        opPush(f, self);
        return;
    }
    if (out.isObj() && out.u.obj->type == ObjType::BoundMethod) {
        auto* bm = out.as<BoundMethodObj>();
        opPush(f, bm->func);
        opPush(f, bm->self);
    } else if (out.isObj() && out.u.obj->type == ObjType::Func &&
               out.as<FuncObj>()->fn == nullptr) {
        // native 方法（self 已闭包捕获）→ 标记无 self
        opPush(f, out);
        opPush(f, Value());
    } else {
        // 普通属性值
        opPush(f, out);
        opPush(f, Value());
    }
}

void VM::opLoadIndex(Frame& f) {
    Value idx = opPop(f);
    Value container = opPop(f);
    Value out;
    getIndex(*this, container, idx, out);
    opPush(f, out);
}

void VM::opStoreIndex(Frame& f) {
    Value v = opPop(f);
    Value idx = opPop(f);
    Value container = opPop(f);
    setIndex(*this, container, idx, v);
}

void VM::opLoadCell(Frame& f, uint16_t i) {
    if (i >= f.cells.size()) throw RuntimeError("内部错误：cell 越界");
    opPush(f, f.cells[i].isObj() ? f.cells[i].as<CellObj>()->v : f.cells[i]);
}

void VM::opStoreCell(Frame& f, uint16_t i) {
    if (i >= f.cells.size()) throw RuntimeError("内部错误：cell 越界");
    if (f.cells[i].isObj() && f.cells[i].u.obj->type == ObjType::Cell)
        f.cells[i].as<CellObj>()->v = opPop(f);
    else
        f.cells[i] = opPop(f);
}

void VM::opLoadDeref(Frame& f, uint16_t i) {
    if (i >= f.derefs.size()) throw RuntimeError("内部错误：自由变量越界");
    opPush(f, f.derefs[i].isObj() && f.derefs[i].u.obj->type == ObjType::Cell
                 ? f.derefs[i].as<CellObj>()->v
                 : f.derefs[i]);
}

void VM::opStoreDeref(Frame& f, uint16_t i) {
    if (i >= f.derefs.size()) throw RuntimeError("内部错误：自由变量越界");
    if (f.derefs[i].isObj() && f.derefs[i].u.obj->type == ObjType::Cell)
        f.derefs[i].as<CellObj>()->v = opPop(f);
    else
        f.derefs[i] = opPop(f);
}

void VM::opGetIter(Frame& f) {
    Value v = opPop(f);
    opPush(f, makeIterator(*this, v));
}

bool VM::opForIter(Frame& f) {
    Value& itv = opPeek(f);
    Value item;
    bool has = false;
    bool more = iterNext(*this, itv, item, has);
    if (more) { opPush(f, item); return true; }
    Value it = opPop(f);     // 迭代器耗尽：弹出（it 析构时释放引用）
    (void)it;
    return false;
}

// MAKE_FUNCTION：把栈上的默认值 + 自由变量表组装成闭包对象。
// 解释器从 frame.ip 读操作数，JIT 用 opMakeFunction(ipOff) 从字节码重读，
// 两者都落到这里 —— 只有一份语义。
void VM::makeFunctionCore(Frame& f, uint32_t fidx, uint16_t nDefaults,
                          const std::vector<uint32_t>& freeIdx) {
    auto* fo = new FuncObj();
    fo->fn = &prog->funcs[fidx];
    fo->ownerProg = prog;                  // 记录所属程序，供跨程序调用切换上下文
    fo->ownerProgRef = f.progRef;          // 持有程序，避免动态程序被释放
    fo->name = fo->fn->name;
    fo->module = f.module;
    // 默认值（栈上，最后一个在顶）
    std::vector<Value> defs(nDefaults);
    for (int i = nDefaults - 1; i >= 0; i--) defs[(size_t)i] = f.stackPop();
    fo->defaults = std::move(defs);
    fo->cells = collectCells(f, freeIdx, *prog);
    // 反射元数据
    for (size_t i = 0; i < fo->fn->local_names.size() && i < fo->fn->n_params; i++) {
        uint32_t ni = fo->fn->local_names[i];
        fo->paramNames.push_back(ni == UINT32_MAX ? "" : names()[ni]);
        uint32_t ai = i < fo->fn->param_anno_idx.size() ? fo->fn->param_anno_idx[i]
                                                        : UINT32_MAX;
        fo->paramAnnos.push_back(ai == UINT32_MAX ? "" : prog->consts[ai].s);
    }
    if (fo->fn->return_anno_idx != UINT32_MAX)
        fo->returnAnno = prog->consts[fo->fn->return_anno_idx].s;
    if (fo->fn->doc_idx != UINT32_MAX)
        fo->doc = prog->consts[fo->fn->doc_idx].s;
    fo->typeParams = fo->fn->type_params;
    f.stackPush(Value(fo));
}

// JIT 用：直接按指令偏移解码操作数（不动 frame.ip）。
// 布局：op(1) fidx(4) nDefaults(2) nFree(2) freeIdx(4*nFree)
void VM::opMakeFunction(Frame& f, uint32_t ipOff) {
    const uint8_t* p = f.fn->code.data() + ipOff;
    auto rd32 = [&](size_t o) {
        return (uint32_t)p[o] | ((uint32_t)p[o + 1] << 8) | ((uint32_t)p[o + 2] << 16) |
               ((uint32_t)p[o + 3] << 24);
    };
    auto rd16 = [&](size_t o) { return (uint16_t)(p[o] | (p[o + 1] << 8)); };
    const uint32_t fidx = rd32(1);
    const uint16_t nDefaults = rd16(5);
    const uint16_t nFree = rd16(7);
    std::vector<uint32_t> freeIdx(nFree);
    for (uint16_t i = 0; i < nFree; i++) freeIdx[i] = rd32(9 + (size_t)i * 4);
    makeFunctionCore(f, fidx, nDefaults, freeIdx);
}

void VM::opBuildContainer(Frame& f, uint8_t op, uint16_t n) {
    switch (op) {
        case OP_BUILD_LIST: {
            auto* l = new ListObj();
            l->items.resize(n);
            for (int i = n - 1; i >= 0; i--) l->items[i] = opPop(f);
            opPush(f, Value(l));
            return;
        }
        case OP_BUILD_TUPLE: {
            auto* t = new TupleObj();
            t->items.resize(n);
            for (int i = n - 1; i >= 0; i--) t->items[i] = opPop(f);
            opPush(f, Value(t));
            return;
        }
        case OP_BUILD_SET: {
            auto* st = new SetObj();
            st->index.reserve(n);       // 元素个数编译期已知，一次分配到位
            std::vector<Value> tmp(n);
            for (int i = n - 1; i >= 0; i--) tmp[i] = opPop(f);
            for (auto& v : tmp) st->add(v);
            opPush(f, Value(st));
            return;
        }
        case OP_BUILD_DICT: {
            auto* d = new DictObj();
            d->index.reserve(n);        // 同上：字面量的键值对个数编译期已知
            d->entries.reserve(n);
            std::vector<Value> tmp((size_t)n * 2);
            for (int i = (int)n * 2 - 1; i >= 0; i--) tmp[(size_t)i] = opPop(f);
            for (uint16_t i = 0; i < n; i++) d->set(tmp[i * 2], tmp[i * 2 + 1]);
            opPush(f, Value(d));
            return;
        }
        default: throw RuntimeError("内部错误：未知容器构造");
    }
}

void VM::opUnpack(Frame& f, uint16_t n) {
    Value seq = opPop(f);
    // 容器直接按引用读，不整体拷贝。
    // 原来是 `items = list->items`：逐元素 incref/decref 一遍，而解包只用到
    // 前 n 个（通常 2~3 个）。大容器解包时这份拷贝完全是浪费。
    const std::vector<Value>* src = nullptr;
    Obj* so = seq.isObj() ? seq.u.obj : nullptr;
    if (so && so->type == ObjType::List) src = &seq.as<ListObj>()->items;
    else if (so && so->type == ObjType::Tuple) src = &seq.as<TupleObj>()->items;
    else if (so && so->type == ObjType::Set) src = &seq.as<SetObj>()->items;
    if (src) {
        if (src->size() != n)
            throw RuntimeError(strfmt("解包错误：期望 ", n, " 个值，得到 ", src->size()));
        // 最左在栈顶；opPush 会 incref，seq 析构时的 decref 不影响结果
        for (int i = (int)n - 1; i >= 0; i--) opPush(f, (*src)[(size_t)i]);
        return;
    }
    std::vector<Value> items;
    if (so && so->type == ObjType::Str) {
        for (char c : seq.as<StrObj>()->s)
            items.push_back(Value(new StrObj(std::string(1, c))));
    } else {
        Value it = makeIterator(*this, seq);
        Value item;
        bool has = false;
        while (iterNext(*this, it, item, has)) items.push_back(item);
    }
    if (items.size() != n)
        throw RuntimeError(strfmt("解包错误：期望 ", n, " 个值，得到 ", items.size()));
    for (int i = (int)n - 1; i >= 0; i--) opPush(f, items[(size_t)i]);
}

// LIFO 执行帧的 defer 列表。先整体移出并清空，避免 defer 内部重入或异常路径重复执行；
// defer 内抛出的异常打印后吞掉，不覆盖正常返回值或正在传播的异常（与既有 OP_RETURN 行为一致）。
void VM::runDefers(Frame& frame) {
    if (frame.defers.empty()) return;
    auto defers = std::move(frame.defers);
    frame.defers.clear();
    for (auto it = defers.rbegin(); it != defers.rend(); ++it) {
        try {
            callValue(it->first, it->second);
        } catch (XError& e) {
            fprintf(stderr, "defer 执行错误: %s\n", e.what());
        } catch (RaisedException& e) {
            fprintf(stderr, "defer 执行错误: %s\n", e.what());
        }
    }
}

Value VM::execute(Frame& frame) {
    const IRFunc& fn = *frame.fn;
    // 剖析：本帧执行的指令数（剖析关闭时零成本）
    uint64_t profInsns = 0;
    struct ProfGuard {
        VM* vm; const IRFunc* fn; uint64_t* n;
        ~ProfGuard() {
            if (vm->profOn) { auto& e = vm->profData[fn]; e.calls++; e.insns += *n; }
        }
    } profGuard{this, &fn, &profInsns};
    const auto& code = fn.code;
    const auto& consts = prog->consts;
    const auto& names = prog->names;
    auto& stack = frame.stack;
    callStack.push_back(&frame);

    auto pop = [&]() -> Value {
        if (stack.empty()) throw RuntimeError("内部错误：栈下溢");
        Value v = std::move(stack.back());
        stack.pop_back();
        return v;
    };
    auto push = [&](const Value& v) { stack.push_back(v); };

    // 本帧接不住 exc 时的统一收尾（取代原来的 C++ throw）：
    //   · 记下回溯、弹出本帧的 callStack 项
    //   · 最外层（无人接手）→ 转成 UncaughtException 交给 main 打印
    //   · 否则写进待传播槽并返回 excMark()，由上一层帧接着找 handler
    auto propagateExc = [&](Value exc) -> Value {
        if (lastBacktrace.empty()) lastBacktrace = backtrace();
        bool outermost = (callStack.size() <= 1) && !inGoroutine;
        // 异常使本帧提前退出：按 LIFO 执行 defer（此时 pendingExc 槽空闲，
        // defer 内的子调用可安全使用它）。defer 内异常由 runDefers 吞掉。
        runDefers(frame);
        callStack.pop_back();
        if (outermost) throw UncaughtException(exceptionToString(exc));
        setPendingExc(std::move(exc));
        return excMark();
    };
    // 子调用用 excMark() 把异常交上来：先在本帧找 handler。
    // 返回 true = 帧内已接住，主循环继续；false = 已向上传播（pending 已写好），
    // 调用方必须立刻 `return excMark()`。
    auto adoptPending = [&]() -> bool {
        Value exc = takePendingExc();
        if (dispatchException(frame, exc)) { lastBacktrace.clear(); return true; }
        propagateExc(std::move(exc));
        return false;
    };

    // 异常进入本帧时：若能就地分发到 handler 就重置 ip 重新进入主循环，
    // 否则原样向上抛（callStack 由下方统一弹出）。
    for (;;) {
      try {
        while (true) {
            if (frame.ip >= code.size()) {
                // 隐式返回 None
                callStack.pop_back();
                return Value();
            }
            frame.insnIp = frame.ip;
            uint8_t op = code[frame.ip++];
            if (profOn) profInsns++;   // 剖析计数（LAX_PROF=1 时才有意义）
            switch (op) {
                case OP_NOP: break;
                case OP_POP: {
                    if (stack.empty()) throw RuntimeError("内部错误：栈下溢");
                    stack.pop_back();
                    break;
                }
                case OP_DUP: {
                    if (stack.empty()) throw RuntimeError("内部错误：栈下溢");
                    stack.push_back(stack.back());
                    break;
                }
                case OP_DUP2: {
                    if (stack.size() < 2) throw RuntimeError("内部错误：栈下溢");
                    stack.push_back(stack[stack.size() - 2]);
                    stack.push_back(stack[stack.size() - 2]);
                    break;
                }
                case OP_PUSH_CONST: {
                    uint32_t idx = frame.rdU32();
                    const auto& c = consts[idx];
                    switch (c.type) {
                        case KC_NONE: push(Value()); break;
                        case KC_BOOL: push(Value(c.b)); break;
                        case KC_INT: push(Value(c.i)); break;
                        case KC_FLOAT: push(Value(c.d)); break;
                        case KC_STR: opPushStrConst(frame, idx); break;
                    }
                    break;
                }
                case OP_LOAD_LOCAL: {
                    uint16_t i = frame.rdU16();
                    if (i >= frame.locals.size()) frame.locals.resize(i + 1);
                    if (frame.locals[i].isUnbound()) {
                        std::string ln = "?";
                        if (i < fn.local_names.size() && fn.local_names[i] != UINT32_MAX &&
                            fn.local_names[i] < names.size())
                            ln = names[fn.local_names[i]];
                        int lineNo = 0;
                        for (const auto& pos : fn.lineTable) {
                            if (pos.ip <= frame.insnIp) lineNo = (int)pos.line;
                            else break;
                        }
                        throw RuntimeError(strfmt("UnboundLocalError: 局部变量 '", ln,
                                                 "' 未绑定（第 ", lineNo,
                                                 " 行：赋值前被引用，或已被 del 删除）"));
                    }
                    push(frame.locals[i]);
                    break;
                }
                case OP_STORE_LOCAL: {
                    uint16_t i = frame.rdU16();
                    if (i >= frame.locals.size()) frame.locals.resize(i + 1);
                    frame.locals[i] = pop();
                    break;
                }
                case OP_DELETE_LOCAL: {
                    uint16_t i = frame.rdU16();
                    if (i >= frame.locals.size()) frame.locals.resize(i + 1);
                    frame.locals[i] = vunbound();
                    break;
                }
                case OP_LOAD_CELL: opLoadCell(frame, frame.rdU16()); break;
                case OP_STORE_CELL: opStoreCell(frame, frame.rdU16()); break;
                case OP_RESET_CELL: {
                    uint16_t ci = frame.rdU16();
                    if (ci >= frame.cells.size()) frame.cells.resize(ci + 1);
                    frame.cells[ci] = Value(new CellObj());
                    break;
                }
                case OP_LOAD_DEREF: opLoadDeref(frame, frame.rdU16()); break;
                case OP_STORE_DEREF: opStoreDeref(frame, frame.rdU16()); break;
                case OP_LOAD_GLOBAL: {
                    uint32_t ni = frame.rdU32();
                    const std::string& name = names[ni];
                    Value out;
                    // 名字 id 已编译期算好：模块全局表的键是整数，不走字符串哈希
                    if (frame.module && frame.module->getGlobalUid(nameIdOf(ni), out)) {
                        push(out);
                        break;
                    }
                    if (findBuiltinUid(nameIdOf(ni), out)) { push(out); break; }
                    throw RuntimeError(strfmt("NameError: 名 '", name, "' 未定义"));
                }
                case OP_STORE_GLOBAL: {
                    uint32_t ni = frame.rdU32();
                    if (!frame.module) throw RuntimeError("内部错误：无模块上下文");
                    Value v = pop();
                    frame.module->setGlobalUid(nameIdOf(ni), v);
                    break;
                }
                case OP_DELETE_NAME: {
                    uint32_t ni = frame.rdU32();
                    const std::string& name = names[ni];
                    if (!frame.module) throw RuntimeError("内部错误：无模块上下文");
                    if (!frame.module->delGlobal(name))
                        throw RuntimeError(strfmt("NameError: 名 '", name, "' 未定义"));
                    break;
                }
                case OP_DELETE_ATTR: {
                    uint32_t ni = frame.rdU32();
                    Value obj = pop();
                    delAttr(*this, obj, names[ni]);
                    break;
                }
                case OP_DELETE_INDEX: {
                    Value idx = pop();
                    Value container = pop();
                    delIndex(*this, container, idx);
                    break;
                }
                case OP_LOAD_ATTR: opLoadAttr(frame, frame.rdU32()); break;
                case OP_STORE_ATTR: opStoreAttr(frame, frame.rdU32()); break;
                case OP_LOAD_METHOD: opLoadMethod(frame, frame.rdU32()); break;
                case OP_LOAD_METHOD_SOFT: opLoadMethod(frame, frame.rdU32(), true); break;
                case OP_LOAD_INDEX: opLoadIndex(frame); break;
                case OP_STORE_INDEX: opStoreIndex(frame); break;
                case OP_CALL: case OP_CALL_METHOD: case OP_CALL_EXPAND: {
                    uint16_t npos = frame.rdU16();
                    uint16_t nkw = frame.rdU16();
                    // 关键字名字下标留在字节码里按需读取，避免每次调用
                    // 都分配一个临时 vector<uint32_t>（nkw>0 时一次堆分配）。
                    const size_t kwIp = frame.ip;
                    frame.ip += (size_t)nkw * 4;

                    // CALL:        [func, pos..., kw...]
                    // CALL_METHOD: [func, self, pos..., kw...]
                    // CALL_EXPAND: [func, fixed..., iterable, kw...]
                    size_t n = stack.size();
                    size_t extra = (op == OP_CALL_METHOD) ? 2 : ((op == OP_CALL_EXPAND) ? 2 : 1);
                    size_t need = (size_t)npos + nkw + extra;
                    if (n < need) throw RuntimeError("内部错误：栈下溢");
                    size_t funcIdx = n - need;
                    Value callable = std::move(stack[funcIdx]);
                    Value selfMarker;
                    if (op == OP_CALL_METHOD) selfMarker = std::move(stack[funcIdx + 1]);
                    size_t posBase = funcIdx + ((op == OP_CALL_METHOD) ? 2 : 1);
                    // 最常见形态（直接调用用户函数 + 纯位置参数）走快速路径：
                    // 实参留在栈上，由 callFast 直接绑定进新帧，省掉
                    // CallArgs 的构造/增长与"栈 → args → locals"的第二次拷贝。
                    // 注意必须在 resize 之前调用：实参槽就是新帧的数据源。
                    if (op == OP_CALL && nkw == 0 && callable.isObj() &&
                        callable.u.obj->type == ObjType::Func && callable.as<FuncObj>()->fn) {
                        Value result = callFast(callable.as<FuncObj>(), stack.data() + posBase, npos);
                        stack.resize(funcIdx);      // 回收 callable + 实参槽
                        if (isExcMark(result)) {
                            if (!adoptPending()) return excMark();
                            break;
                        }
                        push(result);
                        break;
                    }
                    // 内建异常类的直接构造快路径：`raise ValueError("x")` 这类
                    // 每次走通用路径都要构造 CallArgs（一次 vector 堆分配 + 参数
                    // 搬运）。直接在栈上取参数生成 ExceptionObj，语义与
                    // callValueImpl 的 Class 分支一致（单参 strValue，多参 repr 拼接）。
                    if (op == OP_CALL && nkw == 0 && callable.isObj() &&
                        callable.u.obj->type == ObjType::Class) {
                        auto* cls = callable.as<ClassObj>();
                        if (cls->isException && isBuiltinExceptionName(cls->name)) {
                            std::string m;
                            if (npos == 1) {
                                const Value& a0 = stack[posBase];
                                if (a0.isObj() && a0.u.obj->type == ObjType::Str)
                                    m = a0.as<StrObj>()->s;
                                else
                                    m = strValue(a0);
                            } else if (npos > 1) {
                                m = "(";
                                for (uint16_t i = 0; i < npos; i++) {
                                    if (i) m += ", ";
                                    m += reprValue(stack[posBase + i]);
                                }
                                m += ")";
                            }
                            Value exc(new ExceptionObj(cls->name, std::move(m)));
                            stack.resize(funcIdx);
                            push(exc);
                            break;
                        }
                    }
                    // 装箱类构造快路径（Box(i)）：直接建实例写 value 槽。
                    if (op == OP_CALL && nkw == 0 && callable.isObj() &&
                        callable.u.obj->type == ObjType::Class) {
                        Value boxed;
                        if (tryBoxConstruct(callable.as<ClassObj>(), stack.data() + posBase,
                                            npos, false, boxed)) {
                            stack.resize(funcIdx);
                            push(boxed);
                            break;
                        }
                    }
                    PooledCallArgs pooledArgs;
                    CallArgs& args = *pooledArgs;
                    // 池化 CallArgs 已保留 pos/kw capacity，常规调用零堆分配；
                    // 若 expand 展开后变多，vector 自身仍会自动扩容。
                    args.pos.reserve(npos + (op == OP_CALL_METHOD ? 1 : 0));
                    if (nkw) args.kw.reserve(nkw);
                    for (uint16_t i = 0; i < npos; i++)
                        args.pos.push_back(std::move(stack[posBase + i]));
                    if (op == OP_CALL_EXPAND) {
                        // 展开 iterable 为位置参数
                        Value iterable = std::move(stack[posBase + npos]);
                        Value it = makeIterator(*this, iterable);
                        Value item;
                        bool has = false;
                        while (iterNext(*this, it, item, has)) args.pos.push_back(item);
                    }
                    for (uint16_t i = 0; i < nkw; i++) {
                        const uint8_t* q = frame.fn->code.data() + kwIp + (size_t)i * 4;
                        uint32_t ni = (uint32_t)q[0] | ((uint32_t)q[1] << 8) |
                                      ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24);
                        args.kw.emplace_back(names[ni], std::move(stack[n - nkw + i]));
                    }
                    stack.resize(funcIdx);
                    if (op == OP_CALL_METHOD && !selfMarker.isNone())
                        args.pos.insert(args.pos.begin(), selfMarker);
                    Value result;
                    if (callable.isObj() && callable.u.obj->type == ObjType::Func &&
                        callable.as<FuncObj>()->native) {
                        result = callable.as<FuncObj>()->native(*this, args);
                    } else {
                        result = callValueImpl(callable, args);
                    }
                    if (isExcMark(result)) {
                        if (!adoptPending()) return excMark();
                        break;
                    }
                    push(result);
                    break;
                }
                case OP_MAKE_FUNCTION: {
                    uint32_t fidx = frame.rdU32();
                    uint16_t nDefaults = frame.rdU16();
                    uint16_t nFree = frame.rdU16();
                    std::vector<uint32_t> freeIdx(nFree);
                    for (uint16_t i = 0; i < nFree; i++) freeIdx[i] = frame.rdU32();
                    makeFunctionCore(frame, fidx, nDefaults, freeIdx);
                    break;
                }
                case OP_MAKE_CLASS: case OP_MAKE_INTERFACE: {
                    uint32_t cidx = frame.rdU32();
                    uint16_t nBases = 0, nFree = 0;
                    if (op == OP_MAKE_CLASS) {
                        nBases = frame.rdU16();
                        nFree = frame.rdU16();
                    } else {
                        nFree = frame.rdU16();
                    }
                    std::vector<uint32_t> freeIdx(nFree);
                    for (uint16_t i = 0; i < nFree; i++) freeIdx[i] = frame.rdU32();

                    const auto& ic = prog->classes[cidx];
                    std::vector<Value> bases(nBases);
                    for (int i = nBases - 1; i >= 0; i--) bases[i] = pop();

                    auto* cls = new ClassObj();
                    cls->name = ic.name;
                    cls->isInterface = (ic.flags & CF_INTERFACE) != 0;
                    cls->isEnum = (ic.flags & CF_ENUM) != 0;
                    if (ic.doc_idx != UINT32_MAX) cls->doc = consts[ic.doc_idx].s;
                    for (auto& in : ic.varAnnots) {
                        cls->varAnnotsKeys.push_back(names[in.first]);
                        cls->varAnnotsVals.push_back(consts[in.second].s);
                    }
                    std::vector<Value> cells = collectCells(frame, freeIdx, *prog);

                    // 执行类体函数，收集命名空间
                    const IRFunc& bodyFn = prog->funcs[ic.body_func];
                    Frame bodyFrame;
                    bodyFrame.fn = &bodyFn;
                    bodyFrame.module = frame.module;
                    bodyFrame.locals.resize(bodyFn.n_locals);
                    initUnboundLocals(bodyFrame.locals, 0, bodyFn.n_locals);
                    bodyFrame.cells.resize(bodyFn.n_cells);
                    for (size_t i = 0; i < bodyFn.n_cells; i++) bodyFrame.cells[i] = Value(new CellObj());
                    bodyFrame.derefs = cells;
                    if (isExcMark(execute(bodyFrame))) {
                        // 类体里 raise 了：本帧接得住就接，接不住继续向上
                        if (!adoptPending()) return excMark();
                        break;
                    }
                    // slot → 名字 → 类成员
                    for (size_t i = 0; i < bodyFrame.locals.size(); i++) {
                        uint32_t ni = i < bodyFn.local_names.size() ? bodyFn.local_names[i]
                                                                    : UINT32_MAX;
                        if (ni == UINT32_MAX) continue;
                        const std::string& nm = names[ni];
                        Value v = bodyFrame.locals[i];
                        if (v.isUnbound()) continue;   // 类体里未赋值的槽不作为成员
                        if (nm == "__field_attrs_meta__") {
                            // 类字段属性元表：不进入类成员命名空间，单独挂到 ClassObj
                            if (v.isObj() && v.u.obj->type == ObjType::Dict) {
                                auto* d = v.as<DictObj>();
                                for (auto& [fk, fv] : d->entries) {
                                    if (fv.isObj() && fv.u.obj->type == ObjType::Dict) {
                                        auto& fm = cls->fieldMetaAttrs[strValue(fk)];
                                        for (auto& [ak, av] : fv.as<DictObj>()->entries)
                                            fm[strValue(ak)] = av;
                                    }
                                }
                            }
                            continue;
                        }
                        if (v.isObj() && v.u.obj->type == ObjType::Func)
                            cls->methods[internUid(nm)] = v;
                        else
                            cls->attrs[internUid(nm)] = v;
                    }
                    // implements（编译期记录）
                    for (auto& in : ic.interfaces) cls->interfaces.push_back(in);
                    // 基类
                    for (auto& b : bases) {
                        if (b.isObj() && b.u.obj->type == ObjType::Class) {
                            auto* bc = b.as<ClassObj>();
                            cls->addBase(bc);
                            if (bc->isInterface) cls->interfaces.push_back(bc->name);
                            if (bc->isException) cls->isException = true;
                        }
                    }
                    // __match_args__：从 __init__ 形参名（跳过 self）推导，供
                    // `case Point(1, 2)` 这类位置参数模式按序映射到属性。
                    {
                        auto it = cls->methods.find(internUid("__init__"));
                        if (it != cls->methods.end() && it->second.isObj() &&
                            it->second.u.obj->type == ObjType::Func) {
                            auto* fo = it->second.as<FuncObj>();
                            const IRFunc* irf = fo->fn;
                            if (irf) {
                                auto* tup = new TupleObj();
                                for (uint16_t pi = 1; pi < irf->n_params; pi++) {
                                    if (pi < irf->local_names.size() &&
                                        irf->local_names[pi] != UINT32_MAX &&
                                        irf->local_names[pi] < names.size())
                                        tup->items.push_back(Value(makeStr(names[irf->local_names[pi]])));
                                }
                                cls->attrs[internUid("__match_args__")] = Value(tup);
                            }
                        }
                    }
                    push(Value(cls));
                    break;
                }
                case OP_BUILD_LIST: case OP_BUILD_TUPLE:
                case OP_BUILD_SET: case OP_BUILD_DICT:
                    opBuildContainer(frame, op, frame.rdU16());
                    break;
                case OP_BUILD_OBJECT: {
                    uint16_t n = frame.rdU16();
                    std::vector<uint32_t> nameIdx(n);
                    for (uint16_t i = 0; i < n; i++) nameIdx[i] = frame.rdU32();
                    auto* inst = new InstanceObj();
                    std::vector<Value> vals(n);
                    for (int i = n - 1; i >= 0; i--) vals[i] = pop();
                    for (uint16_t i = 0; i < n; i++)
                        inst->setAttr(internUid(names[nameIdx[i]]), vals[i]);
                    push(Value(inst));
                    break;
                }
                case OP_BUILD_SLICE: {
                    uint8_t flags = frame.rdU8();
                    Value step = pop(), upper = pop(), lower = pop();
                    auto* sl = new SliceObj();
                    sl->lower = (flags & 1) ? lower : Value();
                    sl->upper = (flags & 2) ? upper : Value();
                    sl->step = (flags & 4) ? step : Value();
                    push(Value(sl));
                    break;
                }
                case OP_UNPACK_SEQUENCE: opUnpack(frame, frame.rdU16()); break;
                case OP_JUMP: {
                    int32_t rel = frame.rdI32();
                    frame.ip = (size_t)((int64_t)frame.ip + rel);
                    break;
                }
                case OP_JUMP_IF_FALSE: {
                    int32_t rel = frame.rdI32();
                    Value v = pop();
                    if (!truthyOf(v)) frame.ip = (size_t)((int64_t)frame.ip + rel);
                    break;
                }
                case OP_JUMP_IF_TRUE: {
                    int32_t rel = frame.rdI32();
                    Value v = pop();
                    if (truthyOf(v)) frame.ip = (size_t)((int64_t)frame.ip + rel);
                    break;
                }
                case OP_JUMP_IF_FALSE_OR_POP: {
                    int32_t rel = frame.rdI32();
                    Value& v = stack.back();
                    if (!truthyOf(v)) frame.ip = (size_t)((int64_t)frame.ip + rel);
                    else stack.pop_back();
                    break;
                }
                case OP_JUMP_IF_TRUE_OR_POP: {
                    int32_t rel = frame.rdI32();
                    Value& v = stack.back();
                    if (truthyOf(v)) frame.ip = (size_t)((int64_t)frame.ip + rel);
                    else stack.pop_back();
                    break;
                }
                case OP_BINARY_ADD: case OP_BINARY_SUB: case OP_BINARY_MUL:
                case OP_BINARY_DIV: case OP_BINARY_MOD: case OP_BINARY_POW:
                case OP_BINARY_FLOORDIV: case OP_BINARY_LSHIFT: case OP_BINARY_RSHIFT:
                case OP_BINARY_BAND: case OP_BINARY_BOR: case OP_BINARY_BXOR: {
                    const size_t sz = stack.size();
                    if (op <= OP_BINARY_MUL && sz >= 2 &&
                        stack[sz - 2].tag == TAG_INT && stack[sz - 1].tag == TAG_INT) {
                        // 原地在栈槽上完成整数加减乘（补码环绕，与 binaryOpValues 一致），
                        // 省掉两次 pop + 一次函数调用 + 一次 push。
                        const int64_t x = stack[sz - 2].u.i, y = stack[sz - 1].u.i;
                        const int64_t r = op == OP_BINARY_ADD ? (int64_t)((uint64_t)x + (uint64_t)y)
                                         : op == OP_BINARY_SUB ? (int64_t)((uint64_t)x - (uint64_t)y)
                                         : (int64_t)((uint64_t)x * (uint64_t)y);
                        stack[sz - 2] = Value(r);
                        stack.pop_back();
                        break;
                    }
                    Value b = pop(), a = pop(), out;
                    binaryOpValues(op, a, b, out, *this);
                    push(out);
                    break;
                }
                case OP_UNARY_NEG: case OP_UNARY_POS: case OP_UNARY_NOT:
                case OP_UNARY_INVERT: {
                    Value a = pop(), out;
                    if (op == OP_UNARY_NOT) {
                        out = Value(!truthyOf(a));
                    } else if (op == OP_UNARY_POS) {
                        if (a.isNum()) out = a;
                        else throw RuntimeError(strfmt("不支持一元 +: ", typeNameOf(a)));
                    } else if (op == OP_UNARY_NEG) {
                        if (a.isInt()) out = Value((int64_t)(0u - (uint64_t)a.u.i));   // 补码环绕，避开 -INT64_MIN 溢出 UB
                        else if (a.isFloat()) out = Value(-a.u.d);
                        else throw RuntimeError(strfmt("不支持一元 -: ", typeNameOf(a)));
                    } else {
                        if (a.isInt()) out = Value(~a.u.i);
                        else throw RuntimeError(strfmt("不支持 ~: ", typeNameOf(a)));
                    }
                    push(out);
                    break;
                }
                case OP_COMPARE_EQ: case OP_COMPARE_NE: case OP_COMPARE_LT:
                case OP_COMPARE_LE: case OP_COMPARE_GT: case OP_COMPARE_GE:
                case OP_COMPARE_IS: case OP_COMPARE_IS_NOT:
                case OP_COMPARE_IN: case OP_COMPARE_NOT_IN: {
                    const size_t sz = stack.size();
                    if (op >= OP_COMPARE_LT && op <= OP_COMPARE_GE && sz >= 2 &&
                        stack[sz - 2].tag == TAG_INT && stack[sz - 1].tag == TAG_INT) {
                        const int64_t x = stack[sz - 2].u.i, y = stack[sz - 1].u.i;
                        bool r = op == OP_COMPARE_LT ? x < y
                               : op == OP_COMPARE_LE ? x <= y
                               : op == OP_COMPARE_GT ? x > y : x >= y;
                        stack[sz - 2] = Value(r);
                        stack.pop_back();
                        break;
                    }
                    Value b = pop(), a = pop(), out;
                    compareOpValues(op, a, b, out, *this);
                    push(out);
                    break;
                }
                case OP_GET_ITER: opGetIter(frame); break;
                case OP_FOR_ITER: {
                    int32_t rel = frame.rdI32();
                    if (!opForIter(frame)) frame.ip = (size_t)((int64_t)frame.ip + rel);
                    break;
                }
                case OP_RETURN: {
                    Value v = pop();
                    runDefers(frame);   // LIFO
                    callStack.pop_back();
                    return v;
                }
                case OP_YIELD: {
                    Value yielded = pop();
                    if (!frame.gen) throw RuntimeError("yield 出现在非生成器上下文");
                    GeneratorObj* g = frame.gen;
                    // yield 表达式的结果（恢复后供 POP/赋值使用；不支持 send → None）
                    push(Value());
                    g->locals = std::move(frame.locals);
                    g->cells = std::move(frame.cells);
                    g->derefs = std::move(frame.derefs);
                    g->stack = std::move(frame.stack);
                    g->ip = frame.ip;
                    g->tryStack = frame.tryStack;
                    g->curExc = frame.curExc;
                    g->module = frame.module;
                    g->defers = std::move(frame.defers);
                    g->started = true;
                    callStack.pop_back();
                    g_yieldedValue = yielded;
                    return yieldMark();
                }
                case OP_ASSERT: {
                    uint8_t hasMsg = frame.rdU8();
                    Value msg;
                    if (hasMsg) msg = pop();
                    Value test = pop();
                    if (!truthyOf(test)) {
                        std::string m = hasMsg ? strValue(msg) : std::string("断言失败");
                        throw RuntimeError(strfmt("AssertionError: ", m));
                    }
                    break;
                }
                case OP_IMPORT_MODULE: {
                    uint32_t mi = frame.rdU32();
                    push(Value(loadModule(mi)));
                    break;
                }
                case OP_IMPORT_STAR: {
                    uint32_t mi = frame.rdU32();
                    Value modV(loadModule(mi));
                    if (!frame.module)
                        throw RuntimeError("ImportError: 当前上下文没有模块命名空间，无法 import *");
                    ModuleObj* src = modV.as<ModuleObj>();
                    std::vector<std::string> want;
                    Value allV;
                    bool useAll = src->getGlobal("__all__", allV);
                    if (useAll) {
                        const std::vector<Value>* items = nullptr;
                        if (allV.isObj() && allV.u.obj->type == ObjType::List)
                            items = &allV.as<ListObj>()->items;
                        else if (allV.isObj() && allV.u.obj->type == ObjType::Tuple)
                            items = &allV.as<TupleObj>()->items;
                        if (!items)
                            throw RuntimeError(strfmt(
                                "ImportError: 模块 '", src->name, "' 的 __all__ 必须是字符串列表"));
                        for (auto& it : *items) {
                            if (!it.isObj() || it.u.obj->type != ObjType::Str)
                                throw RuntimeError(strfmt(
                                    "ImportError: 模块 '", src->name, "' 的 __all__ 含非字符串项"));
                            want.push_back(it.as<StrObj>()->s);
                        }
                    } else {
                        src->globals.forEach([&](uint32_t k, const Value&) {
                            want.push_back(uidName(k));
                        });
                    }
                    for (auto& nm : want) {
                        if (!useAll && !nm.empty() && nm[0] == '_') continue;
                        Value v;
                        if (!src->getGlobal(nm, v))
                            throw RuntimeError(strfmt(
                                "ImportError: 模块 '", src->name, "' 没有属性 '", nm, "'"));
                        frame.module->setGlobal(nm, v);
                    }
                    break;
                }
                case OP_IMPORT_ATTR: {
                    uint32_t ni = frame.rdU32();
                    Value mod = pop();
                    Value out;
                    if (!loadAttr(*this, mod, names[ni], out))
                        throw RuntimeError(strfmt("ImportError: 模块没有属性 '", names[ni], "'"));
                    push(out);
                    break;
                }
                case OP_IMPORT_KIND: {
                    uint32_t ni = frame.rdU32();
                    uint8_t ik = frame.rdU8();
                    Value mod = pop();
                    Value out;
                    if (!loadAttr(*this, mod, names[ni], out))
                        throw RuntimeError(strfmt("ImportError: 模块没有属性 '", names[ni], "'"));
                    std::string actual;
                    if (!importKindMatches(out, ik, actual)) {
                        std::string modName = "?";
                        if (mod.isObj() && mod.u.obj->type == ObjType::Module)
                            modName = mod.as<ModuleObj>()->name;
                        throw RuntimeError(strfmt(
                            "ImportError: import ", importKindName(ik), " 无法导入模块 '",
                            modName, "' 的 '", names[ni], "'（它是 ", actual, "，不是 ",
                            importKindName(ik), " 声明）"));
                    }
                    push(out);
                    break;
                }
                case OP_IMPORT_KIND_STAR: {
                    uint8_t ik = frame.rdU8();
                    Value modV = pop();
                    if (!modV.isObj() || modV.u.obj->type != ObjType::Module)
                        throw RuntimeError("ImportError: import kind mod.* 需要模块");
                    ModuleObj* src = modV.as<ModuleObj>();
                    if (!frame.module)
                        throw RuntimeError("ImportError: 当前上下文没有模块命名空间");
                    std::vector<std::string> want;
                    src->globals.forEach([&](uint32_t k, const Value&) {
                        want.push_back(uidName(k));
                    });
                    (void)ik;   // 通配导入：kind 只是标注，导入全部公开符号
                    for (auto& nm : want) {
                        if (!nm.empty() && nm[0] == '_') continue;
                        Value v;
                        if (!src->getGlobal(nm, v)) continue;
                        frame.module->setGlobal(nm, v);
                    }
                    break;
                }
                case OP_LOAD_LOCALS: {
                    if (frame.module && (frame.fn->flags & FF_MODULE)) {
                        auto* d = new DictObj();
                        frame.module->globals.forEach([&](uint32_t k, const Value& v) {
                            d->set(Value(new StrObj(uidName(k))), v);
                        });
                        push(Value(d));
                    } else {
                        auto* d = new DictObj();
                        for (size_t i = 0; i < frame.locals.size(); i++) {
                            uint32_t ni = i < fn.local_names.size() ? fn.local_names[i] : UINT32_MAX;
                            if (ni == UINT32_MAX) continue;
                            if (frame.locals[i].isUnbound()) continue;
                            d->set(Value(new StrObj(names[ni])), frame.locals[i]);
                        }
                        push(Value(d));
                    }
                    break;
                }
                case OP_TYPE_CHECK: {
                    uint32_t di = frame.rdU32();
                    uint8_t mode = frame.rdU8();
                    const std::string& desc = prog->consts[di].s;
                    Value v = pop();
                    if (mode == 0) {
                        // 装箱值 as 标量 → 拆箱
                        if (v.isObj() && v.u.obj->type == ObjType::Instance) {
                            auto* bi = v.as<InstanceObj>();
                            if (bi->cls && bi->cls->isBuiltin) {
                                if (Value* vp = bi->attr(LAX_UID("value"))) {
                                    Value un = *vp;
                                    bool ok = typeCheckDesc(*this, desc, un);
                                    if (ok) { push(un); break; }
                                    if (desc == "string") { push(Value(new StrObj(strValue(un)))); break; }
                                }
                            }
                        }
                        // as：先尝试标量转换
                        if (desc == "string" && !v.isObj()) {
                            push(Value(new StrObj(strValue(v))));
                            break;
                        }
                        if (desc == "int") {
                            if (v.isFloat()) { push(Value((int64_t)v.u.d)); break; }
                            if (v.isBool()) { push(Value((int64_t)(v.u.b ? 1 : 0))); break; }
                            if (v.isObj() && v.u.obj->type == ObjType::Str) {
                                auto& s = v.as<StrObj>()->s;
                                try {
                                    size_t p = 0;
                                    long long r = stoll(s, &p, 10);
                                    if (p == s.size()) { push(Value((int64_t)r)); break; }
                                } catch (...) {}
                            }
                        }
                        if (desc == "float" && v.isInt()) { push(Value((double)v.u.i)); break; }
                        bool ok = typeCheckDesc(*this, desc, v);
                        if (!ok)
                            throw RuntimeError(strfmt("TypeError: 值 ", reprValue(v),
                                                      " 不能断言为类型 '", desc, "'"));
                        push(v);
                    } else if (mode == 1) {
                        // satisfies：仅检查
                        if (!typeCheckDesc(*this, desc, v))
                            throw RuntimeError(strfmt("TypeError: 值 ", reprValue(v),
                                                      " 不满足类型 '", desc, "'"));
                        push(v);
                    } else {
                        // instanceof → bool
                        push(Value(typeCheckDesc(*this, desc, v)));
                    }
                    break;
                }
                case OP_NON_NULL: {
                    Value v = pop();
                    if (v.isNone())
                        throw RuntimeError("NonNullError: 断言值不为 null");
                    push(v);
                    break;
                }
                case OP_TYPEOF: {
                    Value v = pop();
                    push(Value(new StrObj(typeNameOf(v))));
                    break;
                }
                case OP_CHAN_SEND: {
                    Value val = pop();
                    Value ch = pop();
                    if (!ch.isObj() || ch.u.obj->type != ObjType::Channel)
                        throw RuntimeError("TypeError: 不是通道");
                    ch.as<ChanObj>()->send(*this, val);
                    break;
                }
                case OP_CHAN_RECV: {
                    Value ch = pop();
                    if (!ch.isObj() || ch.u.obj->type != ObjType::Channel)
                        throw RuntimeError("TypeError: 不是通道");
                    Value out;
                    bool ok = ch.as<ChanObj>()->recv(*this, out);
                    if (!ok) push(Value());   // 关闭且空 → None
                    else push(out);
                    break;
                }
                case OP_CHAN_TRY_RECV: {
                    Value ch = pop();
                    if (!ch.isObj() || ch.u.obj->type != ObjType::Channel)
                        throw RuntimeError("TypeError: 不是通道");
                    Value out;
                    bool ok = ch.as<ChanObj>()->tryRecv(out);
                    if (ok) { push(out); push(Value(true)); }
                    else { push(Value()); push(Value(false)); }
                    break;
                }
                case OP_CHAN_TRY_SEND: {
                    Value val = pop();
                    Value ch = pop();
                    if (!ch.isObj() || ch.u.obj->type != ObjType::Channel)
                        throw RuntimeError("TypeError: 不是通道");
                    bool ok = ch.as<ChanObj>()->trySend(val);
                    push(Value(ok));
                    break;
                }
                case OP_GO: case OP_DEFER: {
                    uint8_t isMethod = frame.rdU8();
                    uint16_t npos = frame.rdU16();
                    uint16_t nkw = frame.rdU16();
                    std::vector<uint32_t> kwIdx(nkw);
                    for (uint16_t i = 0; i < nkw; i++) kwIdx[i] = frame.rdU32();
                    size_t n = stack.size();
                    size_t extra = isMethod ? 2 : 1;   // func (+ self)
                    size_t need = (size_t)npos + nkw + extra;
                    if (n < need) throw RuntimeError("内部错误：栈下溢");
                    size_t funcIdx = n - need;
                    Value callable = std::move(stack[funcIdx]);
                    Value selfMarker;
                    if (isMethod) selfMarker = std::move(stack[funcIdx + 1]);
                    CallArgs args;
                    // 同上：预留 self 的位置，避免 insert(begin) 重新分配
                    args.pos.reserve(npos + (isMethod ? 1 : 0));
                    if (nkw) args.kw.reserve(nkw);
                    size_t posBase = funcIdx + extra;
                    for (uint16_t i = 0; i < npos; i++)
                        args.pos.push_back(std::move(stack[posBase + i]));
                    for (uint16_t i = 0; i < nkw; i++)
                        args.kw.emplace_back(names[kwIdx[i]], std::move(stack[n - nkw + i]));
                    stack.resize(funcIdx);
                    if (isMethod && !selfMarker.isNone())
                        args.pos.insert(args.pos.begin(), selfMarker);
                    if (op == OP_GO) {
                        // 线程即将出现：引用计数从此改走原子路径（见 value.h）
                        g_sharedRefs.store(true, std::memory_order_relaxed);
                        // 结构化并发：创建带共享状态的任务，go 返回可 join 的句柄。
                        // 共享状态由 shared_ptr 持有，句柄丢弃也不影响任务完成。
                        auto state = std::make_shared<TaskState>();
                        {
                            // 登记，供 ~VM 等待；顺手清掉已完成的历史任务
                            std::lock_guard<std::mutex> lk(taskMu);
                            for (size_t i = liveTasks.size(); i-- > 0;)
                                if (!liveTasks[i] || liveTasks[i]->done.load(std::memory_order_acquire))
                                    liveTasks.erase(liveTasks.begin() + i);
                            liveTasks.push_back(state);
                        }
                        auto* task = new TaskObj(state);
                        // prog 是 thread_local：必须在创建线程里取出当前值，
                        // 再带进子线程（见 vm.h）。
                        const IRProgram* spawnProg = prog;
                        task->thread = std::thread([this, callable, args, state, spawnProg]() mutable {
                            // 每线程独立标志：子线程禁用 JIT，避免并发写 JIT 引擎
                            inGoroutine = true;
                            prog = spawnProg;   // 子线程的"当前程序"从这里起步
                            Value result;
                            std::string error;
                            Value raised;
                            try {
                                result = callValue(callable, args);
                            } catch (RaisedException& e) {
                                // 保留异常对象本身，join() 时按原类型重抛
                                raised = e.exc;
                                error = e.text;
                            } catch (XError& e) {
                                error = e.what();
                            } catch (std::exception& e) {
                                error = e.what();
                            }
                            {
                                std::lock_guard<std::mutex> lk(state->mu);
                                state->result = std::move(result);
                                state->error = std::move(error);
                                state->exc = std::move(raised);
                                state->done = true;
                            }
                            state->cv.notify_all();
                        });
                        push(Value(task));   // 接管引用
                    } else {
                        frame.defers.emplace_back(std::move(callable), std::move(args));
                    }
                    break;
                }
                case OP_AWAIT: {
                    Value v = pop();
                    if (v.isObj() && v.u.obj->type == ObjType::Generator) {
                        // 协程驱动到完成，取最后 yield 值
                        auto* g = v.as<GeneratorObj>();
                        Value last;
                        try {
                            while (true) last = generatorNext(g);
                        } catch (StopIterationSignal&) { /* 正常耗尽 */ }
                          // 只接住 StopIterationSignal：生成器体内真正的运行时
                          // 错误必须照常向上抛（之前 catch(XError&) 会吞掉它）
                        push(last);
                    } else {
                        push(v);   // 非协程直接返回
                    }
                    break;
                }
                case OP_PUSH_TRY: {
                    uint32_t hi = frame.rdU32();
                    frame.tryStack.emplace_back(hi, (uint32_t)stack.size());
                    break;
                }
                case OP_POP_TRY: {
                    if (!frame.tryStack.empty()) frame.tryStack.pop_back();
                    break;
                }
                case OP_EXC_MATCH: {
                    // except 子句类型检查专用：等价于 isinstance(exc, cls)。
                    // 内建异常类的 ExceptionObj 直接走 excTypeMatch（沿静态父链比较），
                    // 并在原槽位改写结果，省掉两次 pop 和一次 push。
                    const size_t sz = stack.size();
                    if (sz >= 2) {
                        const Value& cv = stack[sz - 1];
                        const Value& ev = stack[sz - 2];
                        bool m;
                        if (cv.isObj() && cv.u.obj->type == ObjType::Class &&
                            cv.as<ClassObj>()->isException &&
                            ev.isObj() && ev.u.obj->type == ObjType::ExceptionObj) {
                            m = excTypeMatch(ev, cv.as<ClassObj>()->name);
                        } else {
                            m = isInstanceValue(*this, ev, cv);
                        }
                        stack[sz - 2] = Value(m);
                        stack.pop_back();
                        break;
                    }
                    Value clsV = pop();
                    Value exc = pop();
                    push(Value(isInstanceValue(*this, exc, clsV)));
                    break;
                }
                case OP_SET_ATTRS: {
                    // 轻量属性元表登记：u8 kind(0=对象/类, 1=类字段), u16 n
                    // 栈: target, [field_name], name1, value1, ..., nameN, valueN
                    uint8_t kind = frame.rdU8();
                    uint16_t n = frame.rdU16();
                    size_t need = 1 + (kind == 1 ? 1 : 0) + 2 * (size_t)n;
                    if (stack.size() < need) break;
                    size_t base = stack.size() - need;
                    Value target = stack[base];
                    std::string fieldName;
                    size_t off = base + 1;
                    if (kind == 1) fieldName = strValue(stack[off++]);
                    std::vector<std::pair<std::string, Value>> pairs;
                    pairs.reserve(n);
                    for (uint16_t i = 0; i < n; i++) {
                        std::string an = strValue(stack[off++]);
                        Value av = stack[off++];
                        pairs.emplace_back(std::move(an), std::move(av));
                    }
                    stack.resize(base);
                    if (kind == 1) {
                        if (target.isObj() && target.u.obj->type == ObjType::Dict) {
                            auto* d = target.as<DictObj>();
                            DictObj* fld = new DictObj();
                            Value existing;
                            if (d->getStr(fieldName, existing) &&
                                existing.isObj() && existing.u.obj->type == ObjType::Dict)
                                fld = existing.as<DictObj>();
                            for (auto& [an, av] : pairs) fld->setStr(an, av);
                            d->setStr(fieldName, Value(fld));
                        }
                    } else if (kind == 3) {
                        // extension type 块：写入扩展方法槽（方法调用兜底），
                        // 同时写入用户类方法表 cls->methods，使 Swift 计算属性
                        // 脱糖出的 __get_<name> / __set_<name> 与下标 __getitem__ 可被属性分发命中。
                        auto& tbl = extMethods[typeKeyOf(target)];
                        for (auto& [an, av] : pairs) {
                            uint32_t uid = internUid(an);
                            tbl[uid] = av;
                            if (target.isObj() && target.u.obj->type == ObjType::Class) {
                                auto* cls = static_cast<ClassObj*>(target.u.obj);
                                if (!cls->isBuiltin) {
                                    if (av.isObj() && av.u.obj->type == ObjType::Func)
                                        cls->setMethod(an, av);
                                    else {
                                        cls->attrs[uid] = av;
                                        cls->invalidateMemberCaches();
                                    }
                                }
                            }
                        }
                    } else if (kind == 2) {
                        // 扩展方法槽：按类型 id 登记，O(1) 查表。
                        // 编译期已拦截能静态判定的冲突；这里兜底动态目标（如
                        // type() 构造的类 / 跨模块 extend），拒绝静默覆盖。
                        auto& tbl = extMethods[typeKeyOf(target)];
                        for (auto& [an, av] : pairs) {
                            uint32_t uid = internUid(an);
                            if (tbl.count(uid))
                                throw RuntimeError(strfmt(
                                    "扩展方法冲突：类型上已注册方法 '", an,
                                    "'（重复 extend），不静默覆盖"));
                            if (target.isObj() && target.u.obj->type == ObjType::Class) {
                                auto* cls = static_cast<ClassObj*>(target.u.obj);
                                Value old;
                                if (findClassMethodUid(cls, uid, old))
                                    throw RuntimeError(strfmt(
                                        "扩展方法冲突：类已有方法 '", an, "'，不静默覆盖"));
                                if (cls->isBuiltin && cls->builtinType >= 0 &&
                                    methodByUid((ObjType)cls->builtinType, uid))
                                    throw RuntimeError(strfmt(
                                        "扩展方法冲突：内建类型已有方法 '", an, "'，不静默覆盖"));
                            }
                            tbl[uid] = av;
                        }
                    } else if (target.isObj()) {
                        Obj* o = target.u.obj;
                        if (o->type == ObjType::Func) {
                            auto* f = static_cast<FuncObj*>(o);
                            for (auto& [an, av] : pairs) f->metaAttrs[an] = av;
                        } else if (o->type == ObjType::Class) {
                            auto* c = static_cast<ClassObj*>(o);
                            for (auto& [an, av] : pairs) c->metaAttrs[an] = av;
                        } else if (o->type == ObjType::Instance) {
                            auto* inst = static_cast<InstanceObj*>(o);
                            if (inst->cls)
                                for (auto& [an, av] : pairs) inst->cls->metaAttrs[an] = av;
                        }
                    }
                    break;
                }
                case OP_RAISE: {
                    // 不再 throw：先在本帧的异常表里找 handler（绝大多数
                    // try/except 都在同一帧内），命中就就地跳转；接不住才
                    // 走 propagateExc 交给上一层。
                    Value exc = std::move(stack.back());
                    stack.pop_back();
                    if (!exc.isObj() || exc.u.obj->type != ObjType::ExceptionObj)
                        exc = normalizeExceptionValue(exc);
                    // 内联最常见的单 handler 且不做类型过滤（type=*）的同帧分发，
                    // 省掉一次 dispatchException 函数调用与循环查找。
                    if (!frame.tryStack.empty() && frame.fn &&
                        !frame.fn->excTable.empty()) {
                        const auto& ti = frame.tryStack.back();
                        if (ti.first < frame.fn->excTable.size()) {
                            const ExcHandlerEntry& e = frame.fn->excTable[ti.first];
                            if (e.typeIdx == UINT32_MAX && frame.insnIp >= e.start &&
                                frame.insnIp < e.end && e.target != frame.insnIp) {
                                const uint32_t base = ti.second;
                                if (base <= stack.size()) stack.resize(base);
                                frame.tryStack.pop_back();
                                frame.curExc = exc;
                                frame.ip = e.target;
                                frame.insnIp = e.target;
                                frame.stack.push_back(exc);
                                lastBacktrace.clear();
                                break;
                            }
                        }
                    }
                    if (dispatchException(frame, exc)) { lastBacktrace.clear(); break; }
                    return propagateExc(std::move(exc));
                }
                case OP_RERAISE: {
                    if (frame.curExc.isNone())
                        throw RuntimeError("RuntimeError: 没有活动的异常可重新抛出");
                    Value exc = frame.curExc;
                    if (dispatchException(frame, exc)) { lastBacktrace.clear(); break; }
                    return propagateExc(std::move(exc));
                }
                case OP_HALT: {
                    callStack.pop_back();
                    return Value();
                }
                case OP_MAKE_CONCEPT: {
                    uint32_t ni = frame.rdU32();
                    uint32_t ci = frame.rdU32();
                    auto* cc = new ClassObj();
                    cc->name = names[ni];
                    cc->isConcept = true;
                    cc->conceptMethods = (ci < consts.size() && consts[ci].type == KC_STR)
                                             ? consts[ci].s : std::string();
                    push(Value(cc));
                    break;
                }
                default:
                    // 不要在这里 pop：下面的 catch(RuntimeError&) 会再 pop 一次，
                    // 导致多弹一层（回溯里留下悬垂 Frame*），callStack 为空时更是 UB
                    throw RuntimeError(strfmt("未知指令: ", (int)op));
            }
        }
      } catch (RaisedException& re) {
        // C++ 助手（loadAttr / binaryOpValues / 原生函数…）抛上来的 x-lang 异常：
        // 先在本帧找 handler，接不住就走待传播槽返回 excMark()，不再 throw。
        if (dispatchException(frame, re.exc)) { lastBacktrace.clear(); continue; }
        return propagateExc(std::move(re.exc));
      } catch (RuntimeError& e) {
        // 运行时错误同样是可捕获的异常：按消息前缀归类（"ZeroDivisionError: ..."）
        if (!fn.excTable.empty() && dispatchException(frame, runtimeErrorToException(e))) {
            lastBacktrace.clear();
            continue;
        }
        if (lastBacktrace.empty()) lastBacktrace = backtrace();
        runDefers(frame);
        callStack.pop_back();
        throw;
      } catch (...) {
        if (lastBacktrace.empty()) lastBacktrace = backtrace();
        runDefers(frame);
        callStack.pop_back();
        throw;
      }
    }
}

// ---------------------------------------------------------------- 调用
// callValue：C++ 助手（loadAttr / binaryOpValues / 原生函数 / 迭代器…）用的
// 入口，语义不变 —— 失败仍然抛 C++ 异常。内部先走不抛的 callValueImpl，
// 若子帧用「待传播槽 + excMark()」把 x-lang 异常交上来，就在这里转回
// RaisedException。于是解释器帧链内部不再有 C++ 栈展开，只有穿过 C++ 助手
// 时才付一次 throw 的代价。
Value VM::callValue(const Value& callable, CallArgs& args) {
    Value r = callValueImpl(callable, args);
    if (isExcMark(r)) throw RaisedException(takePendingExc());
    return r;
}

static inline uint32_t valueFieldUidCached() {
    static const uint32_t u = LAX_UID("value");
    return u;
}

Value VM::callValueImpl(const Value& callable, CallArgs& args) {
    if (!callable.isObj())
        throw RuntimeError(strfmt("TypeError: '", typeNameOf(callable), "' 不可调用"));
    Obj* o = callable.u.obj;
    switch (o->type) {
        case ObjType::Func: {
            auto* f = static_cast<FuncObj*>(o);
            if (f->native) return f->native(*this, args);
            // 无关键字参数的字节码函数走 callFast：省掉 bindArgs 的位掩码/名字比对，
            // 以及 callFunction 里的通用帧准备。异常仍按 callValueImpl 约定以
            // excMark + pendingExc 交回（callFast 内部就是 execFrame）。
            if (args.kw.empty()) {
                Value jres;
                if (callJitEntry(f, args.pos.data(), args.pos.size(), jres)) return jres;
                return callFast(f, args.pos.data(), args.pos.size());
            }
            return callFunction(f, args);
        }
        case ObjType::BoundMethod: {
            auto* bm = static_cast<BoundMethodObj*>(o);
            if (bm->func.isObj() && bm->func.u.obj->type == ObjType::Func) {
                auto* f = bm->func.as<FuncObj>();
                // 字节码与原生类方法统一约定：self 作为第 0 个位置参数。
                // 原先 native 分支不注入 self，导致 `m = obj.method; m()` 这类
                // 「取方法值再调用」丢失接收者（SQL/Random 等原生类方法直接报错）。
                CallArgs a2;
                a2.pos.reserve(args.pos.size() + 1);
                a2.pos.push_back(bm->self);
                for (auto& x : args.pos) a2.pos.push_back(x);
                a2.kw = args.kw;
                if (f->native) return f->native(*this, a2);
                return callFunction(f, a2);
            }
            throw RuntimeError("无效的方法对象");
        }
        case ObjType::Class: {
            auto* cls = static_cast<ClassObj*>(o);
            if (cls->isBuiltin) {
                // 类型转换
                const std::string& n = cls->name;
                Value arg = args.pos.empty() ? Value() : args.pos[0];
                if (n == "int") {
                    if (arg.isInt()) return arg;
                    if (arg.isFloat()) {
                        double d = arg.u.d;
                        if (d != d) throw RuntimeError("ValueError: 无法将 NaN 转换为 int");
                        if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0))
                            throw RuntimeError("OverflowError: 浮点数超出 int 范围");
                        return Value((int64_t)d);
                    }
                    if (arg.isBool()) return Value((int64_t)(arg.u.b ? 1 : 0));
                    if (arg.isObj() && arg.u.obj->type == ObjType::Str) {
                        auto& s = arg.as<StrObj>()->s;
                        int base = 10;
                        if (args.pos.size() >= 2 && args.pos[1].isInt())
                            base = (int)args.pos[1].u.i;
                        try {
                            size_t pos = 0;
                            long long v = stoll(s, &pos, base);
                            if (pos != s.size())
                                throw std::invalid_argument("");
                            return Value((int64_t)v);
                        } catch (...) {
                            throw RuntimeError(strfmt("ValueError: 无效的字面量: '", s, "'"));
                        }
                    }
                    throw RuntimeError(strfmt("ValueError: 无法转换为 int: ", typeNameOf(arg)));
                }
                if (n == "float") {
                    if (arg.isFloat()) return arg;
                    if (arg.isInt()) return Value((double)arg.u.i);
                    if (arg.isBool()) return Value(arg.u.b ? 1.0 : 0.0);
                    if (arg.isObj() && arg.u.obj->type == ObjType::Str) {
                        auto& s = arg.as<StrObj>()->s;
                        try {
                            size_t pos = 0;
                            double v = stod(s, &pos);
                            if (pos != s.size()) throw std::invalid_argument("");
                            return Value(v);
                        } catch (...) {
                            throw RuntimeError(strfmt("ValueError: 无效的字面量: '", s, "'"));
                        }
                    }
                    throw RuntimeError(strfmt("ValueError: 无法转换为 float: ", typeNameOf(arg)));
                }
                if (n == "str") {
                    if (arg.isObj() && arg.u.obj->type == ObjType::Str) return arg;
                    return Value(new StrObj(strValue(arg)));
                }
                if (n == "bool") return Value(truthyOf(arg));
                if (n == "list") {
                    auto* l = new ListObj();
                    if (arg.isNone()) return Value(l);
                    Value it = makeIterator(*this, arg);
                    Value item;
                    bool has = false;
                    while (iterNext(*this, it, item, has)) l->items.push_back(item);
                    return Value(l);
                }
                if (n == "tuple") {
                    auto* t = new TupleObj();
                    if (arg.isNone()) return Value(t);
                    Value it = makeIterator(*this, arg);
                    Value item;
                    bool has = false;
                    while (iterNext(*this, it, item, has)) t->items.push_back(item);
                    return Value(t);
                }
                if (n == "set") {
                    auto* s = new SetObj();
                    if (arg.isNone()) return Value(s);
                    Value it = makeIterator(*this, arg);
                    Value item;
                    bool has = false;
                    while (iterNext(*this, it, item, has)) s->add(item);
                    return Value(s);
                }
                if (n == "dict") {
                    auto* d = new DictObj();
                    if (!arg.isNone()) {
                        if (arg.isObj() && arg.u.obj->type == ObjType::Dict) {
                            for (auto& e : arg.as<DictObj>()->entries) d->set(e.first, e.second);
                        } else {
                            Value it = makeIterator(*this, arg);
                            Value item;
                            bool has = false;
                            while (iterNext(*this, it, item, has)) {
                                if (item.isObj() && item.u.obj->type == ObjType::Tuple &&
                                    item.as<TupleObj>()->items.size() == 2)
                                    d->set(item.as<TupleObj>()->items[0],
                                           item.as<TupleObj>()->items[1]);
                                else
                                    throw RuntimeError("dict() 的元素必须是键值对");
                            }
                        }
                    }
                    return Value(d);
                }
                if (n == "Integer" || n == "Double" || n == "Boolean" || n == "String") {
                    // 装箱构造：Integer(7) → Instance{attrs.value=标量}
                    auto* inst = new InstanceObj();
                    inst->setClass(cls);
                    Value arg = args.pos.empty() ? Value() : args.pos[0];
                    if (n == "Integer") {
                        if (arg.isInt()) inst->setAttr(LAX_UID("value"), arg);
                        else if (arg.isFloat()) inst->setAttr(LAX_UID("value"), Value((int64_t)arg.u.d));
                        else if (arg.isBool()) inst->setAttr(LAX_UID("value"), Value((int64_t)(arg.u.b ? 1 : 0)));
                        else if (arg.isObj() && arg.u.obj->type == ObjType::Str) {
                            try {
                                inst->setAttr(LAX_UID("value"), Value((int64_t)stoll(arg.as<StrObj>()->s)));
                            } catch (...) { throw RuntimeError("无法转换为 Integer"); }
                        } else throw RuntimeError("无法转换为 Integer");
                    } else if (n == "Double") {
                        if (arg.isNum()) inst->setAttr(LAX_UID("value"), Value(arg.isInt() ? (double)arg.u.i : arg.u.d));
                        else if (arg.isObj() && arg.u.obj->type == ObjType::Str) {
                            try { inst->setAttr(LAX_UID("value"), Value(stod(arg.as<StrObj>()->s))); }
                            catch (...) { throw RuntimeError("无法转换为 Double"); }
                        } else throw RuntimeError("无法转换为 Double");
                    } else if (n == "Boolean") {
                        inst->setAttr(LAX_UID("value"), Value(truthy(arg)));
                    } else {
                        inst->setAttr(LAX_UID("value"), Value(new StrObj(strValue(arg))));
                    }
                    return Value(inst);
                }
                if (n == "range") {
                    if (args.pos.empty()) throw RuntimeError("range() 需要参数");
                    size_t nArgs = args.pos.size() > 3 ? 3 : args.pos.size();
                    for (size_t i = 0; i < nArgs; i++)
                        if (!args.pos[i].isInt())
                            throw RuntimeError(strfmt(
                                "TypeError: range() 的参数必须是整数，得到 ",
                                typeNameOf(args.pos[i])));
                    auto* r = new RangeObj();
                    if (args.pos.size() == 1) { r->start = 0; r->stop = args.pos[0].u.i; r->step = 1; }
                    else { r->start = args.pos[0].u.i; r->stop = args.pos[1].u.i;
                        r->step = args.pos.size() >= 3 ? args.pos[2].u.i : 1; }
                    if (r->step == 0) throw RuntimeError("range() 步长不能为 0");
                    return Value(r);
                }
                if (n == "bytearray" || n == "bytes") {
                    // bytearray(n) → n 个零字节；bytearray(s) → s 的字节；
                    // 其余按可迭代的 0..255 整数序列处理
                    auto* b = new ByteArrayObj();
                    b->frozen = (n == "bytes");
                    if (args.pos.empty() || arg.isNone()) return Value(b);
                    if (arg.isInt()) {
                        if (arg.u.i < 0) throw RuntimeError("ValueError: 长度不能为负");
                        b->d.assign((size_t)arg.u.i, 0);
                        return Value(b);
                    }
                    if (arg.isObj() && arg.u.obj->type == ObjType::ByteArray) {
                        b->d = arg.as<ByteArrayObj>()->d;
                        return Value(b);
                    }
                    appendBytesFrom(*this, b->d, arg, n.c_str());
                    return Value(b);
                }
                throw RuntimeError(strfmt("无法构造 ", n));
            }
            // 内建异常类：直接构造轻量异常对象（带类型名与消息）
            if (cls->isException && isBuiltinExceptionName(cls->name)) {
                std::string m;
                if (!args.pos.empty()) {
                    if (args.pos.size() == 1) m = strValue(args.pos[0]);
                    else {
                        m = "(";
                        for (size_t i = 0; i < args.pos.size(); i++) {
                            if (i) m += ", ";
                            m += reprValue(args.pos[i]);
                        }
                        m += ")";
                    }
                }
                return makeException(cls->name, m);
            }
            // 用户类：创建实例 + __init__
            {
                auto* inst = new InstanceObj();
                inst->setClass(cls);
                Value self(inst);
                // __init__ 解析结果缓存在类上（含基类链查找）；内建装箱 __init__
                // 只写一个 value 属性，直接内联掉 CallArgs 与 native 调用。
                const bool boxInit = cls->resolveBoxCtor();
                const Value& initFn = cls->ctorInit;
                if (boxInit && args.kw.empty()) {
                    if (!args.pos.empty())
                        inst->setAttr(valueFieldUidCached(), args.pos[0]);
                } else if (initFn.isObj() && initFn.u.obj->type == ObjType::Func) {
                    CallArgs a2;
                    a2.pos.reserve(args.pos.size() + 1);
                    a2.pos.push_back(self);
                    for (auto& x : args.pos) a2.pos.push_back(x);
                    a2.kw = args.kw;
                    if (isExcMark(callValueImpl(initFn, a2))) return excMark();
                }
                if (cls->isException) {
                    // 异常实例：暴露 message / args，方便 except ... as e 里读取
                    if (!inst->attr(LAX_UID("message"))) {
                        std::string m = args.pos.empty() ? std::string() : strValue(args.pos[0]);
                        inst->setAttr(LAX_UID("message"), Value(makeStr(m)));
                    }
                    if (!inst->attr(LAX_UID("args"))) {
                        auto* argl = new ListObj();
                        for (auto& x : args.pos) argl->items.push_back(x);
                        inst->setAttr(LAX_UID("args"), Value(argl));
                    }
                }
                return self;
            }
        }
        case ObjType::Instance: {
            auto* inst = static_cast<InstanceObj*>(o);
            // __call__
            Value callFn;
            if (inst->cls && findClassMethodUid(inst->cls, LAX_UID("__call__"), callFn)) {
                CallArgs a2;
                a2.pos.reserve(args.pos.size() + 1);
                a2.pos.push_back(callable);
                for (auto& x : args.pos) a2.pos.push_back(x);
                a2.kw = args.kw;
                return callValueImpl(callFn, a2);   // 可能是 excMark()
            }
            throw RuntimeError(strfmt("TypeError: '", typeNameOf(callable), "' 实例不可调用"));
        }
        default:
            throw RuntimeError(strfmt("TypeError: '", typeNameOf(callable), "' 不可调用"));
    }
}

// 参数中被闭包捕获（cell 化）的变量 → 同步到 cells
static void syncCellParams(std::vector<Value>& locals, std::vector<Value>& cells,
                           const IRFunc& irf) {
    for (size_t i = 0; i < irf.n_params && i < irf.local_names.size(); i++) {
        uint32_t ni = irf.local_names[i];
        if (ni == UINT32_MAX) continue;
        for (size_t j = 0; j < irf.cell_names.size(); j++) {
            if (irf.cell_names[j] == ni && j < cells.size() &&
                cells[j].isObj() && cells[j].u.obj->type == ObjType::Cell) {
                cells[j].as<CellObj>()->v = locals[i];
            }
        }
    }
}

// 运行时泛型约束校验：
// 函数 type_params 中形如 "T:Num" 的条目表示类型参数 T 受 concept Num 约束；
// 若某参数的注解恰为 "T"，则要求实参满足该 concept（方法集）。
// 这是动态语言下的结构化约束检查——不做静态类型推导。
static void checkGenericConstraints(VM& vm, const IRFunc& irf, CallArgs& args) {
    if (irf.type_params.empty() || !vm.prog) return;
    // 解析 T -> 约束描述
    std::unordered_map<std::string, std::string> bounds;
    for (auto& tp : irf.type_params) {
        auto colon = tp.find(':');
        if (colon == std::string::npos) continue;
        std::string name = tp.substr(0, colon);
        std::string bound = tp.substr(colon + 1);
        // 去掉可能的空格
        name.erase(std::remove(name.begin(), name.end(), ' '), name.end());
        bound.erase(std::remove(bound.begin(), bound.end(), ' '), bound.end());
        bounds[name] = bound;
    }
    if (bounds.empty()) return;
    // 检查位置参数：注解为 T 的参数须满足其约束
    const auto& consts = vm.prog->consts;
    size_t n = std::min(irf.param_anno_idx.size(), args.pos.size());
    for (size_t i = 0; i < n; i++) {
        uint32_t ai = irf.param_anno_idx[i];
        if (ai == UINT32_MAX || ai >= consts.size()) continue;
        const std::string& anno = consts[ai].s;
        auto it = bounds.find(anno);
        if (it == bounds.end()) continue;
        // 联合约束 "A|B" 任一满足即可
        bool ok = false;
        auto desc = it->second;
        size_t start = 0;
        while (true) {
            size_t bar = desc.find('|', start);
            std::string one = desc.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
            if (typeCheckDesc(vm, one, args.pos[i])) { ok = true; break; }
            if (bar == std::string::npos) break;
            start = bar + 1;
        }
        if (!ok)
            throw RuntimeError(strfmt("TypeError: 参数 ", i + 1, " 的值不满足泛型约束 '", it->second, "'"));
    }
}

// 调用深度计数（RAII：异常展开时也能正确回退）
namespace {
struct CallDepthGuard {
    int& d;
    explicit CallDepthGuard(int& dd) : d(dd) { ++d; }
    ~CallDepthGuard() { --d; }
};
} // namespace

// 局部变量槽初始化：除形参与待绑定槽外全部置未绑定哨兵。
// 读取未赋值的局部变量因此报 UnboundLocalError（而不是静默拿到 None）。
static inline void initUnboundLocals(std::vector<Value>& locals, size_t from, size_t n) {
    if (locals.size() < n) locals.resize(n);
    for (size_t i = from; i < n; i++) locals[i] = vunbound();
}

Value VM::callFunction(FuncObj* fn, CallArgs& args) {
    if (!fn->fn) throw RuntimeError("无效的函数对象");
    if (callDepth >= MAX_CALL_DEPTH)
        throw RuntimeError(strfmt("RecursionError: 超过最大递归深度 ", MAX_CALL_DEPTH));
    CallDepthGuard depthGuard(callDepth);
    ProgScope progScope(prog, fn->ownerProg);  // 跨程序调用时切换常量/名字池
    const IRFunc& irf = *fn->fn;
    checkGenericConstraints(*this, irf, args);
    if (irf.flags & FF_GENERATOR) {
        // 创建生成器对象（参数立即绑定）
        auto* g = new GeneratorObj();
        fn->incref();           // 生成器自己持有一份引用（Value(Obj*) 不自动 incref）
        g->fnRef = Value(fn);   // 强引用，避免临时函数对象在迭代前被回收
        g->fn = fn;
        g->module = fn->module;
        g->locals.resize(irf.n_locals);
        initUnboundLocals(g->locals, irf.n_params, irf.n_locals);
        for (size_t i = 0; i < irf.n_cells; i++) g->cells.push_back(Value(new CellObj()));
        g->derefs = fn->cells;   // 闭包自由变量
        bindArgs(g->locals, irf, fn->defaults, args, names());
        syncCellParams(g->locals, g->cells, irf);
        return Value(g);
    }
    FrameHold frameHold;
    Frame& frame = *frameHold;
    frame.fn = &irf;
    frame.module = fn->module;
    frame.locals.resize(irf.n_locals);
    initUnboundLocals(frame.locals, irf.n_params, irf.n_locals);
    for (size_t i = 0; i < irf.n_cells; i++) frame.cells.push_back(Value(new CellObj()));
    if (!fn->cells.empty()) frame.derefs = fn->cells;
    bindArgs(frame.locals, irf, fn->defaults, args, names());
    syncCellParams(frame.locals, frame.cells, irf);
    return execFrame(fn, frame);
}

// 帧参数已绑定：JIT（命中已编译版本时）或解释执行。
// 从 callFunction 里拆出来，供 callFast 复用 —— 两条调用路径共用同一段
// JIT 分派 / 调用栈维护逻辑，避免"快路径忘了 push 回溯帧"这类漂移。
// 进入解释器主循环前把值栈恢复成「空 vector」语义：FramePool 为 JIT
// 复用保留了 stack 的 size，解释器栈操作是按 vector size 工作的。
static inline void resetStackForInterpreter(Frame& frame) {
    if (frame.stack.empty()) return;
    for (auto& v : frame.stack) v = Value();
    frame.stack.clear();
}

bool VM::tryExecJit(FuncObj* fn, Frame& frame, Value& out) {
    const IRFunc& irf = *frame.fn;
    if (!jit || !jit->enabled || inGoroutine || (irf.flags & FF_GENERATOR))
        return false;
    // 不再先问 isDisabled（那把锁在每次调用上都要抢一次，采样里
    // 2% + 3% 的 mutex 开销）；resolve 的 thread_local 缓存里已经有
    // 「已判定不可 JIT」的负结果，热路径全程无锁。
    // 已编译结果缓存在 FuncObj 上：递归/闭包每调用一次都少走一次 TLS
    // 缓存查找与常量池切换。
    JitFn jf = (JitFn)fn->jitEntry;
    size_t need = fn->jitSlots;
    if (!jf) {
        // 跨程序调用（exec/包模块）：JIT 编译期把常量**内联**进机器码，
        // 必须用当前 prog（即 fn->ownerProg，由 ProgScope 切好）的常量池。
        const std::vector<IRConst>* savedConsts = jit->consts;
        jit->consts = &prog->consts;
        jf = jit->resolve(&irf, &need);
        jit->consts = savedConsts;
        if (jf) {
            if (need == 0) need = jit->stackSlots(&irf);
            fn->jitEntry = (void*)jf;
            fn->jitSlots = need;
            fn->jitSimple = (irf.n_cells == 0 && irf.n_free == 0 &&
                             irf.type_params.empty() && irf.excTable.empty() &&
                             !(irf.flags & (FF_VARARG | FF_KWARGS | FF_KWONLY | FF_GENERATOR)));
            fn->jitExt = (irf.n_cells == 0 &&
                          irf.type_params.empty() &&
                          !(irf.flags & (FF_VARARG | FF_KWARGS | FF_KWONLY | FF_GENERATOR)));
            fn->jitLiveStack = JitEngine::exactMaxStack(&irf);
        }
    }
    if (!jf) return false;
    // JIT 直接使用 Frame::stack 作为值栈：必须先分配好槽位，
    // 否则 stack.data() 为空（vector 未分配）→ 段错误。
    // 复用帧保留了 size（槽都为 Value()），命中时这里零开销。
    if (need > frame.stack.size()) frame.stack.resize(need);
    Value jret;
    // JIT 路径不经过 execute()，必须在这里自行维护调用栈。
    // 注意：push 必须在 jf() 之前 —— 函数内部抛错时，backtrace()
    // 要能看到"当前帧"这一层，否则回溯会比解释器少一行。
    callStack.push_back(&frame);
    frame.extDerefs = frame.derefs.empty() ? nullptr : frame.derefs.data();
    int r = jf(this, &frame, &jret);
    frame.extDerefs = nullptr;
    if (r != 0 && lastBacktrace.empty()) lastBacktrace = backtrace();
    callStack.pop_back();
    if (r == 0) {
        out = std::move(jret);
        return true;
    }
    // 助手捕获到的 x-lang 异常：JIT 帧已退出（无 unwind table，不能
    // 在生成码里展开）。这里同样不 throw —— 写进待传播槽 + 返回
    // excMark()，让上一层的 execute / callValueImpl / callValue 接着
    // 找 handler（callValue 会把它转回 C++ 异常）。
    if (jitHasRaised()) {
        Value ex;
        jitTakeRaised(&ex);
        setPendingExc(std::move(ex));
        out = excMark();
        return true;
    }
    if (r == 1) throw RuntimeError(jitLastError());
    // r == 2 → 回退解释执行
    return false;
}

Value VM::execFrame(FuncObj* fn, Frame& frame) {
    Value jret;
    if (tryExecJit(fn, frame, jret)) return jret;
    resetStackForInterpreter(frame);
    return execute(frame);
}

// 快速调用：实参是父帧值栈上的连续切片，直接绑定进新帧，不经 CallArgs。
//
// 为什么值得单开一条路径（LAX_SAMPLE 采样）：
//   callFunction 17.6% + bindArgs 7.1% + CallArgs 的 vector 增长 7.1%
//   + locals.resize 7.6% + resolve 4.1%
// 其中 CallArgs 这一层是纯中转：实参从父帧栈 move 进 vector，bindArgs 再
// 从 vector 拷进 locals —— 两次搬运 + 一次堆分配（pos 从 0 容量开始还会
// 1→2→4 反复 realloc）。这里改成「父帧切片 → locals」直拷。
//
// 只覆盖最常见形态：普通用户函数 + 纯位置参数。其余情况（内建函数、
// *args/**kwargs、生成器、泛型约束、缺参数需要报错文案）一律回退通用路径，
// 保证语义只有一份实现。
bool VM::tryBoxConstruct(ClassObj* cls, const Value* argv, size_t npos, bool hasKw,
                         Value& out) {
    if (hasKw || !cls || !cls->resolveBoxCtor()) return false;
    auto* inst = new InstanceObj();
    inst->setClass(cls);
    if (npos > 0) inst->setAttr(valueFieldUidCached(), argv[0]);
    out = Value(inst);
    return true;
}

// callJitEntry 冷尾：仅在生成码返回非 0（异常/报错/回退）时进入。
// 单独 noinline 是为了不把 backtrace() 的 std::string 临时对象、JIT 异常槽
// 处理等冷代码塞进热函数栈帧（实测能让 callJitEntry 减少 2 次 TLS init 调用
// 和栈保护 canary，热路径栈帧缩小一半以上）。
static __attribute__((noinline)) bool callJitEntryColdExit(VM* vm, int r, Value& out) {
    if (r != 0 && VM::lastBacktrace.empty()) VM::lastBacktrace = vm->backtrace();
    if (jitHasRaised()) {
        Value ex;
        jitTakeRaised(&ex);
        vm->setPendingExc(std::move(ex));
        out = excMark();
        return true;
    }
    if (r == 1) throw RuntimeError(jitLastError());
    return false;   // r == 2：回退通用调用路径
}

namespace {
// 极简 JIT 调用专用帧池（仅极简 JIT 调用路径使用，不与解释器 execute 共享）：
// 进入前提 jitSimple 保证 n_cells==0、n_free==0、excTable 为空，且 JIT 支持指令集
// 不含 OP_PUSH_TRY / OP_DEFER / OP_RAISE / OP_STORE_CELL / OP_STORE_DEREF，
// 所以 tryStack / cells / derefs / defers / curExc / progRef 从帧创建到销毁恒为空，
// 归还时只需释放 locals 与 stack 中残留的 TAG_OBJ（非 OBJ 槽位不写内存）。
// 极简 JIT 调用专用帧池（定长裸数组 + 标量计数）：两者均为纯常量初始化，
// local-exec TLS 下直接单条 %fs:offset 寻址，无 __tls_init 守卫与包装函数调用。
// 上限 256 覆盖常规递归深度，超出部分归还时直接 delete；JIT 在 goroutine 内禁用。
thread_local LAX_TLS_IE Frame* g_jitFreeFrames[256];
thread_local LAX_TLS_IE unsigned g_jitFreeCount = 0;

static inline __attribute__((always_inline)) Frame* jitPoolGet() noexcept {
    unsigned c = g_jitFreeCount;
    if (__builtin_expect(c > 0, 1)) {
        g_jitFreeCount = c - 1;
        return g_jitFreeFrames[c - 1];
    }
    return nullptr;
}

// 帧容量准备 / 首次分配的冷函数：noinline 隔离 resize/new 的大段内联代码，
// 使热函数栈帧缩小、寄存器压力降低、不再生成栈保护 canary。
static __attribute__((noinline, no_stack_protector)) Frame* jitPrepFrameSlow(Frame* fp,
                                                                            size_t nLocals,
                                                                            size_t need) {
    if (!fp) fp = new Frame();
    if (fp->locals.size() != nLocals) fp->locals.resize(nLocals);
    if (fp->stack.size() < need) fp->stack.resize(need);
    return fp;
}

static inline __attribute__((always_inline)) void jitPoolPut(Frame* f, size_t liveStack) noexcept {
    Value* __restrict sp = f->stack.data();
    for (size_t i = 0; i < liveStack; i++) {
        if (__builtin_expect(sp[i].tag == TAG_OBJ, 0)) {
            sp[i].u.obj->decref();
            sp[i].tag = TAG_NONE;
        }
    }
    Value* __restrict lp = f->locals.data();
    const size_t ln = f->locals.size();
    for (size_t i = 0; i < ln; i++) {
        if (__builtin_expect(lp[i].tag == TAG_OBJ, 0)) {
            lp[i].u.obj->decref();
            lp[i].tag = TAG_NONE;
        }
    }
    unsigned c = g_jitFreeCount;
    if (__builtin_expect(c < 256, 1)) {
        g_jitFreeFrames[c] = f;
        g_jitFreeCount = c + 1;
    } else {
        delete f;
    }
}

// 扩展池帧归还：除栈槽/locals 外，额外清理 extDerefs 指针与可能残留的 curExc。
static inline __attribute__((always_inline)) void jitPoolPutExt(Frame* f, size_t liveStack) noexcept {
    f->extDerefs = nullptr;
    if (f->curExc.tag != TAG_NONE) f->curExc = Value();
    jitPoolPut(f, liveStack);
}
}   // namespace

// 核心执行帧：返回 0 = 正常返回（out 已写入返回值所有权）；
// -1 = 未执行（参数/状态不符或深度达上限，调用方走通用回退）；
// 其它非 0 = JIT 内部返回码（callee 已执行但异常/出错，jret 已自动析构，调用方负责错误收尾）。
static inline __attribute__((always_inline, no_stack_protector)) int callJitRunFrame(VM* vm, FuncObj* fn, const Value* argv, size_t npos,
                                  Value& out) noexcept {
    const IRFunc& irf = *fn->fn;
    if (__builtin_expect(!fn->jitEntry || !fn->jitSimple || fn->ownerProg != VM::prog ||
                         npos != (size_t)irf.n_params || VM::inGoroutine ||
                         !vm->jit || !vm->jit->enabled ||
                         VM::callDepth >= VM::MAX_CALL_DEPTH, 0))
        return -1;
    auto& cs = VM::callStack;
    ++VM::callDepth;
    Frame* fp = jitPoolGet();
    const size_t nLocals = (size_t)irf.n_locals;
    const size_t stackNeed = fn->jitSlots;
    if (__builtin_expect(!fp || fp->locals.size() != nLocals || fp->stack.size() < stackNeed, 0))
        fp = jitPrepFrameSlow(fp, nLocals, stackNeed);
    fp->fn = &irf;
    fp->module = fn->module;
    Value* __restrict locs = fp->locals.data();
    for (size_t i = 0; i < npos; i++) {
        locs[i].tag = argv[i].tag;
        locs[i].u = argv[i].u;
        if (__builtin_expect(locs[i].tag == TAG_OBJ, 0)) locs[i].u.obj->incref();
    }
    cs.push_back(fp);
    Value jret;
    int r = ((JitFn)fn->jitEntry)(vm, fp, &jret);
    cs.pop_back();
    --VM::callDepth;
    jitPoolPut(fp, fn->jitLiveStack);
    if (__builtin_expect(r == 0, 1)) {
        out.tag = jret.tag;
        out.u = jret.u;
        jret.tag = TAG_NONE;
        jret.u.i = 0;
        return 0;
    }
    return r;
}

// 非 0 返回的无 C++ 抛出冷收尾：直接写入 JIT 错误/异常状态槽（等价旧版经
// pendingExc + excMark + RuntimeError 再 catch 的路径，但无异常展开开销）。
static __attribute__((noinline)) int jitColdExitNoThrow(VM* vm, int r) noexcept {
    if (VM::lastBacktrace.empty()) VM::lastBacktrace = vm->backtrace();
    if (jitHasRaised()) {
        Value ex;
        jitTakeRaised(&ex);
        jitStoreRaisedError(ex, exceptionToString(ex));
        return -1;
    }
    jitStorePlainError(jitLastError());
    return -1;
}

// 供 callNoKwCore 使用的 noexcept 三态极简入口：
//   0 = 成功（out 为返回值）；-1 = JIT 错误（已写入 JIT 错误状态，直接返回 -1）；
//  -2 = 未执行（调用方回退到 callFast）。
static inline __attribute__((always_inline)) int callJitFastNt(VM* vm, FuncObj* fn, const Value* argv, size_t npos,
                                Value& out) noexcept {
    int r = callJitRunFrame(vm, fn, argv, npos, out);
    if (__builtin_expect(r == 0, 1)) return 0;
    if (r == -1) return -2;
    return jitColdExitNoThrow(vm, r);
}

bool VM::callJitEntry(FuncObj* fn, const Value* argv, size_t npos, Value& out) {
    int r = callJitRunFrame(this, fn, argv, npos, out);
    if (r == 0) return true;
    if (r == -1) return false;
    return callJitEntryColdExit(this, r, out);
}

Value VM::callFast(FuncObj* fn, const Value* argv, size_t npos) {
    const IRFunc& irf0 = *fn->fn;
    bool simple = !fn->native && !(irf0.flags & (FF_VARARG | FF_KWARGS | FF_KWONLY | FF_GENERATOR)) &&
                  irf0.type_params.empty() && npos <= (size_t)irf0.n_params &&
                  npos + fn->defaults.size() >= (size_t)irf0.n_params;
    if (!simple) {
        CallArgs args;
        args.pos.assign(argv, argv + npos);
        return callFunction(fn, args);
    }
    if (callDepth >= MAX_CALL_DEPTH)
        throw RuntimeError(strfmt("RecursionError: 超过最大递归深度 ", MAX_CALL_DEPTH));
    CallDepthGuard depthGuard(callDepth);
    ProgScope progScope(prog, fn->ownerProg);
    const IRFunc& irf = irf0;
    FrameHold frameHold;
    Frame& frame = *frameHold;
    frame.fn = &irf;
    frame.module = fn->module;
    frame.locals.resize(irf.n_locals);
    const size_t np = irf.n_params;
    initUnboundLocals(frame.locals, np, irf.n_locals);
    for (size_t i = 0; i < npos; i++) frame.locals[i] = argv[i];
    if (npos < np) {
        const size_t nDef = fn->defaults.size();
        const size_t base = np - nDef;   // 默认值按尾部对齐
        for (size_t i = npos; i < np; i++) frame.locals[i] = fn->defaults[i - base];
    }
    if (irf.n_cells) {
        for (size_t i = 0; i < irf.n_cells; i++) frame.cells.push_back(Value(new CellObj()));
        syncCellParams(frame.locals, frame.cells, irf);
    }
    if (!fn->cells.empty()) frame.derefs = fn->cells;   // 闭包自由变量
    // 已编译过的热函数（递归 / 闭包内层调用每轮都走这里）：直接跑 JIT，
    // 省掉 execFrame 的通用判定与 resetStackForInterpreter。
    if (fn->jitEntry) {
        Value jret;
        if (tryExecJit(fn, frame, jret)) return jret;
    }
    return execFrame(fn, frame);
}

void VM::bindArgs(std::vector<Value>& locals, const IRFunc& irf,
                  const std::vector<Value>& defaults, CallArgs& args,
                  const std::vector<std::string>& nameStrs) {
    size_t np = irf.n_params;
    bool vararg = (irf.flags & FF_VARARG) != 0;
    bool kwargs = (irf.flags & FF_KWARGS) != 0;
    bool kwonly = (irf.flags & FF_KWONLY) != 0;
    // 固定形参数个数（不含 *args / **kwargs 槽位）
    size_t fixed = np - (vararg ? 1 : 0) - (kwargs ? 1 : 0);
    // 仅关键字参数起始 slot：位置实参只能填 [0, maxPos)
    size_t maxPos = kwonly ? (size_t)irf.kwonlyStart : fixed;
    if (maxPos > fixed) maxPos = fixed;
    size_t varargSlot = (size_t)-1, kwargsSlot = (size_t)-1;
    if (vararg) varargSlot = kwargs ? np - 2 : np - 1;
    if (kwargs) kwargsSlot = np - 1;
    // 形参是否已绑定：≤64 个用位掩码（绝大多数函数），避免每次调用一次堆分配
    uint64_t filledMask = 0;
    std::vector<bool> filledBig;
    const bool bigParams = np > 64;
    if (bigParams) filledBig.assign(np, false);
    auto isFilled = [&](size_t i) -> bool {
        return bigParams ? (bool)filledBig[i] : ((filledMask >> i) & 1u) != 0;
    };
    auto setFilled = [&](size_t i) {
        if (bigParams) filledBig[i] = true;
        else filledMask |= (uint64_t)1 << i;
    };
    if (!vararg && args.pos.size() > maxPos)
        throw RuntimeError(strfmt("TypeError: 期望最多 ", maxPos, " 个位置参数，得到 ",
                                  args.pos.size()));
    // 位置参数（仅填 [0, maxPos)，kwonly 槽只能由关键字提供）
    size_t nPosDirect = std::min(args.pos.size(), maxPos);
    for (size_t i = 0; i < nPosDirect; i++) {
        locals[i] = args.pos[i];
        setFilled(i);
    }
    // *args 打包（即使没有多余实参，也要绑定为空元组）
    if (vararg) {
        auto* t = new TupleObj();
        for (size_t i = maxPos; i < args.pos.size(); i++)
            t->items.push_back(args.pos[i]);
        locals[varargSlot] = Value(t);
        setFilled(varargSlot);
    }
    // **kwargs 收集
    auto* kwDict = kwargs ? new DictObj() : nullptr;
    for (auto& [k, v] : args.kw) {
        size_t idx = (size_t)-1;
        for (size_t i = 0; i < fixed; i++) {
            std::string pn = i < irf.local_names.size() && irf.local_names[i] != UINT32_MAX
                                 ? nameStrs[irf.local_names[i]] : "";
            if (pn == k) { idx = i; break; }
        }
        if (idx == (size_t)-1) {
            if (kwDict) { kwDict->set(Value(new StrObj(k)), v); continue; }
            if (vararg) continue;   // 忽略未知 kw（宽松）
            throw RuntimeError(strfmt("TypeError: 关键字参数 '", k, "' 无效"));
        }
        if (isFilled(idx))
            throw RuntimeError(strfmt("TypeError: 参数 '", k, "' 重复"));
        locals[idx] = v;
        setFilled(idx);
    }
    if (kwDict) {
        locals[kwargsSlot] = Value(kwDict);
        setFilled(kwargsSlot);
    }
    size_t nDefaults = defaults.size();
    for (size_t i = 0; i < fixed; i++) {
        if (isFilled(i)) continue;
        if (i >= fixed - nDefaults) {
            locals[i] = defaults[i - (fixed - nDefaults)];
        } else {
            std::string pn = i < irf.local_names.size() && irf.local_names[i] != UINT32_MAX
                                 ? nameStrs[irf.local_names[i]] : "?";
            throw RuntimeError(strfmt("TypeError: 缺少参数 '", pn, "'"));
        }
    }
}

const std::vector<std::string>& VM::names() const { return prog->names; }

// ---------------------------------------------------------------- 生成器
Value VM::generatorNext(GeneratorObj* g) {
    if (g->done) throw StopIterationSignal();
    ProgScope progScope(prog, g->fn ? g->fn->ownerProg : nullptr);
    const IRFunc& irf = *g->fn->fn;
    Frame frame;
    frame.fn = &irf;
    frame.module = g->module;
    frame.gen = g;
    if (!g->started) {
        // 首次：locals 已在 callFunction 中初始化（参数）
        frame.locals = std::move(g->locals);
        frame.cells = std::move(g->cells);
        frame.derefs = g->derefs;
        frame.defers = std::move(g->defers);
        frame.ip = 0;
        g->started = true;
    } else {
        frame.locals = std::move(g->locals);
        frame.cells = std::move(g->cells);
        frame.derefs = std::move(g->derefs);
        frame.stack = std::move(g->stack);
        frame.ip = g->ip;
        frame.tryStack = g->tryStack;
        frame.curExc = g->curExc;
        frame.module = g->module;
        frame.defers = std::move(g->defers);
    }
    Value result = execute(frame);
    if (isExcMark(result)) {
        // 生成器体内 raise 且本帧接不住：生成器作废（Python 语义：抛过异常
        // 的生成器即耗尽），异常按 C++ 语义交给调用方（iterNext / OP_AWAIT）。
        g->done = true;
        throw RaisedException(takePendingExc());
    }
    if (isYieldMark(result)) {
        // 帧状态已由 YIELD 保存回 g
        return g_yieldedValue;
    }
    g->done = true;
    throw StopIterationSignal();
}

// ---------------------------------------------------------------- 模块
ModuleObj* VM::loadModule(uint32_t idx) {
    // 整个加载过程持锁：cache 插入与模块执行都可能被 goroutine 并发触发
    std::lock_guard<std::recursive_mutex> modLk(modMutex);
    if (idx >= prog->modules.size()) throw RuntimeError("内部错误：模块索引越界");
    const auto& m = prog->modules[idx];
    if (m.kind == IRMOD_BUILTIN) return builtinModule(m.name);
    // 文件模块（按 idx 缓存，Value 持有引用）
    if (loadedModules.size() <= idx) loadedModules.resize(idx + 1);
    if (loadedModules[idx].isObj()) {
        loadedModules[idx].u.obj->incref();   // 调用方持有独立引用
        return loadedModules[idx].as<ModuleObj>();
    }
    auto* mod = new ModuleObj(m.name);
    mod->path = m.path;   // 回溯里据此显示"错在哪个文件"
    // 模块自省（Python 惯例）：__name__ 为模块名，__file__ 为源码路径。
    // 否则 `if __name__ == "__main__":` 这类惯用法在被导入的模块里会 NameError。
    mod->setGlobal("__name__", Value(makeStr(m.name)));
    if (!m.path.empty()) mod->setGlobal("__file__", Value(makeStr(m.path)));
    loadedModules[idx] = Value(mod);   // 缓存持有 refcount=1
    // 执行模块函数
    Frame frame;
    frame.fn = &prog->funcs[m.func_idx];
    frame.module = mod;
    frame.locals.resize(frame.fn->n_locals);
    initUnboundLocals(frame.locals, 0, frame.fn->n_locals);
    for (size_t i = 0; i < frame.fn->n_cells; i++) frame.cells.push_back(Value(new CellObj()));
    if (isExcMark(execute(frame))) {
        // 模块体里 raise 且无人接：import 语句的调用方是解释器帧，
        // 这里转回 C++ 异常交给它（execute 的 catch 会再找一层 handler）
        throw RaisedException(takePendingExc());
    }
    mod->incref();   // 调用方持有独立引用
    return mod;
}

ModuleObj* VM::builtinModule(const std::string& name) {
    std::lock_guard<std::recursive_mutex> modLk(modMutex);
    auto it = builtinModules.find(name);
    if (it != builtinModules.end()) {
        it->second.u.obj->incref();   // 调用方持有独立引用
        return it->second.as<ModuleObj>();
    }
    // fiso / socket / openssl 已与 xen 一体编译：直接注册为内置标准库，
    // 不再需要 xen add @rxlang/<name> 或 dlopen 任何 .so。
    if (isNativeBuiltinModule(name)) {
        registerNativeBuiltin(*this, name);
        it = builtinModules.find(name);
        if (it != builtinModules.end()) {
            it->second.u.obj->incref();
            return it->second.as<ModuleObj>();
        }
    }
    ModuleObj* mod = createBuiltinModule(*this, name);
    bool fromNativePkg = false;  // .so 加载路径：模块已由 register_function 缓存，勿重复接管
    if (!mod) {
        // import 2：内置未命中 → 查内嵌包（xen build 焊进来的）→ 查已安装包
        std::vector<uint8_t> irBytes;
        if (prog) {
            for (auto& [pname, pbytes] : prog->embeddedPkgs) {
                if (pname == name) { irBytes = pbytes; break; }
            }
        }
        if (irBytes.empty()) {
            std::string path;
            if (pkgFindInstalledExport(name, irBytes, &path)) { /* 已填充 irBytes */ }
        }
        if (!irBytes.empty()) mod = loadPkgModule(name, irBytes);
        // 原生包：export.e 未命中时，查已安装包的当前平台 .so 并 dlopen。
        // 扩展的 lax_extension_register 会通过 register_function 把模块注册进
        // builtinModules[name]，这里取回。多平台 .so 由安装端按 arch 落地。
        if (!mod) {
            std::string soPath;
            if (pkgFindInstalledSo(name, &soPath)) {
                loadExtension(soPath);
                auto reg2 = builtinModules.find(name);
                if (reg2 != builtinModules.end()) {
                    mod = reg2->second.as<ModuleObj>();
                    fromNativePkg = true;
                }
            }
        }
    }
    if (!mod) throw RuntimeError(strfmt("ImportError: 未知模块 '", name, "'"));
    mod->setGlobal("__name__", Value(makeStr(name)));   // 内置模块同样可自省
    if (fromNativePkg) {
        // 模块已由 register_function 存入 builtinModules（Value 接管语义），
        // 这里只需给调用方一份独立引用，不可再次写入 map（否则旧 Value 析构会 decref 掉 map 的那份）。
        mod->incref();
    } else {
        builtinModules[name] = Value(mod);   // 缓存持有 refcount=1
        mod->incref();                       // 调用方持有独立引用
    }
    return mod;
}

// import 2：把一个 export.e（序列化 IR）作为模块体执行，顶层绑定即导出面。
// 与 doExec 同一手法：临时切换 thread_local prog，函数对象经 ownerProgRef
// 持有程序、调用时由 ProgScope 切回常量/名字池。
ModuleObj* VM::loadPkgModule(const std::string& name, const std::vector<uint8_t>& irBytes) {
    std::shared_ptr<IRProgram> progPtr;
    try {
        progPtr = std::make_shared<IRProgram>(deserializeIR(irBytes));
    } catch (XError& e) {
        throw RuntimeError(strfmt("ImportError: 包 '", name, "' 的 export.e 无效: ", e.what()));
    }
    if (progPtr->strCache.size() != progPtr->consts.size())
        progPtr->strCache.assign(progPtr->consts.size(), nullptr);
    for (auto& [cname, cmethods] : progPtr->concepts) conceptMethods[cname] = cmethods;
    pkgProgs.push_back(progPtr);   // 保持程序存活（FuncObj::fn 指向其 funcs）

    auto* mod = new ModuleObj(name);
    mod->setGlobal("__name__", Value(makeStr(name)));
    const IRProgram* savedProg = prog;
    prog = progPtr.get();
    try {
        Frame frame;
        frame.fn = &prog->funcs[prog->main_func];
        frame.progRef = progPtr;
        frame.module = mod;
        frame.locals.resize(frame.fn->n_locals);
        initUnboundLocals(frame.locals, 0, frame.fn->n_locals);
        for (size_t i = 0; i < frame.fn->n_cells; i++)
            frame.cells.push_back(Value(new CellObj()));
        if (isExcMark(execute(frame)))
            throw RaisedException(takePendingExc());
    } catch (...) {
        prog = savedProg;
        mod->decref();
        throw;
    }
    prog = savedProg;
    return mod;
}

// ---------------------------------------------------------------- 全局变量
Value VM::getGlobal(const std::string& name, Frame* frame) {
    if (frame && frame->module) {
        Value out;
        if (frame->module->getGlobal(name, out)) return out;
    }
    Value out;
    if (findBuiltin(name, out)) return out;
    throw RuntimeError(strfmt("NameError: 名 '", name, "' 未定义"));
}
void VM::setGlobal(const std::string& name, const Value& v, Frame* frame) {
    if (frame && frame->module) frame->module->setGlobal(name, v);
}

// ---------------------------------------------------------------- 运行时编译
Value VM::doCompile(const std::string& src, const std::string& filename,
                    const std::string& mode) {
    Compiler c;
    // eval 模式：表达式须变成 return，doExec 才能拿到求值结果
    std::string actualSrc = (mode == "eval") ? "return (" + src + ")" : src;
    std::shared_ptr<IRProgram> progPtr;
    try {
        progPtr = std::make_shared<IRProgram>(c.compileSource(actualSrc, filename));
    } catch (RuntimeError&) {
        throw;
    } catch (XError& e) {
        // 语法错误必须转成脚本层可捕获的 RuntimeError，与 ast.parse/tokenize 一致；
        // 否则裸 XError 会绕过 try/except 直接终止进程。
        throw RuntimeError(strfmt("SyntaxError: ", e.what()));
    }
    auto* code = new CodeObj();
    code->prog = progPtr;
    code->funcIdx = progPtr->main_func;
    code->filename = filename;
    code->mode = mode;
    return Value(code);
}

Value VM::doExec(const Value& codeV, ModuleObj* globals) {
    if (!codeV.isObj() || codeV.u.obj->type != ObjType::Code)
        throw RuntimeError("exec() 需要代码对象");
    auto* code = codeV.as<CodeObj>();
    const IRProgram* savedProg = prog;
    prog = code->prog.get();
    // globals 未指定 → 共享当前执行帧的模块命名空间
    ModuleObj* mod = globals;
    if (!mod && !callStack.empty() && callStack.back() && callStack.back()->module)
        mod = callStack.back()->module;
    Value result;
    try {
        Frame frame;
        frame.fn = &prog->funcs[code->funcIdx];
        frame.progRef = code->prog;   // 保持动态程序存活
        frame.module = mod;
        frame.locals.resize(frame.fn->n_locals);
        initUnboundLocals(frame.locals, 0, frame.fn->n_locals);
        for (size_t i = 0; i < frame.fn->n_cells; i++)
            frame.cells.push_back(Value(new CellObj()));
        result = execute(frame);
        // exec/eval 的调用方是 C++ 助手（builtins），按 C++ 语义转回异常
        if (isExcMark(result)) throw RaisedException(takePendingExc());
    } catch (...) {
        prog = savedProg;
        throw;
    }
    prog = savedProg;
    return result;
}

Value VM::doEval(const Value& expr, ModuleObj* globals) {
    if (!expr.isObj() || expr.u.obj->type != ObjType::Code)
        throw RuntimeError("eval() 需要代码对象");
    return doExec(expr, globals);
}

// ---------------------------------------------------------------- 程序入口
void VM::run(const IRProgram& program) {
    prog = &program;
    if (jit) jit->consts = &program.consts;
    // 字符串常量缓存：一次性开好槽（之后只在槽内发布，vector 不再变长）
    if (program.strCache.size() != program.consts.size())
        program.strCache.assign(program.consts.size(), nullptr);
    for (auto& [cname, cmethods] : program.concepts)
        conceptMethods[cname] = cmethods;
    auto* mainMod = new ModuleObj(program.source_name);
    mainMod->path = program.source_name;
    // 主脚本按 Python 惯例是 __main__：`if __name__ == "__main__": main()` 才能生效。
    // 已注册指令（xen_cmd）派发模式下改用指令名，使脚本顶层的 __main__ 保护块
    // 不会与指令体重复执行；顶层其它代码照常运行，指令体在模块体之后回调。
    mainMod->setGlobal("__name__", Value(makeStr(commandDispatch.empty() ? "__main__" : commandDispatch)));
    if (!program.source_name.empty())
        mainMod->setGlobal("__file__", Value(makeStr(program.source_name)));
    // 概念类型对象由模块体里的 OP_MAKE_CONCEPT 绑定到各自模块命名空间；
    // 这里只保留「概念名 → 方法集」的全局注册表供类型检查使用。
    Frame frame;
    frame.fn = &program.funcs[program.main_func];
    frame.module = mainMod;
    frame.locals.resize(frame.fn->n_locals);
    initUnboundLocals(frame.locals, 0, frame.fn->n_locals);
    for (size_t i = 0; i < frame.fn->n_cells; i++)
        frame.cells.push_back(Value(new CellObj()));
    Value r = execute(frame);
    // 最外层：propagateExc 判定「无人接手」时已直接抛 UncaughtException，
    // 走到这里只剩 goroutine 线程体（inGoroutine）交回 join() 的情况。
    if (isExcMark(r)) throw RaisedException(takePendingExc());
    // 已注册指令（xen_cmd）：模块体跑完后回调指令体。
    // 放在模块体之后，是为了让「注册」与「执行」两种模式共用同一份脚本顶层代码，
    // 而指令体一定最后跑（顶层若有 print，输出顺序 = 顶层 → 指令体）。
    if (cmdHandlerFound) {
        Value handler = std::move(pendingCmdHandler);
        pendingCmdHandler = Value();
        CallArgs ca;
        ca.pos = std::move(pendingCmdArgs);
        pendingCmdArgs.clear();
        Value hr = callValue(handler, ca);
        if (isExcMark(hr)) throw RaisedException(takePendingExc());
    }
}


// nkw == 0 的 OP_CALL / OP_CALL_METHOD 共享实现（noexcept 紧凑热层）：
// 所有可能抛 C++ 异常的原生调用 / callFast / 通用 callValue 与 RecursionError 都隔离到
// 独立的 noinline 守卫冷函数内捕获并写入 JIT 错误槽，使热入口本身无需 try/catch，
// 避免 GCC 因 EH 生成栈保护 canary、120B+ 栈帧与大段内联 std::string 构造代码。
static inline void clearJitStackRange(std::vector<Value>& st, size_t from, size_t to) noexcept {
    Value* __restrict p = st.data();
    for (size_t k = from; k < to; k++) {
        if (__builtin_expect(p[k].tag == TAG_OBJ, 0)) {
            p[k].u.obj->decref();
            p[k].tag = TAG_NONE;
        }
    }
}

static inline JitWord finishJitCall(std::vector<Value>& st, size_t funcIdx, size_t n,
                                    Value& result) noexcept {
    clearJitStackRange(st, funcIdx + 1, n);
    Value& dst = st[funcIdx];
    if (__builtin_expect(dst.tag == TAG_OBJ, 0)) dst.u.obj->decref();
    dst.tag = result.tag;
    dst.u = result.u;
    result.tag = TAG_NONE;
    result.u.i = 0;
    return (JitWord)((funcIdx + 1) * 16);
}

// 内建异常类构造直连（JIT OP_CALL）：语义与解释器 OP_CALL 内联异常快路径一致，
// 跳过 PooledCallArgs + callValueImpl + isBuiltinExceptionName 线性查表。
static __attribute__((noinline, no_stack_protector)) JitWord callBuiltinExcGuarded(
        std::vector<Value>& st, size_t funcIdx, uint16_t npos,
        const Value* argv, ClassObj* cls) noexcept {
    try {
        std::string m;
        if (npos == 1) {
            const Value& a0 = argv[0];
            if (a0.isObj() && a0.u.obj->type == ObjType::Str)
                m = a0.as<StrObj>()->s;
            else
                m = strValue(a0);
        } else if (npos > 1) {
            m = "(";
            for (uint16_t i = 0; i < npos; i++) {
                if (i) m += ", ";
                m += reprValue(argv[i]);
            }
            m += ")";
        }
        Value exc(new ExceptionObj(cls->name, std::move(m)));
        finishJitCall(st, funcIdx, funcIdx + (size_t)npos + 1, exc);
        return 0;
    } catch (RaisedException& e) {
        jitStoreRaisedError(e.exc, e.text);
        return -1;
    } catch (XError& e) {
        jitStorePlainError(e.what());
        return -1;
    }
}

// 通用冷回退守卫（捕获脚本/原生抛出的 C++ 异常并转 JIT 错误状态，不向上抛）
static __attribute__((noinline)) JitWord callNoKwSlowGuarded(VM* vm, Frame* frame, size_t n,
                                                           uint16_t npos, bool isMethod) noexcept {
    try {
        auto& st = frame->stack;
        const size_t extra = isMethod ? 2 : 1;
        const size_t funcIdx = n - ((size_t)npos + extra);
        const size_t selfIdx = funcIdx + 1;
        const size_t posBase = funcIdx + extra;
        const Value callable = st[funcIdx];   // 慢路径持有引用，重入安全
        const bool selfNone = !isMethod || st[selfIdx].isNone();

        if (callable.isObj() && callable.u.obj->type == ObjType::Func) {
            auto* f = callable.as<FuncObj>();
            if (f->native) {
                PooledCallArgs ap;
                auto& pos = ap->pos;
                pos.reserve((size_t)npos + (selfNone ? 0 : 1));
                if (!selfNone) pos.push_back(st[selfIdx]);
                for (uint16_t i = 0; i < npos; i++) pos.push_back(st[posBase + i]);
                Value result = f->native(*vm, *ap);
                if (isExcMark(result)) return (JitWord)jitAdoptPendingExc();
                return finishJitCall(st, funcIdx, n, result);
            }
            if (f->fn) {
                const Value* argv = selfNone ? (st.data() + posBase) : (st.data() + selfIdx);
                const size_t argc = (size_t)npos + (selfNone ? 0 : 1);
                Value result = vm->callFast(f, argv, argc);
                if (isExcMark(result)) return (JitWord)jitAdoptPendingExc();
                return finishJitCall(st, funcIdx, n, result);
            }
        }
        if (!isMethod && callable.isObj() && callable.u.obj->type == ObjType::Class) {
            Value boxed;
            if (vm->tryBoxConstruct(callable.as<ClassObj>(), st.data() + posBase,
                                    npos, false, boxed))
                return finishJitCall(st, funcIdx, n, boxed);
        }
        PooledCallArgs ap;
        auto& pos = ap->pos;
        pos.reserve((size_t)npos + (selfNone ? 0 : 1));
        if (!selfNone) pos.push_back(st[selfIdx]);
        for (uint16_t i = 0; i < npos; i++) pos.push_back(st[posBase + i]);
        Value result = vm->callValue(callable, *ap);
        if (isExcMark(result)) return (JitWord)jitAdoptPendingExc();
        return finishJitCall(st, funcIdx, n, result);
    } catch (RaisedException& e) {
        jitStoreRaisedError(e.exc, e.text);
        return -1;
    } catch (XError& e) {
        jitStorePlainError(e.what());
        return -1;
    }
}

// callJitFastNt 返回 -2（未执行）时的回退守卫：转 callFast（参数不符/深度上限等）。
static __attribute__((noinline)) JitWord callJitFallbackGuarded(VM* vm, std::vector<Value>& st,
                                                               size_t funcIdx, size_t n,
                                                               FuncObj* f, const Value* argv,
                                                               size_t argc) noexcept {
    try {
        Value result = vm->callFast(f, argv, argc);
        if (isExcMark(result)) return (JitWord)jitAdoptPendingExc();
        return finishJitCall(st, funcIdx, n, result);
    } catch (RaisedException& e) {
        jitStoreRaisedError(e.exc, e.text);
        return -1;
    } catch (XError& e) {
        jitStorePlainError(e.what());
        return -1;
    }
}

// 方法调用的原生函数分支守卫（noinline 冷函数，隔离 CallArgs 池与 try/catch）
static __attribute__((noinline)) JitWord callNativeMethodGuarded(VM* vm, FuncObj* f,
                                                                std::vector<Value>& st,
                                                                size_t funcIdx, size_t n,
                                                                uint16_t npos, bool selfNone,
                                                                size_t selfIdx,
                                                                size_t extra) noexcept {
    try {
        PooledCallArgs ap;
        auto& pos = ap->pos;
        pos.reserve((size_t)npos + (selfNone ? 0 : 1));
        if (!selfNone) pos.push_back(st[selfIdx]);
        for (uint16_t i = 0; i < npos; i++) pos.push_back(st[funcIdx + extra + i]);
        Value result = f->native(*vm, *ap);
        if (__builtin_expect(isExcMark(result), 0)) return (JitWord)jitAdoptPendingExc();
        return finishJitCall(st, funcIdx, n, result);
    } catch (RaisedException& e) {
        jitStoreRaisedError(e.exc, e.text);
        return -1;
    } catch (XError& e) {
        jitStorePlainError(e.what());
        return -1;
    }
}

template <bool IsMethod>
static inline __attribute__((always_inline, no_stack_protector)) JitWord callNoKwCore(VM* vm, Frame* frame, JitWord spBytes, uint16_t npos) noexcept {
    auto& st = frame->stack;
    const size_t n = (size_t)((uint64_t)spBytes >> 4);
    const size_t extra = IsMethod ? 2 : 1;
    const size_t need = (size_t)npos + extra;
    if (__builtin_expect(n < need || st.size() < n, 0))
        return callNoKwSlowGuarded(vm, frame, n, npos, IsMethod);
    const size_t funcIdx = n - need;
    const Value& callable = st[funcIdx];
    if (__builtin_expect(callable.tag == TAG_OBJ, 1) &&
        __builtin_expect(callable.u.obj->type == ObjType::Func, 1)) {
        auto* f = callable.as<FuncObj>();
        const size_t selfIdx = funcIdx + 1;
        const bool selfNone = !IsMethod || st[selfIdx].isNone();
        if (f->native)
            return callNativeMethodGuarded(vm, f, st, funcIdx, n, npos, selfNone, selfIdx, extra);
        if (__builtin_expect(f->fn != nullptr, 1)) {
            const Value* argv = selfNone ? (st.data() + funcIdx + extra)
                                         : (st.data() + selfIdx);
            const size_t argc = (size_t)npos + (selfNone ? 0 : 1);
            Value result;
            const int stCode = callJitFastNt(vm, f, argv, argc, result);
            if (__builtin_expect(stCode == 0, 1))
                return finishJitCall(st, funcIdx, n, result);
            if (stCode == -1) return -1;
            return callJitFallbackGuarded(vm, st, funcIdx, n, f, argv, argc);
        }
    }
    return callNoKwSlowGuarded(vm, frame, n, npos, IsMethod);
}

// 扩展池化 JIT 帧（n_free 闭包或 excTable 函数）的独立 noinline 入口：
// 复用极简帧池避免 FramePool/locals resize/derefs 拷贝；curExc/extDerefs 归还时清理。
static __attribute__((noinline, no_stack_protector)) JitWord callJitExtended(
        VM* vm, Frame* frame, FuncObj* f, const Value* argv,
        size_t funcIdx, size_t npos) noexcept {
    const IRFunc& irf = *f->fn;
    if (__builtin_expect(f->ownerProg != VM::prog || npos != (size_t)irf.n_params ||
                         f->cells.size() != (size_t)irf.n_free ||
                         VM::inGoroutine || !vm->jit || !vm->jit->enabled ||
                         VM::callDepth >= VM::MAX_CALL_DEPTH, 0)) {
        const size_t n = funcIdx + npos + 1;
        return callJitFallbackGuarded(vm, frame->stack, funcIdx, n, f, argv, npos) < 0 ? -1 : 0;
    }
    auto& cs = VM::callStack;
    ++VM::callDepth;
    Frame* fp = jitPoolGet();
    const size_t nLocals = (size_t)irf.n_locals;
    const size_t stackNeed = f->jitSlots;
    if (__builtin_expect(!fp || fp->locals.size() != nLocals || fp->stack.size() < stackNeed, 0))
        fp = jitPrepFrameSlow(fp, nLocals, stackNeed);
    fp->fn = &irf;
    fp->module = f->module;
    Value* __restrict locs = fp->locals.data();
    for (size_t i = 0; i < npos; i++) {
        locs[i].tag = argv[i].tag;
        locs[i].u = argv[i].u;
        if (__builtin_expect(locs[i].tag == TAG_OBJ, 0)) locs[i].u.obj->incref();
    }
    fp->extDerefs = irf.n_free ? f->cells.data() : nullptr;
    cs.push_back(fp);
    Value jret;
    int r = ((JitFn)f->jitEntry)(vm, fp, &jret);
    cs.pop_back();
    --VM::callDepth;
    jitPoolPutExt(fp, f->jitLiveStack);
    if (__builtin_expect(r == 0, 1)) {
        finishJitCall(frame->stack, funcIdx, funcIdx + npos + 1, jret);
        return 0;
    }
    return jitColdExitNoThrow(vm, r);
}

// OP_CALL 静态栈深专用入口（合并单层 noinline 核心，无中间 C++ 包装函数）：
// argv 指向第一个实参（argv[-1] 为被调槽，tag 已由机器码确认 TAG_OBJ），
// 成功时结果直接写回被调槽并清理实参槽，返回 0；JIT 错误返回 -1；未执行回退解释器 callFast。
extern "C" __attribute__((noinline, no_stack_protector)) JitWord lax_jit_call_args(VM* vm, Frame* frame,
                                                                                  const Value* argv,
                                                                                  JitWord packedIdxNpos) {
    const uint64_t packed = (uint64_t)packedIdxNpos;
    const size_t funcIdx = (size_t)(packed >> 16);
    const size_t npos = (size_t)(packed & 0xffffu);
    Value& callable = (Value&)argv[-1];
    if (__builtin_expect(callable.u.obj->type == ObjType::Func, 1)) {
        auto* f = callable.as<FuncObj>();
        if (__builtin_expect(!f->native && f->fn != nullptr && f->jitSimple && f->jitEntry != nullptr, 1)) {
            const IRFunc& irf = *f->fn;
            if (__builtin_expect(f->ownerProg == VM::prog && npos == (size_t)irf.n_params &&
                                 !VM::inGoroutine && vm->jit && vm->jit->enabled &&
                                 VM::callDepth < VM::MAX_CALL_DEPTH, 1)) {
                auto& cs = VM::callStack;
                ++VM::callDepth;
                Frame* fp = jitPoolGet();
                const size_t nLocals = (size_t)irf.n_locals;
                const size_t stackNeed = f->jitSlots;
                if (__builtin_expect(!fp || fp->locals.size() != nLocals || fp->stack.size() < stackNeed, 0))
                    fp = jitPrepFrameSlow(fp, nLocals, stackNeed);
                fp->fn = &irf;
                fp->module = f->module;
                Value* __restrict locs = fp->locals.data();
                const Value* av = argv;
                if (__builtin_expect(npos == 1, 1)) {
                    locs[0].tag = av[0].tag;
                    locs[0].u = av[0].u;
                    if (__builtin_expect(locs[0].tag == TAG_OBJ, 0)) locs[0].u.obj->incref();
                } else if (npos == 2) {
                    locs[0].tag = av[0].tag; locs[0].u = av[0].u;
                    if (__builtin_expect(locs[0].tag == TAG_OBJ, 0)) locs[0].u.obj->incref();
                    locs[1].tag = av[1].tag; locs[1].u = av[1].u;
                    if (__builtin_expect(locs[1].tag == TAG_OBJ, 0)) locs[1].u.obj->incref();
                } else {
                    for (size_t i = 0; i < npos; i++) {
                        locs[i].tag = av[i].tag;
                        locs[i].u = av[i].u;
                        if (__builtin_expect(locs[i].tag == TAG_OBJ, 0)) locs[i].u.obj->incref();
                    }
                }
                cs.push_back(fp);
                Value jret;
                int r = ((JitFn)f->jitEntry)(vm, fp, &jret);
                cs.pop_back();
                --VM::callDepth;
                jitPoolPut(fp, f->jitLiveStack);
                if (__builtin_expect(r == 0, 1)) {
                    auto& st = frame->stack;
                    const size_t n = funcIdx + npos + 1;
                    finishJitCall(st, funcIdx, n, jret);
                    return 0;
                }
                return jitColdExitNoThrow(vm, r);
            }
        }
        if (__builtin_expect(f->fn != nullptr, 1) && !f->native) {
            if (f->jitExt && f->jitEntry != nullptr)
                return callJitExtended(vm, frame, f, argv, funcIdx, npos);
            const size_t n = funcIdx + npos + 1;
            auto& st = frame->stack;
            return callJitFallbackGuarded(vm, st, funcIdx, n, f, argv, npos) < 0 ? -1 : 0;
        }
    }
    if (callable.u.obj->type == ObjType::Class) {
        auto* cls = callable.as<ClassObj>();
        if (cls->builtinExc)
            return callBuiltinExcGuarded(frame->stack, funcIdx, (uint16_t)npos, argv, cls);
    }
    // 通用慢回退（非 Func 对象、原生函数、参数个数不匹配等）：
    // 转为等效 lax_jit_call_pos 结果判定：>=0 为新的 sp 字节偏移（>=16，恒成功）。
    const size_t n = funcIdx + npos + 1;
    JitWord r = callNoKwSlowGuarded(vm, frame, n, (uint16_t)npos, false);
    return __builtin_expect(r < 0, 0) ? -1 : 0;
}

extern "C" __attribute__((no_stack_protector)) JitWord lax_jit_call_pos(VM* vm, Frame* frame, JitWord spBytes, JitWord npos) {
    return callNoKwCore<false>(vm, frame, spBytes, (uint16_t)npos);
}
extern "C" __attribute__((no_stack_protector)) JitWord lax_jit_call_method(VM* vm, Frame* frame, JitWord spBytes, JitWord npos) {
    return callNoKwCore<true>(vm, frame, spBytes, (uint16_t)npos);
}

} // namespace lax
