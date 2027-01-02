// reactive.cpp - Vue 风格原生响应式原语（语言内核，不是标准库包）。
//
// 组成：
//   ref(v) / reactive(dict) / computed(fn) / watch(src, cb) / watch_effect(fn)
//   create_app(component).mount(target) —— 模板编译（{{expr}} / :attr 动态绑定 /
//   @evt 事件监听器 / v-bind 对象展开（动态绑定多个值）/ v-if / v-for /
//   v-model 双向绑定）渲染为虚拟节点树；响应式数据变化自动重渲染。
//   define_model() 双向绑定（组件 setup 内使用，父模板 v-model 同步）；
//   h(tag, props, children) 渲染函数；vnode.fire(event, ...) 触发事件。
//
// 实现：Ref/Computed/Reactive/VNode/App 都是「原生类 + 实例」，属性读写复用
// loadAttr/storeAttr 的 __get_<name>/__set_<name> 属性分发（见 obj.cpp/vm.cpp）。
// 依赖追踪：全局副作用栈 + 订阅表；track(key) 记录栈顶 effect，trigger(key) 重放。
#include "reactive.h"
#include "obj.h"
#include "vm.h"

#include <unordered_map>
#include <functional>

namespace lax {

// ---------------------------------------------------------------- 依赖追踪

static std::unordered_map<uint64_t, std::vector<Value>>& depMap() {
    static std::unordered_map<uint64_t, std::vector<Value>> m;
    return m;
}
static std::vector<Value>& activeEffects() {
    static std::vector<Value> s;
    return s;
}
static uint64_t effectIdOf(const Value& e) {
    return e.isObj() ? (uint64_t)(uintptr_t)e.u.obj : (uint64_t)(uintptr_t)&e;
}
static uint64_t depKey(const void* obj, const std::string& key) {
    uint64_t h = (uint64_t)(uintptr_t)obj;
    for (char c : key) h = h * 131 + (uint8_t)c;
    return h ? h : 1;
}
static void trackKey(uint64_t key) {
    auto& st = activeEffects();
    if (st.empty()) return;
    Value eff = st.back();
    auto& subs = depMap()[key];
    uint64_t id = effectIdOf(eff);
    for (auto& s : subs)
        if (effectIdOf(s) == id) return;
    subs.push_back(eff);
}
static bool isComputedV(const Value& v);

static void triggerKey(VM& vm, uint64_t key) {
    auto it = depMap().find(key);
    if (it == depMap().end()) return;
    std::vector<Value> subs = it->second;
    for (auto& eff : subs) {
        if (isComputedV(eff)) {
            // computed：只标脏，级联触发自己的订阅者（不在这里重算）
            auto* inst = static_cast<InstanceObj*>(eff.u.obj);
            inst->setAttr(internUid("dirty"), Value(true));
            triggerKey(vm, depKey(inst, "value"));
            continue;
        }
        CallArgs none;
        vm.callValue(eff, none);
    }
}
static void untrackEffect(const Value& eff) {
    uint64_t id = effectIdOf(eff);
    for (auto& [k, subs] : depMap()) {
        subs.erase(std::remove_if(subs.begin(), subs.end(),
                                  [&](const Value& s) { return effectIdOf(s) == id; }),
                   subs.end());
    }
}
template <class F>
static Value runTracked(VM& vm, const Value& eff, F&& fn) {
    activeEffects().push_back(eff);
    struct Pop {
        ~Pop() { activeEffects().pop_back(); }
    } popper;
    (void)popper;
    return fn();
}

// ---------------------------------------------------------------- 基础工具

static FuncObj* makeNative(const char* name,
                           std::function<Value(VM&, CallArgs&)> fn) {
    auto* f = new FuncObj();
    f->name = name;
    f->native = std::move(fn);
    return f;
}
static InstanceObj* newInstance(ClassObj* cls) {
    auto* inst = new InstanceObj();
    inst->setClass(cls);
    return inst;
}
static Value* instAttr(InstanceObj* inst, const char* k) {
    return inst->attr(internUid(k));
}
static void setInst(InstanceObj* inst, const char* k, const Value& v) {
    inst->setAttr(internUid(k), v);
}
static bool isClassNamed(const Value& v, const char* name) {
    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return false;
    auto* inst = static_cast<InstanceObj*>(v.u.obj);
    return inst->cls && inst->cls->name == name;
}
static bool isComputedV(const Value& v) { return isClassNamed(v, "VueComputed"); }
static bool isRefLikeV(const Value& v) {
    return isClassNamed(v, "VueRef") || isClassNamed(v, "VueComputed");
}

static ClassObj* makeRefClass() {
    auto* cls = new ClassObj();
    cls->name = "VueRef";
    cls->methods[internUid("__get_value")] = Value(makeNative("__get_value",
        [](VM& vm, CallArgs& a) -> Value {
            auto* inst = static_cast<InstanceObj*>(a.pos[0].u.obj);
            trackKey(depKey(inst, "value"));
            if (Value* v = instAttr(inst, "v")) {
                return *v;
            }
            return Value();
        }));
    cls->methods[internUid("__set_value")] = Value(makeNative("__set_value",
        [](VM& vm, CallArgs& a) -> Value {
            auto* inst = static_cast<InstanceObj*>(a.pos[0].u.obj);
            inst->setAttr(internUid("v"), a.pos[1]);
            triggerKey(vm, depKey(inst, "value"));
            return Value();
        }));
    cls->methods[internUid("__repr__")] = Value(makeNative("__repr__",
        [](VM& vm, CallArgs& a) -> Value {
            auto* inst = static_cast<InstanceObj*>(a.pos[0].u.obj);
            Value v = instAttr(inst, "v") ? *instAttr(inst, "v") : Value();
            return Value(makeStr(strfmt("ref(", strValue(v), ")")));
        }));
    return cls;
}

static ClassObj* makeComputedClass() {
    auto* cls = new ClassObj();
    cls->name = "VueComputed";
    cls->methods[internUid("__get_value")] = Value(makeNative("__get_value",
        [](VM& vm, CallArgs& a) -> Value {
            auto* inst = static_cast<InstanceObj*>(a.pos[0].u.obj);
            trackKey(depKey(inst, "value"));
            Value* dirty = instAttr(inst, "dirty");
            if (dirty && truthy(*dirty)) {
                Value fn = instAttr(inst, "fn") ? *instAttr(inst, "fn") : Value();
                Value selfV = a.pos[0];
                Value result = runTracked(vm, selfV, [&]() {
                    CallArgs none;
                    return vm.callValue(fn, none);
                });
                setInst(inst, "v", result);
                setInst(inst, "dirty", Value(false));
            }
            return instAttr(inst, "v") ? *instAttr(inst, "v") : Value();
        }));
    cls->methods[internUid("__set_value")] = Value(makeNative("__set_value",
        [](VM& vm, CallArgs& a) -> Value {
            throw RuntimeError("TypeError: computed 是只读的，不能赋值");
        }));
    cls->methods[internUid("__repr__")] = Value(makeNative("__repr__",
        [](VM& vm, CallArgs& a) -> Value {
            return Value(makeStr(strfmt("computed@", (void*)a.pos[0].u.obj)));
        }));
    return cls;
}

static ClassObj* makeReactiveClass() {
    auto* cls = new ClassObj();
    cls->name = "VueReactive";
    cls->methods[internUid("__getitem__")] = Value(makeNative("__getitem__",
        [](VM& vm, CallArgs& a) -> Value {
            auto* inst = static_cast<InstanceObj*>(a.pos[0].u.obj);
            std::string key = strValue(a.pos[1]);
            trackKey(depKey(inst, key));
            Value* data = instAttr(inst, "data");
            if (!data || !data->isObj() || data->u.obj->type != ObjType::Dict)
                return Value();
            Value out;
            if (data->as<DictObj>()->getStr(key, out)) return out;
            return Value();
        }));
    cls->methods[internUid("__setitem__")] = Value(makeNative("__setitem__",
        [](VM& vm, CallArgs& a) -> Value {
            auto* inst = static_cast<InstanceObj*>(a.pos[0].u.obj);
            std::string key = strValue(a.pos[1]);
            Value* data = instAttr(inst, "data");
            if (!data || !data->isObj() || data->u.obj->type != ObjType::Dict)
                throw RuntimeError("TypeError: reactive 目标必须是字典");
            data->as<DictObj>()->setStr(key, a.pos[2]);
            triggerKey(vm, depKey(inst, key));
            return Value();
        }));
    cls->methods[internUid("__repr__")] = Value(makeNative("__repr__",
        [](VM& vm, CallArgs& a) -> Value {
            auto* inst = static_cast<InstanceObj*>(a.pos[0].u.obj);
            Value* data = instAttr(inst, "data");
            return Value(makeStr(strfmt("reactive(", data ? strValue(*data) : "{}", ")")));
        }));
    return cls;
}

// ---------------------------------------------------------------- 模板解析

struct TplNode {
    bool isText = false;
    std::string text;
    std::string tag;
    std::vector<std::pair<std::string, std::string>> attrs;
    std::vector<TplNode> kids;
};

static bool parseTpl(const std::string& src, size_t& i, std::vector<TplNode>& out,
                     std::string& err) {
    while (i < src.size()) {
        if (src[i] == '<') {
            if (i + 1 < src.size() && src[i + 1] == '/') {
                size_t gt = src.find('>', i);
                if (gt == std::string::npos) { err = "模板标签未闭合"; return false; }
                i = gt + 1;
                return true;   // 闭合：结束当前层级
            }
            if (i + 3 < src.size() && src.compare(i, 4, "<!--") == 0) {
                size_t end = src.find("-->", i);
                if (end == std::string::npos) { err = "模板注释未闭合"; return false; }
                i = end + 3;
                continue;
            }
            size_t j = i + 1;
            while (j < src.size() && (isalnum((unsigned char)src[j]) ||
                                      src[j] == '_' || src[j] == '-'))
                j++;
            TplNode node;
            node.tag = src.substr(i + 1, j - i - 1);
            if (node.tag.empty()) { err = "模板标签名为空"; return false; }
            bool selfClosed = false;
            while (j < src.size()) {
                while (j < src.size() && isspace((unsigned char)src[j])) j++;
                if (j >= src.size()) { err = "模板标签未闭合"; return false; }
                if (src[j] == '>') { j++; break; }
                if (src[j] == '/' && j + 1 < src.size() && src[j + 1] == '>') {
                    j += 2;
                    selfClosed = true;
                    break;
                }
                std::string name;
                while (j < src.size() && src[j] != '=' && src[j] != '>' &&
                       !isspace((unsigned char)src[j]))
                    name += src[j++];
                std::string value;
                if (j < src.size() && src[j] == '=') {
                    j++;
                    if (j < src.size() && (src[j] == '"' || src[j] == '\'')) {
                        char q = src[j++];
                        while (j < src.size() && src[j] != q) value += src[j++];
                        if (j < src.size()) j++;
                    } else {
                        while (j < src.size() && !isspace((unsigned char)src[j]) &&
                               src[j] != '>')
                            value += src[j++];
                    }
                }
                node.attrs.push_back({name, value});
            }
            if (!selfClosed) {
                std::vector<TplNode> kids;
                if (!parseTpl(src, j, kids, err)) return false;
                node.kids = std::move(kids);
            }
            out.push_back(std::move(node));
            i = j;
        } else {
            TplNode node;
            node.isText = true;
            size_t next = src.find('<', i);
            if (next == std::string::npos) next = src.size();
            node.text = src.substr(i, next - i);
            bool allSpace = true;
            for (char c : node.text)
                if (!isspace((unsigned char)c)) { allSpace = false; break; }
            if (!allSpace) out.push_back(std::move(node));
            i = next;
        }
    }
    return true;
}

// ---------------------------------------------------------------- 渲染上下文

struct RenderCtx {
    ModuleObj* mod = nullptr;
    Value modV;   // 强引用保活 mod（事件 handler 的 snapshot 依赖它存活）
    std::unordered_map<std::string, Value> vars;
    RenderCtx* parent = nullptr;

    Value* find(const std::string& k) {
        for (RenderCtx* c = this; c; c = c->parent) {
            auto it = c->vars.find(k);
            if (it != c->vars.end()) return &it->second;
        }
        return nullptr;
    }
    void set(const std::string& k, const Value& v) {
        if (getenv("XDBG") && k == "title") {
            const char* cn = "?";
            if (v.isObj() && v.u.obj->type == ObjType::Instance)
                cn = static_cast<InstanceObj*>(v.u.obj)->cls->name.c_str();
            fprintf(stderr, "[dbg] ctx.set('title', %s @%p) mod=%s\n",
                    cn, (void*)(v.isObj() ? v.u.obj : nullptr),
                    mod ? mod->name.c_str() : "null");
        }
        vars[k] = v;
        if (mod) mod->setGlobal(k, v);
    }
};

static InstanceObj* makeVNode(const std::string& tag);
static Value renderNodes(VM& vm, InstanceObj* app, const std::vector<TplNode>& nodes,
                         RenderCtx& ctx);
static Value evalExpr(VM& vm, RenderCtx& ctx, const std::string& expr,
                      const char* what);

// ---------------------------------------------------------------- VNode / 渲染

static ClassObj* vnodeCls = nullptr;
static ClassObj* appCls = nullptr;
static ClassObj* refClsShared = nullptr;
static ClassObj* computedClsShared = nullptr;
static ClassObj* reactiveClsShared = nullptr;

static InstanceObj* makeVNode(const std::string& tag) {
    auto* inst = newInstance(vnodeCls);
    if (getenv("XDBG")) fprintf(stderr, "[dbg] makeVNode %s @%p\n", tag.c_str(), (void*)inst);
    setInst(inst, "tag", Value(makeStr(tag)));
    setInst(inst, "props", Value(new DictObj()));
    setInst(inst, "children", Value(new ListObj()));
    return inst;
}
static DictObj* vnodeProps(InstanceObj* vn) {
    Value* p = instAttr(vn, "props");
    return p && p->isObj() ? p->as<DictObj>() : nullptr;
}
static ListObj* vnodeKids(InstanceObj* vn) {
    Value* c = instAttr(vn, "children");
    return c && c->isObj() ? c->as<ListObj>() : nullptr;
}

static std::string htmlEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

static std::string vnodeToHtml(VM& vm, const Value& vnV) {
    if (!vnV.isObj() || vnV.u.obj->type != ObjType::Instance) return strValue(vnV);
    auto* vn = static_cast<InstanceObj*>(vnV.u.obj);
    if (vn->cls != vnodeCls) return strValue(vnV);
    std::string tag = strValue(instAttr(vn, "tag") ? *instAttr(vn, "tag") : Value("div"));
    DictObj* props = vnodeProps(vn);
    ListObj* kids = vnodeKids(vn);
    std::string out = "<" + tag;
    if (props) {
        for (auto& kv : props->entries) {
            std::string key = strValue(kv.first);
            if (key.rfind("on_", 0) == 0) continue;   // 事件不出现在 HTML
            if (key.rfind("bind:", 0) == 0) key = key.substr(5);
            out += " " + key + "=\"" + htmlEscape(strValue(kv.second)) + "\"";
        }
    }
    bool voidTag = (tag == "input" || tag == "br" || tag == "img" || tag == "hr");
    out += voidTag ? " />" : ">";
    if (kids) {
        for (auto& k : kids->items) out += vnodeToHtml(vm, k);
    }
    if (!voidTag) out += "</" + tag + ">";
    return out;
}

static Value vmodelGet(VM& vm, RenderCtx& ctx, const std::string& expr) {
    Value v = evalExpr(vm, ctx, expr, "v-model");
    if (isRefLikeV(v)) {
        Value out;
        loadAttr(vm, v, "value", out);
        return out;
    }
    return v;
}
static void vmodelSet(VM& vm, RenderCtx& ctx, const std::string& expr,
                      const Value& v) {
    Value target = evalExpr(vm, ctx, expr, "v-model");
    if (isRefLikeV(target)) {
        storeAttr(vm, target, "value", v);
        return;
    }
    size_t dot = expr.rfind('.');
    if (dot == std::string::npos && expr.find('[') == std::string::npos) {
        if (getenv("XDBG")) {
            const char* cn = "?";
            if (v.isObj() && v.u.obj->type == ObjType::Instance)
                cn = static_cast<InstanceObj*>(v.u.obj)->cls->name.c_str();
            fprintf(stderr, "[dbg] vmodelSet fallback ctx.set('%s', %s) mod=%s\n",
                    expr.c_str(), cn, ctx.mod ? ctx.mod->name.c_str() : "null");
        }
        ctx.set(expr, v);
        return;
    }
    std::string base = expr.substr(0, dot);
    std::string attr = expr.substr(dot + 1);
    Value b = evalExpr(vm, ctx, base, "v-model");
    storeAttr(vm, b, attr, v);
}

static std::string renderText(VM& vm, RenderCtx& ctx, const std::string& text) {
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        size_t l = text.find("{{", i);
        if (l == std::string::npos) { out += text.substr(i); break; }
        out += text.substr(i, l - i);
        size_t r = text.find("}}", l + 2);
        if (r == std::string::npos) { out += text.substr(l); break; }
        std::string expr = text.substr(l + 2, r - l - 2);
        Value v = evalExpr(vm, ctx, expr, "插值");
        out += strValue(v);
        i = r + 2;
    }
    return out;
}

static Value renderOne(VM& vm, InstanceObj* app, const TplNode& node, RenderCtx& ctx);

static Value renderNodes(VM& vm, InstanceObj* app, const std::vector<TplNode>& nodes,
                         RenderCtx& ctx) {
    auto* list = new ListObj();
    for (auto& n : nodes) {
        Value vn = renderOne(vm, app, n, ctx);
        if (vn.isObj() && vn.u.obj->type == ObjType::List) {
            for (auto& it : vn.as<ListObj>()->items) list->items.push_back(it);
        } else if (!vn.isNone()) {
            list->items.push_back(vn);
        }
    }
    return Value(list);
}

static Value evalExpr(VM& vm, RenderCtx& ctx, const std::string& expr,
                      const char* what) {
    if (getenv("XDBG")) fprintf(stderr, "[dbg] evalExpr<%s> '%s'\n", what, expr.c_str());
    Value code = vm.doCompile(expr, "<template>", "eval");
    Value r = vm.doEval(code, ctx.mod);
    if (getenv("XDBG") && std::string(what) == "组件 v-model") {
        const char* cn = "?";
        if (r.isObj() && r.u.obj->type == ObjType::Instance)
            cn = static_cast<InstanceObj*>(r.u.obj)->cls->name.c_str();
        const char* cn2 = "?";
        Value g;
        if (ctx.mod && ctx.mod->getGlobal("title", g) &&
            g.isObj() && g.u.obj->type == ObjType::Instance)
            cn2 = static_cast<InstanceObj*>(g.u.obj)->cls->name.c_str();
        fprintf(stderr, "[dbg] evalExpr '%s' (%s) -> cls=%s @%p | mod.title=%s @%p\n",
                expr.c_str(), what, cn,
                (void*)(r.isObj() ? r.u.obj : nullptr), cn2,
                (void*)(g.isObj() ? g.u.obj : nullptr));
    }
    return r;
}
// 事件处理表达式：允许赋值语句（count.value = count.value + 1）
static Value execExpr(VM& vm, RenderCtx& ctx, const std::string& expr) {
    Value code = vm.doCompile(expr, "<template>", "exec");
    return vm.doEval(code, ctx.mod);
}

// 子组件渲染（setup() → 子上下文 → 子模板；v-model 建立双向同步）
static Value renderComponent(VM& vm, InstanceObj* app, DictObj* def,
                             const TplNode& node, RenderCtx& ctx) {
    RenderCtx child;
    child.mod = new ModuleObj("<component>");
    Value setupV;
    for (auto& kv : def->entries)
        if (strValue(kv.first) == "setup") setupV = kv.second;
    // setup 只执行一次：按组件 tag 缓存 bindings，父组件重渲染时不重复执行
    // setup（否则每次都会重新创建 ref 并重复 wire 订阅）
    Value* cached = instAttr(app, "compCache");
    if (!cached || !cached->isObj() || cached->u.obj->type != ObjType::Dict) {
        setInst(app, "compCache", Value(new DictObj()));
        cached = instAttr(app, "compCache");
    }
    DictObj* cache = static_cast<DictObj*>(cached->u.obj);
    Value bindings;
    if (!cache->getStr(node.tag, bindings) || bindings.isNone()) {
        CallArgs none;
        bindings = vm.callValue(setupV, none);
        cache->setStr(node.tag, bindings);
    }
    if (bindings.isObj() && bindings.u.obj->type == ObjType::Dict) {
        for (auto& kv : bindings.as<DictObj>()->entries)
            child.set(strValue(kv.first), kv.second);
    }
    Value tplV;
    bool hasTpl = false;
    for (auto& kv : def->entries) {
        if (strValue(kv.first) == "template") { tplV = kv.second; hasTpl = true; }
        if (strValue(kv.first) == "components") setInst(app, "components", kv.second);
    }
    if (!hasTpl)
        throw RuntimeError(strfmt("组件 '", node.tag, "' 缺少 template"));
    // v-model（父 → 子）：wire 子的 define_model ref 与父目标
    for (auto& av : node.attrs) {
        if (av.first != "v-model") continue;
        InstanceObj* modelRef = nullptr;
        for (auto& cv : child.vars) {
            if (isClassNamed(cv.second, "VueRef")) {
                auto* ri = static_cast<InstanceObj*>(cv.second.u.obj);
                Value* mk = instAttr(ri, "is_model");
                if (mk && truthy(*mk)) { modelRef = ri; break; }
            }
        }
        if (!modelRef)
            throw RuntimeError(strfmt("组件 '", node.tag,
                                      "' 的 setup 未调用 define_model()，无法 v-model"));
        Value parentTarget = evalExpr(vm, ctx, av.second, "组件 v-model");
        if (getenv("XDBG")) {
            const char* cn = "?";
            if (parentTarget.isObj() &&
                parentTarget.u.obj->type == ObjType::Instance)
                cn = static_cast<InstanceObj*>(parentTarget.u.obj)->cls->name.c_str();
            fprintf(stderr, "[dbg] wire '%s' -> cls=%s mod=%s nkeys=%zu\n",
                    av.second.c_str(), cn, ctx.mod ? ctx.mod->name.c_str() : "null",
                    ctx.mod ? ctx.mod->globals.keys.size() : 0);
        }
        if (!isRefLikeV(parentTarget))
            throw RuntimeError("组件 v-model 目标必须是 ref/computed");
        auto* pti = static_cast<InstanceObj*>(parentTarget.u.obj);
        // 同一对 (modelRef, parentTarget) 只 wire 一次，避免重复订阅叠加
        Value* wiredV = instAttr(app, "modelWired");
        if (!wiredV || !wiredV->isObj() || wiredV->u.obj->type != ObjType::Dict) {
            setInst(app, "modelWired", Value(new DictObj()));
            wiredV = instAttr(app, "modelWired");
        }
        DictObj* wired = static_cast<DictObj*>(wiredV->u.obj);
        std::string wkey = std::to_string(depKey(modelRef, "value")) + ">" +
                           std::to_string(depKey(pti, "value"));
        Value dummy;
        if (wired->getStr(wkey, dummy)) break;
        wired->setStr(wkey, Value(true));
        // 订阅闭包必须强引用（按值捕获 Value）：裸捕获 InstanceObj* 是悬空隐患
        Value modelRefV = Value::acquire(modelRef);
        Value parentTargetV = parentTarget;
        // 子 → 父（写回前值相等则短路，防止 fwd/back 互相触发死循环）
        Value fwd = Value(makeNative("modelSync", [modelRefV, parentTargetV](VM& vm2, CallArgs&) -> Value {
            Value nv, cur;
            loadAttr(vm2, modelRefV, "value", nv);
            loadAttr(vm2, parentTargetV, "value", cur);
            if (strValue(nv) == strValue(cur)) return Value();
            storeAttr(vm2, parentTargetV, "value", nv);
            return Value();
        }));
        depMap()[depKey(modelRef, "value")].push_back(fwd);
        // 父 → 子
        Value back = Value(makeNative("modelSyncBack", [modelRefV, parentTargetV](VM& vm2, CallArgs&) -> Value {
            Value nv, cur;
            loadAttr(vm2, parentTargetV, "value", nv);
            loadAttr(vm2, modelRefV, "value", cur);
            if (strValue(nv) == strValue(cur)) return Value();
            storeAttr(vm2, modelRefV, "value", nv);
            return Value();
        }));
        depMap()[depKey(pti, "value")].push_back(back);
        // 初始同步：子 defineModel 的初始值取父目标当前值（defineModel 语义）。
        // 值相同时 fwd 的短路保证不会形成回环。
        {
            Value initV;
            loadAttr(vm, parentTargetV, "value", initV);
            Value curM;
            loadAttr(vm, modelRefV, "value", curM);
            if (strValue(initV) != strValue(curM))
                storeAttr(vm, modelRefV, "value", initV);
        }
        break;
    }
    std::vector<TplNode> kids;
    size_t pos = 0;
    std::string perr;
    std::string tplStr = strValue(tplV);
    if (!parseTpl(tplStr, pos, kids, perr))
        throw RuntimeError(strfmt("组件 '", node.tag, "' 模板错误：", perr));
    return renderNodes(vm, app, kids, child);
}

static Value renderOne(VM& vm, InstanceObj* app, const TplNode& node, RenderCtx& ctx) {
    if (node.isText) return Value(makeStr(htmlEscape(renderText(vm, ctx, node.text))));
    std::string vIf, vFor, modelName, bindAll;
    for (auto& kv : node.attrs) {
        const std::string& k = kv.first;
        const std::string& v = kv.second;
        if (k == "v-if") vIf = v;
        else if (k == "v-for") vFor = v;
        else if (k == "v-model") modelName = v;
        else if (k == "v-bind") bindAll = v;
    }
    if (!vIf.empty() && !truthy(evalExpr(vm, ctx, vIf, "v-if")))
        return Value();
    // v-for："item in expr" / "(k, v) in expr"
    if (!vFor.empty()) {
        std::string var1, var2, listExpr;
        {
            size_t in = std::string::npos;
            for (size_t i = 0; i + 4 < vFor.size(); i++) {
                if (vFor.compare(i, 4, " in ") == 0) { in = i; break; }
            }
            if (in == std::string::npos)
                throw RuntimeError(strfmt("v-for 语法需要 'x in 表达式'：", vFor));
            std::string head = vFor.substr(0, in);
            listExpr = vFor.substr(in + 4);
            if (!head.empty() && head.front() == '(' && head.back() == ')') {
                std::string inner = head.substr(1, head.size() - 2);
                size_t comma = inner.find(',');
                if (comma == std::string::npos)
                    throw RuntimeError(strfmt("v-for 双变量需要 (k, v)：", vFor));
                var1 = inner.substr(0, comma);
                var2 = inner.substr(comma + 1);
            } else {
                var1 = head;
            }
            auto trim = [](std::string s) {
                size_t a = s.find_first_not_of(" \t");
                size_t b = s.find_last_not_of(" \t");
                return a == std::string::npos ? "" : s.substr(a, b - a + 1);
            };
            var1 = trim(var1);
            var2 = trim(var2);
            listExpr = trim(listExpr);
        }
        Value coll = evalExpr(vm, ctx, listExpr, "v-for");
        // 渲染子项前剥掉 v-for 属性，否则 renderOne(同一 node) 会再次进入
        // v-for 分支无限递归
        TplNode body = node;
        body.attrs.clear();
        for (auto& kv : node.attrs)
            if (kv.first != "v-for") body.attrs.push_back(kv);
        auto* outList = new ListObj();
        auto renderChild = [&](const Value& a, const Value& b) {
            RenderCtx child;
            child.parent = &ctx;
            child.vars = ctx.vars;
            child.mod = new ModuleObj("<for>");
            for (auto& kv : ctx.vars) child.mod->setGlobal(kv.first, kv.second);
            child.set(var1, a);
            if (!var2.empty()) child.set(var2, b);
            Value vn = renderOne(vm, app, body, child);
            if (vn.isObj() && vn.u.obj->type == ObjType::List) {
                for (auto& it : vn.as<ListObj>()->items) outList->items.push_back(it);
            } else if (!vn.isNone()) {
                outList->items.push_back(vn);
            }
        };
        if (coll.isObj() && coll.u.obj->type == ObjType::List) {
            int64_t idx = 0;
            for (auto& it : coll.as<ListObj>()->items) {
                if (var2.empty()) renderChild(it, Value());
                else renderChild(Value(idx), it);
                idx++;
            }
        } else if (coll.isObj() && coll.u.obj->type == ObjType::Dict) {
            for (auto& kv : coll.as<DictObj>()->entries) {
                if (var2.empty()) renderChild(kv.second, Value());
                else renderChild(kv.first, kv.second);
            }
        } else {
            throw RuntimeError("v-for 目标必须是列表或字典");
        }
        return Value(outList);
    }
    // 组件标签
    if (app) {
        Value* comps = instAttr(app, "components");
        if (comps && comps->isObj() && comps->u.obj->type == ObjType::Dict) {
            Value def;
            if (comps->as<DictObj>()->getStr(node.tag, def)) {
                if (!def.isObj() || def.u.obj->type != ObjType::Dict)
                    throw RuntimeError(strfmt("组件 '", node.tag, "' 定义必须是字典"));
                return renderComponent(vm, app, def.as<DictObj>(), node, ctx);
            }
        }
    }
    // 普通元素
    auto* vn = makeVNode(node.tag);
    DictObj* props = vnodeProps(vn);
    // v-bind 对象展开：动态绑定多个值
    if (!bindAll.empty()) {
        Value obj = evalExpr(vm, ctx, bindAll, "v-bind");
        if (obj.isObj() && obj.u.obj->type == ObjType::Dict) {
            for (auto& kv : obj.as<DictObj>()->entries)
                props->set(kv.first, kv.second);
        } else {
            throw RuntimeError("v-bind 目标必须是字典");
        }
    }
    for (auto& kv : node.attrs) {
        const std::string& k = kv.first;
        const std::string& raw = kv.second;
        if (k == "v-if" || k == "v-for" || k == "v-bind") continue;
        if (k.rfind(":", 0) == 0 || k.rfind("v-bind:", 0) == 0) {
            std::string name = (k[0] == ':') ? k.substr(1) : k.substr(7);
            props->setStr(name, evalExpr(vm, ctx, raw, "属性绑定"));
        } else if (k.rfind("@", 0) == 0 || k.rfind("v-on:", 0) == 0) {
            std::string name = (k[0] == '@') ? "on_" + k.substr(1) : "on_" + k.substr(5);
            auto snap2 = std::make_shared<RenderCtx>();
            snap2->mod = ctx.mod;
            snap2->modV = Value::acquire(ctx.mod);   // 保活：渲染结束后 mod 仍存活
            snap2->vars = ctx.vars;
            auto* handlerFn = new FuncObj();
            handlerFn->name = "eventHandler";
            handlerFn->native = [snap2, raw](VM& vm2, CallArgs& a) -> Value {
                RenderCtx c2;
                c2.mod = snap2->mod;
                c2.vars = snap2->vars;
                return execExpr(vm2, c2, raw);
            };
            props->setStr(name, Value(handlerFn));
        } else if (k == "v-model") {
            // 原生元素双向绑定：value ← 目标；input 事件写回目标
            props->setStr("value", vmodelGet(vm, ctx, modelName));
            auto snapshot = std::make_shared<RenderCtx>();
            snapshot->mod = ctx.mod;
            snapshot->modV = Value::acquire(ctx.mod);   // 保活：渲染结束后 mod 仍存活
            snapshot->vars = ctx.vars;
            std::string expr = modelName;
            auto* handler = new FuncObj();
            handler->name = "vmodelInput";
            handler->native = [snapshot, expr](VM& vm2, CallArgs& a) -> Value {
                Value nv = a.pos.size() > 0 ? a.pos[0] : Value();
                RenderCtx c2;
                c2.mod = snapshot->mod;
                c2.vars = snapshot->vars;
                vmodelSet(vm2, c2, expr, nv);
                return Value();
            };
            props->setStr("on_input", Value(handler));
        } else {
            props->setStr(k, Value(makeStr(raw)));
        }
    }
    // 子节点
    auto* kidsV = vnodeKids(vn);
    for (auto& k : node.kids) {
        Value cv = renderOne(vm, app, k, ctx);
        if (cv.isObj() && cv.u.obj->type == ObjType::List) {
            for (auto& it : cv.as<ListObj>()->items) kidsV->items.push_back(it);
        } else if (!cv.isNone()) {
            kidsV->items.push_back(cv);
        }
    }
    return Value(vn);
}

// ---------------------------------------------------------------- App

static void runAppEffect(VM& vm, InstanceObj* app) {
    Value* eff = instAttr(app, "effect");
    if (eff && eff->isObj() && eff->u.obj->type == ObjType::Func) {
        untrackEffect(*eff);
        CallArgs none;
        // 压入 effect 栈：渲染期间模板表达式读 ref/computed 会 track 到本 effect
        runTracked(vm, *eff, [&]() { return vm.callValue(*eff, none); });
    }
}

static Value makeRenderEffect(VM& vm, InstanceObj* app) {
    return Value(makeNative("renderEffect", [app](VM& vm2, CallArgs&) -> Value {
        Value* busy = instAttr(app, "rendering");
        if (busy && truthy(*busy)) return Value();
        setInst(app, "rendering", Value(true));
        Value* comp = instAttr(app, "component");
        if (!comp || !comp->isObj() || comp->u.obj->type != ObjType::Dict) {
            if (getenv("XDBG"))
                fprintf(stderr, "[dbg] renderEffect app=%p comp=%p nattr=\n",
                        (void*)app, (void*)(comp ? comp->u.obj : nullptr));
            throw RuntimeError("create_app 的 component 必须是字典");
        }
        auto* def = comp->as<DictObj>();
        // 上下文：setup() 绑定 + data（reactive 包装后逐键绑定）
        auto* mod = new ModuleObj("<app>");
        RenderCtx ctx;
        ctx.mod = mod;
        // setup() 只执行一次：绑定（ref/computed/函数）缓存在 app 上，重渲染复用
        Value* cachedBindings = instAttr(app, "bindings");
        if (cachedBindings && cachedBindings->isObj() &&
            cachedBindings->u.obj->type == ObjType::Dict) {
            for (auto& kv : cachedBindings->as<DictObj>()->entries)
                ctx.set(strValue(kv.first), kv.second);
        } else {
            Value setupV;
            for (auto& kv : def->entries)
                if (strValue(kv.first) == "setup") setupV = kv.second;
            if (setupV.isObj() && setupV.u.obj->type == ObjType::Func) {
                CallArgs none;
                Value bindings = vm2.callValue(setupV, none);
                if (bindings.isObj() && bindings.u.obj->type == ObjType::Dict) {
                    auto* store = new DictObj();
                    for (auto& kv : bindings.as<DictObj>()->entries) {
                        ctx.set(strValue(kv.first), kv.second);
                        store->set(kv.first, kv.second);
                    }
                    setInst(app, "bindings", Value(store));
                }
            }
        }
        Value dataV;
        for (auto& kv : def->entries)
            if (strValue(kv.first) == "data") dataV = kv.second;
        if (dataV.isObj() && dataV.u.obj->type == ObjType::Dict) {
            Value* proxy = instAttr(app, "dataProxy");
            if (!proxy || proxy->isNone()) {
                auto* ri = newInstance(reactiveClsShared);
                setInst(ri, "data", dataV);
                setInst(app, "dataProxy", Value(ri));
                proxy = instAttr(app, "dataProxy");
            }
            for (auto& kv : dataV.as<DictObj>()->entries)
                ctx.set(strValue(kv.first), kv.second);
            // data 键变化触发重渲染：订阅每个键
            for (auto& kv : dataV.as<DictObj>()->entries) {
                auto* di = static_cast<InstanceObj*>(proxy->u.obj);
                uint64_t key = depKey(di, strValue(kv.first));
                Value renderEff = instAttr(app, "effect") ? *instAttr(app, "effect")
                                                          : Value();
                if (renderEff.isObj()) {
                    auto& subs = depMap()[key];
                    uint64_t id = effectIdOf(renderEff);
                    bool seen = false;
                    for (auto& s : subs)
                        if (effectIdOf(s) == id) { seen = true; break; }
                    if (!seen) subs.push_back(renderEff);
                }
            }
        }
        for (auto& kv : def->entries)
            if (strValue(kv.first) == "components") setInst(app, "components", kv.second);
        Value tplV;
        for (auto& kv : def->entries)
            if (strValue(kv.first) == "template") tplV = kv.second;
        if (tplV.isNone())
            throw RuntimeError("create_app 的 component 缺少 template");
        std::vector<TplNode> nodes;
        size_t pos = 0;
        std::string perr;
        if (!parseTpl(strValue(tplV), pos, nodes, perr))
            throw RuntimeError(strfmt("模板解析错误：", perr));
        Value tree = renderNodes(vm2, app, nodes, ctx);
        // 单根模板：直接取唯一根节点
        if (tree.isObj() && tree.u.obj->type == ObjType::List &&
            tree.as<ListObj>()->items.size() == 1) {
            Value root = tree.as<ListObj>()->items[0];   // 先拷贝（引用计数 +1）再替换
            tree = root;
        }
        if (getenv("XDBG")) {
            Value* oldTree = instAttr(app, "tree");
            if (oldTree && oldTree->isObj() && oldTree->u.obj->type == ObjType::Instance) {
                auto* ot = static_cast<InstanceObj*>(oldTree->u.obj);
                fprintf(stderr, "[dbg] setTree new=%p old=%p old.slots:", (void*)tree.u.obj, (void*)ot);
                for (auto& v : ot->slots) {
                    if (v.isObj() && v.u.obj->type == ObjType::Instance) {
                        auto* iv = static_cast<InstanceObj*>(v.u.obj);
                        Value* tg = iv->attr(internUid("tag"));
                        fprintf(stderr, " inst[%s@%p]",
                                tg ? strValue(*tg).c_str() : (iv->cls ? iv->cls->name.c_str() : "?"),
                                (void*)iv);
                    } else if (v.isObj() && v.u.obj->type == ObjType::List) {
                        fprintf(stderr, " list[");
                        for (auto& it : v.as<ListObj>()->items)
                            if (it.isObj() && it.u.obj->type == ObjType::Instance)
                                fprintf(stderr, "%p ", (void*)it.u.obj);
                        fprintf(stderr, "]");
                    } else if (v.isObj() && v.u.obj->type == ObjType::Dict) {
                        fprintf(stderr, " dict[");
                        for (auto& p : v.as<DictObj>()->entries)
                            if (p.second.isObj() && p.second.u.obj->type == ObjType::Instance)
                                fprintf(stderr, "%p ", (void*)p.second.u.obj);
                        fprintf(stderr, "]");
                    } else {
                        fprintf(stderr, " val");
                    }
                }
                fprintf(stderr, "\n");
            }
        }
        setInst(app, "tree", tree);
        std::string htmlOut = vnodeToHtml(vm2, tree);
        setInst(app, "html", Value(makeStr(htmlOut)));
        setInst(app, "rendering", Value(false));
        return Value();
    }));
}

// ---------------------------------------------------------------- 模块注册

// obj.cpp 的 VueReactive 动态属性转发走这三个入口（键级订阅）
void appTrackKey(uint64_t key) { trackKey(key); }
void appTriggerKey(VM& vm, uint64_t key) { triggerKey(vm, key); }
uint64_t appDepKey(const void* obj, const std::string& key) { return depKey(obj, key); }

ModuleObj* createAppModule(VM& vm) {
    auto* m = new ModuleObj("app");

    if (!vnodeCls) {
        refClsShared = makeRefClass();
        computedClsShared = makeComputedClass();
        reactiveClsShared = makeReactiveClass();

        vnodeCls = new ClassObj();
        vnodeCls->name = "VNode";
        vnodeCls->methods[internUid("fire")] = Value(makeNative("fire",
            [](VM& vm2, CallArgs& a) -> Value {
                if (a.pos.empty() || !a.pos[0].isObj() ||
                    a.pos[0].u.obj->type != ObjType::Instance)
                    throw RuntimeError("fire 需要 VNode");
                auto* vn = static_cast<InstanceObj*>(a.pos[0].u.obj);
                std::string event = a.pos.size() > 1 ? strValue(a.pos[1]) : "";
                DictObj* props = vnodeProps(vn);
                if (!props) throw RuntimeError("fire 目标不是 VNode");
                Value handler;
                if (!props->getStr("on_" + event, handler))
                    throw RuntimeError(strfmt("VNode <", strValue(*instAttr(vn, "tag")),
                                              "> 没有监听事件 '", event, "'"));
                CallArgs rest;
                for (size_t i = 2; i < a.pos.size(); i++) rest.pos.push_back(a.pos[i]);
                Value r = vm2.callValue(handler, rest);
                // 事件可能改状态：同步刷新所属 app（fire 返回后 html 即最新）
                Value* rootApp = instAttr(vn, "app");
                if (rootApp && rootApp->isObj() && rootApp->u.obj->type == ObjType::Instance)
                    runAppEffect(vm2, static_cast<InstanceObj*>(rootApp->u.obj));
                return r;
            }));
        vnodeCls->methods[internUid("html")] = Value(makeNative("html",
            [](VM& vm2, CallArgs& a) -> Value {
                return Value(makeStr(vnodeToHtml(vm2, a.pos[0])));
            }));

        appCls = new ClassObj();
        appCls->name = "VueApp";
        appCls->methods[internUid("mount")] = Value(makeNative("mount",
            [](VM& vm2, CallArgs& a) -> Value {
                auto* app = static_cast<InstanceObj*>(a.pos[0].u.obj);
                Value* eff = instAttr(app, "effect");
                if (!eff || eff->isNone()) setInst(app, "effect", makeRenderEffect(vm2, app));
                runAppEffect(vm2, app);
                Value* tree = instAttr(app, "tree");
                Value root = tree ? *tree : Value();
                // 标记整棵树所属 app（fire 后同步刷新用）
                std::function<void(const Value&)> mark = [&](const Value& v) {
                    if (!v.isObj() || v.u.obj->type != ObjType::Instance) return;
                    auto* inst = static_cast<InstanceObj*>(v.u.obj);
                    if (inst->cls == vnodeCls) {
                        // Value(Obj*) 是接管语义：同一 app 裸指针会被多个 VNode
                        // 各「接管」一次，树析构时连环 decref → app 被提前释放。
                        // 必须 acquire 显式 +1。
                        setInst(inst, "app", Value::acquire(app));
                        if (auto* kids = vnodeKids(inst))
                            for (auto& k : kids->items) mark(k);
                    }
                };
                mark(root);
                return root;
            }));
        appCls->methods[internUid("force_update")] = Value(makeNative("force_update",
            [](VM& vm2, CallArgs& a) -> Value {
                runAppEffect(vm2, static_cast<InstanceObj*>(a.pos[0].u.obj));
                return Value();
            }));
        appCls->methods[internUid("__repr__")] = Value(makeNative("__repr__",
            [](VM& vm2, CallArgs& a) -> Value {
                auto* app = static_cast<InstanceObj*>(a.pos[0].u.obj);
                Value* html = instAttr(app, "html");
                return Value(makeStr(strfmt("<App>", html ? strValue(*html) : "")));
            }));
    }
    m->setGlobal("Ref", Value::acquire(refClsShared));
    m->setGlobal("Computed", Value::acquire(computedClsShared));
    m->setGlobal("Reactive", Value::acquire(reactiveClsShared));
    m->setGlobal("VNode", Value::acquire(vnodeCls));
    m->setGlobal("App", Value::acquire(appCls));

    auto makeRef = [](CallArgs& a) -> Value {
        auto* inst = newInstance(refClsShared);
        setInst(inst, "v", a.pos.size() > 0 ? a.pos[0] : Value());
        setInst(inst, "is_ref", Value(true));
        return Value(inst);
    };
    vm.registerBuiltinInModule(m, "ref", [makeRef](VM&, CallArgs& a) -> Value {
        return makeRef(a);
    });
    vm.registerBuiltinInModule(m, "define_model", [makeRef](VM&, CallArgs& a) -> Value {
        Value r = makeRef(a);
        setInst(static_cast<InstanceObj*>(r.u.obj), "is_model", Value(true));
        return r;
    });
    // camelCase 别名（Vue 原名）
    vm.registerBuiltinInModule(m, "defineModel", [makeRef](VM&, CallArgs& a) -> Value {
        Value r = makeRef(a);
        setInst(static_cast<InstanceObj*>(r.u.obj), "is_model", Value(true));
        return r;
    });
    vm.registerBuiltinInModule(m, "computed", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("computed(fn) 需要一个函数");
        auto* inst = newInstance(computedClsShared);
        setInst(inst, "fn", a.pos[0]);
        setInst(inst, "dirty", Value(true));
        setInst(inst, "is_computed", Value(true));
        return Value(inst);
    });
    vm.registerBuiltinInModule(m, "reactive", [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !a.pos[0].isObj() ||
            a.pos[0].u.obj->type != ObjType::Dict)
            throw RuntimeError("reactive(d) 需要一个字典");
        auto* inst = newInstance(reactiveClsShared);
        setInst(inst, "data", a.pos[0]);
        return Value(inst);
    });
    vm.registerBuiltinInModule(m, "is_ref", [](VM&, CallArgs& a) -> Value {
        return Value(a.pos.size() > 0 && isRefLikeV(a.pos[0]));
    });
    // watch(source, cb)：source 变化时 cb(new, old)；返回 stop()
    vm.registerBuiltinInModule(m, "watch", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() != 2)
            throw RuntimeError("watch(source, cb) 需要两个参数");
        Value src = a.pos[0];
        Value cb = a.pos[1];
        if (!isRefLikeV(src))
            throw RuntimeError("watch 目前支持 ref/computed 作为 source");
        auto* si = static_cast<InstanceObj*>(src.u.obj);
        auto lastPtr = std::make_shared<Value>(
            instAttr(si, "v") ? *instAttr(si, "v") : Value());
        Value eff = Value(makeNative("watchEffect", [cb, si, lastPtr](VM& vm2, CallArgs&) -> Value {
            Value* v = instAttr(si, "v");
            Value nv = v ? *v : Value();
            CallArgs ca;
            ca.pos.push_back(nv);
            ca.pos.push_back(*lastPtr);
            vm2.callValue(cb, ca);
            *lastPtr = nv;
            return Value();
        }));
        depMap()[depKey(si, "value")].push_back(eff);
        auto stopFlag = std::make_shared<bool>(false);
        return Value(makeNative("watchStop", [eff, stopFlag](VM&, CallArgs&) -> Value {
            if (!*stopFlag) {
                untrackEffect(eff);
                *stopFlag = true;
            }
            return Value();
        }));
    });
    // watch_effect(fn)：立即执行并收集依赖；返回 stop()
    vm.registerBuiltinInModule(m, "watch_effect", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.empty())
            throw RuntimeError("watch_effect(fn) 需要一个函数");
        Value fn = a.pos[0];
        Value eff = Value(makeNative("watchEffect", [fn](VM& vm3, CallArgs&) -> Value {
            CallArgs none;
            return runTracked(vm3, fn, [&]() { return vm3.callValue(fn, none); });
        }));
        CallArgs none;
        vm2.callValue(eff, none);
        auto stopFlag = std::make_shared<bool>(false);
        // runTracked 内部登记的是用户回调 fn 的 effectId，stop 必须按同一个 id 取消订阅
        return Value(makeNative("watchStop", [fn, stopFlag](VM&, CallArgs&) -> Value {
            if (!*stopFlag) {
                untrackEffect(fn);
                *stopFlag = true;
            }
            return Value();
        }));
    });
    {
        Value watchEffectFn;
        if (!m->getGlobal("watch_effect", watchEffectFn))
            throw RuntimeError("内部错误：watch_effect 未注册");
        Value impl = watchEffectFn;
        vm.registerBuiltinInModule(m, "watchEffect", [impl](VM& vm2, CallArgs& a) -> Value {
            return vm2.callValue(impl, a);
        });
    }
    auto createAppImpl = [](VM&, CallArgs& a) -> Value {
        if (a.pos.empty() || !a.pos[0].isObj() ||
            a.pos[0].u.obj->type != ObjType::Dict)
            throw RuntimeError("create_app(component) 需要组件字典");
        auto* app = newInstance(appCls);
        if (getenv("XDBG")) fprintf(stderr, "[dbg] create_app app=%p\n", (void*)app);
        setInst(app, "component", a.pos[0]);
        setInst(app, "components", Value(new DictObj()));
        setInst(app, "rendering", Value(false));
        setInst(app, "dataProxy", Value());
        setInst(app, "effect", Value());
        setInst(app, "tree", Value());
        setInst(app, "html", Value(""));
        setInst(app, "bindings", Value());
        return Value(app);
    };
    vm.registerBuiltinInModule(m, "create_app", [createAppImpl](VM& v, CallArgs& a) -> Value {
        return createAppImpl(v, a);
    });
    vm.registerBuiltinInModule(m, "createApp", [createAppImpl](VM& v, CallArgs& a) -> Value {
        return createAppImpl(v, a);
    });
    // h(tag, props=None, children=None)：渲染函数用
    vm.registerBuiltinInModule(m, "h", [](VM&, CallArgs& a) -> Value {
        auto* vn = makeVNode(a.pos.size() > 0 ? strValue(a.pos[0]) : "div");
        DictObj* props = vnodeProps(vn);
        if (a.pos.size() > 1 && a.pos[1].isObj() &&
            a.pos[1].u.obj->type == ObjType::Dict) {
            for (auto& kv : a.pos[1].as<DictObj>()->entries) props->set(kv.first, kv.second);
        }
        ListObj* kids = vnodeKids(vn);
        if (a.pos.size() > 2) {
            Value c = a.pos[2];
            if (c.isObj() && c.u.obj->type == ObjType::List) {
                for (auto& it : c.as<ListObj>()->items) kids->items.push_back(it);
            } else if (!c.isNone()) {
                kids->items.push_back(c);
            }
        }
        return Value(vn);
    });
    vm.registerBuiltinInModule(m, "next_tick", [](VM&, CallArgs&) -> Value {
        return Value();
    });

    auto* all = new ListObj();
    for (const char* n : {"ref", "reactive", "computed", "watch", "watch_effect",
                          "watchEffect", "create_app", "createApp", "define_model",
                          "defineModel", "h", "is_ref", "next_tick"})
        all->items.push_back(Value(makeStr(n)));
    m->setGlobal("__all__", Value(all));
    return m;
}

} // namespace lax
