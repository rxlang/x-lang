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
#include <nlohmann/json.hpp>
#include <sys/stat.h>
#include <unistd.h>
#include <fstream>
#include <new>
#include <exception>
#include <dirent.h>

using namespace lax;

namespace lax {
const char* embeddedAbiHeader();
int runExtCommand(VM& vm, const std::string& soPath, int argc, const char** argv);
}

static void printSourceLine(const std::string& filename, int targetLine, int targetCol,
                            bool caret);
// 运行时错误输出：消息 + 出错那一行源码 + 回溯（顺序固定，方便对照）
static void printRuntimeError(VM& vm, const char* kind, const std::string& msg);

static std::vector<uint8_t> readBinaryFile(const std::string& path) {
    std::vector<uint8_t> data;
    if (!pkgReadFile(path, data)) {
        fprintf(stderr, "错误: 无法读取 '%s'\n", path.c_str());
        exit(1);
    }
    return data;
}

static const char* USAGE =
    "xen — x 语言统一 CLI（运行 + 包管理，xenon 氙）\n"
    "\n"
    "用法:\n"
    "  xen run [file.x|脚本名] [--ext e.so] [参数...]  编译并运行（VM+JIT）\n"
    "  xen ast <file.x> [--disasm]                     输出 AST（JSON）或反汇编 IR\n"
    "  xen build [file.x|.] [-o 输出] [--ext e.cpp]    打包为独立可执行文件\n"
    "  xen init <name> [--module|--mod]                创建项目 / 模块脚手架\n"
    "  xen pack [build] [path] [-o out.xe]             构建模块并打包为 .xe\n"
    "  xen install <file.xe> [--local]                 安装 .xe 包（默认全局 ~/.x）\n"
    "  xen add @scope/name[@ver] [--local]             从 registry 下载并安装包\n"
    "  xen update                                      更新 x 语言到最新 release\n"
    "  xen cmd list|register <name> <so>|remove <name>  管理全局注册指令\n"
    "  xen version                                     版本信息\n"
    "\n"
    "选项:\n"
    "  --no-opt        关闭编译优化\n"
    "  --trace         执行跟踪（调试）\n"
    "  --jit           强制启用 JIT（默认开启）\n"
    "  --no-jit        禁用 JIT\n"
    "  --jit-threshold N  设置热点阈值（默认 8；1 = 首次调用即编译，用于测试）\n"
    "  --local         install/pack 相对项目本地 .x/module/（默认全局 ~/.x）\n"
    "\n"
    "包机制:\n"
    "  x.json / x.mod.json 清单，x.lock.json 依赖锁；.xe 是自定义二进制容器\n"
    "  （元信息 + .e IR + 各平台 C++ 扩展，按 arch 标记）。安装到 $X_HOME/module/。\n"
    "  运行时 import 解析：内置模块 → 内嵌包 → 项目源码 → 项目 .x/module/ → 全局 $X_HOME/module/。\n"
    "  编译产物缓存在源码旁的 _x_/ 目录（.e），源码不变直接复用。\n";

static std::string readFileOrDie(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        fprintf(stderr, "错误: 无法打开文件 '%s'\n", path.c_str());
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
        fprintf(stderr, "错误: 无法读取自身可执行文件\n");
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
                            bool caret) {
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
    fprintf(stderr, "  %s | %s\n", num.c_str(), line.c_str());
    if (!caret) return;
    int col = exact ? targetCol : (int)line.size() + 1;
    if (col > 0) {
        std::string sp;
        for (int i = 0; i < col - 1 && i < (int)line.size(); i++)
            sp += (line[i] == '\t' ? '\t' : ' ');
        fprintf(stderr, "  %s | %s^\n", pad.c_str(), sp.c_str());
    }
}

static void printSourceContext(const lax::XError& e) {
    printSourceLine(e.filename, e.line, e.col, true);
}

static void printRuntimeError(VM& vm, const char* kind, const std::string& msg) {
    std::string bt = vm.lastBacktrace.empty() ? vm.backtrace() : vm.lastBacktrace;
    fprintf(stderr, "%s: %s\n", kind, msg.c_str());
    printSourceLine(vm.lastErrorFile, vm.lastErrorLine, 0, false);
    if (!bt.empty()) fprintf(stderr, "回溯 (最近调用在上):\n%s", bt.c_str());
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

static int runIR(const IRProgram& prog, std::vector<std::string> args,
                 const std::vector<std::string>& extPaths, bool noJit, uint32_t jitThreshold,
                 bool trace) {
    VM vm;
    vm.argv = std::move(args);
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
        fprintf(stderr, "编译错误: %s\n", e.what());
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
            fprintf(stderr, "错误: %s\n用法: xen run <file.x> [参数...]\n", err.c_str());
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
    if (argc < 3) { fprintf(stderr, "错误: 缺少文件参数\n"); return 2; }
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
        fprintf(stderr, "错误: %s\n", e.what());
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
    if (!f) { fprintf(stderr, "错误: 无法写入 '%s'\n", outPath.c_str()); return 1; }
    fwrite(self.data(), 1, self.size(), f);
    fwrite(irBytes.data(), 1, irBytes.size(), f);
    fwrite("LAXTRAIL", 1, 8, f);
    uint64_t irSize = irBytes.size();
    fwrite(&irSize, 8, 1, f);
    fclose(f);
    chmod(outPath.c_str(), 0755);
    printf("已构建 %s（IR %zu 字节，函数 %zu，常量 %zu）\n",
           outPath.c_str(), irBytes.size(), prog.funcs.size(), prog.consts.size());
    return 0;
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
        if (!projectMode) { fprintf(stderr, "错误: 缺少文件参数\n用法: xen build <file.x|目录>\n"); return 2; }
        file = m.entry;
    } else if (file == "x.json" || file == "x.mod.json") {
        projectMode = true;
        dir = ".";
        if (!pkgLoadManifest(dir, m, &err)) { fprintf(stderr, "错误: %s\n", err.c_str()); return 1; }
        file = m.entry;
    } else {
        struct stat st;
        if (stat(file.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            dir = file;
            projectMode = pkgLoadManifest(dir, m, &err);
            if (!projectMode) { fprintf(stderr, "错误: %s\n", err.c_str()); return 1; }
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
                fprintf(stderr, "错误: 缺少依赖 '%s'（用 xen install %s.xe 安装）\n",
                        dep.c_str(), dep.c_str());
                return 1;
            }
            prog.embeddedPkgs.push_back({dep, std::move(irBytes)});
        }
    }

    for (auto& es : extSrcs) {
        std::string soPath = tmpDir() + "/xen_build_ext_XXXXXX.so";
        if (mkstemps(&soPath[0], 3) < 0) { fprintf(stderr, "错误: 临时文件创建失败\n"); return 1; }
        std::string cerr;
        if (!pkgCompileCxx(es, soPath, &cerr)) {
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
        fprintf(stderr, "错误: '%s' 已存在\n", path.c_str());
        return false;
    }
    pkgMkdirs(path.substr(0, path.find_last_of('/')));
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        fprintf(stderr, "错误: 无法写入 '%s'\n", path.c_str());
        return false;
    }
    fwrite(content.data(), 1, content.size(), f);
    fclose(f);
    return true;
}

static int cmdInit(int argc, char** argv) {
    std::string name;
    bool asModule = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--module" || a == "--mod" || a == "-mod") asModule = true;
        else if (name.empty()) name = a;
    }
    if (name.empty()) {
        fprintf(stderr, "用法: xen init <name> [--module|--mod]\n");
        return 2;
    }
    std::string root = name;
    pkgMkdirs(root + "/src");
    bool ok = true;
    if (asModule) {
        pkgMkdirs(root + "/.c++");
        ok &= writeNewFile(root + "/x.mod.json", pkgMakeModJson(name));
        ok &= writeNewFile(root + "/x.lock.json", pkgMakeLockJson());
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
    printf("已创建%s %s/\n", asModule ? "模块" : "项目", root.c_str());
    printf("  %s\n  %s\n  %s\n",
           asModule ? "x.mod.json" : "x.json", "x.lock.json",
           asModule ? "src/main.x + src/export.x + .c++/" : "src/main.x");
    printf("下一步: cd %s && %s\n", root.c_str(),
           asModule ? "xen pack build ." : "xen run");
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
    std::string outPath;
    bool noOpt = false;
    // 兼容 "xen pack build ." 的写法：build 是动作关键字
    bool sawPath = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "build") continue;
        if (a == "-o" && i + 1 < argc) { outPath = argv[++i]; continue; }
        if (a == "--no-opt") { noOpt = true; continue; }
        if (!sawPath) { dir = a; sawPath = true; }
    }
    PkgManifest m;
    std::string err;
    if (!pkgLoadManifest(dir, m, &err)) {
        fprintf(stderr, "错误: %s\n", err.c_str());
        return 1;
    }
    if (!m.isModule) {
        fprintf(stderr, "错误: %s 不是模块包（需要 x.mod.json；xen init <名> --module 创建）\n",
                dir.c_str());
        return 1;
    }

    XePkg pkg;
    pkg.manifestJson = m.rawJson;

    // 1) 导出面 export.x → export.e（严格模式：重名导出报错）
    {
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
    for (auto& cn : cxxNames) {
        std::vector<uint8_t> so;
        std::string preCur = dir + "/.c++/" + std::string(pkgArchName(pkgCurrentArch())) + "/" + cn + ".so";
        std::string preFlat = dir + "/.c++/" + cn + ".so";
        std::string srcPath = dir + "/.c++/" + cn + ".cpp";
        if (pkgReadFile(preCur, so)) {
            // 已有当前平台产物
        } else if (pkgReadFile(preFlat, so)) {
            // 平铺的 .so 视为当前平台产物
        } else if (access(srcPath.c_str(), R_OK) == 0) {
            std::string tmpSo = tmpDir() + "/xen_pack_XXXXXX.so";
            if (mkstemps(&tmpSo[0], 3) < 0) { fprintf(stderr, "错误: 临时文件创建失败\n"); return 1; }
            std::string cerr;
            if (!pkgCompileCxx(srcPath, tmpSo, &cerr)) {
                fprintf(stderr, "%s\n", cerr.c_str());
                unlink(tmpSo.c_str());
                return 1;
            }
            pkgReadFile(tmpSo, so);
            unlink(tmpSo.c_str());
        } else {
            fprintf(stderr, "错误: 模块声明了 C++ 扩展 '%s'，但 .c++/%s.{cpp,so} 都不存在\n",
                    cn.c_str(), cn.c_str());
            return 1;
        }
        XeFile f;
        f.path = std::string("c++/") + pkgArchName(pkgCurrentArch()) + "/" + cn + ".so";
        f.kind = 2;
        f.arch = pkgCurrentArch();
        f.data = std::move(so);
        pkg.files.push_back(std::move(f));
        // 其他平台的预编译产物（.c++/<arch>/<name>.so）一并收进容器
        static const uint8_t kArches[] = {XE_ARCH_X86_64, XE_ARCH_X86, XE_ARCH_AARCH64, XE_ARCH_ARMV7};
        for (uint8_t a : kArches) {
            if (a == pkgCurrentArch()) continue;
            std::string other = dir + "/.c++/" + std::string(pkgArchName(a)) + "/" + cn + ".so";
            std::vector<uint8_t> b;
            if (pkgReadFile(other, b)) {
                XeFile g;
                g.path = std::string("c++/") + pkgArchName(a) + "/" + cn + ".so";
                g.kind = 2;
                g.arch = a;
                g.data = std::move(b);
                pkg.files.push_back(std::move(g));
            }
        }
        printf("  c++/<%s>/%s.so\n", pkgArchName(pkgCurrentArch()), cn.c_str());
    }

    auto blob = xeWrite(pkg);
    if (outPath.empty()) outPath = m.name + ".xe";
    if (!pkgWriteFile(outPath, blob.data(), blob.size())) {
        fprintf(stderr, "错误: 无法写入 '%s'\n", outPath.c_str());
        return 1;
    }
    printf("已打包 %s（%zu 字节，文件 %zu，integrity sha256-%s）\n",
           outPath.c_str(), blob.size(), pkg.files.size(),
           pkgSha256Hex(std::string(blob.begin(), blob.end())).c_str());
    return 0;
}

// ---------------------------------------------------------------- install
static int cmdInstall(int argc, char** argv) {
    std::string xePath;
    bool local = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--local") local = true;
        else if (xePath.empty()) xePath = a;
    }
    if (xePath.empty()) {
        fprintf(stderr, "用法: xen install <file.xe> [--local]\n");
        return 2;
    }
    std::vector<uint8_t> blob;
    if (!pkgReadFile(xePath, blob)) {
        fprintf(stderr, "错误: 无法读取 '%s'\n", xePath.c_str());
        return 1;
    }
    XePkg pkg;
    std::string err;
    if (!xeRead(blob, pkg, &err)) {
        fprintf(stderr, "错误: %s\n", err.c_str());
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
            fprintf(stderr, "错误: .xe 元信息不是有效 JSON\n");
            return 1;
        }
    }
    if (name.empty()) {
        fprintf(stderr, "错误: .xe 元信息缺少 name\n");
        return 1;
    }
    // C++ 扩展：只取当前平台；包里有扩展但没有当前平台产物时报错
    std::vector<XeFile*> soFiles;
    bool hasAnySo = false;
    for (auto& f : pkg.files) {
        if (f.kind != 2) continue;
        hasAnySo = true;
        if (f.arch == pkgCurrentArch() || f.arch == XE_ARCH_ANY) soFiles.push_back(&f);
    }
    if (hasAnySo && soFiles.empty()) {
        fprintf(stderr, "错误: 包 '%s' 含 C++ 扩展，但没有当前平台(%s)的产物\n",
                name.c_str(), pkgArchName(pkgCurrentArch()));
        return 1;
    }
    std::string dest = pkgModuleDir(name, local);
    // 重新安装：清掉旧目录
    std::string rmCmd = "rm -rf '" + dest + "'";
    if (system(rmCmd.c_str()) != 0) { /* 尽力而为 */ }
    if (!pkgMkdirs(dest)) {
        fprintf(stderr, "错误: 无法创建 %s\n", dest.c_str());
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
    PkgManifest pm;
    std::string perr;
    if (pkgLoadManifest(".", pm, &perr)) {
        pkgUpdateLockEntry(".", name, version,
                           "sha256-" + pkgSha256Hex(std::string(blob.begin(), blob.end())));
    }
    printf("已安装 %s %s → %s\n", name.c_str(), version.c_str(), dest.c_str());
    printf("全局可用：%s 项目里 import %s 即可\n", local ? "本" : "", name.c_str());
    return 0;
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
        fprintf(stderr, "用法: xen add @scope/name[@version] [--local]\n");
        return 2;
    }
    std::string scope = s.substr(0, slash), name = s.substr(slash + 1);

    std::string base = getenv("XEN_REGISTRY") ? getenv("XEN_REGISTRY") : "https://api.rtcnnavext.de5.net";
    while (!base.empty() && base.back() == '/') base.pop_back();

    std::string tplS = tmpDir() + "/xen_add_XXXXXX";
    std::vector<char> tplBuf(tplS.begin(), tplS.end());
    tplBuf.push_back('\0');
    if (!mkdtemp(tplBuf.data())) { fprintf(stderr, "错误: 无法创建临时目录（TMPDIR=%s）\n", tmpDir().c_str()); return 1; }
    std::string tmp = tplBuf.data();

    // 未指定版本 → 取 latest
    if (ver.empty()) {
        std::string cmd = "curl -fsSL --connect-timeout 6 --max-time 60 -o '" + tmp + "/meta' '" +
                          base + "/v1/pkgs/" + scope + "/" + name + "' 2>/dev/null";
        if (system(cmd.c_str()) != 0) { fprintf(stderr, "错误: 查询包信息失败\n"); return 1; }
        try {
            auto j = nlohmann::json::parse(readSmallFile(tmp + "/meta"));
            auto vs = j.value("versions", nlohmann::json::array());
            if (vs.empty()) { fprintf(stderr, "错误: 包没有任何版本\n"); return 1; }
            ver = vs.back().get<std::string>();
        } catch (...) { fprintf(stderr, "错误: 包信息解析失败\n"); return 1; }
    }

    // 取版本详情（urls / sha256 / size）
    {
        std::string cmd = "curl -fsSL --connect-timeout 6 --max-time 60 -o '" + tmp + "/ver' '" +
                          base + "/v1/pkgs/" + scope + "/" + name + "/" + ver + "' 2>/dev/null";
        if (system(cmd.c_str()) != 0) { fprintf(stderr, "错误: 查询版本 %s 失败\n", ver.c_str()); return 1; }
    }
    nlohmann::json vj;
    try { vj = nlohmann::json::parse(readSmallFile(tmp + "/ver")); }
    catch (...) { fprintf(stderr, "错误: 版本信息解析失败\n"); return 1; }
    if (vj.contains("error")) {
        fprintf(stderr, "错误: %s\n", vj["error"].value("message", "registry 返回错误").c_str());
        return 1;
    }
    std::string sha = vj.value("sha256", "");
    auto urls = vj.value("urls", nlohmann::json::array());
    if (sha.empty() || urls.empty()) { fprintf(stderr, "错误: 版本信息缺 sha256/urls\n"); return 1; }

    // 逐源尝试下载（本地无平台偏好，谁先通就用谁；sha256 相同故等价）
    std::string xe = tmp + "/pkg.xe";
    bool got = false;
    for (auto& u : urls) {
        std::string url = u.value("url", "");
        if (url.empty()) continue;
        fprintf(stderr, "下载 %s\n", url.c_str());
        std::string cmd = "curl -fsSL --connect-timeout 6 --max-time 120 -o '" + xe + "' '" + url + "' 2>/dev/null";
        if (system(cmd.c_str()) == 0 && access(xe.c_str(), R_OK) == 0) { got = true; break; }
        unlink(xe.c_str());
    }
    if (!got) { fprintf(stderr, "错误: 所有下载源均失败\n"); return 1; }

    // 校验 sha256
    {
        std::vector<uint8_t> b;
        pkgReadFile(xe, b);
        std::string actual = pkgSha256Hex(std::string(b.begin(), b.end()));
        if (actual != sha) {
            fprintf(stderr, "错误: sha256 校验失败（期望 %s，实际 %s）\n", sha.substr(0, 16).c_str(), actual.substr(0, 16).c_str());
            return 1;
        }
        fprintf(stderr, "sha256 校验通过 %s\n", actual.substr(0, 16).c_str());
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
    return rc;
}

// ---------------------------------------------------------------- cmd（全局注册指令）
static std::string cmdsJsonPath() { return pkgHome() + "/cmds.json"; }

static nlohmann::json loadCmdsJson() {
    std::string s = readSmallFile(cmdsJsonPath());
    if (s.empty()) return nlohmann::json::object();
    try {
        return nlohmann::json::parse(s);
    } catch (...) {
        return nlohmann::json::object();
    }
}

static void saveCmdsJson(const nlohmann::json& j) {
    pkgMkdirs(pkgHome());
    std::string s = j.dump(2);
    pkgWriteFile(cmdsJsonPath(), s.data(), s.size());
}

static int cmdCmd(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "用法: xen cmd list | register <name> <so> | remove <name>\n");
        return 2;
    }
    std::string sub = argv[2];
    auto j = loadCmdsJson();
    if (sub == "list") {
        if (j.empty()) { printf("（无注册指令）\n"); return 0; }
        for (auto it = j.begin(); it != j.end(); ++it) {
            printf("%-16s %s\n", it.key().c_str(),
                   it.value().value("help", it.value().value("so", "")).c_str());
        }
        return 0;
    }
    if (sub == "register" && argc >= 5) {
        std::string name = argv[3], so = argv[4];
        if (access(so.c_str(), R_OK) != 0) {
            fprintf(stderr, "错误: 扩展 '%s' 不可读\n", so.c_str());
            return 1;
        }
        // 复制到 ~/.x/cmds/ 以便全局使用
        std::string destDir = pkgHome() + "/cmds";
        pkgMkdirs(destDir);
        std::string dest = destDir + "/" + name + ".so";
        std::vector<uint8_t> bytes;
        pkgReadFile(so, bytes);
        pkgWriteFile(dest, bytes.data(), bytes.size());
        j[name] = {{"so", dest}, {"help", argc >= 6 ? argv[5] : ""}};
        saveCmdsJson(j);
        printf("已注册全局指令 xen %s → %s\n", name.c_str(), dest.c_str());
        return 0;
    }
    if (sub == "remove" && argc >= 4) {
        std::string name = argv[3];
        if (!j.contains(name)) {
            fprintf(stderr, "错误: 没有注册指令 '%s'\n", name.c_str());
            return 1;
        }
        std::string so = j[name].value("so", "");
        j.erase(name);
        saveCmdsJson(j);
        if (!so.empty()) unlink(so.c_str());
        printf("已移除全局指令 %s\n", name.c_str());
        return 0;
    }
    fprintf(stderr, "用法: xen cmd list | register <name> <so> | remove <name>\n");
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
        fprintf(stderr, "错误: 无法识别平台（uname -m）\n");
        return 1;
    }
    std::string asset = "xen-" + arch + ".tar.gz";
    // 多源回退：Gitee 国内镜像 → 官方 → 镜像前缀（与 x.install.sh 同源策略）
    const char* envMir = getenv("XEN_MIRRORS");
    std::string mirrors = envMir ? envMir : "https://ghfast.top/ https://gh-proxy.com/ https://ghproxy.net/";
    const char* envGitee = getenv("XEN_GITEE_REPO");
    std::string giteeRepo = envGitee ? envGitee : "gitrtcn/x-lang";
    const char* envGiteeBase = getenv("XEN_GITEE_BASE");
    std::string giteeBase = envGiteeBase ? envGiteeBase : ("https://gitee.com/" + giteeRepo);
    const char* envNoGitee = getenv("XEN_NO_GITEE");
    bool useGitee = !(envNoGitee && std::string(envNoGitee) == "1");
    // 用 releases/download/latest（按 tag 名命中滚动构建），不要用 releases/latest/download
    // （后者指「最近发布的正式 release」，会拿到旧包）。
    std::string official = "https://github.com/rxlang/x-lang/releases/download/latest/";
    std::vector<std::string> urls;
    // Gitee 镜像的资产是 release 附件（tag = latest），URL 与 GitHub 同构；
    // 附件不占 git 历史，也不受 GitHub→Gitee 的代码镜像同步影响。
    if (useGitee) urls.push_back(giteeBase + "/releases/download/latest/" + asset);
    urls.push_back(official + asset);
    {
        std::istringstream ss(mirrors);
        std::string m;
        while (ss >> m) {
            if (m.back() != '/') m += '/';
            urls.push_back(m + official + asset);
        }
    }
    std::string tplS = tmpDir() + "/xen_upd_XXXXXX";
    std::vector<char> tplBuf(tplS.begin(), tplS.end());
    tplBuf.push_back('\0');
    if (mkdtemp(tplBuf.data()) == nullptr) {
        fprintf(stderr, "错误: 无法创建临时目录（TMPDIR=%s）\n", tmpDir().c_str());
        return 1;
    }
    std::string tmp = tplBuf.data();
    std::string tgz = tmp + "/" + asset;
    bool got = false;
    for (auto& u : urls) {
        fprintf(stderr, "下载 %s\n", u.c_str());
        std::string cmd = "curl -fsSL --connect-timeout 6 --max-time 120 -o '" + tgz + "' '" + u + "' 2>/dev/null";
        if (system(cmd.c_str()) == 0 && access(tgz.c_str(), R_OK) == 0) { got = true; break; }
    }
    if (!got) {
        fprintf(stderr, "错误: 所有镜像都下载失败（可用 XEN_MIRRORS=... 指定镜像）\n");
        return 1;
    }
    // 校验 sha256（镜像同源提供 .sha256；拿不到时告警继续）
    {
        std::vector<uint8_t> b;
        pkgReadFile(tgz, b);
        std::string actual = pkgSha256Hex(std::string(b.begin(), b.end()));
        // 校验文件同样按镜像回退获取（官方不可达时别放弃校验）
        for (auto& u : urls) {
            std::string sumCmd = "curl -fsSL --connect-timeout 6 --max-time 30 -o '" + tmp + "/sum' '" +
                                 u + ".sha256' 2>/dev/null";
            if (system(sumCmd.c_str()) == 0) break;
            unlink((tmp + "/sum").c_str());
        }
        std::string expectLine = readSmallFile(tmp + "/sum");
        if (!expectLine.empty()) {
            if (expectLine.find(actual) == std::string::npos) {
                fprintf(stderr, "错误: sha256 校验失败（期望 %s，实际 %s）\n",
                        expectLine.substr(0, 16).c_str(), actual.c_str());
                return 1;
            }
            fprintf(stderr, "sha256 校验通过 %s\n", actual.substr(0, 16).c_str());
        } else {
            fprintf(stderr, "警告: 未取得 .sha256，跳过校验\n");
        }
    }
    // 解包并替换自身
    std::string unCmd = "tar -xzf '" + tgz + "' -C '" + tmp + "' 2>/dev/null";
    if (system(unCmd.c_str()) != 0) {
        fprintf(stderr, "错误: 解包失败\n");
        return 1;
    }
    std::string newBin = tmp + "/xen";
    if (access(newBin.c_str(), X_OK) != 0) {
        // 兼容旧命名
        newBin = tmp + "/lax";
        if (access(newBin.c_str(), X_OK) != 0) {
            fprintf(stderr, "错误: 包里没有 xen 可执行文件\n");
            return 1;
        }
    }
    char selfBuf[4096];
    ssize_t n = readlink("/proc/self/exe", selfBuf, sizeof selfBuf - 1);
    if (n <= 0) {
        fprintf(stderr, "错误: 无法定位自身路径\n");
        return 1;
    }
    selfBuf[n] = 0;
    std::string selfPath = selfBuf;
    std::string cmd2 = "cp '" + newBin + "' '" + selfPath + ".new' && chmod +x '" + selfPath +
                       ".new' && mv -f '" + selfPath + ".new' '" + selfPath + "'";
    if (system(cmd2.c_str()) != 0) {
        fprintf(stderr, "错误: 替换 %s 失败（权限不足？尝试 sudo）\n", selfPath.c_str());
        return 1;
    }
    printf("已更新 %s\n", selfPath.c_str());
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

static int tryExtCommand(const std::string& name, int argc, char** argv) {
    auto j = loadCmdsJson();
    if (!j.contains(name)) return -1;
    std::string so = j[name].value("so", "");
    if (so.empty() || access(so.c_str(), R_OK) != 0) {
        fprintf(stderr, "错误: 注册指令 '%s' 的扩展不可用（%s）\n", name.c_str(), so.c_str());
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
                return 1;
            } catch (XError& e) {
                fprintf(stderr, "错误: %s\n", e.what());
                return 1;
            }
        }
    }

    if (argc < 2) {
        fprintf(stderr, "用法: xen <command> [参数...]（运行 xen help 查看完整用法）\n");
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
        fputs(USAGE, stdout);
        return 0;
    }

    if (cmd == "run") return cmdRun(argc, argv);
    if (cmd == "ast") return cmdAst(argc, argv);
    if (cmd == "build") return cmdBuild(argc, argv);
    if (cmd == "init") return cmdInit(argc, argv);
    if (cmd == "pack") return cmdPack(argc, argv);
    if (cmd == "install") return cmdInstall(argc, argv);
    if (cmd == "add") return cmdAdd(argc, argv);
    if (cmd == "update") return cmdUpdate(argc, argv);
    if (cmd == "cmd") return cmdCmd(argc, argv);

    // 动态派发：x.json scripts → 全局注册指令
    {
        int rc = tryScript(cmd, argc, argv);
        if (rc >= 0) return rc;
        rc = tryExtCommand(cmd, argc, argv);
        if (rc >= 0) return rc;
    }

    fprintf(stderr, "未知命令: %s（运行 xen help 查看可用命令）\n", cmd.c_str());
    return 2;
}
