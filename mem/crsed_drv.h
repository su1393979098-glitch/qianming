// ============================================================================
// crsed_drv.h —— 走我们自己的驱动（crsed_rw.sys）
//
// 驱动侧接口（见 driver/crsed_rw.c）：
//   设备  \\\\.\\WinCacheMgr
//   读    IOCTL 0x222004   { u32 pid, u32 flags, u64 va, u64 size } + size 字节输出
//   写    IOCTL 0x222008   { u32 pid, u32 flags, u64 va, u64 size } + size 字节输入
//
// 好处：不建任何进程句柄，也不需要 CR3 页走查 —— 驱动自己挂进程上下文拷贝。
// 前提：驱动已经加载（签名有效、或开了 testsigning）。
// ============================================================================
#pragma once

#include <cstdint>

namespace crsd {

// 打开设备；打不开就在 exe 旁边找 crsed_rw.sys 装服务并启动
bool EnsureReady();
bool Ready();
const char* LastError();

bool Read(uint32_t pid, uint64_t va, void* buf, size_t len);
bool Write(uint32_t pid, uint64_t va, const void* buf, size_t len);

void Shutdown();   // 关句柄（已装的服务不删，那是你的驱动）

// 给 UI 显示
struct Info {
    bool   deviceOpen = false;
    bool   installedService = false;
    char   serviceName[64] = { 0 };
    char   sysPath[260] = { 0 };
};
Info GetInfo();

} // namespace crsd
