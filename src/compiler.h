// compiler.h - x-lang 编译器：AST → 字节码 IR（作用域/闭包分析、import、优化）
#pragma once
#include "common.h"
#include "ast.h"
#include "parser.h"
#include "ir.h"

namespace lax {

struct CompileOptions {
    std::vector<std::string> searchDirs;     // import 文件模块查找目录
    bool optimize = true;
    bool foldConstants = true;
    // export.x 严格模式（import 2）：顶层导出名重复直接报错，
    // 导出面记入 IRProgram::exports
    bool exportMode = false;
    // 编译期间读过的源码文件（调用方提供，供 .e 缓存做指纹）；可空
    std::vector<std::string>* sourceLog = nullptr;
    // 读取模块文件（默认用文件系统）
    std::function<std::string(const std::string& path)> readFile;
    // 模块源码缓存（path -> 已编译函数 idx），防循环 import
    std::unordered_map<std::string, uint32_t> moduleCache;
    // 模块名 -> 已注册
    std::unordered_map<std::string, uint32_t> moduleNameCache;
};

// 内置模块名单（编译期与运行时共用）
bool isBuiltinModuleName(const std::string& name);

class Compiler {
public:
    explicit Compiler(CompileOptions opts = {});

    // 编译源码字符串（独立程序）
    IRProgram compileSource(const std::string& src, const std::string& sourceName);
    // 编译文件
    IRProgram compileFile(const std::string& path);

private:
    // ---------- 作用域 ----------
    enum class VarKind { Local, Cell, Free, Global, Builtin };
    struct VarInfo {
        VarKind kind = VarKind::Local;
        int index = -1;
    };
    struct Scope {
        enum class Kind { Module, Function, Class } kind = Kind::Function;
        Scope* parent = nullptr;            // 词法父作用域（方法跳过类）
        std::unordered_map<std::string, VarInfo> vars;
        std::unordered_set<std::string> reads;
        std::unordered_set<std::string> globalDecl;
        std::unordered_set<std::string> nonlocalDecl;
        std::vector<std::string> cellvars;  // 本作用域定义的 cell
        std::vector<std::string> freevars;  // 继承的自由变量
        std::vector<std::string> params;
        int n_slots = 0;                    // local slot 分配计数（含参数）
        bool isGenerator = false;

        int allocSlot() { return n_slots++; }
    };

    // 函数上下文（AST 嵌套 ↔ 作用域嵌套）
    struct FnCtx {
        ast::AST* node = nullptr;           // Module / FunctionDef / Lambda / ClassDef
        Scope* scope = nullptr;
        FnCtx* parent = nullptr;
        FnCtx* parentScopeCtx = nullptr;    // 作用域级父（方法跳过类体）
        bool isModule = false, isClassBody = false, isGenerator = false;
        std::vector<FnCtx*> children;
        uint32_t irIdx = 0;                 // IRFunc 索引
        uint32_t classIdx = UINT32_MAX;     // ClassDef → IRClass 索引
        std::string name;
        int line = 0;
    };

    // ---------- 代码生成状态 ----------
    struct LoopCtx {
        std::vector<size_t> breakJumps;
        std::vector<size_t> continueJumps;
        size_t continueTarget = 0;
        std::string label;    // 标签（break label 用）
        // for 循环在栈上留一个迭代器；break 出去必须先弹掉它，
        // 否则外层循环的 FOR_ITER 会拿到内层泄漏的迭代器（见 genStmt Break）
        bool isFor = false;
    };

    struct Gen {
        FnCtx* ctx = nullptr;
        Scope* scope = nullptr;
        std::vector<uint8_t> code;
        std::vector<std::pair<size_t, size_t>> patches;  // 操作数位置 -> 目标位置
        std::vector<LoopCtx*> loops;
        int nTemps = 0;                       // 隐藏临时 slot 计数
        int lastLine = 0;                     // 位置表记录
        int lastCol = 0;
        std::vector<IRPos> lineTable;
        int compContainerSlot = -1;            // 推导式容器 slot
        std::string pendingLabel;              // 待附加到下一循环的标签
        // ---- 异常处理 ----
        std::vector<ExcHandlerEntry> excTable; // 本函数异常处理器表
        // finally 上下文：return/break/continue 离开 try 时需要就地执行
        struct FinallyScope {
            std::vector<ast::AST*>* body = nullptr;
            size_t loopDepth = 0;              // 进入 try 时的循环嵌套层数
            int withSlot = -1;                 // >=0：这是 with 的清理动作，调用该 slot 的 __exit__
        };
        std::vector<FinallyScope> finallys;
    };

    // ---------- 成员 ----------
    CompileOptions opts;
    IRProgram prog;
    std::string curFile;                      // 当前编译文件（import 相对路径）
    std::string exportEntry;                  // exportMode 时的导出面文件（只对它做重名检查）
    FnCtx* rootCtx = nullptr;

    // 构建
    FnCtx* buildCtxTree(ast::Module* mod);
    void collectScopes(ast::AST* node, FnCtx* ctx);
    void resolveScope(FnCtx* ctx);
    void resolveInScope(Scope* s);
    void propagateFreeVars(FnCtx* ctx);

    // 代码生成
    void assignIRIndices(FnCtx* ctx);
    void genFunction(FnCtx* ctx);
    void genStmt(ast::AST* node, Gen& g);
    void markPos(Gen& g, ast::AST* node);
    void genTry(ast::AST* node, Gen& g, int captureSlot = -1);
    // 块表达式取值辅助：编译语句列表，最后一个表达式语句的值存入 slot（无表达式则存 None）
    void genBodyCapture(std::vector<ast::AST*>& body, int slot, Gen& g);
    void genRaise(ast::AST* node, Gen& g);
    void genWith(ast::AST* node, Gen& g);
    void genDel(ast::AST* node, Gen& g);
    // index = 当前条目的下标；slots[2*i] = 管理器槽，slots[2*i+1] = 异常槽
    void genWithItem(ast::AST* wnode, Gen& g, size_t index, const std::vector<int>& slots);
    void emitWithExit(Gen& g, int mgrSlot);
    void genSuperCall(ast::AST* callNode, ast::AST* attrNode, Gen& g, bool needValue);
    static bool isSuperRef(ast::AST* n);
    // 生成 except 子句的类型名（元组展开为多个）
    void collectExceptTypes(ast::AST* t, std::vector<std::string>& out, int line);
    // 离开 try（return/break/continue）时就地展开 finally 体
    void emitFinallyInline(Gen& g, size_t untilLoopDepth, bool isReturn);
    void genExpr(ast::AST* node, Gen& g, bool needValue);
    // 可选链（?. / ?[ / ?(）的短路代码生成
    void genOptionalChain(ast::AST* node, Gen& g, bool needValue);
    void genIndexValue(ast::AST* index, Gen& g);   // 下标/切片值（Slice → BUILD_SLICE）
    void genListComp(ast::AST* node, Gen& g, bool needValue);
    void genGenExpr(ast::AST* node, Gen& g, bool needValue);
    void genGenExprBody(ast::AST* node, Gen& g);
    void genGenExprLevel(Gen& g, const std::vector<ast::AST*>& gens, size_t level,
                         ast::AST* elt);
    void genSetComp(ast::AST* node, Gen& g, bool needValue);
    void genDictComp(ast::AST* node, Gen& g, bool needValue);
    void genCompLevel(Gen& g, const std::vector<ast::AST*>& gens, size_t level,
                      ast::AST* elt, uint8_t buildOp, const char* methodName,
                      const std::vector<ast::AST*>& extraKeys);
    // 收集循环目标中的所有绑定名（Name / Tuple / List 解包），对其中被 cell 化的变量发
    // OP_RESET_CELL，保证推导式/生成器表达式每轮迭代的 cell 独立（Python 3 语义）。
    void resetTargetCells(ast::AST* target, Gen& g);
    // 推导式函数体（独立作用域）：建容器 + 展开 genCompLevel + 返回容器
    void genCompBody(ast::AST* node, Gen& g);
    // 供 genCompBody 使用的辅助：MAKE_FUNCTION + CALL 一个推导式子函数
    void emitCompCall(ast::AST* node, Gen& g, bool needValue);
    // 模式匹配：subject 通过 loader 压栈；fails 收集失败跳转的操作数位置
    using SubjectLoader = std::function<void(Gen&)>;
    void genPatternTest(ast::AST* pattern, Gen& g, std::vector<size_t>& fails, const SubjectLoader& load);
    void genPatternBind(ast::AST* pattern, Gen& g, const SubjectLoader& load);
    // 把 subject 类型的 __match_args__[i]（属性名字符串）压栈，供类模式位置参数使用
    void emitMatchArgName(Gen& g, const SubjectLoader& load, size_t index);
    // 检查 __match_args__ 存在且长度足够；否则加入 fails 使该 case 优雅回落
    void emitMatchArgsAvailable(Gen& g, const SubjectLoader& load, size_t need,
                                std::vector<size_t>& fails);
    bool constFoldExpr(ast::AST* node, ast::FieldValue& out);

    // 工具
    FnCtx* findCtxFor(FnCtx* from, ast::AST* node);
    void emit(Gen& g, uint8_t op);
    void emitU8(Gen& g, uint8_t v);
    void emitU16(Gen& g, uint16_t v);
    void emitU32(Gen& g, uint32_t v);
    void emitI32(Gen& g, int32_t v);
    size_t emitJump(Gen& g, uint8_t op);      // 返回操作数位置
    void patchTo(Gen& g, size_t operandPos, size_t target);
    void emitConst(Gen& g, const ast::FieldValue& v);
    void emitLoadName(Gen& g, const std::string& name, int line);
    void emitStoreName(Gen& g, const std::string& name, int line);
    void bindTargetStore(ast::AST* target, Gen& g);
    void storeNameInScope(Scope* s, const std::string& name, Gen& g, int line);
    VarInfo lookupName(Scope* s, const std::string& name, int line, bool forStore);

    // 轻量属性元表（@route / @inject / @serialize / @attr）：编译期识别并登记
    void expandMacros(ast::Module* mod);
    void checkExpansionConflicts(ast::Module* mod);
    void desugarUFCS(ast::Module* mod);
    bool isMetadataAttr(ast::AST* decor, std::string& attrName, ast::AST*& valueExpr);
    std::vector<ast::AST*> emitAttrMeta(Gen& g, const std::vector<ast::AST*>& decorators,
                                       const std::function<void(Gen&)>& loadTarget, uint8_t kind,
                                       const std::string& fieldName = "");
    void emitFieldAttrs(Gen& g, const std::vector<ast::AST*>& decorators,
                        const std::string& fieldName);
    uint32_t addStrConst(const std::string& s);
    uint32_t registerModule(const std::string& modName, const std::string& fromFile, int line = 0);
    uint32_t compileModuleSource(const std::string& src, const std::string& name);
    // ---- 包 / 命名空间模型（2.6 + 4.4）----
    // 拆分前导点：".m" → (1, "m")；"..pkg.m" → (2, "pkg.m")；"a.b" → (0, "a.b")
    static void splitModuleDots(const std::string& name, size_t& dots, std::string& rest);
    // 按模块名与导入方文件解析文件系统路径；找不到返回空字符串。
    // isPackage=true 表示命中 <name>/__init__.x；isNamespace=true 表示目录存在但无 __init__.x。
    std::string resolveModuleFile(const std::string& modName, const std::string& fromFile,
                                  bool& isPackage, bool& isNamespace);
    // 模块名的各级前缀（不含纯点）。"a.b" → {"a","a.b"}；".pkg.m" → {".pkg",".pkg.m"}
    static std::vector<std::string> modulePrefixes(const std::string& modName);
    // import 2 命名检查：导出面重名 / from-import 与作用域已有名冲突
    void checkNameConflicts(ast::AST* node, std::unordered_set<std::string>& bound, int depth);
    void optimize();
    IRFunc& funcAt(uint32_t idx) { return prog.funcs[idx]; }
    // 类型别名 / 概念 / constexpr 函数（编译期注册）
    std::unordered_map<std::string, ast::AST*> typeAliases;
    std::unordered_map<std::string, std::string> conceptRegistry;
    std::unordered_map<std::string, ast::FunctionDef*> constexprFuncs;
    std::unordered_map<std::string, std::vector<std::string>> interfaceMethods;  // 接口 → 方法名
    bool constFoldExprWithArgs(ast::AST* node, const std::vector<ast::FieldValue>& args,
                               ast::FunctionDef* fn, ast::FieldValue& out);
    // import 预处理结果（AST 节点 → 模块表索引），代码生成期间使用
    std::unordered_map<ast::AST*, uint32_t> importMapStorage;
    std::unordered_map<ast::AST*, uint32_t>* pendingImportMap = nullptr;
    // 包/命名空间：`from . import m` 的子模块直绑（Alias* → 子模块 idx / 所属包 idx）
    std::unordered_map<ast::AST*, uint32_t> directModuleBind;
    std::unordered_map<ast::AST*, uint32_t> directModulePkg;
    // 同一文件经不同模块名（绝对/相对）导入时共享同一模块条目
    std::unordered_map<std::string, uint32_t> modulePathCache;

    [[noreturn]] void err(const std::string& msg, int line = 0) {
        throw XError(strfmt(curFile, line > 0 ? strfmt(":", line) : std::string(""), ": ", msg),
                     curFile, line, 0);
    }
    // 编译期展开冲突统一文案：宏 / extend（UFCS 方法槽）/ 属性元表三类共用
    [[noreturn]] void errConflict(const std::string& msg, int line = 0) {
        err("编译期展开冲突：" + msg, line);
    }

    friend class ScopeBuilder;
};

// 类型注解 → 可读字符串（如 List[int]）；aliases 非空时编译期展开类型别名
std::string typeReprStr(ast::AST* n,
                        const std::unordered_map<std::string, ast::AST*>* aliases = nullptr,
                        std::unordered_set<std::string>* seen = nullptr);

} // namespace lax
