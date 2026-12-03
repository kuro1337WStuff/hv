<#
.SYNOPSIS
Inspects or preserves the terminal of Windows boot trial 154 on bench A.
.DESCRIPTION
Inspection is read-only. Apply spends one exact ledger decision before a Standard
checkpoint and verifies the saved display before power-off. A partial intent is
never replayed. This command cannot restore a checkpoint or start a guest.
The protected #301 helper verifies trial 153 history using read-only ledger GETs.
Inspection is not offline: unavailable history blocks custody. The spent 154 boot
grant is historical evidence only, never authorization for this command.
.PARAMETER PreviewScriptSha256
Reviewed checkout digest for a read-only inspection before installation.
.PARAMETER Apply
Spend a new custody decision. Requires the installed script in a native elevated console.
.PARAMETER VerifyOff
Verify the completed power-off in a fresh process and write the final custody receipt.
.PARAMETER ApprovalId
ID of the unedited custody decision on ledger issue 13, not the original boot grant.
.PARAMETER InspectionSha256
Digest from the locked inspection. A changed inventory, source or module invalidates it.
.PARAMETER Expires
Exclusive UTC cutoff in yyyy-MM-ddTHH:mm:ssZ format, no more than 24 hours from grant.
#>
#Requires -Version 5.1
[CmdletBinding(DefaultParameterSetName='Inspect')]
param(
    [Parameter(ParameterSetName='Inspect')][switch]$Inspect,
    [Parameter(ParameterSetName='Preview',Mandatory)][ValidatePattern('\A[0-9a-f]{64}\z')][string]$PreviewScriptSha256,
    [Parameter(ParameterSetName='Apply',Mandatory)][switch]$Apply,
    [Parameter(ParameterSetName='Verify',Mandatory)][switch]$VerifyOff,
    [Parameter(ParameterSetName='Inspect')][Parameter(ParameterSetName='Apply',Mandatory)][Parameter(ParameterSetName='Verify',Mandatory)]
    [ValidatePattern('\A[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z\z')][string]$Expires,
    [Parameter(ParameterSetName='Apply',Mandatory)][Parameter(ParameterSetName='Verify',Mandatory)]
    [ValidatePattern('\A[1-9][0-9]{0,18}\z')][string]$ApprovalId,
    [Parameter(ParameterSetName='Apply',Mandatory)][Parameter(ParameterSetName='Verify',Mandatory)]
    [ValidatePattern('\A[0-9a-f]{64}\z')][string]$InspectionSha256
)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'

function Get-153Hash([IO.Stream]$Stream) {
    $sha=[Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($Stream)).Replace('-','').ToLowerInvariant() } finally { $sha.Dispose() }
}
function Get-153TextHash([string]$Text) {
    $s=[IO.MemoryStream]::new([Text.Encoding]::UTF8.GetBytes($Text)); try { Get-153Hash $s } finally { $s.Dispose() }
}
function Get-153Json($Data) { ConvertTo-Json -InputObject $Data -Compress -Depth 6 }
function Open-153Proof([string]$Path,[string]$ProtectedRoot,[string]$Pin) {
    if ($ProtectedRoot) { Assert-WindowsCampaignProtection $Path $ProtectedRoot }
    $stream=Open-WindowsCampaignFile $Path; $handles.Add($stream)
    if ($Pin -and (Get-153Hash $stream) -cne $Pin) { throw "Wrong pinned bytes: $Path" }
}
function Get-153RunnerDeclarations([string]$Path) {
    $tokens=$null; $errors=$null
    $ast=[Management.Automation.Language.Parser]::ParseFile($Path,[ref]$tokens,[ref]$errors)
    if ($errors.Count) { throw 'Cannot parse pinned historical runner.' }
    foreach ($name in 'Assert-CampaignPlain','Assert-InstalledItem','Assert-BenchAbsent','Get-BenchView','Get-BenchGuid','Assert-Post153SavedTree') {
        $decl=@($ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -ceq $name })
        if ($decl.Count -ne 1) { throw "Missing pinned runner declaration: $name" }; $decl[0].Extent.Text
    }
}
function Open-153Source {
    foreach ($leaf in 'campaign.plan','campaign.bound','grant.id',"$run.intent","$run.complete","$run.boot.json","$run.checkpoint.json","$run.mount.json","$run.firmware.json","$run.started.json","$run.console-1.png","$run.console-5.png","$run.console-15.png") {
        Open-153Proof (Join-Path $source $leaf) $source ''
    }
    $c=Get-WindowsCampaignPlan (Join-Path $source 'campaign.plan')
    if (!$c.Post153 -or $c.PlanSha256 -cne $planPin -or $c.ManifestSha256 -cne $manifestPin -or $c.VmId -cne $benchId.ToString() -or
        $c.Rows.Count -ne 1 -or $c.MaxAttempts -ne 1 -or $c.Baseline.ids.Count -ne ($originalCount-1)) { throw 'Not the original one-row trial 154 release.' }
    $row=$c.Rows[0]; $c.Root=$source; $c.Source=$historyRoot; $c.Custody=$historyCustody; $c.GrantId=$bootGrant
    # The grant was already spent. Check the original time window, not live boot authority.
    $c.Issued=ConvertTo-WindowsCampaignTime $bootIssued
    if ($row.trial -ne 154 -or $row.run -cne $run -or $row.gate -cne 'W04' -or $row.issue -ne 219 -or $row.sha256 -cne $isoPin -or
        (Read-WindowsCampaignRecord $c 'grant.id').Text -cne [string]$bootGrant -or (Read-WindowsCampaignRecord $c 'campaign.bound').Text -cne (Get-WindowsCampaignBinding $c)) { throw 'Wrong source row/binding.' }
    # #301 authenticates the retained 153 spend/custody chain and both protected
    # DVDs. Its two historical owner GETs do not authorize a present action.
    Assert-Post153History $c $handles
    if ($c.Issued -lt $c.VerifiedOff) { throw '154 grant predates verified 153 custody.' }
    # History has locked/validated the original 153 plan. Recover the earlier
    # loader path from that exact plan, not from either of the later return DVDs.
    $old=Get-WindowsCampaignPlan (Join-Path $historyRoot 'campaign.plan')
    Open-153Proof $old.Baseline.dvdPath '' $old.Baseline.dvdSha256
    $intent=Read-WindowsCampaignRecord $c "$run.intent"; $complete=Read-WindowsCampaignRecord $c "$run.complete"
    $boot=Read-WindowsCampaignBoot $c $row $bootPin
    if ($intent.Hash -cne $intentPin -or $complete.Hash -cne $completePin) { throw 'Changed original protected spend/completion.' }
    if ($intent.Text -cne (Get-WindowsCampaignIntent $c $row 'none') -or $complete.Text -cne "windows-10-l2-complete-v1 $($intent.Hash) Observed $bootPin $($boot.Effects)`n" -or
        $boot.Parent -cne $c.Baseline.parent -or $boot.Child -cne $cold -or $cold -in $c.Baseline.ids) { throw '154 intent/complete/boot/effects or ancestry changed.' }
    foreach ($at in 5,15) {
        if ((Get-WindowsCampaignFile (Join-Path $source "$run.console-$at.png") $source).Hash -cne $pngPin) { throw '154 terminal PNG changed.' }
    }
    # Read-WindowsCampaignBoot verified the exact receipt (started 21:44:26.3653922Z;
    # finished 21:44:42.2796099Z), every effect and every capture. Keep its UTC
    # finish as the lower bound for a distinct terminal custody decision.
    return @{Plan=$c; OldBaseline=$old.Baseline; Complete=$complete.Hash; Finished=$boot.Finished; Ids=@(@($c.Baseline.ids)+$cold | Sort-Object)}
}
function Assert-153Veto {
    foreach ($dir in $historyRoot,(Join-Path $historyRoot 'media'),$historyCustody,$source,(Join-Path $source 'media'),$reviewRoot,(Join-Path $lane 'lab\media')) { Assert-WindowsCampaignNoStop $dir }
    if ($PreviewScriptSha256) { Assert-BenchAbsent $pf @($custodyLeaf) } else { Assert-WindowsCampaignNoStop $custody }
    Assert-WindowsCampaignNoStop $ops -OperationsRoot
    $evidence=Join-Path $ops 'evidence'
    foreach ($part in '','153','154','154\package','154\package\media') { Assert-WindowsCampaignNoStop ([IO.Path]::Combine($evidence,$part)) }
    Assert-BenchAbsent $sessionRoot @('session.json')
    foreach ($id in $wcSourceRun,$run) {
        Assert-BenchAbsent $lane @('build','runs',$id,'STOP'); Assert-BenchAbsent $lane @('build','runs',$id,'REVOKED')
    }
    $board=Get-WindowsCampaignFile (Join-Path $ops 'windows_l2.json') -Text
    if ($board.Hash -cne $proof.Plan.PolicySha256) { throw 'Original A release/B hold changed.' }
    Assert-WindowsCampaignBoard $proof.Plan $board.Text
}
function Assert-153Store([string[]]$Receipts) {
    Assert-InstalledItem $custody -CampaignRoot
    $expected=@($entry)+@($Receipts | Where-Object { $_ })
    $actual=@([IO.Directory]::GetFileSystemEntries($custody) | ForEach-Object { [IO.Path]::GetFileName($_) })
    if ($actual.Count -ne $expected.Count -or @(Compare-Object $expected $actual -CaseSensitive).Count) { throw 'Unexpected or already spent custody store. Never repair or retry.' }
    foreach ($leaf in $expected) { Assert-WindowsCampaignProtection (Join-Path $custody $leaf) $custody }
}
function Get-153OwnerText([string]$Inspection,[string]$Cutoff) {
    "AUTHORIZE 154 TERMINAL CUSTODY v1: ledger=13 bench=A vm=$benchId plan=$planPin run=$run module=$selfPin inspection=$Inspection operation=$operation expires=$Cutoff; one Standard checkpoint, verify Saved frame then one TurnOff; fresh verify Off only. B held; STOP veto; no retry or boot."
}
function Assert-153Owner($Comment,[datetimeoffset]$Now) {
    if ([long]$ApprovalId -le $bootGrant -or [string]$Comment.id -cne $ApprovalId -or $Comment.user.login -cne 'kuro1337WStuff' -or $Comment.author_association -cne 'OWNER' -or
        $Comment.issue_url -cne 'https://api.github.com/repos/kuro1337WStuff/hv/issues/13' -or $Comment.html_url -cne "https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$ApprovalId" -or
        $Comment.body -isnot [string] -or ![string]::Equals($Comment.body,(Get-153OwnerText $InspectionSha256 $Expires),[StringComparison]::Ordinal) -or
        $Comment.created_at -isnot [string] -or $Comment.created_at -cne $Comment.updated_at) { throw 'Missing distinct, exact, unedited owner authorization on #13.' }
    $issued=ConvertTo-WindowsCampaignTime $Comment.created_at
    if ($issued -le $proof.Finished -or $Now -lt $issued -or $Now -ge $cutoffTime -or $cutoffTime -gt $issued.AddHours(24)) { throw 'Invalid custody authorization window.' }
}
function Assert-153Boundary([switch]$Remote) {
    if ($Remote) {
        if ([long]$ApprovalId -le $bootGrant) { throw 'Missing distinct, exact, unedited owner authorization on #13.' }
        Assert-153Owner (Read-WindowsCampaignOwnerComment ([long]$ApprovalId)) ([datetimeoffset]::UtcNow)
    }
    Assert-153Veto
    if ($ApprovalId -and ([datetimeoffset]::UtcNow -lt $clockStart -or [datetimeoffset]::UtcNow -ge $cutoffTime -or $clock.Elapsed -ge $remaining)) { throw 'Custody authorization expired or clock moved backwards.' }
}
function Get-153PixelHash([byte[]]$Bytes) {
    $size=1024*768*2; if (!$Bytes -or $Bytes.Length -lt $size) { throw 'Incomplete 1024x768 RGB565 evidence.' }
    $s=[IO.MemoryStream]::new($Bytes,$Bytes.Length-$size,$size,$false); try { Get-153Hash $s } finally { $s.Dispose() }
}
function Assert-153SavedFrame($Snap) {
    $ns='root/virtualization/v2'; $sid=Get-BenchGuid $Snap.Id
    $settings=@(Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemSettingData -Filter "ElementName='$checkpointName'" | Where-Object {
        $_.ElementName -ceq $checkpointName -and $_.VirtualSystemType -like '*Snapshot*' -and $_.InstanceID -imatch ('(?:^|[^a-f0-9-])'+[regex]::Escape($sid)+'(?:$|[^a-f0-9-])') })
    if ($settings.Count -ne 1) { throw 'No unique CIM settings for returned Saved checkpoint.' }
    $svc=Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemManagementService
    $pic=Invoke-CimMethod -InputObject $svc -MethodName GetVirtualSystemThumbnailImage -Arguments @{TargetSystem=$settings[0]; WidthPixels=[uint16]1024; HeightPixels=[uint16]768}
    if ($pic.ReturnValue -ne 0 -or $pic.ImageData -isnot [byte[]]) { throw 'Saved terminal thumbnail unavailable.' }
    $observed=Get-153PixelHash $pic.ImageData
    if ($observed -cne $savedPin) { throw 'Saved terminal differs from the independent 154 reference.' }
    return $observed
}
function Assert-153Snapshot($Snap,[string]$Name,[string]$Parent,[string]$State,[string]$Path) {
    if ($Snap.Name -cne $Name -or (Get-BenchGuid $Snap.ParentSnapshotId) -cne $Parent -or [string]$Snap.State -cne $State -or [string]$Snap.SnapshotType -cne 'Standard') { throw 'Checkpoint ancestry/name/state/type changed.' }
    $dvd=@(Get-VMDvdDrive -VMSnapshot $Snap); if ($dvd.Count -ne 1 -or $dvd[0].Path -ine $Path) { throw 'Checkpoint DVD mismatch.' }
}
function Get-153View([string]$State,[string]$Saved,[switch]$Pending) {
    $view=Get-BenchView $State $media '' -FirstBoot
    if ($view.VM.ConfigurationLocation.TrimEnd('\') -ine (Join-Path $vmStore $benchName)) { throw 'Not the original VM configuration location.' }
    Assert-Post153SavedTree $view $proof.Plan.Baseline
    $snaps=@{}; $inventory=@(@(foreach ($s in $view.Snaps) {
        $id=Get-BenchGuid $s.Id; if ((Get-BenchGuid $s.VMId) -cne $benchId.ToString()) { throw 'Foreign snapshot.' }; $snaps.Add($id,$s)
        if ($id -in $proof.Ids) { [pscustomobject][ordered]@{id=$id; parent=([string]$s.ParentSnapshotId).ToLowerInvariant(); name=[string]$s.Name; state=[string]$s.State; type=[string]$s.SnapshotType} }
    }) | Sort-Object id)
    $edges=(@($inventory | ForEach-Object { "$($_.id)|$($_.parent)|$($_.state)" }) -join "`n")+"`n"
    if ((Get-153TextHash $edges) -cne $treePin) { throw 'Original 24-node parent/state tree changed.' }
    $named=@($view.Snaps | Where-Object Name -eq $checkpointName)
    $parent=Get-BenchGuid $view.VM.ParentSnapshotId
    if ($inventory.Count -ne $originalCount -or ($inventory.id -join ',') -cne ($proof.Ids -join ',')) { throw 'Original 24 checkpoint identities changed.' }
    Assert-153Snapshot $snaps[$proof.Plan.Baseline.savedParent] "Windows campaign before $wcSourceRun" $proof.OldBaseline.parent 'Off' $proof.OldBaseline.dvdPath
    Assert-153Snapshot $snaps[$cold] "Windows campaign before $run" $proof.Plan.Baseline.parent 'Off' $proof.Plan.Baseline.dvdPath
    $observedSaved=$null
    if ($Saved) {
        if ($Saved -in $proof.Ids) { throw 'Saved identity is not new.' }
        if ($Pending -and $snaps.Count -eq $originalCount -and !$named.Count -and $parent -cin $cold,$Saved) { return $null }
        if ($snaps.Count -ne ($originalCount+1) -or $named.Count -ne 1 -or $parent -cne $Saved -or (Get-BenchGuid $named[0].Id) -cne $Saved) { throw 'Changed Saved identity or 25-ID inventory.' }
        Assert-153Snapshot $named[0] $checkpointName $cold 'Saved' $media
        $observedSaved=Assert-153SavedFrame $named[0]
    } elseif ($snaps.Count -ne $originalCount -or $named.Count -or $parent -cne $cold) { throw 'Expected untouched Running/A/24 baseline.' }
    if ($State -ceq 'Running') {
        $frame=Get-HvConsoleFrame -VmId $benchId
        if ($frame.VmId -ne $benchId -or $frame.Width -ne 1024 -or $frame.Height -ne 768 -or $frame.ImageData -isnot [byte[]] -or (Get-153PixelHash $frame.ImageData) -cne $livePin) { throw 'Live terminal differs from original 154 PNG.' }
    }
    $inspection=[ordered]@{stage=$stage; inspected_state='Running'; vm=$benchId.ToString(); run=$run; source_plan_sha256=$planPin; source_boot_sha256=$bootPin; source_complete_sha256=$proof.Complete; module_sha256=$selfPin;
        operation=$operation; original_parent=$proof.Plan.Baseline.parent; saved_parent=$cold; dvd_id=[string]$view.DVD.Id; iso_sha256=$isoPin; console_png_sha256=$pngPin;
        live_rgb565_sha256=$livePin; expected_saved_rgb565_sha256=$savedPin; original_inventory=$inventory}
    $digest=Get-153TextHash (Get-153Json $inspection)
    if ($InspectionSha256 -and $InspectionSha256 -cne $digest) { throw 'Original inventory, frame or inspected binding changed.' }
    return @{VM=$view.VM; Digest=$digest; Inspection=$inspection; Ids=@($snaps.Keys | Sort-Object); ObservedSaved=$observedSaved}
}
function New-153Intent($View) {
    $r=New-153Record 'intent'; $r.inspection_json=Get-153Json $View.Inspection; return $r
}
function New-153Record([string]$Phase) {
    return [ordered]@{stage=$stage;phase=$Phase;vm=$benchId.ToString();run=$run;source_plan_sha256=$planPin;source_boot_sha256=$bootPin;source_complete_sha256=$proof.Complete;
        module_sha256=$selfPin;inspection_sha256=$InspectionSha256;approval_id=$ApprovalId;expires=$Expires;operation=$operation;saved_parent=$cold;live_rgb565_sha256=$livePin;expected_saved_rgb565_sha256=$savedPin}
}
function Write-153Record($Record) {
    $phase=$Record.phase; if ($phase -cnotin 'intent','saved','poweroff','off') { throw 'Unknown receipt phase.' }
    $path=Join-Path $custody "$phase.json"; $bytes=[Text.Encoding]::UTF8.GetBytes((Get-153Json $Record))
    $f=[IO.File]::Open($path,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
    try { $f.Write($bytes,0,$bytes.Length); $f.Flush($true) } finally { $f.Dispose() }
    $pin=Get-153TextHash (Get-153Json $Record); Open-153Proof $path $custody $pin; return $pin
}
function Read-153Record([string]$Phase) {
    $path=Join-Path $custody "$Phase.json"; Open-153Proof $path $custody ''; Get-WindowsCampaignFile $path $custody -Text
}
function New-153SavedRecord([string]$Phase,$View,[string]$Saved,[string]$Intent) {
    $r=New-153Record $Phase; $r.saved_checkpoint=$Saved; $r.checkpoint_ids=$View.Ids; $r.intent_sha256=$Intent; $r.observed_saved_rgb565_sha256=$View.ObservedSaved; return $r
}
function Invoke-153Apply {
    Assert-153Store @(); Assert-153Boundary -Remote; $v=Get-153View 'Running' ''; Assert-153Boundary
    $intent=Write-153Record (New-153Intent $v)
    Assert-153Store @('intent.json'); Assert-153Boundary -Remote; $v=Get-153View 'Running' ''; Assert-153Boundary
    $returned=@(Checkpoint-VM -VM $v.VM -SnapshotName $checkpointName -Passthru -Confirm:$false)
    if ($returned.Count -ne 1 -or (Get-BenchGuid $returned[0].VMId) -cne $benchId.ToString()) { throw 'Uncorroborated checkpoint return; intent spent.' }
    $saved=Get-BenchGuid $returned[0].Id; if ($saved -in $proof.Ids) { throw 'Returned existing checkpoint.' }
    $watch=[Diagnostics.Stopwatch]::StartNew()
    do {
        Assert-153Boundary; $v=Get-153View 'Running' $saved -Pending
        if ($watch.Elapsed.TotalSeconds -ge 30) { throw 'Saved checkpoint did not propagate in time. No poweroff.' }
        if (!$v) { Start-Sleep -Milliseconds 250 }
    } until ($v)
    $receipt=Write-153Record (New-153SavedRecord 'saved' $v $saved $intent)
    Assert-153Store @('intent.json','saved.json'); Assert-153Boundary -Remote; $v=Get-153View 'Running' $saved; Assert-153Boundary
    Stop-VM -VM $v.VM -TurnOff -Force -Confirm:$false
    $v=Get-153View 'Off' $saved; Assert-153Boundary
    $r=New-153SavedRecord 'poweroff' $v $saved $intent; $r.saved_receipt_sha256=$receipt; $r.state='Off'; $r.observed_utc_ticks=[datetime]::UtcNow.Ticks.ToString(); $r.apply_pid=$PID
    $pin=Write-153Record $r; [pscustomobject]@{Action='PowerOffObserved';ReceiptSha256=$pin;Saved=$saved;FreshVerificationRequired=$true}
}
function Invoke-153Verify {
    Assert-153Store @('intent.json','saved.json','poweroff.json'); Assert-153Boundary -Remote
    $intent=Read-153Record 'intent'; $receipt=Read-153Record 'saved'; $power=Read-153Record 'poweroff'; $prior=ConvertFrom-Json $power.Text
    $start=[Diagnostics.Process]::GetCurrentProcess().StartTime.ToUniversalTime().Ticks
    if ($prior.observed_utc_ticks -isnot [string] -or $prior.observed_utc_ticks -cnotmatch '\A[1-9][0-9]{17}\z' -or [long]$prior.observed_utc_ticks -ge $start -or
        [long]$prior.observed_utc_ticks -lt $cutoffTime.AddHours(-24).UtcDateTime.Ticks -or [long]$prior.observed_utc_ticks -ge $cutoffTime.UtcDateTime.Ticks -or $prior.apply_pid -eq $PID) { throw 'Fresh native process started after observed poweroff required.' }
    $saved=Get-BenchGuid $prior.saved_checkpoint; $v=Get-153View 'Off' $saved
    $r=New-153SavedRecord 'poweroff' $v $saved $intent.Hash; $r.saved_receipt_sha256=$receipt.Hash; $r.state='Off'; $r.observed_utc_ticks=$prior.observed_utc_ticks; $r.apply_pid=$prior.apply_pid
    if ($intent.Text -cne (Get-153Json (New-153Intent $v)) -or $receipt.Text -cne (Get-153Json (New-153SavedRecord 'saved' $v $saved $intent.Hash)) -or $power.Text -cne (Get-153Json $r)) { throw 'Broken custody receipt chain.' }
    Assert-153Boundary; $r.phase='off'; $r.poweroff_receipt_sha256=$power.Hash; $r.verified_utc=[datetime]::UtcNow.ToString('o'); $r.verify_pid=$PID
    $pin=Write-153Record $r; [pscustomobject]@{Action='VerifiedOff';ReceiptSha256=$pin;Saved=$saved;CheckpointIds=$v.Ids}
}

# Fixed release, not an enrollment table. The boot grant authorizes no custody.
$benchName='HV-SVM-L1-A'; $benchId=[guid]'af1b9ae6-ff90-4d62-9aab-43cb3794bf97'; $run='51b3e55f22a74d97bb48af428e1ca000'; $cold='fb96cd1b-4f79-4fdb-a562-d046f0158f4b'
$stage='154-preserve-v1'; $originalCount=24; $bootGrant=7392186820L; $bootIssued='2026-12-03T21:02:15Z'
$operation='checkpoint-standard-once-verify-saved-turnoff-once'; $checkpointName='W04 trial 154 preserved terminal'
$planPin='78f481a168565dfccb25d66326bb30169533c2371313d8f55b939e3c452e4643'; $manifestPin='5e63044a5ba91d5a877895afd56f5ce013adf38781d22d69191675278a1c0fa8'
$isoPin='6069123c509e2ed2a1362f50b15b0814a14a74160e2b19bd8d455b214f5d9cb5'; $bootPin='e5eb95c4af19893954c7ba41b9a03187a67edd6576ca960a52377c1149446bc7'; $pngPin='9814a1718586686ecafa45bfcd8f5032bd839bf08cbcfdbe21bba4ae2861bbea'
$intentPin='518aeadfdc57f6028c119cc4f9045150fed63833f998c2c4ac395bd6c9e8d558'; $completePin='7df393ee8c7c04fa342f92a266efaad957b8c58ec6b54f62449a35f6efc1052a'
# Independent expected planes from the published, hash-pinned original 15-second PNG:
# top-down little-endian R5:G6:B5; for Saved halve each quantized channel separately.
# The Saved value is a prediction, NOT a historic or live Saved observation.
$livePin='306c29ce8de86aa7df3ef8ad7116126d8cd6442d78a48d8d6cc3cfb8ddf5392a'; $savedPin='3043f2c46eb67d5e7806be4f29e4252dcd45b72a6bddf04cb09854cbe62d357c'
$treePin='172930ef45800f832435b53d35ac83a2fb053551da5e4941aa421a87c4a2d486'
$pf=[Environment]::GetFolderPath('ProgramFiles'); $custodyLeaf='HvWindowsBootCustody-A-154'; $entry='Invoke-W04TerminalCustody.ps1'
$source=Join-Path $pf 'HvWindowsBootCampaign-A-Post153'; $custody=Join-Path $pf $custodyLeaf; $reviewRoot=Join-Path $pf 'HvWindowsBootReview-A-154'
$media=Join-Path $source "media\$isoPin.iso"; $vmStore=Join-Path $pf "HvLabMachine-$benchName"
$ops='C:\Users\Loki\projects\hv-operations'; $lane='C:\Users\Loki\projects\hv-lane-a'
if ($PSVersionTable.PSEdition -cne 'Desktop' -or $PSVersionTable.PSVersion.Major -ne 5 -or $PSVersionTable.PSVersion.Minor -ne 1 -or ![Environment]::Is64BitProcess) { throw 'Use native x64 Windows PowerShell 5.1.' }
if (!$PreviewScriptSha256 -and $PSCommandPath -ine (Join-Path $custody $entry)) { throw 'Use the fixed installed script; only explicit pre-install preview accepts a checkout.' }
if ($Apply -or $VerifyOff) {
    $identity=[Security.Principal.WindowsIdentity]::GetCurrent(); $principal=[Security.Principal.WindowsPrincipal]::new($identity)
    if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -or $identity.Owner.Value -notin 'S-1-5-18','S-1-5-32-544' -or $Host.Name -ne 'ConsoleHost' -or ![Environment]::UserInteractive -or [Console]::IsInputRedirected) { throw 'Use an already elevated native foreground console with a protected receipt owner.' }
}
$env:Path="$([Environment]::GetFolderPath('Windows'))\System32;$PSHOME"; $env:PSModulePath="$PSHOME\Modules"
Import-Module "$PSHOME\Modules\Hyper-V\2.0.0.0\Hyper-V.psd1"; Import-Module "$PSHOME\Modules\CimCmdlets\CimCmdlets.psd1"
$handles=[Collections.Generic.List[IDisposable]]::new(); $lease=$null; $mutex=$null; $owned=$false
try {
    # Verify bytes while holding non-write/non-delete handles, before evaluating any original code.
    $helper=Join-Path $source 'WindowsBootCampaign.ps1'; $bootstrap=[IO.File]::Open($helper,'Open','Read','Read'); $handles.Add($bootstrap)
    if ((Get-153Hash $bootstrap) -cne '54b341eb2b2479cb51f3da1ffd7335ea119cf5170ab0f5f13cb2efc1e975256c') { throw 'Wrong installed #301 campaign helper.' }
    # Evaluate the checked handle itself before relying on the helper's
    # canonical-path/single-link and ACL checks for this entire installation.
    $bootstrap.Position=0; $reader=[IO.StreamReader]::new($bootstrap,[Text.UTF8Encoding]::new($false,$true),$true,4096,$true)
    try { . ([scriptblock]::Create($reader.ReadToEnd())) } finally { $reader.Dispose() }
    $manifest=Join-Path $source 'code.manifest'; Open-153Proof $manifest $source $manifestPin
    $lines=(Get-WindowsCampaignFile $manifest $source -Text).Text.Split("`n"); if ($lines.Count -ne 4 -or $lines[3] -cne '') { throw 'Wrong code manifest shape.' }
    for ($i=0;$i -lt 3;++$i) {
        $name=$wcScripts[$i]; if ($lines[$i] -cnotmatch ('\A([0-9a-f]{64})  '+[regex]::Escape($name)+'\z')) { throw 'Wrong code manifest entry.' }
        Open-153Proof (Join-Path $source $name) $source $Matches[1]
    }
    . ([scriptblock]::Create(((Get-153RunnerDeclarations (Join-Path $source 'Invoke-WindowsBootCampaign.ps1')) -join "`n")))
    . (Join-Path $source 'HvConsole.ps1'); Assert-InstalledItem $source -CampaignRoot
    $roots=Get-Post153Roots; $historyRoot=$roots.Source; $historyCustody=$roots.Custody
    if ($source -cne $roots.Next) { throw 'Not the fixed installed #301 sibling.' }
    if ($PreviewScriptSha256) {
        Assert-BenchAbsent $pf @($custodyLeaf); Open-153Proof $PSCommandPath '' $PreviewScriptSha256; $selfPin=$PreviewScriptSha256
    } else {
        Assert-InstalledItem $custody -CampaignRoot; Open-153Proof $PSCommandPath $custody ''; $selfPin=(Get-WindowsCampaignFile $PSCommandPath $custody).Hash
    }
    $sessionRoot=Join-Path $pf ('HvLabSession-'+(Get-153TextHash $lane.ToLowerInvariant()).Substring(0,20)); $leasePath=Join-Path $sessionRoot 'active.lock'; Assert-CampaignPlain $leasePath
    $lease=[IO.File]::Open($leasePath,'Open','Read','None'); $mutex=[Threading.Mutex]::new($false,"Global\HvQueue-$benchName")
    try { $owned=$mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $owned=$true; throw 'Abandoned A mutex.' }; if (!$owned) { throw 'A mutex busy.' }
    $cpu=@(Get-CimInstance -ClassName Win32_Processor); if (!$cpu.Count -or @($cpu | Where-Object Manufacturer -ne 'AuthenticAMD').Count) { throw 'Expected AMD SVM host.' }
    $proof=Open-153Source; $clock=[Diagnostics.Stopwatch]::StartNew(); $clockStart=[datetimeoffset]::UtcNow
    if ($Expires) { $cutoffTime=ConvertTo-WindowsCampaignTime $Expires; $remaining=$cutoffTime-$clockStart; if ($remaining.TotalSeconds -le 0 -or $remaining.TotalHours -gt 24) { throw 'Select a current expiry at most 24 hours away.' } }
    if ($Apply) { Invoke-153Apply } elseif ($VerifyOff) { Invoke-153Verify } else {
        if (!$PreviewScriptSha256) { Assert-153Store @() }; Assert-153Boundary; $v=Get-153View 'Running' ''; Assert-153Boundary
        $text=if ($Expires) { Get-153OwnerText $v.Digest $Expires } else { $null }
        $action=if ($PreviewScriptSha256) { 'PreinstallPreviewOnly' } else { 'InspectOnly' }
        [pscustomobject]@{Action=$action;Authorized=$false;InspectionSha256=$v.Digest;Inspection=$v.Inspection;OwnerText=$text}
    }
} finally { if ($owned) { $mutex.ReleaseMutex() }; if ($mutex) { $mutex.Dispose() }; if ($lease) { $lease.Dispose() }; foreach ($file in $handles) { $file.Dispose() } }
