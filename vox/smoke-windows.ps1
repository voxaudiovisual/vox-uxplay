# Smoke test for a bundled vox-uxplay folder, run OUTSIDE MSYS2 with a clean PATH, so it proves the
# folder carries everything it needs (as on a Satellite box with no MSYS2).
#   1. uxplay.exe -v runs and prints the version.
#   2. gst-inspect-1.0 finds every element UxPlay uses, from the bundled plugins only.
#   3. uxplay.exe starts with each video path Vox Cast uses and keeps running for 8 s:
#        path D: -vs d3d11videosink -fs            log kept as ci-startup-d3d11.txt
#        path C: -vrtp "config-interval=1 ! ..."   log kept as ci-startup-vrtp.txt
#      An early exit, a pipeline parse failure, a missing element or any "*** ERROR:" line fails it.
#   4. internal (lib/mdnsd) builds: with uxplay running, vox/mdns-check.py asks for it the way iOS
#      and plain resolvers do and checks every answer (log kept as ci-mdns-check.txt). Builds whose
#      responder says how IPv4 multicast goes out ("mdnsd: IPv4 multicast on ...") must also send it
#      from a bound socket, counted ok in an "mdnsd: stats IPv4" line.
#   5. internal builds with the front door modes: vox/door-test.py runs an announcer and two
#      workers and plays the door and the phones (log kept as ci-door-test.txt).
param([Parameter(Mandatory = $true)][string]$Root, [string]$Mdns = 'internal')
$ErrorActionPreference = 'Stop'

# Python runs the mDNS check. Find it before PATH is cleared below.
$python = (Get-Command python -ErrorAction SilentlyContinue).Source
$mdnsCheck = Join-Path $PSScriptRoot 'mdns-check.py'
$doorTest = Join-Path $PSScriptRoot 'door-test.py'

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

# uxplay builds its GStreamer pipelines at startup (renderers/video_renderer.c video_renderer_init
# runs gst_parse_launch for the h264, h265 and jpeg pipelines), so an 8 s run with each video path
# proves the bundled plugins can build the exact pipelines Vox Cast asks for.
# The arguments are Vox Cast's own (vox-cast src/main/receivers/airplay/uxplayArgs.ts): the pinned
# name, the legacy pinned ports (-p), -nofreeze, and no -nohold. No -d: on Windows uxplay leaves
# stdout unbuffered only without -d (uxplay.cpp main, setbuf(stdout, NULL)).
function Invoke-UxPlayRun([string]$Name, [string]$ArgLine) {
  Write-Host "== uxplay startup, $Name (8 s): uxplay $ArgLine"
  $log = Join-Path $Root "ci-startup-$Name.txt"
  $err = Join-Path $env:RUNNER_TEMP "uxplay-stderr-$Name.txt"
  # One argument string, so the -vrtp pipeline stays one quoted argument.
  $p = Start-Process -FilePath $uxplay -ArgumentList $ArgLine -RedirectStandardOutput $log -RedirectStandardError $err -NoNewWindow -PassThru
  Start-Sleep -Seconds 8
  $exited = $p.HasExited
  if (-not $exited) { Stop-Process -Id $p.Id -Force; Start-Sleep -Milliseconds 500 }
  Add-Content -Path $log -Value "`n---- uxplay $ArgLine"
  Add-Content -Path $log -Value "---- stderr ----"
  Get-Content $err | Add-Content -Path $log
  Get-Content $log | Write-Host
  $text = Get-Content $log -Raw
  $problems = @()
  if ($exited) { $problems += "uxplay exited by itself within 8 s (exit $($p.ExitCode))" }
  if ($text -match 'gst_parse_launch failed') { $problems += 'a GStreamer pipeline failed to build (gst_parse_launch failed)' }
  if ($text -match 'no element') { $problems += 'a GStreamer element is missing (no element)' }
  $errLines = @(($text -split "`r?`n") | Where-Object { $_.StartsWith('*** ERROR:') })
  if ($errLines.Count -gt 0) { $problems += "uxplay printed errors: $($errLines -join ' | ')" }
  if ($text -notmatch 'Initialized server socket\(s\)') { $problems += 'uxplay never printed "Initialized server socket(s)"' }
  return $problems
}

# Service discovery, internal builds: start uxplay as Vox Cast does, then let vox/mdns-check.py ask
# for it (multicast browse, legacy query, known answer, AAAA) on this runner's own network adapter.
function Invoke-MdnsCheck {
  Write-Host '== mDNS check: vox/mdns-check.py against a running uxplay'
  if (-not $python) { return @('python is not on this runner, so the mDNS check cannot run') }
  $log = Join-Path $Root 'ci-mdns-check.txt'
  $out = Join-Path $env:RUNNER_TEMP 'uxplay-mdns-stdout.txt'
  $err = Join-Path $env:RUNNER_TEMP 'uxplay-mdns-stderr.txt'
  $argLine = '-n "Vox CI Room" -nh -p -nofreeze -vrtp "config-interval=1 ! udpsink host=127.0.0.1 port=5000"'
  $p = Start-Process -FilePath $uxplay -ArgumentList $argLine -RedirectStandardOutput $out -RedirectStandardError $err -NoNewWindow -PassThru
  $started = Get-Date
  Start-Sleep -Seconds 6
  $check = & $python -I $mdnsCheck 'Vox CI Room' 2>&1 | ForEach-Object { "$_" }
  $code = $LASTEXITCODE
  # The responder prints its first "mdnsd: stats" lines 15 s after it starts.
  $wait = 18 - ((Get-Date) - $started).TotalSeconds
  if ($wait -gt 0) { Start-Sleep -Seconds ([math]::Ceiling($wait)) }
  $exited = $p.HasExited
  if (-not $exited) { Stop-Process -Id $p.Id -Force; Start-Sleep -Milliseconds 500 }
  $lines = @("---- vox/mdns-check.py 'Vox CI Room' (exit $code)") + $check + @('', "---- uxplay $argLine") + @(Get-Content $out) + @('---- stderr ----') + @(Get-Content $err)
  Set-Content -Path $log -Value $lines
  $lines | Write-Host
  $problems = @()
  if ($exited) { $problems += "uxplay exited by itself during the mDNS check (exit $($p.ExitCode))" }
  if ($code -ne 0) { $problems += "vox/mdns-check.py failed (exit $code); see ci-mdns-check.txt" }
  # Builds that carry the 2026-12-16 responder: IPv4 multicast goes out of the interface's own
  # socket (bound to its address, port 5353), and the stats line counts it as sent and ok.
  $text = (Get-Content $out -Raw)
  if ($text -match 'mdnsd: IPv4 multicast on ') {
    if ($text -notmatch 'mdnsd: IPv4 multicast on ".*" goes out from \S+:5353 \(bound socket\)') {
      $problems += 'the responder did not open a bound IPv4 multicast socket (no "goes out from ...:5353 (bound socket)" line)'
    }
    $m = [regex]::Match($text, 'mdnsd: stats IPv4: multicast sent (\d+), ok (\d+), failed (\d+);[^\r\n]*\(bound socket\)')
    if (-not $m.Success) { $problems += 'no "mdnsd: stats IPv4" line with multicast via a bound socket' }
    elseif ([int]$m.Groups[2].Value -lt 1) { $problems += "no IPv4 multicast was sent ok: $($m.Value)" }
  }
  return $problems
}

# Front door modes (-vox-announce, -vox-worker). A pull request builds its own head, which has
# them; a ref built by hand may be older than they are.
function Invoke-DoorTest {
  $help = (& $uxplay -h 2>&1 | ForEach-Object { "$_" }) -join "`n"
  if ($env:GITHUB_EVENT_NAME -ne 'pull_request' -and $help -notmatch '-vox-announce') {
    Write-Host '== front door test: skipped, this build has no -vox-announce'
    return @()
  }
  Write-Host '== front door test: vox/door-test.py'
  if (-not $python) { return @('python is not on this runner, so the front door test cannot run') }
  $log = Join-Path $Root 'ci-door-test.txt'
  $out = & $python -I -u $doorTest $uxplay 2>&1 | ForEach-Object { "$_" }
  $code = $LASTEXITCODE
  Set-Content -Path $log -Value $out
  $out | Write-Host
  if ($code -ne 0) { return @("vox/door-test.py failed (exit $code); see ci-door-test.txt") }
  return @()
}

if ($runUxplay) {
  $all = @()
  $all += Invoke-UxPlayRun 'd3d11' '-n VoxCI -nh -p -nofreeze -vs d3d11videosink -fs'
  $all += Invoke-UxPlayRun 'vrtp' '-n VoxCI -nh -p -nofreeze -vrtp "config-interval=1 ! udpsink host=127.0.0.1 port=5000"'
  if ($Mdns -eq 'internal') { $all += Invoke-MdnsCheck }
  if ($Mdns -eq 'internal') { $all += Invoke-DoorTest }
  if ($all.Count -gt 0) { Write-Error ("uxplay startup failed:`n" + ($all -join "`n")) }
}
'smoke test passed' | Write-Host
