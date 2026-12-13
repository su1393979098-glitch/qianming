#include "ecs.h"

#include "offsets.h"
#include "../mem/phys_mem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace crs {
namespace {

// 与 one_shot.lua 保持一致：0x1000000000（64GB）以下不可能是堆指针。
// 之前写成 4GB，会把 4~64GB 的垃圾值当合法指针放进来。
constexpr uint64_t kMinPtr = 0x1000000000ULL;
constexpr uint64_t kMaxPtr = 0x7FFF00000000ULL;

// 世界坐标合理范围（地图最大也就几千米）
constexpr float kWorldLimit = 5000.0f;

// 单次最多写多少个目标（排序后取最近的这些）
constexpr size_t kMaxTargets = 512;

inline uint16_t U16(const uint8_t* p) { uint16_t v = 0; std::memcpy(&v, p, 2); return v; }
inline uint32_t U32(const uint8_t* p) { uint32_t v = 0; std::memcpy(&v, p, 4); return v; }
inline uint64_t U64(const uint8_t* p) { uint64_t v = 0; std::memcpy(&v, p, 8); return v; }
inline float    F32(const uint8_t* p) { float    v = 0; std::memcpy(&v, p, 4); return v; }

inline bool ValidPtr(uint64_t p) { return p >= kMinPtr && p < kMaxPtr; }
inline bool Finite(float x) { return std::isfinite(x); }
inline bool SanePos(float x, float y, float z) {
    return Finite(x) && Finite(y) && Finite(z) &&
           std::fabs(x) < kWorldLimit && std::fabs(y) < kWorldLimit && std::fabs(z) < kWorldLimit;
}

struct Arch {
    uint32_t index = 0;
    uint64_t block = 0;
    uint32_t count = 0;
    uint32_t cap   = 0;
    uint32_t ado   = 0;
    uint32_t ncol  = 0;
    int sDmg = -1;
    int sTeam = -1;
    int sTrans = -1;
    int sAlive = -1;
    int sNewbie = -1;
    int sHp = -1;
};

} // namespace

// ----------------------------------------------------------------------------
Snapshot Resolve(const Options& opt) {
    Snapshot s;
    const auto t0 = std::chrono::steady_clock::now();

    if (!phys::Attached()) { s.err = "未附加进程"; return s; }
    s.base  = phys::Base();
    s.stamp = phys::ClientStamp();
    if (!s.base) { s.err = "模块基址为 0"; return s; }

    const uint64_t em = s.base + kEm;
    s.em = em;

    // ---- 0) EM 头一次读回（0x340 覆盖到 numComps@0x320）----
    uint8_t head[0x340] = {};
    if (!phys::Read(em, head, sizeof(head))) { s.err = "读 EM 头失败（驱动通道不通？）"; return s; }

    const uint64_t archDescT = U64(head + kArchDesc);
    const uint64_t archOffT  = U64(head + kArchOff);
    const uint64_t compIdxT  = U64(head + kCompIdx);
    const uint64_t strideT   = U64(head + kColStride);
    const uint64_t hashesT   = U64(head + kHashes);
    const uint32_t numComps  = U32(head + kNumComps);

    if (!ValidPtr(archDescT)) { s.err = "archDesc 无效"; return s; }
    if (!ValidPtr(archOffT))  { s.err = "archOff 无效"; return s; }
    if (!ValidPtr(compIdxT))  { s.err = "列索引表无效"; return s; }
    if (!ValidPtr(strideT))   { s.err = "列步长表无效"; return s; }
    if (!ValidPtr(hashesT))   { s.err = "组件哈希表无效"; return s; }
    if (numComps == 0 || numComps > 60000) { s.err = "numComps 异常"; return s; }

    // ---- 相机 ----
    uint8_t camBuf[12] = {};
    if (!phys::Read(s.base + kCameraPos, camBuf, sizeof(camBuf))) { s.err = "读相机失败"; return s; }
    s.cam[0] = F32(camBuf + 0);
    s.cam[1] = F32(camBuf + 4);
    s.cam[2] = F32(camBuf + 8);
    if (!SanePos(s.cam[0], s.cam[1], s.cam[2])) { s.err = "相机坐标异常"; return s; }

    // ---- 组件哈希 + archetype 两张表 ----
    std::vector<uint32_t> hashes(numComps, 0);
    if (!phys::Read(hashesT, hashes.data(), hashes.size() * 4)) { s.err = "读组件哈希表失败"; return s; }

    std::vector<uint8_t>  desc((size_t)kMaxArchetypes * 32);
    std::vector<uint32_t> aoff((size_t)kMaxArchetypes + 1, 0);
    if (!phys::Read(archDescT, desc.data(), desc.size())) { s.err = "读 archetype 描述失败"; return s; }
    if (!phys::Read(archOffT, aoff.data(), aoff.size() * 4)) { s.err = "读 archetype 偏移表失败"; return s; }

    // ---- 1) 候选 archetype ----
    std::vector<Arch> archs;
    archs.reserve(kMaxArchetypes);
    for (uint32_t i = 0; i < kMaxArchetypes; ++i) {
        const uint8_t* d = desc.data() + (size_t)i * 32;
        const uint64_t block   = U64(d);
        const uint32_t count   = U32(d + 8);
        const uint32_t capBits = U32(d + 12);
        if (!ValidPtr(block)) continue;
        if (count == 0 || count > kMaxRows) continue;
        if (capBits > kColCapBits) continue;
        if (count > (1u << capBits)) continue;      // cap 是偏移公式的前提，count 不可能超过它

        const uint32_t ado     = aoff[i];
        const uint32_t adoNext = aoff[i + 1];
        if (adoNext <= ado) continue;
        const uint32_t ncol = adoNext - ado;
        if (ncol < 2 || ncol > kMaxCols) continue;

        Arch a;
        a.index = i;
        a.block = block;
        a.count = count;
        a.cap   = (1u << capBits);
        a.ado   = ado;
        a.ncol  = ncol;
        archs.push_back(a);
    }
    if (archs.empty()) { s.err = "archetype 表读出来是空的（客户端版本/偏移不匹配？）"; return s; }

    // ---- 2) 列 → 组件哈希（每 archetype 自己找列号，与 Lua 同语义：同名列后者覆盖）----
    {
        std::vector<std::vector<uint8_t>> ciBuf(archs.size()), stBuf(archs.size());
        for (size_t k = 0; k < archs.size(); ++k) {
            ciBuf[k].resize((size_t)archs[k].ncol * 2);
            stBuf[k].resize(((size_t)archs[k].ncol + 1) * 2);
        }

        std::vector<phys::BatchItem> items;
        items.reserve(archs.size() * 2);
        for (size_t k = 0; k < archs.size(); ++k) {
            items.emplace_back(compIdxT + (uint64_t)archs[k].ado * 2, ciBuf[k].data(), ciBuf[k].size());
            items.emplace_back(strideT  + (uint64_t)archs[k].ado * 2, stBuf[k].data(), stBuf[k].size());
        }
        phys::ReadBatch(items);

        for (size_t k = 0; k < archs.size(); ++k) {
            if (!items[k * 2].ok || !items[k * 2 + 1].ok) continue;
            Arch& a = archs[k];
            const uint8_t* ci = ciBuf[k].data();
            const uint8_t* st = stBuf[k].data();
            for (uint32_t c = 0; c < a.ncol; ++c) {
                const uint16_t cidx = U16(ci + (size_t)c * 2);
                if (cidx >= numComps) continue;
                const uint16_t stride = U16(st + (size_t)c * 2);
                switch (hashes[cidx]) {
                    case H_DmgMult:      a.sDmg    = stride; break;
                    case H_Team:         a.sTeam   = stride; break;
                    case H_Transform:    a.sTrans  = stride; break;
                    case H_IsAlive:      a.sAlive  = stride; break;
                    case H_NewbieOneHit: a.sNewbie = stride; break;
                    case H_Hp:           a.sHp     = stride; break;
                    default: break;
                }
            }
            s.columnsMapped += (int)a.ncol;
        }
    }

    // ---- 3) 只留下带 dmgMult 列的 archetype ----
    archs.erase(std::remove_if(archs.begin(), archs.end(),
                               [](const Arch& a) { return a.sDmg < 0; }),
                archs.end());
    s.archetypes = (int)archs.size();
    if (archs.empty()) {
        s.err = "没找到带 hitpoints__dmgMult 的实体（还没进训练场/对局？）";
        return s;
    }

    // ---- 4) 批量读 team / transform / isAlive ----
    std::vector<std::vector<uint8_t>> teamBuf(archs.size()), transBuf(archs.size()), aliveBuf(archs.size());
    for (size_t k = 0; k < archs.size(); ++k) {
        const Arch& a = archs[k];
        if (a.sTeam  >= 0) teamBuf[k].resize((size_t)a.count * 4);
        if (a.sTrans >= 0) transBuf[k].resize((size_t)a.count * kTransformSize);
        if (a.sAlive >= 0) aliveBuf[k].resize((size_t)a.count);
    }

    std::vector<char> teamOk(archs.size(), 0), transOk(archs.size(), 0), aliveOk(archs.size(), 0);

    // team
    {
        std::vector<phys::BatchItem> items;
        std::vector<size_t> map;
        for (size_t k = 0; k < archs.size(); ++k) {
            if (teamBuf[k].empty()) continue;
            const Arch& a = archs[k];
            items.emplace_back(a.block + (uint64_t)a.sTeam * a.cap, teamBuf[k].data(), teamBuf[k].size());
            map.push_back(k);
        }
        if (!items.empty()) phys::ReadBatch(items);
        for (size_t j = 0; j < items.size(); ++j) teamOk[map[j]] = items[j].ok ? 1 : 0;
    }
    // transform
    {
        std::vector<phys::BatchItem> items;
        std::vector<size_t> map;
        for (size_t k = 0; k < archs.size(); ++k) {
            if (transBuf[k].empty()) continue;
            const Arch& a = archs[k];
            items.emplace_back(a.block + (uint64_t)a.sTrans * a.cap, transBuf[k].data(), transBuf[k].size());
            map.push_back(k);
        }
        if (!items.empty()) phys::ReadBatch(items);
        for (size_t j = 0; j < items.size(); ++j) transOk[map[j]] = items[j].ok ? 1 : 0;
    }
    // isAlive
    {
        std::vector<phys::BatchItem> items;
        std::vector<size_t> map;
        for (size_t k = 0; k < archs.size(); ++k) {
            if (aliveBuf[k].empty()) continue;
            const Arch& a = archs[k];
            items.emplace_back(a.block + (uint64_t)a.sAlive * a.cap, aliveBuf[k].data(), aliveBuf[k].size());
            map.push_back(k);
        }
        if (!items.empty()) phys::ReadBatch(items);
        for (size_t j = 0; j < items.size(); ++j) aliveOk[map[j]] = items[j].ok ? 1 : 0;
    }

    // isAlive 兜底：整块读成全 0 多半是列认错了（或者批量接口部分失败），这时别用它过滤，
    // 否则会把所有目标静默滤掉，面板只显示"目标=0"看不出原因。
    for (size_t k = 0; k < archs.size(); ++k) {
        if (!aliveOk[k]) continue;
        if (archs[k].count < 2) continue;
        bool any = false;
        for (uint32_t row = 0; row < archs[k].count; ++row) {
            if (aliveBuf[k][row] != 0) { any = true; break; }
        }
        if (!any) aliveOk[k] = 0;
    }

    // ---- 5) selfTeam：离相机最近（<5m）那个实体 ----
    //   与 Lua 一致：必须"该 archetype 同时有 transform 和 team 两列"才参与判定。
    //   否则最近实体没有 team 列时会把 selfTeam 留成 -1，后面队伍过滤整段失效 → 连队友一起打。
    {
        float bestD = 1e9f;
        for (size_t k = 0; k < archs.size(); ++k) {
            if (!transOk[k] || !teamOk[k]) continue;
            const Arch& a = archs[k];
            const uint8_t* buf = transBuf[k].data();
            for (uint32_t row = 0; row < a.count; ++row) {
                const uint8_t* m = buf + (size_t)row * kTransformSize;
                const float x = F32(m + kPosOffset);
                const float y = F32(m + kPosOffset + 4);
                const float z = F32(m + kPosOffset + 8);
                if (!SanePos(x, y, z)) continue;

                const uint32_t raw = U32(teamBuf[k].data() + (size_t)row * 4);
                if (raw == 0xFFFFFFFFu) continue;          // 空槽

                const float dx = x - s.cam[0], dy = y - s.cam[1], dz = z - s.cam[2];
                const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (d < bestD && d < 5.0f) {
                    bestD = d;
                    s.selfArch = (int)a.index;
                    s.selfRow  = (int)row;
                    s.selfTeam = (int)raw;
                    s.selfPos[0] = x; s.selfPos[1] = y; s.selfPos[2] = z;
                    s.selfPosAddr = a.block + (uint64_t)a.sTrans * a.cap +
                                    (uint64_t)row * kTransformSize + kPosOffset;
                }
            }
        }
    }

    // ---- 6) 收集目标（先全收，排序后再截断，避免低序号道具实体把名额占满）----
    const size_t kCollectMax = 4096;
    std::vector<Target>& out = s.targets;
    out.reserve(256);

    for (size_t k = 0; k < archs.size() && out.size() < kCollectMax; ++k) {
        const Arch& a = archs[k];
        for (uint32_t row = 0; row < a.count && out.size() < kCollectMax; ++row) {
            int team = -1;
            if (teamOk[k]) {
                const uint32_t raw = U32(teamBuf[k].data() + (size_t)row * 4);
                if (raw == 0xFFFFFFFFu) continue;     // 空槽
                team = (int)raw;
            }
            if (!opt.ignoreTeam && s.selfTeam >= 0 && team == s.selfTeam) continue;

            bool alive = true;
            if (aliveOk[k] && opt.skipDead) alive = aliveBuf[k][row] != 0;
            if (!alive) continue;

            Target t;
            t.arch = (int)a.index;
            t.row  = (int)row;
            t.team = team;
            t.dmgAddr = a.block + (uint64_t)a.sDmg * a.cap + (uint64_t)row * 4;
            if (a.sNewbie >= 0) {
                t.newbieAddr = a.block + (uint64_t)a.sNewbie * a.cap + (uint64_t)row * 4;
                t.hasNewbie  = true;
            }
            if (transOk[k]) {
                const uint8_t* m = transBuf[k].data() + (size_t)row * kTransformSize;
                const float x = F32(m + kPosOffset);
                const float y = F32(m + kPosOffset + 4);
                const float z = F32(m + kPosOffset + 8);
                if (SanePos(x, y, z)) {
                    const float dx = x - s.cam[0], dy = y - s.cam[1], dz = z - s.cam[2];
                    t.dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                    t.posAddr = a.block + (uint64_t)a.sTrans * a.cap +
                                (uint64_t)row * kTransformSize + kPosOffset;
                }
            }
            out.push_back(t);
        }
    }

    std::sort(out.begin(), out.end(), [](const Target& a, const Target& b) {
        const float da = (a.dist < 0.f) ? 1e9f : a.dist;
        const float db = (b.dist < 0.f) ? 1e9f : b.dist;
        return da < db;
    });
    if (out.size() > kMaxTargets) out.resize(kMaxTargets);

    RefreshValues(s.targets);

    const auto t1 = std::chrono::steady_clock::now();
    s.msElapsed = (int)std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    s.ok = true;
    return s;
}

// ----------------------------------------------------------------------------
void RefreshValues(std::vector<Target>& targets) {
    if (targets.empty()) return;

    std::vector<float> vals(targets.size(), -1.f);
    std::vector<phys::BatchItem> items;
    items.reserve(targets.size());
    for (size_t i = 0; i < targets.size(); ++i)
        items.emplace_back(targets[i].dmgAddr, &vals[i], sizeof(float));

    phys::ReadBatch(items);

    for (size_t i = 0; i < targets.size(); ++i)
        targets[i].cur = items[i].ok ? vals[i] : -1.f;
}

} // namespace crs
