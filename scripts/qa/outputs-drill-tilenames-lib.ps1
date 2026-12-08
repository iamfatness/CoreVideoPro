# Helpers for the outputs drill's -TileNamesOwnerCopy mode (scripts\qa\outputs-drill-tilenames.ps1). Dot-source only; needs
# outputs-drill-lib.ps1 first (it reuses the isolated profile, the owner-data guard, the JSON kind check and the NDI helpers).
#
# Why (owner, 2026-12-03): the 1.3.0 beta passed every headless case on fake shows and failed the owner's first try (cut to the
# Tiles scene, press Tile names, nothing appeared). Before any installer, a separate copy of the new build runs on a COPY of the
# owner's show, joins the CVP Soak test meeting with the drill's own Zoom sign-in, goes through the owner's steps, and saves
# screenshots of the real NDI Program output with a pass/fail per step.
#
# Owner data: every owner file is read, never written. Each source is hashed (SHA-256 + length) before the copy and again at the
# end, together with a few sentinel files the run must never touch (the owner's live graphics document, Zoom sign-in, recent
# meetings and launch.log); any difference fails the run loudly. The production preferences are never copied raw into the
# evidence folder: they are read, patched in memory (stream key and SRT passphrase blanked, RTMP / SRT / HLS / virtual camera
# off, NDI under a drill name) and written, so the evidence holds no stream credential.

$script:TnSceneId = 'custom-3356fc09'
$script:TnSceneName = 'CoreVideo Tiles 2'
# The owner's show as it was BEFORE the 1.3.0 beta's solo-names upgrade ran on it (2026-12-02 21:03:08), so the upgrade runs live.
$script:TnOwnerGraphicsBackup = 'default.json.pre-solo-names-20261202210308.bak'
$script:TnMeetingUrl = 'https://myivi.zoom.us/j/8916561023?pwd=VFpxNWNBc1JNV09GMkhzYUNmbjllUT09#success'
$script:TnNdiProgramName = 'CoreVideo Tile names drill'
# Owner files the run must not change even though nothing is copied from them.
$script:TnOwnerSentinels = @('graphics\default.json', 'zoom-oauth.json', 'recent-meetings.json', 'launch.log', 'show-input-roster.json',
  'production-output-preferences.json')
# Fade to black is judged on the screenshot too: every pixel at or below limited-range black + 2 (graphics-ftb-verdict.py).
$script:TnBlackMaxLuma = 18.0
# How long a step waits for the snapshot to show its expected state before it is judged on what is there.
$script:TnStepWaitSeconds = 8
$script:TnStepSettleSeconds = 1.0

function Test-TnParameters {
  # Problems with the mode's parameters; empty = usable. InstallRoot is required for a live run and must be a worktree build's
  # staged app folder: the installed app is the old build (and an installed root is where the owner's own app runs from).
  param([string]$Out, [string]$InstallRoot, [string]$MeetingUrl, [string]$OwnerLocalAppData, [bool]$DryRun = $false)
  $problems = @()
  if ([string]::IsNullOrWhiteSpace($Out)) { $problems += 'Out is required.' }
  elseif (-not [IO.Path]::IsPathRooted($Out) -or ([IO.Path]::GetPathRoot($Out)).TrimEnd('\', '/').ToUpperInvariant() -ne 'D:') {
    $problems += "Out must be an absolute path on D: (the show copy includes an 834 MB scene background); got '$Out'."
  }
  if (-not $DryRun -and [string]::IsNullOrWhiteSpace($InstallRoot)) {
    $problems += '-InstallRoot is required: the staged app folder of the worktree build (artifacts\releases\<id>\CoreVideoPro-Beta). The installed app is the old build and is never used.'
  }
  if (-not [string]::IsNullOrWhiteSpace($InstallRoot)) {
    if (-not (Test-DrillAbsolutePath $InstallRoot)) { $problems += "InstallRoot must be an absolute path; got '$InstallRoot'." }
    elseif ($OwnerLocalAppData) {
      $full = [IO.Path]::GetFullPath($InstallRoot).TrimEnd('\') + '\'
      foreach ($forbidden in @((Join-Path $OwnerLocalAppData 'Programs\CoreVideoPro'), (Join-Path $OwnerLocalAppData 'CoreVideoPro'))) {
        $f = [IO.Path]::GetFullPath($forbidden).TrimEnd('\') + '\'
        if ($full.StartsWith($f, [StringComparison]::OrdinalIgnoreCase)) { $problems += "InstallRoot $full is inside ${f}: that is the installed (old) app or the owner's data. Pass the worktree build's staged folder." }
      }
    }
  }
  if (-not $DryRun) {
    if ([string]::IsNullOrWhiteSpace($MeetingUrl)) { $problems += 'MeetingUrl is required.' }
    elseif ($MeetingUrl -notmatch '^https://[^/]+\.zoom\.us/j/[0-9]+\?pwd=') { $problems += 'MeetingUrl must be the full Zoom link with pwd= (https://<host>.zoom.us/j/<id>?pwd=...).' }
  }
  return $problems   # callers wrap in @()
}

function Get-TnStageMediaRuntimeProblems {
  # StartCoreVideo.cmd runs Install-MediaRuntime.ps1 (a download, then `pause` on failure) when the staged folder lacks FFmpeg; a
  # hidden launch would hang on that pause, so the folder must already hold what the launcher checks for.
  param([Parameter(Mandatory)][string]$InstallRoot)
  $missing = @(@('notices\ffmpeg\download-provenance.txt', 'ffmpeg.exe', 'avcodec-62.dll', 'avformat-62.dll', 'avutil-60.dll', 'swscale-9.dll', 'swresample-6.dll') |
    Where-Object { -not (Test-Path -LiteralPath (Join-Path $InstallRoot $_) -PathType Leaf) })
  if (-not $missing.Count) { return @() }
  return @("The staged app has no media runtime yet (missing: $($missing -join ', ')). Run once: powershell -NoProfile -ExecutionPolicy Bypass -File `"$InstallRoot\Install-MediaRuntime.ps1`" -AppDirectory `"$InstallRoot`"")
}

function Get-TnOwnerPaths {
  # The owner's stores the Tiles scene needs, by role. All under %LOCALAPPDATA%\CoreVideoPro (the shell's default app folder):
  # scenes live in the production preferences (CustomScenes, SceneNames, SceneBackgroundAssetIds, SourceDisplayNames), Show Inputs
  # in show-input-roster.json, the graphics document and its palette default beside it, imported graphics images in
  # graphics\assets, the Sources workspace and Studio layout in their own small files, scene backgrounds in the media bin.
  param([Parameter(Mandatory)][string]$OwnerLocalAppData, [string]$GraphicsBackupName = $script:TnOwnerGraphicsBackup)
  $app = Join-Path $OwnerLocalAppData 'CoreVideoPro'
  [pscustomobject][ordered]@{
    App = $app
    GraphicsBackup = Join-Path $app ('graphics\' + $GraphicsBackupName)
    Palette = Join-Path $app 'graphics\palette-default.json'
    GraphicsAssets = Join-Path $app 'graphics\assets'
    Preferences = Join-Path $app 'production-output-preferences.json'
    Roster = Join-Path $app 'show-input-roster.json'
    SourcesWorkspace = Join-Path $app 'sources-workspace.json'
    StudioLayout = Join-Path $app 'studio-layout.json'
    MediaBin = Join-Path $app 'media'
  }
}

function Find-TnMediaAsset {
  # The media bin file whose asset id (MediaBinClassifier: "media-" + 12 hex of SHA-256 over the relative path) is $AssetId, or
  # $null. Read-only listing; returns { Path, RelativePath }.
  param([Parameter(Mandatory)][string]$Root, [Parameter(Mandatory)][string]$AssetId)
  if (-not (Test-Path -LiteralPath $Root -PathType Container)) { return $null }
  $base = (Resolve-Path -LiteralPath $Root).Path.TrimEnd('\') + '\'
  foreach ($file in @(Get-ChildItem -LiteralPath $Root -Recurse -File -Force -ErrorAction SilentlyContinue)) {
    $relative = $file.FullName.Substring($base.Length).Replace('\', '/')
    if ((Get-DrillMediaAssetId $relative) -eq $AssetId) { return [pscustomobject]@{ Path = $file.FullName; RelativePath = $relative } }
  }
  return $null
}

function Get-TnScene {
  # The scene object with $SceneId in the preferences' CustomScenes, or $null.
  param([Parameter(Mandatory)]$Preferences, [Parameter(Mandatory)][string]$SceneId)
  return @($Preferences.CustomScenes | Where-Object { [string]$_.Id -eq $SceneId }) | Select-Object -First 1
}

function Get-TnCopyPlan {
  # What is copied where: one row per file, { Role, Source, Destination, Required, Patched }. Destinations are the isolated
  # profile's paths (New-DrillIsolatedProfile), the graphics document at the profile's default.json so the upgrade runs on it.
  # The scene background is resolved from SceneBackgroundAssetIds[$SceneId] in the owner's preferences. Throws when a required
  # source is missing or the scene is not in the owner's preferences.
  param([Parameter(Mandatory)]$OwnerPaths, [Parameter(Mandatory)]$IsolatedProfile, [Parameter(Mandatory)]$OwnerPreferences,
        [string]$SceneId = $script:TnSceneId)
  $graphicsFolder = Split-Path -Parent $IsolatedProfile.GraphicsDocument
  $rows = [System.Collections.Generic.List[object]]::new()
  $add = { param($Role, $Source, $Destination, $Required, $Patched) $rows.Add([pscustomobject][ordered]@{ Role = $Role; Source = $Source; Destination = $Destination; Required = $Required; Patched = $Patched }) }
  & $add 'graphics document (pre-upgrade)' $OwnerPaths.GraphicsBackup $IsolatedProfile.GraphicsDocument $true $false
  & $add 'production preferences (scenes, names, outputs)' $OwnerPaths.Preferences $IsolatedProfile.PreferencesPath $true $true
  & $add 'show input roster' $OwnerPaths.Roster (Join-Path $IsolatedProfile.RosterFolder 'show-input-roster.json') $true $false
  & $add 'Sources workspace' $OwnerPaths.SourcesWorkspace $IsolatedProfile.SourcesWorkspacePath $false $false
  & $add 'Studio layout' $OwnerPaths.StudioLayout $IsolatedProfile.StudioLayoutPath $false $false
  & $add 'graphics palette default' $OwnerPaths.Palette (Join-Path $graphicsFolder 'palette-default.json') $false $false
  if (Test-Path -LiteralPath $OwnerPaths.GraphicsAssets -PathType Container) {
    foreach ($asset in @(Get-ChildItem -LiteralPath $OwnerPaths.GraphicsAssets -File -Force | Sort-Object Name)) {
      & $add 'graphics image' $asset.FullName (Join-Path $graphicsFolder ('assets\' + $asset.Name)) $true $false
    }
  }
  $scene = Get-TnScene -Preferences $OwnerPreferences -SceneId $SceneId
  if (-not $scene) { throw "Scene $SceneId is not in the owner's production preferences (CustomScenes); nothing to test." }
  if (-not $scene.DynamicGallery) { throw "Scene $SceneId is not a Tiles wall (no DynamicGallery)." }
  $background = $null
  if ($OwnerPreferences.SceneBackgroundAssetIds -and $OwnerPreferences.SceneBackgroundAssetIds.PSObject.Properties[$SceneId]) { $background = [string]$OwnerPreferences.SceneBackgroundAssetIds.$SceneId }
  if ($background) {
    $asset = Find-TnMediaAsset -Root $OwnerPaths.MediaBin -AssetId $background
    if (-not $asset) { throw "The scene background $background is not in the owner's media bin ($($OwnerPaths.MediaBin))." }
    & $add "scene background ($background)" $asset.Path (Join-Path $IsolatedProfile.MediaBinRoot ($asset.RelativePath.Replace('/', '\'))) $true $false
  }
  foreach ($row in $rows) {
    if ($row.Required -and -not (Test-Path -LiteralPath $row.Source -PathType Leaf)) { throw "Owner file missing: $($row.Source) ($($row.Role))." }
  }
  return @($rows | Where-Object { $_.Required -or (Test-Path -LiteralPath $_.Source -PathType Leaf) })   # callers wrap in @()
}

function Get-TnFileStamp {
  # "<length>|<SHA-256>" of a file, or 'missing'. Contents are hashed, never kept.
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return 'missing' }
  return [string](Get-Item -LiteralPath $Path).Length + '|' + (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Get-TnBytesStamp {
  # Get-TnFileStamp of bytes already read, so a file read for patching is proven to be what was hashed.
  param([Parameter(Mandatory)][byte[]]$Bytes)
  $sha = [Security.Cryptography.SHA256]::Create()
  try { $hash = ($sha.ComputeHash($Bytes) | ForEach-Object { $_.ToString('X2') }) -join '' } finally { $sha.Dispose() }
  return [string]$Bytes.Length + '|' + $hash
}

function Get-TnOwnerStamps {
  # Ordered path -> stamp for every copy source plus the sentinels under the owner's app folder.
  param([Parameter(Mandatory)][object[]]$Plan, [Parameter(Mandatory)][string]$OwnerApp, [string[]]$Sentinels = $script:TnOwnerSentinels)
  $stamps = [ordered]@{}
  foreach ($path in @(@($Plan | ForEach-Object { $_.Source }) + @($Sentinels | ForEach-Object { Join-Path $OwnerApp $_ }))) {
    if (-not $stamps.Contains($path)) { $stamps[$path] = Get-TnFileStamp -Path $path }
  }
  return $stamps
}

function Compare-TnOwnerStamps {
  # "changed <path>" / "added <path>" / "removed <path>" for every stamp that differs; empty = the owner's files are untouched.
  param([Parameter(Mandatory)]$Before, [Parameter(Mandatory)]$After)
  $changes = @()
  foreach ($path in @($Before.Keys)) {
    $a = if ($After.Contains($path)) { $After[$path] } else { 'not checked' }
    if ($a -ne $Before[$path]) {
      $changes += $(if ($Before[$path] -eq 'missing') { "added $path" } elseif ($a -eq 'missing') { "removed $path" } else { "changed $path" })
    }
  }
  return $changes   # callers wrap in @()
}

# Every output and credential field the patch sets, with its JSON kind (ProductionOutputPreferencesStore types them; a wrong kind
# makes the app discard the file and recover from .bak, see $script:DrillPatchTypes).
$script:TnPreferencePatch = [ordered]@{
  StreamRtmpEnabled = $false; StreamRtmpStreamKey = ''; StreamSrtEnabled = $false; StreamSrtPassphrase = ''; StreamHlsEnabled = $false
  VirtualCameraEnabled = $false; NdiOutputEnabled = $false; StreamNdiEnabled = $false; StreamNdiGraphicsKeyEnabled = $false
  StreamNdiProgramName = $script:TnNdiProgramName; IsoRecordingEnabled = $false
}

function ConvertTo-TnIsolatedPreferences {
  # The owner's preferences text, patched for the isolated run: no stream can reach the owner's destinations (RTMP, SRT, HLS off,
  # stream key and SRT passphrase blanked), the registered virtual camera stays off (its DLL belongs to the installed app), NDI
  # starts off under a drill name (the run turns it on), ISO recording off and recording pointed into the evidence folder. Every
  # scene, name and Tiles setting is kept byte-for-byte in meaning. Returns { Json, Expected, Scrubbed }; throws on a kind change.
  # With -Patterns (-FillWallWithTestPatterns) each pattern's Sources name ("Tile Test N") is added to SourceDisplayNames under its
  # capture id; every name the owner had is kept unchanged.
  param([Parameter(Mandatory)][string]$Text, [Parameter(Mandatory)][string]$RecordingFolder, [object[]]$Patterns = @())
  $prefs = $Text | ConvertFrom-Json
  $original = $Text | ConvertFrom-Json
  $values = [ordered]@{}
  foreach ($k in $script:TnPreferencePatch.Keys) { $values[$k] = $script:TnPreferencePatch[$k] }
  $values.RecordingTargetFolder = [string]$RecordingFolder
  $scrubbed = @()
  foreach ($secret in 'StreamRtmpStreamKey', 'StreamSrtPassphrase') {
    if ($original.PSObject.Properties[$secret] -and -not [string]::IsNullOrEmpty([string]$original.$secret)) { $scrubbed += $secret }
  }
  foreach ($name in @($values.Keys)) { Set-DrillJsonProperty $prefs $name $values[$name] }
  if (@($Patterns).Count) {
    if (-not $prefs.PSObject.Properties['SourceDisplayNames'] -or $null -eq $prefs.SourceDisplayNames) { Set-DrillJsonProperty $prefs 'SourceDisplayNames' ([pscustomobject]@{}) }
    foreach ($pattern in $Patterns) {
      if ($original.SourceDisplayNames -and $original.SourceDisplayNames.PSObject.Properties[$pattern.SourceId]) { throw "The owner already names $($pattern.SourceId); a test pattern would rename it." }
      Set-DrillJsonProperty $prefs.SourceDisplayNames $pattern.SourceId ([string]$pattern.Name)
    }
  }
  $json = $prefs | ConvertTo-Json -Depth 100
  $reparsed = $json | ConvertFrom-Json
  $changes = @(Get-DrillJsonKindChanges $original $reparsed)
  if ($changes.Count) { throw ('Refusing a preferences copy that changes JSON types (the app would discard it): ' + ($changes -join '; ')) }
  foreach ($name in @($values.Keys)) {
    if ((Get-DrillJsonKind $reparsed.$name) -ne (Get-DrillJsonKind $values[$name])) { throw "Internal error: $name would be written as $(Get-DrillJsonKind $reparsed.$name)" }
  }
  # The scene under test and the names must survive the round trip unchanged.
  foreach ($kept in 'CustomScenes', 'SceneNames', 'SceneBackgroundAssetIds', 'SourceSecondaryLines') {
    if ($original.PSObject.Properties[$kept] -and (($original.$kept | ConvertTo-Json -Depth 100 -Compress) -cne ($reparsed.$kept | ConvertTo-Json -Depth 100 -Compress))) {
      throw "Internal error: the preferences copy changed $kept."
    }
  }
  # Names: every owner entry unchanged; the only additions are the patterns' names.
  $ownerNames = if ($original.SourceDisplayNames) { @($original.SourceDisplayNames.PSObject.Properties) } else { @() }
  foreach ($n in $ownerNames) { if ([string]$reparsed.SourceDisplayNames.($n.Name) -cne [string]$n.Value) { throw "Internal error: the preferences copy changed the name of $($n.Name)." } }
  $ownerNameKeys = @($ownerNames | ForEach-Object { $_.Name })
  $added = @(if ($reparsed.SourceDisplayNames) { $reparsed.SourceDisplayNames.PSObject.Properties | Where-Object { $ownerNameKeys -cnotcontains $_.Name } | ForEach-Object { $_.Name } })
  if ((@($added | Sort-Object) -join '|') -cne (@($Patterns | ForEach-Object { $_.SourceId } | Sort-Object) -join '|')) { throw "Internal error: unexpected names added: $($added -join ', ')" }
  # Expected after launch: the output fields only (secret fields are checked blank, never echoed).
  $expected = [ordered]@{}
  foreach ($name in @($values.Keys)) { $expected[$name] = $values[$name] }
  return [pscustomobject]@{ Json = $json; Expected = [pscustomobject]$expected; Scrubbed = $scrubbed; Fields = @($values.Keys) }
}

function Copy-TnOwnerShow {
  # Copies the plan into the isolated profile. Sources are opened read-only (FileShare.ReadWrite, so an open owner file is still
  # never locked against its writer). The patched preferences are written from ConvertTo-TnIsolatedPreferences; every other file
  # is copied byte for byte and its copy's stamp must equal the source stamp taken before. Returns one record per file.
  param([Parameter(Mandatory)][object[]]$Plan, [Parameter(Mandatory)]$Stamps, [Parameter(Mandatory)][string]$RecordingFolder,
        [Parameter(Mandatory)][string]$Out, [object[]]$Patterns = @())
  # With -Patterns the roster copy is also patched (ConvertTo-TnRosterWithPatterns); its source stays read-only and hashed.
  $root = [IO.Path]::GetFullPath($Out).TrimEnd('\') + '\'
  $records = @(); $patch = $null
  foreach ($row in $Plan) {
    $destination = [IO.Path]::GetFullPath($row.Destination)
    if (-not $destination.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw "Copy destination $destination is outside the evidence folder $root." }
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force
    if ($row.Patched) {
      $stream = [IO.File]::Open($row.Source, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
      try { $reader = New-Object IO.StreamReader($stream, [Text.Encoding]::UTF8); $text = $reader.ReadToEnd() } finally { $stream.Dispose() }
      $patch = ConvertTo-TnIsolatedPreferences -Text $text -RecordingFolder $RecordingFolder -Patterns $Patterns
      [IO.File]::WriteAllText($destination, $patch.Json, [Text.UTF8Encoding]::new($false))
      $records += [pscustomobject][ordered]@{ role = $row.Role; source = $row.Source; destination = $destination; sourceStamp = $Stamps[$row.Source]
        copyStamp = Get-TnFileStamp -Path $destination; patched = $true; patchedFields = $patch.Fields; scrubbedSecrets = $patch.Scrubbed }
      continue
    }
    if (@($Patterns).Count -and $row.Role -eq 'show input roster') {
      if (Test-Path -LiteralPath $destination) { throw "Refusing to overwrite $destination (the profile must be fresh)." }
      $bytes = [IO.File]::ReadAllBytes($row.Source)
      if ((Get-TnBytesStamp $bytes) -ne $Stamps[$row.Source]) { throw "The roster changed after it was hashed ($($row.Source))." }
      $text = [Text.Encoding]::UTF8.GetString($bytes).TrimStart([char]0xFEFF)
      [IO.File]::WriteAllText($destination, (ConvertTo-TnRosterWithPatterns -Text $text -Patterns $Patterns), [Text.UTF8Encoding]::new($false))
      $records += [pscustomobject][ordered]@{ role = $row.Role; source = $row.Source; destination = $destination; sourceStamp = $Stamps[$row.Source]
        copyStamp = Get-TnFileStamp -Path $destination; patched = $true; patchedFields = @($Patterns | ForEach-Object { "slot $($_.Slot) = $($_.Name) ($($_.DeviceId))" }); scrubbedSecrets = @() }
      continue
    }
    if (Test-Path -LiteralPath $destination) { throw "Refusing to overwrite $destination (the profile must be fresh)." }
    $in = [IO.File]::Open($row.Source, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try {
      $outStream = [IO.File]::Open($destination, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
      try { $in.CopyTo($outStream, 4MB) } finally { $outStream.Dispose() }
    } finally { $in.Dispose() }
    $copyStamp = Get-TnFileStamp -Path $destination
    if ($copyStamp -ne $Stamps[$row.Source]) { throw "The copy of $($row.Source) does not match the source as hashed before the copy (source changed while copying?)." }
    $records += [pscustomobject][ordered]@{ role = $row.Role; source = $row.Source; destination = $destination; sourceStamp = $Stamps[$row.Source]
      copyStamp = $copyStamp; patched = $false; patchedFields = @(); scrubbedSecrets = @() }
  }
  return [pscustomobject]@{ Records = $records; Patch = $patch }
}

function Get-TnLaunchEnvironment {
  # The drill's isolated launch environment for this mode: the profile, the drill's Zoom sign-in, the graphics document at the
  # profile's default.json, and the graphics asset root at the profile's graphics folder (the shell's own layout: images live
  # in <root>\assets). The Program QA counter and delivery trace are left OFF: the screenshots must show what the owner sees,
  # without counter bands, and nothing here judges frame identity.
  param([Parameter(Mandatory)][string]$Out, [Parameter(Mandatory)]$IsolatedProfile, [string]$ZoomTokenPath)
  $values = Get-DrillLaunchEnvironment -Out $Out -IsolatedProfile $IsolatedProfile -ZoomTokenPath $ZoomTokenPath
  foreach ($name in 'COREVIDEO_QA_ISO_COUNTER', 'COREVIDEO_QA_PROGRAM_COUNTER', 'COREVIDEO_DELIVERY_TRACE', 'COREVIDEO_DELIVERY_TRACE_STAGES', 'COREVIDEO_DELIVERY_TRACE_PATH') {
    if ($values.Contains($name)) { $values.Remove($name) }
  }
  $values.COREVIDEO_GRAPHICS_DOCUMENT_PATH = $IsolatedProfile.GraphicsDocument
  $values.COREVIDEO_GRAPHICS_ASSET_ROOT = Split-Path -Parent $IsolatedProfile.GraphicsDocument
  return $values
}

function Read-TnSharedText {
  # A file the app may hold open for writing (launch.log), read without locking it; '' when absent.
  param([Parameter(Mandatory)][string]$Path)
  if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return '' }
  $stream = [IO.File]::Open($Path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
  try { $reader = New-Object IO.StreamReader($stream, [Text.Encoding]::UTF8); return $reader.ReadToEnd() } finally { $stream.Dispose() }
}

function Get-TnUpgradeDecision {
  # The upgrade's launch.log lines (every graphics migration/repair line the shell writes: "graphics: solo names: ...", "graphics:
  # Tile names migration|repair|placement: ...", "graphics: Name each tile...") and whether the solo names step ran and whether any
  # line reports a failure or a refusal to run.
  param([AllowEmptyString()][string]$LaunchLog = '')
  $lines = @($LaunchLog -split "`r?`n" | Where-Object { $_ -match 'graphics: (solo names|Tile names (migration|repair|placement)|Name each tile)' })
  $failed = @($lines | Where-Object { $_ -match '(?i)\bfailed\b|not run' })
  [pscustomobject][ordered]@{ Lines = $lines; SoloNamesRan = [bool]@($lines | Where-Object { $_ -match 'graphics: solo names:' }).Count; Problems = $failed }
}

function Get-TnTileNamesRow {
  param([Parameter(Mandatory)]$Document)
  return @($Document.playlist | Where-Object { [string]$_.kind -eq 'tileNames' }) | Select-Object -First 1
}

function Test-TnSceneTied {
  # TileNamesSceneMigration.Tied: a cut into the scene enters the Tile names row. "only" lists it, "except" does not list it,
  # no ties (null) enters on no cut.
  param([Parameter(Mandatory)]$Document, [Parameter(Mandatory)][string]$SceneId)
  $row = Get-TnTileNamesRow -Document $Document
  if (-not $row -or -not $row.PSObject.Properties['sceneTies'] -or $null -eq $row.sceneTies) { return $false }
  $ids = @($row.sceneTies.scenes | ForEach-Object { [string]$_.sceneId })
  if ([string]$row.sceneTies.mode -eq 'only') { return $ids -contains $SceneId }
  if ([string]$row.sceneTies.mode -eq 'except') { return -not ($ids -contains $SceneId) }
  return $false
}

function Get-TnPeople {
  # The meeting roster from the snapshot: { id, name, videoOn, isMe }. isMe is the SDK's is_me (the drill's own participant),
  # which never gets a plate (graphics-playout.md "Who gets a plate"). The snapshot's participants come from the core
  # (ZoomEngineRuntime.cpp: userId, displayName, videoOn, isMe; ZoomEngineState.cpp participantsJson: sdkUserId, displayName,
  # videoOn, isMe), which reads the engine's is_me (zoom-engine main.cpp -> ZoomEngineClient.cpp). The engine's raw keys (id,
  # name, is_me) are accepted too.
  param($Snapshot)
  return @($Snapshot.participants | Where-Object { $_ } | ForEach-Object {
      $me = if ($_.PSObject.Properties['isMe']) { [bool]$_.isMe } elseif ($_.PSObject.Properties['is_me']) { [bool]$_.is_me } else { $false }
      $id = if ($_.PSObject.Properties['userId']) { [string]$_.userId } elseif ($_.PSObject.Properties['sdkUserId']) { [string]$_.sdkUserId } elseif ($_.PSObject.Properties['id']) { [string]$_.id } else { '' }
      $name = if ($_.PSObject.Properties['name']) { [string]$_.name } elseif ($_.PSObject.Properties['displayName']) { [string]$_.displayName } else { '' }
      [pscustomobject][ordered]@{ id = $id; name = $name; videoOn = [bool]$_.videoOn; isMe = $me } })
}

function Get-TnEligiblePeople {
  # People who can have a tile name on the wall: in the meeting with video on, and not the drill's own participant.
  param([object[]]$People = @())
  return @($People | Where-Object { $_.videoOn -and -not $_.isMe })
}

function Get-TnPlates {
  # The Tile names plates in the snapshot: instances "playlist-<rowId>-<12 hex of the source id>" (GraphicsPlayoutService.InstanceIdFor)
  # with their core tile state: state (shown / too-small / not-in-scene / lower-third), variant (full / compact / compact-scaled),
  # scale (compact-scaled only), drawn, and whether the row put it on Program.
  param($Snapshot, [Parameter(Mandatory)][string]$RowId)
  # Exactly 12 hex after the row's prefix: a prefix match alone would also take a copied row's plates ("tile-names-copy-...").
  $pattern = '^' + [regex]::Escape('playlist-' + $RowId + '-') + '[0-9a-f]{12}$'
  return @($Snapshot.graphics.instances | Where-Object { $_ -and [string]$_.instanceId -cmatch $pattern } | ForEach-Object {
      $tile = $_.tile
      [pscustomobject][ordered]@{
        instanceId = [string]$_.instanceId; sourceId = [string]$_.sourceId; visibility = [string]$_.visibility
        onProgram = ([double]$_.programRevision -gt 0 -and [string]$_.visibility -notin @('hidden', 'building-out'))
        state = $(if ($tile) { [string]$tile.state } else { $null }); variant = $(if ($tile) { [string]$tile.variant } else { $null })
        scale = $(if ($tile -and $tile.PSObject.Properties['scale']) { [double]$tile.scale } else { $null })
        drawn = $(if ($tile) { [bool]$tile.drawn } else { $false }); asideFor = $(if ($tile) { [string]$tile.asideFor } else { $null })
      } })
}

# ---------------------------------------------------------------- -FillWallWithTestPatterns (coordinator ruling 2026-12-03)
# Moving test patterns as extra wall tiles, so the owner's real 9:16 wall has 8 tiles with only one or two people in the meeting.
# Transport: RTMP ingest, not SRT. SRT ingest sources are not persisted (the shell starts with one, srt-source-01 on 0.0.0.0:10000)
# and the control API cannot add or configure them, so N loopback-only SRT inputs cannot be made without input injection. RTMP
# ingest sources ARE persisted (rtmp-ingest-sources.json in the app folder, COREVIDEO_APP_DATA_DIR in the isolated profile), and the
# core's listener is `ffmpeg -listen 1 -i <url>`, which binds the URL's host: 127.0.0.1 is loopback only. RTMP ingest is both a
# Tiles wall member (TilesLocalSourcePolicy) and a named person kind (StudioViewModel.GraphicsPlayout.cs), like SRT.
$script:TnPatternPortBase = 19351
$script:TnPatternMax = 8

function Get-TnPatternPlan {
  # Up to $Count test patterns in the copied roster's Unassigned slots (never a Zoom or local slot: real Zoom participants keep
  # slots 1-8 free for auto-assign at join, and the wall seats Zoom people before local inputs, TilesLayerPayloadBuilder). Returns
  # { Patterns = [{ Number, Slot, DeviceId, SourceId, Name, Port, Url }], Requested, Note }.
  param([Parameter(Mandatory)]$Roster, [int]$Count = 0, [int]$PortBase = $script:TnPatternPortBase)
  if ($Count -lt 0 -or $Count -gt $script:TnPatternMax) { throw "FillWallWithTestPatterns must be 0 to $($script:TnPatternMax); got $Count." }
  $free = @($Roster.Slots | Where-Object { [string]$_.Kind -eq 'Unassigned' } | Sort-Object { [int]$_.SlotNumber } | ForEach-Object { [int]$_.SlotNumber })
  $n = [Math]::Min($Count, $free.Count)
  $patterns = @()
  for ($i = 1; $i -le $n; $i++) {
    $device = 'rtmp-ingest-{0:D2}' -f $i
    $port = $PortBase + $i - 1
    $patterns += [pscustomobject][ordered]@{ Number = $i; Slot = $free[$i - 1]; DeviceId = $device; SourceId = 'capture:' + $device; Name = "Tile Test $i"
      Port = $port; Url = "rtmp://127.0.0.1:$port/drill/tile$i" }
  }
  $note = if ($n -lt $Count) { "Only $n of $Count test patterns fit: the copied roster has $($free.Count) free slot(s) (Zoom and local slots are never taken)." } else { $null }
  return [pscustomobject]@{ Patterns = $patterns; Requested = $Count; Note = $note }
}

function ConvertTo-TnRosterWithPatterns {
  # The roster text with each pattern's slot set to an in-show RTMP ingest input (Kind RtmpIngest, CaptureDeviceId rtmp-ingest-NN).
  # Every other slot is unchanged; a slot that is not Unassigned is refused.
  param([Parameter(Mandatory)][string]$Text, [object[]]$Patterns = @())
  $roster = $Text | ConvertFrom-Json
  foreach ($p in $Patterns) {
    $slot = @($roster.Slots | Where-Object { [int]$_.SlotNumber -eq [int]$p.Slot }) | Select-Object -First 1
    if (-not $slot -or [string]$slot.Kind -ne 'Unassigned') { throw "Roster slot $($p.Slot) is not free for $($p.Name)." }
    $slot.Kind = 'RtmpIngest'; $slot.CaptureDeviceId = $p.DeviceId; $slot.ParticipantId = $null; $slot.AudioDeviceId = $null; $slot.InShow = $true
  }
  return ($roster | ConvertTo-Json -Depth 20)
}

function New-TnRtmpIngestStoreJson {
  # rtmp-ingest-sources.json for the isolated profile: [{ Number, Url }]. The URL is written as plain text, which
  # FileRtmpIngestSourceStore accepts (DpapiSecretProtector passes a value without "dpapi:" through); it is a drill-only loopback
  # path, not a credential.
  param([object[]]$Patterns = @())
  return (ConvertTo-Json -InputObject @($Patterns | ForEach-Object { [ordered]@{ Number = [int]$_.Number; Url = [string]$_.Url } }) -Depth 4)
}

function Get-TnPatternFfmpegArguments {
  # One moving test pattern published to its loopback listener: testsrc2 (animated) tinted per tile, H.264 in FLV, no audio.
  param([Parameter(Mandatory)]$Pattern)
  $hue = ([int]$Pattern.Number * 45) % 360
  return @('-hide_banner', '-loglevel', 'warning', '-nostdin', '-re', '-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=30',
    '-vf', "hue=h=$hue", '-an', '-c:v', 'libx264', '-preset', 'ultrafast', '-tune', 'zerolatency', '-pix_fmt', 'yuv420p', '-g', '30',
    '-f', 'flv', [string]$Pattern.Url)
}

function Test-TnLoopbackPortFree {
  param([Parameter(Mandatory)][int]$Port)
  $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, $Port)
  try { $listener.Start(); return $true } catch { return $false } finally { try { $listener.Stop() } catch { } }
}

$script:TnNoZoomPersonSentence = 'no Zoom participant was on camera; the Zoom-person naming path was not exercised live'

function Get-TnParticipantWaitSeconds {
  # Coordinator ruling 2026-12-03 (only bots may join the test meeting): with test patterns, Zoom people on camera are optional and
  # the wait is 60 s; without them it stays 180 s. An explicit -ParticipantWaitSeconds always wins.
  param([int]$Requested = 0, [bool]$Explicit = $false, [int]$PatternCount = 0)
  if ($Explicit) { return $Requested }
  if ($PatternCount -gt 0) { return 60 }
  return 180
}

function Get-TnParticipantsOutcome {
  # The participants step after the wait. Without test patterns: PASS with enough camera-on Zoom people, else NOT JUDGED (nobody
  # to name). With test patterns (ruling 2026-12-03): Zoom people are optional. With some, the step PASSes as before. With none
  # there is no participants step: the run goes on, the names steps are judged on the test-pattern tiles, and summary.md states
  # $script:TnNoZoomPersonSentence. Returns { Step = $null | { Result; Detail }; ZoomPathExercised }.
  param([object[]]$Eligible = @(), [int]$MinimumEligible = 1, [int]$PatternCount = 0, [int]$WaitSeconds = 0, [int]$InMeeting = 0)
  $names = (@($Eligible) | ForEach-Object { $_.name }) -join ', '
  if (@($Eligible).Count -ge $MinimumEligible -and @($Eligible).Count -gt 0) {
    return [pscustomobject]@{ Step = [pscustomobject]@{ Result = 'PASS'; Detail = "$(@($Eligible).Count) camera-on Zoom participant(s) besides the drill: $names" }; ZoomPathExercised = $true }
  }
  if ($PatternCount -gt 0) {
    if (@($Eligible).Count -gt 0) { return [pscustomobject]@{ Step = [pscustomobject]@{ Result = 'PASS'; Detail = "$(@($Eligible).Count) camera-on Zoom participant(s) besides the drill: $names (fewer than $MinimumEligible; test patterns fill the rest)" }; ZoomPathExercised = $true } }
    return [pscustomobject]@{ Step = $null; ZoomPathExercised = $false }
  }
  return [pscustomobject]@{ Step = [pscustomobject]@{ Result = 'NOT JUDGED'; Detail = "only $(@($Eligible).Count) camera-on participant(s) besides the drill after $WaitSeconds s ($InMeeting in the meeting). The wall fills only from people with video on in in-show slots, and the drill's own video never gets a plate: someone must join the meeting with a camera on (for narrow tiles, three or more)." }; ZoomPathExercised = $false }
}

function Add-TnPlateKinds {
  # Marks each plate 'test pattern' (its source is one of the drill's patterns) or 'Zoom person' (zoom:...); anything else 'other'.
  param([object[]]$Plates = @(), [string[]]$PatternSourceIds = @())
  foreach ($p in $Plates) {
    $kind = if ($PatternSourceIds -contains $p.sourceId) { 'test pattern' } elseif (([string]$p.sourceId).StartsWith('zoom:')) { 'Zoom person' } else { 'other' }
    if ($p.PSObject.Properties['kind']) { $p.kind = $kind } else { $p | Add-Member -NotePropertyName kind -NotePropertyValue $kind }
  }
  return $Plates
}

function Format-TnPlatesState {
  # One line for summary.md: how many plates were drawn and each plate's state, e.g. "2 of 3 plates drawn (zoom:1 shown/compact,
  # zoom:2 shown/compact-scaled x0.62, zoom:3 too-small)", or "no Tile names plate in the core".
  param([object[]]$Plates = @())
  $all = @($Plates)
  if (-not $all.Count) { return 'no Tile names plate in the core' }
  $drawn = @($all | Where-Object { $_.drawn }).Count
  $each = ($all | ForEach-Object {
      $v = if ($_.variant) { '/' + $_.variant } else { '' }
      $s = if ($null -ne $_.scale) { " x$($_.scale)" } else { '' }
      $k = if ($_.PSObject.Properties['kind'] -and $_.kind) { " [$($_.kind)]" } else { '' }
      "$($_.sourceId)$k $($_.state)$v$s$(if ($_.drawn) { ' drawn' } else { ' not drawn' })" }) -join ', '
  return "$drawn of $($all.Count) plates drawn ($each)"
}

function Get-TnPlatesVerdict {
  # One step's judgment of the plates, never looser than the owner's expectation:
  #  Expect 'shown': at least one plate drawn on Program, and no plate on Program is "too-small" (a name missing from a tile:
  #    the narrow-tile defect) or "shown" but not drawn, judged on every tile (Zoom people and the drill's test patterns alike).
  #    EligibleCount = camera-on Zoom people other than the drill + test patterns online. With none the step is NOT JUDGED: there
  #    is nobody to name, which is neither a pass nor a product failure.
  #  Expect 'hidden': no plate drawn.
  # Returns { Result = PASS | FAIL | NOT JUDGED; Detail }.
  param([object[]]$Plates = @(), [Parameter(Mandatory)][ValidateSet('shown', 'hidden')][string]$Expect, [int]$EligibleCount = 0)
  $drawn = @($Plates | Where-Object { $_.drawn })
  $describe = { param($p) "$($p.sourceId)$(if ($p.PSObject.Properties['kind'] -and $p.kind) { " [$($p.kind)]" }): state=$($p.state) variant=$($p.variant)$(if ($null -ne $p.scale) { " scale=$($p.scale)" }) drawn=$($p.drawn)" }
  if ($Expect -eq 'hidden') {
    if ($drawn.Count) { return [pscustomobject]@{ Result = 'FAIL'; Detail = "$($drawn.Count) plate(s) still drawn: " + (($drawn | ForEach-Object { & $describe $_ }) -join '; ') } }
    return [pscustomobject]@{ Result = 'PASS'; Detail = "no plate drawn ($(@($Plates).Count) plate instance(s) in the core)" }
  }
  if ($EligibleCount -le 0) {
    return [pscustomobject]@{ Result = 'NOT JUDGED'; Detail = "nobody to name: no participant with video on other than the drill's own (its own video never gets a plate); $($drawn.Count) plate(s) drawn" }
  }
  $onProgram = @($Plates | Where-Object { $_.onProgram })
  $problems = @()
  foreach ($p in $onProgram) {
    if ($p.state -eq 'too-small') { $problems += "name missing, tile too small: $(& $describe $p)" }
    elseif ($p.state -eq 'shown' -and -not $p.drawn) { $problems += "shown but not drawn: $(& $describe $p)" }
  }
  if (-not $drawn.Count) { $problems = @("no plate drawn on Program ($(@($Plates).Count) plate instance(s), $EligibleCount eligible people)") + $problems }
  if ($problems.Count) { return [pscustomobject]@{ Result = 'FAIL'; Detail = $problems -join '; ' } }
  # Judged on every drawn tile; the Zoom-person tiles are listed separately from the test patterns so neither is mistaken for the other.
  $zoomDrawn = @($drawn | Where-Object { $_.PSObject.Properties['kind'] -and $_.kind -eq 'Zoom person' })
  $patternDrawn = @($drawn | Where-Object { $_.PSObject.Properties['kind'] -and $_.kind -eq 'test pattern' })
  $split = if (@($drawn | Where-Object { $_.PSObject.Properties['kind'] }).Count) { " (Zoom people: $($zoomDrawn.Count) drawn$(if ($zoomDrawn.Count) { ' - ' + (($zoomDrawn | ForEach-Object { $_.sourceId }) -join ', ') }); test patterns: $($patternDrawn.Count) drawn)" } else { '' }
  return [pscustomobject]@{ Result = 'PASS'; Detail = "$($drawn.Count) plate(s) drawn for $EligibleCount eligible tile(s)$split" + ': ' + (($drawn | ForEach-Object { & $describe $_ }) -join '; ') }
}

function Get-TnFtbVerdict {
  # Fade to black draws over everything, graphics included (owner ruling 2026-11-30): the snapshot reports the blackout at full
  # opacity, the NDI Program screenshot is black on every pixel (max luma <= 18), and plates were drawn just before (otherwise
  # "over the graphics" is not shown: NOT JUDGED, never a pass).
  param($Snapshot, $Shot, [int]$PlatesDrawnBefore = 0)
  $problems = @()
  if ($Snapshot.programBlackout -ne $true) { $problems += 'snapshot programBlackout is not true' }
  if ([double]$Snapshot.programBlackoutOpacity -lt 1) { $problems += "blackout opacity $($Snapshot.programBlackoutOpacity) < 1" }
  if (-not $Shot -or $null -eq $Shot.maxLuma) { $problems += 'no NDI Program screenshot to judge' }
  elseif ([double]$Shot.maxLuma -gt $script:TnBlackMaxLuma) { $problems += "NDI Program is not black: max luma $($Shot.maxLuma) > $($script:TnBlackMaxLuma)" }
  if ($problems.Count) { return [pscustomobject]@{ Result = 'FAIL'; Detail = $problems -join '; ' } }
  if ($PlatesDrawnBefore -le 0) { return [pscustomobject]@{ Result = 'NOT JUDGED'; Detail = "Program went black (max luma $($Shot.maxLuma)), but no tile name was on Program before Fade to black, so 'over the graphics' is not shown" } }
  return [pscustomobject]@{ Result = 'PASS'; Detail = "black over $PlatesDrawnBefore drawn plate(s): max luma $($Shot.maxLuma), opacity $($Snapshot.programBlackoutOpacity)" }
}

function Get-TnOverall {
  # PASS only when every step passed and the owner's files are unchanged; any FAIL is FAIL; otherwise NOT JUDGED.
  param([object[]]$Steps = @(), [bool]$OwnerUnchanged = $false)
  if (-not $OwnerUnchanged) { return 'FAIL' }
  $results = @($Steps | ForEach-Object { $_.result })
  if (-not $results.Count) { return 'NOT JUDGED' }
  if ($results -contains 'FAIL') { return 'FAIL' }
  if (@($results | Where-Object { $_ -ne 'PASS' }).Count) { return 'NOT JUDGED' }
  return 'PASS'
}

function New-TnSummaryMarkdown {
  # summary.md: what ran, on which build, the owner-data check, the upgrade decision, the wall's people, then one row per step.
  param([Parameter(Mandatory)]$Context, [object[]]$Steps = @(), [string[]]$OwnerChanges = @(), [string]$Overall)
  $nl = "`r`n"
  $md = "# Tile names on the owner's show$nl$nl"
  $md += "**Overall: $Overall**$nl$nl"
  if ($Context.Contains('zoomPathExercised') -and $Context.zoomPathExercised -eq $false) {
    $md += "**Note: $($script:TnNoZoomPersonSentence).** The names steps were judged on the test-pattern tiles only.$nl$nl"
  }
  $q = [string][char]96   # a Markdown code quote
  $hashes = if ($Context.shellSha256) { " (shell SHA-256 $($Context.shellSha256), core $($Context.nativeSha256))" } else { '' }
  $md += "- Mode: $($Context.mode)$nl- Started: $($Context.startedUtc) (UTC)$nl- Build: " + $q + $Context.installRoot + $q + $hashes + $nl
  $md += "- Show: copy of " + $q + $Context.graphicsSource + $q + " (pre-upgrade) + the owner's scenes, Show Inputs and names; scene " + $q + $Context.sceneName + $q + " ($($Context.sceneId))$nl"
  $md += "- Meeting: $($Context.meeting)$nl- Evidence: " + $q + $Context.out + $q + $nl + $nl
  $md += "## Owner data$nl$nl"
  if ($OwnerChanges.Count) { $md += "**FAIL: the owner's files changed during the run (nothing was restored or deleted):**$nl$nl" + (($OwnerChanges | ForEach-Object { "- $_" }) -join $nl) + "$nl$nl" }
  else { $md += "PASS: every copied owner file and sentinel hashed identical before and after ($($Context.ownerFilesChecked) files).$nl$nl" }
  if ($Context.upgrade) {
    $md += "## Upgrade decision (isolated launch.log)$nl$nl"
    if (@($Context.upgrade.Lines).Count) { $md += (($Context.upgrade.Lines | ForEach-Object { "    $_" }) -join $nl) + "$nl$nl" } else { $md += "No upgrade line was logged.$nl$nl" }
  }
  if ($null -ne $Context.people) {
    $md += "## Who was in the meeting$nl$nl"
    $md += "$(@($Context.people).Count) participant(s), $(@(Get-TnEligiblePeople $Context.people).Count) eligible for a tile name (video on, not the drill itself).$nl$nl"
  }
  if ($Context.Contains('patterns') -and @($Context.patterns).Count) {
    $md += "## Test-pattern tiles (not people)$nl$nl"
    $md += "These tiles are the drill's own moving test patterns (RTMP ingest on loopback, published by ffmpeg), added to the COPIED roster only. They are never Zoom participants. In each step, plates are marked [Zoom person] or [test pattern].$nl$nl"
    $md += "| Name | Show Input slot | Source | Online |$nl|---|---|---|---|$nl"
    foreach ($p in @($Context.patterns)) { $md += "| $($p.Name) | $($p.Slot) | $($p.SourceId) (127.0.0.1:$($p.Port)) | $(if ($p.PSObject.Properties['Online']) { $p.Online } else { 'not started' }) |$nl" }
    $md += $nl
  }
  $md += "## Steps$nl$nl| # | Step | Result | Detail | Screenshot |$nl|---|---|---|---|---|$nl"
  $i = 0
  foreach ($s in $Steps) {
    $i++
    $detail = ([string]$s.detail).Replace('|', '\|').Replace("`r", ' ').Replace("`n", ' ')
    # Screenshots are named relative to the evidence folder (screenshots\NN-step.png), so the link works where summary.md lies.
    $png = if ($s.screenshot) { "[$([IO.Path]::GetFileName($s.screenshot))]($(([string]$s.screenshot).Replace('\', '/')))" } else { '' }
    $md += "| $i | $($s.name) | $($s.result) | $detail | $png |$nl"
  }
  if ($Context.notes -and @($Context.notes).Count) { $md += "$nl## Notes$nl$nl" + ((@($Context.notes) | ForEach-Object { "- $_" }) -join $nl) + $nl }
  return $md
}
