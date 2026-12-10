# VGProMax 首窗退出诊断

发布时将 `Diagnose-VGProMax.cmd` 和 `Diagnose-VGProMax.ps1` 原名放在 ZIP 内 **与 `VGProMax.exe` 同一目录**，不要只复制 EXE。依赖 Windows 自带的 Windows PowerShell 5.1，不需要 SDK、管理员权限或联网。

1. 完整解压可信的发布包，双击 `Diagnose-VGProMax.cmd`，不要直接在 ZIP 里运行。脚本只启动旁边的 EXE 一次，不处理已打开的实例。
2. 保留黑色诊断窗口。如果产品窗口一直正常显示，请正常关闭这次打开的产品窗口；如果自己退出，请稍等。
3. 看到 `Send only:` 后，只回传该行指向的 `.txt`。也可在资源管理器地址栏输入 `%LOCALAPPDATA%\VGProMax\Diagnostics`，按时间查找本次文件。可先用记事本检查，传完可自行删除。

产品运行日志默认位于 `VGProMax.exe` 同级的 `log` 目录。如果该目录无法写入，产品日志会回退到 `%LOCALAPPDATA%\VGProMax\log`。诊断脚本生成的回传报告仍保存在 `%LOCALAPPDATA%\VGProMax\Diagnostics`。

报告包含时间、Windows 版本和位数、显卡和驱动、EXE 架构、部分核心文件缺项、启动结果或子进程退出码，以及能关联的应用错误摘要。不记录完整路径、环境表、事件正文或转储，不上传、不修改系统配置。退出码为零也不能证明首窗正常；没有事件可能是未生成、延迟或无权读取。

`VGPRO_STARTUP_LOG` 只传给本次启动的程序。若该版本写入阶段文件，仅合并前 64 行中的简短阶段标识（单个 ASCII 标识，可带 `stage=` 前缀），不复制任意 Qt/C++ 日志或历史文件。收尾时尝试删除临时 `.stage`；不需回传它。
