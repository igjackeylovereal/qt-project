param(
    [string]$QtBin = 'E:\qt\5.14.2\mingw73_64\bin',
    [string]$CompilerBin = 'E:\qt\Tools\mingw730_64\bin'
)
$ErrorActionPreference = 'Stop'
$env:PATH = $CompilerBin + ';' + $QtBin + ';' + $env:PATH
foreach ($component in @('Server', 'Client')) {
    $buildPath = Join-Path $PSScriptRoot ('build-fast-' + $component.ToLowerInvariant())
    New-Item -ItemType Directory -Force -Path $buildPath | Out-Null
    Push-Location -LiteralPath $buildPath
    try {
        & (Join-Path $QtBin 'qmake.exe') ('../' + $component + '/' + $component + '.pro') -spec win32-g++ CONFIG+=debug
        if ($LASTEXITCODE -ne 0) { throw "$component qmake failed" }
        & (Join-Path $CompilerBin 'mingw32-make.exe') -j4
        if ($LASTEXITCODE -ne 0) { throw "$component build failed" }
    } finally { Pop-Location }
}
Write-Host 'Build complete. See README.md for configuration and matching client/server requirements.'
