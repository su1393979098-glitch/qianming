#pragma once
#include <windows.h>

#pragma comment(lib, "advapi32.lib")

typedef struct _REG_DIAG {
    DWORD   pid;
    DWORD64 address;
    DWORD   mbiNtStatus;
    DWORD   mbiState;
    DWORD   mbiProtect;
    DWORD   mbiType;
    DWORD64 mbiBase;
    DWORD64 mbiSize;
    DWORD64 cr3EP;
    DWORD64 cr3Live;
    DWORD   walkCode;
    DWORD64 pml4e;
    DWORD64 pdpte;
    DWORD64 pde;
    DWORD64 pte;
    DWORD64 pa;
    DWORD   peekStatus;
    BYTE    peek[32];
    DWORD   readWalk;
    DWORD   sizeWalk;
    BYTE    peekWalk[32];
    DWORD   readMm;
    DWORD   sizeMm;
    BYTE    peekMm[32];
    DWORD   readAttach;
    DWORD   sizeAttach;
    BYTE    peekAttach[32];
    DWORD   mapNameStatus;
    WCHAR   mapName[512];
} REG_DIAG;

bool PM_Load(const char* svcName = "DirectXCache");
bool PM_Unload();
bool PM_Attach(DWORD pid);
bool PM_Read(DWORD64 address, void* buffer, SIZE_T size);
bool PM_Write(DWORD64 address, void* buffer, SIZE_T size);
bool PM_Diag(DWORD64 address, REG_DIAG* out);
bool PM_Protect(DWORD64 address, SIZE_T size, DWORD newProtect, DWORD64* outBase = NULL, DWORD* outOldProtect = NULL);
void PM_SetQuiet(bool quiet);
bool PM_ReadBatch(DWORD64* addresses, SIZE_T* sizes, void** buffers, int count);

template<typename T>
T PM_Read(DWORD64 address) {
    T value = {};
    PM_Read(address, &value, sizeof(T));
    return value;
}

template<typename T>
bool PM_Write(DWORD64 address, T value) {
    return PM_Write(address, &value, sizeof(T));
}

DWORD64 PM_AllocMemory(SIZE_T size, DWORD protect = 0x40, DWORD allocType = 0x3000, DWORD64 baseAddress = 0);
DWORD PM_GetPid(const char* processName);
DWORD64 PM_GetModuleBase(DWORD pid, const char* moduleName);
DWORD64 PM_GetMainModuleBase(DWORD pid);
