# 贡献者文档

本文档面向 x-lang 的维护者与贡献者，说明开发环境、构建测试流程、代码组织与添加特性的方法。使用者请先阅读 [文档中心](README.md)。

## 1. 开发环境

- 编译器：支持 C++17 的 `g++`（`clang++` 亦可，需设置 `CXX`）
- 构建工具：`make`
- 平台：Linux（代码使用 `dlopen`、`mmap`、`/proc/self/exe` 等 POSIX 接口）
- 可选：交叉编译器（用于构建其他架构的 `xen` 与扩展）

构建命令：

```bash
make                      # 默认 -O2 -std=c++17
make CXX=clang++          # 使用 clang++
make clean && make        # 全量重建
```

`Makefile` 会把 `src/*.cpp` 编译为 `build/*.o`，并生成依赖文件 `build/*.d`（自动追踪头文件改动）。链接参数为 `-ldl -lm -rdynamic`。

## 2. 测试

```bash
# 一键跑全量（C++ 单元 + 功能测试 + 包机制端到端 + JIT/解释器三模式一致性）
make test

# 分档门禁
make test-unit   # 仅 C++ 单元测试
make test-asan   # ASAN + UBSan（内存/未定义行为）
make test-san    # TSAN（线程安全，需重新编译）

# 单独跑某个功能测试
./build/native/xen run tests/exceptions.x
./build/native/xen run tests/sql_registry.x   # SQL + 注册表
./build/native/xen run tests/attributes.x     # 属性元表（__attrs__ 等）
./build/native/xen run tests/hygienic_macros.x # AST 卫生宏
./build/native/xen run tests/methods_extend.x  # extend 扩展方法与 UFCS
./build/native/xen run tests/context_keywords.x # macro/extend 上下文关键字
./build/native/xen run tests/expansion_conflicts.x # 编译期展开冲突（含 tests/conflicts/ 夹具）

# 包机制端到端（init/pack/install/import 2/缓存/build/scripts/扩展 CLI）
sh tests/pkg_e2e.sh

# 语法冒烟测试（解析覆盖用，含故意未定义的名字，不用于通过性判断）
./build/native/xen ast tests/smoke.x          # 输出 AST JSON
./build/native/xen ast tests/smoke.x --disasm # 输出 IR 反汇编

# 调试选项
./build/native/xen run --trace tests/full_test.x
LAX_JIT_STATS=1 ./build/native/xen run tests/full_test.x   # JIT 编译成功/失败统计
LAX_JIT_DUMP=1 ./build/native/xen run tests/full_test.x    # JIT 编译诊断
LAX_SAMPLE=1 ./build/native/xen run tests/full_test.x      # 1ms 采样剖析
LAX_JIT_DENY=OP_LOAD_ATTR ./build/native/xen run tests/jit_semantics.x  # 二分定位
```

新增测试请放在 `tests/` 下，并在提交前用上述命令验证。要长期生效的 `.x` 测试需同时
加入 `Makefile` 的 `test` 目标（功能测试列表 + JIT 一致性列表）；shell 驱动的端到端测试
用 `sh tests/<name>.sh` 的形式挂在 `== 包机制端到端 ==` 之后。改性能相关代码时跑
`bench/`（见 [性能记录](PERF.md)）；改 `raise`/`except`、调用约定或 JIT 时，
JIT 三模式一致性比对是硬性门禁。

## 3. 代码组织与职责

| 文件 | 职责 |
|------|------|
| `src/lexer.{h,cpp}` | 词法：`Token`、关键字表、数字/字符串解析、缩进栈 |
| `src/parser.{h,cpp}` | 递归下降：语句/表达式/类型/模式解析 |
| `src/ast.{h,cpp}` | AST 节点、Visitor、反射字段、JSON dump |
| `src/compiler.{h,cpp}` | 作用域/闭包分析、字节码生成、import、推导式、优化 |
| `src/ir.{h,cpp}` | `Op` 枚举、IR 数据结构、序列化、反汇编 |
| `src/value.h` | `Value` tagged union、控制流哨兵与 `ObjType` |
| `src/obj.{h,cpp}` | 对象结构、引用计数、隐藏类、字典/全局表、内建类型方法、运算与索引 |
| `src/vm.{h,cpp}` | `Frame`、`execute()` 主循环、调用链、异常传播、生成器、模块 |
| `src/jit.{h,cpp}` | `JitEngine`、支持性检查、IC 结构、慢速路径辅助函数 |
| `src/jit_sljit.cpp` | 唯一 JIT 后端：基于 SLJIT 的 `Assembler` 实现（全架构） |
| `src/jit_intrinsics.{h,cpp}` | JIT 内建特化：`Obj::jitIntrinsic` 标记表与 `lax_jit_intrinsic` 快路径（函数/构造器/容器方法） |
| `src/alloc.cpp` | 小对象分配器（mmap 区域 + 尺寸类空闲链表） |
| `src/builtins.cpp` | 内置函数与基础内置模块注册 |
| `src/stdlib.cpp` | 满血标准库模块（json/hashlib/pathlib/…） |
| `src/pegmod.cpp` | `peg` 模块：PEG 组合子解析器与 `GenericNode` 位置节点 |
| `src/quotemod.cpp` | `quote` 模块：准引用片段、模板与 hygienic 重命名 |
| `src/cordismod.cpp` | `cordis` 模块：插件框架（服务/事件/注入/fork/dispose） |
| `src/utilmod.cpp` | `util` 模块：SPI `ServiceLoader` |
| `src/proxymod.cpp` | `proxy` 模块：子类代理、动态代理与 AOP 拦截链 |
| `src/buildgraphmod.cpp` | `buildgraph` / `incremental` 模块：增量构建 DAG、指纹与账本 |
| `src/sourcemapmod.cpp` | `sourcemap` 模块：Source Map v3 生成、VLQ 与位置解码 |
| `src/systemmod.cpp` | `system` 模块：`popen` / `system`（`os.popen` / `os.system` 同实现） |
| `src/native_builtins.cpp`、`src/native/` | 内嵌原生库 `fiso` / `socket` / `openssl`：`registerNativeBuiltin` 直接注册，`src/native/` 含 bionic 条件编译 |
| `src/native_usage_table.h` | 原生函数签名表（由 `x.skills/skills/10-native-libs/SKILL.md` 生成，供 `xen help` 展开） |
| `src/builtin_usage_table.h` | 内置函数 / 类型 / 异常类 / 模块符号 / 内建类型方法签名表（由 `scripts/gen_usage_table.py` 从 `docs/api/{BUILTINS,TYPES,STDLIB}.md` 生成并经运行时枚举交叉校验，供 `xen help` 展开） |
| `src/cli_text.h` | `xen` 统一用法表：CLI 命令、语言语法、内置函数与模块符号、原生函数签名集中定义 |
| `src/cli_style.h` | CLI 颜色输出规则（`NO_COLOR` / 非 TTY 自动降级） |
| `src/usage.{h,cpp}` | 运行时用法查询入口（参数错误提示复用同一张表） |
| `src/sampler.cpp` | `LAX_SAMPLE=1` 的 PC 采样剖析器 |
| `src/ext_api.cpp`、`abi.h` | 扩展 ABI（含全局注册指令 `lax_register_command`） |
| `src/pkg.{h,cpp}` | 包机制：清单读写、`.xe` 容器、`_x_` 缓存、C++ 扩展编译、路径解析 |
| `src/sqlmod.cpp` | `sql` 模块（内嵌 SQLite）与 `registry` 模块（类 Windows 注册表） |
| `src/main.cpp` | xen CLI（run/ast/build/init/pack/install/add/list/remove/search/info/publish/unpublish/update/cmd/help）与动态派发 |
| `third_party/sqlite/` | vendored SQLite amalgamation（公有领域，**必须按 C 编译**） |

架构细节见 [架构文档](ARCHITECTURE.md)。

## 4. 开发约定

- 所有实现位于 `namespace lax`；对外 C 接口位于 `extern "C"`。
- 语言级错误用 `XError`（带文件/行/列），运行时错误用 `RuntimeError`。
- **x-lang 异常不用 C++ `throw` 跨帧传播**：本帧找不到 handler 时写进
  `VM::pendingExc` 并返回 `excMark()` 哨兵，由上一层帧接着找 handler；
  只有穿过 C++ 助手（`callValue`）时才转回 `throw RaisedException`。
  新增任何调用链上的传播点都必须检查 `isExcMark()`，漏掉一处就会把哨兵
  当成普通 `Value` 传进用户代码（见 [VM 实现](Achieve/VM.md) §8.1）。
- 字符串拼接使用 `strfmt()`；AST/IR 的字段列表与访问通过宏统一定义，避免遗漏。
- 新指令必须同步更新：
  1. `ir.h` 的 `Op` 枚举；
  2. `ir.cpp` 的 `opInfo()` 与 `decodeInsn()`；
  3. `vm.cpp` 的 `execute()` 分派；
  4. `ir.cpp` 的 `disassemble()`；
  5. `jit.cpp` 的 `jitSupports()`（若不支持则明确排除）；
  6. 序列化 `serializeIR()` / `deserializeIR()`（若引入新字段）。
- 二进制格式变更必须递增 `serializeIR()` 中的版本号，并保证向后兼容或明确不兼容
  （当前 **v6**：v4 包机制段、v5 仅关键字参数槽 `kwonlyStart`、v6 位置表 `(ip, line, col, endLine, endCol)`；
  `deserializeIR()` 接受 v1–v6 并按版本条件读取，旧版本缺失字段用默认值，`ver > 6` 直接报错）。
- 位置信息统一走 `IRFunc::lineTable`（`IRPos{ip, line, col, endLine, endCol}`，行列 1-based 按码点）：
  反汇编源码范围、运行时错误插入符与 sourcemap 共用，新增代码生成路径时要写入准确范围。
- `third_party/sqlite/sqlite3.c` 必须用 `$(TOOL_CC)` 按 **C** 编译（C++ 编译会因
  `new` 关键字、`void*` 转换等报大量错误），交叉目标要用对应 `$(CROSS)gcc`。
  `sqlite3.o` 同时要链进 `unit_tests`，否则单测链接失败。

## 5. 添加语言特性的流程

以添加一条新语句为例：

1. **词法**：若引入新关键字，加入 `lexer.cpp` 的 `KEYWORDS`；新运算符加入 `readOperator()`。只在特定语句形态生效的词优先做成**语句起始上下文关键字**（如 `macro` / `extend`：不进 `KEYWORDS`，在 `parser.cpp` 的 `parseStmt` 用 `looksLikeXxxDef()` 前瞻分派），避免占用标识符命名空间。
2. **AST**：在 `ast.h` 的 `LAX_AST_NODES` 宏中声明节点，定义字段、`fields()`、`fieldTypes()`、`getField/setField`，并在 `ast.cpp` 中实现 `dump/repr` 支持。
3. **语法**：在 `parser.h` 声明解析函数，在 `parser.cpp` 实现，并接入 `parseStatement()` 或表达式优先级链。
4. **语义**：在 `compiler.cpp` 的 `genStmt()` / `genExpr()` 中加入代码生成；涉及变量作用域时更新 `Scope` 解析；涉及循环控制时更新 `LoopCtx`。编译期展开（宏、`extend`、属性元表）产生的冲突统一走 `Compiler::errConflict()`（`编译期展开冲突：…`，定位到行），不静默覆盖。
5. **IR**：按上文“新指令清单”同步更新。
6. **运行时**：在 `vm.cpp` 实现指令语义；需要对象支持时在 `obj.h/.cpp` 增加对象类型与方法。
7. **JIT**：若该指令出现在可编译函数中，需在 `jitSupports()` 中排除或实现后端原语。
8. **文档**：更新 [特性总览](FEATURES.md)、[API 文档](api/README.md)；实现细节写入 [实现文档](Achieve/README.md)。
9. **测试**：添加 `.x` 测试脚本并验证。

## 6. 添加内置函数或模块

- 全局函数：在 `builtins.cpp` 的 `registerBuiltins()` 中用 `vm.registerBuiltin("name", lambda)` 注册。
- 内置模块：在 `createBuiltinModule()` 中按模块名创建 `ModuleObj`，用 `registerBuiltinInModule()` 注册函数；若新增模块名，还需更新 `compiler.cpp` 的 `isBuiltinModuleName()`。
  - 需要独立源文件时参考 `sqlmod.cpp` / `buildgraphmod.cpp`：导出 `ModuleObj* createXxxModule(VM&)`，
    在 `createBuiltinModule()` 顶部转发并在 `compiler.cpp::isBuiltinModuleName()` 登记（现有 `peg`/`quote`/`cordis`/`util`/`proxy`/`buildgraph`(`incremental`)/`sourcemap` 均如此接入）。
  - 类式 API（`Connection`/`Statement`/`Registry`/`Graph`/`SourceMap` 等）复用 `InstanceObj` + `setMethod` 注册方法，
    句柄存在实例属性里，不新增 `ObjType`——这样与 JIT 完全解耦。
  - **原生方法 lambda 不要捕获裸 `InstanceObj*`/`Value` 临时实例指针**：链式临时对象（如
    `Builder().map_node(...)`、`g.get("x")`）在该调用前可能已被释放。把状态放进
    `std::shared_ptr` 并让 lambda 只捕获状态（必要时通过 `FuncObj::data` 挂载），别名方法复用只捕获状态的辅助函数。
- 新增包机制相关能力时注意三处联动：`pkg.h`（布局/清单结构）、`ir.cpp`（v4 段序列化）、
  `vm.cpp::builtinModule`（解析顺序：内嵌包 → 项目 → 全局）。
- 内建类型方法：在 `obj.cpp` 对应类型的方法表中添加 `NativeMethod`。
- 新增 JIT 内建特化（覆盖更多内建函数/构造器/方法）：
  1. 在 `jit_intrinsics.h` 的 `JitIntrinsic` 枚举与三个映射函数里登记（函数名 / `ObjType` / 方法名）；
  2. 在 `jit_intrinsics.cpp::lax_jit_intrinsic` 实现快路径——只处理能确认结果的形态，
     关键字参数、参数个数/类型不符、会抛错的边界一律在修改栈前回退 `lax_jit_call`；
  3. 不要按名字猜测：标记挂在 `Obj::jitIntrinsic` 上，用户重绑定/覆盖后自动失效；
  4. 在 `tests/jit_builtins.x` 补断言，并跑 `make test` 三模式一致性。新增枚举项后
     可临时验证 107→N 全部 id 被该测试触发（见 `docs/Achieve/JIT.md` §5.2）。
- JIT 属性/全局 IC 及引用计数内联代码位于 `jit_sljit.cpp`：改写值槽时必须**先给新值补引用、再释放旧对象**
  （旧对象可能是该槽值的唯一持有者）；`g_sharedRefs` 非零时 IC 快路径必须退回慢路径。
- 新增测试放 `tests/` 后，除直接跑通外要加入 `Makefile` 的功能测试列表与 JIT 一致性列表；
  新特性测试：`attributes.x`、`hygienic_macros.x`、`methods_extend.x`、`context_keywords.x`、`expansion_conflicts.x`（配合 `tests/conflicts/*.x` 编译期失败夹具，`make test` 校验 `rc==1` 且含 `编译期展开冲突：` 与指定片段）；
  愿望清单相关测试：`closure_layer.x`、`syntax_wishes.x`、`pkgmodel/main.x`、`peg_parser.x`、`quote_codegen.x`、`dynamic_proxy.x`、`spi_loader.x`、`cordis.x`、`buildgraph.x`、`sourcemap.x`；
  JIT 内建特化测试：`jit_builtins.x`。

## 7. 扩展与平台适配

- 扩展 ABI 见 [扩展 ABI 文档](api/EXTENSION.md)；示例见 `extensions/demo.cpp`。
- 新增 JIT 平台优先在 SLJIT 上游确认支持；本仓库在 `src/jit_sljit.cpp` 中按 `NATIVE64` 区分 32/64 位寄存器分配与值搬运策略；新增架构只需确认 SLJIT 上游支持并按需扩展该分支。不要把 `Assembler` 拆回多份手写汇编后端。
- 交叉编译时，`pkg.cpp` 的 `pkgCompileCxx()` 会按目标平台选择 `aarch64-linux-gnu-g++` 等编译器。
- 扩展可以提供 CLI 指令：导出 `lax_cmd_main(LaxVM*, int, const char**)` 并在
  `lax_extension_register` 里调 `lax_register_command(...)`，由 xen 持久化到 `$X_HOME/cmds.json`。
  **注意**：派发 `xen <name>` 时注册会再次执行，此时 `.so` 已被 `dlopen` 映射，
  任何原地重写该文件的操作都会 SIGSEGV——需要替换就用「临时文件 + rename」。

## 8. 文档规范

- `docs/api/` 只描述**对外接口**：签名、参数、返回值、行为、示例；不要写内部实现。
- `docs/Achieve/` 描述**具体实现**：数据结构、算法、设计取舍。
- 新增特性时两处都要更新，保持接口与实现文档分离。
- 性能相关的改动（基准数据、优化记录、与 CPython 的对照）写入 [性能记录](PERF.md)。
- 改到异常传播、调用约定、JIT 时，同步检查 [VM 实现](Achieve/VM.md) §8、
  [JIT 实现](Achieve/JIT.md) §5.1、[对象模型实现](Achieve/OBJECTS.md) §1 的哨兵说明。
- 改动包机制/IR 版本时，同步更新 [包机制](api/PACKAGES.md)、[IR 实现](Achieve/IR.md) §4.4、
  [打包与扩展实现](Achieve/PACKAGING.md) §6。
- 改 CLI 行为时，同步更新 [命令行接口](api/CLI.md) 与 `xen help` 文本（`src/cli_text.h` 统一用法表；新语法 / 新冲突诊断文案都要登记条目，可用 `xen help <key>` 与 `xen help -l` 验证）。新增或变更内置函数 / 标准库模块符号时，改 `docs/api/{BUILTINS,TYPES,STDLIB}.md` 与 `scripts/gen_usage_table.py` 数据后重新生成 `src/builtin_usage_table.h`（`python3 scripts/gen_usage_table.py --check`，生成器会经运行时枚举交叉校验全覆盖）。
- 改属性 / 宏 / `extend` / UFCS 时，同步检查 [特性总览](FEATURES.md) §12、[语言参考](api/LANGUAGE.md) §5.4/§5.6/§6.7 与 [编译器实现](Achieve/COMPILER.md) §5.10。

## 9. 提交规范

提交信息简述变更内容，例如：

```
x-lang: 新增 switch 语句支持
x-lang: 修复闭包变量捕获的引用计数问题
perf(vm,jit): raise 传播改为跨帧状态位 + 显式回退
docs: 补充并发实现文档
```

提交前确认：

```bash
git status --short
make
make test
./build/native/xen run tests/full_test.x
```

## 10. 发行与版本

### 10.1 发布链路

```
git push (master)  ──▶  CI: build 六平台 + test 门禁
                             │
              ┌──────────────┴───────────────┐
              ▼                              ▼
  GitHub latest release            Gitee 镜像（可选，需 GITEE_TOKEN）
  （release 附件，滚动覆盖）         （release 附件，tag=latest，OpenAPI 上传）
  ├─ xen-linux-{x86_64,aarch64,     └─ 同名 14 个文件
  │   armv7,i686}.tar.gz (+ .sha256)    releases/download/latest/<asset>
  ├─ xen-linux-{aarch64,armv7}-bionic.tar.gz (+ .sha256)
  ├─ xen-docs.tar.gz (+ .sha256)
  └─ latest.json（commit / date / 各资产 sha256）
                             │
              ┌──────────────┴──────────────┐
              ▼                             ▼
      x.install.sh（新装）           xen update（自更新）
  Gitee → 镜像前缀 → 官方         同一源顺序 → sha256 → 替换自身
       → sha256 → 装 xen+x
```

- **测试门禁**：`test` job 未通过不会发布（`release` 依赖 `needs: [build, test]`）。
- **资产命名**：`xen-linux-<arch>[-bionic].tar.gz`，包内可执行文件名必须是 `xen`
  （`xen update` 与 `x.install.sh` 都按这个名字找；找不到会回退找旧的 `lax`）。
- **`latest.json`**：`release` job 生成，含 `commit` 与每个资产的 `sha256`/`size`。
  这是给外部工具（`xen update`、`x.install.sh`、镜像站）用的机器可读清单。
- **镜像前缀**：`XEN_MIRRORS` / `LAX_MIRRORS` 形如 `https://ghfast.top/`，实现方式是把
  镜像前缀拼在完整官方 URL 前（`<mirror><https://github.com/...>`），因此镜像站只需
  做普通反向代理即可。
- **Gitee 国内镜像**：仓库 <https://gitee.com/gitrtcn/x-lang>，产物作为 **release 附件**
  上传（`tag=latest`），URL 与 GitHub 同构：
  `https://gitee.com/gitrtcn/x-lang/releases/download/latest/<asset>`（匿名可下载）。
  - 启用条件：仓库 secrets 配置 `GITEE_TOKEN`（Gitee 私人令牌，勾选 `projects` 权限）。
    未配置时 `gitee` job 打印一行提示后跳过，不影响 GitHub 发布。
  - 同步方式：`gitee` job 用 Gitee OpenAPI —— `GET /releases/tags/latest` 取 release
    （不存在则 `POST /releases` 创建）→ `GET /releases/<id>/attach_files` 列出旧附件并
    逐个 `DELETE` → 逐个 `POST .../attach_files` 上传本次产物。
  - **为什么是附件**（试错结论）：
    - 走「推 `assets` 分支 + `raw/<ref>/dist/`」不可行——Gitee 侧的「GitHub 自动同步」
      会把与上游不一致的分支删掉（实测推上去的分支几分钟后消失），`raw/...` 随即 404；
      用 tag 也一样，同步会覆盖同名 tag。
    - 也不 clone Gitee 仓库再重建分支：反方向要拉 master 完整历史（`sqlite3.c`、sljit
      等大文件），从 GitHub runner 到 Gitee 会慢到把 job 挂死。
    - 附件是独立数据：不占 git 历史、不受镜像同步影响，且一次 API 调用就位。
  - **必须先去重**：Gitee 允许同名附件共存，`releases/download/<tag>/<name>` 只指向其中一个。
    所以上传前把该 release 的旧附件全部删掉，保证下载 URL 始终是本次构建。
  - **已知不稳定**：附件的 CDN（`foruda.gitee.com`）偶发 502/超时。客户端（`x.install.sh`、
    `xen update`）对每个文件按源回退，`.sha256` 也可来自其它源，因此单次抖动不影响安装。

### 10.2 版本号与构建标识

- `xen version` 打印 `xen <版本> (x-lang)` + 编译时注入的 `commit` 与日期
  （`Makefile` 从 `git rev-parse` 取，`-DLAX_COMMIT=`）。
- 发布产物与源码是否对应，看 `BUILD_INFO.txt` 里的 `commit=`；`scripts/update.sh`
  用它判断「拿到的包是不是当前提交构建的」，避免 CDN 缓存旧包造成误判。

### 10.3 手动验证发布产物

```bash
# 1. 造「假 Gitee 镜像」目录：<root>/releases/download/latest/<asset>（与线上路径一致）
G=/tmp/gt; rm -rf $G; mkdir -p $G/releases/download/latest /tmp/gtpkg
cp build/native/xen /tmp/gtpkg/xen && echo commit=test > /tmp/gtpkg/BUILD_INFO.txt
tar -czf $G/releases/download/latest/xen-linux-x86_64.tar.gz -C /tmp/gtpkg xen BUILD_INFO.txt
(cd $G/releases/download/latest && sha256sum xen-linux-x86_64.tar.gz > xen-linux-x86_64.tar.gz.sha256)

# 2. 起本地 HTTP 服务扮演 Gitee
(cd $G && python3 -m http.server 8897 &)   # 仅测试用，记得事后关掉

# 3. 走 Gitee 源安装
XEN_GITEE_BASE="http://127.0.0.1:8897" sh x.install.sh --prefix /tmp/xtest --no-path

# 4. 走 Gitee 源自更新（也可用 XEN_MIRRORS 扮演镜像前缀）
XEN_GITEE_BASE="http://127.0.0.1:8897" /tmp/xtest/bin/xen update
```

两条路径都应打印 `sha256 校验通过`；`sh x.install.sh --print-sources` 可先确认源顺序。
若来源里缺 `.sha256` 或校验不符，安装脚本会失败、`xen update` 会继续下一个源——
这是有意的：宁可装不上，也不要装来路不明的二进制。
