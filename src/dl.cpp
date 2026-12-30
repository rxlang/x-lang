// dl.cpp — x-lang 下载器链与自定义下载逻辑（.x/d/d.x / .x/d/d.json）
//
// 优先级：自定义 d.x（需哈希变更后经用户确认）→ downloaders 配置的 wget / curl / builtin。
// 内置硬编码镜像、Gitee 源、下载器优先级统一由 .x/d/d.json 提供（缺省落地默认配置）。
// 内置下载器不依赖外部命令：POSIX socket + HTTP/1.1，HTTPS 通过 dlopen libssl 实现。

#include "dl.h"
#include "cli_style.h"
#include "pkg.h"

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <dlfcn.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

// ---------------------------------------------------------------- 出厂默认配置
// 这里集中保存出厂值；一旦 .x/d/d.json 存在，运行期一律以配置文件为准。
static const char* DL_DEFAULT_JSON = R"JSON({
  "github_official": "https://github.com/",
  "github_mirrors": [
    "https://ghfast.top/",
    "https://gh-proxy.com/",
    "https://ghproxy.net/"
  ],
  "gitee_repo": "gitrtcn/x-lang",
  "gitee_base": "https://gitee.com/gitrtcn/x-lang",
  "use_gitee": true,
  "downloaders": ["wget", "curl", "builtin"]
}
)JSON";

// 默认自定义下载脚本：只有注释。其 sha256 作为「未改动」基线，
// 哈希一变就说明用户写了自己的下载逻辑。
static const char* DL_STUB = R"X(
# .x/d/d.x — x-lang 自定义下载逻辑（默认模板，只有注释）
#
# 修改本文件后，xen add / xen update 会检测到哈希变化并询问是否启用；
# 同意后只要哈希不变就一直使用这里的逻辑，再改会重新询问。
#
# 调用约定：
#   xen run <本文件> <输出路径> <url1> [url2 ...]
#   环境变量：XEN_DL_OUT / XEN_DL_URLS / XEN_DL_SHA256 / XEN_DL_MIRRORS
#   成功：把下载内容写到 <输出路径>，以退出码 0 结束；
#   失败：返回非 0，xen 会自动回退到 wget / curl / 内置下载。
#
# 例（多线程下载 / 调用外部 shell 下载器都可以在这里写）：
#   import sys
#   import os
#   out = sys.argv[1]
#   urls = sys.argv[2:]
#   rc = os.system("aria2c -x 8 -o '" + out + "' '" + urls[0] + "'")
#   sys.exit(0 if rc == 0 else 1)
)X";

static std::string xHomeDir() {
    const char* e = getenv("X_HOME");
    if (e && *e) return std::string(e);
    const char* h = getenv("HOME");
    return std::string(h ? h : "/root") + "/.x";
}

static std::string pathJoin(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

static std::string readFileAll(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static bool writeFileAll(const std::string& p, const std::string& s) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(s.data(), (std::streamsize)s.size());
    return f.good();
}

static bool ensureDir(const std::string& p) {
    struct stat st;
    if (stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return true;
    std::string cmd = "mkdir -p '" + p + "' 2>/dev/null";
    return system(cmd.c_str()) == 0;
}

static std::string shellQuote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

static std::string selfExePath() {
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return "xen";
    buf[n] = '\0';
    return std::string(buf);
}

std::string dlCurlNetOpts() {
    auto envInt = [](const char* k, int def) -> int {
        const char* v = getenv(k);
        if (!v || !*v) return def;
        int n = atoi(v);
        return n > 0 ? n : def;
    };
    return "--connect-timeout " + std::to_string(envInt("XEN_NET_CONNECT", 10))
         + " --max-time " + std::to_string(envInt("XEN_NET_MAXTIME", 300))
         + " --retry " + std::to_string(envInt("XEN_NET_RETRY", 3))
         + " --retry-delay 2 --retry-connrefused"
         + " --speed-time 30 --speed-limit " + std::to_string(envInt("XEN_NET_SPEED", 1) * 1024);
}

// ---------------------------------------------------------------- 配置加载
static DlConfig parseDlConfig(const std::string& text) {
    DlConfig cfg;
    nlohmann::json j;
    try { j = nlohmann::json::parse(text); }
    catch (...) { return cfg; }

    auto strField = [&](const char* k, std::string& dst) {
        if (j.contains(k) && j[k].is_string()) dst = j[k].get<std::string>();
    };
    strField("github_official", cfg.githubOfficial);
    strField("gitee_repo", cfg.giteeRepo);
    strField("gitee_base", cfg.giteeBase);
    if (j.contains("use_gitee") && j["use_gitee"].is_boolean())
        cfg.useGitee = j["use_gitee"].get<bool>();
    if (j.contains("github_mirrors") && j["github_mirrors"].is_array()) {
        cfg.githubMirrors.clear();
        for (auto& m : j["github_mirrors"]) {
            if (!m.is_string()) continue;
            std::string s = m.get<std::string>();
            while (!s.empty() && s.back() == ' ') s.pop_back();
            if (s.empty()) continue;
            if (s.back() != '/') s += '/';
            cfg.githubMirrors.push_back(s);
        }
    }
    if (j.contains("downloaders") && j["downloaders"].is_array()) {
        cfg.downloaders.clear();
        for (auto& d : j["downloaders"])
            if (d.is_string()) cfg.downloaders.push_back(d.get<std::string>());
    }
    if (cfg.downloaders.empty()) cfg.downloaders = {"wget", "curl", "builtin"};
    return cfg;
}

static DlConfig defaultDlConfig() {
    return parseDlConfig(DL_DEFAULT_JSON);
}

DlConfig dlConfigLoad() {
    DlConfig cfg = defaultDlConfig();
    std::string proj = pathJoin(".x/d", "d.json");
    std::string glob = pathJoin(xHomeDir() + "/d", "d.json");
    std::string chosen;
    std::string text;
    if (access(proj.c_str(), R_OK) == 0) { chosen = proj; text = readFileAll(proj); }
    else if (access(glob.c_str(), R_OK) == 0) { chosen = glob; text = readFileAll(glob); }
    else {
        // 把内置硬编码镜像与优先级落地到 .x/d/d.json，之后用户可直接改这个文件
        if (ensureDir(".x/d")) {
            if (writeFileAll(proj, DL_DEFAULT_JSON)) chosen = proj;
        }
        if (ensureDir(xHomeDir() + "/d")) {
            if (access(pathJoin(xHomeDir() + "/d", "d.x").c_str(), F_OK) != 0)
                writeFileAll(pathJoin(xHomeDir() + "/d", "d.x"), DL_STUB);
        }
        if (ensureDir(".x/d") && access(pathJoin(".x/d", "d.x").c_str(), F_OK) != 0)
            writeFileAll(pathJoin(".x/d", "d.x"), DL_STUB);
    }
    if (!text.empty()) cfg = parseDlConfig(text);
    cfg.configPath = chosen;

    // 环境变量保留最高优先级（兼容既有脚本与 CI）
    if (const char* mir = getenv("XEN_MIRRORS"); mir && *mir) {
        cfg.githubMirrors.clear();
        std::istringstream ss(mir);
        std::string m;
        while (ss >> m) {
            if (m.back() != '/') m += '/';
            cfg.githubMirrors.push_back(m);
        }
    }
    if (const char* r = getenv("XEN_GITEE_REPO"); r && *r) cfg.giteeRepo = r;
    if (const char* b = getenv("XEN_GITEE_BASE"); b && *b) cfg.giteeBase = b;
    if (const char* ng = getenv("XEN_NO_GITEE"); ng && std::string(ng) == "1") cfg.useGitee = false;
    if (cfg.giteeBase.empty()) cfg.giteeBase = "https://gitee.com/" + cfg.giteeRepo;
    return cfg;
}

std::vector<std::string> dlMirrorUrls(const DlConfig& cfg, const std::vector<std::string>& urls) {
    std::vector<std::string> out;
    for (auto& url : urls) {
        if (url.find("github.com") != std::string::npos) {
            for (auto& m : cfg.githubMirrors) out.push_back(m + url);
        }
        out.push_back(url);   // 原站兜底
    }
    return out;
}

// ---------------------------------------------------------------- 自定义逻辑状态与审批
static std::string stubHash() {
    static const std::string h = lax::pkgSha256Hex(DL_STUB);
    return h;
}

static std::string stateFileForScript(const std::string& script) {
    size_t sl = script.rfind('/');
    return (sl == std::string::npos ? "." : script.substr(0, sl)) + "/d.state.json";
}

DlCustomState dlCustomState() {
    DlCustomState st;
    st.stubHash = stubHash();
    std::string script = pathJoin(".x/d", "d.x");
    if (access(script.c_str(), R_OK) != 0) script = pathJoin(xHomeDir() + "/d", "d.x");
    st.scriptPath = script;
    st.statePath = stateFileForScript(script);
    std::string body = readFileAll(script);
    if (!body.empty()) {
        // 严格按字节哈希，保证 stub 基线稳定
        st.fileExists = true;
        st.hash = lax::pkgSha256Hex(body);
        st.changedFromStub = (st.hash != st.stubHash);
    }
    if (!st.changedFromStub) return st;
    std::string sj = readFileAll(st.statePath);
    if (!sj.empty()) {
        try {
            auto j = nlohmann::json::parse(sj);
            std::string ah = j.value("approved_hash", "");
            std::string rh = j.value("rejected_hash", "");
            if (ah == st.hash) { st.decided = true; st.approved = true; }
            else if (rh == st.hash) { st.decided = true; st.approved = false; }
        } catch (...) {}
    }
    return st;
}

// 返回 true=使用自定义逻辑；并把决策（y 或 n）持久化，避免同哈希反复询问
static bool askCustomDecision(const DlCustomState& st) {
    auto persist = [&](bool yes) {
        nlohmann::json j;
        if (access(st.statePath.c_str(), R_OK) == 0) {
            try { j = nlohmann::json::parse(readFileAll(st.statePath)); } catch (...) {}
        }
        j["stub_hash"] = st.stubHash;
        j[yes ? "approved_hash" : "rejected_hash"] = st.hash;
        if (yes && j.contains("rejected_hash") && j["rejected_hash"] == st.hash) j.erase("rejected_hash");
        if (!yes && j.contains("approved_hash") && j["approved_hash"] == st.hash) j.erase("approved_hash");
        size_t sl = st.scriptPath.rfind('/');
        ensureDir(sl == std::string::npos ? "." : st.scriptPath.substr(0, sl));
        writeFileAll(st.statePath, j.dump(2) + "\n");
    };
    if (const char* ay = getenv("XEN_DL_ASSUME_YES"); ay && std::string(ay) == "1") {
        persist(true);
        return true;
    }
    if (!isatty(STDIN_FILENO)) {
        cli_style::note("检测到自定义下载逻辑 %s（哈希 %s），非交互环境跳过；交互下运行一次 xen add/update 并输入 y 即可启用\n",
                        st.scriptPath.c_str(), st.hash.substr(0, 12).c_str());
        return false;
    }
    printf("检测到自定义下载逻辑 %s（哈希 %s），是否使用？(y/n) ",
           st.scriptPath.c_str(), st.hash.substr(0, 12).c_str());
    fflush(stdout);
    std::string line;
    if (!std::getline(std::cin, line)) return false;
    for (char& c : line) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    bool yes = (line == "y" || line == "yes");
    persist(yes);
    return yes;
}

// ---------------------------------------------------------------- 具体下载器
static bool dlToolWget(const std::string& url, const std::string& out) {
    auto envInt = [](const char* k, int def) -> int {
        const char* v = getenv(k);
        if (!v || !*v) return def;
        int n = atoi(v);
        return n > 0 ? n : def;
    };
    std::string cmd = "wget -q -O " + shellQuote(out)
                    + " --timeout=" + std::to_string(envInt("XEN_NET_CONNECT", 10))
                    + " --tries=" + std::to_string(envInt("XEN_NET_RETRY", 3))
                    + " " + shellQuote(url) + " 2>/dev/null";
    return system(cmd.c_str()) == 0 && access(out.c_str(), R_OK) == 0;
}

static bool dlToolCurl(const std::string& url, const std::string& out) {
    std::string cmd = "curl -fsSL " + dlCurlNetOpts()
                    + " -o " + shellQuote(out) + " " + shellQuote(url) + " 2>/dev/null";
    return system(cmd.c_str()) == 0 && access(out.c_str(), R_OK) == 0;
}

// ---- 内置下载器：纯 C++ HTTP/1.1 + 运行时 dlopen OpenSSL 的 HTTPS ----
struct UrlParts {
    bool https = false;
    std::string host, port, path;
};

static bool parseUrl(const std::string& url, UrlParts& p) {
    size_t pos = url.find("://");
    if (pos == std::string::npos) return false;
    std::string scheme = url.substr(0, pos);
    if (scheme != "http" && scheme != "https") return false;
    p.https = (scheme == "https");
    p.port = p.https ? "443" : "80";
    size_t start = pos + 3;
    size_t slash = url.find('/', start);
    std::string auth = (slash == std::string::npos) ? url.substr(start) : url.substr(start, slash - start);
    p.path = (slash == std::string::npos) ? "/" : url.substr(slash);
    // 去掉 userinfo（下载源一般不带）
    size_t at = auth.rfind('@');
    if (at != std::string::npos) auth = auth.substr(at + 1);
    if (!auth.empty() && auth[0] == '[') {
        size_t rb = auth.find(']');
        if (rb == std::string::npos) return false;
        p.host = auth.substr(1, rb - 1);
        if (rb + 1 < auth.size() && auth[rb + 1] == ':') p.port = auth.substr(rb + 2);
    } else {
        size_t colon = auth.find(':');
        if (colon == std::string::npos) p.host = auth;
        else { p.host = auth.substr(0, colon); p.port = auth.substr(colon + 1); }
    }
    return !p.host.empty() && !p.port.empty();
}

static std::string urlJoinRelative(const std::string& base, const std::string& loc) {
    if (loc.find("://") != std::string::npos) return loc;
    UrlParts p;
    if (!parseUrl(base, p)) return loc;
    std::string scheme = p.https ? "https" : "http";
    if (!loc.empty() && loc[0] == '/')
        return scheme + "://" + p.host + ":" + p.port + loc;
    size_t q = p.path.find('?');
    std::string dir = (q == std::string::npos) ? p.path : p.path.substr(0, q);
    size_t sl = dir.rfind('/');
    dir = (sl == std::string::npos) ? "/" : dir.substr(0, sl + 1);
    return scheme + "://" + p.host + ":" + p.port + dir + loc;
}

struct TlsApi {
    void* handle = nullptr;
    const void* (*TLS_client_method)() = nullptr;
    void* (*SSL_CTX_new)(const void*) = nullptr;
    void (*SSL_CTX_free)(void*) = nullptr;
    long (*SSL_CTX_set_default_verify_paths)(void*) = nullptr;
    void (*SSL_CTX_set_verify)(void*, int, void*) = nullptr;
    void* (*SSL_new)(void*) = nullptr;
    void (*SSL_free)(void*) = nullptr;
    int (*SSL_set_fd)(void*, int) = nullptr;
    int (*SSL_connect)(void*) = nullptr;
    int (*SSL_write)(void*, const void*, int) = nullptr;
    int (*SSL_read)(void*, void*, int) = nullptr;
    long (*SSL_ctrl)(void*, int, long, void*) = nullptr;
    unsigned long (*SSL_get_error)(const void*, int) = nullptr;

    bool load() {
        if (handle) return true;
        const char* libs[] = {"libssl.so.3", "libssl.so.1.1", "libssl.so", nullptr};
        for (int i = 0; libs[i]; i++) {
            handle = dlopen(libs[i], RTLD_LAZY | RTLD_LOCAL);
            if (handle) break;
        }
        if (!handle) return false;
        auto sym = [&](const char* n) { return dlsym(handle, n); };
        TLS_client_method = (decltype(TLS_client_method))sym("TLS_client_method");
        SSL_CTX_new = (decltype(SSL_CTX_new))sym("SSL_CTX_new");
        SSL_CTX_free = (decltype(SSL_CTX_free))sym("SSL_CTX_free");
        SSL_CTX_set_default_verify_paths = (decltype(SSL_CTX_set_default_verify_paths))sym("SSL_CTX_set_default_verify_paths");
        SSL_CTX_set_verify = (decltype(SSL_CTX_set_verify))sym("SSL_CTX_set_verify");
        SSL_new = (decltype(SSL_new))sym("SSL_new");
        SSL_free = (decltype(SSL_free))sym("SSL_free");
        SSL_set_fd = (decltype(SSL_set_fd))sym("SSL_set_fd");
        SSL_connect = (decltype(SSL_connect))sym("SSL_connect");
        SSL_write = (decltype(SSL_write))sym("SSL_write");
        SSL_read = (decltype(SSL_read))sym("SSL_read");
        SSL_ctrl = (decltype(SSL_ctrl))sym("SSL_ctrl");
        SSL_get_error = (decltype(SSL_get_error))sym("SSL_get_error");
        return TLS_client_method && SSL_CTX_new && SSL_CTX_free && SSL_new && SSL_free
            && SSL_set_fd && SSL_connect && SSL_write && SSL_read && SSL_ctrl;
    }
};

static TlsApi& tlsApi() { static TlsApi a; return a; }

static bool sendAll(int fd, TlsApi* tls, void* ssl, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        int n = tls ? tls->SSL_write(ssl, data.data() + off, (int)(data.size() - off))
                    : (int)send(fd, data.data() + off, data.size() - off, 0);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

static bool recvSome(int fd, TlsApi* tls, void* ssl, char* buf, size_t cap, size_t& got) {
    if (tls) {
        int n = tls->SSL_read(ssl, buf, (int)cap);
        if (n <= 0) {
            unsigned long e = tls->SSL_get_error ? tls->SSL_get_error(ssl, n) : 0;
            if (e == 2 || e == 3) return true; // WANT_READ / WANT_WRITE
            return false;
        }
        got = (size_t)n;
        return true;
    }
    ssize_t n = recv(fd, buf, cap, 0);
    if (n < 0) return false;
    got = (size_t)n;
    return true;
}

static std::string lowerCopy(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

static std::string trimCopy(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
}

static bool builtinFetchOnce(const std::string& url, std::string& body, std::string& redirect, int depth);

static bool builtinFetchRecursive(const std::string& url, std::string& body, int depth) {
    std::string redirect;
    if (!builtinFetchOnce(url, body, redirect, depth)) return false;
    if (!redirect.empty()) return builtinFetchRecursive(redirect, body, depth + 1);
    return true;
}

static bool dlToolBuiltin(const std::string& url, const std::string& out) {
    std::string body;
    if (!builtinFetchRecursive(url, body, 0)) return false;
    return writeFileAll(out, body);
}

static bool builtinFetchOnce(const std::string& url, std::string& body, std::string& redirect, int depth) {
    if (depth > 5) return false;
    UrlParts p;
    if (!parseUrl(url, p)) return false;
    TlsApi* tls = nullptr;
    void* ssl = nullptr;
    void* ctx = nullptr;

    struct addrinfo hints, *res = nullptr;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    const char* cv = getenv("XEN_NET_CONNECT");
    int timeout = (cv && atoi(cv) > 0) ? atoi(cv) : 10;
    if (getaddrinfo(p.host.c_str(), p.port.c_str(), &hints, &res) != 0 || !res) return false;

    int fd = -1;
    for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv; tv.tv_sec = timeout; tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) return false;

    if (p.https) {
        tls = &tlsApi();
        if (!tls->load() || !tls->SSL_CTX_set_default_verify_paths) goto fail;
        ctx = tls->SSL_CTX_new(tls->TLS_client_method());
        if (!ctx) goto fail;
        tls->SSL_CTX_set_default_verify_paths(ctx);
        if (tls->SSL_CTX_set_verify) tls->SSL_CTX_set_verify(ctx, 1, nullptr); // SSL_VERIFY_PEER
        ssl = tls->SSL_new(ctx);
        if (!ssl || !tls->SSL_set_fd(ssl, fd)) goto fail;
        // SNI (55) + hostname 校验 (131)
        tls->SSL_ctrl(ssl, 55, 0, (void*)p.host.c_str());
        tls->SSL_ctrl(ssl, 131, 0, (void*)p.host.c_str());
        if (tls->SSL_connect(ssl) != 1) goto fail;
    }

    {
        std::string hostHeader = p.host.find(':') == std::string::npos && p.host.find(']') == std::string::npos
                               ? p.host + ":" + p.port : p.host;
        std::string req = "GET " + p.path + " HTTP/1.1\r\n"
                        + "Host: " + hostHeader + "\r\n"
                        + "User-Agent: xen-builtin/1.0\r\n"
                        + "Accept: */*\r\n"
                        + "Connection: close\r\n\r\n";
        if (!sendAll(fd, tls, ssl, req)) goto fail;
    }

    {
        std::string raw;
        char buf[16384];
        size_t hdrEnd = std::string::npos;
        // 先读到头部结束；头部最多 64KB
        for (int i = 0; i < 16; i++) {
            size_t got = 0;
            if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) break;
            raw.append(buf, got);
            hdrEnd = raw.find("\r\n\r\n");
            if (hdrEnd != std::string::npos) break;
        }
        if (hdrEnd == std::string::npos) goto fail;

        std::istringstream hs(raw.substr(0, hdrEnd));
        std::string line;
        std::getline(hs, line); // HTTP/1.1 200 OK
        int status = 0;
        {
            size_t sp = line.find(' ');
            if (sp != std::string::npos) status = atoi(line.c_str() + sp + 1);
        }
        std::map<std::string, std::string> hdrs;
        while (std::getline(hs, line)) {
            size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string k = lowerCopy(trimCopy(line.substr(0, colon)));
            hdrs[k] = trimCopy(line.substr(colon + 1));
        }
        if (status >= 300 && status < 400 && hdrs.count("location")) {
            redirect = urlJoinRelative(url, hdrs["location"]);
            goto done;
        }
        if (status < 200 || status >= 300) goto fail;

        std::string rest = raw.substr(hdrEnd + 4);
        bool chunked = hdrs.count("transfer-encoding") &&
                       lowerCopy(hdrs["transfer-encoding"]).find("chunked") != std::string::npos;
        long contentLen = hdrs.count("content-length") ? atol(hdrs["content-length"].c_str()) : -1;

        if (chunked) {
            std::string pending = rest;
            while (true) {
                size_t crlf = pending.find("\r\n");
                if (crlf == std::string::npos) {
                    size_t got = 0;
                    if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) goto fail;
                    pending.append(buf, got);
                    continue;
                }
                std::string szs = trimCopy(pending.substr(0, crlf));
                size_t semi = szs.find(';');
                if (semi != std::string::npos) szs = szs.substr(0, semi);
                char* endp = nullptr;
                unsigned long sz = strtoul(szs.c_str(), &endp, 16);
                if (endp == szs.c_str()) goto fail;
                pending.erase(0, crlf + 2);
                if (sz == 0) goto done;
                while (pending.size() < sz + 2) {
                    size_t got = 0;
                    if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) goto fail;
                    pending.append(buf, got);
                }
                body.append(pending.data(), sz);
                pending.erase(0, sz + 2);
            }
        } else {
            body = std::move(rest);
            if (contentLen >= 0) {
                while ((long)body.size() < contentLen) {
                    size_t got = 0;
                    if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) break;
                    body.append(buf, got);
                }
                if ((long)body.size() > contentLen) body.resize((size_t)contentLen);
            } else {
                while (true) {
                    size_t got = 0;
                    if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) break;
                    body.append(buf, got);
                }
            }
            if (contentLen >= 0 && (long)body.size() < contentLen) goto fail;
        }
    }
done:
    if (ssl && tls) tls->SSL_free(ssl);
    if (ctx && tls) tls->SSL_CTX_free(ctx);
    if (fd >= 0) close(fd);
    return true;
fail:
    if (ssl && tls) tls->SSL_free(ssl);
    if (ctx && tls) tls->SSL_CTX_free(ctx);
    if (fd >= 0) close(fd);
    return false;
}

// ---------------------------------------------------------------- 统一入口
static bool runTool(const std::string& tool, const std::string& url, const std::string& out) {
    if (tool == "wget") return dlToolWget(url, out);
    if (tool == "curl") return dlToolCurl(url, out);
    if (tool == "builtin") return dlToolBuiltin(url, out);
    return false;
}

bool dlHttpGet(const std::string& url, const std::string& out) {
    DlConfig cfg = dlConfigLoad();
    unlink(out.c_str());
    for (auto& tool : cfg.downloaders) {
        if (runTool(tool, url, out) && access(out.c_str(), R_OK) == 0) return true;
        unlink(out.c_str());
    }
    return false;
}

static bool runCustomDl(const DlCustomState& st, const std::vector<std::string>& candidates,
                        const std::string& out, const std::string& expectedSha,
                        const DlConfig& cfg) {
    std::string cmd = shellQuote(selfExePath()) + " run " + shellQuote(st.scriptPath)
                    + " " + shellQuote(out);
    std::string urlsJoined, mirrorsJoined;
    for (auto& u : candidates) {
        cmd += " " + shellQuote(u);
        if (!urlsJoined.empty()) urlsJoined += " ";
        urlsJoined += u;
    }
    for (auto& m : cfg.githubMirrors) {
        if (!mirrorsJoined.empty()) mirrorsJoined += " ";
        mirrorsJoined += m;
    }
    std::string env = "XEN_DL_OUT=" + shellQuote(out)
                    + " XEN_DL_URLS=" + shellQuote(urlsJoined)
                    + " XEN_DL_SHA256=" + shellQuote(expectedSha)
                    + " XEN_DL_MIRRORS=" + shellQuote(mirrorsJoined);
    std::string full = env + " " + cmd;
    unlink(out.c_str());
    bool ok = system(full.c_str()) == 0 && access(out.c_str(), R_OK) == 0;
    if (!ok) unlink(out.c_str());
    return ok;
}

bool dlDownloadCandidates(const std::vector<std::string>& candidates,
                          const std::string& out,
                          const std::string& expectedSha) {
    if (candidates.empty()) return false;
    DlConfig cfg = dlConfigLoad();

    DlCustomState st = dlCustomState();
    if (st.changedFromStub) {
        bool approved = st.approved;
        if (!st.decided) approved = askCustomDecision(st);
        if (approved) {
            cli_style::note("使用自定义下载逻辑 %s\n", st.scriptPath.c_str());
            if (runCustomDl(st, candidates, out, expectedSha, cfg)) return true;
            cli_style::warn("自定义下载逻辑失败，回退到内置下载器链\n");
        }
    }

    // 外层按 downloaders 优先级，内层遍历候选 URL：优先整套尝试 wget，再 curl，再 builtin
    for (auto& tool : cfg.downloaders) {
        for (auto& url : candidates) {
            cli_style::note("下载 %s（%s）\n", url.c_str(), tool.c_str());
            if (runTool(tool, url, out) && access(out.c_str(), R_OK) == 0) return true;
            unlink(out.c_str());
        }
    }
    return false;
}
