// dl.h — x-lang 下载器与自定义下载配置（.x/d/d.x / .x/d/d.json）
#pragma once
#include <string>
#include <vector>

struct DlConfig {
    std::string githubOfficial = "https://github.com/";
    std::vector<std::string> githubMirrors;   // 镜像前缀，末尾带 '/'
    std::string giteeRepo = "gitrtcn/x-lang";
    std::string giteeBase = "https://gitee.com/gitrtcn/x-lang";
    bool useGitee = true;
    std::vector<std::string> downloaders;     // 优先级：wget / curl / builtin
    std::string configPath;                   // 实际读取的配置文件路径（空 = 内置默认）
};

struct DlCustomState {
    bool fileExists = false;
    bool changedFromStub = false;
    bool decided = false;       // 当前哈希是否已做过 y/n 决策
    bool approved = false;      // 当前哈希是否被批准使用
    std::string hash;
    std::string stubHash;
    std::string scriptPath;
    std::string statePath;
};

// 统一 curl 网络参数（XEN_NET_* 环境变量覆盖）
std::string dlCurlNetOpts();

// 加载 .x/d/d.json（项目级优先，其次 $X_HOME/d/d.json），缺失时在项目里落地默认配置
DlConfig dlConfigLoad();

// 对 GitHub 源应用配置的镜像前缀；返回候选 URL（含原站兜底）
std::vector<std::string> dlMirrorUrls(const DlConfig& cfg, const std::vector<std::string>& urls);

// 单 URL 下载（按 downloaders 优先级，不含自定义 d.x 逻辑）
bool dlHttpGet(const std::string& url, const std::string& out);

// 候选 URL 列表下载（先按审批状态使用自定义 d.x，再回退 wget / curl / builtin）
bool dlDownloadCandidates(const std::vector<std::string>& candidates,
                          const std::string& out,
                          const std::string& expectedSha = "");

// 下载过程中是否收到过 Ctrl+C（SIGINT）。调用方在 dlDownloadCandidates/dlHttpGet
// 返回 false 后查询：为 true 表示用户主动取消，应清理现场并以 130 退出，
// 而不是继续尝试下一镜像/下载器。
bool dlWasInterrupted();

// 自定义下载逻辑状态（供 xen download --status 与测试）
DlCustomState dlCustomState();
