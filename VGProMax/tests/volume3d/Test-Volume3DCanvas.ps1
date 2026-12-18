param(
    [Parameter(Mandatory)] [string] $QtRoot,
    [string] $OutputDirectory,
    [int] $DeviceIndex = -1
)

$ErrorActionPreference = 'Stop'
$compiler = (Get-Command cl.exe -ErrorAction Stop).Source
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$sdk = (Resolve-Path -LiteralPath $env:VULKAN_SDK).Path
$cuda = Join-Path $env:ProgramW6432 'NVIDIA GPU Computing Toolkit/CUDA/v13.5'
$sdkBin = Join-Path $sdk 'Bin'
$app = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$repoRoot = (Resolve-Path -LiteralPath (Join-Path $app '..')).Path
if (-not $OutputDirectory) { $OutputDirectory = Join-Path (Join-Path $repoRoot 'tmp') ('vgpro-volume3d-' + [guid]::NewGuid().ToString('N')) }
$null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutputDirectory)
$out = (New-Item -ItemType Directory -Force -Path $OutputDirectory).FullName
Write-Host "Volume3DCanvas test output: $out"

$shaderSpecs = @(
    @{ Source = 'Volume3DCanvas.vert'; Name = 'Volume3DCanvasVertexSpv.inc' },
    @{ Source = 'Volume3DCanvas.frag'; Name = 'Volume3DCanvasFragmentSpv.inc' },
    @{ Source = 'Volume3DComposite.vert'; Name = 'Volume3DCompositeVertexSpv.inc' },
    @{ Source = 'Volume3DComposite.frag'; Name = 'Volume3DCompositeFragmentSpv.inc' }
)
$embeddedDirectory = Join-Path $app 'ui/volume3d'
if (-not (Test-Path -LiteralPath (Join-Path $embeddedDirectory $shaderSpecs[0].Name))) {
    $embeddedDirectory = Join-Path $repoRoot 'x64/obj/VGProMax/Release'
}
foreach ($shader in $shaderSpecs) {
    $source = Join-Path $app "ui/volume3d/$($shader.Source)"
    $binary = Join-Path $out "$($shader.Source).spv"
    & (Join-Path $sdkBin 'glslc.exe') -O --target-env=vulkan1.1 $source -o $binary
    if ($LASTEXITCODE -ne 0) { throw "glslc failed: $source" }
    & (Join-Path $sdkBin 'spirv-val.exe') --target-env vulkan1.1 $binary
    if ($LASTEXITCODE -ne 0) { throw "spirv-val failed: $binary" }

    $array = Get-Content -Raw -LiteralPath (Join-Path $embeddedDirectory $shader.Name)
    $words = [regex]::Matches($array, '0x([0-9a-fA-F]{8})')
    $bytes = [IO.File]::ReadAllBytes($binary)
    if ($bytes.Length -ne 4 * $words.Count) { throw "Embedded shader size differs: $source" }
    for ($index = 0; $index -lt $words.Count; ++$index) {
        if ([Convert]::ToUInt32($words[$index].Groups[1].Value, 16) -ne [BitConverter]::ToUInt32($bytes, 4 * $index)) {
            throw "Embedded shader differs: $source at word $index"
        }
    }
    Write-Host "PASS $($shader.Source) SPIR-V validation and generated words"
}

$originalPath = $env:Path
$originalPluginPath = $env:QT_QPA_PLATFORM_PLUGIN_PATH
$originalLayerPath = $env:VK_LAYER_PATH
Push-Location -LiteralPath $out
try {
    $compileArgs = @(
        '/nologo', '/std:c++20', '/Zc:__cplusplus', '/permissive-', '/EHsc', '/MT', '/O2', '/DNDEBUG', '/W4', '/WX',
        '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', '/DVK_USE_PLATFORM_WIN32_KHR', '/DQT_NO_KEYWORDS',
        '/DVGPRO_VOLUME3D_CUDA_INTEROP',
        '/external:anglebrackets', '/external:W0',
        '/I', "$qt/include", '/I', "$qt/include/QtCore", '/I', "$qt/include/QtGui", '/I', "$sdk/Include",
        '/I', (Join-Path $cuda 'include'), '/I', (Join-Path $repoRoot 'FDKRecon/include'),
        '/I', $embeddedDirectory,
        "$PSScriptRoot/Volume3DCanvasTests.cpp", "$app/ui/volume3d/Volume3DCanvas.cpp",
        "$app/ui/volume3d/Volume3DCudaInterop.cpp", "$app/mpr/MprCore.cpp",
        '/Fe:Volume3DCanvasTests.exe', '/link', "/LIBPATH:$qt/lib", 'Qt6Gui.lib', 'Qt6Core.lib'
    )
    & $compiler @compileArgs
    if ($LASTEXITCODE -ne 0) { throw 'Volume3DCanvas test build failed.' }

    $env:Path = "$qt/bin;$originalPath"
    $env:QT_QPA_PLATFORM_PLUGIN_PATH = "$qt/plugins/platforms"
    $env:VK_LAYER_PATH = $sdkBin
    $testArgs = @('-platform', 'windows')
    if ($DeviceIndex -ge 0) { $testArgs += $DeviceIndex }
    $previousErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $log = & ./Volume3DCanvasTests.exe @testArgs 2>&1 | ForEach-Object { $_.ToString() }
        $testExit = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousErrorActionPreference
    }
    $log | Tee-Object -FilePath 'volume3d-validation.log'
    $validationMessages = $log | Where-Object {
        $_ -match 'Validation (Error|Warning)|VUID-|SYNC-HAZARD-|UNASSIGNED-'
    }
    if ($testExit -ne 0 -or $validationMessages) {
        throw 'Volume3DCanvas readback or Vulkan validation failed.'
    }
} finally {
    $env:Path = $originalPath
    $env:QT_QPA_PLATFORM_PLUGIN_PATH = $originalPluginPath
    $env:VK_LAYER_PATH = $originalLayerPath
    Pop-Location
}
