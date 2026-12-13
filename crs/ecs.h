// ============================================================================
// ecs.h —— Dagor Engine ECS 枚举（CRSED）
//
// 机制（docs/06、docs/33、docs/34）：
//   EM 里有一张 archetype 表（1400 条），每条 = {block, count, capBits}；
//   block 指向实体数据块，列（component 数组）按 archOff 里的偏移排列；
//   列字节基址 = block + stride × cap   ← 注意是 cap 不是 count（docs/33 §1 的坑）
//   行号 row 的元素地址 = 列基址 + row × 元素大小
//
//   每列对应哪个组件，要看 EM+0x200 的列→组件索引 + EM+0x2F8 的哈希表。
//   所以"哪一列是 dmgMult"是逐 archetype 现算的，不写死列号。
//
// 全部读操作走 phys（内核通道），批量提交，单次扫描约几十次驱动往返。
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace crs {

struct Target {
    uint64_t dmgAddr   = 0;   // hitpoints__dmgMult 地址（写这里）
    uint64_t newbieAddr= 0;   // newbie_hitpoints_mod__oneHitThreshold（可选，破新手保护）
    uint64_t posAddr   = 0;   // transform 位置（x,y,z）
    int      arch      = -1;
    int      row       = -1;
    int      team      = -1;
    float    dist      = -1.f;  // 与相机的距离
    float    cur       = -1.f;  // 当前 dmgMult 值
    float    hp        = -1.f;
    bool     hasNewbie = false;
};

struct Options {
    bool skipDead   = true;    // isAlive == 0 的不写
    bool ignoreTeam = false;   // 连自己队一起打（单人测试用）
};

struct Snapshot {
    bool        ok   = false;
    std::string err;           // ok == false 时的原因
    uint64_t    base = 0;
    uint64_t    em   = 0;
    uint32_t    stamp = 0;
    int         selfTeam = -1;
    uint64_t    selfPosAddr = 0;
    float       selfPos[3] = { 0, 0, 0 };
    float       cam[3] = { 0, 0, 0 };
    int         selfArch = -1;
    int         selfRow  = -1;
    int         archetypes = 0;   // 参与扫描的 archetype 数
    int         columnsMapped = 0;
    int         msElapsed = 0;
    std::vector<Target> targets;
};

// 完整解析：定位所有带 hitpoints__dmgMult 列的实体，顺便算出 selfTeam / 本机位置
Snapshot Resolve(const Options& opt);

// 只刷新 targets[i].cur / hp（批量读，UI 用）
void RefreshValues(std::vector<Target>& targets);

} // namespace crs
