param(
    [Parameter(Mandatory)] [string] $QtRoot,
    [string] $LegacyReconObjects,
    [switch] $Numeric,
    [switch] $RawOnly,
    [switch] $Capture,
    [switch] $CaptureForms,
    [string] $TiffRoot,
    [string] $OutputRoot
)

$ErrorActionPreference = 'Stop'
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$ui = Join-Path $root 'VGProMax/ui'
$reconstructionUi = Join-Path $ui 'reconstruction'
$importUi = Join-Path $ui 'import'
$fdk = Join-Path $root 'FDKRecon/include'
if ($RawOnly -and !$Numeric) { throw '-RawOnly requires -Numeric.' }
if ($Capture -and ($Numeric -or $LegacyReconObjects)) { throw '-Capture uses only the current production reconstruction form.' }
if ($CaptureForms -and ($Capture -or $Numeric -or $LegacyReconObjects)) { throw '-CaptureForms uses both current production forms.' }
$caseName = 'UiWheelContractTests'
$defines = @()
$dependencies = @()
$includeFlags = @()
if ($LegacyReconObjects) {
    $legacy = (Resolve-Path -LiteralPath $LegacyReconObjects).Path
    $defines = @('/DUI_WHEEL_LEGACY')
    $inputs = @((Join-Path $legacy 'ReconPanel.obj'), (Join-Path $legacy 'moc_ReconPanel.obj'))
} else {
    $inputs = @((Join-Path $reconstructionUi 'ReconPanel.cpp'), './moc_ReconPanel.cpp')
}
if ($Capture) { $caseName = 'CaptureReconNumericForm' }
if ($Numeric) { $caseName = 'UiNumericEditorContractTests' }
if ($CaptureForms) { $caseName = 'CaptureProductionForms' }
if ($Numeric -or $CaptureForms) {
    if (!$TiffRoot) {
        $deps = if ($env:VGProMax_DEPS) { $env:VGProMax_DEPS } else { Join-Path $root 'external' }
        $TiffRoot = Join-Path $deps 'install/libtiff/x64/Release'
    }
    $tiff = (Resolve-Path -LiteralPath $TiffRoot).Path
    $includeFlags = @("/I$tiff/include")
    $dependencies = @((Join-Path $tiff 'lib/tiff.lib'))
    $inputs += @((Join-Path $importUi 'RawImportDialog.cpp'), (Join-Path $root 'VGProMax/imaging/RawData.cpp'))
}
$outBase = if ($OutputRoot) { (Resolve-Path -LiteralPath $OutputRoot).Path } else { Join-Path $root 'x64' }
$out = New-Item -ItemType Directory -Path (Join-Path $outBase ('uiwheel-contract-' + [guid]::NewGuid().ToString('N')))
Write-Host "Offscreen wheel contract output: $($out.FullName)"

$previousPath = $env:PATH
$previousQpa = $env:QT_QPA_PLATFORM
$previousScale = $env:QT_SCALE_FACTOR
Push-Location -LiteralPath $out.FullName
try {
    $hasManifest = !$LegacyReconObjects
    if ($hasManifest) {
        function Get-FormSourceManifest {
            $sourceInputs = @('VGProMax/app/main.cpp', 'VGProMax/VGProMax.vcxproj',
                'VGProMax/imaging/RawData.cpp', 'VGProMax/imaging/RawData.h',
                'VGProMax/ui/reconstruction/ReconPanel.cpp', 'VGProMax/ui/reconstruction/ReconPanel.h',
                'VGProMax/ui/import/RawImportDialog.cpp', 'VGProMax/ui/import/RawImportDialog.h',
                'VGProMax/ui/widgets/FluentControlsStyle.h', 'VGProMax/ui/widgets/WheelNeutralEditors.h',
                'VGProMax/ui/resources/fontawesome.qrc', 'VGProMax/ui/resources/fa-solid-900.ttf',
                'VGProMax/tests/uiwheel/CaptureProductionForms.cpp',
                'VGProMax/ui/reconstruction/ReconPanel.cpp')
            $sourceInputs | Sort-Object | ForEach-Object {
                '{0}  {1}' -f (Get-FileHash -LiteralPath (Join-Path $root $_)).Hash, $_
            }
        }
        $manifest = @(Get-FormSourceManifest)
        $manifest | Set-Content -LiteralPath './form-source-sha256.txt' -Encoding ascii
    }
    if (!$LegacyReconObjects) {
        & (Join-Path $qt 'bin/moc.exe') "-I$fdk" -DQT_NO_KEYWORDS (Join-Path $reconstructionUi 'ReconPanel.h') -o moc_ReconPanel.cpp
        if ($LASTEXITCODE -ne 0) { throw 'ReconPanel moc failed.' }
    }
    if ($CaptureForms) {
        & (Join-Path $qt 'bin/rcc.exe') (Join-Path $ui 'resources/fontawesome.qrc') --name fontawesome -o qrc_fontawesome.cpp
        if ($LASTEXITCODE -ne 0) { throw 'Font Awesome resource compilation failed.' }
        $includeFlags += @("/I$ui/widgets")
        $inputs += './qrc_fontawesome.cpp'
    }
    & $cl /nologo /EHsc /std:c++20 /Zc:__cplusplus /permissive- /utf-8 /MT /O2 /W4 /WX `
        /DNDEBUG /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DQT_NO_KEYWORDS /DQT_WIDGETS_LIB /external:anglebrackets /external:W0 `
        "/I$qt/include" "/I$qt/include/QtCore" "/I$qt/include/QtGui" "/I$qt/include/QtWidgets" "/I$qt/include/QtTest" "/I$fdk" `
        "/I$reconstructionUi" "/I$importUi" "/I$ui/widgets" `
        @defines @includeFlags (Join-Path $PSScriptRoot "$caseName.cpp") @inputs `
        "/Fe:$caseName.exe" /link /MACHINE:X64 "/LIBPATH:$qt/lib" Qt6Widgets.lib Qt6Gui.lib Qt6Core.lib Qt6Test.lib @dependencies
    if ($LASTEXITCODE -ne 0) { throw "$caseName build failed." }

    $env:PATH = "$qt/bin;$previousPath"
    $env:QT_QPA_PLATFORM = 'offscreen'
    if ($CaptureForms) {
        $failedScales = @()
        '{"screens":[{"name":"QA-1080p","x":0,"y":0,"width":1920,"height":1080,"logicalDpi":96,"logicalBaseDpi":96}]}' |
            Set-Content -LiteralPath './offscreen-1080p.json' -Encoding ascii
        $env:QT_QPA_PLATFORM = 'offscreen:configfile=offscreen-1080p.json'
        foreach ($scale in '1.25', '1.5') {
            $env:QT_SCALE_FACTOR = $scale
            & "./$caseName.exe"
            if ($LASTEXITCODE -ne 0) { $failedScales += "${scale}: $LASTEXITCODE" }
        }
        '{"screens":[{"name":"QA-short","x":0,"y":0,"width":1280,"height":800,"logicalDpi":96,"logicalBaseDpi":96}]}' |
            Set-Content -LiteralPath './offscreen-short.json' -Encoding ascii
        $env:QT_QPA_PLATFORM = 'offscreen:configfile=offscreen-short.json'
        & "./$caseName.exe" '--compact'
        if ($LASTEXITCODE -ne 0) { $failedScales += "Compact 1.5: $LASTEXITCODE" }
        if (Compare-Object $manifest @(Get-FormSourceManifest)) { throw 'Captured form inputs changed during the run.' }
        if ($failedScales) { throw "$caseName failed: $($failedScales -join ', ')." }
        exit 0
    }
    if ($RawOnly) { & "./$caseName.exe" '--raw-only' }
    else { & "./$caseName.exe" }
    $result = $LASTEXITCODE
    if ($hasManifest -and (Compare-Object $manifest @(Get-FormSourceManifest))) { throw 'Form inputs changed during the run.' }
    exit $result
} finally {
    Pop-Location
    $env:PATH = $previousPath
    $env:QT_QPA_PLATFORM = $previousQpa
    $env:QT_SCALE_FACTOR = $previousScale
}
