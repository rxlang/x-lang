// pegmod.cpp - PEG / 解析器组合子（愿望清单 4.1）
// ---------------------------------------------------------------------------
// 给 x-lang 提供声明式的外部语法解析基础设施：
//   · 组合子：literal / token / regex / any / seq / choice / many / optional /
//             not_ / and_ / eof / ref / map / capture / node / const / empty
//   · 回溯：choice/seq/many/optional 失败时恢复输入位置；记录最远失败点与期望
//   · 命名捕获：capture(name, rule) 与 node(type, {字段: rule}) 产出统一节点
//   · 带位置节点：GenericNode（ast 模块同一套 dump/walk/visitor/反射），
//     自带 line/col/end_line/end_col 与码点偏移 start/end/span/text
//   · 错误 span：解析失败抛 SyntaxError，消息含文件名、行列、码点偏移范围与期望
// 位置口径与 1.1（re 码点偏移）/ 1.5（IR 位置表）/ 4.6（sourcemap）保持一致。
#include "vm.h"
#include "obj.h"
#include "ast.h"
#include "fast_regex.h"
#include <regex>
#include <algorithm>
#include <memory>

namespace lax {

namespace {

struct Rule;
using RulePtr = std::shared_ptr<Rule>;

struct Rule {
    enum Kind {
        Lit, Token, Rx, Any, Seq, Choice, Many, Optional, Not, And, Eof,
        Ref, Node, Map, Cap, Const, Empty,
    } kind = Empty;

    std::string text;                 // literal / regex pattern / node type / token
    std::string rname;                // 可选显示名（错误消息用）
    std::vector<RulePtr> subs;
    std::vector<std::string> fields;  // Node 字段名（与 subs 平行，空字符串表示 Cap 合并）
    Value fn;                         // Ref 的构造器 / Map 的函数 / Const 的值
    int min = 0;
    int max = -1;
    std::shared_ptr<std::regex> rx;
    std::shared_ptr<FastRegex> fastRx;   // 可空：nullptr 时回退 std::regex
    RulePtr cached;                   // Ref 解析后缓存
};

static RulePtr makeRule(Rule::Kind k) {
    auto r = std::make_shared<Rule>();
    r->kind = k;
    return r;
}

// ---------------------------------------------------------------- 小工具
static const std::string& strArg(const Value& v) {
    static const std::string empty;
    if (v.isObj() && v.u.obj->type == ObjType::Str) return v.as<StrObj>()->s;
    return empty;
}
static bool isStr(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Str;
}

static uint32_t ruleMarkerUid() {
    static const uint32_t u = LAX_UID("__peg_rule__");
    return u;
}
static uint32_t parseMethodUid() {
    static const uint32_t u = LAX_UID("parse");
    return u;
}

static ClassObj* ruleClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "Rule";
        c->isBuiltin = true;
        return c;
    }();
    return cls;
}

struct ParseCtx;

static Value doParse(VM& vm, const RulePtr& root, const std::string& src,
                     const std::string& filename);

static RulePtr getRule(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    auto* inst = v.as<InstanceObj>();
    Value* attr = inst->attr(ruleMarkerUid());
    if (!attr) return nullptr;
    if (!attr->isObj() || attr->u.obj->type != ObjType::Func) return nullptr;
    auto* f = attr->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<Rule>(f->data);
}

// 把 Rule 包装成 x 里的值：实例（cls = Rule），隐藏属性挂 C++ 状态，
// 另暴露 .parse(src, filename=...) 方法。
static Value wrapRule(const RulePtr& r) {
    auto* inst = new InstanceObj();
    inst->setClass(ruleClass());
    // 隐藏标记：原生 FuncObj 的 data 持有 shared_ptr<Rule>（只在本文件内读取）
    auto* marker = new FuncObj();
    marker->name = "__peg_rule__";
    marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
    marker->data = r;
    inst->setAttr(ruleMarkerUid(), Value(marker));
    auto* pfn = new FuncObj();
    pfn->name = "parse";
    pfn->native = [r](VM& vm, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: parse() 需要源码文本");
        const std::string& src = strArg(a.pos[0]);
        std::string fn = "<string>";
        if (a.pos.size() >= 2) fn = strArg(a.pos[1]);
        else if (a.has("filename")) fn = strArg(a.get("filename", 0));
        return doParse(vm, r, src, fn);
    };
    inst->setAttr(parseMethodUid(), Value(pfn));
    return Value(inst);
}

static RulePtr ruleArg(const Value& v, const char* where) {
    RulePtr r = getRule(v);
    if (!r) throw RuntimeError(strfmt("TypeError: ", where, " 需要解析规则（由 peg 组合子构造）"));
    return r;
}

// ---------------------------------------------------------------- 解析上下文
struct ParseCtx {
    VM& vm;
    std::string filename;
    std::shared_ptr<std::string> srcPtr;   // 仅在创建 AST 节点时按需生成
    const std::string& src;
    size_t pos = 0;
    size_t bestPos = 0;
    std::string bestExpected;
    mutable std::vector<size_t> lineStarts;
    mutable std::vector<uint32_t> charPrefix;  // 前缀码点数（仅首次需要行列时构建）
    mutable bool linesBuilt = false;
    std::shared_ptr<std::vector<std::unique_ptr<ast::AST>>> arena;
    int depth = 0;

    ParseCtx(VM& v, const std::string& s, const std::string& fn)
        : vm(v), filename(fn), src(s) {}

    void ensureLines() const {
        if (linesBuilt) return;
        linesBuilt = true;
        lineStarts.push_back(0);
        charPrefix.reserve(src.size() + 1);
        charPrefix.push_back(0);
        uint32_t cnt = 0;
        for (size_t i = 0; i < src.size(); i++) {
            unsigned char ch = (unsigned char)src[i];
            if (ch == '\n') lineStarts.push_back(i + 1);
            if ((ch & 0xC0) != 0x80) cnt++;
            charPrefix.push_back(cnt);
        }
    }

    uint32_t charIndex(size_t bytePos) const {
        if (bytePos > src.size()) bytePos = src.size();
        ensureLines();
        return charPrefix[bytePos];
    }

    void fail(size_t at, const std::string& expected) {
        if (expected.empty()) return;
        if (at > bestPos) {
            bestPos = at;
            bestExpected = expected;
        } else if (at == bestPos && !bestExpected.empty() &&
                   bestExpected.find(expected) == std::string::npos) {
            bestExpected += " 或 " + expected;
        } else if (at == bestPos && bestExpected.empty()) {
            bestExpected = expected;
        }
    }

    void lineCol(size_t bytePos, int& line, int& col) const {
        if (bytePos > src.size()) bytePos = src.size();
        ensureLines();
        auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), bytePos);
        size_t li = (size_t)(it - lineStarts.begin());
        if (li == 0) li = 1;
        line = (int)li;
        size_t ls = lineStarts[li - 1];
        col = (int)(charPrefix[bytePos] - charPrefix[ls]) + 1;
    }
};

static bool isIdentByte(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c >= 0x80;
}

// Value → AST 字段值（节点字段支持节点/节点列表/字符串/数字/布尔/None）
static ast::FieldValue valueToField(const Value& v) {
    if (v.isNone()) return nullptr;
    if (v.isBool()) return v.u.b;
    if (v.isInt()) return v.u.i;
    if (v.isFloat()) return v.u.d;
    if (isStr(v)) return strArg(v);
    if (v.isObj() && v.u.obj->type == ObjType::AstNode) {
        auto* n = v.as<AstNodeObj>();
        return static_cast<ast::AST*>(n->node);
    }
    if (v.isObj() && (v.u.obj->type == ObjType::List || v.u.obj->type == ObjType::Tuple)) {
        const auto& items = v.u.obj->type == ObjType::List ? v.as<ListObj>()->items
                                                           : v.as<TupleObj>()->items;
        if (items.empty()) return std::vector<ast::AST*>{};
        bool allNode = true, allStr = true, allInt = true;
        for (auto& it : items) {
            if (!(it.isObj() && it.u.obj->type == ObjType::AstNode)) allNode = false;
            if (!isStr(it)) allStr = false;
            if (!it.isInt()) allInt = false;
        }
        if (allNode) {
            std::vector<ast::AST*> out;
            for (auto& it : items)
                out.push_back(static_cast<ast::AST*>(it.as<AstNodeObj>()->node));
            return out;
        }
        if (allStr) {
            std::vector<std::string> out;
            for (auto& it : items) out.push_back(strArg(it));
            return out;
        }
        if (allInt) {
            std::vector<int64_t> out;
            for (auto& it : items) out.push_back(it.u.i);
            return out;
        }
        // 嵌套/混合列表：保留结构（FieldList），访问时仍是 list
        auto fl = std::make_shared<ast::FieldList>();
        for (auto& it : items) fl->items.push_back(valueToField(it));
        return fl;
    }
    if (v.isObj() && v.u.obj->type == ObjType::Dict) {
        auto fl = std::make_shared<ast::FieldList>();
        for (auto& [k, val] : v.as<DictObj>()->entries) {
            auto pair = std::make_shared<ast::FieldList>();
            pair->items.push_back(valueToField(k));
            pair->items.push_back(valueToField(val));
            fl->items.push_back(pair);
        }
        return fl;
    }
    // 其它类型降级成字符串（保证节点可 dump）
    return strValue(v);
}

// ---------------------------------------------------------------- 组合子执行
static bool evalRule(ParseCtx& c, const RulePtr& r, Value& out);

static bool evalRuleInner(ParseCtx& c, const RulePtr& r, Value& out) {
    const std::string& s = c.src;
    switch (r->kind) {
        case Rule::Lit: {
            if (c.pos + r->text.size() <= s.size() &&
                s.compare(c.pos, r->text.size(), r->text) == 0) {
                c.pos += r->text.size();
                out = Value(new StrObj(r->text));
                return true;
            }
            c.fail(c.pos, "'" + r->text + "'");
            return false;
        }
        case Rule::Token: {
            if (c.pos + r->text.size() <= s.size() &&
                s.compare(c.pos, r->text.size(), r->text) == 0) {
                size_t endp = c.pos + r->text.size();
                bool ok = true;
                if (!r->text.empty()) {
                    unsigned char last = (unsigned char)r->text.back();
                    // 关键字边界：只在字面量以标识符字符结尾时检查后续
                    bool identTail = isIdentByte(last);
                    if (identTail && endp < s.size() &&
                        isIdentByte((unsigned char)s[endp]))
                        ok = false;
                }
                if (ok) {
                    c.pos = endp;
                    out = Value(new StrObj(r->text));
                    return true;
                }
            }
            c.fail(c.pos, "'" + r->text + "'");
            return false;
        }
        case Rule::Rx: {
            if (r->fastRx) {
                int64_t ep = r->fastRx->match(s.data(), s.size(), c.pos);
                if (ep >= 0) {
                    size_t np = (size_t)ep;
                    // 不把位置停在 UTF-8 续字节中间
                    while (np < s.size() && ((unsigned char)s[np] & 0xC0) == 0x80) np++;
                    out = Value(new StrObj(s.substr(c.pos, np - c.pos)));
                    c.pos = np;
                    return true;
                }
                c.fail(c.pos, "/" + r->text + "/");
                return false;
            }
            const std::regex& re = *r->rx;
            std::match_results<std::string::const_iterator> m;
            auto begin = s.begin() + (std::ptrdiff_t)c.pos;
            if (std::regex_search(begin, s.end(), m, re,
                                  std::regex_constants::match_continuous)) {
                size_t len = (size_t)m.length(0);
                size_t np = c.pos + len;
                // 不把位置停在 UTF-8 续字节中间
                while (np < s.size() && ((unsigned char)s[np] & 0xC0) == 0x80) np++;
                out = Value(new StrObj(s.substr(c.pos, np - c.pos)));
                c.pos = np;
                return true;
            }
            c.fail(c.pos, "/" + r->text + "/");
            return false;
        }
        case Rule::Any: {
            if (c.pos >= s.size()) { c.fail(c.pos, "任意字符"); return false; }
            size_t np = utf8Next(s, c.pos);
            out = Value(new StrObj(s.substr(c.pos, np - c.pos)));
            c.pos = np;
            return true;
        }
        case Rule::Seq: {
            size_t start = c.pos;
            auto* lst = new ListObj();
            lst->items.reserve(r->subs.size());
            for (auto& sub : r->subs) {
                Value v;
                if (!evalRule(c, sub, v)) {
                    delete lst;
                    c.pos = start;
                    return false;
                }
                lst->items.push_back(std::move(v));
            }
            out = Value(lst);
            return true;
        }
        case Rule::Choice: {
            size_t start = c.pos;
            for (auto& sub : r->subs) {
                c.pos = start;
                Value v;
                if (evalRule(c, sub, v)) { out = v; return true; }
            }
            c.pos = start;
            if (r->subs.empty()) c.fail(start, "空选择");
            return false;
        }
        case Rule::Many: {
            size_t start = c.pos;
            auto* lst = new ListObj();
            int count = 0;
            while (r->max < 0 || count < r->max) {
                size_t before = c.pos;
                Value v;
                if (!evalRule(c, r->subs[0], v)) { c.pos = before; break; }
                if (c.pos == before) break;   // 零宽成功：防止死循环
                // 若本次成功但超过上限（max==count）会先在上面的条件拦住
                lst->items.push_back(std::move(v));
                count++;
            }
            if (count < r->min) {
                delete lst;
                c.pos = start;
                c.fail(start, strfmt("至少 ", r->min, " 个重复项"));
                return false;
            }
            out = Value(lst);
            return true;
        }
        case Rule::Optional: {
            size_t start = c.pos;
            Value v;
            if (evalRule(c, r->subs[0], v)) { out = v; return true; }
            c.pos = start;
            out = Value();
            return true;
        }
        case Rule::Not: {
            size_t start = c.pos;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            c.pos = start;
            if (ok) { c.fail(start, "非预期输入"); return false; }
            out = Value();
            return true;
        }
        case Rule::And: {
            size_t start = c.pos;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            c.pos = start;
            if (!ok) { c.fail(start, "前瞻失败"); return false; }
            out = v;
            return true;
        }
        case Rule::Eof: {
            if (c.pos >= s.size()) { out = Value(); return true; }
            c.fail(c.pos, "输入结束");
            return false;
        }
        case Rule::Ref: {
            if (!r->cached) {
                if (!r->subs.empty()) {
                    r->cached = r->subs[0];
                } else {
                    CallArgs ca;
                    Value rv = c.vm.callValue(r->fn, ca);
                    RulePtr got = getRule(rv);
                    if (!got)
                        throw RuntimeError("TypeError: peg.ref() 的回调必须返回解析规则");
                    r->cached = got;
                }
            }
            return evalRule(c, r->cached, out);
        }
        case Rule::Node: {
            size_t start = c.pos;
            auto* gn = new ast::GenericNode();
            gn->tag = r->text;
            gn->filename = c.filename;
            for (size_t i = 0; i < r->subs.size(); i++) {
                const RulePtr& sub = r->subs[i];
                if (sub->kind == Rule::Cap) {
                    // 命名捕获直接并入字段，省掉临时 Dict 与键字符串拷贝
                    Value v;
                    if (!evalRule(c, sub->subs[0], v)) {
                        c.pos = start;
                        delete gn;
                        return false;
                    }
                    gn->addField(sub->rname, valueToField(v));
                    continue;
                }
                Value v;
                if (!evalRule(c, sub, v)) {
                    c.pos = start;
                    delete gn;
                    // 回滚 arena 里本次已创建的节点无妨（保持短生命周期）
                    return false;
                }
                if (i < r->fields.size() && !r->fields[i].empty()) {
                    gn->addField(r->fields[i], valueToField(v));
                }
            }
            if (!c.srcPtr) c.srcPtr = std::make_shared<std::string>(c.src);
            gn->source = c.srcPtr;
            size_t end = c.pos;
            int l0 = 1, c0 = 1, l1 = 1, c1 = 1;
            c.lineCol(start, l0, c0);
            c.lineCol(end, l1, c1);
            gn->line = l0;
            gn->col = c0;
            gn->endLine = l1;
            gn->endCol = c1;
            gn->startOffset = (int64_t)c.charIndex(start);
            gn->endOffset = (int64_t)c.charIndex(end);
            if (!c.arena) c.arena = std::make_shared<std::vector<std::unique_ptr<ast::AST>>>();
            c.arena->emplace_back(gn);
            auto* o = new AstNodeObj();
            o->node = gn;
            o->typeName = gn->tag;
            o->arena = c.arena;
            out = Value(o);
            return true;
        }
        case Rule::Map: {
            size_t start = c.pos;
            Value v;
            if (!evalRule(c, r->subs[0], v)) { c.pos = start; return false; }
            CallArgs ca;
            ca.pos.push_back(v);
            out = c.vm.callValue(r->fn, ca);
            return true;
        }
        case Rule::Cap: {
            size_t start = c.pos;
            Value v;
            if (!evalRule(c, r->subs[0], v)) { c.pos = start; return false; }
            auto* d = new DictObj();
            d->set(Value(new StrObj(r->rname)), v);
            out = Value(d);
            return true;
        }
        case Rule::Const: {
            out = r->fn;
            return true;
        }
        case Rule::Empty: {
            out = Value();
            return true;
        }
    }
    return false;
}

struct ParseDepthGuard {
    int& d;
    explicit ParseDepthGuard(int& x) : d(x) { ++d; }
    ~ParseDepthGuard() { --d; }
};

static bool evalRule(ParseCtx& c, const RulePtr& r, Value& out) {
    if (!r) return false;
    if (c.depth >= 4000)
        throw RuntimeError("RecursionError: 解析递归过深（可能存在左递归）");
    ParseDepthGuard g(c.depth);
    return evalRuleInner(c, r, out);
}

static Value doParse(VM& vm, const RulePtr& root, const std::string& src,
                     const std::string& filename) {
    ParseCtx c(vm, src, filename);
    Value out;
    if (evalRule(c, root, out)) {
        return out;
    }
    int line = 1, col = 1;
    c.lineCol(c.bestPos, line, col);
    int64_t charPos = (int64_t)c.charIndex(c.bestPos);
    std::string expected = c.bestExpected.empty() ? "有效输入" : c.bestExpected;
    throw RuntimeError(strfmt("SyntaxError: ", filename, ":", line, ":", col,
                              ": 期望 ", expected, "（行 ", line, " 列 ", col,
                              "，偏移 ", charPos, "..", charPos + 1, "）"));
}

// ---------------------------------------------------------------- 模块
static Value ruleArgAt(CallArgs& a, int idx, const char* where) {
    if (idx >= (int)a.pos.size())
        throw RuntimeError(strfmt("TypeError: ", where, " 缺少规则参数"));
    return a.pos[idx];
}

} // namespace

ModuleObj* createPegModule(VM& vm) {
    auto* m = new ModuleObj("peg");

    // literal(s) / lit(s)
    auto mkLit = [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.literal() 需要字符串");
        auto r = makeRule(Rule::Lit);
        r->text = strArg(a.pos[0]);
        return wrapRule(r);
    };
    vm.registerBuiltinInModule(m, "literal", mkLit);
    vm.registerBuiltinInModule(m, "lit", mkLit);

    // token(s)：字面量 + 标识符边界（避免 "if" 命中 "iffy"）
    vm.registerBuiltinInModule(m, "token", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.token() 需要字符串");
        auto r = makeRule(Rule::Token);
        r->text = strArg(a.pos[0]);
        return wrapRule(r);
    });

    // regex(pattern)
    vm.registerBuiltinInModule(m, "regex", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.regex() 需要正则字符串");
        auto r = makeRule(Rule::Rx);
        r->text = strArg(a.pos[0]);
        try {
            r->rx = std::make_shared<std::regex>(r->text, std::regex::ECMAScript);
        } catch (std::regex_error& e) {
            throw RuntimeError(strfmt("ValueError: 无效正则 '", r->text, "': ", e.what()));
        }
        r->fastRx = FastRegex::compile(r->text);
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "any", [](VM&, CallArgs&) -> Value {
        return wrapRule(makeRule(Rule::Any));
    });
    vm.registerBuiltinInModule(m, "eof", [](VM&, CallArgs&) -> Value {
        return wrapRule(makeRule(Rule::Eof));
    });
    vm.registerBuiltinInModule(m, "empty", [](VM&, CallArgs&) -> Value {
        return wrapRule(makeRule(Rule::Empty));
    });

    // const(v)：零宽，产出固定值（默认值/标记用）
    vm.registerBuiltinInModule(m, "const", [](VM&, CallArgs& a) -> Value {
        auto r = makeRule(Rule::Const);
        r->fn = a.pos.empty() ? Value() : a.pos[0];
        return wrapRule(r);
    });

    // seq(*rules)
    vm.registerBuiltinInModule(m, "seq", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.seq() 至少需要一个规则");
        auto r = makeRule(Rule::Seq);
        for (size_t i = 0; i < a.pos.size(); i++)
            r->subs.push_back(ruleArg(a.pos[i], "peg.seq()"));
        return wrapRule(r);
    });

    // choice(*rules)
    vm.registerBuiltinInModule(m, "choice", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.choice() 至少需要一个规则");
        auto r = makeRule(Rule::Choice);
        for (size_t i = 0; i < a.pos.size(); i++)
            r->subs.push_back(ruleArg(a.pos[i], "peg.choice()"));
        return wrapRule(r);
    });

    // many(rule, min=0, max=-1) / many1(rule)
    auto mkMany = [](int defMin) {
        return [defMin](VM&, CallArgs& a) -> Value {
            if (a.pos.empty())
                throw RuntimeError("TypeError: peg.many() 需要规则参数");
            auto r = makeRule(Rule::Many);
            r->subs.push_back(ruleArg(a.pos[0], "peg.many()"));
            r->min = defMin;
            if (a.pos.size() >= 2 && a.pos[1].isInt()) r->min = (int)a.pos[1].u.i;
            else if (a.has("min")) {
                Value mv = a.get("min", 0);
                if (mv.isInt()) r->min = (int)mv.u.i;
            }
            if (a.has("max")) {
                Value mv = a.get("max", 0);
                if (mv.isInt()) r->max = (int)mv.u.i;
            }
            return wrapRule(r);
        };
    };
    vm.registerBuiltinInModule(m, "many", mkMany(0));
    vm.registerBuiltinInModule(m, "many1", mkMany(1));

    auto mkOpt = [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.optional() 需要规则参数");
        auto r = makeRule(Rule::Optional);
        r->subs.push_back(ruleArg(a.pos[0], "peg.optional()"));
        return wrapRule(r);
    };
    vm.registerBuiltinInModule(m, "optional", mkOpt);
    vm.registerBuiltinInModule(m, "opt", mkOpt);

    vm.registerBuiltinInModule(m, "not_", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.not_() 需要规则参数");
        auto r = makeRule(Rule::Not);
        r->subs.push_back(ruleArg(a.pos[0], "peg.not_()"));
        return wrapRule(r);
    });
    vm.registerBuiltinInModule(m, "and_", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.and_() 需要规则参数");
        auto r = makeRule(Rule::And);
        r->subs.push_back(ruleArg(a.pos[0], "peg.and_()"));
        return wrapRule(r);
    });

    // ref(rule | lambda: rule)：递归引用
    auto mkRef = [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.ref() 需要规则或回调");
        auto r = makeRule(Rule::Ref);
        RulePtr direct = getRule(a.pos[0]);
        if (direct) r->cached = direct;
        else r->fn = a.pos[0];
        return wrapRule(r);
    };
    vm.registerBuiltinInModule(m, "ref", mkRef);
    vm.registerBuiltinInModule(m, "lazy", mkRef);

    // map(rule, fn)：对子结果做变换（语义动作）
    vm.registerBuiltinInModule(m, "map", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: peg.map() 需要 (rule, fn)");
        auto r = makeRule(Rule::Map);
        r->subs.push_back(ruleArg(a.pos[0], "peg.map()"));
        r->fn = a.pos[1];
        return wrapRule(r);
    });

    // capture(name, rule)：命名捕获，产出 {name: value}
    vm.registerBuiltinInModule(m, "capture", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2 || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.capture(name, rule) 需要字符串名与规则");
        auto r = makeRule(Rule::Cap);
        r->rname = strArg(a.pos[0]);
        r->subs.push_back(ruleArg(a.pos[1], "peg.capture()"));
        return wrapRule(r);
    });

    // node(type, {字段: rule}) 或 node(type, capture(...), ...)
    vm.registerBuiltinInModule(m, "node", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.node() 第一个参数须为节点类型名");
        auto r = makeRule(Rule::Node);
        r->text = strArg(a.pos[0]);
        size_t argStart = 1;
        if (a.pos.size() >= 2 && a.pos[1].isObj() &&
            a.pos[1].u.obj->type == ObjType::Dict) {
            // {字段名: 规则}：按字典插入顺序即命名捕获顺序
            auto* d = a.pos[1].as<DictObj>();
            for (auto& [k, v] : d->entries) {
                if (!isStr(k)) throw RuntimeError("TypeError: peg.node() 字段名须为字符串");
                r->fields.push_back(strArg(k));
                r->subs.push_back(ruleArg(v, "peg.node()"));
            }
            argStart = 2;
            // 其余位置参数若是 capture 也可追加
        }
        for (size_t i = argStart; i < a.pos.size(); i++) {
            RulePtr sub = ruleArg(a.pos[i], "peg.node()");
            r->fields.push_back("");
            r->subs.push_back(sub);
        }
        // 关键字参数作为字段：node("X", name=rule)
        for (auto& [k, v] : a.kw) {
            r->fields.push_back(k);
            r->subs.push_back(ruleArg(v, "peg.node()"));
        }
        if (r->subs.empty())
            throw RuntimeError("TypeError: peg.node() 至少需要一个字段规则");
        return wrapRule(r);
    });

    // parse(rule, text, filename="<string>")
    vm.registerBuiltinInModule(m, "parse", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: peg.parse(rule, text, filename=...) 需要规则与文本");
        RulePtr r = ruleArg(a.pos[0], "peg.parse()");
        if (!isStr(a.pos[1]))
            throw RuntimeError("TypeError: peg.parse() 的文本参数须为字符串");
        const std::string& src = strArg(a.pos[1]);
        std::string fn = "<string>";
        if (a.pos.size() >= 3) fn = strArg(a.pos[2]);
        else if (a.has("filename")) fn = strArg(a.get("filename", 0));
        return doParse(vm2, r, src, fn);
    });

    return m;
}

} // namespace lax
