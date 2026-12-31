// usage.cpp — 统一用法表的唯一访问入口（数据源 cli_text.h + native_usage_table.h）
#include "usage.h"
#include "cli_text.h"

namespace usagetbl {

std::string usageOf(const std::string& key) { return clitext::usageOf(key); }
std::string detailOf(const std::string& key) { return clitext::detailOf(key); }
bool exists(const std::string& key) { return clitext::find(key) != nullptr; }

std::vector<std::string> symbolKeys(const std::string& prefix) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < clitext::ITEM_COUNT; ++i) {
        const auto& it = clitext::ITEMS[i];
        if (it.page != 0) continue;
        if (!prefix.empty() && std::string(it.cmd).find(prefix) == std::string::npos) continue;
        out.push_back(it.cmd);
    }
    return out;
}

} // namespace usagetbl
