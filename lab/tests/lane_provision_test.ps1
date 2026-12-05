#Requires -Version 5.1
<#
.SYNOPSIS
Checks the dedicated checkout mapping and host eligibility without Hyper-V.
.DESCRIPTION
Executes only the provisioner's selection and preflight functions, with synthetic
VM and memory inventories and a temporary directory instead of Program Files.
No administrator rights are needed; no VM or service is accessed.
.EXAMPLE
powershell.exe -NoProfile -File .\lab\tests\lane_provision_test.ps1
#>
$ErrorActionPreference = 'Stop'
$PSModuleAutoLoadingPreference = 'None'

# As in lane_preflight_test.ps1, load definitions without invoking the entry point.
$source = [IO.Path]::Combine([IO.Path]::GetDirectoryName($PSScriptRoot), 'New-HvLane.ps1')
$tokens = $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($source, [ref]$tokens, [ref]$errors)
if ($errors.Count) { throw ($errors -join "`n") }
foreach ($functionName in 'Get-LaneProfile','Get-NewLaneStore','Set-NewLanePolicy') {
    $definition = @($ast.EndBlock.Statements | Where-Object {
        $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -eq $functionName
    })
    if ($definition.Count -ne 1) { throw "Expected one top-level definition of $functionName" }
    . ([scriptblock]::Create($definition[0].Extent.Text))
}

function Get-VM { $inventory }
function Get-CimInstance($ClassName, $Property) {
    if ($ClassName -ne 'Win32_OperatingSystem' -or $Property -ne 'FreePhysicalMemory') { throw 'Unexpected CIM query' }
    [pscustomobject]@{ FreePhysicalMemory=$freeKiB }
}
function Set-VM($VM,$AutomaticStartAction,$AutomaticCheckpointsEnabled,$CheckpointType,[bool]$BatteryPassthroughEnabled) {
    if ($PSBoundParameters.ContainsKey('BatteryPassthroughEnabled')) { $VM.BatteryPassthroughEnabled=$BatteryPassthroughEnabled }
}
function Assert-Refused([scriptblock]$Action, [string]$Expected) {
    try { $null = & $Action } catch {
        if ($_.Exception.Message -ne $Expected) { throw }
        return
    }
    throw "Expected refusal: $Expected"
}

$root = [IO.Path]::Combine([IO.Path]::GetTempPath(), [guid]::NewGuid().ToString('N'))
$null = [IO.Directory]::CreateDirectory($root)
try {
    Assert-Refused { Get-LaneProfile ([IO.Path]::Combine($root,'hv-lane-stock-copy')) } 'Not a dedicated lane runner checkout.'
    foreach ($case in @(
        @{ Checkout='hv-lane-a'; Name='HV-SVM-L1-A'; GiB=2; Minimum=8; Other='HV-SVM-L1-B' }
        @{ Checkout='hv-lane-b'; Name='HV-SVM-L1-B'; GiB=2; Minimum=8; Other='HV-SVM-L1-A' }
        @{ Checkout='hv-lane-stock'; Name='HV-SVM-L1-Stock'; GiB=16; Minimum=22; Other='HV-SVM-L1-A' }
    )) {
        $lane = Get-LaneProfile ([IO.Path]::Combine($root,$case.Checkout))
        if ($lane.Name -cne $case.Name -or $lane.MemoryStartupBytes -ne $case.GiB * 1GB) { throw "Wrong profile for $($case.Checkout)" }
        # Hyper-V may default host battery forwarding to true. Stock must turn it off;
        # neither existing lane should acquire a new host-version-dependent setting.
        $new=[pscustomobject]@{Name=$case.Name; BatteryPassthroughEnabled=$true}
        Set-NewLanePolicy $new
        if ($new.BatteryPassthroughEnabled -ne ($case.Checkout -cne 'hv-lane-stock')) { throw "Wrong battery isolation for $($case.Name)" }
        $expected = [IO.Path]::Combine($root,"HvLabMachine-$($case.Name)")
        $otherStore = [IO.Path]::Combine($root,"HvLabMachine-$($case.Other)")
        $otherVM = [pscustomobject]@{ Name=$case.Other }
        $inventory = @($otherVM)
        [IO.File]::WriteAllText($otherStore,'preserve')
        try {
            $freeKiB = $case.Minimum * (1GB / 1KB) - 1
            Assert-Refused { Get-NewLaneStore $lane $root } "Need at least $($case.Minimum) GiB of available physical memory."
            $freeKiB++
            if ((Get-NewLaneStore $lane $root) -cne $expected) { throw "Wrong eligible store for $($case.Name)" }

            $inventory += [pscustomobject]@{ Name=$case.Name }
            Assert-Refused { Get-NewLaneStore $lane $root } "VM $($case.Name) already exists. Not modifying it."
            $inventory = @($otherVM)
            $null = [IO.Directory]::CreateDirectory($expected)
            try { Assert-Refused { Get-NewLaneStore $lane $root } "Storage already exists: $expected" }
            finally { [IO.Directory]::Delete($expected,$false) }
            if ($otherVM.Name -cne $case.Other -or [IO.File]::ReadAllText($otherStore) -cne 'preserve') {
                throw "Eligibility modified the alternate lane $($case.Other)"
            }
        } finally { [IO.File]::Delete($otherStore) }
    }
} finally { [IO.Directory]::Delete($root,$false) }
'Lane provisioning: exact checkout mappings, memory boundaries, collision refusals and alternate-lane isolation passed.'
