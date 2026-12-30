// socket.cpp - x-lang socket 网络原生库（纯 C++17，内嵌静态链接 OpenSSL 提供 TLS）
// 导出面：底层 socket/TCP/UDP/poll/epoll、统一明文/TLS Stream、HTTP/HTTPS、
//         WebSocket（C++ 移植用户 ws.c，支持 ws:// 与 wss://）、SSE、FTP/FTPS、网络接口/定位。
#include "api_proto.hpp"
#include <signal.h>

namespace {

struct Entry { const char* name; LaxNativeFn fn; };

static const Entry kEntries[] = {
    {"get_const", sk::fn_get_const}, {"version", sk::fn_version},
    // 底层 socket / TCP / UDP
    {"socket_create", sk::fn_socket_create}, {"create", sk::fn_socket_create},
    {"bind", sk::fn_bind}, {"listen", sk::fn_listen},
    {"accept", sk::fn_accept}, {"accept_fd", sk::fn_accept_fd},
    {"connect", sk::fn_connect},
    {"send", sk::fn_send}, {"send_all", sk::fn_send_all},
    {"recv", sk::fn_recv}, {"recv_exact", sk::fn_recv_exact}, {"recv_line", sk::fn_recv_line},
    {"sendto", sk::fn_sendto}, {"recvfrom", sk::fn_recvfrom},
    {"udp_socket", sk::fn_udp_socket},
    {"udp_multicast_join", sk::fn_udp_multicast_join}, {"udp_multicast_leave", sk::fn_udp_multicast_leave},
    {"shutdown", sk::fn_shutdown}, {"close", sk::fn_close}, {"socket_pair", sk::fn_socket_pair},
    {"setsockopt", sk::fn_setsockopt}, {"getsockopt", sk::fn_getsockopt},
    {"getsockname", sk::fn_getsockname}, {"getpeername", sk::fn_getpeername},
    {"set_nonblock", sk::fn_set_nonblock}, {"fcntl", sk::fn_fcntl},
    {"poll", sk::fn_poll}, {"epoll_create", sk::fn_epoll_create},
    {"epoll_ctl", sk::fn_epoll_ctl}, {"epoll_wait", sk::fn_epoll_wait},
    {"inet_pton", sk::fn_inet_pton}, {"inet_ntop", sk::fn_inet_ntop}, {"resolve", sk::fn_resolve},
    // TCP 客户/服务封装
    {"tcp_server", sk::fn_tcp_server}, {"tcp_connect", sk::fn_tcp_connect}, {"tcp_serve", sk::fn_tcp_serve},
    {"tcp_send", sk::fn_send_all}, {"tcp_recv", sk::fn_recv},
    {"tcp_recv_line", sk::fn_recv_line}, {"tcp_accept", sk::fn_accept},
    // Stream / TLS
    {"stream_wrap", sk::fn_stream_wrap}, {"tls_ctx_new", sk::fn_tls_ctx_new}, {"tls_ctx_close", sk::fn_tls_ctx_close},
    {"tls_stream_from_fd", sk::fn_tls_stream_from_fd}, {"tls_stream_wrap", sk::fn_tls_stream_wrap},
    {"tcp_connect_stream", sk::fn_tcp_connect_stream},
    {"stream_read", sk::fn_stream_read}, {"stream_read_exact", sk::fn_stream_read_exact},
    {"stream_write", sk::fn_stream_write}, {"stream_read_line", sk::fn_stream_read_line},
    {"stream_fd", sk::fn_stream_fd}, {"stream_is_tls", sk::fn_stream_is_tls}, {"stream_tls_info", sk::fn_stream_tls_info},
    {"stream_shutdown", sk::fn_stream_shutdown}, {"stream_close", sk::fn_stream_close},
    {"stream_detach_fd", sk::fn_stream_detach_fd},
    // HTTP
    {"http_request", sk::fn_http_request}, {"http_parse_request", sk::fn_http_parse_request},
    {"http_response", sk::fn_http_response},
    // 网络定位与网络信息
    {"gethostname", sk::fn_gethostname}, {"getfqdn", sk::fn_getfqdn}, {"local_ip", sk::fn_local_ip},
    {"interfaces", sk::fn_interfaces}, {"default_gateway", sk::fn_default_gateway}, {"arp_table", sk::fn_arp_table},
    {"dns_lookup", sk::fn_dns_lookup}, {"dns_reverse", sk::fn_dns_reverse},
    {"tcp_ping", sk::fn_tcp_ping}, {"public_ip", sk::fn_public_ip}, {"ip_geolocate", sk::fn_ip_geolocate},
    // WebSocket（用户 ws.c 移植 C++ 引擎）
    {"ws_connect", sk::fn_ws_connect}, {"ws_accept", sk::fn_ws_accept}, {"ws_accept_fd", sk::fn_ws_accept_fd},
    {"ws_send", sk::fn_ws_send}, {"ws_send_text", sk::fn_ws_send_text}, {"ws_send_binary", sk::fn_ws_send_binary},
    {"ws_ping", sk::fn_ws_ping}, {"ws_pong", sk::fn_ws_pong},
    {"ws_recv", sk::fn_ws_recv}, {"ws_close", sk::fn_ws_close}, {"ws_disconnect", sk::fn_ws_disconnect},
    {"ws_is_open", sk::fn_ws_is_open}, {"ws_state", sk::fn_ws_state}, {"ws_close_code", sk::fn_ws_close_code},
    {"ws_subprotocol", sk::fn_ws_subprotocol}, {"ws_stats", sk::fn_ws_stats}, {"ws_request_info", sk::fn_ws_request_info},
    {"ws_frame_text", sk::fn_ws_frame_text}, {"ws_frame_ctrl", sk::fn_ws_frame_ctrl},
    {"ws_frame_len", sk::fn_ws_frame_len}, {"ws_close_code_valid", sk::fn_ws_close_code_valid},
    {"ws_accept_key", sk::fn_ws_accept_key}, {"ws_handshake_check", sk::fn_ws_handshake_check},
    // SSE
    {"sse_format", sk::fn_sse_format}, {"sse_parse", sk::fn_sse_parse},
    {"sse_server_headers", sk::fn_sse_server_headers}, {"sse_send", sk::fn_sse_send},
    {"sse_client_connect", sk::fn_sse_client_connect}, {"sse_client_next", sk::fn_sse_client_next},
    {"sse_client_close", sk::fn_sse_client_close},
    // FTP / FTPS
    {"ftp_connect", sk::fn_ftp_connect}, {"ftp_command", sk::fn_ftp_command},
    {"ftp_last_reply", sk::fn_ftp_last_reply}, {"ftp_last_code", sk::fn_ftp_last_code},
    {"ftp_pwd", sk::fn_ftp_pwd}, {"ftp_cwd", sk::fn_ftp_cwd}, {"ftp_cdup", sk::fn_ftp_cdup},
    {"ftp_mkdir", sk::fn_ftp_mkdir}, {"ftp_rmdir", sk::fn_ftp_rmdir}, {"ftp_rename", sk::fn_ftp_rename},
    {"ftp_delete", sk::fn_ftp_delete}, {"ftp_size", sk::fn_ftp_size}, {"ftp_mdtm", sk::fn_ftp_mdtm},
    {"ftp_noop", sk::fn_ftp_noop}, {"ftp_type", sk::fn_ftp_type},
    {"ftp_pasv", sk::fn_ftp_pasv}, {"ftp_port", sk::fn_ftp_port}, {"ftp_pasv_mode", sk::fn_ftp_pasv_mode},
    {"ftp_nlst", sk::fn_ftp_nlst}, {"ftp_list", sk::fn_ftp_list},
    {"ftp_retr_bytes", sk::fn_ftp_retr_bytes}, {"ftp_download", sk::fn_ftp_download},
    {"ftp_stor_bytes", sk::fn_ftp_stor_bytes}, {"ftp_stor_file", sk::fn_ftp_stor_file}, {"ftp_upload", sk::fn_ftp_upload},
    {"ftp_quit", sk::fn_ftp_quit}, {"ftp_close", sk::fn_ftp_close},
};

} // namespace

// 直接向宿主暴露原生导出表（无 ABI2 函数指针表 / dlopen 入口）
const std::vector<std::pair<const char*, LaxNativeFn>>& socketNativeEntries() {
    static const std::vector<std::pair<const char*, LaxNativeFn>> v = [] {
        std::vector<std::pair<const char*, LaxNativeFn>> out;
        for (const auto& e : kEntries) out.emplace_back(e.name, e.fn);
        return out;
    }();
    return v;
}

void socketNativeInit() {
    signal(SIGPIPE, SIG_IGN);
    OPENSSL_init_ssl(0, nullptr);
}
