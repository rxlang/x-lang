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
    std::string source;
    std::string name;
    int order = 0;
};

struct SMState {
    std::string file;
    std::string defaultSource;
    std::string sourceRoot;
    std::vector<std::string> sourceOrder;
    std::vector<std::string> nameOrder;
    std::map<std::string, std::string> sourcesContent;
    std::vector<Mapping> mappings;
    std::string code;
    int curLine = 1;
    int curCol = 1;
    int nextOrder = 0;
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

static ClassObj* builderClass() {
    static ClassObj* c = [] {
        auto* x = new ClassObj();
        x->name = "SourceMap";
        x->isBuiltin = false;
        return x;
    }();
    return c;
}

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
static std::string vlqEncode(int64_t value) {
    std::string out;
    uint64_t v = value < 0 ? (((uint64_t)(-value)) << 1) | 1 : (((uint64_t)value) << 1);
    do {
        int digit = (int)(v & 31);
        v >>= 5;
        if (v) digit |= 32;
        out.push_back(kBase64Chars[digit]);
    } while (v);
    return out;
}

static int64_t vlqDecodeOne(const std::string& s, size_t& i, bool& ok) {
    int64_t result = 0;
    int shift = 0;
    bool cont = false;
    do {
        if (i >= s.size()) { ok = false; return 0; }
        char c = s[i++];
        const char* pos = strchr(kBase64Chars, c);
        if (!pos) { ok = false; return 0; }
        int digit = (int)(pos - kBase64Chars);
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
static void ensureSource(SMState& st, const std::string& source) {
    if (std::find(st.sourceOrder.begin(), st.sourceOrder.end(), source) == st.sourceOrder.end())
        st.sourceOrder.push_back(source);
}

static void ensureName(SMState& st, const std::string& name) {
    if (std::find(st.nameOrder.begin(), st.nameOrder.end(), name) == st.nameOrder.end())
        st.nameOrder.push_back(name);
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
    m.source = source;
    m.name = name;
    m.order = st.nextOrder++;
    ensureSource(st, source);
    if (!name.empty()) ensureName(st, name);
    st.mappings.push_back(m);
}

static std::string encodeMappings(const SMState& st) {
    if (st.mappings.empty()) return "";
    std::vector<Mapping> sorted = st.mappings;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Mapping& a, const Mapping& b) {
        if (a.genLine != b.genLine) return a.genLine < b.genLine;
        if (a.genCol != b.genCol) return a.genCol < b.genCol;
        return a.order < b.order;
    });
    std::map<std::string, int> srcIdx, nameIdx;
    for (size_t i = 0; i < st.sourceOrder.size(); i++) srcIdx[st.sourceOrder[i]] = (int)i;
    for (size_t i = 0; i < st.nameOrder.size(); i++) nameIdx[st.nameOrder[i]] = (int)i;
    int maxLine = sorted.back().genLine;
    std::string out;
    int prevSource = 0, prevSrcLine = 0, prevSrcCol = 0, prevName = 0;
    size_t mi = 0;
    for (int line = 1; line <= maxLine; line++) {
        if (line > 1) out.push_back(';');
        int prevGenCol = 0;
        bool firstSeg = true;
        while (mi < sorted.size() && sorted[mi].genLine == line) {
            const Mapping& m = sorted[mi++];
            int genCol0 = m.genCol - 1;
            int srcLine0 = m.srcLine - 1;
            int srcCol0 = m.srcCol - 1;
            int si = srcIdx[m.source];
            if (!firstSeg) out.push_back(',');
            firstSeg = false;
            out += vlqEncode(genCol0 - prevGenCol);
            out += vlqEncode(si - prevSource);
            out += vlqEncode(srcLine0 - prevSrcLine);
            out += vlqEncode(srcCol0 - prevSrcCol);
            prevGenCol = genCol0;
            prevSource = si;
            prevSrcLine = srcLine0;
            prevSrcCol = srcCol0;
            if (!m.name.empty()) {
                int ni = nameIdx[m.name];
                out += vlqEncode(ni - prevName);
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
        Value glv = a.get("gen_line", 0, Value());
        Value gcv = a.get("gen_col", 1, Value());
        Value node = a.get("node", 2, Value());
        if (!glv.isInt() || !gcv.isInt())
            throw RuntimeError("TypeError: add_node(gen_line, gen_col, node, source=None, name=None)");
        if (!node.isObj())
            throw RuntimeError("TypeError: add_node 需要节点对象或位置字典");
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
        addMappingRaw(*st, (int)glv.u.i, (int)gcv.u.i, line, col, source, name);
        return Value();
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
    {
        auto* f = new FuncObj();
        f->name = "add_mapping";
        f->native = [st](VM&, CallArgs& a) -> Value {
            Value glv = a.get("gen_line", 0, Value());
            Value gcv = a.get("gen_col", 1, Value());
            Value slv = a.get("src_line", 2, Value());
            Value scv = a.get("src_col", 3, Value());
            Value sv = a.get("source", 4, Value());
            if (!glv.isInt() || !gcv.isInt() || !slv.isInt() || !scv.isInt())
                throw RuntimeError("TypeError: add_mapping(gen_line, gen_col, src_line, src_col, source, name='')");
            std::string source;
            if (!sv.isNone()) source = argStr(sv);
            if (source.empty()) source = st->defaultSource;
            std::string name;
            if (a.has("name")) name = argStr(a.get("name", -1, Value()));
            else if (a.pos.size() > 5) name = argStr(a.pos[5]);
            addMappingRaw(*st, (int)glv.u.i, (int)gcv.u.i, (int)slv.u.i, (int)scv.u.i,
                          source, name);
            return Value();
        };
        inst->setAttr(internUid("add_mapping"), Value(f));
    }
    addMethod(inst, "add_mapping0", [st](VM&, CallArgs& a) -> Value {
        Value glv = a.get("gen_line", 0, Value());
        Value gcv = a.get("gen_col", 1, Value());
        Value slv = a.get("src_line", 2, Value());
        Value scv = a.get("src_col", 3, Value());
        if (!glv.isInt() || !gcv.isInt() || !slv.isInt() || !scv.isInt())
            throw RuntimeError("TypeError: add_mapping0(gen_line0, gen_col0, src_line0, src_col0, source, name='')");
        if (glv.u.i < 0 || gcv.u.i < 0 || slv.u.i < 0 || scv.u.i < 0)
            throw RuntimeError("ValueError: add_mapping0 参数须 >= 0");
        Value sv = a.get("source", 4, Value());
        std::string source;
        if (!sv.isNone()) source = argStr(sv);
        if (source.empty()) source = st->defaultSource;
        std::string name;
        if (a.has("name")) name = argStr(a.get("name", -1, Value()));
        else if (a.pos.size() > 5) name = argStr(a.pos[5]);
        addMappingRaw(*st, (int)glv.u.i + 1, (int)gcv.u.i + 1,
                      (int)slv.u.i + 1, (int)scv.u.i + 1, source, name);
        return Value();
    });
    addMethod(inst, "add_node", [st](VM& vm, CallArgs& a) -> Value {
        return builderAddNode(vm, st, a);
    });
    addMethod(inst, "map_node", [st](VM& vm, CallArgs& a) -> Value {
        return builderAddNode(vm, st, a);
    });
    addMethod(inst, "mark", [st](VM& vm, CallArgs& a) -> Value {
        Value node = a.get("node", 0, Value());
        if (!node.isObj()) throw RuntimeError("TypeError: mark(node, source=None, name=None)");
        std::string fallback = st->defaultSource;
        if (a.has("source")) {
            Value sv = a.get("source", -1, Value());
            if (!sv.isNone()) fallback = argStr(sv);
        } else if (a.pos.size() > 1 && !a.pos[1].isNone()) {
            fallback = argStr(a.pos[1]);
        }
        std::string source;
        int line = 0, col = 0;
        nodeToPos(vm, node, line, col, source, fallback);
        std::string name;
        if (a.has("name")) {
            Value nv = a.get("name", -1, Value());
            if (!nv.isNone()) name = argStr(nv);
        } else if (a.pos.size() > 2 && !a.pos[2].isNone()) {
            name = argStr(a.pos[2]);
        }
        addMappingRaw(*st, st->curLine, st->curCol, line, col, source, name);
        return Value();
    });
    addMethod(inst, "emit", [st](VM&, CallArgs& a) -> Value {
        std::string text = a.pos.empty() ? std::string() : argStr(a.pos[0]);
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
    addMethod(inst, "emit_node", [st](VM& vm, CallArgs& a) -> Value {
        std::string text = a.pos.empty() ? std::string() : argStr(a.pos[0]);
        Value node = a.get("node", 1, Value());
        if (!node.isObj()) throw RuntimeError("TypeError: emit_node(text, node, source=None, name=None)");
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
        addMappingRaw(*st, st->curLine, st->curCol, line, col, source, name);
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
    addMethod(inst, "emit_line", [st](VM& vm, CallArgs& a) -> Value {
        std::string text = a.pos.empty() ? std::string() : argStr(a.pos[0]);
        Value node = a.get("node", 1, Value());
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
            addMappingRaw(*st, st->curLine, st->curCol, line, col, source, name);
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
    addMethod(inst, "newline", [st](VM&, CallArgs&) -> Value {
        st->code += "\n";
        st->curLine++;
        st->curCol = 1;
        return Value(0);
    });
    addMethod(inst, "code", [st](VM&, CallArgs&) -> Value {
        return Value(new StrObj(st->code));
    });
    addMethod(inst, "line", [st](VM&, CallArgs&) -> Value { return Value((int64_t)st->curLine); });
    addMethod(inst, "col", [st](VM&, CallArgs&) -> Value { return Value((int64_t)st->curCol); });
    addMethod(inst, "set_source_content", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: set_source_content(source, content)");
        std::string source = argStr(a.pos[0]);
        ensureSource(*st, source);
        if (a.pos[1].isNone()) st->sourcesContent.erase(source);
        else st->sourcesContent[source] = argStr(a.pos[1]);
        return Value(true);
    });
    addMethod(inst, "set_file", [st](VM&, CallArgs& a) -> Value {
        if (!a.pos.empty()) st->file = argStr(a.pos[0]);
        return Value(new StrObj(st->file));
    });
    addMethod(inst, "set_source_root", [st](VM&, CallArgs& a) -> Value {
        if (!a.pos.empty()) st->sourceRoot = argStr(a.pos[0]);
        return Value(new StrObj(st->sourceRoot));
    });
    addMethod(inst, "sources", [st](VM&, CallArgs&) -> Value {
        auto* l = new ListObj();
        for (auto& s : st->sourceOrder) l->items.push_back(Value(new StrObj(s)));
        return Value(l);
    });
    addMethod(inst, "names", [st](VM&, CallArgs&) -> Value {
        auto* l = new ListObj();
        for (auto& n : st->nameOrder) l->items.push_back(Value(new StrObj(n)));
        return Value(l);
    });
    addMethod(inst, "encode", [st](VM&, CallArgs&) -> Value {
        return Value(new StrObj(encodeMappings(*st)));
    });
    addMethod(inst, "mappings", [st](VM&, CallArgs&) -> Value {
        return Value(new StrObj(encodeMappings(*st)));
    });
    addMethod(inst, "to_dict", [st](VM&, CallArgs&) -> Value {
        json j = toJson(*st);
        Value d = makeDictValue();
        dictSet(d, "version", Value((int64_t)3));
        dictSet(d, "file", Value(new StrObj(st->file)));
        dictSet(d, "sourceRoot", Value(new StrObj(st->sourceRoot)));
        auto* sarr = new ListObj();
        for (auto& s : st->sourceOrder) sarr->items.push_back(Value(new StrObj(s)));
        dictSet(d, "sources", Value(sarr));
        auto* narr = new ListObj();
        for (auto& n : st->nameOrder) narr->items.push_back(Value(new StrObj(n)));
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
    addMethod(inst, "to_json", [st](VM&, CallArgs& a) -> Value {
        int indent = 0;
        if (!a.pos.empty() && a.pos[0].isInt()) indent = (int)a.pos[0].u.i;
        else if (a.has("indent")) {
            Value iv = a.get("indent", -1, Value());
            if (iv.isInt()) indent = (int)iv.u.i;
        }
        json j = toJson(*st);
        return Value(new StrObj(indent > 0 ? j.dump(indent) : j.dump()));
    });
    addMethod(inst, "save", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: save(path)");
        std::string path = argStr(a.pos[0]);
        int indent = 2;
        if (a.pos.size() > 1 && a.pos[1].isInt()) indent = (int)a.pos[1].u.i;
        json j = toJson(*st);
        std::string text = (indent > 0 ? j.dump(indent) : j.dump()) + "\n";
        if (!pkgWriteFile(path, text.data(), text.size()))
            throw RuntimeError(strfmt("OSError: 无法写入 sourcemap 文件: ", path));
        return Value(new StrObj(path));
    });
    addMethod(inst, "__len__", [st](VM&, CallArgs&) -> Value {
        return Value((int64_t)st->mappings.size());
    });
    return Value(inst);
}

// ---------------------------------------------------------------- 解码映射串
static Value decodeMappingsValue(const std::string& mappings,
                                 const std::vector<std::string>& sources,
                                 const std::vector<std::string>& names) {
    auto* out = new ListObj();
    int srcIdx = 0, origLine = 0, origCol = 0, nameIdx = 0;
    size_t pos = 0;
    int genLine = 0;
    auto decodeAt = [&](size_t& p, bool& ok) -> int64_t {
        return vlqDecodeOne(mappings, p, ok);
    };
    while (true) {
        // 当前生成行（0-based）
        int genCol = 0;
        bool lineHasSeg = false;
        while (pos < mappings.size() && mappings[pos] != ';') {
            if (mappings[pos] == ',') { pos++; continue; }
            size_t start = pos;
            // 逐段读取
            bool ok = true;
            int64_t v0 = decodeAt(pos, ok);
            if (!ok) throw RuntimeError(strfmt("ValueError: sourcemap mappings 解码失败（段起始偏移 ", start, "）"));
            genCol += (int)v0;
            std::vector<int64_t> fields;
            fields.push_back(v0);
            while (pos < mappings.size() && mappings[pos] != ',' && mappings[pos] != ';') {
                int64_t v = decodeAt(pos, ok);
                if (!ok) throw RuntimeError("ValueError: sourcemap mappings 解码失败（VLQ 截断）");
                fields.push_back(v);
            }
            auto* d = new DictObj();
            dictSet(Value::acquire(d), "gen_line", Value((int64_t)genLine + 1));
            dictSet(Value::acquire(d), "gen_col", Value((int64_t)genCol + 1));
            if (fields.size() >= 4) {
                srcIdx += (int)fields[1];
                origLine += (int)fields[2];
                origCol += (int)fields[3];
                dictSet(Value::acquire(d), "src_line", Value((int64_t)origLine + 1));
                dictSet(Value::acquire(d), "src_col", Value((int64_t)origCol + 1));
                if (srcIdx >= 0 && srcIdx < (int)sources.size())
                    dictSet(Value::acquire(d), "source", Value(new StrObj(sources[srcIdx])));
                else dictSet(Value::acquire(d), "source", Value());
                if (fields.size() >= 5) {
                    nameIdx += (int)fields[4];
                    if (nameIdx >= 0 && nameIdx < (int)names.size())
                        dictSet(Value::acquire(d), "name", Value(new StrObj(names[nameIdx])));
                    else dictSet(Value::acquire(d), "name", Value());
                } else dictSet(Value::acquire(d), "name", Value());
            } else {
                dictSet(Value::acquire(d), "src_line", Value((int64_t)-1));
                dictSet(Value::acquire(d), "src_col", Value((int64_t)-1));
                dictSet(Value::acquire(d), "source", Value());
                dictSet(Value::acquire(d), "name", Value());
            }
            out->items.push_back(Value(d));
            lineHasSeg = true;
            if (pos < mappings.size() && mappings[pos] == ',') pos++;
        }
        (void)lineHasSeg;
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
        std::string s = argStr(a.pos[0]);
        size_t i = 0;
        bool ok = true;
        int64_t v = vlqDecodeOne(s, i, ok);
        if (!ok || i != s.size())
            throw RuntimeError("ValueError: vlq_decode 输入非法或有多余字符");
        return Value(v);
    });
    vm.registerBuiltinInModule(m, "decode_mappings", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: decode_mappings(mappings, sources=[], names=[])");
        std::string mappings = argStr(a.pos[0]);
        std::vector<std::string> sources, names;
        auto readList = [&](const Value& v, std::vector<std::string>& out) {
            if (v.isNone()) return;
            if (v.isObj() && (v.u.obj->type == ObjType::List || v.u.obj->type == ObjType::Tuple)) {
                const auto& items = v.u.obj->type == ObjType::List
                                        ? v.as<ListObj>()->items
                                        : v.as<TupleObj>()->items;
                for (auto& it : items) out.push_back(argStr(it));
            }
        };
        Value sv = a.get("sources", 1, Value());
        Value nv = a.get("names", 2, Value());
        readList(sv, sources);
        readList(nv, names);
        return decodeMappingsValue(mappings, sources, names);
    });

    return m;
}

}  // namespace lax
