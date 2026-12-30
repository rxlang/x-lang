// api_net.hpp - socket 底层/TCP/Stream/TLS/HTTP/网络定位 导出函数（供 socket.cpp include）
#pragma once
#include "http_ftp.hpp"

namespace sk {

// 单个地址结构 -> dict
inline LaxValue* makeSockAddrDict(const struct sockaddr_storage& ss, socklen_t slen) {
    DictB d;
    d.setI("family", (int64_t)ss.ss_family);
    if (ss.ss_family == AF_UNIX) {
        auto* su = (const struct sockaddr_un*)&ss;
        d.setS("path", su->sun_path);
        d.setS("host", "");
        d.setI("port", 0);
        return d.raw();
    }
    int port = 0;
    std::string host = formatHostPort((const_cast<struct sockaddr*>((const struct sockaddr*)&ss)), slen, &port);
    d.setS("host", host);
    d.setI("port", port);
    return d.raw();
}

inline int acceptCommon(int listenFd, int timeoutMs, sockaddr_storage& ss, socklen_t& slen) {
    memset(&ss, 0, sizeof ss);
    slen = sizeof ss;
    int64_t t0 = nowMs();
    for (;;) {
        int re = waitFdEvents(listenFd, POLLIN, remainMs(t0, timeoutMs));
        if (re == 0) return -2;
        if (re & POLLNVAL) fail("OSError", "accept 监听 fd 无效");
        int afd = ::accept(listenFd, (struct sockaddr*)&ss, &slen);
        if (afd >= 0) { setCloexecFd(afd); return afd; }
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
            if (timeoutMs >= 0 && nowMs() - t0 >= timeoutMs) return -2;
            continue;
        }
        failOSError("accept");
    }
}

XW_FN(fn_get_const)
    need(argc, 1, "get_const");
    std::string k = toStr(args[0]);
    static const std::unordered_map<std::string, int64_t> m = {
        {"AF_INET", AF_INET}, {"AF_INET6", AF_INET6}, {"AF_UNIX", AF_UNIX}, {"AF_UNSPEC", AF_UNSPEC},
        {"SOCK_STREAM", SOCK_STREAM}, {"SOCK_DGRAM", SOCK_DGRAM}, {"SOCK_RAW", SOCK_RAW},
        {"SOCK_NONBLOCK", SOCK_NONBLOCK},
        {"SOL_SOCKET", SOL_SOCKET}, {"SO_REUSEADDR", SO_REUSEADDR},
#ifdef SO_REUSEPORT
        {"SO_REUSEPORT", SO_REUSEPORT},
#endif
        {"SO_KEEPALIVE", SO_KEEPALIVE}, {"SO_BROADCAST", SO_BROADCAST},
        {"SO_RCVBUF", SO_RCVBUF}, {"SO_SNDBUF", SO_SNDBUF},
        {"SO_RCVLOWAT", SO_RCVLOWAT}, {"SO_SNDLOWAT", SO_SNDLOWAT},
        {"SO_ERROR", SO_ERROR}, {"SO_TYPE", SO_TYPE},
        {"SO_RCVTIMEO", SO_RCVTIMEO}, {"SO_SNDTIMEO", SO_SNDTIMEO}, {"SO_LINGER", SO_LINGER},
        {"TCP_NODELAY", TCP_NODELAY}, {"TCP_MAXSEG", TCP_MAXSEG},
#ifdef TCP_KEEPIDLE
        {"TCP_KEEPIDLE", TCP_KEEPIDLE},
#endif
#ifdef TCP_KEEPINTVL
        {"TCP_KEEPINTVL", TCP_KEEPINTVL},
#endif
#ifdef TCP_KEEPCNT
        {"TCP_KEEPCNT", TCP_KEEPCNT},
#endif
        {"IPPROTO_IP", IPPROTO_IP}, {"IPPROTO_TCP", IPPROTO_TCP}, {"IPPROTO_UDP", IPPROTO_UDP},
        {"IPPROTO_IPV6", IPPROTO_IPV6},
        {"IP_ADD_MEMBERSHIP", IP_ADD_MEMBERSHIP}, {"IP_DROP_MEMBERSHIP", IP_DROP_MEMBERSHIP},
        {"IP_MULTICAST_TTL", IP_MULTICAST_TTL}, {"IP_MULTICAST_LOOP", IP_MULTICAST_LOOP},
#ifdef IPV6_ADD_MEMBERSHIP
        {"IPV6_ADD_MEMBERSHIP", IPV6_ADD_MEMBERSHIP}, {"IPV6_DROP_MEMBERSHIP", IPV6_DROP_MEMBERSHIP},
#endif
        {"SHUT_RD", SHUT_RD}, {"SHUT_WR", SHUT_WR}, {"SHUT_RDWR", SHUT_RDWR},
        {"MSG_NOSIGNAL", MSG_NOSIGNAL}, {"MSG_DONTWAIT", MSG_DONTWAIT}, {"MSG_PEEK", MSG_PEEK},
        {"POLLIN", POLLIN}, {"POLLOUT", POLLOUT}, {"POLLPRI", POLLPRI},
        {"POLLERR", POLLERR}, {"POLLHUP", POLLHUP}, {"POLLNVAL", POLLNVAL},
        {"EPOLLIN", EPOLLIN}, {"EPOLLOUT", EPOLLOUT},
        {"EPOLL_CTL_ADD", EPOLL_CTL_ADD}, {"EPOLL_CTL_MOD", EPOLL_CTL_MOD}, {"EPOLL_CTL_DEL", EPOLL_CTL_DEL},
        {"F_GETFL", F_GETFL}, {"F_SETFL", F_SETFL}, {"F_GETFD", F_GETFD}, {"F_SETFD", F_SETFD},
        {"O_NONBLOCK", O_NONBLOCK}, {"O_CLOEXEC", O_CLOEXEC},
        {"INET_ADDRSTRLEN", INET_ADDRSTRLEN}, {"INET6_ADDRSTRLEN", INET6_ADDRSTRLEN},
        {"AI_PASSIVE", AI_PASSIVE}, {"AI_CANONNAME", AI_CANONNAME}, {"AI_NUMERICHOST", AI_NUMERICHOST},
        {"SSL_VERIFY_NONE", SSL_VERIFY_NONE}, {"SSL_VERIFY_PEER", SSL_VERIFY_PEER},
        {"SSL_VERIFY_FAIL_IF_NO_PEER_CERT", SSL_VERIFY_FAIL_IF_NO_PEER_CERT},
        {"WS_OP_CONT", 0}, {"WS_OP_TEXT", 1}, {"WS_OP_BIN", 2},
        {"WS_OP_CLOSE", 8}, {"WS_OP_PING", 9}, {"WS_OP_PONG", 10},
        {"WS_STATE_OPEN", 1}, {"WS_STATE_CLOSING", 2}, {"WS_STATE_CLOSED", 3},
        {"WS_MAXMSG", 1048576},
    };
    auto it = m.find(k);
    if (it != m.end()) return retInt(it->second);
    fail("KeyError", "未知 socket 常量: " + k);
XW_END

XW_FN(fn_version)
    return retStr("0.1.0");
XW_END

XW_FN(fn_socket_create)
    int family = (int)optInt(args, argc, 0, AF_INET);
    int type = (int)optInt(args, argc, 1, SOCK_STREAM);
    int proto = (int)optInt(args, argc, 2, 0);
    bool nb = optBool(args, argc, 3, false);
    int fd = ::socket(family, type, proto);
    if (fd < 0) failOSError("socket");
    setCloexecFd(fd);
    if (nb) setNonblockFd(fd, true);
    return retInt(fd);
XW_END

XW_FN(fn_bind)
    need(argc, 2, "bind");
    int fd = (int)toInt(args[0]);
    std::string host = toStr(args[1]);
    int port = (int)optInt(args, argc, 2, 0);
    struct sockaddr_storage ss{};
    socklen_t slen = 0;
    if (!fillSockAddr(host, port, AF_UNSPEC, ss, slen)) fail("OSError", "无法解析绑定地址: " + host);
    if (::bind(fd, (struct sockaddr*)&ss, slen) < 0) failOSError("bind " + host);
    return retBool(true);
XW_END

XW_FN(fn_listen)
    need(argc, 1, "listen");
    int fd = (int)toInt(args[0]);
    int backlog = (int)optInt(args, argc, 1, 128);
    if (::listen(fd, backlog) < 0) failOSError("listen");
    return retBool(true);
XW_END

XW_FN(fn_accept)
    need(argc, 1, "accept");
    int fd = (int)toInt(args[0]);
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    sockaddr_storage ss{}; socklen_t slen = sizeof ss;
    int afd = acceptCommon(fd, timeoutMs, ss, slen);
    if (afd == -2) return nullptr;
    struct Guard { int fd; ~Guard() { if (fd >= 0) close(fd); } } guard{afd};
    DictB d;
    d.setI("fd", afd);
    d.setI("family", (int64_t)ss.ss_family);
    if (ss.ss_family == AF_UNIX) {
        auto* su = (struct sockaddr_un*)&ss;
        d.setS("path", su->sun_path);
        d.setS("host", "");
        d.setI("port", 0);
    } else {
        int port = 0;
        std::string host = formatHostPort((struct sockaddr*)&ss, slen, &port);
        d.setS("host", host);
        d.setI("port", port);
    }
    guard.fd = -1;
    return d.raw();
XW_END

XW_FN(fn_accept_fd)
    need(argc, 1, "accept_fd");
    sockaddr_storage ss{}; socklen_t slen = sizeof ss;
    int afd = acceptCommon((int)toInt(args[0]), (int)optInt(args, argc, 1, -1), ss, slen);
    if (afd == -2) return nullptr;
    return retInt(afd);
XW_END

XW_FN(fn_connect)
    need(argc, 3, "connect");
    int fd = (int)toInt(args[0]);
    std::string host = toStr(args[1]);
    int port = (int)optInt(args, argc, 2, 0);
    int timeoutMs = (int)optInt(args, argc, 3, 10000);
    struct sockaddr_storage ss{}; socklen_t slen = 0;
    if (!fillSockAddr(host, port, AF_UNSPEC, ss, slen)) fail("OSError", "无法解析连接地址: " + host);
    connectAddrTimeout(fd, (struct sockaddr*)&ss, slen, timeoutMs);
    return retBool(true);
XW_END

XW_FN(fn_send)
    need(argc, 2, "send");
    int fd = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    int flags = (int)optInt(args, argc, 2, 0);
    int timeoutMs = (int)optInt(args, argc, 3, -1);
    int64_t t0 = nowMs();
    for (;;) {
        int re = waitFdEvents(fd, POLLOUT, remainMs(t0, timeoutMs));
        if (re == 0) fail("OSError", "send 超时");
        ssize_t r = ::send(fd, data.data(), data.size(), flags | MSG_NOSIGNAL | MSG_DONTWAIT);
        if (r >= 0) return retInt((int64_t)r);
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int re = waitFdEvents(fd, POLLOUT, remainMs(t0, timeoutMs));
            if (re == 0) fail("OSError", "send 超时");
            continue;
        }
        failOSError("send");
    }
XW_END

XW_FN(fn_send_all)
    need(argc, 2, "send_all");
    int fd = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    int64_t t0 = nowMs();
    size_t off = 0;
    while (off < data.size()) {
        int re = waitFdEvents(fd, POLLOUT, remainMs(t0, timeoutMs));
        if (re == 0) fail("OSError", "send_all 超时");
        ssize_t r = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (r > 0) { off += (size_t)r; continue; }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int re = waitFdEvents(fd, POLLOUT, remainMs(t0, timeoutMs));
            if (re == 0) fail("OSError", "send_all 超时");
            continue;
        }
        failOSError("send_all");
    }
    return retInt((int64_t)off);
XW_END

XW_FN(fn_recv)
    need(argc, 1, "recv");
    int fd = (int)toInt(args[0]);
    size_t maxn = (size_t)optInt(args, argc, 1, 4096);
    if (maxn == 0) return retBytes(nullptr, 0);
    if (maxn > 64 * 1024 * 1024) maxn = 64 * 1024 * 1024;
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    int64_t t0 = nowMs();
    std::vector<char> buf(maxn);
    for (;;) {
        int re = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
        if (re == 0) return nullptr;
        ssize_t r = ::recv(fd, buf.data(), maxn, MSG_DONTWAIT);
        if (r > 0) return retBytes(buf.data(), (size_t)r);
        if (r == 0) return retBytes(nullptr, 0);
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int re = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
            if (re == 0) return nullptr;
            continue;
        }
        failOSError("recv");
    }
XW_END

XW_FN(fn_recv_exact)
    need(argc, 2, "recv_exact");
    int fd = (int)toInt(args[0]);
    size_t n = (size_t)toInt(args[1]);
    if (n > 256u * 1024 * 1024) fail("ValueError", "recv_exact 单次长度超过上限");
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    std::string out;
    out.reserve(n);
    char buf[32768];
    int64_t t0 = nowMs();
    while (out.size() < n) {
        size_t want = std::min(sizeof buf, n - out.size());
        int re = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
        if (re == 0) fail("OSError", "recv_exact 超时（已收 " + std::to_string(out.size()) + "/" + std::to_string(n) + " 字节）");
        ssize_t r = ::recv(fd, buf, want, MSG_DONTWAIT);
        if (r > 0) { out.append(buf, (size_t)r); continue; }
        if (r == 0) fail("OSError", "recv_exact 对端提前关闭连接");
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int re = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
            if (re == 0) fail("OSError", "recv_exact 超时（已收 " + std::to_string(out.size()) + "/" + std::to_string(n) + " 字节）");
            continue;
        }
        failOSError("recv_exact");
    }
    return retBytes(out);
XW_END

XW_FN(fn_recv_line)
    need(argc, 1, "recv_line");
    int fd = (int)toInt(args[0]);
    size_t maxLen = (size_t)optInt(args, argc, 1, 65536);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    // 用 MSG_PEEK 单字节探测再消费，跨调用不会丢预读缓冲
    std::string line;
    int64_t t0 = nowMs();
    while (line.size() < maxLen) {
        char c = 0;
        int re0 = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
        if (re0 == 0) return line.empty() ? nullptr : retStr(line);
        ssize_t r = ::recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
        if (r == 0) break; // EOF
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                int re = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
                if (re == 0) return line.empty() ? nullptr : retStr(line);
                continue;
            }
            failOSError("recv_line");
        }
        ssize_t consumed = ::recv(fd, &c, 1, MSG_DONTWAIT);
        if (consumed != 1) break;
        if (c == '\n') {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return retStr(line);
        }
        line.push_back(c);
    }
    return line.empty() ? nullptr : retStr(line);
XW_END

XW_FN(fn_sendto)
    need(argc, 4, "sendto");
    int fd = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    std::string host = toStr(args[2]);
    int port = (int)optInt(args, argc, 3, 0);
    int flags = (int)optInt(args, argc, 4, 0);
    int timeoutMs = (int)optInt(args, argc, 5, 5000);
    struct sockaddr_storage ss{}; socklen_t slen = 0;
    if (!fillSockAddr(host, port, AF_UNSPEC, ss, slen)) fail("OSError", "sendto 地址解析失败: " + host);
    int re = waitFdEvents(fd, POLLOUT, timeoutMs);
    if (timeoutMs > 0 && re == 0) fail("OSError", "sendto 超时");
    ssize_t r = ::sendto(fd, data.data(), data.size(), flags | MSG_NOSIGNAL, (struct sockaddr*)&ss, slen);
    if (r < 0) failOSError("sendto");
    return retInt((int64_t)r);
XW_END

XW_FN(fn_recvfrom)
    need(argc, 1, "recvfrom");
    int fd = (int)toInt(args[0]);
    size_t maxn = (size_t)optInt(args, argc, 1, 65535);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    if (maxn == 0 || maxn > 64 * 1024 * 1024) maxn = 65535;
    int64_t t0 = nowMs();
    std::vector<char> buf(maxn);
    for (;;) {
        int re0 = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
        if (re0 == 0) return nullptr;
        sockaddr_storage ss{}; socklen_t slen = sizeof ss;
        ssize_t r = ::recvfrom(fd, buf.data(), maxn, MSG_DONTWAIT, (struct sockaddr*)&ss, &slen);
        if (r >= 0) {
            int port = 0;
            std::string host = (ss.ss_family == AF_UNIX) ? "" : formatHostPort((struct sockaddr*)&ss, slen, &port);
            DictB d;
            d.setBytes("data", buf.data(), (size_t)r);
            d.setS("host", host);
            d.setI("port", port);
            return d.raw();
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int re = waitFdEvents(fd, POLLIN, remainMs(t0, timeoutMs));
            if (re == 0) return nullptr;
            continue;
        }
        failOSError("recvfrom");
    }
XW_END

XW_FN(fn_udp_socket)
    std::string host = optStr(args, argc, 0, "");
    int port = (int)optInt(args, argc, 1, 0);
    bool bcast = optBool(args, argc, 2, false);
    bool ipv6 = optBool(args, argc, 3, false);
    bool nb = optBool(args, argc, 4, false);
    int family = ipv6 ? AF_INET6 : AF_INET;
    int fd = ::socket(family, SOCK_DGRAM, 0);
    if (fd < 0) failOSError("udp socket");
    setCloexecFd(fd);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bcast) setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    if (nb) setNonblockFd(fd, true);
    struct sockaddr_storage ss{}; socklen_t slen = 0;
    std::string bindHost = host;
    if (bindHost.empty()) bindHost = ipv6 ? "::" : "0.0.0.0";
    if (!fillSockAddr(bindHost, port, family, ss, slen)) { close(fd); fail("OSError", "UDP 地址解析失败"); }
    if (::bind(fd, (struct sockaddr*)&ss, slen) < 0) {
        int e = errno; close(fd); failOSError("UDP bind", e);
    }
    return retInt(fd);
XW_END

static bool setMulticast(int fd, const std::string& group, const std::string& iface, bool join) {
    unsigned char ipb[16];
    if (inet_pton(AF_INET, group.c_str(), ipb) == 1) {
        struct ip_mreq mreq{};
        memcpy(&mreq.imr_multiaddr, ipb, 4);
        mreq.imr_interface.s_addr = iface.empty() ? INADDR_ANY : 0;
        if (!iface.empty()) {
            if (inet_pton(AF_INET, iface.c_str(), &mreq.imr_interface) != 1) {
                // iface 也可能是网卡名 -> 取索引或保持 INADDR_ANY
                mreq.imr_interface.s_addr = htonl(if_nametoindex(iface.c_str()));
            }
        }
        int opt = join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP;
        if (setsockopt(fd, IPPROTO_IP, opt, &mreq, sizeof mreq) < 0) failOSError("setsockopt IP_ADD/DROP_MEMBERSHIP");
        return true;
    }
    if (inet_pton(AF_INET6, group.c_str(), ipb) == 1) {
#ifdef IPV6_ADD_MEMBERSHIP
        struct ipv6_mreq m6{};
        memcpy(&m6.ipv6mr_multiaddr, ipb, 16);
        m6.ipv6mr_interface = iface.empty() ? 0 : if_nametoindex(iface.c_str());
        int opt = join ? IPV6_ADD_MEMBERSHIP : IPV6_DROP_MEMBERSHIP;
        if (setsockopt(fd, IPPROTO_IPV6, opt, &m6, sizeof m6) < 0) failOSError("setsockopt IPV6_ADD/DROP_MEMBERSHIP");
        return true;
#else
        fail("ValueError", "当前平台不支持 IPv6 组播");
#endif
    }
    fail("ValueError", "非法组播地址: " + group);
}

XW_FN(fn_udp_multicast_join)
    need(argc, 2, "udp_multicast_join");
    return retBool(setMulticast((int)toInt(args[0]), toStr(args[1]), optStr(args, argc, 2, ""), true));
XW_END

XW_FN(fn_udp_multicast_leave)
    need(argc, 2, "udp_multicast_leave");
    return retBool(setMulticast((int)toInt(args[0]), toStr(args[1]), optStr(args, argc, 2, ""), false));
XW_END

XW_FN(fn_shutdown)
    need(argc, 1, "shutdown");
    int fd = (int)toInt(args[0]);
    int how = (int)optInt(args, argc, 1, SHUT_RDWR);
    if (::shutdown(fd, how) < 0) failOSError("shutdown");
    return retBool(true);
XW_END

XW_FN(fn_close)
    need(argc, 1, "close");
    int fd = (int)toInt(args[0]);
    if (fd < 0) return retBool(false);
    int rc = close(fd);
    return retBool(rc == 0);
XW_END

XW_FN(fn_socket_pair)
    int family = (int)optInt(args, argc, 0, AF_UNIX);
    int type = (int)optInt(args, argc, 1, SOCK_STREAM);
    int proto = (int)optInt(args, argc, 2, 0);
    int sv[2] = {-1, -1};
    if (::socketpair(family, type, proto, sv) < 0) failOSError("socketpair");
    setCloexecFd(sv[0]); setCloexecFd(sv[1]);
    ListB lb;
    lb.addI(sv[0]); lb.addI(sv[1]);
    return lb.raw();
XW_END

XW_FN(fn_setsockopt)
    need(argc, 4, "setsockopt");
    int fd = (int)toInt(args[0]);
    int level = (int)toInt(args[1]);
    int opt = (int)toInt(args[2]);
    int rc = 0;
    if (isBytesVal(args[3]) || lax_is_string(args[3])) {
        std::string b = toBytes(args[3]);
        rc = setsockopt(fd, level, opt, b.data(), (socklen_t)b.size());
    } else {
        int v = (int)toInt(args[3]);
        rc = setsockopt(fd, level, opt, &v, sizeof v);
    }
    if (rc < 0) failOSError("setsockopt");
    return retBool(true);
XW_END

XW_FN(fn_getsockopt)
    need(argc, 3, "getsockopt");
    int fd = (int)toInt(args[0]);
    int level = (int)toInt(args[1]);
    int opt = (int)toInt(args[2]);
    int buflen = (int)optInt(args, argc, 3, 4);
    if (buflen < 4) buflen = 4;
    if (buflen > 65536) buflen = 65536;
    std::vector<uint8_t> buf((size_t)buflen, 0);
    socklen_t len = (socklen_t)buflen;
    if (getsockopt(fd, level, opt, buf.data(), &len) < 0) failOSError("getsockopt");
    if (buflen == 4) {
        int v = 0;
        memcpy(&v, buf.data(), sizeof v < len ? sizeof v : len);
        return retInt(v);
    }
    return retBytes(buf.data(), len);
XW_END

XW_FN(fn_getsockname)
    need(argc, 1, "getsockname");
    sockaddr_storage ss{}; socklen_t sl = sizeof ss;
    if (::getsockname((int)toInt(args[0]), (struct sockaddr*)&ss, &sl) < 0) failOSError("getsockname");
    return makeSockAddrDict(ss, sl);
XW_END

XW_FN(fn_getpeername)
    need(argc, 1, "getpeername");
    sockaddr_storage ss{}; socklen_t sl = sizeof ss;
    if (getpeername((int)toInt(args[0]), (struct sockaddr*)&ss, &sl) < 0) failOSError("getpeername");
    return makeSockAddrDict(ss, sl);
XW_END

XW_FN(fn_set_nonblock)
    need(argc, 1, "set_nonblock");
    setNonblockFd((int)toInt(args[0]), optBool(args, argc, 1, true));
    return retBool(true);
XW_END

XW_FN(fn_fcntl)
    need(argc, 2, "fcntl");
    int fd = (int)toInt(args[0]);
    int cmd = (int)toInt(args[1]);
    int arg = (int)optInt(args, argc, 2, 0);
    int r = fcntl(fd, cmd, arg);
    if (r < 0) failOSError("fcntl");
    return retInt(r);
XW_END

XW_FN(fn_poll)
    need(argc, 1, "poll");
    if (!isList(args[0])) fail("TypeError", "poll 第一个参数应为 [fd] 或 [[fd, events], ...]");
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    int n = lax_list_len(args[0]);
    std::vector<struct pollfd> pfds((size_t)n);
    for (int i = 0; i < n; i++) {
        LaxValue* it = lax_list_get(args[0], i);
        pfds[i].events = POLLIN;
        pfds[i].revents = 0;
        if (it && isList(it)) {
            LaxValue* f0 = lax_list_get(it, 0);
            LaxValue* f1 = lax_list_len(it) > 1 ? lax_list_get(it, 1) : nullptr;
            pfds[i].fd = (int)(f0 ? toInt(f0) : -1);
            if (f1) { pfds[i].events = (short)toInt(f1); lax_value_release(f1); }
            if (f0) lax_value_release(f0);
        } else {
            pfds[i].fd = (int)(it ? toInt(it) : -1);
        }
        if (it) lax_value_release(it);
    }
    int rc = ::poll(pfds.data(), (nfds_t)n, timeoutMs);
    if (rc < 0 && errno != EINTR) failOSError("poll");
    ListB out;
    for (int i = 0; i < n; i++) {
        if (pfds[i].revents != 0) {
            ListB pair;
            pair.addI(pfds[i].fd);
            pair.addI(pfds[i].revents);
            out.add(pair.raw());
        }
    }
    return out.raw();
XW_END

XW_FN(fn_epoll_create)
    int efd = epoll_create1(EPOLL_CLOEXEC);
    if (efd < 0) failOSError("epoll_create1");
    return retInt(efd);
XW_END

XW_FN(fn_epoll_ctl)
    need(argc, 3, "epoll_ctl");
    int epfd = (int)toInt(args[0]);
    int op = 0;
    if (lax_is_string(args[1])) {
        std::string s = toStr(args[1]);
        if (s == "add") op = EPOLL_CTL_ADD;
        else if (s == "mod") op = EPOLL_CTL_MOD;
        else if (s == "del") op = EPOLL_CTL_DEL;
        else fail("ValueError", "epoll op 应为 add/mod/del");
    } else op = (int)toInt(args[1]);
    int fd = (int)toInt(args[2]);
    uint32_t events = (uint32_t)optInt(args, argc, 3, EPOLLIN);
    struct epoll_event ev{};
    ev.events = events;
    ev.data.fd = fd;
    if (epoll_ctl(epfd, op, fd, op == EPOLL_CTL_DEL ? nullptr : &ev) < 0) failOSError("epoll_ctl");
    return retBool(true);
XW_END

XW_FN(fn_epoll_wait)
    need(argc, 1, "epoll_wait");
    int epfd = (int)toInt(args[0]);
    int maxev = (int)optInt(args, argc, 1, 64);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    if (maxev < 1) maxev = 1;
    if (maxev > 65536) maxev = 65536;
    std::vector<struct epoll_event> evs((size_t)maxev);
    int n = epoll_wait(epfd, evs.data(), maxev, timeoutMs);
    if (n < 0) {
        if (errno == EINTR) return lax_value_list();
        failOSError("epoll_wait");
    }
    ListB out;
    for (int i = 0; i < n; i++) {
        ListB pair;
        pair.addI(evs[i].data.fd);
        pair.addI(evs[i].events);
        out.add(pair.raw());
    }
    return out.raw();
XW_END

XW_FN(fn_inet_pton)
    need(argc, 2, "inet_pton");
    int family = (int)toInt(args[0]);
    std::string ip = toStr(args[1]);
    uint8_t buf[16] = {0};
    int r = inet_pton(family, ip.c_str(), buf);
    if (r != 1) fail("ValueError", "非法 IP 地址: " + ip);
    return retBytes(buf, family == AF_INET6 ? 16 : 4);
XW_END

XW_FN(fn_inet_ntop)
    need(argc, 2, "inet_ntop");
    int family = (int)toInt(args[0]);
    std::string b = toBytes(args[1]);
    char out[INET6_ADDRSTRLEN] = {0};
    if (!inet_ntop(family, b.data(), out, sizeof out)) failOSError("inet_ntop");
    return retStr(out);
XW_END

XW_FN(fn_resolve)
    need(argc, 1, "resolve");
    std::string host = toStr(args[0]);
    int port = (int)optInt(args, argc, 1, 0);
    int family = (int)optInt(args, argc, 2, AF_UNSPEC);
    int socktype = (int)optInt(args, argc, 3, 0);
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = family;
    hints.ai_socktype = socktype;
    int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res);
    if (rc != 0) fail("OSError", "resolve 失败: " + std::string(gai_strerror(rc)));
    ListB out;
    std::set<std::string> seen;
    for (auto* it = res; it; it = it->ai_next) {
        int portOut = 0;
        std::string h = formatHostPort(it->ai_addr, (socklen_t)it->ai_addrlen, &portOut);
        std::string key = h + ":" + std::to_string(portOut) + ":" + std::to_string(it->ai_socktype);
        if (!seen.insert(key).second) continue;
        DictB d;
        d.setS("host", h);
        d.setI("port", portOut);
        d.setI("family", it->ai_family);
        d.setI("socktype", it->ai_socktype);
        d.setI("protocol", it->ai_protocol);
        out.add(d.raw());
    }
    freeaddrinfo(res);
    return out.raw();
XW_END

// ---------------- TCP 封装与客户/服务端助手 ----------------
XW_FN(fn_tcp_server)
    std::string host = optStr(args, argc, 0, "0.0.0.0");
    int port = (int)optInt(args, argc, 1, 0);
    int backlog = (int)optInt(args, argc, 2, 128);
    bool reuse = optBool(args, argc, 3, true);
    bool nb = optBool(args, argc, 4, false);
    struct addrinfo hints{}, *res = nullptr, *it = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    std::string ps = std::to_string(port);
    int gai = getaddrinfo(host.empty() ? nullptr : host.c_str(), ps.c_str(), &hints, &res);
    if (gai != 0) fail("OSError", "tcp_server 地址解析失败: " + std::string(gai_strerror(gai)));
    int fd = -1, err = EADDRINUSE;
    for (it = res; it; it = it->ai_next) {
        fd = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0) { err = errno; continue; }
        setCloexecFd(fd);
        if (reuse) { int one = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); }
        if (nb) setNonblockFd(fd, true);
        if (::bind(fd, it->ai_addr, it->ai_addrlen) == 0 && ::listen(fd, backlog) == 0) break;
        err = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) failOSError("tcp_server bind/listen", err);
    return retInt(fd);
XW_END

XW_FN(fn_tcp_connect)
    need(argc, 2, "tcp_connect");
    return retInt(tcpConnectFd(toStr(args[0]), (int)toInt(args[1]), (int)optInt(args, argc, 2, 10000),
                               AF_UNSPEC, optBool(args, argc, 3, true)));
XW_END

XW_FN(fn_tcp_serve)
    // tcp_serve(listen_fd, callback, max_conn=-1, timeout_ms=-1, close_each=true)
    // 在当前调用期间借用 callback 反复调用；callback(conn_fd, peer_dict) 返回 false 可提前终止。
    need(argc, 2, "tcp_serve");
    int lfd = (int)toInt(args[0]);
    int maxConn = (int)optInt(args, argc, 2, -1);
    int timeoutMs = (int)optInt(args, argc, 3, -1);
    bool closeEach = optBool(args, argc, 4, true);
    int count = 0;
    for (;;) {
        sockaddr_storage ss{}; socklen_t slen = sizeof ss;
        int afd = acceptCommon(lfd, timeoutMs, ss, slen);
        if (afd == -2) break; // 空闲超时或达到退出条件
        DictB pd;
        pd.setI("fd", afd);
        int pport = 0;
        std::string phost = (ss.ss_family == AF_UNIX) ? "" : formatHostPort((struct sockaddr*)&ss, slen, &pport);
        pd.setS("host", phost);
        pd.setI("port", pport);
        LaxValue* p0 = lax_value_int(afd);
        LaxValue* p1 = pd.raw();
        LaxValue* pargs[2] = {p0, p1};
        const char* err = nullptr;
        LaxValue* r = lax_call(vm, args[1], pargs, 2, &err);
        lax_value_release(p0);
        lax_value_release(p1);
        bool cbErr = (!r && err && *err);
        std::string cbMsg = cbErr ? err : "";
        bool stopFlag = false;
        if (r) {
            stopFlag = lax_is_bool(r) && !lax_value_truthy(r);
            lax_value_release(r);
        }
        if (closeEach) close(afd);
        count++;
        if (cbErr) fail("RuntimeError", "tcp_serve callback 异常: " + cbMsg);
        if (stopFlag) break;
        if (maxConn > 0 && count >= maxConn) break;
    }
    return retInt(count);
XW_END

// ---------------- Stream / TLS ----------------
XW_FN(fn_stream_wrap)
    need(argc, 1, "stream_wrap");
    int fd = (int)toInt(args[0]);
    bool own = optBool(args, argc, 1, true);
    return retInt(addStreamHandle(makePlainStream(fd, own)));
XW_END

XW_FN(fn_tls_ctx_new)
    bool server = optBool(args, argc, 0, false);
    std::string cert = optStr(args, argc, 1, "");
    std::string key = optStr(args, argc, 2, "");
    std::string ca = optStr(args, argc, 3, "");
    bool verifyPeer = optBool(args, argc, 4, false);
    std::string alpn = optStr(args, argc, 5, "");
    std::string pass = optStr(args, argc, 6, "");
    auto tc = makeTlsCtxInternal(server, cert, key, ca, verifyPeer, alpn, pass);
    return retInt(g_tlsCtxTable.add(tc));
XW_END

XW_FN(fn_tls_ctx_close)
    need(argc, 1, "tls_ctx_close");
    return retBool(g_tlsCtxTable.remove(toInt(args[0])));
XW_END

XW_FN(fn_tls_stream_from_fd)
    // tls_stream_from_fd(ctx_h, fd, server=false, sni="", timeout_ms=10000, own_fd=true)
    need(argc, 2, "tls_stream_from_fd");
    auto tc = getTlsCtx(toInt(args[0]));
    int fd = (int)toInt(args[1]);
    bool server = optBool(args, argc, 2, false);
    std::string sni = optStr(args, argc, 3, "");
    int timeoutMs = (int)optInt(args, argc, 4, 10000);
    bool ownFd = optBool(args, argc, 5, true);
    auto st = wrapTlsFd(tc, fd, server, sni, timeoutMs, ownFd);
    return retInt(addStreamHandle(st));
XW_END

XW_FN(fn_tls_stream_wrap)
    // 将明文 stream 升级为 TLS 客户端流：tls_stream_wrap(stream_h, servername="", timeout_ms=10000, verify=true, ca_file="")
    need(argc, 1, "tls_stream_wrap");
    int64_t sh = toInt(args[0]);
    auto oldS = getStream(sh);
    std::string sni = optStr(args, argc, 1, "");
    int timeoutMs = (int)optInt(args, argc, 2, 10000);
    bool verify = optBool(args, argc, 3, true);
    std::string ca = optStr(args, argc, 4, "");
    std::string host = sni.empty() ? streamPeerIp(oldS) : sni;
    auto tc = makeTlsCtxInternal(false, "", "", ca, verify, "");
    oldS->tlsCtx = tc;
    auto ns = upgradePlainStreamToTls(oldS, timeoutMs, host);
    g_streamTable.remove(sh);
    return retInt(addStreamHandle(ns));
XW_END

XW_FN(fn_tcp_connect_stream)
    // tcp_connect_stream(host, port, timeout_ms=10000, tls=false, servername="", ca_file="", verify=true, alpn="")
    need(argc, 2, "tcp_connect_stream");
    std::string host = toStr(args[0]);
    int port = (int)toInt(args[1]);
    int timeoutMs = (int)optInt(args, argc, 2, 10000);
    bool tls = optBool(args, argc, 3, false);
    std::string sni = optStr(args, argc, 4, "");
    std::string ca = optStr(args, argc, 5, "");
    bool verify = optBool(args, argc, 6, true);
    std::string alpn = optStr(args, argc, 7, "");
    auto st = connectStreamInternal(host, port, timeoutMs, tls, sni, ca, verify, alpn);
    return retInt(addStreamHandle(st));
XW_END

XW_FN(fn_stream_read)
    need(argc, 1, "stream_read");
    auto st = getStream(toInt(args[0]));
    size_t maxn = (size_t)optInt(args, argc, 1, 4096);
    if (maxn == 0) return retBytes(nullptr, 0);
    if (maxn > 64 * 1024 * 1024) maxn = 64 * 1024 * 1024;
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    std::vector<char> buf(maxn);
    int r = st->readSome(buf.data(), maxn, timeoutMs);
    if (r == 0) return nullptr;
    if (r < 0) return retBytes(nullptr, 0);
    return retBytes(buf.data(), (size_t)r);
XW_END

XW_FN(fn_stream_read_exact)
    need(argc, 2, "stream_read_exact");
    auto st = getStream(toInt(args[0]));
    size_t n = (size_t)toInt(args[1]);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    return retBytes(streamReadExactStr(st, n, timeoutMs));
XW_END

XW_FN(fn_stream_write)
    need(argc, 2, "stream_write");
    auto st = getStream(toInt(args[0]));
    std::string data = toBytes(args[1]);
    st->writeAll(data.data(), data.size(), (int)optInt(args, argc, 2, -1));
    return retInt((int64_t)data.size());
XW_END

XW_FN(fn_stream_read_line)
    need(argc, 1, "stream_read_line");
    auto st = getStream(toInt(args[0]));
    size_t maxLen = (size_t)optInt(args, argc, 1, 65536);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    auto r = st->readLine(maxLen, timeoutMs);
    if (r.status == 0) return nullptr;
    return retStr(r.line);
XW_END

XW_FN(fn_stream_fd)
    need(argc, 1, "stream_fd");
    return retInt(getStream(toInt(args[0]))->fd);
XW_END

XW_FN(fn_stream_is_tls)
    need(argc, 1, "stream_is_tls");
    return retBool(getStream(toInt(args[0]))->isTls());
XW_END

XW_FN(fn_stream_tls_info)
    need(argc, 1, "stream_tls_info");
    auto st = getStream(toInt(args[0]));
    DictB d;
    if (st->ssl) {
        const char* v = SSL_get_version(st->ssl);
        const char* c = SSL_get_cipher_name(st->ssl);
        const unsigned char* alpnData = nullptr;
        unsigned int alpnLen = 0;
        SSL_get0_alpn_selected(st->ssl, &alpnData, &alpnLen);
        d.setS("version", v ? v : "");
        d.setS("cipher", c ? c : "");
        d.setI("cipher_bits", SSL_get_cipher_bits(st->ssl, nullptr));
        d.setS("alpn", (alpnData && alpnLen) ? std::string((const char*)alpnData, alpnLen) : "");
        d.setI("verify_result", (int64_t)SSL_get_verify_result(st->ssl));
        d.setB("is_tls", true);
    } else {
        d.setS("version", "");
        d.setS("cipher", "");
        d.setI("cipher_bits", 0);
        d.setS("alpn", "");
        d.setI("verify_result", 0);
        d.setB("is_tls", false);
    }
    return d.raw();
XW_END

XW_FN(fn_stream_shutdown)
    need(argc, 1, "stream_shutdown");
    auto st = getStream(toInt(args[0]));
    int how = (int)optInt(args, argc, 1, SHUT_RDWR);
    int r = ::shutdown(st->fd, how);
    return retBool(r == 0);
XW_END

XW_FN(fn_stream_close)
    need(argc, 1, "stream_close");
    int64_t h = toInt(args[0]);
    auto st = g_streamTable.getAs<StreamHandle>(h, "stream");
    st->closeStream();
    return retBool(g_streamTable.remove(h));
XW_END

XW_FN(fn_stream_detach_fd)
    need(argc, 1, "stream_detach_fd");
    int64_t h = toInt(args[0]);
    auto st = getStream(h);
    int fd = st->detachFd();
    g_streamTable.remove(h);
    return retInt(fd);
XW_END

// ---------------- HTTP 客户端/报文工具 ----------------
XW_FN(fn_http_request)
    need(argc, 2, "http_request");
    std::string method = toStr(args[0]);
    std::string url = toStr(args[1]);
    std::vector<std::pair<std::string, std::string>> hdrs;
    collectHeaders(argc > 2 ? args[2] : nullptr, hdrs);
    std::string body = argc > 3 ? toBytes(args[3]) : "";
    int timeoutMs = (int)optInt(args, argc, 4, 10000);
    int maxRedir = (int)optInt(args, argc, 5, 5);
    bool verifyTls = optBool(args, argc, 6, true);
    std::string caFile = optStr(args, argc, 7, "");
    auto resp = httpDoRequest(method, url, hdrs, body, timeoutMs, maxRedir, verifyTls, caFile);
    DictB d;
    d.setI("status", resp.status);
    d.setS("reason", resp.reason);
    DictB hd;
    for (auto& kv : resp.headers) hd.setS(kv.first.c_str(), kv.second);
    d.set("headers", hd.raw());
    d.setBytes("body", resp.body.data(), resp.body.size());
    d.setB("ok", resp.status >= 200 && resp.status < 300);
    d.setS("url", resp.finalUrl);
    return d.raw();
XW_END

XW_FN(fn_http_parse_request)
    need(argc, 1, "http_parse_request");
    auto st = getStream(toInt(args[0]));
    int timeoutMs = (int)optInt(args, argc, 1, 10000);
    std::string head = st->readUntil("\r\n\r\n", 128 * 1024, timeoutMs);
    size_t e = head.find("\r\n");
    std::string line = head.substr(0, e);
    size_t s1 = line.find(' ');
    size_t s2 = s1 == std::string::npos ? std::string::npos : line.find(' ', s1 + 1);
    if (s1 == std::string::npos || s2 == std::string::npos) fail("ValueError", "非法 HTTP 请求行: " + line);
    std::string method = line.substr(0, s1), path = line.substr(s1 + 1, s2 - s1 - 1), ver = line.substr(s2 + 1);
    std::map<std::string, std::string> headers;
    size_t pos = e + 2;
    while (pos < head.size()) {
        size_t nl = head.find("\r\n", pos);
        size_t ln = (nl == std::string::npos) ? head.size() - pos : nl - pos;
        if (ln == 0) break;
        std::string hl = head.substr(pos, ln);
        size_t c = hl.find(':');
        if (c != std::string::npos) headers[lowerStr(trimStr(hl.substr(0, c)))] = trimStr(hl.substr(c + 1));
        if (nl == std::string::npos) break;
        pos = nl + 2;
    }
    std::string body;
    if (headers.count("content-length")) {
        size_t cl = (size_t)strtoull(headers["content-length"].c_str(), nullptr, 10);
        if (cl > 64 * 1024 * 1024) fail("ValueError", "HTTP 请求体过大");
        if (cl > 0) body = streamReadExactStr(st, cl, timeoutMs);
    }
    DictB d;
    d.setS("method", method);
    d.setS("path", path);
    d.setS("version", ver);
    DictB hd;
    for (auto& kv : headers) hd.setS(kv.first.c_str(), kv.second);
    d.set("headers", hd.raw());
    d.setBytes("body", body.data(), body.size());
    return d.raw();
XW_END

XW_FN(fn_http_response)
    int status = (int)optInt(args, argc, 0, 200);
    std::vector<std::pair<std::string, std::string>> hdrs;
    collectHeaders(argc > 1 ? args[1] : nullptr, hdrs);
    std::string body = argc > 2 ? toBytes(args[2]) : "";
    std::string reason = optStr(args, argc, 3, "");
    if (reason.empty()) {
        static const std::map<int, std::string> reasons = {
            {200, "OK"}, {201, "Created"}, {204, "No Content"}, {301, "Moved Permanently"},
            {302, "Found"}, {400, "Bad Request"}, {401, "Unauthorized"}, {403, "Forbidden"},
            {404, "Not Found"}, {405, "Method Not Allowed"}, {500, "Internal Server Error"}, {502, "Bad Gateway"}
        };
        auto it = reasons.find(status);
        reason = it != reasons.end() ? it->second : "OK";
    }
    bool hasLen = false, hasCt = false, hasConn = false;
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
    for (auto& kv : hdrs) {
        std::string lk = lowerStr(kv.first);
        if (lk == "content-length") hasLen = true;
        if (lk == "content-type") hasCt = true;
        if (lk == "connection") hasConn = true;
        out += kv.first + ": " + kv.second + "\r\n";
    }
    if (!hasLen) out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    if (!hasCt && !body.empty()) out += "Content-Type: text/plain; charset=utf-8\r\n";
    if (!hasConn) out += "Connection: close\r\n";
    out += "\r\n";
    out.append(body);
    return retBytes(out);
XW_END

// ---------------- 网络定位与网络信息 ----------------
XW_FN(fn_gethostname)
    char buf[256] = {0};
    if (gethostname(buf, sizeof buf - 1) < 0) failOSError("gethostname");
    return retStr(buf);
XW_END

XW_FN(fn_getfqdn)
    char buf[1024] = {0};
    if (gethostname(buf, sizeof buf - 1) < 0) failOSError("gethostname");
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    if (getaddrinfo(buf, nullptr, &hints, &res) == 0 && res) {
        std::string canon = res->ai_canonname ? res->ai_canonname : buf;
        freeaddrinfo(res);
        return retStr(canon);
    }
    return retStr(buf);
XW_END

XW_FN(fn_local_ip)
    std::string target = optStr(args, argc, 0, "8.8.8.8");
    int port = (int)optInt(args, argc, 1, 80);
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        sockaddr_storage ss{}; socklen_t sl = 0;
        if (fillSockAddr(target, port, AF_INET, ss, sl) && ::connect(fd, (struct sockaddr*)&ss, sl) == 0) {
            sockaddr_storage local{}; socklen_t ll = sizeof local;
            if (::getsockname(fd, (struct sockaddr*)&local, &ll) == 0) {
                close(fd);
                return retStr(formatHostPort((struct sockaddr*)&local, ll, nullptr));
            }
        }
        close(fd);
    }
    return retStr("127.0.0.1");
XW_END

XW_FN(fn_interfaces)
    struct AddrRec { int fam; std::string addr, mask, bcast; };
    struct IfInfo { std::string name, mac; unsigned flags = 0; int index = 0; std::vector<AddrRec> addrs; std::vector<std::string> v4, v6; };
    std::map<std::string, IfInfo> byName;
    std::vector<std::string> order;
    struct ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) != 0) failOSError("getifaddrs");
    // 按网卡名归组，MAC 从 AF_PACKET 地址获取，IPv4/IPv6 地址与掩码分开记录
    for (struct ifaddrs* it = ifa; it; it = it->ifa_next) {
        if (!it->ifa_name || !it->ifa_addr) continue;
        std::string name(it->ifa_name);
        if (!byName.count(name)) { order.push_back(name); byName[name].name = name; }
        IfInfo& info = byName[name];
        info.flags |= (unsigned)it->ifa_flags;
        info.index = (int)if_nametoindex(name.c_str());
        int fam = it->ifa_addr->sa_family;
        socklen_t alen = fam == AF_INET ? sizeof(struct sockaddr_in) : (fam == AF_INET6 ? sizeof(struct sockaddr_in6) : 0);
        if (fam == AF_PACKET) {
            struct sockaddr_ll* sll = (struct sockaddr_ll*)it->ifa_addr;
            if (sll->sll_halen >= 6) {
                char macbuf[32];
                snprintf(macbuf, sizeof macbuf, "%02x:%02x:%02x:%02x:%02x:%02x",
                         sll->sll_addr[0], sll->sll_addr[1], sll->sll_addr[2],
                         sll->sll_addr[3], sll->sll_addr[4], sll->sll_addr[5]);
                info.mac = macbuf;
            }
        } else if (alen) {
            AddrRec rec{fam, formatHostPort(it->ifa_addr, alen, nullptr), "", ""};
            if (it->ifa_netmask) rec.mask = formatHostPort(it->ifa_netmask,
                it->ifa_netmask->sa_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6), nullptr);
            if (it->ifa_broadaddr && (it->ifa_flags & IFF_BROADCAST)) rec.bcast = formatHostPort(it->ifa_broadaddr, alen, nullptr);
            info.addrs.push_back(rec);
            if (fam == AF_INET) info.v4.push_back(rec.addr);
            else info.v6.push_back(rec.addr);
        }
    }
    freeifaddrs(ifa);
    ListB out;
    for (auto& name : order) {
        auto& info = byName[name];
        DictB d;
        d.setS("name", info.name);
        d.setI("index", info.index);
        d.setI("flags", info.flags);
        d.setB("is_up", (info.flags & IFF_UP) != 0);
        d.setB("is_loopback", (info.flags & IFF_LOOPBACK) != 0);
        d.setS("mac", info.mac);
        ListB v4, v6, al;
        for (auto& a : info.v4) v4.addS(a);
        for (auto& a : info.v6) v6.addS(a);
        for (auto& a : info.addrs) {
            DictB ad;
            ad.setI("family", a.fam);
            ad.setS("addr", a.addr);
            ad.setS("netmask", a.mask);
            ad.setS("broadcast", a.bcast);
            al.add(ad.raw());
        }
        d.set("ipv4", v4.raw());
        d.set("ipv6", v6.raw());
        d.set("addrs", al.raw());
        out.add(d.raw());
    }
    return out.raw();
XW_END

XW_FN(fn_default_gateway)
    // 解析 /proc/net/route 中目标为 00000000 且 metric 最小的一行
    FILE* f = fopen("/proc/net/route", "r");
    if (f) {
        char line[512];
        fgets(line, sizeof line, f); // header
        int bestMetric = -1;
        std::string bestGw;
        while (fgets(line, sizeof line, f)) {
            std::istringstream iss(line);
            std::string iface, dest, gw;
            if (!(iss >> iface >> dest >> gw)) continue;
            if (dest != "00000000" || gw.size() != 8) continue;
            unsigned long g = strtoul(gw.c_str(), nullptr, 16);
            std::string gwStr = std::to_string(g & 0xff) + "." + std::to_string((g >> 8) & 0xff) + "." +
                                std::to_string((g >> 16) & 0xff) + "." + std::to_string((g >> 24) & 0xff);
            // flags 在 gw 后第 1 个字段，metric 在 flags 后第 2 个字段：Iface Dest GW Flags RefCnt Use Metric
            std::string rest;
            std::getline(iss, rest);
            std::istringstream riss(rest);
            int flags = 0, refc = 0, use = 0, metric = 0;
            riss >> flags >> refc >> use >> metric;
            if (bestMetric < 0 || metric < bestMetric) { bestMetric = metric; bestGw = gwStr; }
        }
        fclose(f);
        if (!bestGw.empty()) return retStr(bestGw);
    }
    // IPv6 默认路由兜底
    FILE* f6 = fopen("/proc/net/ipv6_route", "r");
    if (f6) {
        char line[512];
        while (fgets(line, sizeof line, f6)) {
            std::istringstream iss(line);
            std::string dest, dpref, src, spref, nh;
            if (!(iss >> dest >> dpref >> src >> spref >> nh)) continue;
            if (dpref != "00" || nh.size() != 32) continue;
            if (dest.find_first_not_of('0') != std::string::npos) continue;
            uint8_t b[16];
            for (int i = 0; i < 16; i++) b[i] = (uint8_t)strtoul(nh.substr(i * 2, 2).c_str(), nullptr, 16);
            char out[INET6_ADDRSTRLEN] = {0};
            if (inet_ntop(AF_INET6, b, out, sizeof out)) {
                fclose(f6);
                return retStr(out);
            }
        }
        fclose(f6);
    }
    return retStr("");
XW_END

XW_FN(fn_arp_table)
    FILE* f = fopen("/proc/net/arp", "r");
    if (!f) failOSError("打开 /proc/net/arp");
    char line[512];
    fgets(line, sizeof line, f);
    ListB out;
    while (fgets(line, sizeof line, f)) {
        std::istringstream iss(line);
        std::string ip, type, flags, mac, mask, dev;
        if (!(iss >> ip >> type >> flags >> mac >> mask >> dev)) continue;
        DictB d;
        d.setS("ip", ip);
        d.setS("mac", mac);
        d.setS("iface", dev);
        d.setS("flags", flags);
        out.add(d.raw());
    }
    fclose(f);
    return out.raw();
XW_END

XW_FN(fn_dns_lookup)
    need(argc, 1, "dns_lookup");
    std::string host = toStr(args[0]);
    int family = (int)optInt(args, argc, 1, AF_UNSPEC);
    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(host.c_str(), nullptr, &hints, &res);
    if (rc != 0) fail("OSError", "dns_lookup 失败: " + std::string(gai_strerror(rc)));
    ListB out;
    std::set<std::string> seen;
    for (auto* it = res; it; it = it->ai_next) {
        std::string ip = formatHostPort(it->ai_addr, (socklen_t)it->ai_addrlen, nullptr);
        if (seen.insert(ip).second) out.addS(ip);
    }
    freeaddrinfo(res);
    return out.raw();
XW_END

XW_FN(fn_dns_reverse)
    need(argc, 1, "dns_reverse");
    std::string ip = toStr(args[0]);
    struct sockaddr_storage ss{}; socklen_t sl = 0;
    uint8_t b[16];
    if (inet_pton(AF_INET, ip.c_str(), b) == 1) {
        auto* s4 = (struct sockaddr_in*)&ss;
        s4->sin_family = AF_INET;
        memcpy(&s4->sin_addr, b, 4);
        sl = sizeof(struct sockaddr_in);
    } else if (inet_pton(AF_INET6, ip.c_str(), b) == 1) {
        auto* s6 = (struct sockaddr_in6*)&ss;
        s6->sin6_family = AF_INET6;
        memcpy(&s6->sin6_addr, b, 16);
        sl = sizeof(struct sockaddr_in6);
    } else fail("ValueError", "非法 IP: " + ip);
    char host[NI_MAXHOST] = {0};
    int rc = getnameinfo((struct sockaddr*)&ss, sl, host, sizeof host, nullptr, 0, 0);
    if (rc != 0) fail("OSError", "dns_reverse 失败: " + std::string(gai_strerror(rc)));
    return retStr(host);
XW_END

XW_FN(fn_tcp_ping)
    need(argc, 1, "tcp_ping");
    std::string host = toStr(args[0]);
    int port = (int)optInt(args, argc, 1, 80);
    int timeoutMs = (int)optInt(args, argc, 2, 2000);
    int64_t t0 = nowMs();
    int fd = tcpConnectFd(host, port, timeoutMs);
    double ms = (double)(nowMs() - t0);
    close(fd);
    return retFloat(ms);
XW_END

static std::string extractIpFromBody(const std::string& body) {
    std::string s = trimStr(body);
    uint8_t b[16];
    if (inet_pton(AF_INET, s.c_str(), b) == 1 || inet_pton(AF_INET6, s.c_str(), b) == 1) return s;
    LaxValue* j = lax_value_from_json(s.data(), (int)s.size());
    if (j) {
        if (isDict(j)) {
            std::string ip = dictGetStr(j, "ip", "");
            if (!ip.empty()) { lax_value_release(j); return ip; }
        }
        lax_value_release(j);
    }
    return s;
}

XW_FN(fn_public_ip)
    std::string url = optStr(args, argc, 0, "https://api.ipify.org");
    int timeoutMs = (int)optInt(args, argc, 1, 8000);
    bool verify = optBool(args, argc, 2, true);
    auto r = httpDoRequest("GET", url, {}, "", timeoutMs, 3, verify, "");
    if (r.status != 200) fail("OSError", "public_ip 请求失败 HTTP " + std::to_string(r.status));
    return retStr(extractIpFromBody(r.body));
XW_END

XW_FN(fn_ip_geolocate)
    std::string ip = optStr(args, argc, 0, "");
    std::string base = optStr(args, argc, 1, "http://ip-api.com/json/");
    int timeoutMs = (int)optInt(args, argc, 2, 8000);
    std::string url = base;
    size_t brace = url.find("{ip}");
    if (brace != std::string::npos) url = url.substr(0, brace) + ip + url.substr(brace + 4);
    else if (!ip.empty()) {
        if (!url.empty() && (url.back() == '/' || url.back() == '?' || url.back() == '=')) url += ip;
        else url += "/" + ip;
    }
    auto r = httpDoRequest("GET", url, {{"Accept", "application/json"}}, "", timeoutMs, 3, true, "");
    if (r.status != 200) fail("OSError", "ip_geolocate 请求失败 HTTP " + std::to_string(r.status));
    LaxValue* j = lax_value_from_json(r.body.data(), (int)r.body.size());
    if (j && isDict(j)) return j;
    if (j) lax_value_release(j);
    DictB d;
    d.setBytes("raw", r.body.data(), r.body.size());
    return d.raw();
XW_END

} // namespace sk
