// ============================================================================
// phys_mem.h —— 内存读写通道（双后端）
//
// 后端 1：R3 / PhysMem 内核物理内存（无用户态句柄，BE 在线也能用）
//         前提是驱动的签名有效。实测这台机器上 PM_Load 会被代码完整性拦下来：
//         CodeIntegrity 事件 3023 "driver has been revoked by Microsoft"
//         → 服务能建起来（7045），但 ci.dll 拒绝加载。
// 后端 2：普通 OpenProcess + ReadProcessMemory / WriteProcessMemory
//         驱动起不来时自动回退。代价：**游戏必须直开**（不走 cuisine_royale_BE.exe），
//         否则 BEDaisy 会把句柄的 VM_READ/VM_WRITE 剥掉（docs/02 §2）。
//
// 两个后端对上层是同一套接口，写代码时不用关心走的哪条。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace phys {

// 通道类型
enum class Backend {
    None = 0,     // 没通道
    Crsd,         // 我们自己的 crsed_rw.sys（IOCTL 读写，无句柄）
    Driver,       // R3 / PhysMem 内核通道（签名可能被吊销，起不来）
    Gdrv,         // gdrv64.sys（BYOVD）+ 页走查，不建任何进程句柄
    UserMode,     // OpenProcess 用户态
};

// 驱动尝试加载（失败不致命，Attach 会自动走用户态）
bool LoadDriver(const char* service = "CR3Driver");
bool Loaded();

// 附加：优先后端由"驱动是否可用"决定，失败时自动切换
bool Attach(const char* exe = "cuisine_royale.exe");
bool EnsureAttached(const char* exe = "cuisine_royale.exe");
void Detach();

bool          Attached();
unsigned long Pid();
uint64_t      Base();
uint32_t      ClientStamp();

Backend     CurrentBackend();
const char* BackendName();     // 给 UI 显示

bool Read(uint64_t addr, void* buf, size_t size);
bool Write(uint64_t addr, const void* buf, size_t size);

template <class T>
inline T ReadT(uint64_t addr, T def = T{}) {
    T v{};
    return Read(addr, &v, sizeof(T)) ? v : def;
}

template <class T>
inline bool WriteT(uint64_t addr, T v) {
    return Write(addr, &v, sizeof(T));
}

// 批量读：驱动后端一次提交多段；用户态后端退化成逐条，但接口一致。
struct BatchItem {
    uint64_t addr = 0;
    void*    buf  = nullptr;
    size_t   size = 0;
    bool     ok   = false;

    BatchItem() = default;
    BatchItem(uint64_t a, void* b, size_t s, bool o = false) : addr(a), buf(b), size(s), ok(o) {}
};
void ReadBatch(std::vector<BatchItem>& items);

const char* LastError();

} // namespace phys
