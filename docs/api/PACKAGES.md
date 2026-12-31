# 包机制与 import 2

`xen` 同时承担「运行时」与「包管理器」两个角色（类似 node + npm 合体）：运行脚本、创建项目、
打包模块、安装依赖、发布与自更新，全部在同一个可执行文件里完成。

本文描述**对外可见的接口与约定**：清单格式、导出面、`.xe` 容器、安装布局、解析顺序、
缓存与锁文件。实现细节见 [打包与扩展实现](../Achieve/PACKAGING.md)。

## 1. 两种项目形态

### 应用（app）

```bash
xen init myapp
```

```
myapp/
├── x.json          # 应用清单
├── x.lock.json     # 依赖锁
└── src/
    └── main.x      # 入口（x.json 的 entry）
```

### 模块（module）

```bash
xen init mymod --module
```

```
mymod/
├── x.mod.json      # 模块清单
├── x.lock.json
├── src/
│   ├── main.x      # 自测入口（不导出）
│   └── export.x    # 导出面（x.mod.json 的 export）
├── .github/workflows/publish.yml  # push tag v<ver> 自动 pack 全平台 + publish
└── .c++/           # 可选的 C++ 扩展（纯 .x 模块可整个删掉）
    ├── demo.cpp
    └── x86_64/demo.so
```

模块允许**纯 `.x` 编写**：`.c++/` 为空或不存在时，`.xe` 里只有 `.e` 段，任何平台都能装。
需要原生能力时再放 C++，并按 `<arch>/<name>.so` 提供预编译产物（`xen pack build` 会自动
扫描 `.c++/*.cpp` 现编当前平台，并把 `<arch>/*.so` 原样打包）。

## 2. 清单格式

### `x.json`（应用）

```json
{
  "name": "myapp",
  "version": "0.1.0",
  "entry": "src/main.x",
  "scripts": {
    "hello": "src/main.x",
    "build": "xen build .",
    "test": "make test"
  },
  "dependencies": {
    "demo": "1.0.0"
  },
  "registry": {
    "app\\config": { "port": 8080 }
  }
}
```

| 字段 | 说明 |
|------|------|
| `entry` | 默认入口脚本；`xen run`（无参数）与该目录下 `xen build .` 使用 |
| `scripts` | **npm 式自定义指令**：`xen <名字>` 直接触发。值为 `.x` 路径时用 VM 直接跑；否则交给 `sh -c`（可再带参数） |
| `dependencies` / `deps` | 依赖键 → 版本；键支持 `name`、`scope/name`、`@scope/name[@ver]`（值以数字开头为精确版本，否则取 latest）。`xen build .` 会把对应包的 `export.e` 焊进产物；无参数 `xen install` 会从 registry 逐个安装并写 `x.lock.json` |
| `registry` | 项目级注册表初始内容；编译期焊入 IR，运行时首次打开 `registry.open("project")` 时播种 |

### `x.mod.json`（模块）

```json
{
  "name": "demo",
  "version": "1.0.0",
  "export": "src/export.x",
  "entry": "src/main.x",
  "cxx": ["demo"],
  "deps": {}
}
```

| 字段 | 说明 |
|------|------|
| `export` | 导出面入口，默认 `src/export.x`；以**严格导出模式**编译，顶层绑定即导出 |
| `entry` | 模块自测/示例入口，不进入导出面 |
| `cxx` | 需要编译的 C++ 扩展名（对应 `.c++/<name>.cpp`）；不写则自动扫描 `.c++/*.cpp` |
| `deps` | 模块间依赖（打包时一并内嵌） |

### `x.lock.json`（锁文件）

```json
{
  "lockfileVersion": 1,
  "packages": {
    "demo": {
      "version": "1.0.0",
      "integrity": "sha256-<hex>"
    }
  }
}
```

`integrity` 是**整个 `.xe` 包**的 sha256（`sha256-<hex>`）。写入时机：在**项目目录内**
（当前目录存在 `x.json` / `x.mod.json`）执行 `xen install` 时，记录到该项目的 `x.lock.json`；
在项目外执行则只装包、不产生锁文件（没有「当前项目」可记）。

> `xen install` 落地依赖时会同时把该 `integrity` 写入安装目录的 `.integrity`。
> `xen build` 在项目模式下会比对已安装依赖的 `.integrity` 与 `x.lock.json` 记录，
> 不一致则报「依赖与 x.lock.json 记录不符」，提示重新 `xen install` 同步锁文件。
> 老项目（无锁或无 `.integrity`）自动跳过校验，保持向后兼容。

## 3. 导出面与 import 2

`src/export.x` 里**所有顶层绑定**就是导出面，按声明种类登记：

| 源码写法 | 导出种类 |
|----------|----------|
| `def f(...)` | `EXK_FUNC` |
| `class C:` / `class C(Base):` | `EXK_CLASS` |
| `interface I:` | `EXK_IFACE` |
| `class Box(Integer):`（基类为 `Integer`/`Double`/`Boolean`/`String`） | `EXK_BOX`（boxing） |
| `NAME = 值` / `NAME: T = 值` | `EXK_CONST` |

使用方精确导入：

```python
from demo import hello, VERSION, Box
import demo                      # 也可整模块导入，用 demo.hello(...)
```

**命名冲突直接报错**（不做静默覆盖）：

| 场景 | 报错 |
|------|------|
| `export.x` 内两个顶层绑定同名 | `导出名冲突` |
| 当前作用域已有 `hello`，又 `from demo import hello` | `导入名冲突` |

作用域规则与语言一致：函数/类/接口体开新作用域（形参先入集合），`if`/`try`/`for`/`while`/
`with`/`match` 子块与所在作用域同级。

### 3.1 包 / 命名空间模型与相对导入

除 `.xe` 包外，普通源码目录也按包模型解析：

| 形态 | 解析 |
|------|------|
| 文件模块 `<name>.x` | `import <name>` 编译并执行该文件 |
| 常规包 `<pkg>/__init__.x` | `import pkg` 执行 `__init__.x`；`pkg.a` 对应 `pkg/a.x` 或 `pkg/a/__init__.x` |
| 命名空间包（目录无 `__init__.x`） | 目录存在时合成空模块，`import ns.n1` 直接挂接子模块 |

相对导入（相对于当前文件所在包）：

```python
from . import helper          # 同包模块
from .helper import bump      # 同包模块的名字
from ..helper import relval   # 上一级包
import .helper as h           # 相对 import 形式
```

- `import pkg.a` 会把顶层包名 `pkg` 绑进当前作用域，并把子模块挂到 `pkg.a` 属性；`from pkg.sub import deep` 直接绑定子模块；
- 同目录 `.x` 与搜索目录仍按绝对名查找；命名空间目录不会遮蔽同名的已安装包/原生包；
- 循环导入使用「先登记占位模块、再执行模块体」机制：模块内函数可在调用时访问对方已完成的绑定。

### 3.2 导出控制与模块自省

- `from m import *`：若模块定义 `__all__ = ["name", ...]` 则只导入其中名字（非字符串/非列表抛 `ImportError`）；无 `__all__` 时导入所有不以 `_` 开头的顶层绑定。
- 模块自省：`dir(mod)` / `getattr(mod, name)` 可枚举和读取模块常量、函数、类、interface、concept 与类型别名；`__name__` / `__file__` 见 [语言参考](LANGUAGE.md#82-模块自省__name__--__file__)。

### 原生包（`native: true`）

API 由 C++ 扩展 `.so` 提供、没有 `.x` 导出面的包，称**原生包**。清单里标记：

```json
{
  "name": "flsdk", "version": "5.2.0", "entry": "src/main.x",
  "cxx": ["flsdk"], "native": true, "deps": {}
}
```

- `xen pack` 遇到 `native: true` **不生成 `export.e`**，只把 `c++/<arch>/*.so` 原样收进 `.xe`。
- 用户 `xen add/install` 后，`.so` 落地到 `$X_HOME/module/<name>/c++/<arch>/`。
- `import <name>` 时：`builtinModule` 在内置模块与 `export.e` 都未命中后，自动查找并 dlopen 该 `.so`；扩展的 `lax_extension_register` 通过 `lax_register_function(vm, "<name>", ...)` 注册模块与函数，VM 取回该模块。
- 因此原生包**安装后直接 `import`，无需 `xen run --ext`**。`xen build` 时同样可用（构建期内嵌或运行时加载均可）。

原生包约束：
- `.so` 需导出 `lax_extension_register`（以及可选的 `lax_set_api`），用 `src/abi.h` 的稳定 ABI。
- 按平台提供 `c++/<arch>/*.so`；安装端只落地当前 arch，缺当前平台产物会在 `xen add` 时报错。
- `.so` 内若依赖第三方动态库（如 zlib），目标机器需有对应运行库；尽量静态链接或仅依赖系统常见库。
- **ABI 2**（`#define LAX_ABI_VERSION 2`）支持完整类型：list/dict/tuple/set/bytes、类型谓词、`lax_call`/迭代/`lax_raise` 扩展点、引用管理与 JSON（`lax_value_from_json`/`to_json`）；见 [EXTENSION.md](EXTENSION.md)。ABI 1 手写扩展（仅标量）继续可用，新字段追加在表末尾，二进制兼容。
- **纯 C++ 项目**（`native:true, cpp:true`）：`xen init <名> --cpp` 创建，写普通 C++ 函数即可，`xen pack` 自动扫描导出，无需 `export.x` 与手写包装；支持 `-m/--makefile` 自定义构建（见 [EXTENSION.md §7–8](EXTENSION.md)）。
- 参考实现与首个实战包：`@rxlang/flsdk`（15 模块前缀 / 153 函数）。

## 4. `.xe` 容器

`xen pack build` 的产物是**自定义二进制容器**（不是 zip/tar）：

```text
┌──────────────────────────────────────────────────────────────┐
│ "XEPKG\0\0\0"                   8 字节魔数                 │
├──────────────────────────────────────────────────────────────┤
│ u32 version（当前 1）                                        │
├──────────────────────────────────────────────────────────────┤
│ u32 manifestLen + manifest JSON（清单快照）                   │
├──────────────────────────────────────────────────────────────┤
│ u32 fileCount                                                 │
├──────────────────────────────────────────────────────────────┤
│ fileCount × { u16 pathLen | path | u8 arch | u8 kind          │
│               | u32 dataLen | data }                          │
└──────────────────────────────────────────────────────────────┘
```

- **arch**：`ANY` / `x86_64` / `x86` / `aarch64` / `armv7` / `aarch64-bionic` / `armv7-bionic`（C++ 产物按平台区分，`.e` 与元信息为 `ANY`；`*-bionic` 用于 Android/Termux）
- **kind**：`module.e` / `export.e` / `so` / `meta` / `other`

单文件、可自描述、按平台筛选，无需解压即可读取清单——这是不用 zip 的原因。

## 5. 安装布局与解析顺序

```bash
xen install demo.xe            # 全局：$X_HOME（默认 ~/.x）
xen install demo.xe --local    # 项目本地：./.x
xen install                    # 无参数：解析清单 deps，从 registry 逐个安装并生成 x.lock.json
```

```
$X_HOME/
└── module/
    └── demo/
        ├── meta.json          # 包元信息（名字/版本/清单快照）
        ├── export.e           # 导出面 IR（import 时加载）
        ├── module/main.e     # 入口/自测模块
        └── c++/
            └── x86_64/demo.so # 只装当前平台
```

安装时**只取当前平台的 C++ 产物**；包里出现 C++ 段但缺当前平台 `.so` 时报错，不会装出
一个「装了但跑不了」的包。

`import` 的解析顺序：

1. **内置模块**（45 个模块名，含 `sql`/`registry`、能力层 `peg`/`quote`/`cordis`/`util`/`proxy`/`buildgraph`/`sourcemap` 与内嵌原生库 `fiso`/`socket`/`openssl` 等）
2. **内嵌包**：`xen build` 焊入产物的 `embeddedPkgs`（离线可用的关键）
3. **项目源码**：同目录 `.x` 文件
4. **项目本地包**：`./.x/module/<name>/`
5. **全局包**：`$X_HOME/module/<name>/`

`$X_HOME` 可覆盖，用于隔离测试或便携安装。

## 6. `_x_/` 编译缓存

`xen run` 把编译产物缓存到入口脚本旁的 `_x_/<entry>.e`：

```text
"XECCH\0\0\0" | u32 ver(1) | u32 nsrc
                 | nsrc × { u16 pathLen | path | i64 mtime | u64 size }
                 | u32 irLen | IR 字节
```

`nsrc` 是入口及其所有依赖的源文件数，逐条比对 **mtime + size**（外加「文件还在不在」）；
全部命中才复用，任一变化即重编译。删掉 `_x_/` 目录就强制重编。
缓存只影响启动耗时，不改变语义。

## 7. registry 源缓存与 `.xgit`

`xen add` 下载的包按 `source_hash` 缓存复用：

```
$X_HOME/
└── cache/
    └── <scope>/
        └── <name>/
            ├── 1.2.0-<source_hash 前16位>.xe
            └── 1.2.0-<...>.xe.meta   # source_hash / sha256 / size / cached_at
```

命中条件：`.meta` 里的 `source_hash` 与服务端一致，且本地 `.xe` 的 sha256 等于服务端 `sha256`；命中则跳过下载。GitHub 源下载前自动套镜像前缀，镜像全失败再回退原站。

### 7.1 自定义下载器与 `.x/d/` 配置

`xen add` / `xen update` 的下载链按以下顺序尝试：

1. **自定义 `.x/d/d.x`**：默认只有注释，其 sha256 作为「未改动」基线。文件被修改后（哈希变化），下次 `xen add` / `xen update` 会询问 `是否使用自定义下载逻辑？(y/n)`；同意后同哈希不再询问，之后一直使用这份 x-lang 脚本。再改哈希会重新询问；自定义失败时自动回退后续下载器。非交互环境（`XEN_DL_ASSUME_YES=1` 除外）会跳过并提示，不阻塞。
2. **`.x/d/d.json` 的 `downloaders`**：默认 `["wget", "curl", "builtin"]`，即先试 `wget`，再试 `curl`，最后用内置下载器（POSIX socket + HTTP/1.1，HTTPS 通过 `dlopen` libssl，不依赖外部命令）。
3. 下载器逐个尝试 URL 候选（镜像 + 原站 + Gitee 兜底），任一成功即止；TTY 下显示进度条（百分比、已下载/总大小、速度、剩余时间，未知总大小显示转圈+字节+速度；`wget`/`curl` 的总大小用一次轻量 HEAD 探测，内置下载器直接读响应头 `Content-Length`）。非 TTY 无进度输出；`XEN_PROGRESS=0` / `XEN_NO_PROGRESS=1` 可关闭。
4. 下载期间按 Ctrl+C 只取消当前下载：删除未完成临时文件、不再尝试后续下载器/镜像、清掉进度行并提示「下载已取消（Ctrl+C）」，调用方（`xen add` / `xen install` / `xen update`）以退出码 `130` 结束；连续按第二次 Ctrl+C 才恢复默认行为强制结束进程。子进程（`wget`/`curl`/自定义 `d.x`）放在独立进程组，取消时整组终止，不会留下孤儿下载进程。

项目级 `.x/d/d.json` / `.x/d/d.x` 优先于全局 `$X_HOME/d/d.json` / `$X_HOME/d/d.x`；首次下载时自动生成默认配置与仅含注释的 `d.x` 模板，审批状态记在同目录 `d.state.json`。所有原先硬编码的镜像、Gitee 源、下载器优先级也已搬入 `d.json`：

```json
{
  "github_official": "https://github.com/",
  "github_mirrors": ["https://ghfast.top/", "https://gh-proxy.com/", "https://ghproxy.net/"],
  "gitee_repo": "gitrtcn/x-lang",
  "gitee_base": "https://gitee.com/gitrtcn/x-lang",
  "use_gitee": true,
  "downloaders": ["wget", "curl", "builtin"]
}
```

`d.x` 的调用约定：`xen run <d.x> <输出路径> <url1> [url2 ...]`，环境变量 `XEN_DL_OUT` / `XEN_DL_URLS` / `XEN_DL_SHA256` / `XEN_DL_MIRRORS`；把内容写入输出路径并以 0 退出即视为成功，非 0 则回退后续下载器。环境变量 `XEN_MIRRORS` / `XEN_GITEE_REPO` / `XEN_GITEE_BASE` / `XEN_NO_GITEE=1` 仍可临时覆盖 `d.json`。

#### 可直接抄改的 `d.x` 示例

下面的模板只用内置标准库 `socket.http_request` + `hashlib`，不依赖 `wget`/`curl`，并会按 `XEN_DL_SHA256` 校验下载内容；把它保存为 `.x/d/d.x` 后改动一个注释（使哈希变化），下次 `xen add` / `xen update` 就会询问是否启用：

```python
# .x/d/d.x — 自定义下载器（纯 x-lang，无外部命令依赖）
import os
import sys
import socket
import hashlib

def env_or(key, default):
    v = os.getenv(key)
    return v if v else default

def try_download(out, urls, expected_sha):
    headers = {"User-Agent": "xen-custom-dl/1.0"}
    for url in urls:
        try:
            r = socket.http_request("GET", url, headers, "", 30000)
            if not r["ok"]:
                continue
            body = r["body"]                      # bytearray
            if expected_sha:
                got = hashlib.sha256(body).hexdigest().lower()
                if got != expected_sha.lower():
                    continue
            with open(out, "wb") as f:
                f.write(body)                     # 写原始字节，不是 repr 字符串
            return url
        except Exception:
            continue
    return None

out = env_or("XEN_DL_OUT", sys.argv[1] if len(sys.argv) > 1 else "")
urls = sys.argv[2:]
if not urls:
    urls = [u for u in env_or("XEN_DL_URLS", "").split(" ") if u]
sha = env_or("XEN_DL_SHA256", "")
if try_download(out, urls, sha) == None:
    sys.exit(1)                                   # 非 0 → 回退 wget / curl / 内置下载器
```

要点：
- `socket.http_request` 返回的 `body` 是 `bytearray`；`hashlib` / `openssl.hash` 对 `bytearray` 取原始字节，校验结果一致。
- `open(out, "wb").write(body)` 写原始字节；读回时用 `open(out, "rb").read().decode()`（`str.decode()` 也是幂等的，不会报错）。
- 想加速可以改成 `go` 并发抢多个镜像，用 `make(chan str, len(urls))` 收第一个成功者；或调用外部下载器（如 `aria2c`）写同一个 `out`。
- 完整可运行版（含本地 HTTP 自测）见 `x.skills/example/stdlib/14_custom_downloader.x`。

项目根目录的 `.xgit/` 是本地版本账本（与 `.git` 对应）：

```
.xgit/
├── index.json       # 当前已安装版本：@scope/name → {version, source_hash, op}
└── history.jsonl    # 逐条追加 add / install / publish 记录
```

每条记录含 `op`、`package`、`version`、`source_hash`、`at` 以及当时的 `git_head`。`xen add` / `xen install` / `xen publish` 成功后都会写入。

## 8. 完整工作流

```bash
# 1. 写模块
xen init demo --module
vim demo/src/export.x

# 2. 本地自测
cd demo && xen run src/main.x

# 3. 打包
xen pack build . -o demo.xe

# 4. 安装（全局）
xen install demo.xe

# 5. 在应用里用
xen init app
cd app
#   在 x.json 里加 "dependencies": {"demo": "1.0.0"}
cat > src/main.x <<'EOF'
from demo import hello
print(hello("app"))
EOF
xen run src/main.x

# 6. 打成单个可执行文件（依赖内嵌，换机器不用装包）
xen build . -o app
```

## 9. 与 npm 的对照

| npm | xen | 说明 |
|-----|-----|------|
| `package.json` | `x.json` / `x.mod.json` | 应用与模块分两张清单 |
| `package-lock.json` | `x.lock.json` | 记录版本与 `integrity` |
| `npm init` | `xen init` | `--module` 相当于库模板 |
| `npm run <script>` | `xen <script>` | 无需 `run` 前缀 |
| `npm pack` | `xen pack build` | 产物为 `.xe` 容器 |
| `npm install <tgz>` | `xen install <xe>` | 默认全局，`--local` 装项目 |
| `npm install`（无参） | `xen install` | 解析清单 deps，从 registry 安装并写 `x.lock.json` |
| `npm i @scope/name` | `xen add @scope/name` | 从 registry 下载，命中源缓存则跳过下载 |
| `npm i -g` | `xen install`（默认） | `$X_HOME/module/` 全局可 `import` |
| `npm search` / `npm view` | `xen search` / `xen info` | registry 查询包 / 版本详情 |
| `npm publish` / `npm unpublish` | `xen publish` / `xen unpublish` | 发 release + 提交 / 删除 registry 版本 |
| `npx` | `xen <name>` | 全局注册指令由 `xen cmd` 管理 |
| `node` | `xen run` | 同一二进制 |

## 10. 与注册表的关系

包可以携带**初始注册表内容**：应用在 `x.json` 的 `registry` 段声明键值，`xen run` 与
`xen build .` 都会把它焊进 IR（`IRProgram::registrySeed`）；程序里首次
`registry.open("project")` 时自动播种，之后由程序自己增删改。

```python
from registry import open as reg_open

cfg = reg_open("project")
print(cfg.get("app\\config", "port"))   # 8080（来自 x.json 的 registry 段）
```

详见 [标准库 · registry](STDLIB.md#26-registry--注册表类-windows-机制xen-统一管理)。
