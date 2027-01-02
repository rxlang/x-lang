# API 总览

本文档库描述 x-lang 对外可见的接口与用法。这里**只说明接口行为**，不解释内部实现；实现细节请见 [实现文档系列](../Achieve/README.md)。

## 接口分层

x-lang 的对外接口分为四层：

```
┌─────────────────────────────────────────────┐
│ 4. 扩展 ABI（C 接口）—— 用 C/C++ 扩充运行时  │
├─────────────────────────────────────────────┤
│ 3. 标准库模块 —— os / json / re / ast ...   │
├─────────────────────────────────────────────┤
│ 2. 内置函数与类型 —— print / int / chan ... │
├─────────────────────────────────────────────┤
│ 1. 语言本身 —— 语法、运算符、语句、类型系统   │
└─────────────────────────────────────────────┘
```

此外，命令行工具 `xen` 本身也是一层接口（编译、运行、打包、查看 AST/IR）。

## 文档索引

| 层级 | 文档 | 内容 |
|------|------|------|
| 命令行 | [CLI.md](CLI.md) | `xen run/ast/build/init/pack/install/update/cmd` 语法、选项、退出码 |
| 包机制 | [PACKAGES.md](PACKAGES.md) | 清单格式、导出面与 import 2、`.xe` 容器、安装布局、解析顺序、`_x_` 缓存 |
| 语言 | [LANGUAGE.md](LANGUAGE.md) | 词法、数据类型、运算符、表达式、语句、函数、类、类型系统、并发、表达式化语法与声明式特性（第 11 节） |
| 内置 | [BUILTINS.md](BUILTINS.md) | 全局函数、类型对象、反射与元编程接口 |
| 标准库 | [STDLIB.md](STDLIB.md) | 45 个内置模块名的函数与常量（43 个顶层 + `os.path`/`urllib.parse` 2 个子模块名；含满血标准库、能力层与内嵌原生库 `fiso`/`socket`/`openssl`） |
| 类型方法 | [TYPES.md](TYPES.md) | str / list / dict / set / 数值 / 文件 / 通道 / 正则等方法 |
| 扩展 | [EXTENSION.md](EXTENSION.md) | C ABI、注册入口、编译与使用流程 |

## 快速索引

### 命令行

```bash
xen help [-p <n> | -l [关键词] | <key>]
xen run <file.x|脚本名> [--ext so] [--no-opt] [--no-jit] [--trace] [args...]
xen ast <file.x> [--disasm]
xen build <file.x|.> [-o out] [--ext e.cpp] [--no-opt]
xen init <name> [--module]
xen pack build [path] [-o out.xe]
xen install [file.xe] [--local]
xen add @scope/name[@ver] [--local]
xen list [--local]            # 别名 ls
xen remove @scope/name [--local] [--cache]   # 别名 uninstall / rm
xen update
xen cmd list|register <name> <so>|remove <name>
xen version
```

### 常用内置（详见 [BUILTINS.md](BUILTINS.md)）

| 类别 | 接口 |
|------|------|
| 输出/输入 | `print(*args)`、`input([prompt])` |
| 类型 | `int`、`float`、`str`、`bool`、`list`、`tuple`、`set`、`dict`、`range`、`object` |
| 反射 | `type(x)`、`type(name, bases, dict)`（动态建类）、`len(x)`、`isinstance(x, T)`、`issubclass(C, B)`、`getattr/setattr/hasattr`、`dir(x)`、`callable(x)` |
| 序列 | `sorted`、`reversed`、`enumerate`、`zip`、`map`、`filter`、`iter`、`next`、`all`、`any` |
| 元编程 | `compile(src, name, mode)`、`exec(code[, globals])`、`eval(expr[, globals])` |
| 并发 | `make(chan T, n)`、`sleep1ms(n)` |

### 标准库模块（详见 [STDLIB.md](STDLIB.md)）

基础：`sys`、`os`（含 `os.path`）、`system`、`math`、`json`、`time`、`random`、`re`、`argparse`、`ast`、`tokenize`、`cmd`

编码/哈希：`hashlib`、`base64`、`binascii`、`uuid`、`urllib`、`urllib.parse`

数据结构/算法：`struct`、`csv`、`pathlib`、`collections`、`heapq`、`bisect`

函数式/文本：`itertools`、`functools`、`statistics`、`string`、`textwrap`、`datetime`、`shutil`

数据/配置：`sql`、`registry`

能力层：`peg`、`quote`、`cordis`、`util`、`proxy`、`buildgraph`（别名 `incremental`）、`sourcemap`

内嵌原生库：`fiso`、`socket`、`openssl`（与 `xen` 一体编译，无需 `xen add`）

合计 45 个模块名 = 43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名。
另：**`app`（Vue 风格响应式原语）属于语言内核模块**，不计入上述 45 个标准库模块名，详见 [STDLIB.md · 38](STDLIB.md#38-app--vue-风格响应式原语语言内核)。

## 约定

- 文档中 `f(x) -> T` 表示函数签名，`[...]` 表示可选参数，`*` 表示可变参数。
- 未特别说明时，函数出错会抛出语言级异常；VM 会打印错误与调用回溯并以非零状态退出。
- 容器与字符串的下标均为 0 基，`a[-1]` 表示最后一个元素。
