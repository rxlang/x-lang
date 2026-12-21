# ffi 轻量动态链接模块测试：运行时 dlopen ABI2 .so 并调用导出函数
# 前置：先编译测试 .so（见 tests/run_ffi.sh）
import ffi

lib = ffi.load("tests/ffi_demo.so")
assert lib.ffi_add(3, 4) == 7
assert lib.ffi_add(-5, 2) == -3
assert lib.ffi_greet("xlang") == "hello xlang"
assert lib.ffi_hypot(3.0, 4.0) == 25.0
# 纯名访问（去掉 module 前缀）
assert lib.ffi_add(10, 20) == 30

# __path__ 是自省信息
assert len(lib.__path__) > 0

# 相对路径（当前目录下）
lib2 = ffi.load("tests/ffi_demo.so")
assert lib2.ffi_add(1, 1) == 2

# loaded() 返回已加载句柄列表
assert len(ffi.loaded()) >= 1

# 错误路径应抛 RuntimeError
got_err = false
try:
    ffi.load("tests/__no_such_ext__.so")
except RuntimeError as e:
    got_err = true
assert got_err

print("ffi module OK")
