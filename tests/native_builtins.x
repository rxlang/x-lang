# native_builtins.x — 验证 fiso / socket / openssl 已作为内置标准库直接可用
# 无需 xen add，无需 dlopen 任何 .so（ABI2 包装已拆除，直接链接宿主 VM）
import fiso
import socket
import openssl

assert fiso.version() == "0.1.0"
assert socket.version() == "0.1.0"
assert openssl.version().startswith("OpenSSL ")
assert fiso.AF_UNIX == 1
assert socket.AF_INET == 2
assert openssl.SSL_VERIFY_PEER == 1

# fiso：管道读写
r, w = fiso.pipe()
try:
    assert fiso.write_all(w, "native pipe")
    assert fiso.read_exact(r, 11).decode() == "native pipe"
finally:
    fiso.close(r)
    fiso.close(w)

# socket：socketpair 双工
s1, s2 = socket.socket_pair()
try:
    assert socket.send_all(s1, "native sock\n")
    assert socket.recv_line(s2, 4096, 3000).strip() == "native sock"
finally:
    socket.close(s1)
    socket.close(s2)

# openssl：随机数 + 摘要
rb = openssl.rand_bytes(24)
assert len(rb) == 24
assert len(openssl.hash("hello", alg="sha256")) == 64

print("PASSED")
