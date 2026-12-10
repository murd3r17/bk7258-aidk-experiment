# SPDX-License-Identifier: Apache-2.0
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Image,
    [Parameter(Mandatory = $true)][ValidatePattern('^COM[1-9][0-9]*$')][string]$Port,
    [ValidateRange(1, 60)][int]$RecordSeconds = 3,
    [ValidateRange(5, 120)][int]$BootWaitSec = 45,
    [string]$OutputRoot = (Join-Path (Split-Path (Split-Path $PSScriptRoot)) '上板记录')
)

$ErrorActionPreference = 'Stop'
$hostPowershell = Join-Path $PSHOME 'powershell.exe'
if (-not (Test-Path -LiteralPath $hostPowershell -PathType Leaf)) {
    $hostPowershell = Join-Path $PSHOME 'pwsh.exe'
}
$bootScript = Join-Path (Split-Path $PSScriptRoot) '串口脚本/FirstBootAccept.ps1'
$visionScript = Join-Path $PSScriptRoot 'Invoke-BkVisionDemo.ps1'
$expected = '75a4f9835b7c701ec4bca343ce1b975492924dab8fec6b4eebde3712e351d6ef'
$imageInfo = Get-Item -LiteralPath $Image
if ($imageInfo.PSIsContainer -or $imageInfo.Length -ne 8388608) {
    throw 'Select the 8 MiB first-install image actually used on this board.'
}
$digest = (Get-FileHash -LiteralPath $imageInfo.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
if ($digest -cne $expected) {
    throw 'This path is for the verified AIDK 0.7.0+1 first-install image. Check the image before starting.'
}
if (-not (Test-Path -LiteralPath $bootScript -PathType Leaf) -or
    -not (Test-Path -LiteralPath $visionScript -PathType Leaf)) {
    throw 'Acceptance scripts are missing. Run this file from the course demo tools directory.'
}

$runName = 'Demo-{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), ([guid]::NewGuid().ToString('N').Substring(0, 8))
$root = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) $runName
$bootRoot = Join-Path $root 'first-boot'
$visionRoot = Join-Path $root 'vision'
Write-Host "Demo evidence: $root"
$sessionArguments = @('-Port', $Port, '-ImageSha256', $digest, '-OutputRoot', $bootRoot, '-BootWaitSec', $BootWaitSec)
& $hostPowershell -NoLogo -NoProfile -ExecutionPolicy RemoteSigned -File $bootScript @sessionArguments
$bootResult = $LASTEXITCODE
if ($bootResult -ne 0) {
    Write-Warning "Boot checks did not pass. See $bootRoot"
    exit $bootResult
}
$reports = @(Get-ChildItem -LiteralPath $bootRoot -File -Filter 'acceptance.json' -Recurse)
if ($reports.Count -ne 1) {
    throw "Expected one first-boot report in $bootRoot"
}
$sessionArguments = @('-FirstBootAcceptance', $reports[0].FullName, '-OutputDirectory', $visionRoot,
                      '-Port', $Port, '-RecordSeconds', $RecordSeconds, '-CheckRecord')
& $hostPowershell -NoLogo -NoProfile -ExecutionPolicy RemoteSigned -File $visionScript @sessionArguments
$visionResult = $LASTEXITCODE
if ($visionResult -ne 0) {
    Write-Warning "Camera checks did not pass. See $visionRoot"
    exit $visionResult
}
Write-Host "First boot report: $($reports[0].FullName)"
Write-Host "Camera report: $(Join-Path $visionRoot 'serial-demo.json')"
exit 0
