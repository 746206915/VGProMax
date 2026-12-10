function Get-QtPresentPatch {
    [pscustomobject]@{
        Version = '6.12.1'
        Source = 'https://github.com/qt/qtbase.git'
        Commit = '5af1a37e31a869cd6eb8a73d82e2c71a450e6634'
        Path = Join-Path $PSScriptRoot 'patches/qtbase-6.12.1-qvulkanwindow-present.patch'
    }
}

function Get-QtPresentSha256([string]$Path) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try {
        $stream = [IO.File]::OpenRead($Path)
        try { [BitConverter]::ToString($algorithm.ComputeHash($stream)).Replace('-', '') }
        finally { $stream.Dispose() }
    } finally {
        $algorithm.Dispose()
    }
}

function Get-QtPresentRuntime([string]$Path, [string]$QtVersion) {
    $patch = Get-QtPresentPatch
    if ($QtVersion -cne $patch.Version) {
        throw "The Vulkan presentation patch requires a Qt $($patch.Version) kit, found '$QtVersion'."
    }
    $root = (Resolve-Path -LiteralPath $Path).ProviderPath
    $manifestPath = Join-Path $root 'qt-present-runtime.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($manifest.QtVersion -cne $patch.Version -or
        $manifest.QtBaseSource -cne $patch.Source -or
        $manifest.QtBaseCommit -cne $patch.Commit -or
        $manifest.PatchSHA256 -ine (Get-QtPresentSha256 $patch.Path)) {
        throw "The Qt presentation runtime manifest does not match the pinned QtBase source and patch: '$manifestPath'."
    }

    $files = [ordered]@{}
    foreach ($relative in 'Qt6Gui.dll', 'platforms\qwindows.dll') {
        $file = Get-Item -LiteralPath (Join-Path $root $relative)
        $expected = @($manifest.Files | Where-Object { $_.Path -ceq $relative })
        if ($file.PSIsContainer -or $file.VersionInfo.FileVersion -cne "$($patch.Version).0" -or
            $expected.Count -ne 1 -or $expected[0].SHA256 -ine (Get-QtPresentSha256 $file.FullName)) {
            throw "The Qt presentation runtime file does not match its manifest: '$relative'."
        }
        $files[$relative] = $file.FullName
    }
    [pscustomobject]@{ Files = $files; Manifest = $manifestPath; Patch = $patch.Path }
}
