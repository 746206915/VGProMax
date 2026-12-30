#pragma once
#include <stddef.h>
#include <stdint.h>

// FDKRecon.dll 唯一对外头文件：参数结构体与全部重建接口。
// 长度单位 mm，角度单位度；全幅 uint16 强度投影，默认重建 Z 沿实际转轴。
#pragma pack(push, 8)
struct ReconParam
{
    // 图像信息；明场内存由调用方持有，重建句柄存续期间保持有效且不修改。
    const uint16_t* lightImage = nullptr; // 空时 I0=65535。
    unsigned int ImageHeight = 0;     // 输入投影高度，像素；不支持投影裁剪。
    unsigned int ImageWidth = 0;      // 输入投影宽度，像素；不支持投影裁剪。
    unsigned int ImageFullHeight = 0; // 完整探测器高度，须等于输入高度。
    unsigned int ImageFullWidth = 0;  // 完整探测器宽度，须等于输入宽度。

    // 均匀扫描；角步距为 AngleExtent / ImageQuantity。
    int RotateDirection = 0; // 0 顺时针，1 逆时针。
    float StartAngle = 0;            // 扫描起始角，度。
    float AngleExtent = 0;           // 扫描范围，度；必须为正，不限定为 360 度。
    unsigned int ImageQuantity = 0;  // 均匀角度采样的投影帧数，必须大于零。

    // 几何参数。
    float SDD = 0; // 源到探测器平面的距离，毫米。
    float SOD = 0; // 源到默认转轴参考中心距离，不是到轴线的垂距。
    float DetectorOffsetV = 0; // 探测器中心相对中心射线交点的垂直偏移。
    float DetectorOffsetH = 0; // 探测器中心相对中心射线交点的水平偏移。
    float AxisRotateX = 0.0f; // 转轴绕名义扫描 X 轴的倾斜角，度。
    float AxisRotateY = 0.0f; // 转轴绕名义扫描 Y 轴的倾斜角，度。
    float AxisOffsetH = 0.0f; // 转轴参考中心的水平偏移。

    float PxSize = 0.0f; // 探测器列方向像素间距，毫米。
    float PySize = 0.0f; // 探测器行方向像素间距，毫米。
    int DataType = 0;    // 输出：0 为 Float32，1 为自动窗 UInt16 灰度量化。

    // 围绕体数据中心的重建网格。
    unsigned int Rxn = 0; // X 方向体素数，必须大于零。
    unsigned int Ryn = 0; // Y 方向体素数，必须大于零。
    unsigned int Rzn = 0; // Z 方向体素数，必须大于零。
    float RxStep = 0.0f;  // X 方向体素间距，毫米，必须为正。
    float RyStep = 0.0f;  // Y 方向体素间距，毫米，必须为正。
    float RzStep = 0.0f;  // Z 方向体素间距，毫米，必须为正。
    float VoxelxOffset = 0.0f; // 体数据中心沿名义 X 方向的偏移，毫米。
    float VoxelyOffset = 0.0f; // 体数据中心沿名义 Y 方向的偏移，毫米。
    float VoxelzOffset = 0.0f; // 体数据中心沿名义 Z 方向的偏移，毫米。
    float VoxelxRotate = 0.0f; // 网格绕体心、名义 X 轴旋转，度，与转轴倾斜独立。
    float VoxelyRotate = 0.0f; // 网格绕体心、名义 Y 轴旋转，度。
    float VoxelzRotate = 0.0f; // 网格绕体心、名义 Z 轴旋转，度。
    int deviceId = 0; // CUDA ordinal 或显式 Vulkan 物理设备枚举索引，CPU 时忽略。
};
#pragma pack(pop)

enum ReconFilterType {
    RECON_FILTER_RAMP = 0,
    RECON_FILTER_HANN_RAM_LAK = 1,
    // Hann Ram-Lak with the ideal-detector / source-to-axis geometric scale.
    RECON_FILTER_HANN_RAM_LAK_GEOMETRIC_SCALE = 2,
    // Historical value 3. It is accepted and processed as the geometric-scale Hann filter.
    RECON_FILTER_HANN_RAM_LAK_LEGACY = 3,
    // Cosine-windowed Ram-Lak with the ideal-detector / source-to-axis geometric scale.
    RECON_FILTER_COSINE_GEOMETRIC_SCALE = 4,
    // Hamming-windowed Ram-Lak with the ideal-detector / source-to-axis geometric scale.
    RECON_FILTER_HAMMING_GEOMETRIC_SCALE = 5
};

enum ReconParkerMode {
    RECON_PARKER_OFF = 0,
    RECON_PARKER_STANDARD = 1,
    // Frequency-split short-scan weighting: applies Parker weighting only to low
    // spatial frequencies (removing short-scan shading/dark bands) while keeping
    // uniform equal weighting on high spatial frequencies (avoiding noise boost).
    RECON_PARKER_FREQUENCY_SPLIT = 2
};

typedef struct ReconOptions {
    // 0 = off, 1 = standard Parker, 2 = frequency-split low-noise Parker (ReconParkerMode).
    int32_t enableParkerWeighting;
    ReconFilterType filterType;
    // Normalized Nyquist cutoff in (0, 1]; 0 means default (1.0 = full Nyquist).
    float filterCutoff;
    // Detector vertical (v-axis) 3-tap anti-aliasing side weight w in [0, 0.25],
    // applying kernel [w, 1 - 2*w, w] after filtering. 0 disables vertical smoothing.
    float verticalSmoothing;
    // Intra-voxel 4-point regular-tetrahedron anti-aliasing supersampling during
    // backprojection (offsets +-0.25 strictly inside one voxel). 0 = off, 1 = on.
    int32_t enableSubvoxelSupersampling;
} ReconOptions;

#if defined(_WIN32)
#define RECON_CALL __stdcall
#if defined(FDKRECON_EXPORTS)
#if defined(_MSC_VER) && defined(_M_X64)
// ReconApi.cpp assigns stable export ordinals for the Windows x64 DLL.
#define RECON_API
#else
#define RECON_API __declspec(dllexport)
#endif
#else
#define RECON_API __declspec(dllimport)
#endif
#else
#define RECON_CALL
#define RECON_API __attribute__((visibility("default")))
#endif

/** 重建任务的不透明句柄，由创建函数产生，由销毁函数释放。 */
typedef struct ReconContext* ReconHandle;
enum ReconResult {
    RECON_SUCCESS = 0,          // 操作成功。
    RECON_INVALID_ARGUMENT = 1, // 参数为空、数值非法或几何退化。
    RECON_OUT_OF_MEMORY = 2,    // 主机或 Vulkan 设备内存分配失败。
    RECON_BUFFER_TOO_SMALL = 3, // 后端预检的设备名缓冲区过小；体数据复制接口不检查容量。
    RECON_INPUT_ERROR = 4,      // 保留的旧输入错误码。
    RECON_CANCELLED = 5,        // 任务被取消。
    RECON_CUDA_ERROR = 6,       // 显卡、CUDA 执行或构建支持不可用。
    RECON_BUSY = 7,             // 同一句柄已有重建任务正在运行。
    RECON_INTERNAL_ERROR = 8,   // 内部处理出现异常。
    RECON_BACKEND_UNAVAILABLE = 9 // 请求的后端不可探测、初始化或安全执行。
};

// 显式执行后端。数值 0 已保留，RECON_BACKEND_NONE 仅表示没有实际后端。
enum ReconBackend {
    RECON_BACKEND_NONE = -1,
    RECON_BACKEND_CUDA = 1,
    RECON_BACKEND_VULKAN_COMPUTE = 2,
    RECON_BACKEND_CPU = 3
};

// Stable ABI values for ReconParam::DataType. Keep the numeric values unchanged.
enum ReconDataType {
    RECON_DATA_FLOAT32 = 0,
    RECON_DATA_UINT16 = 1
};

extern "C" {
/**
 * @brief 创建重建任务，校验并复制参数，固定执行方式、几何和体素姿态。
 * @param[in] param 完整重建参数，不可为空；结构体会复制，明场指针指向的内存由调用方持有，
 *                  在句柄销毁前须保持有效且不修改。
 * @param[in] useCuda false 使用 CPU 并忽略 deviceId；true 使用 CUDA 及 param->deviceId，失败不自动回退 CPU。
 * @param[out] outHandle 接收新句柄的地址，不可为空；创建失败时写入 nullptr。
 * @return 成功返回 RECON_SUCCESS；失败返回相应错误码，可用 Recon_GetLastError(nullptr) 查询原因。
 */
RECON_API ReconResult RECON_CALL Recon_Create(
    const ReconParam* param, bool useCuda, ReconHandle* outHandle);
/**
 * @brief 使用调用方明确指定的 CUDA、Vulkan Compute 或 CPU 后端创建重建任务。
 *        CUDA 驻留约束由调用方通过 Recon_RequireDeviceOutput 启用。显式 Vulkan Compute
 *        需启用该构建选项并指定可用 Vulkan 物理设备。
 * @return 成功时句柄已固定实际后端。失败时不返回句柄。
 */
RECON_API ReconResult RECON_CALL Recon_CreateWithBackend(
    const ReconParam* param, ReconBackend backend, ReconHandle* outHandle);
RECON_API ReconResult RECON_CALL Recon_CreateWithOptions(
    const ReconParam* param, ReconBackend backend, const ReconOptions* options, ReconHandle* outHandle);
/**
 * @brief 创建 CUDA 重建句柄，并在分配工作区前绑定唯一全分辨率输出。
 * @param output CUDA 设备指针，或 hostMapped 为 true 时对应的 CUDA 映射别名。
 * @param hostAddress 仅 hostMapped=true 时必需；其生命周期由调用方负责。
 * @param byteLength 必须与体素维度和 DataType 精确匹配。
 * @param hostMapped 表示 output 与 hostAddress 是同一映射主机分配的 CUDA 别名。
 * @return 成功返回已绑定共享输出的 CUDA 句柄；失败时输出句柄为 nullptr。
 */
RECON_API ReconResult RECON_CALL Recon_CreateSharedWithOptions(
    const ReconParam* param, ReconBackend backend, const ReconOptions* options,
    void* output, void* hostAddress, size_t byteLength, bool hostMapped, ReconHandle* outHandle);
/**
 * @brief 预检指定后端的设备可见性、CUDA 内核或 Vulkan compute pipeline 可加载性。
 *        可初始化计算设备，不分配重建体或验证体参数及后续可驻留性。
 * @param[in] requested 必须是 CUDA、Vulkan Compute 或 CPU；deviceId 为 CUDA runtime ordinal
 *                      或显式 Vulkan 物理设备枚举索引。
 * @param[out] selected 必需；失败置 RECON_BACKEND_NONE。成功时使用传入的设备索引，CPU 忽略该参数。
 * @param[out] deviceName 可选；不需要时传 nullptr/0，否则接收以 NUL 结尾的 UTF-8 名称（CPU 为 "CPU"），
 *                       256 字节足够。
 *                       缓冲区太小返回 RECON_BUFFER_TOO_SMALL，不截断；失败时清空可写缓冲区。
 * @return 使用返回码和 selected 枚举控制流程；失败时，同线程立即复制
 *         Recon_GetLastError(nullptr) 的 UTF-8 诊断（最多 1023 字节，不含 NUL）。文本仅供显示。
 *         预检不是资源保证，创建后以 Recon_GetSelectedBackend 为实际结果。
 */
RECON_API ReconResult RECON_CALL Recon_ProbeBackend(
    ReconBackend requested, int deviceId, ReconBackend* selected, char* deviceName, size_t nameCapacity);
/**
 * @brief 要求此句柄仅生成完整、连续驻留 CUDA 设备的 Float32 或 UInt16 体，不允许主机整卷输出。
 *        Float32 要求整卷累加缓冲能连续驻留。UInt16 先对全体积采样估计自动窗，再重放投影，
 *        逐 Z 块转换并写入预先分配的连续 UInt16 输出，因此允许 Z 分块。
 *        在首次 Recon_Run / Recon_PushProjections 之前调用；建议先显式以 RECON_BACKEND_CUDA 创建，
 *        并且仅在本函数成功后才启动重建。不会更改已选后端，也不会尝试回退。
 * @return 支持当前设备计划时返回 RECON_SUCCESS。非 CUDA，或 Float32 需分 Z 块时返回
 *         RECON_BACKEND_UNAVAILABLE；此时约束仍已锁存，调用方应读取错误并放弃该句柄。
 *         竞争同一句柄时可返回 RECON_BUSY；首个 Run / Push 已取得运行锁（即使后来失败）或
 *         句柄为空时返回 RECON_INVALID_ARGUMENT。这两种返回不新设约束。
 * @note 约束与句柄同寿命，不会被 Recon_Reset 撤销；重建入口再次验证设备计划，
 *       Recon_GetOutput / Recon_CopyOutput 会拒绝整卷主机访问。UInt16 驻留输出只支持 Recon_Run，
 *       不支持逐批 Recon_PushProjections。
 */
RECON_API ReconResult RECON_CALL Recon_RequireDeviceOutput(ReconHandle handle);
/**
 * @brief Use caller-owned CUDA memory as the full-volume reconstruction result.
 *        Float32 is emitted per Z slab, so its final volume need not fit in CUDA's
 *        ordinary allocation budget. UInt16 retains the global-window replay path.
 *        The pointer must be a writable CUDA device allocation on the selected
 *        device and remain alive and unchanged in ownership until the handle is
 *        destroyed. This function never frees the supplied allocation.
 * @param[in] handle CUDA reconstruction handle; call before Recon_Run.
 * @param[in] output pointer to contiguous Float32 or UInt16 output memory.
 * @param[in] byteLength exact output allocation size in bytes.
 * @return RECON_SUCCESS when validated and bound; otherwise an error code.
 */
RECON_API ReconResult RECON_CALL Recon_RequireSharedDeviceOutput(
    ReconHandle handle, void* output, size_t byteLength);
/**
 * @brief Bind caller-owned pinned host memory mapped into the selected CUDA device as output.
 *        The pointer must be the CUDA-visible alias for mapped pinned memory; ordinary,
 *        pageable, managed, or unmapped host pointers are rejected. The caller retains
 *        ownership and must keep the allocation valid through handle destruction.
 */
RECON_API ReconResult RECON_CALL Recon_RequireSharedHostOutput(
    ReconHandle handle, void* hostAddress, void* deviceAlias, size_t byteLength);
/** @brief 查询创建时请求的后端；无效句柄返回 RECON_BACKEND_NONE。 */
RECON_API ReconBackend RECON_CALL Recon_GetRequestedBackend(ReconHandle handle);
/** @brief 查询实际已选中的可执行后端；无效句柄返回 RECON_BACKEND_NONE。 */
RECON_API ReconBackend RECON_CALL Recon_GetSelectedBackend(ReconHandle handle);
/**
 * @brief 保留的兼容查询。显式后端句柄始终返回空字符串。
 *        返回的字符串由库持有，仅在下一次操作或销毁前有效。
 */
RECON_API const char* RECON_CALL Recon_GetBackendFallbackReason(ReconHandle handle);
/** @brief 查询当前运行进度 [0,1]；失败时返回已完成比例，完成时返回 1，无效句柄返回 0。 */
RECON_API float RECON_CALL Recon_GetProgress(ReconHandle handle);
/**
 * @brief 同步重建连续存放的全部投影；结果由句柄持有，之后可按需访问或复制。
 * @param[in] handle 已创建且未销毁的重建句柄；同一句柄不允许并发或重入运行。
 * @param[in] projections 无符号十六位强度投影首地址，不可为空；按帧、行、列连续排列，列最快。
 *                       调用方须提供至少 ImageQuantity*ImageHeight*ImageWidth 个元素，
 *                       调用期间保持有效且不修改，不要求调用方预先取负对数。
 * @return 成功返回 RECON_SUCCESS；失败或取消时结果不可用。成功结果在 Recon_Run、Recon_Reset 或
 *         Recon_Destroy 后失效。
 */
RECON_API ReconResult RECON_CALL Recon_Run(
    ReconHandle handle, const uint16_t* projections);
/**
 * @brief 按扫描顺序推入一帧或连续多帧投影，返回时本批已完成滤波和整卷累加，可复用输入内存。
 * @param[in] handle 已创建且未销毁的重建句柄；自动从上批末尾继续，同一句柄不可并发调用。
 *                   取消或执行失败后须先调用 Recon_Reset；已收满帧时再次推入会返回参数错误。
 * @param[in] projections 本批全幅无符号十六位强度投影首地址，不可为空；按帧、行、列连续排列，
 *                       列最快；调用方须提供 imageCount*ImageHeight*ImageWidth 个元素，调用期间不修改。
 * @param[in] imageCount 本批图像数量，必须大于零，不可超过本轮剩余帧数；总帧数始终为 ImageQuantity。
 *                      帧角度由累计帧号和均匀扫描参数推算；每张投影仅需推入一次。
 * @return 成功返回 RECON_SUCCESS，表示本批已累加；累计达到 ImageQuantity 才是完整扫描。
 *         非法指针或数量不改变已接收状态；取消或执行失败使本轮失效，须清空后重新推入。
 *         继续推入会更新当前结果，之前取得的主机结果指针不应继续使用。
 */
RECON_API ReconResult RECON_CALL Recon_PushProjections(
    ReconHandle handle, const uint16_t* projections, unsigned int imageCount);
/**
 * @brief 获取当前累计体数据的主机只读指针；需要时在首次获取时生成并缓存输出。
 * @param[in] handle 已至少成功推入一帧或完成 Recon_Run 的有效句柄；同一句柄不可并发调用。
 *                   不足 ImageQuantity 帧时输出为部分角度结果，仍使用整次扫描的角步距和重建尺度。
 * @param[out] output 接收只读体数据指针，不可为空；Float32 为 float，UInt16 为 uint16_t，
 *                    X 最快、Z 最慢。指针由句柄持有，在继续推入投影、Recon_Run、Recon_Reset 或
 *                    Recon_Destroy 后失效。
 * @return 成功返回 RECON_SUCCESS；未推入任何帧或本轮失效时返回错误。
 *         锁存仅设备约束后返回 RECON_BACKEND_UNAVAILABLE，不分配输出，并将 *output 置为 nullptr。
 */
RECON_API ReconResult RECON_CALL Recon_GetOutput(ReconHandle handle, const void** output);
/**
 * @brief 将当前累计体数据复制到调用方缓冲区，供调用方自行管理结果生命周期。
 * @param[in] handle 已至少成功推入一帧或完成 Recon_Run 的有效句柄。
 * @param[out] output 调用方分配的缓冲区，须容纳 Rxn*Ryn*Rzn 个 DataType 对应元素；X 最快、Z 最慢。
 * @return 成功返回 RECON_SUCCESS；未推入帧、无效状态或参数错误时返回相应错误码。
 *         读回过程中取消或执行失败时，调用方缓冲区内容无效。
 *         锁存仅设备约束后返回 RECON_BACKEND_UNAVAILABLE，不写入调用方缓冲区。
 */
RECON_API ReconResult RECON_CALL Recon_CopyOutput(ReconHandle handle, void* output);
/**
 * @brief 获取完整 CUDA 体数据的只读设备指针，供同一 CUDA 设备上的切片内核直接读取。
 * @param[in] handle 已完成全部投影的 CUDA 重建句柄；指针类型由创建参数 DataType 决定，
 *                   Float32 为 float*，UInt16 为 uint16_t*。
 * @param[out] output 接收设备指针；需与重建使用同一 CUDA 设备，指针在继续推入、Recon_Run、
 *                    Recon_Reset 或销毁句柄后失效。
 * @return 连续体数据无法完整驻留显存、未使用 CUDA 或重建未完成时返回错误。
 *         检测到本轮已取消时返回 RECON_CANCELLED，并将 *output 置为 nullptr。
 */
RECON_API ReconResult RECON_CALL Recon_GetDeviceOutput(ReconHandle handle, const void** output);
/**
 * @brief 获取 CUDA 设备输出并同时返回其标量类型和字节长度。
 * @param[out] output 设备指针接收地址，必需。
 * @param[out] dataType 可选，接收 RECON_DATA_FLOAT32 或 RECON_DATA_UINT16。
 * @param[out] byteLength 可选，接收完整输出体所占字节数。
 * @return 与 Recon_GetDeviceOutput 相同。
 */
RECON_API ReconResult RECON_CALL Recon_GetDeviceOutputInfo(
    ReconHandle handle, const void** output, ReconDataType* dataType, size_t* byteLength);
/**
 * @brief 将完整、连续驻留 CUDA 的 Float32 重建结果在设备端转换为自动窗 UInt16。
 *        转换窗沿用全体积最多 1<<20 个均匀样本估计的 P99.9 窗，映射到 [0,65535]。
 *        成功后 Recon_GetDeviceOutput[Info] 返回 UInt16 指针和 2N 字节输出；句柄持有该输出。
 * @param[in] handle 已通过 Recon_RequireDeviceOutput 并成功完成 Float32 Recon_Run 的 CUDA 句柄。
 * @return 需要同时驻留 FP32 源体和 UInt16 目标，峰值约为 6N 字节加重建工作区及自动窗样本缓冲。
 *         整卷 FP32 无法连续驻留时请使用 RECON_DATA_UINT16 的原生 Z 分块重建路径。
 *         转换期间或输出失败时不会发布部分 UInt16 结果；取消、重置、再次 Run 或销毁句柄后指针失效。
 */
RECON_API ReconResult RECON_CALL Recon_ConvertDeviceOutputToUInt16(ReconHandle handle);
/**
 * @brief 清空累计体数据、帧号和取消状态，开始下一轮；保留创建参数、后端及仅设备约束。
 * @param[in] handle 要重置的有效句柄，不可为空；须等待正在运行的函数返回，不可与同句柄操作并发。
 * @return 成功返回 RECON_SUCCESS；正在运行返回 RECON_BUSY。清空后下一批从第零帧开始。
 */
RECON_API ReconResult RECON_CALL Recon_Reset(ReconHandle handle);
/**
 * @brief 请求取消本轮重建，可由其他线程调用；本函数立即返回，不等待任务结束。
 * @param[in] handle 有效句柄；nullptr 时不执行操作。请求在任务检查点生效，
 *                   调用方仍须等待运行函数返回，之后才能销毁句柄或释放缓冲区。
 * @return 无返回值；运行函数检测到取消后返回 RECON_CANCELLED。
 */
RECON_API void RECON_CALL Recon_Cancel(ReconHandle handle);
/**
 * @brief 查询最近一次错误或成功后的提示信息；不得在该句柄运行期间并发读取。
 * @param[in] handle 有效句柄；nullptr 时读取当前线程最近一次创建任务或后端预检的诊断信息。
 * @return 库持有的只读字符串，不得释放；下一次操作或销毁可能使该指针失效，需长期保存时自行复制。
 *         成功时可能包含自动灰度窗等提示，应以函数返回的 ReconResult 判断是否失败。
 */
RECON_API const char* RECON_CALL Recon_GetLastError(ReconHandle handle);
/**
 * @brief 释放重建任务及内部资源，不释放调用方的明场、投影或输出数据。
 * @param[in] handle 要销毁的有效句柄；nullptr 时不执行操作。销毁前必须先等待所有运行函数返回，
 *                   不得与运行或其他使用该句柄的操作并发执行；销毁后句柄不得再次使用。
 * @return 无返回值。
 */
RECON_API void RECON_CALL Recon_Destroy(ReconHandle handle);
}
