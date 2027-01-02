# Remoe Android

首次使用请先看 [Windows 主机 + Android 手机快速上手](../README.md#Windows-主机--Android-手机首次使用)。以下阶段记录是开发历史，不是首次安装的必经步骤。

原生 Kotlin Android 客户端工程。阶段 A 提供 libwebrtc codec、MediaCodec 和 EGL/GPU
能力探针。启动 Debug APK 后会自动执行检测；顶部 `RESULT` 应在支持 AV1 的设备上显示 `PASS`。

libwebrtc 固定版本、校验值、revision 与许可证记录见
`third_party/webrtc-sdk-android/README.md`。

## 阶段 A 真机结果

2026-08-28 在 HONOR AAP-AN00（Android 16 / API 36）上验证通过：

```text
RESULT: PASS — low-latency AV1 decoder 已初始化 (c2.qti.av1.decoder.low_latency)
EGL vendor: Qualcomm
EGL renderer: Adreno (TM) 840
```

探针使用 `DefaultVideoDecoderFactory` 显示实际协商 codec/fmtp 列表，并通过一个仅接受
`.low_latency` MediaCodec 的 `HardwareVideoDecoderFactory` 执行 AV1 `initDecode(1920×1080)`。
这样既验证了所选 AAR 编译时包含 AV1，也验证了目标设备上的 libwebrtc → MediaCodec
低延迟硬件解码路径能够创建和初始化。

## 阶段 B protocol v11

`app/src/main/java/top/ozaoza/remoe/protocol/` 使用显式 little-endian 编解码全部 protocol v11
控制消息，包括有状态的 WRMS 分片/合并 frame buffer。JVM 测试使用来自现有 Web/C++ 布局的
硬编码 golden bytes，并覆盖错误 magic/version/header size、保留位、截断、超长和非法 UTF-8。

```powershell
.\gradlew.bat testDebugUnitTest
```

## 阶段 C 开发连接页

启动 APK 后可点“我的电脑”下的“使用临时邀请”，粘贴 Host 输出的完整临时邀请链接，建立 STUN-only WebRTC 会话。Android 作为 offerer 创建
recv-only AV1/H.264 transceiver 和可靠有序的 `remoe-control` DataChannel，完成 WRMS
ready/ack、ClientConfig、StreamHeader、StreamReady 后把远端 VideoTrack 连接到
基于 EGL 的 `TextureView` 渲染器。目标 HONOR 设备的 `SurfaceViewRenderer` 能收到并解码视频帧，
但系统合成结果为黑屏；`TextureView` 路径已真机验证，并按视频宽高比完整显示、避免裁掉任务栏。

用户打开远程画面的“性能”面板时，每秒采集 inbound RTP stats，并把脱敏诊断写入应用私有目录的
`files/diagnostics/latest.log`。日志只记录候选类型和传输协议，不记录 IP、端口、SDP、ICE
candidate、invite session 或其他 token；面板关闭后停止 stats 轮询以减少功耗。后台策略见下文“会话与输入”。

个人热点场景需要启用 libwebrtc 的 any-address candidate gathering，使未被 Android
`ConnectivityManager` 枚举的 tethering 接口也能形成 peer-reflexive ICE 路径。未启用时双方
可以交换 candidate 和 STUN 检查，但无法选出成功的 candidate pair。

2026-08-28 在 HONOR AAP-AN00 与连接其个人热点的 Windows Host 上完成真实闭环：ICE 进入
`COMPLETED`，DataChannel ready/ack 成功，`c2.qti.av1.decoder` 解码 2880×1800 AV1 VideoTrack。
按开发指令在约 6 分钟时主动结束长稳测试；结束前累计接收约 398 MB、333572 个 RTP 包，网络
丢包为 0，解码 9418 帧、丢弃 31 帧。设计文档要求的完整 10 分钟长稳验收仍留待阶段 H 补跑。

## 阶段 D 网页二维码绑定

服务端使用 SQLite 持久化两分钟绑定状态机；二维码 token 与 Android 独立生成的 client secret
都只保存 SHA-256。`claim` 通过数据库条件更新完成原子竞争，网页在显示设备名称、型号和短核对码
后才能批准或拒绝。服务端测试覆盖过期、并发抢扫、拒绝和二维码重复使用。

已登录网页的“绑定 Android 手机”面板可生成二维码并轮询 claim。Android 使用 CameraX 和随 APK
打包的 ML Kit QR 模型扫码，不依赖 Google Play Services 下载；相机只在扫码 Activity 位于前台时
运行，识别成功立即关闭。绑定状态轮询也只在主 Activity 前台、且状态未结束时运行。

绑定地址只接受可信的 HTTPS 站点。请先核对二维码中的地址；注册验证成功后，才保存该站点与加密刷新令牌。
设备登录、主机列表、连接和注销沿用签发站点。托管邀请要求 WSS 同主机和端口；账号请求不跟随重定向。
无法确认来源的旧版令牌不迁移，需重新登录。退出、重新登录或换站会使旧账号的恢复和接管操作失效。

网页批准后，阶段 E 会继续登记本机 Android Keystore 设备密钥并建立 native session。

## 阶段 E 本地实现

Android 使用系统 Android Keystore 生成 P-256/ES256 设备密钥，私钥不可导出。登记 ceremony 只能
由已批准绑定的 client secret 领取；App 对包含 challenge、binding ID、device ID 和公钥的版本化消息
签名，服务端验证后在同一 SQLite 事务中保存设备公钥、native refresh session 并完成绑定。一个
网页账号可以关联多台 Android 设备，每台设备使用不同密钥。

refresh token 使用 Android Keystore 中的 AES-256-GCM key 加密后保存，access token 仅驻留内存；
应用重启时用 refresh token 换取新的短期 access token。refresh token 丢失时可用本机设备密钥
签名 challenge 重新登录；卸载或清除 App 数据会删除密钥，因此必须重新扫码绑定。

该流程不依赖 Credential Manager、Google Password Manager、Digital Asset Links 或 Google Play。
生产服务部署和 HONOR 真机扫码绑定、本机密钥登录验收均已完成。

## 阶段 F 本地实现

登录成功后，Android 使用内存中的短期 access token 获取账号 Host 列表并显示在线状态；点击在线
Host 会通过受认证接口领取一次性 WSS invite，再复用阶段 C 的 WebRTC VideoTrack 连接。access token
临近过期时才使用加密 refresh token 续期，不做后台定时刷新；注销会撤销服务端 refresh session 并
清除本地密文。当前保留手动 invite 输入作为开发诊断入口。

本阶段的 API、单测、lint 与 APK 构建已通过；真实账号 Host 列表、一次性 invite 和正式 WebRTC
连接已在 HONOR 真机验收。

## 阶段 G：触摸控制

新安装默认直触，已有选择会保留。轻点定位，长按 480 毫秒后松开右击，长按再移动拖拽。
单指滑动平移画面，双指同向滚动远端内容，捏合在 35%–1200% 范围缩放。菜单里的“适应窗口”
只复位本地视口，不移动远端指针。“旋转画面”切换横竖屏，不改变电脑端分辨率。

触控板使用长按后移动拖拽，双指长按后拖动滚轮。画面可自由平移，保留一小部分在屏幕内方便拖回。
切换输入模式会取消当前手势。操作栏可拖动和排序；点按性能面板可选指标和字号，拖动可改变位置。

“打字”沿用原有的手机输入法与逐次回显，屏幕键盘和快捷键保持原来的操作。
窗口失焦、断开连接或收起面板时释放按键。

本地测试覆盖手势识别、取消释放、视口恢复及触点与指针的坐标换算。真实手感仍需在手机上验收。

“剪贴板”提供原有的手机与电脑文本功能。手机不接收文件；原生 Windows 与 Web 使用协商后的 FCLP。

- 连接设置可以选择自动、优先 AV1/H.265/H.264，或使用原版协商。以设备实际支持和对端回答为准。
- “弱网优先”和“动态分辨率（AV1）”各自默认关闭，限 CBR。后者调整编码尺寸，不改变桌面分辨率。
- “屏幕”只在主机支持时可用。自动选屏的 DD 主机可切换目标；已授权管理的虚拟屏可选用主机列出的模式。
- 每台电脑只显示一个连接入口。要接收声音，先勾选“本次接收电脑声音”，再按原来的方式连接。
- 状态面板可增选编码、解码耗时、尺寸、视口和指针详情；没有有效数据时显示“—”。
手机端拒绝发送标记为敏感的剪贴内容；旧 Host 发来的纯文本没有隐私标记，不能据此判断文本是否私密。

### 会话与输入

切后台释放远程输入。45 秒后挂起，在此之前回来时沿用仍有效的会话；
超时后，账号连接用主机 ID 重新申请邀请，手动邀请可能已失效。普通连接默认无声，
明确选择声音后，同一次会话的恢复会沿用本次 Opus 码率。

远程操作栏和性能浮层沿用原版设置。功能验收需使用与本主机对应的客户端和信令服务。

## 实时键盘输入

手机在原来的输入框内组字，确认后向电脑发送文字。追加、删除与替换仍走原有的 `RTXT` 编辑消息，不需要切换输入模式。
外接键盘保留左右修饰键、数字小键盘及长按重复。失焦、断线或切后台释放按键并取消未提交组字。
厂商系统输入法和实际 Windows 输入效果仍需在设备上验收。

## 自行管理 Release 签名

项目不使用 Google Play / Play App Signing。Release APK 必须始终使用同一枚自行保管的密钥；密钥
丢失后，已安装用户无法升级到新版本。运行以下脚本交互式创建密钥，密码只在 `keytool` 中输入：

```powershell
.\create-release-keystore.ps1
```

`private/` 与常见 keystore 后缀已被 Git 忽略；仍应在密码管理器保存密码，并把 keystore 加密备份
到至少两个独立位置。Release 签名只用于 APK 安装与升级身份，不参与 Android 设备密钥协议。

Release 构建只从进程环境读取签名配置：

```powershell
$env:REMOE_RELEASE_STORE_FILE = 'C:\secure\remoe-release.p12'
$env:REMOE_RELEASE_STORE_PASSWORD = '<from password manager>'
$env:REMOE_RELEASE_KEY_ALIAS = 'remoe-release'
$env:REMOE_RELEASE_KEY_PASSWORD = '<from password manager>'
.\gradlew.bat assembleRelease
```

缺少任一变量时，Release 构建会直接失败，不会悄悄生成未签名 APK。

## 本机命令

```powershell
$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
.\gradlew.bat assembleDebug
.\gradlew.bat installDebug
& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" shell am start -n top.ozaoza.remoe/.MainActivity
```

建议直接用 Android Studio 打开本目录。连接实体设备后，设备应在以下命令中显示为 `device`：

```powershell
& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" devices -l
```

## GitHub 自动构建

仓库的 `Build and release` GitHub Actions workflow 会在主分支提交、`v*` 标签和手动触发时运行
Android JVM 单元测试，并使用固定的自管密钥构建 arm64-v8a Release APK。构建结果可在 workflow
run 的 Artifacts 中下载，文件名为 `remoe-android-arm64-v8a-release.apk`；`v*` 标签触发的
GitHub Release 也会附带同名 APK。PR 不会运行签名构建，避免向不受信任的 PR 暴露签名密钥。

首次运行前，在仓库的 `Settings` → `Secrets and variables` → `Actions` 中配置以下 Repository
secrets：

- `REMOE_RELEASE_KEYSTORE_BASE64`：`remoe-release.p12` 文件的 Base64 内容。
- `REMOE_RELEASE_STORE_PASSWORD`：密钥库密码。
- `REMOE_RELEASE_KEY_ALIAS`：密钥 alias，默认创建脚本使用 `remoe-release`。
- `REMOE_RELEASE_KEY_PASSWORD`：密钥密码。

可以在 PowerShell 中把密钥库转换为 Base64 并直接复制到剪贴板，命令不会修改原文件：

```powershell
[Convert]::ToBase64String(
    [IO.File]::ReadAllBytes((Resolve-Path .\private\remoe-release.p12))
) | Set-Clipboard
```

必须持续使用同一个 `.p12` 和同一 alias；更换或丢失密钥后，GitHub 生成的新 APK 将无法覆盖升级
已经安装的版本。
