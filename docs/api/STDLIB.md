# 标准库（满血版）

x-lang 的内置模块在首次 `import` 时惰性创建并缓存。标准库由三组来源构成：

| 来源 | 模块 |
|------|------|
| C++17 标准库直接包装 | `sys` `os` `time` `random` `math` `re` `struct` `csv` `pathlib` `collections` `itertools` `functools` `statistics` `heapq` `bisect` `string` `textwrap` `datetime` `shutil` `uuid` `urllib.parse` |
| header-only 单文件库 | `json`（[nlohmann/json v3.11.3]）、`hashlib` `base64` `binascii`（[xhash.h]，自写单文件，MD5/SHA1/SHA256/SHA512/CRC32）、`sql` `registry`（SQLite amalgamation，WAL；registry 为类 Windows 注册表） |
| 语言内核 | `argparse` `ast` `tokenize` |

> 实现细节见 [标准库实现](../Achieve/STDLIB.md)。第三方库许可证见 [LICENSE](../../LICENSE)。

## 1. `sys` — 解释器状态

| 成员 | 说明 |
|------|------|
| `sys.argv` | 程序参数列表，`argv[0]` 为脚本路径 |
| `sys.platform` | 平台字符串（`linux` / `macos` / `windows` / `unknown`） |
| `sys.version` | 版本字符串 |
| `sys.exit([code])` | 以指定退出码结束进程 |

## 2. `os` — 操作系统与文件系统

| 函数 | 说明 |
|------|------|
| `getcwd()` / `chdir(path)` | 获取 / 切换工作目录 |
| `listdir([path])` | 目录条目名列表 |
| `remove(path)` / `unlink(path)` / `rename(src,dst)` | 删除 / 重命名 |
| `mkdir(path[,mode])` / `rmdir(path)` / `makedirs(path)` | 创建 / 删除目录（支持递归） |
| `exists(path)` / `isfile(path)` / `isdir(path)` / `getsize(path)` | 路径探测 |
| `getenv(key[,default])` / `putenv(key,value)` | 环境变量 |
| `getpid()` / `cpu_count()` / `urandom(n)` | 进程 / CPU / 随机字节 |
| `path_join(*parts)` / `path_basename(p)` / `path_dirname(p)` / `path_splitext(p)` | 路径操作（`path_splitext` 仅在 basename 内找扩展点，忽略首位点） |
| `path_normpath(p)` / `path_normalize(p)` | 规范化路径（折叠重复 `/`、解析 `.` 与 `..`） |
| `walk(top)` | 目录树遍历，返回 `[(root, dirnames, filenames), ...]`，名字已排序、不跟随符号链接目录 |
| `sep` / `linesep` / `name` | 分隔符与平台名常量 |

## 3. `math` — 数学

**常量**：`pi` `e` `tau` `inf` `nan`

**函数**：
- 三角：`sin` `cos` `tan` `asin` `acos` `atan` `atan2(y,x)` `hypot(x,y)` `degrees` `radians`
- 双曲：`sinh` `cosh` `tanh` `asinh` `acosh` `atanh`
- 指数对数：`sqrt` `exp` `expm1` `log(x[,base])` `log1p` `log2` `log10` `pow(x,y)`
- 取整：`floor` `ceil` `trunc` `fabs` `fmod(x,y)` `copysign(x,y)`
- 数值：`factorial` `gcd` `lcm` `prod(iterable)` `fsum(iterable)`
- 特殊：`erf` `erfc` `lgamma` `tgamma`
- 判定：`isfinite` `isinf` `isnan` `isclose(x,y[,rel_tol,abs_tol])`

## 4. `json` — JSON 编解码（nlohmann/json）

| 函数 | 说明 |
|------|------|
| `dumps(value[,indent,ensure_ascii])` | 序列化；支持 `indent`（int 或 str）、`ensure_ascii`（默认 `true`，与 Python 一致） |
| `loads(text)` | 反序列化；完整支持 `\"` `\\` `\n` `\uXXXX` 等转义 |
| `dump(obj, fp[,indent])` | 序列化到文件对象；若 `fp` 非文件对象则返回字符串 |
| `load(fp)` | 从文件对象 / 字符串反序列化 |

```python
import json
s = json.dumps({"a": 1, "b": [1, 2, None]}, indent=2)
assert json.loads(s)["b"] == [1, 2, None]
assert json.dumps("你好", ensure_ascii=False) == '"你好"'
```

## 5. `time` — 时间与计时

`time()` 秒级时间戳、`sleep(secs)`、`perf_counter()` / `monotonic()` 单调时钟、`ctime([t])`、`strftime(fmt[,t])`、`localtime([t])` / `gmtime([t])`（返回 8 元素列表）、`process_time()`。

## 6. `random` — 随机数

**模块级函数**：`random()` `[0,1)`、`randint(a,b)`、`randrange(start[,stop[,step]])`、`uniform(a,b)`、`gauss(mu,sigma)`、`choice(seq)`、`choices(seq,k=n)`、`sample(seq,k)`、`shuffle(list)`、`seed(n)`、`getrandbits(k)`（1..64）、`randbytes(n)`。

**`random.Random(seed=None)` — 独立随机源**（与 Python 同名同义）：

```python
import random

rng = random.Random(10)          # 也可 Random(seed=10)、Random()、Random("abc")
self.rng = rng                   # 存到对象里，不污染全局序列
x = rng.randint(1, 6)
rng.shuffle(deck)
```

- 实例方法与模块级函数同名同语义：`random/randint/randrange/uniform/gauss/choice/choices/sample/shuffle/seed/getrandbits/randbytes`；
- 每个实例有独立状态（`mt19937_64`），**同种子必得同序列**；实例之间、实例与模块级互不影响；
- `seed()` 参数支持 int / float / bool / 字符串（FNV-1a，跨平台稳定）；省略或 `None` 用系统熵；
- `isinstance(rng, random.Random)` 为真。

## 7. `re` — 正则表达式

`compile` `match` `search` `fullmatch` `findall` `finditer` `sub` `split`。匹配对象支持 `group()` `groups()` `start()` `end()`。

`compile` 与各匹配函数均可传可选 `flags`（第三位位置参数或 `flags=` 关键字，可 `|` 组合），与模块常量配套：

| 常量 | 说明 |
|------|------|
| `re.DOTALL` | `.` 匹配换行（跨行匹配） |
| `re.IGNORECASE` | 忽略大小写 |
| `re.MULTILINE` | `^` / `$` 锚定每一行首尾 |

```python
re.findall(r"^line\d", "line1\nline2", re.MULTILINE)   # ["line1", "line2"]
re.search(r"a.b", "a\nb", re.DOTALL)                   # 命中（. 跨行）
re.findall(r"\{\{(\w+)\}\}", "Hi {{name}}!")           # ["name"]（{{ }} 需转义花括号）
```

## 8. `hashlib` — 哈希（xhash.h）

| 接口 | 说明 |
|------|------|
| `md5(data)` / `sha1(data)` / `sha256(data)` / `sha512(data)` | 创建增量哈希对象 |
| `h.update(data)` | 追加数据 |
| `h.hexdigest()` | 十六进制摘要（小写） |
| `h.digest()` | 字节摘要（二进制字符串） |
| `h.copy()` | 复制当前状态 |
| `md5_hex(data)` 等 | 一次性返回十六进制摘要 |
| `algorithms_available` | 可用算法名列表 |

```python
import hashlib
assert hashlib.sha256("abc").hexdigest() == "ba7816bf...15ad"
h = hashlib.md5(); h.update("ab"); h.update("c")
assert h.hexdigest() == "90015098...f72"
```

## 9. `base64` / `binascii` — 编码

- `base64`：`b64encode` `b64decode` `urlsafe_b64encode` `urlsafe_b64decode` `b16encode` `b16decode`
- `binascii`：`hexlify` `unhexlify` `crc32`

## 10. `uuid` — UUID

`uuid4()`（随机，版本 4）、`uuid1()`（简化）、`uuid5(ns,name)`（基于 SHA1）；常量 `NAMESPACE_DNS` `NAMESPACE_URL`。

## 11. `urllib.parse` — URL 编码

`quote(s)` `unquote(s)` `urlencode(dict)`。`import urllib.parse` 绑定名为 `urllib`，也可用 `from urllib.parse import quote`。

与 Python 一致的语义：

| 函数 | 空格编码 | `+` 处理 |
|------|----------|-----------|
| `quote(s)` | `%20` | `+` 编码为 `%2B` |
| `unquote(s)` | — | `+` **保持原样**（不解码为空格） |
| `quote_plus(s)` | `+` | `+` 编码为 `%2B` |
| `unquote_plus(s)` | — | `+` 解码为空格 |

`urlencode(dict)` 是表单编码（空格用 `+`，键值对用 `&` 连接）。

## 12. `struct` — 二进制打包

`pack(fmt, ...)` `unpack(fmt, buffer)` `calcsize(fmt)`。格式码：`b B h H i I l L q Q f d s c ?`；字节序前缀 `< > ! = @`，重复次数前缀如 `2s`、`3i`。

```python
import struct
assert struct.unpack(">hi", struct.pack(">hi", 258, 16909060)) == [258, 16909060]
```

## 13. `csv` — CSV 读写

`read(text[,delimiter])` → 二维列表；`write(rows)` → CSV 字符串（自动加引号转义）。

## 14. `pathlib` — 面向对象路径

`Path(path)` 返回路径对象。**属性**：`name` `stem` `suffix` `parent` `parts`。
**方法**：`exists()` `is_file()` `is_dir()` `joinpath(p)` `read_text()` `write_text(s)` `mkdir([parents])` `unlink()` `parts` `__str__()`。

## 15. `collections` — 集合工具

- `Counter(iterable)`：`get(k[,default])` `keys()` `values()` `items()` `most_common([n])` `total()`；也支持下标 `cnt[k]`（缺失时为 0）
- `deque([iterable][,maxlen])`：`append` `appendleft` `pop` `popleft` `clear` `to_list()`

## 16. `itertools` — 迭代工具

`chain(*iters)` `repeat(x,n)` `accumulate(it)` `combinations(it,r)` `permutations(it[,r])` `product(*iters)`。均返回列表（非惰性）。

## 17. `functools` — 函数工具

`reduce(fn, iterable[,initial])`、`partial(fn, *args, **kwargs)`。

## 18. `statistics` — 统计

`mean` `fmean` `median` `mode` `variance` `pvariance` `stdev` `pstdev` `min` `max`（均作用于数值可迭代对象）。

## 19. `heapq` — 堆

`heapify(list)` `heappush(heap,item)` `heappop(heap)` `nlargest(n,it)` `nsmallest(n,it)`。

## 20. `bisect` — 二分

`bisect_left(a,x)` `bisect_right(a,x)` `insort_left(a,x)` `insort_right(a,x)`。

## 21. `string` — 字符串常量

`ascii_lowercase` `ascii_uppercase` `ascii_letters` `digits` `hexdigits` `octdigits` `punctuation` `whitespace`；函数 `capwords(s)`。

## 22. `textwrap` — 文本排版

`wrap(text,width)` `fill(text,width)` `dedent(text)` `indent(text,prefix)`。

## 23. `datetime` — 日期时间

`date(y,m,d)` `datetime(y,m,d[,h,min,s])` `today()` `now()` `timedelta(days,seconds)`。
日期时间对象**属性**：`year` `month` `day` `hour` `minute` `second`；**方法**：`strftime(fmt)` `isoformat()` `timestamp()`。
`timedelta` 属性 `days` `seconds`，方法 `total_seconds()`。

## 24. `shutil` — 高层文件操作

`copyfile(src,dst)` `copy(src,dst)`（递归目录）`move(src,dst)` `rmtree(path)` `disk_usage(path)` → `[total,free,available]`。

## 25. `sql` — 嵌入式 SQL（SQLite 3.49）

内嵌 SQLite amalgamation（公有领域），WAL 模式、每进程独立连接。

```python
from sql import open as sql_open

db = sql_open(":memory:")        # 或文件路径
db.exec("create table t(name text, n int)")
db.exec("insert into t values('a', 1)")

rows = db.query("select name, n from t")   # [{列名: 值}, ...]
st = db.prepare("select n from t where name = ?")
st.bind(0, "a")                # 0 基参数下标
while st.step():               # 有下一行返回 True
    print(st.column(0))        # 按下标取列
    print(st.row())            # 整行 {列名: 值}
st.close()
db.close()
```

| API | 说明 |
|-----|------|
| `open(path)` | 打开连接（`:memory:` 内存库） |
| `Connection.exec(sql)` | 执行 DDL/DML |
| `Connection.query(sql)` | 查询，返回字典列表 |
| `Connection.prepare(sql)` | 预编译语句 → `Statement` |
| `Connection.close()` | 关闭连接 |
| `Statement.bind(i, v)` | 绑定第 i 个参数（0 基） |
| `Statement.step()` | 推进到下一行（有行 True / 结束 False） |
| `Statement.column(i)` / `row()` | 取列值 / 整行字典 |
| `Statement.close()` | 释放语句 |

## 26. `registry` — 注册表（类 Windows 机制，xen 统一管理）

「根/子键/值」树，路径用 `\` 分隔；SQLite WAL 存储、每进程独立连接。分三类作用域：

- **global**：全局注册表（`$X_HOME/registry.db`）；
- **project**：项目级注册表——`x.json` 的 `registry` 段在编译期焊进二进制（IRProgram::registrySeed），首次打开自动播种；
- **临时**：`create_temp()` 创建 `x-uid:<32hex>` 临时注册表。

```python
from registry import create_temp, open as reg_open

r = reg_open(create_temp())     # 或 reg_open("global") / reg_open("project")
r.set("app\cfg", "port", 8080)
r.get("app\cfg", "port")       # 8080
r.keys("app\cfg")              # 该键下的值名列表
r.subkeys("app")                # 子键名列表 ["cfg", ...]
r.delete("app\cfg", "port")    # 删值（返回是否删除）
r.remove("app\cfg")            # 删整个键（含子键）
r.close()
```

## 模块导入形式

```python
import os                        # os.getcwd()
import math as m                 # m.sqrt()
from sys import argv             # argv
from os import getcwd, listdir   # getcwd(), listdir()
import urllib.parse              # urllib.parse.quote()
```

文件模块：`import foo` 查找 `foo.x`（当前目录及编译搜索目录）。[nlohmann/json]: https://github.com/nlohmann/json
[xhash.h]: ../../third_party/xhash/xhash.h
