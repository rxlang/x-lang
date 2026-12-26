# xen Registry 协议规范

> 状态：v1 定稿；服务端已线上部署（`api.rtcnnavext.de5.net`），本文档以线上实现为准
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
5. **精确失败**。同名版本默认不可覆盖（`--force` 只改非二进制字段，换二进制须 `--republish`）、
   缺平台产物报错——不做静默降级。

---

## 2. 架构总览

```text
registry.rtcnnavext.de5.net 包浏览市场 + 用户中心（Cloudflare Pages，静态站）
  ├─ 公开：搜索 / 包详情 / 版本列表 / 依赖树（数据全部来自 api.*）
  └─ 登录：GitHub / Gitee OAuth → 管理自己的 token、包、scope

api.rtcnnavext.de5.net      Registry API（Cloudflare Workers）
  ├─ 公开读
  │   ├─ GET  /v1/search?q=                   全文搜索
  │   ├─ GET  /v1/pkgs/:scope/:name           包元信息 + 版本列表
  │   ├─ GET  /v1/pkgs/:scope/:name/:ver      单版本详情
  │   └─ GET  /v1/meta                        registry 版本 / 统计
  ├─ OAuth 会话（Web UI 专用，§4.6）
  │   ├─ GET  /v1/auth/login?provider=        302 到平台授权页
  │   ├─ GET  /v1/auth/callback               code → 签名 JWT cookie
  │   ├─ GET  /v1/auth/me                     当前用户
  │   └─ POST /v1/auth/logout                 清 cookie
  ├─ 用户管理（会话 cookie，§4.7–4.8）
  │   ├─ GET/POST/DELETE /v1/tokens           token 列表 / 创建 / 撤销
  │   ├─ GET  /v1/me/pkgs                     我 scope 下的包
  │   └─ DELETE /v1/pkgs/:scope/:name[/:ver]  删版本 / 删整包
  └─ 发布（XR_TOKEN，§4.4）
      └─ POST /v1/publish                     发布 / force / republish

D1 (SQLite, 免费额度)        packages / versions / tokens / tombstones / rate_limits /
                              oauth_diag 等表（会话用签名 JWT cookie，不存表）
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

- 官方包走 `rxlang` scope：`@rxlang/yaml`、`@rxlang/toml`
- 第三方走 GitHub/Gitee owner：`@alice/foo`
- **scope 来源**：`x.mod.json` 增加 `scope` 字段作为包的自描述身份；发布请求体 `scope` 取自
  清单，服务端强校验 `XR_TOKEN` 绑定的 scope 与之一致（不一致 → `403 scope_mismatch`），
  防止跨 scope 发布（见 §6）

> **registry 包不得与内置模块同名**：`sql` / `json` / `registry` 等是编译进 `xen` 的内置模块
> （见 STDLIB.md），import 解析时内置模块优先（PACKAGES.md §5），同名 registry 包会被永久
> 遮蔽、无法被 import。本文档示例一律用非内置名（`yaml` / `toml` / `foo`）。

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

tag 已存在时发布**报错**。要重发同一版本须走 `--republish`（CLI 先删旧 release/tag 再重发，见 §7.3）。

### 3.4 依赖格式桥接（本地清单 ↔ registry）

本地 `x.mod.json` / `x.json` 与 registry 的依赖表示不同，发布时由 `xen publish` 在客户端转换，
服务端收到的永远是规范化后的 registry 格式：

| 层 | 格式 | 示例 |
|----|------|------|
| 本地清单（`deps` / `dependencies`） | 裸名 → 版本约束（精确或 semver 均可） | `{"demo": "1.0.0", "util": "^2.0.0"}` |
| registry / `.xe` 元信息（`deps`） | `@scope/name` → semver range | `{"@alice/demo": "1.0.0", "@rxlang/util": "^2.0.0"}` |

转换规则（阶段 4 客户端实现）：

1. **补 scope**：裸名 `demo` 按以下顺序确定 scope——
   ① 若值已含 `@`（如 `@bob/demo`）则原样保留；
   ② 否则查 `x.lock.json` 里该包记录的 scope（新增字段，见下）；
   ③ 再否则按**当前发布包的 scope** 补全（同 scope 依赖的常见情况）；
   ④ 仍无法确定 → **报错**，不猜。
2. **版本原样传递**：本地写 `1.0.0` 就传 `1.0.0`，写 `^2.0.0` 就传 `^2.0.0`。
   精确版本是合法 semver 约束，服务端不改写、不强制加 `^`。
3. **scope 写回锁文件**：`x.lock.json` 的 package 条目增加 `scope` 字段（`xen add` 安装时写入），
   让后续发布能精确还原依赖归属，不依赖步骤 ③ 的兜底。

> 注意：`xen add` 安装时从 registry 拿到 `@scope/name`，落盘到本地 `module/<name>/` 时**丢掉
> scope**（本地 import 仍用裸名）。这是两套命名空间的边界，不是 bug——本地层不隔离同名包，
> registry 层才隔离。

---

## 4. API 契约

基址：`https://api.rtcnnavext.de5.net`。全部 JSON，`Content-Type: application/json`。
错误统一返回 `{"error": {"code": "...", "message": "..."}}` + 对应 HTTP 状态码。

### 4.1 `GET /v1/search?q=<kw>&limit=<n>&offset=<n>&category=<cat>`

全文搜索包名、描述、标签、分类；`category` 可选，按分类精确过滤（见 §4.10）。
Web UI 按 `limit=12` 分页加载，**不一次显示全部**。

```json
{
  "total": 2,
  "items": [
    {
      "scope": "rxlang",
      "name": "yaml",
      "description": "YAML 1.2 解析与序列化，流式 API",
      "tags": ["yaml", "config"],
      "categories": ["config", "parser"],
      "latest": "1.2.3"
    }
  ]
}
```

`limit` 默认 20、上限 100；`offset` 默认 0；`category` 默认空（不过滤）。

### 4.2 `GET /v1/pkgs/:scope/:name`

返回包元信息与全部版本（升序）。

```json
{
  "scope": "rxlang",
  "name": "yaml",
  "description": "YAML 1.2 解析与序列化，流式 API",
  "tags": ["yaml", "config"],
  "categories": ["config", "parser"],
  "readme": "# YAML\n\n来自 publish.README.md 的 Markdown 文本，展示页渲染",
  "license": "MIT",
  "repository": "https://github.com/rxlang/x-lang-yaml",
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
  "name": "yaml",
  "version": "1.2.3",
  "deps": { "@rxlang/toml": "^1.0.0" },
  "sha256": "9f86d081...",
  "source_hash": "7c9e...（urls 指纹；响应必返回，请求可选，缺省由服务端按 urls 计算）",
  "size": 20480,
  "urls": [
    {
      "platform": "github",
      "url": "https://github.com/rxlang/x-lang-yaml/releases/download/v1.2.3/yaml-1.2.3.xe"
    },
    {
      "platform": "gitee",
      "url": "https://gitee.com/rxlang/x-lang-yaml/releases/download/v1.2.3/yaml-1.2.3.xe"
    }
  ],
  "published_at": "2026-06-01T12:30:00Z"
}
```

`sha256` 与 `size` 对**所有 urls 指向的同一 `.xe`** 生效；`xen add` 逐源尝试下载并校验，
任一源校验通过即安装。

`source_hash` 是**可下载源集合的指纹**（对 urls 按 platform+url 排序后做 SHA-256），与二进制
`sha256` 解耦：换镜像/换下载地址会变，换 `.xe` 内容不一定变。`xen add` 用它比对本地源缓存
（§10.1）：服务端 `source_hash` 与缓存 sidecar 一致则跳过下载直接复用。历史包缺该字段时回退用
`sha256` 兜底。

### 4.4 `POST /v1/publish`

发布新版本。鉴权见 §6。

请求体：

```json
{
  "scope": "rxlang",
  "name": "yaml",
  "version": "1.2.3",
  "description": "YAML 1.2 解析与序列化，流式 API",
  "tags": ["yaml", "config"],
  "categories": ["config", "parser"],
  "readme": "# YAML\n\n（可选）取自项目根 publish.README.md，上限 200KB",
  "license": "MIT",
  "repository": "https://github.com/rxlang/x-lang-yaml",
  "deps": { "@rxlang/toml": "^1.0.0" },
  "sha256": "9f86d081...",
  "source_hash": "7c9e...（urls 指纹；响应必返回，请求可选，缺省由服务端按 urls 计算）",
  "size": 20480,
  "urls": [
    { "platform": "github", "url": "https://github.com/.../yaml-1.2.3.xe" },
    { "platform": "gitee",  "url": "https://gitee.com/.../yaml-1.2.3.xe" }
  ],
  "force": false,
  "republish": false
}
```

`force` 与 `republish` 均为可选布尔，默认 `false`，**互斥**（同时为 true → `invalid_body`）：

- `force`：仅用于修正**非二进制元信息**（description / tags / categories / readme / license /
  repository / deps；服务端对 packages 行做非二进制字段 upsert，对 versions 行只改 deps/source_hash）。
  若请求中的 `sha256`/`size`/`urls` 与库中记录不一致 → `409 binary_immutable`，不会改动信任根。
- `republish`：用于真正重发二进制（换 `.xe`，sha256/urls 可变）。调用方**必须先自行删除旧
  release 与 tag**（CLI 用已存的 `XEN_GITHUB_TOKEN`/`XEN_GITEE_TOKEN` 走平台 API 完成，见 §7.3），
  再带 `republish: true` 提交——服务端允许覆盖该版本的全部字段。

成功：`201 {"scope":"rxlang","name":"yaml","version":"1.2.3","url":"/v1/pkgs/rxlang/yaml/1.2.3"}`
（`url` 为相对路径）。`readme` 超过 200KB → `413 readme_too_large`。

服务端校验顺序：限流 → token 有效 → 标识合法（scope/name/version）→ scope 匹配 →
`force`/`republish` 互斥 → **URL 域名约束**（§8.2）→ `sha256` 格式 → `size` 合法 →
`readme` 大小 → 计算/校验 `source_hash` → **墓碑冷却检查**（§4.8）→ 同版本冲突检查 →
按 `force`/`republish` 决定拒绝或覆盖 → 入库并惰性清理过期墓碑。

### 4.5 `GET /v1/meta`

```json
{
  "protocol": "1.0.0",
  "server": "xen-registry/1.0.0",
  "package_count": 42,
  "version_count": 137,
  "capabilities": {
    "source_hash": true,
    "categories": true,
    "readme": true,
    "history": true,
    "cache_ttl": 30
  }
}
```

`capabilities` 供客户端探测服务端能力，做向前兼容（老服务端缺字段则关闭相应特性）。

### 4.10 `GET /v1/categories`

全站分类清单，供 Web UI 分类过滤栏（按包数降序）。

```json
{ "items": [{ "name": "config", "count": 7 }, { "name": "parser", "count": 4 }] }
```

### 4.11 `GET /v1/pkgs/:scope/:name/history`

版本历史时间线（一次取全部版本的元信息，避免 N+1 请求），供 Web UI 历史详情页。

```json
{
  "items": [
    {
      "version": "1.2.3",
      "deps": { "@rxlang/toml": "^1.0.0" },
      "sha256": "9f86d081...",
      "source_hash": "7c9e...",
      "size": 20480,
      "urls": [{ "platform": "github", "url": "https://..." }],
      "published_at": "2026-06-01T12:30:00Z"
    }
  ]
}
```

按 `published_at` 降序（最新在前）。

### 4.12 查询缓存与限流

所有公开读端点（`meta` / `search` / `categories` / `pkgs`）带响应头：

- `Cache-Control: public, max-age=30` —— 浏览器/CDN 边缘缓存 30 秒；
- `ETag: "<sha256(body)>"` —— 客户端带 `If-None-Match` 且命中返回 `304 Not Modified`。

限流（D1 计数，按 `CF-Connecting-IP`，缺失时回退 `X-Forwarded-For` 首段，60 秒窗口）：
读接口 180 次/分，`publish` 20 次/分。
超限返回 `429 {"error":{"code":"rate_limited",...}}` + `Retry-After: 60` + `X-RateLimit-*`。
DB 不可用时 fail-open（不阻断正常请求）。

### 4.6 OAuth 会话（Web UI 专用）

Web UI 用 GitHub / Gitee OAuth **授权码模式**登录；CLI 不走这里，仍用 Web UI 创建的 `XR_TOKEN`
（§6）。三个 token 的分工不变。

| 端点 | 行为 |
|------|------|
| `GET /v1/auth/login?provider=github\|gitee` | 生成随机 `state` 写入 `xen_oauth_state` cookie（5 分钟）防 CSRF → 302 到平台授权页，申请 `read:user` + `read:org`（Gitee 用 `user_info`，GitHub 另带 `prompt=consent`）；**无 `redirect` 参数**，`redirect_uri` 固定为 callback URL |
| `GET /v1/auth/callback?provider=...&code=...&state=...` | 校验 state → code 换 access_token → 取 `{login, avatar}` → 计算 scopes（login + 所属组织）→ 按**轮换规则**签发/沿用签名 JWT，写入 `HttpOnly; Secure; SameSite=None; Path=/` cookie（子域下附加 `Domain=.rtcnnavext.de5.net`）→ 302 回 `FRONTEND_URL`（默认 `/`），并落一条 `oauth_diag` 诊断记录 |
| `GET /v1/auth/me` | 返回当前用户 `{"login":"alice","provider":"github","scopes":["alice", ...]}`；无有效 cookie → `401` |
| `POST /v1/auth/logout` | 清 cookie → `{"ok":true}`；服务端无状态，靠 exp 自然失效 |

**JWT 有效期与轮换**：

- JWT claims 含 `{login, provider, scopes, iat, exp}`，`exp = iat + 7d`；
- 每次 OAuth 登录成功（callback）都视为一次"活跃登录"，按下面规则决定是否重签：
  - 无有效 cookie → 签发新 JWT（`iat = now`）；
  - 有有效 cookie 且 `login`/`provider` 一致、但 `now - iat < 24h` → **沿用旧 JWT**，不重签
    （一天最多轮换一次；换账号则强制重签）；
  - 有有效 cookie 且 `now - iat >= 24h` → **重签**，新 `iat = now`，有效期刷新为 7 天；
- 效果：7 天窗口内只要用户每天或隔几天登录一次，会话就自动续期；单日反复登录不会重置计时。
  连续 7 天不登录则自然过期，重新走 OAuth。

> **会话不存库**：JWT 用 Workers secret 签名，D1 不加 sessions 表，轮换判定只读 cookie 里的
> `iat`，无副作用。代价是无法服务端单点吊销，7 天过期兜底。Web UI 信任 cookie 里的
> `login`/`provider`/`scopes`（scopes 在登录时由平台组织列表写入 JWT，并非每次请求实时调平台 API；见下）。

**scope 归属规则**（谁能为某个 scope 建 token / 删包）：

- `claims.scopes` 由 `login`（小写）与其**所属组织列表**构成（GitHub `/user/orgs`、Gitee
  `user/orgs`），登录后写入 JWT；权限判断即 `scope ∈ claims.scopes`；
- 官方 `rxlang` scope 按组织成员管理（org `rxlang` 的成员可建该 scope 的 token），不另设名单；
- 校验失败 → `403 scope_forbidden`。

### 4.7 token 管理（会话 cookie 鉴权）

| 端点 | 行为 |
|------|------|
| `GET /v1/tokens` | 列出当前登录者（`owner_login` + `provider`）创建的 token，按 id 降序；返回 `id/scope/prefix/description/created_at/revoked`，`prefix` 为存储 hash 前 8 位，不回 sha256 全文/明文 |
| `POST /v1/tokens` | 入参 `{"scope":"alice","description":"CI"}`；先按 §4.6 `claims.scopes` 校验，再生成 `xr_<uuid去横线>`、存 sha256 → `201 {"token":"xr_...","prefix":"xr_ab12cd34","scope":"alice"}`（`prefix` 为明文前 8 位）。**明文仅此一次返回**，用户自行存进 CI secrets |
| `DELETE /v1/tokens/:id` | 校验创建者 login + provider 一致后置 `revoked=1`（软撤销，留审计）→ `{"ok":true}`；非本人 → `403`，不存在 → `404` |

> CLI 需要 token 时：Web UI 创建 → 复制明文 → 配到 `XEN_REGISTRY_TOKEN` / CI secrets。
> 这条链是 token 唯一的签发入口，不提供 CLI 自助建 token。

### 4.8 包管理（会话 cookie 或 XR_TOKEN 鉴权）

| 端点 | 行为 |
|------|------|
| `GET /v1/me/pkgs` | 当前用户有权限的 scope 下的包列表（含每包版本数、最新时间），供 Web UI「我的包」面板 |
| `DELETE /v1/pkgs/:scope/:name/:ver` | 删单个版本；需 scope 归属权限（cookie）或匹配 scope 的 XR_TOKEN；**只删 registry 记录，不动 GitHub/Gitee release** |
| `DELETE /v1/pkgs/:scope/:name` | 删整包（级联删所有版本）；需 scope 归属权限；包不存在 → `404` |

**墓碑（tombstone）与重发冷却**：

- 每次删除（单版本或整包）在 `tombstones` 表写一条记录，记 `(scope, name, ver?, deleted_at)`；
- **24 小时冷却期内**：同名同版本调用 `POST /v1/publish` → `409 tombstone_active`，
  防止刚删就重发导致 CDN / 本地缓存混淆；`GET` 侧按不存在处理（`404`）；
- **24 小时后**：墓碑记录失效，同名版本可重新发布；服务端在 `POST /v1/publish` 时惰性清理
  过期墓碑；
- 整包删除的墓碑以 `ver = '*'` 标记，冷却期内该包所有版本均不可发布。

> 删除后本地已装的包不受影响（`.xe` 在用户本机），只是无法再从 registry 发现/安装该版本。
> 如需同时下线二进制，发布者自行删 release 附件——registry 不跨系统操作。

### 4.9 错误码

| HTTP | code | 含义 |
|------|------|------|
| 400 | `invalid_identifier` | scope/name/version 非法 |
| 400 | `url_not_allowed` | tarball URL 域名不在允许范围（§8.2） |
| 400 | `invalid_sha256` | 摘要格式错误（需 64 位 hex） |
| 400 | `invalid_provider` | OAuth provider 不支持（仅 github/gitee） |
| 401 | `unauthorized` | token / 会话 cookie 缺失或无效 |
| 401 | `oauth_failed` | OAuth code 换取或用户态获取失败 |
| 403 | `scope_mismatch` | XR_TOKEN 所属 scope 与发布 scope 不符 |
| 403 | `scope_forbidden` | 当前用户无权管理该 scope（非本人、非组织成员） |
| 404 | `not_found` | 包 / 版本 / token 不存在 |
| 409 | `version_exists` | 同版本已存在，既未设 `force`/`republish` |
| 409 | `binary_immutable` | `force` 请求试图变更 sha256/size/urls（须改用 `republish`） |
| 409 | `tombstone_active` | 版本在删除后 24h 冷却期内，暂不可重发 |
| 413 | `readme_too_large` | `readme` 超过 200KB |
| 422 | `invalid_body` | 请求体字段缺失或类型错误（含 `force` 与 `republish` 同时为 true、`size` 非法、JSON 解析失败） |
| 429 | `rate_limited` | 读 / 写频率超限（带 `Retry-After: 60`、`X-RateLimit-*`） |
| 500 | `internal_error` | 服务内部错误 / OAuth 未配置 |

---

## 5. 数据模型（D1 / SQLite）

```sql
CREATE TABLE packages (
  scope       TEXT NOT NULL,
  name        TEXT NOT NULL,
  description TEXT NOT NULL DEFAULT '',
  tags_json   TEXT NOT NULL DEFAULT '[]',
  categories_json TEXT NOT NULL DEFAULT '[]',  -- 多分类，Web UI 过滤
  readme      TEXT NOT NULL DEFAULT '',        -- publish.README.md 文本，展示页渲染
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
  source_hash TEXT NOT NULL DEFAULT '',  -- urls 指纹，CLI 本地源缓存比对
  size        INTEGER NOT NULL,
  urls_json   TEXT NOT NULL,
  published_at TEXT NOT NULL,
  PRIMARY KEY (scope, name, version),
  FOREIGN KEY (scope, name) REFERENCES packages(scope, name)
);

CREATE TABLE tokens (
  id          INTEGER PRIMARY KEY AUTOINCREMENT,
  scope       TEXT NOT NULL,
  owner_login TEXT NOT NULL,          -- 创建者 OAuth login（github/gitee），用于管理面归属
  provider    TEXT NOT NULL,          -- github | gitee，标识登录来源
  token_hash  TEXT NOT NULL UNIQUE,   -- sha256(token)，绝不存明文
  description TEXT,
  created_at  TEXT NOT NULL,
  revoked     INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE tombstones (
  scope       TEXT NOT NULL,
  name        TEXT NOT NULL,
  version     TEXT NOT NULL,            -- 具体版本，或 '*' 表示整包删除
  deleted_at  TEXT NOT NULL,
  PRIMARY KEY (scope, name, version)
);

CREATE TABLE rate_limits (          -- 429 限流计数（60s 窗口）
  key TEXT PRIMARY KEY,             -- bucket:ip:minute
  n INTEGER NOT NULL DEFAULT 0,
  updated_at TEXT NOT NULL
);

CREATE TABLE oauth_diag (           -- OAuth callback 组织列举诊断，仅排障用
  login TEXT NOT NULL,
  provider TEXT NOT NULL,
  org_status INTEGER,               -- 平台 orgs API 的 HTTP 状态
  org_body TEXT,                    -- 响应体前 2000 字符
  error TEXT,
  token_scopes TEXT,                -- GitHub x-oauth-scopes
  created_at TEXT NOT NULL
);

CREATE INDEX idx_search ON packages(description);
CREATE INDEX idx_versions_lookup ON versions(scope, name, published_at);
CREATE INDEX idx_tokens_owner ON tokens(owner_login, provider, revoked);
CREATE INDEX idx_tombstones_expiry ON tombstones(deleted_at);
```

- `*_json` 字段存规范化 JSON 字符串（`tags_json` 为数组，`deps_json`/`urls_json` 为对象/数组）。
- 时间统一 UTC ISO-8601（`2026-06-01T12:30:00Z`）。
- 搜索第一版用 `LIKE` 扫 `description` + `scope`/`name`；量大后再上 FTS5，API 契约不变。
- **无 sessions 表**：OAuth 会话是签名 JWT cookie（§4.6），D1 不存会话；`oauth_diag` 只记录
  callback 时的组织列举结果供排障，不参与鉴权。
- token 明文只存在于创建响应与用户的 CI secrets 中，D1 永远只有 `token_hash`。
- **tombstones 只保留 24h**：过期记录在 `POST /v1/publish` 时惰性删除；无需定时任务。
- **`x.lock.json` 增加 `scope` 字段**（客户端侧，非本 D1）：`packages` 条目由
  `{"version","integrity"}` 扩为 `{"scope","version","integrity"}`，供 deps 桥接精确还原
  依赖归属（§3.4）；旧锁文件缺 scope 时按 §3.4 步骤 ③ 兜底。

---

## 6. 鉴权（OAuth 登录 + 三 token 分离）

两条**独立**通道，不要混为一谈：

- **Web UI 用户通道**：GitHub/Gitee **OAuth 登录** → 签名 JWT cookie → 管理 token / scope / 包（§4.6–4.8）；
- **CLI / CI 发布通道**：`XEN_REGISTRY_TOKEN` 等三 token → 发布 / 重发（§4.4）。

OAuth **只解决"人是谁"**，不参与包发布。CLI 不登录、不拿 OAuth token，仍用 Web UI 生成并
复制出来的 `XEN_REGISTRY_TOKEN`（本文部分章节简称 `XR_TOKEN`，token 串以 `xr_` 开头）
——这样 CI 无需交互式授权。

三个 token 各管一段，互不越权（CLI 从同名环境变量读取）：

| 环境变量 | 用途 | 注入方式 | 必需性 |
|-------|------|---------|--------|
| `XEN_GITHUB_TOKEN` | 调用 GitHub API 建 release、传附件 | CI secrets / 本地环境变量 | 发 GitHub 时 |
| `XEN_GITEE_TOKEN` | 调用 Gitee API 建 release、传附件 | CI secrets / 本地环境变量 | 发 Gitee 时 |
| `XEN_REGISTRY_TOKEN` | 向 registry 提交元信息、删包（简称 XR_TOKEN） | CI secrets / 本地环境变量 | 总是 |

规则：

- `XEN_REGISTRY_TOKEN` 形如 `xr_<random>`，**只在 Web UI 创建时明文返回一次**（§4.7），
  服务端**只存 sha256**，比对时同样哈希后查表；
- 每个 token 绑定一个 `scope` 与创建者 `owner_login`，只能发布该 scope 下的包
  （`403 scope_mismatch`）；
- 发布请求头：`Authorization: Bearer <XEN_REGISTRY_TOKEN>`；
- `XEN_GITHUB_TOKEN`/`XEN_GITEE_TOKEN` 不经过 registry——它们只在客户端/CI 侧用于发 release；
- **token 吊销**：Web UI `DELETE /v1/tokens/:id` 置 `revoked=1`，服务端比对时跳过已撤销 token
  → 发布侧得到 `401 unauthorized`。

Web UI 创建 token 时选 scope，scope 归属由 OAuth 实时校验（§4.6）：本人 login 或所属组织成员。

---

## 7. 发布流程

### 7.1 两条发布路径

**路径 A — CI 驱动（推荐，默认）**：`xen init` 生成**唯一一份通用模板**（不按项目形态
分档，见 §9），push tag `v1.2.3` 自动触发，`xen publish --ci` 在 CI 内完成打包、发 release、
提交元信息。本地零构建、无需装 xen。

**路径 B — 本地驱动（`--local`）**：本地打包 + 发布，用于调 C++ 扩展、离线、验证产物。

`--ci` 与 `--local` **互斥**，避免两处逻辑漂移。

第三方兜底：`xen publish --url <已有release>` 只提交元信息、不代为发 release——适用于
「包已托管在 GitHub/Gitee 生态、只是不想让 xen 代发」的发布者；URL 仍须满足 §8.2 域名约束。

### 7.2 `--to` 发布目标

```
xen publish --to github          # 只发 GitHub
xen publish --to gitee           # 只发 Gitee
xen publish --to github,gitee    # 双发
```

默认从 `x.mod.json` 的 `publish.targets` 读取，命令行覆盖。未指定且清单也无配置时报错。
只有对应 token 存在时才会真正发布——`--to` 是「意愿」，token 是「能力」。

### 7.3 幂等、覆盖与重发

版本是**不可变**的：正常发布遇到 `(scope,name,version)` 已存在 → `409`。确需改动时分两种，
由 `--force` 与 `--republish` 明确区分：

| 场景 | 选项 | 行为 | 是否动二进制 |
|------|------|------|------|
| 改错描述 / 标签 / 依赖 / license | `--force` | 仅覆盖非二进制元信息；sha256/size/urls 必须与库中一致，否则 `409 binary_immutable` | 否 |
| 换 `.xe`（修 bug、换编译器产物） | `--republish` | CLI 删旧 release/tag → 重传 → 带 `republish: true` 覆盖该版本全部字段 | 是 |

`--force` 与 `--republish` 互斥。

**`--republish` 的重发流程**（CLI 已持有 token，直接走平台 API，无需手动操作）：

```text
1. 预检：GET /v1/pkgs/:scope/:name/:ver 拿到当前 urls 与 sha256，确认版本存在
2. 删 release 附件 + tag：
     GitHub  → DELETE /repos/<owner>/<repo>/releases/<id>  +  DELETE /git/refs/tags/v<ver>
     Gitee   → DELETE /api/v5/repos/<owner>/<repo>/releases/<id> + 删 tag
     用 XEN_GITHUB_TOKEN / XEN_GITEE_TOKEN，缺对应 token → 报错，不继续
3. xen pack 重新产出 .xe → 算新 sha256/size → 重新上传并建回 tag v<ver>
4. POST /v1/publish 带 "republish": true + 新 urls/sha256/size → 覆盖版本记录
```

> **失败边界**：步骤 2 删除成功但步骤 3/4 失败时，registry 仍留旧记录、release 已空——
> 此时 `xen add` 会拿到旧 URL 而 404。CLI 必须在步骤 4 成功后才打印「重发完成」，失败时
> 明确提示「release 已删除、registry 未更新，请重跑 `--republish` 或人工回滚」。首版不做
> 自动回滚（避免误删与缓存抖动），但**把中间状态讲清楚**，不做静默降级。

> 注意：只有 token 绑定的 scope 与待发布包一致时才允许重发；删除是破坏性操作，`--force`
> 永远不触发删除。

---

## 8. 安全

### 8.1 信任根

- `sha256` 是核心信任根：发布时由 `xen` 对打包出的 `.xe` 计算，与二进制同源产出；
- `xen add` 下载后必须校验 sha256，不匹配则拒绝安装并尝试下一个源；
- 全开源 + 域名约束 + sha256 构成第一版安全基线。

### 8.2 tarball URL 域名约束

registry 只接受托管在 **GitHub / Gitee 生态**下的附件 URL——即这两个平台各自的官方域名及其
子域，不要求必须是 release 附件（Pages 直链、自建镜像只要域名归属正确也可）：

- GitHub：`github.com` 及任意子域、`githubusercontent.com` / `github.io` 及任意子域
- Gitee：`gitee.com` 及任意子域、`gitee.io` / `giteeusercontent.com` 及任意子域

判定用「host 等于根域或以 `<根域>.` 为后缀」，做小写化 + 去端口后匹配，防后缀伪装
（`evilgithub.com` 不予放行）。校验在 `POST /v1/publish` 服务端执行（`400 url_not_allowed`）。
放开到子域是为了让 GitHub/Gitee Pages 与 CDN 加速域名可用，仍把外链锁在这两家生态内。

### 8.3 ed25519 签名（v2，本期不实现）

后续可为每个版本增加发布者签名（`name+version+sha256+urls` 的 ed25519 签名），`xen`
内置官方公钥验签，使 registry 数据库被篡改时客户端也能发现。第一版先靠 sha256 + 域名约束 + 开源审计。

---

## 9. C++ 扩展的跨平台策略

### 9.1 判断时机：运行时，不在 init

`xen init` 是**一次性脚手架**：执行时项目尚未编写（`--module` 甚至会预放一个示例
`.c++/<name>.cpp`），无法确定项目最终是纯 `.x` 还是含 C++ 扩展。因此**任何"按项目形态
选择模板档位"的判断都不能放在 init**。

而且 GitHub Actions 的 `matrix` 是 job 级静态定义的，无法在运行时按检出内容动态分档。

**结论：init 生成唯一一份通用模板，零判断。** 形态判断交给 `xen pack` 在运行时完成——
它本身就是自适应的（见 9.2）。

### 9.2 `xen pack` 的运行时自适应

现有逻辑（`src/main.cpp` 第 619–663 行）：

```text
当前平台产物（必有，三选一）：
  .c++/<当前arch>/<name>.so → .c++/<name>.so（平铺）→ .c++/<name>.cpp（现编）
其他平台产物（可选，预编译）：
  .c++/<arch>/<name>.so
```

- 纯 `.x` 模块（无 `.c++/*.cpp`）→ 不编扩展，正常打包；
- 含 `.cpp` → 现编**当前构建平台**的 `.so`。

安装端为**硬校验**：包里含 C++ 扩展但缺当前平台 `.so` 时直接报错（第 50–53 行），不降级。

`xen add` 选源顺序（匹配到即下载对应摘要，绝不下载错误架构的包）：

1. `urls` 中 `platform` 等于当前 arch 的单平台包（优先）；
2. `platform=any` 的全平台合一包（当前平台无单平台包时兜底）；
3. 老格式 `platform=github|gitee`（无架构信息时兼容）。

若 `urls` 已列出平台化产物但不含当前平台，安装前即报错并列出可用平台，不消耗下载流量。
本地源缓存按 `source_hash + 当前平台` 隔离，避免多平台间串台。

### 9.3 跨平台 `.so` 的来源：自维护交叉编译工具链

先分清两类包（理解本节的前提）：

- **纯 `.x` 包（绝大多数）**：`.x` 源码编译出的 `.e`（IR）是 `arch=ANY`、**平台无关**的，
  只有 C++ 扩展才分平台。因此一次 `xen pack` 产物就全平台通用，**无需任何多平台处理**。
- **含 C++ 扩展的包**：才需要各平台的 `.so`，才涉及本节。

> **易混点**：x-lang 自身的构建（`build.yml` 把 x 源码编成 `xen` 二进制）已全平台产出、可从
> release 直接下载；但那是 **xen 本体**，与模块打包无关。本节处理的是 `xen pack` 把**用户
> 模块**编成 `.xe` 时，其中 C++ 扩展的跨平台编译——两套机制，不要混为一谈。

**决策：维护一套交叉编译工具链，让单个 xen 在一个环境里编出全平台 `.so`。**

现状约束：`pkgCompileCxx`（`src/pkg.cpp` 第 413–436 行）用 `#if defined(__aarch64__)` 等宏
**按 xen 自身编译目标**硬选编译器，所以单个 x86_64 xen 只能编 x86_64 的 `.so`。改造为
**按目标平台参数选编译器**：

```cpp
const char* cxxFor(uint8_t arch) {
  switch (arch) {
    case XE_ARCH_X86_64:         return "g++";
    case XE_ARCH_X86:            return "g++ -m32";
    case XE_ARCH_AARCH64:        return "aarch64-linux-gnu-g++";        // glibc
    case XE_ARCH_ARMV7:          return "arm-linux-gnueabihf-g++";      // glibc
    case XE_ARCH_AARCH64_BIONIC: return "$NDK/clang++ --target=aarch64-linux-android21 ...";
    case XE_ARCH_ARMV7_BIONIC:   return "$NDK/clang++ --target=armv7a-linux-androideabi21 ...";
  }
}
```

> **bionic 不是只改命令**：`XE_ARCH` 当前只有 5 个枚举值（`ANY / x86_64 / x86 / aarch64 /
> armv7`，`src/pkg.h`），须新增 `XE_ARCH_AARCH64_BIONIC` / `XE_ARCH_ARMV7_BIONIC`，并让
> `pkgArchName` / `pkgCurrentArch` 感知它们。安装端 `pkgCurrentArch()` 现按 xen 自身编译目标
> 硬选，须补一段与 `cmdUpdate`（`src/main.cpp` 第 855 行）相同的 `/system/bin` 探测：Android /
> Termux 上返回 bionic 变体，否则 glibc 机上装到 bionic `.so` 或反过来都会加载失败。
> 这两类产物是**不同 arch**，不能靠文件名覆盖复用。

这套交叉编译器 **x-lang 的 `build.yml` 早就在用**（`g++-aarch64-linux-gnu` /
`g++-arm-linux-gnueabihf` / `g++-i686-linux-gnu`，外加 `g++ -m32` 需 multilib）——不是从零
引入，而是把现成工具链复用到扩展编译上。bionic 产物同样已有现成方案：`build.yml` 的
`linux-*-bionic` job 用 Android NDK r27c 的 `clang++ --target=*-linux-android*`，直接复用。
CI 安装逻辑照搬 `build.yml` 的 apt 重试段与 NDK 缓存段，并把 **job 固定到 `ubuntu-24.04`**
（见下）。

需要的客户端改动（进 `rxlang/x-lang`，阶段 4）：

1. `pkgCompileCxx(src, out, err, targetArch)` 增加目标架构参数，`cxxFor` 按 arch 选编译器；
2. 扩展 `XE_ARCH` 增加两个 bionic 枚举值，`pkgArchName` / `pkgCurrentArch` 同步（见上）；
3. `xen pack build . --targets x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic` 对每个
   target 各编一遍 `.so` 收进 `.c++/<arch>/`；默认仍是当前平台（向后兼容）；
4. 编译器 / NDK 缺失时给出明确报错（提示装哪个 apt 包或下载哪个 NDK），而非静默产出空产物。

CI 因此简化为**单 job**——无需多平台 matrix、无需下载各平台 xen、无需 qemu；但交叉工具链的
apt 包在 ubuntu-latest（滚动到 26.04）已从仓库消失，故 **runner 固定 `ubuntu-24.04`**：

```yaml
jobs:
  publish:
    runs-on: ubuntu-24.04       # 交叉 g++ 在 26.04 起不可用，勿用 ubuntu-latest
    steps:
      - uses: actions/checkout@v4
      - uses: rxlang/xen-setup@v1    # 装 xen + 全套交叉 g++ + 缓存 Android NDK r27c
      - run: xen pack build . --targets x86_64,i686,aarch64,armv7,aarch64-bionic,armv7-bionic
      - run: xen publish --ci
```

发布者也可自愿预放 `.c++/<arch>/<name>.so`，`xen pack` 会原样收进容器，从而跳过自动交叉编译。

---

## 10. 客户端子命令

| 命令 | 行为 |
|------|------|
| `xen search <kw>` | `GET /v1/search`，列出匹配包 |
| `xen info @scope/name [@ver]` | 查包详情 / 指定版本 |
| `xen add @scope/name [@ver]` | 先查本地源缓存（按 `source_hash` 比对，§10.1）→ 未命中则逐源下载 → 校验 sha256 → 写缓存 → 复用 `xen install` 装包 |
| `xen install [file.xe]` | 带 `.xe`：装单个包；**无参数**：解析项目 `x.json`/`x.mod.json` 的 `deps`/`dependencies`，逐个走 `xen add` 安装并更新 `x.lock.json`（§10.2） |
| `xen publish [--to ...] [--ci\|--local] [--force\|--republish] [--url ...]` | 打包 → 发 release → 提交元信息；读取项目根 `publish.README.md` 一并提交；`--force` 只改非二进制字段，`--republish` 删旧 release/tag 后整体覆盖（§7.3） |
| `xen unpublish @scope/name [@ver]` | 用 `XEN_REGISTRY_TOKEN` 删 registry 记录（§4.8）；只删元信息不删 release，需交互二次确认，非本人 scope → `403` |

`xen add` 完全复用现有装包逻辑，只多「从 registry 拿 URL、逐源下载、校验 sha256」三步。
创建 / 撤销 token、登录等用户管理走 Web UI，不在 CLI 里做（避免把 OAuth 塞进终端）。

registry 地址内置默认 `https://api.rtcnnavext.de5.net`，可用 `XEN_REGISTRY_URL` 覆盖
（便于自托管与测试；兼容旧变量 `XEN_REGISTRY`，后者优先级较低）。

### 10.1 本地源缓存

`xen add` 下载前先用服务端返回的 `source_hash`（§4.3）比对本地缓存：

- 缓存目录 `$X_HOME/cache/<scope>/<name>/`，文件名 `<ver>-<source_hash前16>.xe`，sidecar `.meta`
  存完整 `source_hash`/`sha256`/`size`；
- sidecar 的 `source_hash` 与服务端一致 → 直接复用缓存 `.xe`（再校验一次 sha256），跳过网络；
- 不一致或不存在 → 走镜像/原站下载，校验后写缓存。

这样换镜像地址（source_hash 变）会重下，而仅重复安装同版本不会反复走网络。历史包无
`source_hash` 时用 `sha256` 兜底作 key。$X_HOME 默认 `~/.x`，Termux 可指向可写路径。

### 10.2 `xen install` 依赖解析

无参数时读取项目清单的 `deps`/`dependencies`（键支持 `scope/name`、`@scope/name`、
`@scope/name@ver`；值以数字开头视为精确版本，否则取 latest），逐个调用 `xen add --local`
安装到项目 `.x/module/`，最终由 `pkgUpdateLockEntry` 更新 `x.lock.json`（`lockfileVersion:1`，
`packages` 条目含 `version` + `integrity`）。

### 10.3 `.xgit` 本地版本历史

项目根 `.xgit/` 是与 `.git` 对应的**本地版本账本**（不上传）：

- `history.jsonl`：追加式记录，每条含 `op`（add/install/publish）、`package`、`version`、
  `source_hash`、`at`（时间戳）、`git_head`（安装时所在 git HEAD，与 git 版本对应）；
- `index.json`：当前已安装包版本快照，键为 `@scope/name`。

`xen add` / `xen install` / `xen publish` 成功后各追加一条，便于离线追溯"这个依赖是哪个版本、
在哪次 git 提交下装进来的"。

---

## 11. 开源仓库拆分

| 仓库 | 内容 |
|------|------|
| `rxlang/xen-registry` | Workers API + D1 schema + `wrangler.toml` + 本文档 |
| `rxlang/xen-registry-web` | Pages 前端：包浏览市场 + 用户中心（OAuth 登录、token / scope / 包管理页，§4.6–4.8） |
| `rxlang/xen-setup` | GitHub Action：下载/缓存 xen + 安装全套交叉 g++ + 缓存 Android NDK r27c，供 `xen pack --targets` 编全平台（含 bionic）`.so`；内部固定 `ubuntu-24.04`（§9.3） |
| `rxlang/x-lang` | 客户端 `search/info/add/publish/unpublish` 子命令 + 本文档 |

> 发布模板只依赖 `rxlang/xen-setup@v1`（装 xen + 多平台 pack）。原先设想的
> `xen-registry-action` 已并入 xen-setup，不再单列——避免两个 Action 职责重叠。

---

## 12. 落地阶段

1. **协议（本文档）** ✅ —— API 契约、D1 schema、元信息格式、鉴权、发布流程、CI 模板
2. **服务端** ✅ —— Workers API + D1 + token + OAuth 会话 + 用户管理端点，已部署到 `api.rtcnnavext.de5.net`
3. **Web UI** ✅ —— Pages 包浏览市场 + 用户中心（OAuth 登录、token/scope/包管理），已接入 API
4. **客户端** ✅ —— `xen search/info/add/publish/unpublish`（`source_hash` 缓存、逐源下载、`XEN_REGISTRY_URL` 覆盖，`.xe` 安装链路已实测；详见 [CLI.md](api/CLI.md)）
5. **发布 Action + CI 模板** —— 官方包发布即同步
6. **安全增强（后置）** —— ed25519 签名（v2）

---

## 13. 待办与开放问题

- [x] 域名 DNS 与 Cloudflare 账号接入（`registry.rtcnnavext.de5.net` Web UI / `api.*` API）—— 见 §2，服务端已线上部署
- [ ] OAuth App 注册：GitHub OAuth App、Gitee 应用，配置 client id/secret 到 Workers secrets；
      确定组织成员校验用哪个平台 API（GitHub `/user/orgs`、Gitee 对应端点）
- [ ] JWT 签名 secret 生成与配置（轮换规则见 §4.6：7 天有效、每天最多轮换一次、无服务端吊销）
- [x] **scope 来源已定**（§3.1）：`x.mod.json` 新增 `scope` 字段，发布请求体取自清单，服务端
      强校验 `XR_TOKEN.scope == body.scope`（阶段 4 客户端实现时写入清单 schema）。
- [x] **deps 桥接已定**（§3.4）：发布时客户端补 `@scope/name`（优先已含 @ → lock scope → 当前包
      scope 兜底 → 仍缺则报错），版本原样传递；`x.lock.json` 增加 `scope` 字段。
- [x] **墓碑已定**（§4.8）：删包写 tombstone，24h 冷却期内同名版本 `409 tombstone_active`，
      过期惰性清理，允许重发。
- [ ] `x.mod.json` 增加 `publish.targets` 字段的 schema 定义（阶段 4 客户端实现时敲定）
- [ ] 搜索从 `LIKE` 升级 FTS5 的触发阈值
- [ ] ed25519 密钥分发与轮换机制（v2）
- [ ] 包下载统计是否采集（隐私边界：第一版不采集）
