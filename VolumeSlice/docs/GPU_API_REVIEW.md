# VolumeSlice GPU 接口评审

现有 DLL 支持主机二维输出。若计算和显示位于不同设备，调用方可把最终二维切片通过主存交给显示设备。文末保留 GPU 原生输出的历史提案。

## 当前入口

独立 `VolumeSlice.dll` 提供四个 C 导出。 [SliceApi.h](../include/SliceApi.h)

- `Slice_Create` 按调用方指定的后端创建句柄。CPU 借用 `info.source.host`。CUDA 上传 `info.source.host` 或借用 `info.source.cuda`。Vulkan 上传 `info.source.host` 并持有自己的 instance、device 和 compute 队列。创建前完成源的生产写入，调用方保活输入资源直至 `Slice_Destroy`。
- 主机上传支持 `UInt8`、`Int8`、`UInt16`、`Int16`、`Float16` 和 `Float32`。Vulkan 要求硬件支持 compute 队列，并能在一个 storage buffer 中保存整卷；shader 使用 Float32，不要求 `shaderFloat64`。不可用和内存不足分别返回 `SLICE_STATUS_BACKEND_UNAVAILABLE`、`SLICE_STATUS_OUT_OF_MEMORY`。
- `Slice_ExtractToHost` 同步输出二维 `Float32` 或 `UInt16`。调用方提供目标地址、字节容量和字节行距。GPU 按行带计算、读回二维结果，全部成功后再更新目标。`Slice_StatusString` 给出状态文本。同一 handle 由调用方串行使用，结束时调用 `Slice_Destroy`。

## CPU 与 GPU 共用的切片请求

- `SliceRequest` 用 `plane` 选择基准面：`XY` 列 `+X`、行 `+Y`；`YZ` 列 `+Y`、行 `+Z`；`XZ` 列 `+X`、行 `−Z`。这是旋转前的世界系方向，不是卷的局部轴。
- `width`、`height`、`slabPixels` 为 `uint32_t`。`float spacing` 同时是方形输出像素的列距、行距和法线采样步长：单位为 mm，`0` 表示 `1 mm`，否则须有限且为正。输入体的 X/Y/Z 间距仍各自独立。`rotationXDeg`/`rotationYDeg`/`rotationZDeg` 和 `centerOffsetX`/`centerOffsetY`/`centerOffsetZ` 均为 `float`，分别以度和毫米计。
- 面中心是体心加世界系 XYZ 偏移。以偏移后的面中心为支点，按右手规则依次绕世界固定轴 X、Y、Z 旋转列、行方向，面中心不随旋转移动。法线取旋转后列方向与行方向的叉积。
- 沿法线取 `N = slabPixels` 个样本，`0` 按 `1` 处理。样本相对面中心的位置为 `(i - 0.5*(N-1)) * spacing`（`i = 0,…,N-1`），偶数 `N` 在中心两侧半步对称，首末中心跨度为 `(N-1)*spacing`。`N = 1` 只取中心样本，`N > 1` 使用 `Mean` / `Minimum` / `Maximum`。
- CPU 和 GPU 主机输出共用 `SliceRequest` 的几何、标量转换、`Float32` 三线性插值及厚层归约。超出体素中心范围的样本固定为 `0`，并参与归约。下面两个历史提案的设备输出采用 `Float32`。

## CUDA：写调用方的二维设备缓冲（提案，未导出）

```c
SliceStatus Slice_ExtractToCudaDevice(const SliceHandle* handle,
    const SliceRequest* request, const SliceCudaOutput* output, CUstream stream);
```

- 显式用 CUDA 后端调用 `Slice_Create`，从 `info.source.cuda` 绑定源。候选 `SliceCudaSource`：`CUdeviceptr devicePointer`、`CUcontext context`、`deviceOrdinal`、以字节计的 `allocationRangeBytes`。该范围是从 `devicePointer` 起合法、已映射的可读区间，须覆盖连续 `Float32`（X 最快）的 `sizeX*sizeY*sizeZ*4` 字节，检查乘法和地址范围溢出。不接带 padding 的卷。创建时复制描述符元数据，仍只借用设备分配。
- 候选 `SliceCudaOutput`：二维目标 `CUdeviceptr`、`capacityBytes`、`rowPitchBytes`。输出固定为 `Float32`，尺寸取 `request.width/height`。基址和 pitch 按 `float` 对齐，pitch 为 `0` 表示紧密行，否则不少于 `width*4`；容量至少为 `(height-1)*pitch + width*4`，计算时检查溢出，不写 padding，不允许与源重叠。
- 典型顺序：调用线程绑定源的 `CUcontext`，使用与源、目标分配兼容的同设备、同 context 显式 stream → 若生产者未同步，在该 stream 等待生产者事件（同 stream 已排序则无需额外事件）→ 调用切片入口 → 在同 stream 继续消费，或记录完成事件供其他 stream/CPU 等待。设备号相同不代表 context 兼容。返回成功只表示已入队；异步故障由调用方检查，不能把 GPU 输出误当成 Host API 的“返回错误时目标不变”。
- 调用方拥有 context、stream 和缓冲。源在 `SliceHandle` 存续期间保持有效且不被覆写；至少等最后一次使用完成再销毁 handle、释放资源或复用输出。不做全设备同步，也不接管 CUDA context。

**FDK 接法。** CUDA FDK 成功完成后，仅在完整 `Float32` 连续驻留时每卷调用一次 `Recon_GetDeviceOutput`。getter 会执行整卷 `finish` 并同步 FDK stream，成功返回时设备卷已就绪。将 FDK `RECON_DATA_FLOAT32`（`0`）显式映射到 `SLICE_SCALAR_FLOAT32`（`6`）。等待最后一次切片读取结束，先销毁 `SliceHandle`，再释放或重用 `ReconHandle`。借用期间保留输出内容和分配。分块 FDK 重建、`UInt16` 重建和取消后的任务均无法提供此设备指针。二维分块切片使用已完整驻留的设备卷。

**FDK 几何随卷交付。** 指针本身不带几何。应用另传 `sizeX/Y/Z = (Rxn,Ryn,Rzn)`、`spacing = (RxStep,RyStep,RzStep)`（mm）；体素中心网格的世界中心为 `(AxisOffsetH,0,0) + (VoxelxOffset,VoxelyOffset,VoxelzOffset)`。`axisX/Y/Z` 是 FDK 网格步进向量分别除以体素间距后的单位方向：[FDK 网格构造](../../FDKRecon/core/ReconGeometry.cpp#L60)先施加转轴倾角，再施加体旋转，不能默认单位阵，也不把投影起始角当作体方向。建议应用后续从与重建同源的几何生成这些字段，并用带倾角、旋转和偏移的体模对照切片。

**跨卡呈现**可使用已导出的 `Slice_ExtractToHost`。例如由 RTX CUDA 计算并读回最终二维结果，再由调用方上传到 Intel Vulkan 显示端。切片 DLL 在二维暂存区完成读回并检查结果，再按 pitch 写入调用方缓冲。

## Vulkan：调用方提供源与原生图像（提案，未导出）

以下草案描述调用方保有 `VkDevice` 和原生输出图像时可能采用的接口。当前 Vulkan 主机上传与同步主机输出见前文。

```c
SliceStatus Slice_Create(SliceBackend backend, const SliceCreateInfo* info, SliceHandle** outHandle);
SliceStatus Slice_RecordVulkanToImage(const SliceHandle* handle,
    const SliceRequest* request, const SliceVulkanImageOutput* output,
    VkCommandBuffer commandBuffer);
```

- **源绑定：**显式用 Vulkan 后端调用 `Slice_Create`，从 `info.source.vulkan` 绑定源。候选 `SliceVulkanSource`：`VkPhysicalDevice`、`VkDevice`、compute `queueFamilyIndex`、`VkBuffer volume`、`VkDeviceSize offset/range`。调用方保证对象属于同一 `VkDevice`、已绑定内存并可由该队列族访问；buffer 需 `STORAGE_BUFFER` usage。`offset` 满足 `minStorageBufferOffsetAlignment`，`range` 覆盖连续 `Float32` 体且不超过 `maxStorageBufferRange`，`offset+range` 不超出 buffer。创建时复制描述符元数据，资源仍由调用方持有。
- **输出：**候选 `SliceVulkanImageOutput` 包含同设备 `VkImage` / `VkImageView` 和 `VkExtent2D`。仅写请求尺寸的单采样二维 `VK_FORMAT_R32_SFLOAT`（color、mip 0、layer 0）；须支持 storage image 且带 `STORAGE` usage。显示采样另需 `SAMPLED`，若要复制读回则加 `TRANSFER_SRC`。不返回裸 handle，不跨 `VkDevice`；同一物理卡上的两个 Qt 窗口也可能各有自己的 `VkDevice`。
- **典型顺序：**调用方在该设备、该队列族的命令缓冲中开始录制，在 render pass / dynamic rendering 外建立源写入 → compute storage read 的依赖，并将目标从实际布局转换到 `GENERAL`，使其可供 compute storage write → `Slice_RecordVulkanToImage` 只录制、不提交，目标仍是 `GENERAL` → 调用方加 compute storage write → 后续消费者的 barrier，例如 fragment sampled read 并转 `SHADER_READ_ONLY_OPTIMAL` → 提交并等待调用方的 fence 或 timeline 值。跨队列依赖用 semaphore；不代管队列族转移或外部内存同步。
- **借用与复用：**每个 handle 只允许一次未完成的录制/提交，命令缓冲单次提交。对应 fence/timeline 完成（或放弃并重置未提交的命令缓冲）前，不再次录制、不更新可能被引用的描述符、不销毁 handle 或资源。目标图像若在后续提交中被采样或复制，复用或释放还须等待最后一次消费完成。

**同卡优先路径：**设备和互操作能力匹配时，CUDA 可写入由同卡 Vulkan 显式共享、CUDA 导入后映射的二维 buffer，再由 Vulkan 做 buffer → image；或直接从原生 Vulkan volume dispatch 到 image。共享由调用方核对设备身份、外部内存能力并用外部 semaphore 同步。不能把 `cudaMalloc` 指针强转为 `VkBuffer` / `VkImage`，也不能把同卡方案当作 RTX → Intel 的数据路径。

## 历史 GPU 原生输出评审证据

- **保持 DLL 独立。** CUDA/Vulkan 描述符通过命名源资源外置，核心纯 C 头不依赖 SDK、FDK 或 Qt。GPU 候选仍未导出，保留合法范围、输出容量与字节 pitch、设备身份、就绪和资源退役约束。
- **同卡库外实测：**RTX 上真实 FDK → 多次 CUDA 切片 → 同卡 Vulkan 共享输出 → 单 Qt 窗口，8 帧数值与显示校验通过，CUDA D2H 为 `0 B`（Vulkan 仅为校验回读二维）。另有 1 次既有 Qt 呈现错误 `00067`，验证层未通过。
- **跨卡库外实测：**RTX CUDA 切片 → Host 二维 → Intel Qt/Vulkan 单窗口，8 帧每帧 D2H `468 B`，无整卷回读。另有 2 次既有 Qt 呈现错误 `00067`，不算呈现验证通过。
- **未覆盖：**以上库外原型没有验证本页共用 `SliceRequest` 的 GPU 集成，不是正式 `VolumeSlice.dll` GPU 实现或产品集成验收；未覆盖生产负载（大体积、长时间复用、多窗口等），也未关闭 Qt `00067`。
