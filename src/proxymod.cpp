// proxymod.cpp - 仿 Java 动态代理 / 子类代理 / 拦截调用（愿望清单 3 + 4.3）
// ---------------------------------------------------------------------------
// proxy.create(target, handler, interfaces=None)
//   · target 为实例：子类代理（CGLIB 风格）——动态生成 target 类的子类，重写全部方法，
//     调用转给 handler，handler 可通过 proceed() 调原方法；isdinstance 为 target 的类
//   · target 为类或 None：动态代理（JDK Proxy 风格）——按 interfaces/概念的方法集生成
//     代理类；方法调用转给 handler；纯接口方法没有原实现，proceed 会抛 NotImplementedError
//   · handler 可调用：fn(proxy, method_name, args_list, proceed) -> result
//     或对象（Java InvocationHandler 风格）：handler.invoke(proxy, method_name, args_list)
//   · 未声明的方法经 __getattr__ 兜底动态生成，返回可调用方法（转发给 handler）
// proxy.subclass(target, handler) / proxy.dynamic(interfaces, handler)
// proxy.aop(target, *advices)：Spring AOP 风格环绕通知链，advice(method, args, proceed)
// 同时被 Cordis / ServiceLoader（4.3 可插拔处理器）用作分派与拦截一层。
#include "vm.h"
#include "obj.h"
#include <algorithm>
#include <set>
#include <memory>

namespace lax {

namespace {

static std::string argStr(const Value& v) {
    return v.isObj() && v.u.obj->type == ObjType::Str ? v.as<StrObj>()->s : strValue(v);
}

static void collectClassMethods(ClassObj* c, std::vector<std::string>& out,
                                std::set<std::string>& seen, int depth = 0) {
    if (!c || depth > 32) return;
    for (auto& [uid, v] : c->methods) {
        std::string nm = uidName(uid);
        if (nm.size() >= 2 && nm[0] == '_' && nm[1] == '_') continue;   // 跳过 dunder
        if (seen.insert(nm).second) out.push_back(nm);
    }
    if (c->isConcept) {
        // conceptMethods 为逗号分隔的方法名
        size_t start = 0;
        while (start <= c->conceptMethods.size()) {
            size_t comma = c->conceptMethods.find(',', start);
            std::string m = comma == std::string::npos
                                ? c->conceptMethods.substr(start)
                                : c->conceptMethods.substr(start, comma - start);
            if (!m.empty() && seen.insert(m).second) out.push_back(m);
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }
    for (auto* b : c->bases) collectClassMethods(b, out, seen, depth + 1);
}

// 调用原方法：从 target 上取同名方法（methodUid 预计算，免每次 intern）
static Value callTargetMethod(VM& vm, const Value& target, const std::string& method,
                              uint32_t methodUid, const std::vector<Value>& args) {
    if (!(target.isObj() && target.u.obj->type == ObjType::Instance))
        throw RuntimeError(strfmt("NotImplementedError: 动态代理方法 '", method,
                                  "' 没有可继续的原实现"));
    Value mv;
    Value self;
    if (!loadAttr(vm, target, method, mv, &self, methodUid))
        throw RuntimeError(strfmt("NotImplementedError: 原对象没有方法 '", method, "'"));
    CallArgs ca;
    ca.pos.reserve(args.size() + (self.isNone() ? 0 : 1));
    if (!self.isNone()) ca.pos.push_back(self);
    for (auto& a : args) ca.pos.push_back(a);
    return vm.callValue(mv, ca);
}

static Value makeProceedFunc(const Value& target, const Value& methodStr,
                             uint32_t methodUid, const std::vector<Value>& originalArgs) {
    auto* fn = new FuncObj();
    fn->name = "proceed";
    struct St {
        Value target;
        Value methodStr;
        uint32_t methodUid;
        std::vector<Value> args;
    };
    auto st = std::make_shared<St>();
    st->target = target;
    st->methodStr = methodStr;
    st->methodUid = methodUid;
    st->args = originalArgs;
    fn->native = [st](VM& vm, CallArgs& a) -> Value {
        const std::string& method = st->methodStr.as<StrObj>()->s;
        if (a.pos.empty())
            return callTargetMethod(vm, st->target, method, st->methodUid, st->args);
        // proceed() 无参沿用原参数；proceed(a, b) 或 proceed([a, b]) 都接受
        if (a.pos.size() == 1 && a.pos[0].isObj() &&
            a.pos[0].u.obj->type == ObjType::List)
            return callTargetMethod(vm, st->target, method, st->methodUid,
                                    a.pos[0].as<ListObj>()->items);
        return callTargetMethod(vm, st->target, method, st->methodUid, a.pos);
    };
    return Value(fn);
}

static Value callHandler(VM& vm, const Value& handler, const Value& proxy,
                         const Value& methodStr, const std::vector<Value>& args,
                         const Value& proceed) {
    auto* argsList = new ListObj();
    argsList->items.reserve(args.size());
    for (auto& a : args) argsList->items.push_back(a);
    // Java InvocationHandler 风格：对象带 invoke 方法 → invoke(proxy, method, args)
    if (handler.isObj() && handler.u.obj->type == ObjType::Instance) {
        Value invokeM;
        if (loadAttr(vm, handler, "invoke", invokeM, nullptr, LAX_UID("invoke"))) {
            CallArgs ca;
            ca.pos.reserve(3);
            ca.pos.push_back(proxy);
            ca.pos.push_back(methodStr);
            ca.pos.push_back(Value(argsList));
            return vm.callValue(invokeM, ca);
        }
    }
    // 函数式 handler：fn(proxy, method, args, proceed)
    CallArgs ca;
    ca.pos.reserve(4);
    ca.pos.push_back(proxy);
    ca.pos.push_back(methodStr);
    ca.pos.push_back(Value(argsList));
    ca.pos.push_back(proceed);
    return vm.callValue(handler, ca);
}

// 为实例安装方法转发（每个方法一个原生属性函数 + 类级 __getattr__ 兜底）
static void installProxyMethods(VM& vm, InstanceObj* inst, const Value& handler,
                                const Value& target, const std::vector<std::string>& methods) {
    // 闭包必须强持有代理实例：方法值可以在代理实例无人持有时仍被调用
    // （例如临时对象链式调用 proxy.create(...).m()，接收者槽在 LOAD_METHOD 后
    // 即被释放）。若只捕获裸指针，原生方法执行时实例已析构 → use-after-free。
    // 与用户 lambda 捕获 self 一样，这会形成 self ↔ method 的引用环（语言本身
    // 的引用计数模型如此：泄漏可接受，崩溃不可接受）。
    Value selfV = Value::acquire(inst);
    for (auto& m : methods) {
        auto* fn = new FuncObj();
        fn->name = m;
        uint32_t methodUid = internUid(m);
        // 方法名字符串在代理方法上共享一份（只读；省每次调用的 StrObj 分配与拷贝）
        Value methodStr = Value(new StrObj(m));
        fn->native = [selfV, handler, target, methodUid, methodStr](VM& vm2, CallArgs& a) -> Value {
            Value proceed = makeProceedFunc(target, methodStr, methodUid, a.pos);
            return callHandler(vm2, handler, selfV, methodStr, a.pos, proceed);
        };
        inst->setAttr(methodUid, Value(fn));
    }
}

static Value makeProxyImpl(VM& vm, const Value& target, const Value& handler,
                           const std::vector<ClassObj*>& ifaces, bool copyFromTarget) {
    ClassObj* base = nullptr;
    std::vector<std::string> methods;
    std::set<std::string> seen;
    if (target.isObj() && target.u.obj->type == ObjType::Instance) {
        base = target.as<InstanceObj>()->cls;
        collectClassMethods(base, methods, seen);
    } else if (target.isObj() && target.u.obj->type == ObjType::Class) {
        base = target.as<ClassObj>();
        collectClassMethods(base, methods, seen);
    }
    for (auto* ic : ifaces) collectClassMethods(ic, methods, seen);

    auto* cls = new ClassObj();
    std::string tname = base ? base->name : (ifaces.empty() ? std::string("Object") : ifaces[0]->name);
    cls->name = "Proxy$" + tname;
    cls->isBuiltin = false;
    if (base) cls->addBase(base);
    for (auto* ic : ifaces) {
        cls->interfaces.push_back(ic->name);
        if (ic->isInterface) cls->addBase(ic);
    }
    auto* inst = new InstanceObj();
    inst->setClass(cls);
    if (copyFromTarget && target.isObj() && target.u.obj->type == ObjType::Instance) {
        auto* ti = target.as<InstanceObj>();
        for (size_t i = 0; i < ti->shape->uids.size() && i < ti->slots.size(); i++)
            inst->setAttr(ti->shape->uids[i], ti->slots[i]);
    }
    installProxyMethods(vm, inst, handler, target, methods);
    // 未列出方法：__getattr__ 按需返回一个转发到 handler 的可调用值
    {
        Value selfV = Value::acquire(inst);   // 同 installProxyMethods：强持有，防悬垂
        auto* ga = new FuncObj();
        ga->name = "__getattr__";
        ga->native = [selfV, handler, target](VM& vm2, CallArgs& a) -> Value {
            // BoundMethod 统一注入 self：pos = [self, name]（兼容极少数只传 name 的直调）
            std::string m = a.pos.size() >= 2 ? argStr(a.pos[1])
                          : (a.pos.empty() ? std::string() : argStr(a.pos[0]));
            auto* fn = new FuncObj();
            fn->name = m;
            uint32_t methodUid = internUid(m);
            Value methodStr = Value(new StrObj(m));
            fn->native = [selfV, handler, target, methodUid, methodStr](VM& vm3, CallArgs& ca) -> Value {
                Value proceed = makeProceedFunc(target, methodStr, methodUid, ca.pos);
                return callHandler(vm3, handler, selfV, methodStr, ca.pos, proceed);
            };
            return Value(fn);
        };
        cls->methods[LAX_UID("__getattr__")] = Value(ga);
    }
    // 代理对象暴露的元信息
    if (handler.isObj()) inst->setAttr(LAX_UID("handler"), handler);
    return Value(inst);
}

static std::vector<ClassObj*> collectIfaces(const Value& v) {
    std::vector<ClassObj*> out;
    auto addOne = [&](const Value& x) {
        if (x.isObj() && x.u.obj->type == ObjType::Class)
            out.push_back(x.as<ClassObj>());
    };
    if (v.isNone()) return out;
    if (v.isObj() && (v.u.obj->type == ObjType::List || v.u.obj->type == ObjType::Tuple)) {
        const auto& items = v.u.obj->type == ObjType::List ? v.as<ListObj>()->items
                                                           : v.as<TupleObj>()->items;
        for (auto& it : items) addOne(it);
    } else addOne(v);
    return out;
}

static Value requireHandler(CallArgs& a, const char* where) {
    Value h = a.get("handler", 1, Value());
    if (!h.isObj()) throw RuntimeError(strfmt("TypeError: ", where, " 需要 handler"));
    return h;
}

} // namespace

ModuleObj* createProxyModule(VM& vm) {
    auto* m = new ModuleObj("proxy");

    // create(target, handler=None, interfaces=None)
    vm.registerBuiltinInModule(m, "create", [](VM& vm2, CallArgs& a) -> Value {
        Value target = a.get("target", 0, Value());
        Value handler = a.get("handler", 1, Value());
        Value ifacesV = a.get("interfaces", 2, Value());
        // 位置参数允许 create(handler, interfaces=...) 吗？保持显式：target 必给
        if (!handler.isObj() && a.pos.size() >= 2) handler = a.pos[1];
        if (!handler.isObj())
            throw RuntimeError("TypeError: proxy.create(target, handler, interfaces=None) 需要 handler");
        auto ifaces = collectIfaces(ifacesV);
        bool subclass = target.isObj() && target.u.obj->type == ObjType::Instance;
        if (!subclass && !(target.isObj() && target.u.obj->type == ObjType::Class) && ifaces.empty())
            throw RuntimeError("TypeError: proxy.create() 需要 target 实例/类或 interfaces");
        return makeProxyImpl(vm2, target, handler, ifaces, subclass);
    });

    // subclass(target, handler)
    vm.registerBuiltinInModule(m, "subclass", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.size() < 2 || !(a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Instance))
            throw RuntimeError("TypeError: proxy.subclass(target_instance, handler)");
        return makeProxyImpl(vm2, a.pos[0], a.pos[1], {}, true);
    });

    // dynamic(interfaces, handler)
    vm.registerBuiltinInModule(m, "dynamic", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.size() < 2)
            throw RuntimeError("TypeError: proxy.dynamic(interfaces, handler)");
        auto ifaces = collectIfaces(a.pos[0]);
        if (ifaces.empty())
            throw RuntimeError("TypeError: proxy.dynamic() 需要至少一个接口/概念类");
        return makeProxyImpl(vm2, Value(), a.pos[1], ifaces, false);
    });

    // aop(target, *advices)：环绕通知链 action(method, args, proceed)
    vm.registerBuiltinInModule(m, "aop", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.size() < 2 || !(a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Instance))
            throw RuntimeError("TypeError: proxy.aop(target_instance, advice, ...)");
        std::vector<Value> advices(a.pos.begin() + 1, a.pos.end());
        // handler：按 advices 逆序套成 around 链，最后落到原方法
        struct AdvState {
            std::vector<Value> advices;
            Value target;
        };
        auto st = std::make_shared<AdvState>();
        st->advices = advices;
        st->target = a.pos[0];
        auto* h = new FuncObj();
        h->name = "aop_handler";
        h->native = [st](VM& vm3, CallArgs& ha) -> Value {
            if (ha.pos.size() < 4) return Value();
            std::string method = argStr(ha.pos[1]);
            uint32_t methodUid = internUid(method);
            Value methodStr = ha.pos[1];
            // ha.pos[2] 是 args 列表；转成 vector 交给子过程
            std::vector<Value> args;
            if (ha.pos[2].isObj() && ha.pos[2].u.obj->type == ObjType::List)
                args = ha.pos[2].as<ListObj>()->items;
            std::function<Value(size_t, const std::vector<Value>&)> runChain;
            runChain = [&](size_t idx, const std::vector<Value>& curArgs) -> Value {
                if (idx >= st->advices.size())
                    return callTargetMethod(vm3, st->target, method, methodUid, curArgs);
                // 构造 next 回调，交给当前 advice
                auto* next = new FuncObj();
                next->name = "next";
                struct NextState {
                    std::function<Value(size_t, const std::vector<Value>&)> chain;
                    size_t idx;
                    std::vector<Value> args;
                };
                auto ns = std::make_shared<NextState>();
                ns->chain = runChain;
                ns->idx = idx + 1;
                ns->args = curArgs;
                Value targetV = st->target;
                next->native = [ns, targetV](VM& vm4, CallArgs& na) -> Value {
                    if (na.pos.empty()) return ns->chain(ns->idx, ns->args);
                    if (na.pos.size() == 1 && na.pos[0].isObj() &&
                        na.pos[0].u.obj->type == ObjType::List)
                        return ns->chain(ns->idx, na.pos[0].as<ListObj>()->items);
                    return ns->chain(ns->idx, na.pos);
                };
                CallArgs ca;
                ca.pos.reserve(3);
                ca.pos.push_back(methodStr);
                auto* argList = new ListObj();
                argList->items.reserve(curArgs.size());
                for (auto& x : curArgs) argList->items.push_back(x);
                ca.pos.push_back(Value(argList));
                ca.pos.push_back(Value(next));
                // 通知对象可用 .invoke(method,args,proceed) 或直接调用
                if (st->advices[idx].isObj() &&
                    st->advices[idx].u.obj->type == ObjType::Instance) {
                    Value im;
                    if (loadAttr(vm3, st->advices[idx], "invoke", im))
                        return vm3.callValue(im, ca);
                }
                return vm3.callValue(st->advices[idx], ca);
            };
            return runChain(0, args);
        };
        return makeProxyImpl(vm2, a.pos[0], Value(h), {}, true);
    });

    return m;
}

} // namespace lax
