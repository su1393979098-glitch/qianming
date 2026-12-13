# 云端编译（本机不装任何东西）

本机没有 MSVC，也不想装 7 GB 的 Build Tools —— 那就让 GitHub 的 Windows runner 编。
它自带 MSVC + Windows SDK，我们只上传源码、下载 exe。

工程只有 **35 个文件 / 1.95 MB**，上传很快。

---

## 一次性准备（5 分钟）

1. 打开 <https://github.com/new>
2. **Repository name** 随便起（例如 `crsed-console`）
3. 选 **Private**（源码不要公开）
4. 不要勾 "Add a README file"，直接 **Create repository**

---

## 上传源码

进入新仓库 → **Add file → Upload files** → 把下面目录**里面的东西全选**拖进去：

```
D:\Documents\deepseek-harness\default-workspace\crsed-ext\prog\crsed-console\
```

要拖进去的是这些（不带外层 `crsed-console` 文件夹）：

```
main.cpp
build.bat
crsed-console.sln
crsed-console.vcxproj
CMakeLists.txt
README.md
PhysMem.h
R3.lib
ui_theme.h  ui_kit.h
crs\  mem\  ui\  imgui\  .vscode\  .github\
```

> 拖整个文件夹也行（工作流对两种布局都做了兼容），
> 但 `.github` 这个隐藏文件夹必须落在**仓库根目录**，否则 GitHub 认不出工作流。

然后点页面下方 **Commit changes**。

---

## 加工作流文件

如果 `.github/workflows/build-windows.yml` 没一起传上去，就在仓库里手工建：

1. **Add file → Create new file**
2. 文件名填（斜杠会自动建目录）：

   ```
   .github/workflows/build-windows.yml
   ```

3. 把 `prog\crsed-console\.github\workflows\build-windows.yml` 的内容整份粘进去
4. **Commit changes**

---

## 编译

1. 仓库顶部 **Actions** 标签
2. 左侧选 **build-windows** → 右边 **Run workflow** → 绿色按钮
3. 等 2~4 分钟（第一次要拉 runner 镜像稍慢）
4. 点进这次运行 → 底部 **Artifacts** → 下载 `crsed-console-x64.zip`
5. 解压得到 `crsed-console.exe`

之后每次改代码，只要 push 到 `main` 就会自动重编。

---

## 拿到 exe 之后

1. 放到任意目录（例如 `D:\Tools\crsed-console\`），**右键 → 以管理员身份运行**
2. 游戏用**直开**方式起：`win64\cuisine_royale.exe`，工作目录设成游戏根目录（不走 `cuisine_royale_BE.exe`）
3. 面板顺序：**加载驱动 → 附加游戏 → 进训练场 → F7**
4. exe 旁边会自动生成 `crsed-console.ini`（窗口位置）和 `instakill-report.txt`（F9 报告）

## 可能的坑

| 现象 | 原因 / 处理 |
|---|---|
| Actions 里没有 build-windows | `.github/workflows/build-windows.yml` 不在仓库根目录（被套进了子文件夹） |
| `throw "找不到 crsed-console.vcxproj"` | 上传时把文件塞进了子目录，或者漏传了工程文件 |
| msbuild 报 `error MSB8020` | runner 上工具集名不同：把 vcxproj 里 `$(DefaultPlatformToolset)` 改成 `v143` 再跑 |
| exe 在你机器上打不开，报缺少 `vcruntime140.dll` | 本机缺 VC++ 运行库（本工程是 /MD）。装 `VC_redist.x64.exe`，或换成 MinGW 版静态链接 |
| 想改成公开仓库 | 不要。这是游戏修改器源码，私有仓库足够用，Actions 私有仓库每月有免费额度 |

---

## 不想用 GitHub 的其他路子

| 办法 | 需要 | 备注 |
|---|---|---|
| 找一台装了 VS 的 Windows 机器编 | 别人的电脑 | 双击 `build.bat` 即可，产物在 `bin\Release\` |
| Azure Pipelines | 微软账号 | 和 Actions 同类，`windows-latest` 一样自带 MSVC |
| 云 Windows 主机（VPS） | 付费 | 远程进桌面装 VS，等于还是装 |

> **GitHub Actions 是这里唯一"零安装 + 免费 + 可复现"的选择**，其余都要么装东西、要么花钱。
