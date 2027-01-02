// error_tips.cpp - 报错友好提示：表驱动匹配 + 模板/动态生成
#include "error_tips.h"
#include "cli_style.h"
#include "common.h"
#include "obj.h"

namespace lax {

// ---------------------------------------------------------------- 模板工具

bool tipExtract(const std::string& msg, const std::string& pattern,
                std::map<std::string, std::string>& out) {
    size_t pos = 0, i = 0;
    bool afterPh = false;
    std::string lastName;
    while (i < pattern.size()) {
        if (pattern[i] == '{') {
            size_t j = pattern.find('}', i + 1);
            if (j == std::string::npos) return false;
            lastName = pattern.substr(i + 1, j - i - 1);
            afterPh = true;
            i = j + 1;
            if (i == pattern.size()) {
                // 尾占位：捕获剩余全部
                std::string cap = msg.substr(pos);
                auto it = out.find(lastName);
                if (it != out.end() && it->second != cap) return false;
                out[lastName] = cap;
                pos = msg.size();
                afterPh = false;
            }
        } else {
            size_t j = pattern.find('{', i);
            size_t litLen = (j == std::string::npos ? pattern.size() : j) - i;
            std::string lit = pattern.substr(i, litLen);
            if (afterPh) {
                // 占位捕获到本字面段的首次出现处（同名占位校验一致）
                size_t k = msg.find(lit, pos);
                if (k == std::string::npos) return false;
                std::string cap = msg.substr(pos, k - pos);
                auto it = out.find(lastName);
                if (it != out.end() && it->second != cap) return false;
                out[lastName] = cap;
                pos = k + lit.size();
                afterPh = false;
            } else {
                if (msg.compare(pos, lit.size(), lit) != 0) return false;
                pos += lit.size();
            }
            i += litLen;
        }
    }
    return pos == msg.size();  // 整串消费完才算命中
}

std::string tipFill(const std::string& tmpl,
                    const std::map<std::string, std::string>& ctx) {
    std::string out;
    for (size_t i = 0; i < tmpl.size();) {
        if (tmpl[i] == '{') {
            size_t j = tmpl.find('}', i + 1);
            if (j != std::string::npos) {
                std::string key = tmpl.substr(i + 1, j - i - 1);
                auto it = ctx.find(key);
                if (it != ctx.end()) {
                    out += it->second;
                    i = j + 1;
                    continue;
                }
            }
        }
        out += tmpl[i++];
    }
    return out;
}

// ---------------------------------------------------------------- 动态生成

// 名字是否为内置类型（str 等）的实例方法——用于 NameError 的管道误用提示
static bool isBuiltinMethodName(VM& vm, const std::string& n) {
    Value out;
    Value s(makeStr(""));
    if (loadAttr(vm, s, n, out)) return true;
    return false;
}

// 取一行文本的首个单词（标识符），非标识符开头返回空
static std::string firstWord(const std::string& line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
    size_t j = i;
    while (j < line.size()) {
        unsigned char c = (unsigned char)line[j];
        bool idch = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '_' || c >= 0x80;
        if (!idch) break;
        j++;
    }
    return line.substr(i, j - i);
}

// NameError：按名字动态生成提示（管道占位 / 类别名 / 特例 / 通用）
static std::string dynNameError(const std::string&, const std::string&,
                                const std::map<std::string, std::string>& ctx,
                                VM* vm, const std::string&) {
    auto it = ctx.find("name");
    if (it == ctx.end()) return "";
    const std::string& n = it->second;
    if (vm && isBuiltinMethodName(*vm, n))
        return strfmt("管道右侧不是全局函数，写 _.", n, "()");
    if (n == "then_")
        return "then_ 不是全局名；链式写 Monad.then_(m, f)（分发到 then 方法）";
    // from * 拿不到的类别名（App 是 __all__ 之外的类别名）
    static const char* kClassAliases[] = {"App", "Ref", "Computed", "Reactive", "VNode"};
    for (const char* a : kClassAliases)
        if (n == a)
            return strfmt("from * 拿不到它（不在 __all__）；写 import class app.", n,
                          " 或 import app 后 app.", n);
    return "名字未定义：检查拼写；来自别的模块的符号补 import";
}

// 「期望语句结束（换行），但得到 'X'」：按 X 的角色归因，给精准提示
static std::string dynSyntax(const std::string&, const std::string&,
                             const std::map<std::string, std::string>& ctx,
                             VM*, const std::string& line) {
    auto it = ctx.find("tok");
    std::string t = it == ctx.end() ? "" : it->second;
    if (t == "elif" || t == "else" || t == "case")
        return strfmt("分支要另起一行、与 if/when/try 起始行**同列**；`", t,
                      "` 不能续写在上一行尾部");
    // 中缀运算符关键字：问题在运算符边界
    if (t == "satisfies" || t == "as" || t == "instanceof" || t == "in" || t == "is" ||
        t == "and" || t == "or")
        return strfmt("`", t, "` 是中缀运算符，要连着写成 `左 ", t, " 右`；不能放句首或被换行拆开");
    // 出错行以中缀运算符开头 → 精准归因（如 `satisfies int` 是被换行拆开的下半截）
    std::string head = firstWord(line);
    if (head == "satisfies" || head == "as" || head == "instanceof")
        return strfmt("这一行以 `", head, "` 开头——它是中缀运算符，不能独立成句；"
                      "把左操作数连过来写成 `左 ", head, " 右`（同一行）");
    // 出错行以 @ 开头 → 注解/装饰器与被修饰语句挤在一行
    {
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
        if (i < line.size() && line[i] == '@')
            return "注解/装饰器须独占一行：`@...` 与它修饰的赋值/def 分成两行";
    }
    if (!t.empty()) {
        unsigned char c0 = (unsigned char)t[0];
        bool ident = (c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_' ||
                     c0 >= 0x80 || (c0 >= '0' && c0 <= '9');
        if (!ident)
            return strfmt("表达式在这里断了：`", t,
                          "` 要紧跟左操作数；把表达式写回同一行，或用括号包住多行");
        return "上一语句已结束。常见原因：中缀运算符（satisfies / as / instanceof）"
               "被换行拆开，把 `左 操作符 右` 写回同一行；或注解/装饰器没独占一行";
    }
    return "语句到此结束：注解/装饰器独占一行，续写须换行";
}

// AttributeError：对模块点取裸名（如 app.VueApp）给出导出面提示；其余不提示
static std::string dynAttrError(const std::string&, const std::string&,
                                const std::map<std::string, std::string>& ctx,
                                VM*, const std::string&) {
    auto t = ctx.find("type");
    auto n = ctx.find("name");
    if (t == ctx.end() || n == ctx.end()) return "";
    if (t->second != "module") return "";
    // 裸名 → 对外别名 的已知映射（打印出来的 __name__ 不可引用）
    static const std::pair<const char*, const char*> kAliasOf[] = {
        {"VueApp", "App"}, {"VueRef", "Ref"}, {"VueComputed", "Computed"},
        {"VueReactive", "Reactive"}, {"VueVNode", "VNode"}};
    for (const auto& p : kAliasOf)
        if (n->second == p.first)
            return strfmt("那只是 __name__ 显示的裸名，不能引用；写 import class app.", p.second,
                          " 或 import app 后 app.", p.second);
    return "确认导出名：__all__ 只管 from *；要类别名写 import class app.<别名>"
           "（App/Ref/Computed/Reactive/VNode）";
}

// ---------------------------------------------------------------- 提示表

using TipDyn = std::string (*)(const std::string& kind, const std::string& body,
                               const std::map<std::string, std::string>& ctx, VM* vm,
                               const std::string& line);

struct TipRule {
    const char* kind;     // 错误类别（TypeError/NameError/...）；nullptr = 不限
    const char* pattern;  // 正文的 {占位} 匹配模板；nullptr = 仅按 kind
    const char* tip;      // 提示模板（{占位} 填充）；nullptr = 走 dyn
    TipDyn dyn;           // 动态生成；nullptr = 按 tip 模板
};

// 顺序匹配，先具体后一般。新增报错提示只加表行，不改报错点。
// 文案原则：先点破边界/规则本质，再给可照抄的正确写法；拿不准归因就并列常见原因。
static const TipRule kTips[] = {
    // —— 类型类组合子 ——
    {"TypeError", "{type} 未实现 map（不是 Functor）",
     "{type} 是名义新类型、不是容器，别 fmap；取底层值手写 {type}(-x.value)", nullptr},
    {"TypeError", "{type} 未实现 ap（不是 Applicative）",
     "组合子按方法名分发：给 {type} 加 def ap(self, other)，或 implements Applicative",
     nullptr},
    {"TypeError", "{type} 未实现 bind（不是 Monad）",
     "组合子按方法名分发：给 {type} 加 def bind(self, f)，或 implements Monad", nullptr},
    {"TypeError", "{type} 未实现 then（不是 Monad）",
     "组合子按方法名分发：给 {type} 加 def then(self, f)，或 implements Monad", nullptr},
    {"TypeError", "fmap(f, box) 需要两个参数",
     "写 fmap(f, 容器)：函数第 1 参、容器第 2 参（x |> fmap(f) 会把 x 追加成第 2 参）",
     nullptr},
    {"TypeError", "ap(mf, mv) 需要两个参数", "写 ap(函数容器, 值容器)", nullptr},
    {"TypeError", "{meth}(m, f) 需要两个参数", "写 {meth}(容器, 函数)", nullptr},
    {"TypeError", "pure(Cls, v) 需要两个参数", "写 pure(类型, 值)，如 pure(Box, 7)", nullptr},
    // —— as / satisfies ——
    {"TypeError", "值 {val} 不满足类型 '{T}'",
     "satisfies 只检查、不转换：通过也不改变类型。要转换写 `x as T`，或修正类型描述",
     nullptr},
    {"TypeError", "值 {val} 不能断言为类型 '{T}'",
     "as 转换失败（值与类型不兼容）；只想检查用 satisfies", nullptr},
    {"SyntaxError", "意外的类型起始符号 '{tok}'",
     "as / satisfies 右侧要接类型：int、float、str、list、dict、类名或 int | str 联合",
     nullptr},
    // —— 二元运算 ——
    {"TypeError", "不支持的二元运算: {A} 和 {B}",
     "操作数类型对不上（{A} 与 {B} 做不了这个运算）；若出在管道里：x |> f(a) 把 x 追加成"
     "最后参数，要放首参写 x |> (_ + a) 或 f(x, a)",
     nullptr},
    // —— import kind ——
    {"ImportError",
     "import {want} 无法导入模块 '{mod}' 的 '{sym}'（它是 {actual}，不是 {want} 声明）",
     "kind 是导入筛选器：改成 import {actual} {mod}.{sym}", nullptr},
    {"ImportError", "模块没有属性 '{sym}'",
     "查导出名：__all__ 只管 from *；类的裸名只是 __name__，引用用别名 "
     "App/Ref/Computed/Reactive/VNode",
     nullptr},
    {"AttributeError", "'{type}' 没有属性 '{name}'", nullptr, dynAttrError},
    // —— 名字 ——
    {"NameError", "名 '{name}' 未定义", nullptr, dynNameError},
    // —— 词法/语法 ——
    {"SyntaxError", "期望语句结束（换行），但得到 '{tok}'", nullptr, dynSyntax},
    {"SyntaxError", "意外的符号 '<换行>'",
     "表达式被换行截断：运算符后面不能直接换行；把表达式写回同一行，或用括号包住多行",
     nullptr},
    {"SyntaxError", "缩进不匹配：期望 {n} 空格，得到 {m} 空格",
     "缩进要跟同块对齐；块表达式的 elif/else/case 分支与起始行同列", nullptr},
    {"SyntaxError", "期望 ')'，但得到 '?'",
     "模板表达式是 x-lang 语法：不支持 ?:，写 `a if cond else b`", nullptr},
    {"SyntaxError", "by 后只能是 self.字段 路径（如 class C(Base) by self.g）",
     "委托对象挂在 self 字段上：`class C(Base) by self.g:`；读取顺序 本类→基类链→委托对象，"
     "setter 不转发",
     nullptr},
    {"SyntaxError", "extension 块只支持方法 def、计算属性 get/set 与下标 subscript"
                    "（不支持新增存储字段）",
     "扩展里用 get/set 计算属性派生字段；存储字段留在原类", nullptr},
    {"SyntaxError", "扩展方法冲突：{who}'{name}'",
     "换个方法名；或改用 extension 块（后定义覆盖先定义）", nullptr},
    // —— 局部变量 ——
    {"UnboundLocalError", nullptr,
     "这个名在本函数里被赋过值，就被当作局部名：读前须先赋值；想用外层的就别在函数里给它赋值",
     nullptr},
    // —— 响应式 ——
    {nullptr, "watch 目前支持 ref/computed 作为 source",
     "watch 只吃 ref/computed；追踪 reactive 或任意依赖用 watch_effect(fn)", nullptr},
};

// ---------------------------------------------------------------- 查询入口

// 消息前缀「XXXError: 」拆出类别；无前缀返回空
static std::string splitKind(const std::string& msg, std::string& body) {
    size_t c = msg.find(": ");
    if (c != std::string::npos) {
        std::string k = msg.substr(0, c);
        if (k.size() > 5 && k.compare(k.size() - 5, 5, "Error") == 0) {
            body = msg.substr(c + 2);
            return k;
        }
    }
    body = msg;
    return "";
}

// 剥离编译错误自带的「file:line:col: 」位置前缀，返回正文；
// 不是该形态时原样返回（保守）。
static std::string stripLocPrefix(const std::string& m) {
    size_t p = 0;
    for (int seg = 0; seg < 2; seg++) {
        size_t c = m.find(':', p);
        if (c == std::string::npos) return m;
        if (seg > 0) {
            for (size_t k = p; k < c; k++)
                if (m[k] < '0' || m[k] > '9') return m;
        }
        p = c + 1;
    }
    size_t c3 = m.find(": ", p);
    if (c3 == std::string::npos) return m;
    for (size_t k = p; k < c3; k++)
        if (m[k] < '0' || m[k] > '9') return m;
    return m.substr(c3 + 2);
}

std::string errorTipFor(const std::string& msg, const char* kindHint, VM* vm,
                        const std::string& errLine) {
    std::string body;
    std::string kind = splitKind(msg, body);
    if (kind.empty()) {
        kind = kindHint ? kindHint : "";
        body = msg;
        if (kindHint) body = stripLocPrefix(body);  // 编译错误消息带位置前缀
    }
    for (const TipRule& r : kTips) {
        if (r.kind && kind != r.kind) continue;
        std::map<std::string, std::string> ctx;
        if (r.pattern && !tipExtract(body, r.pattern, ctx)) continue;
        if (r.dyn) return r.dyn(kind, body, ctx, vm, errLine);
        return tipFill(r.tip, ctx);
    }
    return "";
}

void printErrorTip(FILE* f, const std::string& msg, const char* kindHint, VM* vm,
                   const std::string& errLine) {
    std::string t = errorTipFor(msg, kindHint, vm, errLine);
    if (t.empty()) return;
    fprintf(f, "  %s↳ %s提示:%s %s\n", cli_style::c(f, cli_style::DIM),
            cli_style::c(f, cli_style::CYAN), cli_style::c(f, cli_style::RESET),
            t.c_str());
}

}  // namespace lax
