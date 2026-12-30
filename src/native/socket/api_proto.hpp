// api_proto.hpp - WS / SSE / FTP 导出函数（供 socket.cpp include）
#pragma once
#include "api_net.hpp"
#include "ws_engine.hpp"

namespace sk {

struct WsSession : HandleBase {
    std::shared_ptr<StreamHandle> stream;
    WsProto proto;
    std::string subprotocol;
    std::string reqPath = "/";
    std::map<std::string, std::string> reqHeaders;
    bool txFrag = false;
    int timeoutMs = 10000;
    std::mutex sendMu;

    WsSession(bool server, size_t maxMsg) : proto(server, maxMsg) {}

    // 返回：1 取到事件；0 超时；2 已彻底关闭且无更多事件
    int nextEvent(WsEvent& out, int timeoutMsOut) {
        int64_t t0 = nowMs();
        char buf[32768];
        for (;;) {
            if (!proto.events.empty()) {
                out = proto.events.front();
                proto.events.pop_front();
                return 1;
            }
            if (proto.state == WS_STATE_CLOSED) return 2;
            int r = stream->readSome(buf, sizeof buf, remainMs(t0, timeoutMsOut));
            if (r > 0) {
                proto.feed(buf, (size_t)r);
                continue;
            }
            if (r == 0) return 0;
            if (proto.state != WS_STATE_CLOSED) {
                proto.state = WS_STATE_CLOSED;
                if (!proto.closecode) proto.closecode = 1006;
                proto.pushCloseEventOnce(1006, "");
                continue;
            }
            return 2;
        }
    }
};

struct SseClientHandle : HandleBase {
    std::shared_ptr<StreamHandle> stream;
    SseParser parser;
};

inline HandleTable g_wsTable;
inline HandleTable g_sseTable;

static LaxValue* retLinesList(const std::string& raw) {
    ListB lb;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t e = raw.find('\n', pos);
        std::string line = raw.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lb.addS(line);
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    return lb.raw();
}

// ---------------- WebSocket ----------------
static std::string protocolsToCsv(LaxValue* v) {
    if (!v || lax_is_none(v)) return "";
    if (lax_is_string(v)) return toStr(v);
    if (isList(v)) {
        std::string out;
        for (auto& p : toStrList(v)) {
            if (!out.empty()) out += ",";
            out += p;
        }
        return out;
    }
    fail("TypeError", "protocols 参数应为字符串或字符串列表");
}

inline LaxValue* wsEventToValue(const WsEvent& e) {
    DictB d;
    std::string t;
    switch (e.opcode) {
        case WS_OP_TEXT: t = "text"; break;
        case WS_OP_BIN: t = "binary"; break;
        case WS_OP_PING: t = "ping"; break;
        case WS_OP_PONG: t = "pong"; break;
        case WS_OP_CLOSE: t = "close"; break;
        default: t = "other"; break;
    }
    d.setS("type", t);
    d.setI("opcode", e.opcode);
    d.setBytes("data", e.data.data(), e.data.size());
    d.setS("text", e.opcode == WS_OP_TEXT ? e.data : std::string());
    d.setI("code", e.code);
    d.setS("reason", e.reason);
    return d.raw();
}

inline std::shared_ptr<WsSession> addWsSession(const std::shared_ptr<StreamHandle>& st, bool server,
                                              size_t maxMsg, int timeoutMs) {
    auto w = std::make_shared<WsSession>(server, maxMsg);
    w->stream = st;
    w->timeoutMs = timeoutMs;
    w->proto.writeOut = [st](const char* p, size_t n) { st->writeAll(p, n, 15000); };
    return w;
}

inline int64_t registerWs(const std::shared_ptr<WsSession>& w) {
    return g_wsTable.add(w);
}

inline std::shared_ptr<WsSession> getWs(int64_t h) {
    return g_wsTable.getAs<WsSession>(h, "ws");
}

static int64_t wsConnectImpl(const std::string& url,
                             const std::vector<std::pair<std::string, std::string>>& customHdrs,
                             const std::string& subCsv, int timeoutMs, bool verifyTls,
                             const std::string& caFile, size_t maxMsg) {
    UrlParts u = parseUrl(url);
    auto st = connectStreamInternal(u.host, u.port, timeoutMs, u.tls, u.host, caFile, verifyTls);
    try {
        uint8_t kb[16];
        if (RAND_bytes(kb, 16) != 1) failSsl("RAND_bytes");
        std::string key = wsB64(kb, 16);
        std::string expectedAccept = wsAcceptKeyFor(key);
        std::string hostHdr = u.host.find(':') != std::string::npos ? ("[" + u.host + "]") : u.host;
        if (u.port != (u.tls ? 443 : 80)) hostHdr += ":" + std::to_string(u.port);

        std::map<std::string, bool> reserved = {
            {"host", true}, {"upgrade", true}, {"connection", true},
            {"sec-websocket-key", true}, {"sec-websocket-version", true}
        };
        std::string req = "GET " + u.path + " HTTP/1.1\r\n";
        req += "Host: " + hostHdr + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n";
        req += "Sec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n";
        if (!subCsv.empty()) {
            req += "Sec-WebSocket-Protocol: " + subCsv + "\r\n";
            reserved["sec-websocket-protocol"] = true;
        }
        for (auto& kv : customHdrs) {
            if (reserved.count(lowerStr(kv.first))) continue;
            req += kv.first + ": " + kv.second + "\r\n";
        }
        req += "\r\n";
        st->writeStr(req, timeoutMs);
        std::string head = st->readUntil("\r\n\r\n", 65536, timeoutMs);
        int status = 0;
        std::string reason;
        std::map<std::string, std::string> respH;
        if (!parseHttpHead(head, status, reason, respH)) {
            fail("OSError", "WebSocket 握手收到非 HTTP 响应");
        }
        if (status != 101) {
            fail("OSError", "WebSocket 握手失败 HTTP " + std::to_string(status) + " " + reason);
        }
        if (wsHdrVal(head, "Upgrade").empty() || !strCaseEq(wsHdrVal(head, "Upgrade"), "websocket") ||
            !strCaseContains(wsHdrVal(head, "Connection"), "upgrade")) {
            fail("OSError", "WebSocket 握手响应缺少 Upgrade/Connection 头");
        }
        std::string acc = wsHdrVal(head, "Sec-WebSocket-Accept");
        if (acc != expectedAccept) fail("OSError", "Sec-WebSocket-Accept 校验不匹配");
        std::string gotProto = wsHdrVal(head, "Sec-WebSocket-Protocol");
        if (!gotProto.empty() && !subCsv.empty()) {
            // 必须在请求的子协议列表中
            bool found = false;
            size_t pos = 0;
            while (pos <= subCsv.size()) {
                size_t c = subCsv.find(',', pos);
                std::string p = trimStr(subCsv.substr(pos, c == std::string::npos ? std::string::npos : c - pos));
                if (p == gotProto) found = true;
                if (c == std::string::npos) break;
                pos = c + 1;
            }
            if (!found) fail("OSError", "服务端返回了未请求的子协议: " + gotProto);
        }
        auto w = addWsSession(st, false, maxMsg, timeoutMs);
        w->subprotocol = gotProto;
        w->reqPath = u.path;
        w->reqHeaders = respH;
        return registerWs(w);
    } catch (...) {
        st->closeStream();
        throw;
    }
}

static int64_t wsAcceptImpl(const std::shared_ptr<StreamHandle>& st, const std::string& protoCsv,
                            int timeoutMs, size_t maxMsg) {
    try {
        std::string head = st->readUntil("\r\n\r\n", 65536, timeoutMs);
        WsHsResult hs = wsServerHandshakeCheck(head, protoCsv);
        if (hs.rc != 0) {
            if (hs.rc == -2) {
                try { st->writeStr("HTTP/1.1 426 Upgrade Required\r\nSec-WebSocket-Version: 13\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", timeoutMs); } catch (...) {}
                fail("OSError", "WebSocket 握手版本不支持 (需要版本 13，返回 426)");
            } else {
                try { st->writeStr("HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", timeoutMs); } catch (...) {}
                fail("ValueError", "WebSocket 握手请求不合法 (返回 400)");
            }
        }
        std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n";
        resp += "Sec-WebSocket-Accept: " + hs.accept + "\r\n";
        if (!hs.protocol.empty()) resp += "Sec-WebSocket-Protocol: " + hs.protocol + "\r\n";
        resp += "\r\n";
        st->writeStr(resp, timeoutMs);

        auto w = addWsSession(st, true, maxMsg, timeoutMs);
        w->subprotocol = hs.protocol;
        // 解析请求行与请求头保存给 ws_request_info
        size_t e = head.find("\r\n");
        std::string first = head.substr(0, e == std::string::npos ? head.size() : e);
        size_t s1 = first.find(' '), s2 = s1 == std::string::npos ? std::string::npos : first.find(' ', s1 + 1);
        if (s1 != std::string::npos && s2 != std::string::npos) w->reqPath = first.substr(s1 + 1, s2 - s1 - 1);
        std::string fakeHead = "HTTP/1.1 101 OK\r\n" + (e == std::string::npos ? "" : head.substr(e + 2));
        int stCode = 101; std::string rs; std::map<std::string, std::string> rh;
        parseHttpHead(fakeHead, stCode, rs, rh);
        w->reqHeaders = rh;
        return registerWs(w);
    } catch (...) {
        st->closeStream();
        throw;
    }
}

XW_FN(fn_ws_connect)
    need(argc, 1, "ws_connect");
    std::string url = toStr(args[0]);
    std::vector<std::pair<std::string, std::string>> hdrs;
    collectHeaders(argc > 1 ? args[1] : nullptr, hdrs);
    int timeoutMs = (int)optInt(args, argc, 2, 10000);
    std::string subCsv = protocolsToCsv(argc > 3 ? args[3] : nullptr);
    bool verify = optBool(args, argc, 4, true);
    std::string ca = optStr(args, argc, 5, "");
    size_t maxMsg = (size_t)optInt(args, argc, 6, 16 * 1024 * 1024);
    return retInt(wsConnectImpl(url, hdrs, subCsv, timeoutMs, verify, ca, maxMsg));
XW_END

XW_FN(fn_ws_accept)
    // ws_accept(stream_handle, protocols="", timeout_ms=10000, max_msg=16777216)
    need(argc, 1, "ws_accept");
    auto st = getStream(toInt(args[0]));
    return retInt(wsAcceptImpl(st, protocolsToCsv(argc > 1 ? args[1] : nullptr),
                               (int)optInt(args, argc, 2, 10000), (size_t)optInt(args, argc, 3, 16 * 1024 * 1024)));
XW_END

XW_FN(fn_ws_accept_fd)
    // ws_accept_fd(fd, protocols="", timeout_ms=10000, max_msg=16777216)
    need(argc, 1, "ws_accept_fd");
    int fd = (int)toInt(args[0]);
    auto st = makePlainStream(fd, true);
    return retInt(wsAcceptImpl(st, protocolsToCsv(argc > 1 ? args[1] : nullptr),
                               (int)optInt(args, argc, 2, 10000), (size_t)optInt(args, argc, 3, 16 * 1024 * 1024)));
XW_END

XW_FN(fn_ws_send)
    // ws_send(ws, opcode, data, fin=true)：opcode 1=text 2=binary 0=continuation（客户端自动掩码）
    need(argc, 3, "ws_send");
    auto w = getWs(toInt(args[0]));
    int op = (int)toInt(args[1]);
    std::string data = toBytes(args[2]);
    bool fin = optBool(args, argc, 3, true);
    if (op != WS_OP_TEXT && op != WS_OP_BIN && op != WS_OP_CONT) fail("ValueError", "ws_send opcode 只能为 0/1/2");
    {
        std::lock_guard<std::mutex> lk(w->sendMu);
        if (op == WS_OP_CONT && !w->txFrag) fail("ValueError", "当前没有进行中的分片消息，不能用 CONT(0) opcode");
        if (op != WS_OP_CONT && w->txFrag) fail("ValueError", "存在未结束的分片消息，只能发送 CONT(0) 帧");
        int r = w->proto.send(op, data.data(), data.size(), fin);
        if (r == -3) fail("ValueError", "text 数据不是合法 UTF-8");
        if (r != 0) fail("OSError", "WebSocket 当前状态不可发送数据 (state=" + std::to_string(w->proto.state) + ")");
        w->txFrag = !fin;
    }
    return retBool(true);
XW_END

XW_FN(fn_ws_send_text)
    need(argc, 2, "ws_send_text");
    auto w = getWs(toInt(args[0]));
    std::string data = toBytes(args[1]);
    {
        std::lock_guard<std::mutex> lk(w->sendMu);
        if (w->txFrag) fail("ValueError", "存在未结束的分片消息，请先用 ws_send(ws, 0, ..., true) 结束");
        int r = w->proto.send(WS_OP_TEXT, data.data(), data.size(), true);
        if (r == -3) fail("ValueError", "text 数据不是合法 UTF-8");
        if (r != 0) fail("OSError", "WebSocket 当前状态不可发送 text");
    }
    return retBool(true);
XW_END

XW_FN(fn_ws_send_binary)
    need(argc, 2, "ws_send_binary");
    auto w = getWs(toInt(args[0]));
    std::string data = toBytes(args[1]);
    {
        std::lock_guard<std::mutex> lk(w->sendMu);
        if (w->txFrag) fail("ValueError", "存在未结束的分片消息");
        if (w->proto.send(WS_OP_BIN, data.data(), data.size(), true) != 0) fail("OSError", "WebSocket 当前状态不可发送 binary");
    }
    return retBool(true);
XW_END

XW_FN(fn_ws_ping)
    need(argc, 1, "ws_ping");
    auto w = getWs(toInt(args[0]));
    std::string data = optStr(args, argc, 1, "");
    if (data.size() > 125) fail("ValueError", "ping payload 不能超过 125 字节");
    std::lock_guard<std::mutex> lk(w->sendMu);
    return retBool(w->proto.ping(data.data(), data.size()) == 0);
XW_END

XW_FN(fn_ws_pong)
    need(argc, 1, "ws_pong");
    auto w = getWs(toInt(args[0]));
    std::string data = optStr(args, argc, 1, "");
    if (data.size() > 125) fail("ValueError", "pong payload 不能超过 125 字节");
    std::lock_guard<std::mutex> lk(w->sendMu);
    return retBool(w->proto.pong(data.data(), data.size()) == 0);
XW_END

XW_FN(fn_ws_recv)
    // ws_recv(ws, timeout_ms=-1) -> {type:"text"/"binary"/"ping"/"pong"/"close", opcode, data, text, code, reason}
    // 超时或对端已关闭且 close 事件已消费完时返回 None；ping 会自动回 pong，close 会自动回 close。
    need(argc, 1, "ws_recv");
    auto w = getWs(toInt(args[0]));
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    WsEvent ev;
    int st = w->nextEvent(ev, timeoutMs);
    if (st != 1) return nullptr;
    return wsEventToValue(ev);
XW_END

XW_FN(fn_ws_close)
    // ws_close(ws, code=1000, reason="", timeout_ms=2000)
    // timeout_ms>0 时发送 close 并等待对端 close 回包（或超时）后关闭底层流并移除句柄；
    // timeout_ms=0 时只发送 close 帧（稍后可再调用本函数或 ws_recv 等待对端回包）。
    need(argc, 1, "ws_close");
    int64_t h = toInt(args[0]);
    auto w = getWs(h);
    int code = (int)optInt(args, argc, 1, 1000);
    std::string reason = optStr(args, argc, 2, "");
    int timeoutMs = (int)optInt(args, argc, 3, 2000);
    if (code > 0 && !wsCloseCodeValid(code)) fail("ValueError", "非法 close code: " + std::to_string(code));
    {
        std::lock_guard<std::mutex> lk(w->sendMu);
        if (w->proto.state == WS_STATE_OPEN) w->proto.close(code, reason);
    }
    if (timeoutMs <= 0) return retBool(true);
    int64_t t0 = nowMs();
    for (;;) {
        WsEvent ev;
        int r = w->nextEvent(ev, remainMs(t0, timeoutMs));
        if (r != 1 || ev.opcode == WS_OP_CLOSE) break;
    }
    w->stream->closeStream();
    g_wsTable.remove(h);
    return retBool(true);
XW_END

XW_FN(fn_ws_disconnect)
    need(argc, 1, "ws_disconnect");
    int64_t h = toInt(args[0]);
    auto w = getWs(h);
    w->stream->closeStream();
    return retBool(g_wsTable.remove(h));
XW_END

XW_FN(fn_ws_is_open)
    need(argc, 1, "ws_is_open");
    return retBool(getWs(toInt(args[0]))->proto.state == WS_STATE_OPEN);
XW_END

XW_FN(fn_ws_state)
    need(argc, 1, "ws_state");
    return retInt(getWs(toInt(args[0]))->proto.state);
XW_END

XW_FN(fn_ws_close_code)
    need(argc, 1, "ws_close_code");
    return retInt(getWs(toInt(args[0]))->proto.closecode);
XW_END

XW_FN(fn_ws_subprotocol)
    need(argc, 1, "ws_subprotocol");
    return retStr(getWs(toInt(args[0]))->subprotocol);
XW_END

XW_FN(fn_ws_stats)
    need(argc, 1, "ws_stats");
    auto w = getWs(toInt(args[0]));
    DictB d;
    d.setI("msgs_in", w->proto.msgsIn);
    d.setI("msgs_out", w->proto.msgsOut);
    d.setI("bytes_in", w->proto.bytesIn);
    d.setI("bytes_out", w->proto.bytesOut);
    d.setI("state", w->proto.state);
    d.setI("close_code", w->proto.closecode);
    return d.raw();
XW_END

XW_FN(fn_ws_request_info)
    need(argc, 1, "ws_request_info");
    auto w = getWs(toInt(args[0]));
    DictB d;
    d.setS("path", w->reqPath);
    DictB hd;
    for (auto& kv : w->reqHeaders) hd.setS(kv.first.c_str(), kv.second);
    d.set("headers", hd.raw());
    return d.raw();
XW_END

XW_FN(fn_ws_frame_text)
    need(argc, 1, "ws_frame_text");
    std::string data = toBytes(args[0]);
    bool mask = optBool(args, argc, 1, false);
    return retBytes(wsBuildFrame(WS_OP_TEXT, data, mask, true));
XW_END

XW_FN(fn_ws_frame_ctrl)
    need(argc, 1, "ws_frame_ctrl");
    int op = (int)toInt(args[0]);
    std::string data = argc > 1 ? toBytes(args[1]) : "";
    bool mask = optBool(args, argc, 2, false);
    if (op != WS_OP_CLOSE && op != WS_OP_PING && op != WS_OP_PONG) fail("ValueError", "控制帧 opcode 只能为 8/9/10");
    if (data.size() > 125) fail("ValueError", "控制帧 payload 不能超过 125 字节");
    return retBytes(wsBuildFrame(op, data, mask, true));
XW_END

XW_FN(fn_ws_frame_len)
    need(argc, 1, "ws_frame_len");
    std::string data = toBytes(args[0]);
    return retInt((int64_t)sk::wsFrameLen(data.data(), data.size()));
XW_END

XW_FN(fn_ws_close_code_valid)
    need(argc, 1, "ws_close_code_valid");
    return retBool(wsCloseCodeValid((int)toInt(args[0])));
XW_END

XW_FN(fn_ws_accept_key)
    need(argc, 1, "ws_accept_key");
    return retStr(wsAcceptKeyFor(toStr(args[0])));
XW_END

XW_FN(fn_ws_handshake_check)
    need(argc, 1, "ws_handshake_check");
    auto r = wsServerHandshakeCheck(toStr(args[0]), optStr(args, argc, 1, ""));
    DictB d;
    d.setB("ok", r.rc == 0);
    d.setI("rc", r.rc);
    d.setS("accept", r.accept);
    d.setS("protocol", r.protocol);
    return d.raw();
XW_END

// ---------------- SSE ----------------
static LaxValue* ssePendingToValue(const SseParser::Pending& p, bool eofFlag) {
    DictB d;
    d.setS("event", p.event);
    d.setS("data", p.data);
    d.setS("id", p.id);
    d.setI("retry", p.retry);
    d.setB("eof", eofFlag);
    return d.raw();
}

XW_FN(fn_sse_format)
    need(argc, 2, "sse_format");
    return retStr(sseFormatEvent(toStr(args[0]), toStr(args[1]), optStr(args, argc, 2, ""), optInt(args, argc, 3, -1)));
XW_END

XW_FN(fn_sse_parse)
    need(argc, 1, "sse_parse");
    std::string text = toBytes(args[0]);
    SseParser p;
    p.feed(text.data(), text.size());
    p.flushEof();
    if (!p.ready.empty()) return ssePendingToValue(p.ready.front(), false);
    SseParser::Pending empty{"message", "", p.lastId, -1};
    return ssePendingToValue(empty, false);
XW_END

XW_FN(fn_sse_server_headers)
    // sse_server_headers(stream_handle, status=200, extra_headers={})
    need(argc, 1, "sse_server_headers");
    auto st = getStream(toInt(args[0]));
    int status = (int)optInt(args, argc, 1, 200);
    std::vector<std::pair<std::string, std::string>> extra;
    collectHeaders(argc > 2 ? args[2] : nullptr, extra);
    // 按顺序保留，用户自定义覆盖同名默认头
    std::vector<std::pair<std::string, std::string>> ordered = {
        {"Content-Type", "text/event-stream"}, {"Cache-Control", "no-cache"},
        {"Connection", "keep-alive"}, {"Access-Control-Allow-Origin", "*"}
    };
    for (auto& kv : extra) {
        bool replaced = false;
        for (auto& o : ordered) {
            if (lowerStr(o.first) == lowerStr(kv.first)) { o.second = kv.second; replaced = true; break; }
        }
        if (!replaced) ordered.push_back(kv);
    }
    std::string head = "HTTP/1.1 " + std::to_string(status) + (status == 200 ? " OK" : "") + "\r\n";
    for (auto& kv : ordered) head += kv.first + ": " + kv.second + "\r\n";
    head += "\r\n";
    st->writeStr(head);
    return retBool(true);
XW_END

XW_FN(fn_sse_send)
    need(argc, 3, "sse_send");
    auto st = getStream(toInt(args[0]));
    std::string frame = sseFormatEvent(toStr(args[1]), toStr(args[2]), optStr(args, argc, 3, ""), optInt(args, argc, 4, -1));
    st->writeStr(frame);
    return retBool(true);
XW_END

XW_FN(fn_sse_client_connect)
    need(argc, 1, "sse_client_connect");
    std::string url = toStr(args[0]);
    std::vector<std::pair<std::string, std::string>> custom;
    collectHeaders(argc > 1 ? args[1] : nullptr, custom);
    int timeoutMs = (int)optInt(args, argc, 2, 10000);
    bool verify = optBool(args, argc, 3, true);
    std::string caFile = optStr(args, argc, 4, "");
    std::string lastEventId = optStr(args, argc, 5, "");
    UrlParts u = parseUrl(url);
    auto st = connectStreamInternal(u.host, u.port, timeoutMs, u.tls, u.host, caFile, verify);
    try {
        std::string hostHdr = u.host.find(':') != std::string::npos ? ("[" + u.host + "]") : u.host;
        if (u.port != (u.tls ? 443 : 80)) hostHdr += ":" + std::to_string(u.port);
        std::string req = "GET " + u.path + " HTTP/1.1\r\nHost: " + hostHdr + "\r\n";
        req += "Accept: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n";
        for (auto& kv : custom) {
            std::string lk = lowerStr(kv.first);
            if (lk == "host" || lk == "accept" || lk == "connection") continue;
            req += kv.first + ": " + kv.second + "\r\n";
        }
        if (!lastEventId.empty()) req += "Last-Event-ID: " + lastEventId + "\r\n";
        req += "\r\n";
        st->writeStr(req, timeoutMs);
        std::string head = st->readUntil("\r\n\r\n", 65536, timeoutMs);
        int status = 0; std::string reason; std::map<std::string, std::string> rh;
        if (!parseHttpHead(head, status, reason, rh)) fail("OSError", "SSE 服务端响应格式错误");
        if (status != 200) fail("OSError", "SSE 连接失败 HTTP " + std::to_string(status) + " " + reason);
        if (rh.count("content-type") && lowerStr(rh["content-type"]).find("text/event-stream") == std::string::npos)
            fail("OSError", "SSE Content-Type 不是 text/event-stream: " + rh["content-type"]);
        auto h = std::make_shared<SseClientHandle>();
        h->stream = st;
        h->parser.lastId = lastEventId;
        return retInt(g_sseTable.add(h));
    } catch (...) {
        st->closeStream();
        throw;
    }
XW_END

XW_FN(fn_sse_client_next)
    // sse_client_next(sse_handle, timeout_ms=-1) -> {event, data, id, retry, eof}；超时返回 None，EOF 返回 eof=true
    need(argc, 1, "sse_client_next");
    auto h = g_sseTable.getAs<SseClientHandle>(toInt(args[0]), "sse");
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    int64_t t0 = nowMs();
    char buf[8192];
    for (;;) {
        if (!h->parser.ready.empty()) {
            auto p = h->parser.ready.front();
            h->parser.ready.pop_front();
            return ssePendingToValue(p, false);
        }
        int r = h->stream->readSome(buf, sizeof buf, remainMs(t0, timeoutMs));
        if (r > 0) { h->parser.feed(buf, (size_t)r); continue; }
        if (r == 0) return nullptr;
        if (h->parser.flushEof()) continue;
        return ssePendingToValue({"message", "", h->parser.lastId, -1}, true);
    }
XW_END

XW_FN(fn_sse_client_close)
    need(argc, 1, "sse_client_close");
    int64_t h = toInt(args[0]);
    auto sh = g_sseTable.getAs<SseClientHandle>(h, "sse");
    sh->stream->closeStream();
    return retBool(g_sseTable.remove(h));
XW_END

// ---------------- FTP / FTPS ----------------
static int64_t ftpConnectImpl(const std::string& host, int port, const std::string& user, const std::string& pass,
                              const std::string& tlsModeIn, int timeoutMs, const std::string& servername,
                              const std::string& caFile, bool verifyTls) {
    std::string tlsMode = lowerStr(tlsModeIn);
    if (tlsMode == "true" || tlsMode == "1") tlsMode = "explicit";
    if (tlsMode == "false" || tlsMode == "0") tlsMode = "none";
    if (tlsMode != "none" && tlsMode != "explicit" && tlsMode != "implicit")
        fail("ValueError", "ftp tls 参数应为 none/explicit/implicit 或布尔值");

    auto fs = std::make_shared<FtpSession>();
    fs->host = host; fs->port = port; fs->timeoutMs = timeoutMs;
    fs->servername = servername.empty() ? host : servername;
    fs->caFile = caFile; fs->verifyTls = verifyTls; fs->tlsMode = tlsMode;

    int fd = tcpConnectFd(host, port, timeoutMs);
    auto st = makePlainStream(fd, true);
    if (tlsMode == "implicit") {
        fs->tlsCtx = makeTlsCtxInternal(false, "", "", caFile, verifyTls, "");
        st->tlsCtx = fs->tlsCtx;
        auto tlsSt = upgradePlainStreamToTls(st, timeoutMs, fs->servername);
        fs->ctrl = tlsSt;
        fs->dataTls = true;
        expectCode(fs->readReply(), {220}, "FTP 隐式 FTPS 欢迎语");
    } else {
        fs->ctrl = st;
        expectCode(fs->readReply(), {220}, "FTP 欢迎语");
        if (tlsMode == "explicit") {
            fs->tlsCtx = makeTlsCtxInternal(false, "", "", caFile, verifyTls, "");
            expectCode(fs->sendCmd("AUTH TLS"), {234, 220}, "AUTH TLS");
            st->tlsCtx = fs->tlsCtx;
            auto tlsSt = upgradePlainStreamToTls(st, timeoutMs, fs->servername);
            fs->ctrl = tlsSt;
            expectCode(fs->sendCmd("PBSZ 0"), {200}, "PBSZ 0");
            expectCode(fs->sendCmd("PROT P"), {200}, "PROT P");
            fs->dataTls = true;
        }
    }
    int r = fs->sendCmd("USER " + user);
    if (r == 331) expectCode(fs->sendCmd("PASS " + pass), {230, 202}, "FTP PASS 登录");
    else expectCode(r, {230, 202}, "FTP USER 登录");
    expectCode(fs->sendCmd("TYPE I"), {200}, "FTP TYPE I");
    return g_ftpTable.add(fs);
}

XW_FN(fn_ftp_connect)
    // ftp_connect(host, port=21, user="anonymous", pass="anonymous@", tls="none", timeout_ms=10000, servername="", ca_file="", verify_tls=false)
    need(argc, 1, "ftp_connect");
    std::string host = toStr(args[0]);
    int port = (int)optInt(args, argc, 1, 21);
    std::string user = optStr(args, argc, 2, "anonymous");
    std::string pass = optStr(args, argc, 3, "anonymous@");
    std::string tlsMode = "none";
    if (argc > 4 && !isNone(args[4])) tlsMode = lax_is_bool(args[4]) ? (optBool(args, argc, 4, false) ? "explicit" : "none") : toStr(args[4]);
    int timeoutMs = (int)optInt(args, argc, 5, 10000);
    std::string sni = optStr(args, argc, 6, "");
    std::string caFile = optStr(args, argc, 7, "");
    bool verifyTls = optBool(args, argc, 8, false);
    return retInt(ftpConnectImpl(host, port, user, pass, tlsMode, timeoutMs, sni, caFile, verifyTls));
XW_END

XW_FN(fn_ftp_command)
    need(argc, 2, "ftp_command");
    auto fs = getFtp(toInt(args[0]));
    int code = fs->sendCmd(toStr(args[1]));
    DictB d;
    d.setI("code", code);
    d.setS("message", fs->lastReply);
    d.setB("ok", code >= 100 && code < 400);
    return d.raw();
XW_END

XW_FN(fn_ftp_last_reply)
    need(argc, 1, "ftp_last_reply");
    return retStr(getFtp(toInt(args[0]))->lastReply);
XW_END

XW_FN(fn_ftp_last_code)
    need(argc, 1, "ftp_last_code");
    return retInt(getFtp(toInt(args[0]))->lastCode);
XW_END

XW_FN(fn_ftp_pwd)
    need(argc, 1, "ftp_pwd");
    auto fs = getFtp(toInt(args[0]));
    int c = fs->sendCmd("PWD");
    expectCode(c, {257}, "PWD");
    return retStr(parseFtp257Path(fs->lastReply));
XW_END

XW_FN(fn_ftp_cwd)
    need(argc, 2, "ftp_cwd");
    auto fs = getFtp(toInt(args[0]));
    expectCode(fs->sendCmd("CWD " + toStr(args[1])), {250}, "CWD");
    return retBool(true);
XW_END

XW_FN(fn_ftp_cdup)
    need(argc, 1, "ftp_cdup");
    auto fs = getFtp(toInt(args[0]));
    expectCode(fs->sendCmd("CDUP"), {250, 200}, "CDUP");
    return retBool(true);
XW_END

XW_FN(fn_ftp_mkdir)
    need(argc, 2, "ftp_mkdir");
    auto fs = getFtp(toInt(args[0]));
    std::string p = toStr(args[1]);
    expectCode(fs->sendCmd("MKD " + p), {257}, "MKD");
    std::string parsed = parseFtp257Path(fs->lastReply);
    return retStr(parsed.empty() ? p : parsed);
XW_END

XW_FN(fn_ftp_rmdir)
    need(argc, 2, "ftp_rmdir");
    auto fs = getFtp(toInt(args[0]));
    expectCode(fs->sendCmd("RMD " + toStr(args[1])), {250}, "RMD");
    return retBool(true);
XW_END

XW_FN(fn_ftp_rename)
    need(argc, 3, "ftp_rename");
    auto fs = getFtp(toInt(args[0]));
    expectCode(fs->sendCmd("RNFR " + toStr(args[1])), {350}, "RNFR");
    expectCode(fs->sendCmd("RNTO " + toStr(args[2])), {250, 350}, "RNTO");
    return retBool(true);
XW_END

XW_FN(fn_ftp_delete)
    need(argc, 2, "ftp_delete");
    auto fs = getFtp(toInt(args[0]));
    expectCode(fs->sendCmd("DELE " + toStr(args[1])), {250}, "DELE");
    return retBool(true);
XW_END

XW_FN(fn_ftp_size)
    need(argc, 2, "ftp_size");
    auto fs = getFtp(toInt(args[0]));
    int c = fs->sendCmd("SIZE " + toStr(args[1]));
    expectCode(c, {213}, "SIZE");
    return retInt(atoll(fs->lastReply.c_str() + 4));
XW_END

XW_FN(fn_ftp_mdtm)
    need(argc, 2, "ftp_mdtm");
    auto fs = getFtp(toInt(args[0]));
    int c = fs->sendCmd("MDTM " + toStr(args[1]));
    expectCode(c, {213}, "MDTM");
    return retStr(trimStr(fs->lastReply.substr(4)));
XW_END

XW_FN(fn_ftp_noop)
    need(argc, 1, "ftp_noop");
    auto fs = getFtp(toInt(args[0]));
    expectCode(fs->sendCmd("NOOP"), {200}, "NOOP");
    return retBool(true);
XW_END

XW_FN(fn_ftp_type)
    need(argc, 1, "ftp_type");
    auto fs = getFtp(toInt(args[0]));
    std::string t = optStr(args, argc, 1, "I");
    expectCode(fs->sendCmd("TYPE " + t), {200}, "TYPE");
    return retBool(true);
XW_END

XW_FN(fn_ftp_pasv)
    // 查询服务端 PASV/EPSV 地址（优先 EPSV，回退 PASV），返回 {host, port}
    need(argc, 1, "ftp_pasv");
    auto fs = getFtp(toInt(args[0]));
    std::string peerIp = streamPeerIp(fs->ctrl);
    int ecode = fs->sendCmd("EPSV");
    int port = 0;
    if (ecode == 229 && parseEpsv(fs->lastReply, port)) {
        DictB d;
        d.setS("host", peerIp.empty() ? fs->host : peerIp);
        d.setI("port", port);
        return d.raw();
    }
    int code = fs->sendCmd("PASV");
    expectCode(code, {227}, "PASV");
    std::string h;
    if (!parsePasv(fs->lastReply, h, port)) fail("OSError", "PASV 响应解析失败: " + fs->lastReply);
    if (h == "0.0.0.0") h = peerIp.empty() ? fs->host : peerIp;
    DictB d;
    d.setS("host", h);
    d.setI("port", port);
    return d.raw();
XW_END

XW_FN(fn_ftp_port)
    // 进入主动模式：本地开端口监听并发送 PORT/EPRT（对下一次数据连接生效一次）
    need(argc, 1, "ftp_port");
    auto fs = getFtp(toInt(args[0]));
    if (fs->activeListenFd >= 0) { close(fs->activeListenFd); fs->activeListenFd = -1; }
    sockaddr_storage css{}; socklen_t csl = sizeof css;
    if (getsockname(fs->ctrl->fd, (struct sockaddr*)&css, &csl) < 0) failOSError("getsockname");
    int fam = css.ss_family;
    int lfd = ::socket(fam, SOCK_STREAM, 0);
    if (lfd < 0) failOSError("FTP PORT socket");
    setCloexecFd(lfd);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (fam == AF_INET) {
        auto* a = (struct sockaddr_in*)&css;
        a->sin_port = 0;
        if (::bind(lfd, (struct sockaddr*)a, sizeof *a) < 0) { close(lfd); failOSError("FTP PORT bind"); }
    } else {
        auto* a6 = (struct sockaddr_in6*)&css;
        a6->sin6_port = 0;
        if (::bind(lfd, (struct sockaddr*)a6, sizeof *a6) < 0) { close(lfd); failOSError("FTP PORT bind"); }
    }
    if (::listen(lfd, 8) < 0) { close(lfd); failOSError("FTP PORT listen"); }
    sockaddr_storage lss{}; socklen_t lsl = sizeof lss;
    getsockname(lfd, (struct sockaddr*)&lss, &lsl);
    std::string cmd;
    if (fam == AF_INET) {
        auto* a = (struct sockaddr_in*)&lss;
        uint8_t* ip = (uint8_t*)&a->sin_addr;
        int port = ntohs(a->sin_port);
        cmd = "PORT " + std::to_string(ip[0]) + "," + std::to_string(ip[1]) + "," +
              std::to_string(ip[2]) + "," + std::to_string(ip[3]) + "," +
              std::to_string(port / 256) + "," + std::to_string(port % 256);
    } else {
        char ipbuf[INET6_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET6, &((struct sockaddr_in6*)&lss)->sin6_addr, ipbuf, sizeof ipbuf);
        cmd = std::string("EPRT |2|") + ipbuf + "|" + std::to_string(ntohs(((struct sockaddr_in6*)&lss)->sin6_port)) + "|";
    }
    try {
        expectCode(fs->sendCmd(cmd), {200, 225}, "PORT/EPRT");
    } catch (...) { close(lfd); throw; }
    fs->activeListenFd = lfd;
    return retBool(true);
XW_END

XW_FN(fn_ftp_pasv_mode)
    need(argc, 1, "ftp_pasv_mode");
    auto fs = getFtp(toInt(args[0]));
    if (fs->activeListenFd >= 0) { close(fs->activeListenFd); fs->activeListenFd = -1; }
    return retBool(true);
XW_END

struct FtpDataOpen {
    std::shared_ptr<StreamHandle> data;
    bool needFinal = true;
};

static void closeActiveIfAny(FtpSession& fs) {
    if (fs.activeListenFd >= 0) { close(fs.activeListenFd); fs.activeListenFd = -1; }
}

static FtpDataOpen ftpOpenData(const std::shared_ptr<FtpSession>& fs, const std::string& cmd) {
    FtpDataOpen r;
    if (fs->activeListenFd >= 0) {
        int lfd = fs->activeListenFd;
        try {
            int code = fs->sendCmd(cmd);
            if (code != 125 && code != 150 && code != 226 && code != 250) {
                expectCode(code, {125, 150}, "FTP 主动模式传输命令");
            }
            r.needFinal = (code == 125 || code == 150);
            if (r.needFinal) {
                sockaddr_storage ss{}; socklen_t sl = sizeof ss;
                int afd = acceptCommon(lfd, fs->timeoutMs, ss, sl);
                closeActiveIfAny(*fs);
                if (afd == -2) fail("OSError", "FTP 主动模式 accept 超时");
                if (fs->dataTls) r.data = wrapTlsFd(fs->tlsCtx, afd, false, fs->servername, fs->timeoutMs, true, fs->ctrlSession());
                else r.data = makePlainStream(afd, true);
            } else {
                closeActiveIfAny(*fs);
            }
            return r;
        } catch (...) {
            closeActiveIfAny(*fs);
            throw;
        }
    }

    // 被动模式：优先 EPSV，失败回退 PASV
    int dport = 0;
    std::string dhost = streamPeerIp(fs->ctrl);
    if (dhost.empty()) dhost = fs->host;
    int ec = fs->sendCmd("EPSV");
    if (ec == 229 && parseEpsv(fs->lastReply, dport)) {
        // 已拿到 IPv6/IPv4 通用端口
    } else {
        int code = fs->sendCmd("PASV");
        expectCode(code, {227}, "PASV");
        std::string h;
        if (!parsePasv(fs->lastReply, h, dport)) fail("OSError", "PASV 响应解析失败: " + fs->lastReply);
        if (h != "0.0.0.0" && !h.empty()) {
            // 防止 NAT 后不可路由地址：若服务端给的是 127.x 但控制连接不是 127.x 则仍用对端 IP
            if (h.rfind("127.", 0) == 0 && dhost.rfind("127.", 0) != 0) { /* keep peer */ }
            else dhost = h;
        }
    }
    int fd = tcpConnectFd(dhost, dport, fs->timeoutMs);
    if (fs->dataTls) r.data = wrapTlsFd(fs->tlsCtx, fd, false, fs->servername, fs->timeoutMs, true, fs->ctrlSession());
    else r.data = makePlainStream(fd, true);
    try {
        int code = fs->sendCmd(cmd);
        if (code != 125 && code != 150 && code != 226 && code != 250) expectCode(code, {125, 150}, cmd);
        r.needFinal = (code == 125 || code == 150);
        return r;
    } catch (...) {
        r.data->closeStream();
        throw;
    }
}

static void ftpFinishData(const std::shared_ptr<FtpSession>& fs, FtpDataOpen& tr) {
    tr.data->closeStream();
    if (tr.needFinal) {
        tr.needFinal = false;
        int c = fs->readReply();
        if (c == 426) c = fs->readReply();
        expectCode(c, {226, 250}, "FTP 数据传输完成确认");
    }
}

static std::string ftpReadDataAll(const std::shared_ptr<FtpSession>& fs, const std::string& cmd) {
    FtpDataOpen tr = ftpOpenData(fs, cmd);
    std::string out;
    char buf[32768];
    try {
        for (;;) {
            int r = tr.data->readSome(buf, sizeof buf, fs->timeoutMs);
            if (r > 0) { out.append(buf, (size_t)r); continue; }
            if (r == -1) break;
            fail("OSError", "FTP 数据连接读取超时");
        }
        ftpFinishData(fs, tr);
    } catch (...) {
        tr.data->closeStream();
        throw;
    }
    return out;
}

XW_FN(fn_ftp_nlst)
    need(argc, 1, "ftp_nlst");
    auto fs = getFtp(toInt(args[0]));
    std::string path = optStr(args, argc, 1, "");
    std::string raw = ftpReadDataAll(fs, "NLST" + (path.empty() ? "" : " " + path));
    return retLinesList(raw);
XW_END

XW_FN(fn_ftp_list)
    need(argc, 1, "ftp_list");
    auto fs = getFtp(toInt(args[0]));
    std::string path = optStr(args, argc, 1, "");
    std::string raw = ftpReadDataAll(fs, "LIST" + (path.empty() ? "" : " " + path));
    return retLinesList(raw);
XW_END

XW_FN(fn_ftp_retr_bytes)
    need(argc, 2, "ftp_retr_bytes");
    auto fs = getFtp(toInt(args[0]));
    expectCode(fs->sendCmd("TYPE I"), {200}, "TYPE I");
    std::string data = ftpReadDataAll(fs, "RETR " + toStr(args[1]));
    return retBytes(data);
XW_END

XW_FN(fn_ftp_download)
    // ftp_download(ftp, remote_path, local_path) -> 写入字节数（直接流式落盘）
    need(argc, 3, "ftp_download");
    auto fs = getFtp(toInt(args[0]));
    std::string localPath = toStr(args[2]);
    int lfd = ::open(localPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (lfd < 0) failOSError("打开本地文件 " + localPath);
    int64_t total = 0;
    try {
        expectCode(fs->sendCmd("TYPE I"), {200}, "TYPE I");
        FtpDataOpen tr = ftpOpenData(fs, "RETR " + toStr(args[1]));
        char buf[32768];
        try {
            for (;;) {
                int r = tr.data->readSome(buf, sizeof buf, fs->timeoutMs);
                if (r > 0) {
                    size_t off = 0;
                    while (off < (size_t)r) {
                        ssize_t w = ::write(lfd, buf + off, (size_t)r - off);
                        if (w < 0 && errno == EINTR) continue;
                        if (w <= 0) failOSError("写本地文件");
                        off += (size_t)w;
                    }
                    total += r;
                    continue;
                }
                if (r == -1) break;
                fail("OSError", "FTP 下载数据读取超时");
            }
            ftpFinishData(fs, tr);
        } catch (...) {
            tr.data->closeStream();
            throw;
        }
    } catch (...) {
        close(lfd);
        throw;
    }
    close(lfd);
    return retInt(total);
XW_END

static int64_t ftpStoreBytesImpl(const std::shared_ptr<FtpSession>& fs, const std::string& remote, const std::string& data, bool append) {
    expectCode(fs->sendCmd("TYPE I"), {200}, "TYPE I");
    FtpDataOpen tr = ftpOpenData(fs, std::string(append ? "APPE " : "STOR ") + remote);
    try {
        if (!data.empty()) tr.data->writeAll(data.data(), data.size(), fs->timeoutMs);
        ftpFinishData(fs, tr);
    } catch (...) {
        tr.data->closeStream();
        throw;
    }
    return (int64_t)data.size();
}

XW_FN(fn_ftp_stor_bytes)
    need(argc, 3, "ftp_stor_bytes");
    auto fs = getFtp(toInt(args[0]));
    return retInt(ftpStoreBytesImpl(fs, toStr(args[1]), toBytes(args[2]), optBool(args, argc, 3, false)));
XW_END

static int64_t ftpStoreFileImpl(const std::shared_ptr<FtpSession>& fs, const std::string& localPath,
                                const std::string& remote, bool append) {
    int lfd = ::open(localPath.c_str(), O_RDONLY);
    if (lfd < 0) failOSError("打开本地文件 " + localPath);
    int64_t total = 0;
    try {
        expectCode(fs->sendCmd("TYPE I"), {200}, "TYPE I");
        FtpDataOpen tr = ftpOpenData(fs, std::string(append ? "APPE " : "STOR ") + remote);
        try {
            char buf[32768];
            for (;;) {
                ssize_t n = ::read(lfd, buf, sizeof buf);
                if (n < 0) { if (errno == EINTR) continue; failOSError("读取本地文件"); }
                if (n == 0) break;
                tr.data->writeAll(buf, (size_t)n, fs->timeoutMs);
                total += n;
            }
            ftpFinishData(fs, tr);
        } catch (...) {
            tr.data->closeStream();
            throw;
        }
    } catch (...) {
        close(lfd);
        throw;
    }
    close(lfd);
    return total;
}

XW_FN(fn_ftp_stor_file)
    // ftp_stor_file(ftp, remote_path, local_path, append=false)
    need(argc, 3, "ftp_stor_file");
    auto fs = getFtp(toInt(args[0]));
    return retInt(ftpStoreFileImpl(fs, toStr(args[2]), toStr(args[1]), optBool(args, argc, 3, false)));
XW_END

XW_FN(fn_ftp_upload)
    // ftp_upload(ftp, local_path, remote_path, append=false)
    need(argc, 3, "ftp_upload");
    auto fs = getFtp(toInt(args[0]));
    return retInt(ftpStoreFileImpl(fs, toStr(args[1]), toStr(args[2]), optBool(args, argc, 3, false)));
XW_END

XW_FN(fn_ftp_quit)
    need(argc, 1, "ftp_quit");
    int64_t h = toInt(args[0]);
    auto fs = getFtp(h);
    if (fs->ctrl) {
        try { fs->sendCmd("QUIT"); } catch (...) {}
    }
    fs->closeAll();
    return retBool(g_ftpTable.remove(h));
XW_END

XW_FN(fn_ftp_close)
    need(argc, 1, "ftp_close");
    int64_t h = toInt(args[0]);
    auto fs = getFtp(h);
    fs->closeAll();
    return retBool(g_ftpTable.remove(h));
XW_END

} // namespace sk
