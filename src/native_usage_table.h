// native_usage_table.h — 由 x.skills/skills/10-native-libs/SKILL.md 与原生导出表生成的用法表
//
// 这是三内置原生库（fiso / socket / openssl）参数说明的唯一数据源：
//   · cli_text.h 把它展开进同一张用法表，供 `xen help <模块.函数>` 查询；
//   · native_builtins.cpp 用它生成参数错误提示，不再在各函数里硬编码签名。
// 约定：全部仅位置参数；可选参数必须从前往后连续传入；超时类参数到期返回 None
//（fiso.read 的 EOF 例外，返回空 bytes）。
#pragma once

#define XEN_NATIVE_USAGE_ROWS(X) \
    X("fiso.alarm", "fiso.alarm(seconds)") \
    X("fiso.close", "fiso.close(fd)") \
    X("fiso.close_on_exec", "fiso.close_on_exec(fd, enable=true)") \
    X("fiso.dup", "fiso.dup(oldfd)") \
    X("fiso.dup2", "fiso.dup2(oldfd, newfd)") \
    X("fiso.epoll_create", "fiso.epoll_create()") \
    X("fiso.epoll_ctl", "fiso.epoll_ctl(epfd, op, fd, events=POLLIN)") \
    X("fiso.epoll_wait", "fiso.epoll_wait(epfd, maxev=64, timeout_ms=-1, eintr_retry=true)") \
    X("fiso.fcntl", "fiso.fcntl(fd, cmd, arg=0)") \
    X("fiso.fifo_open", "fiso.fifo_open(path, flags_or_mode=O_RDONLY, nonblock=false, timeout_ms=-1)") \
    X("fiso.fionread", "fiso.fionread(fd)") \
    X("fiso.flock", "fiso.flock(fd, op, timeout_ms=-1)") \
    X("fiso.fstat", "fiso.fstat(fd)") \
    X("fiso.ftok_key", "fiso.ftok_key(path, proj_id=1)") \
    X("fiso.ftruncate", "fiso.ftruncate(fd, length)") \
    X("fiso.get_const", "fiso.get_const(p1)") \
    X("fiso.getpid", "fiso.getpid()") \
    X("fiso.getppid", "fiso.getppid()") \
    X("fiso.kill", "fiso.kill(pid, sig)") \
    X("fiso.lseek", "fiso.lseek(fd, offset, whence=SEEK_SET)") \
    X("fiso.mkfifo", "fiso.mkfifo(path, mode=0o600)") \
    X("fiso.mq_close", "fiso.mq_close(mqd)") \
    X("fiso.mq_getattr", "fiso.mq_getattr(mqd)") \
    X("fiso.mq_notify", "fiso.mq_notify(mqd, signo)") \
    X("fiso.mq_open", "fiso.mq_open(name, oflags=O_RDWR\\") \
    X("fiso.mq_receive", "fiso.mq_receive(mqd, maxsize=0, timeout_ms=-1)") \
    X("fiso.mq_send", "fiso.mq_send(mqd, data, prio=0, timeout_ms=-1)") \
    X("fiso.mq_unlink", "fiso.mq_unlink(name)") \
    X("fiso.msg_stat", "fiso.msg_stat(msqid)") \
    X("fiso.msgctl", "fiso.msgctl(msqid, cmd)") \
    X("fiso.msgget", "fiso.msgget(key, flags=IPC_CREAT\\") \
    X("fiso.msgrcv", "fiso.msgrcv(msqid, maxbytes=65536, mtype=0, flags=0)") \
    X("fiso.msgsnd", "fiso.msgsnd(msqid, data, mtype=1, flags=0)") \
    X("fiso.on_signal", "fiso.on_signal(sig[, callback, timeout_ms=1000])") \
    X("fiso.pipe", "fiso.pipe(flags=0)") \
    X("fiso.pipe2", "fiso.pipe2(flags=0)") \
    X("fiso.pipe_nonblock", "fiso.pipe_nonblock()") \
    X("fiso.poll", "fiso.poll(fds, timeout_ms=-1)") \
    X("fiso.read", "fiso.read(fd, n, timeout_ms=-1)") \
    X("fiso.read_exact", "fiso.read_exact(fd, n, timeout_ms=-1)") \
    X("fiso.recv", "fiso.recv(fd, n[, timeout_ms, flags])") \
    X("fiso.recvfrom_unix", "fiso.recvfrom_unix(fd, n, timeout_ms=-1)") \
    X("fiso.sem_close", "fiso.sem_close(h)") \
    X("fiso.sem_open", "fiso.sem_open(name, oflags=\"rw\", value=0, mode=0o600)") \
    X("fiso.sem_post", "fiso.sem_post(h, count=1)") \
    X("fiso.sem_unlink", "fiso.sem_unlink(name)") \
    X("fiso.sem_value", "fiso.sem_value(h)") \
    X("fiso.sem_wait", "fiso.sem_wait(h, timeout_ms=-1)") \
    X("fiso.semctl_cmd", "fiso.semctl_cmd(semid, semnum, cmd)") \
    X("fiso.semctl_getval", "fiso.semctl_getval(semid, semnum)") \
    X("fiso.semctl_setval", "fiso.semctl_setval(semid, semnum, val)") \
    X("fiso.semget", "fiso.semget(key, nsems, flags=IPC_CREAT\\") \
    X("fiso.semop", "fiso.semop(semid, ops)") \
    X("fiso.send", "fiso.send(fd, data[, flags])") \
    X("fiso.sendto_unix", "fiso.sendto_unix(fd, data, path)") \
    X("fiso.set_nonblock", "fiso.set_nonblock(fd, enable=true)") \
    X("fiso.shm_attach", "fiso.shm_attach(name, writable=true, req_size=0)") \
    X("fiso.shm_close", "fiso.shm_close(h)") \
    X("fiso.shm_create", "fiso.shm_create(name, size, mode=0o600, excl=false)") \
    X("fiso.shm_fd", "fiso.shm_fd(h)") \
    X("fiso.shm_map_fd", "fiso.shm_map_fd(fd, size, writable=true, shared=true, offset=0)") \
    X("fiso.shm_memset", "fiso.shm_memset(h, offset, value, n)") \
    X("fiso.shm_open_fd", "fiso.shm_open_fd(name, flags=O_RDWR)") \
    X("fiso.shm_read", "fiso.shm_read(h, offset, n)") \
    X("fiso.shm_read_i64", "fiso.shm_read_i64(h, offset)") \
    X("fiso.shm_size", "fiso.shm_size(h)") \
    X("fiso.shm_sync", "fiso.shm_sync(h)") \
    X("fiso.shm_unlink", "fiso.shm_unlink(name)") \
    X("fiso.shm_write", "fiso.shm_write(h, offset, data)") \
    X("fiso.shm_write_i64", "fiso.shm_write_i64(h, offset, value)") \
    X("fiso.shmat", "fiso.shmat(key, size, flags=IPC_CREAT\\") \
    X("fiso.shmctl_rm", "fiso.shmctl_rm(key, size, flags=IPC_CREAT\\") \
    X("fiso.shmget", "fiso.shmget(key, size, flags=IPC_CREAT\\") \
    X("fiso.signal_default", "fiso.signal_default(sig)") \
    X("fiso.signal_dispatch", "fiso.signal_dispatch(callback, max_per_sig=16)") \
    X("fiso.signal_ignore", "fiso.signal_ignore(sig)") \
    X("fiso.signal_pending", "fiso.signal_pending()") \
    X("fiso.signal_set_handler", "fiso.signal_set_handler(sig)") \
    X("fiso.signalfd_create", "fiso.signalfd_create(sig_list)") \
    X("fiso.signalfd_read", "fiso.signalfd_read(fd, timeout_ms=-1)") \
    X("fiso.sigpending", "fiso.sigpending()") \
    X("fiso.sigprocmask", "fiso.sigprocmask(how, sig_list)") \
    X("fiso.sigqueue", "fiso.sigqueue(pid, sig, value)") \
    X("fiso.sigwait", "fiso.sigwait(sig_list, timeout_ms=-1)") \
    X("fiso.unix_accept", "fiso.unix_accept(lfd, timeout_ms=-1)") \
    X("fiso.unix_bind", "fiso.unix_bind(fd, path)") \
    X("fiso.unix_connect", "fiso.unix_connect(fd, path, timeout_ms=-1)") \
    X("fiso.unix_listen", "fiso.unix_listen(fd, backlog=128)") \
    X("fiso.unix_pair", "fiso.unix_pair(type=SOCK_STREAM, nonblock=false)") \
    X("fiso.unix_peername", "fiso.unix_peername(fd)") \
    X("fiso.unix_recv_fd", "fiso.unix_recv_fd(sock, timeout_ms=-1)") \
    X("fiso.unix_send_fd", "fiso.unix_send_fd(sock, passfd, payload=\"F\")") \
    X("fiso.unix_socket", "fiso.unix_socket(type=SOCK_STREAM, nonblock=false)") \
    X("fiso.unix_sockname", "fiso.unix_sockname(fd)") \
    X("fiso.unlink", "fiso.unlink(path, ignore_missing=false)") \
    X("fiso.version", "fiso.version()") \
    X("fiso.write", "fiso.write(fd, data[, timeout_ms])") \
    X("fiso.write_all", "fiso.write_all(fd, data[, timeout_ms])") \
    X("socket.accept", "socket.accept(lfd, timeout_ms=-1)") \
    X("socket.accept_fd", "socket.accept_fd(lfd, timeout_ms=-1)") \
    X("socket.arp_table", "socket.arp_table()") \
    X("socket.bind", "socket.bind(fd, host, port)") \
    X("socket.close", "socket.close(fd)") \
    X("socket.connect", "socket.connect(fd, host, port[, timeout_ms])") \
    X("socket.create", "socket.create(domain, type, protocol=0)") \
    X("socket.default_gateway", "socket.default_gateway()") \
    X("socket.dns_lookup", "socket.dns_lookup(p1, p2=...)") \
    X("socket.dns_reverse", "socket.dns_reverse(p1)") \
    X("socket.epoll_create", "socket.epoll_create()") \
    X("socket.epoll_ctl", "socket.epoll_ctl(epfd, op, fd, events=EPOLLIN)") \
    X("socket.epoll_wait", "socket.epoll_wait(epfd, maxev=64, timeout_ms=-1)") \
    X("socket.fcntl", "socket.fcntl(fd, cmd, arg=0)") \
    X("socket.ftp_cdup", "socket.ftp_cdup(p1)") \
    X("socket.ftp_close", "socket.ftp_close(p1)") \
    X("socket.ftp_command", "socket.ftp_command(p1, p2)") \
    X("socket.ftp_connect", "socket.ftp_connect(p1, p2=..., p3=..., p4=..., p5=..., p6=..., p7=..., p8=..., p9=...)") \
    X("socket.ftp_cwd", "socket.ftp_cwd(p1, p2)") \
    X("socket.ftp_delete", "socket.ftp_delete(p1, p2)") \
    X("socket.ftp_download", "socket.ftp_download(p1, p2, p3)") \
    X("socket.ftp_last_code", "socket.ftp_last_code(p1)") \
    X("socket.ftp_last_reply", "socket.ftp_last_reply(p1)") \
    X("socket.ftp_list", "socket.ftp_list(p1, p2=...)") \
    X("socket.ftp_mdtm", "socket.ftp_mdtm(p1, p2)") \
    X("socket.ftp_mkdir", "socket.ftp_mkdir(p1, p2)") \
    X("socket.ftp_nlst", "socket.ftp_nlst(p1, p2=...)") \
    X("socket.ftp_noop", "socket.ftp_noop(p1)") \
    X("socket.ftp_pasv", "socket.ftp_pasv(p1)") \
    X("socket.ftp_pasv_mode", "socket.ftp_pasv_mode(p1)") \
    X("socket.ftp_port", "socket.ftp_port(p1)") \
    X("socket.ftp_pwd", "socket.ftp_pwd(p1)") \
    X("socket.ftp_quit", "socket.ftp_quit(p1)") \
    X("socket.ftp_rename", "socket.ftp_rename(p1, p2, p3)") \
    X("socket.ftp_retr_bytes", "socket.ftp_retr_bytes(p1, p2)") \
    X("socket.ftp_rmdir", "socket.ftp_rmdir(p1, p2)") \
    X("socket.ftp_size", "socket.ftp_size(p1, p2)") \
    X("socket.ftp_stor_bytes", "socket.ftp_stor_bytes(p1, p2, p3, p4=...)") \
    X("socket.ftp_stor_file", "socket.ftp_stor_file(p1, p2, p3, p4=...)") \
    X("socket.ftp_type", "socket.ftp_type(p1, p2=...)") \
    X("socket.ftp_upload", "socket.ftp_upload(p1, p2, p3, p4=...)") \
    X("socket.get_const", "socket.get_const(p1)") \
    X("socket.getfqdn", "socket.getfqdn()") \
    X("socket.gethostname", "socket.gethostname()") \
    X("socket.getpeername", "socket.getpeername(fd)") \
    X("socket.getsockname", "socket.getsockname(fd)") \
    X("socket.getsockopt", "socket.getsockopt(fd, level, optname)") \
    X("socket.http_parse_request", "socket.http_parse_request(stream_h, timeout_ms=10000)") \
    X("socket.http_request", "socket.http_request(method, url, headers=None, body=\"\", timeout_ms=10000, max_redir=5, verify_tls=true, ca_file=\"\")") \
    X("socket.http_response", "socket.http_response(status=200, headers=None, body=\"\", reason=\"\")") \
    X("socket.inet_ntop", "socket.inet_ntop(family, bytes)") \
    X("socket.inet_pton", "socket.inet_pton(family, addr)") \
    X("socket.interfaces", "socket.interfaces()") \
    X("socket.ip_geolocate", "socket.ip_geolocate(p1=..., p2=..., p3=...)") \
    X("socket.listen", "socket.listen(fd, backlog=128)") \
    X("socket.local_ip", "socket.local_ip(p1=..., p2=...)") \
    X("socket.poll", "socket.poll(fds, timeout_ms=-1)") \
    X("socket.public_ip", "socket.public_ip(p1=..., p2=..., p3=...)") \
    X("socket.recv", "socket.recv(fd, n, timeout_ms=-1)") \
    X("socket.recv_exact", "socket.recv_exact(fd, n, timeout_ms=-1)") \
    X("socket.recv_line", "socket.recv_line(fd, max_size, timeout_ms=-1)") \
    X("socket.recvfrom", "socket.recvfrom(fd, n, timeout_ms=-1)") \
    X("socket.resolve", "socket.resolve(host)") \
    X("socket.send", "socket.send(fd, data[, flags])") \
    X("socket.send_all", "socket.send_all(fd, data[, flags])") \
    X("socket.sendto", "socket.sendto(fd, data, host, port)") \
    X("socket.set_nonblock", "socket.set_nonblock(fd, enable=true)") \
    X("socket.setsockopt", "socket.setsockopt(fd, level, optname, value)") \
    X("socket.shutdown", "socket.shutdown(fd, how=SHUT_RDWR)") \
    X("socket.socket_create", "socket.socket_create(domain, type, protocol=0)") \
    X("socket.socket_pair", "socket.socket_pair(domain, type)") \
    X("socket.sse_client_close", "socket.sse_client_close(p1)") \
    X("socket.sse_client_connect", "socket.sse_client_connect(p1, p3=..., p4=..., p5=..., p6=...)") \
    X("socket.sse_client_next", "socket.sse_client_next(p1, p2=...)") \
    X("socket.sse_format", "socket.sse_format(p1, p2, p3=..., p4=...)") \
    X("socket.sse_parse", "socket.sse_parse(p1)") \
    X("socket.sse_send", "socket.sse_send(p1, p2, p3, p4=..., p5=...)") \
    X("socket.sse_server_headers", "socket.sse_server_headers(p1, p2=...)") \
    X("socket.stream_close", "socket.stream_close(h)") \
    X("socket.stream_detach_fd", "socket.stream_detach_fd(h)") \
    X("socket.stream_fd", "socket.stream_fd(h)") \
    X("socket.stream_is_tls", "socket.stream_is_tls(h)") \
    X("socket.stream_read", "socket.stream_read(h, n[, timeout_ms])") \
    X("socket.stream_read_exact", "socket.stream_read_exact(h, n[, timeout_ms])") \
    X("socket.stream_read_line", "socket.stream_read_line(h, n[, timeout_ms])") \
    X("socket.stream_shutdown", "socket.stream_shutdown(h)") \
    X("socket.stream_tls_info", "socket.stream_tls_info(h)") \
    X("socket.stream_wrap", "socket.stream_wrap(fd, own_fd=true)") \
    X("socket.stream_write", "socket.stream_write(h, data[, timeout_ms])") \
    X("socket.tcp_accept", "socket.tcp_accept(lfd, timeout_ms=-1)") \
    X("socket.tcp_connect", "socket.tcp_connect(host, port, timeout_ms=10000[, af, connect_timeout])") \
    X("socket.tcp_connect_stream", "socket.tcp_connect_stream(host, port, timeout_ms=10000, tls=false, servername=\"\", ca_file=\"\", verify=true, alpn=\"\")") \
    X("socket.tcp_ping", "socket.tcp_ping(p1, p2=..., p3=...)") \
    X("socket.tcp_recv", "socket.tcp_recv(fd, n, timeout_ms=-1)") \
    X("socket.tcp_recv_line", "socket.tcp_recv_line(fd, max_size, timeout_ms=-1)") \
    X("socket.tcp_send", "socket.tcp_send(fd, data[, flags])") \
    X("socket.tcp_serve", "socket.tcp_serve(lfd, callback, max_conn=-1, timeout_ms=-1, close_each=true)") \
    X("socket.tcp_server", "socket.tcp_server(host, port, backlog=128, reuseaddr=true)") \
    X("socket.tls_ctx_close", "socket.tls_ctx_close(ctx)") \
    X("socket.tls_ctx_new", "socket.tls_ctx_new([verify])") \
    X("socket.tls_stream_from_fd", "socket.tls_stream_from_fd(ctx_h, fd, server=false, sni=\"\", timeout_ms=10000, own_fd=true)") \
    X("socket.tls_stream_wrap", "socket.tls_stream_wrap(stream_h, servername=\"\", timeout_ms=10000, verify=true, ca_file=\"\")") \
    X("socket.udp_multicast_join", "socket.udp_multicast_join(fd, group[, iface])") \
    X("socket.udp_multicast_leave", "socket.udp_multicast_leave(fd, group[, iface])") \
    X("socket.udp_socket", "socket.udp_socket()") \
    X("socket.version", "socket.version()") \
    X("socket.ws_accept", "socket.ws_accept(p1, p3=..., p4=...)") \
    X("socket.ws_accept_fd", "socket.ws_accept_fd(p1, p3=..., p4=...)") \
    X("socket.ws_accept_key", "socket.ws_accept_key(p1)") \
    X("socket.ws_close", "socket.ws_close(p1, p2=..., p3=..., p4=...)") \
    X("socket.ws_close_code", "socket.ws_close_code(p1)") \
    X("socket.ws_close_code_valid", "socket.ws_close_code_valid(p1)") \
    X("socket.ws_connect", "socket.ws_connect(p1, p3=..., p4=..., p5=..., p6=..., p7=...)") \
    X("socket.ws_disconnect", "socket.ws_disconnect(p1)") \
    X("socket.ws_frame_ctrl", "socket.ws_frame_ctrl(p1, p3=...)") \
    X("socket.ws_frame_len", "socket.ws_frame_len(p1)") \
    X("socket.ws_frame_text", "socket.ws_frame_text(p1, p2=...)") \
    X("socket.ws_handshake_check", "socket.ws_handshake_check(p1, p2=...)") \
    X("socket.ws_is_open", "socket.ws_is_open(p1)") \
    X("socket.ws_ping", "socket.ws_ping(p1, p2=...)") \
    X("socket.ws_pong", "socket.ws_pong(p1, p2=...)") \
    X("socket.ws_recv", "socket.ws_recv(p1, p2=...)") \
    X("socket.ws_request_info", "socket.ws_request_info(p1)") \
    X("socket.ws_send", "socket.ws_send(p1, p2, p3, p4=...)") \
    X("socket.ws_send_binary", "socket.ws_send_binary(p1, p2)") \
    X("socket.ws_send_text", "socket.ws_send_text(p1, p2)") \
    X("socket.ws_state", "socket.ws_state(p1)") \
    X("socket.ws_stats", "socket.ws_stats(p1)") \
    X("socket.ws_subprotocol", "socket.ws_subprotocol(p1)") \
    X("openssl.aead_decrypt", "openssl.aead_decrypt(alg, key, nonce, data, aad=\"\")") \
    X("openssl.aead_encrypt", "openssl.aead_encrypt(alg, key, nonce, data, aad=\"\")") \
    X("openssl.aes_gcm_decrypt", "openssl.aes_gcm_decrypt(key, nonce, data, aad=\"\")") \
    X("openssl.aes_gcm_encrypt", "openssl.aes_gcm_encrypt(key, nonce, data, aad=\"\")") \
    X("openssl.base64_decode", "openssl.base64_decode(data)") \
    X("openssl.base64_encode", "openssl.base64_encode(data)") \
    X("openssl.cert_self_signed", "openssl.cert_self_signed(cn, days)") \
    X("openssl.cert_sign_by_ca", "openssl.cert_sign_by_ca(cn, sans, ca_cert_pem, ca_key_pem, days=365, is_ca=false)") \
    X("openssl.cipher_decrypt", "openssl.cipher_decrypt(alg, key, iv, data, pad=true)") \
    X("openssl.cipher_encrypt", "openssl.cipher_encrypt(alg, key, iv, data, pad=true)") \
    X("openssl.ctx_close", "openssl.ctx_close(ctx)") \
    X("openssl.ctx_load_ca", "openssl.ctx_load_ca(ctx, ca_pem_or_file, capath=\"\")") \
    X("openssl.ctx_load_cert", "openssl.ctx_load_cert(ctx, cert_or_file, key_or_file, password=\"\")") \
    X("openssl.ctx_new", "openssl.ctx_new(...)") \
    X("openssl.ctx_set_alpn", "openssl.ctx_set_alpn(ctx, ...)") \
    X("openssl.ctx_set_cipher_list", "openssl.ctx_set_cipher_list(ctx, ...)") \
    X("openssl.ctx_set_ciphersuites", "openssl.ctx_set_ciphersuites(ctx, ...)") \
    X("openssl.ctx_set_verify", "openssl.ctx_set_verify(ctx, ...)") \
    X("openssl.ecdh_derive", "openssl.ecdh_derive(priv_pem, pub_pem)") \
    X("openssl.get_const", "openssl.get_const(name)") \
    X("openssl.hash", "openssl.hash(data, alg=\"sha256\")") \
    X("openssl.hash_bytes", "openssl.hash_bytes(data, alg=\"sha256\")") \
    X("openssl.hash_close", "openssl.hash_close(h)") \
    X("openssl.hash_final", "openssl.hash_final(h)") \
    X("openssl.hash_new", "openssl.hash_new(alg)") \
    X("openssl.hash_update", "openssl.hash_update(h, data)") \
    X("openssl.hex_decode", "openssl.hex_decode(data)") \
    X("openssl.hex_encode", "openssl.hex_encode(data)") \
    X("openssl.hkdf", "openssl.hkdf(ikm, salt, info, len, alg=\"sha256\")") \
    X("openssl.hmac", "openssl.hmac(data, key, alg=\"sha256\")") \
    X("openssl.hmac_bytes", "openssl.hmac_bytes(data, key, alg=\"sha256\")") \
    X("openssl.key_generate", "openssl.key_generate(type=\"rsa\", bits=2048, curve=\"prime256v1\", pass=\"\")") \
    X("openssl.key_sign", "openssl.key_sign(priv_pem, data, alg=\"sha256\", pss=false)") \
    X("openssl.key_verify", "openssl.key_verify(pub_pem, data, sig[, alg, pss])") \
    X("openssl.pbkdf2", "openssl.pbkdf2(pw, salt, iter, len, alg=\"sha256\")") \
    X("openssl.rand_bytes", "openssl.rand_bytes(n)") \
    X("openssl.rsa_decrypt", "openssl.rsa_decrypt(pem, data, pad=\"pkcs1\")") \
    X("openssl.rsa_encrypt", "openssl.rsa_encrypt(pem, data, pad=\"pkcs1\")") \
    X("openssl.ssl_alpn", "openssl.ssl_alpn(ssl)") \
    X("openssl.ssl_bio_in", "openssl.ssl_bio_in(ssl, data)") \
    X("openssl.ssl_bio_out", "openssl.ssl_bio_out(ssl)") \
    X("openssl.ssl_cipher", "openssl.ssl_cipher(ssl)") \
    X("openssl.ssl_cipher_bits", "openssl.ssl_cipher_bits(ssl)") \
    X("openssl.ssl_close", "openssl.ssl_close(ssl)") \
    X("openssl.ssl_handshake", "openssl.ssl_handshake(ssl, timeout_ms=30000)") \
    X("openssl.ssl_is_init_finished", "openssl.ssl_is_init_finished(ssl)") \
    X("openssl.ssl_mem_new", "openssl.ssl_mem_new(ctx, server=false, servername=\"\")") \
    X("openssl.ssl_new", "openssl.ssl_new(ctx, fd, server=false, servername=\"\", alpn=\"\")") \
    X("openssl.ssl_peer_cert", "openssl.ssl_peer_cert(ssl)") \
    X("openssl.ssl_peer_cert_chain", "openssl.ssl_peer_cert_chain(ssl)") \
    X("openssl.ssl_pending", "openssl.ssl_pending(ssl)") \
    X("openssl.ssl_read", "openssl.ssl_read(ssl, max_bytes[, timeout_ms])") \
    X("openssl.ssl_shutdown", "openssl.ssl_shutdown(ssl)") \
    X("openssl.ssl_verify_result", "openssl.ssl_verify_result(ssl)") \
    X("openssl.ssl_version", "openssl.ssl_version(ssl)") \
    X("openssl.ssl_write", "openssl.ssl_write(ssl, data[, timeout_ms])") \
    X("openssl.version", "openssl.version()") \
    X("openssl.x509_info", "openssl.x509_info(cert_pem)") \
    X("openssl.x509_verify", "openssl.x509_verify(cert_pem, ca_pem, hostname=\"\")")

