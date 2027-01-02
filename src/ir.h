// ir.h - x-lang 字节码 IR：指令集定义、程序结构、二进制序列化
#pragma once
#include "common.h"

namespace lax {

// ---------------------------------------------------------------- 指令集
enum Op : uint8_t {
    OP_NOP = 0,
    OP_POP,
    OP_DUP,
    OP_DUP2,

    OP_PUSH_CONST,        // u32 const_idx

    OP_LOAD_LOCAL,        // u16 slot
    OP_STORE_LOCAL,       // u16 slot
    OP_LOAD_CELL,         // u16 idx   （本函数定义的 cell）
    OP_STORE_CELL,        // u16 idx
    OP_LOAD_DEREF,        // u16 idx   （继承的外层 cell）
    OP_STORE_DEREF,       // u16 idx
    OP_LOAD_GLOBAL,       // u32 name_idx
    OP_STORE_GLOBAL,      // u32 name_idx

    OP_LOAD_ATTR,         // u32 name_idx
    OP_STORE_ATTR,        // u32 name_idx
    OP_LOAD_METHOD,       // u32 name_idx
    OP_LOAD_INDEX,
    OP_STORE_INDEX,

    OP_CALL,              // u16 npos, u16 nkw, nkw*u32 kw_name_idx
    OP_CALL_METHOD,       // u16 npos, u16 nkw, nkw*u32 kw_name_idx
    OP_CALL_EXPAND,       // u16 n_fixed, u16 nkw, nkw*u32 kw_name_idx（栈: func, fixed..., iterable, kw...）
    OP_MAKE_FUNCTION,     // u32 func_idx, u16 n_defaults, u16 n_free, n_free*u32 name_idx
    OP_MAKE_CLASS,        // u32 class_idx, u16 n_bases, u16 n_free, n_free*u32 name_idx（栈: bases...）
    OP_MAKE_INTERFACE,    // u32 class_idx, u16 n_free, n_free*u32 name_idx

    OP_BUILD_LIST,        // u16 n
    OP_BUILD_TUPLE,       // u16 n
    OP_BUILD_SET,         // u16 n
    OP_BUILD_DICT,        // u16 n
    OP_BUILD_OBJECT,      // u16 n, n*u32 name_idx（对象字面量）
    OP_BUILD_SLICE,       // u8 flags(bit0 lower, bit1 upper, bit2 step)
    OP_UNPACK_SEQUENCE,   // u16 n

    OP_JUMP,              // i32 rel
    OP_JUMP_IF_FALSE,     // i32 rel
    OP_JUMP_IF_TRUE,      // i32 rel
    OP_JUMP_IF_FALSE_OR_POP,  // i32 rel
    OP_JUMP_IF_TRUE_OR_POP,   // i32 rel

    OP_BINARY_ADD, OP_BINARY_SUB, OP_BINARY_MUL, OP_BINARY_DIV,
    OP_BINARY_MOD, OP_BINARY_POW, OP_BINARY_FLOORDIV,
    OP_BINARY_LSHIFT, OP_BINARY_RSHIFT,
    OP_BINARY_BAND, OP_BINARY_BOR, OP_BINARY_BXOR,
    OP_UNARY_NEG, OP_UNARY_POS, OP_UNARY_NOT, OP_UNARY_INVERT,

    OP_COMPARE_EQ, OP_COMPARE_NE, OP_COMPARE_LT, OP_COMPARE_LE,
    OP_COMPARE_GT, OP_COMPARE_GE, OP_COMPARE_IS, OP_COMPARE_IS_NOT,
    OP_COMPARE_IN, OP_COMPARE_NOT_IN,

    OP_GET_ITER,
    OP_FOR_ITER,          // i32 rel（耗尽时跳转）
    OP_RETURN,
    OP_YIELD,
    OP_ASSERT,            // u8 has_msg
    OP_IMPORT_MODULE,     // u32 module_idx（push 模块对象）
    OP_IMPORT_ATTR,       // u32 name_idx（栈顶模块 → push 属性）
    OP_LOAD_LOCALS,       // 当前帧 locals → dict（反射）
    // ---- 新特性指令 ----
    OP_TYPE_CHECK,        // u32 descIdx, u8 mode(0=as,1=satisfies,2=instanceof)
    OP_NON_NULL,          // 非空断言 x!
    OP_TYPEOF,            // typeof x → 类型对象
    OP_CHAN_SEND,         // ch <- v
    OP_CHAN_RECV,         // <-ch
    OP_CHAN_TRY_RECV,     // select 用：非阻塞接收（成功压值+true，失败压 false）
    OP_CHAN_TRY_SEND,     // select 用：非阻塞发送
    OP_GO,                // go call（异步执行）
    OP_DEFER,             // 压入帧 defer 列表
    OP_AWAIT,             // await（协程驱动）
    // ---- 异常处理 ----
    OP_PUSH_TRY,          // u32 handler_idx（压入活动异常处理器）
    OP_POP_TRY,           // 弹出活动异常处理器
    OP_RAISE,             // 抛出栈顶 ExceptionObj
    OP_RERAISE,           // 重新抛出当前异常
    // ---- 删除语句 ----
    OP_DELETE_NAME,       // u32 name_idx（删除全局绑定）
    OP_DELETE_ATTR,       // u32 name_idx（栈: obj）
    OP_DELETE_INDEX,      // （栈: container, idx）
    OP_DELETE_LOCAL,      // u16 slot（del 局部变量：置为未绑定哨兵；追加在末尾以保持旧字节码编号兼容）
    OP_RESET_CELL,        // u16 idx（新建空 CellObj 存入 cell 槽，供推导式每轮迭代独立 cell）
    OP_HALT,              // 主程序结束
    OP_MAKE_CONCEPT,      // u32 name_idx, u32 methods_const_idx（压入概念类型对象）
    OP_IMPORT_STAR,       // u32 module_idx（from m import *：按模块 __all__/公开名拷入当前模块）
    OP_EXC_MATCH,         // （栈: exc, cls → bool）except 子句类型匹配，等价 isinstance(exc, cls)
    // 属性元表登记：u8 kind(0=对象/类, 1=类字段), u16 n
    // 栈: target, [field_name if kind==1], name1, value1, ..., nameN, valueN
    OP_SET_ATTRS,
    // UFCS 方法槽优先：u32 name_idx（栈: obj → func, self/obj）
    // 命中方法（类方法 / 扩展槽 / 内建方法）按方法调用；否则回退到全局同名函数，obj 作为首参
    OP_LOAD_METHOD_SOFT,
    // 选择性 import：u32 name_idx, u8 kind（栈: module → 校验种类后的属性值）
    OP_IMPORT_KIND,
    // 选择性通配 import（import kind mod.*）：栈: module → 按种类过滤拷入全部公开符号
    OP_IMPORT_KIND_STAR,
    OP__COUNT
};

// 指令格式描述（反汇编 / JIT 用）
struct OpInfo {
    const char* name;
    const char* fmt;   // 操作数格式串："none" "u16" "u32" "i32" "u32,u16,u16,var-u32" 等
};
const OpInfo& opInfo(uint8_t op);

// 解码结果
struct DecodedInsn {
    uint8_t op;
    size_t length;         // 指令总字节数（含操作数）
    // 常用操作数
    uint32_t u32a = 0, u32b = 0;
    uint16_t u16a = 0, u16b = 0;
    int32_t i32a = 0;
    uint8_t u8a = 0;
    std::vector<uint32_t> varU32;   // 变长 u32 操作数
};

// 解码一条指令（code 为字节流，ip 为偏移）
DecodedInsn decodeInsn(const uint8_t* code, size_t size, size_t ip);
const char* opName(uint8_t op);

// ---------------------------------------------------------------- IR 数据结构
enum IRConstType : uint8_t { KC_NONE = 0, KC_BOOL, KC_INT, KC_FLOAT, KC_STR };

struct IRConst {
    uint8_t type = KC_NONE;
    union { bool b; int64_t i; double d; };
    std::string s;
    IRConst() : b(false) {}
};

// 函数标志
enum FuncFlags : uint8_t {
    FF_GENERATOR = 1 << 0,
    FF_METHOD = 1 << 1,       // 类方法（第一个参数为 self）
    FF_LAMBDA = 1 << 2,
    FF_MODULE = 1 << 3,       // 模块入口（顶层代码）
    FF_CLASSBODY = 1 << 4,    // 类体执行函数
    FF_VARARG = 1 << 5,       // 最后一个参数是 *args
    FF_KWARGS = 1 << 6,       // 最后一个参数是 **kwargs
    FF_KWONLY = 1 << 7,       // 存在仅关键字参数（kwonlyStart 标记起始 slot）
};

// 异常处理器表项：描述 try 体覆盖的字节码区间及对应 handler
struct ExcHandlerEntry {
    uint32_t start = 0;       // try 体起始 ip（含）
    uint32_t end = 0;         // try 体结束 ip（不含）
    uint32_t target = 0;      // handler 代码起始 ip
    uint32_t typeIdx = UINT32_MAX;  // 类型名的 name 索引；UINT32_MAX = 裸 except
};

// 位置表项：一条字节码指令对应的源码范围（行/列/结束位置，均 1-based，列按码点计）。
// 与 --disasm、运行时回溯、sourcemap 共用同一套位置模型。
struct IRPos {
    uint32_t ip = 0;
    uint32_t line = 0;
    uint32_t col = 0;
    uint32_t endLine = 0;
    uint32_t endCol = 0;
};

struct IRFunc {
    std::string name;
    uint32_t name_idx = UINT32_MAX;
    uint8_t flags = 0;
    uint16_t n_params = 0;
    uint16_t n_locals = 0;      // 帧大小（含参数）
    uint16_t n_cells = 0;       // 本函数定义的 cell 数
    uint16_t n_free = 0;        // 继承的自由变量数
    std::vector<uint32_t> free_names;  // 自由变量名索引（n_free 项）
    std::vector<uint32_t> cell_names;  // 本函数 cell 变量名索引（n_cells 项）
    std::vector<uint32_t> local_names; // 每个 slot 的名字索引（n_locals 项，UINT32_MAX=隐藏临时）
    std::vector<uint8_t> code;
    // 反射元数据
    std::vector<uint32_t> param_anno_idx;   // 参数注解（字符串常量索引，UINT32_MAX 无）
    uint32_t return_anno_idx = UINT32_MAX;
    uint32_t doc_idx = UINT32_MAX;          // 文档字符串（常量索引）
    std::vector<std::string> type_params;   // 泛型参数名
    std::vector<uint32_t> default_idx;      // 默认值相关（预留）
    int line = 0;
    // 位置表：仅在 (line, col) 变化时记录；ip 单调递增，查找时二分即可。
    std::vector<IRPos> lineTable;
    std::vector<ExcHandlerEntry> excTable;   // 异常处理器表
    uint16_t kwonlyStart = 0;  // 仅关键字参数的起始 slot（0 = 无；配合 FF_KWONLY）
};

// 类标志
enum ClassFlags : uint8_t {
    CF_INTERFACE = 1 << 0,
    CF_ENUM = 1 << 1,
};

// 导出面种类（import 2 的 export.e 元数据，见 docs/api/XEN.md）
enum ExportKind : uint8_t {
    EXK_ANY = 0,     // 普通绑定（import / 杂项）
    EXK_FUNC = 1,    // 函数
    EXK_CLASS = 2,   // 类
    EXK_IFACE = 3,   // 接口（interface）
    EXK_BOX = 4,     // 装箱类型（boxing）
    EXK_CONST = 5,   // 常量（模块级赋值）
};

struct IRClass {
    std::string name;
    uint32_t name_idx = UINT32_MAX;
    uint32_t body_func = 0;      // 类体函数索引
    uint8_t flags = 0;
    std::vector<uint32_t> base_expr_hints;   // 预留
    std::vector<std::string> interfaces;     // 实现的接口名（反射）
    std::vector<std::pair<uint32_t, uint32_t>> varAnnots;  // 类级变量注解 (name_idx -> const_idx)
    uint32_t doc_idx = UINT32_MAX;           // 文档字符串
    int line = 0;
};

// 模块表项（import 处理结果）
enum IRModuleKind : uint8_t { IRMOD_BUILTIN = 0, IRMOD_FILE = 1 };
struct IRModuleEntry {
    std::string name;        // 模块名（如 "os" / "a.b"）
    uint8_t kind = IRMOD_BUILTIN;
    uint32_t func_idx = 0;   // file 模块入口函数
    std::string path;        // file 模块的源码路径（供 __file__ 使用）
};

// 完整程序
struct IRProgram {
    std::vector<IRConst> consts;
    std::vector<std::string> names;      // 名字池
    // 与 names 平行的全局名字 id（进程内唯一的小整数，见 obj.h internUid）。
    // 属性访问的热路径只需要这个 id —— 不必每次重算字符串哈希。
    std::vector<uint32_t> nameIds;
    // 字符串常量对象缓存（元素是 StrObj*，这里用 void* 以免 ir.h 依赖 obj.h）。
    // 由 VM::run 一次性初始化成 consts.size() 个空槽，之后只在槽内做发布，
    // 不改变 vector 本身 —— 所以 goroutine 并发读也安全。
    mutable std::vector<void*> strCache;
    std::vector<IRFunc> funcs;
    std::vector<IRClass> classes;
    std::vector<IRModuleEntry> modules;
    uint32_t main_func = 0;
    std::string source_name;             // 主文件名
    uint32_t flags = 0;
    std::vector<std::pair<uint32_t, uint32_t>> moduleVarAnnots;  // 模块级变量注解
    // 内嵌扩展（name + .so 字节）——build --ext 时填充
    std::vector<std::pair<std::string, std::vector<uint8_t>>> extensions;
    // 概念注册（ConceptDef）：名 → 方法列表
    std::vector<std::pair<std::string, std::string>> concepts;

    // ---- IR 版本 4：包机制（xen）----
    // 导出面（export.x 编译产物）：(名字, ExportKind)。
    // export.e 的顶层绑定即模块导出；这里记录名字与种类供工具/meta.json 使用。
    std::vector<std::pair<std::string, uint8_t>> exports;
    // 项目注册表种子（x.json 的 registry 段，xen build 编译期焊进二进制）。
    // 形如 JSON 对象：{ "path\\to\\key": {"name": value, ...}, ... }
    std::string registrySeed;
    // 所属包标识（xen pack 填写；普通构建为空）
    std::string pkgName, pkgVersion;
    // 内嵌依赖包：包名 → export.e 字节。xen build 把已安装依赖焊进单文件产物，
    // 运行时 import 先查这里，再查磁盘（~/.x/module/<名>/export.e）。
    std::vector<std::pair<std::string, std::vector<uint8_t>>> embeddedPkgs;

    // 编译期去重索引。
    // addConst / addName 原来是线性扫描，大程序里「每个常量 × 已有常量数」
    // 是 O(n²)：几万个字符串常量就能让编译时间爆炸。这里按类型分表，
    // 并用「已索引数量」做失效标记 —— 反序列化后容器被填满但索引为空，
    // 第一次 add 时自动重建（idxXxxCount != 实际大小）。
    mutable std::unordered_map<std::string, uint32_t> nameIndex;
    mutable std::unordered_map<int64_t, uint32_t> constInt;
    mutable std::unordered_map<uint64_t, uint32_t> constFloat;   // double 位模式
    mutable std::unordered_map<std::string, uint32_t> constStr;
    mutable int32_t constBool[2] = {-1, -1};
    mutable int32_t constNone = -1;
    mutable size_t idxNameCount = (size_t)-1;
    mutable size_t idxConstCount = (size_t)-1;

    // 查找/创建
    void rebuildConstIndex() const;          // 索引失效时重建
    uint32_t addConst(const IRConst& c);     // 去重
    uint32_t addName(const std::string& n);
    void finalizeNameIds();                  // 反序列化后补齐 nameIds
    uint32_t addFunc(IRFunc f);
};

// ---------------------------------------------------------------- 序列化
// 格式: magic(6) "LAXIR\0" | u16 version | sections...
// 每个 section: u8 tag | u32 size | payload
std::vector<uint8_t> serializeIR(const IRProgram& p);
IRProgram deserializeIR(const std::vector<uint8_t>& bytes);

// 反汇编（lax ast --disasm / 调试）
std::string disassemble(const IRProgram& p);

} // namespace lax
