#Requires -Version 5.1

<#
.SYNOPSIS
Reviews one independently released, diskless stock-firmware trial; -Execute spends it.
.DESCRIPTION
Run the reviewed, protected installation with native 64-bit Windows PowerShell -NoProfile.
No VM name, file path or guest command is accepted. Review is read-only. Execution also
requires an elevated local console and a typed confirmation; partial operations are final.
.PARAMETER PlanSha256
SHA-256 of the exact release.plan independently conveyed by its reviewer, lowercase hex.
.PARAMETER Execute
Checkpoint, mount and start the isolated stock VM once, then offer an attended console capture.
#>
[CmdletBinding()]
param([string]$PlanSha256,[switch]$Execute)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$programs = [Environment]::GetFolderPath('ProgramFiles')
$store = [IO.Path]::Combine($programs,'HvLabMachine-HV-SVM-L1-Stock')
$root = [IO.Path]::Combine($store,'StockDisklessTrial')
$entry = 'Invoke-StockDisklessTrial.ps1'
if ($PSCommandPath -ine [IO.Path]::Combine($root,$entry)) {
    if ($Execute) { throw 'Not the protected stock runner installation; no VM operation.' }
    Write-Output 'HOLD: source checkout, not the protected stock runner installation. No VM operation.'
    return
}
if ($PSVersionTable.PSEdition -ne 'Desktop' -or ![Environment]::Is64BitProcess -or
    [Environment]::GetCommandLineArgs() -inotcontains '-NoProfile' -or $null -ne (Get-Variable PSSenderInfo -ValueOnly -ErrorAction SilentlyContinue)) {
    throw 'Requires a local native 64-bit Windows PowerShell 5.1 -NoProfile process.'
}
if ($Execute) {
    $principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
    if (!$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -or $Host.Name -cne 'ConsoleHost' -or
        [Console]::IsInputRedirected -or [Console]::IsOutputRedirected -or ![Environment]::UserInteractive) {
        throw 'Execution requires an already-elevated, attended local console.'
    }
}
if ($PlanSha256 -cnotmatch '\A[0-9a-f]{64}\z') { throw 'HOLD: independently supplied release.plan SHA-256 required.' }
$windows = [Environment]::GetFolderPath('Windows')
$env:Path = "$windows\System32;$windows;$PSHOME"
$env:PSModulePath = "$PSHOME\Modules"
Set-Location -LiteralPath $PSHOME
[Environment]::CurrentDirectory = $PSHOME

function Assert-StockProtectedItem([string]$Path,[bool]$Directory,[bool]$Receipts=$false) {
    $attr = [IO.File]::GetAttributes($Path)
    if (($attr -band [IO.FileAttributes]::ReparsePoint) -or [bool]($attr -band [IO.FileAttributes]::Directory) -ne $Directory) { throw "Linked or wrong item type: $Path" }
    $acl = if ($Directory) { [IO.Directory]::GetAccessControl($Path) } else { [IO.File]::GetAccessControl($Path) }
    Assert-StockAcl $acl $Path $Receipts
}

function Assert-StockAcl($acl,[string]$Path,[bool]$Receipts) {
    $sid = [Security.Principal.SecurityIdentifier]
    $admins = 'S-1-5-32-544'; $system = 'S-1-5-18'
    if ($acl.GetOwner($sid).Value -notin $admins,$system) { throw "Untrusted owner: $Path" }
    # A missing discretionary ACL is not a protected ACL. For the fresh receipt files
    # also require inheritable OWNER RIGHTS to suppress an individual owner's WRITE_DAC.
    $sd = [Security.AccessControl.RawSecurityDescriptor]::new($acl.GetSecurityDescriptorBinaryForm(),0)
    if ($null -eq $sd.DiscretionaryAcl) { throw "Missing DACL: $Path" }
    foreach ($ace in $sd.DiscretionaryAcl) {
        if ($ace.AceType -notin 'AccessAllowed','AccessDenied') { throw "Unsupported DACL entry: $Path" }
    }
    $read = [int64][Security.AccessControl.FileSystemRights]'ReadAndExecute,Synchronize'
    $ownerRule = $false
    foreach ($rule in $acl.GetAccessRules($true,$true,$sid)) {
        if ($rule.AccessControlType -ne 'Allow') { continue }
        $who = $rule.IdentityReference.Value
        if (([int64]$rule.FileSystemRights -band (-bnot $read)) -and $who -notin $admins,$system) { throw "Non-custodian write access: $Path" }
        if ($who -eq 'S-1-3-4' -and ($rule.InheritanceFlags -band [Security.AccessControl.InheritanceFlags]::ObjectInherit) -and
            $rule.PropagationFlags -ne [Security.AccessControl.PropagationFlags]::NoPropagateInherit) { $ownerRule = $true }
    }
    if ($Receipts -and !$ownerRule) { throw 'Receipt files must inherit the stock store OWNER RIGHTS restriction.' }
}

# The operator installs known code; no script can establish its own initial trust.
# Program Files and its ancestors are OS trust anchors; reject redirection to another volume/tree.
for ($p=$programs; $p; $p=[IO.Path]::GetDirectoryName($p)) {
    if ([IO.File]::GetAttributes($p) -band [IO.FileAttributes]::ReparsePoint) { throw "Linked OS path: $p" }
}
Assert-StockProtectedItem $store $true
Assert-StockProtectedItem $root $true
$records = [IO.Path]::Combine($root,'evidence')
Assert-StockProtectedItem $records $true $true
$handles = [Collections.Generic.List[IO.FileStream]]::new()
$sha = [Security.Cryptography.SHA256]::Create()
function Get-StockHash([byte[]]$Bytes) { [BitConverter]::ToString($Bytes).Replace('-','').ToLowerInvariant() }
function Open-StockFile([string]$Path) {
    Assert-StockProtectedItem $Path $false
    $s = [IO.File]::Open($Path,'Open','Read','Read')
    $handles.Add($s)
    return $s
}
try {
    $files = @($entry,'StockDisklessRelease.ps1','StockDisklessMachine.ps1','StockDisklessAttempt.ps1','HvConsole.ps1')
    $manifest = [Text.StringBuilder]::new()
    foreach ($file in $files) {
        $s = Open-StockFile ([IO.Path]::Combine($root,$file))
        $null = $manifest.Append($file).Append(':').Append((Get-StockHash ($sha.ComputeHash($s)))).Append("`n")
    }
    $bundle = Get-StockHash ($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes($manifest.ToString())))
    $s = Open-StockFile ([IO.Path]::Combine($root,'release.plan'))
    if ($s.Length -lt 1 -or $s.Length -gt 2048) { throw 'Stock release size outside admission limit.' }
    $bytes = [byte[]]::new([int]$s.Length)
    for ($n=0; $n -lt $bytes.Length;) {
        $count = $s.Read($bytes,$n,$bytes.Length-$n)
        if (!$count) { throw 'Incomplete protected release.' }
        $n += $count
    }
    . ([IO.Path]::Combine($root,'StockDisklessRelease.ps1'))
    $plan = Read-StockDisklessRelease -Bytes $bytes -PlanSha256 $PlanSha256 -NowUtc ([DateTimeOffset]::UtcNow)
    if ($bundle -cne $plan.RunnerSha256) { throw 'Installed runner bundle differs from independent release.' }
    $iso = [IO.Path]::Combine($root,('stock-'+$plan.IsoSha256+'.iso'))
    $s = Open-StockFile $iso
    if ($s.Length -le 0 -or $s.Length -gt 128MB -or (Get-StockHash ($sha.ComputeHash($s))) -cne $plan.IsoSha256) { throw 'Stock media size or digest mismatch.' }
    . ([IO.Path]::Combine($root,'StockDisklessMachine.ps1'))
    . ([IO.Path]::Combine($root,'StockDisklessAttempt.ps1'))
    . ([IO.Path]::Combine($root,'HvConsole.ps1'))
    Import-Module Hyper-V -ErrorAction Stop
    if (!$Execute) {
        Assert-StockTrialOpen $plan $root
        Assert-StockHostCapacity $store
        $null = Get-StockDisklessMachine -VmId $plan.VmId -Store $store -DvdPath '' -CheckpointId ([guid]::Empty) -State Off
        if ([IO.Directory]::GetFileSystemEntries($records).Length) { throw 'First attempt evidence already exists.' }
        Write-Output "Reviewed $($plan.RunId): exact protected inputs, isolated VM Off, intent not spent. No VM operation."
    } else {
        Invoke-StockDisklessAttempt $plan $PlanSha256 $root $store $iso
    }
} finally {
    foreach ($handle in $handles) { $handle.Dispose() }
    $sha.Dispose()
}
