// ============================================================================
// instakill.h —— 子弹秒杀引擎
//
// 原理（docs/37）：游戏自己的 hitpoints_apply_damage() 里
//       deltaHp *= hitpoints__dmgMult      // 受击方实体身上的倍率
// 把敌方实体这一列写成 1000，一枪即死。
// 附加：把 newbie_hitpoints_mod__oneHitThreshold 清 0，破新手保护（否则会被压到阈值）。
//
// 工作方式：后台线程 100ms 调一次 Loop()
//   · 每 1.5s 全量重扫（进图 / 新实体进场 / 换队伍自动跟上）
//   · 其余时间每 300ms 把已知目标的倍率补回去（游戏会把它同步回 1.0）
//   · 关闭时把所有改过的地址写回**原值**（不是硬编码 1.0）
//
// 线程模型：引擎只碰自己的快照 + 驱动写入；UI 只读 Get()。互不碰控件。
// ============================================================================
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "ecs.h"

namespace crs {

uint64_t NowMs();

class Instakill {
public:
    static constexpr uint64_t kScanIntervalMs  = 1500;
    static constexpr uint64_t kTouchIntervalMs = 300;

    // ---- 配置（UI 直接改）----
    std::atomic<bool>  breakNewbie{ true };
    std::atomic<bool>  ignoreTeam{ false };
    std::atomic<bool>  skipDead{ true };

    // ---- 状态 ----
    bool  Running() const { return running_.load(); }
    float Mult() const { return mult_.load(); }
    int   TargetCount() const { return targetCount_.load(); }

    void SetMult(float v);
    void Toggle();
    void Start();
    void Stop();
    void RestoreAll();

    void Loop();          // 工作线程唯一入口
    void ForceScan();     // F5
    void DumpReport();    // F9

    Snapshot Get();                              // UI 用
    std::vector<std::string> LogTail(size_t n);  // UI 用
    void Log(const char* fmt, ...);
    void ClearLog();

private:
    // 写过的地址：orig 是第一次写之前的原值，wrote 是我们最后写进去的值。
    // 恢复时只写回"当前值仍等于 wrote"的地址——否则那块内存已经被游戏拿去干别的了。
    struct Recall {
        float orig  = 0.0f;
        float wrote = 0.0f;
    };

    void ScanOnce(bool doWrite);   // doWrite=false 时只扫描不写（F5 在关闭状态下探路用）
    void TouchOnce();
    void RestoreAllLocked();                      // 调用方已持锁
    void WriteMult(uint64_t addr, float value);   // 首次写前记录原值
    void WriteNewbie(uint64_t addr);
    void PruneStaleLocked();                      // 丢掉已经不像我们的记录
    void SyncPid();

    std::atomic<bool>     running_{ false };
    std::atomic<float>    mult_{ 1000.0f };
    std::atomic<int>      targetCount_{ 0 };
    std::atomic<uint32_t> pidAtScan_{ 0 };

    std::recursive_mutex mx_;
    std::mutex        workMx_;      // 串行化"扫描/补写"与"停止/恢复"：锁序永远是 workMx_ → mx_
    Snapshot snap_;
    std::unordered_map<uint64_t, Recall> recall_;   // addr -> {原值, 写进去的值}
    std::deque<std::string> log_;
    uint64_t lastScan_ = 0;
    uint64_t lastTouch_ = 0;
    int      lastLoggedCount_ = -1;
};

} // namespace crs
