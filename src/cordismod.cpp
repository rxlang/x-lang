// cordismod.cpp - Cordis 风格插件框架（愿望清单 3 + 4.3）
// ---------------------------------------------------------------------------
// Cordis 语义 + Python 风格 API：
//   · Context：服务注册表（set/get/provide/has/require）、事件系统（on/once/off/
//     emit/serial/parallel/bail）、插件（plugin）、依赖注入（inject）、作用域（fork）、
//     生命周期（dispose / effect / dispose 事件）
//   · 服务沿上下文树继承；插件在子上下文运行，fork.dispose() 回收它注册的监听、
//     子插件与 effect，父上下文其余部分不受影响
//   · inject(deps, callback) 等待所需服务全部就绪后运行；服务后到时自动触发
//   · 与 util.ServiceLoader / proxy 组合：按 concept 发现实现 → 注册为服务 →
//     代理拦截调用 → 事件派发，构成 4.3 的「可插拔处理器」
#include "vm.h"
#include "obj.h"
#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_set>

namespace lax {

namespace {

struct CordisState;
struct Injection;

struct Listener {
    uint64_t id = 0;
    Value fn;
    bool once = false;
    bool prepend = false;
    bool active = true;
};

struct Injection {
    std::vector<std::string> deps;
    Value fn;
    Value config;
    bool active = true;
    bool running = false;
    std::shared_ptr<CordisState> child;
    std::weak_ptr<CordisState> owner;
};

struct CordisState {
    std::weak_ptr<CordisState> parent;
    std::string label;
    std::unordered_map<std::string, Value> services;
    std::set<std::string> provided;
    std::vector<std::shared_ptr<Injection>> injections;
    std::vector<std::shared_ptr<CordisState>> children;
    std::vector<Value> effectDisposers;
    bool disposed = false;
    uint64_t nextListenerId = 1;
};

// 事件表：CordisState* → 事件名 → 监听列表
struct EventTable {
    std::mutex mu;
    std::unordered_map<const CordisState*, std::unordered_map<std::string, std::vector<Listener>>> map;
};
static EventTable& eventTable() {
    static EventTable t;
    return t;
}

static ClassObj* disposableClass() {
    static ClassObj* c = [] {
        auto* x = new ClassObj();
        x->name = "Disposable";
        x->isBuiltin = false;
        return x;
    }();
    return c;
}
static ClassObj* forkClass() {
    static ClassObj* c = [] {
        auto* x = new ClassObj();
        x->name = "Fork";
        x->isBuiltin = false;
        return x;
    }();
    return c;
}
static ClassObj* contextClass() {
    static ClassObj* c = [] {
        auto* x = new ClassObj();
        x->name = "Context";
        x->isBuiltin = false;
        return x;
    }();
    return c;
}

static uint32_t ctxMarkerUid() {
    static const uint32_t u = LAX_UID("__cordis_ctx__");
    return u;
}
static uint32_t forkMarkerUid() {
    static const uint32_t u = LAX_UID("__cordis_fork__");
    return u;
}

static Value makeContext(const std::shared_ptr<CordisState>& st);
static Value makeFork(const std::shared_ptr<CordisState>& childState,
                      const std::shared_ptr<Injection>& inj,
                      const std::shared_ptr<CordisState>& owner);

static std::string argStr(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Str ? v.as<StrObj>()->s : strValue(v);
}

static std::shared_ptr<CordisState> getCtxState(const Value& v) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return nullptr;
    auto* inst = v.as<InstanceObj>();
    if (inst->nativeData) return std::static_pointer_cast<CordisState>(inst->nativeData);
    Value* a = inst->attr(ctxMarkerUid());
    if (!a || !a->isObj() || a->u.obj->type != ObjType::Func) return nullptr;
    auto* f = a->as<FuncObj>();
    if (!f->data) return nullptr;
    return std::static_pointer_cast<CordisState>(f->data);
}

static Value makeDisposable(std::function<void()> fn) {
    auto* inst = new InstanceObj();
    inst->setClass(disposableClass());
    auto done = std::make_shared<bool>(false);
    auto f = std::make_shared<std::function<void()>>(std::move(fn));
    auto* m = new FuncObj();
    m->name = "dispose";
    m->native = [done, f](VM&, CallArgs&) -> Value {
        if (*done) return Value();
        *done = true;
        if (*f) (*f)();
        return Value();
    };
    inst->setAttr(internUid("dispose"), Value(m));
    auto* g = new FuncObj();
    g->name = "disposed";
    g->native = [done](VM&, CallArgs&) -> Value { return Value(*done); };
    inst->setAttr(internUid("disposed"), Value(g));
    return Value(inst);
}

static bool findService(const std::shared_ptr<CordisState>& st, const std::string& name,
                        Value* out) {
    // 根节点（无父）是最常见情形：直接在当前节点查一次即可，避免复制 shared_ptr。
    std::shared_ptr<CordisState> up;
    const CordisState* cur = st.get();
    while (true) {
        auto it = cur->services.find(name);
        if (it != cur->services.end()) {
            if (out) *out = it->second;
            return true;
        }
        if (cur->provided.count(name)) {
            if (out) *out = Value();
            return true;
        }
        up = cur->parent.lock();
        if (!up) return false;
        cur = up.get();
    }
}

static bool allDepsAvailable(const std::shared_ptr<CordisState>& st,
                             const std::vector<std::string>& deps) {
    for (auto& d : deps)
        if (!findService(st, d, nullptr)) return false;
    return true;
}

static std::shared_ptr<CordisState> rootOf(std::shared_ptr<CordisState> st) {
    while (auto p = st->parent.lock()) st = p;
    return st;
}

static Value callCtxCallback(VM& vm, const Value& fn, const Value& ctxVal, const Value& cfg) {
    CallArgs ca;
    ca.pos.push_back(ctxVal);
    ca.pos.push_back(cfg);
    return vm.callValue(fn, ca);
}

// 运行插件：fn(ctx, config)；对象/类有 apply(ctx, config)
static Value runPluginBody(VM& vm, const Value& plugin, const Value& ctxVal, const Value& cfg) {
    if (!plugin.isObj())
        throw RuntimeError("TypeError: cordis 插件必须可调用或带 apply(ctx, config) 方法");
    auto* obj = plugin.u.obj;
    if (obj->type == ObjType::Func || obj->type == ObjType::BoundMethod)
        return callCtxCallback(vm, plugin, ctxVal, cfg);
    if (obj->type == ObjType::Instance) {
        Value applyM;
        if (loadAttr(vm, plugin, "apply", applyM))
            return callCtxCallback(vm, applyM, ctxVal, cfg);
        throw RuntimeError("TypeError: cordis 插件对象缺少 apply(ctx, config) 方法");
    }
    if (obj->type == ObjType::Class) {
        auto* cls = static_cast<ClassObj*>(obj);
        std::function<bool(ClassObj*)> findApply = [&](ClassObj* c) -> bool {
            if (!c) return false;
            if (c->methods.count(internUid("apply"))) return true;
            for (auto* b : c->bases) if (findApply(b)) return true;
            return false;
        };
        if (!findApply(cls))
            throw RuntimeError(strfmt("TypeError: 类插件 '", cls->name, "' 缺少 apply(ctx, config) 方法"));
        CallArgs ica;
        Value inst = vm.callValue(plugin, ica);
        Value applyM;
        if (!loadAttr(vm, inst, "apply", applyM))
            throw RuntimeError(strfmt("TypeError: 类插件 '", cls->name, "' 的 apply 不可调用"));
        return callCtxCallback(vm, applyM, ctxVal, cfg);
    }
    throw RuntimeError("TypeError: 不支持的 cordis 插件类型");
}

// 小容量监听器缓冲：常见事件只有一两个监听器，避免每次 emit 的 vector 分配
struct ListenerBuf {
    Listener small[8];
    size_t n = 0;
    std::vector<Listener> big;
    void push_back(const Listener& l) {
        if (big.empty() && n < 8) {
            small[n++] = l;
        } else {
            if (big.empty()) {
                big.reserve(16);
                for (size_t i = 0; i < n; i++) big.push_back(small[i]);
            }
            big.push_back(l);
        }
    }
    size_t size() const { return big.empty() ? n : big.size(); }
    const Listener& operator[](size_t i) const { return big.empty() ? small[i] : big[i]; }
};

static void emitLocal(VM& vm, CordisState* st, const std::string& event,
                      CallArgs& args, int mode,
                      std::vector<Value>& collected, Value* bailOut) {
    // mode: 0=emit(忽略返回) 1=serial/parallel(收集) 2=bail(首个非 None 返回即停)
    ListenerBuf ordered;
    {
        auto& t = eventTable();
        std::lock_guard<std::mutex> lk(t.mu);
        auto it = t.map.find(st);
        if (it == t.map.end()) return;
        auto eit = it->second.find(event);
        if (eit == it->second.end()) return;
        auto& list = eit->second;
        // prepend 逆序在前，普通顺序在后；once 监听器顺手在表里标记失效
        for (size_t i = list.size(); i-- > 0;) {
            Listener& l = list[i];
            if (!l.active || !l.prepend) continue;
            ordered.push_back(l);
            if (l.once) l.active = false;
        }
        for (auto& l : list) {
            if (!l.active || l.prepend) continue;
            ordered.push_back(l);
            if (l.once) l.active = false;
        }
    }
    for (size_t i = 0; i < ordered.size(); i++) {
        const Listener& l = ordered[i];
        Value r = vm.callValue(l.fn, args);
        if (mode != 0) collected.push_back(r);
        if (mode == 2 && !r.isNone()) {
            if (bailOut) *bailOut = r;
            return;
        }
    }
}

// 重新评估注入：服务变化后，从给定节点向下扫描（未运行的注入满足依赖即启动）
static void reevaluate(VM& vm, const std::shared_ptr<CordisState>& node) {
    if (!node || node->disposed) return;
    // 收集子树快照，避免回调修改 children 导致迭代失效
    std::vector<std::shared_ptr<CordisState>> subtree;
    std::vector<std::shared_ptr<CordisState>> stack{node};
    while (!stack.empty()) {
        auto cur = stack.back();
        stack.pop_back();
        if (!cur || cur->disposed) continue;
        subtree.push_back(cur);
        for (auto& c : cur->children) stack.push_back(c);
    }
    for (auto& cur : subtree) {
        for (auto& inj : cur->injections) {
            if (!inj->active || inj->running || inj->child) continue;
            if (!allDepsAvailable(cur, inj->deps)) continue;
            inj->running = true;
            auto child = std::make_shared<CordisState>();
            child->parent = cur;
            child->label = "inject";
            cur->children.push_back(child);
            inj->child = child;
            Value ctxVal = makeContext(child);
            try {
                runPluginBody(vm, inj->fn, ctxVal, inj->config);
            } catch (...) {
                inj->running = false;
                throw;
            }
            inj->running = false;
        }
    }
}

static void disposeWithVM(VM& vm, const std::shared_ptr<CordisState>& st, int depth = 0) {
    if (!st || st->disposed || depth > 64) return;
    st->disposed = true;
    // 1) dispose 事件（监听回调里通常释放资源）
    {
        std::vector<Value> collected;
        Value dummy;
        CallArgs noArgs;
        emitLocal(vm, st.get(), "dispose", noArgs, 0, collected, &dummy);
    }
    // 2) effect 清理（逆序）
    for (size_t i = st->effectDisposers.size(); i-- > 0;) {
        Value d = st->effectDisposers[i];
        if (d.isObj() && (d.u.obj->type == ObjType::Func ||
                          d.u.obj->type == ObjType::BoundMethod ||
                          d.u.obj->type == ObjType::BoundMethod)) {
            CallArgs ca;
            try { vm.callValue(d, ca); } catch (...) {}
        } else if (d.isObj() && d.u.obj->type == ObjType::Instance) {
            Value dm;
            if (loadAttr(vm, d, "dispose", dm)) {
                CallArgs ca;
                try { vm.callValue(dm, ca); } catch (...) {}
            }
        }
    }
    st->effectDisposers.clear();
    // 3) 子上下文
    auto kids = st->children;
    st->children.clear();
    for (auto& k : kids) disposeWithVM(vm, k, depth + 1);
    for (auto& inj : st->injections) {
        inj->active = false;
        inj->child.reset();
    }
    st->injections.clear();
    // 4) 摘除事件表
    {
        auto& t = eventTable();
        std::lock_guard<std::mutex> lk(t.mu);
        t.map.erase(st.get());
    }
}

static std::vector<std::string> normDeps(const Value& v, bool& ok) {
    std::vector<std::string> deps;
    ok = true;
    if (v.isObj() && v.u.obj->type == ObjType::Str) {
        deps.push_back(v.as<StrObj>()->s);
    } else if (v.isObj() && (v.u.obj->type == ObjType::List ||
                             v.u.obj->type == ObjType::Tuple)) {
        const auto& items = v.u.obj->type == ObjType::List ? v.as<ListObj>()->items
                                                           : v.as<TupleObj>()->items;
        for (auto& it : items) deps.push_back(argStr(it));
    } else if (v.isNone()) {
        ok = false;
    } else {
        ok = false;
    }
    return deps;
}

static Value makeContext(const std::shared_ptr<CordisState>& st) {
    auto* inst = new InstanceObj();
    inst->setClass(contextClass());
    inst->nativeData = st;
    inst->slots.reserve(16);   // Context 方法较多，减少逐个 setAttr 的槽扩容

    auto add = [&](const char* name, NativeFunction fn) {
        auto* f = new FuncObj();
        f->name = name;
        f->native = std::move(fn);
        inst->setAttr(internUid(name), Value(f));
    };

    add("get", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: ctx.get(name, default=None)");
        std::string tmp;
        const std::string& name = (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str)
                                      ? a.pos[0].as<StrObj>()->s
                                      : (tmp = argStr(a.pos[0]));
        Value out;
        if (findService(st, name, &out)) return out;
        if (a.pos.size() >= 2) return a.pos[1];
        if (a.has("default")) return a.get("default", 0);
        return Value();
    });
    add("require", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: ctx.require(name)");
        std::string tmp;
        const std::string& name = (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str)
                                      ? a.pos[0].as<StrObj>()->s
                                      : (tmp = argStr(a.pos[0]));
        Value out;
        if (!findService(st, name, &out))
            throw RuntimeError(strfmt("LookupError: 服务 '", name, "' 不可用"));
        return out;
    });
    add("has", [st](VM&, CallArgs& a) -> Value {
        if (a.pos.empty()) return Value(false);
        std::string tmp;
        const std::string& name = (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str)
                                      ? a.pos[0].as<StrObj>()->s
                                      : (tmp = argStr(a.pos[0]));
        return Value(findService(st, name, nullptr));
    });
    add("set", [st](VM& vm, CallArgs& a) -> Value {
        if (a.pos.size() < 2) throw RuntimeError("TypeError: ctx.set(name, value)");
        std::string name = argStr(a.pos[0]);
        st->services[name] = a.pos[1];
        st->provided.erase(name);
        reevaluate(vm, rootOf(st));
        return a.pos[1];
    });
    add("provide", [st](VM& vm, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: ctx.provide(name, value=None)");
        std::string name = argStr(a.pos[0]);
        if (a.pos.size() >= 2) st->services[name] = a.pos[1];
        else st->provided.insert(name);
        reevaluate(vm, rootOf(st));
        return Value(true);
    });
    add("fork", [st](VM&, CallArgs&) -> Value {
        auto child = std::make_shared<CordisState>();
        child->parent = st;
        child->label = "fork";
        st->children.push_back(child);
        return makeContext(child);
    });
    add("dispose", [st](VM& vm, CallArgs&) -> Value {
        disposeWithVM(vm, st);
        if (auto p = st->parent.lock()) {
            auto& kids = p->children;
            kids.erase(std::remove(kids.begin(), kids.end(), st), kids.end());
        }
        return Value();
    });
    auto addListener = [st](VM&, CallArgs& a, bool once) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: ctx.on(event, listener, prepend=False)");
        std::string ev = argStr(a.pos[0]);
        Listener l;
        l.fn = a.pos[1];
        l.once = once;
        if (a.pos.size() >= 3) l.prepend = truthy(a.pos[2]);
        else if (a.has("prepend")) l.prepend = truthy(a.get("prepend", 0));
        auto& t = eventTable();
        std::lock_guard<std::mutex> lk(t.mu);
        auto& list = t.map[st.get()][ev];
        l.id = st->nextListenerId++;
        list.push_back(l);
        auto stPtr = st;
        uint64_t id = l.id;
        return makeDisposable([stPtr, ev, id]() {
            auto& t2 = eventTable();
            std::lock_guard<std::mutex> lk2(t2.mu);
            auto it = t2.map.find(stPtr.get());
            if (it == t2.map.end()) return;
            auto eit = it->second.find(ev);
            if (eit == it->second.end()) return;
            for (auto& x : eit->second)
                if (x.id == id) x.active = false;
        });
    };
    add("on", [addListener, st](VM& vm, CallArgs& a) -> Value {
        return addListener(vm, a, false);
    });
    add("once", [addListener, st](VM& vm, CallArgs& a) -> Value {
        return addListener(vm, a, true);
    });
    add("off", [st](VM&, CallArgs& a) -> Value {
        auto& t = eventTable();
        std::lock_guard<std::mutex> lk(t.mu);
        auto it = t.map.find(st.get());
        if (it == t.map.end()) return Value();
        if (a.pos.empty()) { it->second.clear(); return Value(); }
        std::string ev = argStr(a.pos[0]);
        if (a.pos.size() == 1) it->second.erase(ev);
        else {
            Value fn = a.pos[1];
            auto eit = it->second.find(ev);
            if (eit != it->second.end()) {
                for (auto& l : eit->second)
                    if (l.fn.isObj() && fn.isObj() && l.fn.u.obj == fn.u.obj) l.active = false;
            }
        }
        return Value();
    });
    auto dispatch = [st](VM& vm, CallArgs& a, int mode, Value* bailOut) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: 事件名不能为空");
        std::string evTmp;
        const std::string* evPtr = nullptr;
        if (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str)
            evPtr = &a.pos[0].as<StrObj>()->s;
        else { evTmp = argStr(a.pos[0]); evPtr = &evTmp; }
        const std::string& ev = *evPtr;
        // 事件参数只构造一次，所有监听器共享（回调只读参数）；池化复用避免每次 emit 分配 vector
        PooledCallArgs pooledArgs;
        CallArgs& args = *pooledArgs;
        if (a.pos.size() > 1) {
            args.pos.assign(a.pos.begin() + 1, a.pos.end());
        }
        std::vector<Value> collected;
        if (st->children.empty()) {
            // 常见情况：叶节点（无子上下文）直接沿父链派发，不分配 order/seen
            std::shared_ptr<CordisState> up = st;
            const CordisState* cur = st.get();
            while (true) {
                if (!cur->disposed)
                    emitLocal(vm, const_cast<CordisState*>(cur), ev, args, mode, collected, bailOut);
                if (mode == 2 && bailOut && !bailOut->isNone()) return *bailOut;
                up = cur->parent.lock();
                if (!up) break;
                cur = up.get();
            }
            if (mode == 0) return Value();
            if (mode == 2) return Value();
            auto* l = new ListObj();
            l->items = std::move(collected);
            return Value(l);
        }
        // 事件总线：先自身，再沿父链向上，再向下覆盖子树（父上下文发出的事件
        // 也能抵达子插件/子作用域注册的监听器）
        std::vector<CordisState*> order;
        std::unordered_set<CordisState*> seen;
        auto pushState = [&](CordisState* s) {
            if (!s || s->disposed) return;
            if (seen.insert(s).second) order.push_back(s);
        };
        std::shared_ptr<CordisState> cur = st;
        while (cur) {
            pushState(cur.get());
            cur = cur->parent.lock();
        }
        {
            // 子树按注册顺序广度优先展开，保证事件顺序确定
            std::vector<CordisState*> queue;
            for (auto& c : st->children) if (c && !c->disposed) queue.push_back(c.get());
            for (size_t qi = 0; qi < queue.size(); qi++) {
                CordisState* s = queue[qi];
                if (seen.count(s)) continue;
                if (seen.insert(s).second) order.push_back(s);
                for (auto& c : s->children) if (c && !c->disposed) queue.push_back(c.get());
            }
        }
        for (auto* s : order) {
            emitLocal(vm, s, ev, args, mode, collected, bailOut);
            if (mode == 2 && bailOut && !bailOut->isNone()) return *bailOut;
        }
        if (mode == 0) return Value();
        if (mode == 2) return Value();
        auto* l = new ListObj();
        l->items = std::move(collected);
        return Value(l);
    };
    add("emit", [dispatch](VM& vm, CallArgs& a) -> Value {
        Value dummy;
        dispatch(vm, a, 0, &dummy);
        return Value();
    });
    add("serial", [dispatch](VM& vm, CallArgs& a) -> Value {
        Value dummy;
        return dispatch(vm, a, 1, &dummy);
    });
    add("parallel", [dispatch](VM& vm, CallArgs& a) -> Value {
        Value dummy;
        return dispatch(vm, a, 1, &dummy);
    });
    add("bail", [dispatch](VM& vm, CallArgs& a) -> Value {
        Value out;
        return dispatch(vm, a, 2, &out);
    });
    add("effect", [st](VM& vm, CallArgs& a) -> Value {
        if (a.pos.empty() || !a.pos[0].isObj())
            throw RuntimeError("TypeError: ctx.effect(callback)");
        Value cb = a.pos[0];
        CallArgs ca;
        Value r = vm.callValue(cb, ca);
        if (r.isObj() && (r.u.obj->type == ObjType::Func || r.u.obj->type == ObjType::BoundMethod))
            st->effectDisposers.push_back(r);
        else if (r.isObj() && r.u.obj->type == ObjType::Instance) {
            st->effectDisposers.push_back(r);
        }
        return r;
    });
    add("plugin", [st](VM& vm, CallArgs& a) -> Value {
        if (a.pos.empty()) throw RuntimeError("TypeError: ctx.plugin(plugin, config=None, deps=None)");
        Value plugin = a.pos[0];
        Value cfg = a.pos.size() >= 2 ? a.pos[1] : Value();
        Value depsV;
        bool hasDeps = false;
        if (a.pos.size() >= 3) { depsV = a.pos[2]; hasDeps = true; }
        if (a.has("deps")) { depsV = a.get("deps", 0); hasDeps = true; }
        if (hasDeps && !depsV.isNone()) {
            bool ok = false;
            auto deps = normDeps(depsV, ok);
            if (!ok) throw RuntimeError("TypeError: deps 须为服务名或服务名列表");
            auto inj = std::make_shared<Injection>();
            inj->deps = deps;
            inj->fn = plugin;
            inj->config = cfg;
            inj->owner = st;
            st->injections.push_back(inj);
            reevaluate(vm, rootOf(st));
            return makeFork(inj->child, inj, st);
        }
        auto child = std::make_shared<CordisState>();
        child->parent = st;
        child->label = "plugin";
        st->children.push_back(child);
        Value ctxVal = makeContext(child);
        try {
            runPluginBody(vm, plugin, ctxVal, cfg);
        } catch (...) {
            disposeWithVM(vm, child);
            throw;
        }
        return makeFork(child, nullptr, st);
    });
    add("inject", [st](VM& vm, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: ctx.inject(deps, callback, config=None)");
        bool ok = false;
        auto deps = normDeps(a.pos[0], ok);
        if (!ok) throw RuntimeError("TypeError: deps 须为服务名或服务名列表");
        auto inj = std::make_shared<Injection>();
        inj->deps = deps;
        inj->fn = a.pos[1];
        inj->config = a.pos.size() >= 3 ? a.pos[2] : Value();
        inj->owner = st;
        st->injections.push_back(inj);
        reevaluate(vm, rootOf(st));
        return makeFork(inj->child, inj, st);
    });
    add("logger", [](VM&, CallArgs& a) -> Value {
        std::string name = a.pos.empty() ? "cordis" : argStr(a.pos[0]);
        auto* lg = new InstanceObj();
        static ClassObj* loggerCls = [] {
            auto* c = new ClassObj();
            c->name = "Logger";
            c->isBuiltin = false;
            return c;
        }();
        lg->setClass(loggerCls);
        auto addLog = [&](const char* lvl) {
            auto* f = new FuncObj();
            f->name = lvl;
            f->native = [name, lvl](VM&, CallArgs& ca) -> Value {
                std::string msg;
                for (size_t i = 0; i < ca.pos.size(); i++) {
                    if (i) msg += " ";
                    msg += strValue(ca.pos[i]);
                }
                fprintf(stderr, "[%s] %s: %s\n", lvl, name.c_str(), msg.c_str());
                return Value();
            };
            lg->setAttr(internUid(lvl), Value(f));
        };
        addLog("info"); addLog("warn"); addLog("error"); addLog("debug");
        return Value(lg);
    });
    return Value(inst);
}

static Value makeFork(const std::shared_ptr<CordisState>& childState,
                      const std::shared_ptr<Injection>& inj,
                      const std::shared_ptr<CordisState>& owner) {
    auto* inst = new InstanceObj();
    struct FState {
        std::shared_ptr<CordisState> child;
        std::shared_ptr<Injection> inj;
        std::weak_ptr<CordisState> owner;
        bool disposed = false;
    };
    auto fs = std::make_shared<FState>();
    fs->child = childState;
    fs->inj = inj;
    fs->owner = owner;
    if (inj && inj->child) fs->child = inj->child;
    // 每个 Fork 一个轻量子类，使 ctx 属性可以随延迟注入动态解析
    {
        auto* fcls = new ClassObj();
        fcls->name = "Fork";
        fcls->isBuiltin = false;
        auto* ga = new FuncObj();
        ga->name = "__getattr__";
        ga->native = [fs](VM&, CallArgs& a) -> Value {
            // BoundMethod 统一注入 self：pos = [self, name]
            std::string nm = a.pos.size() >= 2 ? argStr(a.pos[1])
                            : (a.pos.empty() ? std::string() : argStr(a.pos[0]));
            if (nm != "ctx")
                throw RuntimeError(strfmt("AttributeError: 'Fork' 没有属性 '", nm, "'"));
            if (!fs->child && fs->inj && fs->inj->child) fs->child = fs->inj->child;
            if (fs->disposed || !fs->child) return Value();
            return makeContext(fs->child);
        };
        fcls->methods[LAX_UID("__getattr__")] = Value(ga);
        inst->setClass(fcls);
    }
    auto* marker = new FuncObj();
    marker->name = "__cordis_fork__";
    marker->native = [](VM&, CallArgs&) -> Value { return Value(); };
    marker->data = fs;
    inst->setAttr(forkMarkerUid(), Value(marker));
    auto add = [&](const char* name, NativeFunction fn) {
        auto* f = new FuncObj();
        f->name = name;
        f->native = std::move(fn);
        inst->setAttr(internUid(name), Value(f));
    };
    add("dispose", [fs](VM& vm, CallArgs&) -> Value {
        if (fs->disposed) return Value();
        fs->disposed = true;
        if (fs->inj) {
            fs->inj->active = false;
            if (auto ow = fs->inj->owner.lock()) {
                auto& v = ow->injections;
                v.erase(std::remove(v.begin(), v.end(), fs->inj), v.end());
            }
            if (fs->inj->child) disposeWithVM(vm, fs->inj->child);
            fs->inj->child.reset();
            fs->child.reset();
        } else if (fs->child) {
            disposeWithVM(vm, fs->child);
            if (auto p = fs->child->parent.lock()) {
                auto& kids = p->children;
                kids.erase(std::remove(kids.begin(), kids.end(), fs->child), kids.end());
            }
            fs->child.reset();
        }
        return Value();
    });
    add("is_active", [fs](VM&, CallArgs&) -> Value { return Value(!fs->disposed); });
    return Value(inst);
}

} // namespace

ModuleObj* createCordisModule(VM& vm) {
    auto* m = new ModuleObj("cordis");
    vm.registerBuiltinInModule(m, "Context", [](VM&, CallArgs&) -> Value {
        auto st = std::make_shared<CordisState>();
        st->label = "root";
        return makeContext(st);
    });
    return m;
}

} // namespace lax
