// utilmod.cpp - SPI：util.ServiceLoader（愿望清单 3 + 4.3）
// ---------------------------------------------------------------------------
// Java SPI 风格的服务发现，但适配 x-lang 的模块命名空间、接口与 concept：
//   · ServiceLoader(service_type)：service_type 可以是 interface / concept / 普通类
//     （也接受字符串类型名），按「满足该服务」筛选实现
//   · load(module_or_modules)：扫描模块命名空间（dir 口径：公开全局名），
//     遇到匹配的类自动实例化并登记；遇到匹配的实例直接登记
//   · register(name, provider, priority=0)：手工登记（Spring Bean 风格）
//   · providers()/names()/instances() 按优先级降序、登记顺序稳定输出
//   · get(name) 按名字取第一实现；first() 取最高优先级实现；可迭代 / len()/len
//   · 常配合 proxy / Cordis 作为「按概念发现的可插拔处理器」注册表
#include "vm.h"
#include "obj.h"
#include <algorithm>
#include <set>
#include <memory>
#include <functional>

namespace lax {

namespace {

static std::string argStr(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Str ? v.as<StrObj>()->s : strValue(v);
}

struct ServiceTarget {
    Value clsVal;        // ClassObj（interface/concept/class）或空
    std::string typeName; // 字符串类型名 / 类名
    bool byName = false;
    bool isConcept = false;
    bool isInterface = false;
    ClassObj* cls = nullptr;
};

static bool classChainHas(ClassObj* c, const std::string& name, int depth = 0) {
    if (!c || depth > 32) return false;
    if (c->name == name) return true;
    for (auto& in : c->interfaces)
        if (in == name) return true;
    for (auto* b : c->bases)
        if (classChainHas(b, name, depth + 1)) return true;
    return false;
}

static bool classHasAllMethods(ClassObj* c, const std::string& methodCsv, int depth = 0) {
    if (!c || depth > 32) return false;
    auto has = [&](const std::string& m) {
        if (c->methods.count(internUid(m))) return true;
        for (auto* b : c->bases)
            if (classHasAllMethods(b, m, depth + 1)) return true;
        return false;
    };
    size_t start = 0;
    bool any = false;
    while (start <= methodCsv.size()) {
        size_t comma = methodCsv.find(',', start);
        std::string m = comma == std::string::npos ? methodCsv.substr(start)
                                                   : methodCsv.substr(start, comma - start);
        if (!m.empty()) {
            any = true;
            if (!has(m)) return false;
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return any || methodCsv.empty();
}

static bool matchesTarget(VM& vm, const ServiceTarget& t, const Value& v) {
    // v 为实例：优先按类型描述/类链
    if (v.isObj() && v.u.obj->type == ObjType::Instance) {
        if (t.byName) return typeCheckDesc(vm, t.typeName, v);
        if (t.cls) {
            if (t.isConcept) return typeCheckDesc(vm, t.cls->name, v);
            if (t.isInterface || !t.cls->isBuiltin)
                if (v.as<InstanceObj>()->cls &&
                    classChainHas(v.as<InstanceObj>()->cls, t.cls->name))
                    return true;
            return typeCheckDesc(vm, t.cls->name, v);
        }
        return false;
    }
    // v 为类：看类本身是否满足（之后由调用方实例化）
    if (v.isObj() && v.u.obj->type == ObjType::Class) {
        auto* c = v.as<ClassObj>();
        if (t.byName) {
            if (c->name == t.typeName) return true;
            for (auto& in : c->interfaces)
                if (in == t.typeName) return true;
            return classChainHas(c, t.typeName);
        }
        if (!t.cls) return false;
        if (c == t.cls) return false;   // 服务自身不是实现
        if (t.isConcept) return classHasAllMethods(c, t.cls->conceptMethods);
        if (classChainHas(c, t.cls->name)) return true;
        // 概念可能以类方法集合声明但仍带 isConcept 标志
        if (t.cls->isConcept) return classHasAllMethods(c, t.cls->conceptMethods);
        return false;
    }
    // 其它值：概念的结构化检查 / 字符串类型名匹配
    if (t.byName) return typeCheckDesc(vm, t.typeName, v);
    if (t.cls && t.cls->isConcept) return typeCheckDesc(vm, t.cls->name, v);
    return false;
}

struct Entry {
    std::string name;
    Value provider;
    int priority = 0;
    int order = 0;
};

struct LoaderState {
    ServiceTarget target;
    std::vector<Entry> entries;
    int seq = 0;
    std::mutex mu;
};

static ClassObj* loaderClass() {
    static ClassObj* cls = [] {
        auto* c = new ClassObj();
        c->name = "ServiceLoader";
        c->isBuiltin = false;
        return c;
    }();
    return cls;
}

static uint32_t loaderMarkerUid() {
    static const uint32_t u = LAX_UID("__serviceloader__");
    return u;
}

static std::shared_ptr<LoaderState> getLoader(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    Value* attr = v.as<InstanceObj>()->attr(loaderMarkerUid());
    if (!attr || !attr->isObj() || attr->u.obj->type != ObjType::Func) return nullptr;
    auto* f = attr->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<LoaderState>(f->data);
}

static Value makeLoader(const std::shared_ptr<LoaderState>& st) {
    auto* inst = new InstanceObj();
    inst->setClass(loaderClass());
    auto* marker = new FuncObj();
    marker->name = "__serviceloader__";
    marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
    marker->data = st;
    inst->setAttr(loaderMarkerUid(), Value(marker));

    auto add = [&](const char* name, NativeFunction fn) {
        auto* f = new FuncObj();
        f->name = name;
        f->native = std::move(fn);
        inst->setAttr(internUid(name), Value(f));
    };
    // 排序后的条目快照
    auto snapshot = [st](std::vector<Entry>& out) {
        std::lock_guard<std::mutex> lk(st->mu);
        out = st->entries;
        std::stable_sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            return a.order < b.order;
        });
    };
    add("register", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: ServiceLoader.register(name, provider, priority=0)");
        Entry e;
        e.name = argStr(a.pos[0]);
        e.provider = a.pos[1];
        if (a.pos.size() >= 3 && a.pos[2].isInt()) e.priority = (int)a.pos[2].u.i;
        else if (a.has("priority")) {
            Value pv = a.get("priority", 0);
            if (pv.isInt()) e.priority = (int)pv.u.i;
        }
        std::lock_guard<std::mutex> lk(st->mu);
        e.order = st->seq++;
        st->entries.push_back(e);
        return Value();
    });
    // 扫描一个或一组模块命名空间
    add("load", [st, snapshot](VM& vm, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: ServiceLoader.load(module_or_modules) 需要模块");
        std::vector<Value> mods;
        std::function<void(const Value&)> addMod;
        addMod = [&](const Value& v) {
            if (v.isObj() && v.u.obj->type == ObjType::Module) mods.push_back(v);
            else if (v.isObj() && v.u.obj->type == ObjType::Str) {
                std::string nm = v.as<StrObj>()->s;
                // 已导入的内建/已安装模块（文件模块已由 import 绑成变量，可从 VM 缓存取）
                ModuleObj* m = vm.builtinModule(nm);
                if (m) mods.push_back(Value::acquire(m));
            } else if (v.isObj() && (v.u.obj->type == ObjType::List || v.u.obj->type == ObjType::Tuple)) {
                const auto& items = v.u.obj->type == ObjType::List ? v.as<ListObj>()->items
                                                                   : v.as<TupleObj>()->items;
                for (auto& it : items) addMod(it);
            } else if (v.isObj() && v.u.obj->type == ObjType::Dict) {
                for (auto& [k, val] : v.as<DictObj>()->entries) addMod(val);
            }
        };
        addMod(a.pos[0]);
        int added = 0;
        for (auto& mv : mods) {
            auto* mod = mv.as<ModuleObj>();
            // 收集 (名字, 值) 并跳过模块元数据与私有名
            std::vector<std::pair<std::string, Value>> items;
            mod->globals.forEach([&](uint32_t uid, const Value& val) {
                std::string nm = uidName(uid);
                if (nm.empty() || nm[0] == '_') return;
                items.push_back({nm, val});
            });
            std::sort(items.begin(), items.end(),
                      [](auto& a, auto& b) { return a.first < b.first; });
            for (auto& [nm, val] : items) {
                Value provider;
                if (val.isObj() && val.u.obj->type == ObjType::Class) {
                    auto* c = val.as<ClassObj>();
                    if (c->isBuiltin || c->isConcept || c->isInterface) continue;
                    if (!matchesTarget(vm, st->target, val)) continue;
                    CallArgs ca;
                    try {
                        provider = vm.callValue(Value::acquire(c), ca);
                    } catch (RuntimeError& e) {
                        throw RuntimeError(strfmt("ServiceLoader: 无法实例化 '", nm, "': ", e.what()));
                    }
                } else {
                    if (!matchesTarget(vm, st->target, val)) continue;
                    provider = val;
                }
                Entry e;
                e.name = nm;
                e.provider = provider;
                std::lock_guard<std::mutex> lk(st->mu);
                bool dup = false;
                for (auto& old : st->entries)
                    if (old.name == nm) { dup = true; break; }
                if (dup) continue;   // 重复 load 同一模块时保持幂等
                e.order = st->seq++;
                st->entries.push_back(e);
                added++;
            }
        }
        return Value((int64_t)added);
    });
    add("providers", [snapshot](VM&, CallArgs&) -> Value {
        std::vector<Entry> es;
        snapshot(es);
        auto* l = new ListObj();
        for (auto& e : es) l->items.push_back(e.provider);
        return Value(l);
    });
    add("names", [snapshot](VM&, CallArgs&) -> Value {
        std::vector<Entry> es;
        snapshot(es);
        auto* l = new ListObj();
        for (auto& e : es) l->items.push_back(Value(new StrObj(e.name)));
        return Value(l);
    });
    add("instances", [snapshot](VM&, CallArgs&) -> Value {
        std::vector<Entry> es;
        snapshot(es);
        auto* l = new ListObj();
        for (auto& e : es) l->items.push_back(e.provider);
        return Value(l);
    });
    add("first", [snapshot](VM&, CallArgs&) -> Value {
        std::vector<Entry> es;
        snapshot(es);
        if (es.empty()) return Value();
        return es[0].provider;
    });
    add("get", [snapshot](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: ServiceLoader.get(name)");
        std::string want = argStr(a.pos[0]);
        std::vector<Entry> es;
        snapshot(es);
        for (auto& e : es)
            if (e.name == want) return e.provider;
        return Value();
    });
    add("clear", [st](VM&, CallArgs&) -> Value {
        std::lock_guard<std::mutex> lk(st->mu);
        st->entries.clear();
        return Value();
    });
    add("count", [st](VM&, CallArgs&) -> Value {
        std::lock_guard<std::mutex> lk(st->mu);
        return Value((int64_t)st->entries.size());
    });
    add("__len__", [st](VM&, CallArgs&) -> Value {
        std::lock_guard<std::mutex> lk(st->mu);
        return Value((int64_t)st->entries.size());
    });
    add("__iter__", [snapshot](VM& vm, CallArgs&) -> Value {
        std::vector<Entry> es;
        snapshot(es);
        auto* l = new ListObj();
        for (auto& e : es) l->items.push_back(e.provider);
        return makeIterator(vm, Value(l));
    });
    // 服务描述信息（反射/调试用）
    inst->setAttr(LAX_UID("service"), st->target.byName
                                         ? Value(new StrObj(st->target.typeName))
                                         : Value::acquire(st->target.cls));
    return Value(inst);
}

} // namespace

ModuleObj* createUtilModule(VM& vm) {
    auto* m = new ModuleObj("util");

    vm.registerBuiltinInModule(m, "ServiceLoader", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("TypeError: util.ServiceLoader(service_type)");
        auto st = std::make_shared<LoaderState>();
        Value sv = a.pos[0];
        if (sv.isObj() && sv.u.obj->type == ObjType::Class) {
            auto* c = sv.as<ClassObj>();
            st->target.clsVal = sv;
            st->target.cls = c;
            st->target.typeName = c->name;
            st->target.isConcept = c->isConcept;
            st->target.isInterface = c->isInterface;
        } else if (sv.isObj() && sv.u.obj->type == ObjType::Str) {
            st->target.byName = true;
            st->target.typeName = sv.as<StrObj>()->s;
        } else {
            throw RuntimeError("TypeError: ServiceLoader 的服务类型须为类/概念/接口或类型名");
        }
        return makeLoader(st);
    });

    // 便捷函数：一次创建 loader 并扫描模块
    vm.registerBuiltinInModule(m, "load_services", [m](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: util.load_services(service_type, modules)");
        Value loader;
        {
            CallArgs ca;
            ca.pos.push_back(a.pos[0]);
            Value fn;
            if (!m->getGlobal("ServiceLoader", fn))
                throw RuntimeError("内部错误：util.ServiceLoader 缺失");
            loader = vm2.callValue(fn, ca);
        }
        Value loadM;
        if (loader.isObj() && loader.u.obj->type == ObjType::Instance)
            loadM = *loader.as<InstanceObj>()->attr(LAX_UID("load"));
        else loadM = Value();
        CallArgs la;
        la.pos.push_back(a.pos[1]);
        vm2.callValue(loadM, la);
        return loader;
    });

    return m;
}

} // namespace lax
