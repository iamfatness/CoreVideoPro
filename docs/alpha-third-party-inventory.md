# Alpha third-party packaging inputs

> Historical planning or validation context. Scope and status reflect the original build. Use [release history](../CHANGELOG.md) for shipped changes and [the backlog](BACKLOG.md) for work order.

Audit date: 2026-09-07. This is an engineering inventory, not a determination that
all redistribution obligations are satisfied. Reconcile it against the final
package's actual file hashes and resolved dependency versions before shipping.
The files under `alpha-third-party-inputs/` preserve inspected upstream texts and
local FFmpeg version/build configuration; they are inputs to the package notices.

## Alpha download strategy

The public alpha ZIP must omit the unproven local FFmpeg binaries. The first-launch
helper `scripts/alpha/Install-MediaRuntime.ps1` instead downloads this pinned
[upstream LGPL shared x64 archive](https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-05-31-13-22/ffmpeg-N-124714-g49a77d37be-win64-lgpl-shared.zip):

- Size: 88,569,449 bytes.
- SHA-256: `56f4a1d367e9537f63849e5cf9103824f6d87f4fc39a6a22b717b4df186da054`.
- Revision: `49a77d37be`; this is distinct from the earlier local May 19 runtime.
- Downloaded archive hash was verified against the upstream release asset digest.
- Required ABI files confirmed in the archive: `avcodec-62.dll`, `avformat-62.dll`,
  `avutil-60.dll`, `swscale-9.dll`, `swresample-6.dll`.

Only root `bin/*.dll`, `bin/ffmpeg.exe`, and root license/notice/readme material are
eligible for installation. The archive's LICENSE is installed under
`notices/ffmpeg/`, together with download provenance written after installation.
No system PATH, registry, account, or installed application is changed. Runtime
compatibility still requires testing; ABI matching alone is not a feature or
performance acceptance result. The earlier local-source investigation below is
retained as provenance history, not as the source of the alpha's downloaded DLLs.

| Component | Observed version/input | Packaging action |
| --- | --- | --- |
| FFmpeg shared Windows runtime | `N-124549-g1572784128-20260519`; `avcodec-62`, `avformat-62`, `avutil-60`, `avdevice-62`, `avfilter-11`, `swresample-6`, `swscale-9` | Include inspected LGPLv3 text, version/build configuration, and verified corresponding source/build/dependency information. See unresolved provenance below. |
| Zoom Meeting SDK | Local packaging record says Windows x64 `7.0.5.39292`; verify final SDK binary versions | Retain the SDK runtime's `directui_license.txt`, `duilib_license.txt`, and `nanosvg_LICENSE.txt`. These component texts do not replace the SDK distribution terms or prove permission to redistribute the full SDK. |
| .NET runtime | Final self-contained publication uses `9.0.17` | Include its `LICENSE.TXT` and `THIRD-PARTY-NOTICES.TXT`; the packager captured the actual `9.0.17` notices. |
| Windows App SDK runtime / WinUI | NuGet `2.4.0` / `2.3.6` | Captured each package's current `license.txt` and `NOTICE.txt`; published self-contained runtime uses this pair. |
| Windows App SDK Foundation / Base / InteractiveExperiences | `2.3.9` / `2.0.4` / `2.1.6` | Captured package licenses and available notices; InteractiveExperiences is explicitly pinned to the runtime's expected version. |
| CommunityToolkit.Mvvm | NuGet `8.4.0` | Include `License.md` and `ThirdPartyNotices.txt`. |
| CEF (Chromium Embedded Framework) / Chromium | CEF Standard Distribution Windows x64 `158.0.7+g8900448+chromium-158.0.8127.108` (archive SHA-256 `8053a019ecee15f7c0bb45bdd5d9a9b2176409fec18b47ce5679181f0ef92e53`, pinned in `native/cmake/CoreVideoCef.cmake`); the browser host's runtime: `libcef.dll` (ANGLE built in from 158), `chrome_elf.dll`, SwiftShader, DirectX compiler, `*.pak`, `icudtl.dat`, `v8_context_snapshot.bin`, `locales/en-US.pak`, and CEF's `bootstrapc.exe` shipped as `corevideo-browser-host.exe` | Ship CEF's `LICENSE.txt` (BSD-3-Clause) as `cef-LICENSE.txt` and the distribution's generated `CREDITS.html` (Chromium and every bundled third-party licence) as `chromium-credits.html`, both copied verbatim from the pinned archive. Distribution files are unmodified. Updates follow `docs/reference/cef-updates.md`. |
| WebView2 SDK (Windows App SDK dependency) | `1.0.3719.77`: `Microsoft.Web.WebView2.Core.dll`, `Microsoft.Web.WebView2.Core.Projection.dll`, `WebView2Loader.dll`, brought in by `Microsoft.WindowsAppSDK.WinUI` 2.3.6 (WinUI's WebView2 control) | Captured official NuGet LICENSE and NOTICE (`webview2-LICENSE.txt`, `webview2-NOTICE.txt`). CVP never creates a WebView2: browser sources render in the CEF host since OGraf lane 1 (#1571), and the vendored SDK the old host linked (`third_party/webview2`) is gone. The Zoom SDK's own `WebView2Loader.dll` and `zWebview2Agent.exe` (under `zoom-runtime/`) are Zoom's, covered by the SDK terms. |
| Vortice.Windows / Mathematics | Direct3D11, DirectX, DXGI `3.6.2`; Mathematics `1.9.2` | Captured MIT texts at the package nuspec's source revisions `cd916a03f206165bec67982ed501e88820d4182b` / `f712049b1c3cd1671240af6a8ae22a635c4c34dd`. |
| SharpGen.Runtime / COM | `2.2.0-beta` | Captured MIT text at nuspec revision `a22348d2e1ff76dfbdc51d68800ed31e991d8b32`. The beta version label does not change the included MIT declaration. |
| Windows SDK .NET projection / WinRT.Runtime | Runtime pack `10.0.19041.57`; CsWinRT `2.2.0.48161` | Captured Windows SDK license RTF from package license URL `https://aka.ms/WinSDKLicenseURL`, and CsWinRT MIT text at the binary's source revision `8649ee3eeb2445ca2a36d80d878ef60b96a6c65d`. |
| System.Security.Cryptography.ProtectedData | `9.0.0` | Captured package LICENSE and THIRD-PARTY-NOTICES. |
| Microsoft Visual C++ x64 CRT | Installed VS 18 redistributable `14.51.36231`, `Microsoft.VC145.CRT` | Package the ten DLLs from the designated `VC/Redist/MSVC/14.51.36231/x64/Microsoft.VC145.CRT` directory, never copies from System32. Captured installed `Redist.txt` and its official `https://aka.ms/vs/18/redistribution` destination; these are redistribution-list inputs, not a replacement for the applicable Visual Studio license terms. |
| Bundled fonts | Space Grotesk and IBM Plex Mono | Captured `SpaceGrotesk-OFL.txt` and `IBMPlexMono-OFL.txt` from the Google Fonts upstream repository; include them with the final Assets folder and retain attribution. |

Font notice sources: [Space Grotesk OFL](https://github.com/google/fonts/blob/main/ofl/spacegrotesk/OFL.txt)
and [IBM Plex Mono OFL](https://github.com/google/fonts/blob/main/ofl/ibmplexmono/OFL.txt), retrieved 2026-09-07.

The final `publish-stable/CoreVideoPro.WinUI.deps.json` and resolved assets were
checked against these managed/runtime versions. Captured Windows App SDK texts
now use the adopted stable components, with no engineering-preview text retained.
This dependency inventory does not replace Zoom SDK distribution terms or claim
that the unrelated vendor SDK's complete third-party dependency tree was audited.

## FFmpeg provenance

The local build reports shared libraries, `--enable-version3`, and disabled x264
and x265. Its complete configuration is captured beside this document. The
FFmpeg revision resolves to the project's own
[commit 1572784128](https://github.com/FFmpeg/FFmpeg/commit/1572784128).
This identifies FFmpeg source, **not** the full corresponding source for all
enabled external libraries, patches, or the binary build recipe.

The configuration resembles [BtbN's build system](https://github.com/BtbN/FFmpeg-Builds),
but no original archive URL, checksum manifest, or exact build-system revision was
recovered locally. Do not substitute a guessed nightly download link as verified
provenance. Obtain the original matching binary/source bundle or rebuild from a
pinned, recorded toolchain and dependency set. The FFmpeg project provides its
[distribution checklist](https://ffmpeg.org/legal.html); use the applicable license
texts and actual build contents when completing the notices/source package.

Follow-up provenance checks: the repository Actions variable
`COREVIDEO_FFMPEG_URL` was absent, the local Downloads folder had no FFmpeg archive,
and the installed executable had no retained download-origin stream. The complete
BtbN release listing retained May 31, not May 19. The last build-system commit
before May 19 at 13:00 UTC is
[`7b5dc8c88b43af71a7284f7f8919d1e6b004ebc1`](https://github.com/BtbN/FFmpeg-Builds/commit/7b5dc8c88b43af71a7284f7f8919d1e6b004ebc1);
this is a candidate recipe for investigation, not proof it produced the local DLLs.
The retained May 31 binary is revision `49a77d37be`, which does not match the local
revision. Its release assets did not include a separately named source bundle.

## OAuth eligibility and package hygiene

The production manifest configures `https://corevideo.iamfatness.us/oauth/start`,
its `/oauth/callback`, and `corevideo://oauth/callback`. Source code uses the broker
for authorization and SDK JWT retrieval. A public URL and public client ID do not
prove Zoom Marketplace publication or eligibility of unrelated friend accounts.
No account-side publication or tester allowlist information was available in the
inspected repository. The release owner must confirm eligibility; no account
changes or user sign-in were performed for this audit.

Build the distributable from a clean, explicit file manifest. Exclude Recordings,
logs, personal preferences, OAuth stores, PDBs, support bundles, test/fake engines,
and local staging diagnostics. Never copy `%LOCALAPPDATA%\CoreVideoPro` into it.
The earlier offline candidate contained recordings and a fake Zoom engine and
must not be used as an unrestricted directory-copy source. Include the tester
guide, notices, version, SHA-256 inventory, and known limitations in the clean ZIP.

## Bundled Node runtime (Daktronics scoreboard adapter)

Packaging includes the official Node.js v24.13.0 Windows x64 executable
(`node/node.exe`) only to run the bundled Daktronics scoreboard adapter,
`daktronics-scoreboard.mjs` (see `docs/reference/sports-scoreboard.md`). The OHG show
engine host that Node used to serve was retired (#1424); a package that contains
`show-engine/` fails archive validation. `scripts/alpha/node-runtime.json` pins the
upstream binary SHA-256 from https://nodejs.org/dist/v24.13.0/SHASUMS256.txt.
The bundled `notices/node-v24.13.0-LICENSE.txt` comes from
https://github.com/nodejs/node/blob/v24.13.0/LICENSE and includes Node's third-party
notices. The runtime manifest, `corevideo-node-runtime.json`, records the public
upstream URL, version, and hash, and names `daktronics-scoreboard.mjs` as its entry;
it does not disclose the build machine's executable path. No npm dependencies,
test fixtures, source maps, recordings, or local FFmpeg binaries are added by this
staging step.

## CVP Remote video: WHIP/WebRTC publisher (pinned source dependencies, 2026-12-19)

`native/cmake/CoreVideoWebRtc.cmake` fetches these by exact revision and verifies each
archive's SHA-256 before building them as static libraries into the media core
(`COREVIDEO_WITH_WEBRTC`; see `docs/reference/remote-video-whip.md`). None of their files
is modified. Owner approval (2026-12-19) covers libdatachannel with its bundled
submodules, libopus and Mbed TLS 3.6.x. Nothing outside these pinned archives is used.

| Component | Revision / archive SHA-256 | Licence | Packaging action |
| --- | --- | --- | --- |
| libdatachannel | tag `v0.24.9` (tag object `1ee5046a9fce3b15ae0e694413e53c648571b54a`), `8ac109b6b490942d9b4852885f6269fd4718332069acf8b5c0339d935fa7f0fe` | MPL-2.0 (file-level copyleft) | Ship its `LICENSE` and a source offer/link for the exact files. Files stay unmodified; any change must be published under MPL-2.0. CoreVideo's own RTP handlers live in `native/src/modules/` and are not MPL files. |
| libjuice (libdatachannel submodule) | `9924b454794e00237192c799b7d07d9c7b00af2e`, `fae77ffe265e7d0634d70b19fe4d1b19de7268a2f89b48691a49768095f00338` | MPL-2.0 | As libdatachannel. |
| libsrtp (submodule) | `24b3bf8f19b6f5ab4cd2bcceb4f4064efca86fd5`, `063478e368d7cd13d04a908d152a46f90bfa728c4b324be6d413b0b92728207c` | BSD-3-Clause (Cisco) | Ship its `LICENSE`. Built with its own crypto (no crypto engine). |
| usrsctp (submodule) | `6a768c4618ca2442cfda21064075f84ff94c1863`, `ffa7076ee8b93d10a7048af9a45be38bf45f3b05cecfa4334c087120898be1ed` | BSD-3-Clause | Ship its `LICENSE.md`. Linked because libdatachannel requires it. Unused at run time: the publisher opens no data channel. |
| plog (submodule, header-only logging) | `94899e0b926ac1b0f4750bfbd495167b4a6ae9ef`, `92a08bce559b5f28aa88d3fd9071567414b9f43a83fe2a05a6dd14f1da536072` | MIT | Ship its `LICENSE`. Libdatachannel logging goes to the core log through a callback, never to stdout. |
| libopus | tag `v1.5.2`, `9480e329e989f70d69886ded470c7f8cfe6c0667cc4196d4837ac9e668fb7404` | BSD-3-Clause (Xiph.Org et al.) | Ship `COPYING`. Opus patent licences are royalty-free (see the Opus project's licence page). |
| Mbed TLS (DTLS backend for libdatachannel) | release `mbedtls-3.6.8` (3.6 LTS), `mbedtls-3.6.8.tar.bz2` `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b` (matches the release's `mbedtls-3.6.8-sha256sum.txt` and GitHub's asset digest) | Apache-2.0 | Owner-approved 2026-12-19. Ship its `LICENSE`. Built static with CoreVideo's user config `native/cmake/mbedtls-cvp-user-config.h` (adds `MBEDTLS_SSL_DTLS_SRTP`); Mbed TLS files are unmodified. The release tarball is pinned, not a tag archive, because it carries the generated sources and the `framework` submodule. |

MediaMTX (`v1.22.1`, `mediamtx_v1.22.1_windows_amd64.zip`, SHA-256
`6e089bab90e6bc95ac1493665935c27c6f0c317df085785f14ed704c366b80a2`, checked against the
release's `checksums.sha256`) was used only as a LOCAL WHIP/WHEP ingest for measurement.
It lives outside the repository and is never committed, packaged or shipped.
