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

// NameError：按名字动态生成提示（管道占位 / 类别名 / 通用）
static std::string dynNameError(const std::string&, const std::string&,
                                const std::map<std::string, std::string>& ctx,
                                VM* vm) {
    auto it = ctx.find("name");
    if (it == ctx.end()) return "";
    const std::string& n = it->second;
    if (vm && isBuiltinMethodName(*vm, n))
        return strfmt("管道右侧不是全局函数，写 _.", n, "()");
    // from * 拿不到的类别名（App 是 __all__ 之外的类别名）
    static const char* kClassAliases[] = {"App", "Ref", "Computed", "Reactive", "VNode"};
    for (const char* a : kClassAliases)
        if (n == a)
            return strfmt("from * 拿不到它（不在 __all__）；写 import class app.", n,
                          " 或 import app 后 app.", n);
    return "检查拼写；若是别的模块的符号，补 import";
}

// 语法错误：按拿到的 token 动态生成提示
static std::string dynSyntax(const std::string&, const std::string&,
                             const std::map<std::string, std::string>& ctx,
                             VM*) {
    auto it = ctx.find("tok");
    if (it != ctx.end()) {
        const std::string& t = it->second;
        if (t == "elif" || t == "else" || t == "case")
            return "块表达式分支必须换行缩进：elif/else/case 另起一行、与起始行同列";
    }
    return "语句到此结束：注解/装饰器独占一行，续写须换行";
}

// AttributeError：对模块点取裸名（如 app.VueApp）给出导出面提示；其余不提示
static std::string dynAttrError(const std::string&, const std::string&,
                                const std::map<std::string, std::string>& ctx,
                                VM*) {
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
                               const std::map<std::string, std::string>& ctx, VM* vm);

struct TipRule {
    const char* kind;     // 错误类别（TypeError/NameError/...）；nullptr = 不限
    const char* pattern;  // 正文的 {占位} 匹配模板；nullptr = 仅按 kind
    const char* tip;      // 提示模板（{占位} 填充）；nullptr = 走 dyn
    TipDyn dyn;           // 动态生成；nullptr = 按 tip 模板
};

// 顺序匹配，先具体后一般。新增报错提示只加表行，不改报错点。
static const TipRule kTips[] = {
    // —— 类型类组合子 ——
    {"TypeError", "{type} 未实现 map（不是 Functor）",
     "名义新类型不是容器，单位安全靠 {type}(-x.value)，别 fmap 它", nullptr},
    {"TypeError", "{type} 未实现 ap（不是 Applicative）",
     "{type} 没有 ap 方法；组合子按方法名分发，先 def ap(self, other)", nullptr},
    {"TypeError", "{type} 未实现 bind（不是 Monad）",
     "{type} 没有 bind 方法；链式先 def bind(self, f)", nullptr},
    {"TypeError", "fmap(f, box) 需要两个参数",
     "调用约定 fmap(f, 容器)：函数第 1 参、容器第 2 参（x |> fmap(f) 自动把 x 追加成第 2 参）",
     nullptr},
    {"TypeError", "ap(mf, mv) 需要两个参数", "调用约定 ap(函数容器, 值容器)", nullptr},
    {"TypeError", "{meth}(m, f) 需要两个参数", "调用约定 {meth}(容器, 函数)", nullptr},
    {"TypeError", "pure(Cls, v) 需要两个参数", "调用约定 pure(类型, 值)，如 pure(Box, 7)",
     nullptr},
    // —— import kind ——
    {"ImportError",
     "import {want} 无法导入模块 '{mod}' 的 '{sym}'（它是 {actual}，不是 {want} 声明）",
     "kind 写错了，改成 import {actual} {mod}.{sym}", nullptr},
    {"ImportError", "模块没有属性 '{sym}'",
     "确认导出名：__all__ 只管 from *；类的裸名只是 __name__，引用用别名 "
     "App/Ref/Computed/Reactive/VNode",
     nullptr},
    {"AttributeError", "'{type}' 没有属性 '{name}'", nullptr, dynAttrError},
    // —— 名字 ——
    {"NameError", "名 '{name}' 未定义", nullptr, dynNameError},
    // —— 词法/语法 ——
    {"SyntaxError", "期望语句结束（换行），但得到 '{tok}'", nullptr, dynSyntax},
    // —— 局部变量 ——
    {"UnboundLocalError", nullptr,
     "赋值前不能读；del 之后也要重新赋值才能读", nullptr},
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

std::string errorTipFor(const std::string& msg, const char* kindHint, VM* vm) {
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
        if (r.dyn) return r.dyn(kind, body, ctx, vm);
        return tipFill(r.tip, ctx);
    }
    return "";
}

void printErrorTip(FILE* f, const std::string& msg, const char* kindHint, VM* vm) {
    std::string t = errorTipFor(msg, kindHint, vm);
    if (t.empty()) return;
    fprintf(f, "  %s↳ %s提示:%s %s\n", cli_style::c(f, cli_style::DIM),
            cli_style::c(f, cli_style::CYAN), cli_style::c(f, cli_style::RESET),
            t.c_str());
}

}  // namespace lax
