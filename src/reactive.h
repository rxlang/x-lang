// reactive.h - Vue 风格原生响应式原语：ref / reactive / computed / watch /
// createApp(.mount) / defineModel / h（虚拟节点）。语言内核的一部分，不是标准库包。
#pragma once
#include "common.h"

namespace lax {
class VM;
class ModuleObj;

// 创建内置模块 `app`（import app / import class app.* ）
ModuleObj* createAppModule(VM& vm);
} // namespace lax
