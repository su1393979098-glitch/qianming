// ============================================================================
// main.cpp —— 子弹秒杀控制台（独立 EXE，不注入、不挂 CE）
//
//   窗口   ：Win32 + DX11 + ImGui（ImGui 源码随工程，不依赖 vcpkg）
//   内存   ：全部走 PhysMem 内核通道（R3.lib），程序里没有 OpenProcess
//   线程   ：主线程画界面；worker 线程跑 crs::Instakill::Loop()
//   热键   ：F7 开关 / F5 重扫 / F9 报告（全局，游戏里也生效）
//
// 启动后必须做的一件事：点"加载驱动"（或让它在启动时自动加载）。
// 驱动加载失败一般是权限/签名策略问题，见 README。
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d11.h>

#include "imgui/imgui.h"
#include "imgui/backends/imgui_impl_dx11.h"
#include "imgui/backends/imgui_impl_win32.h"

#include "crs/instakill.h"
#include "crs/offsets.h"
#include "mem/gdrv.h"
#include "mem/phys_mem.h"
#include "ui/panel.h"
#include "ui_theme.h"

#include <atomic>
#include <thread>

// ---------------------------------------------------------------- D3D 全局
static ID3D11Device*           g_pd3dDevice           = nullptr;
static ID3D11DeviceContext*    g_pd3dDeviceContext    = nullptr;
static IDXGISwapChain*         g_pSwapChain            = nullptr;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;
static UINT                    g_ResizeWidth = 0, g_ResizeHeight = 0;

static crs::Instakill* g_ik = nullptr;

static void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (FAILED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) || !backBuffer) return;
    const HRESULT hr = g_pd3dDevice->CreateRenderTargetView(backBuffer, nullptr, &g_mainRenderTargetView);
    backBuffer->Release();
    if (FAILED(hr)) g_mainRenderTargetView = nullptr;   // 后面 Clear 之前会再兜一次
}

static void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

static bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_11_0;

    HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
        &sd, &g_pSwapChain, &g_pd3dDevice, &got, &g_pd3dDeviceContext);

    if (res == DXGI_ERROR_UNSUPPORTED) {
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
            &sd, &g_pSwapChain, &g_pd3dDevice, &got, &g_pd3dDeviceContext);
    }
    if (res != S_OK) return false;

    CreateRenderTarget();
    return true;
}

static void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain)        { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice)        { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

// 注意：这份 imgui_impl_win32.h 把这条声明包在 #if 0 里了（官方是给老版本留的口子），
// 所以必须自己声明一次。IMGUI_IMPL_API 在这里展开为空，链接名与 .cpp 里的一致。
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ---------------------------------------------------------------- 窗口过程
static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;

    switch (msg) {
    case WM_HOTKEY:
        if (g_ik) {
            if (wParam == 1) g_ik->Toggle();
            else if (wParam == 2) g_ik->ForceScan();
            else if (wParam == 3) g_ik->DumpReport();
        }
        return 0;

    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_ResizeWidth  = (UINT)LOWORD(lParam);
        g_ResizeHeight = (UINT)HIWORD(lParam);
        return 0;

    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;   // 屏蔽 Alt 菜单
        break;

    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------- 字体
static void LoadFonts(float dpi) {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;

    const float size = 17.0f * (dpi > 0.5f ? dpi : 1.0f);
    const char* candidates[] = {
        "C:\\Windows\\Fonts\\msyh.ttc",     // 微软雅黑
        "C:\\Windows\\Fonts\\msyh.ttf",
        "C:\\Windows\\Fonts\\simhei.ttf",   // 黑体
        "C:\\Windows\\Fonts\\simsun.ttc",   // 宋体
    };

    ImFont* font = nullptr;
    for (int i = 0; i < 4 && !font; ++i) {
        if (GetFileAttributesA(candidates[i]) == INVALID_FILE_ATTRIBUTES) continue;
        font = io.Fonts->AddFontFromFileTTF(candidates[i], size, &cfg,
                                            io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    }
    if (!font) {
        io.Fonts->AddFontDefault();   // 兜底：中文会缺字，但程序能跑
    }
}

// ---------------------------------------------------------------- 入口
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    ImGui_ImplWin32_EnableDpiAwareness();

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_CLASSDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon         = LoadIcon(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"CRSEDInstaKillConsole";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName,
                              L"CRSED · 子弹秒杀控制台（PhysMem 内核通道）",
                              WS_OVERLAPPEDWINDOW,
                              80, 60, 700, 840,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        MessageBoxW(nullptr, L"D3D11 初始化失败", L"crsed-console", MB_ICONERROR);
        return 2;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    // ---------------- ImGui ----------------
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "crsed-console.ini";
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    const float dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    LoadFonts(dpi);

    // 注意：ApplyTheme() 在 ui_theme.h 里是**全局函数**（namespace Theme 在 41 行就结束了），
    // 所以不能写 Theme::ApplyTheme()
    ApplyTheme();
    ImGui::GetStyle().WindowPadding = ImVec2(16, 14);
    ImGui::GetStyle().ItemSpacing = ImVec2(9, 7);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // ---------------- 引擎 ----------------
    crs::Instakill ik;
    g_ik = &ik;

    ik.Log("程序启动");

    // 启动时静默尝试一次 R3 驱动（签名被吊销时必然失败，不影响后面走 gdrv）
    if (!phys::Loaded()) {
        if (phys::LoadDriver()) {
            ik.Log("R3 驱动加载成功：%s", phys::LastError());
        } else {
            ik.Log("R3 驱动不可用：%s", phys::LastError());
            ik.Log("→ 接下来会尝试 gdrv64(BYOVD)，再不行才退用户态");
        }
    }

    // 不管哪条通道，都试着附加；能不能读由后端决定
    if (!phys::Attached()) {
        if (phys::Attach(crs::kExe)) {
            ik.Log("已附加：%s", phys::LastError());
            if (phys::CurrentBackend() == phys::Backend::Gdrv) {
                const gdrv::Info gi = gdrv::GetInfo();
                ik.Log("gdrv：nt=0x%llX sysCR3=0x%llX procCR3=0x%llX base=0x%llX",
                       (unsigned long long)gi.ntoskrnl, (unsigned long long)gi.sysCr3,
                       (unsigned long long)gi.procCr3, (unsigned long long)gi.imageBase);
            }
        } else {
            ik.Log("附加失败：%s（进图后会自动重连）", phys::LastError());
        }
    }

    std::atomic<bool> quit{ false };
    std::thread worker([&ik, &quit]() {
        while (!quit.load()) ik.Loop();
    });

    // MOD_NOREPEAT：按住不放不会连发，否则 F7 会在开/关之间抖，值容易被留在半路
    RegisterHotKey(hwnd, 1, MOD_NOREPEAT, VK_F7);
    RegisterHotKey(hwnd, 2, MOD_NOREPEAT, VK_F5);
    RegisterHotKey(hwnd, 3, MOD_NOREPEAT, VK_F9);

    // ---------------- 主循环 ----------------
    const ImVec4 clearColor = ImGui::ColorConvertU32ToFloat4(Theme::PrimaryBg);
    float clear[4] = { clearColor.x, clearColor.y, clearColor.z, 1.0f };

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) { done = true; break; }
        }
        if (done) break;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ui::DrawPanel(ik);

        ImGui::Render();

        if (!g_mainRenderTargetView) {
            CreateRenderTarget();
            if (!g_mainRenderTargetView) { Sleep(10); continue; }   // 窗口最小化/尺寸为 0
        }

        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_pSwapChain->Present(1, 0);
    }

    // ---------------- 收尾：一定要把写的值还回去 ----------------
    quit.store(true);
    if (worker.joinable()) worker.join();

    ik.Stop();          // 关引擎 + 写回原值
    ik.RestoreAll();    // 兜底：Stop 早退时也把残留记录清干净
    ik.Log("退出，已恢复原值");

    gdrv::Shutdown();   // 释放页映射缓存；若服务是我们装的会一并删掉

    UnregisterHotKey(hwnd, 1);
    UnregisterHotKey(hwnd, 2);
    UnregisterHotKey(hwnd, 3);

    g_ik = nullptr;

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
