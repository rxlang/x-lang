// error_tips.h - 报错友好提示（表驱动 + 动态生成）
//
// 错误消息打印后追加一行「  ↳ 提示: ...」。匹配规则与提示文案集中在
// error_tips.cpp 的 kTips 表里（数据驱动，不在各报错点硬编码）；提示模板
// 支持 {占位} 从消息里提取参数动态填充，个别条目再按运行时上下文动态生成
// （如 NameError 的名字若是内置方法名，提示管道占位写法 _.<name>()）。
#pragma once
#include <map>
#include <string>
#include <cstdio>

namespace lax {

class VM;

// {占位} 模板匹配：pattern 的字面段与 {name} 段交替，整串匹配 msg，
// 段间文本按名字捕获进 out；同名占位多次出现时值必须一致。失败返回 false。
bool tipExtract(const std::string& msg, const std::string& pattern,
                std::map<std::string, std::string>& out);

// 模板填充：{name} 替换为 ctx[name]，未知占位原样保留。
std::string tipFill(const std::string& tmpl,
                    const std::map<std::string, std::string>& ctx);

// 查 kTips 表生成提示文案；无命中返回空串。
// kindHint: 消息自身没有「XXXError: 」前缀时的类别（编译错误传 "SyntaxError"）。
// vm: 非空时启用动态检测（NameError 名是否为内置方法名等）。
// errLine: 出错行原文（可空），供动态提示按行首词等上下文精修归因。
std::string errorTipFor(const std::string& msg, const char* kindHint = nullptr,
                        VM* vm = nullptr, const std::string& errLine = "");

// 打印提示行（"  ↳ 提示: ..."）；无提示时不输出任何内容。
void printErrorTip(FILE* f, const std::string& msg, const char* kindHint = nullptr,
                   VM* vm = nullptr, const std::string& errLine = "");

}  // namespace lax
