# 扩展 ABI

x-lang 允许用 C/C++ 编写动态扩展库（`.so`），向运行时注册函数或模块。本文档描述对外 ABI 与使用流程，不含内部实现。

> **ABI 实现方式**：扩展通过**函数指针表**与 VM 通信。`abi.h` 把 `lax_value_int` 等自由函数名重定向为函数指针调用，VM 加载 `.so` 时注入这张表。因此扩展 `.so` **不依赖宿主程序的任何符号**，静态链接的 `xen` 也能加载。源码写法不变，用新版头文件重新编译即可。

- **ABI 1**：标量构造与读取（表前 14 项，布局永久固定）。
- **ABI 2**（`#define LAX_ABI_VERSION 2`）：追加容器 / 字节 / 可调用类型、类型谓词、调用回调 / 迭代 / 异常扩展点、引用管理与 JSON。所有新字段追加在 `LaxApi` 末尾，v1 扩展只访问前缀，二进制兼容。头文件 `src/abi.h`（ABI 2）、`src/abi2.h`（自动导出助手）。
- **ABI 3**（`#define LAX_ABI_VERSION 3`）：追加**全局指令管理**（注册表列举 / 查询 / 移除，见 §9）。同样追加在表末尾，v1/v2 扩展只访问前缀，二进制兼容。

## 1. 头文件与两种写法

```cpp
#include "abi.h"    // ABI 3 函数指针表 + 全部 lax_* 宏
#include "abi2.h"   // 可选：XenABI 自动导出模板 + XEN_EXPORT_FN 宏
```

- **传统写法**：手写 `LaxValue* fn(LaxVM*, LaxValue** args, int argc, void*)`，用 `lax_register_function` 注册（§4）。适合完全控制参数解析。
- **自动导出**（ABI 2）：写**普通 C++ 函数**（`int add(int,int)`、`std::string f(std::string)` …），用 `XEN_EXPORT_FN` 一行导出，无需写任何 `LaxValue*` 包装（§5）。纯 C++ 项目由 `xen pack` 自动扫描导出（§6）。

## 2. ABI 类型

```c
#define LAX_ABI_VERSION 3
enum {
    LAX_T_NONE=0, LAX_T_BOOL=1, LAX_T_INT=2, LAX_T_FLOAT=3, LAX_T_OBJ=4,
    LAX_T_LIST=5, LAX_T_DICT=6, LAX_T_TUPLE=7, LAX_T_SET=8,
    LAX_T_BYTES=9, LAX_T_FUNC=10
};
typedef LaxValue* (*LaxNativeFn)(LaxVM*, LaxValue** args, int argc, void* userdata);
```

`LaxValue` 是不透明指针，只能通过 ABI 函数创建与读取。`lax_value_type` 返回精确标签（`LAX_T_LIST` 等）。

## 3. 值构造与读取

### 标量（ABI 1）

| 构造 | 说明 |
|------|------|
| `LaxValue* lax_value_none(void)` | `None` |
| `LaxValue* lax_value_int(int64_t)` / `_float(double)` / `_bool(int)` | 标量 |
| `LaxValue* lax_value_string(const char*)` / `_string_len(const char*, int)` | 字符串 |

| 读取 | 说明 |
|------|------|
| `int lax_value_type(LaxValue*)` | `LAX_T_*` 标签 |
| `int64_t lax_value_as_int` / `double lax_value_as_float` / `int lax_value_truthy` | 标量读取（bool/float 会转换） |
| `const char* lax_value_string_data(LaxValue*, int* len)` | 字符串数据与长度 |
| `const char* lax_value_type_name(LaxValue*)` | 类型名（线程局部缓冲，尽快复制） |

### 容器（ABI 2）

| 构造 | 说明 |
|------|------|
| `lax_value_list()` / `lax_value_dict()` / `lax_value_set()` | 空容器 |
| `lax_value_tuple(LaxValue** items, int n)` | 元组（接管 items） |
| `lax_value_bytes(const uint8_t*, int len)` | 字节数组 |

| 读取 | 说明 |
|------|------|
| `lax_list_len(v)` / `lax_list_get(v, i)` / `lax_list_append(v, item)` | 列表（`get` 返回新引用，`append` 接管） |
| `lax_dict_len(v)` / `lax_dict_get(v, key)` / `lax_dict_set(v, key, val)` / `lax_dict_keys(v)` | 字典（字符串键） |
| `lax_tuple_len(v)` / `lax_tuple_get(v, i)` | 元组 |
| `lax_set_len(v)` / `lax_set_contains(v, item)` / `lax_set_add(v, item)` | 集合 |
| `lax_bytes_len(v)` / `lax_bytes_data(v, &len)` | 字节（`data` 借用，生命周期随 v） |

> `*_get` 返回**新引用**（`new Value`），用完须 `lax_value_release`；`*_append/set/add` **接管**传入的 `LaxValue*`。

### 类型谓词（ABI 2）

`lax_is_none / is_bool / is_int / is_float / is_string / is_callable(LaxValue*)` 返回 1/0。

### JSON（ABI 2）

| 函数 | 说明 |
|------|------|
| `LaxValue* lax_value_from_json(const char* s, int len)` | JSON 文本 → Value（对象→dict、数组→list、标量→对应类型）；`len=-1` 表示 `\0` 结尾；解析失败→None |
| `const char* lax_value_to_json(LaxValue* v, int* len)` | Value → JSON 文本（线程局部缓冲，尽快复制） |

支持嵌套 list/dict/tuple/set/bytes 与全部标量，语义与 x 的 `json` 模块一致。

## 4. 注册函数（传统写法）

```c
void lax_register_function(LaxVM* vm, const char* module, const char* name,
                           LaxNativeFn fn, void* userdata);
```

- `module`：`NULL`/空串 → 全局函数；否则注册到该名字的模块（不存在则创建）。
- `fn`：签名 `LaxValue* fn(LaxVM*, LaxValue** args, int argc, void*)`。
- **返回值**：返回新建的 `LaxValue*`（所有权转移给 VM）；`NULL` → `None`。参数数组中的值由 VM 拥有，返回后释放，扩展不得长期持有（需持有用 `lax_value_incref`/`release`）。

扩展必须导出入口：

```c
extern "C" void lax_extension_register(LaxVM* vm);
```

## 5. 一键导出普通 C++ 函数（ABI 2 推荐）

`abi2.h` 的 `XEN_EXPORT_FN(module, name)` 从 `&name` 自动推导函数签名，生成 `LaxValue*` 包装并注册——**无需手写包装**。

```cpp
#include "abi2.h"
#include <string>

int add(int a, int b) { return a + b; }
double half(double x) { return x / 2.0; }
std::string greet(std::string who) { return "hello, " + who; }
bool isPositive(double x) { return x > 0; }

// 用 LaxValue* 收发容器/JSON：
int sumList(LaxValue* lst) {
    int n = lax_list_len(lst), s = 0;
    for (int i = 0; i < n; i++) {
        LaxValue* e = lax_list_get(lst, i);
        s += lax_value_as_int(e);
        lax_value_release(e);
    }
    return s;
}
LaxValue* parseObj() { return lax_value_from_json("{\"a\":1}", -1); }

extern "C" void lax_extension_register(LaxVM* vm) {
    XEN_EXPORT_FN("mathx", add)
    XEN_EXPORT_FN("mathx", half)
    XEN_EXPORT_FN("mathx", greet)
    XEN_EXPORT_FN("mathx", isPositive)
    XEN_EXPORT_FN("mathx", sumList)
    XEN_EXPORT_FN("mathx", parseObj)
}
```

x 侧直接调用：

```python
from mathx import add, greet, sumList, parseObj
print(add(2, 3), greet("x"), sumList([1,2,3]), parseObj()["a"])
```

**自动映射的类型**：

| C++ | 参数来源 | 返回构造 |
|-----|----------|----------|
| 所有整型（`int`/`long`/`int64_t`/…） | `lax_value_as_int` | `lax_value_int` |
| `float` / `double` | `lax_value_as_float` | `lax_value_float` |
| `bool` | `lax_value_truthy` | `lax_value_bool` |
| `std::string` / `const char*` | `lax_value_string_data` | `lax_value_string_len` |
| `LaxValue*` | 原样（容器/JSON/任意值） | 原样（转移所有权） |
| `void` 返回 | — | `None` |

首参为 `LaxVM*` 时自动注入 VM（其余参数仍来自调用），用于 `lax_call`/`lax_raise` 等扩展点：

```cpp
LaxValue* apply(LaxVM* vm, LaxValue* fn, LaxValue* x) {
    const char* err = nullptr;
    LaxValue* args[1] = { x };
    LaxValue* r = lax_call(vm, fn, args, 1, &err);
    if (!r && err) lax_raise(vm, "CallError", err);
    return r;
}
```

## 6. 扩展点：调用 / 迭代 / 异常 / 引用（ABI 2）

| 函数 | 说明 |
|------|------|
| `LaxValue* lax_call(vm, fn, args, argc, const char** err)` | 调用 x 函数/可调用对象；失败返回 NULL 并置 `err` |
| `LaxValue* lax_value_iter(vm, iterable)` | 创建迭代器（新引用，须 release） |
| `LaxValue* lax_iter_next(vm, iter, const char** err)` | 推进一步，返回新引用；迭代结束返回 NULL；就地推进游标 |
| `void lax_raise(vm, type, message)` | 抛 x 异常（改用自定义类型名，可被 `except` 捕获） |
| `void lax_value_incref(v)` / `lax_value_release(v)` | 引用管理（长期持有 / 释放） |

## 7. 纯 C++ 扩展项目

```bash
xen init mylib --cpp
cd mylib && xen pack build .            # 自动扫描 .c++/*.cpp 顶层函数，生成注册桩并编译
```

- 清单 `x.mod.json`：`native:true`、`cpp:true`（无 `.x` 入口/导出面）。
- `xen pack` 自动扫描所有 `.c++/*.cpp` 的顶层函数（跳过 `static`/关键字/`lax_*`/`main`），生成 `lax_extension_register`，把普通函数全部导出到模块 `<包名>`。用户不写注册入口。
- 需要手动控制导出面时，用普通 `native:true` 模块（不加 `cpp:true`），在 `.cpp` 里手写 `lax_extension_register` + `XEN_EXPORT_FN` 逐个导出（见 §5）。
- 安装后 `import mylib` 直接可用，无需 `--ext`。

## 8. 自定义 Makefile 编译

默认由匹配目标平台的 C++ 编译器（x86-64 `g++`、i686 `i686-linux-gnu-g++`、aarch64/armv7 交叉 `*-g++`、bionic NDK clang++）一次编译全部 `.cpp`。要用自定义构建（额外链接库、编译选项等）：

**方式一**：清单加字段，或 `xen pack ... -m <path>`（命令行优先）：

```json
{ "makefile": ".c++/mylib/Makefile" }
```

**Makefile 约定**（变量由 xen 通过命令行传入）：

```makefile
# CXX        目标平台编译器
# CXXFLAGS   -shared -fPIC -O2 -std=c++17 [+ 架构参数]
# OUT        输出 .so 路径
# ABI_DIR    临时头文件目录（含 abi.h / abi2.h）
# SRC        xen 生成的合并源（#include 全部 .cpp + 自动导出桩）
$(OUT):
	$(CXX) $(CXXFLAGS) -I$(ABI_DIR) $(SRC) -o $(OUT)
	# 可再加 -lz 等自定义链接库
```

`bionic` 目标需 `ANDROID_NDK` 指向 NDK 根目录。

**适用范围**：`cpp:true` 纯 C++ 项目和 `native:true` 原生包都支持自定义 Makefile。
原生包在此前只能用 `pkgCompileCxx` 单文件编译一个 `.c++/<name>.cpp`；加上
`makefile` 字段（或 `-m`）后改走同一条 `pkgCompileCppExt` 路径，可编译多文件、
链接第三方库——适合把一整个 C++ 引擎编进桥接 `.so`。原生包自带
`lax_extension_register`，此时 xen 不生成自动导出桩（`autoExport=false`）。

桥接复杂引擎时可**忽略 `SRC`**，直接编译自己的源文件（注意别加
`-fvisibility=hidden`，否则 `abi.h` 里 inline 的 `lax_set_api` 会被藏掉）：
```makefile
ROOT := ..
ENGINE := $(wildcard $(ROOT)/src/*.cpp)
$(OUT):
	$(CXX) $(CXXFLAGS) -I$(ABI_DIR) $(ENGINE) $(ROOT)/third_party/utf8proc.c \
	    .c++/mylib.cpp -ldl -pthread -o $@
```
配合 `xen pack build . --targets x86_64,aarch64,armv7,aarch64-bionic,armv7-bionic`
即可一站式交叉编译打包全平台 `.so`（`@rxlang/vapor` 即此模式的实例）。

## 9. 注册为 xen 子命令

```c
void lax_register_command(LaxVM* vm, const char* name, const char* help,
                          LaxCommandFn fn, void* userdata);
extern "C" int lax_cmd_main(LaxVM* vm, int argc, const char** argv);
```

注册信息由 xen 持久化到 `$X_HOME/cmds.json` + `.so` 副本，`xen <name>` 即可派发（退出码即 `lax_cmd_main` 返回值）。注意派发时扩展的 `lax_extension_register` 会再次执行，不要原地截断重写自身 `.so`（xen 内部已做同文件跳过 + 原子替换）。

### 9.1 管理全局指令（ABI 3）

注册表（`$X_HOME/cmds.json`）里既有 C++ 扩展指令，也有 x-lang 脚本用 `xen_cmd` 语句注册的指令 —— 同一张表。扩展可以自己查看与清理它：

```c
int lax_command_count(void);                    // 已注册指令数
const char* lax_command_name_at(int i);         // 第 i 条的指令名
const char* lax_command_help_at(int i);         // 第 i 条的说明
const char* lax_command_kind_at(int i);         // "so"（扩展）/ "script"（x-lang 脚本）
const char* lax_command_path_at(int i);         // .so 路径 / 脚本路径
int lax_command_exists(const char* name);       // 是否已注册
int lax_command_remove(const char* name);       // 移除一条（1 成功 / 0 不存在）
```

遍历协议：先调 `lax_command_count()`（顺带刷新快照），再用 `*_at(i)` 按下标取。返回的字符串指针活到下一次 `lax_command_count()` 为止，**要立刻复制**（别存着等以后用）。

```cpp
extern "C" void lax_extension_register(LaxVM* vm) {
    int n = lax_command_count();
    for (int i = 0; i < n; i++)
        printf("%s (%s)\n", lax_command_name_at(i), lax_command_kind_at(i));
    lax_command_remove("stale-cmd");     // 清掉一条过期指令
}
```

x 侧有对等接口：内置 `cmd` 模块的 `cmd.list()` / `cmd.info(name)` / `cmd.exists(name)` / `cmd.remove(name)`；CLI 侧是 `xen cmd list|remove`。三方操作的是同一张表。

## 10. 注意事项

- ABI 只通过函数指针表通信；扩展不引用宿主符号，静态版 xen 也能加载。
- 编译扩展须用与目标 xen **同架构**的编译器。
- `*_get`/`value_from_json`/`value_iter` 等返回新引用，用完 `lax_value_release`；`*_append/set/add`、`value_tuple` 接管传入值。
- 返回的字符串/JSON 用 `lax_value_string_len`/`lax_value_from_json` 复制到 VM 管理的对象，扩展可释放自己的缓冲区。
- goroutine 中调用扩展函数时注意扩展自身线程安全。
- 旧式 `native:true` 手写扩展（ABI 1）继续可用；ABI 2 字段追加在末尾，两者二进制兼容。

## 11. 运行时动态加载（ffi 模块）

除 `import` 原生包外，脚本可在运行时用内建 `ffi` 模块直接 `dlopen` 任意 ABI2 `.so`，无需先 `xen add`、无需 `x.mod.json`。适合插件系统、以及由其它包（如 `@rxlang/tcc`）即时编译出的 `.so`。

```x
import ffi
lib = ffi.load("./plugins/libfoo.so")   # 相对路径按当前工作目录解析
lib.add(3, 4)                            # -> 7
lib.ffi_add(3, 4)                        # 带 module 前缀的名字也可用
lib.__path__                             # 实际加载的绝对路径
ffi.loaded()                             # 已 dlopen 的扩展句柄数量列表
```

- `ffi.load(path)` 返回的模块对象包含本次 `.so` 通过 `lax_register_function` / `XEN_EXPORT_FN` 注册的全部函数，同时提供**带前缀名**（`module.name`）和**纯名**（`name`）两种访问方式。
- 加载失败（文件不存在、缺 `lax_extension_register`、架构不符）抛 `RuntimeError`，可用 `try/except RuntimeError` 捕获。
- **不提供 `unload`**：注册的函数对象可能仍被 VM 引用，`dlclose` 会导致代码段悬空——这与 `import` 原生包、全局指令的既有策略一致（句柄进程生命周期内常驻）。
- `.so` 必须用与目标 `xen` **同架构**编译，并遵循 ABI2（见 §1–§6）。

测试见 `tests/ffi_module_test.x` 与 `tests/run_ffi.sh`。

内部实现见 [打包与扩展实现](../Achieve/PACKAGING.md)。
