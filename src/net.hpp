#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

inline std::string errorText(const char* operation, int code) {
    char message[512]{};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, message, sizeof message, nullptr);
    return std::string(operation) + " WSA=" + std::to_string(code) +
           " " + std::string(message).substr(0, std::string(message).find_first_of("\r\n"));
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
