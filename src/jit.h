// jit.h - x-lang JIT 编译器框架（基于 SLJIT 的跨架构后端）
#pragma once
#include <functional>
#include "common.h"
#include "ir.h"
#include "value.h"

namespace lax {

// 与 sljit_sw 同宽：SLJIT_ARGS*(W,...) 的 W 是 machine word sized integer。
// 32 位后端上助手若用 int64_t，ARM32 AAPCS 的 8 字节对齐会让参数整体错位；
// sp/packed/nameIdx 等都在 2^31 内，用 JitWord 不丢信息。
using JitWord = intptr_t;

struct VM;
struct Frame;

// JIT 生成的函数签名
// 返回: 0 = 正常完成（返回值写入 *ret）；1 = 运行时错误（已设置 vm 状态，调用方应 reraise）
using JitFn = int (*)(VM* vm, Frame* frame, Value* ret);

// 属性访问的单态 inline cache（隐藏类 IC）。
//
// 每个 OP_LOAD_ATTR / OP_STORE_ATTR 指令各有一份，由 JIT 在编译期为该函数
// 一次性分配（引擎持有，随代码一起释放），运行时可写：
//   shape == 上次命中时的实例 Shape 指针  →  直接判定布局未变
//   slot  == 该字段在该 Shape 下的槽下标
// Shape 一经创建不可变且进程内永不释放，因此「Shape 指针相同 ⇒ 槽下标相同」
// 是硬保证，不存在 ABA。
struct JitAttrIC {
    void* shape = nullptr;
    int64_t slot = -1;
    uint32_t nameIdx = 0;   // 助手在慢路径里需要知道属性名（由编译期填入）
    uint32_t pad = 0;
};

// 属性/方法加载的单态 IC。
//
// 内建容器（list/dict/set/str/tuple/bytearray 等）的方法由固定 method table
// 上的 stub FuncObj 派发；stub 由 stubFor 进程内缓存、生命周期与进程相同。
// LOAD_METHOD 的 IC 缓存「接收者 ObjType + 该方法的 stub」：命中时生成码
// 直接把 (stub, self) 压栈，跳过 loadAttr / methodByUid / stubFor 的整条路径。
//
// func 由 IC 持有一份强引用（引擎析构时释放）；type 初始 0xFFFFFFFF 表示未回填。
// 未回填/接收者类型变化/多线程时都走慢路径，慢路径首次命中后回填。
struct JitMethodIC {
    Obj* func = nullptr;         // 缓存的方法 stub（IC 持有一份引用）
    uint32_t type = 0xFFFFFFFFu; // 缓存的接收者 ObjType
    uint32_t nameIdx = 0;        // 方法名（慢路径回填时用）
    // 实例原生属性方法缓存（如 cordis Context.emit：存在实例 slots 里、
    // self 由闭包捕获的原生 FuncObj）。内联 IC 只认 type 匹配的内建容器，
    // 本缓存只在 C++ 助手 lax_jit_load_method_ic 中命中（按 shape+槽指针核对）。
    Obj* instFunc = nullptr;         // IC 持有一份引用
    const void* instShape = nullptr; // 命中时的实例 Shape（不可变、进程内唯一）
    int32_t instSlot = -1;           // 属性槽下标
};

// 全局变量读的单态 IC（对应 C2）。
//
// 模块全局表是「按 uid 分页的稠密数组」（见 obj.h 的 GlobalTable）：一次
// LOAD_GLOBAL 只需要 pages[uid>>6] 取页 + 页内下标，本来就没有哈希与比较。
// 但只要还走助手，就还有一次 icall（参数搬运 + 保存/恢复 scratch 寄存器）
// 和一张异常处理表。IC 把这几步也去掉：
//
//   命中条件（全部在生成码里判定，任一条不满足 → 跳慢路径）：
//     frame->module == ic->module          （同一模块，模块指针稳定）
//     ∧ page 下标在 pages 范围内
//     ∧ pages[uid>>6] == ic->page          （页一旦分配就不移动/不释放）
//     ∧ 该页位图第 off 位已置              （uid 已定义，且没有 del 过）
//
// 页指针可以直接比较，是因为 GlobalTable 的页是 `new GlobalPage()` 单独分配
// 的、pages 数组只存指针：数组扩容不影响页地址，只有模块销毁才释放页。
struct JitGlobalIC {
    void* module = nullptr;   // ModuleObj*
    void* page = nullptr;     // GlobalPage*；命中要求 pages[uid>>6] 仍是它
    Value* slot = nullptr;    // 回填后 = &page->v[uid & 63]
    uint32_t nameIdx = 0;
    // 页下标；未回填时是 (uint32_t)-1，让生成码里的「下标 × 8 < pages 字节长度」
    // 一定失败（页数不可能有 40 亿），于是天然落到慢路径去回填。
    uint32_t pageIdx = (uint32_t)-1;
    uint64_t mask = 0;        // 1 << (uid & 63)，页内位图的存在性检查
    // 内建名回退缓存（如 str / len）：模块页位图对应位仍为 0 时生成码直接内联
    // 压入该对象，不再每次调 C 助手查内建表。用 Value 持有引用，delete[] 自动释放。
    Value builtinVal;
};

// JIT 调用的 extern "C" 帮助函数（定义在 jit.cpp）
//
// 参数数量约束：SLJIT 最多支持 4 个调用参数，因此所有帮助函数都设计成
// ≤4 个参数；结果直接写回调用方指定的栈槽，避免额外的 out 参数。
extern "C" {
// 二元运算慢速路径：a/b 为栈上的两个操作数槽。
// 结果写入 *a，释放 a/b 的引用，并清空 *b。返回 0=ok，1=错误。
int lax_jit_binary(VM* vm, int op, Value* a, Value* b);
// 比较慢速路径：语义同上，结果写入 *a。
int lax_jit_compare(VM* vm, int op, Value* a, Value* b);
// 一元运算（NEG/POS/NOT）：结果写入 *a（栈顶槽）。
int lax_jit_unary(VM* vm, int op, Value* a);
// 真值判断（不抛异常）：返回 0/1，不改变 *v
JitWord lax_jit_truthy(VM* vm, Value* v);
// 真值判断并消费该槽：若为对象则释放引用，并清空槽（tag=NONE）。返回 0/1
JitWord lax_jit_truthy_pop(VM* vm, Value* v);
// 引用计数。生成码里已内联「读 g_sharedRefs → 非原子 inc/dec」的快路径
// （见 jit_sljit.cpp 的 emitIncrefInline / emitReleaseInline），这两个助手
// 只在 g_sharedRefs 置位（多线程）时才会被调到。
void lax_jit_incref(Obj* o);
void lax_jit_release(Obj* o);
// 只析构、不再减计数：内联的 release 快路径已经把计数减到 0 才调这里
void lax_jit_destroy(Obj* o);
// 一次性释放两个对象（任一可为 null）。属性 STORE 的快路径要同时释放
// 「被覆盖的旧字段值」与「被消耗的对象操作数」，合成一次调用以省掉
// 第二次 icall 的寄存器重排。
void lax_jit_release2(Obj* a, Obj* b);
// 函数调用：执行一条 OP_CALL / OP_CALL_METHOD / OP_CALL_EXPAND。
//   spBytes : 当前值栈高度（字节）
//   packed  : (ipOff << 8) | opcode，ipOff 为该指令在字节码中的偏移
// 返回新的 spBytes；出错返回 -1（错误信息由 jitLastError() 提供）。
// 注意：调用可能使 frame->stack 重新分配，调用方必须重新读取 data()。
JitWord lax_jit_call(VM* vm, Frame* frame, JitWord spBytes, JitWord packed);
// nkw == 0 的 OP_CALL / OP_CALL_METHOD 专用入口（npos 直接由生成码传入，
// 不再从字节码读操作数；原生函数直连 + CallArgs 池化）。
JitWord lax_jit_call_pos(VM* vm, Frame* frame, JitWord spBytes, JitWord npos);
// OP_CALL 静态栈深专用入口：argv 指向第一个实参（argv[-1] 即被调槽），
// 机器码已确认被调槽为 TAG_OBJ 且 jitIntrinsic == 0；返回 0 = 结果已写回被调槽，-1 = JIT 错误。
// packedIdxNpos：低 16 位为 npos，其余高位为被调槽下标 funcIdx
JitWord lax_jit_call_args(VM* vm, Frame* frame, const Value* argv, JitWord packedIdxNpos);
JitWord lax_jit_call_method(VM* vm, Frame* frame, JitWord spBytes, JitWord npos);
// 字符串常量压栈直连（直接写 JIT 定长栈槽 + 复用 strCache 缓存，绕过 lax_jit_op switch）。
JitWord lax_jit_push_str_const(VM* vm, Frame* frame, JitWord spBytes, JitWord idx);
// 内建特化调用：被调对象的 Obj::jitIntrinsic 非 0 时由生成码转入。
// 快路径直接操作值栈（无 CallArgs / callValue / std::function）；不满足
// 特化条件时内部回退 lax_jit_call，语义与通用路径完全一致。
JitWord lax_jit_intrinsic(VM* vm, Frame* frame, JitWord spBytes, JitWord packed);
// 全局变量读写：返回新的 spBytes；出错返回 -1。
JitWord lax_jit_load_global(VM* vm, Frame* frame, JitWord spBytes, JitWord nameIdx);
JitWord lax_jit_store_global(VM* vm, Frame* frame, JitWord spBytes, JitWord nameIdx);
// 通用辅助指令：执行一条"非标量"指令（属性/下标/cell/容器/解包/字符串常量）。
//   packed : (operand << 8) | opcode
// 语义直接调用 VM::opXxx —— 与解释器共用同一份实现。
JitWord lax_jit_op(VM* vm, Frame* frame, JitWord spBytes, JitWord packed);
// 属性访问的 IC 缺失路径：ic->nameIdx 指明属性名。
// 命中实例槽时**顺便回填 IC**（shape + slot），使下一次走生成码里的内联快路径。
JitWord lax_jit_load_attr_ic(VM* vm, Frame* frame, JitWord spBytes, JitWord icPtr);
JitWord lax_jit_store_attr_ic(VM* vm, Frame* frame, JitWord spBytes, JitWord icPtr);
// 全局变量读的 IC 缺失路径：命中模块全局时回填 ic->module / ic->page。
JitWord lax_jit_load_global_ic(VM* vm, Frame* frame, JitWord spBytes, JitWord icPtr);
// for 循环迭代：返回 (newsp << 1) | hasMore；出错返回 -1。
JitWord lax_jit_for_iter(VM* vm, Frame* frame, JitWord spBytes);
// cell / 闭包自由变量读写：直连助手，避免走 lax_jit_op 的 switch 分派。
JitWord lax_jit_load_cell(VM* vm, Frame* frame, JitWord spBytes, JitWord idx);
JitWord lax_jit_store_cell(VM* vm, Frame* frame, JitWord spBytes, JitWord idx);
JitWord lax_jit_load_deref(VM* vm, Frame* frame, JitWord spBytes, JitWord idx);
JitWord lax_jit_store_deref(VM* vm, Frame* frame, JitWord spBytes, JitWord idx);
// except 类型匹配：栈顶两槽 (exc, cls) → (bool, 清栈)，返回新 spBytes；出错 -1。
JitWord lax_jit_exc_match(VM* vm, Frame* f, JitWord spBytes, JitWord unused);
// JIT 本帧异常候选表（编译期生成、随引擎存活）：只收编译时已确定覆盖该 ip 的候选，
// 按内层→外层排序（首个裸类型候选之后的候选永不可达，已裁剪）。handler 入口固定为
// base 深度处写入 exc（槽 stack[base]），与原解释器 tryStack 语义一致。
struct JitExcCand {
    uint32_t targetIp;
    uint32_t typeIdx;      // UINT32_MAX = 裸 handler（无类型过滤）
    uint32_t base;         // 进入 try 时的静态栈深（槽）
};
struct JitExcDesc {
    uint32_t ipOff;
    uint32_t count;
    uint32_t mode;         // 0 = OP_RAISE，1 = OP_RERAISE（lax_jit_catch_err 不使用）
    uint32_t pad;
    JitExcCand cands[1];   // 实际分配 sizeof(JitExcDesc) + (count-1)*sizeof(JitExcCand)
};
// RAISE / RERAISE：弹异常或取 curExc，按 desc 匹配本帧 handler；命中返回候选下标 k>=0
// 并把异常写到 stack[base]、设置 curExc/insnIp；未命中（已设 g_jitRaised）返回 -1。
JitWord lax_jit_raise_val(VM* vm, Frame* f, JitWord descPtr, JitWord curD);
// 助手指令失败跳此入口：把 g_jitRaised 或 g_jitError 转成异常并匹配本帧 handler；
// 命中返回 k>=0（并清除已消费的 JIT 错误状态）；未命中原样保留错误状态返回 -1。
JitWord lax_jit_catch_err(VM* vm, Frame* f, JitWord descPtr, JitWord curD);
// OP_CALL 且 nkw==0 的内建 intrinsic 直连入口（含 str(int) 的 to_chars 快路径）：
// argv 指向首个实参（argv[-1] 为被调槽，机器码已确认 TAG_OBJ 且 jitIntrinsic != 0），
// packed = (ipOff << 32) | (funcIdx << 16) | npos；返回 0 成功、-1 失败。
JitWord lax_jit_call_intr(VM* vm, Frame* frame, const Value* argv, JitWord packed);
// Str + Str 专用拼接：结果写 *a、清空 *b；0 = 成功，2 = 非 Str+Str（未动栈，走通用慢路径），
// 1 = 失败（已写 JIT 错误状态）。
int lax_jit_concat_str(Value* a, Value* b);
// 丢弃一个栈槽（释放引用并清空），用于 `and`/`or` 未命中分支
void lax_jit_drop(Value* v);
// 最近一次 JIT 错误信息
const char* jitLastError();
// 供 jit_intrinsics.cpp 等独立翻译单元报告错误（写线程局部 JIT 状态）
void jitReportRaised(const Value& exc, const std::string& text);
void jitReportError(const std::string& text);
// 异常跨 JIT 帧传递：JIT 生成的机器码没有展开信息（unwind table），
// C++ 异常无法穿过它，因此助手捕获到 x-lang 异常后先暂存到线程局部，
// 由 callFunction 在 JIT 帧退出之后重新抛出。
// 供 vm.cpp 中同编译单元内联的 JIT 调用助手记录错误/接收异常（与 jit.cpp 内部状态同源）。
void jitStoreRaisedError(const Value& exc, const std::string& text);
int64_t jitAdoptPendingExc();
void jitStorePlainError(const std::string& msg);
bool jitHasRaised();
void jitTakeRaised(Value* out);
}

// 释放 JIT 生成的代码（可执行内存由后端分配）
void jitFreeCode(void* p);

// ---------------------------------------------------------------- 汇编后端接口
//
// 后端约定（所有平台一致）：
//  - 角色寄存器：VM*, Frame*, Value* ret, sp（字节偏移）, stackBase
//  - 本地值栈：Value stack[slots]（16 字节/槽），sp 指向"下一个可用槽"的字节偏移
//  - 栈顶槽地址 = stackBase + sp - 16
//  - a（次栈顶）= stackBase + sp - 32
//
// 所有权：后端在"释放"对象后必须把对应栈槽清空（tag=NONE），
// 否则 Frame 析构时会对同一对象二次 decref。
class Assembler {
public:
    virtual ~Assembler() = default;

    // 该后端能否用原生整数寄存器承载 int64/double 载荷并内联标量运算。
    // 32 位目标返回 false：translate 会跳过所有标量快路径，直接生成助手调用，
    // 避免 64 位值在 32 位寄存器里被截断（助手是正常 C++ 编译，语义正确）。
    virtual bool supportsNative64() const = 0;

    // 标签/跳转（不同后端的标签模型不同 → 全部为虚函数）
    virtual size_t newLabel() = 0;
    virtual void bind(size_t label) = 0;
    // 通知后端当前指令边界处的精确静态栈深（单位：槽，16B/槽）。
    // 后端据此把 push/pop 与槽寻址折叠成立即数偏移，省去对 R_SP 的反复加减；
    // slots < 0 表示控制流未知处，后端退回动态 R_SP 寄存器模式。
    virtual void setStackDepth(int slots) { (void)slots; }
    // 设置当前指令助手失败时的跳转目标（try 块内为本帧捕获冷块，否则为 errLabel）。
    virtual void setErrTarget(size_t l) { (void)l; }
    // 把冷代码块延迟到函数主体（含 errLabel 出口）之后发射；fn 内部须保证无落穿。
    virtual void deferCold(std::function<void()> fn) { (void)fn; }
    // 本帧 deref 读写内联快路径（native64 且 extDerefs 已就绪时接管）；返回 false 时调用方走 auxCall。
    virtual bool loadDerefFast(uint16_t idx, uint32_t ipOff, size_t errL) {
        (void)idx; (void)ipOff; (void)errL; return false;
    }
    virtual bool storeDerefFast(uint16_t idx, uint32_t ipOff, size_t errL) {
        (void)idx; (void)ipOff; (void)errL; return false;
    }
    // 调异常处理助手 fn(vm, f, descPtr, curD) 并按下标跳转到对应 targetLabels[k]；
    // 返回负值（未命中）跳 failLabel。块以无条件跳转收尾，不落穿到后续代码。
    virtual void excHelperJump(void* fn, void* desc, int curD,
                               const std::vector<size_t>& targetLabels,
                               size_t failLabel, uint32_t ipOff) {
        (void)fn; (void)desc; (void)curD; (void)targetLabels; (void)failLabel; (void)ipOff;
    }

    // ---- 必须实现的原语 ----
    virtual void prologue(int stackBytes) = 0;
    virtual void ret() = 0;                                // *ret = stack[0]; 返回 0
    virtual void errorExit() = 0;                          // 返回 1（错误）
    virtual void pushConstInt(int64_t v) = 0;
    virtual void pushConstFloat(double v) = 0;
    virtual void pushConstNone() = 0;                 // 压入真正的 None（tag=NONE），非整数 0
    // 布尔常量必须用独立的 tag（TAG_BOOL）压栈：
    // 若复用 TAG_INT，`True == 1` 在 JIT 下与解释器（tag 不同 → 不相等）行为不一致。
    virtual void pushConstBool(bool v) = 0;
    virtual void pushLocal(int idx) = 0;                   // locals[idx]（含 incref）
    virtual void storeLocal(int idx) = 0;                  // 栈顶 → locals[idx]（所有权转移）
    virtual void pop() = 0;
    virtual void dup() = 0;
    // 二元运算：检查栈顶两值 tag → 分支到 int/float/helper 路径（不弹栈）
    virtual void binaryDispatch(int op, size_t intL, size_t floatL, size_t helperL) = 0;
    virtual void binaryIntOp(int op, size_t helperL) = 0;   // int 快速路径（helperL 用于回退）
    // float 快速路径。helperL 用于回退：DIV 的除数为 ±0.0 时必须回退，
    // 由助手抛出「除零错误」（否则 JIT 会得到 inf，与解释器不一致）。
    virtual void binaryFloatOp(int op, size_t helperL) = 0;
    virtual void binaryHelper(int op) = 0;                 // 调助手 + 错误检查
    // 直线内联整数快路径（ADD/SUB/MUL）：主代码只生成「两 tag 判 INT → 内联计算」，
    // 不跳转、不写回 tag（a 槽已是 INT）、不清 b 槽（INT 无引用）；float/混合/helper
    // 慢路径统一延迟到函数末尾冷区发射。返回 true 表示后端已处理（调用方无需再走
    // binaryDispatch/intL/floatL/helperL 布局）；返回 false 时后端未生成任何代码。
    virtual bool binaryArithFast(int op, uint32_t ipOff) { (void)op; (void)ipOff; return false; }
    // 融合 COMPARE_xx + JUMP_IF_FALSE/TRUE：弹出两操作数，直接比较并按结果跳到
    // target（或落空继续），不物化 TAG_BOOL 栈槽。仅当 spSlots 静态已知时由后端接管。
    virtual bool compareBranchFused(int op, bool branchIfTrue, size_t target,
                                    uint32_t ipOff) {
        (void)op; (void)branchIfTrue; (void)target; (void)ipOff; return false;
    }
    virtual void compareDispatch(int op, size_t intL, size_t floatL, size_t helperL) = 0;
    virtual void compareIntOp(int op) = 0;
    virtual void compareFloatOp(int op) = 0;
    virtual void compareHelper(int op) = 0;
    virtual void unaryNegDispatch(size_t intL, size_t floatL, size_t helperL) = 0;
    virtual void unaryNegIntOp() = 0;
    virtual void unaryNegFloatOp() = 0;
    virtual void unaryNegHelper() = 0;
    // 一元 +：数值原样保留（解释器 isNum() 才通过）。
    // dispatch 检查 tag，非 INT/FLOAT 跳 helperL；helper 走 lax_jit_unary 报错。
    virtual void unaryPosDispatch(size_t helperL) = 0;
    virtual void unaryPosHelper() = 0;
    virtual void unaryNot() = 0;                           // 完整实现（标量内联 + OBJ helper）
    virtual void truthyBranch(bool ifTrue, size_t target) = 0;  // pop + 真值 + 分支
    virtual void jump(size_t target) = 0;
    // 记录"当前正在执行的 IR 偏移"到 frame->ip。
    // JIT 出错时由 VM 用 frame->ip 查 lineTable 生成回溯，若不更新，
    // 回溯里的行号会退回函数定义行，与解释器不一致。
    virtual void setIp(uint32_t off) = 0;
    // 函数调用（OP_CALL / OP_CALL_METHOD）。ipOff 指向该指令起始字节，
    // npos / nkw 为指令内嵌的实参个数（编译期已知，用于内建特化快路径
    // 直接定位被调对象槽）。
    virtual void callInsn(int op, uint32_t ipOff, uint32_t npos, uint32_t nkw,
                          size_t helperL) = 0;
    // 全局变量读写。nameIdx 为 IR 名字表下标；失败跳 helperL。
    virtual void loadGlobal(uint32_t nameIdx, size_t helperL) = 0;
    virtual void storeGlobal(uint32_t nameIdx, size_t helperL) = 0;
    // 通用"辅助指令"：属性/下标/cell/构建容器/解包/字符串常量等，
    // 统一调 lax_jit_op(vm, frame, sp, (operand<<8)|op) —— 内部就是解释器
    // 那一份语义（VM::opXxx），所以两边行为逐字节一致。
    // 返回新 sp；<0 表示出错（跳 helperL）。ipOff 用于出错时的行号。
    virtual void auxOp(uint32_t op, uint64_t operand, uint32_t ipOff, size_t helperL) = 0;
    // 同上，但直接调用指定的助手函数（fn 签名与 lax_jit_op 相同）。
    // 属性/下标这类高频指令走这里，省掉 lax_jit_op 里的 switch 分派。
    virtual void auxCall(void* fn, uint64_t operand, uint32_t ipOff, size_t helperL) = 0;
    // 属性访问的内联快路径（单态隐藏类 IC）。
    //   ic    : 该指令专属的 JitAttrIC（编译期分配，运行时由助手回填）
    //   missL : 未命中（非实例 / Shape 变化 / 槽号越界）时跳到通用助手路径
    //   doneL : 快路径结束后跳到这里（与助手路径汇合）
    // 语义约定：快路径在成功时保持 sp 不变（LOAD 用结果替换栈顶槽，
    // STORE 释放旧值并把栈顶值搬进槽、sp -= 16）。
    virtual void loadAttrIC(uint32_t nameIdx, JitAttrIC* ic, size_t missL, size_t doneL) = 0;
    virtual void storeAttrIC(uint32_t nameIdx, JitAttrIC* ic, size_t missL, size_t doneL) = 0;
    // 方法加载的内联快路径（单态接收者类型 + 缓存 stub）。
    // 命中时把栈顶接收者变成 (func, self) 两个槽：原槽写 stub（incref），
    // 新槽沿用接收者所有权（不额外 incref/decref），sp += 16。
    virtual void loadMethodIC(uint32_t nameIdx, JitMethodIC* ic, size_t missL, size_t doneL) = 0;
    // 全局变量读的内联快路径（单态模块 + 单态页 IC）。
    // 命中时把 pages[uid>>6] 的第 off 槽搬到新栈顶并补一次 incref；
    // 未命中（模块变了 / 页未分配 / 已 del）跳 missL 走通用助手。
    virtual void loadGlobalIC(uint32_t nameIdx, JitGlobalIC* ic, size_t missL, size_t doneL) = 0;
    // for 循环：lax_jit_for_iter 返回 (newsp<<1)|hasMore，-1 出错；
    // hasMore==0 时跳 exitL（迭代器已被助手弹出）。
    virtual void forIter(uint32_t ipOff, size_t exitL, size_t helperL) = 0;
    // `and`/`or`：真值判断但"命中分支时保留栈顶值"，不命中则丢弃栈顶。
    virtual void truthyPeekBranch(bool ifTrue, size_t target) = 0;
    // 生成可执行代码：返回代码指针（由引擎负责释放）；失败返回 nullptr
    virtual void* finalize() = 0;

    // 错误出口标签（finalize 时绑定 errorExit 代码）
    size_t errLabel = 1;
};

// 创建当前平台的后端（按编译目标平台选择）
Assembler* createAssembler();

// ---------------------------------------------------------------- JIT 引擎
class JitEngine {
public:
    // 热点阈值：降低到 8 使真实程序（含短循环/少量调用）更快受益于 JIT。
    // 阈值过低会导致冷函数也编译、增加启动开销；8 是实测的折中值。
    static constexpr uint32_t THRESHOLD = 8;
    // 运行时可调阈值（测试用：设为 1 可强制所有函数在首次调用时编译，
    // 从而让 JIT 一致性测试真正覆盖 JIT 代码路径，而非只走解释器）。
    uint32_t threshold = THRESHOLD;

    JitFn lookup(const IRFunc* fn);
    // 解析一个函数是否可 JIT：命中返回代码指针并写出栈槽需求；
    // 未编译时内部按阈值触发编译。热路径无锁（thread_local 缓存）。
    // 返回 nullptr 表示该函数应走解释器（未达阈值 / 已禁用 / 编译失败）。
    JitFn resolve(const IRFunc* fn, size_t* outSlots);
    // 已编译函数所需的值栈槽数（未编译返回 0）
    size_t stackSlots(const IRFunc* fn);
    // 函数执行期间可能到达的最大值栈槽数（不含余量），供极简帧池精确清槽
    static size_t exactMaxStack(const IRFunc* fn);
    // 该函数是否已被标记为"无法 JIT"（线程安全）
    bool isDisabled(const IRFunc* fn);
    void recordCall(const IRFunc* fn);
    // 编译（失败返回 nullptr）
    JitFn compile(const IRFunc& fn);
    JitFn compileWithConsts(const IRFunc& fn, const std::vector<IRConst>& consts);
    bool enabled = true;
    uint64_t compiledCount = 0;
    uint64_t attempted = 0;
    const std::vector<IRConst>* consts = nullptr;   // 当前程序常量池（VM 设置）
    std::unordered_set<const IRFunc*> disabled;     // 编译失败的函数
    ~JitEngine();

private:
    // 引擎状态可被 goroutine 间接访问（callFunction → recordCall），
    // 必须用锁保护，否则 TSAN 能稳定复现 counts/cache 的哈希桶数据竞争。
    mutable std::mutex mu;
    std::unordered_map<const IRFunc*, uint32_t> counts;
    std::unordered_map<const IRFunc*, JitFn> cache;
    std::unordered_map<const IRFunc*, size_t> slotCache;   // 每个已编译函数的栈槽需求
    std::vector<void*> regions;   // 已分配的可执行内存
    std::vector<JitAttrIC*> icBlocks;     // 每个已编译函数的属性 IC 块（随引擎释放）
    std::vector<JitGlobalIC*> gicBlocks;  // 全局读 IC 块（同上）
    std::vector<std::pair<JitMethodIC*, size_t>> micBlocks;  // 方法 IC 块与长度
    std::vector<void*> excDescBlocks;   // JitExcDesc 变长分配块（随引擎释放）
};

// 判断函数是否在 JIT 支持的指令子集内
bool jitSupports(const IRFunc& fn);

} // namespace lax
