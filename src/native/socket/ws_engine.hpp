// ws_engine.hpp - RFC 6455 WebSocket 协议引擎（C++ 移植并增强自用户提供的 ws.c）
// 保留原实现的：自含 SHA1/base64、canonical Sec-WebSocket-Key 校验、HTTP/1.1+ 与
// Upgrade/Connection/Version=13 校验、426 版本拒绝、7/16/64 位长度与非最短编码拒绝、
// 64 位长度 MSB 检查、RSV 检查、分片重组、close code / reason UTF-8 / text UTF-8 严格校验、
// 自动 pong 与协议错误自动 close(1002/1007/1009)。
// C++ 增强：
//   - 同时支持服务端角色（入站必须 masked、出站不 masked）与客户端角色（出站 masked、入站须 unmasked）
//   - 客户端出站掩码使用 OpenSSL RAND_bytes 随机生成
//   - CLOSING 状态下仍能接收对端 close 回包完成握手闭环；ping/pong 事件也可投递给上层
#pragma once
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace sk {

#define WS_OP_CONT   0x0
#define WS_OP_TEXT   0x1
#define WS_OP_BIN    0x2
#define WS_OP_CLOSE  0x8
#define WS_OP_PING   0x9
#define WS_OP_PONG   0xa

#define WS_STATE_OPEN     1
#define WS_STATE_CLOSING  2
#define WS_STATE_CLOSED   3

#define WS_MAXMSG_DEFAULT (1024 * 1024)

// ---------- 自 ws.c 移植的 SHA1 + base64（零外部依赖） ----------
typedef struct { unsigned h[5]; unsigned char b[64]; size_t n; unsigned long long len; } WsSha1;
inline unsigned wsRol(unsigned x, int k) { return (x << k) | (x >> (32 - k)); }
inline void wsSha1Block(WsSha1 *s, const unsigned char *p) {
    unsigned w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ((unsigned)p[i*4] << 24) | ((unsigned)p[i*4+1] << 16) |
               ((unsigned)p[i*4+2] << 8) | p[i*4+3];
    for (int i = 16; i < 80; i++) w[i] = wsRol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    unsigned a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        unsigned f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else { f = b ^ c ^ d; k = 0xca62c1d6; }
        unsigned t = wsRol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = wsRol(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
inline void wsSha1(const unsigned char *p, size_t n, unsigned char out[20]) {
    WsSha1 s; memset(&s, 0, sizeof s);
    s.h[0]=0x67452301; s.h[1]=0xefcdab89; s.h[2]=0x98badcfe;
    s.h[3]=0x10325476; s.h[4]=0xc3d2e1f0; s.len = n;
    while (n) {
        size_t k = 64 - s.n < n ? 64 - s.n : n;
        memcpy(s.b + s.n, p, k);
        s.n += k; p += k; n -= k;
        if (s.n == 64) { wsSha1Block(&s, s.b); s.n = 0; }
    }
    unsigned long long bits = s.len * 8;
    s.b[s.n++] = 0x80;
    if (s.n > 56) { memset(s.b + s.n, 0, 64 - s.n); wsSha1Block(&s, s.b); s.n = 0; }
    memset(s.b + s.n, 0, 56 - s.n);
    for (int i = 0; i < 8; i++) s.b[56 + i] = (unsigned char)(bits >> (56 - 8 * i));
    wsSha1Block(&s, s.b);
    for (int i = 0; i < 5; i++) {
        out[i*4] = (unsigned char)(s.h[i] >> 24); out[i*4+1] = (unsigned char)(s.h[i] >> 16);
        out[i*4+2] = (unsigned char)(s.h[i] >> 8); out[i*4+3] = (unsigned char)s.h[i];
    }
}
inline std::string wsB64(const unsigned char* in, int n) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size_t)n + 2) / 3 * 4);
    for (int i = 0; i < n; i += 3) {
        unsigned x = (unsigned)in[i] << 16;
        if (i + 1 < n) x |= (unsigned)in[i+1] << 8;
        if (i + 2 < n) x |= in[i+2];
        out += t[(x >> 18) & 63];
        out += t[(x >> 12) & 63];
        out += i + 1 < n ? t[(x >> 6) & 63] : '=';
        out += i + 2 < n ? t[x & 63] : '=';
    }
    return out;
}

inline bool strCaseEq(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}
inline bool strCaseContains(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return true;
    if (hay.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); i++) {
        bool ok = true;
        for (size_t j = 0; j < needle.size(); j++)
            if (tolower((unsigned char)hay[i+j]) != tolower((unsigned char)needle[j])) { ok = false; break; }
        if (ok) return true;
    }
    return false;
}

inline std::string wsHdrVal(const std::string& h, const std::string& key) {
    size_t pos = 0, kl = key.size();
    while (pos <= h.size()) {
        size_t e = h.find('\n', pos);
        size_t ln = (e == std::string::npos) ? (h.size() - pos) : (e - pos);
        if (ln >= kl + 1) {
            bool eq = true;
            for (size_t i = 0; i < kl; i++)
                if (tolower((unsigned char)h[pos+i]) != tolower((unsigned char)key[i])) { eq = false; break; }
            if (eq && h[pos + kl] == ':') {
                size_t vs = pos + kl + 1;
                while (vs < pos + ln && (h[vs] == ' ' || h[vs] == '\t')) vs++;
                size_t ve = pos + ln;
                while (ve > vs && (h[ve-1] == '\r' || h[ve-1] == ' ' || h[ve-1] == '\t')) ve--;
                return h.substr(vs, ve - vs);
            }
        }
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    return "";
}

inline bool wsCloseCodeValid(int code) {
    if (code < 1000 || code > 4999) return false;
    if (code == 1004 || code == 1005 || code == 1006 || code == 1015) return false;
    return true;
}

// canonical 16 字节 base64 key 校验（与原 ws.c 完全一致）
inline bool wsKeyValid(const std::string& k) {
    static const std::string t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (k.size() != 24 || k[22] != '=' || k[23] != '=') return false;
    int last = -1;
    for (int i = 0; i < 22; i++) {
        size_t p = t.find(k[i]);
        if (p == std::string::npos) return false;
        if (i == 21) last = (int)p;
    }
    return last >= 0 && (last & 0x0f) == 0;
}

inline bool wsHttpVersionOk(const std::string& headers) {
    size_t e = headers.find('\r');
    if (e == std::string::npos) e = headers.find('\n');
    std::string line = headers.substr(0, e == std::string::npos ? std::string::npos : std::min<size_t>(e, 256));
    return line.find("HTTP/1.1") != std::string::npos || line.find("HTTP/2") != std::string::npos ||
           line.find("HTTP/3") != std::string::npos;
}

// RFC 7936 子协议选择：服务端按客户端列表顺序选第一个精确匹配项（跳过仅大小写不同的重复配置）
inline std::string wsSelectProtocol(const std::string& headers, const std::string& cfgCsv) {
    std::string cfg = cfgCsv.empty() ? (getenv("QJSWEB_WS_PROTOCOLS") ? getenv("QJSWEB_WS_PROTOCOLS") : "") : cfgCsv;
    std::string list = wsHdrVal(headers, "Sec-WebSocket-Protocol");
    if (list.empty() || cfg.empty()) return "";
    std::vector<std::string> cfgs, items;
    size_t pos = 0;
    while (pos <= cfg.size()) {
        size_t c = cfg.find(',', pos);
        std::string p = cfg.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
        size_t a = p.find_first_not_of(" \t"), b = p.find_last_not_of(" \t");
        p = (a == std::string::npos) ? "" : p.substr(a, b - a + 1);
        if (!p.empty()) {
            bool dup = false;
            for (auto& ex : cfgs) if (strCaseEq(ex, p)) { dup = true; break; }
            if (!dup) cfgs.push_back(p);
        }
        if (c == std::string::npos) break;
        pos = c + 1;
    }
    pos = 0;
    while (pos <= list.size()) {
        size_t c = list.find(',', pos);
        std::string p = list.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
        size_t a = p.find_first_not_of(" \t"), b = p.find_last_not_of(" \t");
        p = (a == std::string::npos) ? "" : p.substr(a, b - a + 1);
        if (!p.empty()) {
            for (auto& want : cfgs) if (want == p) return p;
        }
        if (c == std::string::npos) break;
        pos = c + 1;
    }
    return "";
}

inline std::string wsAcceptKeyFor(const std::string& key) {
    std::string raw = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char dg[20];
    wsSha1((const unsigned char*)raw.data(), raw.size(), dg);
    return wsB64(dg, 20);
}

struct WsHsResult { int rc; std::string accept; std::string protocol; };
// 返回与原 ws_handshake 一致：0 成功；-1 坏请求(400)；-2 版本不支持(426)
inline WsHsResult wsServerHandshakeCheck(const std::string& headers, const std::string& protocolsCsv = "") {
    WsHsResult r{0, "", ""};
    std::string key = wsHdrVal(headers, "Sec-WebSocket-Key");
    std::string up = wsHdrVal(headers, "Upgrade");
    std::string conn = wsHdrVal(headers, "Connection");
    std::string ver = wsHdrVal(headers, "Sec-WebSocket-Version");
    std::string host = wsHdrVal(headers, "Host");
    if (!wsHttpVersionOk(headers) || host.empty()) { r.rc = -1; return r; }
    if (!wsKeyValid(key) || !strCaseEq(up, "websocket") || !strCaseContains(conn, "upgrade")) { r.rc = -1; return r; }
    if (ver != "13") { r.rc = -2; return r; }
    r.accept = wsAcceptKeyFor(key);
    r.protocol = wsSelectProtocol(headers, protocolsCsv);
    return r;
}

inline std::string wsEncodeHead(int opcode, size_t n, bool fin, bool mask, const uint8_t maskKey[4]) {
    std::string o;
    o.push_back((char)((fin ? 0x80 : 0) | (opcode & 0x0f)));
    uint8_t mb = (uint8_t)(mask ? 0x80 : 0);
    if (n < 126) {
        o.push_back((char)(mb | n));
    } else if (n <= 0xffff) {
        o.push_back((char)(mb | 126));
        o.push_back((char)(n >> 8));
        o.push_back((char)n);
    } else {
        o.push_back((char)(mb | 127));
        for (int i = 0; i < 8; i++) o.push_back((char)((uint64_t)n >> (56 - 8 * i)));
    }
    if (mask) o.append((const char*)maskKey, 4);
    return o;
}

// 供测试/工具使用的帧编码（fin=1）
inline std::string wsBuildFrame(int opcode, const std::string& payload, bool mask, bool fin = true) {
    uint8_t mk[4] = {0, 0, 0, 0};
    if (mask) RAND_bytes(mk, 4);
    std::string out = wsEncodeHead(opcode, payload.size(), fin, mask, mk);
    if (mask) {
        for (size_t i = 0; i < payload.size(); i++)
            out.push_back((char)((uint8_t)payload[i] ^ mk[i & 3]));
    } else {
        out += payload;
    }
    return out;
}

inline size_t wsFrameLen(const char* p, size_t n) {
    if (n < 2) return 0;
    const uint8_t* b = (const uint8_t*)p;
    unsigned long long l = b[1] & 0x7f;
    size_t h = 2;
    if (l == 126) { if (n < 4) return 0; l = ((unsigned long long)b[2] << 8) | b[3]; h = 4; }
    else if (l == 127) {
        if (n < 10) return 0;
        l = 0; for (int i = 0; i < 8; i++) l = (l << 8) | b[2+i];
        h = 10;
    }
    if (b[1] & 0x80) h += 4;
    if (l > (unsigned long long)(SIZE_MAX - h)) return 0;
    return n >= h + (size_t)l ? h + (size_t)l : 0;
}

// UTF-8 合法性（与 ws.c 相同：禁过长编码、代理区、> U+10FFFF、裸续字节）
inline bool wsValidUtf8(const unsigned char* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned char c = s[i];
        if (c < 0x80) { i++; continue; }
        int k; unsigned int cp;
        if (c >= 0xc2 && c <= 0xdf) { k = 2; cp = c & 0x1f; }
        else if (c >= 0xe0 && c <= 0xef) { k = 3; cp = c & 0x0f; }
        else if (c >= 0xf0 && c <= 0xf4) { k = 4; cp = c & 0x07; }
        else return false;
        if (i + (size_t)k > n) return false;
        for (int j = 1; j < k; j++) {
            if ((s[i+j] & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (s[i+j] & 0x3f);
        }
        if (k == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) return false;
        if (k == 4 && (cp < 0x10000 || cp > 0x10ffff)) return false;
        i += (size_t)k;
    }
    return true;
}

struct WsEvent {
    int opcode = 0;
    std::string data;
    int code = 0;
    std::string reason;
};

// C++ 版 WSConn：等价于 ws_new/ws_feed/ws_send/ws_close 的状态机，输出通过 writeOut 回调交给底层流
struct WsProto {
    bool serverRole = true;
    size_t maxMsg = WS_MAXMSG_DEFAULT;
    int state = WS_STATE_OPEN;
    int closecode = 0;
    std::string inBuf;
    std::string msgBuf;
    int msgOp = 0;
    bool frag = false;
    long long msgsIn = 0, msgsOut = 0, bytesIn = 0, bytesOut = 0;
    std::deque<WsEvent> events;
    bool closeEventPushed = false;
    std::function<void(const char*, size_t)> writeOut;

    explicit WsProto(bool isServer, size_t maxMsgBytes = WS_MAXMSG_DEFAULT)
        : serverRole(isServer), maxMsg(maxMsgBytes) {}

    void writeRaw(const std::string& s) {
        if (writeOut) writeOut(s.data(), s.size());
    }

    void emit(int opcode, const void* p, size_t n, bool fin) {
        if (state != WS_STATE_OPEN && state != WS_STATE_CLOSING) return;
        std::string frame = wsBuildFrame(opcode, std::string((const char*)p, n), !serverRole, fin);
        writeRaw(frame);
        msgsOut++;
        bytesOut += (long long)frame.size();
    }

    int send(int opcode, const void* p, size_t n, bool fin = true) {
        if (state != WS_STATE_OPEN) return -1;
        if (opcode != WS_OP_CONT && opcode != WS_OP_TEXT && opcode != WS_OP_BIN) return -2;
        if ((opcode == WS_OP_TEXT) && !wsValidUtf8((const unsigned char*)p, n)) {
            return -3; // 本地主动发无效 UTF-8 text：拒绝但不关闭连接
        }
        emit(opcode, p, n, fin);
        return 0;
    }

    int ping(const void* p, size_t n) {
        if (state != WS_STATE_OPEN) return -1;
        emit(WS_OP_PING, p, n > 125 ? 125 : n, true);
        return 0;
    }
    int pong(const void* p, size_t n) {
        if (state != WS_STATE_OPEN && state != WS_STATE_CLOSING) return -1;
        emit(WS_OP_PONG, p, n > 125 ? 125 : n, true);
        return 0;
    }

    int close(int code, const std::string& reason) {
        if (state != WS_STATE_OPEN) return -1;
        if (code > 0 && !wsCloseCodeValid(code)) code = 1002;
        std::string b;
        if (code > 0) {
            b.push_back((char)(code >> 8));
            b.push_back((char)code);
            size_t rl = std::min<size_t>(reason.size(), 123);
            // 保证截断后仍是合法 UTF-8（从尾部回退未完成序列）
            while (rl > 0) {
                std::string sub = reason.substr(0, rl);
                if (wsValidUtf8((const unsigned char*)sub.data(), sub.size())) { b += sub; break; }
                rl--;
            }
        }
        emit(WS_OP_CLOSE, b.data(), b.size(), true);
        state = WS_STATE_CLOSING;
        closecode = code > 0 ? code : 1005;
        return 0;
    }

    void pushCloseEventOnce(int code, const std::string& reason) {
        if (closeEventPushed) return;
        closeEventPushed = true;
        WsEvent e;
        e.opcode = WS_OP_CLOSE;
        e.code = code;
        e.reason = reason;
        events.push_back(e);
    }

    void failProto(int code, const std::string& why) {
        if (state == WS_STATE_OPEN) {
            close(code, why);
            pushCloseEventOnce(code, why);
        }
    }

    void msgDone() {
        if (msgOp == WS_OP_TEXT && !wsValidUtf8((const unsigned char*)msgBuf.data(), msgBuf.size())) {
            failProto(1007, "invalid utf8");
        } else {
            msgsIn++;
            WsEvent e;
            e.opcode = msgOp;
            e.data = msgBuf;
            events.push_back(std::move(e));
        }
        msgBuf.clear();
        msgBuf.shrink_to_fit();
        frag = false;
        msgOp = 0;
    }

    bool msgAppend(const char* p, size_t n) {
        if (msgBuf.size() + n > maxMsg) return false;
        msgBuf.append(p, n);
        return true;
    }

    void feed(const void* data, size_t n) {
        if (!n) return;
        bytesIn += (long long)n;
        if (inBuf.size() + n > maxMsg * 2) { failProto(1009, "message too big"); return; }
        inBuf.append((const char*)data, n);

        while (state == WS_STATE_OPEN || state == WS_STATE_CLOSING) {
            if (inBuf.size() >= 3 && ((uint8_t)inBuf[1] & 0x7f) == 127 && ((uint8_t)inBuf[2] & 0x80)) {
                failProto(1002, "64-bit length msb");
                return;
            }
            size_t fl = wsFrameLen(inBuf.data(), inBuf.size());
            if (!fl) return;
            const uint8_t* b = (const uint8_t*)inBuf.data();
            bool fin = (b[0] & 0x80) != 0;
            int rsv = b[0] & 0x70;
            int op = b[0] & 0x0f;
            bool masked = (b[1] & 0x80) != 0;
            int lcode = b[1] & 0x7f;
            uint64_t len = (uint64_t)lcode;
            size_t h = 2;
            if (lcode == 126) { len = ((uint64_t)b[2] << 8) | b[3]; h = 4; }
            else if (lcode == 127) { len = 0; for (int i = 0; i < 8; i++) len = (len << 8) | b[2+i]; h = 10; }

            if ((lcode == 126 && len < 126) || (lcode == 127 && len <= 0xffff)) {
                failProto(1002, "non-minimal length"); return;
            }
            if (rsv) { failProto(1002, "rsv bits"); return; }
            // RFC 6455 §5.1 掩码方向校验
            if (serverRole && !masked) { failProto(1002, "client must mask"); return; }
            if (!serverRole && masked) { failProto(1002, "server must not mask"); return; }
            if ((op & 0x8) && (!fin || len > 125)) { failProto(1002, "control frame"); return; }
            if (len > maxMsg && !(op & 0x8)) { failProto(1009, "message too big"); return; }

            std::string payload((const char*)(b + h + (masked ? 4 : 0)), (size_t)len);
            if (masked) {
                const uint8_t* mk = b + h;
                for (size_t i = 0; i < (size_t)len; i++) payload[i] ^= (char)mk[i & 3];
            }
            inBuf.erase(0, fl);

            if (state == WS_STATE_CLOSING) {
                if (op == WS_OP_CLOSE) {
                    int code = len >= 2 ? (int)(((uint8_t)payload[0] << 8) | (uint8_t)payload[1]) : closecode;
                    state = WS_STATE_CLOSED;
                    if (!closecode) closecode = code;
                    pushCloseEventOnce(closecode, code == closecode ? payload.substr(std::min<size_t>(2, payload.size())) : "");
                    return;
                }
                continue; // CLOSING 下忽略非 close 帧
            }

            if (op == WS_OP_CLOSE) {
                if (len == 1) { failProto(1002, "close payload length"); return; }
                int code = len >= 2 ? (int)(((uint8_t)payload[0] << 8) | (uint8_t)payload[1]) : 1005;
                std::string why = len > 2 ? payload.substr(2) : "";
                if (len >= 2 && !wsCloseCodeValid(code)) { failProto(1002, "invalid close code"); return; }
                if (!why.empty() && !wsValidUtf8((const unsigned char*)why.data(), why.size())) {
                    failProto(1007, "invalid utf8 in close reason"); return;
                }
                // 回显 close（state 仍是 OPEN，emit 允许）后关闭
                emit(WS_OP_CLOSE, payload.data(), payload.size() > 125 ? 125 : payload.size(), true);
                state = WS_STATE_CLOSED;
                closecode = code;
                closeEventPushed = false; // 用真实收到的 close 事件投递一次
                pushCloseEventOnce(code, why);
                return;
            }
            if (op == WS_OP_PING) {
                pong(payload.data(), payload.size());
                WsEvent e; e.opcode = WS_OP_PING; e.data = payload; events.push_back(std::move(e));
            } else if (op == WS_OP_PONG) {
                WsEvent e; e.opcode = WS_OP_PONG; e.data = payload; events.push_back(std::move(e));
            } else if (op == WS_OP_TEXT || op == WS_OP_BIN) {
                if (frag) { failProto(1002, "nested fragment"); return; }
                msgOp = op; frag = true;
                if (!msgAppend(payload.data(), payload.size())) { failProto(1009, "message too big"); return; }
                if (fin) { msgDone(); if (state != WS_STATE_OPEN) return; }
            } else if (op == WS_OP_CONT) {
                if (!frag) { failProto(1002, "unexpected continuation"); return; }
                if (!msgAppend(payload.data(), payload.size())) { failProto(1009, "message too big"); return; }
                if (fin) { msgDone(); if (state != WS_STATE_OPEN) return; }
            } else {
                failProto(1002, "reserved opcode");
                return;
            }
        }
    }
};

} // namespace sk
