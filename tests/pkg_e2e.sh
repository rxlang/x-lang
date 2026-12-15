#!/bin/sh
# pkg_e2e.sh - xen 包机制端到端测试（init / pack / install / import 2 / 缓存 / build）
# 用法: sh tests/pkg_e2e.sh [xen 路径]（默认 build/native/xen）
set -u
XEN="$(cd "$(dirname "$0")/.." && pwd)/${1:-build/native/xen}"
[ -x "$XEN" ] || XEN="$(cd "$(dirname "$0")/.." && pwd)/build/native/xen"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
XH="$WORK/xhome"
export X_HOME="$XH"
fail=0

ok()   { printf '  [PASS] %s\n' "$1"; }
bad()  { printf '  [FAIL] %s\n' "$1"; fail=1; }
check() { if [ "$2" = 0 ]; then ok "$1"; else bad "$1"; fi; }

SRC="$(cd "$(dirname "$0")/.." && pwd)/src"
cd "$WORK"

# ---- 1. xen init --module 生成脚手架 ----
"$XEN" init demo --module >/dev/null 2>&1
rc=$?
[ -f demo/x.mod.json ] && [ -f demo/src/export.x ] && [ -f demo/src/main.x ] && [ -f demo/x.lock.json ]
check "init --module 脚手架" $((rc | $?))

# 写导出面（函数 + boxing + 常量）
cat > demo/src/export.x <<'EOF'
VERSION = "1.0.0"

class Box(Integer):
    pass

def hello(name):
    return "hello " + name
EOF
cat > demo/src/main.x <<'EOF'
from export import hello, VERSION
print(hello("main"))
EOF

# ---- 2. pack build 生成 .xe ----
"$XEN" pack build demo -o demo.xe >/dev/null 2>&1
check "pack build 生成 .xe" $?
[ -s demo.xe ] && head -c 5 demo.xe | grep -q XEPKG
check ".xe 魔数 XEPKG" $?

# ---- 3. install 装入 X_HOME ----
"$XEN" install demo.xe >/dev/null 2>&1
check "install .xe" $?
[ -f "$XH/module/demo/export.e" ] && [ -f "$XH/module/demo/meta.json" ]
check "落盘 export.e + meta.json" $?

# ---- 4. import 2：from m import 精确导入（含 boxing） ----
cat > use.x <<'EOF'
from demo import hello, VERSION, Box
assert hello("x") == "hello x"
assert VERSION == "1.0.0"
b = Box(7)
assert isinstance(b, Box)
print("import2 ok")
EOF
out="$("$XEN" run use.x 2>&1)"; rc=$?
echo "$out" | grep -q "import2 ok"; check "import 2 导出函数/常量/boxing" $((rc | $?))

# ---- 5. 命名冲突报错 ----
cat > dup.x <<'EOF'
hello = 1
from demo import hello
EOF
"$XEN" run dup.x >/dev/null 2>&1
[ $? -ne 0 ] && ok "导入名冲突报错" || bad "导入名冲突报错"

# ---- 6. _x_ 缓存：二次运行命中 ----
rm -rf _x_
"$XEN" run use.x >/dev/null 2>&1
[ -f _x_/use.e ] && ok "首次运行生成 _x_/use.e" || bad "首次运行生成 _x_/use.e"
before=$(stat -c %Y _x_/use.e 2>/dev/null || echo 0)
sleep 1
"$XEN" run use.x >/dev/null 2>&1
after=$(stat -c %Y _x_/use.e 2>/dev/null || echo 0)
[ "$before" = "$after" ] && ok "二次运行命中缓存（未重写）" || bad "二次运行命中缓存（未重写）"

# ---- 7. xen build 项目整包（依赖内嵌，无 X_HOME 可跑） ----
"$XEN" init app >/dev/null 2>&1
cat > app/x.json <<'EOF'
{
  "name": "app", "version": "0.1.0", "entry": "src/main.x",
  "scripts": { "hello": "src/main.x" },
  "dependencies": { "demo": "1.0.0" }
}
EOF
cat > app/src/main.x <<'EOF'
from demo import hello
print(hello("build"))
EOF
( cd app && "$XEN" build . -o appbin >/dev/null 2>&1 )
check "xen build 项目整包" $?
out="$(X_HOME=/nonexistent ./app/appbin 2>&1)"
echo "$out" | grep -q "hello build"; check "无 X_HOME 内嵌依赖可运行" $?

# ---- 8. x.json scripts 派发 ----
out="$( cd app && "$XEN" hello 2>&1 )"
echo "$out" | grep -q "hello build"; check "x.json scripts 派发" $?

# ---- 9. xen cmd register / 派发 / remove ----
cat > mycmd.cpp <<'EOF'
#include "abi.h"
#include <cstdio>
extern "C" int lax_cmd_main(LaxVM*, int, const char**) { printf("cmd ok\n"); return 7; }
extern "C" void lax_extension_register(LaxVM* vm) {
    (void)vm;
    lax_register_command(vm, "mycmd", "e2e", nullptr, nullptr);
}
EOF
g++ -shared -fPIC -O2 -std=c++17 -I"$SRC" -o mycmd.so mycmd.cpp
"$XEN" cmd register mycmd ./mycmd.so >/dev/null 2>&1
check "cmd register" $?
out="$("$XEN" mycmd a b 2>&1)"; rc=$?
echo "$out" | grep -q "cmd ok"
check "xen mycmd 派发（rc=7）" $([ $? -eq 0 ] && [ $rc -eq 7 ]; echo $?)
"$XEN" cmd remove mycmd >/dev/null 2>&1
check "cmd remove" $?

# ---- 10. 原生包：native:true 的 .xe 安装后 import 自动加载 c++/<arch>/*.so ----
# 编译一个把函数注册到模块 nativepkg 的扩展。
NP_ARCH="$("$XEN" version >/dev/null 2>&1; uname -m)"
[ "$NP_ARCH" = "aarch64" ] && NP_ARCH=aarch64
[ "$NP_ARCH" = "armv7l" ] && NP_ARCH=armv7
mkdir -p "np/.c++/$NP_ARCH"
cat > np_ext.cpp <<'EOF'
#include "abi.h"
static LaxValue* answer(LaxVM*, LaxValue**, int, void*) { return lax_value_int(42); }
extern "C" void lax_extension_register(LaxVM* vm) {
    lax_register_function(vm, "nativepkg", "answer", answer, nullptr);
}
EOF
g++ -shared -fPIC -O2 -std=c++17 -I"$SRC" -o "np/.c++/$NP_ARCH/np.so" np_ext.cpp
mkdir -p np/src
printf 'def placeholder():\n    return 0\n' > np/src/main.x
cat > np/x.mod.json <<'EOF'
{"name":"nativepkg","version":"1.0.0","entry":"src/main.x","cxx":["np"],"native":true,"deps":{}}
EOF
"$XEN" pack np -o np.xe >/dev/null 2>&1
check "native 包 pack（无 export.e）" $?
"$XEN" install np.xe >/dev/null 2>&1
check "native 包 install" $?
out="$(printf 'from nativepkg import answer\nprint(answer())\n' > np_test.x; "$XEN" run np_test.x 2>&1)"
echo "$out" | grep -q '^42$'
check "native 包 import 自动加载 .so" $?

# ---- 11. ABI 2：完整类型 + 自动导出（无需手写 LaxValue* 包装）----
mkdir -p abi2x
cat > abi2x/ext.cpp <<'EOF'
#include "abi2.h"
#include <string>
static int add(int a, int b) { return a + b; }
static double half(double x) { return x / 2.0; }
static std::string greet(std::string s) { return "hi " + s; }
static int listsum(LaxValue* lst) {
    int n = lax_list_len(lst), s = 0;
    for (int i = 0; i < n; i++) { LaxValue* e = lax_list_get(lst, i); s += lax_value_as_int(e); lax_value_release(e); }
    return s;
}
static LaxValue* makejson(void) { return lax_value_from_json("{\"a\":1,\"b\":[2,3]}", -1); }
extern "C" void lax_extension_register(LaxVM* vm) {
    XEN_EXPORT_FN("abi2x", add)
    XEN_EXPORT_FN("abi2x", half)
    XEN_EXPORT_FN("abi2x", greet)
    XEN_EXPORT_FN("abi2x", listsum)
    XEN_EXPORT_FN("abi2x", makejson)
}
EOF
cp "$SRC/abi.h" "$SRC/abi2.h" abi2x/
(cd abi2x && g++ -shared -fPIC -O2 -std=c++17 -I. -o ext.so ext.cpp) 2>/dev/null
check "ABI 2 扩展编译（自动生成包装）" $?
out="$(printf 'from abi2x import add,half,greet,listsum,makejson\nassert add(2,3)==5\nassert half(9.0)==4.5\nassert greet("x")=="hi x"\nassert listsum([1,2,3,4])==10\nassert makejson()["b"][1]==3\nprint("ABI2 OK")\n' > abi2t.x; "$XEN" run --ext abi2x/ext.so abi2t.x 2>&1)"
echo "$out" | grep -q "ABI2 OK"
check "ABI 2 类型（int/float/str/list/json）与自动导出" $?

# ---- 12. 纯 C++ 项目：init --cpp → pack → install → import（函数一键导出）----
"$XEN" init cpppkg --cpp >/dev/null 2>&1
check "init --cpp 建纯 C++ 项目" $?
(cd cpppkg && "$XEN" pack build . -o cpppkg.xe >/dev/null 2>&1)
check "纯 C++ 项目 pack（自动扫描导出函数）" $?
(cd cpppkg && "$XEN" install cpppkg.xe --local >/dev/null 2>&1)
check "纯 C++ 项目 install" $?
out="$(printf 'from cpppkg import add,greet\nassert add(5,6)==11\nassert greet("z")=="hello, z"\nprint("CPP OK")\n' > cppt.x; cd cpppkg && "$XEN" run ../cppt.x 2>&1)"
echo "$out" | grep -q "CPP OK"
check "纯 C++ 包 import 自动加载并调用" $?

# ---- 13. 纯 C++ 项目 + 自定义 Makefile（-m）----
"$XEN" init mkpkg --cpp >/dev/null 2>&1
mkdir -p mkpkg/.c++/mkpkg
cat > mkpkg/.c++/mkpkg/Makefile <<'EOF'
$(OUT):
	$(CXX) $(CXXFLAGS) -I$(ABI_DIR) $(SRC) -o $(OUT)
EOF
out="$(cd mkpkg && "$XEN" pack build . -m .c++/mkpkg/Makefile -o mkpkg.xe 2>&1; echo RC=$?)"
echo "$out" | grep -q "RC=0"
check "纯 C++ 项目 -m 自定义 Makefile 编译" $?
(cd mkpkg && "$XEN" install mkpkg.xe --local >/dev/null 2>&1)
out="$(printf 'from mkpkg import add\nassert add(4,4)==8\nprint("MK OK")\n' > mkt.x; cd mkpkg && "$XEN" run ../mkt.x 2>&1)"
echo "$out" | grep -q "MK OK"
check "自定义 Makefile 包 import 调用" $?

if [ "$fail" = 0 ]; then
    echo "PKG E2E ALL PASSED"
else
    echo "PKG E2E FAILED"
fi
exit "$fail"
