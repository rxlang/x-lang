// vm.h - x-lang 虚拟机（栈式解释器 + 生成器 + 调用）
#pragma once
#include "common.h"
#include "value.h"
#include "ir.h"
#include "obj.h"
#include "jit.h"

namespace lax {

// 热路径 TLS 模型：主可执行文件内定义的 thread_local 用 local-exec，
// 直接生成单条 %fs:offset 寻址，避免 general-dynamic 的 GOT 加载与 __tls_init 检查。
// 注意：仅用于直接链入主可执行文件/测试二进制的目标；dlopen 插件只经 C API 访问宿主。
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define LAX_TLS_IE __attribute__((tls_model("local-exec")))
#else
#define LAX_TLS_IE
#endif

// 执行帧
struct Frame {
    const IRFunc* fn = nullptr;
    std::vector<Value> locals;
    std::vector<Value> cells;     // 本函数定义的 cell（CellObj）
    std::vector<Value> derefs;    // 继承的外层 cell
    Value* extDerefs = nullptr;   // 非空时 JIT deref 指令直接读这组外部 cell 槽（极简池帧免复制 derefs vector）
    std::vector<Value> stack;
    size_t ip = 0;
    size_t insnIp = 0;            // 当前指令起始偏移（异常表需要）
    // 活动异常处理器栈：(excTable 下标, 进入时的值栈深度)
    std::vector<std::pair<uint32_t, uint32_t>> tryStack;
    Value curExc;                 // 当前正在处理的异常（裸 raise 重新抛出用）
    ModuleObj* module = nullptr;
    std::shared_ptr<const IRProgram> progRef;  // 保持动态编译程序存活（跨 exec 调用）
    Frame* prev = nullptr;
    GeneratorObj* gen = nullptr;  // 非空：属于该生成器（YIELD 时保存状态）
    std::vector<std::pair<Value, CallArgs>> defers;   // defer 列表（LIFO）
    // 值栈高度的"第二真相"：
    //   -1  → 解释器帧，stack.size() 就是高度（vector 语义，push_back/pop_back）
    //   >=0 → JIT 帧，stack 是进入 JIT 前一次性 resize 好的定长槽区，
    //         高度由 spHint（槽数）单独跟踪；JIT 助手在调用 VM::opXxx 期间
    //         临时设置它，让那些函数用 O(1) 的下标操作而不是 resize。
    int64_t spHint = -1;

    // 值栈操作。两条路径都内联在这里：
    //   解释器帧（spHint<0）：vector 的 back()/pop_back()/push_back()
    //   JIT 帧（spHint>=0）：定长槽区 + 显式高度，纯下标读写
    // 采样的第一版把 JIT 路径留在 vm.cpp（out-of-line），每次 push/pop 都是
    // 一次跨 TU 函数调用，占运行时间 6.4%，内联后归零。
    __attribute__((always_inline)) Value stackPop() {
        if (spHint >= 0) {
            // 释放引用并清空槽：槽里可能还留着已转移所有权的值，
            // 重复 decref 会导致 double free。
            if (spHint == 0) throw RuntimeError("内部错误：值栈下溢");
            size_t i = (size_t)--spHint;
            Value v = std::move(stack[i]);
            stack[i] = Value();
            return v;
        }
        Value v = std::move(stack.back());
        stack.pop_back();
        return v;
    }
    __attribute__((always_inline)) void stackPush(const Value& v) {
        if (spHint >= 0) {
            size_t i = (size_t)spHint++;
            if (i >= stack.size()) throw RuntimeError("内部错误：值栈溢出");
            stack[i] = v;
            return;
        }
        stack.push_back(v);
    }
    __attribute__((always_inline)) Value& stackPeek() {
        if (spHint >= 0) {
            if (spHint == 0) throw RuntimeError("内部错误：值栈下溢");
            return stack[(size_t)spHint - 1];
        }
        return stack.back();
    }

    // 读写操作数
    uint8_t rdU8() { return fn->code[ip++]; }
    uint16_t rdU16() {
        uint16_t v = (uint16_t)(fn->code[ip] | (fn->code[ip + 1] << 8));
        ip += 2;
        return v;
    }
    uint32_t rdU32() {
        uint32_t v = (uint32_t)fn->code[ip] | ((uint32_t)fn->code[ip + 1] << 8) |
                     ((uint32_t)fn->code[ip + 2] << 16) | ((uint32_t)fn->code[ip + 3] << 24);
        ip += 4;
        return v;
    }
    int32_t rdI32() { return (int32_t)rdU32(); }
};

// YIELD 返回标记
inline Value yieldMark() { Value v; v.tag = 0xDEAD; return v; }
inline bool isYieldMark(const Value& v) { return v.tag == 0xDEAD; }

// 「待传播异常」返回标记。
//
// x-lang 的 raise 早先一律走 C++ 异常（throw RaisedException）：一次 throw 的
// 代价是 __cxa_allocate_exception + 两阶段栈展开（__gxx_personality_v0 /
// _Unwind_Find_FDE），实测 10 万次 raise+except 要 224ms（CPython 21ms）。
//
// 现在改成：本帧没有可用 handler 时**不抛**，而是把异常对象存进 thread_local
// 的待传播槽（VM::pendingExc），并返回这个标记。调用方（execute 的 OP_CALL /
// callValue / generatorNext / loadModule / execFrame …）看到标记就继续向上传播，
// 直到某一层把它转回 C++ 异常（callValue 这类 C++ 助手边界）或在最外层变成
// UncaughtException。于是「解释器帧 → 解释器帧」这条最热的路径上不再有 C++
// 栈展开；只有穿过 C++ 助手（loadAttr / binaryOpValues / 原生函数…）时才退回
// throw —— 那些路径本来就少，且不改它们就能保持既有语义。
inline Value excMark() { Value v; v.tag = 0xDEAE; return v; }
inline bool isExcMark(const Value& v) { return v.tag == 0xDEAE; }

class VM {
public:
    VM();
    ~VM();

    // ---- 执行入口 ----
    void run(const IRProgram& prog);                     // 执行主程序
    Value callValue(const Value& callable, CallArgs& args);
    // callValue 的不抛版本：x-lang 异常以「待传播槽 + excMark()」返回，
    // 只有解释器帧链（execute / callFast / callFunction）用它；C++ 助手
    // （loadAttr / binaryOpValues / 原生函数…）继续用会抛的 callValue。
    Value callValueImpl(const Value& callable, CallArgs& args);
    Value callFunction(FuncObj* fn, CallArgs& args);
    // 快速调用：实参为父帧值栈上的连续切片，跳过 CallArgs 直接绑定（见 vm.cpp）
    Value callFast(FuncObj* fn, const Value* argv, size_t npos);
    // 已知参数恰好等于形参数（无关键字/默认值/cell/生成器）且已有 JIT 入口时的
    // 极简调用路径：跳过 bindArgs、ProgScope、默认值/cell 分支与多层转发。
    // 返回 false 表示不满足条件（调用方回退 callFast / callValue）。
    bool callJitEntry(FuncObj* fn, const Value* argv, size_t npos, Value& out);
    // 装箱类构造快路径（Box(i) 等）：__init__ 解析为内建装箱 __init__ 时直接
    // 建实例并写 value 槽，省掉 CallArgs 与一次 native 调用。返回 false 交回通用路径。
    bool tryBoxConstruct(ClassObj* cls, const Value* argv, size_t npos, bool hasKw, Value& out);
    // 已绑定参数的帧尝试用 JIT 执行；返回 true 时 out 有效（可能是 excMark）。
    // false 表示未/不能编译（或 JIT 要求回退解释器），调用方转 execute()。
    bool tryExecJit(FuncObj* fn, Frame& frame, Value& out);
    // 参数已绑定后的执行（JIT 命中 / 解释执行），两条调用路径共用
    Value execFrame(FuncObj* fn, Frame& frame);
    Value execute(Frame& frame);                         // 执行帧直到 RETURN
    void runDefers(Frame& frame);                        // LIFO 执行帧的 defer 列表

    // ---- 待传播异常槽 ----
    // execute 在本帧找不到 handler 时不再抛 C++ 异常，而是把异常对象放进这里
    // 并返回 excMark()；上一层看到标记就接着找自己的 handler。thread_local：
    // goroutine 是真线程，各自有独立的一条帧链。
    static thread_local Value pendingExc;
    static thread_local bool hasPendingExc;
    static void setPendingExc(Value e) {
        pendingExc = std::move(e);
        hasPendingExc = true;
    }
    static Value takePendingExc() {
        Value e = std::move(pendingExc);
        pendingExc = Value();
        hasPendingExc = false;
        return e;
    }

    // ---- 扩展（ABI）----
    void loadExtension(const std::string& path);   // dlopen .so
    void loadEmbeddedExtensions(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& exts);
    std::vector<void*> extHandles;                 // dlopen 句柄

    // ---- 模块 ----
    ModuleObj* loadModule(uint32_t idx);                 // 按 IR 模块表加载（带缓存）
    ModuleObj* builtinModule(const std::string& name);   // 内置模块（惰性创建）
    // import 2：运行时加载包模块（export.e 字节 → ModuleObj）
    ModuleObj* loadPkgModule(const std::string& name, const std::vector<uint8_t>& irBytes);

    // ---- 内置注册 ----
    void registerBuiltin(const std::string& name, NativeFunction fn);
    void registerBuiltinInModule(ModuleObj* m, const std::string& name, NativeFunction fn);
    bool findBuiltin(const std::string& name, Value& out);
    Value makeNative(const std::string& name, NativeFunction fn);

    // ---- 运行时编译（compile/exec）----
    Value doCompile(const std::string& src, const std::string& filename,
                    const std::string& mode);
    Value doExec(const Value& code, ModuleObj* globals);
    Value doEval(const Value& expr, ModuleObj* globals);

    // ---- 属性 / 迭代（obj.cpp 实现的辅助需要）----
    Value getGlobal(const std::string& name, Frame* frame);
    // 按名字 uid 查内建（热路径用；name 版内部先 internUid，只给慢路径）
    bool findBuiltinUid(uint32_t uid, Value& out);
    void setGlobal(const std::string& name, const Value& v, Frame* frame);

    // ---- 单条指令语义（解释器主循环与 JIT 助手共用同一份实现）----
    // 传进来的操作数已由调用方从指令流读出，ip 也已越过操作数。
    void opPushStrConst(Frame& f, uint32_t idx);
    // 名字索引 → 全局名字 id（编译期已算好，O(1)；nameIds 缺失时退回 intern）
    uint32_t nameIdOf(uint32_t nameIdx) const {
        const auto& ids = prog->nameIds;
        return nameIdx < ids.size() ? ids[nameIdx] : internUid(prog->names[nameIdx]);
    }
    void opLoadAttr(Frame& f, uint32_t nameIdx);
    void opStoreAttr(Frame& f, uint32_t nameIdx);
    void opLoadMethod(Frame& f, uint32_t nameIdx, bool softFallback = false);
    void opLoadIndex(Frame& f);
    void opStoreIndex(Frame& f);
    void opLoadCell(Frame& f, uint16_t i);
    void opStoreCell(Frame& f, uint16_t i);
    void opLoadDeref(Frame& f, uint16_t i);
    void opStoreDeref(Frame& f, uint16_t i);
    void opGetIter(Frame& f);
    bool opForIter(Frame& f);            // true=取到一个值；false=迭代器耗尽（已弹出）
    void opBuildContainer(Frame& f, uint8_t op, uint16_t n);
    void opUnpack(Frame& f, uint16_t n);
    void opMakeFunction(Frame& f, uint32_t ipOff);   // ipOff = 该指令起始偏移
    void makeFunctionCore(Frame& f, uint32_t fidx, uint16_t nDefaults,
                          const std::vector<uint32_t>& freeIdx);

    // 生成器
    Value generatorNext(GeneratorObj* g);   // 无更多值时抛 StopIteration

    // 参数绑定
    void bindArgs(std::vector<Value>& locals, const IRFunc& irf,
                  const std::vector<Value>& defaults, CallArgs& args,
                  const std::vector<std::string>& nameStrs);
    const std::vector<std::string>& names() const;

    // 错误
    [[noreturn]] void runtimeError(const std::string& msg);
    // 抛出 x-lang 级异常（栈展开由 execute 的异常表完成）
    [[noreturn]] void throwException(const Value& exc);
    // 异常分发：在帧的异常表中查找匹配 handler，命中则就地跳转
    bool dispatchException(Frame& frame, const Value& exc);
    // ---- 简易剖析（LAX_PROF=1）：按函数统计调用次数与执行指令数 ----
    bool profOn = false;
    struct ProfEntry { uint64_t calls = 0, insns = 0; };
    uint64_t profOps[256] = {0};   // 指令频次直方图
    std::unordered_map<const IRFunc*, ProfEntry> profData;
    void profDump() const;

    std::string backtrace();
    // 真值判定（Python 语义）：实例先看 __bool__，再看 __len__，都没有才算真。
    // 纯 Value::isTrue 只知道内建容器，无法调用用户/native 方法。
    bool truthyOf(const Value& v);
    // 最内层异常回溯（顶层打印）。
    // 必须是 thread_local：多 goroutine 同时抛错时，多个线程会对同一个
    // std::string 并发 clear/assign —— TSAN 报 basic_string::clear 数据竞争，
    // 实际后果是堆破坏。每线程一份就没有共享写入。
    static thread_local std::string lastBacktrace;
    // 出错位置（最内层帧的文件 / 行 / 列 / span 宽度），供顶层打印源码行原文与插入符
    static thread_local std::string lastErrorFile;
    static thread_local int lastErrorLine;
    static thread_local int lastErrorCol;
    static thread_local int lastErrorSpan;

    // 「当前正在执行的程序」（常量池/名字池/模块表的来源）。
    //
    // 必须是 thread_local，不能是普通成员：exec/eval 会动态编译新程序，
    // 被调用的函数可能属于另一个 IRProgram，于是 callFunction 用 ProgScope
    // 在调用期间切换它。goroutine 是真线程，如果 prog 是 VM 的普通成员，
    // 子线程的 ProgScope 就会和主线程同时写同一个字段 —— TSAN 报的正是
    // 这条数据竞争（会导致子线程读到主线程切换后的错误常量池）。
    //
    // 变成每线程一份以后：主线程有主线程的"当前程序"，每个 goroutine
    // 线程进入时继承创建者的程序，之后各自的切换互不可见。
    static thread_local LAX_TLS_IE const IRProgram* prog;
    std::vector<std::string> argv;        // 命令行参数（sys.argv）

    // ---- 全局指令派发（xen_cmd） ----
    // commandDispatch 非空：当前进程是以「已注册指令」模式运行的（xen <name> ...）。
    // 此时 xen_cmd 语句不再往注册表写条目，而是把指令体登记为待调用处理器；
    // 模块体执行完毕后由 VM::run 回调（此时顶层代码已跑完，指令体拿到干净的现场）。
    std::string commandDispatch;
    Value pendingCmdHandler;
    std::vector<Value> pendingCmdArgs;
    bool cmdHandlerFound = false;   // 本次运行是否找到了对应的 xen_cmd 指令体
    // 活动帧（回溯）——thread_local：goroutine 线程各自独立
    static thread_local std::vector<Frame*> callStack;
    // 调用深度（thread_local：每个 goroutine 独立计数）。
    // 之前没有任何上限，深递归直接吃穿 C++ 栈 → SIGSEGV（无法被脚本捕获）。
    // 超过 MAX_CALL_DEPTH 抛可捕获的 RecursionError，与 CPython 行为一致。
    //
    // 上限值取决于**每帧的真实栈开销**：AddressSanitizer 会给每个栈帧加
    // 红区并禁用部分优化，单帧可达数 KB，8MB 栈撑不到 2000 层（实测直接
    // stack-overflow，比不设限还糟）。所以 sanitizer 构建下收紧到 600。
    static thread_local LAX_TLS_IE int callDepth;
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    static constexpr int MAX_CALL_DEPTH = 600;
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    static constexpr int MAX_CALL_DEPTH = 600;
#  else
    static constexpr int MAX_CALL_DEPTH = 2000;
#  endif
#else
    static constexpr int MAX_CALL_DEPTH = 2000;
#endif
    // goroutine 标志必须是 thread_local：若为普通成员，跨线程读写本身即数据竞争，
    // 且主线程的值会被子线程误读，导致子线程错误地启用 JIT 并写入共享引擎。
    static thread_local LAX_TLS_IE bool inGoroutine;   // goroutine 内禁用 JIT
    // 模块加载锁（goroutine 安全）。
    // 用 recursive_mutex：模块 A 的代码里 import B，B 又 import A 时同线程重入；
    // 之前它是 std::mutex 且**从未被使用**，goroutine 里 import 直接并发写
    // loadedModules / builtinModules 的 vector/unordered_map（UB）。
    std::recursive_mutex modMutex;
    // 活动 goroutine 的共享状态（go 创建）。
    // OP_GO 的线程体捕获的是裸 `this`；VM 是 main 的局部对象，run() 一返回
    // 就析构（释放 jit/builtins/module 表），而 detached 的子线程还在解引用
    // 它 → Use-After-Free。析构前必须等所有 task 完成。
    std::mutex taskMu;
    std::vector<std::shared_ptr<TaskState>> liveTasks;
    void joinAllTasks();
    // 概念注册表（名 → 逗号分隔方法名）——ConceptDef 编译期注册
    std::unordered_map<std::string, std::string> conceptMethods;
    // 扩展方法槽（带类型 id）：类型 key → (名字 uid → 方法函数)
    // 编译期注册，调用点 O(1) 类型 id + uid 查表，杜绝运行时反射扫字符串。
    std::unordered_map<uint64_t, std::unordered_map<uint32_t, Value>> extMethods;
    static uint64_t typeKeyOf(const Value& v);
    // 内建名表（键是名字的 uid，不是字符串）。
    // 早先是 unordered_map<string, Value>：每次 LOAD_GLOBAL 未命中模块全局
    // 就要算一遍字符串哈希。而 uid 在编译期已经算好（IR 名字表），运行期
    // 直接用整数下标 —— 与模块全局表同一套结构（GlobalTable）。
    GlobalTable builtins;
    std::unordered_map<std::string, Value> builtinModules;   // 已创建的内置模块
    std::vector<Value> loadedModules;                  // 文件模块缓存（按 IR idx，Value 持有引用）
    // import 2：已加载包的 IRProgram（保持存活 —— FuncObj 只持 raw IRFunc*，
    // 程序本体由这里兜底持有；进程生命周期内包只加载一次）
    std::vector<std::shared_ptr<const IRProgram>> pkgProgs;
    std::vector<char*> jitRegions;          // JIT 分配的可执行内存
    bool traceMode = false;
    uint64_t insnCount = 0;
    std::unique_ptr<JitEngine> jit;         // JIT 引擎

    // JIT 统计
    uint64_t jitCompiled = 0;
    uint64_t jitHits = 0;

private:
    Value makeClassFromClassDef(uint32_t classIdx, std::vector<Value>& bases, Frame& frame);
    ModuleObj* runModuleFunction(uint32_t funcIdx, const std::string& name);
    friend struct JitHelper;
};

// 供解释器与 JIT 异常助手共用（定义在 vm.cpp，语义只有一份）：
// raise 取值归一化（非异常抛 RuntimeError）、RuntimeError 文本转 ExceptionObj。
Value normalizeExceptionValue(const Value& v);
Value runtimeErrorToException(const RuntimeError& e);

} // namespace lax
