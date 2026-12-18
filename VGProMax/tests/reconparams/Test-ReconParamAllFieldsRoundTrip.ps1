param([Parameter(Mandatory)] [string] $QtRoot)

$ErrorActionPreference = 'Stop'
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$ui = Join-Path $root 'VGProMax/ui/reconstruction'
$fdk = Join-Path $root 'FDKRecon/include'
$iterative = Join-Path $root 'IterativeRecon/include'
$out = New-Item -ItemType Directory -Path (Join-Path $root ('x64/recon-all-fields-' + [guid]::NewGuid().ToString('N')))
Write-Host "Offscreen ReconParam round-trip output: $($out.FullName)"

$previousPath = $env:PATH
$previousQpa = $env:QT_QPA_PLATFORM
Push-Location -LiteralPath $out.FullName
try {
    & (Join-Path $qt 'bin/moc.exe') "-I$fdk" "-I$iterative" -DQT_NO_KEYWORDS (Join-Path $ui 'ReconPanel.h') -o moc_ReconPanel.cpp
    if ($LASTEXITCODE -ne 0) { throw 'ReconPanel moc failed.' }

    & $cl /nologo /EHsc /std:c++20 /Zc:__cplusplus /permissive- /utf-8 /MT /O2 /W4 /WX `
        /DNDEBUG /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DQT_NO_KEYWORDS /external:anglebrackets /external:W0 `
        "/I$qt/include" "/I$qt/include/QtCore" "/I$qt/include/QtGui" "/I$qt/include/QtWidgets" "/I$fdk" "/I$iterative" "/I$ui" "/I$root/VGProMax/ui/widgets" `
        (Join-Path $PSScriptRoot 'ReconParamAllFieldsRoundTripTests.cpp') (Join-Path $ui 'ReconPanel.cpp') ./moc_ReconPanel.cpp `
        /Fe:ReconParamAllFieldsRoundTripTests.exe /link /MACHINE:X64 "/LIBPATH:$qt/lib" Qt6Widgets.lib Qt6Gui.lib Qt6Core.lib
    if ($LASTEXITCODE -ne 0) { throw 'ReconParamAllFieldsRoundTripTests build failed.' }

    $env:PATH = "$qt/bin;$previousPath"
    $env:QT_QPA_PLATFORM = 'offscreen'
    & ./ReconParamAllFieldsRoundTripTests.exe
    if ($LASTEXITCODE -ne 0) { throw "ReconParamAllFieldsRoundTripTests failed ($LASTEXITCODE)." }
} finally {
    Pop-Location
    $env:PATH = $previousPath
    $env:QT_QPA_PLATFORM = $previousQpa
}
