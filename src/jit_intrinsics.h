// jit_intrinsics.h - JIT 内建函数 / 类型方法特化标识
//
// JIT 在调用点检查被调对象的 `Obj::jitIntrinsic`：非 0 时说明这是已知的内建
// 函数、内建类型构造器或内建容器方法，可以直接走专用快路径（`lax_jit_intrinsic`
// 或生成码里的内联分支），完全绕过通用 `CallArgs` / `callValue` / `std::function`
// 调用开销。
//
// 语义安全的关键：标识挂在**对象自身**上，而不是按名字猜测。用户把 `len`
// 覆盖成自己的函数、或把 `l.append` 这样的方法存起来后重新绑定，新对象上
// 的标识为 0，JIT 自动退回通用调用路径，不会错误优化。
//
// 新增内建特化时：
//   1. 在枚举里加一项；
//   2. 在下面的映射函数里登记名字/类型/方法；
//   3. 在 jit_intrinsics.cpp 实现快路径（无法处理的形态一律回退通用调用，
//      保证错误信息与解释器逐字节一致）；
//   4. 加 tests/jit_builtins.x 断言，并跑 JIT 三模式一致性。
#pragma once
#include <cstdint>
#include <string>
#include "value.h"

namespace lax {

enum JitIntrinsic : uint8_t {
    JI_NONE = 0,
    // ---- 全局内建函数（FuncObj）----
    JI_LEN,          // len(x)
    JI_ABS,          // abs(x)
    JI_MIN,          // min(a, b)（两参数值）
    JI_MAX,          // max(a, b)（两参数值）
    JI_SUM,          // sum(iterable[, start])（整数列表/元组）
    JI_CHR,          // chr(i)
    JI_ORD,          // ord(c)
    JI_HEX,          // hex(i)
    JI_OCT,          // oct(i)
    JI_BIN,          // bin(i)
    JI_ID,           // id(x)
    JI_CALLABLE,     // callable(x)
    JI_HASH,         // hash(x)
    JI_REPR,         // repr(x)
    JI_TYPE,         // type(x)（单参数内建类型）
    JI_ITER,         // iter(x)
    JI_ENUMERATE,    // enumerate(iterable[, start])
    JI_ZIP,          // zip(a, b)
    JI_REVERSED,     // reversed(seq)
    JI_ALL,          // all(iterable)
    JI_ANY,          // any(iterable)
    JI_OBJECT,       // object()
    JI_ISINSTANCE,   // isinstance(x, cls)
    JI_HASATTR,      // hasattr(obj, name)
    JI_GETATTR,      // getattr(obj, name[, default])
    JI_DIR,          // dir(x)
    // ---- 内建类型构造器（ClassObj，builtinTypeClass）----
    JI_CLASS_INT,
    JI_CLASS_FLOAT,
    JI_CLASS_BOOL,
    JI_CLASS_STR,
    JI_CLASS_LIST,
    JI_CLASS_TUPLE,
    JI_CLASS_SET,
    JI_CLASS_DICT,
    JI_CLASS_RANGE,
    JI_CLASS_BYTEARRAY,
    JI_CLASS_BYTES,
    // ---- 内建容器方法（NativeMethod 的 stub FuncObj）----
    JI_LIST_APPEND,
    JI_LIST_POP,
    JI_LIST_EXTEND,
    JI_LIST_CLEAR,
    JI_LIST_COPY,
    JI_LIST_INSERT,
    JI_LIST_REMOVE,
    JI_LIST_INDEX,
    JI_LIST_COUNT,
    JI_LIST_REVERSE,
    JI_LIST_SORT,
    JI_DICT_GET,
    JI_DICT_KEYS,
    JI_DICT_VALUES,
    JI_DICT_ITEMS,
    JI_DICT_POP,
    JI_DICT_POPITEM,
    JI_DICT_SETDEFAULT,
    JI_DICT_UPDATE,
    JI_DICT_CLEAR,
    JI_DICT_COPY,
    JI_SET_ADD,
    JI_SET_REMOVE,
    JI_SET_DISCARD,
    JI_SET_POP,
    JI_SET_CLEAR,
    JI_SET_COPY,
    JI_SET_UPDATE,
    JI_SET_UNION,
    JI_SET_INTERSECTION,
    JI_SET_DIFFERENCE,
    JI_SET_ISSUBSET,
    JI_TUPLE_COUNT,
    JI_TUPLE_INDEX,
    JI_STR_UPPER,
    JI_STR_LOWER,
    JI_STR_TITLE,
    JI_STR_CAPITALIZE,
    JI_STR_STRIP,
    JI_STR_LSTRIP,
    JI_STR_RSTRIP,
    JI_STR_STARTSWITH,
    JI_STR_ENDSWITH,
    JI_STR_FIND,
    JI_STR_RFIND,
    JI_STR_INDEX,
    JI_STR_COUNT,
    JI_STR_ISDIGIT,
    JI_STR_ISALPHA,
    JI_STR_ISALNUM,
    JI_STR_ISSPACE,
    JI_STR_ISUPPER,
    JI_STR_ISLOWER,
    JI_STR_REPLACE,
    JI_STR_SPLITLINES,
    JI_STR_SPLIT,
    JI_STR_RSPLIT,
    JI_STR_PARTITION,
    JI_STR_JOIN,
    JI_BA_APPEND,
    JI_BA_POP,
    JI_BA_CLEAR,
    JI_BA_COPY,
    JI_BA_REVERSE,
    JI_BA_COUNT,
    JI_BA_HEX,
    JI_BA_DECODE,
    JI_BA_TO_LIST,
    JI_BA_EXTEND,
    JI_BA_INSERT,
    JI_BA_FIND,
    JI_BA_STARTSWITH,
    JI_BA_ENDSWITH,
    JI_BA_INDEX,
    JI__COUNT
};

inline JitIntrinsic jitIntrinsicForBuiltinName(const std::string& n) {
    if (n == "len") return JI_LEN;
    if (n == "abs") return JI_ABS;
    if (n == "min") return JI_MIN;
    if (n == "max") return JI_MAX;
    if (n == "sum") return JI_SUM;
    if (n == "chr") return JI_CHR;
    if (n == "ord") return JI_ORD;
    if (n == "hex") return JI_HEX;
    if (n == "oct") return JI_OCT;
    if (n == "bin") return JI_BIN;
    if (n == "id") return JI_ID;
    if (n == "callable") return JI_CALLABLE;
    if (n == "hash") return JI_HASH;
    if (n == "repr") return JI_REPR;
    if (n == "type") return JI_TYPE;
    if (n == "iter") return JI_ITER;
    if (n == "enumerate") return JI_ENUMERATE;
    if (n == "zip") return JI_ZIP;
    if (n == "reversed") return JI_REVERSED;
    if (n == "all") return JI_ALL;
    if (n == "any") return JI_ANY;
    if (n == "object") return JI_OBJECT;
    if (n == "isinstance") return JI_ISINSTANCE;
    if (n == "hasattr") return JI_HASATTR;
    if (n == "getattr") return JI_GETATTR;
    if (n == "dir") return JI_DIR;
    return JI_NONE;
}

inline JitIntrinsic jitIntrinsicForBuiltinType(ObjType t) {
    switch (t) {
        case ObjType::Int: return JI_CLASS_INT;
        case ObjType::Float: return JI_CLASS_FLOAT;
        case ObjType::Bool: return JI_CLASS_BOOL;
        case ObjType::Str: return JI_CLASS_STR;
        case ObjType::List: return JI_CLASS_LIST;
        case ObjType::Tuple: return JI_CLASS_TUPLE;
        case ObjType::Set: return JI_CLASS_SET;
        case ObjType::Dict: return JI_CLASS_DICT;
        case ObjType::Range: return JI_CLASS_RANGE;
        case ObjType::ByteArray: return JI_CLASS_BYTEARRAY;
        default: return JI_NONE;
    }
}

inline JitIntrinsic jitIntrinsicForMethod(ObjType t, const std::string& n) {
    if (t == ObjType::List) {
        if (n == "append") return JI_LIST_APPEND;
        if (n == "pop") return JI_LIST_POP;
        if (n == "extend") return JI_LIST_EXTEND;
        if (n == "clear") return JI_LIST_CLEAR;
        if (n == "copy") return JI_LIST_COPY;
        if (n == "insert") return JI_LIST_INSERT;
        if (n == "remove") return JI_LIST_REMOVE;
        if (n == "index") return JI_LIST_INDEX;
        if (n == "count") return JI_LIST_COUNT;
        if (n == "reverse") return JI_LIST_REVERSE;
        if (n == "sort") return JI_LIST_SORT;
    } else if (t == ObjType::Dict) {
        if (n == "get") return JI_DICT_GET;
        if (n == "keys") return JI_DICT_KEYS;
        if (n == "values") return JI_DICT_VALUES;
        if (n == "items") return JI_DICT_ITEMS;
        if (n == "pop") return JI_DICT_POP;
        if (n == "popitem") return JI_DICT_POPITEM;
        if (n == "setdefault") return JI_DICT_SETDEFAULT;
        if (n == "update") return JI_DICT_UPDATE;
        if (n == "clear") return JI_DICT_CLEAR;
        if (n == "copy") return JI_DICT_COPY;
    } else if (t == ObjType::Set) {
        if (n == "add") return JI_SET_ADD;
        if (n == "remove") return JI_SET_REMOVE;
        if (n == "discard") return JI_SET_DISCARD;
        if (n == "pop") return JI_SET_POP;
        if (n == "clear") return JI_SET_CLEAR;
        if (n == "copy") return JI_SET_COPY;
        if (n == "update") return JI_SET_UPDATE;
        if (n == "union") return JI_SET_UNION;
        if (n == "intersection") return JI_SET_INTERSECTION;
        if (n == "difference") return JI_SET_DIFFERENCE;
        if (n == "issubset") return JI_SET_ISSUBSET;
    } else if (t == ObjType::Tuple) {
        if (n == "count") return JI_TUPLE_COUNT;
        if (n == "index") return JI_TUPLE_INDEX;
    } else if (t == ObjType::Str) {
        if (n == "upper") return JI_STR_UPPER;
        if (n == "lower") return JI_STR_LOWER;
        if (n == "title") return JI_STR_TITLE;
        if (n == "capitalize") return JI_STR_CAPITALIZE;
        if (n == "strip") return JI_STR_STRIP;
        if (n == "lstrip") return JI_STR_LSTRIP;
        if (n == "rstrip") return JI_STR_RSTRIP;
        if (n == "startswith") return JI_STR_STARTSWITH;
        if (n == "endswith") return JI_STR_ENDSWITH;
        if (n == "find") return JI_STR_FIND;
        if (n == "rfind") return JI_STR_RFIND;
        if (n == "index") return JI_STR_INDEX;
        if (n == "count") return JI_STR_COUNT;
        if (n == "isdigit") return JI_STR_ISDIGIT;
        if (n == "isalpha") return JI_STR_ISALPHA;
        if (n == "isalnum") return JI_STR_ISALNUM;
        if (n == "isspace") return JI_STR_ISSPACE;
        if (n == "isupper") return JI_STR_ISUPPER;
        if (n == "islower") return JI_STR_ISLOWER;
        if (n == "replace") return JI_STR_REPLACE;
        if (n == "splitlines") return JI_STR_SPLITLINES;
        if (n == "split") return JI_STR_SPLIT;
        if (n == "join") return JI_STR_JOIN;
        if (n == "trim") return JI_STR_STRIP;
        if (n == "rsplit") return JI_STR_RSPLIT;
        if (n == "partition") return JI_STR_PARTITION;
    } else if (t == ObjType::ByteArray) {
        if (n == "append") return JI_BA_APPEND;
        if (n == "pop") return JI_BA_POP;
        if (n == "clear") return JI_BA_CLEAR;
        if (n == "copy") return JI_BA_COPY;
        if (n == "reverse") return JI_BA_REVERSE;
        if (n == "count") return JI_BA_COUNT;
        if (n == "hex") return JI_BA_HEX;
        if (n == "decode") return JI_BA_DECODE;
        if (n == "to_list") return JI_BA_TO_LIST;
        if (n == "extend") return JI_BA_EXTEND;
        if (n == "insert") return JI_BA_INSERT;
        if (n == "find") return JI_BA_FIND;
        if (n == "startswith") return JI_BA_STARTSWITH;
        if (n == "endswith") return JI_BA_ENDSWITH;
        if (n == "index") return JI_BA_INDEX;
    }
    return JI_NONE;
}

} // namespace lax
