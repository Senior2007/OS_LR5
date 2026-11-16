#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

inline std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int count = static_cast<int>(text.size());
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                         count, nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), count,
                        result.data(), size, nullptr, nullptr);
    return result;
}

inline std::string errorText(const char* operation, int code) {
    wchar_t message[512]{};
    const auto size = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                     nullptr, code, 0, message, 512, nullptr);
    const auto detail = utf8(std::wstring(message, size));
    return std::string(operation) + " WSA=" + std::to_string(code) +
           " " + detail.substr(0, detail.find_first_of("\r\n"));
}

[[noreturn]] inline void socketError(const char* operation) {
    throw std::runtime_error(errorText(operation, WSAGetLastError()));
}

class Winsock {
public:
    Winsock() {
        WSADATA data{};
        const int code = WSAStartup(MAKEWORD(2, 2), &data);
        if (code != 0) throw std::runtime_error(errorText("WSAStartup", code));
    }
    ~Winsock() { WSACleanup(); }
    Winsock(const Winsock&) = delete;
    Winsock& operator=(const Winsock&) = delete;
};

class Socket {
    SOCKET value_;
public:
    explicit Socket(SOCKET value) : value_(value) {}
    ~Socket() { if (value_ != INVALID_SOCKET) closesocket(value_); }
    Socket(Socket&& other) noexcept : value_(std::exchange(other.value_, INVALID_SOCKET)) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    SOCKET get() const { return value_; }
};

inline Socket tcpSocket() {
    const auto value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (value == INVALID_SOCKET) socketError("socket");
    return Socket(value);
}

inline sockaddr_in endpoint(const std::string& host, uint16_t port) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (InetPtonA(AF_INET, host.c_str(), &address.sin_addr) != 1)
        throw std::runtime_error("Expected an IPv4 address");
    return address;
}

inline std::string describe(const sockaddr_in& address) {
    char ip[INET_ADDRSTRLEN]{};
    InetNtopA(AF_INET, &address.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(address.sin_port));
}

inline void nonblocking(SOCKET socket) {
    u_long mode = 1;
    if (ioctlsocket(socket, FIONBIO, &mode)) socketError("ioctlsocket");
}

inline void intOption(SOCKET socket, int level, int name, int value) {
    if (setsockopt(socket, level, name, reinterpret_cast<const char*>(&value), sizeof value))
        socketError("setsockopt");
}

using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;

struct Options {
    std::string host = "127.0.0.1";
    uint16_t port = 20068;
    uint32_t id = 1;
    int timeout = 5000;
    int count = 0;
    int runMs = 0;
    bool quiet = false;
};

inline unsigned number(const std::string& value, unsigned min, unsigned max) {
    if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error("Expected a decimal integer: " + value);
    const auto result = std::stoul(value);
    if (result < min || result > max) throw std::runtime_error("Out of range: " + value);
    return static_cast<unsigned>(result);
}

inline Options parse(int argc, char** argv, bool server) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string key = argv[index];
        if (key == "--quiet" && server) {
            options.quiet = true;
            continue;
        }
        if (index + 1 == argc) throw std::runtime_error("Missing value for " + key);
        const std::string value = argv[++index];
        if (key == "--host") options.host = value;
        else if (key == "--port") options.port = static_cast<uint16_t>(number(value, 20000, 29999));
        else if (key == "--timeout-ms") options.timeout = number(value, 100, 600000);
        else if (key == "--run-ms" && server) options.runMs = number(value, 0, 600000);
        else if (key == "--id" && !server) options.id = number(value, 1, 999999);
        else if (key == "--count" && !server) options.count = number(value, 0, 100000);
        else throw std::runtime_error("Unknown option " + key);
    }
    return options;
}

inline void log(const char* role, uint32_t id, const std::string& peer, const char* action,
                uint32_t sequence, const std::string& result) {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    char stamp[16]{};
    std::snprintf(stamp, sizeof stamp, "%02u:%02u:%02u.%03u", unsigned(time.wHour),
                  unsigned(time.wMinute), unsigned(time.wSecond), unsigned(time.wMilliseconds));
    std::cout << '[' << stamp << "] " << role << " id=" << id << " peer=" << peer
              << ' ' << action << " seq=" << sequence << ' ' << result << '\n';
}
