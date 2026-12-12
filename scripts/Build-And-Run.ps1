[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [string]$QtInstall = $env:VGProMax_QtInstall,
    [string]$VulkanSdk = $env:VULKAN_SDK,
    [string]$CudaToolkitDir,
    [string]$DependenciesRoot = $env:VGProMax_DEPS,
    [switch]$CpuOnly,
    [switch]$BuildOnly
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).ProviderPath

# The Codex desktop shell may inject transient GIT_CONFIG_* variables for its
# own authenticated operations. They are invalid for nested dependency clones
# when the indexed values are incomplete, so keep the child Git processes
# independent from that shell state.
Get-ChildItem Env:GIT_CONFIG_* -ErrorAction SilentlyContinue |
    ForEach-Object { Remove-Item -LiteralPath "Env:$($_.Name)" -ErrorAction SilentlyContinue }

function Find-QtMsBuild([string]$VsInstallPath) {
    if ($env:QtMsBuild) {
        $configuredPath = [IO.Path]::GetFullPath($env:QtMsBuild)
        if ((Test-Path -LiteralPath (Join-Path $configuredPath 'qt_defaults.props') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $configuredPath 'qt.targets') -PathType Leaf)) {
            return $configuredPath
        }
        throw "QtMsBuild is set but does not contain qt_defaults.props and qt.targets: $configuredPath"
    }

    $extensionRoots = @(
        (Join-Path $env:LOCALAPPDATA 'Microsoft/VisualStudio'),
        (Join-Path $VsInstallPath 'Common7/IDE/Extensions')
    ) | Where-Object { Test-Path -LiteralPath $_ -PathType Container }
    foreach ($root in $extensionRoots) {
        $defaults = Get-ChildItem -LiteralPath $root -Filter 'qt_defaults.props' -File -Recurse -ErrorAction SilentlyContinue
        foreach ($file in $defaults) {
            if (Test-Path -LiteralPath (Join-Path $file.DirectoryName 'qt.targets') -PathType Leaf) {
                return $file.DirectoryName
            }
        }
    }
    throw 'Qt VS Tools MSBuild files were not found. Install the Qt VS Tools extension or set QtMsBuild to its folder.'
}

function Find-VisualStudio {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) { throw "Visual Studio locator was not found: $vswhere" }
    $installPath = & $vswhere -latest -products '*' -version '[18.0,19.0)' `
        -requires Microsoft.Component.MSBuild Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath
    if ($LASTEXITCODE -ne 0 -or -not $installPath) {
        throw 'Install Visual Studio 2026 with MSBuild, the v145 x64 C++ toolset, and the Windows SDK.'
    }
    return $installPath
}

function Test-QtInstall([string]$Path) {
    if (-not $Path -or -not (Test-Path -LiteralPath $Path -PathType Container)) { return $false }
    $resolvedPath = (Resolve-Path -LiteralPath $Path).ProviderPath
    foreach ($required in 'bin/qmake.exe', 'bin/moc.exe', 'bin/windeployqt.exe', 'lib/Qt6Core.lib') {
        if (-not (Test-Path -LiteralPath (Join-Path $resolvedPath $required) -PathType Leaf)) { return $false }
    }
    $qmake = Join-Path $resolvedPath 'bin/qmake.exe'
    $qtVersion = & $qmake -query QT_VERSION
    if ($LASTEXITCODE -ne 0 -or $qtVersion -cne '6.12.1') { return $false }
    $qtSpec = & $qmake -query QMAKE_SPEC
    if ($LASTEXITCODE -ne 0 -or $qtSpec -cne 'win32-msvc') { return $false }
    $qtConfig = Join-Path $resolvedPath 'mkspecs/qconfig.pri'
    if (-not (Test-Path -LiteralPath $qtConfig -PathType Leaf) -or
        -not ([IO.File]::ReadAllText($qtConfig) -match '(?m)^QT_ARCH\s*=\s*x86_64\s*$')) { return $false }
    return $true
}

function Find-QtInstall([string]$RequestedPath) {
    if ($RequestedPath) {
        if (Test-QtInstall $RequestedPath) { return (Resolve-Path -LiteralPath $RequestedPath).ProviderPath }
        throw "The selected Qt kit is not a complete Qt 6.12.1 MSVC x64 installation: '$RequestedPath'."
    }

    $candidates = [Collections.Generic.List[string]]::new()
    foreach ($candidate in @($env:VGProMax_QtInstall, $env:QTDIR, 'C:\Qt\6.12.1\msvc2022_64')) {
        if ($candidate -and -not $candidates.Contains($candidate)) { $candidates.Add($candidate) }
    }
    $registeredQtRoot = 'HKCU:\Software\QtProject\QtVsTools\Versions'
    if (Test-Path -LiteralPath $registeredQtRoot) {
        foreach ($registeredVersion in Get-ChildItem -LiteralPath $registeredQtRoot -ErrorAction SilentlyContinue) {
            $registration = Get-ItemProperty -LiteralPath $registeredVersion.PSPath -ErrorAction SilentlyContinue
            if ($registration.InstallDir -and -not $candidates.Contains($registration.InstallDir)) {
                $candidates.Add($registration.InstallDir)
            }
        }
    }

    foreach ($root in @('C:\Qt', (Join-Path $env:ProgramFiles 'Qt'), (Join-Path $env:USERPROFILE 'Qt'))) {
        if (-not (Test-Path -LiteralPath $root -PathType Container)) { continue }
        foreach ($versionDirectory in Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue) {
            $candidates.Add((Join-Path $versionDirectory.FullName 'msvc2022_64'))
        }
    }

    foreach ($candidate in $candidates) {
        if (Test-QtInstall $candidate) { return (Resolve-Path -LiteralPath $candidate).ProviderPath }
    }
    throw 'Qt 6.12.1 MSVC x64 was not found. Install that kit, set VGProMax_QtInstall, or pass -QtInstall with its path.'
}

if (-not $VulkanSdk) { throw 'Vulkan SDK is required. Set VULKAN_SDK to its installation directory.' }
$VulkanSdk = (Resolve-Path -LiteralPath $VulkanSdk).ProviderPath
foreach ($required in 'Include/vulkan/vulkan.h', 'Bin/glslc.exe', 'Lib/vulkan-1.lib') {
    if (-not (Test-Path -LiteralPath (Join-Path $VulkanSdk $required) -PathType Leaf)) {
        throw "Vulkan SDK is incomplete. Missing $(Join-Path $VulkanSdk $required)"
    }
}

$QtInstall = Find-QtInstall $QtInstall

if (-not $DependenciesRoot) { $DependenciesRoot = Join-Path $env:LOCALAPPDATA 'VGProMax/external' }
$DependenciesRoot = [IO.Path]::GetFullPath($DependenciesRoot)
if (-not $CudaToolkitDir) {
    if ($env:CUDA_PATH_V13_5) { $CudaToolkitDir = $env:CUDA_PATH_V13_5 }
    else { $CudaToolkitDir = Join-Path $env:ProgramW6432 'NVIDIA GPU Computing Toolkit/CUDA/v13.5' }
}
$CudaToolkitDir = [IO.Path]::GetFullPath($CudaToolkitDir).TrimEnd('\', '/') + '\'
$cudaRules = Join-Path $CudaToolkitDir 'extras/visual_studio_integration/MSBuildExtensions/CUDA 13.5.props'
$cudaEnabled = -not $CpuOnly -and (Test-Path -LiteralPath $cudaRules -PathType Leaf)

$vsInstallPath = Find-VisualStudio

Import-Module (Join-Path $vsInstallPath 'Common7/Tools/Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vsInstallPath -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null

$qtMsBuild = Find-QtMsBuild $vsInstallPath
$env:VGProMax_DEPS = $DependenciesRoot
$msbuild = Join-Path $vsInstallPath 'MSBuild/Current/Bin/amd64/MSBuild.exe'
if (-not (Test-Path -LiteralPath $msbuild -PathType Leaf)) { throw "MSBuild was not found: $msbuild" }
$env:VGProMax_VS_INSTALL_DIR = $vsInstallPath

$buildArguments = @(
    'VGProMax.slnx', '/m', '/p:Platform=x64', "/p:Configuration=$Configuration",
    "/p:QtMsBuild=$qtMsBuild", "/p:QtInstall=$QtInstall", "/p:VULKAN_SDK=$VulkanSdk",
    "/p:VGProMaxDepsRoot=$DependenciesRoot",
    '/p:ReconEnableVulkan=false'
)
if ($cudaEnabled) {
    Write-Host "Building with CUDA Toolkit at $CudaToolkitDir"
    $buildArguments += @('/p:ReconEnableCuda=true', "/p:CudaToolkitDir=$CudaToolkitDir")
} else {
    Write-Host 'CUDA Toolkit 13.5 was not found or -CpuOnly was selected. Building CPU-only.'
    $buildArguments += '/p:ReconEnableCuda=false'
}
if ($BuildOnly) {
    $buildArguments += '/p:VGProMaxDeployQt=false'
}

& $msbuild @buildArguments
if ($LASTEXITCODE -ne 0) { throw "VGProMax solution build failed with exit code $LASTEXITCODE" }
if ($BuildOnly) { return }

$configurationDirectory = $Configuration
$outputFlavor = if ($cudaEnabled) { "x64/$configurationDirectory" } else { "x64/cpu-only/$configurationDirectory" }
$application = Join-Path $repoRoot "$outputFlavor/VGProMax.exe"
if (-not (Test-Path -LiteralPath $application -PathType Leaf)) { throw "Built application was not found: $application" }
$env:PATH = "$QtInstall/bin;$env:PATH"
Push-Location -LiteralPath (Split-Path -Parent $application)
try {
    Write-Host "Starting $application"
    & $application
    if ($LASTEXITCODE -ne 0) { throw "VGProMax exited with code $LASTEXITCODE" }
} finally {
    Pop-Location
}
