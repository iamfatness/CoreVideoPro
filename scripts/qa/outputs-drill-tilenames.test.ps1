# Tests for the outputs drill's -TileNamesOwnerCopy mode (outputs-drill-tilenames-lib.ps1 / outputs-drill-tilenames.ps1).
# Never launches the app, never joins a meeting and never reads the owner's real files: every "owner" here is a fake
# %LOCALAPPDATA% tree in a temp folder with fake secrets. The end-to-end dry run runs the real script in a child PowerShell
# with LOCALAPPDATA pointed at that fake tree (skipped with a note when D: is missing or CoreVideo Pro is running).
# Dot-sourced by outputs-drill.test.ps1 (sharing its Check / Assert); also runs on its own:
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\qa\outputs-drill-tilenames.test.ps1
$tnStandalone = -not (Get-Command Check -CommandType Function -ErrorAction SilentlyContinue)
if ($tnStandalone) {
  $ErrorActionPreference = 'Stop'
  . (Join-Path $PSScriptRoot 'outputs-drill-lib.ps1')
  $script:failures = 0; $script:cases = 0; $script:skipped = @()
  function Check([string]$Name, [scriptblock]$Body) {
    $script:cases++
    try { & $Body; Write-Host "PASS  $Name" } catch { $script:failures++; Write-Host "FAIL  $Name :: $($_.Exception.Message)" -ForegroundColor Red }
  }
  function Assert($Condition, [string]$Message) { if (-not $Condition) { throw $Message } }
}
. (Join-Path $PSScriptRoot 'outputs-drill-tilenames-lib.ps1')
. (Join-Path $PSScriptRoot 'zoom-scene-drill.ps1')

$tnTemp = Join-Path ([IO.Path]::GetTempPath()) ('tn-test-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $tnTemp
$tnSecretKey = 'FAKE-RTMP-KEY-do-not-leak-7f3a'
$tnSecretPass = 'FAKE-SRT-PASS-do-not-leak-91c2'

Check 'Zoom speaker and slides scene uses a loadable custom scene ID and preserves existing scenes' {
  $path = Join-Path $tnTemp 'zoom-scenes.json'
  Write-DrillJsonFile -Path $path -Value @{ CustomScenes = @(@{ Id = 'custom-existing' }) }
  Add-ZoomDrillScene $path
  $scenes = (Get-Content -LiteralPath $path -Raw | ConvertFrom-Json).CustomScenes
  Assert ($scenes.Count -eq 2 -and $scenes[0].Id -eq 'custom-existing') 'Existing scene changed'
  Assert ($scenes[1].Id -ceq $script:ZoomDrillSceneId -and $scenes[1].Id.StartsWith('custom-')) 'Scene cannot be loaded and cued'
  $collision = $false
  try { Add-ZoomDrillScene $path } catch { $collision = $_.Exception.Message -like '*already in use*' }
  Assert $collision 'A duplicate scene was added'
}

Check 'Zoom scene drill chooses two already seated bots without changing the copied roster' {
  $guests = @(1..3 | ForEach-Object { [pscustomobject]@{ id = "$_" } })
  $inputs = @([pscustomobject]@{ slot = 2; sourceId = 'zoom:host'; kind = 'ZoomParticipant'; inShow = $true }
    [pscustomobject]@{ slot = 4; sourceId = 'zoom:2'; kind = 'ZoomParticipant'; inShow = $true }
    [pscustomobject]@{ slot = 8; sourceId = 'zoom:3'; kind = 'ZoomParticipant'; inShow = $true })
  $plan = @(Get-ZoomDrillGuestSlots $guests $inputs)
  Assert (($plan.Slot -join ',') -eq '4,8' -and !@($plan | Where-Object { $_.Assign -or $_.Enable }).Count) 'Moved an assigned guest'
}

Check 'Zoom scene drill enables existing assignments and puts new guests in unused inputs only' {
  $guests = @([pscustomobject]@{ id = '1' }, [pscustomobject]@{ id = '2' })
  $inputs = @([pscustomobject]@{ slot = 1; kind = 'Camera'; sourceId = 'capture:1'; inShow = $true }
    [pscustomobject]@{ slot = 3; kind = 'ZoomParticipant'; sourceId = 'zoom:1'; inShow = $false }
    [pscustomobject]@{ slot = 6; kind = 'Unassigned'; sourceId = ''; inShow = $false })
  $plan = @(Get-ZoomDrillGuestSlots $guests $inputs)
  Assert ($plan[0].Slot -eq 3 -and !$plan[0].Assign -and $plan[0].Enable) 'Moved an off-show bot'
  Assert ($plan[1].Slot -eq 6 -and $plan[1].Assign -and $plan[1].Enable) 'Did not use the free slot'
  $full = $false
  try { $null = @(Get-ZoomDrillGuestSlots $guests $inputs[0..1]) } catch { $full = $_.Exception.Message -like '*No free test input*' }
  Assert $full 'Planned to overwrite an occupied input'
}

function New-TnOwnerShapedRoster {
  # The owner's roster shape (2026-12-02): slots 1-8 Zoom participants of an old meeting, 9-15 free, 16 the screen, in show.
  $slots = @()
  for ($i = 1; $i -le 16; $i++) {
    $slots += if ($i -le 8) { [ordered]@{ SlotNumber = $i; Kind = 'ZoomParticipant'; ParticipantId = [string](16783360 + $i); CaptureDeviceId = $null; AudioDeviceId = $null; InShow = $true } }
              elseif ($i -eq 16) { [ordered]@{ SlotNumber = 16; Kind = 'Screen'; ParticipantId = $null; CaptureDeviceId = 'screen:0'; AudioDeviceId = $null; InShow = $true } }
              else { [ordered]@{ SlotNumber = $i; Kind = 'Unassigned'; ParticipantId = $null; CaptureDeviceId = $null; AudioDeviceId = $null; InShow = $false } }
  }
  return (ConvertTo-Json -InputObject ([ordered]@{ Version = 2; Slots = $slots }) -Depth 5)
}

function New-TnFakeOwner {
  # A fake owner %LOCALAPPDATA% with the stores the Tiles scene needs, fake secrets, and a 3-byte "scene background".
  param([Parameter(Mandatory)][string]$Root, [switch]$NoBackground, [switch]$NotAWall)
  $app = Join-Path $Root 'CoreVideoPro'
  foreach ($d in (Join-Path $app 'graphics\assets'), (Join-Path $app 'media\stinger'), (Join-Path $app 'media\.trash')) { $null = New-Item -ItemType Directory -Path $d -Force }
  $gallery = if ($NotAWall) { $null } else { [ordered]@{ MembershipMode = 'routed'; AutoFill = $true; MaxTiles = 8; TileAspect = '9:16'; BoundMeetingId = '97682593786'
      OmittedSourceIds = @('capture:screen:0'); ExcludedSourceIds = @(); ManualSlots = @(); NameEachTile = $false } }
  $prefs = [ordered]@{ Version = 18; StreamRtmpEnabled = $true; StreamRtmpStreamKey = $tnSecretKey; StreamRtmpServerUrl = 'rtmp://a.example.invalid/live2'
    StreamSrtEnabled = $true; StreamSrtPassphrase = $tnSecretPass; StreamSrtPort = '9000'; StreamHlsEnabled = $false; VirtualCameraEnabled = $true
    NdiOutputEnabled = $true; StreamNdiEnabled = $false; StreamNdiGraphicsKeyEnabled = $true; StreamNdiProgramName = 'CoreVideo Pro Program'
    IsoRecordingEnabled = $true; IsoRecordingSourceIds = @('zoom:1', 'zoom:2'); RecordingTargetFolder = 'D:\owner\recordings'; AudioMonitorVolume = 0.8
    CustomScenes = @([ordered]@{ Id = 'custom-3356fc09'; Name = 'CoreVideo Tiles 2'; Layout = 'five-up'; DynamicGallery = $gallery; Routes = @() },
                     [ordered]@{ Id = 'custom-18f11a5b'; Name = 'Solo'; Layout = 'host-focus'; DynamicGallery = $null; Routes = @() })
    SceneNames = [ordered]@{ 'custom-3356fc09' = 'CoreVideo Tiles 2' }
    SceneBackgroundAssetIds = $(if ($NoBackground) { [ordered]@{} } else { [ordered]@{ 'custom-3356fc09' = (Get-DrillMediaAssetId 'stinger/earth.mov') } })
    SourceDisplayNames = [ordered]@{ 'zoom:1' = 'Pastor Dave' } }
  Write-DrillJsonFile -Path (Join-Path $app 'production-output-preferences.json') -Value $prefs -Depth 20
  $doc = [ordered]@{ schemaVersion = 3; showId = 'default'; playlist = @([ordered]@{ id = 'title'; kind = 'title' }, [ordered]@{ id = 'tile-names'; kind = 'tileNames'; templateId = '' })
    tileNamesMigrated = $true; nameEachTileMigrated = $true; tileNamesRepaired = $true; tileNamesPlacementNormalized = $true }
  Write-DrillJsonFile -Path (Join-Path $app ('graphics\' + $script:TnOwnerGraphicsBackup)) -Value $doc
  Write-DrillJsonFile -Path (Join-Path $app 'graphics\default.json') -Value ([ordered]@{ schemaVersion = 3; showId = 'live-owner-doc' })
  Set-Content -LiteralPath (Join-Path $app 'graphics\palette-default.json') -Value '{"version":1}' -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'graphics\assets\aa.png') -Value 'png-a' -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'graphics\assets\bb.jpg') -Value 'jpg-b' -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'show-input-roster.json') -Value (New-TnOwnerShapedRoster) -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'sources-workspace.json') -Value '{"ShowType":true}' -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'studio-layout.json') -Value '{"PreviewProgramSplitRatio":0.5}' -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'zoom-oauth.json') -Value '{"RefreshToken":"owner-token"}' -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'recent-meetings.json') -Value '[]' -Encoding ASCII
  Set-Content -LiteralPath (Join-Path $app 'launch.log') -Value 'owner log' -Encoding ASCII
  [IO.File]::WriteAllBytes((Join-Path $app 'media\stinger\earth.mov'), [byte[]](1, 2, 3))
  [IO.File]::WriteAllBytes((Join-Path $app 'media\.trash\old.png'), [byte[]](9))
  return $app
}

function Get-TnTreeStamps([string]$Root) {
  $map = [ordered]@{}
  foreach ($f in @(Get-ChildItem -LiteralPath $Root -Recurse -File -Force | Sort-Object FullName)) { $map[$f.FullName] = Get-TnFileStamp -Path $f.FullName }
  return $map
}

# ---------------------------------------------------------------- parameters and the build folder
Check 'tile names: a dry run needs only an evidence folder on D:; a live run needs a staged build and the full meeting link' {
  Assert (@(Test-TnParameters -Out 'D:\x' -DryRun $true -OwnerLocalAppData 'C:\Users\o\AppData\Local').Count -eq 0) 'dry run refused'
  $live = @(Test-TnParameters -Out 'D:\x' -MeetingUrl $script:TnMeetingUrl -OwnerLocalAppData 'C:\Users\o\AppData\Local')
  Assert ($live.Count -eq 1 -and $live[0] -match 'InstallRoot is required') ($live -join ';')
  Assert (@(Test-TnParameters -Out 'D:\x' -InstallRoot 'C:\w\artifacts\releases\b\CoreVideoPro-Beta' -MeetingUrl $script:TnMeetingUrl -OwnerLocalAppData 'C:\Users\o\AppData\Local').Count -eq 0) 'valid live refused'
  Assert (@(Test-TnParameters -Out 'C:\x' -DryRun $true).Count -eq 1) 'C: evidence accepted'
  Assert (@(Test-TnParameters -Out 'D:\x' -InstallRoot 'C:\w\stage' -MeetingUrl 'https://myivi.zoom.us/j/8916561023' -OwnerLocalAppData 'C:\o').Count -eq 1) 'a link without pwd accepted'
  Assert (@(Test-TnParameters -Out 'D:\x' -InstallRoot 'stage' -MeetingUrl $script:TnMeetingUrl).Count -eq 1) 'relative install root accepted'
}
Check 'tile names: the installed (old) app and the owner''s data folder are refused as the build' {
  $installed = @(Test-TnParameters -Out 'D:\x' -InstallRoot 'C:\Users\o\AppData\Local\Programs\CoreVideoPro\beta-2026-12-02-8a460df' -MeetingUrl $script:TnMeetingUrl -OwnerLocalAppData 'C:\Users\o\AppData\Local')
  Assert ($installed.Count -eq 1 -and $installed[0] -match 'installed \(old\) app') ($installed -join ';')
  Assert (@(Test-TnParameters -Out 'D:\x' -InstallRoot 'C:\Users\o\AppData\Local\CoreVideoPro\app' -MeetingUrl $script:TnMeetingUrl -OwnerLocalAppData 'C:\Users\o\AppData\Local').Count -eq 1) 'owner data folder accepted'
  # A dry run checks a given build too.
  Assert (@(Test-TnParameters -Out 'D:\x' -InstallRoot 'C:\Users\o\AppData\Local\Programs\CoreVideoPro\x' -DryRun $true -OwnerLocalAppData 'C:\Users\o\AppData\Local').Count -eq 1) 'dry run accepted the installed app'
}
Check 'tile names: a staged folder without the media runtime is refused with the one command that fixes it' {
  $stage = Join-Path $tnTemp 'stage'; $null = New-Item -ItemType Directory -Path (Join-Path $stage 'notices\ffmpeg') -Force
  $p = @(Get-TnStageMediaRuntimeProblems -InstallRoot $stage)
  Assert ($p.Count -eq 1 -and $p[0] -match 'Install-MediaRuntime\.ps1' -and $p[0] -match 'ffmpeg\.exe') ($p -join ';')
  foreach ($f in 'notices\ffmpeg\download-provenance.txt', 'ffmpeg.exe', 'avcodec-62.dll', 'avformat-62.dll', 'avutil-60.dll', 'swscale-9.dll', 'swresample-6.dll') { Set-Content -LiteralPath (Join-Path $stage $f) -Value 'x' }
  Assert (@(Get-TnStageMediaRuntimeProblems -InstallRoot $stage).Count -eq 0) 'complete stage refused'
}

# ---------------------------------------------------------------- the copy plan
Check 'tile names: the copy plan takes the pre-upgrade show, scenes, roster, images and the Tiles scene background by its asset id' {
  $owner = Join-Path $tnTemp 'plan-owner'; $app = New-TnFakeOwner -Root $owner
  $out = Join-Path $tnTemp 'plan-out'; $profile = New-DrillIsolatedProfile -Out $out
  $paths = Get-TnOwnerPaths -OwnerLocalAppData $owner
  $plan = @(Get-TnCopyPlan -OwnerPaths $paths -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($paths.Preferences) | ConvertFrom-Json))
  $roles = @($plan | ForEach-Object { $_.Role })
  foreach ($r in 'graphics document (pre-upgrade)', 'production preferences (scenes, names, outputs)', 'show input roster', 'Sources workspace', 'Studio layout', 'graphics palette default') { Assert ($roles -contains $r) "missing $r" }
  Assert (@($plan | Where-Object { $_.Role -eq 'graphics image' }).Count -eq 2) 'graphics images'
  $doc = $plan | Where-Object { $_.Role -eq 'graphics document (pre-upgrade)' }
  Assert ($doc.Source -like "*\$($script:TnOwnerGraphicsBackup)" -and $doc.Destination -eq $profile.GraphicsDocument) "$($doc.Source) -> $($doc.Destination)"
  $bg = @($plan | Where-Object { $_.Role -like 'scene background*' })
  Assert ($bg.Count -eq 1 -and $bg[0].Destination -eq (Join-Path $profile.MediaBinRoot 'stinger\earth.mov')) "background $($bg.Destination)"
  Assert (@($plan | Where-Object { $_.Role -eq 'production preferences (scenes, names, outputs)' -and $_.Patched }).Count -eq 1) 'preferences not marked patched'
  foreach ($row in $plan) { Assert ($row.Destination.StartsWith($out, [StringComparison]::OrdinalIgnoreCase)) "destination outside the evidence folder: $($row.Destination)" }
}
Check 'tile names: the copy plan refuses a missing scene, a scene that is not a wall, a missing background and a missing show' {
  $out = Join-Path $tnTemp 'refuse-out'; $profile = New-DrillIsolatedProfile -Out $out
  $o1 = Join-Path $tnTemp 'refuse-1'; $null = New-TnFakeOwner -Root $o1 -NotAWall; $p1 = Get-TnOwnerPaths -OwnerLocalAppData $o1
  $threw = $null; try { $null = Get-TnCopyPlan -OwnerPaths $p1 -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($p1.Preferences) | ConvertFrom-Json) } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'not a Tiles wall') "not a wall: $threw"
  $threw = $null; try { $null = Get-TnCopyPlan -OwnerPaths $p1 -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($p1.Preferences) | ConvertFrom-Json) -SceneId 'custom-nope' } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'not in the owner') "missing scene: $threw"
  $o2 = Join-Path $tnTemp 'refuse-2'; $app2 = New-TnFakeOwner -Root $o2; Remove-Item -LiteralPath (Join-Path $app2 'media\stinger\earth.mov'); $p2 = Get-TnOwnerPaths -OwnerLocalAppData $o2
  $threw = $null; try { $null = Get-TnCopyPlan -OwnerPaths $p2 -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($p2.Preferences) | ConvertFrom-Json) } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'not in the owner''s media bin') "missing background: $threw"
  $o3 = Join-Path $tnTemp 'refuse-3'; $app3 = New-TnFakeOwner -Root $o3; Remove-Item -LiteralPath (Join-Path $app3 ('graphics\' + $script:TnOwnerGraphicsBackup)); $p3 = Get-TnOwnerPaths -OwnerLocalAppData $o3
  $threw = $null; try { $null = Get-TnCopyPlan -OwnerPaths $p3 -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($p3.Preferences) | ConvertFrom-Json) } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'Owner file missing' -and $threw -match 'pre-upgrade') "missing show: $threw"
  # A wall with no background needs no media file.
  $o4 = Join-Path $tnTemp 'refuse-4'; $null = New-TnFakeOwner -Root $o4 -NoBackground; $p4 = Get-TnOwnerPaths -OwnerLocalAppData $o4
  $plan4 = @(Get-TnCopyPlan -OwnerPaths $p4 -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($p4.Preferences) | ConvertFrom-Json))
  Assert (-not @($plan4 | Where-Object { $_.Role -like 'scene background*' }).Count) 'background planned without one'
}

# ---------------------------------------------------------------- the copy, the patch, the hashes
Check 'tile names: the copy leaves every owner file byte-identical, copies are hash-identical, and no stream credential reaches the evidence' {
  $owner = Join-Path $tnTemp 'copy-owner'; $app = New-TnFakeOwner -Root $owner
  $tree = Get-TnTreeStamps $owner
  $out = Join-Path $tnTemp 'copy-out'; $profile = New-DrillIsolatedProfile -Out $out
  $paths = Get-TnOwnerPaths -OwnerLocalAppData $owner
  $plan = @(Get-TnCopyPlan -OwnerPaths $paths -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($paths.Preferences) | ConvertFrom-Json))
  $before = Get-TnOwnerStamps -Plan $plan -OwnerApp $app
  $copy = Copy-TnOwnerShow -Plan $plan -Stamps $before -RecordingFolder (Join-Path $out 'recordings') -Out $out
  foreach ($r in $copy.Records) { if (-not $r.patched) { Assert ($r.copyStamp -eq $r.sourceStamp) "copy differs: $($r.role)" } }
  $after = Get-TnTreeStamps $owner
  Assert (($tree.Keys | ForEach-Object { "$_=$($tree[$_])" }) -join '|' -ceq (($after.Keys | ForEach-Object { "$_=$($after[$_])" }) -join '|')) 'the owner tree changed'
  Assert (@(Compare-TnOwnerStamps -Before $before -After (Get-TnOwnerStamps -Plan $plan -OwnerApp $app)).Count -eq 0) 'stamps differ'
  foreach ($f in @(Get-ChildItem -LiteralPath $out -Recurse -File)) {
    $text = [IO.File]::ReadAllText($f.FullName)
    Assert (-not $text.Contains($tnSecretKey) -and -not $text.Contains($tnSecretPass)) "a stream credential is in $($f.FullName)"
  }
  $p = [IO.File]::ReadAllText($profile.PreferencesPath) | ConvertFrom-Json
  Assert ($p.StreamRtmpEnabled -eq $false -and $p.StreamRtmpStreamKey -eq '' -and $p.StreamSrtEnabled -eq $false -and $p.StreamSrtPassphrase -eq '') 'streams not off / secrets not blank'
  Assert ($p.VirtualCameraEnabled -eq $false -and $p.NdiOutputEnabled -eq $false -and $p.StreamNdiGraphicsKeyEnabled -eq $false -and $p.IsoRecordingEnabled -eq $false) 'camera / NDI / ISO not off'
  Assert ($p.StreamNdiProgramName -eq $script:TnNdiProgramName -and $p.RecordingTargetFolder -eq (Join-Path $out 'recordings')) 'NDI name or recording folder'
  Assert ($p.StreamRtmpServerUrl -eq 'rtmp://a.example.invalid/live2' -and $p.StreamSrtPort -eq '9000' -and $p.AudioMonitorVolume -eq 0.8) 'unrelated settings changed'
  Assert ((@($p.CustomScenes)[0].DynamicGallery.TileAspect) -eq '9:16' -and $p.SourceDisplayNames.'zoom:1' -eq 'Pastor Dave') 'scene or names lost'
  Assert ((@($copy.Patch.Scrubbed) -join ',') -eq 'StreamRtmpStreamKey,StreamSrtPassphrase') "scrubbed: $(@($copy.Patch.Scrubbed) -join ',')"
  Assert (@(Test-DrillPreferencesApplied -Path $profile.PreferencesPath -Expected $copy.Patch.Expected).Count -eq 0) 'the expected patch does not match the written copy'
  Assert ([IO.File]::ReadAllText($profile.GraphicsDocument).Contains('"tileNames"')) 'the pre-upgrade show is not the profile''s graphics document'
  # The copy keeps the relative path, so the asset id the scene names resolves in the isolated bin too.
  $isolatedAsset = Find-TnMediaAsset -Root $profile.MediaBinRoot -AssetId (Get-DrillMediaAssetId 'stinger/earth.mov')
  Assert ($isolatedAsset -and $isolatedAsset.RelativePath -eq 'stinger/earth.mov') 'the scene background id does not resolve in the isolated bin'
  # A second copy into the same profile is refused (never overwrite).
  $threw = $null; try { $null = Copy-TnOwnerShow -Plan $plan -Stamps $before -RecordingFolder (Join-Path $out 'recordings') -Out $out } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'Refusing to overwrite') "second copy: $threw"
}
Check 'tile names: an owner file that changes between hash and copy, or after, is caught' {
  $owner = Join-Path $tnTemp 'change-owner'; $app = New-TnFakeOwner -Root $owner
  $out = Join-Path $tnTemp 'change-out'; $profile = New-DrillIsolatedProfile -Out $out
  $paths = Get-TnOwnerPaths -OwnerLocalAppData $owner
  $plan = @(Get-TnCopyPlan -OwnerPaths $paths -IsolatedProfile $profile -OwnerPreferences ([IO.File]::ReadAllText($paths.Preferences) | ConvertFrom-Json))
  $before = Get-TnOwnerStamps -Plan $plan -OwnerApp $app
  Set-Content -LiteralPath $paths.Roster -Value '{"Version":2,"Slots":[{}]}' -Encoding ASCII
  $threw = $null; try { $null = Copy-TnOwnerShow -Plan $plan -Stamps $before -RecordingFolder (Join-Path $out 'r') -Out $out } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'does not match the source') "changed source copied: $threw"
  Set-Content -LiteralPath (Join-Path $app 'zoom-oauth.json') -Value '{"RefreshToken":"rotated"}' -Encoding ASCII
  Remove-Item -LiteralPath (Join-Path $app 'recent-meetings.json')
  $changes = @(Compare-TnOwnerStamps -Before $before -After (Get-TnOwnerStamps -Plan $plan -OwnerApp $app))
  Assert ($changes -contains "changed $($paths.Roster)") ($changes -join ';')
  Assert ($changes -contains "changed $(Join-Path $app 'zoom-oauth.json')") 'sentinel change missed'
  Assert ($changes -contains "removed $(Join-Path $app 'recent-meetings.json')") 'removal missed'
}
Check 'tile names: a preferences copy that would change a JSON type is refused (the app would discard it)' {
  $text = '{"StreamRtmpEnabled":"true","CustomScenes":[]}'
  $threw = $null; try { $null = ConvertTo-TnIsolatedPreferences -Text $text -RecordingFolder 'D:\r' } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'changes JSON types' -and $threw -match 'StreamRtmpEnabled') "kind change accepted: $threw"
  $ok = ConvertTo-TnIsolatedPreferences -Text '{"Version":18,"CustomScenes":[{"Id":"a"}]}' -RecordingFolder 'D:\r'
  Assert ($ok.Scrubbed.Count -eq 0 -and ($ok.Json | ConvertFrom-Json).StreamNdiProgramName -eq $script:TnNdiProgramName) 'missing fields not added'
}

# ---------------------------------------------------------------- the launch environment
Check 'tile names: the launch is isolated, uses the drill''s sign-in, the copied show, and no QA counter bands' {
  $out = Join-Path $tnTemp 'env-out'; $profile = New-DrillIsolatedProfile -Out $out
  $values = Get-TnLaunchEnvironment -Out $out -IsolatedProfile $profile -ZoomTokenPath 'D:\CoreVideo-QA\drill-credentials\zoom-oauth.json'
  foreach ($name in 'COREVIDEO_QA_PROGRAM_COUNTER', 'COREVIDEO_QA_ISO_COUNTER', 'COREVIDEO_DELIVERY_TRACE', 'COREVIDEO_DELIVERY_TRACE_PATH') { Assert (-not $values.Contains($name)) "$name set" }
  Assert ($values.COREVIDEO_GRAPHICS_DOCUMENT_PATH -eq $profile.GraphicsDocument) 'graphics document'
  Assert ($values.COREVIDEO_GRAPHICS_ASSET_ROOT -eq (Split-Path -Parent $profile.GraphicsDocument)) 'asset root is not the graphics folder (images live in <root>\assets)'
  Assert ($values.COREVIDEO_ZOOM_TOKEN_PATH -eq 'D:\CoreVideo-QA\drill-credentials\zoom-oauth.json') 'token'
  foreach ($k in @($values.Keys)) { Assert ($script:DrillLaunchEnvironmentNames -contains $k) "$k is not restored after the launch" }
  $iso = @(Test-DrillOwnerDataIsolation -Environment $values -Out $out -OwnerLocalAppData $env:LOCALAPPDATA -OwnerAppData $env:APPDATA)
  Assert ($iso.Count -eq 0) ($iso -join '; ')
  $bad = Get-TnLaunchEnvironment -Out $out -IsolatedProfile $profile -ZoomTokenPath (Join-Path $env:LOCALAPPDATA 'CoreVideoPro\zoom-oauth.json')
  Assert (@(Test-DrillOwnerDataIsolation -Environment $bad -Out $out -OwnerLocalAppData $env:LOCALAPPDATA -OwnerAppData $env:APPDATA).Count -eq 1) 'the owner''s token was accepted'
}

# ---------------------------------------------------------------- the upgrade decision
Check 'tile names: the upgrade decision is read from launch.log, failures and refusals included' {
  $log = @('[2026-12-03T01:00:00] shell: started', '[2026-12-03T01:00:01] graphics: solo names: CoreVideo Tiles 2: names on (All except, follows every cut)',
    '[2026-12-03T01:00:01] graphics: Tile names repair: nothing to repair', '[2026-12-03T01:00:02] graphics: press Show') -join "`r`n"
  $d = Get-TnUpgradeDecision $log
  Assert ($d.SoloNamesRan -and @($d.Lines).Count -eq 2 -and @($d.Problems).Count -eq 0) "lines $(@($d.Lines).Count) problems $(@($d.Problems).Count)"
  $f = Get-TnUpgradeDecision ($log + "`r`n[x] graphics: solo names failed: disk full")
  Assert (@($f.Problems).Count -eq 1) 'failure missed'
  $r = Get-TnUpgradeDecision '[x] graphics: solo names: not run: this console is a read-only host of a running show.'
  Assert (@($r.Problems).Count -eq 1) 'refusal missed'
  Assert (-not (Get-TnUpgradeDecision '').SoloNamesRan) 'empty log ran'
}
Check 'tile names: a cut into the scene enters the row exactly as TileNamesSceneMigration.Tied says' {
  $doc = { param($ties) [pscustomobject]@{ playlist = @([pscustomobject]@{ id = 'tile-names'; kind = 'tileNames'; sceneTies = $ties }) } }
  Assert (-not (Test-TnSceneTied -Document (& $doc $null) -SceneId 's1')) 'untied row enters'
  Assert (Test-TnSceneTied -Document (& $doc ([pscustomobject]@{ mode = 'except'; scenes = @() })) -SceneId 's1') 'All except nothing does not enter'
  Assert (-not (Test-TnSceneTied -Document (& $doc ([pscustomobject]@{ mode = 'except'; scenes = @([pscustomobject]@{ sceneId = 's1'; sceneName = 'Wall' }) })) -SceneId 's1')) 'excluded wall enters'
  Assert (Test-TnSceneTied -Document (& $doc ([pscustomobject]@{ mode = 'only'; scenes = @([pscustomobject]@{ sceneId = 's1'; sceneName = 'Wall' }) })) -SceneId 's1') 'only-listed does not enter'
  Assert (-not (Test-TnSceneTied -Document (& $doc ([pscustomobject]@{ mode = 'only'; scenes = @([pscustomobject]@{ sceneId = 's2'; sceneName = 'x' }) })) -SceneId 's1')) 'only-other enters'
  Assert (-not (Test-TnSceneTied -Document ([pscustomobject]@{ playlist = @() }) -SceneId 's1')) 'no row enters'
}

# ---------------------------------------------------------------- plates, people and verdicts
$tnSnapshot = {
  param([object[]]$Instances, [object[]]$Participants = @())
  [pscustomobject]@{ graphics = [pscustomobject]@{ instances = $Instances }; participants = $Participants; programBlackout = $false; programBlackoutOpacity = 0 }
}
$tnPlate = {
  param([string]$Hex, [string]$State, [string]$Variant, $Scale, [bool]$Drawn, [double]$Revision = 3, [string]$Row = 'tile-names')
  $tile = [ordered]@{ compactTemplateId = 'x-tile-name-compact'; state = $State; variant = $Variant; drawn = $Drawn; asideFor = '' }
  if ($null -ne $Scale) { $tile.scale = $Scale }
  [pscustomobject]@{ instanceId = "playlist-$Row-$Hex"; sourceId = "zoom:$Hex"; visibility = 'on-air'; programRevision = $Revision; tile = [pscustomobject]$tile }
}
Check 'tile names: plates are this row''s per-person instances only, with variant, scale and drawn' {
  $s = & $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'compact-scaled' 0.62 $true), (& $tnPlate 'bbbbbbbbbbbb' 'too-small' '' $null $false),
    (& $tnPlate 'cccccccccccc' 'shown' 'full' $null $true 3 'tile-names-copy'), [pscustomobject]@{ instanceId = 'playlist-title'; programRevision = 2; visibility = 'on-air' })
  $p = @(Get-TnPlates $s 'tile-names')
  Assert ($p.Count -eq 2) "plates $($p.Count) (a copied row or the title counted)"
  Assert ($p[0].variant -eq 'compact-scaled' -and $p[0].scale -eq 0.62 -and $p[0].drawn -and $p[0].onProgram) 'first plate'
  Assert ($p[1].state -eq 'too-small' -and $null -eq $p[1].scale -and -not $p[1].drawn) 'second plate'
}
Check 'tile names: a shown step passes only with plates drawn and no name missing from a tile' {
  $ok = @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'compact-scaled' 0.5 $true), (& $tnPlate 'dddddddddddd' 'not-in-scene' '' $null $false))) 'tile-names')
  Assert ((Get-TnPlatesVerdict -Plates $ok -Expect 'shown' -EligibleCount 2).Result -eq 'PASS') 'drawn plates failed'
  $small = @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'compact' $null $true), (& $tnPlate 'bbbbbbbbbbbb' 'too-small' '' $null $false))) 'tile-names')
  $v = Get-TnPlatesVerdict -Plates $small -Expect 'shown' -EligibleCount 2
  Assert ($v.Result -eq 'FAIL' -and $v.Detail -match 'too small') "a missing name passed: $($v.Detail)"
  $stalled = @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'full' $null $false))) 'tile-names')
  Assert ((Get-TnPlatesVerdict -Plates $stalled -Expect 'shown' -EligibleCount 1).Result -eq 'FAIL') 'shown-but-not-drawn passed'
  Assert ((Get-TnPlatesVerdict -Plates @() -Expect 'shown' -EligibleCount 1).Result -eq 'FAIL') 'no plates passed with someone to name'
  $nobody = Get-TnPlatesVerdict -Plates @() -Expect 'shown' -EligibleCount 0
  Assert ($nobody.Result -eq 'NOT JUDGED' -and $nobody.Detail -match 'nobody to name') "nobody to name: $($nobody.Result)"
}
Check 'tile names: a hidden step passes only with no plate drawn' {
  $drawn = @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'full' $null $true))) 'tile-names')
  Assert ((Get-TnPlatesVerdict -Plates $drawn -Expect 'hidden' -EligibleCount 1).Result -eq 'FAIL') 'a drawn plate passed hidden'
  $gone = @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'full' $null $false 0))) 'tile-names')
  Assert ((Get-TnPlatesVerdict -Plates $gone -Expect 'hidden' -EligibleCount 1).Result -eq 'PASS') 'hidden failed'
  Assert ((Get-TnPlatesVerdict -Plates @() -Expect 'hidden' -EligibleCount 0).Result -eq 'PASS') 'empty hidden failed'
}
Check 'tile names: people come from the snapshot roster; the drill''s own video and video-off people cannot be named' {
  $s = & $tnSnapshot @() @([pscustomobject]@{ id = '1'; name = 'CVP Drill'; videoOn = $true; isMe = $true }, [pscustomobject]@{ id = '2'; name = 'Owner phone'; videoOn = $true },
    [pscustomobject]@{ id = '3'; name = 'Audio only'; videoOn = $false }, [pscustomobject]@{ id = '4'; name = 'Self by is_me'; videoOn = $true; is_me = $true })
  $people = @(Get-TnPeople $s)
  Assert ($people.Count -eq 4 -and $people[0].isMe -and $people[3].isMe) 'isMe / is_me'
  $eligible = @(Get-TnEligiblePeople $people)
  Assert ($eligible.Count -eq 1 -and $eligible[0].name -eq 'Owner phone') "eligible: $(($eligible | ForEach-Object { $_.name }) -join ',')"
  Assert (@(Get-TnPeople ([pscustomobject]@{})).Count -eq 0) 'no roster'
}
Check 'tile names: Fade to black passes only black at full opacity over drawn names' {
  $black = [pscustomobject]@{ programBlackout = $true; programBlackoutOpacity = 1 }
  Assert ((Get-TnFtbVerdict -Snapshot $black -Shot ([pscustomobject]@{ maxLuma = 16.0 }) -PlatesDrawnBefore 2).Result -eq 'PASS') 'black failed'
  $leak = Get-TnFtbVerdict -Snapshot $black -Shot ([pscustomobject]@{ maxLuma = 41.2 }) -PlatesDrawnBefore 2
  Assert ($leak.Result -eq 'FAIL' -and $leak.Detail -match 'not black') "a leak passed: $($leak.Detail)"
  Assert ((Get-TnFtbVerdict -Snapshot ([pscustomobject]@{ programBlackout = $true; programBlackoutOpacity = 0.5 }) -Shot ([pscustomobject]@{ maxLuma = 16 }) -PlatesDrawnBefore 2).Result -eq 'FAIL') 'half opacity passed'
  Assert ((Get-TnFtbVerdict -Snapshot $black -Shot ([pscustomobject]@{ maxLuma = $null; error = 'no frame' }) -PlatesDrawnBefore 2).Result -eq 'FAIL') 'no screenshot passed'
  Assert ((Get-TnFtbVerdict -Snapshot $black -Shot ([pscustomobject]@{ maxLuma = 16 }) -PlatesDrawnBefore 0).Result -eq 'NOT JUDGED') 'black over nothing passed'
}
Check 'tile names: overall is PASS only with every step passing and the owner''s files untouched' {
  $pass = @([pscustomobject]@{ result = 'PASS' }, [pscustomobject]@{ result = 'PASS' })
  Assert ((Get-TnOverall -Steps $pass -OwnerUnchanged $true) -eq 'PASS') 'pass'
  Assert ((Get-TnOverall -Steps $pass -OwnerUnchanged $false) -eq 'FAIL') 'owner change passed'
  Assert ((Get-TnOverall -Steps ($pass + [pscustomobject]@{ result = 'NOT JUDGED' }) -OwnerUnchanged $true) -eq 'NOT JUDGED') 'not judged passed'
  Assert ((Get-TnOverall -Steps ($pass + [pscustomobject]@{ result = 'NOT JUDGED' } + [pscustomobject]@{ result = 'FAIL' }) -OwnerUnchanged $true) -eq 'FAIL') 'fail hidden'
  Assert ((Get-TnOverall -Steps @() -OwnerUnchanged $true) -eq 'NOT JUDGED') 'no steps passed'
}
Check 'tile names: summary.md names the build, the owner check, the people and every step with its screenshot' {
  $ctx = [ordered]@{ mode = 'live'; startedUtc = 'now'; out = 'D:\e'; installRoot = 'C:\w\stage'; shellSha256 = 'AB'; nativeSha256 = 'CD'; graphicsSource = 'C:\o\g.bak'
    sceneId = 's1'; sceneName = 'CoreVideo Tiles 2'; meeting = 'https://x.zoom.us/j/1?pwd=<redacted>'; ownerFilesChecked = 12
    upgrade = [pscustomobject]@{ Lines = @('graphics: solo names: on') }; people = @([pscustomobject]@{ name = 'a'; videoOn = $true; isMe = $false }); notes = @('n1') }
  $steps = @([pscustomobject]@{ name = 'cut'; result = 'PASS'; detail = 'a|b'; screenshot = 'screenshots\01-cut.png' }, [pscustomobject]@{ name = 'ftb'; result = 'FAIL'; detail = 'leak'; screenshot = $null })
  $md = New-TnSummaryMarkdown -Context $ctx -Steps $steps -OwnerChanges @() -Overall 'FAIL'
  foreach ($want in '**Overall: FAIL**', '`C:\w\stage`', 'PASS: every copied owner file', '1 eligible', '| 1 | cut | PASS | a\|b | [01-cut.png](screenshots/01-cut.png) |', '| 2 | ftb | FAIL | leak |  |', 'graphics: solo names: on', '- n1') {
    Assert ($md.Contains($want)) "summary lacks: $want"
  }
  $changed = New-TnSummaryMarkdown -Context $ctx -Steps $steps -OwnerChanges @('changed C:\o\zoom-oauth.json') -Overall 'FAIL'
  Assert ($changed.Contains('FAIL: the owner''s files changed') -and $changed.Contains('- changed C:\o\zoom-oauth.json')) 'owner change not loud'
}

Check 'tile names: people read the core''s own snapshot keys (userId / sdkUserId, displayName, videoOn, isMe)' {
  $s = [pscustomobject]@{ participants = @(
      [pscustomobject]@{ userId = '16778240'; displayName = 'CVP Drill'; videoOn = $false; isMe = $true; role = 'Host' },
      [pscustomobject]@{ userId = '16783360'; displayName = 'Owner phone'; videoOn = $true; isMe = $false },
      [pscustomobject]@{ sdkUserId = '16784384'; displayName = 'Laptop'; videoOn = $true; isMe = $false }) }
  $p = @(Get-TnPeople $s)
  Assert (($p | ForEach-Object { "$($_.id):$($_.name):$($_.isMe)" }) -join '|' -eq '16778240:CVP Drill:True|16783360:Owner phone:False|16784384:Laptop:False') (($p | ForEach-Object { "$($_.id):$($_.name):$($_.isMe)" }) -join '|')
  Assert (@(Get-TnEligiblePeople $p).Count -eq 2) 'eligible'
}
Check 'tile names: the state before a press reads every plate''s state, variant, scale and drawn' {
  $plates = @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'compact-scaled' 0.62 $true), (& $tnPlate 'bbbbbbbbbbbb' 'too-small' '' $null $false))) 'tile-names')
  $text = Format-TnPlatesState $plates
  Assert ($text -eq '1 of 2 plates drawn (zoom:aaaaaaaaaaaa shown/compact-scaled x0.62 drawn, zoom:bbbbbbbbbbbb too-small not drawn)') $text
  Assert ((Format-TnPlatesState @()) -eq 'no Tile names plate in the core') 'empty'
}
Check 'tile names: the presses follow the toggle ruling (cut shows, 1st press hides, 2nd press shows) with the state before each' {
  $text = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill-tilenames.ps1'))
  $cut = $text.IndexOf("& `$judge 'cut to the Tiles scene (names follow the cut)' 'shown'")
  $hide = $text.IndexOf("@('press-1-hide', 'hidden',"); $show = $text.IndexOf("@('press-2-show', 'shown',")
  Assert ($cut -gt 0 -and $hide -gt $cut -and $show -gt $hide) "order cut=$cut hide=$hide show=$show"
  Assert ($text.Contains('$prefix = "before the press: $(Format-TnPlatesState $before); "')) 'the state before each press is not recorded'
  Assert (-not $text.Contains('rail-hide') -and -not $text.Contains('already up from the cut')) 'the old press steps remain'
}

# ---------------------------------------------------------------- -FillWallWithTestPatterns
Check 'test patterns: planned only in free slots of the copied roster, loopback ports, named Tile Test N' {
  $roster = (New-TnOwnerShapedRoster) | ConvertFrom-Json
  $three = Get-TnPatternPlan -Roster $roster -Count 3
  Assert ((@($three.Patterns | ForEach-Object { "$($_.Slot)/$($_.Name)/$($_.DeviceId)/$($_.Port)" }) -join '|') -eq '9/Tile Test 1/rtmp-ingest-01/19351|10/Tile Test 2/rtmp-ingest-02/19352|11/Tile Test 3/rtmp-ingest-03/19353') 'plan of three'
  Assert ($null -eq $three.Note) 'note on a plan that fits'
  foreach ($p in $three.Patterns) { Assert ($p.Url -ceq "rtmp://127.0.0.1:$($p.Port)/drill/tile$($p.Number)" -and $p.SourceId -ceq "capture:$($p.DeviceId)") "url/source $($p.Url)" }
  $eight = Get-TnPatternPlan -Roster $roster -Count 8
  Assert (@($eight.Patterns).Count -eq 7 -and $eight.Note -match 'Only 7 of 8' -and -not (@($eight.Patterns | Where-Object { $_.Slot -le 8 -or $_.Slot -eq 16 }).Count)) 'a Zoom or screen slot was taken'
  Assert (@((Get-TnPatternPlan -Roster $roster -Count 0).Patterns).Count -eq 0) 'zero'
  $threw = $null; try { $null = Get-TnPatternPlan -Roster $roster -Count 9 } catch { $threw = $_.Exception.Message }; Assert ($threw -match '0 to 8') "nine: $threw"
}
Check 'test patterns: the roster copy gains in-show RTMP ingest slots and nothing else changes' {
  $text = New-TnOwnerShapedRoster
  $plan = Get-TnPatternPlan -Roster ($text | ConvertFrom-Json) -Count 2
  $after = (ConvertTo-TnRosterWithPatterns -Text $text -Patterns $plan.Patterns) | ConvertFrom-Json
  $before = $text | ConvertFrom-Json
  foreach ($s in $after.Slots) {
    $b = @($before.Slots | Where-Object SlotNumber -eq $s.SlotNumber)[0]
    if ($s.SlotNumber -in 9, 10) { Assert ($s.Kind -eq 'RtmpIngest' -and $s.InShow -eq $true -and $s.CaptureDeviceId -eq ('rtmp-ingest-{0:D2}' -f ($s.SlotNumber - 8))) "slot $($s.SlotNumber)" }
    else { Assert (($s | ConvertTo-Json -Compress) -ceq ($b | ConvertTo-Json -Compress)) "slot $($s.SlotNumber) changed" }
  }
  $taken = [pscustomobject]@{ Number = 1; Slot = 3; DeviceId = 'rtmp-ingest-01'; Name = 'Tile Test 1' }
  $threw = $null; try { $null = ConvertTo-TnRosterWithPatterns -Text $text -Patterns @($taken) } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'not free') "a Zoom slot was overwritten: $threw"
}
Check 'test patterns: names go into the copied Sources names only; the owner''s names stay; an owner name is never replaced' {
  $plan = Get-TnPatternPlan -Roster ((New-TnOwnerShapedRoster) | ConvertFrom-Json) -Count 2
  $r = ConvertTo-TnIsolatedPreferences -Text '{"Version":18,"SourceDisplayNames":{"zoom:1":"Pastor Dave"},"CustomScenes":[]}' -RecordingFolder 'D:\r' -Patterns $plan.Patterns
  $n = ($r.Json | ConvertFrom-Json).SourceDisplayNames
  Assert ($n.'zoom:1' -eq 'Pastor Dave' -and $n.'capture:rtmp-ingest-01' -eq 'Tile Test 1' -and $n.'capture:rtmp-ingest-02' -eq 'Tile Test 2') ($n | ConvertTo-Json -Compress)
  $none = ConvertTo-TnIsolatedPreferences -Text '{"Version":18,"CustomScenes":[]}' -RecordingFolder 'D:\r' -Patterns $plan.Patterns
  Assert ((($none.Json | ConvertFrom-Json).SourceDisplayNames.'capture:rtmp-ingest-02') -eq 'Tile Test 2') 'no names object'
  $threw = $null; try { $null = ConvertTo-TnIsolatedPreferences -Text '{"SourceDisplayNames":{"capture:rtmp-ingest-01":"Owner cam"}}' -RecordingFolder 'D:\r' -Patterns $plan.Patterns } catch { $threw = $_.Exception.Message }
  Assert ($threw -match 'already names') "owner name replaced: $threw"
}
Check 'test patterns: the RTMP store is a valid loopback list and each publisher is a moving pattern with no passphrase' {
  $plan = Get-TnPatternPlan -Roster ((New-TnOwnerShapedRoster) | ConvertFrom-Json) -Count 1
  $store = @((New-TnRtmpIngestStoreJson -Patterns $plan.Patterns) | ConvertFrom-Json)
  Assert ($store.Count -eq 1 -and $store[0].Number -eq 1 -and $store[0].Url -ceq 'rtmp://127.0.0.1:19351/drill/tile1') "store: $($store | ConvertTo-Json -Compress)"
  Assert ((New-TnRtmpIngestStoreJson -Patterns $plan.Patterns).TrimStart().StartsWith('[')) 'one source is not a JSON list (the store reads List<record>)'
  # RtmpIngestSourcePolicy.IsValid: rtmp://, a host and port, app/stream, no ?#"\ or spaces, no trailing slash.
  Assert ($store[0].Url -match '^rtmp://127\.0\.0\.1:[0-9]+/[^/?#"\\\s]+/[^/?#"\\\s]+$') 'url not valid for the shell'
  $a = @(Get-TnPatternFfmpegArguments -Pattern $plan.Patterns[0])
  Assert ($a -contains 'testsrc2=size=1280x720:rate=30' -and $a[-1] -ceq 'rtmp://127.0.0.1:19351/drill/tile1' -and $a -contains '-re' -and $a -contains 'flv') ($a -join ' ')
  Assert (-not (($a -join ' ') -match 'passphrase|0\.0\.0\.0')) 'passphrase or wildcard host'
}
Check 'test patterns: a busy loopback port is detected' {
  $l = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0); $l.Start()
  try { $port = $l.LocalEndpoint.Port; Assert (-not (Test-TnLoopbackPortFree -Port $port)) 'a busy port read as free' } finally { $l.Stop() }
  Assert (Test-TnLoopbackPortFree -Port $port) 'a freed port read as busy'
}
Check 'test patterns: tiles are marked Zoom person or test pattern, judged together, with the Zoom tiles listed separately' {
  $s = & $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'shown' 'compact-scaled' 0.5 $true), (& $tnPlate 'bbbbbbbbbbbb' 'shown' 'compact' $null $true))
  $plates = @(Get-TnPlates $s 'tile-names'); $plates[1].sourceId = 'capture:rtmp-ingest-01'
  $plates = @(Add-TnPlateKinds -Plates $plates -PatternSourceIds @('capture:rtmp-ingest-01'))
  Assert ($plates[0].kind -eq 'Zoom person' -and $plates[1].kind -eq 'test pattern') 'kinds'
  $v = Get-TnPlatesVerdict -Plates $plates -Expect 'shown' -EligibleCount 2
  Assert ($v.Result -eq 'PASS' -and $v.Detail -match 'Zoom people: 1 drawn - zoom:aaaaaaaaaaaa; test patterns: 1 drawn' -and $v.Detail -match '\[test pattern\]') $v.Detail
  $small = @(Add-TnPlateKinds -Plates @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'cccccccccccc' 'too-small' '' $null $false))) 'tile-names') -PatternSourceIds @())
  Assert ((Get-TnPlatesVerdict -Plates (@($plates) + @($small)) -Expect 'shown' -EligibleCount 3).Result -eq 'FAIL') 'a missing name on any tile passed'
  Assert ((Format-TnPlatesState $plates) -match 'capture:rtmp-ingest-01 \[test pattern\] shown/compact drawn') (Format-TnPlatesState $plates)
}
Check 'test patterns: summary.md lists the test-pattern tiles as not people' {
  $plan = Get-TnPatternPlan -Roster ((New-TnOwnerShapedRoster) | ConvertFrom-Json) -Count 2
  foreach ($p in $plan.Patterns) { $p | Add-Member -NotePropertyName Online -NotePropertyValue 'yes' -Force }
  $ctx = [ordered]@{ mode = 'live'; startedUtc = 'now'; out = 'D:\e'; installRoot = 'x'; graphicsSource = 'g'; sceneId = 's'; sceneName = 'n'; meeting = 'm'; ownerFilesChecked = 1; patterns = $plan.Patterns; notes = @() }
  $md = New-TnSummaryMarkdown -Context $ctx -Steps @() -Overall 'NOT JUDGED'
  Assert ($md.Contains('## Test-pattern tiles (not people)') -and $md.Contains('| Tile Test 2 | 10 | capture:rtmp-ingest-02 (127.0.0.1:19352) | yes |') -and $md.Contains('never Zoom participants')) $md
}
Check 'test patterns: Zoom people on camera are optional; with none the run goes on and says so plainly (ruling 2026-12-03)' {
  Assert ((Get-TnParticipantWaitSeconds -PatternCount 7) -eq 60) 'pattern wait is not 60 s'
  Assert ((Get-TnParticipantWaitSeconds -PatternCount 0) -eq 180) 'plain wait is not 180 s'
  Assert ((Get-TnParticipantWaitSeconds -Requested 30 -Explicit $true -PatternCount 7) -eq 30) 'an explicit wait was overridden'
  $none = Get-TnParticipantsOutcome -Eligible @() -PatternCount 7 -WaitSeconds 60
  Assert ($null -eq $none.Step -and $none.ZoomPathExercised -eq $false) 'with patterns and nobody, a participants step was recorded'
  $bot = Get-TnParticipantsOutcome -Eligible @([pscustomobject]@{ name = 'Bot A'; videoOn = $true; isMe = $false }) -PatternCount 7
  Assert ($bot.Step.Result -eq 'PASS' -and $bot.ZoomPathExercised -and $bot.Step.Detail -match 'Bot A') 'a camera-on bot did not count as a Zoom participant'
  $plain = Get-TnParticipantsOutcome -Eligible @() -PatternCount 0 -WaitSeconds 180
  Assert ($plain.Step.Result -eq 'NOT JUDGED') 'without patterns nobody on camera is no longer NOT JUDGED'
  # summary.md says it plainly, and the names steps alone still decide the overall result (no softer check).
  $ctx = [ordered]@{ mode = 'live'; startedUtc = 'now'; out = 'D:\e'; installRoot = 'x'; graphicsSource = 'g'; sceneId = 's'; sceneName = 'n'; meeting = 'm'; ownerFilesChecked = 1; zoomPathExercised = $false; notes = @() }
  $md = New-TnSummaryMarkdown -Context $ctx -Steps @([pscustomobject]@{ name = 'cut'; result = 'PASS'; detail = 'd'; screenshot = $null }) -Overall 'PASS'
  Assert ($md.Contains('no Zoom participant was on camera; the Zoom-person naming path was not exercised live')) 'the plain sentence is missing'
  $ctx.zoomPathExercised = $true
  Assert (-not (New-TnSummaryMarkdown -Context $ctx -Steps @() -Overall 'PASS').Contains('not exercised live')) 'the sentence shows when a Zoom person was on camera'
  $patternTile = @(Add-TnPlateKinds -Plates @(Get-TnPlates (& $tnSnapshot @((& $tnPlate 'aaaaaaaaaaaa' 'too-small' '' $null $false))) 'tile-names') -PatternSourceIds @())
  Assert ((Get-TnPlatesVerdict -Plates $patternTile -Expect 'shown' -EligibleCount 7).Result -eq 'FAIL') 'pattern-only names step is softer'
}
Check 'test patterns: the script stops only the publisher PIDs it started, in the finally block, before the app closes' {
  $text = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill-tilenames.ps1'))
  $finally = $text.IndexOf('} finally {'); $stop = $text.IndexOf('  Stop-TnPatternProcesses', $finally); $close = $text.IndexOf('CloseMainWindow', $finally)
  Assert ($finally -gt 0 -and $stop -gt $finally -and $close -gt $stop) "finally=$finally stop=$stop close=$close"
  Assert ($text -match 'Stop-Process -Id \$entry\.Process\.Id') 'not stopped by recorded PID'
  Assert ($text -notmatch 'Get-Process\s+ffmpeg' -and $text -notmatch '(?i)taskkill' -and $text -notmatch 'Stop-Process\s+-Name') 'kills by name'
  $drill = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill.ps1'))
  Assert ($drill -match 'FillWallWithTestPatterns = \$FillWallWithTestPatterns') 'not passed through the drill'
}

# ---------------------------------------------------------------- the drill's switch and the screenshot tool
Check 'tile names: outputs-drill.ps1 dispatches -TileNamesOwnerCopy and refuses -DryRun alone' {
  $text = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'outputs-drill.ps1'))
  Assert ($text -match '\[switch\]\$TileNamesOwnerCopy' -and $text -match "outputs-drill-tilenames\.ps1") 'no dispatch'
  $ErrorActionPreference = 'Continue'
  $output = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'outputs-drill.ps1') -DryRun 2>&1 | Out-String
  $code = $LASTEXITCODE; $ErrorActionPreference = 'Stop'
  Assert ($code -ne 0 -and $output -match 'only used with -TileNamesOwnerCopy') "exit $code : $output"
}
Check 'tile names: ndi-snapshot.py writes a correct PNG and measures luma (test_ndi_snapshot.py)' {
  $python = (Get-Command python -ErrorAction Stop).Source
  $ErrorActionPreference = 'Continue'
  $output = & $python -W ignore (Join-Path $PSScriptRoot 'test_ndi_snapshot.py') 2>&1 | Out-String
  $code = $LASTEXITCODE; $ErrorActionPreference = 'Stop'
  if ($code -ne 0) { throw $output }
}

# ---------------------------------------------------------------- end to end: the real script, dry run, on a fake owner
$tnDrive = Test-Path -LiteralPath 'D:\'
$tnRunning = @(Get-Process CoreVideoPro.WinUI, corevideo-native, corevideo-zoom-engine -ErrorAction SilentlyContinue).Count
if (-not $tnDrive) { $script:skipped += 'tile names dry run end to end: no D: drive (evidence must be on D:)' }
elseif ($tnRunning) { $script:skipped += 'tile names dry run end to end: CoreVideo Pro is running (the mode refuses to run beside it)' }
else {
  Check 'tile names: the dry run copies and hashes a (fake) owner show, leaves it untouched and writes summary.md without launching' {
    $owner = Join-Path $tnTemp 'e2e-owner\Local'; $app = New-TnFakeOwner -Root $owner
    $tree = Get-TnTreeStamps $owner
    $out = Join-Path 'D:\CoreVideo-QA\test-tmp' ('tn-e2e-' + [Guid]::NewGuid().ToString('N'))
    try {
      $saved = $env:LOCALAPPDATA
      $env:LOCALAPPDATA = $owner   # the child inherits the fake owner; the real one is never read
      try {
        $ErrorActionPreference = 'Continue'
        $output = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'outputs-drill.ps1') -TileNamesOwnerCopy -DryRun -Out $out 2>&1 | Out-String
        $code = $LASTEXITCODE; $ErrorActionPreference = 'Stop'
      } finally { $env:LOCALAPPDATA = $saved }
      $after = Get-TnTreeStamps $owner
      Assert (($tree.Keys | ForEach-Object { "$_=$($tree[$_])" }) -join '|' -ceq (($after.Keys | ForEach-Object { "$_=$($after[$_])" }) -join '|')) 'the fake owner tree changed'
      Assert (Test-Path -LiteralPath (Join-Path $out 'summary.md')) "no summary.md (exit $code): $output"
      $result = [IO.File]::ReadAllText((Join-Path $out 'tilenames-result.json')) | ConvertFrom-Json
      Assert ($result.ownerCheck.checked -and $result.ownerCheck.unchanged) 'owner check not run or not clean'
      Assert ((@($result.steps | ForEach-Object { $_.name }) -join ',') -eq 'owner show copied,isolation guard') "steps: $(@($result.steps | ForEach-Object { $_.name }) -join ',')"
      Assert (@($result.steps | Where-Object { $_.result -ne 'PASS' }).Count -eq 0) 'a setup step failed'
      Assert (-not (Test-Path -LiteralPath (Join-Path $out 'launch.json'))) 'the dry run launched something'
      Assert ($code -eq 0) "dry run exit $code (overall $($result.overall)): $output"
      Assert (Test-Path -LiteralPath (Join-Path $out 'profile\LocalAppData\CoreVideoPro\media\stinger\earth.mov')) 'scene background not copied'
      foreach ($f in @(Get-ChildItem -LiteralPath $out -Recurse -File)) {
        $text = [IO.File]::ReadAllText($f.FullName)
        Assert (-not $text.Contains($tnSecretKey) -and -not $text.Contains($tnSecretPass)) "a stream credential is in $($f.FullName)"
      }
    } finally { if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force -ErrorAction SilentlyContinue } }
  }
  Check 'test patterns: the dry run adds three test-pattern inputs to the copied roster, names and RTMP store only' {
    $owner = Join-Path $tnTemp 'e2e-tp-owner\Local'; $app = New-TnFakeOwner -Root $owner
    $tree = Get-TnTreeStamps $owner
    $out = Join-Path 'D:\CoreVideo-QA\test-tmp' ('tn-e2e-tp-' + [Guid]::NewGuid().ToString('N'))
    try {
      $saved = $env:LOCALAPPDATA; $env:LOCALAPPDATA = $owner
      try {
        $ErrorActionPreference = 'Continue'
        $output = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'outputs-drill.ps1') -TileNamesOwnerCopy -DryRun -FillWallWithTestPatterns 3 -Out $out 2>&1 | Out-String
        $code = $LASTEXITCODE; $ErrorActionPreference = 'Stop'
      } finally { $env:LOCALAPPDATA = $saved }
      Assert ($code -eq 0) "exit $code : $output"
      $after = Get-TnTreeStamps $owner
      Assert (($tree.Keys | ForEach-Object { "$_=$($tree[$_])" }) -join '|' -ceq (($after.Keys | ForEach-Object { "$_=$($after[$_])" }) -join '|')) 'the fake owner tree changed'
      $app2 = Join-Path $out 'profile\LocalAppData\CoreVideoPro'
      $roster = [IO.File]::ReadAllText((Join-Path $app2 'show-input-roster.json')) | ConvertFrom-Json
      Assert ((@($roster.Slots | Where-Object { $_.Kind -eq 'RtmpIngest' } | ForEach-Object { "$($_.SlotNumber):$($_.CaptureDeviceId):$($_.InShow)" }) -join '|') -eq '9:rtmp-ingest-01:True|10:rtmp-ingest-02:True|11:rtmp-ingest-03:True') 'copied roster'
      Assert (@($roster.Slots | Where-Object { $_.Kind -eq 'ZoomParticipant' }).Count -eq 8) 'Zoom slots lost'
      # PS 5.1 ConvertFrom-Json emits a JSON array as ONE object; ForEach-Object unrolls it.
      $store = @([IO.File]::ReadAllText((Join-Path $app2 'rtmp-ingest-sources.json')) | ConvertFrom-Json | ForEach-Object { $_ })
      Assert ($store.Count -eq 3 -and -not @($store | Where-Object { $_.Url -notlike 'rtmp://127.0.0.1:*' }).Count) 'rtmp store'
      $names = ([IO.File]::ReadAllText((Join-Path $app2 'production-output-preferences.json')) | ConvertFrom-Json).SourceDisplayNames
      Assert ($names.'capture:rtmp-ingest-03' -eq 'Tile Test 3' -and $names.'zoom:1' -eq 'Pastor Dave') 'names'
      $result = [IO.File]::ReadAllText((Join-Path $out 'tilenames-result.json')) | ConvertFrom-Json
      Assert ((@($result.steps | ForEach-Object { $_.name }) -join ',') -eq 'owner show copied,isolation guard,test-pattern tiles planned') "steps: $(@($result.steps | ForEach-Object { $_.name }) -join ',')"
      Assert ([IO.File]::ReadAllText((Join-Path $out 'summary.md')).Contains('## Test-pattern tiles (not people)')) 'summary does not list the test patterns'
      Assert (-not (Test-Path -LiteralPath (Join-Path $out 'test-patterns'))) 'the dry run started a publisher'
    } finally { if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force -ErrorAction SilentlyContinue } }
  }
}
Remove-Item -LiteralPath $tnTemp -Recurse -Force -ErrorAction SilentlyContinue

if ($tnStandalone) {
  foreach ($s in $script:skipped) { Write-Host "SKIP  $s" -ForegroundColor Yellow }
  Write-Host "`n$($script:cases - $script:failures)/$($script:cases) passed$(if ($script:skipped.Count) { ", $($script:skipped.Count) skipped" })"
  if ($script:failures) { exit 1 }
  exit 0
}
