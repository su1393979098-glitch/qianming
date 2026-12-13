#include "crsed_drv.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

namespace crsd {
namespace {

// CTL_CODE(FILE_DEVICE_UNKNOWN=0x22, 0x801/0x802, METHOD_BUFFERED=0, FILE_ANY_ACCESS=0)
constexpr DWORD kIoctlRead  = 0x222004;
constexpr DWORD kIoctlWrite = 0x222008;

constexpr size_t kHdrSize   = 24;            // { u32 pid; u32 flags; u64 va; u64 size }
constexpr size_t kMaxXfer   = 1024 * 1024;   // 和驱动里的 RW_MAX_XFER 对齐
constexpr const char* kDevicePath = "\\\\.\\WinCacheMgr";
constexpr const char* kSysName    = "crsed_rw.sys";

HANDLE g_dev = INVALID_HANDLE_VALUE;
bool   g_ready = false;
char   g_err[400] = "未初始化";
char   g_serviceName[64] = { 0 };
char   g_sysPath[260] = { 0 };
bool   g_installedByUs = false;

void SetErr(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_err, sizeof(g_err), _TRUNCATE, fmt, ap);
    va_end(ap);
    OutputDebugStringA("[crsd] ");
    OutputDebugStringA(g_err);
    OutputDebugStringA("\n");
}

bool OpenDevice() {
    if (g_dev != INVALID_HANDLE_VALUE) return true;
    g_dev = CreateFileA(kDevicePath, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    return g_dev != INVALID_HANDLE_VALUE;
}

// exe 同目录下找 crsed_rw.sys
bool FindSysBesideExe() {
    char exePath[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exePath, MAX_PATH)) return false;
    char* slash = strrchr(exePath, '\\');
    if (!slash) return false;
    slash[1] = 0;

    char cand[MAX_PATH] = {};
    _snprintf_s(cand, sizeof(cand), _TRUNCATE, "%s%s", exePath, kSysName);
    if (GetFileAttributesA(cand) == INVALID_FILE_ATTRIBUTES) {
        // 再试上一级（bin\Release\ 跑的时候，驱动可能放在工程根）
        _snprintf_s(cand, sizeof(cand), _TRUNCATE, "%s..\\..\\%s", exePath, kSysName);
        if (GetFileAttributesA(cand) == INVALID_FILE_ATTRIBUTES) return false;
    }
    if (!GetFullPathNameA(cand, sizeof(g_sysPath), g_sysPath, nullptr)) return false;
    return true;
}

bool InstallService() {
    if (!g_sysPath[0] && !FindSysBesideExe()) {
        SetErr("打不开设备 %s，也没在 exe 旁边找到 %s", kDevicePath, kSysName);
        return false;
    }

    const DWORD tick = GetTickCount();
    _snprintf_s(g_serviceName, sizeof(g_serviceName), _TRUNCATE, "CrsedRw%04lX", tick & 0xFFFF);

    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        SetErr("OpenSCManager 失败（不是管理员？err=%lu）", GetLastError());
        return false;
    }

    SC_HANDLE svc = CreateServiceA(scm, g_serviceName, g_serviceName, SERVICE_ALL_ACCESS,
                                   SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
                                   SERVICE_ERROR_IGNORE, g_sysPath,
                                   nullptr, nullptr, nullptr, nullptr, nullptr);
    bool ok = false;
    if (svc) {
        if (StartServiceA(svc, 0, nullptr)) ok = true;
        else if (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) ok = true;
        CloseServiceHandle(svc);
    } else {
        SetErr("CreateService 失败 (err=%lu)，驱动文件: %s", GetLastError(), g_sysPath);
    }
    CloseServiceHandle(scm);

    if (!ok) {
        // 起不来就清掉服务，别留垃圾
        SC_HANDLE scm2 = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (scm2) {
            SC_HANDLE s2 = OpenServiceA(scm2, g_serviceName, DELETE);
            if (s2) { DeleteService(s2); CloseServiceHandle(s2); }
            CloseServiceHandle(scm2);
        }
        return false;
    }

    g_installedByUs = true;
    return true;
}

} // namespace

bool Ready() { return g_ready; }
const char* LastError() { return g_err; }

Info GetInfo() {
    Info i;
    i.deviceOpen = (g_dev != INVALID_HANDLE_VALUE);
    i.installedService = g_installedByUs;
    strncpy_s(i.serviceName, g_serviceName[0] ? g_serviceName : "CrsedRw", _TRUNCATE);
    strncpy_s(i.sysPath, g_sysPath, _TRUNCATE);
    return i;
}

bool EnsureReady() {
    if (g_ready) return true;

    if (OpenDevice()) {
        g_ready = true;
        SetErr("crsed 驱动设备已打开（%s）", kDevicePath);
        return true;
    }

    if (InstallService()) {
        for (int i = 0; i < 40; ++i) {
            if (OpenDevice()) {
                g_ready = true;
                SetErr("crsed 驱动服务已启动（%s），设备打开", g_serviceName);
                return true;
            }
            Sleep(50);
        }
    }

    SetErr("crsed 驱动不可用：%s（签名没过 / 没开 testsigning / 文件不在 exe 同目录）", g_err);
    return false;
}

bool Read(uint32_t pid, uint64_t va, void* buf, size_t len) {
    if (g_dev == INVALID_HANDLE_VALUE || !buf || !len) return false;
    if (len > kMaxXfer) return false;

    std::vector<unsigned char> io(kHdrSize + len, 0);
    uint32_t flags = 0;
    memcpy(io.data() + 0, &pid, 4);
    memcpy(io.data() + 4, &flags, 4);
    memcpy(io.data() + 8, &va, 8);
    const uint64_t size = (uint64_t)len;
    memcpy(io.data() + 16, &size, 8);

    DWORD ret = 0;
    const DWORD cap = (DWORD)io.size();
    if (!DeviceIoControl(g_dev, kIoctlRead, io.data(), cap, io.data(), cap, &ret, nullptr)) {
        return false;
    }
    if (ret < kHdrSize + len) return false;
    memcpy(buf, io.data() + kHdrSize, len);
    return true;
}

bool Write(uint32_t pid, uint64_t va, const void* buf, size_t len) {
    if (g_dev == INVALID_HANDLE_VALUE || !buf || !len) return false;
    if (len > kMaxXfer) return false;

    std::vector<unsigned char> io(kHdrSize + len, 0);
    uint32_t flags = 0;
    memcpy(io.data() + 0, &pid, 4);
    memcpy(io.data() + 4, &flags, 4);
    memcpy(io.data() + 8, &va, 8);
    const uint64_t size = (uint64_t)len;
    memcpy(io.data() + 16, &size, 8);
    memcpy(io.data() + kHdrSize, buf, len);

    DWORD ret = 0;
    const DWORD cap = (DWORD)io.size();
    return DeviceIoControl(g_dev, kIoctlWrite, io.data(), cap, io.data(), cap, &ret, nullptr) != FALSE;
}

void Shutdown() {
    if (g_dev != INVALID_HANDLE_VALUE) {
        CloseHandle(g_dev);
        g_dev = INVALID_HANDLE_VALUE;
    }
    // 服务是我们装的也不主动删 —— 那是你的驱动，下次还要用；
    // 想清理就手动 sc stop/delete，或者用 driver/README.md 里的命令。
    g_ready = false;
}

} // namespace crsd
