# 自制读写驱动（crsed_rw.sys）

## 它是什么

一个约 200 行的 WDM 驱动，只提供两个 IOCTL：

| IOCTL | 作用 | 请求结构（METHOD_BUFFERED） |
|---|---|---|
| `0x801` | 读目标进程内存 | `{ u32 pid, u32 flags, u64 va, u64 size }` + 输出 `size` 字节 |
| `0x802` | 写目标进程内存 | `{ u32 pid, u32 flags, u64 va, u64 size }` + 紧随 `size` 字节数据 |

- 设备：`\\.\WinCacheMgr`（名字在 `crsed_rw.c` 顶部宏里，可改）
- 实现：`PsLookupProcessByProcessId` + `KeStackAttachProcess` + `RtlCopyMemory`（`__try/__except` 包住）
- 不做页走查、不注册回调、不 hook、不隐藏；单次 ≤1MB
- 坏地址只会返回错误码（`DeviceIoControl` 失败），不会蓝屏

## 怎么编

**云上编（本机什么都不用装）**：仓库里已经有 `.github/workflows/build-driver.yml`

1. 把 `driver/` 目录一起上传到仓库
2. Actions → **build-driver** → Run workflow
3. 产物 `crsed_rw-signed` 里有三样：
   - `crsed_rw.sys`（已签名）
   - `crsed_test.cer`（公钥证书，本机要装它）
   - `crsed_test.pfx`（私钥，密码 `crsed`，**留在自己手里**）

工作流先试 WDK 的 msbuild；如果 runner 上没装 WDK 工程支持，会自动退到
`cl /c` + `link /DRIVER` 直接编（两条路都失败会明确报错）。

## 怎么在本机加载（测试签名路线）

> 前提：安全启动关闭（你这台已经是关的），且有管理员权限。
> 代价：桌面右下角出现“测试模式”水印；随时可回退。

```bat
:: 1) 导入证书（受信任的根 + 受信任的发布者）
certutil -addstore Root    crsed_test.cer
certutil -addstore TrustedPublisher crsed_test.cer

:: 2) 打开测试签名（管理员 cmd，然后重启）
bcdedit /set testsigning on
shutdown /r /t 0

:: 3) 重启后装服务并启动
copy crsed_rw.sys C:\Windows\System32\drivers\
sc create CrsedRw type= kernel binPath= System32\drivers\crsed_rw.sys start= demand
sc start CrsedRw

:: 4) 验证
sc query CrsedRw          :: 应该是 RUNNING
```

卸载/回退：

```bat
sc stop CrsedRw
sc delete CrsedRw
del C:\Windows\System32\drivers\crsed_rw.sys
bcdedit /set testsigning off
shutdown /r /t 0
```

## 拿到别人的签名后，先自己验这三条

```powershell
# 1) 签名链、签名者、有效期（看 NotBefore 是不是 2015-07-29 之前 = 老交叉签名）
Get-AuthenticodeSignature .\crsed_rw.sys | Format-List Status, StatusMessage, SignerCertificate

# 2) 更细的链验证 + 是否被吊销（会联网查 CRL/OCSP）
signtool verify /v /pa crsed_rw.sys
certutil -verify -urlfetch crsed_rw.sys

# 3) 装到内核后确认签名主体
Get-CimInstance Win32_SystemDriver | Where-Object Name -eq 'CrsedRw' | Select-Object Name, State
```

判读要点：

| 现象 | 说明 |
|---|---|
| `SignerCertificate.NotBefore` 早于 **2015-07-29** | 是老式交叉签名证书 → 靠“安全启动关闭”这个例外过 Windows 加载 |
| `Status = Valid` 但 `StatusMessage` 提到 revocation | 证书已被吊销 → 重启后就加载不了 |
| 签名主体是个不认识的公司/个人 | 可能来自泄露证书，BE/杀软按“恶意证书”名单处理 |
| 你拿到的 .sys 大小和你本地编的不一致 | 对方改过你的驱动，别用 |

> 提醒：`signtool`/`certutil` 只能证明“签名合法、未被吊销”。
> **它证明不了“BEDaisy 不会记录我”** —— 那是另一件事。

## 实测记录（2026-12-13，本机）

代签方给的空白驱动 `1.sys`（SHA256 `256443A8…2F6D`，30,704 B，KMDF 空壳，只导入
`DbgPrint/DbgPrintEx/RtlCopyUnicodeString/WdfVersion*`，无设备、无 IOCTL）：

| 项 | 结果 |
|---|---|
| 签名者 | `CN=Kiosk Logix LLC`（GlobalSign CodeSigning CA SHA256 G2） |
| 证书有效期 | 2014-09-19 → **2015-12-07（已过期）** |
| 交叉证书 | 带 `Microsoft Code Verification Root` → 老式交叉签名 |
| 时间戳 | DigiCert 2026 时间戳（**晚于证书有效期 10 年**） |
| `Get-AuthenticodeSignature` | `UnknownError`：证书不在有效期内 |
| **`sc start` 实测** | ✅ **`STATE: 4 RUNNING`，加载成功** |
| 系统日志 | 只有 7045（正常安装），无 7000 |
| 代码完整性日志 | **无 3023**（本机吊销名单没拦它） |

结论：**安全启动关闭时，Windows 确实会放行“2015-07-29 之前签发 + 老交叉签名”的驱动，
即使证书早就过期、时间戳在 10 年之后。** 之前"时间戳不成立就加载不了"的推断被实测推翻。
还没测的是 BE 的反应 —— 用 `be_test.ps1`。

## 空白签名测试（先花小钱验对方，别拿真驱动试）

思路：让对方用**同一张证书**签一个“什么都不做”的驱动（`blank_test.c`），
先看 Windows 认不认、BE 有没有反应、杀软杀不杀。三步都过再谈真驱动。

### 步骤

1. **云上编出未签名的空白驱动**
   Actions → build-driver → 产物里找 `blank_test_unsigned.sys` 和 `blank_test.sha256`
   （这个文件里没有任何读写内存的代码，可以放心给对方看）

2. **发给对方签**
   明确要求：**用你将来要用的那张证书签**，并且把这张证书的 `.cer` 一起给你。
   对方如果说“不能给证书”——那就不必再谈了。

3. **签回来先验，别急着装**

   ```powershell
   powershell -ExecutionPolicy Bypass -File driver\verify_sign.ps1 `
       -Path .\blank_test_signed.sys `
       -ExpectSha256 <上一步 blank_test.sha256 里的值>
   ```

   | 结果 | 含义 |
   |---|---|
   | `hash check: MISMATCH` | 对方改过文件 → **直接丢弃** |
   | `status: NotSigned` | 没签上，白花钱 |
   | `NotBefore` 早于 2015-07-29 | 老交叉签名，靠“安全启动关闭”这个例外 |
   | 出现 revocation / CRL 字样 | 证书已被吊销，重启后就加载不了 |

4. **离线测（先不开游戏）**

   ```bat
   sc create BlankSig type= kernel binPath= C:\full\path\blank_test.signed.sys start= demand
   sc start BlankSig
   sc query BlankSig        :: RUNNING = Windows 这关过了
   sc stop BlankSig
   sc delete BlankSig
   ```

5. **BE 在线测（关键一步）**
   - 从 Steam 正常启动游戏（走 BE），进一局正式对局
   - **在局内**执行第 4 步的 `sc create` + `sc start`
   - 观察 10~15 分钟并记录：
     - BE 有没有弹窗 / 踢人 / 掉线
     - 游戏有没有崩、系统有没有蓝屏
     - 鼠标键盘是否异常（BE 有时会静默限制输入）
   - 结束后跑一遍：

     ```powershell
     Get-WinEvent -FilterHashtable @{LogName='System'; Id=7045,7000,7001,7026; StartTime=(Get-Date).AddHours(-1)} |
         Select-Object TimeCreated, Id, Message | Format-List
     Get-WinEvent -LogName 'Microsoft-Windows-CodeIntegrity/Operational' -MaxEvents 20 |
         Where-Object Id -eq 3023
     ```

6. **结论**
   - 能加载 + 局内不踢 → 这个证书“当下”可用，但注意 BE 封禁常是延迟的
   - 能加载 + 被踢 / 崩 → 这就是“签名能过 BE”这句话的真相：它只过了 Windows 那关

> 这一步测的是**证书 + 加载行为**，不是“能不能读写”。读写是第 2 步（真驱动）才验的。
> 但顺序很重要：证书不行的话，真驱动签了也白签。

## 关于“找人签名 / 黑签”，这些是真话

| 方式 | 实际能过吗（Win10 22H2） | 能活多久 | 风险 |
|---|---|---|---|
| **自签 + testsigning** | ✅ 100% | 只要你不动它就一直有效 | 测试模式水印；部分反作弊可能拒绝在测试模式运行 |
| 正规 EV 证书 + 交叉签名 | ❌ 基本不行 | — | Win10 1607 之后内核驱动必须由微软签，老交叉证书已过期 |
| 微软 attestation / WHQL | ✅ | 长期 | 要企业身份 + EV 证书 + 微软账号；外挂类驱动会被拒 |
| **黑签（泄露/盗用证书）** | ⚠️ 有时能 | **几天到几周**，一旦证书被吊销立刻失效 | 证书吊销后驱动直接加载失败（就是你现在 R3 那份的处境）；杀软/反作弊按“已知黑签”直接杀；法律风险落在签字人身上 |
| **黑签（拿别人微软账号做 attestation）** | ⚠️ 有时能 | 账号被封就全废 | 同上，且微软会连带吊销那批签名 |

一句话：**黑签买到的是“能跑几周”，不是“解决问题”**。你现在手上 R3 那份就是黑签到期后的典型下场 —— 服务能建、驱动被 `ci.dll` 拒绝。

## 更稳的替代：手动映射（不需要任何签名）

如果不想开测试模式，也不想追黑签，可以走这条路：

1. 用现成的 BYOVD（gdrv）当“踏板”，把 `crsed_rw.sys` 的镜像**手工映射**进内核池
2. 映射完立刻停掉/卸载 gdrv —— 系统里只剩一段没有模块记录、没有设备名的内核代码
3. BE 的模块列表扫描看不到它；`\Device\...` 也没有新设备

代价：实现复杂（PE 重定位、导入表解析、`PsLoadedModuleList` 摘链），且一旦写错就是蓝屏。
等自签这条路跑通、确认 IOCTL 逻辑没问题之后，再升级到手动映射比较稳。

## 程序侧接入（待做）

`mem/phys_mem` 里会新增一个后端 `Crsed`：
- 打开 `\\.\WinCacheMgr`
- `Read/Write` → `DeviceIoControl(0x801/0x802)`
- 优先级排在 gdrv 之前

驱动跑通之前先不加，避免编译出一堆用不上的代码。
