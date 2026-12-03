#Requires -Version 5.1
# Host contracts. Only fixture functions model provider, ACL and GitHub responses;
# exercise the actual tree/frame checks, spend order, STOP scans and receipt writer.
[CmdletBinding()]param([string]$FreshFixture,[string]$Cutoff)
$PreviewScriptSha256=''
Set-StrictMode -Version Latest; $ErrorActionPreference='Stop'
$lab=Split-Path -Parent $PSScriptRoot
. (Join-Path $lab 'WindowsBootCampaign.ps1')
function Load-153Declarations([string]$File,[string[]]$Names) {
    $t=$null; $e=$null; $ast=[Management.Automation.Language.Parser]::ParseFile((Join-Path $lab $File),[ref]$t,[ref]$e)
    if ($e.Count) { throw $e[0] }
    foreach ($fn in $ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] }) {
        if (!$Names -or $fn.Name -in $Names) { $fn.Extent.Text }
    }
}
. ([scriptblock]::Create(((Load-153Declarations 'Invoke-Preserve153.ps1') -join "`n")))
. ([scriptblock]::Create(((Load-153Declarations 'Invoke-WindowsBootCampaign.ps1' @('Get-BenchGuid','Assert-BenchAbsent','Assert-CampaignPlain')) -join "`n")))
function Check([bool]$Value,[string]$Reason) { if (!$Value) { throw $Reason } }
function Reject([scriptblock]$Action,[string]$Reason) {
    try { $null=& $Action } catch { if (!$_.Exception.Message.Contains($Reason)) { throw }; return }; throw "Expected refusal: $Reason"
}
function Assert-InstalledItem($Path,[switch]$CampaignRoot) { if ($Path -cne $custody -or !$CampaignRoot) { throw 'fixture ACL scope' } }
function Assert-WindowsCampaignProtection($Path,$Root) { if ($Root -cne $custody -or !$Path.StartsWith($custody+'\') -or ![IO.File]::Exists($Path)) { throw 'fixture file scope' } }
function Open-WindowsCampaignFile($Path) { if (!$Path.StartsWith($top+'\')) { throw 'unexpected fixture read' }; [IO.File]::Open($Path,'Open','Read','Read') }
function Assert-WindowsCampaignBoard($C,$Text) { if ($Text -cne 'fixture release') { throw 'board changed' } }
function Read-WindowsCampaignOwnerComment($Id) {
    $date=$clockStart.AddSeconds(-5).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
    [pscustomobject]@{id=$Id;user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$Id";body=(Get-153OwnerText $InspectionSha256 $Expires);created_at=$date;updated_at=$date}
}
function Get-BenchView($State,$DvdPath,$DriveId,[switch]$FirstBoot) {
    if ($vm.State -cne $State -or $DvdPath -cne $media -or !$FirstBoot) { throw 'fixture bench state changed' }
    return @{VM=$vm;DVD=@{Id='fixed-drive'};Snaps=$snaps.ToArray()}
}
function Get-VMDvdDrive($VMSnapshot) { if ($VMSnapshot.Id -eq $cold) { @{Path='old.iso'} } else { @{Path=$media} } }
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
    $s=[pscustomobject]@{Name=$checkpointName;VMId=$benchId;Id=$child;ParentSnapshotId=$cold;State='Saved';SnapshotType='Standard'}
    $vm.ParentSnapshotId=$child; $snaps.Add($s); return $s
}
function Checkpoint-VM($VM,$SnapshotName,[switch]$Passthru,[switch]$Confirm) {
    Check ($VM.Id -eq $benchId -and $SnapshotName -ceq $checkpointName -and $Passthru -and !$Confirm -and [IO.File]::Exists((Join-Path $custody 'intent.json'))) 'checkpoint without spend'
    $calls.Add('checkpoint'); $s=Add-FixtureSaved
    switch ($mode) {
        WrongId { return [pscustomobject]@{VMId=$benchId;Id='ffffffff-ffff-ffff-ffff-ffffffffffff'} }
        SavedFrame { $savedPixels[10]=8 }
        LiveFrame { $live[10]=8 }
        Tree { $snaps[0].State='Saved' }
        SourceStop { [IO.File]::WriteAllText((Join-Path $source '153.REVOKED'),'') }
        CustodyStop { [IO.File]::WriteAllText((Join-Path $custody 'STOP'),'') }
    }; return $s
}
function Stop-VM($VM,[switch]$TurnOff,[switch]$Force,[switch]$Confirm) {
    Check ($VM.Id -eq $benchId -and $TurnOff -and $Force -and !$Confirm -and [IO.File]::Exists((Join-Path $custody 'saved.json'))) 'poweroff without saved evidence'
    $calls.Add('off'); $VM.State='Off'
}
$benchName='fixture-A'; $benchId=[guid]'aaaaaaaa-0000-0000-0000-000000000001'; $run='fixture-153'; $checkpointName='Fixture terminal'; $operation='fixture-checkpoint-verify-off'
$planPin='1'*64; $bootPin='2'*64; $isoPin='3'*64; $selfPin='4'*64; $pngPin='5'*64; $ApprovalId='8000000000'
$clockStart=[datetimeoffset]::UtcNow; $Expires=if ($FreshFixture) { $Cutoff } else { $clockStart.AddHours(1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'") }; $cutoffTime=ConvertTo-WindowsCampaignTime $Expires; $remaining=$cutoffTime-$clockStart; $clock=[Diagnostics.Stopwatch]::StartNew()
$child='bbbbbbbb-0000-0000-0000-000000000001'; $ids=@(1..22 | ForEach-Object { 'aaaaaaaa-0000-0000-0000-'+$_.ToString('D12') }); $cold=$ids[-1]; $media='fixture.iso'; $vmStore='C:\fixture'
$proof=@{Plan=@{Baseline=@{parent=$ids[-2];dvdPath='old.iso'}; PolicySha256=(Get-153TextHash 'fixture release')}; Ids=$ids; Complete='6'*64}
$treePin=Get-153TextHash ((@(for ($i=0;$i -lt 22;$i++) { $p=if ($i) { $ids[$i-1] } else { '' }; "$($ids[$i])|$p|Off" }) -join "`n")+"`n")
$temp=[IO.Path]::GetTempPath(); $parent=if (!$FreshFixture) { [IO.Directory]::CreateDirectory((Join-Path $temp ('custody153-'+[guid]::NewGuid().ToString('N')))).FullName } else {
    $dir=[IO.DirectoryInfo]::new($FreshFixture); if ($dir.Name -cne 'Good' -or $dir.Parent.Name -cnotmatch '\Acustody153-[a-f0-9]{32}\z' -or $dir.Parent.Parent.FullName.TrimEnd('\') -ine $temp.TrimEnd('\')) { throw 'Expected private host fixture.' }; $dir.Parent.FullName
}
try {
    $modes=if ($FreshFixture) { 'Fresh' } else { 'Spent','SavedFrame','LiveFrame','WrongId','Tree','SourceStop','CustodyStop','Good' }
    foreach ($mode in $modes) {
        $top=if ($FreshFixture) { $FreshFixture } else { Join-Path $parent $mode }; $custody=Join-Path $top 'custody'; $source=Join-Path $top 'source'; $ops=Join-Path $top 'ops'; $sessionRoot=Join-Path $top 'session'; $lane=Join-Path $top 'lane'
        if (!$FreshFixture) {
            foreach ($dir in $custody,(Join-Path $source 'media'),(Join-Path $ops 'evidence\153'),$sessionRoot,$lane) { $null=[IO.Directory]::CreateDirectory($dir) }
            [IO.File]::WriteAllText((Join-Path $custody 'Invoke-Preserve153.ps1'),'fixture'); [IO.File]::WriteAllText((Join-Path $ops 'windows_l2.json'),'fixture release')
        }
        $handles=[Collections.Generic.List[IDisposable]]::new(); $calls=[Collections.Generic.List[string]]::new(); $snaps=[Collections.Generic.List[object]]::new()
        $live=[byte[]]::new(1024*768*2); $live[7]=44; $livePin=Get-153PixelHash $live; $savedPixels=[byte[]]::new($live.Length); $savedPixels[7]=11; $savedPin=Get-153PixelHash $savedPixels
        for ($i=0;$i -lt 22;$i++) { $snaps.Add([pscustomobject]@{Name="original $i";VMId=$benchId;Id=$ids[$i];ParentSnapshotId=$(if ($i) { $ids[$i-1] } else { '' });State='Off';SnapshotType='Standard'}) }
        $snaps[21].Name="Windows campaign before $run"; $vm=[pscustomobject]@{Id=$benchId;State='Running';ConfigurationLocation=(Join-Path $vmStore $benchName);ParentSnapshotId=$cold}
        try {
            $InspectionSha256=''; $v=Get-153View 'Running' ''; $InspectionSha256=$v.Digest
            if ($FreshFixture) { $null=Add-FixtureSaved; $vm.State='Off'; $result=Invoke-153Verify; Check ($result.Action -ceq 'VerifiedOff' -and $result.CheckpointIds.Count -eq 23 -and !$calls.Count) 'fresh receipt missing'; continue }
            switch ($mode) {
                Spent { [IO.File]::WriteAllText((Join-Path $custody 'intent.json'),'partial'); Reject { Invoke-153Apply } 'spent custody'; Check (!$calls.Count) 'spent intent repeated checkpoint' }
                Good {
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.updated_at='changed'; Reject { Assert-153Owner $grant ([datetimeoffset]::UtcNow) } 'unedited'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.body+=' '; Reject { Assert-153Owner $grant ([datetimeoffset]::UtcNow) } 'unedited'
                    $grant=Read-WindowsCampaignOwnerComment $ApprovalId; $grant.created_at=$clockStart.AddDays(-1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'"); $grant.updated_at=$grant.created_at; Reject { Assert-153Owner $grant ([datetimeoffset]::UtcNow) } 'window'
                    $result=Invoke-153Apply; Check ($result.Action -ceq 'PowerOffObserved' -and ($calls -join ',') -ceq 'checkpoint,off') 'missing successful effect order'; Reject { Invoke-153Verify } 'Fresh native process'
                    & "$PSHOME\powershell.exe" -NoProfile -NonInteractive -File $PSCommandPath -FreshFixture $top -Cutoff $Expires; Check ($LASTEXITCODE -eq 0 -and [IO.File]::Exists((Join-Path $custody 'off.json'))) 'fresh fixture process failed'
                    Reject { Invoke-153Apply } 'spent custody'; Check ($calls.Count -eq 2) 'successful run repeated'
                }
                default {
                    $why=@{SavedFrame='Saved terminal';LiveFrame='Live terminal';WrongId='Changed Saved identity';Tree='22-node';SourceStop='STOP or revocation';CustodyStop='STOP or revocation'}[$mode]
                    Reject { Invoke-153Apply } $why; Check (($calls -join ',') -ceq 'checkpoint' -and ![IO.File]::Exists((Join-Path $custody 'poweroff.json'))) "unsafe off after $mode"
                    Reject { Invoke-153Apply } 'spent custody'; Check ($calls.Count -eq 1) 'partial spend repeated'
                }
            }
        } finally { foreach ($handle in $handles) { $handle.Dispose() } }
    }
    if (!$FreshFixture) { 'PASS: host-only 153 custody contracts; no real VM, owner decision or protected store used.' }
} finally { if (!$FreshFixture) { [IO.Directory]::Delete($parent,$true) } }
