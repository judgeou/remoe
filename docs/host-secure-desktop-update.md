# Windows Host 0.1.3：锁屏 / PIN / 解锁连续性更新

## 0.1.3 解锁后连接连续性

用户已确认 0.1.2 能在锁屏输入正确 PIN，Windows 解锁成功，但当前连接会断开，手动重连可进入桌面。
旧日志未保留故障前记录，无法断言具体是哪条路径触发。本版针对源码中会结束 worker / 当前连接的恢复缺口加固：

- WTS 临时没有活动会话时给予 10 秒宽限；不同目标会话稳定 2 秒后才更换 worker。查询失败不立即结束健康 worker。
- 已建立会话中的采集 / 编码异常进入有界退避恢复，而不直接退出 worker。先销毁旧编码器，再重新枚举显示输出、重建 D3D11 设备和编码器。
- 保留原 WebRTC 连接、时间戳和视频帧编号，恢复后发送关键帧。最多允许连续 6 次媒体错误；成功采集并编码一帧后重置预算。
- 动态码率重配置抛异常时停止该会话的编码器热调并进入媒体恢复。新版 RTP + CBR 控制器仍可通过限制采集帧率应对拥塞。断线后的编码器 drain 失败不再终止整个 Host。
- 采集桌面变化时重建缩放资源；无效显示输出枚举会安全抛异常供重试，而不是继续使用空接口。
- worker 日志改为追加；broker 新增独立日志，记录 WTS 事件、worker PID / Session、停止原因及进程退出码。启动标题包含 UTC、PID 和单调时钟。
- worker 不再创建可见的空白控制台窗口；停止服务通过 broker 的事件通知完成，不需要关闭任何黑窗口。

保持原服务，直接用本包 Update-Host.cmd 以管理员身份更新。无需重配对，也不需要改客户端或信令服务。
请保留 ToDesk，连续做 2–3 次“连接 → 锁屏 → 输入 PIN → 回到桌面”，测试是否不再需要手动重新连接。
即使有几帧暂时停顿，也不应因此关闭控制通道；是否已经解决你的 NVIDIA 环境仍需实测，不能用自动测试代替。

若仍断开，提供下面两个日志的末尾（遮住配对码，不要发送 PIN）：

~~~powershell
Get-Content "$env:ProgramFiles\remoe\remoe_host.service.log" -Tail 150
Get-Content "$env:ProgramFiles\remoe\remoe_host.broker.log" -Tail 100
~~~

或使用本包 Get-HostStatus.ps1（加 -Broker 查看 broker；加 -Follow 持续跟踪）。
重点日志包括 Media capture/encode failure、Media rebuilt、Media frame recovered、Worker exited、Stable WTS target changed。
日志启动时若超过 8 MiB，会尽力轮转为同名 .previous；若读者占用导致不能轮转，会继续追加而非清空。
日志仍仅 SYSTEM / 管理员可读，不记录 PIN 或按键内容；请按需归档并管理磁盘占用。

边界：恢复仅处理 C++ 异常和可检测的 D3D11 设备丢失，不会捕获驱动导致的 native 进程崩溃或无限阻塞。
后者仍可能断开连接，但 broker 的退出码与保留下来的 worker 日志能提供证据。


## 0.1.2 输入权限修复

0.1.1 的输入线程虽能附着到 Winlogon，但只申请了采集所需的桌面权限，漏掉 DESKTOP_JOURNALPLAYBACK。
0.1.2 为输入代理单独申请该权限；采集线程仍保持原来的最小权限。这里只申请访问权，不安装 journaling hook，
也不修改 Windows 桌面 ACL、安全策略或关闭 UAC。
该权限遗漏与 [微软历史案例镜像](https://www.sysadmins.lv/retired-msft-blogs/alejacma/sendinput-doesnt-work-but-it-doesnt-return-an-error.aspx)
中描述的 SYSTEM 已附着 Winlogon、但 SendInput 无效的原因吻合。用户已确认 0.1.2 能在目标 Host 使用正确 PIN 解锁；0.1.3 继续处理解锁后的连接连续性。

从 0.1.1 更新无需卸载；照常以管理员运行本包 Update-Host.cmd，保留服务参数和身份。
日志现在区分 input/capture，输入代理在锁屏时应显示类似：

~~~text
Desktop worker [input] attached to Winlogon; access=0x000001A1; thread=...
~~~

如仍无法输入，收集包含 remote key/mouse injection rejected 或 remote text injection rejected 的行。
新版会记录 sent 数量、Win32 错误码、桌面名与线程号；不记录按键值、PIN 或文本内容。
Win32=0 不代表未被 Windows 阻止，仍需结合实际操作和桌面权限诊断。


## 更新范围

只更新 Windows Host；协议保持 v11，网页、Android 和信令服务不需要因此更新。
包含 AV1 主机 remoe_host.exe 和 H.264 兼容主机 remoe_host_x264.exe。沿用原来的类型；不要同时启动两种主机控制同一桌面。

新增：
- 输入与采集各有独立、不创建窗口或钩子的桌面线程，使用 OpenInputDesktop / SetThreadDesktop 跟踪当前输入桌面。
- DXGI 访问丢失后重建 Desktop Duplication；GDI 切换后重建 DC / 位图；恢复采集后发送关键帧。
- 桌面切换、访问丢失、断线和提前退出时清理按键；不可访问时丢弃输入，不等恢复后重放。
- 登录 / UAC 桌面不做剪贴板同步。PIN / 密码仍通过 Windows 正常验证，不保存、不记录输入内容。
- 服务兼容登录前 Connected 控制台会话，周期复查会话；修复原来读取已释放 WTS 会话内存的问题。
- 修复静态链接版本安装服务仍强制要求 datachannel.dll 的问题。
- 服务 worker 日志仅 SYSTEM 和管理员可读，方便获取配对码及排障。

## 更新前

必须使用 Windows 10/11 x64 和 LocalSystem 服务模式。仅双击 exe 或 --admin 不足以访问登录 / UAC 安全桌面。
AV1 需要支持 AV1 编码的 Intel / NVIDIA GPU 与对应驱动；不具备硬件条件时使用 X264 兼容版本。
沿用项目现有 MSVC 运行时要求。若提示 VCRUNTIME140 / MSVCP140 缺失，请安装微软 Visual C++ 2015–2022 x64 Redistributable。
更新包未进行代码签名。只使用可信来源的包；SHA256.json 用于检查解压后文件完整性，不替代发行者签名。

**更新会断开当前 remoe 连接。请先在本机操作，或保留 ToDesk 等独立备用通道。不要只靠即将更新的 remoe 完成更新。**
先关闭手动启动的旧 Host；脚本只管理所选服务，不会强杀其他进程。
完整解压更新包到单独目录，不要直接覆盖正在运行的安装目录。

## 已经安装了服务

管理员 PowerShell 在解压目录执行：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Update-Host.ps1
~~~

也可以右键 Update-Host.cmd → 以管理员身份运行。
脚本自动识别唯一已安装的 AV1 / X264 服务，保留它的全部启动参数和 SYSTEM 配对身份。
如果两种服务都存在，需要明确指定 -HostKind AV1 或 -HostKind X264；脚本不会自动停止另一种服务。
已安装服务更新时不要传 -SignalUrl，以免误改既有配置。
脚本先校验二进制哈希、备份旧程序和配置，再调用新版 --install-service，停止服务、复制程序并重新启动。
安装目录是 %ProgramFiles%\remoe；服务名分别为 remoe-host / remoe-host-x264。
备份目录会显示在终端；安装命令失败时脚本尝试自动回滚。服务运行并不等于设备已在线，仍须检查日志和远程连接。

只预览，不修改：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Update-Host.ps1 -PlanOnly
~~~

## 以前只是双击启动，没有安装服务

管理员 PowerShell：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Update-Host.ps1 -HostKind AV1 -SignalUrl "wss://你的信令域名/signal"
# 原来使用 H.264 兼容 Host 时，改为 -HostKind X264
~~~

不要把示例域名原样使用。也可直接运行 exe：

~~~powershell
.\remoe_host.exe --install-service --signal-url "wss://你的信令域名/signal"
# H.264 兼容版：
# .\remoe_host_x264.exe --install-service --signal-url "wss://你的信令域名/signal"
~~~

首次从用户模式迁移到 SYSTEM 服务模式时，**通常需要重新配对**。旧用户身份不会自动迁移到 SYSTEM。
在管理员 PowerShell 查看日志中的 Pairing code，在现有网页账号中输入新配对码：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Get-HostStatus.ps1
# X264：添加 -HostKind X264
# 持续查看：添加 -Follow，Ctrl+C 停止查看，不会停止服务
~~~

日志路径分别为 %ProgramFiles%\remoe\remoe_host.service.log / remoe_host_x264.service.log。
0.1.3 起 worker 日志追加保留，另有 broker 日志和启动时尽力轮转；含短时有效配对码，不要公开完整日志。不会记录 PIN、密码、文本或键鼠事件内容。
更新现有 SYSTEM 服务会保留原来的 DPAPI 身份；除非身份丢失，否则不需要再次配对。

## 目标 Host 必须完成的验收

本次没有主动锁定开发机器，也没有使用真实 PIN / 密码测试。以下项目必须在保留备用通道的目标 Host 上验收，不能把自动测试通过等同于这些项目通过：

1. 解锁状态连接：画面正常，键鼠、文字输入正常；确认日志显示 Service worker running as LocalSystem。
2. 在 Host 本机按 Win+L。远端应切换到锁屏画面；点击或按 Enter 进入 PIN 页面。
3. 通过远端键盘输入正确 PIN 并确认，回到桌面。若手机输入法 Unicode 被特定凭据提供程序拒绝，请测试数字扫描码键或外接键盘；不要用剪贴板粘贴 PIN。
4. 按住一个修饰键时锁屏，再解锁，确认没有粘住 Ctrl/Alt/Shift；断线重连后也应正常。
5. 触发正常 UAC 提示，确认能看到并点击；退出 UAC 后画面恢复。
6. 已经锁屏时断开客户端，再重新连接，确认可以重新看到 PIN 页面。
7. 保留本地恢复方式后重启 Host，确认服务为“自动”（非延迟启动）。本机先不要登录，待 Windows 和网络就绪后，从手机连接并验证登录画面及输入。BitLocker 启动前 PIN 不属于 Windows 桌面，不支持。
8. 如需注销 / 切换用户，测试新会话建立后客户端重连。跨 Session 切换会重启 worker，因此会中断当前连接，不保证无缝切换。

如果仍黑屏或无法输入，先确认连的是新版 SYSTEM 服务设备而不是旧用户进程，再收集日志中 Desktop worker attached to Default / Winlogon、Win32 错误码及显卡驱动信息。
登录 / UAC 桌面的确切名字由 Windows 决定，不能只凭名字判定成功；以实际画面和输入验收为准。

## 已知边界与本地验证结果

- Release 构建成功，11/11 CTest 通过，包括无控制台进程跨重启日志追加、真实 DXGI 采集设备连续两次重建、WTS 会话防抖 / 媒体恢复策略，以及真实 Windows 私有桌面的附着 / 切换、拒绝访问、恢复、清理、并发串行化与异常传播。测试不切换用户可见桌面、不锁屏、不注入真实按键。
- H.264 的 GDI 采集、编码首帧与运行时码率调整冒烟检查通过。
- AV1 的 Intel oneVPL 2.16 路径已完成采集和编码首帧，但完整 --check-encoder 在后续 MFXVideoENCODE_Reset(adaptive bitrate) 返回 -14，检查未通过。本次未修改该码率重配置实现。该驱动环境下优先使用客户端固定质量模式，或 H.264 兼容 Host；不要把 AV1 全链路列为已验收。目标 Host 需单独验证其 GPU / 驱动。
- Ctrl+Alt+Del 是安全注意序列，本版仍未实现远程 SAS。企业策略强制要求该序列时，需要本地处理；不会为此修改 Windows 安全策略。
- 不支持睡眠 / 休眠 / 关机期间连接，也不支持启动前 BitLocker 或 BIOS 画面。
- 无显示输出、特殊 RDP / 受保护内容或显卡驱动限制仍可能造成黑屏；本次不增加虚拟显示驱动。
- 未实现运行中分辨率 / GPU 设备移除的完整重协商，改变显示模式后可能需要重启服务并重连。
- 完整 Windows 服务安装 / 自动回滚及真实锁屏、UAC、重启登录前场景未在开发机上执行；脚本只做了语法、计划模式及静态检查。

## 回滚与卸载

管理员 PowerShell 在解压目录执行，目录替换为更新时打印的备份位置：

~~~powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Rollback-Host.ps1 -BackupDirectory "C:\Program Files\remoe\backups\实际备份目录"
~~~

回滚使用备份的旧 Host 安装程序和原启动参数；不会删除配对身份。老版本自己的依赖缺失或安装缺陷仍可能使回滚失败，必须保留备用通道。
首次安装无旧版本可回滚，可卸载服务：

~~~powershell
.\remoe_host.exe --uninstall-service
# X264 用 remoe_host_x264.exe --uninstall-service
~~~

卸载不会自动删除身份文件或安装目录。

## 源码和分发

本次对应源码在本项目工作区，包含 src/input_desktop_thread.h、两种采集实现、服务实现、测试及 tools/host-update 脚本；可用 build.cmd Release 重建。
X264 二进制静态链接 GPL x264；仅作为同一项目使用者的兼容构建提供。对外再分发时必须同时履行 GPL 的完整对应源码、许可证及组合代码兼容性要求，不能只转发二进制更新包。
