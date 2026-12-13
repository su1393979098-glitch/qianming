# crsed-console —— 子弹秒杀控制台（C++ / 驱动通道）

独立 EXE，不注入、不挂 CE、不用 OpenProcess。
读写全部走 **R3.lib / PhysMem**（内核物理内存通道），因此不触发 BE 的句柄回调。

界面：Win32 + DX11 + ImGui（ImGui 源码随工程，**不需要 vcpkg / 不需要联网拉依赖**），
视觉沿用 `enlisted-esp` 的暗色主题（`ui_theme.h` 直接复用）。

---

## 1. 目录

```
crsed-console/
├─ main.cpp                Win32 + DX11 + ImGui 宿主，热键，工作线程
├─ mem/phys_mem.h|.cpp    通道封装（R3 → gdrv → 用户态，三级自动降级）
├─ mem/gdrv.h|.cpp        gdrv64 BYOVD：MAPMEM 物理页 + 页走查 + EPROCESS 定位
├─ mem/gdrv_blob.cpp      内嵌的 gdrv64.sys（C 数组，26,792 B）
├─ crs/offsets.h           偏移 + 组件哈希总表（改客户端只改这里）
├─ crs/ecs.h|.cpp          ECS 枚举：archetype → 列 → 组件哈希 → 目标地址
├─ crs/instakill.h|.cpp    秒杀引擎：扫描 / 补写 / 原值回滚
├─ ui/panel.h|.cpp         ImGui 面板
├─ ui_theme.h, ui_kit.h    从 enlisted-esp 复用的主题与工具
├─ imgui/                  ImGui 1.91.5 + dx11/win32 后端（源码）
├─ PhysMem.h, R3.lib       你提供的驱动通道
├─ crsed-console.vcxproj / .sln
└─ build.bat               一键构建（vswhere → vcvars64 → msbuild）
```

---

## 2. 编译

**方式 0：云端编译（本机不装任何东西）**

见 [`BUILD_CLOUD.md`](BUILD_CLOUD.md)：传到私有仓库 → GitHub Actions（`windows-latest` 自带 MSVC）
→ 下载 artifact 里的 `crsed-console.exe`。工程只有 35 个文件 / 1.95 MB。

**方式 A：Visual Studio**
打开 `crsed-console.sln` → 选 `Release | x64` → 生成。

**方式 B：命令行**
```
build.bat
```
产物：`bin\Release\crsed-console.exe`

**方式 C：手搓**
```
call "C:\Program Files\Microsoft Visual Studio\2022\...\VC\Auxiliary\Build\vcvars64.bat"
cl /std:c++17 /EHsc /MD /O2 /utf-8 /DNDEBUG /D_WINDOWS ^
   /I. /Iimgui main.cpp mem\phys_mem.cpp crs\ecs.cpp crs\instakill.cpp ui\panel.cpp ^
   imgui\imgui.cpp imgui\imgui_draw.cpp imgui\imgui_widgets.cpp imgui\imgui_tables.cpp ^
   imgui\backends\imgui_impl_win32.cpp imgui\backends\imgui_impl_dx11.cpp ^
   /link /SUBSYSTEM:WINDOWS d3d11.lib dxgi.lib advapi32.lib R3.lib /OUT:bin\crsed-console.exe
```

关键编译选项：

| 选项 | 为什么 |
|---|---|
| `/utf-8` | 源码里有中文，不加 MSVC 会按 GBK 解释成乱码 |
| `/MD` | **必须和 R3.lib 一致**：`dumpbin /directives R3.lib` 里有 `/DEFAULTLIB:"MSVCRT"` 且导入 `ucrtbase`，说明它是 `/MD` 编的。工程里写的是 `MultiThreadedDLL`；改成 `/MT` 会报 LNK4098 并出现两套 CRT 混用（句柄/FILE 会串） |
| `/EHsc` | 工程里是 `<ExceptionHandling>Sync</ExceptionHandling>`；不加会一堆 C4530 |
| `x64` | R3.lib 只有 x64 |

---

## 3. 运行前提（按顺序）

1. **管理员运行** `crsed-console.exe`（用户态通道也需要，方便统一）。
2. **游戏用直开方式启动**：
   `SteamLibrary\steamapps\common\CRSED\win64\cuisine_royale.exe`，
   工作目录设成游戏根目录，**不要走 `cuisine_royale_BE.exe`**（docs/02 §3 路线 A）。
3. 面板顶部会自动按 **crsed 自己的驱动 → R3 → gdrv64(BYOVD) → 用户态** 的顺序建立通道：
   - `读写通道：crsed 驱动（WinCacheMgr IOCTL）` → 自己的驱动，最干净（推荐）
   - `读写通道：驱动通道（PhysMem 内核读）` → R3 签名没被吊销时才可能
   - `读写通道：gdrv 页走查（BYOVD，无句柄）` → 兜底，BE 在线也能用
   - `读写通道：用户态（OpenProcess）` → 只要求游戏直开、BE 不在场

   > 用我们自己的驱动时：把 `crsed_rw.sys` 放到 `crsed-console.exe` **同一个目录**，
   > 程序会自动 `sc create` + `sc start` 并打开 `\\.\WinCacheMgr`（需要管理员）。
4. 点 **附加游戏** → 显示 pid / 基址 / stamp。
5. 进训练场（本机模拟实体最全），按 **F7** 开秒杀。

> **驱动为什么会起不来**：R3.lib 释放出来的 `DXC_*.sys` 签名被微软吊销了，
> 代码完整性日志（事件 3023）会写 "The driver ... is blocked from loading as the driver
> has been revoked by Microsoft"。此时服务能建（系统日志 7045 可见），但 `ci.dll` 拒绝加载。
> 这不是权限问题，也不是 HVCI（实测 `HypervisorEnforcedCodeIntegrity Enabled=0`）。

> 驱动加载失败一般是两件事：没管理员，或 Windows 的驱动签名策略把加载挡了
> （`bcdedit /set testsigning on` 或你的加载方式本身决定），跟本程序无关。

---

## 4. 用法

| 操作 | 说明 |
|---|---|
| 大按钮 / **F7** | 开 / 关秒杀。关闭时把**改过的地址按原值写回** |
| 倍率输入 + `100 / 1000 / 10000 / 应用` | `hitpoints__dmgMult` 写多少。训练场 1000 就够一枪 |
| **破新手保护** | 把 `newbie_hitpoints_mod__oneHitThreshold` 清 0；不开的话新手可能"一枪变两枪"（docs/37 §2） |
| **忽略队伍** | 连自己队一起打，单人调试用 |
| **跳过已死亡** | `isAlive == 0` 的实体不写，省写入量 |
| **立即重扫 / F5** | 换枪换局、新实体进场后强制重算 |
| **打印报告 / F9** | 目标表打到日志 + `instakill-report.txt` |
| **恢复原值** | 手工止血：所有改过的地址写回原值 |

---

## 5. 为什么这样能过检测

| 检测面 | 本程序的做法 |
|---|---|
| BE 的 `ObRegisterCallbacks`（剥新句柄 VM_READ/WRITE） | 主用 **gdrv64（BYOVD）+ 页走查**：不创建任何进程句柄，读写走物理页 |
| R3/PhysMem 驱动签名被吊销（3023） | 自动降级到 gdrv；R3 只当第一优先尝试，失败不影响功能 |
| BE 的模块/内联 hook 扫描 | 不注入、不改游戏代码、不装 hook，游戏 `.text` 一个字节没动 |
| BE 的用户态内存扫描（`BEClient`） | 本进程只是一个 ImGui 程序，不含游戏结构体特征串 |
| 内核态兜底 | gdrv 服务名随机、退出即删（用内嵌 blob 装的情况），不长期驻留 |

程序里**没有** `OpenProcess`（除非两条内核通道都不可用才退用户态）/
没有 `WriteProcessMemory` / `CreateRemoteThread`。

---

## 6. 偏移与版本

`crs/offsets.h` 里的值对应客户端 **stamp `0x69EF62FE`**。
面板上会显示实时 stamp，不一致会标黄："与偏移表不一致！"。

要更新的东西只有三类：

```
模块 RVA      kEm 0x4BD65D8   kCameraPos 0x4B4E620
EM 内偏移     archDesc@0x178 archOff@0x180 compIdx@0x200 stride@0x208 hashes@0x2F8 numComps@0x320
组件哈希      dmgMult 0x75642E4B / team 0xCA2C21CA / transform 0x54CB7EBB / isAlive 0x34CA26FC
```

哈希是从 `docs/37 §3` 的实测表里来的，换客户端如果只是 RVA 变了，哈希一般还能用。

---

## 7. 健壮性设计（踩过的坑都堵了）

1. **原值回滚**：第一次写某个地址前先读原值记进 `recall_`（同时记住"我们写进去的值"），
   `Stop()` / 退出 / 「恢复原值」时只在"当前值仍等于我们写的值"时才写回。
   —— 这样既不会把 `oneHitThreshold` 的原值写歪成 1.0，也不会在实体回收后把 1000 盖到别人的内存上。
2. **关闭即停**：「恢复原值」会先把引擎停掉（`running_.exchange(false)`），否则 worker 300ms 后
   又把值写回去，而记录里的"原值"会变成我们自己写的倍率 —— 越恢复越脏。
   `workMx_` 把「扫描/补写」与「停止/恢复」串行化（锁序恒为 `workMx_ → mx_`），UI 线程和 worker
   同时进来也不会打架。
3. **F5 只探路**：关闭状态下按 F5 只做解析和列表刷新，**不写内存**，避免"关了还在改游戏"。
4. **pid 切换丢弃**：游戏重启后旧地址失效，`SyncPid()` 丢掉记录而**不写入**；写路径还额外校一次 pid。
5. **列基址用 cap 不用 count**：`block + stride × cap`（docs/33 §1 的老坑）。
6. **批量读**：全表 1400 archetype 的列/步长/坐标一次批量取，单次扫描约几十次驱动往返；
   一次值一次驱动调用会把调用方堵死（docs/34 §5）。没目标时重试间隔自动降到 1 秒，
   不做高频空转。
7. **防御性校验**：指针 ≥ 0x1000000000、count ≤ min(200, cap)、capBits ≤ 20、列数 ≤ 4000、
   坐标落在 ±5000 内、目标先全收再排序取最近 512 个（避免低序号道具实体把名额占满）。
8. **扫描线程与 UI 分离**：引擎只写自己的快照，UI 只读快照，不跨线程碰控件。

---

## 8. 已知限制（别抱错期望）

1. **训练场已验证，真人对局未验证**：远端玩家的 `hitpoints__dmgMult` 是否同步、
   伤害是否仍由客户端结算，`docs/37 §5` 明确写着"未验证"。这条是原理上限，不是代码问题。
2. 若真人实体身上没有该组件（不复制），面板会显示 `目标=0` —— 那就是这条路走不通。
3. 新手保护即使清了 `oneHitThreshold`，`minDamageMult` / 平坦系数仍可能插一脚，
   必要时把 `H_NewbieMinMul` / `H_NewbieFlat` 也一起处理（哈希已在 offsets.h 里备好）。
4. `F5 / F7 / F9` 是 **全局热键**，会把这三个键从游戏手里抢走；不喜欢就改
   `main.cpp` 里的 `RegisterHotKey`。

---

## 9. 排错

| 现象 | 原因 / 处理 |
|---|---|
| 驱动加载失败，日志写 `PM_Load(...) 失败` | ① 服务名：实测是 `CR3Driver`；② 不是管理员；③ **签名被微软吊销**（事件 3023）——这条最常见，程序会自动退到用户态通道，只要游戏直开就能用 |
| `OpenProcess 失败 (err=5)` | 游戏走着 BE 启动器，BEDaisy 剥了句柄权限 → 直开 `win64\cuisine_royale.exe` |
| 用户态通道读得到基址，但 `目标=0` | 句柄被降权（读任意地址返回 299）：确认游戏进程是直开的那个 |
| `附加失败：找不到 cuisine_royale.exe` | 游戏没起 / 进程名不对（低配版是 `cuisine_royale-min-cpu.exe`，改 `crs::kExe`） |
| `读 EM 头失败` | 通道通了但进程不对，或游戏在加载画面（EM 还没建好），进场再点重扫 |
| `目标 = 0` | 没进图；或跳过死亡把所有人都滤掉了；或 selfTeam 判错（打开"忽略队伍"验证） |
| 一枪打不死 | 倍率调大；开"破新手保护"；确认打的是人不是建筑/载具 |
| 链接报 `LNK4098 / LNK2005 / LNK2038` CRТ 相关 | R3.lib 与工程的运行库不一致。本工程按 R3.lib 用 `MultiThreadedDLL`（/MD）；若换了一个 /MT 版的 R3.lib，把 `<RuntimeLibrary>` 改回 `MultiThreaded` |
| 中文变方块 | 系统没装微软雅黑（`C:\Windows\Fonts\msyh.ttc`），`main.cpp::LoadFonts` 有兜底顺序 |
