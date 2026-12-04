# Extends the isolated owner-copy drill. The test scene lives only in its copied show.
$script:ZoomDrillSceneId = 'custom-qa-zoom-scene'

function Add-ZoomDrillScene([string]$CopiedPreferences) {
  $prefs = Get-Content -LiteralPath $CopiedPreferences -Raw | ConvertFrom-Json
  if (@($prefs.CustomScenes | Where-Object Id -eq $script:ZoomDrillSceneId).Count) { throw 'Test scene ID is already in use.' }
  $scene = @{ Id = $script:ZoomDrillSceneId; Name = 'QA guest and slides'; Layout = 'speaker-slides'; Routes = @(
    @{ Id = 'qa-speaker'; WorkspaceAuthored = $true; Mode = 'active-speaker'; AudioRole = 'mix'; RectX = 0; RectY = 0; RectWidth = 0.5; RectHeight = 1; ZIndex = 0 },
    @{ Id = 'qa-slides'; WorkspaceAuthored = $true; Mode = 'screen-share'; AudioRole = 'audience'; RectX = 0.5; RectY = 0; RectWidth = 0.5; RectHeight = 1; ZIndex = 1; FitMode = 'fit' }
  ) }
  $prefs.CustomScenes = @($prefs.CustomScenes) + $scene
  Write-DrillJsonFile -Path $CopiedPreferences -Value $prefs -Depth 80
}

function Assert-ZoomDrillBots([object[]]$People, [string[]]$Allowed) {
  if (!$Allowed.Count -or @($People | Where-Object { !$_.isMe -and $_.name -notin $Allowed }).Count) {
    throw 'The bot-only drill requires a roster containing only the receiver and known bots.'
  }
}

function Get-ZoomDrillGuestSlots([object[]]$Guests, [object[]]$Inputs) {
  $free = @($Inputs | Where-Object { $_.kind -eq 'Unassigned' })
  $choices = foreach ($guest in $Guests) {
    $sourceId = "zoom:" + $guest.id
    $existing = $Inputs | Where-Object { $_.sourceId -eq $sourceId } |
      Sort-Object inShow -Descending | Select-Object -First 1
    [pscustomobject]@{ Guest = $guest; SourceId = $sourceId; Input = $existing }
  }
  # Prefer the bots already in the show, then bots assigned elsewhere on the desk.
  $selected = @(@($choices | Where-Object { $_.Input.inShow }) +
    @($choices | Where-Object { $_.Input -and !$_.Input.inShow }) +
    @($choices | Where-Object { !$_.Input }) | Select-Object -First 2)
  if ($selected.Count -lt 2) { throw 'This test needs two eligible camera bots.' }
  if (@($selected | Where-Object { !$_.Input }).Count -gt $free.Count) {
    throw 'No free test input for a camera bot.'
  }
  $next = 0
  foreach ($choice in $selected) {
    $inputSlot = $choice.Input
    if (!$inputSlot) { $inputSlot = $free[$next]; $next++ }
    [pscustomobject]@{ Guest = $choice.Guest; SourceId = $choice.SourceId; Slot = [int]$inputSlot.slot
      Assign = !$choice.Input; Enable = !$choice.Input -or !$inputSlot.inShow }
  }
}

function Test-ZoomDrillScene([string[]]$Allowed, [scriptblock]$Capture) {
  $snapshot = (Get-TnEnvelope).snapshot
  $people = @(Get-TnPeople $snapshot)
  Assert-ZoomDrillBots $people $Allowed
  $eligibleIds = @($snapshot.participants | Where-Object { !$_.muted -and !$_.directorExcluded -and $_.role -ne 'host' } | ForEach-Object { $_.userId })
  $guests = @(Get-TnEligiblePeople $people | Where-Object { $_.id -in $eligibleIds })
  if ($guests.Count -lt 2) { throw 'This test needs two unmuted camera bots eligible for the director.' }
  $bindings = @(Get-ZoomDrillGuestSlots $guests (Get-TnState).inputs)
  foreach ($binding in $bindings) {
    if ($binding.Assign) { $null = Invoke-TnAction 'input.assign' @($binding.Slot, $binding.SourceId) }
    if ($binding.Enable) { $null = Invoke-TnAction 'input.inShow.set' @($binding.Slot, $true) }
  }
  $prior = (Get-TnState).nativeActiveSceneId
  $null = Invoke-TnAction 'scene.select' @($script:ZoomDrillSceneId)
  if (!(Wait-TnUntil 15 { (Get-TnState).canTake }) -or (Get-TnState).nativeActiveSceneId -ne $prior) { throw 'Cue failed or changed Program.' }
  Add-TnStep 'Zoom scene cue' 'PASS' 'Cued speaker and slides together. Program remained on its previous scene.'
  $null = Invoke-TnAction 'transport.take' @()
  if (!(Wait-TnUntil 15 { (Get-TnState).nativeActiveSceneId -eq $script:ZoomDrillSceneId })) { throw 'Zoom test scene did not reach Program.' }
  foreach ($binding in $bindings) {
    $guestId = [string]$binding.Guest.id
    $null = Invoke-TnAction 'zoom.speaker.hold' @($guestId)
    if (!(Wait-TnUntil 12 {
      $s = (Get-TnEnvelope).snapshot
      $s.speakerControl.heldGuest -eq $guestId -and $s.speakerControl.directedSpeaker -eq $guestId -and
      @($s.programSourceAdmission.sources | Where-Object { $_.sourceId -in @($guestId, "zoom:$guestId") -and $null -ne $_.actualFrameId }).Count -gt 0
    })) { throw 'The requested bot did not supply the directed Program frame.' }
    $c = & $Capture ("speaker-" + $guestId)
    if (!$c.Screenshot) { throw 'Could not capture the directed shot from NDI Program.' }
    Add-TnStep 'Zoom speaker hold' 'PASS' 'The chosen bot supplied a Program frame. NDI Program was captured.' $c.Screenshot
  }
  $null = Invoke-TnAction 'zoom.speaker.follow' @()
  if (!(Wait-TnUntil 10 { $s = (Get-TnEnvelope).snapshot.speakerControl; $null -ne $s -and !$s.heldGuest })) { throw 'Release did not return to automatic direction.' }
  Add-TnStep 'Zoom speaker release' 'PASS' 'Native speaker director released the manual hold.'
  $s = (Get-TnEnvelope).snapshot
  $sharer = @($s.participants | Where-Object { $_.sharingScreen -and $_.displayName -in $allowed }) | Select-Object -First 1
  if (!$sharer) { Add-TnStep 'Zoom guest slides' 'UNVERIFIED' 'No known bot was sharing a screen during the live test.'; return }
  $expected = 'share:' + $sharer.userId
  if (!(Wait-TnUntil 10 {
    $s = (Get-TnEnvelope).snapshot
    $s.screenShare.liveFrameKey -eq $expected -and @($s.programSourceAdmission.sources | Where-Object { $_.sourceId -eq $expected -and $null -ne $_.actualFrameId }).Count -gt 0
  })) { throw 'The roster reported a sharing bot but Program did not admit a slide frame.' }
  $c = & $Capture 'zoom-slides'
  if (!$c.Screenshot) { throw 'Could not capture the slide from NDI Program.' }
  Add-TnStep 'Zoom guest slides' 'PASS' 'Zoom share and speaker layers on Program, captured on NDI.' $c.Screenshot
}
