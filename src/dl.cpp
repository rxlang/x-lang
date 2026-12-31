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
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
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

// ---------------------------------------------------------------- 中断（Ctrl+C）与下载进度
//
// 下载期间安装 SIGINT 处理器（不设 SA_RESTART），把首次 Ctrl+C 变成「取消标志」：
//   - 阻塞的 recv/connect 会被 EINTR 打断，立即回到清理路径
//   - 子进程（wget/curl/自定义 d.x）与父进程同进程组，一起收到 SIGINT 并退出；
//     父进程不再像 system() 那样忽略 SIGINT 继续跑下一个镜像
//   - 取消时删除未完成的临时文件，恢复终端进度行，最终退出码 130
// 连续按第二次 Ctrl+C 则恢复默认行为，立即结束进程（防止卡在不可中断步骤里）。
static volatile sig_atomic_t g_dlSigint = 0;
static volatile sig_atomic_t g_dlSigintCount = 0;

static void dlSignalHandler(int) {
    if (g_dlSigintCount == 0) g_dlSigint = 1;
    g_dlSigintCount++;
    if (g_dlSigintCount >= 2) {
        signal(SIGINT, SIG_DFL);
        raise(SIGINT);
    }
}

static bool dlInterrupted() { return g_dlSigint != 0; }

static bool g_dlCancelNotified = false;
static int g_dlGuardDepth = 0;
static void dlNotifyCancelled();

struct DlInterruptGuard {
    bool top = false;
    struct sigaction oldInt;
    DlInterruptGuard() {
        if (g_dlGuardDepth++ == 0) {
            g_dlSigint = 0;
            g_dlSigintCount = 0;
            g_dlCancelNotified = false;
            struct sigaction sa;
            memset(&sa, 0, sizeof sa);
            sa.sa_handler = dlSignalHandler;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = 0;   // 不设 SA_RESTART：让阻塞调用被 EINTR 打断
            if (sigaction(SIGINT, &sa, &oldInt) == 0) { top = true; installed = true; }
        }
    }
    ~DlInterruptGuard() {
        if (--g_dlGuardDepth == 0 && installed) {
            sigaction(SIGINT, &oldInt, nullptr);
        }
    }
    bool installed = false;
};

bool dlWasInterrupted() { return g_dlSigint != 0; }

// 进度输出到 stderr，只在 TTY 下启用（非 TTY 保持与旧版逐字节一致）；
// XEN_PROGRESS=1/0 可强制开/关，XEN_NO_PROGRESS=1 关闭。
static bool progressEnabled() {
    const char* e = getenv("XEN_PROGRESS");
    if (e && *e) return std::string(e) != "0" && std::string(e) != "false";
    if (const char* np = getenv("XEN_NO_PROGRESS"); np && *np && std::string(np) != "0") return false;
    const char* t = getenv("TERM");
    if (t && std::strcmp(t, "dumb") == 0) return false;
    return isatty(STDERR_FILENO) != 0;
}

static std::string fmtBytes(long long b) {
    if (b < 0) b = 0;
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)b;
    int u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; u++; }
    char buf[64];
    if (u == 0) snprintf(buf, sizeof buf, "%lld B", b);
    else snprintf(buf, sizeof buf, "%.1f %s", v, units[u]);
    return buf;
}

static std::string fmtDuration(double sec) {
    if (sec < 0 || sec > 86400.0 * 9) return "--";
    char buf[64];
    if (sec < 60.0) snprintf(buf, sizeof buf, "%.0fs", sec);
    else if (sec < 3600.0) snprintf(buf, sizeof buf, "%dm%02ds", (int)(sec / 60), (int)sec % 60);
    else snprintf(buf, sizeof buf, "%dh%02dm", (int)(sec / 3600), (int)((long long)sec % 3600) / 60);
    return buf;
}

// 下载进度渲染：已知总大小画百分比进度条 + 速度 + 剩余时间；
// 未知总大小（chunked / 无法探测）显示转圈 + 已下载字节 + 速度。
struct DlProgress {
    bool enabled = false;
    std::string name;
    long long total = -1;
    long long done = 0;
    std::chrono::steady_clock::time_point t0, last;
    int ticks = 0;
    bool cleared = false;

    void init(const std::string& displayName, long long totalBytes = -1) {
        enabled = progressEnabled();
        name = displayName;
        total = totalBytes;
        done = 0;
        t0 = last = std::chrono::steady_clock::now();
        ticks = 0;
        if (enabled) draw(true);
    }
    void setTotal(long long t) {
        if (t > 0 && total < 0) { total = t; if (enabled) draw(true); }
    }
    void setDone(long long d, bool force = false) {
        if (!enabled) return;
        if (d > done) done = d;
        draw(force);
    }
    void setFinalSize(long long d) { if (d > done) done = d; }

    void draw(bool force = false) {
        if (!enabled) return;
        auto now = std::chrono::steady_clock::now();
        double since = std::chrono::duration<double>(now - last).count();
        if (!force && since < 0.1) return;
        last = now;
        double elapsed = std::chrono::duration<double>(now - t0).count();
        if (elapsed < 0.001) elapsed = 0.001;
        long long speed = (long long)(done / elapsed);

        const bool color = cli_style::enabled(stderr);
        const char* dim = cli_style::c(stderr, cli_style::DIM);
        const char* cyan = cli_style::c(stderr, cli_style::CYAN);
        const char* reset = cli_style::c(stderr, cli_style::RESET);

        std::string line = "\r\033[K";
        line += dim;
        line += "下载 ";
        line += reset;
        line += name;
        line += "  ";
        if (total > 0) {
            double ratio = (double)done / (double)total;
            if (ratio < 0) ratio = 0;
            if (ratio > 1) ratio = 1;
            const int width = 24;
            int fill = (int)(ratio * width);
            const char* full = color ? "\xe2\x96\x88" : "#";   // █
            const char* empty = color ? "\xe2\x96\x91" : "-";  // ░
            line += "[";
            line += cyan;
            for (int i = 0; i < fill; i++) line += full;
            line += reset;
            if (fill < width) {
                line += dim;
                for (int i = fill; i < width; i++) line += empty;
                line += reset;
            }
            line += "] ";
            char pct[32];
            snprintf(pct, sizeof pct, "%3d%%", (int)(ratio * 100));
            line += pct;
            line += "  ";
            line += fmtBytes(done);
            line += "/";
            line += fmtBytes(total);
            line += "  ";
            line += fmtBytes(speed);
            line += "/s";
            if (speed > 0 && done < total) {
                line += "  剩余 ";
                line += fmtDuration((double)(total - done) / (double)speed);
            }
        } else {
            static const char* spinColor[] = {"\xe2\xa0\x8b", "\xe2\xa0\x99", "\xe2\xa0\xb9", "\xe2\xa0\xb8",
                                              "\xe2\xa0\xbc", "\xe2\xa0\xb4", "\xe2\xa0\xa6", "\xe2\xa0\xa7",
                                              "\xe2\xa0\x87", "\xe2\xa0\x8f"};  // ⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏
            static const char* spinAscii[] = {"|", "/", "-", "\\", "|", "/", "-", "\\", "|", "/"};
            int idx = ticks++ % 10;
            line += cyan;
            line += color ? spinColor[idx] : spinAscii[idx];
            line += reset;
            line += " ";
            line += fmtBytes(done);
            line += "  ";
            line += fmtBytes(speed);
            line += "/s";
        }
        fputs(line.c_str(), stderr);
        fflush(stderr);
    }

    // 清掉进度行（调用后终端停在新行开头，后续消息不会和进度粘在一起）
    void clearLine() {
        if (!enabled || cleared) return;
        cleared = true;
        fputs("\r\033[K", stderr);
        fflush(stderr);
    }

    void finishOk() {
        if (!enabled) return;
        clearLine();
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (elapsed < 0.001) elapsed = 0.001;
        long long avg = (long long)(done / elapsed);
        cli_style::note("已下载 %s（%s，%s/s，用时 %.1fs）\n",
                        name.c_str(), fmtBytes(done).c_str(), fmtBytes(avg).c_str(), elapsed);
    }

    void finishFailed() {
        if (!enabled) return;
        clearLine();
    }

    void finishInterrupted() {
        clearLine();
        dlNotifyCancelled();
    }
};

// 一次下载里只提示一次取消（进度条已知时已清行，非进度模式下也提示）
static void dlNotifyCancelled() {
    if (g_dlCancelNotified) return;
    g_dlCancelNotified = true;
    cli_style::warn("下载已取消（Ctrl+C）\n");
}

// 运行 shell 子命令并等待：轮询输出文件大小刷新进度；
// 收到 Ctrl+C 时与子进程一起中止（子进程同进程组会自行收到 SIGINT，这里再兜底 kill）。
static int runShellCmd(const std::string& cmd, bool quiet, const std::string& watchFile, DlProgress* prog) {
    std::string full = cmd;
    if (quiet) full += " >/dev/null 2>&1";
    fflush(stdout);
    fflush(stderr);
    if (dlInterrupted()) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        // 子进程放进独立进程组：父进程统一用 kill(-pid, ...) 通知整棵子进程树，
        // 避免只杀掉 sh 而 curl/wget 变成孤儿继续在后台下载。
        setpgid(0, 0);
        execl("/bin/sh", "sh", "-c", full.c_str(), (char*)nullptr);
        _exit(127);
    }
    setpgid(pid, pid);   // 与子进程竞争时兜底（已设置则忽略 EACCES/ESRCH）
    int status = 0;
    long long lastSize = -1;
    for (;;) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (dlInterrupted()) {
            kill(-pid, SIGINT);
            bool gone = false;
            for (int i = 0; i < 10; i++) {
                pid_t rr = waitpid(pid, &status, WNOHANG);
                if (rr == pid) { gone = true; break; }
                usleep(50 * 1000);
            }
            if (!gone) {
                kill(-pid, SIGKILL);
                waitpid(pid, &status, 0);
            } else {
                kill(-pid, SIGKILL);   // 清掉组内可能残留的其它子进程
            }
            return -1;
        }
        if (prog && prog->enabled && !watchFile.empty()) {
            struct stat st;
            if (stat(watchFile.c_str(), &st) == 0) {
                long long sz = (long long)st.st_size;
                if (sz != lastSize) { lastSize = sz; prog->setDone(sz); }
                else prog->setDone(sz);   // 触发按时间节流的重绘（速度/转圈）
            }
        }
        usleep(60 * 1000);
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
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
static bool dlToolWget(const std::string& url, const std::string& out, DlProgress* prog) {
    auto envInt = [](const char* k, int def) -> int {
        const char* v = getenv(k);
        if (!v || !*v) return def;
        int n = atoi(v);
        return n > 0 ? n : def;
    };
    std::string cmd = "wget -q -O " + shellQuote(out)
                    + " --timeout=" + std::to_string(envInt("XEN_NET_CONNECT", 10))
                    + " --tries=" + std::to_string(envInt("XEN_NET_RETRY", 3))
                    + " " + shellQuote(url);
    return runShellCmd(cmd, true, out, prog) == 0 && access(out.c_str(), R_OK) == 0;
}

static bool dlToolCurl(const std::string& url, const std::string& out, DlProgress* prog) {
    std::string cmd = "curl -fsSL " + dlCurlNetOpts()
                    + " -o " + shellQuote(out) + " " + shellQuote(url);
    return runShellCmd(cmd, true, out, prog) == 0 && access(out.c_str(), R_OK) == 0;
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

static std::string lowerCopy(std::string s);
static std::string trimCopy(std::string s);

static bool recvSome(int fd, TlsApi* tls, void* ssl, char* buf, size_t cap, size_t& got) {
    if (dlInterrupted()) return false;
    if (tls) {
        int n = tls->SSL_read(ssl, buf, (int)cap);
        if (n <= 0) {
            if (dlInterrupted()) return false;
            unsigned long e = tls->SSL_get_error ? tls->SSL_get_error(ssl, n) : 0;
            if (e == 2 || e == 3) return true; // WANT_READ / WANT_WRITE
            if (n == 0) return true;           // 对端正常关闭（got=0）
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

// 轻量 HEAD 探测：只用来给进度条拿 Content-Length（让 wget/curl 也能显示百分比），
// 失败或超时返回 -1，不影响真正的下载；超时比正式下载短，且可被 Ctrl+C 打断。
static long long probeContentLength(const std::string& url, int depth) {
    if (depth > 5 || dlInterrupted()) return -1;
    UrlParts p;
    if (!parseUrl(url, p)) return -1;
    TlsApi* tls = nullptr;
    void* ssl = nullptr;
    void* ctx = nullptr;
    int fd = -1;

    struct addrinfo hints, *res = nullptr;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(p.host.c_str(), p.port.c_str(), &hints, &res) != 0 || !res) return -1;
    for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
        if (dlInterrupted()) break;
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv;
        tv.tv_sec = 4;
        tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0 || dlInterrupted()) {
        if (fd >= 0) close(fd);
        return -1;
    }

    long long result = -1;
    if (p.https) {
        tls = &tlsApi();
        if (!tls->load()) goto cleanup;
        ctx = tls->SSL_CTX_new(tls->TLS_client_method());
        if (!ctx) goto cleanup;
        if (tls->SSL_CTX_set_default_verify_paths) tls->SSL_CTX_set_default_verify_paths(ctx);
        if (tls->SSL_CTX_set_verify) tls->SSL_CTX_set_verify(ctx, 1, nullptr);
        ssl = tls->SSL_new(ctx);
        if (!ssl || !tls->SSL_set_fd(ssl, fd)) goto cleanup;
        tls->SSL_ctrl(ssl, 55, 0, (void*)p.host.c_str());
        tls->SSL_ctrl(ssl, 131, 0, (void*)p.host.c_str());
        if (tls->SSL_connect(ssl) != 1) goto cleanup;
    }

    {
        std::string hostHeader = p.host.find(':') == std::string::npos && p.host.find(']') == std::string::npos
                               ? p.host + ":" + p.port : p.host;
        std::string req = "HEAD " + p.path + " HTTP/1.1\r\n"
                        + "Host: " + hostHeader + "\r\n"
                        + "User-Agent: xen-builtin/1.0\r\n"
                        + "Accept: */*\r\n"
                        + "Connection: close\r\n\r\n";
        if (!sendAll(fd, tls, ssl, req)) goto cleanup;

        std::string raw;
        char buf[8192];
        size_t hdrEnd = std::string::npos;
        for (int i = 0; i < 8; i++) {
            size_t got = 0;
            if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) break;
            raw.append(buf, got);
            hdrEnd = raw.find("\r\n\r\n");
            if (hdrEnd != std::string::npos) break;
        }
        if (hdrEnd == std::string::npos) goto cleanup;

        std::istringstream hs(raw.substr(0, hdrEnd));
        std::string line;
        std::getline(hs, line);
        int status = 0;
        size_t sp = line.find(' ');
        if (sp != std::string::npos) status = atoi(line.c_str() + sp + 1);
        std::map<std::string, std::string> hdrs;
        while (std::getline(hs, line)) {
            size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            hdrs[lowerCopy(trimCopy(line.substr(0, colon)))] = trimCopy(line.substr(colon + 1));
        }
        if (status >= 300 && status < 400 && hdrs.count("location")) {
            std::string loc = urlJoinRelative(url, hdrs["location"]);
            if (ssl && tls) tls->SSL_free(ssl);
            if (ctx && tls) tls->SSL_CTX_free(ctx);
            if (fd >= 0) close(fd);
            return probeContentLength(loc, depth + 1);
        }
        if (status >= 200 && status < 300 && hdrs.count("content-length"))
            result = atoll(hdrs["content-length"].c_str());
    }

cleanup:
    if (ssl && tls) tls->SSL_free(ssl);
    if (ctx && tls) tls->SSL_CTX_free(ctx);
    if (fd >= 0) close(fd);
    return result;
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

static bool builtinFetchOnce(const std::string& url, FILE* fp, long long& written,
                             std::string& redirect, int depth, DlProgress* prog);

static bool builtinFetchFile(const std::string& url, FILE* fp, long long& written, int depth, DlProgress* prog) {
    std::string redirect;
    if (!builtinFetchOnce(url, fp, written, redirect, depth, prog)) return false;
    if (!redirect.empty()) return builtinFetchFile(redirect, fp, written, depth + 1, prog);
    return true;
}

static bool dlToolBuiltin(const std::string& url, const std::string& out, DlProgress* prog) {
    FILE* fp = fopen(out.c_str(), "wb");
    if (!fp) return false;
    long long written = 0;
    bool ok = builtinFetchFile(url, fp, written, 0, prog);
    if (fclose(fp) != 0) ok = false;
    if (ok && prog) prog->setFinalSize(written);
    return ok && access(out.c_str(), R_OK) == 0;
}

static bool builtinFetchOnce(const std::string& url, FILE* fp, long long& written,
                             std::string& redirect, int depth, DlProgress* prog) {
    if (depth > 5 || dlInterrupted()) return false;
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
        if (dlInterrupted()) break;
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        struct timeval tv; tv.tv_sec = timeout; tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0 || dlInterrupted()) {
        if (fd >= 0) close(fd);
        return false;
    }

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
            if (dlInterrupted()) goto fail;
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
        if (!chunked && contentLen >= 0 && prog) prog->setTotal(contentLen);

        auto put = [&](const char* data, size_t n) -> bool {
            if (n == 0) return true;
            if (!fp) return false;
            if (fwrite(data, 1, n, fp) != n) return false;
            written += (long long)n;
            if (prog) prog->setDone(written);
            return true;
        };

        if (chunked) {
            std::string pending = rest;
            while (true) {
                if (dlInterrupted()) goto fail;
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
                    if (dlInterrupted()) goto fail;
                    size_t got = 0;
                    if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) goto fail;
                    pending.append(buf, got);
                }
                if (!put(pending.data(), sz)) goto fail;
                pending.erase(0, sz + 2);
            }
        } else {
            if (!rest.empty()) {
                size_t take = rest.size();
                if (contentLen >= 0 && (long long)take > contentLen) take = (size_t)contentLen;
                if (!put(rest.data(), take)) goto fail;
            }
            if (contentLen >= 0) {
                while (written < contentLen) {
                    if (dlInterrupted()) goto fail;
                    size_t got = 0;
                    if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) break;
                    size_t want = (size_t)std::min<long long>((long long)got, contentLen - written);
                    if (!put(buf, want)) goto fail;
                }
                if (written != contentLen) goto fail;
            } else {
                while (true) {
                    if (dlInterrupted()) goto fail;
                    size_t got = 0;
                    if (!recvSome(fd, tls, ssl, buf, sizeof(buf), got) || got == 0) break;
                    if (!put(buf, got)) goto fail;
                }
            }
        }
    }
done:
    if (ssl && tls) tls->SSL_free(ssl);
    if (ctx && tls) tls->SSL_CTX_free(ctx);
    if (fd >= 0) close(fd);
    return !dlInterrupted();
fail:
    if (ssl && tls) tls->SSL_free(ssl);
    if (ctx && tls) tls->SSL_CTX_free(ctx);
    if (fd >= 0) close(fd);
    return false;
}

// ---------------------------------------------------------------- 统一入口
static bool runTool(const std::string& tool, const std::string& url, const std::string& out, DlProgress* prog) {
    if (tool == "wget") return dlToolWget(url, out, prog);
    if (tool == "curl") return dlToolCurl(url, out, prog);
    if (tool == "builtin") return dlToolBuiltin(url, out, prog);
    return false;
}

bool dlHttpGet(const std::string& url, const std::string& out) {
    DlInterruptGuard guard;
    DlConfig cfg = dlConfigLoad();
    unlink(out.c_str());
    for (auto& tool : cfg.downloaders) {
        if (dlInterrupted()) { unlink(out.c_str()); return false; }
        if (runTool(tool, url, out, nullptr) && access(out.c_str(), R_OK) == 0) return true;
        unlink(out.c_str());
    }
    return false;
}

static bool runCustomDl(const DlCustomState& st, const std::vector<std::string>& candidates,
                        const std::string& out, const std::string& expectedSha,
                        const DlConfig& cfg, DlProgress* prog = nullptr) {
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
    bool ok = runShellCmd(full, false, out, prog) == 0 && access(out.c_str(), R_OK) == 0;
    if (!ok && !dlInterrupted()) unlink(out.c_str());
    return ok;
}

// 下载前清理未完成文件 + 提示取消（一次下载只提示一次）
static void dlCancelCleanup(const std::string& out, DlProgress* prog) {
    if (prog) prog->clearLine();
    unlink(out.c_str());
    dlNotifyCancelled();
}

bool dlDownloadCandidates(const std::vector<std::string>& candidates,
                          const std::string& out,
                          const std::string& expectedSha) {
    if (candidates.empty()) return false;
    DlInterruptGuard guard;
    DlConfig cfg = dlConfigLoad();

    std::string size = out;
    size_t sl = size.rfind('/');
    std::string display = (sl == std::string::npos) ? size : size.substr(sl + 1);
    if (display.empty()) display = out;

    DlCustomState st = dlCustomState();
    if (st.changedFromStub) {
        bool approved = st.approved;
        if (!st.decided) approved = askCustomDecision(st);
        if (approved) {
            cli_style::note("使用自定义下载逻辑 %s\n", st.scriptPath.c_str());
            DlProgress prog;
            prog.init(display);
            if (runCustomDl(st, candidates, out, expectedSha, cfg, &prog)) {
                if (prog.enabled) {
                    struct stat fs;
                    if (stat(out.c_str(), &fs) == 0) prog.setFinalSize((long long)fs.st_size);
                }
                prog.finishOk();
                return true;
            }
            if (dlInterrupted()) { dlCancelCleanup(out, &prog); return false; }
            prog.finishFailed();
            cli_style::warn("自定义下载逻辑失败，回退到内置下载器链\n");
        }
    }

    // 已探测过的 Content-Length（unknown = -1），避免同一 URL 反复 HEAD
    std::map<std::string, long long> probeCache;
    // 外层按 downloaders 优先级，内层遍历候选 URL：优先整套尝试 wget，再 curl，再 builtin
    for (auto& tool : cfg.downloaders) {
        for (auto& url : candidates) {
            if (dlInterrupted()) { dlCancelCleanup(out, nullptr); return false; }
            cli_style::note("下载 %s（%s）\n", url.c_str(), tool.c_str());
            // 外部下载器（wget/curl）拿不到 Content-Length，用一次轻量 HEAD 补齐百分比；
            // 内置下载器会从响应头自己拿到，不用探测。探测只在要显示进度时做。
            long long probedLen = -1;
            if (progressEnabled() && tool != "builtin") {
                auto it = probeCache.find(url);
                if (it != probeCache.end()) probedLen = it->second;
                else {
                    probedLen = probeContentLength(url, 0);
                    probeCache[url] = probedLen;
                }
            }
            DlProgress prog;
            prog.init(display, probedLen > 0 ? probedLen : -1);
            bool ok = runTool(tool, url, out, &prog);
            if (dlInterrupted()) { dlCancelCleanup(out, &prog); return false; }
            if (ok && access(out.c_str(), R_OK) == 0) {
                struct stat fs;
                if (stat(out.c_str(), &fs) == 0) prog.setFinalSize((long long)fs.st_size);
                prog.finishOk();
                return true;
            }
            prog.finishFailed();
            unlink(out.c_str());
        }
    }
    return false;
}
