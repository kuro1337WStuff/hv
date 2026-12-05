#Requires -Version 5.1
# Run in native, 64-bit Windows PowerShell. Does not load Hyper-V or inspect VM storage.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
Import-Module Microsoft.PowerShell.Management, Microsoft.PowerShell.Utility -ErrorAction Stop
$PSModuleAutoLoadingPreference = 'None'
. (Join-Path $PSScriptRoot '..\StockDisklessMachine.ps1')

$id = [guid]'f49463d1-6636-4504-b4bf-e28bc83d1a24'
$checkpoint = [guid]'66102ea5-f018-4671-b0c4-aaa3f62f7417'
$other = [guid]'1032bef8-343a-42f6-ac4a-834fe3573698'
$store = [IO.Path]::Combine([Environment]::GetFolderPath('ProgramFiles'), 'HvLabMachine-HV-SVM-L1-Stock')
$media = 'C:\authored-fixture\stock.iso'
function Reset-Fixture {
    $location = $store + '\HV-SVM-L1-Stock'
    $script:machine = [pscustomobject]@{
        Id=$id; Name='HV-SVM-L1-Stock'; ComputerName=[Environment]::MachineName; Generation=2; State='Off'
        ConfigurationLocation=$location; SnapshotFileLocation=$location; SmartPagingFilePath=$location
        MemoryStartup=16GB; DynamicMemoryEnabled=$false; AutomaticStartAction='Nothing'; CheckpointType='Standard'
        AutomaticCheckpointsEnabled=$false; BatteryPassthroughEnabled=$false; RemoteFxAdapter=$null; ParentSnapshotId=$null
    }
    $script:processor = [pscustomobject]@{ VMId=$id; Count=[long]2; ExposeVirtualizationExtensions=$true }
    $script:drive = [pscustomobject]@{ VMId=$id; Id="Microsoft:$id\0\0\D"; DvdMediaType='None'; Path=$null }
    $script:first = [pscustomobject]@{ VMId=$id; BootType='Drive'; Device=[pscustomobject]@{ VMId=$id; Id=$drive.Id } }
    $script:fw = [pscustomobject]@{ VMId=$id; SecureBoot='Off'; BootOrder=@($first) }
    $script:security=[pscustomobject]@{ ComputerName=[Environment]::MachineName; IsDeleted=$false; KsdEnabled=$false; TpmEnabled=$false; BindToHostTpm=$false; Shielded=$false }
    $script:ports = @([pscustomobject]@{ VMId=$id; Path=$null })
    $script:snaps = @(); $script:extra = @{}; $script:redirect = ''; $script:queryFailure = ''
    $script:request = @{ VmId=$id; Store=$store; State='Off'; DvdPath=''; CheckpointId=[guid]::Empty }
    $script:snap = [pscustomobject]@{ VMId=$id; Id=$checkpoint; ParentSnapshotId=$null; SnapshotType='Standard'; IsAutomaticCheckpoint=$false }
}
function Set-MountedFixture {
    $drive.DvdMediaType='ISO'; $drive.Path=$media; $machine.ParentSnapshotId=$checkpoint
    $script:snaps=@($snap); $request.CheckpointId=$checkpoint; $request.DvdPath=$media
}
function Get-StockDirectoryAttributes([string]$Directory) {
    if ($Directory -eq $script:redirect) { return [IO.FileAttributes]'ReparsePoint,Directory' }
    [IO.FileAttributes]::Directory
}
function Get-VM([guid]$Id) {
    if ($args.Count -or $Id -eq [guid]::Empty -or $Id -ne $script:id) { throw 'Unscoped VM lookup' }
    $script:machine
}
function Read-Fixture($VM, [string]$Kind) {
    if (![object]::ReferenceEquals($VM, $script:machine)) { throw 'Wrong getter target' }
    if ($script:queryFailure -eq $Kind) { Write-Error "$Kind cannot be observed" }
    if ($script:extra.ContainsKey($Kind)) { $script:extra[$Kind] }
}
function Get-VMProcessor($VM) { Read-Fixture $VM 'cpu'; $script:processor }
function Get-VMDvdDrive($VM) { Read-Fixture $VM 'dvd'; $script:drive }
function Get-VMFirmware($VM) { Read-Fixture $VM 'firmware'; $script:fw }
function Get-VMSnapshot($VM) { Read-Fixture $VM 'snapshot'; $script:snaps }
function Get-VMComPort($VM) { Read-Fixture $VM 'com'; $script:ports }
function Get-VMNetworkAdapter($VM) { Read-Fixture $VM 'nic' }
function Get-VMHardDiskDrive($VM) { Read-Fixture $VM 'disk' }
function Get-VMAssignableDevice($VM) { Read-Fixture $VM 'dda' }
function Get-VMGpuPartitionAdapter($VM) { Read-Fixture $VM 'gpu' }
function Get-VMFibreChannelHba($VM) { Read-Fixture $VM 'fc' }
function Get-VMPmemController($VM) { Read-Fixture $VM 'pmem' }
function Get-VMSecurity($VM) { Read-Fixture $VM 'security'; $script:security }
function Assert-Accept {
    $result = @(Get-StockDisklessMachine @request)
    if ($result.Count -ne 1 -or ($result[0].PSObject.Properties.Name -join ',') -cne 'VM,DVD' -or
        ![object]::ReferenceEquals($result[0].VM,$machine) -or ![object]::ReferenceEquals($result[0].DVD,$drive)) {
        throw 'Expected exactly one verified VM/DVD pair.'
    }
}
function Assert-Reject([scriptblock]$Change) {
    Reset-Fixture
    & $Change
    $observed = [Collections.ArrayList]::new(); $failed = $false
    try { Get-StockDisklessMachine @request | ForEach-Object { $null = $observed.Add($_) } }
    catch { $failed = $true }
    if (!$failed -or $observed.Count) { throw "Unsafe or partially returned machine: $Change" }
}
Reset-Fixture
Assert-Accept
Set-MountedFixture
Assert-Accept
$machine.State='Running'; $request.State='Running'
Assert-Accept

Assert-Reject { $request.VmId=[guid]::Empty }
Assert-Reject { $machine.Id=$other }
Assert-Reject { $machine.Name='HV-SVM-L1-stock' }
Assert-Reject { $machine.ComputerName='other-host' }
Assert-Reject { $machine.State='Running' }
Assert-Reject { $machine.State='Saved'; $request.State='Saved' }
Assert-Reject { $machine.Generation=1 }
Assert-Reject { $machine.MemoryStartup=2GB }
Assert-Reject { $machine.DynamicMemoryEnabled=$true }
Assert-Reject { $machine.AutomaticCheckpointsEnabled=$true }
Assert-Reject { $machine.AutomaticStartAction='StartIfRunning' }
Assert-Reject { $machine.CheckpointType='Production' }
Assert-Reject { $machine.ConfigurationLocation=$store+'-other\VM' }
Assert-Reject { $request.Store=$store+'-other'; $machine.ConfigurationLocation=$request.Store }
Assert-Reject { $machine.SnapshotFileLocation=$store+'\..\elsewhere' }
Assert-Reject { $script:redirect=$store }
Assert-Reject { $processor.Count=1 }
Assert-Reject { $processor.ExposeVirtualizationExtensions=$false }
Assert-Reject { $fw.SecureBoot='On' }
foreach ($kind in 'nic','disk','dda','gpu','pmem','fc','dvd') { Assert-Reject { $extra[$kind]=$drive } }
foreach ($flag in 'KsdEnabled','TpmEnabled','BindToHostTpm','Shielded','IsDeleted') { Assert-Reject { $security.$flag=$true } }
Assert-Reject { $security.PSObject.Properties.Remove('KsdEnabled') }
Assert-Reject { $script:queryFailure='security' }
Assert-Reject { $security.ComputerName='not-the-local-provider' }
Assert-Reject { $script:queryFailure='gpu' }
Assert-Reject { $machine.BatteryPassthroughEnabled=$true }
Assert-Reject { $machine.RemoteFxAdapter=$drive }
Assert-Reject { $ports[0].Path='\\.\pipe\serial' }
Assert-Reject { $ports[0].PSObject.Properties.Remove('Path') }
Assert-Reject { $drive.Path=$media }
Assert-Reject { $drive.DvdMediaType='PassThrough' }
Assert-Reject { $drive.PSObject.Properties.Remove('Path') }
Assert-Reject { Set-MountedFixture; $drive.Path='C:\other.iso' }
Assert-Reject { $drive.VMId=$other }
Assert-Reject { $fw.BootOrder=@([pscustomobject]@{ VMId=$id; BootType='File'; Device=$drive },$first) }
Assert-Reject { $first.Device.Id='another drive' }
Assert-Reject { $fw.BootOrder=@() }
Assert-Reject { $first.Device.VMId=$other }
Assert-Reject { $script:snaps=@($snap) }
Assert-Reject { $machine.ParentSnapshotId=$other }
Assert-Reject { $machine.PSObject.Properties.Remove('ParentSnapshotId') }
Assert-Reject { Set-MountedFixture; $snap.Id=$other }
Assert-Reject { Set-MountedFixture; $snap.VMId=$other }
Assert-Reject { Set-MountedFixture; $snap.SnapshotType='Recovery' }
Assert-Reject { Set-MountedFixture; $snap.IsAutomaticCheckpoint=$true }
Assert-Reject { Set-MountedFixture; $machine.ParentSnapshotId=$other }
Assert-Reject { Set-MountedFixture; $snap.ParentSnapshotId=$other }
Assert-Reject { Set-MountedFixture; $script:snaps=@($snap,$snap) }
Write-Host 'Stock diskless machine controls passed (authored objects only).'
