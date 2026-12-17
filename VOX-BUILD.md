# Vox build of UxPlay for Windows

This fork (`voxaudiovisual/vox-uxplay`, public, GPLv3) builds `uxplay.exe` for Vox Cast, the
casting app on Vox Satellite boxes. Vox Cast is a separate program. It starts `uxplay.exe` as a
child process and reads its console output. Upstream is [FDH2/UxPlay](https://github.com/FDH2/UxPlay).
This fork adds the build files listed below and one source change, in UxPlay's own mDNS responder
(see "Source changes").

| File | Purpose |
|---|---|
| `.github/workflows/vox-windows.yml` | Windows CI build. Uploads an artifact zip. Never creates a release or a tag. |
| `vox/bundle-windows.sh` | Copies `uxplay.exe`, its DLLs and the plugin set into a folder that runs without MSYS2. |
| `vox/smoke-windows.ps1` | Tests that folder outside MSYS2 with a clean `PATH`. |
| `vox/source-zip.sh` | Builds the corresponding source zip for that folder. |
| `vox/msys2-lib.sh` | Shared helpers: package base and version, and source archive download and license extraction. |
| `vox/dnssd.def` | Import definitions for Apple Bonjour's `dnssd.dll` (Bonjour builds only). |
| `vox/mdns-check.py` | Asks a running uxplay for its services the way iOS does and checks the answers (internal builds). |
| `VOX-BUILD.md` | This file. |

## Builds

A pull request that touches these files builds two variants:

| Name | Source | Service discovery | Box needs |
|---|---|---|---|
| `v1.73.7-bonjour` | tag `v1.73.7`, the latest upstream release | Apple Bonjour (`dns_sd`) | The Apple Bonjour service (`dnssd.dll`) |
| `vox-mdnsd` | the pull request's head: upstream `master` at a pinned commit (UxPlay 1.74, not yet released) plus the Vox `lib/mdnsd` changes | UxPlay's own mDNS responder (`lib/mdnsd`) | Nothing extra |

To build any other tag, branch or commit, run the workflow by hand (Actions, `vox-windows`,
Run workflow) and pick `bonjour` or `internal`. `internal` needs UxPlay 1.74 or later.

Each build uploads two artifacts, and CI keeps both for 30 days:
- `vox-uxplay-<name>-win-x64`: the binary zip.
- `vox-uxplay-<name>-source`: its corresponding source zip (see "GPL notes").

The two always ship together.

### Why Bonjour builds compile without the Bonjour SDK

UxPlay 1.73 needs `dns_sd.h` and `dnssd.lib`. CI takes `dns_sd.h` from Apple's open-source
[mDNSResponder](https://github.com/apple-oss-distributions/mDNSResponder) (3-clause BSD; the
commit and SHA-256 are pinned in the workflow). It then makes the import library with
`dlltool -d vox/dnssd.def`. At runtime, `uxplay.exe` loads `dnssd.dll`, which only the Apple
Bonjour service installs. Vox does not ship that DLL. A 1.74 build needs neither.

## Build by hand (MSYS2 UCRT64)

These are the steps from UxPlay's README, "Building UxPlay on Microsoft Windows", with the
packages CI uses.

1. Install MSYS2 from https://www.msys2.org and open the **UCRT64** terminal.
2. Update with `pacman -Syu`. Reopen the terminal if it asks you to.
3. Install the build and runtime packages:
   ```
   pacman -S git zip mingw-w64-ucrt-x86_64-{cmake,gcc,ninja,pkgconf,openssl,libplist} \
     mingw-w64-ucrt-x86_64-{gstreamer,gst-plugins-base,gst-plugins-good,gst-plugins-bad,gst-libav}
   ```
4. Check out the source:
   ```
   git clone https://github.com/voxaudiovisual/vox-uxplay && cd vox-uxplay && git checkout <ref>
   ```
5. For a Bonjour build, install the Bonjour SDK for Windows (see UxPlay's README), or make the
   header and import library as the workflow's Bonjour step does. Then set `BONJOUR_SDK_HOME`.
6. Configure and build. Add `-DUSE_DNS_SD=1` for a 1.74 Bonjour build.
   ```
   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DNO_MARCH_NATIVE=ON \
     "-DCMAKE_C_FLAGS=-march=x86-64-v2 -mtune=generic" "-DCMAKE_CXX_FLAGS=-march=x86-64-v2 -mtune=generic"
   ninja -C build
   bash vox/check-cpu-baseline.sh build/uxplay.exe
   ```
   Always pass `-DNO_MARCH_NATIVE=ON`. Without it UxPlay builds with `-march=native`, for the CPU
   of the machine that compiles it, and the binary can crash on another box.
7. Bundle the build: `bash vox/bundle-windows.sh . dist/vox-uxplay-win-x64 <ref> internal`.
   Use `bonjour` in place of `internal` for a Bonjour build.
8. Test the bundle from PowerShell:
   `vox/smoke-windows.ps1 -Root dist/vox-uxplay-win-x64 -Mdns internal`.
9. Make the source zip:
   `bash vox/source-zip.sh . . dist/vox-uxplay-win-x64 dist/vox-uxplay-win-x64-source.zip`.

## What CI checks

- **Licenses.** Every shipped package gets its license texts in `licenses/<package>/`.
  `bundle-windows.sh` first looks under `share/licenses/`. It tries the package name and its
  pkgbase, each with and without the MinGW prefix. pacman's `-Qi` doesn't print the pkgbase, so
  the script reads `%BASE%` from pacman's local database.

  Many MSYS2 packages under a standard license (GPL, LGPL, MIT, BSD) install no license folder.
  For each of those, the script takes the upstream license files (`COPYING*`, `LICENSE*`,
  `COPYRIGHT*`) from the package's MSYS2 source archive and writes `FROM-SOURCE-ARCHIVE.txt`
  beside them, naming that archive.

  The bundle fails, and names each package it missed, in two cases:
  - A shipped file has no owning MSYS2 package.
  - A shipped package has no license found either way.
- **Source.** `source-zip.sh` fails if any package's source archive is missing from the MSYS2
  mirror.
- **The real pipelines.** `smoke-windows.ps1` runs outside MSYS2 with a clean `PATH`:
  - It starts `uxplay.exe` twice, for 8 s each, with Vox Cast's own arguments:
    - path D: `-n VoxCI -nh -p -nofreeze -vs d3d11videosink -fs`
    - path C: `-n VoxCI -nh -p -nofreeze -vrtp "config-interval=1 ! udpsink host=127.0.0.1 port=5000"`
  - uxplay builds its pipelines at startup, so these runs prove the bundled plugins can build
    them.
  - Either run fails the build if uxplay exits by itself, if `Initialized server socket(s)`
    never appears, or on `gst_parse_launch failed`, `no element` or any `*** ERROR:` line.
  - A Bonjour build can't load `uxplay.exe` on the runner, which has no `dnssd.dll`. For that
    build, only `gst-inspect` checks the plugins.
- **CPU baseline.** The build targets `x86-64-v2` with `-DNO_MARCH_NATIVE=ON`.
  `vox/check-cpu-baseline.sh` then disassembles `uxplay.exe` (and any DLL the build makes) and
  fails on any AVX, AVX2 or AVX-512 instruction, and on the non-AVX x86-64-v3 extras (andn, bextr,
  blsi, blsmsk, blsr, bzhi, mulx, pdep, pext, rorx, sarx, shlx, shrx, lzcnt, tzcnt, movbe, adcx, adox). The runner's CPU has those features, so the smoke
  test alone can't catch them. `vox-1.74-dev-13c7b87-1` was built with `-march=native` on a runner
  with AVX-512. On SAT-0003, which has no AVX-512, it crash-looped with 0xC000001D
  (STATUS_ILLEGAL_INSTRUCTION) before mDNS started. The bundled MSYS2 DLLs aren't checked: FFmpeg
  and the others pick their AVX code at run time. `vox/sde-check.ps1` covers them: it runs the
  bundled `uxplay.exe -h` and `gst-inspect-1.0` (which loads the plugins) under Intel SDE emulating
  a Nehalem CPU (`sde -nhm`), and fails on any illegal or unsupported instruction.
- **lib/mdnsd unit tests (internal builds).** `lib/mdnsd/test/mdnsd_test.c` checks the on-link rule
  for unicast replies (including a legacy query through the real handler over loopback), the
  adapter rules and `UXPLAY_MDNS_IF`, the per-record multicast rate limit, IPv4 multicast through
  the interface's own bound socket, the send counters and `mdnsd: stats` line, the records each
  question gets on each family (both address records and the NSECs), the NSEC encoding, and a full
  SRV and TXT reply through the query handler.
- **Service discovery (internal builds).** With uxplay running, `vox/mdns-check.py` asks for it on
  the runner's own adapter and fails the build unless:
  - a multicast browse from port 5353 gets a multicast answer: the PTR, with SRV, TXT and the A
    record in the additional section, and the SRV target is the runner's own host name;
  - a legacy query (from another port) gets a unicast answer with the same ID, the question
    echoed, TTLs of 10 or less and no cache-flush bit;
  - a browse that lists the PTR as a known answer gets no PTR back;
  - an AAAA question for the host gets an AAAA record or an NSEC;
  - the IPv4 browse answer carries the host's NSEC (listing A), an AAAA record whenever that NSEC
    lists AAAA, and the AirPlay instance's NSEC listing exactly SRV and TXT; the AAAA answer also
    carries the A record and the host's NSEC.
  The log is `ci-mdns-check.txt` in the zip.

## What the zip holds

```
vox-uxplay-<name>-win-x64/
  bin/uxplay.exe              the AirPlay receiver
  bin/gst-inspect-1.0.exe     GStreamer's inspector, for diagnostics on the box
  bin/*.dll                   every DLL these, the scanner and the plugins load (found with ldd)
  lib/gstreamer-1.0/*.dll     the plugin set below
  libexec/gstreamer-1.0/gst-plugin-scanner.exe
  licenses/<package>/         license texts of every MSYS2 package shipped
  LICENSE.UxPlay.txt          UxPlay's license (GPLv3)
  SOURCE.txt                  the exact commit built and where the source is
  MANIFEST.txt                every shipped file with its MSYS2 package and version
  PLUGINS.txt                 the plugin list with the elements used from each
  ci-startup-d3d11.txt        uxplay's console output from the 8 s path D start in CI (1.74 builds only)
  ci-startup-vrtp.txt         the same for the path C (-vrtp) start
  ci-mdns-check.txt           vox/mdns-check.py's answers and uxplay's output (internal builds only)
```

GStreamer finds its plugins and scanner relative to `bin/libgstreamer-1.0-0.dll`, so keep the
folder layout as it is. Vox Cast runs `bin/uxplay.exe` from this folder.

### The minimal plugin set

These are the elements UxPlay builds into its pipelines (`renderers/video_renderer.c`,
`renderers/audio_renderer.c`) and the Windows sinks its README recommends.

| Plugin DLL | Package | Elements used |
|---|---|---|
| `libgstcoreelements` | gstreamer | `queue`, `capsfilter`, `fakesink` |
| `libgstapp` | gst-plugins-base | `appsrc` |
| `libgsttypefindfunctions` | gst-plugins-base | type finders for `decodebin` |
| `libgstplayback` | gst-plugins-base | `decodebin` |
| `libgstvideoconvertscale` | gst-plugins-base | `videoconvert`, `videoscale` |
| `libgstaudioconvert` | gst-plugins-base | `audioconvert` |
| `libgstaudioresample` | gst-plugins-base | `audioresample` |
| `libgstvolume` | gst-plugins-base | `volume` |
| `libgstpango` | gst-plugins-base | `textoverlay` (audio cover art only) |
| `libgstvideofilter` | gst-plugins-good | `videoflip` |
| `libgstautodetect` | gst-plugins-good | `autovideosink`, `autoaudiosink` |
| `libgstlevel` | gst-plugins-good | `level` |
| `libgstdirectsound` | gst-plugins-good | `directsoundsink` |
| `libgstrtp` | gst-plugins-good | `rtph264pay`, `rtph265pay`, `rtpL16pay` (the `-vrtp` and `-artp` paths) |
| `libgstudp` | gst-plugins-good | `udpsink` |
| `libgstjpeg` | gst-plugins-good | `jpegdec` (audio cover art) |
| `libgstimagefreeze` | gst-plugins-good | `imagefreeze` (audio cover art) |
| `libgstvideoparsersbad` | gst-plugins-bad | `h264parse`, `h265parse` |
| `libgstd3d11` | gst-plugins-bad | `d3d11h264dec`, `d3d11h265dec` (hardware decode), `d3d11videosink` |
| `libgstd3d12` | gst-plugins-bad | `d3d12h264dec`, `d3d12h265dec`, `d3d12videosink` |
| `libgstwasapi`, `libgstwasapi2` | gst-plugins-bad | `wasapisink`, `wasapi2sink` |
| `libgstlibav` | gst-libav | `avdec_h264`, `avdec_h265` (software fallback), `avdec_aac`, `avdec_alac` (AirPlay audio) |

Not included: HLS (`-hls`, YouTube) needs the `playbin3` stack with HTTP sources and HLS demuxers.
`fpsdisplaysink` (`-FPSdata`) is also out. Add them to `PLUGINS` in `vox/bundle-windows.sh` and to
this table if Vox Cast ever uses them.

`libgstlibav` pulls in FFmpeg's DLLs and their codec libraries. They are most of the zip's size.
AirPlay audio (AAC-ELD and ALAC) has no other decoder in this set, so they stay.

## Source changes

**2026-12-15, `lib/mdnsd` (UxPlay's own mDNS responder).** On SAT-0003 an iPhone on the same
subnet never listed the receiver, while a Mac did. Queries sent to the live box showed why: it
answered a legacy query (from a port other than 5353) by unicast, but its multicast answers never
reached the network, and a unicast query to the box got nothing. Windows' own mDNS service on
the same box answered by multicast as normal. A Mac starts a browse with a QU question, so a
unicast answer is enough. An iPhone keeps its AirPlay browse running and then asks with QM questions, which
need the multicast answer. The responder also advertised `UxPlay.local` (it called
`gethostname()` before `WSAStartup`), a name every such receiver shares, and had no IPv6 on
Windows. The changed responder:

- joins the mDNS groups (IPv4 and IPv6) on every usable interface and sends multicast out of each
  one explicitly, with its own A or AAAA record;
- learns the interface a query came in on (`IP_PKTINFO`, `WSARecvMsg` on Windows);
- answers QU questions by unicast (and by multicast when it has not multicast the records for a
  quarter of their TTL), answers queries sent straight to it by unicast, and answers legacy
  queries per RFC 6762 section 6.7 (same ID, question echoed, TTL 10 or less, no cache-flush bit);
- adds SRV, TXT and the address record as additional records to a PTR answer, NSEC for records it
  lacks, honours known answers, and multicasts each record at most once a second;
- announces three times at start, again when the interfaces change (checked every 30 s), and every
  20 minutes;
- uses the machine's host name (`VOX-SAT-0003.local`), or `UxPlay-<device id>.local` if that fails;
- keeps a service instance name with a dot in it as one label;
- logs its interfaces and any failed send as `mdnsd: ...` lines on stdout.

Unicast replies (legacy, QU and direct queries) go only to a sender on the link the query came in
on: the interface's IPv4 subnet, or IPv6 link-local with that interface's scope (RFC 6762 section
11). An off-link QU question gets the rate-limited multicast answer instead; an off-link legacy or
direct query gets nothing.

Interfaces: it uses those that are up, have multicast and a default gateway, and are not loopback,
a tunnel, a host-side virtual switch (Hyper-V, WSL, VirtualBox, VMware) or a VPN adapter
(TAP-Windows, ZeroTier, Wintun, WireGuard, Tailscale, AnyConnect). `UXPLAY_MDNS_IF` (environment,
comma-separated interface names or IPv4 addresses) limits it to the interfaces it names, and lets
a named interface with no gateway in. On macOS and the BSDs the gateway rule is not applied. It
does not probe for name conflicts (RFC 6762 section 8.1).

**2026-12-16, `lib/mdnsd`: IPv4 multicast from its own socket, per-record rate limit, send
counters.** Measured from a Mac on SAT-0003's LAN: 0 of about 140 IPv4 queries got a multicast
answer from the responder, while Windows' own mDNS service on the same box multicast over IPv4
10 of 10 times, and the responder logged no send error. Its IPv6 multicast arrived. Apple's
mDNSResponder keeps a unicast answer only within 2 s of its own QU query for that record, so the
unicast copy sent to QM queriers (2026-12-15) does not help iPhones or Macs: their retries and
cache refreshes are QM. The responder now:

- sends IPv4 multicast out of a socket per interface, bound to that interface's address and port
  5353, with `IP_MULTICAST_IF` set once to that address (TTL 255, loopback on). If the bind fails
  it logs `mdnsd: IPv4 multicast on "<name>" cannot use a bound socket: error N (...); it goes out
  the shared socket` and uses the shared socket as before. `UXPLAY_MDNS_V4_SEND=shared` forces the
  shared socket, for an A/B test on a box. Unicast sent to the interface's address and port 5353
  now lands on that socket (the more specific bind wins), and the responder answers it there. On
  Windows this also takes such unicast away from Windows' own mDNS service. IPv6 is unchanged;
- logs which way each interface's IPv4 multicast goes: `mdnsd: IPv4 multicast on "<name>" goes
  out from <address>:5353 (bound socket)`;
- keeps the one-second multicast limit, and the QU "quarter of the TTL" check, per record (RFC 6762
  section 6), not per service: an answer for one record no longer holds back another record asked
  for in the same second;
- counts its sends per family and prints them 15 s after start, then each minute something was sent:
  `mdnsd: stats IPv4: multicast sent N, ok N, failed N; unicast sent N, ok N, failed N; multicast
  via "<name>" from <address> (bound socket); last error none`. "ok" means the socket took the
  packet, not that it reached the network. A failed send reads `last error 10065 (<Windows text>)
  on multicast via "<name>"`. Every `mdnsd:` line is now one line: the CR LF that Windows error
  strings end with is dropped.

**2026-12-17, `lib/mdnsd`: both address families and NSEC in every answer.** With 0.1.13 the
IPv4 multicast answers reached the network (3 of 3 from the Mini, 3 to 5 ms), but an iPhone or Mac
on Wi-Fi still took about 6 s from tap to connect on SAT-0003, against about 2 s for the MAXHUB beside
it. The box itself is fast after the TCP connect (about 1 s), so the time goes before it. The answers
differ: the MAXHUB answers every query, over IPv4 and over IPv6, with PTR, SRV, TXT, A, AAAA and NSEC.
The responder sent the A record only over IPv4, the AAAA only over IPv6, and an NSEC only to a question
for a type it does not have. The responder now:

- adds both the A and the AAAA record of the interface to every answer about a service instance
  (PTR, SRV, TXT) or the host, whichever family the answer goes out on;
- adds the host's NSEC (RFC 6762 section 6.1, listing A and AAAA, or only the family it has) to every
  such answer, and the instance's NSEC (listing SRV and TXT) to every answer about an instance;
- announces both address records on each family, with the NSECs in the additional section, and
  withdraws an instance's NSEC (TTL 0) with its PTR, SRV and TXT in a goodbye;
- writes additional records in the order SRV, TXT, A, AAAA, NSEC, so that a full packet drops the
  NSECs first.

The 2026-12-15 note that clients seeing both families "open two connections" had no evidence behind
it; the MAXHUB and the Roku on the same LAN send both and connect normally.

Windows' own mDNS service (Dnscache) also answers A and AAAA for the box's host name, with TTL 60.
In the 12/16 captures it gave the same single A and link-local AAAA as the responder, so the two
cache-flush answers agree and do not flush each other (RFC 6762 section 10.2). It would conflict
only if Dnscache ever listed an address the responder does not (for example a global IPv6 address;
the responder lists only the IPv4 address and the link-local IPv6 address of the interface). Its
answers never carry an NSEC, so the responder's host NSEC is the only one on the wire.

## GPL notes

- **UxPlay is GPLv3.** This fork stays public, and every binary we ship names the exact commit it
  was built from (`SOURCE.txt`). The build scripts that make the binary are in this repository.
- **Process boundary.** Vox Cast is a separate, proprietary program. It starts `uxplay.exe` as its
  own process and talks to it only through command-line arguments, console output and local UDP
  (the `-vrtp` video path). It does not link UxPlay or load it into its own process. The FSF
  treats programs that communicate this way as separate works, and shipping them in one zip as an
  "aggregate" (GPLv3 section 5). Keep it that way: no UxPlay code in Vox Cast, no Vox Cast code
  in UxPlay, and no shared library between them.
- **Changes.** If Vox ever patches UxPlay, the patch goes in this fork, in the open, with a dated
  note of what changed (GPLv3 section 5a).
- **Source ships with every binary (HAL ruling).** CI builds the corresponding source zip
  `vox-uxplay-<name>-win-x64-source.zip` in the same run as the binary (GPLv3 section 6a and
  LGPL). It holds:
  - `uxplay-<commit>.tar.gz`, a `git archive` of the exact UxPlay commit built;
  - `vox-build/`: the workflow, the `vox/` scripts, this file, and the Apple `dns_sd.h` for a
    Bonjour build;
  - `msys2/`: the MSYS2 source archive (`<pkgbase>-<version>.src.tar.zst` from
    https://repo.msys2.org/mingw/sources/) of every package in `MANIFEST.txt`, at the exact
    version shipped. The LGPL GStreamer libraries and FFmpeg are among them;
  - `SOURCES.txt`, which indexes each package with its version, file and SHA-256.

  `SOURCE.txt` in the binary zip names its source zip. A Vox Cast release that bundles the binary
  carries the source zip beside it. MSYS2 doesn't keep old versions forever, so the copy we ship
  is the one that counts.
- **No warranty.** UxPlay comes with no warranty (GPLv3 sections 15 and 16). The licenses in
  `licenses/` travel with every copy.
- **Apple Bonjour.** Vox does not ship `dnssd.dll` or the Bonjour installer. A Bonjour build needs
  the box owner to install the Apple Bonjour service under Apple's own terms. That is one reason
  to prefer a 1.74 build.
- **Smart App Control** blocks unsigned executables on boxes where it is on. These builds are
  unsigned.
