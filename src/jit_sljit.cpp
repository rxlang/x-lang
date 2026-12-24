// jit_sljit.cpp — 基于 SLJIT 的跨架构 JIT 后端
//
// 为什么换掉手写汇编
// ─────────────────
// x-lang 早期为 x86-64 / x86-32 / arm64 / arm32 各手写一份汇编后端
// （jit_backends.cpp 519 行 + jit_backends2.cpp 1475 行 = 1994 行）。
// 问题不在"手写汇编"本身，而在于**与 ISA 无关的语义逻辑被手抄进了 4 份后端**：
//
//   历史上实测到的 3 个严重 bug，全部源于此：
//     · `%` 与 `//` 走错分派路径（binaryIntOp 只内联 ADD/SUB/MUL，
//       但白名单放行了 MOD/DIV/FLOORDIV → 原样返回左操作数）
//     · 一元负号读 tag 的偏移写成 -8（应为 -16）→ int 被误判为对象
//     · None 常量被编译成 tag=INT 的 0 → `return None` 变成整数 0
//
//   这类错误在 4 份手抄代码里只需错一份就会出现，且无法通过交叉审查发现。
//
// 本文件的做法
// ───────────
// 用 SLJIT（BSD-2-Clause，零外部依赖）重写：
//   · ISA 相关部分由 SLJIT 自动选择（x86 / x86-64 / ARM / ARM64 / RISC-V …）
//   · **语义逻辑只写一份**，跨所有架构共享
//   · 新增一条 VM 指令只需改本文件一处
//
// 内存布局约定
// ───────────
// Value = { uint64_t tag; union { bool b; int64_t i; double d; Obj* obj; } u; }
// → 16 字节；tag 在偏移 0，payload 在偏移 8
//
// 值栈：Frame::stack（std::vector<Value>），由 VM 在进入 JIT 前 resize 到位
//   栈顶槽地址   = stackBase + sp - 16
//   槽的 tag     = [栈顶槽地址]
//   槽的 payload = [栈顶槽地址 + 8]
// 其中 stackBase = frame->stack.data()，sp 为字节偏移（16 字节/槽）
//   a（次栈顶）  = stackBase + sp - 32
//
// 所有权规则（关键！）
// ──────────────
// Frame::stack 是 std::vector<Value>，帧销毁时会对每个槽执行 Value 析构 →
// 对 TAG_OBJ 的槽执行 decref。因此 JIT 在"释放"一个对象后**必须把槽清空**
// （tag 写 TAG_NONE），否则会被二次 decref → use-after-free。
// 同理，把值的所有权转移给 *ret 或 locals[i] 时也要清空源槽。
//
// SLJIT 使用要点（均为实测确认）
// ──────────────────────────
//   1. 入口参数用 W（saved）而非 W_R（scratch）：多参数时 W_R 会让
//      sljit_emit_enter 直接 abort。W → 参数落在 S0/S1/S2。
//   2. 寄存器编号空间：SLJIT_NUMBER_OF_REGISTERS=13（x86-64），
//      R0..R6 = 编号 1..7，S0..S5 = 编号 13..8，两段不重叠。
//      scratches=7, saveds=6 恰好覆盖全部 13 个通用寄存器。
//   3. 调用 C 函数必须用 sljit_emit_icall（sljit_emit_call 不接受函数地址），
//      且参数类型**不能带 _R 后缀**（call 的参数恒在 R0,R1,…）。
//   4. sljit_emit_icall 会破坏全部 scratch 寄存器；
//      需要跨调用存活的值必须放在 saved 寄存器。
//   5. 浮点访存必须带 SLJIT_MEM_ALIGNED_32（double 载荷是 8 字节对齐）。
//   6. sljit_emit_fcopy 的参数顺序是 (freg, gpReg)。
//   7. 标签必须在"绑定位置"创建：bind() 时调用 sljit_emit_label，
//      跳转在 finalize() 时统一 sljit_set_label。
//   8. 生成后的代码不再拷贝到别处（避免相对 call 在搬移后失效），
//      直接使用 SLJIT 分配的可执行内存。

#include <functional>
#include "jit.h"
#include "vm.h"

extern "C" {
#include "sljitLir.h"
}

namespace lax {

// ---------------------------------------------------------------- 实例布局偏移
// 属性访问的内联快路径直接在机器码里读 InstanceObj 的字段，需要几个固定偏移。
// 这里用真实对象的成员地址差算出来，而不是写死数字或 offsetof：Obj 有虚函数、
// InstanceObj 非标准布局，offsetof 只在"标准布局"下保证正确。
// 关于 std::vector 的布局假设：libstdc++ 与 libc++ 的 vector 都是
// { begin, end, cap } 三个指针，因此 +0 = 首元素、+8 = 尾后指针。
// 这里只比较 [begin, end) 的字节长度，不假设元素大小。
namespace {
struct InstLayout {
    sljit_sw type;        // Obj::type（1 字节，ObjType 是 uint8_t 枚举）
    sljit_sw shape;       // InstanceObj::shape
    sljit_sw slotsBegin;  // slots 的首元素指针
    sljit_sw slotsFinish; // slots 的尾后指针
    sljit_sw instanceTag; // ObjType::Instance 的数值
};
const InstLayout& instLayout() {
    static InstLayout L = [] {
        InstanceObj probe;
        InstLayout r;
        r.type = (sljit_sw)((const char*)&probe.type - (const char*)&probe);
        r.shape = (sljit_sw)((const char*)&probe.shape - (const char*)&probe);
        r.slotsBegin = (sljit_sw)((const char*)&probe.slots - (const char*)&probe);
        r.slotsFinish = r.slotsBegin + (sljit_sw)sizeof(void*);
        r.instanceTag = (sljit_sw)(uint8_t)ObjType::Instance;
        return r;
    }();
    return L;
}

// 全局读 IC 需要的几个偏移。同样用真实对象的成员地址差算，
// 不写死数字：ModuleObj 有虚函数与 std::string，布局随实现变化。
struct GlobalLayout {
    sljit_sw frameModule;   // Frame::module
    sljit_sw pagesBegin;    // ModuleObj::globals.pages 的首指针
    sljit_sw pagesFinish;   // pages 的尾后指针（相减得字节长度）
    sljit_sw pagePresent;   // GlobalPage::present（位图）
    sljit_sw icModule;      // JitGlobalIC::module
    sljit_sw icPage;        // JitGlobalIC::page
    sljit_sw icSlot;        // JitGlobalIC::slot
    sljit_sw icPageIdx;     // JitGlobalIC::pageIdx
    sljit_sw icMask;        // JitGlobalIC::mask
    sljit_sw sharedRefs;    // &g_sharedRefs
    sljit_sw objRefcount;   // Obj::refcount（uint32_t）
    sljit_sw objIntrinsic;  // Obj::jitIntrinsic（uint8_t）
    sljit_sw micFunc;       // JitMethodIC::func
    sljit_sw micType;       // JitMethodIC::type
};
const GlobalLayout& globalLayout() {
    static GlobalLayout L = [] {
        Frame frame;
        ModuleObj mod("");
        GlobalPage page;
        JitGlobalIC ic;
        GlobalLayout r;
        r.frameModule = (sljit_sw)((const char*)&frame.module - (const char*)&frame);
        r.pagesBegin = (sljit_sw)((const char*)&mod.globals.pages - (const char*)&mod);
        r.pagesFinish = r.pagesBegin + (sljit_sw)sizeof(void*);
        r.pagePresent = (sljit_sw)((const char*)&page.present - (const char*)&page);
        r.icModule = (sljit_sw)((const char*)&ic.module - (const char*)&ic);
        r.icPage = (sljit_sw)((const char*)&ic.page - (const char*)&ic);
        r.icSlot = (sljit_sw)((const char*)&ic.slot - (const char*)&ic);
        r.icPageIdx = (sljit_sw)((const char*)&ic.pageIdx - (const char*)&ic);
        r.icMask = (sljit_sw)((const char*)&ic.mask - (const char*)&ic);
        r.sharedRefs = (sljit_sw)(uintptr_t)&g_sharedRefs;
        Obj probe(ObjType::Str);
        r.objRefcount = (sljit_sw)((const char*)&probe.refcount - (const char*)&probe);
        r.objIntrinsic = (sljit_sw)((const char*)&probe.jitIntrinsic - (const char*)&probe);
        JitMethodIC mic;
        r.micFunc = (sljit_sw)((const char*)&mic.func - (const char*)&mic);
        r.micType = (sljit_sw)((const char*)&mic.type - (const char*)&mic);
        return r;
    }();
    return L;
}

// deref 内联快路径用到的成员偏移（运行时取真实实例地址差，不写死布局）
struct DerefLayout {
    sljit_sw frameExtDerefs;
    sljit_sw cellV;
    sljit_sw objType;
};
const DerefLayout& derefLayout() {
    static DerefLayout D = [] {
        Frame f;
        CellObj c;
        Obj o(ObjType::Cell);
        DerefLayout d;
        d.frameExtDerefs = (sljit_sw)((const char*)&f.extDerefs - (const char*)&f);
        d.cellV = (sljit_sw)((const char*)&c.v - (const char*)&c);
        d.objType = (sljit_sw)((const char*)&o.type - (const char*)&o);
        return d;
    }();
    return D;
}
}   // namespace

// Value 的 tag 取值（与 value.h 的 TAG_* 一致）
enum {
    JIT_TAG_NONE  = 0,
    JIT_TAG_BOOL  = 1,
    JIT_TAG_INT   = 2,
    JIT_TAG_FLOAT = 3,
    JIT_TAG_OBJ   = 4,
};

// ---------------------------------------------------------------- 寄存器分配
//
// 64 位目标（x86-64 / arm64，13 个通用寄存器）：无内存基址限制。
//   入口参数（saved）：S0=vm, S1=frame, S2=ret
//   常驻状态（saved）：S3=stackBase, S4=sp, S5=localsBase
//
// 32 位目标（x86-32 / arm32，12 个通用寄存器）：
//   x86-32 的 S3..S8 是"虚拟寄存器"（用 ebp 相对寻址），**不能作内存基址**
//   （SLJIT 的 CHECK_IF_VIRTUAL_REGISTER）。因此把需要作 base 的
//   frame/stack/locals 放在 S0/S1/S2（唯一可 base 的 saved 寄存器），
//   而 vm/sp/ret 放在虚拟寄存器 S3/S4/S5。prologue 里完成重映射。
//   入口参数固定落在 S0=vm, S1=frame, S2=ret（SLJIT_ARGS3 约定）。
constexpr bool NATIVE64 = (sizeof(sljit_sw) >= sizeof(int64_t));

constexpr sljit_s32 R_VM    = NATIVE64 ? SLJIT_S0 : SLJIT_S3;
constexpr sljit_s32 R_FRAME = NATIVE64 ? SLJIT_S1 : SLJIT_S0;
constexpr sljit_s32 R_RET   = NATIVE64 ? SLJIT_S2 : SLJIT_S4;
constexpr sljit_s32 R_STACK = NATIVE64 ? SLJIT_S3 : SLJIT_S1;
constexpr sljit_s32 R_SP    = NATIVE64 ? SLJIT_S4 : SLJIT_S5;
constexpr sljit_s32 R_LOC   = NATIVE64 ? SLJIT_S5 : SLJIT_S2;

constexpr sljit_s32 T0 = SLJIT_R0;   // 通用临时
constexpr sljit_s32 T1 = SLJIT_R1;
constexpr sljit_s32 T2 = SLJIT_R2;
constexpr sljit_s32 T3 = SLJIT_R3;
constexpr sljit_s32 T4 = SLJIT_R4;
constexpr sljit_s32 T5 = SLJIT_R5;
constexpr sljit_s32 T6 = SLJIT_R6;   // 仅 64 位目标可用

constexpr sljit_s32 F0 = SLJIT_FR0;
constexpr sljit_s32 F1 = SLJIT_FR1;

// =================================================================
// SljitAssembler —— 基于 SLJIT 的后端实现
// =================================================================
class SljitAssembler : public Assembler {
public:
    sljit_compiler* c = nullptr;
    bool ok = true;                 // 编译过程中是否出错
    // 64 位目标：sljit_sw = 8 字节，Value 的 tag/payload 可直接用整数寄存器搬运，
    // 且 int64 标量运算可内联。32 位目标：sljit_sw = 4 字节，寄存器无法承载
    // int64/double 载荷，所有标量运算回退 C 助手（助手是正常 C++ 编译，语义正确），
    // JIT 只保留控制流/常量/局部变量/栈操作/调用，并用浮点寄存器做 8 字节搬运。
    static constexpr bool native64 = (sizeof(sljit_sw) >= sizeof(int64_t));
    // 32 位目标只有 12 个通用寄存器：scratch+save 必须 ≤ 12。
    // saved 固定 6 个（vm/frame/ret/stack/sp/loc），scratch 最多 6 个（R0..R5，不使用 T6）。
    static constexpr sljit_s32 SCRATCHES = native64 ? 7 : 6;
    static constexpr sljit_s32 SAVEDS    = 6;

    // 标签池：id → sljit_label*（bind 时在当前位置创建）
    std::vector<sljit_label*> slabels;
    // 待回填的跳转
    struct PendingJump { sljit_jump* jump; size_t label; };
    std::vector<PendingJump> pending;

    int spSlots = 0;
    bool spDirty = false;
    // 当前指令助手失败时的目标标签（try 块内指向本帧捕获冷块，否则为 errLabel）
    size_t curErrL = 1;
    // 延迟到函数末尾发射的冷代码块（慢路径），避免冷块打断热代码直线布局
    std::vector<std::function<void()>> deferredCold;

    bool supportsNative64() const override { return native64; }

    void setErrTarget(size_t l) override { curErrL = l; }
    void deferCold(std::function<void()> fn) override { deferredCold.push_back(std::move(fn)); }

    void setStackDepth(int slots) override {
        if (slots >= 0) {
            spSlots = slots;
            spDirty = true;
        } else {
            ensureSpReg();
            spSlots = -1;
            spDirty = false;
        }
    }
    void ensureSpReg() {
        if (spDirty && spSlots >= 0) {
            op1(SLJIT_MOV, R_SP, 0, SLJIT_IMM, (sljit_sw)spSlots * 16);
            spDirty = false;
        }
    }

    SljitAssembler() {
        c = sljit_create_compiler(nullptr);
        if (!c) { ok = false; return; }
        // 基类约定：label 0 保留，label 1 = errLabel
        slabels.resize(2, nullptr);
        curErrL = errLabel;
        if (getenv("LAX_JIT_VERBOSE")) sljit_compiler_verbose(c, stderr);
    }
    ~SljitAssembler() override {
        if (c) sljit_free_compiler(c);
    }

    // ---- 标签 ----
    size_t newLabel() override {
        slabels.push_back(nullptr);
        return slabels.size() - 1;
    }
    void bind(size_t label) override {
        if (!c || label >= slabels.size()) return;
        if (!slabels[label]) slabels[label] = sljit_emit_label(c);
        spDirty = true;
    }
    void addJump(sljit_jump* j, size_t label) {
        if (j) pending.push_back({j, label});
    }
    void jump(size_t target) override {
        if (!c) return;
        addJump(sljit_emit_jump(c, SLJIT_JUMP), target);
    }
    // 条件跳转：src1 cc src2 → target
    void jumpIf(sljit_s32 cc, sljit_s32 src1, sljit_sw src1w,
                sljit_s32 src2, sljit_sw src2w, size_t target) {
        if (!c) return;
        addJump(sljit_emit_cmp(c, cc, src1, src1w, src2, src2w), target);
    }
    void jumpIfImm(sljit_s32 cc, sljit_s32 src1, sljit_sw src1w,
                   sljit_sw imm, size_t target) {
        jumpIf(cc, src1, src1w, SLJIT_IMM, imm, target);
    }

    // ---- 基本发射helpers ----
    void op1(sljit_s32 o, sljit_s32 d, sljit_sw dw, sljit_s32 s, sljit_sw sw) {
        if (c) sljit_emit_op1(c, o, d, dw, s, sw);
    }
    void op2(sljit_s32 o, sljit_s32 d, sljit_sw dw, sljit_s32 s1, sljit_sw s1w,
             sljit_s32 s2, sljit_sw s2w) {
        if (c) sljit_emit_op2(c, o, d, dw, s1, s1w, s2, s2w);
    }
    // ---- 内存读写 ----
    // tag 与指针在 32 位下可用整数寄存器（值域在 32 位内）；payload 的
    // int64/double 必须用下面的 loadPayload/storePayload（8 字节安全）。
    void store64(sljit_s32 addrReg, sljit_sw off, sljit_s32 src) {
        op1(SLJIT_MOV, SLJIT_MEM1(addrReg), off, src, 0);
    }
    void storeImm(sljit_s32 addrReg, sljit_sw off, sljit_sw v) {
        op1(SLJIT_MOV, SLJIT_MEM1(addrReg), off, SLJIT_IMM, v);
    }
    void load64(sljit_s32 dst, sljit_s32 addrReg, sljit_sw off) {
        op1(SLJIT_MOV, dst, 0, SLJIT_MEM1(addrReg), off);
    }
    // 8 字节整数常量 → 内存（仅 64 位目标使用；32 位目标不走 pushConstInt 快路径）
    void storeImm64(sljit_s32 addrReg, sljit_sw off, uint64_t v) {
        if (native64) {
            op1(SLJIT_MOV, SLJIT_MEM1(addrReg), off, SLJIT_IMM, (sljit_sw)(int64_t)v);
            return;
        }
        // 32 位兜底：拆成低/高两个 32 位立即数写入（用于 tag=0 清零等）
        storeImm(addrReg, off, (sljit_sw)(int32_t)(uint32_t)v);
        storeImm(addrReg, off + 4, (sljit_sw)(int32_t)(uint32_t)(v >> 32));
    }
    // 8 字节 payload 搬运（跨 32/64 位安全）：借浮点寄存器 F_TMP 做位级中转。
    // SLJIT 的 F64 在 32 位目标上仍是 64 位寄存器，MOV_F64 是纯位搬运，不改变数值。
    static constexpr sljit_s32 F_TMP = SLJIT_FR2;
    void loadPayload(sljit_s32 addrReg, sljit_sw off) {
        sljit_emit_fmem(c, SLJIT_MOV_F64 | SLJIT_MEM_ALIGNED_32, F_TMP, SLJIT_MEM1(addrReg), off);
    }
    void storePayload(sljit_s32 addrReg, sljit_sw off) {
        sljit_emit_fmem(c, SLJIT_MOV_F64 | SLJIT_MEM_STORE | SLJIT_MEM_ALIGNED_32,
                        F_TMP, SLJIT_MEM1(addrReg), off);
    }
    // 载入 double（从槽的 payload）
    void loadF64From(sljit_s32 dstF, sljit_s32 addrReg) {
        sljit_emit_fmem(c, SLJIT_MOV_F64 | SLJIT_MEM_ALIGNED_32, dstF, SLJIT_MEM1(addrReg), 8);
    }
    void storeF64To(sljit_s32 srcF, sljit_s32 addrReg) {
        sljit_emit_fmem(c, SLJIT_MOV_F64 | SLJIT_MEM_STORE | SLJIT_MEM_ALIGNED_32,
                        srcF, SLJIT_MEM1(addrReg), 8);
    }
    // 调用 C 函数（参数在 R0,R1,…；返回值在 R0）
    void callC(const void* fn, sljit_s32 argTypes) {
        if (!c) return;
        sljit_emit_icall(c, SLJIT_CALL, argTypes, SLJIT_IMM, (sljit_sw)(uintptr_t)fn);
    }

    // ---- 栈槽地址 ----
    void topAddr(sljit_s32 dst) {          // 栈顶槽（b）
        if (spSlots >= 1) {
            op2(SLJIT_ADD, dst, 0, R_STACK, 0, SLJIT_IMM, (sljit_sw)(spSlots - 1) * 16);
        } else {
            ensureSpReg();
            op2(SLJIT_ADD, dst, 0, R_STACK, 0, R_SP, 0);
            op2(SLJIT_SUB, dst, 0, dst, 0, SLJIT_IMM, 16);
        }
    }
    void aAddr(sljit_s32 dst) {            // a（次栈顶）
        if (spSlots >= 2) {
            op2(SLJIT_ADD, dst, 0, R_STACK, 0, SLJIT_IMM, (sljit_sw)(spSlots - 2) * 16);
        } else {
            ensureSpReg();
            op2(SLJIT_ADD, dst, 0, R_STACK, 0, R_SP, 0);
            op2(SLJIT_SUB, dst, 0, dst, 0, SLJIT_IMM, 32);
        }
    }
    void bAddr(sljit_s32 dst) { topAddr(dst); }   // b（栈顶）
    // 清空一个栈槽（所有权已转移或已释放）：Value 析构只看 tag==TAG_OBJ，payload 无需清零
    void clearSlot(sljit_s32 addrReg) {
        storeImm(addrReg, 0, JIT_TAG_NONE);
    }
    void pushSlot() {
        if (spSlots >= 0) { spSlots++; spDirty = true; }
        else op2(SLJIT_ADD, R_SP, 0, R_SP, 0, SLJIT_IMM, 16);
    }
    void popSlot() {
        if (spSlots >= 0) { spSlots--; spDirty = true; }
        else op2(SLJIT_SUB, R_SP, 0, R_SP, 0, SLJIT_IMM, 16);
    }

    // ---------------------------------------------------------------- refcount
    // 内联引用计数增减（对应 E6）。
    //
    // g_sharedRefs 是运行期切换的（第一次 `go` 之前为 false），所以生成码里
    // 每次都读一次这个字节：
    //   · false（单线程，绝大多数脚本）→ 直接 inc/dec 内存里的 uint32
    //   · true（有 goroutine）→ 跳回原来的助手，走原子路径
    // 切换点只会从 false 变 true，且置位发生在线程创建之前，因此已经编译好
    // 的代码在切换后同样会走原子路径 —— 不需要让旧代码失效。
    //
    // 对象指针通过 SLJIT_R0 传入（与原来的 callC 约定一致），内部只用 R0/R1：
    // 调用点的 T0..T6 可能正存着活值，不能被这里破坏。
    void emitIncrefInline() {
        const GlobalLayout& G = globalLayout();
        size_t doneL = newLabel(), atomicL = newLabel();
        jumpIfImm(SLJIT_EQUAL, SLJIT_R0, 0, 0, doneL);        // null 直接跳过
        op1(SLJIT_MOV_U8, SLJIT_R1, 0, SLJIT_MEM0(), G.sharedRefs);
        jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R1, 0, 0, atomicL);
        op2(SLJIT_ADD | SLJIT_32, SLJIT_MEM1(SLJIT_R0), G.objRefcount,
            SLJIT_MEM1(SLJIT_R0), G.objRefcount, SLJIT_IMM, 1);
        jump(doneL);
        bind(atomicL);
        callC((const void*)&lax_jit_incref, SLJIT_ARGS1(W, W));
        bind(doneL);
    }
    void emitReleaseInline() {
        const GlobalLayout& G = globalLayout();
        size_t doneL = newLabel(), atomicL = newLabel();
        jumpIfImm(SLJIT_EQUAL, SLJIT_R0, 0, 0, doneL);
        op1(SLJIT_MOV_U8, SLJIT_R1, 0, SLJIT_MEM0(), G.sharedRefs);
        jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R1, 0, 0, atomicL);
        op2(SLJIT_SUB | SLJIT_32, SLJIT_MEM1(SLJIT_R0), G.objRefcount,
            SLJIT_MEM1(SLJIT_R0), G.objRefcount, SLJIT_IMM, 1);
        op1(SLJIT_MOV_U32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_R0), G.objRefcount);
        jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R1, 0, 0, doneL);
        callC((const void*)&lax_jit_destroy, SLJIT_ARGS1(W, W));   // 计数已到 0，只析构
        jump(doneL);
        bind(atomicL);
        callC((const void*)&lax_jit_release, SLJIT_ARGS1(W, W));
        bind(doneL);
    }

    // 全局变量读写：lax_jit_load_global / lax_jit_store_global
    // 两者都把「当前 sp」传入并返回新的 sp（可能 ±1 槽）。
    void globalIo(const void* fn, int64_t nameIdx, size_t helperL) {
        ensureSpReg();
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
        op1(SLJIT_MOV, SLJIT_R2, 0, R_SP, 0);
        op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM, (sljit_sw)nameIdx);
        callC(fn, SLJIT_ARGS4(W, W, W, W, W));
        jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, helperL);
        op1(SLJIT_MOV, R_SP, 0, SLJIT_R0, 0);
        spSlots = -1; spDirty = false;
    }
    void loadGlobal(uint32_t nameIdx, size_t helperL) override {
        if (!c) return;
        globalIo((const void*)&lax_jit_load_global, (int64_t)nameIdx, helperL);
    }
    void storeGlobal(uint32_t nameIdx, size_t helperL) override {
        if (!c) return;
        globalIo((const void*)&lax_jit_store_global, (int64_t)nameIdx, helperL);
    }

    // ---------------------------------------------------------------- 全局读 IC
    // 内联的单态快路径（对应 jit.cpp 的 lax_jit_load_global_ic）。
    //
    // 命中条件（全部在生成码里判定，任一条不满足 → missL 走慢路径）：
    //   !g_sharedRefs（多线程下页表会被并发扩容，无锁读不安全）
    //   ∧ frame->module == ic->module
    //   ∧ ic->pageIdx*8 < pages 字节长度            （未回填时 pageIdx=-1 必失败）
    //   ∧ pages[pageIdx] == ic->page                （页一旦分配就不移动）
    //   ∧ page->present & ic->mask                  （uid 已定义且没被 del）
    // 命中后直接把 ic->slot 搬成新栈顶槽，对象则补一次 incref。
    void loadGlobalIC(uint32_t nameIdx, JitGlobalIC* ic, size_t missL, size_t doneL) override {
        (void)nameIdx;
        if (!c) return;
        if (!native64 || !ic) { jump(missL); return; }
        const int entryD = spSlots;   // 入口栈深：模块命中分支 pushSlot 会改动 spSlots，兄弟分支绑定标签时必须恢复
        const GlobalLayout& G = globalLayout();
        JitGlobalIC probe;
        const sljit_sw offBuiltinVal = (sljit_sw)((const char*)&probe.builtinVal -
                                                (const char*)&probe);
        size_t bLtL = newLabel(), hitBuiltinL = newLabel();
        op1(SLJIT_MOV_U8, T2, 0, SLJIT_MEM0(), G.sharedRefs);
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, 0, missL);
        op1(SLJIT_MOV, T0, 0, R_FRAME, 0);
        load64(T0, T0, G.frameModule);                // frame->module
        op1(SLJIT_MOV, T1, 0, SLJIT_IMM, (sljit_sw)(uintptr_t)ic);
        load64(T2, T1, G.icModule);
        jumpIf(SLJIT_NOT_EQUAL, T0, 0, T2, 0, bLtL);
        // pages 字节长度
        load64(T3, T0, G.pagesBegin);
        load64(T4, T0, G.pagesFinish);
        op2(SLJIT_SUB, T4, 0, T4, 0, T3, 0);
        op1(SLJIT_MOV_U32, T5, 0, SLJIT_MEM1(T1), G.icPageIdx);
        op2(SLJIT_SHL, T5, 0, T5, 0, SLJIT_IMM, 3);   // 下标 × sizeof(ptr)
        jumpIf(SLJIT_GREATER_EQUAL, T5, 0, T4, 0, bLtL);
        op2(SLJIT_ADD, T3, 0, T3, 0, T5, 0);
        load64(T3, T3, 0);                            // pages[pageIdx]
        load64(T2, T1, G.icPage);
        jumpIf(SLJIT_NOT_EQUAL, T3, 0, T2, 0, bLtL);
        load64(T4, T3, G.pagePresent);                // 页内位图
        load64(T6, T1, G.icMask);
        op2(SLJIT_AND, T4, 0, T4, 0, T6, 0);
        jumpIfImm(SLJIT_EQUAL, T4, 0, 0, bLtL);
        // 模块全局命中
        load64(T5, T1, G.icSlot);                     // &page->v[off]
        pushSlot();
        topAddr(T0);
        moveValue(T0, 0, T5, 0, T1, T2);   // T1=新 tag、T2=新 payload 已在寄存器
        size_t skipInc = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, skipInc);
        load64(T2, T0, 8);
        op1(SLJIT_MOV, SLJIT_R0, 0, T2, 0);
        emitIncrefInline();
        bind(skipInc);
        jump(doneL);

        // ---- 内建名回退快路径：ic->builtinVal 非空，且当前模块页位图仍未定义该名 ----
        bind(bLtL);
        setStackDepth(entryD);   // 恢复编译期栈深到入口值（前面模块命中分支已 pushSlot）
        load64(T2, T1, offBuiltinVal);                // builtinVal.tag
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, JIT_TAG_OBJ, missL);
        op1(SLJIT_MOV, T0, 0, R_FRAME, 0);
        load64(T0, T0, G.frameModule);                // frame->module（可为 null）
        jumpIfImm(SLJIT_EQUAL, T0, 0, 0, missL);
        load64(T3, T0, G.pagesBegin);
        load64(T4, T0, G.pagesFinish);
        op2(SLJIT_SUB, T4, 0, T4, 0, T3, 0);
        op1(SLJIT_MOV_U32, T5, 0, SLJIT_MEM1(T1), G.icPageIdx);
        op2(SLJIT_SHL, T5, 0, T5, 0, SLJIT_IMM, 3);
        jumpIf(SLJIT_GREATER_EQUAL, T5, 0, T4, 0, missL);
        op2(SLJIT_ADD, T3, 0, T3, 0, T5, 0);
        load64(T3, T3, 0);                            // pages[pageIdx]
        jumpIfImm(SLJIT_EQUAL, T3, 0, 0, hitBuiltinL); // 页尚未分配 -> 该全局名肯定未定义
        load64(T4, T3, G.pagePresent);
        load64(T6, T1, G.icMask);
        op2(SLJIT_AND, T4, 0, T4, 0, T6, 0);
        jumpIfImm(SLJIT_NOT_EQUAL, T4, 0, 0, missL);  // 模块已定义同名变量 -> 回慢路径
        bind(hitBuiltinL);
        op1(SLJIT_MOV, T2, 0, SLJIT_MEM1(T1), offBuiltinVal + 8); // 再取一次（防寄存器复用歧义）
        pushSlot();
        topAddr(T0);
        storeImm(T0, 0, JIT_TAG_OBJ);
        store64(T0, 8, T2);
        op1(SLJIT_MOV, SLJIT_R0, 0, T2, 0);
        emitIncrefInline();
        jump(doneL);
    }

    // ---------------------------------------------------------------- 属性 IC
    // 内联的单态隐藏类快路径（对应 jit.cpp 的 lax_jit_*_attr_ic）。
    //
    // 命中条件（全部在机器码里判定，任一条不满足 → missL 走通用助手）：
    //   栈顶槽 tag == OBJ ∧ *(u8*)(obj+type) == Instance
    //   ∧ obj->shape == ic->shape ∧ ic->slot 在 slots 范围内
    // 命中后：LOAD 直接从 slots[slot] 取值到栈顶槽并补一次 incref；
    //         STORE 把栈顶值搬进 slots[slot]、释放旧值、sp -= 16。
    //
    // 只有 64 位目标有这条快路径：32 位下 Value 的 8 字节载荷要走浮点寄存器
    // 中转，收益抵不上复杂度，直接跳助手。
    void loadAttrIC(uint32_t nameIdx, JitAttrIC* ic, size_t missL, size_t doneL) override {
        (void)nameIdx;
        if (!c) return;
        if (!native64 || !ic) { jump(missL); return; }
        // 多线程下 refcount 需原子操作：直接走 C++ 慢路径
        {
            const GlobalLayout& G = globalLayout();
            op1(SLJIT_MOV_U8, T0, 0, SLJIT_MEM0(), G.sharedRefs);
            jumpIfImm(SLJIT_NOT_EQUAL, T0, 0, 0, missL);
        }
        const InstLayout& L = instLayout();
        topAddr(T0);                                  // &栈顶槽（obj）
        load64(T1, T0, 0);                            // tag
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, missL);
        loadObjPtr(T1, T0, 8);                        // obj
        op1(SLJIT_MOV_U8, T2, 0, SLJIT_MEM1(T1), L.type);
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, L.instanceTag, missL);
        load64(T2, T1, L.shape);                      // shape
        op1(SLJIT_MOV, T3, 0, SLJIT_IMM, (sljit_sw)(uintptr_t)ic);
        load64(T4, T3, 0);                            // ic->shape
        jumpIf(SLJIT_NOT_EQUAL, T2, 0, T4, 0, missL);
        load64(T4, T3, 8);                            // ic->slot
        load64(T5, T1, L.slotsBegin);
        load64(T6, T1, L.slotsFinish);
        op2(SLJIT_SUB, T6, 0, T6, 0, T5, 0);          // 字节长度
        op2(SLJIT_SHL, T4, 0, T4, 0, SLJIT_IMM, 4);   // slot * 16
        jumpIf(SLJIT_GREATER_EQUAL, T4, 0, T6, 0, missL);
        op2(SLJIT_ADD, T5, 0, T5, 0, T4, 0);          // &slots[slot]
        // 记下旧值（栈顶对象自身）：稍后释放
        load64(T2, T0, 0);                            // 旧 tag
        load64(T3, T0, 8);                            // 旧载荷
        // 新值先拷到栈顶槽（暂未 incref）
        moveValue(T0, 0, T5, 0, T4, T1);
        // 顺序关键：先补新值引用，再释放旧对象。
        // 槽值可能只被旧对象唯一持有（如 f().field 这种临时实例链式访问）：
        // 先释放旧对象会连同槽值一起析构，之后再加引用就是 use-after-free。
        load64(T4, T0, 0);                            // 新 tag
        size_t skipInc = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T4, 0, JIT_TAG_OBJ, skipInc);
        load64(T1, T0, 8);                            // 新载荷
        op1(SLJIT_MOV, SLJIT_R0, 0, T1, 0);
        emitIncrefInline();
        bind(skipInc);
        size_t skipRel = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, JIT_TAG_OBJ, skipRel);
        op1(SLJIT_MOV, SLJIT_R0, 0, T3, 0);
        emitReleaseInline();
        bind(skipRel);
        jump(doneL);
    }

    // ---------------------------------------------------------------- 方法 IC
    // 内联的单态方法查找快路径（对应 jit.cpp 的 lax_jit_load_method_ic）。
    //
    // LOAD_METHOD 的栈效果是 [.., recv] → [.., func, self]（sp += 16）。
    // 内建容器（list/dict/set/str/tuple/bytearray/range）的方法表在进程内不可变，
    // 方法 stub 由全局 stub 表长期持有且同类型唯一，因此可按「接收者 ObjType」
    // 缓存 stub：
    //
    // 命中条件（全部在机器码里判定，任一不满足 → missL 走慢路径）：
    //   !g_sharedRefs（多线程下 refcount/IC 字段无锁读写不安全）
    //   ∧ 栈顶 tag == OBJ
    //   ∧ ic->func != nullptr ∧ ic->type == *(u8*)(obj + Obj::type)
    //     （未回填时 ic->type 是 0xFFFFFFFF，不等于任何 ObjType，天然不命中）
    // 命中后：旧槽改写成 (stub, TAG_OBJ) 并补一次 incref；新槽继承接收者的
    // 所有权作为 self（引用计数不变）；sp += 16。
    void loadMethodIC(uint32_t nameIdx, JitMethodIC* ic, size_t missL, size_t doneL) override {
        (void)nameIdx;
        if (!c) return;
        if (!native64 || !ic) { jump(missL); return; }
        const int entryD = spSlots;   // 入口栈深：容器方法命中分支 pushSlot 会改动 spSlots
        const GlobalLayout& G = globalLayout();
        const InstLayout& L = instLayout();
        // 实例原生属性缓存的字段偏移（按地址差计算，布局改动自动跟随）
        JitMethodIC probe;
        const sljit_sw offInstFunc = (sljit_sw)((const char*)&probe.instFunc - (const char*)&probe);
        const sljit_sw offInstShape = (sljit_sw)((const char*)&probe.instShape - (const char*)&probe);
        const sljit_sw offInstSlot = (sljit_sw)((const char*)&probe.instSlot - (const char*)&probe);
        const sljit_sw icAddr = (sljit_sw)(uintptr_t)ic;

        size_t instL = newLabel();
        op1(SLJIT_MOV_U8, T0, 0, SLJIT_MEM0(), G.sharedRefs);
        jumpIfImm(SLJIT_NOT_EQUAL, T0, 0, 0, missL);
        topAddr(T0);                                  // 接收者槽
        load64(T1, T0, 0);
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, instL);
        loadObjPtr(T1, T0, 8);                        // recv
        op1(SLJIT_MOV, T2, 0, SLJIT_IMM, icAddr);
        load64(T3, T2, G.micFunc);                    // ic->func（内建 stub 缓存）
        jumpIfImm(SLJIT_EQUAL, T3, 0, 0, instL);      // 未回填 -> 试实例缓存
        op1(SLJIT_MOV_U32, T4, 0, SLJIT_MEM1(T2), G.micType);
        op1(SLJIT_MOV_U8, T5, 0, SLJIT_MEM1(T1), L.type);
        jumpIf(SLJIT_NOT_EQUAL, T4, 0, T5, 0, instL);
        // 内建容器方法命中：[recv] → [func, self=recv]
        pushSlot();
        topAddr(T5);
        storeImm(T5, 0, JIT_TAG_OBJ);
        store64(T5, 8, T1);
        op2(SLJIT_SUB, T0, 0, T5, 0, SLJIT_IMM, 16);
        storeImm(T0, 0, JIT_TAG_OBJ);
        store64(T0, 8, T3);
        op1(SLJIT_MOV, SLJIT_R0, 0, T3, 0);
        emitIncrefInline();
        jump(doneL);

        // ---- 实例原生属性方法缓存（self 为 None 的原生闭包，如 ctx.emit）----
        // 命中条件：实例类型、shape 与缓存一致、slot 下标在界内、槽内对象指针 == ic->instFunc。
        // 结果 [func, None]：旧 recv 槽里的那份引用先 release 掉（常见路径内联减计数，
        // 不触发 icall），再把槽改写为 func（incref 一份）与新槽 None。
        bind(instL);
        setStackDepth(entryD);   // 恢复入口栈深，确保 topAddr 指向 recv 槽而非兄弟分支的新栈顶
        topAddr(T0);
        load64(T1, T0, 0);
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, missL);
        loadObjPtr(T1, T0, 8);                        // recv Obj*
        op1(SLJIT_MOV_U8, T2, 0, SLJIT_MEM1(T1), L.type);
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, L.instanceTag, missL);
        op1(SLJIT_MOV, T4, 0, SLJIT_IMM, icAddr);     // T4 = ic
        load64(T3, T4, offInstFunc);                  // T3 = ic->instFunc
        jumpIfImm(SLJIT_EQUAL, T3, 0, 0, missL);
        load64(T5, T1, L.shape);
        load64(T6, T4, offInstShape);
        jumpIf(SLJIT_NOT_EQUAL, T5, 0, T6, 0, missL);
        op1(SLJIT_MOV_U32, T5, 0, SLJIT_MEM1(T4), offInstSlot);   // slot（只缓存 >=0）
        op2(SLJIT_SHL, T5, 0, T5, 0, SLJIT_IMM, 4);               // 字节偏移 slot*16
        load64(T6, T1, L.slotsBegin);
        load64(T2, T1, L.slotsFinish);
        op2(SLJIT_SUB, T2, 0, T2, 0, T6, 0);                           // slots 字节长度
        jumpIf(SLJIT_GREATER_EQUAL, T5, 0, T2, 0, missL);            // 越界 -> miss
        op2(SLJIT_ADD, T6, 0, T6, 0, T5, 0);                           // &slots[slot]
        load64(T5, T6, 0);
        jumpIfImm(SLJIT_NOT_EQUAL, T5, 0, JIT_TAG_OBJ, missL);
        load64(T5, T6, 8);
        jumpIf(SLJIT_NOT_EQUAL, T5, 0, T3, 0, missL);                // 槽值对象 != 缓存方法 -> miss
        // HIT：T1 = recv Obj*（全程未改）
        op1(SLJIT_MOV, SLJIT_R0, 0, T1, 0);
        emitReleaseInline();   // 消耗栈上原 recv 的一份引用（内联减计数，极少进 icall）
        // icall 可能破坏 scratch：全部按 R_STACK/R_SP/ic 立即数重取
        topAddr(T0);
        storeImm(T0, 0, JIT_TAG_OBJ);
        op1(SLJIT_MOV, T2, 0, SLJIT_IMM, icAddr);
        load64(T3, T2, offInstFunc);
        store64(T0, 8, T3);                              // slot0 = func
        storeImm(T0, 16, JIT_TAG_NONE);
        storeImm(T0, 24, 0);                             // slot1 = None
        pushSlot();                                      // sp += 16
        op1(SLJIT_MOV, SLJIT_R0, 0, T3, 0);
        emitIncrefInline();                              // func 持有一份新引用
        jump(doneL);
    }

    void storeAttrIC(uint32_t nameIdx, JitAttrIC* ic, size_t missL, size_t doneL) override {
        (void)nameIdx;
        if (!c) return;
        if (!native64 || !ic) { jump(missL); return; }
        const InstLayout& L = instLayout();
        bAddr(T0);                                    // &value（栈顶）
        aAddr(T1);                                    // &obj
        load64(T2, T1, 0);
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, JIT_TAG_OBJ, missL);
        loadObjPtr(T2, T1, 8);                        // obj
        op1(SLJIT_MOV_U8, T3, 0, SLJIT_MEM1(T2), L.type);
        jumpIfImm(SLJIT_NOT_EQUAL, T3, 0, L.instanceTag, missL);
        load64(T3, T2, L.shape);
        op1(SLJIT_MOV, T4, 0, SLJIT_IMM, (sljit_sw)(uintptr_t)ic);
        load64(T5, T4, 0);
        jumpIf(SLJIT_NOT_EQUAL, T3, 0, T5, 0, missL);
        load64(T5, T4, 8);                            // ic->slot
        load64(T6, T2, L.slotsBegin);
        load64(T3, T2, L.slotsFinish);
        op2(SLJIT_SUB, T3, 0, T3, 0, T6, 0);
        op2(SLJIT_SHL, T5, 0, T5, 0, SLJIT_IMM, 4);
        jumpIf(SLJIT_GREATER_EQUAL, T5, 0, T3, 0, missL);
        op2(SLJIT_ADD, T6, 0, T6, 0, T5, 0);          // &slots[slot]
        // 需要释放两个引用，一次性合并成一次调用（icall 会破坏全部 scratch，
        // 分两次调用就得在两次之间重算寄存器）：
        //   ① 被覆盖的旧字段值（若为对象）
        //   ② 被本指令消耗的 obj 操作数（a 槽）—— 必须在这里清掉并 decref。
        //      栈槽的约定是「sp 以上的槽为空」：push 时直接用赋值覆盖，
        //      若 a 槽留着旧对象，覆盖的那一刻就把这个引用漏掉了
        //      （LSan 会报 InstanceObj 泄漏，每次属性写入 1 个引用）。
        load64(T3, T6, 0);                            // 旧字段 tag
        load64(T4, T6, 8);                            // 旧字段载荷
        moveValue(T6, 0, T0, 0, T5, T2);              // 栈顶值 → 字段槽
        clearSlot(T0);                                // 所有权已交出，槽清空
        loadObjPtr(T5, T1, 8);                        // obj（aAddr 在 T1）
        clearSlot(T1);
        // STORE_ATTR 消耗 obj 与 value 两个槽（与 insnStackEffect 的 -2 一致）
        popSlot();
        popSlot();
        op1(SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 0);
        size_t noOld = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T3, 0, JIT_TAG_OBJ, noOld);
        op1(SLJIT_MOV, SLJIT_R0, 0, T4, 0);
        bind(noOld);
        op1(SLJIT_MOV, SLJIT_R1, 0, T5, 0);
        callC((const void*)&lax_jit_release2, SLJIT_ARGS2(W, W, W));
        jump(doneL);
    }

    // 通用辅助指令：lax_jit_op(vm, frame, sp, (operand<<8)|op)
    void auxOp(uint32_t op, uint64_t operand, uint32_t ipOff, size_t helperL) override {
        if (!c) return;
        ensureSpReg();
        storeImm(R_FRAME, (sljit_sw)g_ipOff, (sljit_sw)ipOff);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
        op1(SLJIT_MOV, SLJIT_R2, 0, R_SP, 0);
        op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM,
            (sljit_sw)(int64_t)(((uint64_t)operand << 8) | (uint64_t)(op & 0xFF)));
        callC((const void*)&lax_jit_op, SLJIT_ARGS4(W, W, W, W, W));
        jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, helperL);
        op1(SLJIT_MOV, R_SP, 0, SLJIT_R0, 0);
        spSlots = -1; spDirty = false;
    }

    // 直连助手：fn 是 (VM*, Frame*, sp, operand) → newsp 的 C 函数
    void auxCall(void* fn, uint64_t operand, uint32_t ipOff, size_t helperL) override {
        if (!c) return;
        ensureSpReg();
        storeImm(R_FRAME, (sljit_sw)g_ipOff, (sljit_sw)ipOff);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
        op1(SLJIT_MOV, SLJIT_R2, 0, R_SP, 0);
        op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM, (sljit_sw)(int64_t)operand);
        callC(fn, SLJIT_ARGS4(W, W, W, W, W));
        jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, helperL);
        op1(SLJIT_MOV, R_SP, 0, SLJIT_R0, 0);
        spSlots = -1; spDirty = false;
    }

    // 异常处理助手调用 + 按返回候选下标跳 handler 标签（始终以无条件跳转收尾）
    void excHelperJump(void* fn, void* desc, int curD,
                       const std::vector<size_t>& targetLabels,
                       size_t failLabel, uint32_t ipOff) override {
        if (!c) return;
        if (ipOff) setIp(ipOff);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
        op1(SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, (sljit_sw)(uintptr_t)desc);
        op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM, (sljit_sw)curD);
        callC(fn, SLJIT_ARGS4(W, W, W, W, W));
        if (targetLabels.size() == 1) {
            jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, failLabel);
            jump(targetLabels[0]);
            return;
        }
        for (size_t k = 0; k < targetLabels.size(); k++)
            jumpIfImm(SLJIT_EQUAL, SLJIT_R0, 0, (sljit_sw)k, targetLabels[k]);
        jump(failLabel);
    }

    // LOAD_DEREF i：extDerefs[i] 为 CellObj 时直接内联读 cell->v 压栈；否则回退直连助手。
    bool loadDerefFast(uint16_t idx, uint32_t ipOff, size_t errL) override {
        if (!c || !native64 || spSlots < 0) return false;
        const DerefLayout& D = derefLayout();
        const int curD = spSlots;
        const sljit_sw slotOff = (sljit_sw)curD * 16;
        size_t slowL = newLabel(), doneL = newLabel();

        load64(T0, R_FRAME, D.frameExtDerefs);             // T0 = extDerefs
        load64(T1, T0, (sljit_sw)idx * 16);                // c.tag
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, slowL);
        loadObjPtr(T2, T0, (sljit_sw)idx * 16 + 8);        // T2 = CellObj*
        op1(SLJIT_MOV_U8, T3, 0, SLJIT_MEM1(T2), D.objType);
        jumpIfImm(SLJIT_NOT_EQUAL, T3, 0, (sljit_sw)(uint8_t)ObjType::Cell, slowL);
        op2(SLJIT_ADD, T0, 0, T2, 0, SLJIT_IMM, D.cellV);   // T0 = &cell->v
        moveValue(R_STACK, slotOff, T0, 0, T1, T3);        // stack[curD] = cell->v（T1=tag, T3=payload）
        size_t skipInc = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, skipInc);
        op1(SLJIT_MOV, SLJIT_R0, 0, T3, 0);
        emitIncrefInline();
        bind(skipInc);
        setStackDepth(curD + 1);
        jump(doneL);

        bind(slowL);
        setStackDepth(curD);
        auxCall((void*)&lax_jit_load_deref, idx, ipOff, errL);
        bind(doneL);
        setStackDepth(curD + 1);
        return true;
    }

    // STORE_DEREF i：栈顶槽所有权直接搬进 cell->v（零 incref），释放旧 cell->v；槽清空。
    bool storeDerefFast(uint16_t idx, uint32_t ipOff, size_t errL) override {
        if (!c || !native64 || spSlots < 1) return false;
        const DerefLayout& D = derefLayout();
        const int curD = spSlots;
        size_t slowL = newLabel(), doneL = newLabel(), noDec = newLabel();

        load64(T0, R_FRAME, D.frameExtDerefs);
        load64(T1, T0, (sljit_sw)idx * 16);
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, slowL);
        loadObjPtr(T2, T0, (sljit_sw)idx * 16 + 8);
        op1(SLJIT_MOV_U8, T3, 0, SLJIT_MEM1(T2), D.objType);
        jumpIfImm(SLJIT_NOT_EQUAL, T3, 0, (sljit_sw)(uint8_t)ObjType::Cell, slowL);

        op2(SLJIT_ADD, T4, 0, T2, 0, SLJIT_IMM, D.cellV);   // T4 = &cell->v
        load64(T5, T4, 0);                                 // 旧 cell->v tag
        load64(T6, T4, 8);                                 // 旧 cell->v payload
        op2(SLJIT_ADD, T3, 0, R_STACK, 0, SLJIT_IMM, (sljit_sw)(curD - 1) * 16);   // T3 = 栈顶槽地址
        moveValue(T4, 0, T3, 0, T1, T2);                   // cell->v = 栈顶值（移交所有权，不 incref）
        clearSlot(T3);                                     // 栈槽 tag=NONE，避免重复释放
        jumpIfImm(SLJIT_NOT_EQUAL, T5, 0, JIT_TAG_OBJ, noDec);
        op1(SLJIT_MOV, SLJIT_R0, 0, T6, 0);                // 释放旧 cell->v 对象引用
        emitReleaseInline();
        bind(noDec);
        setStackDepth(curD - 1);
        jump(doneL);

        bind(slowL);
        setStackDepth(curD);
        auxCall((void*)&lax_jit_store_deref, idx, ipOff, errL);
        bind(doneL);
        setStackDepth(curD - 1);
        return true;
    }

    // for 循环：返回值 = (newsp << 1) | hasMore，-1 出错
    void forIter(uint32_t ipOff, size_t exitL, size_t helperL) override {
        if (!c) return;
        ensureSpReg();
        storeImm(R_FRAME, (sljit_sw)g_ipOff, (sljit_sw)ipOff);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
        op1(SLJIT_MOV, SLJIT_R2, 0, R_SP, 0);
        callC((const void*)&lax_jit_for_iter, SLJIT_ARGS3(W, W, W, W));
        jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, helperL);
        op2(SLJIT_AND, SLJIT_R1, 0, SLJIT_R0, 0, SLJIT_IMM, 1);
        op2(SLJIT_LSHR, R_SP, 0, SLJIT_R0, 0, SLJIT_IMM, 1);
        spSlots = -1; spDirty = false;
        jumpIfImm(SLJIT_EQUAL, SLJIT_R1, 0, 0, exitL);
    }

    // `and`/`or`：真值判断，命中时保留栈顶，否则丢弃栈顶
    void truthyPeekBranch(bool ifTrue, size_t target) override {
        if (!c) return;
        // 槽地址必须放进 R1 之后再把 vm 装进 R0：T0 就是 R0，
        // 先写 R0=vm 会把刚算出来的槽地址冲掉（lax_jit_truthy 会拿到 vm 当 Value*）。
        topAddr(T1);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        callC((const void*)&lax_jit_truthy, SLJIT_ARGS2(W, W, W));
        jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, curErrL);   // -1 → 错误出口
        jumpIfImm(ifTrue ? SLJIT_NOT_EQUAL : SLJIT_EQUAL, SLJIT_R0, 0, 0, target);
        // 未命中：丢弃栈顶（释放引用并清空槽）
        topAddr(T0);
        op1(SLJIT_MOV, SLJIT_R0, 0, T0, 0);
        callC((const void*)&lax_jit_drop, SLJIT_ARGS1(W, W));
        popSlot();
    }

    // 记录当前 IR 偏移（供出错时的行号回溯使用）
    void setIp(uint32_t off) override {
        if (!c) return;
        storeImm(R_FRAME, (sljit_sw)g_ipOff, (sljit_sw)off);
    }

    // 函数调用：lax_jit_call(vm, frame, sp, (ipOff<<8)|op)
    // 助手可能触发 GC / 重分配，但按约定不会改变 frame->stack 的容量，
    // 因此 R_STACK 仍然有效；只需用返回值刷新 R_SP。
    //
    // 64 位目标上，调用点先做一次内建特化检查：被调槽为 OBJ 且其
    // `Obj::jitIntrinsic` 非 0 时走 lax_jit_intrinsic（专用快路径），
    // 否则仍走通用 lax_jit_call。检查只读不写，不命中原样保留栈。
    void callInsn(int op, uint32_t ipOff, uint32_t npos, uint32_t nkw,
                  size_t helperL) override {
        if (!c) return;
        size_t doneL = newLabel();
        bool specialize = native64 && nkw == 0 && (op == OP_CALL || op == OP_CALL_METHOD);
        if (specialize && op == OP_CALL && spSlots >= 0) {
            const GlobalLayout& G = globalLayout();
            const sljit_sw curD = spSlots;
            const sljit_sw funcIdx = curD - (sljit_sw)npos - 1;
            size_t nonObjL = newLabel(), intrinsicL = newLabel();
            // 被调槽地址 = R_STACK + funcIdx*16（无需 ensureSpReg 物化 R_SP）
            op2(SLJIT_ADD, T0, 0, R_STACK, 0, SLJIT_IMM, funcIdx * 16);
            load64(T1, T0, 0);
            jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, nonObjL);
            loadObjPtr(T1, T0, 8);
            op1(SLJIT_MOV_U8, T2, 0, SLJIT_MEM1(T1), G.objIntrinsic);
            jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, 0, intrinsicL);
            // 热路径：直接传 argv（R_STACK + (funcIdx+1)*16）、funcIdx、npos，返回 0 表示结果已写回被调槽
            op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
            op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
            op2(SLJIT_ADD, SLJIT_R2, 0, R_STACK, 0, SLJIT_IMM, (funcIdx + 1) * 16);
            op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM, (funcIdx << 16) | (sljit_sw)npos);
            callC((const void*)&lax_jit_call_args, SLJIT_ARGS4(W, W, W, W, W));
            jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R0, 0, 0, helperL);
            // 静态栈深已精确已知，无需更新 R_SP（下次调用 C 助手前由 ensureSpReg 按 spSlots 生成）
            jump(doneL);
            // 非 OBJ 调用物：通用入口
            bind(nonObjL);
            ensureSpReg();
            op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
            op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
            op1(SLJIT_MOV, SLJIT_R2, 0, R_SP, 0);
            op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM, (sljit_sw)npos);
            callC((const void*)&lax_jit_call_pos, SLJIT_ARGS4(W, W, W, W, W));
            jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, helperL);
            jump(doneL);
            bind(intrinsicL);
            // lax_jit_call_intr 直接把结果写回被调槽并返回 0/-1（内部处理 str 快路径与回退），
            // 因此同样不需要物化 R_SP；失败（返回非 0）跳指令错误目标 curErrL。
            op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
            op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
            op2(SLJIT_ADD, SLJIT_R2, 0, R_STACK, 0, SLJIT_IMM, (funcIdx + 1) * 16);
            op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM,
                (sljit_sw)(((uint64_t)ipOff << 32) | ((uint64_t)(sljit_sw)funcIdx << 16) | (uint64_t)npos));
            callC((const void*)&lax_jit_call_intr, SLJIT_ARGS4(W, W, W, W, W));
            jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R0, 0, 0, curErrL);
            jump(doneL);
            bind(doneL);
            setStackDepth(curD - npos);   // OP_CALL npos 净栈效应：-(npos+1)+1 = -npos
            return;
        }
        if (specialize) {
            const GlobalLayout& G = globalLayout();
            const sljit_sw extra = (op == OP_CALL_METHOD) ? 2 : 1;
            const sljit_sw offBytes = (sljit_sw)(npos + nkw + extra) * 16;
            size_t genericL = newLabel();
            // callee 槽地址 = stackBase + sp - need*16
            if (spSlots >= 0) {
                op2(SLJIT_ADD, T0, 0, R_STACK, 0, SLJIT_IMM,
                    (sljit_sw)((size_t)spSlots * 16) - offBytes);
            } else {
                ensureSpReg();
                op2(SLJIT_ADD, T0, 0, R_STACK, 0, R_SP, 0);
                op2(SLJIT_SUB, T0, 0, T0, 0, SLJIT_IMM, offBytes);
            }
            load64(T1, T0, 0);
            jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, genericL);
            loadObjPtr(T1, T0, 8);
            op1(SLJIT_MOV_U8, T2, 0, SLJIT_MEM1(T1), G.objIntrinsic);
            jumpIfImm(SLJIT_EQUAL, T2, 0, 0, genericL);
            ensureSpReg();
            op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
            op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
            op1(SLJIT_MOV, SLJIT_R2, 0, R_SP, 0);
            op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM,
                (sljit_sw)(((int64_t)ipOff << 8) | (int64_t)(op & 0xFF)));
            callC((const void*)&lax_jit_intrinsic, SLJIT_ARGS4(W, W, W, W, W));
            jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, helperL);
            op1(SLJIT_MOV, R_SP, 0, SLJIT_R0, 0);
            jump(doneL);
            bind(genericL);
        }
        ensureSpReg();
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, R_FRAME, 0);
        op1(SLJIT_MOV, SLJIT_R2, 0, R_SP, 0);
        if (native64 && nkw == 0 && (op == OP_CALL || op == OP_CALL_METHOD)) {
            op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM, (sljit_sw)npos);
            callC((const void*)(op == OP_CALL ? (const void*)&lax_jit_call_pos
                                              : (const void*)&lax_jit_call_method),
                  SLJIT_ARGS4(W, W, W, W, W));
        } else {
        op1(SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM,
            (sljit_sw)(((int64_t)ipOff << 8) | (int64_t)(op & 0xFF)));
        callC((const void*)&lax_jit_call, SLJIT_ARGS4(W, W, W, W, W));
        }
        jumpIfImm(SLJIT_SIG_LESS, SLJIT_R0, 0, 0, helperL);   // -1 → 错误出口
        op1(SLJIT_MOV, R_SP, 0, SLJIT_R0, 0);
        if (specialize) bind(doneL);
        spSlots = -1; spDirty = false;
    }

    // ---------------------------------------------------------------- 栈帧
    void prologue(int) override {
        if (!c) { ok = false; return; }
        // 入口参数：S0=vm, S1=frame, S2=ret
        // 64 位：scratch R0..R6 + FR0..FR2，saved S0..S5（7+6=13 ≤ 13）
        // 32 位：scratch R0..R5 + FR0..FR2，saved S0..S5（6+6=12 ≤ 12）
        sljit_emit_enter(c, 0, SLJIT_ARGS3(W, W, W, W),
                         SCRATCHES | SLJIT_ENTER_FLOAT(3), SAVEDS, 0);
        if (!NATIVE64) {
            // 32 位重映射：入口 S0=vm, S1=frame, S2=ret →
            //   R_FRAME=S0=frame, R_VM=S3, R_RET=S4, R_STACK=S1, R_LOC=S2, R_SP=S5
            // 用 scratch 暂存，避免覆盖尚未搬走的入口参数。
            op1(SLJIT_MOV, T0, 0, SLJIT_S0, 0);   // vm
            op1(SLJIT_MOV, T1, 0, SLJIT_S1, 0);   // frame
            op1(SLJIT_MOV, R_VM, 0, T0, 0);       // S3 = vm
            op1(SLJIT_MOV, R_FRAME, 0, T1, 0);    // S0 = frame
            op1(SLJIT_MOV, T0, 0, SLJIT_S2, 0);   // ret
            op1(SLJIT_MOV, R_RET, 0, T0, 0);      // S4 = ret
        }
        // R_STACK = frame->stack.data()
        op1(SLJIT_MOV, R_STACK, 0, SLJIT_MEM1(R_FRAME), (sljit_sw)(g_stackOff + g_dataOff));
        // R_LOC = frame->locals.data()
        op1(SLJIT_MOV, R_LOC, 0, SLJIT_MEM1(R_FRAME), (sljit_sw)(g_localsOff + g_dataOff));
        // sp = 0
        op1(SLJIT_MOV, R_SP, 0, SLJIT_IMM, 0);
        spSlots = 0;
        spDirty = false;
    }

    void ret() override {
        if (!c) return;
        topAddr(T0);
        if (native64) {
            load64(T1, T0, 0);      // tag
            load64(T2, T0, 8);      // payload
            store64(R_RET, 0, T1);
            store64(R_RET, 8, T2);
        } else {
            // 32 位：R_RET(S4) 是虚拟寄存器，不能作 base；ret 指针转到 T2(R2)。
            // x86-32 下只有 R0/R1/R2 与 S0/S1/S2 可作内存基址，其余是虚拟寄存器。
            // payload 低 4 字节暂存 T4(R4，仅作数据寄存器)。
            load64(T1, T0, 0);                    // tag
            load64(T4, T0, 8);                    // payload 低 32 位
            load64(T3, T0, 12);                   // payload 高 32 位
            op1(SLJIT_MOV, T2, 0, R_RET, 0);      // T2(R2) = ret 指针，作 base
            store64(T2, 0, T1);
            store64(T2, 8, T4);
            store64(T2, 12, T3);
        }
        clearSlot(T0);          // 所有权转移给 *ret → 源槽必须清空
        op1(SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 0);
        sljit_emit_return(c, SLJIT_MOV, SLJIT_R0, 0);
    }

    void errorExit() override {
        if (!c) return;
        op1(SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 1);
        sljit_emit_return(c, SLJIT_MOV, SLJIT_R0, 0);
    }

    // ---------------------------------------------------------------- 常量
    void pushConstInt(int64_t v) override {
        if (!c) return;
        pushSlot();
        topAddr(T0);
        storeImm(T0, 0, JIT_TAG_INT);
        if (native64) {
            storeImm64(T0, 8, (uint64_t)v);
        } else {
            // 32 位：用 fset64 构造 64 位位模式（不改变位），再整块写入 payload
            double bits;
            uint64_t u = (uint64_t)v;
            memcpy(&bits, &u, 8);
            sljit_emit_fset64(c, F_TMP, bits);
            storePayload(T0, 8);
        }
    }
    void pushConstFloat(double d) override {
        if (!c) return;
        pushSlot();
        topAddr(T0);
        storeImm(T0, 0, JIT_TAG_FLOAT);
        sljit_emit_fset64(c, F0, d);
        storeF64To(F0, T0);
    }
    void pushConstNone() override {
        if (!c) return;
        pushSlot();
        topAddr(T0);
        storeImm(T0, 0, JIT_TAG_NONE);
        storeImm(T0, 8, 0);
    }
    void pushConstBool(bool v) override {
        if (!c) return;
        pushSlot();
        topAddr(T0);
        // 必须用 TAG_BOOL：解释器的 equalValue 在 tag 不同时直接判不等，
        // 若这里写 TAG_INT，`True == 1` 在 JIT 下会变成 true。
        storeImm(T0, 0, JIT_TAG_BOOL);
        storeImm(T0, 8, v ? 1 : 0);
    }

    // ---------------------------------------------------------------- 局部变量
    // Obj* 指针搬运：32 位下指针恰为 4 字节，可用整数寄存器；tag 同理。
    void loadObjPtr(sljit_s32 dst, sljit_s32 addrReg, sljit_sw off) { load64(dst, addrReg, off); }
    // 搬运整个 16 字节 Value：tag(8) + payload(8)。
    // 64 位：整数寄存器直接搬。32 位：用两个 32 位寄存器搬 payload（低/高各 4 字节），
    // tag 高 4 字节显式清零。srcReg/dstReg 均在可 base 的 saved 寄存器内。
    // objTmp 返回 payload 低 32 位（32 位下的 Obj* 指针 / 64 位下的完整 int64）。
    void moveValue(sljit_s32 dstReg, sljit_sw dstOff, sljit_s32 srcReg, sljit_sw srcOff,
                   sljit_s32 tagTmp, sljit_s32 objTmp) {
        if (native64) {
            load64(tagTmp, srcReg, srcOff);
            store64(dstReg, dstOff, tagTmp);
            load64(objTmp, srcReg, srcOff + 8);
            store64(dstReg, dstOff + 8, objTmp);
            return;
        }
        // 32 位：tag 低 4 字节 + 高 4 字节清零
        load64(tagTmp, srcReg, srcOff);
        store64(dstReg, dstOff, tagTmp);
        storeImm(dstReg, dstOff + 4, 0);
        // payload：用 T4/T5 搬低/高 4 字节（srcReg/dstReg 作 base）
        load64(T4, srcReg, srcOff + 8);
        load64(T5, srcReg, srcOff + 12);
        store64(dstReg, dstOff + 8, T4);
        store64(dstReg, dstOff + 12, T5);
        loadObjPtr(objTmp, srcReg, srcOff + 8);   // Obj*（低 32 位）
    }

    void pushLocal(int idx) override {
        if (!c) return;
        pushSlot();
        topAddr(T0);
        moveValue(T0, 0, R_LOC, (sljit_sw)(idx * 16), T1, T2);   // T1=tag、T2=Obj* 已就绪
        size_t skip = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, skip);
        op1(SLJIT_MOV, SLJIT_R0, 0, T2, 0);   // Obj*（32 位下低 32 位即指针；64 位下完整）
        emitIncrefInline();
        bind(skip);
    }

    void storeLocal(int idx) override {
        if (!c) return;
        load64(T1, R_LOC, (sljit_sw)(idx * 16));          // 旧 tag
        size_t skip = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, skip);
        loadObjPtr(T2, R_LOC, (sljit_sw)(idx * 16 + 8));  // 旧对象指针
        op1(SLJIT_MOV, SLJIT_R0, 0, T2, 0);
        emitReleaseInline();
        bind(skip);
        // 栈顶 → locals[idx]（所有权转移）
        topAddr(T0);
        moveValue(R_LOC, (sljit_sw)(idx * 16), T0, 0, T1, T2);
        clearSlot(T0);
        popSlot();
    }

    // ---------------------------------------------------------------- 栈操作
    void pop() override {
        if (!c) return;
        topAddr(T0);
        load64(T1, T0, 0);
        size_t skip = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_OBJ, skip);
        load64(T2, T0, 8);
        op1(SLJIT_MOV, SLJIT_R0, 0, T2, 0);
        emitReleaseInline();
        bind(skip);
        // icall 破坏了全部 scratch（T0 = R0 也在其中），必须重算槽地址，
        // 否则下面的 clearSlot 会往野指针写。
        topAddr(T0);
        clearSlot(T0);
        popSlot();
    }

    void dup() override {
        if (!c) return;
        pushSlot();
        topAddr(T0);                                     // 新槽
        op2(SLJIT_SUB, T1, 0, T0, 0, SLJIT_IMM, 16);     // 旧顶槽
        moveValue(T0, 0, T1, 0, T2, T3);                 // 复制 tag+payload
        load64(T2, T1, 0);                               // tag
        size_t skip = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, JIT_TAG_OBJ, skip);
        op1(SLJIT_MOV, SLJIT_R0, 0, T3, 0);              // Obj*
        emitIncrefInline();
        bind(skip);
    }

    // ---------------------------------------------------------------- 真值
    // dst = (v != 0) ? 1 : 0
    void setNeZero(sljit_s32 dst, sljit_s32 v) {
        size_t lTrue = newLabel(), lEnd = newLabel();
        jumpIfImm(SLJIT_NOT_EQUAL, v, 0, 0, lTrue);
        op1(SLJIT_MOV, dst, 0, SLJIT_IMM, 0);   // v == 0
        jump(lEnd);
        bind(lTrue);
        op1(SLJIT_MOV, dst, 0, SLJIT_IMM, 1);   // v != 0
        bind(lEnd);
    }

    // 计算栈顶真值 → dst（0/1）。
    // 副作用：若是对象则释放引用，并清空该栈槽（所有权已消费）。
    // 注意：dst 不得使用 T0/T1/T2（内部临时）
    void boolTop(sljit_s32 dst) {
        if (!c) return;
        topAddr(T0);
        if (!native64) {
            // 32 位：真值判断涉及 int64/double 的完整 64 位语义（如 2^40 为真、
            // NaN 为假），GPR 无法承载 → 整体交给 C 助手（正常 C++ 编译，语义正确）。
            // 先取 &槽 到 R1（R1 != T0=R0），再写 R0=vm
            op1(SLJIT_MOV, SLJIT_R1, 0, T0, 0);
            op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
            callC((const void*)&lax_jit_truthy_pop, SLJIT_ARGS2(W, W, W));
            op1(SLJIT_MOV, dst, 0, SLJIT_R0, 0);
            // 助手返回 -1 表示出错（如 __bool__ 内 raise）：必须走错误出口，
            // 否则会被当成「真」继续执行，错误信息被吞掉。
            jumpIfImm(SLJIT_SIG_LESS, dst, 0, 0, curErrL);
            return;
        }
        load64(T1, T0, 0);
        size_t lBool = newLabel(), lInt = newLabel(), lNone = newLabel(), lDone = newLabel();
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_BOOL, lBool);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_INT, lInt);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_NONE, lNone);
        // FLOAT / OBJ → 交给 C 助手（同时释放对象并清空槽）
        // 注意顺序：R1 必须先取 &槽，再写 R0（T0 == R0，写 R0 会冲掉槽地址）
        op1(SLJIT_MOV, SLJIT_R1, 0, T0, 0);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        callC((const void*)&lax_jit_truthy_pop, SLJIT_ARGS2(W, W, W));
        op1(SLJIT_MOV, dst, 0, SLJIT_R0, 0);
        jumpIfImm(SLJIT_SIG_LESS, dst, 0, 0, curErrL);   // -1 → 错误出口
        jump(lDone);

        bind(lBool);
        load64(T2, T0, 8);
        setNeZero(dst, T2);
        clearSlot(T0);
        jump(lDone);

        bind(lInt);
        load64(T2, T0, 8);
        setNeZero(dst, T2);
        clearSlot(T0);
        jump(lDone);

        bind(lNone);
        op1(SLJIT_MOV, dst, 0, SLJIT_IMM, 0);
        clearSlot(T0);
        jump(lDone);

        bind(lDone);
    }

    void truthyBranch(bool ifTrue, size_t target) override {
        if (!c) return;
        boolTop(T4);                 // 弹出并取真值
        popSlot();
        if (ifTrue) jumpIfImm(SLJIT_NOT_EQUAL, T4, 0, 0, target);
        else        jumpIfImm(SLJIT_EQUAL, T4, 0, 0, target);
    }

    // ---------------------------------------------------------------- 一元运算
    void unaryNegDispatch(size_t intL, size_t floatL, size_t helperL) override {
        if (!c) return;
        topAddr(T0);
        load64(T1, T0, 0);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_INT, intL);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_FLOAT, floatL);
        jump(helperL);
    }
    void unaryNegIntOp() override {
        if (!c) return;
        topAddr(T0);
        load64(T2, T0, 8);
        op2(SLJIT_SUB, T2, 0, SLJIT_IMM, 0, T2, 0);
        store64(T0, 8, T2);
    }
    void unaryNegFloatOp() override {
        if (!c) return;
        topAddr(T0);
        loadF64From(F0, T0);
        sljit_emit_fop1(c, SLJIT_NEG_F64, F0, 0, F0, 0);
        storeF64To(F0, T0);
    }
    void unaryNegHelper() override {
        if (!c) return;
        topAddr(T0);
        // 先取 &槽 到 R2（R2 不覆盖 T0），再写 R0/R1
        op1(SLJIT_MOV, SLJIT_R2, 0, T0, 0);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, OP_UNARY_NEG);
        callC((const void*)&lax_jit_unary, SLJIT_ARGS3(W, W, W, W));
        jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R0, 0, 0, curErrL);
    }

    // 一元 +：INT/FLOAT 原样保留，其余走助手报「不支持一元 +」
    void unaryPosDispatch(size_t helperL) override {
        if (!c) return;
        topAddr(T0);
        load64(T1, T0, 0);
        size_t okL = newLabel();
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_INT, okL);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_FLOAT, okL);
        jump(helperL);
        bind(okL);
    }
    void unaryPosHelper() override {
        if (!c) return;
        topAddr(T0);
        op1(SLJIT_MOV, SLJIT_R2, 0, T0, 0);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, OP_UNARY_POS);
        callC((const void*)&lax_jit_unary, SLJIT_ARGS3(W, W, W, W));
        jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R0, 0, 0, curErrL);
    }

    void unaryNot() override {
        if (!c) return;
        boolTop(T4);                 // 取出真值（对象已释放，槽已清空）
        op2(SLJIT_XOR, T4, 0, T4, 0, SLJIT_IMM, 1);
        topAddr(T0);
        storeImm(T0, 0, JIT_TAG_BOOL);
        store64(T0, 8, T4);
    }

    // ---------------------------------------------------------------- 二元运算
    enum BinKind {
        BK_ARITH,     // ADD/SUB/MUL：整数与浮点都支持
        BK_DIV,       // DIV：结果恒为浮点
        BK_MOD,       // MOD：仅整数有特殊语义
        BK_FLOORDIV,  // FLOORDIV：仅整数有特殊语义
        BK_SHIFT,     // LSHIFT/RSHIFT：仅整数
        BK_BIT,       // BAND/BOR/BXOR：仅整数
        BK_POW,       // POW：交给助手
    };
    static BinKind kindOf(int op) {
        switch (op) {
            case OP_BINARY_ADD: case OP_BINARY_SUB: case OP_BINARY_MUL: return BK_ARITH;
            case OP_BINARY_DIV: return BK_DIV;
            case OP_BINARY_MOD: return BK_MOD;
            case OP_BINARY_FLOORDIV: return BK_FLOORDIV;
            case OP_BINARY_LSHIFT: case OP_BINARY_RSHIFT: return BK_SHIFT;
            case OP_BINARY_BAND: case OP_BINARY_BOR: case OP_BINARY_BXOR: return BK_BIT;
            default: return BK_POW;
        }
    }
    static bool intPathOK(BinKind k) {
        return k == BK_ARITH || k == BK_MOD || k == BK_FLOORDIV ||
               k == BK_SHIFT || k == BK_BIT;
    }
    static bool floatPathOK(BinKind k) {
        return k == BK_ARITH || k == BK_DIV;
    }

    // 把栈槽里的整数载荷就地转换成浮点（tag 也改成 FLOAT）
    // which: 0 = a 槽，1 = b 槽
    void convertSlotToFloat(int which) {
        if (which == 0) aAddr(T0); else topAddr(T0);
        load64(T1, T0, 8);
        sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_SW, F0, 0, T1, 0);
        storeF64To(F0, T0);
        storeImm(T0, 0, JIT_TAG_FLOAT);
    }

    void binaryDispatch(int op, size_t intL, size_t floatL, size_t helperL) override {
        if (!c) return;
        BinKind k = kindOf(op);
        if (k == BK_POW) { jump(helperL); return; }

        size_t lAInt = newLabel(), lAFloat = newLabel();
        size_t lBothInt = newLabel(), lConvA = newLabel(), lConvB = newLabel();

        aAddr(T0);
        load64(T1, T0, 0);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_INT, lAInt);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_FLOAT, lAFloat);
        jump(helperL);

        bind(lAFloat);                       // a 是浮点
        bAddr(T0);
        load64(T2, T0, 0);
        if (floatPathOK(k)) {
            jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_FLOAT, floatL);
            if (k == BK_DIV)
                jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_INT, lConvB);
        }
        jump(helperL);

        bind(lAInt);                        // a 是整数
        bAddr(T0);
        load64(T2, T0, 0);
        if (intPathOK(k) || k == BK_DIV)
            jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_INT, lBothInt);
        if (floatPathOK(k))
            jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_FLOAT, lConvA);
        jump(helperL);

        bind(lBothInt);                     // 两个都是整数
        if (k == BK_DIV) {
            convertSlotToFloat(0);
            convertSlotToFloat(1);
            jump(floatL);
        } else {
            jump(intL);
        }

        bind(lConvA);                       // a 整数、b 浮点
        convertSlotToFloat(0);
        jump(floatL);

        bind(lConvB);                       // a 浮点、b 整数
        convertSlotToFloat(1);
        jump(floatL);
    }

    void binaryIntOp(int op, size_t helperL) override {
        if (!c) return;
        aAddr(T0);
        load64(T2, T0, 8);      // a
        bAddr(T1);
        load64(T3, T1, 8);      // b
        BinKind k = kindOf(op);

        if (k == BK_MOD || k == BK_FLOORDIV) {
            // 除零 → 交给助手（产生正确的错误信息）
            jumpIfImm(SLJIT_EQUAL, T3, 0, 0, helperL);
            // 除数为 -1 → 交给助手：SLJIT_DIVMOD_SW 在 INT64_MIN / -1 上是有符号
            // 溢出（SLJIT 文档明确标注 UB），x86 直接 SIGFPE。助手里有特判。
            jumpIfImm(SLJIT_EQUAL, T3, 0, -1, helperL);
            // q = a / b（截断），r = a % b
            op1(SLJIT_MOV, SLJIT_R0, 0, T2, 0);
            op1(SLJIT_MOV, SLJIT_R1, 0, T3, 0);
            sljit_emit_op0(c, SLJIT_DIVMOD_SW);
            // Python 语义修正：r != 0 且 (r<0) != (b<0)
            //   MOD      → r += b
            //   FLOORDIV → q -= 1
            op1(SLJIT_MOV, T4, 0, SLJIT_R1, 0);   // r
            op1(SLJIT_MOV, T5, 0, SLJIT_R0, 0);   // q
            op2(SLJIT_ASHR, T6, 0, T4, 0, SLJIT_IMM, 63);   // r 的符号位
            op2(SLJIT_ASHR, T1, 0, T3, 0, SLJIT_IMM, 63);   // b 的符号位
            op2(SLJIT_XOR, T6, 0, T6, 0, T1, 0);            // 异号 → 非 0
            size_t lEnd = newLabel();
            jumpIfImm(SLJIT_EQUAL, T4, 0, 0, lEnd);         // r == 0
            jumpIfImm(SLJIT_EQUAL, T6, 0, 0, lEnd);         // 同号
            if (k == BK_MOD) op2(SLJIT_ADD, T4, 0, T4, 0, T3, 0);
            else             op2(SLJIT_SUB, T5, 0, T5, 0, SLJIT_IMM, 1);
            bind(lEnd);
            // 结果
            if (k == BK_MOD) op1(SLJIT_MOV, T2, 0, T4, 0);
            else             op1(SLJIT_MOV, T2, 0, T5, 0);
        } else if (k == BK_SHIFT) {
            // 位移量必须在 [0, 62]，否则报错 → 助手。
            // 必须用有符号比较：SLJIT_LESS/GREATER 是无符号的，负位移量会被
            // 当成 2^64-1 而漏检（解释器要求 b >= 0）。
            jumpIfImm(SLJIT_SIG_LESS, T3, 0, 0, helperL);
            jumpIfImm(SLJIT_SIG_GREATER, T3, 0, 62, helperL);
            if (op == OP_BINARY_LSHIFT) op2(SLJIT_SHL, T2, 0, T2, 0, T3, 0);
            else                       op2(SLJIT_ASHR, T2, 0, T2, 0, T3, 0);
        } else {
            switch (op) {
                case OP_BINARY_ADD: op2(SLJIT_ADD, T2, 0, T2, 0, T3, 0); break;
                case OP_BINARY_SUB: op2(SLJIT_SUB, T2, 0, T2, 0, T3, 0); break;
                case OP_BINARY_MUL: op2(SLJIT_MUL, T2, 0, T2, 0, T3, 0); break;
                case OP_BINARY_BAND: op2(SLJIT_AND, T2, 0, T2, 0, T3, 0); break;
                case OP_BINARY_BOR:  op2(SLJIT_OR,  T2, 0, T2, 0, T3, 0); break;
                case OP_BINARY_BXOR: op2(SLJIT_XOR, T2, 0, T2, 0, T3, 0); break;
                // 该分支对 DIV/POW 等不可达（dispatch 已改道），但 translate
                // 会无条件生成 intL 块——这里必须回退到助手，不能置 ok=false，
                // 否则整个函数都会编译失败。
                default: jump(helperL); return;
            }
        }
        // 结果写入 a 槽，清空 b 槽
        aAddr(T0);
        storeImm(T0, 0, JIT_TAG_INT);
        store64(T0, 8, T2);
        bAddr(T1);
        clearSlot(T1);
        popSlot();
    }

    void binaryFloatOp(int op, size_t helperL) override {
        if (!c) return;
        aAddr(T0);
        loadF64From(F0, T0);
        bAddr(T1);
        loadF64From(F1, T1);
        sljit_s32 fop = 0;
        switch (op) {
            case OP_BINARY_ADD: fop = SLJIT_ADD_F64; break;
            case OP_BINARY_SUB: fop = SLJIT_SUB_F64; break;
            case OP_BINARY_MUL: fop = SLJIT_MUL_F64; break;
            case OP_BINARY_DIV: fop = SLJIT_DIV_F64; break;
            // 对 MOD/FLOORDIV/SHIFT/BIT/POW 不可达，同上：回退而非失败
            default: jump(helperL); return;
        }
        if (op == OP_BINARY_DIV) {
            // 解释器的 DIV 在 y == 0（含 -0.0）时报「除零错误」；
            // 若不检查，JIT 会算出 ±inf。位级判断：bits<<1 == 0 当且仅当 ±0.0
            // （NaN 的指数位非零，因此不会被误判）。
            bAddr(T1);
            load64(T2, T1, 8);
            op2(SLJIT_SHL, T2, 0, T2, 0, SLJIT_IMM, 1);
            jumpIfImm(SLJIT_EQUAL, T2, 0, 0, helperL);
        }
        sljit_emit_fop2(c, fop, F0, 0, F0, 0, F1, 0);
        aAddr(T0);
        storeImm(T0, 0, JIT_TAG_FLOAT);
        storeF64To(F0, T0);
        bAddr(T1);
        clearSlot(T1);
        popSlot();
    }

    void binaryHelper(int op) override {
        if (!c) return;
        // lax_jit_binary(vm, op, &a, &b)：结果写入 a 槽，释放 a/b 的引用
        // 参数寄存器 R0..R3 与 T0..T3 是同一组物理寄存器，必须先把
        // &a/&b 暂存到 T4/T5，再写 R0/R1，否则会被 vm/op 冲掉。
        aAddr(T4);
        bAddr(T5);
        op1(SLJIT_MOV, SLJIT_R2, 0, T4, 0);
        op1(SLJIT_MOV, SLJIT_R3, 0, T5, 0);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, op);
        callC((const void*)&lax_jit_binary, SLJIT_ARGS4(W, W, W, W, W));
        jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R0, 0, 0, curErrL);
        popSlot();      // 结果已在 a 槽；b 槽已由助手清空
    }

    bool binaryArithFast(int op, uint32_t ipOff) override {
        if (!c || !native64 || spSlots < 2) return false;
        if (op != OP_BINARY_ADD && op != OP_BINARY_SUB && op != OP_BINARY_MUL) return false;
        const int curD = spSlots;
        const sljit_sw aOff = (sljit_sw)(curD - 2) * 16;
        const sljit_sw bOff = (sljit_sw)(curD - 1) * 16;
        size_t coldL = newLabel(), contL = newLabel();

        // 主代码：仅 2 个 tag 判 INT + 整数算术 + 写回 a 槽 payload（直线落下，零跳转）
        load64(T1, R_STACK, aOff);
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_INT, coldL);
        load64(T1, R_STACK, bOff);
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_INT, coldL);
        load64(T2, R_STACK, aOff + 8);
        load64(T3, R_STACK, bOff + 8);
        sljit_s32 iop = (op == OP_BINARY_ADD) ? SLJIT_ADD :
                        (op == OP_BINARY_SUB) ? SLJIT_SUB : SLJIT_MUL;
        op2(iop, T2, 0, T2, 0, T3, 0);
        store64(R_STACK, aOff + 8, T2);
        spSlots = curD - 1; spDirty = true;
        bind(contL);
        setStackDepth(curD - 1);

        const size_t savedErrL = curErrL;
        deferredCold.push_back([this, op, coldL, contL, ipOff, curD, savedErrL]() {
            bind(coldL);
            spSlots = curD; spDirty = true;
            curErrL = savedErrL;
            setIp(ipOff);
            if (op == OP_BINARY_ADD) {
                // Str + Str 直连拼接：跳过 binaryDispatch 与 binaryOpValues 多层分派
                size_t strOkL = newLabel(), notStrL = newLabel();
                op2(SLJIT_ADD, SLJIT_R0, 0, R_STACK, 0, SLJIT_IMM, (sljit_sw)(curD - 2) * 16);
                op2(SLJIT_ADD, SLJIT_R1, 0, R_STACK, 0, SLJIT_IMM, (sljit_sw)(curD - 1) * 16);
                callC((const void*)&lax_jit_concat_str, SLJIT_ARGS2(W, W, W));
                jumpIfImm(SLJIT_EQUAL, SLJIT_R0, 0, 0, strOkL);
                jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R0, 0, 2, curErrL);   // 1 = 出错
                jump(notStrL);                                         // 2 = 非 Str+Str
                bind(strOkL);
                setStackDepth(curD - 1);
                jump(contL);
                bind(notStrL);
                setStackDepth(curD);
            }
            size_t intL = newLabel(), floatL = newLabel();
            size_t helperL = newLabel(), doneColdL = newLabel();
            binaryDispatch(op, intL, floatL, helperL);
            bind(intL); setStackDepth(curD); binaryIntOp(op, helperL); jump(doneColdL);
            bind(floatL); setStackDepth(curD); binaryFloatOp(op, helperL); jump(doneColdL);
            bind(helperL); setStackDepth(curD); binaryHelper(op);
            bind(doneColdL); setStackDepth(curD - 1);
            jump(contL);
        });
        return true;
    }

    // ---------------------------------------------------------------- 比较
    void compareDispatch(int op, size_t intL, size_t floatL, size_t helperL) override {
        if (!c) return;
        bool eqOp = (op == OP_COMPARE_EQ || op == OP_COMPARE_NE);
        size_t lAInt = newLabel(), lAFloat = newLabel();
        size_t lMixedAB = newLabel(), lMixedBA = newLabel();

        aAddr(T0);
        load64(T1, T0, 0);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_INT, lAInt);
        jumpIfImm(SLJIT_EQUAL, T1, 0, JIT_TAG_FLOAT, lAFloat);
        jump(helperL);

        bind(lAFloat);
        bAddr(T0);
        load64(T2, T0, 0);
        jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_FLOAT, floatL);
        jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_INT, lMixedBA);
        jump(helperL);

        bind(lAInt);
        bAddr(T0);
        load64(T2, T0, 0);
        jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_INT, intL);
        jumpIfImm(SLJIT_EQUAL, T2, 0, JIT_TAG_FLOAT, lMixedAB);
        jump(helperL);

        bind(lMixedAB);                    // a 整数、b 浮点
        // 注意：不能用 return 提前退出——lMixedBA 也必须被 bind，
        // 否则指向它的跳转在 finalize 时找不到标签，整个函数编译失败。
        if (eqOp) jump(helperL);           // 1 == 1.0 交给助手（equalValue 的 double 数值比较）
        else { convertSlotToFloat(0); jump(floatL); }

        bind(lMixedBA);                    // a 浮点、b 整数
        if (eqOp) jump(helperL);
        else { convertSlotToFloat(1); jump(floatL); }
    }

    void compareIntOp(int op) override {
        if (!c) return;
        aAddr(T0);
        load64(T2, T0, 8);
        bAddr(T1);
        load64(T3, T1, 8);
        // EQ/NE 走解释器的 equalValue：TAG_INT 之间比较 u.i，精确整数语义。
        if (op == OP_COMPARE_EQ || op == OP_COMPARE_NE) {
            sljit_s32 cc = (op == OP_COMPARE_EQ) ? SLJIT_EQUAL : SLJIT_NOT_EQUAL;
            emitBoolFromCond(cc, T2, T3, false);
            return;
        }
        // 大小比较：解释器 compareOpValues 把两个 int 都转成 double 再比较
        // （见 obj.cpp 的 `double x = a.isInt() ? (double)a.u.i : a.u.d`）。
        // 为了与解释器逐位一致，这里同样先转 double，再用 IEEE 语义比较。
        sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_SW, F0, 0, T2, 0);
        sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_SW, F1, 0, T3, 0);
        sljit_s32 cc = 0;
        switch (op) {
            case OP_COMPARE_LT: cc = SLJIT_ORDERED_LESS; break;
            case OP_COMPARE_LE: cc = SLJIT_ORDERED_LESS_EQUAL; break;
            case OP_COMPARE_GT: cc = SLJIT_ORDERED_GREATER; break;
            case OP_COMPARE_GE: cc = SLJIT_ORDERED_GREATER_EQUAL; break;
            default: jump(curErrL); return;
        }
        emitBoolFromCond(cc, F0, F1, true);
    }

    void compareFloatOp(int op) override {
        if (!c) return;
        aAddr(T0);
        loadF64From(F0, T0);
        bAddr(T1);
        loadF64From(F1, T1);
        // 解释器用的是 C 的 double 比较（IEEE）：NaN 参与时 EQ/LT/LE/GT/GE
        // 全为 false，NE 为 true。SLJIT_F_* 在 NaN 下行为未定义，必须用
        // ORDERED_* / UNORDERED_OR_NOT_EQUAL。
        sljit_s32 cc = 0;
        switch (op) {
            case OP_COMPARE_EQ: cc = SLJIT_ORDERED_EQUAL; break;
            case OP_COMPARE_NE: cc = SLJIT_UNORDERED_OR_NOT_EQUAL; break;
            case OP_COMPARE_LT: cc = SLJIT_ORDERED_LESS; break;
            case OP_COMPARE_LE: cc = SLJIT_ORDERED_LESS_EQUAL; break;
            case OP_COMPARE_GT: cc = SLJIT_ORDERED_GREATER; break;
            case OP_COMPARE_GE: cc = SLJIT_ORDERED_GREATER_EQUAL; break;
            default: jump(curErrL); return;
        }
        emitBoolFromCond(cc, F0, F1, true);
    }

    // 条件成立 → 结果 1，否则 0；结果写入 a 槽
    void emitBoolFromCond(sljit_s32 cc, sljit_s32 a, sljit_s32 b, bool isFloat) {
        size_t lTrue = newLabel(), lEnd = newLabel();
        if (isFloat)
            addJump(sljit_emit_fcmp(c, cc, a, 0, b, 0), lTrue);
        else
            addJump(sljit_emit_cmp(c, cc, a, 0, b, 0), lTrue);
        op1(SLJIT_MOV, T4, 0, SLJIT_IMM, 0);   // 条件不成立
        jump(lEnd);
        bind(lTrue);
        op1(SLJIT_MOV, T4, 0, SLJIT_IMM, 1);   // 条件成立
        bind(lEnd);
        // 写回 a 槽
        aAddr(T0);
        storeImm(T0, 0, JIT_TAG_BOOL);
        store64(T0, 8, T4);
        bAddr(T1);
        clearSlot(T1);
        popSlot();
    }

    void compareHelper(int op) override {
        if (!c) return;
        // lax_jit_compare(vm, op, &a, &b)：结果写入 a 槽
        aAddr(T4);
        bAddr(T5);
        op1(SLJIT_MOV, SLJIT_R2, 0, T4, 0);
        op1(SLJIT_MOV, SLJIT_R3, 0, T5, 0);
        op1(SLJIT_MOV, SLJIT_R0, 0, R_VM, 0);
        op1(SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, op);
        callC((const void*)&lax_jit_compare, SLJIT_ARGS4(W, W, W, W, W));
        jumpIfImm(SLJIT_NOT_EQUAL, SLJIT_R0, 0, 0, curErrL);
        popSlot();
    }

    static sljit_s32 negateFcc(sljit_s32 cc) {
        switch (cc) {
            case SLJIT_ORDERED_EQUAL: return SLJIT_UNORDERED_OR_NOT_EQUAL;
            case SLJIT_UNORDERED_OR_NOT_EQUAL: return SLJIT_ORDERED_EQUAL;
            case SLJIT_ORDERED_LESS: return SLJIT_UNORDERED_OR_GREATER_EQUAL;
            case SLJIT_UNORDERED_OR_GREATER_EQUAL: return SLJIT_ORDERED_LESS;
            case SLJIT_ORDERED_GREATER: return SLJIT_UNORDERED_OR_LESS_EQUAL;
            case SLJIT_UNORDERED_OR_LESS_EQUAL: return SLJIT_ORDERED_GREATER;
            case SLJIT_ORDERED_GREATER_EQUAL: return SLJIT_UNORDERED_OR_LESS;
            case SLJIT_UNORDERED_OR_LESS: return SLJIT_ORDERED_GREATER_EQUAL;
            case SLJIT_ORDERED_LESS_EQUAL: return SLJIT_UNORDERED_OR_GREATER;
            case SLJIT_UNORDERED_OR_GREATER: return SLJIT_ORDERED_LESS_EQUAL;
            default: return cc;
        }
    }

    bool compareBranchFused(int op, bool branchIfTrue, size_t target,
                            uint32_t ipOff) override {
        if (!c || !native64 || spSlots < 2) return false;
        if (op != OP_COMPARE_LT && op != OP_COMPARE_LE && op != OP_COMPARE_GT &&
            op != OP_COMPARE_GE && op != OP_COMPARE_EQ && op != OP_COMPARE_NE)
            return false;
        const int curD = spSlots;
        const sljit_sw aOff = (sljit_sw)(curD - 2) * 16;
        const sljit_sw bOff = (sljit_sw)(curD - 1) * 16;
        size_t coldL = newLabel(), contL = newLabel();

        load64(T1, R_STACK, aOff);
        jumpIfImm(SLJIT_NOT_EQUAL, T1, 0, JIT_TAG_INT, coldL);
        load64(T2, R_STACK, bOff);
        jumpIfImm(SLJIT_NOT_EQUAL, T2, 0, JIT_TAG_INT, coldL);
        load64(T3, R_STACK, aOff + 8);
        load64(T4, R_STACK, bOff + 8);
        if (op == OP_COMPARE_EQ || op == OP_COMPARE_NE) {
            sljit_s32 cc = (op == OP_COMPARE_EQ)
                ? (branchIfTrue ? SLJIT_EQUAL : SLJIT_NOT_EQUAL)
                : (branchIfTrue ? SLJIT_NOT_EQUAL : SLJIT_EQUAL);
            addJump(sljit_emit_cmp(c, cc, T3, 0, T4, 0), target);
        } else {
            sljit_s32 cc = 0;
            switch (op) {
                case OP_COMPARE_LT: cc = SLJIT_ORDERED_LESS; break;
                case OP_COMPARE_LE: cc = SLJIT_ORDERED_LESS_EQUAL; break;
                case OP_COMPARE_GT: cc = SLJIT_ORDERED_GREATER; break;
                default:            cc = SLJIT_ORDERED_GREATER_EQUAL; break;
            }
            if (!branchIfTrue) cc = negateFcc(cc);
            // 与 compareIntOp 一致：两个 int64 先转 double 再按 IEEE 比较
            sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_SW, F0, 0, T3, 0);
            sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_SW, F1, 0, T4, 0);
            addJump(sljit_emit_fcmp(c, cc, F0, 0, F1, 0), target);
        }
        // 两槽均为 INT：无引用可释放，直接静态减 2 槽
        spSlots = curD - 2; spDirty = true;
        bind(contL);
        setStackDepth(curD - 2);

        const size_t savedErrL = curErrL;
        deferredCold.push_back([this, op, branchIfTrue, target, coldL, contL, ipOff, curD, savedErrL]() {
            bind(coldL);
            spSlots = curD; spDirty = true;
            curErrL = savedErrL;
            setIp(ipOff);
            compareHelper(op);
            const sljit_sw resOff = (sljit_sw)(curD - 2) * 16;
            load64(T1, R_STACK, resOff + 8);
            jumpIfImm(branchIfTrue ? SLJIT_EQUAL : SLJIT_NOT_EQUAL, T1, 0, 1, target);
            jump(contL);
        });
        return true;
    }

    // ---------------------------------------------------------------- 生成
    void* finalize() override {
        if (!c) return nullptr;
        if (!ok) { if (getenv("LAX_JIT_DUMP")) fprintf(stderr, "[sljit] finalize: ok==false\n"); return nullptr; }
        bind(errLabel);        // 错误出口标签
        errorExit();
        // errorExit 以 return 结尾，不会落进冷块；每个冷块内部也均以 jump 收尾。
        for (auto& fn : deferredCold) fn();
        deferredCold.clear();
        for (auto& pj : pending) {
            if (pj.label < slabels.size() && slabels[pj.label])
                sljit_set_label(pj.jump, slabels[pj.label]);
            else {
                if (getenv("LAX_JIT_DUMP"))
                    fprintf(stderr, "[sljit] finalize: 未绑定的标签 %zu\n", pj.label);
                ok = false;
            }
        }
        pending.clear();
        if (!ok) return nullptr;
        if (sljit_get_compiler_error(c) != SLJIT_SUCCESS) {
            if (getenv("LAX_JIT_DUMP"))
                fprintf(stderr, "[sljit] 编译失败：compiler_error=%d (%s)\n",
                        (int)sljit_get_compiler_error(c),
                        sljit_get_compiler_error(c) == SLJIT_ERR_ALLOC_FAILED
                            ? "分配内存失败" : "参数/标签错误");
            return nullptr;
        }
        void* code = sljit_generate_code(c, 0, nullptr);
        if (!code) { if (getenv("LAX_JIT_DUMP")) fprintf(stderr, "[sljit] generate_code 返回空\n"); return nullptr; }
        if (sljit_get_compiler_error(c) != SLJIT_ERR_COMPILED) return nullptr;
        if (getenv("LAX_JIT_DUMP")) {
            fprintf(stderr, "[sljit] 生成 %u 字节机器码 @ %p\n",
                    (unsigned)sljit_get_generated_code_size(c), code);
        }
        return code;
    }

    // ---- Frame 布局偏移（运行时探测，避免硬编码 std::vector 内部布局）----
    static size_t g_localsOff, g_stackOff, g_dataOff, g_ipOff;
    static void initLayout();
};

// Frame 布局探测：std::vector 在 Frame 中的成员偏移，以及 vector 内部 data() 偏移
size_t SljitAssembler::g_localsOff = 0;
size_t SljitAssembler::g_stackOff = 0;
size_t SljitAssembler::g_dataOff = 0;
size_t SljitAssembler::g_ipOff = 0;

void SljitAssembler::initLayout() {
    Frame probe;
    g_localsOff = (size_t)((char*)&probe.locals - (char*)&probe);
    g_stackOff  = (size_t)((char*)&probe.stack  - (char*)&probe);
    g_ipOff     = (size_t)((char*)&probe.ip     - (char*)&probe);
    // vector 内部首指针成员（data() 指向的元素数组）的偏移：
    // 逐个候选偏移比对哪个位置存放着 data() 指针 → 与具体标准库实现无关
    g_dataOff = 0;
    std::vector<Value> pv(1);
    for (size_t o = 0; o + sizeof(void*) <= sizeof(std::vector<Value>); o += alignof(void*)) {
        void* q = nullptr;
        memcpy(&q, (char*)&pv + o, sizeof(void*));
        if (q == pv.data()) { g_dataOff = o; break; }
    }
}

// ---------------------------------------------------------------- 工厂
Assembler* createAssembler() {
    // 32 位目标同样可用（2026-12 重新启用）：
    //   · 寄存器预算按架构收缩为 scratch=6 + saved=6 = 12（32 位上限）；
    //   · int64/double 载荷用 F64 寄存器做 8 字节位级搬运，整数标量运算
    //     由 translate() 跳过快路径、直接调用 C 助手（正常 C++ 编译，语义正确）。
    //   · FR2 作为搬运暂存（x86-32 有 7、arm32 有 14 个浮点寄存器，足够）。
    SljitAssembler::initLayout();
    return new SljitAssembler();
}

// 释放 JIT 生成的代码（由 SLJIT 分配的可执行内存）
void jitFreeCode(void* p) {
    if (p) sljit_free_code(p, nullptr);
}

} // namespace lax
