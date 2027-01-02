// builtins.cpp - 内置函数与内置模块（re/sys/os/argparse/ast/tokenize/math/json/time/random/io）
#include "vm.h"
#include "compiler.h"
#include "lexer.h"
#include "parser.h"
#include "ast.h"
#include "cmds.h"
#include <cmath>
#include <regex>
#include <chrono>
#include <thread>
#include <random>
#include <algorithm>
#include <cstdlib>
#include <dirent.h>
#include <unistd.h>
#include <ctime>

namespace lax {

// ---------------------------------------------------------------- 工具
static Value argAt(CallArgs& a, int i, const char* name) {
    return a.get(name, i, Value());
}

// 实例 obj 的类（含继承链）是否为内建标量装箱类 builtinType 的后代。
// 用于让 isinstance(Box(7), Integer) / issubclass(Box, Integer) 识别
// class Box(Integer) 这类装箱子类——它与自动拆箱、type() 的语义保持一致。
static bool inheritsBuiltinScalar(const Value& obj, int builtinType) {
    if (!obj.isObj() || obj.u.obj->type != ObjType::Instance) return false;
    ClassObj* cls = obj.as<InstanceObj>()->cls;
    std::function<bool(ClassObj*)> walk = [&](ClassObj* c) -> bool {
        if (!c) return false;
        if (c->isBuiltin && c->builtinType == builtinType) return true;
        for (auto* b : c->bases) if (walk(b)) return true;
        return false;
    };
    return walk(cls);
}

// hex/oct/bin 的符号前缀（Python 语义：hex(-1) == "-0x1"）
// 之前一律按无符号打印，hex(-1) 会得到 0xffffffffffffffff。
static std::string negPrefix(int64_t v, const char* p) {
    return v < 0 ? std::string("-") + p : std::string(p);
}

// exec/eval 的 globals 参数：接受 ModuleObj 或 dict（Python 风格命名空间）
static ModuleObj* globalsFromValue(const Value& v) {
    if (!v.isObj()) return nullptr;
    if (v.u.obj->type == ObjType::Module) return v.as<ModuleObj>();
    if (v.u.obj->type == ObjType::Dict) {
        auto* m = new ModuleObj("<globals>");
        auto* d = v.as<DictObj>();
        for (auto& [k, val] : d->entries)
            if (k.isObj() && k.u.obj->type == ObjType::Str)
                m->setGlobal(strValue(k), val);
        return m;
    }
    return nullptr;
}

// 把执行后的全局写回 dict，使 exec(code, d) 定义的变量能持久化
static void syncGlobalsToValue(ModuleObj* m, const Value& v) {
    if (!m || !v.isObj() || v.u.obj->type != ObjType::Dict) return;
    auto* d = v.as<DictObj>();
    std::lock_guard<std::mutex> lk(m->mu);
    m->globals.forEach([&](uint32_t k, const Value& val) {
        d->set(Value(new StrObj(uidName(k))), val);
    });
}

static double toD(const Value& v) {
    if (v.isInt()) return (double)v.u.i;
    if (v.isFloat()) return v.u.d;
    return 0;
}

// ---------------------------------------------------------------- 内置函数
void registerBuiltins(VM& vm) {
    vm.registerBuiltin("print", [](VM&, CallArgs& a) -> Value {
        std::string out;
        for (size_t i = 0; i < a.pos.size(); i++) {
            if (i) out += " ";
            out += strValue(a.pos[i]);
        }
        // sep / end 关键字
        std::string sep = " ", end = "\n";
        for (auto& [k, v] : a.kw) {
            if (k == "sep") sep = strValue(v);
            else if (k == "end") end = strValue(v);
        }
        fputs(out.c_str(), stdout);
        fputs(end.c_str(), stdout);
        fflush(stdout);
        return Value();
    });

    vm.registerBuiltin("len", [](VM& vm2, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "obj");
        if (v.isObj()) {
            switch (v.u.obj->type) {
                case ObjType::Str: return Value((int64_t)utf8CharCount(v.as<StrObj>()->s));
                case ObjType::List: return Value((int64_t)v.as<ListObj>()->items.size());
                case ObjType::Tuple: return Value((int64_t)v.as<TupleObj>()->items.size());
                case ObjType::Dict: return Value((int64_t)v.as<DictObj>()->entries.size());
                case ObjType::Set: return Value((int64_t)v.as<SetObj>()->items.size());
                case ObjType::ByteArray: return Value((int64_t)v.as<ByteArrayObj>()->d.size());
                case ObjType::Module: return Value((int64_t)v.as<ModuleObj>()->globals.size());
                case ObjType::Instance: {
                    Value m;
                    if (loadAttr(vm2, v, "__len__", m)) {
                        CallArgs ca;
                        return vm2.callValue(m, ca);
                    }
                    break;
                }
                default: break;
            }
        }
        vm2.runtimeError(strfmt("TypeError: 对象没有长度: ", typeNameOf(v)));
    });

    vm.registerBuiltin("type", [](VM& vm2, CallArgs& a) -> Value {
        // 三参形式 type(name, bases, namespace)：运行时动态建类
        // （动态代理 / 元编程地基；原实现只看第一个位置参数，多传的静默丢弃）
        bool hasKw = a.has("bases") || a.has("dict") || a.has("namespace");
        if (a.pos.size() == 3 || (hasKw && a.pos.size() <= 2)) {
            Value nameV = a.get("name", 0, Value());
            Value basesV = a.get("bases", 1, Value());
            Value nsV = a.get("namespace", 2, a.get("dict", 2, Value()));
            if (!nameV.isObj() || nameV.u.obj->type != ObjType::Str)
                vm2.runtimeError("TypeError: type() 的类名必须是字符串");
            if (!nsV.isObj() || nsV.u.obj->type != ObjType::Dict)
                vm2.runtimeError("TypeError: type() 的命名空间参数必须是字典");
            std::vector<Value> baseList;
            if (basesV.isObj() && basesV.u.obj->type == ObjType::Tuple)
                baseList = basesV.as<TupleObj>()->items;
            else if (basesV.isObj() && basesV.u.obj->type == ObjType::List)
                baseList = basesV.as<ListObj>()->items;
            else
                vm2.runtimeError("TypeError: type() 的基类参数必须是类元组");
            // 先校验基类，全部合法再动手建类（避免半构造泄漏）
            for (auto& b : baseList) {
                bool ok = (b.isObj() && b.u.obj->type == ObjType::Class) ||
                          (b.isObj() && b.u.obj->type == ObjType::Func &&
                           b.as<FuncObj>()->name == "object");
                if (!ok)
                    vm2.runtimeError("TypeError: type() 的基类必须是类（或 object）");
            }
            auto* cls = new ClassObj();
            cls->name = nameV.as<StrObj>()->s;
            for (auto& b : baseList) {
                if (b.isObj() && b.u.obj->type == ObjType::Class) {
                    auto* bc = b.as<ClassObj>();
                    cls->addBase(bc);
                    if (bc->isInterface) cls->interfaces.push_back(bc->name);
                    if (bc->isException) cls->isException = true;
                }
            }
            auto* ns = nsV.as<DictObj>();
            for (auto& e : ns->entries) {
                if (!e.first.isObj() || e.first.u.obj->type != ObjType::Str) continue;
                const std::string& key = e.first.as<StrObj>()->s;
                if (e.second.isObj() && e.second.u.obj->type == ObjType::Func)
                    cls->methods[internUid(key)] = e.second;
                else
                    cls->attrs[internUid(key)] = e.second;
            }
            // 与 class 语句一致：从 __init__ 形参推导 __match_args__
            {
                auto it = cls->methods.find(internUid("__init__"));
                if (it != cls->methods.end() && it->second.isObj() &&
                    it->second.u.obj->type == ObjType::Func) {
                    auto* fo = it->second.as<FuncObj>();
                    const IRFunc* irf = fo->fn;
                    if (irf && vm2.prog) {
                        auto* tup = new TupleObj();
                        for (uint16_t pi = 1; pi < irf->n_params; pi++) {
                            if (pi < irf->local_names.size() &&
                                irf->local_names[pi] != UINT32_MAX &&
                                irf->local_names[pi] < vm2.prog->names.size())
                                tup->items.push_back(
                                    Value(makeStr(vm2.prog->names[irf->local_names[pi]])));
                        }
                        cls->attrs[internUid("__match_args__")] = Value(tup);
                    }
                }
            }
            return Value(cls);
        }
        if (a.pos.size() > 1 || (!a.kw.empty() && !a.has("obj")))
            vm2.runtimeError("TypeError: type() 需要 1 或 3 个参数");
        Value v = argAt(a, 0, "obj");
        if (v.isInt()) return builtinTypeClass(ObjType::Int);
        if (v.isFloat()) return builtinTypeClass(ObjType::Float);
        if (v.isBool()) return builtinTypeClass(ObjType::Bool);
        if (v.isNone()) return builtinTypeClass(ObjType::NoneType);
        if (v.isObj()) {
            // 内建异常对象：type(e) 返回对应异常类（ValueError / KeyError ...）
            if (v.u.obj->type == ObjType::ExceptionObj) {
                Value cls;
                if (vm2.findBuiltin(v.as<ExceptionObj>()->type, cls)) return cls;
            }
            if (v.u.obj->type == ObjType::Instance) {
                ClassObj* c = v.as<InstanceObj>()->cls;
                if (c) {
                    c->incref();   // 共享对象：Value(Obj*) 不自动 incref
                    return Value(c);
                }
                return builtinTypeClass(ObjType::Instance);
            }
            if (v.u.obj->type == ObjType::ByteArray) {
                // bytes / bytearray 共用同一 ObjType，按 frozen 区分报哪个类名
                const char* n = v.as<ByteArrayObj>()->frozen ? "bytes" : "bytearray";
                Value cls;
                if (vm2.findBuiltin(n, cls)) return cls;
            }
            return builtinTypeClass(v.u.obj->type);
        }
        return Value();
    });

    // 内部辅助：{**d} 展开合并（target 已建好，把 src 的键值对拷进 target）
    vm.registerBuiltin("__dict_merge__", [](VM& vm2, CallArgs& a) -> Value {
        Value target = argAt(a, 0, "target");
        Value src = argAt(a, 1, "src");
        if (!target.isObj() || target.u.obj->type != ObjType::Dict)
            vm2.runtimeError("内部错误：__dict_merge__ 目标不是字典");
        if (!src.isObj() || src.u.obj->type != ObjType::Dict)
            vm2.runtimeError(strfmt("TypeError: ** 展开需要字典，得到 ", typeNameOf(src)));
        auto* dst = target.as<DictObj>();
        for (auto& e : src.as<DictObj>()->entries) dst->set(e.first, e.second);
        return target;
    });

    // xen_cmd 语句的落地：把指令体注册进全局指令表（~/.x/cmds.json）。
    // 以「已注册指令」模式运行时（xen <name> ...），不写注册表，
    // 而是把指令体登记为待调用处理器，由 VM::run 在模块体结束后回调。
    vm.registerBuiltin("__xen_cmd_register", [](VM& vm2, CallArgs& a) -> Value {
        std::string name = strValue(argAt(a, 0, "name"));
        std::string help = strValue(argAt(a, 1, "help"));
        std::string script = strValue(argAt(a, 2, "script"));
        std::string func = strValue(argAt(a, 3, "func"));
        Value handler = argAt(a, 4, "handler");
        if (!vm2.commandDispatch.empty()) {
            // 已注册指令模式：只认本次要跑的那条指令，其余直接跳过
            if (name != vm2.commandDispatch) return Value();
            vm2.pendingCmdHandler = handler;
            auto* lst = new ListObj();
            for (size_t i = 1; i < vm2.argv.size(); i++)
                lst->items.push_back(Value(new StrObj(vm2.argv[i])));
            vm2.pendingCmdArgs.push_back(Value(lst));
            vm2.cmdHandlerFound = true;
            return Value();
        }
        std::string err;
        std::string abs = cmdsAbsPath(script);
        if (!cmdsRegisterScript(name, abs, func, help, &err))
            vm2.runtimeError(strfmt("RuntimeError: 注册全局指令失败: ", err));
        printf("已注册全局指令 xen %s → %s\n", name.c_str(), abs.c_str());
        fflush(stdout);
        return Value();
    });

    // 内部辅助：match 模式 {**rest} —— 返回去掉已匹配键后的剩余字典
    vm.registerBuiltin("__match_rest__", [](VM&, CallArgs& a) -> Value {
        Value subj = argAt(a, 0, "subject");
        Value keys = argAt(a, 1, "keys");
        auto* out = new DictObj();
        if (!subj.isObj() || subj.u.obj->type != ObjType::Dict) return Value(out);
        std::vector<std::string> skip;
        if (keys.isObj() && keys.u.obj->type == ObjType::Tuple) {
            for (auto& k : keys.as<TupleObj>()->items)
                if (k.isObj() && k.u.obj->type == ObjType::Str) skip.push_back(k.as<StrObj>()->s);
        }
        for (auto& e : subj.as<DictObj>()->entries) {
            bool matched = false;
            if (e.first.isObj() && e.first.u.obj->type == ObjType::Str) {
                const std::string& ks = e.first.as<StrObj>()->s;
                for (auto& s : skip) if (s == ks) { matched = true; break; }
            }
            if (!matched) out->set(e.first, e.second);
        }
        return Value(out);
    });

    vm.registerBuiltin("isinstance", [](VM& vm2, CallArgs& a) -> Value {
        Value obj = argAt(a, 0, "obj");
        Value clsV = argAt(a, 1, "class");
        return Value(isInstanceValue(vm2, obj, clsV));
    });

    vm.registerBuiltin("issubclass", [](VM& vm, CallArgs& a) -> Value {
        Value c = argAt(a, 0, "class");
        Value t = argAt(a, 1, "class");
        return Value(isSubclassValue(vm, c, t));
    });

    vm.registerBuiltin("hasattr", [](VM& vm2, CallArgs& a) -> Value {


        Value obj = argAt(a, 0, "obj");
        Value nameV = argAt(a, 1, "name");
        Value out;
        // 名字是字符串时直接取 StrObj 内的 std::string，避免复制 + 再 intern
        if (nameV.isObj() && nameV.u.obj->type == ObjType::Str) {
            const std::string& nm = nameV.as<StrObj>()->s;
            return Value(loadAttr(vm2, obj, nm, out, nullptr, internUid(nm)));
        }
        return Value(loadAttr(vm2, obj, strValue(nameV), out));
    });

        // Functor / Applicative / Monad 类型类（协议层原语，配合 implements + isinstance）
        //   class Box implements Functor, Applicative, Monad:  需实现 map/ap/bind
        //   Functor.fmap(f, box) = box.map(f)   Applicative.ap(mf, mv) = mf.ap(mv)
        //   Monad.bind(m, f) = m.bind(f)（f: a -> M<b>）  Monad.then(m, f) = m.then(f)（>>）
        {
            auto mkTypeclass = [&](const char* name) {
                auto* c = new ClassObj();
                c->name = name;
                c->isInterface = true;
                return c;
            };
            // 组合子：按 UFCS 约定分发到容器的 map/ap/bind/then 方法
            auto* fmapFn = new FuncObj();
            fmapFn->name = "fmap";
            fmapFn->native = [](VM& v, CallArgs& a) -> Value {
                if (a.pos.size() != 2)
                    throw RuntimeError("fmap(f, box) 需要两个参数");
                Value out;
                if (!loadAttr(v, a.pos[1], "map", out))
                    throw RuntimeError(strfmt("TypeError: ", typeNameOf(a.pos[1]),
                                              " 未实现 map（不是 Functor）"));
                CallArgs rest;
                rest.pos.push_back(a.pos[0]);
                return v.callValue(out, rest);
            };
            auto* apFn = new FuncObj();
            apFn->name = "ap";
            apFn->native = [](VM& v, CallArgs& a) -> Value {
                if (a.pos.size() != 2)
                    throw RuntimeError("ap(mf, mv) 需要两个参数");
                Value out;
                if (!loadAttr(v, a.pos[0], "ap", out))
                    throw RuntimeError(strfmt("TypeError: ", typeNameOf(a.pos[0]),
                                              " 未实现 ap（不是 Applicative）"));
                CallArgs rest;
                rest.pos.push_back(a.pos[1]);
                return v.callValue(out, rest);
            };
            auto mkBindFn = [](const char* nm, const char* meth) {
                auto* fn = new FuncObj();
                fn->name = nm;
                fn->native = [meth](VM& v, CallArgs& a) -> Value {
                    if (a.pos.size() != 2)
                        throw RuntimeError(strfmt(meth, "(m, f) 需要两个参数"));
                    Value out;
                    if (!loadAttr(v, a.pos[0], meth, out))
                        throw RuntimeError(strfmt("TypeError: ", typeNameOf(a.pos[0]),
                                                  " 未实现 ", meth, "（不是 Monad）"));
                    CallArgs rest;
                    rest.pos.push_back(a.pos[1]);
                    return v.callValue(out, rest);
                };
                return fn;
            };
            auto* bindFn = mkBindFn("bind", "bind");
            auto* thenFn = mkBindFn("then_", "then");
            auto* pureFn = new FuncObj();
            pureFn->name = "pure";
            pureFn->native = [](VM& v, CallArgs& a) -> Value {
                // pure(Cls, v)：Cls.pure(v) 或 Cls(v)（Applicative 单位元）
                if (a.pos.size() != 2)
                    throw RuntimeError("pure(Cls, v) 需要两个参数");
                Value out;
                if (loadAttr(v, a.pos[0], "pure", out)) {
                    CallArgs rest;
                    rest.pos.push_back(a.pos[1]);
                    return v.callValue(out, rest);
                }
                // 回退：调用类构造（第一个参数是类型对象）
                CallArgs rest;
                rest.pos.push_back(a.pos[1]);
                return v.callValue(a.pos[0], rest);
            };

            auto* functor = mkTypeclass("Functor");
            auto* applicative = mkTypeclass("Applicative");
            auto* monad = mkTypeclass("Monad");
            // Value(Obj*) 是接管语义：每个 FuncObj 只能「接管」一次，
            // 其余容器（attrs / builtins）一律用 Value 拷贝（incref）
            Value fmapV(fmapFn);
            Value apV(apFn);
            Value bindV(bindFn);
            Value thenV(thenFn);
            Value pureV(pureFn);
            functor->attrs[internUid("fmap")] = fmapV;
            applicative->attrs[internUid("ap")] = apV;
            applicative->attrs[internUid("pure")] = pureV;
            monad->attrs[internUid("bind")] = bindV;
            monad->attrs[internUid("then_")] = thenV;
            monad->attrs[internUid("pure")] = pureV;

            vm.builtins.set(internUid("Functor"), Value(functor));
            vm.builtins.set(internUid("Applicative"), Value(applicative));
            vm.builtins.set(internUid("Monad"), Value(monad));
            vm.builtins.set(internUid("fmap"), fmapV);
            vm.builtins.set(internUid("ap"), apV);
            vm.builtins.set(internUid("bind"), bindV);
            vm.builtins.set(internUid("pure"), pureV);
        }
    vm.registerBuiltin("getattr", [](VM& vm2, CallArgs& a) -> Value {
        Value obj = argAt(a, 0, "obj");
        Value nameV = argAt(a, 1, "name");
        Value out;
        bool found = false;
        if (nameV.isObj() && nameV.u.obj->type == ObjType::Str) {
            const std::string& nm = nameV.as<StrObj>()->s;
            found = loadAttr(vm2, obj, nm, out, nullptr, internUid(nm));
        } else {
            found = loadAttr(vm2, obj, strValue(nameV), out);
        }
        if (found) return out;
        if (a.pos.size() >= 3)
            return a.pos[2];
        if (a.has("default")) return a.get("default", 2, Value());
        vm2.runtimeError(strfmt("AttributeError: ", strValue(nameV)));
    });
    vm.registerBuiltin("setattr", [](VM& vm2, CallArgs& a) -> Value {
        Value obj = argAt(a, 0, "obj");
        Value nameV = argAt(a, 1, "name");
        Value val = argAt(a, 2, "value");
        if (nameV.isObj() && nameV.u.obj->type == ObjType::Str) {
            const std::string& nm = nameV.as<StrObj>()->s;
            storeAttr(vm2, obj, nm, val, internUid(nm));
        } else {
            storeAttr(vm2, obj, strValue(nameV), val);
        }
        return Value();
    });
    vm.registerBuiltin("delattr", [](VM& vm2, CallArgs& a) -> Value {
        Value obj = argAt(a, 0, "obj");
        Value nameV = argAt(a, 1, "name");
        if (nameV.isObj() && nameV.u.obj->type == ObjType::Str) {
            const std::string& nm = nameV.as<StrObj>()->s;
            delAttr(vm2, obj, nm, internUid(nm));
        } else {
            delAttr(vm2, obj, strValue(nameV));
        }
        return Value();
    });
    vm.registerBuiltin("dir", [](VM&, CallArgs& a) -> Value {
        return makeDirList(argAt(a, 0, "object"));
    });
    vm.registerBuiltin("callable", [](VM&, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "obj");
        if (v.isObj() && (v.u.obj->type == ObjType::Func ||
                          v.u.obj->type == ObjType::BoundMethod ||
                          v.u.obj->type == ObjType::Class))
            return Value(true);
        if (v.isObj() && v.u.obj->type == ObjType::Instance) {
            auto* inst = v.as<InstanceObj>();
            if (inst->cls && inst->cls->methods.count(LAX_UID("__call__"))) return Value(true);
        }
        return Value(false);
    });

    vm.registerBuiltin("int", [](VM& vm, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "x");
        Value base = argAt(a, 1, "base");
        if (v.isObj() && v.u.obj->type == ObjType::Str && base.isInt()) {
            auto& s = v.as<StrObj>()->s;
            try {
                size_t pos = 0;
                long long r = stoll(s, &pos, (int)base.u.i);
                if (pos != s.size()) throw std::invalid_argument("");
                return Value((int64_t)r);
            } catch (...) {
                throw RuntimeError(strfmt("无效的字面量: '", s, "'"));
            }
        }
        CallArgs ca;
        ca.pos.push_back(v);
        Value cls = builtinTypeClass(ObjType::Int);
        return vm.callValue(cls, ca);
    });
    vm.registerBuiltin("object", [](VM&, CallArgs&) -> Value {
        auto* inst = new InstanceObj();
        return Value(inst);
    });

    vm.registerBuiltin("abs", [](VM&, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "x");
        if (v.isInt()) return Value(v.u.i < 0 ? (int64_t)(0u - (uint64_t)v.u.i) : v.u.i);
        if (v.isFloat()) return Value(fabs(v.u.d));
        return Value();
    });
    vm.registerBuiltin("round", [](VM&, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "number");
        int digits = a.get("ndigits", 1, Value(0)).isInt() ? (int)a.get("ndigits", 1, Value(0)).u.i : 0;
        if (v.isInt() && digits <= 0) return v;
        double d = toD(v);
        double scale = pow(10, digits);
        double r = round(d * scale) / scale;
        if (digits <= 0) return Value((int64_t)r);
        return Value(r);
    });
    // 64 位模乘（逐位加倍）：不用 __int128，32 位目标也能编译。
    // a,b < m ≤ 2^63-1 时 a<<1 与 r+a 都不会溢出 uint64。
    static auto mulModU = [](uint64_t a, uint64_t b, uint64_t m) -> uint64_t {
        a %= m; b %= m;
        uint64_t r = 0;
        while (b) {
            if (b & 1) { r += a; if (r >= m) r -= m; }
            a <<= 1; if (a >= m) a -= m;
            b >>= 1;
        }
        return r;
    };
    vm.registerBuiltin("pow", [](VM& vm2, CallArgs& a) -> Value {
        Value x = argAt(a, 0, "base"), y = argAt(a, 1, "exp");
        // pow(x, y, mod)：三参数形式是模幂。
        // 之前虽然识别出"有第三个参数"，但照样把 mod 丢掉直接算 x**y ——
        // 结果和 pow(x,y) 完全一样，密码学/哈希里用 pow 取模的代码全错。
        Value modV;
        for (auto& [k, v] : a.kw)
            if (k == "mod") { modV = v; break; }
        if (modV.isNone() && a.pos.size() >= 3) modV = a.pos[2];
        if (!modV.isNone()) {
            if (!x.isInt() || !y.isInt() || !modV.isInt())
                vm2.runtimeError("TypeError: pow(x, y, mod) 需要三个整数");
            int64_t m = modV.u.i;
            if (m == 0) vm2.runtimeError("ValueError: pow() 的 mod 不能为 0");
            if (y.u.i < 0) vm2.runtimeError("ValueError: pow(x, y, mod) 不支持负指数");
            uint64_t um = m < 0 ? (uint64_t)0 - (uint64_t)m : (uint64_t)m;
            uint64_t r = 1 % um;
            // 负底数不能直接 (uint64_t)x % um（等价加 2^64，模数不整除 2^64 时结果错）
            uint64_t ax = x.u.i >= 0 ? (uint64_t)x.u.i
                                     : (uint64_t)0 - (uint64_t)x.u.i;
            uint64_t b = x.u.i >= 0 ? ax % um : (um - ax % um) % um;
            uint64_t e = (uint64_t)y.u.i;
            while (e > 0) {
                if (e & 1) r = mulModU(r, b, um);
                b = mulModU(b, b, um);
                e >>= 1;
            }
            // 负模数：结果落在 (-|m|, 0]；用无符号位模式转换避开减法溢出
            if (m < 0 && r != 0) return Value((int64_t)((uint64_t)r - um));
            return Value((int64_t)r);
        }
        Value out;
        binaryOpValues(OP_BINARY_POW, x, y, out, vm2);
        return out;
    });

    vm.registerBuiltin("min", [](VM& vm2, CallArgs& a) -> Value {
        std::vector<Value> items;
        if (a.pos.size() == 1) {
            Value it = makeIterator(vm2, a.pos[0]);
            Value v;
            bool has = false;
            while (iterNext(vm2, it, v, has)) items.push_back(v);
        } else items = a.pos;
        if (items.empty()) vm2.runtimeError("min() 空序列");
        Value best = items[0];
        for (auto& v : items) {
            Value out;
            compareOpValues(OP_COMPARE_LT, v, best, out, vm2);
            if (truthy(out)) best = v;
        }
        return best;
    });
    vm.registerBuiltin("max", [](VM& vm2, CallArgs& a) -> Value {
        std::vector<Value> items;
        if (a.pos.size() == 1) {
            Value it = makeIterator(vm2, a.pos[0]);
            Value v;
            bool has = false;
            while (iterNext(vm2, it, v, has)) items.push_back(v);
        } else items = a.pos;
        if (items.empty()) vm2.runtimeError("max() 空序列");
        Value best = items[0];
        for (auto& v : items) {
            Value out;
            compareOpValues(OP_COMPARE_GT, v, best, out, vm2);
            if (truthy(out)) best = v;
        }
        return best;
    });
    vm.registerBuiltin("sum", [](VM& vm2, CallArgs& a) -> Value {
        Value it = makeIterator(vm2, argAt(a, 0, "iterable"));
        // sum(it, start) 的 start 之前被完全忽略（sum([[1],[2]], []) 这类
        // 用列表做累加器的写法会直接报错或得到错值）。
        Value acc = Value((int64_t)0);
        for (auto& [k, v] : a.kw)
            if (k == "start") acc = v;
        if (a.pos.size() >= 2) acc = a.pos[1];
        Value v;
        bool has = false;
        while (iterNext(vm2, it, v, has)) {
            Value out;
            binaryOpValues(OP_BINARY_ADD, acc, v, out, vm2);
            acc = out;
        }
        return acc;
    });
    vm.registerBuiltin("sorted", [](VM& vm2, CallArgs& a) -> Value {
        Value it = makeIterator(vm2, argAt(a, 0, "iterable"));
        auto* list = new ListObj();
        Value v;
        bool has = false;
        while (iterNext(vm2, it, v, has)) list->items.push_back(v);
        Value keyFn = a.get("key", 1, Value());
        bool reverse = truthy(a.get("reverse", 2, Value(false)));
        Value lv(list);
        CallArgs ca;
        if (!keyFn.isNone()) {
            ca.kw.emplace_back("key", keyFn);
        }
        if (reverse) ca.kw.emplace_back("reverse", Value(true));
        Value listCls = builtinTypeClass(ObjType::List);
        Value sortM;
        if (loadAttr(vm2, lv, "sort", sortM)) vm2.callValue(sortM, ca);
        return lv;
    });
    vm.registerBuiltin("reversed", [](VM& vm2, CallArgs& a) -> Value {
        Value seq = argAt(a, 0, "sequence");
        auto* it = new IteratorObj(IteratorObj::ReversedIt);
        it->src = makeIterator(vm2, seq);
        return Value(it);
    });
    vm.registerBuiltin("enumerate", [](VM&, CallArgs& a) -> Value {
        auto* it = new IteratorObj(IteratorObj::EnumIt);
        it->src = argAt(a, 0, "iterable");
        it->enumStart = a.get("start", 1, Value(0)).isInt() ? a.get("start", 1, Value(0)).u.i : 0;
        return Value(it);
    });
    vm.registerBuiltin("zip", [](VM&, CallArgs& a) -> Value {
        if (a.pos.size() < 2) {
            auto* it = new IteratorObj(IteratorObj::EnumIt);
            it->src = a.pos.empty() ? Value() : a.pos[0];
            return Value(it);
        }
        auto* it = new IteratorObj(IteratorObj::ZipIt);
        it->src = a.pos[0];
        it->zipOther = a.pos[1];
        return Value(it);
    });
    vm.registerBuiltin("map", [](VM&, CallArgs& a) -> Value {
        auto* it = new IteratorObj(IteratorObj::MapIt);
        it->mapFunc = argAt(a, 0, "func");
        it->src = argAt(a, 1, "iterable");
        return Value(it);
    });
    vm.registerBuiltin("filter", [](VM&, CallArgs& a) -> Value {
        auto* it = new IteratorObj(IteratorObj::FilterIt);
        it->mapFunc = argAt(a, 0, "func");
        it->src = argAt(a, 1, "iterable");
        return Value(it);
    });
    vm.registerBuiltin("iter", [](VM& vm2, CallArgs& a) -> Value {
        return makeIterator(vm2, argAt(a, 0, "iterable"));
    });
    vm.registerBuiltin("next", [](VM& vm2, CallArgs& a) -> Value {
        Value it = argAt(a, 0, "iterator");
        if (it.isObj() && it.u.obj->type == ObjType::Iterator) {
            Value v;
            bool has = false;
            if (iterNext(vm2, it, v, has)) return v;
        } else if (it.isObj() && it.u.obj->type == ObjType::Generator) {
            try {
                return vm2.generatorNext(it.as<GeneratorObj>());
            } catch (StopIterationSignal&) {
                // 耗尽：有默认值就返回默认值，否则抛真正的 StopIteration 异常
                if (a.pos.size() >= 2) return a.pos[1];
                vm2.throwException(makeException("StopIteration", ""));
            }
        }
        if (a.pos.size() >= 2) return a.pos[1];
        vm2.throwException(makeException("StopIteration", ""));
    });
    vm.registerBuiltin("all", [](VM& vm2, CallArgs& a) -> Value {
        Value it = makeIterator(vm2, argAt(a, 0, "iterable"));
        Value v;
        bool has = false;
        while (iterNext(vm2, it, v, has))
            if (!vm2.truthyOf(v)) return Value(false);
        return Value(true);
    });
    vm.registerBuiltin("any", [](VM& vm2, CallArgs& a) -> Value {
        Value it = makeIterator(vm2, argAt(a, 0, "iterable"));
        Value v;
        bool has = false;
        while (iterNext(vm2, it, v, has))
            if (vm2.truthyOf(v)) return Value(true);
        return Value(false);
    });
    vm.registerBuiltin("hash", [](VM&, CallArgs& a) -> Value {
        return Value((int64_t)hashValue(argAt(a, 0, "obj")));
    });
    vm.registerBuiltin("repr", [](VM&, CallArgs& a) -> Value {
        return Value(new StrObj(reprValue(argAt(a, 0, "obj"))));
    });
    vm.registerBuiltin("id", [](VM&, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "obj");
        if (v.isObj()) return Value((int64_t)(uintptr_t)v.u.obj);
        if (v.isInt()) return Value(v.u.i);
        if (v.isFloat()) {
            int64_t u;
            memcpy(&u, &v.u.d, 8);
            return Value(u);
        }
        return Value((int64_t)0);
    });
    vm.registerBuiltin("chr", [](VM& vm2, CallArgs& a) -> Value {
        Value iv = argAt(a, 0, "i");
        if (!iv.isInt()) vm2.runtimeError("TypeError: chr() 需要整数");
        int64_t c = iv.u.i;
        if (c < 0 || c > 0x10FFFF)
            vm2.runtimeError(strfmt("ValueError: chr() 的参数超出范围: ", c));
        // 编码成 UTF-8。之前直接 (char)c 截成单字节，chr(0x4E2D) 得到乱码，
        // 而且对 >255 的值连长度都不对。
        std::string out;
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        } else {
            out += (char)(0xF0 | (c >> 18));
            out += (char)(0x80 | ((c >> 12) & 0x3F));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
        return Value(new StrObj(out));
    });
    vm.registerBuiltin("ord", [](VM& vm2, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "c");
        if (v.isObj() && v.u.obj->type == ObjType::Str) {
            auto& s = v.as<StrObj>()->s;
            if (s.size() != 1) vm2.runtimeError("ord() 需要单字符字符串");
            return Value((int64_t)(unsigned char)s[0]);
        }
        vm2.runtimeError("ord() 需要字符串");
    });
    // hex/oct/bin 负数要输出 "-0x1" 而不是把补码当成无符号数打成 0xffff…
    vm.registerBuiltin("hex", [](VM& vm2, CallArgs& a) -> Value {
        Value iv = argAt(a, 0, "i");
        if (!iv.isInt()) vm2.runtimeError("TypeError: hex() 需要整数");
        int64_t i = iv.u.i;
        std::string s = negPrefix(i, "0x");
        char buf[32];
        uint64_t u = i < 0 ? (uint64_t)0 - (uint64_t)i : (uint64_t)i;
        snprintf(buf, sizeof buf, "%llx", (unsigned long long)u);
        return Value(new StrObj(s + buf));
    });
    vm.registerBuiltin("oct", [](VM& vm2, CallArgs& a) -> Value {
        Value iv = argAt(a, 0, "i");
        if (!iv.isInt()) vm2.runtimeError("TypeError: oct() 需要整数");
        int64_t i = iv.u.i;
        std::string s = negPrefix(i, "0o");
        char buf[32];
        uint64_t u = i < 0 ? (uint64_t)0 - (uint64_t)i : (uint64_t)i;
        snprintf(buf, sizeof buf, "%llo", (unsigned long long)u);
        return Value(new StrObj(s + buf));
    });
    vm.registerBuiltin("bin", [](VM& vm2, CallArgs& a) -> Value {
        Value iv = argAt(a, 0, "i");
        if (!iv.isInt()) vm2.runtimeError("TypeError: bin() 需要整数");
        int64_t v = iv.u.i;
        if (v == 0) return Value(new StrObj("0b0"));
        std::string s = negPrefix(v, "0b");
        uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        bool started = false;
        for (int i = 63; i >= 0; i--) {
            bool bit = (u >> i) & 1;
            if (bit) started = true;
            if (started) s += bit ? '1' : '0';
        }
        return Value(new StrObj(s));
    });
    vm.registerBuiltin("format", [](VM& vm2, CallArgs& a) -> Value {
        Value v = argAt(a, 0, "value");
        std::string spec = a.pos.size() >= 2 ? strValue(a.pos[1]) : "";
        std::string s = strValue(v);
        if (!spec.empty() && v.isNum()) {
            int prec = atoi(spec.c_str() + (spec[0] == '.' ? 1 : 0));
            if (spec.find('.') == 0 || spec.find('f') != std::string::npos) {
                char buf[256];
                snprintf(buf, sizeof buf, "%.*f", prec, toD(v));
                s = buf;
            }
        }
        (void)vm2;
        return Value(new StrObj(s));
    });
    vm.registerBuiltin("open", [](VM& vm2, CallArgs& a) -> Value {
        std::string path = strValue(argAt(a, 0, "file"));
        std::string mode = a.pos.size() >= 2 ? strValue(a.pos[1]) : "r";
        for (auto& [k, v] : a.kw) if (k == "mode") mode = strValue(v);
        FILE* fp = fopen(path.c_str(), mode.c_str());
        if (!fp) {
            // 相对当前文件目录尝试
            vm2.runtimeError(strfmt("OSError: 无法打开文件 '", path, "'"));
        }
        auto* f = new FileObj();
        f->fp = fp;
        f->path = path;
        f->mode = mode;
        return Value(f);
    });
    vm.registerBuiltin("input", [](VM& vm2, CallArgs& a) -> Value {
        if (!a.pos.empty()) {
            fputs(strValue(a.pos[0]).c_str(), stdout);
            fflush(stdout);
        }
        std::string line;
        int c;
        bool got = false;
        while ((c = fgetc(stdin)) != EOF) {
            got = true;
            if (c == '\n') break;
            line += (char)c;
        }
        // 纯 EOF（没有读到任何字符）→ EOFError（Python 风格）
        // 读到部分内容但 EOF（管道无尾换行）→ 返回已读内容
        if (!got && line.empty())
            vm2.runtimeError("EOFError: EOF when reading a line");
        return Value(new StrObj(line));
    });
    // locals(): 当前帧的局部变量快照（按变量名）
    vm.registerBuiltin("locals", [](VM& vm2, CallArgs& a) -> Value {
        (void)a;
        auto* d = new DictObj();
        auto& st = VM::callStack;
        if (st.empty() || !vm2.prog) return Value(d);
        Frame* fr = st.back();
        if (!fr->fn) return Value(d);
        const auto& nm = vm2.names();
        size_t n = std::min(fr->locals.size(), fr->fn->local_names.size());
        for (size_t i = 0; i < n; i++) {
            uint32_t ni = fr->fn->local_names[i];
            if (ni == UINT32_MAX || ni >= nm.size()) continue;
            if (fr->locals[i].isUnbound()) continue;
            d->set(Value(new StrObj(nm[ni])), fr->locals[i]);
        }
        return Value(d);
    });
    // globals(): 当前模块全局命名空间的快照
    vm.registerBuiltin("globals", [](VM& vm2, CallArgs& a) -> Value {
        (void)a;
        auto* d = new DictObj();
        auto& st = VM::callStack;
        if (st.empty()) return Value(d);
        ModuleObj* m = st.back()->module;
        if (!m) return Value(d);
        std::lock_guard<std::mutex> lk(m->mu);
        m->globals.forEach([&](uint32_t k, const Value& val) {
            d->set(Value(new StrObj(uidName(k))), val);
        });
        return Value(d);
    });
    vm.registerBuiltin("compile", [](VM& vm2, CallArgs& a) -> Value {
        std::string src = strValue(argAt(a, 0, "source"));
        std::string filename = a.pos.size() >= 2 ? strValue(a.pos[1]) : "<string>";
        std::string mode = a.pos.size() >= 3 ? strValue(a.pos[2]) : "exec";
        return vm2.doCompile(src, filename, mode);
    });
    vm.registerBuiltin("exec", [](VM& vm2, CallArgs& a) -> Value {
        Value codeV = argAt(a, 0, "code");
        Value gv = a.pos.size() >= 2 ? a.pos[1] : Value();
        ModuleObj* globals = globalsFromValue(gv);
        Value r = vm2.doExec(codeV, globals);
        syncGlobalsToValue(globals, gv);   // dict 作为 globals 时写回
        return r;
    });
    vm.registerBuiltin("eval", [](VM& vm2, CallArgs& a) -> Value {
        Value codeV = argAt(a, 0, "source");
        Value gv = a.pos.size() >= 2 ? a.pos[1] : Value();
        if (codeV.isObj() && codeV.u.obj->type == ObjType::Str) {
            std::string src = strValue(codeV);
            // 兼容旧行为：字符串第二参数当 filename；对象参数当 globals
            std::string filename = (gv.isObj() && gv.u.obj->type == ObjType::Str)
                                       ? strValue(gv) : "<string>";
            codeV = vm2.doCompile(src, filename, "eval");  // mode 由 doCompile 处理
        }
        ModuleObj* globals = globalsFromValue(gv);
        Value r = vm2.doExec(codeV, globals);
        syncGlobalsToValue(globals, gv);
        return r;
    });

    // sleep1ms（保留：显式让出 1ms，用户代码也可调用）
    vm.registerBuiltin("sleep1ms", [](VM&, CallArgs&) -> Value {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return Value();
    });

    // select 的等待原语（编译器内部使用，不加下划线前缀以便直接生成字节码）：
    //   __chan_seq()      → 当前通道代数（在尝试各 case 之前采样）
    //   __chan_wait(s)    → 阻塞到代数 != s（任何通道的收发/关闭都会推进代数）
    // 语义要点：采样在尝试之前，所以「变化发生在尝试之后、等待之前」不会
    // 丢失唤醒——等待的谓词是"代数变了"，不是"某通道就绪"。
    vm.registerBuiltin("__chan_seq", [](VM&, CallArgs&) -> Value {
        return Value((int64_t)chanSeq());
    });
    vm.registerBuiltin("__chan_wait", [](VM&, CallArgs& a) -> Value {
        int64_t s = a.pos.empty() ? 0 : (a.pos[0].isInt() ? a.pos[0].u.i : 0);
        chanWaitChange((uint64_t)s);
        return Value();
    });

    // make(chan T, cap?)：创建通道（参数为类型描述字符串）
    vm.registerBuiltin("make", [](VM& vm2, CallArgs& a) -> Value {
        if (a.pos.empty()) vm2.runtimeError("make() 需要参数");
        // make(chan int, 5) / make(chan T)
        if (a.pos[0].isObj() && a.pos[0].u.obj->type == ObjType::Str) {
            std::string t = strValue(a.pos[0]);
            if (t.rfind("chan", 0) == 0) {
                size_t cap = 0;
                if (a.pos.size() >= 2 && a.pos[1].isInt()) cap = (size_t)a.pos[1].u.i;
                return Value(new ChanObj(cap));
            }
            vm2.runtimeError(strfmt("make 不支持类型 '", t, "'"));
        }
        vm2.runtimeError("make 需要类型参数（如 make(chan int, 5)）");
    });

    // 装箱类型 Integer/Double/Boolean/String（对象包装 + 自动拆箱）
    auto makeBoxClass = [&](const char* name, ObjType scalar) {
        auto* c = new ClassObj();
        c->name = name;
        c->isBuiltin = true;
        c->builtinType = (int)scalar;
        // 构造：Integer(5) → Instance{attrs.value=标量}
        auto* initFn = new FuncObj();
        initFn->name = "__init__";
        initFn->boxInit = true;
        initFn->native = [](VM&, CallArgs& a) -> Value {
            // self, value（BoundMethod 已传 self）
            if (a.pos.size() >= 2) {
                Value self = a.pos[0];
                if (self.isObj() && self.u.obj->type == ObjType::Instance)
                    self.as<InstanceObj>()->setAttr(LAX_UID("value"), a.pos[1]);
            }
            return Value();
        };
        c->methods[LAX_UID("__init__")] = Value(initFn);
        vm.builtins.set(internUid(name), Value(c));
    };
    makeBoxClass("Integer", ObjType::Int);
    makeBoxClass("Double", ObjType::Float);
    makeBoxClass("Boolean", ObjType::Bool);
    makeBoxClass("String", ObjType::Str);

    // 内建类型名 → 类型对象（可调用转换 + isinstance 识别）
    vm.builtins.set(LAX_UID("str"), builtinTypeClass(ObjType::Str));
    vm.builtins.set(LAX_UID("int"), builtinTypeClass(ObjType::Int));
    vm.builtins.set(LAX_UID("float"), builtinTypeClass(ObjType::Float));
    vm.builtins.set(LAX_UID("bool"), builtinTypeClass(ObjType::Bool));
    vm.builtins.set(LAX_UID("list"), builtinTypeClass(ObjType::List));
    vm.builtins.set(LAX_UID("tuple"), builtinTypeClass(ObjType::Tuple));
    vm.builtins.set(LAX_UID("set"), builtinTypeClass(ObjType::Set));
    vm.builtins.set(LAX_UID("dict"), builtinTypeClass(ObjType::Dict));
    vm.builtins.set(LAX_UID("range"), builtinTypeClass(ObjType::Range));

    // bytearray（可变）/ bytes（不可变）：共用 ByteArrayObj，靠 frozen 区分。
    // 两者各有一个类型对象，`type(x)` / `isinstance(x, bytes)` 才能分清。
    auto makeBytesClass = [&](const char* name, JitIntrinsic ji) {
        auto* c = new ClassObj();
        c->name = name;
        c->isBuiltin = true;
        c->builtinType = (int)ObjType::ByteArray;
        c->jitIntrinsic = (uint8_t)ji;
        vm.builtins.set(internUid(name), Value(c));
    };
    makeBytesClass("bytearray", JI_CLASS_BYTEARRAY);
    makeBytesClass("bytes", JI_CLASS_BYTES);

    // 同步原语：Lock() 返回互斥锁对象，配合 acquire/release 保护共享状态
    vm.registerBuiltin("Lock", [](VM&, CallArgs&) -> Value {
        return Value(new LockObj());
    });

    // 内建异常类层次：Exception / ValueError / TypeError / ...
    registerExceptionClasses(vm);
    (void)vm;
}

// ---------------------------------------------------------------- 内置模块创建
static void setMod(ModuleObj* m, const std::string& k, const Value& v) { m->setGlobal(k, v); }

// 全局指令表条目 → dict（cmd 模块用）
static Value cmdEntryDict(const CmdEntry& e) {
    auto* d = new DictObj();
    d->setStr("name", Value(new StrObj(e.name)));
    d->setStr("help", Value(new StrObj(e.help)));
    d->setStr("kind", Value(new StrObj(e.kind)));
    d->setStr("path", Value(new StrObj(e.kind == "script" ? e.script : e.so)));
    return Value(d);
}

// 满血标准库扩展（stdlib.cpp）：优先接管升级/新增的模块；返回 nullptr 走下方原有实现
ModuleObj* createExtendedModule(VM& vm, const std::string& name);
// SQL 与注册表（sqlmod.cpp）：sqlite 包装 + 类 Windows 注册表 API
ModuleObj* createSqlRegistryModule(VM& vm, const std::string& name);
// 轻量动态链接（ext_api.cpp）：ffi.load 运行时 dlopen ABI2 .so
ModuleObj* createFfiModule(VM& vm);
// PEG / 解析组合子（pegmod.cpp，愿望清单 4.1）
ModuleObj* createPegModule(VM& vm);
ModuleObj* createAppModule(VM& vm);
#include "reactive.h"
// 代码准引用 / hygienic codegen（quotemod.cpp，愿望清单 4.2）
ModuleObj* createQuoteModule(VM& vm);
// Cordis 插件框架 / SPI / 动态代理（愿望清单 3 + 4.3）
ModuleObj* createCordisModule(VM& vm);
ModuleObj* createUtilModule(VM& vm);
ModuleObj* createProxyModule(VM& vm);
ModuleObj* createSystemModule(VM& vm);
// 增量构建 DAG（buildgraphmod.cpp，愿望清单 4.5）
ModuleObj* createBuildGraphModule(VM& vm, const std::string& name);
// Source Map v3 生成（sourcemapmod.cpp，愿望清单 4.6）
ModuleObj* createSourceMapModule(VM& vm);

ModuleObj* createBuiltinModule(VM& vm, const std::string& name) {
    if (ModuleObj* ext = createExtendedModule(vm, name)) return ext;
    if (ModuleObj* sq = createSqlRegistryModule(vm, name)) return sq;
    if (name == "system") return createSystemModule(vm);
    if (name == "peg") return createPegModule(vm);
    if (name == "app") return createAppModule(vm);
    if (name == "quote") return createQuoteModule(vm);
    if (name == "cordis") return createCordisModule(vm);
    if (name == "util") return createUtilModule(vm);
    if (name == "proxy") return createProxyModule(vm);
    if (name == "buildgraph" || name == "incremental") return createBuildGraphModule(vm, name);
    if (name == "sourcemap") return createSourceMapModule(vm);
    if (name == "ffi") return createFfiModule(vm);
    if (name == "cmd") {
        // 全局指令管理：读写全局注册表 $X_HOME/cmds.json
        // （C++ 扩展指令与 x-lang 的 xen_cmd 脚本指令同表）。
        auto* m = new ModuleObj("cmd");
        // cmd.list() -> list[dict]：全部已注册指令
        vm.registerBuiltinInModule(m, "list", [](VM&, CallArgs&) -> Value {
            std::vector<CmdEntry> entries;
            cmdsLoad(entries);
            auto* r = new ListObj();
            for (auto& e : entries) r->items.push_back(cmdEntryDict(e));
            return Value(r);
        });
        // cmd.info(name) -> dict | None
        vm.registerBuiltinInModule(m, "info", [](VM&, CallArgs& a) -> Value {
            if (a.pos.empty()) return Value();
            CmdEntry e;
            if (!cmdsFind(strValue(a.pos[0]), e)) return Value();
            return cmdEntryDict(e);
        });
        // cmd.exists(name) -> bool
        vm.registerBuiltinInModule(m, "exists", [](VM&, CallArgs& a) -> Value {
            if (a.pos.empty()) return Value(false);
            return Value(cmdsExists(strValue(a.pos[0])));
        });
        // cmd.remove(name) -> bool：移除一条；so 型顺带删掉复制过去的 .so
        vm.registerBuiltinInModule(m, "remove", [](VM&, CallArgs& a) -> Value {
            if (a.pos.empty()) return Value(false);
            std::string err;
            return Value(cmdsRemove(strValue(a.pos[0]), &err));
        });
        // cmd.registry_path() -> str：注册表文件路径
        vm.registerBuiltinInModule(m, "registry_path", [](VM&, CallArgs&) -> Value {
            return Value(new StrObj(cmdsPath()));
        });
        return m;
    }
    if (name == "sys") {
        auto* m = new ModuleObj("sys");
        auto* argv = new ListObj();
        for (auto& s : vm.argv) argv->items.push_back(Value(new StrObj(s)));
        setMod(m, "argv", Value(argv));
        setMod(m, "platform", Value(new StrObj(
#ifdef __linux__
            "linux"
#elif __APPLE__
            "macos"
#elif _WIN32
            "windows"
#else
            "unknown"
#endif
            )));
        setMod(m, "version", Value(new StrObj("x-lang 1.0")));
        // stdin / stdout / stderr：FileObj 包装标准流（owned=false 不 fclose）
        {
            auto* si = new FileObj();
            si->fp = stdin;
            si->path = "<stdin>";
            si->mode = "r";
            si->owned = false;
            setMod(m, "stdin", Value(si));
            auto* so = new FileObj();
            so->fp = stdout;
            so->path = "<stdout>";
            so->mode = "w";
            so->owned = false;
            setMod(m, "stdout", Value(so));
            auto* se = new FileObj();
            se->fp = stderr;
            se->path = "<stderr>";
            se->mode = "w";
            se->owned = false;
            setMod(m, "stderr", Value(se));
        }
        vm.registerBuiltinInModule(m, "exit", [](VM&, CallArgs& a) -> Value {
            int code = a.pos.empty() ? 0 : (int)a.pos[0].u.i;
            exit(code);
        });
        return m;
    }
    if (name == "os") {
        auto* m = new ModuleObj("os");
        vm.registerBuiltinInModule(m, "getcwd", [](VM&, CallArgs&) -> Value {
            char buf[4096];
            if (!getcwd(buf, sizeof buf)) return Value(new StrObj(""));
            return Value(new StrObj(buf));
        });
        vm.registerBuiltinInModule(m, "listdir", [](VM&, CallArgs& a) -> Value {
            std::string path = a.pos.empty() ? "." : strValue(a.pos[0]);
            auto* r = new ListObj();
            DIR* d = opendir(path.c_str());
            if (d) {
                while (struct dirent* e = readdir(d)) {
                    if (std::string(e->d_name) == "." || std::string(e->d_name) == "..") continue;
                    r->items.push_back(Value(new StrObj(e->d_name)));
                }
                closedir(d);
            }
            return Value(r);
        });
        vm.registerBuiltinInModule(m, "remove", [](VM&, CallArgs& a) -> Value {
            remove(strValue(a.pos[0]).c_str());
            return Value();
        });
        vm.registerBuiltinInModule(m, "path_join", [](VM&, CallArgs& a) -> Value {
            std::string out;
            for (size_t i = 0; i < a.pos.size(); i++) {
                if (i && !out.empty() && out.back() != '/') out += "/";
                out += strValue(a.pos[i]);
            }
            return Value(new StrObj(out));
        });
        return m;
    }
    if (name == "math") {
        auto* m = new ModuleObj("math");
        auto reg = [&](const char* n, NativeFunction f) { setMod(m, n, vm.makeNative(n, std::move(f))); };
        reg("sqrt", [](VM&, CallArgs& a) -> Value { return Value(sqrt(toD(a.pos[0]))); });
        reg("sin", [](VM&, CallArgs& a) -> Value { return Value(sin(toD(a.pos[0]))); });
        reg("cos", [](VM&, CallArgs& a) -> Value { return Value(cos(toD(a.pos[0]))); });
        reg("tan", [](VM&, CallArgs& a) -> Value { return Value(tan(toD(a.pos[0]))); });
        reg("log", [](VM&, CallArgs& a) -> Value {
            return Value(a.pos.size() >= 2 ? log(toD(a.pos[0])) / log(toD(a.pos[1]))
                                            : log(toD(a.pos[0])));
        });
        reg("log2", [](VM&, CallArgs& a) -> Value { return Value(log2(toD(a.pos[0]))); });
        reg("log10", [](VM&, CallArgs& a) -> Value { return Value(log10(toD(a.pos[0]))); });
        reg("exp", [](VM&, CallArgs& a) -> Value { return Value(exp(toD(a.pos[0]))); });
        reg("pow", [](VM& vm2, CallArgs& a) -> Value {
            double x = toD(a.pos[0]), y = toD(a.pos[1]);
            if (x < 0 && y != std::floor(y))
                vm2.runtimeError("ValueError: math domain error");
            return Value(std::pow(x, y)); });
        reg("floor", [](VM&, CallArgs& a) -> Value { return Value((int64_t)floor(toD(a.pos[0]))); });
        reg("ceil", [](VM&, CallArgs& a) -> Value { return Value((int64_t)ceil(toD(a.pos[0]))); });
        reg("fabs", [](VM&, CallArgs& a) -> Value { return Value(fabs(toD(a.pos[0]))); });
        reg("atan2", [](VM&, CallArgs& a) -> Value { return Value(atan2(toD(a.pos[0]), toD(a.pos[1]))); });
        reg("degrees", [](VM&, CallArgs& a) -> Value { return Value(toD(a.pos[0]) * 180.0 / M_PI); });
        reg("radians", [](VM&, CallArgs& a) -> Value { return Value(toD(a.pos[0]) * M_PI / 180.0); });
        setMod(m, "pi", Value(M_PI));
        setMod(m, "e", Value(M_E));
        setMod(m, "inf", Value(INFINITY));
        return m;
    }
    if (name == "json") {
        auto* m = new ModuleObj("json");
        // 简化的 JSON 解析/生成
        vm.registerBuiltinInModule(m, "dumps", [](VM&, CallArgs& a) -> Value {
            std::function<std::string(const Value&, int)> dump =
                [&](const Value& v, int depth) -> std::string {
                if (depth > 64) return "null";
                switch (v.tag) {
                    case TAG_NONE: return "null";
                    case TAG_BOOL: return v.u.b ? "true" : "false";
                    case TAG_INT: return std::to_string(v.u.i);
                    case TAG_FLOAT: {
                        char buf[64];
                        snprintf(buf, sizeof buf, "%.17g", v.u.d);
                        return buf;
                    }
                    case TAG_OBJ: {
                        switch (v.u.obj->type) {
                            case ObjType::Str: {
                                std::string out = "\"";
                                for (char c : v.as<StrObj>()->s) {
                                    if (c == '"') out += "\\\"";
                                    else if (c == '\\') out += "\\\\";
                                    else if (c == '\n') out += "\\n";
                                    else if (c == '\t') out += "\\t";
                                    else if ((unsigned char)c < 0x20) {
                                        char b[8];
                                        snprintf(b, sizeof b, "\\u%04x", c);
                                        out += b;
                                    } else out += c;
                                }
                                out += "\"";
                                return out;
                            }
                            case ObjType::List: {
                                std::string out = "[";
                                auto& it = v.as<ListObj>()->items;
                                for (size_t i = 0; i < it.size(); i++) {
                                    if (i) out += ",";
                                    out += dump(it[i], depth + 1);
                                }
                                return out + "]";
                            }
                            case ObjType::Tuple: {
                                std::string out = "[";
                                auto& it = v.as<TupleObj>()->items;
                                for (size_t i = 0; i < it.size(); i++) {
                                    if (i) out += ",";
                                    out += dump(it[i], depth + 1);
                                }
                                return out + "]";
                            }
                            case ObjType::Dict: {
                                std::string out = "{";
                                auto& es = v.as<DictObj>()->entries;
                                for (size_t i = 0; i < es.size(); i++) {
                                    if (i) out += ",";
                                    out += dump(es[i].first, depth + 1) + ":" +
                                           dump(es[i].second, depth + 1);
                                }
                                return out + "}";
                            }
                            default: return "null";
                        }
                    }
                }
                return "null";
            };
            if (a.pos.empty()) return Value(new StrObj("null"));
            return Value(new StrObj(dump(a.pos[0], 0)));
        });
        vm.registerBuiltinInModule(m, "loads", [](VM& vm2, CallArgs& a) -> Value {
            std::string s = strValue(a.pos[0]);
            size_t pos = 0;
            std::function<Value()> parseValue;
            auto skipWs = [&] { while (pos < s.size() && isspace((unsigned char)s[pos])) pos++; };
            parseValue = [&]() -> Value {
                skipWs();
                if (pos >= s.size()) throw RuntimeError("JSON 解析错误");
                char c = s[pos];
                if (c == '"') {
                    pos++;
                    std::string out;
                    while (pos < s.size() && s[pos] != '"') {
                        if (s[pos] == '\\' && pos + 1 < s.size()) {
                            pos++;
                            char e = s[pos];
                            if (e == 'n') out += '\n';
                            else if (e == 't') out += '\t';
                            else if (e == 'r') out += '\r';
                            else out += e;
                        } else out += s[pos];
                        pos++;
                    }
                    if (pos >= s.size()) throw RuntimeError("JSON 字符串未闭合");
                    pos++;
                    return Value(new StrObj(out));
                }
                if (c == '{') {
                    pos++;
                    auto* d = new DictObj();
                    skipWs();
                    if (pos < s.size() && s[pos] == '}') { pos++; return Value(d); }
                    while (true) {
                        Value k = parseValue();
                        skipWs();
                        if (pos >= s.size() || s[pos] != ':') throw RuntimeError("JSON 期望 ':'");
                        pos++;
                        Value v = parseValue();
                        d->set(k, v);
                        skipWs();
                        if (pos < s.size() && s[pos] == ',') { pos++; continue; }
                        if (pos < s.size() && s[pos] == '}') { pos++; break; }
                        throw RuntimeError("JSON 期望 ',' 或 '}'");
                    }
                    return Value(d);
                }
                if (c == '[') {
                    pos++;
                    auto* l = new ListObj();
                    skipWs();
                    if (pos < s.size() && s[pos] == ']') { pos++; return Value(l); }
                    while (true) {
                        l->items.push_back(parseValue());
                        skipWs();
                        if (pos < s.size() && s[pos] == ',') { pos++; continue; }
                        if (pos < s.size() && s[pos] == ']') { pos++; break; }
                        throw RuntimeError("JSON 期望 ',' 或 ']'");
                    }
                    return Value(l);
                }
                if (s.compare(pos, 4, "true") == 0) { pos += 4; return Value(true); }
                if (s.compare(pos, 5, "false") == 0) { pos += 5; return Value(false); }
                if (s.compare(pos, 4, "null") == 0) { pos += 4; return Value(); }
                // 数字
                size_t start = pos;
                if (pos < s.size() && (s[pos] == '-' || s[pos] == '+')) pos++;
                bool isFloat = false;
                while (pos < s.size() && (isdigit((unsigned char)s[pos]) || s[pos] == '.' ||
                                          s[pos] == 'e' || s[pos] == 'E' ||
                                          s[pos] == '-' || s[pos] == '+')) {
                    if (s[pos] == '.' || s[pos] == 'e' || s[pos] == 'E') isFloat = true;
                    pos++;
                }
                if (pos == start) { (void)vm2; throw RuntimeError("JSON 解析错误"); }
                std::string num = s.substr(start, pos - start);
                if (isFloat) return Value(strtod(num.c_str(), nullptr));
                return Value((int64_t)strtoll(num.c_str(), nullptr, 10));
            };
            return parseValue();
        });
        return m;
    }
    if (name == "time") {
        auto* m = new ModuleObj("time");
        vm.registerBuiltinInModule(m, "time", [](VM&, CallArgs&) -> Value {
            auto now = std::chrono::system_clock::now();
            auto d = now.time_since_epoch();
            return Value((double)std::chrono::duration_cast<std::chrono::milliseconds>(d).count() / 1000.0);
        });
        vm.registerBuiltinInModule(m, "sleep", [](VM&, CallArgs& a) -> Value {
            double sec = a.pos.empty() ? 0 : toD(a.pos[0]);
            std::this_thread::sleep_for(std::chrono::duration<double>(sec));
            return Value();
        });
        vm.registerBuiltinInModule(m, "perf_counter", [](VM&, CallArgs&) -> Value {
            auto now = std::chrono::steady_clock::now();
            return Value((double)std::chrono::duration_cast<std::chrono::nanoseconds>(
                             now.time_since_epoch()).count() / 1e9);
        });
        return m;
    }
    // ---- re 模块 ----
    if (name == "re") {
        auto* m = new ModuleObj("re");
        // 参数校验：过去 re.* 直接取 a.pos[0] / a.pos[1]，缺参就是 vector 越界
        auto needArgs = [](CallArgs& a, size_t n, const char* who) {
            if (a.pos.size() < n)
                throw RuntimeError(strfmt("TypeError: re.", who, "() 需要 ", n, " 个参数，得到 ",
                                          a.pos.size()));
        };
        // 可选 flags：位置参数或关键字 flags；支持 re.DOTALL/IGNORECASE/MULTILINE
        auto flagsOf = [](CallArgs& a, size_t idx) -> int {
            for (auto& [k, v] : a.kw)
                if (k == "flags" && v.isInt()) return (int)v.u.i;
            if (a.pos.size() > idx && a.pos[idx].isInt()) return (int)a.pos[idx].u.i;
            return 0;
        };
        auto compileFn = [needArgs, flagsOf](VM&, CallArgs& a) -> Value {
            needArgs(a, 1, "compile");
            std::string pat = strValue(a.pos[0]);
            int flags = flagsOf(a, 1);
            void* rx = compileRegexWithFlags(pat, flags);
            auto* p = new PatternObj();
            p->pattern = pat; p->flags = flags; p->regex = rx;
            p->groupNames = extractRegexGroupNames(pat);
            return Value(p);
        };
        setMod(m, "compile", vm.makeNative("compile", compileFn));

        // 内部：取 PatternObj；若给的是字符串则临时编译一份（并应用 flags）。
        //
        // 返回 Value（而不是裸 PatternObj*）：临时编译出来的 PatternObj
        // 带一个 std::regex，过去从没有释放过 —— re.search("a", s) 每调一次
        // 泄漏一个 Pattern（20 万次失败匹配 RSS ~200MB）。交给 Value 管引用计数
        // 之后，函数返回时自动回收。
        auto ensurePattern = [](VM&, const Value& v, int flags) -> Value {
            std::string pat;
            if (v.isObj() && v.u.obj->type == ObjType::Pattern) {
                auto* p0 = v.as<PatternObj>();
                if (flags == 0) return v;
                pat = p0->pattern;
            } else {
                pat = strValue(v);
            }
            void* rx = compileRegexWithFlags(pat, flags);
            auto* p = new PatternObj();
            p->pattern = pat; p->flags = flags; p->regex = rx;
            p->groupNames = extractRegexGroupNames(pat);
            return Value(p);
        };

        vm.registerBuiltinInModule(m, "match", [ensurePattern, needArgs, flagsOf](VM& v, CallArgs& a) -> Value {
            needArgs(a, 2, "match");
            Value pv = ensurePattern(v, a.pos[0], flagsOf(a, 2));
            return makeRegexMatch(pv.as<PatternObj>(), strValue(a.pos[1]), 1);
        });
        vm.registerBuiltinInModule(m, "search", [ensurePattern, needArgs, flagsOf](VM& v, CallArgs& a) -> Value {
            needArgs(a, 2, "search");
            Value pv = ensurePattern(v, a.pos[0], flagsOf(a, 2));
            return makeRegexMatch(pv.as<PatternObj>(), strValue(a.pos[1]), 0);
        });
        vm.registerBuiltinInModule(m, "fullmatch", [ensurePattern, needArgs, flagsOf](VM& v, CallArgs& a) -> Value {
            needArgs(a, 2, "fullmatch");
            Value pv = ensurePattern(v, a.pos[0], flagsOf(a, 2));
            return makeRegexMatch(pv.as<PatternObj>(), strValue(a.pos[1]), 2);
        });
        vm.registerBuiltinInModule(m, "findall", [ensurePattern, needArgs, flagsOf](VM& v, CallArgs& a) -> Value {
            needArgs(a, 2, "findall");
            Value pv = ensurePattern(v, a.pos[0], flagsOf(a, 2));
            std::string subj = strValue(a.pos[1]);
            auto* r = new ListObj();
            for (auto& h : regexFindAll(pv.as<PatternObj>(), subj, 3))
                r->items.push_back(regexFindallItem(h, subj));
            return Value(r);
        });
        vm.registerBuiltinInModule(m, "finditer", [ensurePattern, needArgs, flagsOf](VM& v, CallArgs& a) -> Value {
            needArgs(a, 2, "finditer");
            Value pv = ensurePattern(v, a.pos[0], flagsOf(a, 2));
            PatternObj* p = pv.as<PatternObj>();
            std::string subj = strValue(a.pos[1]);
            auto* r = new ListObj();
            for (auto& h : regexFindAll(p, subj, 3)) {
                auto* m2 = new RegexMatchObj();
                m2->subject = subj;   // 各自独立副本
                m2->pattern = p;
                p->incref();
                m2->spans = h.groups;
                r->items.push_back(Value(m2));
            }
            return Value(r);
        });
        vm.registerBuiltinInModule(m, "sub", [ensurePattern, needArgs, flagsOf](VM& v, CallArgs& a) -> Value {
            needArgs(a, 3, "sub");
            Value pv = ensurePattern(v, a.pos[0], flagsOf(a, 3));
            PatternObj* pat = pv.as<PatternObj>();
            std::string subj = strValue(a.pos[2]);
            bool replIsStr = a.pos[1].isObj() && a.pos[1].u.obj->type == ObjType::Str;
            bool replIsCallable = false;
            if (!replIsStr) {
                const Value& rv = a.pos[1];
                if (rv.isObj() && (rv.u.obj->type == ObjType::Func ||
                                   rv.u.obj->type == ObjType::BoundMethod ||
                                   rv.u.obj->type == ObjType::Class))
                    replIsCallable = true;
                else if (rv.isObj() && rv.u.obj->type == ObjType::Instance) {
                    auto* inst = rv.as<InstanceObj>();
                    replIsCallable = inst->cls && inst->cls->methods.count(LAX_UID("__call__")) > 0;
                }
            }
            if (!replIsStr && !replIsCallable)
                v.runtimeError(strfmt("TypeError: re.sub 的替换参数须为 str 或可调用对象（回调接收 match），得到 ",
                                      typeNameOf(a.pos[1])));
            std::string repl = replIsStr ? strValue(a.pos[1]) : std::string();
            std::string result;
            size_t last = 0;
            for (auto& h : regexFindAll(pat, subj, 3)) {
                auto [pos, len] = h.groups[0].second;
                result += subj.substr(last, pos - last);
                if (replIsStr) {
                    result += expandRegexReplacement(repl, h, subj);
                } else {
                    auto* m2 = new RegexMatchObj();
                    m2->subject = subj;
                    m2->pattern = pat;
                    pat->incref();
                    m2->spans = h.groups;
                    CallArgs ca;
                    ca.pos.push_back(Value(m2));
                    Value rv = v.callValue(a.pos[1], ca);
                    if (!rv.isObj() || rv.u.obj->type != ObjType::Str)
                        v.runtimeError(strfmt("TypeError: re.sub 的替换回调须返回 str，得到 ",
                                              typeNameOf(rv)));
                    result += rv.as<StrObj>()->s;
                }
                last = pos + len;
            }
            result += subj.substr(last);
            return Value(new StrObj(result));
        });
        vm.registerBuiltinInModule(m, "split", [ensurePattern, needArgs, flagsOf](VM& v, CallArgs& a) -> Value {
            needArgs(a, 2, "split");
            Value pv = ensurePattern(v, a.pos[0], flagsOf(a, 2));
            std::string subj = strValue(a.pos[1]);
            auto* r = new ListObj();
            size_t last = 0;
            for (auto& h : regexFindAll(pv.as<PatternObj>(), subj, 3)) {
                auto [pos, len] = h.groups[0].second;
                r->items.push_back(Value(new StrObj(subj.substr(last, pos - last))));
                last = pos + len;
            }
            r->items.push_back(Value(new StrObj(subj.substr(last))));
            return Value(r);
        });
        setMod(m, "DOTALL", Value((int64_t)1));
        setMod(m, "IGNORECASE", Value((int64_t)2));
        setMod(m, "MULTILINE", Value((int64_t)4));
        return m;
    }

    // ---- argparse 模块 ----
    if (name == "argparse") {
        auto* m = new ModuleObj("argparse");
        vm.registerBuiltinInModule(m, "ArgumentParser", [](VM&, CallArgs& a) -> Value {
            auto* p = new ArgParserObj();
            for (auto& [k, v] : a.kw) {
                if (k == "prog") p->prog = strValue(v);
                else if (k == "description") p->description = strValue(v);
            }
            if (!a.pos.empty()) p->prog = strValue(a.pos[0]);
            return Value(p);
        });
        // parser 方法（通过实例方法表——ArgParserObj 需要方法表）
        // 在 obj.cpp methodsForType 中注册（parserMethods）
        return m;
    }

    // ---- ast 模块 ----
    if (name == "ast") {
        auto* m = new ModuleObj("ast");
        // 解析 x 自身源码 → AST 节点（内建默认语法）
        auto parseX = [](const std::string& src, const std::string& fn) -> Value {
            try {
                Lexer lx(src, fn);
                Parser p(lx.tokenize(), fn);
                ast::Module* mod = p.parseModule();
                auto* node = new AstNodeObj();
                node->node = mod;
                node->typeName = "Module";
                // 保活 arena：把 arena 转为 shared_ptr
                auto arena = std::make_shared<std::vector<std::unique_ptr<ast::AST>>>(p.takeArena());
                node->arena = arena;
                return Value(node);
            } catch (XError& e) {
                throw RuntimeError(strfmt("SyntaxError: ", e.what()));
            }
        };
        // 可插拔语法注册表：名字 → 解析函数(src, filename) -> 节点/值
        Value grammars(new DictObj());
        {
            auto* xfn = new FuncObj();
            xfn->name = "x";
            xfn->native = [parseX](VM&, CallArgs& a) -> Value {
                std::string src = a.pos.empty() ? std::string() : strValue(a.pos[0]);
                std::string fn = a.pos.size() >= 2 ? strValue(a.pos[1]) : "<string>";
                return parseX(src, fn);
            };
            grammars.as<DictObj>()->set(Value(new StrObj("x")), Value(xfn));
        }
        auto isStrV = [](const Value& v) {
            return v.isObj() && v.u.obj->type == ObjType::Str;
        };
        vm.registerBuiltinInModule(m, "parse", [parseX, grammars, isStrV](VM& vm2, CallArgs& a) -> Value {
            if (a.pos.empty() || !isStrV(a.pos[0]))
                throw RuntimeError("TypeError: ast.parse() 需要源码字符串");
            std::string src = strValue(a.pos[0]);
            std::string fn = "<string>";
            Value grammar;
            bool hasGrammar = false;
            if (a.has("filename")) fn = strValue(a.get("filename", 0));
            if (a.has("grammar")) { grammar = a.get("grammar", 0); hasGrammar = true; }
            if (a.pos.size() >= 2) {
                if (isStrV(a.pos[1])) fn = strValue(a.pos[1]);
                else { grammar = a.pos[1]; hasGrammar = true; }
            }
            if (a.pos.size() >= 3) { grammar = a.pos[2]; hasGrammar = true; }
            if (!hasGrammar || grammar.isNone()) return parseX(src, fn);
            Value target = grammar;
            if (isStrV(grammar)) {
                std::string gname = strValue(grammar);
                Value found;
                if (!grammars.as<DictObj>()->get(Value(new StrObj(gname)), found) ||
                    found.isNone())
                    throw RuntimeError(strfmt("ValueError: 未注册的语法 '", gname, "'"));
                target = found;
            } else if (grammar.isObj() && grammar.u.obj->type == ObjType::Instance) {
                // 带 .parse 方法的语法对象（例如 peg 规则 / Grammar）
                Value method;
                if (loadAttr(vm2, grammar, "parse", method)) target = method;
            }
            // 已注册的语法也可以是带 .parse() 的对象（peg.Grammar / 规则）
            if (target.isObj() && target.u.obj->type == ObjType::Instance) {
                Value method;
                if (loadAttr(vm2, target, "parse", method)) target = method;
            }
            if (!target.isObj() ||
                (target.u.obj->type != ObjType::Func &&
                 target.u.obj->type != ObjType::BoundMethod))
                throw RuntimeError("TypeError: grammar 须为已注册语法名、解析函数或带 parse() 的对象");
            CallArgs ca;
            ca.pos.push_back(Value(new StrObj(src)));
            ca.pos.push_back(Value(new StrObj(fn)));
            return vm2.callValue(target, ca);
        });
        vm.registerBuiltinInModule(m, "register_grammar", [grammars, isStrV](VM&, CallArgs& a) -> Value {
            if (a.pos.size() < 2 || !isStrV(a.pos[0]))
                throw RuntimeError("TypeError: ast.register_grammar(name, fn) 需要语法名与解析函数");
            std::string gname = strValue(a.pos[0]);
            grammars.as<DictObj>()->set(Value(new StrObj(gname)), a.pos[1]);
            return a.pos[1];
        });
        vm.registerBuiltinInModule(m, "grammars", [grammars](VM&, CallArgs&) -> Value {
            auto* l = new ListObj();
            for (auto& e : grammars.as<DictObj>()->entries)
                l->items.push_back(e.first);
            return Value(l);
        });
        // 统一诊断出口：与内置语法 / peg.parse 同一套格式
        //   SyntaxError: file:line:col: 期望 <expected>（行 l 列 c，偏移 a..b）
        // offset 为 0-based 码点偏移（与 peg 节点的 start/end 一致）。
        auto lineColAt = [](const std::string& src, int64_t charOff, int& line, int& col) {
            if (charOff < 0) charOff = 0;
            SourceLedger led;
            led.build(src);
            SourcePos p = led.atChar(charOff);
            line = p.line;
            col = p.col;
        };
        auto diagText = [lineColAt](const std::string& src, int64_t charOff,
                                    const std::string& expected, const std::string& fn,
                                    int64_t span) {
            int line = 1, col = 1;
            lineColAt(src, charOff, line, col);
            if (charOff < 0) charOff = 0;
            if (span < 1) span = 1;
            std::string exp = expected.empty() ? "有效输入" : expected;
            return strfmt("SyntaxError: ", fn, ":", line, ":", col, ": 期望 ", exp,
                          "（行 ", line, " 列 ", col, "，偏移 ", charOff, "..",
                          charOff + span, "）");
        };
        vm.registerBuiltinInModule(m, "line_col", [lineColAt, isStrV](VM&, CallArgs& a) -> Value {
            if (a.pos.empty() || !isStrV(a.pos[0]))
                throw RuntimeError("TypeError: ast.line_col(source, offset=0) 需要源码字符串");
            std::string src = strValue(a.pos[0]);
            int64_t off = 0;
            if (a.pos.size() >= 2 && a.pos[1].isInt()) off = a.pos[1].u.i;
            Value kv = a.get("offset", -1, Value());
            if (kv.isInt()) off = kv.u.i;
            int line = 1, col = 1;
            lineColAt(src, off, line, col);
            auto* d = new DictObj();
            d->setStr("line", Value((int64_t)line));
            d->setStr("col", Value((int64_t)col));
            d->setStr("offset", Value(off));
            return Value(d);
        });
        vm.registerBuiltinInModule(m, "diagnostic", [diagText, isStrV](VM&, CallArgs& a) -> Value {
            if (a.pos.empty() || !isStrV(a.pos[0]))
                throw RuntimeError("TypeError: ast.diagnostic(source, offset, expected, filename, span) 需要源码字符串");
            std::string src = strValue(a.pos[0]);
            int64_t off = 0, span = 1;
            if (a.pos.size() >= 2 && a.pos[1].isInt()) off = a.pos[1].u.i;
            std::string expected = a.pos.size() >= 3 ? strValue(a.pos[2]) : "";
            std::string fn = a.pos.size() >= 4 ? strValue(a.pos[3]) : "<string>";
            if (a.pos.size() >= 5 && a.pos[4].isInt()) span = a.pos[4].u.i;
            Value ev = a.get("expected", -1, Value());
            if (ev.isObj() && ev.u.obj->type == ObjType::Str) expected = strValue(ev);
            Value fv = a.get("filename", -1, Value());
            if (fv.isObj() && fv.u.obj->type == ObjType::Str) fn = strValue(fv);
            Value sv = a.get("span", -1, Value());
            if (sv.isInt()) span = sv.u.i;
            Value ov = a.get("offset", -1, Value());
            if (ov.isInt()) off = ov.u.i;
            return Value(new StrObj(diagText(src, off, expected, fn, span)));
        });
        vm.registerBuiltinInModule(m, "fail", [diagText, isStrV](VM& v, CallArgs& a) -> Value {
            if (a.pos.empty() || !isStrV(a.pos[0]))
                throw RuntimeError("TypeError: ast.fail(source, offset, expected, filename, span) 需要源码字符串");
            std::string src = strValue(a.pos[0]);
            int64_t off = 0, span = 1;
            if (a.pos.size() >= 2 && a.pos[1].isInt()) off = a.pos[1].u.i;
            std::string expected = a.pos.size() >= 3 ? strValue(a.pos[2]) : "";
            std::string fn = a.pos.size() >= 4 ? strValue(a.pos[3]) : "<string>";
            if (a.pos.size() >= 5 && a.pos[4].isInt()) span = a.pos[4].u.i;
            Value ev = a.get("expected", -1, Value());
            if (ev.isObj() && ev.u.obj->type == ObjType::Str) expected = strValue(ev);
            Value fv = a.get("filename", -1, Value());
            if (fv.isObj() && fv.u.obj->type == ObjType::Str) fn = strValue(fv);
            Value sv = a.get("span", -1, Value());
            if (sv.isInt()) span = sv.u.i;
            Value ov = a.get("offset", -1, Value());
            if (ov.isInt()) off = ov.u.i;
            v.runtimeError(diagText(src, off, expected, fn, span));
            return Value();
        });
        vm.registerBuiltinInModule(m, "dump", [](VM&, CallArgs& a) -> Value {
            Value node = a.pos[0];
            if (!node.isObj() || node.u.obj->type != ObjType::AstNode)
                throw RuntimeError("ast.dump() 需要 AST 节点");
            auto* n = node.as<AstNodeObj>();
            auto* astNode = static_cast<ast::AST*>(n->node);
            return Value(new StrObj(astNode->dump()));
        });
        vm.registerBuiltinInModule(m, "walk", [](VM&, CallArgs& a) -> Value {
            Value node = a.pos[0];
            if (!node.isObj() || node.u.obj->type != ObjType::AstNode)
                throw RuntimeError("ast.walk() 需要 AST 节点");
            auto* n = node.as<AstNodeObj>();
            auto* astNode = static_cast<ast::AST*>(n->node);
            auto* r = new ListObj();
            // 深度优先（含自身）
            std::function<void(ast::AST*)> rec = [&](ast::AST* x) {
                if (!x) return;
                auto* o = new AstNodeObj();
                o->node = x;
                o->typeName = x->clsName();
                o->arena = n->arena;   // 共享 arena 保活
                r->items.push_back(Value(o));
                for (auto* c : x->children()) rec(c);
            };
            rec(astNode);
            return Value(r);
        });
        vm.registerBuiltinInModule(m, "literal_eval", [](VM&, CallArgs& a) -> Value {
            // 简化：仅支持字面量表达式
            std::string src = strValue(a.pos[0]);
            try {
                Lexer lx(src, "<literal>");
                Parser p(lx.tokenize(), "<literal>");
                auto* mod = p.parseModule();
                ast::AST* e = nullptr;
                if (mod->body.size() == 1) {
                    if (auto* es = dynamic_cast<ast::ExprStmt*>(mod->body[0])) e = es->value;
                }
                if (!e) throw RuntimeError("literal_eval 只支持表达式");
                // 仅常量
                if (auto* c = dynamic_cast<ast::Constant*>(e)) {
                    if (auto* s = std::get_if<std::string>(&c->value))
                        return Value(new StrObj(*s));
                    if (auto* i = std::get_if<int64_t>(&c->value)) return Value(*i);
                    if (auto* d = std::get_if<double>(&c->value)) return Value(*d);
                    if (auto* b = std::get_if<bool>(&c->value)) return Value(*b);
                    return Value();
                }
                throw RuntimeError("literal_eval 只支持字面量");
            } catch (XError& e2) {
                throw RuntimeError(strfmt("SyntaxError: ", e2.what()));
            }
        });
        // NodeVisitor 类（.x 可继承）
        {
            auto* visitorCls = new ClassObj();
            visitorCls->name = "NodeVisitor";
            visitorCls->isBuiltin = true;
            // 调用 loadAttr 得到的方法（可能是 BoundMethod 或裸 FuncObj）。
            // BoundMethod 现在统一注入 self（字节码与原生方法同一约定），
            // 所以直接带上用户参数调用即可；裸 FuncObj（实例属性上的原生闭包）
            // 仍按显式 self 传参。
            auto callVisitorMethod = [](VM& v, const Value& self, const Value& node,
                                        const Value& fn) -> Value {
                CallArgs ca;
                if (fn.isObj() && fn.u.obj->type == ObjType::BoundMethod) {
                    ca.pos.push_back(node);
                    return v.callValue(fn, ca);
                }
                ca.pos.push_back(self);
                ca.pos.push_back(node);
                return v.callValue(fn, ca);
            };
            auto* visitFn = new FuncObj();
            visitFn->name = "visit";
            visitFn->native = [callVisitorMethod](VM& v, CallArgs& a) -> Value {
                Value self = a.pos[0];
                Value node = a.pos.size() >= 2 ? a.pos[1] : Value();
                if (!node.isObj() || node.u.obj->type != ObjType::AstNode)
                    throw RuntimeError("visit() 需要 AST 节点");
                std::string clsName = node.as<AstNodeObj>()->typeName;
                std::string mname = "visit_" + clsName;
                Value method;
                if (loadAttr(v, self, mname, method))
                    return callVisitorMethod(v, self, node, method);
                Value generic;
                if (loadAttr(v, self, "generic_visit", generic))
                    return callVisitorMethod(v, self, node, generic);
                return Value();
            };
            // generic_visit：遍历子节点
            auto* genericFn = new FuncObj();
            genericFn->name = "generic_visit";
            genericFn->native = [callVisitorMethod](VM& v, CallArgs& a) -> Value {
                Value self = a.pos[0];
                Value node = a.pos.size() >= 2 ? a.pos[1] : Value();
                if (node.isObj() && node.u.obj->type == ObjType::AstNode) {
                    auto* n = node.as<AstNodeObj>();
                    auto* astNode = static_cast<ast::AST*>(n->node);
                    for (auto* c : astNode->children()) {
                        auto* o = new AstNodeObj();
                        o->node = c;
                        o->typeName = c->clsName();
                        o->arena = n->arena;
                        Value m;
                        if (loadAttr(v, self, "visit", m))
                            callVisitorMethod(v, self, Value(o), m);
                    }
                }
                return Value();
            };
            visitorCls->methods[LAX_UID("visit")] = Value(visitFn);
            visitorCls->methods[LAX_UID("generic_visit")] = Value(genericFn);
            setMod(m, "NodeVisitor", Value(visitorCls));
        }
        // AST 基类（标记用）
        {
            auto* astBase = new ClassObj();
            astBase->name = "AST";
            astBase->isBuiltin = true;
            setMod(m, "AST", Value(astBase));
        }
        // 全部节点类型名
        auto* types = new ListObj();
        for (auto& t : ast::allNodeTypes()) types->items.push_back(Value(new StrObj(t)));
        setMod(m, "nodes", Value(types));
        return m;
    }

    // ---- tokenize 模块 ----
    if (name == "tokenize") {
        auto* m = new ModuleObj("tokenize");
        vm.registerBuiltinInModule(m, "tokenize", [](VM&, CallArgs& a) -> Value {
            std::string src = strValue(a.pos[0]);
            try {
                Lexer lx(src, "<tokenize>");
                auto toks = lx.tokenize();
                auto* r = new ListObj();
                for (auto& t : toks) {
                    auto* o = new TokenObj();
                    o->type = t.typeName();
                    o->text = t.text;
                    o->line = t.line;
                    o->col = t.col;
                    if (t.type == TokType::STRING) o->string = t.strVal;
                    if (t.type == TokType::NUMBER) {
                        o->isFloat = t.isFloat;
                        o->intVal = t.intVal;
                        o->floatVal = t.floatVal;
                    }
                    r->items.push_back(Value(o));
                }
                return Value(r);
            } catch (XError& e) {
                throw RuntimeError(strfmt("tokenize 错误: ", e.what()));
            }
        });
        return m;
    }

    return nullptr;
}

} // namespace lax
