[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$Archive)
$ErrorActionPreference = 'Stop'
$nodePin = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'node-runtime.json') -Raw | ConvertFrom-Json
$path = (Resolve-Path -LiteralPath $Archive).Path
$archiveName = [IO.Path]::GetFileNameWithoutExtension($path)
if ($archiveName -notmatch '^CoreVideoPro-win-x64-((?:(alpha|beta)-[0-9]{4}-[0-9]{2}-[0-9]{2}-[a-z0-9]+|v[0-9]+\.[0-9]+\.[0-9]+))$') {
    throw 'Unexpected prerelease archive name.'
}
$releaseId = $Matches[1]
$channel = if ($releaseId.StartsWith('v')) { 'release' } else { $Matches[2].ToLowerInvariant() }
$channelTitle = (Get-Culture).TextInfo.ToTitleCase($channel)
$expected = ((Get-Content -LiteralPath ($path + '.sha256') -Raw).Trim() -split '\s+')[0]
if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $expected) { throw 'Package checksum mismatch.' }
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($path)
try {
    $prefix = "CoreVideoPro-$channelTitle/"
    $entries = @{}
    foreach ($entry in $zip.Entries) {
        if ($entry.FullName.Contains('\')) { throw "Archive entry uses backslash separators: $($entry.FullName)" }
        $name = $entry.FullName
        if (-not $name.StartsWith($prefix) -or $name -match '(^|/)\.\.(/|$)') { throw 'Unexpected archive path.' }
        if ($name.EndsWith('/')) { continue }
        $relative = $name.Substring($prefix.Length)
        # The OHG show engine was retired (#1424); Node ships only for the scoreboard adapter.
        if ($relative -match '(?i)^(show-engine/|corevideo-show-engine-runtime\.json$)') { throw "Retired show-engine payload: $relative" }
        if ($relative -in @('sdk.dll','corevideo-zoom-engine.exe')) { throw "Legacy root Zoom component is forbidden: $relative" }
        if ($relative -match '(?i)^zoom-runtime/windows/x64/bin/(?:.*/)?(?:msvcp[0-9].*|msvcr[0-9].*|vcruntime[0-9].*|concrt[0-9].*|vcomp[0-9].*|ucrtbase|api-ms-win-crt-.*)\.dll$') {
            throw "App-local CRT is forbidden inside the isolated Zoom SDK: $relative"
        }
        if ($entries.ContainsKey($relative)) { throw 'Duplicate archive entry.' }
        if ($relative -match '(?i)(^|/)(Recordings|Logs|CrashReports|SupportBundles|runtime-probe[^/]*)(/|$)|-fake\.exe$|-tests\.exe$|\.pdb$|\.dmp$|(^|/)(production-output-preferences|zoom-oauth)|(^|/)(ffmpeg|ffprobe|ffplay)\.exe$|(^|/)(av(codec|format|util|device|filter)|swscale|swresample|postproc)-[0-9]+\.dll$') { throw "Unexpected runtime/development data: $relative" }
        $entries[$relative] = $entry
    }
    foreach ($required in @('CoreVideoPro.WinUI.exe','coreclr.dll','hostfxr.dll','Microsoft.UI.Xaml.dll','Microsoft.WinUI.dll',
        'corevideo-native.exe','zoom-runtime/windows/x64/bin/corevideo-zoom-engine.exe','zoom-runtime/windows/x64/bin/sdk.dll','Assets/AppIcon.ico','README.md',
        'zoom-runtime/windows/x64/lib/sdk.lib','zoom-runtime/windows/x64/h/zoom_sdk.h',
        'zoom-runtime/windows/x64/h/meeting_service_interface.h','zoom-runtime/windows/x64/h/rawdata/zoom_rawdata_api.h',
        'zoom-runtime/windows/x64/h/rawdata/rawdata_renderer_interface.h','zoom-runtime/windows/x64/h/rawdata/rawdata_audio_helper_interface.h',
        'StartCoreVideo.cmd','Install-MediaRuntime.ps1','build-manifest.json',
        'corevideo-virtualcam.dll','corevideo-monitor-presenter.dll','Install-VirtualCamera.ps1','VirtualCameraRegistration.psm1','CameraUserSession.ps1',
        'Register-VirtualCamera.cmd','Unregister-VirtualCamera.cmd','Remove-OwnedShortcuts.ps1','Install-CrashDumps.ps1','Refresh-FrameServer.ps1',
        'Remove-PreviousInstallations.ps1','PreviousInstallations.psm1',
        'msvcp140.dll','msvcp140_atomic_wait.dll','vcruntime140.dll','vcruntime140_1.dll',
        'node/node.exe','daktronics-scoreboard.mjs',
        'corevideo-node-runtime.json',"notices/$($nodePin.license)",
        'corevideo-browser-host.exe','corevideo-browser-host.dll','corevideo-cef-runtime.json','notices/cef-LICENSE.txt','notices/chromium-credits.html')) {
        if (-not $entries.ContainsKey($required)) { throw "Missing package component: $required" }
    }
    if (-not @($entries.Keys | Where-Object { $_ -like '*.xbf' }).Count) { throw 'Compiled XAML is missing.' }
    $nodeStream = $entries['node/node.exe'].Open(); $nodeSha = [Security.Cryptography.SHA256]::Create()
    try { $nodeHash = [BitConverter]::ToString($nodeSha.ComputeHash($nodeStream)).Replace('-','').ToLowerInvariant() }
    finally { $nodeSha.Dispose(); $nodeStream.Dispose() }
    if ($nodeHash -ne $nodePin.sha256) { throw 'Node executable does not match the pinned upstream runtime.' }
    $nodeReader = [IO.StreamReader]::new($entries['corevideo-node-runtime.json'].Open())
    try { $runtime = $nodeReader.ReadToEnd() | ConvertFrom-Json } finally { $nodeReader.Dispose() }
    if ($runtime.nodeSource -ne $nodePin.url -or $runtime.nodeVersion -ne $nodePin.version -or
        $runtime.nodeSha256 -ne $nodePin.sha256 -or $runtime.entry -ne 'daktronics-scoreboard.mjs') {
        throw 'Invalid or private Node runtime provenance.'
    }
    if (-not @($entries.Keys | Where-Object { $_ -like 'Assets/Fonts/*.ttf' }).Count) { throw 'Bundled fonts are missing.' }
    # The browser host's CEF runtime (docs/reference/cef-updates.md): the pinned version, every file the
    # packager staged from the build's runtime directory, CEF's required components and en-US only.
    $cefPin = Get-Content -LiteralPath (Join-Path $PSScriptRoot '../../native/cmake/CoreVideoCef.cmake') -Raw
    $cefVersion = [regex]::Match($cefPin, 'set\(COREVIDEO_CEF_VERSION "([^"]+)"\)').Groups[1].Value
    if (-not $cefVersion) { throw 'Could not read the CEF pin from native/cmake/CoreVideoCef.cmake.' }
    $cefReader = [IO.StreamReader]::new($entries['corevideo-cef-runtime.json'].Open())
    try { $cef = $cefReader.ReadToEnd() | ConvertFrom-Json } finally { $cefReader.Dispose() }
    if ($cef.cefVersion -ne $cefVersion) { throw "Packaged CEF $($cef.cefVersion) is not the pinned $cefVersion." }
    $cefFiles = @($cef.files)
    foreach ($required in @('libcef.dll','chrome_elf.dll','icudtl.dat','v8_context_snapshot.bin','resources.pak','chrome_100_percent.pak','chrome_200_percent.pak',
        'd3dcompiler_47.dll','libEGL.dll','libGLESv2.dll','locales/en-US.pak')) {
        if ($required -notin $cefFiles) { throw "CEF runtime list lacks a required file: $required" }
    }
    foreach ($file in $cefFiles) {
        if (-not $entries.ContainsKey($file)) { throw "Missing CEF runtime file: $file" }
    }
    $locales = @($entries.Keys | Where-Object { $_ -like 'locales/*' })
    if ($locales.Count -ne 1 -or $locales[0] -ne 'locales/en-US.pak') { throw "CEF locales must be en-US only: $($locales -join ', ')" }
    # One browser engine for CVP: the browser host is CEF. The only WebView2 files are vendor runtime pieces
    # CVP never calls: the Windows App SDK WinUI dependency (WinUI's WebView2 control) with its notices, and
    # the Zoom SDK's own copies inside its isolated runtime. Anything else (a WebView2 host, loader or SDK)
    # fails (docs/alpha-third-party-inventory.md).
    $vendorWebView2 = @('Microsoft.Web.WebView2.Core.dll','Microsoft.Web.WebView2.Core.Projection.dll','WebView2Loader.dll',
        'notices/webview2-LICENSE.txt','notices/webview2-NOTICE.txt',
        'zoom-runtime/windows/x64/bin/WebView2Loader.dll','zoom-runtime/windows/x64/bin/zWebview2Agent.exe')
    $webView2 = @($entries.Keys | Where-Object { $_ -match '(?i)webview2' -and $_ -notin $vendorWebView2 })
    if ($webView2.Count) { throw "WebView2 component outside the vendor runtimes: $($webView2 -join ', ')" }
    $reader = [IO.StreamReader]::new($entries['build-manifest.json'].Open())
    try { $manifest = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
    if ($manifest.releaseId -ne $releaseId -or $manifest.channel -ne $channel -or $manifest.framePerformanceAccepted -ne $false) { throw 'Incorrect release/acceptance label.' }
    if ($entries.Count -ne $manifest.files.Count + 1) { throw 'Manifest coverage mismatch.' }
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($file in $manifest.files) {
        if (-not $seen.Add($file.path) -or -not $entries.ContainsKey($file.path)) { throw 'Missing or duplicated manifest file.' }
        $entry = $entries[$file.path]
        if ($entry.Length -ne $file.bytes) { throw "Length mismatch: $($file.path)" }
        $stream = $entry.Open(); $sha = [Security.Cryptography.SHA256]::Create()
        try { $actual = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','').ToLowerInvariant() }
        finally { $sha.Dispose(); $stream.Dispose() }
        if ($actual -ne $file.sha256) { throw "File checksum mismatch: $($file.path)" }
    }
    [pscustomobject]@{ valid=$true; releaseId=$manifest.releaseId; sourceCommit=$manifest.sourceCommit; files=$entries.Count; cef=$cef.cefVersion; cefFiles=$cefFiles; sha256=$expected } | ConvertTo-Json
} finally { $zip.Dispose() }
