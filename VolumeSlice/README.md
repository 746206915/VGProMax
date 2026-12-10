# VolumeSlice 外部调用指南

`VolumeSlice.dll` 是 Windows x64 的独立切片 DLL。CPU 读取调用方的主机卷，可选 CUDA 后端读取调用方的 CUDA 设备卷；两者都同步输出二维 `UInt16` 或 `Float32`。输入支持 IEEE 754 `Float16`，采样时转换到 `Float32` 再插值。CPU-only 构建只需 MSVC x64 与 Windows SDK；CUDA 构建使用 CUDA Toolkit 13.5。两种构建都不依赖 Qt、FDKRecon 或 Vulkan SDK。

## 构建和普通链接

安装 Visual Studio 2026 的 C++ 桌面开发组件、`v145` x64 工具集及 Windows SDK。在 **x64 Native Tools Command Prompt for VS** 中进入仓库根目录，生成 `Release|x64`，再以 C11 编译示例并链接导入库。

```bat
msbuild VolumeSlice\VolumeSlice.vcxproj /p:Configuration=Release /p:Platform=x64
cl /nologo /TC /std:c11 /W4 /WX /I VolumeSlice\include /Fox64\Release\host_slice.obj /Fex64\Release\host_slice.exe VolumeSlice\examples\host_slice.c /link x64\Release\VolumeSlice.lib
x64\Release\host_slice.exe
```

默认输出 `x64\Release\VolumeSlice.dll` 和 `VolumeSlice.lib`。在 Visual Studio 中也可单独打开 `VolumeSlice.vcxproj` 并生成 `Release|x64` 或 `Debug|x64`，后者的默认输出目录为 `x64\Debug`。调用方必须使用配套的 `SliceApi.h`、`VolumeSlice.lib` 和 `VolumeSlice.dll` 重新编译、链接和部署。旧调用程序的二进制与当前 DLL 不兼容。部署时把配套的 `VolumeSlice.dll` 放在调用程序旁。 [SliceApi.h](include/SliceApi.h)

发现 CUDA Toolkit 的 MSBuild 规则时默认启用 CUDA；可用 `/p:SliceEnableCuda=true` 显式启用，或 `/p:SliceEnableCuda=false` 强制 CPU-only。仅构建默认方案的 CPU-only 变体时同时设置 `/p:ReconEnableCuda=false`，以禁用独立重建 DLL 的 CUDA 后端。

示例显式创建 CPU 句柄，输入 `3 × 2 × 2` 的非均匀体数据，体素间距为 `(2, 2, 1) mm`。它对偏移后的 XY 切面做两层平均，采样步距为 `2 mm`。一层采到原始数据，另一层在体外补零并计入平均。程序检查六个像素值和两处值为 `999` 的行填充，校验通过后打印 `6 9 12 / 16 24 30`。 [host_slice.c](examples/host_slice.c)

## 调用顺序与内存

1. 将描述结构体零初始化后设置所需字段。调用 `Slice_Create(backend, &info, &handle)` 时显式传入 `SLICE_BACKEND_CPU`、`SLICE_BACKEND_CUDA` 或 `SLICE_BACKEND_VULKAN`，并只填写 `info.source` 中对应的 `host`、`cuda` 或 `vulkan` 成员。CPU 输入填写 `host.data` 和 `host.byteLength`，体数据按本机字节序紧密存放，X 变化最快，随后是 Y、Z。DLL 借用这段主机内存，调用方须保持它可读且内容不变，直到 `Slice_Destroy`。为创建调用提供单独的句柄槽，创建失败时有效输出槽会置为 `NULL`。
2. `Slice_ExtractToHost` 同步返回。调用方提供输出地址、字节容量和行距，输出范围与输入体数据和描述结构体分开。输入 `byteLength` 和输出 `capacityBytes`、`rowPitchBytes` 均为 `uint64_t`。`rowPitchBytes = 0` 表示紧密排列，否则行距至少为 `rowBytes = width × 每像素字节数`。所需容量为 `(height - 1) × 有效行距 + rowBytes`。读取第 `row` 行时按有效行距做字节偏移。DLL 只写像素，保留行填充，返回错误时保留原输出。
3. 检查每次返回的 `SliceStatus`。`Slice_StatusString` 仅将传入的状态码转换为静态文本。串行使用同一切片句柄，结束时调用 `Slice_Destroy`，再由调用方释放自己的缓冲区。

## 切面坐标

`SliceRequest.plane` 选择未旋转时的世界坐标方向。

| `plane` | 列递增 | 行递增 |
| --- | --- | --- |
| `SLICE_PLANE_XY` | `+X` | `+Y` |
| `SLICE_PLANE_YZ` | `+Y` | `+Z` |
| `SLICE_PLANE_XZ` | `+X` | `−Z` |

`SliceCreateInfo.center` 是体素中心网格的中点。调用方通过 `axisX`、`axisY`、`axisZ` 提供右手正交单位轴，三个轴全为零时使用默认 XYZ。切面中心是体心加上 `centerOffsetX`、`centerOffsetY`、`centerOffsetZ` 在世界 XYZ 方向上的毫米偏移。`rotationXDeg`、`rotationYDeg`、`rotationZDeg` 以度为单位，绕偏移后的切面中心，按固定世界轴 X → Y → Z 依次右手旋转。旋转只改变切面的方向，偏移保持在世界坐标系中。

输入体的 `SliceCreateInfo.spacing` 可分别设置 XYZ 三个方向的体素间距。切片请求只有一个 `float spacing`，切面行、列和法线采样共用该毫米步距。体素间距的各分量和切片步距为零时均默认取 `1 mm`。`width`、`height` 和 `slabPixels` 为 `uint32_t`。

`slabPixels` 表示沿法线的采样层数。`0` 默认取一层，`1` 也只采切面中心所在的层，大于 `1` 时选择 `SLICE_SLAB_MEAN`、`SLICE_SLAB_MAXIMUM` 或 `SLICE_SLAB_MINIMUM`。奇数和偶数层都关于切面中心对称。奇数层包含中心层，偶数层最靠近中心的两层位于 `±spacing/2`。设层数为 `N`，首末采样层相距 `(N - 1) × spacing`。体外样本固定补 `0`，参与所选的厚层计算。

接入重建设备输出时，按格式显式填写 `SliceCreateInfo.scalarType`。IEEE `Float16` 对应 `SLICE_SCALAR_FLOAT16`，FP32 对应 `SLICE_SCALAR_FLOAT32`。裸数据指针只提供内存地址。调用方须依据重建结果的网格几何，在同一坐标系中填写尺寸、体素间距、体中心及三个轴向，再设置切面参数。

## 动态加载

动态加载时也须使用与编译所用头文件配套的 DLL。用 `LoadLibraryW` 打开 DLL 的绝对路径，再用 `GetProcAddress` 按名称读取所需入口。四个导出是 `Slice_Create`、`Slice_ExtractToHost`、`Slice_Destroy` 和 `Slice_StatusString`。为函数指针使用头文件对应的参数、返回类型和 `VOLUMESLICE_CALL`。销毁所有句柄并停止使用函数指针后，再调用 `FreeLibrary`。可用 `dumpbin /exports x64\Release\VolumeSlice.dll` 查看实际导出名称。

## CUDA 设备输入

CUDA 调用方填 `SliceCudaSource {devicePointer, byteLength, deviceOrdinal}`，只设置 `info.source.cuda` 并显式选 `SLICE_BACKEND_CUDA`。指针须来自可查询分配范围的原生线性设备内存（如 `cudaMalloc`），对齐、设备号及可读字节数必须与输入卷匹配。普通 Host、映射 Host、managed 内存均不支持。DLL 记录分配所属 CUDA context 并只借用地址；调用方须先完成写入，保活分配和 context 至 `Slice_Destroy`，不需把 FDK 句柄或 CUDA stream 交给切片 DLL。

CUDA 未编入或设备不可用时，创建返回 `SLICE_STATUS_BACKEND_UNAVAILABLE`；Vulkan 仍未实现。CPU 请求收到非空设备源会返回 `SLICE_STATUS_SOURCE_MISMATCH`。接口不提供后端查询、自动选择或内部回退。

若应用的策略允许替换后端，可在 `Slice_Create` 返回 `SLICE_STATUS_BACKEND_UNAVAILABLE` 后，使用已备好的匹配数据和资源另行调用 `Slice_Create`。例如应用已有主机体数据时，可以重新填写 `source.host` 并显式创建 CPU 句柄。调试时强制选定后端，应将失败报告给用户。仅有显存整卷时，保留该错误，避免为回退隐式回读整卷。此处描述的是调用方策略，Qt 桌面应用尚未接入这套后端回退流程。

CUDA 只下载最终二维切片，整卷不回到主存。应用可以把这张二维切片上传到另一块卡；显示与资源所有权均留在调用方。

GPU 原生输出 API 仍是历史评审提案，不是当前导出。 [GPU API 评审](docs/GPU_API_REVIEW.md)
