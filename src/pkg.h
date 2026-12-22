// pkg.h - xen 包管理：清单 / .xe 容器 / 安装布局 / _x_ 缓存 / 架构标记
//
// 模型对齐 npm：x.json（应用清单，可自定义指令）、x.mod.json（模块清单）、
// x.lock.json（依赖锁）。包产物是 .xe —— 自定义二进制容器（不是 zip），
// 内含元信息、.e（x 二进制 IR）与各平台 C++ 扩展（按 arch 标记，安装时
// 只取当前平台，缺了报错）。
#pragma once
#include "common.h"
#include "ir.h"

namespace lax {

// ---------------------------------------------------------------- 架构标记
enum : uint8_t {
    XE_ARCH_ANY = 0,
    XE_ARCH_X86_64 = 1,
    XE_ARCH_X86 = 2,
    XE_ARCH_AARCH64 = 3,
    XE_ARCH_ARMV7 = 4,
    XE_ARCH_AARCH64_BIONIC = 5,  // Android/Termux (bionic libc), aarch64
    XE_ARCH_ARMV7_BIONIC = 6,    // Android/Termux (bionic libc), armv7
};
uint8_t pkgCurrentArch();
const char* pkgArchName(uint8_t a);
// "x86_64" / "x86" / "aarch64" / "armv7" / "aarch64-bionic" / "armv7-bionic"
// / "any" → arch id；无法识别返回 XE_ARCH_ANY 且 ok=false
uint8_t pkgArchFromName(const std::string& name, bool* ok = nullptr);

// ---------------------------------------------------------------- 路径
std::string pkgHome();                       // $X_HOME，默认 ~/.x
std::string pkgModuleRoot(bool local);       // <root>/module（local=true → ./.x/module）
std::string pkgModuleDir(const std::string& name, bool local);
// 查已安装包的导出面：先项目 .x/module/，再全局 ~/.x/module/
bool pkgFindInstalledExport(const std::string& name, std::vector<uint8_t>& out,
                            std::string* pathOut = nullptr);
// 原生包机制：查已安装包中当前平台的 C++ 扩展 .so
// （<module>/<name>/c++/<arch>/*.so，先项目 .x/module/ 再全局 ~/.x/module/）。
// 找到返回 true 并写入 soPath。import 未命中内置模块/export.e 时由 VM 加载。
bool pkgFindInstalledSo(const std::string& name, std::string* soPath = nullptr);
bool pkgReadFile(const std::string& path, std::vector<uint8_t>& out);
// 文件指纹口径（与 XECCH 缓存一致）：存在则给秒级 mtime + size
bool pkgFileStat(const std::string& path, int64_t& mtime, uint64_t& size);
// 与 XECCH 相同的 buildId（当前 xen 可执行文件 mtime+size），编译器变化即整体失效
std::string pkgBuildId();
bool pkgWriteFile(const std::string& path, const void* data, size_t n);
bool pkgMkdirs(const std::string& path);

// ---------------------------------------------------------------- 哈希
std::string pkgSha256Hex(const std::string& data);

// ---------------------------------------------------------------- 源缓存 / .xgit
// 源缓存目录：<pkgHome>/cache/<scope>/<name>（下载的 .xe 按 source_hash 比对复用）
std::string pkgSourceCacheDir(const std::string& scope, const std::string& name);
// 本地 .xgit 目录（项目根 .xgit，与 .git 对应）：存 index.json + history.jsonl
std::string xgitDir();

// ---------------------------------------------------------------- 清单
struct PkgManifest {
    std::string name, version;
    std::string entry = "src/main.x";        // 入口源码
    std::string exportFile;                  // 导出面（模块包默认 src/export.x）
    bool isModule = false;
    bool isNative = false;                   // 纯原生包：API 全由 c++/<arch>/*.so 提供，无 export.e
    bool isCpp = false;                      // 纯 C++ 项目：无 .x 入口/导出面，函数自动导出
    std::string makefile;                    // 自定义 Makefile 路径（清单 makefile 字段）
    std::vector<std::string> cxx;            // .c++/<名>.cpp 扩展列表
    std::map<std::string, std::string> deps; // 依赖名 → 版本约束
    std::map<std::string, std::string> scripts;  // x.json 自定义指令（npm 式）
    std::string registryJson;                // x.json registry 段（原样 JSON 文本）
    std::string rawJson;                     // 完整清单（meta.json 用）
    std::string dir;                         // 清单所在目录
};
// dir 下找 x.mod.json（模块）或 x.json（应用）；找不到返回 false
bool pkgLoadManifest(const std::string& dir, PkgManifest& out, std::string* err);
// 生成模块/应用脚手架清单文本
std::string pkgMakeAppJson(const std::string& name);
std::string pkgMakeModJson(const std::string& name);
std::string pkgMakeCppJson(const std::string& name);   // 纯 C++ 项目清单
std::string pkgMakeLockJson();   // 空锁
// 更新 dir 下的 x.lock.json：记录 name → version + integrity（npm lock 简化版）
void pkgUpdateLockEntry(const std::string& dir, const std::string& name,
                        const std::string& version, const std::string& integrity);

// ---------------------------------------------------------------- .xe 容器
struct XeFile {
    std::string path;        // 包内相对路径（module/x.e、c++/<arch>/x.so …）
    uint8_t arch = XE_ARCH_ANY;
    uint8_t kind = 0;        // 0=module .e  1=export.e  2=so  3=meta  4=other
    std::vector<uint8_t> data;
};
struct XePkg {
    std::string manifestJson;
    std::vector<XeFile> files;
};
std::vector<uint8_t> xeWrite(const XePkg& pkg);
bool xeRead(const std::vector<uint8_t>& blob, XePkg& out, std::string* err);

// ---------------------------------------------------------------- _x_ 缓存
// 运行时 IR 生成的 .e 缓存（Python __pycache__ 同款思路）：
// <entry目录>/_x_/<entry去扩展名>.e，内含源码指纹（path+mtime+size），全命中才复用。
bool xcacheLoad(const std::string& entryPath, std::vector<uint8_t>& irOut);
void xcacheStore(const std::string& entryPath, const std::vector<uint8_t>& irBytes,
                 const std::vector<std::string>& sources);

// ---------------------------------------------------------------- C++ 扩展
// targetArch = XE_ARCH_ANY 表示当前平台；其余按目标架构交叉编译
// （bionic 目标需环境变量 ANDROID_NDK 指向 NDK 根目录）。
bool pkgCompileCxx(const std::string& srcPath, const std::string& outSo, std::string* err,
                   uint8_t targetArch = XE_ARCH_ANY);

// 纯 C++ 扩展编译：扫描 .cpp 顶层函数生成自动导出桩，用 abi2.h 一起编译。
// makefile 非空时改用 make -f <makefile>（传入 CXX/CXXFLAGS/OUT/ABI_DIR 变量）。
bool pkgCompileCppExt(const std::string& cxxDir, const std::string& outSo, std::string* err,
                      uint8_t targetArch, const std::string& makefile,
                      const std::string& moduleName, bool autoExport);
// 生成自动导出桩源码（供调试/自定义 Makefile 复用）：返回 C++ 源文本
std::string pkgGenAutoExport(const std::string& cxxDir, const std::string& moduleName,
                             std::vector<std::string>* fnNames);

} // namespace lax
