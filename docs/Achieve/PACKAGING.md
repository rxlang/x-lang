# 打包与扩展实现

对应源码：`src/main.cpp`（xen CLI）、`src/pkg.{h,cpp}`（包机制）、`src/ext_api.cpp`、
`src/abi.h`、`src/ir.cpp`（IR 序列化）、`src/vm.cpp`（包模块加载）。

## 1. IR 序列化落盘

`xen build` 的第一步是编译并序列化：

```cpp
IRProgram prog = comp.compileFile(file);
// 处理 --ext：编译 .so 并写入 prog.extensions
auto irBytes = serializeIR(prog);
```

序列化格式见 [IR 实现](IR.md#4-二进制序列化)。

## 2. 扩展编译与内嵌

### 2.1 编译扩展源码

`pkgCompileCxx(srcPath, outSo, err, targetArch)`：

1. 用 `mkdtemp(pkgTmpDir() + "/xen_abi_XXXXXX")` 创建临时目录（优先 `TMPDIR`，Termux 无 `/tmp`）；
2. `embeddedAbiHeader()` 返回内嵌的 `abi.h` 文本，写入临时目录（这样扩展 `#include "abi.h"` 无需外部头文件）；
3. 按目标架构选择编译器（`XE_ARCH_ANY` 沿用 xen 自身平台）：

```cpp
// targetArch = XE_ARCH_ANY 表示沿用 xen 自身平台
switch (arch) {
    case XE_ARCH_X86_64:   cxx = "g++"; break;
    case XE_ARCH_X86:      cxx = "i686-linux-gnu-g++"; break;  // 独立交叉编译器，无需 multilib
    case XE_ARCH_AARCH64:  cxx = "aarch64-linux-gnu-g++"; break;
    case XE_ARCH_ARMV7:    cxx = "arm-linux-gnueabihf-g++"; break;
    case XE_ARCH_AARCH64_BIONIC:  // $ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android24-clang++ -march=armv8-a
    case XE_ARCH_ARMV7_BIONIC:    // $ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi24-clang++ -march=armv7-a -mfloat-abi=softfp -mfpu=vfpv3
}
```

其中 `*-bionic` 目标需设置 `ANDROID_NDK` 指向 NDK 根目录，使用 NDK 自带 clang++；其余目标用交叉 g++（x86 用独立 `i686-linux-gnu-g++`，不再依赖 multilib）。`xen pack build --targets` 指定多个平台时逐个交叉编译，未指定则沿用当前平台。

4. `popen` 执行 `<cxx> -shared -fPIC -O2 -std=c++17 [-march=...] -I<tmp> <src> -o <out>`，捕获输出；失败则报错退出；
5. 返回 `.so` 路径。

### 2.2 写入 IR

```cpp
prog.extensions.push_back({es, readBinaryFile(soPath)});
unlink(soPath.c_str());
```

扩展源码路径与 `.so` 字节存入 `IRProgram::extensions`，随 IR 一起序列化。

## 3. 自拼接打包

```cpp
std::string self = readSelf();   // /proc/self/exe

FILE* f = fopen(outPath, "wb");
fwrite(self.data(), 1, self.size(), f);           // 1) lax 自身
fwrite(irBytes.data(), 1, irBytes.size(), f);      // 2) IR
fwrite("LAXTRAIL", 1, 8, f);                       // 3) 魔数
uint64_t irSize = irBytes.size();
fwrite(&irSize, 8, 1, f);                          // 4) IR 长度
fclose(f);
chmod(outPath, 0755);
```

产物 = **完整 xen 可执行文件 + IR + 尾部标记**。因为 xen 本身包含编译器、VM、JIT、内置函数和标准库，所以打包产物自带运行所需的一切，无需安装 xen。

**项目模式**（`xen build .`）在此基础上额外把三样东西焊进 IR（IR v4 起的包机制段，当前 IR v6）：

| 段 | 内容 | 作用 |
|----|------|------|
| `embeddedPkgs` | `dependencies` 各包的 `export.e` 字节 | 目标机器没有 `~/.x` 也能 `import` |
| `registrySeed` | `x.json` 的 `registry` 段 | 首开 `registry.open("project")` 时播种 |
| `pkgName` / `pkgVersion` | 包标识 | 运行时自省与错误信息 |

因此 `xen build .` 的产物是**真正离线可用**的：换一台没有装过任何包、没有 `X_HOME` 的机器
也能直接跑。

## 4. 嵌入模式启动

`main()` 最先检查是否处于嵌入模式：

```cpp
vector<uint8_t> irBytes;
if (loadEmbeddedIR("/proc/self/exe", irBytes)) {
    IRProgram prog = deserializeIR(irBytes);
    vector<string> args = { selfPath, argv[1..] };
    return runProgram(prog, args);
}
```

`loadEmbeddedIR(selfPath, out)`：

1. 打开自身，定位文件末尾 16 字节；
2. 读取 8 字节，校验是否为 `LAXTRAIL`；
3. 读取 `u64 irSize`，校验 `size >= 16 + irSize`；
4. 从 `size - 16 - irSize` 处读取 `irSize` 字节到 `out`；
5. 成功返回 true。

若文件尾部没有标记（普通 `xen`），则走正常 CLI 解析（`run/ast/build/init/pack/install/add/search/info/publish/unpublish/update/cmd`）。

嵌入模式下 `VM` 仍会按包名解析 `import`：先查 `prog->embeddedPkgs`，再查磁盘安装目录，
所以同一个脚本「打包后离线跑」与「源码直接跑」语义一致。

## 5. 扩展加载

### 5.1 运行时 `--ext`

`VM::loadExtension(path)`：

```cpp
void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
if (auto setApi = (SetApiFn)dlsym(handle, "lax_set_api"))
    setApi(&g_extApi);                     // 注入 API 函数指针表
auto reg = (RegFn)dlsym(handle, "lax_extension_register");
reg((LaxVM*)this);
extHandles.push_back(handle);
```

- 用 `dlopen` 加载 `.so`；
- 查找并调用 `lax_set_api(LaxApi*)`，把宿主的 API 函数指针表注入扩展持有的 `lax_api`（老扩展无此符号则跳过，保持兼容）；
- 查找并调用 `lax_extension_register(LaxVM*)` 入口；
- 句柄保存在 `extHandles`（进程生命周期内不关闭）。

**为什么用函数指针表**：静态链接的可执行文件不导出动态符号（`--export-dynamic` 对静态链接无效），扩展 `.so` 若直接引用 `lax_value_int` 等宿主符号会在 `dlopen` 时报 `undefined symbol`。改为函数指针表后，`abi.h` 的宏把 `lax_value_int(...)` 展开为 `lax_api->value_int(...)`，扩展 `.so` 里只有自己持有的 `lax_api` 全局符号，**零宿主符号依赖**，因此静态版 `xen` 也能加载扩展。扩展源码写法完全不变。

### 5.2 内嵌扩展

`VM::loadEmbeddedExtensions(exts)`：

```cpp
for (auto& [name, bytes] : exts) {
    char tmpl[] = "/tmp/lax_ext_XXXXXX.so";
    int fd = mkstemps(tmpl, 3);
    write(fd, bytes.data(), bytes.size());
    close(fd);
    loadExtension(tmpl);   // dlopen
    unlink(tmpl);          // 映射已建立，删除临时文件
}
```

内嵌扩展被写入临时 `.so`、加载后立即删除；`dlopen` 的映射在进程内仍有效。

### 5.3 ABI 注册

`lax_register_function(vm, module, name, fn, userdata)`（见 `ext_api.cpp`）：

- `module` 为空 → 注册全局内置函数；否则复用/创建 `ModuleObj` 并注册模块函数；
- 用 lambda 把 `LaxNativeFn`（C 接口）包装为 `NativeFunction`（C++ `std::function`）：
  - 为每个参数 `new Value(x)` 构造临时 `LaxValue*` 数组；
  - 调用 C 函数；
  - 释放临时参数，移动返回值到 `Value`；
  - 返回 `NULL` 视为 `None`。

`LaxValue` 的构造与读取函数（`lax_value_int` 等）直接操作内部 `Value`，屏蔽布局细节。这些函数的指针集中存放在 `g_extApi`（`LaxApi` 表）中，加载扩展时注入。对外头文件文本由 `embeddedAbiHeader()` 提供，与 `src/abi.h` 等价（含函数指针表与重定向宏；宿主侧定义 `LAX_ABI_HOST` 关闭宏以保留真实函数定义）。

## 6. 包机制实现

### 6.1 清单读写

`src/pkg.cpp` 用 nlohmann/json 解析三张清单：

| 清单 | 结构体 | 关键字段 |
|------|--------|----------|
| `x.json` | `PkgManifest`（kind=app） | `entry` / `scripts` / `dependencies` / `registry` |
| `x.mod.json` | `PkgManifest`（kind=module） | `export` / `entry` / `cxx` / `deps` |
| `x.lock.json` | `PkgManifest`（lock） | `lockfileVersion` / `packages{version,integrity}` |

`pkgLoadManifest()` 优先读 `x.mod.json`（模块），否则读 `x.json`（应用），并把 `dependencies` 与 `deps` 都读入 `deps`（值还可以是数字，转成字符串）。无参数 `xen install` 即遍历该 `deps`，逐个调用 `xen add`。

`pkgUpdateLockEntry()` 在 `xen install` 后写入 `integrity = "sha256-<hex>"`——哈希对象是
**整个 `.xe` 文件**（`pkgSha256Hex`，基于自写 xhash 的 SHA256），不是单个 `export.e`。
写入前提是当前目录有清单（`pkgLoadManifest(".")` 成功），否则只装包不记录。
`xen install` 同时把 integrity 写入安装目录的 `.integrity`；`xen build .` 在项目模式下用
`verifyDepIntegrity()` 比对已安装依赖的 `.integrity` 与 `x.lock.json` 记录，不一致则报错
提示重装（无锁或无 `.integrity` 时跳过，兼容老项目）。

### 6.2 `.xe` 容器读写

```cpp
struct XeFile { std::string path; uint8_t arch, kind; std::vector<uint8_t> data; };
bool xeWrite(const XePkg& pkg, const std::string& out);   // pack
bool xeRead(const std::string& in, XePkg& pkg, std::string& err);  // install
```

写入顺序：`"XEPKG\0\0\0"` → `u32 version` → manifest JSON（长度前缀）→ 每个文件段
`path|arch|kind|data`。读取时先解析 manifest，再按 arch 过滤——`xen install` 只把
`arch == pkgCurrentArch()` 或 `arch == PKG_ARCH_ANY` 的段落到磁盘。

**为什么不用 zip**：需要携带「平台标记」这种结构化元信息，且要在不解压的前提下读 manifest；
自定义容器只有几十行代码，比引入 zip 依赖更划算。

### 6.3 运行时包解析

`VM::builtinModule()` 未命中内置模块时回落：

```cpp
// 1) IR 内嵌包（xen build 项目模式）
for (auto& [name, bytes] : prog->embeddedPkgs)
    if (name == mod) return loadPkgModule(vm, bytes, mod);
// 2) 磁盘安装目录：项目 .x/module/ → 全局 $X_HOME/module/
std::string p = pkgFindInstalledExport(mod);
if (!p.empty()) return loadPkgModule(vm, readFile(p), mod);
```

`loadPkgModule()` 做三件事：

1. `deserializeIR()` 得到包程序；
2. 把包程序塞进 `pkgProgs`（`shared_ptr` 保持存活，函数对象会引用它）；
3. 切 `ProgScope`（thread_local 当前程序）后执行模块体——导出面即模块顶层绑定。

普通源码的包/命名空间模型（目录包 `__init__.x`、命名空间包、相对导入、`from m import *` 按 `__all__`、循环导入占位）在编译器侧解析（见 [编译器实现](COMPILER.md) §5.4 与 [语言参考](../api/LANGUAGE.md) §8），运行时只负责模块加载与全局表。`pkgBuildId()` / `pkgFileStat()` 也对外暴露给 `buildgraph`，保证增量构建与 `_x_/` 缓存共用同一指纹口径。

**跨程序调用的坑**：JIT 编译期常量内联用的是「编译时程序」的常量池。跨 `IRProgram` 调用时
`execFrame` 在 `jit->resolve` 前后把 `jit->consts` 切到 `FuncObj::ownerProg` 的常量池，
否则会读到另一个程序的常量、结果完全错乱。

### 6.4 `_x_/` 缓存

`compileWithCache()`：

```cpp
// 命中条件：入口与所有依赖的 path+mtime+size 全一致
struct XcacheEntry { path, mtime, size };   // 写入 _x_/<entry>.e 头部
if (xcacheLoad(entryPath, blob)) { prog = deserializeIR(blob + headerSize); }
else { compile(); xcacheStore(entryPath, irBytes, sources); }
```

缓存文件格式：`"XECCH\0\0\0"` → `u32 ver` → `u32 nsrc` → 每个依赖的
`u16 pathLen | path | i64 mtime | u64 size` → `u32 irLen` → IR 字节。任一依赖变化即整份失效。

缓存只影响启动耗时（省掉重复编译），不改变语义——删除 `_x_/` 后行为完全一致。

### 6.5 全局注册指令

```cpp
void registerGlobalCommand(name, help, soPath);   // ext_api.cpp
int runExtCommand(VM&, soPath, argc, argv);       // main.cpp 派发
```

- 注册：`.so` 复制到 `$X_HOME/cmds/<name>.so`，`$X_HOME/cmds.json` 记 `{so, help}`；
- 派发：`xen <name>` → `dlopen` → `lax_set_api` → `lax_extension_register` → `lax_cmd_main`。

**自拷贝陷阱**：派发时扩展的 `lax_extension_register` 会再次触发注册，此时 `soPath`
正是已 `dlopen` 映射的那个文件。原地截断重写会破坏内存映射直接 SIGSEGV。
实现上先比 inode，同文件跳过；需要替换时写临时文件再 `rename`——`rename` 只换目录项，
不动旧 inode，已建立的映射仍然有效。

### 6.6 源缓存与 `.xgit`

`xen add` 先查 registry 取 `sha256` / `source_hash` / `urls`：

- 源缓存：`pkgSourceCacheDir()` = `$X_HOME/cache/<scope>/<name>`，文件名 `<ver>-<source_hash 前 16 位>.xe`，旁边 `.meta` 记 `{source_hash, sha256, size, cached_at}`。`sourceCacheHit()` 要求 `.meta` 的 `source_hash` 与服务端一致且本地文件 sha256 相符，命中即跳过下载；否则 GitHub 源按 `XEN_MIRRORS` 前缀 → 原站顺序下载并校验。
- `.xgit`：`xgitDir()` 固定为 `./.xgit`。`index.json` 存当前已安装版本快照（键 `@scope/name` → `{version, source_hash, op}`），`history.jsonl` 逐条追加 `add` / `install` / `publish` 记录（`op`/`package`/`version`/`source_hash`/`at`/`git_head`，`git_head` 取当时 `git rev-parse --short HEAD`）。这些记录在 `src/main.cpp` 的 `sourceCacheStore()` / `xgitRecord()` 中落地。

发布侧 `xen publish` 从清单读取多分类 `categories` 与 `publish.targets`，连同 `tags`、`publish.README.md`（≤200KB）一并提交 registry；`--force` 只回填非二进制字段，`--republish` 重发 release，二者互斥。

## 7. 打包流程总览

```
file.x ──┬─▶ Lexer/Parser/AST/Compiler ──▶ IRProgram
         │
         └─(--ext e.cpp)─▶ 临时 abi.h + g++ ──▶ .so 字节 ──▶ prog.extensions
                                      │
                                      ▼
                            serializeIR(prog) ──▶ irBytes
                                      │
                                      ▼
                   readSelf() + irBytes + "LAXTRAIL" + u64 ──▶ out
                                      │
                                      ▼
                              chmod +x out
```

## 8. 设计取舍

- **自拼接而非链接器注入**：实现简单，无需修改链接脚本；代价是每个产物都携带完整 lax 二进制（体积较大）。
- **尾部标记**：启动时只读末尾 16 字节即可判断模式，开销极小。
- **扩展内嵌为字节**：保证独立程序携带扩展，无需外部 `.so` 文件；代价是启动时写临时文件。
- **临时目录安全**：用 `mkdtemp` / `mkstemps` 生成随机路径，避免冲突。
- **自定义 `.xe` 而非 zip**：需要平台标记与「不解压读清单」，自定义容器几十行即可，无第三方依赖。
- **包按「目录 + 文件」平铺安装**：`module/<name>/{meta.json, export.e, module/*.e, c++/<arch>/*.so}`，
  便于人工排查，也便于 `xen install` 只覆盖当前平台的 `.so`。
- **`_x_/` 放在源码旁**：和源码一起移动/删除，不会出现「换了目录还命中旧缓存」的错觉。
