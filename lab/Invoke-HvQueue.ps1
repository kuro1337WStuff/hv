#Requires -Version 5.1
#Requires -RunAsAdministrator
#Requires -Modules Hyper-V
[CmdletBinding(DefaultParameterSetName='Direct')]
param(
    [Parameter(Mandatory, Position=0, ParameterSetName='Direct')]
    [Parameter(Mandatory, Position=0, ParameterSetName='Session')]
    [string]$RunDir,
    [Parameter(Mandatory, ParameterSetName='Session')][string]$SessionLabRoot,
    [Parameter(Mandatory, ParameterSetName='Session')][string]$SessionStopFile,
    [Parameter(Mandatory, ParameterSetName='Session')][guid]$SessionVmId
)

$ErrorActionPreference = 'Stop'
$sessionMode = $PSCmdlet.ParameterSetName -eq 'Session'
$images = @{}
$events = $null
$mutex = $null
$ownsMutex = $false
$abandonedLease = $false
$interactive = $false
$activeProfile = ''
$finalState = 'ERROR'
$exitCodes = @{ COMPLETE=0; ERROR=1; STOPPED=2; ATTENTION=3 }

function Write-QueueEvent([string]$State, [string]$Detail) {
    $row = [ordered]@{ time=[datetime]::UtcNow.ToString('o'); state=$State; profile=$activeProfile; detail=$Detail }
    if ($events) { $events.WriteLine(($row | ConvertTo-Json -Compress)) }
    Write-Host ("{0} {1,-12} {2} {3}" -f $row.time, $State, $activeProfile, $Detail)
}

function Request-Attention([string]$Detail) {
    $script:finalState = 'ATTENTION'
    throw $Detail
}

function Assert-QueueActive {
    $quit = Test-Path -LiteralPath $stopFile
    if (!$quit -and $sessionMode) {
        # Inspect the directory entry, not the target of a caller-supplied STOP link.
        Assert-PlainPath $stopDir
        $quit = [IO.Directory]::GetFileSystemEntries($stopDir, 'STOP').Length -ne 0
    }
    if (!$quit -and $interactive) {
        try {
            if ([Console]::KeyAvailable) { $quit = [Console]::ReadKey($true).Key -eq 'Q' }
        } catch [InvalidOperationException] { $script:interactive = $false }
          catch [IO.IOException] { $script:interactive = $false }
    }
    if ($quit) {
        $script:finalState = 'STOPPED'
        throw 'Operator stop requested. No further VM action.'
    }
}

function Wait-Interruptible([int]$Milliseconds) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    do {
        Assert-QueueActive
        Start-Sleep -Milliseconds ([Math]::Min(100, [Math]::Max(1, $Milliseconds - [int]$timer.ElapsedMilliseconds)))
    } while ($timer.ElapsedMilliseconds -lt $Milliseconds)
    Assert-QueueActive
}

# Require real, existing filesystem objects; a lexical prefix alone admits junctions.
function Assert-PlainPath([string]$Path) {
    for ($part = $Path; $part; $part = [IO.Path]::GetDirectoryName($part)) {
        if (([IO.File]::GetAttributes($part) -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
            throw "Reparse point not allowed: $part"
        }
    }
}

# The broker pins the media directory and its ancestors. Open the final entry
# itself, not a reparse target, and validate the same handle we keep for the run.
function Initialize-SessionMedia {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

public static class HvSessionImage {
    [StructLayout(LayoutKind.Sequential)]
    struct FileInfo {
        public FileAttributes Attributes;
        public System.Runtime.InteropServices.ComTypes.FILETIME Created, Accessed, Written;
        public uint VolumeSerial, SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
    }

    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern SafeFileHandle CreateFileW(string path, uint access, FileShare share,
        IntPtr security, FileMode mode, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool GetFileInformationByHandle(SafeFileHandle file, out FileInfo info);
    [DllImport("kernel32.dll")]
    static extern uint GetFileType(SafeFileHandle file);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern uint GetFinalPathNameByHandleW(SafeFileHandle file, StringBuilder path, uint size, uint flags);

    public static FileStream OpenRead(string path) { return Open(path, false); }
    public static FileStream Lease(string path) { return Open(path, true); }

    static FileStream Open(string path, bool lease) {
        const uint GenericRead = 0x80000000, OpenReparsePoint = 0x00200000, Disk = 1;
        SafeFileHandle handle = CreateFileW(path, GenericRead, lease ? FileShare.ReadWrite : FileShare.Read,
            IntPtr.Zero, FileMode.Open, OpenReparsePoint, IntPtr.Zero);
        try {
            if (handle.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
            FileInfo info;
            if (!GetFileInformationByHandle(handle, out info)) throw new Win32Exception(Marshal.GetLastWin32Error());
            if (GetFileType(handle) != Disk || info.Links != 1 ||
                (info.Attributes & (FileAttributes.Directory | FileAttributes.ReparsePoint)) != 0)
                throw new IOException("Session media must be a regular file with a single link.");
            if (lease && (info.SizeHigh != 0 || info.SizeLow != 0))
                throw new IOException("Session readiness lease must be empty.");
            string expected = @"\\?\" + path;
            var actual = new StringBuilder(expected.Length + 1);
            uint length = GetFinalPathNameByHandleW(handle, actual, (uint)actual.Capacity, 0);
            if (length == 0) throw new Win32Exception(Marshal.GetLastWin32Error());
            if (length != expected.Length || !String.Equals(expected, actual.ToString(), StringComparison.OrdinalIgnoreCase))
                throw new IOException("Unexpected resolved session media path.");
            return new FileStream(handle, FileAccess.Read);
        } catch {
            handle.Dispose();
            throw;
        }
    }
}
'@
}

function Open-FrozenImage([string]$Profile, [string]$Digest) {
    $path = Join-Path $media ("{0}-{1}.iso" -f $profiles[$Profile].stem, $Digest.ToUpperInvariant())
    if (!$images.ContainsKey($path)) {
        # No write or delete sharing, from hashing through the last VM operation.
        if ($sessionMode) {
            $stream = [HvSessionImage]::OpenRead($path)
        } else {
            Assert-PlainPath $path
            $stream = [IO.File]::Open($path, 'Open', 'Read', 'Read')
        }
        $images.Add($path, $stream)
        if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -ine $Digest) {
            Request-Attention "Digest mismatch for staged $Profile media."
        }
    }
    return $path
}

function Read-Worklist {
    $path = Join-Path $RunDir 'queue.json'
    Assert-PlainPath $path
    $stream = [IO.File]::OpenRead($path)
    try {
        if ($stream.Length -gt 8192) { throw 'Worklist is too large.' }
        $reader = [IO.StreamReader]::new($stream)
        try { $json = $reader.ReadToEnd().Trim() } finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
    if (!$json.StartsWith('[')) { throw 'Expected a JSON array.' }
    $items = ConvertFrom-Json -InputObject $json
    if (!$items -or $items.Count -gt $profiles.get_Count()) { throw 'Invalid number of queued profiles.' }
    $seen = @{}
    foreach ($item in $items) {
        Assert-QueueActive
        if ($item -isnot [pscustomobject] -or @($item.PSObject.Properties).Count -ne 2 -or
            $item.profile -isnot [string] -or $item.sha256 -isnot [string] -or
            $profiles.get_Keys() -cnotcontains $item.profile -or !$profiles[$item.profile].stem -or $seen.ContainsKey($item.profile) -or
            $item.sha256 -cnotmatch '\A[0-9a-fA-F]{64}\z') { throw 'Malformed, unreviewed or duplicate worklist entry.' }
        $seen.Add($item.profile, $true)
        [pscustomobject]@{ Profile=$item.profile; Digest=$item.sha256; Path=(Open-FrozenImage $item.profile $item.sha256) }
    }
}

# All mutations use a fresh view of the originally selected VM and DVD, never a later name match.
# For the W04 transaction only, snapshot the observed identity into the caller's
# event context. Clear the preceding view before querying; a failed read is unknown.
function Get-LabView([string]$ExpectedState, [string]$ExpectedPath, $CheckpointEvidence) {
    if ($null -ne $CheckpointEvidence) {
        $CheckpointEvidence.viewStage = $CheckpointEvidence.stage
        $CheckpointEvidence.observedVmId = $null
        $CheckpointEvidence.liveParent = $null
        $CheckpointEvidence.inventory = $null
    }
    $vm = Get-VM -Id $vmId
    if ($null -ne $CheckpointEvidence) {
        $CheckpointEvidence.observedVmId = ConvertTo-W04Guid $vm.Id
        $CheckpointEvidence.liveParent = ConvertTo-W04Guid $vm.ParentSnapshotId
    }
    $location = [IO.Path]::GetFullPath($vm.ConfigurationLocation).TrimEnd('\')
    if ($vm.Id -ne $vmId -or $vm.Name -ne $vmName -or $vm.Generation -ne 2 -or
        ($location -ine $store -and !$location.StartsWith($store + '\', [StringComparison]::OrdinalIgnoreCase))) {
        Request-Attention 'VM identity, generation or project store does not match.'
    }
    Assert-PlainPath $location
    $cpu = Get-VMProcessor -VM $vm
    $drives = @(Get-VMDvdDrive -VM $vm)
    if ($cpu.Count -ne 2 -or !$cpu.ExposeVirtualizationExtensions -or
        @(Get-VMNetworkAdapter -VM $vm).Count -ne 0 -or $drives.Count -ne 1) {
        Request-Attention 'Expected two nested vCPUs, no network adapters and exactly one DVD.'
    }
    if ($dedicatedLane) {
        if ($vm.MemoryStartup -ne 2GB -or $vm.DynamicMemoryEnabled -ne $false -or
            @(Get-VMHardDiskDrive -VM $vm).Count -ne 0 -or
            @(Get-VMComPort -VM $vm | Where-Object { $_.Path }).Count -ne 0) {
            Request-Attention 'Lane VMs require fixed 2 GiB RAM, no hard disks and no forwarded COM ports.'
        }
        if ($vm.AutomaticStartAction -ne 'Nothing') { Request-Attention 'Lane AutomaticStartAction must be Nothing.' }
        if ($vm.AutomaticCheckpointsEnabled -ne $false) { Request-Attention 'Lane automatic checkpoints must be disabled.' }
        if ($vm.CheckpointType -ne 'Standard') { Request-Attention 'Lane CheckpointType must be Standard.' }
        if ((Get-VMFirmware -VM $vm).SecureBoot -ne 'Off') { Request-Attention 'Lane Secure Boot must be Off.' }
    }
    $state = [string]$vm.State
    $path = [string]$drives[0].Path
    if ($state -notin 'Off','Running' -or ($ExpectedState -and
        ($state -ne $ExpectedState -or $path -ine $ExpectedPath -or $drives[0].Id -ne $driveId))) {
        Request-Attention 'VM state or mounted DVD changed unexpectedly. Leaving it alone.'
    }
    [pscustomobject]@{ VM=$vm; DVD=$drives[0]; State=$state; Path=$path }
}

function Get-MountedProfile($View) {
    if (!$View.Path -and $View.State -eq 'Off') { return '' }
    foreach ($profile in $profiles.get_Keys()) {
        $stem = $profiles[$profile].stem
        if (!$stem) { continue } # screen-only, never authorized as boot media
        $pattern = '\A' + [regex]::Escape($stem) + '-([0-9a-fA-F]{64})\.iso\z'
        if ([IO.Path]::GetFileName($View.Path) -imatch $pattern) {
            $digest = $Matches[1]
            if ($View.Path -ieq (Join-Path $media ([IO.Path]::GetFileName($View.Path)))) {
                $null = Open-FrozenImage $profile $digest
                return $profile
            }
        }
    }
    Request-Attention 'The mounted DVD is not a reviewed, digest-named image in lab/media.'
}

function Save-Evidence($Frame, [string]$Name) {
    Assert-PlainPath $RunDir
    $path = Join-Path $RunDir $Name
    if (Test-Path -LiteralPath $path) { throw "Refusing to replace evidence: $Name" }
    Save-HvConsoleFrame -Frame $Frame -Path $path
}

function Assert-Terminal($View, [string]$Profile, [switch]$Prior) {
    $frame = Get-HvConsoleFrame -VmId $View.VM.Id
    if ($null -eq $frame) { Request-Attention 'No live frame for the running VM. Will not interrupt it.' }
    $verdict = Get-HvConsoleVerdict -Frame $frame -Profile $Profile -Profiles $profiles
    if ($verdict -notin 'PASS','SKIP') {
        Save-Evidence $frame "guard-$Profile.png"
        Request-Attention "Unrecognized live $Profile console; see guard-$Profile.png. No power-off."
    }
    if ($Prior) {
        Save-Evidence $frame "prior-$Profile.png"
        Write-QueueEvent 'PRIOR' "Mounted $Profile terminal: $verdict (prior-$Profile.png)."
    }
}

function Wait-ConsoleResult($Item) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $lastFrame = $null
    $lastIssue = 'No frame returned.'
    do {
        Assert-QueueActive
        $view = Get-LabView 'Running' $Item.Path
        # The display may not be available during UEFI startup. Never reuse a frame for a verdict.
        $frame = $null
        try { $frame = Get-HvConsoleFrame -VmId $view.VM.Id }
        catch { $lastIssue = $_.Exception.Message }
        Assert-QueueActive
        if ($null -ne $frame) {
            $lastFrame = $frame
            $verdict = Get-HvConsoleVerdict -Frame $frame -Profile $Item.Profile -Profiles $profiles
            if ($verdict -in 'PASS','SKIP' -and $timer.Elapsed.TotalSeconds -lt 60) {
                $null = Get-LabView 'Running' $Item.Path
                Save-Evidence $frame "$activeProfile.png"
                Write-QueueEvent $verdict "Fresh VM console: $activeProfile.png; SHA256=$($Item.Digest)"
                if ($verdict -ne 'PASS') { Request-Attention 'Reviewed terminal SKIP. Queue will not advance.' }
                Assert-QueueActive
                return
            }
        }
        Wait-Interruptible 500
    } while ($timer.Elapsed.TotalSeconds -lt 60)
    if ($null -ne $lastFrame) {
        Save-Evidence $lastFrame "$activeProfile.png"
        Request-Attention "No reviewed terminal within 60 seconds. Last live frame: $activeProfile.png."
    }
    Request-Attention "No console frame to save within 60 seconds: $lastIssue"
}

function Test-W04Request([string]$RunId, $Queue) {
    # A renamed profile must not move the same frozen bytes onto the ordinary checkpoint path.
    # Spent reservations and the current one stay on this route even with an ordinary worklist.
    if ($RunId -in '1f0eceeb4492541ab6a0b8bc6b49bd17','2f7673deb7ef55c7bdab6cb772c3272c','e7e42cda4d7a4a81b2b1e765c8c5f1b0') { return $true }
    foreach ($item in $Queue) {
        if ($item.Profile -ieq 'l1-w04-return' -or
            $item.Digest -ieq 'd4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e') { return $true }
    }
    return $false
}

function ConvertTo-W04Guid($Value) {
    # Only a scalar identity, never another property (e.g. VMId in place of Id),
    # an enumerated collection, Guid.Empty, or arbitrary provider text.
    if ($Value -is [guid]) {
        if ($Value -ne [guid]::Empty) { return $Value }
    } elseif ($Value -is [string]) {
        $parsed = [guid]::Empty
        if ([guid]::TryParseExact($Value,'D',[ref]$parsed) -and $parsed -ne [guid]::Empty) { return $parsed }
    }
}

# Monotonic ticks; the checkpoint observation budget is independent of wall-clock changes.
function Get-W04ReadbackTick { [Diagnostics.Stopwatch]::GetTimestamp() }

# Look up by name case-insensitively to catch collisions, then require the exact spelling and identity.
function Assert-W04Anchor($All, [string]$Name, [guid]$Id, [guid]$Parent, [string]$State, [string]$PriorPath) {
    $matchesByName = @($All | Where-Object Name -eq $Name)
    if ($matchesByName.Count -ne 1) { throw 'Missing or ambiguous checkpoint name.' }
    $snap = $matchesByName[0]
    if ($snap.Name -cne $Name -or (ConvertTo-W04Guid $snap.Id) -ne $Id -or
        (ConvertTo-W04Guid $snap.ParentSnapshotId) -ne $Parent -or [string]$snap.State -cne $State -or
        [string]$snap.SnapshotType -cne 'Standard') { throw 'Checkpoint lineage changed.' }
    $dvd = @(Get-VMDvdDrive -VMSnapshot $snap)
    if ($dvd.Count -ne 1 -or $dvd[0].Path -ine $PriorPath) { throw 'Wrong checkpoint DVD.' }
}

# Strict by default. Only the first post-checkpoint guard may request a Boolean:
# false means the *entire* original release still verifies; true means the returned
# child verifies. A mixed view, changed DVD or invalid identity always throws.
function Assert-W04Lineage($Release, $View, [guid]$NewId, [string]$PriorPath, $CheckpointEvidence, [switch]$AllowPending) {
    $priorIds = [Collections.Generic.HashSet[guid]]::new([guid[]]$Release.Ids)
    if ($Release.Ids.Count -ne 20 -or $priorIds.Count -ne 20 -or !$priorIds.Contains($Release.SavedId) -or
        !$priorIds.Contains($Release.SavedParent) -or !$priorIds.Contains($Release.PriorId) -or
        !$priorIds.Contains($Release.BaselineId)) { throw 'Invalid released inventory.' }
    $after = $NewId -ne [guid]::Empty
    $all = @(Get-VMSnapshot -VM $View.VM)
    $seenIds = [Collections.Generic.HashSet[guid]]::new()
    # Deltas are relative to the pinned pre-release set, NOT a name match or
    # a post-hoc reconstruction. Counts remain exact even beyond the sample cap.
    $cap = 19
    $d = [ordered]@{
        count=$all.Count; addedCount=0; missingCount=0; foreignCount=0; duplicateCount=0
        invalidIdCount=0; invalidOwnerCount=0; returnedOccurrences=0
        addedIds=[Collections.Generic.List[guid]]::new(); missingIds=[Collections.Generic.List[guid]]::new()
        foreign=[Collections.Generic.List[object]]::new(); duplicateIds=[Collections.Generic.List[guid]]::new()
    }
    foreach ($snap in $all) {
        $snapId = ConvertTo-W04Guid $snap.Id
        $ownerId = ConvertTo-W04Guid $snap.VMId
        if ($null -eq $ownerId) { ++$d.invalidOwnerCount }
        elseif ($ownerId -ne $Release.VmId) {
            if ($d.foreignCount -lt $cap) { $d.foreign.Add([ordered]@{ id=$snapId; vmId=$ownerId }) }
            ++$d.foreignCount
        }
        if ($null -eq $snapId) { ++$d.invalidIdCount; continue }
        if ($after -and $snapId -eq $NewId) { ++$d.returnedOccurrences }
        if (!$seenIds.Add($snapId)) {
            if ($d.duplicateCount -lt $cap) { $d.duplicateIds.Add($snapId) }
            ++$d.duplicateCount
        } elseif (!$priorIds.Contains($snapId)) {
            if ($d.addedCount -lt $cap) { $d.addedIds.Add($snapId) }
            ++$d.addedCount
        }
    }
    foreach ($priorId in $priorIds) {
        if (!$seenIds.Contains($priorId)) {
            if ($d.missingCount -lt $cap) { $d.missingIds.Add($priorId) }
            ++$d.missingCount
        }
    }
    if ($null -ne $CheckpointEvidence) {
        $CheckpointEvidence.inventory = $d
        $observedId = $CheckpointEvidence.observedVmId
        $observedParent = $CheckpointEvidence.liveParent
    } else {
        $observedId = ConvertTo-W04Guid $View.VM.Id
        $observedParent = ConvertTo-W04Guid $View.VM.ParentSnapshotId
    }
    $pending = $AllowPending -and $after -and $observedParent -eq $Release.BaselineId -and $all.Count -eq $priorIds.Count
    $expectChild = $after -and !$pending
    $expectedParent = if ($expectChild) { $NewId } else { $Release.BaselineId }
    if ($observedId -ne $Release.VmId -or $observedParent -ne $expectedParent -or
        $all.Count -ne ($priorIds.Count + [int]$expectChild) -or $d.addedCount -ne [int]$expectChild -or $d.missingCount -or
        $d.foreignCount -or $d.duplicateCount -or $d.invalidIdCount -or $d.invalidOwnerCount -or
        ($after -and ($priorIds.Contains($NewId) -or $d.returnedOccurrences -ne [int]$expectChild))) {
        throw 'Released VM parent or inventory changed.'
    }
    Assert-W04Anchor $all 'W04 146-R2 recovery' $Release.SavedId $Release.SavedParent 'Saved' $PriorPath
    Assert-W04Anchor $all 'HvQueue before 1f0eceeb4492541ab6a0b8bc6b49bd17' $Release.PriorId $Release.SavedId 'Off' $PriorPath
    Assert-W04Anchor $all 'HvQueue before 2f7673deb7ef55c7bdab6cb772c3272c' $Release.BaselineId $Release.PriorId 'Off' $PriorPath
    if ($expectChild) {
        Assert-W04Anchor $all $point $NewId $Release.BaselineId 'Off' $PriorPath
    } elseif (@($all | Where-Object Name -eq $point).Count) { throw 'The reserved checkpoint name is already in use.' }
    if ($AllowPending) { return $expectChild }
}

function Invoke-W04Boot {
    # Session-only one-shot transaction. The caller holds the same mutex used by
    # ordinary batches. Never power off/restore, retry, or infer PASS from a boot.
    $prior = 'd4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98'
    $candidate = 'd4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e'
    $profile = 'l1-w04-return'
    if (!$ownsMutex -or $abandonedLease -or !$sessionMode -or $vmName -cne 'HV-SVM-L1-A' -or
        $runId -cne 'e7e42cda4d7a4a81b2b1e765c8c5f1b0' -or $queue.Count -ne 1 -or
        $queue[0].Profile -cne $profile -or $queue[0].Digest -ine $candidate -or $profiles.Count -ne 2) {
        throw 'Not the reserved bench A return-witness request.'
    }
    foreach ($name in 'l1-w04-loader',$profile) {
        if (!$profiles.ContainsKey($name) -or $profiles[$name].stem -cne "hv-$name" -or
            $null -ne $profiles[$name].pass) { throw 'Expected the two diagnostic profiles with no PASS pin.' }
    }
    $priorPath = Open-FrozenImage 'l1-w04-loader' $prior
    $target = Open-FrozenImage $profile $candidate
    if ($queue[0].Path -ine $target) { throw 'Candidate path differs from the staged image.' }
    $release = Open-W04Release -SessionRoot ([IO.Path]::GetDirectoryName($PSScriptRoot)) `
        -Operations (Join-Path ([IO.Path]::GetDirectoryName([IO.Path]::GetDirectoryName($lab))) 'hv-operations') -WorkerPath $PSCommandPath
    if ($vmId -ne $release.VmId) { throw 'Release is for another VM.' }
    $view = Get-LabView 'Off' $priorPath
    Assert-W04Lineage $release $view ([guid]::Empty) $priorPath
    Assert-W04Authority -Release $release
    Assert-QueueActive
    Write-W04Receipt -Release $release -Phase intent
    $view = Get-LabView 'Off' $priorPath
    Assert-W04Lineage $release $view ([guid]::Empty) $priorPath
    Write-QueueEvent 'CHECKPOINT' "Saving the verified release as '$point'."
    Assert-W04Authority -Release $release
    Assert-QueueActive
    # Error evidence is an ordinary run event, not a protected receipt. Null
    # means not observed or not a usable GUID; never read the host in the catch.
    $evidence = [ordered]@{
        stage='checkpoint.call'; returnCount=$null; returnedId=$null; returnedVmId=$null
        expectedVmId=$release.VmId; savedId=$release.SavedId; priorId=$release.PriorId; baselineId=$release.BaselineId; releasedCount=$release.Ids.Count
        expectedCount=($release.Ids.Count + 1); expectedAddedCount=1
        viewStage=$null; observedVmId=$null; liveParent=$null; inventory=$null
        pendingReads=0
    }
    try {
        $new = @(Checkpoint-VM -VM $view.VM -SnapshotName $point -Passthru -Confirm:$false)
        $evidence.stage = 'checkpoint.return'
        $evidence.returnCount = $new.Count
        if ($new.Count -eq 1) {
            $evidence.returnedId = ConvertTo-W04Guid $new[0].Id
            $evidence.returnedVmId = ConvertTo-W04Guid $new[0].VMId
        }
        if ($null -eq $evidence.returnedId) { throw 'Checkpoint identity uncertain; retain intent. Do not retry.' }
        $id = $evidence.returnedId
        # Checkpoint-VM has already acted. Only repeat reads, under the same
        # lock, while the exact released state is still visible.
        # A slow provider read may finish late; its result cannot pass the gate.
        $deadline = (Get-W04ReadbackTick) + 30L * [Diagnostics.Stopwatch]::Frequency
        $evidence.stage = 'checkpoint.verify'
        while ($true) {
            if ($evidence.pendingReads) {
                Assert-W04Authority -Release $release
                Assert-QueueActive
                if ((Get-W04ReadbackTick) -ge $deadline) { throw 'W04 checkpoint readback timed out; retain intent.' }
            }
            $view = Get-LabView 'Off' $priorPath $evidence
            $verified = Assert-W04Lineage $release $view $id $priorPath $evidence -AllowPending
            if ($evidence.returnedVmId -ne $release.VmId) { throw 'Uncorroborated checkpoint return owner.' }
            if ($evidence.pendingReads -or !$verified) {
                Assert-W04Authority -Release $release
                Assert-QueueActive
            }
            if ((Get-W04ReadbackTick) -ge $deadline) { throw 'W04 checkpoint readback timed out; retain intent.' }
            if ($verified) { break }
            ++$evidence.pendingReads
            Start-Sleep -Milliseconds 250
        }
        $evidence.stage = 'checkpoint.receipt'
        Write-W04Receipt -Release $release -Phase checkpoint -CheckpointId $id
        $evidence.stage = 'mount.guard'
        Write-QueueEvent 'NEXT' 'Five seconds to stop before mounting the reserved image.'
        Wait-Interruptible 5000
        $view = Get-LabView 'Off' $priorPath $evidence
        Assert-W04Lineage $release $view $id $priorPath $evidence
        Write-QueueEvent 'MOUNT' "Mounting the frozen $profile media; SHA256=$candidate"
        Assert-W04Authority -Release $release
        Assert-QueueActive
        $evidence.stage = 'mount.call'
        Set-VMDvdDrive -VMDvdDrive $view.DVD -Path $target -Confirm:$false
        $evidence.stage = 'mount.verify'
        $view = Get-LabView 'Off' $target $evidence
        Assert-W04Lineage $release $view $id $priorPath $evidence
        Write-W04Receipt -Release $release -Phase mount -CheckpointId $id
        $evidence.stage = 'firmware.guard'
        Assert-W04Authority -Release $release
        Assert-QueueActive
        $evidence.stage = 'firmware.call'
        Set-VMFirmware -VM $view.VM -FirstBootDevice $view.DVD -Confirm:$false
        $evidence.stage = 'firmware.verify'
        $view = Get-LabView 'Off' $target $evidence
        $order = @((Get-VMFirmware -VM $view.VM).BootOrder)
        if (!$order.Count -or $order[0].Device.Id -ne $driveId) { throw 'Firmware did not select the reserved DVD.' }
        Assert-W04Lineage $release $view $id $priorPath $evidence
        Write-W04Receipt -Release $release -Phase firmware -CheckpointId $id
        $evidence.stage = 'boot.guard'
        Write-QueueEvent 'BOOT' 'Starting the reserved W04 return witness once.'
        Assert-W04Authority -Release $release
        Assert-QueueActive
        $evidence.stage = 'boot.call'
        Start-VM -VM $view.VM -Confirm:$false
        $evidence.stage = 'boot.verify'
        $view = Get-LabView 'Running' $target $evidence
        Assert-W04Lineage $release $view $id $priorPath $evidence
        Write-W04Receipt -Release $release -Phase boot -CheckpointId $id
    } catch {
        Write-QueueEvent 'W04_OBSERVATION' (ConvertTo-Json -InputObject $evidence -Depth 5 -Compress)
        throw
    }
}

try {
    $lab = $PSScriptRoot
    if ($sessionMode) {
        $lab = $SessionLabRoot.TrimEnd('\')
        if ($lab -notmatch '\A[A-Za-z]:\\' -or [IO.Path]::GetFullPath($lab) -ine $lab -or
            [IO.Path]::GetFileName($lab) -ine 'lab' -or ![IO.Directory]::Exists($lab)) {
            throw 'SessionLabRoot must be the absolute project lab directory.'
        }
        Assert-PlainPath $lab
        $runs = Join-Path $PSScriptRoot 'runs'
    } else {
        $runs = Join-Path (Split-Path -Parent $lab) 'build\runs'
    }
    # Session workers run from a private copy; bind to the broker's checkout, not that copy.
    $vmName = switch ([IO.Path]::GetFileName([IO.Path]::GetDirectoryName($lab))) {
        'hv-lane-a' { 'HV-SVM-L1-A' }
        'hv-lane-b' { 'HV-SVM-L1-B' }
        default { 'HV-SVM-L1' }
    }
    $dedicatedLane = $vmName -ne 'HV-SVM-L1'
    $media = Join-Path $lab 'media'
    $store = if ($dedicatedLane) {
        Join-Path ([Environment]::GetFolderPath('ProgramFiles')) "HvLabMachine-$vmName"
    } else { Join-Path $lab "machines\$vmName" }
    $RunDir = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($RunDir)).TrimEnd('\')
    $runId = [IO.Path]::GetFileName($RunDir)
    if ($runId -cnotmatch '\A[0-9a-fA-F]{32}\z' -or [IO.Path]::GetDirectoryName($RunDir) -ine $runs -or
        ![IO.Directory]::Exists($RunDir)) { throw "Expected an existing $runs\<32-hex-id> directory." }
    Assert-PlainPath $RunDir
    $stopFile = Join-Path $RunDir 'STOP'
    if ($sessionMode) {
        $stopDir = Join-Path (Split-Path -Parent $lab) "build\runs\$runId"
        if ($SessionStopFile -ine (Join-Path $stopDir 'STOP')) { throw 'Unexpected session STOP path.' }
        Assert-PlainPath $stopDir
        Initialize-SessionMedia
        $manifest = Join-Path $RunDir 'hv-profiles.json'
    } else {
        $manifest = Join-Path $PSScriptRoot 'hv-profiles.json'
    }
    $eventPath = Join-Path $RunDir 'events.jsonl'
    if (Test-Path -LiteralPath $eventPath) {
        Assert-PlainPath $eventPath
        if ((Get-Item -LiteralPath $eventPath -Force).LinkType) { throw 'Event log must not be a link.' }
    }
    $logStream = [IO.File]::Open($eventPath, 'Append', 'Write', 'Read')
    $events = [IO.StreamWriter]::new($logStream, [Text.UTF8Encoding]::new($false))
    $events.AutoFlush = $true
    $mutex = [Threading.Mutex]::new($false, "Global\HvQueue-$vmName")
    try { $ownsMutex = $mutex.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $ownsMutex = $true; $abandonedLease = $true }
    if (!$ownsMutex) { Request-Attention 'Another worker owns the lab VM. No changes made.' }

    $interactive = $Host.Name -eq 'ConsoleHost' -and [Environment]::UserInteractive -and ![Console]::IsInputRedirected
    $vms = @(Get-VM -Name $vmName)
    if ($vms.Count -ne 1) { Request-Attention 'Expected exactly one lab VM by name.' }
    if ($sessionMode) {
        if ($vms[0].Id -ne $SessionVmId) { Request-Attention 'Lab VM no longer has the approved session identity.' }
        $vmId = $SessionVmId
    } else {
        $vmId = $vms[0].Id
    }
    $view = Get-LabView
    Write-QueueEvent 'PREFLIGHT' "VM=$vmName ID=$vmId. Three-second stop window before any VM change. Press Q or create STOP in this run."
    Wait-Interruptible 3000
    . (Join-Path $PSScriptRoot 'HvConsole.ps1')
    Assert-PlainPath $manifest
    $profiles = Read-HvProfiles $manifest
    $queue = @(Read-Worklist)
    if (Test-W04Request $runId $queue) {
        if (!$sessionMode -or $vmName -cne 'HV-SVM-L1-A') { throw 'W04 requires the dedicated A session.' }
        . (Join-Path $PSScriptRoot 'HvW04Release.ps1')
        $point = "HvQueue before $runId"
        $driveId = $view.DVD.Id
        $activeProfile = 'l1-w04-return'
        Invoke-W04Boot
        Write-QueueEvent 'WATCHING' 'Retaining the first bounded diagnostic frame; no approved PASS screen.'
        Wait-ConsoleResult $queue[0]
        Request-Attention 'Review the W04 guest evidence; no automatic PASS.'
    }
    if ('l1-handoff' -in $queue.Profile) {
        if ($dedicatedLane) { Request-Attention 'Serial handoff is disabled on lane VMs. No VM changes.' }
        $com = Get-VMComPort -VM $view.VM -Number 1
        if ($com.Path -ine '\\.\pipe\HV-SVM-L1-COM1') { Request-Attention 'Expected the lab COM1 pipe. No VM changes.' }
    }
    $driveId = $view.DVD.Id
    $mounted = Get-MountedProfile $view
    $point = "HvQueue before $runId"
    if (Get-VMSnapshot -VM $view.VM | Where-Object Name -eq $point) { Request-Attention 'This run already has a checkpoint. Use a new run directory.' }
    if ($view.State -eq 'Running') { Assert-Terminal $view $mounted -Prior }
    Write-QueueEvent 'CHECKPOINT' "Saving prior state as '$point'."
    $view = Get-LabView $view.State $view.Path
    Assert-QueueActive
    Checkpoint-VM -VM $view.VM -SnapshotName $point -Confirm:$false

    foreach ($item in $queue) {
        Assert-QueueActive
        $activeProfile = $item.Profile
        Write-QueueEvent 'NEXT' "Next boot: $($item.Profile). Five seconds to stop before changing the VM."
        Wait-Interruptible 5000
        if ($view.State -eq 'Running') {
            Write-QueueEvent 'GUARD' "Checking the live $mounted terminal before power-off."
            $view = Get-LabView 'Running' $view.Path
            Assert-Terminal $view $mounted
            $view = Get-LabView 'Running' $view.Path
            Assert-QueueActive
            Stop-VM -VM $view.VM -TurnOff -Force -Confirm:$false
        }
        Write-QueueEvent 'MOUNT' "Mounting reviewed $activeProfile media; SHA256=$($item.Digest)"
        $view = Get-LabView 'Off' $view.Path
        Assert-QueueActive
        Set-VMDvdDrive -VMDvdDrive $view.DVD -Path $item.Path -Confirm:$false
        $view = Get-LabView 'Off' $item.Path
        Assert-QueueActive
        Set-VMFirmware -VM $view.VM -FirstBootDevice $view.DVD -Confirm:$false
        Write-QueueEvent 'BOOT' 'Starting the isolated VM.'
        $view = Get-LabView 'Off' $item.Path
        Assert-QueueActive
        Start-VM -VM $view.VM -Confirm:$false
        $view = Get-LabView 'Running' $item.Path
        $mounted = $item.Profile
        if ($activeProfile -ceq 'l1-handoff') {
            Write-QueueEvent 'SERIAL' 'Requesting the post-handoff transcript from lab COM1.'
            try {
                & (Join-Path $PSScriptRoot 'Receive-HvHandoff.ps1') -OutputPath (Join-Path $RunDir 'l1-handoff.serial') -ShouldStop { Assert-QueueActive; return $false }
            } catch {
                if ($finalState -eq 'STOPPED') { throw }
                $frame = Get-HvConsoleFrame -VmId $view.VM.Id
                if ($null -ne $frame) { Save-Evidence $frame 'l1-handoff.png' }
                Request-Attention "Serial verification failed: $($_.Exception.Message)"
            }
            Write-QueueEvent 'SERIAL' 'Verified four ordered markers from COM1; saved l1-handoff.serial.'
        }
        Write-QueueEvent 'WATCHING' 'Waiting up to 60 seconds for reviewed live console evidence.'
        Wait-ConsoleResult $item
    }
    Assert-QueueActive
    $finalState = 'COMPLETE'
    $detail = 'All queued profiles passed. Last VM state retained.'
} catch {
    $detail = $_.Exception.Message
} finally {
    try { Write-QueueEvent $finalState $detail }
    finally {
        if ($events) { $events.Dispose() }
        foreach ($stream in $images.Values) { $stream.Dispose() }
        if ($ownsMutex) { $mutex.ReleaseMutex() }
        if ($mutex) { $mutex.Dispose() }
    }
}
exit $exitCodes[$finalState]
