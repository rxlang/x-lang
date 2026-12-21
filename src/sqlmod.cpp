// sqlmod.cpp - SQL API（SQLite 单文件库包装）与注册表 API（类 Windows 机制）
//
// sql 模块：sql.open(path) → Connection；exec/query/prepare/close。
//   SQLite amalgamation（公有领域单文件）：WAL + 每进程独立连接正是它的模型。
// registry 模块：类 Windows 的「根/子键/值」树，xen 统一管理。
//   registry.open("global"|"project"|"x-uid:<uid>") → Registry；
//   create_temp() 建临时注册表并返回 x-uid；项目级注册表由 x.json 的 registry 段
//   在编译期焊进二进制（IRProgram::registrySeed），首次打开时播种。
#include "vm.h"
#include "pkg.h"
#include <nlohmann/json.hpp>
#include <sqlite/sqlite3.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>

namespace lax {

namespace {
using json = nlohmann::json;

ClassObj* stmtClass();   // connClass 的 prepare 用到（定义在后）

// ------------------------------------------------ 实例句柄存取（attrs["handle"]）
sqlite3* connOf(Value& self) {
    if (!self.isObj() || self.u.obj->type != ObjType::Instance) return nullptr;
    Value* h = self.as<InstanceObj>()->attr(LAX_UID("handle"));
    if (!h || !h->isInt()) return nullptr;
    return (sqlite3*)(intptr_t)h->u.i;
}
sqlite3_stmt* stmtOf(Value& self) {
    if (!self.isObj() || self.u.obj->type != ObjType::Instance) return nullptr;
    Value* h = self.as<InstanceObj>()->attr(LAX_UID("handle"));
    if (!h || !h->isInt()) return nullptr;
    return (sqlite3_stmt*)(intptr_t)h->u.i;
}
void setHandle(Value& self, void* p) {
    self.as<InstanceObj>()->setAttr(LAX_UID("handle"), Value((int64_t)(intptr_t)p));
}

// ------------------------------------------------ 值转换
Value sqliteToValue(sqlite3_stmt* st, int i) {
    switch (sqlite3_column_type(st, i)) {
        case SQLITE_INTEGER: return Value((int64_t)sqlite3_column_int64(st, i));
        case SQLITE_FLOAT: return Value(sqlite3_column_double(st, i));
        case SQLITE_NULL: return Value();
        case SQLITE_BLOB: {
            const unsigned char* p = (const unsigned char*)sqlite3_column_blob(st, i);
            int n = sqlite3_column_bytes(st, i);
            return Value(new StrObj(std::string((const char*)p, (size_t)n)));
        }
        default: {
            const unsigned char* p = sqlite3_column_text(st, i);
            return Value(new StrObj(p ? (const char*)p : ""));
        }
    }
}
void bindValue(sqlite3_stmt* st, int i, const Value& v) {
    if (v.isNone()) sqlite3_bind_null(st, i);
    else if (v.isBool()) sqlite3_bind_int(st, i, v.u.b ? 1 : 0);
    else if (v.isInt()) sqlite3_bind_int64(st, i, v.u.i);
    else if (v.isFloat()) sqlite3_bind_double(st, i, v.u.d);
    else if (v.isObj() && v.u.obj->type == ObjType::Str) {
        auto& s = v.as<StrObj>()->s;
        sqlite3_bind_text(st, i, s.c_str(), (int)s.size(), SQLITE_TRANSIENT);
    } else {
        std::string s = strValue(v);
        sqlite3_bind_text(st, i, s.c_str(), (int)s.size(), SQLITE_TRANSIENT);
    }
}

// ------------------------------------------------ Connection 类
ClassObj* connClass() {
    static ClassObj* cls = nullptr;
    if (cls) return cls;
    cls = new ClassObj();
    cls->name = "Connection";
    cls->isBuiltin = true;
    cls->setMethod("exec", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("exec")].as<FuncObj>();
        f->name = "exec";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            sqlite3* db = connOf(a.pos[0]);
            if (!db) vm.runtimeError("Connection.exec: 连接已关闭");
            std::string sql = strValue(a.pos[1]);
            char* err = nullptr;
            int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
            if (rc != SQLITE_OK) {
                std::string msg = err ? err : sqlite3_errmsg(db);
                sqlite3_free(err);
                vm.runtimeError(strfmt("SQLError: ", msg));
            }
            return Value((int64_t)sqlite3_changes(db));
        };
    }
    cls->setMethod("query", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("query")].as<FuncObj>();
        f->name = "query";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            sqlite3* db = connOf(a.pos[0]);
            if (!db) vm.runtimeError("Connection.query: 连接已关闭");
            std::string sql = strValue(a.pos[1]);
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK)
                vm.runtimeError(strfmt("SQLError: ", sqlite3_errmsg(db)));
            auto* rows = new ListObj();
            int ncol = sqlite3_column_count(st);
            while (sqlite3_step(st) == SQLITE_ROW) {
                auto* row = new DictObj();
                for (int i = 0; i < ncol; i++) {
                    const char* cn = sqlite3_column_name(st, i);
                    row->set(Value(new StrObj(cn ? cn : "")), sqliteToValue(st, i));
                }
                rows->items.push_back(Value(row));
            }
            sqlite3_finalize(st);
            return Value(rows);
        };
    }
    cls->setMethod("prepare", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("prepare")].as<FuncObj>();
        f->name = "prepare";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            sqlite3* db = connOf(a.pos[0]);
            if (!db) vm.runtimeError("Connection.prepare: 连接已关闭");
            std::string sql = strValue(a.pos[1]);
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK)
                vm.runtimeError(strfmt("SQLError: ", sqlite3_errmsg(db)));
            auto* o = new InstanceObj();
            o->setClass(stmtClass());
            Value ov(o);
            setHandle(ov, st);
            return ov;
        };
    }
    cls->setMethod("close", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("close")].as<FuncObj>();
        f->name = "close";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            (void)vm;
            sqlite3* db = connOf(a.pos[0]);
            if (db) {
                sqlite3_close(db);
                setHandle(a.pos[0], nullptr);
            }
            return Value();
        };
    }
    return cls;
}

// ------------------------------------------------ Stmt 类
ClassObj* stmtClass() {
    static ClassObj* cls = nullptr;
    if (cls) return cls;
    cls = new ClassObj();
    cls->name = "Statement";
    cls->isBuiltin = true;
    cls->setMethod("bind", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("bind")].as<FuncObj>();
        f->name = "bind";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            sqlite3_stmt* st = stmtOf(a.pos[0]);
            if (!st) vm.runtimeError("Statement.bind: 语句已关闭");
            int idx = (int)a.pos[1].u.i;   // 0 基
            bindValue(st, idx + 1, a.pos.size() > 2 ? a.pos[2] : Value());
            return Value();
        };
    }
    cls->setMethod("step", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("step")].as<FuncObj>();
        f->name = "step";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            sqlite3_stmt* st = stmtOf(a.pos[0]);
            if (!st) vm.runtimeError("Statement.step: 语句已关闭");
            return Value(sqlite3_step(st) == SQLITE_ROW);
        };
    }
    cls->setMethod("row", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("row")].as<FuncObj>();
        f->name = "row";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            sqlite3_stmt* st = stmtOf(a.pos[0]);
            if (!st) vm.runtimeError("Statement.row: 语句已关闭");
            int ncol = sqlite3_column_count(st);
            auto* row = new DictObj();
            for (int i = 0; i < ncol; i++) {
                const char* cn = sqlite3_column_name(st, i);
                row->set(Value(new StrObj(cn ? cn : "")), sqliteToValue(st, i));
            }
            return Value(row);
        };
    }
    cls->setMethod("column", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("column")].as<FuncObj>();
        f->name = "column";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            sqlite3_stmt* st = stmtOf(a.pos[0]);
            if (!st) vm.runtimeError("Statement.column: 语句已关闭");
            return sqliteToValue(st, (int)a.pos[1].u.i);
        };
    }
    cls->setMethod("close", Value(new FuncObj()));
    {
        auto* f = cls->methods[internUid("close")].as<FuncObj>();
        f->name = "close";
        f->native = [](VM& vm, CallArgs& a) -> Value {
            (void)vm;
            sqlite3_stmt* st = stmtOf(a.pos[0]);
            if (st) {
                sqlite3_finalize(st);
                setHandle(a.pos[0], nullptr);
            }
            return Value();
        };
    }
    return cls;
}

// ------------------------------------------------ 注册表存储（SQLite WAL）
std::string regDbPath(const std::string& spec, const std::string& projTag) {
    std::string dir = pkgHome() + "/registry";
    pkgMkdirs(dir);
    if (spec == "global") return dir + "/global.db";
    if (spec == "project") return dir + "/project-" + projTag + ".db";
    if (spec.rfind("x-uid:", 0) == 0) return dir + "/tmp-" + spec.substr(6) + ".db";
    return dir + "/" + spec + ".db";
}

// 回收临时注册表：create_temp() 生成的 tmp-<uid>.db 此前永不清理，长期运行会
// 在 ~/.x/registry/ 堆积。这里在每次新建临时库时顺带清理超过 24 小时未访问的
// tmp-*.db（含 WAL/SHM 伴生文件）。用 mtime 判定，不会碰到正在使用的新库。
void gcTempRegDbs() {
    std::string dir = pkgHome() + "/registry";
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    time_t now = time(nullptr);
    const time_t ttl = 24 * 60 * 60;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        // 只处理 tmp-*.db 及其 -wal/-shm 伴生文件
        bool isDb = n.rfind("tmp-", 0) == 0 && n.size() > 7 &&
                    n.substr(n.size() - 3) == ".db";
        bool isSide = (n.rfind("tmp-", 0) == 0) &&
                      (n.substr(n.size() - 4) == "-wal" || n.substr(n.size() - 4) == "-shm");
        if (!isDb && !isSide) continue;
        std::string full = dir + "/" + n;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (now - st.st_mtime > ttl) remove(full.c_str());
    }
    closedir(d);
}

// 打开注册表库：WAL + 每进程独立连接（每次 open 都是本进程的私有连接）
sqlite3* openRegDb(const std::string& path, std::string* err) {
    sqlite3* db = nullptr;
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
        if (err) *err = sqlite3_errmsg(db);
        if (db) sqlite3_close(db);
        return nullptr;
    }
    // 多进程/多连接并发写同一库时，遇锁等待最多 5 秒再返回 SQLITE_BUSY，
    // 避免"另一连接持有写锁"瞬间直接失败。此前未设，默认 0（立即失败）。
    sqlite3_busy_timeout(db, 5000);
    sqlite3_exec(db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
    sqlite3_exec(db,
        "CREATE TABLE IF NOT EXISTS kv(path TEXT NOT NULL, name TEXT NOT NULL,"
        " type INTEGER NOT NULL, i INTEGER, r REAL, t TEXT, PRIMARY KEY(path, name));",
        nullptr, nullptr, nullptr);
    return db;
}

void regSet(sqlite3* db, const std::string& path, const std::string& name, const Value& v) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db,
        "INSERT INTO kv(path,name,type,i,r,t) VALUES(?,?,?,?,?,?) "
        "ON CONFLICT(path,name) DO UPDATE SET type=excluded.type, i=excluded.i,"
        " r=excluded.r, t=excluded.t", -1, &st, nullptr);
    if (!st) return;
    sqlite3_bind_text(st, 1, path.c_str(), (int)path.size(), SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), (int)name.size(), SQLITE_TRANSIENT);
    if (v.isBool()) {
        sqlite3_bind_int(st, 3, 4);
        sqlite3_bind_int64(st, 4, v.u.b ? 1 : 0);
    } else if (v.isInt()) {
        sqlite3_bind_int(st, 3, 1);
        sqlite3_bind_int64(st, 4, v.u.i);
    } else if (v.isFloat()) {
        sqlite3_bind_int(st, 3, 2);
        sqlite3_bind_double(st, 5, v.u.d);
    } else {
        std::string s = v.isNone() ? "" : strValue(v);
        sqlite3_bind_int(st, 3, 3);
        sqlite3_bind_text(st, 6, s.c_str(), (int)s.size(), SQLITE_TRANSIENT);
    }
    sqlite3_step(st);
    sqlite3_finalize(st);
}

Value regGet(sqlite3* db, const std::string& path, const std::string& name) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, "SELECT type,i,r,t FROM kv WHERE path=? AND name=?", -1, &st, nullptr);
    if (!st) return Value();
    sqlite3_bind_text(st, 1, path.c_str(), (int)path.size(), SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, name.c_str(), (int)name.size(), SQLITE_TRANSIENT);
    Value out;
    if (sqlite3_step(st) == SQLITE_ROW) {
        int t = sqlite3_column_int(st, 0);
        if (t == 1) out = Value((int64_t)sqlite3_column_int64(st, 1));
        else if (t == 2) out = Value(sqlite3_column_double(st, 2));
        else if (t == 4) out = Value(sqlite3_column_int64(st, 1) != 0);
        else {
            const unsigned char* p = sqlite3_column_text(st, 3);
            out = Value(new StrObj(p ? (const char*)p : ""));
        }
    }
    sqlite3_finalize(st);
    return out;
}

std::vector<std::string> regQueryNames(sqlite3* db, const char* sql,
                                       const std::string& path) {
    std::vector<std::string> out;
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &st, nullptr);
    if (!st) return out;
    sqlite3_bind_text(st, 1, path.c_str(), (int)path.size(), SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char* p = sqlite3_column_text(st, 0);
        out.push_back(p ? (const char*)p : "");
    }
    sqlite3_finalize(st);
    return out;
}

std::string normPath(std::string p) {
    for (char& c : p) if (c == '/') c = '\\';
    return p;
}

// x-uid：32 位十六进制（临时注册表标识）
std::string makeXUid() {
    static const char* H = "0123456789abcdef";
    std::string s = "x-uid:";
    FILE* f = fopen("/dev/urandom", "rb");
    unsigned char b[16];
    size_t n = f ? fread(b, 1, 16, f) : 0;
    if (f) fclose(f);
    uint64_t t = (uint64_t)time(nullptr);
    for (int i = 0; i < 16; i++) {
        unsigned char c = i < (int)n ? b[i] : (unsigned char)(t >> ((i % 8) * 8));
        s += H[c >> 4];
        s += H[c & 15];
    }
    return s;
}

// Registry 类
ClassObj* regClass() {
    static ClassObj* cls = nullptr;
    if (cls) return cls;
    cls = new ClassObj();
    cls->name = "Registry";
    cls->isBuiltin = true;
    auto add = [&](const char* n, NativeFunction fn) {
        auto* f = new FuncObj();
        f->name = n;
        f->native = std::move(fn);
        cls->methods[internUid(n)] = Value(f);
    };
    add("get", [](VM& vm, CallArgs& a) -> Value {
        sqlite3* db = connOf(a.pos[0]);
        if (!db) vm.runtimeError("Registry.get: 已关闭");
        return regGet(db, normPath(strValue(a.pos[1])), strValue(a.pos[2]));
    });
    add("set", [](VM& vm, CallArgs& a) -> Value {
        sqlite3* db = connOf(a.pos[0]);
        if (!db) vm.runtimeError("Registry.set: 已关闭");
        regSet(db, normPath(strValue(a.pos[1])), strValue(a.pos[2]),
               a.pos.size() > 3 ? a.pos[3] : Value());
        return Value();
    });
    add("delete", [](VM& vm, CallArgs& a) -> Value {
        sqlite3* db = connOf(a.pos[0]);
        if (!db) vm.runtimeError("Registry.delete: 已关闭");
        std::string path = normPath(strValue(a.pos[1]));
        std::string name = strValue(a.pos[2]);
        sqlite3_stmt* st = nullptr;
        sqlite3_prepare_v2(db, "DELETE FROM kv WHERE path=? AND name=?", -1, &st, nullptr);
        if (!st) return Value(false);
        sqlite3_bind_text(st, 1, path.c_str(), (int)path.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, name.c_str(), (int)name.size(), SQLITE_TRANSIENT);
        sqlite3_step(st);
        int n = sqlite3_changes(db);
        sqlite3_finalize(st);
        return Value(n > 0);
    });
    add("keys", [](VM& vm, CallArgs& a) -> Value {
        sqlite3* db = connOf(a.pos[0]);
        if (!db) vm.runtimeError("Registry.keys: 已关闭");
        auto names = regQueryNames(db, "SELECT name FROM kv WHERE path=? ORDER BY name",
                                   normPath(strValue(a.pos[1])));
        auto* l = new ListObj();
        for (auto& n : names) l->items.push_back(Value(new StrObj(n)));
        return Value(l);
    });
    add("subkeys", [](VM& vm, CallArgs& a) -> Value {
        sqlite3* db = connOf(a.pos[0]);
        if (!db) vm.runtimeError("Registry.subkeys: 已关闭");
        std::string path = normPath(strValue(a.pos[1]));
        std::string prefix = path.empty() ? "" : path + "\\";
        // 子键 = 路径去重后的下一层
        auto* l = new ListObj();
        std::unordered_set<std::string> seen;
        sqlite3_stmt* st = nullptr;
        sqlite3_prepare_v2(db, "SELECT path FROM kv ORDER BY path", -1, &st, nullptr);
        if (st) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                const unsigned char* p = sqlite3_column_text(st, 0);
                std::string full = p ? (const char*)p : "";
                if (!prefix.empty() && full.rfind(prefix, 0) != 0) continue;
                std::string rest = prefix.empty() ? full : full.substr(prefix.size());
                auto pos = rest.find('\\');
                std::string head = pos == std::string::npos ? rest : rest.substr(0, pos);
                if (!head.empty() && seen.insert(head).second)
                    l->items.push_back(Value(new StrObj(head)));
            }
            sqlite3_finalize(st);
        }
        return Value(l);
    });
    add("remove", [](VM& vm, CallArgs& a) -> Value {
        sqlite3* db = connOf(a.pos[0]);
        if (!db) vm.runtimeError("Registry.remove: 已关闭");
        std::string path = normPath(strValue(a.pos[1]));
        std::string prefix = path.empty() ? "" : path + "\\";
        sqlite3_stmt* st = nullptr;
        int total = 0;
        if (path.empty()) {
            sqlite3_exec(db, "DELETE FROM kv", nullptr, nullptr, nullptr);
            total = sqlite3_changes(db);
        } else {
            sqlite3_prepare_v2(db, "DELETE FROM kv WHERE path=? OR path LIKE ?", -1, &st, nullptr);
            if (st) {
                sqlite3_bind_text(st, 1, path.c_str(), (int)path.size(), SQLITE_TRANSIENT);
                std::string like = prefix + "%";
                sqlite3_bind_text(st, 2, like.c_str(), (int)like.size(), SQLITE_TRANSIENT);
                sqlite3_step(st);
                total = sqlite3_changes(db);
                sqlite3_finalize(st);
            }
        }
        return Value((int64_t)total);
    });
    add("close", [](VM& vm, CallArgs& a) -> Value {
        (void)vm;
        sqlite3* db = connOf(a.pos[0]);
        if (db) {
            sqlite3_close(db);
            setHandle(a.pos[0], nullptr);
        }
        return Value();
    });
    return cls;
}

// 项目注册表播种：IRProgram::registrySeed（x.json registry 段，编译期焊入）
void seedProjectRegistry(sqlite3* db) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM kv", -1, &st, nullptr);
    bool empty = true;
    if (st) {
        if (sqlite3_step(st) == SQLITE_ROW) empty = sqlite3_column_int64(st, 0) == 0;
        sqlite3_finalize(st);
    }
    if (!empty || !VM::prog || VM::prog->registrySeed.empty()) return;
    auto j2v = [](const json& v) -> Value {
        if (v.is_boolean()) return Value(v.get<bool>());
        if (v.is_number_integer()) return Value((int64_t)v.get<int64_t>());
        if (v.is_number_float()) return Value(v.get<double>());
        if (v.is_string()) return Value(new StrObj(v.get<std::string>()));
        return Value(new StrObj(v.dump()));
    };
    try {
        json seed = json::parse(VM::prog->registrySeed);
        for (auto it = seed.begin(); it != seed.end(); ++it) {
            if (!it.value().is_object()) continue;
            for (auto vit = it.value().begin(); vit != it.value().end(); ++vit)
                regSet(db, it.key(), vit.key(), j2v(vit.value()));
        }
    } catch (...) {
        // 种子不是合法 JSON → 忽略（registry 可正常使用，只是没预置）
    }
}

} // namespace

// ------------------------------------------------ 模块入口（builtins.cpp 转发）
ModuleObj* createSqlRegistryModule(VM& vm, const std::string& name) {
    if (name == "sql") {
        auto* m = new ModuleObj("sql");
        vm.registerBuiltinInModule(m, "open", [](VM& vm2, CallArgs& a) -> Value {
            std::string path = a.pos.empty() ? ":memory:" : strValue(a.pos[0]);
            sqlite3* db = nullptr;
            if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
                std::string e = db ? sqlite3_errmsg(db) : "无法打开";
                if (db) sqlite3_close(db);
                vm2.runtimeError(strfmt("SQLError: ", e));
            }
            // 并发写等待上限 5 秒，避免瞬时写锁竞争直接抛 SQLITE_BUSY。
            sqlite3_busy_timeout(db, 5000);
            sqlite3_exec(db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr);
            auto* o = new InstanceObj();
            o->setClass(connClass());
            Value ov(o);
            setHandle(ov, db);
            return ov;
        });
        return m;
    }
    if (name == "registry") {
        auto* m = new ModuleObj("registry");
        vm.registerBuiltinInModule(m, "create_temp", [](VM&, CallArgs&) -> Value {
            gcTempRegDbs();  // 顺带回收 24h 未访问的旧临时库
            std::string uid = makeXUid();
            // 预创建空库（open 时即用）
            std::string err;
            sqlite3* db = openRegDb(regDbPath(uid, ""), &err);
            if (db) sqlite3_close(db);
            return Value(new StrObj(uid));
        });
        vm.registerBuiltinInModule(m, "open", [](VM& vm2, CallArgs& a) -> Value {
            std::string spec = a.pos.empty() ? "global" : strValue(a.pos[0]);
            // 项目标识：优先包名，其次注册表种子的哈希（不同项目不共库）
            std::string projTag = "default";
            if (VM::prog) {
                if (!VM::prog->pkgName.empty()) projTag = pkgSha256Hex(VM::prog->pkgName).substr(0, 8);
                else if (!VM::prog->registrySeed.empty())
                    projTag = pkgSha256Hex(VM::prog->registrySeed).substr(0, 8);
            }
            std::string err;
            sqlite3* db = openRegDb(regDbPath(spec, projTag), &err);
            if (!db) vm2.runtimeError(strfmt("RegistryError: ", err));
            if (spec == "project") seedProjectRegistry(db);
            auto* o = new InstanceObj();
            o->setClass(regClass());
            Value ov(o);
            setHandle(ov, db);
            return ov;
        });
        return m;
    }
    return nullptr;
}

} // namespace lax
