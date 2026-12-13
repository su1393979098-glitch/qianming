#include "phys_mem.h"

#include "PhysMem.h"
#include "crsed_drv.h"
#include "gdrv.h"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace phys {
namespace {

std::recursive_mutex g_mx;

bool          g_driverOk  = false;                 // 驱动通道可用
Backend       g_backend   = Backend::None;
bool          g_attached  = false;
HANDLE        g_proc      = nullptr;               // 仅 UserMode 后端用
DWORD         g_pid       = 0;
uint64_t      g_base      = 0;
uint32_t      g_stamp     = 0;
uint64_t      g_lastAttachTry = 0;

char g_err[400] = "未初始化";

void SetErr(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_err, sizeof(g_err), _TRUNCATE, fmt, ap);
    va_end(ap);
    OutputDebugStringA("[phys] ");
    OutputDebugStringA(g_err);
    OutputDebugStringA("\n");
}

uint64_t NowMs() { return (uint64_t)GetTickCount64(); }

// ---------- 进程 / 模块枚举（Toolhelp，不碰目标句柄） ----------
bool SameName(const wchar_t* wide, const char* ansi) {
    char buf[MAX_PATH * 2] = {};
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, buf, (int)sizeof(buf) - 1, nullptr, nullptr);
    return _stricmp(buf, ansi) == 0;
}

DWORD ToolhelpPid(const char* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (SameName(pe.szExeFile, exeName)) { pid = pe.th32ProcessID; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

uint64_t ToolhelpModuleBase(DWORD pid, const char* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    MODULEENTRY32W me = {};
    me.dwSize = sizeof(me);
    uint64_t base = 0;
    if (Module32FirstW(snap, &me)) {
        do {
            if (SameName(me.szModule, exeName)) { base = (uint64_t)(uintptr_t)me.modBaseAddr; break; }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return base;
}

// ---------- 底层读写（按后端分发） ----------
bool ReadRaw(uint64_t addr, void* buf, size_t size) {
    if (!addr || !buf || !size) return false;
    if (g_backend == Backend::Crsd) {
        return crsd::Read(g_pid, addr, buf, size);
    }
    if (g_backend == Backend::Driver) {
        return PM_Read((DWORD64)addr, buf, size) ? true : false;
    }
    if (g_backend == Backend::Gdrv) {
        return gdrv::ReadProc(addr, buf, size);
    }
    if (g_backend == Backend::UserMode) {
        SIZE_T got = 0;
        if (ReadProcessMemory(g_proc, (LPCVOID)addr, buf, size, &got) && got == size) return true;
        return false;
    }
    return false;
}

bool WriteRaw(uint64_t addr, const void* buf, size_t size) {
    if (!addr || !buf || !size) return false;
    if (g_backend == Backend::Crsd) {
        return crsd::Write(g_pid, addr, buf, size);
    }
    if (g_backend == Backend::Driver) {
        return PM_Write((DWORD64)addr, const_cast<void*>(buf), size) ? true : false;
    }
    if (g_backend == Backend::Gdrv) {
        return gdrv::WriteProc(addr, buf, size);
    }
    if (g_backend == Backend::UserMode) {
        SIZE_T put = 0;
        if (WriteProcessMemory(g_proc, (LPVOID)addr, buf, size, &put) && put == size) return true;
        return false;
    }
    return false;
}

void DetachLocked() {
    if (g_proc) { CloseHandle(g_proc); g_proc = nullptr; }
    crsd::Shutdown();
    gdrv::Detach();
    g_attached = false;
    g_pid = 0;
    g_base = 0;
    g_stamp = 0;
    g_backend = Backend::None;
}

// PE TimeDateStamp：base+0x3C → e_lfanew → +0x08
uint32_t ReadStampLocked(uint64_t base) {
    unsigned char hdr[0x400] = {};
    if (!ReadRaw(base, hdr, sizeof(hdr))) return 0;
    if (hdr[0] != 'M' || hdr[1] != 'Z') return 0;
    uint32_t lfanew = 0;
    memcpy(&lfanew, hdr + 0x3C, 4);
    // 用减法避免 lfanew + 12 溢出回绕
    if (lfanew < 0x40 || lfanew > sizeof(hdr) - 12) return 0;
    if (hdr[lfanew] != 'P' || hdr[lfanew + 1] != 'E') return 0;
    uint32_t stamp = 0;
    memcpy(&stamp, hdr + lfanew + 8, 4);
    return stamp;
}

} // namespace

// ---------------------------------------------------------------------------
bool Loaded() { return g_driverOk; }
bool Attached() { return g_attached; }
unsigned long Pid() { return g_pid; }
uint64_t Base() { return g_base; }
uint32_t ClientStamp() { return g_stamp; }
Backend CurrentBackend() { return g_backend; }
const char* LastError() { return g_err; }

const char* BackendName() {
    switch (g_backend) {
    case Backend::Crsd:     return "crsed 驱动（WinCacheMgr IOCTL）";
    case Backend::Driver:   return "驱动通道（PhysMem 内核读）";
    case Backend::Gdrv:     return "gdrv 页走查（BYOVD，无句柄）";
    case Backend::UserMode: return "用户态（OpenProcess）";
    default:                return "无";
    }
}

bool LoadDriver(const char* service) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (g_driverOk) return true;

    PM_SetQuiet(true);

    // 实测能起来的名字是 "CR3Driver"；"DirectXCache" 做兜底重试。
    // 注意：即使 PM_Load 失败也不致命 —— Attach() 会退回用户态通道。
    const char* primary = (service && *service) ? service : "CR3Driver";
    bool ok = PM_Load(primary) ? true : false;

    if (!ok && _stricmp(primary, "DirectXCache") != 0) {
        ok = PM_Load("DirectXCache") ? true : false;
        if (ok) {
            g_driverOk = true;
            SetErr("驱动通道就绪（service=DirectXCache）");
            return true;
        }
    }

    if (!ok) {
        SetErr("PM_Load(%s) 失败：驱动被拦（常见原因：签名被微软吊销 → 代码完整性事件 3023；"
               "或没有管理员权限）。将自动改用用户态通道，游戏必须直开、不能带 BE。", primary);
        return false;
    }

    g_driverOk = true;
    SetErr("驱动通道就绪（service=%s）", primary);
    return true;
}

void Detach() {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    DetachLocked();
}

bool Attach(const char* exe) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    g_lastAttachTry = NowMs();
    DetachLocked();

    // 1) 找 pid：Toolhelp 优先（驱动不可用时也能用）
    DWORD pid = ToolhelpPid(exe);
    if (!pid && g_driverOk) pid = PM_GetPid(exe);
    if (!pid) {
        SetErr("找不到 %s（游戏没起？）", exe);
        return false;
    }

    uint64_t base = 0;
    bool usedKernel = false;

    // 1) 优先用我们自己的驱动（crsed_rw.sys）——干净、无句柄
    if (!usedKernel && crsd::EnsureReady()) {
        uint64_t b = ToolhelpModuleBase(pid, exe);
        if (!b && gdrv::EnsureReady() && gdrv::Attach(pid)) b = gdrv::ImageBase();  // 只借它拿基址
        if (b) {
            unsigned char mz[2] = {};
            if (crsd::Read(pid, b, mz, sizeof(mz)) && mz[0] == 'M' && mz[1] == 'Z') {
                g_backend = Backend::Crsd;
                base = b;
                usedKernel = true;
            }
        }
    }

    // 2) R3 / PhysMem 驱动后端
    if (!usedKernel && g_driverOk) {
        if (PM_Attach(pid)) {
            const uint64_t b = PM_GetMainModuleBase(pid);
            if (b) { base = b; usedKernel = true; }
        }
    }

    // 3) 再不行上 gdrv（BYOVD + 页走查，仍然不建进程句柄）
    if (!usedKernel) {
        if (gdrv::EnsureReady() && gdrv::Attach(pid)) {
            g_backend = Backend::Gdrv;
            base = gdrv::ImageBase();
            if (!base) base = ToolhelpModuleBase(pid, exe);
            if (base) usedKernel = true;
        }
    }

    // 4) 内核通道都不行就退回用户态
    if (!usedKernel) {
        HANDLE h = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                               PROCESS_QUERY_INFORMATION, FALSE, pid);
        if (!h) {
            const DWORD e = GetLastError();
            SetErr("OpenProcess 失败 (err=%lu)。若游戏是经 cuisine_royale_BE.exe 启动的，"
                   "BEDaisy 会剥掉句柄权限 —— 请直开 win64\\cuisine_royale.exe。", e);
            return false;
        }
        g_proc = h;
        g_backend = Backend::UserMode;
        base = ToolhelpModuleBase(pid, exe);
        if (!base) {
            SetErr("模块枚举失败：取不到 %s 的基址", exe);
            DetachLocked();
            return false;
        }
    } else if (g_backend == Backend::None) {
        g_backend = Backend::Driver;   // R3 通道成功的情况
    }

    // 4) MZ 自检（通道真的能读）
    unsigned char mz[2] = {};
    if (!ReadRaw(base, mz, sizeof(mz)) || mz[0] != 'M' || mz[1] != 'Z') {
        SetErr("基址 0x%llX 读不到 MZ —— 通道不通（%s）", (unsigned long long)base, BackendName());
        DetachLocked();
        return false;
    }

    g_pid = pid;
    g_base = base;
    g_stamp = ReadStampLocked(base);
    g_attached = true;

    SetErr("已附加 pid=%lu base=0x%llX stamp=0x%08X（%s）",
           pid, (unsigned long long)base, g_stamp, BackendName());
    return true;
}

bool EnsureAttached(const char* exe) {
    std::lock_guard<std::recursive_mutex> lk(g_mx);

    if (g_attached) {
        DWORD cur = ToolhelpPid(exe);
        if (!cur && g_driverOk) cur = PM_GetPid(exe);

        if (cur && cur == g_pid) return true;

        // 枚举不到进程（BE 会过滤）不代表它没活着：先用通道读一下 MZ 验证
        if (!cur) {
            unsigned char mz[2] = {};
            if (ReadRaw(g_base, mz, sizeof(mz)) && mz[0] == 'M' && mz[1] == 'Z') return true;
        }

        DetachLocked();
        SetErr("进程变了/读不通，重新附加");
    }

    if (NowMs() - g_lastAttachTry < 1500) return false;
    return Attach(exe);
}

bool Read(uint64_t addr, void* buf, size_t size) {
    if (!addr || !buf || !size) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (!g_attached) return false;
    return ReadRaw(addr, buf, size);
}

bool Write(uint64_t addr, const void* buf, size_t size) {
    if (!addr || !buf || !size) return false;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (!g_attached) return false;
    return WriteRaw(addr, buf, size);
}

void ReadBatch(std::vector<BatchItem>& items) {
    if (items.empty()) return;
    std::lock_guard<std::recursive_mutex> lk(g_mx);
    if (!g_attached) return;

    // 用户态后端没有批量接口，逐条读（地址数量已经在上层压过）
    if (g_backend != Backend::Driver) {
        for (size_t i = 0; i < items.size(); ++i)
            items[i].ok = ReadRaw(items[i].addr, items[i].buf, items[i].size);
        return;
    }

    const size_t kChunk = 64;
    std::vector<DWORD64> addrs;
    std::vector<SIZE_T>  sizes;
    std::vector<void*>   bufs;
    addrs.reserve(kChunk);
    sizes.reserve(kChunk);
    bufs.reserve(kChunk);

    size_t i = 0;
    while (i < items.size()) {
        const size_t n = (items.size() - i < kChunk) ? (items.size() - i) : kChunk;
        addrs.clear();
        sizes.clear();
        bufs.clear();
        for (size_t k = 0; k < n; ++k) {
            addrs.push_back((DWORD64)items[i + k].addr);
            sizes.push_back((SIZE_T)items[i + k].size);
            bufs.push_back(items[i + k].buf);
        }

        if (PM_ReadBatch(addrs.data(), sizes.data(), bufs.data(), (int)n)) {
            for (size_t k = 0; k < n; ++k) items[i + k].ok = true;
        } else {
            // 批量接口挂了就逐条来，保证扫描还能跑
            for (size_t k = 0; k < n; ++k)
                items[i + k].ok = PM_Read(addrs[k], bufs[k], sizes[k]) ? true : false;
        }
        i += n;
    }
}

} // namespace phys
