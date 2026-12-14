# VGProMax

VGProMax 是面向 Windows x64 的影像重建与 MPR 工作站。桌面界面使用 Qt Widgets，视口使用 Vulkan；重建由独立的 C++ DLL `FDKRecon` 提供。应用使用 Visual Studio/MSBuild；外部 libtiff 使用 CMake 构建。

VGProMax 原创项目代码采用 MIT License，见 [LICENSE](LICENSE)。Qt、Font Awesome 和构建时获取的 libtiff、nlohmann/json 等第三方组件按各自许可条款使用。随应用分发 Qt 运行库时，应一并提供适用的 Qt 许可证、来源信息和 LGPL 所要求的对应源码及可替换库的方式。Qt 官方许可说明见 [Qt 开源许可证义务](https://www.qt.io/licensing/open-source-lgpl-obligations)。

应用运行时和用户偏好配置统一保存为 JSON，写入 Qt 的应用配置目录并采用原子替换。图像、模型权重和显式导出的业务数据继续使用各自定义的数据格式。

体数据导入支持 UInt8、Int8、UInt16、Int16、Float16 和 Float32。32 位整数 UInt32/Int32 不支持导入，32 位数据仅接受 Float32。该限制同时适用于 RAW 和 TIFF。

```text
VGProMax/
├── VGProMax.slnx               # Visual Studio 解决方案
├── VGProMax.props              # 公共 C++ 编译设置和输出目录
├── Tiff.props                  # 外部 libtiff 和 JSON 依赖路径
├── FDKRecon/                   # 重建 DLL
├── IterativeRecon/             # CUDA 迭代重建 DLL
├── VolumeSlice/                # CPU、CUDA 和 Vulkan Compute 切片 DLL
├── AutoSliceLocator/           # 可选自动定位切片算法 DLL
├── scripts/                    # 依赖、Qt运行库、源码快照、发布与模块边界脚本
├── VGProMax/                   # Qt 桌面应用
│   ├── app/                    # 应用入口和运行时会话
│   ├── imaging/                # 影像导入与体数据
│   ├── mpr/                    # MPR 状态和切片逻辑
│   ├── recon/                  # 重建任务
│   └── ui/                     # 按界面职责组织的组件
│       ├── main/               # 主窗装配
│       ├── import/             # 导入对话框和拖放
│       ├── reconstruction/     # 重建面板、控制器和 ROI
│       ├── calibration/        # 几何标定页面
│       ├── mpr/                # MPR 视图和着色器
│       ├── volume3d/           # 3D 视图和 CUDA 互操作
│       └── widgets/            # 直方图、灰度和通用控件
└── x64/                        # 生成的构建输出
```

## 构建

以下工具和系统 SDK 需要预先安装，不由依赖脚本下载：

- 安装 Visual Studio 2026（18.x）的 C++ 桌面开发组件、`v145` x64 工具集、Windows SDK，以及 CUDA Toolkit 13.5 的 Visual Studio 集成。
- 安装 Qt 6.12.1 MSVC x64 和 Visual Studio 的 Qt VS Tools 扩展。统一构建入口会自动查找 Qt 安装和 Qt VS Tools；也可设置 `VGProMax_QtInstall`，或向脚本传入 `-QtInstall`。直接在 Visual Studio 中生成时，Qt VS Tools 需配置 Qt 6.12.1 MSVC x64 kit。参见 [Qt 官方包仓库](https://download.qt.io/online/qtsdkrepository/)。
- 安装 Vulkan SDK 并确认 `VULKAN_SDK` 指向其安装目录。即使运行时选择 CPU 重建，桌面应用仍使用 Vulkan 渲染。参见 [Khronos Vulkan 工具](https://www.vulkan.org/tools) 和 [LunarG Vulkan SDK 下载](https://vulkan.lunarg.com/sdk/home#windows)。
- 安装带 Visual Studio 集成文件的 CUDA Toolkit 13.5。项目没有禁用 CUDA 的构建配置。参见 [NVIDIA CUDA Toolkit 下载归档](https://developer.nvidia.com/cuda-toolkit-archive)。

### 准备外部依赖

依赖脚本只从官方上游获取 [libtiff v4.7.2](https://gitlab.com/libtiff/libtiff/-/tags/v4.7.2) 和 [nlohmann/json v3.12.0](https://github.com/nlohmann/json/releases/tag/v3.12.0)。脚本校验固定的 Git commit，不使用 vcpkg，也不把第三方源码或构建产物放入仓库。

默认缓存根目录为 `%LOCALAPPDATA%\VGProMax\external`；如需换位置，将 `VGProMax_DEPS` 设为仓库外的绝对路径。首次生成应用时，MSBuild 会自动从固定版本的官方上游拉取依赖，并在该缓存目录中编译 libtiff。脚本使用已安装的 Visual Studio、Git 和随 Visual Studio 提供的 CMake，不需要单独安装 Ninja。也可以在生成应用前手动准备依赖：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-ExternalDependencies.ps1 -Configuration Release
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-ExternalDependencies.ps1 -Configuration Debug
```

缓存根目录下的布局如下：

| 路径 | 用途 |
| --- | --- |
| `sources/libtiff/`、`sources/nlohmann-json/` | 两个配置共用的上游源码缓存 |
| `build/libtiff/x64/<配置>/` | libtiff 的 CMake 构建目录 |
| `install/libtiff/x64/<配置>/` | libtiff 安装目录，包含 `include/tiffio.h` 和静态库 `lib/tiff.lib` |

首次准备完成后，MSBuild 直接使用匹配配置的外部 libtiff 安装及 `sources/nlohmann-json/single_include`，不重新下载或编译依赖。已有符合该布局的依赖可直接复用；libtiff 需匹配 `v145`、x64 和 `/MT`。

默认构建支持无压缩、LZW 和 PackBits TIFF。Deflate（含 Adobe Deflate）在导入白名单中，但仅当所用 libtiff 编入了对应解码器时才可用；默认脚本未启用该解码器。

### 生成解决方案

准备好对应配置的依赖和 CUDA Toolkit 13.5 后，打开 `VGProMax.slnx`，选择 `Debug|x64` 或 `Release|x64` 并生成。也可在 Visual Studio 开发者命令提示符中运行：

```bat
msbuild VGProMax.slnx /m /p:Configuration=Release /p:Platform=x64
```

新设备可以直接运行统一入口。它会自动定位 Visual Studio、Qt VS Tools 和 Qt kit，确认 CUDA Toolkit 13.5 已安装后准备依赖、构建并启动应用。CUDA Toolkit 或 Visual Studio 集成缺失时入口会报错停止。使用 `-BuildOnly` 时跳过 Qt 运行库部署步骤，生成后退出且不启动应用：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-And-Run.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build-And-Run.ps1 -BuildOnly
```

Vulkan SDK 从环境变量 `VULKAN_SDK` 定位。路径不同的设备可以显式传入 `-QtInstall`、`-VulkanSdk`、`-CudaToolkitDir` 或 `-DependenciesRoot`。脚本会从固定版本的官方上游获取 nlohmann/json 和 libtiff，构建产物和依赖缓存不会写入 Git。后续直接在 Visual Studio 中生成应用项目也会自动检查并准备对应配置的依赖。

桌面应用的 `Debug|x64` 构建生成调试符号，并按 `QtBuildConfig=release` 使用 Qt 的 Release DLL。从命令行运行 Debug 版应用前，将 `QtInstall` 指定目录下的 `bin` 加入当前终端的 `PATH`。

### 重建体数据共享与显存回退

CUDA FDK 与迭代重建可将最终全分辨率输出直接写入 3D 视图创建的共享缓冲。共享缓冲在创建 FDK CUDA 工作区前分配；设备预算足够时位于设备本地显存，预算不足或分配失败时，应用尝试创建 CUDA 与 Vulkan 均可导入的系统内存缓冲。MPR 对设备缓冲直接使用 CUDA 指针，对系统内存缓冲直接借用 CPU 指针；3D shader 直接读取同一缓冲，不再另建整卷显示副本。FDK Float32 在显存中直接以共享体作为累加卷，仅受 CUDA 单次 launch 限制分 slab；系统内存回退使用有界 Float32 CUDA slab，完成每块后写回同一个共享结果。UInt16 使用按可用显存规划且小于全体深度的 Float32 运算 slab，再转换到共享 UInt16 结果。迭代 Float32 也直接使用共享体作为解算卷；迭代算法的归一化、修正等运算仍需额外 CUDA 工作区，迭代 UInt16 还需 Float32 解算卷再转换成共享 UInt16 结果。读写所有权用跨 API semaphore 交接。

系统内存路径要求当前 CUDA/Vulkan 适配器支持外部主机内存导入和 CUDA 主机内存映射；不满足时重建会报告无法创建共享输出，而不会悄悄退回全卷复制。Windows 的“共享 GPU 内存”仍以系统 RAM 为后备，GPU 访问它的吞吐和延迟通常远低于本地显存；这能避免显存压力导致的额外卷副本，但不能让主机内存拥有 VRAM 的性能。仅体素载荷的大小为：`1200³ UInt16` 约 `3.22 GiB`，`800³ Float32` 约 `1.91 GiB`；CUDA 重建工作区、投影数据和每张 MPR 输出仍会占用额外资源。

统一入口的默认 Release 和 Debug 构建均包含 CUDA 重建 DLL，并静态链接 CUDA 运行库。桌面应用通过 `Recon_CreateWithBackend` 请求 `Automatic`。该模式优先使用 CUDA，只有硬件盘点确认没有受支持的 CUDA 设备时才选择 CPU。Vulkan Compute 通过显式后端选择使用。

`IterativeRecon` 是独立 CUDA DLL，提供 SIRT、SART、OS-SART 和 CGLS，使用与 FDK 相同的 `ReconParam` 投影及几何约定。该模块使用 CUDA 后端。四种算法都在 GPU 上以 Float32 执行匹配的线积分前向投影和反投影，迭代结果单位为 mm⁻¹。通过 `IterReconOptions::algorithm` 选择算法，使用 `iterations` 设置迭代次数和 `relaxation` 设置更新松弛因子。OS-SART 另外使用 `subsetCount` 设置交错角度子集数。CGLS 要求 `relaxation=1`。结果可通过 `IterRecon_CopyOutput` 复制 Float32，或通过 `IterRecon_CopyOutputUInt16` 使用全局采样 P99.9 自动窗转换并复制 UInt16。

VGProMax 重建参数页可选择这四种迭代算法。迭代请求通过 `IterativeRecon.dll` 使用 CUDA，`Automatic` 对它表示尝试参数中的 CUDA 设备，不提供 CPU 或 Vulkan Compute 迭代回退。应用结果直接落入重建与 MPR/3D 共用的体数据缓冲。当前已完成参数面板离屏检查、DLL API 烟测与生产 `ReconTask` 任务层算法/取消烟测，完整重建参数 UI 到体数据安装及 MPR 显示的生产桌面端到端验收仍待进行。

### 启用 Vulkan Compute FDK

`ReconEnableVulkan` 默认关闭。安装 Vulkan SDK 并设置 `VULKAN_SDK` 后，可额外启用 Vulkan Compute FDK，CUDA 重建仍保持启用。

```bat
msbuild VGProMax.slnx /m /p:Configuration=Release /p:Platform=x64 /p:ReconEnableCuda=true /p:ReconEnableVulkan=true
```

启用 Vulkan Compute FDK 时，同时保留 CUDA 重建模块，产物输出到 `x64/cuda-vulkan/Release/`。

在重建参数的「调试」页，将「重建后端策略」设为「强制 Vulkan Compute」。主窗使用设备索引 `0`。DLL 调用方可通过 `deviceId` 指定 Vulkan 物理设备枚举索引。FDK 在 CPU 完成投影校正和 FFT 滤波，在独立 Vulkan 设备上执行反投影，按需读回结果。DLL 支持 Float32 和 UInt16 主机输出，桌面应用的 Vulkan 入口使用 Float32。设备或执行失败会返回错误。

### 导入体切片

应用先尝试 CUDA 切片，再在 CUDA 不可用时尝试 Vulkan Compute。Vulkan Compute 不可用或 GPU 切片显存不足时，应用用导入的原始主机卷执行 CPU 切片。安装 Vulkan SDK 并设置 `VULKAN_SDK` 后，`VolumeSlice` 默认启用 Vulkan 切片，独立于 `ReconEnableVulkan`。可通过 `/p:SliceEnableVulkan=false` 关闭。切片 CPU、CUDA 和 Vulkan 后端都使用 Float32 几何和补偿 Mean 累加；Vulkan 不要求设备支持 `shaderFloat64`。FP32 几何舍入可能让边界附近的样本跨过体数据范围，厚层归约在这些位置可能出现较大差异。 [VolumeSlice 调用指南](VolumeSlice/README.md)

生产解决方案和发布源码快照均只包含生产项目。本地任意层级的 `tests/` 目录由 Git 忽略。需要运行测试时，可从相应目录单独构建 `.vcxproj`，例如：

```bat
msbuild VGProMax/tests/mpr/MprCoreTests.vcxproj /m /p:Configuration=Release /p:Platform=x64
msbuild VGProMax/tests/raw/RawDataTests.vcxproj /m /p:Configuration=Release /p:Platform=x64
msbuild VGProMax/recon/tests/ReconSmokeTests.vcxproj /m /p:Configuration=Release /p:Platform=x64
msbuild IterativeRecon/tests/IterativeReconSmokeTests.vcxproj /m /p:Configuration=Release /p:Platform=x64
```

生成的可执行文件位于 `x64/Release/`。以 `*Tests.exe` 命名的程序可直接运行；`RawDataTests` 需要 `QtInstall\bin` 中的 Qt DLL，`ReconSmokeTests` 需要同目录下的 `FDKRecon.dll`。运行各功能目录提供的 PowerShell 脚本，可按需编译生产源码小样并开启 Vulkan、桌面交互或应用边界检查，例如 `VGProMax/tests/appprojection/Test-AppProjectionInput.ps1`、`VGProMax/tests/volume3d/Test-Volume3DCanvas.ps1` 和 `VGProMax/tests/filedrop/Test-FileDrop.ps1`。Qt 与 Vulkan 桌面测试应在 Visual Studio x64 Developer PowerShell 中运行。

### Qt Vulkan 呈现修复运行库

Qt 6.12.1 `QVulkanWindow` 呈现同步补丁保存在 `scripts/patches/qtbase-6.12.1-qvulkanwindow-present.patch`。在 Visual Studio 2026 x64 Developer PowerShell 中执行下列命令，可将 QtBase 固定版本补丁应用到仓库外的新源码目录，并构建专用 QtGui DLL 和 Windows 平台插件：

```powershell
.\scripts\Build-QtPresentRuntime.ps1 -OutputDirectory "$env:LOCALAPPDATA\VGProMax\validation\qt-6.12.1-present"
```

构建脚本校验 QtBase 标签解析出的固定提交和补丁可应用状态。输出的 runtime 目录含 DLL、校验清单以及版本化补丁的来源信息。将 `-QtPresentRuntime <runtime目录>` 传给现有的 `New-WindowsQaRelease.ps1` 参数可发布候选包，windeployqt 部署完成后脚本会验证并覆盖 QtGui 与平台插件，同时把 DLL 来源和 SHA-256 写入运行库来源清单。QtBase 按 [Qt 官方许可说明](https://www.qt.io/licensing/open-source-lgpl-obligations) 分发，QA 包须保留相应许可证文本和源码获取信息。

隔离 Release 构建也可传入 `/p:VGProMaxQtPresentRuntime=<runtime目录>`，让 `VGProMax.vcxproj` 的 Qt 部署目标自动校验并复制候选 DLL。未指定该属性时，构建仍部署所选 Qt kit 的原始运行库。候选构建应使用独立输出目录，不覆盖默认 Release。已验证的部署接线 QA 包及运行库来源见 [项目计划](PROJECT_PLAN.md)。

## 重建模块调用

调用工程可引用 `FDKRecon/FDKRecon.vcxproj`，并将 `FDKRecon/include` 加入头文件搜索路径。项目引用负责构建依赖和导入库链接，调用方包含 `ReconApi.h` 即可使用 `Recon_*` 接口。调用方不要定义 `FDKRECON_EXPORTS`，该宏仅供 DLL 本身导出接口使用。部署时将对应配置的 `FDKRecon.dll` 放到调用程序所在目录。

FDK 短扫 Parker 冗余加权通过 `ReconOptions::enableParkerWeighting` 显式启用，默认关闭；参数页的复选框也只在选择 FDK 时可用。启用时按实际扇角计算逐帧、逐探测器列权重，要求扫描范围至少为 `180° + 2 × 最大扇角`，不足时创建重建句柄失败并返回原因。完整 360° 扫描不加权。滤波实现位于 `FDKRecon/core/filter`，外部通过 `ReconOptions::filterType` 和 `ReconFilterType` 枚举选择；当前支持 VG 内置 RTK/Kak-Slaney Ramp（默认）与 Hann Ram-Lak。Hann Ram-Lak 在 Ramp 频响上乘 Hann 窗，单位和 VG 内置 ramp 一致，CPU/CUDA/Vulkan 共用同一滤波器系数。两边反投影几何权重和整体尺度不同，即使滤波频响匹配，最终绝对值也可能相差；应通过同一体模验证，不能视为整卷数值等价。

迭代重建调用工程可引用 `IterativeRecon/IterativeRecon.vcxproj`，并将 `IterativeRecon/include` 与 `FDKRecon/include` 加入头文件路径。包含 `IterativeReconApi.h` 后，在 `ReconParam` 中提供 FDK 风格的输入几何。使用 `IterRecon_ProbeCuda` 检查设备后，以 `IterRecon_Create` 创建所选算法任务，通过 `IterRecon_Run` 执行重建，再按需调用 Float32 或 UInt16 复制接口。需要避免应用层整卷输出副本时，可在运行前用 `IterRecon_RequireSharedOutput` 绑定 CUDA 可访问的调用方缓冲；Float32 会直接在该缓冲中求解，UInt16 会按全局采样 P99.9 自动窗转换到绑定缓冲。`IterReconOptions` 默认使用 20 次迭代、松弛因子 1.0 和 4 个 OS-SART 子集。CUDA 设备由 `ReconParam::deviceId` 指定，CUDA 设备缺失或初始化失败时 API 返回相应错误，不会运行 CPU 计算。投影帧以最多八帧为一批流送到 GPU；迭代算法仍需要 CUDA 运算工作区。

独立切片 DLL 的接入方式见 [VolumeSlice 调用指南](VolumeSlice/README.md)。

`AutoSliceLocator` 是解决方案中的可选算法 DLL 项目，并依赖 `VolumeSlice`。当前 DLL 仅提供 API 版本和状态文本，自动定位算法尚未实现；VGProMax 应用尚未引用或加载该模块。
