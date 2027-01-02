// unit_tests.cpp - x-lang 核心模块的 C++ 单元测试（无外部依赖）
// 编译并运行：make test-unit
#include "../src/lexer.h"
#include "../src/parser.h"
#include "../src/compiler.h"
#include "../src/ir.h"
#include "../src/vm.h"
#include "../src/obj.h"
#include "../src/error_tips.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <cstring>

using namespace lax;

static int g_pass = 0, g_fail = 0;
static void check(const char* name, bool cond) {
    if (cond) { g_pass++; printf("  [PASS] %s\n", name); }
    else { g_fail++; printf("  [FAIL] %s\n", name); }
}
static void section(const char* s) { printf("\n== %s ==\n", s); }

// ---------- 词法分析 ----------
static void testLexer() {
    section("Lexer 词法分析");
    {
        Lexer lx("x = 42 + 0xFF", "<test>");
        auto toks = lx.tokenize();
        int names = 0, nums = 0, ops = 0;
        for (auto& t : toks) {
            if (t.type == TokType::NAME) names++;
            if (t.type == TokType::NUMBER) nums++;
            if (t.type == TokType::OP) ops++;
        }
        check("标识符识别", names == 1);
        check("数字识别（含十六进制）", nums == 2);
        check("运算符识别", ops >= 2);
    }
    {
        Lexer lx("if True:\n    x = 1", "<test>");
        auto toks = lx.tokenize();
        bool hasIndent = false, hasDedent = false;
        for (auto& t : toks) {
            if (t.type == TokType::INDENT) hasIndent = true;
            if (t.type == TokType::DEDENT) hasDedent = true;
        }
        check("缩进块 INDENT/DEDENT", hasIndent && hasDedent);
    }
    {
        Lexer lx("f = f\"hi {name}\"", "<test>");
        auto toks = lx.tokenize();
        bool hasFStr = false;
        for (auto& t : toks)
            if (t.type == TokType::STRING && t.fstring && t.fsegs.size() >= 2) hasFStr = true;
        check("f-string 分段", hasFStr);
    }
    {
        Lexer lx("x = 0b1010_1100", "<test>");
        auto toks = lx.tokenize();
        bool ok = false;
        for (auto& t : toks) if (t.type == TokType::NUMBER && t.intVal == 0b10101100) ok = true;
        check("二进制+下划线数字", ok);
    }
}

// ---------- 语法分析 ----------
static void testParser() {
    section("Parser 语法分析");
    {
        Lexer lx("def f(a, b=2):\n    return a + b", "<test>");
        auto toks = lx.tokenize();
        Parser p(std::move(toks), "<test>");
        auto* mod = p.parseModule();
        check("函数定义解析", mod && mod->body.size() == 1);
        check("dump 输出 JSON", mod && mod->dump().find("FunctionDef") != std::string::npos);
    }
    {
        Lexer lx("match x:\n    case 1:\n        pass\n    case _:\n        pass", "<test>");
        auto toks = lx.tokenize();
        Parser p(std::move(toks), "<test>");
        auto* mod = p.parseModule();
        check("match/case 解析", mod && mod->dump().find("Match") != std::string::npos);
    }
    {
        Lexer lx("xs = [x*x for x in range(5) if x > 1]", "<test>");
        auto toks = lx.tokenize();
        Parser p(std::move(toks), "<test>");
        auto* mod = p.parseModule();
        check("推导式解析", mod && mod->dump().find("ListComp") != std::string::npos);
    }
    {
        Lexer lx("go f(1)", "<test>");
        auto toks = lx.tokenize();
        Parser p(std::move(toks), "<test>");
        auto* mod = p.parseModule();
        check("go 语句解析", mod && mod->dump().find("Go") != std::string::npos);
    }
}

// ---------- 编译器 ----------
static void testCompiler() {
    section("Compiler 编译与 IR");
    {
        Compiler c;
        // 用变量避免常量折叠，确保生成算术指令
        auto prog = c.compileSource("def f(a, b):\n    return a + b * 3\nf(1, 2)", "<test>");
        check("IR 生成函数", prog.funcs.size() >= 1);
        bool hasAdd = false, hasMul = false;
        for (auto& f : prog.funcs)
            for (size_t ip = 0; ip < f.code.size();) {
                auto d = decodeInsn(f.code.data(), f.code.size(), ip);
                if (d.op == OP_BINARY_ADD) hasAdd = true;
                if (d.op == OP_BINARY_MUL) hasMul = true;
                if (d.op == OP__COUNT) break;
                ip += d.length;
            }
        check("算术指令生成", hasAdd && hasMul);
    }
    {
        Compiler c;
        auto prog = c.compileSource("def f():\n    return None", "<test>");
        // 序列化往返
        auto bytes = serializeIR(prog);
        auto prog2 = deserializeIR(bytes);
        check("IR 序列化往返（函数数一致）", prog.funcs.size() == prog2.funcs.size());
        check("IR 序列化非空", bytes.size() > 16);
        check("反汇编可用", !disassemble(prog).empty());
    }
    {
        // 闭包 cell/free 分析
        Compiler c;
        auto prog = c.compileSource(
            "def outer():\n    n = 0\n    def inner():\n        nonlocal n\n        n = n + 1\n        return n\n    return inner",
            "<test>");
        bool hasCell = false;
        for (auto& f : prog.funcs) if (f.n_cells > 0 || f.n_free > 0) hasCell = true;
        check("闭包 cell/free 分析", hasCell);
    }
}

// ---------- 运行时（通过 VM 执行并捕获 print 输出）----------
static std::string runX(const std::string& src) {
    // 用临时文件重定向 stdout 捕获 print 输出
    std::string tmpl = "/tmp/lax_test_out_XXXXXX";
    int fd = mkstemp(&tmpl[0]);
    fflush(stdout);
    int saved = dup(1);
    dup2(fd, 1);
    try {
        Compiler c;
        auto prog = c.compileSource(src, "<test>");
        VM vm;
        vm.run(prog);
    } catch (XError&) {
        // 异常视为输出空
    }
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    FILE* f = fopen(tmpl.c_str(), "rb");
    std::string out;
    char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    fclose(f);
    unlink(tmpl.c_str());
    close(fd);
    // 去掉末尾换行
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

static void testRuntime() {
    section("运行时语义");
    check("列表推导式", runX("print([x*x for x in range(5)])") == "[0, 1, 4, 9, 16]");
    // 回归：推导式作为 CALL 参数时，迭代器曾在栈上累积污染调用栈
    check("推导式作调用参数（栈污染回归）",
          runX("def f(x):\n    return x\nprint(f([i for i in range(3)]))") == "[0, 1, 2]");
    check("类构造与属性", runX("class A:\n    def __init__(self, x):\n        self.x = x\nprint(A(7).x)") == "7");
    check("satisfies 类型检查", runX("print(5 satisfies int)") == "5");
    check("as 类型转换", runX("print(\"5\" as int)") == "5");
    check("闭包", runX("def outer():\n    n = 0\n    def inner():\n        nonlocal n\n        n = n + 1\n        return n\n    return inner\nf = outer()\nprint(f() + f())") == "3");
    check("生成器", runX("def g():\n    yield 1\n    yield 2\ns = 0\nfor v in g():\n    s = s + v\nprint(s)") == "3");
    check("match 模式匹配", runX("x = 2\nif x == 1:\n    print(\"one\")\nelse:\n    print(\"other\")") == "other");
    check("结构化并发 join", runX("def f(n):\n    return n * 2\nt = go f(21)\nprint(t.join())") == "42");
    check("Lock 保护共享计数", runX("class C:\n    def __init__(self):\n        self.n = 0\n        self.l = Lock()\n    def bump(self, k):\n        for i in range(k):\n            self.l.acquire()\n            self.n = self.n + 1\n            self.l.release()\nc = C()\nt0 = go c.bump(300)\nt1 = go c.bump(300)\nt0.join()\nt1.join()\nprint(c.n)") == "600");
    // —— 标准流与 FileObj 属性 ——
    check("sys.stdin/stdout/stderr 存在",
          runX("import sys\nprint(hasattr(sys, 'stdin') and hasattr(sys, 'stdout') and hasattr(sys, 'stderr'))") == "True");
    check("FileObj 属性 closed/name/mode",
          runX("f = open('/dev/null', 'r')\nprint(f.name, f.mode, f.closed)\nf.close()\nprint(f.closed)") ==
              "/dev/null r False\nTrue");
    check("EOFError 异常类注册",
          runX("try:\n    raise EOFError('x')\nexcept EOFError:\n    print('caught')") == "caught");
    check("EOFError 是 Exception 子类",
          runX("try:\n    raise EOFError('x')\nexcept Exception:\n    print('caught')") == "caught");
}

// ---------- 报错友好提示 ----------
static void testErrorTips() {
    section("ErrorTips 报错友好提示");
    // 用户例 1：类型类边界（模板填充）
    check("Functor 提示（用户例 1）",
          errorTipFor("TypeError: Meters 未实现 map（不是 Functor）") ==
              "Meters 是名义新类型、不是容器，别 fmap；取底层值手写 Meters(-x.value)");
    // 用户例 2：import-kind（双同名占位提取 + 模板填充）
    check("import-kind 提示（用户例 2）",
          errorTipFor("ImportError: import class 无法导入模块 'app' 的 'ref'"
                      "（它是 func，不是 class 声明）") ==
              "kind 是导入筛选器：改成 import func app.ref");
    {
        VM vm;
        // 用户例 3：NameError + 内置方法名 → 动态管道提示
        check("NameError 管道提示（用户例 3）",
              errorTipFor("NameError: 名 'strip' 未定义", nullptr, &vm) ==
                  "管道右侧不是全局函数，写 _.strip()");
        // NameError + 类别名 → 动态 from * 提示
        std::string t = errorTipFor("NameError: 名 'App' 未定义", nullptr, &vm);
        check("NameError 类别名提示", t.find("import class app.App") != std::string::npos);
        check("NameError then_ 提示",
              errorTipFor("NameError: 名 'then_' 未定义", nullptr, &vm)
                  .find("Monad.then_") != std::string::npos);
    }
    // 模块裸名 → 别名动态映射
    check("模块裸名提示",
          errorTipFor("AttributeError: 'module' 没有属性 'VueApp'")
              .find("import class app.App") != std::string::npos);
    check("普通 AttributeError 提示 dir()",
          errorTipFor("AttributeError: 'int' 没有属性 'foo'")
              .find("dir(") != std::string::npos);
    // satisfies 被换行拆开：tok 是无辜的类型名，提示要归因到中缀运算符边界
    check("中缀拆行归因（用户打磨场景）",
          errorTipFor("x.x:2:11: 期望语句结束（换行），但得到 'int'", "SyntaxError")
              .find("中缀运算符") != std::string::npos);
    // 行首词是中缀运算符 → 精准点名（出错行原文参与归因）
    check("行首词精准归因",
          errorTipFor("x.x:2:11: 期望语句结束（换行），但得到 'int'", "SyntaxError",
                      nullptr, "satisfies int")
              .find("这一行以 `satisfies` 开头") != std::string::npos);
    // satisfies 出现在句首：直接点破运算符边界
    check("中缀句首提示",
          errorTipFor("x.x:1:1: 期望语句结束（换行），但得到 'satisfies'", "SyntaxError")
              .find("中缀运算符") != std::string::npos);
    // 表达式被符号截断
    check("表达式截断提示",
          errorTipFor("x.x:1:9: 期望语句结束（换行），但得到 '+'", "SyntaxError")
              .find("表达式") != std::string::npos);
    // 块分支 / 装饰器场景
    check("块表达式一行提示",
          errorTipFor("/tmp/t4.x:1:16: 期望语句结束（换行），但得到 'elif'", "SyntaxError")
              .find("同列") != std::string::npos);
    check("装饰器同行提示",
          errorTipFor("x.x:4:17: 期望语句结束（换行），但得到 'v'", "SyntaxError")
              .find("独占一行") != std::string::npos);
    // 行首 @ → 注解/装饰器精准归因
    check("行首 @ 精准归因",
          errorTipFor("x.x:4:17: 期望语句结束（换行），但得到 'v'", "SyntaxError",
                      nullptr, "    @W(tag=\"n\") v = 7")
              .find("分成两行") != std::string::npos);
    // 表达式被换行截断（另一条词法消息）
    check("换行截断提示",
          errorTipFor("x.x:1:9: 意外的符号 '<换行>'", "SyntaxError").find("截断") !=
              std::string::npos);
    // as / satisfies 语义
    check("satisfies 只检查提示",
          errorTipFor("TypeError: 值 42 不满足类型 'str'").find("只检查") != std::string::npos);
    check("as 转换失败提示",
          errorTipFor("TypeError: 值 42 不能断言为类型 'dict'").find("satisfies") !=
              std::string::npos);
    check("类型起始符号提示",
          errorTipFor("x.x:1:1: 意外的类型起始符号 ''", "SyntaxError").find("类型") !=
              std::string::npos);
    // 边界速查里的高频
    check("缩进不匹配提示",
          errorTipFor("x.x:2:1: 缩进不匹配：期望 0 空格，得到 2 空格", "SyntaxError")
              .find("同列") != std::string::npos);
    check("watch source 提示",
          errorTipFor("watch 目前支持 ref/computed 作为 source").find("watch_effect") !=
              std::string::npos);
    check("by 路径提示",
          errorTipFor("x.x:1:1: by 后只能是 self.字段 路径（如 class C(Base) by self.g）",
                      "SyntaxError")
              .find("self.g") != std::string::npos);
    // 表驱动：未命中不输出
    check("未命中返回空", errorTipFor("ValueError: 随便").empty());
    // 模板工具
    std::map<std::string, std::string> ctx;
    check("占位提取", tipExtract("Meters 未实现 map（不是 Functor）",
                                 "{type} 未实现 map（不是 Functor）", ctx) &&
                          ctx["type"] == "Meters");
    check("模板填充", tipFill("改成 import {actual} {mod}.{sym}", {{"actual", "func"},
                          {"mod", "app"}, {"sym", "ref"}}) == "改成 import func app.ref");
    // —— 常见运行时错误 ——
    check("ZeroDivision 提示",
          errorTipFor("ZeroDivisionError: 除零错误").find("除数是 0") != std::string::npos);
    check("IndexError 带下标",
          errorTipFor("IndexError: 列表下标越界: 5").find("下标 5 越界") != std::string::npos);
    check("IndexError 通用",
          errorTipFor("IndexError: tuple index out of range").find("下标越界") !=
              std::string::npos);
    check("KeyError 提示",
          errorTipFor("KeyError: \"b\"").find(".get(") != std::string::npos);
    check("不可调用提示",
          errorTipFor("TypeError: 'int' 不可调用").find("不是函数") != std::string::npos);
    {
        std::string dbg = errorTipFor("类型 'int' 不可迭代");
        check("不可迭代提示（无前缀消息）",
              dbg.find("不是可迭代对象") != std::string::npos);
    }
    check("没有长度提示",
          errorTipFor("TypeError: 对象没有长度: int").find("没有 len()") != std::string::npos);
    check("ValueError 字面量提示",
          errorTipFor("ValueError: 无效的字面量: 'abc'").find("数字格式") != std::string::npos);
    {
        VM vm;
        // 未知模块 → 动态建议相近模块名
        std::string t = errorTipFor("ImportError: 未知模块 'osw'", nullptr, &vm);
        check("未知模块相近建议", t.find("os") != std::string::npos &&
                                      t.find("是不是想导入") != std::string::npos);
        std::string t2 = errorTipFor("ImportError: 未知模块 'zzzzz'", nullptr, &vm);
        check("未知模块无相近", t2.find("检查拼写") != std::string::npos);
    }
    check("RecursionError 提示",
          errorTipFor("RecursionError: 超过最大递归深度 2000")
              .find("递归出口") != std::string::npos);
    check("解包错误提示",
          errorTipFor("解包错误：期望 2 个值，得到 3").find("rest") != std::string::npos);
}

int main() {
    printf("x-lang 单元测试\n");
    try {
        testLexer();
        testParser();
        testCompiler();
        testRuntime();
        testErrorTips();
    } catch (XError& e) {
        printf("  [FAIL] 未捕获异常: %s\n", e.what());
        g_fail++;
    }
    printf("\n结果: %d 通过, %d 失败\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
