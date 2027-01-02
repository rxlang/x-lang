// main.cpp - xen CLI：run / ast / build / init / pack / install / update / cmd
//
// xen = xenon（氙）：x 语言的统一命令行 —— npm + node 合体。
// 既有 run / ast / build 全部并入，包管理（init/pack/install/update）同名直发；
// x.json 的 scripts 与全局注册指令在内置命令未命中时派发。
#include "common.h"
#include "lexer.h"
#include "parser.h"
#include "compiler.h"
#include "ir.h"
#include "sampler.h"
#include "vm.h"
#include "pkg.h"
#include "cmds.h"
#include "cli_style.h"
#include "cli_text.h"
#include "error_tips.h"
#include "dl.h"
#include <nlohmann/json.hpp>
#include <sys/stat.h>
#include <unistd.h>
#include <fstream>
#include <new>
#include <exception>
#include <set>
#include <dirent.h>

using namespace lax;

namespace lax {
const char* embeddedAbiHeader();
int runExtCommand(VM& vm, const std::string& soPath, int argc, const char** argv);
}

static void printSourceLine(const std::string& filename, int targetLine, int targetCol,
                            bool caret, int span = 1);
// 运行时错误输出：消息 + 出错那一行源码 + 回溯（顺序固定，方便对照）
static void printRuntimeError(VM& vm, const char* kind, const std::string& msg);

static std::vector<uint8_t> readBinaryFile(const std::string& path) {
    std::vector<uint8_t> data;
    if (!pkgReadFile(path, data)) {
        cli_style::err("无法读取 '%s'\n", path.c_str());
        exit(1);
    }
    return data;
}

// 临时目录自动清理：失败、被 Ctrl+C 取消或正常返回都删掉临时目录，不留 /tmp 垃圾
struct TmpDirCleanup {
    std::string path;
    ~TmpDirCleanup() {
        if (path.empty()) return;
        std::string c = "rm -rf '" + path + "' 2>/dev/null";
        if (system(c.c_str()) != 0) {}
    }
};

// ---------------------------------------------------------------- CLI 帮助渲染
// 文案全部来自 clitext（cli_text.h），颜色来自 cli_style.h，这里只负责排版输出。
namespace {

const char* col(FILE* f, const char* code) { return cli_style::c(f, code); }

// 打印简要首页 / 指定页（分页；页内按主题列出命令的一句话简介）
static void printHelpPage(FILE* out, int page) {
    if (page < 1 || page > (int)clitext::PAGE_COUNT) {
        fprintf(stderr, "%s错误:%s 页码 %d 超出范围（1~%zu）\n",
                col(stderr, cli_style::RED), col(stderr, cli_style::RESET),
                page, clitext::PAGE_COUNT);
        return;
    }
    fprintf(out, "%s%sxen%s — x 语言统一 CLI（运行 + 包管理，xenon 氙）\n\n",
            col(out, cli_style::BOLD), col(out, cli_style::CYAN), col(out, cli_style::RESET));
    const clitext::Page& pg = clitext::PAGES[page - 1];
    fprintf(out, "%s第 %d/%zu 页 · %s%s\n",
            col(out, cli_style::BOLD), page, clitext::PAGE_COUNT, pg.title, col(out, cli_style::RESET));

    if (page == (int)clitext::PAGE_COUNT) {
        // 最后一页：通用选项 / 环境变量 / 包机制（整段输出）
        fprintf(out, "\n%s\n", clitext::COMMON_DETAIL);
    } else {
        fprintf(out, "\n");
        for (std::size_t i = 0; i < clitext::ITEM_COUNT; ++i) {
            const clitext::Item& it = clitext::ITEMS[i];
            if (it.page != page) continue;
            std::string usage = it.usage;
            // 简要只显示命令名 + 第一个空格后的用法骨架，太长则截断到简介
            fprintf(out, "  %s%s%-11s%s %s%s%s\n",
                    col(out, cli_style::GREEN), col(out, cli_style::BOLD), it.cmd,
                    col(out, cli_style::RESET), col(out, cli_style::DIM), it.brief,
                    col(out, cli_style::RESET));
            (void)usage;
        }
    }
    fprintf(out, "\n%s用 %sxen help -p <n>%s 翻页（1~%zu）；%sxen help <命令|语法|模块.函数>%s 查详细用法；%sxen help -l [关键词]%s 列出全部条目。\n%s\n",
            col(out, cli_style::DIM),
            col(out, cli_style::CYAN), col(out, cli_style::DIM), clitext::PAGE_COUNT,
            col(out, cli_style::CYAN), col(out, cli_style::DIM),
            col(out, cli_style::CYAN), col(out, cli_style::DIM),
            col(out, cli_style::RESET));
}

// 参数错误时的统一用法提示（文案全部来自统一用法表，避免各处硬编码）
static void printUsageError(const char* cmd) {
    std::string usage = clitext::usageOf(cmd);
    if (usage.empty()) {
        fprintf(stderr, "%s错误:%s 未登记 '%s' 的用法（用 %sxen help -l%s 查询已登记条目）\n",
                col(stderr, cli_style::RED), col(stderr, cli_style::RESET), cmd,
                col(stderr, cli_style::CYAN), col(stderr, cli_style::RESET));
        return;
    }
    fprintf(stderr, "%s用法:%s %s\n",
            col(stderr, cli_style::YELLOW), col(stderr, cli_style::RESET), usage.c_str());
}

// 打印某命令 / 语法 / 模块函数的完整详情（数据源统一用法表）
static int printHelpDetail(const std::string& name) {
    std::string detail = clitext::detailOf(name);
    if (detail.empty()) {
        fprintf(stderr, "%s错误:%s 用法表中没有 '%s'（用 %sxen help -l [关键词]%s 查询已登记条目）\n",
                col(stderr, cli_style::RED), col(stderr, cli_style::RESET), name.c_str(),
                col(stderr, cli_style::CYAN), col(stderr, cli_style::RESET));
        return 2;
    }
    fprintf(stdout, "%s\n", detail.c_str());
    fprintf(stdout, "\n%s提示:%s xen help -p <n> 翻页，xen help -l [关键词] 列出语法与模块函数。\n",
            col(stdout, cli_style::DIM), col(stdout, cli_style::RESET));
    return 0;
}

// xen help [ -p <n> | -l [关键词] | <命令|语法|模块.函数> ]
static int cmdHelp(int argc, char** argv) {
    FILE* out = stdout;
    if (argc < 3) { printHelpPage(out, 1); return 0; }
    std::string a = argv[2];
    if (a == "-p" || a == "--page") {
        if (argc < 4) { printHelpPage(out, 1); return 0; }
        int n = atoi(argv[3]);
        printHelpPage(out, n);
        return 0;
    }
    if (a == "-l" || a == "--list" || a == "--all") {
        std::string prefix = argc >= 4 ? argv[3] : "";
        std::string keys = clitext::listKeys(prefix);
        if (keys.empty()) {
            fprintf(stderr, "%s错误:%s 用法表中没有匹配 '%s' 的条目\n",
                    col(stderr, cli_style::RED), col(stderr, cli_style::RESET), prefix.c_str());
            return 2;
        }
        fprintf(out, "%s", keys.c_str());
        return 0;
    }
    return printHelpDetail(a);
}

}  // namespace

static std::string readFileOrDie(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        cli_style::err("无法打开文件 '%s'\n", path.c_str());
        exit(1);
    }
    std::string s;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}

// 临时目录：Termux/Android 没有 /tmp，必须用 TMPDIR（Termux 设为 $PREFIX/tmp）。
// 返回可写的目录前缀（不带结尾斜杠）；再失败退回当前目录。
static std::string tmpDir() {
    const char* env = getenv("TMPDIR");
    if (env && *env) {
        if (access(env, W_OK) == 0) return std::string(env);
    }
    if (access("/tmp", W_OK) == 0) return "/tmp";
    const char* prefix = getenv("PREFIX");  // Termux: /data/data/com.termux/files/usr
    if (prefix && *prefix) {
        std::string p = std::string(prefix) + "/tmp";
        if (access(p.c_str(), W_OK) == 0) return p;
    }
    return ".";
}

// 读取自身可执行文件内容
static std::string readSelf() {
    std::string path = "/proc/self/exe";
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        cli_style::err("无法读取自身可执行文件\n");
        exit(1);
    }
    std::string s;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    return s;
}

// 嵌入式 IR 检测：文件尾部 trailer = "LAXTRAIL" + u64 ir_size
static bool loadEmbeddedIR(const std::string& selfPath, std::vector<uint8_t>& out) {
    FILE* f = fopen(selfPath.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size < 16) { fclose(f); return false; }
    fseek(f, size - 16, SEEK_SET);
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "LAXTRAIL", 8) != 0) {
        fclose(f);
        return false;
    }
    uint64_t irSize = 0;
    if (fread(&irSize, 8, 1, f) != 1) { fclose(f); return false; }
    fclose(f);
    if (irSize == 0 || (uint64_t)size < 16 + irSize) return false;
    FILE* f2 = fopen(selfPath.c_str(), "rb");
    fseek(f2, size - 16 - (long)irSize, SEEK_SET);
    out.resize(irSize);
    if (fread(out.data(), 1, irSize, f2) != irSize) { fclose(f2); return false; }
    fclose(f2);
    return true;
}

// 编译错误定位：把出错那一行原文和脱字符打印出来。
static void printSourceLine(const std::string& filename, int targetLine, int targetCol,
                            bool caret, int span) {
    if (filename.empty() || targetLine <= 0) return;
    std::ifstream f(filename);
    if (!f) return;
    std::string line, last;
    int ln = 0;
    bool exact = false;
    while (std::getline(f, line)) {
        ++ln;
        if (ln == targetLine) { exact = true; break; }
        last = line;
    }
    if (!exact) {
        if (last.empty()) return;
        line = last;          // 行号越界（如文件末尾缺内容）：显示最后一行
        ln = targetLine;
    }
    if (ln != targetLine) return;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    static const size_t kMaxShow = 200;
    if (line.size() > kMaxShow) {
        line = line.substr(0, kMaxShow - 3) + "...";
        if (targetCol > (int)kMaxShow) targetCol = (int)kMaxShow;
    }
    std::string num = std::to_string(targetLine);
    std::string pad(num.size(), ' ');
    fprintf(stderr, "  %s%s%s | %s\n",
            col(stderr, cli_style::CYAN), num.c_str(), col(stderr, cli_style::RESET),
            line.c_str());
    if (!caret) return;
    int caretCol = exact ? targetCol : (int)line.size() + 1;
    if (caretCol > 0) {
        std::string sp;
        for (int i = 0; i < caretCol - 1 && i < (int)line.size(); i++)
            sp += (line[i] == '\t' ? '\t' : ' ');
        // 按 span 宽度画下划线：单字符时与旧版逐字节一致（只有一个 ^）
        std::string mark = "^";
        int width = span > 1 ? span : 1;
        // 不超出该行剩余显示宽度（按码点估算即可）
        int remain = 0;
        {
            size_t bi = 0;
            while (bi < line.size()) {
                size_t nj = lax::utf8Next(line, bi);
                if ((int)lax::utf8CharIndex(line, bi) + 1 >= caretCol) remain++;
                bi = nj;
            }
        }
        if (width > remain) width = remain;
        for (int i = 1; i < width; i++) mark += "~";
        fprintf(stderr, "  %s | %s%s%s%s\n", pad.c_str(), sp.c_str(),
                col(stderr, cli_style::RED), mark.c_str(), col(stderr, cli_style::RESET));
    }
}

static void printSourceContext(const lax::XError& e) {
    printSourceLine(e.filename, e.line, e.col, true);
}

// 读出错行原文（供报错提示按行首词精修归因）；读不到返回空串
static std::string readSrcLine(const std::string& filename, int targetLine) {
    if (filename.empty() || targetLine <= 0) return "";
    std::ifstream f(filename);
    if (!f) return "";
    std::string line;
    int ln = 0;
    while (std::getline(f, line)) {
        ++ln;
        if (ln == targetLine) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return line;
        }
    }
    return "";
}

static void printRuntimeError(VM& vm, const char* kind, const std::string& msg) {
    std::string bt = vm.lastBacktrace.empty() ? vm.backtrace() : vm.lastBacktrace;
    fprintf(stderr, "%s%s%s: %s\n",
            col(stderr, cli_style::RED), kind, col(stderr, cli_style::RESET), msg.c_str());
    printErrorTip(stderr, msg, nullptr, &vm,
                  readSrcLine(vm.lastErrorFile, vm.lastErrorLine));
    printSourceLine(vm.lastErrorFile, vm.lastErrorLine, vm.lastErrorCol,
                    vm.lastErrorCol > 0, vm.lastErrorSpan);
    if (!bt.empty()) fprintf(stderr, "%s回溯 (最近调用在上):%s\n%s",
            col(stderr, cli_style::DIM), col(stderr, cli_style::RESET), bt.c_str());
}

// ---------------------------------------------------------------- 编译 + _x_ 缓存
// 运行时 IR 生成的 .e 缓存：源码指纹（path+mtime+size）全命中才复用，
// 任何源文件变动都会失效重编。缓存在入口文件旁的 _x_/ 目录。
static IRProgram compileWithCache(const std::string& file, bool noOpt, bool exportMode) {
    std::vector<uint8_t> cached;
    if (xcacheLoad(file, cached)) {
        try {
            return deserializeIR(cached);
        } catch (...) {
            // 缓存损坏 / 版本不符 → 走编译
        }
    }
    CompileOptions opts;
    opts.optimize = !noOpt;
    opts.exportMode = exportMode;
    opts.searchDirs.push_back(".");
    std::vector<std::string> sources;
    opts.sourceLog = &sources;
    Compiler comp(opts);
    IRProgram prog = comp.compileFile(file);
    auto bytes = serializeIR(prog);
    xcacheStore(file, bytes, sources);
    return prog;
}

// commandDispatch 非空：以「已注册指令」模式运行（xen <name> ...）。
// 脚本里的 xen_cmd 语句此时不再注册，而是把指令体交给 VM，模块体跑完后回调。
static int runIR(const IRProgram& prog, std::vector<std::string> args,
                 const std::vector<std::string>& extPaths, bool noJit, uint32_t jitThreshold,
                 bool trace, const std::string& commandDispatch = std::string()) {
    VM vm;
    vm.argv = std::move(args);
    vm.commandDispatch = commandDispatch;
    vm.traceMode = trace;
    vm.profOn = getenv("LAX_PROF") != nullptr;
    if (noJit && vm.jit) vm.jit->enabled = false;
    if (jitThreshold > 0 && vm.jit) vm.jit->threshold = jitThreshold;
    samplerStart();
    try {
        for (auto& e : extPaths) vm.loadExtension(e);
        vm.loadEmbeddedExtensions(prog.extensions);
        vm.run(prog);
        if (vm.profOn) vm.profDump();
        // 已注册指令模式：脚本里必须有一条对应的 xen_cmd，否则这条指令是空的
        if (!vm.commandDispatch.empty() && !vm.cmdHandlerFound) {
            cli_style::err("脚本 %s 里没有 xen_cmd \"%s\" 指令\n",
                           prog.source_name.c_str(), vm.commandDispatch.c_str());
            return 1;
        }
    } catch (UncaughtException& e) {
        printRuntimeError(vm, "未捕获的异常", e.what());
        return 1;
    } catch (XError& e) {
        printRuntimeError(vm, "运行时错误", e.what());
        samplerStop();
        return 1;
    } catch (std::bad_alloc&) {
        printRuntimeError(vm, "运行时错误", "MemoryError: 内存不足");
        samplerStop();
        return 1;
    } catch (std::exception& e) {
        printRuntimeError(vm, "运行时错误", std::string("内部错误: ") + e.what());
        samplerStop();
        return 1;
    }
    samplerStop();
    return 0;
}

static void compileOrDie(const std::string& file, bool noOpt, bool exportMode, IRProgram& out) {
    try {
        out = compileWithCache(file, noOpt, exportMode);
    } catch (XError& e) {
        cli_style::cerr("%s\n", e.what());
        printErrorTip(stderr, e.what(), "SyntaxError", nullptr,
                      readSrcLine(e.filename, e.line));
        printSourceContext(e);
        if (!e.via.empty())
            fprintf(stderr, "  （该文件由 %s 导入）\n", e.via.c_str());
        exit(1);
    }
}

// ---------------------------------------------------------------- run
static int cmdRun(int argc, char** argv) {
    std::string file;
    std::vector<std::string> progArgs;
    std::vector<std::string> extPaths;
    bool noOpt = false, noJit = false, trace = false;
    uint32_t jitThreshold = 0;
    bool afterDash = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (afterDash) { progArgs.push_back(a); continue; }
        if (a == "--") { afterDash = true; continue; }
        if (a == "--ext" && i + 1 < argc) { extPaths.push_back(argv[++i]); continue; }
        if (a == "--no-opt") { noOpt = true; continue; }
        if (a == "--no-jit") { noJit = true; continue; }
        if (a == "--jit") { noJit = false; continue; }
        if (a == "--jit-threshold" && i + 1 < argc) {
            jitThreshold = (uint32_t)strtoul(argv[++i], nullptr, 10);
            continue;
        }
        if (a == "--trace") { trace = true; continue; }
        if (file.empty()) file = a;
        else progArgs.push_back(a);
    }
    // "-" 参数：从 stdin 读取脚本源码（管道 / 重定向）
    //   echo 'print(42)' | xen run -
    //   xen run - < script.x
    //   cat script.x | xen run - -- arg1
    if (file == "-") {
        std::string src;
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, stdin)) > 0) src.append(buf, n);
        if (src.empty()) {
            cli_style::err("stdin 为空：用管道或重定向传入脚本（如 echo 'print(42)' | xen run -）\n");
            return 2;
        }
        IRProgram prog;
        try {
            CompileOptions opts;
            opts.optimize = !noOpt;
            opts.searchDirs.push_back(".");
            Compiler comp(opts);
            prog = comp.compileSource(src, "<stdin>");
        } catch (XError& e) {
            cli_style::cerr("%s\n", e.what());
            printErrorTip(stderr, e.what(), "SyntaxError", nullptr, "");
            exit(1);
        }
        std::vector<std::string> args;
        args.push_back("<stdin>");
        for (auto& a : progArgs) args.push_back(a);
        return runIR(prog, args, extPaths, noJit, jitThreshold, trace);
    }
    // 目录参数 → 读该目录的清单入口；无参数 → 当前目录清单入口
    std::string projDir = ".";
    {
        struct stat fst;
        if (!file.empty() && stat(file.c_str(), &fst) == 0 && S_ISDIR(fst.st_mode)) {
            projDir = file;
            file.clear();
        }
    }
    if (file.empty()) {
        PkgManifest m;
        std::string err;
        if (!pkgLoadManifest(projDir, m, &err)) {
            cli_style::err("%s\n", err.c_str());
            printUsageError("run");
            return 2;
        }
        file = (projDir == "." ? m.entry : projDir + "/" + m.entry);
    }
    IRProgram prog;
    compileOrDie(file, noOpt, false, prog);
    // 项目上下文：x.json 的 registry 段同样要在 run 时生效（与 build 一致）
    {
        PkgManifest m;
        std::string err;
        if (pkgLoadManifest(projDir, m, &err)) {
            prog.registrySeed = m.registryJson;
            prog.pkgName = m.name;
            prog.pkgVersion = m.version;
        }
    }
    std::vector<std::string> args;
    args.push_back(file);
    for (auto& a : progArgs) args.push_back(a);
    return runIR(prog, args, extPaths, noJit, jitThreshold, trace);
}

// ---------------------------------------------------------------- ast
static int cmdAst(int argc, char** argv) {
    if (argc < 3) { cli_style::err("缺少文件参数\n"); return 2; }
    std::string file;
    bool disasm = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--disasm") disasm = true;
        else if (file.empty()) file = a;
    }
    std::string src = readFileOrDie(file);
    try {
        if (disasm) {
            CompileOptions opts;
            opts.searchDirs.push_back(".");
            Compiler comp(opts);
            IRProgram prog = comp.compileFile(file);
            printf("%s", disassemble(prog).c_str());
        } else {
            Lexer lx(src, file);
            auto toks = lx.tokenize();
            Parser p(std::move(toks), file);
            auto* mod = p.parseModule();
            printf("%s\n", mod->dump().c_str());
        }
    } catch (XError& e) {
        cli_style::err("%s\n", e.what());
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- build
// 自拼接打包：xen 自身（运行时桩）+ IR + trailer。单文件产物跑的是完整 VM+JIT。
static int spliceBuild(const IRProgram& prog, const std::string& outPath) {
    auto irBytes = serializeIR(prog);
    std::string self = readSelf();
    FILE* f = fopen(outPath.c_str(), "wb");
    if (!f) { cli_style::err("无法写入 '%s'\n", outPath.c_str()); return 1; }
    fwrite(self.data(), 1, self.size(), f);
    fwrite(irBytes.data(), 1, irBytes.size(), f);
    fwrite("LAXTRAIL", 1, 8, f);
    uint64_t irSize = irBytes.size();
    fwrite(&irSize, 8, 1, f);
    fclose(f);
    chmod(outPath.c_str(), 0755);
    cli_style::ok("已构建 %s（IR %zu 字节，函数 %zu，常量 %zu）\n",
           outPath.c_str(), irBytes.size(), prog.funcs.size(), prog.consts.size());
    return 0;
}

// 校验已安装依赖的完整性是否与 x.lock.json 记录一致。
// 返回 true=通过（含 lock 无记录/无 .integrity 的兼容跳过），false=发现被换过。
// 安装目录的 .integrity 由 cmdInstall 落地时写入；lock 记录由同一流程写入。
static bool verifyDepIntegrity(const std::string& dep, std::string* mismatchOut) {
    // 1) 读 x.lock.json 中该依赖的 integrity（无锁 / 无记录 → 跳过校验）
    std::string lockText;
    {
        std::ifstream f("x.lock.json", std::ios::binary);
        if (!f) return true;  // 无锁文件：老项目兼容，跳过
        lockText.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    std::string want;
    try {
        auto j = nlohmann::json::parse(lockText);
        if (j.contains("packages") && j["packages"].is_object()) {
            auto& pkgs = j["packages"];
            // 精确键，或兼容带/不带 @ 前缀、@scope/name 与 scope/name 两种写法
            std::string key = dep;
            if (!pkgs.contains(key) && !key.empty() && key[0] == '@') key = key.substr(1);
            if (pkgs.contains(key) && pkgs[key].contains("integrity"))
                want = pkgs[key]["integrity"].get<std::string>();
        }
    } catch (...) { return true; }  // 锁文件损坏 → 不阻断构建
    if (want.empty()) return true;  // 锁里没记录该包 → 跳过

    // 2) 读安装目录的 .integrity（先项目 .x/module/，再全局 $X_HOME/module/）
    std::string got;
    for (bool local : {true, false}) {
        std::string p = pkgModuleDir(dep, local) + "/.integrity";
        std::ifstream f(p, std::ios::binary);
        if (f) { got.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()); break; }
    }
    if (got.empty()) return true;  // 老版本装包没有 .integrity → 跳过
    while (!got.empty() && (got.back() == '\n' || got.back() == '\r')) got.pop_back();

    if (got != want) {
        if (mismatchOut) *mismatchOut = want;
        return false;
    }
    return true;
}

static int cmdBuild(int argc, char** argv) {
    std::string file;
    std::string outPath;
    bool noOpt = false;
    std::vector<std::string> extSrcs;
    bool afterDash = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (afterDash) continue;
        if (a == "--") { afterDash = true; continue; }
        if (a == "-o" && i + 1 < argc) { outPath = argv[++i]; continue; }
        if (a == "--ext" && i + 1 < argc) { extSrcs.push_back(argv[++i]); continue; }
        if (a == "--no-opt") { noOpt = true; continue; }
        if (file.empty()) file = a;
    }

    // 项目模式：目录 / 无参数 / 清单文件 → 读 x.json 或 x.mod.json
    PkgManifest m;
    std::string err;
    bool projectMode = false;
    std::string dir = ".";
    if (file.empty() || file == "." || file == "./") {
        projectMode = pkgLoadManifest(dir, m, &err);
        if (!projectMode) { cli_style::err("缺少文件参数\n"); printUsageError("build"); return 2; }
        file = m.entry;
    } else if (file == "x.json" || file == "x.mod.json") {
        projectMode = true;
        dir = ".";
        if (!pkgLoadManifest(dir, m, &err)) { cli_style::err("%s\n", err.c_str()); return 1; }
        file = m.entry;
    } else {
        struct stat st;
        if (stat(file.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            dir = file;
            projectMode = pkgLoadManifest(dir, m, &err);
            if (!projectMode) { cli_style::err("%s\n", err.c_str()); return 1; }
            file = dir + "/" + m.entry;
        }
    }

    if (outPath.empty()) {
        if (projectMode && !m.name.empty()) {
            outPath = m.name;
        } else {
            outPath = file;
            auto dot = outPath.rfind('.');
            if (dot != std::string::npos && outPath.substr(dot) == ".x")
                outPath = outPath.substr(0, dot);
        }
    }

    IRProgram prog;
    compileOrDie(file, noOpt, false, prog);

    if (projectMode) {
        // 项目级注册表编译期焊进二进制（registry API 的 project 种子）
        prog.registrySeed = m.registryJson;
        prog.pkgName = m.name;
        prog.pkgVersion = m.version;
        // 依赖包焊进单文件产物：import 运行时先查内嵌
        for (auto& [dep, _ver] : m.deps) {
            std::vector<uint8_t> irBytes;
            if (!pkgFindInstalledExport(dep, irBytes)) {
                cli_style::err("缺少依赖 '%s'（用 xen install %s.xe 安装）\n",
                        dep.c_str(), dep.c_str());
                return 1;
            }
            // lock 校验：已安装包的完整性必须与 x.lock.json 记录一致，
            // 否则换过依赖后仍拿旧 IR 构建，会产生难查的偏差。
            std::string want;
            if (!verifyDepIntegrity(dep, &want)) {
                cli_style::err("依赖 '%s' 与 x.lock.json 记录不符（期望 %s）\n"
                               "请重新 xen install 该依赖以同步锁文件\n",
                               dep.c_str(), want.c_str());
                return 1;
            }
            prog.embeddedPkgs.push_back({dep, std::move(irBytes)});
        }
    }

    // 单文件模式焊入扩展：--ext 接受 .cpp/.cxx 源码（按当前目标平台编译为 .so）
    // 或已编译好的 .so（直接内嵌字节，不重编）。按命令行顺序加载。
    auto hasSuffix = [](const std::string& s, const char* suf) {
        size_t n = strlen(suf);
        return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
    };
    for (auto& es : extSrcs) {
        if (hasSuffix(es, ".so") || hasSuffix(es, ".dll") || hasSuffix(es, ".dylib")) {
            prog.extensions.push_back({es, readBinaryFile(es)});
            continue;
        }
        std::string soPath = tmpDir() + "/xen_build_ext_XXXXXX.so";
        if (mkstemps(&soPath[0], 3) < 0) { cli_style::err("临时文件创建失败\n"); return 1; }
        std::string cerr;
        if (!pkgCompileCxx(es, soPath, &cerr)) {
            unlink(soPath.c_str());
            fprintf(stderr, "%s\n", cerr.c_str());
            return 1;
        }
        prog.extensions.push_back({es, readBinaryFile(soPath)});
        unlink(soPath.c_str());
    }
    return spliceBuild(prog, outPath);
}

// ---------------------------------------------------------------- init
static bool writeNewFile(const std::string& path, const std::string& content) {
    struct stat st;
    if (stat(path.c_str(), &st) == 0) {
        cli_style::err("'%s' 已存在\n", path.c_str());
        return false;
    }
    pkgMkdirs(path.substr(0, path.find_last_of('/')));
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        cli_style::err("无法写入 '%s'\n", path.c_str());
        return false;
    }
    fwrite(content.data(), 1, content.size(), f);
    fclose(f);
    return true;
}

// 模块脚手架的 CI 发布模板（push tag v* → pack 全平台 → publish --ci）
static std::string xenPublishWorkflow(const std::string& name) {
    return
    "name: publish\n"
    "\n"
    "# push tag v<version> 触发：交叉编译全平台 .so → 打包 .xe → 发 release → 提交 registry\n"
    "# 需在仓库 Settings → Secrets and variables → Actions 配置：\n"
    "#   XEN_REGISTRY_TOKEN  Web UI 创建的 CLI token（绑定该包 scope）\n"
    "#   XEN_GITHUB_TOKEN    有 contents:write 的 PAT 或沿用 GITHUB_TOKEN\n"
    "on:\n"
    "  push:\n"
    "    tags: ['v*']\n"
    "  workflow_dispatch:\n"
    "\n"
    "permissions:\n"
    "  contents: write\n"
    "\n"
    "jobs:\n"
    "  publish:\n"
    "    runs-on: ubuntu-24.04   # 交叉 g++ 在 26.04 起不可用，勿改 ubuntu-latest\n"
    "    steps:\n"
    "      - uses: actions/checkout@v4\n"
    "      - uses: rxlang/xen-setup@v1   # 装 xen + 全套交叉 g++ + 缓存 Android NDK r27c\n"
    "      - name: Pack all targets\n"
    "        run: xen pack build . --targets x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic -o " + name + ".xe\n"
    "      - name: Publish\n"
    "        env:\n"
    "          XEN_REGISTRY_TOKEN: ${{ secrets.XEN_REGISTRY_TOKEN }}\n"
    "          XEN_GITHUB_TOKEN: ${{ secrets.XEN_GITHUB_TOKEN || secrets.GITHUB_TOKEN }}\n"
    "        run: xen publish --ci --xe " + name + ".xe\n";
}

static int cmdInit(int argc, char** argv) {
    std::string name;
    bool asModule = false;
    bool asCpp = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--module" || a == "--mod" || a == "-mod") asModule = true;
        else if (a == "--cpp" || a == "--c++" || a == "-cpp") asCpp = true;
        else if (name.empty()) name = a;
    }
    if (name.empty() || (asModule && asCpp)) {
        printUsageError("init");
        return 2;
    }
    std::string root = name;
    if (!asCpp) pkgMkdirs(root + "/src");
    bool ok = true;
    if (asCpp) {
        // 纯 C++ 扩展项目：无 .x 入口/导出面，普通函数由 xen pack 自动导出。
        pkgMkdirs(root + "/.c++");
        pkgMkdirs(root + "/.c++/x86_64");
        ok &= writeNewFile(root + "/x.mod.json", pkgMakeCppJson(name));
        ok &= writeNewFile(root + "/x.lock.json", pkgMakeLockJson());
        ok &= writeNewFile(root + "/.github/workflows/publish.yml", xenPublishWorkflow(name));
        ok &= writeNewFile(root + "/.c++/" + name + ".cpp",
                           "// " + name + " 纯 C++ 扩展：写普通函数即可，无需 LaxValue* 包装。\n"
                           "#include \"abi2.h\"\n"
                           "#include <string>\n"
                           "\n"
                           "int add(int a, int b) { return a + b; }\n"
                           "\n"
                           "std::string greet(std::string who) { return \"hello, \" + who; }\n"
                           "\n"
                           "// 需要手动控制导出时，写 extern \"C\" void lax_extension_register(LaxVM* vm)\n"
                           "// 并用 XEN_EXPORT_FN(\"" + name + "\", add) 逐个导出；否则由 pack 自动扫描导出。\n"
                           "// 自定义编译：在 .c++/" + name + "/Makefile 中定义 CXX/CXXFLAGS/OUT/ABI_DIR，\n"
                           "// 并在 x.mod.json 里加 \"makefile\": \".c++/" + name + "/Makefile\"。\n");
    } else if (asModule) {
        pkgMkdirs(root + "/.c++");
        ok &= writeNewFile(root + "/x.mod.json", pkgMakeModJson(name));
        ok &= writeNewFile(root + "/x.lock.json", pkgMakeLockJson());
        ok &= writeNewFile(root + "/.github/workflows/publish.yml", xenPublishWorkflow(name));
        ok &= writeNewFile(root + "/src/main.x",
                           "# " + name + " 模块实现\n"
                           "\n"
                           "def add(a, b):\n"
                           "    return a + b\n");
        ok &= writeNewFile(root + "/src/export.x",
                           "# " + name + " 导出面（import 2）：顶层绑定即导出。\n"
                           "# 可导出：函数 / 类 / interface / boxing / 常量；重名直接报错。\n"
                           "\n"
                           "VERSION = \"0.1.0\"\n"
                           "\n"
                           "def hello(name):\n"
                           "    return \"hello, \" + name\n");
        ok &= writeNewFile(root + "/.c++/" + name + ".cpp",
                           "// " + name + " C++ 扩展示例（纯 .x 模块可删掉本目录）\n"
                           "#include \"abi.h\"\n"
                           "#include <string>\n"
                           "\n"
                           "static LaxValue* greet(LaxVM*, LaxValue** args, int argc, void*) {\n"
                           "    int len = 0;\n"
                           "    const char* name = argc >= 1 ? lax_value_string_data(args[0], &len) : \"world\";\n"
                           "    std::string s = std::string(\"hello, \") + name;\n"
                           "    return lax_value_string_len(s.c_str(), (int)s.size());\n"
                           "}\n"
                           "\n"
                           "extern \"C\" void lax_extension_register(LaxVM* vm) {\n"
                           "    lax_register_function(vm, \"" + name + "\", \"greet\", greet, nullptr);\n"
                           "}\n");
    } else {
        ok &= writeNewFile(root + "/x.json", pkgMakeAppJson(name));
        ok &= writeNewFile(root + "/x.lock.json", pkgMakeLockJson());
        ok &= writeNewFile(root + "/src/main.x",
                           "# " + name + " 入口\n"
                           "\n"
                           "print(\"hello from " + name + "\")\n");
    }
    if (!ok) return 1;
    cli_style::ok("已创建%s %s/\n", asCpp ? "纯 C++ 扩展项目" : asModule ? "模块" : "项目", root.c_str());
    if (asCpp)
        printf("  x.mod.json (native:true, cpp:true)\n  x.lock.json\n"
               "  .c++/%s.cpp (普通函数，自动导出)\n"
               "  .github/workflows/publish.yml (push tag v<ver> 自动发布)\n"
               "  函数导出: 写普通 C++ 函数即可；xen pack 自动扫描并生成 lax_extension_register\n"
               "  自定义编译: 在 x.mod.json 加 \"makefile\": \"<path>\"，Makefile 用 CXX/CXXFLAGS/OUT/ABI_DIR 变量\n",
               name.c_str());
    else if (asModule)
        printf("  x.mod.json\n  x.lock.json\n  src/main.x + src/export.x + .c++/\n"
               "  .github/workflows/publish.yml (push tag v<ver> 自动发布)\n");
    else
        printf("  x.json\n  x.lock.json\n  src/main.x\n");
    printf("下一步: cd %s && %s\n", root.c_str(),
           (asModule || asCpp) ? "xen pack build ." : "xen run");
    if (asModule || asCpp)
        printf("发布: 配置仓库 Secrets XEN_REGISTRY_TOKEN / XEN_GITHUB_TOKEN 后 git tag v<ver> && git push --tags\n");
    return 0;
}

// ---------------------------------------------------------------- pack
static std::string readSmallFile(const std::string& path) {
    std::vector<uint8_t> b;
    if (!pkgReadFile(path, b)) return "";
    return std::string(b.begin(), b.end());
}

static int cmdPack(int argc, char** argv) {
    std::string dir = ".";
    std::string outPath, targetsArg, makefileArg, singleArchArg;
    bool noOpt = false, singlePlatform = false;
    // 兼容 "xen pack build ." 的写法：build 是动作关键字
    bool sawPath = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "build") continue;
        if (a == "-o" && i + 1 < argc) { outPath = argv[++i]; continue; }
        if (a == "--no-opt") { noOpt = true; continue; }
        if (a == "--targets" && i + 1 < argc) { targetsArg = argv[++i]; continue; }
        // 单平台模式：只打包一个平台的 .so，产出一个小 .xe（供 registry 按平台分发，减少下载）。
        //   --single-platform            当前平台
        //   --single-platform=<arch>     指定平台（CI 在 x86_64 runner 上编其它平台用）
        if (a == "--single-platform" || a == "--single") { singlePlatform = true; continue; }
        if (a.rfind("--single-platform=", 0) == 0) { singlePlatform = true; singleArchArg = a.substr(18); continue; }
        if (a.rfind("--single=", 0) == 0) { singlePlatform = true; singleArchArg = a.substr(10); continue; }
        if ((a == "-m" || a == "--makefile" || a == "--Makefile") && i + 1 < argc) {
            makefileArg = argv[++i]; continue;
        }
        // pack 本身就是就地打包成 .xe，不涉及安装目录；--local 作为兼容开关接受但不改变行为，
        // 避免被误当作路径参数（help 中把它列为通用选项）。
        if (a == "--local") continue;
        if (!sawPath) { dir = a; sawPath = true; }
    }
    // 解析 --targets：x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic
    std::vector<uint8_t> targetArches;
    if (!targetsArg.empty()) {
        std::istringstream ss(targetsArg); std::string t;
        while (std::getline(ss, t, ',')) {
            if (t.empty()) continue;
            bool ok = false;
            uint8_t a = pkgArchFromName(t, &ok);
            if (!ok || a == XE_ARCH_ANY) {
                cli_style::err("未知目标 '%s'（可选 x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic）\n", t.c_str());
                return 2;
            }
            targetArches.push_back(a);
        }
        if (targetArches.empty()) { cli_style::err("--targets 列表为空\n"); return 2; }
        // 去重
        std::sort(targetArches.begin(), targetArches.end());
        targetArches.erase(std::unique(targetArches.begin(), targetArches.end()), targetArches.end());
    }
    PkgManifest m;
    std::string err;
    if (!pkgLoadManifest(dir, m, &err)) {
        cli_style::err("%s\n", err.c_str());
        return 1;
    }
    if (!m.isModule) {
        cli_style::err("%s 不是模块包（需要 x.mod.json；xen init <名> --module 创建）\n",
                dir.c_str());
        return 1;
    }

    XePkg pkg;
    pkg.manifestJson = m.rawJson;

    // 纯 C++ 项目：无 .x 入口/导出面，整目录普通函数自动导出为一个 .so/架构。
    if (m.isCpp) {
        std::vector<uint8_t> buildArches = targetArches.empty()
            ? std::vector<uint8_t>{pkgCurrentArch()} : targetArches;
        std::string mk = makefileArg.empty() ? m.makefile : makefileArg;
        if (!mk.empty() && mk.find('/') != 0 && mk.find(':') == std::string::npos)
            mk = dir + "/" + mk;   // 相对清单目录
        std::string cxxDir = dir + "/.c++";
        for (uint8_t a : buildArches) {
            std::string tmpSo = tmpDir() + "/xen_cpp_XXXXXX.so";
            if (mkstemps(&tmpSo[0], 3) < 0) { cli_style::err("临时文件创建失败\n"); return 1; }
            std::string cerr;
            if (!pkgCompileCppExt(cxxDir, tmpSo, &cerr, a, mk, m.name, true)) {
                cli_style::err("编译 %s C++ 扩展失败: %s\n", pkgArchName(a), cerr.c_str());
                unlink(tmpSo.c_str());
                return 1;
            }
            std::vector<uint8_t> so;
            pkgReadFile(tmpSo, so);
            unlink(tmpSo.c_str());
            XeFile f;
            f.path = std::string("c++/") + pkgArchName(a) + "/" + m.name + ".so";
            f.kind = 2; f.arch = a;
            size_t soSize = so.size();
            f.data = std::move(so);
            pkg.files.push_back(std::move(f));
            printf("  %s  %zu 字节\n", f.path.c_str(), soSize);
        }
        auto blob = xeWrite(pkg);
        if (outPath.empty()) outPath = m.name + ".xe";
        if (!pkgWriteFile(outPath, blob.data(), blob.size())) {
            cli_style::err("无法写入 '%s'\n", outPath.c_str()); return 1;
        }
        cli_style::ok("已打包纯 C++ 扩展 %s（%zu 字节，integrity sha256-%s）\n",
               outPath.c_str(), blob.size(),
               pkgSha256Hex(std::string(blob.begin(), blob.end())).c_str());
        return 0;
    }

    // 1) 导出面 export.x → export.e（严格模式：重名导出报错）
    //    纯原生包（native:true）API 全由 c++/<arch>/*.so 提供，不生成 export.e，
    //    这样 import 会直接走原生扩展加载路径（VM.builtinModule）。
    if (!m.isNative) {
        IRProgram p;
        compileOrDie(dir + "/" + m.exportFile, noOpt, true, p);
        p.pkgName = m.name;
        p.pkgVersion = m.version;
        XeFile f;
        f.path = "export.e";
        f.kind = 1;
        f.arch = XE_ARCH_ANY;
        f.data = serializeIR(p);
        pkg.files.push_back(std::move(f));
        printf("  export.e  导出 %zu 项\n", p.exports.size());
    } else {
        printf("  (native 包：跳过 export.e，API 由 C++ 扩展提供)\n");
    }
    // 2) 入口与其余 src/*.x → module/<名>.e
    {
        IRProgram p;
        compileOrDie(dir + "/" + m.entry, noOpt, false, p);
        p.pkgName = m.name;
        p.pkgVersion = m.version;
        XeFile f;
        std::string entryBase = m.entry;
        auto slash = entryBase.find_last_of('/');
        if (slash != std::string::npos) entryBase = entryBase.substr(slash + 1);
        auto dot = entryBase.rfind('.');
        if (dot != std::string::npos) entryBase = entryBase.substr(0, dot);
        f.path = "module/" + entryBase + ".e";
        f.kind = 0;
        f.arch = XE_ARCH_ANY;
        f.data = serializeIR(p);
        printf("  %s  %zu 字节\n", f.path.c_str(), f.data.size());
        pkg.files.push_back(std::move(f));
    }
    // 3) C++ 扩展：清单 cxx + 自动扫描 .c++/*.cpp / .c++/<arch>/*.so
    //    （纯 .x 模块把 .c++/ 目录删了即可 —— 无扩展就不打包、安装也不校验）
    std::vector<std::string> cxxNames = m.cxx;
    {
        std::string cxxDir = dir + "/.c++";
        DIR* d = opendir(cxxDir.c_str());
        if (d) {
            while (struct dirent* e = readdir(d)) {
                std::string fn = e->d_name;
                if (fn.size() > 4 && fn.substr(fn.size() - 4) == ".cpp") {
                    std::string base = fn.substr(0, fn.size() - 4);
                    if (std::find(cxxNames.begin(), cxxNames.end(), base) == cxxNames.end())
                        cxxNames.push_back(base);
                } else if (fn.size() > 3 && fn.substr(fn.size() - 3) == ".so") {
                    std::string base = fn.substr(0, fn.size() - 3);
                    if (std::find(cxxNames.begin(), cxxNames.end(), base) == cxxNames.end())
                        cxxNames.push_back(base);
                }
            }
            closedir(d);
        }
    }
    // 编译目标：--targets 指定则用之，否则沿用当前平台（向后兼容）
    std::vector<uint8_t> buildArches = targetArches.empty()
        ? std::vector<uint8_t>{pkgCurrentArch()} : targetArches;
    // 单平台模式：强制只构建/收集指定平台，忽略 --targets 与其它平台的预编译产物。
    uint8_t singleArch = pkgCurrentArch();
    if (singlePlatform && !singleArchArg.empty()) {
        bool ok = false;
        singleArch = pkgArchFromName(singleArchArg, &ok);
        if (!ok || singleArch == XE_ARCH_ANY) {
            cli_style::err("未知单平台 '%s'\n", singleArchArg.c_str());
            return 2;
        }
    }
    if (singlePlatform) buildArches = std::vector<uint8_t>{singleArch};
    const uint8_t onlyArch = singlePlatform ? singleArch : XE_ARCH_ANY;
    std::set<std::string> seenPaths;
    auto addSo = [&](uint8_t a, const std::string& cn, std::vector<uint8_t> data) {
        if (onlyArch != XE_ARCH_ANY && a != onlyArch) return;  // 单平台：丢弃其它架构
        std::string path = std::string("c++/") + pkgArchName(a) + "/" + cn + ".so";
        if (!seenPaths.insert(path).second) return;
        XeFile f;
        f.path = path; f.kind = 2; f.arch = a; f.data = std::move(data);
        pkg.files.push_back(std::move(f));
        printf("  c++/%s/%s.so\n", pkgArchName(a), cn.c_str());
    };
    // native/普通模块也支持自定义 Makefile（与 cpp:true 分支同一语义）：
    // 复杂原生包（如把整个 C++ 引擎编进桥接 .so）靠它注入多文件编译。
    // 清单 "makefile" 字段与命令行 -m 均可，命令行优先；相对清单目录解析。
    std::string mk = makefileArg.empty() ? m.makefile : makefileArg;
    if (!mk.empty() && mk.find('/') != 0 && mk.find(':') == std::string::npos)
        mk = dir + "/" + mk;
    for (auto& cn : cxxNames) {
        std::string srcPath = dir + "/.c++/" + cn + ".cpp";
        bool haveSrc = access(srcPath.c_str(), R_OK) == 0;
        // 1) 先收目录里所有现成的预编译产物（含 bionic），按 arch 目录名识别
        {
            DIR* d = opendir((dir + "/.c++").c_str());
            if (d) {
                while (struct dirent* e = readdir(d)) {
                    std::string sub = e->d_name;
                    if (sub == "." || sub == "..") continue;
                    bool ok = false;
                    uint8_t a = pkgArchFromName(sub, &ok);
                    if (!ok || a == XE_ARCH_ANY) continue;  // 只认 <arch>/ 目录
                    std::vector<uint8_t> b;
                    if (pkgReadFile(dir + "/.c++/" + sub + "/" + cn + ".so", b))
                        addSo(a, cn, std::move(b));
                }
                closedir(d);
            }
        }
        // 2) 对未在目录中预置产物的目标，从 .cpp 交叉编译
        for (uint8_t a : buildArches) {
            std::string path = std::string("c++/") + pkgArchName(a) + "/" + cn + ".so";
            if (seenPaths.count(path)) continue;
            // 平铺 .so 视为当前平台产物（仅旧布局兼容）
            if (a == pkgCurrentArch()) {
                std::vector<uint8_t> flat;
                if (pkgReadFile(dir + "/.c++/" + cn + ".so", flat)) { addSo(a, cn, std::move(flat)); continue; }
            }
            if (!haveSrc) {
                cli_style::err("目标 %s 缺预编译 .so，且 .c++/%s.cpp 不存在\n",
                        pkgArchName(a), cn.c_str());
                return 1;
            }
            std::string tmpSo = tmpDir() + "/xen_pack_XXXXXX.so";
            if (mkstemps(&tmpSo[0], 3) < 0) { cli_style::err("临时文件创建失败\n"); return 1; }
            std::string cerr;
            bool compiled;
            if (!mk.empty()) {
                // 自定义 Makefile：native 包自带 lax_extension_register，关掉自动导出桩
                compiled = pkgCompileCppExt(dir + "/.c++", tmpSo, &cerr, a, mk, cn, false);
            } else {
                compiled = pkgCompileCxx(srcPath, tmpSo, &cerr, a);
            }
            if (!compiled) {
                cli_style::err("交叉编译 %s 失败: %s\n", pkgArchName(a), cerr.c_str());
                unlink(tmpSo.c_str());
                return 1;
            }
            std::vector<uint8_t> so;
            pkgReadFile(tmpSo, so);
            unlink(tmpSo.c_str());
            addSo(a, cn, std::move(so));
        }
    }

    // 4) 随包数据文件：包目录下 assets/ 递归收集为 kind=4（安装端原样落地，保留子目录）。
    //    供原生包携带运行时依赖（如 @rxlang/tcc 的 libtcc.so 与 tccdata/）。
    {
        std::string assetsDir = dir + "/assets";
        struct stat st{};
        if (::stat(assetsDir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            // 简单的递归收集（深度优先）；用 lambda 自引用
            std::function<void(const std::string&, const std::string&)> walk =
                [&](const std::string& diskDir, const std::string& relPrefix) {
                    DIR* d = opendir(diskDir.c_str());
                    if (!d) return;
                    while (struct dirent* e = readdir(d)) {
                        std::string fn = e->d_name;
                        if (fn == "." || fn == "..") continue;
                        std::string disk = diskDir + "/" + fn;
                        std::string rel = relPrefix.empty() ? fn : relPrefix + "/" + fn;
                        struct stat s2{};
                        if (::stat(disk.c_str(), &s2) != 0) continue;
                        if (S_ISDIR(s2.st_mode)) {
                            walk(disk, rel);
                        } else if (S_ISREG(s2.st_mode)) {
                            std::vector<uint8_t> b;
                            if (pkgReadFile(disk, b)) {
                                XeFile f;
                                f.path = "assets/" + rel;
                                f.kind = 4;
                                f.data = std::move(b);
                                pkg.files.push_back(std::move(f));
                                printf("  assets/%s\n", rel.c_str());
                            }
                        }
                    }
                    closedir(d);
                };
            walk(assetsDir, "");
        }
    }

    auto blob = xeWrite(pkg);
    if (outPath.empty()) {
        outPath = m.name + ".xe";
        if (singlePlatform) outPath = m.name + "-" + pkgArchName(singleArch) + ".xe";
    }
    if (!pkgWriteFile(outPath, blob.data(), blob.size())) {
        cli_style::err("无法写入 '%s'\n", outPath.c_str());
        return 1;
    }
    cli_style::ok("已打包 %s（%zu 字节，文件 %zu，integrity sha256-%s）\n",
           outPath.c_str(), blob.size(), pkg.files.size(),
           pkgSha256Hex(std::string(blob.begin(), blob.end())).c_str());
    return 0;
}

// ---------------------------------------------------------------- install
static std::string xenRegistryBase();      // 前置声明：registry API 地址（优先 XEN_REGISTRY_URL）
static int cmdAdd(int argc, char** argv);  // 前置声明：installProjectDeps 复用其下载/落地流程
static bool xenHttpGet(const std::string& url, const std::string& out, int timeout = 60);
static void xgitRecord(const std::string& op, const std::string& scope, const std::string& name,
                       const std::string& ver, const std::string& sourceHash);  // 前置声明

// 无参数 install：解析项目 x.json / x.mod.json 的 deps，逐个从 registry 安装并生成 x.lock.json。
// 依赖键支持 "scope/name"、"@scope/name"、"@scope/name@ver"；值可为版本或 range（暂按精确版本处理，"*"/"latest"/range 取 latest）。
static int installProjectDeps(bool local) {
    PkgManifest m;
    std::string perr;
    if (!pkgLoadManifest(".", m, &perr)) {
        cli_style::err("%s\n", perr.c_str()); return 1;
    }
    if (m.deps.empty()) {
        printf("项目清单没有依赖（x.json 的 deps/dependencies 为空）\n");
        return 0;
    }
    printf("解析 %zu 个依赖（%s）…\n", m.deps.size(), m.rawJson.empty() ? "x.json" : "manifest");
    int failed = 0, done = 0;
    for (auto& kv : m.deps) {
        std::string spec = kv.first;
        if (!spec.empty() && spec[0] != '@') spec = "@" + spec;
        // 版本：值若是 semver 数字开头则拼到 spec；否则（* / ^ / ~ / latest）交给 add 取 latest
        std::string want = kv.second;
        bool exact = !want.empty() && isdigit((unsigned char)want[0]);
        if (exact) spec += "@" + want;
        std::string p0 = "xen", p1 = "add", p3 = "--local";
        int rc;
        if (local) {
            char* av[] = { (char*)p0.c_str(), (char*)p1.c_str(), (char*)spec.c_str(), (char*)p3.c_str() };
            rc = cmdAdd(4, av);
        } else {
            char* av[] = { (char*)p0.c_str(), (char*)p1.c_str(), (char*)spec.c_str() };
            rc = cmdAdd(3, av);
        }
        if (rc == 0) { done++; }
        else { fprintf(stderr, "依赖 %s 安装失败\n", spec.c_str()); failed++; }
    }
    printf("依赖安装完成：成功 %d，失败 %d；锁定文件 x.lock.json 已更新\n", done, failed);
    return failed ? 1 : 0;
}

static int cmdInstall(int argc, char** argv) {
    std::string xePath;
    bool local = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--local") local = true;
        else if (xePath.empty()) xePath = a;
    }
    if (xePath.empty()) {
        // 无参数 → 项目依赖安装（解析 x.json + 生成 x.lock.json）
        return installProjectDeps(local);
    }
    std::vector<uint8_t> blob;
    if (!pkgReadFile(xePath, blob)) {
        cli_style::err("无法读取 '%s'\n", xePath.c_str());
        return 1;
    }
    XePkg pkg;
    std::string err;
    if (!xeRead(blob, pkg, &err)) {
        cli_style::err("%s\n", err.c_str());
        return 1;
    }
    // 解析元信息
    std::string name, version, cxxList;
    {
        try {
            auto j = nlohmann::json::parse(pkg.manifestJson);
            name = j.value("name", "");
            version = j.value("version", "0.0.0");
            if (j.contains("cxx") && j["cxx"].is_array())
                for (auto& c : j["cxx"]) if (c.is_string()) cxxList += c.get<std::string>() + " ";
        } catch (...) {
            cli_style::err(".xe 元信息不是有效 JSON\n");
            return 1;
        }
    }
    if (name.empty()) {
        cli_style::err(".xe 元信息缺少 name\n");
        return 1;
    }
    // C++ 扩展：只取当前平台；包里有扩展但没有当前平台产物时报错
    std::vector<XeFile*> soFiles;
    bool hasAnySo = false;
    std::string availArches;
    for (auto& f : pkg.files) {
        if (f.kind != 2) continue;
        hasAnySo = true;
        std::string an = pkgArchName(f.arch);
        if (availArches.find(an) == std::string::npos) {
            if (!availArches.empty()) availArches += ", ";
            availArches += an;
        }
        if (f.arch == pkgCurrentArch() || f.arch == XE_ARCH_ANY) soFiles.push_back(&f);
    }
    if (hasAnySo && soFiles.empty()) {
        cli_style::err("包 '%s' 含 C++ 扩展，但没有当前平台(%s)的产物（包内可用平台：%s）\n",
                name.c_str(), pkgArchName(pkgCurrentArch()), availArches.c_str());
        return 1;
    }
    std::string dest = pkgModuleDir(name, local);
    // 重新安装：清掉旧目录
    std::string rmCmd = "rm -rf '" + dest + "'";
    if (system(rmCmd.c_str()) != 0) { /* 尽力而为 */ }
    if (!pkgMkdirs(dest)) {
        cli_style::err("无法创建 %s\n", dest.c_str());
        return 1;
    }
    // meta.json
    pkgWriteFile(dest + "/meta.json", pkg.manifestJson.data(), pkg.manifestJson.size());
    for (auto& f : pkg.files) {
        if (f.kind == 2) {
            // C++ 扩展只落当前平台
            if (f.arch != pkgCurrentArch() && f.arch != XE_ARCH_ANY) continue;
            std::string soPath = dest + "/c++/" + pkgArchName(pkgCurrentArch()) + "/" + f.path.substr(f.path.find_last_of('/') + 1);
            pkgMkdirs(dest + "/c++/" + pkgArchName(pkgCurrentArch()));
            pkgWriteFile(soPath, f.data.data(), f.data.size());
        } else {
            std::string p = dest + "/" + f.path;
            auto slash = p.find_last_of('/');
            if (slash != std::string::npos) pkgMkdirs(p.substr(0, slash));
            pkgWriteFile(p, f.data.data(), f.data.size());
        }
    }
    // 记入当前项目 x.lock.json（npm lock 式）
    std::string integrity = "sha256-" + pkgSha256Hex(std::string(blob.begin(), blob.end()));
    // 安装目录也留一份完整性指纹：build 时据此校验 lock 记录是否被换过依赖。
    pkgWriteFile(dest + "/.integrity", integrity.data(), integrity.size());
    PkgManifest pm;
    std::string perr;
    if (pkgLoadManifest(".", pm, &perr)) {
        pkgUpdateLockEntry(".", name, version, integrity);
    }
    cli_style::ok("已安装 %s %s → %s\n", name.c_str(), version.c_str(), dest.c_str());
    printf("全局可用：%s 项目里 import %s 即可\n", local ? "本" : "", name.c_str());
    // .xgit：从 .xe 元信息里尽量取 source_hash（发布时写入），无则留空
    {
        std::string sh, sc;
        try {
            auto j = nlohmann::json::parse(pkg.manifestJson);
            if (j.contains("source_hash") && j["source_hash"].is_string()) sh = j["source_hash"].get<std::string>();
            if (j.contains("scope") && j["scope"].is_string()) sc = j["scope"].get<std::string>();
        } catch (...) {}
        if (sc.empty()) sc = "-";
        xgitRecord("install", sc, name, version, sh);
    }
    return 0;
}

// ---------------------------------------------------------------- 源缓存 / .xgit 辅助
// 缓存文件名按 source_hash 前 16 位 + 当前平台区分（同一源不同平台的 .xe 不同，避免串台）；
// sidecar 记录完整 source_hash + sha256 + 下载时间。
static std::string srcCacheFile(const std::string& scope, const std::string& name,
                                const std::string& ver, const std::string& sourceHash,
                                const std::string& arch) {
    std::string shortHash = sourceHash.size() >= 16 ? sourceHash.substr(0, 16) : (sourceHash.empty() ? "nohash" : sourceHash);
    return pkgSourceCacheDir(scope, name) + "/" + ver + "-" + shortHash + "-" + arch + ".xe";
}
// 若本地缓存存在且 source_hash 与服务端一致，直接复用（跳过下载）。
static bool sourceCacheHit(const std::string& cacheXe, const std::string& sourceHash) {
    if (access(cacheXe.c_str(), R_OK) != 0) return false;
    std::string metaPath = cacheXe + ".meta";
    std::string meta = readSmallFile(metaPath);
    try {
        auto j = nlohmann::json::parse(meta);
        return j.value("source_hash", "") == sourceHash;
    } catch (...) { return false; }
}
static void sourceCacheStore(const std::string& cacheXe, const std::string& sourceHash,
                             const std::string& sha256, const std::vector<uint8_t>& blob) {
    auto slash = cacheXe.find_last_of('/');
    if (slash != std::string::npos) pkgMkdirs(cacheXe.substr(0, slash));
    if (!pkgWriteFile(cacheXe, blob.data(), blob.size())) return;
    nlohmann::json j = {
        {"source_hash", sourceHash}, {"sha256", sha256},
        {"size", blob.size()}, {"cached_at", "local"}
    };
    std::string s = j.dump();
    pkgWriteFile(cacheXe + ".meta", s.data(), s.size());
}

// .xgit：追加一条版本历史记录（与 git 提交历史对应的本地账本）
static void xgitRecord(const std::string& op, const std::string& scope, const std::string& name,
                       const std::string& ver, const std::string& sourceHash) {
    if (pkgMkdirs(xgitDir())) {
        nlohmann::json rec = {
            {"op", op}, {"package", "@" + scope + "/" + name},
            {"version", ver}, {"source_hash", sourceHash},
            {"at", time(nullptr)}, {"git_head", ""}
        };
        // 记录当前 git HEAD（若在项目 git 仓库内），与 git 版本对应
        FILE* fp = popen("git rev-parse --short HEAD 2>/dev/null", "r");
        if (fp) {
            char buf[64] = {0};
            if (fgets(buf, sizeof buf, fp)) {
                std::string h(buf);
                while (!h.empty() && (h.back() == '\n' || h.back() == '\r')) h.pop_back();
                rec["git_head"] = h;
            }
            pclose(fp);
        }
        std::string line = rec.dump() + "\n";
        FILE* f = fopen((xgitDir() + "/history.jsonl").c_str(), "a");
        if (f) { fwrite(line.data(), 1, line.size(), f); fclose(f); }
        // 更新 index.json：当前已安装版本快照
        nlohmann::json idx = nlohmann::json::object();
        std::string ip = xgitDir() + "/index.json";
        std::string cur = readSmallFile(ip);
        try { if (!cur.empty()) idx = nlohmann::json::parse(cur); } catch (...) { idx = nlohmann::json::object(); }
        idx["@" + scope + "/" + name] = {{"version", ver}, {"source_hash", sourceHash}, {"op", op}};
        std::string out = idx.dump(2) + "\n";
        pkgWriteFile(ip, out.data(), out.size());
    }
}

// ---------------------------------------------------------------- add（从 registry 安装包）
static int cmdAdd(int argc, char** argv) {
    std::string spec;
    bool local = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--local") local = true;
        else if (spec.empty()) spec = a;
    }
    // 解析 @scope/name[@ver]
    std::string s = spec;
    if (!s.empty() && s[0] == '@') s.erase(s.begin());
    std::string ver;
    auto at = s.rfind('@');
    if (at != std::string::npos) { ver = s.substr(at + 1); s = s.substr(0, at); }
    auto slash = s.find('/');
    if (s.empty() || slash == std::string::npos || slash == 0 || slash + 1 >= s.size()) {
        printUsageError("add");
        return 2;
    }
    std::string scope = s.substr(0, slash), name = s.substr(slash + 1);

    std::string base = xenRegistryBase();

    std::string tplS = tmpDir() + "/xen_add_XXXXXX";
    std::vector<char> tplBuf(tplS.begin(), tplS.end());
    tplBuf.push_back('\0');
    if (!mkdtemp(tplBuf.data())) { cli_style::err("无法创建临时目录（TMPDIR=%s）\n", tmpDir().c_str()); return 1; }
    std::string tmp = tplBuf.data();
    TmpDirCleanup tmpCleanup{tmp};

    // 未指定版本 → 取 latest
    if (ver.empty()) {
        if (!xenHttpGet(base + "/v1/pkgs/" + scope + "/" + name, tmp + "/meta")) {
            cli_style::err("查询包信息失败\n"); return 1;
        }
        try {
            auto j = nlohmann::json::parse(readSmallFile(tmp + "/meta"));
            auto vs = j.value("versions", nlohmann::json::array());
            if (vs.empty()) { cli_style::err("包没有任何版本\n"); return 1; }
            ver = vs.back().get<std::string>();
        } catch (...) { cli_style::err("包信息解析失败\n"); return 1; }
    }

    // 取版本详情（urls / sha256 / size）
    {
        if (!xenHttpGet(base + "/v1/pkgs/" + scope + "/" + name + "/" + ver, tmp + "/ver")) {
            cli_style::err("查询版本 %s 失败\n", ver.c_str()); return 1;
        }
    }
    nlohmann::json vj;
    try { vj = nlohmann::json::parse(readSmallFile(tmp + "/ver")); }
    catch (...) { cli_style::err("版本信息解析失败\n"); return 1; }
    if (vj.contains("error")) {
        cli_style::err("%s\n", vj["error"].value("message", "registry 返回错误").c_str());
        return 1;
    }
    std::string sha = vj.value("sha256", "");
    // source_hash：服务端新增的可下载源指纹；老服务端没有则用 sha256 兜底
    std::string sourceHash = vj.value("source_hash", "");
    if (sourceHash.empty()) sourceHash = sha;
    auto urls = vj.value("urls", nlohmann::json::array());
    if (sha.empty() || urls.empty()) { cli_style::err("版本信息缺 sha256/urls\n"); return 1; }

    // ① 先挑当前平台对应的下载源，再做缓存/下载与摘要校验。
    //    优先级：当前平台单平台包 > platform=any 全平台包 > 旧格式(platform=github|gitee)。
    //    若 urls 明确列出了平台化产物却没有当前平台的条目，直接报错，绝不下载错误架构的包
    //    （否则可能出现"sha256 校验通过"后才在 install 阶段报无当前平台产物的误导）。
    std::string curArch = pkgArchName(pkgCurrentArch());
    std::vector<std::string> picked, exactUrls, anyUrls, legacyUrls;
    std::string exactSha, anySha, availArches;
    bool hasPlatformEntries = false;
    for (auto& u : urls) {
        std::string p = u.value("platform", "");
        std::string url = u.value("url", "");
        if (url.empty()) continue;
        bool ok = false;
        uint8_t a = pkgArchFromName(p, &ok);
        if (!ok) { legacyUrls.push_back(url); continue; }
        hasPlatformEntries = true;
        if (a != XE_ARCH_ANY) {
            if (availArches.find(p) == std::string::npos) {
                if (!availArches.empty()) availArches += ", ";
                availArches += p;
            }
            if (a == pkgCurrentArch()) {
                exactUrls.push_back(url);
                if (exactSha.empty()) exactSha = u.value("sha256", "");
            }
        } else if (p == "any") {
            anyUrls.push_back(url);
            if (anySha.empty()) anySha = u.value("sha256", "");
        } else {
            legacyUrls.push_back(url);
        }
    }
    if (!exactUrls.empty()) {
        picked = exactUrls;
        if (!exactSha.empty()) sha = exactSha;   // 单平台包自带摘要，优先于版本级（全平台包）摘要
    } else if (!anyUrls.empty()) {
        picked = anyUrls;
        cli_style::note("当前平台(%s)无单平台包，改用全平台包\n", curArch.c_str());
        if (!anySha.empty()) sha = anySha;
    } else if (!hasPlatformEntries) {
        picked = legacyUrls;                     // 兼容老 registry：platform=github|gitee 或缺失
    } else {
        cli_style::err("包 '%s' %s 没有当前平台(%s)的预编译产物（可用平台：%s）\n",
                name.c_str(), ver.c_str(), curArch.c_str(), availArches.c_str());
        return 1;
    }
    if (picked.empty()) { cli_style::err("版本信息缺可用下载源\n"); return 1; }

    // ② 本地源缓存：source_hash 与服务端一致且摘要匹配目标平台 → 直接复用，跳过网络下载
    std::string cacheXe = srcCacheFile(scope, name, ver, sourceHash, curArch);
    std::string xe = tmp + "/pkg.xe";
    bool fromCache = false;
    if (sourceCacheHit(cacheXe, sourceHash)) {
        std::vector<uint8_t> cb;
        if (pkgReadFile(cacheXe, cb)) {
            std::string actual = pkgSha256Hex(std::string(cb.begin(), cb.end()));
            if (actual == sha) {
                cli_style::note("命中本地源缓存 %s\n", cacheXe.c_str());
                pkgWriteFile(xe, cb.data(), cb.size());
                fromCache = true;
            }
        }
    }

    if (!fromCache) {
        // 镜像、下载器优先级与自定义下载逻辑统一由 .x/d/d.json + .x/d/d.x 决定
        DlConfig dlCfg = dlConfigLoad();
        std::vector<std::string> candidates = dlMirrorUrls(dlCfg, picked);
        if (!dlDownloadCandidates(candidates, xe, sha)) {
            if (dlWasInterrupted()) return 130;   // 用户 Ctrl+C 取消
            cli_style::err("所有下载源均失败\n"); return 1;
        }
    }

    // 校验 sha256（针对所选平台包）
    {
        std::vector<uint8_t> b;
        pkgReadFile(xe, b);
        std::string actual = pkgSha256Hex(std::string(b.begin(), b.end()));
        if (actual != sha) {
            cli_style::err("sha256 校验失败（期望 %s，实际 %s）\n", sha.substr(0, 16).c_str(), actual.substr(0, 16).c_str());
            return 1;
        }
        cli_style::note("sha256 校验通过 %s\n", actual.substr(0, 16).c_str());
        if (!fromCache) {
            std::vector<uint8_t> cb;
            if (pkgReadFile(xe, cb)) sourceCacheStore(cacheXe, sourceHash, sha, cb);
        }
    }

    // 复用 install 的落地逻辑（伪造 argv）
    std::string p0 = "xen", p1 = "install", p3 = "--local";
    int rc;
    if (local) {
        char* av[] = { (char*)p0.c_str(), (char*)p1.c_str(), (char*)xe.c_str(), (char*)p3.c_str() };
        rc = cmdInstall(4, av);
    } else {
        char* av[] = { (char*)p0.c_str(), (char*)p1.c_str(), (char*)xe.c_str() };
        rc = cmdInstall(3, av);
    }
    unlink(xe.c_str());
    if (rc == 0) xgitRecord("add", scope, name, ver, sourceHash);
    return rc;
}

// ---------------------------------------------------------------- 本地包管理：list / remove
static bool xenParseSpec(const std::string& spec, std::string& scope, std::string& name, std::string& ver);  // 前置声明
static std::string xenPathJoin(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

// 递归删除目录（dirent 实现，避免引入 <filesystem> 以兼容旧 libstdc++）
static bool rmTree(const std::string& path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return true;  // 不存在视为已删
    if (!S_ISDIR(st.st_mode)) return unlink(path.c_str()) == 0;
    DIR* d = opendir(path.c_str());
    if (!d) return false;
    struct dirent* e;
    bool ok = true;
    while ((e = readdir(d)) != nullptr) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        if (!rmTree(xenPathJoin(path, n))) ok = false;
    }
    closedir(d);
    if (rmdir(path.c_str()) != 0) ok = false;
    return ok;
}

// xen list [--local]：列出已安装包（读 module/*/meta.json）
static int cmdList(int argc, char** argv) {
    bool local = false;
    for (int i = 2; i < argc; i++) if (std::string(argv[i]) == "--local") local = true;
    std::string root = local ? ".x/module" : xenPathJoin(pkgHome(), "module");
    DIR* d = opendir(root.c_str());
    if (!d) {
        cli_style::note("未安装任何包（%s 不存在）\n", root.c_str());
        return 0;
    }
    struct dirent* e;
    int count = 0;
    struct Entry { std::string name, scope, ver, desc; };
    std::vector<Entry> rows;
    while ((e = readdir(d)) != nullptr) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string mf = xenPathJoin(xenPathJoin(root, n), "meta.json");
        struct stat st;
        if (lstat(mf.c_str(), &st) != 0) continue;
        Entry row; row.name = n;
        try {
            auto j = nlohmann::json::parse(readSmallFile(mf));
            row.scope = j.value("scope", "?");
            row.ver = j.value("version", "?");
            row.desc = j.value("description", "");
        } catch (...) { row.scope = "?"; row.ver = "?"; }
        rows.push_back(row);
    }
    closedir(d);
    std::sort(rows.begin(), rows.end(), [](const Entry& a, const Entry& b) {
        return (a.scope + "/" + a.name) < (b.scope + "/" + b.name);
    });
    if (rows.empty()) { cli_style::note("未安装任何包\n"); return 0; }
    printf("已安装包 (%zu):\n", rows.size());
    for (auto& r : rows) {
        printf("  @%s/%s  %s", r.scope.c_str(), r.name.c_str(), r.ver.c_str());
        if (!r.desc.empty()) {
            std::string ds = r.desc.size() > 48 ? r.desc.substr(0, 45) + "..." : r.desc;
            printf("  — %s", ds.c_str());
        }
        printf("\n");
    }
    return 0;
}

// xen remove @scope/name [--local] [--cache]：卸载本地包（删模块目录，可选删源缓存）
static int cmdRemove(int argc, char** argv) {
    std::string spec;
    bool local = false, cacheOnly = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--local") local = true;
        else if (a == "--cache") cacheOnly = true;
        else if (spec.empty()) spec = a;
    }
    std::string scope, name, ver;
    if (!xenParseSpec(spec, scope, name, ver)) { printUsageError("remove"); return 2; }
    bool removed = false;
    if (!cacheOnly) {
        std::string dir = pkgModuleDir(name, local);
        struct stat st;
        if (lstat(dir.c_str(), &st) == 0) {
            if (!rmTree(dir)) { cli_style::err("删除模块目录失败: %s\n", dir.c_str()); return 1; }
            cli_style::ok("已卸载 @%s/%s（%s）\n", scope.c_str(), name.c_str(), dir.c_str());
            removed = true;
        }
    }
    // 源缓存默认一并清理（避免占用几十 MB）；--cache 只清缓存不删模块
    std::string cache = pkgSourceCacheDir(scope, name);
    struct stat cs;
    if (lstat(cache.c_str(), &cs) == 0) {
        if (!rmTree(cache)) { cli_style::warn("清理源缓存失败: %s\n", cache.c_str()); }
        else if (!removed) cli_style::ok("已清理 @%s/%s 源缓存\n", scope.c_str(), name.c_str());
    }
    if (!removed && !cacheOnly) cli_style::note("@%s/%s 未安装（无需卸载）\n", scope.c_str(), name.c_str());
    xgitRecord("remove", scope, name, ver, "");
    return 0;
}

// ---------------------------------------------------------------- registry CLI 公共 helper
// registry 地址：协议用 XEN_REGISTRY_URL，兼容旧的 XEN_REGISTRY
static std::string xenRegistryBase() {
    const char* e = getenv("XEN_REGISTRY_URL");
    if (!e) e = getenv("XEN_REGISTRY");
    std::string b = e ? e : "https://api.rtcnnavext.de5.net";
    while (!b.empty() && b.back() == '/') b.pop_back();
    return b;
}

static std::string urlEncode(const std::string& s) {
    std::string o;
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
    }
    return o;
}

// 解析 @scope/name[@ver]
static bool xenParseSpec(const std::string& spec, std::string& scope, std::string& name, std::string& ver) {
    std::string s = spec;
    if (!s.empty() && s[0] == '@') s.erase(s.begin());
    ver.clear();
    auto at = s.rfind('@');
    if (at != std::string::npos) { ver = s.substr(at + 1); s = s.substr(0, at); }
    auto slash = s.find('/');
    if (s.empty() || slash == std::string::npos || slash == 0 || slash + 1 >= s.size()) return false;
    scope = s.substr(0, slash);
    name = s.substr(slash + 1);
    return true;
}

// GET 到文件：走 .x/d/d.json 配置的下载器链（wget / curl / builtin）
static bool xenHttpGet(const std::string& url, const std::string& out, int timeout) {
    (void)timeout;
    return dlHttpGet(url, out);
}

// 带 Bearer token 的请求，响应写文件，body 可选回传
static bool xenHttpAuth(const std::string& method, const std::string& url, const std::string& token,
                        const std::string& out, std::string* bodyOut = nullptr) {
    std::string cmd = "curl -sS -X " + method + " --connect-timeout 6 --max-time 60"
                    + " -H 'Authorization: Bearer " + token + "'"
                    + " -o '" + out + "' '" + url + "' 2>/dev/null";
    bool ok = system(cmd.c_str()) == 0;
    if (bodyOut) *bodyOut = readSmallFile(out);
    return ok;
}

static std::string xenErrMsg(const std::string& body) {
    try {
        auto j = nlohmann::json::parse(body);
        if (j.contains("error")) return j["error"].value("message", "registry 返回错误");
    } catch (...) {}
    return body.empty() ? "未知错误" : body;
}

// xen search <kw>
static int cmdSearch(int argc, char** argv) {
    if (argc < 3) { printUsageError("search"); return 2; }
    std::string kw;
    for (int i = 2; i < argc; i++) { if (!kw.empty()) kw += ' '; kw += argv[i]; }
    std::string tpl = tmpDir() + "/xen_search_XXXXXX";
    std::vector<char> buf(tpl.begin(), tpl.end()); buf.push_back('\0');
    if (!mkdtemp(buf.data())) { cli_style::err("无法创建临时目录\n"); return 1; }
    std::string file = std::string(buf.data()) + "/r";
    std::string url = xenRegistryBase() + "/v1/search?q=" + urlEncode(kw) + "&limit=50";
    if (!xenHttpGet(url, file)) { cli_style::err("搜索失败（检查网络或 XEN_REGISTRY_URL）\n"); return 1; }
    nlohmann::json j;
    try { j = nlohmann::json::parse(readSmallFile(file)); }
    catch (...) { cli_style::err("搜索结果解析失败\n"); return 1; }
    auto items = j.value("items", nlohmann::json::array());
    if (items.empty()) { printf("没有找到匹配 \"%s\" 的包\n", kw.c_str()); return 0; }
    printf("找到 %d 个包（关键词: %s）:\n", j.value("total", (int)items.size()), kw.c_str());
    for (auto& it : items) {
        printf("  @%s/%s  %-10s  %s\n",
               it.value("scope", "").c_str(), it.value("name", "").c_str(),
               it.value("latest", "-").c_str(),
               it.value("description", "").c_str());
    }
    return 0;
}

// xen info @scope/name [@ver]
static int cmdInfo(int argc, char** argv) {
    if (argc < 3) { printUsageError("info"); return 2; }
    std::string scope, name, ver;
    if (!xenParseSpec(argv[2], scope, name, ver)) {
        printUsageError("info"); return 2;
    }
    for (int i = 3; i < argc; i++) if (ver.empty()) ver = argv[i];
    std::string tpl = tmpDir() + "/xen_info_XXXXXX";
    std::vector<char> buf(tpl.begin(), tpl.end()); buf.push_back('\0');
    if (!mkdtemp(buf.data())) { cli_style::err("无法创建临时目录\n"); return 1; }
    std::string file = std::string(buf.data()) + "/r";
    std::string url = xenRegistryBase() + "/v1/pkgs/" + scope + "/" + name + (ver.empty() ? "" : "/" + ver);
    if (!xenHttpGet(url, file)) { cli_style::err("查询失败（包不存在或网络错误）\n"); return 1; }
    nlohmann::json j;
    try { j = nlohmann::json::parse(readSmallFile(file)); }
    catch (...) { cli_style::err("结果解析失败\n"); return 1; }
    if (j.contains("error")) { cli_style::err("%s\n", xenErrMsg(j.dump()).c_str()); return 1; }
    printf("@%s/%s\n", scope.c_str(), name.c_str());
    if (ver.empty()) {
        printf("  描述:     %s\n", j.value("description", "").c_str());
        printf("  license:  %s\n", j.value("license", "-").c_str());
        printf("  tags:     %s\n", j.value("tags", nlohmann::json::array()).dump().c_str());
        printf("  repository: %s\n", j.value("repository", "-").c_str());
        auto vs = j.value("versions", nlohmann::json::array());
        printf("  版本(%zu):", vs.size());
        for (auto& v : vs) printf(" %s", v.get<std::string>().c_str());
        printf("\n");
    } else {
        printf("  版本:     %s\n", j.value("version", ver).c_str());
        printf("  sha256:   %s\n", j.value("sha256", "-").c_str());
        printf("  size:     %lld 字节\n", (long long)j.value("size", (long long)0));
        printf("  deps:     %s\n", j.value("deps", nlohmann::json::object()).dump().c_str());
        printf("  下载源:\n");
        for (auto& u : j.value("urls", nlohmann::json::array()))
            printf("    [%s] %s\n", u.value("platform", "?").c_str(), u.value("url", "").c_str());
    }
    return 0;
}

// xen unpublish @scope/name[@ver]
static int cmdUnpublish(int argc, char** argv) {
    if (argc < 3) { printUsageError("unpublish"); return 2; }
    std::string scope, name, ver;
    if (!xenParseSpec(argv[2], scope, name, ver)) {
        printUsageError("unpublish"); return 2;
    }
    for (int i = 3; i < argc; i++) if (ver.empty()) ver = argv[i];
    const char* tok = getenv("XEN_REGISTRY_TOKEN");
    if (!tok || !*tok) { cli_style::err("未设置 XEN_REGISTRY_TOKEN（在 Web UI 创建 token）\n"); return 1; }
    std::string target = "@" + scope + "/" + name + (ver.empty() ? "（整包）" : "@" + ver);
    fprintf(stderr, "确认从 registry 删除 %s？此操作写 24h 墓碑且不可立即重发。[y/N] ", target.c_str());
    char ans[16] = {0};
    if (!fgets(ans, sizeof ans, stdin) || (ans[0] != 'y' && ans[0] != 'Y')) { printf("已取消\n"); return 0; }
    std::string tpl = tmpDir() + "/xen_unpub_XXXXXX";
    std::vector<char> buf(tpl.begin(), tpl.end()); buf.push_back('\0');
    if (!mkdtemp(buf.data())) { cli_style::err("无法创建临时目录\n"); return 1; }
    std::string file = std::string(buf.data()) + "/r";
    std::string url = xenRegistryBase() + "/v1/pkgs/" + scope + "/" + name + (ver.empty() ? "" : "/" + ver);
    std::string body;
    xenHttpAuth("DELETE", url, tok, file, &body);
    if (body.find("\"ok\"") != std::string::npos) { cli_style::ok("已删除 %s\n", target.c_str()); return 0; }
    cli_style::err("%s\n", xenErrMsg(body).c_str());
    return 1;
}

// ---------------------------------------------------------------- publish helper
static std::string jget(const nlohmann::json& j, const char* k, const std::string& d = "") {
    if (j.contains(k) && j[k].is_string()) return j[k].get<std::string>();
    return d;
}

// 运行 shell 命令并把 stdout 存入临时文件，返回 body
static std::string xenShellJson(const std::string& cmd, const std::string& tmp, const char* tag) {
    std::string f = tmp + "/" + tag;
    system((cmd + " > '" + f + "' 2>/dev/null").c_str());
    return readSmallFile(f);
}

static bool parseRepoUrl(const std::string& url, std::string& owner, std::string& repo) {
    std::string s = url;
    auto p = s.find("://");
    if (p != std::string::npos) s = s.substr(p + 3);
    auto slash = s.find('/');
    if (slash == std::string::npos) return false;
    s = s.substr(slash + 1);
    while (!s.empty() && s.back() == '/') s.pop_back();
    if (s.size() >= 4 && s.substr(s.size() - 4) == ".git") s = s.substr(0, s.size() - 4);
    slash = s.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= s.size()) return false;
    owner = s.substr(0, slash); repo = s.substr(slash + 1);
    return true;
}

static std::string platformFromUrl(const std::string& u) {
    if (u.find("github") != std::string::npos) return "github";
    if (u.find("gitee") != std::string::npos) return "gitee";
    return "url";
}

static bool fileShaSize(const std::string& path, std::string& sha, long long& sz) {
    std::vector<uint8_t> b;
    if (!pkgReadFile(path, b)) return false;
    sha = pkgSha256Hex(std::string(b.begin(), b.end()));
    sz = (long long)b.size();
    return true;
}

// 发布 .xe 到 GitHub release，返回下载 URL
static bool ghReleaseUpload(const std::string& repoFull, const std::string& tag, const std::string& token,
                            const std::string& xePath, bool delOld, const std::string& tmp,
                            std::string& outUrl, std::string& outErr) {
    std::string api = "https://api.github.com/repos/" + repoFull;
    std::string asset = xePath.substr(xePath.find_last_of('/') + 1);
    auto auth = "-H 'Authorization: Bearer " + token + "' -H 'Accept: application/vnd.github+json'";
    if (delOld) {
        std::string old = xenShellJson("curl -fsS " + auth + " '" + api + "/releases/tags/" + tag + "'", tmp, "gh_old");
        try {
            int id = nlohmann::json::parse(old).value("id", 0);
            if (id) system(("curl -fsS -X DELETE " + auth + " '" + api + "/releases/" + std::to_string(id) + "' >/dev/null 2>&1").c_str());
        } catch (...) {}
        system(("curl -fsS -X DELETE " + auth + " '" + api + "/git/refs/tags/" + tag + "' >/dev/null 2>&1").c_str());
    }
    std::string body = xenShellJson("curl -fsS " + auth + " '" + api + "/releases/tags/" + tag + "'", tmp, "gh_tag");
    int rid = 0;
    try { rid = nlohmann::json::parse(body).value("id", 0); } catch (...) {}
    if (!rid) {
        std::string payload = "{\"tag_name\":\"" + tag + "\",\"name\":\"" + tag + "\"}";
        body = xenShellJson("curl -fsS -X POST " + auth + " -H 'Content-Type: application/json' -d '" + payload + "' '" + api + "/releases'", tmp, "gh_new");
        try { rid = nlohmann::json::parse(body).value("id", 0); } catch (...) {}
    }
    if (!rid) { outErr = "无法创建/获取 GitHub release（检查 token/repo）"; return false; }
    // 删同名旧 asset（避免 422）
    std::string assets = xenShellJson("curl -fsS " + auth + " '" + api + "/releases/" + std::to_string(rid) + "/assets'", tmp, "gh_assets");
    try {
        for (auto& a : nlohmann::json::parse(assets)) {
            if (jget(a, "name") == asset) {
                int aid = a.value("id", 0);
                if (aid) system(("curl -fsS -X DELETE " + auth + " '" + api + "/releases/assets/" + std::to_string(aid) + "' >/dev/null 2>&1").c_str());
            }
        }
    } catch (...) {}
    body = xenShellJson("curl -fsS -X POST " + auth + " -H 'Content-Type: application/octet-stream' --data-binary @'" + xePath +
                        "' 'https://uploads.github.com/repos/" + repoFull + "/releases/" + std::to_string(rid) + "/assets?name=" + urlEncode(asset) + "'", tmp, "gh_upload");
    try {
        auto j = nlohmann::json::parse(body);
        outUrl = jget(j, "browser_download_url");
        if (!outUrl.empty()) return true;
        outErr = jget(j, "message", "上传响应缺 browser_download_url");
    } catch (...) { outErr = "上传响应解析失败"; }
    return false;
}

// 发布 .xe 到 Gitee release，返回下载 URL
static bool giteeReleaseUpload(const std::string& repoFull, const std::string& tag, const std::string& token,
                               const std::string& xePath, bool delOld, const std::string& tmp,
                               std::string& outUrl, std::string& outErr) {
    std::string api = "https://gitee.com/api/v5/repos/" + repoFull;
    std::string asset = xePath.substr(xePath.find_last_of('/') + 1);
    if (delOld) {
        std::string old = xenShellJson("curl -fsS '" + api + "/releases/tags/" + tag + "?access_token=" + token + "'", tmp, "ge_old");
        try {
            int id = nlohmann::json::parse(old).value("id", 0);
            if (id) system(("curl -fsS -X DELETE '" + api + "/releases/" + std::to_string(id) + "?access_token=" + token + "' >/dev/null 2>&1").c_str());
        } catch (...) {}
    }
    std::string body = xenShellJson("curl -fsS '" + api + "/releases/tags/" + tag + "?access_token=" + token + "'", tmp, "ge_tag");
    int rid = 0;
    try { rid = nlohmann::json::parse(body).value("id", 0); } catch (...) {}
    if (!rid) {
        body = xenShellJson("curl -fsS -X POST '" + api + "/releases' -d 'access_token=" + token + "' -d 'tag_name=" + tag +
                            "' -d 'name=" + tag + "'", tmp, "ge_new");
        try { rid = nlohmann::json::parse(body).value("id", 0); } catch (...) {}
    }
    if (!rid) { outErr = "无法创建/获取 Gitee release（检查 token/repo）"; return false; }
    xenShellJson("curl -fsS -X POST '" + api + "/releases/" + std::to_string(rid) + "/attach_files' -F 'access_token=" + token +
                 "' -F 'file=@" + xePath + "'", tmp, "ge_upload");
    std::string files = xenShellJson("curl -fsS '" + api + "/releases/" + std::to_string(rid) + "/attach_files?access_token=" + token + "'", tmp, "ge_files");
    if (files.find(asset) == std::string::npos) { outErr = "Gitee 附件上传未确认"; return false; }
    outUrl = "https://gitee.com/" + repoFull + "/releases/download/" + tag + "/" + asset;
    return true;
}

// xen publish [--to github,gitee] [--ci|--local] [--force|--republish] [--url U]
//             [--scope S] [--repo O/R] [--xe PATH] [dir]
static int cmdPublish(int argc, char** argv) {
    std::string dir = ".", to, url, scope, repoFull, xePath, urlsJsonArg;
    bool force = false, republish = false, ci = false, local = false;
    bool scopeFromCli = false, toFromCli = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--force") force = true;
        else if (a == "--republish") republish = true;
        else if (a == "--ci") ci = true;
        else if (a == "--local") local = true;
        else if (a == "build") continue;
        else if (a == "--to" && i + 1 < argc) { to = argv[++i]; toFromCli = true; }
        else if (a == "--url" && i + 1 < argc) url = argv[++i];
        // 分平台发布：--urls-json '<[{"platform":"arch","url":"...","sha256":"...","size":N}]>'
        // 每个平台一个单平台 .xe；add 只下载当前平台那个，显著减少下载量。
        else if (a == "--urls-json" && i + 1 < argc) urlsJsonArg = argv[++i];
        else if (a == "--scope" && i + 1 < argc) { scope = argv[++i]; scopeFromCli = true; }
        else if (a == "--repo" && i + 1 < argc) repoFull = argv[++i];
        else if (a == "--xe" && i + 1 < argc) xePath = argv[++i];
        else if (!a.empty() && a[0] != '-') dir = a;
    }
    if (force && republish) { cli_style::err("--force 与 --republish 互斥\n"); return 2; }
    if (ci && local) { cli_style::err("--ci 与 --local 互斥\n"); return 2; }

    PkgManifest m;
    std::string err;
    if (!pkgLoadManifest(dir, m, &err)) { cli_style::err("%s\n", err.c_str()); return 1; }
    if (!m.isModule) { cli_style::err("发布需要模块包（x.mod.json）\n"); return 1; }

    std::string description, license, repository;
    std::vector<std::string> tags, targets, categories;
    try {
        auto j = nlohmann::json::parse(m.rawJson);
        description = jget(j, "description");
        license = jget(j, "license");
        repository = jget(j, "repository");
        if (scope.empty()) scope = jget(j, "scope");
        if (j.contains("tags") && j["tags"].is_array())
            for (auto& t : j["tags"]) if (t.is_string()) tags.push_back(t.get<std::string>());
        if (j.contains("categories") && j["categories"].is_array())
            for (auto& t : j["categories"]) if (t.is_string()) categories.push_back(t.get<std::string>());
        if (j.contains("publish") && j["publish"].is_object()) {
            auto& p = j["publish"];
            if (p.contains("targets") && p["targets"].is_array())
                for (auto& t : p["targets"]) if (t.is_string()) targets.push_back(t.get<std::string>());
        }
    } catch (...) {}

    // publish.README.md：展示页/README 文本（可选，最大 200KB 由服务端再校验）
    std::string readme;
    {
        std::string rp = dir + "/publish.README.md";
        FILE* rf = fopen(rp.c_str(), "rb");
        if (rf) {
            char rbuf[8192]; size_t rn;
            while ((rn = fread(rbuf, 1, sizeof rbuf, rf)) > 0) readme.append(rbuf, rn);
            fclose(rf);
            if (readme.size() > 200 * 1024) readme = readme.substr(0, 200 * 1024);
        }
    }

    if (!to.empty()) {
        targets.clear();
        std::istringstream ss(to); std::string t;
        while (std::getline(ss, t, ',')) if (!t.empty()) targets.push_back(t);
    }
    // CI 模式：从 GitHub Actions 环境变量推断 repo / tag / scope，非交互
    std::string ciTag;
    if (ci) {
        const char* gr = getenv("GITHUB_REPOSITORY");
        if (gr && *gr && repoFull.empty()) repoFull = gr;
        const char* ref = getenv("GITHUB_REF");            // refs/tags/v1.2.3
        if (ref && std::string(ref).rfind("refs/tags/", 0) == 0) {
            ciTag = std::string(ref).substr(strlen("refs/tags/"));
            if (!ciTag.empty() && ciTag[0] == 'v') ciTag.erase(ciTag.begin());
        }
        if (ciTag.empty()) {
            const char* rn = getenv("GITHUB_REF_NAME");    // v1.2.3
            if (rn && *rn) { ciTag = rn; if (!ciTag.empty() && ciTag[0] == 'v') ciTag.erase(ciTag.begin()); }
        }
        if (!ciTag.empty() && ciTag != m.version) {
            cli_style::err("tag 版本 %s 与清单版本 %s 不一致\n", ciTag.c_str(), m.version.c_str());
            return 2;
        }
        if (!ciTag.empty()) {
            if (targets.empty()) targets.push_back("github");  // CI 默认发 GitHub（tag 所在平台）
        }
    }

    if (targets.empty()) targets.push_back("github");
    for (auto& t : targets) if (t != "github" && t != "gitee") {
        cli_style::err("未知发布目标 '%s'（可选 github/gitee）\n", t.c_str()); return 2;
    }

    std::string owner, repo;
    if (!repository.empty()) parseRepoUrl(repository, owner, repo);
    if (repoFull.empty() && !owner.empty()) repoFull = owner + "/" + repo;
    if (repoFull.empty()) { cli_style::err("无法从 repository / GITHUB_REPOSITORY 推断 repo，请用 --repo owner/name\n"); return 2; }
    if (!scopeFromCli) {
        // CI 下优先 GITHUB_REPOSITORY 的 owner，其次清单 repository，最后 repoFull
        const char* gr = getenv("GITHUB_REPOSITORY");
        std::string src = (ci && gr && *gr) ? std::string(gr) : repository;
        std::string o, r;
        if (!src.empty() && parseRepoUrl(src, o, r)) scope = o;
    }
    if (scope.empty()) scope = repoFull.substr(0, repoFull.find('/'));
    if (scope.empty()) { cli_style::err("无法确定 scope，请用 --scope\n"); return 2; }

    const char* xr = getenv("XEN_REGISTRY_TOKEN");
    if (!xr || !*xr) { cli_style::err("未设置 XEN_REGISTRY_TOKEN（Web UI 创建时绑定 scope=%s）\n", scope.c_str()); return 1; }

    std::string tpl = tmpDir() + "/xen_pub_XXXXXX";
    std::vector<char> buf(tpl.begin(), tpl.end()); buf.push_back('\0');
    if (!mkdtemp(buf.data())) { cli_style::err("无法创建临时目录\n"); return 1; }
    std::string tmp = buf.data();

    std::string sha; long long sz = 0;
    nlohmann::json urls = nlohmann::json::array();

    if (!urlsJsonArg.empty()) {
        // 分平台发布：urls-json 每项带 platform/url/sha256/size；版本级 sha/size 取首项（兼容旧字段）
        try {
            urls = nlohmann::json::parse(urlsJsonArg);
        } catch (...) { cli_style::err("--urls-json 不是合法 JSON\n"); return 1; }
        if (!urls.is_array() || urls.empty()) { cli_style::err("--urls-json 需为非空数组\n"); return 1; }
        for (auto& u : urls) {
            if (!u.contains("platform") || !u.contains("url")) { cli_style::err("--urls-json 项缺 platform/url\n"); return 1; }
            if (sha.empty()) { sha = u.value("sha256", ""); sz = u.value("size", (long long)0); }
        }
        if (sha.empty()) { cli_style::err("--urls-json 项缺 sha256\n"); return 1; }
        cli_style::note("分平台发布 %zu 个源: ", urls.size());
        for (auto& u : urls) printf("%s ", u.value("platform", "?").c_str());
        printf("\n");
    } else if (!url.empty()) {
        // 第三方兜底：只提交元信息，从 url 下载算摘要
        std::string localXe = tmp + "/pkg.xe";
        if (!xenHttpGet(url, localXe, 120) || !fileShaSize(localXe, sha, sz)) {
            cli_style::err("无法从 --url 下载 .xe 计算摘要\n"); return 1;
        }
        urls.push_back({{"platform", platformFromUrl(url)}, {"url", url}});
    } else if (force) {
        // force 只改非二进制字段：从库取现有 sha256/size/urls 回填
        std::string vf = tmp + "/v";
        if (!xenHttpGet(xenRegistryBase() + "/v1/pkgs/" + scope + "/" + m.name + "/" + m.version, vf)) {
            cli_style::err("force 需先读取现有版本元信息\n"); return 1;
        }
        auto vj = nlohmann::json::parse(readSmallFile(vf));
        sha = jget(vj, "sha256"); sz = vj.value("size", (long long)0);
        urls = vj.value("urls", nlohmann::json::array());
    } else {
        // 正常/republish：先校验各平台 token，再 pack，发 release
        for (auto& t : targets) {
            const char* tk = getenv(t == "github" ? "XEN_GITHUB_TOKEN" : "XEN_GITEE_TOKEN");
            if (!tk || !*tk) { cli_style::err("%s 发布需要 XEN_%s_TOKEN\n", t.c_str(), t == "github" ? "GITHUB" : "GITEE"); return 1; }
        }
        std::string xe = tmp + "/" + m.name + "-" + m.version + ".xe";
        // 优先复用 --xe 指定的已打包产物（CI 里先 pack --targets 生成多平台包）
        std::string srcXe = xePath;
        if (srcXe.empty() && ci) srcXe = dir + "/" + m.name + "-" + m.version + ".xe";
        if (!srcXe.empty()) {
            std::vector<uint8_t> b;
            if (!pkgReadFile(srcXe, b) || !pkgWriteFile(xe, b.data(), b.size())) {
                cli_style::err("无法读取 --xe 产物 '%s'\n", srcXe.c_str()); return 1;
            }
            printf("复用已打包产物 %s\n", srcXe.c_str());
        } else {
            char* av[] = { (char*)"xen", (char*)"pack", (char*)dir.c_str(), (char*)"-o", (char*)xe.c_str() };
            if (cmdPack(5, av) != 0) { cli_style::err("打包失败\n"); return 1; }
        }
        if (!fileShaSize(xe, sha, sz)) { cli_style::err("摘要计算失败\n"); return 1; }
        std::string tag = "v" + m.version;
        for (auto& t : targets) {
            const char* tk = getenv(t == "github" ? "XEN_GITHUB_TOKEN" : "XEN_GITEE_TOKEN");
            std::string u, e;
            bool ok = t == "github"
                ? ghReleaseUpload(repoFull, tag, tk, xe, republish, tmp, u, e)
                : giteeReleaseUpload(repoFull, tag, tk, xe, republish, tmp, u, e);
            if (!ok) {
                cli_style::err("%s 发布失败: %s\n", t.c_str(), e.c_str());
                if (republish) cli_style::hint("release 可能已删除但 registry 未更新，请修复后重跑 --republish\n");
                return 1;
            }
            urls.push_back({{"platform", t}, {"url", u}});
            cli_style::ok("已上传 %s: %s\n", t.c_str(), u.c_str());
        }
    }

    nlohmann::json deps = nlohmann::json::object();
    for (auto& kv : m.deps) deps[kv.first] = kv.second;
    nlohmann::json catArr = nlohmann::json::array();
    for (auto& c : categories) catArr.push_back(c);
    nlohmann::json body = {
        {"scope", scope}, {"name", m.name}, {"version", m.version},
        {"description", description}, {"tags", tags}, {"categories", catArr}, {"readme", readme},
        {"license", license}, {"repository", repository}, {"deps", deps},
        {"sha256", sha}, {"size", sz},
        {"urls", urls}, {"force", force}, {"republish", republish}
    };
    std::string bs = body.dump();
    std::string bf = tmp + "/body";
    pkgWriteFile(bf, bs.data(), bs.size());
    std::string rf = tmp + "/resp";
    std::string cmd = "curl -sS -X POST -H 'Authorization: Bearer " + std::string(xr) +
                      "' -H 'Content-Type: application/json' --data-binary @'" + bf + "' -o '" + rf +
                      "' '" + xenRegistryBase() + "/v1/publish' 2>/dev/null";
    system(cmd.c_str());
    std::string resp = readSmallFile(rf);
    try {
        auto j = nlohmann::json::parse(resp);
        if (j.contains("version") || j.contains("url")) {
            cli_style::ok("已发布 @%s/%s@%s\n", scope.c_str(), m.name.c_str(), m.version.c_str());
            xgitRecord("publish", scope, m.name, m.version, "");
            return 0;
        }
        cli_style::err("%s\n", xenErrMsg(resp).c_str());
    } catch (...) { cli_style::err("发布响应解析失败: %s\n", resp.substr(0, 160).c_str()); }
    return 1;
}

// ---------------------------------------------------------------- cmd（全局注册指令）
// 注册表的读写统一在 cmds.cpp（~/.x/cmds.json）：
// C++ 扩展指令（xen cmd register）与 x-lang 脚本指令（xen_cmd 语句）共用一张表。
static int cmdCmd(int argc, char** argv) {
    if (argc < 3) {
        printUsageError("cmd");
        return 2;
    }
    std::string sub = argv[2];
    if (sub == "list") {
        std::vector<CmdEntry> entries;
        cmdsLoad(entries);
        if (entries.empty()) { printf("（无注册指令）\n"); return 0; }
        for (auto& e : entries) {
            std::string desc = e.help;
            if (desc.empty()) desc = (e.kind == "script") ? e.script : e.so;
            printf("%-16s %s\n", e.name.c_str(), desc.c_str());
        }
        return 0;
    }
    if (sub == "register" && argc >= 5) {
        std::string name = argv[3], so = argv[4];
        if (access(so.c_str(), R_OK) != 0) {
            cli_style::err("扩展 '%s' 不可读\n", so.c_str());
            return 1;
        }
        std::string err;
        if (!cmdsRegisterSo(name, so, argc >= 6 ? argv[5] : "", &err)) {
            cli_style::err("%s\n", err.c_str());
            return 1;
        }
        cli_style::ok("已注册全局指令 xen %s → %s\n", name.c_str(),
                      (pkgHome() + "/cmds/" + name + ".so").c_str());
        return 0;
    }
    if (sub == "info" && argc >= 4) {
        CmdEntry e;
        if (!cmdsFind(argv[3], e)) {
            cli_style::err("没有注册指令 '%s'\n", argv[3]);
            return 1;
        }
        printf("name: %s\n", e.name.c_str());
        printf("kind: %s\n", e.kind.c_str());
        printf("help: %s\n", e.help.c_str());
        printf("path: %s\n", (e.kind == "script" ? e.script : e.so).c_str());
        return 0;
    }
    if (sub == "remove" && argc >= 4) {
        std::string name = argv[3];
        std::string err;
        if (!cmdsRemove(name, &err)) {
            cli_style::err("%s\n", err.c_str());
            return 1;
        }
        cli_style::ok("已移除全局指令 %s\n", name.c_str());
        return 0;
    }
    printUsageError("cmd");
    return 2;
}

// ---------------------------------------------------------------- update
static int cmdUpdate(int argc, char** argv) {
    // 平台 → release 资产名（与 CI 的命名一致）
    std::string arch;
    FILE* up = popen("uname -m 2>/dev/null", "r");
    char abuf[64] = {0};
    if (up) {
        if (fgets(abuf, sizeof abuf, up)) {
            std::string a = abuf;
            while (!a.empty() && (a.back() == '\n' || a.back() == '\r')) a.pop_back();
            if (a == "x86_64") arch = "linux-x86_64";
            else if (a == "i686" || a == "i386") arch = "linux-i686";
            else if (a == "aarch64" || a == "arm64") arch = "linux-aarch64";
            else if (a.rfind("armv7", 0) == 0 || a == "armv7l" || a == "armv6l" || a == "armv8l") arch = "linux-armv7";
        }
        pclose(up);
    }
    bool bionic = access("/system/bin", F_OK) == 0;
    if (bionic) {
        if (arch == "linux-aarch64") arch = "linux-aarch64-bionic";
        else if (arch == "linux-armv7") arch = "linux-armv7-bionic";
    }
    if (arch.empty()) {
        cli_style::err("无法识别平台（uname -m）\n");
        return 1;
    }
    std::string asset = "xen-" + arch + ".tar.gz";
    // 官方 → .x/d/d.json 的镜像前缀 → Gitee 兜底；下载器与自定义逻辑由 dl.cpp 统一处理。
    DlConfig dlCfg = dlConfigLoad();
    // 用 releases/download/latest（按 tag 名命中滚动构建），不要用 releases/latest/download
    // （后者指「最近发布的正式 release」，会拿到旧包）。
    std::string official = dlCfg.githubOfficial + "rxlang/x-lang/releases/download/latest/";
    std::vector<std::string> urls;
    urls.push_back(official + asset);
    for (auto& m : dlCfg.githubMirrors) urls.push_back(m + official + asset);
    if (dlCfg.useGitee)
        urls.push_back(dlCfg.giteeBase + "/releases/download/latest/" + asset);
    std::string tplS = tmpDir() + "/xen_upd_XXXXXX";
    std::vector<char> tplBuf(tplS.begin(), tplS.end());
    tplBuf.push_back('\0');
    if (mkdtemp(tplBuf.data()) == nullptr) {
        cli_style::err("无法创建临时目录（TMPDIR=%s）\n", tmpDir().c_str());
        return 1;
    }
    std::string tmp = tplBuf.data();
    // 临时目录随函数退出清理（无论成功、失败还是 Ctrl+C 取消都不留垃圾）
    TmpDirCleanup tmpCleanup{tmp};
    std::string tgz = tmp + "/" + asset;
    if (!dlDownloadCandidates(urls, tgz)) {
        if (dlWasInterrupted()) return 130;   // 用户 Ctrl+C 取消，不切换镜像
        cli_style::err("所有镜像都下载失败（可修改 .x/d/d.json 或设置 XEN_MIRRORS）\n");
        return 1;
    }
    // 校验 sha256（镜像同源提供 .sha256；拿不到时告警继续）
    {
        std::vector<uint8_t> b;
        pkgReadFile(tgz, b);
        std::string actual = pkgSha256Hex(std::string(b.begin(), b.end()));
        // 校验文件同样按镜像回退获取（官方不可达时别放弃校验）
        for (auto& u : urls) {
            if (dlHttpGet(u + ".sha256", tmp + "/sum")) break;
            if (dlWasInterrupted()) return 130;
            unlink((tmp + "/sum").c_str());
        }
        if (dlWasInterrupted()) return 130;
        std::string expectLine = readSmallFile(tmp + "/sum");
        if (!expectLine.empty()) {
            if (expectLine.find(actual) == std::string::npos) {
                cli_style::err("sha256 校验失败（期望 %s，实际 %s）\n",
                        expectLine.substr(0, 16).c_str(), actual.c_str());
                return 1;
            }
            cli_style::note("sha256 校验通过 %s\n", actual.substr(0, 16).c_str());
        } else {
            cli_style::warn("未取得 .sha256，跳过校验\n");
        }
    }
    // 解包并替换自身
    std::string unCmd = "tar -xzf '" + tgz + "' -C '" + tmp + "' 2>/dev/null";
    if (system(unCmd.c_str()) != 0) {
        cli_style::err("解包失败\n");
        return 1;
    }
    std::string newBin = tmp + "/xen";
    if (access(newBin.c_str(), X_OK) != 0) {
        // 兼容旧命名
        newBin = tmp + "/lax";
        if (access(newBin.c_str(), X_OK) != 0) {
            cli_style::err("包里没有 xen 可执行文件\n");
            return 1;
        }
    }
    char selfBuf[4096];
    ssize_t n = readlink("/proc/self/exe", selfBuf, sizeof selfBuf - 1);
    if (n <= 0) {
        cli_style::err("无法定位自身路径\n");
        return 1;
    }
    selfBuf[n] = 0;
    std::string selfPath = selfBuf;
    std::string cmd2 = "cp '" + newBin + "' '" + selfPath + ".new' && chmod +x '" + selfPath +
                       ".new' && mv -f '" + selfPath + ".new' '" + selfPath + "'";
    if (system(cmd2.c_str()) != 0) {
        cli_style::err("替换 %s 失败（权限不足？尝试 sudo）\n", selfPath.c_str());
        return 1;
    }
    cli_style::ok("已更新 %s\n", selfPath.c_str());
    printf("运行 `xen version` 确认新版本。\n");
    (void)argc; (void)argv;
    return 0;
}

// ---------------------------------------------------------------- 动态派发
// 内置命令未命中 → x.json scripts → 全局注册指令
static int tryScript(const std::string& name, int argc, char** argv) {
    PkgManifest m;
    std::string err;
    if (!pkgLoadManifest(".", m, &err)) return -1;
    auto it = m.scripts.find(name);
    if (it == m.scripts.end()) return -1;
    std::string val = it->second;
    // .x 路径 → 直接跑；否则按 shell 命令执行（npm 式 scripts）
    bool isX = val.size() > 2 && val.substr(val.size() - 2) == ".x";
    struct stat st;
    if (!isX && stat(val.c_str(), &st) == 0 && !S_ISDIR(st.st_mode)) isX = true;
    if (isX) {
        std::vector<char*> fake;
        std::string xen = "xen", run = "run";
        std::vector<std::string> store = {xen, run, val};
        for (int i = 2; i < argc; i++) store.push_back(argv[i]);
        fake.push_back(const_cast<char*>(xen.c_str()));
        fake.push_back(const_cast<char*>(run.c_str()));
        for (size_t k = 2; k < store.size(); k++) fake.push_back(const_cast<char*>(store[k].c_str()));
        return cmdRun((int)fake.size(), fake.data());
    }
    std::string cmd = "sh -c '" + val + "'";
    for (int i = 2; i < argc; i++) {
        cmd += " '";
        cmd += argv[i];
        cmd += "'";
    }
    return system(cmd.c_str()) == 0 ? 0 : 1;
}

// 已注册的脚本指令（xen_cmd 语句注册的）：重新运行脚本，
// 由脚本里的 xen_cmd 语句把指令体交给 VM，模块体跑完后回调该指令体。
static int runScriptCommand(const CmdEntry& e, int argc, char** argv) {
    const std::string& script = e.script;
    if (script.empty() || access(script.c_str(), R_OK) != 0) {
        cli_style::err("注册指令 '%s' 的脚本不可用（%s）\n", e.name.c_str(), script.c_str());
        return 1;
    }
    IRProgram prog;
    compileOrDie(script, false, false, prog);
    std::vector<std::string> args;
    args.push_back(e.name);
    for (int i = 2; i < argc; i++) args.push_back(argv[i]);
    return runIR(prog, args, {}, false, 0, false, e.name);
}

static int tryExtCommand(const std::string& name, int argc, char** argv) {
    CmdEntry e;
    if (!cmdsFind(name, e)) return -1;
    if (e.kind == "script") return runScriptCommand(e, argc, argv);
    std::string so = e.so;
    if (so.empty() || access(so.c_str(), R_OK) != 0) {
        cli_style::err("注册指令 '%s' 的扩展不可用（%s）\n", name.c_str(), so.c_str());
        return 1;
    }
    VM vm;
    std::vector<const char*> cargs;
    cargs.push_back(name.c_str());
    for (int i = 2; i < argc; i++) cargs.push_back(argv[i]);
    return runExtCommand(vm, so, (int)cargs.size(), cargs.data());
}

// ---------------------------------------------------------------- main
int main(int argc, char** argv) {
    // ---- 嵌入模式：自身带 IR trailer（xen build 产物）----
    {
        std::vector<uint8_t> irBytes;
        std::string selfPath = "/proc/self/exe";
        if (loadEmbeddedIR(selfPath, irBytes)) {
            try {
                IRProgram prog = deserializeIR(irBytes);
                std::vector<std::string> args;
                args.push_back(selfPath);
                for (int i = 1; i < argc; i++) args.push_back(argv[i]);
                VM vm;
                vm.argv = std::move(args);
                vm.loadEmbeddedExtensions(prog.extensions);
                vm.run(prog);
                return 0;
            } catch (UncaughtException& e) {
                fprintf(stderr, "未捕获的异常: %s\n", e.what());
                printErrorTip(stderr, e.what());
                return 1;
            } catch (XError& e) {
                cli_style::err("%s\n", e.what());
                return 1;
            }
        }
    }

    if (argc < 2) {
        printHelpPage(stdout, 1);
        return 2;
    }
    std::string cmd = argv[1];

    if (cmd == "version" || cmd == "--version" || cmd == "-V") {
        printf("xen 1.0.0 (x-lang)\n");
        // 构建时由 Makefile 注入：一眼看出跑的是不是最新源码（避免"改了没生效"的误会）
#ifdef LAX_COMMIT
        printf("构建: %s", LAX_COMMIT);
#ifdef LAX_BUILD_DATE
        printf(" (%s)", LAX_BUILD_DATE);
#endif
        printf("\n");
#endif
        printf("VM + JIT (x86-64/x86-32/arm64/arm32)\n");
        return 0;
    }
    if (cmd == "help" || cmd == "--help" || cmd == "-h") {
        return cmdHelp(argc, argv);
    }

    if (cmd == "run") return cmdRun(argc, argv);
    if (cmd == "ast") return cmdAst(argc, argv);
    if (cmd == "build") return cmdBuild(argc, argv);
    if (cmd == "init") return cmdInit(argc, argv);
    if (cmd == "pack") return cmdPack(argc, argv);
    if (cmd == "install") return cmdInstall(argc, argv);
    if (cmd == "add") return cmdAdd(argc, argv);
    if (cmd == "list" || cmd == "ls") return cmdList(argc, argv);
    if (cmd == "remove" || cmd == "uninstall" || cmd == "rm") return cmdRemove(argc, argv);
    if (cmd == "search") return cmdSearch(argc, argv);
    if (cmd == "info") return cmdInfo(argc, argv);
    if (cmd == "publish") return cmdPublish(argc, argv);
    if (cmd == "unpublish") return cmdUnpublish(argc, argv);
    if (cmd == "update") return cmdUpdate(argc, argv);
    if (cmd == "cmd") return cmdCmd(argc, argv);

    // 动态派发：x.json scripts → 全局注册指令
    {
        int rc = tryScript(cmd, argc, argv);
        if (rc >= 0) return rc;
        rc = tryExtCommand(cmd, argc, argv);
        if (rc >= 0) return rc;
    }

    fprintf(stderr, "%s未知命令:%s %s（运行 %sxen help%s 查看可用命令）\n",
            col(stderr, cli_style::RED), col(stderr, cli_style::RESET), cmd.c_str(),
            col(stderr, cli_style::CYAN), col(stderr, cli_style::RESET));
    return 2;
}
