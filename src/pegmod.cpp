// pegmod.cpp - PEG / 解析器组合子（愿望清单 4.1）
// ---------------------------------------------------------------------------
// 给 x-lang 提供声明式的外部语法解析基础设施：
//   · 基础组合子：literal / token / regex / any / seq / choice / many / optional /
//                  not_ / and_ / eof / ref / map / capture / node / const / empty
//   · 错误原语：cut(commit) 锁定回滚边界、label 命名期望、recover 失败后继续收，
//               parse_report 一次吐出最远失败点 + 完整期望集合（每条带行列区间）
//   · 语法一等值：grammar / compose / extend / override / scoped，产出的节点共用
//                GenericNode 的 line/col/span/byte_* 位置模型
//   · 符号原语：scope / declare / resolve / symbol，parse 期名字绑定成 symbol id
//   · 缩进词法层：indent / dedent / line
//   · packrat memo + 左递归种子增长 + 增量重解析（state.update 复用前缀 memo）
//   · 错误恢复与增量重解析共用 SourceLedger 位置账本（行列/码点/字节同源）
// 位置口径与 1.1（re 码点偏移）/ 1.5（IR 位置表）/ 4.6（sourcemap）保持一致。
#include "vm.h"
#include "obj.h"
#include "ast.h"
#include "fast_regex.h"
#include <regex>
#include <algorithm>
#include <memory>
#include <atomic>

namespace lax {

namespace {

struct Rule;
using RulePtr = std::shared_ptr<Rule>;
struct Grammar;
using GrammarPtr = std::shared_ptr<Grammar>;
struct ParseCtx;
struct PegState;

static std::atomic<uint64_t> g_ruleIdCounter{1};

struct Rule {
    enum Kind {
        Lit, Token, Rx, Any, Seq, Choice, Many, Optional, Not, And, Eof,
        Ref, Node, Map, Cap, Const, Empty,
        Cut, Label, Recover, Named, GEntry, Scope, Declare, Resolve, Symbol,
        Indent, Dedent, Line
    } kind = Empty;

    uint64_t id = 0;
    std::string text;                 // literal / regex pattern / node type / token
    std::string rname;                // 显示名 / 捕获名 / 命名引用 / grammar 名
    std::vector<RulePtr> subs;
    std::vector<std::string> fields;  // Node 字段名（与 subs 平行，空字符串表示 Cap 合并）
    Value fn;                         // Ref 的构造器 / Map 的函数 / Const 的值
    int min = 0;
    int max = -1;
    int tabWidth = 8;
    bool required = false;
    RulePtr sync;                     // Recover 的同步规则
    std::shared_ptr<std::regex> rx;
    std::shared_ptr<FastRegex> fastRx;   // 可空：nullptr 时回退 std::regex
    RulePtr cached;                   // Ref 解析后缓存
    GrammarPtr grammar;               // GEntry 绑定的语法
    bool riskyRx = false;             // 正则含零宽断言/词边界：探测整个输入
};

struct Grammar {
    std::string name;
    std::string entry;
    std::vector<std::string> order;
    std::map<std::string, RulePtr> rules;
};

static RulePtr makeRule(Rule::Kind k) {
    auto r = std::make_shared<Rule>();
    r->kind = k;
    r->id = g_ruleIdCounter.fetch_add(1, std::memory_order_relaxed);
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
static bool isDict(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Dict;
}
static Value strVal(const std::string& s) { return Value(new StrObj(s)); }
static Value intVal(int64_t i) { return Value((int64_t)i); }
static Value boolVal(bool b) { return Value(b); }

static uint32_t ruleMarkerUid() {
    static const uint32_t u = LAX_UID("__peg_rule__");
    return u;
}
static uint32_t parseMethodUid() {
    static const uint32_t u = LAX_UID("parse");
    return u;
}
static uint32_t grammarMarkerUid() {
    static const uint32_t u = LAX_UID("__peg_grammar__");
    return u;
}
static uint32_t symbolMarkerUid() {
    static const uint32_t u = LAX_UID("__peg_symbol__");
    return u;
}

static ClassObj* ruleClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "Rule";
        c->isBuiltin = false;
        return c;
    }();
    return cls;
}
static ClassObj* grammarClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "Grammar";
        c->isBuiltin = false;
        return c;
    }();
    return cls;
}
static ClassObj* symbolClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "Symbol";
        c->isBuiltin = false;
        return c;
    }();
    return cls;
}
static ClassObj* stateClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "State";
        c->isBuiltin = false;
        return c;
    }();
    return cls;
}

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

static GrammarPtr getGrammar(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    auto* inst = v.as<InstanceObj>();
    Value* attr = inst->attr(grammarMarkerUid());
    if (!attr || !attr->isObj() || attr->u.obj->type != ObjType::Func) return nullptr;
    auto* f = attr->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<Grammar>(f->data);
}

static bool isSymbolValue(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return false;
    auto* inst = v.as<InstanceObj>();
    if (inst->cls != symbolClass()) return false;
    return inst->attr(symbolMarkerUid()) != nullptr;
}

static Value wrapRule(const RulePtr& r);
static Value wrapGrammar(const GrammarPtr& g);
static RulePtr ruleArg(const Value& v, const char* where);

// ---------------------------------------------------------------- 解析上下文
struct Expect {
    std::string text;
    size_t bytePos = 0;
    size_t spanChars = 1;   // 期望覆盖的码点数（用于行列区间）
};

struct MemoKey {
    uint64_t id;
    size_t pos;
    uint64_t ctx;   // 当前作用域 + 语法上下文（Named/声明解析依赖）
    bool operator==(const MemoKey& o) const {
        return id == o.id && pos == o.pos && ctx == o.ctx;
    }
};
struct MemoKeyHash {
    size_t operator()(const MemoKey& k) const {
        uint64_t h = k.id * 0x9E3779B97F4A7C15ull ^ ((uint64_t)k.pos << 1) ^
                     k.ctx * 0x100000001B3ull;
        h ^= h >> 29;
        h *= 0xBF58476D1CE4E5B9ull;
        return (size_t)(h ^ (h >> 32));
    }
};

struct MemoEntry {
    bool inProgress = false;
    bool done = false;
    bool hasSeed = false;      // 成功结果（种子）
    size_t startPos = 0;
    size_t seedEnd = 0;
    size_t maxProbe = 0;       // 求值期间读过的最远字节上界（增量复用安全判据）
    Value seedOut;
    bool lrHit = false;
};

struct ExpectInfo {
    std::string text;
    SourcePos start;
    SourcePos end;
};

struct DiagData {
    SourcePos start;
    SourcePos end;
    std::vector<ExpectInfo> expects;
    std::string expectedJoined;
    bool main = false;
};

struct ParseCtx {
    VM& vm;
    std::string filename;
    std::shared_ptr<std::string> srcPtr;
    const std::string& src;
    SourceLedger ledger;
    size_t pos = 0;
    size_t limit = 0;                 // 当前可读上界（line() 用）
    int depth = 0;
    size_t bestPos = 0;
    std::string bestExpected;
    std::vector<Expect> bestExpects;
    bool committed = false;
    int suppressFail = 0;
    std::unordered_map<MemoKey, MemoEntry, MemoKeyHash> memo;

    std::vector<GrammarPtr> gstack;

    struct ScopeFrame {
        int id = 0;
        std::string name;
        std::map<std::string, int> names;
    };
    struct SymInfo {
        int id = 0;
        std::string name;
        int scope = 0;
        std::string scopeName;
        SourcePos decl;
        std::vector<SourcePos> refs;
        bool resolved = true;
    };
    std::vector<ScopeFrame> scopes;
    std::vector<SymInfo> symbols;
    std::map<std::string, int> declByPos;
    int nextScopeId = 1;
    bool anySymOps = false;

    std::vector<int> indents;

    std::vector<DiagData> recovered;

    std::vector<MemoEntry*> probeStack;

    std::shared_ptr<std::vector<std::unique_ptr<ast::AST>>> arena;

    ParseCtx(VM& v, const std::string& s, const std::string& fn)
        : vm(v), filename(fn), srcPtr(std::make_shared<std::string>(s)), src(*srcPtr) {
        ledger.build(src);
        limit = src.size();
        indents.push_back(0);
        ScopeFrame g;
        g.id = 0;
        scopes.push_back(g);
    }

    // 记录求值期间读过的最远字节上界（exclusive），供 packrat 增量复用判断安全性
    void noteReadUntil(size_t excl) {
        for (auto* e : probeStack)
            if (excl > e->maxProbe) e->maxProbe = excl;
    }
    void noteReadChar(size_t bytePos) {
        if (bytePos < src.size()) {
            size_t nx = utf8Next(src, bytePos);
            if (nx <= bytePos) nx = bytePos + 1;
            noteReadUntil(nx);
        } else {
            noteReadUntil(src.size() + 1);
        }
    }

    void fail(size_t at, const std::string& expected, size_t spanChars = 1) {
        if (at > src.size()) at = src.size();
        if (at < src.size()) noteReadChar(at);
        else noteReadUntil(src.size() + 1);
        if (expected.empty() || suppressFail > 0) return;
        if (spanChars < 1) spanChars = 1;
        if (at > bestPos) {
            bestPos = at;
            bestExpected = expected;
            bestExpects.clear();
            Expect e;
            e.text = expected;
            e.bytePos = at;
            e.spanChars = spanChars;
            bestExpects.push_back(e);
        } else if (at == bestPos) {
            for (auto& e : bestExpects) {
                if (e.text == expected) {
                    if (spanChars > e.spanChars) e.spanChars = spanChars;
                    return;
                }
            }
            Expect e;
            e.text = expected;
            e.bytePos = at;
            e.spanChars = spanChars;
            bestExpects.push_back(e);
            bestExpected += " 或 " + expected;
        }
    }

    void clearFails(size_t resetTo) {
        bestPos = resetTo;
        bestExpected.clear();
        bestExpects.clear();
    }

    SourcePos posAtByte(size_t b) const {
        if (b > src.size()) b = src.size();
        return ledger.atByte(b);
    }

    DiagData buildDiag(size_t failByte, const std::vector<Expect>& exps) const {
        DiagData d;
        size_t at = failByte > src.size() ? src.size() : failByte;
        d.start = ledger.atByte(at);
        std::vector<Expect> use = exps;
        if (use.empty()) {
            Expect e;
            e.text = "有效输入";
            e.bytePos = at;
            e.spanChars = 1;
            use.push_back(e);
        }
        d.end = d.start;
        for (auto& e : use) {
            ExpectInfo ei;
            ei.text = e.text;
            size_t sb = e.bytePos > src.size() ? src.size() : e.bytePos;
            ei.start = ledger.atByte(sb);
            int64_t spanCh = (int64_t)(e.spanChars < 1 ? 1 : e.spanChars);
            ei.end = ledger.atChar(ei.start.offset + spanCh);
            if (ei.end.offset <= ei.start.offset)
                ei.end = ledger.atChar(ei.start.offset + 1);
            if (ei.end.offset > d.end.offset) d.end = ei.end;
            d.expects.push_back(ei);
        }
        if (d.end.offset <= d.start.offset) d.end = ledger.atChar(d.start.offset + 1);
        for (size_t i = 0; i < d.expects.size(); i++) {
            if (i) d.expectedJoined += " 或 ";
            d.expectedJoined += d.expects[i].text;
        }
        return d;
    }
};

// ---------------------------------------------------------------- Value → 字段
static ast::FieldValue symbolToField(const Value& v) {
    auto* inst = v.as<InstanceObj>();
    auto fd = std::make_shared<ast::FieldDict>();
    auto getInt = [&](const char* k) -> int64_t {
        Value* a = inst->attr(internUid(k));
        return (a && a->isInt()) ? a->u.i : -1;
    };
    auto getStr = [&](const char* k) -> std::string {
        Value* a = inst->attr(internUid(k));
        return (a && isStr(*a)) ? strArg(*a) : std::string();
    };
    auto getBool = [&](const char* k) -> bool {
        Value* a = inst->attr(internUid(k));
        return (a && a->isBool()) ? a->u.b : false;
    };
    fd->entries.emplace_back("id", ast::FieldValue(getInt("id")));
    fd->entries.emplace_back("name", ast::FieldValue(getStr("name")));
    fd->entries.emplace_back("scope", ast::FieldValue(getInt("scope")));
    fd->entries.emplace_back("scope_name", ast::FieldValue(getStr("scope_name")));
    fd->entries.emplace_back("resolved", ast::FieldValue(getBool("resolved")));
    fd->entries.emplace_back("line", ast::FieldValue(getInt("line")));
    fd->entries.emplace_back("col", ast::FieldValue(getInt("col")));
    fd->entries.emplace_back("end_line", ast::FieldValue(getInt("end_line")));
    fd->entries.emplace_back("end_col", ast::FieldValue(getInt("end_col")));
    fd->entries.emplace_back("offset", ast::FieldValue(getInt("offset")));
    fd->entries.emplace_back("end_offset", ast::FieldValue(getInt("end_offset")));
    auto refsFl = std::make_shared<ast::FieldList>();
    Value* rv = inst->attr(internUid("refs"));
    if (rv && rv->isObj() && rv->u.obj->type == ObjType::List) {
        for (auto& item : rv->as<ListObj>()->items) {
            if (!isDict(item)) continue;
            auto rd = item.as<DictObj>();
            auto rf = std::make_shared<ast::FieldDict>();
            for (auto& kv : rd->entries) {
                std::string key = isStr(kv.first) ? strArg(kv.first) : strValue(kv.first);
                if (kv.second.isInt()) rf->entries.emplace_back(key, ast::FieldValue(kv.second.u.i));
                else if (isStr(kv.second)) rf->entries.emplace_back(key, ast::FieldValue(strArg(kv.second)));
            }
            refsFl->items.emplace_back(std::move(rf));
        }
    }
    fd->entries.emplace_back("refs", refsFl);
    return fd;
}

static ast::FieldValue valueToField(const Value& v) {
    if (v.isNone()) return nullptr;
    if (v.isBool()) return v.u.b;
    if (v.isInt()) return v.u.i;
    if (v.isFloat()) return v.u.d;
    if (isStr(v)) return strArg(v);
    if (isSymbolValue(v)) return symbolToField(v);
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
        auto fl = std::make_shared<ast::FieldList>();
        for (auto& it : items) fl->items.push_back(valueToField(it));
        return fl;
    }
    if (isDict(v)) {
        auto fd = std::make_shared<ast::FieldDict>();
        for (auto& [k, val] : v.as<DictObj>()->entries) {
            std::string key = isStr(k) ? strArg(k) : strValue(k);
            fd->entries.emplace_back(key, valueToField(val));
        }
        return fd;
    }
    return strValue(v);
}

// ---------------------------------------------------------------- 组合子执行
static bool evalRule(ParseCtx& c, const RulePtr& r, Value& out);

static bool isIdentByte(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c >= 0x80;
}

static Value makeGenericNode(ParseCtx& c, const std::string& tag, size_t startByte, size_t endByte) {
    auto* gn = new ast::GenericNode();
    gn->tag = tag;
    gn->filename = c.filename;
    gn->source = c.srcPtr;
    SourcePos p0 = c.posAtByte(startByte);
    SourcePos p1 = c.posAtByte(endByte);
    gn->line = p0.line;
    gn->col = p0.col;
    gn->endLine = p1.line;
    gn->endCol = p1.col;
    gn->startOffset = p0.offset;
    gn->endOffset = p1.offset;
    gn->byteStart = p0.byteOffset;
    gn->byteEnd = p1.byteOffset;
    if (!c.arena) c.arena = std::make_shared<std::vector<std::unique_ptr<ast::AST>>>();
    c.arena->emplace_back(gn);
    auto* o = new AstNodeObj();
    o->node = gn;
    o->typeName = gn->tag;
    o->arena = c.arena;
    return Value(o);
}

static void fillDiagFields(ast::GenericNode* gn, const DiagData& d) {
    gn->addField("message", d.expectedJoined);
    std::vector<std::string> names;
    for (auto& e : d.expects) names.push_back(e.text);
    gn->addField("expected", names);
    auto fd = std::make_shared<ast::FieldDict>();
    fd->entries.emplace_back("line", ast::FieldValue((int64_t)d.start.line));
    fd->entries.emplace_back("col", ast::FieldValue((int64_t)d.start.col));
    fd->entries.emplace_back("end_line", ast::FieldValue((int64_t)d.end.line));
    fd->entries.emplace_back("end_col", ast::FieldValue((int64_t)d.end.col));
    fd->entries.emplace_back("offset", ast::FieldValue((int64_t)d.start.offset));
    fd->entries.emplace_back("end_offset", ast::FieldValue((int64_t)d.end.offset));
    fd->entries.emplace_back("byte_start", ast::FieldValue((int64_t)d.start.byteOffset));
    fd->entries.emplace_back("byte_end", ast::FieldValue((int64_t)d.end.byteOffset));
    gn->addField("diagnostic", fd);
}

static bool measureLineIndent(ParseCtx& c, int tabWidth, int& widthOut) {
    const std::string& s = c.src;
    size_t k = c.pos;
    while (k > 0 && s[k - 1] != '\n') k--;
    size_t ls = k;
    for (size_t i = ls; i < c.pos; i++) {
        if (s[i] != ' ' && s[i] != '\t') return false;
    }
    int w = 0;
    int tw = tabWidth > 0 ? tabWidth : 8;
    auto addByte = [&](char ch) {
        if (ch == '\t') w = (w / tw + 1) * tw;
        else w++;
    };
    for (size_t i = ls; i < c.pos; i++) addByte(s[i]);
    c.noteReadUntil(c.pos);
    size_t j = c.pos;
    while (j < s.size() && (s[j] == ' ' || s[j] == '\t')) {
        addByte(s[j]);
        j++;
    }
    c.noteReadUntil(j);
    if (j < s.size()) c.noteReadChar(j);
    else c.noteReadUntil(s.size() + 1);
    widthOut = w;
    return true;
}

static Value makeSymbolInstance(const std::string& name, int64_t id, int64_t scope,
                                const std::string& scopeName, bool resolved,
                                const SourcePos& at, const std::vector<SourcePos>& refs) {
    auto* inst = new InstanceObj();
    inst->setClass(symbolClass());
    auto* marker = new FuncObj();
    marker->name = "__peg_symbol__";
    marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
    marker->data = std::make_shared<int>(0);
    inst->setAttr(symbolMarkerUid(), Value(marker));
    inst->setAttr(internUid("id"), intVal(id));
    inst->setAttr(internUid("name"), strVal(name));
    inst->setAttr(internUid("scope"), intVal(scope));
    inst->setAttr(internUid("scope_name"), strVal(scopeName));
    inst->setAttr(internUid("resolved"), boolVal(resolved));
    inst->setAttr(internUid("line"), intVal(at.line));
    inst->setAttr(internUid("col"), intVal(at.col));
    inst->setAttr(internUid("end_line"), intVal(at.line));
    inst->setAttr(internUid("end_col"), intVal(at.col));
    inst->setAttr(internUid("offset"), intVal(at.offset));
    inst->setAttr(internUid("end_offset"), intVal(at.offset));
    auto* lst = new ListObj();
    for (auto& rp : refs) {
        auto* rd = new DictObj();
        rd->setStr("line", intVal(rp.line));
        rd->setStr("col", intVal(rp.col));
        rd->setStr("offset", intVal(rp.offset));
        rd->setStr("byte_offset", intVal(rp.byteOffset));
        lst->items.push_back(Value(rd));
    }
    inst->setAttr(internUid("refs"), Value(lst));
    return Value(inst);
}

static bool evalRuleInner(ParseCtx& c, const RulePtr& r, Value& out) {
    const std::string& s = c.src;
    switch (r->kind) {
        case Rule::Lit: {
            if (c.pos + r->text.size() <= c.limit &&
                s.compare(c.pos, r->text.size(), r->text) == 0) {
                c.pos += r->text.size();
                c.noteReadUntil(c.pos);
                out = strVal(r->text);
                return true;
            }
            if (c.pos + r->text.size() > s.size()) c.noteReadUntil(s.size() + 1);
            else c.noteReadUntil(c.pos + r->text.size());
            c.fail(c.pos, "'" + r->text + "'", (size_t)utf8CharCount(r->text));
            return false;
        }
        case Rule::Token: {
            if (c.pos + r->text.size() <= c.limit &&
                s.compare(c.pos, r->text.size(), r->text) == 0) {
                size_t endp = c.pos + r->text.size();
                bool ok = true;
                if (!r->text.empty()) {
                    unsigned char last = (unsigned char)r->text.back();
                    bool identTail = isIdentByte(last);
                    if (identTail && endp < c.limit) {
                        c.noteReadChar(endp);
                        if (isIdentByte((unsigned char)s[endp])) ok = false;
                    }
                }
                if (ok) {
                    c.pos = endp;
                    c.noteReadUntil(endp);
                    out = strVal(r->text);
                    return true;
                }
            }
            if (c.pos + r->text.size() > s.size()) c.noteReadUntil(s.size() + 1);
            else c.noteReadUntil(c.pos + r->text.size());
            c.fail(c.pos, "'" + r->text + "'", (size_t)utf8CharCount(r->text));
            return false;
        }
        case Rule::Rx: {
            auto noteRxResult = [&](size_t np) {
                c.noteReadUntil(np);
                if (r->riskyRx) c.noteReadUntil(s.size() + 1);
                else if (np >= s.size()) c.noteReadUntil(s.size() + 1);
                else c.noteReadChar(np);
            };
            if (r->fastRx) {
                int64_t ep = r->fastRx->match(s.data(), c.limit, c.pos);
                if (ep >= 0) {
                    size_t np = (size_t)ep;
                    while (np < c.limit && ((unsigned char)s[np] & 0xC0) == 0x80) np++;
                    noteRxResult(np);
                    out = strVal(s.substr(c.pos, np - c.pos));
                    c.pos = np;
                    return true;
                }
                if (r->riskyRx) c.noteReadUntil(s.size() + 1);
                c.fail(c.pos, "/" + r->text + "/");
                return false;
            }
            const std::regex& re = *r->rx;
            std::match_results<std::string::const_iterator> m;
            auto begin = s.begin() + (std::ptrdiff_t)c.pos;
            auto endIt = s.begin() + (std::ptrdiff_t)c.limit;
            if (std::regex_search(begin, endIt, m, re,
                                  std::regex_constants::match_continuous)) {
                size_t len = (size_t)m.length(0);
                size_t np = c.pos + len;
                while (np < c.limit && ((unsigned char)s[np] & 0xC0) == 0x80) np++;
                noteRxResult(np);
                out = strVal(s.substr(c.pos, np - c.pos));
                c.pos = np;
                return true;
            }
            if (r->riskyRx) c.noteReadUntil(s.size() + 1);
            c.fail(c.pos, "/" + r->text + "/");
            return false;
        }
        case Rule::Any: {
            if (c.pos >= c.limit) { c.fail(c.pos, "任意字符"); return false; }
            size_t np = utf8Next(s, c.pos);
            if (np > c.limit) np = c.limit;
            c.noteReadUntil(np);
            out = strVal(s.substr(c.pos, np - c.pos));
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
                if (c.committed) { c.pos = start; return false; }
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
                if (!evalRule(c, r->subs[0], v)) {
                    c.pos = before;
                    if (c.committed) {
                        delete lst;
                        c.pos = start;
                        return false;
                    }
                    break;
                }
                if (c.pos == before) break;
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
            if (c.committed) return false;
            out = Value();
            return true;
        }
        case Rule::Not: {
            size_t start = c.pos;
            bool savedCommit = c.committed;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            c.committed = savedCommit;
            c.pos = start;
            if (ok) { c.fail(start, "非预期输入"); return false; }
            out = Value();
            return true;
        }
        case Rule::And: {
            size_t start = c.pos;
            bool savedCommit = c.committed;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            c.committed = savedCommit;
            c.pos = start;
            if (!ok) { c.fail(start, "前瞻失败"); return false; }
            out = v;
            return true;
        }
        case Rule::Eof: {
            if (c.pos >= c.limit) { c.noteReadUntil(s.size() + 1); out = Value(); return true; }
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
            bool failed = false;
            for (size_t i = 0; i < r->subs.size(); i++) {
                const RulePtr& sub = r->subs[i];
                if (sub->kind == Rule::Cap) {
                    Value v;
                    if (!evalRule(c, sub->subs[0], v)) { failed = true; break; }
                    gn->addField(sub->rname, valueToField(v));
                    continue;
                }
                Value v;
                if (!evalRule(c, sub, v)) { failed = true; break; }
                if (i < r->fields.size() && !r->fields[i].empty()) {
                    gn->addField(r->fields[i], valueToField(v));
                }
            }
            if (failed) {
                c.pos = start;
                delete gn;
                return false;
            }
            gn->source = c.srcPtr;
            size_t end = c.pos;
            SourcePos p0 = c.posAtByte(start);
            SourcePos p1 = c.posAtByte(end);
            gn->line = p0.line;
            gn->col = p0.col;
            gn->endLine = p1.line;
            gn->endCol = p1.col;
            gn->startOffset = p0.offset;
            gn->endOffset = p1.offset;
            gn->byteStart = p0.byteOffset;
            gn->byteEnd = p1.byteOffset;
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
            if (!evalRule(c, r->subs[0], v)) {
                c.pos = start;
                return false;
            }
            auto* d = new DictObj();
            d->set(strVal(r->rname), v);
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
        case Rule::Cut: {
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            if (!ok) {
                c.committed = true;
                return false;
            }
            out = v;
            return true;
        }
        case Rule::Label: {
            size_t start = c.pos;
            size_t svPos = c.bestPos;
            std::string svStr = c.bestExpected;
            auto svExp = c.bestExpects;
            c.bestPos = start;
            c.bestExpected.clear();
            c.bestExpects.clear();
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            size_t innerPos = c.bestPos;
            c.bestPos = svPos;
            c.bestExpected = svStr;
            c.bestExpects = svExp;
            if (ok) { out = v; return true; }
            if (innerPos < start) innerPos = start;
            c.fail(innerPos, r->rname, 1);
            return false;
        }
        case Rule::Recover: {
            size_t start = c.pos;
            Value v;
            if (evalRule(c, r->subs[0], v)) { out = v; return true; }
            c.committed = false;
            size_t failAt = c.bestPos < start ? start : c.bestPos;
            size_t scanFrom = failAt > start ? failAt : start;
            if (scanFrom > s.size()) scanFrom = s.size();
            size_t target = s.size();
            if (r->sync) {
                size_t p = scanFrom;
                bool found = false;
                while (p <= s.size()) {
                    c.pos = p;
                    c.suppressFail++;
                    Value sv;
                    bool ok = evalRule(c, r->sync, sv);
                    c.suppressFail--;
                    if (ok) { target = p; found = true; break; }
                    if (p == s.size()) break;
                    p = utf8Next(s, p);
                }
                if (!found) target = s.size();
            } else {
                size_t nl = s.find('\n', scanFrom);
                target = (nl == std::string::npos) ? s.size() : nl + 1;
            }
            if (target < start) target = start;
            if (target <= start && start < s.size()) target = utf8Next(s, start);
            if (target <= start && start >= s.size()) {
                // 输入已到末尾且无任何可恢复区间：视为普通失败（不记录幽灵错误）
                c.pos = start;
                return false;
            }
            DiagData d = c.buildDiag(failAt, c.bestExpects);
            c.recovered.push_back(d);
            c.pos = target;
            c.clearFails(target);
            out = makeGenericNode(c, "Error", start, target);
            if (out.isObj() && out.u.obj->type == ObjType::AstNode) {
                auto* gn = static_cast<ast::GenericNode*>(out.as<AstNodeObj>()->node);
                if (gn) fillDiagFields(gn, d);
            }
            return true;
        }
        case Rule::Named: {
            RulePtr target;
            for (auto it = c.gstack.rbegin(); it != c.gstack.rend(); ++it) {
                auto f = (*it)->rules.find(r->rname);
                if (f != (*it)->rules.end()) { target = f->second; break; }
            }
            if (!target)
                throw RuntimeError(strfmt("NameError: 当前语法中没有规则 '", r->rname, "'"));
            return evalRule(c, target, out);
        }
        case Rule::GEntry: {
            if (!r->grammar)
                throw RuntimeError("TypeError: 无效的 grammar 引用");
            std::string rn = r->rname.empty() ? r->grammar->entry : r->rname;
            auto it = r->grammar->rules.find(rn);
            if (it == r->grammar->rules.end()) {
                if (rn.empty())
                    throw RuntimeError(strfmt("ValueError: 语法 '", r->grammar->name,
                                              "' 没有入口规则"));
                throw RuntimeError(strfmt("NameError: 语法 '", r->grammar->name,
                                          "' 中没有规则 '", rn, "'"));
            }
            struct Guard {
                ParseCtx& c;
                Guard(ParseCtx& x, const GrammarPtr& g) : c(x) { c.gstack.push_back(g); }
                ~Guard() { c.gstack.pop_back(); }
            } guard(c, r->grammar);
            return evalRule(c, it->second, out);
        }
        case Rule::Scope: {
            c.anySymOps = true;
            ParseCtx::ScopeFrame sf;
            sf.id = c.nextScopeId++;
            sf.name = r->rname;
            c.scopes.push_back(sf);
            size_t start = c.pos;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            c.scopes.pop_back();
            if (!ok) { c.pos = start; return false; }
            out = v;
            return true;
        }
        case Rule::Declare: {
            c.anySymOps = true;
            SourcePos here = c.posAtByte(c.pos);
            Value nv;
            if (!evalRule(c, r->subs[0], nv)) return false;
            if (!isStr(nv))
                throw RuntimeError(strfmt("TypeError: 符号名规则必须产出字符串（第 ",
                                          here.line, " 行 第 ", here.col, " 列）"));
            std::string name = strArg(nv);
            int scopeId = c.scopes.back().id;
            std::string key = strfmt(scopeId, ":", name, ":", c.pos);
            auto dup = c.declByPos.find(key);
            int symId = -1;
            if (dup != c.declByPos.end()) {
                symId = dup->second;
            } else {
                symId = (int)c.symbols.size();
                ParseCtx::SymInfo info;
                info.id = symId;
                info.name = name;
                info.scope = scopeId;
                info.scopeName = c.scopes.back().name;
                info.decl = here;
                info.resolved = true;
                c.symbols.push_back(info);
                c.scopes.back().names[name] = symId;
                c.declByPos[key] = symId;
            }
            const ParseCtx::SymInfo& info = c.symbols[(size_t)symId];
            std::vector<SourcePos> refs = info.refs;
            out = makeSymbolInstance(info.name, info.id, info.scope, info.scopeName,
                                     true, here, refs);
            return true;
        }
        case Rule::Resolve: {
            c.anySymOps = true;
            SourcePos here = c.posAtByte(c.pos);
            Value nv;
            size_t before = c.pos;
            if (!evalRule(c, r->subs[0], nv)) return false;
            if (!isStr(nv)) {
                c.pos = before;
                throw RuntimeError(strfmt("TypeError: 符号名规则必须产出字符串（第 ",
                                          here.line, " 行 第 ", here.col, " 列）"));
            }
            std::string name = strArg(nv);
            int found = -1;
            for (auto it = c.scopes.rbegin(); it != c.scopes.rend(); ++it) {
                auto f = it->names.find(name);
                if (f != it->names.end()) { found = f->second; break; }
            }
            if (found < 0) {
                if (r->required) {
                    c.fail(c.pos, "声明的名字 '" + name + "'", name.size());
                    return false;
                }
                std::vector<SourcePos> refs{here};
                out = makeSymbolInstance(name, -1, -1, "", false, here, refs);
                return true;
            }
            ParseCtx::SymInfo& info = c.symbols[(size_t)found];
            info.refs.push_back(here);
            out = makeSymbolInstance(info.name, info.id, info.scope, info.scopeName,
                                     true, here, info.refs);
            return true;
        }
        case Rule::Symbol: {
            c.anySymOps = true;
            SourcePos here = c.posAtByte(c.pos);
            int64_t id = r->min;
            out = makeSymbolInstance(r->rname, id, -1, "", id >= 0, here, {});
            return true;
        }
        case Rule::Indent: {
            int w = 0;
            if (!measureLineIndent(c, r->tabWidth, w)) {
                c.fail(c.pos, "行首缩进");
                return false;
            }
            int top = c.indents.back();
            if (w <= top) {
                c.fail(c.pos, "缩进块");
                return false;
            }
            c.indents.push_back(w);
            if (r->subs.empty()) {
                out = intVal(w);
                return true;
            }
            size_t start = c.pos;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            if (!ok) {
                c.indents.pop_back();
                c.pos = start;
                return false;
            }
            out = v;
            return true;
        }
        case Rule::Dedent: {
            int w = 0;
            if (!measureLineIndent(c, r->tabWidth, w)) {
                c.fail(c.pos, "行首缩进");
                return false;
            }
            if (c.indents.size() <= 1) {
                c.fail(c.pos, "缩进块内");
                return false;
            }
            if (w >= c.indents.back()) {
                c.fail(c.pos, "缩进减少");
                return false;
            }
            bool found = false;
            for (int x : c.indents)
                if (x == w) { found = true; break; }
            if (!found) {
                c.fail(c.pos, "对齐的缩进层级");
                return false;
            }
            std::vector<int> saved = c.indents;
            int popped = 0;
            while (c.indents.size() > 1 && c.indents.back() > w) {
                c.indents.pop_back();
                popped++;
            }
            if (r->subs.empty()) {
                out = intVal(popped);
                return true;
            }
            size_t start = c.pos;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            if (!ok) {
                c.indents = saved;
                c.pos = start;
                return false;
            }
            out = v;
            return true;
        }
        case Rule::Line: {
            size_t start = c.pos;
            size_t lineEnd = c.pos;
            while (lineEnd < s.size() && s[lineEnd] != '\n') lineEnd++;
            if (lineEnd > c.limit) lineEnd = c.limit;
            c.noteReadUntil(lineEnd);
            if (lineEnd < s.size()) c.noteReadChar(lineEnd);
            else c.noteReadUntil(s.size() + 1);
            if (r->subs.empty()) {
                out = strVal(s.substr(start, lineEnd - start));
                c.pos = lineEnd;
                return true;
            }
            size_t savedLimit = c.limit;
            c.limit = lineEnd;
            Value v;
            bool ok = evalRule(c, r->subs[0], v);
            c.limit = savedLimit;
            if (!ok) { c.pos = start; return false; }
            out = v;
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

static uint64_t memoCtxOf(ParseCtx& c) {
    uint64_t x = (uint64_t)c.scopes.back().id;
    if (!c.gstack.empty())
        x = x * 0x9E3779B97F4A7C15ull ^ (uint64_t)(uintptr_t)c.gstack.back().get();
    return x;
}

// packrat memo + 左递归种子增长
static bool evalRule(ParseCtx& c, const RulePtr& r, Value& out) {
    if (!r) return false;
    if (c.depth >= 4000)
        throw RuntimeError("RecursionError: 解析递归过深（可能存在左递归）");
    ParseDepthGuard dg(c.depth);
    MemoKey key{r->id, c.pos, memoCtxOf(c)};
    auto it = c.memo.find(key);
    if (it != c.memo.end()) {
        MemoEntry& m = it->second;
        if (m.done) {
            c.noteReadUntil(m.maxProbe);
            if (m.hasSeed) {
                c.pos = m.seedEnd;
                out = m.seedOut;
                return true;
            }
            return false;
        }
        if (m.inProgress) {
            m.lrHit = true;
            c.noteReadUntil(m.maxProbe);
            if (m.hasSeed) {
                c.pos = m.seedEnd;
                out = m.seedOut;
                return true;
            }
            return false;
        }
    }
    size_t startPos = c.pos;
    {
        MemoEntry fresh;
        fresh.inProgress = true;
        fresh.startPos = startPos;
        fresh.maxProbe = startPos;
        c.memo[key] = fresh;
    }
    MemoEntry* me = &c.memo[key];
    c.probeStack.push_back(me);
    bool seedOk = false;
    size_t seedEnd = startPos;
    Value seedOut;
    bool lrEver = false;
    int guard = 0;
    while (true) {
        auto sit = c.memo.find(key);
        if (sit == c.memo.end()) {
            MemoEntry fresh;
            fresh.inProgress = true;
            fresh.startPos = startPos;
            c.memo[key] = fresh;
            sit = c.memo.find(key);
        }
        sit->second.lrHit = false;
        c.pos = startPos;
        Value v;
        bool ok = false;
        {
            ParseDepthGuard dg2(c.depth);
            ok = evalRuleInner(c, r, v);
        }
        auto sit2 = c.memo.find(key);
        bool lrNow = sit2 != c.memo.end() && sit2->second.lrHit;
        if (lrNow) lrEver = true;
        bool grew = false;
        if (ok && (!seedOk || c.pos > seedEnd)) {
            seedOk = true;
            seedEnd = c.pos;
            seedOut = v;
            grew = true;
            auto s3 = c.memo.find(key);
            if (s3 != c.memo.end()) {
                s3->second.hasSeed = true;
                s3->second.seedEnd = seedEnd;
                s3->second.seedOut = seedOut;
            }
        }
        if (!lrNow || !grew) break;
        std::vector<MemoKey> toErase;
        for (auto& kv : c.memo)
            if (kv.second.done) toErase.push_back(kv.first);
        for (auto& k : toErase) c.memo.erase(k);
        if (++guard > 10000) break;
    }
    (void)lrEver;
    {
        MemoEntry& m = *me;
        m.inProgress = false;
        m.done = true;
        m.hasSeed = seedOk;
        m.seedEnd = seedOk ? seedEnd : startPos;
        m.seedOut = seedOut;
        m.lrHit = false;
        c.noteReadUntil(m.maxProbe);
    }
    c.probeStack.pop_back();
    if (seedOk) {
        c.pos = seedEnd;
        out = seedOut;
        return true;
    }
    c.pos = startPos;
    return false;
}

// ---------------------------------------------------------------- 诊断字典
static Value diagToDict(const std::string& filename, const DiagData& d) {
    auto* o = new DictObj();
    o->setStr("filename", strVal(filename));
    o->setStr("line", intVal(d.start.line));
    o->setStr("col", intVal(d.start.col));
    o->setStr("end_line", intVal(d.end.line));
    o->setStr("end_col", intVal(d.end.col));
    o->setStr("offset", intVal(d.start.offset));
    o->setStr("end_offset", intVal(d.end.offset));
    o->setStr("byte_start", intVal(d.start.byteOffset));
    o->setStr("byte_end", intVal(d.end.byteOffset));
    auto* exp = new ListObj();
    auto* names = new ListObj();
    for (auto& ei : d.expects) {
        auto* e = new DictObj();
        e->setStr("text", strVal(ei.text));
        e->setStr("line", intVal(ei.start.line));
        e->setStr("col", intVal(ei.start.col));
        e->setStr("end_line", intVal(ei.end.line));
        e->setStr("end_col", intVal(ei.end.col));
        e->setStr("offset", intVal(ei.start.offset));
        e->setStr("end_offset", intVal(ei.end.offset));
        e->setStr("byte_start", intVal(ei.start.byteOffset));
        e->setStr("byte_end", intVal(ei.end.byteOffset));
        exp->items.push_back(Value(e));
        names->items.push_back(strVal(ei.text));
    }
    o->setStr("expected", Value(exp));
    o->setStr("expected_names", Value(names));
    std::string expStr = d.expectedJoined.empty() ? "有效输入" : d.expectedJoined;
    std::string msg = strfmt("SyntaxError: ", filename, ":", d.start.line, ":",
                             d.start.col, ": 期望 ", expStr, "（行 ", d.start.line,
                             " 列 ", d.start.col, "，偏移 ", d.start.offset, "..",
                             d.end.offset, "）");
    o->setStr("message", strVal(msg));
    return Value(o);
}

static Value diagList(const std::string& filename, const std::vector<DiagData>& ds) {
    auto* l = new ListObj();
    for (auto& d : ds) l->items.push_back(diagToDict(filename, d));
    return Value(l);
}

// ---------------------------------------------------------------- 解析入口
struct RunResult {
    bool ok = false;
    Value value;
    std::vector<DiagData> diags;
    std::shared_ptr<ParseCtx> ctx;
    size_t reused = 0;
    size_t reusedUntil = 0;
    std::string message;
};

static RunResult runParse(VM& vm, const RulePtr& root, const std::string& srcText,
                          const std::string& filename, std::shared_ptr<ParseCtx> prev = nullptr) {
    RunResult rr;
    auto ctx = std::make_shared<ParseCtx>(vm, srcText, filename);
    if (prev) {
        // 增量：复用公共前缀内完全结束的成功 memo（旧解析带符号副作用时退化为全量）
        bool canReuse = !prev->anySymOps;
        if (canReuse) {
            size_t n = std::min(prev->src.size(), srcText.size());
            size_t p = 0;
            while (p < n && prev->src[p] == srcText[p]) p++;
            size_t reused = 0;
            for (auto& kv : prev->memo) {
                const MemoEntry& e = kv.second;
                if (!e.done || !e.hasSeed) continue;
                bool inside = (e.maxProbe <= p) && (e.seedEnd <= p) &&
                              (e.startPos <= p);
                if (!inside) continue;
                MemoEntry cp = kv.second;
                ctx->memo[kv.first] = cp;
                reused++;
            }
            rr.reused = reused;
            rr.reusedUntil = (size_t)ctx->posAtByte(p).offset;
        }
    }
    rr.ctx = ctx;
    Value out;
    bool ok = evalRule(*ctx, root, out);
    if (ok) {
        rr.ok = true;
        rr.value = out;
        rr.diags = ctx->recovered;
        return rr;
    }
    size_t failAt = ctx->bestPos;
    DiagData d = ctx->buildDiag(failAt, ctx->bestExpects);
    d.main = true;
    rr.ok = false;
    rr.value = Value();
    rr.diags = ctx->recovered;
    rr.diags.push_back(d);
    rr.message = strfmt("SyntaxError: ", filename, ":", d.start.line, ":",
                        d.start.col, ": 期望 ", d.expectedJoined, "（行 ",
                        d.start.line, " 列 ", d.start.col, "，偏移 ", d.start.offset,
                        "..", d.end.offset, "）");
    return rr;
}

static Value doParse(VM& vm, const RulePtr& root, const std::string& src,
                     const std::string& filename) {
    RunResult rr = runParse(vm, root, src, filename);
    if (rr.ok) return rr.value;
    throw RuntimeError(rr.message);
}

// ---------------------------------------------------------------- 包装
static Value wrapRule(const RulePtr& r) {
    auto* inst = new InstanceObj();
    inst->setClass(ruleClass());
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

static Value wrapGrammar(const GrammarPtr& g) {
    auto* inst = new InstanceObj();
    inst->setClass(grammarClass());
    auto* marker = new FuncObj();
    marker->name = "__peg_grammar__";
    marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
    marker->data = g;
    inst->setAttr(grammarMarkerUid(), Value(marker));
    inst->setAttr(internUid("name"), strVal(g->name));
    inst->setAttr(internUid("entry"), strVal(g->entry));
    auto* pfn = new FuncObj();
    pfn->name = "parse";
    pfn->native = [g](VM& vm, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: parse() 需要源码文本");
        const std::string& src = strArg(a.pos[0]);
        std::string fn = "<string>";
        if (a.pos.size() >= 2) fn = strArg(a.pos[1]);
        else if (a.has("filename")) fn = strArg(a.get("filename", 0));
        RulePtr gr = makeRule(Rule::GEntry);
        gr->grammar = g;
        gr->rname = g->entry;
        return doParse(vm, gr, src, fn);
    };
    inst->setAttr(parseMethodUid(), Value(pfn));
    auto* rfn = new FuncObj();
    rfn->name = "rule";
    rfn->native = [g](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: grammar.rule(name) 需要规则名字符串");
        std::string rn = strArg(a.pos[0]);
        if (!g->rules.count(rn))
            throw RuntimeError(strfmt("NameError: 语法 '", g->name, "' 中没有规则 '", rn, "'"));
        RulePtr gr = makeRule(Rule::GEntry);
        gr->grammar = g;
        gr->rname = rn;
        return wrapRule(gr);
    };
    inst->setAttr(internUid("rule"), Value(rfn));
    auto* nfn = new FuncObj();
    nfn->name = "names";
    nfn->native = [g](VM&, CallArgs&) -> Value {
        auto* l = new ListObj();
        for (auto& n : g->order) l->items.push_back(strVal(n));
        return Value(l);
    };
    inst->setAttr(internUid("names"), Value(nfn));
    return Value(inst);
}

static RulePtr ruleArg(const Value& v, const char* where) {
    RulePtr r = getRule(v);
    if (r) return r;
    GrammarPtr g = getGrammar(v);
    if (g) {
        RulePtr gr = makeRule(Rule::GEntry);
        gr->grammar = g;
        gr->rname = g->entry;
        return gr;
    }
    throw RuntimeError(strfmt("TypeError: ", where, " 需要解析规则（由 peg 组合子构造）"));
}

static GrammarPtr grammarArg(const Value& v, const char* where, bool* fromGrammar = nullptr) {
    if (GrammarPtr g = getGrammar(v)) {
        if (fromGrammar) *fromGrammar = true;
        return g;
    }
    if (isDict(v)) {
        if (fromGrammar) *fromGrammar = false;
        auto g = std::make_shared<Grammar>();
        for (auto& [k, val] : v.as<DictObj>()->entries) {
            if (!isStr(k))
                throw RuntimeError(strfmt("TypeError: ", where, " 的规则名须为字符串"));
            std::string rn = strArg(k);
            RulePtr r = getRule(val);
            if (!r) {
                if (GrammarPtr sub = getGrammar(val)) {
                    for (auto& sn : sub->order) {
                        auto it = sub->rules.find(sn);
                        if (it == sub->rules.end()) continue;
                        if (!g->rules.count(sn)) g->order.push_back(sn);
                        g->rules[sn] = it->second;
                    }
                    continue;
                }
                throw RuntimeError(strfmt("TypeError: ", where, " 规则 '", rn,
                                          "' 须为解析规则"));
            }
            if (!g->rules.count(rn)) g->order.push_back(rn);
            g->rules[rn] = r;
        }
        g->entry = g->rules.count("start") ? "start"
                   : (g->order.empty() ? "" : g->order[0]);
        g->name = "";
        return g;
    }
    throw RuntimeError(strfmt("TypeError: ", where, " 需要语法或规则字典"));
}

static GrammarPtr cloneGrammarRules(const GrammarPtr& src, const std::string& prefix) {
    std::map<const Rule*, RulePtr> memo;
    std::function<RulePtr(const RulePtr&)> clone = [&](const RulePtr& r) -> RulePtr {
        if (!r) return nullptr;
        auto it = memo.find(r.get());
        if (it != memo.end()) return it->second;
        auto nr = makeRule(r->kind);
        nr->text = r->text;
        nr->rname = r->rname;
        nr->fields = r->fields;
        nr->fn = r->fn;
        nr->min = r->min;
        nr->max = r->max;
        nr->tabWidth = r->tabWidth;
        nr->required = r->required;
        nr->rx = r->rx;
        nr->fastRx = r->fastRx;
        nr->grammar = r->grammar;
        if (r->kind == Rule::Named && src->rules.count(r->rname))
            nr->rname = prefix + "." + r->rname;
        memo[r.get()] = nr;
        if (r->kind == Rule::Ref && r->cached) nr->cached = clone(r->cached);
        if (r->sync) nr->sync = clone(r->sync);
        for (auto& s : r->subs) nr->subs.push_back(clone(s));
        return nr;
    };
    auto ng = std::make_shared<Grammar>();
    ng->name = src->name;
    ng->entry = src->entry;
    for (auto& rn : src->order) {
        auto it = src->rules.find(rn);
        if (it == src->rules.end()) continue;
        std::string nn = prefix + "." + rn;
        ng->order.push_back(nn);
        ng->rules[nn] = clone(it->second);
    }
    return ng;
}

static void mergeRulesInto(Grammar& dst, const GrammarPtr& src) {
    for (auto& rn : src->order) {
        auto it = src->rules.find(rn);
        if (it == src->rules.end()) continue;
        if (!dst.rules.count(rn)) dst.order.push_back(rn);
        dst.rules[rn] = it->second;
    }
}

// ---------------------------------------------------------------- 状态对象
struct PegState {
    RulePtr root;
    std::string filename;
    std::shared_ptr<ParseCtx> ctx;
    Value value;
    std::vector<DiagData> diags;
    bool ok = false;
    size_t reused = 0;
    size_t reusedUntil = 0;
    std::string source;
};

static std::shared_ptr<PegState> getState(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    auto* inst = v.as<InstanceObj>();
    if (inst->cls != stateClass() || !inst->nativeData) return nullptr;
    return std::static_pointer_cast<PegState>(inst->nativeData);
}

static Value wrapState(VM& vm, const std::shared_ptr<PegState>& st);

static std::shared_ptr<PegState> buildState(VM& vm, const RulePtr& root, const std::string& src,
                                            const std::string& filename,
                                            const std::shared_ptr<PegState>& prev) {
    if (prev && prev->source == src) return prev;
    auto st = std::make_shared<PegState>();
    st->root = root;
    st->filename = filename;
    st->source = src;
    RunResult rr = runParse(vm, root, src, filename, prev ? prev->ctx : nullptr);
    st->ctx = rr.ctx;
    st->value = rr.value;
    st->diags = rr.diags;
    st->ok = rr.ok;
    st->reused = rr.reused;
    st->reusedUntil = rr.reusedUntil;
    return st;
}

static Value wrapState(VM& vm, const std::shared_ptr<PegState>& st) {
    auto* inst = new InstanceObj();
    inst->setClass(stateClass());
    inst->nativeData = st;
    inst->setAttr(internUid("ok"), boolVal(st->ok));
    inst->setAttr(internUid("value"), st->value);
    inst->setAttr(internUid("node"), st->value);
    inst->setAttr(internUid("errors"), diagList(st->filename, st->diags));
    inst->setAttr(internUid("source"), strVal(st->source));
    inst->setAttr(internUid("filename"), strVal(st->filename));
    inst->setAttr(internUid("reused"), intVal((int64_t)st->reused));
    inst->setAttr(internUid("reused_until"), intVal((int64_t)st->reusedUntil));
    auto* ufn = new FuncObj();
    ufn->name = "update";
    ufn->native = [st](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: state.update(newText) 需要新源码字符串");
        std::string newSrc = strArg(a.pos[0]);
        std::string fn = st->filename;
        if (a.pos.size() >= 2) fn = strArg(a.pos[1]);
        else if (a.has("filename")) fn = strArg(a.get("filename", 0));
        auto ns = buildState(vm2, st->root, newSrc, fn, st);
        return wrapState(vm2, ns);
    };
    inst->setAttr(internUid("update"), Value(ufn));
    return Value(inst);
}

// 名字参数既可是字符串也可是产出字符串的规则
static RulePtr nameRuleArg(const Value& v, const char* where) {
    if (isStr(v)) {
        auto r = makeRule(Rule::Const);
        r->fn = strVal(strArg(v));
        return r;
    }
    return ruleArg(v, where);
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

    vm.registerBuiltinInModule(m, "token", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.token() 需要字符串");
        auto r = makeRule(Rule::Token);
        r->text = strArg(a.pos[0]);
        return wrapRule(r);
    });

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
        // 含零宽断言/词边界/锚点的正则可能读取匹配末端之外的字符
        r->riskyRx = r->text.find("(?=") != std::string::npos ||
                     r->text.find("(?!") != std::string::npos ||
                     r->text.find("(?<=") != std::string::npos ||
                     r->text.find("(?<!") != std::string::npos ||
                     r->text.find("\\b") != std::string::npos ||
                     r->text.find("\\B") != std::string::npos;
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

    vm.registerBuiltinInModule(m, "const", [](VM&, CallArgs& a) -> Value {
        auto r = makeRule(Rule::Const);
        r->fn = a.pos.empty() ? Value() : a.pos[0];
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "seq", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.seq() 至少需要一个规则");
        auto r = makeRule(Rule::Seq);
        for (size_t i = 0; i < a.pos.size(); i++)
            r->subs.push_back(ruleArg(a.pos[i], "peg.seq()"));
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "choice", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.choice() 至少需要一个规则");
        auto r = makeRule(Rule::Choice);
        for (size_t i = 0; i < a.pos.size(); i++)
            r->subs.push_back(ruleArg(a.pos[i], "peg.choice()"));
        return wrapRule(r);
    });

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

    vm.registerBuiltinInModule(m, "map", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: peg.map() 需要 (rule, fn)");
        auto r = makeRule(Rule::Map);
        r->subs.push_back(ruleArg(a.pos[0], "peg.map()"));
        r->fn = a.pos[1];
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "capture", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2 || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.capture(name, rule) 需要字符串名与规则");
        auto r = makeRule(Rule::Cap);
        r->rname = strArg(a.pos[0]);
        r->subs.push_back(ruleArg(a.pos[1], "peg.capture()"));
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "node", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.node() 第一个参数须为节点类型名");
        auto r = makeRule(Rule::Node);
        r->text = strArg(a.pos[0]);
        size_t argStart = 1;
        if (a.pos.size() >= 2 && isDict(a.pos[1])) {
            auto* d = a.pos[1].as<DictObj>();
            for (auto& [k, v] : d->entries) {
                if (!isStr(k)) throw RuntimeError("TypeError: peg.node() 字段名须为字符串");
                r->fields.push_back(strArg(k));
                r->subs.push_back(ruleArg(v, "peg.node()"));
            }
            argStart = 2;
        }
        for (size_t i = argStart; i < a.pos.size(); i++) {
            RulePtr sub = ruleArg(a.pos[i], "peg.node()");
            r->fields.push_back("");
            r->subs.push_back(sub);
        }
        for (auto& [k, v] : a.kw) {
            r->fields.push_back(k);
            r->subs.push_back(ruleArg(v, "peg.node()"));
        }
        if (r->subs.empty())
            throw RuntimeError("TypeError: peg.node() 至少需要一个字段规则");
        return wrapRule(r);
    });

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

    vm.registerBuiltinInModule(m, "parse_report", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: peg.parse_report(rule, text, filename=...) 需要规则与文本");
        RulePtr r = ruleArg(a.pos[0], "peg.parse_report()");
        if (!isStr(a.pos[1]))
            throw RuntimeError("TypeError: peg.parse_report() 的文本参数须为字符串");
        const std::string& src = strArg(a.pos[1]);
        std::string fn = "<string>";
        if (a.pos.size() >= 3) fn = strArg(a.pos[2]);
        else if (a.has("filename")) fn = strArg(a.get("filename", 0));
        RunResult rr = runParse(vm2, r, src, fn);
        auto* d = new DictObj();
        d->setStr("ok", boolVal(rr.ok));
        d->setStr("value", rr.value);
        d->setStr("errors", diagList(fn, rr.diags));
        return Value(d);
    });

    // ---- 错误边界 / 命名期望 / 恢复 ----
    auto mkCut = [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.cut() 需要规则参数");
        auto r = makeRule(Rule::Cut);
        r->subs.push_back(ruleArg(a.pos[0], "peg.cut()"));
        return wrapRule(r);
    };
    vm.registerBuiltinInModule(m, "cut", mkCut);
    vm.registerBuiltinInModule(m, "commit", mkCut);

    vm.registerBuiltinInModule(m, "label", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: peg.label(name, rule) 需要名字与规则");
        std::string name;
        RulePtr sub;
        if (isStr(a.pos[0])) {
            name = strArg(a.pos[0]);
            sub = ruleArg(a.pos[1], "peg.label()");
        } else {
            sub = ruleArg(a.pos[0], "peg.label()");
            if (!isStr(a.pos[1]))
                throw RuntimeError("TypeError: peg.label() 的名字须为字符串");
            name = strArg(a.pos[1]);
        }
        auto r = makeRule(Rule::Label);
        r->rname = name;
        r->subs.push_back(sub);
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "recover", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.recover(rule, sync=None) 需要规则参数");
        auto r = makeRule(Rule::Recover);
        r->subs.push_back(ruleArg(a.pos[0], "peg.recover()"));
        Value sv;
        if (a.pos.size() >= 2) sv = a.pos[1];
        else if (a.has("sync")) sv = a.get("sync", -1, Value());
        if (!sv.isNone()) r->sync = ruleArg(sv, "peg.recover(sync)");
        return wrapRule(r);
    });

    // ---- grammar 一等值 ----
    vm.registerBuiltinInModule(m, "grammar", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.grammar(name, rules, start=...) 需要规则表");
        std::string name = "Grammar";
        Value dictV;
        if (isStr(a.pos[0])) {
            name = strArg(a.pos[0]);
            if (a.pos.size() < 2)
                throw RuntimeError("TypeError: peg.grammar(name, rules) 需要规则字典");
            dictV = a.pos[1];
        } else {
            dictV = a.pos[0];
            if (a.has("name")) name = strArg(a.get("name", -1));
        }
        if (!isDict(dictV))
            throw RuntimeError("TypeError: peg.grammar() 的规则表须为字典 {规则名: 规则}");
        auto g = std::make_shared<Grammar>();
        g->name = name;
        for (auto& [k, val] : dictV.as<DictObj>()->entries) {
            if (!isStr(k))
                throw RuntimeError("TypeError: peg.grammar() 的规则名须为字符串");
            std::string rn = strArg(k);
            RulePtr r = ruleArg(val, "peg.grammar()");
            if (!g->rules.count(rn)) g->order.push_back(rn);
            g->rules[rn] = r;
        }
        if (g->order.empty())
            throw RuntimeError("TypeError: peg.grammar() 至少需要一条规则");
        std::string entry;
        if (a.has("start") || a.has("entry")) {
            Value ev = a.has("start") ? a.get("start", -1) : a.get("entry", -1);
            if (!isStr(ev))
                throw RuntimeError("TypeError: peg.grammar() 的 start 须为规则名字符串");
            entry = strArg(ev);
            if (!g->rules.count(entry))
                throw RuntimeError(strfmt("ValueError: 语法中没有入口规则 '", entry, "'"));
        } else if (g->rules.count("start")) {
            entry = "start";
        } else {
            entry = g->order[0];
        }
        g->entry = entry;
        return wrapGrammar(g);
    });

    vm.registerBuiltinInModule(m, "compose", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.compose() 需要至少一个语法或规则表");
        auto g = std::make_shared<Grammar>();
        g->name = "Composed";
        bool named = false;
        bool entrySet = false;
        for (size_t i = 0; i < a.pos.size(); i++) {
            GrammarPtr src = grammarArg(a.pos[i], "peg.compose()");
            if (!named && !src->name.empty()) { g->name = src->name; named = true; }
            if (!entrySet && !src->entry.empty()) {
                g->entry = src->entry;
                entrySet = true;
            }
            mergeRulesInto(*g, src);
        }
        if (g->entry.empty() || !g->rules.count(g->entry))
            g->entry = g->rules.count("start") ? "start" : g->order[0];
        return wrapGrammar(g);
    });

    vm.registerBuiltinInModule(m, "extend", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: peg.extend(base, overlay...) 需要基语法与覆盖");
        GrammarPtr base = grammarArg(a.pos[0], "peg.extend()");
        auto g = std::make_shared<Grammar>();
        g->name = base->name.empty() ? "Extended" : base->name;
        g->entry = base->entry;
        g->order = base->order;
        g->rules = base->rules;
        for (size_t i = 1; i < a.pos.size(); i++) {
            bool explicitG = false;
            GrammarPtr over = grammarArg(a.pos[i], "peg.extend()", &explicitG);
            mergeRulesInto(*g, over);
            if (g->entry.empty() && !over->entry.empty()) g->entry = over->entry;
            if (explicitG && base->entry.empty() && !over->entry.empty())
                g->entry = over->entry;
        }
        if (g->entry.empty() || !g->rules.count(g->entry))
            g->entry = g->rules.count("start") ? "start" : g->order[0];
        return wrapGrammar(g);
    });

    vm.registerBuiltinInModule(m, "override", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 3 || !isStr(a.pos[1]))
            throw RuntimeError("TypeError: peg.override(grammar, name, rule) 需要语法、规则名与规则");
        GrammarPtr base = grammarArg(a.pos[0], "peg.override()");
        std::string rn = strArg(a.pos[1]);
        RulePtr r = ruleArg(a.pos[2], "peg.override()");
        auto g = std::make_shared<Grammar>();
        g->name = base->name;
        g->entry = base->entry;
        g->order = base->order;
        g->rules = base->rules;
        if (!g->rules.count(rn)) g->order.push_back(rn);
        g->rules[rn] = r;
        if (g->entry.empty() || !g->rules.count(g->entry))
            g->entry = g->rules.count("start") ? "start" : g->order[0];
        return wrapGrammar(g);
    });

    vm.registerBuiltinInModule(m, "scoped", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 3 || !isStr(a.pos[1]))
            throw RuntimeError("TypeError: peg.scoped(grammar, name, subGrammar) 需要语法、域名与子语法");
        GrammarPtr base = grammarArg(a.pos[0], "peg.scoped()");
        std::string prefix = strArg(a.pos[1]);
        GrammarPtr sub = grammarArg(a.pos[2], "peg.scoped()");
        auto g = std::make_shared<Grammar>();
        g->name = base->name;
        g->entry = base->entry;
        g->order = base->order;
        g->rules = base->rules;
        GrammarPtr cloned = cloneGrammarRules(sub, prefix);
        if (!sub->entry.empty() && cloned->rules.count(prefix + "." + sub->entry)) {
            RulePtr entryRule = cloned->rules[prefix + "." + sub->entry];
            if (!g->rules.count(prefix)) g->order.push_back(prefix);
            g->rules[prefix] = entryRule;
        }
        mergeRulesInto(*g, cloned);
        if (g->entry.empty() || !g->rules.count(g->entry))
            g->entry = g->rules.count("start") ? "start" : g->order[0];
        return wrapGrammar(g);
    });

    vm.registerBuiltinInModule(m, "rule", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.rule(name) 需要规则名字符串");
        auto r = makeRule(Rule::Named);
        r->rname = strArg(a.pos[0]);
        return wrapRule(r);
    });
    vm.registerBuiltinInModule(m, "named", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.named(name) 需要规则名字符串");
        auto r = makeRule(Rule::Named);
        r->rname = strArg(a.pos[0]);
        return wrapRule(r);
    });

    // ---- 符号原语 ----
    vm.registerBuiltinInModule(m, "scope", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.scope(rule, name=...) 需要规则");
        auto r = makeRule(Rule::Scope);
        r->subs.push_back(ruleArg(a.pos[0], "peg.scope()"));
        if (a.has("name") && isStr(a.get("name", -1)))
            r->rname = strArg(a.get("name", -1));
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "declare", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.declare(nameRule) 需要名字规则");
        auto r = makeRule(Rule::Declare);
        r->subs.push_back(nameRuleArg(a.pos[0], "peg.declare()"));
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "resolve", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: peg.resolve(nameRule, required=False) 需要名字规则");
        auto r = makeRule(Rule::Resolve);
        r->subs.push_back(nameRuleArg(a.pos[0], "peg.resolve()"));
        if (a.has("required")) {
            Value rv = a.get("required", -1);
            r->required = rv.isBool() ? rv.u.b : !rv.isNone();
        }
        return wrapRule(r);
    });

    vm.registerBuiltinInModule(m, "symbol", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !isStr(a.pos[0]))
            throw RuntimeError("TypeError: peg.symbol(name, id=-1) 需要名字字符串");
        auto r = makeRule(Rule::Symbol);
        r->rname = strArg(a.pos[0]);
        int id = -1;
        if (a.pos.size() >= 2 && a.pos[1].isInt()) id = (int)a.pos[1].u.i;
        else if (a.has("id")) {
            Value iv = a.get("id", -1);
            if (iv.isInt()) id = (int)iv.u.i;
        }
        r->min = id;
        return wrapRule(r);
    });

    // ---- 缩进词法层 ----
    auto mkIndent = [](VM&, CallArgs& a) -> Value {
        auto r = makeRule(Rule::Indent);
        for (size_t i = 0; i < a.pos.size(); i++) {
            if (getRule(a.pos[i]) || getGrammar(a.pos[i])) {
                r->subs.push_back(ruleArg(a.pos[i], "peg.indent()"));
                break;
            }
        }
        if (a.has("tab")) {
            Value tv = a.get("tab", -1);
            if (tv.isInt()) r->tabWidth = (int)tv.u.i;
        }
        return wrapRule(r);
    };
    vm.registerBuiltinInModule(m, "indent", mkIndent);

    auto mkDedent = [](VM&, CallArgs& a) -> Value {
        auto r = makeRule(Rule::Dedent);
        for (size_t i = 0; i < a.pos.size(); i++) {
            if (getRule(a.pos[i]) || getGrammar(a.pos[i])) {
                r->subs.push_back(ruleArg(a.pos[i], "peg.dedent()"));
                break;
            }
        }
        if (a.has("tab")) {
            Value tv = a.get("tab", -1);
            if (tv.isInt()) r->tabWidth = (int)tv.u.i;
        }
        return wrapRule(r);
    };
    vm.registerBuiltinInModule(m, "dedent", mkDedent);

    vm.registerBuiltinInModule(m, "line", [](VM&, CallArgs& a) -> Value {
        auto r = makeRule(Rule::Line);
        if (!a.pos.empty() && !a.pos[0].isNone())
            r->subs.push_back(ruleArg(a.pos[0], "peg.line()"));
        return wrapRule(r);
    });

    // ---- 增量状态 ----
    vm.registerBuiltinInModule(m, "state", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: peg.state(rule, text, filename=...) 需要规则与文本");
        RulePtr r = ruleArg(a.pos[0], "peg.state()");
        if (!isStr(a.pos[1]))
            throw RuntimeError("TypeError: peg.state() 的文本参数须为字符串");
        std::string src = strArg(a.pos[1]);
        std::string fn = "<string>";
        if (a.pos.size() >= 3) fn = strArg(a.pos[2]);
        else if (a.has("filename")) fn = strArg(a.get("filename", 0));
        auto st = buildState(vm2, r, src, fn, nullptr);
        return wrapState(vm2, st);
    });

    // 类对象（供 isinstance / match 类型分派）
    m->setGlobal("Rule", Value::acquire(ruleClass()));
    m->setGlobal("Grammar", Value::acquire(grammarClass()));
    m->setGlobal("Symbol", Value::acquire(symbolClass()));
    m->setGlobal("State", Value::acquire(stateClass()));
    return m;
}

} // namespace lax
