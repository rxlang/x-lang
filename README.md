# x-lang

[官网](https://rxlang.github.io) · [在线文档](https://rxlang.github.io/docs/) · [常见问题](https://rxlang.github.io/fqa/) · [GitHub](https://github.com/rxlang/x-lang) · [Gitee 国内镜像](https://gitee.com/gitrtcn/x-lang) · [v1.0.0 正式版](https://github.com/rxlang/x-lang/releases/tag/v1.0.0)

> **生态**：[语法高亮](https://github.com/rxlang/x-lang-syntax)（VS Code / Sublime / MT 管理器）· [完整 CHANGELOG](CHANGELOG.md) · [rxlang 组织](https://github.com/rxlang)

**x-lang** 是一门 Python 风格、图灵完备的脚本语言。本项目（`xen`）是它的完整实现：一个用 C++17 编写的编译器与运行时，包含词法分析、语法分析、AST、字节码编译器、寄存器/栈式混合 IR、虚拟机、基于 SLJIT 的四平台 JIT、标准库、C/C++ 扩展 ABI，以及将脚本打包为独立可执行文件的能力。

第三方依赖均为 header-only 单文件库：内嵌的 SLJIT（BSD-2-Clause，`third_party/sljit/`）用于 JIT 代码生成；nlohmann/json（MIT，`third_party/nlohmann/`）用于满血 JSON；自写的 xhash（MIT，`third_party/xhash/`）用于哈希与编码。其余仅用 C++ 标准库与 POSIX 接口（`dlopen`、`mmap`），编译产物为单个可执行文件 `build/native/xen`。

## 特性速览

- **语法**：缩进块、`if/elif/else`、`for/while`（含 `else`）、`break/continue`（含标签 break）、`match/case` 模式匹配（含 `{**rest}` 字典剩余模式）、`switch/case`、可选链 `?.` 与空值合并 `??`、字典展开 `{**d}`、列表/字典/集合推导式、生成器表达式（`sum(x for x in y)`）、`lambda`、闭包、生成器、`global/nonlocal`、装饰器、`with` 上下文管理器（`__enter__`/`__exit__`）、`super()` 父类调用、`del`（全局名 / 属性 / 下标元素）、相对 import / 目录包 / `__all__`、`xen_cmd`（把脚本注册成全局 `xen` 指令）。
- **异常**：`try/except/else/finally`（类型继承匹配、元组类型、`as` 绑定、裸 `except`）、`raise` / 裸 `raise`，内建异常层次（`Exception` → `ArithmeticError` / `LookupError` / `TypeError` / `ValueError` / `RuntimeError` …），运行时错误与 `assert` 同样可捕获，未捕获时打印回溯并以退出码 1 结束。帧间传播走状态位而非 C++ 栈展开，`raise`+`except` 热路径与 CPython 同量级。
- **类型**：`class`（继承）、`interface`（`implements` 编译期检查）、`enum`、类型注解与泛型、`as` / `satisfies` / `instanceof` / `typeof` / `!`、联合与可选类型、`concept`、`constexpr`、运算符重载。
- **扩展能力**：`@route` / `@inject` / `@serialize` / `@meta` / `@attr` 属性装饰器写入轻量元表（`__attrs__` / `__field_attrs__` / `__method_attrs__`）；`macro` 编译期 AST 卫生宏（gensym 重命名、禁止递归、深度上限 16）；`extend Type:` 扩展方法与 UFCS（`x.f(...)` 方法槽优先、未命中回退顶层函数 `f(x, ...)`）；宏 / `extend` / 元表三类编译期展开冲突统一报 `编译期展开冲突：…`。
- **表达式化与声明式语法**：`if` / `when` / `try` 块表达式、Ruby 后缀 `if` / `unless` / `while` / `until`、F# 管道 `|>` 与 `_` 占位；Swift 计算属性 / `willSet` / `didSet` / 下标 / 属性包装器、`extension` 类型扩展块与 `extension type` 名义新类型；Kotlin / Dart `by` 类委托、带接收者函数类型注解 `Recv.(A) -> R`；内建 `Functor` / `Applicative` / `Monad` 类型类；语言内核自带 Vue 风格响应式原语 `app` 模块（`ref` / `reactive` / `computed` / `watch` / `define_model` / `create_app().mount()` / 模板 `v-model` 双向绑定，`import class app.*` 通配导入）。见 [语言参考 · 第 11 节](docs/api/LANGUAGE.md#11-表达式化语法与声明式特性)。
- **并发**：`async/await` 协程、`go` goroutine（返回可 `join()` 的 Task 句柄）、`chan` 通道、`select` 非阻塞收发、`defer` 延迟执行、`Lock()` 同步原语。
- **标准库**：约 50 个内置函数与类型，**45 个内置模块名**（43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名）。除基础模块 `os`（含 `os.path`） `sys` `system` `math` `json` `time` `random` `re` `argparse` `ast` `tokenize` 外，另有 `hashlib` `base64` `binascii` `uuid` `urllib.parse` `struct` `csv` `pathlib` `collections` `itertools` `functools` `statistics` `heapq` `bisect` `string` `textwrap` `datetime` `shutil`，`sql`（内嵌 SQLite）与 `registry`（类 Windows 注册表）、`cmd`（全局指令管理），能力层 `peg`（PEG/解析组合子 + 带位置通用节点） `quote`（准引用 / hygienic codegen） `cordis`（插件框架） `util`（SPI ServiceLoader） `proxy`（子类代理/动态代理/AOP） `buildgraph`（`incremental` 增量构建 DAG） `sourcemap`（Source Map v3 生成），以及与 `xen` 一体编译的原生库 `fiso` / `socket` / `openssl`；json 用 nlohmann/json、哈希编码用自写单文件 xhash。详见 [标准库](docs/api/STDLIB.md)。
- **执行引擎**：栈式 VM + 基于 SLJIT 的热点函数 JIT，支持 x86-64、x86-32、arm64、arm32 四种架构（四平台均可 JIT）；循环函数首次调用即编译，其余按可配置阈值（默认 8）编译；属性读写与全局读走单态内联缓存，引用计数内联。与 CPython 3.11 的对照基准见 [性能记录](docs/PERF.md)。
- **工程能力**：IR 可序列化为二进制（当前 v6：v4 起含导出面/注册表种子/内嵌包等包段，v5 增加仅关键字参数槽，v6 位置表含列与结束位置），`xen build` 将 VM 自身与 IR 拼接为独立可执行文件；支持 C/C++ 动态扩展并在打包时内嵌；`xen` 内置包管理（`init`/`pack`/`install`/`add`/`search`/`info`/`publish`/`unpublish`/`update`），`.xe` 包携带各平台 C++ 扩展，`x.install.sh` 一键安装、`xen update` 自更新。
- **全局指令**：脚本里写 `xen_cmd "name" "说明":` + 缩进块，就能把一段脚本注册成**全局** `xen` 指令 —— `xen <name>` 在任意目录可调用，不必写 C++ 扩展，也不像 `x.json` 的 `scripts` 那样只在项目目录内可见。指令体里可拿到 `args`（指令名之后的参数）与 `sys.argv`。C++ 扩展（`xen cmd register`）与脚本指令共用同一张全局表（`$X_HOME/cmds.json`），**注册与管理三侧互通**：CLI 的 `xen cmd list|remove`、x 侧内置 `cmd` 模块（`cmd.list()` / `cmd.info()` / `cmd.exists()` / `cmd.remove()`）、C++ 扩展侧扩展 ABI 3 的 `lax_command_*`。详见 [语言文档](docs/api/LANGUAGE.md#47-注册全局指令xen_cmd)。

完整清单见 [特性总览](docs/FEATURES.md)。

## 生态与版本

| 资源 | 地址 |
| --- | --- |
| 官网 | <https://rxlang.github.io> |
| 首个正式版 | [v1.0.0](https://github.com/rxlang/x-lang/releases/tag/v1.0.0)（含 CHANGELOG） |
| 语法高亮 | [rxlang/x-lang-syntax](https://github.com/rxlang/x-lang-syntax) — TextMate + MT 管理器 |
| 滚动开发构建 | [latest release](https://github.com/rxlang/x-lang/releases/tag/latest) |
| Gitee 国内镜像 | <https://gitee.com/gitrtcn/x-lang> |

## 快速开始

```bash
# 一键安装（x 语言二进制 + xen CLI，装到 ~/.local/bin）
curl -fsSL https://raw.githubusercontent.com/rxlang/x-lang/master/x.install.sh | sh

# 国内镜像（同一脚本，自动优先走 Gitee 下载源）
curl -fsSL https://gitee.com/gitrtcn/x-lang/raw/master/x.install.sh | sh

# 或从源码构建（需要 g++ 与 make，C++17）
make

# 查看版本与帮助
./build/native/xen version
./build/native/xen help

# 运行脚本
./build/native/xen run hello.x

# 查看 AST（JSON）或 IR 反汇编
./build/native/xen ast tests/smoke.x
./build/native/xen ast tests/smoke.x --disasm

# 打包为独立可执行文件
./build/native/xen build /tmp/hello.x -o /tmp/hello
/tmp/hello
```

一个最小示例：

```python
# hello.x
def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)

print(fib(10))   # 输出 55
```



```bash
./build/native/xen run hello.x          # 解释执行（含 JIT）
./build/native/xen build hello.x -o hello
./hello                          # 独立运行，无需 xen
```

## 命令行接口

xen 是 x 语言的统一 CLI（运行 + 包管理，类似 npm + node 合体）：

| 命令 | 作用 |
| --- | --- |
| `xen help [-p <n> \| -l [关键词] \| <key>]` | 分页命令表 / 条目详情 / 关键词检索（统一用法表） |
| `xen run <file.x\|脚本名> [args...]` | 编译并执行（VM + JIT）；项目入口 / x.json scripts |
| `xen ast <file.x> [--disasm]` | 输出 AST（JSON）或 IR 反汇编 |
| `xen build <file.x\|.> [-o out] [--ext e.cpp]` | 打包为独立可执行文件；项目目录可整包（含内嵌依赖） |
| `xen init <name> [--module]` | 创建应用项目（x.json）/ 模块（x.mod.json）脚手架 |
| `xen pack build [path] [-o out.xe] [--targets ...]` | 构建模块并打包为 `.xe`（元信息 + .e + 各平台 C++ 扩展） |
| `xen install [file.xe] [--local]` | 安装 `.xe` 包（默认全局 `~/.x/module/`，`--local` 装项目 `.x/`）；无参数则解析项目 `x.json`/`x.mod.json` 的 `dependencies` 逐个安装并生成 `x.lock.json` |
| `xen add @scope/name[@ver] [--local]` | 从 registry 下载并安装包（GitHub 源自动走镜像） |
| `xen list [--local]`（别名 `ls`） | 列出本地已安装的包 |
| `xen remove @scope/name [--local] [--cache]`（别名 `uninstall`/`rm`） | 卸载本地包并清理源缓存 |
| `xen search <关键词>` | 搜索 registry 中的包 |
| `xen info @scope/name [@ver]` | 查看包 / 版本详情 |
| `xen publish [dir] [--to github,gitee] [--ci\|--local] [--force\|--republish] [--url U] [--scope S] [--repo O/R] [--xe PATH]` | 打包并发 release + 提交 registry |
| `xen unpublish @scope/name [@ver]` | 从 registry 删除版本 / 整包（需二次确认） |
| `xen update` | 更新 x 语言到最新 release（多镜像 + sha256 校验） |
| `xen cmd list\|info <name>\|register <name> <so>\|remove <name>` | 管理全局注册指令（C++ 扩展与 `xen_cmd` 脚本指令同表，`xen <name>` 派发） |
| `xen version` | 版本、构建 commit 与平台信息 |

`run` 常用选项：`--no-opt`（关闭编译优化）、`--no-jit` / `--jit`、`--jit-threshold N`（热点阈值，1 表示首调即编译，用于测试）、`--trace`（执行跟踪）、`--ext <so>`（加载扩展）。registry 相关环境变量：`XEN_REGISTRY_URL`（API 地址）、`XEN_REGISTRY_TOKEN`（publish/unpublish 鉴权）、`XEN_GITHUB_TOKEN` / `XEN_GITEE_TOKEN`（发 release）、`XEN_MIRRORS`（下载镜像前缀）。详细接口见 [CLI 文档](docs/api/CLI.md)。

**包机制**：`x.json`（应用清单，含 npm 式 `scripts`/`dependencies`/`registry`）与 `x.mod.json`（模块清单，`export`/`cxx`/`deps`）声明项目，`x.lock.json` 锁定依赖版本。模块的 `src/export.x` 声明导出面（函数/类/接口/boxing/常量），import 2 支持 `from m import a, b` 精确导入与 `from m import *`（按 `__all__` / 公开名），相对导入（`from . import / import .m / ..`）、目录包（`__init__.x`）、命名空间包与循环导入均可用，命名冲突直接编译报错。运行时解析顺序：内置模块 → 内嵌包（`xen build .` 焊入）→ 项目源码 → 项目 `.x/module/` → 全局 `$X_HOME/module/`。编译产物缓存在源码旁 `_x_/` 目录（`.e`），源码不变直接复用；`add`/`install`/`publish` 会把版本历史记到项目根 `.xgit/`（`index.json` + `history.jsonl`，不上传）。

## 预编译构建与自动更新

GitHub Actions 在每次推送时构建六个平台，测试通过后发布到 [latest release](https://github.com/rxlang/x-lang/releases/tag/latest)：

| 构建 | 平台 | 说明 |
| --- | --- | --- |
| `xen-linux-x86_64` | x86-64 | 动态链接，扩展可用 |
| `xen-linux-aarch64` | ARM64 | 静态 glibc，通用 Linux |
| `xen-linux-armv7` | ARMv7 hard-float | 静态 glibc，通用 Linux |
| `xen-linux-i686` | 32-bit x86 | 静态 glibc |
| `xen-linux-aarch64-bionic` | ARM64 | **bionic，Termux / Android** |
| `xen-linux-armv7-bionic` | ARMv7 | **bionic，Termux / Android** |
| `xen-docs.tar.gz` | — | 可选文档（`x.install.sh --with-docs`） |

release 同时提供每个包的 `.sha256` 与汇总清单 `latest.json`。
国内镜像：<https://gitee.com/gitrtcn/x-lang> —— 同一批产物由 CI 上传为 Gitee release 附件
（`releases/download/latest/<asset>`，匿名可下载），`x.install.sh` 与 `xen update` 会自动优先取它。

**一键安装**（多源自动回退，装 `xen` + `x` 别名到 `~/.local/bin`）：

```bash
# GitHub（海外 / 有代理）
curl -fsSL https://raw.githubusercontent.com/rxlang/x-lang/master/x.install.sh | sh

# Gitee 国内镜像（同一脚本；下载源优先 Gitee，无需代理）
curl -fsSL https://gitee.com/gitrtcn/x-lang/raw/master/x.install.sh | sh

# 常用变体
sh x.install.sh --with-docs                    # 附带 docs/
sh x.install.sh --system --prefix /usr/local   # 全局安装
sh x.install.sh --mirrors "https://my.mirror/" # 自定义镜像前缀优先
sh x.install.sh --no-gitee                     # 跳过 Gitee 源，只走 GitHub / 镜像前缀
sh x.install.sh --gitee-base https://gitee.com/gitrtcn/x-lang  # 覆盖 Gitee 仓库
```

**下载源顺序**（`x.install.sh` 与 `xen update` 一致）：

```
Gitee 国内镜像（release 附件，tag latest）
  → 镜像前缀（ghfast.top / gh-proxy.com / ghproxy.net，XEN_MIRRORS 可改）
  → GitHub 官方 release
```

任一源命中即用，随后**强制 SHA256 校验**；全部失败才报错。Gitee 镜像由 CI 自动同步
（`xen-*.tar.gz`、`.sha256` 与 `latest.json` 作为 Gitee release 附件上传，不占 git 历史）。
单个源失败（含附件 CDN 偶发 502）会自动切下一个源，校验文件也可来自其它源。

**语言自更新**：`xen update` 走同样的源顺序、SHA256 校验后原地替换自身；`XEN_MIRRORS`
定制镜像前缀、`XEN_GITEE_BASE` 换 Gitee 仓库、`XEN_NO_GITEE=1` 跳过 Gitee。

开发者克隆仓库后可用更新脚本拉源码并覆盖本地构建：

```bash
# 拉取源码 + 下载与本机 CPU 匹配的构建 + 覆盖 build/native/xen
./scripts/update.sh

# 只检查有没有新构建，不下载、不覆盖
./scripts/update.sh --check-only

# 只下载构建，不 git pull
./scripts/update.sh --no-pull

# 强制重新下载覆盖
./scripts/update.sh --force

# 自测架构映射（不联网）
./scripts/update.sh --self-test

# 测试 GitHub 官方与各镜像的连通性
./scripts/update.sh --test-mirrors

# 看这次会按什么顺序用源（不联网）；忘了「上次可用源」
./scripts/update.sh --show-sources
./scripts/update.sh --reset-source
```

脚本根据 `uname -m` 自动选择构建，并在 Termux / Android 下自动改选 `*-bionic` 版本（glibc 二进制在 Android 上会被 seccomp 以 `Bad system call` 杀掉），对 `.tar.gz` 做 SHA256 校验后才覆盖。也可以手动从 [latest release](https://github.com/rxlang/x-lang/releases/tag/latest) 下载对应平台的包解压使用。

### 改动没生效？先看构建 commit

`xen version` 会打印编译时注入的源码 commit（以下为**示例输出**，其中 commit 与构建日期
是当时的快照，不代表当前构建；请以你本机实际输出为准）：

```text
$ xen version
xen 1.0.0 (x-lang)
构建: 926e1da (2026-12-10T12:14:36Z)
VM + JIT (x86-64/x86-32/arm64/arm32)
```

这一行和 `git log -1 --oneline` 一致，才说明跑的是当前源码。两个常见原因：

- **源码树里的 `build/native/xen` 是旧的**：`git pull` 之后要再 `make`（只拉源码不会重编二进制）；
- **跑的不是同一个文件**：`update.sh` 装到 `~/.local/bin/xen`，源码树的产物在 `build/native/xen`，用 `which xen` / `./build/native/xen version` 确认自己到底在执行哪个。

**构建与源码一致性校验（防 CDN 缓存旧包）**：release 资产是「同名覆盖」的，
`github.com/.../releases/download/latest/...` 会 302 到 CDN，中途任何一层都可能缓存着
旧文件——**连 `.sha256` 也是旧的**，于是 SHA256 校验照样通过，装上去却是上一版。
所以脚本下载后会读包里的 `BUILD_INFO.txt`，把 `commit` 与当前源码 `HEAD` 比对：
不一致就带一次性参数（`?cb=<时间戳>-<随机>`）+ `Cache-Control: no-cache` 绕过缓存重下一次，
仍然对不上则判定「服务端还没发布该提交的构建」（CI 通常 2~5 分钟出包），
给出提示而不是假装已更新。

**网络回退（带记忆）**：`git pull`、API 查询、构建下载都走同一套「按顺序试源」的逻辑——
首次是「官方 → 超时/失败 → 镜像 → 失败」，**谁成功就把谁记进 `~/.cache/x-lang/source-cache`**，
下次直接把它排在最前面，不会再为已知不通的官方源白等十几秒（默认记忆 6 小时，过期后
重新从官方试起；`--reset-source` 立即清除，`--show-sources` 可先看顺序）。
另外：官方源单请求超时比镜像短（`LAX_OFFICIAL_MAX_TIME=12`）、git 低速判定缩到 5 秒、
失败只留一行摘要（不再把 `fatal: ...` 原文刷满屏），脚本被 Ctrl-C 打断也会把
`remote.origin.url` 恢复成原样。若本地已装的构建 commit 就等于当前源码 HEAD，则整段
网络请求直接跳过。

内置镜像 `ghfast.top` / `gh-proxy.com` / `ghproxy.net`（URL 前缀式），API 优先走已认证的 `gh`。可用环境变量调整：

```bash
LAX_MIRRORS="https://ghfast.top/ https://gh-proxy.com/" ./scripts/update.sh  # 自定义镜像列表
LAX_CONNECT_TIMEOUT=5 LAX_MAX_TIME=30 ./scripts/update.sh                    # 自定义超时
LAX_GIT_TIMEOUT=30 ./scripts/update.sh                                        # git pull 超时
LAX_OFFICIAL_MAX_TIME=8 ./scripts/update.sh                                   # 官方源判定失败更快
LAX_CACHE_TTL=0 ./scripts/update.sh                                           # 关闭源记忆（每次都从官方试）
LAX_LIBC=bionic ./scripts/update.sh                                           # 强制下 bionic 构建
```

网络不通时先跑 `--test-mirrors` 看哪条链路可用，再用 `LAX_MIRRORS` 只保留可用镜像。

**关于链接方式**：

- **glibc 交叉产物**（ARM64 / ARMv7 / i686）为**静态链接**，不依赖目标设备的 glibc 版本或动态加载器，架构匹配即可运行。静态版同样支持 `dlopen` 扩展（扩展 ABI 用函数指针表，`.so` 不依赖宿主符号）。
- **bionic 产物**（`*-bionic`）用 Android NDK 编译，动态链接 bionic libc、静态链接 libc++ 与静态 OpenSSL，专为 Termux / Android 准备。glibc 版在 Android 上无论静态还是动态都会以 `SIGSYS` 崩溃。
- x86-64 原生版默认动态链接，扩展可用。

**Android/bionic 平台限制**：bionic 明确**不支持 System V 信号量**（`semget` / `semop` / `semctl_getval` / `semctl_setval` / `semctl_cmd`），也不支持 System V 消息队列（`msgget` / `msgsnd` / `msgrcv` / `msgctl` / `msg_stat`）、System V 共享内存（`shmget` / `shmat` / `shmctl_rm`）及 `ftok_key`，另外 bionic 无 POSIX mqueue（`mq_*`）与 `shm_open`（`shm_create` / `shm_attach` / `shm_open_fd` / `shm_unlink`）。这些函数仍保留在 `fiso` 导出面中，调用时抛出 `OSError` 并指明平台不支持；`pipe` / `epoll` / `poll` / `flock` / 信号 / Unix domain socket / POSIX 命名信号量（`sem_open` 等）/`shm_map_fd` 均可用。`openssl` 与 `socket`（含 TLS）在 bionic 上完整内嵌，详见 [STDLIB 平台差异](docs/api/STDLIB.md#平台差异androidbionic)。

本地生成：静态 glibc 用 `make STATIC=1`（交叉目标 `make STATIC=1 arm64`）；bionic 需先按 `scripts/build-android-openssl.sh` 交叉编译静态 OpenSSL 并指定前缀，例如 `make ANDROID_NDK=/path/to/ndk BIONIC_OPENSSL_DIR=/path/to/openssl-android-arm64 arm64-bionic`（CI 会自动下载并缓存 NDK r27c 与静态 OpenSSL）。如需关闭内嵌原生库，可显式 `make BUILTIN_NATIVE=0`。

交叉编译目标见 Makefile（`make arm` / `make arm64` / `make x86-32` / `make arm-bionic` / `make arm64-bionic`）。

## 项目结构

```
x-lang/
├── Makefile               # 构建脚本：src/*.cpp → build/<target>/ → xen；含交叉编译目标
├── .github/workflows/     # CI：六平台构建（glibc + bionic）+ 测试门禁 + 发布 latest release
├── x.install.sh           # 一键安装脚本（Gitee/镜像/官方 + sha256 + 可选 docs）
├── scripts/update.sh      # 开发者更新脚本：git pull + 下载匹配 CPU 的最新构建
├── src/
│   ├── common.h           # 基础定义、错误类型、工具函数
│   ├── lexer.{h,cpp}      # 词法分析
│   ├── parser.{h,cpp}     # 递归下降语法分析
│   ├── ast.{h,cpp}        # AST 节点体系、Visitor、JSON dump
│   ├── compiler.{h,cpp}   # 作用域分析、闭包分析、代码生成、优化
│   ├── ir.{h,cpp}         # 指令集、IR 数据结构、序列化、反汇编
│   ├── value.h            # 运行时值表示（tagged union + 控制流哨兵）
│   ├── obj.{h,cpp}        # 对象模型、内建类型方法、隐藏类、字典/全局表
│   ├── vm.{h,cpp}         # 虚拟机主循环、调用链、异常传播、模块、生成器
│   ├── jit.{h,cpp}        # JIT 引擎框架、SLJIT 翻译层、慢速路径助手
│   ├── jit_sljit.cpp      # 唯一后端：SLJIT Assembler 实现（全平台）
│   ├── alloc.cpp          # 小对象分配器（mmap 区域 + 尺寸类空闲链表）
│   ├── builtins.cpp       # 内置函数与基础内置模块
│   ├── stdlib.cpp         # 满血标准库模块（json/hashlib/pathlib/…）
│   ├── pegmod.cpp         # peg 模块：PEG/解析组合子 + 带位置 GenericNode
│   ├── quotemod.cpp       # quote 模块：准引用 Fragment / template / hygienic 重写
│   ├── cordismod.cpp      # cordis 模块：插件框架（服务/事件/注入/fork/dispose）
│   ├── utilmod.cpp        # util 模块：SPI ServiceLoader
│   ├── proxymod.cpp       # proxy 模块：子类代理 / 动态代理 / AOP
│   ├── buildgraphmod.cpp  # buildgraph / incremental 模块：增量构建 DAG 与账本
│   ├── sourcemapmod.cpp   # sourcemap 模块：Source Map v3 生成与位置解码
│   ├── sampler.cpp        # LAX_SAMPLE=1 的采样剖析器
│   ├── cli_text.h         # xen 统一用法表（CLI 命令 / 语法 / 内置函数 / 模块符号 / 原生函数签名）
│   ├── cli_style.h        # CLI 颜色输出规则（NO_COLOR / 非 TTY 自动降级）
│   ├── usage.{h,cpp}      # 运行时用法查询入口（参数错误提示复用用法表，不硬编码）
│   ├── native_builtins.cpp # 内嵌原生库注册（fiso / socket / openssl，仅位置参数）
│   ├── builtin_usage_table.h # 内置函数/类型/模块符号签名表（gen_usage_table.py 生成，供 xen help 展开）
│   ├── native_usage_table.h # 原生函数签名表（由 x.skills 生成，供 xen help 展开）
│   ├── native/            # 内嵌原生库实现（fiso / socket / openssl，含 bionic 条件编译）
│   ├── ext_api.cpp        # 扩展 ABI（C 接口 + dlopen + 全局指令注册）
│   ├── abi.h              # 对外暴露的扩展头文件
│   ├── pkg.{h,cpp}        # 包机制：清单 / .xe 容器 / _x_ 缓存 / C++ 扩展编译
│   ├── sqlmod.cpp         # sql 模块（SQLite）与 registry 模块（注册表）
│   └── main.cpp           # xen CLI（run/ast/build/init/pack/install/update/cmd/help 等）
├── third_party/sljit/     # vendored SLJIT（BSD-2-Clause，四架构 JIT 后端）
├── third_party/nlohmann/  # vendored nlohmann/json（MIT）
├── third_party/xhash/     # 自写哈希与编码单文件库（MIT）
├── third_party/sqlite/    # vendored SQLite amalgamation（公有领域，sql 模块）
├── crosstool/             # crosstool-NG 交叉工具链构建脚本与说明
├── tests/                 # .x 测试脚本、C++ 单元测试、包机制端到端脚本
├── bench/                 # 性能基准（11 项 + 与 CPython 的对照驱动）
├── extensions/demo.cpp    # C++ 扩展示例（mathx 模块）
├── docs/                  # 文档中心
│   ├── FEATURES.md        # 特性总览
│   ├── ARCHITECTURE.md    # 架构文档
│   ├── PERF.md            # 性能记录与 CPython 对照
│   ├── CONTRIBUTING.md    # 贡献者文档
│   ├── api/               # API 接口文档（只描述接口与用法）
│   └── Achieve/           # API 实现文档（具体设计与实现）
└── build/                 # 编译产物，按 target 分目录（native / arm / arm64 / x86-32）
```

## 文档

| 文档                               | 说明              |
| -------------------------------- | --------------- |
| [在线文档](https://rxlang.github.io/docs/) | 官网文档浏览器：目录树 + 搜索 + 代码高亮 |
| [常见问题](https://rxlang.github.io/fqa/)  | 安装 / 语言 / 包机制 / 性能等问答 |
| [文档中心](docs/README.md)           | 文档导航与阅读路线       |
| [特性总览](docs/FEATURES.md)         | 语言与运行时能力全景      |
| [架构文档](docs/ARCHITECTURE.md)     | 编译管线、执行引擎、模块关系  |
| [性能记录](docs/PERF.md)             | 基准数据、优化落地、与 CPython 对照 |
| [API 总览](docs/api/README.md)     | 全部对外接口索引        |
| [包机制](docs/api/PACKAGES.md)      | 清单、import 2、`.xe` 容器、安装与解析顺序 |
| [实现文档总览](docs/Achieve/README.md) | 各模块的具体实现说明      |
| [贡献者文档](docs/CONTRIBUTING.md)    | 构建、测试、开发约定与扩展指南 |

**文档改动的官网同步**：`docs/` 下的 `.md` 改动 push 到 `master` 后，
`.github/workflows/sync-docs.yml` 会自动把文档镜像到官网仓库
`rxlang/rxlang.github.io` 的 `src/content/docs/`，并触发官网重新部署。
该 workflow 需要在本仓库配置一个 secret `WORK_BOT`——一个对官网仓库有
写权限的 classic PAT（repo scope）；未配置时自动跳过，不影响主仓库 CI。
也可手动同步：`sh scripts/sync-docs.sh ../rxlang-site`。

## 测试

```bash
make test        # 完整测试：单元 + 功能 + 包机制端到端 + JIT/解释器三模式一致性
make test-unit   # 仅 C++ 单元测试
make test-asan   # ASAN + UBSan 内存/未定义行为检测
make test-san    # TSAN 线程安全检测（需重新编译）
make arm / arm64 / x86-32   # 交叉编译（见下方"交叉编译"）
make crosstool   # 用 crosstool-NG 构建交叉工具链（见 crosstool/README.md）
```

单独运行某个 `.x` 脚本：

```bash
./build/native/xen run tests/new_features.x      # 新特性
./build/native/xen run tests/advanced_features.x # 高级特性
./build/native/xen run tests/full_test.x         # 综合测试
./build/native/xen run tests/regression.x        # 可靠性回归（并发/类型/JIT）
./build/native/xen run tests/smoke.x             # 全语法冒烟测试
./build/native/xen run tests/language_core.x      # 语言核心（字面量/运算符/控制流/函数）
./build/native/xen run tests/patterns_features.x  # 模式匹配（match/switch/类模式）
./build/native/xen run tests/oop_types.x          # 面向对象与类型系统
./build/native/xen run tests/stdlib_api.x         # 标准库 API 覆盖
./build/native/xen run tests/concurrency_api.x    # 并发（协程/goroutine/通道/defer/Lock）
./build/native/xen run tests/exceptions.x        # 异常（try/except/else/finally/raise）
./build/native/xen run tests/del.x                # 删除语句（del 名字/属性/下标）
./build/native/xen run tests/genexpr.x            # 生成器表达式（惰性/短路/作用域）
./build/native/xen run tests/module_name.x        # 模块自省（__name__ / __file__）
./build/native/xen run tests/bytearray.x          # 字节数组（bytearray/bytes）
./build/native/xen run tests/random_module.x      # random 模块
./build/native/xen run tests/comprehensive.x      # 综合覆盖
./build/native/xen run tests/fixes.x              # 历轮修复的回归
./build/native/xen run tests/sql_registry.x       # SQL API + 注册表 API
./build/native/xen run tests/incdec_and_friends.x # ++/--、re 命名组、csv.read、Counter 自增、chan 迭代
./build/native/xen run tests/attributes.x         # 属性装饰器与轻量元表（__attrs__ 等）
./build/native/xen run tests/hygienic_macros.x    # AST 卫生宏（gensym 重命名 / 递归拒绝 / 深度上限）
./build/native/xen run tests/methods_extend.x     # extend 扩展方法与 UFCS 方法槽
./build/native/xen run tests/context_keywords.x   # macro / extend 语句起始上下文关键字
./build/native/xen run tests/expansion_conflicts.x # 宏 / extend / 元表统一冲突诊断（含 tests/conflicts 夹具）
./build/native/xen run tests/expr_forms.x         # 块表达式 / 后缀 unless/until / 管道 |>
./build/native/xen run tests/properties.x         # Swift 计算属性 / 观察器 / 下标 / 包装器
./build/native/xen run tests/delegation.x         # by 类委托与 UFCS
./build/native/xen run tests/typeclasses.x        # Functor / Applicative / Monad 类型类
./build/native/xen run tests/reactive_app.x       # Vue 响应式原语 app 模块与模板
./build/native/xen run tests/extension_newtype.x  # extension 扩展块 / 名义新类型 / 函数类型注解
./build/native/xen run tests/closure_layer.x      # 收口层（re 偏移/os.path/pop/导出面）
./build/native/xen run tests/syntax_wishes.x      # 语法层（?. / ?? / 展开 / 循环 else / 动态类）
./build/native/xen run tests/pkgmodel/main.x      # 包模型（相对 import/目录包/命名空间/__all__）
./build/native/xen run tests/peg_parser.x         # PEG 组合子 / 通用节点 / 可插拔 grammar
./build/native/xen run tests/quote_codegen.x      # 准引用 / hygienic codegen
./build/native/xen run tests/dynamic_proxy.x      # 子类代理 / 动态代理 / AOP
./build/native/xen run tests/spi_loader.x         # SPI ServiceLoader
./build/native/xen run tests/cordis.x             # Cordis 插件框架与组合用例
./build/native/xen run tests/buildgraph.x         # 增量构建 DAG / 账本 / 指纹
./build/native/xen run tests/sourcemap.x          # Source Map v3 生成与解码

sh tests/pkg_e2e.sh                                # 包机制端到端（15 项）
```

以上 `.x` 脚本全部纳入 `make test`：既跑运行时通过性（输出 `PASSED` 标记），也跑
JIT / 解释器 / 强制预热三种模式的一致性比对。`tests/pkg_e2e.sh` 覆盖
`xen init` → `xen pack build` → `xen install` → `from m import …` → `_x_/` 缓存命中 →
`xen build` 项目整包（无 `X_HOME` 独立运行）→ `x.json` scripts 派发 → `xen cmd`
注册/派发/移除 的完整链路。

性能基准（`bench/`，与 CPython 对照的方法与数据见 [性能记录](docs/PERF.md)）：

```bash
bench/run.sh                        # xen 自身的 6 项基准
bench/compare_py.sh                 # 11 项，xen JIT / xen 解释器 / CPython 三方交替
ROUNDS=9 bench/compare_py.sh        # 更多轮次
PY=/path/to/python3.12 bench/compare_py.sh   # 换 Python 版本
```

## 交叉编译

项目使用内嵌的 [SLJIT](https://github.com/zherczeg/sljit) 作为唯一 JIT 后端，一套代码覆盖 x86-64 / x86-32 / arm64 / arm32。native 之外可通过 Makefile 目标切换：

```bash
make arm        # 输出 build/arm/xen       （arm-linux-gnueabihf-g++）
make arm64      # 输出 build/arm64/xen     （aarch64-linux-gnu-g++）
make x86-32     # 输出 build/x86-32/xen    （i686-linux-gnu-g++）
make crosstool  # 用 crosstool-NG 构建上述工具链（默认镜像源）
```

交叉工具链可用系统包直接安装，也可由 `make crosstool` 通过 crosstool-NG 构建。详见 [crosstool/README.md](crosstool/README.md)。32 位目标（arm / x86-32）同样启用 JIT：通过寄存器重映射与 8 字节安全搬运实现，标量运算回退 C 助手；含函数调用的函数回退解释器以保证正确性。Windows 平台暂不支持。

## 许可

本项目使用 [MIT License](LICENSE)；内嵌的 SLJIT 使用 BSD-2-Clause（见 `third_party/sljit/LICENSE`）。

## 并发速览

```python
t = go worker(10)      # go 返回 Task 句柄，可等待
t.join()               # 等待完成并取返回值

ch = make(chan int, 4) # 带缓冲通道
ch <- 42
v = <-ch

lock = Lock()          # 保护跨线程共享的可变状态
lock.acquire()
# ... 修改共享数据 ...
lock.release()
```
