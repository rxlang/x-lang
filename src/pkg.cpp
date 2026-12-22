// pkg.cpp - xen 包管理实现：清单 / .xe 容器 / 安装布局 / _x_ 缓存
#include "pkg.h"
#include <nlohmann/json.hpp>
#include <xhash.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <dirent.h>

namespace lax {

namespace {
using json = nlohmann::json;

void putU16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(uint8_t(v & 0xff));
    b.push_back(uint8_t((v >> 8) & 0xff));
}
void putU32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; i++) b.push_back(uint8_t((v >> (i * 8)) & 0xff));
}
void putU64(std::vector<uint8_t>& b, uint64_t v) {
    for (int i = 0; i < 8; i++) b.push_back(uint8_t((v >> (i * 8)) & 0xff));
}
void putI64(std::vector<uint8_t>& b, int64_t v) { putU64(b, (uint64_t)v); }

// 临时目录：优先 TMPDIR（Termux 没有 /tmp），回退 /tmp
std::string pkgTmpDir() {
    const char* t = getenv("TMPDIR");
    if (t && *t) return std::string(t);
    return "/tmp";
}

struct ByteReader {
    const uint8_t* p;
    size_t n, off = 0;
    bool bad = false;
    void need(size_t k) { if (off + k > n) bad = true; }
    uint8_t u8() { need(1); return bad ? 0 : p[off++]; }
    uint16_t u16() { need(2); if (bad) return 0; uint16_t v = p[off] | (uint16_t(p[off + 1]) << 8); off += 2; return v; }
    uint32_t u32() {
        need(4); if (bad) return 0;
        uint32_t v = 0; for (int i = 0; i < 4; i++) v |= uint32_t(p[off + i]) << (i * 8);
        off += 4; return v;
    }
    uint64_t u64() {
        need(8); if (bad) return 0;
        uint64_t v = 0; for (int i = 0; i < 8; i++) v |= uint64_t(p[off + i]) << (i * 8);
        off += 8; return v;
    }
    int64_t i64() { return (int64_t)u64(); }
    std::string str(size_t len) {
        need(len); if (bad) return "";
        std::string s((const char*)p + off, len); off += len; return s;
    }
    std::vector<uint8_t> bytes(size_t len) {
        need(len); if (bad) return {};
        std::vector<uint8_t> v(p + off, p + off + len); off += len; return v;
    }
};

bool fileStat(const std::string& path, int64_t& mtime, uint64_t& size) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    mtime = (int64_t)st.st_mtime;
    size = (uint64_t)st.st_size;
    return true;
}

std::string homeDir() {
    const char* h = getenv("HOME");
    return h ? std::string(h) : std::string("/tmp");
}

std::string pathJoin(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

std::string dirName(const std::string& path) {
    auto pos = path.find_last_of('/');
    if (pos == std::string::npos) return ".";
    if (pos == 0) return "/";
    return path.substr(0, pos);
}

std::string baseNameNoExt(const std::string& path) {
    auto slash = path.find_last_of('/');
    std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    auto dot = base.rfind('.');
    if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
    return base;
}
} // namespace

// ---------------------------------------------------------------- 架构
uint8_t pkgCurrentArch() {
    // Android/Termux 用 bionic libc，与 glibc 的 .so 不通用，须区分。
    bool bionic = (access("/system/bin", F_OK) == 0);
#if defined(__x86_64__) || defined(_M_X64)
    return XE_ARCH_X86_64;
#elif defined(__i386__) || defined(_M_IX86)
    return XE_ARCH_X86;
#elif defined(__aarch64__) || defined(_M_ARM64)
    return bionic ? XE_ARCH_AARCH64_BIONIC : XE_ARCH_AARCH64;
#elif defined(__arm__)
    return bionic ? XE_ARCH_ARMV7_BIONIC : XE_ARCH_ARMV7;
#else
    return XE_ARCH_ANY;
#endif
}
const char* pkgArchName(uint8_t a) {
    switch (a) {
        case XE_ARCH_X86_64: return "x86_64";
        case XE_ARCH_X86: return "x86";
        case XE_ARCH_AARCH64: return "aarch64";
        case XE_ARCH_ARMV7: return "armv7";
        case XE_ARCH_AARCH64_BIONIC: return "aarch64-bionic";
        case XE_ARCH_ARMV7_BIONIC: return "armv7-bionic";
        default: return "any";
    }
}
uint8_t pkgArchFromName(const std::string& name, bool* ok) {
    if (ok) *ok = true;
    if (name == "x86_64") return XE_ARCH_X86_64;
    if (name == "x86" || name == "i686" || name == "i386") return XE_ARCH_X86;
    if (name == "aarch64" || name == "arm64") return XE_ARCH_AARCH64;
    if (name == "armv7" || name == "armv7l" || name == "armv8l") return XE_ARCH_ARMV7;
    if (name == "aarch64-bionic") return XE_ARCH_AARCH64_BIONIC;
    if (name == "armv7-bionic") return XE_ARCH_ARMV7_BIONIC;
    if (name == "any") return XE_ARCH_ANY;
    if (ok) *ok = false;
    return XE_ARCH_ANY;
}

// ---------------------------------------------------------------- 路径
std::string pkgHome() {
    const char* x = getenv("X_HOME");
    if (x && *x) return x;
    return pathJoin(homeDir(), ".x");
}
std::string pkgModuleRoot(bool local) {
    return pathJoin(local ? std::string(".") : pkgHome(), ".x/module");
}
std::string pkgModuleDir(const std::string& name, bool local) {
    // local=true 走项目 .x/module；注意 pkgModuleRoot(true) 已带 .x 前缀
    if (local) return pathJoin(std::string(".x/module"), name);
    return pathJoin(pkgHome(), pathJoin("module", name));
}
std::string pkgSourceCacheDir(const std::string& scope, const std::string& name) {
    // <pkgHome>/cache/<scope>/<name>；X_HOME 可在 Termux 指到可写路径
    return pathJoin(pathJoin(pathJoin(pkgHome(), "cache"), scope), name);
}
std::string xgitDir() {
    // 项目本地版本历史，与 .git 对应，固定在工作目录 ./.xgit
    return ".xgit";
}
bool pkgReadFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return true;
}
bool pkgWriteFile(const std::string& path, const void* data, size_t n) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    if (n && fwrite(data, 1, n, f) != n) { fclose(f); return false; }
    fclose(f);
    return true;
}
bool pkgMkdirs(const std::string& path) {
    if (path.empty()) return true;
    std::string cur;
    for (size_t i = 0; i <= path.size(); i++) {
        if (i == path.size() || path[i] == '/') {
            if (!cur.empty() && cur != "/") {
                struct stat st;
                if (stat(cur.c_str(), &st) != 0) {
                    if (mkdir(cur.c_str(), 0755) != 0) return false;
                }
            }
            if (i < path.size()) cur += '/';
        } else {
            cur += path[i];
        }
    }
    return true;
}

bool pkgFindInstalledExport(const std::string& name, std::vector<uint8_t>& out,
                            std::string* pathOut) {
    // 解析顺序：项目 .x/module/ → 全局 ~/.x/module/
    std::string candidates[2] = {
        pathJoin(pkgModuleDir(name, true), "export.e"),
        pathJoin(pkgModuleDir(name, false), "export.e"),
    };
    for (auto& c : candidates) {
        std::vector<uint8_t> buf;
        if (pkgReadFile(c, buf) && !buf.empty()) {
            out = std::move(buf);
            if (pathOut) *pathOut = c;
            return true;
        }
    }
    return false;
}

bool pkgFindInstalledSo(const std::string& name, std::string* soPath) {
    // 原生包：模块目录下的 c++/<当前arch>/*.so，先项目本地后全局。
    // 一个原生包可能含多个 .so，取第一个（扩展入口自行注册模块/函数）。
    std::string roots[2] = {
        pathJoin(pkgModuleDir(name, true), "c++"),
        pathJoin(pkgModuleDir(name, false), "c++"),
    };
    std::string arch = pkgArchName(pkgCurrentArch());
    for (auto& root : roots) {
        std::string dir = pathJoin(root, arch);
        DIR* d = opendir(dir.c_str());
        if (!d) continue;
        std::string found;
        while (struct dirent* e = readdir(d)) {
            std::string fn = e->d_name;
            if (fn.size() > 3 && fn.substr(fn.size() - 3) == ".so") {
                found = pathJoin(dir, fn);
                break;
            }
        }
        closedir(d);
        if (!found.empty()) {
            if (soPath) *soPath = found;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- 哈希
std::string pkgSha256Hex(const std::string& data) {
    xhash::detail::SHA256 h;
    h.update(data);
    return h.hexdigest();
}

// ---------------------------------------------------------------- 清单
static bool loadJsonFile(const std::string& path, json& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string s;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
    fclose(f);
    try {
        out = json::parse(s);
        return out.is_object();
    } catch (...) {
        return false;
    }
}

bool pkgLoadManifest(const std::string& dir, PkgManifest& out, std::string* err) {
    json j;
    std::string modPath = pathJoin(dir, "x.mod.json");
    std::string appPath = pathJoin(dir, "x.json");
    if (loadJsonFile(modPath, j)) {
        out.isModule = true;
    } else if (loadJsonFile(appPath, j)) {
        out.isModule = false;
    } else {
        if (err) *err = "当前目录没有 x.mod.json 或 x.json（xen init 可创建）";
        return false;
    }
    out.dir = dir;
    out.rawJson = j.dump(2);
    out.isNative = j.value("native", false);
    out.isCpp = j.value("cpp", false);
    out.makefile = j.value("makefile", "");
    out.name = j.value("name", "");
    out.version = j.value("version", "0.0.0");
    if (out.name.empty()) {
        if (err) *err = "清单缺少 name 字段";
        return false;
    }
    out.entry = j.value("entry", "src/main.x");
    out.exportFile = j.value("export", "src/export.x");
    if (j.contains("cxx") && j["cxx"].is_array())
        for (auto& c : j["cxx"]) if (c.is_string()) out.cxx.push_back(c.get<std::string>());
    auto readMap = [&](const char* key, std::map<std::string, std::string>& m) {
        if (j.contains(key) && j[key].is_object()) {
            for (auto it = j[key].begin(); it != j[key].end(); ++it) {
                if (it.value().is_string()) m[it.key()] = it.value().get<std::string>();
                else if (it.value().is_number()) m[it.key()] = it.value().dump();
                else m[it.key()] = "latest";
            }
        }
    };
    readMap("dependencies", out.deps);
    readMap("deps", out.deps);
    readMap("scripts", out.scripts);
    if (j.contains("registry")) out.registryJson = j["registry"].dump(2);
    return true;
}

std::string pkgMakeAppJson(const std::string& name) {
    return std::string("{\n  \"name\": \"") + name +
           "\",\n  \"version\": \"0.1.0\",\n  \"entry\": \"src/main.x\",\n"
           "  \"scripts\": {\n    \"start\": \"src/main.x\"\n  },\n"
           "  \"dependencies\": {}\n}\n";
}
std::string pkgMakeModJson(const std::string& name) {
    return std::string("{\n  \"name\": \"") + name +
           "\",\n  \"version\": \"0.1.0\",\n  \"entry\": \"src/main.x\",\n"
           "  \"export\": \"src/export.x\",\n  \"deps\": {},\n  \"cxx\": []\n}\n";
}
std::string pkgMakeCppJson(const std::string& name) {
    return std::string("{\n  \"name\": \"") + name +
           "\",\n  \"version\": \"0.1.0\",\n"
           "  \"native\": true,\n  \"cpp\": true,\n"
           "  \"deps\": {},\n  \"cxx\": []\n}\n";
}
std::string pkgMakeLockJson() {
    return "{\n  \"lockfileVersion\": 1,\n  \"packages\": {}\n}\n";
}

void pkgUpdateLockEntry(const std::string& dir, const std::string& name,
                        const std::string& version, const std::string& integrity) {
    std::string path = pathJoin(dir, "x.lock.json");
    json j = json::object();
    {
        FILE* f = fopen(path.c_str(), "rb");
        if (f) {
            std::string s;
            char buf[8192];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) s.append(buf, n);
            fclose(f);
            try {
                j = json::parse(s);
            } catch (...) {
                j = json::object();
            }
        }
    }
    if (!j.is_object()) j = json::object();
    j["lockfileVersion"] = 1;
    if (!j.contains("packages") || !j["packages"].is_object()) j["packages"] = json::object();
    j["packages"][name] = {{"version", version}, {"integrity", integrity}};
    std::string out = j.dump(2) + "\n";
    pkgWriteFile(path, out.data(), out.size());
}

// ---------------------------------------------------------------- .xe 容器
// 格式: "XEPKG\0\0\0" | u32 ver | u32 manifestLen | manifest |
//        u32 fileCount | fileCount × { u16 pathLen | path | u8 arch | u8 kind | u32 len | data }
std::vector<uint8_t> xeWrite(const XePkg& pkg) {
    std::vector<uint8_t> b;
    const char magic[8] = {'X', 'E', 'P', 'K', 'G', '\0', '\0', '\0'};
    b.insert(b.end(), magic, magic + 8);
    putU32(b, 1);
    putU32(b, (uint32_t)pkg.manifestJson.size());
    b.insert(b.end(), pkg.manifestJson.begin(), pkg.manifestJson.end());
    putU32(b, (uint32_t)pkg.files.size());
    for (auto& f : pkg.files) {
        putU16(b, (uint16_t)f.path.size());
        b.insert(b.end(), f.path.begin(), f.path.end());
        b.push_back(f.arch);
        b.push_back(f.kind);
        putU32(b, (uint32_t)f.data.size());
        b.insert(b.end(), f.data.begin(), f.data.end());
    }
    return b;
}

bool xeRead(const std::vector<uint8_t>& blob, XePkg& out, std::string* err) {
    ByteReader r{blob.data(), blob.size()};
    const char magic[8] = {'X', 'E', 'P', 'K', 'G', '\0', '\0', '\0'};
    if (blob.size() < 16 || memcmp(blob.data(), magic, 8) != 0) {
        if (err) *err = "不是有效的 .xe 包（magic 不匹配）";
        return false;
    }
    r.off = 8;
    uint32_t ver = r.u32();
    if (ver != 1) {
        if (err) *err = "不支持的 .xe 版本: " + std::to_string(ver);
        return false;
    }
    uint32_t mlen = r.u32();
    out.manifestJson = r.str(mlen);
    uint32_t nf = r.u32();
    if (r.bad || nf > 65536) {
        if (err) *err = ".xe 包损坏（头部）";
        return false;
    }
    out.files.clear();
    out.files.reserve(nf);
    for (uint32_t i = 0; i < nf; i++) {
        XeFile f;
        uint16_t plen = r.u16();
        f.path = r.str(plen);
        f.arch = r.u8();
        f.kind = r.u8();
        uint32_t dlen = r.u32();
        f.data = r.bytes(dlen);
        if (r.bad) {
            if (err) *err = ".xe 包损坏（文件段）";
            return false;
        }
        out.files.push_back(std::move(f));
    }
    return true;
}

// ---------------------------------------------------------------- _x_ 缓存
// 格式: "XECCH\0\0\0" | u32 ver | u16 buildLen | buildId | u32 nsrc
//       | nsrc × { u16 pathLen | path | i64 mtime | u64 size } | u32 irLen | irBytes
// buildId 取当前可执行文件（xen）的 mtime+size：升级/重编 xen 后旧 IR 缓存
// 自动失效，避免新编译器的修复被旧缓存掩盖（仅靠源码 mtime+size 指纹
// 无法感知编译器自身变化）。非 Linux 平台回退到构建时间标识。
std::string pkgBuildId() {
    int64_t mtime = 0; uint64_t size = 0;
    if (fileStat("/proc/self/exe", mtime, size))
        return strfmt("exe:", mtime, ":", size);
#ifdef LAX_BUILD_DATE
    return LAX_BUILD_DATE;
#else
    return "dev";
#endif
}
static std::string xcacheBuildId() { return pkgBuildId(); }

bool pkgFileStat(const std::string& path, int64_t& mtime, uint64_t& size) {
    return fileStat(path, mtime, size);
}
static std::string cachePathFor(const std::string& entryPath) {
    return pathJoin(pathJoin(dirName(entryPath), "_x_"), baseNameNoExt(entryPath) + ".e");
}

bool xcacheLoad(const std::string& entryPath, std::vector<uint8_t>& irOut) {
    std::vector<uint8_t> blob;
    if (!pkgReadFile(cachePathFor(entryPath), blob) || blob.size() < 16) return false;
    ByteReader r{blob.data(), blob.size()};
    const char magic[8] = {'X', 'E', 'C', 'C', 'H', '\0', '\0', '\0'};
    if (memcmp(blob.data(), magic, 8) != 0) return false;
    r.off = 8;
    uint32_t ver = r.u32();
    if (ver != 2) return false;
    uint16_t blen = r.u16();
    std::string bid = r.str(blen);
    if (r.bad || bid != xcacheBuildId()) return false;
    uint32_t nsrc = r.u32();
    if (r.bad || nsrc > 4096) return false;
    for (uint32_t i = 0; i < nsrc; i++) {
        uint16_t plen = r.u16();
        std::string path = r.str(plen);
        int64_t mtime = r.i64();
        uint64_t size = r.u64();
        if (r.bad) return false;
        int64_t m2 = 0; uint64_t s2 = 0;
        if (!fileStat(path, m2, s2)) return false;      // 源文件没了 → 失效
        if (m2 != mtime || s2 != size) return false;    // 源码变了 → 失效
    }
    uint32_t irLen = r.u32();
    irOut = r.bytes(irLen);
    return !r.bad && !irOut.empty();
}

void xcacheStore(const std::string& entryPath, const std::vector<uint8_t>& irBytes,
                 const std::vector<std::string>& sources) {
    std::string cpath = cachePathFor(entryPath);
    pkgMkdirs(dirName(cpath));
    std::vector<uint8_t> b;
    const char magic[8] = {'X', 'E', 'C', 'C', 'H', '\0', '\0', '\0'};
    b.insert(b.end(), magic, magic + 8);
    putU32(b, 2);
    std::string bid = xcacheBuildId();
    putU16(b, (uint16_t)bid.size());
    b.insert(b.end(), bid.begin(), bid.end());
    // 指纹按路径去重排序，保证同一组源码总产出同一份缓存布局
    std::vector<std::string> uniq = sources;
    std::sort(uniq.begin(), uniq.end());
    uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
    putU32(b, (uint32_t)uniq.size());
    for (auto& s : uniq) {
        int64_t mtime = 0; uint64_t size = 0;
        if (!fileStat(s, mtime, size)) continue;
        putU16(b, (uint16_t)s.size());
        b.insert(b.end(), s.begin(), s.end());
        putI64(b, mtime);
        putU64(b, size);
    }
    putU32(b, (uint32_t)irBytes.size());
    b.insert(b.end(), irBytes.begin(), irBytes.end());
    pkgWriteFile(cpath, b.data(), b.size());
}

// ---------------------------------------------------------------- C++ 扩展编译
const char* embeddedAbiHeader();   // ext_api.cpp（build --ext 用的 abi.h 文本）
const char* embeddedAbi2Header();  // ext_api.cpp（abi2.h 文本：自动导出模板）

// 按目标架构选择 C++ 编译器与额外参数。返回 false 表示目标不支持/缺工具链。
static bool pkgCxxForArch(uint8_t arch, std::string& cxx, std::string& extra, std::string* err) {
    if (arch == XE_ARCH_ANY) {
#if defined(__aarch64__)
        arch = XE_ARCH_AARCH64;
#elif defined(__arm__)
        arch = XE_ARCH_ARMV7;
#elif defined(__i386__)
        arch = XE_ARCH_X86;
#else
        arch = XE_ARCH_X86_64;
#endif
    }
    extra.clear();
    switch (arch) {
        case XE_ARCH_X86_64:    cxx = "g++"; break;
        case XE_ARCH_X86:       cxx = "i686-linux-gnu-g++"; break;
        case XE_ARCH_AARCH64:   cxx = "aarch64-linux-gnu-g++"; break;
        case XE_ARCH_ARMV7:     cxx = "arm-linux-gnueabihf-g++"; break;
        case XE_ARCH_AARCH64_BIONIC:
        case XE_ARCH_ARMV7_BIONIC: {
            const char* ndk = getenv("ANDROID_NDK");
            if (!ndk || !*ndk) {
                if (err) *err = "编译 bionic 扩展需设置 ANDROID_NDK（指向 NDK 根目录，如 ~/android-ndk-r27c）";
                return false;
            }
            std::string tc = std::string(ndk) + "/toolchains/llvm/prebuilt/linux-x86_64/bin/";
            // bionic 扩展必须静态链接 libc++：Termux/Android 系统没有与 NDK
            // 匹配的 libc++_shared.so，动态链接会在 dlopen 时报
            // "cannot locate symbol _ZTTNSt6__ndk1...basic_ofstream..."。
            // 与主程序 Makefile 的 bionic 策略（-static-libstdc++）保持一致。
            if (arch == XE_ARCH_AARCH64_BIONIC) {
                cxx = tc + "aarch64-linux-android24-clang++";
                extra = " -march=armv8-a -static-libstdc++";
            } else {
                cxx = tc + "armv7a-linux-androideabi24-clang++";
                extra = " -march=armv7-a -mfloat-abi=softfp -mfpu=vfpv3 -static-libstdc++";
            }
            break;
        }
        default:
            if (err) *err = "不支持的编译目标架构";
            return false;
    }
    return true;
}

bool pkgCompileCxx(const std::string& srcPath, const std::string& outSo, std::string* err,
                   uint8_t targetArch) {
    std::string abiDir = pkgTmpDir() + "/xen_abi_XXXXXX";
    if (mkdtemp(&abiDir[0]) == nullptr) {
        if (err) *err = "无法创建临时目录（TMPDIR=" + pkgTmpDir() + "）";
        return false;
    }
    std::string abiPath = abiDir + "/abi.h";
    FILE* f = fopen(abiPath.c_str(), "wb");
    if (!f) {
        if (err) *err = "无法写入临时 abi.h";
        rmdir(abiDir.c_str());
        return false;
    }
    fputs(embeddedAbiHeader(), f);
    fclose(f);

    // 按目标架构选择编译器（targetArch=ANY → 沿用 xen 自身平台）
    std::string cxx, extra;
    if (!pkgCxxForArch(targetArch, cxx, extra, err)) {
        unlink(abiPath.c_str()); rmdir(abiDir.c_str());
        return false;
    }
    std::string cmd = cxx + " -shared -fPIC -O2 -std=c++17" + extra + " -I'" + abiDir + "' '" +
                      srcPath + "' -o '" + outSo + "' 2>&1";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) {
        if (err) *err = "无法调用编译器 '" + cxx + "'";
        unlink(abiPath.c_str()); rmdir(abiDir.c_str());
        return false;
    }
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    int rc = pclose(p);
    // 清理临时目录
    unlink(abiPath.c_str());
    rmdir(abiDir.c_str());
    if (rc != 0) {
        if (err) *err = "扩展编译失败:\n" + out;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- 纯 C++ 自动导出
// 扫描目录下 .cpp 里的顶层函数定义名（启发式）：匹配 "返回类型 函数名(args) {"。
// 排除控制流关键字、static 声明、注释行、纯声明（末尾 ';'）。
std::string pkgGenAutoExport(const std::string& cxxDir, const std::string& moduleName,
                             std::vector<std::string>* fnNames) {
    static const std::unordered_set<std::string> reserved = {
        "if", "for", "while", "switch", "catch", "return", "sizeof", "decltype",
        "static", "class", "struct", "union", "enum", "namespace", "template",
        "extern", "using", "typedef", "operator", "new", "delete", "throw",
    };
    std::vector<std::string> names;
    DIR* d = opendir(cxxDir.c_str());
    if (d) {
        while (struct dirent* e = readdir(d)) {
            std::string fn = e->d_name;
            if (fn.size() < 5 || fn.substr(fn.size() - 4) != ".cpp") continue;
            std::string full = pathJoin(cxxDir, fn);
            std::vector<uint8_t> bytes;
            if (!pkgReadFile(full, bytes)) continue;
            std::string src(bytes.begin(), bytes.end());
            std::istringstream ss(src);
            std::string line;
            while (std::getline(ss, line)) {
                // 去注释/前导空白
                auto cp = line.find("//");
                if (cp != std::string::npos) line = line.substr(0, cp);
                auto lp = line.find_first_not_of(" \t\r");
                if (lp == std::string::npos) continue;
                line = line.substr(lp);
                if (line.empty() || line[0] == '#') continue;
                // 模式：[static] 返回类型 空格 函数名 ( ... ) {   —— 只取简单顶层定义
                std::string s = line;
                if (s.rfind("static ", 0) == 0) s = s.substr(7);
                size_t paren = s.find('(');
                if (paren == std::string::npos || paren == 0) continue;
                // 左花括号必须在 ')' 之后（函数定义而非调用/声明），且不是 ';'
                size_t close = s.find(')', paren);
                if (close == std::string::npos) continue;
                size_t brace = s.find('{', close);
                if (brace == std::string::npos) continue;
                std::string head = s.substr(0, paren);
                // 函数名 = head 最后一个 token；返回类型存在（head 至少两个 token）
                std::istringstream hs(head);
                std::string tok, last;
                int n = 0;
                while (hs >> tok) { last = tok; n++; }
                if (n < 2 || last.empty()) continue;
                // 函数名只能含标识符字符
                bool ident = true;
                for (char c : last) if (!(isalnum((unsigned char)c) || c == '_')) { ident = false; break; }
                if (!ident || reserved.count(last)) continue;
                // 排除 lax_extension_register / main 等入口
                if (last == "main" || last.rfind("lax_", 0) == 0) continue;
                if (std::find(names.begin(), names.end(), last) == names.end()) names.push_back(last);
            }
        }
        closedir(d);
    }
    std::string out = "// 由 xen pack 自动生成：普通 C++ 函数一键导出（ABI 2）\n"
                      "#include \"abi2.h\"\n"
                      "extern \"C\" void lax_extension_register(LaxVM* vm) {\n";
    for (auto& n : names)
        out += "    XenABI::exportFn(vm, \"" + moduleName + "\", \"" + n + "\", &" + n + ");\n";
    out += "}\n";
    if (fnNames) *fnNames = names;
    return out;
}

bool pkgCompileCppExt(const std::string& cxxDir, const std::string& outSo, std::string* err,
                      uint8_t targetArch, const std::string& makefile,
                      const std::string& moduleName, bool autoExport) {
    // 收集 .cpp 源文件
    std::vector<std::string> sources;
    {
        DIR* d = opendir(cxxDir.c_str());
        if (d) {
            while (struct dirent* e = readdir(d)) {
                std::string fn = e->d_name;
                if (fn.size() > 4 && fn.substr(fn.size() - 4) == ".cpp")
                    sources.push_back(pathJoin(cxxDir, fn));
            }
            closedir(d);
        }
    }
    if (sources.empty()) { if (err) *err = "纯 C++ 项目 .c++/ 下没有 .cpp 源文件"; return false; }

    // mkstemps 会预创建空文件；Makefile 模式下须删除，否则 make 视目标为最新而跳过编译
    unlink(outSo.c_str());

    std::string cxx, extra;
    if (!pkgCxxForArch(targetArch, cxx, extra, err)) return false;

    // 临时目录写 abi.h / abi2.h / 自动导出桩
    std::string tmp = pkgTmpDir() + "/xen_cpp_XXXXXX";
    if (mkdtemp(&tmp[0]) == nullptr) {
        if (err) *err = "无法创建临时目录（TMPDIR=" + pkgTmpDir() + "）";
        return false;
    }
    auto writeTmp = [&](const std::string& name, const std::string& content) -> bool {
        FILE* f = fopen(pathJoin(tmp, name).c_str(), "wb");
        if (!f) return false;
        fwrite(content.data(), 1, content.size(), f);
        fclose(f);
        return true;
    };
    bool ok = writeTmp("abi.h", embeddedAbiHeader()) && writeTmp("abi2.h", embeddedAbi2Header());
    // 生成合并源：#include 全部 .cpp + 自动导出桩，保证函数与桩同 TU。
    // include 用绝对路径（combined.cpp 在临时目录，相对路径会解析失败）。
    char cwdBuf[4096];
    std::string absRoot = getcwd(cwdBuf, sizeof cwdBuf) ? cwdBuf : ".";
    std::string combined = "// 由 xen 生成：合并所有 .cpp 以保证自动导出可见\n";
    for (auto& s : sources) {
        std::string abs = (s.find('/') == 0) ? s : pathJoin(absRoot, s);
        combined += "#include \"" + abs + "\"\n";
    }
    combined += autoExport ? pkgGenAutoExport(cxxDir, moduleName, nullptr)
                           : std::string("#include \"abi2.h\"\n// 用户自建 lax_extension_register\n");
    ok &= writeTmp("combined.cpp", combined);
    std::string genPath = pathJoin(tmp, "combined.cpp");

    std::string cmd;
    if (!makefile.empty()) {
        // Makefile 模式：变量传入 CXX/CXXFLAGS/OUT/ABI_DIR/SRC，Makefile 用 $(SRC) 编译。
        std::string mk = makefile;
        std::string mkDir = mk.substr(0, mk.find_last_of('/'));
        std::string mkFile = mk.substr(mk.find_last_of('/') + 1);
        std::string absMkDir = (mkDir.empty() || mkDir == ".") ? absRoot
                               : (mkDir.find('/') == 0 ? mkDir : pathJoin(absRoot, mkDir));
        cmd = "make -C '" + absMkDir + "' -f '" + mkFile +
              "' CXX='" + cxx + "' CXXFLAGS='-shared -fPIC -O2 -std=c++17" + extra +
              "' OUT='" + outSo + "' ABI_DIR='" + tmp + "' SRC='" + genPath + "'";
    } else {
        cmd = cxx + " -shared -fPIC -O2 -std=c++17" + extra +
              " -I'" + tmp + "' -I'" + cxxDir + "' '" + genPath + "' -o '" + outSo + "' 2>&1";
    }
    if (!ok) { if (err) *err = "无法写入临时头文件"; return false; }
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) { if (err) *err = "无法调用编译器/make"; return false; }
    std::string out;
    char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    int rc = pclose(p);
    // 清理临时目录（含生成文件）
    for (auto& f : {"abi.h", "abi2.h", "auto_export.cpp", "combined.cpp"})
        unlink(pathJoin(tmp, f).c_str());
    rmdir(tmp.c_str());
    if (rc != 0) { if (err) *err = "C++ 扩展编译失败:\n" + out; return false; }
    return true;
}

} // namespace lax
