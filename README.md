<p align="center">
  <img src="android-client/design/app-icon.svg" width="144" height="144" alt="remoe 图标">
</p>

<h1 align="center">remoe</h1>

<p align="center">
  <strong>面向自托管场景的低延迟、跨平台远程桌面系统</strong>
</p>

<p align="center">
  Windows Host · Web Client · Android Client · Windows Native Client
</p>

## 项目概述

remoe 是一套以 WebRTC 为传输基础的远程桌面系统，面向重视低延迟、硬件加速、移动端交互与
自主管理服务端的使用场景。系统通过 WSS 完成身份认证与连接协商；会话建立后，视频、键鼠控制和
纯文本剪贴板直接通过 WebRTC 传输，信令服务不转发桌面画面或业务数据。

Windows Host 使用 Desktop Duplication API 捕获指定显示器，按协商编码探测 Intel oneVPL 和 NVIDIA NVENC。
无多编码协商时沿用 AV1。独立的兼容版本 `remoe_host_x264.exe` 使用 GDI BitBlt、libyuv
和 x264 生成 H.264，适用于 Microsoft Basic Render Driver、Matrox G200e 等不具备可靠硬件采集或
AV1 编码能力的环境。

Web、Android 和 Windows 原生客户端共享同一连接协议。账号以 passkey 登录；Windows Host 通过
短期配对码加入账号，Android 设备则通过二维码批准流程和 Android Keystore 中不可导出的设备密钥
完成绑定。一个账号可以管理多台 Host 和多台客户端设备。

账号主机默认保护正在使用的连接，忙碌时返回 409。可在设备设置中选择允许新连接替换旧连接，
也可切回保护模式。是否允许替换由主机所属账号的信令策略决定。

> [!IMPORTANT]
> 请使用同一提交构建的主机和客户端。两个历史 v11 分支对能力位 4、5 的含义不同；不要只看协议版本判断兼容。
> Windows、网页和 Android 可按次接收 Host 系统声音（Opus，不采集麦克风）。[文件互传](docs/file-clipboard.md)为可选的单文件传输，最大 64 MiB。只支持 STUN 直连，不提供 TURN 中继。

Windows 原生客户端另有[从服务端下载文件](docs/file-clipboard.md)功能。两端更新后，点击远程窗口顶部的“从服务端下载文件…”，在远端选择单个文件，再选择本机保存位置。独立下载不受剪贴板的 64 MiB 上限限制。

## Windows 原生 IP 直连

现已恢复无需域名/账号服务器的 Windows 原生客户端直连：Host 使用 `--direct --port 5000 --direct-key-file <文件>`，
客户端窗口下方填写 IP/域名、端口、密钥，或使用 `--host <IP或域名> --port 5000 --direct-key-file <文件>`。
域名仅用于系统 DNS 解析，后续连接解析出的 IP，TLS 仍不发送域名 SNI；注意 DNS 查询本身可能暴露域名。
采用无域名 SNI 的 TLS ECDHE-PSK 加密协商；视频仍需 WebRTC UDP，适用于局域网/VPN/可路由公网地址，
不提供仅靠一个 TCP 端口的 NAT 中继。安装、权限及限制详见 [IP 直连说明](docs/direct-ip.md)。

## 核心能力

- **视频传输**：Web 使用无序零重传 DataChannel + WebCodecs，Android 使用 WebRTC VideoTrack，
  网页沿用 AV1/H.264；Android 和 Windows [弱网模式](docs/windows-client-weak-network.md)可协商 AV1、H.265 或 H.264。
  Windows 默认仍使用低延迟 AV1 DataChannel。AV1 纠错与动态分辨率按端点能力另行协商。
- **Windows 解码**：按可用性尝试 NVDEC、Media Foundation、oneVPL，实际能力取决于驱动和系统组件。
- **Opus 系统声音**：WASAPI 默认输出设备回环采集，48 kHz 双声道、20 ms 帧、客户端协商 6–510 kbps（默认 96）约束 VBR，使用独立的加密 WebRTC 音轨。详见 [音频说明](docs/opus-audio.md)。
- **跨平台客户端**：提供 Chromium 浏览器客户端、原生 Android 客户端和 Windows 原生客户端。
- **远程输入与剪贴板**：支持键鼠控制、移动端触控板指针、点击/拖拽、双指滚动、缩放和平移，
  以及双向纯文本剪贴板和单文件复制粘贴；网页端接收使用显式保存入口。
  详见 [单文件双向剪贴板说明](docs/file-clipboard.md)。
- **账号与设备管理**：支持 passkey、Host 配对、Android 设备密钥、设备列表和一次性连接邀请。
- **自托管服务**：提供 Node.js/SQLite 信令与账号服务，以及 Caddy、systemd 和 STUN-only coturn
  部署配置。

## 系统组成

| 组件 | 位置或产物 | 职责 |
|---|---|---|
| Windows Host | `remoe_host.exe` | DXGI 桌面捕获、硬件编码与远程输入 |
| GDI 硬编 Host | `remoe_host_gdi.exe` | 可选 GDI 采集与 NVENC，不链接 x264 |
| 本机录像 | `remoe_recorder.exe` | [MP4 与选屏 IVF](docs/windows-recorder.md) |
| 兼容 Host | `remoe_host_x264.exe` | GDI 桌面捕获与 x264 H.264 软件编码 |
| Web Client | `web-client/` | 浏览器登录、设备管理、WebRTC 播放和远程控制 |
| Android Client | `android-client/` | 原生设备绑定、硬件解码、直触或触控板 |
| Windows Client（实验性） | `remoe_client.exe` | 可选多编码解码与 D3D11 呈现；默认不构建 |
| 信令服务 | `signaling-server/` | passkey、设备状态、一次性邀请和 SDP/ICE 协商 |
| 部署配置 | `deploy/` | Caddy、systemd 与 coturn STUN-only 生产配置 |

## 文档导航

- [Android 客户端说明](android-client/README.md)
- [Android 客户端设计与阶段规划](docs/android-client-design.md)
- [信令服务生产部署](docs/signaling-server-deployment.md)
- [WebRTC 技术评估](docs/webrtc-evaluation.md)

## Windows 主机 + Android 手机：首次使用

请使用**同一版本**的 Windows Host 和 Android APK。已有配套成品可跳过构建；仅有 PR 时，需检出该 PR 的同一提交自行构建两端。Windows 需要可用的采集设备和兼容编码器（见下方环境要求），手机需 Android 8.0+、64 位 ARM。

1. 准备可用的 remoe 站点，在浏览器用通行密钥登录。没有站点时先看[信令服务部署](docs/signaling-server-deployment.md)。账号模式不是仅靠两份程序就能离线连接的 IP 直连。
2. 双击 `remoe_host.exe`，确认管理员授权，填写该站点的信令地址。首次建议选择「手动启动」并使用实体屏，无需虚拟显示驱动。要在锁屏时使用或开机自启，选择「安装为本地服务」。需要声音时勾选「允许发送电脑声音」。
3. 点「启动」，按提示打开配对网页，在「我的电脑 → 添加 Host」输入本机显示的短期配对码。手动模式下保持主机窗口开启；服务模式下完成安装即可关闭设置窗口。不要同时运行两个 Host。
4. 安装 APK，在同一站点的网页生成手机绑定二维码，用手机扫码，回网页核对设备和核对码后批准。在手机上完成登录，刷新「我的电脑」并连接。二维码和配对码只供本人使用。
5. 手机连接前勾选「接收电脑声音」，即可在远程按钮栏点「声音」静音或恢复。静音只影响手机上的远程播放，自动重连保留本次选择。账号连接未请求音频时，首次开启需确认重连。

切网时先尝试维持原有直连；若原路径失效，前台账号会话会尝试获取新邀请。恢复时间取决于网络、旧会话释放和主机重新上线。能登录但没有画面时，请同时检查编码器、UDP 防火墙和两端能否通过 STUN 直连；本项目没有 TURN 中继。

### 从完整 Git 检出构建同一对程序

在安装下方 Windows 工具链的 x64 开发者命令行中，从仓库根目录执行（需要 Ninja）。Android 需 JDK 17、Android SDK Platform 35、Build Tools 35.0.0，设置 `ANDROID_HOME`；首次构建需联网下载 Gradle 依赖。

```powershell
cmake -S . -B build-host -G Ninja -DCMAKE_BUILD_TYPE=Release -DREMOE_BUILD_CLIENT=OFF -DBUILD_TESTING=OFF
cmake --build build-host --target remoe_host
cd android-client
.\gradlew.bat -PpairedV12=true :app:assembleDebug
```

输出为 `build-host/remoe_host.exe` 和 `android-client/app/build/outputs/apk/debug/app-debug.apk`。`pairedV12` 仅用于调试包与常规客户端并存，不是协议或功能开关。自编译调试包不等于官方签名包，不能用不同签名覆盖同包名应用；公开分发请参阅 [Android 签名说明](android-client/README.md#自行管理-release-签名)。

## 环境要求

- Windows 10/11 x64
- Visual Studio 2022（Desktop development with C++）及 Windows 10/11 SDK
- CMake 3.24+
- 支持 AV1 硬件编码的 Intel GPU 和当前 Intel 图形驱动；或作为回退，支持 AV1 NVENC 的
  NVIDIA GPU 和兼容驱动（通常为 Ada Lovelace 或更新架构）
- NVIDIA Video Codec SDK 13.0.37，默认路径：
  `third_party/NVENC_Video_Codec_SDK_13.0.37`
- libdatachannel 0.24.5 及其固定版本子依赖，默认路径：
  `third_party/libdatachannel-0.24.5`
- Mbed TLS 3.6.7 源码，默认路径：`third_party/mbedtls-3.6.7`
- Opus 1.5.2 源码（已随仓库提供），默认路径：`third_party/opus-1.5.2`
- 构建 Intel host 编码器或 client 时需要 Intel oneVPL 2.10+ 源码，默认路径：
  `third_party/libvpl`
- Windows Client 需有可用解码器。可选 NVDEC 需要匹配的 CUDA 与 Video Codec SDK 构建依赖，缺少时跳过；也可显式设置 `-DREMOE_BUILD_NVDEC=OFF`。

仅构建 `remoe_host_x264.exe` 时还需要：

- libyuv 源码，默认路径：`third_party/libyuv`
- x264 源码及以 MSVC 构建的静态库，默认分别为 `third_party/x264` 和
  `third_party/x264/build-msvc/libx264.lib`
- NASM，以及能够执行 x264 `configure`/`make` 的 MSYS2、Git Bash 或 WSL 环境

当前工程固定使用 NVENC API 13.0，以兼容本机驱动 596.49。若替换 SDK，所用 SDK 的 NVENC API
版本不能高于驱动通过 `NvEncodeAPIGetMaxSupportedVersion` 返回的版本。

## 构建

推荐在普通 PowerShell 或命令提示符中使用自动构建脚本。它会查找最新安装的 Visual Studio
（2022 或更新版本）、加载 x64 MSVC 环境，并使用 Ninja Multi-Config 构建。这也适用于 CMake
尚未提供对应 Visual Studio 生成器的新版 Visual Studio：

```powershell
.\build.cmd
# 或构建其他配置
.\build.cmd Debug
```

默认生成 `build-local/Release/remoe_host.exe` 和本机录像器；显式启用实验性客户端时还会生成
`remoe_client.exe`。libdatachannel 及其加密、SCTP/SRTP 依赖均静态链接，不需要随程序分发
`datachannel.dll`。脚本要求 Visual Studio 安装了
“Desktop development with C++”，并且 PATH 中存在 Ninja；Visual Studio 的 C++ CMake tools
组件或单独安装的 Ninja 均可。

当 `third_party/libvpl` 存在时，host 会编入 Intel 硬件 编码支持。原生 client 已退出默认构建；仅在
兼容或诊断需要时手动配置 `-DREMOE_BUILD_CLIENT=ON` 才会生成
`build-local/Release/remoe_client.exe`。如果 oneVPL 源码不在默认位置，可同时传入
`-DVPL_ROOT="D:/path/to/libvpl"`。依赖缺失时 host 仍可构建，但只使用 NVENC。NVENC DLL
在需要时才动态加载；没有安装 NVIDIA 驱动不会影响 Intel 路径启动。
Windows 原生客户端可在连接前选择[弱网模式](docs/windows-client-weak-network.md)，默认仍使用低延迟 DataChannel。

libdatachannel 使用随项目编译的 Mbed TLS 静态加密后端，因此不要求开发机额外安装 OpenSSL SDK。
WSS 连接会将 Windows 当前用户和本机的 `ROOT` 证书库导出给 Mbed TLS，用于验证服务器证书链及
域名；证书无效时连接会直接失败，不会退化为跳过验证。
`src/webrtc_transport.*` 提供 WebRTC 传输封装。默认 Host 目标只编译发送路径；实验性 native client
和端到端测试使用单独的接收兼容目标。可靠有序的 control DataChannel
承载参数协商和键鼠输入；标准 VideoTrack 为 Android 和 Windows 弱网模式承载视频，无序 DataChannel
为 Web 和 Windows 默认模式承载低延迟编码帧。SDP/ICE 经 WSS 中继，
STUN 地址由信令 URL 自动派生，TURN 有意禁用。

原有的 Visual Studio 生成器方式仍然支持。在 “Developer PowerShell for VS 2022” 中执行：

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

若 SDK 位于其他路径：

```powershell
cmake -S . -B build -A x64 -DNVENC_SDK_ROOT="D:/path/to/Video_Codec_SDK"
cmake --build build --config Release
```

生成文件为 `build/Release/remoe_host.exe`。

### 单独构建 GDI + NVENC Host

```powershell
cmake -S . -B build-local -DREMOE_BUILD_GDI_HOST=ON
cmake --build build-local --config Release --target remoe_host_gdi
```

`remoe_host_gdi.exe` 用 GDI 将桌面捕获到 CPU 内存，再上传到 NVIDIA GPU 硬件编码。
适合 GDI 能捕获、但 Desktop Duplication 无法在编码显卡上捕获的显示器。只提供 NVENC；
Intel oneVPL 仍由默认的 `remoe_host.exe` 提供，无硬件编码时可另选 `remoe_host_x264.exe`。
该目标默认关闭且不需要 libyuv 或 x264。它沿用 `--display` / `--output` 启动选屏，
没有 DD 的会话换屏或虚拟显示器管理；输出使用采集尺寸（向下取偶）。

### 单独构建 GDI + x264 Host

x264 需先在已加载 x64 MSVC 环境的 shell 中配置为静态库。下面的 `bash` 和 `make` 可来自
MSYS2/Git Bash；若使用 WSL，需要把 `CC` 和 `AS` 指向 Windows 的 `cl.exe` 与 `nasm.exe`：

```powershell
New-Item -ItemType Directory -Force third_party\x264\build-msvc | Out-Null
Set-Location third_party\x264\build-msvc
bash ../configure --host=x86_64-w64-mingw32 --enable-static --disable-cli --disable-opencl
make -j
Set-Location ..\..\..

cmake -S . -B build-local -DREMOE_BUILD_X264_HOST=ON
cmake --build build-local --config Release --target remoe_host_x264
.\build-local\Release\remoe_host_x264.exe --check-encoder
```

若依赖不在默认位置，可设置 `LIBYUV_ROOT`、`X264_ROOT`、`X264_BUILD_ROOT` 和 `X264_LIBRARY`。
该功能默认关闭，因而不会改变普通 `remoe_host.exe` 的构建或许可证边界。

`remoe_host_x264.exe` 静态链接 GPL x264，分发该二进制时应把它作为 GPL 版本处理，提供对应完整源码
和 GPL 许可证，并确保项目中与其组合的代码许可证兼容。此目标没有 NVIDIA 功能或 NVIDIA SDK 依赖；
`remoe_host.exe` 仍是独立的 Intel/NVIDIA 硬编版本。这里是构建结构说明，不替代针对具体发行方式的法律意见。

### GitHub 自动构建与发布

仓库中的 `.github/workflows/release.yml` 会在向 `main` 推送或提交 Pull Request 时自动执行
Windows x64 Release 构建和原生测试。构建结果可从对应 GitHub Actions 运行记录的 Artifacts 中下载。

推送以 `v` 开头的版本标签时，工作流还会创建 GitHub Release，并上传包含
`remoe_host.exe` 以及本说明文件的 `remoe-windows-x64.zip`：

```powershell
git tag v0.1.0
git push origin v0.1.0
```

发布新版本前需要同步更新 `CMakeLists.txt` 中 `project(... VERSION ...)` 的版本号。

## 运行

`remoe_host.exe` 默认以当前用户权限运行；首次配置防火墙时会为规则安装弹出一次 UAC。若希望 host
本身也以管理员权限运行，可添加 `--admin`，程序会使用 Windows `runas` 重新启动自身；如果用户拒绝
授权，host 不会运行。管理员权限可以减少
普通高完整性窗口的交互限制，但不能访问 Windows 登录/UAC 安全桌面；这类场景必须使用下述
LocalSystem 服务模式，而不是仅添加 `--admin`。

首次正常启动时，host 会检查是否存在精确绑定当前 `remoe_host.exe` 路径的入站 UDP 防火墙规则。
规则缺失、禁用或指向旧路径时会弹出一次 UAC 请求，随后创建适用于 Domain、Private 和 Public
网络的 `remoe host WebRTC UDP` 程序规则。`--help` 和 `--check-encoder` 不触发该检查。

启动 host（信令 URL 必填）：

```powershell
.\build-local\Release\remoe_host.exe `
  --signal-url "wss://signal.example.com/signal"
```

参数：

| 参数 | 默认值 | 含义 |
|---|---:|---|
| `--signal-url` | 必填 | WSS 信令服务基础 URL；host 会注册到账号设备列表 |
| `--output` | `0` | 显示器索引（跨所有 DXGI adapter 顺序编号） |
| `--list-displays` | 关闭 | 单独使用，列出当前活动实体屏后退出 |
| `--settings` | 关闭 | 单独使用，打开前台启动设置；选择账号、临时邀请或认证直连 |
| `--enable-system-audio` | 关闭 | 允许向明确请求声音的客户端发送系统播放音频 |
| `--enable-file-clipboard` | 关闭 | 允许已协商的单文件剪贴板和原生独立下载 |
| `--max-fps` | 不限制 | 可选的 client 最大帧率 |
| `--max-bitrate` | 不限制 | 可选的 client 最大 CBR 码率，单位 Mbps |
| `--admin` | 关闭 | 通过 UAC `runas` 重新启动为管理员进程 |
| `--check-encoder` | 关闭 | 无需信令，采集并硬件编码一个 AV1 测试帧后退出 |
| `--repair` | 关闭 | 在 Host 本机重新生成配对码、转移账号并轮换设备凭证 |
| `--legacy-invite` | 关闭 | 兼容模式：自动生成并打印匿名邀请 URL |
| `--install-service` | 关闭 | 注册并启动自动启动的 LocalSystem Host 服务；其余参数保存到服务配置 |
| `--uninstall-service` | 关闭 | 停止并删除 LocalSystem Host 服务 |

常规账号启动使用 `--signal-url`；临时邀请需另加 `--legacy-invite`。`--direct` 不需要信令地址。
可单独使用 `--settings` 选择本次启用的功能。面板不替换已运行的服务，不保存本次临时绑定。
选择实体屏只决定初始采集目标，不禁止会话内切屏。`--manage-vdd` 是显式虚拟屏管理选项，并非自动安装驱动。

电脑文本历史与普通剪贴板同步分开处理。手机打开剪贴板历史时才请求主机列表。
声音和[文件收发](docs/file-clipboard.md)都需主机授权，选中后请注意本机声音和文件内容可能发送给对端。

### LocalSystem 服务与锁屏/安全桌面

若需要远程查看登录 PIN 界面、锁屏后继续控制或操作 UAC 提示，必须把 Host 安装为 Windows 服务。服务本体在 Session 0 中以
LocalSystem 常驻，并在当前活动的交互会话中启动同样为 LocalSystem 的 Host worker；不能直接在
Session 0 中运行桌面捕获。

首次安装（命令会自动请求一次管理员权限）：

```powershell
.\build-local\Release\remoe_host.exe --install-service `
  --signal-url "wss://remoe.oza-oza.top/signal"
```

安装器会先把 Host 可执行文件复制到继承管理员写权限的
`%ProgramFiles%\remoe`；不要让 LocalSystem 服务直接运行普通用户可写的 `build-local` 文件。服务名为
`remoe-host`，启动类型为“自动”（不延迟）。重新安装也会清除旧版的延迟启动标志。首次 worker 启动时可能出现新的配对码：
LocalSystem 使用 `%SystemRoot%\System32\config\systemprofile` 下独立的 DPAPI 身份，不会读取当前
登录用户保存的 `%LOCALAPPDATA%\remoe\host-identity.bin`。重新执行安装命令会停止服务、更新路径和
参数、复制最新构建后再启动；因此重新编译或更换信令地址后也应重新执行一次。

卸载：

```powershell
.\build-local\Release\remoe_host.exe --uninstall-service
```

采集与输入分别运行在不创建窗口/钩子的专用线程上，通过 OpenInputDesktop / SetThreadDesktop
跟踪当前桌面。DXGI 访问丢失后重建 Desktop Duplication；GDI 路径重建 DC/位图；恢复后请求关键帧。
输入代理在切换/断线时释放旧按键；桌面不可访问时丢弃输入，不延后重放。登录/安全桌面不做剪贴板同步。
服务 worker 日志追加写入安装目录的同名 service.log，broker.log 保留 WTS 事件和 worker 退出原因；仅 SYSTEM 和管理员可读。
其中包括首次配对码，但不记录 PIN、密码或输入内容。用管理员 PowerShell 查看日志完成配对。
普通启动和 `--admin` 仍不能访问安全桌面。Ctrl+Alt+Del 属于安全注意序列，本版没有实现其远程发送；
强制要求该序列的策略仍需本地处理。本版未执行真实锁屏/PIN、UAC 和重启前登录的端到端验收，
请按 [Host 更新和验收说明](docs/host-secure-desktop-update.md) 在目标 Host 上测试。


对 `remoe_host_x264.exe`，`--output` 是 GDI `EnumDisplayMonitors` 的顺序；`--check-encoder` 测试
GDI 抓屏和 x264 H.264 软件编码。它接受同一套连接参数，但码率上限为 50 Mbps。GDI 路径会把鼠标
指针合成到画面中。浏览器使用 WebCodecs 解码 H.264 或 AV1；Windows 客户端连接 x264 主机时需用
弱网模式，并具备可用的 H.264 解码器。默认低延迟 AV1 不适用。

兼容原有启动脚本，`--fps` 和 `--bitrate` 分别作为以上两个上限的别名继续接受。实际编码参数由
每次连接的 client 请求决定；host 不带这些参数启动时不额外设置上限，显式设置后超出上限的请求会被拒绝。

WebRTC 会为 ICE 使用本机随机 UDP 端口；Windows Defender Firewall 首次运行可能提示放行。

首次运行时 Host 会打印十分钟有效的八字符配对码。在网页创建或登录 passkey 账号，输入配对码和
设备名称后，Host 会出现在“我的电脑”列表。长期设备凭证使用当前 Windows 用户的 DPAPI 加密，保存到
`%LOCALAPPDATA%\remoe\host-identity.bin`；后续启动不再配对。凭证丢失、系统重装或需要转移账号时，
在 Host 本机添加 `--repair` 再配对即可，旧账号会立即失去这台 Host。

## 浏览器 Client 运行

打开部署好的 HTTPS 网页，通过 passkey 登录后，在在线 Host 旁点击“连接”。服务器会在内部创建一次
短期 Nano ID session 并自动分配给 Browser 与 Host，用户不需要复制 Host IP、session 或邀请 URL。
首次创建账号以及使用恢复码恢复账号时，页面会显示一串只显示一次的轮换恢复码；如果恢复码也丢失，
仍可接触 Host 后使用 `--repair` 绑定到新账号。

## Windows 原生 Client

此客户端当前只作为实验性兼容与诊断工具保留，默认构建和发布包均不包含它。需要时可用
`cmake -S . -B build-local -G "Ninja Multi-Config" -DREMOE_BUILD_CLIENT=ON` 显式启用。

直接启动 `remoe_client.exe` 会显示 Windows 登录窗口。输入与网页相同的 HTTPS 服务 origin（例如
`https://signal.example.com`），点击“使用 passkey 登录”后，程序会打开系统默认浏览器。浏览器使用
现有 passkey 账号批准原生 Client；程序通过 HTTPS 轮询一次性设备授权结果，不读取浏览器 Cookie，
也不会接触 passkey 私钥。登录完成后可直接从“我的电脑”列表选择在线 Host，并设置 FPS、码率和缩放。
点击连接会保留启动器，在它前方新建一个最大化播放窗口；关闭播放窗口只断开当前会话，随后可以
回到启动器重新选择 Host。播放窗口使用单帧 DXGI waitable swap chain；显示队列忙时继续完整解码
依赖帧，但跳过已被后续画面取代的合成与 Present，避免垂直同步反向阻塞解码队列。默认视频传输与
浏览器低延迟路径一致，使用无序、零重传的 `remoe-video` DataChannel；分片缺失或帧号跳变后会
立即丢弃受影响的帧并通过控制通道请求新关键帧。

若出现频繁停顿或画面恢复慢，可在连接前勾选 **弱网模式**，或在命令行加
`--video-mode weak-network`。账号连接和 IP 直连都支持。该模式使用 RTP 和 CBR，
`--video-codec auto|av1|h265|h264|legacy` 选择编码偏好或恢复原版 AV1。
`--bitrate` 设置编码目标上限，不能同时指定 `--quality`。AV1 两端可另外协商纠错与动态分辨率，
无需升级信令服务。网络不稳时画面可能变模糊，恢复清晰度也需要时间。
详见[弱网模式的实测结果与已知限制](docs/windows-client-weak-network.md)。

启动器的 **接收声音** 和 **允许单文件收发** 分别控制本次连接，默认不勾选；不影响文本剪贴板。
声音须主机支持 Opus，文件收发须对端支持单文件协议。直接通过命令行提供连接地址时保留原行为。

原生 Client 获得的长期 refresh token 使用当前 Windows 用户的 DPAPI 加密，保存在
`%LOCALAPPDATA%\remoe\client-identity.bin`。短期 access token 只保存在内存；点击“退出登录”会撤销
服务器会话并删除本地凭据。服务器仍会在用户点击连接后生成一次短期 invite，但它只作为内部 WebRTC
bootstrap 参数传递，不再要求用户查看、复制或输入 URL。

### 临时邀请兼容模式

原生 client 暂时继续支持匿名邀请 URL，用于兼容和诊断。Host 需显式添加 `--legacy-invite`，然后把
它打印的 URL 交给 client；两端都不需要 `--host` 或 `--port`：

```powershell
.\build-local\Release\remoe_host.exe `
  --signal-url "wss://signal.example.com/signal" --legacy-invite

.\build-local\Release\remoe_client.exe `
  --signal-url "wss://signal.example.com/signal#V1StGXR8_Z5jdHi6B-myT" `
  --fps 60 --bitrate 20 --scale 75
```

兼容模式需要显式传入 `--signal-url`；正常的窗体登录不需要该参数。客户端没有可用的解码器时会报错。
客户端窗口获得焦点后，窗口内的鼠标和键盘操作会发送给 host；
窗口失焦、关闭或连接断开时会释放仍按下的远端按键和鼠标按钮。关闭播放窗口即可断开连接。

账号管理 Host 默认不再打印邀请 URL。网页中的
“使用临时邀请 URL”折叠入口也只用于兼容测试。错误或过期邀请会立即返回
`Invite not found or expired`。

WebSocket 信令模式会从信令 URL 自动派生同域名的 `stun:<host>:3478` ICE server，不需要额外参数。
STUN 只生成服务器反射地址，不启用 TURN relay；生成 `srflx` candidate 时 host/client 会打印确认信息。

窗口标题每秒更新一次实际 AV1 payload 码率和应用层 WebRTC 接收速度。前者以 Mbps 显示，后者以
MB/s 显示，不包含 UDP/IP 和链路层包头。

网络接收和 视频解码在独立线程运行，中间使用约两秒、8–64 MB 的有界队列吸收短暂的 GPU
解码或 VSync 停顿。若客户端持续跟不上，接收线程会清除旧 GOP，并请求 host 立即生成关键帧，
随后重建解码器恢复到最新画面。正常播放使用无限 GOP，
不会因固定间隔关键帧在低码率下产生周期性的画质波动。

`--fps` 可选范围为 1–240；默认使用 `--bitrate` 指定 CBR 码率，单位 Mbps，可选范围为 1–1000。
也可以通过 `--quality 1–51` 选择固定质量模式，数值越小质量越高，默认测试值为 28；固定质量模式
不设置目标码率，Intel oneVPL 使用 ICQ，NVIDIA NVENC 使用 CONSTQP。
`--scale` 是 host 编码分辨率相对被捕获显示器的百分比，可选范围为 10–100，默认 100。例如源画面
为 2560×1440 时，`--scale 75` 会请求 1920×1080。最终宽高会向下对齐到偶数，并由
`StreamHeader` 回传。缩放在 host 的 D3D11 GPU 视频处理器中完成，不回读 CPU。

## Android 指针与浮动工具栏

首页或会话菜单都能打开以下设置，改动保存在本机。

- **手势与画面**：开启“显示虚拟鼠标光标”时默认跟手。启用“虚拟光标空闲时跟随主机光标”后，
  操作中仍优先跟手，结束约 200 ms 后恢复跟随。关闭虚拟光标时只显示主机上报的位置或画面自带的光标，
  不显示本地触摸预览。位置上报不包含 Windows 指针主题或形状。
- **工具栏设置**：选择竖向图标、横向图标（菜单在左）或原工具栏（文字）。图标模式可分别调节
  文字和按钮的显示时间，也可以一直显示。触摸远程画面会提前收回计时文字，不会收起整排按钮。
  可调按钮大小、文字区宽度和栏长；长按拖动或在设置中使用上下按钮调整顺序。

## WebRTC 传输协议 v12

本版统一使用 v12。Windows 主机、Windows 客户端、Android 和 Web 需配套升级；不将任一种 v11 会话解释为 v12。

仓库中的 `web-client/` 是 Chromium 优先的浏览器客户端。它使用 passkey 账号设备列表、STUN-only ICE、
WebCodecs、标准 H.264/AV1 VideoTrack 和 protocol v12；可靠有序的 `remoe-control` DataChannel
发送键鼠 `InputEvent` 与 UTF-8 文本剪贴板，无序零重传的 `remoe-video` DataChannel 直接把编码帧
交给 `VideoDecoder`。这条 Web 专用路径绕过 Chromium 标准 VideoTrack 的播放抖动缓冲。性能面板
通过 `ClockSyncRequest/Response` 和 Host 捕获时间戳计算端到端延迟。解码完成的画面采用
latest-frame-wins 呈现：同一浏览器刷新周期只绘制最新帧，并立即释放被替换的 `VideoFrame`。
画面自动占满网页；自由模式使用绝对坐标直接控制桌面，工具栏“接管键鼠”通过 Pointer Lock、
Keyboard Lock 和相对鼠标位移控制 FPS 游戏。单独按 `Esc` 会发送给 Host，按 `Ctrl+Alt+Shift`
释放本地键鼠。生产部署与
使用方法见 `docs/signaling-server-deployment.md`。

网页使用 Vite、Vue 3 和 TypeScript 构建。开发与生产构建命令：

```bash
cd web-client
npm ci
npm test
npm run build
```

生产文件输出到 `web-client/dist/`；该目录不提交 Git。

所有整数都是 **little-endian**，结构紧密排列（无 padding）。WSS 只交换 SDP/ICE bootstrap 帧；
PeerConnection 建立后不再依赖信令服务器传输业务数据。可靠有序的 `remoe-control` DataChannel
依次承载 `ClientConfig`、`StreamHeader`、`StreamReady`、`InputEvent`、`CursorState` 和
`ClipboardHeader + text`。
Android 和 Windows 弱网模式使用 RTP/SRTP VideoTrack。Web 和 Windows 默认模式声明 flags bit 2，
使用 `remoe-video` DataChannel 分片。Web 用 WebCodecs 解码，Windows 使用本机可用的视频解码器。

以下会话级 SDP 属性分别协商，只有双方认可同一版本才使用。缺少或冲突的属性不启用对应扩展，不修改 v12 结构：
- `x-remoe-text-edits:1`（输入镜像）、`x-remoe-clipboard-history:1`（电脑历史）、`x-remoe-displays:1`（会话屏幕）。
- `x-remoe-file-clipboard:1` 供 Android 在用户允许后识别 FCLP，再设置原有 bit 5；不改变原有 Windows/网页标志用法。
- `x-remoe-weak-network:1` 和 `x-remoe-adaptive-resolution:1` 是独立可选的 CBR 策略，后者仅用于 AV1。
这些扩展不以 `x-remoe-stream-status:12` 为前提。

标准 VideoTrack 在 RTP 发送链末端使用有界漏桶 pacer。CBR 从 client 请求值开始，并把它作为上限；发送节奏
默认是工作码率的 2 倍、每 2 ms 一批，首批 RTP 立即发送，批量大小随码率和间隔计算。host 根据 RTCP
Receiver Report、NACK、连接 RTT、发送队列延迟和本机调度迟滞调节码率。持续拥塞时还会降低采集帧率，
网络稳定后先恢复帧率再升码率。调度不稳时发送间隔可放宽为
3/5 ms；高码率始终保持 2 ms，避免较长间隔形成大 UDP 突发。队列中最老数据实际等待达到 100 ms
时跳过尚未编码的新帧，极端溢出时整批丢弃，因此不会无限积压旧画面。
NVENC、oneVPL 和 x264 均有运行时更新 CBR 的路径。驱动拒绝热调时回退到限制采集帧率。固定质量模式不改变编码质量，仍使用 2 倍、2 ms
的平滑 pacer，但不参与 CBR 自适应；单个大帧即使超过名义队列容量也会完整接纳，发送完成前跳过
后续采集，避免丢帧触发 PLI/IDR 循环。

### ClientConfig（36 bytes）

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `RMCF` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `36` |
| 8 | u32 | fps_num | client 请求的帧率分子 |
| 12 | u32 | fps_den | 帧率分母，当前必须为 1 |
| 16 | u32 | bitrate_bps | 网络媒体上限；CBR 时由 host 在该上限内动态选择工作码率 |
| 20 | u32 | scale_percent | client 请求的编码分辨率百分比，10–100 |
| 24 | u32 | flags | bit 0 文本剪贴板；1 码率状态；2 低延迟视频；3 光标；4 显示模式；5 编码协商。协商 v12 后：6 提交文本；7 FCLP；8 桌面几何；9 弱网；10 动态分辨率 |
| 28 | u32 | rate_control | 0=CBR；1=固定质量 |
| 32 | u32 | quality | 固定质量为 1–51（小=高质量）；CBR 为 0 |

### StreamHeader（44 bytes）

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `RMOE` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `44` |
| 8 | u32 | codec | `AV01`、`H264` 或经协商的 `H265` |
| 12 | u32 | width | 初始编码宽度 |
| 16 | u32 | height | 初始编码高度 |
| 20 | u32 | fps_num | 帧率分子 |
| 24 | u32 | fps_den | 帧率分母，当前为 1 |
| 28 | u32 | bitrate_bps | 回显 client 请求的网络媒体上限 |
| 32 | u32 | codec_profile | AV1 与 H.265 为 0；H.264 为 `profile_idc << 16 | constraints << 8 | level_idc` |
| 36 | u32 | rate_control | 0=CBR；1=固定质量 |
| 40 | u32 | quality | 固定质量值；CBR 为 0 |

### StreamReady（8 bytes）

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `SRDY` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `8` |

client 完成解码队列和窗口初始化后发送此消息；host 收到后才开始发送视频。

### StreamStatus（20 或 24 bytes，可选）

Web 和 Windows 弱网客户端通过 `ClientConfig.flags` bit 1 声明支持。Host 在 `StreamHeader` 后
发送初始状态，并在实际编码目标改变时更新。驱动拒绝热调时，目标值可能保持不变，
此时应结合 Host 日志中的 `capture cap` 判断采集帧率限制。客户端接收吞吐需单独测量。

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `RMST` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `20`；协商 `x-remoe-stream-status:12` 时为 `24` |
| 8 | u32 | media_bitrate_bps | Host 当前编码目标；固定质量为 0 |
| 12 | u64 | pacing_bitrate_bps | Host 当前 RTP pacing 速率 |
| 20 | u32 | encode_time_us | 仅 24 字节格式；0 表示没有样本 |

### CursorState（24 bytes，可选）

Android 和 Web 通过 `ClientConfig.flags` bit 3 声明支持后，Host 在系统光标位置或可见状态变化时发送。
坐标以当前捕获输出归一化到 0–65535；网页在接管键鼠时据此绘制硬件光标，不再累计浏览器相对位移。
GDI Host 对支持该消息的 client 停止把光标合成进视频，避免 Pointer Lock 的透明光标与网页叠加层冲突；
未声明支持的原生 client 仍由 GDI 直接合成光标。

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `CURS` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `24` |
| 8 | u32 | flags | bit 0 = Windows 当前显示光标；bit 1 = 捕获器会把可见光标合成进视频；bit 2 = 光标位于捕获输出内 |
| 12 | u32 | x | 横向归一化坐标，0–65535 |
| 16 | u32 | y | 纵向归一化坐标，0–65535 |
| 20 | u32 | sequence | Host 发送序号 |

### ClockSyncRequest / ClockSyncResponse

原生 client 在开始播放前发送多次时钟同步请求，并在播放期间定期重采样。Host 使用与视频帧
`timestamp_us` 相同的单调时钟基准返回接收和发送时间。Client 采用 NTP 四时间戳算法，在最近 8 个
样本的滑动窗口中选择最低 RTT
样本估算时钟偏移；标题栏的 `Age` 表示从 Host 帧时间戳到实际提交显示的估算年龄。该估算不依赖
系统墙上时钟，但上下行路径固有的不对称仍可能带来约为路径时延差一半的误差。

`ClockSyncRequest` 为 24 bytes：`CCLK` magic、version、header size、sequence、reserved，以及
`client_send_us`。`ClockSyncResponse` 为 40 bytes，在回显 sequence 和 `client_send_us` 后追加
`host_receive_us` 与 `host_send_us`。

### 标准 VideoTrack

VideoTrack 的 codec 通过 SDP 协商。H.264 Host 向 RTP packetizer 提交 Annex-B access unit，IDR 携带
SPS/PPS；AV1 Host 提交不带 IVF 容器的 temporal unit。视频包格式遵循对应 RTP payload 规范，不再定义
Remoe 私有的 `VideoChunkHeader`。接收端通过 RTCP PLI 请求关键帧，丢包恢复由 RTCP/NACK 和解码队列
共同处理。

Windows 弱网客户端和 AV1 Host 通过 SDP 属性 `x-remoe-repair:1` 协商可选扩展。
双方确认后，客户端建立无序、零重传的 `remoe-repair-v1` DataChannel。
Host 按需发送 XOR 校验包，客户端反向发送交付速率和延迟过载信号。
分辨率切换由新关键帧中的 AV1 序列头指示。未协商时保留标准 RTP 恢复路径和初始分辨率。
这些扩展沿用协议 v12。

Web 和 Windows 默认模式额外创建无序、零重传的 `remoe-video` DataChannel，并以 flags bit 2
请求低延迟模式。Host 将编码帧通过下列分片交给客户端重组和解码。

### VideoChunkHeader（36 bytes + encoded payload，低延迟模式）

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `VCHK` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `36` |
| 8 | u32 | flags | bit 0 = key frame |
| 12 | u64 | frame_number | 递增帧号 |
| 20 | u64 | timestamp_us | Host 捕获时间戳 |
| 28 | u32 | frame_size | 完整编码帧长度 |
| 32 | u32 | chunk_offset | 当前分片偏移；payload 最大 16 KiB |

### InputEvent（24 bytes）

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `INPT` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `24` |
| 8 | u16 | type | 1=绝对移动；2–6=左/右/中/X1/X2；7/8=垂直/水平滚轮；9=键盘；10=请求关键帧；11=相对移动；12=请求刷新 Host 光标状态 |
| 10 | u16 | flags | bit 0=释放；bit 1=扩展扫描码 |
| 12 | i32 | value1 | 绝对 X（0–65535）、相对 X（-32768–32767）、滚轮 delta 或 Windows 扫描码 |
| 16 | i32 | value2 | 绝对 Y（0–65535）或相对 Y（-32768–32767），其余类型为 0 |
| 20 | u32 | sequence | client 递增事件编号 |

### TextInputHeader（16 bytes + UTF-8 text，可选）

Android 使用原有 `RTXT` 编辑消息，支持插入、替换与纯退格，不请求 bit 6。下表为主机保留的
可选 `TEXT` 消息格式，仅用于明确协商该能力的客户端。Host 使用
`KEYEVENTF_UNICODE` 注入 UTF-16（包括 Emoji 代理对），不修改剪贴板。换行和制表符分别映射为
Enter / Tab，CRLF 只产生一次 Enter。外接键盘和功能键继续使用 scan code `InputEvent`。

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `TEXT` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `16` |
| 8 | u32 | payload_size | 随后的 UTF-8 文本字节数，最大 4096 |
| 12 | u32 | sequence | client 递增文本消息编号 |

长文本按 UTF-8 字符边界分片；单次输入最多 1 MiB。Host 在注入前检查完整消息、UTF-8 和 NUL。
该扩展需要同步更新 Android APK 与 Host；旧 Host 会拒绝新的 bit 4，旧 Web/Windows client
仍可连接更新后的 Host。

### ClipboardHeader（16 bytes + UTF-8 text）

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `CLIP` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `16` |
| 8 | u32 | payload_size | 随后的 UTF-8 文本字节数，最大 1 MiB |
| 12 | u32 | sequence | 发送方递增消息编号 |

剪贴板消息可双向发送，只承载纯文本且通过可靠有序的端到端 DataChannel，不经过信令服务器。
Windows 原生 client 会自动同步双方剪贴板。网页收到远程文本后会尝试写入浏览器剪贴板；如果浏览器
要求用户手势，工具栏的“接收剪贴板”会亮起，点击即可完成。工具栏的“发送剪贴板”用于把浏览器
本地剪贴板发送到 Host。

### WebRtcSignalHeader（20 bytes，仅连接初始化阶段）

| 偏移 | 类型 | 字段 | 值/说明 |
|---:|---|---|---|
| 0 | u32 | magic | `WRMS` |
| 4 | u16 | version | `12` |
| 6 | u16 | header_size | `20` |
| 8 | u16 | type | 1=SDP；2=ICE candidate；3=DataChannel ready；4=完成确认 |
| 10 | u16 | reserved | 0 |
| 12 | u32 | value_size | 后续 value 长度 |
| 16 | u32 | metadata_size | value 后的 metadata 长度 |

type 1 的 value/metadata 分别是 SDP 和 `offer`/`answer`；type 2 分别是 candidate 和 `mid`；
type 3/4 不带 payload。双方完成确认后，WSS 不再参与业务数据传输。

自由模式鼠标坐标相对实际视频区域归一化，窗口宽高比不同产生的黑边不参与映射；拖动越过视频
边缘时坐标会夹到边缘。host 将坐标映射回被捕获的 DXGI output，因此也支持位于负坐标的副显示器。
接管模式直接发送有符号相对位移，不受桌面边缘约束，适用于 FPS 游戏视角。

client 连接后的第一张图像强制为 IDR/key frame，并携带所需 codec headers，因而 client 无需
连接建立前的码流状态。断线后 host 返回监听状态，支持后续 client 重连；同一时刻只服务一个 client。

## 当前限制与安全边界

- 网页账号使用 WebAuthn/passkey 与浏览器会话 Cookie；credential ID 长期保存在浏览器本地，用于兼容
  只能创建不可发现 WebAuthn 凭据的设备。Host 使用 DPAPI 保护的长期 bearer token。
  该简化模型信任服务器，登录 Cookie 或 Host token 被当前用户上下文中的恶意程序窃取时仍可能被冒用。
- 恢复码是约 130 bit 熵的单次 bearer secret，服务端只保存哈希；使用后会在新 passkey 注册成功的
  同一数据库事务中轮换。全部账号凭据丢失时可在 Host 本机重新配对，损失仅为原账号的 Host 列表。
- 自动配置 STUN，但有意禁用 TURN；对称 NAT、UDP 被封锁等无法直连的网络仍可能连接失败。
- Desktop Duplication API 不会自动把硬件鼠标指针合成到桌面纹理，当前画面可能不显示鼠标指针。
- GDI/x264 路径是 CPU 抓屏、缩放、色彩转换和编码，兼容性优先，性能与帧率取决于服务器 CPU；
  某些 RDP 会话、锁屏状态、受保护内容或显示驱动仍可能返回黑屏或静止画面。
- 普通用户和 `--admin` 模式不能捕获 UAC 安全桌面；LocalSystem 服务模式会在桌面切换后重建捕获。
  锁屏、显示模式切换和部分受保护内容仍可能返回黑屏或静止画面。
- `SendInput` 受 Windows UIPI 限制。控制高完整性应用时 host 通常也需要 `--admin`；即使提升权限，
  UAC 安全桌面也只有 LocalSystem 服务模式可以访问；`Ctrl+Alt+Del` 仍不能通过普通 `SendInput` 合成。
- 普通剪贴板同步为最多 1 MiB 的纯文本，不传输图片或富文本；[单文件](docs/file-clipboard.md)另行启用。网页读写剪贴板还受
  HTTPS、安全上下文、页面焦点和浏览器用户手势策略约束。
- client 可按百分比请求编码缩放，但当前不支持独立指定宽高；显示模式变化后仍需要重启 host。
- 自适应控制目前调整码率、发送间隔和关键帧，但尚不动态调整分辨率或帧率，也不等同于完整的
  WebRTC GCC/TWCC 拥塞控制。

## 源码结构

- `src/desktop_capture.*`：DXGI adapter/output 选择与 Desktop Duplication
- `src/windows_service.*`：LocalSystem 服务安装、活动会话 worker 与会话切换管理
- `src/gdi_capture.*`：GDI BitBlt 显示器抓取与鼠标指针合成
- `src/clipboard.*`：Windows UTF-16 剪贴板与 wire UTF-8 文本之间的转换和消息校验
- `src/main.cpp`：采集/编码循环、键鼠注入与重连逻辑
- `src/adaptive_stream_controller.*`：根据 RTCP、RTT 和发送队列调节 CBR 目标与采集帧率
- `src/adaptive_resolution.h`：分辨率升降档与客户端 AV1 序列头跟踪
- `src/weak_video.*`：视频包 XOR 纠错、延迟趋势估计和交付速率反馈
- `src/video_encoder.*`：硬件编码器抽象与 Intel oneVPL / NVIDIA NVENC 选择策略
- `src/vpl_encoder.cpp`：Intel oneVPL D3D11/NV12 硬件编码
- `src/nvenc_encoder.cpp`、`src/nvenc_api_loader.cpp`：NVENC AV1 回退与驱动 DLL 延迟加载
- `src/x264_encoder.*`：libyuv BGRA 缩放/转 I420 与 x264 Annex-B H.264 软件编码
- `src/host_identity.*`：Host 长期设备凭证的 Windows DPAPI 持久化
- `src/webrtc_transport.*`：无信令依赖的 WebRTC control DataChannel、VideoTrack 与 RTP/RTCP 处理
- `src/webrtc_tcp_bootstrap.*`：信令帧编解码与协商状态机（同时供 WSS adapter 和测试复用）
- `src/webrtc_websocket_signaling.*`：libdatachannel WebSocket/WSS 信令适配层
- `src/protocol.h`：host/client 共用的 wire protocol 定义
- `src/client_main.cpp`：Windows 客户端 DataChannel 和 RTP 视频帧接收、协议校验与播放线程
- `src/vpl_decoder.*`：Intel oneVPL AV1 D3D11 硬件解码
- `src/video_window.*`：D3D11 Video Processor、flip-model 窗口呈现与客户端输入采集

第三方 NVIDIA 示例封装源码直接从 SDK 路径参与构建，没有复制或修改 SDK 文件。

`signaling-server/` 是使用 SQLite 保存 passkey、网页登录和 Host 列表的 Node.js 服务，同时只转发
WebRTC SDP/ICE 二进制帧；`deploy/` 包含生产用 systemd、Caddy 和 coturn STUN-only 配置。信令与
STUN 服务不接触 DataChannel 或视频内容。完整服务器配置、更新和排障步骤见
[`docs/signaling-server-deployment.md`](docs/signaling-server-deployment.md)。

Android 原生客户端的架构、扫码绑定 Passkey、Digital Asset Links、WebRTC、输入、测试与分阶段
实施方案见 [`docs/android-client-design.md`](docs/android-client-design.md)。
# 全屏录制工具

运行 `build-recorder\Release\remoe_recorder.exe`，点击「开始录制」，完成后点击「停止并保存」。
默认录制主屏幕全屏，保留原生分辨率（奇数尺寸补齐为偶数），包含鼠标指针，无声音。
固定 **AV1 / 60 fps / 固定质量 30**，复用现有硬件编码器：Intel oneVPL ICQ 30，失败时回退 NVIDIA NVENC CQP 30。
静止桌面重复最近画面以保持 60 fps，每两秒插入关键帧。录制过程中隐藏录屏控制窗口的捕获内容。

- 快捷键：`Ctrl+Alt+R` 开始/停止；被占用时自动尝试 `Ctrl+Shift+F9`，以窗口提示为准。
- 保存到 Windows「视频」文件夹下的 `remoe 录屏`，按时间命名；关闭窗口会先停止并保存。
- 点击「打开保存文件夹」查看文件。每段视频附带 `.mp4.log`，记录编码器、质量、帧数与实际处理速度。
- 需要支持 AV1 编码的 Intel/NVIDIA GPU，以及 PATH 中或 exe 同目录的 `ffmpeg.exe`。FFmpeg 仅以 `-c:v copy` 封装 MP4，不重新编码。
- 录制先写同目录 `.ivf`，停止后封装 MP4，成功才清除临时文件；封装失败时保留 IVF 供恢复。保存阶段需留出两份视频的磁盘空间。
- 若机器负载导致编码持续低于 60 帧，实际录制时长可能长于视频时长；可通过日志中的 `processing_fps` 判断。

编译：`powershell -ExecutionPolicy Bypass -File .\build-recorder.ps1`。仅构建录制工具，不替换运行中的远程桌面服务。

定时录制验证（输出路径不能已存在）：
```powershell
.\build-recorder\Release\remoe_recorder.exe --record-seconds 8 G:\capture-test.mp4
ffprobe -v error -show_streams G:\capture-test.mp4
```
