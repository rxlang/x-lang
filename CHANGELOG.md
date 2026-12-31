# 更新日志

本项目遵循 [语义化版本](https://semver.org/lang/zh-CN/)。滚动构建见 [latest release](https://github.com/rxlang/x-lang/releases/tag/latest)。

## Unreleased（v1.0.0 之后的滚动开发）

### 2026-12-31（下载进度与 Ctrl+C 优雅取消）

- **下载进度**：`dl.cpp` 新增统一进度渲染（stderr，仅 TTY，非 TTY 保持原输出逐字节不变；`XEN_PROGRESS=1/0`、`XEN_NO_PROGRESS=1` 可覆盖）。已知总大小时显示百分比进度条 + `已下载/总大小` + 速度 + 剩余时间；总大小未知时显示转圈 + 已下载字节 + 速度。内置下载器改为流式写文件并从响应头拿 `Content-Length`；`wget`/`curl` 通过轮询输出文件大小刷新进度，下载前做一次轻量 HEAD 探测拿总大小（失败自动退回未知大小模式）；自定义 `d.x` 同样有进度。完成时清掉进度行并打印 `已下载 <文件名>（大小，速度，用时）`。
- **Ctrl+C 不再「杀不死」**：下载期间安装 SIGINT 处理器（不设 `SA_RESTART`），首次 Ctrl+C 只设置取消标志：内置下载器被 `EINTR` 打断并删除未完成文件；`wget`/`curl`/自定义 `d.x` 子进程放进独立进程组并整组终止（不再像 `system()` 那样父进程忽略 SIGINT、杀掉子进程后继续试下一个镜像/下载器）。取消时清进度行、提示 `下载已取消（Ctrl+C）`，`xen add` / `xen install` / `xen update` 统一返回退出码 `130`；再按一次 Ctrl+C 才强制结束进程。`xen update` / `xen add` 的临时目录改为 RAII 清理，取消或失败不留 `/tmp/xen_*` 垃圾。
- 文档：`docs/api/CLI.md`（`xen add` / `xen update`、`XEN_PROGRESS` / `XEN_NO_PROGRESS`、退出码 130）、`docs/api/PACKAGES.md` §7.1、`xen help add` / `xen help update` 同步说明。

### 2026-12-31（文档全面核对与更新）

- **内置模块名口径统一为 45 个**（43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名，含 `system` 与内嵌原生库 `fiso` / `socket` / `openssl`）：更新 `README`、`docs/README.md`、`docs/FEATURES.md`、`docs/ARCHITECTURE.md`、`docs/api/README.md`、`docs/api/LANGUAGE.md`、`docs/api/PACKAGES.md`、`docs/api/STDLIB.md`（补充 `argparse` 章节与 `urllib` 顶层说明）、`docs/Achieve/STDLIB.md`、`docs/Achieve/OBJECTS.md`、`docs/Achieve/COMPILER.md`。
- **实现文档补齐新特性**：`Achieve/IR.md` 指令表补全 `OP_SET_ATTRS`、`OP_LOAD_METHOD_SOFT` 及 `OP_AWAIT` / `OP_DELETE_LOCAL` / `OP_RESET_CELL` / `OP_MAKE_CONCEPT` / `OP_IMPORT_STAR` / `OP_EXC_MATCH`；`Achieve/AST.md` 节点清单补 `IncDec` / `XenCmdStmt` / `MacroDef` / `ExtendDef` 并注明 `Call.ufcs`；`Achieve/COMPILER.md` 新增 §5.10（宏展开、属性元表、扩展方法与 UFCS）并更新编译流程；`Achieve/VM.md`、`OBJECTS.md`、`JIT.md`、`LEXER_PARSER.md` 同步说明。
- **API / 贡献文档**：`api/TYPES.md` 新增属性元表接口（`__attrs__` / `__field_attrs__` / `__method_attrs__`）；`api/BUILTINS.md` 补充反射元表说明并修复失效锚点；`api/CLI.md` 命令总览补 `xen list` / `xen remove` 并新增 §15–§17（`list` / `remove` / `help`）；`docs/CONTRIBUTING.md` 同步新测试清单、上下文关键字与统一冲突诊断的扩展约定。
- **x.skills**：`07-stdlib` 模块口径改为 45 个并补内嵌原生库行，`README` 与 `09-packages-cli` 补充 `xen help` 用法说明，重建 `skills/INDEX.md`。

### 2026-12-31（补齐 `xen help` 用法表：help 自身与 macro / extend / ufcs / attr / conflict）

- **CLI**：统一用法表（`src/cli_text.h`）补上 `help` 命令自身的第 1 页条目与详情（`-p <n>` / `-l [关键词]` / `<key>` 三种用法、5 页目录、退出码），此前 `xen help help` 报「用法表中没有 'help'」。
- **语言语法条目**：新增 `macro`（AST 卫生宏：语句/表达式形态、gensym 重命名、禁止递归、深度上限 16）、`extend`（扩展方法块、按类型 id 注册、子类继承、属性合并）、`ufcs`（方法槽优先、未命中回退 `f(x, ...)`）、`attr`（属性装饰器与 `__attrs__` / `__field_attrs__` / `__method_attrs__` 元表）、`conflict`（宏 / extend / 属性元表统一的 `编译期展开冲突：…` 诊断范围与运行期兜底）；均可由 `xen help <key>` 查看、`xen help -l` 检索。
- 文档：`docs/api/CLI.md` 命令总览补 `xen help` 行并更新示例 key；`docs/api/LANGUAGE.md` 在属性元表 / §5.6 宏 / §6.7 extend 与 UFCS 处标注对应 `xen help` 条目。

### 2026-12-31（macro / extend 改为上下文关键字；统一「编译期展开冲突」诊断）

- **关键字收窄**：`macro` / `extend` 从保留字表移除，改为语句起始形式的上下文关键字（`macro name(...):` / `extend Type:`）；变量、参数、类字段、方法名、属性键、字符串键、标签等标识符位置可继续使用同名单词，原有宏定义与扩展块语法不变。解析器新增 `looksLikeMacroDef` / `looksLikeExtendDef` 前瞻，避免把 `macro = 1`、`extend(1)`、`extend:` 标签误判为定义。
- **统一冲突诊断**：新增 `Compiler::errConflict`，宏 / `extend`（含 UFCS 方法槽）/ 属性元表三类编译期展开冲突共用 `编译期展开冲突：…` 文案并定位到行：
  - 宏：参数个数不符、表达式位置使用语句宏（宏体不是单表达式）、直接/间接递归（修复此前先 pop active 导致退化成深度超限的问题）、深度上限、重复定义；
  - `extend`：同一目标类型重复注册同名方法、与已有类方法（含基类）或内建类型方法同名，编译期拒绝而不是静默落到已有分派；`type()` 动态类等编译期无法解析目标的情况由运行期 `OP_SET_ATTRS` 兜底抛 `扩展方法冲突`；
  - 元表：`__x__` 内建特殊名不得作为元表键，同一目标上重复声明同一元表键报冲突，不静默覆盖。
- 测试：新增 `tests/context_keywords.x`、`tests/expansion_conflicts.x` 与 `tests/conflicts/` 7 个编译期冲突夹具（Makefile `make test` 校验）。

### 2026-12-31（落地 attributes 元表 / AST 卫生宏 / 扩展方法与 UFCS）

按 `docs/FEATURES.md` §12 口径完成三项能力并纳入回归测试：

- **属性 attributes（轻量元表）**：支持 `@route` / `@inject` / `@serialize` / `@meta` / `@attr(name, value)` / `@attr(name=value)` 挂在函数、类、类字段上；新增 IR 指令 `OP_SET_ATTRS` 在编译期把属性写入对象元表（无注解处理器）；反射面新增 `__attrs__` / `__field_attrs__` / `__method_attrs__`，实例与绑定方法自动转发，普通运行时装饰器语义不变。测试：`tests/attributes.x`。
- **AST 级卫生宏**：新增 `macro` 语法与编译期 AST → AST 展开（`Compiler::expandMacros`）：语句/表达式宏、gensym 风格重命名保证卫生性、形参按调用点 AST 替换、宏自身无运行时绑定、禁止递归、深度上限 16、先于作用域分析。同时修复 AST 反射两处字段不一致（`TypeAssert` 的 `type_ref`、`Labeled.stmts`）。测试：`tests/hygienic_macros.x`。
- **方法元数据 / 扩展方法 / UFCS**：新增 `extend Type:` 扩展方法块，按类型 id 注册进 `extMethods` 方法槽（内建类型、用户类、子类继承均支持，元数据合并进 `__method_attrs__`）；新增 IR 指令 `OP_LOAD_METHOD_SOFT`，`x.f(...)` 且 `f` 为顶层函数时编译期标记，运行期方法槽优先（类方法/扩展槽/内建方法，整数 uid + 类型 id 查表）、未命中回退全局同名函数并以 `x` 为首参，不扫字符串，保持 `set.add`、`cordis.Context.plugin` 等方法派发语义。不引入 Java 式重载决议/检查异常/注解处理。测试：`tests/methods_extend.x`。
- 文档：`docs/FEATURES.md` §12 由「设计边界」更新为落地说明，`docs/ARCHITECTURE.md`、`docs/api/LANGUAGE.md`（关键字、属性元表、§5.6 宏、§6.7 extend/UFCS）同步。

### 2026-12-30（文档：明确 attributes / 宏定义 / 方法的设计口径）

- `docs/FEATURES.md` 新增 §12、`docs/ARCHITECTURE.md` 补演进边界：
  - **attributes**：轻量元数据进元表，编译期或加载期登记，反射 / `cordis` / `util.ServiceLoader` / `proxy` 直接查，不走 Java 注解处理器；
  - **宏定义**：AST 级卫生宏（编译期 AST → AST），复用 `quote` / `Fragment` / `gensym` / `rewrite`，不做图灵完备宏系统；
  - **method**：不整套抄 Java（不引入重载决议、检查异常、注解处理），重点是方法元数据 + 扩展方法 / 元方法协议；UFCS 必须编译期脱糖为普通调用或带类型 id 的方法槽，禁止运行时反射扫字符串。

### 2026-12-30（CI 交叉构建修复：多架构 apt 分仓 + bionic 内嵌 OpenSSL）

修复 `4e33306`（run #108）中 5 个交叉构建 job 失败（内嵌 `src/native/` 后引入的新依赖）：

- **根因**：内嵌 `src/native/openssl/openssl.cpp` 需要目标架构 `openssl/opensslconf.h` 与 `libssl.a/libcrypto.a`。Ubuntu 24.04 runner 的默认源是 `mirror+file` 镜像链（azure.archive → archive → security），只发布 amd64/i386 索引，`dpkg --add-architecture arm64/armhf` 后 apt 拿 x86 镜像链请求 `binary-arm64`/`binary-armhf` 必然 404，报错落在最后一跳 `security.ubuntu.com`；ARM 索引实际只在 `ports.ubuntu.com`。Android NDK 另缺 System V 信号量（`semget`/`semop`/`semctl`）。
- **修复**：新增 `Configure apt sources for cross build` 步骤，作为第一个碰 apt 的 step 用 deb822 重写源：x86 源显式 `Architectures: amd64`（i386 为 `amd64 i386`），ARM 源指向 `ports.ubuntu.com/ubuntu-ports/` 并限定 `Architectures: arm64|armhf`，清空 `sources.list` 残留；随后安装 `libssl-dev:arm64|armhf|i386`，`STATIC=1` 链接补 `-pthread`。glibc 交叉产物恢复内嵌 fiso/socket/openssl。
- **bionic 内嵌 OpenSSL**：Android NDK 不附带 OpenSSL 开发库，新增 `scripts/build-android-openssl.sh` 用 NDK 交叉编译静态 OpenSSL 3.0.16（`libssl.a`/`libcrypto.a` + 头文件），CI 按架构缓存并通过 `BIONIC_OPENSSL_DIR` 传给 Makefile；`fiso`/`socket`/`openssl` 现全平台内嵌（含 bionic，静态链接 OpenSSL，`-pthread`）。`sock_tls.hpp` 在 bionic 下改引 `<linux/if_packet.h>`。
- **bionic 平台限制（已写入 README 与 docs/api/STDLIB.md）**：bionic 明确**不支持 System V 信号量**（`semget`/`semop`/`semctl_*`），也不支持 System V 消息队列/共享内存、`ftok_key`、POSIX mqueue 与 `shm_open`；这些导出函数在 Android 下以 stub 抛 `OSError`（导出面与常量保持一致），POSIX 命名信号量、pipe/epoll/信号/Unix socket 与 `shm_map_fd` 正常可用。
- `BUILTIN_NATIVE` 开关保留：`make BUILTIN_NATIVE=0` 可关闭内嵌，运行时走 `xen add` 加载目标架构 `.xe` 原生包。

### 2026-12-27（++/--、re 命名组、csv.read 列表、Counter 下标自增、chan 迭代、可读报错）

- **自增/自减**：新增 `IncDec` AST 节点，词法层识别 `++`/`--` 为独立运算符，支持前缀/后缀、变量/属性/下标，C 语义（前缀新值、后缀旧值），`a + +b` 与 `a - -b` 无歧义。
- **`re` 命名组**：支持 `(?P<name>...)` 与 `(?P=name)`；C++ `std::regex` 的 ECMAScript 引擎不支持命名组，故预处理为普通捕获组 + 数字反向引用，组名表存于 `PatternObj::groupNames`，`m.group("name")` / `m.groupdict()` / `m.start("name")` / `m.span("name")` 等均按名查组。
- **`csv.read` 列表**：接受 CSV 文本、行列表、文本行列表，统一返回行列表，`csv.read(csv.write(rows)) == rows`。
- **`Counter` 下标自增**：`Counter()` 可空构造，`c[k] += 1` 生效；`InstanceObj` 下标赋值补上与 `getIndex` 一致的实例属性 `__setitem__` 回退（类方法注入 self、实例属性不注入）。
- **`chan` 迭代**：`for x in ch:` 阻塞接收，直到 `ch.close()` 且缓冲空时结束。
- **语法报错可读化**：结构性 token（NEWLINE/INDENT/DEDENT）的 `text` 为空过去显示成 `意外的符号 ''`，现显示 `<换行>` 等名字并定位到上一个真实 token 之后。
- 回归测试 `tests/incdec_and_friends.x` 与 `tests/empty_symbol_rejected.x`；文档 `docs/FEATURES.md`、`x.skills` 同步更正此前误标的「不支持」条目。

### 2026-12-26（全局指令管理：x 侧 cmd 模块 + 扩展 ABI 3）

补上「注册」之外的「管理」—— 三侧操作同一张注册表（`$X_HOME/cmds.json`）：

- **x 侧**：新增内置模块 `cmd`（第 41 个内置模块名）：`cmd.list()` 列出全部已注册指令（`{name, help, kind, path}`，`kind` 为 `"so"`/`"script"`）、`cmd.info(name)` 查单条、`cmd.exists(name)` 判断存在、`cmd.remove(name)` 移除（`so` 型顺带删掉复制过去的 `.so`）、`cmd.registry_path()` 取注册表路径。
- **C++ 侧**：新增**扩展 ABI 3**（`LAX_ABI_VERSION` 由 2 升到 3），7 个接口追加在 `LaxApi` 末尾，v1/v2 扩展只访问前缀、二进制兼容：`lax_command_count` / `lax_command_name_at` / `lax_command_help_at` / `lax_command_kind_at` / `lax_command_path_at` / `lax_command_exists` / `lax_command_remove`。遍历协议是先 `count()` 再按下标取，返回字符串活到下一次 `count()` 为止（线程局部快照）。
- **注册表归一**：扩展运行期自注册（`lax_register_command`）原先在 `ext_api.cpp` 里自带一份 `cmds.json` 读写，现在统一走 `src/cmds.cpp`；`.so` 的复制改为**原子替换**（临时文件 + rename）——原先的原地截断在目标 `.so` 正被 dlopen 映射时会有破坏映射的风险（SIGSEGV）。
- **防漂移**：`ext_api.cpp` 里内嵌了一份 `abi.h`（`xen build/pack` 时写给扩展作者），那是手工副本。`make test` 新增「扩展 ABI 头文件同步」检查，强制它与 `src/abi.h` 逐字节一致，避免扩展拿到旧 ABI。
- **验证**：新增 `tests/cmd_api_demo.cpp`（C++ 扩展，ABI 3）+ `tests/cmd_api_test.x`：x 侧与 C++ 侧互相看到、互相移除同一条指令。全量 `make test` 通过（146 项断言全绿）。
- **文档**：`EXTENSION.md` 新增 §9.1「管理全局指令（ABI 3）」，`LANGUAGE.md 新增 8.3「全局指令管理（`cmd` 模块）」，`STDLIB.md` 新增第 36 节；内置模块名 40 → 41。

### 2026-12-26（语言级全局指令注册：`xen_cmd` 语句）

此前注册全局 `xen` 指令只有两条路：写 C++ 扩展（`lax_register_command` / `xen cmd register`），或在 `x.json` 的 `scripts` 里挂项目级脚本 —— 后者只在项目目录内可见，且只能指向脚本文件，不能是一段内联逻辑。现在语言本身有了注册语句：

```python
xen_cmd "hello" "打招呼":
    print("hello")
```

- **语言与编译**：新增关键字 `xen_cmd`、AST 节点 `XenCmdStmt` 与解析函数 `parseXenCmd`；指令体在解析期被合成成一个 `FunctionDef`（形参固定为 `args`），编译器为它建独立函数作用域并生成 `OP_MAKE_FUNCTION`，再调用内建 `__xen_cmd_register(name, help, script, func, handler)` 完成注册。指令名与说明必须是字符串字面量，`xen_cmd` 只能写在模块顶层（函数内使用是编译错误）。
- **运行期**：内建 `__xen_cmd_register` 把 `(脚本绝对路径, 指令体函数名)` 写进全局指令表 `$X_HOME/cmds.json`；脚本每运行一次即注册一次（同 `xen run` 的语义）。
- **派发**：`xen <name> [args...]` 命中脚本型指令时，VM 进入命令派发模式（`VM::commandDispatch`），重跑该脚本并跳过注册写入；脚本里的 `xen_cmd` 语句把指令体交给 VM，**模块体执行完毕后**由 `VM::run` 回调 —— 指令体因此拿到干净的现场，且 `args`（指令名之后的参数）与 `sys.argv` 都可用。脚本里没有同名 `xen_cmd` 时明确报错并以退出码 1 结束。
- **注册表统一**：新增 `src/cmds.cpp`（`$X_HOME/cmds.json` 的唯一读写口），C++ 扩展指令（`so`）与脚本指令（`script`）同表共存；`xen cmd list` 两类都列出，`xen cmd remove` 都能移除（移除 `so` 型时顺带删掉复制过去的 `.so`）。
- **验证**：新增 `tests/xen_cmd.x` 与 `make test` 的「xen_cmd 全局指令」块（注册 / 派发 / 参数透传 / JIT 三模式逐字节一致），测试全程用独立 `X_HOME` 隔离，不碰开发者自己的 `~/.x`；全量 `make test` 通过（144 项断言全绿）。
- **文档**：`docs/api/LANGUAGE.md` 新增 4.7「注册全局指令（xen_cmd）」，`docs/api/CLI.md` 第 13 节改为「全局指令」并说明两种来源，README 与 FEATURES 同步。

### 2026-12-24（exc / strcat / closure 专项优化与 JIT 异常静态分发）

对比基线 `9c10334` 同机随机交替 31 轮（中位数扣启动净耗时）：

- **`exc` / `strcat` / `closure` 大幅反超 CPython 3.12**：`exc` 净耗时 18.84→**6.88ms**（较基线 **2.74×**，比 CPython 3.12 快 **1.81×**，原 0.65×）；`strcat` 24.31→**17.44ms**（**1.39×**，比 CPython 快 **1.27×**，原 0.85×）；`closure` 9.11→**5.07ms**（**1.80×**，比 CPython 快 **1.88×**，原 0.97×）。连带 `str` 提速约 **1.24×**（`str(x)` 整数快路径）。至此 11 个 Python 兼容基准对 CPython 3.12 取得 **11/11 全胜**（原 8 胜 1 平 2 负），净耗时几何平均快 **2.06×**（原约 1.68×）。`fib`/`call`/`arith` 等其余基准均在噪声内无回退。
- **JIT 异常表静态分发**：`jitSupports` 放行异常指令，`PUSH_TRY`/`POP_TRY` 编译期消解为按 `excTable` 区间静态解析的候选 handler（内层优先、裸 `except` 截断），值栈深由 `computeStackDepths` 异常边种子精确传播。`OP_RAISE`/`OP_RERAISE` 走 `excHelperJump` 冷块调 `lax_jit_raise_val` 本帧直接回滚栈并跳 handler；try 保护区内助手指令的错误出口指向专属 `curErrL` 冷块（含延迟冷块 lambda 恢复 `curErrL`），调 `lax_jit_catch_err` 命中才清错误槽并就地分发，未命中保持原错误类型/文本跳全局 `errLabel` 退出。`OP_EXC_MATCH` 直连 `lax_jit_exc_match`。本帧捕获成功同步清理 `VM::lastBacktrace`，修复子帧暂存回溯污染后续未捕获异常定位的问题。
- **闭包内联 deref 与扩展池化帧**：`Frame` 新增 `extDerefs` 直指针，`LOAD_DEREF`/`STORE_DEREF` 在 64 位静态栈深下内联读写 `CellObj::v`（写时所有权直接移交、内联释放旧值）。`FuncObj::jitExt` 标识允许闭包/异常函数走独立 `noinline` `callJitExtended` 复用极简 TLS 帧池（`jitPoolPutExt` 归还清理 `extDerefs`/`curExc`），而 `jitSimple` 极简热路径与原 `jitPoolPut` 保持原样，避免 `fib`/`call` 回退。
- **`str` 拼接与内建异常构造快路径**：`binaryArithFast` 的 `ADD` 冷块先调 `lax_jit_concat_str` 预留容量一次拼成新串；`callInsn` 内建调用改直连 `lax_jit_call_intr`（`JI_CLASS_STR` 整数用 `std::to_chars` 格式化，字符串直接引用复制）；`ClassObj::builtinExc` 内建异常类在 `lax_jit_call_args` 尾部直连守卫构造。
- **验证**：`tests/jit_semantics.x` 新增 220 行异常/闭包回归断言；19 个基准在基线与三种模式下输出逐字节一致，11 个与 CPython 3.12 输出逐字节一致；`make test` 全绿（含 38 个文件 JIT 三模式逐字节一致）；独立 ASan+UBSan 构建下 10 个测试/压力脚本三模式共 30 次运行无 sanitizer 报告（仅 `fixes.x --no-jit` 纯解释器深递归触发既有 ASan 栈放大溢出）。详见 `docs/PERF.md` §11。

### 2026-12-24（fib 递归调用专项继续优化与 JIT 静态栈深快路径）

- **`fib` 与联动收益**：`fib(27)` JIT 净耗时由基线 `09ae816` 的约 23.5ms 降至 **12.8ms**（**1.84×**，原始 wall 25.0→14.1ms），30 次放大版 `fib30` 由 683ms 降至 **353ms**（**1.93×**）；净耗时比同机 CPython 快约 1.5×（`fib30` 快 1.66×）。联动收益：`arith` JIT 快 **2.44×**、`call` 快 **1.80×**、`attr` 1.38×、`method` 1.19×；全 19 个基准输出在基线与各 JIT 模式下逐字节一致，解释器模式整体持平。
- **生成码静态栈深跟踪与直线整数快路径**：编译期计算每条字节码入口栈深并下发后端，静态模式下 `pushSlot`/`popSlot` 零指令、槽寻址直接 `R_STACK + 常量`（调用 C 助手前懒同步 `R_SP`），`clearSlot` 只清 tag；新增 `binaryArithFast`（`ADD/SUB/MUL` 内联两整数快路径）与 `compareBranchFused`（比较与紧邻条件跳转融合）把慢路径延迟到函数尾部 `deferredCold` 集中发射；`setIp` 移入冷块，精简全局 IC 与调用的重复跳转/重读。
- **极简 JIT 帧池与单层调用入口**：`FuncObj` 缓存 `jitSimple` 与精确峰值栈深 `jitLiveStack`；新增零常量初始化的 POD `local-exec` TLS 定长帧池（无 `__tls_init` 包装调用、只扫描实际峰值槽位）；`OP_CALL` 对静态栈深且 `TAG_OBJ` 非内建内联函数直连单层 `noexcept` `lax_jit_call_args`（直接传 `argv` 与被调槽下标、结果直写父栈槽），配合 `no_stack_protector` 与冷路径 `noinline` 守卫消除热调用层的 EH/canary/溢出。`VM::callDepth`/`prog`/`inGoroutine` 标量 TLS 改 `local-exec` 寻址。
- **修复与验证**：修复 `loadGlobalIC`/`loadMethodIC` 内联快路径中兄弟分支共享编译期 `spSlots` 未恢复导致内建函数/实例方法写错栈槽的问题，并在 `tests/jit_semantics.x` 增加回归断言。`make test` 全绿（含 41 个文件 JIT 三模式逐字节一致）；ASan+UBSan 独立构建多模式抽检无新增内存错误/UB。详见 `docs/PERF.md` §10。

### 2026-12-23（五基准继续专项优化：fib / exc / bgraph / cordis / box）

与基线提交 `3e707d6` 做同机交替对比（11 轮取最小、扣除约 1ms 启动开销）：

- **前后净耗时（解释器 / JIT）**：
  - `box`：74/42ms → **56/21ms**（解释器 1.32×，JIT **2.00×**）。
  - `bgraph`：87/78ms → **61/46ms**（1.43× / **1.70×**）。
  - `cordis`：86/51ms → **65/34ms**（1.32× / **1.50×**）。
  - `fib`：78/32ms → **58/23ms**（1.34× / **1.39×**），与 CPython（约 20ms）的差距缩小到 0.87×。
  - `exc`：23/23ms → **17/17ms**（均 **1.35×**），同机 CPython 约 19ms，`exc` 反超 CPython。
  - 其余基准无功能性回退：`call`/`str`/`proxy`/`refl` JIT 快 1.3–1.45×，解释器侧 `arith`/`dict`/`attr` 快 1.4–1.8×；全 19 个基准输出与基线逐字节一致。
- **box 与拆箱运算**：`Shape` 缓存 `valueSlot`/`opsMask` 并加 `shapeAddField` 线程局部转移缓存；`ClassObj` 缓存装箱 `__init__`（`boxInit`/`resolveBoxCtor`），`tryBoxConstruct` 直接建实例写 `value` 槽；`lax_jit_binary`/`lax_jit_compare` 内联按 `boxScalar`/`valueSlot` 拆箱并直接计算数值运算/比较；`binaryOpValues`/`compareOpValues` 自动拆箱改迭代循环且拆出标量后不再二次递归查 dunder。
- **JIT 内联 IC 与常量**：`JitMethodIC` 新增实例原生属性缓存（`ctx.emit`/`ctx.get` 等 `self` 为 None 的原生闭包在生成码内核对 shape/slot/对象后直接内联返回 `[func, None]`）；`JitGlobalIC` 新增内建缓存 `builtinVal`（模块全局未定义时内联返回 `str` 等内建，模块后定义同名变量经页位图自动失效）；字符串常量加载改直连 `lax_jit_push_str_const` 写 JIT 栈槽。
- **调用路径与 `CallArgs` 池**：新增线程局部 `CallArgsPool` 与 `PooledCallArgs`（借出不同对象、复用 `pos/kw` capacity、重入安全）。`nkw==0` 调用改直连 `lax_jit_call_pos`/`lax_jit_call_method`（原生 `FuncObj` 直连 `f->native`，用户函数优先走新增 `VM::callJitEntry` 极简 JIT 帧入口）；`callValueImpl` 原生函数直连、无 kw 用户函数先试 `callJitEntry`。将 `lax_jit_call_pos`/`lax_jit_call_method` 由含 `flatten` 的 6.6/7.4KB 巨型函数拆为模板化紧凑核心 + `noinline` 冷回退（回落到约 600–800B），`callJitEntry` 拆出 `noinline` 冷尾并消除热路径非内联 `resize`/`Value::operator=`/`__tls_init` 调用；`FramePool::put` 保留 `locals` size 只清槽值。
- **解释器快路径**：`OP_CALL`/`OP_CALL_METHOD`/`OP_CALL_EXPAND` 去掉每次调用的 `kwIdx` vector 堆分配（改记字节码偏移按需读 4 字节名字下标），通用调用改 `PooledCallArgs` 与原生 `f->native` 直连；两整数槽 `OP_BINARY_ADD/SUB/MUL` 与 `OP_COMPARE_LT..GE` 内联原地计算；`OP_EXC_MATCH` 内建异常直接 `excTypeMatch`；`OP_RAISE` 命中无类型过滤的同帧 handler 时内联回滚栈并跳转。
- **cordis / buildgraph**：`InstanceObj` 新增 `nativeData`（`std::shared_ptr<void>`）直接持有原生侧状态（cordis `CordisState`、buildgraph `NodeDef`/`GraphState`），省去 dummy `FuncObj` marker 分配与属性写入；`cordis` 父链查找减少多余 `shared_ptr` 拷贝、事件派发 `CallArgs` 池化；`buildgraph` 删除 `indexById` 哈希表，`topoSort` 预解析下标并一次 `reserve` 构建前向星，`NodeDef` 缓存共享只读列表 `ListObj` 供 `makeNode` 直接复用。
- **验证**：`make test` 全绿（含全部 JIT 三模式一致性）；`make test-asan` 门禁通过；另在 ASan+UBSan（`UBSAN_OPTIONS=halt_on_error=1`）下对 12 个专项测试文件与 5 个基准在默认 JIT / `--no-jit` / `--jit-threshold 1` / `--jit-threshold 0` 共 68 次运行，0 失败。详见 `docs/PERF.md` §9。

### 2026-12-23（五基准专项性能优化：dict / fib / foriter / closure / exc）

针对与 CPython 差距最大的五个基准做采样与专项优化（净耗时，解释器/JIT）：

- **dict**：`hashInt64` 对 32 位有符号范围内整数直接返回自身（顺序键落进连续桶，消除随机 cache miss），越界仍走 murmur 混合；`HashIndex::findOrInsert` 合并查找与插入为一次探测，`rehashTo` 改用 `memset(0xFF)` 清槽；`DictObj` 的 `set/get/setStr` 增加整数键直连快路径，`entries`/`items` 扩容改 4 倍；JIT 下标读写对 `Dict[int]` 走 `lax_jit_load_index`/`lax_jit_store_index`。173/79ms → 126/36ms，相对 CPython 由略慢转为快 2.14×。
- **fib / closure**：`FuncObj` 缓存 `jitEntry`/`jitSlots`，`ProgScope` 同程序跳过 TLS 写入，`FramePool` 对 JIT 帧保留栈 size 只重置槽位；抽出 `VM::tryExecJit` 让 `callFast` 命中已编译函数直接调用 JIT；JIT 的 cell/deref 读写改直连助手跳过 `lax_jit_op`；`Value` 拷贝标 `noexcept`。fib 79/36ms → 79/32ms，closure 28/15ms → 28/11ms。
- **foriter**：`lax_jit_for_iter` 增加 List/Tuple/Range 迭代器直连快路径（其余迭代器仍走 `opForIter`）；`lax_jit_intrinsic` 增加 `list.append` 薄入口。168/53ms → 169/38ms。
- **exc**：新增 `OP_EXC_MATCH` 指令替换每个 `except` 子句入口的 `isinstance` 全局查找与调用；`OP_CALL` 向内建异常类增加直接构造快路径，省掉 `CallArgs` 分配；`excTypeMatch` 沿静态父链 `strcmp` 匹配，不再构造 `vector<string>`。35/35ms → 23/23ms。
- **对比与验证**：`bench/compare_py.sh` 11 项几何平均 xen JIT 比 CPython 快 1.56×（原 1.09×），解释器 0.48×；`make test` 全绿（含全部 JIT 三模式一致性）；`docs/PERF.md` 更新 §6 对照数据并新增 §8 记录本轮前后基准与实现。

### 2026-12-23（高级特性专项性能优化：box / 反射 / PEG / quote / proxy / sourcemap / cordis / buildgraph）

对高级特性模块做专项采样与性能优化（新增 `bench/run_adv.sh` 与 8 个基准），同时修复优化过程中暴露的语义缺陷：

- **PEG**：新增轻量 ECMAScript 子集正则引擎 `src/fast_regex.h`（字节码 + 线程本地回溯栈零堆分配），`peg.regex` 热路径优先走 `FastRegex`，不支持的特性自动回退 `std::regex`；与 libstdc++ `std::regex` 差分 17750 次 0 差异（对齐 `.` 不匹配 `\r`、子区间 `\b`/`\B`、`\c` 回退等语义）。`ParseCtx` 惰性构建行列/码点前缀与 `arena`/源串；`seq`/`many` 预留容量并修正失败路径泄漏；`node` 捕获直写字段；深度守卫改 RAII；源码按引用传递。解释器/JIT 均 63/64ms → 13/13ms（约 4.9×）。
- **box / 反射**：`ClassObj` 缓存拆箱标量类型、运算符重载位图与 `dir()` 结果（成员变更失效）；`unboxValue` 返回指针并防自引用；反射内建抽出共享核心与 uid 热路径，JIT 新增 `isinstance/hasattr/getattr/dir` 特化并让 `type` 支持 `Instance`；`DictObj` 增加 `setStr/getStr`、`CallArgs` 增加 `const char*` 重载。box 解释器/JIT 126/94ms → 79/46ms，反射 111/89ms → 73/36ms。
- **quote / proxy / sourcemap / cordis / buildgraph**：`Fragment`、`SourceMap`、`Node`、`Graph` 等方法提升为类级共享；`quote` 减少字典复制并启用字符串视图重写；`proxy` 共享方法名/uid 并在转发原生目标时保留 `methodSelf`；`sourcemap` 映射索引化、共享只读字符串、VLQ 查表与有序快路径；`cordis` 增加内联监听器缓冲、单锁收集与叶节点快路径；`buildgraph` 增加 id 下标索引、缓存节点字符串 `Value`、下标数组 + 前向星 + 最小堆拓扑排序。各基准提升 1.15×–1.56×。
- **修复**：`getIndex` 对实例属性上的 native `__getitem__` 误注入 self，导致 `collections.Counter` 下标取值错误；`BoundMethod` 统一注入 self 修复原生类方法取成值再调用；装箱自引用拆箱死循环。
- **测试与文档**：新增 `tests/adv_opt.x`（39 条断言，接入功能测试与 JIT 三模式一致性列表）与 `bench/{box,refl,peg,quote,proxy,smap,cordis,bgraph}.x`、`bench/run_adv.sh`；`docs/PERF.md` 新增 §7 记录前后基准与实现细节。`make test` 全绿，ASan/UBSan 抽检无报告。

### 2026-12-23（静动混合代码审查：语义 / UB / 生命周期修复）

对解释器、编译器与 JIT 全链路做静态逐文件审查 + 动态差分与 ASan/UBSan 验证，修复以下缺陷：

- **编译器推导式（ASan/-O1 下整片失效）**：`src/compiler.cpp` 用 `node->clsName() == "ListComp"` 判断推导式，左右都是 `const char*`，实际做的是指针比较，依赖字符串字面量合并；在 `-fsanitize=address` 或 `-O1` 下字面量不合并，所有 list/set/dict 推导式报「无法生成代码: ListComp」。改为 `std::string` 比较。
- **proxy 原生方法闭包悬垂（use-after-free）**：`src/proxymod.cpp` 的代理方法与 `__getattr__` 捕获裸 `InstanceObj*`，临时对象链式调用 `proxy.create(...).m()` 或保存方法值后再调用时，接收者在 `LOAD_METHOD` 后即被释放，方法执行时读已释放内存（ASan 稳定复现）。改为捕获强引用 `Value`（与用户 lambda 捕获 `self` 同口径），并补回归断言；`make test-asan` 门禁纳入 `tests/dynamic_proxy.x`。
- **列表/字符串/浮点边界**：`list.index(start)` 负起点夹紧到 0，避免负下标越界读；`str.title()` 统一按 `unsigned char` 传给 `isalpha/toupper/tolower`，消除高位字节传入 ctype 的 UB；`repr/str` 浮点先判范围再转 `int64_t`（超大有限值转型 UB）；`float.is_integer()` 对 nan/inf 返回 `False`（用 `isfinite && trunc` 比较，避免越界转型）。
- **内建函数参数与算术**：`hex/oct/bin` 校验整数参数（原先对非整数读联合体垃圾值）；`abs(INT64_MIN)` 与一元 `-INT64_MIN` 改为无符号补码环绕，消除有符号溢出 UB；`pow(x, y, mod)` 修复负底数取模错误（原直接把 `(uint64_t)x % um`，相当于加 2^64）与负模数/`INT64_MIN` 溢出；`range()` 校验参数为整数并给出 `TypeError`；`int(float)` 对 NaN 抛 `ValueError`、对越界/±inf 抛 `OverflowError`；`math.gcd/lcm`、`random` 种子/参数转换补范围与非有限值防护。
- **JIT 一致性与健壮性**：`JI_CLASS_INT` 浮点越界/NaN 回退通用路径；`JI_LIST_INDEX` 负起点夹紧与解释器同口径；`OP_LOAD_METHOD` 无 IC 回退分支改用独立助手 `lax_jit_load_method`（原分支既传空 IC 指针给 `lax_jit_load_method_ic`，控制流也缺成功出口），并给 IC 入口补空指针防护。
- **验证**：7533 条内建/方法/构造器三模式差分 0 差异（含 59 条新增错误/边界用例）；`make test` 全绿；ASan+UBSan 下 41 个功能测试文件全部无内存错误与未定义行为报告。新增回归断言写入 `tests/jit_builtins.x` 与 `tests/dynamic_proxy.x`。

### 2026-12-23（JIT 内建覆盖扩展：107 个特化点 + `LOAD_METHOD` 方法 IC）

- **内建调用特化**：新增 `Obj::jitIntrinsic` 标记与 `lax_jit_intrinsic` 快路径（`src/jit_intrinsics.{h,cpp}`）。`OP_CALL` / `OP_CALL_METHOD` 在生成码里检查被调对象的标记，命中时绕过 `CallArgs` 构造、`callValue` 分派与 `std::function` 间接调用。覆盖：
  - 内建函数 22 个：`len/abs/min/max/sum/chr/ord` 基础上新增 `hex/oct/bin/id/callable/hash/repr/type/iter/enumerate/zip/reversed/all/any/object`；`min/max` 增加单序列数值形态；
  - 内建类型构造器 11 个：`int/float/bool/str/list/tuple/set/dict/range` 基础上新增 `bytearray/bytes`；
  - 容器方法 74 个：list 11（append/pop/extend/clear/copy/insert/remove/index/count/reverse/sort）、dict 10（get/keys/values/items/pop/popitem/setdefault/update/clear/copy）、set 11（add/remove/discard/pop/clear/copy/update/union/intersection/difference/issubset）、tuple 2（count/index）、str 25（upper/lower/title/capitalize/strip/lstrip/rstrip/startswith/endswith/find/rfind/index/count/isdigit/isalpha/isalnum/isspace/isupper/islower/replace/splitlines/split/rsplit/partition/join；`trim` 作为 `strip` 别名复用同一特化 id）、bytearray 15（append/pop/clear/copy/reverse/count/hex/decode/to_list/extend/insert/find/startswith/endswith/index）。
- **方法 IC**：`OP_LOAD_METHOD` 对 list/dict/set/tuple/str/bytearray/range 接收者按 `ObjType` 单态缓存方法 stub（`JitMethodIC`），命中时生成码直接压 `(stub, self)`（旧槽写 stub 并 incref、新槽继承 self、`sp += 16`）；慢路径 `lax_jit_load_method_ic` 执行完整语义并回填；引擎析构时归还缓存引用。
- **语义一致性**：所有特化只处理能确认结果的形态；关键字参数、参数个数/类型不符、会抛错的边界（空容器 pop、越界、冻结 bytes、不可比较排序、空分隔符等）在改栈前回退 `lax_jit_call`，错误文案与解释器同源；标记挂在对象自身，变量/方法重绑定自动失效。`make test` 全绿，三模式（默认 / `--jit-threshold 1` / `--no-jit`）逐字节一致。
- **测试与文档**：新增 `tests/jit_builtins.x`（逐条断言 + 回退与别名安全 + 可被 JIT 编译的检查函数；实测 107 个特化 id 全部触发）并接入功能测试与 JIT 一致性列表；更新 `docs/Achieve/JIT.md`（§3、§5、§5.2、§8）、`docs/CONTRIBUTING.md`、`docs/PERF.md`（第四轮基准：`method` 310ms → 67ms，4.6×）。

### 2026-12-22（愿望清单全量落地：收口层 / 语法层 / 解析与准引用 / 包模型 / Cordis+SPI+代理 / 增量构建与 sourcemap）

按 `xlang.特性愿望清单(待实现).md` 的依赖顺序逐层实现并接入 `make test`（功能测试 + JIT 三模式一致性）：

- **收口层（1.1–1.5）**：`re` 匹配对象的 `start()/end()/span()` 与 `str.find` 统一为码点偏移，新增 `byte_start()/byte_end()/byte_span()` 并存（`finditer`/`sub` 同口径）；`os` 新增 `os.path` 子对象并支持 `import os.path`；`dict.pop(k, default)` 位置默认值对齐 `get`；`concept` 与 `type` 别名进入模块导出面（`dir`/`getattr` 可取）；IR 位置表统一为 `(ip, line, col, span)`，反汇编与运行时错误插入符共用该表（列按码点，中文源码不再错位）。
- **语法层（2.1–2.8）**：新增可选链 `?.`、空值合并 `??`、字典展开 `{**d}`、字典模式剩余项 `case {"a": v, **rest}`、`for/while` 的 `else`；相对 import（`from . import m`、`import .m`、`..`）与目录包/命名空间包、`__all__` 导出控制、循环导入；`type(name, bases, dict)` 三参动态建类；`issubclass(非类, T)` 抛 `TypeError`。
- **4.1 解析基础设施**：新增内置模块 `peg`（字面量/`token`/`regex`/`seq`/`choice`/`many`/`optional`/`not_`/`and_`/`ref`/`map`/`capture`/`node`，回溯、命名捕获、最远失败点带文件名/行列/码点偏移）；新增带位置通用节点 `GenericNode`（`line/col/end_line/end_col/start/end/span/text/filename/source/byte_start/byte_end`，可被 `ast.dump/walk/NodeVisitor` 消费）；`ast.parse` 支持 `grammar=` 插件（注册名/函数/带 `parse` 对象），新增 `ast.register_grammar`/`ast.grammars`。
- **4.2 准引用 / hygienic codegen**：新增内置模块 `quote`：`Fragment` 一等片段值（`render/indent/lines/rewrite/add/len/eq`，可 `match`/`isinstance`/入容器），`template(tpl, values, lang=...)` 支持 `@{name[:filter]}` 占位符与 `:lit/:raw/:ident/:json`、多行自动缩进与语言转义（js/html/json/x 等），`Scope`/`gensym`/`rewrite`/`prefix_idents`/`rename` 作用域重写，`join`/`concat`/`unquote`/`text`。
- **3 + 4.3 Core / SPI / 代理**：新增 `cordis`（Context 服务注册与继承、事件 on/once/off/emit/serial/parallel/bail、prepend、effect 清理、插件（函数/对象/类 + apply）、`inject` 依赖注入延迟触发、`fork` 作用域与 `dispose` 回收、logger）；新增 `util.ServiceLoader`（按 concept/接口/类型名发现实现、扫描模块命名空间自动实例化、手工 `register` + `priority` 排序、`get/first/clear/iter/len`）；新增 `proxy`（子类代理 `proceed`、动态代理（接口/concept）、`invoke` 风格 handler、`__getattr__` 动态方法、`aop` 环绕通知链）。三者可组合成可插拔处理器（见 `tests/cordis.x` 组合用例）。
- **4.5 增量构建 DAG**：新增内置模块 `buildgraph`（同时以 `incremental` 导出）：`Graph` 节点/依赖/拓扑排序（环路报错含环路径）/targets 限定子图、节点指纹沿依赖摘要传播、`Ledger` JSON 账本原子落盘（version/build_id/nodes）、`plan` 给出 dirty/clean 与原因（`no_record`/`build_id_changed`/`missing_output`/`fingerprint_changed`/`forced`）、`build(executor)` 只执行脏节点并校验产出、`prune`/`clean` 产物回收；指纹口径与 `XECCH` 一致（文件 = `mtime+size`，`build_id` 取 xen 可执行文件 `mtime+size`），并暴露 `file_stat`/`file_fingerprint`/`fingerprints`/`hash_file`/`build_id`。
- **4.6 sourcemap 生成**：新增内置模块 `sourcemap`：`SourceMap`/`Builder` 支持 1-based（另有 `add_mapping0` 0-based）映射、`add_node`/`emit_node`/`emit_line`/`mark` 直接消费 AST/`GenericNode` 位置、可选 `emit` 累积生成代码并跟踪行列（中文按码点）、`sourcesContent`/`file`/`sourceRoot`，输出标准 Source Map v3 JSON 与 VLQ `mappings`；提供 `decode_mappings`、`vlq_encode/decode`、`position(node)` 往返解码与位置读取。
- **修复**：JIT 属性内联缓存（`loadAttrIC`）在链式临时实例访问 `f().field` 上先释放旧对象、再对新值 `incref`，当字段值是旧对象唯一持有的堆对象时触发 use-after-free（热循环下偶发段错误）。改为先给新值加引用再释放旧对象，并让多线程 `sharedRefs` 模式退回 C++ 慢路径。
- **测试**：新增 `tests/closure_layer.x`、`syntax_wishes.x`、`pkgmodel/`、`peg_parser.x`、`quote_codegen.x`、`dynamic_proxy.x`、`spi_loader.x`、`cordis.x`、`buildgraph.x`、`sourcemap.x`（各含独立断言计数与 `PASSED` 输出），全部接入功能测试与 JIT 三模式一致性循环；`make test` 全绿。
- **文档**：全面同步 `README.md`、`docs/` 总览与 API/实现文档——新语法（`?.`/`??`/`{**d}`/`{**rest}`/循环 else/相对 import/动态类）、40 个内置模块名与能力层实现（`peg`/`quote`/`cordis`/`util`/`proxy`/`buildgraph`/`sourcemap`）、`ast`/`tokenize` 接口、IR 当前 v6 与统一位置表、JIT 属性 IC 所有权修复、包/命名空间模型与测试清单。

### 2026-12-22（re flags 跨行/大小写/多行 + 正则引擎统一）

- 逐项检查 `re`（跨行、`{{ }}`、转义）、`go`/`chan`/`select`、`Lock()`、`ffi`，修复 `re` 模块 flags 长期被忽略的缺陷：
- 修复：`re.DOTALL` / `re.IGNORECASE` / `re.MULTILINE` 三个模块常量此前仅为死常量，`compile` 与各匹配函数完全忽略 flags，无法跨行匹配或逐行锚定 `^`/`$`。现 `compile` 与 `match`/`search`/`fullmatch`/`findall`/`finditer`/`sub`/`split` 均支持位置或 `flags=` 关键字参数（可 `|` 组合）。
- 统一正则引擎：`obj.h` 的 `PatternObj` 记录 flags，`RegexMatchObj` 改存各组在原始 subject 中的绝对偏移（不再依赖 `std::smatch` 生命周期）；`compileRegexWithFlags` / `regexFindAll` 集中处理 DOTALL（`.` → `[\s\S]`）、IGNORECASE（`icase`）与 MULTILINE（逐行匹配，`start`/`end` 为绝对偏移），消除 `builtins.cpp` 与 `obj.cpp` 两份重复实现。
- `PatternObj` 方法补齐 `fullmatch`，与 `re` 模块接口对齐。
- 文档 `docs/api/STDLIB.md` 补 flags 说明；新增 `tests/regex_flags.x` 接入功能测试与 JIT 一致性，`make test` 全绿。

### 2026-12-22（字符串字面量/UTF-8 切片/textwrap/异常接口边界修复）

- 逐项检查三引号 `"""`、`f"..."`、`r"..."`、`textwrap`、切片 / `split`/`join`/`replace`/`trim`、`try/except/else/finally` + `except E`、`raise`/裸 `raise`、自定义异常类，修复 4 处真实缺陷并补齐 `trim`：
- 修复：字符串下标、切片、`len` 与迭代按 UTF-8 字节进行，中文产生 U+FFFD 乱码（`"你好世界abc"[0:2]`、`[::-1]`、`len("你好") == 6`）。现统一按 Unicode 码点（`utf8Next`/`utf8CharCount`/`utf8Chars`），`bytearray`/`bytes` 保持字节语义。
- 修复：`rf"..."` / `fr"..."` 双前缀字符串无法识别（词法器 `doublePrefix` 分支位于要求紧跟引号的条件内，永不可达）。现正确解析 raw+f-string 组合。
- 修复：`textwrap.wrap` / `fill` 宽度按字节计，中文折行过早。改为按码点计宽。
- 修复：自定义异常类实例缺 `e.type` / `e.args`（与内建 `ExceptionObj` 接口及文档不一致），现补齐。
- 补齐：`str.trim([chars])` 作为 `strip` 别名。
- 新增 `tests/strings_exceptions.x`，接入功能测试与 JIT 一致性，`make test` 全绿。

### 2026-12-22（文件/路径/UTF-8 AST/元编程边界修复）

- 逐项检查 `open`/`with`、`file`/`dir`/`path`（`read_text`/`write_text`/`exists`/`join`/`normalize`/`walk`）、UTF-8 字符串 `ast.parse/dump/walk`、`tokenize`、`compile/exec/eval/locals/globals`，修复 4 处真实缺陷并补齐 2 个路径函数：
- 修复：`ast.NodeVisitor.visit` / `generic_visit` 使用 `loadAttr` 取得的方法（BoundMethod 或裸 FuncObj）参数约定不一致——字节码 BoundMethod 自动注入 self、native BoundMethod 不注入，导致子类 `visit_Name(self, node)` 报参数过多或 `generic_visit` 报「visit() 需要 AST 节点」，NodeVisitor 实际不可用。现按 `BoundMethod` 是否包装 native 统一分派，visit/generic_visit 均正常工作。
- 修复：`compile()` 遇语法错误时裸 `XError` 绕过 try/except 直接终止进程，与 `ast.parse`/`tokenize` 不一致。`VM::doCompile` 现捕获编译期 `XError` 转为 `RuntimeError("SyntaxError: ...")`，可被脚本捕获。
- 修复：`os.path_splitext` 在整个路径上找最后一个 `.`，导致 `"/a.b/c"` → `["/a", ".b/c"]`、`.hidden` → `["", ".hidden"]`。改为只在 basename 内查找且忽略首位点。
- 修复：文本模式 `open(p, "r")` 的 `f.read(n)` 按字节读取，会把 UTF-8 多字节字符截断产生 U+FFFD。文本模式现按 UTF-8 码点读取 n 个字符，二进制模式仍按字节。
- 补齐：`os.path_normpath` / `os.path_normalize`（折叠 `/`、解析 `.`/`..`）与 `os.walk(top)`（返回排序后的 `[(root, dirnames, filenames), ...]`）。
- 文档：`docs/api/STDLIB.md` 登记新增函数与 `path_splitext` 规则。
- 新增 `tests/file_metaprogramming.x`（接入功能测试与 JIT 一致性），全套 `make test` 通过。

### 2026-12-22（反射/模式匹配/标签控制流边界修复）

- 逐项检查 `dir/getattr/setattr/hasattr/isinstance/issubclass/type/id/callable`、`__annotations__/__match_args__/__methods__/__ops__`、`match/case`、`switch/case`、标签 `break/continue`、`if/elif/else`、`for/while`，修复 5 处真实缺陷：
- 修复：带标签 `continue outer` 未弹出内层 `for` 的求值栈迭代器，导致 `FOR_ITER` 消费错对象、陷入死循环直至 OOM。现 `Continue` 带标签分支发 `popIters(depth + 1)` 弹掉所有比目标更内层的 for 迭代器（保留目标自身迭代器继续迭代）。
- 修复：`match` 的 `guard` 此前在 `genPatternBind` 之前求值，`case [a, b] if a > 10:` 引用绑定名报 `NameError`。改为 test → bind → guard，guard 可正常引用模式绑定变量。
- 修复：无 `__init__` 或无形参 `__init__` 的类做位置类模式 `case P(1, 2)` 时，`getattr(type(subject), "__match_args__")` 抛 `AttributeError` 直接崩溃。新增 `Compiler::emitMatchArgsAvailable`，在 `__match_args__` 缺失或长度不足时令该 case 失败并回落到后续 case。
- 修复：`outer: switch ...` 中 `break outer` 报「未找到标签」——`Switch` 的 `LoopCtx` 此前未接收 `pendingLabel`。
- 补齐：`issubclass(C, (A, B))` 支持类元组第二参数，与 `isinstance(x, (A, B))` 对称；清理 `getattr` 中恒为真的 `0xDEAD` 死判断。
- 文档：`docs/api/LANGUAGE.md` 修正过时的「`case Point(1, 2)` 暂不支持」表述，说明 `__match_args__` 映射与缺失回落规则。
- 新增 `tests/reflect_control.x`（接入功能测试与 JIT 一致性），全套 `make test` 通过。

### 2026-12-22（推导式 cell 化补全 + 局部类 super + 接口文档对齐）

- 核对「class/参数属性、interface/implements、enum、super()、list/dict/tuple/set、Object {...}、推导式 cell 化」逐项实现状态，修复 3 处真实缺口：
- 修复：推导式 cell 化此前只对简单 `Name` 循环目标发 `OP_RESET_CELL`，解包目标 `[lambda: a for a, b in pairs]` 得到 `[3,3,3]`；生成器表达式 `list(lambda: i for i in range(3))` 完全未重置 cell，得到 `[2,2,2]`。新增 `Compiler::resetTargetCells` 递归收集目标中的所有绑定名（Name/Tuple/List）并对 Cell 变量重置，覆盖列表/集合/字典推导式与生成器表达式，均符合 Python 3 每轮独立 cell 语义。
- 修复：类定义在函数内部时，方法里的零参 `super()` 编译期改写为 `Base.method(self, ...)`，但基类 `Base` 是 AST 隐式引用（源码无对应 Name 节点），作用域解析未登记 reads，导致外层局部基类退化为全局查找而报 `NameError`。`ScopeBuilder::visitClassDef` 现对含零参 `super()` 的方法把直接基类名字注入其 reads，使其正确解析为外层 cell/free。
- 文档：`docs/api/LANGUAGE.md`、`docs/FEATURES.md` 修正接口检查表述——编译期方法齐全检查仅对 `class C implements I:` 子句生效，括号形式的 `class C(I):` 仅建立继承与反射元数据（与既有语义一致）。
- 新增 `tests/oop_comp_cell.x`（接入功能测试与 JIT 一致性），全套 `make test` 通过。

### 2026-12-22（类型别名编译期展开 + nonlocal 跨类 cell 链）

- 修复：`type X = T` 此前仅注册运行时名，`typeReprStr` 对 `TypeName` 直接返回名字，导致 `42 satisfies MyInt` / `3.7 as MyInt` 失败。现 `typeReprStr` 支持传入别名表并在编译期递归展开（链式别名、联合/可空等复合类型、注解、`as`/`satisfies`/`instanceof` 均生效，带 `seen` 环保护）；`compileModuleSource` 预收集全模块别名且按模块隔离，支持先使用后定义。
- 修复：方法与类体的词法父（`Scope::parent`）跳过类作用域，但运行时闭包 cell 沿 `FnCtx::parent` 物理嵌套链逐层传递，导致 `nonlocal` 跳过 class 后类体帧/中间函数帧缺少 freevar，`collectCells` 报「闭包变量绑定失败」。新增 `Compiler::propagateFreeVars`，把每个 freevar 沿物理父链补到真正持有 cell 的祖先之前；覆盖 `nonlocal` 读写、类体内嵌函数直接读外层、多层函数/类嵌套及类属性同名场景。
- 修复：`_x_` `.e` 缓存此前仅按源码 path+mtime+size 指纹，升级 xen 后旧 IR 仍会命中，掩盖新编译器的修复。缓存头升至 ver=2，加入编译器构建标识（`LAX_BUILD_DATE`），旧缓存自动失效。
- 文档明确实现限制：必填的仅关键字参数（如 `def f(a, *, k)`，无默认值）暂不支持，编译期显式拒绝；仅支持带默认值的 `def f(a, *, k=1)`，需必填语义可用 `def f(a, *, k=None)` 并在函数体内校验。见 `docs/FEATURES.md`、`docs/api/LANGUAGE.md`。
- 新增 `tests/type_alias_closure.x`（接入功能测试与 JIT 一致性）、`tests/kwonly_required_rejected.x`（接入编译期拒绝检查），全套 `make test` 通过。

### 2026-12-22（defer 异常/生成器 + 装箱自定义运算）

- 修复：defer 此前仅在 `OP_RETURN` 执行，未捕获异常展开与生成器耗尽时均不执行。提取 `VM::runDefers`（LIFO、吞掉 defer 内异常），在 `propagateExc` 与 `catch(RuntimeError&)`/`catch(...)` 弹帧前统一调用；`GeneratorObj` 增加 `defers` 字段，yield 保存、resume 恢复，生成器正常/异常耗尽时执行。多层调用栈按内→外展开，defer 内异常不覆盖原异常或返回值；生成器提前丢弃不触发（无 close/终结器）。含 defer 的函数不进 JIT，全部走解释器。
- 修复：装箱子类自定义运算符此前被自动拆箱静默覆盖（`class MyBox(Integer): def __add__...` 不生效）。将 `binaryOpValues`/`compareOpValues` 的运算符重载分派提到拆箱之前——普通装箱类无自定义 dunder，loadAttr 查不到仍走拆箱，行为不变；自定义 `__add__`/`__eq__`/`__radd__` 等生效。
- 扩展 `tests/feature_matrix.x` 至 8 节（新增 defer LIFO 全场景 + 装箱自定义运算覆盖），全套 `make test` 通过；更新 `docs/FEATURES.md`。

### 2026-12-22（装箱方法转发）

- 修复：装箱实例此前调不到标量原生方法（`Integer(5).bit_length()` 报 AttributeError）。`loadAttr` 在自身槽、类层次、内建方法表都未命中后，回退到拆箱后的标量再查一次，并透传 `methodSelf`；`Integer`/`Double`/`Boolean`/`String` 及其子类均可直接调用 `.bit_length()` / `.upper()` / `.is_integer()` 等。自身同名成员优先，`__class__`/`__ops__`/`__dict__` 保持装箱实例的语义；加了自引用 `.value` 的递归保护。扩展 `tests/feature_matrix.x` 装箱章节。

### 2026-12-22（特性矩阵测试）

- 新增 `tests/feature_matrix.x`，针对 7 个核心特性做正向 + 边界验证并接入 `make test`：装箱（自动拆箱四则/比较、装箱子类）、生成器（`yield`/`next`/惰性/闭包/生成器表达式）、联合与可选类型（`int | string`、`T?`、`satisfies`、`!`）、泛型（`f<T>`、concept 约束 `f<T: C>`）、运算符重载（算术/比较/反向 `__radd__`）、推导式（列/集/字典、过滤、嵌套、不泄漏、cell 化）、链式比较（逐段短路、中间值只求值一次）。全套 `make test` 通过。

### 2026-12-22（自描述）

- **运行时自描述**：新增两个类只读属性，回答「你接受哪些方法 / 你重载了哪些运算」：
  - `Concept.__methods__`：concept 要求的方法名列表（字符串列表，来自编译期收集的方法集）。
  - `Class.__ops__`：重载运算符名列表——扫描类及祖先显式定义的 `__add__`/`__eq__`/`__lt__` 等 dunder，并沿继承链为 `Integer`/`Double`/`Boolean`/`String` 装箱类补报靠 `unboxValue` 支持的隐式标量运算（故 `class Box(Integer)` 也能问出继承的运算）。
  - 两者经 `getattr`/`hasattr` 可查，`dir(C)` 可见；实例经 `x.__class__.__ops__` 查询。新增 `tests/introspection.x` 并接入 `make test`；同步更新 `docs/FEATURES.md`。
- **反射边界修复**（审查反射体系时发现并修正）：
  - **装箱子类类型判定**：`isinstance(Box(7), Integer)` / `issubclass(Box, Integer)` 此前为假，与自动拆箱/`type()` 语义矛盾；现沿继承链按内建标量 `builtinType` 识别，类型别名（`type MyInt = int`）同样生效；布尔与整数仍严格区分。
  - **实例级自描述**：`x.__ops__` / `x.__methods__` 此前取不到、`dir(实例)` 不含；现转发到实例的类，与类级一致；小写 `int`/`float`/`str` 的 `__ops__` 也补报隐式标量运算。
  - **`object` 根类**：`isinstance(x, object)` 此前因 `object` 是内置函数而报「第二个参数必须是类型」；现按根类语义对任意值成立，`issubclass(C, object)` 同理。

### 2026-12-22（续）

- **「已知限制」8 条全部实现**：此前 FEATURES「已知限制」列出的 8 项「尚未实现」能力现已全部落地，逐条经 `tests/limits_implemented.x`（21 项断言）与全套 `make test` 验证：
  - **仅关键字参数** `def f(a, *, k=1)`：parser 识别裸 `*` 分隔符，AST `arg.kwonly` + IR `FF_KWONLY`/`kwonlyStart`（序列化版本升至 5），VM `bindArgs` 限制 kwonly 槽只能关键字传、快路径自动回退。
  - **类型别名运行时名** `type X = int`：编译期展开之外，把简单类型别名绑定为运行时类型对象（`X(v)` / `isinstance(x, X)`）；复杂类型退化为类型名字符串。
  - **类模式位置参数** `case Point(1, 2)`：`MAKE_CLASS` 时从 `__init__` 形参推导 `__match_args__`；位置模式为裸名仍按属性名匹配（兼容），字面量/值模式按 `__match_args__[i]` 取属性。
  - **模块级前向引用**：顶层「无默认值/无装饰器/名字唯一」的函数在模块开始处先绑定（函数提升），支持定义前调用与互递归；其余保持顺序语义。
  - **`del` 局部变量**：新增 `OP_DELETE_LOCAL` + `TAG_UNBOUND` 哨兵（追加在指令末尾保持旧字节码兼容），读已删局部抛新增的 `UnboundLocalError`（NameError 子类)；重新赋值正常。
  - **`except` 类型变量**：`genTry` 改为统一裸 handler + 入口 `isinstance` 检查链，`except E`（变量）、`except (A, B)`（元组变量）与自定义异常类均正确匹配，多子句回退顺序与 Python 一致。
  - **boxing 子类运算**：`unboxValue` 沿继承链判断 box 类，`class Box(Integer)` 实例自动拆箱参与算术与比较（`Box(7) + 1 == 8`）。
  - **推导式 cell 化**：列表/集合/字典推导式改为独立作用域（同 GenExpr），循环变量可 cell 化；新增 `OP_RESET_CELL` 使每轮迭代生成独立 cell，`[lambda: i for i in range(3)]` 得到 Python 3 语义的 `[0,1,2]`。

### 2026-12-22

- **已知限制核对与修复**：逐条以源码核对文档「已知限制」，确认 11 条中 8 条为有意设计边界（仅关键字参数、类型别名运行时名、类模式位置参数、前向引用、`del` 局部变量、`except` 类型、boxing 运算、JIT 32 位 CALL 回退）；修复 3 条真实工程问题——`sql`/`registry` 连接加 `sqlite3_busy_timeout(db,5000)` 解决并发写 `SQLITE_BUSY`；`create_temp()` 每次调用顺带 `gcTempRegDbs()` 回收 24h 未访问的 `tmp-*.db`；`x.lock.json` 从「只写不校验」升级为 install 写安装目录 `.integrity` + `xen build` 比对（`verifyDepIntegrity()`，不一致提示重装，无锁/老包跳过兼容）。另修正文档错误：推导式循环变量实为 Python 3 私有语义（不泄漏外层），原文误写「与外层共用作用域」。
- **官网文档自动同步**：新增 `.github/workflows/sync-docs.yml`（docs/README/CHANGELOG 改动 push 时触发）与 `scripts/sync-docs.sh`，自动把 `docs/` 镜像到官网 `rxlang/rxlang.github.io` 的 `src/content/docs/`，并同步 `REGISTRY_PROTOCOL.md` 到 registry 独立页；需配置 `WORK_BOT`（对官网仓库有写权限的 PAT），未配置则优雅跳过。

### 2026-12-21

- **`ffi` 运行时动态链接模块**：内建 `ffi.load(path)` 在运行时 `dlopen` 任意 ABI2 `.so`（无需先 `xen add` / 无需 `x.mod.json`），把其 `XEN_EXPORT_FN` / `lax_register_function` 注册的函数打包成可调用模块返回，同时提供带前缀名与纯名两种访问；`ffi.loaded()` 列出已加载句柄数。相对路径按 cwd 解析，加载失败抛 `RuntimeError` 可捕获。用于插件系统与即时编译产物（如 `@rxlang/tcc` 编译出的 `.so`）。测试 `tests/ffi_module_test.x` / `tests/run_ffi.sh`，文档 `docs/api/EXTENSION.md §11`。

### 2026-12-18

- **单平台 `.xe` 分发 + 本地包管理**：`xen pack --single-platform[=<arch>]` 只打一个平台的小 `.xe`（vapor armv7 约 15MB vs 全平台 90MB）；`xen publish --urls-json` 分平台发布，urls 每项带 platform/sha256/size；`xen add` 按当前平台只下匹配的 `.xe` 并用其自带 sha256 校验，无匹配回退全平台包。新增 `xen list/ls`、`xen remove/uninstall/rm`（卸载模块 + 清源缓存）。
- **修复 bionic 扩展 libc++ 符号解析**：`pkgCxxForArch` 的 bionic 目标此前未静态链接 libc++，导致扩展 `.so` 依赖 `libc++_shared.so`，在 Termux/Android 上 dlopen 时报 `cannot locate symbol _ZTTNSt6__ndk1...basic_ofstream`。现给 bionic 编译参数加 `-static-libstdc++`，与主程序一致，扩展自带 libc++ 不再依赖外部共享库。
- **原生包 + 自定义 Makefile**：`native:true` 包现在也支持清单 `makefile` 字段 / `-m`，改走 `pkgCompileCppExt`，可编译多文件、链接第三方库（此前只能 `pkgCompileCxx` 单文件编译）。配合 `--targets` 一站式交叉编译打包全平台 `.so`。文档见 `docs/api/EXTENSION.md §8`。首个实战包 `@rxlang/vapor`（C++ TUI 引擎，199 个 C ABI + ABI 2 薄包装）。

### 2026-12-15

- **ABI 2**：扩展 ABI 从标量扩展为完整类型系统——list/dict/tuple/set/bytes、类型谓词、`lax_call` 调用回调、`lax_value_iter`/`lax_iter_next` 迭代、`lax_raise` 异常扩展点、`lax_value_incref/release` 引用管理与 JSON（`lax_value_from_json`/`to_json`）。新字段追加在 `LaxApi` 末尾，ABI 1 二进制兼容；`abi.h` 单一数据源生成内嵌头。
- **一键导出**：新增 `abi2.h`（`XEN_EXPORT_FN` 模板，从 `&fn` 自动推导签名生成 `LaxValue*` 包装，支持标量/字符串/LaxValue*/VM 首参注入）。
- **纯 C++ 项目**：`xen init <名> --cpp` 创建 `native:true,cpp:true` 项目，`xen pack` 自动扫描 `.c++/*.cpp` 顶层函数生成注册桩并编译，无需 `export.x` 与手写包装；`-m/--makefile`（或清单 `makefile` 字段）支持自定义 Makefile（CXX/CXXFLAGS/OUT/ABI_DIR/SRC 变量）。
- **测试**：`tests/pkg_e2e.sh` 新增 ABI 2 类型/自动导出、纯 C++ 项目 pack/install/import、自定义 Makefile 共 8 项，全部通过。

### 2026-12-14

- **原生包机制**：`x.mod.json` 支持 `native: true` —— API 由 `c++/<arch>/*.so` 提供，`xen pack` 不生成 `export.e`；`import` 时 VM 自动 dlopen 已安装包的平台 `.so` 并取回扩展注册的模块（`pkgFindInstalledSo` + `builtinModule`），安装后无需 `--ext` 即可 import。首个实战包 `@rxlang/flsdk`（C++17，15 模块前缀/153 函数）。
- **CLI**：帮助文本重构为内置数据表（`src/cli_text.h`），`xen help` 分页 + `xen help <命令>` 详情；终端颜色（`src/cli_style.h`，错误/警告/提示/成功/运行时错误着色，`NO_COLOR`/非 TTY 自动降级）；修复 `cmdAdd` 读 `XEN_REGISTRY` 与 `cmdPack` 不解析 `--local`。
- **registry 增强**：源缓存/多分类/README 展示页（`publish.README.md`）/版本历史；`xen install` 支持无参数解析 `x.json` 依赖并生成 `x.lock.json`；`add`/`install`/`publish` 记录 `source_hash`，版本历史落盘到项目根 `.xgit/`（`index.json` + `history.jsonl`）。
- **CLI**：补全 registry 子命令 `search` / `info` / `publish` / `unpublish`；`pack` 支持 `--targets`，`publish` 支持 `--ci` 真实发版，`init` 生成 CI 模板；x86 交叉编译改用 `i686-linux-gnu-g++`。
- **CI**：Gitee 异步同步、下载源改为 GitHub 优先；Gitee release 同步走海外加速器；release 任务串行化避免附件竞争；仅构建相关文件变更才触发构建。

### 2026-12-13

- CLI：Termux 临时目录兼容与简洁错误输出；`update` 改为 `releases/download/latest` 滚动资产。

## [1.0.0] - 2026-12-13

首个正式版本。x-lang 是一门 Python 风格、图灵完备的动态脚本语言，`xen` 是其编译器 / 虚拟机 / JIT 一体化实现。

### 语言与运行时

- **语法**：缩进块、`if/elif/else`、`for/while`、`break/continue`（含标签）、`match/case`、`switch/case`、列表 / 字典 / 集合与生成器推导式、`lambda`、闭包、生成器、`global/nonlocal`、装饰器、`with` 上下文管理、`super()`、`del`。
- **异常**：`try/except/else/finally`、`raise` / 裸 `raise`、内建异常层次与可捕获回溯；帧间传播走状态位而非 C++ 栈展开（热路径 224ms → 24ms）。
- **类型系统**：`class` / `interface`（编译期 `implements` 检查）/ `enum`、类型注解与泛型、联合 / 可选类型、`as` / `satisfies` / `instanceof` / `typeof`、运算符重载。
- **并发**：`async/await` 协程、`go` goroutine、`chan`、`select`、`defer`、`Lock()`。
- **标准库**：30 个内置模块，含满血 JSON（nlohmann/json）、`hashlib`/`base64`（自写 xhash）、内嵌 SQLite 的 `sql` 与类 Windows 注册表 `registry`。

### 执行引擎

- 栈式 VM + 基于 SLJIT 的**函数级热点 JIT**，x86-64 / x86-32 / arm64 / arm32 四平台均可 JIT。
- 属性读写与全局读单态内联缓存、引用计数内联、实例隐藏类 Shape、字典开放寻址、调用快路径、帧复用与小对象分配器。
- IR 可序列化为二进制（**v4**，含 `exports` / `registrySeed` / 包元信息），带 `_x_/` 目录 `.e` 缓存。

### 工程与发行

- **统一 CLI `xen`**：`run` / `ast` / `build` / `init` / `pack` / `install` / `update` / `cmd` / `version`。
- **包机制**：`x.json` / `x.mod.json` / `x.lock.json`，import 2 精确导入与导出面（`export.x`），`.xe` 容器携带各平台 C++ 扩展，`xen build .` 整包为单文件可执行。
- **扩展 ABI**：稳定 C 接口，支持 C/C++ 动态库，全局指令可由 `lax_register_command` 注册给 xen 派发。
- **一键安装 / 自更新**：`x.install.sh` 与 `xen update` 多源自动回退 + SHA256 校验，Gitee 国内镜像自动优先。
- **CI**：六平台产物（x86-64 / arm64 / armv7 / i686 + 两种 bionic）、滚动 `latest` release、Gitee release 附件同步。
- 测试门禁：`make test` 含单元测试、功能测试与 JIT 一致性；另有 ASAN / TSAN 检测目标。

### 里程碑

- 2026-12-09：项目创建，图灵完备初版（分词 / AST / 编译器 / IR / VM / 四平台 JIT）。
- 2026-12-10 ~ 12：扩展语言特性、SLJIT 统一后端、满血标准库、异常与上下文管理、可靠性加固、性能体系。
- 2026-12-11：包管理器 + import 2 + SQL / 注册表（IR v4）、发行版体系、Gitee 镜像、组织门面与官网。

[1.0.0]: https://github.com/rxlang/x-lang/releases/tag/v1.0.0
