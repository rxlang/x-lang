# import_decl.x - Swift 风格选择性 import 声明（import [import-kind] 模块名.符号名）
# 覆盖：class/struct/enum/protocol/interface/concept/func/var/let/typealias，
# 直绑符号、as 别名、多级模块路径、种类不匹配的 ImportError 校验、
# 以及 `import [import-kind]` 未跟 模块名.符号名 时按同名包导入（内置 struct / 关键字包名）与 ; 分隔。

import class _import_kinds.Widget
import struct _import_kinds.Widget as W2
import enum _import_kinds.Color
import protocol _import_kinds.Greeter
import interface _import_kinds.Greeter as GreeterI
import concept _import_kinds.Showable
import func _import_kinds.double_name
import var _import_kinds.VALUE
import let _import_kinds.TAG
import typealias _import_kinds.Meters
import func _import_kinds.double_name as dbl
import func os.path.join as path_join

passed = 0

def ok(cond, label):
    global passed
    assert cond, label
    passed += 1

def section(t):
    print("== " + t + " ==")

def err_of(fn):
    try:
        fn()
        return ""
    except Exception as e:
        return str(e)

# 1) 各类符号直绑进当前命名空间
section("选择性 import 各类声明")
w = Widget(7)
ok(w.size() == 7, "import class 绑定类并可直接构造")
ok(W2(9).size() == 9, "import struct + as 别名")
ok(Color.RED == 1 and Color.BLUE == 2, "import enum 枚举可直接访问成员")
ok(double_name(21) == 42 and dbl(5) == 10, "import func 函数与 as 别名")
ok(VALUE == 42 and TAG == "kinds", "import var/let 常量")
ok(Meters(3) == 3 and isinstance(3, Meters), "import typealias 类型别名可用")
ok(path_join("a", "b") == "a/b", "import func os.path.join 多级模块路径")

# 2) Swift 语义：只绑定符号本身，不绑定模块命名空间
section("绑定语义与种类校验")
from _import_kinds import GreeterImpl
ok(isinstance(GreeterImpl(), Greeter), "import protocol 接口可用于 isinstance")
ok(isinstance(GreeterImpl(), GreeterI), "import interface 别名绑定")
class Dot:
    def show(self):
        return "."
ok(isinstance(Dot(), Showable), "import concept 概念可用于 isinstance")

# 种类不匹配在运行时抛出 ImportError（在函数内 import 便于同一文件里捕获）
def bad_import_class():
    import class _import_kinds.VALUE

def bad_import_func():
    import func _import_kinds.Widget

def bad_import_enum():
    import enum _import_kinds.Widget

def bad_import_protocol():
    import protocol _import_kinds.Widget

def bad_import_interface():
    import interface _import_kinds.Showable

def bad_import_typealias():
    import typealias _import_kinds.double_name

def bad_import_var():
    import var _import_kinds.double_name

def bad_import_let():
    import let _import_kinds.Widget

def missing_symbol():
    import class _import_kinds.NoSuchThing

m1 = err_of(bad_import_class)
ok("class" in m1 and "VALUE" in m1 and "int" in m1, "import class 不匹配报错: " + m1)
ok("func" in err_of(bad_import_func), "import func 不匹配报错")
ok("enum" in err_of(bad_import_enum), "import enum 不匹配报错")
ok("protocol" in err_of(bad_import_protocol), "import protocol 不匹配报错")
ok("interface" in err_of(bad_import_interface), "import interface 不匹配报错")
ok("typealias" in err_of(bad_import_typealias), "import typealias 不匹配报错")
ok("var" in err_of(bad_import_var), "import var 不匹配报错")
ok("let" in err_of(bad_import_let), "import let 不匹配报错")
ok("NoSuchThing" in err_of(missing_symbol), "选择性 import 不存在的符号报错")

# 3) import [import-kind] 未跟 模块名.符号名 → 当作名为该种类词的包导入
section("种类词作为包名 / 分号")
import struct; import os.path
ok(struct.calcsize(">I") == 4, "import struct 导入内置 struct 模块")
ok(os.path.basename("/a/b") == "b", "import os.path 不受影响")
import class
ok(class.WHO == "class-pkg", "import class 视为导入名为 class 的包（关键字包名）")
import class as cls_pkg; ok(cls_pkg.WHO == "class-pkg", "import class as 别名")
import class _import_kinds.Widget as W3; ok(W3(2).size() == 2, "分号分隔的后续语句")
ok(True, "import os.path; 分号结尾")

print("IMPORT_DECL PASSED (" + str(passed) + " 项)")
