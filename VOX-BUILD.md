# Vox build of UxPlay for Windows

This fork (`voxaudiovisual/vox-uxplay`, public, GPLv3) builds `uxplay.exe` for Vox Cast, the
casting app on Vox Satellite boxes. Vox Cast is a separate program. It starts `uxplay.exe` as a
child process and reads its console output. Upstream is [FDH2/UxPlay](https://github.com/FDH2/UxPlay).
We carry no source changes; this fork adds only the build files listed below.

| File | Purpose |
|---|---|
| `.github/workflows/vox-windows.yml` | Windows CI build. Uploads an artifact zip. Never creates a release or a tag. |
| `vox/bundle-windows.sh` | Copies `uxplay.exe`, its DLLs and the plugin set into a folder that runs without MSYS2. |
| `vox/smoke-windows.ps1` | Tests that folder outside MSYS2 with a clean `PATH`. |
| `vox/dnssd.def` | Import definitions for Apple Bonjour's `dnssd.dll` (Bonjour builds only). |
| `VOX-BUILD.md` | This file. |

## Builds

A pull request that touches these files builds two variants:

| Name | Source | Service discovery | Box needs |
|---|---|---|---|
| `v1.73.7-bonjour` | tag `v1.73.7`, the latest upstream release | Apple Bonjour (`dns_sd`) | The Apple Bonjour service (`dnssd.dll`) |
| `1.74-dev-mdnsd` | upstream `master` at a pinned commit (UxPlay 1.74, not yet released) | UxPlay's own mDNS responder (`lib/mdnsd`) | Nothing extra |

To build any other tag, branch or commit, run the workflow by hand (Actions, `vox-windows`,
Run workflow) and pick `bonjour` or `internal`. `internal` needs UxPlay 1.74 or later.

The artifact is `vox-uxplay-<name>-win-x64.zip`. CI keeps it for 30 days.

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
   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
   ninja -C build
   ```
7. Bundle the build: `bash vox/bundle-windows.sh . dist/vox-uxplay-win-x64 <ref> internal`.
   Use `bonjour` in place of `internal` for a Bonjour build.
8. Test the bundle from PowerShell:
   `vox/smoke-windows.ps1 -Root dist/vox-uxplay-win-x64 -Mdns internal`.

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
  ci-startup-log.txt          uxplay's console output from an 8 s CI start (1.74 builds only)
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

## GPL notes

- **UxPlay is GPLv3.** This fork stays public, and every binary we ship names the exact commit it
  was built from (`SOURCE.txt`). The build scripts that make the binary are in this repository,
  so the "Corresponding Source" (GPLv3 section 1) is complete here.
- **Process boundary.** Vox Cast is a separate, proprietary program. It starts `uxplay.exe` as its
  own process and talks to it only through command-line arguments, console output and local UDP
  (the `-vrtp` video path). It does not link UxPlay or load it into its own process. The FSF
  treats programs that communicate this way as separate works, and shipping them in one zip as an
  "aggregate" (GPLv3 section 5). Keep it that way: no UxPlay code in Vox Cast, no Vox Cast code
  in UxPlay, and no shared library between them.
- **Changes.** If Vox ever patches UxPlay, the patch goes in this fork, in the open, with a dated
  note of what changed (GPLv3 section 5a).
- **Source offer.** Each Vox Cast release that ships this folder must also carry (or link, for as
  long as the release is offered) the source of what is in it (GPLv3 section 6d):
  - the commit of this fork named in `SOURCE.txt`;
  - the MSYS2 source archives for the package versions in `MANIFEST.txt`, from
    https://repo.msys2.org/mingw/sources/. The LGPL GStreamer libraries and FFmpeg need these.
  Plan to mirror those archives beside the Vox Cast release, because MSYS2 does not keep old
  versions forever. Whether Vox mirrors them or makes a written offer is a Vox decision. Until
  it is made, nothing from this CI may ship to a box.
- **No warranty.** UxPlay comes with no warranty (GPLv3 sections 15 and 16). The licenses in
  `licenses/` travel with every copy.
- **Apple Bonjour.** Vox does not ship `dnssd.dll` or the Bonjour installer. A Bonjour build needs
  the box owner to install the Apple Bonjour service under Apple's own terms. That is one reason
  to prefer a 1.74 build.
- **Smart App Control** blocks unsigned executables on boxes where it is on. These builds are
  unsigned.
