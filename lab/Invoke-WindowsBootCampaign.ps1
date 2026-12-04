#Requires -Version 5.1
<#
.SYNOPSIS
Reviews or runs a bounded Windows boot campaign on the dedicated A bench.
.PARAMETER Status
Read the installed campaign decision without reserving a trial or changing a VM.
This is the default. An uninstalled checkout reports NotInstalled.
.PARAMETER ReviewPlan
Read and validate a local plan as data. Print its digest, scope, budget, expiry
and unsigned owner review text without consulting the ledger or bench.
.PARAMETER PlanSha256
Exact SHA-256 of the reviewed installed plan. Required for execution; optionally
use it to restrict a status query to the same plan.
.PARAMETER Post153
Select only the fixed post-153 sibling. The original store is historical input,
never the destination for this plan. An installed sibling selects itself.
.PARAMETER Post154
Select only the fixed post-154 source-device sibling. Neither predecessor
installation is eligible. An installed sibling selects itself.
.PARAMETER Post155
Select the bounded campaign that starts by preserving the actual 155 terminal.
.PARAMETER Activate
With -Execute only, verify the exact owner comment online and create the
protected campaign activation once. Without this switch post-155 is offline.
.PARAMETER VerifyOff
Fresh-process, observation-only phase of post-155 execution. The foreground
controller invokes this installed entry under the same token; no second grant.
.PARAMETER Execute
Opt in from the protected installation in an already elevated foreground console.
Each authorized row spends an intent, checkpoints once, selects pinned media,
starts the VM, and records observations. Starting is not a guest pass. Only a
post-155 grant includes its one predecessor terminal TurnOff; no partial retries.
#>
[CmdletBinding(DefaultParameterSetName='Status')]
param(
    [Parameter(ParameterSetName='Execution',Mandatory)][switch]$Execute,
    [Parameter(ParameterSetName='Execution')][switch]$Activate,
    [Parameter(ParameterSetName='Verification',Mandatory)][switch]$VerifyOff,
    [Parameter(ParameterSetName='Verification',Mandatory)][Parameter(ParameterSetName='Execution',Mandatory)][Parameter(ParameterSetName='Status')]
    [ValidatePattern('\A[0-9a-f]{64}\z')][string]$PlanSha256,
    [Parameter(ParameterSetName='Review',Mandatory)][string]$ReviewPlan,
    [Parameter(ParameterSetName='Execution')][Parameter(ParameterSetName='Status')][switch]$Post153,
    [Parameter(ParameterSetName='Execution')][Parameter(ParameterSetName='Status')][switch]$Post154,
    [Parameter(ParameterSetName='Execution')][Parameter(ParameterSetName='Status')][switch]$Post155,
    [Parameter(ParameterSetName='Status')][switch]$Status
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$benchId = [guid]'af1b9ae6-ff90-4d62-9aab-43cb3794bf97'
$benchName = 'HV-SVM-L1-A'

function Assert-CampaignPlain([string]$Path) {
    if ($Path -notmatch '\A[A-Za-z]:\\' -or [IO.Path]::GetFullPath($Path) -ine $Path) { throw "Noncanonical path: $Path" }
    for ($p = $Path; $p; $p = [IO.Path]::GetDirectoryName($p)) {
        if ([IO.File]::GetAttributes($p) -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse point: $p" }
    }
}

function Assert-InstalledItem([string]$Path,[switch]$CampaignRoot) {
    Assert-CampaignPlain $Path
    $acl = Get-Acl -LiteralPath $Path
    $trusted = @('S-1-5-18','S-1-5-32-544')
    if ($acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $trusted) { throw "Untrusted owner: $Path" }
    $rules = @($acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier]))
    if (!$rules.Count) { throw "Missing access rules: $Path" }
    $readOnly = [long][Security.AccessControl.FileSystemRights]'ReadAndExecute,Synchronize'
    $inheritBoth = [Security.AccessControl.InheritanceFlags]'ContainerInherit,ObjectInherit'
    $full = [long][Security.AccessControl.FileSystemRights]::FullControl
    $inheritors = @{}
    foreach ($ace in $rules) {
        if ($ace.AccessControlType -ne 'Allow') { continue }
        $sid = $ace.IdentityReference.Value
        $rights = [long]$ace.FileSystemRights
        if ($sid -notin $trusted -and ($rights -band (-bnot $readOnly))) { throw "Untrusted access beyond read/execute: $Path" }
        if ($CampaignRoot -and $sid -in $trusted -and ($rights -band $full) -eq $full -and
            ($ace.InheritanceFlags -band $inheritBoth) -eq $inheritBoth -and $ace.PropagationFlags -eq 'None') {
            $inheritors[$sid] = $true
        }
    }
    if ($CampaignRoot -and (!$acl.AreAccessRulesProtected -or $inheritors.Count -ne $trusted.Count)) {
        throw 'Campaign root requires a protected DACL with inheritable Administrator and SYSTEM full control.'
    }
}

function Get-CampaignHash([IO.Stream]$Stream) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($Stream)).Replace('-','').ToLowerInvariant() } finally { $sha.Dispose() }
}

function Open-CampaignFile([string]$Path, [string]$Digest) {
    Assert-CampaignPlain $Path
    $f = [IO.File]::Open($Path,'Open','Read','Read')
    try {
        if ((Get-CampaignHash $f) -cne $Digest) { throw "Digest mismatch: $Path" }
        return $f
    } catch { $f.Dispose(); throw }
}

function Assert-BenchAbsent([string]$Directory,[string[]]$Components) {
    Assert-CampaignPlain $Directory
    for ($i=0; $i -lt $Components.Length; ++$i) {
        $name = $Components[$i]
        # Enumerate the directory entry itself, without resolving a dangling target.
        # An inaccessible or replaced directory must not look like a missing entry.
        $entries = [IO.Directory]::GetFileSystemEntries($Directory,$name)
        if (!$entries.Length) { return }
        if ($entries.Length -ne 1 -or $i -eq $Components.Length-1) { throw "Active or ambiguous veto entry: $Directory\$name" }
        $Directory = $entries[0]
        Assert-CampaignPlain $Directory
        if (!([IO.File]::GetAttributes($Directory) -band [IO.FileAttributes]::Directory)) { throw "Invalid veto path component: $Directory" }
    }
}

function Assert-RunnerLive($c,$row) {
    Assert-WindowsCampaignLive $c
    Assert-BenchAbsent $sessionRoot @('session.json')
    Assert-BenchAbsent $lane @('build','runs',$row.run,'STOP')
    Assert-BenchAbsent $lane @('build','runs',$row.run,'REVOKED')
    if ($c['Post155']) {
        Assert-BenchAbsent $lane @('build','runs',$wc155Run,'STOP')
        Assert-BenchAbsent $lane @('build','runs',$wc155Run,'REVOKED')
    }
    if ($c['Post153'] -or $c['Post154'] -or $c['Post155']) {
        Assert-BenchAbsent $lane @('build','runs',$row.run)
        Assert-BenchAbsent $lane @('build','runs',$wcSourceRun,'STOP')
        Assert-BenchAbsent $lane @('build','runs',$wcSourceRun,'REVOKED')
    }
    if ($c['Post154'] -or $c['Post155']) {
        Assert-BenchAbsent $lane @('build','runs',$c.Campaign)
        Assert-BenchAbsent $lane @('build','runs',$wc154Run,'STOP')
        Assert-BenchAbsent $lane @('build','runs',$wc154Run,'REVOKED')
        if ([IO.Directory]::GetFileSystemEntries($pf,'HvWindowsBootReview-A-154').Length) {
            Assert-WindowsCampaignNoStop (Join-Path $pf 'HvWindowsBootReview-A-154')
        }
    }
}

function Get-BenchView([string]$State,[string]$DvdPath,[string]$DriveId,[switch]$FirstBoot,[switch]$Post154View) {
    $vm = Get-VM -Id $benchId
    if (@($vm).Count -ne 1 -or $vm.Id -ne $benchId -or $vm.Name -cne $benchName -or $vm.Generation -ne 2 -or
        [version]$vm.Version -lt [version]'9.3' -or [string]$vm.State -cne $State -or
        $vm.MemoryStartup -ne 2GB -or $vm.DynamicMemoryEnabled -ne $false -or $vm.CheckpointType -ne 'Standard' -or
        $vm.AutomaticCheckpointsEnabled -ne $false -or $vm.AutomaticStartAction -ne 'Nothing') { throw 'Bench A identity, configuration or power state mismatch.' }
    $location = $vm.ConfigurationLocation.TrimEnd('\')
    Assert-CampaignPlain $location
    if ($location -ine $vmStore -and !$location.StartsWith($vmStore+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Wrong VM store.' }
    $cpu = Get-VMProcessor -VM $vm
    $dvd = @(Get-VMDvdDrive -VM $vm)
    $firmware = Get-VMFirmware -VM $vm
    if ($cpu.Count -ne 2 -or $cpu.ExposeVirtualizationExtensions -ne $true -or $dvd.Count -ne 1 -or
        !$dvd[0].Id -or $dvd[0].Path -ine $DvdPath -or ($DriveId -and $dvd[0].Id -ine $DriveId) -or
        $firmware.SecureBoot -ne 'Off' -or @(Get-VMHardDiskDrive -VM $vm).Count -or
        @(Get-VMNetworkAdapter -VM $vm).Count -or @(Get-VMComPort -VM $vm | Where-Object Path).Count) { throw 'Bench A device configuration mismatch.' }
    if ($Post154View -and ($location -ine (Join-Path $vmStore $benchName) -or $dvd[0].Path -cne $DvdPath -or
        [string]$dvd[0].Id -cne 'Microsoft:AF1B9AE6-FF90-4D62-9AAB-43CB3794BF97\DC6B10A6-E4B8-4986-811E-7960418A3DDB\0\0\D')) { throw 'Not the inspected 154 VM location and exact mounted DVD.' }
    if (($FirstBoot -or $Post154View) -and @($firmware.BootOrder)[0].Device.Id -ine $dvd[0].Id) { throw 'DVD is not first in firmware.' }
    [pscustomobject]@{ VM=$vm; DVD=$dvd[0]; Snaps=@(Get-VMSnapshot -VM $vm) }
}

function Get-BenchGuid($Value) {
    $id = [guid]::ParseExact([string]$Value,'D')
    if ($id -eq [guid]::Empty) { throw 'Empty Hyper-V identity.' }
    return $id.ToString('D')
}

# This preserved Standard checkpoint contains the running 153 terminal; a later
# boot must start cold from an Off VM, never by applying/resuming the checkpoint.
function Assert-Post153SavedTree($View,$Base) {
    $saved=@($View.Snaps | Where-Object Name -eq 'W04 trial 153 preserved terminal')
    if ($saved.Count -ne 1 -or $saved[0].Name -cne 'W04 trial 153 preserved terminal' -or (Get-BenchGuid $saved[0].Id) -cne $Base.parent -or
        $saved[0].SnapshotType -ne 'Standard' -or $saved[0].State -ne 'Saved' -or
        (Get-BenchGuid $saved[0].ParentSnapshotId) -cne $Base.savedParent) { throw 'Preserved terminal checkpoint, state or parent changed.' }
    $dvd=@(Get-VMDvdDrive -VMSnapshot $saved[0])
    if ($dvd.Count -ne 1 -or $dvd[0].Path -cne $Base.dvdPath) { throw 'Preserved terminal DVD is not the original protected file.' }
    $old=@($View.Snaps | Where-Object { $_.Id -in $Base.ids -and $_.Id -ne $Base.parent } | Sort-Object Id | ForEach-Object { "$($_.Id)|$($_.ParentSnapshotId)|$($_.State)" })
    if ($old.Count -ne 22 -or (Get-WindowsCampaignLineHash $old) -cne $wcOldTree) {
        throw 'The 22 historical checkpoint identities, parents or states changed.'
    }
}

# Read the thumbnail of this unique Saved checkpoint, never the live VM's display.
# #310 hashes the trailing top-down 1024x768 RGB565 plane, not the CIM prefix.
function Assert-Post154SavedFrame($Snap) {
    $name='W04 trial 154 preserved terminal'; $ns='root/virtualization/v2'
    $sid=Get-BenchGuid $Snap.Id
    $identity='(?:^|[^a-f0-9-])'+[regex]::Escape($sid)+'(?:$|[^a-f0-9-])'
    $settings=@(Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemSettingData -Filter "ElementName='$name'" | Where-Object {
        $_.ElementName -ceq $name -and $_.VirtualSystemType -like '*Snapshot*' -and $_.InstanceID -imatch $identity
    })
    if ($settings.Count -ne 1) { throw 'Missing or ambiguous CIM settings for the preserved 154 checkpoint.' }
    $service=@(Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemManagementService)
    if ($service.Count -ne 1) { throw 'Missing or ambiguous Hyper-V management service.' }
    $pic=Invoke-CimMethod -InputObject $service[0] -MethodName GetVirtualSystemThumbnailImage -Arguments @{
        TargetSystem=$settings[0]; WidthPixels=[uint16]1024; HeightPixels=[uint16]768
    }
    $size=1024*768*2
    if ($pic.ReturnValue -ne 0 -or $pic.ImageData -isnot [byte[]] -or $pic.ImageData.Length -lt $size) { throw 'Unavailable or incomplete 154 Saved frame.' }
    $plane=[IO.MemoryStream]::new($pic.ImageData,$pic.ImageData.Length-$size,$size,$false)
    try { if ((Get-CampaignHash $plane) -cne $wc154Saved) { throw 'Preserved 154 Saved frame differs from the independently pinned plane.' } }
    finally { $plane.Dispose() }
}

function Get-Post154Checkpoint($View,[string]$Id,[string]$Name,[string]$Parent,[string]$State,[string]$Path) {
    $named=@($View.Snaps | Where-Object Name -eq $Name)
    if ($named.Count -ne 1 -or $named[0].Name -cne $Name -or (Get-BenchGuid $named[0].VMId) -cne $benchId.ToString() -or
        (Get-BenchGuid $named[0].Id) -cne $Id -or (Get-BenchGuid $named[0].ParentSnapshotId) -cne $Parent -or
        [string]$named[0].SnapshotType -cne 'Standard' -or [string]$named[0].State -cne $State) { throw "Wrong checkpoint identity, lineage or state: $Name" }
    $dvd=@(Get-VMDvdDrive -VMSnapshot $named[0])
    if ($dvd.Count -ne 1 -or $dvd[0].Path -cne $Path) { throw "Wrong historical checkpoint DVD: $Name" }
    return $named[0]
}

function Assert-Post154SavedTree($View,$Base) {
    # Original and prior are baselines from the held trial 153 and 154 plans.
    # Do not pass the 25-node successor baseline to the 153 Saved verifier.
    Assert-Post153SavedTree $View $Base.prior
    $old=@($View.Snaps | Where-Object { $_.Id -in $Base.ids -and $_.Id -ne $Base.parent } | Sort-Object Id)
    $edges=@(foreach ($s in $old) {
        if ([string]$s.SnapshotType -cne 'Standard') { throw 'Historical checkpoint type changed.' }
        "$(Get-BenchGuid $s.Id)|$(([string]$s.ParentSnapshotId).ToLowerInvariant())|$($s.State)"
    })
    if ($old.Count -ne 24 -or (Get-WindowsCampaignLineHash $edges) -cne $wc154Tree) { throw 'The 24 historical checkpoint identities, parents or states changed.' }
    $null=Get-Post154Checkpoint $View $Base.prior.savedParent "Windows campaign before $wcSourceRun" $Base.original.parent 'Off' $Base.original.dvdPath
    $null=Get-Post154Checkpoint $View $Base.savedParent "Windows campaign before $wc154Run" $Base.prior.parent 'Off' $Base.prior.dvdPath
    $saved=Get-Post154Checkpoint $View $Base.parent 'W04 trial 154 preserved terminal' $Base.savedParent 'Saved' $Base.dvdPath
    Assert-Post154SavedFrame $saved
}

# Only pending verification may wait on an exact baseline inventory with no named child:
# the live parent can advance to the returned child before snapshot enumeration catches up.
# Neither propagation view proves the child; success still requires its full cold lineage below.
function Test-BenchTree($View,$Base,[string]$Name,[string]$Child,[switch]$Pending) {
    $ids = @(foreach ($s in $View.Snaps) {
        if ((Get-BenchGuid $s.VMId) -ne $benchId) { throw 'Foreign checkpoint.' }
        Get-BenchGuid $s.Id
    })
    $v4=$Base -is [hashtable] -and $Base['dvdProfile'] -ceq 'protected-154'
    if ($Base -is [hashtable] -and $Base.ContainsKey('post155Context')) {
        Assert-Post155RetainedTree $Base.post155Context $View $Base.post155Context.ColdBase.parent
        foreach ($node in $Base.priorCold) {
            $null=Get-Post154Checkpoint $View $node.child $node.name $node.parent 'Off' $node.dvd
        }
    } elseif ($v4) { Assert-Post154SavedTree $View $Base }
    elseif ($Base -is [hashtable] -and $Base.ContainsKey('savedParent')) { Assert-Post153SavedTree $View $Base }
    $observed = (@($ids | Sort-Object) -join ',')
    $old = $Base.ids -join ','
    $named = @($View.Snaps | Where-Object Name -eq $Name)
    $liveParent = Get-BenchGuid $View.VM.ParentSnapshotId
    if ($observed -ceq $old -and !$named.Count) {
        if (!$Child -and $liveParent -ceq $Base.parent) { return $true }
        if ($Pending -and $Child -and $Child -notin $Base.ids -and
            ($liveParent -ceq $Base.parent -or $liveParent -ceq $Child)) { return $false }
    }
    if (!$Child -or $Child -in $Base.ids -or $liveParent -cne $Child -or
        $observed -cne (@(@($Base.ids) + $Child | Sort-Object) -join ',') -or $named.Count -ne 1) { throw 'Mixed or unexpected checkpoint inventory.' }
    $s = $named[0]
    if ($s.Name -cne $Name -or (Get-BenchGuid $s.Id) -cne $Child -or (Get-BenchGuid $s.ParentSnapshotId) -cne $Base.parent -or
        $s.State -ne 'Off' -or $s.SnapshotType -ne 'Standard') { throw 'New checkpoint lineage or cold state mismatch.' }
    $dvd = @(Get-VMDvdDrive -VMSnapshot $s)
    $exact=$v4 -or ($Base -is [hashtable] -and $Base.ContainsKey('post155Context'))
    if ($dvd.Count -ne 1 -or $dvd[0].Path -ine $Base.dvdPath -or ($exact -and $dvd[0].Path -cne $Base.dvdPath)) { throw 'New checkpoint contains the wrong prior DVD.' }
    return $true
}

function Write-BenchReceipt($c,$row,[string]$Phase,$Data) {
    $path = Join-Path $c.Root "$($row.run).$Phase.json"
    $record = [ordered]@{run=$row.run;trial=$row.trial;vm=$benchId.ToString();media=$row.sha256;phase=$Phase;utc=[datetime]::UtcNow.ToString('o');data=$Data}
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes((ConvertTo-Json $record -Depth 6 -Compress))
    $stream = [IO.File]::Open($path,'CreateNew','Write','None')
    try { $stream.Write($bytes,0,$bytes.Length); $stream.Flush($true) } finally { $stream.Dispose() }
    Assert-InstalledItem $path
}

function Get-NextColdBase($c,$row) {
    $post155=$c -is [hashtable] -and $c['Post155']
    $base = if ($post155) { $c.ColdBase.Clone() } else { $c.Baseline }
    if ($post155) { $priorCold=@() }
    foreach ($prior in $c.Rows) {
        if ($prior.run -ceq $row.run) {
            if ($post155) { $base.post155Context=$c; $base.priorCold=$priorCold }
            return $base
        }
        # The controller admits the next row only after same-run review, including orderly Off.
        $path = Join-Path $c.Root "$($prior.run).boot.json"
        Assert-InstalledItem $path
        $proof = Get-WindowsCampaignFile -Path $path -ProtectedRoot $c.Root -Text
        $boot = ConvertFrom-Json -InputObject $proof.Text
        if ($boot.phase -cne 'boot' -or $boot.run -cne $prior.run -or $boot.vm -ne $benchId -or $boot.media -cne $prior.sha256 -or
            $boot.trial -ne $prior.trial -or $boot.data.parent -cne $base.parent) { throw 'Prior boot receipt identity mismatch.' }
        $child = Get-BenchGuid $boot.data.child
        if ($child -in $base.ids) { throw 'Prior child is not new.' }
        if ($post155) { $priorCold+=@{name="Windows campaign before $($prior.run)";child=$child;parent=$base.parent;dvd=$base.dvdPath} }
        $base = @{parent=$child;ids=@(@($base.ids) + $child | Sort-Object);dvdPath=(Join-Path $c.Root "media\$($prior.iso)");dvdSha256=$prior.sha256}
    }
    throw 'Row not in selected plan.'
}

function Wait-BenchSample($Clock,[int]$At,$c,$row) {
    while ($Clock.Elapsed.TotalSeconds -lt $At) { Assert-RunnerLive $c $row; Start-Sleep -Milliseconds 250 }
}

function Get-BenchColdStart($Base,[string]$Name,[string]$Drive,[switch]$Post155View) {
    $v4=$Base -is [hashtable] -and $Base['dvdProfile'] -ceq 'protected-154'
    $v=Get-BenchView 'Off' $Base.dvdPath $Drive -Post154View:($v4 -or $Post155View)
    if ($Base -is [hashtable] -and $Base.ContainsKey('savedParent') -and $v.DVD.Path -cne $Base.dvdPath) { throw 'Mounted prior DVD is not the literal protected return path.' }
    $null=Test-BenchTree $v $Base $Name ''
    return $v
}

function Invoke-BenchAttempt($c,$row) {
    Assert-RunnerLive $c $row
    $base = Get-NextColdBase $c $row
    $post155View=$c -is [hashtable] -and $c['Post155']
    $v4=$post155View -or ($base -is [hashtable] -and $base['dvdProfile'] -ceq 'protected-154')
    $target = Join-Path $c.Root "media\$($row.iso)"
    Assert-InstalledItem (Join-Path $c.Root 'media'); Assert-InstalledItem $target
    $files = [Collections.Generic.List[IDisposable]]::new()
    try {
        # Successor history holds both hashed DVDs for the installed invocation,
        # including status and lock acquisition. Legacy rows retain per-row guards.
        if (!$post155View -and !($base -is [hashtable] -and $base.ContainsKey('savedParent'))) {
            foreach ($image in @(@($base.dvdPath,$base.dvdSha256),@($target,$row.sha256))) {
                $handle = Open-WindowsCampaignFile -Path $image[0]
                $files.Add($handle)
                if ((Get-CampaignHash $handle) -cne $image[1]) { throw 'Pinned DVD digest mismatch.' }
            }
        }
        $name = "Windows campaign before $($row.run)"
        $v=Get-BenchColdStart $base $name '' -Post155View:$post155View
        $drive = [string]$v.DVD.Id
        Assert-RunnerLive $c $row
        Start-WindowsCampaignAttempt $c $row
        $v=Get-BenchColdStart $base $name $drive -Post155View:$post155View
        Assert-RunnerLive $c $row
        $returned = @(Checkpoint-VM -VM $v.VM -SnapshotName $name -Passthru -Confirm:$false)
        if ($returned.Count -ne 1 -or (Get-BenchGuid $returned[0].VMId) -ne $benchId) { throw 'Uncorroborated checkpoint return.' }
        $child = Get-BenchGuid $returned[0].Id
        if ($child -in $base.ids) { throw 'Checkpoint did not return a new child.' }
        $clock = [Diagnostics.Stopwatch]::StartNew()
        do {
            Assert-RunnerLive $c $row
            $v = Get-BenchView 'Off' $base.dvdPath $drive -Post154View:$v4
            $ok = Test-BenchTree $v $base $name $child -Pending
            if ($clock.Elapsed.TotalSeconds -ge 30) { throw 'Checkpoint verification timed out. Intent is spent.' }
            if (!$ok) { Start-Sleep -Milliseconds 250 }
        } until ($ok)
        $lineage = @{parent=$base.parent;child=$child}
        Write-BenchReceipt $c $row checkpoint $lineage
        $v = Get-BenchView 'Off' $base.dvdPath $drive -Post154View:$v4; $null = Test-BenchTree $v $base $name $child
        Assert-RunnerLive $c $row
        Set-VMDvdDrive -VMDvdDrive $v.DVD -Path $target -Confirm:$false
        $v = Get-BenchView 'Off' $target $drive -Post154View:$v4; $null = Test-BenchTree $v $base $name $child
        Write-BenchReceipt $c $row mount $lineage
        $v = Get-BenchView 'Off' $target $drive -Post154View:$v4; $null = Test-BenchTree $v $base $name $child
        Assert-RunnerLive $c $row
        Set-VMFirmware -VM $v.VM -FirstBootDevice $v.DVD -Confirm:$false
        $v = Get-BenchView 'Off' $target $drive -FirstBoot -Post154View:$v4; $null = Test-BenchTree $v $base $name $child
        Write-BenchReceipt $c $row firmware $lineage
        $v = Get-BenchView 'Off' $target $drive -FirstBoot -Post154View:$v4; $null = Test-BenchTree $v $base $name $child
        Assert-RunnerLive $c $row
        $started = [datetime]::UtcNow
        $watch = [Diagnostics.Stopwatch]::StartNew()
        $null = Start-VM -VM $v.VM -Confirm:$false
        $v = Get-BenchView 'Running' $target $drive -FirstBoot -Post154View:$v4; $null = Test-BenchTree $v $base $name $child
        Write-BenchReceipt $c $row started @{parent=$base.parent;child=$child;startUtc=$started.ToString('o');state='Running'}
        $captures = @(foreach ($at in 1,5,15) {
            Wait-BenchSample $watch $at $c $row
            $v = Get-BenchView 'Running' $target $drive -FirstBoot -Post154View:$v4; $null = Test-BenchTree $v $base $name $child
            Assert-RunnerLive $c $row
            if ($watch.Elapsed.TotalSeconds -ge 45) { throw 'Console observation window elapsed; retain intent.' }
            $frame = Get-HvConsoleFrame -VmId $benchId
            if ($watch.Elapsed.TotalSeconds -ge 45 -or $frame.VmId -ne $benchId -or $frame.CapturedUtc -lt $started) { throw 'Console observation is late or does not identify this VM/time.' }
            Assert-RunnerLive $c $row
            $filename = "$($row.run).console-$at.png"; $path = Join-Path $c.Root $filename
            Save-HvConsoleFrame $frame $path; Assert-InstalledItem $path
            @{file=$filename;utc=$frame.CapturedUtc.ToString('o');sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()}
        })
        Write-BenchReceipt $c $row boot @{parent=$base.parent;child=$child;startUtc=$started.ToString('o');console=$captures;state='Running';iso=$row.iso}
        $hash = (Get-FileHash -LiteralPath (Join-Path $c.Root "$($row.run).boot.json") -Algorithm SHA256).Hash.ToLowerInvariant()
        Assert-RunnerLive $c $row
        Complete-WindowsCampaignAttempt $c $row -Result Observed -BootSha256 $hash
    } finally { foreach ($f in $files) { $f.Dispose() } }
}

# The investigation runner shares the same bench identity and device guards.
# Importing these functions must never inspect a real VM or act on a legacy plan.
if ($MyInvocation.InvocationName -eq '.') { return }

# No installation, elevation, host changes, network discovery or listener startup.
if ($PSVersionTable.PSEdition -ne 'Desktop' -or ![Environment]::Is64BitProcess) { throw 'Use native 64-bit Windows PowerShell 5.1.' }
if ($PSCmdlet.ParameterSetName -eq 'Review') {
    . (Join-Path $PSScriptRoot 'WindowsBootCampaign.ps1')
    $plan = Get-WindowsCampaignPlan -Path ([IO.Path]::GetFullPath($ReviewPlan))
    [pscustomobject]@{Action='ReviewOnly';Campaign=$plan.Campaign;PlanSha256=$plan.PlanSha256;Expires=$plan.Expires
        VM=$plan.VmId;Rows=$plan.Rows;MaxAttempts=$plan.MaxAttempts;OwnerText=$plan.OwnerText}
    return
}
$pf = [Environment]::GetFolderPath('ProgramFiles')
if ([int]$Post153.IsPresent+[int]$Post154.IsPresent+[int]$Post155.IsPresent -gt 1) { throw 'Select only one successor installation.' }
$originalRoot=Join-Path $pf 'HvWindowsBootCampaign-A'
$nextRoot=Join-Path $pf 'HvWindowsBootCampaign-A-Post153'
$deviceRoot=Join-Path $pf 'HvWindowsBootCampaign-A-Post154'
$boundedRoot=Join-Path $pf 'HvWindowsBootCampaign-A-Post155'
$root=if ($Post155 -or $VerifyOff) { $boundedRoot }
      elseif ($Post154) { $deviceRoot }
      elseif ($Post153) { $nextRoot }
      elseif ($PSScriptRoot -ieq $deviceRoot) { $deviceRoot }
      elseif ($PSScriptRoot -ieq $boundedRoot) { $boundedRoot }
      elseif ($PSScriptRoot -ieq $nextRoot) { $nextRoot }
      else { $originalRoot }
if ($PSScriptRoot -in $originalRoot,$nextRoot,$deviceRoot,$boundedRoot -and $root -ine $PSScriptRoot) { throw 'An installed runner may select only its own store.' }
$ops = 'C:\Users\Loki\projects\hv-operations'
$lane = 'C:\Users\Loki\projects\hv-lane-a'
$vmStore = Join-Path $pf "HvLabMachine-$benchName"
$installed = Join-Path $root 'Invoke-WindowsBootCampaign.ps1'
if ($Activate -and !$Execute) { throw 'Activation requires explicit protected execution.' }
$acting=$Execute -or $VerifyOff
if (!$acting -and !(Test-Path -LiteralPath $installed -PathType Leaf)) {
    [pscustomobject]@{Action='NotInstalled';Location=$root;VM=$benchId;Authorized=$false}; return
}
if ($acting -and $PSCommandPath -ine $installed) { throw 'Execution requires the fixed operator-installed runner.' }
if ($acting) {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    if (!([Security.Principal.WindowsPrincipal]::new($id)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -or
        $id.Owner.Value -notin 'S-1-5-18','S-1-5-32-544' -or $Host.Name -ne 'ConsoleHost' -or
        ![Environment]::UserInteractive -or [Console]::IsInputRedirected) { throw 'Execution requires an already elevated foreground native console and protected receipt owner.' }
}
$env:Path = "$([Environment]::GetFolderPath('Windows'))\System32;$PSHOME"
$env:PSModulePath = "$PSHOME\Modules;$pf\WindowsPowerShell\Modules"
$installedFiles = [Collections.Generic.List[IDisposable]]::new()
try {
    Assert-InstalledItem $root -CampaignRoot
    $planPath = Join-Path $root 'campaign.plan'
    Assert-InstalledItem $planPath
    $planFile = [IO.File]::Open($planPath,'Open','Read','Read'); $installedFiles.Add($planFile)
    $digest = Get-CampaignHash $planFile
    if ($PlanSha256 -and $digest -cne $PlanSha256) { throw 'Installed plan does not match the selected digest.' }
    if ($planFile.Length -gt 16384) { throw 'Oversized plan.' }
    $rawPlan = [IO.File]::ReadAllText($planPath)
    if (($root -ieq $deviceRoot) -ne $rawPlan.StartsWith("windows-10-l2-post154-v4`n",[StringComparison]::Ordinal)) {
        throw 'The post-154 plan and its fixed installation must be selected together.'
    }
    $bounded=$rawPlan.StartsWith("windows-10-l2-post155-campaign-v1`n",[StringComparison]::Ordinal)
    if (($root -ieq $boundedRoot) -ne $bounded -or (!$bounded -and ($Activate -or $VerifyOff))) { throw 'New campaign authority requires its own fixed installed root and plan.' }
    $pin = [regex]::Matches($rawPlan,'(?m)^manifest=([0-9a-f]{64})$')
    if ($pin.Count -ne 1) { throw 'Missing or ambiguous manifest pin.' }
    $manifest = Join-Path $root 'code.manifest'
    Assert-InstalledItem $manifest
    $manifestFile = Open-CampaignFile $manifest $pin[0].Groups[1].Value
    $installedFiles.Add($manifestFile)
    if ($manifestFile.Length -gt 512) { throw 'Oversized manifest.' }
    $names = @('Invoke-WindowsBootCampaign.ps1','WindowsBootCampaign.ps1','HvConsole.ps1')
    if ($bounded) { $names+='Post155Terminal.ps1' }
    $lines = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($manifest)).Split("`n")
    if ($lines.Count -ne $names.Count+1 -or $lines[-1] -cne '') { throw 'Wrong number of LF-terminated manifest entries.' }
    for ($i=0; $i -lt $names.Count; ++$i) {
        if ($lines[$i] -cnotmatch ('\A([0-9a-f]{64})  '+[regex]::Escape($names[$i])+'\z')) { throw 'Wrong code manifest.' }
        $pinHash = $Matches[1]; $path = Join-Path $root $names[$i]
        Assert-InstalledItem $path; $installedFiles.Add((Open-CampaignFile $path $pinHash))
    }
    . (Join-Path $root 'WindowsBootCampaign.ps1')
    . (Join-Path $root 'HvConsole.ps1')
    if ($bounded) { . (Join-Path $root 'Post155Terminal.ps1') }
    $laneBytes = [IO.MemoryStream]::new([Text.Encoding]::UTF8.GetBytes($lane.ToLowerInvariant()))
    try { $sessionRoot = Join-Path $pf ('HvLabSession-'+(Get-CampaignHash $laneBytes).Substring(0,20)) } finally { $laneBytes.Dispose() }
    $observed = @(Get-VM -Name $benchName)
    if ($observed.Count -ne 1 -or $observed[0].Id -ne $benchId -or $observed[0].Name -cne $benchName) { throw 'The real A VM does not match the campaign identity.' }
    $c = Open-WindowsBootCampaign -Root $root -PolicyPath (Join-Path $ops 'windows_l2.json') -StopRoot $ops -PlanSha256 $digest -VmId ($observed[0].Id.ToString()) -SourceHandles $installedFiles -Activate:$Activate
    do {
        $decision = Get-WindowsCampaignDecision $c
        if ($VerifyOff -and $decision.Action -cne 'VerifyOff') { throw 'No pending independent Off verification.' }
        if ($c.Post155) {
            Assert-RunnerLive $c $decision.Row
            if (!$acting -and $decision.Action -ceq 'Ready') {
                $null=Get-BenchColdStart (Get-NextColdBase $c $decision.Row) ("Windows campaign before "+$decision.Row.run) '' -Post155View
            }
        }
        if (($c['Post154'] -or (!$Execute -and $c['Post153'])) -and $decision.Action -ceq 'Ready') {
            Assert-RunnerLive $c $decision.Row
            $null=Get-BenchColdStart $c.Baseline ("Windows campaign before "+$decision.Row.run) ''
            Assert-RunnerLive $c $decision.Row
        }
        if (!$acting -or $decision.Action -in 'Done','Exhausted') { $decision; return }
        if ($decision.Action -ceq 'VerifyOff' -and !$VerifyOff) {
            # No broker handle/mutex is held here. The verifier reopens the
            # installed manifest and local grant and acquires both locks itself.
            & "$PSHOME\powershell.exe" -NoLogo -NoProfile -File $installed -VerifyOff -PlanSha256 $digest
            if ($LASTEXITCODE -ne 0 -or (Get-Post155TerminalStage $c) -cne 'VerifiedOff') { throw 'Fresh process did not record verified Off.' }
            continue
        }
        if ($decision.Action -eq 'Wait') {
            # Return the observed row to the manager. A resident approval poller
            # cannot review a guest console; -Execute resumes this same campaign.
            if ($c['Post155']) { $decision; return }
            Write-Verbose 'Awaiting reviewed same-run evidence. No lease held and no VM actions.'
            Start-Sleep -Seconds 5; continue
        }
        if ($decision.Action -cnotin 'Ready','Preserve','VerifyOff') { throw 'Unknown decision; no mutation.' }
        # Cooperate with both generations of the native worker. Never create or write
        # the broker lease. Missing, abandoned, inaccessible or busy means stop.
        Assert-CampaignPlain (Join-Path $sessionRoot 'active.lock')
        $lease = [IO.File]::Open((Join-Path $sessionRoot 'active.lock'),'Open','Read','None')
        try {
            $mutex = [Threading.Mutex]::new($false,"Global\HvQueue-$benchName")
            $owned = $false
            try {
                try { $owned = $mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $owned = $true; throw 'Abandoned A mutex; inspection required.' }
                if (!$owned) { throw 'Another worker holds the A mutex.' }
                $locked = Get-WindowsCampaignDecision $c
                if ($locked.Action -cne $decision.Action -or $locked.Row.run -cne $decision.Row.run) { throw 'Decision changed during lock acquisition.' }
                $hostCpu = @(Get-CimInstance -ClassName Win32_Processor)
                if (!$hostCpu.Count -or @($hostCpu | Where-Object Manufacturer -ne 'AuthenticAMD').Count) { throw 'Expected AMD SVM host.' }
                if ($locked.Action -ceq 'Preserve') { Invoke-Post155Preserve $c }
                elseif ($VerifyOff) { Confirm-Post155Off $c; return }
                else { Invoke-BenchAttempt $c $locked.Row }
            } finally { if ($owned) { $mutex.ReleaseMutex() }; $mutex.Dispose() }
        } finally { $lease.Dispose() }
    } while ($true)
} catch {
    if ($acting) { throw }
    [pscustomobject]@{Action='Blocked';Reason=$_.Exception.Message;Authorized=$false}
} finally { foreach ($file in $installedFiles) { $file.Dispose() } }
