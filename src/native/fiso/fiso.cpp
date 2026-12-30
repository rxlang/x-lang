// fiso.cpp - x-lang FIso 进程间通信原生库（纯 C++17 实现）
// 支持：匿名管道 pipe、命名管道 FIFO、POSIX/SysV 消息队列、POSIX/SysV 共享内存、
//       POSIX 命名信号量与 SysV 信号量、信号（kill/sigqueue/sigwait/掩码/安全回调/
//       signalfd）、Unix domain socket（套接字文件，含抽象命名空间、socketpair 与
//       SCM_RIGHTS 文件描述符传递）、epoll / poll / flock / fcntl。
// 设计：fd/mqd/msqid/semid 直接返回真实 OS 整数描述符，便于跨进程、跨语言互操作；
//       mmap 共享内存区与 sem_t* 用 C++ 句柄管理，杜绝野指针与重复 close。
#include "xwrap.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#ifndef __ANDROID__
#include <mqueue.h>   // bionic 不提供 POSIX mqueue
#endif
#include <semaphore.h>
#include <set>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#ifndef __ANDROID__
// bionic 不提供 System V IPC（msgget/semget/shmget 等）与 <sys/ipc.h>。
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#endif
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>

#ifndef __ANDROID__
#ifdef _SEM_SEMUN_UNDEFINED
union semun {
    int val;
    struct semid_ds* buf;
    unsigned short* array;
};
#endif
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace {

using namespace xw;

// ---------------- 常量表 ----------------
const std::unordered_map<std::string, int64_t>& constTable() {
    static const std::unordered_map<std::string, int64_t> t = []() {
        std::unordered_map<std::string, int64_t> m;
        auto add = [&](const char* k, int64_t v) { m[k] = v; };
        add("O_RDONLY", O_RDONLY); add("O_WRONLY", O_WRONLY); add("O_RDWR", O_RDWR);
        add("O_CREAT", O_CREAT); add("O_EXCL", O_EXCL); add("O_NONBLOCK", O_NONBLOCK);
        add("O_TRUNC", O_TRUNC); add("O_APPEND", O_APPEND); add("O_CLOEXEC", O_CLOEXEC);
#ifdef O_SYNC
        add("O_SYNC", O_SYNC);
#endif
        add("F_GETFL", F_GETFL); add("F_SETFL", F_SETFL); add("F_GETFD", F_GETFD);
        add("F_SETFD", F_SETFD); add("F_DUPFD", F_DUPFD);
#ifdef F_SETLK
        add("F_SETLK", F_SETLK); add("F_SETLKW", F_SETLKW);
        add("F_RDLCK", F_RDLCK); add("F_WRLCK", F_WRLCK); add("F_UNLCK", F_UNLCK);
#endif
        add("FD_CLOEXEC", FD_CLOEXEC);
        add("F_OK", F_OK); add("R_OK", R_OK); add("W_OK", W_OK); add("X_OK", X_OK);
        add("SEEK_SET", SEEK_SET); add("SEEK_CUR", SEEK_CUR); add("SEEK_END", SEEK_END);
        add("LOCK_SH", LOCK_SH); add("LOCK_EX", LOCK_EX); add("LOCK_NB", LOCK_NB); add("LOCK_UN", LOCK_UN);
        add("PROT_READ", PROT_READ); add("PROT_WRITE", PROT_WRITE);
        add("PROT_EXEC", PROT_EXEC); add("PROT_NONE", PROT_NONE);
        add("MAP_SHARED", MAP_SHARED); add("MAP_PRIVATE", MAP_PRIVATE);
        add("MAP_ANONYMOUS", MAP_ANONYMOUS);
#ifndef __ANDROID__
        add("IPC_CREAT", IPC_CREAT); add("IPC_EXCL", IPC_EXCL); add("IPC_NOWAIT", IPC_NOWAIT);
        add("IPC_RMID", IPC_RMID); add("IPC_SET", IPC_SET); add("IPC_STAT", IPC_STAT);
        add("MSG_NOERROR", MSG_NOERROR); add("MSG_COPY", 040000);
        add("GETVAL", GETVAL); add("SETVAL", SETVAL); add("GETPID", GETPID);
        add("GETNCNT", GETNCNT); add("GETZCNT", GETZCNT);
        add("SEM_UNDO", SEM_UNDO);
#else
        // bionic 无 <sys/ipc.h>/<sys/msg.h>/<sys/sem.h>，保留 Linux 兼容数值常量；
        // 对应 SysV IPC 函数在 Android/bionic 下调用会抛 OSError。
        add("IPC_CREAT", 01000); add("IPC_EXCL", 02000); add("IPC_NOWAIT", 04000);
        add("IPC_RMID", 0); add("IPC_SET", 1); add("IPC_STAT", 2);
        add("MSG_NOERROR", 010000); add("MSG_COPY", 040000);
        add("GETVAL", 12); add("SETVAL", 16); add("GETPID", 11);
        add("GETNCNT", 13); add("GETZCNT", 14);
        add("SEM_UNDO", 02000);
#endif
        add("AF_UNIX", AF_UNIX); add("AF_LOCAL", AF_LOCAL);
        add("SOCK_STREAM", SOCK_STREAM); add("SOCK_DGRAM", SOCK_DGRAM);
        add("SOCK_SEQPACKET", SOCK_SEQPACKET);
#ifdef SOCK_NONBLOCK
        add("SOCK_NONBLOCK", SOCK_NONBLOCK); add("SOCK_CLOEXEC", SOCK_CLOEXEC);
#endif
        add("SCM_RIGHTS", SCM_RIGHTS);
        add("SOL_SOCKET", SOL_SOCKET); add("SO_PASSCRED", SO_PASSCRED);
        add("MSG_OOB", MSG_OOB); add("MSG_PEEK", MSG_PEEK); add("MSG_DONTWAIT", MSG_DONTWAIT);
        add("MSG_NOSIGNAL", MSG_NOSIGNAL);
        add("POLLIN", POLLIN); add("POLLPRI", POLLPRI); add("POLLOUT", POLLOUT);
        add("POLLERR", POLLERR); add("POLLHUP", POLLHUP); add("POLLNVAL", POLLNVAL);
        add("SIGHUP", SIGHUP); add("SIGINT", SIGINT); add("SIGQUIT", SIGQUIT); add("SIGILL", SIGILL);
        add("SIGTRAP", SIGTRAP); add("SIGABRT", SIGABRT); add("SIGBUS", SIGBUS); add("SIGFPE", SIGFPE);
        add("SIGKILL", SIGKILL); add("SIGUSR1", SIGUSR1); add("SIGSEGV", SIGSEGV); add("SIGUSR2", SIGUSR2);
        add("SIGPIPE", SIGPIPE); add("SIGALRM", SIGALRM); add("SIGTERM", SIGTERM); add("SIGSTKFLT", SIGSTKFLT);
        add("SIGCHLD", SIGCHLD); add("SIGCONT", SIGCONT); add("SIGSTOP", SIGSTOP); add("SIGTSTP", SIGTSTP);
        add("SIGTTIN", SIGTTIN); add("SIGTTOU", SIGTTOU); add("SIGURG", SIGURG); add("SIGXCPU", SIGXCPU);
        add("SIGXFSZ", SIGXFSZ); add("SIGVTALRM", SIGVTALRM); add("SIGPROF", SIGPROF);
        add("SIGWINCH", SIGWINCH); add("SIGIO", SIGIO); add("SIGPWR", SIGPWR); add("SIGSYS", SIGSYS);
        add("SIGRTMIN", (int64_t)SIGRTMIN); add("SIGRTMAX", (int64_t)SIGRTMAX);
        add("NSIG", NSIG);
        add("SIG_BLOCK", SIG_BLOCK); add("SIG_UNBLOCK", SIG_UNBLOCK); add("SIG_SETMASK", SIG_SETMASK);
        add("SA_RESTART", SA_RESTART); add("SA_NOCLDSTOP", SA_NOCLDSTOP); add("SA_NODEFER", SA_NODEFER);
        add("EINTR", EINTR); add("EAGAIN", EAGAIN); add("EWOULDBLOCK", EWOULDBLOCK);
        add("ETIMEDOUT", ETIMEDOUT); add("ENXIO", ENXIO); add("ENOENT", ENOENT);
        add("EPERM", EPERM); add("EACCES", EACCES); add("EEXIST", EEXIST); add("EBADF", EBADF);
        add("EINVAL", EINVAL); add("EPIPE", EPIPE); add("ECONNRESET", ECONNRESET);
        return m;
    }();
    return t;
}

XW_FN(fn_get_const)
    need(argc, 1, "get_const");
    std::string k = toStr(args[0]);
    const auto& m = constTable();
    auto it = m.find(k);
    if (it != m.end()) return retInt(it->second);
    fail("KeyError", "未知 fiso 常量: " + k);
XW_END

// 规范化 POSIX mqueue / shm / sem 名称（必须以 / 开头，且不含其它 /）
std::string posixObjName(const std::string& raw) {
    std::string s = raw;
    if (s.empty()) fail("ValueError", "IPC 对象名不能为空");
    if (s[0] != '/') s = "/" + s;
    for (size_t i = 1; i < s.size(); i++) {
        if (s[i] == '/') s[i] = '_';
    }
    return s;
}

int openFlagsFromArg(XwVal* v, int defFlags) {
    if (!v || isNone(v)) return defFlags;
    if (isDict(v)) return defFlags;
    if (!xw_is_string(v)) return (int)toInt(v);
    std::string s = toStr(v);
    int fl = -1;
    if (s.find("rw") != std::string::npos || s.find("r+") != std::string::npos || s.find("+") != std::string::npos)
        fl = O_RDWR;
    else if (s.find('w') != std::string::npos) fl = O_WRONLY;
    else fl = O_RDONLY;
    if (s.find('c') != std::string::npos || s.find('C') != std::string::npos || s.find("create") != std::string::npos)
        fl |= O_CREAT;
    if (s.find('e') != std::string::npos || s.find("excl") != std::string::npos)
        fl |= (O_CREAT | O_EXCL);
    if (s.find('n') != std::string::npos || s.find("nonblock") != std::string::npos)
        fl |= O_NONBLOCK;
    if (s.find('a') != std::string::npos || s.find("append") != std::string::npos)
        fl |= O_APPEND;
    if (s.find('t') != std::string::npos || s.find("trunc") != std::string::npos)
        fl |= O_TRUNC;
    return fl;
}

sigset_t sigsetFromList(XwVal* v) {
    sigset_t set;
    sigemptyset(&set);
    if (isList(v)) {
        for (int64_t s : toIntList(v)) {
            if (s > 0 && s < NSIG) sigaddset(&set, (int)s);
        }
    } else if (!isNone(v)) {
        int64_t s = toInt(v);
        if (s > 0 && s < NSIG) sigaddset(&set, (int)s);
    }
    return set;
}

ListB sigsetToList(const sigset_t& set) {
    ListB l;
    for (int s = 1; s < NSIG; s++) {
        if (sigismember(&set, s) == 1) l.addI(s);
    }
    return l;
}

// 绝对截止时间（CLOCK_REALTIME，供 sem_timedwait / mq_timedsend 使用）
struct timespec absDeadline(int timeoutMs) {
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    if (timeoutMs < 0) return ts;
    ts.tv_sec += timeoutMs / 1000;
    ts.tv_nsec += (long)(timeoutMs % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    return ts;
}

// ---------------- 通用 fd 操作 ----------------
XW_FN(fn_close)
    need(argc, 1, "close");
    int fd = (int)toInt(args[0]);
    if (fd < 0) return retBool(false);
    int rc = ::close(fd);
    return retBool(rc == 0);
XW_END

XW_FN(fn_read)
    need(argc, 2, "read");
    int fd = (int)toInt(args[0]);
    int64_t n64 = toInt(args[1]);
    if (n64 <= 0) return retBytes(nullptr, 0);
    if (n64 > 128 * 1024 * 1024) fail("ValueError", "单次 read 上限 128MB");
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    size_t n = (size_t)n64;
    std::string buf(n, '\0');
    auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        int re = (timeoutMs < 0) ? -1 : 1;
        if (timeoutMs >= 0) {
            re = waitFdEvents(fd, POLLIN, timeoutMs);
            if (re == 0) return nullptr; // 超时返回 None，与 EOF 空 bytes 区分
        }
        ssize_t r = ::read(fd, buf.data(), n);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (timeoutMs >= 0) {
                    int64_t el = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();
                    if (el >= timeoutMs) return nullptr;
                }
                continue;
            }
            failOSError("read");
        }
        (void)re;
        return retBytes(buf.data(), (size_t)r); // r==0 为 EOF，返回空 bytes
    }
XW_END

XW_FN(fn_read_exact)
    need(argc, 2, "read_exact");
    int fd = (int)toInt(args[0]);
    int64_t n64 = toInt(args[1]);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    if (n64 < 0 || n64 > 512 * 1024 * 1024) fail("ValueError", "非法长度");
    size_t want = (size_t)n64, got = 0;
    std::string buf(want, '\0');
    auto t0 = std::chrono::steady_clock::now();
    while (got < want) {
        int remMs = -1;
        if (timeoutMs >= 0) {
            int64_t el = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0).count();
            remMs = (int)(timeoutMs - el);
            if (remMs <= 0) {
                if (got == 0) return nullptr;
                break;
            }
        }
        int re = waitFdEvents(fd, POLLIN, remMs);
        if (re == 0) {
            if (got == 0) return nullptr;
            break;
        }
        ssize_t r = ::read(fd, buf.data() + got, want - got);
        if (r < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            failOSError("read_exact");
        }
        if (r == 0) break; // EOF
        got += (size_t)r;
    }
    return retBytes(buf.data(), got);
XW_END

XW_FN(fn_write)
    need(argc, 2, "write");
    int fd = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    ssize_t r;
    do { r = ::write(fd, data.data(), data.size()); } while (r < 0 && errno == EINTR);
    if (r < 0) failOSError("write");
    return retInt((int64_t)r);
XW_END

XW_FN(fn_write_all)
    need(argc, 2, "write_all");
    int fd = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    size_t off = 0;
    auto t0 = std::chrono::steady_clock::now();
    while (off < data.size()) {
        if (timeoutMs >= 0) {
            int64_t el = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0).count();
            if (el >= timeoutMs) return retBool(false);
            int re = waitFdEvents(fd, POLLOUT, (int)(timeoutMs - el));
            if (re == 0) return retBool(false);
        }
        ssize_t r = ::write(fd, data.data() + off, data.size() - off);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            failOSError("write_all");
        }
        off += (size_t)r;
    }
    return retBool(true);
XW_END

XW_FN(fn_fcntl)
    need(argc, 2, "fcntl");
    int fd = (int)toInt(args[0]);
    int cmd = (int)toInt(args[1]);
    int64_t arg = optInt(args, argc, 2, 0);
    int rc = fcntl(fd, cmd, arg);
    if (rc < 0) failOSError("fcntl");
    return retInt(rc);
XW_END

XW_FN(fn_set_nonblock)
    need(argc, 1, "set_nonblock");
    setNonblockFd((int)toInt(args[0]), optBool(args, argc, 1, true));
    return retBool(true);
XW_END

XW_FN(fn_close_on_exec)
    need(argc, 1, "close_on_exec");
    bool v = optBool(args, argc, 1, true);
    int fd = (int)toInt(args[0]);
    if (fcntl(fd, F_SETFD, v ? FD_CLOEXEC : 0) < 0) failOSError("fcntl(F_SETFD)");
    return retBool(true);
XW_END

XW_FN(fn_dup)
    need(argc, 1, "dup");
    int rc = dup((int)toInt(args[0]));
    if (rc < 0) failOSError("dup");
    return retInt(rc);
XW_END

XW_FN(fn_dup2)
    need(argc, 2, "dup2");
    int rc = dup2((int)toInt(args[0]), (int)toInt(args[1]));
    if (rc < 0) failOSError("dup2");
    return retInt(rc);
XW_END

XW_FN(fn_fstat)
    need(argc, 1, "fstat");
    struct stat st{};
    if (fstat((int)toInt(args[0]), &st) != 0) failOSError("fstat");
    DictB d;
    d.setI("size", (int64_t)st.st_size);
    d.setI("mode", (int64_t)st.st_mode);
    d.setI("mtime", (int64_t)st.st_mtime);
    d.setI("ino", (int64_t)st.st_ino);
    d.setI("nlink", (int64_t)st.st_nlink);
    return d.raw();
XW_END

XW_FN(fn_ftruncate)
    need(argc, 2, "ftruncate");
    if (ftruncate((int)toInt(args[0]), (off_t)toInt(args[1])) != 0) failOSError("ftruncate");
    return retBool(true);
XW_END

XW_FN(fn_lseek)
    need(argc, 2, "lseek");
    off_t rc = lseek((int)toInt(args[0]), (off_t)toInt(args[1]), (int)optInt(args, argc, 2, SEEK_SET));
    if (rc < 0) failOSError("lseek");
    return retInt((int64_t)rc);
XW_END

XW_FN(fn_flock)
    need(argc, 2, "flock");
    int fd = (int)toInt(args[0]);
    int op = (int)toInt(args[1]);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    if (timeoutMs < 0) {
        int rc;
        do { rc = flock(fd, op); } while (rc < 0 && errno == EINTR);
        if (rc != 0) failOSError("flock");
        return retBool(true);
    }
    if (flock(fd, op | LOCK_NB) == 0) return retBool(true);
    auto t0 = std::chrono::steady_clock::now();
    while (errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR) {
        int64_t el = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - t0).count();
        if (el >= timeoutMs) return retBool(false);
        int64_t rem = timeoutMs - el;
        usleep((useconds_t)(rem > 20 ? 20000 : rem * 1000 + 500));
        if (flock(fd, op | LOCK_NB) == 0) return retBool(true);
    }
    failOSError("flock");
XW_END

XW_FN(fn_fionread)
    need(argc, 1, "fionread");
    int avail = 0;
    if (ioctl((int)toInt(args[0]), FIONREAD, &avail) < 0) failOSError("ioctl(FIONREAD)");
    return retInt(avail);
XW_END

// ---------------- 匿名管道 ----------------
XW_FN(fn_pipe)
    int flags = (int)optInt(args, argc, 0, 0);
    int fds[2];
#ifdef O_CLOEXEC
    if (pipe2(fds, flags) != 0) failOSError("pipe2");
#else
    (void)flags;
    if (pipe(fds) != 0) failOSError("pipe");
#endif
    ListB l;
    l.addI(fds[0]); l.addI(fds[1]);
    return l.raw();
XW_END

// ---------------- 命名管道 FIFO ----------------
XW_FN(fn_mkfifo)
    need(argc, 1, "mkfifo");
    std::string path = toStr(args[0]);
    int mode = (int)optInt(args, argc, 1, 0600);
    if (mkfifo(path.c_str(), (mode_t)mode) != 0) failOSError("mkfifo " + path);
    return retBool(true);
XW_END

XW_FN(fn_fifo_open)
    need(argc, 1, "fifo_open");
    std::string path = toStr(args[0]);
    int fl;
    if (argc >= 2 && xw_is_string(args[1])) {
        std::string m = toStr(args[1]);
        if (m.find("rw") != std::string::npos || m.find("r+") != std::string::npos) fl = O_RDWR;
        else if (m.find('w') != std::string::npos) fl = O_WRONLY;
        else fl = O_RDONLY;
        if (m.find('a') != std::string::npos) fl |= O_APPEND;
    } else {
        fl = (int)optInt(args, argc, 1, O_RDONLY);
    }
    bool nonblock = optBool(args, argc, 2, false);
    int timeoutMs = (int)optInt(args, argc, 3, -1);
    int openFl = fl | O_CLOEXEC;
    if (nonblock || timeoutMs >= 0) openFl |= O_NONBLOCK;

    auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        int fd = ::open(path.c_str(), openFl, 0600);
        if (fd >= 0) {
            if (!nonblock) setNonblockFd(fd, false);
            return retInt(fd);
        }
        int e = errno;
        // O_WRONLY|O_NONBLOCK 无读端时返回 ENXIO；超时窗口内重试以解耦两端启动顺序
        if ((e == ENXIO || e == EINTR) && timeoutMs >= 0) {
            int64_t el = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0).count();
            if (el >= timeoutMs) fail("OSError", "fifo_open 超时: " + path + " (errno=" + std::to_string(e) + ")");
            usleep(10000);
            continue;
        }
        failOSError("fifo_open " + path, e);
    }
XW_END

XW_FN(fn_unlink)
    need(argc, 1, "unlink");
    int rc = ::unlink(toStr(args[0]).c_str());
    if (rc != 0) {
        if (errno == ENOENT && optBool(args, argc, 1, false)) return retBool(false);
        failOSError("unlink");
    }
    return retBool(true);
XW_END

// ---------------- poll / epoll ----------------
XW_FN(fn_poll)
    need(argc, 1, "poll");
    XwVal* lv = args[0];
    if (!isList(lv)) fail("TypeError", "poll 第一个参数应为 fd 或 [fd, events] 列表");
    bool isL = typeIs(lv, "list");
    int n = isL ? xw_list_len(lv) : xw_tuple_len(lv);
    std::vector<struct pollfd> pfds((size_t)n);
    for (int i = 0; i < n; i++) {
        XwVal* it = isL ? xw_list_get(lv, i) : xw_tuple_get(lv, i);
        if (it && isList(it)) {
            bool subL = typeIs(it, "list");
            XwVal* a = subL ? xw_list_get(it, 0) : xw_tuple_get(it, 0);
            XwVal* b = subL ? xw_list_get(it, 1) : xw_tuple_get(it, 1);
            pfds[i].fd = (int)toInt(a);
            pfds[i].events = (short)(b ? toInt(b) : POLLIN);
            if (a) xw_value_release(a);
            if (b) xw_value_release(b);
        } else {
            pfds[i].fd = (int)toInt(it);
            pfds[i].events = POLLIN | POLLOUT;
        }
        if (it) xw_value_release(it);
    }
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    int rc = poll(pfds.data(), (nfds_t)n, timeoutMs);
    if (rc < 0) {
        if (errno == EINTR) return ListB().raw();
        failOSError("poll");
    }
    ListB out;
    for (int i = 0; i < n; i++) {
        if (pfds[i].revents != 0) {
            ListB row;
            row.addI(pfds[i].fd);
            row.addI(pfds[i].revents);
            out.add(row.raw());
        }
    }
    return out.raw();
XW_END

XW_FN(fn_epoll_create)
    int fd = epoll_create1(EPOLL_CLOEXEC);
    if (fd < 0) failOSError("epoll_create1");
    return retInt(fd);
XW_END

XW_FN(fn_epoll_ctl)
    need(argc, 3, "epoll_ctl");
    int epfd = (int)toInt(args[0]);
    int op = (int)toInt(args[1]);
    int fd = (int)toInt(args[2]);
    struct epoll_event ev{};
    ev.events = (uint32_t)optInt(args, argc, 3, EPOLLIN);
    ev.data.fd = fd;
    if (epoll_ctl(epfd, op, fd, op == EPOLL_CTL_DEL ? nullptr : &ev) != 0) failOSError("epoll_ctl");
    return retBool(true);
XW_END

XW_FN(fn_epoll_wait)
    need(argc, 1, "epoll_wait");
    int epfd = (int)toInt(args[0]);
    int maxev = (int)optInt(args, argc, 1, 64);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    if (maxev <= 0) maxev = 64;
    if (maxev > 65536) maxev = 65536;
    std::vector<struct epoll_event> evs((size_t)maxev);
    int rc;
    do { rc = epoll_wait(epfd, evs.data(), maxev, timeoutMs); } while (rc < 0 && errno == EINTR && optBool(args, argc, 3, true));
    if (rc < 0) failOSError("epoll_wait");
    ListB out;
    for (int i = 0; i < rc; i++) {
        ListB row;
        row.addI(evs[i].data.fd);
        row.addI((int64_t)evs[i].events);
        out.add(row.raw());
    }
    return out.raw();
XW_END

#ifndef __ANDROID__
// ---------------- POSIX 消息队列 ----------------
XW_FN(fn_mq_open)
    need(argc, 1, "mq_open");
    std::string name = posixObjName(toStr(args[0]));
    int oflags;
    bool isStr = argc >= 2 && xw_is_string(args[1]);
    if (isStr) {
        std::string s = toStr(args[1]);
        if (s.find("rw") != std::string::npos || s.find('+') != std::string::npos) oflags = O_RDWR;
        else if (s.find('w') != std::string::npos) oflags = O_WRONLY;
        else oflags = O_RDONLY;
        if (s.find('c') != std::string::npos || s.find("creat") != std::string::npos) oflags |= O_CREAT;
        if (s.find('e') != std::string::npos || s.find("excl") != std::string::npos) oflags |= (O_CREAT | O_EXCL);
        if (s.find('n') != std::string::npos) oflags |= O_NONBLOCK;
    } else {
        oflags = (int)optInt(args, argc, 1, O_RDWR | O_CREAT);
    }
    int mode = (int)optInt(args, argc, 2, 0600);
    struct mq_attr attr{};
    attr.mq_maxmsg = (long)optInt(args, argc, 3, 10);
    attr.mq_msgsize = (long)optInt(args, argc, 4, 8192);
    mqd_t mqd;
    if (oflags & O_CREAT) mqd = mq_open(name.c_str(), oflags, (mode_t)mode, &attr);
    else mqd = mq_open(name.c_str(), oflags);
    if (mqd == (mqd_t)-1) failOSError("mq_open " + name);
    return retInt((int64_t)mqd);
XW_END

XW_FN(fn_mq_send)
    need(argc, 2, "mq_send");
    mqd_t mqd = (mqd_t)toInt(args[0]);
    std::string msg = toBytes(args[1]);
    unsigned prio = (unsigned)optInt(args, argc, 2, 0);
    int timeoutMs = (int)optInt(args, argc, 3, -1);
    int rc;
    if (timeoutMs >= 0) {
        struct timespec ts = absDeadline(timeoutMs);
        do { rc = mq_timedsend(mqd, msg.data(), msg.size(), prio, &ts); } while (rc != 0 && errno == EINTR);
        if (rc != 0) {
            if (errno == ETIMEDOUT || errno == EAGAIN) return retBool(false);
            failOSError("mq_timedsend");
        }
    } else {
        do { rc = mq_send(mqd, msg.data(), msg.size(), prio); } while (rc != 0 && errno == EINTR);
        if (rc != 0) failOSError("mq_send");
    }
    return retBool(true);
XW_END

XW_FN(fn_mq_receive)
    need(argc, 1, "mq_receive");
    mqd_t mqd = (mqd_t)toInt(args[0]);
    long msize = (long)optInt(args, argc, 1, 0);
    if (msize <= 0) {
        struct mq_attr a{};
        if (mq_getattr(mqd, &a) != 0) failOSError("mq_getattr");
        msize = a.mq_msgsize;
    }
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    std::string buf((size_t)msize, '\0');
    unsigned prio = 0;
    ssize_t r;
    if (timeoutMs >= 0) {
        struct timespec ts = absDeadline(timeoutMs);
        do { r = mq_timedreceive(mqd, buf.data(), buf.size(), &prio, &ts); } while (r < 0 && errno == EINTR);
        if (r < 0) {
            if (errno == ETIMEDOUT || errno == EAGAIN) return nullptr;
            failOSError("mq_timedreceive");
        }
    } else {
        do { r = mq_receive(mqd, buf.data(), buf.size(), &prio); } while (r < 0 && errno == EINTR);
        if (r < 0) failOSError("mq_receive");
    }
    ListB out;
    out.addBytes(buf.data(), (size_t)r);
    out.addI(prio);
    return out.raw();
XW_END

XW_FN(fn_mq_close)
    need(argc, 1, "mq_close");
    return retBool(mq_close((mqd_t)toInt(args[0])) == 0);
XW_END

XW_FN(fn_mq_unlink)
    need(argc, 1, "mq_unlink");
    std::string name = posixObjName(toStr(args[0]));
    int rc = mq_unlink(name.c_str());
    if (rc != 0) failOSError("mq_unlink " + name);
    return retBool(true);
XW_END

XW_FN(fn_mq_getattr)
    need(argc, 1, "mq_getattr");
    struct mq_attr a{};
    if (mq_getattr((mqd_t)toInt(args[0]), &a) != 0) failOSError("mq_getattr");
    DictB d;
    d.setI("flags", a.mq_flags); d.setI("maxmsg", a.mq_maxmsg);
    d.setI("msgsize", a.mq_msgsize); d.setI("curmsgs", a.mq_curmsgs);
    return d.raw();
XW_END

XW_FN(fn_mq_notify)
    need(argc, 2, "mq_notify");
    struct sigevent se{};
    se.sigev_notify = SIGEV_SIGNAL;
    se.sigev_signo = (int)toInt(args[1]);
    int rc = mq_notify((mqd_t)toInt(args[0]), &se);
    if (rc != 0) failOSError("mq_notify");
    return retBool(true);
XW_END

#else
XW_FN(fn_mq_open)
    fail("OSError", "mq_open: Android/bionic 不支持 POSIX mqueue");
XW_END
XW_FN(fn_mq_send)
    fail("OSError", "mq_send: Android/bionic 不支持 POSIX mqueue");
XW_END
XW_FN(fn_mq_receive)
    fail("OSError", "mq_receive: Android/bionic 不支持 POSIX mqueue");
XW_END
XW_FN(fn_mq_close)
    fail("OSError", "mq_close: Android/bionic 不支持 POSIX mqueue");
XW_END
XW_FN(fn_mq_unlink)
    fail("OSError", "mq_unlink: Android/bionic 不支持 POSIX mqueue");
XW_END
XW_FN(fn_mq_getattr)
    fail("OSError", "mq_getattr: Android/bionic 不支持 POSIX mqueue");
XW_END
XW_FN(fn_mq_notify)
    fail("OSError", "mq_notify: Android/bionic 不支持 POSIX mqueue");
XW_END
#endif

// ---------------- SysV 消息队列（Android/bionic 不支持） ----------------
#ifndef __ANDROID__
key_t ipcKey(XwVal* v, int proj = 1) {
    if (xw_is_int(v)) return (key_t)toInt(v);
    std::string s = toStr(v);
    if (s.empty()) fail("ValueError", "key 不能为空");
    bool numeric = s[0] == '-' || s[0] == '+' || (s[0] >= '0' && s[0] <= '9');
    if (numeric) {
        try { return (key_t)std::stoll(s, nullptr, 0); } catch (...) {}
    }
    key_t k = ftok(s.c_str(), proj);
    if (k == (key_t)-1) failOSError("ftok " + s);
    return k;
}

XW_FN(fn_msgget)
    need(argc, 1, "msgget");
    key_t key = ipcKey(args[0]);
    int flags = (int)optInt(args, argc, 1, IPC_CREAT | 0600);
    int id = msgget(key, flags);
    if (id < 0) failOSError("msgget");
    return retInt(id);
XW_END

XW_FN(fn_msgsnd)
    need(argc, 2, "msgsnd");
    int msqid = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    int64_t mtype = optInt(args, argc, 2, 1);
    if (mtype <= 0) fail("ValueError", "消息类型 mtype 必须为正整数");
    int flags = (int)optInt(args, argc, 3, 0);
    std::string buf(sizeof(long) + data.size(), '\0');
    long mt = (long)mtype;
    std::memcpy(buf.data(), &mt, sizeof(long));
    if (data.size()) std::memcpy(buf.data() + sizeof(long), data.data(), data.size());
    int rc;
    do { rc = msgsnd(msqid, buf.data(), data.size(), flags); } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        if (errno == EAGAIN) return retBool(false);
        failOSError("msgsnd");
    }
    return retBool(true);
XW_END

XW_FN(fn_msgrcv)
    need(argc, 1, "msgrcv");
    int msqid = (int)toInt(args[0]);
    size_t maxb = (size_t)optInt(args, argc, 1, 65536);
    int64_t mtype = optInt(args, argc, 2, 0);
    int flags = (int)optInt(args, argc, 3, 0);
    std::string buf(sizeof(long) + maxb, '\0');
    ssize_t r;
    do { r = msgrcv(msqid, buf.data(), maxb, (long)mtype, flags); } while (r < 0 && errno == EINTR);
    if (r < 0) {
        if (errno == ENOMSG || errno == EAGAIN) return nullptr;
        failOSError("msgrcv");
    }
    long mt = 0;
    std::memcpy(&mt, buf.data(), sizeof(long));
    ListB out;
    out.addI(mt);
    out.addBytes(buf.data() + sizeof(long), (size_t)r);
    return out.raw();
XW_END

XW_FN(fn_msgctl)
    need(argc, 2, "msgctl");
    int rc = msgctl((int)toInt(args[0]), (int)toInt(args[1]), nullptr);
    if (rc != 0) failOSError("msgctl");
    return retBool(true);
XW_END

XW_FN(fn_msg_stat)
    need(argc, 1, "msg_stat");
    struct msqid_ds ds{};
    if (msgctl((int)toInt(args[0]), IPC_STAT, &ds) != 0) failOSError("msgctl(IPC_STAT)");
    DictB d;
    d.setI("qnum", (int64_t)ds.msg_qnum); d.setI("qbytes", (int64_t)ds.msg_qbytes);
    d.setI("lspid", (int64_t)ds.msg_lspid); d.setI("lrpid", (int64_t)ds.msg_lrpid);
    return d.raw();
XW_END
#else
XW_FN(fn_msgget)
    fail("OSError", "msgget: Android/bionic 不支持 System V 消息队列");
XW_END
XW_FN(fn_msgsnd)
    fail("OSError", "msgsnd: Android/bionic 不支持 System V 消息队列");
XW_END
XW_FN(fn_msgrcv)
    fail("OSError", "msgrcv: Android/bionic 不支持 System V 消息队列");
XW_END
XW_FN(fn_msgctl)
    fail("OSError", "msgctl: Android/bionic 不支持 System V 消息队列");
XW_END
XW_FN(fn_msg_stat)
    fail("OSError", "msg_stat: Android/bionic 不支持 System V 消息队列");
XW_END
#endif

// ---------------- 共享内存（POSIX mmap + SysV shmat 统一句柄） ----------------
struct ShmRegion : HandleBase {
    int fd = -1;
    void* addr = nullptr;
    size_t size = 0;
    bool writeable = true;
    bool sysv = false;

    ~ShmRegion() override {
        if (addr && size) {
#ifndef __ANDROID__
            if (sysv) shmdt(addr);
            else
#endif
                munmap(addr, size);
        }
        if (fd >= 0) ::close(fd);
    }
};

HandleTable g_shmTable;

#ifndef __ANDROID__
XW_FN(fn_shm_create)
    need(argc, 2, "shm_create");
    std::string name = posixObjName(toStr(args[0]));
    int64_t size64 = toInt(args[1]);
    int mode = (int)optInt(args, argc, 2, 0600);
    bool excl = optBool(args, argc, 3, false);
    if (size64 <= 0) fail("ValueError", "shm 大小必须为正数");
    int fl = O_RDWR | O_CREAT | (excl ? O_EXCL : 0) | O_CLOEXEC;
    int fd = shm_open(name.c_str(), fl, (mode_t)mode);
    if (fd < 0) failOSError("shm_open " + name);
    if (ftruncate(fd, (off_t)size64) != 0) { int e = errno; ::close(fd); failOSError("shm ftruncate", e); }
    void* p = mmap(nullptr, (size_t)size64, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { int e = errno; ::close(fd); failOSError("shm mmap", e); }
    auto r = std::make_shared<ShmRegion>();
    r->fd = fd; r->addr = p; r->size = (size_t)size64;
    return retInt(g_shmTable.add(r));
XW_END
#else
XW_FN(fn_shm_create)
    fail("OSError", "shm_create: Android/bionic 无 shm_open");
XW_END
#endif

#ifndef __ANDROID__
XW_FN(fn_shm_attach)
    need(argc, 1, "shm_attach");
    std::string name = posixObjName(toStr(args[0]));
    bool wr = optBool(args, argc, 1, true);
    int64_t reqSize = optInt(args, argc, 2, 0);
    int fd = shm_open(name.c_str(), wr ? O_RDWR : O_RDONLY, 0);
    if (fd < 0) failOSError("shm_open " + name);
    struct stat st{};
    if (fstat(fd, &st) != 0) { ::close(fd); failOSError("shm fstat"); }
    size_t sz = reqSize > 0 ? (size_t)reqSize : (size_t)st.st_size;
    if (sz == 0) { ::close(fd); fail("ValueError", "共享内存当前大小为 0"); }
    void* p = mmap(nullptr, sz, wr ? (PROT_READ | PROT_WRITE) : PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { int e = errno; ::close(fd); failOSError("shm mmap", e); }
    auto r = std::make_shared<ShmRegion>();
    r->fd = fd; r->addr = p; r->size = sz; r->writeable = wr;
    return retInt(g_shmTable.add(r));
XW_END
#else
XW_FN(fn_shm_attach)
    fail("OSError", "shm_attach: Android/bionic 无 shm_open");
XW_END
#endif

XW_FN(fn_shm_map_fd)
    need(argc, 2, "shm_map_fd");
    int fd = (int)toInt(args[0]);
    int64_t sz = toInt(args[1]);
    bool wr = optBool(args, argc, 2, true);
    bool shared = optBool(args, argc, 3, true);
    int64_t offset = optInt(args, argc, 4, 0);
    int dupfd = dup(fd);
    if (dupfd < 0) failOSError("dup");
    void* p = mmap(nullptr, (size_t)sz, wr ? (PROT_READ | PROT_WRITE) : PROT_READ,
                   shared ? MAP_SHARED : MAP_PRIVATE, dupfd, (off_t)offset);
    if (p == MAP_FAILED) { int e = errno; ::close(dupfd); failOSError("mmap"); }
    auto r = std::make_shared<ShmRegion>();
    r->fd = dupfd; r->addr = p; r->size = (size_t)sz; r->writeable = wr;
    return retInt(g_shmTable.add(r));
XW_END

XW_FN(fn_shm_read)
    need(argc, 3, "shm_read");
    auto r = g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm");
    int64_t off = toInt(args[1]);
    int64_t n = toInt(args[2]);
    if (off < 0 || n < 0 || (uint64_t)off + (uint64_t)n > r->size)
        fail("ValueError", "shm_read 越界");
    return retBytes((const char*)r->addr + off, (size_t)n);
XW_END

XW_FN(fn_shm_write)
    need(argc, 3, "shm_write");
    auto r = g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm");
    if (!r->writeable) fail("OSError", "共享内存只读");
    int64_t off = toInt(args[1]);
    std::string data = toBytes(args[2]);
    if (off < 0 || (uint64_t)off + data.size() > r->size)
        fail("ValueError", "shm_write 越界");
    if (!data.empty()) std::memcpy((char*)r->addr + off, data.data(), data.size());
    return retInt((int64_t)data.size());
XW_END

XW_FN(fn_shm_read_i64)
    need(argc, 2, "shm_read_i64");
    auto r = g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm");
    int64_t off = toInt(args[1]);
    if (off < 0 || off + 8 > (int64_t)r->size) fail("ValueError", "shm_read_i64 越界");
    int64_t v = 0;
    std::memcpy(&v, (const char*)r->addr + off, 8);
    return retInt(v);
XW_END

XW_FN(fn_shm_write_i64)
    need(argc, 3, "shm_write_i64");
    auto r = g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm");
    if (!r->writeable) fail("OSError", "共享内存只读，拒绝 shm_write_i64");
    int64_t off = toInt(args[1]);
    int64_t v = toInt(args[2]);
    if (off < 0 || off + 8 > (int64_t)r->size) fail("ValueError", "shm_write_i64 越界");
    std::memcpy((char*)r->addr + off, &v, 8);
    return retBool(true);
XW_END

XW_FN(fn_shm_memset)
    need(argc, 4, "shm_memset");
    auto r = g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm");
    if (!r->writeable) fail("OSError", "共享内存只读，拒绝 shm_memset");
    int64_t off = toInt(args[1]);
    int val = (int)toInt(args[2]) & 0xff;
    int64_t n = toInt(args[3]);
    if (off < 0 || n < 0 || (uint64_t)off + (uint64_t)n > r->size) fail("ValueError", "shm_memset 越界");
    std::memset((char*)r->addr + off, val, (size_t)n);
    return retBool(true);
XW_END

XW_FN(fn_shm_size)
    need(argc, 1, "shm_size");
    return retInt((int64_t)g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm")->size);
XW_END

XW_FN(fn_shm_fd)
    need(argc, 1, "shm_fd");
    return retInt(g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm")->fd);
XW_END

XW_FN(fn_shm_sync)
    need(argc, 1, "shm_sync");
    auto r = g_shmTable.getAs<ShmRegion>(toInt(args[0]), "shm");
    if (r->sysv) return retBool(true);
    return retBool(msync(r->addr, r->size, MS_SYNC) == 0);
XW_END

XW_FN(fn_shm_close)
    need(argc, 1, "shm_close");
    return retBool(g_shmTable.remove(toInt(args[0])));
XW_END

#ifndef __ANDROID__
XW_FN(fn_shm_open_fd)
    need(argc, 1, "shm_open_fd");
    std::string name = posixObjName(toStr(args[0]));
    int fl = (int)optInt(args, argc, 1, O_RDWR);
    int fd = shm_open(name.c_str(), fl, 0600);
    if (fd < 0) failOSError("shm_open " + name);
    return retInt(fd);
XW_END
#else
XW_FN(fn_shm_open_fd)
    fail("OSError", "shm_open_fd: Android/bionic 无 shm_open");
XW_END
#endif

#ifndef __ANDROID__
XW_FN(fn_shm_unlink)
    need(argc, 1, "shm_unlink");
    std::string name = posixObjName(toStr(args[0]));
    int rc = shm_unlink(name.c_str());
    if (rc != 0 && errno != ENOENT) failOSError("shm_unlink " + name);
    return retBool(true);
XW_END
#else
XW_FN(fn_shm_unlink)
    fail("OSError", "shm_unlink: Android/bionic 无 shm_unlink");
XW_END
#endif

// SysV shm（Android/bionic 不支持）
#ifndef __ANDROID__
XW_FN(fn_shmget)
    need(argc, 2, "shmget");
    key_t key = ipcKey(args[0]);
    int size = (int)toInt(args[1]);
    int flags = (int)optInt(args, argc, 2, IPC_CREAT | 0600);
    int id = shmget(key, size, flags);
    if (id < 0) failOSError("shmget");
    return retInt(id);
XW_END

XW_FN(fn_shmat)
    need(argc, 1, "shmat");
    int shmid = (int)toInt(args[0]);
    bool wr = optBool(args, argc, 1, true);
    struct shmid_ds ds{};
    if (shmctl(shmid, IPC_STAT, &ds) != 0) failOSError("shmctl(IPC_STAT)");
    void* p = shmat(shmid, nullptr, wr ? 0 : SHM_RDONLY);
    if (p == (void*)-1) failOSError("shmat");
    auto r = std::make_shared<ShmRegion>();
    r->addr = p; r->size = (size_t)ds.shm_segsz; r->writeable = wr; r->sysv = true;
    return retInt(g_shmTable.add(r));
XW_END

XW_FN(fn_shmctl_rm)
    need(argc, 1, "shmctl_rm");
    if (shmctl((int)toInt(args[0]), IPC_RMID, nullptr) != 0) failOSError("shmctl(IPC_RMID)");
    return retBool(true);
XW_END
#else
XW_FN(fn_shmget)
    fail("OSError", "shmget: Android/bionic 不支持 System V 共享内存");
XW_END
XW_FN(fn_shmat)
    fail("OSError", "shmat: Android/bionic 不支持 System V 共享内存");
XW_END
XW_FN(fn_shmctl_rm)
    fail("OSError", "shmctl_rm: Android/bionic 不支持 System V 共享内存");
XW_END
#endif

// ---------------- 信号量 Semaphore ----------------
struct SemHandle : HandleBase {
    sem_t* sem = SEM_FAILED;
    ~SemHandle() override {
        if (sem && sem != SEM_FAILED) sem_close(sem);
    }
};
HandleTable g_semTable;

XW_FN(fn_sem_open)
    need(argc, 1, "sem_open");
    std::string name = posixObjName(toStr(args[0]));
    int oflags = openFlagsFromArg(argc >= 2 ? args[1] : nullptr, O_CREAT);
    unsigned value = (unsigned)optInt(args, argc, 2, 0);
    int mode = (int)optInt(args, argc, 3, 0600);
    sem_t* s;
    if (oflags & O_CREAT) s = sem_open(name.c_str(), oflags, (mode_t)mode, value);
    else s = sem_open(name.c_str(), oflags);
    if (s == SEM_FAILED) failOSError("sem_open " + name);
    auto h = std::make_shared<SemHandle>();
    h->sem = s;
    return retInt(g_semTable.add(h));
XW_END

XW_FN(fn_sem_wait)
    need(argc, 1, "sem_wait");
    auto h = g_semTable.getAs<SemHandle>(toInt(args[0]), "sem");
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    int rc;
    if (timeoutMs < 0) {
        do { rc = sem_wait(h->sem); } while (rc != 0 && errno == EINTR);
    } else {
        struct timespec ts = absDeadline(timeoutMs);
        do { rc = sem_timedwait(h->sem, &ts); } while (rc != 0 && errno == EINTR);
        if (rc != 0 && errno == ETIMEDOUT) return retBool(false);
    }
    if (rc != 0) failOSError("sem_wait");
    return retBool(true);
XW_END

XW_FN(fn_sem_post)
    need(argc, 1, "sem_post");
    auto h = g_semTable.getAs<SemHandle>(toInt(args[0]), "sem");
    int n = (int)optInt(args, argc, 1, 1);
    if (n < 1) n = 1;
    for (int i = 0; i < n; i++) {
        if (sem_post(h->sem) != 0) failOSError("sem_post");
    }
    return retBool(true);
XW_END

XW_FN(fn_sem_value)
    need(argc, 1, "sem_value");
    auto h = g_semTable.getAs<SemHandle>(toInt(args[0]), "sem");
    int v = 0;
    if (sem_getvalue(h->sem, &v) != 0) failOSError("sem_getvalue");
    return retInt(v);
XW_END

XW_FN(fn_sem_close)
    need(argc, 1, "sem_close");
    return retBool(g_semTable.remove(toInt(args[0])));
XW_END

XW_FN(fn_sem_unlink)
    need(argc, 1, "sem_unlink");
    std::string name = posixObjName(toStr(args[0]));
    int rc = sem_unlink(name.c_str());
    if (rc != 0 && errno != ENOENT) failOSError("sem_unlink " + name);
    return retBool(true);
XW_END

// SysV sem（Android/bionic 不支持 System V 信号量）
#ifndef __ANDROID__
XW_FN(fn_semget)
    need(argc, 2, "semget");
    key_t key = ipcKey(args[0]);
    int nsems = (int)toInt(args[1]);
    int flags = (int)optInt(args, argc, 2, IPC_CREAT | 0600);
    int id = semget(key, nsems, flags);
    if (id < 0) failOSError("semget");
    return retInt(id);
XW_END

XW_FN(fn_semop)
    need(argc, 2, "semop");
    int semid = (int)toInt(args[0]);
    XwVal* lv = args[1];
    if (!isList(lv)) fail("TypeError", "semop ops 应为 [[semnum, op, flag], ...]");
    int n = typeIs(lv, "list") ? xw_list_len(lv) : xw_tuple_len(lv);
    std::vector<struct sembuf> ops((size_t)n);
    for (int i = 0; i < n; i++) {
        XwVal* row = typeIs(lv, "list") ? xw_list_get(lv, i) : xw_tuple_get(lv, i);
        bool rl = typeIs(row, "list");
        int rn = rl ? xw_list_len(row) : xw_tuple_len(row);
        auto cell = [&](int k) -> int64_t {
            XwVal* c = rl ? xw_list_get(row, k) : xw_tuple_get(row, k);
            int64_t v = c ? toInt(c) : 0;
            if (c) xw_value_release(c);
            return v;
        };
        if (rn < 2) fail("ValueError", "semop 每项需 [semnum, op[, flag]]");
        ops[i].sem_num = (unsigned short)cell(0);
        ops[i].sem_op = (short)cell(1);
        ops[i].sem_flg = (short)(rn >= 3 ? cell(2) : 0);
        if (row) xw_value_release(row);
    }
    int rc;
    do { rc = semop(semid, ops.data(), (size_t)n); } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        if (errno == EAGAIN) return retBool(false);
        failOSError("semop");
    }
    return retBool(true);
XW_END

XW_FN(fn_semctl_val)
    need(argc, 2, "semctl_getval");
    union semun u{}; u.val = 0;
    int rc = semctl((int)toInt(args[0]), (int)toInt(args[1]), GETVAL, u);
    if (rc < 0) failOSError("semctl(GETVAL)");
    return retInt(rc);
XW_END

XW_FN(fn_semctl_setval)
    need(argc, 3, "semctl_setval");
    union semun u{}; u.val = (int)toInt(args[2]);
    if (semctl((int)toInt(args[0]), (int)toInt(args[1]), SETVAL, u) != 0) failOSError("semctl(SETVAL)");
    return retBool(true);
XW_END

XW_FN(fn_semctl_cmd)
    need(argc, 3, "semctl_cmd");
    int cmd = (int)toInt(args[2]);
    union semun u{};
    int rc = semctl((int)toInt(args[0]), (int)toInt(args[1]), cmd, u);
    if (rc < 0) failOSError("semctl");
    return retInt(rc);
XW_END
#else
XW_FN(fn_semget)
    fail("OSError", "semget: Android/bionic 不支持 System V 信号量");
XW_END
XW_FN(fn_semop)
    fail("OSError", "semop: Android/bionic 不支持 System V 信号量");
XW_END
XW_FN(fn_semctl_val)
    fail("OSError", "semctl_getval: Android/bionic 不支持 System V 信号量");
XW_END
XW_FN(fn_semctl_setval)
    fail("OSError", "semctl_setval: Android/bionic 不支持 System V 信号量");
XW_END
XW_FN(fn_semctl_cmd)
    fail("OSError", "semctl_cmd: Android/bionic 不支持 System V 信号量");
XW_END
#endif

// ---------------- 信号 ----------------
volatile sig_atomic_t g_sigCounts[NSIG];

void safeSignalHandler(int sig) {
    if (sig > 0 && sig < NSIG) __sync_fetch_and_add(&g_sigCounts[sig], 1);
}

void installCounterHandler(int sig) {
    struct sigaction sa{};
    sa.sa_handler = safeSignalHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction(sig, &sa, nullptr) != 0) failOSError("sigaction");
}

XW_FN(fn_getpid)
    return retInt((int64_t)getpid());
XW_END
XW_FN(fn_getppid)
    return retInt((int64_t)getppid());
XW_END

XW_FN(fn_kill)
    need(argc, 2, "kill");
    if (kill((pid_t)toInt(args[0]), (int)toInt(args[1])) != 0) failOSError("kill");
    return retBool(true);
XW_END

XW_FN(fn_sigqueue)
    need(argc, 3, "sigqueue");
    union sigval sv{};
    sv.sival_int = (int)toInt(args[2]);
    if (sigqueue((pid_t)toInt(args[0]), (int)toInt(args[1]), sv) != 0) failOSError("sigqueue");
    return retBool(true);
XW_END

XW_FN(fn_sigprocmask)
    need(argc, 2, "sigprocmask");
    int how;
    if (xw_is_string(args[0])) {
        std::string h = toStr(args[0]);
        how = (h == "block") ? SIG_BLOCK : (h == "unblock") ? SIG_UNBLOCK : SIG_SETMASK;
    } else {
        how = (int)toInt(args[0]);
    }
    sigset_t set = sigsetFromList(args[1]);
    sigset_t old;
    if (sigprocmask(how, &set, &old) != 0) failOSError("sigprocmask");
    return sigsetToList(old).raw();
XW_END

XW_FN(fn_sigpending)
    sigset_t set;
    if (sigpending(&set) != 0) failOSError("sigpending");
    return sigsetToList(set).raw();
XW_END

XW_FN(fn_sigwait)
    need(argc, 1, "sigwait");
    sigset_t set = sigsetFromList(args[0]);
    sigset_t old;
    if (pthread_sigmask(SIG_BLOCK, &set, &old) != 0) failOSError("pthread_sigmask");
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        struct timespec ts{};
        struct timespec* tsp = nullptr;
        if (timeoutMs >= 0) {
            int64_t el = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0).count();
            int64_t rem = (int64_t)timeoutMs - el;
            if (rem <= 0) {
                pthread_sigmask(SIG_SETMASK, &old, nullptr);
                return nullptr;
            }
            ts.tv_sec = rem / 1000;
            ts.tv_nsec = (long)(rem % 1000) * 1000000L;
            tsp = &ts;
        }
        siginfo_t si{};
        int s = sigtimedwait(&set, &si, tsp);
        if (s < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) {
                pthread_sigmask(SIG_SETMASK, &old, nullptr);
                return nullptr;
            }
            pthread_sigmask(SIG_SETMASK, &old, nullptr);
            failOSError("sigtimedwait");
        }
        DictB d;
        d.setI("sig", s);
        d.setI("pid", (int64_t)si.si_pid);
        d.setI("uid", (int64_t)si.si_uid);
        d.setI("code", (int64_t)si.si_code);
        d.setI("value", (int64_t)si.si_value.sival_int);
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
        return d.raw();
    }
XW_END

XW_FN(fn_alarm)
    need(argc, 1, "alarm");
    unsigned prev = alarm((unsigned)toInt(args[0]));
    return retInt(prev);
XW_END

XW_FN(fn_signal_ignore)
    need(argc, 1, "signal_ignore");
    struct sigaction sa{};
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    if (sigaction((int)toInt(args[0]), &sa, nullptr) != 0) failOSError("sigaction");
    return retBool(true);
XW_END

XW_FN(fn_signal_default)
    need(argc, 1, "signal_default");
    int sig = (int)toInt(args[0]);
    struct sigaction sa{};
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    if (sigaction(sig, &sa, nullptr) != 0) failOSError("sigaction");
    return retBool(true);
XW_END

XW_FN(fn_signal_set_handler)
    need(argc, 1, "signal_set_handler");
    installCounterHandler((int)toInt(args[0]));
    return retBool(true);
XW_END

XW_FN(fn_on_signal)
    // on_signal(sig[, cb])：安装异步信号安全计数 handler；
    // 若同时传入回调 cb，则立即进入循环消费并回调（timeout_ms 后返回），
    // 也可后续由 signal_dispatch(cb) 手动分发（回调仅在当次调用内借用，跨调用零悬空指针）。
    need(argc, 1, "on_signal");
    int sig = (int)toInt(args[0]);
    installCounterHandler(sig);
    if (argc >= 2 && xw_is_callable(args[1])) {
        int timeoutMs = (int)optInt(args, argc, 2, 1000);
        auto t0 = std::chrono::steady_clock::now();
        int handled = 0;
        while (timeoutMs < 0 ||
               std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0).count() < timeoutMs) {
            sig_atomic_t n = __atomic_exchange_n(&g_sigCounts[sig], 0, __ATOMIC_SEQ_CST);
            for (int i = 0; i < (int)n; i++) {
                XwVal* argv[1] = { xw_value_int(sig) };
                const char* err = nullptr;
                XwVal* r = xw_call(vm, args[1], argv, 1, &err);
                xw_value_release(argv[0]);
                if (r) xw_value_release(r);
                if (!r && err && *err) fail("RuntimeError", std::string("signal 回调异常: ") + err);
                handled++;
            }
            if (handled > 0 && n == 0) break;
            usleep(5000);
        }
        return retInt(handled);
    }
    return retBool(true);
XW_END

XW_FN(fn_signal_pending)
    ListB out;
    for (int s = 1; s < NSIG; s++) {
        if (__sync_add_and_fetch(&g_sigCounts[s], 0) > 0) out.addI(s);
    }
    return out.raw();
XW_END

XW_FN(fn_signal_dispatch)
    // signal_dispatch(cb[, max_per_sig])：在当前调用内借用 cb 分发所有已计数信号
    need(argc, 1, "signal_dispatch");
    if (!xw_is_callable(args[0])) fail("TypeError", "signal_dispatch 参数必须可调用");
    XwVal* cb = args[0]; // 仅本次调用期间借用，不释放、不跨调用保存
    int maxPerSig = (int)optInt(args, argc, 1, 16);
    int called = 0;
    for (int s = 1; s < NSIG; s++) {
        sig_atomic_t n = __atomic_exchange_n(&g_sigCounts[s], 0, __ATOMIC_SEQ_CST);
        if (n <= 0) continue;
        int times = (int)n < maxPerSig ? (int)n : maxPerSig;
        int done = 0;
        std::string callErr;
        for (int i = 0; i < times; i++) {
            XwVal* argv[1] = { xw_value_int(s) };
            const char* err = nullptr;
            XwVal* r = xw_call(vm, cb, argv, 1, &err);
            xw_value_release(argv[0]);
            if (r) xw_value_release(r);
            done++;
            if (!r && err && *err) { callErr = err; break; }
            called++;
        }
        if (done < (int)n) __sync_add_and_fetch(&g_sigCounts[s], n - done);
        if (!callErr.empty()) fail("RuntimeError", "signal 回调异常: " + callErr);
    }
    return retInt(called);
XW_END

// ---------------- Unix domain socket（套接字文件） ----------------
bool fillUnixAddr(const std::string& raw, struct sockaddr_un& sa, socklen_t& len) {
    std::memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    if (!raw.empty() && raw[0] == '@') {
        std::string n = raw.substr(1);
        if (n.size() > sizeof(sa.sun_path) - 1) fail("ValueError", "abstract unix socket 名过长");
        sa.sun_path[0] = '\0';
        std::memcpy(sa.sun_path + 1, n.data(), n.size());
        len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n.size());
        return true;
    }
    if (raw.size() >= sizeof(sa.sun_path)) fail("ValueError", "unix socket 路径过长(>=108): " + raw);
    std::memcpy(sa.sun_path, raw.data(), raw.size());
    len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + raw.size() + 1);
    return false;
}

std::string unixAddrStr(const struct sockaddr_un& sa, socklen_t len) {
    socklen_t base = (socklen_t)offsetof(struct sockaddr_un, sun_path);
    if (len <= base) return "";
    size_t n = (size_t)(len - base);
    if (sa.sun_path[0] == '\0') {
        size_t sl = strnlen(sa.sun_path + 1, n - 1);
        return "@" + std::string(sa.sun_path + 1, sl);
    }
    size_t sl = strnlen(sa.sun_path, n);
    return std::string(sa.sun_path, sl);
}

XW_FN(fn_unix_socket)
    int type = (int)optInt(args, argc, 0, SOCK_STREAM);
    bool nonblock = optBool(args, argc, 1, false);
    int fd = socket(AF_UNIX, type | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0), 0);
    if (fd < 0) failOSError("socket(AF_UNIX)");
    return retInt(fd);
XW_END

XW_FN(fn_unix_pair)
    int type = (int)optInt(args, argc, 0, SOCK_STREAM);
    bool nonblock = optBool(args, argc, 1, false);
    int sv[2];
    if (socketpair(AF_UNIX, type | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0), 0, sv) != 0)
        failOSError("socketpair");
    ListB l; l.addI(sv[0]); l.addI(sv[1]);
    return l.raw();
XW_END

XW_FN(fn_unix_bind)
    need(argc, 2, "unix_bind");
    struct sockaddr_un sa{}; socklen_t len = 0;
    fillUnixAddr(toStr(args[1]), sa, len);
    if (bind((int)toInt(args[0]), (struct sockaddr*)&sa, len) != 0) failOSError("unix_bind");
    return retBool(true);
XW_END

XW_FN(fn_unix_listen)
    need(argc, 1, "unix_listen");
    int backlog = (int)optInt(args, argc, 1, 128);
    if (listen((int)toInt(args[0]), backlog) != 0) failOSError("unix_listen");
    return retBool(true);
XW_END

XW_FN(fn_unix_connect)
    need(argc, 2, "unix_connect");
    int fd = (int)toInt(args[0]);
    struct sockaddr_un sa{}; socklen_t len = 0;
    fillUnixAddr(toStr(args[1]), sa, len);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    if (timeoutMs < 0) {
        int rc;
        do { rc = connect(fd, (struct sockaddr*)&sa, len); } while (rc < 0 && errno == EINTR);
        if (rc < 0) failOSError("unix_connect");
        return retBool(true);
    }
    setNonblockFd(fd, true);
    int rc = connect(fd, (struct sockaddr*)&sa, len);
    if (rc < 0 && errno != EINPROGRESS && errno != EAGAIN) {
        failOSError("unix_connect");
    }
    if (rc != 0) {
        int re = waitFdEvents(fd, POLLOUT, timeoutMs);
        if (re == 0) { setNonblockFd(fd, false); fail("OSError", "unix_connect 超时"); }
        int err = 0; socklen_t el = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0) err = errno;
        if (err != 0) failOSError("unix_connect", err);
    }
    setNonblockFd(fd, false);
    return retBool(true);
XW_END

XW_FN(fn_unix_accept)
    need(argc, 1, "unix_accept");
    int fd = (int)toInt(args[0]);
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    if (timeoutMs >= 0) {
        int re = waitFdEvents(fd, POLLIN, timeoutMs);
        if (re == 0) return nullptr;
    }
    int c;
    do { c = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC); } while (c < 0 && errno == EINTR);
    if (c < 0) failOSError("unix_accept");
    return retInt(c);
XW_END

XW_FN(fn_unix_sockname)
    need(argc, 1, "unix_sockname");
    struct sockaddr_un sa{}; socklen_t len = sizeof(sa);
    if (getsockname((int)toInt(args[0]), (struct sockaddr*)&sa, &len) != 0) failOSError("getsockname");
    return retStr(unixAddrStr(sa, len));
XW_END

XW_FN(fn_unix_peername)
    need(argc, 1, "unix_peername");
    struct sockaddr_un sa{}; socklen_t len = sizeof(sa);
    if (getpeername((int)toInt(args[0]), (struct sockaddr*)&sa, &len) != 0) failOSError("getpeername");
    return retStr(unixAddrStr(sa, len));
XW_END

XW_FN(fn_send)
    need(argc, 2, "send");
    int fd = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    int flags = (int)optInt(args, argc, 2, MSG_NOSIGNAL);
    ssize_t r = ::send(fd, data.data(), data.size(), flags);
    if (r < 0) failOSError("send");
    return retInt((int64_t)r);
XW_END

XW_FN(fn_recv)
    need(argc, 2, "recv");
    int fd = (int)toInt(args[0]);
    int64_t n64 = toInt(args[1]);
    if (n64 <= 0) return retBytes(nullptr, 0);
    if (n64 > 128 * 1024 * 1024) fail("ValueError", "单次 recv 过大");
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    int flags = (int)optInt(args, argc, 3, 0);
    if (timeoutMs >= 0) {
        int re = waitFdEvents(fd, POLLIN, timeoutMs);
        if (re == 0) return nullptr;
    }
    std::string buf((size_t)n64, '\0');
    ssize_t r;
    do { r = ::recv(fd, buf.data(), buf.size(), flags | MSG_DONTWAIT); } while (r < 0 && errno == EINTR);
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // 兜底一次短轮询后阻塞读，防就绪假象
            if (timeoutMs < 0) do { r = ::recv(fd, buf.data(), buf.size(), flags); } while (r < 0 && errno == EINTR);
            else return nullptr;
        }
        if (r < 0) failOSError("recv");
    }
    return retBytes(buf.data(), (size_t)r);
XW_END

XW_FN(fn_sendto_unix)
    need(argc, 3, "sendto_unix");
    int fd = (int)toInt(args[0]);
    std::string data = toBytes(args[1]);
    struct sockaddr_un sa{}; socklen_t len = 0;
    fillUnixAddr(toStr(args[2]), sa, len);
    ssize_t r = ::sendto(fd, data.data(), data.size(), MSG_NOSIGNAL, (struct sockaddr*)&sa, len);
    if (r < 0) failOSError("sendto(AF_UNIX)");
    return retInt((int64_t)r);
XW_END

XW_FN(fn_recvfrom_unix)
    need(argc, 2, "recvfrom_unix");
    int fd = (int)toInt(args[0]);
    int64_t n64 = toInt(args[1]);
    int timeoutMs = (int)optInt(args, argc, 2, -1);
    if (timeoutMs >= 0) {
        int re = waitFdEvents(fd, POLLIN, timeoutMs);
        if (re == 0) return nullptr;
    }
    std::string buf((size_t)n64, '\0');
    struct sockaddr_un sa{}; socklen_t len = sizeof(sa);
    ssize_t r = ::recvfrom(fd, buf.data(), buf.size(), MSG_DONTWAIT, (struct sockaddr*)&sa, &len);
    if (r < 0) {
        if (errno == EAGAIN) return nullptr;
        failOSError("recvfrom(AF_UNIX)");
    }
    ListB out;
    out.addBytes(buf.data(), (size_t)r);
    out.addS(unixAddrStr(sa, len));
    return out.raw();
XW_END

XW_FN(fn_unix_send_fd)
    need(argc, 2, "unix_send_fd");
    int sock = (int)toInt(args[0]);
    int passfd = (int)toInt(args[1]);
    std::string payload = argc >= 3 ? toBytes(args[2]) : std::string("F");
    if (payload.empty()) payload = "F";
    char ctrl[CMSG_SPACE(sizeof(int))];
    std::memset(ctrl, 0, sizeof(ctrl));
    struct iovec iov{};
    iov.iov_base = const_cast<char*>(payload.data());
    iov.iov_len = payload.size();
    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof(ctrl);
    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cmsg), &passfd, sizeof(int));
    ssize_t r = sendmsg(sock, &msg, MSG_NOSIGNAL);
    if (r < 0) failOSError("unix_send_fd sendmsg");
    return retInt((int64_t)r);
XW_END

XW_FN(fn_unix_recv_fd)
    need(argc, 1, "unix_recv_fd");
    int sock = (int)toInt(args[0]);
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    if (timeoutMs >= 0) {
        int re = waitFdEvents(sock, POLLIN, timeoutMs);
        if (re == 0) return nullptr;
    }
    char data[65536];
    char ctrl[1024];
    struct iovec iov{};
    iov.iov_base = data; iov.iov_len = sizeof(data);
    struct msghdr msg{};
    msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = ctrl; msg.msg_controllen = sizeof(ctrl);
    ssize_t r = recvmsg(sock, &msg, 0);
    if (r < 0) failOSError("unix_recv_fd recvmsg");
    int gotFd = -1;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            std::memcpy(&gotFd, CMSG_DATA(c), sizeof(int));
            break;
        }
    }
    DictB d;
    d.setI("fd", gotFd);
    d.setBytes("data", data, (size_t)r);
    return d.raw();
XW_END

// ---------------- signalfd ----------------
XW_FN(fn_signalfd_create)
    need(argc, 1, "signalfd_create");
    sigset_t set = sigsetFromList(args[0]);
    // 屏蔽信号以防内核默认动作与 signalfd 同时触发
    if (pthread_sigmask(SIG_BLOCK, &set, nullptr) != 0) failOSError("pthread_sigmask");
    int fd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
    if (fd < 0) failOSError("signalfd");
    return retInt(fd);
XW_END

XW_FN(fn_signalfd_read)
    need(argc, 1, "signalfd_read");
    int fd = (int)toInt(args[0]);
    int timeoutMs = (int)optInt(args, argc, 1, -1);
    int re = waitFdEvents(fd, POLLIN, timeoutMs);
    if (re == 0) return nullptr;
    ListB out;
    struct signalfd_siginfo infos[32];
    for (;;) {
        ssize_t r = ::read(fd, infos, sizeof(infos));
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) break;
            failOSError("signalfd read");
        }
        size_t cnt = (size_t)r / sizeof(struct signalfd_siginfo);
        for (size_t i = 0; i < cnt; i++) out.addI((int64_t)infos[i].ssi_signo);
        break;
    }
    return out.raw();
XW_END

XW_FN(fn_version)
    return retStr("0.1.0");
XW_END

// ---------------- 注册表 ----------------
struct Entry { const char* name; XwNativeFn fn; };

XW_FN(fn_pipe_nonblock)
    int fds[2];
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) failOSError("pipe2");
    ListB l; l.addI(fds[0]); l.addI(fds[1]);
    return l.raw();
XW_END

#ifndef __ANDROID__
XW_FN(fn_ftok_key)
    need(argc, 1, "ftok_key");
    return retInt((int64_t)ipcKey(args[0], (int)optInt(args, argc, 1, 1)));
XW_END
#else
XW_FN(fn_ftok_key)
    fail("OSError", "ftok_key: Android/bionic 不支持 System V IPC（ftok）");
XW_END
#endif

const Entry kEntries[] = {
    {"get_const", fn_get_const}, {"version", fn_version},
    {"close", fn_close}, {"read", fn_read}, {"read_exact", fn_read_exact},
    {"write", fn_write}, {"write_all", fn_write_all},
    {"fcntl", fn_fcntl}, {"set_nonblock", fn_set_nonblock}, {"close_on_exec", fn_close_on_exec},
    {"dup", fn_dup}, {"dup2", fn_dup2}, {"fstat", fn_fstat}, {"ftruncate", fn_ftruncate},
    {"lseek", fn_lseek}, {"flock", fn_flock}, {"fionread", fn_fionread},
    {"pipe", fn_pipe}, {"pipe2", fn_pipe}, {"pipe_nonblock", fn_pipe_nonblock},
    {"mkfifo", fn_mkfifo}, {"fifo_open", fn_fifo_open}, {"unlink", fn_unlink},
    {"poll", fn_poll}, {"epoll_create", fn_epoll_create}, {"epoll_ctl", fn_epoll_ctl}, {"epoll_wait", fn_epoll_wait},
    {"mq_open", fn_mq_open}, {"mq_send", fn_mq_send}, {"mq_receive", fn_mq_receive},
    {"mq_close", fn_mq_close}, {"mq_unlink", fn_mq_unlink}, {"mq_getattr", fn_mq_getattr}, {"mq_notify", fn_mq_notify},
    {"msgget", fn_msgget}, {"msgsnd", fn_msgsnd}, {"msgrcv", fn_msgrcv}, {"msgctl", fn_msgctl}, {"msg_stat", fn_msg_stat},
    {"ftok_key", fn_ftok_key},
    {"shm_create", fn_shm_create}, {"shm_attach", fn_shm_attach}, {"shm_map_fd", fn_shm_map_fd},
    {"shm_read", fn_shm_read}, {"shm_write", fn_shm_write},
    {"shm_read_i64", fn_shm_read_i64}, {"shm_write_i64", fn_shm_write_i64},
    {"shm_memset", fn_shm_memset}, {"shm_size", fn_shm_size}, {"shm_fd", fn_shm_fd},
    {"shm_sync", fn_shm_sync}, {"shm_close", fn_shm_close}, {"shm_open_fd", fn_shm_open_fd},
    {"shm_unlink", fn_shm_unlink}, {"shmget", fn_shmget}, {"shmat", fn_shmat}, {"shmctl_rm", fn_shmctl_rm},
    {"sem_open", fn_sem_open}, {"sem_wait", fn_sem_wait}, {"sem_post", fn_sem_post},
    {"sem_value", fn_sem_value}, {"sem_close", fn_sem_close}, {"sem_unlink", fn_sem_unlink},
    {"semget", fn_semget}, {"semop", fn_semop}, {"semctl_getval", fn_semctl_val},
    {"semctl_setval", fn_semctl_setval}, {"semctl_cmd", fn_semctl_cmd},
    {"getpid", fn_getpid}, {"getppid", fn_getppid}, {"kill", fn_kill}, {"sigqueue", fn_sigqueue},
    {"sigprocmask", fn_sigprocmask}, {"sigpending", fn_sigpending}, {"sigwait", fn_sigwait},
    {"alarm", fn_alarm}, {"signal_ignore", fn_signal_ignore}, {"signal_default", fn_signal_default},
    {"signal_set_handler", fn_signal_set_handler}, {"on_signal", fn_on_signal},
    {"signal_pending", fn_signal_pending}, {"signal_dispatch", fn_signal_dispatch},
    {"unix_socket", fn_unix_socket}, {"unix_pair", fn_unix_pair}, {"unix_bind", fn_unix_bind},
    {"unix_listen", fn_unix_listen}, {"unix_connect", fn_unix_connect}, {"unix_accept", fn_unix_accept},
    {"unix_sockname", fn_unix_sockname}, {"unix_peername", fn_unix_peername},
    {"send", fn_send}, {"recv", fn_recv}, {"sendto_unix", fn_sendto_unix}, {"recvfrom_unix", fn_recvfrom_unix},
    {"unix_send_fd", fn_unix_send_fd}, {"unix_recv_fd", fn_unix_recv_fd},
    {"signalfd_create", fn_signalfd_create}, {"signalfd_read", fn_signalfd_read},
};

} // namespace

// 导出原生函数表（供宿主与门面头文件调用）
const std::vector<std::pair<const char*, XwNativeFn>>& fisoNativeEntries() {
    static const std::vector<std::pair<const char*, XwNativeFn>> v = [] {
        std::vector<std::pair<const char*, XwNativeFn>> out;
        for (const auto& e : kEntries) out.emplace_back(e.name, e.fn);
        return out;
    }();
    return v;
}
