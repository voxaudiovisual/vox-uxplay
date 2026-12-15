# Smoke test for a bundled vox-uxplay folder, run OUTSIDE MSYS2 with a clean PATH, so it proves the
# folder carries everything it needs (as on a Satellite box with no MSYS2).
#   1. uxplay.exe -v runs and prints the version.
#   2. gst-inspect-1.0 finds every element UxPlay uses, from the bundled plugins only.
#   3. uxplay.exe starts and runs for a few seconds; its startup log is kept in the folder
#      (ci-startup-log.txt). A GStreamer pipeline parse failure or a missing element fails the test.
param([Parameter(Mandatory = $true)][string]$Root, [string]$Mdns = 'internal')
$ErrorActionPreference = 'Stop'

$bin = Join-Path $Root 'bin'
$env:PATH = "$bin;$env:SystemRoot\System32;$env:SystemRoot;$env:SystemRoot\System32\WindowsPowerShell\v1.0"
foreach ($v in 'GST_PLUGIN_PATH', 'GST_PLUGIN_PATH_1_0', 'GST_PLUGIN_SYSTEM_PATH', 'GST_PLUGIN_SYSTEM_PATH_1_0', 'GST_PLUGIN_SCANNER', 'GST_PLUGIN_SCANNER_1_0') {
  Remove-Item "Env:$v" -ErrorAction SilentlyContinue
}
$env:GST_REGISTRY_1_0 = Join-Path $env:RUNNER_TEMP "vox-uxplay-registry-$PID.bin"
$env:HOME = $env:RUNNER_TEMP

$uxplay = Join-Path $bin 'uxplay.exe'
$inspect = Join-Path $bin 'gst-inspect-1.0.exe'

# A Bonjour build imports dnssd.dll, which only the Apple Bonjour service installs. The CI runner has
# none, so uxplay.exe itself cannot load there; only the GStreamer half is tested for that build.
$runUxplay = $Mdns -ne 'bonjour'
if (-not $runUxplay) { Write-Warning 'bonjour build: uxplay.exe needs dnssd.dll from the Apple Bonjour service; skipping the uxplay runs' }

if ($runUxplay) {
  Write-Host '== uxplay -v'
  $ver = & $uxplay -v 2>&1
  if ($LASTEXITCODE -ne 0) { Write-Error "uxplay -v exited $LASTEXITCODE`n$ver" }
  $ver | Write-Host
}

Write-Host '== GStreamer elements (bundled plugins only)'
# The hardware decoders (d3d11h264dec, d3d12h264dec) register only on a GPU with video decode, so
# the CI runner (no GPU) cannot list them. On the box, `gst-inspect-1.0 d3d11h264dec` checks them.
$elements = @(
  'queue', 'appsrc', 'decodebin', 'h264parse', 'h265parse', 'avdec_h264', 'avdec_h265', 'avdec_aac', 'avdec_alac',
  'd3d11videosink', 'd3d12videosink', 'videoconvert', 'videoscale', 'videoflip',
  'autovideosink', 'autoaudiosink', 'audioconvert', 'audioresample', 'volume', 'level',
  'wasapisink', 'wasapi2sink', 'directsoundsink', 'rtph264pay', 'rtph265pay', 'rtpL16pay', 'udpsink',
  'jpegdec', 'imagefreeze', 'textoverlay'
)
$bad = @()
foreach ($e in $elements) {
  & $inspect --exists $e
  if ($LASTEXITCODE -ne 0) { $bad += $e }
}
if ($bad.Count -gt 0) {
  & $inspect 2>&1 | Select-Object -Last 40 | Write-Host
  Write-Error "missing GStreamer elements: $($bad -join ', ')"
}
"all $($elements.Count) elements found" | Write-Host

if ($runUxplay) {
  Write-Host '== uxplay startup (8 s)'
  $log = Join-Path $Root 'ci-startup-log.txt'
  $err = Join-Path $env:RUNNER_TEMP 'uxplay-stderr.txt'
  # The planned Vox Cast arguments: pinned name, legacy pinned ports (-p: TCP 7000,7001,7100; UDP 6000,6001,7011). No -nohold.
  # No -d: on Windows uxplay leaves stdout unbuffered only without -d (uxplay.cpp main, setbuf(stdout, NULL)), and a pipe reader needs that.
  $p = Start-Process -FilePath $uxplay -ArgumentList @('-n', 'VoxCI', '-nh', '-p') `
    -RedirectStandardOutput $log -RedirectStandardError $err -NoNewWindow -PassThru
  Start-Sleep -Seconds 8
  $exited = $p.HasExited
  if (-not $exited) { Stop-Process -Id $p.Id -Force }
  Add-Content -Path $log -Value "`n---- stderr ----"
  Get-Content $err | Add-Content -Path $log
  Get-Content $log | Write-Host
  $text = Get-Content $log -Raw
  if ($text -match 'gst_parse_launch failed' -or $text -match 'no element') { Write-Error 'a GStreamer pipeline failed to build' }
  if ($exited) { Write-Warning "uxplay exited by itself within 8 s (exit $($p.ExitCode)); see the log above" }
}
'smoke test passed' | Write-Host
