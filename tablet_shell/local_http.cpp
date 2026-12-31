#include "local_http.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace brians_tablet::shell {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
void             close_socket(Socket s) { closesocket(s); }
constexpr int    kSendFlags = 0;
void             net_init() {
    static const int ready = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d);
    }();
    (void)ready;
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void             close_socket(Socket s) { ::close(s); }
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL; // a server that hangs up must not kill the app
#else
constexpr int kSendFlags = 0;
#endif
void net_init() {}
#endif

Socket connect_local(uint16_t port, int timeout_s) {
    net_init();
    const Socket s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s == kNoSocket) return s;
#ifdef _WIN32
    const DWORD tv = DWORD(timeout_s) * 1000;
#else
    const timeval tv{timeout_s, 0};
#endif
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
#ifdef SO_NOSIGPIPE
    const int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_port        = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) {
        close_socket(s);
        return kNoSocket;
    }
    return s;
}

} // namespace

bool local_port_open(uint16_t port) {
    const Socket s = connect_local(port, 1);
    if (s == kNoSocket) return false;
    close_socket(s);
    return true;
}

HttpReply local_post_json(uint16_t port, std::string_view path, std::string_view json, int timeout_s) {
    const Socket s = connect_local(port, timeout_s);
    if (s == kNoSocket) return {0, "nothing is listening on port " + std::to_string(port)};

    // HTTP/1.0: the reply is not chunked and ends when the server closes.
    std::string req = "POST " + std::string(path) + " HTTP/1.0\r\nHost: 127.0.0.1:" + std::to_string(port) +
                      "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(json.size()) +
                      "\r\nConnection: close\r\n\r\n" + std::string(json);
    for (size_t at = 0; at < req.size();) {
        const auto n = ::send(s, req.data() + at, int(req.size() - at), kSendFlags);
        if (n <= 0) {
            close_socket(s);
            return {0, "connection lost while sending"};
        }
        at += size_t(n);
    }

    std::string raw;
    size_t      want = std::string::npos;
    char        buf[4096];
    while (raw.size() < want && raw.size() < (size_t(8) << 20)) {
        const auto n = ::recv(s, buf, int(sizeof buf), 0);
        if (n <= 0) break;
        raw.append(buf, size_t(n));
        const size_t head = raw.find("\r\n\r\n");
        if (want == std::string::npos && head != std::string::npos) {
            std::string h = raw.substr(0, head);
            std::transform(h.begin(), h.end(), h.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (const size_t cl = h.find("\r\ncontent-length:"); cl != std::string::npos)
                want = head + 4 + size_t(std::strtoul(h.c_str() + cl + 17, nullptr, 10));
        }
    }
    close_socket(s);

    HttpReply r;
    const size_t head = raw.find("\r\n\r\n");
    if (head == std::string::npos || std::sscanf(raw.c_str(), "HTTP/%*d.%*d %d", &r.status) != 1)
        return {0, "no reply before the time limit"};
    r.body = raw.substr(head + 4);
    return r;
}

std::string json_escape(std::string_view s) {
    std::string out;
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += ch;
        } else if (c < 0x20) {
            char u[8];
            std::snprintf(u, sizeof u, "\\u%04x", unsigned(c));
            out += u;
        } else {
            out += ch;
        }
    }
    return out;
}

namespace {
std::string utf8(const std::filesystem::path& p) {
    const auto u = p.u8string();
    return {reinterpret_cast<const char*>(u.data()), u.size()};
}
} // namespace

std::string asset_request_json(const std::filesystem::path& image, const std::filesystem::path& glb) {
    return "{\"image_path\":\"" + json_escape(utf8(image)) + "\",\"output_path\":\"" + json_escape(utf8(glb)) + "\"}";
}

HttpReply generate_asset(const std::filesystem::path& image, const std::filesystem::path& glb, uint16_t port) {
    // A model on a laptop can need several minutes.
    return local_post_json(port, "/generate", asset_request_json(image, glb), 1800);
}

} // namespace brians_tablet::shell
