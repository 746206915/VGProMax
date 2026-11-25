# VGPro

`VGPro.slnx` 是解决方案入口，重建功能由独立的 C++ DLL 工程 `FDKRecon` 提供。
当前解决方案仅包含重建模块，后续应用或其他模块可作为独立工程加入。

```text
VGPro/
├── VGPro.slnx                  # Visual Studio 解决方案
├── VGPro.props                 # 公共 C++ 编译设置和输出目录
├── FDKRecon/
│   ├── FDKRecon.vcxproj        # 重建 DLL 工程
│   ├── FDKRecon.vcxproj.filters
│   ├── include/ReconApi.h      # 唯一公开接口
│   ├── core/                   # CPU 重建、几何和内部 CUDA 接口
│   └── cuda/ReconCuda.cu       # CUDA 实现，链接在同一个 DLL 内
└── x64/
    ├── Debug/                  # FDKRecon.dll、FDKRecon.lib、FDKRecon.pdb
    ├── Release/
    ├── cpu-only/               # 禁用 CUDA 时的独立输出目录
    └── obj/FDKRecon/           # 模块中间文件
```

## 构建

使用 Visual Studio 2026 的 C++ 工具集 `v145`、Windows SDK 和 CUDA 13.5。
打开 `VGPro.slnx`，选择 `Debug|x64` 或 `Release|x64`，生成解决方案即可。
也可在 Visual Studio 开发者命令提示符中运行：

```bat
msbuild VGPro.slnx /m /p:Configuration=Release /p:Platform=x64
```

默认包含 CUDA，并静态链接 CUDA 运行库。只编译 CPU 实现时：

```bat
msbuild VGPro.slnx /m /p:Configuration=Release /p:Platform=x64 /p:ReconEnableCuda=false
```

CPU 版本输出到 `x64/cpu-only/Release/`，调用 `Recon_Create` 时使用 `useCuda=false`。
可通过 `CudaVersion` 和 `CudaToolkitDir` 属性指定其他 CUDA 安装。

## 其他工程调用重建模块

在同一解决方案的调用工程中添加对 `FDKRecon/FDKRecon.vcxproj` 的项目引用，
并把 `$(SolutionDir)FDKRecon\include` 加入头文件搜索路径。
项目引用负责构建依赖和导入库链接，调用方包含 `ReconApi.h` 即可使用现有 `Recon_*` 接口。
调用方不要定义 `FDKRECON_EXPORTS`，该宏仅供 DLL 本身导出接口使用。
部署时将对应配置的 `FDKRecon.dll` 放到调用程序所在目录。

模块调整保留原有参数结构、函数名和调用约定。原来手工链接 `VGPro.lib` 或加载
`VGPro.dll` 的调用方，需要分别改为 `FDKRecon.lib` 和 `FDKRecon.dll`。
