param(
    [string]$DependencyRoot = 'D:\webrtc-m144',
    [ValidateRange(1, 64)][int]$Jobs = 6,
    [switch]$PackageOnly
)

# The fixed WebRTC checkout and its DEPS must already be synchronized.
$ErrorActionPreference = 'Stop'
$sourceCommit = '2ee3d0ca17c93bc2e8519efb6cb27625cf3efefd'
$buildCommit = '1bd2ee1a985e60cd0ea2d44502d3b3d8e1d7456d'
$toolsCommit = '8efa575d754b8703d99b0f827528e45aeaa167aa'
$DependencyRoot = [IO.Path]::GetFullPath($DependencyRoot).TrimEnd('\')
if ($DependencyRoot -match '[^\x21-\x7e]|[&|<>^%!\r\n]') {
    throw 'Use a short ASCII dependency directory without spaces or cmd special characters.'
}
if ($DependencyRoot.StartsWith($PSScriptRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Keep dependency sources and binaries outside the project repository.'
}
$sourceRoot = Join-Path $DependencyRoot 'checkout\src'
$toolsRoot = Join-Path $DependencyRoot 'depot_tools'
$packageRoot = Join-Path $DependencyRoot 'package'
$logsRoot = Join-Path $DependencyRoot 'logs'
$patchesRoot = Join-Path $DependencyRoot 'patches'
$utf8 = [Text.UTF8Encoding]::new($false)
foreach ($path in @($packageRoot, $logsRoot, $patchesRoot, (Join-Path $DependencyRoot 'tmp'))) {
    New-Item -ItemType Directory -Force -Path $path | Out-Null
}
foreach ($entry in @(@($sourceRoot, $sourceCommit), @((Join-Path $sourceRoot 'build'), $buildCommit), @($toolsRoot, $toolsCommit))) {
    $actual = & git -C $entry[0] rev-parse HEAD
    if ($LASTEXITCODE -ne 0 -or $actual -ne $entry[1]) { throw "Unexpected dependency revision: $($entry[0])" }
}
$gn = Join-Path $sourceRoot 'buildtools\win\gn.exe'
$ninja = Join-Path $sourceRoot 'third_party\ninja\ninja.exe'
if (!(Test-Path $gn) -or !(Test-Path $ninja)) { throw 'Synchronize the pinned DEPS and run its build preparation hooks first.' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -version '[17.0,18.0)' -products Microsoft.VisualStudio.Product.Community Microsoft.VisualStudio.Product.Professional Microsoft.VisualStudio.Product.Enterprise Microsoft.VisualStudio.Product.BuildTools -requires Microsoft.VisualStudio.Component.VC.ATLMFC Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'VS 2022 x64 C++ tools and MFC/ATL are required.' }
if ($vs -match '[&|<>^%!\r\n]') { throw 'Unsupported special characters in the VS installation path.' }
$globalConfig = Join-Path $DependencyRoot 'gitconfig'
if (!(Test-Path $globalConfig)) {
    [IO.File]::WriteAllText($globalConfig, "[depot-tools]`n    allowGlobalGitConfig = false`n", $utf8)
}
$envFile = Join-Path $DependencyRoot 'qt-build-env.cmd'
$envLines = @('@echo off', 'set "DEPOT_TOOLS_UPDATE=0"', 'set "DEPOT_TOOLS_WIN_TOOLCHAIN=0"', 'set "PROCESSOR_ARCHITECTURE=AMD64"')
$envLines += ('set "vs2022_install={0}"' -f $vs)
$envLines += ('call "{0}\VC\Auxiliary\Build\vcvars64.bat" >nul' -f $vs)
$envLines += 'if errorlevel 1 exit /b %errorlevel%'
$envLines += ('set "PATH={0};%PATH%"' -f $toolsRoot)
$envLines += ('set "TEMP={0}\tmp"' -f $DependencyRoot)
$envLines += ('set "TMP={0}\tmp"' -f $DependencyRoot)
$envLines += ('set "CIPD_CACHE_DIR={0}\cache\cipd"' -f $DependencyRoot)
$envLines += ('set "VPYTHON_VIRTUALENV_ROOT={0}\cache\vpython"' -f $DependencyRoot)
$envLines += ('set "GIT_CONFIG_GLOBAL={0}"' -f $globalConfig)
[IO.File]::WriteAllLines($envFile, $envLines, [Text.Encoding]::ASCII)

function Invoke-BuildStep([string]$Command, [string]$LogName) {
    $runner = Join-Path $DependencyRoot 'tmp\qt-webrtc-step.cmd'
    $stepLog = Join-Path $logsRoot $LogName
    # Redirect in cmd so Windows PowerShell does not treat informational stderr
    # from Python as a terminating NativeCommandError.
    $loggedCommand = '{0} > "{1}" 2>&1' -f $Command, $stepLog
    $lines = @('@echo off', ('call "{0}"' -f $envFile), 'if errorlevel 1 exit /b %errorlevel%', $loggedCommand, 'exit /b %errorlevel%')
    [IO.File]::WriteAllLines($runner, $lines, [Text.Encoding]::ASCII)
    & cmd.exe /d /c $runner
    if ($LASTEXITCODE -ne 0) { throw "Build step failed; see $logsRoot\$LogName" }
}

$crtFile = Join-Path $sourceRoot 'build\config\win\BUILD.gn'
$crtText = [IO.File]::ReadAllText($crtFile).Replace("`r`n", "`n")
if (!$crtText.Contains('qt_webrtc_dynamic_crt')) {
    if (@(& git -C (Join-Path $sourceRoot 'build') status --porcelain -- config/win/BUILD.gn).Count) { throw 'Preserve existing CRT configuration changes before applying the patch.' }
    $backup = Join-Path $patchesRoot 'win-BUILD.gn.before'
    if (!(Test-Path $backup)) { Copy-Item -LiteralPath $crtFile -Destination $backup }
    $marker = "declare_args() {`n"
    $offset = $crtText.IndexOf($marker)
    if ($offset -lt 0) { throw 'Unexpected GN args structure.' }
    $crtText = $crtText.Insert($offset + $marker.Length, "  # Local Qt integration: share the dynamic MSVC CRT.`n  qt_webrtc_dynamic_crt = false`n`n")
    foreach ($name in @('default_crt', 'release_crt')) {
        $old = 'config("' + $name + '") {' + "`n  if (is_component_build) {"
        $new = 'config("' + $name + '") {' + "`n  if (is_component_build || qt_webrtc_dynamic_crt) {"
        if (!$crtText.Contains($old)) { throw "Unexpected $name configuration." }
        $crtText = $crtText.Replace($old, $new)
    }
    [IO.File]::WriteAllText($crtFile, $crtText, $utf8)
}
$patch = (& git -C (Join-Path $sourceRoot 'build') diff -- config/win/BUILD.gn) -join "`n"
$patchFile = Join-Path $patchesRoot 'qt-dynamic-crt.patch'
[IO.File]::WriteAllText($patchFile, $patch + "`n", $utf8)
# Keep builtin video factories in the aggregate library, including fresh checkouts.
$rootGnFile = Join-Path $sourceRoot 'BUILD.gn'
$rootGnText = [IO.File]::ReadAllText($rootGnFile).Replace("`r`n", "`n")
$depsPattern = '(?ms)(  rtc_static_library\("webrtc"\) \{.*?^    deps = \[\n)(.*?)(^    \])'
$depsMatches = [regex]::Matches($rootGnText, $depsPattern)
if ($depsMatches.Count -ne 1) { throw 'Cannot uniquely locate the webrtc aggregate dependency list.' }
$depsMatch = $depsMatches[0]
$factoryDeps = $depsMatch.Groups[2].Value
foreach ($kind in @('decoder', 'encoder')) {
    $dependency = '      "api/video_codecs:builtin_video_' + $kind + '_factory",'
    if (!$factoryDeps.Contains($dependency + "`n")) {
        if ($PackageOnly) { throw 'Builtin video factories are missing; rebuild without PackageOnly first.' }
        $anchor = '      "api/video_codecs:video_' + $kind + '_factory_template",'
        if ([regex]::Matches($factoryDeps, [regex]::Escape($anchor + "`n")).Count -ne 1) {
            throw "Cannot uniquely locate video factory anchor: $kind"
        }
        $factoryDeps = $factoryDeps.Replace($anchor + "`n", $dependency + "`n" + $anchor + "`n")
    }
}
if ($factoryDeps -ne $depsMatch.Groups[2].Value) {
    $rootBackup = Join-Path $patchesRoot 'root-BUILD.gn.before'
    if (!(Test-Path -LiteralPath $rootBackup)) { Copy-Item -LiteralPath $rootGnFile -Destination $rootBackup }
    $rootGnText = $rootGnText.Remove($depsMatch.Groups[2].Index, $depsMatch.Groups[2].Length).Insert($depsMatch.Groups[2].Index, $factoryDeps)
    [IO.File]::WriteAllText($rootGnFile, $rootGnText, $utf8)
}
$rootPatch = (& git -C $sourceRoot diff -- BUILD.gn) -join "`n"
if ($LASTEXITCODE -ne 0) { throw 'Cannot record the root BUILD.gn patch.' }
$rootPatchFile = Join-Path $patchesRoot 'qt-video-factories.patch'
[IO.File]::WriteAllText($rootPatchFile, $rootPatch + "`n", $utf8)
$outRoot = Join-Path $sourceRoot 'out\qt-release'
New-Item -ItemType Directory -Path $outRoot -Force | Out-Null
$argsLines = @('target_os = "win"', 'target_cpu = "x64"', 'is_debug = false', 'is_component_build = false', 'is_clang = true', 'use_custom_libcxx = false', 'qt_webrtc_dynamic_crt = true', 'rtc_include_tests = false', 'rtc_build_examples = false', 'use_siso = false', 'use_remoteexec = false', 'use_thin_lto = false', 'symbol_level = 1')
$argsFile = Join-Path $outRoot 'args.gn'
$expectedArgs = ($argsLines -join "`n") + "`n"
if ($PackageOnly) {
    if (!(Test-Path $argsFile) -or [IO.File]::ReadAllText($argsFile).Replace("`r`n", "`n") -ne $expectedArgs) {
        throw 'PackageOnly requires the matching Release args.gn; rebuild with this script first.'
    }
} else {
    [IO.File]::WriteAllText($argsFile, $expectedArgs, $utf8)
}

Push-Location -LiteralPath $sourceRoot
try {
    if (!$PackageOnly) {
        Invoke-BuildStep ('"{0}" gen out\qt-release --fail-on-unused-args' -f $gn) 'sdk-gn.log'
        Invoke-BuildStep ('"{0}" -C out\qt-release -j{1} webrtc' -f $ninja, $Jobs) 'sdk-build.log'
    }
    $library = Join-Path $outRoot 'obj\webrtc.lib'
    if (!(Test-Path $library)) { throw 'The Release WebRTC library has not been built.' }
    Invoke-BuildStep ('"{0}" desc out\qt-release //:webrtc --format=json' -f $gn) 'sdk-target.json'
    $targetJson = Get-Content -Raw (Join-Path $logsRoot 'sdk-target.json') | ConvertFrom-Json
    $target = $targetJson.PSObject.Properties.Value
    if ($target.type -ne 'static_library') { throw 'Unexpected WebRTC output type.' }
    if (@($target.cflags) -notcontains '/MD' -or @($target.cflags) -contains '/MT') {
        throw 'The generated target must use the dynamic Release CRT.'
    }
    Copy-Item -LiteralPath $library -Destination (Join-Path $packageRoot 'webrtc.lib') -Force
    $header = @('#pragma once', '#if defined(_DEBUG) || !defined(NDEBUG)', '#error This WebRTC package requires a Release consumer.', '#endif', ('#define QT_PROJECT_WEBRTC_COMMIT "{0}"' -f $sourceCommit), '#ifndef _HAS_EXCEPTIONS', '#define _HAS_EXCEPTIONS 0', '#elif _HAS_EXCEPTIONS != 0', '#error Include the WebRTC build config before the standard library.', '#endif')
    foreach ($define in @($target.defines | Where-Object { $_ -match '^(WEBRTC_|RTC_ENABLE_|RTC_DAV1D_|ABSL_ALLOCATOR_NOTHROW|GOOGLE_PROTOBUF_NO_RTTI|PROTOBUF_INTERNAL_BOUNDS_CHECK_MODE_ABORT|_ENABLE_EXTENDED_ALIGNED_STORAGE|WIN32_LEAN_AND_MEAN|NOMINMAX|_WIN32_WINNT|WINVER|NTDDI_VERSION|WINAPI_FAMILY)' -and $_ -ne 'WEBRTC_LIBRARY_IMPL' })) {
        $pair = $define -split '=', 2
        $value = if ($pair.Count -eq 2) { $pair[1] } else { '1' }
        $header += '#ifndef ' + $pair[0]
        $header += '#define ' + $pair[0] + ' ' + $value
        $header += '#endif'
    }
    [IO.File]::WriteAllText((Join-Path $packageRoot 'qt_project_webrtc_build_config.h'), ($header -join "`n") + "`n", $utf8)
    $src = $sourceRoot.Replace('\', '/')
    $pkg = $packageRoot.Replace('\', '/')
    $pri = @('# Generated local SDK; retain its matching source and generated headers.', ('INCLUDEPATH += {0}' -f $pkg))
    foreach ($inc in $target.include_dirs) { $pri += 'INCLUDEPATH += ' + $src + '/' + $inc.TrimStart('/') }
    $pri += 'LIBS += ' + $pkg + '/webrtc.lib'
    foreach ($lib in $target.libs) { $pri += 'LIBS += ' + $(if ($lib.StartsWith('//')) { $src + '/' + $lib.TrimStart('/') } else { $lib }) }
    [IO.File]::WriteAllText((Join-Path $packageRoot 'webrtc-release.pri'), ($pri -join "`n") + "`n", $utf8)
    Invoke-BuildStep ('call "{0}\vpython3.bat" tools_webrtc\libs\generate_licenses.py --target //:webrtc "{1}" out\qt-release' -f $toolsRoot, $packageRoot) 'sdk-licenses.log'
    $manifest = [ordered]@{ webrtc = $sourceCommit; build = $buildCommit; depot_tools = $toolsCommit; configuration = 'Release'; architecture = 'x64'; crt = '/MD'; standardLibrary = 'MSVC STL'; cppStandard = 'C++20'; headerMode = 'Local matching source and generated header tree'; sourceRoot = $src; librarySHA256 = (Get-FileHash $library -Algorithm SHA256).Hash; libraryBytes = (Get-Item $library).Length; crtPatchSHA256 = (Get-FileHash $patchFile -Algorithm SHA256).Hash }
    $manifest.videoFactoriesPatchSHA256 = (Get-FileHash $rootPatchFile -Algorithm SHA256).Hash
    [IO.File]::WriteAllText((Join-Path $packageRoot 'dependency-lock.json'), ($manifest | ConvertTo-Json) + "`n", $utf8)
} finally { Pop-Location }
Write-Host "Local Release SDK prepared: $packageRoot"
