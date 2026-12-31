# API 实现文档总览

本目录描述 x-lang 各模块的**具体实现**：数据结构、算法、代码生成策略与工程取舍。对外接口行为请见 [API 文档](../api/README.md)。

## 实现层次

```
前端          lexer → parser → ast
                              ↓
中端          compiler（作用域/闭包/代码生成/优化）
                              ↓
IR            ir（指令集/程序结构/序列化）
                       ↓              ↓
后端          vm（解释执行）      jit（本地代码生成）
                       ↘              ↙
运行时支撑    obj（对象模型） / builtins / stdlib / sqlmod / 能力层模块 / ext_api / pkg
```

## 文档索引

| 文档 | 对应源码 | 内容 |
|------|----------|------|
| [词法与语法分析](LEXER_PARSER.md) | `lexer.{h,cpp}`、`parser.{h,cpp}` | Token 结构、缩进栈、关键字、递归下降、运算符优先级（含 `?.`/`??`）、f-string 分段 |
| [AST 实现](AST.md) | `ast.{h,cpp}` | 节点基类、X 宏节点清单、Visitor 双分发、反射字段、JSON dump、`GenericNode` 通用位置节点 |
| [编译器实现](COMPILER.md) | `compiler.{h,cpp}` | 函数上下文树、作用域解析、闭包 cell/free、代码生成、import、推导式、模式匹配、优化 |
| [IR 与序列化](IR.md) | `ir.{h,cpp}` | Op 指令集、操作数编码、IRProgram 结构、二进制序列化（当前 v6）、位置表、反汇编 |
| [VM 实现](VM.md) | `vm.{h,cpp}` | Frame 布局、execute 主循环、调用链（callValueImpl/callFast/callFunction/execFrame）、参数绑定、异常传播（待传播槽 + `excMark()`）、生成器、模块加载、回溯 |
| [JIT 实现（SLJIT）](JIT.md) | `jit.{h,cpp}`、`jit_sljit.cpp`、`third_party/sljit/` | 热点探测、可编译子集、SLJIT 寄存器/调用约定、属性/全局 IC、慢速路径助手、异常通道、语义一致性要点 |
| [对象模型实现](OBJECTS.md) | `value.h`、`obj.{h,cpp}`、`builtins.cpp` | Value tagged union 与哨兵、引用计数、ObjType、HashIndex/GlobalTable/Shape、方法表、内建类型方法、内置模块注册 |
| [标准库与能力层实现](STDLIB.md) | `stdlib.cpp`、`builtins.cpp`、`systemmod.cpp`、`native_builtins.cpp`、`native/`、`pegmod.cpp`、`quotemod.cpp`、`cordismod.cpp`、`utilmod.cpp`、`proxymod.cpp`、`buildgraphmod.cpp`、`sourcemapmod.cpp`、`third_party/nlohmann/`、`third_party/xhash/` | 单文件库选型、模块接入钩子、InstanceObj 类式对象、满血模块与能力层（peg/quote/cordis/util/proxy/buildgraph/sourcemap）实现要点、内嵌原生库注册、测试验证 |
| [SQL 与注册表实现](SQL_REGISTRY.md) | `sqlmod.cpp`、`third_party/sqlite/` | SQLite amalgamation 接入、Connection/Statement 句柄、注册表键值模型、WAL 与每进程连接、项目注册表播种 |
| [并发实现](CONCURRENCY.md) | `compiler.cpp`、`vm.cpp`、`obj.h/.cpp` | go/chan/select/await/defer 的编译与运行时实现、线程安全 |
| [打包与扩展实现](PACKAGING.md) | `main.cpp`、`pkg.cpp`、`ext_api.cpp`、`abi.h`、`ir.cpp` | IR 序列化落盘、自拼接打包、嵌入模式启动、dlopen 与内嵌扩展、`.xe` 容器、清单/锁文件、`_x_/` 缓存、全局注册指令 |
| [可靠性改造记录](RELIABILITY.md) | 跨模块 | 并发安全/类型语义/JIT 正确性/测试体系的改造动机与做法 |

## 阅读建议

1. 先读 [架构文档](../ARCHITECTURE.md) 建立全局视图；
2. 按「前端 → 中端 → IR → 后端 → 运行时支撑」顺序阅读；
3. 结合源码中的注释交叉验证，实现文档描述设计意图，源码是最终事实来源。
