//
// Loopback tests for Task 03 (deadline-based receive path, snap_msgsock.cpp/s7_isotcp.cpp).
//
// This links snap_msgsock.cpp, snap_sysutils.cpp and s7_isotcp.cpp directly (not the built
// snap7 DLL/lib) so the tests can drive TMsgSocket/TIsoTcpSocket internals - RecvPacket,
// LastTcpError, Connected - which are not part of the public Cli_* API surface.
//
#include "loopback_peer.h"
#include "../../../src/core/s7_isotcp.h"

#include <cstdio>
#include <cstddef>
#include <thread>
#include <chrono>
#include <functional>
#include <string>
#include <atomic>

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

    // A bare TMsgSocket exposing Purge() publicly, for the graceful-disconnect bound test.
    class purge_test_socket final : public TMsgSocket
    {
    public:
        using TMsgSocket::Purge;
    };

    auto connect_sut(TMsgSocket& sut, loopback_peer const& peer) -> void
    {
        std::string addr = "127.0.0.1";
        std::snprintf(sut.RemoteAddress, sizeof(sut.RemoteAddress), "%s", addr.c_str());
        sut.RemotePort = peer.port();
    }

    //-------------------------------------------------------------------------------------------
    // Low-level TMsgSocket::RecvPacket scenarios
    //-------------------------------------------------------------------------------------------

    auto test_full_delivery_in_one_send() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            unsigned char payload[7] = { 1,2,3,4,5,6,7 };
            peer.send_bytes(payload, sizeof(payload));
        });

        check(sut.SckConnect() == 0, "client connects");
        unsigned char buf[7] = {};
        int result = sut.RecvPacket(buf, sizeof(buf));
        server.join();

        check(result == 0, "RecvPacket succeeds for a single full send");
        check(buf[0] == 1 && buf[6] == 7, "payload bytes are intact");
    }

    auto test_split_delivery_many_small_sends() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            std::vector<unsigned char> payload{ 10,20,30,40,50,60,70,80,90,100 };
            peer.send_split(payload, /*chunk*/1, /*delay_ms*/5);
        });

        check(sut.SckConnect() == 0, "client connects");
        unsigned char buf[10] = {};
        int result = sut.RecvPacket(buf, sizeof(buf));
        server.join();

        check(result == 0, "RecvPacket accumulates many 1-byte sends into a full frame");
        check(buf[0] == 10 && buf[9] == 100, "payload bytes are intact across fragmentation");
    }

    auto test_peer_closes_before_sending() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            peer.close_gracefully();
        });

        check(sut.SckConnect() == 0, "client connects");
        unsigned char buf[7] = {};
        int result = sut.RecvPacket(buf, sizeof(buf));
        server.join();

        check(result == WSAECONNRESET, "close before any byte is reported as connection reset, not timeout");
        check(result != WSAETIMEDOUT, "close before any byte is never a timeout");
        check(sut.Connected == false, "Connected is false after the failure");
    }

    auto test_peer_closes_after_n_bytes(int n) -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            std::vector<unsigned char> partial(n, 0x5A);
            if (n > 0)
                peer.send_bytes(partial);
            peer.close_gracefully();
        });

        check(sut.SckConnect() == 0, "client connects");
        unsigned char buf[DataHeaderSize] = {};
        int result = sut.RecvPacket(buf, sizeof(buf));
        server.join();

        char label[128];
        std::snprintf(label, sizeof(label), "close after %d/%d bytes is a reset/short-packet error, not a timeout", n, (int)DataHeaderSize);
        check(result != 0 && result != WSAETIMEDOUT, label);
        check(sut.Connected == false, "Connected is false after a partial-then-closed frame");
    }

    auto test_silent_peer_produces_timeout_near_recvtimeout() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        sut.RecvTimeout = 300;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            // stays open and silent
        });

        check(sut.SckConnect() == 0, "client connects");
        unsigned char buf[7] = {};
        auto start = clock_t::now();
        int result = sut.RecvPacket(buf, sizeof(buf));
        auto ms = elapsed_ms(start);
        server.join();

        check(result == WSAETIMEDOUT, "an open-but-silent socket produces WSAETIMEDOUT");
        check(ms >= 250 && ms <= 900, "elapsed time is close to one RecvTimeout, not near-zero or multiplied");
        check(sut.Connected == false, "Connected is false after a timeout");
    }

    auto test_zero_timeout_is_single_nonblocking_poll() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        sut.RecvTimeout = 0;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            // stays open and silent
        });

        check(sut.SckConnect() == 0, "client connects");
        unsigned char buf[7] = {};
        auto start = clock_t::now();
        int result = sut.RecvPacket(buf, sizeof(buf));
        auto ms = elapsed_ms(start);
        server.join();

        check(result == WSAETIMEDOUT, "RecvTimeout=0 against a silent peer still fails, not hangs");
        check(ms < 250, "RecvTimeout=0 is a single non-blocking poll, not an infinite wait");
    }

    auto test_invalidated_connection_reports_not_a_timeout() -> void
    {
        loopback_peer peer;
        TMsgSocket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            peer.close_gracefully();
        });

        check(sut.SckConnect() == 0, "client connects");
        unsigned char buf[7] = {};
        sut.RecvPacket(buf, sizeof(buf)); // first failure invalidates (closes) the socket
        server.join();

        int result = sut.RecvPacket(buf, sizeof(buf));
        check(result != WSAETIMEDOUT, "a receive on an already-invalidated connection is not reported as 10060");
        check(result == WSAENOTCONN, "an invalidated connection reports its real socket state (WSAENOTCONN)");
    }

    auto test_reconnect_after_failure_succeeds() -> void
    {
        loopback_peer failing_peer;
        TMsgSocket sut;
        connect_sut(sut, failing_peer);

        std::thread failing_server([&]
        {
            failing_peer.accept_one();
            failing_peer.close_gracefully();
        });

        check(sut.SckConnect() == 0, "client connects to the first (failing) peer");
        unsigned char buf[7] = {};
        check(sut.RecvPacket(buf, sizeof(buf)) != 0, "first attempt fails as expected");
        failing_server.join();
        check(sut.Connected == false, "connection is invalidated after the failure");

        loopback_peer good_peer;
        connect_sut(sut, good_peer);
        std::thread good_server([&]
        {
            good_peer.accept_one();
            unsigned char payload[7] = { 9,9,9,9,9,9,9 };
            good_peer.send_bytes(payload, sizeof(payload));
        });

        check(sut.SckConnect() == 0, "a fresh SckConnect() succeeds after the earlier failure");
        int result = sut.RecvPacket(buf, sizeof(buf));
        good_server.join();

        check(result == 0, "reads normally again after reconnecting");
        check(buf[0] == 9, "payload from the new connection is correct");
    }

    //-------------------------------------------------------------------------------------------
    // TIsoTcpSocket::isoConnect() scenarios - exercises the shared header+body deadline and the
    // higher (ISO) layer on top of RecvPacket.
    //-------------------------------------------------------------------------------------------

    // Size of the fixed Connection Request telegram TIsoTcpSocket::BuildControlPDU() produces:
    // TPKT(4) + COTP header without params(7) + TSAP/PDU-size params(11).
    constexpr int CrFrameSize = int(sizeof(TTPKT)) + 7 + 11;

    // Turns a captured Connection Request into a valid Connection Confirm by flipping the single
    // PDUType byte - CheckPDU() does not otherwise distinguish CR/CC framing, so this produces a
    // real, correctly-lengthed CC frame without hand-building TSAP parameters.
    auto make_cc_from_cr(std::vector<unsigned char> cr) -> std::vector<unsigned char>
    {
        size_t const pdu_type_offset = sizeof(TTPKT) + offsetof(TCOTP_CO, PDUType);
        if (cr.size() > pdu_type_offset)
            cr[pdu_type_offset] = pdu_type_CC;
        return cr;
    }

    auto test_isoconnect_succeeds_with_full_response() -> void
    {
        loopback_peer peer;
        TIsoTcpSocket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            auto cr = peer.recv_exact(CrFrameSize);
            peer.send_bytes(make_cc_from_cr(cr));
        });

        int result = sut.isoConnect();
        server.join();

        check(result == 0, "isoConnect succeeds against a single-send valid Connection Confirm");
        check(sut.Connected == true, "Connected is true after a successful isoConnect");
    }

    auto test_isoconnect_succeeds_with_split_response() -> void
    {
        loopback_peer peer;
        TIsoTcpSocket sut;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            auto cr = peer.recv_exact(CrFrameSize);
            peer.send_split(make_cc_from_cr(cr), /*chunk*/2, /*delay_ms*/5);
        });

        int result = sut.isoConnect();
        server.join();

        check(result == 0, "isoConnect succeeds when the Connection Confirm arrives in many small sends");
        check(sut.Connected == true, "Connected is true after a successful split-delivery isoConnect");
    }

    auto test_isoconnect_peer_never_responds() -> void
    {
        loopback_peer peer;
        TIsoTcpSocket sut;
        sut.RecvTimeout = 300;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            // accepts TCP, never sends the Connection Confirm
        });

        int result = sut.isoConnect();
        server.join();

        check(result != 0, "isoConnect fails when the peer accepts TCP but never answers COTP");
        check(sut.Connected == false, "Connected stays false");
    }

    auto test_isoconnect_shared_deadline_not_doubled() -> void
    {
        loopback_peer peer;
        TIsoTcpSocket sut;
        sut.RecvTimeout = 400;
        connect_sut(sut, peer);

        std::thread server([&]
        {
            peer.accept_one();
            auto cr = peer.recv_exact(CrFrameSize);
            auto cc = make_cc_from_cr(cr);
            // Send only the TPKT header (4 bytes), then go silent: the COTP body never arrives.
            peer.send_bytes(cc.data(), (int)sizeof(TTPKT));
        });

        auto start = clock_t::now();
        int result = sut.isoConnect();
        auto ms = elapsed_ms(start);
        server.join();

        check(result != 0, "isoConnect fails when the header arrives but the body never does");
        // One RecvTimeout, not two (header timeout + body timeout): stay well under 2x.
        check(ms < (long long)(sut.RecvTimeout) * 3 / 2, "elapsed time is close to one RecvTimeout, not doubled across header+body");
    }

    // An unrecognized PDU type is detected right after the header is read, with a declared body
    // length of 0 (no payload advertised) but the peer still has more bytes queued behind it -
    // exactly the "oversized/invalid header leaves its body queued" shape from finding 1. The
    // connection must be invalidated so those extra bytes can never be misread as the next
    // request's header.
    auto test_isorecv_invalid_pdu_type_invalidates_connection() -> void
    {
        loopback_peer peer;
        TIsoTcpSocket sut;
        connect_sut(sut, peer);

        std::thread connect_server([&]
        {
            peer.accept_one();
            auto cr = peer.recv_exact(CrFrameSize);
            peer.send_bytes(make_cc_from_cr(cr));
        });
        check(sut.isoConnect() == 0, "setup: isoConnect succeeds");
        connect_server.join();
        check(sut.Connected == true, "setup: connection is established");

        std::thread bad_server([&]
        {
            unsigned char bad_header[DataHeaderSize] = {};
            bad_header[0] = isoTcpVersion;
            bad_header[1] = 0;
            bad_header[2] = 0;
            bad_header[3] = (unsigned char)DataHeaderSize; // TPKT length: header only, no payload
            bad_header[4] = (unsigned char)(sizeof(TCOTP_DT) - 1); // COTP HLength
            bad_header[5] = 0x00; // PDUType: not CR/DR/DT - unrecognized
            bad_header[6] = 0x00;
            peer.send_bytes(bad_header, sizeof(bad_header));

            // Bytes left on the wire behind the bad header: must never be read as a new header.
            unsigned char stale[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
            peer.send_bytes(stale, sizeof(stale));
        });

        unsigned char recv_buf[16] = {};
        int size = 0;
        int result = sut.isoRecvBuffer(recv_buf, size);
        bad_server.join();

        check(result != 0, "isoRecvBuffer fails for an unrecognized PDU type");
        check(sut.Connected == false, "the connection is invalidated rather than left open with a stale body queued");
    }

    //-------------------------------------------------------------------------------------------
    // Purge() bound (graceful disconnect must not be able to run forever against a streaming peer)
    //-------------------------------------------------------------------------------------------

    auto test_purge_is_bounded_against_streaming_peer() -> void
    {
        loopback_peer peer;
        purge_test_socket sut;
        connect_sut(sut, peer);

        std::atomic_bool stop_streaming{ false };
        std::thread server([&]
        {
            peer.accept_one();
            std::vector<unsigned char> chunk(1024, 0x41);
            while (!stop_streaming.load())
            {
                peer.send_bytes(chunk);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });

        check(sut.SckConnect() == 0, "client connects for the Purge bound test");
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // let some backlog build up

        auto start = clock_t::now();
        sut.Purge();
        auto ms = elapsed_ms(start);

        stop_streaming.store(true);
        server.join();

        check(ms < 1000, "Purge() against a continuously streaming peer completes within its time budget");
    }
}

int main()
{
    std::printf("Snap7 Task 03 receive-path loopback tests\n");

    run("full header/body received in one send", test_full_delivery_in_one_send);
    run("header and body split into many small sends", test_split_delivery_many_small_sends);
    run("peer closes before sending anything", test_peer_closes_before_sending);
    run("peer closes after 1 byte", [] { test_peer_closes_after_n_bytes(1); });
    run("peer closes after 3 bytes", [] { test_peer_closes_after_n_bytes(3); });
    run("peer closes after 4 bytes", [] { test_peer_closes_after_n_bytes(4); });
    run("peer closes after DataHeaderSize-1 bytes", [] { test_peer_closes_after_n_bytes((int)DataHeaderSize - 1); });
    run("peer remains open and silent until deadline", test_silent_peer_produces_timeout_near_recvtimeout);
    run("RecvTimeout=0 is a single non-blocking poll", test_zero_timeout_is_single_nonblocking_poll);
    run("a receive on an already-invalidated connection is not 10060", test_invalidated_connection_reports_not_a_timeout);
    run("a new connect after failure succeeds and reads normally", test_reconnect_after_failure_succeeds);
    run("isoConnect succeeds with a full single-send Connection Confirm", test_isoconnect_succeeds_with_full_response);
    run("isoConnect succeeds with a split Connection Confirm", test_isoconnect_succeeds_with_split_response);
    run("isoConnect fails when the peer never responds to COTP", test_isoconnect_peer_never_responds);
    run("isoConnect header+body share one deadline, not two", test_isoconnect_shared_deadline_not_doubled);
    run("an unrecognized PDU type invalidates the connection, not just fails one call", test_isorecv_invalid_pdu_type_invalidates_connection);
    run("Purge() is bounded against a continuously streaming peer", test_purge_is_bounded_against_streaming_peer);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
