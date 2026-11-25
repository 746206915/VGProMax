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
    int DataType = 0;    // 输出：0 为单精度浮点数，1 为无符号十六位整数。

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
    int deviceId = 0; // CUDA 设备索引，CPU 时忽略。
};
#pragma pack(pop)

#if defined(_WIN32)
#define RECON_CALL __stdcall
#if defined(FDKRECON_EXPORTS)
#define RECON_API __declspec(dllexport)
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
    RECON_OUT_OF_MEMORY = 2,    // 主机内存分配失败。
    RECON_BUFFER_TOO_SMALL = 3, // 保留的错误码；当前接口不检查调用方缓冲区容量。
    RECON_INPUT_ERROR = 4,      // 保留的旧输入错误码。
    RECON_CANCELLED = 5,        // 任务被取消。
    RECON_CUDA_ERROR = 6,       // 显卡、CUDA 执行或构建支持不可用。
    RECON_BUSY = 7,             // 同一句柄已有重建任务正在运行。
    RECON_INTERNAL_ERROR = 8    // 内部处理出现异常。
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
 * @brief 同步重建连续存放的全部投影；校验指针后清空上一轮状态，返回时任务已结束。
 * @param[in] handle 已创建且未销毁的重建句柄；同一句柄不允许并发或重入运行。
 * @param[in] projections 无符号十六位强度投影首地址，不可为空；按帧、行、列连续排列，列最快。
 *                       调用方须提供至少 ImageQuantity*ImageHeight*ImageWidth 个元素，
 *                       调用期间保持有效且不修改，不要求调用方预先取负对数。
 * @param[out] output 调用方分配的输出缓冲区，不可为空，不得与输入重叠；DataType=0 时按 float 解释，
 *                    DataType=1 时按 uint16_t 解释；须容纳至少 Rxn*Ryn*Rzn 个对应类型的元素，
 *                    体素按 X 最快、Z 最慢排列。输入与输出的实际内存容量由调用方保证。
 * @return 成功返回 RECON_SUCCESS；失败或取消时不得将输出视为完整重建结果。
 */
RECON_API ReconResult RECON_CALL Recon_Run(
    ReconHandle handle, const uint16_t* projections, void* output);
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
 */
RECON_API ReconResult RECON_CALL Recon_PushProjections(
    ReconHandle handle, const uint16_t* projections, unsigned int imageCount);
/**
 * @brief 同步复制当前累计体数据；不结束本轮、不清空累加器，可在两批推入之间读取预览。
 * @param[in] handle 已至少成功推入一帧或完成 Recon_Run 的有效句柄；同一句柄不可并发调用。
 *                   不足 ImageQuantity 帧时输出为部分角度结果，仍使用整次扫描的角步距和重建尺度。
 * @param[out] output 调用方分配的输出缓冲区，不可为空；须容纳 Rxn*Ryn*Rzn 个对应类型的元素，
 *                    实际容量由调用方保证。DataType=0 为 float，DataType=1 为 uint16_t，X 最快、Z 最慢。
 *                    无符号十六位输出每次按当前整卷估计自动灰度窗，预览窗可能随新增投影变化。
 * @return 成功返回 RECON_SUCCESS；未推入任何帧或本轮失效时返回错误，失败输出不得作为完整结果。
 */
RECON_API ReconResult RECON_CALL Recon_GetOutput(ReconHandle handle, void* output);
/**
 * @brief 清空累计体数据、帧号和取消状态，开始下一轮；保留创建时的参数和 CPU/CUDA 选择。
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
 * @param[in] handle 有效句柄；nullptr 时读取当前线程最近一次创建任务的错误信息。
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
