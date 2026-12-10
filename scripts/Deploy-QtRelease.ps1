# Deploy the selected x64 MSVC Qt kit beside the Release executable. The app
# uses /MT, but the official Qt DLLs need the app-local MSVC runtime.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$QtToolsPath,
    [Parameter(Mandatory = $true)][string]$TargetPath,
    [Parameter(Mandatory = $true)][string]$TargetDir,
    [Parameter(Mandatory = $true)][string]$VCRedistRoot,
    [Parameter(Mandatory = $true)][ValidatePattern('^v[0-9]+$')][string]$PlatformToolset,
    [string]$CudaToolkitRoot,
    [string]$QtPresentRuntime
)

$ErrorActionPreference = 'Stop'
$qtBin = (Resolve-Path -LiteralPath $QtToolsPath).ProviderPath
$app = Get-Item -LiteralPath $TargetPath
$out = (Resolve-Path -LiteralPath $TargetDir).ProviderPath
if ($app.PSIsContainer -or $app.Extension -ne '.exe' -or $app.DirectoryName -ne $out) {
    throw "Expected a Release executable in the deployment directory '$out': $TargetPath"
}

$deployQt = Join-Path $qtBin 'windeployqt.exe'
$qtPaths = Join-Path $qtBin 'qtpaths.exe'
foreach ($tool in $deployQt, $qtPaths) {
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
        throw "The selected Qt kit is missing '$tool'."
    }
}

$presentRuntime = $null
if ($QtPresentRuntime) {
    . (Join-Path $PSScriptRoot 'QtPresentRuntime.ps1')
    $qtVersion = & $qtPaths --qt-version
    if ($LASTEXITCODE -ne 0) { throw "Could not query the version of the selected Qt kit: '$qtBin'." }
    $presentRuntime = Get-QtPresentRuntime $QtPresentRuntime $qtVersion
}
if (-not $presentRuntime -and (Test-Path -LiteralPath (Join-Path $out 'qt-present-runtime.json') -PathType Leaf)) {
    throw "An existing patched Qt runtime requires the matching -QtPresentRuntime parameter: '$out'."
}

# Do not run a redistributable installer or take these DLLs from System32.
function Get-Sha256([string]$Path) {
    $sha256 = [Security.Cryptography.SHA256]::Create()
    try {
        $stream = [IO.File]::OpenRead($Path)
        try { [Convert]::ToBase64String($sha256.ComputeHash($stream)) }
        finally { $stream.Dispose() }
    } finally {
        $sha256.Dispose()
    }
}

function Resolve-Dumpbin {
    $command = Get-Command dumpbin.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($LASTEXITCODE -eq 0 -and $vs) {
            $toolRoot = Join-Path $vs 'VC/Tools/MSVC'
            $toolsets = @(Get-ChildItem -LiteralPath $toolRoot -Directory -ErrorAction SilentlyContinue |
                Where-Object Name -Match '^\d+(\.\d+){1,3}$' |
                Sort-Object { [version]$_.Name } -Descending)
            foreach ($toolset in $toolsets) {
                $candidate = Join-Path $toolset.FullName 'bin/HostX64/x64/dumpbin.exe'
                if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
            }
        }
    }
    throw 'dumpbin.exe is required to inspect the FDK runtime imports before deployment.'
}

if (-not $CudaToolkitRoot) {
    $CudaToolkitRoot = if ($env:CUDA_PATH) { $env:CUDA_PATH }
        elseif ($env:CUDA_PATH_V13_5) { $env:CUDA_PATH_V13_5 }
        else { Join-Path $env:ProgramW6432 'NVIDIA GPU Computing Toolkit/CUDA/v13.5' }
}
$CudaToolkitRoot = [IO.Path]::GetFullPath($CudaToolkitRoot)
$fdkDll = Join-Path $out 'FDKRecon.dll'
if (-not (Test-Path -LiteralPath $fdkDll -PathType Leaf)) {
    throw "The application deployment directory is missing its FDK dependency: '$fdkDll'."
}
$iterativeDll = Join-Path $out 'IterativeRecon.dll'
if (-not (Test-Path -LiteralPath $iterativeDll -PathType Leaf)) {
    throw "The application deployment directory is missing its iterative reconstruction dependency: '$iterativeDll'."
}
$dumpbin = Resolve-Dumpbin
$fdkDependencies = @(& $dumpbin /nologo /dependents $fdkDll)
if ($LASTEXITCODE -ne 0) { throw "Could not inspect FDK imports with '$dumpbin'." }
$needsCuFft = $fdkDependencies -match '^\s+cufft64_12\.dll\s*$'
$cuFftSource = Join-Path $CudaToolkitRoot 'bin/x64/cufft64_12.dll'
$cuFftTarget = Join-Path $out 'cufft64_12.dll'
if ($needsCuFft) {
    if (-not (Test-Path -LiteralPath $cuFftSource -PathType Leaf)) {
        throw "FDKRecon.dll imports cufft64_12.dll, but the selected CUDA Toolkit redistributable is missing: '$cuFftSource'. No package was produced."
    }
    if (Test-Path -LiteralPath $cuFftTarget -PathType Leaf) {
        if ((Get-Sha256 $cuFftSource) -cne (Get-Sha256 $cuFftTarget)) {
            throw "Existing '$cuFftTarget' differs from the selected CUDA Toolkit redistributable. It was not overwritten."
        }
    } else {
        [IO.File]::Copy($cuFftSource, $cuFftTarget)
    }
    Write-Host "Deployed cuFFT runtime '$cuFftTarget' from '$cuFftSource'."
}

$crtDir = Join-Path $VCRedistRoot ("x64\Microsoft.VC{0}.CRT" -f $PlatformToolset.Substring(1))
$crtFiles = 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'
foreach ($name in $crtFiles) {
    $source = Join-Path $crtDir $name
    $dest = Join-Path $out $name
    if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
        throw "The selected MSVC toolset is missing the redistributable '$source'."
    }
    if ((Test-Path -LiteralPath $dest) -and
        ((Get-Sha256 $source) -cne (Get-Sha256 $dest))) {
        throw "Existing '$dest' differs from the selected MSVC redistributable. It was not overwritten."
    }
}

# Qt 6 prefers qt6.conf if present. Leave private configurations intact rather
# than silently deploying plugins to a directory a custom config will not use.
$conf = Join-Path $out 'qt.conf'
$confText = "[Paths]`r`nPrefix = .`r`nPlugins = .`r`n"
if ((Test-Path -LiteralPath (Join-Path $out 'qt6.conf')) -or
    ((Test-Path -LiteralPath $conf) -and
     (([IO.File]::ReadAllText($conf).Trim() -replace '\r?\n', "`n") -cne ($confText.Trim() -replace '\r?\n', "`n")))) {
    throw "A custom Qt configuration in '$out' would override this deployment layout. It was not changed."
}

Write-Host "Deploying Qt Release from '$qtBin' to '$out'."
$oldPath = $env:PATH
try {
    $env:PATH = "$qtBin;$oldPath"
    & $deployQt --release --qtpaths $qtPaths --dir $out --no-compiler-runtime `
        --no-network --exclude-plugins qtuiotouchplugin,qnetworklistmanager,qcertonlybackend,qopensslbackend,qschannelbackend `
        --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw --no-translations $app.FullName
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed (exit $LASTEXITCODE)." }
} finally {
    $env:PATH = $oldPath
}

# Remove only known optional Qt networking plugins that may remain from an
# earlier deployment in this output directory.
$optionalFiles = @(
    'Qt6Network.dll',
    'generic\qtuiotouchplugin.dll',
    'networkinformation\qnetworklistmanager.dll',
    'tls\qcertonlybackend.dll',
    'tls\qopensslbackend.dll',
    'tls\qschannelbackend.dll'
)
foreach ($relative in $optionalFiles) {
    $path = Join-Path $out $relative
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        Remove-Item -LiteralPath $path
    }
}
# A stale plugin directory can contain a network plugin that was renamed or
# added by a newer Qt kit. Remove only the known network-only plugin roots.
foreach ($directory in 'networkinformation', 'tls') {
    $path = Join-Path $out $directory
    if (Test-Path -LiteralPath $path -PathType Container) {
        Remove-Item -LiteralPath $path -Recurse -Force
    }
}
foreach ($directory in 'generic', 'networkinformation', 'tls') {
    $path = Join-Path $out $directory
    if ((Test-Path -LiteralPath $path -PathType Container) -and
        -not (Get-ChildItem -LiteralPath $path -Force | Select-Object -First 1)) {
        Remove-Item -LiteralPath $path
    }
}

foreach ($name in 'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Svg.dll', 'Qt6Widgets.dll',
    'platforms\qwindows.dll', 'iconengines\qsvgicon.dll', 'imageformats\qsvg.dll',
    'styles\qmodernwindowsstyle.dll') {
    if (-not (Test-Path -LiteralPath (Join-Path $out $name) -PathType Leaf)) {
        throw "windeployqt did not deploy the required '$name' to '$out'."
    }
}
if ($presentRuntime) {
    foreach ($relative in $presentRuntime.Files.Keys) {
        $source = $presentRuntime.Files[$relative]
        $destination = Join-Path $out $relative
        $hash = Get-Sha256 $source
        [IO.File]::Copy($source, $destination, $true)
        if ((Get-Sha256 $destination) -cne $hash) { throw "Qt presentation runtime copy mismatch: '$relative'." }
        Write-Host "Deployed patched Qt runtime '$relative' from '$source'."
    }
    $manifestDestination = Join-Path $out 'qt-present-runtime.json'
    $manifestHash = Get-Sha256 $presentRuntime.Manifest
    [IO.File]::Copy($presentRuntime.Manifest, $manifestDestination, $true)
    if ((Get-Sha256 $manifestDestination) -cne $manifestHash) { throw 'Qt presentation runtime manifest copy mismatch.' }
    $patchDestination = Join-Path $out 'qtbase-6.12.1-qvulkanwindow-present.patch'
    $patchHash = Get-Sha256 $presentRuntime.Patch
    [IO.File]::Copy($presentRuntime.Patch, $patchDestination, $true)
    if ((Get-Sha256 $patchDestination) -cne $patchHash) { throw 'Qt presentation patch copy mismatch.' }
}
elseif (Test-Path -LiteralPath (Join-Path $out 'qt-present-runtime.json') -PathType Leaf) {
    throw "An existing patched Qt runtime was found without its build manifest: '$out'."
}
foreach ($relative in $optionalFiles) {
    if (Test-Path -LiteralPath (Join-Path $out $relative)) {
        throw "Optional Qt networking component remains in the deployment: '$relative'."
    }
}
foreach ($directory in 'networkinformation', 'tls') {
    if (Test-Path -LiteralPath (Join-Path $out $directory)) {
        throw "Optional Qt networking directory remains in the deployment: '$directory'."
    }
}
foreach ($name in $crtFiles) {
    $dest = Join-Path $out $name
    if (-not (Test-Path -LiteralPath $dest)) {
        [IO.File]::Copy((Join-Path $crtDir $name), $dest)
    }
}
if (-not (Test-Path -LiteralPath $conf)) {
    Set-Content -LiteralPath $conf -Value $confText -Encoding Ascii -NoNewline
}
