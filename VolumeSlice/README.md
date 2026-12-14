# VolumeSlice 外部调用指南

`VolumeSlice.dll` 是 Windows x64 的独立切片 DLL。CPU 读取主机卷。可选的 CUDA 后端可以上传主机卷或读取已有的 CUDA 设备卷，Vulkan Compute 后端可以上传主机卷。三个后端均同步输出二维 `UInt16` 或 `Float32`。采样时先把体素转换为 `Float32`，再执行插值。构建需要 CUDA Toolkit 13.5 的 Visual Studio 集成规则。

## 构建和普通链接

安装 Visual Studio 2026 的 C++ 桌面开发组件、`v145` x64 工具集及 Windows SDK。在 **x64 Native Tools Command Prompt for VS** 中进入仓库根目录，生成 `Release|x64`，再以 C11 编译示例并链接导入库。

```bat
msbuild VolumeSlice\VolumeSlice.vcxproj /p:Configuration=Release /p:Platform=x64
cl /nologo /TC /std:c11 /W4 /WX /I VolumeSlice\include /Fox64\Release\host_slice.obj /Fex64\Release\host_slice.exe VolumeSlice\examples\host_slice.c /link x64\Release\VolumeSlice.lib
x64\Release\host_slice.exe
```

默认输出 `x64\Release\VolumeSlice.dll` 和 `VolumeSlice.lib`。在 Visual Studio 中也可单独打开 `VolumeSlice.vcxproj` 并生成 `Release|x64` 或 `Debug|x64`，后者的默认输出目录为 `x64\Debug`。调用方使用同一 ABI 版本的 `SliceApi.h`、`VolumeSlice.lib` 和 `VolumeSlice.dll`。部署时把配套的 DLL 放在调用程序旁。 [SliceApi.h](include/SliceApi.h)

- CUDA 使用 CUDA Toolkit 13.5。独立构建时省略 `/p:SliceEnableCuda` 会启用 CUDA；若同时启用 Vulkan Compute，也可通过 `/p:SliceEnableCuda=false` 选择仅 Vulkan 的切片 DLL。
- Vulkan 使用 `VULKAN_SDK` 下的头文件和 `Bin\glslc.exe`。SDK 头文件与 shader 编译器均存在时，切片 Vulkan 默认启用，与 FDK 的 `ReconEnableVulkan` 设置无关。可通过 `/p:SliceEnableVulkan=false` 显式关闭。运行时由 DLL 按需加载 Windows 系统目录中的 `vulkan-1.dll`。
- 项目统一构建要求 CUDA Toolkit 13.5。独立 `VolumeSlice` DLL 可以通过 `SliceEnableCuda` 或 `SliceEnableVulkan` 属性选择其 GPU 后端，并至少启用其中一个。

示例显式创建 CPU 句柄，输入 `3 × 2 × 2` 的非均匀体数据，体素间距为 `(2, 2, 1) mm`。它对偏移后的 XY 切面做两层平均，采样步距为 `2 mm`。一层采到原始数据，另一层在体外补零并计入平均。程序检查六个像素值和两处值为 `999` 的行填充，校验通过后打印 `6 9 12 / 16 24 30`。 [host_slice.c](examples/host_slice.c)

## 调用顺序与内存

1. 将描述结构体零初始化后设置所需字段。调用 `Slice_Create(backend, &info, &handle)` 时显式指定后端。CPU 和 Vulkan 填 `info.source.host`，CUDA 填 `host` 或 `cuda` 中的一项。主机体数据按本机字节序紧密存放，X 变化最快，随后是 Y、Z。传入 `host.data` 和 `host.byteLength`，并保持这段内存可读且内容不变，直到 `Slice_Destroy`。为创建调用提供单独的句柄槽，创建失败时有效输出槽会置为 `NULL`。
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

## GPU 输入与切片

- CUDA 和 Vulkan 主机上传接受 `UInt8`、`Int8`、`UInt16`、`Int16`、IEEE 754 `Float16` 和 `Float32`。GPU 主机上传拒绝 `UInt32` 和 `Int32`。DLL 在创建句柄时上传一次整卷并持有 GPU 资源。每次切片按行带计算，单行超过工作缓冲容量时继续分段，只读回最终二维像素。输出 `UInt16` 每像素占两字节，四舍五入并饱和到 `[0, 65535]`，NaN 转为 `0`。
- 借用已有 CUDA 设备卷时，填 `SliceCudaSource {devicePointer, byteLength, deviceOrdinal}` 并显式选 `SLICE_BACKEND_CUDA`。指针须来自可查询分配范围的原生线性设备内存（如 `cudaMalloc`），对齐、设备号及可读区间必须与输入卷匹配。调用方须先完成写入，并保活分配和 CUDA context 至 `Slice_Destroy`。切片以有界二维缓冲分批读回。
- Vulkan Compute 要求硬件有 compute 队列，连续缓冲区还须容纳体数据；shader 使用 Float32 几何计算，不要求 `shaderFloat64`。DLL 创建自己的 instance、device 和计算队列。显示端收到主机二维像素后，可以将其上传为显示纹理。
- Mean 输出为 Float32。CPU、CUDA 和 Vulkan 都使用 Float32 几何及补偿累加。几何舍入可能使靠近体数据边界的样本跨过边界；由于体外样本按 `0` 参与厚层归约，边界附近可能出现大于低位舍入的差异。
- `VolumeSlice` 的 C ABI 仍保留 `SLICE_SCALAR_INT32` 与 `SLICE_SCALAR_UINT32`，CPU 后端支持直接读取并切片这两种体数据，CUDA 借用设备卷路径也保持原有类型支持。CPU 后端及 CUDA 借用设备卷入口的兼容能力独立于当前文件导入格式约束。
- VGProMax 的 RAW/TIFF 文件导入只接受 `UInt8`、`Int8`、`UInt16`、`Int16`、`Float16` 和 `Float32`，拒绝 `Int32` 与 `UInt32`。切片 DLL 的 GPU 主机卷上传同样拒绝这两种类型。具体限制按输入入口生效，不移除公共类型枚举。

GPU 后端未编入或设备能力不满足时，创建返回 `SLICE_STATUS_BACKEND_UNAVAILABLE`。设备或暂存内存不足时可返回 `SLICE_STATUS_OUT_OF_MEMORY`。调用方根据这些状态选择后端。VGProMax 对已导入的主机卷优先尝试 CUDA，CUDA 不可用时尝试 Vulkan Compute。两者均不可用，或任一 GPU 报告内存不足时，应用使用原主机卷执行 CPU 切片。

GPU 原生输出 API 的历史提案见接口评审。 [GPU API 评审](docs/GPU_API_REVIEW.md)
