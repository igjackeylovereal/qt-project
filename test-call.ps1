param(
    [string]$QtBin = 'E:\qt\5.14.2\mingw73_64\bin',
    [string]$CompilerBin = 'E:\qt\Tools\mingw730_64\bin'
)
$ErrorActionPreference = 'Stop'
$env:PATH = $CompilerBin + ';' + $QtBin + ';' + $env:PATH
foreach ($name in @('callrouter_test', 'callwire')) {
    $build = Join-Path $PSScriptRoot ('build-test-' + $name)
    New-Item -ItemType Directory -Force $build | Out-Null
    Push-Location -LiteralPath $build
    try {
        & (Join-Path $QtBin 'qmake.exe') ('../tests/' + $name + '.pro') -spec win32-g++ CONFIG+=debug
        if ($LASTEXITCODE -ne 0) { throw "$name qmake failed" }
        & (Join-Path $CompilerBin 'mingw32-make.exe') -j4
        if ($LASTEXITCODE -ne 0) { throw "$name build failed" }
        & (Join-Path $build ('debug/' + $name + '.exe'))
        if ($LASTEXITCODE -ne 0) { throw "$name test failed" }
    } finally { Pop-Location }
}
