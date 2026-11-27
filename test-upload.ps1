param(
    [string]$QtBin = 'E:\qt\5.14.2\mingw73_64\bin',
    [string]$CompilerBin = 'E:\qt\Tools\mingw730_64\bin'
)
$ErrorActionPreference = 'Stop'
$env:PATH = $CompilerBin + ';' + $QtBin + ';' + $env:PATH
foreach ($testName in @('fastupload_test', 'resume_test', 'fastupload_wire', 'resume_wire')) {
    $buildPath = Join-Path $PSScriptRoot ('build-test-' + $testName)
    New-Item -ItemType Directory -Force -Path $buildPath | Out-Null
    Push-Location -LiteralPath $buildPath
    try {
        & (Join-Path $QtBin 'qmake.exe') ('../tests/' + $testName + '.pro') -spec win32-g++ CONFIG+=debug
        if ($LASTEXITCODE -ne 0) { throw "$testName qmake failed" }
        & (Join-Path $CompilerBin 'mingw32-make.exe') -j4
        if ($LASTEXITCODE -ne 0) { throw "$testName build failed" }
        & (Join-Path $buildPath ('debug/' + $testName + '.exe'))
        if ($LASTEXITCODE -ne 0) { throw "$testName test failed" }
    } finally { Pop-Location }
}
