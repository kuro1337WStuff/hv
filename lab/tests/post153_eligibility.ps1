#Requires -Version 5.1
# Driven by post153_package_test.py with an ordinary, disposable package only.
# No module installation, network, Hyper-V invocation, authority or spend.
param([Parameter(Mandatory)][string]$Fixture)
$ErrorActionPreference='Stop'; Set-StrictMode -Version Latest
$Fixture=[IO.Path]::GetFullPath($Fixture)
if (!$Fixture.StartsWith([IO.Path]::GetTempPath(),[StringComparison]::OrdinalIgnoreCase)) { throw 'Fixture must be disposable.' }
$lab=Split-Path -Parent $PSScriptRoot
. (Join-Path $lab 'WindowsBootCampaign.ps1')
function Check([bool]$ok,[string]$why) { if (!$ok) { throw $why } }
function Refuses([scriptblock]$action,[string]$reason) {
    try { $null=& $action } catch { if ($_.Exception.Message -notmatch $reason) { throw }; return }; throw "Missing refusal: $reason"
}
function Put([string]$path,[string]$text) {
    if (!$path.StartsWith($Fixture+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Outside fixture.' }
    [IO.File]::WriteAllText($path,$text,[Text.UTF8Encoding]::new($false))
}
$roots=@{Source=(Join-Path $Fixture 'source');Next=(Join-Path $Fixture 'next');Custody=(Join-Path $Fixture 'custody')}
function Get-Post153Roots { return $roots }
function Assert-WindowsCampaignProtection([string]$Path,[string]$Root) {
    Check ($Root.StartsWith($Fixture+'\') -and ($Path -ceq $Root -or $Path.StartsWith($Root+'\'))) 'Outside fixture root.'
    Assert-WindowsCampaignPlainPath $Path
}
$fx=ConvertFrom-Json ([IO.File]::ReadAllText((Join-Path $Fixture 'fixture.json')))
Check ($wcCaller -ceq '6069123c509e2ed2a1362f50b15b0814a14a74160e2b19bd8d455b214f5d9cb5' -and $wcSourceBoot -ceq 'c05e7d4f45846eb45d0698f58b6c54ef143f6152ea92000db21c0fef461de145') 'Expected real initial trust anchors.'
# Substitute disposable preimages in this process only; same parser, chain,
# checked handles, grant checks, decision engine and machine preflight as installed.
$wcCaller=$fx.caller; $wcDvdPins.return=$fx.retained; $wcOldIds=$fx.old_ids
$wcSourcePlan=$fx.source_plan; $wcSourceBoot=$fx.boot; $wcSourceComplete=$fx.complete
$wcCustodyModule=$fx.module; $wcCustodyInspection=$fx.inspection
$custodyBody="AUTHORIZE 153 TERMINAL CUSTODY v1: ledger=13 bench=A vm=$wcVm plan=$wcSourcePlan run=$wcSourceRun module=$wcCustodyModule inspection=$wcCustodyInspection operation=checkpoint-standard-once-verify-saved-turnoff-once expires=$($fx.custody_expires); one Standard checkpoint, verify Saved frame then one TurnOff; fresh verify Off only. B held; STOP veto; no retry or boot."
$wcSourceIssued='2020-01-01T00:00:00Z'
$original=Get-WindowsCampaignPlan (Join-Path $roots.Source 'campaign.plan')
$planPath=Join-Path $roots.Next 'campaign.plan'; $bytes=[IO.File]::ReadAllText($planPath)
$next=Get-WindowsCampaignPlan $planPath; $grant=$wcSourceGrant+2L; $grantBody=$next.OwnerText
function Read-WindowsCampaignOwnerComment([long]$Id) {
    if ($Id -eq $wcSourceGrant) { $body=$original.OwnerText; $created=$wcSourceIssued }
    elseif ($Id -eq ($wcSourceGrant+1L)) { $body=$custodyBody; $created=$fx.custody_issued }
    elseif ($Id -eq $script:grant) { $body=$grantBody; $created=$fx.issued } else { throw 'Unexpected ledger lookup.' }
    return @{id=$Id;user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';
        html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$Id";created_at=$created;updated_at=$created;body=$body}
}
$ops=[IO.Directory]::CreateDirectory((Join-Path $Fixture 'ops')).FullName; $board=Join-Path $ops 'windows_l2.json'
[IO.File]::Copy((Join-Path $roots.Next 'windows_l2.proposed.json'),$board)
$selector=Join-Path $roots.Next 'grant.id'; Put $selector ([string]$grant)
function Open-Fixture($handles) { Open-WindowsBootCampaign $roots.Next $board $ops $next.PlanSha256 $wcVm $handles }
function Try-Opening { $h=[Collections.Generic.List[IDisposable]]::new(); try { Open-Fixture $h } finally { foreach ($s in $h) { $s.Dispose() } } }
$wrongStore=[IO.Directory]::CreateDirectory((Join-Path $Fixture 'other')).FullName
[IO.File]::Copy($planPath,(Join-Path $wrongStore 'campaign.plan'))
Refuses { Open-WindowsBootCampaign $wrongStore $board $ops $next.PlanSha256 $wcVm } 'installation root'
Put $planPath ([IO.File]::ReadAllText((Join-Path $roots.Source 'campaign.plan')))
Refuses { Open-WindowsBootCampaign $roots.Next $board $ops $wcSourcePlan $wcVm } 'installation root'
foreach ($bad in $bytes.Replace('219 W04','263 W05'),$bytes.Replace($next.Rows[0].run,$wcSourceRun),$bytes.Replace($wcCaller,$wcDvdPins.return),
    $bytes.Replace("row=$($next.Rows[0].trial)",'row=153'),$bytes.Replace('dvd=protected-153','dvd=return'),($bytes+($bytes.Split("`n")[-2])+"`n")) {
    Put $planPath $bad; Refuses { Get-WindowsCampaignPlan $planPath } '.'
}
Put $planPath $bytes
Put $selector ([string]$wcSourceGrant); Refuses { Try-Opening } 'fresh grant'; Put $selector ([string]($wcSourceGrant+1L)); Refuses { Try-Opening } 'separate grant'
Put $selector ([string]$grant); $grantBody=$original.OwnerText; Refuses { Try-Opening } 'owner decision'; $grantBody=$next.OwnerText
$correct=$custodyBody; $custodyBody=$original.OwnerText; Refuses { Try-Opening } 'owner decision'; $custodyBody=$correct
$correct=$wcCustodyModule; $wcCustodyModule='0'*64; Refuses { Try-Opening } 'reviewed trial 153 custody'; $wcCustodyModule=$correct
$savedPath=Join-Path $roots.Custody 'saved.json'; $savedBytes=[IO.File]::ReadAllText($savedPath); Put $savedPath ($savedBytes+' ')
Refuses { Try-Opening } 'saved_receipt_sha256'; Put $savedPath $savedBytes
$effect=Join-Path $roots.Source "$wcSourceRun.mount.json"; $originalEffect=[IO.File]::ReadAllText($effect); Put $effect ($originalEffect+' ')
Refuses { Try-Opening } 'completion'; Put $effect $originalEffect
$handles=[Collections.Generic.List[IDisposable]]::new()
try {
    $c=Open-Fixture $handles; $decision=Get-WindowsCampaignDecision $c
    Check ($decision.Action -ceq 'Ready' -and $c.MaxAttempts -eq 1 -and $c.Rows.Count -eq 1 -and $c.Rows[0].issue -eq 219) 'Expected the single unspent fixture row.'
    Check ($c.Baseline.dvdPath -ceq (Join-Path $roots.Source "media\$($fx.retained).iso")) 'Wrong original media path.'
    foreach ($dir in $roots.Source,(Join-Path $roots.Source 'media'),$roots.Custody) {
        $stop=Join-Path $dir '153.REVOKED'; Put $stop ''; Refuses { Get-WindowsCampaignDecision $c } 'revocation'; [IO.File]::Delete($stop)
    }
    $tokens=$null; $errors=$null
    $ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $lab 'Invoke-WindowsBootCampaign.ps1'),[ref]$tokens,[ref]$errors)
    if ($errors.Count) { throw $errors[0] }
    foreach ($fn in $ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] }) { . ([scriptblock]::Create($fn.Extent.Text)) }
    $benchId=[guid]$wcVm; $benchName='HV-SVM-L1-A'; $vmStore=$roots.Next
    $vmFixture=[pscustomobject]@{Id=$benchId;Name=$benchName;Generation=2;Version='10.0';State='Off';MemoryStartup=2GB;DynamicMemoryEnabled=$false;CheckpointType='Standard';AutomaticCheckpointsEnabled=$false;AutomaticStartAction='Nothing';ConfigurationLocation=$vmStore;ParentSnapshotId=$fx.saved}
    $drive=[pscustomobject]@{Id='fixture-drive';Path=$c.Baseline.dvdPath}; $snapPath=$drive.Path
    $snaps=@(foreach ($id in $fx.ids) { [pscustomobject]@{Id=[guid]$id;VMId=$benchId;Name='prior';ParentSnapshotId=[guid]::Empty;State='Off';SnapshotType='Standard'} })
    $snaps+= [pscustomobject]@{Id=[guid]$wcSourceChild;VMId=$benchId;Name='old cold child';ParentSnapshotId=[guid]$fx.ids[-1];State='Off';SnapshotType='Standard'}
    $wcOldTree=Get-WindowsCampaignLineHash @($snaps | Sort-Object Id | ForEach-Object { "$($_.Id)|$($_.ParentSnapshotId)|$($_.State)" })
    $saved=[pscustomobject]@{Id=[guid]$fx.saved;VMId=$benchId;Name='W04 trial 153 preserved terminal';ParentSnapshotId=[guid]$wcSourceChild;State='Saved';SnapshotType='Standard'}; $snaps+=$saved
    function Get-VM($Id) { if ($Id -ne $benchId) { throw 'Foreign VM' }; $vmFixture }
    function Get-VMProcessor($VM) { [pscustomobject]@{Count=2;ExposeVirtualizationExtensions=$true} }
    function Get-VMDvdDrive($VM,$VMSnapshot) { if ($VMSnapshot) { [pscustomobject]@{Path=$snapPath} } else { $script:drive } }
    function Get-VMFirmware($VM) { [pscustomobject]@{SecureBoot='Off'} }
    function Get-VMHardDiskDrive($VM) { }; function Get-VMNetworkAdapter($VM) { }; function Get-VMComPort($VM) { }
    function Get-VMSnapshot($VM) { $snaps }
    function Cold { Get-BenchColdStart $c.Baseline ("Windows campaign before "+$c.Rows[0].run) '' }
    $null=Cold
    $alias=Join-Path $Fixture 'equal-digest.iso'; [IO.File]::Copy($drive.Path,$alias); $drive.Path=$alias; Refuses { Cold } 'device configuration'; $drive.Path=$c.Baseline.dvdPath
    $snapPath=$alias; Refuses { Cold } 'Preserved terminal DVD'; $snapPath=$drive.Path
    $saved.ParentSnapshotId=$fx.ids[-1]; Refuses { Cold } 'terminal checkpoint'; $saved.ParentSnapshotId=$wcSourceChild
    $saved.State='Off'; Refuses { Cold } 'terminal checkpoint'; $saved.State='Saved'
    $snaps[0].State='Saved'; Refuses { Cold } 'historical checkpoint'; $snaps[0].State='Off'
    $vmFixture.State='Saved'; Refuses { Cold } 'power state'; $vmFixture.State='Off'
    $vmFixture.ParentSnapshotId=$wcSourceChild; Refuses { Cold } 'inventory'; $vmFixture.ParentSnapshotId=$fx.saved
    $null=Cold
    Check (![IO.File]::Exists((Join-Path $roots.Next 'campaign.bound'))) 'Review spent or bound the fixture.'
} finally { foreach ($s in $handles) { $s.Dispose() } }
'PASS: post-153 disposable package, protected chains and cold eligibility; no VM action, preservation, grant or guest result.'
