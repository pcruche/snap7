#pragma once
//
// Minimal, fully scripted raw TCP peer used only by recv_tests.cpp to exercise
// TMsgSocket/TIsoTcpSocket receive-path behavior (Task 03) against a real loopback socket.
// Deliberately independent of Snap7's own socket classes so the peer can misbehave (partial
// sends, silence, abrupt close) exactly as scripted, without going through the code under test.
//
#include <winsock2.h>
#include <ws2tcpip.h>
#include <vector>
#include <string>
#include <stdexcept>
#include <algorithm>

#pragma comment(lib, "ws2_32.lib")

class loopback_peer
{
    SOCKET listen_sock_ = INVALID_SOCKET;
    SOCKET client_sock_ = INVALID_SOCKET;
    unsigned short port_ = 0;

public:
    loopback_peer()
    {
        listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_sock_ == INVALID_SOCKET)
            throw std::runtime_error("loopback_peer: socket() failed");

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        addr.sin_port = 0;
        if (bind(listen_sock_, (sockaddr*)&addr, sizeof(addr)) != 0)
            throw std::runtime_error("loopback_peer: bind() failed");
        if (listen(listen_sock_, 1) != 0)
            throw std::runtime_error("loopback_peer: listen() failed");

        int len = sizeof(addr);
        getsockname(listen_sock_, (sockaddr*)&addr, &len);
        port_ = ntohs(addr.sin_port);
    }

    ~loopback_peer()
    {
        if (client_sock_ != INVALID_SOCKET) closesocket(client_sock_);
        if (listen_sock_ != INVALID_SOCKET) closesocket(listen_sock_);
    }

    loopback_peer(loopback_peer const&) = delete;
    loopback_peer& operator=(loopback_peer const&) = delete;

    unsigned short port() const { return port_; }

    // Blocks (bounded) until a client connects.
    bool accept_one(int timeout_ms = 5000)
    {
        fd_set fds; FD_ZERO(&fds); FD_SET(listen_sock_, &fds);
        timeval tv{ timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        if (select((int)listen_sock_ + 1, &fds, nullptr, nullptr, &tv) <= 0)
            return false;
        client_sock_ = accept(listen_sock_, nullptr, nullptr);
        return client_sock_ != INVALID_SOCKET;
    }

    // Reads up to `size` bytes, bounded. Returns bytes read, 0 on orderly close, -1 on timeout/error.
    int recv_some(void* buf, int size, int timeout_ms = 2000)
    {
        fd_set fds; FD_ZERO(&fds); FD_SET(client_sock_, &fds);
        timeval tv{ timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        int r = select((int)client_sock_ + 1, &fds, nullptr, nullptr, &tv);
        if (r <= 0) return -1;
        return recv(client_sock_, (char*)buf, size, 0);
    }

    // Reads exactly `size` bytes if possible (bounded); returns whatever was actually received.
    std::vector<unsigned char> recv_exact(int size, int timeout_ms = 2000)
    {
        std::vector<unsigned char> buf(size);
        int received = 0;
        while (received < size)
        {
            int n = recv_some(buf.data() + received, size - received, timeout_ms);
            if (n <= 0)
            {
                buf.resize(received);
                return buf;
            }
            received += n;
        }
        return buf;
    }

    void send_bytes(void const* data, int size)
    {
        send(client_sock_, (char const*)data, size, 0);
    }

    void send_bytes(std::vector<unsigned char> const& bytes)
    {
        send_bytes(bytes.data(), (int)bytes.size());
    }

    // Sends in several small pieces with a short delay between them.
    void send_split(std::vector<unsigned char> const& bytes, size_t chunk = 3, int delay_ms = 5)
    {
        size_t off = 0;
        while (off < bytes.size())
        {
            size_t n = (std::min)(chunk, bytes.size() - off);
            send(client_sock_, (char const*)bytes.data() + off, (int)n, 0);
            off += n;
            if (off < bytes.size())
                Sleep(delay_ms);
        }
    }

    void close_gracefully()
    {
        if (client_sock_ == INVALID_SOCKET) return;
        shutdown(client_sock_, SD_SEND);
        closesocket(client_sock_);
        client_sock_ = INVALID_SOCKET;
    }

    // Aborts the connection so the peer's close is seen as a hard reset rather than an orderly FIN.
    void close_abortively()
    {
        if (client_sock_ == INVALID_SOCKET) return;
        linger lg{ 1, 0 };
        setsockopt(client_sock_, SOL_SOCKET, SO_LINGER, (char const*)&lg, sizeof(lg));
        closesocket(client_sock_);
        client_sock_ = INVALID_SOCKET;
    }

    bool has_client() const { return client_sock_ != INVALID_SOCKET; }
};
