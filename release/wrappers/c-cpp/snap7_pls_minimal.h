/* PLS-private Snap7 client ABI.  The full public header remains snap7.h. */
#pragma once

#include <cstdint>
#include <ctime>

#if defined(_WIN32) || defined(_WIN64)
#define S7API __stdcall
#else
#define S7API
#endif

using byte = uint8_t;
using word = uint16_t;
using longword = uint32_t;
using S7Object = uintptr_t;

// The PLS error decoder deliberately preserves and classifies these wire values.
constexpr longword errIsoConnect = 0x00010000, errIsoDisconnect = 0x00020000;
constexpr longword errIsoInvalidPDU = 0x00030000, errIsoInvalidDataSize = 0x00040000;
constexpr longword errIsoNullPointer = 0x00050000, errIsoShortPacket = 0x00060000;
constexpr longword errIsoTooManyFragments = 0x00070000, errIsoPduOverflow = 0x00080000;
constexpr longword errIsoSendPacket = 0x00090000, errIsoRecvPacket = 0x000A0000;
constexpr longword errIsoInvalidParams = 0x000B0000;
constexpr longword errNegotiatingPDU = 0x00100000;
constexpr longword errCliInvalidParams = 0x00200000, errCliJobPending = 0x00300000;
constexpr longword errCliTooManyItems = 0x00400000, errCliInvalidWordLen = 0x00500000;
constexpr longword errCliPartialDataWritten = 0x00600000, errCliSizeOverPDU = 0x00700000;
constexpr longword errCliInvalidPlcAnswer = 0x00800000, errCliAddressOutOfRange = 0x00900000;
constexpr longword errCliInvalidTransportSize = 0x00A00000, errCliWriteDataSizeMismatch = 0x00B00000;
constexpr longword errCliItemNotAvailable = 0x00C00000, errCliInvalidValue = 0x00D00000;
constexpr longword errCliCannotStartPLC = 0x00E00000, errCliAlreadyRun = 0x00F00000;
constexpr longword errCliCannotStopPLC = 0x01000000, errCliCannotCopyRamToRom = 0x01100000;
constexpr longword errCliCannotCompress = 0x01200000, errCliAlreadyStop = 0x01300000;
constexpr longword errCliFunNotAvailable = 0x01400000, errCliUploadSequenceFailed = 0x01500000;
constexpr longword errCliInvalidDataSizeRecvd = 0x01600000, errCliInvalidBlockType = 0x01700000;
constexpr longword errCliInvalidBlockNumber = 0x01800000, errCliInvalidBlockSize = 0x01900000;
constexpr longword errCliDownloadSequenceFailed = 0x01A00000, errCliInsertRefused = 0x01B00000;
constexpr longword errCliDeleteRefused = 0x01C00000, errCliNeedPassword = 0x01D00000;
constexpr longword errCliInvalidPassword = 0x01E00000, errCliNoPasswordToSetOrClear = 0x01F00000;
constexpr longword errCliJobTimeout = 0x02000000, errCliPartialDataRead = 0x02100000;
constexpr longword errCliBufferTooSmall = 0x02200000, errCliFunctionRefused = 0x02300000;
constexpr longword errCliDestroying = 0x02400000, errCliInvalidParamNumber = 0x02500000;
constexpr longword errCliCannotChangeParam = 0x02600000, errCliSessionClosed = 0x02700000;

// Only parameters consumed by sps-manager and sps-diag are part of this ABI.
const int p_u16_RemotePort = 2;
const int p_i32_PingTimeout = 3;
const int p_i32_SendTimeout = 4;
const int p_i32_RecvTimeout = 5;
const int p_i32_PDURequest = 10;
const int p_u16_FrameDropsRead = 16;
const int p_u16_FrameDropsWrite = 17;
const int p_i32_ConnTimeout = 18;
const int p_u16_LastFrameDrops = 19;

#pragma pack(push, 1)
struct TS7CpuInfo
{
    char ModuleTypeName[33];
    char SerialNumber[25];
    char ASName[25];
    char Copyright[27];
    char ModuleName[25];
};

struct TS7CpInfo
{
    int MaxPduLengt;
    int MaxConnections;
    int MaxMpiRate;
    int MaxBusRate;
};
#pragma pack(pop)

extern "C"
{
    S7Object S7API Cli_Create();
    void S7API Cli_Destroy(S7Object* client);
    int S7API Cli_ConnectTo(S7Object client, const char* address, int rack, int slot);
    int S7API Cli_GetParam(S7Object client, int parameter, void* value);
    int S7API Cli_SetParam(S7Object client, int parameter, void* value);
    int S7API Cli_GetPduLength(S7Object client, int* requested, int* negotiated);
    int S7API Cli_DBRead(S7Object client, int db, int start, int size, void* data);
    int S7API Cli_DBWrite(S7Object client, int db, int start, int size, void* data);
    int S7API Cli_GetPlcDateTime(S7Object client, tm* date_time);
    int S7API Cli_GetCpuInfo(S7Object client, TS7CpuInfo* info);
    int S7API Cli_GetCpInfo(S7Object client, TS7CpInfo* info);
}
