// sourcemapmod.cpp - Source Map v3 生成 API（愿望清单 4.6）
// ---------------------------------------------------------------------------
// 与 1.5 位置表 / 4.1 通用节点使用同一套位置口径：
//   · 行、列 1-based（列按码点，与 ast 节点 line/col、运行时错误插入符一致）
//   · 偏移 start/end 为 0-based 码点；byte_start/byte_end 为 UTF-8 字节偏移
// 提供：
//   · SourceMap / Builder：收集映射（原始 add_mapping 或直接吃 AST 节点
//     add_node / mark）、可选地顺带拼生成代码（emit / emit_node / emit_line），
//     按 Source Map v3 的 VLQ 规则编码 mappings，输出标准 JSON（含 sources /
//     names / sourcesContent / file / sourceRoot）
//   · decode_mappings(mappings, sources, names)：把映射串解回带 1-based
//     位置的结构化列表，便于调试与工具消费
//   · vlq_encode / vlq_decode、position(node)（读 AST/GenericNode 位置）
#include "vm.h"
#include "obj.h"
#include "pkg.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

namespace lax {

namespace {

using json = nlohmann::json;

static const char* kBase64Chars =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

struct Mapping {
    int genLine = 1;
    int genCol = 1;
    int srcLine = 1;
    int srcCol = 1;
    int sourceIdx = -1;   // sourceOrder 下标（避免每条映射复制 source 字符串）
    int nameIdx = -1;     // nameOrder 下标（-1 = 无 name）
    int order = 0;
};

struct SMState {
    std::string file;
    std::string defaultSource;
    std::string sourceRoot;
    std::vector<std::string> sourceOrder;
    std::vector<std::string> nameOrder;
    std::vector<Value> sourceVals;   // 与 sourceOrder 平行：共享只读 StrObj
    std::vector<Value> nameVals;
    std::unordered_map<std::string, int> sourceIdx;
    std::unordered_map<std::string, int> nameIdx;
    std::map<std::string, std::string> sourcesContent;
    std::vector<Mapping> mappings;
    std::string code;
    int curLine = 1;
    int curCol = 1;
    int lastLine = 1;   // 最近一次 emit_line / emit_node / mark 发射前的位置
    int lastCol = 1;
    bool hasLast = false;
    int nextOrder = 0;

    void rememberBeforeEmit() {
        lastLine = curLine;
        lastCol = curCol;
        hasLast = true;
    }
};

static std::string argStr(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Str ? v.as<StrObj>()->s : strValue(v);
}

static Value makeDictValue() { return Value(new DictObj()); }

static void dictSet(const Value& d, const std::string& k, const Value& v) {
    d.as<DictObj>()->set(Value(new StrObj(k)), v);
}

static bool dictGetStr(const Value& d, const std::string& k, std::string& out) {
    if (!(d.isObj() && d.u.obj->type == ObjType::Dict)) return false;
    Value v;
    if (!d.as<DictObj>()->get(Value(new StrObj(k)), v)) return false;
    if (v.isObj() && v.u.obj->type == ObjType::Str) {
        out = v.as<StrObj>()->s;
        return true;
    }
    return false;
}

static bool dictGetInt(const Value& d, const std::string& k, int64_t& out) {
    if (!(d.isObj() && d.u.obj->type == ObjType::Dict)) return false;
    Value v;
    if (!d.as<DictObj>()->get(Value(new StrObj(k)), v)) return false;
    if (v.isInt()) { out = v.u.i; return true; }
    if (v.isBool()) { out = v.u.b ? 1 : 0; return true; }
    return false;
}

// ---------------------------------------------------------------- 标记 / 类
static uint32_t builderMarkerUid() {
    static const uint32_t u = LAX_UID("__smbuilder__");
    return u;
}

static ClassObj* builderClass();

static void addMethod(InstanceObj* inst, const char* name, NativeFunction fn) {
    auto* f = new FuncObj();
    f->name = name;
    f->native = std::move(fn);
    inst->setAttr(internUid(name), Value(f));
}

static std::shared_ptr<SMState> getBuilder(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    Value* a = v.as<InstanceObj>()->attr(builderMarkerUid());
    if (!a || !a->isObj() || a->u.obj->type != ObjType::Func) return nullptr;
    auto* f = a->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<SMState>(f->data);
}

// ---------------------------------------------------------------- VLQ
static void vlqAppend(std::string& out, int64_t value) {
    uint64_t v = value < 0 ? (((uint64_t)(-value)) << 1) | 1 : (((uint64_t)value) << 1);
    do {
        int digit = (int)(v & 31);
        v >>= 5;
        if (v) digit |= 32;
        out.push_back(kBase64Chars[digit]);
    } while (v);
}

static std::string vlqEncode(int64_t value) {
    std::string out;
    vlqAppend(out, value);
    return out;
}

static const int8_t* vlqDecodeTable() {
    static int8_t* tbl = [] {
        auto* t = new int8_t[256];
        for (int i = 0; i < 256; i++) t[i] = -1;
        for (int i = 0; kBase64Chars[i]; i++) {
            unsigned char c = (unsigned char)kBase64Chars[i];
            t[c] = (int8_t)i;
        }
        return t;
    }();
    return tbl;
}

static int64_t vlqDecodeOne(const std::string& s, size_t& i, bool& ok) {
    int64_t result = 0;
    int shift = 0;
    bool cont = false;
    const int8_t* tbl = vlqDecodeTable();
    do {
        if (i >= s.size()) { ok = false; return 0; }
        unsigned char c = (unsigned char)s[i++];
        int digit = tbl[c];
        if (digit < 0) { ok = false; return 0; }
        cont = (digit & 32) != 0;
        digit &= 31;
        if (shift > 60) { ok = false; return 0; }
        result += ((int64_t)digit) << shift;
        shift += 5;
    } while (cont);
    bool neg = (result & 1) != 0;
    result >>= 1;
    return neg ? -result : result;
}

// ---------------------------------------------------------------- 状态操作
static int ensureSource(SMState& st, const std::string& source) {
    auto it = st.sourceIdx.find(source);
    if (it != st.sourceIdx.end()) return it->second;
    int idx = (int)st.sourceOrder.size();
    st.sourceOrder.push_back(source);
    st.sourceVals.push_back(Value(new StrObj(source)));
    st.sourceIdx.emplace(source, idx);
    return idx;
}

static int ensureName(SMState& st, const std::string& name) {
    auto it = st.nameIdx.find(name);
    if (it != st.nameIdx.end()) return it->second;
    int idx = (int)st.nameOrder.size();
    st.nameOrder.push_back(name);
    st.nameVals.push_back(Value(new StrObj(name)));
    st.nameIdx.emplace(name, idx);
    return idx;
}

static void addMappingRaw(SMState& st, int genLine, int genCol, int srcLine, int srcCol,
                          const std::string& source, const std::string& name) {
    if (genLine < 1 || genCol < 1 || srcLine < 1 || srcCol < 1)
        throw RuntimeError("ValueError: sourcemap 行列均为 1-based，必须 >= 1");
    if (source.empty())
        throw RuntimeError("ValueError: sourcemap 映射需要非空 source 文件名");
    Mapping m;
    m.genLine = genLine;
    m.genCol = genCol;
    m.srcLine = srcLine;
    m.srcCol = srcCol;
    m.sourceIdx = ensureSource(st, source);
    m.nameIdx = name.empty() ? -1 : ensureName(st, name);
    m.order = st.nextOrder++;
    st.mappings.push_back(m);
}

static std::string encodeMappings(const SMState& st) {
    if (st.mappings.empty()) return "";
    auto less = [](const Mapping& a, const Mapping& b) {
        if (a.genLine != b.genLine) return a.genLine < b.genLine;
        if (a.genCol != b.genCol) return a.genCol < b.genCol;
        return a.order < b.order;
    };
    bool alreadySorted = true;
    for (size_t i = 1; i < st.mappings.size(); i++) {
        if (less(st.mappings[i], st.mappings[i - 1])) { alreadySorted = false; break; }
    }
    std::vector<const Mapping*> ptrs;
    const std::vector<Mapping>* seq = &st.mappings;
    if (!alreadySorted) {
        ptrs.reserve(st.mappings.size());
        for (auto& m : st.mappings) ptrs.push_back(&m);
        std::stable_sort(ptrs.begin(), ptrs.end(), [&](const Mapping* a, const Mapping* b) {
            return less(*a, *b);
        });
    }
    int maxLine = alreadySorted ? st.mappings.back().genLine : ptrs.back()->genLine;
    std::string out;
    out.reserve(st.mappings.size() * 6);
    int prevSource = 0, prevSrcLine = 0, prevSrcCol = 0, prevName = 0;
    size_t mi = 0, n = st.mappings.size();
    auto at = [&](size_t i) -> const Mapping& {
        return alreadySorted ? (*seq)[i] : *ptrs[i];
    };
    for (int line = 1; line <= maxLine; line++) {
        if (line > 1) out.push_back(';');
        int prevGenCol = 0;
        bool firstSeg = true;
        while (mi < n && at(mi).genLine == line) {
            const Mapping& m = at(mi++);
            int genCol0 = m.genCol - 1;
            int srcLine0 = m.srcLine - 1;
            int srcCol0 = m.srcCol - 1;
            int si = m.sourceIdx;
            if (!firstSeg) out.push_back(',');
            firstSeg = false;
            vlqAppend(out, genCol0 - prevGenCol);
            vlqAppend(out, si - prevSource);
            vlqAppend(out, srcLine0 - prevSrcLine);
            vlqAppend(out, srcCol0 - prevSrcCol);
            prevGenCol = genCol0;
            prevSource = si;
            prevSrcLine = srcLine0;
            prevSrcCol = srcCol0;
            if (m.nameIdx >= 0) {
                int ni = m.nameIdx;
                vlqAppend(out, ni - prevName);
                prevName = ni;
            }
        }
    }
    return out;
}

static json toJson(const SMState& st) {
    json j;
    j["version"] = 3;
    if (!st.file.empty()) j["file"] = st.file;
    if (!st.sourceRoot.empty()) j["sourceRoot"] = st.sourceRoot;
    json sarr = json::array();
    for (auto& s : st.sourceOrder) sarr.push_back(s);
    j["sources"] = sarr;
    json narr = json::array();
    for (auto& n : st.nameOrder) narr.push_back(n);
    j["names"] = narr;
    j["mappings"] = encodeMappings(st);
    if (!st.sourcesContent.empty()) {
        json carr = json::array();
        for (auto& s : st.sourceOrder) {
            auto it = st.sourcesContent.find(s);
            if (it != st.sourcesContent.end()) carr.push_back(it->second);
            else carr.push_back(nullptr);
        }
        j["sourcesContent"] = carr;
    }
    return j;
}

// ---------------------------------------------------------------- 节点位置
static bool getNodeInt(VM& vm, const Value& node, const char* attr, int64_t& out) {
    if (node.isObj() && node.u.obj->type == ObjType::Dict)
        return dictGetInt(node, attr, out);
    Value v;
    if (!loadAttr(vm, node, attr, v)) return false;
    if (v.isInt()) { out = v.u.i; return true; }
    if (v.isBool()) { out = v.u.b ? 1 : 0; return true; }
    return false;
}

static bool getNodeStr(VM& vm, const Value& node, const char* attr, std::string& out) {
    if (node.isObj() && node.u.obj->type == ObjType::Dict)
        return dictGetStr(node, attr, out);
    Value v;
    if (!loadAttr(vm, node, attr, v)) return false;
    if (v.isObj() && v.u.obj->type == ObjType::Str) {
        out = v.as<StrObj>()->s;
        return true;
    }
    return false;
}

static void nodeToPos(VM& vm, const Value& node, int& line, int& col,
                      std::string& source, const std::string& fallbackSource) {
    int64_t ln = 0, cl = 0;
    if (!getNodeInt(vm, node, "line", ln) || !getNodeInt(vm, node, "col", cl))
        throw RuntimeError("TypeError: 节点缺少 line/col 位置属性");
    if (ln < 1 || cl < 1)
        throw RuntimeError("ValueError: 节点位置行列为 0 或负数");
    line = (int)ln;
    col = (int)cl;
    std::string src;
    if (getNodeStr(vm, node, "source", src) && !src.empty()) source = src;
    else if (!fallbackSource.empty()) source = fallbackSource;
    else if (!getNodeStr(vm, node, "filename", src) && !source.empty()) {}
    if (source.empty())
        throw RuntimeError("ValueError: 节点没有 source 文件名（可传 source= 或构造时指定）");
}

// 读取节点位置成字典（含端位置 / span / 文本 / 字节偏移）
static Value nodePositionValue(VM& vm, const Value& node) {
    int64_t ln = 0, cl = 0;
    if (!getNodeInt(vm, node, "line", ln) || !getNodeInt(vm, node, "col", cl))
        throw RuntimeError("TypeError: 节点缺少 line/col 位置属性");
    Value d = makeDictValue();
    dictSet(d, "line", Value(ln));
    dictSet(d, "col", Value(cl));
    int64_t el = ln, ec = cl;
    getNodeInt(vm, node, "end_line", el);
    getNodeInt(vm, node, "end_col", ec);
    dictSet(d, "end_line", Value(el));
    dictSet(d, "end_col", Value(ec));
    std::string src;
    bool hasSrc = getNodeStr(vm, node, "source", src);
    dictSet(d, "source", hasSrc ? Value(new StrObj(src)) : Value());
    int64_t st = -1, en = -1;
    getNodeInt(vm, node, "start", st);
    getNodeInt(vm, node, "end", en);
    if (st >= 0) dictSet(d, "start", Value(st));
    else dictSet(d, "start", Value((int64_t)-1));
    if (en >= 0) dictSet(d, "end", Value(en));
    else dictSet(d, "end", Value((int64_t)-1));
    int64_t bs = -1, be = -1;
    getNodeInt(vm, node, "byte_start", bs);
    getNodeInt(vm, node, "byte_end", be);
    dictSet(d, "byte_start", Value(bs));
    dictSet(d, "byte_end", Value(be));
    std::string text;
    std::string kind;
    getNodeStr(vm, node, "text", text);
    getNodeStr(vm, node, "kind", kind);
    if (!kind.empty()) dictSet(d, "kind", Value(new StrObj(kind)));
    return d;
}

// ---------------------------------------------------------------- Builder 对象
static Value builderAddNode(VM& vm, const std::shared_ptr<SMState>& st, CallArgs& a) {
        Value glv = a.get("gen_line", 1, Value());
        Value gcv = a.get("gen_col", 2, Value());
        Value node = a.get("node", 3, Value());
        if (!glv.isInt() || !gcv.isInt())
            throw RuntimeError("TypeError: add_node(gen_line, gen_col, node, source=None, name=None)");
        if (!node.isObj())
            throw RuntimeError("TypeError: add_node 需要节点对象或位置字典");
        std::string fallback = st->defaultSource;
        if (a.has("source")) {
            Value sv = a.get("source", -1, Value());
            if (!sv.isNone()) fallback = argStr(sv);
        } else if (a.pos.size() > 4 && !a.pos[4].isNone()) {
            fallback = argStr(a.pos[4]);
        }
        std::string source;
        int line = 0, col = 0;
        nodeToPos(vm, node, line, col, source, fallback);
        std::string name;
        if (a.has("name")) {
            Value nv = a.get("name", -1, Value());
            if (!nv.isNone()) name = argStr(nv);
        } else if (a.pos.size() > 5 && !a.pos[5].isNone()) {
            name = argStr(a.pos[5]);
        }
        int genLine = (int)glv.u.i;
        int genCol = (int)gcv.u.i;
        // -1 = 最近一次发射前的行/列，避免 emit_line 之后误用已前进的 line()
        if (genLine == -1) genLine = st->hasLast ? st->lastLine : st->curLine;
        if (genCol == -1) genCol = st->hasLast ? st->lastCol : st->curCol;
        addMappingRaw(*st, genLine, genCol, line, col, source, name);
        return Value();
}

static ClassObj* builderClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "SourceMap";
        c->isBuiltin = false;
        auto add = [&](const char* name, NativeFunction fn) {
            auto* f = new FuncObj();
            f->name = name;
            f->native = std::move(fn);
            c->methods[internUid(name)] = Value(f);
        };
        auto stateOf = [](CallArgs& a) -> std::shared_ptr<SMState> {
            return a.pos.empty() ? nullptr : getBuilder(a.pos[0]);
        };
        add("add_mapping", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.add_mapping 需要 SourceMap 实例");
            Value glv = a.get("gen_line", 1, Value());
            Value gcv = a.get("gen_col", 2, Value());
            Value slv = a.get("src_line", 3, Value());
            Value scv = a.get("src_col", 4, Value());
            Value sv = a.get("source", 5, Value());
            if (!glv.isInt() || !gcv.isInt() || !slv.isInt() || !scv.isInt())
                throw RuntimeError("TypeError: add_mapping(gen_line, gen_col, src_line, src_col, source, name='')");
            std::string source;
            if (!sv.isNone()) source = argStr(sv);
            if (source.empty()) source = st->defaultSource;
            std::string name;
            if (a.has("name")) name = argStr(a.get("name", -1, Value()));
            else if (a.pos.size() > 6) name = argStr(a.pos[6]);
            int genLine = (int)glv.u.i, genCol = (int)gcv.u.i;
            if (genLine == -1) genLine = st->hasLast ? st->lastLine : st->curLine;
            if (genCol == -1) genCol = st->hasLast ? st->lastCol : st->curCol;
            addMappingRaw(*st, genLine, genCol, (int)slv.u.i, (int)scv.u.i,
                          source, name);
            return Value();
        });
        add("add_mapping0", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.add_mapping0 需要 SourceMap 实例");
            Value glv = a.get("gen_line", 1, Value());
            Value gcv = a.get("gen_col", 2, Value());
            Value slv = a.get("src_line", 3, Value());
            Value scv = a.get("src_col", 4, Value());
            if (!glv.isInt() || !gcv.isInt() || !slv.isInt() || !scv.isInt())
                throw RuntimeError("TypeError: add_mapping0(gen_line0, gen_col0, src_line0, src_col0, source, name='')");
            if (glv.u.i < 0 || gcv.u.i < 0 || slv.u.i < 0 || scv.u.i < 0)
                throw RuntimeError("ValueError: add_mapping0 参数须 >= 0");
            Value sv = a.get("source", 5, Value());
            std::string source;
            if (!sv.isNone()) source = argStr(sv);
            if (source.empty()) source = st->defaultSource;
            std::string name;
            if (a.has("name")) name = argStr(a.get("name", -1, Value()));
            else if (a.pos.size() > 6) name = argStr(a.pos[6]);
            addMappingRaw(*st, (int)glv.u.i + 1, (int)gcv.u.i + 1,
                          (int)slv.u.i + 1, (int)scv.u.i + 1, source, name);
            return Value();
        });
        add("add_node", [stateOf](VM& vm, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.add_node 需要 SourceMap 实例");
            return builderAddNode(vm, st, a);
        });
        add("map_node", [stateOf](VM& vm, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.map_node 需要 SourceMap 实例");
            return builderAddNode(vm, st, a);
        });
        add("mark", [stateOf](VM& vm, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.mark 需要 SourceMap 实例");
            Value node = a.get("node", 1, Value());
            if (!node.isObj()) throw RuntimeError("TypeError: mark(node, source=None, name=None)");
            std::string fallback = st->defaultSource;
            if (a.has("source")) {
                Value sv = a.get("source", -1, Value());
                if (!sv.isNone()) fallback = argStr(sv);
            } else if (a.pos.size() > 2 && !a.pos[2].isNone()) {
                fallback = argStr(a.pos[2]);
            }
            std::string source;
            int line = 0, col = 0;
            nodeToPos(vm, node, line, col, source, fallback);
            std::string name;
            if (a.has("name")) {
                Value nv = a.get("name", -1, Value());
                if (!nv.isNone()) name = argStr(nv);
            } else if (a.pos.size() > 3 && !a.pos[3].isNone()) {
                name = argStr(a.pos[3]);
            }
            st->rememberBeforeEmit();
            addMappingRaw(*st, st->lastLine, st->lastCol, line, col, source, name);
            return Value();
        });
        add("emit", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.emit 需要 SourceMap 实例");
            std::string text = a.pos.size() < 2 ? std::string() : argStr(a.pos[1]);
            // 追加生成代码并维护 1-based 行/码点列（与 x 源码位置口径一致）
            st->code += text;
            for (size_t i = 0; i < text.size();) {
                unsigned char c = (unsigned char)text[i];
                if (c == '\n') {
                    st->curLine++;
                    st->curCol = 1;
                    i++;
                } else if (c == '\r') {
                    i++;
                } else {
                    st->curCol++;
                    i = utf8Next(text, i);
                }
            }
            return Value(0);
        });
        add("emit_node", [stateOf](VM& vm, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.emit_node 需要 SourceMap 实例");
            std::string text = a.pos.size() < 2 ? std::string() : argStr(a.pos[1]);
            Value node = a.get("node", 2, Value());
            if (!node.isObj()) throw RuntimeError("TypeError: emit_node(text, node, source=None, name=None)");
            std::string fallback = st->defaultSource;
            if (a.has("source")) {
                Value sv = a.get("source", -1, Value());
                if (!sv.isNone()) fallback = argStr(sv);
            } else if (a.pos.size() > 3 && !a.pos[3].isNone()) {
                fallback = argStr(a.pos[3]);
            }
            std::string source;
            int line = 0, col = 0;
            nodeToPos(vm, node, line, col, source, fallback);
            std::string name;
            if (a.has("name")) {
                Value nv = a.get("name", -1, Value());
                if (!nv.isNone()) name = argStr(nv);
            } else if (a.pos.size() > 4 && !a.pos[4].isNone()) {
                name = argStr(a.pos[4]);
            }
            st->rememberBeforeEmit();
            addMappingRaw(*st, st->lastLine, st->lastCol, line, col, source, name);
            // 追加代码（与 emit 相同的行列推进）
            st->code += text;
            for (size_t i = 0; i < text.size();) {
                unsigned char c = (unsigned char)text[i];
                if (c == '\n') {
                    st->curLine++;
                    st->curCol = 1;
                    i++;
                } else if (c == '\r') {
                    i++;
                } else {
                    st->curCol++;
                    i = utf8Next(text, i);
                }
            }
            return Value(0);
        });
        add("emit_line", [stateOf](VM& vm, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.emit_line 需要 SourceMap 实例");
            std::string text = a.pos.size() < 2 ? std::string() : argStr(a.pos[1]);
            Value node = a.get("node", 2, Value());
            if (node.isObj() && !node.isNone()) {
                // 先在该行起点记一条映射，再输出整行文本
                std::string fallback = st->defaultSource;
                if (a.has("source")) {
                    Value sv = a.get("source", -1, Value());
                    if (!sv.isNone()) fallback = argStr(sv);
                }
                std::string source;
                int line = 0, col = 0;
                nodeToPos(vm, node, line, col, source, fallback);
                std::string name;
                if (a.has("name")) {
                    Value nv = a.get("name", -1, Value());
                    if (!nv.isNone()) name = argStr(nv);
                }
                st->rememberBeforeEmit();
                addMappingRaw(*st, st->lastLine, st->lastCol, line, col, source, name);
            }
            std::string full = text + "\n";
            st->code += full;
            for (size_t i = 0; i < full.size();) {
                unsigned char c = (unsigned char)full[i];
                if (c == '\n') {
                    st->curLine++;
                    st->curCol = 1;
                    i++;
                } else if (c == '\r') {
                    i++;
                } else {
                    st->curCol++;
                    i = utf8Next(full, i);
                }
            }
            return Value(0);
        });
        add("newline", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.newline 需要 SourceMap 实例");
            st->code += "\n";
            st->curLine++;
            st->curCol = 1;
            return Value(0);
        });
        add("code", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) return Value(new StrObj(""));
            return Value(new StrObj(st->code));
        });
        add("line", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            return Value((int64_t)(st ? st->curLine : 1));
        });
        add("col", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            return Value((int64_t)(st ? st->curCol : 1));
        });
        // 发射前位置：emit_line 之后 line() 指向下一行，last_line() 仍指向刚发射的那一行
        add("last_line", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            return Value((int64_t)(st ? (st->hasLast ? st->lastLine : st->curLine) : 1));
        });
        add("last_col", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            return Value((int64_t)(st ? (st->hasLast ? st->lastCol : st->curCol) : 1));
        });
        add("set_source_content", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.set_source_content 需要 SourceMap 实例");
            if (a.pos.size() < 3)
                throw RuntimeError("TypeError: set_source_content(source, content)");
            std::string source = argStr(a.pos[1]);
            ensureSource(*st, source);
            if (a.pos[2].isNone()) st->sourcesContent.erase(source);
            else st->sourcesContent[source] = argStr(a.pos[2]);
            return Value(true);
        });
        add("set_file", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.set_file 需要 SourceMap 实例");
            if (a.pos.size() >= 2) st->file = argStr(a.pos[1]);
            return Value(new StrObj(st->file));
        });
        add("set_source_root", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.set_source_root 需要 SourceMap 实例");
            if (a.pos.size() >= 2) st->sourceRoot = argStr(a.pos[1]);
            return Value(new StrObj(st->sourceRoot));
        });
        add("sources", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            auto* l = new ListObj();
            if (st) l->items = st->sourceVals;
            return Value(l);
        });
        add("names", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            auto* l = new ListObj();
            if (st) l->items = st->nameVals;
            return Value(l);
        });
        add("encode", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            return Value(new StrObj(st ? encodeMappings(*st) : std::string()));
        });
        add("mappings", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            return Value(new StrObj(st ? encodeMappings(*st) : std::string()));
        });
        add("to_dict", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.to_dict 需要 SourceMap 实例");
            json j = toJson(*st);
            Value d = makeDictValue();
            dictSet(d, "version", Value((int64_t)3));
            dictSet(d, "file", Value(new StrObj(st->file)));
            dictSet(d, "sourceRoot", Value(new StrObj(st->sourceRoot)));
            auto* sarr = new ListObj();
            sarr->items = st->sourceVals;
            dictSet(d, "sources", Value(sarr));
            auto* narr = new ListObj();
            narr->items = st->nameVals;
            dictSet(d, "names", Value(narr));
            dictSet(d, "mappings", Value(new StrObj(j["mappings"].get<std::string>())));
            if (!st->sourcesContent.empty()) {
                auto* carr = new ListObj();
                for (auto& s : st->sourceOrder) {
                    auto it = st->sourcesContent.find(s);
                    if (it != st->sourcesContent.end()) carr->items.push_back(Value(new StrObj(it->second)));
                    else carr->items.push_back(Value());
                }
                dictSet(d, "sourcesContent", Value(carr));
            }
            return d;
        });
        add("to_json", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.to_json 需要 SourceMap 实例");
            int indent = 0;
            if (a.pos.size() >= 2 && a.pos[1].isInt()) indent = (int)a.pos[1].u.i;
            else if (a.has("indent")) {
                Value iv = a.get("indent", -1, Value());
                if (iv.isInt()) indent = (int)iv.u.i;
            }
            json j = toJson(*st);
            return Value(new StrObj(indent > 0 ? j.dump(indent) : j.dump()));
        });
        add("save", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            if (!st) throw RuntimeError("TypeError: SourceMap.save 需要 SourceMap 实例");
            if (a.pos.size() < 2) throw RuntimeError("TypeError: save(path)");
            std::string path = argStr(a.pos[1]);
            int indent = 2;
            if (a.pos.size() >= 3 && a.pos[2].isInt()) indent = (int)a.pos[2].u.i;
            json j = toJson(*st);
            std::string text = (indent > 0 ? j.dump(indent) : j.dump()) + "\n";
            if (!pkgWriteFile(path, text.data(), text.size()))
                throw RuntimeError(strfmt("OSError: 无法写入 sourcemap 文件: ", path));
            return Value(new StrObj(path));
        });
        add("__len__", [stateOf](VM&, CallArgs& a) -> Value {
            auto st = stateOf(a);
            return Value((int64_t)(st ? st->mappings.size() : 0));
        });
        return c;
    }();
    return cls;
}

static Value makeBuilder(const std::shared_ptr<SMState>& st) {
    auto* inst = new InstanceObj();
    inst->setClass(builderClass());
    {
        auto* marker = new FuncObj();
        marker->name = "__smbuilder__";
        marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
        marker->data = st;
        inst->setAttr(builderMarkerUid(), Value(marker));
    }
    inst->setAttr(LAX_UID("file"), Value(new StrObj(st->file)));
    return Value(inst);
}

// ---------------------------------------------------------------- 解码映射串
// 共享字典键字符串：90k 段解码时省掉每段 7 次 StrObj 分配
struct DmKeys {
    Value genLine, genCol, srcLine, srcCol, source, name;
    DmKeys()
        : genLine(new StrObj("gen_line")),
          genCol(new StrObj("gen_col")),
          srcLine(new StrObj("src_line")),
          srcCol(new StrObj("src_col")),
          source(new StrObj("source")),
          name(new StrObj("name")) {}
};
static DmKeys* dmKeys() {
    static DmKeys* k = new DmKeys();   // 进程级常驻，只读共享
    return k;
}

static Value decodeMappingsValue(const std::string& mappings,
                                 const std::vector<Value>& sources,
                                 const std::vector<Value>& names) {
    DmKeys* K = dmKeys();
    auto* out = new ListObj();
    size_t est = 1;
    for (char c : mappings) if (c == ',' || c == ';') est++;
    out->items.reserve(est);
    int srcIdx = 0, origLine = 0, origCol = 0, nameIdx = 0;
    size_t pos = 0;
    int genLine = 0;
    auto decodeAt = [&](size_t& p, bool& ok) -> int64_t {
        return vlqDecodeOne(mappings, p, ok);
    };
    while (true) {
        // 当前生成行（0-based）
        int genCol = 0;
        while (pos < mappings.size() && mappings[pos] != ';') {
            if (mappings[pos] == ',') { pos++; continue; }
            size_t start = pos;
            bool ok = true;
            int64_t v0 = decodeAt(pos, ok);
            if (!ok) throw RuntimeError(strfmt("ValueError: sourcemap mappings 解码失败（段起始偏移 ", start, "）"));
            genCol += (int)v0;
            int64_t fields[5] = {v0, 0, 0, 0, 0};
            int nf = 1;
            while (pos < mappings.size() && mappings[pos] != ',' && mappings[pos] != ';') {
                int64_t v = decodeAt(pos, ok);
                if (!ok) throw RuntimeError("ValueError: sourcemap mappings 解码失败（VLQ 截断）");
                if (nf < 5) fields[nf] = v;
                nf++;
            }
            auto* d = new DictObj();
            d->entries.reserve(7);
            d->index.reserve(7);
            d->set(K->genLine, Value((int64_t)genLine + 1));
            d->set(K->genCol, Value((int64_t)genCol + 1));
            if (nf >= 4) {
                srcIdx += (int)fields[1];
                origLine += (int)fields[2];
                origCol += (int)fields[3];
                d->set(K->srcLine, Value((int64_t)origLine + 1));
                d->set(K->srcCol, Value((int64_t)origCol + 1));
                if (srcIdx >= 0 && srcIdx < (int)sources.size())
                    d->set(K->source, sources[srcIdx]);
                else d->set(K->source, Value());
                if (nf >= 5) {
                    nameIdx += (int)fields[4];
                    if (nameIdx >= 0 && nameIdx < (int)names.size())
                        d->set(K->name, names[nameIdx]);
                    else d->set(K->name, Value());
                } else d->set(K->name, Value());
            } else {
                d->set(K->srcLine, Value((int64_t)-1));
                d->set(K->srcCol, Value((int64_t)-1));
                d->set(K->source, Value());
                d->set(K->name, Value());
            }
            out->items.push_back(Value(d));
            if (pos < mappings.size() && mappings[pos] == ',') pos++;
        }
        if (pos >= mappings.size()) break;
        // 跳过 ';'，进入下一生成行
        pos++;
        genLine++;
    }
    return Value(out);
}

}  // namespace

ModuleObj* createSourceMapModule(VM& vm) {
    auto* m = new ModuleObj("sourcemap");

    auto makeCtor = [](VM&, CallArgs& a) -> Value {
        auto st = std::make_shared<SMState>();
        Value fv = a.get("file", 0, Value());
        if (!fv.isNone()) st->file = argStr(fv);
        Value sv = a.get("source", 1, Value());
        if (!sv.isNone()) st->defaultSource = argStr(sv);
        Value rv = a.get("source_root", 2, Value());
        if (!rv.isNone()) st->sourceRoot = argStr(rv);
        if (st->defaultSource.empty() && !st->file.empty()) {
            // 不自动把 file 当 source；source 必须显式或来自节点
        }
        return makeBuilder(st);
    };
    vm.registerBuiltinInModule(m, "SourceMap", makeCtor);
    vm.registerBuiltinInModule(m, "Builder", makeCtor);

    vm.registerBuiltinInModule(m, "position", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: position(node)");
        return nodePositionValue(vm2, a.pos[0]);
    });

    vm.registerBuiltinInModule(m, "vlq_encode", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !a.pos[0].isInt())
            throw RuntimeError("TypeError: vlq_encode(int)");
        return Value(new StrObj(vlqEncode(a.pos[0].u.i)));
    });
    vm.registerBuiltinInModule(m, "vlq_decode", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: vlq_decode(str)");
        const std::string& s = (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str)
                                   ? a.pos[0].as<StrObj>()->s
                                   : argStr(a.pos[0]);
        size_t i = 0;
        bool ok = true;
        int64_t v = vlqDecodeOne(s, i, ok);
        if (!ok || i != s.size())
            throw RuntimeError("ValueError: vlq_decode 输入非法或有多余字符");
        return Value(v);
    });
    vm.registerBuiltinInModule(m, "decode_mappings", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: decode_mappings(mappings, sources=[], names=[])");
        std::string mappingsTmp;
        const std::string* mappingsPtr = nullptr;
        if (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str)
            mappingsPtr = &a.pos[0].as<StrObj>()->s;
        else { mappingsTmp = argStr(a.pos[0]); mappingsPtr = &mappingsTmp; }
        std::vector<Value> sources, names;
        auto readList = [&](const Value& v, std::vector<Value>& out) {
            if (v.isNone()) return;
            if (v.isObj() && (v.u.obj->type == ObjType::List || v.u.obj->type == ObjType::Tuple)) {
                const auto& items = v.u.obj->type == ObjType::List
                                        ? v.as<ListObj>()->items
                                        : v.as<TupleObj>()->items;
                out.reserve(items.size());
                for (auto& it : items) {
                    if (it.isObj() && it.u.obj->type == ObjType::Str) out.push_back(it);
                    else out.push_back(Value(new StrObj(argStr(it))));
                }
            }
        };
        Value sv = a.get("sources", 1, Value());
        Value nv = a.get("names", 2, Value());
        readList(sv, sources);
        readList(nv, names);
        return decodeMappingsValue(*mappingsPtr, sources, names);
    });

    return m;
}

}  // namespace lax
