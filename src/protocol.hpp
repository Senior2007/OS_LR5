#pragma once
#include "net.hpp"

#include <cstring>
#include <string_view>

enum class Type : uint8_t { Connect = 1, Welcome, Chat, Message, Error, Disconnect, Bye };
constexpr size_t HeaderBytes = 12;
constexpr size_t MaxTextBytes = 4096;
constexpr size_t MaxPayload = HeaderBytes + MaxTextBytes;

struct Frame {
    Type type{};
    uint32_t sender = 0;
    uint32_t sequence = 0;
    std::string text;
};

inline const char* typeName(Type type) {
    switch (type) {
    case Type::Connect: return "CONNECT";
    case Type::Welcome: return "WELCOME";
    case Type::Chat: return "CHAT";
    case Type::Message: return "MESSAGE";
    case Type::Error: return "ERROR";
    case Type::Disconnect: return "DISCONNECT";
    case Type::Bye: return "BYE";
    }
    return "UNKNOWN";
}

inline uint32_t readNumber(const char* bytes) {
    uint32_t network{};
    std::memcpy(&network, bytes, sizeof network);
    return ntohl(network);
}

inline void appendNumber(std::string& bytes, uint32_t number) {
    const uint32_t network = htonl(number);
    bytes.append(reinterpret_cast<const char*>(&network), sizeof network);
}

inline std::string encode(const Frame& frame) {
    if (frame.text.size() > MaxTextBytes) throw std::runtime_error("FRAME_TOO_LARGE");
    std::string bytes;
    bytes.reserve(4 + HeaderBytes + frame.text.size());
    appendNumber(bytes, static_cast<uint32_t>(HeaderBytes + frame.text.size()));
    bytes.push_back(1);
    bytes.push_back(static_cast<char>(frame.type));
    bytes.append(2, '\0');
    appendNumber(bytes, frame.sender);
    appendNumber(bytes, frame.sequence);
    bytes += frame.text;
    return bytes;
}

inline bool validText(std::string_view text) {
    if (text.empty()) return true;
    for (unsigned char byte : text) {
        if (byte < 32 || byte == 127) return false;
    }
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                               static_cast<int>(text.size()), nullptr, 0) != 0;
}

class Decoder {
    std::string pending_;
public:
    void append(const char* data, int size) { pending_.append(data, size); }
    bool partial() const { return !pending_.empty(); }
    bool pop(Frame& frame) {
        if (pending_.size() < 4) return false;
        const auto length = readNumber(pending_.data());
        if (length < HeaderBytes || length > MaxPayload) throw std::runtime_error("BAD_LENGTH");
        if (pending_.size() < 4 + length) return false;
        const auto* header = pending_.data() + 4;
        if (header[0] != 1 || header[2] != 0 || header[3] != 0)
            throw std::runtime_error("BAD_HEADER");
        frame = {static_cast<Type>(header[1]), readNumber(header + 4),
                 readNumber(header + 8), std::string(header + HeaderBytes, length - HeaderBytes)};
        pending_.erase(0, 4 + length);
        return true;
    }
};
