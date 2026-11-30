#Requires -Version 5.1
# Run in a clean powershell.exe -NoProfile. Never import Hyper-V or execute the worker script.
$ErrorActionPreference = 'Stop'
Import-Module "$PSHOME\Modules\Microsoft.PowerShell.Management\Microsoft.PowerShell.Management.psd1"
Import-Module "$PSHOME\Modules\Microsoft.PowerShell.Utility\Microsoft.PowerShell.Utility.psd1"
$PSModuleAutoLoadingPreference = 'None'
$worker = [IO.Path]::Combine([IO.Path]::GetDirectoryName($PSScriptRoot), 'Invoke-HvQueue.ps1')
$tokens = $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($worker, [ref]$tokens, [ref]$errors)
if ($errors.Count) { throw ($errors -join "`n") }
foreach ($name in 'Request-Attention','Write-QueueEvent','Get-LabView','Test-W04Request','ConvertTo-W04Guid','Assert-W04Anchor','Assert-W04Lineage','Invoke-W04Boot') {
    $def = @($ast.EndBlock.Statements | Where-Object {
        $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -ceq $name
    })
    if ($def.Count -ne 1) { throw "Expected one top-level definition of $name" }
    # Preserve $PSScriptRoot/$PSCommandPath for the function, without evaluating
    # anything else in the file (including its #Requires or its entry point).
    $isolated = [Management.Automation.Language.Parser]::ParseInput($def[0].Extent.Text,$worker,[ref]$tokens,[ref]$errors)
    if ($errors.Count) { throw ($errors -join "`n") }
    . ($isolated.GetScriptBlock())
}

$fixedRun = 'e7e42cda4d7a4a81b2b1e765c8c5f1b0'
$run148 = '2f7673deb7ef55c7bdab6cb772c3272c'
$run147 = '1f0eceeb4492541ab6a0b8bc6b49bd17'
$otherRun = '00000000000000000000000000000001'
$loader = 'l1-w04-loader'; $candidate = 'l1-w04-return'
$loaderHash = 'd4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98'
$returnHash = 'd4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e'
$otherHash = '0' * 64
$generic = [pscustomobject]@{ Profile='ordinary'; Digest=$otherHash }
foreach ($r in @(
    @{Run=$fixedRun; Items=@($generic); Expected=$true}
    @{Run=$run147; Items=@($generic); Expected=$true}
    @{Run=$run148; Items=@($generic); Expected=$true}
    @{Run=$otherRun; Items=@($generic,[pscustomobject]@{Profile=$candidate; Digest=$otherHash}); Expected=$true}
    @{Run=$otherRun; Items=@([pscustomobject]@{Profile='ordinary'; Digest=$returnHash}); Expected=$true}
    @{Run=$otherRun; Items=@($generic); Expected=$false}
)) {
    $route = Test-W04Request $r.Run $r.Items
    if ($route -isnot [bool] -or $route -ne $r.Expected) { throw 'Incorrect W04 request routing' }
}

# Model reads independently of what the production guard expects. Only the synthetic
# VM changes when a mutator runs. Log attempts BEFORE validating their arguments.
function Get-VM($Id) {
    if ($Id -ne $fx.VM.Id) { throw 'Fixture: wrong VM lookup' }
    ++$fx.VmReads
    $fx.VM
}
function Assert-PlainPath($Path) { if ($Path -ine $store) { throw 'Fixture: unexpected store' } }
function Get-VMProcessor($VM) { [pscustomobject]@{ Count=2; ExposeVirtualizationExtensions=$true } }
function Get-VMNetworkAdapter($VM) {}
function Get-VMHardDiskDrive($VM) {}
function Get-VMComPort($VM) {}
function Get-VMFirmware($VM) { [pscustomobject]@{ SecureBoot='Off'; BootOrder=@([pscustomobject]@{ Device=$fx.First }) } }
function Get-VMSnapshot($VM) {
    if ($VM -ne $fx.VM) { throw 'Fixture: wrong snapshot lookup' }
    ++$fx.SnapshotReads
    $fx.Snapshots.ToArray()
}
function Get-VMDvdDrive($VM,$VMSnapshot) {
    if ($null -ne $VMSnapshot) {
        if (!$fx.Snapshots.Contains($VMSnapshot)) { throw 'Fixture: unknown snapshot' }
        if ($fx.HiddenChild) {
            if ($VMSnapshot.Id -eq $fx.Release.SavedId) { ++$fx.OldSavedDvdReads }
            if ($VMSnapshot.Id -eq $fx.Release.PriorId) { ++$fx.OldPriorDvdReads }
            if ($VMSnapshot.Id -eq $fx.Release.BaselineId) { ++$fx.OldBaselineDvdReads }
        } elseif ($VMSnapshot.Id -eq $fx.CreatedId) {
            # The corroborating read started in time; the gate can close before it returns.
            switch ($fx.Case) {
                'post late exact' { $fx.Tick = $fx.StartTick + 31L * [Diagnostics.Stopwatch]::Frequency }
                'post veto during exact' { $fx.Revoked = $true }
                'post STOP during exact' { $fx.Stopped = $true }
            }
        }
        return [pscustomobject]@{ Id=$fx.Disc.Id; Path=$VMSnapshot.DvdPath }
    }
    if ($VM -ne $fx.VM) { throw 'Fixture: wrong DVD lookup' }
    $fx.Disc
}
function Open-FrozenImage($Profile,$Digest) {
    if ($fx.FreezeError -eq $Profile) { throw 'Synthetic media hash mismatch' }
    Join-Path $media ('{0}-{1}.iso' -f $profiles[$Profile].stem,$Digest.ToUpperInvariant())
}
function Open-W04Release($SessionRoot,$Operations,$WorkerPath) {
    if (!$SessionRoot -or !$Operations -or $WorkerPath -ine $worker) { throw 'Fixture: missing release context' }
    if ($fx.Spent) { throw 'Synthetic spent reservation' }
    $fx.Release
}
function Assert-W04Authority($Release) {
    if ($Release -ne $fx.Release) { throw 'Fixture: wrong authority release' }
    if (!$fx.Authorized -or $fx.Revoked) { throw 'Synthetic missing or revoked authority' }
    if ($fx.LeaseOccupied) { throw 'Synthetic occupied lease' }
}
function Assert-QueueActive { if ($fx.Stopped) { throw 'Synthetic run STOP' } }
function Get-W04ReadbackTick { $fx.Tick }
function Start-Sleep([int]$Milliseconds) {
    if ($Milliseconds -ne 250 -or !$fx.HiddenChild -or ($fx.Trace -join ':') -cne 'receipt:intent:checkpoint') {
        throw 'Fixture: unexpected readback delay'
    }
    ++$fx.ReadbackSleeps
    if ($fx.SnapshotReads -ne 2 + $fx.ReadbackSleeps -or $fx.VmReads -ne $fx.SnapshotReads -or
        $fx.OldSavedDvdReads -ne $fx.ReadbackSleeps -or $fx.OldPriorDvdReads -ne $fx.ReadbackSleeps -or
        $fx.OldBaselineDvdReads -ne $fx.ReadbackSleeps) {
        throw 'Fixture: delay without fully reading the released VM, inventory and all three anchor DVDs'
    }
    if ($fx.ReadbackSleeps -gt $fx.ExpectedSleeps) { throw 'Fixture: retry on invalid or expired readback' }
    if ($fx.Case -eq 'post old forever') {
        $seconds = if ($fx.ReadbackSleeps -eq 1) { 29 } else { 30 }
        $fx.Tick = $fx.StartTick + $seconds * [Diagnostics.Stopwatch]::Frequency
        return
    }
    $fx.Tick += [long]([Diagnostics.Stopwatch]::Frequency / 4)
    if ($fx.Case -eq 'post pending veto') { $fx.Revoked = $true }
    if ($fx.Case -eq 'post pending STOP') { $fx.Stopped = $true }
    # The provider publishes the existing effect; it never checkpoints again.
    $fx.Snapshots.Add($fx.HiddenChild)
    $fx.VM.ParentSnapshotId = $fx.HiddenChild.Id
    $fx.HiddenChild = $null
}
function Wait-Interruptible([int]$Milliseconds) {
    if ($Milliseconds -ne 5000 -or $fx.Waited -or ($fx.Trace -join ':') -cne 'receipt:intent:checkpoint:receipt:checkpoint') {
        throw 'Fixture: expected one stop window between checkpoint and mount'
    }
    $fx.Waited = $true
    Assert-QueueActive
}
function Write-W04Receipt($Release,$Phase,$CheckpointId) {
    if ($Release -ne $fx.Release) { throw 'Fixture: wrong receipt release' }
    if ($Phase -eq 'intent') {
        if ($PSBoundParameters.ContainsKey('CheckpointId')) { throw 'Fixture: premature checkpoint identity' }
        if ($fx.Spent -or $fx.Contended) { throw 'Synthetic CreateNew: intent already exists' }
    } elseif ($CheckpointId -ne $fx.VM.ParentSnapshotId) { throw 'Fixture: wrong receipt checkpoint' }
    if ($fx.Receipts.Contains($Phase)) { throw 'Fixture: duplicate receipt' }
    $fx.Spent = $true
    $fx.Receipts.Add($Phase)
    $fx.Trace.Add("receipt:$Phase")
}
function New-Snapshot($Id,$Parent,$State,$Name,$Path) {
    [pscustomobject]@{ Id=$Id; VMId=$fx.VM.Id; ParentSnapshotId=$Parent; State=$State;
        SnapshotType='Standard'; Name=$Name; DvdPath=$Path }
}
function Checkpoint-VM($VM,$SnapshotName,[switch]$Passthru,$Confirm) {
    $fx.Actions.Add('checkpoint'); $fx.Trace.Add('checkpoint')
    if ($VM -ne $fx.VM -or !$Passthru -or $SnapshotName -cne $point) { throw 'Fixture: wrong checkpoint arguments' }
    $s = New-Snapshot ([guid]::NewGuid()) $VM.ParentSnapshotId $VM.State $SnapshotName $fx.Disc.Path
    if ($fx.Delayed) {
        $fx.HiddenChild = $s
    } else {
        $fx.Snapshots.Add($s); $VM.ParentSnapshotId = $s.Id
    }
    $fx.CreatedId = $s.Id
    switch ($fx.Case) {
        'post old rows child parent' { $VM.ParentSnapshotId = $s.Id }
        'post old rows other parent' { $VM.ParentSnapshotId = $fx.OtherId }
        'post old rows prior parent' { $VM.ParentSnapshotId = $fx.Release.PriorId }
        'post old changed saved parent' { $fx.Snapshots[17].ParentSnapshotId = $fx.OtherId }
        'post old changed prior parent' { $fx.Snapshots[18].ParentSnapshotId = $fx.OtherId }
        'post old changed baseline parent' { $fx.Snapshots[19].ParentSnapshotId = $fx.Release.SavedId }
        'post old changed saved DVD' { $fx.Snapshots[17].DvdPath = $returnPath }
        'post old changed prior DVD' { $fx.Snapshots[18].DvdPath = $returnPath }
        'post old changed baseline DVD' { $fx.Snapshots[19].DvdPath = $returnPath }
        'post old name collision' { $fx.Snapshots[0].Name = $SnapshotName }
        'post old changed inventory' { $fx.Snapshots[0].Id = $fx.OtherId }
        'post old wrong owner' { $fx.Snapshots[0].VMId = $fx.OtherId }
        'post old returned released ID' { return $fx.Snapshots[0] }
        'post old returned foreign owner' { return [pscustomobject]@{ Id=$s.Id; VMId=$fx.OtherId } }
        'post foreign owner' { $fx.Snapshots[0].VMId = $fx.OtherId }
        'post substituted ID' { $fx.Snapshots[0].Id = $fx.OtherId }
        'post duplicate ID' { $fx.Snapshots[0].Id = $fx.Snapshots[1].Id }
        'post stale parent' { $VM.ParentSnapshotId = $s.ParentSnapshotId }
        'post wrong child parent' { $s.ParentSnapshotId = $fx.Release.SavedId }
        'post child of prior' { $s.ParentSnapshotId = $fx.Release.PriorId }
        'post wrong child state' { $s.State = 'Saved' }
        'post wrong child type' { $s.SnapshotType = 'Production' }
        'post wrong child DVD' { $s.DvdPath = $returnPath }
        'post lost baseline' { $fx.Snapshots.RemoveAt(19) }
        'post lost all released' { $fx.Snapshots.Clear(); $fx.Snapshots.Add($s) }
        'post excess rows' {
            for ($j = 0; $j -lt 24; ++$j) { $fx.Snapshots.Add($fx.Snapshots[0]) }
        }
        'post unknown owner' { $fx.Snapshots[0].VMId = $null }
        'post malformed ID' { $fx.Snapshots[0].Id = 'private-provider-data' }
        'post different returned ID' { return [pscustomobject]@{ Id=$fx.OtherId; VMId=$VM.Id } }
        'post foreign return' { return [pscustomobject]@{ Id=$s.Id; VMId=$fx.OtherId } }
        'post missing return owner' { return [pscustomobject]@{ Id=$s.Id } }
        'post unknown return' { return [pscustomobject]@{ VMId=$VM.Id; SnapshotName=$SnapshotName } }
        'post invalid return' { return [pscustomobject]@{ Id='private-provider-data'; VMId=$VM.Id } }
        'post collection return' { return [pscustomobject]@{ Id=[guid[]]@($s.Id); VMId=$VM.Id } }
        'post ambiguous return' { return $s,$fx.Snapshots[0] }
        'post cmdlet error' { throw 'Synthetic provider exception after checkpoint effect' }
    }
    if ($fx.RevokeAtCheckpoint) { $fx.Revoked = $true }
    if ($fx.ReturnStaleId) { return $fx.Snapshots[0] }
    $s
}
function Set-VMDvdDrive($VMDvdDrive,$Path,$Confirm) {
    $fx.Actions.Add('mount'); $fx.Trace.Add('mount')
    if ($VMDvdDrive -ne $fx.Disc -or $Path -ine $returnPath) { throw 'Fixture: wrong mount arguments' }
    $fx.Disc.Path = $Path
}
function Set-VMFirmware($VM,$FirstBootDevice,$Confirm) {
    $fx.Actions.Add('firmware'); $fx.Trace.Add('firmware')
    if ($VM -ne $fx.VM -or $FirstBootDevice -ne $fx.Disc) { throw 'Fixture: wrong boot device' }
    $fx.First = $FirstBootDevice
}
function Start-VM($VM,$Confirm) {
    $fx.Actions.Add('boot'); $fx.Trace.Add('boot')
    if ($VM -ne $fx.VM -or $fx.First -ne $fx.Disc -or $VM.State -cne 'Off') { throw 'Fixture: wrong boot target' }
    $VM.State = 'Running'
}

function Invoke-Case($Case) {
    $ownsMutex = $true; $sessionMode = $true; $dedicatedLane = $true
    $runId = $fixedRun; $vmName = 'HV-SVM-L1-A'; $vmId = [guid]::NewGuid(); $driveId = 'fixture-dvd'
    $lab = [IO.Path]::Combine($PSScriptRoot,'hv-lane-a','lab'); $store = $lab; $media = Join-Path $lab 'media'
    $profiles = @{}; foreach ($p in $loader,$candidate) { $profiles[$p] = @{ stem="hv-$p"; pass=$null } }
    $priorPath = Join-Path $media ("hv-$loader-" + $loaderHash.ToUpperInvariant() + '.iso')
    $returnPath = Join-Path $media ("hv-$candidate-" + $returnHash.ToUpperInvariant() + '.iso')
    $queue = @([pscustomobject]@{ Profile=$candidate; Digest=$returnHash; Path=$returnPath })
    $events = [IO.StringWriter]::new()
    $fx = @{
        Authorized=$true; Revoked=$false; Stopped=$false; Spent=$false; RevokeAtCheckpoint=$false
        Case=$Case; OtherId=[guid]::NewGuid(); VmReads=0; SnapshotReads=0
        StartTick=9000000000000L; Tick=9000000000000L; ReadbackSleeps=0; OldSavedDvdReads=0; OldPriorDvdReads=0; OldBaselineDvdReads=0
        Actions=[Collections.Generic.List[string]]::new(); Trace=[Collections.Generic.List[string]]::new()
        Receipts=[Collections.Generic.List[string]]::new(); Snapshots=[Collections.Generic.List[object]]::new()
        Disc=[pscustomobject]@{ Id=$driveId; Path=$priorPath }
        VM=[pscustomobject]@{ Id=$vmId; Name=$vmName; State='Off'; ParentSnapshotId=$null; Generation=2;
            ConfigurationLocation=$store; MemoryStartup=2GB; DynamicMemoryEnabled=$false; AutomaticStartAction='Nothing';
            AutomaticCheckpointsEnabled=$false; CheckpointType='Standard' }
    }
    $ids = @(1..17 | ForEach-Object { [guid]::NewGuid() })
    $ids += [guid]'92c2c656-8364-4eb6-90ec-0170b3a16ae1', [guid]'21280e98-fbc9-476c-bf88-a1dee93f81cd'
    $ids += [guid]'60fa598d-3424-4bb3-b9ee-1c96d3cab1a5'
    for ($i = 0; $i -lt 17; ++$i) {
        $parent = if ($i -gt 0) { $ids[$i-1] } else { [guid]::Empty }
        $fx.Snapshots.Add((New-Snapshot $ids[$i] $parent 'Off' "fixture-$i" ''))
    }
    $saved = New-Snapshot $ids[17] $ids[16] 'Saved' 'W04 146-R2 recovery' $priorPath
    $prior = New-Snapshot $ids[18] $saved.Id 'Off' "HvQueue before $run147" $priorPath
    $baseline = New-Snapshot $ids[19] $prior.Id 'Off' "HvQueue before $run148" $priorPath
    $fx.Snapshots.Add($saved); $fx.Snapshots.Add($prior); $fx.Snapshots.Add($baseline); $fx.VM.ParentSnapshotId = $baseline.Id
    $fx.Release = @{ Ids=[string[]]$ids; VmId=$vmId; SavedId=$saved.Id; SavedParent=$ids[16]; PriorId=$prior.Id; BaselineId=$baseline.Id }
    switch ($Case) {
        'valid typed IDs' { $fx.Release.Ids = [guid[]]$ids }
        'short release with intact anchors' { $fx.Release.Ids = [string[]]$ids[1..19]; $fx.Snapshots.RemoveAt(0) }
        'empty drive' { $fx.Disc.Path = '' }
        'different DVD' { $fx.Disc.Path = $returnPath }
        'same stem wrong digest' { $fx.Disc.Path = Join-Path $media "hv-$loader-$otherHash.iso" }
        'extra ID' { $fx.Snapshots.Add((New-Snapshot ([guid]::NewGuid()) $ids[0] 'Off' 'extra' '')) }
        'substituted ID' { $fx.Snapshots[0].Id = [guid]::NewGuid() }
        'wrong saved parent' { $saved.ParentSnapshotId = $ids[0] }
        'wrong saved state' { $saved.State = 'Off' }
        'wrong saved type' { $saved.SnapshotType = 'Production' }
        'duplicate saved name' { $fx.Snapshots[0].Name = $saved.Name.ToUpperInvariant() }
        'wrong prior parent' { $prior.ParentSnapshotId = $ids[16] }
        'wrong prior state' { $prior.State = 'Saved' }
        'wrong prior type' { $prior.SnapshotType = 'Production' }
        'wrong prior DVD directory' { $prior.DvdPath = Join-Path $lab ([IO.Path]::GetFileName($priorPath)) }
        'duplicate prior name' { $fx.Snapshots[0].Name = $prior.Name.ToUpperInvariant() }
        'wrong prior name case' { $prior.Name = $prior.Name.ToLowerInvariant() }
        'swapped prior identity' { $fx.Snapshots[0].Id = $ids[18]; $prior.Id = $ids[0] }
        'prior live parent' { $fx.VM.ParentSnapshotId = $prior.Id }
        'wrong live parent' { $fx.VM.ParentSnapshotId = $saved.Id }
        'wrong baseline parent' { $baseline.ParentSnapshotId = $saved.Id }
        'wrong baseline state' { $baseline.State = 'Saved' }
        'wrong baseline type' { $baseline.SnapshotType = 'Production' }
        'wrong baseline DVD' { $baseline.DvdPath = $returnPath }
        'duplicate baseline name' { $fx.Snapshots[0].Name = $baseline.Name }
        'swapped baseline identity' { $fx.Snapshots[0].Id = $ids[19]; $baseline.Id = $ids[0] }
        'wrong saved DVD' { $saved.DvdPath = $returnPath }
        'wrong VM' { $fx.Release.VmId = [guid]::NewGuid() }
        'wrong snapshot owner' { $fx.Snapshots[0].VMId = [guid]::NewGuid() }
        'running VM' { $fx.VM.State = 'Running' }
        'unapproved' { $fx.Authorized = $false }
        'revoked' { $fx.Revoked = $true }
        'run STOP' { $fx.Stopped = $true }
        'busy mutex' { $ownsMutex = $false }
        'abandoned mutex' { $abandonedLease = $true }
        'spent intent' { $fx.Spent = $true }
        'intent race' { $fx.Contended = $true }
        'prior run checkpoint' { $fx.Snapshots[0].Name = "HvQueue before $runId" }
        'wrong run' { $runId = $otherRun }
        '147 replay' { $runId = $run147 }
        '147 ordinary' { $runId = $run147; $queue = @($generic) }
        '148 replay' { $runId = $run148 }
        '148 ordinary' { $runId = $run148; $queue = @($generic) }
        '149 ordinary' { $queue = @($generic) }
        'occupied lease' { $fx.LeaseOccupied = $true }
        'direct mode' { $sessionMode = $false }
        'different lane' { $vmName = 'fixture-other-lane'; $fx.VM.Name = $vmName }
        'diagnostic PASS pin' { $profiles[$candidate].pass = $otherHash }
        'wrong digest' { $queue[0].Digest = $otherHash }
        'wrong candidate path' { $queue[0].Path = $priorPath }
        'wrong profile' { $queue[0].Profile = $loader }
        'extra item' { $queue += $generic }
        'bad loader bytes' { $fx.FreezeError = $loader }
        'bad return bytes' { $fx.FreezeError = $candidate }
        'ambiguous child receipt' { $fx.ReturnStaleId = $true }
        'revoke after checkpoint' { $fx.RevokeAtCheckpoint = $true }
    }
    $point = "HvQueue before $runId"
    $failed = $false
    $fx.ExpectedSleeps = switch ($Case) {
        'post old forever' { 2 }
        { $_ -in 'valid delayed child','post pending veto','post pending STOP','post late exact',
            'post veto during exact','post STOP during exact' } { 1 }
        default { 0 }
    }
    $fx.Delayed = $Case -like 'post old *' -or $fx.ExpectedSleeps -gt 0
    try { Invoke-W04Boot 6>$null } catch {
        if ($Case -like 'valid*' -or $_.FullyQualifiedErrorId -ne $_.Exception.Message -or $_.Exception.Message -like 'Fixture:*') { throw }
        if ($Case -in 'revoke after checkpoint','post pending veto','post veto during exact' -and
            $_.Exception.Message -cne 'Synthetic missing or revoked authority') { throw }
        if ($Case -in 'post pending STOP','post STOP during exact' -and $_.Exception.Message -cne 'Synthetic run STOP') { throw }
        if ($Case -in 'post old forever','post late exact' -and $_.Exception.Message -notlike '*timed out*') { throw }
        $failed = $true
    }
    $rows = @($events.ToString().Split([char]10) | Where-Object { $_.Trim() } | ForEach-Object { ConvertFrom-Json $_ })
    $events.Dispose()
    if (@($rows | Where-Object state -ceq 'PASS').Count) { throw 'Boot is not a console verdict' }
    $obs = @($rows | Where-Object state -ceq 'W04_OBSERVATION')
    $actions = $fx.Actions -join ':'
    $sleeps = $fx.ExpectedSleeps
    if ($fx.ReadbackSleeps -ne $sleeps) { throw "Unexpected readback sleeps for ${Case}: $($fx.ReadbackSleeps)" }
    if ($Case -like 'valid*') {
        if ($obs.Count) { throw 'Unexpected failure evidence for ordered transition' }
        $expected = 'receipt:intent:checkpoint:receipt:checkpoint:mount:receipt:mount:firmware:receipt:firmware:boot:receipt:boot'
        if (!$fx.Waited -or ($fx.Trace -join ':') -cne $expected -or $fx.VM.State -cne 'Running' -or $fx.Disc.Path -ine $returnPath -or
            $fx.Snapshots.Count -ne 21 -or $fx.Snapshots[20].Id -ne $fx.CreatedId -or $fx.VM.ParentSnapshotId -ne $fx.CreatedId) {
            throw "Invalid successful transition: $($fx.Trace -join ':')"
        }
    } elseif ($Case -like 'post *' -or $Case -eq 'ambiguous child receipt') {
        if (!$failed -or ($fx.Trace -join ':') -cne 'receipt:intent:checkpoint' -or !$fx.CreatedId -or
            $fx.VM.State -cne 'Off' -or $fx.Disc.Path -ine $priorPath -or $obs.Count -ne 1) {
            throw "Checkpoint effect not contained and recorded once: $Case"
        }
        if ($obs[0].detail.Contains('private-provider-data')) { throw "Unbounded provider text in observation: $Case" }
        $e = ConvertFrom-Json $obs[0].detail
        if ($e.expectedVmId -ne $vmId.ToString() -or $e.savedId -ne $ids[17].ToString() -or
            $e.priorId -ne $ids[18].ToString() -or $e.baselineId -ne $ids[19].ToString() -or
            $e.releasedCount -ne 20 -or $e.expectedCount -ne 21 -or $e.expectedAddedCount -ne 1) {
            throw "Wrong release baseline in observation: $Case"
        }
        if ($Case -in 'post cmdlet error','post ambiguous return','post invalid return','post collection return','post unknown return') {
            $stage = if ($Case -eq 'post cmdlet error') { 'checkpoint.call' } else { 'checkpoint.return' }
            $n = switch ($Case) { 'post cmdlet error' { $null }; 'post ambiguous return' { 2 }; default { 1 } }
            if ($e.stage -cne $stage -or $e.returnCount -ne $n -or $null -ne $e.returnedId -or
                $null -ne $e.viewStage -or $null -ne $e.observedVmId -or $null -ne $e.liveParent -or $null -ne $e.inventory -or
                $fx.VmReads -ne 2 -or $fx.SnapshotReads -ne 2) { throw "Invented readback or identity for $Case" }
            return
        }
        $returned = switch ($Case) {
            'ambiguous child receipt' { $ids[0] }; 'post different returned ID' { $fx.OtherId }; default { $fx.CreatedId }
        }
        $returnOwner = switch ($Case) {
            'post foreign return' { $fx.OtherId.ToString() }; 'post missing return owner' { $null }; default { $vmId.ToString() }
        }
        if ($Case -eq 'post old returned released ID') { $returned = $ids[0] }
        if ($Case -eq 'post old returned foreign owner') { $returnOwner = $fx.OtherId.ToString() }
        $oldRows = $Case -like 'post old *' -or $Case -in 'post pending veto','post pending STOP'
        $liveParent = if ($Case -eq 'post old rows other parent') { $fx.OtherId }
            elseif ($Case -eq 'post old rows prior parent') { $ids[18] }
            elseif ($Case -eq 'post stale parent' -or ($oldRows -and $Case -ne 'post old rows child parent')) { $ids[19] }
            else { $fx.CreatedId }
        $reads = if ($Case -in 'post late exact','post old forever','post veto during exact','post STOP during exact') { 4 } else { 3 }
        if ($e.stage -cne 'checkpoint.verify' -or $e.viewStage -cne $e.stage -or $e.returnCount -ne 1 -or
            $e.returnedId -ne $returned.ToString() -or $e.returnedVmId -ne $returnOwner -or
            $e.observedVmId -ne $vmId.ToString() -or $e.liveParent -ne $liveParent.ToString() -or
            $e.pendingReads -ne $sleeps -or $fx.VmReads -ne $reads -or $fx.SnapshotReads -ne $reads) {
            throw "Wrong point-in-time readback for $Case"
        }
        $d = $e.inventory
        if ($oldRows) {
            $changed = [int]($Case -eq 'post old changed inventory')
            $foreign = [int]($Case -eq 'post old wrong owner')
            if ($d.count -ne 20 -or $d.addedCount -ne $changed -or $d.missingCount -ne $changed -or
                ($changed -and ($d.addedIds[0] -ne $fx.OtherId.ToString() -or $d.missingIds[0] -ne $ids[0].ToString())) -or
                $d.foreignCount -ne $foreign -or ($foreign -and ($d.foreign[0].id -ne $ids[0].ToString() -or
                    $d.foreign[0].vmId -ne $fx.OtherId.ToString())) -or
                $d.returnedOccurrences -ne [int]($Case -eq 'post old returned released ID') -or
                $d.invalidIdCount -or $d.invalidOwnerCount -or $d.duplicateCount) {
                throw "Wrong pending/invalid baseline evidence for $Case"
            }
            return
        }
        $extra = if ($Case -eq 'post excess rows') { 24 } else { 0 }
        $added = if ($Case -eq 'post substituted ID') { @($fx.OtherId,$fx.CreatedId) } else { $fx.CreatedId }
        if ($Case -eq 'post lost all released') {
            $sample = [Collections.Generic.HashSet[guid]]::new([guid[]]$d.missingIds)
            if ($d.count -ne 1 -or $d.addedCount -ne 1 -or $d.addedIds[0] -ne $fx.CreatedId.ToString() -or
                $d.returnedOccurrences -ne 1 -or $d.missingCount -ne 20 -or $d.missingIds.Length -ne 19 -or
                $sample.Count -ne 19 -or !$sample.IsSubsetOf([guid[]]$ids)) { throw 'Wrong missing-ID count or bounded sample' }
            return
        }
        $lostBaseline = $Case -eq 'post lost baseline'
        $missing = $lostBaseline -or $Case -in 'post substituted ID','post duplicate ID','post malformed ID'
        $missingId = if ($lostBaseline) { $ids[19] } else { $ids[0] }
        $duplicates = $extra + [int]($Case -eq 'post duplicate ID')
        if ($d.count -ne (21 + $extra - [int]$lostBaseline) -or $d.addedCount -ne @($added).Count -or
            ($d.addedIds -join ':') -ne ($added -join ':') -or $d.missingCount -ne [int]$missing -or
            $d.missingIds.Length -ne [int]$missing -or ($missing -and $d.missingIds[0] -ne $missingId.ToString()) -or
            $d.returnedOccurrences -ne [int]($Case -ne 'post different returned ID') -or
            $d.duplicateCount -ne $duplicates -or $d.duplicateIds.Length -ne [Math]::Min(19,$duplicates) -or
            $d.invalidIdCount -ne [int]($Case -eq 'post malformed ID') -or $d.invalidOwnerCount -ne [int]($Case -eq 'post unknown owner') -or
            $d.foreignCount -ne [int]($Case -eq 'post foreign owner') -or $d.foreign.Length -ne $d.foreignCount) {
            throw "Wrong released-set deltas for $Case"
        }
        if ($d.foreignCount -and ($d.foreign[0].id -ne $ids[0].ToString() -or $d.foreign[0].vmId -ne $fx.OtherId.ToString())) {
            throw 'Foreign snapshot or its owner misidentified'
        }
        $dupId = if ($extra) { $ids[0] } else { $ids[1] }
        foreach ($v in $d.duplicateIds) { if ($v -ne $dupId.ToString()) { throw "Wrong duplicate ID: $Case" } }
    } elseif ($Case -eq 'revoke after checkpoint') {
        if (!$failed -or ($fx.Trace -join ':') -cne 'receipt:intent:checkpoint:receipt:checkpoint') {
            throw "Checkpoint revocation was not contained: $($fx.Trace -join ':')"
        }
    } elseif (!$failed -or $actions -or $fx.Receipts.Count) { throw "Expected refusal with no actions or receipts for '${Case}', got '$actions'" }
}
foreach ($c in 'valid','empty drive','different DVD','same stem wrong digest','extra ID','substituted ID',
    'wrong saved parent','wrong live parent','wrong saved DVD','wrong VM','wrong snapshot owner','running VM',
    'short release with intact anchors','wrong saved state','wrong saved type','duplicate saved name',
    'wrong prior parent','wrong prior state','wrong prior type','wrong prior DVD directory','duplicate prior name','wrong prior name case',
    'swapped prior identity','prior live parent',
    'wrong baseline parent','wrong baseline state','wrong baseline type','wrong baseline DVD','duplicate baseline name','swapped baseline identity',
    'unapproved','revoked','run STOP','busy mutex','abandoned mutex','spent intent','intent race','prior run checkpoint','wrong run','wrong digest',
    '147 replay','147 ordinary','148 replay','148 ordinary','149 ordinary',
    'direct mode','different lane','diagnostic PASS pin','occupied lease',
    'wrong candidate path','wrong profile','extra item','bad loader bytes','bad return bytes','ambiguous child receipt','revoke after checkpoint',
    'valid delayed child','post old forever','post late exact','post pending veto','post pending STOP',
    'post veto during exact','post STOP during exact',
    'post old rows child parent','post old rows other parent','post old changed inventory','post old wrong owner',
    'post old rows prior parent','post child of prior','post old changed prior parent','post old changed prior DVD',
    'post lost all released',
    'post old changed saved parent','post old changed baseline parent','post old changed saved DVD','post old changed baseline DVD',
    'post old name collision','post old returned released ID','post old returned foreign owner',
    'valid typed IDs','post foreign owner','post substituted ID','post duplicate ID','post excess rows','post stale parent',
    'post wrong child parent','post wrong child state','post wrong child type','post wrong child DVD','post lost baseline','post missing return owner',
    'post different returned ID','post foreign return','post unknown return','post invalid return','post collection return',
    'post ambiguous return','post unknown owner','post malformed ID','post cmdlet error') {
    Invoke-Case $c
}
'W04 isolated receiver: ordered mutations and receipts, zero-action refusals, bounded checkpoint observations and partial-state containment verified.'
