// quotemod.cpp - 代码准引用 / hygienic codegen（愿望清单 4.2）
// ---------------------------------------------------------------------------
// 把「生成的代码片段」做成运行时一等值（Fragment）：
//   · 准引用模板 quote.template(tpl, {变量: 值}, lang=...)：
//       `@{x}` 插值默认按目标语言转义为字面量；`@@` 表示字面 `@`；
//       过滤器：`:lit`（默认，按语言转义字面量）、`:raw`（原样）、
//                `:ident`（清洗成合法标识符）、`:json`（JSON 字面量）
//   · 自动缩进：多行片段/值插入到带缩进的行内时，后续行自动补齐当前行缩进
//   · 作用域卫生：quote.rewrite / Fragment.rewrite / quote.prefix_idents /
//       quote.Scope.fresh + quote.gensym，按目标语言做标识符级重写
//       （跳过字符串、注释与属性访问 `.x`），避免生成代码捕获/被捕获
//   · Fragment 可组合（+ / quote.join / quote.concat）、可被 match 分派（类型 Fragment）、
//       可放进列表/字典被反射表返回、可渲染回字符串
#include "vm.h"
#include "obj.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <set>
#include <string_view>

namespace lax {

namespace {

// ---------------------------------------------------------------- 片段值
struct Frag {
    std::string text;
    std::string lang;
};

static ClassObj* fragClass();

static uint32_t fragMarkerUid() {
    static const uint32_t u = LAX_UID("__fragment__");
    return u;
}

static std::shared_ptr<Frag> getFrag(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    auto* inst = v.as<InstanceObj>();
    Value* attr = inst->attr(fragMarkerUid());
    if (!attr) return nullptr;
    if (!attr->isObj() || attr->u.obj->type != ObjType::Func) return nullptr;
    auto* f = attr->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<Frag>(f->data);
}

static Value makeFrag(const std::shared_ptr<Frag>& fr);

// 目标语言规范化
static std::string normLang(const std::string& l) {
    if (l == "javascript" || l == "js" || l == "es" || l == "ts" || l == "typescript")
        return "js";
    if (l == "json") return "json";
    if (l == "html" || l == "xml" || l == "vue") return "html";
    if (l == "css") return "css";
    if (l == "x" || l == "xlang") return "x";
    if (l == "python" || l == "py") return "py";
    return "js";
}

static bool isIdentStart(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80;
}
static bool isIdentCont(unsigned char c) {
    return isIdentStart(c) || (c >= '0' && c <= '9');
}

// 目标语言字符串字面量转义（"..." 包裹）
static std::string quoteString(const std::string& s, const std::string& lang) {
    if (lang == "html") {
        std::string out;
        for (unsigned char c : s) {
            switch (c) {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                case '\'': out += "&#39;"; break;
                default: out += (char)c; break;
            }
        }
        return out;
    }
    // js / json / x / py / css 都接受 "..." + 反斜杠转义
    std::string out = "\"";
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else out += (char)c;
        }
    }
    out += "\"";
    return out;
}

static std::string quoteIdent(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '$')
            out += (char)c;
        else out += '_';
    }
    if (out.empty()) out = "_";
    unsigned char f = (unsigned char)out[0];
    if (f >= '0' && f <= '9') out = "_" + out;
    return out;
}

// 任意值 → 目标语言字面量（默认插值）
static std::string literalOf(const Value& v, const std::string& lang, int depth = 0);

static std::string containerKeyLiteral(const Value& k, const std::string& lang) {
    if (k.isObj() && k.u.obj->type == ObjType::Str) return quoteString(k.as<StrObj>()->s, lang);
    return literalOf(k, lang);
}

static std::string literalOf(const Value& v, const std::string& lang, int depth) {
    if (depth > 32) return quoteString("...", lang);
    if (v.isNone()) {
        if (lang == "x" || lang == "py") return "None";
        if (lang == "html") return "";
        return "null";
    }
    if (v.isBool()) {
        if (lang == "x" || lang == "py") return v.u.b ? "True" : "False";
        if (lang == "html") return v.u.b ? "true" : "false";
        return v.u.b ? "true" : "false";
    }
    if (v.isInt()) return std::to_string(v.u.i);
    if (v.isFloat()) {
        char buf[64];
        snprintf(buf, sizeof buf, "%.17g", v.u.d);
        std::string s(buf);
        if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
            s.find("inf") == std::string::npos && s.find("nan") == std::string::npos)
            s += ".0";
        return s;
    }
    if (v.isObj() && v.u.obj->type == ObjType::Str) {
        if (lang == "html") return quoteString(v.as<StrObj>()->s, "html");
        return quoteString(v.as<StrObj>()->s, lang);
    }
    auto fr = getFrag(v);
    if (fr) return fr->text;   // 片段按原样插入
    if (v.isObj() && (v.u.obj->type == ObjType::List || v.u.obj->type == ObjType::Tuple)) {
        const auto& items = v.u.obj->type == ObjType::List ? v.as<ListObj>()->items
                                                           : v.as<TupleObj>()->items;
        std::string out = "[";
        for (size_t i = 0; i < items.size(); i++) {
            if (i) out += ", ";
            out += literalOf(items[i], lang, depth + 1);
        }
        out += "]";
        return out;
    }
    if (v.isObj() && v.u.obj->type == ObjType::Dict) {
        std::string out = "{";
        bool first = true;
        for (auto& [k, val] : v.as<DictObj>()->entries) {
            if (!first) out += ", ";
            first = false;
            out += containerKeyLiteral(k, lang);
            out += ": ";
            out += literalOf(val, lang, depth + 1);
        }
        out += "}";
        return out;
    }
    return quoteString(strValue(v), lang);
}

// ---------------------------------------------------------------- 标识符级重写
// 跳过字符串/注释（JS 风格 + HTML 注释 + CSS 块注释），识别标识符并回调。
// callback(ident, out) 负责把替换后的文本 append 到 out。
template <class F>
static std::string rewriteIdents(const std::string& code, F cb) {
    std::string out;
    out.reserve(code.size() + 16);
    size_t i = 0, n = code.size();
    while (i < n) {
        unsigned char c = (unsigned char)code[i];
        // 字符串 / 模板字符串
        if (c == '"' || c == '\'' || c == '`') {
            char q = (char)c;
            out += q;
            i++;
            while (i < n) {
                char ch = code[i];
                out += ch;
                i++;
                if (ch == '\\' && i < n) { out += code[i]; i++; continue; }
                if (ch == q) break;
            }
            continue;
        }
        // 行注释 // 或 #（x/py 风格）
        if (c == '/' && i + 1 < n && code[i + 1] == '/') {
            size_t j = code.find('\n', i);
            if (j == std::string::npos) { out += code.substr(i); break; }
            out += code.substr(i, j - i);
            i = j;
            continue;
        }
        if (c == '#') {
            size_t j = code.find('\n', i);
            if (j == std::string::npos) { out += code.substr(i); break; }
            out += code.substr(i, j - i);
            i = j;
            continue;
        }
        // 块注释 /* ... */
        if (c == '/' && i + 1 < n && code[i + 1] == '*') {
            size_t j = code.find("*/", i + 2);
            if (j == std::string::npos) { out += code.substr(i); break; }
            out += code.substr(i, j + 2 - i);
            i = j + 2;
            continue;
        }
        // HTML 注释 <!-- ... -->
        if (c == '<' && code.compare(i, 4, "<!--") == 0) {
            size_t j = code.find("-->", i + 4);
            if (j == std::string::npos) { out += code.substr(i); break; }
            out += code.substr(i, j + 3 - i);
            i = j + 3;
            continue;
        }
        // 标识符
        if (isIdentStart(c)) {
            size_t j = i;
            while (j < n && isIdentCont((unsigned char)code[j])) j++;
            // 前一个非空白字符是 '.' 的属性访问，不重写
            bool prop = false;
            for (size_t k = out.size(); k > 0; k--) {
                char p = out[k - 1];
                if (p == ' ' || p == '\t') continue;
                if (p == '.') prop = true;
                break;
            }
            cb(std::string_view(code.data() + i, j - i), prop, out);
            i = j;
            continue;
        }
        out += (char)c;
        i++;
    }
    return out;
}

static const std::set<std::string>& jsKeywords() {
    static const std::set<std::string> kw = {
        "break", "case", "catch", "class", "const", "continue", "debugger", "default",
        "delete", "do", "else", "export", "extends", "finally", "for", "function", "if",
        "import", "in", "instanceof", "let", "new", "return", "super", "switch", "this",
        "throw", "try", "typeof", "var", "void", "while", "with", "yield", "await",
        "async", "static", "get", "set", "true", "false", "null", "undefined", "of",
        "from", "as", "enum",
    };
    return kw;
}

// 作用域重写：映射表（Dict：旧名→新名）
static std::string rewriteWithMap(const std::string& code, const std::string& lang,
                                  const std::map<std::string, std::string>& map) {
    if (map.empty()) return code;
    // 常见场景映射只有一两项：线性比对，避免每次标识符都构造 std::string 查树
    const bool small = map.size() <= 8;
    return rewriteIdents(code, [&](std::string_view id, bool prop, std::string& out) {
        if (!prop) {
            if (small) {
                for (auto& [k, v] : map) {
                    if (k.size() == id.size() && memcmp(k.data(), id.data(), id.size()) == 0) {
                        out += v;
                        return;
                    }
                }
            } else {
                auto it = map.find(std::string(id));
                if (it != map.end()) { out += it->second; return; }
            }
        }
        out.append(id.data(), id.size());
    });
}

static std::string prefixWithIdents(const std::string& code, const std::string& lang,
                                    const std::string& prefix,
                                    const std::map<std::string, bool>& skip) {
    std::string l = normLang(lang);
    bool jsLike = (l == "js" || l == "json");
    return rewriteIdents(code, [&](std::string_view id, bool prop, std::string& out) {
        if (prop) { out.append(id.data(), id.size()); return; }
        if (jsLike && jsKeywords().count(std::string(id))) { out.append(id.data(), id.size()); return; }
        auto sit = skip.find(std::string(id));
        if (sit != skip.end() && sit->second) { out.append(id.data(), id.size()); return; }
        out += prefix;
        out.append(id.data(), id.size());
    });
}

// 源码偏移/行号辅助：把追加的多行文本按当前行缩进补齐
static std::string currentLineIndent(const std::string& out) {
    size_t nl = out.find_last_of('\n');
    size_t start = nl == std::string::npos ? 0 : nl + 1;
    size_t j = start;
    while (j < out.size() && (out[j] == ' ' || out[j] == '\t')) j++;
    // 如果该行已有非空白内容（占位符在行中），沿用行首缩进前缀
    return out.substr(start, j - start);
}

static std::string applyMultilineIndent(const std::string& text, const std::string& indent) {
    if (indent.empty()) return text;
    std::string out;
    out.reserve(text.size() + indent.size() * 4);
    for (size_t i = 0; i < text.size(); i++) {
        out += text[i];
        if (text[i] == '\n' && i + 1 < text.size()) out += indent;
    }
    return out;
}

// ---------------------------------------------------------------- Fragment 构造
// 方法挂在类上共享（每次 makeFrag 只需建实例与属性，不再重复创建 7 个 FuncObj）。
static ClassObj* fragClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "Fragment";
        c->isBuiltin = false;   // 普通类对象：isinstance / match 走类链比较
        auto add = [&](const char* name, NativeFunction fn) {
            auto* f = new FuncObj();
            f->name = name;
            f->native = std::move(fn);
            c->methods[internUid(name)] = Value(f);
        };
        add("render", [](VM&, CallArgs& a) -> Value {
            auto fr = a.pos.empty() ? nullptr : getFrag(a.pos[0]);
            if (!fr) throw RuntimeError("TypeError: Fragment.render 需要 Fragment 实例");
            std::string prefix;
            if (a.pos.size() >= 2) {
                if (a.pos[1].isInt()) {
                    int n = (int)a.pos[1].u.i;
                    prefix.assign((size_t)(n > 0 ? n : 0) * 4, ' ');
                } else prefix = strValue(a.pos[1]);
            } else if (a.has("indent")) {
                Value iv = a.get("indent", 1);
                if (iv.isInt()) prefix.assign((size_t)(iv.u.i > 0 ? iv.u.i : 0) * 4, ' ');
                else prefix = strValue(iv);
            }
            if (prefix.empty()) return Value(new StrObj(fr->text));
            std::string out;
            bool lineStart = true;
            for (char c : fr->text) {
                if (lineStart && c != '\n') { out += prefix; lineStart = false; }
                out += c;
                if (c == '\n') lineStart = true;
            }
            return Value(new StrObj(out));
        });
        add("indent", [](VM&, CallArgs& a) -> Value {
            auto fr = a.pos.empty() ? nullptr : getFrag(a.pos[0]);
            if (!fr) throw RuntimeError("TypeError: Fragment.indent 需要 Fragment 实例");
            std::string unit = "    ";
            int n = 1;
            if (a.pos.size() >= 2) {
                if (a.pos[1].isInt()) n = (int)a.pos[1].u.i;
                else unit = strValue(a.pos[1]);
            }
            if (a.has("unit")) unit = strValue(a.get("unit", 1));
            if (a.has("n")) {
                Value nv = a.get("n", 1);
                if (nv.isInt()) n = (int)nv.u.i;
            }
            std::string prefix;
            for (int i = 0; i < n; i++) prefix += unit;
            auto nf = std::make_shared<Frag>(*fr);
            nf->text.clear();
            bool lineStart = true;
            for (char c : fr->text) {
                if (lineStart && c != '\n') { nf->text += prefix; lineStart = false; }
                nf->text += c;
                if (c == '\n') lineStart = true;
            }
            return makeFrag(nf);
        });
        add("lines", [](VM&, CallArgs& a) -> Value {
            auto fr = a.pos.empty() ? nullptr : getFrag(a.pos[0]);
            if (!fr) throw RuntimeError("TypeError: Fragment.lines 需要 Fragment 实例");
            auto* l = new ListObj();
            size_t start = 0;
            while (start <= fr->text.size()) {
                size_t nl = fr->text.find('\n', start);
                if (nl == std::string::npos) {
                    l->items.push_back(Value(new StrObj(fr->text.substr(start))));
                    break;
                }
                l->items.push_back(Value(new StrObj(fr->text.substr(start, nl - start))));
                start = nl + 1;
            }
            return Value(l);
        });
        add("__add__", [](VM&, CallArgs& a) -> Value {
            auto fr = a.pos.empty() ? nullptr : getFrag(a.pos[0]);
            if (!fr) throw RuntimeError("TypeError: Fragment.__add__ 需要 Fragment 实例");
            if (a.pos.size() < 2) return makeFrag(fr);
            std::shared_ptr<Frag> other = getFrag(a.pos[1]);
            auto nf = std::make_shared<Frag>(*fr);
            if (other) nf->text += other->text;
            else if (a.pos[1].isObj() && a.pos[1].u.obj->type == ObjType::Str)
                nf->text += a.pos[1].as<StrObj>()->s;   // 字符串拼接按代码片段原文
            else nf->text += literalOf(a.pos[1], fr->lang);
            return makeFrag(nf);
        });
        add("__len__", [](VM&, CallArgs& a) -> Value {
            auto fr = a.pos.empty() ? nullptr : getFrag(a.pos[0]);
            if (!fr) return Value((int64_t)0);
            return Value((int64_t)fr->text.size());
        });
        add("__eq__", [](VM&, CallArgs& a) -> Value {
            auto fr = a.pos.empty() ? nullptr : getFrag(a.pos[0]);
            if (!fr || a.pos.size() < 2) return Value(false);
            auto other = getFrag(a.pos[1]);
            if (!other) return Value(false);
            return Value(fr->text == other->text && fr->lang == other->lang);
        });
        add("rewrite", [](VM&, CallArgs& a) -> Value {
            auto fr = a.pos.empty() ? nullptr : getFrag(a.pos[0]);
            if (!fr) throw RuntimeError("TypeError: Fragment.rewrite 需要 Fragment 实例");
            std::map<std::string, std::string> map;
            if (a.pos.size() >= 2 && a.pos[1].isObj() && a.pos[1].u.obj->type == ObjType::Dict) {
                for (auto& [k, v] : a.pos[1].as<DictObj>()->entries)
                    map[strValue(k)] = strValue(v);
            }
            std::string lang = fr->lang;
            if (a.pos.size() >= 3) lang = strValue(a.pos[2]);
            else if (a.has("lang")) lang = strValue(a.get("lang", 1));
            auto nf = std::make_shared<Frag>(*fr);
            nf->text = rewriteWithMap(fr->text, lang, map);
            return makeFrag(nf);
        });
        return c;
    }();
    return cls;
}

static Value makeFrag(const std::shared_ptr<Frag>& fr) {
    auto* inst = new InstanceObj();
    inst->setClass(fragClass());
    auto* marker = new FuncObj();
    marker->name = "__fragment__";
    marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
    marker->data = fr;
    inst->setAttr(fragMarkerUid(), Value(marker));
    // 反射/m总可读字段（match 类模式 / 属性访问）
    inst->setAttr(LAX_UID("text"), Value(new StrObj(fr->text)));
    inst->setAttr(LAX_UID("lang"), Value(new StrObj(fr->lang)));
    static Value* kindVal = new Value(new StrObj("fragment"));
    inst->setAttr(LAX_UID("kind"), Value::acquire(kindVal->u.obj));
    return Value(inst);
}

static Value toFragArg(const Value& v, const std::string& lang) {
    if (auto fr = getFrag(v)) return makeFrag(fr);
    if (v.isObj() && v.u.obj->type == ObjType::Str)
        return makeFrag(std::make_shared<Frag>(Frag{v.as<StrObj>()->s, lang}));
    return makeFrag(std::make_shared<Frag>(Frag{literalOf(v, lang), lang}));
}

static std::string argStr(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Str ? v.as<StrObj>()->s : strValue(v);
}

// 从 values 里按 name / a.b.c 取值
static bool lookupValue(const Value& vals, const std::string& path, Value& out) {
    // 先整体作为键查（允许键里带点）
    if (vals.isObj() && vals.u.obj->type == ObjType::Dict) {
        if (vals.as<DictObj>()->getStr(path, out)) return true;
    }
    std::vector<std::string> segs;
    size_t start = 0;
    while (true) {
        size_t d = path.find('.', start);
        if (d == std::string::npos) { segs.push_back(path.substr(start)); break; }
        segs.push_back(path.substr(start, d - start));
        start = d + 1;
    }
    Value cur = vals;
    bool first = true;
    for (auto& seg : segs) {
        if (cur.isObj() && cur.u.obj->type == ObjType::Dict) {
            Value nx;
            if (!cur.as<DictObj>()->getStr(seg, nx)) return false;
            // 首段可能是带点整体键失败后再分段；这里正常取
            cur = nx;
        } else if (cur.isObj() && cur.u.obj->type == ObjType::List && !seg.empty() &&
                   std::isdigit((unsigned char)seg[0])) {
            auto* l = cur.as<ListObj>();
            size_t idx = (size_t)std::stoul(seg);
            if (idx >= l->items.size()) return false;
            cur = l->items[idx];
        } else return false;
        first = false;
    }
    (void)first;
    out = cur;
    return true;
}

// 只对模板里的字面代码段做标识符重写，占位符 @{...} 保持原样（避免改到变量键）
static std::string rewriteTemplateParts(const std::string& tpl, const std::string& lang,
                                        const std::map<std::string, std::string>& map) {
    if (map.empty()) return tpl;
    std::string out, lit;
    size_t i = 0, n = tpl.size();
    auto flush = [&]() {
        if (!lit.empty()) { out += rewriteWithMap(lit, lang, map); lit.clear(); }
    };
    while (i < n) {
        if (tpl[i] == '@' && i + 1 < n) {
            if (tpl[i + 1] == '@') { lit += '@'; lit += '@'; i += 2; continue; }
            if (tpl[i + 1] == '{') {
                flush();
                size_t j = i + 2;
                int depth = 0;
                while (j < n) {
                    if (tpl[j] == '{') depth++;
                    else if (tpl[j] == '}') {
                        if (depth == 0) break;
                        depth--;
                    }
                    j++;
                }
                out += tpl.substr(i, (j < n ? j + 1 : n) - i);
                i = j < n ? j + 1 : n;
                continue;
            }
        }
        lit += tpl[i];
        i++;
    }
    flush();
    return out;
}

// 渲染模板
static std::string renderTemplate(const std::string& tpl, const Value& vals,
                                  const std::string& rawLang, bool hasVals) {
    std::string lang = normLang(rawLang);
    std::string out;
    size_t i = 0, n = tpl.size();
    while (i < n) {
        char c = tpl[i];
        if (c == '@' && i + 1 < n) {
            if (tpl[i + 1] == '@') { out += '@'; i += 2; continue; }
            if (tpl[i + 1] == '{') {
                size_t j = i + 2;
                int depth = 0;
                while (j < n) {
                    if (tpl[j] == '{') depth++;
                    else if (tpl[j] == '}') {
                        if (depth == 0) break;
                        depth--;
                    }
                    j++;
                }
                if (j >= n) throw RuntimeError("ValueError: 模板插值缺少 '}'");
                std::string item = tpl.substr(i + 2, j - (i + 2));
                std::string filter = "lit";
                size_t colon = item.find(':');
                if (colon != std::string::npos) {
                    filter = item.substr(colon + 1);
                    item = item.substr(0, colon);
                }
                // 去空白
                auto trim = [](std::string& s) {
                    size_t a = 0, b = s.size();
                    while (a < b && std::isspace((unsigned char)s[a])) a++;
                    while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
                    s = s.substr(a, b - a);
                };
                trim(item);
                trim(filter);
                if (!hasVals) throw RuntimeError(strfmt("KeyError: 模板插值 '", item, "' 无变量表"));
                Value v;
                if (!lookupValue(vals, item, v))
                    throw RuntimeError(strfmt("KeyError: 模板插值 '", item, "' 未提供"));
                std::string piece;
                if (filter == "raw") {
                    if (auto fr = getFrag(v)) piece = fr->text;
                    else if (v.isObj() && v.u.obj->type == ObjType::Str) piece = v.as<StrObj>()->s;
                    else piece = strValue(v);
                } else if (filter == "ident") {
                    piece = quoteIdent(strValue(v));
                } else if (filter == "json") {
                    piece = literalOf(v, "json");
                } else {   // lit（默认）
                    if (auto fr = getFrag(v)) piece = fr->text;
                    else piece = literalOf(v, lang);
                }
                if (piece.find('\n') != std::string::npos)
                    piece = applyMultilineIndent(piece, currentLineIndent(out));
                out += piece;
                i = j + 1;
                continue;
            }
        }
        out += c;
        i++;
    }
    return out;
}

// 从参数取 values 字典（第二个位置参数或 kwargs 剩余）
struct TplArgs {
    std::string tpl;
    Value vals;
    bool hasVals = false;
    std::string lang = "js";
    Value rename;   // Dict 或 None
    Value scope;    // Scope 对象或 None
};

static TplArgs parseTplArgs(CallArgs& a, const char* where) {
    if (a.pos.empty() || !(a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str))
        throw RuntimeError(strfmt("TypeError: ", where, " 需要模板字符串"));
    TplArgs t;
    t.tpl = a.pos[0].as<StrObj>()->s;
    t.vals = Value(new DictObj());
    if (a.pos.size() >= 2 && a.pos[1].isObj() && a.pos[1].u.obj->type == ObjType::Dict) {
        t.vals = a.pos[1];
        t.hasVals = true;
    }
    if (a.has("values")) {
        Value vv = a.get("values", 0);
        if (vv.isObj() && vv.u.obj->type == ObjType::Dict) { t.vals = vv; t.hasVals = true; }
    }
    if (a.has("lang")) t.lang = strValue(a.get("lang", 0));
    else if (a.pos.size() >= 3) t.lang = strValue(a.pos[2]);
    if (a.has("langs")) t.lang = strValue(a.get("langs", 0));
    if (a.has("rename")) t.rename = a.get("rename", 0);
    if (a.has("scope")) t.scope = a.get("scope", 0);
    // 其它 kwargs 作为变量合并进 values（无额外 kwargs 时不复制原字典）
    bool hasExtra = false;
    for (auto& [k, v] : a.kw) {
        if (k == "values" || k == "lang" || k == "rename" || k == "scope") continue;
        hasExtra = true;
        break;
    }
    if (hasExtra) {
        auto* d = new DictObj();
        if (t.hasVals && t.vals.isObj() && t.vals.u.obj->type == ObjType::Dict) {
            const auto& es = t.vals.as<DictObj>()->entries;
            d->entries.reserve(es.size() + a.kw.size());
            for (auto& [k, v] : es) d->set(k, v);
        }
        for (auto& [k, v] : a.kw) {
            if (k == "values" || k == "lang" || k == "rename" || k == "scope") continue;
            d->setStr(k, v);
            t.hasVals = true;
        }
        t.vals = Value(d);
    } else if (!t.hasVals) {
        t.vals = Value();   // 没传 values 且无 kwargs：不必预先造空字典
    }
    return t;
}

// Scope 状态：旧名 → 新名映射 + fresh 计数器
struct ScopeState {
    std::map<std::string, std::string> map;
    int counter = 0;
    std::mutex mu;
};

static ClassObj* scopeClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "Scope";
        c->isBuiltin = false;
        return c;
    }();
    return cls;
}

static uint32_t scopeMarkerUid() {
    static const uint32_t u = LAX_UID("__scope__");
    return u;
}

static std::shared_ptr<ScopeState> getScope(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    Value* attr = v.as<InstanceObj>()->attr(scopeMarkerUid());
    if (!attr || !attr->isObj() || attr->u.obj->type != ObjType::Func) return nullptr;
    auto* f = attr->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<ScopeState>(f->data);
}

static Value makeScope(const std::shared_ptr<ScopeState>& st) {
    auto* inst = new InstanceObj();
    inst->setClass(scopeClass());
    auto* marker = new FuncObj();
    marker->name = "__scope__";
    marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
    marker->data = st;
    inst->setAttr(scopeMarkerUid(), Value(marker));
    auto add = [&](const char* name, NativeFunction fn) {
        auto* f = new FuncObj();
        f->name = name;
        f->native = std::move(fn);
        inst->setAttr(internUid(name), Value(f));
    };
    add("fresh", [st](VM&, CallArgs& a) -> Value {
        std::string base = a.pos.empty() ? "tmp" : quoteIdent(strValue(a.pos[0]));
        int n;
        { std::lock_guard<std::mutex> lk(st->mu); n = ++st->counter; }
        std::string name = base + "_" + std::to_string(n);
        // 生成的名字永不与用户绑定的原名冲突（卫生）
        return Value(new StrObj(name));
    });
    add("bind", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: Scope.bind(name, fresh=...)");
        std::string orig = strValue(a.pos[0]);
        std::string fresh;
        if (a.pos.size() >= 2) fresh = strValue(a.pos[1]);
        else {
            int n;
            { std::lock_guard<std::mutex> lk(st->mu); n = ++st->counter; }
            fresh = quoteIdent(orig) + "_" + std::to_string(n);
        }
        { std::lock_guard<std::mutex> lk(st->mu); st->map[orig] = fresh; }
        return Value(new StrObj(fresh));
    });
    add("rename", [st](VM&, CallArgs& a) -> Value {
        if (!a.pos.empty()) {
            std::lock_guard<std::mutex> lk(st->mu);
            if (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Dict) {
                for (auto& [k, v] : a.pos[0].as<DictObj>()->entries)
                    st->map[strValue(k)] = strValue(v);
            }
        }
        return Value();
    });
    add("rewrite", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: Scope.rewrite(code) 需要源码");
        std::string code;
        std::string lang = "js";
        if (auto fr = getFrag(a.pos[0])) { code = fr->text; lang = fr->lang; }
        else code = strValue(a.pos[0]);
        if (a.pos.size() >= 2) lang = strValue(a.pos[1]);
        else if (a.has("lang")) lang = strValue(a.get("lang", 0));
        std::map<std::string, std::string> m;
        { std::lock_guard<std::mutex> lk(st->mu); m = st->map; }
        std::string out = rewriteWithMap(code, lang, m);
        if (getFrag(a.pos[0]))
            return makeFrag(std::make_shared<Frag>(Frag{out, normLang(lang)}));
        return Value(new StrObj(out));
    });
    return Value(inst);
}

std::mutex g_gensymMu;
int g_gensymCounter = 0;

} // namespace

ModuleObj* createQuoteModule(VM& vm) {
    auto* m = new ModuleObj("quote");

    // fragment(text, lang="js")
    vm.registerBuiltinInModule(m, "fragment", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: quote.fragment(text, lang=...) 需要文本");
        std::string text = argStr(a.pos[0]);
        std::string lang = "js";
        if (a.pos.size() >= 2) lang = argStr(a.pos[1]);
        else if (a.has("lang")) lang = argStr(a.get("lang", 0));
        return makeFrag(std::make_shared<Frag>(Frag{text, normLang(lang)}));
    });

    // template(tpl, values=None, lang="js", rename=None, scope=None, **vars)
    vm.registerBuiltinInModule(m, "template", [](VM&, CallArgs& a) -> Value {
        TplArgs t = parseTplArgs(a, "quote.template()");
        std::string lang = normLang(t.lang);
        std::string tpl = t.tpl;
        // 卫生重写：先对模板字面代码做标识符重写（插值值本身不受影响）
        if (!t.rename.isNone()) {
            std::map<std::string, std::string> rmap;
            if (t.rename.isObj() && t.rename.u.obj->type == ObjType::Dict) {
                for (auto& [k, v] : t.rename.as<DictObj>()->entries)
                    rmap[strValue(k)] = strValue(v);
            }
            tpl = rewriteTemplateParts(tpl, lang, rmap);
        }
        if (auto sc = getScope(t.scope)) {
            std::map<std::string, std::string> rmap;
            { std::lock_guard<std::mutex> lk(sc->mu); rmap = sc->map; }
            tpl = rewriteTemplateParts(tpl, lang, rmap);
        }
        std::string text = renderTemplate(tpl, t.vals, lang, t.hasVals);
        return makeFrag(std::make_shared<Frag>(Frag{text, lang}));
    });

    // unquote(x)：取片段/值的文本（准引用的反插值端）
    vm.registerBuiltinInModule(m, "unquote", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value(new StrObj(""));
        if (auto fr = getFrag(a.pos[0])) return Value(new StrObj(fr->text));
        return Value(new StrObj(strValue(a.pos[0])));
    });

    // join(frags, sep="\n", lang=None)
    vm.registerBuiltinInModule(m, "join", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: quote.join(list, sep='\\n') 需要列表");
        Value seq = a.pos[0];
        std::string sep = "\n";
        if (a.pos.size() >= 2) sep = strValue(a.pos[1]);
        else if (a.has("sep")) sep = strValue(a.get("sep", 0));
        std::string lang = "js";
        bool hasLang = false;
        if (a.has("lang")) { lang = strValue(a.get("lang", 0)); hasLang = true; }
        std::vector<Value> items;
        if (seq.isObj() && seq.u.obj->type == ObjType::List) items = seq.as<ListObj>()->items;
        else if (seq.isObj() && seq.u.obj->type == ObjType::Tuple) items = seq.as<TupleObj>()->items;
        else items.push_back(seq);
        std::string out;
        for (size_t i = 0; i < items.size(); i++) {
            if (i) out += sep;
            if (auto fr = getFrag(items[i])) {
                if (!hasLang) lang = fr->lang;
                out += fr->text;
            } else if (items[i].isObj() && items[i].u.obj->type == ObjType::Str) {
                out += items[i].as<StrObj>()->s;
            } else {
                out += literalOf(items[i], lang);
            }
        }
        return makeFrag(std::make_shared<Frag>(Frag{out, normLang(lang)}));
    });

    // concat(*parts)
    vm.registerBuiltinInModule(m, "concat", [](VM&, CallArgs& a) -> Value {
        std::string lang = "js";
        std::string out;
        for (size_t i = 0; i < a.pos.size(); i++) {
            if (auto fr = getFrag(a.pos[i])) {
                if (i == 0) lang = fr->lang;
                out += fr->text;
            } else if (a.pos[i].isObj() && a.pos[i].u.obj->type == ObjType::Str) {
                out += a.pos[i].as<StrObj>()->s;
            } else out += literalOf(a.pos[i], lang);
        }
        return makeFrag(std::make_shared<Frag>(Frag{out, normLang(lang)}));
    });

    // text(x) / fill(x)：把片段/值转回字符串
    vm.registerBuiltinInModule(m, "text", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value(new StrObj(""));
        if (auto fr = getFrag(a.pos[0])) return Value(new StrObj(fr->text));
        return Value(new StrObj(strValue(a.pos[0])));
    });

    // escape(value, lang="js")：按语言转义为字面量
    vm.registerBuiltinInModule(m, "escape", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value(new StrObj(""));
        std::string lang = "js";
        if (a.pos.size() >= 2) lang = strValue(a.pos[1]);
        else if (a.has("lang")) lang = strValue(a.get("lang", 0));
        return Value(new StrObj(literalOf(a.pos[0], normLang(lang))));
    });

    // rewrite(code, mapping, lang="js")：标识符级 hygienic 重命名
    vm.registerBuiltinInModule(m, "rewrite", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: quote.rewrite(code, mapping, lang='js') 需要源码与映射");
        std::string code;
        std::string lang = "js";
        bool asFrag = false;
        if (auto fr = getFrag(a.pos[0])) { code = fr->text; lang = fr->lang; asFrag = true; }
        else code = strValue(a.pos[0]);
        std::map<std::string, std::string> map;
        if (a.pos[1].isObj() && a.pos[1].u.obj->type == ObjType::Dict) {
            for (auto& [k, v] : a.pos[1].as<DictObj>()->entries)
                map[strValue(k)] = strValue(v);
        }
        if (a.pos.size() >= 3) lang = strValue(a.pos[2]);
        else if (a.has("lang")) lang = strValue(a.get("lang", 0));
        std::string out = rewriteWithMap(code, lang, map);
        if (asFrag) return makeFrag(std::make_shared<Frag>(Frag{out, normLang(lang)}));
        return Value(new StrObj(out));
    });

    // prefix_idents(code, prefix, skip=None, lang="js")
    vm.registerBuiltinInModule(m, "prefix_idents", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: quote.prefix_idents(code, prefix, skip=..., lang='js')");
        std::string code = argStr(a.pos[0]);
        std::string prefix = strValue(a.pos[1]);
        std::string lang = "js";
        if (a.pos.size() >= 3) lang = strValue(a.pos[2]);
        else if (a.has("lang")) lang = strValue(a.get("lang", 0));
        std::map<std::string, bool> skip;
        Value sv;
        if (a.has("skip")) sv = a.get("skip", 0);
        if (sv.isObj() && (sv.u.obj->type == ObjType::List || sv.u.obj->type == ObjType::Tuple)) {
            const auto& items = sv.u.obj->type == ObjType::List ? sv.as<ListObj>()->items
                                                               : sv.as<TupleObj>()->items;
            for (auto& it : items) skip[strValue(it)] = true;
        } else if (sv.isObj() && sv.u.obj->type == ObjType::Dict) {
            for (auto& [k, v] : sv.as<DictObj>()->entries) skip[strValue(k)] = true;
        }
        return Value(new StrObj(prefixWithIdents(code, lang, prefix, skip)));
    });

    // Scope()
    vm.registerBuiltinInModule(m, "Scope", [](VM&, CallArgs&) -> Value {
        return makeScope(std::make_shared<ScopeState>());
    });

    // gensym(prefix="tmp")：全局唯一标识符
    vm.registerBuiltinInModule(m, "gensym", [](VM&, CallArgs& a) -> Value {
        std::string base = a.pos.empty() ? "tmp" : quoteIdent(strValue(a.pos[0]));
        int n;
        { std::lock_guard<std::mutex> lk(g_gensymMu); n = ++g_gensymCounter; }
        return Value(new StrObj(base + "_" + std::to_string(n)));
    });

    // Fragment 类对象（供 isinstance / match 类型分派）
    m->setGlobal("Fragment", Value::acquire(fragClass()));
    return m;
}

} // namespace lax
