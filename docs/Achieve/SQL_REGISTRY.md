# SQL 与注册表实现

对应源码：`src/sqlmod.cpp`、`third_party/sqlite/`（vendored SQLite amalgamation）、
`src/ir.{h,cpp}`（`registrySeed` 段）、`src/vm.cpp`（`builtinModule` 转发）。
对外接口见 [标准库 · sql / registry](../api/STDLIB.md)。

## 1. 为什么用 SQLite

需求是「一个能存键值树、支持并发读、零运维的嵌入式存储」。三个候选：

| 方案 | 结论 |
|------|------|
| 自己写文件格式 | 要自己处理崩溃一致性、并发、索引；工作量远超收益 |
| 引第三方 KV（LevelDB/RocksDB） | 需要另编库、体积大、交叉编译到四平台成本高 |
| **SQLite amalgamation** | 单文件 `sqlite3.c` + `sqlite3.h`，公有领域，四平台直接编；WAL、事务、SQL 全都现成 |

选 SQLite 的另一个好处：**`sql` 模块和 `registry` 模块共用同一套存储引擎**——注册表
本质上就是「一张 `kv` 表 + 一层路径语义」，不需要第二套存储代码。

`sqlite3.c` 必须由 **C 编译器**编译（`$(TOOL_CC)`）。用 `g++` 编会因 `new` 关键字、
`void*` 隐式转换等报几百个错误；交叉目标要用对应的 `$(CROSS)gcc` / NDK clang。

## 2. `sql` 模块

### 2.1 对象模型：实例 + 句柄

不新增 `ObjType`，用 `InstanceObj` 装一个整数句柄：

```cpp
sqlite3* connOf(Value& self) {          // 从 attrs["handle"] 取回指针
    Value* h = self.as<InstanceObj>()->attr(LAX_UID("handle"));
    return (sqlite3*)(intptr_t)h->u.i;
}
void setHandle(Value& self, void* p) {
    self.as<InstanceObj>()->setAttr(LAX_UID("handle"), Value((int64_t)(intptr_t)p));
}
```

**为什么这么设计**：与 JIT 完全解耦。JIT 不需要知道 `Connection` 是什么，属性读写走
已有的通用 IC；方法调用的就是普通 `NativeMethod`。代价是句柄对用户可见（`conn.handle`
能读到），作为内部约定即可，文档不暴露。

### 2.2 方法表

| 类 | 方法 | 实现要点 |
|----|------|----------|
| `Connection` | `exec(sql)` | `sqlite3_exec`，出错 `runtimeError("SQLError: ...")` |
| | `query(sql)` | `prepare` + 循环 `step`，每行构造 `DictObj`（列名 → 值） |
| | `prepare(sql)` | 返回 `Statement` 实例，句柄存 `sqlite3_stmt*` |
| | `close()` | `sqlite3_close`，句柄置 0 |
| `Statement` | `bind(i, v)` | 参数下标 **0 基**（内部 +1 转给 SQLite） |
| | `step()` | `SQLITE_ROW` → `true`；`SQLITE_DONE` → `false`；否则报错 |
| | `column(i)` | 按下标取列值 |
| | `row()` | 整行拼 `DictObj` |
| | `close()` | `sqlite3_finalize` |

### 2.3 值映射

```cpp
Value sqliteToValue(stmt, i);   // INTEGER→int, FLOAT→float, NULL→None,
                                // TEXT→str, BLOB→str(按字节)
void  bindValue(stmt, i, v);    // None→NULL, bool→int, int→int64,
                                // float→double, 其余→text
```

`bool` 落库为 `0/1`，读回来是 `int`（SQLite 没有布尔类型）——这是有意的：不引入
「读回来类型和写进去不一样」的隐式魔法，用户自己用 `== 1` 判断。

`BLOB` 读成 `str`（字节串），因为 x-lang 的 `str` 本身可以存任意字节；这样
`sqlite3_column_blob` 的 `const void*` 不需要额外类型。

## 3. `registry` 模块

### 3.1 键值模型

类 Windows 的「根 / 子键 / 值」三层结构，落成一张表：

```sql
CREATE TABLE IF NOT EXISTS kv(
  path TEXT NOT NULL,      -- 子键路径，如 'app\cfg'（反斜杠分隔）
  name TEXT NOT NULL,      -- 值名，如 'port'
  type INTEGER NOT NULL,   -- 1=int 2=float 3=text 4=bool
  i INTEGER, r REAL, t TEXT,
  PRIMARY KEY(path, name));
```

- **子键**是隐式的：`path` 里带 `\` 就形成层级，`subkeys("app")` 用前缀扫描 + 去重得到
  `["cfg", "net"]`，不需要额外的键表；
- **`normPath()` 把 `/` 统一成 `\`**，避免同一个键因为分隔符不同存成两份。

`regSet` 用 `INSERT ... ON CONFLICT(path,name) DO UPDATE SET ...` 一条语句完成
「有则更新、无则插入」，不需要先查后写（省一次往返，也避免竞态）。

### 3.2 WAL + 每进程独立连接

```cpp
sqlite3_exec(db, "PRAGMA journal_mode=WAL;", ...);
```

每次 `registry.open(...)` 都 `sqlite3_open` 一个新连接（每进程私有，不共享句柄）。
WAL 模式下多连接并发读不互斥，写由 SQLite 内部串行化——这正是「一个进程一个 VM、
多个 VM 可能读写同一注册表」场景需要的语义，而不需要在 VM 层自己做锁。

### 3.3 三种作用域

| `open(spec)` | 库路径 | 语义 |
|--------------|--------|------|
| `"global"` | `$X_HOME/registry/global.db` | 全局注册表，所有项目共享 |
| `"project"` | `$X_HOME/registry/project-<tag>.db` | 项目级；首开播种 `registrySeed` |
| `"x-uid:<32hex>"` | `$X_HOME/registry/tmp-<hex>.db` | 临时注册表，`create_temp()` 创建 |

**项目标识 `projTag`**：优先用 `IRProgram::pkgName` 的 sha256 前 8 位；没有包名时用
`registrySeed` 的哈希前 8 位；都没有则为 `"default"`。这样不同项目不会共库，
而同一个项目的多次运行会命中同一个库。

**临时注册表 uid**：`/dev/urandom` 取 16 字节（取不到时用时间戳兜底）转 32 位十六进制，
前缀 `x-uid:`。`create_temp()` 只预创建库文件，真正的连接在 `open()` 时建立。

### 3.4 项目注册表播种

```cpp
void seedProjectRegistry(sqlite3* db) {
    // 只在库为空时播种，避免覆盖用户后来的修改
    if (!empty || VM::prog->registrySeed.empty()) return;
    json seed = json::parse(VM::prog->registrySeed);
    for (auto& [path, obj] : seed.items())
        for (auto& [name, v] : obj.items())
            regSet(db, path, name, j2v(v));
}
```

`registrySeed` 是一段 JSON 文本，来源是 `x.json` 的 `registry` 段：

```json
{ "app\\config": { "port": 8080, "name": "xen" } }
```

`xen run` 与 `xen build .` 都会把它写进 `IRProgram::registrySeed`（IR v4 起包机制段，当前 IR v6）。
播种**只发生在库为空时**——用户跑过一次之后自己改的值不会被下次启动覆盖。

种子不是合法 JSON 时静默忽略：注册表照常可用，只是没有预置内容（不让配置错误
把程序整个打死）。

## 4. 接入方式

`builtins.cpp` 的 `createBuiltinModule()` 顶部转发：

```cpp
if (auto* m = createSqlRegistryModule(vm, name)) return m;
```

`sqlmod.cpp` 里 `createSqlRegistryModule(VM&, const std::string& name)` 按名字返回
`ModuleObj*`（`sql` / `registry`），其余返回 `nullptr` 交给后续模块创建逻辑。

新增模块名的三处联动：

1. `compiler.cpp::isBuiltinModuleName()` —— 让编译器把它当内置模块（不再找 `.x` 文件）；
2. `builtins.cpp::createBuiltinModule()` —— 转发到具体实现；
3. 本文档与 [标准库 API](../api/STDLIB.md)。

## 5. 已知边界

| 边界 | 说明 |
|------|------|
| 写锁等待上限 | `openRegDb()` 与 `sql.open()` 均设 `sqlite3_busy_timeout(db, 5000)`：并发写遇锁最多等 5 秒，超时才返回 `SQLITE_BUSY` |
| 临时注册表回收 | `create_temp()` 每次调用顺带 `gcTempRegDbs()`，清理超过 24 小时未访问的 `tmp-*.db`（含 WAL/SHM 伴生文件）；更早的临时库仍可能残留，可手动删 `$X_HOME/registry/tmp-*.db` |
| 值类型只有 4 种 | int / float / text / bool；二进制走 `t` 列（text 可存任意字节） |
| 无事务 API | `exec("BEGIN")` / `exec("COMMIT")` 可用，但没有 `with` 式封装 |
