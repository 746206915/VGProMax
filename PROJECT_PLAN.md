# VGProMax 项目计划

本文中的 `validation/`、`test-results/` 和 `releases/` 路径均相对仓库根目录，且由 `.gitignore` 排除。

### 2026-12-29：SSSSS 伪影与噪声对照（新建默认已调整）

- 使用同一份 3072×3072×240 UInt16 RAW、同一 916 几何、无 Parker、800³ Float32、0.015 mm 体素间距分别运行 SSSSS CUDA 与当前 VG CUDA。SSSSS 通过正式头文件、导入库调用，Recon_QueryBackend 实际确认 RTX 4060 Laptop GPU。按 VG(x,y,z) → SSSSS(799-x,z,y) 配准比较。
- SSSSS 尺度 Hann 输出 Pearson 相关系数为 1.000000，归一 RMS 差 0.137705%，均值差 −0.000831897。中心 400³ 区域的 3D Laplacian RMS 比值为 1.000000，高通残差 RMS 8.4774×10⁻⁵，SSSSS 高通 RMS 0.368050。固定同一自动窗 [0, 4.34758] 时，复算的当前 VG UInt16 输出与现有 800³文件逐体素一致。
- 相同数据使用应用原默认 Ramp 时，Pearson 为 0.979456，Ramp 对 SSSSS 的最佳线性拟合斜率为 0.104616。按该幅度归一后，中心区高通 RMS 约为 SSSSS 的 2.07 倍。已把主应用、参数页和 ReconTask 新建默认改为 SSSSS 尺度 Hann；直接 FDK API 未传 options 时的 Ramp 默认及 JSON 中明确保存的滤波选择保持原值。
- 可复验源码、Float32 配对体、逐切片 PNG、量化与指标工具位于 validation/quality-compare-800-20261229/。早期手写动态 ABI 探针因 Recon_QueryBackend 签名错误不计入证据；最终 SSSSS 体由公共头文件与导入库构建的探针生成。

### 2026-12-28：Hann Ram-Lak SSSSS 尺度与采样相位选项（本地回归通过）

- FDK 保留 `RECON_FILTER_HANN_RAM_LAK_SSSSS_SCALE=2` 作为可选 Hann Ram-Lak 整体尺度倍率 `idealDistance / axisDistance`。理想滤波网格的探测器中心采样相位现由几何层自动对齐，适用于所有滤波类型。916 几何由约 `3072×3094` 变为 `3073×3095`，FFT 仍为 4096 点，VG 投影四角覆盖保持完整。历史滤波枚举值 `RECON_FILTER_HANN_RAM_LAK_SSSSS_PHASE=3` 为兼容保留，API 按 type 2 的尺度滤波处理，参数页面和 JSON 读入会归一为 type 2。
- `validation/sssss-scale-20261228/FilterScaleProbe.cpp` 用 8×8 UInt16 合成投影验证 Hann 与新选项输出比值。零倾角、水平轴偏移几何使用 `SDD / sqrt(SOD² - AxisOffsetH²)` 作为倍率参考。CUDA、CPU、Vulkan 的 normalized max error 分别为 `2.26×10⁻⁷`、`1.11×10⁻⁷`、`1.11×10⁻⁷`，三种后端通过。
- 默认 CUDA Release 的整套 `VGProMax.slnx` 使用隔离的 `validation/sssss-scale-solution-20261228/` 输出目录构建成功。首次部署阶段因应用输出目录缺少 FDK DLL 而中断，将该隔离构建中的 FDK DLL 和 cuFFT DLL复制到应用输出目录后重跑通过。当前工作区的默认 `Release|x64` 增量构建也已生成 `x64/Release/VGProMax.exe` 及相关 DLL，构建成功并记录 3 条 OpenCV 头文件 C4864 警告。
- `tmp/sssss_916.raw` 的 SHA-256 为 `42ECD03B7AEBA9E4987A8CE73A31786B37CC8D2D449CF87E03597596DB667369`，但 `tmp/Sssss916Probe.cpp` 只取 240 帧中的每 10 帧一帧，共 24 视图。它不是完整 240 帧参考。完整参考是 `validation/sssss-scale-real-20261228/ssss-full-header-916.f32`，8,388,608 字节，SHA-256 `734147EC3B8E3F3789CD4CEEC27937B788A0C95D78705E194FE6566C936696A2`，由同一 SSSSS DLL（SHA-256 `242FB058709A3BD2544B34AAD8F6CA93B4E593AB85CBA1288CC0FFE349D544CE`）以 240 帧、stride 1 生成。此前把 `tmp/sssss_916.raw` 用作完整 240 帧对照得到的 `56.2569%` 差异是采样视图数量不一致造成的错误比较。
- 对完整 240 帧参考使用映射 `VG(x,y,z) → SSSSS(127-x,z,y)`。旧 type 2、未相位对齐的输出 `validation/sssss-scale-real-20261228/vg-sssss-full-916.f32` 的 SHA-256 为 `10276243BCF368AF8DC8539D70119BD947253F62F32B6C01BEE2AB122FFA6E10`，Pearson `r=0.9998847620`、拟合系数 `1.0001533654`、归一 RMS `1.342563156%`。此前 phase 候选输出 `vg-sssss-phase-aligned.f32` 的 SHA-256 为 `55FFECF2D0A41AA4FC297A9CDA85DCDD74EA66915511AE71FA9A8ABAAABAFD28`，Pearson `r=0.9999999997`、拟合系数 `1.0002806937`、归一 RMS `0.0600918454%`。将对齐移入几何层后，以当前生产 type 2 重跑 240 帧仍逐字节复现 phase 候选 SHA，说明输出改善来自网格采样相位，不依赖滤波选项。
- `validation/fdk-filter-reference-20261228/ReferenceFilterProbe.exe` 调用参考 DLL 的公开 `Recon_DumpStage`，用真实 R3 行重放当前 VG Hann Ram-Lak R4。相同 FFT 长度 `N=4096` 时，3072 列 impulse 的最大绝对差 `5.82×10⁻¹¹`、相对 RMS `2.49×10⁻¹⁴`；4096 列 impulse 的最大绝对差 `2.91×10⁻¹¹`、相对 RMS `1.23×10⁻¹⁴`；真实 RAW frame 0 的 11 行、33,792 点逐点一致。这证明当前 Hann 频响和整体滤波尺度与参考 R4 一致。把 padding 改为 `N=8192` 仅作边界对照时，真实行相对 RMS `2.388×10⁻³`，首尾 32 列相对 RMS `1.171×10⁻³`；4096 列 impulse 的 N=4096 循环卷积在另一端出现约 `254.16` 响应，N=8192 时约为 `−6.49×10⁻⁵`。
- 同一 Hann Ram-Lak 频响和 4096 点 FFT 下，真实投影行的 VG R4 与 SSSSS R4 逐点一致，滤波响应不是主要差异。916 几何原 VG 理想网格约为 `3072×3094`，相对探测器中心像素晶格存在约 `0.089` 列、`0.354` 行的亚像素采样相位差。把相同世界射线映回物理探测器后，R2 直接样值接近，但不同网格相位令 R3 重采样落在不同离散位置，随后差异进入 R4。覆盖保持的相位对齐使相同射线 R3 公共区域归一 RMS 从 `0.6465%` 降至 `1.125×10⁻⁶`，探测器边缘 64 像素带从 `2.338%` 降至 `3.354×10⁻⁶`。这解释了为何单纯修改滤波响应或把 VG 网格替换为 SSSSS 固定网格都不合适。
- 用户确认边界判定需要明确拆分，阶段影像只用于 Debug 验证，Release 不增加阶段输出。R2 的物理探测器采样和 BP 的滤后图采样现在分别命名，并统一使用严格闭区间 `[0,width−1]×[0,height−1]`；远界外返回零，末列／末行第二邻点仍取自身。CPU、CUDA 和 Vulkan 的边界分支同步更新，没加 per-sample 统计、缓存或 IO。对先前 ±`2×10⁻⁴` 的单点放宽，本次回归用例 1/31/32/33/65 帧的 CPU/CUDA Float32 最大诊断绝差不超过 `2.09×10⁻⁷`，Float32→UInt16 转换最大码差为 0；CUDA B=1 与自适应、Z slab=2 与全深度的 14 个 Float32／UInt16 文件对照逐位一致。更新后的 `PhaseGridProbe.vcxproj` 分别用默认 Ramp type 0 和 SSSSS 尺度 type 2 通过 CPU、CUDA、Vulkan 实际 API 运行。Ramp 的 CPU/CUDA L2/peak `1.50859×10⁻⁷`、相对 RMS `1.31197×10⁻⁷`，CPU/Vulkan 分别为 `4.14254×10⁻⁷` 和 `3.60263×10⁻⁷`；type 2 的对应值为 `1.2442×10⁻⁷`、`1.15407×10⁻⁷`、`1.04706×10⁻⁷`、`9.71208×10⁻⁸`。
- 自动相位对齐后的 800³ UInt16 全卷以同一 240 帧 RAW 完成。输出 `tmp/vg-sssss-800-u16-auto-phase.raw` 为 1,024,000,000 字节，SHA-256 `3914FC9F400DB5ADD4542E74DCD3F2BEE7C68C2E98CE3328945F060AF00A7520`；最小值 0、最大值 65535、均值 5972.3、非零体素 `483,710,915`，UInt16 自动窗 `[0, 4.347578]`。该文件与前一版选择 phase 候选时的 800³ 输出逐字节一致。此前 type 2 未相位对齐的严格边界输出哈希为 `07A72B78356CD26C4C82E6B1DA9F2312F5F50F40B52392C04FF40E1EB5F4BC1E`。
- FFT padding 继续采用 `nextPow2(idealWidth)` 以匹配 SSSSS 离散滤波长度。3072 列时两边均为 4096 点；VG 理想宽度为 5000 列时自然选择 8192 点。更换到 2×padding 的隔离实验虽可减小周期卷积的边缘回绕，但对 3072 列参考数据会引入 R4 差异，因此没有作为 SSSSS 对照方案或本轮生产改动。

### 2026-12-24：森林球算法互操作、统一抓球参数与标定同步

- canonical 模型固定为 forest_multidomain_pseudo.onnx，SHA-256 为 8CE8064F0173B9B16C751BE0CB679792CE48797D582F30F0EDEBEBACE506B38A。三组投影共用 heat 阈值 0.45、NMS 9、候选上限 32、半径 20–104 px、质量下限 0.001 和圆缘拟合 RMS 上限 3.5 px；森林球侧 gradient 上限 0.095 也在各域共用。运行目录中仍留有历史 a_direct_forest_direct_bandneg.onnx 文件，但 BallDetection 运行入口硬编码加载 forest_multidomain_pseudo.onnx，不加载或按投影切换 a_direct。
- CalibPage 使用全局 ROI 状态，初始全幅，切换不同尺寸投影时继承并裁剪边界。半径范围也是全局共享状态。候选仅按 Y 排序，沿用既有 ballIndex 语义。质量大于 0.001、有限坐标及半径的低置信候选可保留参与后续筛选。
- 端到端验收使用用户给出的标靶 JSON、原始 CSV、B 工位标靶目录以及 `新标定\靶`、`新标定\球` 两组投影。靶和球的 RAW 均为 3072×3060×360 UInt16；B 工位 RAW 为 3072×3072×360 UInt16。JSON 有 4 个 `CalibBalls` 点，原始 CSV 有 20 组 XYZ 坐标。
- 检测模型、阈值、NMS、候选上限、质量门限、精修与半径筛选以及 ROI 必须是所有投影共用的一套配置，禁止按球、靶或 B 工位分组调参。Forest 与 VGProMax 已通过项目会话同步并确认同一 canonical 模型和全局参数。已确认输入配对：`新标定\球` RAW 使用软件默认双球心距 `5.3839 mm` 并取 Y 上下两个球心；`新标定\靶` RAW 使用 CB1002 四点 JSON；B 工位 RAW 使用完整 20 点 CSV。JSON 与 CSV 分别描述不同标定目标，不互相替代。
- 森林球历史 scale4 按域 gradient 上限及 pseudo-label 召回不计入本产品验收。当前口径只认 canonical C++ 配置及本仓全帧/API 证据。
- 标定目标加载器新增三行 XYZ CSV，支持 1–32 个点，列序直接作为 ballIndex，未声明单位按 mm。JSON 4 点与软件默认双球距离 5.3839 mm 分开处理，四球 RAW 双球模式不从 4 点 JSON 推导距离。CSV 默认保留全部 20 点；只有用户显式选择可见标靶编号时才允许按该子集标定，页面必须显示实际选中的 CSV 点号与数量，不能隐式截取前 N 点。
- canonical 三组全帧回归使用更换前保留的实际应用 DLL `validation/page-loader-apply-current/predeployment/BallDetection.dll`（SHA-256 `303E06181C8BD5A223821274EF5BCE73AA2B8B94454FE27A32089DCC7259F451`）及其部署模型（SHA-256 `8CE8064F0173B9B16C751BE0CB679792CE48797D582F30F0EDEBEBACE506B38A`）重测。球：360 帧、1442 候选、20–104 px 后筛 1441；靶：360 帧、2712 候选、筛后 2649；B 工位：360 帧、3870 候选、筛后 3799。三组 API 错误数为 0、半径均有限，tight/padded stride 首帧结果完全一致。探针源码、产物及日志位于 `validation/final303e/`。
- 当前源码 Qt 6.12.1 页面回归已覆盖正常 JSON/CSV 文件加载、非法/重复/越界靶点编号拒绝、三组真实 RAW 全帧标定和 ReconPanel 参数应用。最终 DLL 83FC/7E40 页面断言为独立加载/应用及距离矩阵子集 22/22、靶 31/31、球 30/30、B 工位完整 CSV20 稀疏几何 36/36、B 工位显式 ID 1–10 子集 38/38。靶 1,440 样本 RMS 0.358195791 px，球 720 样本使用默认 5.3839 mm 球距、RMS 0.128723068 px。当前 DLL 的独立稀疏 API 探针 19/19，XYZ 和完整 20×20 距离矩阵均用 3,799 个 ID 1–12 观测成功，13–20 样本数为 0。全套结果见 validation/page-loader-apply-current/。
- 球 RAW 零基 frame index 1 的 API 原始输出包含 4 个有效球和 1 个 quality 0.000565 的 low-confidence 热图弱峰。该弱峰已被标定 quality floor 排除，先前仅因预览绘制原始候选而显示为额外圆。CalibPage 现改为用与标定相同的 filteredCandidates 绘制预览，原始 frameCandidates_ 仍保留用于诊断。此修复不改模型、阈值或跨投影参数，证据见 validation/page-loader-apply-current/ball-frame2-displayfix.md。
- B 工位最终物理映射将可见轨迹按原始 CSV ID 关联。最终页面样本覆盖 ID 1–12，其中 ID 1–10 为高覆盖初始化轨迹，ID 11、12 为部分可见轨迹，ID 13–20 保留在完整刚体几何中且样本数为零。最终观测计数为 355,359,360,360,360,360,360,360,360,351,167,47,0,0,0,0,0,0,0,0。Forest 侧没有人工 physical-ID 文件，映射依据稳定轨迹、投影几何和校准残差检验建立。
- 更换前应用 DLL 303E 对 B RAW 的独立 360 帧运行同样得到 3,870 个候选；与 Forest 保存的 `final_centers.csv` 对照，3,825/3,870 对原始中心相差小于 5 px。另 45 个不配对候选均不符合共享输出规则，其中 39 个为 truncated、6 个为 low-confidence；41 个半径超出 20–104 px、40 个 quality ≤0.001、8 个中心越界，类别可重叠。应用相同规则筛选后得到 3,799 个可接受中心，全部可在 Forest 保存坐标表中找到 5 px 内的对应中心，误差 median `0.1205 px`、P95 `0.4969 px`、max `3.5726 px`。这个对照使用 Forest 已保存的最终中心 CSV，并非现场重放 Forest DLL。应用 DLL 侧追踪到的 10 条主轨迹每条有 351–360 个观测；345 帧含有全部 10 个映射目标。仅提交这 345 个完整帧、共 3,450 样本，实际 `Calib_RunMulti` 返回 status 0，旋转方向 1，RMS `0.942685 px`、maxAbs `3.620376 px`、SDD `818.833605 mm`、SOD `78.913234 mm`。
- CalibPage 支持靶点 CSV ID 输入，空白默认全选，允许显式选 1–10 子集。最终默认全 20 点模式保留完整 CSV20 几何，通过 Calib_RunMultiSparse 对 360 帧内 ID 1–12 的 3,799 个观测求解，RMS 1.005082500 px、maxAbs 4.903342715 px，ID 13–20 保留几何且样本数为 0。显式 ID 1–10 模式同样使用完整 CSV20 几何和 Calib_RunMultiSparse，使用 345 个完整核心帧、3,450 个样本，RMS 0.942685421 px、maxAbs 3.620375944 px。两种模式的样本均逐点匹配稳定轨迹证据，坐标差为 0，并成功应用到 ReconPanel。全 20 点和显式子集页面探针分别 36/36、38/38。
- 当前 CalibPage 和稀疏 Calib API 已通过 Release|x64 Vulkan 构建，最终 EXE SHA-256 B4E8A9CBF7E74AB89BA7B7DED8E1D7E52B1FAEEBE7BB2F6169CAE778AC62B216，BallDetection.dll SHA-256 83FC88C676AF2C02D7BCAE97649C4120AE5724D0A142A3BD9E74FAF9491C9150，Calib.dll SHA-256 7E40F3E57E9172DB1556A8AF682FC401989B9BBCA216DBFD56BE122614211388，模型 SHA-256 8CE8064F0173B9B16C751BE0CB679792CE48797D582F30F0EDEBEBACE506B38A。完整 Release 构建日志见 validation/page-loader-apply-current/app-build-sparse-final.log。当前运行目录包含 83FC 检测 DLL 和 7E40 Calib.dll。历史 303E 三组 detector 候选全帧扫描仍只归于 303E，当前 83FC 与 7E40 组合完成了三组全帧页面标定回归。

- 最终运行目录中的 83FC 检测 DLL、7E40 标定 DLL 与 canonical 模型已完成三组当前源码页面全帧标定及 ReconPanel apply 回归。球 720 样本 RMS 0.128723068 px/最大残差 0.594849852 px/30 断言；四球靶 1,440 样本 RMS 0.358195791 px/最大残差 3.256100546 px/31 断言；B 工位完整 CSV20 几何、稀疏观测 ID1–12 共 3,799 样本 RMS 1.005082500 px/最大残差 4.903342715 px/36 断言。B 明确 ID1–10 子集兼容路径 3,450 样本 RMS 0.942685421 px/最大残差 3.620375944 px/38 断言。四项 apply 均通过，结果及 per-ID 样本计数见 validation/page-loader-apply-current/final-runtime-page-regression.md。
- 随后源码硬化重新完成 Release|x64 增量构建。当前产物 SHA-256 为 EXE `8B151CF41DFFB65F56969A33D49D592DF03591627C35CA959B55E608A6C6A15A`、BallDetection.dll `75A7C31E4C8E6CE4C6A52FFAC3333AE2774428BB69BC76BAA72E9BFF144AFCCA`、Calib.dll `3425D24758E55BEEA37D06F26E07167ED57B43D1098E32B59863C47F3E78A71E`，模型仍为 `8CE8064F0173B9B16C751BE0CB679792CE48797D582F30F0EDEBEBACE506B38A`。本次硬化包括释放投影时清空画布和投影灰度窗口、按统一 3.5 px 圆缘 RMS 筛选标定候选、让轨迹拟合使用实际投影帧数，以及保留 OpenCV 内存错误的 OUT_OF_MEMORY API 状态。当前 DLL 360 帧双球回归为 360/360 帧读取成功、0 API 错误、1,442 候选（1,439 valid、2 low-confidence、1 truncated），tight/padded stride 首帧结果完全一致。`validation/page-loader-apply-current/` 中的 83FC/7E40 页面哈希仍是前一轮页面回归的历史产物。

### 2026-12-18：多检帧按排序选取标定输入

- 多球模式将检测球心按 Y 排序，取球靶 JSON 指定数量的前 N 个球心输入标定。双球模式取排序后的第一个和最后一个球心。多检帧参与标定，所有候选继续显示，额外球心保留在检测结果中。少检时整序列停在该帧，等待调整参数后重检。
- 页面 smoke 的 121 项断言全部通过，程序及 wrapper 退出码均为 0。覆盖四球靶五候选取前四、双球多候选取上下极值、少检暂停与重试，以及检测期间预览。隔离 Release x64 增量构建退出码为 0，产物位于验证输出目录。证据位于 `validation/calibration-mode-overcount-20261218`，本轮为隔离验证。
- i7-13700HX 上以当前 Release `BallDetection.dll` 测真实 UInt16 首帧，尺寸 3072×3060，整图 ROI，半径 55–110 px，边缘 RMS 上限 3.5 px，候选上限 32。一遍预热后五次调用分别为 315.143、315.957、335.055、324.540、310.361 ms，中位数 315.957 ms，每次检出 3 个候选。计时范围是同步检测 API，文件读取和页面预览转换另计。当前应用每帧由一个后台 QThread 调用检测，序列逐帧执行。OpenCV 配置线程数为 24，探针以 1 ms 间隔观测到进程线程数峰值 14，其中包含运行时和测量线程。性能及线程证据见 `validation/ball-detection-timing-20261218/timing-verified-final.json`。
- 移除球心 Y 相同时按 X 次级排序的逻辑，双球和多球候选只按 Y 坐标排序。Y-only 版本页面 smoke 121/121 通过，隔离 Release x64 增量构建退出码为 0，PE 审计确认 EXE 不直接导入 OpenCV。证据位于 `validation/calibration-mode-overcount-20261218/release-build-y-only-evidence.json`、`page-smoke-y-only` 和 `pe-audit/VGProMax-y-only.json`。
### 2026-12-18：检测期间预览和逐帧球缘显示

- 未缓存的当前帧在 UInt16 预览图生成后立即显示，检测线程继续运行时画布保持当前帧图像，页内进度条保持可见；检测完成后叠加拟合球心和半径。整序列处理保留前一完成帧，准备新帧期间继续显示；切到下一帧前同步绘制已完成帧的圆标记。
- 页面 smoke 为 `121` 项通过、`0` 项失败，测试程序和 wrapper 退出码均为 `0`。回归覆盖工作线程运行中实际显示新帧的 `Grayscale16` 图像及进度条，并用 Paint 事件确认自动序列的已完成帧在下一帧前真实绘制。日志、退出码和两张实测截图位于 `validation/calibration-live-preview-20261217/page-smoke`。
- 隔离 Release x64 增量构建退出码为 `0`，实际可执行文件仅写入 `validation/calibration-modes-20261217/release-build-verified-final/bin/VGProMax/Release/`，未部署到正式产品目录。六个 PE 的导入表及延迟导入目录审计通过，只有 `BallDetection.dll` 导入 OpenCV，所有六个 Delay Import Directory 均为空。构建日志记录 2 条来自 OpenCV 头文件的 C4864 警告、0 个错误。完整构建及 PE 证据位于 `validation/calibration-live-preview-20261217`。

### 2026-12-17：保留传统 UInt16 球缘检测，移除分割网络

- 产品检测器放在独立 `BallDetection.dll`，直接读取原生 UInt16 像素，使用 OpenCV 4.12.0 搜索圆缘候选，再通过帧内边缘点拟合和对跖 UInt16 梯度拟合确定圆心，输入不转换为 UInt8。只有 `BallDetection.dll` 链接 OpenCV，VGProMax、`Calib.dll`、`FDKRecon.dll`、`VolumeSlice.dll` 和 `AutoSliceLocator.dll` 不直接依赖 OpenCV。模块以 C ABI 交换 UInt16 输入和候选球心。
- 球检测预览嵌在标定工作区，按原图坐标标出拟合圆、半径、球心和检测 ROI。双球与多球模式都自动将检测结果按 Y 排序，标定接口仅收到球心坐标和几何/球靶数据。多球模式解析 SSSSSWinApp 的 `CalibBalls` XYZ 或球间距离矩阵，保留文件编号顺序。2026-12-18 起，多球只传排序前 N 个球心，双球只传最上和最下两个，多检帧参与标定。两种模式的整序列检测都在少检帧暂停于该帧，参数调整后可从该帧重试。后续重试继续补检前面的未检测帧，缓存的少检帧也不会被跳过。页面保留同帧候选显示和单帧 CSV 导出。标定可将其使用的像元尺寸和扫描参数连同几何值应用到重建参数，重建执行期间拒绝应用新几何。求解在工作线程执行，取消会丢弃结果，但正在执行的标定调用会自然运行结束。输入更改后旧结果不会应用。
- `Calib.dll` 增加兼容旧双球入口的多球 XYZ 与球间距离矩阵入口，接收原始帧号、靶点索引和球心像素坐标。该模块不读取图像也不链接 OpenCV。距离矩阵以 double-centering 和 Jacobi 特征分解恢复刚体形状，并对原始矩阵验证刚体重建误差。
- 四分之一分辨率粗筛输入由原生 `CV_16U` 转为 `CV_32F` 后拟合；已通过的粗筛候选会放大坐标并返回，只有粗筛失败候选会走全分辨率 UInt16 径向/对跖细化。因此，接口使用原生 UInt16 且没有 8 位量化，不能表述为每个最终圆心都经过原分辨率 UInt16 细化。真实标注序列的召回率与全分辨率细化后的逐帧精度需按产品 smoke/目标 CSV 单独核实。
- JSON 解析器 45 项测试包含读取参考工程原始球距矩阵。最终页面 smoke 为 113 项通过、0 项失败，覆盖双球/多球计数、暂停与重试、缓存帧补检顺序、重试时预览线程竞态、UInt16 暂停画面、异步求解、软取消、输入 revision、防陈旧标定结果和重建运行期间拒绝应用。Calibration API 59 项通过，覆盖原双球 ABI、XYZ/距离矩阵新入口和 FDK 几何映射。隔离 Release x64 全量重建和最后的标定页增量重建均通过。PE 导入审计确认只有 `BallDetection.dll` 常规导入 OpenCV。完整证据位于 `validation/calibration-modes-20261217`。这些合成及模块级测试不代表真实完整投影序列的检测准确率通过，也没有部署到正式产品目录。标定求解软取消不打断底层同步 API，窗口销毁会等待正在运行的求解自然结束。
- 独立 UInt16 合成测试运行 `30` 项、通过 `30` 项、退出码 `0`。覆盖同一个高 8 位强度桶内的 UInt16 对比差、ROI、重叠排除、取消与无效输入。投影检测预览 smoke 最终为 `29` 项通过、0 项失败、退出码 `0`，覆盖双帧导航、总帧数和 `Grayscale16` 显示、参数编辑与重检、半径过滤、CSV 导出，以及切换投影或关闭窗口时完成中线程回调仍排队的生命周期场景。
- 隔离 Release x64 整包构建、球检测 DLL 35 项 C ABI 测试、30 项 UInt16 算法回归及合并标定页 smoke 结果记录在 `validation/ball-detection-module-20261217`。Release 只写入验证目录，未部署到工作区产品目录。
- 先前的 360 帧检测扫描有 `1,277` 个候选与 `1,266` 个历史参考球心匹配，`108` 个参考球心未匹配，另有 `11` 个未匹配候选。`708` 个外侧用户索引球心标记中有 `707` 个误差不超过 `1 px`。参考球心来自既有检测标签而非独立实物真值，未据此断言全部中间球均已检出。该历史扫描不代替本轮两种用户界面模式验收。

### 2026-12-16：历史网络分割与球心序列实验评估

- 标注产品和 `BallCircleFit` 均已移除 t−2…t+2 的五帧候选均值。候选中心在每帧 UInt16 圆缘拟合后保持为帧内位置，跨帧关联仅负责候选关联和轨迹恢复。
- 生产圆检测器移除了新增的 3×7 对跖径向后备拟合。该后备分支在 `344` 个未训练标注帧的 `1,315` 个伪标签上，对 `1 px` 门槛内的匹配数由 `1,240` 增至 `1,244`，最大标签偏差由 `3.337 px` 降至 `2.845 px`。360 帧中仍均为四个已精修候选，每个观测帧的已标注目标均能以 `15 px` 匹配距离找到候选，另有 `61` 个候选落在可用伪标签之外。后备分支消融对两个探针共用原始 RAW、标签、网络训练帧及序列流程，仅关闭该径向救援段。
- 实测 RAW 为 little-endian UInt16 `360×3060×3072`，SHA-256 `34DBCD43679F4CFDDDDB96CEE13877721EE312544CD20901DAE1DC47E5FA310B`。探针使用 16 个训练帧 `0,23,47,…,335,359` 和另外 `344` 个评估帧。评估参考包含 `1,315` 个历史算法球心，不是独立物理真值；其中 `40` 个未训练评估帧的参考球数少于 4。逐帧四候选计数不能证明候选均对应实物球，也不能核实这些参考未覆盖的中间球。
- 外侧两个球另用用户索引 TIFF 中的整数像素十字核验。关闭后备分支后，`708` 个标记球心中 `655` 个在 `1 px` 内、`53` 个超过 `1 px`，平均误差 `0.552 px`，最大 `2.684 px`；未训练帧的 `678` 个点中 `626` 个在 `1 px` 内。启用/关闭后备分支的两个匹配回放在这些外侧点上的结果相同。旧版较早的 extent-gate 候选对照中 `700/708` 个点在 `1 px` 内，但该 CSV 来自不同日期和代码版本，不能将其当成同代码单因素基线。
- 同一回放前后重复计算旧五帧均值时，`1,440` 个候选中的中心位移均为零，旧均值未能解释当前超差点。配对候选、探针日志和分支消融汇总保存在 `validation/variable-track-count-closeout-20261216/paired-candidates-diagnostic-20261217`、`paired-candidates-no-gradient-radial-rescue-20261217` 和 `rescue-ablation-comparison.json`。
- 删除后备分支后，隔离 Qt `Release|x64` 构建退出码为 `0`，独立 `BallSegmentationTests` 的 `110` 项断言全部通过，完整序列对比探针构建退出码为 `0`。隔离发行程序位于 `validation/variable-track-count-closeout-20261216/application-release/bin/VGProMax/Release/VGProMax.exe`。它未部署到工作区 Release 路径，也没有完成真实 GUI 标注页操作验收。
- 这一轮修复移除了已证实会偏移部分中心的后备分支，但全帧逐球 `≤1 px`、中间球独立真值及产品界面结果仍未通过验收。
- 192 条 UInt16 圆缘采样射线的隔离 A/B 已完成。两份全新源码探针分别固定 96 和 192 条射线，训练帧、RAW、标签和其余流程完全相同。96 条射线为 `1,288/1,315` 个训练外伪标签在 `1 px` 内，360 帧均为四个精修候选。192 条射线为 `1,277/1,315`，13 帧出现未精修候选，故未接入产品。随后测试了“192 失败回退 96”，结果逐候选等同 96 基线。干净 A/B 产物位于 `validation/variable-track-count-closeout-20261216/angle-density-clean-pair-20261217`，回退探针位于 `final-source-probe-current-window-filter-five-frame-192-fallback-20261217`。两次探针运行退出码均为 `0`。
- 192 射线验证同时暴露了重叠合成用例的边界。当前测试保留“重叠区域只输出有 UInt16 边缘支持的中心”断言，允许两个球在合并区域被跳过，这与产品对复杂重叠场景的覆盖约定一致。当前 `BallSegmentationTests` 为 `114` 项通过、0 失败。
- 真实对话框离屏烟测使用仓外 `256×256×3` 原生 UInt16 合成投影，已通过框选、训练、进度条、模型接受、换帧及候选 CSV 按钮启用。临时目录中的较早 `ball_centers.csv` 与产品格式一致，两个合成圆心误差为约 `0.0085/0.0050 px`，但该文件没有对应运行的源码、stdout 或退出码收据，不能当作可复现 GUI 退出证据。后续自动关闭保存对话框的尝试挂起并已停止。

### 2026-12-14：重建与 MPR/3D 单份体数据共享

- CUDA FDK 直接将全分辨率 Float32/UInt16 输出写入 Vulkan 创建的共享缓冲；共享缓冲先于 FDK session 工作区分配，按设备显存预算和分配结果优先使用设备本地内存，失败时尝试 CUDA 可映射、Vulkan 可导入的系统内存。设备 Float32 以共享缓冲作为累加卷并原位定标，仅在单次 CUDA launch 的 Z 体素上限要求时分 slab；系统内存 Float32 回退使用有界 CUDA slab 后写回同一缓冲；UInt16 按可用显存规划小于全体深度的 Float32 slab 转换至共享结果。MPR 直接借用相同 CUDA/Host 地址，3D 视图通过 Vulkan buffer device address 采样相同缓冲，并以跨 API semaphore 交接读写所有权。
- 共享输出分配在资源析构期增加 Vulkan 异常清理。文档补充体素载荷大小与系统内存访问性能限制。
- 验证：`VGProMax.slnx` Debug CUDA+Vulkan 整包构建成功；CUDA 开启、Vulkan 关闭的 Debug 整包构建成功；`scripts/Test-ModuleBoundaries.ps1` 与 `git diff --check` 通过。RTX 5060 上另以短时临时烟测执行了 8³ FDK Float32/UInt16 重建，覆盖 `cudaMalloc` 和 CUDA 映射主机缓冲，再分别创建 CUDA/CPU `VolumeSlice` 会话并成功提取 XY 切片；输出类型、地址、字节数与有限非零样本均检查通过。该烟测不是生产 Qt/Vulkan 3D 流程，真实 Vulkan 导入、受控显存不足触发系统内存后备及大体性能仍待验收。

### 2026-12-13：VolumeSlice CPU/CUDA/Vulkan FP32 几何

- `VolumeSlice` 的 CPU、CUDA 和 Vulkan Compute 提片统一改用 FP32 坐标几何；厚层 Mean 使用补偿 FP32 累加。通用 `MprCore` 的双精度实现保持不变。Vulkan shader 不再含 Float64 SPIR-V capability，也不再枚举或启用 `shaderFloat64`。
- 验证：CUDA + Vulkan `Release|x64` DLL 构建成功，SPIR-V 通过 `spirv-val` 且无 Float64 类型。RTX 5060 上以 `5000×128×64 UInt16` 合成体、`512×512` 输出比较旧 FP64 DLL 与新 FP32 DLL；典型中心单层 CPU/CUDA/Vulkan 端到端中位数分别约 `8.2/1.0/1.6 ms`，约快 `1.08/1.17/1.09×`；中心 64 层 Mean 约 `472.7/2.5/2.5 ms`，约快 `1.25/4.43/4.87×`。测试仅为合成样本，不代表生产数据或设备矩阵。
- 典型中心测试中，FP32 对 FP64 的 Float32 输出最大绝对差为单层 `0.0117`、64 层 Mean `0.0039`、64 层 Maximum `0.0117`；UInt16 最大差均为 `1` 级。测试的 CPU 与 CUDA 输出逐像素一致，Vulkan 与它们存在小幅 Float32 舍入差异。
- **边界风险：**额外近边界 slab 测试观察到一个采样点被 FP32 舍入到体数据范围内／外，Mean 输出最大差约 `679` 个灰度单位；体外值按 `0` 参与归约，因此边界附近不能沿用中心测试的 `0.0117` 误差预期。生产端对照尚未验证，发布前应重点验收贴边切片和厚层视图。

### 2026-12-11：Qt Vulkan 呈现候选运行库验证

- Qt 6.12.1 `QVulkanWindow` 候选补丁运行库已打入独立 QA 包并完成包内模块矩阵。Intel UHD 770 同队列、RTX 4060 Laptop 同队列及分离队列，各覆盖 1× 与 4× MSAA。六组均完成 80 帧、交换链缩放和两次抓帧，`VUID-vkQueueSubmit-pSignalSemaphores-00067`、WAR、WAW 及验证错误均为 0。相同配置的 Qt 官方运行库对照出现 21–43 条验证错误，并复现 `00067`。
- 基准 QA 包中的应用确认 Vulkan 设备初始化、主窗口构造和 MPR 首帧正常。新 MSBuild 部署接线生成的 QA 包也已通过投影页 UI Automation 验收，导入 `90×30×3 UInt16` 合成 RAW 后切换帧 `1→2→3→2→1`。启用 Vulkan 验证层与 screenshot layer 时，从交换链截图读回三个色带的 RGB 值依次为 `0/128/255`、`255/0/128`、`128/255/0`，与各帧输入一致。日志共 165 行，`00067`、VUID、验证错误、警告、WAR、WAW 和同步 hazard 均为 0；业务日志记录导入完成及 `shutdown.completed(value=0)`。截图哈希及 Vulkan 日志位于 `validation\qt-present-wired-projection-20261211\validation-enabled-visible`，关闭及导入日志位于新 QA 包 `log/`。
- 新 QA ZIP 位于 `releases\qa-qt-present-wired-projection-20261211\VGProMax-QtPresent-WiredProjection-20261211.zip`，SHA-256 为 `2DCE2FE56833B107585D8A0BDF627876D1D71AE192574FF0CE3CF5C1DBDA367A`。包内 `VGProMax.exe`、`Qt6Gui.dll`、`platforms/qwindows.dll` 的 SHA-256 分别为 `A690D69524B91505A000086390C5B556B06F7493D333448064F2D78108B8B333`、`B8445CA280028063774B35015D9BE1D100AC950C4C410671D8B10B39CA911D19`、`A458A306015EE865FBCB5E0F5E1CC60608C031FD976E6F9A5B8C3DF9FFDED329`。六配置同步矩阵仍使用基准包中的同哈希 Qt 运行库，结果位于 `validation\qt-present-current-20261211`。
- `VGProMax.vcxproj` 的 Release 部署目标现接受可选 MSBuild 属性 `VGProMaxQtPresentRuntime` 并传递到运行库部署脚本。未指定时属性为空，默认部署行为保持不变。隔离 Release 整包构建通过，产物位于 `x64\qa-qt-present-candidate-20261211\Release\`，EXE SHA-256 `A690D69524B91505A000086390C5B556B06F7493D333448064F2D78108B8B333`，`Qt6Gui.dll` 与 `qwindows.dll` 哈希为候选清单中的 `B8445CA2…D19` 和 `A458A306…D329`。用其制作的独立 QA ZIP 位于 `releases\qa-qt-present-wired-projection-20261211\VGProMax-QtPresent-WiredProjection-20261211.zip`，SHA-256 `2DCE2FE56833B107585D8A0BDF627876D1D71AE192574FF0CE3CF5C1DBDA367A`。隔离构建和包清单证据位于 `validation\qt-present-current-20261211\isolated-msbuild`。
- 以上均为隔离候选验证。默认 Qt SDK、默认 Release 运行库和正式发布包尚未替换，当前默认环境问题仍待通过受控构建和发布流程关闭。

### 2026-12-11：主窗模块文件拆分

- 将原集中式 `MainWindowModules.cpp` 按外壳、工作区视图、检查器和模块安装拆成 `MainWindowShell.cpp`、`MainWindowWorkspace.cpp`、`MainWindowInspector.cpp`、`MainWindowModuleInstaller.cpp`。原 `MainWindow.cpp` 继续只负责组合模块，主窗代码中不包含页面实现 lambda。
- 隔离 Release 整包已编译、链接四个新文件。最大文件 `MainWindowInspector.cpp` 为 273 行。

### 2026-12-11：导入体 GPU 切片与 CUDA 设备卷分块

- 导入的主机体数据使用 `UInt8`、`Int8`、`UInt16`、`Int16`、`Float16` 或 `Float32`。RAW 和 TIFF 导入拒绝 `Int32`、`UInt32`。`VolumeSlice` C ABI 仍保留这两个标量枚举，CPU 接口继续支持直接传入这两种数据，GPU 主机上传拒绝。应用创建导入切片会话时依次尝试 CUDA、Vulkan Compute、CPU。GPU 不可用时尝试下一后端，显存不足时使用原主机卷切换到 CPU，其他执行错误由应用报告。
- 独立 `VolumeSlice` 保留四个 C 导出和结构布局。CUDA 和 Vulkan Compute 均可上传主机卷，CUDA 也可借用现有重建设备卷。GPU 以有界二维缓冲分块切片，只同步读回最终 `UInt16` 或 `Float32` 像素。若只有 CUDA 设备卷且切片失败，报告错误并保留设备卷。
- `SliceEnableVulkan` 与 `ReconEnableVulkan` 解耦。Vulkan SDK 头文件与 `glslc` 同时存在时，切片后端默认启用，`SliceEnableVulkan=false` 可关闭。
- 本轮实测覆盖独立 DLL 与应用切片会话。应用回退测试包含确定性内存不足状态注入。真实压力测试在 RTX 4060 Laptop 上将可用显存压至约 64 MiB 后，256³ UInt16 主机卷的 CUDA `Slice_Create` 仍成功，因此没有触发真实 OOM 或 CPU 回退；释放压力分配后显存恢复至基线。设备丢失也未触发，生产桌面完整流程仍待验收。压力证据在 `validation\slice-stress-20261211\cuda-pressure\direct-64m.log`。仓外报告 `validation\vulkan-slice-20261211\VULKAN_SLICE_REPORT.md`。

### 2026-12-10：新增可选 AutoSliceLocator 项目

- `AutoSliceLocator.dll` 已作为可选算法库项目登记到 `VGProMax.slnx`，并建立对 `VolumeSlice` 的项目引用。VGProMax 主应用目前不构建或加载它。
- 当前交付是 DLL 工程与版本／状态查询 API 骨架。按用户决定暂缓自动定位算法。恢复后先确认切片输入、结果坐标契约和模型部署，再安排实现和验证。

### 2026-12-03：MPR 位姿同步与重建采样闭环

- **核心回归通过。** 右键体数据位姿编辑已写回重建参数，并由真实 CUDA GUI 重建使用；重建安装复用旧 preview 的 sampling plane `u/v` 与 rotation，避免仅保留采样中心造成 raster 行方向偏差。
- **实测证据：** 增强 ROI-mask probe 完成 `INTERACTIONS_COMPLETE`，CUDA 后端为 NVIDIA GeForce RTX 4060 Laptop GPU。首次同参 NCC `0.995262`，第二次位姿 NCC `0.997710`，反向 negative-control NCC `0.143963`；正向特征均 `dx=0,dy=0`。
- **交互证据：** 反向位姿后显式恢复 original/submitted pose；恢复后 offset `[1.2500,-0.7500,0.5000]`、rotation `[5.0000,-7.0000,11.0000]`。left drag/zoom 后参数保持不变。crosshair/ROI 固定映射的 probe 图像与 mapping 检查完成。
- **遗留非核心契约：** `CONTRACT_FAILURE_COUNT=2`，仅为 `empty-XY` ROI 可见性与 body-reset 自动复位契约；probe 已 record-only 并保留实际 pose 日志，未放宽 NCC 或 negative-control 判据。证据目录：`test-results\reconposeroi\worldpoint-enhanced-e2c7e0990299420ab29153af76f87841`。

**2026-12-01 历史发布记录：** 隐藏直方图窗限竖线及描边的版本在该日完成本地发布。不显示端帽、两条窗限竖线或其描边，不画替代线；蓝柱、橙色映射折线和手动调窗保留。该版本的 CUDA Release 哈希为 `C7571A04…044DE31F`，替代仅去端帽版 `346E08C5…97297281`。

**11 月 30 日手动调窗版的历史发布收据记录替换三份 EXE，第三份对应当时的 CPU-only 配置。** 本节保留 CUDA Release 与 CUDA Debug 的哈希记录。该发布包沿用上一批 FP32 `FDKRecon.dll`（`9793BDE6…8695B`）和当时的 `VolumeSlice.dll`。旧 FDK `B0664DB8…23058` 只在仓外历史归档。部署 DLL 的合成小样及两组旧／新 DLL 性能对比均属上一批。物理桌面操作、默认包用户大 RAW GUI 和真实压力 OOM 仍未验。外部明场可选。实体鼠标／资源管理器实拖未验，窄窗底栏容量摘要待优化，默认 Qt 仍有 `00067`。

单卷替换与真实读取进度已实现并通过独立验收；**该历史专项不作发布验收**。新规则取代上一轮“整卷候选全部就绪再替换”的承诺：文件选择或预检取消、失败时保留旧卷；即使预检通过，GUI 实际退役前取消也保留旧卷。正式读入或 FDK 分配前须完成退役；退役后取消或失败留空，不回滚。该轮最终桌面仅计 SHA-256 为 `FADED7…` 的冻结 Release EXE，不是后续 CUDA 设备体构建。读取进度验收通过，**全程无卡顿未通过**。Ampere 随后的仓外同版 Release 分段测量确认，所测夹具从 `88%` 到控件 `100%` 的主要耗时是 GUI 整卷范围扫描；已确诊，未优化。

上一轮主应用 CPU/Host 切片接入及源码、应用模块边界已完成并归档。Linnaeus 的隔离默认 CUDA `Release|x64` 整包、回归及 RAW/CPU FDK 桌面验证，与 Pasteur 随后刷新原工作区默认 x64 Debug、Release 产物分开记录；它们不是本轮单卷策略的验收证据。Qt 交换链 `00067` 在开启验证层时仍复现，是未关闭的呈现同步问题。

此前真实投影的正式 FDK DLL 本地强制 CUDA 重建已由 Hooke 完成，未将整卷导出到 Host 或交 GUI 重载；Hegel 独立复核首批真实 360 帧的 GPU 统计与回读记录。Ampere 已移除 GUI 的第二份完整投影栈并通过专项验证；Linnaeus 已实现并自测 FDK 的可选严格设备驻留要求。Curie 已将同卡 CUDA → Vulkan 真实 3D 并入 `Volume3DCanvas`，独立真机专项通过。

Russell 已完成主窗口 CUDA 驻留、切片、二维呈现与设备体退役接线，隔离小体专项通过；Pasteur 完成 CUDA Release、Debug 构建并通过 `VolumeSlice` CUDA 专项。**该批已归档并停止。真实 360 帧仅正式 FDK DLL 的 GPU 诊断通过，经 Hegel 独立审计；当批冻结 Release（EXE SHA-256 `883EEB…`）的真实大投影物理 GUI 端到端未验收。** Linnaeus 在物理 `Esc` 停止信号后未续跑。后续仅在用户明确允许继续使用桌面后复测，不将 DLL 诊断、组件专项或旧仓外原型计为生产 GUI 证据。Qt `00067` 仍未关闭；Vulkan Compute FDK 仍不可用。

**协作约定：** 按用户指定，手动灰度直方图本批子代理使用 GPT-6.2 Astra low。主会话只派单、跟进和汇总，不直接修改文件或执行验收；修改、构建、测试和技术核对由子代理执行。偏离既定路线前须请用户确认。各项证据只署实际执行者，历史批次保留原模型和署名。

## 一、项目进度

| 模块 | 当前状态与依据 |
| --- | --- |
| 数据导入与依赖 | RAW 自读、libtiff 直读 TIFF，接受 `UInt8`、`Int8`、`UInt16`、`Int16`、`Float16`、`Float32`，拒绝 `Int32` 和 `UInt32`。主项目使用 `Tiff.props` 对接仓库根目录 `external/` 中由 Git 忽略的依赖缓存。 |
| 单卷替换 / 真实读取进度 | **已实现并独立验收。** Hegel 的冻结白盒与 Linnaeus 的最终版桌面验证覆盖退役顺序、取消和失败边界，以及真实读进度。以 GUI 实际退役为界：之前取消保留旧卷，之后取消或失败留空；正式读取或 FDK 分配不得先于退役，不允许不同体数据集共存。全程无卡顿未通过，该次加载专项不含发布验收。 |
| 加载尾段实测 / 真实投影 FDK | **尾段已确诊，未优化；正式 FDK DLL 本地实测已完成。** 所测夹具 `88%` 到控件 `100%` 的主要耗时是 GUI 整卷范围扫描。Hooke 用 `UInt16 3072×3060×360` 真实投影完成强制 CUDA 流式六球 ROI 重建，结果留在显存，未导出 Host 整卷；Hegel 独立复核首批 GPU 统计及 4 次 D2H。缺实测明暗场，本次不作定量标定；不计为新 GUI 或 `VolumeSlice` 通过。 |
| 新 GUI / 投影输入所有权 | **消除双投影栈已实施，Ampere 专项通过。** 兼容 RAW 使用单个只读 Host 文件映射；预览与任务共享只读 `AppProjectionInput`，同一投影数据地址传入 `Recon_Run`。本轮 Anscombe 修复测试替身后，原所有权回归通过；不代表真实 360 帧的生产 GUI 导入已验收。 |
| FDK 严格设备输出 | **既有公开契约不变；已随 FP32 版交付。** `Recon_RequireDeviceOutput` 仅允许 CUDA 完整驻留的 `Float32` 输出，无法满足时报错，不降级到 Host/slab；未启用时保留 Host/slab 路径。新版 FDK 驻留只保留一份体积缓冲（`4 B/体素`，不含工作缓冲和应用显示表示）；重复 getter 不二次缩放。 |
| FDK FP32 反投影分批 | **上一批已完成本地发布；本批沿用默认 CUDA DLL `9793BDE6…8695B`，未替换。** 独立 CPU／CUDA 数值门禁、公开契约 `14/14` 和生产应用源码同卡小样通过；旧 FP64 候选作废。两组 RTX 4060 Laptop 合成性能不外推用户大 RAW。 |
| 应用内重建、等比显示与参数弹框 | **分段专项与回归通过。** Darwin 独立复核三项参数边界；Ampere 修复并通过旧面板回归；Linnaeus 验证真实 RTX 小体至 `setSlice`，Hegel 验证 Intel／RTX 等比绘制。范围、证据与剩余风险见 11 月 30 日专项。 |
| 外部明场（当前版本） | **可选，已随默认 Release 交付。** 投影和其他参数有效即可在不选文件时开始；默认 `I₀=65535`。选用、清除、坏文件保留旧卷已见应用离屏小样，32 字段回归通过。 |
| 新 GUI / CUDA 设备体链路 | **Hegel 用生产源码仓外 QA 与候选两业务 DLL 通过同卡小样。** 未切换的隔离桌面上，真实入口 Auto RTX 达 `100%`；应用将原 CUDA 指针借给 `VolumeSlice`，观察到先销毁 Slice 后销毁 Recon。D2H 恰为三张二维切片；同卡 3D 另有一次 GPU→GPU 整卷拷贝。生产 Intel 跨卡、默认包真实大投影尚未验；跨卡仍只允许中转最终二维。 |
| Fluent 2 整窗 / 当前重建入口 | **已交付，分段验收通过。** 「加载投影」→ 右栏「重建」→「重建参数…」→「确定」（只保存）→「开始重建」；外部明场默认可不选。Darwin 的两表单 PNG、Hegel 的隔离桌面记录及 Linnaeus 的 Auto RTX 小样见第五节「Fluent 2 整窗改版」。窄窗右下容量尾部显示待优化，不阻断操作。 |
| 投影／体 RAW 与数值控件 | **已交付，生产表单离屏分项通过。** 投影 RAW 不询问行／列距，按相对方像素预览；不是 `1 mm` 标定。体 RAW 保留 X/Y/Z 体素间距，FDK 探测器标定仍在独立重建参数窗。数值框去鼠标步进，下拉箭头保留。 |
| MPR 缩放、双模式拖动与复位 | **已发布，分段独验通过。** 滚轮按源纹素放大，交点 `8` 逻辑像素内按下左键锁定中心拖动（依所选模式移动切面交点或体数据），中心外左拖仍只平移当前图。右拖保留双模式旋转；统一复位恢复三向。“同时恢复 MPR 自动灰度”是上一发布版行为，不是本批的自动窗入口。 |
| MPR／投影灰度调窗 | **无窗限竖线及描边的手动 Min／Max 版已本地发布。** 在图中选最近的 Min／Max 边界拖动，也可用滑块或输入原值。「自动／手动 WW／WL」切换仅属历史。MPR 三面共享，投影独立；换页、换层或换帧保留窗值，换数据集只初始化对应组，不持续自动调窗。 |
| 拖入 RAW／TIF／TIFF | **较早批次已交付，当前保留；Qt 平台派发与小样加载独立通过。** 五个原生窗中心从 `0/5` 到 `5/5`，普通侧栏通过，四个 RAW／TIFF 小样均达 `100%`。不是系统 OLE 投递或资源管理器实拖验收。 |
| 正式 MPR / Vulkan 2D 与 Qt 呈现同步 | Hegel 在 Intel UHD 770 的实际 Vulkan 回读中验证三色参考线、中心拖动和上一版 WW／WL 调窗，DPR `1.5`／`1.875` 均通过。Qt `00067` 候选运行库已通过独立 QA 包矩阵、MPR 首帧及投影页导入/换帧画面回读。默认 Qt SDK、默认 Release 和正式发布包尚未切换到候选运行库，因此默认环境仍待更新与验收。 |
| MPR 取样 / 厚层 | 方形像素保持物理长宽比；超过像素预算时调整取样步距并显示实际值。UI 单层为 1 层，Mean/Min/Max 为 2–64 个像素层，JSON 保存 `slabPixels`，不再以固定毫米数指定厚层。 |
| 3D | `Volume3DCanvas` 保留真实 3D 纹理及 ray casting。Curie 的 `65×47×31` 真机专项通过：RTX 渲染、隐藏页替换和销毁正常，Intel 不匹配时在分配前拒绝。Hegel 此轮在生产应用源码小样另观测到一次 `110,484 B` 同卡 Device→Array 整卷拷贝、无整卷 D2H；这不是端到端零拷贝，也不单独证明 3D 出图。3D 纹理仍另需 `4 B/体素`；默认包大体积与 Qt `00067` 仍待验。 |
| 投影逐帧预览 | 已接通独立投影页、帧选择和 Vulkan 标量预览。冻结 Release 的最终桌面确认，体数据失败与重新导入保留原投影及帧位置。FDK 输入要求 `UInt16`。 |
| 源码与应用模块边界 | 已完成。上一轮 Linnaeus 对隔离重建的产物确认 `VGProMax.exe` 导入 `FDKRecon.dll` 与 `VolumeSlice.dll`，两个 DLL 无相互 PE 导入、源码或工程依赖，应用不直传模块专有句柄；本轮 Hegel 的冻结白盒再次确认两 DLL 不互依赖。 |
| VolumeSlice / CPU、CUDA 与 Vulkan Compute | RTX 4060 Laptop 上以 page-touch 显存压力实际触发 CUDA OOM。`AppSliceSession` 回退至 CPU，安装成功，`32×32` 切片逐值匹配参考。OOM 后同一 CUDA context 保持异常状态；进程退出后显存恢复，`nvidia-smi` 显示可用 `7956 MiB`。设备丢失及生产桌面完整流程仍待验。 |
| Qt Release 呈现候选 | Qt 6.12.1 拷贝的 Release 候选在 GUI 中按 `1→2→3→2→1` 切换帧，像素正确并以退出码 0 关闭，该运行未启用验证层。另一次运行确认已插入并启用 `VK_LAYER_KHRONOS_validation`，用户在导入路径输入阶段按物理 `Esc` 取消，未完成帧序列或错误计数。Qt 默认 `QtInstall` 已恢复，`QtVars` 解析为 6.12.1。隔离 Release 构建通过，报告 16 个 C4211 和 2 个 MSB8028 警告，0 错误。 |
| Release 构建产物核对（2026-12-12） | 我在本轮于 18:09:23–18:11:27 执行 `Build-And-Run.ps1 -BuildOnly -Configuration Release`。该构建写入共享 `x64\Release` 并替换此前的 FDKRecon、VolumeSlice 和 VGProMax 产物。用户没有明确要求本次协调任务原地替换 Release 输出，我没有回滚。构建后 DLL 哈希为 FDKRecon `D9F7E38996CEB37F27F84DA0F7FF3313BBC2C889D3CC3DAE7A20BCF6EAF67B26` 和 VolumeSlice `F8A813F6B20BD3AFDA6A86A9ECC919B3C71FD92068A54F3073870179178A6E64`；构建后 EXE 哈希为 `C6929E509A161E3FEC9BBAA623B5A7A897726882B1D9D4EA9DB1F18F38A6B2E7`。后续只读核对发现该 EXE 于 19:00:48 再次变化，哈希为 `0157E0916444D49E623F6EAD82BDDB5D9AEE1D25F1FC418D60EB002DE4FA5BA7`，当前来源未核实；两个 DLL 仍与本轮 Release 构建后哈希匹配。未保存构建诊断日志，warning/error 数量未知。 |

## 二、已确认约束

- **UI 与显示：** Qt Widgets 负责交互，Vulkan 负责正式可视化；通过 `QVulkanWindow` 和自定义 renderer 嵌入界面。`MprCanvas` 与 `Volume3DCanvas` 独立；`QImage` 只可保留在兼容或调试接口中。
- **单卷替换（取代整卷候选事务）：** 文件选择或预检取消、失败，旧卷及其显示保持可用；预检不读取或分配候选整卷。预检通过但 GUI 尚未实际退役时取消，也保留旧卷。须先退役旧卷及仍持有旧卷的应用资源，再开始正式读取新卷或进入 FDK 分配阶段（含分配输出体）。退役后如取消或失败，清理半成品并保持体数据、切片和 3D 为空，不恢复旧卷。
- **数据集与表示边界：** 不同数据集不得同时驻留为旧卷和新卷，即使新卷尚未显示。当前 FDK 作业所需的投影是输入，不是输出体，也不是同时保留另一卷的理由。同一数据集所需的 CPU 缓冲、GPU 纹理等表示不算不同数据集；验收须区分应用真实持有、必要的同卷表示和测试夹具持有，不能拿其中一项替代另一项的证据。
- **数据与精度**。RAW 和 TIFF 导入接受 `UInt8`、`Int8`、`UInt16`、`Int16`、`Float16`、`Float32`。原始缓冲保留导入位深。拥有型 `SliceBuffer` 支持 `UInt16` 和 `Float32`，采用本机字节序和紧密行布局。
- **官方上游和本地缓存：** [libtiff v4.7.2](https://gitlab.com/libtiff/libtiff/-/tags/v4.7.2) 与 [nlohmann/json v3.12.0](https://github.com/nlohmann/json/releases/tag/v3.12.0) 固定在官方 tag 和提交；`scripts/Build-ExternalDependencies.ps1` 校验来源与版本。默认缓存位于仓库根目录 `external/`，由 `.gitignore` 排除；可用 `VGProMax_DEPS` 指定仓库外其他绝对路径。不使用 vcpkg，Git 不收录第三方源码、头文件、库或其他二进制。
- **TIFF 边界：** 支持顶部优先、非 tiled、单样本 `MINISBLACK`，多页的尺寸和标量类型须一致。白名单为无压缩、LZW、PackBits、Deflate/Adobe Deflate；后两种只有在 libtiff 编入相应解码器时可用，默认脚本未启用。
- **FDK 反投影精度（本地发布批次的生效标准）：** CPU／CUDA 的反投影坐标、插值、权重、逐视角累计及缩放使用 FP32；CUDA 分批不改原角序，不先算独立批和。各后端原有滤波及公开 `Float32`／`UInt16` 语义不变，double 只作误差参考；不要求跨后端普遍逐位相同。严格驻留的 `4 B/体素` 指 FDK 单份结果，不含滤波、批缓冲和应用 3D 表示，不意味着整链零拷贝。
- **模块独立（用户硬约束）：** `FDKRecon` 与 `VolumeSlice` 必须各自可由外部程序独立调用。两者不得彼此 `#include`、添加项目引用（`ProjectReference`）、链接对方或将任一模块的句柄直接交给另一模块。数据流为重建结果 → 应用持有或借用的数据与几何 → 应用调用切片 → 应用更新二维纹理。资源生命周期、同步、选后端及回退策略由应用管理；GPU 资源交接也只能经应用层，模块不得直接交接，跨设备只中转最终二维切片。
- **独立切片 DLL**。调用方在 `Slice_Create` 时显式指定 CPU、CUDA 或 Vulkan。CUDA 可借用设备卷或上传主机卷，Vulkan 使用主机卷，GPU 只读回最终二维切片。调用方根据返回状态决定是否另发请求。四个导出为 `Slice_Create`、`Slice_ExtractToHost`、`Slice_Destroy` 和 `Slice_StatusString`。调用方使用与 DLL 同一 ABI 的头文件和导入库。
- **跨设备显示：** RTX 执行 CUDA 重建和切片、Intel 执行 Qt/Vulkan 显示时，可经主存中转的只有最终二维切片，不得隐式回读整卷。仓库外跨卡探针已实测满足这条传输约束，但不等于正式 DLL、应用集成或发布验收。
- **Windows x64 本地交付（依赖与平台插件验收通过）：** 交付目录随 `VGProMax.exe` 提供 Qt 运行库、Windows 平台插件及所需可再分发文件，不依赖开发机 Qt `PATH`。第三方二进制仅放在 Git 已忽略的输出目录；目标机仍需正常的 Windows UCRT 和支持 Vulkan 的显卡驱动。手动灰度直方图章节记录当时的本地发布与对应收据；下列为历史证据。
 - **Pasteur · 默认 Release 正本已部署：** 已随 EXE 放置 Qt 6.12.1 Release 运行库、`platforms/qwindows.dll`、使用相对路径的 `qt.conf` 和 app-local VC 运行库。正本未重链，原 `VGProMax.exe`、`FDKRecon.dll`、`VolumeSlice.dll` 的 SHA-256 均未变。
 - **Pasteur · 自动部署验证通过（隔离 `TargetDir`）：** Release 首次生成自动布置，无改动时不重写；从测试副本移开 `qwindows.dll` 后，普通 MSBuild `Build` 自动补回。未重链默认 Release 正本。
 - **Hegel · 独立非交互验收：** 正本 40 个文件与仓外快照逐件 SHA-256 一致，Release 输出目录内 Git 跟踪文件为 0。仅保留 Windows 系统 `PATH` 时，正式 EXE 在初始加载器阶段从包内解析两个项目 DLL、Qt Core/Gui/Widgets 和 MSVC CRT；检查的 24 个 x64 PE 未见缺失导入。无窗口 `QApplication` 探针实际从随包 `platforms/qwindows.dll` 初始化 Windows 平台，窗口数为 0，并成功创建 Vulkan 1.1 实例。
 - **Laplace · 计划归档：** 正式 EXE 未进入业务入口，本项仅验收依赖和平台插件，不含双击打开主窗或 Vulkan 交换链验证，不等于桌面验收或发布完成。

## 三、可复跑验证摘要（历史基线）

上一轮已验证源码树的主会话基线仅列默认 CUDA `Debug|x64` 和 `Release|x64`。更名前的整包复验、更名后对旧接口的独立复核，以及四导出交付轮的单套整包回归，见第五节历史记录。Linnaeus 后续隔离验收默认 CUDA Release，Pasteur 随后单独刷新原工作区 Debug、Release 产物。这些是各自批次的历史结果，不代表当前未提交源码已重新构建。

| 主会话验证环境 | `VGProMax.slnx`（x64） | 回归结果 |
| --- | --- | --- |
| 默认工作区，CUDA 已启用 | Debug、Release 均构建成功，编译和链接诊断为 0。 | `RawDataTests`、`MprCoreTests`、`ReconSmokeTests` 在 Debug、Release 各通过一次。 |

当时的回归记录使用 VS 2026 x64 Developer PowerShell，并依赖该验证源码树中的本地测试工程。以下命令只复跑完整解决方案的 Debug 或 Release 构建。Qt/MSBuild、CUDA、Vulkan SDK 和外部依赖的配置要求见 `README.md`。本工程使用 `/MT`，应用构建需要 CUDA Toolkit 13.5 的 Visual Studio 集成，以及 Vulkan SDK 和可用驱动。

```powershell
$configuration = 'Release' # 或 Debug
msbuild .\VGProMax.slnx /m "/p:Configuration=$configuration" /p:Platform=x64
if ($LASTEXITCODE -ne 0) {
    throw "Solution build failed with exit code $LASTEXITCODE."
}
```

`tests/` 目录由 Git 忽略，克隆仓库后不包含这些历史回归工程。上表测试结果是已验证源码树的历史记录，不能通过上述解决方案构建命令重新运行。桌面验收按第五节对应专项记录操作。

四个 shader 的复跑对象为 `VGProMax/ui/mpr/` 中的 `MprCanvas.vert`、`MprCanvas.frag`，以及 `VGProMax/ui/volume3d/` 中的 `Volume3DCanvas.vert`、`Volume3DCanvas.frag`。逐个用 Vulkan SDK 的 `glslc <源码> -o <临时输出.spv>` 编译，并用 `spirv-val <临时输出.spv>` 校验；2D 若改动 shader，还应核对实际用到的内嵌 SPIR-V。

## 四、专项汇报

本节保留历轮报告原文；当前专项进展见第五节。

### 2026-11-27：六项阶段汇报（历史记录）

| 专项 | 阶段交付与当轮证据 |
| --- | --- |
| Russell · 标量 / MPR（`01a21ce8-171b-7593-9953-74bbd4e495e7`） | 统一标量契约；增加类型判定、拥有型 `SliceBuffer` 的 MPR 输出契约和精度/字节布局测试；失败不覆盖已有输出。Debug x64 构建 0 警告、0 错误，测试通过。 |
| Poincare · FDK 后端（`01a21ce8-1818-7152-8f76-3345f72acf3c`） | 增加 `Recon_CreateWithBackend`、自动/强制选择、请求与实际后端及回退原因查询；保留旧创建接口。异步任务复制输入、检查输出，失败或取消清理半成品；当轮完成静态核对，烟测见 11/28 Aristotle。 |
| Mill · 重建面板（`01a21ce8-1918-7153-9131-29df8fc1c093`） | 增加投影、几何、体素参数，Float32/UInt16 输出、调试后端、参数校验、运行锁定、开始/取消和状态反馈；编译与 MOC 证据见 11/28 Sartre。 |
| Euclid · Vulkan 2D（`01a21ce8-1a07-7893-93f9-a53ab33baf33`） | `setSlice` 接入 `R16_UNORM` / `R32_SFLOAT`，shader 处理窗宽窗位与非有限值，处理 staging 和资源释放；画布局部编译、shader 编译、SPIR-V 校验及内嵌匹配通过。正式主窗口接线见 11/28 Godel。 |
| Pauli · Vulkan 3D（`01a21ce8-1af6-7ca1-af2b-9e1cf4ed1966`） | 独立 `Volume3DCanvas`，提供 `setVolume`、`clearVolume`、`hasVolume` 和 `volumeSnapshot`，拥有原始数据快照；本阶段 renderer 仅清屏。 |
| Maxwell · TIFF I/O（`01a21ce8-1be9-7f42-94e9-1eed31fdd299`） | 改用 libtiff scanline / directory 读取，支持灰度多页原始标量、页一致性与压缩白名单，移除 WIC/COM 方向；当轮尚未完成依赖接线及完整测试，后续工作见下表。 |

### 2026-11-28：前一轮集成

| 专项 | 阶段结果 |
| --- | --- |
| Laplace · 外部依赖配置 | 当轮检查外部缓存、属性表和构建条件时遇到构建阻塞。主项目与 RAW 测试现已导入根目录 `Tiff.props`，完整构建结果见本轮矩阵。 |
| Godel · 主窗口接线 | 完成正式三向 MPR `SliceBuffer` 路径，接入 3D 体数据快照、重建面板和控制器，按启动参数快照校验并安装结果；后续桌面复验见本轮专项。 |
| Linnaeus · Vulkan 窗口 | 处理窗口所属线程的刷新调度，并汇报 2D、3D 各两份 shader 编译通过。 |
| Sartre · 重建交互组件 | 当轮验证 `ReconController` 的 MSVC 编译与 `ReconPanel` 的 Qt MOC；后续交互用例见 Hooke 和本轮 Godel。 |
| Hubble · TIFF 读入校验 | 覆盖七种 TIFF 标量类型，加强 tag、扫描行/总体积溢出和后续页检查；目录读取失败不能被视作正常读完。 |

### 2026-11-28：本轮专项结果

| 专项 | 阶段交付与实测证据 |
| --- | --- |
| Pasteur · 外部依赖与 Qt 构建 | 仓库外 Debug/Release 均有 `tiffio.h`、`tiff.lib`，Debug 库目录另有 `tiffd.lib`。主会话复跑 Debug 2.1 s、Release 1.9 s：均命中两份依赖缓存，无 `.c` 编译输出，各配置产物复跑前后 SHA256 一致。旧 Qt 缓存曾使 Debug 误链 `Qt6Cored.dll` 并以 `0xC0000374` 退出，与 libtiff 重编无关。应用自有 `WinMain` 配合 `QtVarsCache.targets` 解决 Qt 配置缓存和 `Qt6EntryPoint`/`Qt6EntryPointd` 库冲突，普通增量 Build 可迁移旧缓存。Pasteur 实测默认工作区两套 EXE 均能启动并经 `WM_CLOSE` 正常退出；旧崩溃及 `LNK4098`、`LNK4217` 均已消除。 |
| Ampere · 主窗口 | 补齐 lambda 捕获；单层模式将 `slabThickness` 置零，修复三向切片全空。保留数据所有权与析构顺序，体数据安装被拒绝时抛出异常。 |
| Curie · Vulkan 3D | 实测原始体快照、surface 重建、1×/4× 清屏回读与销毁，3D 专项验证层无报错；尚无体纹理与 ray casting。 |
| Bernoulli · Vulkan 2D | 修复 staging、格式、交换链重建与灰阶处理；Intel UHD Graphics 770 上 1×/4× 像素检查均为 11/11，SPIR-V 一致，但两次专项均因呈现信号量 `VUID-vkQueueSubmit-pSignalSemaphores-00067` 返回 1。Qt 6.12.1 原生最小对照采用正常事件循环，每 50 ms 请求一帧，缩放前、后各 40 帧；Intel UHD 770 和 RTX 4060 Laptop GPU 均完成 80/80 帧。Intel 报 4 次 `00067`（前 2、后 2），RTX 报 1 次（缩放前）；两边验证程序均返回 1。像素通过与呈现同步错误同时成立；该错误仍须在发布前解决。 |
| Hooke · 重建交互 | 仅匹配尺寸的 `UInt16` 投影可启动；覆盖准备/执行取消、按快照回装及异常提示。Qt MOC 与七组 CPU 离屏测试通过。 |
| Hubble · RAW/TIFF 样本 | 覆盖七种标量的大/小端、`2^24+1`、浮点负零、多页和拒绝用例；Debug/Release 隔离 `RawDataTests` 均实跑通过。None/LZW/PackBits 字节一致，Deflate/Adobe Deflate 未编入时均按预期拒绝。 |

## 五、下个里程碑

**11 月 30 日手动 Min／Max 直方图已完成本地发布。** 对应历史收据覆盖 CUDA Release、CUDA Debug 和第三份 CPU-only EXE；本节只保留两个 CUDA 版本的哈希。12 月 10 日 Qt `QVulkanWindow` 呈现同步修复已通过同队列、真实分离队列、render-pass 同步验证、故障注入、候选包启停和 Intel／RTX 正式 EXE 投影逐帧验收。Qt 候选仍隔离，默认 Qt SDK 与默认发布目录未替换。候选 Qt 呈现专项遗留为驱动原生 `SurfaceLost` 触发覆盖；默认 Qt 仍有 `00067`，见本节主窗跨卡小样记录。

1. **完成驱动原生 `SurfaceLost` 验收。** Windows 私有 HWND destroy/create 生命周期和 Vulkan 返回码注入均已验证，尚未复现由 RTX 驱动原生返回 `VK_ERROR_SURFACE_LOST_KHR`。按当前渲染同步候选和验证边界见本节 12/10 记录。
2. **（已完成）Intel／RTX 正式 EXE 投影逐帧验收。** 候选与默认 Release 隔离副本在两种设备上各完成三帧 `UInt16` RAW 导入和 `1→2→3→2` 像素断言。Qt 候选无 VUID，默认 Qt 的 `00067` 另作为未关闭呈现问题记录。
3. **（跨卡小样主流程与 CUDA-only 传输追踪通过）默认发布 EXE 与 Intel 跨卡主窗流程。** 最终 Qt patched 候选包的隔离副本和当前默认 Release 的隔离副本，均从实际主窗导入真实 RAW `64×48×72 UInt16` 投影及 `64×48×1 UInt16` 明场，经提交参数完成 `33×31×27 Float32` 重建；Automatic 实际选择 RTX 4060 Laptop CUDA，安装驻留体 `110484 B`，MPR 使用 Intel UHD 770 Vulkan 设备。产品日志记录 `recon.result.installed` 与 `shutdown.completed value=0`。候选 probe22 的 UI runner 退出 `0`，`MPR_POST_RECON_SHOTS=47`，且产品进程 `PROCESS_EXIT=0`；解析得到重建后四个独立的 `858×522` PPM 抓帧 SHA-256：`AA713D408611E78C2ED62074903F979977C67720318FACC0A484CF4B18B9B05A`、`E3C954E16EB388954CCB3A26593B2FD8599DEBFF41A2161C35458A35733DE962`、`B51224417B629166FBBF425A3B6D27EBD958E8F9AEDDE5B2E88784A9C145DDD3`、`6598F0CE3CCB9D5240B9A87C3C445133DEA262D4721A1F658CDA498082FA7BF3`。候选 Qt 日志还记录 MPR `858×557/548/549` 交换链和 RTX 3D 设备；默认隔离副本哈希为 EXE `AF62F1608A4CA902C1A4BA289F84D3986C24555438338EE374D445D2C88EA781`，同样完成导入、重建、驻留体安装及产品正常退出。默认 Qt 日志仍报告 10 条 `VUID-vkQueueSubmit-pSignalSemaphores-00067`，patched 候选运行时未见该 VUID。独立审计 Nsight trace 后，产品 PID `9412` / CUDA context 1（RTX 4060 Laptop）仅有三笔 D2H，分别为 `4092 / 3564 / 3348 B`，每笔均唯一关联 `SliceKernel<float>` 到返回码 `0` 的 `cudaMemcpyAsync`，合计 `11004 B`；未见额外 D2H、D2D 或 peer copy。另有唯一 `110484 B` Device-to-Array，关联同设备 CUDA context 的 `cuMemcpy3DAsync`，对应 3D 副本。审计确认 SQLite `integrity_check` 与 `quick_check` 均为 `ok`，2601 个 CUPTI events、50 buffers 中收集 2549 个，无 diagnostics warning/error/drop。trace 来自 CUPTI legacy software-instrumented fallback，字节数及 API/活动关联可用于传输核对，不可作为硬件性能计时。plain candidate probe22 runner `EXIT=0` 并留有 MPR 抓帧。Nsight trace runner `EXIT=1` 无法从已保存的 wrapper stdout/stderr 精确归因，wrapper transcript 缺失导致 UIA exit stage 不可验证；截图数量及尺寸门槛已满足，退出原因仍未定位。通过范围仅限合成小样导入、重建、初始 MPR 呈现及正常产品退出，不含滑块交互、大卷、用户数据或真实 3D 出图。
4. **（默认包安全可复现范围通过，真实故障待验）扩大真实 3D 体绘制覆盖。** 默认 Release 主窗已实测 Host Float32 从方向深度小体到 `320×240×192` 大体的 3D 出图、替换、缩窗、取消清空与恢复。已核对 Vulkan 图像及 staging 的实际分配和释放，验证超限 extent 在 3D 分配前拒绝，并补齐 `129×97×65 Float32` CUDA 重建驻留体的 RTX 3D 出图与退役。真实 OOM 和设备丢失未触发，进程和显卡的驻留峰值及渲染性能未测。详细证据见下节。
5. **（DLL 及合成主窗验收通过）Vulkan Compute FDK。** 通过 `ReconEnableVulkan=true` 构建显式后端。Intel UHD 770 和 RTX 4060 Laptop 均通过相同参数的 CPU 数值对照、真实 dispatch、并发和取消检查，另有五组故障注入及 RTX 的 CUDA 同参对照。默认 CUDA 配置的完整解决方案在启用和关闭 Vulkan 时均构建成功。两个 Qt 运行时均在主窗强制 Vulkan、完成 `129×97×65 Float32` 合成重建并安装结果。patched Qt 的 Khronos 同步验证无错误，原版 Qt 仍报告呈现同步错误。`Automatic` 的候选为 CUDA 和 CPU。
6. **执行目标机器完整验收。** 以届时的代码重新执行矩阵，记录机器、GPU/驱动、构建配置和样本，实测导入、预览、MPR、重建、3D 与错误反馈，不以组件专项或烟测代替。
7. **（独立 DLL 与应用会话验证通过）GPU 主机体切片。** 独立 DLL 支持六种导入标量与两种输出，应用已接入后端选择及 CPU 回退。CPU、CUDA 与 Vulkan 切片采样现统一使用 Float32 几何和补偿 Mean 累加；Vulkan 不再依赖 `shaderFloat64`。FP32 修改的样例差异及边界风险记录于 2026-12-13 条目；其他数据、真实显存压力和生产桌面验证仍待完成。

### 2026-12-10 Vulkan Compute FDK 验收

- **数值。** Intel UHD 770 和 RTX 4060 Laptop 各通过 11 组 Float32 及 10 组 UInt16，最大 Float32 绝差 `3.6359e-6`、最大 RMS `2.3304e-7`。CPU／Vulkan 的 UInt16 最大差 1 码。`129×127×257` 覆盖多段计算与分块读回，65 帧九层椭球体模对照多线程 CPU。RTX Vulkan／CUDA 同参三组最大 Float32 绝差 `2.5630e-6`，UInt16 逐码一致。
- **实际执行。** 正常 DLL 的两卡 API dump 分别显示 65 次 Vulkan dispatch、65 次滤后投影上传和两次 `1260 B` 体结果读回。再次调用 `GetOutput` 命中缓存。两卡启用 Khronos 同步验证及线程安全检查，通过双会话、部分结果、取消、复位以及设备索引和存储范围检查。私有故障构建的五次注入均按预期返回，两个已提交命令的等待错误实测队列排空后返回。真实 OOM 和设备丢失未触发。
- **整解构建。** 校准标注验证按 `PointLabel` 和 `LabelRegion` 分派。点标注保留原评分规则，矩形区域在和训练相同的 inclusive 网格范围内按类计算交叉熵。区域损失等于展开为内部点集的损失，取消检查通过。修复后默认 CUDA 的 Release x64 整解分别启用及关闭 Vulkan 构建，均退出 `0`。
- **主窗与呈现。** 导入 `64×48×72 UInt16` 合成投影与 `64×48×1 UInt16` 明场并提交 `129×97×65 Float32`。原版和 patched Qt 均记录 Vulkan requested/selected `2`、`slice.mpr.initial.ready`、`recon.result.installed`，产品与 runner 退出 `0`。六张 `858×522` 结果帧逐字节一致，`299,568` 个非背景像素。patched Qt 启用 Khronos Core、Synchronization 和 Thread Safety，错误数为 `0`。原版 Qt 日志有 `30` 个 `Validation Error` 记录，呈现布局 WAR、深度附件 WAW 和 `00067` 各 `10` 个。
- **主窗 Vulkan 轨迹。** FDK 工作线程在 Intel UHD 770（`8086:4688`）上的计算队列执行 `72` 次 dispatch、一次 `3,253,380 B` 结果读回，`74` 次提交及 fence 等待均成功。主窗 3D 原生子窗绑定 RTX 4060 Laptop（`10de:28a0`）的独立 Vulkan 交换链，该 `858×522` 交换链记录 `12` 次成功呈现。验收限于本机合成输入。未实测用户数据、大卷、真实 OOM 或设备丢失。报告 `validation\vulkan-compute-fdk-20261210\VULKAN_FDK_REPORT.md` 包含构建、验证层、轨迹、故障和复跑入口。

### 2026-12-10 默认 Release 主窗 3D 体绘制验收

- **方向与深度。** 在 `96×64×48 Float32` 方向深度体的 `858×522` RTX 3D 原生帧中，左上／右上／左下／右下红通道为 `239/20/253/117`。下半区两侧具有相同的两个 Z 半层值，高值前后顺序相反。导入 `521×193×41` checker ramp 再换为 `320×240×192` X 镜像大体，镜像帧红通道为 `20/239/117/253`，缩为 `798×462` 后相同。旧体退役并通过读入门后，下一次导入实际取消，3D `858×530` 全背景，状态为“未加载体数据”。小体复载帧与基线 SHA-256 一致。每阶段两次原生子窗抓帧均逐字节相同。
- **资源与尺寸。** RTX 4060 Laptop GPU `10de:28a0` 上，三种 Host 几何的实际 `R32_SFLOAT` image 分配为 `1,179,648 / 20,275,200 / 58,982,400 B`，短期 staging 分配为 `1,179,648 / 16,490,704 / 58,982,400 B`。逐代句柄确认 staging 上传后释放，旧 image 在同步退役后释放。`65537×1×1 Float32` 仅 `262,148 B`，Host/MPR 可导入，因 RTX `16384³` 3D extent 上限，3D 在创建图像前拒绝并显示全背景。超限原因见运行日志。
- **CUDA 主窗。** `64×48×72 UInt16` 投影与 `64×48×1 UInt16` 明场经 Automatic 实际选 CUDA，安装 `3,253,380 B` 的 `129×97×65 Float32` 驻留源。关闭 ROI 后，两张 `858×522` RTX 3D 画面同 SHA-256 `15BBE5FFF67153FC91B04B6CB87CDB8B9D79894E1F7DAC471FDFB332405E8EA8`，有 `299,568` 非背景像素。Vulkan API 观察到 `4,792,320 B` 可导出图像分配、外部 memory/semaphore 及队列族交接。以 Host 小体替换时释放 CUDA 外部图像，退出时释放仍活跃的 Host 图像。本轮捕获 Vulkan API，CUDA 拷贝的字节统计仍见第 3 项的独立小样 trace。
- **验收归档。** `validation\real3d-mainwindow-20261210\REAL3D_MAINWINDOW_REPORT.md` 汇总截图、Vulkan API 逐句柄日志、PID 生命周期日志、运行库哈希和复跑工具。`host3d-api-2` 与 `cuda3d-api` 的 runner 和产品均退出 `0`，产品均记录 `shutdown.completed value=0`。两轮使用与默认 Release 和默认 Qt 6.12.1 SDK 同字节的隔离副本。独立审核见同级 `real3d-mainwindow-20261210-independent-audit\AUDIT.md`。

### 2026-12-10：Qt 呈现重试与最终候选验收

- **呈现信号量与分离队列。** Qt `QVulkanWindow` draw/present-transfer semaphore 按交换链图像分配；graphics release/acquire present 两处图像所有权屏障的访问掩码修复了真实 RTX family 0/2 队列路径上的 `02820`。新增 `VK_SUBPASS_EXTERNAL → 0` 默认 render-pass dependency 同步了 acquired swapchain 图像布局转换和共享深度附件跨帧写入。基于 QtBase `5af1a37e31a869cd6eb8a73d82e2c71a450e6634` 的最终补丁 SHA-256 `6AF3631CB57A004643F869724B028DEF7D6A77D7BE9D8D9508DBEFC16BAA84A8`。最终隔离包 runtime QtGui SHA-256 `B8445CA280028063774B35015D9BE1D100AC950C4C410671D8B10B39CA911D19`，qwindows SHA-256 `A458A306015EE865FBCB5E0F5E1CC60608C031FD976E6F9A5B8C3DF9FFDED329`。旧版/官方在 SyncVal 中仍保留 hazard，最终候选在 Intel 同队列、RTX 同队列、RTX 0/2 分离队列 × 1×/4× 六组全部完成 80/80 帧、resize、两次 grab 后继续，WAR/WAW/00067/总验证错误均为 0；真实分离队列每轮有 82/83 次成功呈现。矩阵 `validation\qt-renderpass-sync-20261210\zip-results\results.csv`，模块记录同目录 `modules.csv`。驱动原生 `VK_ERROR_SURFACE_LOST_KHR` 仍未复现，Windows surface destroy/create 和返回码注入均已验证。

- **故障注入和候选包。** 九类单次故障注入在加 render-pass dependency 的隔离源码上均恢复 80/80 帧，SyncVal 错误为 0、退出 0；四类 MSAA 局部资源失败的句柄均清空。注入版 QtGui 带测试钩子，SHA-256 `C34A6C03E7B6FEA56E7F1816253C4F957B76775CFA5C25F5A3DC136D320AF19E`，与发布版不同；其固定 QtBase commit 和补丁来源列于 `build-inputs.csv`。故障汇总 `validation\qt-renderpass-6.12.1-fault\tests\results.csv`。最终候选 ZIP `releases\qa-qtpresent-renderpass-final\VGProMax-QtPresent-RenderPass-Final.zip` SHA-256 `A498FC71D8A300764FC333B83A3745258A636E374DAE954D5C0AE339BB1B3CF0`，39 项、0 tests；manifest/SPDX 的运行库哈希与 ZIP 内 QtGui/qwindows 一致。EXE `0A94ED22...` 在未切换私有桌面创建主窗，实际加载随包 Qt、qwindows 与两个业务 DLL，`WM_CLOSE` 正常退出 0。运行库只放在仓外候选，未替换默认 Qt 或正式发布目录。

- **正式 EXE 投影页验证。** 最终候选与默认 Release 的隔离副本在 Intel UHD 770 和 RTX 4060 Laptop 上各自真实导入三帧 `UInt16` RAW，并按 `1→2→3→2` 做 Vulkan PPM 中心色带像素断言，各 4/4 帧通过并正常退出。候选在两卡均无 VUID，默认 Qt 分别记录 10 和 2 次 `00067`。RTX 中灰读数为 127，满足每通道 ±1 LSB 容差。Intel 证据 `validation\projection-renderpass-final\Intel\results\product-results.csv`，RTX 证据同根 `RTX\verified-results\product-results.csv`。

- **默认发布 EXE 主窗跨卡小样及 CUDA trace 独立审计。** `validation\crosscard-mainwindow-20261210\candidate` 是最终 Qt patched 候选包隔离副本，`candidate-hashes.csv` 与候选归档一致；`default` 是工作区默认 `x64\Release` 的隔离副本，`default-hashes.csv` 记录 EXE SHA-256 `AF62F1608A4CA902C1A4BA289F84D3986C24555438338EE374D445D2C88EA781`。两副本均通过主窗实际导入 `64×48×72 UInt16` 投影 RAW 和单帧 UInt16 明场，提交 `33×31×27 Float32`，Automatic 选择 RTX 4060 Laptop CUDA，安装 `110484 B` 驻留体，三向 MPR 使用 Intel UHD 770 Vulkan 设备。两套产品日志均含 `recon.result.installed`、`shutdown.completed value=0`。plain candidate probe22 `exit.txt` 为 `EXIT=0`，UI 日志记录 `MPR_POST_RECON_SHOTS=47`，runner 记录产品 `PROCESS_EXIT=0`；四张重建后三向 MPR 独立 PPM 抓帧（`shots/40.ppm`、`41.ppm`、`43.ppm`、`44.ppm`）尺寸均为 `858×522`，SHA-256 依次为 `B51224417B629166FBBF425A3B6D27EBD958E8F9AEDDE5B2E88784A9C145DDD3`、`6598F0CE3CCB9D5240B9A87C3C445133DEA262D4721A1F658CDA498082FA7BF3`、`AA713D408611E78C2ED62074903F979977C67720318FACC0A484CF4B18B9B05A`、`E3C954E16EB388954CCB3A26593B2FD8599DEBFF41A2161C35458A35733DE962`。候选 Qt 日志另有 MPR `858×557/548/549` 交换链和 RTX 3D swapchain。default plain probe1 产品日志含 `recon.result.installed`、`shutdown.completed value=0`，runner `EXIT=1` 发生于尾部截图阶段。默认 Qt 仍报告 10 条 `VUID-vkQueueSubmit-pSignalSemaphores-00067`，patched 候选未见该 VUID。
- **CUDA trace 审计结果与验收边界。** `validation\crosscard-mainwindow-20261210\candidate-probe-runner-nsys\independent-audit\AUDIT.md` 对 Nsight Systems report 和 SQLite 导出做独立只读核验。`PRAGMA integrity_check` 与 `quick_check` 均为 `ok`；diagnostics 无 warning/error/drop，产生 2601 个 CUPTI events、50 个 buffers，收集 2549 个。产品 PID `9412`、CUDA device 0/context 1（RTX 4060 Laptop）只有三笔 D2H，分别 `4092 / 3564 / 3348 B`，各唯一关联 `SliceKernel<float>` 与返回码 `0` 的 `cudaMemcpyAsync`，总计 `11004 B`，无额外 D2H、D2D 或 peer copy。唯一 `110484 B` Device-to-Array 关联同设备 CUDA context 的 `cuMemcpy3DAsync`，对应 3D 副本。该 trace 是 Nsight 报告的 CUPTI legacy software-instrumented fallback，事件字节和相关性可用于传输审计，不能用于硬件性能计时。被追踪的 runner `EXIT=1` 无法从已保存的 wrapper stdout/stderr 精确归因；wrapper 源码默认返回码为 1，只有完整 UIA 路径及 Nsight 收尾后才赋产品退出码。产品日志明确有 `slice.mpr.initial.ready`、`recon.result.installed`、`event-loop.returned`、`shutdown.completed value=0`；report、SQLite 与 CSV 导出完整。磁盘有 45 张 PPM（0–44），末帧为有效 `P6 858×522`；截图数量／尺寸门槛已满足，wrapper transcript 缺失使 UIA exit stage 不可验证，退出原因未定位。产品证据范围仅为合成小样主窗导入、重建与初始 MPR 呈现，不含滑块交互、大卷、用户数据或真实 3D 出图。wrapper transcript 缺失，因此 UIA exit stage 无法验证，审计亦未独立确认三面像素内容或各窗图层索引。默认 Qt 的 `VUID-vkQueueSubmit-pSignalSemaphores-00067` 仍保留为问题，候选未见该 VUID。


### 2026-12-09：tests 入库边界、Qt 呈现同步与预览复验

- **tests 边界已核实。** `.gitignore` 规则为 `[Tt][Ee][Ss][Tt][Ss]/`，测试目录仅本地保留，Git 索引/HEAD 跟踪测试路径均为 `0`；正式 `VGProMax.slnx` 仅含 FDKRecon、Calib、VGProMax、VolumeSlice 四个生产工程。本地测试仍可单独构建。快照清单当前测试项为 `0`，不记录易变化的总文件数。实际候选 ZIP 为 37 个文件、0 个 tests，内含的独立 harness 不在 ZIP 中。早期无 tests 冻结源的 CUDA Release 构建已成功，保留原快照路径 `releases\source-no-tests-20261209-194157-ca206a7d`；该历史构建日志记载 `0 errors, 1 warning`，既有 `BallAnnotationDialog.cpp:162` 的 C4389 未在该轮更改。
- **Qt 补丁和构建接线已交付。** `scripts/patches/qtbase-6.12.1-qvulkanwindow-present.patch` 将 draw/present-transfer 信号量从 frame slot 移至 swapchain image。补丁 SHA-256 为 `D3343721FDFB8079382A174FF036AA105923D5390D380AA6ABD93BE0A5330D6E`。`Build-QtPresentRuntime.ps1` 在隔离目录固定检出 QtBase `5af1a37e31a869cd6eb8a73d82e2c71a450e6634`，应用补丁并构建 QtGui 和 qwindows；`Deploy-QtRelease.ps1`／`New-WindowsQaRelease.ps1` 的可选 `-QtPresentRuntime` 会验证版本、补丁及二进制 SHA 并保留 provenance，默认不启用。README 补充了构建、候选打包与被忽略本地 tests 的独立运行说明。完整 VS x64 Developer Shell 下构建脚本端到端退出 `0`，manifest 校验通过，生成 QtGui SHA-256 `8C47BFE6E7869194F1EDE0392BC2216D9AAC383B08F719E8130E7C6618170A83` 与 qwindows SHA-256 `B52CF8A8A6F3948587975244B92403A10BBE444B7E1C49105F2DD0537217BB9E`。
- **原生 paced RTX 对照。** 12/9 官方 Qt 基线 run1–4 每轮各报 1 条 `00067`、exit 1；首个隔离补丁候选 run1–4 每轮均为 0 条、exit 0。证据：`validation\qt-6.12.1-present-20261209\{baseline,candidate}-paced-rtx-run*.log`。后续由仓库脚本重建的 Qt 候选使用另一组 DLL 指纹 QtGui `8C47…` / qwindows `B52…`，其 `validation\qt-runtime-script-20261209\paced-script-logs` 下两组日志均为 0，属于阴性回归检查，不能混同首轮基线与候选的 A/B 结果。
- **投影逐帧预览双卡覆盖完成。** 生产 `ProjectionPreviewPage`/`MprCanvas` 配合三帧 `UInt16` 合成输入，在 Intel UHD 770 与 RTX 4060 Laptop、1×/4× 各运行一轮；帧序列 `1→2→3→2` 每帧像素断言通过，验证层错误 `0`、`00067` `0`、四轮退出码均为 `0`。候选包运行库上重复通过。该测试由合成 `AppProjectionInput` 驱动实际页面和 Vulkan 抓帧，不是实际文件导入验收。
- **QA 包与跨卡组件证据。** 离线包及其范围、哈希和跨卡组件测试记录在第五节对应后续项目中。包内主窗仅验证至 MPR 首帧并超时关闭，无正常退出证据；组件 harness 证明合成 FDK→CUDA 切片→Intel 生产 MprCanvas 显示及严格拒绝整卷 Host 访问，不代表打包主窗真实文件导入、完整重建或大数据端到端。
- **发布计划状态。** 12/10 Qt `00067` 修复与隔离候选验收已完成，仍待对更多 GPU 和默认正式发布 EXE 补足投影预览覆盖。三帧合成预览的 Intel/RTX 1×/4× 测试已通过。主窗真实文件导入、跨卡端到端及大数据验收仍待完成。

### 2026-11-30：FDK FP32 反投影与 CUDA 按体素多视角分批（上一批本地发布，六组专项归档）

- **当前用户裁决：** 反投影采样坐标、双线性插值、几何权重、按输入视角依次累加和缩放使用 FP32；CUDA 同一体素在一个线程内处理一批连续视角，不得先算独立批和再并入累计。各后端既有滤波流程／类型及公开 `Float32`／`UInt16` 输出语义不改，`VolumeSlice` 不直接依赖 FDK。本轮并非下文独立的“仅去掉一次 Host 等待”试验。
- **发布前独验身份：** `validation\Sol-6.2-fp32-batch-candidate-20261130-153347\out\FDKRecon.dll`，SHA-256 `9793BDE6EE2264C79473D92BB5D4758C0B021D60365097EB5BC3F149C548695B`，前后哈希匹配；Darwin 当时只验仓外指定 DLL 和同源测试。Anscombe 后续将同字节的 DLL 发布到默认 CUDA Release。
- **已作废（仅历史）：** 此前的 FP64 反投影决议及候选 `4581716A9A61354DB2A2A6EEC8A230E0A2472549A322A40EF1467E1613D08170` 不得用于当前门禁、验收或发布。旧默认 `B0664DB8…23058` 是历史发布基线，不是被撤的 FP64 候选，也不再是默认运行库。
- **Darwin · 指定 DLL 公开输出门禁（无 profiler）：** 显式 CPU 与 RTX CUDA 均由 `Recon_Run`／`Recon_CopyOutput` 跑通。七组小样包含 `1/31/32/33/65` 视角、顺时针和物理夹具；每组 Float32、UInt16 两种输出。CUDA 强制 `B=1` 对默认自适应、强制 `B=1` 对自适应且 slab `2+2+1`、默认自适应整深度对 `2+2+1`，三组比较各 `14/14` 文件逐位一致。各后端按自身 Float32 独立换算的 UInt16 最大差 `0` 码；CPU 对 CUDA 的 Float32 最大绝差 `8.94×10⁻⁸`，并非逐位相同。此项验证应用可调用的 DLL 和 Host 输出，不是运行主窗，也没有用私有接口冒充公开输出。
- **Darwin · 同源私有反投影门禁：** 13 个预滤波夹具直接喂给生产反投影，绕过滤波而不是把滤波差当反投影误差，CPU `13/13`、CUDA `52/52`（`B=1/32 × slab=5/2`）通过；候选生产输入清单中的 10 项相关哈希与独测源码相同。分数坐标、双线性、边界／越界、权重、缩放均有断言；`2²⁴,+1,−2²⁴` 跨批后加非零尾帧，FP32 得 `0.25`，FP64 或先算独立批和为 `1.25`；`2048,+1,−2048` 的 FP32／FP16 为 `1/0`。另捕获各后端实际滤后 Float32 样本：双椭球 Beer–Lambert `9×7×65 → 7×5×5` 的最大绝误／RMS，相对独立 float 为 CPU `1.70×10⁻⁷ / 2.47×10⁻⁸`、CUDA `1.70×10⁻⁷ / 2.50×10⁻⁸`；相对 double 仅作诊断，CPU `7.44×10⁻⁸ / 1.72×10⁻⁸`、CUDA `7.63×10⁻⁸ / 1.71×10⁻⁸`（输出峰值约 `0.162`）。不要求 CPU/CUDA 跨后端普遍逐位相同。
- **Russell · Core 冻结回传：** 生产 FDK 后端仍只有 CUDA 和 CPU，Vulkan FDK 目前不可选。用非零起始角 `17.25° / 81.25°` 的顺逆序等价小样，CPU 最大差从旧版 `0.150775` 降至 `2.61×10⁻⁷`；第一帧角度约定和滤帧哈希不变。完成态 CPU Float32 `GetOutput` 原址只缩放一次，`CopyOutput` 按需，部分 `Push` 不定稿。CUDA 私有 ABI 改用 float，公开 ABI 不变。此为本版 Core 专项，不引用已撤 FP64 候选的测试。
- **Linnaeus · CUDA 实现与私有专项：** `compute_89` PTX 和 `sm_75/86/89` SASS 审计显示 CUDA 反投影与缩放为 FP32-only，生产滤波未改。最终严格设备驻留路径去掉第二份整卷缩放副本：仅一份 Float32 体（`4 B/体素`，不含滤波与批次缓冲），原址只缩放一次；实现侧 `35` 帧私有实机小样通过。该小样与静态核对均不替代指定 DLL 的独立数值门禁，不计为整应用显存测量或发布通过。
- **Ampere · 指定 DLL 公开契约：** 同一 `9793BDE6…8695B`，`14/14` 用例通过。严格驻留的重复 getter 返回同一原址，使用非单位缩放 `0.173221` 确认不二次缩放；覆盖 `B=1/3/默认`、Float32／UInt16 的尾 slab、`Reset` 与会话隔离。配置上限覆盖不等于真实 GPU OOM；此处的 `14/14` 是公开契约用例数，不是 Darwin 的输出文件数。
- **Hegel · 生产应用源码与正式两业务 DLL 的隔离桌面验收：** 未切换的私有桌面上，用仓外 QA EXE（生产源码，链接边界加观测）经实际重建入口运行 `64×48×72 UInt16` 合成投影，Auto 实际选 RTX 4060 Laptop 的 CUDA，面板达 `100%`。`33×31×27 Float32` 体（`110,484 B`）的原 CUDA 指针经应用原样借给 `VolumeSlice`；实际退役先 `Slice_Destroy`、后 `Recon_Destroy`。单进程 CUPTI 无丢记录、无解码错误：D2H 恰 `3` 笔，XY/XZ/YZ 为 `4,092 / 3,564 / 3,348 B`，合计 `11,004 B`，无整卷或分块累计回主存。另有同卡 Vulkan 3D 的一次 `110,484 B` Device→Array 整卷 GPU→GPU，**不是端到端零拷贝**。三张 MPR Vulkan 回读不等于实体显示或 3D 出图。未运行默认打包 EXE 或用户真实数据，未验 Intel 跨卡。证据：`test-results\hegel-fdk-fp32-app-20261130\app-9793-run2\ACCEPTANCE.md`。

**Anscombe · RTX 4060 Laptop 性能 A/B（两个 97 帧合成工况）：** 下表每组顺序均为旧版／新 `B=1`／新自适应。总段计时为 `Recon_Run` 开始到 `Recon_GetDeviceOutput` 返回，暖机后六次无追踪测量取中位；BP kernel 累计中位来自另行 GPU 追踪，不与无追踪时钟混算。

| 工况（输入 → 输出） | 无追踪设备就绪中位（ms） | BP kernel 累计中位（ms） | 自适应比新 `B=1` 多用的 31 张滤后图 |
| --- | ---: | ---: | ---: |
| 反投影主导：`384×256×97 → 192×176×128` | `395.39 / 50.68 / 40.47` | `355.51 / 20.98 / 12.62` | `11.625 MiB` |
| 滤波主导：`1536×320×97 → 56×48×40` | `111.93 / 103.17 / 94.24` | `9.19 / 0.60 / 0.32` | `58.125 MiB` |

两工况自适应均实见 `32+32+32+1`，新 `B=1`／自适应输出逐位一致。额外滤后图容量不等于进程显存增量；上述计时不包含 GUI，不外推用户大 RAW 或其他工况。证据：`validation\Sol-6.2-fp32-ab-preflight-20261130\gpu-20261130-153409\combined-summary.csv`。

#### 历史本地发布收据与 CUDA 正本复核

**Anscombe 已完成该批本地发布。** Linnaeus（CUDA）、Russell（Core）、Darwin（独立数值与归档）、Ampere（公开契约）、Hegel（应用链路）、Anscombe（性能与发布）六组专项分开记录。当时发布记录涵盖 CUDA Release、CUDA Debug 和第三份 CPU-only 历史 EXE。本表只保留两个 CUDA 配置的历史哈希，不保留第三份的构建细节或输出路径。两种 CUDA 配置使用各自同目录的配套 DLL，不混用。Darwin 当时已只读复核默认目录正本哈希，FDK DLL 原件仍沿用。

| 配置与入口 | `VGProMax.exe` SHA-256 | 同目录 `FDKRecon.dll` SHA-256 |
| --- | --- | --- |
| **默认 CUDA Release** `x64\Release\VGProMax.exe` | `31A5F764678C6C9E7754E7E9AA20757D23860FA849CF05A5D5109FE3661B94D1` | `9793BDE6EE2264C79473D92BB5D4758C0B021D60365097EB5BC3F149C548695B` |
| CUDA Debug `x64\Debug\VGProMax.exe` | `6B63D6CD7B05D3536257C85A07D1DBFE55DA656D6A83E72899ED12842CD68B59` | `54064234886272450423E5975F25CCF9F9BADAB3028F779F2C6181D363AF3C22` |

- **更新边界：** 当时的发布记录涵盖三个 EXE，第三份为 CPU-only 历史版本；本节仅保留 CUDA Release 与 CUDA Debug 条目。两种 CUDA 配置各有配套 `VolumeSlice.dll`；默认 CUDA Release EXE 原字节、FDK 使用已验候选原字节，默认 `VolumeSlice.dll` 仍为 `914855AF0C930103BC532E67AA8DED6B2D89265E7C345D893D6D1514B9AE2AF2`。旧默认 FDK `B0664DB89E702493B3254AC24DB656D6143172806348CCA9F5C0A9A073023058` 只留在仓外历史／回滚归档。
- **仓外证据与边界：** `releases\Sol-6.2-fp32-backprojection-20261130`；`logs/final-products.csv`、`logs/default-runtime-after.sha256`、三份历史 `*-final-start.log` 和 `logs/final-api-verified.log`。原样包启动不等于从该 EXE 导入并重建用户大 RAW；生产 Intel 跨卡、真实压力 OOM 仍未验，Qt `00067` 未关闭。Hegel 的同卡应用链路是仓外生产源码 QA，不与打包启停合并为用户大卷端到端。

### 2026-11-30：切片交互与灰度调窗（旧自动／手动 WW／WL 切换，历史发布归档）

- **Ampere · 参考切片只读核对：** 参考程序实际用红色 YZ、绿色 XZ、蓝色 XY；本批按用户要求将 XZ 的绿色改为黄色，保留 YZ 红、XY 蓝。参考库的二维切片共享一组整数灰度上下限，3D 另有一组。VGProMax 上一已发布版仅有载入时自动窗，无手动入口；本批 Qt 界面按原始标量单位输入浮点窗宽／窗位（WW／WL），不是参考库的整数上下限接口。
- **Darwin · 第一轮生产主窗离屏独验：** 右栏模式切换下方的「灰度调窗」随「体数据／投影预览」选择，MPR 三面共享，投影独立。真实小 RAW 经主窗载入后，`UInt16` 投影 WW／WL `60000 / 62000`、MPR `Float32` 窗宽 `2×10⁻⁸` 与零／负窗位均按 Float32 精度到达画布；零／负／非有限／溢出窗宽或无效草稿不覆盖已生效值。换帧、滑层、右拖回调及中心偏移保留手动值；切自动恢复数据的自动窗；换数据仅重置对应组，统一复位恢复 MPR 自动窗、不改投影。单独调窗或切模式未新增 `Slice`、`setSlice`、整卷读取或全量范围扫描；代表性旧整数／浮点框仍为纯数字、无滚轮改值或步进按钮。仓外 Qt `6.12.1 offscreen` 旧版对照和候选均退出 `0`，候选 `MainWindow.cpp` 为 `77668677…148B0`。证据：`test-results\darwin-gray-window-20261130` 中的 `baseline01/stdout.log`、`candidate02/stdout.log` 和真实控件裁图 `candidate02/production-mpr-grayscale-125.png`。只验到画布状态，不计为实体输入、Vulkan 像素或 FDK 实测。
- **首轮收件：** 窗宽／窗位控件、Curie 和 Linnaeus 的第一轮专项各自通过；以下为冻结源码的分段终验，不把首轮快照计作最终包验收。
- **Russell · 终版主窗接线：** `MainWindow.cpp` SHA-256 `771034AEF67524BC9C79C8C685BF6A400AB5CDA36D28C71653AA0123F981B90A`，`MainWindow.h` SHA-256 `31A3D6114EAE031D2EDADE448E7F2D7C257EBD069B8AC7734B57FD652039B3E8`。右栏「灰度调窗」随体数据／投影页切换，MPR 三面共享、投影独立；统一复位恢复 MPR 自动窗，不改投影。参考线固定为 YZ 红、XZ 黄、XY 蓝。在画布窗口坐标中按下距交点 `8` 个逻辑像素内时命中并锁定中心拖动；中心外左拖仍平移当前视图，右拖旋转保留原行为。中心左拖在「旋转十字线」模式下移动切面交点，在「旋转体数据」模式下移动体数据、保持参考线；不改写原卷。
- **Hegel · 终版实际 Intel Vulkan 回读：** 未切换的隔离 Win32 桌面，Intel UHD 770，实际 DPR `1.5`／`1.875` 两档均通过。切片模式中心左拖时活动面不重取、解剖不动，其他切面按位移更新；体模式线固定，三面反映同一物理偏移。斜切下参考线与实际采样平面交线的投影角误差 `<0.001°`。`Float32` 窄窗和 `UInt16` 五阶投影的灰度与公式差不超过 `1` 灰阶，纯色线芯不变，换层／换帧保留手动窗，调窗无新增 `VolumeSlice` 提取。报告及真实回读 PNG 索引：`test-results\hegel-mpr-color-drag-wwl-20261130\ACCEPTANCE.md`。Qt 事件投递到隔离的测试窗口，不计为实体鼠标或操作系统全局捕获验收。
- **Linnaeus · 终版主窗 CUDA 数值与接线：** 合成小样经生产应用与正式 DLL，在 Auto RTX 4060 Laptop 上生成 `13×11×9 Float32` 设备卷；单一 FDK 句柄、同一 FDK 设备指针和同一 CUDA `VolumeSlice` 会话。两种模式的中心拖动等共 `30` 个真实请求、`750` 个内点，独立参考最大标量绝对误差 `1.34×10⁻⁸`。调窗仅更新 `setWindowLevel`，不新增 `setSlice`、提取、重建或整卷 Host getter；统一复位恢复初始切片哈希和自动窗。证据：`test-results\center-drag-cuda-app-20261130-linnaeus\RESULT.md`。离屏集成验证范围是 Qt 控件／回调至切片输出，不是 Vulkan 物理呈现、实体鼠标或正式 EXE 的用户大卷端到端。


**交付边界：** 本地打包加载、隔离 Vulkan 像素和 CUDA 离屏小样是分段证据，不合并为正式 EXE 用户大卷或物理输入端到端验收。本批未修改 FDK 算法；参考工程仅作只读对照，未做两项目同参测速。

### 2026-11-30：CUDA FDK 参考项目对照（历史只读快照；另列试验未获确认）

**可达源码，不是运行时后端证明。** Anscombe 追踪到 `SSSSSReconstruction/src/ReconPipeline.cpp:584–608` → `SSSSSReconstruction/src/ReconGpu.cpp:79–121` → 同级 `SSSSSReconCuda` 库。并未验证参考 App 或现有二进制一定走 CUDA，仅比较可达的生产 CUDA 源码。VGProMax 应用在已选 CUDA 且要求设备驻留时，由 `VGProMax/recon/ReconTask.cpp:415–434` 调用 `Recon_RequireDeviceOutput` → 对借用的整堆投影调用 `Recon_Run` → `Recon_GetDeviceOutput`；不能用 Host 输出路径代替该分支计时。

| 对照项 | 源码差异与可比边界 |
| --- | --- |
| 反投影 | 当时的 VGProMax 基线每视图启动一次反投影 kernel，几何、权重、累计用 FP64（`FDKRecon/cuda/ReconCuda.cu:50–94`，历史行号）。参考同一线程在一批内循环 `B ≤ 32` 个视图，以 FP32 在本地累加，每批更新全局（`SSSSSReconCuda/src/ReconCudaKernels.cu:247–357`）。单 slab 的 `N` 张视图分别约为 `N` 与 `ceil(N/B)` 次启动，不是倍速；精度及求和顺序不同。本行不描述当前 FP32 候选。 |
| 投影滤波 | 两者都用自写 FP32 radix-2 FFT，不是 cuFFT。参考将一行用共享内存融合，默认 Hann–Ram-Lak；VGProMax 预计算重映射／权重 LUT，使用更长的补零和未加 Hann 的 ramp，FFT 各级读写全局内存（`FDKRecon/cuda/ReconCuda.cu:59–80`、`225–235`）。原始宽和理想宽都为 `3072` 时，参考／本项目补零长度 `P=4096 / 8192`；每视图、每 slab 的预处理 kernel 启动计数为 `3 / 30`，不含反投影。不能据此称快 10 倍；补零和窗函数的差别影响边缘行为和频率响应。 |
| 输入拷贝与等待 | 参考使用 3 个页锁定槽，copy／compute 双 stream 以 event 编排，连续指针输入另经 Host staging。VGProMax 借用内存投影栈、单 stream，每帧滤波末尾与反投影末尾各做一次 Host 等待（`FDKRecon/cuda/ReconCuda.cu:225–243`）。同 slab 条件下原始投影 H2D 字节量相同，不能把重叠执行当作少传字节。 |
| 输出终点 | 参考逐 slab 将 `Float32` 结果拷回主机，整卷合计 `4V` 字节（`V` 为输出体素数）；VGProMax 当前 UI 设备体留卡，不做整卷 D2H。Host-ready 和 Device-ready 必须分别计时，不能直接对比。 |

**首个试验待用户确认，未实施：** 仅在同一 stream 的逐帧合成路径中去掉滤波后的中间 Host 等待，保留帧末等待与独立 `Filter` 原同步契约。不加整卷副本、不改 ABI。通过门槛是同一 GPU 上试验前后输出逐位一致，并覆盖取消、错误传播、失败后重跑及借用投影的生命周期；按 H2D、滤波、反投影、帧末等待与结果就绪等阶段报告 p50／p95。跨项目／算法比较须对齐输入尺寸、视野、滤波／padding、明暗场、精度及输出终点；否则单列差异、不作速度归因。

**证据边界：** 未运行参考二进制，未移植参考实现、未改 FDK，尚无两项目同参测速或实测倍速。历史 `28.98 s` 不是 GUI 时间，`492.96 / 496.44 ms` 是较早同一 DLL 的直调／应用同步 `Run` 对照，均不是此处的跨项目 A/B。

### 2026-11-30：MPR 与文件拖入六项交互（较早本地 Release，已归档）

**当批操作（对应本地 Release `19EF0FFB…7E220`；交点左拖及灰度调窗以最新小节为准）：**

| 交互 | 怎么操作、会影响什么 |
| --- | --- |
| 1. 指针锚定硬放大 | 在「体数据」页的某张 MPR 图内滚轮缩放，另外两张不动。放大上限随源切片和实际 framebuffer 而变：到上限时单个源纹素在屏幕上较短的一边约为 `24` 个物理像素；放大检查使用最近邻（nearest）。不重新提取或上传切片。 |
| 2. 单图平移 | 在要查看的图上按住左键拖动，只平移该图；不改层位、切面、另外两图或原数据。 |
| 3. 旋转十字线 | 在右栏「切片」→「任意角度（斜切）」选「旋转十字线」（默认），在某图中绕画出来的交点右拖；该图像素不转，参考线随动，另两面重新取样。也可选 XY／XZ／YZ 法线，填写带符号角度，点「应用增量」。 |
| 4. 旋转体数据 | 选择「旋转体数据」后在图中右拖，绕三面公共交点改变体姿态，十字线参考系不动，三面从原体重新取样，不改写原体。也可填写世界 X／Y／Z 绝对角度，点「应用姿态」（固定世界轴 X → Y → Z）。该操作属于 MPR，不是 3D 画布的相机旋转。 |
| 5. 复位全部视图 | 在有体数据时点击工具栏「复位全部视图」图标：三向回到正交参考系、原始体姿态和中间层，中心偏移清零，十字线恢复，三图均恢复适应窗口并清除平移；保留所选旋转模式。 |
| 6. 拖入一个文件 | 将单个本地 `.raw`、`.tif` 或 `.tiff` 拖到投影画布默认选投影，拖到 XY／XZ／YZ 或 3D 默认选体数据；普通客户区按右栏当前模式给初值。加载页直接预填路径，无需再次选文件，角色仍可改。RAW 仅用文件名里明确的尺寸作提示，未知宽／高／层数或帧数留空；请补齐并核对类型、端序、头与帧间偏移，投影 RAW 不填探测器间距。TIFF 的尺寸、类型与页数由 libtiff 读取。 |

**分工与最终证据：**

- **Curie · MPR 画布：** 实现按源切片纹素的硬放大上限、最近邻显示和当前图左拖平移；十字线由 Vulkan 绘制，跟随显示变换，不改源切片。
- **Linnaeus · 几何与终版 CUDA 离屏独验：** 切面参考系与体对象姿态独立，区分三面公共交点（common pivot）与每面的取样窗中心；CPU 几何数值用真实切片 DLL 验证。终版主窗用真实 Auto RTX 4060 Laptop 的 `13×11×9 Float32` FDK 设备卷，按显示右／下基 `(U,−V)` 独立推导方向。绕非中心 XZ 交点顺时针右拖 `27.5°` 只重取 XY／YZ，活动 XZ 像素不变；两个 CUDA 请求的世界 Y 角均为 `−27.5°`。含复合体旋转共 `18` 个实际请求、`416` 个内点，独立参考最大像素绝对误差 `1.51×10⁻⁸`。应用始终使用同一 FDK 设备指针和单一切片会话，无整卷 Host getter；统一复位三张哈希回到初始。证据：`test-results\fixed-display-uv-cuda-offscreen-20261130-linnaeus\RESULT.md`；验证到生产画布回调与切片结果，不含物理呈现。
- **Russell · 主窗接线：** 双模式、单一复位图标与文件路由接入生产 `MainWindow`。终版 `MainWindow.cpp` SHA-256 `172BD02385EA3EC6D7D9E927887C7A2D71824B28C5BB3A37E6DC59E106F32C92`。在应用显示边界把源行坐标换为 `display(u, 1−v)`，参考线及拖动方向按同一变换处理，不改源行顺序或切片 DLL 合同；实施方已验证偏心交点右拖跟手。
- **Ampere · 文件路由与导入：** `FileDropRouter` 覆盖五个嵌入 `QWindow` 与普通客户区，兼顾 Qt 容器转发；防重复打开、忙碌时不重入。RAW 未知尺寸留空、TIFF 走既有 libtiff；按钮原有入口保留。按现行单卷规则，退役前取消／预检失败保留旧卷，退役后不回滚。
- **Darwin · 拖放位置与加载独验：** 未切换的隔离 Win32 桌面，实际命中五个原生窗中心和普通侧栏，通过 Qt 平台层派发拖放，不直接调用 `beginImport()`。旧版侧栏通过、原生窗 `0/5`；本批侧栏及原生窗 `5/5`，同一组位置从主窗经容器转发亦 `5/5`。带中文、空格和大写后缀的 RAW 体、无间距投影 RAW、libtiff 多页 `.TIF` 和 `.TIFF` 四件小样均真实读入、进度 `100%`；路径准确、无二次选文件，角色可切换。不支持／多文件／路径缺失拒绝，弹框和预检在途不重入，取消等退役前路径保留旧卷和层位。仅核对了顶层 HWND 的原生 OLE 注册（五个叶 HWND 无独立注册）；**未执行系统 OLE 文件拖投或资源管理器实拖**。未运行 FDK，不是正式 EXE、大卷 GUI 或 Vulkan 像素回读验收。
- **独验证据：** `test-results\darwin-file-drop-20261130` 下的 `Run-DropProbe.ps1 -Snapshot final3` 在仓外快照执行并退出 `0`；成功日志与源码清单在 `final3-af693b130caa46abab27153da96887ad` 的 `stdout.log`、`snapshot-sha256.txt`，旧版反例见 `baseline-8b8f5fb09e0c4e8f804f4665ffe8bc92\stdout.log`。主窗及路由哈希与当批测试快照一致。

- **Hegel · 终版实际 Intel Vulkan 回读：** 在未切换的隔离 Win32 桌面，以 `172BD023…2C92` 的生产主窗和实际 Intel UHD 770 验证：DPR `1.5`／`1.875` 均达到 `24.0` 个物理像素／源纹素，无插值过渡；左拖放手即停，仅当前视图移动，无额外切片抽取。绕非中心交点顺时针拖 `33°`，读回 `32.93°`／`32.90°`，交点漂移均小于 `0.25 px`；活动图解剖不变，另两面确实重取。镜像红例在同一 RAW 上修后通过；XY 滑层时 XZ／YZ 只更新参考线，解剖和源片不变（+Z 在 XZ 向下、YZ 向上）。体旋转时三面重取、参考线固定；统一图标恢复三面，`Home` 不再复位。报告、对照日志和原生 Vulkan 回读 PNG 索引：`test-results\hegel-mpr-native-gestures-20261130\ACCEPTANCE.md`。这是 Qt 事件与真实绘制回读，不是实体鼠标或正式 EXE 验收。

**验收边界与遗留：** 本地发布、Qt 平台层真实子窗派发、Intel Vulkan 回读及 CUDA 离屏小样分别成立，不合并为物理鼠标、系统 OLE／资源管理器实拖或正式 EXE 的用户大卷端到端验收。本批无新增第三方或公共 API，DLL 与应用之间的调用合同不变；未实现纯 Vulkan 切片，仍按先前的同设备 `VkBuffer` 提案单独待用户确认。Qt `00067` 仍未关闭。

### 2026-11-30：投影 RAW 导入、数值控件、MPR 缩放与斜切（上一发布，已归档）

**历史交互，不是本批操作：** `Home` 单图复位、工具栏「适应窗口」、单独「角度归零」及固定 `8×` 放大上限只适用于此版。对应历史实现和实测保留如下；这些旧操作自上节六项交互起被取代。

- **本批投影 RAW 使用路径：** 「加载投影」选择 RAW，核对宽、高、帧数、数据类型、字节序、文件头和帧间偏移后直接加载，不再询问探测器行／列距。RAW 预览按相对方像素解释；请求内部的 `1.0` 只是比例占位，不是 `1 mm` 标定。体 RAW 仍独立设置体素 X/Y/Z 间距；真实 FDK 探测器列／行像元间距只在「重建参数」填 `PxSize`／`PySize`，不会由体 RAW 或预览占位代入。旧版投影 RAW 行／列距虽可见且参与校验，但默认已填 `1.0`，原来并非要求用户手输；旧 `1:2.5` 手填仅保留为历史显示证据。
- **Ampere · RAW 角色实现与小样验证：** 投影 RAW 隐藏行／列距且不校验隐藏草稿，保留可编辑尺寸和字节布局；体 RAW 间距保留，独立小样已验证投影与体角色。仅将收到的小样结论记作实施方证据，不计为 Hegel 的独立 Vulkan 预览。
- **Curie · 生产编辑器与 MPR 缩放：** 应用自有整数／浮点编辑器去掉右侧鼠标步进，不影响下拉箭头。三张 MPR 图可独立以鼠标指针为锚滚轮缩放，从适应窗口到最多 `8×`（还受设备限制）；仅变换显示，不重新提取或上传切片。点击画布后按 `Home` 只复位当前视图。
- **Russell · MPR 联动与复位：** 「切片」模式右栏的「任意角度（斜切）」接收有效数值后立即联动三面。角度归零只恢复正交，保留偏移、层位和缩放；工具栏「适应窗口」复位三张 MPR 图，不改变切面或层位。
- **Darwin · 生产表单离屏独立回归：** `VGProMax/tests/uiwheel/Test-UiWheelContract.ps1` 默认、`-Numeric`、`-CaptureForms` 均退出 `0`，十项生产输入 SHA-256 在三轮一致，且逐项匹配本批发布清单。投影 RAW 无间距字段或正反向 Tab 焦点；`3×2×4 UInt16` 默认布局、大端 `13 B` 头／`5 B` 帧间偏移的合成小样均产生有效请求并由生产 RAW 读取器解码。由体切到投影后，空白和非默认体间距都不进入投影请求；体 RAW 的 `0.000001 / 0.123456 / 2.345678 mm` 原样提交。真实重建窗确认快照中的 `PxSize`／`PySize` 来自独立输入。RAW／重建整数和浮点无右侧步进按钮，点击旧区域不改值；下拉、滚轮防误改及清空后的必填校验通过。Qt `6.12.1 offscreen` 正常态 `125%` 投影与体 RAW PNG、重建窗对照及源码清单：`test-results\uiwheel-contract-2abe9a18af464299b87183099c910db6`（`raw-projection-import-125.png`、`raw-volume-import-125.png`、`recon-geometry-125.png`、`form-source-sha256.txt`）。未操作物理桌面或运行 FDK、GPU。
- **Linnaeus · CPU／CUDA 斜切与归零独立验收：** CPU 导入体和 RTX CUDA 设备卷，覆盖 `27.5°` 及复合角 `(27.5°, -18.25°, 31.75°)`；用真实三维插值对照 CPU `3029` 个内点、CUDA `318` 个内点。最终 `MainWindow.cpp`（`454F6496…B12E`）离屏复验实际按下「角度归零」；CPU／CUDA 基准、单轴、复合角、复位等共 `30` 张切片逐张与上一轮一致，中心偏移与层位保持。证据是小样的 CPU／CUDA 切片数值，不是 Vulkan Compute 或正式大卷 GUI。
- **Hegel · MPR 实际 Vulkan 显示独立验收：** 未切换的隔离桌面中，把 Qt 滚轮事件投递给生产 `QVulkanWindow`，在 Intel UHD 770 上实际回读 Vulkan 像素，覆盖有效 DPR `1.5`／`1.875`。XY 正滚两格为适应尺寸的约 `1.56×`，再反滚一格约 `1.25×`；偏心锚点漂移不超过 `0.02` 个帧缓冲像素，邻视图 XZ／YZ 逐字节不变。`Home` 复位当前图；滚轮与 `Home` 新增抽取 `0` 次，滑层 `4→5` 才触发 `3` 次实际 `VolumeSlice` 抽取，保留原缩放。另验证 XZ／YZ 可独立响应。
- **Hegel · 无间距 RAW 真实预览：** `120×60` 两帧 RAW 不提供像元间距，在 `1208×869` 实际 framebuffer 内首帧／换帧均显示为 `1208×604`，上下分别留 `132／133 px`；中心标记随换帧从 `0` 变为 `70`。两项证据：`test-results\hegel-mpr-wheel-vulkan-20261130\ACCEPTANCE.md`。这是 Qt 事件与真实 Vulkan 回读，不是物理鼠标、触控板或 OS 输入路由验收，也不是 Vulkan Compute 提片。
- **正式 Vulkan 切片与接口提案：** 源码复核：`Slice_Create(SLICE_BACKEND_VULKAN, …)` 当前明确返回 `SLICE_STATUS_BACKEND_UNAVAILABLE`，不读取源、不回退（对有效输出槽置空）；公开头只有 `SliceVulkanSource` 前置声明，保留 `info.source.vulkan`。Ampere 建议经用户确认范围后，再考虑以可选专用头描述调用方已有、同一 `VkDevice` 的 `VkBuffer` `Float32` 标量体，明确布局、范围、对齐、生命周期和同步责任，保持现有四个导出。现在不改 ABI 或实现；不跨卡搬整卷，不把渲染器私有 `VkImage` 当原始标量源。Vulkan 画布显示二维切片不等于 Vulkan Compute 提片。
- **验收边界：** 真实 Vulkan 回读、离屏小样和随包加载分别成立，不合并为物理鼠标操作或用户大投影在正式 EXE 上的桌面端到端通过；未重跑用户大投影，Qt `00067` 仍未关闭。

### 2026-11-30：Fluent 2 整窗改版（已交付归档）

- **Curie · 共用主题：** 用 Qt Widgets 实现整窗中性色面层级、导航选中指示、卡片与焦点样式。微软 Fluent 2 仅作设计参考，并未接入微软或商业 Fluent 运行库。Qt `Fusion`／`windows11` × 浅色／深色 × `125%`／`150%` 专项通过，不是物理桌面或 Windows 系统高对比度认证。
- **Ampere · 生产表单：** 改版保留唯一四页重建参数弹框，同时整理重建面板与 RAW／TIFF 导入布局。RAW 首次打开时「字节序」只露半行的问题已修；常规工作区完整显示，矮工作区限高后可滚动，底部操作保持可见。
- **Russell · 生产主窗：** 重排工具命令区、成像页签和右侧「切片／重建」栏，移除全树硬编码深色样式，保留现有 Vulkan 成像画布与路径。
- **Darwin · 独立生产表单验收：** Qt `6.12.1 offscreen` 从生产按钮打开重建四页并实际构造 RAW 导入对话框；调用生产共用主题，只用合成输入。`125%`／`150%` 的正常表单核对标题、选中页、分组、底部按钮、中文与外置单位；RAW 两倍率默认均完整显示「字节序」，在 `853×533` 逻辑像素的矮工作区限高并可滚到末行。两窗必填缺失时拒绝并回焦，Tab／Shift+Tab 可往返，滚轮滚动表单而不改数值。`Test-UiWheelContract.ps1` 的默认、`-Numeric`、`-CaptureForms` 均退出 `0`；未再变更的面板源码此前已通过 32 字段回归。截图前后八项生产源码及工程输入哈希一致，复核与 Anscombe 发布清单逐项匹配。真实正常态 PNG 与 `form-source-sha256.txt` 在 `x64/uiwheel-contract-3c868881b34a44f4bc6ff0961ba6c2dd/`：`recon-geometry-125.png`／`recon-geometry-150.png`、`raw-import-125.png`／`raw-import-150.png`。不是发布 EXE 或物理桌面截图；Darwin 未运行 FDK 或 GPU。
- **Hegel · 主窗隔离验收：** 在未切换的独立 Win32 桌面，以 `1500×920`／有效 DPR `1.5` 和窄窗 `1040×650`／有效 DPR `1.875` 验证主窗。控件不与成像区相交，窄窗 Z 输入完整；Intel UHD 770 的实际 Vulkan 投影在换帧后中心标记由 `0` 变为 `70`。窄窗右下状态文字省去容量尾部，左侧规格及上方导入结果仍可见，是非阻断细节，待优化。未验物理高对比度。整窗 PNG 是 Qt 客户区截图，不含嵌入的 Vulkan 画面；真实 Vulkan 帧另存回读，不与整窗合成。证据：`test-results\hegel-mainwindow-fluent-20261130\ACCEPTANCE.md`。
- **Linnaeus · 重建导航离屏小样：** 从生产主窗实际按钮载入小投影，进入「重建」后确认参数再开始。默认不选外部明场，`Auto` 在真实 RTX 4060 上走 CUDA、进度达 `100%`，三张切片与上一版对应文件哈希一致。证据只到 `setSlice`，不涵盖物理呈现、大卷或原样发布 EXE 重建。
- **验收边界：** 不把随包加载、Qt 客户区截图、隔离桌面 Vulkan 换帧和 Auto RTX 离屏小样拼成发布 EXE 的大卷 GUI 端到端通过；真实大投影物理 GUI 未验收，Qt `00067` 仍未关闭。

### 2026-11-30：输入控件滚轮、可空、外置单位及表单样式（已交付归档）

- **当期契约：** 数值输入和关闭的下拉不因滚轮改值；保留父滚动区、导航滑条、键盘和下拉点击。可清空数值草稿，切换焦点后仍为空，必填缺失不得沿用旧值提交；在字段外显示单位，编辑与复制仅含数字。Ampere 负责生产接线；Curie 的 Fluent 样式只对生产根属性 `vgFluentForm` 范围启用。
- **Darwin · 独立回归（候选源码）：** `VGProMax/tests/uiwheel` 用 Qt 窗口级滚轮事件对照同工具链旧版 `ReconPanel` 对象与候选生产源码，不安装测试过滤器。旧版复现滚轮改值；候选版的聚焦／未聚焦整数、浮点、关闭／可编辑下拉，以及真实重建参数弹框、嵌套滚动单步转交、键盘、下拉点击和导航滑条断言均通过。生产重建与 RAW 表单的数值契约也通过：单位不进入编辑文本或剪贴板，清空后不被补回，必填确认受阻，补全后可确认；重建覆盖整数、正小数和零／负角，并比对未提交时的完整旧快照。既有 32 字段回归改为逐项核对外置单位和原精度，并已通过候选复跑；该次全字段实跑早于最后一次共享数值控件头文件更新，不记为冻结后重跑。
- **Darwin · RAW 默认值修后复核（旧表单历史用例，非当前投影 RAW 操作）：** 首次打开真实 RAW 表单，两项偏移均显示合法 `0 B`，夹具不编辑它们。`3×2×4 UInt16` 临时合成 RAW 的列间距填 `0.000001 mm` 后直接点「加载」，表单接受，两项偏移在真实请求中仍为 `0`。独立重开后分别主动删空每项偏移，Tab 与点击「加载」后仍为空且拒绝生成请求；未读取或导入像素。
- **Darwin · 冻结源码核对及生产表单截图：** RAW 默认值实测所用 `RawImportDialog.cpp`（`2E3A621B…7933`）和 `WheelNeutralEditors.h`（`6755D523…78C`）与冻结版 SHA-256 一致；另核对 `ReconPanel.cpp`（`243EA572…E81D`）、`ReconPanel.h`（`4B87E7C5…57E6`）、`FluentControlsStyle.h`（`A694A13D…A714`）和 `app/main.cpp`（`1C4C8D25…2A39`）。未重复已运行的回归。
- **截图证据：** `VGProMax/tests/uiwheel/Test-UiWheelContract.ps1 -Capture` 在 Qt `6.12.1 offscreen`、DPR `1.25` 下，从生产面板按钮打开实际「重建参数」表单，调用生产启动使用的 Fluent 安装函数，未为单个控件挂样式。`x64/uiwheel-contract-9d090ec9a97649c5bc7aa0bd74526b61/` 中的 `recon-parameters-normal.png`、`recon-parameters-focused.png`、`recon-parameters-cleared.png` 均为 `950×700`；几何页可见正常值、焦点线，以及 SDD 与起始角框内清空后仍留在框外的 `mm` / `°`。
- **Curie · 样式专项：** Qt `Fusion` 与 `windows11` 风格对照、`125%`／`150%` 缩放的浅色／深色表单通过；不计为物理桌面或 Windows 系统高对比度认证。
- **Linnaeus · 最终表单应用离屏小样：** 通过键盘填写最终生产表单，从 `MainWindow` 正常操作开始；SDD 清空时拒绝提交，补回后默认 `Auto` 走真实 RTX 4060 的 CUDA 路径。三次实际 FDK 会话的入参与可选明场版一致；按默认不选明场、选择明场、清除明场、坏文件保旧四阶段采集的 12 张切片，与上版对应文件逐张 SHA-256 一致。证据仅到 `setSlice`，不含物理呈现或原样发布 EXE 的端到端操作。
- **效力边界：** Darwin 的截图来自用合成输入打开的真实生产表单，不是控件样板或从默认 Release EXE 截取；Darwin 未运行 FDK 或 GPU。正式大投影 GUI 未验收，Qt `00067` 仍是独立未关闭项。

### 2026-11-30：CUDA 应用调用性能对照（独立小样证据）

- **Russell · 历史口径核对：** 旧 RTX 诊断使用全幅 360 帧，输出是局部 `256³`、`0.125 mm`；`28.98 s` 含读入约 `2.74 s`、同步 Push 约 `25.92 s` 等，不是 GUI 用时。应用默认 `512×512×384`、`0.2 mm`，默认输出体素为旧诊断的 6 倍，不意味着耗时 6 倍；用户实际提交的参数未知。
- **Linnaeus · 冻结源码 A/B：** 用 `085E8085…` 对应冻结快照、同一正式 DLL 和相同内存输入，在 RTX 4060 上用 `192×192×240 → 128³` 无外部明场夹具；两条路径各暖机一次、AB／BA 交替四组。直调／应用同步 `Run` 中位 `492.96/496.44 ms`，设备就绪中位 `496.37/499.93 ms`；应用从点击到三向 `setSlice` 中位 `529.32 ms`，不含物理呈现。该进程首次应用预检观测 `1.737 s`，不是冷启动 A/B 差值。
- **效力边界：** 所测路径无二次重建和整卷回传；未重跑用户真实大投影，不能外推大卷 GUI 时间。证据：`test-results\cuda-application-ab-20261130-linnaeus`。

### 2026-11-30：外部明场可选（已交付归档）

- **当前使用路径：** 导入有效的 `UInt16` 投影，在「重建参数…」填写扫描几何和输出参数。无需进入「校正」页选文件；已有选择时可在该页点「清除」。其他参数有效即可「确定」并点「开始重建」。留空使用默认 `I₀=65535`，仍做归一化和负对数，不是跳过强度变换。需要外部校正时，选择与投影宽高一致的单帧 `UInt16` RAW 或 TIFF；选中的文件无效时明确报错，不静默改用默认值。
- **Ampere · 面板实现：** 「校正」页提供选择和清除，文件路径非空时才检查文件；留空不阻止确认。此行为取代旧版「必须选择明场」的门槛，下节选文件的专项证据保留，不追溯算作无明场测试。
- **Russell · 控制器修正及 CPU 实测：** 定位旧版阻断重建的检查在控制器，而不是 FDK。修复后留空不查文件，提交 `lightImage == nullptr`；CPU、CUDA 原有路径均以 `I₀=65535` 做归一化并取负对数。有效明场使用逐像素 `I₀`；坏文件明确报错，在旧卷退役前停止。另实跑调试强制 CPU 的无明场重建通过。
- **Darwin · 32 字段独立复跑：** 用更新后的生产面板源码在 MSVC x64、Qt `6.12.1 offscreen` 运行原 `Test-ReconParamAllFieldsRoundTrip.ps1` 一次，退出 `0`；已配置有效外部明场的参数往返和既有边界断言通过。夹具原本即创建两份真实临时单帧 RAW，无需修改。未重跑面板生命周期或 FDK；无明场运行结果见下项。
- **Linnaeus · 应用独立离屏小样：** 使用正式 FDK 和 `VolumeSlice`，从 `MainWindow` 仅填写几何与输出、不访问「校正」页即可开始；默认 `Auto` 选择 CUDA（RTX 4060 Laptop），进度到 `100%`；三向 `9×7`、`9×5`、`7×5` 切片值均有限且非恒定。同一会话选用明场时 `192/192` 匹配；清除后各结果哈希逐一恢复为无明场基线。截短为 `382/384 B` 的明场未创建新会话，保留旧体和滑层。证据只到 `setSlice`，不验收物理渲染或大卷。应用复跑入口：`test-results\optional-bright-field-offscreen-20261130-linnaeus\Build-Offscreen.ps1`。

### 2026-11-30：应用内重建可用性、图像等比显示与参数单弹框（GPT-6.2 Sol，已收口归档）

- **实施目标：** 确保用户能在应用内从参数设置、提交重建到查看结果；所有重建参数集中在同一个弹框，并由应用接线用于本次重建。图像显示和窗口缩放应保持正确宽高比，有物理间距时按物理比例显示，不拉伸。
- **交接与署名：** Laplace 完成初始计划登记，Pasteur 完成工程预检；两位随后退出本轮，保留这两项初步贡献，不计作最终构建或独立验收。Darwin 接管唯一计划及 `ReconParam` 独立回归；Anscombe 接手正式构建与工程交付。Curie 负责渲染，Ampere 负责弹框和旧面板回归，Russell 负责应用接线，Hegel 和 Linnaeus 分别独立验收显示和应用内重建。Hooke 本轮无任务。
- **证据边界与剩余风险：** 独立小体到 `setSlice`、隔离桌面绘制、随包初始加载、原样 EXE 启动至主窗口，是不同范围的证据，不合并为正式包导入、重建至滑层的端到端通过。前轮正式 FDK DLL 的真实 360 帧 GPU 诊断不计为本轮应用验收；真实大投影物理 GUI 未验收、未获准复跑。3D 与生产跨卡路径未由本轮专项验收，Qt `00067` 仍为发布前问题。

**实施方报告（按执行者署名，不计作独立验收）：**

- **Curie · 渲染终报：** `MprCanvas` 从铺满 framebuffer 拉伸改为在实际像素空间居中等比绘制。两个宽／高目标中的圆由 `92×102`、`52×182` 像素分别变为 `92×92`、`52×52`。3D 对照未见拉伸，未改 3D。
- **Ampere · 参数弹框定稿：** 单弹框含「探测器与扫描几何」「校正」「输出体」「调试」四页，确定只保存，取消、Esc、关闭丢弃草稿，主面板保留后端／进度。明场 RAW 宽高随投影派生、只读；路径、端序、文件头字节偏移可设。另修正投影尺寸、体素步距和轴朝向三块边界，独立验证见 Darwin 专项。
- **Russell · 应用接线与隔离自测：** 当时投影首帧与换帧均使用导入的 X/Y 间距，未知时按方像素（当前投影 RAW 不询问间距）；移除 MPR 外层 Qt 等比容器，由 Vulkan 计算。提交只读取一次确认快照；该轮版本要求选明场，读成功后才退役旧体，必选门槛已由上节可选规则取代。隔离小夹具已通过 RAW 大端 `13 B` 头与实际 `Auto` RTX 三向切片、CPU 合法单页 TIFF、坏明场保留旧体。TIFF 由控制器按元数据校验为与投影同宽高的单帧 `UInt16`。以上为 Russell 专项，不是 Darwin 或 Linnaeus 的实测结果。

**独立验收终报（按执行者署名）：**

- **Linnaeus · 最终源码独立小体链路：** 使用生产 `MainWindow` 组件和实际按钮，载入 `16×12×2400 UInt16` 小投影和校正页明场；真实 RTX 4060 用默认 `Auto` 完成 FDK，应用安装 `9×7×5 Float32` 设备驻留卷，明场 `192/192` 正确，实际送入 DLL 的非默认带符号几何与上一轮一致。正式 `VolumeSlice` 到 `MprCanvas::setSlice` 的三方向、滑层及坏明场保旧共 9 个 `.f32` 文件与上一轮逐个 SHA-256 一致；坏明场在新 `Create` 前拒绝，保留旧卷、切片和层位。Qt `offscreen` 副本绕开 Vulkan 启动门禁，用 2D spy 与 3D 接收点，证据止于 `setSlice` 实参，不是原样发布 EXE 或大卷 GUI。证据：`test-results\unified-recon-offscreen-20261130-linnaeus\final-panel\RESULT.md`。
- **Hegel · 当批显示源码独立验收（历史）：** 在未切换的隔离桌面实际读取两帧 `120×60 UInt16` 投影，未操作用户桌面。旧版可填投影列／行间距，`1:2.5` 为当时的测试条件、不是当前投影 RAW 使用步骤。该条件下，两帧旧画面均 `1220×770`，新画面均 `616×770`、左右留白各 `302 px`；换方像元后两帧均 `1220×610`、上下留白各 `80 px`。Intel 与 RTX 的比例、居中均通过；RTX 在有效 DPR `1.875` 的方像元相关用例有一个右下角边缘像素差，按容差接受，不是裁行、裁列或拉伸，也不称严格逐像素边缘全过。三向 MPR 走同一显示路径，应用层像素回读只另验 XY；不据此验收 3D。证据：`test-results\hegel-image-aspect-20261130\ACCEPTANCE.md`。

**最终构建与兼容回归（按执行者署名）：**

- **Hegel · 默认 CUDA Release 原样启动通过：** 在未切换的独立 Win32 桌面实际启动默认目录的 `x64\Release\VGProMax.exe`，确认创建主窗口；运行前后 SHA-256 均匹配上述 `8D79E451…DB49`。现有自动化无法枚举该隔离桌面里的窗口，因此未在这个正式 EXE 上操作导入、重建及滑层。这是自动化覆盖限制，不是程序启动失败，不计为正式包端到端通过。
- **Anscombe · 投影所有权回归已收口：** 旧测试替身缺 `Recon_ProbeBackend`（FDK 导出 `#17`）曾报 `LNK2019`；补齐测试替身后，原投影输入所有权回归脚本通过。此项不计为真实大投影导入或另外一次生产构建。
- **Ampere · 原面板回归已收口：** 仅改 [`ReconPanelTests.cpp`](VGProMax/tests/reconpanel/ReconPanelTests.cpp)，按 `QLabel` 验证只读实际宽、高、帧数 `16/12/24`，保留全幅不匹配、取消／Esc／关闭、确认不启动和在途锁定断言。原 `Test-ReconPanel.ps1` 在 x64、Qt `6.12.1 offscreen`、MSVC `/W4 /WX` 下通过，退出 `0`；未动生产代码、脚本或发布包。本次通过替代首轮冻结回归中的旧控件类型断言失败，不与 Darwin 全字段回归合并计数。

**Darwin · 公共 `ReconParam` 与确认快照（全字段离屏往返已实测）：** `reconstructionSettings()` 按值返回 `{parameters, backend, brightField}`。逐项对照 [FDK 公共头](FDKRecon/include/ReconApi.h#L8)、[面板控件](VGProMax/ui/reconstruction/ReconPanel.cpp#L196)和[快照映射](VGProMax/ui/reconstruction/ReconPanel.cpp#L481)：

| 公共字段 | 所有权、单位与当前 UI 边界 |
| --- | --- |
| `ImageWidth`、`ImageHeight`、`ImageFullWidth`、`ImageFullHeight`、`ImageQuantity` | 实际宽高（像素，至少 2）和帧数（正整数）由投影派生、只读。全幅宽高默认随投影；可编辑草稿，但 FDK 不支持裁剪，故必须与实际宽高一致才能确认。当前 UI 对单项超过 `INT_MAX` 或投影字节数超出可寻址范围明确报错，不截断元数据。 |
| `RotateDirection`、`DataType` | 分别可设 `0` 顺时针／`1` 逆时针，及 `0` Float32／`1` UInt16；不转换枚举值。 |
| `StartAngle`、`AngleExtent` | 可设，度，4 位小数；起始角 `[-100000, 100000]`，范围 `(0, 100000]`，不限定为 `360°`。 |
| `SDD`、`SOD` | 可设，mm，4 位；要求 `0 < SOD < SDD ≤ 1000000`。SOD 到转轴参考中心，不是到轴线的垂距。 |
| `DetectorOffsetV`、`DetectorOffsetH`、`AxisOffsetH` | 可设，mm，4 位；各为 `[-100000, 100000]`，保留正负号，另要求 `abs(AxisOffsetH) < SOD`。 |
| `AxisRotateX`、`AxisRotateY` | 可设，度，4 位；各为 `[-180, 180]`，保留正负号；组合倾角须满足 FDK 的归一化轴向 `Z > 1e-4`。 |
| `PxSize`、`PySize` | 可设，mm，6 位；列／行分别对应，要求 `(0, 10000]`。 |
| `Rxn`、`Ryn`、`Rzn` | 可设，X/Y/Z 三轴体素数各为整数 `[1, 16384]`。 |
| `RxStep`、`RyStep`、`RzStep` | 可设，mm，8 位；确认要求各在 `(0, 1000]`，零／负草稿报错，不钳到正值。 |
| `VoxelxOffset`、`VoxelyOffset`、`VoxelzOffset` | 可设，mm，4 位；各为 `[-100000, 100000]`，三轴独立、保留正负号。 |
| `VoxelxRotate`、`VoxelyRotate`、`VoxelzRotate` | 可设，度，4 位；各为 `[-360, 360]`，与转轴倾角独立、保留正负号。 |
| `lightImage`、`deviceId` | 都不直接可设。`lightImage` 在面板快照为 `nullptr`，控制器成功读入明场后生成本次提交的指针；`deviceId` 固定默认 `0`、CPU 忽略。调试后端策略单列，不是设备编号；非零 CUDA ordinal 无应用入口，是否开放选卡待产品确认。 |

- **实测通过：** Qt `6.12.1`、MSVC x64、`offscreen`，以 `37×23×41` 合成投影元数据和两个合成单帧 RAW 明场，走生产弹框「打开 → 编辑 → 确定 → 重开」。两套均核对 32 个公共字段（25 项可设置、5 项投影字段、2 项非直接设置）及后端、明场元数据。未发现可表示值漏传、轴错位、符号反转或单位换算；确认快照按 ABI 转为 `float`，重开从面板保存的 `double` 恢复，未二次按 Float32 舍入。含 `427.6543°`、三轴不同值、两个输出类型、两个旋向和所选上下边界。RAW 路径转绝对路径、端序和 `29/57 B` 头偏移保真，宽高只读；`headerOffset` 的 UI 上限为 `INT_MAX` 字节，快照类型为 `uint64_t`。TIFF 后缀只测 UI 禁用 RAW 头／端序，不测文件解析。
- **修后三块边界独立通过（Ampere 实施，Darwin 验证）：** 最终面板源码的全字段回归与同批离屏补测均退出 `0`。(1) `65536×65537×1000001` 纯元数据在确认快照和重开只读标签中原样保留；分别改错全幅宽／高、输入超过支持范围的维度或令总字节数超出可寻址范围，均明确拒绝、不截断。(2) XYZ 单位 `mm`、显示 8 位小数；分别用 `0.0009`、`0.0008`、`0.0007 mm` 验证确认和重开保真，三轴各自拒绝零及 `-0.0009 mm`。(3) 合法非零倾角可确认，`(100°, 0°)` 被拒；非法草稿不发保存或开始信号，已确认快照逐字段不变。[FDK 全幅与几何约束](FDKRecon/core/ReconGeometry.cpp#L9)只做源码对照，Darwin 未运行 FDK。
- **复跑入口：** 从 x64 Visual Studio Developer PowerShell 进入仓库根目录，令 `$qtRoot` 指向本机 Qt 6.12.1 MSVC x64 SDK，再运行 `& .\VGProMax\tests\reconparams\Test-ReconParamAllFieldsRoundTrip.ps1 -QtRoot $qtRoot`。只需合成数据；仅编译测试、生产 `ReconPanel.cpp` 和 MOC，产物隔离于 `x64/recon-all-fields-*`，只链接 Qt，不启动主程序或运行 FDK，也不替代独立应用／绘制验收与正式构建。

### 2026-11-28：日常重建后端与面板状态展示（GPT-6.2 Sol，已验收并归档）

- **已核实的旧版缺陷：** `Automatic` 会把 CUDA 初始化失败、显存分配失败等错误当成切换到 CPU 的理由；重建面板等到任务结束才公布实际后端。本轮修复后端回退和通知时机，不是只改文案。
- **用户确认的策略：** 日常默认 `Automatic`，优先 CUDA；仅确认没有受支持的计算硬件时才自动使用 CPU，不走 Vulkan Compute。CUDA 初始化或执行故障必须明确报错，不得静默改用 CPU。手动强制后端只用于调试；重建面板须常驻显示本次实际采用的后端，使用 CPU 时同时显示原因。
- **Linnaeus · 库侧策略（已冻结，专项通过）：** `Automatic` 仅在可靠的 Windows 硬件盘点确认没有 NVIDIA 计算硬件，或确认所有可核实的候选设备均低于本构建的算力门槛时，才选 CPU；受支持的 RTX 正常可用时选 CUDA。不尝试 Vulkan Compute，也不把驱动/初始化故障、构建缺 CUDA、设备被屏蔽、显存失败、指定设备错误或运行故障视为硬件不支持。未启用严格门禁的旧 Host 路径和显式后端策略不变。
 - 新增轻量预检 `Recon_ProbeBackend`（导出序号 `17`），不分配整卷，既有导出序号 `1–16` 保持不变。预检只供提前判断；应用在本次重建句柄创建成功后立即根据该句柄公布实际后端，不等任务结束。最终面板结果见 Hegel 的离屏验收。
 - 库侧通过 8 项真实测试与 6 项注入测试；小型 RTX 用例为实机，纯 Intel 和全部候选为低算力老卡的情形仅用注入。未使用全量数据或物理桌面；不计为应用调度、面板或最终冻结版的独立验收。
- **Ampere · 重建面板（已实施，离屏专项通过）：** 顶部常驻、可键盘访问的「本次重建后端」与配置策略分开。开始、显示、终态三个入口均按请求 ID 区分；成功、失败或取消时保留已公布的实际后端，新请求清除旧状态，旧回调不能覆盖。普通模式默认自动优先 CUDA；强制选项仅在调试区提供，收起调试区即清除指定后端。
 - Qt 6.12.1 离屏状态测试及 `/W4 /WX` 编译通过。面板专项示例使用模拟设备和进度，不作为真实硬件截图或整链证据；Hegel 的独立离屏实机小样验收另记。
- **Russell · 应用调度与后端通知（已实施，专项通过）：** `Create` 成功后从句柄确认实际后端，以实际 CUDA 设备序号查询卡名；若仅名称查询失败，显示实际设备序号，计算仍留在显存。预检或创建阶段尚无成功句柄时，不公布实际后端。真实 RTX 小体在 `Run` 前、运行中及成功／失败／取消终态均显示 `CUDA · NVIDIA GeForce RTX 4060 Laptop GPU`。
 - 控制器的 `requestId` 跨投影单调递增；15 项后台／离屏用例通过。无卡注入下 `Automatic` 允许 CPU 输出 `UInt16`；有受支持设备但不支持驻留 `UInt16` 输出时，在退役旧卷前提示。上述为调度专项。
 - `VGProMax.exe` = `23D877EA1B5F2599BE0DE07808C74BA9FE677B056FB9E3EB2D4D08F7A0E0C775`
 - `FDKRecon.dll` = `B0664DB89E702493B3254AC24DB656D6143172806348CCA9F5C0A9A073023058`
 - `VolumeSlice.dll` = `914855AF0C930103BC532E67AA8DED6B2D89265E7C345D893D6D1514B9AE2AF2`
 - 原 `VGProMax.exe` 的 `BFAF5D091A23F4A28A1A61195CB46CC0EF709AA17CEE46F36920108025C96D91` 仅保留为中文修订前基线，已被 `23D877…` 替代，不计为最终公共 EXE。
- **Hegel · 独立离屏小样（已取得阶段证据）：** 用同源生产 Qt 控件在真 RTX 上跑完默认 `Automatic`，取得实际 CUDA 卡名和离屏区域图；无卡／低算力条件用注入，实际执行 CPU 重建。驱动、创建句柄或运行错误用例均未回退 CPU。该证据不是物理桌面或真实 360 帧端到端验收。
- **Hegel · 修正后烟测独立复核（5/5 通过）：** 后端功能判断正确；另外发现正式界面把 CPU 自动回退原因原样显示为英文。
- **Russell · CPU 原因中文化（已实施，4 项离屏用例通过）：** 应用按类型化的请求策略和实际后端生成摘要。普通面板在 `Auto` 实际选 CPU 时显示「未检测到本版本支持的 CUDA 计算设备，已自动使用 CPU。」；显式 CPU 显示「调试指定 CPU」；RTX 显示实际型号。底层英文分支诊断只写入调试日志，不用于判定或普通面板展示。重建库与后端选择策略不变。
- **Hegel · 最终独立离屏验收（4/4 逐字匹配）：** 用最终冻结的生产 Qt 源码和字节未变的正式 DLL 运行。真实 RTX 上默认 `Automatic` 完成小体 CUDA 重建与正式 CUDA `VolumeSlice` 切片，显示实际 CUDA 设备型号；注入「无候选」与「全低算力候选」两种条件时均实际执行 CPU 重建并显示中文自动回退原因；显式 CPU 显示「调试指定 CPU」。运行中和结束后均可见。另对最终公共 EXE（`23D877…`）静态核对两条新中文文案，均通过；修正后烟测独立复核 5/5。静态核对不等同于从最终 EXE 做物理桌面端到端测试。
- **六位 GPT-6.2 Sol 署名：** Linnaeus（库策略、旧烟测修正）、Russell（应用调度与通知、CPU 原因中文化）、Ampere（重建面板与离屏专项）、Hegel（独立离屏小样、烟测复核、最终面板与 EXE 静态核对）、Pasteur（CUDA Release/Debug 冻结构建与哈希，另记录第三份 CPU-only 历史 EXE）、Laplace（唯一项目计划、汇总与文档自检）。本轮仅在实机小样、注入、离屏和静态核对范围内验收，未接管物理桌面，不改变上一批真实 360 帧 DLL 诊断及物理 `Esc` 停止后 GUI 未验收的证据边界。未获准复跑，不新增工作。

### 2026-11-28：加载尾段分段实测与真实投影 FDK（GPT-6.2 Sol，已归档；生产 GUI 未验收）

**本批判定：** 加载尾段已确诊，未优化。真实 360 帧仅正式 FDK DLL 的强制 CUDA 诊断通过，经 Hegel 独立审计；未整卷回读。新产品的单一只读 Host 映射、严格 FDK 设备输出门禁、正式 CUDA `VolumeSlice` 及同卡 Vulkan 3D 已通过各自专项，Russell 的主窗口驻留接线通过隔离小体，Pasteur 的 CUDA Release/Debug 构建通过。生产 GUI 在物理 `Esc` 后停止，未完成端到端验收，不等于发布完成。

- **Ampere · 加载尾段分段测量（已确诊，未优化）：** 仓库外同版 Release，Intel UHD 770，`290.16 MiB` 夹具，测量 3 次。以下结果与此前冻结 EXE 的独立桌面心跳记录分开归档。
 - **控件 `100%` 前：** `88%` 到控件 `100%` 的基线为 `400.2 ms`，其中 GUI 整卷范围扫描耗时 `308.0 ms`（三次 `300–314 ms`），是所测主要耗时。最后一次实际系统读取返回到 `Ready` 仅 `0.034–0.041 ms`，不代表完整读取耗时；MPR 约 `43–47 ms`。
 - **控件 `100%` 后：** 首次含卷的 3D 帧，CPU 准备 `349–492 ms`，GPU 上传约 `97–103 ms`。未测 DWM 或物理屏幕可见时间，控件 `100%` 不能当作首帧可见的凭证。
 - **后续建议（未实施）：** 在后台逐块计算精确 `min/max`，不另复制整卷，并让 3D 复用归一化范围。不得增加第二卷、改变模块边界或颠倒先退役后读入／分配的顺序。此计时专项未改生产代码，也不把全程无卡顿改记为通过。
- **Russell · 真实投影标定字段与旋向换基：** 用户提供的 `UInt16 3072×3060×360` 真实投影元数据与本次标定匹配。模型字段和旋向已明确换基；独立前向公式与原模型分别对 `360×6` 个实测球心观测计算重投影误差，RMS 均为 `0.469465 px`。这是前向模型复核指标，**不是本次重建精度**。工程测试采用换算后的 FDK 参数，不直接拷贝原拟合的 `SOD`、`SDD`、`offX`、`offY`；`0°` 是首帧相对基准。未发现配套实测 `I0/dark`，不计为已验证实测明暗场校正；未确认参数不猜填。
- **内存预检与已取代的诊断提议：** 旧应用路径会深拷整个投影栈，两份投影已超过 `12.6 GiB`，尚未计入重建输出与工作区；当时内存预检拦截了全文件直载。这是应用实现造成的副本，不是 CUDA 要求。先前的「Host 整卷导出 → GUI 再载入」仅是诊断提议，已被新路线取代，不计为本轮实施或验收完成项。
- **本地测试与正式应用的强制 CUDA 约束（正式应用待验）：**
 - **投影输入：** 主存中的完整投影至多一份，由单一所有者按只读方式持有。预览和作业共享该只读数据源或同一只读文件后备，也可按帧有界读取，不再深拷整栈。通过有界暂存做 H2D；保持先退役旧卷、再为新卷分配的顺序。
 - **重建与借用：** 正式 `FDKRecon.dll` 显式强制 CUDA，投影滤波、重建累加和完整 `Float32` 结果均在显存。应用在首次 Run/Push 前调用 `Recon_RequireDeviceOutput`，重建完成后通过 `Recon_GetDeviceOutput` 借用只读设备体；由应用持有 FDK 句柄及实际 CUDA 设备/上下文，管理同步、取消与退役，直到设备体消费者完成后才释放。禁止整卷 D2H、Host 体导出和 GUI 重载；CUDA 不可用或任何本轮操作失败均明确报错，不回退 CPU。接线已完成，生产 GUI 未验收。
 - **切片与显示：** `FDKRecon`、`VolumeSlice` 双向无依赖；应用将借用的设备数据视图、几何及同步信息交给切片，切片不接 FDK 句柄。在 RTX 上提取切片，跨到 Intel 显示时只传最终二维；3D 仅在绑定匹配的 RTX 时启用，否则明确不可用，不跨设备传整卷。生产 GUI 的设备体交接与退役、正式 CUDA 切片和跨卡交接仍须以实际运行证据验收，不以旧 CPU/Host 路线替代。
- **Hooke · 正式 `FDKRecon.dll` 强制 CUDA 六球 ROI 实测（已完成，仅 DLL）：** RTX 4060 Laptop 强制 CUDA。全幅 `3072×3060` 原帧 `0–359` 按 `batch=1` 输入，共 360 次投影 H2D、360 次反投影，另有 1 次 `I0` H2D。输出 `256³ Float32`、`0.125 mm`，输出设备体分配 `64 MiB`（非总显存峰值）；总耗时 `28.98 s`，其中读取 `2.74 s`、DLL `25.92 s`。
 - 全程 D2H 仅为 `3 × 262144 B` 的二维数据和 `24 B` 的 GPU 统计，共 `786456 B`。`16,777,216` 个体素均为有限值，异常 `0`。未导出 Host 整卷，未由 GUI 重载；二维 D2H 记录不代表正式 `VolumeSlice` 切片或跨卡 GUI 验收。
 - `I0` 取边缘非零、非饱和样本的 `P99.5` 估计，`dark=0` 为假设；缺少实测明暗场，不作定量标定或重建精度结论。公开复跑需自备授权输入，合成样本只复现流程，不替代这批真实投影实测。
- **Hegel · 首批真实 360 帧独立复核（仅正式 FDK DLL 运行）：** 核对完整的 GPU 体素统计及 `4` 次 D2H（`3` 张诊断切片和 `1` 次 GPU 统计回读），并用三张诊断切片生成预览。预览不入仓；这不是生产 GUI、正式切片或跨卡显示实测。
- **Ampere · GUI 投影输入消双栈（已实施，专项通过）：** 移除了 `ReconController::brightFieldFinished` 中的 `vector.resize` 和整投影栈 `memcpy`。预览与重建任务共享同一个不可写的 `AppProjectionInput`，向 `Recon_Run` 传入同一数据地址。Windows 下兼容的紧密排列小端 `UInt16` RAW 使用单个只读文件映射；其他格式解码后只保留一份应用拥有的数据。
 - 隔离 Release Qt/MSBuild 构建通过；实测覆盖超过 `4 GiB` 的映射偏移、映射期间禁止替换或写入文件、取消时的所有者析构，以及 Intel 上的逐帧预览和 CPU 重建烟测。上述为输入专项，不是强制 CUDA 整链验收。
- **Linnaeus · FDK 严格设备输出（已实施，DLL 自测通过）：** 新增可选、向后兼容的 `Recon_RequireDeviceOutput(handle)`。须在该句柄首次 Run/Push 前启用，按句柄锁存，`Recon_Reset` 后仍有效。当前仅支持完整驻留 CUDA 显存的 `Float32` 输出；CPU 后端、`UInt16` 输出或需要 slab 分块均报错，不改走 Host。原有 15 个导出及其序号不变；未启用该要求时，原有 Host/slab 路径保持不变。
 - 自测中，严格驻留成功路径 `0` 次 D2H；启用严格要求后强制 slab，返回错误且无进度、无 kernel 启动、无 D2H；未启用要求的旧 slab 对照有 `25` 次 D2H。这是 DLL 自测，不是后续正式 GUI 实测。
- **Curie · 同卡 CUDA → Vulkan 3D（已并入 `Volume3DCanvas`，独立真机专项通过）：** 匹配设备 UUID/LUID/node，通过 Win32 外部信号量、CUDA stream 与 Vulkan fence 同步。持有 `CudaVolume` token，由 CUDA 直接写入 `R32_SFLOAT` 格式的 `VkImage`，不做 Host 整卷快照或 Host staging。
 - `65×47×31` 真机专项：RTX 的 ray casting 输出正确，隐藏页替换和销毁回归通过，按 Vulkan 句柄核对了资源退役；Intel 在分配前以 `WrongAdapter` 拒绝，MPR 不受影响。Nsight 记录 `3` 次 Device → Array、`0` 次 CUDA 与 Host 间拷贝。3D 纹理仍需额外 `4 B/体素` 显存；未注入设备丢失或显存不足（OOM）。本项不替代生产 GUI 运行证据，也不关闭 Qt `00067`。
- **Russell · 主窗口 CUDA 驻留路径（已接线，隔离小体专项通过）：** 首次 `Recon_Run` 前启用严格设备输出。应用中介持有 FDK 输出所依附的句柄及实际 CUDA 设备/上下文，调用正式 CUDA 切片，最终二维可在 Intel 显示。3D 在启用前只绑定匹配的 RTX，否则明确不可用、不搬整卷。退役严格按 3D 同步 → `Slice_Destroy` → 释放 FDK 最后一个所有者执行，不在 DLL 间直传专有句柄。
 - 隔离小体覆盖强制 CUDA、`Automatic` 实际选 CUDA、与 CPU 对照的斜切/厚层、严格模式下需要 slab 时零进度拒绝，以及退役前拒绝 `UInt16` 输出配 CUDA/`Automatic`、保留旧体。`UInt16` 输出可显式走 CPU，不是驻留路径回退；与 `UInt16` 投影输入是两回事。旧 DLL 调用者路径不变。小体通过不等于真实投影生产 GUI 通过。
 - CPU/RTX 对照每个受测配置 `7,882` 像素，最大差 `0`；覆盖七种输入标量、旋转、偏移、厚层、体外补零和错误指针。Compute Sanitizer memcheck 为 0 错误、0 泄漏。此为切片专项，不是生产 GUI 实测。
 - 新冻结 CUDA Release SHA-256：`VGProMax.exe` = `883EEB52548B1F3CC08B76E3F153DB3A5FA28DFDD7F21F2C64DB1F75C46BB814`；`FDKRecon.dll` = `2EC1A3B5787E0E64B88A15118E98FA14553A35785B4BE93D7DA0B5E57E26153A`；`VolumeSlice.dll` = `914855AF0C930103BC532E67AA8DED6B2D89265E7C345D893D6D1514B9AE2AF2`。
- **Linnaeus · 新冻结 Release 的生产 GUI（已停止，端到端未验收）：** 核对 `VGProMax.exe`、`FDKRecon.dll` 和 `VolumeSlice.dll`，三件正式产物的 SHA-256 均与上述冻结记录匹配。第一次用 Nsight 注入 CUDA + Vulkan 跟踪时，在窗口出现前发生 `0xC0000005`，原因未确定。去掉 Vulkan 跟踪后，同版 GUI 成功启动；桌面自动化收到物理 `Esc` 后停止。
 - 未确认真实投影导入，未提交 FDK，未记录本次 GUI 的 D2H、切片或关闭。不能据启动判定设备体借用、退役、同卡 3D 或跨 Intel 仅最终二维通过，也不与首轮 DLL 诊断图、耗时或旧原型混算。
- **停止与公开边界：** 尊重物理 `Esc`，不自动续跑，不新增研发或测试。唯一后续是用户明确允许继续使用桌面后复测真实 GUI。本轮收尾仅离线修改、自检这份计划，不操作桌面。Git 不收录诊断图、私有原始数据、机器绝对目录、敏感几何或大二进制；本计划仅记录可公开的参数、来源、限制及复现步骤。

**本批八位 GPT-6.2 Sol 署名：** Pasteur（元数据／格式、CUDA Release/Debug 构建与 `VolumeSlice` CUDA 专项，另记录第三份 CPU-only 历史 EXE）、Russell（标定字段与旋向换基、前向复核、主窗口驻留接线与隔离验证）、Hooke（CUDA 后端与资源、正式 DLL 的 360 帧 GPU 诊断）、Linnaeus（FDK 严格设备输出实现与自测、冻结产物哈希核对和 GUI 启动/停止记录）、Ampere（尾段计时、GUI 投影输入消双栈与专项验证）、Curie（同卡 CUDA → Vulkan 3D 实施与真机专项）、Hegel（首批真实投影 DLL 诊断独立审计）、Laplace（仅离线维护本计划、归档及文档自检；未操作桌面或执行测试）。

### 2026-11-28：单卷替换与真实读取进度（GPT-6.2 Sol，已独立验收）

**本轮判定：** 单卷替换和真实读取进度已实现并独立验收，覆盖退役前取消或预检失败保留旧卷、退役后取消或失败留空，以及退役早于新卷正式读入或 FDK 分配。投影输入与输出体分开，必要的同卷 CPU/GPU 表示和测试夹具不计为另一输出体。**范围不含发布完成，也不含全程无卡顿通过。**

**八位专项执行者的署名结论：**

- **Ampere · 主窗口取消竞态与进度：** 修复预检已通过、但 GUI 尚未实际退役卷 A 时的取消竞态；实施方的隔离桌面确定性探针确认该窗口内取消仍保留 A。`256 MiB` RAW 读取到 `59%` 时取消，退役后的体视图留空，之后可重新加载，投影输入保留。可计量阶段显示实际进度，安装完成才显示 `100%`。本专项不计入最终冻结 EXE 的独立桌面结果。
- **Russell · 应用加载作业：** `AppVolumeLoadJob.h`、`AppVolumeLoadJob.cpp` 的 x64 Debug/Release `/W4 /WX` 专项通过，覆盖真实 RAW、多页大端 TIFF，以及 mock 在途取消与析构。未解锁时不启动正式读取，结果只可领取一次，作业代际处理正确；不以该专项代替主应用整包或桌面验收。
- **Pasteur · 冻结构建与 RAW/TIFF I/O：** 默认 x64 Debug、Release 的源哈希一致，均为 0 警告、0 错误，均使用 `ReconEnableCuda=true` 和 CUDA 13.5；两个 `VGProMax.exe` 各直接导入 `FDKRecon.dll`、`VolumeSlice.dll`。最终 EXE 的 SHA-256：
 - Release：`FADED7B704E2C70DCFC8F0334DC79D441CDD26C938773D6F84238E59E19719C2`
 - Debug：`3D89A9631B5F50CD1748BA307BB1FB953AA9C86831C939BAC76EA509171BB70F`
 - `RawDataTests` 双配置通过：RAW 分块、偏移及读取中截断，TIFF 多页、像素损坏及 32 位数据逐字节校验，取消不留下半卷。RAW 读取中截断仅为格式层实测，**不计为 GUI 实测**。未重编 libtiff。
- **Curie · 3D 退役与 Host 快照：** Intel UHD 770 和 RTX 4060 Laptop 的真实 Vulkan 可见页、隐藏页，创建与释放的句柄日志均匹配。即使没有下一帧，`retire` 返回前也释放了 staging、3D image 和两块 `VkDeviceMemory`；Host 快照共享原字节，不再复制整卷。保留真实 3D 纹理和 ray casting。未注入设备丢失；`vkDeviceWaitIdle` 期间 GUI 可能短暂停顿，不能据此归因 Linnaeus 观测到的末段超时。既有 `00067` 在该专项未复现，不等于已修复。
- **Hooke · FDK 门禁、应用交接与 RTX 实机补测：** `ReconController`、`ReconTask` 的两段门禁覆盖 CUDA 创建前放行，隔离 Qt 与 CPU 专项通过。FDK 结果直接写入最终 `QByteArray`，工作线程退出后由应用接管，交接事件只携作业编号，不携卷数据。RTX 4060 Laptop 强制 CUDA 无回退，`13×11×9 Float32` 默认模式与 `slabDepth=2` 均成功交付 Host；Nsight 分别记录 1 次、5 次 D2H，Compute Sanitizer `memcheck` 泄漏 0、错误 0，`synccheck` 错误 0。此小样本补测不覆盖 GPU 切片、跨卡或大卷峰值。
- **Hegel · 独立冻结白盒：** 白盒范围内无本轮阻断项。两种退役前取消（含 `AwaitingRetirement`）均保留 A、不启动正式读取；退役后即使 worker 已达 `Ready`，取消仍留空。新增 `AppVolumeRetirementTests.cpp` 和 `Test-AppVolumeRetirement.ps1`。
 - Intel/RTX 隐藏页的实际 `vkFreeMemory` 早于新卷 Host 分配；主窗口、切片、3D 的同卷 Host 数据地址一致，投影及帧索引保留。仓库外探针在真实 `Recon_CreateWithBackend` 入口验证强制 CPU、RTX CUDA 均先释放旧 Slice、Host 和 3D 资源再创建。
 - 两 DLL 互不依赖。当时的 FDK `Automatic` 在 RTX CUDA 可见时选 CUDA、不可见时选 CPU，后者已被本轮日常后端策略取代；强制 Vulkan Compute 返回不可用。这是历史 FDK 后端选择证据，不是 GPU 切片验收。
- **Linnaeus · 最终版独立桌面：** 仅计入上列 SHA-256 为 `FADED7…` 的冻结 Release EXE，不混入旧产物或 Debug 结果。
 - **RAW：** `290.16 MiB` 大端 RAW 实测进度 `64% → 88% → 100%`。文件选择取消、静态短 RAW 均保留 A；读取到 `39%` 取消后留空，随后可再次导入。另一次读取到 `57%` 时正常关闭，进程退出码为 `0`。
 - **TIFF、MPR 与重建：** 损坏多页 TIFF 在第 59 页第 173 行失败时，MPR 与 3D 为空；再载入正常 TIFF 后，原投影保留，帧位仍为 `19/32`。225 个 MPR 桌面采样的最大灰阶误差为 `0/255`，CPU FDK 与文件导入双向切换通过。
 - **响应性：** `125 ms` 心跳采样，至 `88%` 共 14 次、0 次超时，最大延迟 `25 ms`；从此到首次完成共 18 次、9 次超时，其中 6 次连续。**全程无卡顿未通过。** 该数据只能确定超时出现在末段，不能归因为读取、安装或上传中的特定一段。
- **Laplace · 计划归档与自检：** 仅维护本计划；统一核对八位署名、冻结 EXE 哈希归属、格式层与桌面范围、心跳结论和未关闭项，清除本轮已过时的待报状态，保留历史证据。本项为文档复核，不是另一次构建或验收。

**不计入本轮验收：** 物理 device lost 未验证，工业大卷内存与显存峰值未验收；Qt `00067` 仍为独立发布问题。GPU Slice 和仅最终二维的跨卡交接仍未接入应用，均不能用本轮的 CUDA FDK → Host 或 Vulkan 资源退役证据抵扣。

### 2026-11-28：四导出交付轮专项（GPT-6.2 Sol，已归档）

| 负责人 | 本轮安排 |
| --- | --- |
| Ampere | 投影逐帧预览桌面整链专项已完成；上一轮纯 C 导入库示例已通过。本轮 Release C11 导入库示例已实跑，六像素和两处行填充校验通过。 |
| Bernoulli | 复核 Qt 上游对呈现同步错误 `VUID-vkQueueSubmit-pSignalSemaphores-00067` 的记录和修复情况。 |
| Curie | 首版 3D 体纹理与 ray casting 已实现，双卡 1×/4× 专项通过；正式系统与大体积待验收。上一轮已完成 `VolumeSlice` 实体更名，见交接历史。 |
| Hegel | CUDA 设备输出及同设备切片原型已汇报；设备与主机 getter 的取消状态一致性修复及专项回归已完成。本轮仅完成新 GPU 候选文档核对，未新增 GPU 后端。 |
| Linnaeus | 已报告 Vulkan Compute 切片、RTX 单窗共享输出及真实 FDK 同卡和 RTX → Intel 跨卡探针。跨卡实测仅最终二维经主存；同卡和跨卡均仍报 `00067`，未集成到 DLL 或应用。上一轮已独立复核更名；本轮四导出接口独立复核、默认 CUDA Release x64 整包回归和 FDK `Automatic` 探针均已完成，见本轮结果。 |
| Pasteur | 上一轮隔离 C11 动态加载实测已归档。本轮四导出 C11 动态加载烟测在 Debug/Release 均通过，覆盖新取样约定、不可用后端报错及失败时输出不变。 |
| Russell | 已完成 CPU MPR 数值基准及上一轮公开 C 头和 CPU 实现。本轮已交付公开 C 头和 CPU/Host 实现，刷新 Debug/Release x64 DLL 和导入库；四导出、显式后端和新厚层规则已实测，见本轮结果。 |

**用户已确认：** 切片需做成可被外部程序直接调用的独立 DLL，目标为 CUDA、Vulkan Compute 和 CPU 三后端。RTX 做 CUDA 重建与切片、Intel 做 Qt/Vulkan 显示时，仅最终二维切片可经主存，不可隐式回读整卷。

**切片 DLL 取样约定（CPU/Host 接口已通过独立复核）：** `SliceRequest` 仍用具名 `XY`、`YZ`、`XZ`，输出 `width`、`height` 为 `uint32_t`。单一 `float spacing` 同时规定方形输出像素的边长及沿法线的相邻采样点间距；输入体的 X、Y、Z 体素间距保持独立。厚层仅用 `uint32_t slabPixels` 指定点数，`0` 按 `1` 处理；`N=1` 时每个输出像素只在切面上取一点，`N > 1` 时围绕切面对称取样，由调用方选择 Max、Min 或 Mean，首末采样中心跨度为 `(N-1)*spacing`。体外样本固定为零且参与归约。XYZ 旋转角及相对体心的 XYZ 偏移仍为 `float`；旋转按世界系右手固定轴 X → Y → Z，偏移沿世界轴且不随平面旋转。三向默认方向分别为 XY 列 +X/行 +Y、YZ 列 +Y/行 +Z、XZ 列 +X/行 −Z。字节容量和行跨度仍为 64 位。`VolumeSlice/docs/GPU_API_REVIEW.md` 仅为 GPU 候选说明，仓库外探针不代表 GPU 路径已接入应用。

**已核实的生命周期约束：** `Recon_GetDeviceOutput` 仅在 CUDA 重建完成且完整的 `Float32` 体数据常驻显存时提供同设备只读指针。现有 `ReconTask` 在 `Recon_CopyOutput` 后调用 `Recon_Destroy`，此后指针无效。若切片要在任务结束后继续读取 GPU 结果，应用须为 GPU 结果建立独立持有期，或在应用内部保留重建句柄直到消费者用完；重建句柄不传给切片模块。

**重建结果经应用接入切片的几何门槛（CPU/Host 已独立验收）：** [FDK 的实际网格](FDKRecon/core/ReconGeometry.cpp#L60-L64) 以 `(AxisOffsetH, 0, 0)` 加三轴体素偏移为体心，网格方向由转轴倾角和体旋转合成。接入前 `ReconController` 回装到 `RawVolumeData` 时主要传递尺寸、`spacing` 和标量类型，未保留同源体心和方向；仅凭 getter 的数据指针无法在物理坐标中定位斜切。应用以重建生产者实际使用的网格为准，在中性重建输出中保存同源体心和三条单位轴，再与尺寸和 `spacing` 一起提供给切片。Host 间距取自冻结并实际提交给 FDK 的 `float` 参数，再转为 `double`；八角点对齐见 Hooke 专项，非零姿态的桌面安装见 Ampere 专项，非零中心及组合旋转下的实际切片数值与显示对照见 Linnaeus 独立验收。应用适配层须显式将 FDK `RECON_DATA_FLOAT32`（`0`）和 `RECON_DATA_UINT16`（`1`）映射到 `SLICE_SCALAR_FLOAT32`（`6`）和 `SLICE_SCALAR_UINT16`（`2`），不能直接转换枚举整数，不改 FDK ABI。

**本轮接口调整前的专项结果（历史）：**

- **主会话 · 更名和接口简化前的整包构建与回归：** 用 MSBuild 构建 `VGProMax.slnx` 的 `Release|x64`（默认启用 CUDA），整包构建成功，当时的切片工程已纳入解决方案。该配置的 `RawDataTests`、`MprCoreTests`、`ReconSmokeTests` 均通过，CUDA 回归实际执行。此结果仅覆盖该整包配置和旧调用约定；不替换历史四套矩阵，不代替 `VolumeSlice` 迁移后的配套重编复测，也不代表应用已调用切片 DLL。
- **Bernoulli · Qt 上游与呈现同步：** Qt 的 `eab1295c` 修复了 QRhi 的同一 VUID（呈现信号量改为按交换链图像分配），不覆盖 `QVulkanWindow`；后者的 `8fc3bc67` 针对图像获取阶段的 `01779`。仓库外用 Qt 6.12.1 开启验证层复验：RTX 4060 Laptop GPU 确认启用 `VK_KHR_swapchain_maintenance1`，完成 `80/80` 帧，缩放后仍报一次 `00067`（退出码 1）；Intel UHD 770 当前驱动未暴露 KHR 或 EXT 版本，跳过该配置（退出码 4），不能视为通过。未找到可直接采用的 Qt 官方修复或公开配置，`00067` 仍为发布前问题。
- **Curie · 首版 3D 体绘制最终报告：** 已实现真实 3D 纹理和 ray casting；Intel 与 RTX 两卡在 1× 和 4× 下均验证了非背景输出、方向、深度、体数据替换与清空。正式系统和大体积仍待验收；这份报告不关闭既有 Qt `00067` 呈现同步问题。
- **Hegel · CUDA 设备切片：** RTX 4060 上直接读取 `13×11×9 Float32` 重建的设备指针，提取 `13×9` 切片，与同轮主机结果逐值一致；Nsight 在设备切片路径只记录到 `468 B` 的切片回读，无整卷回读。`UInt16` 和 CUDA 分块重建没有可借用的整卷指针。设备 getter 每次都会执行 `finish` 并同步，应每个完成的体只取一次，不应逐切片调用。该原型当时发现取消后设备与主机 getter 返回行为不同，修复回归见下一条。
- **Linnaeus · Vulkan Compute 切片：** 实际执行 compute dispatch，从设备本地 buffer 生成 XZ `R32_SFLOAT` image；Intel 和 RTX 每轮均 `55/55` 匹配，验证层无警告或错误。两个 `QVulkanWindow` 即便选中同一物理设备，也各有自己的 `VkDevice`。
- **Linnaeus · RTX 单窗二维共享输出：** 主会话已核对 `interop.log`。仓库外实测中，由 Qt 窗口所属的 `VkDevice` 导出共享 buffer 的 Win32 句柄，CUDA 与 Vulkan 用两枚 binary semaphore 同步。CUDA 写入非均匀 `13×7 Float32` 合成数据，Vulkan 在 GPU 上将 buffer 拷至 `R32_SFLOAT` image，再由 Qt 渲染路径的片元着色器采样；显示链路不依赖主机读回。窗口桌面采样 `91/91`、标量逐位 `91/91`、帧缓冲 `184275/184275` 匹配，验证层零警告、零错误。工程未接入；此原型未覆盖 FDK getter、连续帧资源复用、多窗口或跨卡端到端，也不是 Qt `00067` 长跑修复。
- **Linnaeus · 上轮真实 FDK 同卡单窗整链最终报告：** 仓库外在 RTX 单 Qt 窗口上运行；对 `13×11×9 Float32` 重建体仅调用一次 `Recon_GetDeviceOutput`，交替取 `Y=4`、`Y=7` 切片共 8 帧，共享槽 `7/7` 次在途复用。与独立 CPU FDK 对照，最大标量绝对误差为 `5.96e-8`；桌面采样每帧 `117/117` 在 `1 LSB` 内。Nsight 记录 CUDA D2H 为 `0 B`；验收校验仅用 Vulkan 每次回读 `468 B` 的二维切片。Qt 呈现信号量仍报一次 `00067`，程序退出码为 `6`，验证层未通过。此原型不覆盖跨卡、工程 DLL 或多窗口。
- **Linnaeus · RTX → Intel 真实跨卡探针：** 仓库外实测将 `13×11×9 Float32` 重建体留在 RTX，仅调用一次 `Recon_GetDeviceOutput`，单槽同步交替切 `Y=4` 和 `Y=7` 共 8 帧。Nsight 记录恰好 8 次 CUDA D2H，每次 `468 B`、合计 `3744 B`，无 `5148 B` 整卷回读。Intel 每帧上传 `468 B`，桌面采样每帧 `117/117` 在 `1 LSB` 内，和独立 CPU FDK 对照的最大标量绝对误差为 `5.96e-8`。数值与显示校验通过，但 Qt 仍报两次 `00067`，探针最终退出码 `6`；验证层未通过，不代表正式 DLL 或应用集成。
- **Russell · CPU MPR 数值基准：** 用解析体模验证非等距旋转体斜切、厚层归约、边界和类型转换，修复厚层法线换算及 `UInt16` 半点舍入；`MprCoreTests` 在 x64 Debug、Release 均通过，本轮未做 GPU 数值对照。
- **Russell · CPU 切片评审版（更名和接口简化前，主会话独立实测）：** Russell 完成公共 C 头及 CPU 实现，七种输入标量与内部共享枚举在编译期校验一致。主会话用 MSBuild 直接构建当时切片工程的 Debug、Release；两种配置经 `dumpbin` 确认仅导入 `KERNEL32.dll`，并核对当时的 C 导出和 CPU/Host 能力。独立 C++ 调用方通过 `pack(1)` 下的布局与打包恢复检查。这些结果不能替代 `VolumeSlice` 迁移后的配套重编复测。
- **主会话 · 外部 Python 调用（旧调用约定）：** `ctypes` 在 Debug、Release 均通过：旋转与非等距几何、厚层 Max/Min/Mean 合计 `27` 个像素、`19 B` 非紧密行跨度及 `50 B` 边界容量；不写行填充，坏输出不改缓冲；拒绝重叠缓冲、强制后端与源不匹配及后端不可用，创建失败返回 `NULL` 句柄。该结果只验证当时的独立 CPU/Host DLL，不覆盖新布局、GPU 后端或应用接入。
- **Ampere · 普通导入库 C 示例（旧调用约定）：** `host_slice.c` 通过导入库调用当时的切片 DLL，六像素 `101 103 107 / 109 113 127` 和行填充校验通过。
- **Pasteur · 独立纯 C11 动态加载（旧调用约定，主会话复跑）：** 主会话用当时的烟测脚本在清洁运行目录复跑 Debug、Release 两套，通过 `LoadLibrary` 和 `GetProcAddress` 调用 DLL；两套均通过 12 像素、行填充、失败契约及依赖检查。

**上一轮 API 的准备阶段（更名前，历史）：**

- **Russell · 公开 C 头与 CPU 实现：** 已交付简化后的头文件和 CPU 实现，六个 C 导出、整象限旋转及三向平面等几何自测通过。
- **Ampere · 配套纯 C 导入库示例：** 使用新头文件重编并实跑，六像素及行填充校验通过。
- **Pasteur · 新接口隔离 C11 动态加载（更名前）：** Debug/Release x64 均实测通过。覆盖非对称 `5×3×7` 体模的三向平面像素、相对非零体心的偏移、精确 `90°` 端点、非交换 XYZ 旋转，以及 `Constant` / `Clamp` 边界下的厚层均值。错误路径不写输出；六个导出的白名单及仅依赖系统 DLL 均已核对。本报告不替代正式名称下的独立复核。
- **Hegel · GPU 接口候选草案：** 同步去掉旧元字段；只改候选草案，未新增 GPU 实现。

**上一轮 VolumeSlice 最终交接（历史，不代表本轮 API）：**

- **Curie · 实体更名：** 完成 `VolumeSlice` 目录、工程与解决方案引用的全面更名，并统一 DLL、导入库及烟测脚本命名。
- **Linnaeus · 更名后独立复核：** Debug/Release x64 下分别实跑 C11 导入库链接与动态加载，共四组，每组核对 `237` 个像素，最大误差 `8.0770156e-05`。Release 完整解决方案构建及 `RawDataTests`、`MprCoreTests`、`ReconSmokeTests` 三项回归均通过。该记录仅适用于上一轮 API；当时的六导出、能力掩码、以毫米表示的厚度和单独的采样数，不是本轮接口约定。

**四导出交付轮结果（CPU/Host、独立复核及单套整包回归）：**

- **Russell · CPU/Host 实现与交付：** 已刷新默认 x64 Debug/Release 的 `VolumeSlice.dll` 和 `VolumeSlice.lib`。确认四个 C 导出，无能力或实际后端查询，DLL 内无回退；独立用例中，`N=4` 的跨界样本 `[0,10,20,0]` 归约均值为 `7.5`。CPU 输入及失败契约通过。
- **Pasteur · 四导出 C11 动态加载烟测：** Debug、Release 均实测通过。用手算参照核对非等距体、三向平面与旋转、单一 `spacing`、奇偶厚层及正负样本的体外零归约；失败时输出不变。请求 GPU 创建返回 `SLICE_STATUS_BACKEND_UNAVAILABLE` 且句柄为 `NULL`；由调用方另行显式发起 CPU 创建才成功，DLL 未回退。
- **Ampere · Release C11 导入库示例：** 使用 `2 mm` 间距做两层平均，其中一层在体外；实跑六像素及两处行填充校验均通过。
- **Hegel · GPU 候选文档核对：** 已完成新候选说明的核对，仅涉及文档，未新增 GPU 后端。
- **Linnaeus · 四导出 ABI 独立验收：** x64 Debug/Release × C11 导入库链接/动态加载四组均通过，每组核对 `255` 个像素，对解析参考的最大绝对误差为 `7.66926073e-05`。正负跨界样本验证了固定体外零参与归约，有别于 Clamp 和跳过；`N > 1` 配 `Single` 按预期拒绝。即使传入合法 Host 输入，显式 CUDA/Vulkan 创建仍返回 `SLICE_STATUS_BACKEND_UNAVAILABLE` 并清空句柄；只有应用另发 CPU+Host 创建才成功。
- **Linnaeus · 默认 CUDA 整包回归与 FDK 实测：** 默认启用 CUDA 的 `VGProMax.slnx` `Release|x64` 整包重建通过，`RawDataTests`、`MprCoreTests`、`ReconSmokeTests` 全部通过；未重跑历史四套矩阵。当时的 FDK `Automatic` 探针在 CUDA 可用时选择 CUDA，隐藏 CUDA 或指定负设备号时选择 CPU，三种情况均成功重建；该旧回退行为已被本轮日常后端策略取代。这是历史 FDK 证据，不是 `VolumeSlice` 的创建或回退语义。

CPU/Host 回归可用 `VolumeSlice/VolumeSlice.vcxproj` 构建配套 DLL 和导入库；C11 动态加载烟测入口为 `VolumeSlice/tests/Run-VolumeSliceSmoke.ps1`。

四导出交付轮已按实际执行者归档结项，仅交付 `VolumeSlice` 的 CPU/Host 路径。上述 GPU 切片、共享输出及同卡、跨卡整链均为仓库外原型证据；CUDA/Vulkan 切片算子和 GPU API 仍是候选。该轮未交付 Qt 应用接入或应用层切片回退，Qt `00067` 仍未关闭。

### 2026-11-28：VS 工程加载与应用层切片接入（GPT-6.2 Sol，已验收并交付）

| 负责人 | 本轮交付与状态 |
| --- | --- |
| Pasteur | 本轮唯一维护主工程 `.vcxproj`。已完成 A+B 工程接线、IDE 加载与 DLL 启动加载专项；原工作区默认 x64 Debug、Release 产物均已增量更新并交付。 |
| Hooke | 已交付应用中性重建输出的真实体心、三条单位轴和与 FDK 提交值一致的 Host 间距；八角点和异常流程专项已通过。 |
| Russell | 已交付应用层 Host 切片会话，管理体数据及切片句柄的生命周期；不依赖 FDK，真实 Qt 与 DLL 的 Debug/Release 专项均已通过。 |
| Ampere | 已接通主窗口 CPU/Host 切片和二维纹理呈现；导入与重建共用候选体安装，厚层 UI 与 JSON 使用像素层数。Intel UHD 770 桌面专项已交付。 |
| Hegel | 已交付模块边界守卫；源码、工程和已有产物检查及五类负控通过。旧 EXE 不作为最终主程序集成证据。 |
| Linnaeus | 已完成隔离默认 CUDA Release x64 整包、回归、最终 PE 导入与应用边界核查，以及 CPU/Host GUI 追踪独立验收；确认 3D 为既有真实 ray casting，未重新全面验收 3D；Qt `00067` 仍复现。 |

**已交付专项（按执行者署名）：**

- **Pasteur · A+B 最终工程接线：** 阶段 A 从 `VGProMax.vcxproj` 移除 `ui\ReconPanel.h` 重复的 `ClInclude`，保留 `QtMoc`，无 `.filters` 需要修改。阶段 B 在应用工程新增对 `VolumeSlice` 的项目引用，以及 `AppSliceSession.h`、`AppSliceSession.cpp` 工程项。阶段 A 的解决方案副本首次打开、关闭后重开均确认 `VCProject` 已加载；最终 A+B 方案也在独立 VS18 实例关闭后重开成功。未执行单独的项目级 `Unload/Reload`，也未操作用户的 IDE。Debug、Release 各评估 24 个文件及项目引用条目，均无重复，两种配置均实际生成并编译了 `moc_ReconPanel.cpp`；隔离的干净与增量构建均为 0 警告、0 错误。启动进程加载了与 EXE 同目录的 `VolumeSlice.dll`，EXE 静态导入四个 `Slice_*` 符号。此专项只覆盖 IDE 加载、构建、导入和 DLL 启动加载，不覆盖桌面交互。
- **Russell · 应用 Host 会话：** `AppSliceSession` 使用真实 Qt 与 `VolumeSlice` 在 x64 Debug/Release 专项通过，不依赖 FDK。拥有底层数据的 `QByteArray` 共享缓冲，`fromRawData` 外借缓冲在安装时复制一份。每次成功安装只创建一个显式 CPU 切片句柄，多次请求复用；清理时先销毁句柄再释放体缓冲，失败保留旧会话或原有输出。该结果不等于桌面串联通过。
- **Hooke · Host 几何与提交值对齐：** Host 结果间距取自冻结并实际提交给 FDK 的 `float` 参数，再转为 `double`。在非零偏移和组合旋转下，与 FDK Geometry 的八个角点比对：`Float32` 间距为 `0.1 / 0.6 / 1.3 mm`，最大偏差 `3.14×10⁻¹⁶ mm`；`UInt16` 间距为 `0.2 / 0.7 / 1.1 mm`，最大偏差 `9.75×10⁻¹⁶ mm`。专项还覆盖运行中修改 UI、替换、取消及安装失败。
- **Hegel · 两 DLL 模块边界守卫：** 新增 `scripts/Test-ModuleBoundaries.ps1`。源码、工程配置及已有产物的检查均未发现 `FDKRecon` 与 `VolumeSlice` 互相依赖，五类仓库外负控均被拦截。该专项检查的主程序 EXE 是旧产物，不计为最终主程序集成证据。

**Linnaeus · 本轮最终独立验收（隔离重建产物）：**

- **整包与回归：** 默认 CUDA `Release|x64` 整包重建通过；`RawDataTests`、`MprCoreTests`、`ReconSmokeTests`、独立构建的 `AppSliceSessionTests` 及 C11 `VolumeSliceSmoke` 均通过。
- **PE 导入与应用边界：** 重建的 `VGProMax.exe` 静态导入 `FDKRecon.dll` 和 `VolumeSlice.dll`；两个 DLL 无相互 PE 导入、源码或工程依赖，应用未在模块间直传专有句柄。隔离目录中不带探针的原版 EXE 启动时加载了两个 DLL，并正常退出。
- **CPU/Host GUI 追踪：** 独立探针使用同次构建的生产对象与真实 DLL，安装 RAW 和 CPU FDK 结果各一卷。FDK 实际提交的间距参数为 `0.6 mm` 的 `float` 值，体心非零，使用组合旋转。追踪记录 2 次 `Slice_Create`、36 次提取和 2 次销毁；对照 5,880 个标量，最大绝对误差 `2.98e-9`；Vulkan 帧缓冲 1,458 个采样点的最大灰阶差为 `1/255`。失败或取消时保留旧体。
- **验收范围：** 开启 Vulkan 验证层仍报 Qt 交换链 `00067`，日志达到去重上限 10 条，不算验证层通过。本轮未重跑 TIFF 桌面、RTX、GPU 切片或跨卡整链。Linnaeus 已更正：本轮观察到既有真实 ray casting 的显示与亮度变化，未重新全面验收 3D；“3D 应仅清屏”是旧里程碑条件，不是本轮或用户现行约束，无需且不建议退回仅清屏。隔离交互验收不涵盖原工作区的 EXE，也不涵盖随后增量刷新的默认产物。

**Pasteur · 原工作区默认产物交付（与隔离验收分开）：** 并发验收结束后，在原工作区增量生成 x64 Debug、Release，默认 `VGProMax.exe` 均已更新，两套均为 0 警告、0 错误。Debug 重新编译 MOC 对象，Release 复用有效 MOC 对象，两套均完成链接；两个 EXE 均直接导入各自同目录的 `FDKRecon.dll`、`VolumeSlice.dll`。无需 `Clean`，未操作用户的 IDE。此项确认本地默认产物及导入，不作为额外的交互桌面验收。

本轮 CPU/Host 正式接入、源码与应用模块边界、原工作区默认产物交付均已完成并归档。GPU 切片后端、应用层设备体持有和只中转最终二维的跨卡路径仍待后续，Qt `00067` 仍未关闭。以上构建、测试与核对均按实际执行的专项代理署名；主会话只统筹和汇总。

### 2026-11-30：手动灰度直方图（冻结版两项验收通过，手动 Min／Max 历史本地发布）

**调窗规则：** 用户可拖动直方图端点，也可按原始标量单位输入 Min／Max。手动路径调用 `setWindowEndpoints(float low, float high)`，直接传递原始端点；旧 `setWindowLevel` 接口保留。有效窗严格满足 `Min < Max`；非法或越界拖动不得覆盖已生效的窗值。显示域与直方图统计只在安装对应数据集时初始化一次，不随翻页或调窗重新估算，不是持续自动调窗。调窗只改变显示归一化，不要求重新提片、上传影像或扫描整卷。

**已核实的分工与证据（GPT-6.2 Astra low）：**

- **Pasteur · Vulkan 原生直方图：** 核对 256 柱、Min／Max 端点及斜线；Qt `6.12.1`、RTX 4060，覆盖 `1.5×`／`2.25×` DPI，记录 `26` 帧。已知 Qt 交换链 `VUID-vkQueueSubmit-pSignalSemaphores-00067` 不在本批解决范围，仍未关闭。
- **Sagan · 离屏控件回归：** Min／Max 可按原值输入，可接受两个相邻的 `Float32` 作为端点；滚轮不改值，无步进箭头。控件输入和下列实际像素分别验证。
- **Sagan · Intel UHD 770 实际 Vulkan 像素：** 相邻两个正 `Float32` 端点的灰阶由旧 `128/255` 变为新 `0/255`；相邻两个负端点由旧 `0/128` 变为新 `0/255`。跨越 `Float32` 全部有限值范围的五阶样本在新路径读回 `0/64/128/191/255`。普通窗保留硬件线性插值；对极窄次正规窗内罕见的大幅正负值抵消，不作无条件精度保证。本专项使用 3 份纹理，合计恰好 3 次上传。
- **Bacon · 数据安装与窗值保持：** MPR 三面共享一组窗值，投影独立；换页、换层或换帧保留，换集只初始化对应组。CPU 大卷统计最多采样 `16,384` 个值；设备驻留卷只用已有的初始三张切片，不为统计回读整卷。
- **Bacon · 冻结标识：** 主窗推送原始 Min／Max 端点的版本为 `74B6…9A89`，抽样版本为 `9911…A41A`。这两项是源码指纹，不是发布 EXE 的哈希。
- **Heisenberg · 旧候选预跑，非冻结版：** Intel UHD 770 上，`UInt16` 与含负值的 `Float32` 在 XY／XZ／YZ 三向均观察到黑、中灰、白；`15` 段调窗中新增提片 `0` 次、影像上传 `0` 次。此结果不代替冻结版 QA。

**冻结版验收（两项均通过，不是发布包验收）：**

- **Heisenberg · Intel UHD 770 像素与交互：** `47` 项编译输入前后无变化。DPR `1.5` 下，XY／XZ／YZ 三向的 `UInt16` 黑／中灰／白均为 `0/128/255`，含负值的小幅 `Float32` 均为 `0/127/255`。正、负相邻 `Float32` 两组在三向分别读回端点：每个 `5×5` 块的 RGB 全为黑 `0` 或白 `255`。翻层、旋转 `17°` 和换页保持窗值；改窗不改变参考线纯色线芯。换体只初始化体窗，投影帧号及独立窗值保留。冻结版共 `17` 段纯调窗，新增提片 `0` 次，MPR／投影影像纹理上传均为 `0` 次。独立报告：`test-results\manualgraygate\Run-471ff1f33dcb4be2b3007f2f0ce297f3\ACCEPTANCE.md`。
- **Bacon · Auto RTX 4060 Laptop 驻留体：** 用 `72` 帧合成投影重建，独立重算初始三张切片的 `2,751` 个有限原始样本，所得范围及 `256` 个分箱逐项与直方图一致。CUDA D2H 仅初始三片共 `11,004 B`；手调期间 D2H 为 `0 B`，全程 Host 整卷 `Recon_GetOutput`／`Recon_CopyOutput` 各 `0` 次。另有一次 `110,484 B` 的设备内复制（Device→Array），不是 D2H，也不代表整链零拷贝。报告：`test-results\cuda-manual-gray-final-20261130\ACCEPTANCE.md`。

**历史本地发布正本（已逐字节复核）：**

| 配置 | 本机发布入口 | 正本 `VGProMax.exe` SHA-256 |
| --- | --- | --- |
| 默认 CUDA Release | `x64\Release\VGProMax.exe` | `40011A3D80E6DC3066916B7A1FED082F2D64DAC7D135FF7F75400F96B13E4048` |
| CUDA Debug | `x64\Debug\VGProMax.exe` | `42C14D760499F57B2EB2A6BC919C20720914D5E76AC4B5817E2CDFA6AE6F6217` |

- **构建与启停：** 表中保留的 CUDA Release 与 CUDA Debug 正本分别使用当时对应的 `56` 项发布输入，`47` 项冻结 QA 输入逐项对齐。两份 CUDA 候选 EXE 及其安装正本均在私有桌面、`PATH` 不含 Qt SDK 的环境下正常启动、关闭并退出 `0`。
- **交付范围：** 当时的发布收据涵盖 CUDA Release、CUDA Debug 和第三份 CPU-only 历史 EXE。本节只保留两个 CUDA 配置的哈希记录，不保留第三份的构建细节或输出路径。历史部署仅替换 EXE，其余 `130` 件逐字节不变，包括 `FDKRecon.dll` 与 `VolumeSlice.dll`。默认 FDK 仍为上一批 FP32 原件，SHA-256 `9793BDE6EE2264C79473D92BB5D4758C0B021D60365097EB5BC3F149C548695B`。
- **发布日志：** `releases\Astra-manual-gray-20261130\runs\Build-20261130-183708-a17a76\delivery-20261130-184147-28abce\delivery.log`。

**验收边界：** 私有桌面启停不是物理桌面或实体鼠标拖动验收；3D 直方图联动、真实大 RAW GUI、生产异卡显示（含 Intel 跨卡）与压力 OOM 未覆盖，Qt 交换链 `00067` 仍未关闭。这些边界不改变该历史批次已在本机发布的结论。

### 2026-12-01：直方图仅去除黑白端帽（上一批本地已发布；竖线规格已由本轮取代）

- **Pasteur · 当批外观：** 仅移除 Min／Max 端点的黑白小方块；当时保留了两条竖直窗限线、直方图柱和映射斜线。
- **Heisenberg · 候选验收：** 在 Intel UHD 770 私有桌面用同一 `UInt16` 窗 `[26050,35950]` 对照旧版与 CUDA Release 候选：两个端帽区各变 `71` 像素，区外 `79,198` 像素全部不变。拖动选最近端点、夹紧、按下锁定与松开释放、两个滑块与两个输入框均通过；恢复同窗后，重拍 PNG 与候选首图逐字节一致。
- **仓外证据：** 以下路径相对仓外 `VGProMax` 证据根。`test-results/manualgraygate/marker-Candidate-29bbbbb5b5fa4493bb7289044e370e7e/` 内有 `ACCEPTANCE.md`、候选原图 `u16-manual-histogram.png` 和复位图 `restored.png`。
- **当批 QA 复跑入口（仓内）：** `tests/manualgraygate/Run-MarkerGate.ps1`。当时保留了检查两条竖线可见的旧门禁，未重跑原整套门禁。该可见性判据已由下述新规格取代，不用于验收本轮候选。

| 配置 | 正本 `VGProMax.exe` SHA-256（与候选一致） |
| --- | --- |
| CUDA Release | `346E08C57E6E2506A4244DBC3429AF9E10042E52E3A22D7786EA0B2397297281` |
| CUDA Debug | `DE152F4576AAF454C065DD793398DC7B8851EB3479A4886D29104D0509E10A6C` |

**正式发布收据：** Pasteur 的历史收据记录串行部署 CUDA Release、CUDA Debug 和第三份 CPU-only 历史 EXE，其余 `130` 件逐字节不变。收据记录的三份正本均在私有桌面、仅系统 `PATH` 下从包内加载 Qt、`qwindows` 和两个业务 DLL，正常关闭并退出 `0`。本节只保留两个 CUDA 配置的产物哈希。仓外 `releases/Astra-gray-no-caps-20261201/logs/delivery-20261201-102416-75c18a/` 下的 `delivery.log`、`installed.csv` 和三份 `*-formal-smoke.log` 已逐项核对。

### 2026-12-01：直方图隐藏窗限竖线及描边（当时本地发布版本）

- **外观与交互：** 不画端帽、Min／Max 两条窗限竖线或其描边，也不画替代线；蓝色直方图柱和橙色映射折线保留。按下选中最近边界，拖动时锁定该端并夹紧，松开即释放；两个滑块和 Min／Max 原值手输保持不变。
- **独立视觉验收：** CUDA Release 发行 EXE 在 Intel UHD 770、DPR `1.5` 下，`UInt16` 同窗 `[26050,35950]` 恢复了竖线及描边原先遮挡的 `1,944` 个背景、蓝柱或橙线像素；区外 `77,436` 个像素与旧版一致。拖动、夹紧、松开、滑块和手输等状态共 `9` 帧，整帧像素对照均通过。仓外报告（含 PNG）：`test-results/manualgraygate/marker-Candidate-f61aa19968c84681940f5f040267c375/ACCEPTANCE.md`。
- **原主要门禁：** QA 入口链接本次 CUDA Release 候选的产品对象，`UInt16` 和含负值的 `Float32` 均通过 XY／XZ／YZ 三面核对；`17` 段纯调窗新增提片和影像纹理上传均为 `0`。此项不是发行 EXE 的传输测量；本轮结果不外推其他硬件，也不代表 Vulkan 验证层无报错。
- **Pasteur · 本地发布：** 产品源码仅改 `GrayHistogramPlot.cpp`。历史收据记录 CUDA Release、CUDA Debug 和第三份 CPU-only 历史 EXE 的安装正本哈希均与各自候选一致，在私有桌面、仅系统 `PATH`（无 Qt SDK）下均正常启停并退出 `0`。当时仅替换三个 EXE，其余 `130` 件逐字节不变。本节只保留两个 CUDA 配置的正本哈希。仓外收据：`releases/Astra-gray-no-guides-20261201/logs/delivery-20261201-104155-529a1c/receipt.json`。

本地发布正本 `VGProMax.exe` SHA-256：
- CUDA Release：`C7571A04C48EAFA26B1D7930976DDAFCE381511B118591295F08B9EF044DE31F`
- CUDA Debug：`B87A8218D90A1004DDFBE30BAAF377574F73A13D1644BF63B900F0F6CCBAB8F2`
