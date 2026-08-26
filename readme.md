# PLS-minimal Snap7

This repository is the Windows-only, synchronous Snap7 subset used by PLS.
It intentionally does not contain the upstream Snap7 server, partner, asynchronous
client, non-Windows builds, or language wrappers.

The DLL exports only the PLS ABI declared in
`release/wrappers/c-cpp/snap7_pls_minimal.h`:

- lifecycle and connection: `Cli_Create`, `Cli_Destroy`, `Cli_ConnectTo`;
- parameter/PDU access: `Cli_GetParam`, `Cli_SetParam`, `Cli_GetPduLength`;
- DB I/O: `Cli_DBRead`, `Cli_DBWrite`;
- diagnostics: `Cli_GetPlcDateTime`, `Cli_GetCpuInfo`, `Cli_GetCpInfo`.

## Build

Run `win-build.bat` from a Visual Studio 2026 developer-capable Windows machine.
It builds Debug and Release DLLs for x64 and x86 through
`build/windows/VS2022/VS2022.sln`. Build outputs are intentionally ignored.

`build/windows/VS2022Tests` contains focused transport and correlation regression
tests for the receive-timeout hardening. They are x64-only and are not part of the
normal production build.
