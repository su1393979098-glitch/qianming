#include "instakill.h"

#include "offsets.h"
#include "../mem/phys_mem.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace crs {

uint64_t NowMs() {
    return (uint64_t)GetTickCount64();
}

// ----------------------------------------------------------------------------
void Instakill::Log(const char* fmt, ...) {
    char body[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(body, sizeof(body), _TRUNCATE, fmt, ap);
    va_end(ap);

    char line[1200];
    SYSTEMTIME st;
    GetLocalTime(&st);
    _snprintf_s(line, sizeof(line), _TRUNCATE, "[%02d:%02d:%02d] %s",
                st.wHour, st.wMinute, st.wSecond, body);

    std::lock_guard<std::recursive_mutex> lk(mx_);
    log_.push_back(line);
    while (log_.size() > 300) log_.pop_front();

    OutputDebugStringA(line);
    OutputDebugStringA("\n");
}

void Instakill::ClearLog() {
    std::lock_guard<std::recursive_mutex> lk(mx_);
    log_.clear();
}

std::vector<std::string> Instakill::LogTail(size_t n) {
    std::lock_guard<std::recursive_mutex> lk(mx_);
    std::vector<std::string> out;
    const size_t from = (log_.size() > n) ? (log_.size() - n) : 0;
    for (size_t i = from; i < log_.size(); ++i) out.push_back(log_[i]);
    return out;
}

Snapshot Instakill::Get() {
    std::lock_guard<std::recursive_mutex> lk(mx_);
    return snap_;
}

// ----------------------------------------------------------------------------
void Instakill::SetMult(float v) {
    if (!(v >= 1.0f)) v = 1.0f;
    if (v > 100000.0f) v = 100000.0f;
    mult_.store(v);
    Log("倍率 → ×%.0f", v);
    if (running_.load()) ForceScan();
}

void Instakill::Toggle() {
    if (running_.load()) Stop(); else Start();
}

void Instakill::Start() {
    if (running_.load()) return;
    if (!phys::Loaded()) { Log("驱动没加载，先把驱动点上"); return; }
    if (!phys::Attached() && !phys::Attach(kExe)) { Log("附加失败：%s", phys::LastError()); return; }

    running_.store(true);
    pidAtScan_.store(phys::Pid());
    lastScan_ = 0;          // 立刻扫一次
    lastTouch_ = 0;
    Log("秒杀 ON｜倍率 ×%.0f｜破新手保护=%s｜忽略队伍=%s",
        mult_.load(), breakNewbie.load() ? "开" : "关", ignoreTeam.load() ? "开" : "关");
}

void Instakill::Stop() {
    // 先关 running_ 再拿锁：worker 的 TouchOnce 在锁内还会复核一次 running_，
    // 所以不会出现"恢复完原值、锁外又被写回 1000"的竞态。
    // workMx_ 用来等当前那一次扫描/补写跑完（UI 线程与 worker 会同时进来）。
    if (!running_.exchange(false)) return;
    {
        std::lock_guard<std::mutex> g(workMx_);
        std::lock_guard<std::recursive_mutex> lk(mx_);
        RestoreAllLocked();
    }
    targetCount_.store(0);
    Log("秒杀 OFF｜改过的地址已按原值写回");
}

void Instakill::RestoreAll() {
    // UI 上的"恢复原值"：先停引擎，再还值。不然下一秒 worker 又把值写回去，
    // 而那时记录里的"原值"会变成我们自己写进去的倍率 —— 越恢复越脏。
    if (running_.exchange(false)) Log("恢复原值：已同时停止秒杀");
    {
        std::lock_guard<std::mutex> g(workMx_);
        std::lock_guard<std::recursive_mutex> lk(mx_);
        RestoreAllLocked();
    }
    targetCount_.store(0);
}

void Instakill::RestoreAllLocked() {
    if (recall_.empty()) return;
    int written = 0, skipped = 0;
    for (auto& kv : recall_) {
        float cur = 0.0f;
        if (!phys::Read(kv.first, &cur, sizeof(cur))) { ++skipped; continue; }
        // 当前值已经不等于我们写进去的值 → 这块内存被游戏拿去干别的了，别乱盖
        if (cur != kv.second.wrote) { ++skipped; continue; }
        if (phys::WriteT<float>(kv.first, kv.second.orig)) ++written;
    }
    Log("恢复原值：写回 %d 个，跳过 %d 个（值已被游戏改写 / 地址失效）", written, skipped);
    recall_.clear();
}

// ----------------------------------------------------------------------------
void Instakill::PruneStaleLocked() {
    // 只保留"当前值仍是我们写的值"的记录，其余说明已经不归我们管了
    for (auto it = recall_.begin(); it != recall_.end();) {
        float cur = 0.0f;
        if (!phys::Read(it->first, &cur, sizeof(cur)) || cur != it->second.wrote)
            it = recall_.erase(it);
        else
            ++it;
    }
}

void Instakill::WriteMult(uint64_t addr, float value) {
    if (!addr) return;
    // 扫描和写入之间游戏可能重启过：pid 一变，旧地址就是别的进程里的东西了
    if ((uint32_t)phys::Pid() != pidAtScan_.load()) return;
    float cur = 0.0f;
    if (!phys::Read(addr, &cur, sizeof(cur))) return;
    if (cur == value) return;                 // 已经是目标值，省一次写

    auto it = recall_.find(addr);
    if (it == recall_.end()) {
        if (recall_.size() > 4096) PruneStaleLocked();
        Recall r;
        r.orig  = cur;                        // 第一次写之前的值才算原值
        r.wrote = value;
        recall_[addr] = r;
    } else {
        it->second.wrote = value;             // 原值不动，只更新"我们最后写进去的是什么"
    }
    phys::WriteT<float>(addr, value);
}

void Instakill::WriteNewbie(uint64_t addr) {
    if (!addr) return;
    if ((uint32_t)phys::Pid() != pidAtScan_.load()) return;
    float cur = 0.0f;
    if (!phys::Read(addr, &cur, sizeof(cur))) return;
    if (cur == 0.0f) return;

    auto it = recall_.find(addr);
    if (it == recall_.end()) {
        if (recall_.size() > 4096) PruneStaleLocked();
        Recall r;
        r.orig  = cur;
        r.wrote = 0.0f;
        recall_[addr] = r;
    } else {
        it->second.wrote = 0.0f;
    }
    phys::WriteT<float>(addr, 0.0f);
}

// ----------------------------------------------------------------------------
void Instakill::SyncPid() {
    // 游戏重启 → pid 变 → 旧地址全部失效，绝不能往新进程里乱写
    const uint32_t now = (uint32_t)phys::Pid();
    if (now != pidAtScan_.load()) {
        if (!recall_.empty()) {
            std::lock_guard<std::recursive_mutex> lk(mx_);
            Log("进程切换（pid %u → %u），丢弃 %d 条旧地址记录（不写回，避免污染新进程）",
                pidAtScan_.load(), now, (int)recall_.size());
            recall_.clear();
        }
        pidAtScan_.store(now);
        std::lock_guard<std::recursive_mutex> lk(mx_);
        snap_.targets.clear();
        targetCount_.store(0);
    }
}

// ----------------------------------------------------------------------------
void Instakill::ScanOnce(bool doWrite) {
    Options o;
    o.skipDead = skipDead.load();
    o.ignoreTeam = ignoreTeam.load();

    Snapshot s = Resolve(o);
    s.stamp = phys::ClientStamp();

    const float m = mult_.load();
    int writes = 0;

    if (s.ok) {
        std::lock_guard<std::recursive_mutex> lk(mx_);
        if (doWrite) {
            for (size_t i = 0; i < s.targets.size(); ++i) {
                Target& t = s.targets[i];
                WriteMult(t.dmgAddr, m);
                t.cur = m;
                if (breakNewbie.load() && t.hasNewbie) WriteNewbie(t.newbieAddr);
                ++writes;
            }
        }
        snap_ = s;                      // 发布快照给 UI
        targetCount_.store((int)s.targets.size());
    } else {
        std::lock_guard<std::recursive_mutex> lk(mx_);
        s.targets.clear();
        snap_ = s;
        targetCount_.store(0);
    }

    if ((int)s.targets.size() != lastLoggedCount_) {
        lastLoggedCount_ = (int)s.targets.size();
        if (!s.ok) {
            Log("扫描失败：%s", s.err.c_str());
        } else if (doWrite) {
            Log("扫描：目标=%d selfTeam=%d arch=%d 列=%d 耗时=%dms 写入=%d",
                (int)s.targets.size(), s.selfTeam, s.archetypes, s.columnsMapped,
                s.msElapsed, writes);
        } else {
            Log("扫描（只探路不写）：目标=%d selfTeam=%d arch=%d 耗时=%dms",
                (int)s.targets.size(), s.selfTeam, s.archetypes, s.msElapsed);
        }
    }
}

void Instakill::TouchOnce() {
    const float m = mult_.load();
    std::lock_guard<std::recursive_mutex> lk(mx_);
    if (!running_.load()) return;            // Stop 可能刚好在锁外把我们关掉
    for (size_t i = 0; i < snap_.targets.size(); ++i) {
        Target& t = snap_.targets[i];
        WriteMult(t.dmgAddr, m);
        t.cur = m;
        if (breakNewbie.load() && t.hasNewbie) WriteNewbie(t.newbieAddr);
    }
}

// ----------------------------------------------------------------------------
void Instakill::ForceScan() {
    if (!phys::Attached()) return;
    std::lock_guard<std::mutex> g(workMx_);
    lastScan_ = NowMs();
    ScanOnce(running_.load());   // 关闭状态下只探路，不写内存
}

void Instakill::Loop() {
    if (!phys::Loaded()) { Sleep(300); return; }

    if (!phys::Attached()) {
        if (!phys::EnsureAttached(kExe)) { Sleep(400); return; }
        Log("通道就绪：%s pid=%lu base=0x%llX stamp=0x%08X",
            phys::BackendName(), phys::Pid(),
            (unsigned long long)phys::Base(), phys::ClientStamp());
        if (phys::ClientStamp() != kStamp) {
            Log("警告：客户端 stamp 0x%08X ≠ 期望 0x%08X，偏移可能已失效",
                phys::ClientStamp(), kStamp);
        }
    }

    SyncPid();

    if (!running_.load()) { Sleep(120); return; }

    {
        std::lock_guard<std::mutex> g(workMx_);
        if (!running_.load()) return;        // 等锁期间被 UI 关掉了

        const uint64_t now = NowMs();
        // 没目标时用 1 秒的重试间隔，而不是几十毫秒空转全表扫描
        // （docs/34 §5：正是这种高频扫描把读通道堵死的）
        const uint64_t gap = (targetCount_.load() == 0) ? 1000 : kScanIntervalMs;

        if (now - lastScan_ >= gap) {
            lastScan_ = now;
            ScanOnce(true);
            lastTouch_ = now;
        } else if (now - lastTouch_ >= kTouchIntervalMs) {
            lastTouch_ = now;
            TouchOnce();
        }
    }

    Sleep(40);
}

// ----------------------------------------------------------------------------
void Instakill::DumpReport() {
    Snapshot s = Get();
    Log("===== 报告 base=0x%llX pid=%lu stamp=0x%08X mult=×%.0f running=%d =====",
        (unsigned long long)s.base, phys::Pid(), s.stamp, mult_.load(), Running() ? 1 : 0);
    if (!s.ok) Log("  错误：%s", s.err.c_str());

    for (size_t i = 0; i < s.targets.size() && i < 120; ++i) {
        const Target& t = s.targets[i];
        Log("  #%-3d arch=%-4d row%-2d team=%-3d dist=%6.1fm addr=0x%llX cur=%.1f",
            (int)(i + 1), t.arch, t.row, t.team, t.dist,
            (unsigned long long)t.dmgAddr, t.cur);
    }

    // 顺手落一份文件，方便贴出来
    FILE* f = nullptr;
    if (fopen_s(&f, "instakill-report.txt", "wb") == 0 && f) {
        fprintf(f, "base=0x%llX pid=%lu stamp=0x%08X mult=%.0f\n",
                (unsigned long long)s.base, phys::Pid(), s.stamp, mult_.load());
        fprintf(f, "err=%s archetypes=%d cols=%d ms=%d targets=%d\n",
                s.err.c_str(), s.archetypes, s.columnsMapped, s.msElapsed, (int)s.targets.size());
        for (size_t i = 0; i < s.targets.size(); ++i) {
            const Target& t = s.targets[i];
            fprintf(f, "#%-3d arch=%-4d row%-2d team=%-3d dist=%6.1f addr=0x%llX cur=%.1f\n",
                    (int)(i + 1), t.arch, t.row, t.team, t.dist,
                    (unsigned long long)t.dmgAddr, t.cur);
        }
        fclose(f);
    }
    Log("报告已写入 instakill-report.txt");
}

} // namespace crs
