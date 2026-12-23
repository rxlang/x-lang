// fast_regex.h - 轻量级字节正则引擎（PEG 组合子等内部热路径使用）
// ---------------------------------------------------------------------------
// 目的：std::regex 在每次 regex_search 都要构造 match_results、走通用的
// NFA/DFS 状态机，实测在 PEG 解析里占比超过一半。这里实现一个覆盖常见
// ECMAScript 子集的回溯式字节码引擎（仅关心整体匹配长度，不取捕获组）：
//   · 支持：字面量、.、字符类 [...]（区间/取反/转义类 \d\w\s）、量词
//     * + ? {m} {m,} {m,n}（含懒惰后缀 ?）、分组 (...)/(?:...)、选择 |、
//     锚点 ^ $、词边界 \b \B、常用转义（\n\r\t\f\v\0 \xHH \u00XX）
//   · 不支持（compile 返回 nullptr，由调用方回退 std::regex，语义保持一致）：
//     捕获组反向引用、前后瞻、POSIX 字符类、非 ASCII 的 \u 转义、超大计数重复
//   · 语义：与 std::regex(pattern, ECMAScript) + match_continuous 对齐的
//     leftmost-first 回溯（贪婪量词先吃多、失败时回溯）；匹配范围 [start,len)，
//     ^ 锚定匹配起点（当前解析位置），$ 锚定字符串末尾。
//   · 匹配过程只用线程局部回溯栈，热路径零堆分配（首次扩容后复用）。
#pragma once
#include <cstdint>
#include <memory>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace lax {

class FastRegex {
public:
    struct CharSet {
        uint64_t w[4] = {0, 0, 0, 0};
        inline void setBit(unsigned char c) { w[c >> 6] |= (1ULL << (c & 63)); }
        inline bool test(unsigned char c) const { return (w[c >> 6] >> (c & 63)) & 1ULL; }
        inline void addRange(unsigned char a, unsigned char b) {
            for (unsigned c = a; c <= b; c++) setBit((unsigned char)c);
        }
        inline void invert() { for (int i = 0; i < 4; i++) w[i] = ~w[i]; }
    };

    static inline const CharSet& digitSet() {
        static const CharSet s = [] {
            CharSet x;
            x.addRange('0', '9');
            return x;
        }();
        return s;
    }
    static inline const CharSet& wordSet() {
        static const CharSet s = [] {
            CharSet x;
            x.addRange('A', 'Z');
            x.addRange('a', 'z');
            x.addRange('0', '9');
            x.setBit('_');
            return x;
        }();
        return s;
    }
    static inline const CharSet& spaceSet() {
        static const CharSet s = [] {
            CharSet x;
            x.setBit(' ');
            x.setBit('\t');
            x.setBit('\n');
            x.setBit('\r');
            x.setBit('\f');
            x.setBit('\v');
            return x;
        }();
        return s;
    }

    enum Op : uint8_t {
        CHAR, CLASS, ANY, SPLIT, JMP, MATCH, SAVE, LOOPNEXT,
        ASTART, AEND, WBOUND, NWBOUND,
    };
    struct Inst {
        uint8_t op;
        uint8_t c;
        uint16_t pad;
        uint32_t x;
        uint32_t y;
    };
    struct Node {
        enum Kind : uint8_t {
            EMPTY, CH, CLS, ANY_CH, SEQ, ALT, REP, START, END, WB, NWB,
        };
        Kind kind = EMPTY;
        uint8_t ch = 0;
        uint32_t cls = 0;
        std::vector<uint32_t> kids;
        int min = 0, max = -1;
        bool greedy = true;
    };

    std::vector<Inst> code;
    std::vector<CharSet> classes;   // 本实例独占的字符类（索引与 code 对应）

    static std::shared_ptr<FastRegex> compile(const std::string& pat);

    // 返回匹配结束偏移（字节）；不匹配返回 -1。
    int64_t match(const char* data, size_t len, size_t start) const;

private:
    struct Parser {
        const std::string& p;
        size_t i = 0;
        bool ok = true;
        int depth = 0;
        std::vector<Node> nodes;
        FastRegex* out;
        explicit Parser(const std::string& pat, FastRegex* o) : p(pat), out(o) {}

        uint32_t add(Node n) {
            nodes.push_back(std::move(n));
            return (uint32_t)(nodes.size() - 1);
        }
        bool eof() const { return i >= p.size(); }
        uint32_t parseAlt();
        uint32_t parseSeq();
        uint32_t parseRepeat();
        uint32_t parseAtom();
        bool parseQuantifier(Node& n);
        uint32_t parseClassNode();
        bool parseClassItem(CharSet& cs, bool& single, unsigned char& ch);
        bool parseEscapeOutside(Node& n);
        bool parseEscapeItem(CharSet& cs, bool& single, unsigned char& ch);
        bool parseHex(int digits, unsigned& val);
        bool emit(uint32_t node, std::vector<Inst>& code, int& slotCount);
        uint32_t emitInst(std::vector<Inst>& code, uint8_t op, uint32_t x = 0, uint32_t y = 0,
                          uint8_t c = 0);
    };
};

inline uint32_t FastRegex::Parser::emitInst(std::vector<Inst>& code, uint8_t op,
                                            uint32_t x, uint32_t y, uint8_t c) {
    Inst in;
    in.op = op;
    in.c = c;
    in.pad = 0;
    in.x = x;
    in.y = y;
    code.push_back(in);
    return (uint32_t)(code.size() - 1);
}

inline bool FastRegex::Parser::parseHex(int digits, unsigned& val) {
    val = 0;
    for (int k = 0; k < digits; k++) {
        if (i >= p.size()) return false;
        char c = p[i++];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return false;
        val = val * 16 + (unsigned)d;
    }
    return true;
}

inline bool FastRegex::Parser::parseEscapeItem(CharSet& cs, bool& single, unsigned char& ch) {
    if (i >= p.size()) { ok = false; return false; }
    char c = p[i++];
    single = false;
    switch (c) {
        case 'd': for (int k = 0; k < 4; k++) cs.w[k] |= digitSet().w[k]; return true;
        case 'D': for (int k = 0; k < 4; k++) cs.w[k] |= ~digitSet().w[k]; return true;
        case 'w': for (int k = 0; k < 4; k++) cs.w[k] |= wordSet().w[k]; return true;
        case 'W': for (int k = 0; k < 4; k++) cs.w[k] |= ~wordSet().w[k]; return true;
        case 's': for (int k = 0; k < 4; k++) cs.w[k] |= spaceSet().w[k]; return true;
        case 'S': for (int k = 0; k < 4; k++) cs.w[k] |= ~spaceSet().w[k]; return true;
        case 'n': ch = '\n'; single = true; return true;
        case 'r': ch = '\r'; single = true; return true;
        case 't': ch = '\t'; single = true; return true;
        case 'f': ch = '\f'; single = true; return true;
        case 'v': ch = '\v'; single = true; return true;
        case '0': ch = '\0'; single = true; return true;
        case 'b': ch = '\b'; single = true; return true;   // 类内退格
        case 'x': {
            unsigned v = 0;
            if (!parseHex(2, v)) { ok = false; return false; }
            ch = (unsigned char)v;
            single = true;
            return true;
        }
        case 'u': {
            unsigned v = 0;
            if (!parseHex(4, v) || v > 0x7F) { ok = false; return false; }
            ch = (unsigned char)v;
            single = true;
            return true;
        }
        case 'c': ok = false; return false;   // libstdc++ 行为差异较大：回退 std::regex
        default: {
            unsigned char uc = (unsigned char)c;
            // 字母但未识别的转义可能语义特殊：交回 std::regex
            if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z')) { ok = false; return false; }
            ch = uc;
            single = true;
            return true;
        }
    }
}

inline bool FastRegex::Parser::parseEscapeOutside(Node& n) {
    if (i >= p.size()) { ok = false; return false; }
    char c = p[i++];
    switch (c) {
        case 'd': case 'D': case 'w': case 'W': case 's': case 'S': {
            CharSet cs;
            bool single; unsigned char ch;
            i--;   // 回退让 parseEscapeItem 统一处理
            if (!parseEscapeItem(cs, single, ch)) return false;
            n.kind = Node::CLS;
            int idx = (int)out->classes.size();
            out->classes.push_back(cs);
            n.cls = (uint32_t)idx;
            return true;
        }
        case 'b': n.kind = Node::WB; return true;
        case 'B': n.kind = Node::NWB; return true;
        case 'n': n.kind = Node::CH; n.ch = '\n'; return true;
        case 'r': n.kind = Node::CH; n.ch = '\r'; return true;
        case 't': n.kind = Node::CH; n.ch = '\t'; return true;
        case 'f': n.kind = Node::CH; n.ch = '\f'; return true;
        case 'v': n.kind = Node::CH; n.ch = '\v'; return true;
        case '0': n.kind = Node::CH; n.ch = '\0'; return true;
        case 'x': {
            unsigned v = 0;
            if (!parseHex(2, v)) { ok = false; return false; }
            n.kind = Node::CH; n.ch = (unsigned char)v; return true;
        }
        case 'u': {
            unsigned v = 0;
            if (!parseHex(4, v) || v > 0x7F) { ok = false; return false; }
            n.kind = Node::CH; n.ch = (unsigned char)v; return true;
        }
        case 'c': ok = false; return false;   // libstdc++ 行为差异较大：回退 std::regex
        default: {
            if (c >= '1' && c <= '9') { ok = false; return false; }   // 反向引用不支持
            unsigned char uc = (unsigned char)c;
            if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z')) { ok = false; return false; }
            n.kind = Node::CH; n.ch = uc; return true;
        }
    }
}

inline bool FastRegex::Parser::parseClassItem(CharSet& cs, bool& single, unsigned char& ch) {
    if (i >= p.size()) { ok = false; return false; }
    char c = p[i];
    if (c == '\\') { i++; return parseEscapeItem(cs, single, ch); }
    // POSIX 字符类 [:alpha:] 等不支持，回退
    if (c == '[' && i + 1 < p.size() && (p[i + 1] == ':' || p[i + 1] == '.' || p[i + 1] == '=')) {
        ok = false;
        return false;
    }
    i++;
    ch = (unsigned char)c;
    single = true;
    return true;
}

inline uint32_t FastRegex::Parser::parseClassNode() {
    // 调用时 p[i] == '['
    i++;
    bool neg = false;
    if (i < p.size() && p[i] == '^') { neg = true; i++; }
    if (i < p.size() && p[i] == ']') { ok = false; return 0; }   // 空类/首字符 ]：交回 std
    CharSet cs;
    bool any = false;
    while (i < p.size() && p[i] != ']') {
        if (++depth > 64) { ok = false; return 0; }
        bool single = false;
        unsigned char ch = 0;
        CharSet item;
        if (!parseClassItem(item, single, ch)) return 0;
        depth--;
        if (!single && i + 1 < p.size() && p[i] == '-' && p[i + 1] != ']') {
            ok = false;
            return 0;   // 如 [\d-a] 之类：交回 std::regex
        }
        if (single && i + 1 < p.size() && p[i] == '-' && p[i + 1] != ']') {
            i++;   // '-'
            bool single2 = false;
            unsigned char ch2 = 0;
            CharSet item2;
            if (!parseClassItem(item2, single2, ch2)) return 0;
            if (!single2 || ch > ch2) { ok = false; return 0; }
            cs.addRange(ch, ch2);
        } else if (single) {
            cs.setBit(ch);
        } else {
            for (int k = 0; k < 4; k++) cs.w[k] |= item.w[k];
        }
        any = true;
    }
    if (i >= p.size() || p[i] != ']' || !any) { ok = false; return 0; }
    i++;   // ']'
    if (neg) cs.invert();
    Node n;
    n.kind = Node::CLS;
    int idx = (int)out->classes.size();
    out->classes.push_back(cs);
    n.cls = (uint32_t)idx;
    return add(std::move(n));
}

inline uint32_t FastRegex::Parser::parseAtom() {
    if (eof()) { ok = false; return 0; }
    char c = p[i];
    if (c == '(') {
        i++;
        if (i < p.size() && p[i] == '?') {
            if (i + 1 < p.size() && p[i + 1] == ':') {
                i += 2;
            } else {
                ok = false;   // 前后瞻/命名组等：回退 std::regex
                return 0;
            }
        }
        if (++depth > 64) { ok = false; return 0; }
        uint32_t inner = parseAlt();
        depth--;
        if (!ok) return 0;
        if (i >= p.size() || p[i] != ')') { ok = false; return 0; }
        i++;
        return inner;
    }
    if (c == '[') return parseClassNode();
    if (c == '.') { i++; Node n; n.kind = Node::ANY_CH; return add(std::move(n)); }
    if (c == '^') { i++; Node n; n.kind = Node::START; return add(std::move(n)); }
    if (c == '$') { i++; Node n; n.kind = Node::END; return add(std::move(n)); }
    if (c == '\\') {
        i++;
        Node n;
        if (!parseEscapeOutside(n)) return 0;
        return add(std::move(n));
    }
    if (c == ')' || c == '|' || c == '*' || c == '+' || c == '?' || c == '{') {
        ok = false;
        return 0;
    }
    i++;
    Node n;
    n.kind = Node::CH;
    n.ch = (unsigned char)c;
    return add(std::move(n));
}

inline bool FastRegex::Parser::parseQuantifier(Node& n) {
    if (eof()) return false;
    char c = p[i];
    int mn = 0, mx = -1;
    if (c == '*') { mn = 0; mx = -1; i++; }
    else if (c == '+') { mn = 1; mx = -1; i++; }
    else if (c == '?') { mn = 0; mx = 1; i++; }
    else if (c == '{') {
        size_t save = i;
        i++;
        int a = 0, digits = 0;
        while (i < p.size() && p[i] >= '0' && p[i] <= '9') {
            a = a * 10 + (p[i] - '0');
            if (++digits > 4 || a > 200) break;
            i++;
        }
        if (digits == 0) { i = save; return false; }
        int b = a;
        bool unbounded = false;
        if (i < p.size() && p[i] == ',') {
            i++;
            if (i < p.size() && p[i] == '}') {
                unbounded = true;
            } else {
                b = 0; digits = 0;
                while (i < p.size() && p[i] >= '0' && p[i] <= '9') {
                    b = b * 10 + (p[i] - '0');
                    if (++digits > 4 || b > 200) break;
                    i++;
                }
                if (digits == 0) { i = save; return false; }
            }
        }
        if (i >= p.size() || p[i] != '}') { i = save; return false; }
        if (a > 100 || (!unbounded && b > 200) || (!unbounded && b < a)) { ok = false; return false; }
        i++;
        mn = a;
        mx = unbounded ? -1 : b;
    } else {
        return false;
    }
    n.min = mn;
    n.max = mx;
    n.greedy = true;
    if (i < p.size() && p[i] == '?') { n.greedy = false; i++; }
    // 连续量词（如 a**）非法
    if (i < p.size() && (p[i] == '*' || p[i] == '+' || p[i] == '?' || p[i] == '{')) {
        ok = false;
        return false;
    }
    return true;
}

inline uint32_t FastRegex::Parser::parseRepeat() {
    uint32_t base = parseAtom();
    if (!ok) return 0;
    if (eof()) return base;
    char c = p[i];
    if (c != '*' && c != '+' && c != '?' && c != '{') return base;
    Node rep;
    if (!parseQuantifier(rep)) return base;   // 不是合法计数（{ 视作字面）由外层处理
    if (!ok) return 0;
    rep.kind = Node::REP;
    rep.kids.push_back(base);
    return add(std::move(rep));
}

inline uint32_t FastRegex::Parser::parseSeq() {
    std::vector<uint32_t> kids;
    while (!eof() && p[i] != ')' && p[i] != '|') {
        uint32_t n = parseRepeat();
        if (!ok) return 0;
        kids.push_back(n);
        if (kids.size() > 4096) { ok = false; return 0; }
    }
    if (kids.empty()) {
        Node n;
        n.kind = Node::EMPTY;
        return add(std::move(n));
    }
    if (kids.size() == 1) return kids[0];
    // 折叠嵌套 seq
    std::vector<uint32_t> flat;
    flat.reserve(kids.size());
    for (uint32_t k : kids) {
        if (nodes[k].kind == Node::SEQ)
            flat.insert(flat.end(), nodes[k].kids.begin(), nodes[k].kids.end());
        else
            flat.push_back(k);
    }
    Node n;
    n.kind = Node::SEQ;
    n.kids = std::move(flat);
    return add(std::move(n));
}

inline uint32_t FastRegex::Parser::parseAlt() {
    uint32_t first = parseSeq();
    if (!ok) return 0;
    if (eof() || p[i] != '|') return first;
    std::vector<uint32_t> kids;
    kids.push_back(first);
    while (!eof() && p[i] == '|') {
        i++;
        uint32_t next = parseSeq();
        if (!ok) return 0;
        kids.push_back(next);
    }
    Node n;
    n.kind = Node::ALT;
    n.kids = std::move(kids);
    return add(std::move(n));
}

inline bool FastRegex::Parser::emit(uint32_t nodeIdx, std::vector<Inst>& c, int& slotCount) {
    const Node& n = nodes[nodeIdx];
    switch (n.kind) {
        case Node::EMPTY:
            return true;
        case Node::CH:
            emitInst(c, CHAR, 0, 0, n.ch);
            return true;
        case Node::CLS:
            emitInst(c, CLASS, n.cls, 0);
            return true;
        case Node::ANY_CH:
            emitInst(c, ANY);
            return true;
        case Node::START:
            emitInst(c, ASTART);
            return true;
        case Node::END:
            emitInst(c, AEND);
            return true;
        case Node::WB:
            emitInst(c, WBOUND);
            return true;
        case Node::NWB:
            emitInst(c, NWBOUND);
            return true;
        case Node::SEQ:
            for (uint32_t k : n.kids)
                if (!emit(k, c, slotCount)) return false;
            return true;
        case Node::ALT: {
            std::vector<uint32_t> jmps;
            for (size_t bi = 0; bi < n.kids.size(); bi++) {
                if (bi + 1 < n.kids.size()) {
                    uint32_t sp = emitInst(c, SPLIT);
                    uint32_t bodyStart = (uint32_t)c.size();
                    if (!emit(n.kids[bi], c, slotCount)) return false;
                    uint32_t jmp = emitInst(c, JMP);
                    jmps.push_back(jmp);
                    uint32_t altStart = (uint32_t)c.size();
                    c[sp].x = bodyStart;
                    c[sp].y = altStart;
                } else {
                    if (!emit(n.kids[bi], c, slotCount)) return false;
                }
            }
            uint32_t end = (uint32_t)c.size();
            for (uint32_t j : jmps) c[j].x = end;
            return true;
        }
        case Node::REP: {
            uint32_t base = n.kids[0];
            for (int r = 0; r < n.min; r++) {
                if (!emit(base, c, slotCount)) return false;
                if (c.size() > 4096) return false;
            }
            if (n.max == n.min) return true;
            if (n.max < 0) {
                if (slotCount >= 64) return false;
                int slot = slotCount++;
                uint32_t L1 = (uint32_t)c.size();
                emitInst(c, SAVE, (uint32_t)slot);
                uint32_t sp = emitInst(c, SPLIT);
                uint32_t Lbody = (uint32_t)c.size();
                if (!emit(base, c, slotCount)) return false;
                if (c.size() > 4096) return false;
                // 有进展跳回循环头，否则落到出口（紧跟其后）
                emitInst(c, LOOPNEXT, (uint32_t)slot, L1);
                uint32_t Lexit = (uint32_t)c.size();
                c[sp].x = n.greedy ? Lbody : Lexit;
                c[sp].y = n.greedy ? Lexit : Lbody;
                return true;
            }
            // 有界可选重复：k = max - min 个嵌套可选
            int k = n.max - n.min;
            std::vector<uint32_t> splits;
            std::vector<uint32_t> bodies;
            for (int r = 0; r < k; r++) {
                uint32_t sp = emitInst(c, SPLIT);
                uint32_t Lbody = (uint32_t)c.size();
                if (!emit(base, c, slotCount)) return false;
                if (c.size() > 4096) return false;
                splits.push_back(sp);
                bodies.push_back(Lbody);
            }
            uint32_t Lexit = (uint32_t)c.size();
            for (size_t r = 0; r < splits.size(); r++) {
                c[splits[r]].x = n.greedy ? bodies[r] : Lexit;
                c[splits[r]].y = n.greedy ? Lexit : bodies[r];
            }
            return true;
        }
    }
    return false;
}

inline std::shared_ptr<FastRegex> FastRegex::compile(const std::string& pat) {
    auto fr = std::make_shared<FastRegex>();
    Parser ps(pat, fr.get());
    uint32_t root = ps.parseAlt();
    if (!ps.ok || !ps.eof()) return nullptr;
    int slots = 0;
    if (!ps.emit(root, fr->code, slots)) return nullptr;
    if (fr->code.size() > 4096) return nullptr;
    fr->code.push_back(Inst{MATCH, 0, 0, 0, 0});
    return fr;
}

inline int64_t FastRegex::match(const char* data, size_t len, size_t start) const {
    if (code.empty()) return -1;
    // 线程本地回溯栈：容量复用；匹配结束即清空，重入安全（match 内不回调脚本）
    struct BT { uint32_t pc; size_t pos; };
    thread_local std::vector<BT> bt;
    bt.clear();
    uint32_t slots[64];
    uint32_t pc = 0;
    size_t pos = start;
    auto isWord = [](unsigned char c) -> bool {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_';
    };
    for (;;) {
        const Inst& in = code[pc];
        bool fail = false;
        switch (in.op) {
            case CHAR:
                if (pos < len && (unsigned char)data[pos] == in.c) { pc++; pos++; }
                else fail = true;
                break;
            case CLASS:
                if (pos < len && classes[in.x].test((unsigned char)data[pos])) { pc++; pos++; }
                else fail = true;
                break;
            case ANY:
                if (pos < len && data[pos] != '\n' && data[pos] != '\r') { pc++; pos++; }
                else fail = true;
                break;
            case JMP:
                pc = in.x;
                break;
            case SPLIT:
                bt.push_back(BT{in.y, pos});
                pc = in.x;
                break;
            case SAVE:
                slots[in.x] = (uint32_t)pos;
                pc++;
                break;
            case LOOPNEXT:
                pc = (pos == (size_t)slots[in.x]) ? pc + 1 : in.y;
                break;
            case ASTART:
                if (pos == start) pc++; else fail = true;
                break;
            case AEND:
                if (pos == len) pc++; else fail = true;
                break;
            case WBOUND: {
                bool a = pos > start && isWord((unsigned char)data[pos - 1]);
                bool b = pos < len && isWord((unsigned char)data[pos]);
                if (a != b) pc++; else fail = true;
                break;
            }
            case NWBOUND: {
                bool a = pos > start && isWord((unsigned char)data[pos - 1]);
                bool b = pos < len && isWord((unsigned char)data[pos]);
                if (a == b) pc++; else fail = true;
                break;
            }
            case MATCH:
                return (int64_t)pos;
            default:
                return -1;
        }
        if (fail) {
            if (bt.empty()) return -1;
            pc = bt.back().pc;
            pos = bt.back().pos;
            bt.pop_back();
        }
    }
}

}  // namespace lax
