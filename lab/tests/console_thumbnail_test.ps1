#Requires -Version 5.1
# No live provider: exercise the shared A/B and diskless reader against authored CIM results.
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '..\HvConsole.ps1')
$id=[guid]::NewGuid(); $machine=[pscustomobject]@{Name=$id.ToString()}; $current=[pscustomobject]@{InstanceID='live'}; $service=[pscustomobject]@{Name='local service'}
function Get-CimInstance([string]$Namespace,[string]$ClassName,[string]$Filter) {
    if ($Namespace -cne 'root/virtualization/v2') { throw 'Wrong provider.' }
    if ($ClassName -eq 'Msvm_VirtualSystemManagementService') { return $service }
    if ($ClassName -ne 'Msvm_ComputerSystem' -or $Filter -cne "Name='$id'") { throw 'Wrong VM.' }; $machine
}
function Get-CimAssociatedInstance($InputObject,$Association,$ResultClassName) {
    if (![object]::ReferenceEquals($InputObject,$machine) -or $Association -cne 'Msvm_SettingsDefineState' -or $ResultClassName -cne 'Msvm_VirtualSystemSettingData') { throw 'Not live settings.' }; $current
}
function Invoke-CimMethod($InputObject,$MethodName,$Arguments) {
    if (![object]::ReferenceEquals($InputObject,$service) -or $MethodName -cne 'GetVirtualSystemThumbnailImage' -or ![object]::ReferenceEquals($Arguments.TargetSystem,$current)) { throw 'Wrong thumbnail target.' }; $response
}
function Assert-Fails([scriptblock]$Call,[string]$Expected) {
    try { $null=& $Call } catch { if ($_.Exception.Message -ceq $Expected) { return }; throw }; throw "Accepted: $Expected"
}
$response=[pscustomobject]@{ReturnValue=4096;ImageData=[byte[]]::new(1024*768*2)}
if ($null -ne (Get-HvConsoleFrame $id -AllowPending)) { throw 'Consumed pixels from incomplete job.' }
Assert-Fails { Get-HvConsoleFrame $id } 'Hyper-V thumbnail returned 4096.'
$response.ReturnValue=5
Assert-Fails { Get-HvConsoleFrame $id -AllowPending } 'Hyper-V thumbnail returned 5.'
$response.ReturnValue=0
$frame=Get-HvConsoleFrame $id -AllowPending
if ($frame.VmId -ne $id -or ![object]::ReferenceEquals($frame.ImageData,$response.ImageData)) { throw 'Lost completed frame or source identity.' }
$response.ImageData=[byte[]]::new(1)
Assert-Fails { Get-HvConsoleFrame $id -AllowPending } 'Incomplete RGB565 thumbnail.'
'PASS: attributed complete console frame only; pending, terminal and truncated results remain distinct.'
