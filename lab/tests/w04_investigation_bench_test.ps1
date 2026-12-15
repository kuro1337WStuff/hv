#Requires -Version 5.1
# Native, host-only adapter contract. Providers below never select any real VM,
# install a grant, open Program Files, contact a board, or call Hyper-V/CIM.
Set-StrictMode -Version Latest; $ErrorActionPreference='Stop'
$lab=Split-Path $PSScriptRoot -Parent
. (Join-Path $lab 'WindowsBootCampaign.ps1')
. (Join-Path $lab 'HvConsole.ps1')
. (Join-Path $lab 'W04InvestigationBench.ps1')
$runner=[scriptblock]::Create([IO.File]::ReadAllText((Join-Path $lab 'Invoke-WindowsBootCampaign.ps1')))
foreach ($name in 'Get-CampaignHash','Get-BenchGuid') {
    $fn=@($runner.Ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -ceq $name })
    if ($fn.Count -ne 1) { throw "Missing runner declaration $name" }; . ([scriptblock]::Create($fn[0].Extent.Text))
}
function Check($Ok,[string]$Why) { if (!$Ok) { throw $Why } }
function Refuses([scriptblock]$Action,[string]$Why) {
    try { & $Action } catch { if (!$_.Exception.Message.Contains($Why)) { throw }; return }; throw "Expected refusal: $Why"
}
function Get-Post155Root { return $src }
function Assert-WindowsCampaignProtection($Path,$Root) {
    Check ($Root -cin $src,$ctx.Root -and $Path.StartsWith($Root+'\',[StringComparison]::Ordinal)) 'outside fixture'
    Assert-WindowsCampaignPlainPath $Path
}
function Assert-W04Authority($C) {
    Check ([object]::ReferenceEquals($ctx,$C)) 'wrong lease'
    if ($mode -cin 'Veto','SavedVeto' -and $phases.ContainsKey('poweroff-intent')) { throw 'fixture veto' }
    $log.Add('guard')
}
function Write-W04Phase($C,$D,$Phase,$Body) {
    Check ($log[-1] -ceq 'guard' -and $Body.EndsWith("`n")) 'unguarded record'
    if ($phases.ContainsKey($Phase)) { throw 'spent phase' }
    $phases.Add($Phase,$Body); $log.Add($Phase)
    if ($mode -ceq 'SavedDrift' -and $Phase -ceq 'preserve-intent') { $vm.State='Running' }
    if ($mode -ceq 'SavedChildChanged' -and $Phase -ceq 'poweroff-intent') { $snaps[1].State='Off' }
    return (Get-WindowsCampaignLineHash @($Phase))
}
function Get-VM($Id,$ErrorAction) {
    Check ($Id -eq [guid]$wcVm -and $ErrorAction -ceq 'Stop') 'wrong power state selector'
    return $vm
}
function Get-BenchView($State,$DvdPath,$DriveId,[switch]$FirstBoot,[switch]$Post154View) {
    Check ($FirstBoot -and $Post154View -and !$DriveId -and $benchId -eq [guid]$wcVm -and $benchName -ceq 'HV-SVM-L1-A') 'wrong shared inventory selector'
    if ($vm.State -cne $State -or $disc.Path -cne $DvdPath) { throw 'unexpected fixture inventory' }
    return @{VM=$vm; DVD=$disc; Snaps=$snaps.ToArray()}
}
function Get-HvConsoleFrame($VmId) {
    Check ($VmId -eq [guid]$wcVm) 'wrong live selector'
    $image=$script:live
    if ($script:vm -and $script:vm.State -ceq 'Saved' -and $mode -cne 'SavedWrongSource') {
        $image=$script:saved
        if ($mode -ceq 'SavedLostDuringFrame' -and $phases.ContainsKey('poweroff-intent')) { $snaps.RemoveAt(1) }
    }
    $captured=[datetime]::UtcNow
    if ($script:vm -and $mode -ceq 'StaleCapture' -and $phases.ContainsKey('start-intent')) { $captured=$script:sampleStart }
    return @{VmId=$VmId;Width=1024;Height=768;ImageData=$image;CapturedUtc=$captured}
}
function Get-VMDvdDrive($VMSnapshot,$ErrorAction) {
    Check ($VMSnapshot.Id -ceq $child) 'wrong snapshot DVD query'
    $owner=if ($mode -ceq 'WrongDvdChild') { $parentId } else { $VMSnapshot.Id }
    $suffix=if ($mode -ceq 'WrongDvdAddress') { $fixtureSuffix.Replace('\0\0\D','\0\1\D') } else { $fixtureSuffix }
    return @{Id="Microsoft:$($owner.ToUpperInvariant())\$suffix";Path=$d.Source.DvdPath}
}
function Get-CimInstance($Namespace,$ClassName,$Filter,$ErrorAction) {
    Check ($Namespace -ceq 'root/virtualization/v2') 'wrong CIM namespace'
    if ($ClassName -ceq 'Msvm_VirtualSystemManagementService') { return 'test-service' }
    Check ($ClassName -ceq 'Msvm_VirtualSystemSettingData' -and $Filter -ceq "ElementName='$($snaps[1].Name)'" ) 'wrong Saved CIM query'
    $id=if ($mode -ceq 'WrongCim') { $parentId } else { $child }
    return @{ElementName=$snaps[1].Name;InstanceID="Microsoft:$id";VirtualSystemType='RealizedSnapshot'}
}
function Invoke-CimMethod($InputObject,$MethodName,$Arguments,$ErrorAction) {
    Check ($InputObject -ceq 'test-service' -and $MethodName -ceq 'GetVirtualSystemThumbnailImage' -and $Arguments.TargetSystem.InstanceID -ceq "Microsoft:$child" -and
        $Arguments.WidthPixels -eq 1024 -and $Arguments.HeightPixels -eq 768) 'wrong Saved thumbnail'
    return @{ReturnValue=0;ImageData=$script:saved}
}
function Checkpoint-VM($VM,$SnapshotName,[switch]$Passthru,[switch]$Confirm,$ErrorAction) {
    Check ($log[-1] -ceq 'guard' -and $phases.ContainsKey('preserve-intent') -and $Passthru -and !$Confirm -and $VM.Id -ceq $wcVm) 'checkpoint before guarded intent'
    $log.Add('checkpoint'); if ($mode -cin 'Uncertain','SavedUncertain') { throw 'uncertain provider result' }
    $s=@{VMId=$wcVm;Id=$child;ParentSnapshotId=$parentId;Name=$SnapshotName;SnapshotType='Standard';State='Saved'}
    $snaps.Add($s); $VM.ParentSnapshotId=$child; return $s
}
function Remove-VMSavedState($VM,$VMSnapshot,[switch]$Confirm,$ErrorAction) {
    Check (!$VMSnapshot -and [object]::ReferenceEquals($VM,$script:vm) -and $VM.State -ceq 'Saved' -and !$Confirm -and $ErrorAction -ceq 'Stop') 'not the working saved VM'
    Check ($log[-1] -ceq 'guard' -and $phases.ContainsKey('poweroff-intent') -and $phases.saved.Contains("savedSource=$(Get-W04PlaneHash $script:saved)`n")) 'no guarded saved-source proof'
    Check ($VM.ParentSnapshotId -ceq $child -and $snaps[1].State -ceq 'Saved') 'no rollback point'
    $log.Add('remove-working-save'); $VM.State='Off'
    if ($mode -ceq 'SavedLostChild') { $snaps.RemoveAt(1) }
    if ($mode -ceq 'SavedRemoveUncertain') { throw 'uncertain working state removal' }
}
function Stop-VM($VM,[switch]$TurnOff,[switch]$Force,[switch]$Confirm,$ErrorAction) {
    Check ($log[-1] -ceq 'guard' -and $phases.ContainsKey('poweroff-intent') -and $TurnOff -and $Force -and !$Confirm -and $VM.Id -ceq $wcVm) 'TurnOff without Saved intent'
    $log.Add('power'); $VM.State='Off'
}
function Set-VMDvdDrive($VMDvdDrive,$Path,[switch]$Confirm,$ErrorAction) {
    Check ($log[-1] -ceq 'guard' -and $phases.ContainsKey('boot-intent') -and $vm.State -ceq 'Off' -and [object]::ReferenceEquals($disc,$VMDvdDrive) -and $Path -ceq $newIso -and !$Confirm) 'bad mount edge'
    $log.Add('mount'); $VMDvdDrive.Path=$Path
}
function Start-VM($VM,[switch]$Confirm,$ErrorAction) {
    Check ($log[-1] -ceq 'guard' -and $phases.ContainsKey('start-intent') -and $VM.Id -ceq $wcVm -and $VM.State -ceq 'Off' -and $disc.Path -ceq $newIso -and !$Confirm) 'bad start edge'
    $log.Add('start'); $VM.State='Running'; if ($mode -ceq 'StartUncertain') { throw 'uncertain start' }
}
function Wait-W04Capture($C,$Clock,$At) {
    Assert-W04Authority $C; $log.Add("sample$At")
    # Compress the real sampling intervals, but still cross a Windows clock
    # tick. Two back-to-back UtcNow reads can otherwise be identical on CI.
    $script:sampleStart=[datetime]::UtcNow
    if (![Threading.SpinWait]::SpinUntil([Func[bool]]{ [datetime]::UtcNow -gt $script:sampleStart },1000)) {
        throw 'Fixture clock did not advance.'
    }
}
function FileHash($Path) { return (Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant() }
$top=[IO.Directory]::CreateDirectory((Join-Path ([IO.Path]::GetTempPath()) ('w04-bench-'+[guid]::NewGuid().ToString('N')))).FullName
try {
    $src=(New-Item -ItemType Directory -Path (Join-Path $top 'source')).FullName
    $null=New-Item -ItemType Directory -Path (Join-Path $src 'media')
    $bytes=[byte[]](3,4,5); $oldPin=Get-CampaignHash ([IO.MemoryStream]::new($bytes)); $oldIso=Join-Path $src "media\$oldPin.iso"; [IO.File]::WriteAllBytes($oldIso,$bytes)
    $targetBytes=[byte[]](6,7,8); $newPin=Get-CampaignHash ([IO.MemoryStream]::new($targetBytes))
    $run='a'*32; $rowRun='b'*32; $parentId='11111111-1111-1111-1111-111111111111'; $child='22222222-2222-2222-2222-222222222222'
    $fixtureSuffix='DC6B10A6-E4B8-4986-811E-7960418A3DDB\0\0\D'
    $live=[byte[]]::new(1024*768*2+5); $saved=[byte[]]::new($live.Length); $live[0]=99; $saved[0]=44
    $live[5]=0x6d; $live[6]=0xd7; $saved[5]=0xa6; $saved[6]=0x6b
    $vm=$null
    $png=Join-Path $src "$run.console-15.png"; Save-HvConsoleFrame (Get-HvConsoleFrame ([guid]$wcVm)) $png
    $source=@{Run=$run;FramePath=$png;Frame=(FileHash $png);DvdPath=$oldIso;Media=$oldPin;Parent=$parentId;Tree=(Get-WindowsCampaignLineHash @("$parentId||off"))}
    foreach ($mode in 'WrongTarget','ForeignSnapshot','WrongLive','WrongSaved','WrongCim','WrongDvdChild','WrongDvdAddress','Veto','Uncertain','StartUncertain','StaleCapture','Good',
        'Paused','SavedV1','SavedWrongSource','SavedDrift','SavedUncertain','SavedChildChanged','SavedVeto','SavedLostDuringFrame',
        'SavedLostChild','SavedRemoveUncertain','SavedGood') {
        $ctx=@{Version=2;Root=(New-Item -ItemType Directory -Path (Join-Path $top $mode)).FullName}; $null=New-Item -ItemType Directory -Path (Join-Path $ctx.Root 'media')
        $newIso=Join-Path $ctx.Root "media\$newPin.iso"; [IO.File]::WriteAllBytes($newIso,$targetBytes)
        $vm=@{Id=$wcVm;Name='HV-SVM-L1-A';State='Running';ParentSnapshotId=$parentId}; $disc=@{Id="Microsoft:$($wcVm.ToUpperInvariant())\$fixtureSuffix";Path=$oldIso}
        $snaps=[Collections.Generic.List[object]]::new(); $snaps.Add(@{VMId=$wcVm;Id=$parentId;ParentSnapshotId=$null;State='Off';SnapshotType='Standard';Name='source'})
        $log=[Collections.Generic.List[string]]::new(); $phases=@{}; $d=@{Action='Preserve';Source=$source;Row=@{Run=$rowRun;Sha256=$newPin}}
        $live[-1]=0; $saved[-1]=0
        if ($mode.StartsWith('Saved')) { $vm.State='Saved' }
        switch ($mode) {
            Paused { $vm.State='Paused'; Refuses { Invoke-W04BenchAction $ctx $d } 'not covered' }
            SavedV1 { $ctx.Version=1; Refuses { Invoke-W04BenchAction $ctx $d } 'not covered' }
            SavedWrongSource { Refuses { Invoke-W04BenchAction $ctx $d } 'Working saved thumbnail' }
            SavedDrift { Refuses { Invoke-W04BenchAction $ctx $d } 'unexpected fixture inventory' }
            SavedUncertain { Refuses { Invoke-W04BenchAction $ctx $d } 'uncertain provider'; Refuses { Invoke-W04BenchAction $ctx $d } 'spent phase' }
            SavedChildChanged { Refuses { Invoke-W04BenchAction $ctx $d } 'checkpoint identity' }
            SavedVeto { Refuses { Invoke-W04BenchAction $ctx $d } 'fixture veto' }
            SavedLostDuringFrame { Refuses { Invoke-W04BenchAction $ctx $d } 'Rollback inventory changed' }
            SavedLostChild { Refuses { Invoke-W04BenchAction $ctx $d } 'checkpoint identity' }
            SavedRemoveUncertain { Refuses { Invoke-W04BenchAction $ctx $d } 'uncertain working state removal' }
            WrongTarget { $vm.Id=$child; Refuses { Invoke-W04BenchAction $ctx $d } 'VM target' }
            ForeignSnapshot { $snaps[0].VMId=$child; Refuses { Invoke-W04BenchAction $ctx $d } 'Foreign' }
            WrongLive { $live[-1]=1; Refuses { Invoke-W04BenchAction $ctx $d } 'Live thumbnail differs' }
            WrongSaved { $saved[-1]=1; Refuses { Invoke-W04BenchAction $ctx $d } 'Saved thumbnail differs' }
            WrongCim { Refuses { Invoke-W04BenchAction $ctx $d } 'CIM checkpoint binding' }
            WrongDvdChild { Refuses { Invoke-W04BenchAction $ctx $d } 'Saved predecessor DVD mismatch' }
            WrongDvdAddress { Refuses { Invoke-W04BenchAction $ctx $d } 'Saved predecessor DVD mismatch' }
            Veto { Refuses { Invoke-W04BenchAction $ctx $d } 'fixture veto' }
            Uncertain { Refuses { Invoke-W04BenchAction $ctx $d } 'uncertain provider'; Refuses { Invoke-W04BenchAction $ctx $d } 'spent phase' }
            default { Invoke-W04BenchAction $ctx $d }
        }
        $effects=@($log | Where-Object { $_ -cne 'guard' }) -join ','
        if ($mode -cin 'WrongTarget','ForeignSnapshot','WrongLive','Paused','SavedV1','SavedWrongSource') { Check (!$effects) "unexpected effects $effects"; continue }
        if ($mode -ceq 'SavedDrift') { Check ($effects -ceq 'preserve-intent') 'switched paths after intent'; continue }
        if ($mode -cin 'WrongSaved','WrongCim','WrongDvdChild','WrongDvdAddress','Uncertain','SavedUncertain') { Check ($effects -ceq 'preserve-intent,checkpoint') "partial replay $effects"; continue }
        if ($mode -cin 'Veto','SavedVeto','SavedChildChanged','SavedLostDuringFrame') { Check ($effects -ceq 'preserve-intent,checkpoint,saved,poweroff-intent' -and $vm.State -cne 'Off') 'veto or changed checkpoint crossed'; continue }
        if ($mode -cin 'SavedLostChild','SavedRemoveUncertain') { Check ($effects -ceq 'preserve-intent,checkpoint,saved,poweroff-intent,remove-working-save') 'credited unverified transition'; continue }
        $transition=if ($mode -ceq 'SavedGood') { 'remove-working-save' } else { 'power' }
        Check ($effects -ceq "preserve-intent,checkpoint,saved,poweroff-intent,$transition,poweroff") 'wrong preservation order'
        $d.Action='VerifyOff'; $d.ApplyPid=$PID; $d.Observed=[datetime]::UtcNow.Ticks; $d.SavedPlane=Get-W04PlaneHash $saved
        $d.SavedTree=Get-WindowsCampaignLineHash @("$parentId||off","$child|$parentId|saved"); $d.SavedChild=$child
        Refuses { Invoke-W04BenchAction $ctx $d } 'fresh process'
        # Boot is an already-authorized fixture decision. Ledger tests separately
        # prove only an actual independently verified Off receipt issues one.
        $d.Action='Boot'; $d.OffHash='9'*64; $log.Clear()
        if ($mode -ceq 'StartUncertain') {
            Refuses { Invoke-W04BenchAction $ctx $d } 'uncertain start'
            Refuses { Invoke-W04BenchAction $ctx $d } 'unexpected fixture inventory'
            Check ((@($log | Where-Object { $_ -cne 'guard' }) -join ',') -ceq 'boot-intent,mount,start-intent,start') 'retried uncertain start'; continue
        }
        if ($mode -ceq 'StaleCapture') {
            Refuses { Invoke-W04BenchAction $ctx $d } 'Stale or late capture'
            Check (!$phases.ContainsKey('boot') -and ![IO.File]::Exists((Join-Path $ctx.Root "$rowRun.console-1.png"))) 'stale frame credited'
            continue
        }
        Invoke-W04BenchAction $ctx $d
        Check ((@($log | Where-Object { $_ -cne 'guard' }) -join ',') -ceq 'boot-intent,mount,start-intent,start,sample1,sample5,sample15,boot') 'wrong boot evidence order'
        foreach ($at in 1,5,15) { Check ($phases.boot.Contains("frame$at=$(FileHash (Join-Path $ctx.Root "$rowRun.console-$at.png"))`n")) 'wrong protected capture hash' }
    }
    'W04 investigation native adapter contracts passed.'
} finally { [IO.Directory]::Delete($top,$true) }
