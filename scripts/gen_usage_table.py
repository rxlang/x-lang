#!/usr/bin/env python3
# gen_usage_table.py — 生成 src/builtin_usage_table.h（内置函数 / 类型 / 模块符号用法表）
#
# 数据源：
#   · docs/api/BUILTINS.md — 全局内置函数、类型对象、内建异常类（自动解析）
#   · docs/api/TYPES.md    — 内建类型方法（自动解析）
#   · 本文件 MODULE_ROWS / CLASS_ROWS / SUPPLEMENT — 标准库与能力层模块符号（源自 docs/api/STDLIB.md）
# 用法：
#   python3 scripts/gen_usage_table.py            # 生成 src/builtin_usage_table.h
#   python3 scripts/gen_usage_table.py --check    # 先经运行时枚举交叉校验再生成（需已构建 xen）
#
# key 约定：内置函数/类型 = 名字（print / str）；模块符号 = 模块.名（os.getcwd）；
#          类型方法 = 运行时类型名.方法（str.upper / file.read / Graph.topo）。
# 表内既有条目（cli_text.h 的 CLI/语法条目、native_usage_table.h 的原生库条目）自动跳过。
import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DOCS = ROOT / "docs" / "api"
OUT = ROOT / "src" / "builtin_usage_table.h"
ENUM_SCRIPT = ROOT / "scripts" / "enum_module_names.x"


def cesc(s: str) -> str:
    return s.replace("\\", "\\\\").replace('"', '\\"')


def clean_brief(s: str) -> str:
    """brief 可能截自 Markdown 散文：去掉链接、加粗、反引号与句末句号。"""
    s = strip_md(s).replace("`", "")
    s = s.strip().rstrip("。").strip()
    return s


def name_of(sig: str) -> str:
    m = re.match(r"([A-Za-z_][A-Za-z0-9_.]*)", sig)
    return m.group(1) if m else sig.split("(")[0].strip()


def short_sig(sig: str) -> str:
    """去掉 -> 返回类型，保留调用签名。"""
    return re.sub(r"\s*->\s*\S+\s*$", "", sig).strip()


class Row:
    __slots__ = ("key", "usage", "brief", "detail")

    def __init__(self, key, usage, brief, detail=None):
        self.key = key
        self.usage = usage
        self.brief = brief
        self.detail = detail

    def merge(self, usage, brief):
        if usage and usage not in self.usage:
            self.usage = self.usage + " / " + usage
        if brief and brief not in self.brief:
            self.brief = self.brief + "；" + brief


# ---------------------------------------------------------------- BUILTINS.md
def parse_builtins(rows: dict):
    text = (DOCS / "BUILTINS.md").read_text(encoding="utf-8")
    lines = text.split("\n")
    section = ""
    i = 0
    n = len(lines)

    def collect_body(start):
        """取标题后的正文（散文 + 代码块），到下一个 # 标题为止。"""
        body = []
        j = start
        while j < n and not lines[j].startswith("#"):
            body.append(lines[j])
            j += 1
        return "\n".join(body).strip(), j

    while i < n:
        line = lines[i]
        m = re.match(r"^(#{2,3})\s+(.*)$", line)
        if m:
            section = m.group(2)
            # ### `sig` —— 标题即签名（print / input / open）
            hm = re.match(r"^`([^`]+)`", section)
            if hm and "(" in hm.group(1):
                sig = hm.group(1)
                body, i = collect_body(i + 1)
                detail = build_detail(sig, body)
                key = name_of(sig)
                if key in rows:
                    rows[key].merge(sig, "")
                else:
                    rows[key] = Row(key, sig, brief_of_section(section, body), detail)
                continue
            i += 1
            continue
        # 表格：| 表头 | 说明 | / |---|---| / 数据行...
        if re.match(r"^\|[-| ]+\|$", line) and i > 0:
            j = i + 1
            while j < n:
                tm = re.match(r"^\|\s*(.+?)\s*\|\s*(.+?)\s*\|$", lines[j])
                if not tm:
                    break
                handle_builtin_row(rows, section, tm.group(1), tm.group(2))
                j += 1
            i = j
            continue
        i += 1

    # 装箱类型（BUILTINS.md §2 散文提及）
    for name in ("Integer", "Double", "Boolean", "String"):
        rows[name] = Row(name, f"{name}(x)", "装箱类型：创建带 .value 属性的包装实例")


def brief_of_section(section: str, body: str) -> str:
    for ln in body.split("\n"):
        s = ln.strip()
        if s and not s.startswith("```") and not s.startswith("|"):
            return s
    return section


def strip_md(s: str) -> str:
    """去 Markdown 链接与加粗（CLI 纯文本场景）。"""
    s = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", s)
    return s.replace("**", "")


def build_detail(sig: str, body: str) -> str | None:
    """标题条目：用法 + 正文散文 + 代码示例。"""
    prose, examples = [], []
    in_code = False
    buf = []
    for ln in body.split("\n"):
        if ln.startswith("```"):
            if in_code:
                examples.append("\n".join(buf).rstrip())
                buf = []
            in_code = not in_code
            continue
        (buf if in_code else prose).append(ln)
    out = "用法:\n  " + sig
    p = strip_md("\n".join(prose).strip())
    if p:
        out += "\n\n" + p
    if examples:
        indented = []
        for ex in examples:
            indented.append("\n".join("  " + ln if ln.strip() else ln for ln in ex.split("\n")))
        out += "\n\n示例:\n" + "\n\n".join(indented)
    return out


def handle_builtin_row(rows: dict, section: str, cellsig: str, desc: str):
    sigs = re.findall(r"`([^`]+)`", cellsig)
    if not sigs:
        return
    # 异常类表：| `Exception` | —（根） | 或 | `IndexError` | `LookupError` |
    if "异常" in section and all("(" not in s for s in sigs):
        for s in sigs:
            if "根" in desc:
                brief = "内建异常类，根类"
            else:
                parent = re.sub(r"[`（）()]", "", desc).strip()
                brief = "内建异常类，父类 " + parent
            rows[s] = Row(s, s + "(*args)", brief)
        return
    # 普通函数/类型表
    for s in sigs:
        key = name_of(s)
        brief = desc
        if key in rows:
            rows[key].merge(short_sig(s), brief)
        else:
            rows[key] = Row(key, short_sig(s), brief)


# ---------------------------------------------------------------- TYPES.md
# 小节标题里没有类型名的，按标题映射运行时类型名
TYPE_BY_TITLE = {
    "文件对象": "file",
    "正则匹配对象": "match",
    "参数命名空间": "Namespace",
}
# §7 的子小节 → 类型名
SUBSECTION_TYPE = {"任务": "task", "锁": "lock"}


def parse_types(rows: dict):
    text = (DOCS / "TYPES.md").read_text(encoding="utf-8")
    lines = text.split("\n")
    cur_types = []
    i, n = 0, len(lines)
    while i < n:
        line = lines[i]
        m = re.match(r"^##\s+\d+\.\s+(.*)$", line)
        if m:
            title = m.group(1)
            names = re.findall(r"`([A-Za-z_][A-Za-z0-9_]*)`", title)
            if names:
                cur_types = names
            else:
                cur_types = [TYPE_BY_TITLE[title]] if title in TYPE_BY_TITLE else []
            i += 1
            continue
        m = re.match(r"^###\s+(任务|锁)", line)
        if m:
            cur_types = [SUBSECTION_TYPE[m.group(1)]]
            i += 1
            continue
        # 表格状态机（分隔行后连续的数据行）
        if re.match(r"^\|[-| ]+\|$", line) and i > 0:
            hdr = re.match(r"^\|\s*(.+?)\s*\|", lines[i - 1])
            first_cell = hdr.group(1) if hdr else ""
            j = i + 1
            # §8 数值三列表：| 类型 | 方法 | 说明 |
            if first_cell == "类型":
                while j < n:
                    rm = re.match(
                        r"^\|\s*`?([A-Za-z_][A-Za-z0-9_]*)`?\s*\|\s*(.+?)\s*\|\s*(.+?)\s*\|$",
                        lines[j],
                    )
                    if not rm:
                        break
                    ty, sigcell, desc = rm.group(1), rm.group(2), rm.group(3)
                    for s in re.findall(r"`([^`]+)`", sigcell):
                        add_method(rows, ty, s, desc)
                    j += 1
                i = j
                continue
            # 常规两列：| `m()` / `m2()` | 说明 |
            while j < n:
                tm = re.match(r"^\|\s*(.+?)\s*\|\s*(.+?)\s*\|$", lines[j])
                if not tm:
                    break
                c1, c2 = tm.group(1), tm.group(2)
                for s in re.findall(r"`([^`]+)`", c1):
                    if s.startswith("__"):
                        continue
                    for ty in cur_types:
                        add_method(rows, ty, s, c2)
                j += 1
            i = j
            continue
        i += 1


def add_method(rows: dict, ty: str, sig: str, desc: str):
    m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)", sig)
    if not m:
        return
    method = m.group(1)
    key = f"{ty}.{method}"
    if key in rows:
        rows[key].merge(short_sig(sig), desc)
    else:
        rows[key] = Row(key, f"{ty}.{short_sig(sig)}", desc)


# ---------------------------------------------------------------- 模块符号（源自 STDLIB.md，逐条核对）
# (key, usage, brief) —— usage 带模块前缀；仅位置参数可选参数从前往后连续传
MODULE_ROWS = [
    # ---- sys ----
    ("sys.argv", "sys.argv", "程序参数列表，argv[0] 为脚本路径（stdin 脚本为 <stdin>）"),
    ("sys.platform", "sys.platform", "平台字符串（linux / macos / windows / unknown）"),
    ("sys.version", "sys.version", "版本字符串"),
    ("sys.stdin", "sys.stdin", "标准输入的 file 对象（read/readline/readlines/isatty/closed）"),
    ("sys.stdout", "sys.stdout", "标准输出的 file 对象（write/flush/isatty/closed）"),
    ("sys.stderr", "sys.stderr", "标准错误的 file 对象（write/flush/isatty/closed）"),
    ("sys.exit", "sys.exit([code])", "以指定退出码结束进程"),
    # ---- os ----
    ("os.getcwd", "os.getcwd()", "当前工作目录"),
    ("os.chdir", "os.chdir(path)", "切换工作目录"),
    ("os.listdir", "os.listdir([path])", "目录条目名列表"),
    ("os.remove", "os.remove(path)", "删除文件"),
    ("os.unlink", "os.unlink(path)", "删除文件（remove 别名）"),
    ("os.rename", "os.rename(src, dst)", "重命名 / 移动"),
    ("os.mkdir", "os.mkdir(path[, mode])", "创建目录"),
    ("os.makedirs", "os.makedirs(path)", "递归创建目录"),
    ("os.rmdir", "os.rmdir(path)", "删除空目录"),
    ("os.exists", "os.exists(path)", "路径是否存在"),
    ("os.isfile", "os.isfile(path)", "是否为文件"),
    ("os.isdir", "os.isdir(path)", "是否为目录"),
    ("os.getsize", "os.getsize(path)", "文件大小（字节）"),
    ("os.getenv", "os.getenv(key[, default])", "读环境变量，无则返回 default"),
    ("os.putenv", "os.putenv(key, value)", "写环境变量"),
    ("os.getpid", "os.getpid()", "当前进程号"),
    ("os.cpu_count", "os.cpu_count()", "CPU 核数"),
    ("os.urandom", "os.urandom(n)", "n 字节密码学随机数据（bytes）"),
    ("os.popen", "os.popen(cmd[, mode=\"r\"[, data=None]])", "system.popen 的别名：执行 shell 命令"),
    ("os.path_join", "os.path_join(*parts)", "拼接路径段（自动补 /）"),
    ("os.path_basename", "os.path_basename(p)", "取文件名"),
    ("os.path_dirname", "os.path_dirname(p)", "取目录名"),
    ("os.path_splitext", "os.path_splitext(p)", "拆 (stem, ext)，扩展点仅在 basename 内找"),
    ("os.path_normpath", "os.path_normpath(p)", "规范化路径（折叠重复 / 与 . ..）"),
    ("os.path_normalize", "os.path_normalize(p)", "规范化路径（normpath 别名）"),
    ("os.path_abspath", "os.path_abspath(p)", "绝对路径"),
    ("os.path_realpath", "os.path_realpath(p)", "解析符号链接后的绝对路径"),
    ("os.path_relpath", "os.path_relpath(p[, base])", "相对路径"),
    ("os.path_isabs", "os.path_isabs(p)", "是否绝对路径"),
    ("os.walk", "os.walk(top)", "目录树遍历，返回 [(root, dirnames, filenames), ...]"),
    ("os.sep", "os.sep", "路径分隔符常量"),
    ("os.linesep", "os.linesep", "换行符常量"),
    ("os.name", "os.name", "平台名常量"),
    ("os.path", "os.path", "子对象：join/dirname/basename/... 与扁平 path_* 函数等价"),
    # os.path 子对象（import os.path 后用 osp.join(...) 调）
    ("os.path.join", "os.path.join(*parts)", "拼接路径段"),
    ("os.path.dirname", "os.path.dirname(p)", "取目录名"),
    ("os.path.basename", "os.path.basename(p)", "取文件名"),
    ("os.path.exists", "os.path.exists(p)", "路径是否存在"),
    ("os.path.isfile", "os.path.isfile(p)", "是否为文件"),
    ("os.path.isdir", "os.path.isdir(p)", "是否为目录"),
    ("os.path.getsize", "os.path.getsize(p)", "文件大小（字节）"),
    ("os.path.abspath", "os.path.abspath(p)", "绝对路径"),
    ("os.path.realpath", "os.path.realpath(p)", "解析符号链接后的绝对路径"),
    ("os.path.relpath", "os.path.relpath(p[, base])", "相对路径"),
    ("os.path.isabs", "os.path.isabs(p)", "是否绝对路径"),
    ("os.path.splitext", "os.path.splitext(p)", "拆 (stem, ext)"),
    ("os.path.normpath", "os.path.normpath(p)", "规范化路径"),
    ("os.path.normalize", "os.path.normalize(p)", "规范化路径（normpath 别名）"),
    # ---- math ----
    ("math.pi", "math.pi", "圆周率 π"),
    ("math.e", "math.e", "自然常数 e"),
    ("math.tau", "math.tau", "2π"),
    ("math.inf", "math.inf", "正无穷"),
    ("math.nan", "math.nan", "非数"),
    ("math.sin", "math.sin(x)", "正弦"),
    ("math.cos", "math.cos(x)", "余弦"),
    ("math.tan", "math.tan(x)", "正切"),
    ("math.asin", "math.asin(x)", "反正弦"),
    ("math.acos", "math.acos(x)", "反余弦"),
    ("math.atan", "math.atan(x)", "反正切"),
    ("math.atan2", "math.atan2(y, x)", "象限感知反正切"),
    ("math.hypot", "math.hypot(x, y)", "欧氏距离 sqrt(x²+y²)"),
    ("math.degrees", "math.degrees(x)", "弧度转角度"),
    ("math.radians", "math.radians(x)", "角度转弧度"),
    ("math.sinh", "math.sinh(x)", "双曲正弦"),
    ("math.cosh", "math.cosh(x)", "双曲余弦"),
    ("math.tanh", "math.tanh(x)", "双曲正切"),
    ("math.asinh", "math.asinh(x)", "反双曲正弦"),
    ("math.acosh", "math.acosh(x)", "反双曲余弦"),
    ("math.atanh", "math.atanh(x)", "反双曲正切"),
    ("math.sqrt", "math.sqrt(x)", "平方根"),
    ("math.exp", "math.exp(x)", "e^x"),
    ("math.expm1", "math.expm1(x)", "e^x - 1（小 x 精确）"),
    ("math.log", "math.log(x[, base])", "对数（缺省自然对数）"),
    ("math.log1p", "math.log1p(x)", "log(1+x)（小 x 精确）"),
    ("math.log2", "math.log2(x)", "以 2 为底的对数"),
    ("math.log10", "math.log10(x)", "以 10 为底的对数"),
    ("math.pow", "math.pow(x, y)", "幂 x^y"),
    ("math.floor", "math.floor(x)", "向下取整"),
    ("math.ceil", "math.ceil(x)", "向上取整"),
    ("math.trunc", "math.trunc(x)", "向零取整"),
    ("math.fabs", "math.fabs(x)", "浮点绝对值"),
    ("math.fmod", "math.fmod(x, y)", "浮点取余"),
    ("math.copysign", "math.copysign(x, y)", "取 x 的值与 y 的符号"),
    ("math.factorial", "math.factorial(x)", "阶乘"),
    ("math.gcd", "math.gcd(*xs)", "最大公约数"),
    ("math.lcm", "math.lcm(*xs)", "最小公倍数"),
    ("math.prod", "math.prod(iterable)", "连乘"),
    ("math.fsum", "math.fsum(iterable)", "高精度求和"),
    ("math.erf", "math.erf(x)", "误差函数"),
    ("math.erfc", "math.erfc(x)", "互补误差函数"),
    ("math.lgamma", "math.lgamma(x)", "log|Γ(x)|"),
    ("math.tgamma", "math.tgamma(x)", "Γ(x)"),
    ("math.isfinite", "math.isfinite(x)", "是否有限"),
    ("math.isinf", "math.isinf(x)", "是否无穷"),
    ("math.isnan", "math.isnan(x)", "是否非数"),
    ("math.isclose", "math.isclose(x, y[, rel_tol, abs_tol])", "近似相等判断"),
    # ---- json ----
    ("json.dumps", "json.dumps(value[, indent, ensure_ascii])", "序列化为字符串（indent 可 int 或 str）"),
    ("json.loads", "json.loads(text)", "反序列化字符串"),
    ("json.dump", "json.dump(obj, fp[, indent])", "序列化到文件对象（非文件对象则返回字符串）"),
    ("json.load", "json.load(fp)", "从文件对象 / 字符串反序列化"),
    # ---- time ----
    ("time.time", "time.time()", "秒级时间戳（float）"),
    ("time.sleep", "time.sleep(secs)", "睡眠指定秒数"),
    ("time.perf_counter", "time.perf_counter()", "高精度单调时钟"),
    ("time.monotonic", "time.monotonic()", "单调时钟"),
    ("time.ctime", "time.ctime([t])", "时间戳转可读字符串"),
    ("time.strftime", "time.strftime(fmt[, t])", "格式化时间（缺省当前时间）"),
    ("time.localtime", "time.localtime([t])", "本地时间 8 元素列表"),
    ("time.gmtime", "time.gmtime([t])", "UTC 时间 8 元素列表"),
    ("time.process_time", "time.process_time()", "进程 CPU 时间"),
    # ---- random ----
    ("random.random", "random.random()", "[0, 1) 随机浮点"),
    ("random.randint", "random.randint(a, b)", "[a, b] 随机整数"),
    ("random.randrange", "random.randrange(start[, stop[, step]])", "按 range 语义取随机整数"),
    ("random.uniform", "random.uniform(a, b)", "[a, b] 随机浮点"),
    ("random.gauss", "random.gauss(mu, sigma)", "正态分布随机数"),
    ("random.choice", "random.choice(seq)", "随机取一项"),
    ("random.choices", "random.choices(seq, k=n)", "随机取 n 项（可重复）"),
    ("random.sample", "random.sample(seq, k)", "随机取 k 项（不重复）"),
    ("random.shuffle", "random.shuffle(list)", "原地打乱"),
    ("random.seed", "random.seed(n)", "重置全局随机源种子（int/float/bool/str）"),
    ("random.getrandbits", "random.getrandbits(k)", "k 位随机整数（1..64）"),
    ("random.randbytes", "random.randbytes(n)", "n 字节随机数据"),
    ("random.Random", "random.Random(seed=None)", "独立随机源：同种子同序列，实例互不影响"),
    # ---- re ----
    ("re.compile", "re.compile(pattern[, flags])", "编译正则"),
    ("re.match", "re.match(pattern, string[, flags])", "从头匹配"),
    ("re.search", "re.search(pattern, string[, flags])", "搜索首个匹配"),
    ("re.fullmatch", "re.fullmatch(pattern, string[, flags])", "整串匹配"),
    ("re.findall", "re.findall(pattern, string[, flags])", "全部匹配（列表）"),
    ("re.finditer", "re.finditer(pattern, string[, flags])", "全部匹配（迭代器）"),
    ("re.sub", "re.sub(pattern, repl, string)", "替换（repl 可 str 或回调，回调接收 match 返回 str）"),
    ("re.split", "re.split(pattern, string)", "按模式分割"),
    ("re.DOTALL", "re.DOTALL", "标志：. 匹配换行"),
    ("re.IGNORECASE", "re.IGNORECASE", "标志：忽略大小写"),
    ("re.MULTILINE", "re.MULTILINE", "标志：^ / $ 锚定每行"),
    # ---- hashlib / base64 / binascii ----
    ("hashlib.md5", "hashlib.md5(data)", "创建 MD5 哈希对象（update/hexdigest/digest/copy）"),
    ("hashlib.sha1", "hashlib.sha1(data)", "创建 SHA1 哈希对象"),
    ("hashlib.sha256", "hashlib.sha256(data)", "创建 SHA256 哈希对象"),
    ("hashlib.sha512", "hashlib.sha512(data)", "创建 SHA512 哈希对象"),
    ("hashlib.md5_hex", "hashlib.md5_hex(data)", "一次性返回 MD5 十六进制摘要"),
    ("hashlib.sha1_hex", "hashlib.sha1_hex(data)", "一次性返回 SHA1 十六进制摘要"),
    ("hashlib.sha256_hex", "hashlib.sha256_hex(data)", "一次性返回 SHA256 十六进制摘要"),
    ("hashlib.sha512_hex", "hashlib.sha512_hex(data)", "一次性返回 SHA512 十六进制摘要"),
    ("hashlib.algorithms_available", "hashlib.algorithms_available", "可用算法名列表"),
    ("base64.b64encode", "base64.b64encode(data)", "Base64 编码"),
    ("base64.b64decode", "base64.b64decode(data)", "Base64 解码"),
    ("base64.urlsafe_b64encode", "base64.urlsafe_b64encode(data)", "URL 安全 Base64 编码"),
    ("base64.urlsafe_b64decode", "base64.urlsafe_b64decode(data)", "URL 安全 Base64 解码"),
    ("base64.b16encode", "base64.b16encode(data)", "Base16（十六进制）编码"),
    ("base64.b16decode", "base64.b16decode(data)", "Base16（十六进制）解码"),
    ("binascii.hexlify", "binascii.hexlify(data)", "字节转十六进制串"),
    ("binascii.unhexlify", "binascii.unhexlify(data)", "十六进制串转字节"),
    ("binascii.crc32", "binascii.crc32(data)", "CRC32 校验值"),
    # ---- uuid / urllib / struct / csv ----
    ("uuid.uuid4", "uuid.uuid4()", "随机 UUID（版本 4）"),
    ("uuid.uuid1", "uuid.uuid1()", "简化版 UUID（版本 1）"),
    ("uuid.uuid5", "uuid.uuid5(ns, name)", "基于 SHA1 的命名 UUID"),
    ("uuid.NAMESPACE_DNS", "uuid.NAMESPACE_DNS", "DNS 命名空间常量"),
    ("uuid.NAMESPACE_URL", "uuid.NAMESPACE_URL", "URL 命名空间常量"),
    ("urllib.parse", "urllib.parse", "子模块：quote/unquote/urlencode 等"),
    ("urllib.quote", "urllib.quote(s)", "URL 编码（空格 → %20）"),
    ("urllib.quote_plus", "urllib.quote_plus(s)", "URL 编码（空格 → +，表单风格）"),
    ("urllib.unquote", "urllib.unquote(s)", "URL 解码（+ 保持原样）"),
    ("urllib.unquote_plus", "urllib.unquote_plus(s)", "URL 解码（+ 还原为空格）"),
    ("urllib.urlencode", "urllib.urlencode(dict)", "表单编码：k=v&...，空格用 +"),
    ("struct.pack", "struct.pack(fmt, ...)", "按格式串打包为 bytes"),
    ("struct.unpack", "struct.unpack(fmt, buffer)", "按格式串解包为列表"),
    ("struct.calcsize", "struct.calcsize(fmt)", "格式串占用字节数"),
    ("csv.read", "csv.read(text[, delimiter])", "CSV 文本解析为二维列表"),
    ("csv.write", "csv.write(rows)", "二维列表序列化为 CSV 字符串（自动引号转义）"),
    # ---- pathlib / collections ----
    ("pathlib.Path", "pathlib.Path(path)", "路径对象：name/stem/suffix/parent/parts 与 exists/read_text 等方法"),
    ("collections.Counter", "collections.Counter(iterable)", "计数器：get/keys/values/items/most_common/total，下标缺失为 0"),
    ("collections.deque", "collections.deque([iterable][, maxlen])", "双端队列：append/appendleft/pop/popleft/clear/to_list"),
    # ---- itertools / functools / statistics ----
    ("itertools.chain", "itertools.chain(*iters)", "串联多个可迭代对象（返回列表）"),
    ("itertools.repeat", "itertools.repeat(x[, n])", "重复元素（返回列表）"),
    ("itertools.accumulate", "itertools.accumulate(it)", "前缀累积（返回列表）"),
    ("itertools.combinations", "itertools.combinations(it, r)", "组合 C(n, r)（返回列表）"),
    ("itertools.permutations", "itertools.permutations(it[, r])", "排列（返回列表）"),
    ("itertools.product", "itertools.product(*iters)", "笛卡尔积（返回列表）"),
    ("functools.reduce", "functools.reduce(fn, iterable[, initial])", "折叠归约"),
    ("functools.partial", "functools.partial(fn, *args, **kwargs)", "偏函数：预绑部分参数"),
    ("statistics.mean", "statistics.mean(iterable)", "算术平均"),
    ("statistics.fmean", "statistics.fmean(iterable)", "浮点平均"),
    ("statistics.median", "statistics.median(iterable)", "中位数"),
    ("statistics.mode", "statistics.mode(iterable)", "众数"),
    ("statistics.variance", "statistics.variance(iterable)", "样本方差"),
    ("statistics.pvariance", "statistics.pvariance(iterable)", "总体方差"),
    ("statistics.stdev", "statistics.stdev(iterable)", "样本标准差"),
    ("statistics.pstdev", "statistics.pstdev(iterable)", "总体标准差"),
    ("statistics.min", "statistics.min(iterable)", "最小值"),
    ("statistics.max", "statistics.max(iterable)", "最大值"),
    # ---- heapq / bisect / string / textwrap ----
    ("heapq.heapify", "heapq.heapify(list)", "原地堆化"),
    ("heapq.heappush", "heapq.heappush(heap, item)", "入堆"),
    ("heapq.heappop", "heapq.heappop(heap)", "出堆（最小项）"),
    ("heapq.nlargest", "heapq.nlargest(n, it)", "n 个最大项"),
    ("heapq.nsmallest", "heapq.nsmallest(n, it)", "n 个最小项"),
    ("bisect.bisect_left", "bisect.bisect_left(a, x)", "二分插入点（左侧）"),
    ("bisect.bisect_right", "bisect.bisect_right(a, x)", "二分插入点（右侧）"),
    ("bisect.insort_left", "bisect.insort_left(a, x)", "二分插入（左侧）"),
    ("bisect.insort_right", "bisect.insort_right(a, x)", "二分插入（右侧）"),
    ("string.ascii_lowercase", "string.ascii_lowercase", "小写字母表常量"),
    ("string.ascii_uppercase", "string.ascii_uppercase", "大写字母表常量"),
    ("string.ascii_letters", "string.ascii_letters", "全部字母常量"),
    ("string.digits", "string.digits", "数字字符常量"),
    ("string.hexdigits", "string.hexdigits", "十六进制字符常量"),
    ("string.octdigits", "string.octdigits", "八进制字符常量"),
    ("string.punctuation", "string.punctuation", "标点符号常量"),
    ("string.whitespace", "string.whitespace", "空白字符常量"),
    ("string.capwords", "string.capwords(s)", "各单词首字母大写"),
    ("textwrap.wrap", "textwrap.wrap(text, width)", "按宽度折行为行列表"),
    ("textwrap.fill", "textwrap.fill(text, width)", "按宽度折行为整段文本"),
    ("textwrap.dedent", "textwrap.dedent(text)", "去掉公共前导缩进"),
    ("textwrap.indent", "textwrap.indent(text, prefix)", "为各行加前缀"),
    # ---- datetime / shutil ----
    ("datetime.date", "datetime.date(y, m, d)", "日期对象：year/month/day、strftime、isoformat"),
    ("datetime.datetime", "datetime.datetime(y, m, d[, h, min, s])", "日期时间对象：含 hour/minute/second"),
    ("datetime.today", "datetime.today()", "今天（date）"),
    ("datetime.now", "datetime.now()", "当前时刻（datetime）"),
    ("datetime.timedelta", "datetime.timedelta(days, seconds)", "时间差：days/seconds/total_seconds()"),
    ("shutil.copyfile", "shutil.copyfile(src, dst)", "复制文件内容"),
    ("shutil.copy", "shutil.copy(src, dst)", "复制文件 / 递归目录"),
    ("shutil.move", "shutil.move(src, dst)", "移动 / 重命名"),
    ("shutil.rmtree", "shutil.rmtree(path)", "递归删除目录树"),
    ("shutil.disk_usage", "shutil.disk_usage(path)", "磁盘用量 [total, free, available]"),
    # ---- sql ----
    ("sql.open", "sql.open(path)", "打开 SQLite 连接（:memory: 内存库）"),
    # ---- registry ----
    ("registry.open", "registry.open(scope)", "打开注册表（\"global\" / \"project\" / 临时 uid）"),
    ("registry.create_temp", "registry.create_temp()", "创建临时注册表 uid（x-uid:<32hex>）"),
    # ---- argparse / cmd / sys 邻接 ----
    ("argparse.ArgumentParser", "argparse.ArgumentParser([prog], prog=..., description=...)", "创建参数解析器"),
    # ---- ffi ----
    ("ffi.load", "ffi.load(path)", "dlopen 加载 ABI2 扩展 .so"),
    ("ffi.loaded", "ffi.loaded()", "已加载扩展列表"),
    # ---- tokenize ----
    ("tokenize.tokenize", "tokenize.tokenize(src)", "词法切分，返回 Token 列表（type/text/line/col）"),
    # ---- system（os.system 的富条目已在 cli_text.h，此处仅补 system.system 的调用方视角）----
    # ---- cmd ----
    ("cmd.list", "cmd.list()", "全部已注册指令 [{name, help, kind, path}, ...]"),
    ("cmd.info", "cmd.info(name)", "单条指令字典（不存在返回 None）"),
    ("cmd.exists", "cmd.exists(name)", "指令是否已注册"),
    ("cmd.remove", "cmd.remove(name)", "移除一条指令（so 型顺带删 .so）"),
    ("cmd.registry_path", "cmd.registry_path()", "指令注册表文件路径（$X_HOME/cmds.json）"),
    # ---- ast ----
    ("ast.parse", "ast.parse(src[, filename][, grammar])", "解析源码为 AST 根节点（grammar 可插拔）"),
    ("ast.register_grammar", "ast.register_grammar(name, fn)", "注册自定义语法（默认已有 \"x\"）"),
    ("ast.grammars", "ast.grammars()", "已注册语法名列表"),
    ("ast.line_col", "ast.line_col(src[, offset])", "码点偏移 → {line, col, offset}（行列 1-based）"),
    ("ast.diagnostic", "ast.diagnostic(src, offset, expected[, filename][, span])", "生成与 peg.parse 同格式诊断串"),
    ("ast.fail", "ast.fail(src, offset, expected[, filename][, span])", "以诊断抛出（自定义 grammar 的统一拒载出口）"),
    ("ast.dump", "ast.dump(node)", "节点树的 JSON 字符串"),
    ("ast.walk", "ast.walk(node)", "深度优先收集全部后代节点"),
    ("ast.literal_eval", "ast.literal_eval(src)", "解析并求值纯字面量表达式"),
    ("ast.NodeVisitor", "ast.NodeVisitor", "访问者基类：visit 分派 visit_<类型名>"),
    ("ast.AST", "ast.AST", "AST 节点基类标记"),
    ("ast.nodes", "ast.nodes", "全部内置节点类型名列表"),
    # ---- sourcemap（模块级函数；Builder/SourceMap 方法见 CLASS_ROWS）----
    ("sourcemap.decode_mappings", "sourcemap.decode_mappings(mappings, sources=[], names=[])", "解 VLQ 映射串为 1-based 段列表（无名字段 name 为 None）"),
    ("sourcemap.vlq_encode", "sourcemap.vlq_encode(n)", "单值 VLQ 编码"),
    ("sourcemap.vlq_decode", "sourcemap.vlq_decode(s)", "VLQ 解码"),
    ("sourcemap.position", "sourcemap.position(node)", "读节点位置：line/col/end_*/source/start/end/byte_*/kind"),
    ("sourcemap.SourceMap", "sourcemap.SourceMap(file=None, source=None, source_root=\"\")", "Source Map v3 生成器（行列 1-based）；Builder 为别名"),
    ("sourcemap.Builder", "sourcemap.Builder(...)", "SourceMap 的同义构造器"),
    # ---- buildgraph / incremental ----
    ("buildgraph.Graph", "buildgraph.Graph(name=\"graph\")", "增量构建 DAG：add/topo/fingerprint/plan/build"),
    ("buildgraph.Ledger", "buildgraph.Ledger(path=\".xen-build.json\")", "构建账本：load/save/get/entries/remove/clear"),
    ("buildgraph.DEFAULT_LEDGER", "buildgraph.DEFAULT_LEDGER", "默认账本路径常量"),
    ("buildgraph.build", "buildgraph.build(...)", "走一遍 Graph.build（便捷入口）"),
    ("buildgraph.plan", "buildgraph.plan(...)", "走一遍 Graph.plan（便捷入口）"),
    ("buildgraph.clean", "buildgraph.clean(...)", "清空产物与账本（Graph.clean 便捷入口）"),
    ("buildgraph.build_id", "buildgraph.build_id()", "当前 xen 可执行文件指纹（编译器变化整图失效）"),
    ("buildgraph.xcache_build_id", "buildgraph.xcache_build_id()", "跨缓存 build_id"),
    ("buildgraph.file_stat", "buildgraph.file_stat(path)", "文件 (mtime, size)"),
    ("buildgraph.file_fingerprint", "buildgraph.file_fingerprint(path)", "文件指纹"),
    ("buildgraph.fingerprints", "buildgraph.fingerprints(paths)", "批量文件指纹"),
    ("buildgraph.hash_file", "buildgraph.hash_file(path)", "文件内容 sha256"),
    ("buildgraph.prune", "buildgraph.prune(ledger=...)", "回收已删除节点的旧产物"),
    # incremental 是 buildgraph 的别名模块（同实现、不同模块名）
    ("incremental.Graph", "incremental.Graph(name=\"graph\")", "同 buildgraph.Graph（别名模块）"),
    ("incremental.Ledger", "incremental.Ledger(path=\".xen-build.json\")", "同 buildgraph.Ledger（别名模块）"),
    ("incremental.DEFAULT_LEDGER", "incremental.DEFAULT_LEDGER", "同 buildgraph.DEFAULT_LEDGER"),
    ("incremental.build", "incremental.build(...)", "同 buildgraph.build（别名模块）"),
    ("incremental.plan", "incremental.plan(...)", "同 buildgraph.plan（别名模块）"),
    ("incremental.clean", "incremental.clean(...)", "同 buildgraph.clean（别名模块）"),
    ("incremental.build_id", "incremental.build_id()", "同 buildgraph.build_id（别名模块）"),
    ("incremental.xcache_build_id", "incremental.xcache_build_id()", "同 buildgraph.xcache_build_id（别名模块）"),
    ("incremental.file_stat", "incremental.file_stat(path)", "同 buildgraph.file_stat（别名模块）"),
    ("incremental.file_fingerprint", "incremental.file_fingerprint(path)", "同 buildgraph.file_fingerprint（别名模块）"),
    ("incremental.fingerprints", "incremental.fingerprints(paths)", "同 buildgraph.fingerprints（别名模块）"),
    ("incremental.hash_file", "incremental.hash_file(path)", "同 buildgraph.hash_file（别名模块）"),
    ("incremental.prune", "incremental.prune(ledger=...)", "同 buildgraph.prune（别名模块）"),
    # ---- peg ----
    ("peg.literal", "peg.literal(s)", "字面量匹配（lit 为别名）"),
    ("peg.lit", "peg.lit(s)", "字面量匹配（literal 别名）"),
    ("peg.token", "peg.token(s)", "关键字 token（带词边界，if 不匹配 iffy）"),
    ("peg.regex", "peg.regex(pat)", "正则连续匹配（不落在 UTF-8 多字节中间）"),
    ("peg.any", "peg.any()", "匹配任意一个码点"),
    ("peg.eof", "peg.eof()", "匹配文件尾"),
    ("peg.empty", "peg.empty()", "空匹配"),
    ("peg.const", "peg.const(v)", "匹配空并产出常量 v"),
    ("peg.seq", "peg.seq(*rules)", "顺序组合"),
    ("peg.choice", "peg.choice(*rules)", "有序选择（带回溯）"),
    ("peg.many", "peg.many(rule, min=0)", "重复匹配"),
    ("peg.many1", "peg.many1(rule)", "至少一次重复"),
    ("peg.optional", "peg.optional(rule)", "可选（opt 为别名）"),
    ("peg.opt", "peg.opt(rule)", "可选（optional 别名）"),
    ("peg.not_", "peg.not_(rule)", "负前瞻（不消费输入）"),
    ("peg.and_", "peg.and_(rule)", "正前瞻（不消费输入）"),
    ("peg.ref", "peg.ref(fn)", "递归引用（fn 延迟返回规则）"),
    ("peg.lazy", "peg.lazy(fn)", "惰性规则（ref 别名）"),
    ("peg.map", "peg.map(rule, fn)", "语义动作：命中后过 fn 变换"),
    ("peg.capture", "peg.capture(name, rule)", "命名捕获"),
    ("peg.node", "peg.node(type, {field: rule}, **captures)", "构造 GenericNode（记录起止位置）"),
    ("peg.parse", "peg.parse(rule, text, filename=\"<string>\")", "执行解析，失败抛 SyntaxError（带 file:line:col 与期望集）"),
    ("peg.parse_report", "peg.parse_report(rule, text, filename=\"<string>\")", "不抛异常：返回 {ok, value, errors}"),
    ("peg.cut", "peg.cut(rule)", "提交位：失败后 choice 不再试后续分支（commit 别名）"),
    ("peg.commit", "peg.commit(rule)", "提交位（cut 别名）"),
    ("peg.label", "peg.label(name, rule)", "给期望命名（参数可换序）"),
    ("peg.recover", "peg.recover(rule, sync=None)", "失败后跳同步点恢复，产出 Error 节点"),
    ("peg.grammar", "peg.grammar(name, rules, start=None)", "构造语法对象（rules 为 {名: 规则} 字典）"),
    ("peg.Grammar", "peg.Grammar", "语法对象：parse/rule/names/name/entry"),
    ("peg.compose", "peg.compose(*grammars)", "合并多条语法（后者覆盖同名规则）"),
    ("peg.extend", "peg.extend(base, overlay...)", "继承语法并覆盖规则"),
    ("peg.override", "peg.override(grammar, name, rule)", "返回覆盖单条规则的新语法"),
    ("peg.scoped", "peg.scoped(grammar, prefix, subGrammar)", "按域挂子语法（规则命名为 prefix.规则名）"),
    ("peg.rule", "peg.rule(name)", "命名规则引用（named 别名）"),
    ("peg.named", "peg.named(name)", "命名规则引用（rule 别名）"),
    ("peg.scope", "peg.scope(rule, name=\"\")", "压入作用域帧"),
    ("peg.declare", "peg.declare(nameRule)", "登记符号并生成 symbol id"),
    ("peg.resolve", "peg.resolve(nameRule, required=False)", "沿作用域链查找符号"),
    ("peg.symbol", "peg.symbol(name, id=-1)", "固定符号（不查找作用域）"),
    ("peg.Symbol", "peg.Symbol", "符号实例：id/name/scope/resolved/refs 等"),
    ("peg.indent", "peg.indent(rule=None, tab=8)", "要求缩进严格加深，压栈后匹配 rule"),
    ("peg.dedent", "peg.dedent(rule=None, tab=8)", "要求缩进回退并弹栈后匹配 rule"),
    ("peg.line", "peg.line(rule=None)", "匹配直到行尾（可包裹子规则）"),
    ("peg.state", "peg.state(rule, text, filename=\"<string>\")", "增量解析快照（packrat + 左递归；update 局部重解析）"),
    ("peg.State", "peg.State", "增量快照：ok/value/errors/reused/update()"),
    ("peg.Rule", "peg.Rule", "规则对象（可组合、可 parse）"),
    # ---- quote ----
    ("quote.fragment", "quote.fragment(text, lang=\"js\")", "构造代码片段 Fragment"),
    ("quote.Fragment", "quote.Fragment", "一等代码片段值：text/lang/render/rewrite/lines"),
    ("quote.template", "quote.template(tpl, values, lang=\"js\", rename=None, scope=None, **vars)", "模板生成：@{name[:filter]} 占位（:lit/:raw/:ident/:json）"),
    ("quote.Scope", "quote.Scope", "作用域重命名：fresh/bind/rename/rewrite"),
    ("quote.gensym", "quote.gensym(prefix=\"tmp\")", "生成唯一名"),
    ("quote.rewrite", "quote.rewrite(code, mapping, lang=\"js\")", "仅重写标识符（跳过字符串/注释/模板字面）"),
    ("quote.prefix_idents", "quote.prefix_idents(code, prefix, skip=None, lang=\"js\")", "标识符加前缀（跳过关键字与指定名）"),
    ("quote.join", "quote.join(list, sep=\"\\n\", lang=...)", "片段列表拼接"),
    ("quote.concat", "quote.concat(*parts)", "片段拼接"),
    ("quote.unquote", "quote.unquote(frag)", "片段取文本"),
    ("quote.text", "quote.text(v)", "取任意值的文本形态"),
    ("quote.escape", "quote.escape(value, lang=\"js\")", "按语言字面量转义"),
    # ---- cordis / util / proxy ----
    ("cordis.Context", "cordis.Context()", "插件上下文：服务注册表 / 事件 / effect / plugin / inject"),
    ("util.ServiceLoader", "util.ServiceLoader(service_type)", "SPI 加载器：load/register/providers/first/get"),
    ("util.load_services", "util.load_services(service_type, modules)", "一步创建加载器并扫描模块"),
    ("proxy.create", "proxy.create(target, handler, interfaces=None)", "动态代理：实例 → 子类代理；类/None + interfaces → JDK 风格代理"),
    ("proxy.subclass", "proxy.subclass(instance, handler)", "子类代理（复制字段、重写方法）"),
    ("proxy.dynamic", "proxy.dynamic(interfaces, handler)", "动态代理（按接口/concept 方法集生成类）"),
    ("proxy.aop", "proxy.aop(instance, *advices)", "环绕通知链：advice(method, args, proceed)"),
    # ---- app（语言内核模块；富条目 app 已在 cli_text.h，此处补单符号查询）----
    ("app.ref", "app.ref(v)", "响应式引用：读 r.value 追踪、写触发订阅（类名 VueRef）"),
    ("app.reactive", "app.reactive(dict)", "响应式代理：键级追踪/触发（类名 VueReactive）"),
    ("app.computed", "app.computed(fn)", "惰性计算属性：脏检查 + 级联触发（类名 VueComputed）"),
    ("app.watch", "app.watch(src, cb)", "订阅 ref/computed 变化，cb(nv, ov)，返回 stop()"),
    ("app.watch_effect", "app.watch_effect(fn)", "立即执行并订阅依赖，返回 stop()（watchEffect 别名）"),
    ("app.watchEffect", "app.watchEffect(fn)", "watch_effect 的 camelCase 别名"),
    ("app.define_model", "app.define_model(init)", "组件双向绑定模型（defineModel 别名）"),
    ("app.defineModel", "app.defineModel(init)", "define_model 的 camelCase 别名"),
    ("app.create_app", "app.create_app(component)", "创建组件应用（createApp 别名），component 含 setup/template"),
    ("app.createApp", "app.createApp(component)", "create_app 的 camelCase 别名"),
    ("app.h", "app.h(tag, props=None, children=None)", "渲染函数 → VNode"),
    ("app.is_ref", "app.is_ref(v)", "判断 ref/computed 类响应值"),
    ("app.next_tick", "app.next_tick()", "占位（当前实现为同步刷新）"),
    ("app.VNode", "app.VNode", "虚拟节点：html() 方法、fire() 派发事件"),
    ("app.App", "app.App", "应用对象：mount(\"#\") 渲染挂载、.html 属性"),
    ("app.Ref", "app.Ref", "响应式引用类（__name__ 为 VueRef；import class app.Ref 引用）"),
    ("app.Computed", "app.Computed", "计算属性类（__name__ 为 VueComputed）"),
    ("app.Reactive", "app.Reactive", "响应式代理类（__name__ 为 VueReactive）"),
]

# ---- 类方法 / 实例成员（键 = 运行时类型名.成员，与 type(x) 显示一致）----
CLASS_ROWS = [
    # hashlib 哈希对象（md5/sha1/sha256/sha512 返回值，类型名即算法名）
    ("hash.update", "hash.update(data)", "追加数据（哈希对象方法，md5/sha1/sha256/sha512 返回值）"),
    ("hash.hexdigest", "hash.hexdigest()", "十六进制摘要（小写）"),
    ("hash.digest", "hash.digest()", "二进制字节摘要"),
    ("hash.copy", "hash.copy()", "复制当前哈希状态"),
    # sql
    ("Connection.exec", "Connection.exec(sql)", "执行 DDL/DML"),
    ("Connection.query", "Connection.query(sql)", "查询，返回字典列表"),
    ("Connection.prepare", "Connection.prepare(sql)", "预编译语句 → Statement"),
    ("Connection.close", "Connection.close()", "关闭连接"),
    ("Statement.bind", "Statement.bind(i, v)", "绑定第 i 个参数（0 基）"),
    ("Statement.step", "Statement.step()", "推进到下一行（有行 True / 结束 False）"),
    ("Statement.column", "Statement.column(i)", "按下标取列值"),
    ("Statement.row", "Statement.row()", "整行 {列名: 值}"),
    ("Statement.close", "Statement.close()", "释放语句"),
    # registry 句柄
    ("Registry.set", "Registry.set(subkey, name, value)", "写值（注册表句柄方法）"),
    ("Registry.get", "Registry.get(subkey, name)", "读值"),
    ("Registry.keys", "Registry.keys(subkey)", "该键下的值名列表"),
    ("Registry.subkeys", "Registry.subkeys(key)", "子键名列表"),
    ("Registry.delete", "Registry.delete(subkey, name)", "删值（返回是否删除）"),
    ("Registry.remove", "Registry.remove(subkey)", "删整个键（含子键）"),
    ("Registry.close", "Registry.close()", "关闭连接"),
    # pathlib.Path
    ("Path.exists", "Path.exists()", "路径是否存在"),
    ("Path.is_file", "Path.is_file()", "是否为文件"),
    ("Path.is_dir", "Path.is_dir()", "是否为目录"),
    ("Path.joinpath", "Path.joinpath(p)", "拼接子路径"),
    ("Path.read_text", "Path.read_text()", "读文本内容"),
    ("Path.write_text", "Path.write_text(s)", "写文本内容"),
    ("Path.mkdir", "Path.mkdir([parents])", "创建目录（可递归）"),
    ("Path.unlink", "Path.unlink()", "删除文件"),
    ("Path.name", "Path.name", "文件名属性"),
    ("Path.stem", "Path.stem", "去扩展名的文件名属性"),
    ("Path.suffix", "Path.suffix", "扩展名属性"),
    ("Path.parent", "Path.parent", "父目录属性"),
    ("Path.parts", "Path.parts", "路径各段属性"),
    # collections.Counter / deque
    ("Counter.get", "Counter.get(k[, default])", "取计数（缺失返回 default）"),
    ("Counter.keys", "Counter.keys()", "键视图"),
    ("Counter.values", "Counter.values()", "值视图"),
    ("Counter.items", "Counter.items()", "键值对视图"),
    ("Counter.most_common", "Counter.most_common([n])", "按频次降序取前 n 项"),
    ("Counter.total", "Counter.total()", "计数总和"),
    ("deque.append", "deque.append(x)", "右端追加"),
    ("deque.appendleft", "deque.appendleft(x)", "左端追加"),
    ("deque.pop", "deque.pop()", "右端弹出"),
    ("deque.popleft", "deque.popleft()", "左端弹出"),
    ("deque.clear", "deque.clear()", "清空"),
    ("deque.to_list", "deque.to_list()", "转为列表"),
    # random.Random
    ("Random.random", "Random.random()", "[0, 1) 随机浮点（实例方法，独立状态）"),
    ("Random.randint", "Random.randint(a, b)", "[a, b] 随机整数"),
    ("Random.randrange", "Random.randrange(start[, stop[, step]])", "按 range 语义取随机整数"),
    ("Random.uniform", "Random.uniform(a, b)", "[a, b] 随机浮点"),
    ("Random.gauss", "Random.gauss(mu, sigma)", "正态分布随机数"),
    ("Random.choice", "Random.choice(seq)", "随机取一项"),
    ("Random.choices", "Random.choices(seq, k=n)", "随机取 n 项（可重复）"),
    ("Random.sample", "Random.sample(seq, k)", "随机取 k 项（不重复）"),
    ("Random.shuffle", "Random.shuffle(list)", "原地打乱"),
    ("Random.seed", "Random.seed(n)", "重置实例种子（同种子必得同序列）"),
    ("Random.getrandbits", "Random.getrandbits(k)", "k 位随机整数"),
    ("Random.randbytes", "Random.randbytes(n)", "n 字节随机数据"),
    # argparse.Namespace
    ("Namespace.get", "Namespace.get(key[, default])", "读选项"),
    ("Namespace.set", "Namespace.set(key, value)", "写选项"),
    ("Namespace.keys", "Namespace.keys()", "选项名列表"),
    # argparse.ArgumentParser（parser.* 写法等价）
    ("ArgumentParser.add_argument", "ArgumentParser.add_argument(flag_or_name, ...)", "声明参数（支持 --name / -n --name / 位置参数；help/type/default/action/required/choices/dest）"),
    ("ArgumentParser.parse_args", "ArgumentParser.parse_args([argv_list])", "解析参数，返回参数命名空间（缺省取 sys.argv[1:]）"),
    # datetime 对象
    ("date.year", "date.year", "年属性"),
    ("date.month", "date.month", "月属性"),
    ("date.day", "date.day", "日属性"),
    ("date.strftime", "date.strftime(fmt)", "按格式串输出"),
    ("date.isoformat", "date.isoformat()", "ISO 8601 字符串"),
    ("date.timestamp", "date.timestamp()", "时间戳"),
    ("datetime.year", "datetime.year", "年属性"),
    ("datetime.month", "datetime.month", "月属性"),
    ("datetime.day", "datetime.day", "日属性"),
    ("datetime.hour", "datetime.hour", "时属性"),
    ("datetime.minute", "datetime.minute", "分属性"),
    ("datetime.second", "datetime.second", "秒属性"),
    ("datetime.strftime", "datetime.strftime(fmt)", "按格式串输出"),
    ("datetime.isoformat", "datetime.isoformat()", "ISO 8601 字符串"),
    ("datetime.timestamp", "datetime.timestamp()", "时间戳"),
    ("timedelta.days", "timedelta.days", "整天数属性"),
    ("timedelta.seconds", "timedelta.seconds", "秒部分属性"),
    ("timedelta.total_seconds", "timedelta.total_seconds()", "总秒数"),
    # sourcemap.SourceMap / Builder
    ("SourceMap.add_mapping", "SourceMap.add_mapping(gen_line, gen_col, src_line, src_col, source, name=\"\")", "记录一条映射（行列 1-based；add_mapping0 为 0-based）"),
    ("SourceMap.add_node", "SourceMap.add_node(gen_line, gen_col, node, source=None, name=None)", "消费 AST/GenericNode/位置字典打映射（map_node 别名）"),
    ("SourceMap.emit", "SourceMap.emit(text)", "累积生成代码并自动跟踪行列"),
    ("SourceMap.emit_node", "SourceMap.emit_node(text, node, ...)", "发射代码并在当前位置打映射"),
    ("SourceMap.emit_line", "SourceMap.emit_line(text=\"\", node=None, ...)", "发射一行并在行首打映射"),
    ("SourceMap.mark", "SourceMap.mark(node, ...)", "在当前位置打映射"),
    ("SourceMap.code", "SourceMap.code()", "当前生成代码"),
    ("SourceMap.line", "SourceMap.line()", "当前生成行列（1-based）"),
    ("SourceMap.col", "SourceMap.col()", "当前生成列（1-based）"),
    ("SourceMap.last_line", "SourceMap.last_line()", "最近一次发射前的行"),
    ("SourceMap.last_col", "SourceMap.last_col()", "最近一次发射前的列"),
    ("SourceMap.set_source_content", "SourceMap.set_source_content(source, content)", "填写 sourcesContent"),
    ("SourceMap.set_file", "SourceMap.set_file(file)", "设置输出文件名"),
    ("SourceMap.set_source_root", "SourceMap.set_source_root(root)", "设置 sourceRoot"),
    ("SourceMap.sources", "SourceMap.sources()", "有序 sources 表"),
    ("SourceMap.names", "SourceMap.names()", "有序 names 表"),
    ("SourceMap.mappings", "SourceMap.mappings()", "VLQ 映射串"),
    ("SourceMap.encode", "SourceMap.encode()", "编码映射"),
    ("SourceMap.to_dict", "SourceMap.to_dict()", "标准 v3 字典"),
    ("SourceMap.to_json", "SourceMap.to_json(indent=0)", "v3 JSON 字符串"),
    ("SourceMap.save", "SourceMap.save(path, indent=2)", "写 .map 文件"),
    # buildgraph.Graph / Ledger
    ("Graph.add", "Graph.add(id, inputs=[], outputs=[], deps=[], stamp=\"\", meta=None, action=None)", "添加构建节点（node() 同义）"),
    ("Graph.topo", "Graph.topo(targets=None)", "拓扑排序（环路抛 ValueError 并给环路径）"),
    ("Graph.fingerprint", "Graph.fingerprint(id)", "节点指纹（sha256）"),
    ("Graph.plan", "Graph.plan(ledger=..., force=False, targets=None)", "生成构建计划：dirty/clean/order/reasons"),
    ("Graph.build", "Graph.build(executor, ledger=..., force=False, targets=None, verify=True)", "按拓扑只执行脏节点"),
    ("Graph.prune", "Graph.prune(ledger=...)", "回收已删除节点的旧产物"),
    ("Graph.clean", "Graph.clean(ledger=...)", "清空全部产物与账本条目"),
    ("Graph.get", "Graph.get(id)", "取节点"),
    ("Graph.has", "Graph.has(id)", "节点是否存在"),
    ("Graph.remove", "Graph.remove(id)", "删除节点"),
    ("Graph.ids", "Graph.ids()", "全部节点 id"),
    ("Graph.nodes", "Graph.nodes()", "全部节点"),
    ("Graph.edges", "Graph.edges()", "边列表"),
    ("Graph.dependencies", "Graph.dependencies(id)", "依赖列表"),
    ("Graph.dependents", "Graph.dependents(id)", "反向依赖列表"),
    ("Ledger.load", "Ledger.load()", "加载账本"),
    ("Ledger.save", "Ledger.save()", "保存账本"),
    ("Ledger.get", "Ledger.get(id)", "取条目"),
    ("Ledger.entries", "Ledger.entries()", "全部条目"),
    ("Ledger.remove", "Ledger.remove(id)", "删条目"),
    ("Ledger.clear", "Ledger.clear()", "清空"),
    ("Ledger.build_id", "Ledger.build_id()", "账本记录的 build_id"),
    # peg.Grammar / State / Symbol
    ("Grammar.parse", "Grammar.parse(text, filename=...)", "按语法解析文本"),
    ("Grammar.rule", "Grammar.rule(name)", "取命名规则（可再组合、可 parse）"),
    ("Grammar.names", "Grammar.names()", "规则名列表"),
    ("Grammar.name", "Grammar.name", "语法名属性"),
    ("Grammar.entry", "Grammar.entry", "入口规则属性"),
    ("State.update", "State.update(newText, filename=None)", "基于旧快照增量重解析"),
    ("State.ok", "State.ok", "是否解析成功"),
    ("State.value", "State.value", "解析结果（node 同义）"),
    ("State.errors", "State.errors", "诊断列表"),
    ("State.reused", "State.reused", "复用 memo 条数"),
    ("State.reused_until", "State.reused_until", "复用到的最远码点偏移"),
    ("Symbol.id", "Symbol.id", "符号 id"),
    ("Symbol.name", "Symbol.name", "符号名"),
    ("Symbol.scope", "Symbol.scope", "作用域"),
    ("Symbol.resolved", "Symbol.resolved", "是否已解析"),
    ("Symbol.refs", "Symbol.refs", "引用位置列表"),
    # quote.Fragment / Scope
    ("Fragment.text", "Fragment.text", "片段文本属性"),
    ("Fragment.lang", "Fragment.lang", "片段语言属性"),
    ("Fragment.render", "Fragment.render(indent)", "按缩进渲染"),
    ("Fragment.indent", "Fragment.indent(n)", "整体缩进 n"),
    ("Fragment.lines", "Fragment.lines()", "行列表"),
    ("Fragment.rewrite", "Fragment.rewrite(mapping)", "标识符重写"),
    ("Scope.fresh", "Scope.fresh(base)", "生成作用域内唯一名"),
    ("Scope.bind", "Scope.bind(name)", "绑定名字"),
    ("Scope.rename", "Scope.rename(dict)", "按映射重命名"),
    ("Scope.rewrite", "Scope.rewrite(code, lang=...)", "按作用域重写代码"),
    # cordis.Context
    ("Context.set", "Context.set(name, v)", "写服务"),
    ("Context.provide", "Context.provide(name[, v])", "提供服务"),
    ("Context.get", "Context.get(name, default=None)", "读服务（沿父链继承）"),
    ("Context.require", "Context.require(name)", "取必需服务（缺失抛 LookupError）"),
    ("Context.has", "Context.has(name)", "服务是否存在"),
    ("Context.fork", "Context.fork()", "派生子作用域"),
    ("Context.dispose", "Context.dispose()", "释放作用域（effect 清理器逆序执行）"),
    ("Context.on", "Context.on(event, fn, prepend=False)", "事件监听，返回可 dispose() 的句柄"),
    ("Context.once", "Context.once(event, fn)", "一次性监听"),
    ("Context.off", "Context.off([event[, fn]])", "解除监听"),
    ("Context.emit", "Context.emit(event, *args)", "同步派发事件"),
    ("Context.serial", "Context.serial(...)", "串行派发并收集返回值"),
    ("Context.parallel", "Context.parallel(...)", "并行派发并收集返回值"),
    ("Context.bail", "Context.bail(...)", "返回首个非 None"),
    ("Context.effect", "Context.effect(cb)", "登记清理器（cb 返回函数或带 dispose() 的对象）"),
    ("Context.plugin", "Context.plugin(plugin, config=None, deps=None)", "在子上下文运行插件，返回 Fork"),
    ("Context.inject", "Context.inject(deps, cb, config=None)", "依赖注入：服务齐备才运行"),
    ("Context.logger", "Context.logger(name=\"cordis\")", "取 logger（info/warn/error/debug）"),
    # util.ServiceLoader
    ("ServiceLoader.load", "ServiceLoader.load(module_or_modules)", "扫描模块命名空间登记实现（幂等，返回新增条数）"),
    ("ServiceLoader.register", "ServiceLoader.register(name, provider, priority=0)", "手工登记实现"),
    ("ServiceLoader.providers", "ServiceLoader.providers()", "全部实现（按 priority 降序）"),
    ("ServiceLoader.instances", "ServiceLoader.instances()", "实例列表"),
    ("ServiceLoader.names", "ServiceLoader.names()", "名称列表"),
    ("ServiceLoader.first", "ServiceLoader.first()", "最高优先级实现"),
    ("ServiceLoader.get", "ServiceLoader.get(name)", "按名取实现"),
    ("ServiceLoader.count", "ServiceLoader.count()", "数量"),
    ("ServiceLoader.clear", "ServiceLoader.clear()", "清空"),
    # 任务 / 锁 / 通道（TYPES.md §7/§9）
    ("task.join", "task.join()", "等待任务完成并返回结果（子线程异常在此重抛）"),
    ("task.done", "task.done()", "任务是否已完成"),
    ("lock.acquire", "lock.acquire()", "获取锁（可重入）"),
    ("lock.release", "lock.release()", "释放锁"),
    ("lock.try_acquire", "lock.try_acquire()", "非阻塞尝试获取"),
    ("chan.send", "chan.send(v)", "阻塞发送（v <- ch 等价）"),
    ("chan.recv", "chan.recv()", "阻塞接收（<-ch 等价）"),
    ("chan.try_send", "chan.try_send(v)", "非阻塞发送"),
    ("chan.try_recv", "chan.try_recv()", "非阻塞接收（空时返回 False）"),
    ("chan.close", "chan.close()", "关闭通道"),
    # app 组件对象
    ("VNode.fire", "VNode.fire(event, payload)", "同步派发事件并刷新视图"),
    ("VNode.html", "VNode.html()", "该节点 HTML（是方法，app.html 才是属性）"),
    ("App.mount", "App.mount(sel)", "渲染挂载，返回根 VNode"),
    ("App.html", "App.html", "当前 HTML 属性"),
]

# ---- 补充：类型类（Functor/Applicative/Monad）----
SUPPLEMENT = [
    ("fmap", "fmap(f, box)", "Functor 映射：分发到 box.map(f)（f 第 1 参、容器第 2 参）"),
    ("ap", "ap(mf, mv)", "Applicative 应用：分发到 mf.ap(mv)"),
    ("bind", "bind(m, f)", "Monad 链接：分发到 m.bind(f)"),
    ("pure", "pure(Cls, v)", "Applicative 注入：Cls.pure(v)，如 pure(Box, 7)"),
    ("Functor", "Functor", "类型类协议（map 方法）；isinstance(x, Functor) 结构化检查"),
    ("Applicative", "Applicative", "类型类协议（ap/pure 方法）"),
    ("Monad", "Monad", "类型类协议（bind 方法）；Monad.then_(m, f) 分发 then"),
]


# ---------------------------------------------------------------- 既有条目跳过
def existing_keys() -> set:
    skip = set()
    cli = (ROOT / "src" / "cli_text.h").read_text(encoding="utf-8")
    for m in re.finditer(r'\{\s*\n\s*"([^"]*)",', cli):
        skip.add(m.group(1))
    native = (ROOT / "src" / "native_usage_table.h").read_text(encoding="utf-8")
    for m in re.finditer(r'X\("([^"]*)"', native):
        skip.add(m.group(1))
    return skip


# ---------------------------------------------------------------- 运行时交叉校验
def runtime_names() -> dict:
    out = subprocess.run(
        ["xen", "run", str(ENUM_SCRIPT)],
        capture_output=True, text=True, timeout=60,
    )
    if out.returncode != 0:
        sys.exit(f"运行时枚举失败：{out.stderr}")
    mods = {}
    for line in out.stdout.splitlines():
        if "\t" not in line:
            continue
        mod, names = line.split("\t", 1)
        mods[mod] = names.split()
    return mods


def check(rows: dict, skip: set):
    mods = runtime_names()
    missing, extra_runtime = [], []
    have = set(rows) | skip
    for mod, names in sorted(mods.items()):
        if mod == "os.path":
            for nm in names:
                if f"os.path.{nm}" not in have:
                    missing.append(f"os.path.{nm}")
            continue
        for nm in names:
            key = f"{mod}.{nm}"
            if key not in have:
                missing.append(key)
    if missing:
        print("缺行（运行时有、表里没有）：", file=sys.stderr)
        for k in missing:
            print("  " + k, file=sys.stderr)
        sys.exit(1)
    print(f"运行时交叉校验通过：{sum(len(v) for v in mods.values())} 个模块符号全覆盖")


# ---------------------------------------------------------------- 输出
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="生成前先做运行时交叉校验（需 xen 在 PATH）")
    args = ap.parse_args()

    rows: dict = {}
    parse_builtins(rows)
    parse_types(rows)
    for key, usage, brief in MODULE_ROWS + CLASS_ROWS + SUPPLEMENT:
        if key in rows:
            rows[key].usage = usage
            rows[key].brief = brief
        else:
            rows[key] = Row(key, usage, brief)

    skip = existing_keys()
    emit = {k: r for k, r in sorted(rows.items()) if k not in skip}

    if args.check:
        check(rows, skip)

    n_rich = 0
    lines = []
    for r in emit.values():
        if r.detail:
            n_rich += 1
    out = []
    out.append("// builtin_usage_table.h — 由 scripts/gen_usage_table.py 生成的内置函数 / 类型 / 模块符号用法表")
    out.append("//")
    out.append("// 数据源：docs/api/BUILTINS.md（全局内置函数与类型）、docs/api/TYPES.md（内建类型方法）、")
    out.append("//        docs/api/STDLIB.md（标准库与能力层模块符号，逐条核对写入生成器数据）。")
    out.append("// 这是 cli_text.h 之外的第二张符号表：")
    out.append("//   · cli_text.h 把它展开进同一张用法表，供 `xen help <key>` 查询；")
    out.append("//   · 参数错误提示可经 usageOf(key) 复用准确签名。")
    out.append("// key 约定：内置函数/类型 = 名字；模块符号 = 模块.名；类型方法 = 运行时类型名.方法")
    out.append("//（如 str.upper / file.read / Graph.topo，与 type(x) 显示一致）。")
    out.append("// 重新生成：python3 scripts/gen_usage_table.py [--check]（文档变更后运行会覆盖本文件）。")
    out.append("#pragma once")
    out.append("")
    for r in emit.values():
        if r.detail:
            ident = "kD_" + re.sub(r"[^A-Za-z0-9_]", "_", r.key)
            out.append(f'inline const char {ident}[] = R"HELP({r.detail})HELP";')
    out.append("")
    out.append("#define XEN_BUILTIN_USAGE_ROWS(X) \\")
    items = list(emit.values())
    for idx, r in enumerate(items):
        ident = ("kD_" + re.sub(r"[^A-Za-z0-9_]", "_", r.key)) if r.detail else "nullptr"
        esc_usage = cesc(r.usage)
        esc_brief = cesc(clean_brief(r.brief))
        tail = " \\" if idx < len(items) - 1 else ""
        out.append(f'    X("{r.key}", "{esc_usage}", "{esc_brief}", {ident}){tail}')
    out.append("")
    OUT.write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"写出 {OUT}：{len(items)} 行（其中富条目 {n_rich}）")


if __name__ == "__main__":
    main()
