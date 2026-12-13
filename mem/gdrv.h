// ============================================================================
// gdrv.h —— gdrv64.sys（BYOVD）内存通道
//
// 为什么用它：R3/PhysMem 内嵌驱动的签名被微软吊销了（代码完整性事件 3023），
// Windows 直接拒绝加载。gdrv64.sys 是 Gigabyte 的正规签名驱动（未被吊销），
// 本机 2026-12-11 已实测可用（tools/gdrv-safe-result.txt）。
//
// 用法上的关键点（都是实测出来的）：
//   · 只碰这几个 IOCTL：MAPMEM 0xC3502004 / UNMAP 0xC3502008 / MSR 0xC3502580 /
//     ALLOC 0xC3502800 / FREE 0xC3502804 / MEMCPY 0xC3502808 / GETPHYS 0xC350280C /
//     MAP_IO 0xC3502840 / UNMAP_IO 0xC3502844
//   · 0xC3502000 和 0xC3502840 的 32 位截断、0xC3502800 的池溢出、0xC3502808 的无校验
//     是文档 docs/17 里记过的坑：长度一律给足（>=24），绝不传小缓冲。
//
// 读链：物理页 → MAPMEM 映射到本进程 → 直接 memcpy
//      内核 VA → 走 System CR3 页走查 → 物理页
//      目标进程 VA → 走目标 CR3 页走查 → 物理页
// 全程不创建任何进程句柄，也没有注入。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gdrv {

// 打开设备；失败则用内嵌的 gdrv64.sys 装服务并启动，再打开。
bool EnsureReady();
bool Ready();
const char* LastError();

// 内核引导：rdmsr(LSTAR) → 扫 System CR3 → 扫 ntoskrnl 基址（结果缓存）
bool Bootstrap();
uint64_t Ntoskrnl();

// 附加目标进程：ActiveProcessLinks 找 EPROCESS → CR3 / PEB → ImageBaseAddress
bool Attach(uint32_t pid);
bool Attached();
uint32_t Pid();
uint64_t Cr3();
uint64_t ImageBase();

// 目标进程虚拟地址读写（走目标 CR3 页走查）
bool ReadProc(uint64_t va, void* buf, size_t len);
bool WriteProc(uint64_t va, const void* buf, size_t len);

// 内核虚拟地址读写（走 System CR3；其实走 MEMCPY 中转页，SMAP 安全）
bool ReadKernel(uint64_t va, void* buf, size_t len);
bool WriteKernel(uint64_t va, const void* buf, size_t len);

// 物理地址读写（MAPMEM 直接映射）
bool ReadPhys(uint64_t pa, void* buf, size_t len);
bool WritePhys(uint64_t pa, const void* buf, size_t len);

void Detach();
void Shutdown();      // 释放中转页、停掉我们装的服务

// 诊断信息（面板显示用）
struct Info {
    bool     deviceOpen = false;
    uint64_t ntoskrnl   = 0;
    uint64_t sysCr3     = 0;
    uint64_t procCr3    = 0;
    uint64_t imageBase  = 0;
    char     service[64] = { 0 };
};
Info GetInfo();

} // namespace gdrv
