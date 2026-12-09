//
// Loopback tests for Task 05 (response correlation: one total deadline, stale-frame budget,
// undersized/mismatched-response rejection) exercised directly against
// TSnap7MicroClient::ExchangeCorrelated (s7_micro_client.cpp/.h).
//
// These tests bypass the S7 connect/PDU-negotiation handshake entirely (that is covered by
// s7_peer.cpp's NegotiatePDULength, which now uses the same deadline-aware isoRecvBuffer/
// isoSendBuffer primitives - see the negotiation-specific checks in test_negotiate below) and
// instead drive ExchangeCorrelated on a raw connected TCP socket, scripting the peer with
// hand-built TPKT/COTP_DT frames. The content of the S7 payload beyond the common response
// header (P/PDUType/AB_EX/Sequence/ParLen/DataLen) is irrelevant to ExchangeCorrelated itself,
// so the scripted frames only fill in what it actually inspects; opReadArea/opWriteArea/
// opGetDateTime/opReadSZL layer their own additional field parsing on top and are exercised
// indirectly by construction (they all now route through ExchangeCorrelated).
//
#include "loopback_peer.h"
#include "../../../src/core/s7_micro_client.h"

#include <cstdio>
#include <cstring>
#include <thread>
#include <chrono>
#include <functional>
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

    // Exposes ExchangeCorrelated (protected in TSnap7MicroClient) and the raw request buffer
    // (PDUH_out, protected in TSnap7Peer) to the tests, and connects the raw TCP socket without
    // going through isoConnect/PDU negotiation - ExchangeCorrelated only needs FSocket connected
    // and Connected==true, both of which SckConnect() already establishes on success.
    class test_client final : public TSnap7MicroClient
    {
    public:
        auto connect_raw(loopback_peer const& peer) -> int
        {
            std::snprintf(RemoteAddress, sizeof(RemoteAddress), "127.0.0.1");
            RemotePort = peer.port();
            return SckConnect();
        }

        auto exchange(int& IsoSize, word ExpectedSeq, byte ExpectedPduType, word MaxDrops, int MinHeaderSize) -> int
        {
            return ExchangeCorrelated(IsoSize, ExpectedSeq, ExpectedPduType, MaxDrops, MinHeaderSize);
        }

        auto last_expected_sequence() const -> word { return LastExpectedSequence; }
        auto last_actual_sequence() const -> word { return LastActualSequence; }
        auto last_frame_drops() const -> word { return LastFrameDrops; }
    };

    // Builds one complete TPKT+COTP_DT S7 response frame carrying just the common response
    // header (P/PDUType/AB_EX/Sequence/ParLen/DataLen), padded with zero filler bytes up to
    // PayloadSize - which is all ExchangeCorrelated itself inspects.
    auto build_frame(byte pdu_type, word seq, int payload_size, byte marker = 0x32,
        word par_len = 0, word data_len = 0) -> std::vector<unsigned char>
    {
        std::vector<unsigned char> payload(payload_size, 0);
        if (payload_size >= 1) payload[0] = marker;
        if (payload_size >= 2) payload[1] = pdu_type;
        // AB_EX (bytes 2-3) left zero.
        if (payload_size >= 6)
        {
            // Sequence is compared byte-for-byte against what the caller wrote into the request
            // (never byte-swapped anywhere in s7_micro_client.cpp/s7_peer.cpp), so this test
            // writes it in the same raw host order a real PLC's echoed bytes would arrive in.
            std::memcpy(&payload[4], &seq, sizeof(seq));
        }
        if (payload_size >= 10)
        {
            payload[6] = (unsigned char)((par_len >> 8) & 0xFF);
            payload[7] = (unsigned char)(par_len & 0xFF);
            payload[8] = (unsigned char)((data_len >> 8) & 0xFF);
            payload[9] = (unsigned char)(data_len & 0xFF);
        }

        int const total = 4 /*TPKT*/ + 3 /*COTP_DT*/ + payload_size;
        std::vector<unsigned char> frame(total);
        frame[0] = 0x03; frame[1] = 0x00;
        frame[2] = (unsigned char)((total >> 8) & 0xFF);
        frame[3] = (unsigned char)(total & 0xFF);
        frame[4] = 0x02;  // COTP HLength
        frame[5] = 0xF0;  // PDUType DT
        frame[6] = 0x80;  // EoT_Num, End of Transmission set
        std::memcpy(&frame[7], payload.data(), payload_size);
        return frame;
    }

    const byte PDU_RESPONSE = 3; // PduType_response
    const byte PDU_USERDATA = 7; // PduType_userdata
    const int  HDR23 = 12;       // sizeof(TS7ResHeader23)

    auto put_be_word(std::vector<unsigned char>& bytes, size_t offset, word value) -> void
    {
        bytes[offset] = (unsigned char)((value >> 8) & 0xFF);
        bytes[offset + 1] = (unsigned char)(value & 0xFF);
    }

    auto wrap_s7_payload(std::vector<unsigned char> const& payload) -> std::vector<unsigned char>
    {
        int const total = 4 + 3 + (int)payload.size();
        std::vector<unsigned char> frame(total);
        frame[0] = 0x03; frame[1] = 0x00;
        frame[2] = (unsigned char)((total >> 8) & 0xFF);
        frame[3] = (unsigned char)(total & 0xFF);
        frame[4] = 0x02; frame[5] = 0xF0; frame[6] = 0x80;
        std::memcpy(frame.data() + 7, payload.data(), payload.size());
        return frame;
    }

    auto build_s7_response(byte pdu_type, word seq,
        std::vector<unsigned char> const& params,
        std::vector<unsigned char> const& data) -> std::vector<unsigned char>
    {
        int const header_size = pdu_type == PDU_RESPONSE ? 12 : 10;
        std::vector<unsigned char> payload(header_size + params.size() + data.size(), 0);
        payload[0] = 0x32;
        payload[1] = pdu_type;
        std::memcpy(payload.data() + 4, &seq, sizeof(seq));
        put_be_word(payload, 6, (word)params.size());
        put_be_word(payload, 8, (word)data.size());
        std::memcpy(payload.data() + header_size, params.data(), params.size());
        std::memcpy(payload.data() + header_size + params.size(), data.data(), data.size());
        return wrap_s7_payload(payload);
    }

    auto recv_tpkt(loopback_peer& peer) -> std::vector<unsigned char>
    {
        auto header = peer.recv_exact(4);
        if (header.size() != 4)
            return header;
        int const total = ((int)header[2] << 8) | header[3];
        auto body = peer.recv_exact(total - 4);
        header.insert(header.end(), body.begin(), body.end());
        return header;
    }

    auto request_sequence(std::vector<unsigned char> const& frame) -> word
    {
        word seq = 0;
        // TPKT(4) + COTP_DT(3) + S7 P/PDUType/AB_EX(4).
        if (frame.size() >= 13)
            std::memcpy(&seq, frame.data() + 11, sizeof(seq));
        return seq;
    }

    auto enable_one_drop(test_client& c, bool write) -> void
    {
        uint16_t drops = 1;
        c.SetParam(write ? p_u16_FrameDropsWrite : p_u16_FrameDropsRead, &drops);
        c.PDULength = 480; // raw-connect tests intentionally bypass PDU negotiation
    }

    auto build_szl_response(word seq, size_t op_data_size) -> std::vector<unsigned char>
    {
        std::vector<unsigned char> params(sizeof(TS7Params7), 0);
        std::vector<unsigned char> data(8 + op_data_size, 0);
        data[0] = 0xFF;
        data[1] = TS_ResOctet;
        put_be_word(data, 2, (word)(4 + op_data_size)); // ID/Index + copied SZL payload
        return build_s7_response(PDU_USERDATA, seq, params, data);
    }

    auto configure_full_connect(test_client& c, loopback_peer const& peer) -> void
    {
        uint16_t port = peer.port();
        int ping_timeout = 0;
        c.SetParam(p_u16_RemotePort, &port);
        c.SetParam(p_i32_PingTimeout, &ping_timeout);
    }

    auto serve_iso_connect(loopback_peer& peer) -> void
    {
        auto cr = recv_tpkt(peer);
        if (cr.size() > 5)
            cr[5] = pdu_type_CC;
        peer.send_bytes(cr);
    }

    auto negotiate_params(word pdu_length = 480) -> std::vector<unsigned char>
    {
        std::vector<unsigned char> params(sizeof(TResFunNegotiateParams), 0);
        params[0] = pduNegotiate;
        put_be_word(params, 6, pdu_length);
        return params;
    }

    //-------------------------------------------------------------------------------------------
    // ExchangeCorrelated only needs isoSendBuffer to have *something* valid-sized to send; the
    // request buffer's content is irrelevant to the correlation logic under test, so tests pass
    // a plain IsoSize (e.g. 10) without populating PDUH_out.
    //-------------------------------------------------------------------------------------------

    auto test_immediate_match() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 2000;

        std::thread server([&]
        {
            peer.accept_one();
            auto frame = build_frame(PDU_RESPONSE, 0x1234, HDR23);
            peer.send_bytes(frame);
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x1234, PDU_RESPONSE, /*MaxDrops*/0, HDR23);
        server.join();

        check(result == 0, "expected response accepted immediately");
        check(IsoSize == HDR23, "IsoSize is overwritten with the actual received payload size");
        check(c.Connected == true, "connection stays up after a clean exchange");
        check(c.last_frame_drops() == 0, "p_u16_LastFrameDrops is zero when nothing was dropped");
    }

    auto test_one_stale_then_expected() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 2000;

        std::thread server([&]
        {
            peer.accept_one();
            auto stale = build_frame(PDU_RESPONSE, 0x0001, HDR23);   // wrong sequence
            auto good  = build_frame(PDU_RESPONSE, 0x2222, HDR23);
            peer.send_bytes(stale);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            peer.send_bytes(good);
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x2222, PDU_RESPONSE, /*MaxDrops*/1, HDR23);
        server.join();

        check(result == 0, "one stale frame is dropped within budget and the expected frame wins");
        check(c.Connected == true, "connection stays up");
        check(c.last_expected_sequence() == 0x2222 && c.last_actual_sequence() == 0x0001,
            "the exact expected/actual stale sequence pair remains exposed for diagnostics");
        check(c.last_frame_drops() == 1,
            "p_u16_LastFrameDrops reflects the one stale frame even though the exchange succeeded");
    }

    auto test_exact_budget_then_expected() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 2000;
        word const N = 3;

        std::thread server([&]
        {
            peer.accept_one();
            for (word i = 0; i < N; ++i)
                peer.send_bytes(build_frame(PDU_RESPONSE, (word)(0xAA00 + i), HDR23));
            peer.send_bytes(build_frame(PDU_RESPONSE, 0x9999, HDR23));
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x9999, PDU_RESPONSE, N, HDR23);
        server.join();

        check(result == 0, "exactly N stale frames with budget N still succeeds");
        check(c.last_frame_drops() == N, "p_u16_LastFrameDrops reflects all N dropped frames on success");
    }

    auto test_budget_plus_one_fails() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 2000;
        word const N = 2;

        std::thread server([&]
        {
            peer.accept_one();
            for (word i = 0; i < N + 1; ++i)
                peer.send_bytes(build_frame(PDU_RESPONSE, (word)(0xBB00 + i), HDR23));
            // the expected frame is never sent - budget is exhausted first
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x9999, PDU_RESPONSE, N, HDR23);
        server.join();

        check(result == (int)errCliInvalidPlcAnswer, "N+1 stale frames against a budget of N fails");
        check(c.Connected == false, "the socket is force-closed once the drop budget is exhausted");
        check(c.last_frame_drops() == N + 1,
            "p_u16_LastFrameDrops reflects the drop count on the failing exchange too");
    }

    // A stale frame that arrives quickly must not grant the wait for the *next* frame a fresh
    // RecvTimeout: the expected frame, sent only after the original deadline has passed, must
    // still be treated as a timeout - proving the deadline is shared, not reset per drop.
    auto test_deadline_not_reset_per_drop() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 400;

        std::thread server([&]
        {
            peer.accept_one();
            peer.send_bytes(build_frame(PDU_RESPONSE, 0x0001, HDR23)); // stale, arrives almost instantly
            std::this_thread::sleep_for(std::chrono::milliseconds(600)); // past the 400ms deadline
            peer.send_bytes(build_frame(PDU_RESPONSE, 0x9999, HDR23));  // too late to matter
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        auto start = clock_t::now();
        int result = c.exchange(IsoSize, 0x9999, PDU_RESPONSE, /*MaxDrops*/5, HDR23);
        auto ms = elapsed_ms(start);
        server.join();

        check(result != 0, "the exchange fails once the shared deadline elapses");
        check(ms < 550, "elapsed time is bounded by one RecvTimeout plus slack, not stale-frame-count * RecvTimeout");
        check(c.Connected == false, "the socket is force-closed after the timeout");
    }

    auto test_undersized_response_rejected() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 2000;

        std::thread server([&]
        {
            peer.accept_one();
            peer.send_bytes(build_frame(PDU_RESPONSE, 0x1234, HDR23 - 4)); // complete frame, too small a header
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x1234, PDU_RESPONSE, 0, HDR23);
        server.join();

        check(result == (int)errCliInvalidPlcAnswer, "a complete but undersized response is rejected");
        check(c.Connected == false, "the socket is force-closed after an undersized response");
    }

    auto test_wrong_pdu_type_is_malformed() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 2000;

        std::thread server([&]
        {
            peer.accept_one();
            peer.send_bytes(build_frame(PDU_USERDATA, 0x1234, HDR23)); // right sequence, wrong PDU type
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x1234, PDU_RESPONSE, /*MaxDrops*/1, HDR23);
        server.join();

        check(result == (int)errCliInvalidPlcAnswer, "a matching-sequence wrong-PDU-type frame is malformed, not droppable");
        check(c.Connected == false, "wrong PDU type invalidates the stream");
    }

    auto test_invalid_marker_is_rejected() -> void
    {
        loopback_peer peer;
        test_client c;

        std::thread server([&]
        {
            peer.accept_one();
            peer.send_bytes(build_frame(PDU_RESPONSE, 0x1234, HDR23, /*marker*/0x31));
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x1234, PDU_RESPONSE, 0, HDR23);
        server.join();

        check(result == (int)errCliInvalidPlcAnswer, "an invalid S7 protocol marker is rejected");
        check(c.Connected == false, "invalid marker invalidates the stream");
    }

    auto test_claimed_lengths_beyond_payload_are_rejected() -> void
    {
        loopback_peer peer;
        test_client c;

        std::thread server([&]
        {
            peer.accept_one();
            // Header-only frame claiming two parameter bytes and four data bytes that did not arrive.
            peer.send_bytes(build_frame(PDU_RESPONSE, 0x1234, HDR23, 0x32, 2, 4));
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int result = c.exchange(IsoSize, 0x1234, PDU_RESPONSE, 0, HDR23);
        server.join();

        check(result == (int)errCliInvalidPlcAnswer, "ParLen/DataLen beyond actual payload are rejected");
        check(c.Connected == false, "invalid lengths invalidate the stream");
    }

    // After a timed-out/force-closed exchange, the same client object cannot be reused for a new
    // request without reconnecting: the transport layer already tore the socket down, so the
    // next attempt fails immediately rather than silently reading a stale response.
    auto test_timed_out_socket_cannot_serve_next_request() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 200;

        std::thread server([&]
        {
            peer.accept_one();
            // The response arrives only after the first request's deadline, on the old stream.
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            peer.send_bytes(build_frame(PDU_RESPONSE, 0x1111, HDR23));
        });

        check(c.connect_raw(peer) == 0, "raw connect succeeds");
        int IsoSize = 10;
        int first = c.exchange(IsoSize, 0x1111, PDU_RESPONSE, 0, HDR23);
        server.join();

        check(first != 0, "the first exchange times out");
        check(c.Connected == false, "the socket is force-closed after the timeout");

        int second = c.exchange(IsoSize, 0x2222, PDU_RESPONSE, 0, HDR23);
        check(second != 0, "a second exchange on the same (torn-down) client fails without reconnecting");
    }

    //-------------------------------------------------------------------------------------------
    // Supported PLS public operations. Each peer sends a structurally valid stale response first
    // and an expected response second. Success/data assertions prove the operation did not parse
    // the stale frame before ExchangeCorrelated selected the matching sequence.
    //-------------------------------------------------------------------------------------------

    auto test_db_read_uses_correlation() -> void
    {
        loopback_peer peer;
        test_client c;
        std::thread server([&]
        {
            peer.accept_one();
            word seq = request_sequence(recv_tpkt(peer));
            std::vector<unsigned char> params{ pduFuncRead, 1 };
            std::vector<unsigned char> stale_data{ 0xFF, TS_ResByte, 0x00, 0x08, 0x11 };
            std::vector<unsigned char> good_data { 0xFF, TS_ResByte, 0x00, 0x08, 0x5A };
            peer.send_bytes(build_s7_response(PDU_RESPONSE, (word)(seq + 1), params, stale_data));
            peer.send_bytes(build_s7_response(PDU_RESPONSE, seq, params, good_data));
        });

        check(c.connect_raw(peer) == 0, "DBRead raw connect succeeds");
        enable_one_drop(c, false);
        byte value = 0;
        int result = c.DBRead(1, 0, 1, &value);
        server.join();
        check(result == 0, "DBRead succeeds after one stale response");
        check(value == 0x5A, "DBRead returns data from the matching response, not the stale frame");
    }

    auto test_db_write_uses_correlation() -> void
    {
        loopback_peer peer;
        test_client c;
        std::thread server([&]
        {
            peer.accept_one();
            word seq = request_sequence(recv_tpkt(peer));
            std::vector<unsigned char> params{ pduFuncWrite, 1 };
            peer.send_bytes(build_s7_response(PDU_RESPONSE, (word)(seq + 1), params, { 0x05 }));
            peer.send_bytes(build_s7_response(PDU_RESPONSE, seq, params, { 0xFF }));
        });

        check(c.connect_raw(peer) == 0, "DBWrite raw connect succeeds");
        enable_one_drop(c, true);
        byte value = 0xA5;
        int result = c.DBWrite(1, 0, 1, &value);
        server.join();
        check(result == 0, "DBWrite accepts the normal one-item response after one stale frame");
    }

    auto valid_time_data() -> std::vector<unsigned char>
    {
        std::vector<unsigned char> data(sizeof(TResDataGetTime), 0);
        data[0] = 0xFF;
        data[1] = TS_ResOctet;
        put_be_word(data, 2, 10);
        data[6] = 0x26; data[7] = 0x08; data[8] = 0x25;
        data[9] = 0x12; data[10] = 0x34; data[11] = 0x56; data[13] = 0x02;
        return data;
    }

    auto test_plc_datetime_uses_correlation() -> void
    {
        loopback_peer peer;
        test_client c;
        std::thread server([&]
        {
            peer.accept_one();
            word seq = request_sequence(recv_tpkt(peer));
            std::vector<unsigned char> params(sizeof(TS7Params7), 0);
            auto stale = valid_time_data(); stale[0] = 0x05;
            peer.send_bytes(build_s7_response(PDU_USERDATA, (word)(seq + 1), params, stale));
            peer.send_bytes(build_s7_response(PDU_USERDATA, seq, params, valid_time_data()));
        });

        check(c.connect_raw(peer) == 0, "GetPlcDateTime raw connect succeeds");
        enable_one_drop(c, false);
        tm value{};
        int result = c.GetPlcDateTime(value);
        server.join();
        check(result == 0, "GetPlcDateTime succeeds after one stale response");
        check(value.tm_year == 126 && value.tm_mon == 7 && value.tm_mday == 25,
            "GetPlcDateTime parses the matching response");
    }

    auto test_cpu_info_uses_correlation() -> void
    {
        loopback_peer peer;
        test_client c;
        std::thread server([&]
        {
            peer.accept_one();
            word seq = request_sequence(recv_tpkt(peer));
            peer.send_bytes(build_szl_response((word)(seq + 1), 4));
            peer.send_bytes(build_szl_response(seq, 208));
        });

        check(c.connect_raw(peer) == 0, "GetCpuInfo raw connect succeeds");
        enable_one_drop(c, false);
        TS7CpuInfo value{};
        int result = c.GetCpuInfo(&value);
        server.join();
        check(result == 0, "GetCpuInfo succeeds using the matching SZL response");
    }

    auto test_cp_info_uses_correlation() -> void
    {
        loopback_peer peer;
        test_client c;
        std::thread server([&]
        {
            peer.accept_one();
            word seq = request_sequence(recv_tpkt(peer));
            peer.send_bytes(build_szl_response((word)(seq + 1), 4));
            peer.send_bytes(build_szl_response(seq, 18));
        });

        check(c.connect_raw(peer) == 0, "GetCpInfo raw connect succeeds");
        enable_one_drop(c, false);
        TS7CpInfo value{};
        int result = c.GetCpInfo(&value);
        server.join();
        check(result == 0, "GetCpInfo succeeds using the matching SZL response");
    }

    auto test_pdu_negotiation_validates_and_initializes_length() -> void
    {
        loopback_peer peer;
        test_client c;
        std::thread server([&]
        {
            peer.accept_one();
            serve_iso_connect(peer);
            word seq = request_sequence(recv_tpkt(peer));
            peer.send_bytes(build_s7_response(PDU_RESPONSE, seq, negotiate_params(), {}));
        });

        configure_full_connect(c, peer);
        int result = c.ConnectTo("127.0.0.1", 0, 2);
        server.join();
        check(result == 0, "valid PDU negotiation succeeds");
        check(c.PDULength == 480, "valid negotiation initializes PDULength from the response");
    }

    auto test_bad_pdu_negotiation_clears_length_and_connection() -> void
    {
        loopback_peer peer;
        test_client c;
        c.PDULength = 960; // prove a failed reconnect cannot retain an older negotiated value
        std::thread server([&]
        {
            peer.accept_one();
            serve_iso_connect(peer);
            word seq = request_sequence(recv_tpkt(peer));
            auto short_params = negotiate_params();
            short_params.pop_back(); // wrong response size and ParLen for negotiation
            peer.send_bytes(build_s7_response(PDU_RESPONSE, seq, short_params, {}));
        });

        configure_full_connect(c, peer);
        int result = c.ConnectTo("127.0.0.1", 0, 2);
        server.join();
        check(result == (int)errNegotiatingPDU, "malformed PDU negotiation is rejected");
        check(c.PDULength == 0, "failed negotiation does not retain an old/uninitialized PDULength");
        check(c.Connected == false, "malformed negotiation invalidates the connection");
    }

    auto test_unusable_pdu_negotiation_is_rejected() -> void
    {
        for (word pdu_length : { 0, 28, 481 })
        {
            loopback_peer peer;
            test_client c;
            std::thread server([&]
            {
                peer.accept_one();
                serve_iso_connect(peer);
                word seq = request_sequence(recv_tpkt(peer));
                peer.send_bytes(build_s7_response(PDU_RESPONSE, seq, negotiate_params(pdu_length), {}));
            });

            configure_full_connect(c, peer);
            int result = c.ConnectTo("127.0.0.1", 0, 2);
            server.join();
            check(result == (int)errNegotiatingPDU, "unusable PDU negotiation is rejected");
            check(c.PDULength == 0, "unusable negotiation leaves PDULength unset");
            check(!c.Connected, "unusable negotiation leaves the client disconnected");

            byte data{};
            check(c.DBRead(1002, 0, 1, &data) == (int)errNegotiatingPDU,
                "DB read after failed negotiation reports a missing session");
            check(c.DBWrite(1002, 0, 1, &data) == (int)errNegotiatingPDU,
                "DB write after failed negotiation reports a missing session");
        }
    }

    auto test_closed_session_reports_its_cause() -> void
    {
        loopback_peer peer;
        test_client c;
        c.RecvTimeout = 200;
        std::thread server([&]
        {
            peer.accept_one();
            serve_iso_connect(peer);
            word seq = request_sequence(recv_tpkt(peer));
            peer.send_bytes(build_s7_response(PDU_RESPONSE, seq, negotiate_params(), {}));
            recv_tpkt(peer); // the DB read that is never answered
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        });

        configure_full_connect(c, peer);
        check(c.ConnectTo("127.0.0.1", 0, 2) == 0, "closed-session connect succeeds");

        byte data{};
        int first = c.DBRead(1002, 0, 1, &data);
        server.join();
        longword const tcp_mask = 0x0000FFFF;
        check(first != 0 && (first & tcp_mask) != 0, "the unanswered read fails with a TCP error");
        check(!c.Connected, "the timeout closes the socket");

        int read = c.DBRead(1002, 0, 1, &data);
        check((read & errCliMask) == errCliSessionClosed, "a read on the closed session reports a closed session");
        check((read & tcp_mask) == (first & tcp_mask), "a read on the closed session keeps the TCP error of the timeout");

        int write = c.DBWrite(1002, 0, 1, &data);
        check((write & errCliMask) == errCliSessionClosed, "a write on the closed session reports a closed session");
        check((write & tcp_mask) == (first & tcp_mask), "a write on the closed session keeps the TCP error of the timeout");

        check(c.DBRead(1002, 0, 0, &data) == (int)errCliInvalidParams,
            "invalid parameters are reported before the closed session");

        c.Disconnect();
        check(c.ClosedCause == 0, "a deliberate disconnect clears the remembered cause");
    }
    auto test_plc_size_refusal_retains_pdu_size_error() -> void
    {
        loopback_peer peer;
        test_client c;
        std::thread server([&]
        {
            peer.accept_one();
            word seq = request_sequence(recv_tpkt(peer));
            auto frame = build_s7_response(PDU_RESPONSE, seq, {}, {});
            // Error is the last word of the 12-byte response header, after the 7-byte TPKT/COTP header.
            put_be_word(frame, 17, Code7DataOverPDU);
            peer.send_bytes(frame);
        });

        check(c.connect_raw(peer) == 0, "size-refusal raw connect succeeds");
        c.PDULength = 480;
        byte data{};
        int result = c.DBRead(1002, 0, 1, &data);
        server.join();
        check(result == (int)errCliSizeOverPDU, "a size refusal from the PLC retains the PDU size error");
    }
}

int main()
{
    std::printf("Snap7 Task 05 response-correlation loopback tests\n");

    run("expected response accepted immediately", test_immediate_match);
    run("one stale frame then expected", test_one_stale_then_expected);
    run("exactly N stale frames with budget N", test_exact_budget_then_expected);
    run("N+1 stale frames with budget N fails", test_budget_plus_one_fails);
    run("deadline is not reset per dropped frame", test_deadline_not_reset_per_drop);
    run("undersized complete response is rejected", test_undersized_response_rejected);
    run("wrong PDU type with matching sequence is malformed", test_wrong_pdu_type_is_malformed);
    run("invalid S7 protocol marker is rejected", test_invalid_marker_is_rejected);
    run("claimed ParLen/DataLen beyond actual payload are rejected", test_claimed_lengths_beyond_payload_are_rejected);
    run("a timed-out socket cannot serve the next request", test_timed_out_socket_cannot_serve_next_request);
    run("DBRead uses response correlation", test_db_read_uses_correlation);
    run("DBWrite uses response correlation", test_db_write_uses_correlation);
    run("GetPlcDateTime uses response correlation", test_plc_datetime_uses_correlation);
    run("GetCpuInfo uses response correlation", test_cpu_info_uses_correlation);
    run("GetCpInfo uses response correlation", test_cp_info_uses_correlation);
    run("valid PDU negotiation validates and initializes PDULength", test_pdu_negotiation_validates_and_initializes_length);
    run("malformed PDU negotiation clears length and connection", test_bad_pdu_negotiation_clears_length_and_connection);
    run("unusable PDU negotiation is rejected", test_unusable_pdu_negotiation_is_rejected);
    run("closed session reports the cause that closed it", test_closed_session_reports_its_cause);
    run("PLC PDU size refusal retains its error", test_plc_size_refusal_retains_pdu_size_error);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
