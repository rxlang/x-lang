// buildgraphmod.cpp - 增量构建 DAG 的 stdlib API（愿望清单 4.5）
// ---------------------------------------------------------------------------
// 把 vjs_graph.x 那套 .vjs-graph.json / 拓扑排序 / 摘要传播 / 产物回收 收编为内建：
//   · Graph：声明节点（inputs 文件 / outputs 文件 / deps 上游节点 / stamp / meta），
//     自动拓扑排序（环路报错并给出环路径），节点指纹沿依赖向上传播
//   · Ledger：JSON 账本（version/build_id/nodes），原子落盘（tmp + rename）
//   · Plan：对比指纹与账本给出 dirty/clean 列表及每节点原因
//   · build(executor)：按拓扑顺序只执行脏节点，校验产出文件，逐步更新账本
//   · prune / clean：回收已删除节点或旧输出清单的产物文件
//   · 指纹口径与 XECCH 一致：文件 = 秒级 mtime + size（pkgFileStat），
//     编译器升级用同一个 build_id（xen 可执行文件 mtime+size）整体失效
// 同时以 `buildgraph` 与 `incremental` 两个模块名导出（同一实现）。
#include "vm.h"
#include "obj.h"
#include "pkg.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <unistd.h>

namespace lax {

namespace {

using json = nlohmann::json;

static const char* kDefaultLedger = ".xen-build.json";

// ---------------------------------------------------------------- 基础工具
static std::string argStr(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Str ? v.as<StrObj>()->s : strValue(v);
}

static std::vector<std::string> toStrList(const Value& v, const char* what,
                                          Value* listOut = nullptr) {
    std::vector<std::string> out;
    if (v.isNone()) {
        if (listOut) *listOut = Value(new ListObj());
        return out;
    }
    if (v.isObj()) {
        ObjType t = v.u.obj->type;
        if (t == ObjType::Str) {
            out.push_back(v.as<StrObj>()->s);
            if (listOut) {
                auto* l = new ListObj();
                l->items.push_back(v);
                *listOut = Value(l);
            }
            return out;
        }
        if (t == ObjType::List || t == ObjType::Tuple) {
            const auto& items = t == ObjType::List ? v.as<ListObj>()->items
                                                   : v.as<TupleObj>()->items;
            out.reserve(items.size());
            // 已经是纯字符串 List 时直接共享该 ListObj（只读字段），
            // 省去重新建表和逐项 incref；否则用临时 unique_ptr 防异常泄漏。
            if (listOut && t == ObjType::List) {
                bool allStr = true;
                for (auto& it : items) {
                    if (!(it.isObj() && it.u.obj->type == ObjType::Str)) {
                        allStr = false;
                        break;
                    }
                }
                if (allStr) {
                    for (auto& it : items) out.push_back(it.as<StrObj>()->s);
                    *listOut = v;
                    return out;
                }
            }
            std::unique_ptr<ListObj> lst(listOut ? new ListObj() : nullptr);
            if (lst) lst->items.reserve(items.size());
            for (auto& it : items) {
                if (it.isObj() && it.u.obj->type == ObjType::Str) {
                    out.push_back(it.as<StrObj>()->s);
                    if (lst) lst->items.push_back(it);
                } else {
                    std::string str = argStr(it);
                    out.push_back(str);
                    if (lst) lst->items.push_back(Value(new StrObj(std::move(str))));
                }
            }
            if (listOut) *listOut = Value(lst.release());
            return out;
        }
    }
    throw RuntimeError(strfmt("TypeError: ", what, " 须为字符串或字符串列表"));
}

static Value sharedEmptyStr() {
    static Value* v = new Value(new StrObj(""));
    return *v;
}

static Value strListValue(const std::vector<std::string>& v) {
    auto* l = new ListObj();
    for (auto& s : v) l->items.push_back(Value(new StrObj(s)));
    return Value(l);
}

static Value makeDictValue() { return Value(new DictObj()); }

static void dictSet(const Value& d, const std::string& k, const Value& v) {
    d.as<DictObj>()->set(Value(new StrObj(k)), v);
}

static std::string dirNameOf(const std::string& path) {
    auto pos = path.find_last_of('/');
    if (pos == std::string::npos) return ".";
    if (pos == 0) return "/";
    return path.substr(0, pos);
}

static std::string pathJoinOf(const std::string& a, const std::string& b) {
    if (a.empty() || a == ".") return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

static std::string canonicalValue(const Value& v, int depth = 0) {
    if (depth > 32) return "…";
    if (v.isNone()) return "n";
    if (v.isBool()) return v.u.b ? "b:1" : "b:0";
    if (v.isInt()) return "i:" + std::to_string(v.u.i);
    if (v.isFloat()) {
        char buf[64];
        snprintf(buf, sizeof buf, "f:%.17g", v.u.d);
        return std::string(buf);
    }
    if (!v.isObj()) return "?";
    ObjType t = v.u.obj->type;
    if (t == ObjType::Str) {
        const auto& s = v.as<StrObj>()->s;
        return "s:" + std::to_string(s.size()) + ":" + s;
    }
    if (t == ObjType::List || t == ObjType::Tuple) {
        const auto& items = t == ObjType::List ? v.as<ListObj>()->items
                                               : v.as<TupleObj>()->items;
        std::string out = t == ObjType::List ? "l:[" : "t:[";
        for (size_t i = 0; i < items.size(); i++) {
            if (i) out += ",";
            out += canonicalValue(items[i], depth + 1);
        }
        out += "]";
        return out;
    }
    if (t == ObjType::Dict) {
        std::vector<std::pair<std::string, std::string>> kvs;
        for (auto& [k, val] : v.as<DictObj>()->entries)
            kvs.push_back({canonicalValue(k, depth + 1), canonicalValue(val, depth + 1)});
        std::sort(kvs.begin(), kvs.end());
        std::string out = "d:{";
        for (size_t i = 0; i < kvs.size(); i++) {
            if (i) out += ",";
            out += kvs[i].first + "=" + kvs[i].second;
        }
        out += "}";
        return out;
    }
    if (t == ObjType::Set) {
        std::vector<std::string> items;
        for (auto& it : v.as<SetObj>()->items)
            items.push_back(canonicalValue(it, depth + 1));
        std::sort(items.begin(), items.end());
        std::string out = "set:{";
        for (size_t i = 0; i < items.size(); i++) {
            if (i) out += ",";
            out += items[i];
        }
        out += "}";
        return out;
    }
    return "o:" + std::to_string((int)t);
}

// 与 XECCH 一致的文件指纹记录：存在 → F|path|mtime|size；缺失 → M|path
static std::string fileRecStr(const std::string& path) {
    int64_t mt = 0;
    uint64_t sz = 0;
    if (!pkgFileStat(path, mt, sz)) return "M|" + path;
    return "F|" + path + "|" + std::to_string(mt) + "|" + std::to_string(sz);
}

// ---------------------------------------------------------------- 数据结构
struct NodeDef {
    std::string id;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    std::vector<std::string> deps;
    std::string stamp;
    Value meta;
    Value action;
    int order = 0;
    // 与上面平行、可直接暴露给 Node 包装的只读字符串值（复用调用方已创建的 StrObj）
    Value idVal;
    Value stampVal;
    // 只读列表字段对应的 ListObj 缓存：makeNode 直接引用，不再每节点新建 3 个列表
    Value inputsList, outputsList, depsList;
};

struct GraphState {
    std::string name = "graph";
    std::vector<std::shared_ptr<NodeDef>> nodes;
    std::unordered_map<std::string, std::shared_ptr<NodeDef>> byId;
    GraphState() {
        byId.reserve(16);
    }
};

struct OutputRec {
    std::string path;
    bool exists = false;
    int64_t mtime = 0;
    uint64_t size = 0;
};

struct LedgerEntry {
    std::string fingerprint;
    std::string stamp;
    std::vector<OutputRec> outputs;
};

struct LedgerState {
    std::string path;
    std::string buildId;
    std::map<std::string, LedgerEntry> entries;
    bool loaded = false;
};

struct PlanState {
    std::vector<std::string> order;
    std::vector<std::string> dirty;
    std::vector<std::string> clean;
    std::map<std::string, std::string> reasons;
    std::string buildId;
    bool upToDate = false;
};

struct BuildResultState {
    std::vector<std::string> built;
    std::vector<std::string> skipped;
    std::shared_ptr<PlanState> plan;
};

// ---------------------------------------------------------------- 标记属性
static uint32_t graphMarkerUid() {
    static const uint32_t u = LAX_UID("__bggraph__");
    return u;
}
static uint32_t nodeMarkerUid() {
    static const uint32_t u = LAX_UID("__bgnode__");
    return u;
}
static uint32_t planMarkerUid() {
    static const uint32_t u = LAX_UID("__bgplan__");
    return u;
}
static uint32_t ledgerMarkerUid() {
    static const uint32_t u = LAX_UID("__bgledger__");
    return u;
}
static uint32_t resultMarkerUid() {
    static const uint32_t u = LAX_UID("__bgresult__");
    return u;
}

template <typename T>
static std::shared_ptr<T> getData(const Value& v, uint32_t uid) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    auto* inst = v.as<InstanceObj>();
    if (inst->nativeData) return std::static_pointer_cast<T>(inst->nativeData);
    // 兼容旧式标记属性（外部手工构造的包装）
    Value* a = inst->attr(uid);
    if (!a || !a->isObj() || a->u.obj->type != ObjType::Func) return nullptr;
    auto* f = a->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<T>(f->data);
}

static void attachData(InstanceObj* inst, const char* /*name*/, uint32_t /*uid*/,
                       const std::shared_ptr<void>& data) {
    // 直接挂在实例的 nativeData 上：省掉每节点一个 dummy FuncObj 的分配与析构。
    inst->nativeData = data;
}

// ---------------------------------------------------------------- 类对象
static ClassObj* makeClass(const char* name) {
    auto* c = new ClassObj();
    c->name = name;
    c->isBuiltin = false;
    return c;
}
static ClassObj* graphClass();
static ClassObj* nodeClass() {
    static ClassObj* c = [] {
        auto* x = makeClass("Node");
        auto* f = new FuncObj();
        f->name = "__repr__";
        f->native = [](VM&, CallArgs& a) -> Value {
            auto nd = a.pos.empty() ? nullptr
                                    : getData<NodeDef>(a.pos[0], nodeMarkerUid());
            if (!nd) return Value(new StrObj("<Node ?>"));
            return Value(new StrObj(strfmt("<Node ", nd->id, ">")));
        };
        x->methods[LAX_UID("__repr__")] = Value(f);
        return x;
    }();
    return c;
}
static ClassObj* planClass() {
    static ClassObj* c = makeClass("Plan");
    return c;
}
static ClassObj* ledgerClass() {
    static ClassObj* c = makeClass("Ledger");
    return c;
}
static ClassObj* resultClass() {
    static ClassObj* c = makeClass("BuildResult");
    return c;
}

static void addMethod(InstanceObj* inst, const char* name, NativeFunction fn) {
    auto* f = new FuncObj();
    f->name = name;
    f->native = std::move(fn);
    inst->setAttr(internUid(name), Value(f));
}

// ---------------------------------------------------------------- 包装对象
static Shape* nodeWrapperShape() {
    static Shape* sh = [] {
        InstanceObj tmp;
        tmp.setClass(nodeClass());
        tmp.setAttr(LAX_UID("id"), Value());
        tmp.setAttr(LAX_UID("inputs"), Value());
        tmp.setAttr(LAX_UID("outputs"), Value());
        tmp.setAttr(LAX_UID("deps"), Value());
        tmp.setAttr(LAX_UID("stamp"), Value());
        tmp.setAttr(LAX_UID("meta"), Value());
        tmp.setAttr(LAX_UID("action"), Value());
        return tmp.shape;   // Shape 由全局形状表持有，进程内不变
    }();
    return sh;
}

static Value makeNode(const std::shared_ptr<NodeDef>& nd) {
    auto* inst = new InstanceObj();
    inst->setClass(nodeClass());
    // 所有 Node 包装对象字段集合与顺序完全相同：直接铺最终 shape 和 4 个槽，
    // 不再逐个 setAttr（省掉 4 次 shapeSlotOf + 4 次 shapeAddField 与中间 shape 链查找）。
    inst->shape = nodeWrapperShape();
    inst->nativeData = nd;
    inst->slots.reserve(7);
    inst->slots.push_back(nd->idVal.isNone() ? Value(new StrObj(nd->id)) : nd->idVal);
    inst->slots.push_back(nd->inputsList);
    inst->slots.push_back(nd->outputsList);
    inst->slots.push_back(nd->depsList);
    inst->slots.push_back(nd->stampVal.isNone() ? (nd->stamp.empty() ? sharedEmptyStr()
                                                                    : Value(new StrObj(nd->stamp)))
                                                : nd->stampVal);
    inst->slots.push_back(nd->meta);
    inst->slots.push_back(nd->action);
    return Value(inst);
}

static Value makePlanValue(const std::shared_ptr<PlanState>& ps) {
    auto* inst = new InstanceObj();
    inst->setClass(planClass());
    attachData(inst, "__bgplan__", planMarkerUid(), ps);
    inst->setAttr(LAX_UID("dirty"), strListValue(ps->dirty));
    inst->setAttr(LAX_UID("clean"), strListValue(ps->clean));
    inst->setAttr(LAX_UID("order"), strListValue(ps->order));
    Value reasons = makeDictValue();
    for (auto& [id, r] : ps->reasons)
        dictSet(reasons, id, Value(new StrObj(r)));
    inst->setAttr(LAX_UID("reasons"), reasons);
    inst->setAttr(LAX_UID("build_id"), Value(new StrObj(ps->buildId)));
    inst->setAttr(LAX_UID("up_to_date"), Value(ps->upToDate));
    inst->setAttr(LAX_UID("has_dirty"), Value(!ps->dirty.empty()));
    addMethod(inst, "is_dirty", [ps](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value(false);
        return Value(ps->reasons.count(argStr(a.pos[0])) > 0);
    });
    addMethod(inst, "is_clean", [ps](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value(false);
        std::string id = argStr(a.pos[0]);
        if (ps->reasons.count(id)) return Value(false);
        for (auto& c : ps->clean) if (c == id) return Value(true);
        return Value(false);
    });
    addMethod(inst, "reason", [ps](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value();
        auto it = ps->reasons.find(argStr(a.pos[0]));
        if (it == ps->reasons.end()) return Value();
        return Value(new StrObj(it->second));
    });
    addMethod(inst, "to_dict", [ps](VM&, CallArgs&) -> Value {
        Value d = makeDictValue();
        dictSet(d, "dirty", strListValue(ps->dirty));
        dictSet(d, "clean", strListValue(ps->clean));
        dictSet(d, "order", strListValue(ps->order));
        Value rs = makeDictValue();
        for (auto& [id, r] : ps->reasons) dictSet(rs, id, Value(new StrObj(r)));
        dictSet(d, "reasons", rs);
        dictSet(d, "build_id", Value(new StrObj(ps->buildId)));
        dictSet(d, "up_to_date", Value(ps->upToDate));
        return d;
    });
    addMethod(inst, "__len__", [ps](VM&, CallArgs&) -> Value {
        return Value((int64_t)ps->dirty.size());
    });
    addMethod(inst, "__iter__", [ps](VM& vm, CallArgs&) -> Value {
        return makeIterator(vm, strListValue(ps->dirty));
    });
    return Value(inst);
}

static Value makeLedgerValue(const std::shared_ptr<LedgerState>& ls);

static Value makeResultValue(const std::shared_ptr<BuildResultState>& rs) {
    auto* inst = new InstanceObj();
    inst->setClass(resultClass());
    attachData(inst, "__bgresult__", resultMarkerUid(), rs);
    inst->setAttr(LAX_UID("built"), strListValue(rs->built));
    inst->setAttr(LAX_UID("skipped"), strListValue(rs->skipped));
    inst->setAttr(LAX_UID("up_to_date"), Value(rs->built.empty()));
    inst->setAttr(LAX_UID("plan"), makePlanValue(rs->plan));
    addMethod(inst, "__len__", [rs](VM&, CallArgs&) -> Value {
        return Value((int64_t)rs->built.size());
    });
    addMethod(inst, "__iter__", [rs](VM& vm, CallArgs&) -> Value {
        return makeIterator(vm, strListValue(rs->built));
    });
    addMethod(inst, "to_dict", [rs](VM&, CallArgs&) -> Value {
        Value d = makeDictValue();
        dictSet(d, "built", strListValue(rs->built));
        dictSet(d, "skipped", strListValue(rs->skipped));
        dictSet(d, "up_to_date", Value(rs->built.empty()));
        return d;
    });
    return Value(inst);
}

// ---------------------------------------------------------------- 账本 JSON
static json ledgerToJson(const LedgerState& ls) {
    json j;
    j["version"] = 1;
    j["build_id"] = ls.buildId;
    json nodes = json::object();
    for (auto& [id, e] : ls.entries) {
        json je;
        je["fingerprint"] = e.fingerprint;
        je["stamp"] = e.stamp;
        json outs = json::array();
        for (auto& o : e.outputs) {
            json jo;
            jo["path"] = o.path;
            jo["exists"] = o.exists;
            jo["mtime"] = o.mtime;
            jo["size"] = o.size;
            outs.push_back(jo);
        }
        je["outputs"] = outs;
        nodes[id] = je;
    }
    j["nodes"] = nodes;
    return j;
}

static void ensureLedgerLoaded(LedgerState& ls) {
    if (ls.loaded) return;
    ls.loaded = true;
    ls.buildId = pkgBuildId();
    ls.entries.clear();
    if (ls.path.empty()) return;
    std::vector<uint8_t> raw;
    if (!pkgReadFile(ls.path, raw)) return;
    try {
        json j = json::parse(std::string(raw.begin(), raw.end()));
        if (!j.is_object()) return;
        if (!j.contains("version") || !j["version"].is_number_integer()) return;
        if (j["version"].get<int64_t>() != 1) return;   // 旧版账本按空处理
        if (j.contains("build_id") && j["build_id"].is_string())
            ls.buildId = j["build_id"].get<std::string>();
        if (j.contains("nodes") && j["nodes"].is_object()) {
            for (auto it = j["nodes"].begin(); it != j["nodes"].end(); ++it) {
                if (!it.value().is_object()) continue;
                const json& je = it.value();
                LedgerEntry e;
                if (je.contains("fingerprint") && je["fingerprint"].is_string())
                    e.fingerprint = je["fingerprint"].get<std::string>();
                if (je.contains("stamp") && je["stamp"].is_string())
                    e.stamp = je["stamp"].get<std::string>();
                if (je.contains("outputs") && je["outputs"].is_array()) {
                    for (auto& jo : je["outputs"]) {
                        if (!jo.is_object()) continue;
                        OutputRec o;
                        if (jo.contains("path") && jo["path"].is_string())
                            o.path = jo["path"].get<std::string>();
                        if (jo.contains("exists") && jo["exists"].is_boolean())
                            o.exists = jo["exists"].get<bool>();
                        if (jo.contains("mtime") && jo["mtime"].is_number())
                            o.mtime = jo["mtime"].get<int64_t>();
                        if (jo.contains("size") && jo["size"].is_number())
                            o.size = (uint64_t)jo["size"].get<int64_t>();
                        e.outputs.push_back(o);
                    }
                }
                ls.entries[it.key()] = e;
            }
        }
    } catch (std::exception& ex) {
        throw RuntimeError(strfmt("ValueError: 构建账本损坏: ", ls.path, ": ", ex.what()));
    }
}

static void saveLedger(LedgerState& ls) {
    if (ls.path.empty()) return;
    std::string dir = dirNameOf(ls.path);
    if (!dir.empty() && dir != ".") pkgMkdirs(dir);
    std::string text = ledgerToJson(ls).dump(2) + "\n";
    std::string tmp = ls.path + ".tmp." + std::to_string((long)getpid());
    if (!pkgWriteFile(tmp, text.data(), text.size()))
        throw RuntimeError(strfmt("OSError: 无法写入构建账本: ", tmp));
    if (std::rename(tmp.c_str(), ls.path.c_str()) != 0) {
        pkgWriteFile(ls.path, text.data(), text.size());
        std::remove(tmp.c_str());
    }
}

static std::shared_ptr<LedgerState> resolveLedger(const Value& v) {
    if (v.isObj() && v.u.obj->type == ObjType::Instance) {
        if (auto ls = getData<LedgerState>(v, ledgerMarkerUid())) return ls;
    }
    std::string path = kDefaultLedger;
    if (v.isObj() && v.u.obj->type == ObjType::Str) path = v.as<StrObj>()->s;
    else if (!v.isNone())
        throw RuntimeError("TypeError: ledger 须为路径字符串或 Ledger 对象");
    auto ls = std::make_shared<LedgerState>();
    ls->path = path;
    return ls;
}

static Value makeLedgerValue(const std::shared_ptr<LedgerState>& ls) {
    auto* inst = new InstanceObj();
    inst->setClass(ledgerClass());
    attachData(inst, "__bgledger__", ledgerMarkerUid(), ls);
    inst->setAttr(LAX_UID("path"), Value(new StrObj(ls->path)));
    addMethod(inst, "load", [ls](VM&, CallArgs&) -> Value {
        ls->loaded = false;
        ensureLedgerLoaded(*ls);
        return Value(true);
    });
    addMethod(inst, "save", [ls](VM&, CallArgs&) -> Value {
        ensureLedgerLoaded(*ls);
        saveLedger(*ls);
        return Value(true);
    });
    addMethod(inst, "get", [ls](VM&, CallArgs& a) -> Value {
        ensureLedgerLoaded(*ls);
        if (a.pos.empty()) return Value();
        auto it = ls->entries.find(argStr(a.pos[0]));
        if (it == ls->entries.end()) return Value();
        Value d = makeDictValue();
        dictSet(d, "fingerprint", Value(new StrObj(it->second.fingerprint)));
        dictSet(d, "stamp", Value(new StrObj(it->second.stamp)));
        auto* outs = new ListObj();
        for (auto& o : it->second.outputs) outs->items.push_back(Value(new StrObj(o.path)));
        dictSet(d, "outputs", Value(outs));
        return d;
    });
    addMethod(inst, "entries", [ls](VM&, CallArgs&) -> Value {
        ensureLedgerLoaded(*ls);
        Value d = makeDictValue();
        for (auto& [id, e] : ls->entries) {
            Value je = makeDictValue();
            dictSet(je, "fingerprint", Value(new StrObj(e.fingerprint)));
            dictSet(je, "stamp", Value(new StrObj(e.stamp)));
            auto* outs = new ListObj();
            for (auto& o : e.outputs) outs->items.push_back(Value(new StrObj(o.path)));
            dictSet(je, "outputs", Value(outs));
            dictSet(d, id, je);
        }
        return d;
    });
    addMethod(inst, "remove", [ls](VM&, CallArgs& a) -> Value {
        ensureLedgerLoaded(*ls);
        if (a.pos.empty()) return Value(false);
        bool removed = ls->entries.erase(argStr(a.pos[0])) > 0;
        if (removed && !ls->path.empty()) saveLedger(*ls);
        return Value(removed);
    });
    addMethod(inst, "clear", [ls](VM&, CallArgs&) -> Value {
        ensureLedgerLoaded(*ls);
        ls->entries.clear();
        if (!ls->path.empty()) saveLedger(*ls);
        return Value(true);
    });
    addMethod(inst, "build_id", [ls](VM&, CallArgs&) -> Value {
        ensureLedgerLoaded(*ls);
        return Value(new StrObj(ls->buildId));
    });
    addMethod(inst, "__len__", [ls](VM&, CallArgs&) -> Value {
        ensureLedgerLoaded(*ls);
        return Value((int64_t)ls->entries.size());
    });
    addMethod(inst, "__iter__", [ls](VM& vm, CallArgs&) -> Value {
        ensureLedgerLoaded(*ls);
        std::vector<std::string> ids;
        for (auto& [id, e] : ls->entries) ids.push_back(id);
        return makeIterator(vm, strListValue(ids));
    });
    return Value(inst);
}

// ---------------------------------------------------------------- 拓扑与指纹
static std::vector<std::string> topoSort(const std::shared_ptr<GraphState>& g,
                                         const std::vector<std::string>& targets) {
    const size_t n = g->nodes.size();
    // 预先一次性把依赖 id 解析成节点下标（替代原先每个节点每轮 3 次字符串哈希查找）。
    // 缺失依赖的错误消息与原实现完全一致：在 targets 为空时按节点顺序报首个未知依赖；
    // targets 非空时保持先解析目标再沿依赖闭包检查的顺序。
    std::vector<std::vector<int>> depIdx(n);
    std::vector<char> inScope(n, 0);
    if (targets.empty()) {
        std::fill(inScope.begin(), inScope.end(), 1);
        depIdx.reserve(n);
        for (size_t i = 0; i < n; i++) {
            const NodeDef& nd = *g->nodes[i];
            auto& vec = depIdx[i];
            vec.reserve(nd.deps.size());
            for (auto& d : nd.deps) {
                auto dit = g->byId.find(d);
                if (dit == g->byId.end())
                    throw RuntimeError(strfmt("ValueError: 节点 '", nd.id,
                                              "' 依赖未知节点 '", d, "'"));
                vec.push_back(dit->second->order);
            }
        }
    } else {
        std::vector<int> stack;
        stack.reserve(targets.size());
        for (auto& t : targets) {
            auto it = g->byId.find(t);
            if (it == g->byId.end())
                throw RuntimeError(strfmt("ValueError: 目标节点不存在: '", t, "'"));
            stack.push_back(it->second->order);
        }
        while (!stack.empty()) {
            int i = stack.back();
            stack.pop_back();
            if (inScope[i]) continue;
            inScope[i] = 1;
            const NodeDef& nd = *g->nodes[i];
            for (auto& d : nd.deps) {
                auto dit = g->byId.find(d);
                if (dit == g->byId.end())
                    throw RuntimeError(strfmt("ValueError: 节点 '", nd.id,
                                              "' 依赖未知节点 '", d, "'"));
                stack.push_back(dit->second->order);
            }
        }
        // 为闭包内节点解析一次依赖下标
        for (size_t i = 0; i < n; i++) {
            if (!inScope[i]) continue;
            const NodeDef& nd = *g->nodes[i];
            auto& vec = depIdx[i];
            vec.reserve(nd.deps.size());
            for (auto& d : nd.deps) {
                auto dit = g->byId.find(d);
                if (dit == g->byId.end()) continue;   // 上面闭包已检查并抛错
                vec.push_back(dit->second->order);
            }
        }
    }
    std::vector<int> indeg(n, 0);
    std::vector<int> head(n, -1);
    std::vector<int> to;
    std::vector<int> nxt;
    size_t edgeCount = 0;
    for (size_t i = 0; i < n; i++)
        if (inScope[i]) edgeCount += depIdx[i].size();
    to.reserve(edgeCount);
    nxt.reserve(edgeCount);
    for (size_t id = 0; id < n; id++) {
        if (!inScope[id]) continue;
        for (int dep : depIdx[id]) {
            if (!inScope[dep]) continue;
            int ei = (int)to.size();
            to.push_back((int)id);
            nxt.push_back(head[dep]);
            head[dep] = ei;
            indeg[id]++;
        }
    }
    std::priority_queue<int, std::vector<int>, std::greater<int>> pq;
    for (size_t id = 0; id < n; id++)
        if (inScope[id] && indeg[id] == 0) pq.push((int)id);
    std::vector<int> outIdx;
    outIdx.reserve(n);
    while (!pq.empty()) {
        int id = pq.top();
        pq.pop();
        outIdx.push_back(id);
        for (int e = head[id]; e != -1; e = nxt[e]) {
            int nxtNode = to[e];
            if (--indeg[nxtNode] == 0) pq.push(nxtNode);
        }
    }
    size_t scopeCount = 0;
    for (size_t i = 0; i < n; i++) scopeCount += inScope[i] ? 1 : 0;
    if (outIdx.size() != scopeCount) {
        std::vector<int> rem;
        for (size_t i = 0; i < n; i++)
            if (inScope[i] && indeg[i] > 0) rem.push_back((int)i);
        std::string cycle;
        std::vector<int> color(n, 0);
        std::vector<int> path;
        std::function<bool(int)> dfs = [&](int id) -> bool {
            color[id] = 1;
            path.push_back(id);
            for (int dep : depIdx[id]) {
                if (!inScope[dep]) continue;
                if (color[dep] == 0) {
                    if (dfs(dep)) return true;
                } else if (color[dep] == 1) {
                    auto it = std::find(path.begin(), path.end(), dep);
                    std::vector<int> cyc(it, path.end());
                    cyc.push_back(dep);
                    for (size_t i = 0; i < cyc.size(); i++) {
                        if (i) cycle += " -> ";
                        cycle += g->nodes[cyc[i]]->id;
                    }
                    return true;
                }
            }
            path.pop_back();
            color[id] = 2;
            return false;
        };
        for (int id : rem) {
            if (color[id] == 0 && dfs(id)) break;
        }
        if (cycle.empty()) {
            for (size_t i = 0; i < rem.size(); i++) {
                if (i) cycle += ", ";
                cycle += g->nodes[rem[i]]->id;
            }
        }
        throw RuntimeError(strfmt("ValueError: 检测到循环依赖: ", cycle));
    }
    std::vector<std::string> out;
    out.reserve(outIdx.size());
    for (int i : outIdx) out.push_back(g->nodes[i]->id);
    return out;
}

static std::string computeNodeFp(const std::shared_ptr<GraphState>& g, const std::string& id,
                                 std::map<std::string, std::string>& memo,
                                 std::set<std::string>& visiting) {
    auto mit = memo.find(id);
    if (mit != memo.end()) return mit->second;
    auto nit = g->byId.find(id);
    if (nit == g->byId.end())
        throw RuntimeError(strfmt("ValueError: 未知节点 '", id, "'"));
    if (!visiting.insert(id).second)
        throw RuntimeError(strfmt("ValueError: 检测到循环依赖，涉及节点 '", id, "'"));
    const NodeDef& nd = *nit->second;
    std::string text = "buildgraph-fp-1\n";
    text += "id=" + nd.id + "\n";
    text += "stamp=" + nd.stamp + "\n";
    // action 身份：字符串直接入指纹；可调用对象只记 callable（逻辑变化请用 stamp 版本号）
    if (nd.action.isNone()) text += "action=;\n";
    else if (nd.action.isObj() && nd.action.u.obj->type == ObjType::Str)
        text += "action=" + nd.action.as<StrObj>()->s + ";\n";
    else text += "action=callable;\n";
    {
        auto outs = nd.outputs;
        std::sort(outs.begin(), outs.end());
        outs.erase(std::unique(outs.begin(), outs.end()), outs.end());
        text += "outputs=";
        for (auto& o : outs) text += o + "|";
        text += "\n";
    }
    {
        auto ins = nd.inputs;
        std::sort(ins.begin(), ins.end());
        ins.erase(std::unique(ins.begin(), ins.end()), ins.end());
        text += "inputs=";
        for (auto& in : ins) text += fileRecStr(in) + "|";
        text += "\n";
    }
    text += "meta=" + canonicalValue(nd.meta) + "\n";
    {
        auto deps = nd.deps;
        std::sort(deps.begin(), deps.end());
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        text += "deps=";
        for (auto& d : deps)
            text += d + ":" + computeNodeFp(g, d, memo, visiting) + "|";
        text += "\n";
    }
    visiting.erase(id);
    std::string fp = pkgSha256Hex(text);
    memo[id] = fp;
    return fp;
}

static std::string nodeFpFresh(const std::shared_ptr<GraphState>& g, const std::string& id) {
    std::map<std::string, std::string> memo;
    std::set<std::string> visiting;
    return computeNodeFp(g, id, memo, visiting);
}

// ---------------------------------------------------------------- plan / build
static std::shared_ptr<PlanState> computePlan(const std::shared_ptr<GraphState>& g,
                                              const std::shared_ptr<LedgerState>& ls,
                                              bool force,
                                              const std::vector<std::string>& targets) {
    ensureLedgerLoaded(*ls);
    auto ps = std::make_shared<PlanState>();
    ps->buildId = pkgBuildId();
    ps->order = topoSort(g, targets);
    std::map<std::string, std::string> memo;
    std::set<std::string> visiting;
    std::map<std::string, std::string> fps;
    for (auto& id : ps->order) fps[id] = computeNodeFp(g, id, memo, visiting);
    bool buildChanged = ls->buildId != ps->buildId;
    std::set<std::string> dirtySet;
    for (auto& id : ps->order) {
        const NodeDef& nd = *g->byId[id];
        auto it = ls->entries.find(id);
        std::string reason;
        if (force) {
            reason = "forced";
        } else if (it == ls->entries.end()) {
            reason = "no_record";
        } else if (buildChanged) {
            reason = "build_id_changed";
        } else {
            bool missingOut = false;
            for (auto& op : nd.outputs) {
                int64_t mt = 0;
                uint64_t sz = 0;
                if (!pkgFileStat(op, mt, sz)) {
                    missingOut = true;
                    break;
                }
            }
            if (missingOut) {
                reason = "missing_output";
            } else if (it->second.fingerprint != fps[id]) {
                reason = "fingerprint_changed";
            } else {
                for (auto& d : nd.deps) {
                    if (dirtySet.count(d)) {
                        reason = "dependency_dirty";
                        break;
                    }
                }
            }
        }
        if (!reason.empty()) {
            dirtySet.insert(id);
            ps->dirty.push_back(id);
            ps->reasons[id] = reason;
        } else {
            ps->clean.push_back(id);
        }
    }
    ps->upToDate = ps->dirty.empty();
    return ps;
}

static Value doPlan(const std::shared_ptr<GraphState>& gs, CallArgs& a, int ledgerPos,
                    int forcePos, int targetsPos) {
    Value ledgerV = a.get("ledger", ledgerPos, Value());
    bool force = truthy(a.get("force", forcePos, Value(false)));
    Value targetsV = a.get("targets", targetsPos, Value());
    auto targets = toStrList(targetsV, "targets");
    auto ls = resolveLedger(ledgerV);
    return makePlanValue(computePlan(gs, ls, force, targets));
}

static Value doBuild(VM& vm, const std::shared_ptr<GraphState>& gs, CallArgs& a,
                     int execPos, int ledgerPos, int forcePos, int targetsPos, int verifyPos) {
    Value executor = a.get("executor", execPos, Value());
    Value ledgerV = a.get("ledger", ledgerPos, Value());
    bool force = truthy(a.get("force", forcePos, Value(false)));
    Value targetsV = a.get("targets", targetsPos, Value());
    bool verify = truthy(a.get("verify", verifyPos, Value(true)));
    auto targets = toStrList(targetsV, "targets");
    auto ls = resolveLedger(ledgerV);
    auto ps = computePlan(gs, ls, force, targets);
    auto rs = std::make_shared<BuildResultState>();
    rs->plan = ps;
    for (auto& id : ps->order) {
        if (!ps->reasons.count(id)) {
            rs->skipped.push_back(id);
            continue;
        }
        auto nd = gs->byId[id];
        Value nodeVal = makeNode(nd);
        // 执行器：callable(node) 或带 build(node) 方法的对象；缺省用节点 action
        if (!executor.isNone()) {
            bool called = false;
            if (executor.isObj() && executor.u.obj->type == ObjType::Instance) {
                Value bm;
                if (loadAttr(vm, executor, "build", bm)) {
                    CallArgs ca;
                    ca.pos.push_back(nodeVal);
                    vm.callValue(bm, ca);
                    called = true;
                }
            }
            if (!called) {
                CallArgs ca;
                ca.pos.push_back(nodeVal);
                vm.callValue(executor, ca);
            }
        } else if (!nd->action.isNone()) {
            CallArgs ca;
            ca.pos.push_back(nodeVal);
            vm.callValue(nd->action, ca);
        } else {
            throw RuntimeError(strfmt("TypeError: 节点 '", id,
                                      "' 需要 build() 传入 executor 或节点带可调用 action"));
        }
        if (verify) {
            for (auto& out : nd->outputs) {
                int64_t mt = 0;
                uint64_t sz = 0;
                if (!pkgFileStat(out, mt, sz))
                    throw RuntimeError(strfmt("RuntimeError: 节点 '", id,
                                              "' 未产出声明的文件: ", out));
            }
        }
        LedgerEntry e;
        e.fingerprint = nodeFpFresh(gs, id);
        e.stamp = nd->stamp;
        for (auto& out : nd->outputs) {
            OutputRec r;
            r.path = out;
            int64_t mt = 0;
            uint64_t sz = 0;
            r.exists = pkgFileStat(out, mt, sz);
            r.mtime = mt;
            r.size = sz;
            e.outputs.push_back(r);
        }
        ls->entries[id] = e;
        ls->buildId = pkgBuildId();
        if (!ls->path.empty()) saveLedger(*ls);
        rs->built.push_back(id);
    }
    return makeResultValue(rs);
}

static Value doPrune(const std::shared_ptr<GraphState>& gs, CallArgs& a, int ledgerPos) {
    Value ledgerV = a.get("ledger", ledgerPos, Value());
    auto ls = resolveLedger(ledgerV);
    ensureLedgerLoaded(*ls);
    std::vector<std::string> removed;
    std::vector<std::string> drop;
    auto removeIfExists = [&](const std::string& path) {
        int64_t mt = 0;
        uint64_t sz = 0;
        if (pkgFileStat(path, mt, sz) && std::remove(path.c_str()) == 0)
            removed.push_back(path);
    };
    for (auto& [id, e] : ls->entries) {
        auto git = gs->byId.find(id);
        if (git == gs->byId.end()) {
            for (auto& o : e.outputs) removeIfExists(o.path);
            drop.push_back(id);
            continue;
        }
        // 仍存在但输出清单缩小的节点：回收不再声明的旧产物
        std::set<std::string> cur(git->second->outputs.begin(), git->second->outputs.end());
        std::vector<OutputRec> kept;
        for (auto& o : e.outputs) {
            if (cur.count(o.path)) kept.push_back(o);
            else removeIfExists(o.path);
        }
        e.outputs = kept;
    }
    for (auto& id : drop) ls->entries.erase(id);
    if (!drop.empty() && !ls->path.empty()) saveLedger(*ls);
    return strListValue(removed);
}

static Value doClean(const std::shared_ptr<GraphState>& gs, CallArgs& a, int ledgerPos) {
    Value ledgerV = a.get("ledger", ledgerPos, Value());
    auto ls = resolveLedger(ledgerV);
    ensureLedgerLoaded(*ls);
    std::vector<std::string> removed;
    std::set<std::string> seen;
    auto removeIfExists = [&](const std::string& path) {
        if (!seen.insert(path).second) return;
        int64_t mt = 0;
        uint64_t sz = 0;
        if (pkgFileStat(path, mt, sz) && std::remove(path.c_str()) == 0)
            removed.push_back(path);
    };
    for (auto& nd : gs->nodes)
        for (auto& o : nd->outputs) removeIfExists(o);
    for (auto& [id, e] : ls->entries)
        for (auto& o : e.outputs) removeIfExists(o.path);
    ls->entries.clear();
    ls->buildId = pkgBuildId();
    if (!ls->path.empty()) saveLedger(*ls);
    return strListValue(removed);
}

// ---------------------------------------------------------------- Graph 包装
static Value graphAddNode(const std::shared_ptr<GraphState>& gs, CallArgs& a) {
        Value idv = a.get("id", 1, Value());
        if (!(idv.isObj() && idv.u.obj->type == ObjType::Str))
            throw RuntimeError("TypeError: Graph.add(id, inputs=..., outputs=..., deps=...) 需要字符串 id");
        std::string id = idv.as<StrObj>()->s;
        if (id.empty()) throw RuntimeError("ValueError: 节点 id 不能为空");
        if (gs->byId.find(id) != gs->byId.end())
            throw RuntimeError(strfmt("ValueError: 节点重复定义: '", id, "'"));
        auto nd = std::make_shared<NodeDef>();
        nd->id = id;
        nd->idVal = idv;
        nd->inputs = toStrList(a.get("inputs", 2, Value()), "inputs", &nd->inputsList);
        nd->outputs = toStrList(a.get("outputs", 3, Value()), "outputs", &nd->outputsList);
        Value depsV = a.get("deps", -1, Value());
        if (depsV.isNone() && a.has("depends")) depsV = a.get("depends", -1, Value());
        if (depsV.isNone() && !a.has("deps") && !a.has("depends") && a.pos.size() > 4)
            depsV = a.pos[4];
        nd->deps = toStrList(depsV, "deps", &nd->depsList);
        if (a.has("stamp")) {
            Value sv = a.get("stamp", -1, Value());
            if (sv.isObj() && sv.u.obj->type == ObjType::Str) {
                nd->stamp = sv.as<StrObj>()->s;
                nd->stampVal = sv;
            } else {
                nd->stamp = argStr(sv);
                nd->stampVal = Value(new StrObj(nd->stamp));
            }
        }
        if (a.has("meta")) nd->meta = a.get("meta", -1, Value());
        if (a.has("action")) nd->action = a.get("action", -1, Value());
        int idx = (int)gs->nodes.size();
        nd->order = idx;
        gs->nodes.push_back(nd);
        gs->byId.emplace(id, nd);
        return makeNode(nd);
    }

static ClassObj* graphClass() {
    static ClassObj* c = [] {
        auto* x = makeClass("Graph");
        auto add = [&](const char* name, NativeFunction fn) {
            auto* f = new FuncObj();
            f->name = name;
            f->native = std::move(fn);
            x->methods[internUid(name)] = Value(f);
        };
        auto stateOf = [](CallArgs& a) -> std::shared_ptr<GraphState> {
            return a.pos.empty() ? nullptr : getData<GraphState>(a.pos[0], graphMarkerUid());
        };
        auto require = [](CallArgs& a) -> std::shared_ptr<GraphState> {
            if (a.pos.empty()) throw RuntimeError("TypeError: Graph 方法需要 Graph 实例");
            auto gs = getData<GraphState>(a.pos[0], graphMarkerUid());
            if (!gs) throw RuntimeError("TypeError: Graph 方法需要 Graph 实例");
            return gs;
        };
        add("add", [stateOf](VM&, CallArgs& a) -> Value {
            auto gs = stateOf(a);
            if (!gs) throw RuntimeError("TypeError: Graph.add 需要 Graph 实例");
            return graphAddNode(gs, a);
        });
        add("node", [stateOf](VM&, CallArgs& a) -> Value {
            // node() 与 add() 完全同义（不捕获实例裸指针，临时 Graph 也可链式调用）
            auto gs = stateOf(a);
            if (!gs) throw RuntimeError("TypeError: Graph.node 需要 Graph 实例");
            return graphAddNode(gs, a);
        });
        add("get", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            if (a.pos.size() < 2) return Value();
            auto it = gs->byId.find(argStr(a.pos[1]));
            if (it == gs->byId.end()) return Value();
            return makeNode(it->second);
        });
        add("has", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            if (a.pos.size() < 2) return Value(false);
            return Value(gs->byId.count(argStr(a.pos[1])) > 0);
        });
        add("remove", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            if (a.pos.size() < 2) return Value(false);
            std::string id = argStr(a.pos[1]);
            auto it = gs->byId.find(id);
            if (it == gs->byId.end()) return Value(false);
            gs->byId.erase(it);
            for (size_t i = 0; i < gs->nodes.size(); i++)
                if (gs->nodes[i]->id == id) {
                    gs->nodes.erase(gs->nodes.begin() + i);
                    break;
                }
            for (size_t i = 0; i < gs->nodes.size(); i++) {
                gs->nodes[i]->order = (int)i;
            }
            return Value(true);
        });
        add("ids", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            std::vector<std::string> ids;
            ids.reserve(gs->nodes.size());
            for (auto& nd : gs->nodes) ids.push_back(nd->id);
            return strListValue(ids);
        });
        add("nodes", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            auto* l = new ListObj();
            l->items.reserve(gs->nodes.size());
            for (auto& nd : gs->nodes) l->items.push_back(makeNode(nd));
            return Value(l);
        });
        add("edges", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            auto* l = new ListObj();
            for (auto& nd : gs->nodes) {
                for (auto& d : nd->deps) {
                    auto* t = new TupleObj();
                    t->items.push_back(Value(new StrObj(d)));
                    t->items.push_back(Value(new StrObj(nd->id)));
                    l->items.push_back(Value(t));
                }
            }
            return Value(l);
        });
        add("dependencies", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            if (a.pos.size() < 2) return strListValue({});
            auto it = gs->byId.find(argStr(a.pos[1]));
            if (it == gs->byId.end()) return strListValue({});
            return strListValue(it->second->deps);
        });
        add("dependents", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            if (a.pos.size() < 2) return strListValue({});
            std::string id = argStr(a.pos[1]);
            std::vector<std::string> out;
            for (auto& nd : gs->nodes)
                for (auto& d : nd->deps)
                    if (d == id) {
                        out.push_back(nd->id);
                        break;
                    }
            return strListValue(out);
        });
        add("topo", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            auto targets = toStrList(a.get("targets", 1, Value()), "targets");
            return strListValue(topoSort(gs, targets));
        });
        add("fingerprint", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            if (a.pos.size() < 2) throw RuntimeError("TypeError: Graph.fingerprint(id)");
            std::string id = argStr(a.pos[1]);
            if (!gs->byId.count(id))
                throw RuntimeError(strfmt("ValueError: 未知节点 '", id, "'"));
            return Value(new StrObj(nodeFpFresh(gs, id)));
        });
        add("plan", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            return doPlan(gs, a, 1, 2, 3);
        });
        add("build", [require](VM& vm, CallArgs& a) -> Value {
            auto gs = require(a);
            return doBuild(vm, gs, a, 1, 2, 3, 4, 5);
        });
        add("prune", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            return doPrune(gs, a, 1);
        });
        add("clean", [require](VM&, CallArgs& a) -> Value {
            auto gs = require(a);
            return doClean(gs, a, 1);
        });
        return x;
    }();
    return c;
}

static Value makeGraph(const std::shared_ptr<GraphState>& gs) {
    auto* inst = new InstanceObj();
    inst->setClass(graphClass());
    attachData(inst, "__bggraph__", graphMarkerUid(), gs);
    if (gs->byId.empty()) gs->byId.reserve(64);
    inst->setAttr(LAX_UID("name"), Value(new StrObj(gs->name)));
    return Value(inst);
}

}  // namespace

// ---------------------------------------------------------------- 模块导出
ModuleObj* createBuildGraphModule(VM& vm, const std::string& name) {
    auto* m = new ModuleObj(name);

    vm.registerBuiltinInModule(m, "Graph", [](VM&, CallArgs& a) -> Value {
        auto gs = std::make_shared<GraphState>();
        Value nameV = a.get("name", 0, Value());
        if (nameV.isObj() && nameV.u.obj->type == ObjType::Str)
            gs->name = nameV.as<StrObj>()->s;
        return makeGraph(gs);
    });

    vm.registerBuiltinInModule(m, "Ledger", [](VM&, CallArgs& a) -> Value {
        auto ls = std::make_shared<LedgerState>();
        Value pv = a.get("path", 0, Value());
        if (pv.isObj() && pv.u.obj->type == ObjType::Str) ls->path = pv.as<StrObj>()->s;
        else if (!pv.isNone()) throw RuntimeError("TypeError: Ledger(path) 需要路径字符串");
        else ls->path = kDefaultLedger;
        return makeLedgerValue(ls);
    });

    // 模块级 plan / build / prune / clean 便捷函数
    vm.registerBuiltinInModule(m, "plan", [](VM&, CallArgs& a) -> Value {
        auto gs = getData<GraphState>(a.get("graph", 0, Value()), graphMarkerUid());
        if (!gs) throw RuntimeError("TypeError: plan(graph, ledger=...) 需要 Graph 对象");
        return doPlan(gs, a, 1, 2, 3);
    });
    vm.registerBuiltinInModule(m, "build", [](VM& vm2, CallArgs& a) -> Value {
        auto gs = getData<GraphState>(a.get("graph", 0, Value()), graphMarkerUid());
        if (!gs) throw RuntimeError("TypeError: build(graph, executor=..., ledger=...) 需要 Graph 对象");
        return doBuild(vm2, gs, a, 1, 2, 3, 4, 5);
    });
    vm.registerBuiltinInModule(m, "prune", [](VM&, CallArgs& a) -> Value {
        auto gs = getData<GraphState>(a.get("graph", 0, Value()), graphMarkerUid());
        if (!gs) throw RuntimeError("TypeError: prune(graph, ledger=...) 需要 Graph 对象");
        return doPrune(gs, a, 1);
    });
    vm.registerBuiltinInModule(m, "clean", [](VM&, CallArgs& a) -> Value {
        auto gs = getData<GraphState>(a.get("graph", 0, Value()), graphMarkerUid());
        if (!gs) throw RuntimeError("TypeError: clean(graph, ledger=...) 需要 Graph 对象");
        return doClean(gs, a, 1);
    });

    // 与 XECCH 同口径的指纹工具
    vm.registerBuiltinInModule(m, "file_stat", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: file_stat(path)");
        std::string path = argStr(a.pos[0]);
        int64_t mt = 0;
        uint64_t sz = 0;
        bool ok = pkgFileStat(path, mt, sz);
        Value d = makeDictValue();
        dictSet(d, "path", Value(new StrObj(path)));
        dictSet(d, "exists", Value(ok));
        dictSet(d, "mtime", Value((int64_t)(ok ? mt : 0)));
        dictSet(d, "size", Value((int64_t)(ok ? sz : 0)));
        return d;
    });
    vm.registerBuiltinInModule(m, "file_fingerprint", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: file_fingerprint(path)");
        return Value(new StrObj(fileRecStr(argStr(a.pos[0]))));
    });
    vm.registerBuiltinInModule(m, "fingerprints", [](VM&, CallArgs& a) -> Value {
        auto paths = toStrList(a.get("paths", 0, Value()), "paths");
        std::sort(paths.begin(), paths.end());
        paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
        std::string text;
        for (auto& p : paths) text += fileRecStr(p) + "\n";
        return Value(new StrObj(pkgSha256Hex(text)));
    });
    vm.registerBuiltinInModule(m, "hash_file", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: hash_file(path)");
        std::vector<uint8_t> raw;
        if (!pkgReadFile(argStr(a.pos[0]), raw)) return Value();
        return Value(new StrObj(pkgSha256Hex(std::string(raw.begin(), raw.end()))));
    });
    // 与 XECCH 相同的 buildId（编译器一换，整张图失效）
    vm.registerBuiltinInModule(m, "build_id", [](VM&, CallArgs&) -> Value {
        return Value(new StrObj(pkgBuildId()));
    });
    vm.registerBuiltinInModule(m, "xcache_build_id", [](VM&, CallArgs&) -> Value {
        return Value(new StrObj(pkgBuildId()));
    });
    m->setGlobal("DEFAULT_LEDGER", Value(new StrObj(kDefaultLedger)));

    return m;
}

}  // namespace lax
