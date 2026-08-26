/*=============================================================================|
|  PROJECT SNAP7                                                         1.4.3 |
|==============================================================================|
|  Copyright (C) 2013, 2025 Davide Nardella                                    |
|  All rights reserved.                                                        |
|==============================================================================|
|  SNAP7 is free software: you can redistribute it and/or modify               |
|  it under the terms of the Lesser GNU General Public License as published by |
|  the Free Software Foundation, either version 3 of the License, or           |
|  (at your option) any later version.                                         |
|=============================================================================*/
// Deliberately separate from snap7_libmain.cpp.  This DLL is a PLS-private,
// synchronous subset; the normal full Snap7 DLL remains source-compatible with
// upstream and continues to use TSnap7Client and its async worker machinery.

#include "s7_micro_client.h"
#include "s7_text.h" // errLibInvalidObject is part of the established C API contract.

#ifndef SNAP7_PLS_MINIMAL
#error SNAP7_PLS_MINIMAL must be defined for the PLS-minimal target.
#endif

typedef uintptr_t S7Object;

namespace
{
    auto client(S7Object object) -> TSnap7MicroClient*
    {
        return reinterpret_cast<TSnap7MicroClient*>(object);
    }
}

#ifdef OS_WINDOWS
BOOL APIENTRY DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    static_cast<void>(reason);
    return TRUE;
}
#endif

EXPORTSPEC S7Object S7API Cli_Create()
{
    return reinterpret_cast<S7Object>(new TSnap7MicroClient());
}

EXPORTSPEC void S7API Cli_Destroy(S7Object& object)
{
    if (object)
    {
        delete client(object);
        object = 0;
    }
}

EXPORTSPEC int S7API Cli_ConnectTo(S7Object object, const char* address, int rack, int slot)
{
    return object ? client(object)->ConnectTo(address, rack, slot) : errLibInvalidObject;
}

EXPORTSPEC int S7API Cli_GetParam(S7Object object, int parameter, void* value)
{
    return object ? client(object)->GetParam(parameter, value) : errLibInvalidObject;
}

EXPORTSPEC int S7API Cli_SetParam(S7Object object, int parameter, void* value)
{
    return object ? client(object)->SetParam(parameter, value) : errLibInvalidObject;
}

EXPORTSPEC int S7API Cli_GetPduLength(S7Object object, int& requested, int& negotiated)
{
    if (!object)
    {
        return errLibInvalidObject;
    }
    requested = client(object)->PDURequest;
    negotiated = client(object)->PDULength;
    return 0;
}

EXPORTSPEC int S7API Cli_DBRead(S7Object object, int db, int start, int size, void* data)
{
    return object ? client(object)->DBRead(db, start, size, data) : errLibInvalidObject;
}

EXPORTSPEC int S7API Cli_DBWrite(S7Object object, int db, int start, int size, void* data)
{
    return object ? client(object)->DBWrite(db, start, size, data) : errLibInvalidObject;
}

EXPORTSPEC int S7API Cli_GetPlcDateTime(S7Object object, tm& date_time)
{
    return object ? client(object)->GetPlcDateTime(date_time) : errLibInvalidObject;
}

EXPORTSPEC int S7API Cli_GetCpuInfo(S7Object object, TS7CpuInfo* info)
{
    return object ? client(object)->GetCpuInfo(info) : errLibInvalidObject;
}

EXPORTSPEC int S7API Cli_GetCpInfo(S7Object object, TS7CpInfo* info)
{
    return object ? client(object)->GetCpInfo(info) : errLibInvalidObject;
}
