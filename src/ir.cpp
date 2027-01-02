// ir.cpp - IR 指令解码、序列化、反汇编
#include "ir.h"
#include "obj.h"   // internUid：名字 id 与运行时共用一张表

namespace lax {

// ---------------------------------------------------------------- 指令信息
static const OpInfo INFOS[OP__COUNT] = {
    {"NOP", "none"}, {"POP", "none"}, {"DUP", "none"}, {"DUP2", "none"},
    {"PUSH_CONST", "u32"},
    {"LOAD_LOCAL", "u16"}, {"STORE_LOCAL", "u16"},
    {"LOAD_CELL", "u16"}, {"STORE_CELL", "u16"},
    {"LOAD_DEREF", "u16"}, {"STORE_DEREF", "u16"},
    {"LOAD_GLOBAL", "u32"}, {"STORE_GLOBAL", "u32"},
    {"LOAD_ATTR", "u32"}, {"STORE_ATTR", "u32"}, {"LOAD_METHOD", "u32"},
    {"LOAD_INDEX", "none"}, {"STORE_INDEX", "none"},
    {"CALL", "call"}, {"CALL_METHOD", "call"}, {"CALL_EXPAND", "call"},
    {"MAKE_FUNCTION", "makefn"}, {"MAKE_CLASS", "makeclass"}, {"MAKE_INTERFACE", "makeiface"},
    {"BUILD_LIST", "u16"}, {"BUILD_TUPLE", "u16"}, {"BUILD_SET", "u16"},
    {"BUILD_DICT", "u16"}, {"BUILD_OBJECT", "buildobj"}, {"BUILD_SLICE", "u8"},
    {"UNPACK_SEQUENCE", "u16"},
    {"JUMP", "i32"}, {"JUMP_IF_FALSE", "i32"}, {"JUMP_IF_TRUE", "i32"},
    {"JUMP_IF_FALSE_OR_POP", "i32"}, {"JUMP_IF_TRUE_OR_POP", "i32"},
    {"BINARY_ADD", "none"}, {"BINARY_SUB", "none"}, {"BINARY_MUL", "none"},
    {"BINARY_DIV", "none"}, {"BINARY_MOD", "none"}, {"BINARY_POW", "none"},
    {"BINARY_FLOORDIV", "none"}, {"BINARY_LSHIFT", "none"}, {"BINARY_RSHIFT", "none"},
    {"BINARY_BAND", "none"}, {"BINARY_BOR", "none"}, {"BINARY_BXOR", "none"},
    {"UNARY_NEG", "none"}, {"UNARY_POS", "none"}, {"UNARY_NOT", "none"},
    {"UNARY_INVERT", "none"},
    {"COMPARE_EQ", "none"}, {"COMPARE_NE", "none"}, {"COMPARE_LT", "none"},
    {"COMPARE_LE", "none"}, {"COMPARE_GT", "none"}, {"COMPARE_GE", "none"},
    {"COMPARE_IS", "none"}, {"COMPARE_IS_NOT", "none"},
    {"COMPARE_IN", "none"}, {"COMPARE_NOT_IN", "none"},
    {"GET_ITER", "none"}, {"FOR_ITER", "i32"},
    {"RETURN", "none"}, {"YIELD", "none"},
    {"ASSERT", "u8"}, {"IMPORT_MODULE", "u32"}, {"IMPORT_ATTR", "u32"},
    {"LOAD_LOCALS", "none"},
    {"TYPE_CHECK", "u32,u8"}, {"NON_NULL", "none"}, {"TYPEOF", "none"},
    {"CHAN_SEND", "none"}, {"CHAN_RECV", "none"},
    {"CHAN_TRY_RECV", "none"}, {"CHAN_TRY_SEND", "none"},
    {"GO", "none"}, {"DEFER", "none"}, {"AWAIT", "none"},
    {"PUSH_TRY", "u32"}, {"POP_TRY", "none"}, {"RAISE", "none"}, {"RERAISE", "none"},
    {"DELETE_NAME", "u32"}, {"DELETE_ATTR", "u32"}, {"DELETE_INDEX", "none"},
    {"DELETE_LOCAL", "u16"}, {"RESET_CELL", "u16"},
    {"HALT", "none"},
    {"MAKE_CONCEPT", "u32,u32"},
    {"IMPORT_STAR", "u32"},
    {"EXC_MATCH", "none"},
    {"SET_ATTRS", "u8,u16"},
    {"LOAD_METHOD_SOFT", "u32"},
    {"IMPORT_KIND", "u32,u8"},
    {"IMPORT_KIND_STAR", "u32,u8"},
};

const OpInfo& opInfo(uint8_t op) {
    static OpInfo unknown{"???", "none"};
    return op < OP__COUNT ? INFOS[op] : unknown;
}

static inline uint16_t rdU16(const uint8_t* p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static inline uint32_t rdU32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline int32_t rdI32(const uint8_t* p) { return (int32_t)rdU32(p); }

// 指令名（剖析用）
const char* opName(uint8_t op) {
    static const char* names[] = {
    "OP_NOP",
    "OP_POP",
    "OP_DUP",
    "OP_DUP2",
    "OP_PUSH_CONST",
    "OP_LOAD_LOCAL",
    "OP_STORE_LOCAL",
    "OP_LOAD_CELL",
    "OP_STORE_CELL",
    "OP_LOAD_DEREF",
    "OP_STORE_DEREF",
    "OP_LOAD_GLOBAL",
    "OP_STORE_GLOBAL",
    "OP_LOAD_ATTR",
    "OP_STORE_ATTR",
    "OP_LOAD_METHOD",
    "OP_LOAD_INDEX",
    "OP_STORE_INDEX",
    "OP_CALL",
    "OP_CALL_METHOD",
    "OP_CALL_EXPAND",
    "OP_MAKE_FUNCTION",
    "OP_MAKE_CLASS",
    "OP_MAKE_INTERFACE",
    "OP_BUILD_LIST",
    "OP_BUILD_TUPLE",
    "OP_BUILD_SET",
    "OP_BUILD_DICT",
    "OP_BUILD_OBJECT",
    "OP_BUILD_SLICE",
    "OP_UNPACK_SEQUENCE",
    "OP_JUMP",
    "OP_JUMP_IF_FALSE",
    "OP_JUMP_IF_TRUE",
    "OP_JUMP_IF_FALSE_OR_POP",
    "OP_JUMP_IF_TRUE_OR_POP",
    "OP_BINARY_ADD",
    "OP_BINARY_SUB",
    "OP_BINARY_MUL",
    "OP_BINARY_DIV",
    "OP_BINARY_MOD",
    "OP_BINARY_POW",
    "OP_BINARY_FLOORDIV",
    "OP_BINARY_LSHIFT",
    "OP_BINARY_RSHIFT",
    "OP_BINARY_BAND",
    "OP_BINARY_BOR",
    "OP_BINARY_BXOR",
    "OP_UNARY_NEG",
    "OP_UNARY_POS",
    "OP_UNARY_NOT",
    "OP_UNARY_INVERT",
    "OP_COMPARE_EQ",
    "OP_COMPARE_NE",
    "OP_COMPARE_LT",
    "OP_COMPARE_LE",
    "OP_COMPARE_GT",
    "OP_COMPARE_GE",
    "OP_COMPARE_IS",
    "OP_COMPARE_IS_NOT",
    "OP_COMPARE_IN",
    "OP_COMPARE_NOT_IN",
    "OP_GET_ITER",
    "OP_FOR_ITER",
    "OP_RETURN",
    "OP_YIELD",
    "OP_ASSERT",
    "OP_IMPORT_MODULE",
    "OP_IMPORT_ATTR",
    "OP_LOAD_LOCALS",
    "OP_TYPE_CHECK",
    "OP_NON_NULL",
    "OP_TYPEOF",
    "OP_CHAN_SEND",
    "OP_CHAN_RECV",
    "OP_CHAN_TRY_RECV",
    "OP_CHAN_TRY_SEND",
    "OP_GO",
    "OP_DEFER",
    "OP_AWAIT",
    "OP_PUSH_TRY",
    "OP_POP_TRY",
    "OP_RAISE",
    "OP_RERAISE",
    "OP_DELETE_NAME",
    "OP_DELETE_ATTR",
    "OP_DELETE_INDEX",
    "OP_DELETE_LOCAL",
    "OP_RESET_CELL",
    "OP_HALT",
    "OP_MAKE_CONCEPT",
    "OP_IMPORT_STAR",
    "OP_EXC_MATCH",
    "OP_SET_ATTRS",
    "OP_LOAD_METHOD_SOFT",
    "OP_IMPORT_KIND",
    "OP_IMPORT_KIND_STAR"
    };
    return op < sizeof(names)/sizeof(names[0]) ? names[op] : "?";
}

DecodedInsn decodeInsn(const uint8_t* code, size_t size, size_t ip) {
    DecodedInsn d;
    if (ip >= size) { d.op = OP__COUNT; d.length = 0; return d; }
    d.op = code[ip];
    const uint8_t* p = code + ip + 1;
    size_t left = size - ip - 1;
    auto need = [&](size_t n) -> bool { return left >= n; };

    switch (d.op) {
        case OP_PUSH_CONST:
        case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL:
        case OP_LOAD_ATTR: case OP_STORE_ATTR: case OP_LOAD_METHOD:
        case OP_LOAD_METHOD_SOFT:
        case OP_DELETE_NAME: case OP_DELETE_ATTR:
        case OP_PUSH_TRY:
            if (!need(4)) break;
            d.u32a = rdU32(p); d.length = 5; return d;
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_DELETE_LOCAL:
        case OP_LOAD_CELL: case OP_STORE_CELL: case OP_RESET_CELL:
        case OP_LOAD_DEREF: case OP_STORE_DEREF:
        case OP_BUILD_LIST: case OP_BUILD_TUPLE:
        case OP_BUILD_SET: case OP_BUILD_DICT:
        case OP_UNPACK_SEQUENCE:
            if (!need(2)) break;
            d.u16a = rdU16(p); d.length = 3; return d;
        case OP_CALL: case OP_CALL_METHOD: case OP_CALL_EXPAND: {
            if (!need(4)) break;
            d.u16a = rdU16(p);
            d.u16b = rdU16(p + 2);
            size_t off = 4;
            for (uint16_t i = 0; i < d.u16b; i++) {
                if (!need(off + 4)) break;
                d.varU32.push_back(rdU32(p + off));
                off += 4;
            }
            d.length = 1 + off;
            return d;
        }
        case OP_IMPORT_KIND: {
            // u32 name_idx, u8 kind
            if (!need(5)) break;
            d.u32a = rdU32(p);
            d.u8a = p[4];
            d.length = 6;
            return d;
        }
        case OP_IMPORT_KIND_STAR: {
            // u32 占位（模块已在栈上），u8 kind
            if (!need(5)) break;
            d.u32a = rdU32(p);
            d.u8a = p[4];
            d.length = 6;
            return d;
        }
        case OP_SET_ATTRS: {
            // u8 kind, u16 n
            if (!need(3)) break;
            d.u8a = p[0];
            d.u16a = rdU16(p + 1);
            d.length = 4;
            return d;
        }
        case OP_GO: case OP_DEFER: {
            // u8 isMethod, u16 npos, u16 nkw, nkw*u32
            if (!need(5)) break;
            d.u8a = p[0];
            d.u16a = rdU16(p + 1);
            d.u16b = rdU16(p + 3);
            size_t off = 5;
            for (uint16_t i = 0; i < d.u16b; i++) {
                if (!need(off + 4)) break;
                d.varU32.push_back(rdU32(p + off));
                off += 4;
            }
            d.length = 1 + off;
            return d;
        }
        case OP_MAKE_FUNCTION: {
            if (!need(8)) break;
            d.u32a = rdU32(p);
            d.u16a = rdU16(p + 4);
            d.u16b = rdU16(p + 6);
            size_t off = 8;
            for (uint16_t i = 0; i < d.u16b; i++) {
                if (!need(off + 4)) break;
                d.varU32.push_back(rdU32(p + off));
                off += 4;
            }
            d.length = 1 + off;
            return d;
        }
        case OP_MAKE_CLASS: {
            if (!need(8)) break;
            d.u32a = rdU32(p);
            d.u16a = rdU16(p + 4);
            d.u16b = rdU16(p + 6);
            size_t off = 8;
            for (uint16_t i = 0; i < d.u16b; i++) {
                if (!need(off + 4)) break;
                d.varU32.push_back(rdU32(p + off));
                off += 4;
            }
            d.length = 1 + off;
            return d;
        }
        case OP_MAKE_INTERFACE: {
            if (!need(6)) break;
            d.u32a = rdU32(p);
            d.u16a = rdU16(p + 4);
            size_t off = 6;
            for (uint16_t i = 0; i < d.u16a; i++) {
                if (!need(off + 4)) break;
                d.varU32.push_back(rdU32(p + off));
                off += 4;
            }
            d.length = 1 + off;
            return d;
        }
        case OP_IMPORT_MODULE:
        case OP_IMPORT_ATTR:
        case OP_IMPORT_STAR:
        case OP_TYPE_CHECK:
            if (d.op == OP_TYPE_CHECK) {
                if (!need(5)) break;
                d.u32a = rdU32(p); d.u8a = p[4]; d.length = 6; return d;
            }
            if (!need(4)) break;
            d.u32a = rdU32(p); d.length = 5; return d;
        case OP_MAKE_CONCEPT:
            if (!need(8)) break;
            d.u32a = rdU32(p); d.u32b = rdU32(p + 4); d.length = 9; return d;
        case OP_BUILD_OBJECT: {
            if (!need(2)) break;
            d.u16a = rdU16(p);
            size_t off = 2;
            for (uint16_t i = 0; i < d.u16a; i++) {
                if (!need(off + 4)) break;
                d.varU32.push_back(rdU32(p + off));
                off += 4;
            }
            d.length = 1 + off;
            return d;
        }
        case OP_BUILD_SLICE:
        case OP_ASSERT:
            if (!need(1)) break;
            d.u8a = p[0]; d.length = 2; return d;
        case OP_JUMP: case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
        case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP:
        case OP_FOR_ITER:
            if (!need(4)) break;
            d.i32a = rdI32(p); d.length = 5; return d;
        default:
            d.length = 1;
            return d;
    }
    // 数据不完整
    d.op = OP__COUNT;
    d.length = 0;
    return d;
}

// ---------------------------------------------------------------- IRProgram
void IRProgram::rebuildConstIndex() const {
    constInt.clear(); constFloat.clear(); constStr.clear();
    constBool[0] = constBool[1] = -1;
    constNone = -1;
    for (size_t i = 0; i < consts.size(); i++) {
        const auto& e = consts[i];
        uint32_t idx = (uint32_t)i;
        switch (e.type) {
            case KC_NONE: if (constNone < 0) constNone = (int32_t)idx; break;
            case KC_BOOL: {
                int k = e.b ? 1 : 0;
                if (constBool[k] < 0) constBool[k] = (int32_t)idx;
                break;
            }
            // emplace 只保留第一次出现的位置 —— 与原来的线性扫描「返回首个匹配」一致
            case KC_INT: constInt.emplace(e.i, idx); break;
            case KC_FLOAT: { uint64_t bits; memcpy(&bits, &e.d, 8); constFloat.emplace(bits, idx); break; }
            case KC_STR: constStr.emplace(e.s, idx); break;
        }
    }
    idxConstCount = consts.size();
}

uint32_t IRProgram::addConst(const IRConst& c) {
    if (idxConstCount != consts.size()) rebuildConstIndex();
    switch (c.type) {
        case KC_NONE: if (constNone >= 0) return (uint32_t)constNone; break;
        case KC_BOOL: {
            int k = c.b ? 1 : 0;
            if (constBool[k] >= 0) return (uint32_t)constBool[k];
            break;
        }
        case KC_INT: {
            auto it = constInt.find(c.i);
            if (it != constInt.end()) return it->second;
            break;
        }
        case KC_FLOAT: {
            uint64_t bits; memcpy(&bits, &c.d, 8);
            auto it = constFloat.find(bits);
            if (it != constFloat.end()) return it->second;
            break;
        }
        case KC_STR: {
            auto it = constStr.find(c.s);
            if (it != constStr.end()) return it->second;
            break;
        }
    }
    consts.push_back(c);
    uint32_t idx = (uint32_t)(consts.size() - 1);
    // 增量登记，避免下次又整表重建
    switch (c.type) {
        case KC_NONE: constNone = (int32_t)idx; break;
        case KC_BOOL: constBool[c.b ? 1 : 0] = (int32_t)idx; break;
        case KC_INT: constInt.emplace(c.i, idx); break;
        case KC_FLOAT: { uint64_t bits; memcpy(&bits, &c.d, 8); constFloat.emplace(bits, idx); break; }
        case KC_STR: constStr.emplace(c.s, idx); break;
    }
    idxConstCount = consts.size();
    return idx;
}
uint32_t IRProgram::addName(const std::string& n) {
    if (idxNameCount != names.size()) {
        nameIndex.clear();
        for (size_t i = 0; i < names.size(); i++)
            nameIndex.emplace(names[i], (uint32_t)i);   // 保留首次出现
        idxNameCount = names.size();
    }
    auto it = nameIndex.find(n);
    if (it != nameIndex.end()) return it->second;
    names.push_back(n);
    // nameIds 必须与 names 严格平行：属性访问的热路径靠它把名字索引
    // 直接换成 uid，少一次字符串哈希。
    nameIds.push_back(internUid(n));
    nameIndex.emplace(n, (uint32_t)(names.size() - 1));
    idxNameCount = names.size();
    return (uint32_t)(names.size() - 1);
}

// 反序列化的程序没有经过 addName，需要补一次（每个名字 intern 一次，
// 之后属性访问就只和整数打交道）。
void IRProgram::finalizeNameIds() {
    nameIds.resize(names.size());
    for (size_t i = 0; i < names.size(); i++) nameIds[i] = internUid(names[i]);
}
uint32_t IRProgram::addFunc(IRFunc f) {
    funcs.push_back(std::move(f));
    return (uint32_t)(funcs.size() - 1);
}

// ---------------------------------------------------------------- 序列化
namespace {
struct W {
    std::vector<uint8_t>& b;
    explicit W(std::vector<uint8_t>& buf) : b(buf) {}
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { b.push_back(v & 0xFF); b.push_back((v >> 8) & 0xFF); }
    void u32(uint32_t v) {
        b.push_back(v & 0xFF); b.push_back((v >> 8) & 0xFF);
        b.push_back((v >> 16) & 0xFF); b.push_back((v >> 24) & 0xFF);
    }
    void i64(int64_t v) {
        for (int i = 0; i < 8; i++) b.push_back((uint8_t)((v >> (i * 8)) & 0xFF));
    }
    void f64(double v) {
        uint64_t u; memcpy(&u, &v, 8);
        for (int i = 0; i < 8; i++) b.push_back((uint8_t)((u >> (i * 8)) & 0xFF));
    }
    void str(const std::string& s) { u32((uint32_t)s.size()); b.insert(b.end(), s.begin(), s.end()); }
    void bytes(const std::vector<uint8_t>& v) {
        u32((uint32_t)v.size());
        b.insert(b.end(), v.begin(), v.end());
    }
};
struct R {
    const uint8_t* p; size_t n; size_t off = 0;
    R(const uint8_t* data, size_t size) : p(data), n(size) {}
    void need(size_t k) {
        if (off + k > n) throw XError("IR 数据损坏（越界）");
    }
    uint8_t u8() { need(1); return p[off++]; }
    uint16_t u16() { need(2); uint16_t v = (uint16_t)(p[off] | (p[off+1] << 8)); off += 2; return v; }
    uint32_t u32() {
        need(4);
        uint32_t v = (uint32_t)p[off] | ((uint32_t)p[off+1] << 8) |
                     ((uint32_t)p[off+2] << 16) | ((uint32_t)p[off+3] << 24);
        off += 4; return v;
    }
    int64_t i64() {
        need(8);
        uint64_t v = 0;
        for (int i = 0; i < 8; i++) v |= (uint64_t)p[off + i] << (i * 8);
        off += 8; return (int64_t)v;
    }
    double f64() {
        uint64_t u = 0;
        need(8);
        for (int i = 0; i < 8; i++) u |= (uint64_t)p[off + i] << (i * 8);
        off += 8;
        double d; memcpy(&d, &u, 8);
        return d;
    }
    std::string str() {
        uint32_t len = u32();
        need(len);
        std::string s((const char*)(p + off), len);
        off += len;
        return s;
    }
    std::vector<uint8_t> bytes() {
        uint32_t len = u32();
        need(len);
        std::vector<uint8_t> v(p + off, p + off + len);
        off += len;
        return v;
    }
};
} // namespace

std::vector<uint8_t> serializeIR(const IRProgram& prog) {
    std::vector<uint8_t> b;
    W w(b);
    // magic + version
    const char magic[6] = {'L', 'A', 'X', 'I', 'R', '\0'};
    b.insert(b.end(), magic, magic + 6);
    w.u16(6);              // version（2: 异常处理器表；3: 模块 path；4: 包机制段；5: kwonlyStart；6: 位置表含列/span）
    w.u32(prog.flags);
    w.str(prog.source_name);
    w.u32(prog.main_func);

    // 常量池
    w.u32((uint32_t)prog.consts.size());
    for (auto& c : prog.consts) {
        w.u8(c.type);
        switch (c.type) {
            case KC_NONE: break;
            case KC_BOOL: w.u8(c.b ? 1 : 0); break;
            case KC_INT: w.i64(c.i); break;
            case KC_FLOAT: w.f64(c.d); break;
            case KC_STR: w.str(c.s); break;
        }
    }
    // 名字池
    w.u32((uint32_t)prog.names.size());
    for (auto& s : prog.names) w.str(s);

    // 函数表
    w.u32((uint32_t)prog.funcs.size());
    for (auto& f : prog.funcs) {
        w.u32(f.name_idx);
        w.u8(f.flags);
        w.u16(f.n_params);
        w.u16(f.n_locals);
        w.u16(f.n_cells);
        w.u16(f.n_free);
        w.u32((uint32_t)f.free_names.size());
        for (auto n : f.free_names) w.u32(n);
        w.u32((uint32_t)f.cell_names.size());
        for (auto n : f.cell_names) w.u32(n);
        w.u32((uint32_t)f.local_names.size());
        for (auto n : f.local_names) w.u32(n);
        w.u32(f.line);
        w.bytes(f.code);
        w.u32((uint32_t)f.param_anno_idx.size());
        for (auto a : f.param_anno_idx) w.u32(a);
        w.u32(f.return_anno_idx);
        w.u32(f.doc_idx);
        w.u32((uint32_t)f.type_params.size());
        for (auto& t : f.type_params) w.str(t);
        w.u32((uint32_t)f.lineTable.size());
        for (auto& lp : f.lineTable) {
            w.u32(lp.ip); w.u32(lp.line); w.u32(lp.col);
            w.u32(lp.endLine); w.u32(lp.endCol);
        }
        // 异常处理器表（version 2）
        w.u32((uint32_t)f.excTable.size());
        for (auto& e : f.excTable) {
            w.u32(e.start); w.u32(e.end); w.u32(e.target);
            w.u32(e.typeIdx);
        }
        w.u16(f.kwonlyStart);   // version 5：仅关键字参数起始 slot
    }
    // 类表
    w.u32((uint32_t)prog.classes.size());
    for (auto& c : prog.classes) {
        w.u32(c.name_idx);
        w.u8(c.flags);
        w.u32(c.body_func);
        w.u32(c.line);
        w.u32((uint32_t)c.interfaces.size());
        for (auto& i : c.interfaces) w.str(i);
        w.u32((uint32_t)c.varAnnots.size());
        for (auto& a : c.varAnnots) { w.u32(a.first); w.u32(a.second); }
        w.u32(c.doc_idx);
    }
    // 模块级变量注解
    w.u32((uint32_t)prog.moduleVarAnnots.size());
    for (auto& a : prog.moduleVarAnnots) { w.u32(a.first); w.u32(a.second); }
    // 内嵌扩展
    w.u32((uint32_t)prog.extensions.size());
    for (auto& [ename, ebytes] : prog.extensions) {
        w.str(ename);
        w.bytes(ebytes);
    }
    // 概念
    w.u32((uint32_t)prog.concepts.size());
    for (auto& [cname, cmethods] : prog.concepts) { w.str(cname); w.str(cmethods); }
    // 模块表
    w.u32((uint32_t)prog.modules.size());
    for (auto& m : prog.modules) {
        w.u8(m.kind);
        w.u32(m.func_idx);
        w.str(m.name);
        w.str(m.path);
    }
    // ---- 版本 4：包机制段 ----
    // 导出面（export.e）
    w.u32((uint32_t)prog.exports.size());
    for (auto& [ename, ekind] : prog.exports) { w.str(ename); w.u8(ekind); }
    // 项目注册表种子 + 包标识
    w.str(prog.registrySeed);
    w.str(prog.pkgName);
    w.str(prog.pkgVersion);
    // 内嵌依赖包（包名 → export.e 字节）
    w.u32((uint32_t)prog.embeddedPkgs.size());
    for (auto& [pname, pbytes] : prog.embeddedPkgs) { w.str(pname); w.bytes(pbytes); }
    return b;
}

IRProgram deserializeIR(const std::vector<uint8_t>& bytes) {
    R r(bytes.data(), bytes.size());
    // magic
    r.need(6);
    const char magic[6] = {'L', 'A', 'X', 'I', 'R', '\0'};
    if (memcmp(r.p, magic, 6) != 0) throw XError("不是有效的 lax IR 文件");
    r.off = 6;
    uint16_t ver = r.u16();
    if (ver < 1 || ver > 6) throw XError(strfmt("不支持的 IR 版本: ", ver));

    IRProgram p;
    p.flags = r.u32();
    p.source_name = r.str();
    p.main_func = r.u32();

    uint32_t n = r.u32();
    p.consts.resize(n);
    for (auto& c : p.consts) {
        c.type = r.u8();
        switch (c.type) {
            case KC_NONE: break;
            case KC_BOOL: c.b = r.u8() != 0; break;
            case KC_INT: c.i = r.i64(); break;
            case KC_FLOAT: c.d = r.f64(); break;
            case KC_STR: c.s = r.str(); break;
            default: throw XError("未知常量类型");
        }
    }
    n = r.u32();
    p.names.resize(n);
    for (auto& s : p.names) s = r.str();

    n = r.u32();
    p.funcs.resize(n);
    for (auto& f : p.funcs) {
        f.name_idx = r.u32();
        f.flags = r.u8();
        f.n_params = r.u16();
        f.n_locals = r.u16();
        f.n_cells = r.u16();
        f.n_free = r.u16();
        uint32_t fn = r.u32();
        f.free_names.resize(fn);
        for (auto& x : f.free_names) x = r.u32();
        uint32_t nc = r.u32();
        f.cell_names.resize(nc);
        for (auto& x : f.cell_names) x = r.u32();
        uint32_t nl = r.u32();
        f.local_names.resize(nl);
        for (auto& x : f.local_names) x = r.u32();
        f.line = r.u32();
        f.code = r.bytes();
        uint32_t na = r.u32();
        f.param_anno_idx.resize(na);
        for (auto& a : f.param_anno_idx) a = r.u32();
        f.return_anno_idx = r.u32();
        f.doc_idx = r.u32();
        uint32_t ntp = r.u32();
        f.type_params.resize(ntp);
        for (auto& t : f.type_params) t = r.str();
        uint32_t nlt = r.u32();
        f.lineTable.resize(nlt);
        for (auto& lp : f.lineTable) {
            if (ver >= 6) {
                lp.ip = r.u32(); lp.line = r.u32(); lp.col = r.u32();
                lp.endLine = r.u32(); lp.endCol = r.u32();
            } else {
                // 旧版本只有 (ip, line)
                lp.ip = r.u32(); lp.line = r.u32();
                lp.col = 0; lp.endLine = lp.line; lp.endCol = 0;
            }
        }
        if (ver >= 2) {
            uint32_t ne = r.u32();
            f.excTable.resize(ne);
            for (auto& e : f.excTable) {
                e.start = r.u32(); e.end = r.u32(); e.target = r.u32();
                e.typeIdx = r.u32();
            }
        }
        if (ver >= 5) f.kwonlyStart = r.u16();
        if (f.name_idx != UINT32_MAX && f.name_idx < p.names.size())
            f.name = p.names[f.name_idx];
    }

    n = r.u32();
    p.classes.resize(n);
    for (auto& c : p.classes) {
        c.name_idx = r.u32();
        c.flags = r.u8();
        c.body_func = r.u32();
        c.line = r.u32();
        uint32_t ni = r.u32();
        c.interfaces.resize(ni);
        for (auto& s : c.interfaces) s = r.str();
        uint32_t nva = r.u32();
        c.varAnnots.resize(nva);
        for (auto& a : c.varAnnots) { a.first = r.u32(); a.second = r.u32(); }
        c.doc_idx = r.u32();
        if (c.name_idx < p.names.size()) c.name = p.names[c.name_idx];
    }

    uint32_t nmva = r.u32();
    p.moduleVarAnnots.resize(nmva);
    for (auto& a : p.moduleVarAnnots) { a.first = r.u32(); a.second = r.u32(); }
    uint32_t next_ = r.u32();
    p.extensions.resize(next_);
    for (auto& [ename, ebytes] : p.extensions) { ename = r.str(); ebytes = r.bytes(); }
    uint32_t nc_ = r.u32();
    p.concepts.resize(nc_);
    for (auto& [cname, cmethods] : p.concepts) { cname = r.str(); cmethods = r.str(); }

    n = r.u32();
    p.modules.resize(n);
    for (auto& m : p.modules) {
        m.kind = r.u8();
        m.func_idx = r.u32();
        m.name = r.str();
        if (ver >= 3) m.path = r.str();
    }
    // ---- 版本 4：包机制段（v3 及以下为空）----
    if (ver >= 4) {
        n = r.u32();
        p.exports.resize(n);
        for (auto& [ename, ekind] : p.exports) { ename = r.str(); ekind = r.u8(); }
        p.registrySeed = r.str();
        p.pkgName = r.str();
        p.pkgVersion = r.str();
        n = r.u32();
        p.embeddedPkgs.resize(n);
        for (auto& [pname, pbytes] : p.embeddedPkgs) { pname = r.str(); pbytes = r.bytes(); }
    }
    p.finalizeNameIds();
    return p;
}

// ---------------------------------------------------------------- 反汇编
static std::string constRepr(const IRProgram& p, uint32_t idx) {
    if (idx >= p.consts.size()) return "<bad const>";
    const auto& c = p.consts[idx];
    switch (c.type) {
        case KC_NONE: return "None";
        case KC_BOOL: return c.b ? "True" : "False";
        case KC_INT: return std::to_string(c.i);
        case KC_FLOAT: {
            std::ostringstream os; os << c.d; return os.str();
        }
        case KC_STR: return "\"" + jsonEscape(c.s) + "\"";
    }
    return "?";
}

std::string disassemble(const IRProgram& prog) {
    std::ostringstream os;
    os << "; lax IR disassembly — " << prog.source_name << "\n";
    os << "; constants: " << prog.consts.size() << ", names: " << prog.names.size()
       << ", funcs: " << prog.funcs.size() << ", classes: " << prog.classes.size() << "\n\n";

    for (size_t fi = 0; fi < prog.funcs.size(); fi++) {
        const auto& f = prog.funcs[fi];
        os << "func[" << fi << "] " << (f.name.empty() ? "<anon>" : f.name)
           << " (params=" << f.n_params << ", locals=" << f.n_locals
           << ", cells=" << f.n_cells << ", free=" << f.n_free
           << (f.flags & FF_GENERATOR ? ", generator" : "")
           << (f.flags & FF_MODULE ? ", module" : "")
           << (f.flags & FF_CLASSBODY ? ", classbody" : "") << ")\n";
        const auto& code = f.code;
        size_t ip = 0;
        while (ip < code.size()) {
            DecodedInsn d = decodeInsn(code.data(), code.size(), ip);
            if (d.op == OP__COUNT) { os << "  " << ip << ": <truncated>\n"; break; }
            char offset[16];
            snprintf(offset, sizeof offset, "%4zu", ip);
            os << "  " << offset << ": " << opInfo(d.op).name;
            auto nm = [&](uint32_t idx) -> std::string {
                return idx < prog.names.size() ? prog.names[idx] : "?";
            };
            switch (d.op) {
                case OP_PUSH_CONST: os << " " << d.u32a << "  ; " << constRepr(prog, d.u32a); break;
                case OP_LOAD_LOCAL: case OP_STORE_LOCAL:
                case OP_LOAD_CELL: case OP_STORE_CELL:
                case OP_LOAD_DEREF: case OP_STORE_DEREF:
                case OP_BUILD_LIST: case OP_BUILD_TUPLE:
                case OP_BUILD_SET: case OP_BUILD_DICT: case OP_UNPACK_SEQUENCE:
                    os << " " << d.u16a; break;
                case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL:
                case OP_LOAD_ATTR: case OP_STORE_ATTR: case OP_LOAD_METHOD:
                case OP_LOAD_METHOD_SOFT:
                    os << " " << nm(d.u32a) << " (" << d.u32a << ")"; break;
                case OP_CALL: case OP_CALL_METHOD:
                    os << " pos=" << d.u16a << " kw=" << d.u16b;
                    for (auto k : d.varU32) os << " " << nm(k);
                    break;
                case OP_MAKE_FUNCTION:
                    os << " func=" << d.u32a << " defaults=" << d.u16a << " free=" << d.u16b;
                    for (auto k : d.varU32) os << " " << nm(k);
                    break;
                case OP_MAKE_CLASS:
                    os << " class=" << d.u32a << " bases=" << d.u16a << " free=" << d.u16b;
                    for (auto k : d.varU32) os << " " << nm(k);
                    break;
                case OP_MAKE_INTERFACE:
                    os << " class=" << d.u32a << " free=" << d.u16a;
                    for (auto k : d.varU32) os << " " << nm(k);
                    break;
                case OP_BUILD_OBJECT:
                    os << " n=" << d.u16a;
                    for (auto k : d.varU32) os << " " << nm(k);
                    break;
                case OP_BUILD_SLICE: os << " flags=" << (int)d.u8a; break;
                case OP_SET_ATTRS:
                    os << " kind=" << (int)d.u8a << " n=" << d.u16a; break;
                case OP_JUMP: case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
                case OP_JUMP_IF_FALSE_OR_POP: case OP_JUMP_IF_TRUE_OR_POP:
                case OP_FOR_ITER:
                    os << " -> " << (long long)(ip + d.length + d.i32a); break;
                case OP_ASSERT: os << " has_msg=" << (int)d.u8a; break;
                case OP_PUSH_TRY: os << " handler=" << d.u32a; break;
                case OP_IMPORT_MODULE:
                case OP_IMPORT_STAR:
                    os << " module=" << prog.modules[d.u32a].name; break;
                case OP_IMPORT_ATTR:
                    os << " attr=" << nm(d.u32a); break;
                case OP_IMPORT_KIND:
                    os << " attr=" << nm(d.u32a) << " kind=" << importKindName(d.u8a); break;
                case OP_IMPORT_KIND_STAR:
                    os << " kind=" << importKindName(d.u8a); break;
                case OP_TYPE_CHECK:
                    os << " type=" << constRepr(prog, d.u32a) << " mode=" << (int)d.u8a; break;
                case OP_MAKE_CONCEPT:
                    os << " name=" << nm(d.u32a) << " methods=" << constRepr(prog, d.u32b); break;
                default: break;
            }
            // 与运行时回溯/sourcemap 共用同一份位置表：标注指令对应的源码范围
            {
                const IRPos* p = nullptr;
                for (const auto& pos : f.lineTable) {
                    if (pos.ip <= ip) p = &pos;
                    else break;
                }
                if (p && p->line)
                    os << "    ; L" << p->line << ":" << p->col << "-"
                       << p->endLine << ":" << p->endCol;
            }
            os << "\n";
            ip += d.length;
        }
        if (!f.excTable.empty()) {
            os << "  excTable:\n";
            for (size_t ei = 0; ei < f.excTable.size(); ei++) {
                const auto& e = f.excTable[ei];
                os << "    [" << ei << "] " << e.start << ".." << e.end
                   << " -> " << e.target
                   << " type=" << (e.typeIdx == UINT32_MAX
                                        ? std::string("*")
                                        : (e.typeIdx < prog.names.size() ? prog.names[e.typeIdx]
                                                                         : std::string("?")))
                   << "\n";
            }
        }
        os << "\n";
    }
    for (size_t ci = 0; ci < prog.classes.size(); ci++) {
        const auto& c = prog.classes[ci];
        os << "class[" << ci << "] " << c.name
           << (c.flags & CF_INTERFACE ? " (interface)" : "")
           << (c.flags & CF_ENUM ? " (enum)" : "")
           << " body=func[" << c.body_func << "]\n";
    }
    for (size_t mi = 0; mi < prog.modules.size(); mi++) {
        const auto& m = prog.modules[mi];
        os << "module[" << mi << "] " << m.name
           << (m.kind == IRMOD_BUILTIN ? " (builtin)" : strfmt(" (file, func=", m.func_idx, ")"));
    }
    return os.str();
}

} // namespace lax
