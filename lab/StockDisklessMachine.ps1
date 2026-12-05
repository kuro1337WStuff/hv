#Requires -Version 5.1
# Read-only. The caller pins media separately and supplies the expected checkpoint and state.
function Get-StockDirectoryAttributes([string]$Directory) {
    [IO.File]::GetAttributes($Directory)
}

function Assert-StockStoreLocation([string]$Location, [string]$Store) {
    $location = $Location.TrimEnd('\')
    $comparison = [StringComparison]::OrdinalIgnoreCase
    if ($location -notmatch '\A[A-Za-z]:\\' -or $location.Substring(2) -match '[:/]|[. ](?:\\|$)' -or
        ![string]::Equals([IO.Path]::GetFullPath($location), $location, $comparison) -or
        (!($location.Equals($Store, $comparison)) -and !$location.StartsWith($Store + '\', $comparison))) {
        throw 'VM storage is not a canonical path inside the stock store.'
    }
    for ($directory = $location; $directory; $directory = [IO.Path]::GetDirectoryName($directory)) {
        $attributes = Get-StockDirectoryAttributes $directory
        if (!($attributes -band [IO.FileAttributes]::Directory) -or ($attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Missing or redirected VM storage directory: $directory"
        }
    }
}

function Get-StockDisklessMachine {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][guid]$VmId,
        [Parameter(Mandatory)][string]$Store,
        [Parameter(Mandatory)][AllowEmptyString()][string]$DvdPath,
        [Parameter(Mandatory)][guid]$CheckpointId,
        [Parameter(Mandatory)][string]$State
    )
    Set-StrictMode -Version 3.0 # A missing Path or ParentSnapshotId is not an observation of null.
    $ErrorActionPreference = 'Stop'
    $PSDefaultParameterValues = @{}
    $name = 'HV-SVM-L1-Stock'
    $nativeStore = [IO.Path]::Combine([Environment]::GetFolderPath('ProgramFiles'), "HvLabMachine-$name")
    if ($VmId -eq [guid]::Empty -or $State -cnotin 'Off','Running' -or ![Environment]::Is64BitProcess -or
        ![string]::Equals($Store, $nativeStore, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Expected a nonzero VM ID, stock Program Files store, and Off or Running state.'
    }
    if ($DvdPath -and ($DvdPath -notmatch '\A[A-Za-z]:\\' -or $DvdPath.Substring(2) -match '[:/]|[. ](?:\\|$)' -or
        ![string]::Equals([IO.Path]::GetFullPath($DvdPath), $DvdPath, [StringComparison]::OrdinalIgnoreCase))) {
        throw 'Expected a canonical local ISO path.'
    }
    $machines = @(Get-VM -Id $VmId)
    if ($machines.Count -ne 1) { throw 'Expected exactly the pinned VM.' }
    $vm = $machines[0]
    if ($vm.Id -ne $VmId -or ![string]::Equals($vm.Name, $name, [StringComparison]::Ordinal) -or
        ![string]::Equals($vm.ComputerName, [Environment]::MachineName, [StringComparison]::OrdinalIgnoreCase) -or
        $vm.Generation -ne 2 -or [string]$vm.State -cne $State -or $vm.MemoryStartup -ne 16GB -or
        $vm.DynamicMemoryEnabled -isnot [bool] -or $vm.DynamicMemoryEnabled -or
        [string]$vm.AutomaticStartAction -cne 'Nothing' -or [string]$vm.CheckpointType -cne 'Standard' -or
        $vm.AutomaticCheckpointsEnabled -isnot [bool] -or $vm.AutomaticCheckpointsEnabled) {
        throw 'Stock VM identity, state, memory or automatic actions changed.'
    }
    foreach ($location in $vm.ConfigurationLocation, $vm.SnapshotFileLocation, $vm.SmartPagingFilePath) {
        Assert-StockStoreLocation $location $Store
    }
    $processors = @(Get-VMProcessor -VM $vm)
    if ($processors.Count -ne 1 -or $processors[0].VMId -ne $VmId -or $processors[0].Count -ne 2 -or
        $processors[0].ExposeVirtualizationExtensions -isnot [bool] -or !$processors[0].ExposeVirtualizationExtensions) {
        throw 'Expected exactly two nested-enabled vCPUs.'
    }
    # Require a module capable of observing every resource; unsupported queries must stop the run.
    if (@(Get-VMNetworkAdapter -VM $vm).Count -or @(Get-VMHardDiskDrive -VM $vm).Count -or
        @(Get-VMAssignableDevice -VM $vm).Count -or @(Get-VMGpuPartitionAdapter -VM $vm).Count -or
        @(Get-VMFibreChannelHba -VM $vm).Count -or @(Get-VMPmemController -VM $vm).Count -or
        $null -ne $vm.RemoteFxAdapter -or $vm.BatteryPassthroughEnabled -isnot [bool] -or $vm.BatteryPassthroughEnabled) {
        throw 'Unexpected disk, network, or host hardware access.'
    }
    # Get-VMKeyStorageDrive is not supported for this Gen 2 machine. Its
    # configured topology is Get-VMSecurity (KsdEnabled/TpmEnabled).
    # Never change its protection settings or attempt a shielded console capture.
    $security = @(Get-VMSecurity -VM $vm)
    if ($security.Count -ne 1 -or $security[0].ComputerName -ine [Environment]::MachineName -or
        $security[0].IsDeleted -isnot [bool] -or $security[0].IsDeleted) { throw 'Missing current local VM security state.' }
    foreach ($flag in 'KsdEnabled','TpmEnabled','BindToHostTpm','Shielded') {
        if ($security[0].$flag -isnot [bool] -or $security[0].$flag) { throw "Unexpected security device or shielded console: $flag" }
    }
    foreach ($port in @(Get-VMComPort -VM $vm)) {
        if ($port.VMId -ne $VmId -or ![string]::IsNullOrEmpty($port.Path)) { throw 'Unexpected COM connection.' }
    }
    $drives = @(Get-VMDvdDrive -VM $vm)
    $mediaType = if ($DvdPath) { 'ISO' } else { 'None' }
    if ($drives.Count -ne 1 -or $drives[0].VMId -ne $VmId -or [string]::IsNullOrWhiteSpace($drives[0].Id) -or
        [string]$drives[0].DvdMediaType -cne $mediaType -or
        ![string]::Equals([string]$drives[0].Path, $DvdPath, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Expected the sole DVD drive with exactly the reviewed media state.'
    }
    $firmware = @(Get-VMFirmware -VM $vm)
    if ($firmware.Count -ne 1 -or $firmware[0].VMId -ne $VmId -or [string]$firmware[0].SecureBoot -cne 'Off') {
        throw 'Expected stock firmware with Secure Boot off.'
    }
    # VMBootSource.Device is a VMDevice, not its formatted description or its UEFI path.
    $boot = $firmware[0].BootOrder[0]
    if ($boot.VMId -ne $VmId -or [string]$boot.BootType -cne 'Drive' -or $boot.Device.VMId -ne $VmId -or
        ![string]::Equals($boot.Device.Id, $drives[0].Id, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'The sole verified DVD is not the first firmware boot device.'
    }
    $snapshots = @(Get-VMSnapshot -VM $vm)
    $parent = $vm.ParentSnapshotId
    if ($CheckpointId -eq [guid]::Empty) {
        if ($snapshots.Count -or ($null -ne $parent -and $parent -ne [guid]::Empty)) { throw 'Expected pristine checkpoint lineage.' }
    } else {
        if ($snapshots.Count -ne 1 -or $snapshots[0].Id -ne $CheckpointId -or $snapshots[0].VMId -ne $VmId -or
            [string]$snapshots[0].SnapshotType -cne 'Standard' -or $snapshots[0].IsAutomaticCheckpoint -isnot [bool] -or
            $snapshots[0].IsAutomaticCheckpoint -or $parent -ne $CheckpointId -or
            ($null -ne $snapshots[0].ParentSnapshotId -and $snapshots[0].ParentSnapshotId -ne [guid]::Empty)) {
            throw 'The specified standard checkpoint must be the sole checkpoint and live parent.'
        }
    }
    [pscustomobject]@{ VM = $vm; DVD = $drives[0] }
}
