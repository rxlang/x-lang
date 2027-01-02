# 标准库（满血版）

x-lang 的内置模块在首次 `import` 时惰性创建并缓存。标准库由六类来源构成（合计 45 个内置模块名 = 43 个顶层模块名 + `os.path` / `urllib.parse` 2 个子模块名）：

| 来源 | 模块 |
|------|------|
| C++17 标准库直接包装 | `sys` `os`（含 `os.path`） `time` `random` `math` `re` `struct` `csv` `pathlib` `collections` `itertools` `functools` `statistics` `heapq` `bisect` `string` `textwrap` `datetime` `shutil` `uuid` `urllib` `urllib.parse` |
| header-only 单文件库 | `json`（[nlohmann/json v3.11.3]）、`hashlib` `base64` `binascii`（[xhash.h]，自写单文件，MD5/SHA1/SHA256/SHA512/CRC32）、`sql` `registry`（SQLite amalgamation，WAL；registry 为类 Windows 注册表） |
| 语言内核 | `argparse` `ast` `tokenize` `cmd` |
| 愿望清单能力层 | `peg` `quote` `cordis` `util` `proxy` `buildgraph`（别名 `incremental`） `sourcemap`（7 个实现 / 8 个模块名） |
| 与 xen 一体编译的原生库 | `fiso`（文件 / IPC / shm+sem / 信号）、`socket`（TCP/UDP/TLS/HTTP/WS/SSE/FTP）、`openssl`（OpenSSL 3 密码学 / X.509）；直接链接宿主 VM，无需 `xen add`、无需 ABI2 动态扩展 |
| 进程调用 | `system`（`popen`；`os.popen` 为同一实现的别名） |

> 实现细节见 [标准库实现](../Achieve/STDLIB.md)。第三方库许可证见 [LICENSE](../../LICENSE)。

### 平台差异（Android/bionic）

`fiso`、`socket`、`openssl` 在全部六个构建目标（含 `*-bionic`）中与 `xen` 一体编译内嵌，无需 `xen add`。但 Android/bionic libc **明确不支持 System V 信号量及整套 System V IPC**，对应函数仍保留在 `fiso` 的导出面中，调用时抛 `OSError` 并给出具体函数名与原因，不会导致加载或 import 失败：

| 能力 | bionic 状态 | 涉及函数 |
|------|------------|----------|
| **System V 信号量** | **不支持** | `semget`、`semop`、`semctl_getval`、`semctl_setval`、`semctl_cmd` |
| System V 消息队列 | 不支持 | `msgget`、`msgsnd`、`msgrcv`、`msgctl`、`msg_stat`、`ftok_key` |
| System V 共享内存 | 不支持 | `shmget`、`shmat`、`shmctl_rm` |
| POSIX mqueue / 命名 shm | 不支持（bionic 无 `mqueue.h` / `shm_open`） | `mq_*`、`shm_create`、`shm_attach`、`shm_open_fd`、`shm_unlink` |
| POSIX 命名信号量 | 支持 | `sem_open`、`sem_wait`、`sem_post`、`sem_value`、`sem_close`、`sem_unlink` |
| 管道 / FIFO / epoll / poll / flock / 信号 / Unix domain socket / `shm_map_fd` | 支持 | `pipe*`、`mkfifo`、`epoll_*`、`poll`、`flock`、`kill`/`sigwait`/`signalfd_*`、`unix_*`、`shm_map_fd` 等 |
| `socket`（TCP/UDP/TLS/HTTP/WS/SSE/FTP）与 `openssl` | 支持（静态链接 OpenSSL 3） | 全部导出 |

bionic 目标由 `BIONIC_OPENSSL_DIR` 提供用 Android NDK 交叉编译的静态 OpenSSL（`scripts/build-android-openssl.sh`）；Glibc 目标使用系统/多架构 `libssl-dev`。需要自行关闭内嵌时使用 `make BUILTIN_NATIVE=0`（此时 `import fiso/socket/openssl` 走 `xen add` 加载目标架构 `.xe` 包）。

## 1. `sys` — 解释器状态

| 成员 | 说明 |
|------|------|
| `sys.argv` | 程序参数列表，`argv[0]` 为脚本路径（stdin 脚本为 `<stdin>`） |
| `sys.stdin` | 标准输入的 file 对象（`read` / `readline` / `readlines` / `isatty` / `closed`） |
| `sys.stdout` | 标准输出的 file 对象（`write` / `flush` / `isatty` / `closed`） |
| `sys.stderr` | 标准错误的 file 对象（`write` / `flush` / `isatty` / `closed`） |
| `sys.platform` | 平台字符串（`linux` / `macos` / `windows` / `unknown`） |
| `sys.version` | 版本字符串 |
| `sys.exit([code])` | 以指定退出码结束进程 |

## 1.1 `system` — shell 命令执行

```python
system.popen(cmd[, mode="r"[, data=None]]) -> str | int
```

| 参数 | 说明 |
|------|------|
| `cmd` | 交给 `/bin/sh -c` 执行的命令字符串（必填） |
| `mode` | `"r"`（默认）读取 stdout，返回 `str`；`"w"` 把 `data` 写入 stdin，关闭后返回退出码 `int` |
| `data` | `mode="w"` 时写入 stdin 的字符串或字节；`mode="r"` 时忽略 |

仅位置参数；缺参、多参、关键字参数或非法 `mode` 均返回 `TypeError` / `ValueError` 并附准确用法（来自 `xen help system.popen`）。`os.popen` 与其等价。

```python
import system
text = system.popen("uname -s")                 # "Linux"
code = system.popen("cat > out.txt", "w", "hi\n")
```

```python
system.system(cmd) -> int          # os.system(cmd) 为别名
```

经 `/bin/sh -c` 执行命令并返回退出码：正常结束返回其退出码（`0` 成功）、被信号终止返回 `128+信号值`、无法启动返回 `-1`。仅位置参数，空命令抛 `ValueError`；命令经 shell 解释，勿直接拼接不受信任的输入。需要读取 stdout 时用 `system.popen`。

```python
if os.system("true") == 0: print("ok")
system.system("exit 3")            # 3
```

## 1.2 `argparse` — 命令行参数解析

| 接口 | 说明 |
|------|------|
| `argparse.ArgumentParser([prog], prog=..., description=...)` | 创建参数解析器（`prog` 用于报错前缀） |
| `parser.add_argument(flag_or_name, ...)` | 声明参数，返回 `parser` 以便链式调用；支持 `--name` / `-n --name` 选项、位置参数，关键字参数 `help` / `type`（`int`/`float`）/ `default` / `action="store_true"` / `required` / `choices` / `dest` |
| `parser.parse_args([argv_list])` | 解析参数（缺省取 `sys.argv[1:]`），返回参数命名空间（属性访问，或 `get` / `set` / `keys`，见 [内建类型方法 §12](TYPES.md#12-参数命名空间)）；未定义的 `--x` 或缺少取值时打印错误并以退出码 2 结束 |

```python
import argparse
p = argparse.ArgumentParser("demo")
p.add_argument("--port", type=int, default=8080)
p.add_argument("-v", "--verbose", action="store_true")
args = p.parse_args()
print(args.port, args.verbose)
```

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
| `popen(cmd[, mode="r"[, data=None]])` | `system.popen` 的别名（见 §1.1） |
| `system(cmd)` | `system.system` 的别名：经 shell 执行命令并返回退出码 `int`（`0` 成功） |
| `path_join(*parts)` / `path_basename(p)` / `path_dirname(p)` / `path_splitext(p)` | 路径操作（`path_splitext` 仅在 basename 内找扩展点，忽略首位点） |
| `os.path`（子对象） | `os.path.join/dirname/basename/exists/isfile/isdir/...` 与扁平函数等价；`import os.path` / `import os.path as osp` 可用 |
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

**键顺序**：`json.loads` / `json.load` 输出字典的键顺序不承诺（当前实现按键名排序），不保留源文本中的书写顺序；需要稳定顺序请显式 `sorted(obj.keys())`。字典字面量与常规写入保插入序，但跨接口同样不把键顺序当作语义保证。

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

`compile` `match` `search` `fullmatch` `findall` `finditer` `sub` `split`。匹配对象支持 `group()` `groups()` `start()` `end()` `span()`。

`sub(pattern, repl, string)` 的 `repl` 可以是 `str`（支持反斜杠分组引用）或**可调用对象**：回调接收匹配对象（与 `re.match` 的返回值同型，可用 `group()` 等），返回值必须为 `str`；`repl` 既非 `str` 又非可调用（或回调返回非 `str`）时抛 `TypeError`，不会静默转成字符串。

**偏移口径**：`start()` / `end()` / `span()` 与 `str.find` / 切片一致，均为 **码点偏移**；字节偏移以 `byte_start()` / `byte_end()` / `byte_span()` 并存（`group` 同样有 `byte_start(g)` 等）。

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

`quote(s)` `unquote(s)` `urlencode(dict)`。`import urllib.parse` 绑定名为 `urllib`，也可用 `from urllib.parse import quote`。`import urllib` 同样可用，并暴露 `.parse` 子模块属性。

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


## 27. `peg` — PEG / 解析组合子（带位置通用节点）

把外部语法写成声明式规则，解析产出 `ast.GenericNode`（`line/col/end_line/end_col` 1-based 按码点；`start/end/span` 0-based 码点；`text` 原文；`filename`/`source` 源文件名；`byte_start`/`byte_end` UTF-8 字节偏移），可直接被 `ast.dump/walk/NodeVisitor` 消费，也可作为 `ast.parse(..., grammar=rule)` 的 grammar。

| 组合子 | 说明 |
|------|------|
| `literal(s)` / `lit(s)` | 字面量匹配 |
| `token(s)` | 关键字 token（带词边界，`if` 不匹配 `iffy`） |
| `regex(pat)` | 正则连续匹配（不落在 UTF-8 多字节中间） |
| `any()` / `eof()` / `empty()` / `const(v)` | 任意一个码点 / 文件尾 / 空匹配 / 常量值 |
| `seq(*rules)` / `choice(*rules)` | 顺序 / 有序选择（带回溯） |
| `many(rule, min=0)` / `many1(rule)` / `optional(rule)` / `opt(rule)` | 重复 / 至少一次 / 可选 |
| `not_(rule)` / `and_(rule)` | 负 / 正前瞻（不消费输入） |
| `ref(fn)` / `lazy(fn)` | 递归引用（`fn` 延迟返回规则） |
| `map(rule, fn)` | 语义动作 |
| `capture(name, rule)` | 命名捕获（合并进 `node` 字段或字典） |
| `node(type, {field: rule}, **captures)` | 构造 `GenericNode`，记录起止位置 |
| `parse(rule, text, filename="<string>")` | 执行解析；失败抛 `SyntaxError`（消息带 file:line:col、期望项、行列与码点偏移 span） |

```python
ident = peg.regex("[A-Za-z_][A-Za-z0-9_]*")
num = peg.regex("[0-9]+")
call = peg.node("Call", {"callee": ident, "arg": peg.map(peg.seq(peg.regex("\\s+"), num), lambda x: x[1])})
n = peg.parse(call, "foo 42", filename="a.x")
n.line, n.col, n.end_col, n.text, n.source   # 1, 1, 7, "foo 42", "a.x"

ast.register_grammar("mini", call)          # ast.parse("foo 42", grammar="mini") 也可
```

### 27.1 可组合语法（错误边界 / 语法一等值 / 符号 / 缩进 / 增量）

**错误边界**：`cut`/`commit` 定回滚边界，`label` 给期望命名，`recover` 失败后继续收；一次给出最远失败点 + 完整期望集合，每条期望自带行列区间。

| 组合子 | 说明 |
|------|------|
| `cut(rule)` / `commit(rule)` | 进入后置提交位（成功时清提交位，失败则标记 committed）；`choice` 命中 committed 立即失败不再试后续分支，`optional`/`many`/`many1` 在 committed 下向上传播失败；`not_`/`and_` 保存并恢复提交位 |
| `label(name, rule)` / `label(rule, name)` | 给期望命名：失败时把该规则的期望项替换为 `name`（保留失败位置与跨度） |
| `recover(rule, sync=None)` | 内部开头复位提交位；失败后跳到 `sync` 同步点（默认跳到下一个换行/文件尾），产出带 `message` `expected` `diagnostic` 字段的 `Error` 节点并记入 `errors` 列表；输入末尾无可恢复区间时返回普通失败（不产生幽灵错误） |
| `parse_report(rule, text, filename="<string>")` | 不抛异常：返回 `{ok, value, errors}`（`errors` 为诊断字典列表，含主点与恢复点） |
| 诊断字典 | `filename` `line` `col` `end_line` `end_col` `offset` `end_offset` `byte_start` `byte_end` `expected`（每条含 `text` + 同款行列/码点/字节区间）`expected_names` `message` |

**grammar 一等值**：语法本身是值，可传递、继承、覆盖、按域挂载；产出的节点仍共用同一份 `line/col/span/byte_*` 位置模型。

| 成员 | 说明 |
|------|------|
| `grammar(name, rules, start=None)` / `grammar(rules, name=..., start=...)` | 构造语法对象：`rules` 为 `{规则名: 规则}` 字典；`start` 未指定时优先 `start` 规则，否则首条规则 |
| `Grammar` 实例 | `.parse(text, filename=...)` `.rule(name)`（返回可 `parse` 的规则实例，可再组合） `.names()` `name` `entry`；`isinstance(g, peg.Grammar)` 可用 |
| `compose(*grammars)` | 合并多条语法/规则表，后者覆盖同名规则；入口取首份非空入口 |
| `extend(base, overlay...)` | 浅拷贝基语法规则表后依次合并覆盖；未显式传语法的规则表不夺入口 |
| `override(grammar, name, rule)` | 返回覆盖单条规则的新语法（不改原语法） |
| `scoped(grammar, prefix, subGrammar)` | 按域挂子语法：克隆子规则并命名为 `prefix.规则名`，重写子语法内命名引用，子入口也绑定为 `prefix`；子规则未定义的名字回退基语法 |
| `rule(name)` / `named(name)` | 命名规则引用，沿当前语法上下文自上而下查找 |

**符号原语**：parse 期把名字绑成 symbol id，改写按 id 走而不是按字符串。

| 组合子 | 说明 |
|------|------|
| `scope(rule, name="")` | 推入一个作用域帧，规则结束后弹出 |
| `declare(nameRule)` | 以 `(scope, name, pos)` 去重登记符号并生成 symbol id；`nameRule` 可为字符串或产出名字的规则 |
| `resolve(nameRule, required=False)` | 沿作用域链查找符号；未命中返回 `id=-1` `resolved=False`；`required=True` 时以 `声明的名字 'x'` 失败 |
| `symbol(name, id=-1)` | 固定符号（不查找作用域） |
| `Symbol` 实例 | `id` `name` `scope` `scope_name` `resolved` `line` `col` `end_line` `end_col` `offset` `end_offset` `refs`（引用位置列表）；放入节点字段时转为字典（`id/name/.../refs`） |

**空白/缩进词法层**：宿主自己认缩进，不必上层另写收块逻辑。

| 组合子 | 说明 |
|------|------|
| `indent(rule=None, tab=8)` | 要求当前行缩进宽度严格大于缩进栈顶，压栈后匹配 `rule`；失败回滚位置与栈 |
| `dedent(rule=None, tab=8)` | 要求缩进宽度小于栈顶且命中已有层级，弹栈后匹配 `rule` |
| `line(rule=None)` | 匹配直到行尾（可包裹子规则，形成行内/引号/首行通行证骨架）；受当前行边界限制 |

**增量状态与两性质**：

| 成员 | 说明 |
|------|------|
| `state(rule, text, filename="<string>")` | 生成不可变快照：`ok` `value` `node`（同 `value`）`errors` `source` `filename` `reused`（复用 memo 条数）`reused_until`（复用到的最远码点偏移） |
| `state.update(newText, filename=None)` | 基于旧快照产出新快照：按字节公共前缀复用旧 memo，只重解析受影响区间；`peg.state(rule, dst, filename)` 也直接接受 `Grammar` |
| packrat + 左递归 | 每条规则按 `(规则 id, 位置, 作用域/语法上下文)` 记忆成功与失败；左递归用种子增长式重算（直接/间接/优先级/括号）；回溯重放命中的 memo 不重复执行语义动作 |
| 复用安全边界 | 仅复用公共前缀内 `maxProbe <= p` 的已完成 memo（零宽断言/词边界正则探测到输入末尾则不复用）；带符号副作用（`declare`/`resolve`/`scope`/`symbol`）的语法自动退化为全量重解析以保证 symbol id 与引用表准确 |
| 位置账本 | 解析、诊断、`ast.line_col`、`sourcemap` 与节点 `line/col/span/byte_*` 共用同一份 `SourceLedger`（一次构建按码点/字节双索引），越界虚拟位置按列递增以给出 EOF 区间 |

```python
# 错误边界：最远失败点 + 完整期望集合
stmt = peg.label("语句", peg.seq(peg.token("let"), ident, peg.token("="), expr))
rep = peg.parse_report(stmt, "let = 1")
rep["ok"]                        # False
rep["errors"][0]["expected"][0]  # {text: "语句", line: 1, col: 4, ...}

# grammar 继承与按域挂载
base = peg.grammar("Lang", {"start": peg.named("stmt"), "stmt": stmt})
ext = peg.extend(base, {"num": peg.map(num, lambda s: int(s))})
ext.names()                      # ["start", "stmt", "num"]
sub = peg.scoped(ext, "tpl", peg.grammar("Sub", {"start": peg.named("stmt")}))
"tpl" in sub.names()             # True（子入口绑定为 tpl，子规则命名 tpl.start）

# 符号绑定（parse 期把名字绑成 symbol id，节点字段里转为字典）
decl = peg.scope(peg.node("Decl", {"name": peg.declare(ident), "use": peg.optional(peg.resolve(ident))}))
n = peg.parse(decl, "x")
n.name["id"], n.name["name"], n.name["resolved"]   # 0, "x", True

# 增量重解析
prog = peg.seq(peg.many(peg.seq(ident, peg.token("="), num, peg.optional(peg.literal(";")))), peg.eof())
st  = peg.state(prog, "a=1;b=2;c=3;d=4")
st2 = st.update("a=1;b=2;c=9;d=4")
st2.reused, st2.reused_until   # 复用条数, 10（公共前缀码点偏移；结果与全量一致）
```

## 28. `quote` — 代码准引用 / hygienic codegen

| 成员 | 说明 |
|------|------|
| `Fragment` / `fragment(text, lang="js")` | 一等代码片段值：`text` `lang` `kind` `render(indent)` `indent(n)` `lines()` `rewrite(mapping)` `len()` `+` 拼接；支持 `match` / `isinstance` / 入容器 |
| `template(tpl, values, lang="js", rename=None, scope=None, **vars)` | 模板生成：占位符 `@{name[:filter]}`（`@@` 字面 `@`），过滤器 `:lit`（默认，按语言字面量转义）`:raw` `:ident` `:json`；点路径取值；多行值自动按当前缩进续行缩进 |
| `Scope` / `gensym(prefix="tmp")` | 作用域重命名：`fresh(base)` `bind(name)` `rename(dict)` `rewrite(code, lang=...)`；`gensym` 生成唯一名 |
| `rewrite(code, mapping, lang="js")` / `prefix_idents(code, prefix, skip=None, lang="js")` | 仅重写标识符，跳过字符串/注释/模板字面；`prefix_idents` 跳过关键字与指定名 |
| `join(list, sep="\n", lang=...)` / `concat(*parts)` / `unquote(frag)` / `text(v)` / `escape(value, lang="js")` | 片段组合与工具 |

```python
from quote import template, Scope
frag = template("function @{name}(x) { return @{body}; }", {"name": "add", "body": 1 + 2})
frag.text       # 'function add(x) { return 3; }'
frag.lang       # 'js'
```

## 29. `cordis` — 插件框架（Cordis 语义 + Python 风格 API）

`ctx = cordis.Context()`：

| 成员 | 说明 |
|------|------|
| `set(name, v)` / `provide(name[, v])` / `get(name, default=None)` / `require(name)` / `has(name)` | 服务注册表；子上下文沿父链继承，本地覆盖不影响父；`require` 缺失抛 `LookupError` |
| `fork()` / `dispose()` | 派生/释放子作用域（子作用域监听、effect、子插件一并回收） |
| `on(event, fn, prepend=False)` / `once(event, fn)` / `off([event[, fn]])` | 事件监听；`on` 返回可 `dispose()` 的句柄（`disposed()` 查询）；事件总线上父↔子双向可达（自→父→子树按注册顺序） |
| `emit(event, *args)` / `serial(...)` / `parallel(...)` / `bail(...)` | 同步派发；`serial/parallel` 收集返回值列表，`bail` 返回首个非 `None` |
| `effect(cb)` | 调用 `cb`，把返回的函数或带 `dispose()` 的对象登记为清理器（逆序清理） |
| `plugin(plugin, config=None, deps=None)` | 在子上下文运行插件：函数 `fn(ctx, cfg)`、对象/类带 `apply(ctx, cfg)`；`deps` 未就绪时延迟启动；返回 `Fork`（`dispose()` / `is_active()` / `ctx`） |
| `inject(deps, cb, config=None)` | 依赖注入：所需服务齐备才运行，后到服务自动触发一次；返回 `Fork` 可取消 |
| `logger(name="cordis")` | 返回带 `info/warn/error/debug` 的 logger |

`dispose` 顺序：先触发 `dispose` 事件 → 逆序执行 effect 清理器 → 递归释放子上下文/注入 → 摘除事件表。

## 30. `util` — SPI（`util.ServiceLoader`）

`util.ServiceLoader(service_type)`，`service_type` 可为 concept、interface、普通类或类型名字符串；也提供 `util.load_services(service_type, modules)` 一步创建并扫描。

| 成员 | 说明 |
|------|------|
| `load(module_or_modules)` | 扫描模块命名空间（`dir` 口径，跳过 `_` 私有名）：匹配的类自动无参实例化登记，匹配的实例直接登记；支持单个模块、列表、字典（取 values）或模块名字符串；重复 load 幂等；返回新增条数 |
| `register(name, provider, priority=0)` | 手工登记（同优先级按登记顺序稳定） |
| `providers()` / `instances()` / `names()` / `first()` / `get(name)` | 按 priority 降序输出 / 名称列表 / 最高优先级实现 / 按名取首个实现 |
| `count()` / `len(loader)` / `iter(loader)` / `clear()` / `service` | 数量 / 迭代 / 清空 / 服务类型描述 |

concept 按结构化方法集合匹配，interface 按类链（`implements`/继承）匹配。

## 31. `proxy` — 仿 Java 动态代理 / 子类代理 / AOP

| 成员 | 说明 |
|------|------|
| `create(target, handler, interfaces=None)` | `target` 为实例 → 子类代理（复制字段、重写方法）；为类或 `None` + `interfaces` → 动态代理（JDK Proxy 风格，按接口/concept 方法集生成类） |
| `subclass(instance, handler)` / `dynamic(interfaces, handler)` | 两种形态的快捷入口（`interfaces` 可为单个类型或列表） |
| `aop(instance, *advices)` | 环绕通知链：`advice(method, args, proceed)` 或带 `invoke(method, args, proceed)` 的对象；`proceed()` 沿用/`proceed(...)`/`proceed([...])` 改写参数；可不调 `proceed` 短路；末尾落到原方法 |
| handler | 函数 `fn(proxy, method, args_list, proceed)` 或对象 `invoke(proxy, method, args_list)`（Java InvocationHandler 风格） |
| 未声明方法 | 经 `__getattr__` 动态生成并转发给 handler；纯接口/类目标无原实现时 `proceed` 抛 `NotImplementedError` |

与 `util.ServiceLoader`、`cordis` 组合即可实现 4.3 的「按 concept 发现实现 → 注册为服务 → 代理拦截 → 事件派发」可插拔处理器。

## 32. `buildgraph` / `incremental` — 增量构建 DAG

`import buildgraph`（`incremental` 为同一实现的别名模块）：

| 成员 | 说明 |
|------|------|
| `Graph(name="graph")` | `add(id, inputs=[], outputs=[], deps=[], stamp="", meta=None, action=None)`（`node()` 同义）；`get/has/remove/ids/nodes/edges/dependencies/dependents` |
| `Graph.topo(targets=None)` | 拓扑排序；环路抛 `ValueError` 并给出环路径；`targets` 取祖先闭包 |
| `Graph.fingerprint(id)` | 节点指纹（sha256）：自身 inputs 文件 `path|mtime|size` + deps 指纹摘要 + output 清单 + stamp/action/meta |
| `Graph.plan(ledger=..., force=False, targets=None)` | 返回 `Plan`：`dirty`/`clean`/`order`/`reasons`/`build_id`/`up_to_date`，方法 `is_dirty/is_clean/reason/to_dict`，可 `len`/迭代脏节点；原因含 `no_record` `build_id_changed` `missing_output` `fingerprint_changed` `forced` |
| `Graph.build(executor, ledger=..., force=False, targets=None, verify=True)` | 按拓扑只执行脏节点：`executor(node)` 或对象 `.build(node)`；节点带可调用 `action` 时可省略 executor；默认校验声明产出存在；逐步原子更新账本；返回 `BuildResult`（`built`/`skipped`/`up_to_date`/`plan`） |
| `Graph.prune(ledger=...)` / `Graph.clean(ledger=...)` | 回收已删除节点/缩小输出清单的旧产物 / 清空全部产物与账本条目（返回被删路径列表） |
| `Ledger(path=".xen-build.json")` | 账本对象：`load/save/get/entries/remove/clear/build_id`，可 `len`/迭代；`Graph.plan/build` 也接受路径字符串 |
| 指纹工具 | `file_stat(path)` `file_fingerprint(path)` `fingerprints(paths)` `hash_file(path)` `build_id()` / `xcache_build_id()` `DEFAULT_LEDGER` |

指纹口径与 `XECCH` 缓存一致：文件 = 秒级 `mtime` + `size`；`build_id` = 当前 `xen` 可执行文件 `mtime+size`（编译器变化整图失效）。

## 33. `sourcemap` — Source Map v3 生成

| 成员 | 说明 |
|------|------|
| `SourceMap(file=None, source=None, source_root="")` / `Builder(...)` | 构造器（同义）；行列 API **1-based**（与 AST 节点/运行时错误同口径），另有 `add_mapping0` 用 0-based |
| `add_mapping(gen_line, gen_col, src_line, src_col, source, name="")` | 记录一条映射（source 可省略用默认 source） |
| `add_node(gen_line, gen_col, node, source=None, name=None)` / `map_node` | 直接消费 AST / `GenericNode` / 位置字典的 `line/col/source` |
| `emit(text)` / `emit_node(text, node, ...)` / `emit_line(text="", node=None, ...)` / `mark(node, ...)` | 代码生成器模式：累积生成代码并自动跟踪行列（中文按码点），`emit_node/emit_line/mark` 在当前位置打映射 |
| `code()` / `line()` / `col()` | 当前生成代码与 1-based 行列（`emit_line` 之后 `line()` 已指向下一行行首） |
| `last_line()` / `last_col()` | 最近一次 `emit_line` / `emit_node` / `mark` 发射前的位置；`add_node` / `add_mapping` 可传 `gen_line=-1`（`gen_col=-1`）表示发射前位置 |
| `set_source_content(source, content)` / `set_file(file)` / `set_source_root(root)` | 填写 `sourcesContent`（按 sources 对齐，缺省 null）/ `file` / `sourceRoot` |
| `sources()` / `names()` / `mappings()` / `encode()` | 有序表与 VLQ 映射串（按生成行列排序编码，增量编码跨行保持状态） |
| `to_dict()` / `to_json(indent=0)` / `save(path, indent=2)` | 标准 v3 JSON（`version/file/sourceRoot/sources/names/mappings/sourcesContent`） |
| 模块函数 | `decode_mappings(mappings, sources=[], names=[])`（解回 1-based 结构化列表；无名字段的 `name` 为 `None` 而非 `""`）、`vlq_encode(n)` / `vlq_decode(s)`、`position(node)`（读节点位置：line/col/end_*/source/start/end/byte_*/kind） |

`GenericNode` 额外暴露 `filename`（同 `source`，源文件名）与 `byte_start`/`byte_end`（UTF-8 字节偏移），与 `line/col/end_*`（码点、1-based）、`start/end/span`（码点、0-based）共同构成统一位置模型，供 4.1 解析节点与 4.6 sourcemap 直接使用。

## 34. `ast` — 语法树接口与可插拔 grammar

`ast` 模块把 x 自身源码（默认语法 `"x"`）或自定义语法（PEG 规则 / 解析函数）解析为 AST 节点对象；`peg` 产出的 `GenericNode` 也可被同一套 API 消费。

| 成员 | 说明 |
|------|------|
| `parse(src[, filename][, grammar])` | 解析源码，返回根节点（默认 `Module`）；`grammar` 可关键字传入，或传已注册语法名 / 解析函数 `fn(src, filename)` / 带 `parse(src, filename)` 的规则对象 |
| `register_grammar(name, fn)` | 注册自定义语法（返回 `fn`）；默认已注册 `"x"` |
| `grammars() -> list` | 已注册语法名列表 |
| `line_col(src[, offset=0]) -> dict` | 0-based 码点偏移 → `{"line", "col", "offset"}`（行列 1-based 按码点） |
| `diagnostic(src, offset, expected[, filename="<string>"[, span=1]]) -> str` | 生成与内置语法 / `peg.parse` 同格式的诊断串 |
| `fail(src, offset, expected[, filename="<string>"[, span=1]])` | 以该诊断抛出（顶层显示 `SyntaxError: file:line:col: ...`），自定义 grammar 的拒载信息统一用这个出口 |
| `dump(node) -> str` | 节点树的 JSON 字符串表示 |
| `walk(node) -> list` | 深度优先（含自身）收集所有后代节点 |
| `literal_eval(src)` | 解析并求值纯字面量表达式（常量） |
| `NodeVisitor` | 可继承的访问者基类：`visit(node)` 分派到 `visit_<类型名>`，未定义则回落 `generic_visit(node)` 遍历子节点 |
| `AST` / `nodes` | AST 节点基类标记 / 全部内置节点类型名列表 |

节点对象属性：

| 属性 | 说明 |
|------|------|
| `type` / `kind` / `_type` | 节点类型名（如 `"Module"`、`"FunctionDef"`、PEG 自定义标签 `"Let"`） |
| `line` / `col` / `end_line` / `end_col` | 1-based 行列（按码点；普通 AST 均有，PEG `GenericNode` 还带完整范围） |
| 字段访问 | 节点字段直接作属性读取（如 `node.name`、`node.body`、`node.args`）；`._fields` / `._field_types` 列出字段名与类型 |
| `children` / `dump()` / `repr()` | 子节点列表 / JSON 串 / 紧凑表示 |
| `start` / `end` / `span` / `text` | 仅 `GenericNode`：0-based 码点起止偏移、`(start, end)`、源码原文切片 |
| `filename` / `source` | `GenericNode` 的源文件名（普通 AST 节点返回 `None`） |
| `byte_start` / `byte_end` | `GenericNode` 的 UTF-8 字节偏移（无源码时 `-1`） |

```python
import ast
node = ast.parse("x = 1\n")
node.type, node.line, node.body[0].type        # "Module", 1, "Assign"

class Names(ast.NodeVisitor):
    def __init__(self): self.names = []
    def visit_Name(self, n): self.names.append(n.id)

v = Names()
v.visit(ast.parse("a = b + c\n"))
print(v.names)                                 # ["a", "b", "c"]

# 自定义 grammar 的统一诊断出口（与内置语法 / peg.parse 同格式）
import re
import peg

ident_rule = peg.regex("[A-Za-z_][A-Za-z0-9_]*")
let_rule = peg.node("Let", {
    "name": peg.map(peg.seq(peg.token("let"), peg.regex("[ \t]+"), ident_rule), lambda x: x[2])
})

def parse_let(src, filename="<string>"):
    if not src.startswith("let "):
        ast.fail(src, 0, "关键字 let", filename, 3)
    rest = src[4:]
    if rest == "" or re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", rest) == None:
        ast.fail(src, 4, "ASCII 标识符", filename, max(1, len(rest)))
    return peg.parse(let_rule, src, filename)

ast.register_grammar("letlang", parse_let)
print(ast.parse("let total", "m.dsl", grammar="letlang").name)   # total
msg = ast.diagnostic("var x", 0, "关键字 let", "demo.dsl", 3)
print(msg)   # SyntaxError: demo.dsl:1:1: 期望 关键字 let（行 1 列 1，偏移 0..3）
print(ast.line_col("注: 42", 2))   # {"line": 1, "col": 3, "offset": 2}（码点计）
```

## 35. `tokenize` — 词法切分

| 成员 | 说明 |
|------|------|
| `tokenize(src) -> list` | 对源码做词法分析，返回 Token 对象列表 |

Token 对象属性：`type`（`"NAME"` / `"NUMBER"` / `"STRING"` / `"OP"` / `"NEWLINE"` / `"INDENT"` / `"DEDENT"` / `"EOF"` 等）、`text`（原始文本）、`line` / `col`（1-based 行列）、`string`（字符串解码值）、`int` / `float`（数字值）。

```python
from tokenize import tokenize
toks = tokenize("x = 1")
print([t.type for t in toks])                  # ["NAME", "OP", "NUMBER", "NEWLINE", "EOF"]
```

## 36. `cmd` — 全局指令管理

读写**全局**指令注册表（`$X_HOME/cmds.json`）：C++ 扩展指令（`xen cmd register`）与 x-lang 脚本指令（`xen_cmd` 语句）同表。

| 成员 | 说明 |
|------|------|
| `cmd.list()` | 全部已注册指令：`[{name, help, kind, path}, ...]`，`kind` 为 `"so"`（C++ 扩展）或 `"script"`（x-lang 脚本） |
| `cmd.info(name)` | 单条指令的同结构字典；不存在返回 `None` |
| `cmd.exists(name)` | 是否已注册 |
| `cmd.remove(name)` | 移除一条，返回是否移除成功；`so` 型顺带删掉复制过去的 `.so` |
| `cmd.registry_path()` | 注册表文件路径 |

```python
import cmd

for c in cmd.list():
    print(c["name"], c["kind"], c["help"])

cmd.remove("stale-tool")     # 清掉一条过期指令
```

C++ 扩展侧有对等接口（扩展 ABI 3 的 `lax_command_*`），CLI 侧是 `xen cmd list|remove` —— 三方操作的是同一张表。

## 模块导入形式

```python
import os                        # os.getcwd()
import os.path as osp            # osp.join("a", "b")
import math as m                 # m.sqrt()
from sys import argv             # argv
from os import getcwd, listdir   # getcwd(), listdir()
import urllib.parse              # urllib.parse.quote()
```

文件模块：`import foo` 查找 `foo.x`（当前目录及编译搜索目录）。
包/命名空间与相对导入（`from . import m`、`import .m`、`..`、`__init__.x`、`__all__`、循环导入）见 [语言参考 · 模块与导入](LANGUAGE.md#8-模块与导入) 与 [包机制](PACKAGES.md#3-导出面与-import-2)。

## 37. `fiso` / `socket` / `openssl` — 统一调用约定

三个原生库直接链接宿主 VM，全量函数签名见 `xen help -l fiso|socket|openssl` 与 `xen help <模块.函数>`（参数错误提示亦取自同一张表）。

| 约定 | 说明 |
|------|------|
| **仅位置参数** | 不支持关键字参数；可选参数省略时必须**从前往后连续传入**，要传第 N 个可选参数就得把前面的都传齐。例如 `socket.http_request("GET", url, {}, "", 30000)`，不能写 `timeout_ms=30000`。 |
| **超时 `timeout_ms`** | 默认 `-1` 为无限等待；非负超时到期时，读取/接收/等待类接口统一返回 `None`。例外：`fiso.read` 的 EOF 返回空 `bytes`（长度为 0 的 `bytearray`），以此区分超时与 EOF。 |
| **二进制数据** | 返回值 `bytes` 的运行时类型为 `bytearray`，`.decode()` 转 `str`；`str.decode()` / `.encode()` 幂等；`hashlib` 与 `openssl.hash` 对 `bytearray` 取原始字节。 |
| **句柄** | 原生 fd / mqd / shm / sem / stream / ssl 句柄均为 `int`，用完须显式 `close`。 |
| **异常** | 系统调用失败抛 `OSError`（含 `errno`）；参数错误抛 `TypeError` / `ValueError`（附准确用法）。 |
| **参数顺序提示** | `openssl.hash(data, alg="sha256")` 与 `openssl.hash_bytes(data, alg="sha256")` 的第一参是数据；误写为 `(alg, data)` 会给出明确的顺序提示。 |

完整逐函数签名与平台差异另见 [x.skills · 10 内置原生库](https://github.com/rxlang/x.skills/blob/main/skills/10-native-libs/SKILL.md)。

[nlohmann/json]: https://github.com/nlohmann/json
[xhash.h]: ../../third_party/xhash/xhash.h

## 38. `app` — Vue 风格响应式原语（语言内核）

`app` 是语言内核自带的响应式模块（原生类 + 实例属性分发实现，**非标准库包**，不计入 45 个内置模块名），提供 Vue 风格响应式状态、副作用订阅与组件模板渲染。语法语义与边界详见 [语言参考 · 第 11.8 节](LANGUAGE.md#118-vue-响应式原语语言内核-app-模块)。

```python
import class app.*    # 通配导入全部公开符号（跳过 '_' 开头），含函数与类
```

| 符号 | 签名 | 说明 |
|------|------|------|
| `ref` | `ref(v) -> Ref` | 响应式引用（类名 `VueRef`）：读 `r.value` 追踪、写触发订阅者 |
| `reactive` | `reactive(dict) -> Reactive` | 响应式代理（类名 `VueReactive`）：键级追踪/触发，点号与下标等价 |
| `computed` | `computed(fn) -> Computed` | 惰性计算属性（类名 `VueComputed`）：脏检查 + 级联触发 |
| `watch` | `watch(src, cb) -> stop()` | 订阅 **ref/computed** 变化，`cb(nv, ov)`；返回取消订阅函数 |
| `watch_effect` / `watchEffect` | `watch_effect(fn) -> stop()` | 立即执行一次并订阅期间读到的所有依赖；返回取消订阅函数 |
| `define_model` / `defineModel` | `define_model(init) -> Ref` | 组件双向绑定模型（带 `is_model` 标记的 ref，配合模板 `v-model`） |
| `create_app` / `createApp` | `create_app(component) -> App` | `component = {"setup": fn, "template": str, "components": {...}, "data": {...}}`；`setup` 须为具名函数或 lambda |
| `h` | `h(tag, props=None, children=None) -> VNode` | 渲染函数 |
| `is_ref` | `is_ref(v) -> bool` | 判断 ref/computed 类响应值 |
| `next_tick` | `next_tick()` | 占位（当前实现为同步刷新模型） |

模块还公开类 `Ref`、`Computed`、`Reactive`、`VNode`、`App`（实际类名 `VueRef` / `VueComputed` / `VueReactive` / `VNode` / `VueApp`），可直接用于 `isinstance`。`app.__all__` 列出 13 个公开函数名。

### App 实例

| 成员 | 说明 |
|------|------|
| `app.mount(target)` | 渲染组件树并挂载，返回根 VNode；`target` 仅作挂载点标注（如 `"#"`），`setup()` 只执行一次（结果按 tag 缓存在 app 上） |
| `app.html` | 当前渲染的 HTML 字符串（每次响应式更新后刷新） |
| `app.tree` | 当前根 VNode |
| `app.force_update()` | 强制重渲染 |

### VNode 实例

| 成员 | 说明 |
|------|------|
| `node.tag` / `node.children` | 标签名 / 子节点列表（文本节点为 `str`） |
| `node.fire(event, ...)` | 同步派发事件（调用 `on_<event>` 处理器并刷新所属 app 视图） |
| `node.html` | 序列化为 HTML |

模板支持：`{{ expr }}` 插值（表达式求值 + HTML 转义；ref 需写 `.value`）、`:attr` / `v-bind:attr` 动态绑定、`@evt` / `v-on:evt` 事件监听（表达式按 exec 模式编译，允许赋值）、`v-bind`（对象展开，动态绑定多个值）、`v-if`、`v-for="x in xs"`（含 `(k, v) in dict` 与 `(idx, item) in list`）、`v-model`（原生元素 / 组件级双向）、组件标签（`components` 字典 + 子 `setup()`）、`<!-- 注释 -->` 与自闭合标签。

### 响应式与模板约定

- 依赖追踪在**读取**时进行：`ref.value` / `reactive.key` / `computed.value` / 模板插值与属性绑定；写入触发订阅者并按依赖键同步刷新所属 app。
- `watch` 的 source **只支持 ref/computed**，传 reactive 字典抛 `watch 目前支持 ref/computed 作为 source`；`watch` 与 `watch_effect` 均返回 `stop()` 用于取消订阅。
- 组件 `v-model` 与 `define_model()` 双向 wire：初值取父目标当前值，写回前值相等短路（不会形成 fwd/back 回环），同一 `(modelRef, parentTarget)` 只 wire 一次；子 `setup()` 必须提供 `define_model()` ref、父目标必须是 ref/computed，否则抛错。
- 组件暂无 props 机制（数据经 `setup` 闭包或共享 ref 传递）；同 tag 组件在同一 app 内共享 `setup` 绑定缓存。
- 同节点 `v-if` 与 `v-for`：`v-if` 先求值（不能引用循环变量），为真后再展开 `v-for`；迭代目标必须是 `list` 或 `dict`。
- `v-bind` 对象展开先于单个属性应用；`on_*` 属性为事件处理器，不出现在 HTML；`input` / `br` / `img` / `hr` 输出为 void 标签。
- `setup()` 返回字典作为模板作用域（ref/computed/函数均可直接引用）；字典字面量中的多行模板串需要显式 `+` 拼接。
