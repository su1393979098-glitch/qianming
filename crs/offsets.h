// ============================================================================
// offsets.h —— CRSED (cuisine_royale.exe) 客户端偏移总表
//
// 版本：客户端 stamp 0x69EF62FE（docs/33 起一直用这个）
// 来源：
//   docs/06  ECS 结构        docs/33 本机人物基址
//   docs/34 对局内实体        docs/36 组件映射与枚举
//   docs/37 一击必杀 / 无后坐力（组件哈希与原理）
//
// 换客户端先核 ClientStamp()，不一致就把下面 RVA 重扫一遍再跑。
// ============================================================================
#pragma once

#include <cstdint>

namespace crs {

// ---------------- 模块 RVA（base + …） ----------------
constexpr uint64_t kEm         = 0x4BD65D8;  // entity manager 根
constexpr uint64_t kCameraPos  = 0x4B4E620;  // 相机位置 3×float
constexpr uint64_t kViewMatrix = 0x4B4E5A0;  // 视图矩阵（ESP 用，本程序暂时不用）
constexpr uint64_t kProjMatrix = 0x4B4E5E0;  // 投影矩阵

constexpr uint32_t kStamp      = 0x69EF62FE; // PE TimeDateStamp，本表对应的客户端

// ---------------- EM 结构内偏移 ----------------
constexpr uint64_t kEntDescs = 0x080;   // qword 实体描述表
constexpr uint64_t kMaxEnt   = 0x088;   // dword 实体表长度
constexpr uint64_t kArchDesc = 0x178;   // qword archetype 描述数组（每条 0x20）
constexpr uint64_t kArchOff  = 0x180;   // qword archetype 列偏移表（每 arch 一个 dword）
constexpr uint64_t kCompIdx  = 0x200;   // qword 列 → 组件索引（u16 数组）
constexpr uint64_t kColStride= 0x208;   // qword 列 → 列步长（u16 数组）
constexpr uint64_t kColSize  = 0x210;   // qword 列 → 元素字节数
constexpr uint64_t kHashes   = 0x2F8;   // qword 组件哈希表（u32 数组）
constexpr uint64_t kNumComps = 0x320;   // dword 组件数量

// ---------------- 组件哈希（实测匹配，docs/37 §3） ----------------
constexpr uint32_t H_DmgMult      = 0x75642E4B;  // hitpoints__dmgMult          float  ← 秒杀
constexpr uint32_t H_Team         = 0xCA2C21CA;  // team                        int32
constexpr uint32_t H_Transform    = 0x54CB7EBB;  // transform                   48B，位置 +0x24
constexpr uint32_t H_IsAlive      = 0x34CA26FC;  // isAlive                     byte
constexpr uint32_t H_Hp           = 0xFD66F24F;  // hitpoints__hp               float
constexpr uint32_t H_MaxHp        = 0x0F84FD4B;  // hitpoints__maxHp            float
constexpr uint32_t H_StopToHpMult = 0x803ABE13;  // hitpoints__stoppingPowerToHpMult float
constexpr uint32_t H_NewbieOneHit = 0x20E69A59;  // newbie_hitpoints_mod__oneHitThreshold float
constexpr uint32_t H_NewbieMinMul = 0x27DB6ECC;  // newbie_hitpoints_mod__minDamageMult   float
constexpr uint32_t H_NewbieFlat   = 0x1FFFCE37;  // newbie_hitpoints_mod__flatFactor      float

// ---------------- 扫描参数 ----------------
constexpr uint32_t kMaxArchetypes = 1400;  // archetype 号上限（实测 1399 够）
constexpr uint32_t kMaxRows       = 200;   // 单 archetype 行数上限（防御异常值）
constexpr uint32_t kColCapBits    = 20;    // capBits 上限（防御）
constexpr uint32_t kMaxCols       = 4000;  // 单 archetype 列数上限

// ---------------- 结构常量 ----------------
constexpr uint32_t kTransformSize = 0x30;  // 48B
constexpr uint32_t kPosOffset     = 0x24;  // 矩阵内位置偏移

// ---------------- 进程 ----------------
constexpr const char* kExe        = "cuisine_royale.exe";
constexpr const char* kExeAlt     = "cuisine_royale-min-cpu.exe";

} // namespace crs
