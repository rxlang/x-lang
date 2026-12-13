# 扩展 ABI

x-lang 允许用 C/C++ 编写动态扩展库（`.so`），向运行时注册全局函数或模块函数。本文档描述对外 ABI 与使用流程，不含内部实现。

> **ABI 实现方式**：扩展通过**函数指针表**与 VM 通信。`abi.h` 把 `lax_value_int` 等自由函数名重定向为函数指针调用，VM 加载 `.so` 时注入这张表。因此扩展 `.so` **不依赖宿主程序的任何符号**，静态链接的 `xen` 也能加载扩展。扩展源码写法不变，用新版 `abi.h` 重新编译即可。

## 1. 头文件

扩展源码 `#include "abi.h"`。该头文件随项目提供在 `src/abi.h`，`xen build --ext` 会自动生成一份等价的内嵌头文件供编译使用。

## 2. ABI 类型

```c
typedef struct LaxVM    LaxVM;
typedef struct LaxValue LaxValue;

typedef LaxValue* (*LaxNativeFn)(LaxVM* vm, LaxValue** args, int argc, void* userdata);

enum { LAX_T_NONE = 0, LAX_T_BOOL = 1, LAX_T_INT = 2, LAX_T_FLOAT = 3, LAX_T_OBJ = 4 };
```

`LaxValue` 是不透明指针，只能通过 ABI 函数创建与读取。

## 3. 值构造与读取

| 函数 | 说明 |
|------|------|
| `LaxValue* lax_value_none(void)` | 构造 `None` |
| `LaxValue* lax_value_int(int64_t v)` | 构造整数 |
| `LaxValue* lax_value_float(double v)` | 构造浮点数 |
| `LaxValue* lax_value_bool(int v)` | 构造布尔（非 0 为真） |
| `LaxValue* lax_value_string(const char* s)` | 构造字符串（以 `\0` 结尾） |
| `LaxValue* lax_value_string_len(const char* s, int len)` | 构造指定长度字符串 |

| 函数 | 说明 |
|------|------|
| `int lax_value_type(LaxValue* v)` | 返回 `LAX_T_*` 标签 |
| `int64_t lax_value_as_int(LaxValue* v)` | 按整数读取（bool/float 会转换） |
| `double lax_value_as_float(LaxValue* v)` | 按浮点读取 |
| `int lax_value_truthy(LaxValue* v)` | 真值判断 |
| `const char* lax_value_string_data(LaxValue* v, int* len)` | 读取字符串数据与长度；非字符串返回空串 |
| `const char* lax_value_type_name(LaxValue* v)` | 类型名（线程局部缓冲，尽快复制） |

## 4. 注册函数

```c
void lax_register_function(LaxVM* vm, const char* module, const char* name,
                           LaxNativeFn fn, void* userdata);
```

- `module`：`NULL` 或空串表示注册为全局函数；否则注册到该名字的模块（不存在则创建）。
- `name`：函数名。
- `fn`：实现函数，签名 `LaxValue* fn(LaxVM*, LaxValue** args, int argc, void* userdata)`。
- `userdata`：透传给 `fn` 的指针。

**返回值约定**：`fn` 返回一个新建的 `LaxValue*`（所有权转移给 VM）；返回 `NULL` 视为 `None`。参数数组中的 `LaxValue*` 由 VM 临时创建，`fn` 返回后释放，扩展不得长期持有。

## 5. 注册全局 CLI 指令

扩展可以把自己注册成 `xen` 的子命令（`xen <name> [args...]`）：

```c
typedef int (*LaxCommandFn)(LaxVM* vm, int argc, const char** argv, void* userdata);

void lax_register_command(LaxVM* vm, const char* name, const char* help,
                          LaxCommandFn fn, void* userdata);
```

- `name`：命令名（`xen <name>` 派发）。
- `help`：`xen cmd list` 显示的一行说明。
- `fn`：命令实现；返回进程退出码。
- 注册信息由 **xen 统一持久化**：`.so` 复制到 `$X_HOME/cmds/<name>.so`，`$X_HOME/cmds.json`
  记 `{so, help}`。之后任意目录执行 `xen <name>` 都能用。

派发时 xen 会 `dlopen` 该 `.so`，注入 API 表、调 `lax_extension_register`，然后查找固定入口：

```c
extern "C" int lax_cmd_main(LaxVM* vm, int argc, const char** argv);
```

`argv[0]` 是命令名，不做 shell 解析。返回值即退出码（`xen mycmd` 返回 42 则进程退出码 42）。

```cpp
#include "abi.h"
#include <cstdio>

extern "C" int lax_cmd_main(LaxVM* vm, int argc, const char** argv) {
    printf("argc=%d name=%s\n", argc, argc > 0 ? argv[0] : "");
    return 0;
}

extern "C" void lax_extension_register(LaxVM* vm) {
    lax_register_command(vm, "mycmd", "示例指令", nullptr, nullptr);
    // 也可以同时注册函数：lax_register_function(vm, "mathx", "sqr", sqr, nullptr);
}
```

> **注意**：派发 `xen <name>` 时扩展的 `lax_extension_register` 会**再次执行**，此时
> `soPath` 指向已被 `dlopen` 映射的那个文件。任何「原地截断重写该 `.so`」的操作都会
> 破坏内存映射并导致段错误——xen 内部实现已改为同文件跳过拷贝 + 临时文件 `rename`
> 原子替换，扩展侧不需要关心，但不要自己 `open(O_TRUNC)` 这个文件。

## 6. 扩展入口

每个扩展库必须导出：

```c
extern "C" void lax_extension_register(LaxVM* vm);
```

VM 加载 `.so` 后调用该函数完成注册。

## 7. 完整示例

```cpp
// mathx.cpp
#include "abi.h"
#include <string>

static LaxValue* sqr(LaxVM*, LaxValue** args, int argc, void*) {
    int64_t v = argc >= 1 ? lax_value_as_int(args[0]) : 0;
    return lax_value_int(v * v);
}

static LaxValue* greet(LaxVM*, LaxValue** args, int argc, void*) {
    int len = 0;
    const char* name = argc >= 1 ? lax_value_string_data(args[0], &len) : "world";
    std::string s = std::string("Hello, ") + name + "!";
    return lax_value_string_len(s.c_str(), (int)s.size());
}

extern "C" void lax_extension_register(LaxVM* vm) {
    lax_register_function(vm, "mathx", "sqr", sqr, nullptr);
    lax_register_function(vm, "mathx", "greet", greet, nullptr);
}
```

## 8. 编译与使用

**方式一：运行时加载**

```bash
g++ -shared -fPIC -O2 -std=c++17 -I<项目>/src -o mathx.so mathx.cpp
xen run --ext mathx.so app.x
```

> 编译扩展时要用与目标 `xen` **同架构**的编译器（如 aarch64 目标用 `aarch64-linux-gnu-g++`）。因为函数指针表 ABI 不依赖宿主符号，交叉编译的**静态版** `xen` 也能正常加载用对应工具链编译的扩展。

脚本中：

```python
from mathx import sqr, greet
print(sqr(5), greet("x-lang"))    # 25 Hello, x-lang!
```

`--ext` 可重复指定，加载多个扩展。

**方式二：打包时内嵌**

```bash
xen build app.x --ext mathx.cpp -o app
./app
```

`xen build` 会用与当前 xen 目标平台匹配的 C++ 编译器（例如 aarch64 目标用 `aarch64-linux-gnu-g++`）编译扩展，把 `.so` 字节写入 IR 的扩展表。运行独立程序时，内嵌扩展被写入临时文件、加载后立即删除，脚本无需 `--ext` 即可使用。

**方式三：注册为 xen 子命令**

```bash
g++ -shared -fPIC -O2 -std=c++17 -I<项目>/src -o mycmd.so mycmd.cpp
xen cmd register mycmd ./mycmd.so     # 复制到 $X_HOME/cmds/ 并写 cmds.json
xen mycmd foo bar                     # 派发，退出码即 lax_cmd_main 返回值
xen cmd list
xen cmd remove mycmd
```

扩展也可以在自身初始化时调用 `lax_register_command(...)` 自动完成上述注册——
`xen run --ext mycmd.so app.x` 跑完后，`xen mycmd` 就已经可用。

打包到 `.xe` 里分发时：把 `.cpp` 放到模块的 `.c++/` 目录，`xen pack build` 会自动编译
当前平台并打包 `<arch>/*.so`；`xen install` 只解出目标平台的产物。详见 [包机制](PACKAGES.md)。

## 9. 注意事项

- ABI 只覆盖标量构造与基础读取；复杂容器需在扩展内自行通过其他途径处理，现阶段建议以标量接口为主。
- 扩展函数名不要与内置函数重名，否则会覆盖全局注册。
- 返回的字符串数据由 `lax_value_string_len` 复制到 VM 管理的对象，扩展可释放自己的缓冲区。
- 在 goroutine 中调用扩展函数时，注意扩展自身的线程安全性。

内部加载机制见 [打包与扩展实现](../Achieve/PACKAGING.md)。
