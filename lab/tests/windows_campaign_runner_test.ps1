#Requires -Version 5.1
# Provider fixtures, not a VM test. Load declarations only: the installed launcher,
# mutex, broker lock, CIM, HTTP, and Hyper-V modules are never invoked.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$runner = Join-Path (Split-Path -Parent $PSScriptRoot) 'Invoke-WindowsBootCampaign.ps1'
$tokens = $null; $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($runner,[ref]$tokens,[ref]$errors)
if ($errors.Count) { throw $errors[0] }
foreach ($fn in $ast.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] }) {
    . ([scriptblock]::Create($fn.Extent.Text))
}
$benchName = 'HV-SVM-L1-A'; $benchId = [guid]'af1b9ae6-ff90-4d62-9aab-43cb3794bf97'
$parent = '11111111-1111-1111-1111-111111111111'; $childId = '22222222-2222-2222-2222-222222222222'
$vmStore = 'C:\fixture\VM'
$events = [Collections.Generic.List[string]]::new()
function Assert-CampaignPlain($Path) { if (!$Path) { throw 'missing fixture path' } }
function Assert-InstalledItem($Path) { if (!(Test-Path -LiteralPath $Path)) { throw "Missing fixture file $Path" } }
function Open-WindowsCampaignFile($Path) { [IO.File]::OpenRead($Path) }
function Assert-RunnerLive($c,$row) { if ($held) { throw 'fixture board hold' } }
function Wait-BenchSample($Clock,$At,$c,$row) { Assert-RunnerLive $c $row }
function Start-WindowsCampaignAttempt($c,$row) {
    $intent = [IO.File]::Open((Join-Path $c.Root "$($row.run).intent"),'CreateNew','Write','None'); $intent.Dispose(); $events.Add('intent')
}
function Complete-WindowsCampaignAttempt($c,$row,$Result,$BootSha256) {
    $path = Join-Path $c.Root "$($row.run).boot.json"
    if ($Result -cne 'Observed' -or (Get-FileHash -LiteralPath $path).Hash.ToLowerInvariant() -cne $BootSha256) { throw 'completion must bind boot receipt' }
    $receipt = ConvertFrom-Json ([IO.File]::ReadAllText($path))
    if ($receipt.data.state -cne 'Running' -or $receipt.data.child -ne $childId -or $receipt.data.console.Count -ne 3 -or
        $receipt.media -cne $row.sha256 -or $receipt.run -cne $row.run -or $receipt.vm -ne $benchId) { throw 'incomplete boot evidence' }
    foreach ($frame in $receipt.data.console) {
        if ((Get-FileHash -LiteralPath (Join-Path $c.Root $frame.file)).Hash.ToLowerInvariant() -cne $frame.sha256) { throw 'frame is not bound to boot' }
    }
    $events.Add('complete')
}
function Get-VM($Id) { if ($Id -ne $benchId) { throw 'wrong lookup' }; $vmFixture }
function Get-VMProcessor($VM) { [pscustomobject]@{Count=2;ExposeVirtualizationExtensions=$true} }
function Get-VMHardDiskDrive($VM) { }
function Get-VMNetworkAdapter($VM) { }
function Get-VMComPort($VM) { }
function Get-VMFirmware($VM) { [pscustomobject]@{SecureBoot='Off';BootOrder=@([pscustomobject]@{Device=[pscustomobject]@{Id=$first}})} }
function Get-VMDvdDrive($VM,$VMSnapshot) { if ($VMSnapshot) { [pscustomobject]@{Path=$base.dvdPath} } else { $driveFixture } }
function Get-VMSnapshot($VM) { $snapshots.ToArray() }
function Start-Sleep($Milliseconds) {
    if ($mode -ne 'ParentFirst' -or $Milliseconds -ne 250 -or !$script:pendingSnapshot) { throw 'Unexpected verification wait' }
    if ($vmFixture.ParentSnapshotId -ne $childId -or $driveFixture.Path -ne $priorPath -or
        (Test-Path -LiteralPath (Join-Path $root "$($row.run).checkpoint.json"))) { throw 'Stale inventory treated as checkpoint proof' }
    $events.Add('wait'); $snapshots.Add($script:pendingSnapshot); $script:pendingSnapshot=$null
}
function Checkpoint-VM($VM,$SnapshotName,[switch]$Passthru,[switch]$Confirm) {
    $events.Add('checkpoint'); if (!$Passthru) { throw 'missing checkpoint return' }
    $s = [pscustomobject]@{Id=$childId;VMId=$benchId;Name=$SnapshotName;ParentSnapshotId=$parent;State='Off';SnapshotType='Standard'}
    switch ($mode) {
        ParentFirst { $VM.ParentSnapshotId=$childId; $script:pendingSnapshot=$s }
        ForeignParent { $VM.ParentSnapshotId='33333333-3333-3333-3333-333333333333' }
        Mixed { $snapshots.Add($s) }
        default { $snapshots.Add($s); $VM.ParentSnapshotId=$childId }
    }
    $s
}
function Set-VMDvdDrive($VMDvdDrive,$Path,[switch]$Confirm) {
    $events.Add('mount')
    if (!(Test-Path -LiteralPath (Join-Path $c.Root "$($row.run).checkpoint.json"))) { throw 'mount before checkpoint proof' }
    $VMDvdDrive.Path=$Path
    if ($mode -eq 'Partial') { throw 'uncertain mount' }
}
function Set-VMFirmware($VM,$FirstBootDevice,[switch]$Confirm) {
    $events.Add('firmware')
    if (!(Test-Path -LiteralPath (Join-Path $c.Root "$($row.run).mount.json"))) { throw 'firmware before mount proof' }
    $script:first=$FirstBootDevice.Id
}
function Start-VM($VM,[switch]$Confirm) {
    $events.Add('start')
    if (!(Test-Path -LiteralPath (Join-Path $c.Root "$($row.run).firmware.json"))) { throw 'start before firmware proof' }
    $VM.State='Running'
}
function Get-HvConsoleFrame($VmId) {
    $events.Add('console')
    $startedPath = Join-Path $c.Root "$($row.run).started.json"
    $evidence = ConvertFrom-Json ([IO.File]::ReadAllText($startedPath))
    if ($evidence.phase -cne 'started' -or $evidence.data.state -cne 'Running' -or $evidence.data.child -cne $childId) { throw 'console before corroborated start' }
    if ($mode -eq 'CaptureFailed') { throw 'uncertain console' }
    [pscustomobject]@{VmId=$VmId;CapturedUtc=[datetime]::UtcNow}
}
function Save-HvConsoleFrame($Frame,$Path) { [IO.File]::WriteAllBytes($Path,[byte[]]@(7,8,9)) }
function Expect-Error([scriptblock]$Body,[string]$Pattern) {
    try { & $Body } catch { if ($_.Exception.Message -notmatch $Pattern) { throw }; return }; throw "Expected $Pattern"
}
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('hv-campaign-fixture-'+[guid]::NewGuid().ToString('N'))
$null = [IO.Directory]::CreateDirectory($tmp)
try {
    $coldDrifts = 'ChangedParent','SwappedCheckpoint','RetainedDvdDigest','MountedDvdPath'
    foreach ($mode in ($coldDrifts + @('Held','Foreign','Running','Mixed','ForeignParent','Partial','CaptureFailed','ParentFirst','Good'))) {
        $root = Join-Path $tmp $mode; $media = Join-Path $root 'media'; $null = [IO.Directory]::CreateDirectory($media)
        $events.Clear(); $held=($mode -eq 'Held'); $first='other'
        $priorPath = Join-Path $root 'prior.iso'; [IO.File]::WriteAllBytes($priorPath,[byte[]]@(1,2,3))
        $sha = (Get-FileHash $priorPath).Hash.ToLowerInvariant(); $target = Join-Path $media "$sha.iso"
        [IO.File]::Copy($priorPath,$target)
        $row = [pscustomobject]@{run=('a'*32);trial=150;sha256=$sha;iso="$sha.iso"}
        $ids = @(1..19 | ForEach-Object { '00000000-0000-0000-0000-{0:d12}' -f $_ }) + $parent
        $base = [pscustomobject]@{parent=$parent;ids=$ids;dvdPath=$priorPath;dvdSha256=$sha}
        $c = [pscustomobject]@{Root=$root;Rows=@($row);Baseline=$base}
        $vmFixture = [pscustomobject]@{Id=$benchId;Name=$benchName;Version='10.0';Generation=2;State='Off';MemoryStartup=2GB;DynamicMemoryEnabled=$false
            CheckpointType='Standard';AutomaticCheckpointsEnabled=$false;AutomaticStartAction='Nothing';ConfigurationLocation=$vmStore;ParentSnapshotId=$parent}
        $driveFixture = [pscustomobject]@{Path=$priorPath;Id='DVD-0'}
        $snapshots=[Collections.Generic.List[object]]::new()
        foreach ($id in $ids) { $snapshots.Add([pscustomobject]@{Name='old';Id=$id;VMId=$benchId}) }
        if ($mode -in $coldDrifts) {
            # Vary one observation only; the approved baseline and target ISO stay fixed.
            switch ($mode) {
                ChangedParent    { $vmFixture.ParentSnapshotId=$ids[0]; $reason='inventory' }
                SwappedCheckpoint { $snapshots[0].Id='33333333-3333-3333-3333-333333333333'; $reason='inventory' }
                RetainedDvdDigest { [IO.File]::WriteAllBytes($priorPath,[byte[]]@(1,2,4)); $reason='digest mismatch' }
                MountedDvdPath    { $driveFixture.Path=$target; $reason='device configuration mismatch' }
            }
            Expect-Error {Invoke-BenchAttempt $c $row} $reason
            if ($events.Count) { throw "$mode called a provider action: $events" }
            # No receipts (including intent) or other new artifacts anywhere under the run root.
            foreach ($file in [IO.Directory]::GetFiles($root,'*',[IO.SearchOption]::AllDirectories)) {
                if ($file -notin @($priorPath,$target)) { throw "$mode created unexpected file: $file" }
            }
            continue
        }
        switch ($mode) {
            Held { Expect-Error {Invoke-BenchAttempt $c $row} 'board hold'; $want='' }
            Foreign { $vmFixture.Id=[guid]::Empty; Expect-Error {Invoke-BenchAttempt $c $row} 'identity'; $want='' }
            Running { $vmFixture.State='Running'; Expect-Error {Invoke-BenchAttempt $c $row} 'power state'; $want='' }
            Mixed { Expect-Error {Invoke-BenchAttempt $c $row} 'inventory'; $want='intent,checkpoint' }
            ForeignParent { Expect-Error {Invoke-BenchAttempt $c $row} 'inventory'; $want='intent,checkpoint' }
            Partial {
                Expect-Error {Invoke-BenchAttempt $c $row} 'uncertain mount'
                Expect-Error {Invoke-BenchAttempt $c $row} 'configuration mismatch'
                # Even an external return to the old visible state does not renew intent.
                $driveFixture.Path=$priorPath; $vmFixture.ParentSnapshotId=$parent; $snapshots.RemoveAt($ids.Count)
                Expect-Error {Invoke-BenchAttempt $c $row} 'exist'
                $want='intent,checkpoint,mount'
            }
            CaptureFailed {
                Expect-Error {Invoke-BenchAttempt $c $row} 'uncertain console'
                if (!(Test-Path -LiteralPath (Join-Path $root "$($row.run).started.json")) -or
                    (Test-Path -LiteralPath (Join-Path $root "$($row.run).boot.json"))) { throw 'Uncertain capture receipt boundary lost.' }
                Expect-Error {Invoke-BenchAttempt $c $row} 'power state'
                $want='intent,checkpoint,mount,firmware,start,console'
            }
            ParentFirst { Invoke-BenchAttempt $c $row; $want='intent,checkpoint,wait,mount,firmware,start,console,console,console,complete' }
            Good { Invoke-BenchAttempt $c $row; $want='intent,checkpoint,mount,firmware,start,console,console,console,complete' }
        }
        if (($events -join ',') -cne $want) { throw "$mode unexpected action order: $events" }
    }

    # Reuse Good's captured first boot, not a manufactured next-row receipt.
    # Only history reads and the historical Hyper-V thumbnail provider are
    # substituted here. The actual cold-base and prior-checkpoint checks run.
    $later=@{run=('b'*32);trial=157;sha256=('2'*64);iso=('2'*64)+'.iso'}
    $saved=@{parent=$parent;ids=$ids;dvdPath=$priorPath;dvdSha256=$sha}
    $c=@{Post155=$true;Root=$root;Rows=@($row,$later);Baseline=@{parent=[guid]::Empty.ToString()};ColdBase=$saved}
    $firstReceipt=Join-Path $root ($row.run+'.boot.json')
    function Get-WindowsCampaignFile($Path,$ProtectedRoot,[switch]$Text) {
        if ($ProtectedRoot -cne $root -or $Path -cne $firstReceipt -or !$Text) { throw 'Unexpected fixture history input.' }
        return @{Text=[IO.File]::ReadAllText($Path)}
    }
    function Assert-Post155RetainedTree($Context,$View,$VerifiedParent) {
        if (![object]::ReferenceEquals($Context,$c) -or $VerifiedParent -cne $parent) { throw 'Lost verified Saved terminal identity.' }
        $events.Add('retained')
    }
    $historicDvd=$priorPath
    function Get-VMDvdDrive($VM,$VMSnapshot) {
        if (!$VMSnapshot -or $VMSnapshot.Id -cne $childId) { throw 'Unexpected historical DVD query.' }
        return [pscustomobject]@{Path=$historicDvd}
    }
    $base1=Get-NextColdBase $c $row; $base2=Get-NextColdBase $c $later
    if ($base1.parent -cne $parent -or $base1.dvdPath -cne $priorPath -or $base2.parent -cne $childId -or
        $base2.dvdPath -cne $target -or $base2.dvdSha256 -cne $row.sha256 -or $c.ColdBase.ContainsKey('post155Context')) { throw 'Wrong per-row cold media or baseline.' }
    $view=@{Snaps=$snapshots.ToArray();VM=$vmFixture}
    $events.Clear()
    if (!(Test-BenchTree $view $base2 ("Windows campaign before "+$later.run) '') -or ($events -join ',') -cne 'retained') { throw 'Second cold row lost predecessor checks.' }
    $historicDvd=$target
    Expect-Error { Test-BenchTree $view $base2 ("Windows campaign before "+$later.run) '' } 'historical checkpoint DVD'
} finally { [IO.Directory]::Delete($tmp,$true) }
'PASS: isolated provider fixtures; no admission or guest result.'
