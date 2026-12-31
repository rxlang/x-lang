# x-lang 文档中心

本文档库分为四类：**总览文档**、**API 接口文档**、**API 实现文档**和**贡献者文档**。

## 阅读路线

| 你是…… | 建议从……开始 |
|--------|--------------|
| 想了解语言能做什么 | [特性总览](FEATURES.md) |
| 想写 x-lang 程序 | [API 总览](api/README.md) → [语言参考](api/LANGUAGE.md) → [内置函数](api/BUILTINS.md) → [标准库](api/STDLIB.md) |
| 想打包/分发程序或写模块 | [包机制](api/PACKAGES.md) → [命令行接口](api/CLI.md) → [扩展 ABI](api/EXTENSION.md) |
| 想用 C++ 扩展运行时 | [扩展 ABI](api/EXTENSION.md) |
| 想了解性能表现与调优 | [性能记录](PERF.md) |
| 想理解内部原理 | [架构文档](ARCHITECTURE.md) → [实现文档总览](Achieve/README.md) |
| 想参与开发 | [贡献者文档](CONTRIBUTING.md) |

## 文档约定

- **`api/`** 目录下的文档是**接口文档**：只描述调用者可见的行为——签名、参数、返回值、用法与示例，**不涉及内部实现**。
- **`Achieve/`** 目录下的文档是**实现文档**：描述具体的数据结构、算法、代码生成策略与工程取舍。
- 两者同名时（例如容器方法既在 `api/` 列接口、又在 `Achieve/` 讲实现），以API文档为使用依据，实现文档仅供维护者参考。
- **自动同步**：`docs/` 下的 `.md` 改动 push 后，CI 通过 `WORK_BOT` secret 自动镜像到官网 `rxlang.github.io` 的 `src/content/docs/`，并触发官网重新部署，无需手动同步。

## 总览

- [特性总览](FEATURES.md) — 语言特性、标准库、运行时能力的完整清单
- [架构文档](ARCHITECTURE.md) — 编译管线、IR、VM、JIT、对象模型与打包格式
- [性能记录](PERF.md) — 基准数据、优化落地记录、与 CPython 的对照

## API 接口文档（`api/`）

| 文档 | 内容 |
|------|------|
| [API 总览](api/README.md) | 所有对外接口的索引与分层说明 |
| [命令行接口](api/CLI.md) | `xen` 命令、参数、退出码 |
| [包机制](api/PACKAGES.md) | 清单、导出面与 import 2、`.xe` 容器、安装与解析顺序 |
| [语言参考](api/LANGUAGE.md) | 语法、数据类型、表达式、语句、类型系统、并发 |
| [内置函数](api/BUILTINS.md) | 全局函数、类型对象、反射与元编程接口 |
| [标准库](api/STDLIB.md) | 45 个内置模块名（43 个顶层 + `os.path` / `urllib.parse` 2 个子模块名）：基础 `sys` `os` `system` `math` `json` `time` `random` `re` `argparse` `ast` `tokenize`，满血库 `hashlib` `base64` `uuid` `pathlib` `collections` `sql` `registry` …，能力层 `peg` `quote` `cordis` `util` `proxy` `buildgraph`/`incremental` `sourcemap`，内嵌原生库 `fiso` `socket` `openssl` |
| [内建类型方法](api/TYPES.md) | str / list / dict / set / int / float / file / chan / regex 等方法 |
| [扩展 ABI](api/EXTENSION.md) | C 接口、`lax_extension_register`、编译与打包 |

## API 实现文档（`Achieve/`）

| 文档 | 内容 |
|------|------|
| [实现文档总览](Achieve/README.md) | 模块对应表与实现层次 |
| [词法与语法分析](Achieve/LEXER_PARSER.md) | 分词、缩进、关键字、递归下降、运算符优先级 |
| [AST 实现](Achieve/AST.md) | 节点体系、X 宏、Visitor、反射与 dump |
| [编译器实现](Achieve/COMPILER.md) | 作用域、闭包、代码生成、import、推导式、优化 |
| [IR 与序列化](Achieve/IR.md) | 指令集、程序结构、二进制格式、反汇编 |
| [VM 实现](Achieve/VM.md) | 执行帧、主循环、调用链、异常传播与回溯、生成器 |
| [JIT 实现](Achieve/JIT.md) | 热点探测、指令子集、IC、慢速路径助手、异常通道 |
| [对象模型实现](Achieve/OBJECTS.md) | 值表示与哨兵、引用计数、隐藏类、字典/全局表布局 |
| [标准库实现](Achieve/STDLIB.md) | 单文件库选型、模块接入、满血模块与能力层实现要点 |
| [SQL 与注册表实现](Achieve/SQL_REGISTRY.md) | SQLite 接入、句柄与实例、注册表键值模型、WAL、项目注册表播种 |
| [并发实现](Achieve/CONCURRENCY.md) | `go`、`chan`、`select`、`await`、`defer` 的运行时支撑 |
| [打包与扩展实现](Achieve/PACKAGING.md) | IR 序列化、`xen build` 自拼接、`.so` 加载与内嵌、`.xe` 容器、清单与锁、`_x_/` 缓存 |
| [可靠性改造记录](Achieve/RELIABILITY.md) | 并发安全 / 类型语义 / JIT 正确性 / 测试体系 |

## 贡献者文档

- [贡献者文档](CONTRIBUTING.md) — 环境准备、构建、测试、代码风格、添加特性的流程
