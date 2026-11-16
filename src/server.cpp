#include "protocol.hpp"

#include <atomic>
#include <algorithm>
#include <deque>
#include <list>
#include <memory>
#include <optional>

namespace {
constexpr size_t MaxClients = 32;
constexpr size_t MaxQueueBytes = 64 * 1024;
constexpr int SendChunk = 1024;
std::atomic<bool> stop{false};

BOOL WINAPI onControl(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) return FALSE;
    stop = true;
    return TRUE;
}

struct Output {
    std::shared_ptr<const std::string> bytes;
    Type type;
    uint32_t sequence;
    size_t sent = 0;
};

struct Peer {
    Socket socket;
    std::string address;
    uint32_t id = 0;
    uint32_t lastSequence = 0;
    Decoder input;
    std::deque<Output> output;
    size_t queued = 0;
    Clock::time_point connected = Clock::now();
    Clock::time_point writeProgress = connected;
    std::optional<Clock::time_point> partialSince;
    bool draining = false;
    bool dead = false;
};

class Server {
    Options options_;
    Socket listener_ = tcpSocket();
    std::list<Peer> peers_;

    void event(const Peer& peer, const char* action, uint32_t sequence, const std::string& detail) {
        log("SERVER", peer.id, peer.address, action, sequence, detail);
    }

    void drop(Peer& peer, const std::string& reason) {
        if (peer.dead) return;
        event(peer, "CLOSE", peer.lastSequence, reason);
        peer.dead = true;
    }

    void enqueue(Peer& peer, const Frame& frame, std::shared_ptr<const std::string> bytes) {
        if (peer.queued + bytes->size() > MaxQueueBytes) {
            drop(peer, "QUEUE_LIMIT pending=" + std::to_string(peer.queued));
            return;
        }
        if (peer.output.empty()) peer.writeProgress = Clock::now();
        peer.queued += bytes->size();
        peer.output.push_back({std::move(bytes), frame.type, frame.sequence});
    }

    void reply(Peer& peer, const Frame& frame) {
        enqueue(peer, frame, std::make_shared<const std::string>(encode(frame)));
    }

    void reject(Peer& peer, uint32_t sequence, const std::string& reason, bool close = false) {
        event(peer, "ERROR", sequence, reason);
        reply(peer, {Type::Error, 0, sequence, reason});
        if (close) peer.draining = true;
    }

    void process(Peer& peer, const Frame& frame) {
        if (!options_.quiet || frame.type != Type::Chat)
            event(peer, "RECV", frame.sequence, typeName(frame.type));
        if (frame.sequence == 0 || frame.sequence <= peer.lastSequence) {
            reject(peer, frame.sequence, "BAD_SEQUENCE", !peer.id);
            return;
        }
        peer.lastSequence = frame.sequence;
        if (!peer.id) {
            if (frame.type != Type::Connect || frame.sender < 1 || frame.sender > 999999 ||
                !frame.text.empty()) {
                reject(peer, frame.sequence, "EXPECTED_CONNECT", true);
                return;
            }
            for (const auto& other : peers_) {
                if (!other.dead && other.id == frame.sender) {
                    reject(peer, frame.sequence, "ID_IN_USE", true);
                    return;
                }
            }
            peer.id = frame.sender;
            event(peer, "JOIN", frame.sequence, "OK");
            reply(peer, {Type::Welcome, 0, frame.sequence, {}});
            return;
        }

        if (frame.sender != peer.id) {
            reject(peer, frame.sequence, "BAD_SENDER");
        } else if (frame.type == Type::Disconnect && frame.text.empty()) {
            reply(peer, {Type::Bye, 0, frame.sequence, {}});
            peer.draining = true;
        } else if (frame.type == Type::Chat && !frame.text.empty() && validText(frame.text)) {
            const Frame message{Type::Message, peer.id, frame.sequence, frame.text};
            const auto bytes = std::make_shared<const std::string>(encode(message));
            for (auto& other : peers_) {
                if (other.id && !other.draining && !other.dead) enqueue(other, message, bytes);
            }
        } else {
            const bool known = frame.type == Type::Chat || frame.type == Type::Disconnect;
            reject(peer, frame.sequence, known ? "BAD_PAYLOAD" : "UNKNOWN_TYPE");
        }
    }

    void acceptOne() {
        sockaddr_in address{};
        int length = sizeof address;
        const auto value = accept(listener_.get(), reinterpret_cast<sockaddr*>(&address), &length);
        if (value == INVALID_SOCKET) {
            const int code = WSAGetLastError();
            if (code != WSAEWOULDBLOCK)
                log("SERVER", 0, "-", "ACCEPT", 0, errorText("accept", code));
            return;
        }
        Socket socket(value);
        const auto remote = describe(address);
        if (peers_.size() >= MaxClients) {
            log("SERVER", 0, remote, "ACCEPT", 0, "CLIENT_LIMIT");
            return;
        }
        try {
            nonblocking(value);
            intOption(value, IPPROTO_TCP, TCP_NODELAY, 1);
            intOption(value, SOL_SOCKET, SO_SNDBUF, 8192);
        } catch (const std::runtime_error& error) {
            log("SERVER", 0, remote, "ACCEPT", 0, error.what());
            return;
        }
        peers_.push_back(Peer{std::move(socket), remote});
        event(peers_.back(), "ACCEPT", 0, "OK");
    }

    void receive(Peer& peer) {
        char bytes[8192];
        const int result = recv(peer.socket.get(), bytes, sizeof bytes, 0);
        if (result == 0) {
            drop(peer, peer.input.partial() ? "EOF_PARTIAL" : "EOF");
            return;
        }
        if (result == SOCKET_ERROR) {
            const int code = WSAGetLastError();
            if (code != WSAEWOULDBLOCK) drop(peer, errorText("recv", code));
            return;
        }
        peer.input.append(bytes, result);
        Frame frame;
        bool completed = false;
        try {
            while (!peer.draining && !peer.dead && peer.input.pop(frame)) {
                completed = true;
                process(peer, frame);
            }
        } catch (const std::runtime_error& error) {
            reject(peer, 0, error.what(), true);
        }
        if (!peer.input.partial()) peer.partialSince.reset();
        else if (!peer.partialSince || completed) peer.partialSince = Clock::now();
    }

    void sendOne(Peer& peer) {
        if (peer.output.empty()) return;
        auto& frame = peer.output.front();
        const auto size = std::min<size_t>(SendChunk, frame.bytes->size() - frame.sent);
        const int result = send(peer.socket.get(), frame.bytes->data() + frame.sent,
                                static_cast<int>(size), 0);
        if (result == SOCKET_ERROR) {
            const int code = WSAGetLastError();
            if (code != WSAEWOULDBLOCK) drop(peer, errorText("send", code));
            return;
        }
        if (!result) { drop(peer, "SEND_NO_PROGRESS"); return; }
        peer.writeProgress = Clock::now();
        peer.queued -= result;
        frame.sent += result;
        if (frame.sent == frame.bytes->size()) {
            if (!options_.quiet || frame.type != Type::Message)
                event(peer, "SEND", frame.sequence, std::string(typeName(frame.type)) + " OK");
            peer.output.pop_front();
        }
    }

    void expire(Peer& peer, Clock::time_point now) {
        if (peer.dead) return;
        const Milliseconds limit(options_.timeout);
        if (peer.draining && peer.output.empty()) {
            shutdown(peer.socket.get(), SD_SEND);
            drop(peer, "DRAINED");
        } else if ((!peer.draining && !peer.id && now - peer.connected >= limit) ||
                   (peer.partialSince && !peer.draining && now - *peer.partialSince >= limit)) {
            reject(peer, 0, peer.id ? "FRAME_TIMEOUT" : "CONNECT_TIMEOUT", true);
        } else if (!peer.output.empty() && now - peer.writeProgress >= limit) {
            drop(peer, "WRITE_TIMEOUT");
        }
    }

public:
    explicit Server(Options options) : options_(std::move(options)) {
        const auto address = endpoint(options_.host, options_.port);
        intOption(listener_.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
        if (bind(listener_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address))
            socketError("bind");
        if (listen(listener_.get(), SOMAXCONN)) socketError("listen");
        nonblocking(listener_.get());
    }

    void run() {
        const auto started = Clock::now();
        log("SERVER", 0, options_.host + ":" + std::to_string(options_.port), "START", 0,
            "variant=7 student=068");
        std::cout.flush();
        while (!stop && (!options_.runMs || Clock::now() - started < Milliseconds(options_.runMs))) {
            fd_set reads, writes;
            FD_ZERO(&reads);
            FD_ZERO(&writes);
            FD_SET(listener_.get(), &reads);
            for (const auto& peer : peers_) {
                if (!peer.draining) FD_SET(peer.socket.get(), &reads);
                if (!peer.output.empty()) FD_SET(peer.socket.get(), &writes);
            }

            timeval timeout{0, 50000};
            const int ready = select(0, &reads, writes.fd_count ? &writes : nullptr, nullptr, &timeout);
            if (ready == SOCKET_ERROR) socketError("select");
            // Existing sockets are processed before accept, so fd_sets apply to this batch only.
            for (auto& peer : peers_) {
                const auto socket = peer.socket.get();
                if (!peer.dead && !peer.draining && FD_ISSET(socket, &reads)) receive(peer);
                if (!peer.dead && FD_ISSET(socket, &writes)) sendOne(peer);
                expire(peer, Clock::now());
            }
            peers_.remove_if([](const Peer& peer) { return peer.dead; });
            if (FD_ISSET(listener_.get(), &reads)) acceptOne();
        }
        for (auto& peer : peers_) {
            shutdown(peer.socket.get(), SD_BOTH);
            drop(peer, "SERVER_STOP");
        }
        log("SERVER", 0, "-", "STOP", 0, "OK");
    }
};
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << "server [--host IPv4] [--port 20068] [--timeout-ms 5000] "
                     "[--run-ms 0] [--quiet]\n";
        return 0;
    }
    try {
        const auto options = parse(argc, argv, true);
        Winsock winsock;
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCtrlHandler(onControl, TRUE);
        Server(options).run();
    } catch (const std::exception& error) {
        log("SERVER", 0, "-", "FATAL", 0, error.what());
        return 1;
    }
}
