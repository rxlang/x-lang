// cli_text.h - xen CLI 帮助文本数据表
//
// 全部 CLI 文案集中在此，逻辑代码（main.cpp）只负责渲染，不再硬编码 help / usage 字符串。
// 每个命令含：命令名、单行用法、一句话简介、所属页、详细说明。
// 页面按主题组织：help 默认显示第 1 页（简要），help -p <n> 翻页，help <命令> 看详情。
#pragma once
#include <cstddef>
#include <string>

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
        "run",
        "xen run [file.x|脚本名] [--ext so] [--no-opt] [--no-jit|--jit] [--jit-threshold N] [--trace] [--] [args...]",
        "编译并运行脚本（VM + JIT）",
        1,
        R"HELP(xen run — 编译并运行

用法:
  xen run <file.x> [--ext so] [--no-opt] [--no-jit|--jit] [--jit-threshold N] [--trace] [--] [args...]
  xen run <目录>                 读该目录 x.json / x.mod.json 的 entry
  xen run                        等价于 xen run .（当前项目入口）
  xen run <脚本名> [args...]     命中当前项目 x.json 的 scripts

参数:
  <file.x> / <目录>  脚本路径或项目目录；省略用当前目录清单 entry
  --ext <so>         加载 C/C++ 扩展动态库，可多次指定
  --no-opt           关闭编译优化
  --no-jit           禁用 JIT，纯解释执行（--jit 强制开启，默认开启）
  --jit-threshold N  热点阈值，默认 8；1 = 首次调用即编译（测试用）
  --trace            执行跟踪，指令级信息打印到 stderr
  --                 之后的全部参数作为程序参数，不再当选项解析

行为: 编译目标（含其 import 的模块）为 IR v4；读项目 x.json 的 registry 段
焊入项目注册表种子；加载扩展；VM 执行。import 解析顺序：内置模块 → 内嵌包
→ 项目源码 → 项目 .x/module/ → 全局 $X_HOME/module/。

缓存: 编译产物存源码旁 _x_/<entry>.e（格式 XECCH + 源码指纹 + IR），入口及
依赖的路径/mtime/size 全命中才复用；删除 _x_/ 强制重编。

示例:
  xen run tests/full_test.x
  xen run app.x --port 8080       # --port 作为程序参数传入
  xen run app.x --ext ./mathx.so
  xen run hello                   # 项目 scripts["hello"])HELP"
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
  --ext <e.cpp>   把 C/C++ 扩展源码编译为 .so 并内嵌进产物，可多次指定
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
XEN_REGISTRY_URL（兼容旧变量 XEN_REGISTRY）。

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
下载后校验 sha256 再替换。相关变量：XEN_GITEE_REPO / XEN_GITEE_BASE / XEN_NO_GITEE。)HELP"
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

// 按命令名查条目；找不到返回 nullptr
inline const Item* find(const std::string& cmd) {
    for (std::size_t i = 0; i < ITEM_COUNT; ++i)
        if (cmd == ITEMS[i].cmd) return &ITEMS[i];
    return nullptr;
}

// 取某命令的单行用法，供参数错误提示复用；未知命令返回空串
inline std::string usageOf(const std::string& cmd) {
    const Item* it = find(cmd);
    return it ? it->usage : "";
}

}  // namespace clitext
