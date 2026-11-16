#include "protocol.hpp"

#include <atomic>
#include <conio.h>
#include <deque>

namespace {
std::atomic<bool> stop{false};

BOOL WINAPI onControl(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    stop = true;
    return TRUE;
}

std::string utf8(const std::wstring& text) {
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

class Client {
    Options options_;
    std::string peer_;
    Socket socket_ = tcpSocket();
    Decoder decoder_;
    std::deque<Frame> received_;
    uint32_t sequence_ = 0;

    void event(const char* action, uint32_t sequence, const std::string& result) const {
        log("CLIENT", options_.id, peer_, action, sequence, result);
    }

    bool ready(bool read, int timeout, bool connecting = false) {
        const SOCKET socket = socket_.get();
        fd_set sockets, errors;
        FD_ZERO(&sockets);
        FD_ZERO(&errors);
        FD_SET(socket, &sockets);
        if (connecting) FD_SET(socket, &errors);
        timeval limit{timeout / 1000, (timeout % 1000) * 1000};
        const int result = select(0, read ? &sockets : nullptr, read ? nullptr : &sockets,
                                  connecting ? &errors : nullptr, &limit);
        if (result == SOCKET_ERROR) socketError("select");
        return result > 0;
    }

    int remaining(Clock::time_point deadline, const char* operation) const {
        const auto ms = std::chrono::ceil<Milliseconds>(deadline - Clock::now()).count();
        if (ms <= 0) throw std::runtime_error(std::string(operation) + "_TIMEOUT");
        return static_cast<int>(ms);
    }

    void connectToServer() {
        const auto address = endpoint(options_.host, options_.port);
        nonblocking(socket_.get());
        intOption(socket_.get(), IPPROTO_TCP, TCP_NODELAY, 1);
        const auto started = Clock::now();
        if (connect(socket_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address)) {
            const int code = WSAGetLastError();
            if (code != WSAEWOULDBLOCK) throw std::runtime_error(errorText("connect", code));
            if (!ready(false, options_.timeout, true)) throw std::runtime_error("TCP_CONNECT_TIMEOUT");
            int error = 0;
            int size = sizeof error;
            if (getsockopt(socket_.get(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size))
                socketError("getsockopt");
            if (error) throw std::runtime_error(errorText("connect", error));
        }
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
        event("TCP_CONNECT", 0, "OK ms=" + std::to_string(ms));
    }

    uint32_t transmit(Type type, const std::string& text = {}) {
        const uint32_t sequence = ++sequence_;
        const std::string bytes = encode({type, options_.id, sequence, text});
        const auto deadline = Clock::now() + Milliseconds(options_.timeout);
        size_t offset = 0;
        while (offset < bytes.size()) {
            if (!ready(false, remaining(deadline, "SEND"))) throw std::runtime_error("SEND_TIMEOUT");
            const int sent = send(socket_.get(), bytes.data() + offset,
                                  static_cast<int>(bytes.size() - offset), 0);
            if (sent == SOCKET_ERROR) {
                const int code = WSAGetLastError();
                if (code == WSAEWOULDBLOCK) continue;
                throw std::runtime_error(errorText("send", code));
            }
            if (!sent) throw std::runtime_error("SEND_NO_PROGRESS");
            offset += sent;
        }
        event("SEND", sequence, std::string(typeName(type)) + " OK");
        return sequence;
    }

    void receive() {
        char bytes[8192];
        const int count = recv(socket_.get(), bytes, sizeof bytes, 0);
        if (!count) throw std::runtime_error(decoder_.partial() ? "SERVER_EOF_PARTIAL" : "SERVER_EOF");
        if (count == SOCKET_ERROR) {
            const int code = WSAGetLastError();
            if (code == WSAEWOULDBLOCK) return;
            throw std::runtime_error(errorText("recv", code));
        }
        decoder_.append(bytes, count);
        Frame frame;
        while (decoder_.pop(frame)) {
            switch (frame.type) {
            case Type::Message:
                if (frame.sender && frame.sequence && !frame.text.empty() && validText(frame.text)) break;
                throw std::runtime_error("BAD_SERVER_MESSAGE");
            case Type::Welcome:
            case Type::Bye:
                if (!frame.sender && frame.sequence && frame.text.empty()) break;
                throw std::runtime_error("BAD_SERVER_ACK");
            case Type::Error:
                if (!frame.sender && !frame.text.empty() && validText(frame.text)) break;
                throw std::runtime_error("BAD_SERVER_ERROR");
            default:
                throw std::runtime_error("UNKNOWN_SERVER_TYPE");
            }
            received_.push_back(std::move(frame));
        }
    }

    Frame next() {
        Frame frame = std::move(received_.front());
        received_.pop_front();
        std::string result = typeName(frame.type);
        if (frame.type == Type::Message) result += " from=" + std::to_string(frame.sender);
        if (!frame.text.empty()) result += " " + frame.text;
        event("RECV", frame.sequence, result);
        return frame;
    }

    bool await(Type type, uint32_t sequence) {
        const auto deadline = Clock::now() + Milliseconds(options_.timeout);
        while (!stop) {
            if (received_.empty()) {
                if (!ready(true, remaining(deadline, "REPLY"))) throw std::runtime_error("REPLY_TIMEOUT");
                receive();
                continue;
            }
            const auto frame = next();
            if (frame.type == Type::Error) {
                if (!frame.sequence) throw std::runtime_error(frame.text);
                if (frame.sequence == sequence) return false;
            }
            if (frame.type == type && frame.sequence == sequence &&
                (type != Type::Message || frame.sender == options_.id)) return true;
            remaining(deadline, "REPLY");
        }
        return false;
    }

    void chat(const std::string& text) {
        const auto started = Clock::now();
        const auto sequence = transmit(Type::Chat, text);
        if (await(Type::Message, sequence)) {
            const auto ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
            event("ECHO", sequence, "OK ms=" + std::to_string(ms));
        } else if (options_.count && !stop) {
            throw std::runtime_error("CHAT_REJECTED");
        }
    }

    void interactive() {
        DWORD mode = 0;
        if (!GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode))
            throw std::runtime_error("Interactive mode requires a console. Use --count for automation.");
        std::cout << "Type a message and press Enter. /quit exits.\n";
        std::wstring line;
        auto partialSince = Clock::time_point{};
        while (!stop) {
            if (ready(true, 25)) receive();
            if (decoder_.partial()) {
                if (partialSince == Clock::time_point{}) partialSince = Clock::now();
                if (Clock::now() - partialSince >= Milliseconds(options_.timeout))
                    throw std::runtime_error("FRAME_TIMEOUT");
            } else {
                partialSince = {};
            }
            while (!received_.empty()) next();
            if (!_kbhit()) continue;
            const auto key = _getwch();
            if (key == 0 || key == 224) { _getwch(); continue; }
            if (key == L'\r') {
                std::cout << '\n';
                const auto text = utf8(line);
                line.clear();
                if (text == "/quit") break;
                if (text.empty()) continue;
                if (text.front() == '/') { event("INPUT", 0, "UNKNOWN_COMMAND"); continue; }
                if (text.size() > MaxTextBytes || !validText(text)) {
                    event("INPUT", 0, "BAD_PAYLOAD");
                    continue;
                }
                chat(text);
            } else if (key == L'\b' && !line.empty()) {
                const wchar_t last = line.back();
                line.pop_back();
                if (last >= 0xDC00 && last <= 0xDFFF && !line.empty() &&
                    line.back() >= 0xD800 && line.back() <= 0xDBFF) line.pop_back();
                std::cout << "\b \b";
            } else if (key >= 32 && line.size() < MaxTextBytes) {
                line.push_back(static_cast<wchar_t>(key));
                if (key >= 0xD800 && key <= 0xDBFF) continue;
                const size_t units = key >= 0xDC00 && key <= 0xDFFF && line.size() >= 2 ? 2 : 1;
                std::cout << utf8(line.substr(line.size() - units)) << std::flush;
            }
        }
    }

public:
    explicit Client(Options options)
        : options_(std::move(options)), peer_(options_.host + ":" + std::to_string(options_.port)) {}

    void run() {
        connectToServer();
        const auto hello = transmit(Type::Connect);
        if (!await(Type::Welcome, hello)) {
            if (stop) return;
            throw std::runtime_error("CONNECT_REJECTED");
        }
        if (options_.count) {
            for (int i = 1; i <= options_.count && !stop; ++i)
                chat("message " + std::to_string(i));
        } else {
            interactive();
        }
        if (!stop) {
            const auto bye = transmit(Type::Disconnect);
            if (!await(Type::Bye, bye)) throw std::runtime_error("DISCONNECT_REJECTED");
        }
        shutdown(socket_.get(), SD_SEND);
        event("STOP", sequence_, stop ? "INTERRUPTED" : "OK");
    }
};
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << "client [--host IPv4] [--port 20068] [--id 1] [--timeout-ms 5000] [--count 0]\n";
        return 0;
    }
    Options options;
    try {
        options = parse(argc, argv, false);
        Winsock winsock;
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCtrlHandler(onControl, TRUE);
        Client(options).run();
    } catch (const std::exception& error) {
        log("CLIENT", options.id, options.host + ":" + std::to_string(options.port),
            "FATAL", 0, error.what());
        return 1;
    }
}
