# x-lang 语法高亮

> **语法高亮已独立为仓库**：[**rxlang/x-lang-syntax**](https://github.com/rxlang/x-lang-syntax)。那里是权威来源，新特性与修复请提交到该仓库；本目录保留一份副本供主仓库内直接使用，两份内容应保持同步。

本目录提供两套 x-lang（`.x` 文件）的语法高亮规则，覆盖关键字、类型、内置函数、字面量、运算符、字符串（含 f-string / raw / 三引号）、注释、装饰器与类型注解等全部语法要素。

| 文件 | 适用编辑器 |
| --- | --- |
| `x-lang.tmLanguage.json` | VS Code、Sublime Text、Atom 等所有支持 **TextMate** 语法的编辑器 |
| `x-lang.mtsx` | Android 上的 **MT 管理器**（文本编辑器语法高亮） |

## 1. TextMate（VS Code 等）

### 方式一：临时使用（不改插件）

VS Code 安装扩展 **"TextMate Languages"**，或新建目录 `~/xlang-syntax/`，把本文件放进去，然后在设置里加入：

```json
"grammars": [
  { "language": "xlang", "scopeName": "source.xlang", "path": "~/xlang-syntax/x-lang.tmLanguage.json" }
]
```

再通过 `files.associations` 把 `*.x` 关联到 `xlang`：

```json
"files.associations": { "*.x": "xlang" }
```

### 方式二：打包成 VS Code 扩展

1. 新建目录，放入 `syntaxes/x-lang.tmLanguage.json`（即本文件）。
2. 创建 `package.json`：

```json
{
  "name": "x-lang-syntax",
  "displayName": "x-lang Syntax",
  "version": "1.0.0",
  "engines": { "vscode": "^1.0.0" },
  "contributes": {
    "languages": [{
      "id": "xlang",
      "aliases": ["x-lang", "xlang"],
      "extensions": [".x"],
      "configuration": "./language-configuration.json"
    }],
    "grammars": [{
      "language": "xlang",
      "scopeName": "source.xlang",
      "path": "./syntaxes/x-lang.tmLanguage.json"
    }]
  }
}
```

3. 可选：新建 `language-configuration.json` 配置括号与注释：

```json
{
  "comments": { "lineComment": "#", "blockComment": ["/*", "*/"] },
  "brackets": [["{", "}"], ["[", "]"], ["(", ")"]],
  "autoClosingPairs": [
    { "open": "{", "close": "}" },
    { "open": "[", "close": "]" },
    { "open": "(", "close": ")" },
    { "open": "\"", "close": "\"" },
    { "open": "'", "close": "'" }
  ]
}
```

4. `npx vsce package` 打包后安装，或用 Yeoman 生成器 `yo code` 选择 "New Language Support" 快速搭建。

> 说明：`scopeName` 为 `source.xlang`，与 MT 版相互独立。

## 2. MT 管理器（Android）

把 `x-lang.mtsx` 传到手机，在 MT 管理器中打开该文件即会提示安装。安装后在文本编辑器中把文件语法切到 **x-lang**（后缀 `.x` 会自动识别）。

- 注释切换：`#`（由 `comment` 属性提供）
- 括号高亮：`{}` `[]` `()`（由 `bracketPairs` 提供）
- 文件头声明 `// require MT >= 2.26.9`（使用了 `defines` / `include` 匹配器与 `@BIUS` 样式修饰符），低版本 MT 安装时会给出友好提示。

若使用 [MT Syntax Skill](https://github.com/L-JINBIN/mt-syntax-skill) 维护本文件，可用其附带的代码样例与预览功能验证高亮效果。

## 覆盖的语法要素

| 类别 | 示例 |
| --- | --- |
| 关键字 | `if/elif/else`、`for/while`、`def/class/interface/enum`、`async/await/go/defer/select/chan` 等 |
| 类型关键字 | `concept`、`constexpr`、`implements`、`satisfies`、`instanceof`、`as` |
| 常量 | `True`、`False`、`None` |
| 内置函数 | `print`、`len`、`eval`、`exec`、`compile`、`map`、`filter` 等（后跟 `(` 才高亮）|
| 内置类型 | `int`、`float`、`str`、`bool`、`list`、`dict`、`set`、`tuple`、`range`、`object` |
| 字符串 | `"..."`、`'...'`、`"""..."""`、`'''...'''`、`f"..."`、`r"..."` 及转义 |
| 数字 | `0xFF`、`0o17`、`0b1010`、`1_000`、`1.5`、`1e10` |
| 运算符 | `+ - * / % ** // << >> == != <= >= := ->` 及增强赋值 |
| 装饰器 | `@deco`、`@deco2(arg=1)` |
| 注释 | `# ...` |

## 校验

两套文件在提交前均通过静态校验：

- TextMate：JSON 解析通过，25 个 repository 规则、41 条正则均可编译，所有 `include` 引用有效。
- MT：结构括号配对、`styles` 风格引用、`defines`/`include()` 引用均有效；`/.../` 正则内的 `/` 已按规范转义为 `\/`。
- 注意 MT 的两种 include：`include("name")` 是**函数**，返回 defines 中的**正则片段**（写在 `match:` 里）；`{include: "name"}` 是**匹配器**，只能引用 defines 中的**匹配器定义**。字符串转义 `esc` 是正则片段，故用 `{match: include("esc"), 0: "strEscape"}`。
