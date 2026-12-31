// usage.h — 运行时读取统一用法表（实现见 usage.cpp，数据源仅 cli_text.h）
#pragma once
#include <string>
#include <vector>

namespace usagetbl {

// 返回单行用法；未知 key 返回空串
std::string usageOf(const std::string& key);

// 返回详细用法；未知 key 返回空串
std::string detailOf(const std::string& key);

// 判断 key 是否在用法表中
bool exists(const std::string& key);

// 列出语法/符号 key（page == 0），可按前缀过滤
std::vector<std::string> symbolKeys(const std::string& prefix = "");

} // namespace usagetbl
