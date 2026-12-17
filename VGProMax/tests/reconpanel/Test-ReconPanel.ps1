param([Parameter(Mandatory)] [string] $QtRoot)

# Run in an x64 Visual Studio Developer PowerShell; never starts the app.
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$ui = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../ui/reconstruction')).Path
$fdk = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../../FDKRecon/include')).Path
$jsonInclude = (Resolve-Path -LiteralPath (Join-Path $repoRoot 'external/sources/nlohmann-json/single_include')).Path
$tmpRoot = Join-Path $repoRoot 'tmp'
$null = New-Item -ItemType Directory -Force -Path $tmpRoot
$out = New-Item -ItemType Directory -Path (Join-Path $tmpRoot ('vgpro-recon-panel-' + [guid]::NewGuid().ToString('N')))
Write-Host "Offscreen ReconPanel output: $($out.FullName)"

$previousPath = $env:PATH
$previousQpa = $env:QT_QPA_PLATFORM
Push-Location -LiteralPath $out.FullName
try {
    & (Join-Path $qt 'bin/moc.exe') "-I$fdk" -DQT_NO_KEYWORDS (Join-Path $ui 'ReconPanel.h') -o moc_ReconPanel.cpp
    if ($LASTEXITCODE -ne 0) { throw 'ReconPanel moc failed.' }

    & (Join-Path $qt 'bin/rcc.exe') (Join-Path $PSScriptRoot '../../ui/resources/fontawesome.qrc') --name fontawesome -o qrc_fontawesome.cpp
    if ($LASTEXITCODE -ne 0) { throw 'Font Awesome resource compilation failed.' }

    & $cl /nologo /EHsc /std:c++20 /Zc:__cplusplus /permissive- /utf-8 /MT /O2 /W4 /WX `
        /DNDEBUG /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DQT_NO_KEYWORDS /external:anglebrackets /external:W0 `
        "/I$qt/include" "/I$qt/include/QtCore" "/I$qt/include/QtGui" "/I$qt/include/QtWidgets" "/I$fdk" "/I$jsonInclude" "/I$ui" "/I$(Join-Path $PSScriptRoot '../../ui/widgets')" `
        (Join-Path $PSScriptRoot 'ReconPanelTests.cpp') (Join-Path $ui 'ReconPanel.cpp') ./moc_ReconPanel.cpp ./qrc_fontawesome.cpp `
        /Fe:ReconPanelTests.exe /link "/LIBPATH:$qt/lib" Qt6Widgets.lib Qt6Gui.lib Qt6Core.lib
    if ($LASTEXITCODE -ne 0) { throw 'ReconPanelTests build failed.' }

    $env:PATH = "$qt/bin;$previousPath"
    $env:QT_QPA_PLATFORM = 'offscreen'
    & ./ReconPanelTests.exe 'recon-panel-offscreen.png'
    if ($LASTEXITCODE -ne 0) { throw "ReconPanelTests failed ($LASTEXITCODE)." }
} finally {
    Pop-Location
    $env:PATH = $previousPath
    $env:QT_QPA_PLATFORM = $previousQpa
}
