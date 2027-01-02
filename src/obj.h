// obj.h - x-lang 运行时对象系统
#pragma once
#include "common.h"
#include "value.h"
#include "jit_intrinsics.h"
#include <random>
#include "ir.h"

namespace lax {

struct VM;
struct Frame;

// 属性/全局名 → 进程内唯一小整数 id。属性名在编译期就是已知的，
// 程序加载时一次性翻译成 id，于是属性访问的热路径不必每次重算
// 字符串哈希、也不比较字符串（采样里这块占 10% 以上）。
uint32_t internUid(const std::string& s);

// 固定名字的 uid 只在首次取一次。
// internUid 内部要抢全局互斥锁，而 "__getitem__" / "__setitem__" /
// "__getattr__" 这类名字在每次下标访问、每次属性查找失败时都会被查一遍 ——
// 多 goroutine 下就是热点锁。改成函数局部静态量后，之后只剩一次
// 无争用的 guard 读取。
#define LAX_UID(lit) ([]() -> uint32_t { static const uint32_t u_ = internUid(lit); return u_; }())
const std::string& uidName(uint32_t id);

// 调用参数（位置 + 关键字）
struct CallArgs {
    std::vector<Value> pos;
    std::vector<std::pair<std::string, Value>> kw;

    // 按关键字名或位置取参数
    Value get(const std::string& name, int idx, Value def = Value()) const {
        for (auto& [k, v] : kw)
            if (k == name) return v;
        if (idx >= 0 && idx < (int)pos.size()) return pos[idx];
        return def;
    }
    // 字面量参数名的轻量重载：不构造临时 std::string
    Value get(const char* name, int idx, Value def = Value()) const {
        if (!kw.empty())
            for (auto& [k, v] : kw)
                if (k == name) return v;
        if (idx >= 0 && idx < (int)pos.size()) return pos[idx];
        return def;
    }
    int argc() const { return (int)(pos.size() + kw.size()); }
    bool has(const std::string& name) const {
        for (auto& [k, v] : kw) if (k == name) return true;
        return false;
    }
    bool has(const char* name) const {
        if (!kw.empty())
            for (auto& [k, v] : kw) if (k == name) return true;
        return false;
    }
};

// 原生函数与模块方法高频调用的 CallArgs 复用池。
// 每次借出池里**不同**的 CallArgs（而不是共享一个 thread_local 对象），因此
// 原生函数内部回调脚本、脚本再调原生函数的重入路径也互不覆盖。归还时只
// clear（保留 capacity），热路径稳态下零堆分配。
struct CallArgsPool {
    std::vector<std::unique_ptr<CallArgs>> owned;
    std::vector<CallArgs*> freeList;
    CallArgs* get() {
        if (!freeList.empty()) {
            CallArgs* p = freeList.back();
            freeList.pop_back();
            return p;
        }
        owned.emplace_back(new CallArgs());
        return owned.back().get();
    }
    void release(CallArgs* p) noexcept {
        if (!p) return;
        p->pos.clear();
        p->kw.clear();
        if (freeList.size() < 64) freeList.push_back(p);
    }
};
inline CallArgsPool& callArgsPool() {
    thread_local CallArgsPool pool;
    return pool;
}
// RAII 借用：异常或提前 return 都安全归还。
struct PooledCallArgs {
    CallArgsPool& pool;
    CallArgs* ptr;
    PooledCallArgs() : pool(callArgsPool()), ptr(pool.get()) {}
    ~PooledCallArgs() { pool.release(ptr); }
    PooledCallArgs(const PooledCallArgs&) = delete;
    CallArgs& operator*() { return *ptr; }
    CallArgs* operator->() { return ptr; }
};

using NativeFunction = std::function<Value(VM&, CallArgs&)>;
using NativeMethod = std::function<Value(VM&, Value self, CallArgs&)>;

// ---------------------------------------------------------------- 具体对象
struct StrObj : Obj {
    static const ObjType TYPE = ObjType::Str;
    std::string s;
    explicit StrObj(std::string v) : Obj(ObjType::Str), s(std::move(v)) {}
};

struct ListObj : Obj {
    static const ObjType TYPE = ObjType::List;
    std::vector<Value> items;
    ListObj() : Obj(ObjType::List) {}
};

struct TupleObj : Obj {
    static const ObjType TYPE = ObjType::Tuple;
    std::vector<Value> items;
    TupleObj() : Obj(ObjType::Tuple) {}
};

// 字节数组：bytearray（可变）/ bytes（frozen=true）。用 uint8_t 存，
// 不走 Value（Value 每元素 16 字节），适合 visited / loot_mask 这类大数组。
struct ByteArrayObj : Obj {
    static const ObjType TYPE = ObjType::ByteArray;
    std::vector<uint8_t> d;
    bool frozen = false;
    ByteArrayObj() : Obj(ObjType::ByteArray) {}
};

// 开放寻址的「哈希 → 条目下标」索引（dict / set 共用）。
//
// 旧实现是 `std::unordered_map<uint64_t, std::vector<size_t>>`：
// 每个哈希桶一个 std::vector —— 哪怕零冲突，每次插入也要为桶单独堆分配
// （24 字节头 + 堆块），rehash 时还要逐个析构/搬运这些 vector。
// 实测 500k 元素 dict 有 22% 的时间耗在 rehash / bucket clear / 桶分配上。
//
// 这里改成单块连续数组 + 线性探测：
//   · 零冲突是常态 → 一次探到空槽，无任何堆分配
//   · 同指纹/同 hash 不同 key 的条目各自占一个槽（探测序列天然把它们串起来），
//     查找时沿探测序列逐个用 equalValue 确认，语义与原 vector 链一致
//   · 删除留墓碑；墓碑多于存活条目时同尺寸压实，装不下了才扩容
//
// 槽只有 8 字节：{uint32 指纹, uint32 条目下标}。原来是 {uint64 hash, size_t idx}
// 共 16 字节 —— 500k 元素的表就是 8MB 变 4MB，而 dict 的读写是纯随机访问，
// 采样显示时间几乎全花在探测数组的 cache miss 上，体积减半直接换成命中率。
// 探测起点也改用指纹（fp & mask）：插入/查找/压实都用同一个指纹，位置一致；
// 指纹碰撞只是让两个 key 共用探测序列，仍由 equalValue 区分，不影响正确性。
struct HashIndex {
    static constexpr size_t kEmpty = (size_t)-1;
    static constexpr size_t kTomb  = (size_t)-2;
    static constexpr uint32_t kEmptyIdx = 0xFFFFFFFFu;
    static constexpr uint32_t kTombIdx  = 0xFFFFFFFEu;
    // 条目下标必须留出上面两个哨兵值；实际 entry 数量远达不到 4G。
    static_assert(sizeof(size_t) <= 8, "size_t 需要能放进 uint32 下标");
    struct Slot {
        uint32_t fp;    // 指纹，仅用于快速排除与定位探测起点
        uint32_t idx;   // entries 下标；kEmptyIdx 空 / kTombIdx 墓碑
    };
    std::vector<Slot> slots;
    size_t used = 0;    // 存活条目数
    size_t tombs = 0;   // 墓碑数

    static uint32_t fpOf(uint64_t h) {
        uint64_t x = h ^ (h >> 32);
        return (uint32_t)x;
    }
    void clear() {
        // 只把槽重置为空，不释放数组：调用点（dict 删除后重建索引）马上就要
        // 重新填满，释放掉反而要再分配一次。
        for (auto& s : slots) {
            s.fp = 0;
            s.idx = kEmptyIdx;
        }
        used = 0;
        tombs = 0;
    }
    // 查找：命中返回条目下标，未命中返回 kEmpty。
    // eq(i) 判定「条目 i 的 key 与目标 key 相等」（由调用方提供 entries）。
    template <class Eq>
    size_t find(uint64_t h, Eq eq) const {
        if (slots.empty()) return kEmpty;
        const uint32_t fp = fpOf(h);
        const size_t mask = slots.size() - 1;
        for (size_t i = (size_t)fp & mask;; i = (i + 1) & mask) {
            const Slot& s = slots[i];
            if (s.idx == kEmptyIdx) return kEmpty;
            if (s.idx != kTombIdx && s.fp == fp && eq(s.idx)) return s.idx;
        }
    }
    void insert(uint64_t h, size_t idx) {
        // 装载因子（含墓碑）超过 3/4 就扩容/压实：保证探测一定能遇到空槽。
        // 墓碑多于存活条目时不扩容，只同尺寸重排（删得多、加得少时最省）。
        if (slots.empty() || (used + tombs + 1) * 4 >= slots.size() * 3)
            grow(tombs > used);
        const uint32_t fp = fpOf(h);
        const size_t mask = slots.size() - 1;
        size_t tombPos = kEmpty;
        for (size_t i = (size_t)fp & mask;; i = (i + 1) & mask) {
            Slot& s = slots[i];
            if (s.idx == kEmptyIdx) {
                if (tombPos != kEmpty) {
                    slots[tombPos].fp = fp;
                    slots[tombPos].idx = (uint32_t)idx;
                    tombs--;
                } else {
                    s.fp = fp;
                    s.idx = (uint32_t)idx;
                }
                used++;
                return;
            }
            if (s.idx == kTombIdx && tombPos == kEmpty) tombPos = i;
        }
    }
    // 查找或插入（一次探测）：命中返回已有条目下标；未命中则把 idx 写入
    // 空槽/首个墓碑并返回 kEmpty。避免「先 find 再 insert」对同一探测
    // 序列走两遍（500k 顺序键 dict 插入的主要开销之一）。
    template <class Eq>
    size_t findOrInsert(uint64_t h, size_t idx, Eq eq) {
        if (slots.empty()) rehashTo(16);
        const uint32_t fp = fpOf(h);
        const size_t mask = slots.size() - 1;
        size_t tombPos = kEmpty;
        for (size_t i = (size_t)fp & mask;; i = (i + 1) & mask) {
            Slot& s = slots[i];
            if (s.idx == kEmptyIdx) {
                const size_t extra = (tombPos == kEmpty) ? 1 : 0;
                if ((used + tombs + extra) * 4 >= slots.size() * 3) {
                    grow(tombs > used);
                    // 重新探测插入（容量已保证；现有键已在上面排除了）
                    insert(h, idx);
                    return kEmpty;
                }
                Slot& dst = (tombPos != kEmpty) ? slots[tombPos] : s;
                dst.fp = fp;
                dst.idx = (uint32_t)idx;
                if (tombPos != kEmpty) tombs--;
                used++;
                return kEmpty;
            }
            if (s.idx != kTombIdx && s.fp == fp && eq(s.idx)) return s.idx;
            if (s.idx == kTombIdx && tombPos == kEmpty) tombPos = i;
        }
    }
    // 删除指定条目（按 hash + 条目下标精确定位）
    void erase(uint64_t h, size_t idx) {
        if (slots.empty()) return;
        const uint32_t fp = fpOf(h);
        const size_t mask = slots.size() - 1;
        for (size_t i = (size_t)fp & mask;; i = (i + 1) & mask) {
            Slot& s = slots[i];
            if (s.idx == kEmptyIdx) return;
            if (s.idx == (uint32_t)idx && s.fp == fp) {
                s.idx = kTombIdx;
                used--;
                tombs++;
                return;
            }
        }
    }
    void grow(bool sameSize = false) {
        size_t want = slots.empty() ? 16 : (sameSize ? slots.size() : slots.size() * 2);
        while (used * 4 >= want * 3) want *= 2;
        rehashTo(want);
    }
    // 预增长：保证还能再装 n 条而不用 rehash（装载因子 3/4）。
    // 只增不减；容量已经是 2 的幂，这里也按 2 的幂取整。
    void reserve(size_t n) {
        if (n == 0) return;
        size_t want = slots.empty() ? 16 : slots.size();
        while (want * 3 < (n + 1) * 4) want *= 2;
        if (want <= slots.size()) return;
        rehashTo(want);
    }

private:
    void rehashTo(size_t want) {
        std::vector<Slot> old;
        old.swap(slots);
        slots.resize(want);
        // idx 全部写成 kEmptyIdx：uint32 全 1 即 0xFFFFFFFF，fp 初值无意义
        // （所有查询先判断 idx），一次 memset 比逐槽赋 Slot 常量快得多。
        std::memset(slots.data(), 0xFF, want * sizeof(Slot));
        used = 0;
        tombs = 0;
        const size_t mask = slots.size() - 1;
        for (const Slot& s : old) {
            if (s.idx == kEmptyIdx || s.idx == kTombIdx) continue;
            size_t i = (size_t)s.fp & mask;
            while (slots[i].idx != kEmptyIdx) i = (i + 1) & mask;
            slots[i] = s;
            used++;
        }
    }
};

struct DictObj : Obj {
    static const ObjType TYPE = ObjType::Dict;
    std::vector<std::pair<Value, Value>> entries;   // 保序
    HashIndex index;                                // hash → entries 下标
    DictObj() : Obj(ObjType::Dict) {}
    void set(const Value& k, const Value& v);
    bool get(const Value& k, Value& out) const;
    bool remove(const Value& k);
    // 字符串键专用：直接按 std::string 哈希查找/写入，省掉临时 StrObj 分配。
    // 哈希口径与 hashValue(StrObj) 完全一致（见 obj.cpp hashStringKey）。
    void setStr(const std::string& k, const Value& v);
    bool getStr(const std::string& k, Value& out) const;
    size_t size() const { return entries.size(); }
};

struct SetObj : Obj {
    static const ObjType TYPE = ObjType::Set;
    std::vector<Value> items;
    HashIndex index;
    SetObj() : Obj(ObjType::Set) {}
    bool add(const Value& v);
    bool contains(const Value& v) const;
    bool remove(const Value& v);
};

struct RangeObj : Obj {
    static const ObjType TYPE = ObjType::Range;
    int64_t start = 0, stop = 0, step = 1;
    RangeObj() : Obj(ObjType::Range) {}
};

struct SliceObj : Obj {
    static const ObjType TYPE = ObjType::Slice;
    Value lower, upper, step;
    SliceObj() : Obj(ObjType::Slice) {}
};

// ---------------------------------------------------------------- 模块全局表
// 模块全局名 → 值。键是名字的进程内唯一 id（internUid），不是字符串。
//
// 早先是 std::unordered_map<uint32_t, Value>：键虽然已经是整数，但每个条目
// 仍是独立堆节点，一次 LOAD_GLOBAL 要走「桶数组 → 节点指针 → 比键」，
// 至少三次可能 miss 的访存；而模块全局读是解释器与 JIT 里最高频的操作
// （每个模块级函数名/常量引用各一次）。
//
// 现在改成按 uid 分页的稠密数组：
//   · 命中路径 = pages[uid>>6] 取页 + 页内一次下标，两次访存、零比较、
//     零哈希，且 JIT 可以直接内联成几条机器码（见 JitGlobalIC）
//   · 页按需分配（64 项/页，1KB）：模块只会用到自己名字所跨的那几页
//   · 存在性用页内位图而不是值的 tag —— 全局值允许是 None，tag 说明不了
//     「未定义」与「值为 None」
struct GlobalPage {
    static constexpr uint32_t kShift = 6;
    static constexpr uint32_t kSize = 1u << kShift;   // 64
    static constexpr uint32_t kMask = kSize - 1;
    Value v[kSize];
    uint64_t present = 0;   // bit i → 第 i 槽已定义
    bool has(uint32_t off) const { return (present >> off) & 1; }
};

struct GlobalTable {
    std::vector<GlobalPage*> pages;   // pages[uid >> kShift]，空页 = nullptr
    std::vector<uint32_t> keys;       // 已定义键，保持插入序
    GlobalTable() = default;
    GlobalTable(const GlobalTable&) = delete;
    GlobalTable& operator=(const GlobalTable&) = delete;
    ~GlobalTable() {
        for (auto* p : pages) delete p;
    }

    GlobalPage* pageOf(uint32_t uid) const {
        const size_t i = (size_t)uid >> GlobalPage::kShift;
        return i < pages.size() ? pages[i] : nullptr;
    }
    bool get(uint32_t uid, Value& out) const {
        GlobalPage* p = pageOf(uid);
        if (!p) return false;
        const uint32_t off = uid & GlobalPage::kMask;
        if (!p->has(off)) return false;
        out = p->v[off];
        return true;
    }
    // 只取指针、不做 incref：给「读一下再决定」的内部路径用
    const Value* slotOf(uint32_t uid) const {
        GlobalPage* p = pageOf(uid);
        if (!p) return nullptr;
        const uint32_t off = uid & GlobalPage::kMask;
        return p->has(off) ? &p->v[off] : nullptr;
    }
    void set(uint32_t uid, const Value& v);
    bool erase(uint32_t uid);
    size_t size() const { return keys.size(); }
    // 遍历已定义项：f(uid, value)
    template <class F>
    void forEach(F f) const {
        for (uint32_t uid : keys) {
            GlobalPage* p = pageOf(uid);
            if (!p) continue;
            const uint32_t off = uid & GlobalPage::kMask;
            if (p->has(off)) f(uid, p->v[off]);
        }
    }
};

struct ModuleObj : Obj {
    static const ObjType TYPE = ObjType::Module;
    std::string name;
    // 源码路径（文件模块 / 主脚本），供回溯显示"错在哪个文件"。
    // 内置模块为空（它们没有帧，不会出现在回溯里）。
    std::string path;
    // 全局命名空间。键是全局名字 id（internUid），见上方 GlobalTable 的说明。
    GlobalTable globals;
    // 全局命名空间可被 goroutine 并发读写（OP_LOAD_GLOBAL / OP_STORE_GLOBAL），
    // 用锁保护页表，避免页分配与赋值的数据竞争。
    mutable std::mutex mu;
    ModuleObj(std::string n) : Obj(ObjType::Module), name(std::move(n)) {}
    // 线程安全的全局读写。单线程程序（g_sharedRefs 未置位）不加锁：
    // 全局名在热路径上被反复读（每个模块级常量/函数引用），一次
    // uncontended mutex 也要两趟原子操作，实测占比可观。
    bool getGlobalUid(uint32_t uid, Value& out) const {
        if (!g_sharedRefs.load(std::memory_order_relaxed)) return globals.get(uid, out);
        std::lock_guard<std::mutex> lk(mu);
        return globals.get(uid, out);   // 拷贝（incref）在锁内完成
    }
    void setGlobalUid(uint32_t uid, const Value& v) {
        if (!g_sharedRefs.load(std::memory_order_relaxed)) {
            globals.set(uid, v);
            return;
        }
        std::lock_guard<std::mutex> lk(mu);
        globals.set(uid, v);     // 赋值（decref/incref）在锁内完成
    }
    // 便捷重载：调用方只有字符串（内建模块注册、反射等慢路径）
    bool getGlobal(const std::string& k, Value& out) const {
        return getGlobalUid(internUid(k), out);
    }
    void setGlobal(const std::string& k, const Value& v) {
        setGlobalUid(internUid(k), v);
    }
    // 删除全局绑定（del 语句），返回是否真的删掉了
    bool delGlobal(const std::string& k) {
        const uint32_t uid = internUid(k);
        std::lock_guard<std::mutex> lk(mu);
        return globals.erase(uid);
    }
};

struct CellObj : Obj {
    static const ObjType TYPE = ObjType::Cell;
    Value v;
    CellObj() : Obj(ObjType::Cell) {}
};

struct FuncObj : Obj {
    static const ObjType TYPE = ObjType::Func;
    const IRFunc* fn = nullptr;            // 字节码函数（可空）
    NativeFunction native;                 // 内建/原生函数
    std::string name;
    std::vector<Value> defaults;           // 默认值（尾部对齐）
    std::vector<Value> cells;              // 闭包 cell（Value 包装 CellObj）
    ModuleObj* module = nullptr;           // 定义所在模块
    const struct IRProgram* ownerProg = nullptr;  // 定义所在 IRProgram（跨 exec 调用需切换上下文）
    std::shared_ptr<const struct IRProgram> ownerProgRef;  // 持有程序，避免动态编译程序被释放
    // 反射元数据
    std::vector<std::string> paramNames;
    std::vector<std::string> paramAnnos;
    std::string returnAnno;
    std::string doc;
    std::vector<std::string> typeParams;
    // 轻量属性元表（@route / @inject / @serialize 等，编译期或加载期登记）
    std::unordered_map<std::string, Value> metaAttrs;
    // 原生函数附带的不透明状态（解析器组合子、动态代理处理器等扩展用）
    std::shared_ptr<void> data;
    // JIT 编译结果缓存（vm.cpp 的 execFrame 首次 resolve 成功后写入）：
    // 递归/闭包热路径每调用一次都要走 resolve，缓存后省掉一次 TLS/哈希查找。
    // 仅缓存正面结果（已编译的代码指针），JIT 关闭/不可编译时不会用到。
    void* jitEntry = nullptr;
    size_t jitSlots = 0;
    // IR 静态条件满足极简 JIT 调用（无 cell/闭包自由变量/异常表/泛型/vararg 等），
    // 在 tryExecJit 写入 jitEntry 时一并算出，免去每次调用逐个检查 IR 字段。
    bool jitSimple = false;
    // 扩展池化 JIT 帧（n_cells==0，允许 n_free 闭包自由变量或 excTable）；
    // 由独立 noinline 入口执行，不增加 jitSimple 极简热路径的任何指令。
    bool jitExt = false;
    size_t jitLiveStack = 0;    // 精确峰值栈深：极简帧归还池时只扫描这么多栈槽
    // 内建装箱类（Integer/Double/Boolean/String）的 __init__：只做
    // setAttr("value", arg)，构造快路径可直接内联而不必走 CallArgs/native 调用。
    bool boxInit = false;
    bool isNative() const { return !native; }
    FuncObj() : Obj(ObjType::Func) {}
};

struct ClassObj : Obj {
    static const ObjType TYPE = ObjType::Class;
    std::string name;
    // 强引用（析构时逐个 decref）：基类同样可能是局部类。
    // 类与基类之间若成环会互相持有（语言层面少见），此时泄漏可接受 —— 崩溃不可接受。
    std::vector<ClassObj*> bases;
    // 键是 internUid(名字)：实例方法解析在 LOAD_METHOD 里是「先查实例槽、
    // 未命中再查类」的第二跳，每次方法调用都要走一遍，字符串哈希在这里
    // 是纯浪费 —— 类一旦建好，方法集合基本不再变。
    std::unordered_map<uint32_t, Value> methods;   // 方法（函数）
    std::unordered_map<uint32_t, Value> attrs;     // 类属性
    bool isInterface = false;
    bool isEnum = false;
    bool isException = false;     // 内建/用户定义的异常类（可被 raise / except）
    bool builtinExc = false;      // 原生内建异常类（registerExceptionClasses 创建，可直接构造 ExceptionObj）
    bool isConcept = false;       // 概念（结构化类型）：满足方法集即视为实例
    std::string conceptMethods;   // 逗号分隔的方法名（isConcept 时有效）
    bool isBuiltin = false;       // 内建类型类对象（int/str/...）
    int builtinType = -1;         // ObjType（isBuiltin 时有效）
    std::vector<std::string> interfaces;              // 声明实现的接口
    std::string doc;
    std::vector<std::string> varAnnotsKeys;           // 类级注解（反射）
    std::vector<std::string> varAnnotsVals;
    // 轻量属性元表：类自身属性 + 类字段属性（字段名 → 属性名 → 值）
    std::unordered_map<std::string, Value> metaAttrs;
    std::unordered_map<std::string, std::unordered_map<std::string, Value>> fieldMetaAttrs;
    // ---- 反射/拆箱热路径缓存（惰性计算；成员增删时失效）----
    // boxScalar：拆箱后的标量 ObjType；-2 = 尚未计算，-1 = 非装箱类。
    // 装箱类运算（binaryOpValues / compareOpValues）每轮都要判断类是否装箱，
    // 原先每次构造 std::function 递归找祖先，缓存后是一次原子读。
    mutable std::atomic<int> boxScalar{-2};
    // opsMask：类层次里显式定义的运算符重载位图（按 overloadingMethod 的
    // 指令位）；0xFFFFFFFF = 尚未计算。没有自定义运算符的类（绝大多数，
    // 包括 class Box(Integer)）可直接跳过逐次 loadAttr 的 dunder 查找。
    mutable std::atomic<uint32_t> opsMask{0xFFFFFFFFu};
    // 构造热路径缓存：__init__ 解析一次（含基类链查找）。状态 0=未解析、
    // 1=已解析（ctorInit 可能为空或普通 __init__）、2=解析到内建装箱 __init__
    // （可直接 setAttr("value")，省掉 CallArgs 与一次 native 调用）。
    mutable Value ctorInit;
    mutable uint8_t ctorInitState = 0;
    // dirCache：dir(C)/dir(inst) 的类成员名排序去重结果（不含实例自身字段）。
    mutable std::shared_ptr<const std::vector<Value>> dirCache;      // dir(C)（共享不可变 StrObj）
    mutable std::shared_ptr<const std::vector<Value>> instDirCache;  // dir(inst) 的类侧部分
    ClassObj() : Obj(ObjType::Class) {}
    ~ClassObj() override;
    void addBase(ClassObj* b) { if (b) b->incref(); bases.push_back(b); }
    void invalidateMemberCaches() {
        opsMask.store(0xFFFFFFFFu, std::memory_order_relaxed);
        ctorInitState = 0;
        ctorInit = Value();
        std::atomic_store(&dirCache, std::shared_ptr<const std::vector<Value>>());
        std::atomic_store(&instDirCache, std::shared_ptr<const std::vector<Value>>());
    }
    void setMethod(const std::string& n, const Value& v) {
        methods[internUid(n)] = v;
        invalidateMemberCaches();
    }
    void setClassAttr(const std::string& n, const Value& v) {
        attrs[internUid(n)] = v;
        invalidateMemberCaches();
    }
    // 拆箱标量类型（ObjType 值），非装箱类返回 -1。
    int boxedScalarType() const;
    // 解析并缓存 __init__；若解析到内建装箱类的 __init__ 返回 true。
    bool resolveBoxCtor() const;
};

// ---------------------------------------------------------------- 实例布局（隐藏类）
// 实例的字段集合与顺序由 Shape 唯一决定：
//   · Shape 不可变，字段名 → 槽下标的映射一次算好、全进程共享
//   · 加字段 = 沿 Shape 的转移边换一个新 Shape（转移边按 (父 Shape, uid) 缓存）
//   · 删字段 = 重建一个不含该字段的 Shape（罕见，走内容 intern）
// 实例自身只有「Shape* + 值槽数组」，`obj.x` 落到一次数组下标。
//
// 不变量（重要）：实例的布局完全由它的 Shape 决定。任何字段增删都必须
// 经 shapeAddField / shapeRemoveField 换成新 Shape，绝不原地改字段集合——
// 否则同名不同布局的实例会共用 Shape，属性读写错位。
struct Shape {
    std::vector<uint32_t> uids;                  // 槽 i 的字段名 id
    std::unordered_map<uint32_t, uint32_t> idx;  // uid → 槽下标
    // 形状级缓存（形状不可变，构造时算好）：
    //   valueSlot：字段 "value" 的槽下标（-1 = 没有），装箱类拆箱每次都要问，
    //              原先走 thread_local IC 的哈希查找，这里 O(1) 直取；
    //   opsMask：字段名里出现 __add__/__eq__/... 的位图（位定义同 ClassObj），
    //            二元运算判断「实例自身是否有同名 dunder 字段」时不再逐次查找。
    int32_t valueSlot = -1;
    uint32_t opsMask = 0;
    int32_t find(uint32_t uid) const {
        auto it = idx.find(uid);
        return it == idx.end() ? -1 : (int32_t)it->second;
    }
    size_t size() const { return uids.size(); }
};

Shape* emptyShape();                                   // 零字段的根 Shape（单例）
// 返回带 uid 的 Shape；slotOut 收到该字段的槽下标。已存在则原样返回 base。
Shape* shapeAddField(Shape* base, uint32_t uid, int32_t& slotOut);
// 返回去掉 uid 的 Shape；removedOut 收到被删字段原来的槽下标（-1 = 本来没有）
Shape* shapeRemoveField(Shape* base, uint32_t uid, int32_t& removedOut);

struct InstanceObj : Obj {
    static const ObjType TYPE = ObjType::Instance;
    // 强引用（由 setClass 维护 incref/decref）：类可能是函数内定义的局部类，
    // 函数返回实例之后类对象就没有别的持有者了。若这里只存裸指针，
    // 类被回收后实例的方法查找/属性访问全部悬垂（UAF）。
    ClassObj* cls = nullptr;
    Shape* shape = nullptr;
    std::vector<Value> slots;   // 与 shape->uids 严格平行
    // 原生包装对象（如 buildgraph Graph/Node、cordis Context）的内核数据。
    // 原先为了携带 std::shared_ptr 要在实例属性里挂一个标记用 dummy FuncObj，
    // 每建一个包装对象多一次 ~200B 的堆分配；直接放在实例上既省分配也省一次
    // setAttr。普通脚本实例保持 nullptr（只占一个指针槽大小）。
    std::shared_ptr<void> nativeData;

    InstanceObj() : Obj(ObjType::Instance), shape(emptyShape()) {}
    ~InstanceObj() override;
    // 唯一正确的赋值入口：接管 c 的一份**新**引用（内部自行 incref）
    void setClass(ClassObj* c);

    // ---- 字段访问（热路径，uid 由调用方预计算）----
    Value* attr(uint32_t uid);                    // 不存在返回 nullptr
    bool setAttr(uint32_t uid, const Value& v);   // true = 新增了字段
    bool delAttrField(uint32_t uid);
    size_t attrCount() const { return shape->size(); }

    // 慢路径便捷接口（内部 intern 一次）
    Value* findAttr(const std::string& n) { return attr(internUid(n)); }
};

struct BoundMethodObj : Obj {
    static const ObjType TYPE = ObjType::BoundMethod;
    Value self;
    Value func;
    BoundMethodObj() : Obj(ObjType::BoundMethod) {}
};

struct GeneratorObj : Obj {
    static const ObjType TYPE = ObjType::Generator;
    // 持有函数对象的强引用：生成器表达式（如 sum(x for x in y)）里的函数对象
    // 是 MAKE_FUNCTION 产生的临时值，CALL 之后栈上引用就没了；若只存裸指针，
    // 生成器还没迭代完函数对象就被回收 → 悬垂崩溃。
    Value fnRef;
    FuncObj* fn = nullptr;
    bool started = false;
    bool done = false;
    // 挂起的帧状态
    std::vector<Value> locals;
    std::vector<Value> cells;
    std::vector<Value> derefs;
    std::vector<Value> stack;
    size_t ip = 0;
    // 挂起期间保留的异常处理状态（try/except 里 yield 时必须延续）
    std::vector<std::pair<uint32_t, uint32_t>> tryStack;
    Value curExc;
    ModuleObj* module = nullptr;
    // 挂起期间保留的未执行 defer（生成器结束/异常时按 LIFO 执行）
    std::vector<std::pair<Value, CallArgs>> defers;
    GeneratorObj() : Obj(ObjType::Generator) {}
};

// 迭代器
struct IteratorObj : Obj {
    static const ObjType TYPE = ObjType::Iterator;
    enum Kind { ListIt, StrIt, DictIt, SetIt, RangeIt, GenIt, MapIt, FilterIt,
                ZipIt, EnumIt, ReversedIt, CustomIt, ChanIt } kind = ListIt;
    //源数据
    Value src;                 // list/str/dict/set/range/generator/自定义
    size_t index = 0;
    // 创建迭代器时容器的元素个数。dict/set 迭代期间若长度变化，
    // 按 Python 语义报 RuntimeError（原来只是下标错位：漏掉元素、
    // 重复元素，甚至「安静地」少遍历几轮）。
    size_t snapSize = SIZE_MAX;
    // map/filter
    Value mapFunc;
    Value zipOther;
    int64_t enumStart = 0;
    IteratorObj(Kind k) : Obj(ObjType::Iterator), kind(k) {}
    IteratorObj() : Obj(ObjType::Iterator) {}
};

struct FileObj : Obj {
    static const ObjType TYPE = ObjType::File;
    FILE* fp = nullptr;
    std::string path;
    std::string mode;
    bool closed = false;
    bool owned = true;
    FileObj() : Obj(ObjType::File) {}
    ~FileObj() override {
        if (fp && owned && !closed) fclose(fp);
    }
};

struct ExceptionObj : Obj {
    static const ObjType TYPE = ObjType::ExceptionObj;
    std::string type;      // 如 "AssertionError" / "TypeError"
    std::string message;
    ExceptionObj(std::string t, std::string m)
        : Obj(ObjType::ExceptionObj), type(std::move(t)), message(std::move(m)) {}
};

// x-lang 级异常在 C++ 侧的载体：raise/RERAISE 抛出它，VM 每层帧捕获后
// 查异常表决定「就地跳转到 handler」还是「继续向外层帧传播」。

// ---------------------------------------------------------------- 异常支持
// 内建异常类层次表：类型名 → 父类型名（"" 表示根）
const char* exceptionParent(const std::string& type);
bool isBuiltinExceptionName(const std::string& name);
// 类型名 → 由内到外的继承链（含自身）
std::vector<std::string> exceptionChainOf(const std::string& type);
// 任意异常值（ExceptionObj / 异常类实例 / 异常类）→ 继承链
std::vector<std::string> excTypeChain(const Value& exc);
// 是否为可抛出的异常值
bool isExceptionValue(const Value& v);
// 构造异常对象
Value makeException(const std::string& type, const std::string& msg);
// 异常匹配：except <want> 是否命中 exc
bool excTypeMatch(const Value& exc, const std::string& want);
// 异常 → 可读文本（"ValueError: 消息"）
std::string exceptionToString(const Value& exc);
// 注册内建异常类（Exception/ValueError/...）到全局
void registerExceptionClasses(VM& vm);

// 供 VM 抛出；继承 std::exception 让既有的 catch(...)/catch(std::exception&)
// 兜底路径也能拿到文本（不会 std::terminate）
struct RaisedException : std::exception {
    Value exc;
    std::string text;
    explicit RaisedException(Value e) : exc(std::move(e)), text(exceptionToString(exc)) {}
    const char* what() const noexcept override { return text.c_str(); }
};

struct TokenObj : Obj {
    static const ObjType TYPE = ObjType::Token;
    std::string type;      // "NAME" / "NUMBER" / ...
    std::string text;      // 原始文本
    std::string string;    // 解码后的字符串值（STRING）
    int line = 0, col = 0;
    bool isFloat = false;
    double floatVal = 0;
    int64_t intVal = 0;
    TokenObj() : Obj(ObjType::Token) {}
};

// AST 节点对象（ast 模块暴露给 .x）
struct AstNodeObj : Obj {
    static const ObjType TYPE = ObjType::AstNode;
    void* node = nullptr;               // ast::AST*
    std::shared_ptr<void> arena;        // 保活 arena（Parser 的 arena）
    std::string typeName;
    AstNodeObj() : Obj(ObjType::AstNode) {}
};

// 正则
struct PatternObj : Obj {
    static const ObjType TYPE = ObjType::Pattern;
    void* regex = nullptr;              // std::regex*
    std::string pattern;
    int flags = 0;                      // re.DOTALL(1) | re.IGNORECASE(2) | re.MULTILINE(4)
    std::vector<std::string> groupNames; // 命名组：groupNames[i] 对应第 i+1 组（空串=匿名）
    PatternObj() : Obj(ObjType::Pattern) {}
    ~PatternObj() override;
};

struct RegexMatchObj : Obj {
    static const ObjType TYPE = ObjType::RegexMatch;
    std::string subject;                // 原始 subject 持久副本
    std::vector<std::pair<bool, std::pair<size_t, size_t>>> spans; // 各组的 (matched, 起始, 长度)
    PatternObj* pattern = nullptr;
    RegexMatchObj() : Obj(ObjType::RegexMatch) {}
    ~RegexMatchObj() override;
};

// argparse
struct ArgSpec {
    std::string flags;       // "--name" 或 "-n, --name"
    std::string dest;
    std::string help;
    std::string type = "str";
    Value defaultValue;
    bool hasDefault = false;
    bool isPositional = false;
    bool isFlag = false;     // store_true
    bool required = false;
    std::string choices;     // 逗号分隔（可选）
};

struct ArgParserObj : Obj {
    static const ObjType TYPE = ObjType::ArgParser;
    std::string prog;
    std::string description;
    std::vector<ArgSpec> specs;
    ArgParserObj() : Obj(ObjType::ArgParser) {}
};

struct ArgNamespaceObj : Obj {
    static const ObjType TYPE = ObjType::ArgNamespace;
    std::unordered_map<std::string, Value> attrs;
    ArgNamespaceObj() : Obj(ObjType::ArgNamespace) {}
};

// 通道（Go 风格 chan）
struct ChanObj : Obj {
    static const ObjType TYPE = ObjType::Channel;
    std::deque<Value> buf;
    size_t capacity = 0;      // 0 = 无缓冲（同步通道）
    // 无缓冲通道的「在途槽」容量：1。
    // 原先无缓冲通道要求「先有接收者在等待」才允许入队（waitingRecv 计数），
    // 结果是 select 永远无法与阻塞发送方握手 —— select 只做非阻塞 tryRecv，
    // 不会登记 waitingRecv，于是"select 等接收 + 对端 send 阻塞"双双挂死。
    // 现在统一为「在途槽 1，发送方等对端取走才返回」：发送方依然是同步的
    // （未被取走就不返回），而接收方（含 select）只需看槽里有没有值。
    static constexpr size_t inflightCap(size_t cap) { return cap == 0 ? 1 : cap; }
    bool closed = false;
    std::mutex mu;
    std::condition_variable cv;
    explicit ChanObj(size_t cap) : Obj(ObjType::Channel), capacity(cap) {}
    void send(VM& vm, const Value& v);       // 阻塞
    bool recv(VM& vm, Value& out);           // false = 已关闭且空
    bool trySend(const Value& v);            // 非阻塞
    bool tryRecv(Value& out);                // 非阻塞
};

// 通道活动的进程级「代数」计数器（见 obj.cpp）。select 用它做真正的等待，
// 取代原来的 1ms 轮询：任何通道状态变化自增代数并唤醒等待者。
void chanBumpSeq();
uint64_t chanSeq();
void chanWaitChange(uint64_t snap);

// 同步原语：互斥锁，供 goroutine 保护共享可变状态。
// 使用 recursive_mutex 允许同一线程重入（例如嵌套的临界区）。
struct LockObj : Obj {
    static const ObjType TYPE = ObjType::Lock;
    std::recursive_mutex mu;
    // 持有者与重入层数。recursive_mutex 本身不记录 owner：
    // 对未持有的锁调 unlock 是未定义行为（glibc 下直接抛系统异常/静默破坏），
    // 双 release、跨线程 release 都能让进程失控。这里显式记账。
    std::mutex meta;
    std::thread::id owner{};
    int depth = 0;
    LockObj() : Obj(ObjType::Lock) {}
};

// random.Random(seed)：带独立状态的随机源。
// 模块级 random.xxx 共用一个默认实例，实例方法各用各的 —— 与 Python 语义一致
// （random.seed(1) 只影响模块级函数，不影响已创建的 Random 对象）。
struct RandomObj : Obj {
    static const ObjType TYPE = ObjType::Random;
    std::mt19937_64 eng;
    explicit RandomObj(uint64_t seed) : Obj(ObjType::Random), eng(seed) {}
};

// 结构化并发任务：go 返回的可 join 句柄
// 共享状态用 shared_ptr 持有，这样即使用户丢弃句柄，线程仍可安全完成，
// 不会出现 thread 对象析构时仍 joinable 导致的 std::terminate。
struct TaskState {
    std::mutex mu;
    std::condition_variable cv;
    // 原子：`t.done()` 的常见实现是「不持锁窥一眼」，而任务线程在锁内
    // 把它置 true。两者不在同一把锁下，普通 bool 是数据竞争（TSAN 报
    // vm.cpp:1224 写 / 1194 读）。改成 atomic 后加锁路径照旧正确，
    // 无锁窥视也合法。
    std::atomic<bool> done{false};
    Value result;                 // 任务返回值
    std::string error;            // 任务异常文本（空 = 无错误）
    Value exc;                    // 未捕获的 x-lang 异常（join 时原样重抛）
};

struct TaskObj : Obj {
    static const ObjType TYPE = ObjType::Task;
    std::shared_ptr<TaskState> state;
    std::thread thread;
    explicit TaskObj(std::shared_ptr<TaskState> s)
        : Obj(ObjType::Task), state(std::move(s)) {}
    ~TaskObj() override {
        // 句柄被丢弃时分离线程；共享状态由 shared_ptr 维持，线程完成仍安全
        if (thread.joinable()) thread.detach();
    }
    bool done() const {
        // acquire 读：一旦看到 true，任务线程在置位前写入的 result/error/exc
        // 均已可见。无需抢 state->mu（原来每次 t.done() 都要锁一次）。
        return state->done.load(std::memory_order_acquire);
    }
    // 等待完成并返回结果；子线程的错误在调用线程重新抛出
    Value join();
};

// compile() 产生的代码对象
struct CodeObj : Obj {
    static const ObjType TYPE = ObjType::Code;
    std::shared_ptr<struct IRProgram> prog;
    uint32_t funcIdx = 0;
    std::string filename;
    std::string mode;      // "exec" / "eval" / "single"
    CodeObj() : Obj(ObjType::Code) {}
};

// ---------------------------------------------------------------- 公共辅助
std::string typeNameOf(const Value& v);              // 类型名（"int"/"str"/"list"...）
std::string reprValue(const Value& v);               // repr
std::string strValue(const Value& v);                // str
bool equalValue(const Value& a, const Value& b);
uint64_t hashValue(const Value& v);
bool truthy(const Value& v);

// 对象方法查找（含内建类型方法表、类方法绑定）
bool lookupMethod(VM& vm, const Value& obj, const std::string& name, Value& out);
// 属性读取（LOAD_ATTR 共用）
// methodSelf != nullptr 时，表示调用方是"方法调用"语义（LOAD_METHOD）：
// 命中类的实例方法时直接回传 (函数对象, self)，**不分配 BoundMethodObj**。
// 否则（默认 nullptr）回传绑定好的 BoundMethod 对象。
// uid 是名字的全局 id（见 internUid）；传 UINT32_MAX 表示"调用方没预计算"，
// 函数内部会 intern 一次。热路径（VM::opLoadAttr 等）总是传预计算值。
bool loadAttr(VM& vm, const Value& obj, const std::string& name, Value& out,
              Value* methodSelf = nullptr, uint32_t uid = 0xFFFFFFFFu,
              bool allowDelegate = true);
// 属性写入
void storeAttr(VM& vm, const Value& obj, const std::string& name, const Value& v,
               uint32_t uid = 0xFFFFFFFFu);
// 属性删除（del obj.attr）
void delAttr(VM& vm, const Value& obj, const std::string& name,
             uint32_t uid = 0xFFFFFFFFu);
// dir() 支持：返回新 ListObj（成员名字符串共享不可变的 StrObj 缓存）
Value makeDirList(const Value& v);

// 内建类型方法表
const std::unordered_map<std::string, NativeMethod>& strMethods();
const std::unordered_map<std::string, NativeMethod>& listMethods();
const std::unordered_map<std::string, NativeMethod>& dictMethods();
const std::unordered_map<std::string, NativeMethod>& setMethods();
const std::unordered_map<std::string, NativeMethod>& tupleMethods();
const std::unordered_map<std::string, NativeMethod>& funcMethods();
const std::unordered_map<std::string, NativeMethod>& genMethods();
const std::unordered_map<std::string, NativeMethod>& fileMethods();
const std::unordered_map<std::string, NativeMethod>& objMethods();     // Object 字面量/通用实例
const std::unordered_map<std::string, NativeMethod>& moduleMethods();
const std::unordered_map<std::string, NativeMethod>& intMethods();
const std::unordered_map<std::string, NativeMethod>& floatMethods();

const std::unordered_map<std::string, NativeMethod>* methodsForType(ObjType t);

// 按「类型 + 名字 id」直接取内建方法，等价于 methodsForType(t)->find(name)，
// 但免掉每次给方法名算一遍字符串哈希（采样里 list.append 的这次查找占 5%）。
// 名字 id 由 internUid 保证与字符串一一对应，调用方只要手里有 uid 就能用。
const NativeMethod* methodByUid(ObjType t, uint32_t uid);

// 创建字符串对象（带驻留不必要）
StrObj* makeStr(const std::string& s);

// 下标/切片
bool getIndex(VM& vm, const Value& container, const Value& idx, Value& out);
void setIndex(VM& vm, const Value& container, const Value& idx, const Value& v);
// 下标删除（del obj[idx]）
void delIndex(VM& vm, const Value& container, const Value& idx);
// 二元运算 / 比较（op 为指令码 OP_BINARY_* / OP_COMPARE_*）
bool binaryOpValues(int op, const Value& a, const Value& b, Value& out, VM& vm);
bool compareOpValues(int op, const Value& a, const Value& b, Value& out, VM& vm);
// 内建类型类对象（单例）
class ClassObj;
Value builtinTypeClass(ObjType t);   // 内建类型类对象（单例，返回持有引用的 Value）
// 编译期诊断辅助：内建类型名 → ObjType 编号（-1 表示不是内建类型名）；
// 内建类型是否已声明同名方法（含标量方法表）。
int builtinTypeIdByName(const std::string& name);
bool builtinTypeHasMethod(int builtinType, const std::string& name);
// 类型描述检查（as/satisfies/instanceof 运行时）
bool typeCheckDesc(VM& vm, const std::string& desc, const Value& v);
// 沿类层次查方法（只查 methods，不绑定、不构造 BoundMethod）；找到返回 true。
bool findClassMethodUid(ClassObj* c, uint32_t uid, Value& out);
// isinstance 核心判定（支持元组、object 根类、概念、异常、装箱标量、接口）；
// 非法第二参数抛 RuntimeError（与内建 isinstance 文案一致）。
bool isInstanceValue(VM& vm, const Value& obj, const Value& clsV);
// issubclass 核心判定（第一个参数必须是类；第二个参数支持类/元组/object）；
// 非法参数抛与内建 issubclass 一致的 RuntimeError。
bool isSubclassValue(VM& vm, const Value& cV, const Value& tV);
// 运算符重载魔术方法名（OP_BINARY_ADD → "__add__" 等）
const char* overloadingMethod(int op);
uint32_t overloadingMethodUid(int op);   // 同上，但返回名字 id（热路径用）
// 按 flags（re.DOTALL/IGNORECASE/MULTILINE）编译正则；失败抛 RuntimeError("re.error: ...")
void* compileRegexWithFlags(const std::string& pat, int flags);
std::vector<std::string> extractRegexGroupNames(const std::string& pat);

// 正则命中：组 0 为整体匹配，组 1..n 为捕获组，均为在原始 subject 中的绝对 (起始, 长度)
struct RegexHit {
    std::vector<std::pair<bool, std::pair<size_t, size_t>>> groups;
};
// mode: 0=search(首命中), 1=match(锚定开头), 2=fullmatch(整串), 3=findall(全部命中)
std::vector<RegexHit> regexFindAll(PatternObj* p, const std::string& subj, int mode);
// findall 的单项结果（单组取该组、多组取元组、无组取整体）
Value regexFindallItem(const RegexHit& h, const std::string& subj);
// sub 替换模板展开（\1..\9 与 $1..$9）
std::string expandRegexReplacement(const std::string& repl, const RegexHit& h, const std::string& subj);

// 正则匹配创建（subject 与各组绝对偏移存入对象，失败返回 None）
// mode: 0=search, 1=match(锚定开头), 2=fullmatch
Value makeRegexMatch(PatternObj* p, const std::string& subj, int mode = 0);
// 迭代
bool iterNext(VM& vm, const Value& iter, Value& out, bool& hasValue);
Value makeIterator(VM& vm, const Value& v);
// 把 str / bytearray / bytes / 整数可迭代对象追加到字节向量（bytearray() / extend 共用）
void appendBytesFrom(VM& vm, std::vector<uint8_t>& out, const Value& src, const char* who);

} // namespace lax
