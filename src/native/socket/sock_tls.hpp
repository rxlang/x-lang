// sock_tls.hpp - socket 原生库底层 socket 工具与统一明文/TLS Stream 抽象
#pragma once
#include "xwrap.hpp"

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <net/if.h>
#ifdef __ANDROID__
#include <linux/if_packet.h>   // bionic 无 glibc 的 <netpacket/packet.h>
#else
#include <netpacket/packet.h>
#endif
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <set>
#include <sstream>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/uio.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

namespace sk {

using namespace xw;

inline int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
// 按起始时间与总超时计算剩余毫秒；总超时 <0 表示无限等，返回 -1。
inline int remainMs(int64_t startMs, int timeoutMs) {
    if (timeoutMs < 0) return -1;
    int64_t rem = (int64_t)timeoutMs - (nowMs() - startMs);
    if (rem < 0) rem = 0;
    if (rem > 2147483647) rem = 2147483647;
    return (int)rem;
}

inline std::string drainSslErrors(const std::string& prefix) {
    std::string msg = prefix;
    unsigned long e;
    int first = 1;
    while ((e = ERR_get_error()) != 0) {
        const char* rs = ERR_reason_error_string(e);
        if (!first) msg += "; ";
        msg += "SSL error " + std::to_string(e);
        if (rs) { msg += ": "; msg += rs; }
        first = 0;
    }
    if (first) msg += " (openssl failed)";
    return msg;
}
[[noreturn]] inline void failSsl(const std::string& prefix) {
    fail("OSError", drainSslErrors(prefix));
}
inline bool looksPem(const std::string& s) { return s.find("-----BEGIN") != std::string::npos; }

inline int protoVersionNum(const std::string& v) {
    if (v.empty()) return 0;
    if (v == "TLS1" || v == "TLS1.0") return TLS1_VERSION;
    if (v == "TLS1.1") return TLS1_1_VERSION;
    if (v == "TLS1.2") return TLS1_2_VERSION;
    if (v == "TLS1.3") return TLS1_3_VERSION;
    fail("ValueError", "未知 TLS 版本: " + v);
}

// ---------------- 地址与 connect 工具 ----------------
inline std::string formatHostPort(struct sockaddr* sa, socklen_t salen, int* outPort = nullptr) {
    if (sa->sa_family == AF_UNIX) {
        auto* su = (struct sockaddr_un*)sa;
        return std::string(su->sun_path);
    }
    char host[INET6_ADDRSTRLEN] = {0};
    getnameinfo(sa, salen, host, sizeof host, nullptr, 0, NI_NUMERICHOST);
    int port = 0;
    if (sa->sa_family == AF_INET) port = ntohs(((struct sockaddr_in*)sa)->sin_port);
    else if (sa->sa_family == AF_INET6) port = ntohs(((struct sockaddr_in6*)sa)->sin6_port);
    if (outPort) *outPort = port;
    return std::string(host);
}

inline void connectAddrTimeout(int fd, const struct sockaddr* sa, socklen_t slen, int timeoutMs) {
    int origFl = fcntl(fd, F_GETFL, 0);
    if (origFl < 0) failOSError("fcntl(F_GETFL)");
    bool wasNonblock = (origFl & O_NONBLOCK) != 0;
    if (!wasNonblock) setNonblockFd(fd, true);
    int rc = ::connect(fd, sa, slen);
    if (rc == 0) {
        if (!wasNonblock) fcntl(fd, F_SETFL, origFl);
        return;
    }
    if (errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EINTR) {
        int e = errno;
        if (!wasNonblock) fcntl(fd, F_SETFL, origFl);
        failOSError("connect", e);
    }
    int re = waitFdEvents(fd, POLLOUT, timeoutMs);
    if (!wasNonblock) fcntl(fd, F_SETFL, origFl);
    if (re == 0) fail("OSError", "connect 超时 (timeout_ms=" + std::to_string(timeoutMs) + ")");
    int err = 0;
    socklen_t el = sizeof(err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) < 0) failOSError("getsockopt(SO_ERROR)");
    if (err != 0) failOSError("connect", err);
}

inline int tcpConnectFd(const std::string& host, int port, int timeoutMs, int family = AF_UNSPEC, bool nodelay = false) {
    struct addrinfo hints{}, *res = nullptr, *it = nullptr;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    std::string ps = std::to_string(port);
    int gai = getaddrinfo(host.c_str(), ps.c_str(), &hints, &res);
    if (gai != 0) fail("OSError", "DNS 解析失败 " + host + ": " + gai_strerror(gai));
    int fd = -1, lastErr = ECONNREFUSED;
    int64_t t0 = nowMs();
    for (it = res; it; it = it->ai_next) {
        fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0) { lastErr = errno; continue; }
        setCloexecFd(fd);
        try {
            connectAddrTimeout(fd, it->ai_addr, (socklen_t)it->ai_addrlen, remainMs(t0, timeoutMs));
            if (nodelay) {
                int one = 1;
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
            }
            freeaddrinfo(res);
            return fd;
        } catch (const XFail& f) {
            lastErr = errno ? errno : ECONNREFUSED;
            close(fd);
            fd = -1;
        }
        if (timeoutMs >= 0 && nowMs() - t0 >= timeoutMs) break;
    }
    freeaddrinfo(res);
    failOSError("tcp connect " + host + ":" + ps, lastErr);
}

inline bool fillSockAddr(const std::string& host, int port, int family, struct sockaddr_storage& ss, socklen_t& slen) {
    memset(&ss, 0, sizeof ss);
    if (family == AF_UNIX || (!host.empty() && (host[0] == '/' || host[0] == '@'))) {
        auto* su = (struct sockaddr_un*)&ss;
        su->sun_family = AF_UNIX;
        std::string p = host;
        if (!p.empty() && p[0] == '@') {
            su->sun_path[0] = '\0';
            strncpy(su->sun_path + 1, p.c_str() + 1, sizeof(su->sun_path) - 2);
        } else {
            strncpy(su->sun_path, p.c_str(), sizeof(su->sun_path) - 1);
        }
        slen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (p[0] == '@' ? p.size() : strlen(su->sun_path)));
        return true;
    }
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    std::string ps = std::to_string(port);
    int rc = getaddrinfo(host.empty() ? "0.0.0.0" : host.c_str(), ps.c_str(), &hints, &res);
    if (rc != 0 || !res) {
        if (res) freeaddrinfo(res);
        return false;
    }
    memcpy(&ss, res->ai_addr, res->ai_addrlen);
    slen = (socklen_t)res->ai_addrlen;
    freeaddrinfo(res);
    return true;
}

// ---------------- TLS Ctx 与 Stream ----------------
static int serverAlpnSelectCb(SSL*, const unsigned char** out, unsigned char* outlen,
                              const unsigned char* in, unsigned int inlen, void* arg) {
    auto* wire = static_cast<std::vector<unsigned char>*>(arg);
    if (!wire || wire->empty()) return SSL_TLSEXT_ERR_NOACK;
    int r = SSL_select_next_proto((unsigned char**)out, outlen, wire->data(), (unsigned int)wire->size(), in, inlen);
    return (r == OPENSSL_NPN_NEGOTIATED) ? SSL_TLSEXT_ERR_OK : SSL_TLSEXT_ERR_NOACK;
}

struct TlsCtxHandle : HandleBase {
    SSL_CTX* ctx = nullptr;
    std::vector<unsigned char> alpnWire;
    std::mutex mu;
    ~TlsCtxHandle() override { if (ctx) SSL_CTX_free(ctx); }
};

inline void loadCtxCertKey(SSL_CTX* ctx, const std::string& certSrc, const std::string& keySrc, const std::string& pass = "") {
    if (certSrc.empty() || keySrc.empty()) return;
    int ok1 = 0, ok2 = 0;
    if (looksPem(certSrc)) {
        BIO* b = BIO_new_mem_buf(certSrc.data(), (int)certSrc.size());
        if (!b) failSsl("BIO_new_mem_buf");
        X509* x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
        if (x) {
            ok1 = SSL_CTX_use_certificate(ctx, x);
            for (;;) {
                X509* cx = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
                if (!cx) break;
                SSL_CTX_add_extra_chain_cert(ctx, cx);
            }
            ERR_clear_error();
            X509_free(x);
        }
        BIO_free(b);
    } else {
        ok1 = SSL_CTX_use_certificate_chain_file(ctx, certSrc.c_str());
    }
    if (ok1 != 1) failSsl("SSL_CTX_use_certificate");

    BIO* kb = BIO_new_mem_buf(keySrc.data(), (int)keySrc.size());
    if (looksPem(keySrc) && kb) {
        EVP_PKEY* pk = PEM_read_bio_PrivateKey(kb, nullptr, nullptr, const_cast<char*>(pass.c_str()));
        BIO_free(kb);
        if (pk) {
            ok2 = SSL_CTX_use_PrivateKey(ctx, pk);
            EVP_PKEY_free(pk);
        }
    } else {
        if (kb) BIO_free(kb);
        ok2 = SSL_CTX_use_PrivateKey_file(ctx, keySrc.c_str(), SSL_FILETYPE_PEM);
    }
    if (ok2 != 1) failSsl("SSL_CTX_use_PrivateKey");
    if (SSL_CTX_check_private_key(ctx) != 1) failSsl("SSL_CTX_check_private_key");
}

inline void loadCtxCa(SSL_CTX* ctx, const std::string& caFile, const std::string& capath = "") {
    if (SSL_CTX_set_default_verify_paths(ctx) != 1) { /* 非致命 */ }
    if (caFile.empty()) return;
    if (looksPem(caFile)) {
        X509_STORE* store = SSL_CTX_get_cert_store(ctx);
        BIO* b = BIO_new_mem_buf(caFile.data(), (int)caFile.size());
        if (!b) failSsl("BIO_new_mem_buf");
        int added = 0;
        for (;;) {
            X509* x = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
            if (!x) break;
            if (X509_STORE_add_cert(store, x) == 1) added++;
            X509_free(x);
        }
        ERR_clear_error();
        BIO_free(b);
        if (!added) fail("OSError", "CA PEM 中无可用证书");
    } else if (SSL_CTX_load_verify_locations(ctx, caFile.c_str(), capath.empty() ? nullptr : capath.c_str()) != 1) {
        failSsl("SSL_CTX_load_verify_locations");
    }
}

inline std::vector<unsigned char> makeAlpnWire(const std::string& csv) {
    std::vector<unsigned char> wire;
    if (csv.empty()) return wire;
    size_t pos = 0;
    while (pos <= csv.size()) {
        size_t comma = csv.find(',', pos);
        std::string p = csv.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        while (!p.empty() && p.front() == ' ') p.erase(p.begin());
        while (!p.empty() && p.back() == ' ') p.pop_back();
        if (!p.empty() && p.size() <= 255) {
            wire.push_back((unsigned char)p.size());
            wire.insert(wire.end(), p.begin(), p.end());
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return wire;
}

inline void setVerifyHost(SSL* ssl, const std::string& host) {
    if (host.empty()) return;
    unsigned char ipb[16];
    X509_VERIFY_PARAM* param = SSL_get0_param(ssl);
    if (inet_pton(AF_INET, host.c_str(), ipb) == 1 || inet_pton(AF_INET6, host.c_str(), ipb) == 1) {
        X509_VERIFY_PARAM_set1_ip_asc(param, host.c_str());
    } else {
        X509_VERIFY_PARAM_set1_host(param, host.c_str(), host.size());
    }
}

struct StreamHandle : HandleBase {
    int fd = -1;
    bool ownFd = true;
    SSL* ssl = nullptr;
    std::shared_ptr<TlsCtxHandle> tlsCtx;
    std::mutex rmu, wmu, mu;
    std::string inBuf; // readLine / HTTP 头解析预读缓冲（对 readSome 透明）
    bool closed = false;
    int closeCode = 0;

    ~StreamHandle() override { closeStream(); }

    bool isTls() const { return ssl != nullptr; }

    // 原始底层读（不查 inBuf）：返回 >0 字节数；0=超时；-1=EOF。抛出 OSError 为错误。
    int rawReadSome(void* out, size_t maxn, int timeoutMs) {
        int64_t t0 = nowMs();
        for (;;) {
            if (closed || fd < 0) return -1;
            ERR_clear_error();
            if (ssl) {
                int r = SSL_read(ssl, out, (int)std::min<size_t>(maxn, 1048576));
                if (r > 0) return r;
                int err = SSL_get_error(ssl, r);
                if (err == SSL_ERROR_ZERO_RETURN) return -1;
                if (err == SSL_ERROR_SYSCALL && r == 0) return -1;
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                    int re = waitFdEvents(fd, (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT, remainMs(t0, timeoutMs));
                    if (re == 0) return 0;
                    if (re & POLLNVAL) return -1;
                    continue;
                }
                failSsl("stream TLS read failed");
            } else {
                ssize_t r = ::recv(fd, out, maxn, 0);
                if (r > 0) return (int)r;
                if (r == 0) return -1;
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    int re = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
                    if (re == 0) return 0;
                    continue;
                }
                failOSError("recv");
            }
        }
    }

    // 上层流读：优先消费 inBuf。返回 >0 字节数；0=超时；-1=EOF。
    int readSome(void* out, size_t maxn, int timeoutMs) {
        std::lock_guard<std::mutex> lk(rmu);
        if (!inBuf.empty()) {
            size_t n = std::min(maxn, inBuf.size());
            memcpy(out, inBuf.data(), n);
            inBuf.erase(0, n);
            return (int)n;
        }
        return rawReadSome(out, maxn, timeoutMs);
    }

    struct LineResult { int status; std::string line; }; // 1=行；0=超时；-1=EOF（line 可能为最后残余行）

    LineResult readLine(size_t maxLen, int timeoutMs) {
        std::lock_guard<std::mutex> lk(rmu);
        int64_t t0 = nowMs();
        for (;;) {
            size_t nl = inBuf.find('\n');
            if (nl != std::string::npos) {
                std::string line = inBuf.substr(0, nl);
                inBuf.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return {1, line};
            }
            if (inBuf.size() > maxLen) fail("ValueError", "行长度超过上限 " + std::to_string(maxLen));
            char tmp[4096];
            int r = rawReadSome(tmp, sizeof tmp, remainMs(t0, timeoutMs));
            if (r > 0) { inBuf.append(tmp, (size_t)r); continue; }
            if (r == 0) return {0, ""};
            // EOF
            std::string rest = inBuf;
            inBuf.clear();
            if (!rest.empty()) {
                if (!rest.empty() && rest.back() == '\r') rest.pop_back();
                return {1, rest};
            }
            return {-1, ""};
        }
    }

    // 读取直到 HTTP 头结束分隔符 sep（默认 \r\n\r\n），返回头部（含分隔符前全部内容）；超时或 EOF 抛 OSError
    std::string readUntil(const std::string& sep, size_t maxLen, int timeoutMs) {
        std::lock_guard<std::mutex> lk(rmu);
        int64_t t0 = nowMs();
        for (;;) {
            size_t p = inBuf.find(sep);
            if (p != std::string::npos) {
                std::string head = inBuf.substr(0, p + sep.size());
                inBuf.erase(0, p + sep.size());
                return head;
            }
            if (inBuf.size() > maxLen) fail("ValueError", "HTTP 头长度超过上限");
            char tmp[4096];
            int r = rawReadSome(tmp, sizeof tmp, remainMs(t0, timeoutMs));
            if (r > 0) { inBuf.append(tmp, (size_t)r); continue; }
            if (r == 0) fail("OSError", "读取 HTTP 头超时");
            fail("OSError", "读取 HTTP 头时连接被关闭");
        }
    }

    void writeAll(const void* data, size_t n, int timeoutMs = -1) {
        std::lock_guard<std::mutex> lk(wmu);
        const char* p = (const char*)data;
        size_t off = 0;
        int64_t t0 = nowMs();
        while (off < n) {
            if (closed || fd < 0) fail("OSError", "stream 已关闭，无法写入");
            ERR_clear_error();
            if (ssl) {
                int chunk = (int)std::min<size_t>(n - off, 16384);
                int r = SSL_write(ssl, p + off, chunk);
                if (r > 0) { off += (size_t)r; continue; }
                int err = SSL_get_error(ssl, r);
                if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                    int re = waitFdEvents(fd, (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT, remainMs(t0, timeoutMs));
                    if (re == 0) fail("OSError", "stream TLS write 超时");
                    continue;
                }
                failSsl("stream TLS write failed");
            } else {
                ssize_t r = ::send(fd, p + off, n - off, MSG_NOSIGNAL);
                if (r > 0) { off += (size_t)r; continue; }
                if (r == 0) fail("OSError", "send 返回 0");
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    int re = waitFdEvents(fd, POLLOUT, remainMs(t0, timeoutMs));
                    if (re == 0) fail("OSError", "send 超时");
                    continue;
                }
                failOSError("send");
            }
        }
    }

    void writeStr(const std::string& s, int timeoutMs = -1) { writeAll(s.data(), s.size(), timeoutMs); }

    void closeStream() {
        int fdToClose = -1;
        SSL* sslToFree = nullptr;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (closed) return;
            closed = true;
            fdToClose = fd;
            fd = -1;
            sslToFree = ssl;
            ssl = nullptr;
        }
        if (sslToFree) {
            // 非阻塞尽力发送一次 close_notify，避免对端 TLS 误判为异常截断
            if (fdToClose >= 0) {
                int fl = fcntl(fdToClose, F_GETFL, 0);
                if (fl >= 0) {
                    fcntl(fdToClose, F_SETFL, fl | O_NONBLOCK);
                    SSL_shutdown(sslToFree);
                    fcntl(fdToClose, F_SETFL, fl);
                }
            }
            SSL_free(sslToFree);
        }
        if (fdToClose >= 0 && ownFd) close(fdToClose);
    }

    // 把底层 fd 所有权从本 Stream 剥离（用于明文升级 TLS 后避免旧 Stream 关 fd）
    int detachFd() {
        std::lock_guard<std::mutex> lk(mu);
        int f = fd;
        fd = -1;
        ownFd = false;
        return f;
    }
};

inline HandleTable g_streamTable;
inline HandleTable g_tlsCtxTable;

inline std::shared_ptr<StreamHandle> getStream(int64_t h) {
    return g_streamTable.getAs<StreamHandle>(h, "stream");
}
inline std::shared_ptr<TlsCtxHandle> getTlsCtx(int64_t h) {
    return g_tlsCtxTable.getAs<TlsCtxHandle>(h, "tls_ctx");
}

inline std::shared_ptr<StreamHandle> makePlainStream(int fd, bool ownFd = true) {
    auto s = std::make_shared<StreamHandle>();
    s->fd = fd;
    s->ownFd = ownFd;
    setCloexecFd(fd);
    setNonblockFd(fd, true);
    return s;
}

inline std::shared_ptr<TlsCtxHandle> makeTlsCtxInternal(bool server, const std::string& certfile,
                                                        const std::string& keyfile, const std::string& caFile,
                                                        bool verifyPeer, const std::string& alpn,
                                                        const std::string& password = "") {
    SSL_CTX* ctx = SSL_CTX_new(TLS_method());
    if (!ctx) failSsl("SSL_CTX_new");
    auto h = std::make_shared<TlsCtxHandle>();
    h->ctx = ctx;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_CIPHER_SERVER_PREFERENCE | SSL_OP_NO_COMPRESSION);
    SSL_CTX_set_mode(ctx, SSL_MODE_AUTO_RETRY);
    if (!certfile.empty() || !keyfile.empty()) loadCtxCertKey(ctx, certfile, keyfile, password);
    loadCtxCa(ctx, caFile);
    int mode = server ? (verifyPeer ? (SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT) : SSL_VERIFY_NONE)
                      : (verifyPeer ? SSL_VERIFY_PEER : SSL_VERIFY_NONE);
    SSL_CTX_set_verify(ctx, mode, nullptr);
    h->alpnWire = makeAlpnWire(alpn);
    if (!h->alpnWire.empty()) {
        if (server) {
            SSL_CTX_set_alpn_select_cb(ctx, serverAlpnSelectCb, &h->alpnWire);
        } else {
            SSL_CTX_set_alpn_protos(ctx, h->alpnWire.data(), (unsigned int)h->alpnWire.size());
        }
    }
    return h;
}

// 在已连接的 fd 上执行 TLS 握手并返回 StreamHandle（内部会 poll 处理非阻塞）
inline std::shared_ptr<StreamHandle> wrapTlsFd(std::shared_ptr<TlsCtxHandle> tctx, int fd, bool server,
                                              const std::string& sni, int timeoutMs, bool ownFd = true,
                                              SSL_SESSION* reuseSession = nullptr, const std::string& alpn = "") {
    if (!tctx || !tctx->ctx) fail("ValueError", "无效的 TLS ctx");
    ERR_clear_error();
    SSL* ssl = SSL_new(tctx->ctx);
    if (!ssl) failSsl("SSL_new");
    if (SSL_set_fd(ssl, fd) != 1) { SSL_free(ssl); failSsl("SSL_set_fd"); }
    if (server) SSL_set_accept_state(ssl);
    else SSL_set_connect_state(ssl);
    if (!sni.empty()) {
        if (!server) SSL_set_tlsext_host_name(ssl, sni.c_str());
        setVerifyHost(ssl, sni);
    }
    if (!alpn.empty() && !server) {
        std::vector<unsigned char> wire = makeAlpnWire(alpn);
        if (!wire.empty()) SSL_set_alpn_protos(ssl, wire.data(), (unsigned int)wire.size());
    }
    if (reuseSession) SSL_set_session(ssl, reuseSession);

    auto s = std::make_shared<StreamHandle>();
    s->fd = fd;
    s->ownFd = ownFd;
    setNonblockFd(fd, true);
    s->ssl = ssl;
    s->tlsCtx = tctx;

    int64_t t0 = nowMs();
    for (;;) {
        ERR_clear_error();
        int r = SSL_do_handshake(ssl);
        if (r == 1) break;
        int err = SSL_get_error(ssl, r);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            int re = waitFdEvents(fd, (err == SSL_ERROR_WANT_READ) ? POLLIN : POLLOUT, remainMs(t0, timeoutMs));
            if (re == 0) fail("OSError", "TLS handshake 超时");
            continue;
        }
        long vrc = SSL_get_verify_result(ssl);
        fail("OSError", drainSslErrors("TLS handshake failed") + " (verify=" + std::to_string(vrc) +
                        ":" + std::string(X509_verify_cert_error_string(vrc)) + ")");
    }
    return s;
}

// 把已有明文 Stream 升级为 TLS Stream：转移 fd 所有权并搬运预读缓冲（要求无未消费预读）
inline std::shared_ptr<StreamHandle> upgradePlainStreamToTls(std::shared_ptr<StreamHandle> oldS, int timeoutMs,
                                                             const std::string& servername, SSL_SESSION* reuseSession = nullptr) {
    if (!oldS || oldS->isTls()) fail("ValueError", "目标流不是明文流或无效");
    if (!oldS->inBuf.empty()) fail("OSError", "升级 TLS 前存在未消费的应用层数据");
    int fd = oldS->detachFd();
    if (fd < 0) fail("OSError", "stream 已关闭");
    try {
        auto ns = wrapTlsFd(oldS->tlsCtx, fd, false, servername, timeoutMs, true, reuseSession);
        return ns;
    } catch (...) {
        close(fd);
        throw;
    }
}

// 创建并挂表 Stream，返回句柄 id
inline int64_t addStreamHandle(const std::shared_ptr<StreamHandle>& s) { return g_streamTable.add(s); }

// TCP 连接 + 可选 TLS 的高层 C++ 工具（供 FTP/HTTP/WS 内部复用）
inline std::shared_ptr<StreamHandle> connectStreamInternal(const std::string& host, int port, int timeoutMs, bool tls,
                                                           const std::string& servername = "", const std::string& caFile = "",
                                                           bool verify = true, const std::string& alpn = "") {
    int fd = tcpConnectFd(host, port, timeoutMs, AF_UNSPEC, false);
    if (!tls) return makePlainStream(fd, true);
    try {
        auto tc = makeTlsCtxInternal(false, "", "", caFile, verify, "");
        return wrapTlsFd(tc, fd, false, servername.empty() ? host : servername, timeoutMs, true, nullptr, alpn);
    } catch (...) {
        close(fd);
        throw;
    }
}

} // namespace sk
