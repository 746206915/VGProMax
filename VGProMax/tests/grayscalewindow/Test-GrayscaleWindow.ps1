param([Parameter(Mandatory)] [string] $QtRoot, [string] $VulkanSdk = $env:VULKAN_SDK)

# Run in x64 Visual Studio Developer PowerShell; output stays outside the repo.
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../..')).Path
$cl = (Get-Command cl.exe -ErrorAction Stop).Source
$qt = (Resolve-Path -LiteralPath $QtRoot).Path
$ui = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../ui/widgets')).Path
if (!$VulkanSdk -or !(Test-Path -LiteralPath (Join-Path $VulkanSdk 'Include/vulkan/vulkan.h'))) {
    throw 'Specify -VulkanSdk or VULKAN_SDK for QVulkanInstance headers. No Vulkan device is used.'
}
$tmpRoot = Join-Path $repoRoot 'tmp'
$null = New-Item -ItemType Directory -Force -Path $tmpRoot
$out = New-Item -ItemType Directory -Path (Join-Path $tmpRoot ('vgpro-gray-window-' + [guid]::NewGuid().ToString('N')))
Write-Host "Offscreen grayscale window output: $($out.FullName)"

$previousPath = $env:PATH
$previousQpa = $env:QT_QPA_PLATFORM
Push-Location -LiteralPath $out.FullName
try {
    & (Join-Path $qt 'bin/moc.exe') (Join-Path $ui 'GrayHistogramPlot.h') -o moc_GrayHistogramPlot.cpp
    if ($LASTEXITCODE -ne 0) { throw 'GrayHistogramPlot moc failed.' }
    $env:PATH = "$qt/bin;$previousPath"
    $env:QT_QPA_PLATFORM = 'offscreen'
    foreach ($target in 'GrayscaleWindowTests', 'GrayscalePlotBindingTests') {
        $plot = if ($target -eq 'GrayscaleWindowTests') { Join-Path $ui 'GrayHistogramPlot.cpp' } else { '/DVG_TEST_RECORDING_PLOT' }
        & $cl /nologo /EHsc /std:c++20 /Zc:__cplusplus /permissive- /utf-8 /MT /O2 /W4 /WX `
            /DNDEBUG /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DQT_NO_KEYWORDS /DQT_WIDGETS_LIB /DQT_GUI_LIB /external:anglebrackets /external:W0 `
            "/I$qt/include" "/I$qt/include/QtCore" "/I$qt/include/QtGui" "/I$qt/include/QtWidgets" "/I$qt/include/QtTest" `
            "/I$VulkanSdk/Include" $plot (Join-Path $PSScriptRoot 'GrayscaleWindowTests.cpp') ./moc_GrayHistogramPlot.cpp `
            "/Fe:$target.exe" /link "/LIBPATH:$qt/lib" Qt6Widgets.lib Qt6Gui.lib Qt6Core.lib Qt6Test.lib
        if ($LASTEXITCODE -ne 0) { throw "$target build failed." }
        & "./$target.exe"
        if ($LASTEXITCODE -ne 0) { throw "$target failed ($LASTEXITCODE)." }
    }
} finally {
    Pop-Location
    $env:PATH = $previousPath
    $env:QT_QPA_PLATFORM = $previousQpa
}
