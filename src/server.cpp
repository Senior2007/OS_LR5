#include "net.hpp"

int main() {
    try {
        Winsock winsock;
        const auto listener = tcpSocket();
        const auto address = endpoint("127.0.0.1", 20068);
        if (bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address))
            socketError("bind");
        if (listen(listener.get(), SOMAXCONN)) socketError("listen");
        std::cout << "Listening on " << describe(address) << std::endl;
        const auto client = accept(listener.get(), nullptr, nullptr);
        if (client == INVALID_SOCKET) socketError("accept");
        const Socket peer(client);
        std::cout << "Accepted a connection\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
