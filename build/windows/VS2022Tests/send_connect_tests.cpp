//
// Loopback/local tests for Task 04 (deadline-based send path and bounded Windows/Unix connect,
// snap_msgsock.cpp/s7_isotcp.cpp/s7_micro_client.cpp).
//
// Links against the same sources directly (not the built snap7 DLL/lib) as recv_tests.cpp, plus
// s7_peer.cpp/s7_micro_client.cpp so the ConnTimeout GetParam/SetParam wiring can be exercised
// through TSnap7MicroClient, the class that actually owns the public parameter dispatch table.
//
#include "loopback_peer.h"
#include "../../../src/core/s7_micro_client.h"

#include <cstdio>
#include <cstring>
#include <thread>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace
{
    int g_failures = 0;
    int g_checks = 0;

    auto check(bool condition, char const* what) -> void
    {
        ++g_checks;
        if (!condition)
        {
            ++g_failures;
            std::printf("    FAIL: %s\n", what);
        }
    }

    auto run(char const* name, std::function<void()> const& scenario) -> void
    {
        std::printf("  %s\n", name);
        scenario();
    }

    using clock_t = std::chrono::steady_clock;

    auto elapsed_ms(clock_t::time_point start) -> long long
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(clock_t::now() - start).count();
    }

    auto connect_sut(TMsgSocket& sut, loopback_peer const& peer) -> void
    {
        std::snprintf(sut.RemoteAddress, sizeof(sut.RemoteAddress), "127.0.0.1");
        sut.RemotePort = peer.port();
    }

    // Exposes the raw socket handle so tests can probe its blocking mode directly (recv() on it)
    // without going through SendPacket/RecvPacket, which manage their own nonblocking toggling.
    class probe_socket final : public TMsgSocket
    {
    public:
        socket_t raw_socket() const { return FSocket; }
    };

    //-------------------------------------------------------------------------------------------
    // Send : deadline, short writes, errors
    //-------------------------------------------------------------------------------------------

    // A large single SendPacket() over loopback against a slow-draining peer forces the real
    // kernel send() to return several positive short writes; the accumulation loop must still
    // deliver every byte intact.
    auto test_send_accumulates_short_writes() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        sut.SendTimeout = 5000;
        connect_sut(sut, peer);

        std::vector<unsigned char> payload(256 * 1024);
        for (size_t i = 0; i < payload.size(); ++i)
            payload[i] = (unsigned char)(i & 0xFF);

        std::vector<unsigned char> received;
        received.reserve(payload.size());
        std::thread server([&]
        {
            peer.accept_one();
            unsigned char chunk[4096];
            while (received.size() < payload.size())
            {
                int n = peer.recv_some(chunk, sizeof(chunk), 3000);
                if (n <= 0)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1)); // force backlog/short writes
                received.insert(received.end(), chunk, chunk + n);
            }
        });

        check(sut.SckConnect() == 0, "client connects");
        int result = sut.SendPacket(payload.data(), (int)payload.size());
        server.join();

        check(result == 0, "SendPacket succeeds despite the send being fragmented into short writes");
        check(received.size() == payload.size(), "the peer received every byte");
        check(received == payload, "payload content is intact across accumulated short writes");
    }

    // A peer that accepts but never reads at all eventually fills the send window; SendPacket()
    // must return exactly one WSAETIMEDOUT close to SendTimeout, not block past it.
    auto test_send_blocked_until_deadline_returns_timeout_once() -> void
    {
        // Windows' loopback fast path and send/receive auto-tuning mean a single, even very
        // large (hundreds of MiB), SendPacket() call to 127.0.0.1 can be fully absorbed into
        // kernel buffers without ever actually blocking - manually shrinking SO_SNDBUF/SO_RCVBUF
        // is only a hint that auto-tuning can silently override, so it cannot force this
        // reliably either. Instead of guessing a payload size, this repeatedly calls SendPacket()
        // against a peer that never reads : each successful call leaves its bytes sitting unread,
        // so outstanding data accumulates across calls until backpressure is unavoidable and some
        // call genuinely blocks - at which point SendTimeout must still bound *that* call and
        // report WSAETIMEDOUT exactly once, which is the actual property under test.
        loopback_peer peer;
        TMsgSocket sut;
        sut.SendTimeout = 300;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            // stays open and never reads - accepted data just accumulates unread
        });

        check(sut.SckConnect() == 0, "client connects");

        std::vector<unsigned char> chunk(16 * 1024 * 1024, 0x42);
        int const max_chunks = 64; // up to 1 GiB outstanding before giving up
        int result = 0;
        long long ms = 0;
        int chunks_sent = 0;
        for (; chunks_sent < max_chunks; ++chunks_sent)
        {
            auto start = clock_t::now();
            result = sut.SendPacket(chunk.data(), (int)chunk.size());
            ms = elapsed_ms(start);
            if (result != 0)
                break; // either the expected timeout, or an unexpected failure - stop either way
        }
        server.join();

        check(chunks_sent < max_chunks, "backpressure was reached well before the escalation cap");
        check(result == WSAETIMEDOUT, "an unbounded, non-reading peer eventually produces WSAETIMEDOUT");
        check(ms >= 250 && ms <= 1200, "the call that finally blocks respects one SendTimeout, not multiplied");
        check(sut.Connected == false, "Connected is false after the send timeout");
    }

    // An immediate hard reset (RST) must surface as WSAECONNRESET, never as a timeout.
    auto test_send_error_is_reset_not_timeout() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        sut.SendTimeout = 2000;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            peer.close_abortively();
        });

        check(sut.SckConnect() == 0, "client connects");
        server.join();
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // let the RST land

        unsigned char payload[7] = { 1,2,3,4,5,6,7 };
        int result = sut.SendPacket(payload, sizeof(payload));

        check(result != 0, "sending after an abortive close fails");
        check(result != WSAETIMEDOUT, "a real reset is never reported as a timeout");
        check(sut.Connected == false, "Connected is false after the failure");
    }

    // SendPacket() on a never-connected (invalid) socket must report the real socket state, not
    // 10060 - mirrors the CanRead/ReceiveExact contract already covered in recv_tests.cpp.
    auto test_send_on_invalid_socket_is_not_a_timeout() -> void
    {
        TMsgSocket sut;
        sut.SendTimeout = 200;

        unsigned char payload[4] = { 1,2,3,4 };
        int result = sut.SendPacket(payload, sizeof(payload));

        check(result != WSAETIMEDOUT, "sending on a socket that was never connected is not reported as 10060");
        check(result == WSAENOTCONN, "an invalid socket reports its real state (WSAENOTCONN)");
    }

    //-------------------------------------------------------------------------------------------
    // Connect : bound, restoration, error mapping
    //-------------------------------------------------------------------------------------------

    // After a successful nonblocking connect, the socket must be back in blocking mode : a direct
    // recv() on the raw handle (bypassing RecvPacket, which manages its own mode) must actually
    // wait for data rather than returning WSAEWOULDBLOCK immediately. The peer is scripted to send
    // after a short, known delay, so this cannot hang even if the assertion below fails.
    auto test_successful_connect_restores_blocking_mode() -> void
    {
        loopback_peer peer;
        probe_socket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            unsigned char b = 0x37;
            peer.send_bytes(&b, 1);
        });

        check(sut.SckConnect() == 0, "client connects");

        char buf = 0;
        auto start = clock_t::now();
        int n = recv(sut.raw_socket(), &buf, 1, 0);
        auto ms = elapsed_ms(start);
        server.join();

        check(n == 1 && buf == 0x37, "a direct blocking recv() on the raw socket eventually returns the byte");
        check(ms >= 100, "recv() actually waited rather than failing immediately with WSAEWOULDBLOCK - blocking mode was restored");
    }

    // Connecting to a local port nobody listens on must preserve WSAECONNREFUSED specifically.
    //
    // Some local security/firewall software silently drops SYNs to closed ports instead of
    // replying RST, which makes "connect must return WSAECONNREFUSED" environment-dependent
    // rather than a real test of this codebase's error mapping. A raw, independent probe
    // characterizes what this environment actually delivers before asserting against it, per the
    // plan's own guidance to use a local test seam rather than rely on network behavior that may
    // be nondeterministic.
    auto raw_probe_connect_error(unsigned short port, int timeout_ms) -> int
    {
        SOCKET raw = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (raw == INVALID_SOCKET)
            return 0;
        u_long nb = 1;
        ioctlsocket(raw, FIONBIO, &nb);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        addr.sin_port = htons(port);
        connect(raw, (sockaddr*)&addr, sizeof(addr));

        fd_set wset, eset;
        FD_ZERO(&wset); FD_SET(raw, &wset);
        eset = wset;
        timeval tv{ timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        int sel = select((int)raw + 1, nullptr, &wset, &eset, &tv);
        int err = 0;
        if (sel > 0)
        {
            int len = sizeof(err);
            getsockopt(raw, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
        }
        closesocket(raw);
        return err;
    }

    auto test_refused_connect_preserves_econnrefused() -> void
    {
        unsigned short const port = 58231; // an arbitrary high port nothing is expected to listen on

        int raw_err = raw_probe_connect_error(port, 500);
        if (raw_err != WSAECONNREFUSED)
        {
            std::printf("    SKIP: this environment does not deliver WSAECONNREFUSED for a closed "
                        "local port (raw probe observed %d) - cannot exercise this mapping here\n", raw_err);
            return;
        }

        TMsgSocket sut;
        sut.ConnTimeout = 2000;
        std::snprintf(sut.RemoteAddress, sizeof(sut.RemoteAddress), "127.0.0.1");
        sut.RemotePort = port;

        int result = sut.SckConnect();

        check(result == WSAECONNREFUSED, "a refused connection preserves WSAECONNREFUSED");
        check(sut.Connected == false, "Connected is false after a refused connect");
    }

    // A malformed address must fail immediately (SetSin), without waiting for any deadline.
    auto test_invalid_address_reported_without_waiting() -> void
    {
        TMsgSocket sut;
        sut.ConnTimeout = 3000;
        std::snprintf(sut.RemoteAddress, sizeof(sut.RemoteAddress), "not-an-ip-address");
        sut.RemotePort = 102;

        auto start = clock_t::now();
        int result = sut.SckConnect();
        auto ms = elapsed_ms(start);

        check(result == WSAEINVALIDADDRESS, "an invalid address is reported as WSAEINVALIDADDRESS");
        check(ms < 100, "an invalid address fails immediately, without waiting for ConnTimeout");
        check(sut.Connected == false, "Connected is false for an invalid address");
    }

    // A short, explicit ConnTimeout against a reserved/non-routable test address (RFC 5737
    // TEST-NET-3) must bound the connect attempt : whether the environment answers with a fast
    // rejection (no route/unreachable) or the connect genuinely times out, elapsed time must never
    // exceed ConnTimeout by more than a generous slack. This does not require the destination to
    // actually be silent (which is not guaranteed in every sandboxed environment) - it only proves
    // the connect can never block indefinitely.
    auto test_connect_is_bounded_by_conntimeout() -> void
    {
        TMsgSocket sut;
        sut.ConnTimeout = 300;
        std::snprintf(sut.RemoteAddress, sizeof(sut.RemoteAddress), "203.0.113.1"); // TEST-NET-3
        sut.RemotePort = 65000;

        auto start = clock_t::now();
        int result = sut.SckConnect();
        auto ms = elapsed_ms(start);

        check(result != 0, "connecting to a reserved test-net address does not succeed");
        check(ms <= (long long)sut.ConnTimeout + 1000, "connect never blocks past ConnTimeout plus a generous slack");
        check(sut.Connected == false, "Connected is false after the bounded failure");
    }

    // ConnTimeout==0 must fall back to a plain blocking connect() rather than hang forever on an
    // unbounded select(): proven here against a real, working peer (the zero-deadline path is
    // exercised, but bounded connect success does not require the destination to misbehave).
    auto test_conntimeout_zero_still_connects() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        sut.ConnTimeout = 0;
        connect_sut(sut, peer);

        std::thread server([&] { peer.accept_one(); });

        int result = sut.SckConnect();
        server.join();

        check(result == 0, "ConnTimeout==0 still connects successfully to a responsive peer");
        check(sut.Connected == true, "Connected is true after a ConnTimeout==0 connect");
    }

    //-------------------------------------------------------------------------------------------
    // p_i32_ConnTimeout parameter wiring and ABI stability
    //-------------------------------------------------------------------------------------------

    auto test_conntimeout_getparam_setparam_roundtrip() -> void
    {
        TSnap7MicroClient client;

        int32_t original = 0;
        check(client.GetParam(p_i32_ConnTimeout, &original) == 0, "GetParam(p_i32_ConnTimeout) succeeds");
        check(original == 3000, "the default ConnTimeout is 3000 ms");

        int32_t new_value = 1234;
        check(client.SetParam(p_i32_ConnTimeout, &new_value) == 0, "SetParam(p_i32_ConnTimeout) succeeds");

        int32_t read_back = 0;
        check(client.GetParam(p_i32_ConnTimeout, &read_back) == 0, "GetParam(p_i32_ConnTimeout) succeeds after SetParam");
        check(read_back == 1234, "SetParam/GetParam round-trip preserves the value");
    }

    auto test_existing_param_numbers_are_unchanged() -> void
    {
        check(p_u16_LocalPort == 1, "p_u16_LocalPort is still 1");
        check(p_u16_RemotePort == 2, "p_u16_RemotePort is still 2");
        check(p_i32_PingTimeout == 3, "p_i32_PingTimeout is still 3");
        check(p_i32_SendTimeout == 4, "p_i32_SendTimeout is still 4");
        check(p_i32_RecvTimeout == 5, "p_i32_RecvTimeout is still 5");
        check(p_i32_WorkInterval == 6, "p_i32_WorkInterval is still 6");
        check(p_u16_SrcRef == 7, "p_u16_SrcRef is still 7");
        check(p_u16_DstRef == 8, "p_u16_DstRef is still 8");
        check(p_u16_SrcTSap == 9, "p_u16_SrcTSap is still 9");
        check(p_i32_PDURequest == 10, "p_i32_PDURequest is still 10");
        check(p_i32_MaxClients == 11, "p_i32_MaxClients is still 11");
        check(p_i32_BSendTimeout == 12, "p_i32_BSendTimeout is still 12");
        check(p_i32_BRecvTimeout == 13, "p_i32_BRecvTimeout is still 13");
        check(p_u32_RecoveryTime == 14, "p_u32_RecoveryTime is still 14");
        check(p_u32_KeepAliveTime == 15, "p_u32_KeepAliveTime is still 15");
        check(p_u16_FrameDropsRead == 16, "p_u16_FrameDropsRead is still 16");
        check(p_u16_FrameDropsWrite == 17, "p_u16_FrameDropsWrite is still 17");
        check(p_i32_ConnTimeout == 18, "p_i32_ConnTimeout is appended as 18, not inserted");
    }
}

int main()
{
    std::printf("Snap7 Task 04 send/connect loopback tests\n");

    run("SendPacket accumulates real short writes over loopback", test_send_accumulates_short_writes);
    run("send blocked until deadline returns WSAETIMEDOUT exactly once", test_send_blocked_until_deadline_returns_timeout_once);
    run("send error (abortive close) is reset, not timeout", test_send_error_is_reset_not_timeout);
    run("send on an invalid socket is not reported as 10060", test_send_on_invalid_socket_is_not_a_timeout);
    run("a successful nonblocking connect restores blocking mode", test_successful_connect_restores_blocking_mode);
    run("a refused connection preserves WSAECONNREFUSED", test_refused_connect_preserves_econnrefused);
    run("an invalid address is reported without waiting", test_invalid_address_reported_without_waiting);
    run("connect is bounded by ConnTimeout", test_connect_is_bounded_by_conntimeout);
    run("ConnTimeout==0 still connects to a responsive peer", test_conntimeout_zero_still_connects);
    run("GetParam/SetParam round-trip for ConnTimeout", test_conntimeout_getparam_setparam_roundtrip);
    run("existing parameter numbers are unchanged", test_existing_param_numbers_are_unchanged);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
