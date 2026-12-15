// abi2.h - x-lang 扩展 ABI 2 高层助手：一键导出普通 C++ 函数
//
// 目标：写普通 C++ 函数，无需手写 LaxValue* 包装。编译器从 &fn 自动推导签名。
//
//   #include "abi2.h"
//   int add(int a, int b) { return a + b; }
//   std::string greet(std::string name) { return "hi " + name; }
//   extern "C" void lax_extension_register(LaxVM* vm) {
//       XEN_EXPORT_FN("mathx", add)
//       XEN_EXPORT_FN("mathx", greet)
//   }
//
// 纯 C++ 模块（x.mod.json: native:true, cpp:true）由 `xen pack` 自动扫描
// .c++/*.cpp 的顶层函数并生成上面的注册桩，用户连 lax_extension_register 都不写。
//
// 自动映射类型：
//   参数：整数 / 浮点 / bool / std::string / const char* / LaxValue*（原样，任意值/JSON）
//   返回：上述标量、std::string、const char*、LaxValue*、void
//   容器/JSON：用 LaxValue* 收发，配合 lax_list_get / lax_dict_get / lax_value_from_json。
#pragma once
#include "abi.h"

#ifdef __cplusplus
#include <string>
#include <type_traits>
#include <utility>

namespace XenABI {

// ---- 参数转换：LaxValue* → C++ 值（模板特化，规避整数类型别名冲突）----
template <class T> struct From;
template <> struct From<bool>    { static bool    get(LaxValue* v) { return lax_value_truthy(v) != 0; } };
template <> struct From<float>  { static float   get(LaxValue* v) { return (float)lax_value_as_float(v); } };
template <> struct From<double> { static double  get(LaxValue* v) { return lax_value_as_float(v); } };
template <> struct From<std::string> {
    static std::string get(LaxValue* v) {
        int len = 0; const char* p = lax_value_string_data(v, &len);
        return std::string(p ? p : "", len < 0 ? 0 : (size_t)len);
    }
};
template <> struct From<const char*> {
    static const char* get(LaxValue* v) {
        static thread_local std::string buf;
        int len = 0; const char* p = lax_value_string_data(v, &len);
        buf = std::string(p ? p : "", len < 0 ? 0 : (size_t)len);
        return buf.c_str();
    }
};
template <> struct From<LaxValue*> { static LaxValue* get(LaxValue* v) { return v; } };
// 所有整型（含 int/long/int64_t/short 等别名）统一走整数转换
template <class T>
struct FromInt { static T get(LaxValue* v) { return (T)lax_value_as_int(v); } };
template <> struct From<int>          : FromInt<int> {};
template <> struct From<unsigned>     : FromInt<unsigned> {};
template <> struct From<long>          : FromInt<long> {};
template <> struct From<unsigned long> : FromInt<unsigned long> {};
template <> struct From<short>         : FromInt<short> {};
template <> struct From<unsigned short>: FromInt<unsigned short> {};

// ---- 返回转换：C++ 值 → 新建 LaxValue*（所有权交给 VM）----
template <class T> struct To { static LaxValue* put(T v) { return lax_value_int((int64_t)v); } };
template <> struct To<bool> { static LaxValue* put(bool v) { return lax_value_bool(v ? 1 : 0); } };
template <> struct To<double> { static LaxValue* put(double v) { return lax_value_float(v); } };
template <> struct To<float> { static LaxValue* put(float v) { return lax_value_float((double)v); } };
template <> struct To<std::string> {
    static LaxValue* put(const std::string& s) { return lax_value_string_len(s.c_str(), (int)s.size()); }
};
template <> struct To<const char*> { static LaxValue* put(const char* s) { return lax_value_string(s ? s : ""); } };
template <> struct To<LaxValue*> { static LaxValue* put(LaxValue* v) { return v; } };
// 移除引用/const 后取底层类型
template <class T> using Bare = typename std::remove_cv<typename std::remove_reference<T>::type>::type;

// ---- 通用包装：从函数指针类型推导参数/返回 ----
template <class T> T argAt(LaxValue** args, int argc, size_t i) {
    if (i >= (size_t)argc) return From<Bare<T>>::get(nullptr);
    return From<Bare<T>>::get(args[i]);
}

// 调用辅助：R fn(Args...) —— 参数全部来自 x 调用
template <class R, class... Args, size_t... I>
LaxValue* invokePlain(R (*fn)(Args...), LaxVM*, LaxValue** args, int argc, std::index_sequence<I...>) {
    if constexpr (std::is_void_v<R>) {
        fn(argAt<Args>(args, argc, I)...);
        return nullptr;
    } else {
        return To<Bare<R>>::put(fn(argAt<Args>(args, argc, I)...));
    }
}
// 调用辅助：R fn(LaxVM*, Args...) —— 首参注入 VM，其余来自 x 调用
template <class R, class... Args, size_t... I>
LaxValue* invokeVm(R (*fn)(LaxVM*, Args...), LaxVM* vm, LaxValue** args, int argc, std::index_sequence<I...>) {
    if constexpr (std::is_void_v<R>) {
        fn(vm, argAt<Args>(args, argc, I)...);
        return nullptr;
    } else {
        return To<Bare<R>>::put(fn(vm, argAt<Args>(args, argc, I)...));
    }
}

// 包装器工厂：按函数首参是否为 LaxVM* 分派（部分特化，vm 版更特化）
template <class F> struct WrapperMaker;
template <class R, class... Args>
struct WrapperMaker<R (*)(Args...)> {
    static LaxNativeFn make(R (*fn)(Args...)) {
        (void)fn;
        return [](LaxVM* vm, LaxValue** args, int argc, void* ud) -> LaxValue* {
            return invokePlain((R (*)(Args...))ud, vm, args, argc, std::index_sequence_for<Args...>{});
        };
    }
};
template <class R, class... Args>
struct WrapperMaker<R (*)(LaxVM*, Args...)> {
    static LaxNativeFn make(R (*fn)(LaxVM*, Args...)) {
        (void)fn;
        return [](LaxVM* vm, LaxValue** args, int argc, void* ud) -> LaxValue* {
            return invokeVm((R (*)(LaxVM*, Args...))ud, vm, args, argc, std::index_sequence_for<Args...>{});
        };
    }
};

// 注册一个普通函数到模块（module 为空串 → 全局函数）
template <class R, class... Args>
void exportFn(LaxVM* vm, const char* module, const char* name, R (*fn)(Args...)) {
    lax_register_function(vm, module, name, WrapperMaker<R (*)(Args...)>::make(fn), (void*)fn);
}

} // namespace XenABI

// 显式导出一个普通函数（在函数所在 TU 的 lax_extension_register 内调用）
#define XEN_EXPORT_FN(module, name) \
    XenABI::exportFn(vm, (module), #name, &name);

#endif // __cplusplus
