#Requires -Version 5.1
# Native Windows PowerShell host-only contract test. No live installation,
# Hyper-V, network, board, or approval is opened. Only the successful Off check
# runs in a second host process, against the same disposable receipt files.
[CmdletBinding()]param([string]$FreshDirectory)
Set-StrictMode -Version Latest; $ErrorActionPreference='Stop'
$lab=Split-Path $PSScriptRoot -Parent
. (Join-Path $lab 'WindowsBootCampaign.ps1')
. (Join-Path $lab 'HvConsole.ps1')
. (Join-Path $lab 'Post155Terminal.ps1')
$runner=[scriptblock]::Create([IO.File]::ReadAllText((Join-Path $lab 'Invoke-WindowsBootCampaign.ps1')))
foreach ($name in 'Get-CampaignHash','Assert-CampaignPlain','Get-BenchView','Get-BenchGuid','Get-Post154Checkpoint','Assert-Post154SavedFrame') {
    $fn=@($runner.Ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -ceq $name })
    if ($fn.Count -ne 1) { throw "Missing runner declaration: $name" }; . ([scriptblock]::Create($fn[0].Extent.Text))
}
function Check($Ok,[string]$Why) { if (!$Ok) { throw $Why } }
function Refuses([string]$Why,[scriptblock]$Action) {
    try { $null=& $Action } catch { if (!$_.Exception.Message.Contains($Why)) { throw }; return }; throw "Expected refusal: $Why"
}
$tmp=[IO.Path]::GetTempPath().TrimEnd('\')
if ($FreshDirectory) {
    $dir=[IO.DirectoryInfo]::new($FreshDirectory)
    Check ($dir.Name -ceq 'Good' -and $dir.Parent.Parent.FullName.TrimEnd('\') -ieq $tmp -and $dir.Parent.Name -cmatch '\Apost155-terminal-[0-9a-f]{32}\z') 'not the host-only fixture'
    Assert-WindowsCampaignPlainPath $dir.FullName; $top=$dir.Parent.FullName
} else { $top=[IO.Directory]::CreateDirectory((Join-Path $tmp ('post155-terminal-'+[guid]::NewGuid().ToString('N')))).FullName }
function FixturePath([string]$Path) {
    Check ([IO.Path]::GetFullPath($Path) -ceq $Path -and $Path.StartsWith($top+'\',[StringComparison]::Ordinal)) 'escaped host-only fixture'
    Assert-WindowsCampaignPlainPath $Path
}
# Substitute only the fixed installation location selectors and host authority.
# Every read/write below is confined to the disposable root. The actual local
# receipt reader still opens single-link canonical files and verifies bytes.
function Get-Post155Root { $ctxRoot }
function Get-Post153Roots { @{Source=(Join-Path $top 'legacy153')} }
function Get-Post154Roots { @{Source=(Join-Path $top 'legacy154');Next=(Join-Path $top 'source155')} }
function Assert-WindowsCampaignProtection($Path,$Root) {
    FixturePath $Root; FixturePath $Path
    Check ($Root -cin $ctxRoot,$source -and ($Path -ceq $Root -or $Path.StartsWith($Root+'\',[StringComparison]::Ordinal))) 'bad fixture ACL scope'
}
function Assert-RunnerLive($C,$Row) {
    Check ([object]::ReferenceEquals($Row,$C.Rows[0]) -and $C.Root -ceq $ctxRoot) 'wrong boundary context'
    if ($mode -ceq 'Held' -or ($mode -ceq 'HoldAfterSaved' -and [IO.File]::Exists((Join-Path $ctxRoot 'post155-terminal.saved')))) { throw 'fixture STOP' }
    foreach ($path in $C.Pins.Keys) { Check ((Get-WindowsCampaignFile $path $C.Root).Hash -ceq $C.Pins[$path]) 'pinned fixture receipt changed' }
    $events.Add('guard')
}
function Get-VM($Id) { Check ($Id -eq $benchId) 'wrong bench selected'; $vmFixture }
function Get-VMProcessor($VM) { @{Count=2;ExposeVirtualizationExtensions=$true} }
function Get-VMSnapshot($VM) { $snaps.ToArray() }
function Get-VMDvdDrive($VM,$VMSnapshot) { if ($VMSnapshot) { @{Path=$VMSnapshot.FixtureDvd} } else { $drive } }
function Get-VMFirmware($VM) { @{SecureBoot='Off';BootOrder=@(@{Device=$drive})} }
function Get-VMHardDiskDrive($VM) { if ($mode -ceq 'Disk') { 'unexpected disk' } }
function Get-VMNetworkAdapter($VM) { return }
function Get-VMComPort($VM) { return }
function Get-HvConsoleFrame($VmId) { @{VmId=$VmId;Width=1024;Height=768;ImageData=$live} }
function Get-CimInstance($Namespace,$ClassName,$Filter) {
    Check ($Namespace -ceq 'root/virtualization/v2') 'wrong fixture namespace'
    if ($ClassName -ceq 'Msvm_VirtualSystemManagementService') { return 'fixture-service' }
    Check ($ClassName -ceq 'Msvm_VirtualSystemSettingData') 'unexpected fixture provider'
    $id=if ($Filter -ceq "ElementName='$t155Name'") { $newChild } else { $t155Prior }
    $name=if ($id -ceq $newChild) { $t155Name } else { 'W04 trial 154 preserved terminal' }
    if ($id -ceq $newChild -and $mode -ceq 'WrongCim') { $id=$t155Prior }
    [pscustomobject]@{ElementName=$name;InstanceID="Microsoft:$id";VirtualSystemType='RealizedSnapshot'}
}
function Invoke-CimMethod($InputObject,$MethodName,$Arguments) {
    Check ($InputObject -ceq 'fixture-service' -and $MethodName -ceq 'GetVirtualSystemThumbnailImage' -and $Arguments.WidthPixels -eq 1024 -and $Arguments.HeightPixels -eq 768) 'wrong thumbnail method'
    if ($Arguments.TargetSystem.InstanceID -ceq "Microsoft:$t155Prior") { return @{ReturnValue=0;ImageData=$priorPixels} }
    Check ($Arguments.TargetSystem.InstanceID -ceq "Microsoft:$newChild") 'wrong Saved thumbnail target'
    return @{ReturnValue=0;ImageData=$savedPixels}
}
function Node($Id,$Parent,$Name,$State,$Dvd) {
    [pscustomobject]@{VMId=$benchId;Id=$Id;ParentSnapshotId=$Parent;Name=$Name;State=$State;SnapshotType='Standard';FixtureDvd=$Dvd}
}
function Add-Saved {
    $s=Node $newChild $wc155Child $t155Name 'Saved' $dvd155; $snaps.Add($s); $vmFixture.ParentSnapshotId=$newChild; return $s
}
function Checkpoint-VM($VM,$SnapshotName,[switch]$Passthru,[switch]$Confirm,$ErrorAction) {
    Check ([object]::ReferenceEquals($VM,$vmFixture) -and $events[-1] -ceq 'guard' -and $SnapshotName -ceq $t155Name -and $Passthru -and !$Confirm -and
        [IO.File]::Exists((Join-Path $ctxRoot 'post155-terminal.intent'))) 'checkpoint before guarded spend'
    $events.Add('checkpoint'); $s=Add-Saved
    switch ($mode) {
        WrongReturn { return (Node $t155Prior $wc155Child $t155Name 'Saved' $dvd155) }
        SavedFrame { $savedPixels[-1]=3 }
        UndimmedSaved { [Array]::Copy($live,$savedPixels,$live.Length) }
        LateLive { $live[-1]=1 }
        SavedDvd { $s.FixtureDvd=$dvd154 }
        SavedParent { $s.ParentSnapshotId=$t155Prior }
    }; return $s
}
function Stop-VM($VM,[switch]$TurnOff,[switch]$Force,[switch]$Confirm,$ErrorAction) {
    Check ([object]::ReferenceEquals($VM,$vmFixture) -and $events[-1] -ceq 'guard' -and $TurnOff -and $Force -and !$Confirm -and
        [IO.File]::Exists((Join-Path $ctxRoot 'post155-terminal.saved'))) 'TurnOff before guarded Saved evidence'
    $events.Add('off'); if ($mode -cne 'NotOff') { $VM.State='Off' }
}
try {
    # Production anchors were measured from the real 155 PNG; fixtures never
    # replace a production input or masquerade as an approval/observation.
    Check ($t155Png -ceq '4f46d77ed81b26d142bb5c7b792670c889ffb13928f88d31bbe328e971241774' -and
        $t155Live -ceq '64bf050f77a4e0df221b68d72192a1ff7da4b0e3a2073894e9fdaf0f8c877556' -and
        $t155Saved -ceq '772c1f1690908452a61ad3b2276d4b3e0a18a157a780b5803882405840656621') 'wrong measured 155 anchors'
    $source=(Get-Post154Roots).Next; $benchId=[guid]$wcVm; $benchName='HV-SVM-L1-A'
    $vmStore=Join-Path $top 'store'; $vmLocation=Join-Path $vmStore $benchName; $framePath=Join-Path $source "$wc155Run.console-15.png"
    $priorPixels=[byte[]]::new(1024*768*2); $priorPixels[11]=8; $wc154Saved=Get-Post155PlaneHash $priorPixels
    # Top-down little endian, with a 5-byte CIM prefix and asymmetric pixel
    # (26,59,13). Halving the quantized channels yields (13,29,6), not the live frame.
    $live=[byte[]]::new($priorPixels.Length+5); $savedPixels=[byte[]]::new($live.Length)
    $live[5]=0x6d; $live[6]=0xd7; $savedPixels[5]=0xa6; $savedPixels[6]=0x6b
    $live[0]=0xef; $savedPixels[0]=0x83; $t155Live=Get-Post155PlaneHash $live; $t155Saved=Get-Post155PlaneHash $savedPixels
    if (!$FreshDirectory) {
        $null=[IO.Directory]::CreateDirectory($source); $null=[IO.Directory]::CreateDirectory($vmLocation)
        Save-HvConsoleFrame (Get-HvConsoleFrame $benchId) $framePath
    }
    FixturePath $framePath; $t155Png=(Get-FileHash -LiteralPath $framePath).Hash.ToLowerInvariant()
    $ids21=@(1..21 | ForEach-Object { '10000000-0000-0000-0000-'+$_.ToString('D12') })
    $newChild='aaaaaaaa-0000-0000-0000-155000000001'; $saved153='8312e5e6-56d6-4767-ba83-a016a6c72e72'
    $loader="C:\Users\Loki\projects\hv-lane-a\lab\media\hv-l1-w04-loader-$($wcDvdPins.loader.ToUpperInvariant()).iso"
    $dvd153=Join-Path (Get-Post153Roots).Source "media\$($wcDvdPins.return).iso"; $dvd154=Join-Path (Get-Post154Roots).Source "media\$wcCaller.iso"; $dvd155=Join-Path $source "media\$wcDevice.iso"
    $modes=if ($FreshDirectory) { 'Fresh' } else { 'Held','Disk','ColdDvd','Tree','Png','WrongReturn','SavedFrame','WrongCim','UndimmedSaved','LateLive','SavedDvd','SavedParent','HoldAfterSaved','NotOff','Good' }
    foreach ($mode in $modes) {
        $ctxRoot=if ($FreshDirectory) { $FreshDirectory } else { [IO.Directory]::CreateDirectory((Join-Path $top $mode)).FullName }
        $snaps=[Collections.Generic.List[object]]::new(); $events=[Collections.Generic.List[string]]::new()
        for ($i=0;$i -lt $ids21.Count;$i++) { $parent=if ($i) { $ids21[$i-1] } else { '' }; $snaps.Add((Node $ids21[$i] $parent "original $i" Off $loader)) }
        $snaps.Add((Node $wcSourceChild $ids21[-1] "Windows campaign before $wcSourceRun" Off $loader)); $snaps.Add((Node $saved153 $wcSourceChild 'W04 trial 153 preserved terminal' Saved $dvd153))
        $snaps.Add((Node $wc154Child $saved153 "Windows campaign before $wc154Run" Off $dvd153))
        $wc154Tree=Get-WindowsCampaignLineHash @($snaps | Sort-Object Id | ForEach-Object { "$($_.Id)|$($_.ParentSnapshotId)|$($_.State)" })
        $snaps.Add((Node $t155Prior $wc154Child 'W04 trial 154 preserved terminal' Saved $dvd154)); $snaps.Add((Node $wc155Child $t155Prior "Windows campaign before $wc155Run" Off $dvd154))
        $ids=@($snaps | ForEach-Object Id | Sort-Object); $wc155Ids=Get-WindowsCampaignLineHash $ids
        $vmFixture=[pscustomobject]@{Id=$benchId;Name=$benchName;Generation=2;Version='9.3';State='Running';ParentSnapshotId=$wc155Child;MemoryStartup=2GB;DynamicMemoryEnabled=$false;
            CheckpointType='Standard';AutomaticCheckpointsEnabled=$false;AutomaticStartAction='Nothing';ConfigurationLocation=$vmLocation}
        $drive=@{Path=$dvd155;Id='Microsoft:AF1B9AE6-FF90-4D62-9AAB-43CB3794BF97\DC6B10A6-E4B8-4986-811E-7960418A3DDB\0\0\D'}
        $c=@{Post155=$true;Root=$ctxRoot;Source=$source;VmId=$wcVm;Campaign=('a'*32);PlanSha256=('f'*64);GrantId=($wc155Grant+1L);Pins=@{};Rows=@(@{run=('e'*32)});
            Issued=[datetimeoffset]::UtcNow.AddHours(-1);Expiry=[datetimeoffset]::UtcNow.AddHours(1);Baseline=@{parent=$wc155Child;ids=$ids;dvdPath=$dvd155;dvdSha256=$wcDevice}}
        $live[-1]=0; $savedPixels[-1]=0; $savedPixels[5]=0xa6; $savedPixels[6]=0x6b
        if ($FreshDirectory) {
            Check ((Get-Post155TerminalStage $c) -ceq 'VerifyOff') 'fresh process did not reopen pending protected chain'; $null=Add-Saved; $vmFixture.State='Off'
            $savedPixels[-1]=9; Refuses 'Saved frame differs' { Confirm-Post155Off $c }; $savedPixels[-1]=0
            $drive.Path=$dvd154; Refuses 'device configuration' { Confirm-Post155Off $c }; $drive.Path=$dvd155
            $verified=Confirm-Post155Off $c
            Check ($verified.Action -ceq 'VerifiedOff' -and $verified.Parent -ceq $newChild -and $verified.ReceiptSha256 -ceq (Get-WindowsCampaignFile (Join-Path $ctxRoot 'post155-terminal.off') $ctxRoot).Hash) 'missing receipt-backed fresh parent'
            Refuses 'No complete preservation' { Confirm-Post155Off $c }
            Check (!($events.Contains('off') -or $events.Contains('checkpoint'))) 'verifier changed fixture VM'
            continue
        }
        $stages=@(Get-Post155TerminalStage $c); Check ($stages.Count -eq 1 -and $stages[0] -ceq 'Preserve') 'not exactly one initial stage'
        Refuses 'No independently verified' { Get-Post155VerifiedBase $c }
        if ($mode -cin 'Held','Disk','ColdDvd','Tree','Png') {
            $refusal=switch ($mode) {
                Held { 'fixture STOP' }
                Disk { 'device configuration' }
                ColdDvd { $snaps[$snaps.Count-1].FixtureDvd=$dvd155; 'historical checkpoint DVD' }
                Tree { $snaps[0].State='Saved'; 'edges or states' }
                Png { $before=$t155Png; $t155Png='0'*64; 'original 155 terminal PNG' }
            }
            try { Refuses $refusal { Invoke-Post155Preserve $c } } finally { if ($mode -ceq 'Png') { $t155Png=$before } }
            Check (![IO.Directory]::GetFileSystemEntries($ctxRoot).Length -and !$events.Contains('checkpoint') -and !$events.Contains('off')) 'preflight spent or mutated VM'; continue
        }
        if ($mode -cne 'Good') {
            $why=@{WrongReturn='not a new child';SavedFrame='Saved frame differs';WrongCim='unique CIM binding';UndimmedSaved='Saved frame differs';LateLive='live frame differs';SavedDvd='historical checkpoint DVD';SavedParent='checkpoint identity';HoldAfterSaved='fixture STOP';NotOff='power state mismatch'}[$mode]
            Refuses $why { Invoke-Post155Preserve $c }
            Refuses 'Partial terminal transition' { Invoke-Post155Preserve $c }; Refuses 'Partial terminal transition' { Get-Post155VerifiedBase $c }
            Check (@($events | Where-Object { $_ -ceq 'checkpoint' }).Count -eq 1 -and $events.Contains('off') -eq ($mode -ceq 'NotOff')) 'partial attempt repeated an effect'; continue
        }
        foreach ($leaf in 'post155-terminal.other','POST155-terminal.intent','post155-terminal.off','campaign.bound') {
            $path=Join-Path $ctxRoot $leaf; [IO.File]::WriteAllText($path,'orphan')
            $why=if ($leaf -ceq 'campaign.bound') { 'Cold row artifacts' } elseif ($leaf -ceq 'post155-terminal.off') { 'Partial terminal' } else { 'Unexpected terminal' }
            try { Refuses $why { Get-Post155TerminalStage $c } } finally { [IO.File]::Delete($path) }
        }
        Invoke-Post155Preserve $c
        Check ((Get-Post155TerminalStage $c) -ceq 'VerifyOff' -and (@($events | Where-Object { $_ -cne 'guard' }) -join ',') -ceq 'checkpoint,off') 'bad preserve order/stage'
        Refuses 'fresh process' { Confirm-Post155Off $c }; Refuses 'already spent' { Invoke-Post155Preserve $c }; Refuses 'No independently verified' { Get-Post155VerifiedBase $c }
        & "$PSHOME\powershell.exe" -NoProfile -NonInteractive -File $PSCommandPath -FreshDirectory $ctxRoot
        Check ($LASTEXITCODE -eq 0 -and (Get-Post155TerminalStage $c) -ceq 'VerifiedOff') 'fresh verifier did not finish'
        $base=Get-Post155VerifiedBase $c
        Check ($base -is [hashtable] -and $base.Count -eq 4 -and $base.parent -ceq $newChild -and $base.dvdPath -ceq $dvd155 -and $base.dvdSha256 -ceq $wcDevice -and
            ($base.ids -join ',') -ceq (@(@($ids)+$newChild | Sort-Object) -join ',')) 'verified baseline not from exact Off observation'
        $view=@{Snaps=$snaps.ToArray()}; Assert-Post155RetainedTree $c $view $base.parent
        $snaps[$snaps.Count-1].State='Off'; Refuses 'checkpoint identity' { Assert-Post155RetainedTree $c $view $base.parent }; $snaps[$snaps.Count-1].State='Saved'
        # Simulate reopening cold with no cached pins: malformed/wrong-link/
        # wrong-observation receipts must fail on their own, not just by hashing.
        foreach ($bad in @(@('intent','observed-live=','extra-live='),@('saved','intent=','intent=0'),@('poweroff','state=Off','state=Running'),@('off','observed-saved=','expected-saved='),@('off','ids=','ids=0'),@('off','verify-pid=','verify-pid=0'))) {
            $path=Join-Path $ctxRoot ('post155-terminal.'+$bad[0]); $old=[IO.File]::ReadAllText($path); $changed=$old.Replace($bad[1],$bad[2]); Check ($changed -cne $old) 'missing mutation field'
            try { [IO.File]::WriteAllText($path,$changed); $c.Pins=@{}; Refuses 'Invalid' { Get-Post155VerifiedBase $c } } finally { [IO.File]::WriteAllText($path,$old); $c.Pins=@{} }
        }
        $c.GrantId++; Refuses 'unbound' { Get-Post155VerifiedBase $c }
    }
    if (!$FreshDirectory) { 'PASS: host-only post-155 terminal contracts; no VM, protected store or ledger used.' }
} finally { if (!$FreshDirectory) { [IO.Directory]::Delete($top,$true) } }
