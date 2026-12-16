# Run the BUNDLED vox-uxplay folder under Intel SDE emulating a pre-AVX CPU (Nehalem: SSE4.2, no AVX,
# no BMI). Any illegal or unsupported instruction in uxplay.exe, the DLLs it loads or the GStreamer
# plugins it loads fails the run. Unlike vox/check-cpu-baseline.sh, which reads the code we compile,
# this executes what ships, DLLs included, and honours the CPUID checks in FFmpeg and GStreamer.
#   1. uxplay.exe -h under SDE (skipped for a Bonjour build: dnssd.dll is not on the runner).
#   2. gst-inspect-1.0 --exists avdec_h264 under SDE. SDE follows child processes, so this runs
#      gst-plugin-scanner and loads the bundled plugins (libav, videoparsersbad, d3d11 and the rest).
param(
  [Parameter(Mandatory = $true)][string]$Root,
  [Parameter(Mandatory = $true)][string]$Sde,
  [string]$Mdns = 'internal',
  [string]$Chip = '-nhm'
)
$ErrorActionPreference = 'Stop'

$bin = Join-Path $Root 'bin'
$env:PATH = "$bin;$env:SystemRoot\System32;$env:SystemRoot;$env:SystemRoot\System32\WindowsPowerShell\v1.0"
foreach ($v in 'GST_PLUGIN_PATH', 'GST_PLUGIN_PATH_1_0', 'GST_PLUGIN_SYSTEM_PATH', 'GST_PLUGIN_SYSTEM_PATH_1_0', 'GST_PLUGIN_SCANNER', 'GST_PLUGIN_SCANNER_1_0') {
  Remove-Item "Env:$v" -ErrorAction SilentlyContinue
}
# A fresh registry, so every plugin loads (and is scanned) under SDE.
$env:GST_REGISTRY_1_0 = Join-Path $env:RUNNER_TEMP "vox-uxplay-sde-registry-$PID.bin"
$env:HOME = $env:RUNNER_TEMP

$bad = 'not valid for specified chip|unsupported instruction|illegal instruction|invalid opcode|SDE ERROR|STATUS_ILLEGAL_INSTRUCTION|0xC000001D'
$failed = $false

function Invoke-Sde([string]$Name, [string]$Exe, [string[]]$ExeArgs) {
  Write-Host "== sde $Chip -- $Name $($ExeArgs -join ' ')"
  $log = Join-Path $Root "ci-sde-$Name.txt"
  $sdeArgs = @($Chip, '--', $Exe) + $ExeArgs
  Push-Location $env:RUNNER_TEMP
  try {
    $ErrorActionPreference = 'Continue'
    $out = & $Sde @sdeArgs 2>&1 | ForEach-Object { "$_" }
    $code = $LASTEXITCODE
  } finally { $ErrorActionPreference = 'Stop'; Pop-Location }
  $out | Set-Content -Path $log
  $out | Select-Object -First 60 | Write-Host
  $hit = $out | Select-String -Pattern $bad
  if ($hit) {
    Write-Host "::error::sde-check: $Name hit an instruction the $Chip CPU lacks:"
    $hit | Select-Object -First 10 | ForEach-Object { Write-Host $_.Line }
    return $false
  }
  if ($code -ne 0) { Write-Host "::error::sde-check: $Name exited $code under SDE"; return $false }
  Write-Host "sde-check: $Name OK under $Chip"
  return $true
}

if ($Mdns -ne 'bonjour') {
  if (-not (Invoke-Sde 'uxplay-h' (Join-Path $bin 'uxplay.exe') @('-h'))) { $failed = $true }
} else {
  Write-Warning 'bonjour build: uxplay.exe needs dnssd.dll from the Apple Bonjour service; skipping uxplay -h under SDE'
}
if (-not (Invoke-Sde 'gst-inspect' (Join-Path $bin 'gst-inspect-1.0.exe') @('--exists', 'avdec_h264'))) { $failed = $true }
if ($failed) { exit 1 }
