[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$BuildDirectory,
    [Parameter(Mandatory = $true)][string]$OutputDirectory,
    [Parameter(Mandatory = $true)][ValidatePattern('^VGProMax-[A-Za-z0-9-]+$')][string]$PackageName,
    [Parameter(Mandatory = $true)][string]$QtToolsPath,
    [Parameter(Mandatory = $true)][string]$QtLicenseFile,
    [Parameter(Mandatory = $true)][string]$VCRedistRoot,
    [Parameter(Mandatory = $true)][string]$DumpbinPath,
    [ValidatePattern('^v[0-9]+$')][string]$PlatformToolset = 'v145',
    [string]$CudaToolkitRoot = (Join-Path $env:ProgramW6432 'NVIDIA GPU Computing Toolkit\CUDA\v13.5'),
    [string]$DependenciesRoot = $env:VGProMax_DEPS,
    [string]$QtPresentRuntime,
    [string]$BallDetectionDirectory
)

$ErrorActionPreference = 'Stop'
if (-not [Environment]::Is64BitProcess) { throw 'Run the packager in 64-bit PowerShell.' }
if (-not $DependenciesRoot) { $DependenciesRoot = Join-Path $PSScriptRoot '..\external' }

function Get-Sha256([string]$Path) { (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash }

function New-QtPresentFileSbom([string]$PackageName, [object[]]$Files) {
    $documentName = "$PackageName-QtPresentRuntime"
    $namespace = "urn:uuid:$([Guid]::NewGuid())"
    $created = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ', [Globalization.CultureInfo]::InvariantCulture)
    'SPDXVersion: SPDX-2.3'
    'DataLicense: CC0-1.0'
    'SPDXID: SPDXRef-DOCUMENT'
    "DocumentName: $documentName"
    "DocumentNamespace: $namespace"
    'Creator: Tool: VGProMax QA packager'
    "Created: $created"
    'DocumentComment: <text>Checksums cover Qt6Gui.dll and platforms/qwindows.dll in this QA package. See qa-package-manifest.json for the Qt kit reference SBOMs and runtime provenance.</text>'
    foreach ($file in $Files) {
        "Relationship: SPDXRef-DOCUMENT DESCRIBES $($file.SPDXID)"
    }
    foreach ($file in $Files) {
        ''
        "FileName: ./$($file.Path)"
        "SPDXID: $($file.SPDXID)"
        'FileType: BINARY'
        "FileChecksum: SHA1: $($file.SHA1.ToLowerInvariant())"
        "FileChecksum: SHA256: $($file.SHA256.ToLowerInvariant())"
        'LicenseConcluded: NOASSERTION'
        'LicenseInfoInFile: NOASSERTION'
        'FileCopyrightText: NOASSERTION'
    }
}

$build = (Resolve-Path -LiteralPath $BuildDirectory).ProviderPath
if (-not $BallDetectionDirectory) {
    $BallDetectionDirectory = if ($build -match '^(?<BinaryRoot>.+\\bin)\\VGProMax\\(?<OutputSuffix>.+)$') {
        Join-Path $Matches.BinaryRoot (Join-Path 'BallDetection' $Matches.OutputSuffix)
    } else {
        $build
    }
}
$ballDetectionBuild = (Resolve-Path -LiteralPath $BallDetectionDirectory).ProviderPath
$qtBin = (Resolve-Path -LiteralPath $QtToolsPath).ProviderPath
$qtRoot = Split-Path -Parent $qtBin
$redist = (Resolve-Path -LiteralPath $VCRedistRoot).ProviderPath
$crt = Join-Path $redist ("x64\Microsoft.VC{0}.CRT" -f $PlatformToolset.Substring(1))
$dumpbin = (Get-Item -LiteralPath $DumpbinPath).FullName
$repo = Split-Path -Parent $PSScriptRoot
$releaseRoot = Join-Path $repo 'releases'
$null = New-Item -ItemType Directory -Force -Path $releaseRoot
$releaseRoot = (Resolve-Path -LiteralPath $releaseRoot).ProviderPath
$output = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)).TrimEnd('\')
if (-not $output.StartsWith("$releaseRoot\", [StringComparison]::OrdinalIgnoreCase) -or
    (Test-Path -LiteralPath $output)) {
    throw "Use a new output directory under '$releaseRoot': '$output'."
}
$parent = Get-Item -LiteralPath (Split-Path -Parent $output)
while ($parent) {
    if ($parent -isnot [IO.DirectoryInfo] -or ($parent.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Output parent is not an ordinary directory: '$parent'."
    }
    $parent = $parent.Parent
}

$presentRuntime = $null
$qtRuntimePaths = 'Qt6Gui.dll', 'platforms\qwindows.dll'
$expectedQtRuntimeHashes = @{}
if ($QtPresentRuntime) {
    . (Join-Path $PSScriptRoot 'QtPresentRuntime.ps1')
    $qtVersion = & (Join-Path $qtBin 'qtpaths.exe') --qt-version
    if ($LASTEXITCODE -ne 0) { throw "Could not query the version of the selected Qt kit: '$qtBin'." }
    $presentRuntime = Get-QtPresentRuntime $QtPresentRuntime $qtVersion
    $expectedRuntimeManifestHash = Get-Sha256 $presentRuntime.Manifest
    $expectedPatchHash = Get-Sha256 $presentRuntime.Patch
    $runtimeManifest = Get-Content -LiteralPath $presentRuntime.Manifest -Raw | ConvertFrom-Json
    if ($runtimeManifest.QtVersion -cne $qtVersion -or $runtimeManifest.PatchSHA256 -ine $expectedPatchHash -or
        $expectedRuntimeManifestHash -cne (Get-Sha256 $presentRuntime.Manifest)) {
        throw 'Qt runtime provenance changed during input validation.'
    }
    foreach ($relative in $qtRuntimePaths) {
        $entries = @($runtimeManifest.Files | Where-Object Path -CEQ $relative)
        if ($entries.Count -ne 1 -or $entries[0].SHA256 -ine (Get-Sha256 $presentRuntime.Files[$relative])) {
            throw "Qt runtime input does not match its manifest: '$relative'."
        }
        $expectedQtRuntimeHashes[$relative] = $entries[0].SHA256.ToUpperInvariant()
    }
} else {
    $expectedQtRuntimeHashes['Qt6Gui.dll'] = Get-Sha256 (Join-Path $qtBin 'Qt6Gui.dll')
    $expectedQtRuntimeHashes['platforms\qwindows.dll'] = Get-Sha256 (Join-Path $qtRoot 'plugins\platforms\qwindows.dll')
}

$productFiles = 'VGProMax.exe', 'FDKRecon.dll', 'VolumeSlice.dll', 'BallDetection.dll', 'opencv_world4120.dll'
$calibrationDll = Join-Path $build 'Calib.dll'
if (Test-Path -LiteralPath $calibrationDll -PathType Leaf) {
    $productFiles += 'Calib.dll'
}
$crtFiles = 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'
$payload = Join-Path $output 'VGProMax'
$audit = Join-Path $output 'audit'
$inputs = @{}
foreach ($name in $productFiles) { $inputs[$name] = Join-Path $build $name }
$inputs['BallDetection.dll'] = Join-Path $ballDetectionBuild 'BallDetection.dll'
$inputs['opencv_world4120.dll'] = Join-Path $ballDetectionBuild 'opencv_world4120.dll'
$fdkDependencies = @(& $dumpbin /nologo /dependents $inputs['FDKRecon.dll'])
if ($LASTEXITCODE -ne 0) { throw "Could not inspect FDK imports with '$dumpbin'." }
if ($fdkDependencies -match '^\s+cufft64_12\.dll\s*$') {
    $cuFft = Join-Path $CudaToolkitRoot 'bin/x64/cufft64_12.dll'
    if (-not (Test-Path -LiteralPath $cuFft -PathType Leaf)) {
        throw "FDKRecon.dll imports cufft64_12.dll, but the selected CUDA Toolkit redistributable is missing: '$cuFft'. No package was produced."
    }
    $inputs['cufft64_12.dll'] = $cuFft
}
foreach ($name in 'Diagnose-VGProMax.cmd', 'Diagnose-VGProMax.ps1') {
    $inputs[$name] = Join-Path $repo "tools\diagnostics\$name"
}
$inputs['Diagnose-README.md'] = Join-Path $repo 'tools\diagnostics\README.md'
$inputs['ThirdParty\Qt-LICENSE.txt'] = $QtLicenseFile
$inputs['ThirdParty\CUDA-EULA.txt'] = Join-Path $CudaToolkitRoot 'EULA.txt'
$inputs['ThirdParty\CUDA-LICENSE.txt'] = Join-Path $CudaToolkitRoot 'LICENSE'
$inputs['ThirdParty\libtiff-LICENSE.md'] = Join-Path $DependenciesRoot 'sources\libtiff\LICENSE.md'
$inputs['ThirdParty\nlohmann-json-LICENSE.txt'] = Join-Path $DependenciesRoot 'sources\nlohmann-json\LICENSE.MIT'
if ($presentRuntime) {
    $inputs['qt-present-runtime.json'] = $presentRuntime.Manifest
    $inputs['ThirdParty\qt-present-runtime.json'] = $presentRuntime.Manifest
    $inputs['ThirdParty\qtbase-6.12.1-qvulkanwindow-present.patch'] = $presentRuntime.Patch
    foreach ($relative in $presentRuntime.Files.Keys) {
        $inputs[$relative] = $presentRuntime.Files[$relative]
    }
}
$qtKitSboms = @(foreach ($module in 'qtbase', 'qtsvg') {
    $sbom = @(Get-ChildItem -LiteralPath (Join-Path $qtRoot 'sbom') -File -Filter "$module-*.spdx" |
        Where-Object Name -NotLike '*.source.spdx')
    if ($sbom.Count -ne 1) { throw "Expected one binary SPDX file for '$module' in the selected Qt kit." }
    $sbomName = "$($sbom[0].BaseName)-upstream.spdx"
    $inputs["ThirdParty\$sbomName"] = $sbom[0].FullName
    [pscustomobject]@{ Module = $module; Name = $sbom[0].Name; Path = "ThirdParty/$sbomName" }
})
foreach ($name in $inputs.Keys) {
    if (-not (Test-Path -LiteralPath $inputs[$name] -PathType Leaf)) { throw "Missing package input: '$($inputs[$name])'." }
}

[void][IO.Directory]::CreateDirectory($audit)
[void][IO.Directory]::CreateDirectory((Join-Path $payload 'ThirdParty'))
foreach ($name in $inputs.Keys) {
    $dest = Join-Path $payload $name
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
    $sha = Get-Sha256 $inputs[$name]
    [IO.File]::Copy((Resolve-Path -LiteralPath $inputs[$name]).ProviderPath, $dest)
    if ((Get-Sha256 $dest) -cne $sha) { throw "Package input changed during copy: '$name'." }
}
& (Join-Path $PSScriptRoot 'Deploy-QtRelease.ps1') -QtToolsPath $qtBin `
    -TargetPath (Join-Path $payload 'VGProMax.exe') -TargetDir $payload -VCRedistRoot $redist `
    -PlatformToolset $PlatformToolset -CudaToolkitRoot $CudaToolkitRoot -QtPresentRuntime $QtPresentRuntime

$requiredQtFiles = @(
    'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Svg.dll', 'Qt6Widgets.dll',
    'platforms\qwindows.dll', 'iconengines\qsvgicon.dll', 'imageformats\qsvg.dll',
    'styles\qmodernwindowsstyle.dll'
)
$forbiddenQtFiles = @(
    'Qt6Network.dll',
    'generic\qtuiotouchplugin.dll',
    'networkinformation\qnetworklistmanager.dll',
    'tls\qcertonlybackend.dll',
    'tls\qopensslbackend.dll',
    'tls\qschannelbackend.dll'
)
$forbiddenQtPaths = @(
    'Qt6Network.dll',
    'generic\qtuiotouchplugin.dll',
    'networkinformation',
    'tls'
)
foreach ($relative in $requiredQtFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $payload $relative) -PathType Leaf)) {
        throw "Required Qt runtime file is missing: '$relative'."
    }
}
foreach ($relative in $forbiddenQtFiles) {
    if (Test-Path -LiteralPath (Join-Path $payload $relative) -PathType Leaf) {
        throw "Forbidden optional Qt runtime file remains: '$relative'."
    }
}
foreach ($relative in $forbiddenQtPaths) {
    if (Test-Path -LiteralPath (Join-Path $payload $relative)) {
        throw "Forbidden optional Qt networking path remains: '$relative'."
    }
}

$qtRuntimeProvenance = [ordered]@{ RuntimeSource = 'QtKit' }
if ($presentRuntime) {
    $runtimeManifestPath = Join-Path $payload 'ThirdParty\qt-present-runtime.json'
    $patchPath = 'ThirdParty/qtbase-6.12.1-qvulkanwindow-present.patch'
    if ($expectedRuntimeManifestHash -cne (Get-Sha256 $runtimeManifestPath) -or
        $expectedRuntimeManifestHash -cne (Get-Sha256 (Join-Path $payload 'qt-present-runtime.json')) -or
        $expectedPatchHash -cne (Get-Sha256 (Join-Path $payload $patchPath))) {
        throw 'Packaged Qt runtime manifest or patch does not match the deployed runtime provenance.'
    }
    $qtRuntimeProvenance.RuntimeSource = 'PatchedQtBase'
    $qtRuntimeProvenance.QtBaseSource = $runtimeManifest.QtBaseSource
    $qtRuntimeProvenance.QtBaseCommit = $runtimeManifest.QtBaseCommit
    $qtRuntimeProvenance.PatchPath = $patchPath
    $qtRuntimeProvenance.PatchSHA256 = $expectedPatchHash
    $qtRuntimeProvenance.RuntimeManifestPath = 'ThirdParty/qt-present-runtime.json'
    $qtRuntimeProvenance.RuntimeManifestSHA256 = $expectedRuntimeManifestHash
}
$qtRuntimeProvenance.Files = @(foreach ($relative in $qtRuntimePaths) {
    $stream = [IO.File]::OpenRead((Join-Path $payload $relative))
    try {
        $sha256 = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash
        $stream.Position = 0
        $sha1 = (Get-FileHash -InputStream $stream -Algorithm SHA1).Hash
    } finally {
        $stream.Dispose()
    }
    if ($sha256 -cne $expectedQtRuntimeHashes[$relative]) {
        throw "Deployed Qt runtime does not match its validated source: '$relative'."
    }
    [pscustomobject]@{
        Path = $relative.Replace('\', '/')
        SPDXID = 'SPDXRef-File-' + ($relative -replace '[^A-Za-z0-9.-]', '-')
        SHA1 = $sha1
        SHA256 = $sha256
    }
})
$qtRuntimeSbomPath = 'ThirdParty\qt-present-runtime.spdx'
New-QtPresentFileSbom $PackageName $qtRuntimeProvenance.Files |
    Set-Content -LiteralPath (Join-Path $payload $qtRuntimeSbomPath) -Encoding Ascii
$qtRuntimeProvenance.SbomPath = $qtRuntimeSbomPath.Replace('\', '/')
$qtRuntimeProvenance.SbomSHA256 = Get-Sha256 (Join-Path $payload $qtRuntimeSbomPath)
[ordered]@{
    SchemaVersion = 1
    PackageName = $PackageName
    QtKitSboms = @(foreach ($sbom in $qtKitSboms) {
        [ordered]@{
            Module = $sbom.Module
            OriginalName = $sbom.Name
            Path = $sbom.Path
            SHA256 = Get-Sha256 (Join-Path $payload $sbom.Path)
            Scope = 'Reference copy of the Qt kit SBOM'
        }
    })
    QtPresentRuntime = $qtRuntimeProvenance
} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $payload 'qa-package-manifest.json') -Encoding Ascii
$generatedFiles = @{
    $qtRuntimeSbomPath = 'generated by New-WindowsQaRelease.ps1 from packaged Qt binaries'
    'qa-package-manifest.json' = 'generated by New-WindowsQaRelease.ps1 from Qt kit SBOMs and deployed runtime'
}

$systemDlls = @(
    'advapi32.dll', 'authz.dll', 'bcrypt.dll', 'comdlg32.dll', 'crypt32.dll', 'd3d9.dll', 'd3d11.dll', 'd3d12.dll',
    'dnsapi.dll', 'dwmapi.dll', 'dwrite.dll', 'dxgi.dll', 'gdi32.dll', 'icuuc.dll', 'imm32.dll', 'iphlpapi.dll',
    'kernel32.dll', 'mpr.dll', 'mscms.dll', 'ncrypt.dll', 'netapi32.dll', 'ntdll.dll', 'ole32.dll', 'oleaut32.dll',
    'secur32.dll', 'setupapi.dll', 'shell32.dll', 'shlwapi.dll', 'uiautomationcore.dll', 'user32.dll', 'userenv.dll',
    'uxtheme.dll', 'version.dll', 'winhttp.dll', 'winmm.dll', 'ws2_32.dll', 'wtsapi32.dll'
)
$files = @(Get-ChildItem -LiteralPath $payload -Recurse -File -Force | Sort-Object FullName)
$manifest = @(foreach ($file in $files) {
    $relative = $file.FullName.Substring($payload.Length + 1)
    $source = if ($generatedFiles.ContainsKey($relative)) { $generatedFiles[$relative] }
        elseif ($inputs.ContainsKey($relative)) { $inputs[$relative] }
        elseif ($presentRuntime -and $presentRuntime.Files.Contains($relative)) { $presentRuntime.Files[$relative] }
        elseif ($presentRuntime -and $relative -eq 'qt-present-runtime.json') { $presentRuntime.Manifest }
        elseif ($presentRuntime -and $relative -eq 'qtbase-6.12.1-qvulkanwindow-present.patch') { $presentRuntime.Patch }
        elseif ($relative -in $crtFiles) { Join-Path $crt $relative }
        elseif ($relative -match '^Qt6[A-Za-z]+\.dll$') { Join-Path $qtBin $relative }
        elseif ($relative -match '^(iconengines|imageformats|platforms|styles)\\q[A-Za-z0-9]+\.dll$') {
            Join-Path (Join-Path $qtRoot 'plugins') $relative
        } elseif ($relative -eq 'qt.conf') { 'generated by Deploy-QtRelease.ps1' }
        else { throw "Unexpected deployed file: '$relative'." }
    $sha = Get-Sha256 $file.FullName
    if ($relative -ne 'qt.conf' -and -not $generatedFiles.ContainsKey($relative) -and
        $sha -cne (Get-Sha256 $source)) { throw "Source hash mismatch: '$relative'." }
    [pscustomobject]@{ Path = $relative; SHA256 = $sha; Source = $source }
})
$manifest | Export-Csv -LiteralPath (Join-Path $audit 'runtime-provenance.csv') -NoTypeInformation -Encoding UTF8
$localDlls = @($files | Where-Object { $_.DirectoryName -eq $payload -and $_.Extension -eq '.dll' } | Select-Object -ExpandProperty Name)
$imports = @(foreach ($file in $files | Where-Object Extension -In '.exe', '.dll') {
    $relative = $file.FullName.Substring($payload.Length + 1)
    $report = @(& $dumpbin /nologo /headers /dependents /exports $file.FullName)
    $report | Set-Content -LiteralPath (Join-Path $audit (($relative -replace '\\', '--') + '.txt')) -Encoding UTF8
    if ($LASTEXITCODE -ne 0 -or -not ($report -match '^\s+8664 machine \(x64\)')) { throw "PE inspection failed: '$relative'." }
    $kind = ''
    $seenNormal = $false
    $seenDelay = $false
    foreach ($line in $report) {
        if ($line -match '^\s+Image has the following dependencies:') { $kind = 'import'; $seenNormal = $true; continue }
        if ($line -match '^\s+Image has the following delay load dependencies:') { $kind = 'delay'; $seenDelay = $true; continue }
        if ($line -match '^\s*(Summary|Section contains the following exports)') { $kind = ''; continue }
        $dependencyKind = $kind
        if ($kind -and $line -match '^\s{4}([A-Za-z0-9_.-]+\.dll)\s*$') { $dependency = $Matches[1] }
        elseif ($line -match '^\s+\d+\s+[A-Fa-f0-9]+\s+.*\(forwarded to ([A-Za-z0-9_-]+)\.[^)]*\)\s*$') {
            $dependency = $Matches[1] + '.dll'
            $dependencyKind = 'forwarder'
        } else { continue }
        if ($dependency -ieq 'Qt6Network.dll') {
            throw "Forbidden Qt network dependency: '$relative' -> '$dependency' ($dependencyKind)."
        }
        if ($dependency -like 'opencv*.dll' -and $relative -in $productFiles -and
            $relative -ine 'BallDetection.dll' -and $relative -notlike 'opencv*.dll') {
            throw "OpenCV must be imported through BallDetection.dll: '$relative' -> '$dependency' ($dependencyKind)."
        }
        $resolution = if ($dependency -in $localDlls) { 'app-local' }
            elseif ($dependency -match '^(api|ext)-ms-win-.*\.dll$') { 'Windows API set' }
            elseif ($dependency -in $systemDlls -and (Test-Path -LiteralPath (Join-Path ([Environment]::SystemDirectory) $dependency) -PathType Leaf)) { 'Windows System32' }
            else { throw "Unreviewed PE dependency: '$relative' -> '$dependency' ($dependencyKind)." }
        [pscustomobject]@{ Image = $relative; Kind = $dependencyKind; Dependency = $dependency; Resolution = $resolution }
    }
    if (-not $seenNormal -or (-not $seenDelay -and -not ($report -match '^\s+0\s+\[\s*0\]\s+RVA \[size\] of Delay Import Directory'))) {
        throw "Could not account for import directories in '$relative'."
    }
})
$imports | Export-Csv -LiteralPath (Join-Path $audit 'pe-imports.csv') -NoTypeInformation -Encoding UTF8

@'
VGProMax Windows x64 — QA 解包验证（非正式发布）

1. 先将 ZIP 全部解压到新的本地文件夹，保留 DLL 和子目录，再双击 VGProMax.exe。不要在 ZIP 内启动，也不要只替换旧版 EXE。
2. QA 使用已更新的 Windows 11 x64。图形界面需要可用的 Vulkan 1.1 环境：安装显卡厂商提供的正式驱动（Intel、AMD 或 NVIDIA）。Windows Vulkan Loader 通常随正式驱动安装；如有需要，按厂商说明安装/修复 Vulkan Runtime。仅有 Loader 不代表已有可用的 Vulkan 显卡驱动。无需安装 Vulkan SDK 或启用 SDK 验证层。
3. 使用 CUDA 后端须有受支持的 NVIDIA 显卡和 NVIDIA 正式驱动。此包用 CUDA Toolkit 13.5 构建，QA 推荐支持目标显卡的 R620 或更新驱动，不依赖旧驱动的次版本兼容特例。CUDA 运行库已静态链接，用户无需安装 CUDA Toolkit；CPU 重建也不能代替界面的 Vulkan 驱动。
4. Qt 与 Visual C++ x64 Release CRT 已随包部署，无需安装 Qt、Visual Studio 或另行安装 VC++ Redistributable。若 IT 要求集中部署/修复 VC++ 运行库，请用微软官方 x64 安装包，不从其他电脑复制 DLL。
5. 闪退时，双击同目录 Diagnose-VGProMax.cmd。若窗口正常打开，请正常关闭本次窗口。等诊断窗口显示 “Send only:” 后，仅回传该行指向的 TXT。脚本不联网，不处理已打开的实例。

显卡驱动： https://www.nvidia.com/Download/index.aspx | https://www.amd.com/en/support/download/drivers.html | https://www.intel.com/content/www/us/en/download-center/home.html
Vulkan Runtime： https://vulkan.lunarg.com/sdk/home#windows
VC++ x64： https://aka.ms/vc14/vc_redist.x64.exe
CUDA 驱动说明： https://docs.nvidia.com/cuda/cuda-toolkit-release-notes/index.html

ThirdParty 包含许可证和 Qt 构建来源信息。外部分发前须确认相应的分发许可；使用 LGPL Qt 时须提供匹配的对应源码（或合规的提供方式）及所需通知，并保留可替换、可调试 Qt 库的权利。
'@ | Set-Content -LiteralPath (Join-Path $payload 'README-EXTRACT-FIRST.txt') -Encoding UTF8

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = Join-Path $output "$PackageName.zip"
$pending = "$zip.pending"
$expected = @{}
foreach ($file in Get-ChildItem -LiteralPath $payload -Recurse -File -Force) {
    $relative = $file.FullName.Substring($payload.Length + 1)
    $sha = Get-Sha256 $file.FullName
    if ($expectedQtRuntimeHashes.ContainsKey($relative) -and $sha -cne $expectedQtRuntimeHashes[$relative]) {
        throw "Qt runtime file changed after its SPDX checksum was recorded: '$relative'."
    }
    $expected[$file.FullName.Substring($output.Length + 1).Replace('\', '/')] = $sha
}
[IO.Compression.ZipFile]::CreateFromDirectory($payload, $pending, [IO.Compression.CompressionLevel]::Optimal, $true)
$archive = [IO.Compression.ZipFile]::OpenRead($pending)
try {
    foreach ($entry in $archive.Entries) {
        $entryName = $entry.FullName.Replace('\', '/')
        if (-not $expected.ContainsKey($entryName)) { throw "Unexpected ZIP entry: '$entryName'." }
        $stream = $entry.Open()
        try { $entryHash = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash }
        finally { $stream.Dispose() }
        if ($entryHash -cne $expected[$entryName]) { throw "ZIP hash mismatch: '$entryName'." }
        $expected.Remove($entryName)
    }
    if ($expected.Count) { throw "Missing ZIP entries: $($expected.Keys -join ', ')." }
} finally { $archive.Dispose() }
[IO.File]::Move($pending, $zip)
$zipHash = Get-Sha256 $zip
Set-Content -LiteralPath "$zip.sha256" -Value "$zipHash  $PackageName.zip" -Encoding Ascii
[pscustomobject]@{ Package = $zip; SHA256 = $zipHash; Audit = $audit }
