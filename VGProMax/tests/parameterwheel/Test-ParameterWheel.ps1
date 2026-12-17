param(
    [Parameter(Mandatory)] [string] $QtRoot,
    [string] $TiffRoot
)

# Run in an x64 Visual Studio Developer PowerShell. No shared build output.
$ErrorActionPreference = 'Stop'
if (!$TiffRoot) {
    $repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
    $deps = if ($env:VGProMax_DEPS) { $env:VGProMax_DEPS } else { Join-Path $repoRoot 'external' }
    $TiffRoot = Join-Path $deps 'install/libtiff/x64/Release'
}
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$tiff = (Resolve-Path -LiteralPath $TiffRoot).Path
$app = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$repoRoot = (Resolve-Path -LiteralPath (Join-Path $app '..')).Path
$fdk = (Resolve-Path -LiteralPath (Join-Path $app '../FDKRecon/include')).Path
$tmpRoot = Join-Path $repoRoot 'tmp'
$null = New-Item -ItemType Directory -Force -Path $tmpRoot
$out = New-Item -ItemType Directory -Path (Join-Path $tmpRoot ('vgpro-parameter-wheel-' + [guid]::NewGuid().ToString('N')))
Write-Host "Offscreen parameter wheel output: $($out.FullName)"

$previousPath = $env:PATH
$previousQpa = $env:QT_QPA_PLATFORM
Push-Location -LiteralPath $out.FullName
try {
    & (Join-Path $qt 'bin/moc.exe') "-I$fdk" -DQT_NO_KEYWORDS (Join-Path $app 'ui/reconstruction/ReconPanel.h') -o moc_ReconPanel.cpp
    if ($LASTEXITCODE -ne 0) { throw 'ReconPanel moc failed.' }
    & $cl /nologo /EHsc /std:c++20 /Zc:__cplusplus /permissive- /utf-8 /MT /O2 /W4 /WX `
        /DNDEBUG /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DQT_NO_KEYWORDS /DQT_WIDGETS_LIB /DQT_GUI_LIB /external:anglebrackets /external:W0 `
        "/I$qt/include" "/I$qt/include/QtCore" "/I$qt/include/QtGui" "/I$qt/include/QtWidgets" "/I$qt/include/QtTest" `
        "/I$fdk" "/I$tiff/include" (Join-Path $PSScriptRoot 'ParameterWheelTests.cpp') `
        (Join-Path $app 'ui/reconstruction/ReconPanel.cpp') (Join-Path $app 'ui/import/RawImportDialog.cpp') (Join-Path $app 'imaging/RawData.cpp') `
        (Join-Path $app 'app/AppVolumeLoadJob.cpp') `
        ./moc_ReconPanel.cpp /Fe:ParameterWheelTests.exe /link "/LIBPATH:$qt/lib" `
        Qt6Widgets.lib Qt6Gui.lib Qt6Core.lib Qt6Test.lib (Join-Path $tiff 'lib/tiff.lib')
    if ($LASTEXITCODE -ne 0) { throw 'ParameterWheelTests build failed.' }

    $env:PATH = "$qt/bin;$previousPath"
    $env:QT_QPA_PLATFORM = 'offscreen'
    & ./ParameterWheelTests.exe
    if ($LASTEXITCODE -ne 0) { throw "ParameterWheelTests failed ($LASTEXITCODE)." }
} finally {
    Pop-Location
    $env:PATH = $previousPath
    $env:QT_QPA_PLATFORM = $previousQpa
}
