# Recreate the ASCII workspace alias after Windows restarts.
# No project files are moved or copied.
$ErrorActionPreference = 'Stop'
$workspaceRoot = Split-Path -Parent $PSScriptRoot
$driveName = 'Q:'
if (Test-Path -LiteralPath ($driveName + '\')) {
    $mapping = & "$env:SystemRoot\System32\subst.exe"
    $expectedMapping = $mapping | Where-Object {
        $_ -match '^Q:\\:\s*=>\s*(.+)$' -and $Matches[1].TrimEnd('\') -eq $workspaceRoot.TrimEnd('\')
    }
    if (-not $expectedMapping) {
        throw 'Q: is already in use by another location. Its mapping was left unchanged.'
    }
} else {
    & "$env:SystemRoot\System32\subst.exe" $driveName $workspaceRoot
    if ($LASTEXITCODE -ne 0) { throw 'Unable to create the Q: workspace alias.' }
}
Write-Host 'Open this project in Qt Creator:'
Write-Host 'Q:\qt-project-main\Client\Client.pro'
