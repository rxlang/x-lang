# tests/pkgmodel/main.x - 愿望清单 2.6 + 4.4 包/命名空间模型回归测试
# 相对 import、目录包（__init__.x）、命名空间包、子模块直绑、__all__ 导出控制、
# 循环导入、模块命名空间 dir()/getattr() 枚举。
npass = 0
def ok(cond, msg):
    global npass
    assert cond, msg
    npass = npass + 1

# 同目录模块
import helper
ok(helper.VALUE == 10, "import 同目录模块")
from helper import bump
ok(bump(1) == 2, "from helper import 函数")

# 目录包（__init__.x）与模块命名空间枚举
import pkg
ok(pkg.BASE == 100, "import pkg 执行 __init__.x")
ok("BASE" in dir(pkg), "dir(pkg) 含模块常量")
ok(getattr(pkg, "greet")() == "pkg-greet", "getattr(pkg, 'greet') 可调用")
ok("greet" in dir(pkg), "dir(pkg) 含函数")
from pkg import greet
ok(greet() == "pkg-greet", "from pkg import 函数")

# 点路径导入与别名
import pkg.a as pa
ok(pa.from_a() == 11, "import pkg.a as pa")
ok(pa.b.val() == 5, "包内相对 from . import b 已挂接到 pkg.a 命名空间")

# 相对 import（from . import / import .m）
from . import helper as h2
ok(h2.VALUE == 10, "from . import helper")
import .helper as h3
ok(h3.bump(2) == 3, "import .helper")

# 跨目录相对 import（..helper）
import pkg.rel as pr
ok(pr.relval() == 12, "from ..helper import ...")

# 嵌套包、子模块直绑
import pkg.sub
ok(pkg.sub.SUB == "sub", "import pkg.sub 执行 __init__.x")
ok(pkg.sub.DEEP == 42, "包 __init__ 内 from .deep import 已挂接")
import pkg.sub.deep as pd
ok(pd.deepval() == 47, "包内 from .. import b")
from pkg.sub import deep
ok(deep.DEEP == 42, "from pkg.sub import deep 直绑子模块")

# 命名空间包（目录无 __init__.x）
import ns.n1
ok(ns.n1.N1 == 1, "命名空间包 import ns.n1")
import ns.n2 as n2
ok(n2.N2 == 2, "命名空间包 import ns.n2 as n2")
from ns import n1
ok(n1.N1 == 1, "from ns import n1 直绑子模块")

# __all__ 导出控制
from allmod import *
ok(pub_fn() == "pub", "from allmod import * 按 __all__ 导出函数")
ok(PUBVAR == 7, "from allmod import * 按 __all__ 导出常量")
hidden = False
try:
    hidden_fn()
except NameError:
    hidden = True
ok(hidden, "未在 __all__ 的名字不导入")

# 无 __all__ 时只导入公开名（_ 开头跳过）
from pubmod import *
ok(X == 1 and Y == 2 and fn() == 9, "from pubmod import * 导出公开名")
priv = False
try:
    _Z
except NameError:
    priv = True
ok(priv, "from m import * 跳过 _ 开头私有名")

# 循环导入（占位 + 延迟属性访问）
import cyc_a
import cyc_b
ok(cyc_a.A_DONE, "循环导入双方模块体均执行完")
ok(cyc_b.B_DONE, "循环导入 b 完成")
ok(cyc_b.get_b() == 2, "循环导入后函数可调用")
ok(cyc_a.both(), "循环导入跨模块引用有效")

print("package_model: " + str(npass) + " assertions PASSED")
