#Requires -Version 5.1
# Host contracts. Only fixture functions model provider, ACL and GitHub responses;
# exercise the actual tree/frame checks, spend order, STOP scans and receipt writer.
[CmdletBinding()]param([string]$FreshFixture,[string]$Cutoff)
$PreviewScriptSha256=''
Set-StrictMode -Version Latest; $ErrorActionPreference='Stop'
$lab=Split-Path -Parent $PSScriptRoot
$entry='Invoke-W04TerminalCustody.ps1'
function Read-Pinned301([string]$Leaf) {
    $lines = & git -C $lab show --no-textconv "a2207a26b275fc0d793a22846f8e4926373c965d:lab/$Leaf"
    if ($LASTEXITCODE -ne 0) { throw "Missing reviewed #301 Git object for $Leaf." }
    [scriptblock]::Create(($lines -join "`n"))
}
function Get-FixtureDeclarations([scriptblock]$Block,[string[]]$Names) {
    foreach ($fn in $Block.Ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] }) {
        if (!$Names -or $fn.Name -cin $Names) { $fn.Extent.Text }
    }
}
# v3 is a pinned historical input, not the v2 helper in this stacked checkout.
# Import only declarations from the custody entry and runner; never run either.
. (Read-Pinned301 'WindowsBootCampaign.ps1')
$localEntry=[scriptblock]::Create([IO.File]::ReadAllText((Join-Path $lab $entry)))
. ([scriptblock]::Create(((Get-FixtureDeclarations $localEntry) -join "`n")))
$runner=Read-Pinned301 'Invoke-WindowsBootCampaign.ps1'
. ([scriptblock]::Create(((Get-FixtureDeclarations $runner @('Get-BenchGuid','Assert-BenchAbsent','Assert-CampaignPlain','Assert-Post153SavedTree')) -join "`n")))
function Check([bool]$Value,[string]$Reason) { if (!$Value) { throw $Reason } }
function Reject([scriptblock]$Action,[string]$Reason) {
    try { $null=& $Action } catch { if (!$_.Exception.Message.Contains($Reason)) { throw }; return }; throw "Expected refusal: $Reason"
}
# Construct small *data* preimages for the whole v2 -> 153 custody -> v3 chain.
# The actual #301 parsers and custody source opener decide whether to accept them.
function Test-CompletedSource([string]$top) {
    $historyRoot=Join-Path $top 'source153'; $historyCustody=Join-Path $top 'custody153'; $source=Join-Path $top 'source154'
    $allowedSourceRoots=$historyRoot,$historyCustody,$source
    foreach ($dir in (Join-Path $historyRoot 'media'),$historyCustody,(Join-Path $source 'media')) { $null=[IO.Directory]::CreateDirectory($dir) }
    function Put($Root,$Leaf,[string]$Text) {
        $path=[IO.Path]::GetFullPath((Join-Path $Root $Leaf))
        Check ($path.StartsWith($top+'\')) 'outside disposable source'
        [IO.File]::WriteAllText($path,$Text); Get-153TextHash $Text
    }
    function Get-Post153Roots { @{Source=$historyRoot;Custody=$historyCustody;Next=$source} }
    function Assert-WindowsCampaignProtection($Path,$Root) {
        Check ($Root -cin $allowedSourceRoots -and $Path.StartsWith($Root+'\')) 'outside source fixture ACL'
    }
    function Open-WindowsCampaignFile($Path) {
        # The v2 plan has a literal lane DVD location. Never open it on the host.
        if ($Path -ceq $legacyDvd) { $Path=Join-Path $top 'loader.iso' }
        Check ($Path.StartsWith($top+'\') -and [IO.Path]::GetFullPath($Path) -ceq $Path) 'outside source fixture handle'
        [IO.File]::Open($Path,'Open','Read','Read')
    }
    function Spend($C,$Child,[string]$At) {
        $row=$C.Rows[0]; $r=$row.run
        $null=Put $C.Root 'grant.id' ([string]$C.GrantId); $null=Put $C.Root 'campaign.bound' (Get-WindowsCampaignBinding $C)
        $intent=Put $C.Root "$r.intent" (Get-WindowsCampaignIntent $C $row 'none')
        $data=@{parent=$C.Baseline.parent;child=$Child}
        $hashes=foreach ($phase in 'checkpoint','mount','firmware','started','boot') {
            if ($phase -ceq 'started') { $data.state='Running'; $data.startUtc=$At }
            if ($phase -ceq 'boot') {
                $data.iso=$row.iso
                $data.console=@(foreach ($second in 1,5,15) {
                    $name="$r.console-$second.png"; @{file=$name;utc=$At;sha256=(Put $C.Root $name "fixture terminal $r")}
                })
            }
            Put $C.Root "$r.$phase.json" (Get-153Json @{phase=$phase;run=$r;trial=$row.trial;vm=$C.VmId;media=$row.sha256;utc=$At;data=$data})
        }
        $boot=$hashes[4]; $done=Put $C.Root "$r.complete" "windows-10-l2-complete-v1 $intent Observed $boot $($hashes[0..3] -join ' ')`n"
        @{Boot=$boot;Intent=$intent;Complete=$done}
    }
    function Read-SourceNow {
        $handles=[Collections.Generic.List[IDisposable]]::new()
        try { Open-153Source } finally { foreach ($s in $handles) { $s.Dispose() } }
    }
    # SHA constants are local to this call: no package, code or selector is installed.
    $wcDvdPins=@{loader=(Put $top 'loader.iso' 'fixture loader');return=(Get-153TextHash 'fixture retained')}
    $legacyDvd="C:\Users\Loki\projects\hv-lane-a\lab\media\hv-l1-w04-loader-$($wcDvdPins.loader.ToUpperInvariant()).iso"
    $wcCaller=Get-153TextHash 'fixture caller'; $isoPin=$wcCaller
    $null=Put $historyRoot "media\$($wcDvdPins.return).iso" 'fixture retained'; $null=Put $source "media\$isoPin.iso" 'fixture caller'
    $manifest=foreach ($name in $wcScripts) { "$(Put $historyRoot $name "fixture $name")  $name" }
    $manifestPin=Put $historyRoot 'code.manifest' (($manifest -join "`n")+"`n")
    $baseline=$ids[0..20]; $wcOldIds=Get-WindowsCampaignLineHash $baseline
    $benchId=[guid]$wcVm; $prior=$ids[-2]; $all=@(@($baseline)+$wcSourceChild+$prior | Sort-Object)
    $wcSourceIssued='2020-01-01T00:00:00Z'; $bootIssued='2020-01-01T00:30:00Z'; $expiry='2020-01-01T01:00:00Z'; $run='a'*32
    $head="bench=A`nvm=HV-SVM-L1-A:$wcVm`nexpires=$expiry`nmanifest=$manifestPin`npolicy=$('b'*64)"
    $oldText="windows-10-l2-campaign-v2`ncampaign=$('1'*32)`n$head`nparent=$($baseline[-1])`nids=$($baseline -join ',')`ndvd=loader $($wcDvdPins.loader)`nrow=153 $wcSourceRun 219 W04 $($wcDvdPins.return)`n"
    $wcSourcePlan=Put $historyRoot 'campaign.plan' $oldText
    $old=Get-WindowsCampaignPlan (Join-Path $historyRoot 'campaign.plan'); $old.Root=$historyRoot; $old.GrantId=$wcSourceGrant
    $oldSpend=Spend $old $wcSourceChild '2020-01-01T00:05:00.0000000Z'; $wcSourceBoot=$oldSpend.Boot; $wcSourceComplete=$oldSpend.Complete
    $inspection='{"fixture":"locked original"}'; $wcCustodyInspection=Get-153TextHash $inspection
    $wcCustodyModule=Put $historyCustody 'Invoke-Preserve153.ps1' 'fixture 153 custody module never evaluated'
    $receipt=@{stage='153-preserve-v1';vm=$wcVm;run=$wcSourceRun;source_plan_sha256=$wcSourcePlan;source_boot_sha256=$wcSourceBoot;source_complete_sha256=$wcSourceComplete
        saved_parent=$wcSourceChild;approval_id=[string]($wcSourceGrant+1L);expires=$expiry;inspection_sha256=$wcCustodyInspection;module_sha256=$wcCustodyModule
        operation='checkpoint-standard-once-verify-saved-turnoff-once';saved_rgb565_sha256=$wcSavedRgb;live_rgb565_sha256='40c1f0cc15a13fccf3df875c0f540fcf422074c8871c8295381b1d3158df7233'}
    $receipt.phase='intent'; $receipt.inspection_json=$inspection; $receipt.intent_sha256=Put $historyCustody 'intent.json' (Get-153Json $receipt); $receipt.Remove('inspection_json')
    $receipt.phase='saved'; $receipt.checkpoint_ids=$all; $receipt.saved_checkpoint=$prior; $receipt.saved_receipt_sha256=Put $historyCustody 'saved.json' (Get-153Json $receipt)
    $receipt.phase='poweroff'; $receipt.apply_pid=1; $receipt.state='Off'; $receipt.observed_utc_ticks=(ConvertTo-WindowsCampaignTime '2020-01-01T00:15:00Z').UtcDateTime.Ticks.ToString()
    $receipt.poweroff_receipt_sha256=Put $historyCustody 'poweroff.json' (Get-153Json $receipt)
    $receipt.phase='off'; $receipt.verify_pid=2; $receipt.verified_utc='2020-01-01T00:20:00.0000000Z'; $off=Put $historyCustody 'off.json' (Get-153Json $receipt)
    function Read-WindowsCampaignOwnerComment($Id) {
        if ($Id -eq $wcSourceGrant) { $text=$old.OwnerText; $date=$wcSourceIssued }
        elseif ($Id -eq ($wcSourceGrant+1L)) {
            $text="AUTHORIZE 153 TERMINAL CUSTODY v1: ledger=13 bench=A vm=$wcVm plan=$wcSourcePlan run=$wcSourceRun module=$wcCustodyModule inspection=$wcCustodyInspection operation=$($receipt.operation) expires=$expiry; one Standard checkpoint, verify Saved frame then one TurnOff; fresh verify Off only. B held; STOP veto; no retry or boot."
            $date='2020-01-01T00:10:00Z'
        } else { throw 'Unexpected request for new consent while opening spent source' }
        @{id=$Id;user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$Id";body=$text;created_at=$date;updated_at=$date}
    }
    $planText="windows-10-l2-post153-v3`ncampaign=$('2'*32)`n$head`nparent=$prior`nids=$($all -join ',')`ndvd=protected-153 $($wcDvdPins.return)`noff=$off`nrow=154 $run 219 W04 $wcCaller`n"
    $planPin=Put $source 'campaign.plan' $planText
    $next=Get-WindowsCampaignPlan (Join-Path $source 'campaign.plan'); $next.Root=$source; $next.GrantId=$bootGrant
    $spend=Spend $next $cold '2020-01-01T00:35:00.0000000Z'; $intentPin=$spend.Intent; $completePin=$spend.Complete; $bootPin=$spend.Boot
    $pngPin=Get-153TextHash "fixture terminal $run"
    $valid=Read-SourceNow
    Check ($valid.Complete -ceq $completePin -and $valid.Finished -eq (ConvertTo-WindowsCampaignTime '2020-01-01T00:35:00Z') -and
        ($valid.Ids -join ',') -ceq ((@($all)+$cold | Sort-Object) -join ',') -and $valid.OldBaseline.dvdPath -ceq $legacyDvd) 'wrong completed source contract'
    # Hash-consistent v3 plan for the *wrong* row still must not select another trial.
    $planPin=Put $source 'campaign.plan' ($planText.Replace('row=154 ','row=155 ')); Reject { Read-SourceNow } 'Wrong source row'
    $planPin=Put $source 'campaign.plan' $planText
    foreach ($bad in @(
        @($source,'grant.id',[string]$wcSourceGrant,'Wrong source row'),
        @($source,'campaign.bound','swapped binding','Wrong source row'),
        @($source,"$run.intent",'incomplete intent','protected spend/completion'),
        @($source,"$run.complete",'Failed','protected spend/completion'),
        @($source,"$run.console-15.png",'fixture 153 terminal','changed attributed capture'),
        @($source,"media\$isoPin.iso",'changed caller','media digest mismatch'),
        @($historyRoot,"media\$($wcDvdPins.return).iso",'changed retained','media digest mismatch'),
        @($historyCustody,'off.json','{}','Off bytes'))) {
        $file=Join-Path $bad[0] $bad[1]; $before=[IO.File]::ReadAllText($file); $null=Put $bad[0] $bad[1] $bad[2]
        try { Reject { Read-SourceNow } $bad[3] } finally { $null=Put $bad[0] $bad[1] $before }
    }
    $effect="$run.started.json"; $before=[IO.File]::ReadAllText((Join-Path $source $effect))
    $null=Put $source $effect ($before.Replace($cold,$prior)); Reject { Read-SourceNow } 'effect/lineage'
}
function Assert-InstalledItem($Path,[switch]$CampaignRoot) { if ($Path -cne $custody -or !$CampaignRoot) { throw 'fixture ACL scope' } }
function Assert-WindowsCampaignProtection($Path,$Root) { if ($Root -cne $custody -or !$Path.StartsWith($custody+'\') -or ![IO.File]::Exists($Path)) { throw 'fixture file scope' } }
function Open-WindowsCampaignFile($Path) { if (!$Path.StartsWith($top+'\')) { throw 'unexpected fixture read' }; [IO.File]::Open($Path,'Open','Read','Read') }
function Assert-WindowsCampaignBoard($C,$Text) { if ($Text -cne 'fixture release') { throw 'board changed' } }
function Read-WindowsCampaignOwnerComment($Id) {
    $date=$clockStart.AddSeconds(-5).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
    $body=Get-153OwnerText $InspectionSha256 $Expires
    if ($mode -ceq 'LateOwner' -and [IO.File]::Exists((Join-Path $custody 'saved.json'))) { $body+=' amended' }
    [pscustomobject]@{id=$Id;user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$Id";body=$body;created_at=$date;updated_at=$date}
}
function Get-BenchView($State,$DvdPath,$DriveId,[switch]$FirstBoot) {
    if ($vm.State -cne $State -or $DvdPath -cne $media -or !$FirstBoot) { throw 'fixture bench state changed' }
    return @{VM=$vm;DVD=@{Id='fixed-drive'};Snaps=$snaps.ToArray()}
}
function Get-VMDvdDrive($VMSnapshot) { @{Path=$VMSnapshot.FixtureDvd} }
function Get-HvConsoleFrame($VmId) { [pscustomobject]@{VmId=$VmId;Width=1024;Height=768;ImageData=$live} }
function Get-CimInstance($Namespace,$ClassName,$Filter) {
    if ($ClassName -ceq 'Msvm_VirtualSystemSettingData') { return [pscustomobject]@{ElementName=$checkpointName;InstanceID="Microsoft:$child";VirtualSystemType='RealizedSnapshot'} }
    if ($ClassName -ceq 'Msvm_VirtualSystemManagementService') { return 'svc' }; throw 'Unexpected fixture CIM request'
}
function Invoke-CimMethod($InputObject,$MethodName,$Arguments) {
    if ($MethodName -cne 'GetVirtualSystemThumbnailImage' -or $Arguments.TargetSystem.InstanceID -cne "Microsoft:$child") { throw 'unexpected fixture method' }
    [pscustomobject]@{ReturnValue=0;ImageData=$savedPixels}
}
function Add-FixtureSaved {
    $s=[pscustomobject]@{Name=$checkpointName;VMId=$benchId;Id=$child;ParentSnapshotId=$cold;State='Saved';SnapshotType='Standard';FixtureDvd=$media}
    $vm.ParentSnapshotId=$child; $snaps.Add($s); return $s
}
function Checkpoint-VM($VM,$SnapshotName,[switch]$Passthru,[switch]$Confirm) {
    Check ($VM.Id -eq $benchId -and $SnapshotName -ceq $checkpointName -and $Passthru -and !$Confirm -and [IO.File]::Exists((Join-Path $custody 'intent.json'))) 'checkpoint without spend'
    $calls.Add('checkpoint'); $s=Add-FixtureSaved
    switch ($mode) {
        WrongId { return [pscustomobject]@{VMId=$benchId;Id='ffffffff-ffff-ffff-ffff-ffffffffffff'} }
        SavedFrame { $savedPixels[10]=8 }
        LiveFrame { $live[10]=8 }
        RedimSaved { $savedPixels[0]=0xc3; $savedPixels[1]=0x31 }
        UndimmedSaved { [Array]::Copy($live,$savedPixels,$live.Length) }
        DimmedLive { [Array]::Copy($savedPixels,$live,$live.Length) }
        Tree { $snaps[0].State='Saved' }
        SavedParent { $s.ParentSnapshotId=$ids[-2] }
        SourceStop { [IO.File]::WriteAllText((Join-Path $source '154.REVOKED'),'') }
        PriorStop { [IO.File]::WriteAllText((Join-Path $historyCustody '153.REVOKED'),'') }
        CustodyStop { [IO.File]::WriteAllText((Join-Path $custody 'STOP'),'') }
    }; return $s
}
function Stop-VM($VM,[switch]$TurnOff,[switch]$Force,[switch]$Confirm) {
    Check ($VM.Id -eq $benchId -and $TurnOff -and $Force -and !$Confirm -and [IO.File]::Exists((Join-Path $custody 'saved.json'))) 'poweroff without saved evidence'
    $calls.Add('off'); $VM.State='Off'
}
$benchName='fixture-A'; $benchId=[guid]'aaaaaaaa-0000-0000-0000-000000000001'; $run='fixture-154'; $checkpointName='W04 trial 154 preserved terminal'; $operation='fixture-checkpoint-verify-off'
$stage='154-preserve-v1'; $originalCount=24; $custodyLeaf='HvWindowsBootCustody-A-154'; $bootGrant=7392186820L
$planPin='1'*64; $bootPin='2'*64; $isoPin='3'*64; $selfPin='4'*64; $pngPin='5'*64; $ApprovalId='8000000000'
$clockStart=[datetimeoffset]::UtcNow; $Expires=if ($FreshFixture) { $Cutoff } else { $clockStart.AddHours(1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'") }; $cutoffTime=ConvertTo-WindowsCampaignTime $Expires; $remaining=$cutoffTime-$clockStart; $clock=[Diagnostics.Stopwatch]::StartNew()
$child='bbbbbbbb-0000-0000-0000-000000000001'; $ids=@(1..24 | ForEach-Object { 'aaaaaaaa-0000-0000-0000-'+$_.ToString('D12') }); $cold=$ids[-1]; $media='fixture-154.iso'; $priorDvd='fixture-153.iso'; $vmStore='C:\fixture'
$proof=@{Plan=@{Baseline=@{ids=@($ids[0..22]);parent=$ids[-2];savedParent=$ids[-3];dvdPath=$priorDvd}; PolicySha256=(Get-153TextHash 'fixture release')}; Ids=$ids; Complete='6'*64; Finished=$clockStart.AddMinutes(-5)}
$proof.OldBaseline=@{parent=$ids[-4]; dvdPath='fixture-pre153.iso'}
$edges=@(for ($i=0;$i -lt 24;$i++) { $p=if ($i) { $ids[$i-1] } else { '' }; $state=if ($i -eq 22) { 'Saved' } else { 'Off' }; "$($ids[$i])|$p|$state" })
$treePin=Get-WindowsCampaignLineHash $edges; $wcOldTree=Get-WindowsCampaignLineHash ($edges[0..21])
$temp=[IO.Path]::GetTempPath(); $parent=if (!$FreshFixture) { [IO.Directory]::CreateDirectory((Join-Path $temp ('custody154-'+[guid]::NewGuid().ToString('N')))).FullName } else {
    $dir=[IO.DirectoryInfo]::new($FreshFixture); if ($dir.Name -cne 'Good' -or $dir.Parent.Name -cnotmatch '\Acustody154-[a-f0-9]{32}\z' -or $dir.Parent.Parent.FullName.TrimEnd('\') -ine $temp.TrimEnd('\')) { throw 'Expected private host fixture.' }; $dir.Parent.FullName
}
try {
    if (!$FreshFixture) { Test-CompletedSource (Join-Path $parent 'Source') }
    $modes=if ($FreshFixture) { 'Fresh' } else { 'Spent','LoaderDvd','OldSavedDvd','ColdDvd','OldParent','BootGrant','SavedFrame','LiveFrame','RedimSaved','UndimmedSaved','DimmedLive','WrongId','Tree','SavedParent','SourceStop','PriorStop','CustodyStop','LateOwner','Good' }
    foreach ($mode in $modes) {
        $top=if ($FreshFixture) { $FreshFixture } else { Join-Path $parent $mode }; $custody=Join-Path $top $custodyLeaf; $source=Join-Path $top 'source154'; $ops=Join-Path $top 'ops'; $sessionRoot=Join-Path $top 'session'; $lane=Join-Path $top 'lane'
        $historyRoot=Join-Path $top 'source153'; $historyCustody=Join-Path $top 'custody153'
        $reviewRoot=Join-Path $top 'review154'
        if (!$FreshFixture) {
            foreach ($dir in $custody,(Join-Path $source 'media'),(Join-Path $historyRoot 'media'),$historyCustody,$reviewRoot,(Join-Path $ops 'evidence\153'),(Join-Path $ops 'evidence\154\package\media'),$sessionRoot,(Join-Path $lane 'lab\media')) { $null=[IO.Directory]::CreateDirectory($dir) }
            [IO.File]::WriteAllText((Join-Path $custody $entry),'fixture'); [IO.File]::WriteAllText((Join-Path $ops 'windows_l2.json'),'fixture release')
        }
        $handles=[Collections.Generic.List[IDisposable]]::new(); $calls=[Collections.Generic.List[string]]::new(); $snaps=[Collections.Generic.List[object]]::new()
        # One asymmetric R5:G6:B5 pixel: (26,59,13), dimmed (13,29,6), redimmed (6,14,3).
        $live=[byte[]]::new(1024*768*2); $live[0]=0x6d; $live[1]=0xd7; $livePin=Get-153PixelHash $live
        $savedPixels=[byte[]]::new($live.Length); $savedPixels[0]=0xa6; $savedPixels[1]=0x6b; $savedPin=Get-153PixelHash $savedPixels
        for ($i=0;$i -lt 24;$i++) { $snaps.Add([pscustomobject]@{Name="original $i";VMId=$benchId;Id=$ids[$i];ParentSnapshotId=$(if ($i) { $ids[$i-1] } else { '' });State='Off';SnapshotType='Standard';FixtureDvd=$priorDvd}) }
        $snaps[21].Name="Windows campaign before $wcSourceRun"; $snaps[21].FixtureDvd=$proof.OldBaseline.dvdPath
        $snaps[22].Name='W04 trial 153 preserved terminal'; $snaps[22].State='Saved'
        $snaps[23].Name="Windows campaign before $run"; $vm=[pscustomobject]@{Id=$benchId;State='Running';ConfigurationLocation=(Join-Path $vmStore $benchName);ParentSnapshotId=$cold}
        try {
            $InspectionSha256=''; $v=Get-153View 'Running' ''; $InspectionSha256=$v.Digest
            Check ($null -eq $v.ObservedSaved -and $v.Inspection.expected_saved_rgb565_sha256 -ceq $savedPin -and !$v.Inspection.Contains('observed_saved_rgb565_sha256')) 'inspection claimed a Saved observation'
            if ($FreshFixture) {
                $null=Add-FixtureSaved; $vm.State='Off'; $result=Invoke-153Verify
                Check ($result.Action -ceq 'VerifiedOff' -and ($result.CheckpointIds -join ',') -ceq ((@($ids)+$child) -join ',') -and !$calls.Count) 'fresh receipt or checkpoint identity set missing'
                $off=ConvertFrom-Json ([IO.File]::ReadAllText((Join-Path $custody 'off.json')))
                Check ($off.stage -ceq $stage -and $off.phase -ceq 'off' -and $off.saved_checkpoint -ceq $child -and $off.saved_parent -ceq $cold -and $off.observed_saved_rgb565_sha256 -ceq $savedPin -and $off.verify_pid -ne $off.apply_pid) 'wrong independent Off attribution'
                continue
            }
            if ($mode -cin 'LoaderDvd','OldSavedDvd','ColdDvd','OldParent','BootGrant') {
                $why=switch ($mode) {
                    LoaderDvd { $snaps[21].FixtureDvd=$priorDvd; 'DVD' }
                    OldSavedDvd { $snaps[22].FixtureDvd=$media; 'DVD' }
                    ColdDvd { $snaps[23].FixtureDvd=$media; 'DVD' }
                    OldParent { $snaps[23].ParentSnapshotId=$ids[-3]; 'tree' }
                    BootGrant { $ApprovalId=[string]$bootGrant; 'unedited' }
                }
                try { Reject { Invoke-153Apply } $why } finally { $ApprovalId='8000000000' }
                Check (!$calls.Count -and ![IO.File]::Exists((Join-Path $custody 'intent.json'))) "unsafe preflight after $mode"
                continue
            }
            switch ($mode) {
                Spent { [IO.File]::WriteAllText((Join-Path $custody 'intent.json'),'partial'); Reject { Invoke-153Apply } 'spent custody'; Check (!$calls.Count) 'spent intent repeated checkpoint' }
                Good {
                    foreach ($dir in $historyRoot,(Join-Path $historyRoot 'media'),(Join-Path $source 'media'),$reviewRoot,(Join-Path $ops 'evidence\153'),(Join-Path $ops 'evidence\154'),(Join-Path $ops 'evidence\154\package\media'),(Join-Path $lane 'lab\media')) {
                        $marker=Join-Path $dir 'fixture.REVOKED'; [IO.File]::WriteAllText($marker,'')
                        try { Reject { Invoke-153Apply } 'STOP or revocation' } finally { [IO.File]::Delete($marker) }
                    }
                    Check (!$calls.Count -and ![IO.File]::Exists((Join-Path $custody 'intent.json'))) 'source veto spent or changed the fixture'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; Check ($grant.body.StartsWith('AUTHORIZE 154 TERMINAL CUSTODY v1:')) 'wrong custody scope'
                    $grant.body=$grant.body.Replace('154 TERMINAL','153 TERMINAL'); Reject { Assert-153Owner $grant $clockStart } 'unedited'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.user.login='not-owner'; Reject { Assert-153Owner $grant $clockStart } 'unedited'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.issue_url=$grant.issue_url.Replace('issues/13','issues/219'); Reject { Assert-153Owner $grant $clockStart } 'unedited'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.created_at=$proof.Finished.AddMinutes(-1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'"); $grant.updated_at=$grant.created_at; Reject { Assert-153Owner $grant $clockStart } 'window'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.updated_at='changed'; Reject { Assert-153Owner $grant ([datetimeoffset]::UtcNow) } 'unedited'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.body+=' '; Reject { Assert-153Owner $grant ([datetimeoffset]::UtcNow) } 'unedited'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.created_at=$clockStart.AddDays(-1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'"); $grant.updated_at=$grant.created_at; Reject { Assert-153Owner $grant ([datetimeoffset]::UtcNow) } 'window'
                    $result=Invoke-153Apply; Check ($result.Action -ceq 'PowerOffObserved' -and ($calls -join ',') -ceq 'checkpoint,off') 'missing successful effect order'; Reject { Invoke-153Verify } 'Fresh native process'
                    & "$PSHOME\powershell.exe" -NoProfile -NonInteractive -File $PSCommandPath -FreshFixture $top -Cutoff $Expires; Check ($LASTEXITCODE -eq 0 -and [IO.File]::Exists((Join-Path $custody 'off.json'))) 'fresh fixture process failed'
                    Reject { Invoke-153Apply } 'spent custody'; Check ($calls.Count -eq 2) 'successful run repeated'
                }
                default {
                    $why=@{SavedFrame='Saved terminal';RedimSaved='Saved terminal';UndimmedSaved='Saved terminal';LiveFrame='Live terminal';DimmedLive='Live terminal';WrongId='Changed Saved identity';Tree='historical checkpoint';SavedParent='ancestry';SourceStop='STOP or revocation';PriorStop='STOP or revocation';CustodyStop='STOP or revocation';LateOwner='unedited'}[$mode]
                    Reject { Invoke-153Apply } $why
                    Check (($calls -join ',') -ceq 'checkpoint' -and ![IO.File]::Exists((Join-Path $custody 'poweroff.json'))) "unsafe off after $mode"
                    Check ([IO.File]::Exists((Join-Path $custody 'saved.json')) -eq ($mode -ceq 'LateOwner')) "incorrect Saved observation after $mode"
                    Reject { Invoke-153Apply } 'spent custody'; Check ($calls.Count -eq 1) 'partial spend repeated'
                }
            }
        } finally { foreach ($handle in $handles) { $handle.Dispose() } }
    }
    if (!$FreshFixture) { 'PASS: host-only 154 custody contracts; no real VM, owner decision or protected store used.' }
} finally { if (!$FreshFixture) { [IO.Directory]::Delete($parent,$true) } }
