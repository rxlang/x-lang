# 命令行接口

`xen` 是 x 语言的统一 CLI（运行 + 包管理，xenon 氙；类似 npm + node 合体）。发行版只含这一个可执行文件（`x.install.sh` 会同时注册 `x` 短别名）。一般用法：

```bash
xen <command> [options] [arguments]
```

不带参数或输入 `xen help` / `xen -h` 会打印简要命令列表（分页，共 5 页）。`xen help -p <n>` 翻到第 n 页；`xen help <key>` 查看详细用法——key 覆盖 CLI 命令、语言语法（`match` / `macro` / `extend` / `attr` / `conflict`）、内置函数与类型（`print` / `len` / `str.upper` / `Exception`）、模块符号（`os.getcwd` / `system.popen` / `app.ref`）、原生函数（`fiso.read` / `openssl.hash`）；`xen help -l [关键词]` 列出用法表全部条目（如 `xen help -l fiso`、`xen help -l print`）。全部 1089 条签名集中在 `src/cli_text.h` + `src/builtin_usage_table.h` + `src/native_usage_table.h` 的同一张表里（内置函数/类型/内建类型方法/45 个模块符号由 `scripts/gen_usage_table.py` 从 docs 生成并经运行时枚举交叉校验），运行时参数错误的用法串也来自该表，逻辑代码不硬编码。颜色规则见 `src/cli_style.h`：错误/编译错误为红色、警告黄色、提示青色、进度暗色、成功绿勾，运行时错误的异常名/行号/插入符也着色；非 TTY 或设置 `NO_COLOR` / `TERM=dumb` 时自动关闭颜色（无颜色下输出与旧版逐字节一致，不影响脚本解析）。

## 命令总览

| 命令 | 作用 |
|------|------|
| `xen help [-p <n> \| -l [关键词] \| <key>]` | 查看分页命令表 / 条目详情 / 关键词检索（统一用法表；`xen help help` 自身也有条目） |
| `xen run <file.x\|脚本名> [args...]` | 编译并运行脚本（VM + JIT）；支持项目入口与 x.json scripts |
| `xen ast <file.x> [--disasm]` | 输出 AST（JSON）或 IR 反汇编 |
| `xen build <file.x\|.> [-o out] [--ext e.cpp]` | 打包为独立可执行文件；项目目录可整包（含内嵌依赖与注册表种子） |
| `xen init <name> [--module\|--mod\|--cpp]` | 创建应用项目 / 模块 / 纯 C++ 扩展项目脚手架 |
| `xen pack [build] [path] [-o out.xe] [--targets ...] [-m Makefile]` | 构建模块并打包为 `.xe`，支持多平台交叉编译与自定义 Makefile（`--makefile` 同义） |
| `xen install [file.xe] [--local]` | 安装 `.xe`；无参数则解析 `x.json` / `x.mod.json` 的 `deps` 从 registry 安装并生成 `x.lock.json` |
| `xen add @scope/name[@ver] [--local]` | 从 registry 下载并安装包（GitHub 源自动走镜像） |
| `xen list [--local]`（别名 `ls`） | 列出本地已安装的包 |
| `xen remove @scope/name [--local] [--cache]`（别名 `uninstall`/`rm`） | 卸载本地包并清理源缓存 |
| `xen search <关键词>` | 搜索 registry 中的包 |
| `xen info @scope/name [@ver]` | 查看包 / 版本详情 |
| `xen publish [dir] [--to github,gitee] [--ci\|--local] [--force\|--republish] [--url U] [--scope S] [--repo O/R] [--xe PATH]` | 打包并发 release + 提交 registry |
| `xen unpublish @scope/name [@ver]` | 从 registry 删除版本 / 整包（需二次确认） |
| `xen update` | 更新 x 语言到最新 release（Gitee 镜像 / 官方 / 镜像前缀 + sha256） |
| `xen cmd list\|register <name> <so>\|remove <name>` | 管理全局注册指令（C++ 扩展与 `xen_cmd` 脚本指令同表） |
| `xen version` | 打印版本、构建 commit 与支持的 JIT 平台 |

内置命令未命中时的动态派发顺序：**x.json `scripts`**（npm 式脚本，`.x` 直跑 / 其余 `sh -c`）→ **全局注册指令**（`xen cmd register` 注册的 C++ 扩展，dlopen 调 `lax_cmd_main`；或脚本里的 `xen_cmd` 语句注册的脚本指令）。

## 1. `xen run`

```bash
xen run <file.x> [--ext <so>] [--no-opt] [--no-jit | --jit] [--jit-threshold N] [--trace] [--] [args...]
xen run - [args...]             # 从 stdin 读取脚本源码（管道 / 重定向）
xen run <目录>                  # 读该目录 x.json / x.mod.json 的 entry
xen run                         # 等价于 xen run .（当前项目入口）
xen run <脚本名> [args...]      # 命中当前项目 x.json 的 scripts
```

**参数**

| 参数 | 说明 |
|------|------|
| `<file.x>` / `<目录>` / `-` | 要运行的脚本路径、项目目录或 stdin（`-`）；传目录时读该目录清单的 `entry`；省略时用当前目录清单的 `entry`（两者都没有则报错，退出码 2） |
| `--ext <so>` | 加载 C/C++ 扩展动态库，可多次指定；等价于脚本中的 `import` 前置注册 |
| `--no-opt` | 关闭编译优化 |
| `--no-jit` | 禁用 JIT，纯解释执行 |
| `--jit` | 强制启用 JIT（默认启用） |
| `--trace` | 打开执行跟踪，打印指令级信息到 stderr |
| `--jit-threshold N` | 设置 JIT 热点阈值（默认 `8`；`1` 表示首次调用即编译，用于测试） |
| `--` | 之后的全部参数作为程序参数，不再解析为选项 |
| `args...` | 传给程序的参数，脚本内可通过 `from sys import argv` 访问 |

**标准输入（`-`）**：传 `-` 时从 stdin 读全部脚本源码并实时编译执行（不经缓存）。支持管道（`echo 'print(42)' | xen run -`）与重定向（`xen run - < script.x`）。脚本内 `sys.argv[0]` 为 `<stdin>`。stdin 为空时报错退出码 2。

**行为**

1. 编译目标文件（含其 `import` 的文件模块）为 `IRProgram`（当前 IR v6，序列化格式见 [IR 实现](../Achieve/IR.md)）；stdin 源码走 `compileSource`（不走缓存）；
2. 读取当前项目 `x.json` 的 `registry` 段焊入 `registrySeed`（项目级注册表首开播种）；
3. 加载 `--ext` 指定的扩展与脚本中内嵌的扩展；
4. 由 VM 执行主模块；`import` 未命中内置模块时按「内嵌包 → 项目源码 → 项目 `.x/module/` → 全局 `$X_HOME/module/`」解析包。

**缓存**：编译产物缓存在源码旁的 `_x_/<entry>.e`（格式 `XECCH` + 源码指纹 + IR 字节）。入口及其依赖的路径/mtime/size 全命中才复用，否则重编译。删除 `_x_` 目录即强制重编。stdin 源码不走缓存。

**示例**

```bash
xen run tests/full_test.x
xen run app.x --port 8080          # --port 作为程序参数传入
xen run app.x --ext ./mathx.so     # 加载扩展
xen run hello                      # 项目 x.json scripts["hello"]
echo 'print(42)' | xen run -       # 从管道执行
xen run - < script.x               # 从重定向执行
```

## 2. `xen ast`

```bash
xen ast <file.x> [--disasm]
```

**参数**

| 参数 | 说明 |
|------|------|
| `--disasm` | 输出 IR 反汇编而非 AST |

**行为**

- 默认模式：对源码做词法与语法分析，输出 AST 的 JSON 表示（含节点类名、行号、字段）。
- `--disasm` 模式：完整编译为 IR，输出人类可读的字节码清单（常量/名字/函数/类数量、每个函数的指令序列、跳转目标与异常表），每条指令末尾附 `; L行:列-行:列` 源码范围（与运行时错误定位、sourcemap 共用同一份 IR 位置表）。
- 编译错误打印文件名/行/列与源码行插入符；运行时错误回溯同样定位到列与表达式范围（单字符显示 `^`，多字符显示 `^~~~`）。

**示例**

```bash
xen ast tests/smoke.x
xen ast tests/smoke.x --disasm
```

输出示例（反汇编）：

```text
; lax IR disassembly — hello.x
; constants: 3, names: 3, funcs: 2, classes: 0

func[0] <module> (params=0, locals=0, cells=0, free=0, module)
     0: MAKE_FUNCTION func=1 defaults=0 free=0    ; L1:1-6:13
     9: STORE_GLOBAL fib (0)    ; L1:1-6:13
```

## 3. `xen build`

```bash
xen build <file.x> [-o <out>] [--ext <e.cpp>] [--no-opt] [--] [args...]
xen build . [-o <out>]          # 项目模式：x.json 入口 + 依赖内嵌
```

**参数**

| 参数 | 说明 |
|------|------|
| `<file.x>` 或 `.` | 入口脚本，或项目目录（读 `x.json`） |
| `-o <out>` | 输出路径；默认去掉 `.x` 后缀 |
| `--ext <e.cpp\|prebuilt.so>` | 把 C/C++ 扩展源码按当前目标平台编译为 `.so` 并内嵌，或直接内嵌已编译的 `.so`；单文件模式与项目模式均可多次指定 |
| `--no-opt` | 关闭编译优化 |

**行为**

1. 编译脚本（项目模式下含依赖）为 IR；
2. 项目模式下把 `dependencies` 对应包的 `export.e` 字节焊入 `embeddedPkgs`，把 `registry` 段焊入 `registrySeed` —— 产物在无 `~/.x` 的机器上也可独立运行；
3. 对每个 `--ext`，用与当前 xen 目标平台匹配的 C++ 编译器生成 `.so`，写入 IR 的扩展表；
4. 读取 xen 自身二进制，依次写入「自身 + IR + `LAXTRAIL` 魔数 + IR 长度」，设置可执行权限。

产物可直接运行，启动时检测自身尾部 `LAXTRAIL` 标记，反序列化 IR 并执行，无需安装 xen 或保留源码。

**示例**

```bash
xen build hello.x -o hello
./hello

xen build app.x --ext extensions/demo.cpp -o app   # 单文件模式内嵌 mathx 模块（.cpp 源码）
xen build app.x --ext mathx.so -o app              # 内嵌预编译扩展 .so
xen build . -o myapp                               # 项目整包（依赖内嵌）
```

## 4. `xen init`

```bash
xen init <name>              # 应用项目：src/main.x + x.json + x.lock.json
xen init <name> --module     # 模块：x.mod.json + x.lock.json + src/main.x + src/export.x + .c++/ + .github/workflows/publish.yml
xen init <name> --cpp        # 纯 C++ 扩展：x.mod.json (native:true,cpp:true) + .c++/<name>.cpp + publish.yml
```

应用清单 `x.json` 支持 npm 式自定义指令：

```json
{
  "name": "abc", "version": "0.1.0", "entry": "src/main.x",
  "scripts": { "hello": "src/main.x", "build": "xen build ." },
  "dependencies": { "demo": "1.0.0" },
  "registry": { "keys": ["app/config"] }
}
```

`xen <脚本名>` 直接触发 `scripts` 里的命令。模块清单 `x.mod.json` 声明 `export`（导出入口，默认 `src/export.x`）、`cxx`（C++ 扩展产物）、`deps`。纯 `.x` 模块可删除 `.c++/` 目录。模块脚手架还会生成 `.github/workflows/publish.yml`：push tag `v<版本>` 时自动 `xen pack build . --targets ...` 全平台打包并 `xen publish --ci`。

字段 `native: true` 表示**原生包**：API 全由 `c++/<arch>/*.so` 提供，`xen pack` 不生成 `export.e`；安装后 `import` 会自动加载 `.so`，无需 `--ext`。再加 `cpp: true` 即**纯 C++ 项目**：无 `export.x` 与 `.x` 入口，写普通 C++ 函数，`xen pack` 用 ABI 2 自动扫描导出（详见 [EXTENSION.md §7](EXTENSION.md)、[PACKAGES.md §3](PACKAGES.md)）。

## 5. `xen pack build`

```bash
xen pack build . [-o out.xe] [--targets x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic] [--no-opt]
```

| 参数 | 说明 |
|------|------|
| `build` | 动作关键字，可省略（`xen pack .` 等价） |
| `[path]` | 模块目录，默认 `.`（须有 `x.mod.json`） |
| `-o <out.xe>` | 输出路径，默认 `<模块名>.xe` |
| `--targets ...` | 逗号分隔的目标平台，支持 `x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic`；未指定则只编当前平台 |
| `-m <Makefile>` / `--makefile` | 纯 C++ 项目用自定义 Makefile 编译（优先于清单 `makefile` 字段）；变量约定见 [EXTENSION.md §8](EXTENSION.md) |
| `--no-opt` | 关闭编译优化 |

把模块整合为 `.xe` 自定义二进制容器（**非 zip**）：

```text
XEPKG\0\0\0 | u32 version | manifest JSON | 文件段（path|arch|kind|data）
```

- `export.x` 以严格导出模式编译为 `export.e`（导出面名字+种类：FUNC/CLASS/IFACE/BOX/CONST；重名直接编译报错）；
- 入口编译为 `module/<名>.e`；
- C++ 扩展自动扫描 `.c++/*.cpp`（编译）与 `<arch>/*.so`（直接打包），按 arch 标记（ANY/x86_64/x86/aarch64/armv7/aarch64-bionic/armv7-bionic）；
- 交叉编译 `i686/aarch64/armv7` 需对应交叉 g++；`*-bionic`（Android/Termux）需设置 `ANDROID_NDK` 指向 NDK 根目录。

## 6. `xen install`

```bash
xen install <file.xe> [--local]   # 安装指定 .xe
xen install [--local]             # 无参数：解析清单 deps，逐个从 registry 安装并生成 x.lock.json
```

- 无参数时读取当前目录 `x.json` / `x.mod.json` 的 `dependencies` / `deps`（键支持 `name`、`scope/name`、`@scope/name[@ver]`，值以数字开头视为精确版本，其余取 latest），逐个调用 `xen add` 安装并刷新 `x.lock.json`；
- 只解出**当前平台**的 C++ 产物；包内有 C++ 段但缺当前平台 `.so` 时报错；
- 装到「安装目录/.x/module/示例/」：`module/*.e`、`c++/<arch>/*.so`、`meta.json`、`export.e`；
- 默认全局（`~/.x/module/`，`$X_HOME` 可覆盖），`--local` 装项目 `.x/module/`；
- 在项目目录内执行时，把本次安装记录进该项目的 `x.lock.json`
  （`lockfileVersion` + `packages{version, integrity}`，`integrity` 为整个 `.xe` 的 sha256）。
  在项目外执行只装包，不产生锁文件。

安装后全局可 `import`：

```python
from demo import hello, VERSION
```

import 2 精确导入命名冲突直接报错：`export.x` 内重名报「导出名冲突」，与当前作用域已有名字冲突报「导入名冲突」。

## 7. `xen add`

```bash
xen add @scope/name[@ver] [--local]
```

从 registry 查询包元信息并下载 `.xe`，校验 sha256 后复用 `xen install` 落地（默认全局，`--local` 装项目 `./.x`）。未指定版本时取服务端 `versions` 列表最后一项（latest）。GitHub 下载源自动套 `XEN_MIRRORS` 镜像前缀，镜像全失败再回退原站；`source_hash` 命中本地源缓存且 sha256 相符时跳过下载。成功后写入 `.xgit` 历史。

下载在 TTY 下显示进度（百分比进度条 / 已下载与总大小 / 速度 / 剩余时间，未知总大小时显示转圈 + 已下载字节 + 速度），非 TTY 不输出以免污染日志；`XEN_PROGRESS=0` 或 `XEN_NO_PROGRESS=1` 可关闭。下载途中按 Ctrl+C 立即取消（不继续切镜像/下载器），删除未完成的临时文件并以退出码 130 结束；再按一次 Ctrl+C 才强制杀进程。

```bash
xen add @demo/hello
xen add @demo/hello@1.2.0 --local
```

## 8. `xen search`

```bash
xen search <关键词>
```

请求 registry `/v1/search?q=...&limit=50`，列出包名、最新版本与描述；多个词用空格连接。

```bash
xen search json yaml
```

## 9. `xen info`

```bash
xen info @scope/name [@ver]
```

不带版本时打印描述、license、tags、repository 与全部版本；带版本时打印 sha256、size、deps 与下载源列表。版本也可写在包说明里（`@scope/name@ver`）。

```bash
xen info @demo/hello
xen info @demo/hello 1.2.0
```

## 10. `xen publish`

```bash
xen publish [dir] [--to github,gitee] [--ci|--local] [--force|--republish] [--url U] [--scope S] [--repo O/R] [--xe PATH]
```

把模块打包成 `.xe`、发到 GitHub/Gitee release，并向 registry 提交版本元信息（需 `XEN_REGISTRY_TOKEN`）。要点：

- 包必须是模块（`x.mod.json`）；`scope` 可取清单 `scope`、`repository` 的 owner 或 `--scope`；
- `--to` 为逗号分隔的 `github` / `gitee`（默认 `github`），每个目标需对应的 `XEN_GITHUB_TOKEN` / `XEN_GITEE_TOKEN`；
- `--force` 与 `--republish` 互斥：前者只回填非二进制字段，后者重发 release 并更新 registry；`--ci` 与 `--local` 互斥，`--ci` 从 `GITHUB_REPOSITORY` / `GITHUB_REF`（去 `v` 的 tag）推断仓库与版本，须与清单版本一致；
- `--url U` 只提交元信息、从第三方 URL 下载计算摘要；`--xe PATH` 复用已打包产物（CI 里先 `xen pack build . --targets ...`）；
- 清单可选字段 `description` / `license` / `repository` / `tags` / `categories` / `scope` / `publish.targets`；`publish.README.md` 作为展示页文本（最大 200KB）。`categories` 为多分类数组，随发布一并提交。

```bash
xen publish . --to github,gitee
xen publish --ci --xe demo-1.2.0.xe
```

## 11. `xen unpublish`

```bash
xen unpublish @scope/name [@ver]
```

需 `XEN_REGISTRY_TOKEN`（绑定 scope）。二次确认后从 registry 删除指定版本；不带版本则删除整包。服务端写 24h 墓碑，不可立即重发。

```bash
xen unpublish @demo/hello@1.2.0
```

## 12. `xen update`

```bash
xen update            # 源顺序与 x.install.sh 一致
```

按下面的顺序回退下载与本机匹配的 `xen-linux-<arch>.tar.gz`，**SHA256 校验通过后**原地替换自身：

| 顺序 | 源 | 覆盖方式 |
|------|----|----------|
| 1 | Gitee 国内镜像 `https://gitee.com/gitrtcn/x-lang/releases/download/latest/` | `XEN_GITEE_BASE`（整体地址）/ `XEN_GITEE_REPO`（仓库名）；`XEN_NO_GITEE=1` 跳过 |
| 2 | 镜像前缀 + 官方 URL | `XEN_MIRRORS="https://ghfast.top/ ..."` |
| 3 | GitHub 官方 release | — |

`.sha256` 也按同一顺序回退获取（官方不可达时不会放弃校验）；校验不通过视为该源失败、继续下一个。
Termux / Android 自动选 `*-bionic` 构建（glibc 二进制会被 bionic seccomp 以 SIGSYS 杀掉）。

下载过程在 TTY 下显示进度条（百分比 / 已下载与总大小 / 速度 / 剩余时间，未知大小显示转圈 + 字节数 + 速度）；`XEN_PROGRESS=0` / `XEN_NO_PROGRESS=1` 关闭，非 TTY 自动静默。下载中按 Ctrl+C 会**立即取消当前下载并清理临时目录**（不再尝试后续镜像），退出码 130；再按一次 Ctrl+C 强制结束进程。

## 13. `xen cmd`（全局指令）

```bash
xen cmd register <name> <so>   # 注册 C++ 扩展：复制 .so 到 ~/.x/cmds/ 并写 ~/.x/cmds.json
xen cmd list                   # 列出全部注册指令
xen cmd info <name>            # 查看单条（名称 / 类型 / 说明 / 路径）
xen cmd remove <name>          # 移除
xen <name> [args...]           # 派发
```

两种注册方式共用同一张表（`$X_HOME/cmds.json`）：

| 来源 | 注册方式 | 表里的内容 |
|------|----------|-----------|
| C++ 扩展 | `xen cmd register <name> <so>`（或扩展运行期 `lax_register_command`） | `kind=so` + `so` 路径 |
| x-lang 脚本 | 脚本里的 `xen_cmd` 语句 | `kind=script` + `script` 绝对路径 + `func` 函数名 |

派发时按 `kind` 分两路：

- `so`：dlopen → `lax_set_api` → `lax_extension_register` → `lax_cmd_main`
- `script`：重新运行该脚本，脚本里的 `xen_cmd` 语句把指令体交给 VM，模块体跑完后回调；此时 `__name__` 是指令名（不是 `"__main__"`，避免顶层 `if __name__ == "__main__"` 入口重复执行），指令体拿到 `args`（指令名之后的参数）与 `sys.argv`

脚本侧的写法与语义见 [语言文档](LANGUAGE.md#47-注册全局指令xen_cmd)，x 侧的管理接口见内置 `cmd` 模块（[语言文档](LANGUAGE.md#83-全局指令管理cmd-模块)）。派发时返回进程退出码。

## 14. `xen version`

```text
xen 1.0.0 (x-lang)
构建: 926e1da (2026-12-10T12:14:36Z)
VM + JIT (x86-64/x86-32/arm64/arm32)
```

第二行是编译时注入的源码 commit 与 UTC 构建时间（`make` 从 `git rev-parse` 取），用来快速判断「跑的是不是最新代码」：改完源码忘了 `make`、或者 `build/native/xen` 与 `~/.local/bin/xen` 不是同一个文件时，这一行会立刻暴露。

## 15. `xen list`

```bash
xen list [--local]     # 别名 ls
```

列出本地已安装的包（每行 `@scope/name`、版本、描述，取安装时的 `meta.json`）；`--local` 读项目 `.x/module/`，缺省读全局 `$X_HOME/module/`。

## 16. `xen remove`

```bash
xen remove @scope/name [@ver] [--local] [--cache]   # 别名 uninstall / rm
```

卸载本地包并清理 registry 源缓存（下载的 `.xe`）；`--local` 卸载项目 `.x/module/` 的包（默认全局），`--cache` 只清下载缓存、不删已安装模块。只影响本地，不调用 registry 删除（远端用 `xen unpublish`）。

## 17. `xen help`

`xen help` 自身登记在第 1 页用法表中：

```bash
xen help                      # 第 1 页：运行与编译
xen help -p <n>               # 翻页（1~5）
xen help <key>                # 条目详情：命令 / 语法 / 内置函数 / 类型方法 / 模块.函数
                              # （如 macro、extend、attr、conflict、print、str.upper、os.getcwd、system.popen）
xen help -l [关键词]           # 列出用法表条目（缺省全部）
```

全部条目集中在 `src/cli_text.h` + `src/builtin_usage_table.h` + `src/native_usage_table.h`（builtin 表由 `scripts/gen_usage_table.py` 生成）；未知 key 或 `-l` 无匹配时以退出码 2 结束。别名 `xen --help` / `xen -h`。

## 环境变量

| 变量 | 作用 |
|------|------|
| `X_HOME` | xen 全局安装目录（默认 `~/.x`）：`module/`（包）、`cache/`（registry 源缓存）、`cmds/` 与 `cmds.json`（全局指令） |
| `XEN_MIRRORS` | GitHub 下载镜像前缀列表（空格分隔），`xen add` 与 `xen update` 共用 |
| `XEN_PROGRESS` | 下载进度显示开关：`1` 强制显示（非 TTY 也输出 `\r` 进度行，便于测试/重定向观察），`0` 关闭；默认仅 TTY 显示 |
| `XEN_NO_PROGRESS=1` | 关闭下载进度显示（等价 `XEN_PROGRESS=0`） |
| `XEN_REGISTRY_URL` | registry API 地址（默认 `https://api.rtcnnavext.de5.net`）；`XEN_REGISTRY` 为兼容旧别名（`xen add` 仍读它） |
| `XEN_REGISTRY_TOKEN` | `xen publish` / `xen unpublish` 鉴权，绑定 scope |
| `XEN_GITHUB_TOKEN` | `xen publish --to github` 发 release |
| `XEN_GITEE_TOKEN` | `xen publish --to gitee` 发 release |
| `ANDROID_NDK` | `xen pack --targets aarch64-bionic/armv7-bionic` 交叉编译所需的 NDK 根目录 |
| `XEN_GITEE_REPO` / `XEN_GITEE_BASE` | `xen update` 的 Gitee 镜像仓库 / 基址（默认 `gitrtcn/x-lang`） |
| `XEN_NO_GITEE=1` | `xen update` 跳过 Gitee 源 |
| `LAX_JIT_TRACE=1` | 打印 JIT 函数调用跟踪（参数列表） |
| `LAX_JIT_STATS=1` | 打印哪些函数编译成功/失败及原因（编译期一次性输出） |
| `LAX_JIT_DUMP=1` | 打印每个函数的 `maxStack`、生成代码长度、未绑定标签等 |
| `LAX_JIT_DENY=OP_XXX,OP_YYY` | 让指定指令不进 JIT，用于二分定位「JIT 与解释器结果不一致」 |
| `LAX_SAMPLE=1` | 1ms 一次 `SIGPROF` 采 PC，退出时按符号聚合打印自身时间占比 |
| `LAX_PROF=1` | 按函数统计解释执行的指令数与指令频次（JIT 帧不计） |

## 退出码

| 码 | 含义 |
|----|------|
| 0 | 成功 |
| 1 | 编译错误、运行时错误或扩展加载失败 |
| 2 | 命令行用法错误（未知命令、目录下找不到 `x.json`/`x.mod.json`、缺少文件参数） |
| 130 | 下载过程中被 Ctrl+C 取消（`128 + SIGINT`），已清理临时文件 |

## 实现说明

命令行的具体处理逻辑见 [打包与扩展实现](../Achieve/PACKAGING.md)。
