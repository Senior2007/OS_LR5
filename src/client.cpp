#include "net.hpp"

int main() {
    try {
        Winsock winsock;
        const auto client = tcpSocket();
        const auto address = endpoint("127.0.0.1", 20068);
        if (connect(client.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address))
            socketError("connect");
        std::cout << "Connected to " << describe(address) << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
