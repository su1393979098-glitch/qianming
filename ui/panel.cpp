#include "panel.h"

#include "../crs/instakill.h"
#include "../crs/offsets.h"
#include "../mem/crsed_drv.h"
#include "../mem/gdrv.h"
#include "../mem/phys_mem.h"
#include "../ui_theme.h"

#include "imgui/imgui.h"

#include <cstdio>
#include <string>

namespace ui {
namespace {

using namespace Theme;

void SectionTitle(const char* text) {
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PushStyleColor(ImGuiCol_Separator, V4(Theme::Separator));
    ImGui::Separator();
    ImGui::PopStyleColor();
}

void Row(const char* key, const std::string& value, ImU32 color) {
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
    ImGui::TextUnformatted(key);
    ImGui::PopStyleColor();
    ImGui::SameLine(112.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, V4(color));
    ImGui::TextUnformatted(value.c_str());
    ImGui::PopStyleColor();
}

std::string Hex(uint64_t v) {
    char b[32];
    std::snprintf(b, sizeof(b), "0x%llX", (unsigned long long)v);
    return std::string(b);
}

} // namespace

// ----------------------------------------------------------------------------
void DrawPanel(crs::Instakill& ik) {
    ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    const ImGuiWindowFlags wf =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 14));
    ImGui::Begin("##root", nullptr, wf);

    // ---------------- 标题 ----------------
    ImGui::SetWindowFontScale(1.45f);
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::Text));
    ImGui::TextUnformatted("子弹秒杀控制台");
    ImGui::PopStyleColor();
    ImGui::SetWindowFontScale(1.0f);

    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
    ImGui::TextUnformatted("hitpoints__dmgMult 倍率注入 · R3 内核通道 · 全程不建用户态句柄");
    ImGui::PopStyleColor();

    // ---------------- 通道状态 ----------------
    SectionTitle("通道");

    const bool loaded   = phys::Loaded();
    const bool attached = phys::Attached();
    const crs::Snapshot snap = ik.Get();

    // 通道路径：驱动（内核读） / 用户态（OpenProcess）
    Row("读写通道", phys::BackendName(), attached ? Theme::Success : Theme::TextDim);
    Row("驱动", loaded ? "可用（PhysMem 内核读）"
                       : "不可用（签名被吊销 / 无管理员）",
        loaded ? Theme::Success : Theme::Warning);

    if (!attached) {
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextFaint));
        ImGui::TextWrapped("驱动起不来时程序会自动走用户态：游戏必须直开 win64\\cuisine_royale.exe，"
                           "经 cuisine_royale_BE.exe 启动的话 BEDaisy 会把句柄权限剥掉。");
        ImGui::PopStyleColor();
    }

    if (attached) {
        char pidbuf[96];
        std::snprintf(pidbuf, sizeof(pidbuf), "%s  (PID %lu)", crs::kExe, phys::Pid());
        Row("进程", pidbuf, Theme::Text);
        Row("模块基址", Hex(phys::Base()), Theme::Text);

        char stbuf[96];
        const bool stampOk = (phys::ClientStamp() == crs::kStamp);
        std::snprintf(stbuf, sizeof(stbuf), "0x%08X%s", phys::ClientStamp(),
                      stampOk ? "  （与偏移表一致）" : "  （与偏移表不一致！）");
        Row("客户端 stamp", stbuf, stampOk ? Theme::Success : Theme::Warning);

        // 人物基址（= 离相机最近那个实体的 transform 位置列）
        if (snap.selfPosAddr) {
            char b[160];
            std::snprintf(b, sizeof(b), "%s   (%.2f, %.2f, %.2f)",
                          Hex(snap.selfPosAddr).c_str(),
                          snap.selfPos[0], snap.selfPos[1], snap.selfPos[2]);
            Row("本机角色", b, Theme::Text);
        }

        // gdrv 通道的底层信息（排错用）
        if (phys::CurrentBackend() == phys::Backend::Gdrv) {
            const gdrv::Info gi = gdrv::GetInfo();
            char b[224];
            std::snprintf(b, sizeof(b), "nt=0x%llX  sysCR3=0x%llX  procCR3=0x%llX",
                          (unsigned long long)gi.ntoskrnl,
                          (unsigned long long)gi.sysCr3,
                          (unsigned long long)gi.procCr3);
            Row("gdrv", b, Theme::TextDim);
        }

        // 自己驱动的信息
        if (phys::CurrentBackend() == phys::Backend::Crsd) {
            const crsd::Info ci = crsd::GetInfo();
            char b[300];
            std::snprintf(b, sizeof(b), "%s  %s",
                          ci.installedService ? "（本程序启动的服务）" : "",
                          ci.sysPath[0] ? ci.sysPath : "已存在服务");
            Row("crsed 驱动", b, Theme::TextDim);
        }
    } else {
        Row("进程", "未附加", Theme::Warning);
        Row("说明", phys::LastError(), Theme::TextDim);
    }

    // 驱动 / 附加 两个按钮（没有通道就没法干活）
    if (!loaded) {
        if (ImGui::Button("加载驱动", ImVec2(150, 28))) {
            if (phys::LoadDriver()) ik.Log("驱动加载成功");
            else ik.Log("驱动加载失败：%s", phys::LastError());
        }
        ImGui::SameLine();
    }
    if (!attached) {
        if (ImGui::Button("附加游戏", ImVec2(150, 28))) {
            if (phys::Attach(crs::kExe)) ik.Log("附加成功：pid=%lu base=0x%llX",
                                                phys::Pid(), (unsigned long long)phys::Base());
            else ik.Log("附加失败：%s", phys::LastError());
        }
        ImGui::SameLine();
    }
    if (attached) {
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
        ImGui::Text("目标实体 %d 个 · selfTeam %d · 扫描 archetype %d · 耗时 %d ms",
                    (int)snap.targets.size(), snap.selfTeam, snap.archetypes, snap.msElapsed);
        ImGui::PopStyleColor();
    }

    // ---------------- 大开关 ----------------
    ImGui::Dummy(ImVec2(0, 6));
    const bool on = ik.Running();
    ImGui::PushStyleColor(ImGuiCol_Button,        on ? V4(Theme::Success) : V4(Theme::SurfaceHi));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? V4(Theme::Success) : V4(Theme::Border));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  on ? V4(Theme::Success) : V4A(Theme::Accent, 0.30f));
    ImGui::PushStyleColor(ImGuiCol_Text,          on ? V4(Theme::OnAccent) : V4(Theme::Text));

    char btn[96];
    std::snprintf(btn, sizeof(btn), on ? "●  秒杀 运行中      点击关闭  (F7)"
                                      : "○  秒杀 已关闭      点击开启  (F7)");
    const ImVec2 btnSize(ImGui::GetContentRegionAvail().x, 48.0f);
    if (ImGui::Button(btn, btnSize)) ik.Toggle();
    ImGui::PopStyleColor(4);

    // ---------------- 倍率 ----------------
    static float multBuf = 1000.0f;
    static bool  multInit = false;
    if (!multInit) { multInit = true; multBuf = ik.Mult(); }

    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
    ImGui::TextUnformatted("倍率");
    ImGui::PopStyleColor();
    ImGui::SameLine(112.0f);

    ImGui::SetNextItemWidth(110.0f);
    ImGui::InputFloat("##mult", &multBuf, 0.0f, 0.0f, "%.0f");
    ImGui::SameLine();
    if (ImGui::Button("100", ImVec2(56, 0)))   { multBuf = 100.0f;   ik.SetMult(multBuf); }
    ImGui::SameLine();
    if (ImGui::Button("1000", ImVec2(60, 0)))  { multBuf = 1000.0f;  ik.SetMult(multBuf); }
    ImGui::SameLine();
    if (ImGui::Button("10000", ImVec2(66, 0))) { multBuf = 10000.0f; ik.SetMult(multBuf); }
    ImGui::SameLine();
    if (ImGui::Button("应用", ImVec2(66, 0)))  { ik.SetMult(multBuf); }

    // ---------------- 选项 ----------------
    ImGui::Dummy(ImVec2(0, 4));
    bool bn = ik.breakNewbie.load();
    if (ImGui::Checkbox("破新手保护", &bn)) {
        ik.breakNewbie.store(bn);
        ik.Log("破新手保护 = %s", bn ? "开" : "关");
        if (ik.Running()) ik.ForceScan();
    }
    ImGui::SameLine(150.0f);
    bool it = ik.ignoreTeam.load();
    if (ImGui::Checkbox("忽略队伍", &it)) {
        ik.ignoreTeam.store(it);
        ik.Log("忽略队伍 = %s", it ? "开" : "关");
        if (ik.Running()) ik.ForceScan();
    }
    ImGui::SameLine(272.0f);
    bool sd = ik.skipDead.load();
    if (ImGui::Checkbox("跳过已死亡", &sd)) {
        ik.skipDead.store(sd);
        ik.Log("跳过已死亡 = %s", sd ? "开" : "关");
        if (ik.Running()) ik.ForceScan();
    }

    // ---------------- 动作 ----------------
    ImGui::Dummy(ImVec2(0, 2));
    if (ImGui::Button("立即重扫  (F5)", ImVec2(140, 30))) ik.ForceScan();
    ImGui::SameLine();
    if (ImGui::Button("打印报告  (F9)", ImVec2(140, 30))) ik.DumpReport();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, V4A(Theme::Danger, 0.28f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, V4A(Theme::Danger, 0.45f));
    if (ImGui::Button("恢复原值", ImVec2(120, 30))) ik.RestoreAll();
    ImGui::PopStyleColor(2);

    // ---------------- 目标列表 ----------------
    char hdr[96];
    std::snprintf(hdr, sizeof(hdr), "目标实体  %d 个", (int)snap.targets.size());
    SectionTitle(hdr);

    if (!snap.ok && !snap.err.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::Warning));
        ImGui::TextWrapped("%s", snap.err.c_str());
        ImGui::PopStyleColor();
    }

    const ImGuiTableFlags tf = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable("##targets", 7, tf, ImVec2(0, 210))) {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 32.0f);
        ImGui::TableSetupColumn("arch", ImGuiTableColumnFlags_WidthFixed, 52.0f);
        ImGui::TableSetupColumn("row", ImGuiTableColumnFlags_WidthFixed, 40.0f);
        ImGui::TableSetupColumn("team", ImGuiTableColumnFlags_WidthFixed, 48.0f);
        ImGui::TableSetupColumn("距离", ImGuiTableColumnFlags_WidthFixed, 74.0f);
        ImGui::TableSetupColumn("dmgMult 地址", ImGuiTableColumnFlags_WidthFixed, 148.0f);
        ImGui::TableSetupColumn("当前", ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        for (int i = 0; i < (int)snap.targets.size(); ++i) {
            const crs::Target& t = snap.targets[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::Text("%d", i + 1);
            ImGui::TableNextColumn(); ImGui::Text("%d", t.arch);
            ImGui::TableNextColumn(); ImGui::Text("%d", t.row);
            ImGui::TableNextColumn(); ImGui::Text("%d", t.team);
            ImGui::TableNextColumn();
            if (t.dist >= 0.0f) ImGui::Text("%.1f m", t.dist);
            else ImGui::TextUnformatted("-");
            ImGui::TableNextColumn(); ImGui::Text("%s", Hex(t.dmgAddr).c_str());
            ImGui::TableNextColumn();
            if (t.cur >= 0.0f) ImGui::Text("%.0f", t.cur);
            else ImGui::TextUnformatted("-");
        }
        ImGui::EndTable();
    }

    // ---------------- 日志 ----------------
    SectionTitle("日志");

    float logH = ImGui::GetContentRegionAvail().y - 6.0f;
    if (logH < 70.0f) logH = 70.0f;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, V4(Theme::SecondaryBg));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Theme::RadiusCard);
    ImGui::BeginChild("##log", ImVec2(0, logH), ImGuiChildFlags_Borders);

    // 到底了才跟着滚，用户翻上去看就不打断
    const bool stick = (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 8.0f);
    const auto lines = ik.LogTail(200);
    ImGui::PushStyleColor(ImGuiCol_Text, V4(Theme::TextDim));
    for (size_t i = 0; i < lines.size(); ++i) ImGui::TextUnformatted(lines[i].c_str());
    ImGui::PopStyleColor();
    if (stick) ImGui::SetScrollHereY(1.0f);

    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::End();
    ImGui::PopStyleVar();
}

} // namespace ui
