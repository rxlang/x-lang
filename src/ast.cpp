// ast.cpp - AST 基类实现（dump / repr / walk / 反射）
#include "ast.h"

namespace lax {
namespace ast {

const char* binOpName(int64_t op) {
    static const char* names[] = {"Add", "Sub", "Mult", "Div", "FloorDiv", "Mod",
                                  "Pow", "LShift", "RShift", "BitOr", "BitXor", "BitAnd"};
    return (op >= 0 && op < 12) ? names[op] : "?";
}
const char* unaryOpName(int64_t op) {
    static const char* names[] = {"UAdd", "USub", "Not", "Invert"};
    return (op >= 0 && op < 4) ? names[op] : "?";
}
const char* cmpOpName(int64_t op) {
    static const char* names[] = {"Eq", "NotEq", "Lt", "LtE", "Gt", "GtE",
                                  "Is", "IsNot", "In", "NotIn"};
    return (op >= 0 && op < 10) ? names[op] : "?";
}

// 字段值 -> JSON
static void fieldToJSON(const FieldValue& v, int indent, std::string& out, const std::string& type);

static void indentStr(int n, std::string& out) { out.append((size_t)n * 2, ' '); }

static void valueToJSON(const FieldValue& v, int indent, std::string& out) {
    if (auto* p = std::get_if<std::nullptr_t>(&v)) { (void)p; out += "null"; return; }
    if (auto* p = std::get_if<AST*>(&v)) {
        if (!*p) { out += "null"; return; }
        out += (*p)->dump(indent);
        return;
    }
    if (auto* p = std::get_if<std::vector<AST*>>(&v)) {
        out += "[";
        bool first = true;
        for (auto* n : *p) {
            if (!first) out += ", ";
            first = false;
            if (n) out += n->dump(indent + 1); else out += "null";
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::string>(&v)) { out += "\"" + jsonEscape(*p) + "\""; return; }
    if (auto* p = std::get_if<int64_t>(&v)) { out += std::to_string(*p); return; }
    if (auto* p = std::get_if<double>(&v)) {
        std::ostringstream os; os << *p; out += os.str(); return;
    }
    if (auto* p = std::get_if<bool>(&v)) { out += *p ? "true" : "false"; return; }
    if (auto* p = std::get_if<std::vector<std::string>>(&v)) {
        out += "[";
        for (size_t i = 0; i < p->size(); i++) {
            if (i) out += ", ";
            out += "\"" + jsonEscape((*p)[i]) + "\"";
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::vector<int64_t>>(&v)) {
        out += "[";
        for (size_t i = 0; i < p->size(); i++) {
            if (i) out += ", ";
            out += std::to_string((*p)[i]);
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::shared_ptr<FieldList>>(&v)) {
        out += "[";
        if (*p) {
            for (size_t i = 0; i < (*p)->items.size(); i++) {
                if (i) out += ", ";
                valueToJSON((*p)->items[i], indent, out);
            }
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::shared_ptr<FieldDict>>(&v)) {
        out += "{";
        if (*p) {
            for (size_t i = 0; i < (*p)->entries.size(); i++) {
                if (i) out += ", ";
                out += "\"" + jsonEscape((*p)->entries[i].first) + "\": ";
                valueToJSON((*p)->entries[i].second, indent, out);
            }
        }
        out += "}";
        return;
    }
    out += "null";
}

// op 字段输出操作符名
static void fieldToJSON(const FieldValue& v, int indent, std::string& out, const std::string& type) {
    if (type == "operator" && std::holds_alternative<int64_t>(v)) {
        out += "\"" + std::string(binOpName(std::get<int64_t>(v))) + "\"";
        return;
    }
    if (type == "boolop" && std::holds_alternative<int64_t>(v)) {
        out += (std::get<int64_t>(v) == And) ? "\"And\"" : "\"Or\"";
        return;
    }
    if (type == "cmpop*" && std::holds_alternative<std::vector<int64_t>>(v)) {
        out += "[";
        const auto& ops = std::get<std::vector<int64_t>>(v);
        for (size_t i = 0; i < ops.size(); i++) {
            if (i) out += ", ";
            out += "\"" + std::string(cmpOpName(ops[i])) + "\"";
        }
        out += "]";
        return;
    }
    valueToJSON(v, indent, out);
}

std::string AST::dump(int indent) const {
    std::string out;
    out += "{\n";
    indentStr(indent + 1, out);
    out += "\"type\": \"" + std::string(clsName()) + "\"";
    out += ",\n";
    indentStr(indent + 1, out);
    out += "\"line\": " + std::to_string(line);
    out += ",\n";
    indentStr(indent + 1, out);
    out += "\"col\": " + std::to_string(col);
    auto fs = fields();
    auto fts = fieldTypes();
    for (size_t i = 0; i < fs.size(); i++) {
        FieldValue v;
        if (!getField(fs[i], v)) continue;
        out += ",\n";
        indentStr(indent + 1, out);
        out += "\"" + fs[i] + "\": ";
        fieldToJSON(v, indent + 1, out, i < fts.size() ? fts[i] : "");
    }
    out += "\n";
    indentStr(indent, out);
    out += "}";
    return out;
}

// ---- repr（Python 风格）----
static void valueToRepr(const FieldValue& v, std::string& out) {
    if (auto* p = std::get_if<std::nullptr_t>(&v)) { (void)p; out += "None"; return; }
    if (auto* p = std::get_if<AST*>(&v)) {
        if (!*p) out += "None"; else out += (*p)->repr();
        return;
    }
    if (auto* p = std::get_if<std::vector<AST*>>(&v)) {
        out += "[";
        for (size_t i = 0; i < p->size(); i++) {
            if (i) out += ", ";
            if ((*p)[i]) out += (*p)[i]->repr(); else out += "None";
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::string>(&v)) { out += "'" + *p + "'"; return; }
    if (auto* p = std::get_if<int64_t>(&v)) { out += std::to_string(*p); return; }
    if (auto* p = std::get_if<double>(&v)) {
        std::ostringstream os; os << *p; out += os.str(); return;
    }
    if (auto* p = std::get_if<bool>(&v)) { out += *p ? "True" : "False"; return; }
    if (auto* p = std::get_if<std::vector<std::string>>(&v)) {
        out += "[";
        for (size_t i = 0; i < p->size(); i++) {
            if (i) out += ", ";
            out += "'" + (*p)[i] + "'";
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::vector<int64_t>>(&v)) {
        out += "[";
        for (size_t i = 0; i < p->size(); i++) {
            if (i) out += ", ";
            out += std::to_string((*p)[i]);
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::shared_ptr<FieldList>>(&v)) {
        out += "[";
        if (*p) {
            for (size_t i = 0; i < (*p)->items.size(); i++) {
                if (i) out += ", ";
                valueToRepr((*p)->items[i], out);
            }
        }
        out += "]";
        return;
    }
    if (auto* p = std::get_if<std::shared_ptr<FieldDict>>(&v)) {
        out += "{";
        if (*p) {
            for (size_t i = 0; i < (*p)->entries.size(); i++) {
                if (i) out += ", ";
                out += "'" + (*p)->entries[i].first + "': ";
                valueToRepr((*p)->entries[i].second, out);
            }
        }
        out += "}";
        return;
    }
    out += "None";
}

std::string AST::repr() const {
    std::string out = clsName();
    out += "(";
    auto fs = fields();
    auto fts = fieldTypes();
    bool first = true;
    for (size_t i = 0; i < fs.size(); i++) {
        FieldValue v;
        if (!getField(fs[i], v)) continue;
        // 跳过空值字段（Python repr 省略 None 可选字段时仍显示，这里都显示，简单起见）
        if (!first) out += ", ";
        first = false;
        out += fs[i] + "=";
        const std::string& ft = i < fts.size() ? fts[i] : "";
        if (ft == "operator" && std::holds_alternative<int64_t>(v)) {
            out += binOpName(std::get<int64_t>(v));
        } else if (ft == "boolop" && std::holds_alternative<int64_t>(v)) {
            out += (std::get<int64_t>(v) == And) ? "And" : "Or";
        } else {
            valueToRepr(v, out);
        }
    }
    out += ")";
    return out;
}

std::vector<const AST*> AST::walk() const {
    std::vector<const AST*> out;
    std::function<void(const AST*)> rec = [&](const AST* n) {
        if (!n) return;
        out.push_back(n);
        for (auto* c : n->children()) rec(c);
    };
    rec(this);
    return out;
}

// ---------------------------------------------------------------- GenericNode
std::vector<std::string> GenericNode::fieldTypes() const {
    std::vector<std::string> out;
    for (auto& n : fieldNames) {
        auto it = fieldValues.find(n);
        if (it == fieldValues.end()) { out.push_back("any"); continue; }
        const FieldValue& v = it->second;
        if (std::holds_alternative<AST*>(v)) out.push_back("expr");
        else if (std::holds_alternative<std::vector<AST*>>(v)) out.push_back("expr*");
        else if (std::holds_alternative<std::string>(v)) out.push_back("str");
        else if (std::holds_alternative<int64_t>(v)) out.push_back("int");
        else if (std::holds_alternative<double>(v)) out.push_back("float");
        else if (std::holds_alternative<bool>(v)) out.push_back("bool");
        else if (std::holds_alternative<std::vector<std::string>>(v)) out.push_back("str*");
        else if (std::holds_alternative<std::shared_ptr<FieldList>>(v)) out.push_back("list");
        else if (std::holds_alternative<std::shared_ptr<FieldDict>>(v)) out.push_back("dict");
        else out.push_back("any");
    }
    return out;
}

std::vector<AST*> GenericNode::children() const {
    std::vector<AST*> out;
    std::function<void(const FieldValue&)> rec = [&](const FieldValue& v) {
        if (auto* p = std::get_if<AST*>(&v)) { if (*p) out.push_back(*p); }
        else if (auto* p = std::get_if<std::vector<AST*>>(&v)) {
            for (auto* c : *p) if (c) out.push_back(c);
        } else if (auto* p = std::get_if<std::shared_ptr<FieldList>>(&v)) {
            if (*p) for (auto& item : (*p)->items) rec(item);
        } else if (auto* p = std::get_if<std::shared_ptr<FieldDict>>(&v)) {
            if (*p) for (auto& kv : (*p)->entries) rec(kv.second);
        }
    };
    for (auto& n : fieldNames) {
        auto it = fieldValues.find(n);
        if (it != fieldValues.end()) rec(it->second);
    }
    return out;
}

bool GenericNode::getField(const std::string& name, FieldValue& out) const {
    auto it = fieldValues.find(name);
    if (it == fieldValues.end()) return false;
    out = it->second;
    return true;
}

bool GenericNode::setField(const std::string& name, const FieldValue& v) {
    addField(name, v);
    return true;
}

void GenericNode::addField(const std::string& name, const FieldValue& v) {
    if (!fieldValues.count(name)) fieldNames.push_back(name);
    fieldValues[name] = v;
}

std::vector<std::string> allNodeTypes() {
    return {"Module", "ExprStmt", "Assign", "AugAssign", "AnnAssign", "FunctionDef",
            "ClassDef", "InterfaceDef", "EnumDef", "Return", "Assert", "For", "While",
            "If", "Match", "MatchCase", "Import", "ImportFrom", "Global", "Nonlocal",
            "Pass", "Break", "Continue", "Constant", "Name", "BinOp", "UnaryOp",
            "BoolOp", "Compare", "Call", "Attribute", "Subscript", "Slice", "Lambda",
            "IfExp", "BlockIfArm", "BlockIfExp", "MatchExp", "TryExp",
            "AccessorDef", "PropertyDef", "SubscriptDef",
            "List", "Tuple", "Set", "Dict", "ObjectLit", "Yield", "arguments", "arg",
            "Alias", "MatchValue", "MatchSingleton", "MatchSequence", "MatchMapping",
            "MatchAs", "MatchOr", "MatchClass", "Coalesce",
            "TypeAlias", "TypeAssert", "TypeNonNull", "TypeQuery", "Await", "Go",
            "Defer", "Select", "SelectCase", "ChanType", "Switch", "SwitchCase",
            "Labeled", "ListComp", "DictComp", "SetComp", "GenExpr", "Comprehension",
            "Instanceof", "ConceptDef", "ConstexprDecl", "XenCmdStmt",
            "TypeName", "TypeLiteral", "TypeOptional", "TypeUnion", "TypeIntersect", "TypeFunc",
            "TypeKeyof", "TypeConditional", "TypeMapped", "TypeInfer", "TypeTemplate",
            "Try", "ExceptHandler", "Raise", "With", "WithItem", "Del",
            "ChanRecv", "ChanSend", "IncDec"};
}

} // namespace ast
} // namespace lax
