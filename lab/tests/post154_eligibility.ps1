#Requires -Version 5.1
# An ordinary Windows host, no optional modules, network, installed runner or VM.
$ErrorActionPreference='Stop'; Set-StrictMode -Version Latest
$lab=Split-Path -Parent $PSScriptRoot
. (Join-Path $lab 'WindowsBootCampaign.ps1')
# Load declarations, NOT the installation/VM entry point, even on a Hyper-V host.
$tokens=$null; $errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $lab 'Invoke-WindowsBootCampaign.ps1'),[ref]$tokens,[ref]$errors)
if ($errors.Count) { throw $errors[0] }
foreach ($fn in $ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] }) { . ([scriptblock]::Create($fn.Extent.Text)) }
function Check([bool]$Ok,[string]$Why) { if (!$Ok) { throw "Fixture check failed: $Why" } }
function Refuses([string]$Case,[scriptblock]$Action) {
    try { $null=& $Action } catch { return }; throw "Accepted ineligible fixture: $Case"
}
$utf8=[Text.UTF8Encoding]::new($false,$true)
$temp=[IO.Path]::Combine([IO.Path]::GetTempPath(),'hv-post154-'+[guid]::NewGuid().ToString('N'))
function FixturePath([string]$Path) {
    if (![IO.Path]::GetFullPath($Path).StartsWith($temp+'\',[StringComparison]::OrdinalIgnoreCase)) { throw "Outside fixture: $Path" }
}
function Put([string]$Path,[string]$Text) { FixturePath $Path; [IO.File]::WriteAllText($Path,$Text,$utf8) }
function Digest([byte[]]$Bytes) {
    $sha=[Security.Cryptography.SHA256]::Create(); try { [BitConverter]::ToString($sha.ComputeHash($Bytes)).Replace('-','').ToLowerInvariant() } finally { $sha.Dispose() }
}
function HashText([string]$Text) { Digest ($utf8.GetBytes($Text)) }
function Json($Data) { ConvertTo-Json -InputObject $Data -Depth 6 -Compress }
function WriteJson([string]$Path,$Data) { $text=Json $Data; Put $Path $text; HashText $text }
function FixtureDir([string]$Leaf) { $path=Join-Path $temp $Leaf; FixturePath $path; [IO.Directory]::CreateDirectory($path).FullName }
function Image([string]$Root,[string]$Text) { $pin=HashText $Text; Put (Join-Path $Root "media\$pin.iso") $Text; $pin }
function Manifest([string]$Root) {
    $text=''; foreach ($name in $wcScripts) {
        $body="# disposable data $([IO.Path]::GetFileName($Root))/$name"; Put (Join-Path $Root $name) $body; $text+="$(HashText $body)  $name`n"
    }; Put (Join-Path $Root 'code.manifest') $text; HashText $text
}
function Get-Post153Roots { $script:paths153 }
function Get-Post154Roots { $script:paths154 }
function Assert-WindowsCampaignProtection([string]$Path,[string]$Root) {
    FixturePath $Root; FixturePath $Path; Assert-WindowsCampaignPlainPath $Path
    if ($Path -cne $Root -and !$Path.StartsWith($Root+'\',[StringComparison]::Ordinal)) { throw 'Wrong fixture root.' }
}
function Read-WindowsCampaignOwnerComment([long]$Id) { if (!$comments.ContainsKey($Id)) { throw 'Unexpected simulated ledger ID.' }; $comments[$Id] }
function Comment([long]$Id,[string]$Body,[string]$At) {
    @{id=$Id;body=$Body;user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';
      html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$Id";created_at=$At;updated_at=$At}
}
# #301's full protected 153 spend/Off reader has its own native control in
# post153_package_test. Supply its authenticated result here rather than opening
# an installed loader path or weakening any input reader of the new generation.
function Assert-Post153History($C,$Handles) {
    Check ($C.Root -ceq $paths154.Source -and $C.Source -ceq $paths153.Source -and $C.Custody -ceq $paths153.Custody) 'v3 ancestor/source roots'
    $C.OriginalBaseline=$script:oldBase; $C.VerifiedOff=$clockZero.AddMinutes(-1)
    $s=Open-Post153Input $Handles $C.Root ("media\"+$C.Rows[0].iso)
    Check ((Get-FileHash -InputStream $s).Hash.ToLowerInvariant() -ceq $C.Rows[0].sha256) 'v3 retained image'
}
# Single clock anchor. All event and decision times, including hostile ordering,
# are derived from it; no sleeps, races against an expiry, or expired fixed date.
$clockZero=[datetimeoffset]::UtcNow.AddHours(-2)
function At([int]$Min) { $clockZero.AddMinutes($Min).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'") }
function Precise([int]$Min) { $clockZero.AddMinutes($Min).UtcDateTime.ToString('o') }
function Snapshot($Id,$Parent,$Name,$State) { [pscustomobject]@{Id=$Id;ParentSnapshotId=$Parent;Name=$Name;State=$State;SnapshotType='Standard';VMId=$benchId} }
function PutSourceBoot {
    $r=$wc154Run; $at=Precise 4; $base=@{parent=$saved153;child=$wc154Child}; $frames=@(); $effects=@()
    foreach ($sec in 1,5,15) {
        $leaf="$r.console-$sec.png"; $capture=if ($sec -eq 1) { 'fixture earlier capture' } else { 'fixture identical terminal capture' }
        Put (Join-Path $paths154.Source $leaf) $capture; $frames+=@{file=$leaf;utc=$at;sha256=(HashText $capture)}
    }
    foreach ($phase in 'checkpoint','mount','firmware','started','boot') {
        $data=$base.Clone(); if ($phase -in 'started','boot') { $data.state='Running';$data.startUtc=Precise 3 }
        if ($phase -ceq 'boot') { $data.iso="$wcCaller.iso"; $data.console=$frames }
        $hash=WriteJson (Join-Path $paths154.Source "$r.$phase.json") ([ordered]@{run=$r;trial=154;vm=$wcVm;media=$wcCaller;phase=$phase;utc=$at;data=$data})
        if ($phase -ceq 'boot') { $script:wc154Boot=$hash } else { $effects+=$hash }
    }
    $bind="windows-10-l2-bound-v1 $wc154Plan $wc154Manifest $wc154Grant $wcVm`n"; Put (Join-Path $paths154.Source 'campaign.bound') $bind
    Put (Join-Path $paths154.Source 'grant.id') ([string]$wc154Grant)
    $intent="windows-10-l2-intent-v1 $wc154Plan $wc154Grant 154 $r 219 W04 $wcCaller prior=none`n"
    Put (Join-Path $paths154.Source "$r.intent") $intent; $script:wc154Intent=HashText $intent
    $complete="windows-10-l2-complete-v1 $wc154Intent Observed $wc154Boot $($effects -join ' ')`n"
    Put (Join-Path $paths154.Source "$r.complete") $complete; $script:wc154Complete=HashText $complete
}
# Independent writer follows #310 New-153Record/New-153SavedRecord field order
# and types, including the inspection JSON *string* and separate observed plane.
# Re-link after a mutation: refusal must not merely detect a stale outer hash.
function PutCustody([string]$Fault='') {
    $digests=@{}
    foreach ($phase in 'intent','saved','poweroff','off') {
        $r=[ordered]@{stage='154-preserve-v1';phase=$phase;vm=$wcVm;run=$wc154Run;source_plan_sha256=$wc154Plan;source_boot_sha256=$wc154Boot;source_complete_sha256=$wc154Complete;
            module_sha256=$wc154Module;inspection_sha256=$wc154Inspection;approval_id=[string]$custodyId;expires=$cutoff;operation=$operation;saved_parent=$wc154Child;live_rgb565_sha256=$wc154Live;expected_saved_rgb565_sha256=$wc154Saved}
        if ($phase -ceq 'intent') { $r.inspection_json=$inspection }
        else {
            $r.saved_checkpoint=$saved154; $r.checkpoint_ids=$ids25; $r.intent_sha256=$digests.intent; $r.observed_saved_rgb565_sha256=$wc154Saved
            if ($Fault -ceq "observed-$phase") { $r.observed_saved_rgb565_sha256=$wc154Live }
            if ($Fault -ceq 'no-observation') { $r.Remove('observed_saved_rgb565_sha256') }
        }
        if ($phase -in 'poweroff','off') { $r.saved_receipt_sha256=$digests.saved; $r.state='Off'; $r.observed_utc_ticks=$clockZero.AddMinutes(12).UtcDateTime.Ticks.ToString(); $r.apply_pid=101 }
        if ($phase -ceq 'off') {
            $r.poweroff_receipt_sha256=$digests.poweroff; $r.verified_utc=Precise 13; $r.verify_pid=102
            if ($Fault -ceq 'same-process') { $r.verify_pid=$r.apply_pid }
            if ($Fault -ceq 'backdated') { $r.verified_utc=Precise 11 }
            if ($Fault -ceq 'wrong-inventory') { $r.checkpoint_ids=@($ids25[1..24])+$ids25[0] }
            if ($Fault -ceq 'old-format') { $r.stage='153-preserve-v1'; $r.run=$wcSourceRun }
        }
        $data=Json $r
        if ($Fault -ceq 'duplicate-field' -and $phase -ceq 'off') { $data='{"state":"Running",'+$data.Substring(1) }
        Put (Join-Path $paths154.Custody "$phase.json") $data; $digests[$phase]=HashText $data
    }; $digests.off
}
function TryCustody([string]$Off,[string]$Reused='') {
    $p=$c.Clone(); $p.Off=$Off
    if ($Reused -ceq 'campaign') { $p.Campaign=$historicalRun }
    if ($Reused -ceq 'row') { $p.Rows=@($c.Rows[0].Clone()); $p.Rows[0].run=$historicalRun }
    $h=[Collections.Generic.List[IDisposable]]::new(); try { Assert-Post154Custody $p $h $clockZero.AddMinutes(4) } finally { foreach ($f in $h) { $f.Dispose() } }
}
function OpenFixture([string]$Root=$paths154.Next,[string]$Pin=$planPin) {
    $h=[Collections.Generic.List[IDisposable]]::new(); try { Open-WindowsBootCampaign $Root $board $ops $Pin $wcVm $h } finally { foreach ($f in $h) { $f.Dispose() } }
}
function ChangeText([string]$Case,[string]$Path,[string]$Value,[scriptblock]$Action) {
    FixturePath $Path; $prior=[IO.File]::ReadAllText($Path)
    try { Put $Path $Value; Refuses $Case $Action } finally { Put $Path $prior }
}
try {
    $ancestor=FixtureDir 'original153'; $priorCustody=FixtureDir 'custody153'; $source=FixtureDir 'spent154'; $custody=FixtureDir 'custody154'; $next=FixtureDir 'successor'; $ops=FixtureDir 'board'; $vmStore=FixtureDir 'vm-config'
    foreach ($sub in 'original153\media','spent154\media','successor\media','vm-config\HV-SVM-L1-A') { $null=FixtureDir $sub }
    $paths153=@{Source=$ancestor;Custody=$priorCustody;Next=$source}; $paths154=@{Source=$source;Custody=$custody;Next=$next}
    Check ($wcDevice -ceq '06272053c598cf359b86e36208fa206dc07d2e02829bd259ccb4d254bb3d73d6' -and $wcCaller -ceq '6069123c509e2ed2a1362f50b15b0814a14a74160e2b19bd8d455b214f5d9cb5') 'wrong source-device or spent caller anchor'
    Check ($wc154Module -ceq '84be49614430ffab0bfb62619fe4e59fc7f63ef0f338c47a73cd874697d903ce' -and $wc154Inspection -ceq '710cf4ea95b7219a716a3938f086dcc54a0131b5d37c35dc49672d27a176698c') 'wrong #310 anchors'
    Check ($wc154Tree -ceq '172930ef45800f832435b53d35ac83a2fb053551da5e4941aa421a87c4a2d486' -and $wc154Ids -ceq '22371bc56703555ab0e29b24f77d6daa14a09dd74678f69f92d855a368e5ce52') 'wrong historical 24-node anchors'
    Check ($wc154Saved -ceq '3043f2c46eb67d5e7806be4f29e4252dcd45b72a6bddf04cb09854cbe62d357c' -and $wc154Live -ceq '306c29ce8de86aa7df3ef8ad7116126d8cd6442d78a48d8d6cc3cfb8ddf5392a') 'wrong independent pixel expectations'
    $benchName='HV-SVM-L1-A'; $benchId=[guid]$wcVm; $saved153='8312e5e6-56d6-4767-ba83-a016a6c72e72'; $saved154=[guid]::NewGuid().ToString()
    $ids21=@(1..21 | ForEach-Object { '00000000-0000-0000-0000-{0:000000000000}' -f $_ })
    $nodes=@(for ($j=0;$j -lt 21;++$j) { $parent=if ($j) { $ids21[$j-1] } else { '' }; Snapshot $ids21[$j] $parent "prior-$j" 'Off' })
    $historicalRun=[guid]::NewGuid().ToString('N'); $nodes[0].Name="HvQueue before $historicalRun"
    $cold153=Snapshot $wcSourceChild $ids21[-1] "Windows campaign before $wcSourceRun" 'Off'; $nodes+=$cold153
    $terminal153=Snapshot $saved153 $wcSourceChild 'W04 trial 153 preserved terminal' 'Saved'; $nodes+=$terminal153
    $cold154=Snapshot $wc154Child $saved153 "Windows campaign before $wc154Run" 'Off'; $nodes+=$cold154
    $terminal154=Snapshot $saved154 $wc154Child 'W04 trial 154 preserved terminal' 'Saved'
    $ids23=@($nodes[0..22].Id | Sort-Object); $ids24=@($nodes.Id | Sort-Object); $ids25=@($ids24+$saved154 | Sort-Object)
    $wcOldIds=Get-WindowsCampaignLineHash $ids21; $wcOldTree=Get-WindowsCampaignLineHash @($nodes[0..21] | Sort-Object Id | ForEach-Object { "$($_.Id)|$($_.ParentSnapshotId)|$($_.State)" })
    $wc154Ids=Get-WindowsCampaignLineHash $ids24; $wc154Tree=Get-WindowsCampaignLineHash @($nodes | Sort-Object Id | ForEach-Object { "$($_.Id)|$($_.ParentSnapshotId)|$($_.State)" })
    $wcDvdPins.loader=Image $ancestor 'pre-153 loader'; $wcDvdPins.return=Image $ancestor '153 return'; $wcCaller=Image $source '154 caller'; $wcDevice=Image $next 'successor device'
    $oldBase=@{parent=$ids21[-1];ids=$ids21;dvdPath=(Join-Path $ancestor "media\$($wcDvdPins.loader).iso");dvdSha256=$wcDvdPins.loader;dvdProfile='loader'}
    $wc154Manifest=Manifest $source; $wc154Issued=At 0
    $sourcePath=Join-Path $source 'campaign.plan'; $sourceBytes=( @('windows-10-l2-post153-v3',"campaign=$wc154Campaign",'bench=A',"vm=HV-SVM-L1-A:$wcVm","expires=$(At 60)","manifest=$wc154Manifest",('policy='+('1'*64)),"parent=$saved153","ids=$($ids23 -join ',')","dvd=protected-153 $($wcDvdPins.return)",('off='+('2'*64)),"row=154 $wc154Run 219 W04 $wcCaller") -join "`n" )+"`n"
    Put $sourcePath $sourceBytes; $wc154Plan=HashText $sourceBytes; $priorPlan=Get-WindowsCampaignPlan $sourcePath; PutSourceBoot
    $driveId='Microsoft:AF1B9AE6-FF90-4D62-9AAB-43CB3794BF97\DC6B10A6-E4B8-4986-811E-7960418A3DDB\0\0\D'
    $plane=[byte[]]::new(1024*768*2); $plane[0]=103; $plane[-1]=92
    $wc154Saved=Digest $plane; $wc154Live=HashText 'different live fixture plane'
    $module='# disposable #310 stand-in; never evaluated'; Put (Join-Path $custody 'Invoke-W04TerminalCustody.ps1') $module; $wc154Module=HashText $module
    $operation='checkpoint-standard-once-verify-saved-turnoff-once'; $cutoff=At 60
    $inspection=Json ([ordered]@{stage='154-preserve-v1';inspected_state='Running';vm=$wcVm;run=$wc154Run;source_plan_sha256=$wc154Plan;source_boot_sha256=$wc154Boot;source_complete_sha256=$wc154Complete;module_sha256=$wc154Module;
        operation=$operation;original_parent=$saved153;saved_parent=$wc154Child;dvd_id=$driveId;iso_sha256=$wcCaller;console_png_sha256=(HashText 'fixture identical terminal capture');live_rgb565_sha256=$wc154Live;expected_saved_rgb565_sha256=$wc154Saved;
        original_inventory=@($nodes | Sort-Object Id | ForEach-Object { [ordered]@{id=$_.Id;parent=$_.ParentSnapshotId;name=$_.Name;state=$_.State;type=$_.SnapshotType} })})
    $wc154Inspection=HashText $inspection; $custodyId=$wc154Grant+1L; $successorId=$custodyId+1L; $off=PutCustody
    $campaign=[guid]::NewGuid().ToString('N'); $freshRun=[guid]::NewGuid().ToString('N'); $trial=999999990 # fixture, not a reservation
    $board=Join-Path $ops 'windows_l2.json'; $policy=[ordered]@{milestone='windows-10-l2';benches=@{A=@{held=$false;release="windows-10-l2 campaign=$campaign bench=A one-post-154-source-device"};B=@{held=$true;release='held fixture'}};gates=@{W04=$wcKernel;W05=$wcInstalled};admissions=@{'219'=@{gate='W04';observation=$wcKernel}}}
    $boardPin=WriteJson $board $policy; $planPath=Join-Path $next 'campaign.plan'; $manifestPin=Manifest $next
    $bytes=(@('windows-10-l2-post154-v4',"campaign=$campaign",'bench=A',"vm=HV-SVM-L1-A:$wcVm","expires=$(At 300)","manifest=$manifestPin","policy=$boardPin","parent=$saved154","ids=$($ids25 -join ',')","dvd=protected-154 $wcCaller","off=$off","row=$trial $freshRun 219 W04 $wcDevice") -join "`n")+"`n"
    Put $planPath $bytes; $planPin=HashText $bytes; $nextPlan=Get-WindowsCampaignPlan $planPath
    $custodyBody="AUTHORIZE 154 TERMINAL CUSTODY v1: ledger=13 bench=A vm=$wcVm plan=$wc154Plan run=$wc154Run module=$wc154Module inspection=$wc154Inspection operation=$operation expires=$cutoff; one Standard checkpoint, verify Saved frame then one TurnOff; fresh verify Off only. B held; STOP veto; no retry or boot."
    $comments=@{}; $comments[[long]$wc154Grant]=Comment $wc154Grant $priorPlan.OwnerText $wc154Issued; $comments[[long]$custodyId]=Comment $custodyId $custodyBody (At 8)
    # The successful decision uses the independent reviewed contract, not text
    # copied from the parser being exercised.
    $bootBody="AUTHORIZE WINDOWS-10-L2 POST154 v4: ledger=13 bench=A vm=HV-SVM-L1-A:$wcVm campaign=$campaign plan=$planPin manifest=$manifestPin policy=$boardPin expires=$(At 300) source-plan=$wc154Plan spent-grant=$wc154Grant boot=$wc154Boot off=$off saved=$saved154 retained=$wcCaller; one cold row trial=$trial run=$freshRun issue=219 gate=W04 source-device=$wcDevice commit=dab3a4afcda04973ad8085a3eefbae31da9eec2f; B held, STOP veto, no retries, no W05. Host boot is not guest evidence."
    $comments[[long]$successorId]=Comment $successorId $bootBody (At 20)
    $selector=Join-Path $next 'grant.id'; Put $selector ([string]$successorId)
    $c=OpenFixture; $ready=Get-WindowsCampaignDecision $c
    Check ($c.Post154 -and !$c.Post153 -and $c.Scope -ceq 'one-post-154-source-device' -and $c.MaxAttempts -eq 1 -and $c.Rows.Count -eq 1 -and $ready.Action -ceq 'Ready' -and $ready.Row.run -ceq $freshRun) 'unspent one-row review'
    Check ($c.Baseline.dvdPath -ceq (Join-Path $source "media\$wcCaller.iso") -and $c.Baseline.savedParent -ceq $wc154Child -and $c.Baseline.parent -ceq $saved154 -and $c.VerifiedOff.UtcDateTime.Ticks -eq $clockZero.AddMinutes(13).UtcDateTime.Ticks) 'authenticated cold baseline'
    foreach ($bad in $bytes.Replace('219 W04','263 W05'),$bytes.Replace($freshRun,$wc154Run),$bytes.Replace("row=$trial",'row=154'),$bytes.Replace($wcDevice,$wcCaller),$bytes.Replace('protected-154','protected-153'),($bytes+"row=999999991 $([guid]::NewGuid().ToString('N')) 219 W04 $wcDevice`n")) {
        ChangeText 'wrong scope, old row, old media or extra row' $planPath $bad { Get-WindowsCampaignPlan $planPath }
    }
    ChangeText 'v3 plan in v4 store' $planPath $sourceBytes { OpenFixture $next $wc154Plan }
    ChangeText 'v4 plan in v3 store' $sourcePath $bytes { OpenFixture $source $planPin }
    $boardText=[IO.File]::ReadAllText($board); Refuses 'v3 board authority' { Assert-WindowsCampaignBoard $c ($boardText.Replace('one-post-154-source-device','one-post-153-caller')) }
    Refuses 'B release' { Assert-WindowsCampaignBoard $c ($boardText.Replace('"held":true','"held":false')) }
    ChangeText 'spent selector' $selector ([string]$wc154Grant) { OpenFixture }; ChangeText 'custody selector' $selector ([string]$custodyId) { OpenFixture }
    foreach ($fault in 'observed-saved','observed-poweroff','observed-off','no-observation','same-process','backdated','old-format','wrong-inventory','duplicate-field') { $badOff=PutCustody $fault; Refuses $fault { TryCustody $badOff } }
    Check ((PutCustody) -ceq $off) 'restored original fixture receipt bytes'; TryCustody $off
    foreach ($key in 'campaign','row') { Refuses "reused authenticated inventory identity as $key" { TryCustody $off $key } }
    $offPath=Join-Path $custody 'off.json'; $offBytes=[IO.File]::ReadAllText($offPath); [IO.File]::Delete($offPath)
    try { Refuses 'only poweroff, no independent Off verification' { OpenFixture } } finally { Put $offPath $offBytes }
    $foreign=Join-Path $custody 'other-off.json'; Put $foreign $offBytes
    try { Refuses 'ambiguous custody store' { OpenFixture } } finally { [IO.File]::Delete($foreign) }
    foreach ($site in @(@($wc154Grant,$custodyBody,(At 0)),@($custodyId,$priorPlan.OwnerText,(At 8)),@($custodyId,$custodyBody,(At 3)),@($custodyId,$custodyBody,(At 15)),@($successorId,$nextPlan.OwnerText,(At 12)),@($successorId,$priorPlan.OwnerText,(At 20)))) {
        $id=[long]$site[0]; $originalComment=$comments[$id]; $comments[$id]=Comment $id $site[1] $site[2]
        try { Refuses 'reused decision or wrong event ordering' { OpenFixture } } finally { $comments[$id]=$originalComment }
    }
    $comments[$successorId].updated_at=At 21; Refuses 'edited owner text' { OpenFixture }; $comments[$successorId].updated_at=$comments[$successorId].created_at
    ChangeText 'original effect substitution' (Join-Path $source "$wc154Run.mount.json") ([IO.File]::ReadAllText((Join-Path $source "$wc154Run.firmware.json"))) { OpenFixture }
    ChangeText 'earlier loader substituted' $oldBase.dvdPath '154 caller' { OpenFixture }
    ChangeText 'substituted module' (Join-Path $custody 'Invoke-W04TerminalCustody.ps1') '# wrong generation' { OpenFixture }
    ChangeText 'wrong candidate bytes' (Join-Path $next "media\$wcDevice.iso") '154 caller' { OpenFixture }
    $alias=Join-Path $next "media\$wcCaller.iso"; Put $alias '154 caller'
    foreach ($entry in @(@($source,'154.REVOKED'),@($custody,'154.STOP'),@($ancestor,'153.STOP'),@($priorCustody,'153.REVOKED'),@($next,"$wc154Run.intent"),@($next,"$freshRun.boot.json"))) {
        $veto=Join-Path $entry[0] $entry[1]; Put $veto 'fixture only'; try { Refuses 'veto, cross-generation or partial spend' { Get-WindowsCampaignDecision $c } } finally { [IO.File]::Delete($veto) }
    }
    $snaps=$nodes+@($terminal154); $dvd=[pscustomobject]@{Id=$driveId;Path=$c.Baseline.dvdPath}
    $vmFixture=[pscustomobject]@{Id=$benchId;Name=$benchName;Generation=2;Version='10.0';State='Off';MemoryStartup=2GB;DynamicMemoryEnabled=$false;CheckpointType='Standard';AutomaticCheckpointsEnabled=$false;AutomaticStartAction='Nothing';ConfigurationLocation=(Join-Path $vmStore $benchName);ParentSnapshotId=$saved154}
    $snapshotDvd=@{}; $snapshotDvd[$wcSourceChild]=$oldBase.dvdPath; $snapshotDvd[$saved153]=$priorPlan.Baseline.dvdPath; $snapshotDvd[$wc154Child]=$priorPlan.Baseline.dvdPath; $snapshotDvd[$saved154]=$dvd.Path
    $setting=[pscustomobject]@{ElementName=$terminal154.Name;VirtualSystemType='Microsoft:Hyper-V:Snapshot:Realized';InstanceID="Microsoft:$saved154"}; $settings=@($setting)
    $thumbnail=[byte[]]::new($plane.Length+8); [array]::Copy($plane,0,$thumbnail,8,$plane.Length); $svc=[pscustomobject]@{Name='fixture thumbnail service'}
    function Get-VM($Id) { Check ($Id -eq $benchId) 'fixture VM'; $vmFixture }
    function Get-VMProcessor($VM) { [pscustomobject]@{Count=2;ExposeVirtualizationExtensions=$true} }
    function Get-VMDvdDrive($VM,$VMSnapshot) { if ($null -eq $VMSnapshot) { $script:dvd } else { [pscustomobject]@{Id=$driveId;Path=$snapshotDvd[[string]$VMSnapshot.Id]} } }
    function Get-VMFirmware($VM) { [pscustomobject]@{SecureBoot='Off';BootOrder=@([pscustomobject]@{Device=$script:dvd})} }
    function Get-VMHardDiskDrive($VM) {}; function Get-VMNetworkAdapter($VM) {}; function Get-VMComPort($VM) {}; function Get-VMSnapshot($VM) { $snaps }
    function Get-CimInstance($Namespace,$ClassName,$Filter) {
        Check ($Namespace -ceq 'root/virtualization/v2') 'fixture CIM namespace'
        switch ($ClassName) { 'Msvm_VirtualSystemSettingData' { $script:settings }; 'Msvm_VirtualSystemManagementService' { $script:svc }; default { throw "Unexpected CIM request: $ClassName" } }
    }
    function Invoke-CimMethod($InputObject,$MethodName,$Arguments) {
        Check ([object]::ReferenceEquals($InputObject,$script:svc) -and $MethodName -ceq 'GetVirtualSystemThumbnailImage' -and [object]::ReferenceEquals($Arguments.TargetSystem,$script:setting) -and $Arguments.WidthPixels -eq 1024 -and $Arguments.HeightPixels -eq 768) 'must sample the identified Saved checkpoint, not a live thumbnail'
        [pscustomobject]@{ReturnValue=0;ImageData=$script:thumbnail}
    }
    function Cold { Get-BenchColdStart $c.Baseline "Windows campaign before $freshRun" '' }
    $v=Cold; Check ($v.VM.Id -eq $benchId) 'positive cold eligibility'
    foreach ($key in $wcSourceChild,$saved153,$wc154Child,$saved154) {
        $right=$snapshotDvd[$key]; $snapshotDvd[$key]=$alias; try { Refuses "wrong protected checkpoint DVD $key" { Cold } } finally { $snapshotDvd[$key]=$right }
    }
    $dvd.Path=$alias; Refuses 'same bytes, wrong live DVD path' { Cold }; $dvd.Path=$c.Baseline.dvdPath
    $dvd.Id='another drive'; Refuses 'wrong inspected drive' { Cold }; $dvd.Id=$driveId
    $vmFixture.State='Running'; Refuses 'live terminal instead of verified cold A' { Cold }; $vmFixture.State='Off'
    $vmFixture.ParentSnapshotId=$wc154Child; Refuses 'pre-custody live parent' { Cold }; $vmFixture.ParentSnapshotId=$saved154
    $cold154.ParentSnapshotId=$wcSourceChild; Refuses 'shifted prior edge with the same 25 IDs' { Cold }; $cold154.ParentSnapshotId=$saved153
    $snaps[0].State='Saved'; Refuses 'old node changed state' { Cold }; $snaps[0].State='Off'
    $terminal154.ParentSnapshotId=$saved153; Refuses 'new terminal not a child of pre-154 cold' { Cold }; $terminal154.ParentSnapshotId=$wc154Child
    $terminal154.State='Off'; Refuses 'terminal not Saved' { Cold }; $terminal154.State='Saved'
    $snaps+=Snapshot ([guid]::NewGuid().ToString()) $wc154Child $terminal154.Name 'Saved'; Refuses 'two named preserved terminals' { Cold }; $snaps=$nodes+@($terminal154)
    $setting.InstanceID="Microsoft:$saved153"; Refuses 'old Saved frame substituted' { Cold }; $setting.InstanceID="Microsoft:$saved154"
    $settings=@($setting,$setting); Refuses 'ambiguous Saved setting' { Cold }; $settings=@($setting)
    $thumbnail[-1]=$thumbnail[-1] -bxor 1; Refuses 'wrong observed raw pixels' { Cold }; $thumbnail[-1]=$thumbnail[-1] -bxor 1
    $right=$thumbnail; $thumbnail=[byte[]]::new(12); Refuses 'incomplete raw plane' { Cold }; $thumbnail=$right
    $v=Cold; $child=[guid]::NewGuid().ToString(); $name="Windows campaign before $freshRun"
    Check (!(Test-BenchTree $v $c.Baseline $name $child -Pending)) 'pending checkpoint invisible; not proven'
    $vmFixture.ParentSnapshotId=$child; Check (!(Test-BenchTree $v $c.Baseline $name $child -Pending)) 'parent moved before checkpoint visible; not proven'
    Refuses 'pending state cannot authorize mount' { Test-BenchTree $v $c.Baseline $name $child }
    $new=Snapshot $child $saved154 $name 'Off'; $v.Snaps=@($v.Snaps)+$new; $snapshotDvd[$child]=$dvd.Path
    Check (Test-BenchTree $v $c.Baseline $name $child) 'returned fresh cold checkpoint has required DVD and lineage'
    $new.ParentSnapshotId=$wc154Child; Refuses 'new cold checkpoint bypassed Saved154' { Test-BenchTree $v $c.Baseline $name $child }
    Check (![IO.File]::Exists((Join-Path $next 'campaign.bound')) -and ![IO.File]::Exists((Join-Path $next "$freshRun.intent"))) 'eligibility is not a spend'
    'PASS: disposable post-154 history, decisions, one-row scope and cold eligibility; no VM or network.'
} finally { if ([IO.Directory]::Exists($temp)) { [IO.Directory]::Delete($temp,$true) } }
