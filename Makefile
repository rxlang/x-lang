# x-lang 编译器与运行时
#
# 构建目标
# --------
#   make                 构建本机版本
#   make arm             交叉编译 → 32 位 ARM（armv7 hard-float）
#   make arm64           交叉编译 → 64 位 ARM（AArch64）
#   make x86-32          交叉编译 → 32 位 x86（i686）
#   make TARGET=arm64    等价于 make arm64
#   make STATIC=1 [目标] 静态链接（发布交叉构建用，不依赖目标机 glibc / 动态加载器）
#   make arm-bionic      交叉编译 → 32 位 ARM（Android/Termux bionic，NDK）
#   make arm64-bionic    交叉编译 → 64 位 ARM（Android/Termux bionic，NDK）
#   make CROSS_COMPILE=xxx-linux-gnu-   自定义工具链前缀
#
#   bionic 构建需要 ANDROID_NDK 指向 NDK 根目录（如 ~/android-ndk-r27c），
#   以及 BIONIC_OPENSSL_DIR 指向静态 OpenSSL 前缀（由 scripts/build-android-openssl.sh
#   生成，CI 自动构建并缓存）；产物供 Termux / Android 使用（glibc 二进制在
#   Android 上会被 seccomp 以 SIGSYS 杀掉，静态/动态都不行）。
#   bionic 不支持 System V 信号量/消息队列/共享内存（见 docs/api/STDLIB.md）。
#
# 测试
# ----
#   make test            单元测试 + 功能测试 + JIT 一致性
#   make test-san        TSAN 线程安全检测
#   make test-asan       ASAN 内存安全检测
#
# 工具链
# ------
#   make crosstool       用 crosstool-NG 构建交叉编译工具链（见 crosstool/README.md）

CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wno-unused-function -Wno-unused-variable -fPIC

# ---------- 目标平台（交叉编译） ----------
TARGET ?= native
BUILD  := build/$(TARGET)

# 链接方式：
#   - bionic 目标（Android/Termux）：动态链接 bionic libc（系统自带），但静态链接
#     libc++（-static-libstdc++），避免产物额外依赖 libc++_shared.so。
#   - STATIC=1：glibc 交叉构建全静态，避免目标机 glibc / 动态加载器不匹配导致
#     "cannot execute: required file not found"。
#   - native：动态链接，保留 dlopen 扩展能力。
ifneq ($(filter arm-bionic arm64-bionic,$(TARGET)),)
LDFLAGS = -ldl -lm -pthread -static-libstdc++
else ifeq ($(STATIC),1)
# 静态链接 OpenSSL 的 libcrypto.a 需要 pthread / dl
LDFLAGS = -static -ldl -lm -pthread
else
LDFLAGS = -ldl -lm -rdynamic
endif

# 各目标的默认工具链前缀与架构参数
DEFAULT_CROSS :=
ARCH_CXXFLAGS :=
ifeq ($(TARGET),arm)
  DEFAULT_CROSS := arm-linux-gnueabihf-
  ARCH_CXXFLAGS := -marm -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard
endif
ifeq ($(TARGET),arm64)
  DEFAULT_CROSS := aarch64-linux-gnu-
  ARCH_CXXFLAGS := -march=armv8-a
endif
ifeq ($(TARGET),x86-32)
  DEFAULT_CROSS := i686-linux-gnu-
  ARCH_CXXFLAGS := -m32
endif

# bionic 目标用 NDK 自带 clang++ wrapper（自动带 --target / --sysroot），
# 需 ANDROID_NDK 指向 NDK 根目录。API 24 兼顾 Termux 最低支持版本。
ANDROID_NDK ?=
NDK_TOOLCHAIN := $(ANDROID_NDK)/toolchains/llvm/prebuilt/linux-x86_64/bin
ifeq ($(TARGET),arm-bionic)
  TOOL_CXX := $(NDK_TOOLCHAIN)/armv7a-linux-androideabi24-clang++
  TOOL_CC := $(NDK_TOOLCHAIN)/armv7a-linux-androideabi24-clang
  ARCH_CXXFLAGS := -march=armv7-a -mfloat-abi=softfp -mfpu=vfpv3
endif
ifeq ($(TARGET),arm64-bionic)
  TOOL_CXX := $(NDK_TOOLCHAIN)/aarch64-linux-android24-clang++
  TOOL_CC := $(NDK_TOOLCHAIN)/aarch64-linux-android24-clang
  ARCH_CXXFLAGS := -march=armv8-a
endif

CROSS ?= $(DEFAULT_CROSS)
ifeq ($(TARGET),native)
  TOOL_CXX := $(CXX)
  TOOL_CC := gcc
else ifneq ($(filter arm-bionic arm64-bionic,$(TARGET)),)
  # TOOL_CXX / TOOL_CC 已由上面的 NDK wrapper 设定
else
  TOOL_CXX := $(CROSS)$(CXX)
  TOOL_CC := $(CROSS)gcc
endif

# ---------- 第三方依赖 ----------
# SLJIT（BSD-2-Clause）：跨架构 JIT 代码生成库
# 放在 third_party/sljit，仅保留 x-lang 需要的架构后端（x86/x86-64/ARM/ARM64）。
# SLJIT 通过编译期宏自动选择架构后端，交叉编译无需额外配置。
SLJIT_DIR := third_party/sljit
# 满血标准库的单文件 C++ 依赖：nlohmann/json + 自写 header-only xhash
STDLIB_INC := -Ithird_party -Ithird_party/xhash
SLJIT_INC := -I$(SLJIT_DIR) $(STDLIB_INC) -Isrc/native

# fiso/socket/openssl 全平台内嵌为标准库（含 Android/bionic）。
# - 原生与 glibc 交叉：链接系统/多架构 libssl-dev（CI 按架构分仓配置 apt：
#   x86 走 archive，arm64/armhf 走 ports.ubuntu.com）。
# - bionic：NDK 不附带 OpenSSL 开发库，由 BIONIC_OPENSSL_DIR 指向
#   scripts/build-android-openssl.sh 交叉编译出的静态 OpenSSL 前缀。
#   bionic 另不支持 System V 信号量/消息队列/共享内存，fiso 对应函数会抛 OSError。
# 如需关闭内嵌（例如本地无 OpenSSL），可显式 make BUILTIN_NATIVE=0。
BUILTIN_NATIVE ?= 1
ifeq ($(BUILTIN_NATIVE),1)
ifneq ($(filter arm-bionic arm64-bionic,$(TARGET)),)
BIONIC_OPENSSL_DIR ?=
ifeq ($(BIONIC_OPENSSL_DIR),)
$(error arm-bionic/arm64-bionic 内嵌原生库需要 BIONIC_OPENSSL_DIR（静态 OpenSSL 前缀）；请运行 scripts/build-android-openssl.sh 生成，或 make BUILTIN_NATIVE=0 关闭)
endif
OPENSSL_INC := -I$(BIONIC_OPENSSL_DIR)/include
OPENSSL_LDLIBS := $(BIONIC_OPENSSL_DIR)/lib/libssl.a $(BIONIC_OPENSSL_DIR)/lib/libcrypto.a
else
OPENSSL_LDLIBS ?= -lssl -lcrypto
endif
NATIVE_SRCS := $(wildcard src/native/*.cpp) $(wildcard src/native/*/*.cpp)
NATIVE_FLAGS :=
else
OPENSSL_INC :=
OPENSSL_LDLIBS :=
NATIVE_SRCS :=
NATIVE_FLAGS := -DXEN_NO_BUILTIN_NATIVE
endif

SRCS := $(wildcard src/*.cpp) $(NATIVE_SRCS)
OBJS := $(patsubst src/%.cpp,$(BUILD)/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)

# 构建标识：`xen --version` 会打印出来，用来区分「源码已更新但二进制还是旧的」
LAX_COMMIT := $(shell git rev-parse --short HEAD 2>/dev/null)
LAX_BUILD_DATE := $(shell date -u +%Y-%m-%dT%H:%M:%SZ)
ifneq ($(LAX_COMMIT),)
BUILD_INFO_FLAGS := -DLAX_COMMIT='"$(LAX_COMMIT)"' -DLAX_BUILD_DATE='"$(LAX_BUILD_DATE)"'
endif

ALL_CXXFLAGS := $(CXXFLAGS) $(ARCH_CXXFLAGS) $(BUILD_INFO_FLAGS) $(NATIVE_FLAGS) $(OPENSSL_INC)

all: $(BUILD)/xen

$(BUILD)/xen: $(OBJS) $(BUILD)/sljit.o $(BUILD)/sqlite3.o
	$(TOOL_CXX) $(ALL_CXXFLAGS) -o $@ $(OBJS) $(BUILD)/sljit.o $(BUILD)/sqlite3.o $(LDFLAGS) $(OPENSSL_LDLIBS)

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	@mkdir -p $(dir $@)
	$(TOOL_CXX) $(ALL_CXXFLAGS) $(SLJIT_INC) -MMD -MP -c -o $@ $<

# SLJIT 以独立编译单元构建（它是一个大文件，且内部使用条件编译选择架构后端）
$(BUILD)/sljit.o: $(SLJIT_DIR)/sljitLir.c | $(BUILD)
	$(TOOL_CXX) $(ALL_CXXFLAGS) $(SLJIT_INC) -c -o $@ $<

# SQLite amalgamation（公有领域单文件）：SQL API 与注册表的存储引擎。
# WAL + 每进程独立连接正是它的模型；单文件、无外部依赖，交叉编译同样直接编。
# 注意：必须按 C 编译（g++ 会按 C++ 解析，sqlite3.c 里的 new 等标识符会炸）。
ALL_CFLAGS := -O2 -Wall -fPIC $(ARCH_CXXFLAGS)
$(BUILD)/sqlite3.o: third_party/sqlite/sqlite3.c | $(BUILD)
	$(TOOL_CC) $(ALL_CFLAGS) -DSQLITE_THREADSAFE=1 -c -o $@ $<

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf build

# ---------- 交叉编译快捷目标 ----------
arm:
	@$(MAKE) TARGET=arm all

arm64:
	@$(MAKE) TARGET=arm64 all

x86-32:
	@$(MAKE) TARGET=x86-32 all

arm-bionic:
	@$(MAKE) TARGET=arm-bionic all

arm64-bionic:
	@$(MAKE) TARGET=arm64-bionic all

# ---------- 测试 ----------
# 编译单元测试（复用所有源码 .o，排除含 main 的 main.o）
UNIT_SRCS := $(filter-out src/main.cpp,$(SRCS))
UNIT_OBJS := $(UNIT_SRCS:src/%.cpp=$(BUILD)/test_%.o)
# 单元测试的 .o 同样要跟踪头文件，否则改了 .h 只重编部分 .o，
# 两份结构体布局不一致 → 链接出来的测试二进制会以莫名其妙的方式崩（如 SIGFPE）。
UNIT_DEPS := $(UNIT_OBJS:.o=.d)

$(BUILD)/test_%.o: src/%.cpp | $(BUILD)
	@mkdir -p $(dir $@)
	$(TOOL_CXX) $(ALL_CXXFLAGS) $(SLJIT_INC) -MMD -MP -c -o $@ $<

$(BUILD)/unit_tests: tests/unit_tests.cpp $(UNIT_OBJS) $(BUILD)/sljit.o $(BUILD)/sqlite3.o
	$(TOOL_CXX) $(ALL_CXXFLAGS) -o $@ tests/unit_tests.cpp $(UNIT_OBJS) $(BUILD)/sljit.o $(BUILD)/sqlite3.o $(LDFLAGS) $(OPENSSL_LDLIBS)

# make test：构建 + 单元测试 + .x 集成测试 + JIT 一致性
test: $(BUILD)/xen $(BUILD)/unit_tests
	@echo "== 单元测试 =="
	@$(BUILD)/unit_tests
	@echo "== 功能测试 =="
	@for t in tests/new_features.x tests/advanced_features.x tests/full_test.x tests/regression.x tests/jit_semantics.x tests/jit_builtins.x tests/stdlib.x \
	          tests/smoke.x tests/language_core.x tests/patterns_features.x tests/oop_types.x \
	          tests/stdlib_api.x tests/concurrency_api.x tests/comprehensive.x \
	          tests/exceptions.x tests/del.x tests/genexpr.x tests/module_name.x tests/import_decl.x tests/expr_forms.x tests/properties.x tests/delegation.x tests/typeclasses.x tests/reactive_app.x tests/extension_newtype.x \
	          tests/random_module.x tests/bytearray.x tests/fixes.x tests/sql_registry.x \
	          tests/limits_implemented.x tests/introspection.x tests/feature_matrix.x \
	          tests/type_alias_closure.x tests/oop_comp_cell.x tests/reflect_control.x tests/file_metaprogramming.x tests/strings_exceptions.x tests/regex_flags.x \
	          tests/incdec_and_friends.x tests/attributes.x tests/hygienic_macros.x tests/methods_extend.x tests/context_keywords.x tests/expansion_conflicts.x \
	          tests/closure_layer.x tests/syntax_wishes.x tests/pkgmodel/main.x tests/peg_parser.x tests/peg_composable.x tests/quote_codegen.x \
	          tests/dynamic_proxy.x tests/spi_loader.x tests/cordis.x \
	          tests/buildgraph.x tests/sourcemap.x tests/adv_opt.x tests/system_popen.x tests/diagnostics_contract.x tests/generic_annotations.x; do \
		out=$$($(BUILD)/xen run $$t 2>&1); \
		if echo "$$out" | grep -q "PASSED"; then echo "  [PASS] $$t"; \
		else echo "  [FAIL] $$t: $$out"; exit 1; fi; \
	done
	@echo "== 内置原生标准库（fiso / socket / openssl，干净 X_HOME） =="
	@rm -rf $(BUILD)/native_home && mkdir -p $(BUILD)/native_home
	@out=$$(X_HOME=$(BUILD)/native_home $(BUILD)/xen run tests/native_builtins.x 2>&1); \
	if echo "$$out" | grep -q "PASSED"; then echo "  [PASS] tests/native_builtins.x"; \
	else echo "  [FAIL] tests/native_builtins.x: $$out"; exit 1; fi
	@echo "== xen help 统一用法表与单文件扩展内嵌 =="
	@$(BUILD)/xen help openssl.hash | grep -q "openssl.hash(data" || \
	 { echo "  [FAIL] xen help openssl.hash"; exit 1; }
	@$(BUILD)/xen help system.popen | grep -q "system.popen(cmd" || \
	 { echo "  [FAIL] xen help system.popen"; exit 1; }
	@$(BUILD)/xen help fiso.read | grep -q "fiso.read(fd, n" || \
	 { echo "  [FAIL] xen help fiso.read"; exit 1; }
	@$(BUILD)/xen help sourcemap.emit_line | grep -q "last_line" || \
	 { echo "  [FAIL] xen help sourcemap.emit_line"; exit 1; }
	@$(BUILD)/xen help -l native | grep -q "仅位置参数" || \
	 { echo "  [FAIL] xen help native"; exit 1; }
	@echo "  [PASS] xen help 用法表查询"
	@echo "== 诊断口径与词法边界 =="
	@mkdir -p $(BUILD)/diag_smoke
	@printf 'x = "$${"\nprint(x)\n' > $(BUILD)/diag_smoke/dollar.x
	@out=$$($(BUILD)/xen run $(BUILD)/diag_smoke/dollar.x 2>&1); \
	if [ "$$out" = '$${' ]; then echo "  [PASS] 普通字符串里的 \$${ 不触发插值"; \
	else echo "  [FAIL] 普通字符串里的 \$${ 被吞: $$out"; exit 1; fi
	@printf 'x = `a$${T`\n' > $(BUILD)/diag_smoke/unclosed.x
	@out=$$($(BUILD)/xen run $(BUILD)/diag_smoke/unclosed.x 2>&1); \
	if echo "$$out" | grep -q "插值未闭合" && echo "$$out" | grep -q ":1:7:"; then \
		echo "  [PASS] 反引号插值未闭合定位到 \$${ 所在行列"; \
	else echo "  [FAIL] 插值未闭合报错: $$out"; exit 1; fi
	@printf '中文 = 1\n' > $(BUILD)/diag_smoke/cn.x
	@out=$$($(BUILD)/xen run $(BUILD)/diag_smoke/cn.x 2>&1); \
	if echo "$$out" | grep -q "仅支持 ASCII" && echo "$$out" | grep -q "U+4E2D"; then \
		echo "  [PASS] 中文标识符报 ASCII 限制与码点"; \
	else echo "  [FAIL] 中文标识符报错: $$out"; exit 1; fi
	@printf 'd = {}\nd.中文 = 1\n' > $(BUILD)/diag_smoke/cn_attr.x
	@out=$$($(BUILD)/xen run $(BUILD)/diag_smoke/cn_attr.x 2>&1); \
	if echo "$$out" | grep -q "仅支持 ASCII"; then \
		echo "  [PASS] 中文属性名报 ASCII 限制"; \
	else echo "  [FAIL] 中文属性名报错: $$out"; exit 1; fi
	@$(BUILD)/xen help os.system | grep -q "os.system(cmd)" || \
	 { echo "  [FAIL] xen help os.system"; exit 1; }
	@$(BUILD)/xen help system.system | grep -q "system.system(cmd)" || \
	 { echo "  [FAIL] xen help system.system"; exit 1; }
	@$(BUILD)/xen help types | grep -q "list\[Frag\]" || \
	 { echo "  [FAIL] xen help types"; exit 1; }
	@mkdir -p $(BUILD)/ext_smoke
	@cp extensions/demo.cpp $(BUILD)/ext_smoke/demo.cpp
	@printf 'import mathx\nprint(mathx.sqr(7), mathx.greet("x"))\n' > $(BUILD)/ext_smoke/app.x
	@$(BUILD)/xen build $(BUILD)/ext_smoke/app.x --ext $(BUILD)/ext_smoke/demo.cpp -o $(BUILD)/ext_smoke/app_cpp >/dev/null && \
	 $(BUILD)/ext_smoke/app_cpp | grep -q "49 Hello, x!" || \
	 { echo "  [FAIL] xen build 单文件焊入 .cpp 扩展"; exit 1; }
	@g++ -std=c++17 -shared -fPIC -Isrc -o $(BUILD)/ext_smoke/demo.so $(BUILD)/ext_smoke/demo.cpp
	@$(BUILD)/xen build $(BUILD)/ext_smoke/app.x --ext $(BUILD)/ext_smoke/demo.so -o $(BUILD)/ext_smoke/app_so >/dev/null && \
	 $(BUILD)/ext_smoke/app_so | grep -q "49 Hello, x!" || \
	 { echo "  [FAIL] xen build 单文件焊入 .so 扩展"; exit 1; }
	@echo "  [PASS] xen build 单文件焊入扩展（.cpp / .so）"
	@echo "== xen_cmd 全局指令 =="
	@# xen_cmd 语句把脚本注册成全局 xen 指令。注册写的是 $X_HOME/cmds.json，
	@# 属于全局副作用 —— 用独立的 X_HOME 隔离，绝不碰开发者自己的 ~/.x。
	@rm -rf $(BUILD)/xcmd_home && mkdir -p $(BUILD)/xcmd_home
	@out=$$(X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen run tests/xen_cmd.x 2>&1); \
	if echo "$$out" | grep -q "PASSED" && echo "$$out" | grep -q "MAIN-RAN"; \
		then echo "  [PASS] xen_cmd 语句执行"; \
	else echo "  [FAIL] xen_cmd 语句执行: $$out"; exit 1; fi
	@X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen cmd list | grep -q "xlang-selftest" || \
	 { echo "  [FAIL] xen_cmd 没有注册进全局指令表"; exit 1; }
	@out=$$(X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen xlang-selftest foo 2>&1); \
	if echo "$$out" | grep -q "SELFTEST-OK"; then echo "  [PASS] xen_cmd 指令派发"; \
	else echo "  [FAIL] xen_cmd 指令派发: $$out"; exit 1; fi
	@# 指令体必须拿到命令名之后的参数
	@out=$$(X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen xlang-selftest foo 2>&1); \
	if echo "$$out" | grep -q 'SELFTEST-ARG foo'; then echo "  [PASS] xen_cmd 指令参数"; \
	else echo "  [FAIL] xen_cmd 指令参数: $$out"; exit 1; fi
	@# 派发模式下 __name__ 是指令名，__main__ 保护块不得与指令体重复执行
	@out=$$(X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen xlang-selftest foo 2>&1); \
	if echo "$$out" | grep -q "PASSED" && ! echo "$$out" | grep -q "MAIN-RAN"; \
		then echo "  [PASS] xen_cmd 派发不触发 __main__ 保护块"; \
	else echo "  [FAIL] xen_cmd 派发 __name__ 语义: $$out"; exit 1; fi
	@# 三种 JIT 模式输出一致（注册语句在模块体里，会被 JIT 编译）
	@X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen run --jit-threshold 1 tests/xen_cmd.x > /tmp/xen_xcmd_hot.txt 2>&1
	@X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen run tests/xen_cmd.x > /tmp/xen_xcmd_on.txt 2>&1
	@X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen run --no-jit tests/xen_cmd.x > /tmp/xen_xcmd_off.txt 2>&1
	@if diff -q /tmp/xen_xcmd_hot.txt /tmp/xen_xcmd_off.txt >/dev/null && \
	    diff -q /tmp/xen_xcmd_on.txt  /tmp/xen_xcmd_off.txt >/dev/null; then \
		echo "  [PASS] xen_cmd JIT 一致"; \
	else echo "  [FAIL] xen_cmd JIT 不一致"; \
		diff /tmp/xen_xcmd_hot.txt /tmp/xen_xcmd_off.txt | head -20; exit 1; fi
	@out=$$(X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen cmd info xlang-selftest 2>&1); \
	if echo "$$out" | grep -q "自检命令"; then echo "  [PASS] xen cmd info"; \
	else echo "  [FAIL] xen cmd info: $$out"; exit 1; fi
	@X_HOME=$(BUILD)/xcmd_home $(BUILD)/xen cmd remove xlang-selftest >/dev/null
	@echo "== 全局指令管理（x 侧 cmd 模块 / C++ 侧 ABI 3） =="
	@rm -rf $(BUILD)/xcmd_api_home && mkdir -p $(BUILD)/xcmd_api_home
	@g++ -std=c++17 -shared -fPIC -Isrc -o $(BUILD)/cmd_api_demo.so tests/cmd_api_demo.cpp
	@out=$$(X_HOME=$(BUILD)/xcmd_api_home $(BUILD)/xen run --ext $(BUILD)/cmd_api_demo.so tests/cmd_api_test.x 2>&1); \
	if echo "$$out" | grep -q "PASSED"; then echo "  [PASS] ABI 3 全局指令管理"; \
	else echo "  [FAIL] ABI 3 全局指令管理: $$out"; exit 1; fi
	@echo "== 扩展 ABI 头文件同步 =="
	@# ext_api.cpp 里内嵌了一份 abi.h（xen build/pack 时写给扩展作者）。
	@# 那是手工副本，必须与 src/abi.h 逐字节一致，否则扩展拿到的头文件是旧的。
	@sed -n '/R"LAXABI(/,/^)LAXABI"/p' src/ext_api.cpp | sed '1s/.*R"LAXABI(//' | sed '$$d' > /tmp/xen_abi_embed.h
	@diff -q /tmp/xen_abi_embed.h src/abi.h >/dev/null || \
	 { echo "  [FAIL] ext_api.cpp 内嵌的 abi.h 与 src/abi.h 不一致"; exit 1; }
	@echo "  [PASS] 内嵌 abi.h 与 src/abi.h 一致"
	@echo "== 包机制端到端 =="
	@sh tests/pkg_e2e.sh $(BUILD)/xen
	@echo "== ffi 动态加载 =="
	@XEN=$(abspath $(BUILD)/xen) sh tests/run_ffi.sh $(abspath $(BUILD)/xen)
	@echo "== 错误定位 =="
	@# 子模块里的运行时错误必须报出子模块文件名 + 出错那行源码。
	@# 过去回溯一律显示主脚本名，导致"报错指向第 N 行，而那行是空行"的误导。
	@out=$$($(BUILD)/xen run tests/traceback/main.x 2>&1 || true); \
	if echo "$$out" | grep -q 'File "tests/traceback/helper.x", line 3, in boom' \
	   && echo "$$out" | grep -q '3 |     return items\[3\]'; then \
		echo "  [PASS] 回溯文件名与源码行"; \
	else echo "  [FAIL] 回溯文件名与源码行: $$out"; exit 1; fi
	@# 位置表 (ip,line,col,span) 与运行时错误列/span 共用同一口径：反汇编标注 Lx:col-endCol，
	@# 运行时错误的插入符对准出错列（中文源码按码点计列，不受 UTF-8 字节影响）。
	@out=$$($(BUILD)/xen ast --disasm tests/traceback/span_err.x 2>&1 || true); \
	if echo "$$out" | grep -q 'BINARY_ADD.*; L2:9-2:10'; then \
		echo "  [PASS] 反汇编位置表带列/span"; \
	else echo "  [FAIL] 反汇编位置表: $$out"; exit 1; fi
	@out=$$($(BUILD)/xen run tests/traceback/span_err.x 2>&1 || true); \
	if echo "$$out" | grep -q '^  2 | y = x + ' && echo "$$out" | grep -q '^    |         \^'; then \
		echo "  [PASS] 运行时错误插入符按码点列对齐"; \
	else echo "  [FAIL] 运行时错误插入符: $$out"; exit 1; fi
	@echo "== 编译期拒绝（必须报错，不能崩溃）=="
	@# 超出 int64 的整数字面量必须在编译期被拒绝：过去 strtoull 溢出后静默变 -1，
	@# 脚本拿到一个完全不相干的值。这里同时确认进程没有异常退出（rc 必须是 1）。
	@out=$$($(BUILD)/xen run tests/fixes_overflow.x 2>&1); rc=$$?; \
	if [ $$rc -eq 1 ] && echo "$$out" | grep -q '整数常量超出 64 位有符号范围'; then \
		echo "  [PASS] 整数字面量溢出被拒绝"; \
	else echo "  [FAIL] 整数字面量溢出检查: rc=$$rc $$out"; exit 1; fi
	@# 实现限制：必填仅关键字参数（无默认值）由编译器显式拒绝
	@out=$$($(BUILD)/xen run tests/kwonly_required_rejected.x 2>&1); rc=$$?; \
	if [ $$rc -eq 1 ] && echo "$$out" | grep -q '仅关键字参数 .* 必须有默认值'; then \
		echo "  [PASS] 必填仅关键字参数按限制拒绝"; \
	else echo "  [FAIL] 必填仅关键字参数限制检查: rc=$$rc $$out"; exit 1; fi
	@# 结构性 token（换行/缩进）的 text 为空：报错必须显示可读名字，不能出现空的 ''
	@out=$$($(BUILD)/xen run tests/empty_symbol_rejected.x 2>&1); rc=$$?; \
	if [ $$rc -eq 1 ] && echo "$$out" | grep -q '意外的符号 .<换行>.' && \
	   ! echo "$$out" | grep -q "意外的符号 ''"; then \
		echo "  [PASS] 意外符号报错显示可读 token"; \
	else echo "  [FAIL] 意外符号报错检查: rc=$$rc $$out"; exit 1; fi
	@# 宏 / extend（含 UFCS 方法槽）/ 属性元表：统一「编译期展开冲突」诊断，不静默覆盖
	@for spec in \
	  "macro_expr.x|宏体不是单表达式" \
	  "macro_rec.x|不能递归调用自身" \
	  "ext_existing.x|与类 'P' 已有的方法同名" \
	  "ext_dup.x|重复注册" \
	  "ext_builtin.x|与内建类型 'str' 的已有方法同名" \
	  "meta_reserved.x|与内建特殊名冲突" \
	  "meta_dup.x|重复声明"; do \
		f=$${spec%%|*}; pat=$${spec#*|}; \
		out=$$($(BUILD)/xen run tests/conflicts/$$f 2>&1); rc=$$?; \
		if [ $$rc -eq 1 ] && echo "$$out" | grep -q "编译期展开冲突：" && \
		   echo "$$out" | grep -q "$$pat"; then \
			echo "  [PASS] 编译期展开冲突: $$f ($$pat)"; \
		else echo "  [FAIL] 编译期展开冲突 $$f: rc=$$rc $$out"; exit 1; fi; \
	done
	@echo "== JIT 一致性 =="
	@# 三种模式必须逐字节一致：默认阈值 / 强制首调即编译（--jit-threshold 1，
	@# 让每个函数都真正走 JIT 代码路径）/ 纯解释器。
	@for t in tests/regression.x tests/jit_semantics.x tests/jit_builtins.x tests/full_test.x \
	          tests/new_features.x tests/advanced_features.x tests/smoke.x tests/stdlib.x \
	          tests/language_core.x tests/patterns_features.x tests/oop_types.x \
	          tests/stdlib_api.x tests/concurrency_api.x tests/comprehensive.x \
	          tests/exceptions.x tests/del.x tests/genexpr.x tests/module_name.x tests/import_decl.x tests/expr_forms.x tests/properties.x tests/delegation.x tests/typeclasses.x tests/reactive_app.x tests/extension_newtype.x \
	          tests/random_module.x tests/bytearray.x tests/fixes.x \
	          tests/type_alias_closure.x tests/oop_comp_cell.x tests/reflect_control.x tests/file_metaprogramming.x tests/strings_exceptions.x tests/regex_flags.x \
	          tests/incdec_and_friends.x tests/attributes.x tests/hygienic_macros.x tests/methods_extend.x tests/context_keywords.x tests/expansion_conflicts.x \
	          tests/closure_layer.x tests/syntax_wishes.x tests/pkgmodel/main.x tests/peg_parser.x tests/peg_composable.x tests/quote_codegen.x \
	          tests/dynamic_proxy.x tests/spi_loader.x tests/cordis.x \
	          tests/buildgraph.x tests/sourcemap.x tests/adv_opt.x tests/system_popen.x tests/diagnostics_contract.x tests/generic_annotations.x; do \
		$(BUILD)/xen run --jit-threshold 1 $$t > /tmp/xen_jit_hot.txt 2>&1; \
		$(BUILD)/xen run $$t > /tmp/xen_jit_on.txt 2>&1; \
		$(BUILD)/xen run --no-jit $$t > /tmp/xen_jit_off.txt 2>&1; \
		if diff -q /tmp/xen_jit_hot.txt /tmp/xen_jit_off.txt >/dev/null && \
		   diff -q /tmp/xen_jit_on.txt  /tmp/xen_jit_off.txt >/dev/null; then \
			echo "  [PASS] JIT 一致 $$t"; \
		else \
			echo "  [FAIL] JIT 不一致 $$t"; \
			diff /tmp/xen_jit_hot.txt /tmp/xen_jit_off.txt | head -20; exit 1; \
		fi; \
	done
	@echo "ALL TESTS PASSED"

# 单独运行单元测试
test-unit: $(BUILD)/unit_tests
	@$(BUILD)/unit_tests

# 交叉目标 JIT 一致性测试（需要 qemu-user-static 与对应交叉 g++）
# 用法：make test-cross   验证 arm / arm64 / x86-32 三目标在 JIT 开/关下输出一致。
test-cross:
	@for triple in \
	    "arm arm-linux-gnueabihf qemu-arm-static /usr/arm-linux-gnueabihf" \
	    "arm64 aarch64-linux-gnu qemu-aarch64-static /usr/aarch64-linux-gnu" \
	    "x86-32 i686-linux-gnu qemu-i386-static /usr/i686-linux-gnu"; do \
		set -- $$triple; target=$$1; prefix=$$2; qemu=$$3; sysroot=$$4; \
		command -v $${prefix}-g++ >/dev/null 2>&1 || { echo "  [SKIP] $$target（缺 $${prefix}-g++）"; continue; }; \
		command -v $$qemu >/dev/null 2>&1 || { echo "  [SKIP] $$target（缺 $$qemu）"; continue; }; \
		echo "== 交叉 JIT 一致性 $$target =="; \
		$(MAKE) $$target >/dev/null || exit 1; \
		for t in tests/jit_semantics.x tests/smoke.x tests/stdlib.x; do \
			$$qemu -L $$sysroot build/$$target/xen run --jit-threshold 1 $$t > /tmp/xen_cx_hot.txt 2>&1 || true; \
			$$qemu -L $$sysroot build/$$target/xen run --no-jit $$t > /tmp/xen_cx_off.txt 2>&1 || true; \
			if diff -q /tmp/xen_cx_hot.txt /tmp/xen_cx_off.txt >/dev/null; then \
				echo "  [PASS] $$target JIT 一致 $$t"; \
			else \
				echo "  [FAIL] $$target JIT 不一致 $$t"; \
				diff /tmp/xen_cx_hot.txt /tmp/xen_cx_off.txt | head -20; exit 1; \
			fi; \
		done; \
	done

# 线程安全检测（TSAN）——需重建，结果输出到 stderr
test-san:
	$(MAKE) clean
	$(MAKE) CXXFLAGS="$(CXXFLAGS) -fsanitize=thread -g -O1" LDFLAGS="$(LDFLAGS) -fsanitize=thread"
	@# regression.x 不带 go，过去 TSAN 门禁根本看不到并发问题；
	@# concurrency_api.x / fixes.x 覆盖 goroutine、通道、并发 import。
	@# 门禁必须能「红」：早先这里只 grep 打印、不看退出状态，于是 ASSERT 失败
	@# （用例中途退出、没有 PASSED 标记）与真实的 data race 都只是被打出来，
	@# make 仍然成功——门禁形同虚设。现在缺 PASSED 标记或出现任何 sanitizer
	@# 警告/运行时错误都判失败。
	@fail=0; for t in tests/regression.x tests/concurrency_api.x tests/fixes.x; do \
		echo "  -- TSAN $$t"; \
		out=$$($(BUILD)/xen run $$t 2>&1); \
		echo "$$out" | grep -E "PASSED|WARNING: ThreadSanitizer|SUMMARY|运行时错误" | head -20; \
		if ! echo "$$out" | grep -q "PASSED"; then echo "  [FAIL] $$t: 缺 PASSED 标记"; fail=1; fi; \
		if echo "$$out" | grep -qE "WARNING: ThreadSanitizer|AssertionError|运行时错误"; then fail=1; fi; \
	done; \
	if [ $$fail -ne 0 ]; then echo "== TSAN 门禁失败 =="; exit 1; fi; \
	echo "== TSAN 通过 =="
	@$(MAKE) clean >/dev/null
	@$(MAKE) >/dev/null

# 内存安全检测（ASAN）
test-asan:
	$(MAKE) clean
	$(MAKE) CXXFLAGS="$(CXXFLAGS) -fsanitize=address,undefined -g -O1" LDFLAGS="$(LDFLAGS) -fsanitize=address,undefined"
	@# 门禁只查「内存错误」（use-after-free / 越界 / UB），不含 LeakSanitizer：
	@# 解释器故意不释放在进程退出时残留的全局常量池与编译器作用域，三份
	@# 用例的基线分别是 ~27KB / ~16KB / ~76KB（随用例增长），纳入
	@# 门禁会长期为红反而掩盖真问题。泄漏量单独打印，便于观察异常增长。
	@fail=0; for t in tests/regression.x tests/concurrency_api.x tests/fixes.x tests/dynamic_proxy.x; do \
		echo "  -- ASAN $$t"; \
		out=$$($(BUILD)/xen run $$t 2>&1); \
		echo "$$out" | grep -E "PASSED|ERROR: AddressSanitizer|runtime error|SUMMARY: AddressSanitizer" | head -20; \
		if ! echo "$$out" | grep -q "PASSED"; then echo "  [FAIL] $$t: 缺 PASSED 标记"; fail=1; fi; \
		if echo "$$out" | grep -qE "ERROR: AddressSanitizer|runtime error|AssertionError|运行时错误"; then fail=1; fi; \
	done; \
	if [ $$fail -ne 0 ]; then echo "== ASAN 门禁失败 =="; exit 1; fi; \
	echo "== ASAN 通过 =="
	@$(MAKE) clean >/dev/null
	@$(MAKE) >/dev/null

# ---------- crosstool-NG 工具链 ----------
# 用 crosstool-NG 构建交叉编译工具链（默认输出到 ~/.x-lang/toolchains/<target>）
CROSSTOOL_DIR ?= $(HOME)/.x-lang/crosstool-ng
TOOLCHAIN_DIR ?= $(HOME)/.x-lang/toolchains

crosstool:
	@TARGET=$(TARGET) CROSSTOOL_DIR=$(CROSSTOOL_DIR) TOOLCHAIN_DIR=$(TOOLCHAIN_DIR) \
		sh crosstool/build-toolchain.sh

-include $(DEPS) $(UNIT_DEPS)

.PHONY: all clean test test-unit test-san test-asan crosstool arm arm64 x86-32 arm-bionic arm64-bionic
