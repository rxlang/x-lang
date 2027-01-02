// cli_text.h - xen 统一用法数据表
//
// CLI 命令、语言语法、内置模块符号与原生函数参数签名全部集中在这一张表里；
// 逻辑代码（main.cpp / 运行时错误提示）只负责按 key 查表渲染，不硬编码用法字符串。
// 每个条目含：key、单行用法、一句话简介、所属页、详细说明。
//   · page >= 1：CLI 分页帮助（help 默认第 1 页，help -p <n> 翻页）；
//   · page == 0：语言语法 / 模块符号 / 原生函数，`xen help <key>` 可查详细用法，
//     同时在参数错误时由 usageOf(key) 返回准确的参数说明。
#pragma once
#include <cstddef>
#include <string>
#include "native_usage_table.h"
#include "builtin_usage_table.h"

namespace clitext {

struct Item {
    const char* cmd;     // 命令名
    const char* usage;   // 单行用法（错误提示 / 简要列表复用）
    const char* brief;   // 一句话简介
    int page;            // 所属页（1-based）
    const char* detail;  // 详细说明（help <命令> 输出）
};

struct Page {
    int no;
    const char* title;
};

// 页目录：前 4 页按主题列命令，第 5 页为通用选项 / 环境变量 / 包机制。
inline const Page PAGES[] = {
    {1, "运行与编译"},
    {2, "项目与包管理"},
    {3, "Registry 包仓库"},
    {4, "系统与扩展"},
    {5, "通用选项与环境变量"},
};
inline const std::size_t PAGE_COUNT = sizeof(PAGES) / sizeof(PAGES[0]);

inline const Item ITEMS[] = {
    // ---- 第 1 页：运行与编译 ----
    {
        "help",
        "xen help [-p <n> | -l [关键词] | <命令|语法|模块.函数>]",
        "查看分页命令表 / 条目详情 / 关键词检索",
        1,
        R"HELP(xen help — 帮助与统一用法表

用法:
  xen help                       第 1 页：运行与编译
  xen help -p <n>                翻到第 n 页（1~5：运行与编译 / 项目与包管理 /
                                 Registry 仓库 / 系统与扩展 / 通用选项与环境变量）
  xen help <key>                 查看条目详情：CLI 命令、语言语法（如 if / macro /
                                 extend / ufcs / attr / conflict）、内置函数与类型
                                 （print / len / str.upper）、模块函数
                                 （os.getcwd / system.popen）、原生函数（fiso.read）
  xen help -l [关键词]           按关键词列出用法表全部条目（缺省列出全部）

说明: 全部 CLI 命令、语言语法、内置函数 / 类型 / 异常类、标准库与能力层模块符号、
内建类型方法、原生函数签名集中在同一张表
（src/cli_text.h + src/builtin_usage_table.h + src/native_usage_table.h），
运行时参数错误的用法串也取自该表。builtin_usage_table.h 由 scripts/gen_usage_table.py
从 docs/api/{BUILTINS,TYPES,STDLIB}.md 生成并经运行时枚举交叉校验。
别名: xen --help / xen -h；不带参数运行 xen 输出第 1 页并以退出码 2 结束；
未知 key 输出错误并以退出码 2 结束。)HELP"
    },
    {
        "run",
        "xen run [file.x|-|脚本名] [--ext so] [--no-opt] [--no-jit|--jit] [--jit-threshold N] [--trace] [--] [args...]",
        "编译并运行脚本（VM + JIT）；- 从 stdin 读脚本",
        1,
        R"HELP(xen run — 编译并运行

用法:
  xen run <file.x> [--ext so] [--no-opt] [--no-jit|--jit] [--jit-threshold N] [--trace] [--] [args...]
  xen run - [args...]            从 stdin 读取脚本源码（管道 / 重定向）
  xen run <目录>                 读该目录 x.json / x.mod.json 的 entry
  xen run                        等价于 xen run .（当前项目入口）
  xen run <脚本名> [args...]     命中当前项目 x.json 的 scripts

参数:
  <file.x> / <目录> / -  脚本路径、项目目录或 stdin；省略用当前目录清单 entry
  --ext <so>         加载 C/C++ 扩展动态库，可多次指定
  --no-opt           关闭编译优化
  --no-jit           禁用 JIT，纯解释执行（--jit 强制开启，默认开启）
  --jit-threshold N  热点阈值，默认 8；1 = 首次调用即编译（测试用）
  --trace            执行跟踪，指令级信息打印到 stderr
  --                 之后的全部参数作为程序参数，不再当选项解析

标准输入: 传 `-` 时从 stdin 读全部脚本源码（不经缓存，每次实时编译）。
脚本内 `import sys` 后 `sys.stdin` / `sys.stdout` / `sys.stderr` 是
标准流的 file 对象（read / readline / readlines / write / isatty / closed）。
`input()` 从 stdin 读一行；纯 EOF 抛 EOFError，管道无尾换行返回已读内容。

行为: 编译目标（含其 import 的模块）为 IR v4；读项目 x.json 的 registry 段
焊入项目注册表种子；加载扩展；VM 执行。import 解析顺序：内置模块 → 内嵌包
→ 项目源码 → 项目 .x/module/ → 全局 $X_HOME/module/。

缓存: 编译产物存源码旁 _x_/<entry>.e（格式 XECCH + 源码指纹 + IR），入口及
依赖的路径/mtime/size 全命中才复用；删除 _x_/ 强制重编。stdin 源码不走缓存。

示例:
  xen run tests/full_test.x
  xen run app.x --port 8080       # --port 作为程序参数传入
  xen run app.x --ext ./mathx.so
  xen run hello                   # 项目 scripts["hello"]
  echo 'print(42)' | xen run -    # 从管道执行
  xen run - < script.x            # 从重定向执行)HELP"
    },
    {
        "ast",
        "xen ast <file.x> [--disasm]",
        "输出 AST（JSON）或 IR 反汇编",
        1,
        R"HELP(xen ast — 查看 AST / IR

用法:
  xen ast <file.x> [--disasm]

参数:
  --disasm   输出 IR 反汇编而非 AST

行为: 默认对源码做词法与语法分析，输出 AST 的 JSON（含节点类名、行号、字段）；
--disasm 模式完整编译为 IR，输出字节码清单（常量/名字/函数/类数量与指令序列）。

示例:
  xen ast tests/smoke.x
  xen ast tests/smoke.x --disasm)HELP"
    },
    {
        "build",
        "xen build [file.x|.] [-o out] [--ext e.cpp] [--no-opt]",
        "打包为独立可执行文件",
        1,
        R"HELP(xen build — 打包为独立可执行文件

用法:
  xen build <file.x> [-o <out>] [--ext <e.cpp>] [--no-opt] [--] [args...]
  xen build . [-o <out>]          项目模式：x.json 入口 + 依赖内嵌

参数:
  <file.x> 或 .   入口脚本，或项目目录（读 x.json）
  -o <out>        输出路径；默认去掉 .x 后缀
  --ext <e.cpp|e.so>  把 C/C++ 扩展源码编译为 .so 并内嵌，或直接内嵌预编译 .so；可多次指定
  --no-opt        关闭编译优化

行为: 编译为 IR 后读取 xen 自身二进制，写入「自身 + IR + LAXTRAIL 魔数 + IR 长度」，
设可执行权限。项目模式把 dependencies 对应包的 export.e 焊入 embeddedPkgs、把
registry 段焊入 registrySeed —— 产物在无 ~/.x 的机器上也能独立运行。

示例:
  xen build app.x -o app
  xen build . -o myapp
  xen build app.x --ext mathx.cpp -o app)HELP"
    },

    // ---- 第 2 页：项目与包管理 ----
    {
        "init",
        "xen init <name> [--module|--mod|--cpp]",
        "创建项目 / 模块 / 纯 C++ 脚手架",
        2,
        R"HELP(xen init — 创建项目、模块或纯 C++ 扩展脚手架

用法:
  xen init <name> [--module|--mod|--cpp]

参数:
  --module / --mod   模块脚手架（x.mod.json + export.x + .c++/）
  --cpp / -cpp       纯 C++ 扩展（x.mod.json native:true,cpp:true；写普通函数自动导出）
  无选项             应用项目（x.json + src/main.x）

生成: 应用项目含 x.json、src/main.x；模块额外含 export.x、.c++/、publish.yml；
纯 C++ 项目含 .c++/<name>.cpp 与 publish.yml（push tag v* 自动 pack 并 publish）。

示例:
  xen init hello
  xen init mylib --module
  xen init mylib --cpp)HELP"
    },
    {
        "pack",
        "xen pack [build] [path] [-o out.xe] [--targets arch,...] [-m Makefile] [--no-opt]",
        "构建模块并打包为 .xe",
        2,
        R"HELP(xen pack — 构建模块并打包为 .xe

用法:
  xen pack [build] [path] [-o out.xe] [--targets x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic] [-m Makefile] [--no-opt] [--local]

参数:
  path            模块目录（含 x.mod.json），默认当前目录；build 是兼容关键字
  -o <out.xe>     输出包，默认 <模块名>.xe
  --targets ...   目标平台列表；省略则沿用当前平台。纯 .x 平台无关，C++ 扩展需
                  各平台 .so（x86 走交叉 g++，bionic 走 Android NDK）
  --single-platform[=<arch>]  只打一个平台的小 .xe（默认当前平台；=<arch> 可指定，
                  如 --single-platform=armv7-bionic），供 registry 按平台分发；
                  配合 publish --urls-json 让客户端只下自己平台，大幅减少下载
  -m / --makefile 纯 C++ 项目 / native 原生包用自定义 Makefile（优先于清单
                  makefile 字段）；Makefile 接收 CXX/CXXFLAGS/OUT/ABI_DIR/SRC 变量
  --no-opt        关闭编译优化
  --local         兼容选项（保留）

产物: export.x → export.e、src/*.x → module/*.e、C++ 扩展按 arch 编为 c++/<arch>/*.so，
写入 integrity sha256。纯 C++ 项目（cpp:true）无 .x 产物，自动扫描函数并导出。

示例:
  xen pack build . -o mylib.xe
  xen pack . --targets x86_64,aarch64 -o mylib.xe
  xen pack build . -m .c++/mylib/Makefile -o mylib.xe)HELP"
    },
    {
        "install",
        "xen install [file.xe] [--local]",
        "安装 .xe；无参数则解析 deps 安装并生成 x.lock.json",
        2,
        R"HELP(xen install — 安装包 / 解析项目依赖

用法:
  xen install [file.xe] [--local]
  xen install                无参数：解析 x.json / x.mod.json 的 deps，逐个从
                             registry 安装并生成 x.lock.json

参数:
  <file.xe>   要安装的包；省略则从项目清单解析依赖
  --local     安装到项目本地 .x/module/（默认全局 $X_HOME/module/）

行为: 按 arch 选择扩展，校验 integrity；安装后追加一条 .xgit 本地版本历史。

示例:
  xen install ./mylib.xe
  xen install --local
  xen install)HELP"
    },
    {
        "add",
        "xen add @scope/name[@ver] [--local]",
        "从 registry 下载并安装包",
        2,
        R"HELP(xen add — 从 registry 安装包

用法:
  xen add @scope/name[@version] [--local]

参数:
  @scope/name[@ver]  包名，可带版本；省略版本取 latest
  --local            安装到项目本地 .x/module/（默认全局）

行为: 经 registry API 查元信息，从 GitHub / Gitee release 下载 .xe（GitHub 源
自动走 XEN_MIRRORS 镜像），校验 sha256，记录 .xgit 历史。registry API 地址取
XEN_REGISTRY_URL（兼容旧变量 XEN_REGISTRY）。下载在 TTY 下显示进度条，Ctrl+C
取消下载并清理临时文件，退出码 130（再按一次强制结束）；XEN_PROGRESS=0 可关闭。

示例:
  xen add @rxlang/yaml
  xen add @rxlang/yaml@1.2.3 --local)HELP"
    },
    {
        "list",
        "xen list [--local]  （别名 ls）",
        "列出本地已安装的包",
        2,
        R"HELP(xen list — 列出本地已安装的包

用法:
  xen list [--local]
  xen ls

参数:
  --local   列出项目本地 .x/module/（默认全局 $X_HOME/module）

输出: 每行显示 @scope/name、版本、描述（取安装时的 meta.json）。)HELP"
    },
    {
        "remove",
        "xen remove @scope/name [--local] [--cache]  （别名 uninstall/rm）",
        "卸载本地包并清理源缓存",
        2,
        R"HELP(xen remove — 卸载本地包

用法:
  xen remove @scope/name [@ver] [--local] [--cache]
  xen uninstall @scope/name

参数:
  --local   卸载项目本地 .x/module/ 的包（默认全局）
  --cache   只清下载缓存，不删已安装模块

行为: 删除模块目录与 registry 源缓存（下载的 .xe），记录 .xgit 历史。
只影响本地，不调用 registry 删除（远端删除用 xen unpublish）。

示例:
  xen remove @rxlang/vapor
  xen remove @rxlang/vapor --cache)HELP"
    },

    // ---- 第 3 页：Registry ----
    {
        "search",
        "xen search <关键词>",
        "搜索 registry 中的包",
        3,
        R"HELP(xen search — 搜索 registry 包

用法:
  xen search <关键词>

示例:
  xen search yaml
  xen search json)HELP"
    },
    {
        "info",
        "xen info @scope/name [@ver]",
        "查看包 / 版本详情",
        3,
        R"HELP(xen info — 查看包 / 版本详情

用法:
  xen info @scope/name [@version]

示例:
  xen info @rxlang/yaml
  xen info @rxlang/yaml 1.2.3)HELP"
    },
    {
        "publish",
        "xen publish [dir] [--to github,gitee] [--ci|--local] [--force|--republish] [--url U] [--urls-json <json>] [--scope S] [--repo O/R] [--xe PATH]",
        "打包并发 release + 提交 registry",
        3,
        R"HELP(xen publish — 发布包（发 release + 提交 registry）

用法:
  xen publish [dir] [--to github,gitee] [--ci|--local] [--force|--republish]
              [--url U] [--urls-json '<json>'] [--scope S] [--repo O/R] [--xe PATH]

参数:
  dir                 模块目录，默认当前目录
  --to github,gitee   发布目标平台，可逗号分隔多个
  --ci                CI 模式：用已存在的 --xe 发 release（CI 内 pack 后调用）
  --local             本地模式（默认）：本地 pack 并发 release
  --force             覆盖已存在的同版本
  --republish         重新发布（墓碑 24h 冷却期内会被拒）
  --url / --scope / --repo / --xe  手动指定 release URL / scope / O/R / 已打包 .xe
  --urls-json '<json>' 分平台发布：[{"platform":"armv7-bionic","url":"...","sha256":"...","size":N},...]
                       每项一个单平台 .xe；add 只下当前平台那个（大幅减少下载）。

鉴权: XEN_REGISTRY_TOKEN（提交 registry，绑定 scope）、XEN_GITHUB_TOKEN /
XEN_GITEE_TOKEN（发对应平台 release）。CI 环境自动读取 GITHUB_REPOSITORY / tag。

说明: registry 包不得与内置模块 sql / json / registry 同名。

示例:
  xen publish . --to github,gitee
  xen publish --ci --xe mylib.xe)HELP"
    },
    {
        "unpublish",
        "xen unpublish @scope/name [@ver]",
        "从 registry 删除版本 / 整包（需二次确认）",
        3,
        R"HELP(xen unpublish — 从 registry 删除版本 / 整包

用法:
  xen unpublish @scope/name [@version]

说明: 省略版本删除整包；操作需二次确认。删除写入墓碑，24h 冷却期内不可重发。
鉴权用 XEN_REGISTRY_TOKEN（token 所属 scope 须匹配）。

示例:
  xen unpublish @rxlang/yaml 1.2.3
  xen unpublish @alice/foo)HELP"
    },

    // ---- 第 4 页：系统与扩展 ----
    {
        "update",
        "xen update",
        "更新 x 语言到最新 release",
        4,
        R"HELP(xen update — 更新 xen 自身到最新 release

用法:
  xen update

行为: 优先走 Gitee 镜像，其次官方源；XEN_MIRRORS 可指定 GitHub 下载镜像前缀；
下载后校验 sha256 再替换。下载在 TTY 下显示进度条（已下载/总大小/百分比/速度/
剩余时间），可用 XEN_PROGRESS=0 关闭或 XEN_NO_PROGRESS=1 关闭；Ctrl+C 会立即
取消下载、删除临时文件并以退出码 130 结束（不会继续尝试下一个镜像），再按一次
Ctrl+C 强制结束进程。相关变量：XEN_GITEE_REPO / XEN_GITEE_BASE / XEN_NO_GITEE。)HELP"
    },
    {
        "cmd",
        "xen cmd list|info <name>|register <name> <so>|remove <name>",
        "管理全局注册指令（C++ 扩展 / xen_cmd 脚本指令）",
        4,
        R"HELP(xen cmd — 管理全局注册指令

用法:
  xen cmd list
  xen cmd info <name>
  xen cmd register <name> <so>
  xen cmd remove <name>

说明: 注册的指令存入 $X_HOME/cmds.json，之后可直接 xen <name> 调用。
两种来源共用一张表：C++ 扩展（xen cmd register，或脚本里的 xen_cmd 语句）。

示例:
  xen cmd register hello ./hello.so
  xen cmd list
  xen cmd info hello
  xen cmd remove hello)HELP"
    },
    {
        "version",
        "xen version",
        "打印版本、构建 commit 与 JIT 平台",
        4,
        R"HELP(xen version — 版本信息

用法:
  xen version（也可用 xen --version / xen -V）

输出: xen 版本号、x 语言标识、构建 commit / 日期（若构建时注入）、
以及支持的 JIT 平台（x86-64 / x86-32 / arm64 / arm32）。)HELP"
    },

    // ---- page 0：语言语法 / 内置模块符号（xen help <key> 查询，运行时参数错误同源复用） ----
    {
        "native",
        "fiso / socket / openssl：仅位置参数；可选参数从前往后连续传；超时返回 None",
        "三个内置原生库的统一调用约定",
        0,
        R"HELP(内置原生库统一约定：fiso / socket / openssl

1. 仅位置参数：不支持关键字参数；要传第 N 个可选参数，必须把它前面的可选参数按位置传齐。
   例：socket.http_request("GET", url, {}, "", 30000) —— 不能写成 timeout_ms=30000。
2. 超时语义：timeout_ms 默认 -1 表示无限等待；非负超时到期时，读取/接收/等待类接口统一返回 None。
   例外：fiso.read 的 EOF 返回空 bytes（bytearray 长度为 0），以此区分超时与 EOF。
3. 二进制数据：返回值为 bytes（运行时类型 bytearray），可用 .decode() 转 str；
   decode / encode 均幂等，hashlib 与 openssl.hash 对 bytearray 取原始字节。
4. 句柄：所有 fd / mqd / shm / sem / stream / ssl 句柄都是 int，用完须显式 close。
5. 异常：系统调用失败抛 OSError（含 errno）；参数错误抛 TypeError / ValueError。

查询单个函数签名：xen help <模块.函数>，例如 xen help openssl.hash、xen help fiso.read。
完整签名表见 skills/10-native-libs/SKILL.md 与 docs/api/STDLIB.md。)HELP"
    },
    {
        "system.popen",
        "system.popen(cmd[, mode=\"r\"[, data=None]]) -> str | int",
        "执行 shell 命令并读取 stdout（mode=\"w\" 时写入 stdin 并返回退出码）",
        0,
        R"HELP(system.popen — 执行 shell 命令

用法:
  system.popen(cmd[, mode="r"[, data=None]])

参数（仅位置参数）:
  cmd    要交给 /bin/sh -c 执行的命令字符串（必填）
  mode   "r"（默认）：读取命令 stdout，返回 str；"w"：把 data 写入命令 stdin，关闭后返回退出码 int
  data   mode="w" 时写入 stdin 的字符串或字节数据；mode="r" 时忽略

错误用法:
  system.popen()                       → TypeError: 用法 system.popen(cmd[, mode="r"[, data=None]])
  system.popen(cmd="echo hi")          → TypeError: system.popen 仅接受位置参数
  system.popen("echo hi", "x")         → ValueError: mode 仅支持 "r" / "w"

示例:
  out = system.popen("uname -s")       # "Linux"
  code = system.popen("cat > /tmp/a.txt", "w", "hello\n")

别名: os.popen 与 system.popen 等价。
注意: 命令经 shell 解释，勿直接拼接不受信任的输入。)HELP"
    },
    {
        "system.system",
        "system.system(cmd) -> int",
        "经 shell 执行命令并返回退出码（0 成功）；os.system 等价",
        0,
        R"HELP(system.system — 执行 shell 命令并返回退出码

用法:
  system.system(cmd) -> int
  os.system(cmd) -> int          # 同一函数的别名

参数（仅位置参数）:
  cmd    要交给 /bin/sh -c 执行的命令字符串（必填，非空）

返回:
  退出码 int：进程正常结束返回其退出码（0 表示成功）；
  被信号终止返回 128+信号值；无法启动返回 -1。

错误用法:
  system.system()              → TypeError: 用法 system.system(cmd) -> int
  system.system(cmd="echo hi") → TypeError: system.system 仅接受位置参数
  system.system("")            → ValueError: system.system 的 cmd 不能为空

示例:
  if os.system("true") == 0:
      print("ok")
  code = system.system("exit 3")    # 3

另见: system.popen 可读取命令输出 / 写入 stdin。
注意: 命令经 shell 解释，勿直接拼接不受信任的输入。)HELP"
    },
    {
        "os.system",
        "os.system(cmd) -> int",
        "system.system 的别名：执行 shell 命令并返回退出码",
        0,
        R"HELP(os.system — 执行 shell 命令并返回退出码

用法:
  os.system(cmd) -> int

等价于 system.system(cmd)：经 /bin/sh -c 执行命令，返回退出码 int（0 成功）。
详见 xen help system.system。若需读取命令 stdout，用 system.popen / os.popen。)HELP"
    },
    {
        "openssl.hash",
        "openssl.hash(data, alg=\"sha256\") -> str",
        "计算十六进制摘要；第一参是数据，第二参才是算法名",
        0,
        R"HELP(openssl.hash — 计算摘要

用法:
  openssl.hash(data, alg="sha256") -> str      小写十六进制摘要
  openssl.hash_bytes(data, alg="sha256") -> bytes  原始摘要字节

参数（仅位置参数）:
  data  输入数据（str / bytearray / bytes，按原始字节处理）
  alg   摘要算法名，默认 "sha256"；支持 md5 / sha1 / sha256 / sha512 及 OpenSSL 名称

常见错误:
  写成 openssl.hash("sha256", data) 会把算法名当成待摘要数据、把数据当成算法名，
  触发「未知摘要算法: ...」。正确顺序是 (data, algo)：openssl.hash(data, "sha256")。

示例:
  openssl.hash("hello")                 # 2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824
  openssl.hash("hello", "sha512"))HELP"
    },
    {
        "sourcemap",
        "SourceMap / Builder：行列 1-based；emit_line 之后 line() 指向下一行",
        "Source Map v3 生成器的行列口径与常见偏差",
        0,
        R"HELP(sourcemap — 行列口径与 emit_line 注意事项

1. 行列 API 均为 1-based（与 AST 节点、运行时错误同口径）；add_mapping0 使用 0-based。
2. emit_line / emit_node / mark 在「发射前」的当前位置打映射；emit_line 追加 '\n' 后，
   line() / col() 立即推进到下一行行首。因此：
     line = b.line()          # 先取发射前的行号
     b.emit_line("const x=1;", node)
     b.add_node(line, 1, node)  # 用发射前保存的行号，不要再用 b.line()
   也可使用 b.last_line() / b.last_col() 读取最近一次 emit_line 的发射前位置，
   或直接向 add_node / add_mapping 传 gen_line=-1（gen_col=-1 同理）代表发射前位置。
3. decode_mappings 解回的段里，无名字段的 name 是 None（不是 ""）；
   src_line / src_col 为 -1 表示该段无源码位置。

示例:
  import sourcemap
  b = sourcemap.Builder(source="app.x")
  ln = b.line()
  b.emit_line("let x = 1", {"line": 2, "col": 1})
  b.add_node(ln, 1, {"line": 2, "col": 1})
  segs = sourcemap.decode_mappings(b.encode(), b.sources(), b.names()))HELP"
    },
    {
        "sourcemap.emit_line",
        "emit_line(text=\"\", node=None, source=None, name=None) -> int",
        "输出一行并自动换行；映射打在发射前位置，之后 line() 指向下一行",
        0,
        R"HELP(sourcemap.Builder.emit_line — 输出一行并打映射

用法:
  b.emit_line(text="", node=None, source=None, name=None)

行为:
  · 若给出 node，先在发射前位置 (b.line(), b.col()) 记一条映射，再追加 text + "\n"；
  · 发射后 b.line() 增 1、b.col() 回到 1；
  · 要在这行上补 add_node，请取发射前的行号：先存 ln = b.line()，或用 b.last_line()。

示例:
  ln = b.line()
  b.emit_line("var a = 1;", node)
  b.add_node(ln, 1, node))HELP"
    },
    {
        "sourcemap.add_node",
        "add_node(gen_line, gen_col, node, source=None, name=None)",
        "在指定生成行列处消费 AST / GenericNode / 位置字典打映射",
        0,
        R"HELP(sourcemap.Builder.add_node — 按节点打映射

用法:
  b.add_node(gen_line, gen_col, node, source=None, name=None)
  b.map_node(...)   # 同义

注意:
  gen_line 通常是「发射该行之前」的 b.line()；emit_line 之后 b.line() 已指向下一行，
  直接传 b.line() 会让映射整体偏一行。使用 b.last_line() 或在 emit_line 前保存行号。
  node 须含 line / col（1-based），可选 source / filename / name。map_node 为同义方法。)HELP"
    },
    {
        "sourcemap.decode_mappings",
        "decode_mappings(mappings, sources=[], names=[]) -> list[dict]",
        "把 VLQ mappings 解回 1-based 段列表；无名字段的 name 为 None",
        0,
        R"HELP(sourcemap.decode_mappings — 解码 VLQ mappings

用法:
  sourcemap.decode_mappings(mappings, sources=[], names=[])

返回段字典字段:
  gen_line / gen_col（1-based）、src_line / src_col（1-based，无源位置为 -1）、
  source（无对应源为 None）、name（无名字段为 None，不是 ""）。

示例:
  segs = sourcemap.decode_mappings(b.encode(), b.sources(), b.names())
  assert segs[0]["name"] is None)HELP"
    },
    {
        "if",
        "if cond: ... [elif cond: ...] [else: ...]",
        "条件分支（缩进块）",
        0,
        R"HELP(if / elif / else — 条件分支

用法:
  if cond:
      ...
  elif cond2:
      ...
  else:
      ...

说明: 以冒号开头、缩进确定块；条件按真值规则求值。支持三元表达式 a if cond else b。)HELP"
    },
    {
        "for",
        "for target in iterable: ... [else: ...]",
        "遍历可迭代对象；支持解包、推导式与 else 子句",
        0,
        R"HELP(for — 迭代

用法:
  for x in items:
      ...
  for k, v in pairs:
      ...
  for x in items:
      ...
  else:
      ...          # 循环未被 break 中断时执行

推导式: [expr for x in items if cond]、{k: v for ...}、(expr for ...)。
itertools 的函数返回列表而非惰性迭代器。)HELP"
    },
    {
        "match",
        "match value:\\n    case pattern [if guard]: ...",
        "结构化模式匹配（字面量 / 序列 / 映射 / 类 / 或模式 / 捕获）",
        0,
        R"HELP(match / case — 模式匹配

用法:
  match value:
      case 0:
          ...
      case [a, b]:
          ...
      case {"kind": "add", "left": x, **rest}:
          ...
      case Point(x=0, y=y) if y > 0:
          ...
      case _:
          ...

说明: 支持字面量、变量捕获、通配符 _、序列/映射模式、**rest、类模式与 if 守卫。
switch / case 为历史形态（值相等分派）。)HELP"
    },
    {
        "def",
        "def name(pos[, /][, *args][, kwonly], *args, **kwargs) [-> Type]: ...",
        "函数定义（支持默认值、仅位置 / 仅关键字、注解、装饰器）",
        0,
        R"HELP(def — 函数定义

用法:
  def f(a, b=1, *args, c, d=2, **kwargs):
      return a + b
  def f(a, b, /, c, *, d=1): ...

说明: 仅位置参数用 / 分隔，仅关键字参数用 * 或 *, 分隔；支持闭包、nonlocal、
生成器（yield）、类型注解、装饰器与 defer。内置原生库函数（fiso/socket/openssl）
一律仅位置参数，且可选参数必须从前往后连续传。)HELP"
    },
    {
        "types",
        "T / T[] / T? / A | B / list[T] / list<T> / dict[K, V] / unknown[]",
        "类型注解与泛型写法：数组简写、方括号泛型、联合/可空与运行时检查",
        0,
        R"HELP(types — 类型注解与泛型写法

用法:
  x: int = 42
  frags: Frag[] = []              # 数组简写，等价 list<Frag>
  named: list[Frag] = []          # 方括号泛型，等价 list<Frag>
  loose: unknown[] = []           # 等价 list<unknown>
  grid: dict[str, list[Frag]] = {}
  maybe: Frag? = None             # 可空
  choice: int | string = 1        # 联合

规则:
  · 后缀可叠加：Frag[][] ≡ list<list<Frag>>；(Frag | int)[] ≡ list<Frag | int>。
  · 三种泛型写法 Frag[] / list[Frag] / list<Frag> 等价；注解元数据与错误文案里
    统一规范化为 list<Frag>（dict<K, V> / tuple<A, B> / set<T> 同理）。
  · satisfies / as / instanceof 在运行时检查泛型：list/set 逐元素、dict 逐键值、
    tuple 逐位置；空容器满足任意元素类型。自定义泛型类（如 Box<int>）擦除参数
    按基类检查。
  · unknown 与 any 是顶端类型，任意值均满足；裸 unknown 可直接用于注解，
    type A = unknown 绑定描述串 "unknown"（不再 NameError）。
  · 注解本身不强制写时校验，定位是运行时约束描述（见 xen help def / class）。

示例:
  frags: Frag[] = [Frag("a")]
  assert (frags satisfies Frag[]) == frags
  assert ([1, "x"] satisfies unknown[]) == [1, "x"]
  assert (None satisfies Frag[]?) is None

相关: xen help def / xen help class / xen help concept / xen help attr)HELP"
    },
    {
        "macro",
        "macro name(params): ...",
        "编译期 AST 卫生宏（展开为语句或表达式，无运行时绑定）",
        0,
        R"HELP(macro — 编译期卫生宏

用法:
  macro swap(a, b):
      tmp = a
      a = b
      b = tmp

  macro twice(v):
      return v + v

  swap(x, y)          # 语句宏：按语句序列展开
  twice(twice(3))     # 表达式宏：宏体为单条 return expr 时得 12

规则:
  · 编译期 AST → AST 展开，先于作用域分析；宏自身无运行时绑定（dir() 不可见）。
  · 语句宏按语句序列展开；宏体为单条 return expr 时作为表达式宏。
  · 卫生性: 宏体内新绑定的本地名（赋值、循环变量、内层 def/class）重命名为唯一
    名字，不污染调用点同名变量；形参替换为调用点实参表达式，在调用点作用域求值。
  · 实参个数不符、表达式位置使用语句宏、重复定义、直接/间接递归、展开深度超过
    16，均报 `编译期展开冲突：…` 并定位到行。
  · 不支持循环/条件生成代码，非图灵完备宏系统。

相关: xen help conflict / xen help extend / xen help attr)HELP"
    },
    {
        "class",
        "class Name(Base[, ...]): ...",
        "类与继承（含接口、concept、运算符重载、参数属性）",
        0,
        R"HELP(class — 类定义

用法:
  class Point:
      def __init__(self, x, y):
          self.x, self.y = x, y
  class Child(Base):
      def method(self):
          super().method()

相关: interface / implements（结构化检查）、concept（运行时结构化约束）、
运算符重载（__add__ 等）、参数属性 private/readonly、动态建类 type(name, bases, dict)。)HELP"
    },
    {
        "concept",
        "concept Name:\\n    def method(self, ...): ...",
        "运行时结构化约束；instanceof / __methods__ 自描述",
        0,
        R"HELP(concept — 结构化约束

用法:
  concept Service:
      def handle(self, req): ...

  isinstance(obj, Service)   # 或 obj instanceof Service
  Service.__methods__        # 约束要求的方法名列表

说明: concept 名会注册进所在模块命名空间，可由 dir(mod) / getattr(mod, "Name") 取用。)HELP"
    },
    {
        "attr",
        "@attr(\"name\", value) / @route / @inject / @serialize / @meta",
        "轻量元数据装饰器：写入 __attrs__ / __field_attrs__ / __method_attrs__ 元表",
        0,
        R"HELP(attr — 属性元表（轻量元数据）

用法:
  @route
  def home(req):
      ...

  @attr("method", "GET")
  @attr(url="/home")
  def page(req):
      ...

  class User:
      @serialize(skip=True)
      password: str

  home.__attrs__                      # {"route": True, "method": "GET", ...}
  User.__field_attrs__["password"]    # {"serialize": True, "skip": True}
  User.__method_attrs__["login"]      # 方法元数据（extend 扩展方法一并合并）

规则:
  · @route / @inject / @serialize / @meta 无参写法值为 True；@attr("name", value)
    与 @attr(name=value) 等价，属性参数在定义处求值。
  · 轻量元表而非注解处理器：不进运行时装饰链；实例与绑定方法自动转发到类 /
    函数的元表；其余装饰器仍按原语义在定义时运行时应用。
  · 元表键不得使用 `__x__` 形式的内建特殊名，同一目标上同一键不得重复声明，
    否则报 `编译期展开冲突：…` 并定位到行。

相关: xen help class / xen help extend / xen help conflict)HELP"
    },
    {
        "extend",
        "extend Type:\\n    def method(self, ...): ...",
        "为类或内建类型注册扩展方法（按类型 id 进方法槽）",
        0,
        R"HELP(extend — 扩展方法

用法:
  class Point:
      def __init__(self, x, y):
          self.x = x; self.y = y

  extend Point:
      def norm2(self):
          return self.x * self.x + self.y * self.y

  extend str:
      def shout(self):
          return self + "!"

  p = Point(3, 4)
  p.norm2()             # 25；f = p.norm2; f() 同样得 25（绑定方法）
  "hi".shout()          # "hi!"

规则:
  · 块内只能定义 def 方法；按类型 id 注册进方法槽（内建类型与用户类均支持，
    子类实例继承基类扩展方法），调用按类型 id 命中，不扫字符串。
  · 扩展方法可挂轻量属性装饰器，元数据合并进 Type.__method_attrs__。
  · 同一目标重复注册同名扩展方法，或与已有类方法（含基类）/ 内建方法同名，
    编译期报 `编译期展开冲突：…` 并定位到行，不静默覆盖；编译期无法解析目标
    类型时（如 type() 动态构造的类）运行期拒绝覆盖并抛 `扩展方法冲突`。
  · macro / extend 是语句起始的上下文关键字，可作变量、参数、字段、标签名。

相关: xen help ufcs / xen help attr / xen help conflict)HELP"
    },
    {
        "ufcs",
        "x.f(a, ...) → 方法槽优先，未命中回退 f(x, a, ...)",
        "统一函数调用语法：顶层函数可写成方法调用形式",
        0,
        R"HELP(ufcs — 统一函数调用语法

用法:
  def double(x):
      return x * 2

  3.double()          # 6，等价 double(3)

规则:
  · 模块顶层存在函数 f 时，x.f(a) 在编译期标记（Call.ufcs），不改变普通方法派发。
  · 运行期先查方法槽：类方法 / extend 扩展槽 / 内建方法命中即按方法调用；未命中
    回退为普通调用 f(x, a)，以 x 为首参。
  · 因此 set.add、cordis.Context.plugin 不会被顶层同名函数遮蔽；*args 展开路径
    保持普通方法派发。
  · 编译期脱糖为方法槽查找或普通调用（优先按整数 uid + 类型 id 查表），禁止
    运行时反射扫字符串。

相关: xen help extend)HELP"
    },
    {
        "try",
        "try: ... except [Type [as e]]: ... [else: ...] [finally: ...]",
        "异常捕获与清理",
        0,
        R"HELP(try / except / else / finally — 异常处理

用法:
  try:
      ...
  except OSError as e:
      ...
  except (TypeError, ValueError):
      ...
  else:
      ...            # 无异常时执行
  finally:
      ...            # 总是执行

raise 可抛内置异常类型或自定义异常；未捕获异常打印源码行与回溯。)HELP"
    },
    {
        "with",
        "with expr [as name]: ...",
        "上下文管理器（进入/退出协议）",
        0,
        R"HELP(with — 上下文管理器

用法:
  with open("a.txt") as f:
      data = f.read()
  with lock:
      ...

对象实现 __enter__ / __exit__ 即可；文件对象支持 with，退出时自动关闭。)HELP"
    },
    {
        "defer",
        "defer expr",
        "在当前作用域退出时执行清理（LIFO 顺序）",
        0,
        R"HELP(defer — 作用域退出清理

用法:
  defer close(fd)
  defer (lambda: cleanup())()

说明: 同一作用域内按 LIFO（后注册先执行）触发，即使由异常或 return 退出也会执行。
常用于成对释放 fd、局部变量作用域清理。与 with 的 __exit__ 互补。)HELP"
    },
    {
        "import",
        "import mod[.sub [as alias]] | from mod import name [as alias]",
        "模块与包导入（内置 → 内嵌包 → 项目源码 → 本地/全局模块）",
        0,
        R"HELP(import — 模块导入

用法:
  import os
  import os.path as osp
  from sys import argv
  from . import sibling        # 相对导入

解析顺序: 内置模块 → 内嵌包 → 项目源码 → 项目 .x/module/ → 全局 $X_HOME/module/。
内置模块含 41 个标准库名与三个内嵌原生库 fiso / socket / openssl（无需 xen add）。
os.path 既是子命名空间（os.path.join）也是扁平别名（os.path_join）。)HELP"
    },
    {
        "xen_cmd",
        "xen_cmd \"name\" \"help text\": ...",
        "在脚本中把语句体注册为全局 xen 指令",
        0,
        R"HELP(xen_cmd — 注册全局指令（语言级）

用法:
  xen_cmd "hello" "打印问候":
      print("hello")

行为: xen run 该脚本后写入 $X_HOME/cmds.json，之后可直接 xen hello 调用；
派发时模块的 __name__ 为指令名（不是 "__main__"），不会重复执行 __main__ 保护块。
管理: xen cmd list / info / remove；脚本侧 cmd 模块提供同名查询接口。)HELP"
    },
    {
        "bytes",
        "bytes / bytearray：二进制读写返回 bytearray，str.decode() / .encode() 幂等",
        "字符串与二进制数据的区分",
        0,
        R"HELP(bytes / bytearray — 二进制数据

要点:
  · open(path, "rb").read() 返回 bytearray；open(path, "wb").write() 接受原始字节；
  · socket.http_request 的 body、fiso.read、openssl.hash_bytes 等返回 bytearray；
  · str / bytearray 上 .decode() / .encode() 均为幂等：已是目标类型则原样返回；
  · hashlib / openssl.hash 对 bytearray 取原始字节，不做 repr 化。

示例:
  with open("a.bin", "rb") as f: raw = f.read()
  text = raw.decode()
  with open("b.bin", "wb") as f: f.write(raw))HELP"
    },

    {
        "conflict",
        "编译期展开冲突：<原因>（宏 / extend / 属性元表统一诊断）",
        "三类编译期展开冲突的统一文案、覆盖范围与定位规则",
        0,
        R"HELP(conflict — 编译期展开冲突诊断

统一文案:
  编译期展开冲突：<具体原因>
  定位到出错行；错误位置与普通编译错误一致（源码行 + 插入符）。

覆盖范围:
  · 宏（macro）: 重复定义、实参个数不符、表达式位置使用语句宏、直接/间接递归、
    展开深度超过 16；
  · 扩展方法（extend / UFCS）: 同一目标重复注册同名方法、与已有类方法（含基类）
    或内建类型方法同名；
  · 属性元表（attr）: 元表键使用 __x__ 形式的内建特殊名、同一目标重复声明同一键。

原则: 编译期能判定的冲突一律编译期报错、不静默覆盖；仅 type() 动态构造类等编译期
无法解析目标的场景，由运行期 OP_SET_ATTRS 拒绝覆盖并抛 `扩展方法冲突`。

相关: xen help macro / xen help extend / xen help attr)HELP"
    },
    {
        "unless",
        "unless cond: ... / stmt unless cond",
        "条件否定语句：unless = if not；也可作后缀修饰符",
        0,
        R"HELP(unless / until — 否定条件（Ruby 风格）

用法:
  unless cond:          # = if not cond:
      ...
  else:
      ...
  stmt unless cond      # 后缀形式（Ruby 风格）

  until cond:           # = while not cond:
      ...
  stmt until cond       # 后缀循环

注意: else: 须与对应的 unless:/if: 同列缩进（顶层即顶格 0 空格），
      缩进多一格报「缩进不匹配：期望 0 空格，得到 N 空格」。

示例:
  launch() unless done
  wait() until ready)HELP"
    },
    {
        "pipe",
        "x |> f  /  x |> _.method()  /  x |> _ + 1",
        "管道运算符：左侧值传给右侧（Call 追加为尾参，_ 占位左侧值）",
        0,
        R"HELP(|> — 管道运算符（F#/Elixir 风格）

用法:
  x |> f              # = f(x)（f 是函数名/lambda 等非调用目标时直接调用）
  x |> f(a)           # = f(a, x)（Call 目标：x 追加为最后一个位置参数）
  x |> _.upper()      # _ 占位左侧值（只求值一次）
  x |> _ + 1          # 表达式中的 _ 替换为左侧值

注意: strip/upper 等方法不是全局函数，须用 _ 占位：x |> _.strip() |> _.upper()

示例:
  "  hi " |> _.strip() |> _.upper() # "HI"；写 |> strip |> upper 会 NameError
  nums |> sum                      # = sum(nums)；写 nums |> sum() 会脱糖为 sum()(nums) 而报错
  x |> add(10)                     # = add(10, x)，需 add(x, 10) 时用 x |> (_ + 10))HELP"
    },
    {
        "extension",
        "extension [type] Foo: <方法/计算属性>  /  extension type Name = T",
        "Swift 风格类型扩展块（方法/get/set/subscript）与名义新类型（opaque newtype）",
        0,
        R"HELP(extension / extension type — 类型扩展与新类型

两种形式:
  1. 类型扩展块（重开已有类型补充成员，区别于 extend 的纯方法槽注册）:
       extension Foo:             # 或 extension type Foo:
           def m(self): ...
           area:                  # Swift 计算属性 → __get_area / __set_area
               get: return self.w * self.h
               set(v): self.w = v
           subscript(i): get: return self.data[i]
     方法写入类方法表 cls->methods，计算属性与下标经属性分发生效。
     extension str: ... 也可为内建类型注册方法；同一类型多次扩展时后定义的同名方法覆盖先定义。
     不支持新增存储字段（编译期报错）。与 extend 的区别：extend 只写方法槽且拒绝同名覆盖。

  2. 名义新类型（Scala opaque type / 值类型包装）:
       extension type Meters = float
       m = Meters(6.0)            # m.value / m.unwrap() 取值；Meters(m) 幂等解包
       isinstance(m, Meters)      # True，与普通 float 隔离
       (m + 2).value              # 算术透传底层值并重新包装，比较直接作用于底层值
     与 type X = T（纯类型别名，编译期展开）不同，extension type 生成独立运行时类。
     新类型可继续用 extension 块扩展方法与计算属性。
     边界：一元 - 不走运行时 dunder（用 Meters(-m.value)），str(obj) 不回调 __str__（用 .value）。
     相关: xen help functype / xen help pipe)HELP"
    },
    {
        "functype",
        "(A, B) -> R  /  fn(A, B) -> R  /  Recv.(A, B) -> R",
        "函数类型注解（含 Kotlin 接收者形式）及 satisfies/as/instanceof 运行时检查",
        0,
        R"HELP(functype — 函数类型注解与接收者函数类型

写法（__annotations__ 中规范化为 "(A, B) -> R" / "Recv.(A) -> R"）:
  def f(cb: (int, int) -> int) -> int: ...
  type StrOp = str.(int) -> string        # Kotlin 接收者函数类型：等价于 (str, int) -> string 的参数结构
  type F = fn(int) -> int                  # 显式 fn(...) 前缀；参数标签 name: T 只作可读提示

运行时检查（satisfies / as / instanceof）:
  f satisfies (int, int) -> int   # 检查可调用（Func/BoundMethod/原生函数/__call__ 实例）
                                  # 普通字节码函数按 接收者+参数个数 校验位置参数 arity；
                                  # 默认值、*args/**kwargs 采用宽松检查
                                  # 注意：只校验可调用性与 arity，不校验参数/返回的具体类型
  type F = ((int) -> int) | None  # 可与联合、可空 T? 组合；返回联合类型自动加括号避免歧义

接收者类型的函数值仍是普通函数，调用时把接收者作为首参：f(s, n)。相关: xen help extension / xen help pipe)HELP"
    },
    {
        "app",
        "import class app.*  —  ref / reactive / computed / watch / watch_effect / define_model / create_app / h",
        "Vue 风格响应式原语（语言内核模块）：ref/computed/reactive 状态 + 组件模板渲染",
        0,
        R"HELP(app — Vue 风格响应式原语（语言内核，非标准库包）

导入:
  import class app.*    # 通配导入全部公开符号（跳过 '_'，含 Ref/VNode/App 类）

响应式:
  n = ref(1)                        # 读 n.value 追踪、写触发订阅
  c = reactive({"count": 0})        # 键级追踪，c.count += 1 触发
  d = computed(fn)                  # 惰性计算 + 脏检查级联
  stop = watch(n, lambda nv, ov: ...)  # 只支持 ref/computed；stop() 取消订阅
  stop2 = watch_effect(fn)          # 立即执行并订阅依赖；返回 stop()
  is_ref(n)                         # True

组件与模板:
  def make(): return {"title": ref("start")}   # setup 须为具名函数或 lambda
  app = create_app({"setup": make, "template": "<div>{{ title.value }}</div>",
                    "components": {"MyInput": {"setup": ..., "template": ...}}})
  tree = app.mount("#")             # 渲染挂载，返回根 VNode
  node.fire("input", "changed")     # 同步派发事件并刷新视图
  app.html                          # 当前 HTML

模板: {{ expr }} 插值（ref 需写 .value）、:attr 绑定、@evt 监听（可赋值）、
v-if、v-for="x in xs"、v-bind 对象展开、v-model（原生元素 / 组件 define_model 双向）。
边界: 同节点 v-if 先于 v-for 求值；组件 v-model 需子 setup 调用 define_model()、父目标为 ref/computed；
模板多行串需显式 '+' 拼接；next_tick() 为占位；组件暂无 props。

示例（双向绑定）:
  def make_child():
      m = define_model("")
      return {"m": m}
  def make_parent():
      return {"title": ref("start")}
  app = create_app({"setup": make_parent,
                    "components": {"MyInput": {"setup": make_child,
                        "template": "<input v-model='m' /><span>{{ m.value }}</span>"}},
                    "template": "<div><MyInput v-model='title' /></div>"})
  app.mount("#")
  print(app.html))HELP"
    },
    {
        "when",
        "when x: case v: ... [case _: ...]",
        "块表达式选择（match 别名）：分支必须 case 前缀，取分支末表达式的值",
        0,
        R"HELP(when — 块表达式选择（match 的别名）

用法:
  when <表达式>:
      case <模式>:
          ...
      case _:
          ...

说明: when 是 match 的别名，作为表达式时取所执行分支的最后一个表达式语句的值；
分支必须用 case 前缀，case 模式支持字面量 / 序列 / 映射 / 类 / 或模式 / 捕获。
作为表达式时起始行与分支（case / else）须同列——分支不能续写在上一行尾部。

示例:
  grade = when score:
      case 90:
          "A"
      case 80:
          "B"
      case _:
          "C"

相关: match（语句式模式匹配）、switch（多路分支）。)HELP"
    },
    {
        "while",
        "while cond: ... [else: ...]",
        "条件循环；循环体未被 break 中断时执行 else",
        0,
        R"HELP(while — 条件循环

用法:
  while <条件>:
      ...
  else:
      ...            # 循环未被 break 中断时执行（与 Python 一致）

示例:
  while n > 0:
      n -= 1

相关: for（遍历循环，同样支持 else 与标签 break）。)HELP"
    },
    {
        "switch",
        "switch x: case a[, b]: ... [default: ...]",
        "多路分支语句：case 可列多值，default 兜底",
        0,
        R"HELP(switch — 多路分支（语句式）

用法:
  switch <表达式>:
      case <值>[, <值>...]:
          ...
      default:
          ...

说明: 语句式分支（不是表达式，不返回值）；case 可一次列多个值。
要作为表达式取分支的值，用 when / match 的块表达式形式。

示例:
  switch x:
      case 1:
          print("one")
      case 2, 3:
          print("two or three")
      default:
          print("other"))

相关: when / match（块表达式选择）。)HELP"
    },
    {
        "go",
        "go f(args) -> task",
        "起线程执行调用，返回 task 句柄（join / done）",
        0,
        R"HELP(go — 并发执行

用法:
  task = go <调用>

说明: 在新线程执行该调用（函数 / 方法 / lambda），返回 task 句柄：
  task.join()   等待完成并返回结果；子线程抛出的异常在此重抛
  task.done()   查询是否完成
共享可变状态用 Lock() 保护（acquire / release，可重入）。

示例:
  def work(n):
      print(n)
  t = go work(1)
  t.join()

相关: chan（通道）、select（多路选择）、Lock（互斥锁）。)HELP"
    },
    {
        "chan",
        "make(chan T[, cap]) / ch <- v / <-ch",
        "类型化通道：发送 <- 接收；方法 send/recv/try_send/try_recv/close",
        0,
        R"HELP(chan — 通道

用法:
  ch = make(chan T[, cap])   # cap 缓冲容量，默认 0（无缓冲）
  ch <- v                    # 发送（阻塞）
  v = <-ch                   # 接收（阻塞）

方法（见 xen help chan.send 等）:
  send(v) / recv()           阻塞收发
  try_send(v) / try_recv()   非阻塞：try_recv 空通道返回 False
  close()                    关闭通道；len(ch) 当前排队元素数；可 for 迭代接收

示例:
  ch = make(chan int, 4)
  ch <- 10
  v = <-ch

相关: select（多路选择）、go（并发执行）。)HELP"
    },
    {
        "select",
        "select: case v := <-ch: ... [case ch <- v: ...] [default: ...]",
        "多路通道选择：接收绑定 / 发送 / default 兜底",
        0,
        R"HELP(select — 多路通道选择

用法:
  select:
      case v := <-ch:      # 接收并绑定
          ...
      case <-ch2:          # 接收不绑定
          ...
      case ch3 <- x:       # 发送
          ...
      default:             # 全部就绪通道为空时兜底
          ...

说明: 各分支就绪通道随机择一执行；没有 default 且无就绪时阻塞等待。

相关: chan（通道）、go（并发执行）。)HELP"
    },
    {
        "del",
        "del name / del obj.attr / del d[k] / del lst[i] / del lst[i:j]",
        "删除绑定 / 属性 / 下标 / 切片（可逗号分隔多目标）",
        0,
        R"HELP(del — 删除

用法:
  del name            # 删除全局 / 局部绑定，再读 → NameError / UnboundLocalError
  del obj.field       # 删实例属性 / 模块属性 / 类属性或方法（删不到抛 AttributeError）
  del d["k"]          # 删字典键（键不存在 → KeyError）
  del lst[0]          # 删列表元素（越界 → IndexError）
  del lst[1:3]        # 切片删除（支持步长 del lst[::2]）
  del a, b[0]         # 一次删多个目标，从左到右

说明: 属性删除走 delAttr、下标删除走 delIndex（自定义类型实现 __delitem__ 可支持）；
名字删除作用于全局绑定，局部 del 后该槽位回到未绑定状态；
闭包捕获的局部变量不支持 del（编译期拒绝）。
内建 delattr(obj, "name") 与 del obj.name 完全等价。)HELP"
    },
    {
        "raise",
        "raise Exc(msg) / raise",
        "抛出异常；裸 raise 在 except 内重新抛出当前异常",
        0,
        R"HELP(raise — 抛出异常

用法:
  raise ValueError("坏值")    # 抛出新异常
  raise                       # 裸 raise：重新抛出当前异常（仅限 except 内）
  raise MyError("自定义")     # 自定义异常类实例

说明: 内建异常类（Exception / ValueError / TypeError / OSError 等，见 xen help Exception）
均可 raise / except / isinstance，也可被用户类继承。
运行时错误（除零、越界、缺键、未定义名等）与 raise 走同一条通路，同样可捕获。
异常对象接口：str(e) → 消息、e.type / e.message / e.args、repr(e)。

示例:
  try:
      raise ValueError("坏值")
  except ValueError as e:
      print(e.type, str(e))   # ValueError 坏值

相关: try / except / else / finally（xen help try）。)HELP"
    },
    {
        "assert",
        "assert cond[, msg]",
        "断言：条件为假抛 AssertionError（可捕获）",
        0,
        R"HELP(assert — 断言

用法:
  assert <条件>[, <消息>]

说明: 条件为假时抛 AssertionError（可被 except 捕获），消息可选。
管道表达式后接比较运算符时加括号：assert (x |> f) == y。

示例:
  assert x >= 0, "x must be non-negative"
  assert isinstance(Box(7), Box)

相关: raise（抛出异常）。)HELP"
    },
    {
        "lambda",
        "lambda a, b=2: expr",
        "匿名函数：单表达式体，支持默认值与闭包捕获",
        0,
        R"HELP(lambda — 匿名函数

用法:
  lambda [参数列表]: <表达式>

说明: 体是单个表达式（其值即返回值）；参数支持默认值、仅位置 / 仅关键字与注解，
与 def 的参数规则一致。闭包捕获用 nonlocal（在 def 内）。

示例:
  f = lambda a, b=2: a + b
  list(map(lambda v: v * 2, [1, 2, 3]))   # [2, 4, 6]

相关: def（具名函数）、管道 _ 占位（xen help pipe）。)HELP"
    },
    {
        "from",
        "from <模块> import <符号> [, <符号>...] [as <别名>]",
        "从模块导入指定符号（不加载整个模块命名空间）",
        0,
        R"HELP(from ... import — 从模块导入指定符号

用法:
  from <模块> import <符号> [, <符号>...]
  from <模块> import <符号> as <别名>
  from <模块> import *          # __all__ 控制导出面

说明: 只把列出的符号绑定到当前命名空间；`as` 可重命名避免冲突。
`from *` 取模块 __all__（若无则取全部公开名）。
kind 形式：from <模块> import func <名> / class <名>（可选筛选器）。

示例:
  from math import sin, cos
  from json import dumps as to_json
  from app import func ref, class App

相关: import（整模块导入）、xen help import。)HELP"
    },
    {
        "global",
        "global <名> [, <名>...]",
        "在函数内声明全局变量（写入才需要，纯读不需要）",
        0,
        R"HELP(global — 声明全局变量

用法:
  global <名> [, <名>...]

说明: 在函数内想写模块级变量时，必须先用 global 声明；纯读模块级变量不需要。
声明后函数内对该名的赋值/删除作用于全局。

示例:
  counter = 0
  def bump():
      global counter
      counter += 1

相关: nonlocal（嵌套作用域写外层局部变量）。)HELP"
    },
    {
        "except",
        "except [<异常类> [, <异常类>...]] [as <名>]:",
        "try 块的异常捕获分支（可多类并捕、as 绑定异常对象）",
        0,
        R"HELP(except — 捕获异常

用法:
  try:
      ...
  except <异常类>:
      ...
  except (<异常类A>, <异常类B>) as e:
      ...
  except:          # 捕获一切（不推荐）
      ...

说明: 按继承链匹配（子类异常被父类 except 捕获）；`as e` 把异常对象绑到 e。
多分支按顺序匹配，先命中先执行。配合 else（无异常时）/ finally（总是执行）。

示例:
  try:
      n = int(s)
  except ValueError:
      n = 0
  except Exception as e:
      print("other:", e)

相关: try / finally / raise。)HELP"
    },
    {
        "finally",
        "finally:",
        "无论 try 是否异常都执行的清理块（可与 except 共存）",
        0,
        R"HELP(finally — 清理块

用法:
  try:
      ...
  except <异常类>:
      ...
  finally:
      ...    # 总是执行

说明: finally 在 try 结束后总是执行——无论正常返回、抛异常、还是 return/break/continue
跳出。典型用途：关闭文件、释放锁、恢复状态。可只有 try/finally（不捕获只清理）。

示例:
  f = open("x.txt")
  try:
      data = f.read()
  finally:
      f.close()

相关: try / except / with（上下文管理器自动清理）。)HELP"
    },
    {
        "as",
        "<表达式> as <类型>   |   import <模块> as <别名>   |   except ... as <名>",
        "类型转换（as）/ 导入重命名 / 异常绑定——三处用法共享关键字",
        0,
        R"HELP(as — 类型转换 / 重命名 / 异常绑定

用法（三种）:
  x = 42 as str          # 类型转换：把值转为指定类型（失败抛 TypeError）
  import math as m       # 导入重命名
  except ValueError as e:  # 异常对象绑定

说明:
- 类型转换 `x as T`：改变值的类型；与 satisfies 不同（satisfies 只检查不转换）。
- 转换失败抛 `TypeError: 值 ... 不能断言为类型 ...`。
- `as` 是中缀运算符，必须连写 `左 as 右`，不能拆行。

示例:
  n = "42" as int       # 42
  s = 42 as str         # "42"
  import json as js

相关: satisfies（只检查不转换）。)HELP"
    },
    {
        "in",
        "<值> in <容器>",
        "成员测试：值是否在容器中（list/tuple/dict/str/set）",
        0,
        R"HELP(in — 成员测试

用法:
  <值> in <容器>       → True / False
  <值> not in <容器>   → 取反

说明: 对 list/tuple 按值比较；对 dict 按键测试；对 str 按子串测试。
`in` 是中缀运算符，连写 `左 in 右`。也用于 for 循环遍历可迭代对象。

示例:
  3 in [1, 2, 3]        # True
  "el" in "hello"       # True
  "k" in {"k": 1}       # True
  for x in [1, 2, 3]: print(x)

相关: not in（取反）、is（同一性测试）。)HELP"
    },
    {
        "is",
        "<值> is <值>   |   <值> is not <值>",
        "同一性测试：两个引用是否指向同一对象（非值相等）",
        0,
        R"HELP(is — 同一性测试

用法:
  a is b         → True / False（a 与 b 是同一对象）
  a is not b     → 取反

说明: `is` 比较对象身份（id），不是值。小整数/短字符串可能被缓存复用导致 is 为 True，
但不要依赖——要比较值用 ==。常见于 None 判断：`x is None` / `x is not None`。

示例:
  a = [1, 2]; b = a
  a is b        # True（同一列表）
  a is [1, 2]   # False（不同对象，即使值相等）
  x = None
  x is None     # True

相关: ==（值相等）、in（成员测试）。)HELP"
    },
    {
        "not",
        "not <表达式>   |   <值> not in <容器>",
        "逻辑取反（一元）/ 成员测试取反（not in）",
        0,
        R"HELP(not — 逻辑取反

用法:
  not <表达式>        → bool（取反）
  <值> not in <容器>  → 成员测试取反
  <值> is not <值>    → 同一性测试取反

说明: `not` 是一元前缀运算符，优先级低于比较运算符但高于 and/or。
`not x` 等价于 `x == False`（对 bool）；对其他类型做真值判断后取反。

示例:
  not True      # False
  not []        # True（空列表为假）
  3 not in [1, 2]  # True

相关: and / or（逻辑组合）、is not / not in。)HELP"
    },
    {
        "and",
        "<表达式> and <表达式>",
        "逻辑与（短路：左为 False 则返回左，否则返回右）",
        0,
        R"HELP(and — 逻辑与

用法:
  <表达式> and <表达式>

说明: 短路求值——左操作数为假时直接返回左（不求右），否则返回右的值。
返回的是操作数本身（非强制 bool），可用于取值：`x = a and b`（a 为假时返回 a）。
`and` 是中缀运算符，优先级低于比较、高于 or。

示例:
  True and False    # False
  0 and 5           # 0（左为假，短路返回 0）
  3 and 5           # 5（左为真，返回右）
  x = a and b       # a 为假时 x = a，否则 x = b

相关: or（逻辑或）、not（逻辑取反）。)HELP"
    },
    {
        "or",
        "<表达式> or <表达式>",
        "逻辑或（短路：左为 True 则返回左，否则返回右）",
        0,
        R"HELP(or — 逻辑或

用法:
  <表达式> or <表达式>

说明: 短路求值——左操作数为真时直接返回左（不求右），否则返回右的值。
返回操作数本身，常用于默认值：`name = input_name or "匿名"`。
`or` 是中缀运算符，优先级低于 and。

示例:
  True or False     # True
  0 or 5            # 5（左为假，返回右）
  3 or 5            # 3（左为真，短路返回 3）
  name = given or "默认"  # given 为空/0 时用 "默认"

相关: and（逻辑与）、not（逻辑取反）。)HELP"
    },
    {
        "pass",
        "pass",
        "空语句：占位（空函数体/空分支/空类体）",
        0,
        R"HELP(pass — 空语句

用法:
  pass

说明: 不做任何事。用于语法上需要语句但逻辑上不需要的场合：
- 空函数/空类体（先占位后实现）
- if/try 等分支暂不处理
- 忽略异常：`except ValueError: pass`

示例:
  class TODO:
      pass

  def not_ready():
      pass

  try:
      risky()
  except KnownError:
      pass

相关: ...（省略号，语义同 pass）。)HELP"
    },
    {
        "break",
        "break",
        "跳出最内层循环（for / while）",
        0,
        R"HELP(break — 跳出循环

用法:
  break

说明: 立即终止最内层 for / while 循环，执行循环后的语句。
不能跳出 select/try/函数——只作用于循环。配合 while True: 可写无限循环 + 条件跳出。

示例:
  for x in range(10):
      if x > 5:
          break
      print(x)    # 0 1 2 3 4 5

  while True:
      line = input()
      if line == "q":
          break

相关: continue（跳过本轮）、return（返回函数）。)HELP"
    },
    {
        "continue",
        "continue",
        "跳过本轮循环剩余语句，进入下一轮（for / while）",
        0,
        R"HELP(continue — 跳过本轮循环

用法:
  continue

说明: 跳过当前迭代的剩余语句，直接进入下一轮循环。
for 循环取下一个元素；while 循环重新判断条件（注意避免死循环）。

示例:
  for x in range(10):
      if x % 2 == 0:
          continue    # 跳过偶数
      print(x)        # 1 3 5 7 9

相关: break（跳出循环）、return（返回函数）。)HELP"
    },
    {
        "yield",
        "yield <值>",
        "生成器产出值（函数体含 yield 即为生成器函数）",
        0,
        R"HELP(yield — 生成器产出

用法:
  yield <值>

说明: 函数体含 yield 就变成生成器函数——调用时返回生成器对象（不立即执行）。
每次 next() 执行到 yield 暂停并返回值；再次 next() 从暂停处继续。
for 循环自动迭代生成器。

示例:
  def countdown(n):
      while n > 0:
          yield n
          n -= 1

  for v in countdown(3):
      print(v)    # 3 2 1

相关: iter / next（手动迭代）、for（自动迭代）。)HELP"
    },
    {
        "async",
        "async def <名>(<参数>): ...",
        "声明异步函数（协程体），调用返回协程对象",
        0,
        R"HELP(async — 异步函数

用法:
  async def <名>(<参数>):
      ...

说明: async def 声明异步函数（协程）。调用时不立即执行，返回协程对象；
await 或事件循环驱动执行。x-lang 的异步模型轻量——配合 go / chan / select
的并发原语使用。

示例:
  async def fetch(url):
      return await http_get(url)

相关: await（等待协程完成）、go / chan / select（并发原语）。)HELP"
    },
    {
        "await",
        "await <协程>",
        "等待协程完成并取结果（只能在 async 函数内使用）",
        0,
        R"HELP(await — 等待协程

用法:
  await <协程>

说明: 在 async 函数内等待另一个协程完成并获取其返回值。
只能在 async def 函数体内使用。等待期间可切换执行其他协程。

示例:
  async def main():
      data = await fetch(url)
      return data

相关: async（声明异步函数）、go / chan / select。)HELP"
    },
    {
        "case",
        "case <模式>: ...",
        "match/when 的分支前缀（每个分支必须以 case 开头）",
        0,
        R"HELP(case — 模式匹配分支

用法:
  match <表达式>:
      case <模式1>:
          ...
      case <模式2>:
          ...
      case _:
          ...

说明: match/when 的每个分支必须以 case 前缀。模式支持：
- 字面量：case 1, case "a"
- 序列：case [a, b, *rest]
- 映射：case {"k": v}
- 类：case Box(x)
- 或模式：case 1 | 2
- 捕获：case x（绑定任意值）
- 通配：case _（兜底分支）

示例:
  match cmd:
      case "add":
          do_add()
      case "del":
          do_del()
      case _:
          print("unknown")

相关: match（语句式）、when（表达式式）。)HELP"
    },
    {
        "satisfies",
        "<值> satisfies <类型>",
        "类型检查（不转换）：值是否符合类型，返回原值",
        0,
        R"HELP(satisfies — 类型检查（只检查不转换）

用法:
  <值> satisfies <类型>     → 返回原值（不改变类型）

说明: satisfies 是中缀运算符，连写 `左 satisfies 右`。
检查值是否符合类型描述，通过则返回原值（不转换）；不通过抛 TypeError。
与 as 的区别：as 转换类型，satisfies 只验证。类型可写联合：`x satisfies int | str`。

示例:
  ok = 42 satisfies int        # 42（仍是 int）
  n = "42" satisfies str       # "42"（不转 int）
  def f(x satisfies int) -> int: ...   # 参数注解式检查

相关: as（类型转换）、类型注解。)HELP"
    },
    {
        "until",
        "<语句> until <条件>",
        "后缀循环修饰符：重复执行语句直到条件为真（do-while 变体）",
        0,
        R"HELP(until — 后缀循环修饰符

用法:
  <语句> until <条件>

说明: 后缀修饰符——先执行语句，再判断条件；条件为假则重复执行。
等价于 while True: 语句; if 条件: break（do-while 语义，至少执行一次）。
与 while 后缀（`语句 while 条件`，条件真则重复）互补。

示例:
  i = 0
  i += 1 until i > 3     # 至少执行一次，i 变成 4
  read() until eof       # 读到 eof 为止

相关: while（前缀循环）、unless（后缀条件取反）。)HELP"
    },
    {
        "bytearray",
        "bytearray(长度或bytes或iterable) -> bytearray",
        "可变字节序列：可原地修改的 bytes（下标赋值/append/extend）",
        0,
        R"HELP(bytearray — 可变字节序列

用法:
  bytearray(3)                # 3 个零字节
  bytearray(b"abc")           # 从 bytes 复制
  bytearray([97, 98, 99])     # 从可迭代整数创建

说明: bytearray 是可变的字节序列（bytes 不可变）。支持下标读写、切片、
append / extend / insert / remove / pop 等列表风格的原地修改方法。
与 bytes 共享大部分查询方法（find / count / startswith 等）。

示例:
  buf = bytearray(b"abc")
  buf[0] = 122          # bytearray(b'zbc')
  buf.append(100)       # bytearray(b'zbcd')

相关: bytes（不可变字节序列）。)HELP"
    },
    {
        "file.close",
        "f.close()",
        "关闭文件对象（释放文件句柄；with 语句自动关闭）",
        0,
        R"HELP(file.close — 关闭文件

用法:
  f.close()

说明: 关闭打开的文件，释放底层文件句柄。关闭后不能再读写。
推荐用 with 语句自动关闭，无需手动调用。
文件模式：r（读）/ w（写，清空）/ a（追加）/ rb/wb（二进制）。

示例:
  f = open("data.txt", "r")
  content = f.read()
  f.close()

  with open("data.txt") as f:    # 自动关闭
      content = f.read()

相关: open（打开文件）、file.read / file.write / file.readline。)HELP"
    },
    {
        "file.isatty",
        "f.isatty() -> bool",
        "判断文件是否连接到终端（TTY）；管道/重定向/文件返回 False",
        0,
        R"HELP(file.isatty — 判断是否终端

用法:
  f.isatty() -> bool

说明: 返回文件对象是否连接到交互式终端（TTY）。
文件、管道、重定向都返回 False；终端（键盘输入）返回 True。
典型用途：判断 stdin 是否交互式，决定是否打印提示/进度条。
sys.stdin / sys.stdout / sys.stderr 同样支持此方法。

示例:
  import sys
  if sys.stdin.isatty():
      name = input("Your name: ")
  else:
      name = sys.stdin.read().strip()

相关: sys.stdin / sys.stdout / sys.stderr、file.close。)HELP"
    },

// 三内置原生库的全部函数签名：展开进同一张表，供 xen help <模块.函数> 与参数错误共同查询。
#define X(k, u) { k, u, "内置原生函数（仅位置参数）", 0, nullptr },
    XEN_NATIVE_USAGE_ROWS(X)
#undef X

// 内置函数 / 类型 / 全部标准库与能力层模块符号（生成自 docs 与运行时枚举，见 gen_usage_table.py）。
#define X(k, u, b, d) { k, u, b, 0, d },
    XEN_BUILTIN_USAGE_ROWS(X)
#undef X
};

inline const std::size_t ITEM_COUNT = sizeof(ITEMS) / sizeof(ITEMS[0]);

// 通用信息（第 5 页 / help 末尾）
inline const char* COMMON_DETAIL =
    R"HELP(通用选项
  --no-opt           关闭编译优化（run / build / pack）
  --trace            执行跟踪（调试，run）
  --jit / --no-jit   强制开启 / 禁用 JIT（默认开启，run）
  --jit-threshold N  热点阈值，默认 8（run）
  --local            相对项目本地 .x/module/，默认全局 $X_HOME/module/（install / add）

包机制
  x.json / x.mod.json 清单，x.lock.json 依赖锁；.xgit/ 存本地版本历史（与 git 对应）。
  .xe 包 = 元信息 + .e IR + 各平台 C++ 扩展，按 arch 标记，安装到 $X_HOME/module/。
  import 解析: 内置模块 → 内嵌包 → 项目源码 → 项目 .x/module/ → 全局 $X_HOME/module/。
  编译产物缓存于源码旁 _x_/（.e），源码不变直接复用。

registry 环境变量
  XEN_REGISTRY_URL      registry API 地址（默认 https://api.rtcnnavext.de5.net；兼容旧 XEN_REGISTRY）
  XEN_REGISTRY_TOKEN    CLI token，publish / unpublish 鉴权，绑定 scope
  XEN_GITHUB_TOKEN      发 GitHub release（publish --to github）
  XEN_GITEE_TOKEN       发 Gitee release（publish --to gitee）
  XEN_MIRRORS           GitHub 下载镜像前缀（add / update 用，默认 ghfast/gh-proxy/ghproxy）
  下载网络（add / update / install.sh 通用，慢网络可调大）
    XEN_NET_CONNECT     连接超时秒（默认 10）
    XEN_NET_MAXTIME     单个 URL 总超时秒（默认 300）
    XEN_NET_RETRY       重试次数（默认 3）
    XEN_NET_SPEED       低速阈值 KB/s，持续 30s 低于它自动换镜像（默认 1）
                        install.sh 另认 XEN_CONNECT_TIMEOUT / XEN_MAX_TIME（默认 10 / 300）

其他环境变量
  X_HOME                全局安装根目录，默认 ~/.x
  XEN_GITEE_REPO / XEN_GITEE_BASE / XEN_NO_GITEE   update 的 Gitee 源配置
  NO_COLOR / TERM=dumb  关闭 CLI 颜色输出)HELP";

// 按 key 查条目（CLI 命令 / 语言语法 / 模块.函数）；找不到返回 nullptr
inline const Item* find(const std::string& cmd) {
    for (std::size_t i = 0; i < ITEM_COUNT; ++i)
        if (cmd == ITEMS[i].cmd) return &ITEMS[i];
    return nullptr;
}

// 取某 key 的单行用法，供参数错误提示复用；未知 key 返回空串
inline std::string usageOf(const std::string& cmd) {
    const Item* it = find(cmd);
    return it ? it->usage : "";
}

// 取详细用法：有 detail 用 detail，否则由单行用法 + 简介拼出（原生库条目附统一约定）
inline std::string detailOf(const std::string& cmd) {
    const Item* it = find(cmd);
    if (!it) return "";
    if (it->detail) return it->detail;
    std::string s = std::string("用法:\n  ") + it->usage + "\n\n" + it->brief;
    std::string k = it->cmd;
    if (k.rfind("fiso.", 0) == 0 || k.rfind("socket.", 0) == 0 || k.rfind("openssl.", 0) == 0) {
        s += "\n\n仅位置参数；可选参数必须从前往后连续传入；超时返回 None"
             "（fiso.read 的 EOF 用空 bytes 区分）。\n可用 xen help native 查看完整约定。";
    }
    return s;
}

// 按子串过滤用法表中的条目（用于 xen help -l 检索）
// 每行形如：`key` + 对齐后的单行用法（符号表）或简介（CLI 命令）
inline std::string listKeys(const std::string& prefix = "") {
    std::string out;
    for (std::size_t i = 0; i < ITEM_COUNT; ++i) {
        const Item& it = ITEMS[i];
        std::string k = it.cmd;
        if (!prefix.empty() && k.find(prefix) == std::string::npos) continue;
        std::string desc = (it.page == 0) ? it.usage : it.brief;
        out += k;
        if (k.size() < 40) out.append(40 - k.size(), ' ');
        else out += ' ';
        out += desc;
        out += '\n';
    }
    return out;
}

}  // namespace clitext
