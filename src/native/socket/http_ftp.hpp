// http_ftp.hpp - HTTP/HTTPS 客户端、SSE 编解码与客户端、FTP/FTPS 客户端（纯 C++，跑在统一 Stream 上）
#pragma once
#include "sock_tls.hpp"
#include <deque>
#include <map>

namespace sk {

inline std::string trimStr(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
inline std::string lowerStr(const std::string& s) {
    std::string r = s;
    for (auto& c : r) c = (char)tolower((unsigned char)c);
    return r;
}

// dict / list("K: V") / None -> 有序头列表
inline void collectHeaders(LaxValue* v, std::vector<std::pair<std::string, std::string>>& out) {
    if (!v || lax_is_none(v)) return;
    if (isDict(v)) {
        LaxValue* keys = lax_dict_keys(v);
        if (!keys) return;
        int n = lax_list_len(keys);
        for (int i = 0; i < n; i++) {
            LaxValue* k = lax_list_get(keys, i);
            if (!k) continue;
            std::string ks = toStr(k);
            LaxValue* val = lax_dict_get(v, ks.c_str());
            if (val) {
                out.emplace_back(ks, isBytesVal(val) ? toStr(val) : toStr(val));
                lax_value_release(val);
            }
            lax_value_release(k);
        }
        lax_value_release(keys);
        return;
    }
    if (isList(v)) {
        auto items = toStrList(v);
        for (auto& s : items) {
            size_t c = s.find(':');
            if (c != std::string::npos) out.emplace_back(trimStr(s.substr(0, c)), trimStr(s.substr(c + 1)));
        }
        return;
    }
    fail("TypeError", "headers 参数应为 dict、list[\"K: V\"] 或 None");
}

struct UrlParts {
    std::string scheme, host, path;
    int port = 80;
    bool tls = false;
};

inline UrlParts parseUrl(const std::string& url) {
    UrlParts u;
    std::string rest = url;
    size_t s = url.find("://");
    if (s == std::string::npos) fail("ValueError", "URL 缺少 scheme (http/https/ws/wss): " + url);
    u.scheme = lowerStr(url.substr(0, s));
    rest = url.substr(s + 3);
    if (u.scheme == "https" || u.scheme == "wss") { u.tls = true; u.port = 443; }
    else if (u.scheme == "http" || u.scheme == "ws") { u.tls = false; u.port = 80; }
    else fail("ValueError", "不支持的 URL scheme: " + u.scheme);
    size_t slash = rest.find_first_of("/?#");
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string tail = slash == std::string::npos ? "/" : rest.substr(slash);
    if (!tail.empty() && tail[0] == '?') tail = "/" + tail;
    size_t hash = tail.find('#');
    if (hash != std::string::npos) tail = tail.substr(0, hash);
    u.path = tail.empty() ? "/" : tail;
    if (authority.empty()) fail("ValueError", "URL 缺少主机名: " + url);
    if (authority[0] == '[') {
        size_t rb = authority.find(']');
        if (rb == std::string::npos) fail("ValueError", "IPv6 地址缺少 ']'");
        u.host = authority.substr(1, rb - 1);
        if (rb + 1 < authority.size() && authority[rb+1] == ':') u.port = std::stoi(authority.substr(rb + 2));
    } else {
        size_t colon = authority.find(':');
        if (colon == std::string::npos) u.host = authority;
        else { u.host = authority.substr(0, colon); u.port = std::stoi(authority.substr(colon + 1)); }
    }
    if (u.port <= 0 || u.port > 65535) fail("ValueError", "URL 端口非法");
    return u;
}

struct HttpResponseData {
    int status = 0;
    std::string reason;
    std::map<std::string, std::string> headers; // 键统一小写
    std::string body;
    std::string finalUrl;
};

inline bool parseHttpHead(const std::string& head, int& status, std::string& reason,
                          std::map<std::string, std::string>& headers) {
    size_t e = head.find("\r\n");
    std::string first = e == std::string::npos ? head : head.substr(0, e);
    if (first.rfind("HTTP/", 0) != 0) return false;
    size_t sp = first.find(' ');
    if (sp == std::string::npos) return false;
    status = atoi(first.c_str() + sp + 1);
    size_t sp2 = (sp == std::string::npos) ? std::string::npos : first.find(' ', sp + 1);
    reason = sp2 == std::string::npos ? "" : first.substr(sp2 + 1);
    headers.clear();
    size_t pos = e == std::string::npos ? head.size() : e + 2;
    while (pos < head.size()) {
        size_t nl = head.find("\r\n", pos);
        size_t ln = (nl == std::string::npos) ? head.size() - pos : nl - pos;
        if (ln == 0) break;
        std::string line = head.substr(pos, ln);
        size_t c = line.find(':');
        if (c != std::string::npos) {
            std::string k = lowerStr(trimStr(line.substr(0, c)));
            std::string v = trimStr(line.substr(c + 1));
            if (headers.count(k) && k != "set-cookie") headers[k] = headers[k] + ", " + v;
            else if (!headers.count(k)) headers[k] = v;
            else headers[k] = v;
        }
        if (nl == std::string::npos) break;
        pos = nl + 2;
    }
    return status > 0;
}

// 从 Stream 精确读 n 字节（先消费预读 inBuf）
inline std::string streamReadExactStr(const std::shared_ptr<StreamHandle>& s, size_t n, int timeoutMs) {
    std::string out;
    out.reserve(n);
    char buf[16384];
    int64_t t0 = nowMs();
    while (out.size() < n) {
        size_t want = std::min(sizeof buf, n - out.size());
        int r = s->readSome(buf, want, remainMs(t0, timeoutMs));
        if (r > 0) { out.append(buf, (size_t)r); continue; }
        if (r == 0) fail("OSError", "stream 读取超时（数据未收齐）");
        fail("OSError", "stream 对端提前关闭连接（EOF）");
    }
    return out;
}

inline HttpResponseData httpDoRequest(const std::string& methodIn, const std::string& urlIn,
                                      const std::vector<std::pair<std::string, std::string>>& customHeaders,
                                      const std::string& bodyIn, int timeoutMs, int maxRedirects,
                                      bool verifyTls, const std::string& caFile) {
    std::string method = methodIn;
    for (auto& c : method) c = (char)toupper((unsigned char)c);
    std::string url = urlIn, body = bodyIn, m = method;
    int redirects = 0;
    for (;;) {
        UrlParts u = parseUrl(url);
        auto st = connectStreamInternal(u.host, u.port, timeoutMs, u.tls, u.host, caFile, verifyTls);
        try {
            std::string hostHdr = u.host.find(':') != std::string::npos ? ("[" + u.host + "]") : u.host;
            int defPort = u.tls ? 443 : 80;
            if (u.port != defPort) hostHdr += ":" + std::to_string(u.port);
            std::map<std::string, bool> seenLower;
            std::string req = m + " " + u.path + " HTTP/1.1\r\n";
            bool hasHost = false, hasLen = false;
            for (auto& kv : customHeaders) {
                if (lowerStr(kv.first) == "host") hasHost = true;
                if (lowerStr(kv.first) == "content-length") hasLen = true;
                req += kv.first + ": " + kv.second + "\r\n";
            }
            if (!hasHost) req += "Host: " + hostHdr + "\r\n";
            bool hasConn = false, hasUa = false;
            for (auto& kv : customHeaders) {
                if (lowerStr(kv.first) == "connection") hasConn = true;
                if (lowerStr(kv.first) == "user-agent") hasUa = true;
            }
            if (!hasUa) req += "User-Agent: xlang-socket/0.1.0\r\n";
            req += "Accept: */*\r\n";
            if (!hasConn) req += "Connection: close\r\n";
            if (!hasLen && (!body.empty() || m == "POST" || m == "PUT" || m == "PATCH")) {
                req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
            }
            req += "\r\n";
            req.append(body);
            st->writeStr(req, timeoutMs);

            HttpResponseData resp;
            std::string head = st->readUntil("\r\n\r\n", 128 * 1024, timeoutMs);
            if (!parseHttpHead(head, resp.status, resp.reason, resp.headers)) {
                fail("OSError", "无效的 HTTP 响应状态行: " + head.substr(0, 120));
            }
            resp.finalUrl = url;

            // 重定向
            bool isRedir = (resp.status == 301 || resp.status == 302 || resp.status == 303 ||
                            resp.status == 307 || resp.status == 308);
            if (isRedir && resp.headers.count("location") && redirects < maxRedirects) {
                std::string loc = trimStr(resp.headers["location"]);
                std::string nextUrl;
                if (loc.find("://") != std::string::npos) nextUrl = loc;
                else if (loc.rfind("//", 0) == 0) nextUrl = (u.tls ? "https:" : "http:") + loc;
                else if (!loc.empty() && loc[0] == '/') nextUrl = (u.tls ? "https://" : "http://") + hostHdr + loc;
                else {
                    std::string baseDir = u.path.substr(0, u.path.rfind('/') + 1);
                    nextUrl = (u.tls ? "https://" : "http://") + hostHdr + baseDir + loc;
                }
                redirects++;
                if (resp.status == 303 || ((resp.status == 301 || resp.status == 302) && m == "POST")) {
                    m = "GET";
                    body.clear();
                }
                url = nextUrl;
                st->closeStream();
                continue;
            }

            bool noBody = (m == "HEAD" || (resp.status >= 100 && resp.status < 200) ||
                           resp.status == 204 || resp.status == 304);
            std::string te = resp.headers.count("transfer-encoding") ? lowerStr(resp.headers["transfer-encoding"]) : "";
            if (!noBody && te.find("chunked") != std::string::npos) {
                size_t maxBody = 128u * 1024 * 1024;
                for (;;) {
                    auto lr = st->readLine(65536, timeoutMs);
                    if (lr.status != 1) fail("OSError", "chunked 响应在块长度处中断");
                    std::string hexpart = trimStr(lr.line);
                    size_t semi = hexpart.find(';');
                    if (semi != std::string::npos) hexpart = trimStr(hexpart.substr(0, semi));
                    if (hexpart.empty()) continue;
                    unsigned long long csz = strtoull(hexpart.c_str(), nullptr, 16);
                    if (csz == 0) {
                        // 消费 trailer 直到空行
                        for (;;) {
                            auto tr = st->readLine(65536, timeoutMs);
                            if (tr.status != 1 || tr.line.empty()) break;
                        }
                        break;
                    }
                    if (csz > maxBody - resp.body.size()) fail("ValueError", "HTTP 响应体超过大小限制");
                    std::string chunk = streamReadExactStr(st, (size_t)csz, timeoutMs);
                    resp.body.append(chunk);
                    auto crlf = st->readLine(16, timeoutMs);
                    if (crlf.status != 1) fail("OSError", "chunked 响应缺少 CRLF");
                }
            } else if (!noBody && resp.headers.count("content-length")) {
                uint64_t cl = strtoull(resp.headers["content-length"].c_str(), nullptr, 10);
                if (cl > 128ull * 1024 * 1024) fail("ValueError", "HTTP 响应体超过大小限制");
                resp.body = streamReadExactStr(st, (size_t)cl, timeoutMs);
            } else if (!noBody) {
                char buf[16384];
                int64_t t0 = nowMs();
                for (;;) {
                    int r = st->readSome(buf, sizeof buf, remainMs(t0, timeoutMs));
                    if (r > 0) { resp.body.append(buf, (size_t)r); continue; }
                    if (r == -1) break;
                    fail("OSError", "HTTP 响应体读取超时（EOF 前未收完）");
                }
            }
            st->closeStream();
            return resp;
        } catch (...) {
            st->closeStream();
            throw;
        }
    }
}

// ---------------- SSE 协议 ----------------
inline std::string sseFormatEvent(const std::string& event, const std::string& data,
                                  const std::string& id, long long retry) {
    std::string out;
    if (!event.empty()) {
        std::string ev = event;
        ev.erase(std::remove(ev.begin(), ev.end(), '\r'), ev.end());
        ev.erase(std::remove(ev.begin(), ev.end(), '\n'), ev.end());
        out += "event: " + ev + "\n";
    }
    if (id.find_first_of("\r\n") == std::string::npos && id.find('\0') == std::string::npos)
        out += "id: " + id + "\n";
    if (retry >= 0) out += "retry: " + std::to_string(retry) + "\n";
    size_t pos = 0;
    for (;;) {
        size_t nl = data.find('\n', pos);
        std::string line = data.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out += "data: " + line + "\n";
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    out += "\n";
    return out;
}

struct SseParser {
    std::string buf;
    std::string curEvent, curData, lastId;
    long long curRetry = -1;
    bool hasData = false;

    void processLine(std::string line) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) {
            if (hasData) emitCurrent();
            curEvent.clear();
            curData.clear();
            curRetry = -1;
            hasData = false;
            return;
        }
        if (line[0] == ':') return; // 注释/心跳行
        size_t colon = line.find(':');
        std::string field = colon == std::string::npos ? line : line.substr(0, colon);
        std::string val = "";
        if (colon != std::string::npos) {
            val = line.substr(colon + 1);
            if (!val.empty() && val[0] == ' ') val.erase(val.begin());
        }
        if (field == "data") {
            curData += val;
            curData.push_back('\n');
            hasData = true;
        } else if (field == "event") {
            curEvent = val;
        } else if (field == "id") {
            if (val.find('\0') == std::string::npos) lastId = val;
        } else if (field == "retry") {
            if (!val.empty() && val.find_first_not_of("0123456789") == std::string::npos)
                curRetry = atoll(val.c_str());
        }
    }

    std::string eventNameOverride;
    struct Pending { std::string event, data, id; long long retry; };
    std::deque<Pending> ready;

    void emitCurrent() {
        Pending p;
        p.event = curEvent.empty() ? "message" : curEvent;
        p.data = curData;
        if (!p.data.empty() && p.data.back() == '\n') p.data.pop_back();
        p.id = lastId;
        p.retry = curRetry;
        ready.push_back(std::move(p));
    }

    void feed(const void* d, size_t n) {
        buf.append((const char*)d, n);
        // 处理 CR / LF / CRLF 行结束符
        size_t pos = 0;
        while (pos < buf.size()) {
            size_t end = buf.find_first_of("\r\n", pos);
            if (end == std::string::npos) break;
            // 若刚好是 \r 且位于缓冲末尾，等待看下一字节是否为 \n
            if (buf[end] == '\r' && end + 1 == buf.size()) break;
            std::string line = buf.substr(pos, end - pos);
            size_t adv = (buf[end] == '\r' && end + 1 < buf.size() && buf[end+1] == '\n') ? 2 : 1;
            processLine(line);
            pos = end + adv;
        }
        if (pos > 0) buf.erase(0, pos);
    }

    bool flushEof() {
        if (!buf.empty()) { processLine(buf); buf.clear(); }
        if (hasData) {
            processLine("");
            return true;
        }
        return false;
    }
};

// ---------------- FTP / FTPS 客户端 ----------------
struct FtpSession : HandleBase {
    std::shared_ptr<StreamHandle> ctrl;
    std::shared_ptr<TlsCtxHandle> tlsCtx;
    std::string host, servername;
    int port = 21;
    int timeoutMs = 10000;
    std::string tlsMode = "none"; // none / explicit / implicit
    bool dataTls = false;
    bool verifyTls = false;
    std::string caFile;
    int lastCode = 0;
    std::string lastReply;
    int activeListenFd = -1; // >=0 表示处于主动模式，等待 accept 的监听 fd

    ~FtpSession() override { closeAll(); }

    void closeAll() {
        if (activeListenFd >= 0) { close(activeListenFd); activeListenFd = -1; }
        if (ctrl) { ctrl->closeStream(); ctrl.reset(); }
    }

    int readReply() {
        if (!ctrl) fail("OSError", "FTP 控制连接未建立");
        std::string full;
        auto first = ctrl->readLine(65536, timeoutMs);
        if (first.status != 1) fail("OSError", first.status == 0 ? "FTP 读取应答超时" : "FTP 控制连接被关闭");
        full = first.line;
        if (first.line.size() < 3) fail("OSError", "FTP 应答格式错误: " + first.line);
        int code = atoi(first.line.c_str());
        bool multiline = (first.line.size() >= 4 && first.line[3] == '-');
        if (multiline) {
            std::string endMark = std::to_string(code) + " ";
            for (int guard = 0; guard < 1000; guard++) {
                auto l = ctrl->readLine(65536, timeoutMs);
                if (l.status != 1) fail("OSError", "FTP 多行应答未结束连接即关闭");
                full += "\n" + l.line;
                if (l.line.rfind(endMark, 0) == 0) break;
            }
        }
        lastCode = code;
        lastReply = full;
        return code;
    }

    int sendCmd(const std::string& cmd) {
        if (cmd.find_first_of("\r\n") != std::string::npos) fail("ValueError", "FTP 命令不允许包含 CR/LF");
        if (!ctrl) fail("OSError", "FTP 控制连接未建立");
        ctrl->writeStr(cmd + "\r\n", timeoutMs);
        return readReply();
    }

    SSL_SESSION* ctrlSession() const {
        return (ctrl && ctrl->ssl) ? SSL_get_session(ctrl->ssl) : nullptr;
    }
};

inline HandleTable g_ftpTable;
inline std::shared_ptr<FtpSession> getFtp(int64_t h) {
    return g_ftpTable.getAs<FtpSession>(h, "ftp");
}

inline void expectCode(int got, std::initializer_list<int> okList, const std::string& what) {
    for (int c : okList) if (got == c) return;
    fail("OSError", what + " 失败 (FTP " + std::to_string(got) + ")");
}

inline std::string parseFtp257Path(const std::string& reply) {
    size_t q = reply.find('"');
    if (q == std::string::npos) return reply.substr(reply.size() >= 4 ? 4 : 0);
    std::string out;
    for (size_t i = q + 1; i < reply.size(); i++) {
        if (reply[i] == '"') {
            if (i + 1 < reply.size() && reply[i+1] == '"') { out.push_back('"'); i++; continue; }
            break;
        }
        out.push_back(reply[i]);
    }
    return out;
}

inline bool parsePasv(const std::string& reply, std::string& host, int& port) {
    size_t lp = reply.find('('), rp = reply.find(')', lp == std::string::npos ? 0 : lp);
    std::string nums = (lp != std::string::npos && rp != std::string::npos)
        ? reply.substr(lp + 1, rp - lp - 1) : reply.substr(4);
    std::vector<int> v;
    size_t pos = 0;
    while (pos <= nums.size()) {
        size_t c = nums.find(',', pos);
        std::string tok = trimStr(nums.substr(pos, c == std::string::npos ? std::string::npos : c - pos));
        if (!tok.empty() && tok.find_first_not_of("0123456789") == std::string::npos) v.push_back(atoi(tok.c_str()));
        if (c == std::string::npos) break;
        pos = c + 1;
    }
    if (v.size() != 6) return false;
    host = std::to_string(v[0]) + "." + std::to_string(v[1]) + "." + std::to_string(v[2]) + "." + std::to_string(v[3]);
    port = v[4] * 256 + v[5];
    return port > 0;
}

inline bool parseEpsv(const std::string& reply, int& port) {
    size_t lp = reply.find('('), rp = reply.find(')', lp == std::string::npos ? 0 : lp);
    if (lp == std::string::npos || rp == std::string::npos) return false;
    std::string s = reply.substr(lp + 1, rp - lp - 1);
    if (s.size() < 4) return false;
    char delim = s[0];
    size_t first = s.find(delim, 1), last = s.rfind(delim);
    if (first == std::string::npos || last <= first) return false;
    std::string ps = s.substr(first + 1, last - first - 1);
    if (ps.empty() || ps.find_first_not_of("0123456789") != std::string::npos) return false;
    port = atoi(ps.c_str());
    return port > 0 && port <= 65535;
}

inline std::string streamPeerIp(const std::shared_ptr<StreamHandle>& s) {
    struct sockaddr_storage ss{};
    socklen_t sl = sizeof ss;
    if (s && s->fd >= 0 && getpeername(s->fd, (struct sockaddr*)&ss, &sl) == 0) {
        int port = 0;
        return formatHostPort((struct sockaddr*)&ss, sl, &port);
    }
    return "";
}

} // namespace sk
