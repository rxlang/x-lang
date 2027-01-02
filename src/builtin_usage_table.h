// builtin_usage_table.h — 由 scripts/gen_usage_table.py 生成的内置函数 / 类型 / 模块符号用法表
//
// 数据源：docs/api/BUILTINS.md（全局内置函数与类型）、docs/api/TYPES.md（内建类型方法）、
//        docs/api/STDLIB.md（标准库与能力层模块符号，逐条核对写入生成器数据）。
// 这是 cli_text.h 之外的第二张符号表：
//   · cli_text.h 把它展开进同一张用法表，供 `xen help <key>` 查询；
//   · 参数错误提示可经 usageOf(key) 复用准确签名。
// key 约定：内置函数/类型 = 名字；模块符号 = 模块.名；类型方法 = 运行时类型名.方法
//（如 str.upper / file.read / Graph.topo，与 type(x) 显示一致）。
// 重新生成：python3 scripts/gen_usage_table.py [--check]（文档变更后运行会覆盖本文件）。
#pragma once

inline const char kD_input[] = R"HELP(用法:
  input([prompt]) -> str

向 stdout 输出可选提示，从 stdin 读取一行并返回（去掉行尾换行）。纯 EOF（没有读到任何字符）抛 `EOFError`；管道无尾换行时返回已读内容。)HELP";
inline const char kD_open[] = R"HELP(用法:
  open(path, mode="r") -> file

打开文件，返回文件对象；方法见 内建类型方法。

示例:
  f = open("data.txt", "w")
  f.write("hello")
  f.close())HELP";
inline const char kD_print[] = R"HELP(用法:
  print(*values, sep=" ", end="\n") -> None

将各值转为字符串后输出，默认以空格分隔、以换行结尾。

示例:
  print("a", 1, True)             # a 1 True
  print("x", "y", sep="-")        # x-y
  print("no newline", end=""))HELP";

#define XEN_BUILTIN_USAGE_ROWS(X) \
    X("App.html", "App.html", "当前 HTML 属性", nullptr) \
    X("App.mount", "App.mount(sel)", "渲染挂载，返回根 VNode", nullptr) \
    X("Applicative", "Applicative", "类型类协议（ap/pure 方法）", nullptr) \
    X("ArgumentParser.add_argument", "ArgumentParser.add_argument(flag_or_name, ...)", "声明参数（支持 --name / -n --name / 位置参数；help/type/default/action/required/choices/dest）", nullptr) \
    X("ArgumentParser.parse_args", "ArgumentParser.parse_args([argv_list])", "解析参数，返回参数命名空间（缺省取 sys.argv[1:]）", nullptr) \
    X("ArithmeticError", "ArithmeticError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("AssertionError", "AssertionError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("AttributeError", "AttributeError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("Boolean", "Boolean(x)", "装箱类型：创建带 .value 属性的包装实例", nullptr) \
    X("Connection.close", "Connection.close()", "关闭连接", nullptr) \
    X("Connection.exec", "Connection.exec(sql)", "执行 DDL/DML", nullptr) \
    X("Connection.prepare", "Connection.prepare(sql)", "预编译语句 → Statement", nullptr) \
    X("Connection.query", "Connection.query(sql)", "查询，返回字典列表", nullptr) \
    X("Context.bail", "Context.bail(...)", "返回首个非 None", nullptr) \
    X("Context.dispose", "Context.dispose()", "释放作用域（effect 清理器逆序执行）", nullptr) \
    X("Context.effect", "Context.effect(cb)", "登记清理器（cb 返回函数或带 dispose() 的对象）", nullptr) \
    X("Context.emit", "Context.emit(event, *args)", "同步派发事件", nullptr) \
    X("Context.fork", "Context.fork()", "派生子作用域", nullptr) \
    X("Context.get", "Context.get(name, default=None)", "读服务（沿父链继承）", nullptr) \
    X("Context.has", "Context.has(name)", "服务是否存在", nullptr) \
    X("Context.inject", "Context.inject(deps, cb, config=None)", "依赖注入：服务齐备才运行", nullptr) \
    X("Context.logger", "Context.logger(name=\"cordis\")", "取 logger（info/warn/error/debug）", nullptr) \
    X("Context.off", "Context.off([event[, fn]])", "解除监听", nullptr) \
    X("Context.on", "Context.on(event, fn, prepend=False)", "事件监听，返回可 dispose() 的句柄", nullptr) \
    X("Context.once", "Context.once(event, fn)", "一次性监听", nullptr) \
    X("Context.parallel", "Context.parallel(...)", "并行派发并收集返回值", nullptr) \
    X("Context.plugin", "Context.plugin(plugin, config=None, deps=None)", "在子上下文运行插件，返回 Fork", nullptr) \
    X("Context.provide", "Context.provide(name[, v])", "提供服务", nullptr) \
    X("Context.require", "Context.require(name)", "取必需服务（缺失抛 LookupError）", nullptr) \
    X("Context.serial", "Context.serial(...)", "串行派发并收集返回值", nullptr) \
    X("Context.set", "Context.set(name, v)", "写服务", nullptr) \
    X("Counter.get", "Counter.get(k[, default])", "取计数（缺失返回 default）", nullptr) \
    X("Counter.items", "Counter.items()", "键值对视图", nullptr) \
    X("Counter.keys", "Counter.keys()", "键视图", nullptr) \
    X("Counter.most_common", "Counter.most_common([n])", "按频次降序取前 n 项", nullptr) \
    X("Counter.total", "Counter.total()", "计数总和", nullptr) \
    X("Counter.values", "Counter.values()", "值视图", nullptr) \
    X("Double", "Double(x)", "装箱类型：创建带 .value 属性的包装实例", nullptr) \
    X("Exception", "Exception(*args)", "内建异常类，根类", nullptr) \
    X("Fragment.indent", "Fragment.indent(n)", "整体缩进 n", nullptr) \
    X("Fragment.lang", "Fragment.lang", "片段语言属性", nullptr) \
    X("Fragment.lines", "Fragment.lines()", "行列表", nullptr) \
    X("Fragment.render", "Fragment.render(indent)", "按缩进渲染", nullptr) \
    X("Fragment.rewrite", "Fragment.rewrite(mapping)", "标识符重写", nullptr) \
    X("Fragment.text", "Fragment.text", "片段文本属性", nullptr) \
    X("Functor", "Functor", "类型类协议（map 方法）；isinstance(x, Functor) 结构化检查", nullptr) \
    X("Grammar.entry", "Grammar.entry", "入口规则属性", nullptr) \
    X("Grammar.name", "Grammar.name", "语法名属性", nullptr) \
    X("Grammar.names", "Grammar.names()", "规则名列表", nullptr) \
    X("Grammar.parse", "Grammar.parse(text, filename=...)", "按语法解析文本", nullptr) \
    X("Grammar.rule", "Grammar.rule(name)", "取命名规则（可再组合、可 parse）", nullptr) \
    X("Graph.add", "Graph.add(id, inputs=[], outputs=[], deps=[], stamp=\"\", meta=None, action=None)", "添加构建节点（node() 同义）", nullptr) \
    X("Graph.build", "Graph.build(executor, ledger=..., force=False, targets=None, verify=True)", "按拓扑只执行脏节点", nullptr) \
    X("Graph.clean", "Graph.clean(ledger=...)", "清空全部产物与账本条目", nullptr) \
    X("Graph.dependencies", "Graph.dependencies(id)", "依赖列表", nullptr) \
    X("Graph.dependents", "Graph.dependents(id)", "反向依赖列表", nullptr) \
    X("Graph.edges", "Graph.edges()", "边列表", nullptr) \
    X("Graph.fingerprint", "Graph.fingerprint(id)", "节点指纹（sha256）", nullptr) \
    X("Graph.get", "Graph.get(id)", "取节点", nullptr) \
    X("Graph.has", "Graph.has(id)", "节点是否存在", nullptr) \
    X("Graph.ids", "Graph.ids()", "全部节点 id", nullptr) \
    X("Graph.nodes", "Graph.nodes()", "全部节点", nullptr) \
    X("Graph.plan", "Graph.plan(ledger=..., force=False, targets=None)", "生成构建计划：dirty/clean/order/reasons", nullptr) \
    X("Graph.prune", "Graph.prune(ledger=...)", "回收已删除节点的旧产物", nullptr) \
    X("Graph.remove", "Graph.remove(id)", "删除节点", nullptr) \
    X("Graph.topo", "Graph.topo(targets=None)", "拓扑排序（环路抛 ValueError 并给环路径）", nullptr) \
    X("IOError", "IOError(*args)", "内建异常类，父类 OSError", nullptr) \
    X("ImportError", "ImportError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("IndexError", "IndexError(*args)", "内建异常类，父类 LookupError", nullptr) \
    X("Integer", "Integer(x)", "装箱类型：创建带 .value 属性的包装实例", nullptr) \
    X("KeyError", "KeyError(*args)", "内建异常类，父类 LookupError", nullptr) \
    X("KeyboardInterrupt", "KeyboardInterrupt(*args)", "内建异常类，父类 Exception", nullptr) \
    X("Ledger.build_id", "Ledger.build_id()", "账本记录的 build_id", nullptr) \
    X("Ledger.clear", "Ledger.clear()", "清空", nullptr) \
    X("Ledger.entries", "Ledger.entries()", "全部条目", nullptr) \
    X("Ledger.get", "Ledger.get(id)", "取条目", nullptr) \
    X("Ledger.load", "Ledger.load()", "加载账本", nullptr) \
    X("Ledger.remove", "Ledger.remove(id)", "删条目", nullptr) \
    X("Ledger.save", "Ledger.save()", "保存账本", nullptr) \
    X("Lock", "Lock()", "创建可重入互斥锁，用于保护 goroutine 间的共享可变状态", nullptr) \
    X("LookupError", "LookupError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("Monad", "Monad", "类型类协议（bind 方法）；Monad.then_(m, f) 分发 then", nullptr) \
    X("NameError", "NameError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("Namespace.get", "Namespace.get(key[, default])", "读选项", nullptr) \
    X("Namespace.keys", "Namespace.keys()", "选项名列表", nullptr) \
    X("Namespace.set", "Namespace.set(key, value)", "写选项", nullptr) \
    X("NotImplementedError", "NotImplementedError(*args)", "内建异常类，父类 RuntimeError", nullptr) \
    X("OSError", "OSError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("OverflowError", "OverflowError(*args)", "内建异常类，父类 ArithmeticError", nullptr) \
    X("Path.exists", "Path.exists()", "路径是否存在", nullptr) \
    X("Path.is_dir", "Path.is_dir()", "是否为目录", nullptr) \
    X("Path.is_file", "Path.is_file()", "是否为文件", nullptr) \
    X("Path.joinpath", "Path.joinpath(p)", "拼接子路径", nullptr) \
    X("Path.mkdir", "Path.mkdir([parents])", "创建目录（可递归）", nullptr) \
    X("Path.name", "Path.name", "文件名属性", nullptr) \
    X("Path.parent", "Path.parent", "父目录属性", nullptr) \
    X("Path.parts", "Path.parts", "路径各段属性", nullptr) \
    X("Path.read_text", "Path.read_text()", "读文本内容", nullptr) \
    X("Path.stem", "Path.stem", "去扩展名的文件名属性", nullptr) \
    X("Path.suffix", "Path.suffix", "扩展名属性", nullptr) \
    X("Path.unlink", "Path.unlink()", "删除文件", nullptr) \
    X("Path.write_text", "Path.write_text(s)", "写文本内容", nullptr) \
    X("Random.choice", "Random.choice(seq)", "随机取一项", nullptr) \
    X("Random.choices", "Random.choices(seq, k=n)", "随机取 n 项（可重复）", nullptr) \
    X("Random.gauss", "Random.gauss(mu, sigma)", "正态分布随机数", nullptr) \
    X("Random.getrandbits", "Random.getrandbits(k)", "k 位随机整数", nullptr) \
    X("Random.randbytes", "Random.randbytes(n)", "n 字节随机数据", nullptr) \
    X("Random.randint", "Random.randint(a, b)", "[a, b] 随机整数", nullptr) \
    X("Random.random", "Random.random()", "[0, 1) 随机浮点（实例方法，独立状态）", nullptr) \
    X("Random.randrange", "Random.randrange(start[, stop[, step]])", "按 range 语义取随机整数", nullptr) \
    X("Random.sample", "Random.sample(seq, k)", "随机取 k 项（不重复）", nullptr) \
    X("Random.seed", "Random.seed(n)", "重置实例种子（同种子必得同序列）", nullptr) \
    X("Random.shuffle", "Random.shuffle(list)", "原地打乱", nullptr) \
    X("Random.uniform", "Random.uniform(a, b)", "[a, b] 随机浮点", nullptr) \
    X("RecursionError", "RecursionError(*args)", "内建异常类，父类 RuntimeError", nullptr) \
    X("Registry.close", "Registry.close()", "关闭连接", nullptr) \
    X("Registry.delete", "Registry.delete(subkey, name)", "删值（返回是否删除）", nullptr) \
    X("Registry.get", "Registry.get(subkey, name)", "读值", nullptr) \
    X("Registry.keys", "Registry.keys(subkey)", "该键下的值名列表", nullptr) \
    X("Registry.remove", "Registry.remove(subkey)", "删整个键（含子键）", nullptr) \
    X("Registry.set", "Registry.set(subkey, name, value)", "写值（注册表句柄方法）", nullptr) \
    X("Registry.subkeys", "Registry.subkeys(key)", "子键名列表", nullptr) \
    X("RuntimeError", "RuntimeError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("Scope.bind", "Scope.bind(name)", "绑定名字", nullptr) \
    X("Scope.fresh", "Scope.fresh(base)", "生成作用域内唯一名", nullptr) \
    X("Scope.rename", "Scope.rename(dict)", "按映射重命名", nullptr) \
    X("Scope.rewrite", "Scope.rewrite(code, lang=...)", "按作用域重写代码", nullptr) \
    X("ServiceLoader.clear", "ServiceLoader.clear()", "清空", nullptr) \
    X("ServiceLoader.count", "ServiceLoader.count()", "数量", nullptr) \
    X("ServiceLoader.first", "ServiceLoader.first()", "最高优先级实现", nullptr) \
    X("ServiceLoader.get", "ServiceLoader.get(name)", "按名取实现", nullptr) \
    X("ServiceLoader.instances", "ServiceLoader.instances()", "实例列表", nullptr) \
    X("ServiceLoader.load", "ServiceLoader.load(module_or_modules)", "扫描模块命名空间登记实现（幂等，返回新增条数）", nullptr) \
    X("ServiceLoader.names", "ServiceLoader.names()", "名称列表", nullptr) \
    X("ServiceLoader.providers", "ServiceLoader.providers()", "全部实现（按 priority 降序）", nullptr) \
    X("ServiceLoader.register", "ServiceLoader.register(name, provider, priority=0)", "手工登记实现", nullptr) \
    X("SourceMap.add_mapping", "SourceMap.add_mapping(gen_line, gen_col, src_line, src_col, source, name=\"\")", "记录一条映射（行列 1-based；add_mapping0 为 0-based）", nullptr) \
    X("SourceMap.add_node", "SourceMap.add_node(gen_line, gen_col, node, source=None, name=None)", "消费 AST/GenericNode/位置字典打映射（map_node 别名）", nullptr) \
    X("SourceMap.code", "SourceMap.code()", "当前生成代码", nullptr) \
    X("SourceMap.col", "SourceMap.col()", "当前生成列（1-based）", nullptr) \
    X("SourceMap.emit", "SourceMap.emit(text)", "累积生成代码并自动跟踪行列", nullptr) \
    X("SourceMap.emit_line", "SourceMap.emit_line(text=\"\", node=None, ...)", "发射一行并在行首打映射", nullptr) \
    X("SourceMap.emit_node", "SourceMap.emit_node(text, node, ...)", "发射代码并在当前位置打映射", nullptr) \
    X("SourceMap.encode", "SourceMap.encode()", "编码映射", nullptr) \
    X("SourceMap.last_col", "SourceMap.last_col()", "最近一次发射前的列", nullptr) \
    X("SourceMap.last_line", "SourceMap.last_line()", "最近一次发射前的行", nullptr) \
    X("SourceMap.line", "SourceMap.line()", "当前生成行列（1-based）", nullptr) \
    X("SourceMap.mappings", "SourceMap.mappings()", "VLQ 映射串", nullptr) \
    X("SourceMap.mark", "SourceMap.mark(node, ...)", "在当前位置打映射", nullptr) \
    X("SourceMap.names", "SourceMap.names()", "有序 names 表", nullptr) \
    X("SourceMap.save", "SourceMap.save(path, indent=2)", "写 .map 文件", nullptr) \
    X("SourceMap.set_file", "SourceMap.set_file(file)", "设置输出文件名", nullptr) \
    X("SourceMap.set_source_content", "SourceMap.set_source_content(source, content)", "填写 sourcesContent", nullptr) \
    X("SourceMap.set_source_root", "SourceMap.set_source_root(root)", "设置 sourceRoot", nullptr) \
    X("SourceMap.sources", "SourceMap.sources()", "有序 sources 表", nullptr) \
    X("SourceMap.to_dict", "SourceMap.to_dict()", "标准 v3 字典", nullptr) \
    X("SourceMap.to_json", "SourceMap.to_json(indent=0)", "v3 JSON 字符串", nullptr) \
    X("State.errors", "State.errors", "诊断列表", nullptr) \
    X("State.ok", "State.ok", "是否解析成功", nullptr) \
    X("State.reused", "State.reused", "复用 memo 条数", nullptr) \
    X("State.reused_until", "State.reused_until", "复用到的最远码点偏移", nullptr) \
    X("State.update", "State.update(newText, filename=None)", "基于旧快照增量重解析", nullptr) \
    X("State.value", "State.value", "解析结果（node 同义）", nullptr) \
    X("Statement.bind", "Statement.bind(i, v)", "绑定第 i 个参数（0 基）", nullptr) \
    X("Statement.close", "Statement.close()", "释放语句", nullptr) \
    X("Statement.column", "Statement.column(i)", "按下标取列值", nullptr) \
    X("Statement.row", "Statement.row()", "整行 {列名: 值}", nullptr) \
    X("Statement.step", "Statement.step()", "推进到下一行（有行 True / 结束 False）", nullptr) \
    X("StopIteration", "StopIteration(*args)", "内建异常类，父类 Exception", nullptr) \
    X("String", "String(x)", "装箱类型：创建带 .value 属性的包装实例", nullptr) \
    X("Symbol.id", "Symbol.id", "符号 id", nullptr) \
    X("Symbol.name", "Symbol.name", "符号名", nullptr) \
    X("Symbol.refs", "Symbol.refs", "引用位置列表", nullptr) \
    X("Symbol.resolved", "Symbol.resolved", "是否已解析", nullptr) \
    X("Symbol.scope", "Symbol.scope", "作用域", nullptr) \
    X("SystemExit", "SystemExit(*args)", "内建异常类，父类 Exception", nullptr) \
    X("TypeError", "TypeError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("UnboundLocalError", "UnboundLocalError(*args)", "内建异常类，父类 NameError", nullptr) \
    X("UnicodeDecodeError", "UnicodeDecodeError(*args)", "内建异常类，父类 UnicodeError", nullptr) \
    X("UnicodeError", "UnicodeError(*args)", "内建异常类，父类 ValueError", nullptr) \
    X("VNode.fire", "VNode.fire(event, payload)", "同步派发事件并刷新视图", nullptr) \
    X("VNode.html", "VNode.html()", "该节点 HTML（是方法，app.html 才是属性）", nullptr) \
    X("ValueError", "ValueError(*args)", "内建异常类，父类 Exception", nullptr) \
    X("ZeroDivisionError", "ZeroDivisionError(*args)", "内建异常类，父类 ArithmeticError", nullptr) \
    X("abs", "abs(x)", "绝对值", nullptr) \
    X("all", "all(iterable)", "全部为真", nullptr) \
    X("any", "any(iterable)", "任一为真", nullptr) \
    X("ap", "ap(mf, mv)", "Applicative 应用：分发到 mf.ap(mv)", nullptr) \
    X("app.App", "app.App", "应用对象：mount(\"#\") 渲染挂载、.html 属性", nullptr) \
    X("app.Computed", "app.Computed", "计算属性类（__name__ 为 VueComputed）", nullptr) \
    X("app.Reactive", "app.Reactive", "响应式代理类（__name__ 为 VueReactive）", nullptr) \
    X("app.Ref", "app.Ref", "响应式引用类（__name__ 为 VueRef；import class app.Ref 引用）", nullptr) \
    X("app.VNode", "app.VNode", "虚拟节点：html() 方法、fire() 派发事件", nullptr) \
    X("app.computed", "app.computed(fn)", "惰性计算属性：脏检查 + 级联触发（类名 VueComputed）", nullptr) \
    X("app.createApp", "app.createApp(component)", "create_app 的 camelCase 别名", nullptr) \
    X("app.create_app", "app.create_app(component)", "创建组件应用（createApp 别名），component 含 setup/template", nullptr) \
    X("app.defineModel", "app.defineModel(init)", "define_model 的 camelCase 别名", nullptr) \
    X("app.define_model", "app.define_model(init)", "组件双向绑定模型（defineModel 别名）", nullptr) \
    X("app.h", "app.h(tag, props=None, children=None)", "渲染函数 → VNode", nullptr) \
    X("app.is_ref", "app.is_ref(v)", "判断 ref/computed 类响应值", nullptr) \
    X("app.next_tick", "app.next_tick()", "占位（当前实现为同步刷新）", nullptr) \
    X("app.reactive", "app.reactive(dict)", "响应式代理：键级追踪/触发（类名 VueReactive）", nullptr) \
    X("app.ref", "app.ref(v)", "响应式引用：读 r.value 追踪、写触发订阅（类名 VueRef）", nullptr) \
    X("app.watch", "app.watch(src, cb)", "订阅 ref/computed 变化，cb(nv, ov)，返回 stop()", nullptr) \
    X("app.watchEffect", "app.watchEffect(fn)", "watch_effect 的 camelCase 别名", nullptr) \
    X("app.watch_effect", "app.watch_effect(fn)", "立即执行并订阅依赖，返回 stop()（watchEffect 别名）", nullptr) \
    X("argparse.ArgumentParser", "argparse.ArgumentParser([prog], prog=..., description=...)", "创建参数解析器", nullptr) \
    X("ast.AST", "ast.AST", "AST 节点基类标记", nullptr) \
    X("ast.NodeVisitor", "ast.NodeVisitor", "访问者基类：visit 分派 visit_<类型名>", nullptr) \
    X("ast.diagnostic", "ast.diagnostic(src, offset, expected[, filename][, span])", "生成与 peg.parse 同格式诊断串", nullptr) \
    X("ast.dump", "ast.dump(node)", "节点树的 JSON 字符串", nullptr) \
    X("ast.fail", "ast.fail(src, offset, expected[, filename][, span])", "以诊断抛出（自定义 grammar 的统一拒载出口）", nullptr) \
    X("ast.grammars", "ast.grammars()", "已注册语法名列表", nullptr) \
    X("ast.line_col", "ast.line_col(src[, offset])", "码点偏移 → {line, col, offset}（行列 1-based）", nullptr) \
    X("ast.literal_eval", "ast.literal_eval(src)", "解析并求值纯字面量表达式", nullptr) \
    X("ast.nodes", "ast.nodes", "全部内置节点类型名列表", nullptr) \
    X("ast.parse", "ast.parse(src[, filename][, grammar])", "解析源码为 AST 根节点（grammar 可插拔）", nullptr) \
    X("ast.register_grammar", "ast.register_grammar(name, fn)", "注册自定义语法（默认已有 \"x\"）", nullptr) \
    X("ast.walk", "ast.walk(node)", "深度优先收集全部后代节点", nullptr) \
    X("base64.b16decode", "base64.b16decode(data)", "Base16（十六进制）解码", nullptr) \
    X("base64.b16encode", "base64.b16encode(data)", "Base16（十六进制）编码", nullptr) \
    X("base64.b64decode", "base64.b64decode(data)", "Base64 解码", nullptr) \
    X("base64.b64encode", "base64.b64encode(data)", "Base64 编码", nullptr) \
    X("base64.urlsafe_b64decode", "base64.urlsafe_b64decode(data)", "URL 安全 Base64 解码", nullptr) \
    X("base64.urlsafe_b64encode", "base64.urlsafe_b64encode(data)", "URL 安全 Base64 编码", nullptr) \
    X("bin", "bin(n)", "二进制字符串", nullptr) \
    X("binascii.crc32", "binascii.crc32(data)", "CRC32 校验值", nullptr) \
    X("binascii.hexlify", "binascii.hexlify(data)", "字节转十六进制串", nullptr) \
    X("binascii.unhexlify", "binascii.unhexlify(data)", "十六进制串转字节", nullptr) \
    X("bind", "bind(m, f)", "Monad 链接：分发到 m.bind(f)", nullptr) \
    X("bisect.bisect_left", "bisect.bisect_left(a, x)", "二分插入点（左侧）", nullptr) \
    X("bisect.bisect_right", "bisect.bisect_right(a, x)", "二分插入点（右侧）", nullptr) \
    X("bisect.insort_left", "bisect.insort_left(a, x)", "二分插入（左侧）", nullptr) \
    X("bisect.insort_right", "bisect.insort_right(a, x)", "二分插入（右侧）", nullptr) \
    X("bool", "bool(x)", "转布尔（按真值规则）", nullptr) \
    X("buildgraph.DEFAULT_LEDGER", "buildgraph.DEFAULT_LEDGER", "默认账本路径常量", nullptr) \
    X("buildgraph.Graph", "buildgraph.Graph(name=\"graph\")", "增量构建 DAG：add/topo/fingerprint/plan/build", nullptr) \
    X("buildgraph.Ledger", "buildgraph.Ledger(path=\".xen-build.json\")", "构建账本：load/save/get/entries/remove/clear", nullptr) \
    X("buildgraph.build", "buildgraph.build(...)", "走一遍 Graph.build（便捷入口）", nullptr) \
    X("buildgraph.build_id", "buildgraph.build_id()", "当前 xen 可执行文件指纹（编译器变化整图失效）", nullptr) \
    X("buildgraph.clean", "buildgraph.clean(...)", "清空产物与账本（Graph.clean 便捷入口）", nullptr) \
    X("buildgraph.file_fingerprint", "buildgraph.file_fingerprint(path)", "文件指纹", nullptr) \
    X("buildgraph.file_stat", "buildgraph.file_stat(path)", "文件 (mtime, size)", nullptr) \
    X("buildgraph.fingerprints", "buildgraph.fingerprints(paths)", "批量文件指纹", nullptr) \
    X("buildgraph.hash_file", "buildgraph.hash_file(path)", "文件内容 sha256", nullptr) \
    X("buildgraph.plan", "buildgraph.plan(...)", "走一遍 Graph.plan（便捷入口）", nullptr) \
    X("buildgraph.prune", "buildgraph.prune(ledger=...)", "回收已删除节点的旧产物", nullptr) \
    X("buildgraph.xcache_build_id", "buildgraph.xcache_build_id()", "跨缓存 build_id", nullptr) \
    X("bytearray.append", "bytearray.append(b)", "追加一个字节 / 追加多个（元素须在 0..255）", nullptr) \
    X("bytearray.clear", "bytearray.clear()", "清空 / 原地反转", nullptr) \
    X("bytearray.copy", "bytearray.copy()", "拷贝 / 转成 list[int]", nullptr) \
    X("bytearray.count", "bytearray.count(b)", "计数 / 首次出现位置（找不到抛 ValueError）", nullptr) \
    X("bytearray.decode", "bytearray.decode()", "十六进制串 / 按 UTF-8 解码为 str", nullptr) \
    X("bytearray.endswith", "bytearray.endswith(s)", "前缀 / 后缀判断（参数可为 str 或 bytes）", nullptr) \
    X("bytearray.extend", "bytearray.extend(iterable)", "追加一个字节 / 追加多个（元素须在 0..255）", nullptr) \
    X("bytearray.find", "bytearray.find(sub)", "子序列首次出现位置，找不到返回 -1", nullptr) \
    X("bytearray.hex", "bytearray.hex()", "十六进制串 / 按 UTF-8 解码为 str", nullptr) \
    X("bytearray.index", "bytearray.index(b[, start])", "计数 / 首次出现位置（找不到抛 ValueError）", nullptr) \
    X("bytearray.insert", "bytearray.insert(i, b)", "在 i 处插入（下标越界自动夹到两端）", nullptr) \
    X("bytearray.pop", "bytearray.pop([i])", "移除并返回字节（默认末尾）", nullptr) \
    X("bytearray.reverse", "bytearray.reverse()", "清空 / 原地反转", nullptr) \
    X("bytearray.startswith", "bytearray.startswith(p)", "前缀 / 后缀判断（参数可为 str 或 bytes）", nullptr) \
    X("bytearray.to_list", "bytearray.to_list()", "拷贝 / 转成 list[int]", nullptr) \
    X("bytes.append", "bytes.append(b)", "追加一个字节 / 追加多个（元素须在 0..255）", nullptr) \
    X("bytes.clear", "bytes.clear()", "清空 / 原地反转", nullptr) \
    X("bytes.copy", "bytes.copy()", "拷贝 / 转成 list[int]", nullptr) \
    X("bytes.count", "bytes.count(b)", "计数 / 首次出现位置（找不到抛 ValueError）", nullptr) \
    X("bytes.decode", "bytes.decode()", "十六进制串 / 按 UTF-8 解码为 str", nullptr) \
    X("bytes.endswith", "bytes.endswith(s)", "前缀 / 后缀判断（参数可为 str 或 bytes）", nullptr) \
    X("bytes.extend", "bytes.extend(iterable)", "追加一个字节 / 追加多个（元素须在 0..255）", nullptr) \
    X("bytes.find", "bytes.find(sub)", "子序列首次出现位置，找不到返回 -1", nullptr) \
    X("bytes.hex", "bytes.hex()", "十六进制串 / 按 UTF-8 解码为 str", nullptr) \
    X("bytes.index", "bytes.index(b[, start])", "计数 / 首次出现位置（找不到抛 ValueError）", nullptr) \
    X("bytes.insert", "bytes.insert(i, b)", "在 i 处插入（下标越界自动夹到两端）", nullptr) \
    X("bytes.pop", "bytes.pop([i])", "移除并返回字节（默认末尾）", nullptr) \
    X("bytes.reverse", "bytes.reverse()", "清空 / 原地反转", nullptr) \
    X("bytes.startswith", "bytes.startswith(p)", "前缀 / 后缀判断（参数可为 str 或 bytes）", nullptr) \
    X("bytes.to_list", "bytes.to_list()", "拷贝 / 转成 list[int]", nullptr) \
    X("callable", "callable(x)", "是否可调用", nullptr) \
    X("chan.close", "chan.close()", "关闭通道", nullptr) \
    X("chan.recv", "chan.recv()", "阻塞接收（<-ch 等价）", nullptr) \
    X("chan.send", "chan.send(v)", "阻塞发送（v <- ch 等价）", nullptr) \
    X("chan.try_recv", "chan.try_recv()", "非阻塞接收（空时返回 False）", nullptr) \
    X("chan.try_send", "chan.try_send(v)", "非阻塞发送", nullptr) \
    X("chan.v", "chan.v <- ch", "阻塞发送", nullptr) \
    X("chr", "chr(n)", "码点转字符", nullptr) \
    X("cmd.exists", "cmd.exists(name)", "指令是否已注册", nullptr) \
    X("cmd.info", "cmd.info(name)", "单条指令字典（不存在返回 None）", nullptr) \
    X("cmd.list", "cmd.list()", "全部已注册指令 [{name, help, kind, path}, ...]", nullptr) \
    X("cmd.registry_path", "cmd.registry_path()", "指令注册表文件路径（$X_HOME/cmds.json）", nullptr) \
    X("cmd.remove", "cmd.remove(name)", "移除一条指令（so 型顺带删 .so）", nullptr) \
    X("collections.Counter", "collections.Counter(iterable)", "计数器：get/keys/values/items/most_common/total，下标缺失为 0", nullptr) \
    X("collections.deque", "collections.deque([iterable][, maxlen])", "双端队列：append/appendleft/pop/popleft/clear/to_list", nullptr) \
    X("compile", "compile(src, filename, mode)", "把源码编译为代码对象；mode 为 \"exec\" 或 \"eval\"", nullptr) \
    X("cordis.Context", "cordis.Context()", "插件上下文：服务注册表 / 事件 / effect / plugin / inject", nullptr) \
    X("csv.read", "csv.read(text[, delimiter])", "CSV 文本解析为二维列表", nullptr) \
    X("csv.write", "csv.write(rows)", "二维列表序列化为 CSV 字符串（自动引号转义）", nullptr) \
    X("date.day", "date.day", "日属性", nullptr) \
    X("date.isoformat", "date.isoformat()", "ISO 8601 字符串", nullptr) \
    X("date.month", "date.month", "月属性", nullptr) \
    X("date.strftime", "date.strftime(fmt)", "按格式串输出", nullptr) \
    X("date.timestamp", "date.timestamp()", "时间戳", nullptr) \
    X("date.year", "date.year", "年属性", nullptr) \
    X("datetime.date", "datetime.date(y, m, d)", "日期对象：year/month/day、strftime、isoformat", nullptr) \
    X("datetime.datetime", "datetime.datetime(y, m, d[, h, min, s])", "日期时间对象：含 hour/minute/second", nullptr) \
    X("datetime.day", "datetime.day", "日属性", nullptr) \
    X("datetime.hour", "datetime.hour", "时属性", nullptr) \
    X("datetime.isoformat", "datetime.isoformat()", "ISO 8601 字符串", nullptr) \
    X("datetime.minute", "datetime.minute", "分属性", nullptr) \
    X("datetime.month", "datetime.month", "月属性", nullptr) \
    X("datetime.now", "datetime.now()", "当前时刻（datetime）", nullptr) \
    X("datetime.second", "datetime.second", "秒属性", nullptr) \
    X("datetime.strftime", "datetime.strftime(fmt)", "按格式串输出", nullptr) \
    X("datetime.timedelta", "datetime.timedelta(days, seconds)", "时间差：days/seconds/total_seconds()", nullptr) \
    X("datetime.timestamp", "datetime.timestamp()", "时间戳", nullptr) \
    X("datetime.today", "datetime.today()", "今天（date）", nullptr) \
    X("datetime.year", "datetime.year", "年属性", nullptr) \
    X("delattr", "delattr(obj, name)", "删除属性（等价 del obj.name，属性不存在抛 AttributeError）", nullptr) \
    X("deque.append", "deque.append(x)", "右端追加", nullptr) \
    X("deque.appendleft", "deque.appendleft(x)", "左端追加", nullptr) \
    X("deque.clear", "deque.clear()", "清空", nullptr) \
    X("deque.pop", "deque.pop()", "右端弹出", nullptr) \
    X("deque.popleft", "deque.popleft()", "左端弹出", nullptr) \
    X("deque.to_list", "deque.to_list()", "转为列表", nullptr) \
    X("dict", "dict(x)", "构造字典", nullptr) \
    X("dict.clear", "dict.clear()", "清空/浅拷贝", nullptr) \
    X("dict.copy", "dict.copy()", "清空/浅拷贝", nullptr) \
    X("dict.get", "dict.get(key[, default])", "取值，不存在返回默认值", nullptr) \
    X("dict.items", "dict.items()", "键/值/键值对视图", nullptr) \
    X("dict.keys", "dict.keys()", "键/值/键值对视图", nullptr) \
    X("dict.pop", "dict.pop(key[, default])", "删除并返回；default 可位置传参或 default= 关键字传入，缺省且键不存在时抛 KeyError", nullptr) \
    X("dict.popitem", "dict.popitem()", "删除并返回；default 可位置传参或 default= 关键字传入，缺省且键不存在时抛 KeyError", nullptr) \
    X("dict.setdefault", "dict.setdefault(key[, default])", "不存在时设置默认值", nullptr) \
    X("dict.update", "dict.update(other)", "批量更新", nullptr) \
    X("dict.values", "dict.values()", "键/值/键值对视图", nullptr) \
    X("dir", "dir([obj])", "可用名字/属性列表；对模块包含常量、函数、类、interface、concept 与类型别名", nullptr) \
    X("enumerate", "enumerate(iterable[, start])", "产生 (index, value)", nullptr) \
    X("eval", "eval(expr[, globals])", "求值表达式并返回结果", nullptr) \
    X("exec", "exec(code[, globals])", "执行代码对象", nullptr) \
    X("ffi.load", "ffi.load(path)", "dlopen 加载 ABI2 扩展 .so", nullptr) \
    X("ffi.loaded", "ffi.loaded()", "已加载扩展列表", nullptr) \
    X("file.read", "file.read([size])", "读取内容（可选字节数）；含 'b' 的二进制模式返回 bytearray，文本模式返回 str", nullptr) \
    X("file.readline", "file.readline()", "读一行/全部行；二进制模式同样返回 bytearray", nullptr) \
    X("file.readlines", "file.readlines()", "读一行/全部行；二进制模式同样返回 bytearray", nullptr) \
    X("file.write", "file.write(data)", "写入 str；传入 bytearray / bytes 时按原始字节写入（可直接写二进制下载内容）", nullptr) \
    X("filter", "filter(fn, iterable)", "过滤", nullptr) \
    X("float", "float(x)", "转浮点数", nullptr) \
    X("float.is_integer", "float.is_integer()", "是否为整数值", nullptr) \
    X("fmap", "fmap(f, box)", "Functor 映射：分发到 box.map(f)（f 第 1 参、容器第 2 参）", nullptr) \
    X("format", "format(value[, spec])", "格式化", nullptr) \
    X("functools.partial", "functools.partial(fn, *args, **kwargs)", "偏函数：预绑部分参数", nullptr) \
    X("functools.reduce", "functools.reduce(fn, iterable[, initial])", "折叠归约", nullptr) \
    X("getattr", "getattr(obj, name[, default])", "读取属性", nullptr) \
    X("globals", "globals()", "全局/模块变量", nullptr) \
    X("hasattr", "hasattr(obj, name)", "属性是否存在", nullptr) \
    X("hash", "hash(x)", "哈希值", nullptr) \
    X("hash.copy", "hash.copy()", "复制当前哈希状态", nullptr) \
    X("hash.digest", "hash.digest()", "二进制字节摘要", nullptr) \
    X("hash.hexdigest", "hash.hexdigest()", "十六进制摘要（小写）", nullptr) \
    X("hash.update", "hash.update(data)", "追加数据（哈希对象方法，md5/sha1/sha256/sha512 返回值）", nullptr) \
    X("hashlib.algorithms_available", "hashlib.algorithms_available", "可用算法名列表", nullptr) \
    X("hashlib.md5", "hashlib.md5(data)", "创建 MD5 哈希对象（update/hexdigest/digest/copy）", nullptr) \
    X("hashlib.md5_hex", "hashlib.md5_hex(data)", "一次性返回 MD5 十六进制摘要", nullptr) \
    X("hashlib.sha1", "hashlib.sha1(data)", "创建 SHA1 哈希对象", nullptr) \
    X("hashlib.sha1_hex", "hashlib.sha1_hex(data)", "一次性返回 SHA1 十六进制摘要", nullptr) \
    X("hashlib.sha256", "hashlib.sha256(data)", "创建 SHA256 哈希对象", nullptr) \
    X("hashlib.sha256_hex", "hashlib.sha256_hex(data)", "一次性返回 SHA256 十六进制摘要", nullptr) \
    X("hashlib.sha512", "hashlib.sha512(data)", "创建 SHA512 哈希对象", nullptr) \
    X("hashlib.sha512_hex", "hashlib.sha512_hex(data)", "一次性返回 SHA512 十六进制摘要", nullptr) \
    X("heapq.heapify", "heapq.heapify(list)", "原地堆化", nullptr) \
    X("heapq.heappop", "heapq.heappop(heap)", "出堆（最小项）", nullptr) \
    X("heapq.heappush", "heapq.heappush(heap, item)", "入堆", nullptr) \
    X("heapq.nlargest", "heapq.nlargest(n, it)", "n 个最大项", nullptr) \
    X("heapq.nsmallest", "heapq.nsmallest(n, it)", "n 个最小项", nullptr) \
    X("hex", "hex(n)", "十六进制字符串", nullptr) \
    X("id", "id(x)", "对象标识", nullptr) \
    X("incremental.DEFAULT_LEDGER", "incremental.DEFAULT_LEDGER", "同 buildgraph.DEFAULT_LEDGER", nullptr) \
    X("incremental.Graph", "incremental.Graph(name=\"graph\")", "同 buildgraph.Graph（别名模块）", nullptr) \
    X("incremental.Ledger", "incremental.Ledger(path=\".xen-build.json\")", "同 buildgraph.Ledger（别名模块）", nullptr) \
    X("incremental.build", "incremental.build(...)", "同 buildgraph.build（别名模块）", nullptr) \
    X("incremental.build_id", "incremental.build_id()", "同 buildgraph.build_id（别名模块）", nullptr) \
    X("incremental.clean", "incremental.clean(...)", "同 buildgraph.clean（别名模块）", nullptr) \
    X("incremental.file_fingerprint", "incremental.file_fingerprint(path)", "同 buildgraph.file_fingerprint（别名模块）", nullptr) \
    X("incremental.file_stat", "incremental.file_stat(path)", "同 buildgraph.file_stat（别名模块）", nullptr) \
    X("incremental.fingerprints", "incremental.fingerprints(paths)", "同 buildgraph.fingerprints（别名模块）", nullptr) \
    X("incremental.hash_file", "incremental.hash_file(path)", "同 buildgraph.hash_file（别名模块）", nullptr) \
    X("incremental.plan", "incremental.plan(...)", "同 buildgraph.plan（别名模块）", nullptr) \
    X("incremental.prune", "incremental.prune(ledger=...)", "同 buildgraph.prune（别名模块）", nullptr) \
    X("incremental.xcache_build_id", "incremental.xcache_build_id()", "同 buildgraph.xcache_build_id（别名模块）", nullptr) \
    X("input", "input([prompt]) -> str", "向 stdout 输出可选提示，从 stdin 读取一行并返回（去掉行尾换行）。纯 EOF（没有读到任何字符）抛 EOFError；管道无尾换行时返回已读内容", kD_input) \
    X("int", "int(x)", "转整数；支持整数、浮点、布尔、数字字符串", nullptr) \
    X("int.bit_length", "int.bit_length()", "二进制位数", nullptr) \
    X("int.to_bytes", "int.to_bytes(length[, byteorder])", "转字节序列", nullptr) \
    X("isinstance", "isinstance(obj, T)", "类型/子类判断（T 可为类或类元组）", nullptr) \
    X("issubclass", "issubclass(C, B)", "类继承判断；B 可为类或类元组，object 为根类；参数不是类时抛 TypeError", nullptr) \
    X("iter", "iter(x)", "构造迭代器", nullptr) \
    X("itertools.accumulate", "itertools.accumulate(it)", "前缀累积（返回列表）", nullptr) \
    X("itertools.chain", "itertools.chain(*iters)", "串联多个可迭代对象（返回列表）", nullptr) \
    X("itertools.combinations", "itertools.combinations(it, r)", "组合 C(n, r)（返回列表）", nullptr) \
    X("itertools.permutations", "itertools.permutations(it[, r])", "排列（返回列表）", nullptr) \
    X("itertools.product", "itertools.product(*iters)", "笛卡尔积（返回列表）", nullptr) \
    X("itertools.repeat", "itertools.repeat(x[, n])", "重复元素（返回列表）", nullptr) \
    X("json.dump", "json.dump(obj, fp[, indent])", "序列化到文件对象（非文件对象则返回字符串）", nullptr) \
    X("json.dumps", "json.dumps(value[, indent, ensure_ascii])", "序列化为字符串（indent 可 int 或 str）", nullptr) \
    X("json.load", "json.load(fp)", "从文件对象 / 字符串反序列化", nullptr) \
    X("json.loads", "json.loads(text)", "反序列化字符串", nullptr) \
    X("len", "len(x)", "字符串/列表/元组/字典/集合/模块的元素数；实例调用 __len__", nullptr) \
    X("list.append", "list.append(x)", "追加元素", nullptr) \
    X("list.clear", "list.clear()", "清空", nullptr) \
    X("list.copy", "list.copy()", "浅拷贝", nullptr) \
    X("list.count", "list.count(x)", "计数/定位", nullptr) \
    X("list.extend", "list.extend(iterable)", "追加可迭代对象全部元素", nullptr) \
    X("list.index", "list.index(x[, start])", "计数/定位", nullptr) \
    X("list.insert", "list.insert(i, x)", "在位置 i 插入", nullptr) \
    X("list.pop", "list.pop([i])", "弹出并返回元素，默认末尾", nullptr) \
    X("list.remove", "list.remove(x)", "删除首个匹配值", nullptr) \
    X("list.reverse", "list.reverse()", "原地反转", nullptr) \
    X("list.sort", "list.sort([key][, reverse])", "原地排序", nullptr) \
    X("locals", "locals()", "当前局部变量", nullptr) \
    X("lock.acquire", "lock.acquire()", "获取锁（可重入）", nullptr) \
    X("lock.release", "lock.release()", "释放锁", nullptr) \
    X("lock.try_acquire", "lock.try_acquire()", "非阻塞尝试获取", nullptr) \
    X("make", "make(chan T[, cap])", "创建通道；T 为类型描述（如 int），cap 为缓冲容量，默认 0", nullptr) \
    X("map", "map(fn, *iterables)", "映射", nullptr) \
    X("match.byte_end", "match.byte_end([n])", "第 n 组的起止位置（UTF-8 字节偏移）", nullptr) \
    X("match.byte_span", "match.byte_span([n])", "第 n 组的起止位置（UTF-8 字节偏移）", nullptr) \
    X("match.byte_start", "match.byte_start([n])", "第 n 组的起止位置（UTF-8 字节偏移）", nullptr) \
    X("match.end", "match.end([n])", "第 n 组的起止位置（码点偏移，可直接切片，与 str.find/len 一致）", nullptr) \
    X("match.group", "match.group([n])", "第 n 个捕获组（默认 0 为整体）", nullptr) \
    X("match.groups", "match.groups()", "全部捕获组", nullptr) \
    X("match.span", "match.span([n])", "第 n 组的起止位置（码点偏移，可直接切片，与 str.find/len 一致）", nullptr) \
    X("match.start", "match.start([n])", "第 n 组的起止位置（码点偏移，可直接切片，与 str.find/len 一致）", nullptr) \
    X("math.acos", "math.acos(x)", "反余弦", nullptr) \
    X("math.acosh", "math.acosh(x)", "反双曲余弦", nullptr) \
    X("math.asin", "math.asin(x)", "反正弦", nullptr) \
    X("math.asinh", "math.asinh(x)", "反双曲正弦", nullptr) \
    X("math.atan", "math.atan(x)", "反正切", nullptr) \
    X("math.atan2", "math.atan2(y, x)", "象限感知反正切", nullptr) \
    X("math.atanh", "math.atanh(x)", "反双曲正切", nullptr) \
    X("math.ceil", "math.ceil(x)", "向上取整", nullptr) \
    X("math.copysign", "math.copysign(x, y)", "取 x 的值与 y 的符号", nullptr) \
    X("math.cos", "math.cos(x)", "余弦", nullptr) \
    X("math.cosh", "math.cosh(x)", "双曲余弦", nullptr) \
    X("math.degrees", "math.degrees(x)", "弧度转角度", nullptr) \
    X("math.e", "math.e", "自然常数 e", nullptr) \
    X("math.erf", "math.erf(x)", "误差函数", nullptr) \
    X("math.erfc", "math.erfc(x)", "互补误差函数", nullptr) \
    X("math.exp", "math.exp(x)", "e^x", nullptr) \
    X("math.expm1", "math.expm1(x)", "e^x - 1（小 x 精确）", nullptr) \
    X("math.fabs", "math.fabs(x)", "浮点绝对值", nullptr) \
    X("math.factorial", "math.factorial(x)", "阶乘", nullptr) \
    X("math.floor", "math.floor(x)", "向下取整", nullptr) \
    X("math.fmod", "math.fmod(x, y)", "浮点取余", nullptr) \
    X("math.fsum", "math.fsum(iterable)", "高精度求和", nullptr) \
    X("math.gcd", "math.gcd(*xs)", "最大公约数", nullptr) \
    X("math.hypot", "math.hypot(x, y)", "欧氏距离 sqrt(x²+y²)", nullptr) \
    X("math.inf", "math.inf", "正无穷", nullptr) \
    X("math.isclose", "math.isclose(x, y[, rel_tol, abs_tol])", "近似相等判断", nullptr) \
    X("math.isfinite", "math.isfinite(x)", "是否有限", nullptr) \
    X("math.isinf", "math.isinf(x)", "是否无穷", nullptr) \
    X("math.isnan", "math.isnan(x)", "是否非数", nullptr) \
    X("math.lcm", "math.lcm(*xs)", "最小公倍数", nullptr) \
    X("math.lgamma", "math.lgamma(x)", "log|Γ(x)|", nullptr) \
    X("math.log", "math.log(x[, base])", "对数（缺省自然对数）", nullptr) \
    X("math.log10", "math.log10(x)", "以 10 为底的对数", nullptr) \
    X("math.log1p", "math.log1p(x)", "log(1+x)（小 x 精确）", nullptr) \
    X("math.log2", "math.log2(x)", "以 2 为底的对数", nullptr) \
    X("math.nan", "math.nan", "非数", nullptr) \
    X("math.pi", "math.pi", "圆周率 π", nullptr) \
    X("math.pow", "math.pow(x, y)", "幂 x^y", nullptr) \
    X("math.prod", "math.prod(iterable)", "连乘", nullptr) \
    X("math.radians", "math.radians(x)", "角度转弧度", nullptr) \
    X("math.sin", "math.sin(x)", "正弦", nullptr) \
    X("math.sinh", "math.sinh(x)", "双曲正弦", nullptr) \
    X("math.sqrt", "math.sqrt(x)", "平方根", nullptr) \
    X("math.tan", "math.tan(x)", "正切", nullptr) \
    X("math.tanh", "math.tanh(x)", "双曲正切", nullptr) \
    X("math.tau", "math.tau", "2π", nullptr) \
    X("math.tgamma", "math.tgamma(x)", "Γ(x)", nullptr) \
    X("math.trunc", "math.trunc(x)", "向零取整", nullptr) \
    X("max", "max(...)", "最大值", nullptr) \
    X("min", "min(iterable) / min(a, b, ...)", "最小值", nullptr) \
    X("next", "next(it[, default])", "取下一项；耗尽时抛 StopIteration 或返回默认值", nullptr) \
    X("object", "object()", "构造空对象", nullptr) \
    X("oct", "oct(n)", "八进制字符串", nullptr) \
    X("open", "open(path, mode=\"r\") -> file", "打开文件，返回文件对象；方法见 内建类型方法", kD_open) \
    X("ord", "ord(c)", "字符转码点", nullptr) \
    X("os.chdir", "os.chdir(path)", "切换工作目录", nullptr) \
    X("os.cpu_count", "os.cpu_count()", "CPU 核数", nullptr) \
    X("os.exists", "os.exists(path)", "路径是否存在", nullptr) \
    X("os.getcwd", "os.getcwd()", "当前工作目录", nullptr) \
    X("os.getenv", "os.getenv(key[, default])", "读环境变量，无则返回 default", nullptr) \
    X("os.getpid", "os.getpid()", "当前进程号", nullptr) \
    X("os.getsize", "os.getsize(path)", "文件大小（字节）", nullptr) \
    X("os.isdir", "os.isdir(path)", "是否为目录", nullptr) \
    X("os.isfile", "os.isfile(path)", "是否为文件", nullptr) \
    X("os.linesep", "os.linesep", "换行符常量", nullptr) \
    X("os.listdir", "os.listdir([path])", "目录条目名列表", nullptr) \
    X("os.makedirs", "os.makedirs(path)", "递归创建目录", nullptr) \
    X("os.mkdir", "os.mkdir(path[, mode])", "创建目录", nullptr) \
    X("os.name", "os.name", "平台名常量", nullptr) \
    X("os.path", "os.path", "子对象：join/dirname/basename/... 与扁平 path_* 函数等价", nullptr) \
    X("os.path.abspath", "os.path.abspath(p)", "绝对路径", nullptr) \
    X("os.path.basename", "os.path.basename(p)", "取文件名", nullptr) \
    X("os.path.dirname", "os.path.dirname(p)", "取目录名", nullptr) \
    X("os.path.exists", "os.path.exists(p)", "路径是否存在", nullptr) \
    X("os.path.getsize", "os.path.getsize(p)", "文件大小（字节）", nullptr) \
    X("os.path.isabs", "os.path.isabs(p)", "是否绝对路径", nullptr) \
    X("os.path.isdir", "os.path.isdir(p)", "是否为目录", nullptr) \
    X("os.path.isfile", "os.path.isfile(p)", "是否为文件", nullptr) \
    X("os.path.join", "os.path.join(*parts)", "拼接路径段", nullptr) \
    X("os.path.normalize", "os.path.normalize(p)", "规范化路径（normpath 别名）", nullptr) \
    X("os.path.normpath", "os.path.normpath(p)", "规范化路径", nullptr) \
    X("os.path.realpath", "os.path.realpath(p)", "解析符号链接后的绝对路径", nullptr) \
    X("os.path.relpath", "os.path.relpath(p[, base])", "相对路径", nullptr) \
    X("os.path.splitext", "os.path.splitext(p)", "拆 (stem, ext)", nullptr) \
    X("os.path_abspath", "os.path_abspath(p)", "绝对路径", nullptr) \
    X("os.path_basename", "os.path_basename(p)", "取文件名", nullptr) \
    X("os.path_dirname", "os.path_dirname(p)", "取目录名", nullptr) \
    X("os.path_isabs", "os.path_isabs(p)", "是否绝对路径", nullptr) \
    X("os.path_join", "os.path_join(*parts)", "拼接路径段（自动补 /）", nullptr) \
    X("os.path_normalize", "os.path_normalize(p)", "规范化路径（normpath 别名）", nullptr) \
    X("os.path_normpath", "os.path_normpath(p)", "规范化路径（折叠重复 / 与 . ..）", nullptr) \
    X("os.path_realpath", "os.path_realpath(p)", "解析符号链接后的绝对路径", nullptr) \
    X("os.path_relpath", "os.path_relpath(p[, base])", "相对路径", nullptr) \
    X("os.path_splitext", "os.path_splitext(p)", "拆 (stem, ext)，扩展点仅在 basename 内找", nullptr) \
    X("os.popen", "os.popen(cmd[, mode=\"r\"[, data=None]])", "system.popen 的别名：执行 shell 命令", nullptr) \
    X("os.putenv", "os.putenv(key, value)", "写环境变量", nullptr) \
    X("os.remove", "os.remove(path)", "删除文件", nullptr) \
    X("os.rename", "os.rename(src, dst)", "重命名 / 移动", nullptr) \
    X("os.rmdir", "os.rmdir(path)", "删除空目录", nullptr) \
    X("os.sep", "os.sep", "路径分隔符常量", nullptr) \
    X("os.unlink", "os.unlink(path)", "删除文件（remove 别名）", nullptr) \
    X("os.urandom", "os.urandom(n)", "n 字节密码学随机数据（bytes）", nullptr) \
    X("os.walk", "os.walk(top)", "目录树遍历，返回 [(root, dirnames, filenames), ...]", nullptr) \
    X("pathlib.Path", "pathlib.Path(path)", "路径对象：name/stem/suffix/parent/parts 与 exists/read_text 等方法", nullptr) \
    X("peg.Grammar", "peg.Grammar", "语法对象：parse/rule/names/name/entry", nullptr) \
    X("peg.Rule", "peg.Rule", "规则对象（可组合、可 parse）", nullptr) \
    X("peg.State", "peg.State", "增量快照：ok/value/errors/reused/update()", nullptr) \
    X("peg.Symbol", "peg.Symbol", "符号实例：id/name/scope/resolved/refs 等", nullptr) \
    X("peg.and_", "peg.and_(rule)", "正前瞻（不消费输入）", nullptr) \
    X("peg.any", "peg.any()", "匹配任意一个码点", nullptr) \
    X("peg.capture", "peg.capture(name, rule)", "命名捕获", nullptr) \
    X("peg.choice", "peg.choice(*rules)", "有序选择（带回溯）", nullptr) \
    X("peg.commit", "peg.commit(rule)", "提交位（cut 别名）", nullptr) \
    X("peg.compose", "peg.compose(*grammars)", "合并多条语法（后者覆盖同名规则）", nullptr) \
    X("peg.const", "peg.const(v)", "匹配空并产出常量 v", nullptr) \
    X("peg.cut", "peg.cut(rule)", "提交位：失败后 choice 不再试后续分支（commit 别名）", nullptr) \
    X("peg.declare", "peg.declare(nameRule)", "登记符号并生成 symbol id", nullptr) \
    X("peg.dedent", "peg.dedent(rule=None, tab=8)", "要求缩进回退并弹栈后匹配 rule", nullptr) \
    X("peg.empty", "peg.empty()", "空匹配", nullptr) \
    X("peg.eof", "peg.eof()", "匹配文件尾", nullptr) \
    X("peg.extend", "peg.extend(base, overlay...)", "继承语法并覆盖规则", nullptr) \
    X("peg.grammar", "peg.grammar(name, rules, start=None)", "构造语法对象（rules 为 {名: 规则} 字典）", nullptr) \
    X("peg.indent", "peg.indent(rule=None, tab=8)", "要求缩进严格加深，压栈后匹配 rule", nullptr) \
    X("peg.label", "peg.label(name, rule)", "给期望命名（参数可换序）", nullptr) \
    X("peg.lazy", "peg.lazy(fn)", "惰性规则（ref 别名）", nullptr) \
    X("peg.line", "peg.line(rule=None)", "匹配直到行尾（可包裹子规则）", nullptr) \
    X("peg.lit", "peg.lit(s)", "字面量匹配（literal 别名）", nullptr) \
    X("peg.literal", "peg.literal(s)", "字面量匹配（lit 为别名）", nullptr) \
    X("peg.many", "peg.many(rule, min=0)", "重复匹配", nullptr) \
    X("peg.many1", "peg.many1(rule)", "至少一次重复", nullptr) \
    X("peg.map", "peg.map(rule, fn)", "语义动作：命中后过 fn 变换", nullptr) \
    X("peg.named", "peg.named(name)", "命名规则引用（rule 别名）", nullptr) \
    X("peg.node", "peg.node(type, {field: rule}, **captures)", "构造 GenericNode（记录起止位置）", nullptr) \
    X("peg.not_", "peg.not_(rule)", "负前瞻（不消费输入）", nullptr) \
    X("peg.opt", "peg.opt(rule)", "可选（optional 别名）", nullptr) \
    X("peg.optional", "peg.optional(rule)", "可选（opt 为别名）", nullptr) \
    X("peg.override", "peg.override(grammar, name, rule)", "返回覆盖单条规则的新语法", nullptr) \
    X("peg.parse", "peg.parse(rule, text, filename=\"<string>\")", "执行解析，失败抛 SyntaxError（带 file:line:col 与期望集）", nullptr) \
    X("peg.parse_report", "peg.parse_report(rule, text, filename=\"<string>\")", "不抛异常：返回 {ok, value, errors}", nullptr) \
    X("peg.recover", "peg.recover(rule, sync=None)", "失败后跳同步点恢复，产出 Error 节点", nullptr) \
    X("peg.ref", "peg.ref(fn)", "递归引用（fn 延迟返回规则）", nullptr) \
    X("peg.regex", "peg.regex(pat)", "正则连续匹配（不落在 UTF-8 多字节中间）", nullptr) \
    X("peg.resolve", "peg.resolve(nameRule, required=False)", "沿作用域链查找符号", nullptr) \
    X("peg.rule", "peg.rule(name)", "命名规则引用（named 别名）", nullptr) \
    X("peg.scope", "peg.scope(rule, name=\"\")", "压入作用域帧", nullptr) \
    X("peg.scoped", "peg.scoped(grammar, prefix, subGrammar)", "按域挂子语法（规则命名为 prefix.规则名）", nullptr) \
    X("peg.seq", "peg.seq(*rules)", "顺序组合", nullptr) \
    X("peg.state", "peg.state(rule, text, filename=\"<string>\")", "增量解析快照（packrat + 左递归；update 局部重解析）", nullptr) \
    X("peg.symbol", "peg.symbol(name, id=-1)", "固定符号（不查找作用域）", nullptr) \
    X("peg.token", "peg.token(s)", "关键字 token（带词边界，if 不匹配 iffy）", nullptr) \
    X("pow", "pow(a, b[, mod])", "幂运算", nullptr) \
    X("print", "print(*values, sep=\" \", end=\"\\n\") -> None", "将各值转为字符串后输出，默认以空格分隔、以换行结尾", kD_print) \
    X("proxy.aop", "proxy.aop(instance, *advices)", "环绕通知链：advice(method, args, proceed)", nullptr) \
    X("proxy.create", "proxy.create(target, handler, interfaces=None)", "动态代理：实例 → 子类代理；类/None + interfaces → JDK 风格代理", nullptr) \
    X("proxy.dynamic", "proxy.dynamic(interfaces, handler)", "动态代理（按接口/concept 方法集生成类）", nullptr) \
    X("proxy.subclass", "proxy.subclass(instance, handler)", "子类代理（复制字段、重写方法）", nullptr) \
    X("pure", "pure(Cls, v)", "Applicative 注入：Cls.pure(v)，如 pure(Box, 7)", nullptr) \
    X("quote.Fragment", "quote.Fragment", "一等代码片段值：text/lang/render/rewrite/lines", nullptr) \
    X("quote.Scope", "quote.Scope", "作用域重命名：fresh/bind/rename/rewrite", nullptr) \
    X("quote.concat", "quote.concat(*parts)", "片段拼接", nullptr) \
    X("quote.escape", "quote.escape(value, lang=\"js\")", "按语言字面量转义", nullptr) \
    X("quote.fragment", "quote.fragment(text, lang=\"js\")", "构造代码片段 Fragment", nullptr) \
    X("quote.gensym", "quote.gensym(prefix=\"tmp\")", "生成唯一名", nullptr) \
    X("quote.join", "quote.join(list, sep=\"\\n\", lang=...)", "片段列表拼接", nullptr) \
    X("quote.prefix_idents", "quote.prefix_idents(code, prefix, skip=None, lang=\"js\")", "标识符加前缀（跳过关键字与指定名）", nullptr) \
    X("quote.rewrite", "quote.rewrite(code, mapping, lang=\"js\")", "仅重写标识符（跳过字符串/注释/模板字面）", nullptr) \
    X("quote.template", "quote.template(tpl, values, lang=\"js\", rename=None, scope=None, **vars)", "模板生成：@{name[:filter]} 占位（:lit/:raw/:ident/:json）", nullptr) \
    X("quote.text", "quote.text(v)", "取任意值的文本形态", nullptr) \
    X("quote.unquote", "quote.unquote(frag)", "片段取文本", nullptr) \
    X("random.Random", "random.Random(seed=None)", "独立随机源：同种子同序列，实例互不影响", nullptr) \
    X("random.choice", "random.choice(seq)", "随机取一项", nullptr) \
    X("random.choices", "random.choices(seq, k=n)", "随机取 n 项（可重复）", nullptr) \
    X("random.gauss", "random.gauss(mu, sigma)", "正态分布随机数", nullptr) \
    X("random.getrandbits", "random.getrandbits(k)", "k 位随机整数（1..64）", nullptr) \
    X("random.randbytes", "random.randbytes(n)", "n 字节随机数据", nullptr) \
    X("random.randint", "random.randint(a, b)", "[a, b] 随机整数", nullptr) \
    X("random.random", "random.random()", "[0, 1) 随机浮点", nullptr) \
    X("random.randrange", "random.randrange(start[, stop[, step]])", "按 range 语义取随机整数", nullptr) \
    X("random.sample", "random.sample(seq, k)", "随机取 k 项（不重复）", nullptr) \
    X("random.seed", "random.seed(n)", "重置全局随机源种子（int/float/bool/str）", nullptr) \
    X("random.shuffle", "random.shuffle(list)", "原地打乱", nullptr) \
    X("random.uniform", "random.uniform(a, b)", "[a, b] 随机浮点", nullptr) \
    X("range", "range(stop) / range(start, stop[, step])", "构造整数序列", nullptr) \
    X("re.DOTALL", "re.DOTALL", "标志：. 匹配换行", nullptr) \
    X("re.IGNORECASE", "re.IGNORECASE", "标志：忽略大小写", nullptr) \
    X("re.MULTILINE", "re.MULTILINE", "标志：^ / $ 锚定每行", nullptr) \
    X("re.compile", "re.compile(pattern[, flags])", "编译正则", nullptr) \
    X("re.findall", "re.findall(pattern, string[, flags])", "全部匹配（列表）", nullptr) \
    X("re.finditer", "re.finditer(pattern, string[, flags])", "全部匹配（迭代器）", nullptr) \
    X("re.fullmatch", "re.fullmatch(pattern, string[, flags])", "整串匹配", nullptr) \
    X("re.match", "re.match(pattern, string[, flags])", "从头匹配", nullptr) \
    X("re.search", "re.search(pattern, string[, flags])", "搜索首个匹配", nullptr) \
    X("re.split", "re.split(pattern, string)", "按模式分割", nullptr) \
    X("re.sub", "re.sub(pattern, repl, string)", "替换（repl 可 str 或回调，回调接收 match 返回 str）", nullptr) \
    X("registry.create_temp", "registry.create_temp()", "创建临时注册表 uid（x-uid:<32hex>）", nullptr) \
    X("registry.open", "registry.open(scope)", "打开注册表（\"global\" / \"project\" / 临时 uid）", nullptr) \
    X("repr", "repr(x)", "可读表示", nullptr) \
    X("reversed", "reversed(iterable)", "逆序迭代器", nullptr) \
    X("round", "round(x[, n])", "四舍五入", nullptr) \
    X("set", "set(x)", "由可迭代对象构造集合", nullptr) \
    X("set.add", "set.add(x)", "增删元素", nullptr) \
    X("set.clear", "set.clear()", "清空/拷贝", nullptr) \
    X("set.copy", "set.copy()", "清空/拷贝", nullptr) \
    X("set.difference", "set.difference(...)", "集合运算", nullptr) \
    X("set.discard", "set.discard(x)", "增删元素", nullptr) \
    X("set.intersection", "set.intersection(...)", "集合运算", nullptr) \
    X("set.issubset", "set.issubset(other)", "子集判断", nullptr) \
    X("set.pop", "set.pop()", "增删元素", nullptr) \
    X("set.remove", "set.remove(x)", "增删元素", nullptr) \
    X("set.union", "set.union(...)", "集合运算", nullptr) \
    X("set.update", "set.update(other)", "并集更新", nullptr) \
    X("setattr", "setattr(obj, name, value)", "设置属性", nullptr) \
    X("shutil.copy", "shutil.copy(src, dst)", "复制文件 / 递归目录", nullptr) \
    X("shutil.copyfile", "shutil.copyfile(src, dst)", "复制文件内容", nullptr) \
    X("shutil.disk_usage", "shutil.disk_usage(path)", "磁盘用量 [total, free, available]", nullptr) \
    X("shutil.move", "shutil.move(src, dst)", "移动 / 重命名", nullptr) \
    X("shutil.rmtree", "shutil.rmtree(path)", "递归删除目录树", nullptr) \
    X("sleep1ms", "sleep1ms(ms)", "睡眠指定毫秒数", nullptr) \
    X("sorted", "sorted(iterable[, key][, reverse])", "排序", nullptr) \
    X("sourcemap.Builder", "sourcemap.Builder(...)", "SourceMap 的同义构造器", nullptr) \
    X("sourcemap.SourceMap", "sourcemap.SourceMap(file=None, source=None, source_root=\"\")", "Source Map v3 生成器（行列 1-based）；Builder 为别名", nullptr) \
    X("sourcemap.position", "sourcemap.position(node)", "读节点位置：line/col/end_*/source/start/end/byte_*/kind", nullptr) \
    X("sourcemap.vlq_decode", "sourcemap.vlq_decode(s)", "VLQ 解码", nullptr) \
    X("sourcemap.vlq_encode", "sourcemap.vlq_encode(n)", "单值 VLQ 编码", nullptr) \
    X("sql.open", "sql.open(path)", "打开 SQLite 连接（:memory: 内存库）", nullptr) \
    X("statistics.fmean", "statistics.fmean(iterable)", "浮点平均", nullptr) \
    X("statistics.max", "statistics.max(iterable)", "最大值", nullptr) \
    X("statistics.mean", "statistics.mean(iterable)", "算术平均", nullptr) \
    X("statistics.median", "statistics.median(iterable)", "中位数", nullptr) \
    X("statistics.min", "statistics.min(iterable)", "最小值", nullptr) \
    X("statistics.mode", "statistics.mode(iterable)", "众数", nullptr) \
    X("statistics.pstdev", "statistics.pstdev(iterable)", "总体标准差", nullptr) \
    X("statistics.pvariance", "statistics.pvariance(iterable)", "总体方差", nullptr) \
    X("statistics.stdev", "statistics.stdev(iterable)", "样本标准差", nullptr) \
    X("statistics.variance", "statistics.variance(iterable)", "样本方差", nullptr) \
    X("str", "str(x)", "转字符串", nullptr) \
    X("str.capitalize", "str.capitalize()", "标题化/首字母大写", nullptr) \
    X("str.center", "str.center(width[, fill])", "居中填充/左补零", nullptr) \
    X("str.count", "str.count(sub)", "出现次数", nullptr) \
    X("str.decode", "str.decode([encoding])", "幂等返回自身（str 已是文本；便于与 bytearray.decode() 统一写法，兼容 encoding=\"utf-8\" / \"ascii\" 等）", nullptr) \
    X("str.encode", "str.encode([encoding])", "按 UTF-8 返回 bytearray（等同 bytearray(s)）", nullptr) \
    X("str.endswith", "str.endswith(s)", "前缀/后缀判断", nullptr) \
    X("str.expandtabs", "str.expandtabs([tabsize])", "展开制表符，默认 8", nullptr) \
    X("str.find", "str.find(sub)", "子串位置，未找到返回 -1", nullptr) \
    X("str.format", "str.format(*args, **kwargs)", "格式化", nullptr) \
    X("str.index", "str.index(sub)", "子串位置，未找到报错", nullptr) \
    X("str.isalnum", "str.isalnum()", "字符类别判断", nullptr) \
    X("str.isalpha", "str.isalpha()", "字符类别判断", nullptr) \
    X("str.isdigit", "str.isdigit()", "字符类别判断", nullptr) \
    X("str.islower", "str.islower()", "空白/大小写判断", nullptr) \
    X("str.isspace", "str.isspace()", "空白/大小写判断", nullptr) \
    X("str.isupper", "str.isupper()", "空白/大小写判断", nullptr) \
    X("str.join", "str.join(iterable)", "用字符串连接可迭代对象", nullptr) \
    X("str.lower", "str.lower()", "转大写/小写", nullptr) \
    X("str.lstrip", "str.lstrip([chars])", "去除两端/左/右空白或指定字符（trim 为 strip 别名）", nullptr) \
    X("str.partition", "str.partition(sep)", "分割为 (before, sep, after)", nullptr) \
    X("str.replace", "str.replace(old, new[, count])", "替换", nullptr) \
    X("str.rfind", "str.rfind(sub)", "子串位置，未找到返回 -1", nullptr) \
    X("str.rsplit", "str.rsplit([sep])", "分割为列表", nullptr) \
    X("str.rstrip", "str.rstrip([chars])", "去除两端/左/右空白或指定字符（trim 为 strip 别名）", nullptr) \
    X("str.split", "str.split([sep])", "分割为列表", nullptr) \
    X("str.splitlines", "str.splitlines()", "按行分割", nullptr) \
    X("str.startswith", "str.startswith(s)", "前缀/后缀判断", nullptr) \
    X("str.strip", "str.strip([chars])", "去除两端/左/右空白或指定字符（trim 为 strip 别名）", nullptr) \
    X("str.title", "str.title()", "标题化/首字母大写", nullptr) \
    X("str.trim", "str.trim([chars])", "去除两端/左/右空白或指定字符（trim 为 strip 别名）", nullptr) \
    X("str.upper", "str.upper()", "转大写/小写", nullptr) \
    X("str.zfill", "str.zfill(width)", "居中填充/左补零", nullptr) \
    X("string.ascii_letters", "string.ascii_letters", "全部字母常量", nullptr) \
    X("string.ascii_lowercase", "string.ascii_lowercase", "小写字母表常量", nullptr) \
    X("string.ascii_uppercase", "string.ascii_uppercase", "大写字母表常量", nullptr) \
    X("string.capwords", "string.capwords(s)", "各单词首字母大写", nullptr) \
    X("string.digits", "string.digits", "数字字符常量", nullptr) \
    X("string.hexdigits", "string.hexdigits", "十六进制字符常量", nullptr) \
    X("string.octdigits", "string.octdigits", "八进制字符常量", nullptr) \
    X("string.punctuation", "string.punctuation", "标点符号常量", nullptr) \
    X("string.whitespace", "string.whitespace", "空白字符常量", nullptr) \
    X("struct.calcsize", "struct.calcsize(fmt)", "格式串占用字节数", nullptr) \
    X("struct.pack", "struct.pack(fmt, ...)", "按格式串打包为 bytes", nullptr) \
    X("struct.unpack", "struct.unpack(fmt, buffer)", "按格式串解包为列表", nullptr) \
    X("sum", "sum(iterable[, start])", "求和", nullptr) \
    X("sys.argv", "sys.argv", "程序参数列表，argv[0] 为脚本路径（stdin 脚本为 <stdin>）", nullptr) \
    X("sys.exit", "sys.exit([code])", "以指定退出码结束进程", nullptr) \
    X("sys.platform", "sys.platform", "平台字符串（linux / macos / windows / unknown）", nullptr) \
    X("sys.stderr", "sys.stderr", "标准错误的 file 对象（write/flush/isatty/closed）", nullptr) \
    X("sys.stdin", "sys.stdin", "标准输入的 file 对象（read/readline/readlines/isatty/closed）", nullptr) \
    X("sys.stdout", "sys.stdout", "标准输出的 file 对象（write/flush/isatty/closed）", nullptr) \
    X("sys.version", "sys.version", "版本字符串", nullptr) \
    X("task.done", "task.done()", "任务是否已完成", nullptr) \
    X("task.join", "task.join()", "等待任务完成并返回结果（子线程异常在此重抛）", nullptr) \
    X("textwrap.dedent", "textwrap.dedent(text)", "去掉公共前导缩进", nullptr) \
    X("textwrap.fill", "textwrap.fill(text, width)", "按宽度折行为整段文本", nullptr) \
    X("textwrap.indent", "textwrap.indent(text, prefix)", "为各行加前缀", nullptr) \
    X("textwrap.wrap", "textwrap.wrap(text, width)", "按宽度折行为行列表", nullptr) \
    X("time.ctime", "time.ctime([t])", "时间戳转可读字符串", nullptr) \
    X("time.gmtime", "time.gmtime([t])", "UTC 时间 8 元素列表", nullptr) \
    X("time.localtime", "time.localtime([t])", "本地时间 8 元素列表", nullptr) \
    X("time.monotonic", "time.monotonic()", "单调时钟", nullptr) \
    X("time.perf_counter", "time.perf_counter()", "高精度单调时钟", nullptr) \
    X("time.process_time", "time.process_time()", "进程 CPU 时间", nullptr) \
    X("time.sleep", "time.sleep(secs)", "睡眠指定秒数", nullptr) \
    X("time.strftime", "time.strftime(fmt[, t])", "格式化时间（缺省当前时间）", nullptr) \
    X("time.time", "time.time()", "秒级时间戳（float）", nullptr) \
    X("timedelta.days", "timedelta.days", "整天数属性", nullptr) \
    X("timedelta.seconds", "timedelta.seconds", "秒部分属性", nullptr) \
    X("timedelta.total_seconds", "timedelta.total_seconds()", "总秒数", nullptr) \
    X("tokenize.tokenize", "tokenize.tokenize(src)", "词法切分，返回 Token 列表（type/text/line/col）", nullptr) \
    X("tuple", "tuple(x)", "由可迭代对象构造元组", nullptr) \
    X("tuple.count", "tuple.count(x)", "计数/定位", nullptr) \
    X("tuple.index", "tuple.index(x[, start])", "计数/定位", nullptr) \
    X("type", "type(x) / type(name, bases, dict)", "1 参：返回类型对象；3 参：动态建类（name 字符串、bases 类元组/列表、dict 命名空间字典；等价 class 语句）", nullptr) \
    X("urllib.parse", "urllib.parse", "子模块：quote/unquote/urlencode 等", nullptr) \
    X("urllib.quote", "urllib.quote(s)", "URL 编码（空格 → %20）", nullptr) \
    X("urllib.quote_plus", "urllib.quote_plus(s)", "URL 编码（空格 → +，表单风格）", nullptr) \
    X("urllib.unquote", "urllib.unquote(s)", "URL 解码（+ 保持原样）", nullptr) \
    X("urllib.unquote_plus", "urllib.unquote_plus(s)", "URL 解码（+ 还原为空格）", nullptr) \
    X("urllib.urlencode", "urllib.urlencode(dict)", "表单编码：k=v&...，空格用 +", nullptr) \
    X("util.ServiceLoader", "util.ServiceLoader(service_type)", "SPI 加载器：load/register/providers/first/get", nullptr) \
    X("util.load_services", "util.load_services(service_type, modules)", "一步创建加载器并扫描模块", nullptr) \
    X("uuid.NAMESPACE_DNS", "uuid.NAMESPACE_DNS", "DNS 命名空间常量", nullptr) \
    X("uuid.NAMESPACE_URL", "uuid.NAMESPACE_URL", "URL 命名空间常量", nullptr) \
    X("uuid.uuid1", "uuid.uuid1()", "简化版 UUID（版本 1）", nullptr) \
    X("uuid.uuid4", "uuid.uuid4()", "随机 UUID（版本 4）", nullptr) \
    X("uuid.uuid5", "uuid.uuid5(ns, name)", "基于 SHA1 的命名 UUID", nullptr) \
    X("zip", "zip(*iterables)", "并行打包", nullptr)

