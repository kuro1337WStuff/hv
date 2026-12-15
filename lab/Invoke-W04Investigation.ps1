#Requires -Version 5.1

<#
.SYNOPSIS
Review or resume a task-scoped Windows L2 investigation on isolated bench A.
.DESCRIPTION
-ReviewPlan reads data only. -Activate verifies one owner decision for the task;
-Execute then uses its protected local activation across candidate builds and
process restarts. There is no listener, elevation or execution of ticket code.
A v2 plan permits preservation from Running or Saved before a slot's first
intent. The runner verifies a new Standard checkpoint of the original terminal
before it powers off or removes the working saved state. It never restores a
checkpoint or resumes the source. Earlier plans retain their original scope.
.PARAMETER PlanSha256
Independently reviewed SHA-256 of the installed plan, required for installed actions.
.PARAMETER VerifyOff
Internal foreground handoff. Only a new native process may verify saved-to-Off.
#>
[CmdletBinding(DefaultParameterSetName='Status')]
param(
    [Parameter(Mandatory,ParameterSetName='Review')][string]$ReviewPlan,
    [Parameter(Mandatory,ParameterSetName='Execution')][switch]$Execute,
    [Parameter(ParameterSetName='Execution')][switch]$Activate,
    [Parameter(Mandatory,ParameterSetName='Verification')][switch]$VerifyOff,
    [Parameter(ParameterSetName='Status')][switch]$Status,
    [Parameter(Mandatory,ParameterSetName='Execution')][Parameter(Mandatory,ParameterSetName='Verification')][Parameter(ParameterSetName='Status')]
    [ValidatePattern('\A[0-9a-f]{64}\z')][string]$PlanSha256
)

function Invoke-W04InvestigationStep($C,[switch]$VerifyOff) {
    # Caller owns the bench locks. Ask the ledger again after every effect; a
    # partial intent is never a command to retry. No owner lookup at this layer.
    Assert-W04Authority $C
    $d=Get-W04Decision $C
    if ($VerifyOff -and $d.Action -cne 'VerifyOff') { throw 'No pending independent Off verification.' }
    if ($d.Action -cin 'Preserve','Boot' -or ($VerifyOff -and $d.Action -ceq 'VerifyOff')) {
        $null=Invoke-W04BenchAction $C $d
        return [pscustomobject]@{Action='Advanced';Slot=$d.Slot;Phase=$d.Action}
    }
    return $d
}

function Assert-W04SiteVeto($C) {
    # The board is a continuing veto on the issued grant, not a renewal or an
    # instruction to run. Read one snapshot, check its bytes and then its fields.
    $board=Get-WindowsCampaignFile (Join-Path $ops 'windows_l2.json') -Text
    if ($board.Hash -cne $C.PolicySha256) { throw 'The campaign board changed or closed.' }
    Assert-WindowsCampaignBoard $C $board.Text
    Assert-WindowsCampaignNoStop $ops -OperationsRoot
    $evidence=Join-Path $ops 'evidence'
    Assert-WindowsCampaignNoStop $evidence
    Assert-WindowsCampaignNoStop $installBase
    Assert-WindowsCampaignNoStop $C.Root
    Assert-WindowsCampaignNoStop (Join-Path $C.Root 'media')
    Assert-BenchAbsent $sessionRoot @('session.json')
    Assert-BenchAbsent $lane @('build','runs',$C.Campaign)
    Assert-BenchAbsent $lane @('build','runs',$C.SourceRun,'STOP')
    Assert-BenchAbsent $lane @('build','runs',$C.SourceRun,'REVOKED')
    # Unallocated slots have no effects or artifacts. Check the actual current
    # trial in CheckRowVeto instead of scanning the whole future budget.
    foreach ($trial in @('153','154','155','156')+@($C.FirstTrial-1)) {
        $dir=Join-Path $evidence ([string]$trial)
        if ([IO.Directory]::GetFileSystemEntries($evidence,[string]$trial).Length) { Assert-WindowsCampaignNoStop $dir }
    }
    if ($C['Seed']) {
        $sourceStore=[IO.Path]::GetDirectoryName($C.Seed.FramePath)
        Assert-WindowsCampaignNoStop $sourceStore
        Assert-WindowsCampaignNoStop (Join-Path $sourceStore 'media')
    }
    foreach ($name in 'HvWindowsBootCampaign-A','HvWindowsBootCampaign-A-Post153','HvWindowsBootCampaign-A-Post154','HvWindowsBootCampaign-A-Post155','HvWindowsBootCustody-A-153','HvWindowsBootCustody-A-154','HvWindowsBootReview-A-154') {
        if (![IO.Directory]::GetFileSystemEntries($pf,$name).Length) { continue }
        $dir=Join-Path $pf $name; Assert-WindowsCampaignNoStop $dir
        if ([IO.Directory]::GetFileSystemEntries($dir,'media').Length) { Assert-WindowsCampaignNoStop (Join-Path $dir 'media') }
    }
}

function Invoke-W04Locked([scriptblock]$Operation) {
    $lock=Join-Path $sessionRoot 'active.lock'; Assert-CampaignPlain $lock
    $lease=[IO.File]::Open($lock,'Open','Read','None')
    try {
        $mutex=[Threading.Mutex]::new($false,"Global\HvQueue-$benchName"); $held=$false
        try {
            try { $held=$mutex.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held=$true; throw 'Abandoned A mutex: reconcile first.' }
            if (!$held) { throw 'Bench A already has an executor.' }
            & $Operation
        } finally { if ($held) { $mutex.ReleaseMutex() }; $mutex.Dispose() }
    } finally { $lease.Dispose() }
}

function Open-W04TrustedCode([string]$Path,[string]$Hash) {
    # Bootstrap before importing any sibling. The root and ancestors are local
    # ordinary directories; bytes are held read-only throughout the invocation.
    $f=[IO.File]::Open($Path,'Open','Read','Read')
    try {
        $sha=[Security.Cryptography.SHA256]::Create()
        try { $actual=[BitConverter]::ToString($sha.ComputeHash($f)).Replace('-','').ToLowerInvariant() } finally { $sha.Dispose() }
        if ($actual -cne $Hash) { throw "Campaign input digest mismatch: $Path" }
        $f.Position=0; return $f
    } catch { $f.Dispose(); throw }
}

if ($MyInvocation.InvocationName -eq '.') { return }
$ErrorActionPreference='Stop'; Set-StrictMode -Version Latest
$mode=$PSCmdlet.ParameterSetName; $wantActivation=$Activate.IsPresent; $digest=$PlanSha256
if ($mode -eq 'Review') {
    . (Join-Path $PSScriptRoot 'WindowsBootCampaign.ps1')
    . (Join-Path $PSScriptRoot 'W04InvestigationLedger.ps1')
    $p=Get-W04Plan ([IO.Path]::GetFullPath($ReviewPlan))
    [pscustomobject]@{Action='ReviewOnly';Version=$p.Version;Campaign=$p.Campaign;PlanSha256=$p.PlanSha256;ManifestSha256=$p.ManifestSha256;PolicySha256=$p.PolicySha256;Attempts=$p.MaxAttempts;Expires=$p.Expires;OwnerText=$p.OwnerText}
    return
}
if ($PSVersionTable.PSEdition -ne 'Desktop' -or ![Environment]::Is64BitProcess) { throw 'Use native 64-bit Windows PowerShell 5.1.' }
$pf=[Environment]::GetFolderPath('ProgramFiles'); $installBase=Join-Path $pf 'HvW04Investigations-A'
$campaignId=[IO.Path]::GetFileName($PSScriptRoot); $root=$PSScriptRoot
if ($campaignId -cnotmatch '\A[0-9a-f]{32}\z' -or [IO.Path]::GetDirectoryName($root) -cne $installBase -or
    $PSCommandPath -cne (Join-Path $root 'Invoke-W04Investigation.ps1')) {
    if ($mode -ne 'Status') { throw 'Use the fixed protected per-campaign installation.' }
    [pscustomobject]@{Action='NotInstalled';Base=$installBase}; return
}
if (!$digest) { throw 'Select the independently reviewed plan digest.' }
if ($mode -ne 'Status') {
    $identity=[Security.Principal.WindowsIdentity]::GetCurrent()
    if (!([Security.Principal.WindowsPrincipal]::new($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) -or
        $identity.Owner.Value -notin 'S-1-5-18','S-1-5-32-544' -or $Host.Name -ne 'ConsoleHost' -or ![Environment]::UserInteractive -or [Console]::IsInputRedirected) { throw 'Use the already elevated native foreground operator console.' }
}
$env:Path="$([Environment]::GetFolderPath('Windows'))\System32;$PSHOME"; $env:PSModulePath="$PSHOME\Modules;$pf\WindowsPowerShell\Modules"
$files=[Collections.Generic.List[IDisposable]]::new()
try {
    foreach ($dir in $installBase,$root) {
        if ([IO.File]::GetAttributes($dir) -band [IO.FileAttributes]::ReparsePoint) { throw 'Redirected investigation directory.' }
        $acl=Get-Acl -LiteralPath $dir
        if (!$acl.AreAccessRulesProtected -or $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin 'S-1-5-18','S-1-5-32-544') { throw 'Investigation installation must have a protected administrator-owned DACL.' }
        foreach ($ace in $acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])) {
            if ($ace.AccessControlType -eq 'Allow' -and $ace.IdentityReference.Value -notin 'S-1-5-18','S-1-5-32-544' -and ([long]$ace.FileSystemRights -band (-bnot [long][Security.AccessControl.FileSystemRights]'ReadAndExecute,Synchronize'))) { throw 'Untrusted writer to campaign installation.' }
        }
    }
    $planPath=Join-Path $root 'campaign.plan'; $planHandle=Open-W04TrustedCode $planPath $digest; $files.Add($planHandle)
    if ($planHandle.Length -gt 8192) { throw 'Oversized campaign plan.' }
    $pin=[regex]::Match([IO.File]::ReadAllText($planPath),'(?m)^manifest=([0-9a-f]{64})$'); if (!$pin.Success) { throw 'Missing manifest pin.' }
    $manifest=Join-Path $root 'code.manifest'; $mf=Open-W04TrustedCode $manifest $pin.Groups[1].Value; $files.Add($mf)
    if ($mf.Length -gt 1024) { throw 'Oversized manifest.' }
    $names=@('Invoke-W04Investigation.ps1','W04InvestigationLedger.ps1','W04InvestigationBench.ps1','Invoke-WindowsBootCampaign.ps1','WindowsBootCampaign.ps1','HvConsole.ps1')
    $lines=[IO.File]::ReadAllText($manifest).Split("`n"); if ($lines.Count -ne $names.Count+1 -or $lines[-1] -cne '') { throw 'Invalid manifest length.' }
    for ($i=0;$i -lt $names.Count;$i++) {
        if ($lines[$i] -cnotmatch ('\A([0-9a-f]{64})  '+[regex]::Escape($names[$i])+'\z')) { throw 'Wrong manifest script or order.' }
        $path=Join-Path $root $names[$i]; $files.Add((Open-W04TrustedCode $path $Matches[1]))
    }
    . (Join-Path $root 'WindowsBootCampaign.ps1')
    . (Join-Path $root 'Invoke-WindowsBootCampaign.ps1')
    . (Join-Path $root 'HvConsole.ps1')
    . (Join-Path $root 'W04InvestigationLedger.ps1')
    . (Join-Path $root 'W04InvestigationBench.ps1')
    foreach ($dir in $installBase,$root) { Assert-InstalledItem $dir -CampaignRoot }
    foreach ($leaf in $names+@('campaign.plan','code.manifest','media')) { Assert-WindowsCampaignProtection (Join-Path $root $leaf) $root }
    $c=Get-W04Plan $planPath; $c.Root=$root
    if ($c.PlanSha256 -cne $digest -or $c.Campaign -cne $campaignId -or $c.VmId -cne $benchId.ToString()) { throw 'Plan does not name this installation and bench.' }
    $ops='C:\Users\Loki\projects\hv-operations'; $lane='C:\Users\Loki\projects\hv-lane-a'; $vmStore=Join-Path $pf "HvLabMachine-$benchName"
    $laneBytes=[IO.MemoryStream]::new([Text.Encoding]::UTF8.GetBytes($lane.ToLowerInvariant()))
    try { $sessionRoot=Join-Path $pf ('HvLabSession-'+(Get-CampaignHash $laneBytes).Substring(0,20)) } finally { $laneBytes.Dispose() }
    $c.CheckVeto={param($ctx) Assert-W04SiteVeto $ctx}
    $c.CheckRowVeto={param($ctx,$row)
        Assert-BenchAbsent $lane @('build','runs',$row.Run)
        $ev=Join-Path $ops 'evidence'
        if ([IO.Directory]::GetFileSystemEntries($ev,[string]$row.Trial).Length) {
            Assert-WindowsCampaignNoStop (Join-Path $ev ([string]$row.Trial))
        }
    }
    $c.Handles=$files
    $cpu=@(Get-CimInstance -ClassName Win32_Processor); if (!$cpu.Count -or @($cpu | Where-Object Manufacturer -ne 'AuthenticAMD').Count) { throw 'Expected AMD bench host.' }
    $null=Invoke-W04Locked { Assert-W04SiteVeto $c; Open-W04Activation $c -Activate:$wantActivation }
    while ($true) {
        if ($mode -eq 'Status') { Invoke-W04Locked { Assert-W04Authority $c; Get-W04Decision $c }; return }
        $verifying=$mode -eq 'Verification'
        $result=Invoke-W04Locked { Invoke-W04InvestigationStep $c -VerifyOff:$verifying }
        if ($verifying -or $result.Action -cnotin 'Advanced','VerifyOff') { $result; return }
        if ($result.Action -ceq 'VerifyOff') {
            & "$PSHOME\powershell.exe" -NoLogo -NoProfile -File $PSCommandPath -VerifyOff -PlanSha256 $digest
            if ($LASTEXITCODE -ne 0) { throw 'Independent Off verification failed; retain all receipts.' }
        }
    }
} finally { foreach ($f in $files) { $f.Dispose() } }
