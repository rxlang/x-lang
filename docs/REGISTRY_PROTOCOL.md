# xen Registry 协议规范

> 状态：v1 定稿（实现前）
> 适用：`xen` 客户端、registry 服务端、包浏览 Web、发布 Action
> 依赖：[包机制 · PACKAGES.md](api/PACKAGES.md)（`.xe` 容器格式与本地装包逻辑）

本文档定义 x-lang 官方包仓库（xen registry）的**协议契约**。它把域名、API、数据模型、
鉴权、发布流程和 CI 模板钉成一份共同依据，使服务端、Web、客户端三条线可以并行实现而
互不阻塞。

---

## 1. 设计原则

1. **registry 只存元信息，不存字节**。真正的 `.xe` 由发布者托管在 GitHub/Gitee release，
   registry 只保存「URL + sha256 + size」。零存储成本、无银行卡、无出流量费。
2. **发布者决定发到哪里**。`--to github` / `--to gitee` / 双发；registry 存**源列表**，
   消费者按可达性挑源。国内线路因此有天然兜底。
3. `.xe` 与摘要**同源产出**。打包和算摘要在同一次 `xen publish` 流程内完成，杜绝人工填错。
4. **全开源**。服务端、协议、客户端改动、部署配置全部公开；用户上传的包二进制不属于本仓库。
5. **精确失败**。同名版本不可覆盖（除非 `--force`）、缺平台产物报错——不做静默降级。

---

## 2. 架构总览

```text
rtcnnavext.de5.net          包浏览市场（Cloudflare Pages，静态站）
  └─ 搜索 / 包详情 / 版本列表 / 依赖树
         └─ 数据全部来自 api.*

api.rtcnnavext.de5.net      Registry API（Cloudflare Workers）
  ├─ GET  /v1/search?q=                       全文搜索
  ├─ GET  /v1/pkgs/:scope/:name               包元信息 + 版本列表
  ├─ GET  /v1/pkgs/:scope/:name/:ver          单版本详情
  ├─ POST /v1/publish                         发布（token 鉴权）
  └─ GET  /v1/meta                            registry 版本 / 统计

D1 (SQLite, 免费额度)        packages / versions / tokens 三张表
包二进制                      发布者自托管于 GitHub / Gitee release
                              registry 仅存 URL + sha256 + size
```

数据流（发布）：

```text
开发者 push tag
   │
   ├─ CI: xen publish --ci
   │      ├─ xen pack            → <name>-<ver>.xe
   │      ├─ sha256 + size
   │      ├─ 上传到目标 release  → tarball URL
   │      └─ POST /v1/publish    → 元信息入库
   │
   └─ registry: 存 {scope,name,ver,deps,urls[],sha256,size}
```

数据流（安装）：

```text
xen add @scope/name@ver
   │
   ├─ GET /v1/pkgs/:scope/:name/:ver  → 元信息 + urls[]
   ├─ 按顺序挑可达源下载 .xe
   ├─ 校验 sha256
   └─ 复用 xen install 装包逻辑 → $X_HOME/module/
```

---

## 3. 命名与版本约定

### 3.1 命名空间

包名统一为 **`@scope/name`**：

- 官方包走 `rxlang` scope：`@rxlang/sql`、`@rxlang/registry`
- 第三方走 GitHub/Gitee owner：`@alice/foo`
- scope 与发布凭证绑定（`XR_TOKEN` 绑定 scope），防止跨 scope 发布

> 注意：`@rxlang/sql` 是 registry 里的**可安装包**；语言内置的 `sql`/`registry` 模块是编译进
> `xen` 的内置模块，两者命名空间不同、互不冲突。

合法标识：`scope` 与 `name` 均为 `[a-z0-9][a-z0-9._-]*`，长度 1–64。

### 3.2 版本号

遵循 semver 核心：`MAJOR.MINOR.PATCH`（如 `1.2.3`）。可选 pre-release 后缀
（`-alpha.1`），但第一版 release tag 只接受稳定版。

### 3.3 git tag 与附件命名

| 项 | 规则 | 示例 |
|----|------|------|
| git tag | `v<version>` | `v1.2.3` |
| 附件名 | `<name>-<version>.xe` | `foo-1.2.3.xe` |
| GitHub URL | `https://github.com/<owner>/<repo>/releases/download/v<ver>/<name>-<ver>.xe` | — |
| Gitee URL | `https://gitee.com/<owner>/<repo>/releases/download/v<ver>/<name>-<ver>.xe` | — |

tag 已存在时发布**报错**，除非 `--force`（见 §7.3）。

---

## 4. API 契约

基址：`https://api.rtcnnavext.de5.net`。全部 JSON，`Content-Type: application/json`。
错误统一返回 `{"error": {"code": "...", "message": "..."}}` + 对应 HTTP 状态码。

### 4.1 `GET /v1/search?q=<kw>&limit=<n>&offset=<n>`

全文搜索包名、描述、标签。

```json
{
  "total": 2,
  "items": [
    {
      "scope": "rxlang",
      "name": "sql",
      "description": "内嵌 SQLite 封装的轻量封装包",
      "tags": ["database", "sqlite"],
      "latest": "1.2.3"
    }
  ]
}
```

`limit` 默认 20、上限 100；`offset` 默认 0。

### 4.2 `GET /v1/pkgs/:scope/:name`

返回包元信息与全部版本（升序）。

```json
{
  "scope": "rxlang",
  "name": "sql",
  "description": "内嵌 SQLite 封装的轻量封装包",
  "tags": ["database", "sqlite"],
  "license": "MIT",
  "repository": "https://github.com/rxlang/x-lang-sql",
  "created_at": "2026-01-15T08:00:00Z",
  "updated_at": "2026-06-01T12:30:00Z",
  "versions": ["1.0.0", "1.1.0", "1.2.3"]
}
```

### 4.3 `GET /v1/pkgs/:scope/:name/:ver`

返回单版本详情——`xen add` 的主入口。

```json
{
  "scope": "rxlang",
  "name": "sql",
  "version": "1.2.3",
  "deps": { "@rxlang/json": "^1.0.0" },
  "sha256": "9f86d081...",
  "size": 20480,
  "urls": [
    {
      "platform": "github",
      "url": "https://github.com/rxlang/x-lang-sql/releases/download/v1.2.3/sql-1.2.3.xe"
    },
    {
      "platform": "gitee",
      "url": "https://gitee.com/rxlang/x-lang-sql/releases/download/v1.2.3/sql-1.2.3.xe"
    }
  ],
  "published_at": "2026-06-01T12:30:00Z"
}
```

`sha256` 与 `size` 对**所有 urls 指向的同一 `.xe`** 生效；`xen add` 逐源尝试下载并校验，
任一源校验通过即安装。

### 4.4 `POST /v1/publish`

发布新版本。鉴权见 §6。

请求体：

```json
{
  "scope": "rxlang",
  "name": "sql",
  "version": "1.2.3",
  "description": "内嵌 SQLite 封装的轻量封装包",
  "tags": ["database", "sqlite"],
  "license": "MIT",
  "repository": "https://github.com/rxlang/x-lang-sql",
  "deps": { "@rxlang/json": "^1.0.0" },
  "sha256": "9f86d081...",
  "size": 20480,
  "urls": [
    { "platform": "github", "url": "https://github.com/.../sql-1.2.3.xe" },
    { "platform": "gitee",  "url": "https://gitee.com/.../sql-1.2.3.xe" }
  ],
  "force": false
}
```

成功：`201 {"scope":"rxlang","name":"sql","version":"1.2.3","url":"https://.../pkgs/..."}`。

服务端校验顺序：token 有效 → scope 匹配 → 标识合法 → version 合法 → **URL 域名白名单**
（§8.2）→ 同版本冲突检查 → 入库。

### 4.5 `GET /v1/meta`

```json
{
  "protocol": "1.0.0",
  "server": "xen-registry/1.0.0",
  "package_count": 42,
  "version_count": 137
}
```

### 4.6 错误码

| HTTP | code | 含义 |
|------|------|------|
| 400 | `invalid_identifier` | scope/name/version 非法 |
| 400 | `url_not_allowed` | tarball URL 不在白名单域名 |
| 400 | `invalid_sha256` | 摘要格式错误（需 64 位 hex） |
| 401 | `unauthorized` | token 缺失或无效 |
| 403 | `scope_mismatch` | token 所属 scope 与发布 scope 不符 |
| 409 | `version_exists` | 同版本已存在且未设 `force` |
| 404 | `not_found` | 包/版本不存在 |
| 422 | `invalid_body` | 请求体字段缺失或类型错误 |
| 429 | `rate_limited` | 发布频率超限 |

---

## 5. 数据模型（D1 / SQLite）

```sql
CREATE TABLE packages (
  scope       TEXT NOT NULL,
  name        TEXT NOT NULL,
  description TEXT NOT NULL DEFAULT '',
  tags_json   TEXT NOT NULL DEFAULT '[]',
  license     TEXT,
  repository  TEXT,
  created_at  TEXT NOT NULL,
  updated_at  TEXT NOT NULL,
  PRIMARY KEY (scope, name)
);

CREATE TABLE versions (
  scope       TEXT NOT NULL,
  name        TEXT NOT NULL,
  version     TEXT NOT NULL,
  deps_json   TEXT NOT NULL DEFAULT '{}',
  sha256      TEXT NOT NULL,
  size        INTEGER NOT NULL,
  urls_json   TEXT NOT NULL,
  published_at TEXT NOT NULL,
  PRIMARY KEY (scope, name, version),
  FOREIGN KEY (scope, name) REFERENCES packages(scope, name)
);

CREATE TABLE tokens (
  id          INTEGER PRIMARY KEY AUTOINCREMENT,
  scope       TEXT NOT NULL,
  token_hash  TEXT NOT NULL UNIQUE,   -- sha256(token)，绝不存明文
  description TEXT,
  created_at  TEXT NOT NULL,
  revoked     INTEGER NOT NULL DEFAULT 0
);

CREATE INDEX idx_search ON packages(description);
CREATE INDEX idx_versions_lookup ON versions(scope, name, published_at);
```

- `*_json` 字段存规范化 JSON 字符串（`tags_json` 为数组，`deps_json`/`urls_json` 为对象/数组）。
- 时间统一 UTC ISO-8601（`2026-06-01T12:30:00Z`）。
- 搜索第一版用 `LIKE` 扫 `description` + `scope`/`name`；量大后再上 FTS5，API 契约不变。

---

## 6. 鉴权（三 token 分离）

三个 token 各管一段，互不越权：

| Token | 用途 | 注入方式 | 必需性 |
|-------|------|---------|--------|
| `GITHUB_TOKEN` | 调用 GitHub API 建 release、传附件 | CI 自动（`permissions: contents: write`） | 发 GitHub 时 |
| `GITEE_TOKEN` | 调用 Gitee API 建 release、传附件 | CI secrets / 本地环境变量 | 发 Gitee 时 |
| `XR_TOKEN` | 向 registry 提交元信息 | CI secrets / 本地环境变量 | 总是 |

规则：

- `XR_TOKEN` 形如 `xr_<random>`，服务端**只存 sha256**，比对时同样哈希后查表；
- 每个 token 绑定一个 `scope`，只能发布该 scope 下的包（`403 scope_mismatch`）；
- 发布请求头：`Authorization: Bearer <XR_TOKEN>`；
- `GITHUB_TOKEN`/`GITEE_TOKEN` 不经过 registry——它们只在客户端/CI 侧用于发 release；
- 更换鉴权方式（如接 GitHub OAuth）只替换这一层，§4 的 API 契约不变。

本地发布时 token 从环境变量读取：`XEN_GITHUB_TOKEN`、`XEN_GITEE_TOKEN`、`XEN_REGISTRY_TOKEN`。

---

## 7. 发布流程

### 7.1 两条发布路径

**路径 A — CI 驱动（推荐，默认）**：`xen init` 埋好模板，push tag `v1.2.3` 自动触发，
`xen publish --ci` 在 CI 内完成打包、发 release、提交元信息。本地零构建、无需装 xen。

**路径 B — 本地驱动（`--local`）**：本地打包 + 发布，用于调 C++ 扩展、离线、验证产物。

`--ci` 与 `--local` **互斥**，避免两处逻辑漂移。

第三方兜底：`xen publish --url <已有release>` 只提交元信息、不代为发 release——不要求
发布者必须把包托管在 GitHub/Gitee。

### 7.2 `--to` 发布目标

```
xen publish --to github          # 只发 GitHub
xen publish --to gitee           # 只发 Gitee
xen publish --to github,gitee    # 双发
```

默认从 `x.mod.json` 的 `publish.targets` 读取，命令行覆盖。未指定且清单也无配置时报错。
只有对应 token 存在时才会真正发布——`--to` 是「意愿」，token 是「能力」。

### 7.3 幂等与覆盖

- registry 端：`(scope,name,version)` 已存在 → `409`，除非请求带 `"force": true`；
- release 端：tag 已存在 → 报错（发布动作不会覆盖已有 release）；
- 因此 `--force` 只更新 registry 元信息，仍需发布者先手动删除旧 release/tag。首版不接受
  「自动删旧 release 再重建」——避免误删与缓存抖动。

---

## 8. 安全

### 8.1 信任根

- `sha256` 是核心信任根：发布时由 `xen` 对打包出的 `.xe` 计算，与二进制同源产出；
- `xen add` 下载后必须校验 sha256，不匹配则拒绝安装并尝试下一个源；
- 全开源 + 域名白名单 + sha256 构成第一版安全基线。

### 8.2 tarball URL 域名白名单

registry 只接受以下域名的 release 附件 URL（防恶意外链、防 link rot 到不可信域）：

- `github.com` / `*.githubusercontent.com`
- `gitee.com`

校验在 `POST /v1/publish` 服务端执行（`400 url_not_allowed`）。

### 8.3 ed25519 签名（v2，本期不实现）

后续可为每个版本增加发布者签名（`name+version+sha256+urls` 的 ed25519 签名），`xen`
内置官方公钥验签，使 registry 数据库被篡改时客户端也能发现。第一版先靠 sha256 + 白名单 + 开源审计。

---

## 9. C++ 扩展的跨平台策略

`.xe` 要求**单文件包含所有平台产物**，但 CI 只在一个平台运行。现有 `xen pack` 逻辑
（`src/main.cpp` 第 619–663 行）：

```text
当前平台产物（必有，三选一）：
  .c++/<当前arch>/<name>.so → .c++/<name>.so（平铺）→ .c++/<name>.cpp（现编）
其他平台产物（可选，预编译）：
  .c++/<arch>/<name>.so
```

安装端为**硬校验**：包里含 C++ 扩展但缺当前平台 `.so` 时直接报错（第 50–53 行），不降级。

因此 `xen init` 生成的 CI 模板分两档自适应（检测 `.c++/` 下是否有 `.cpp`）：

- **纯 `.x` 模块**（无 `.cpp`）→ 单 job，`xen publish --ci`，零构建；
- **含 C++ 扩展**（有 `.cpp`）→ matrix 构建：
  `ubuntu-latest`（x86_64）+ `ubuntu-24.04-arm`（aarch64，公开仓库免费）各编出 `.so`
  并上传 artifact；汇总 job 将各平台 `.so` 放入 `.c++/<arch>/` 后再 `xen pack`。

老平台（x86 / armv7）的 `.so` 由发布者自愿预放。官方包与主流场景覆盖
x86_64 + aarch64 即可。

---

## 10. 客户端子命令

| 命令 | 行为 |
|------|------|
| `xen search <kw>` | `GET /v1/search`，列出匹配包 |
| `xen info @scope/name [@ver]` | 查包详情 / 指定版本 |
| `xen add @scope/name [@ver]` | 拉 tarball → 校验 sha256 → 复用 `xen install` 装包 |
| `xen publish [--to ...] [--ci\|--local] [--force] [--url ...]` | 打包 → 发 release → 提交元信息 |

`xen add` 完全复用现有装包逻辑，只多「从 registry 拿 URL、逐源下载、校验 sha256」三步。

registry 地址内置默认 `https://api.rtcnnavext.de5.net`，可用 `XEN_REGISTRY_URL` 覆盖
（便于自托管与测试）。

---

## 11. 开源仓库拆分

| 仓库 | 内容 |
|------|------|
| `rxlang/xen-registry` | Workers API + D1 schema + `wrangler.toml` + 本文档 |
| `rxlang/xen-registry-web` | Pages 前端（包浏览市场） |
| `rxlang/xen-registry-action` | 发布用 GitHub Action（CI 内注入 token 跑 `xen publish --ci`） |
| `rxlang/x-lang` | 客户端 `search/info/add/publish` 子命令 + 本文档 |

---

## 12. 落地阶段

1. **协议（本文档）** ✅ —— API 契约、D1 schema、元信息格式、鉴权、发布流程、CI 模板
2. **服务端** —— Workers API + D1 + token，部署到 `api.rtcnnavext.de5.net`
3. **Web UI** —— Pages 包浏览市场，接 API
4. **客户端** —— `xen search/info/add/publish`
5. **发布 Action + CI 模板** —— 官方包发布即同步
6. **安全增强（后置）** —— ed25519 签名（v2）

---

## 13. 待办与开放问题

- [ ] 域名 DNS 与 Cloudflare 账号接入（`rtcnnavext.de5.net` / `api.*`）
- [ ] `x.mod.json` 增加 `publish.targets` 字段的 schema 定义（阶段 4 客户端实现时敲定）
- [ ] 搜索从 `LIKE` 升级 FTS5 的触发阈值
- [ ] ed25519 密钥分发与轮换机制（v2）
- [ ] 包下载统计是否采集（隐私边界：第一版不采集）
