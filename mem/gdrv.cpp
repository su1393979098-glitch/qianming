#include "gdrv.h"

#include "gdrv_sys.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace gdrv {
namespace {

// ---------------------------------------------------------------- 常量
constexpr DWORD IOCTL_MAP_PHYS   = 0xC3502004;
constexpr DWORD IOCTL_UNMAP_PHYS = 0xC3502008;
constexpr DWORD IOCTL_MSR        = 0xC3502580;
constexpr DWORD IOCTL_MAP_IO     = 0xC3502840;
constexpr DWORD IOCTL_UNMAP_IO   = 0xC3502844;

// EPROCESS 偏移（Win10 19041-19045 / Win11 21H2-23H2 x64）
constexpr uint32_t OFF_UNIQUE_PID   = 0x440;
constexpr uint32_t OFF_ACTIVE_LINKS = 0x448;
constexpr uint32_t OFF_DTB          = 0x028;
constexpr uint32_t OFF_PEB          = 0x550;

constexpr uint64_t PFN_MASK = 0x000FFFFFFFFFF000ULL;
constexpr uint64_t MAX_PHYS = 0x10000000000ULL;   // 1TB 健全性上限

constexpr DWORD MSR_LSTAR = 0xC0000082;

// ---------------------------------------------------------------- 状态
HANDLE g_dev = INVALID_HANDLE_VALUE;
bool   g_ready = false;
char   g_err[512] = "未初始化";

struct Slot {
    uint64_t pa = 0;
    uint64_t userVa = 0;
    bool     viaMapMem = true;
    uint32_t stamp = 0;
};
constexpr int kSlots = 192;
Slot     g_slots[kSlots];
uint32_t g_stamp = 0;

struct Walker {
    uint64_t cr3 = 0;
    std::unordered_map<uint64_t, uint64_t> tlb;

    void Set(uint64_t v) {
        if (cr3 != v) { cr3 = v; tlb.clear(); }
    }
};

Walker g_sysWalk;
Walker g_procWalk;

uint64_t g_ntBase = 0;
uint64_t g_sysCr3 = 0;

uint32_t g_pid = 0;
uint64_t g_cr3 = 0;
uint64_t g_imageBase = 0;
bool     g_attached = false;

char g_serviceName[64] = { 0 };
char g_serviceFile[MAX_PATH] = { 0 };
bool g_installedByUs = false;

void SetErr(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(g_err, sizeof(g_err), _TRUNCATE, fmt, ap);
    va_end(ap);
    OutputDebugStringA("[gdrv] ");
    OutputDebugStringA(g_err);
    OutputDebugStringA("\n");
}

// ---------------------------------------------------------------- IOCTL
bool Ioctl(DWORD code, void* in, DWORD inLen, void* out, DWORD outLen) {
    if (g_dev == INVALID_HANDLE_VALUE) return false;
    DWORD ret = 0;
    return DeviceIoControl(g_dev, code, in, inLen, out, outLen, &ret, nullptr) != FALSE;
}

#pragma pack(push, 1)
struct MapPhysReq {
    uint32_t iface;
    uint32_t bus;
    uint64_t pa;
    uint32_t addrSpace;
    uint32_t size;
};   // 24 字节
#pragma pack(pop)

bool MapPhysSection(uint64_t pa, uint32_t size, uint64_t& userVa) {
    userVa = 0;
    MapPhysReq req{};
    req.iface = 0;
    req.bus = 0;
    req.pa = pa;
    req.addrSpace = 0;
    req.size = size;

    unsigned char out[24] = {};
    if (!Ioctl(IOCTL_MAP_PHYS, &req, (DWORD)sizeof(req), out, (DWORD)sizeof(out))) return false;
    memcpy(&userVa, out, 8);
    return userVa != 0;
}

bool UnmapPhysSection(uint64_t userVa) {
    if (!userVa) return false;
    uint64_t req = userVa;
    return Ioctl(IOCTL_UNMAP_PHYS, &req, (DWORD)sizeof(req), nullptr, 0);
}

bool MapIoUser(uint32_t pa32, uint32_t size, uint64_t& userVa) {
    userVa = 0;
    struct Req { uint32_t pa; uint32_t pad; uint32_t size; uint32_t pad2; } req{};
    req.pa = pa32;
    req.size = size;
    unsigned char out[16] = {};
    if (!Ioctl(IOCTL_MAP_IO, &req, (DWORD)sizeof(req), out, (DWORD)sizeof(out))) return false;
    memcpy(&userVa, out, 8);
    return userVa != 0;
}

bool UnmapIoUser(uint64_t userVa, uint32_t size) {
    if (!userVa) return false;
    struct Req { uint64_t va; uint32_t size; uint32_t pad; } req{};
    req.va = userVa;
    req.size = size;
    return Ioctl(IOCTL_UNMAP_IO, &req, (DWORD)sizeof(req), nullptr, 0);
}

bool ReadMsr(uint32_t msr, uint64_t& value) {
    value = 0;
    struct Req { uint32_t op; uint32_t msr; uint32_t pad[2]; } req{};
    req.op = 1;                    // 1 = rdmsr
    req.msr = msr;

    unsigned char out[16] = {};
    if (!Ioctl(IOCTL_MSR, &req, (DWORD)sizeof(req), out, (DWORD)sizeof(out))) return false;
    uint32_t lo = 0, hi = 0;
    memcpy(&lo, out + 8, 4);
    memcpy(&hi, out + 12, 4);
    value = ((uint64_t)hi << 32) | lo;
    return true;
}

// ---------------------------------------------------------------- 物理页映射
bool EnsureMappedPage(uint64_t pagePa, uint64_t& mapped) {
    mapped = 0;
    if (!pagePa) return false;

    for (int i = 0; i < kSlots; ++i) {
        if (g_slots[i].userVa && g_slots[i].pa == pagePa) {
            g_slots[i].stamp = ++g_stamp;
            mapped = g_slots[i].userVa;
            return true;
        }
    }

    uint64_t va = 0;
    bool viaMapMem = true;
    if (!MapPhysSection(pagePa, 0x1000, va)) {
        if (pagePa <= 0xFFFFF000ULL && MapIoUser((uint32_t)pagePa, 0x1000, va)) viaMapMem = false;
        else return false;
    }

    int victim = 0;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int i = 0; i < kSlots; ++i) {
        if (!g_slots[i].userVa) { victim = i; oldest = 0; break; }
        if (g_slots[i].stamp < oldest) { oldest = g_slots[i].stamp; victim = i; }
    }
    if (g_slots[victim].userVa) {
        if (g_slots[victim].viaMapMem) UnmapPhysSection(g_slots[victim].userVa);
        else UnmapIoUser(g_slots[victim].userVa, 0x1000);
        g_slots[victim].userVa = 0;
    }

    g_slots[victim].pa = pagePa;
    g_slots[victim].userVa = va;
    g_slots[victim].viaMapMem = viaMapMem;
    g_slots[victim].stamp = ++g_stamp;
    mapped = va;
    return true;
}

void FlushPageCache() {
    for (int i = 0; i < kSlots; ++i) {
        if (!g_slots[i].userVa) continue;
        if (g_slots[i].viaMapMem) UnmapPhysSection(g_slots[i].userVa);
        else UnmapIoUser(g_slots[i].userVa, 0x1000);
        g_slots[i].userVa = 0;
        g_slots[i].pa = 0;
    }
}

bool PhysRead(uint64_t pa, void* buf, size_t len) {
    unsigned char* out = (unsigned char*)buf;
    size_t done = 0;
    while (done < len) {
        const uint64_t cur = pa + done;
        const uint64_t pageBase = cur & ~0xFFFULL;
        const size_t pageOff = (size_t)(cur & 0xFFFULL);
        size_t chunk = 0x1000 - pageOff;
        if (chunk > len - done) chunk = len - done;

        uint64_t mapped = 0;
        if (!EnsureMappedPage(pageBase, mapped)) return false;
        memcpy(out + done, (const void*)(uintptr_t)(mapped + pageOff), chunk);
        done += chunk;
    }
    return true;
}

bool PhysWrite(uint64_t pa, const void* buf, size_t len) {
    const unsigned char* in = (const unsigned char*)buf;
    size_t done = 0;
    while (done < len) {
        const uint64_t cur = pa + done;
        const uint64_t pageBase = cur & ~0xFFFULL;
        const size_t pageOff = (size_t)(cur & 0xFFFULL);
        size_t chunk = 0x1000 - pageOff;
        if (chunk > len - done) chunk = len - done;

        uint64_t mapped = 0;
        if (!EnsureMappedPage(pageBase, mapped)) return false;
        memcpy((void*)(uintptr_t)(mapped + pageOff), in + done, chunk);
        done += chunk;
    }
    return true;
}

bool PhysQ(uint64_t pa, uint64_t& v) { return PhysRead(pa, &v, 8); }

// ---------------------------------------------------------------- 页走查
bool Translate(Walker& w, uint64_t va, uint64_t& pa) {
    pa = 0;
    if (!w.cr3) return false;

    const uint64_t vaPage = va & ~0xFFFULL;
    auto it = w.tlb.find(vaPage);
    if (it != w.tlb.end()) {
        pa = it->second + (va & 0xFFFULL);
        return true;
    }

    const uint64_t cr3Base = w.cr3 & ~0xFFFULL;
    if (!cr3Base || cr3Base >= MAX_PHYS) return false;

    uint64_t e = 0;
    if (!PhysQ(cr3Base + ((va >> 39) & 0x1FF) * 8, e)) return false;
    if ((e & 1) == 0) return false;
    uint64_t next = e & PFN_MASK;
    if (next >= MAX_PHYS) return false;

    if (!PhysQ(next + ((va >> 30) & 0x1FF) * 8, e)) return false;
    if ((e & 1) == 0) return false;
    if (e & 0x80) {
        pa = (e & 0x000FFFFFC0000000ULL) + (va & 0x3FFFFFFFULL);
        if (pa >= MAX_PHYS) return false;
        if (w.tlb.size() > 8192) w.tlb.clear();
        w.tlb[vaPage] = pa & ~0xFFFULL;
        return true;
    }
    next = e & PFN_MASK;
    if (next >= MAX_PHYS) return false;

    if (!PhysQ(next + ((va >> 21) & 0x1FF) * 8, e)) return false;
    if ((e & 1) == 0) return false;
    if (e & 0x80) {
        pa = (e & 0x000FFFFFFFE00000ULL) + (va & 0x1FFFFFULL);
        if (pa >= MAX_PHYS) return false;
        if (w.tlb.size() > 8192) w.tlb.clear();
        w.tlb[vaPage] = pa & ~0xFFFULL;
        return true;
    }
    next = e & PFN_MASK;
    if (next >= MAX_PHYS) return false;

    if (!PhysQ(next + ((va >> 12) & 0x1FF) * 8, e)) return false;
    const bool present = (e & 1) != 0;
    const bool transition = !present && (e & (1ULL << 11)) != 0 && (e & (1ULL << 10)) == 0;
    if (!present && !transition) return false;

    const uint64_t pagePa = e & PFN_MASK;
    if (!pagePa || pagePa >= MAX_PHYS) return false;
    pa = pagePa + (va & 0xFFFULL);
    if (present) {
        if (w.tlb.size() > 8192) w.tlb.clear();
        w.tlb[vaPage] = pagePa;
    }
    return true;
}

bool ReadVaWith(Walker& w, uint64_t va, void* buf, size_t len) {
    unsigned char* out = (unsigned char*)buf;
    size_t done = 0;
    while (done < len) {
        const uint64_t cur = va + done;
        uint64_t pa = 0;
        if (!Translate(w, cur, pa)) return false;
        size_t chunk = 0x1000 - (size_t)(cur & 0xFFFULL);
        if (chunk > len - done) chunk = len - done;
        if (!PhysRead(pa, out + done, chunk)) return false;
        done += chunk;
    }
    return true;
}

bool WriteVaWith(Walker& w, uint64_t va, const void* buf, size_t len) {
    const unsigned char* in = (const unsigned char*)buf;
    size_t done = 0;
    while (done < len) {
        const uint64_t cur = va + done;
        uint64_t pa = 0;
        if (!Translate(w, cur, pa)) return false;
        size_t chunk = 0x1000 - (size_t)(cur & 0xFFFULL);
        if (chunk > len - done) chunk = len - done;
        if (!PhysWrite(pa, in + done, chunk)) return false;
        done += chunk;
    }
    return true;
}

// ---------------------------------------------------------------- 磁盘导出表
bool ReadFileAll(const char* path, std::vector<unsigned char>& out) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return false;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return false; }
    out.resize((size_t)sz);
    const size_t got = fread(out.data(), 1, (size_t)sz, f);
    fclose(f);
    return got == (size_t)sz;
}

uint32_t ExportRvaFromDisk(const char* pePath, const char* exportName) {
    std::vector<unsigned char> img;
    if (!ReadFileAll(pePath, img)) return 0;
    if (img.size() < 0x200) return 0;
    if (img[0] != 'M' || img[1] != 'Z') return 0;

    uint32_t lfanew = 0;
    memcpy(&lfanew, img.data() + 0x3C, 4);
    if (lfanew + 0x100 > img.size()) return 0;
    if (img[lfanew] != 'P' || img[lfanew + 1] != 'E') return 0;

    const unsigned char* nt = img.data() + lfanew;
    uint16_t magic = 0;
    memcpy(&magic, nt + 0x18, 2);
    const bool pe32plus = (magic == 0x20B);

    uint32_t exportRva = 0, exportSize = 0;
    if (pe32plus) {
        memcpy(&exportRva, nt + 0x18 + 0x70, 4);
        memcpy(&exportSize, nt + 0x18 + 0x74, 4);
    } else {
        memcpy(&exportRva, nt + 0x18 + 0x60, 4);
        memcpy(&exportSize, nt + 0x18 + 0x64, 4);
    }
    if (!exportRva || !exportSize) return 0;

    uint16_t numSec = 0, optSize = 0;
    memcpy(&numSec, nt + 0x06, 2);
    memcpy(&optSize, nt + 0x14, 2);
    const size_t secOff = (size_t)lfanew + 0x18 + optSize;

    auto rvaToOff = [&](uint32_t rva) -> size_t {
        for (uint16_t i = 0; i < numSec; ++i) {
            const size_t base = secOff + (size_t)i * 40;
            if (base + 40 > img.size()) break;
            uint32_t vsize = 0, va = 0, rawPtr = 0;
            memcpy(&vsize, img.data() + base + 0x08, 4);
            memcpy(&va, img.data() + base + 0x0C, 4);
            memcpy(&rawPtr, img.data() + base + 0x14, 4);
            if (rva >= va && rva < va + vsize) return (size_t)rawPtr + (rva - va);
        }
        return 0;
    };

    const size_t expOff = rvaToOff(exportRva);
    if (!expOff || expOff + 40 > img.size()) return 0;

    uint32_t numNames = 0, funcsRva = 0, namesRva = 0, ordsRva = 0;
    memcpy(&numNames, img.data() + expOff + 24, 4);
    memcpy(&funcsRva, img.data() + expOff + 28, 4);
    memcpy(&namesRva, img.data() + expOff + 32, 4);
    memcpy(&ordsRva, img.data() + expOff + 36, 4);
    if (!numNames || numNames > 65535) return 0;

    const size_t namesOff = rvaToOff(namesRva);
    const size_t ordsOff = rvaToOff(ordsRva);
    const size_t funcsOff = rvaToOff(funcsRva);
    if (!namesOff || !ordsOff || !funcsOff) return 0;

    for (uint32_t i = 0; i < numNames; ++i) {
        const size_t rec = namesOff + (size_t)i * 4;
        if (rec + 4 > img.size()) return 0;
        uint32_t nameRva = 0;
        memcpy(&nameRva, img.data() + rec, 4);
        const size_t nameOff = rvaToOff(nameRva);
        if (!nameOff || nameOff >= img.size()) continue;
        if (_stricmp((const char*)(img.data() + nameOff), exportName) != 0) continue;

        const size_t ordRec = ordsOff + (size_t)i * 2;
        if (ordRec + 2 > img.size()) return 0;
        uint16_t ord = 0;
        memcpy(&ord, img.data() + ordRec, 2);

        const size_t funcRec = funcsOff + (size_t)ord * 4;
        if (funcRec + 4 > img.size()) return 0;
        uint32_t funcRva = 0;
        memcpy(&funcRva, img.data() + funcRec, 4);
        return funcRva;
    }
    return 0;
}

// ---------------------------------------------------------------- 内核引导
bool KernQ(uint64_t va, uint64_t& v) { return ReadVaWith(g_sysWalk, va, &v, 8); }
bool KernD(uint64_t va, uint32_t& v) { return ReadVaWith(g_sysWalk, va, &v, 4); }

bool BootstrapKernel() {
    if (g_ntBase && g_sysCr3) return true;

    uint64_t lstar = 0;
    if (!ReadMsr(MSR_LSTAR, lstar) || lstar < 0xFFFF800000000000ULL) {
        SetErr("rdmsr(IA32_LSTAR) 失败（驱动没真加载？）");
        return false;
    }

    unsigned char lowPage[0x1000] = {};
    if (!PhysRead(0x1000, lowPage, sizeof(lowPage))) {
        SetErr("读物理页 0x1000 失败（MAPMEM 不通）");
        return false;
    }

    Walker probe;
    for (int off = 0; off <= 0x300; off += 8) {
        uint64_t cand = 0;
        memcpy(&cand, lowPage + off, 8);
        if (cand < 0x1000ULL || cand >= 0x4000000000ULL) continue;
        if (cand & 0xFFFULL) continue;
        probe.Set(cand);
        uint64_t pa = 0;
        if (Translate(probe, lstar, pa)) { g_sysCr3 = cand; break; }
    }
    if (!g_sysCr3) {
        SetErr("物理 0x1000 里没找到 System CR3");
        return false;
    }
    g_sysWalk.Set(g_sysCr3);

    const uint64_t start = lstar & ~0xFFFFFULL;
    unsigned char hdr[0x400] = {};
    for (int mb = 0; mb < 32; ++mb) {
        const uint64_t cand = start - (uint64_t)mb * 0x100000ULL;
        if (!ReadVaWith(g_sysWalk, cand, hdr, sizeof(hdr))) continue;
        if (hdr[0] != 'M' || hdr[1] != 'Z') continue;
        uint32_t lf = 0;
        memcpy(&lf, hdr + 0x3C, 4);
        if (lf <= 0 || lf + 0x60 > sizeof(hdr)) continue;
        if (hdr[lf] != 'P' || hdr[lf + 1] != 'E') continue;
        uint32_t imgSz = 0;
        memcpy(&imgSz, hdr + lf + 0x50, 4);
        if (imgSz < 0x400000) continue;
        g_ntBase = cand;
        return true;
    }

    SetErr("从 LSTAR 往前 32MB 没找到 ntoskrnl");
    return false;
}

bool FindSystemEprocess(uint64_t& sysEp) {
    sysEp = 0;
    const uint32_t rva = ExportRvaFromDisk("C:\\Windows\\System32\\ntoskrnl.exe",
                                           "PsInitialSystemProcess");
    if (!rva) {
        SetErr("磁盘 ntoskrnl.exe 里找不到 PsInitialSystemProcess 导出");
        return false;
    }
    return KernQ(g_ntBase + rva, sysEp) && sysEp != 0;
}

bool FindEprocess(uint64_t sysEp, uint32_t pid, uint64_t& ep) {
    ep = 0;
    uint64_t cur = sysEp;
    for (int guard = 0; guard < 8192; ++guard) {
        if (!cur) return false;
        uint32_t id = 0;
        if (KernD(cur + OFF_UNIQUE_PID, id) && id == pid) { ep = cur; return true; }

        uint64_t flink = 0;
        if (!KernQ(cur + OFF_ACTIVE_LINKS, flink) || !flink) return false;
        const uint64_t next = flink - OFF_ACTIVE_LINKS;
        if (next == sysEp) return false;
        cur = next;
    }
    return false;
}

// ---------------------------------------------------------------- 设备 / 服务
bool TryOpenDevice() {
    if (g_dev != INVALID_HANDLE_VALUE) return true;
    g_dev = CreateFileA("\\\\.\\GIO", GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    return g_dev != INVALID_HANDLE_VALUE;
}

bool StartServiceByName(const char* name) {
    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    bool ok = false;
    SC_HANDLE svc = OpenServiceA(scm, name, SERVICE_START | SERVICE_QUERY_STATUS);
    if (svc) {
        if (StartServiceA(svc, 0, nullptr)) ok = true;
        else if (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) ok = true;
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return ok;
}

bool InstallFromBlob() {
    char tmpDir[MAX_PATH] = {};
    const DWORD n = GetTempPathA(MAX_PATH, tmpDir);
    if (!n || n >= MAX_PATH) return false;

    const DWORD tick = GetTickCount();
    char fileName[MAX_PATH] = {};
    _snprintf_s(fileName, sizeof(fileName), _TRUNCATE, "%sgdrv_%08lX.sys", tmpDir, tick);

    FILE* f = nullptr;
    if (fopen_s(&f, fileName, "wb") != 0 || !f) return false;
    const size_t wrote = fwrite(kGdrv64Sys, 1, (size_t)kGdrv64SysLen, f);
    fclose(f);
    if (wrote != (size_t)kGdrv64SysLen) { DeleteFileA(fileName); return false; }

    char svcName[64] = {};
    _snprintf_s(svcName, sizeof(svcName), _TRUNCATE, "Gdrv%08lX", tick);

    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        DeleteFileA(fileName);
        SetErr("OpenSCManager 失败（不是管理员？err=%lu）", GetLastError());
        return false;
    }

    SC_HANDLE svc = CreateServiceA(scm, svcName, svcName, SERVICE_ALL_ACCESS,
                                   SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
                                   SERVICE_ERROR_IGNORE, fileName,
                                   nullptr, nullptr, nullptr, nullptr, nullptr);
    bool ok = false;
    if (svc) {
        if (StartServiceA(svc, 0, nullptr)) ok = true;
        else if (GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) ok = true;
        CloseServiceHandle(svc);
    } else {
        SetErr("CreateService 失败 (err=%lu)", GetLastError());
    }
    CloseServiceHandle(scm);

    if (!ok) {
        SC_HANDLE scm2 = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (scm2) {
            SC_HANDLE s2 = OpenServiceA(scm2, svcName, DELETE);
            if (s2) { DeleteService(s2); CloseServiceHandle(s2); }
            CloseServiceHandle(scm2);
        }
        DeleteFileA(fileName);
        return false;
    }

    strncpy_s(g_serviceName, svcName, _TRUNCATE);
    strncpy_s(g_serviceFile, fileName, _TRUNCATE);
    g_installedByUs = true;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
bool Ready() { return g_ready; }
const char* LastError() { return g_err; }
bool Attached() { return g_attached; }
uint32_t Pid() { return g_pid; }
uint64_t Cr3() { return g_cr3; }
uint64_t ImageBase() { return g_imageBase; }
uint64_t Ntoskrnl() { return g_ntBase; }

Info GetInfo() {
    Info i;
    i.deviceOpen = (g_dev != INVALID_HANDLE_VALUE);
    i.ntoskrnl = g_ntBase;
    i.sysCr3 = g_sysCr3;
    i.procCr3 = g_cr3;
    i.imageBase = g_imageBase;
    const char* svc = g_serviceName[0] ? g_serviceName : (g_installedByUs ? "?" : "gdrv(已有)");
    strncpy_s(i.service, svc, _TRUNCATE);
    return i;
}

bool EnsureReady() {
    if (g_ready) return true;

    if (TryOpenDevice()) {
        g_ready = true;
        SetErr("gdrv 设备已打开（\\\\.\\GIO）");
        return true;
    }

    if (StartServiceByName("gdrv")) {
        for (int i = 0; i < 40; ++i) {
            if (TryOpenDevice()) {
                g_ready = true;
                SetErr("gdrv 服务已启动，设备打开");
                return true;
            }
            Sleep(50);
        }
    }

    if (InstallFromBlob()) {
        for (int i = 0; i < 60; ++i) {
            if (TryOpenDevice()) {
                g_ready = true;
                SetErr("用内嵌 gdrv64.sys 装服务成功，设备打开");
                return true;
            }
            Sleep(50);
        }
    }

    SetErr("gdrv 通道不可用：设备打不开、服务也起不来（管理员权限？服务被拦？）");
    return false;
}

bool Bootstrap() {
    if (!EnsureReady()) return false;
    return BootstrapKernel();
}

bool Attach(uint32_t pid) {
    g_attached = false;
    g_pid = 0;
    g_cr3 = 0;
    g_imageBase = 0;

    if (!EnsureReady()) return false;
    if (!BootstrapKernel()) return false;
    if (!pid) { SetErr("pid 为 0"); return false; }

    uint64_t sysEp = 0;
    if (!FindSystemEprocess(sysEp)) return false;

    uint64_t ep = 0;
    if (!FindEprocess(sysEp, pid, ep)) {
        SetErr("ActiveProcessLinks 里找不到 pid=%lu（EPROCESS 偏移可能不匹配本机版本）", pid);
        return false;
    }

    uint64_t cr3 = 0;
    if (!KernQ(ep + OFF_DTB, cr3) || !cr3) {
        SetErr("读 EPROCESS.DirectoryTableBase 失败");
        return false;
    }
    g_procWalk.Set(cr3 & ~0xFFFULL);
    g_cr3 = cr3;

    uint64_t peb = 0;
    if (KernQ(ep + OFF_PEB, peb) && peb) {
        uint64_t base = 0;
        if (ReadVaWith(g_procWalk, peb + 0x10, &base, 8)) g_imageBase = base;
    }

    unsigned char mz[2] = {};
    if (g_imageBase && ReadVaWith(g_procWalk, g_imageBase, mz, 2) && mz[0] == 'M' && mz[1] == 'Z') {
        g_pid = pid;
        g_attached = true;
        SetErr("已附加 pid=%lu CR3=0x%llX base=0x%llX（gdrv 页走查）",
               pid, (unsigned long long)g_cr3, (unsigned long long)g_imageBase);
        return true;
    }

    SetErr("找到进程但读 imageBase 的 MZ 失败（CR3=0x%llX base=0x%llX）",
           (unsigned long long)g_cr3, (unsigned long long)g_imageBase);
    return false;
}

bool ReadProc(uint64_t va, void* buf, size_t len) {
    if (!g_attached || !len) return false;
    return ReadVaWith(g_procWalk, va, buf, len);
}

bool WriteProc(uint64_t va, const void* buf, size_t len) {
    if (!g_attached || !len) return false;
    return WriteVaWith(g_procWalk, va, buf, len);
}

bool ReadKernel(uint64_t va, void* buf, size_t len) {
    if (!g_sysCr3 || !len) return false;
    return ReadVaWith(g_sysWalk, va, buf, len);
}

bool WriteKernel(uint64_t va, const void* buf, size_t len) {
    if (!g_sysCr3 || !len) return false;
    return WriteVaWith(g_sysWalk, va, buf, len);
}

bool ReadPhys(uint64_t pa, void* buf, size_t len) {
    return PhysRead(pa, buf, len);
}

bool WritePhys(uint64_t pa, const void* buf, size_t len) {
    return PhysWrite(pa, buf, len);
}

void Detach() {
    g_attached = false;
    g_pid = 0;
    g_cr3 = 0;
    g_imageBase = 0;
    g_procWalk.Set(0);
}

void Shutdown() {
    FlushPageCache();
    if (g_dev != INVALID_HANDLE_VALUE) {
        CloseHandle(g_dev);
        g_dev = INVALID_HANDLE_VALUE;
    }
    if (g_installedByUs && g_serviceName[0]) {
        SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (scm) {
            SC_HANDLE svc = OpenServiceA(scm, g_serviceName,
                                         SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
            if (svc) {
                SERVICE_STATUS st{};
                ControlService(svc, SERVICE_CONTROL_STOP, &st);
                DeleteService(svc);
                CloseServiceHandle(svc);
            }
            CloseServiceHandle(scm);
        }
        if (g_serviceFile[0]) DeleteFileA(g_serviceFile);
        g_serviceName[0] = 0;
        g_serviceFile[0] = 0;
        g_installedByUs = false;
    }
    g_ready = false;
}

} // namespace gdrv
