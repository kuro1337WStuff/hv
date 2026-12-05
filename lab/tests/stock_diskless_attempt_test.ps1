#Requires -Version 5.1
# Real create-new receipts and PNG encoder; all VM/console sources below are local authored fixtures.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$lab = [IO.Directory]::GetParent($PSScriptRoot).FullName
. ([IO.Path]::Combine($lab,'StockDisklessAttempt.ps1'))
. ([IO.Path]::Combine($lab,'HvConsole.ps1'))
$box = [IO.Directory]::CreateDirectory([IO.Path]::Combine([IO.Path]::GetTempPath(),[guid]::NewGuid().ToString('N'))).FullName
$plan = [pscustomobject]@{RunId='e3d1a47b2c9e4e05b7f8e11813e2a5cf';VmId=[guid]'67525141-5eb2-4cd1-9b0d-ac6c3f3aedf7';ExpiresUtc=[DateTimeOffset]::UtcNow.AddHours(1);SourceCommit='a'*40;RunnerSha256='b'*64;IsoSha256='1'*64;EfiSha256='2'*64;CodeSha256='3'*64;VarsSha256='4'*64}
$checkpoint=[guid]'25437ddf-6043-463e-af21-f95493921c96'
$digest='5'*64
function Assert-Result($Value,[string]$Message) { if (!$Value) { throw $Message } }
function Assert-StockHostCapacity([string]$Store) { if ($Store -cne $box) { throw 'Unexpected capacity target.' } }
function Begin-Case([string]$Name) {
    $script:mode=$Name; $script:root=[IO.Path]::Combine($box,$Name); $script:records=[IO.Directory]::CreateDirectory([IO.Path]::Combine($root,'evidence')).FullName
    $script:iso=[IO.Path]::Combine($root,'test-only.iso'); $script:state='Off'; $script:parent=[guid]::Empty; $script:mounted=''; $script:dvdId='original'
    $script:ops=[Collections.Generic.List[string]]::new(); $script:queries=0
    $script:vm=[pscustomobject]@{Id=$plan.VmId;State='Off'}; $script:dvd=[pscustomobject]@{Id='original'}
}
function Get-StockDisklessMachine([guid]$VmId,[string]$Store,[string]$DvdPath,[guid]$CheckpointId,[string]$State) {
    if ($VmId -ne $plan.VmId -or $Store -cne $box -or $DvdPath -cne $script:mounted -or $CheckpointId -ne $script:parent -or $State -cne $script:state) { throw 'Authored machine drift.' }
    $script:dvd.Id=$script:dvdId; [pscustomobject]@{VM=$script:vm;DVD=$script:dvd}
}
function Read-Host([string]$Prompt) {
    if ($Prompt.StartsWith('Type ')) {
        if ($mode -eq 'cancel') { return 'NO' }; if ($mode -eq 'changed-drive') { $script:dvdId='replacement' }
        if ($mode -eq 'contender') { [IO.File]::WriteAllText([IO.Path]::Combine($records,'01-intent.json'),'prior intent') }
        return $plan.RunId
    }
    return 'CAPTURE'
}
function Checkpoint-VM { [CmdletBinding(SupportsShouldProcess)]param($VM,$SnapshotName,[switch]$Passthru)
    Assert-Result ([object]::ReferenceEquals($VM,$script:vm) -and $PassThru -and [IO.File]::Exists([IO.Path]::Combine($records,'01-intent.json'))) 'No intent or wrong checkpoint target.'
    $ops.Add('checkpoint'); $script:parent=$checkpoint; [pscustomobject]@{Name=$SnapshotName;Id=$checkpoint}
}
function Get-VMSnapshot { [CmdletBinding()]param($VM)
    Assert-Result ([object]::ReferenceEquals($VM,$script:vm)) 'Wrong snapshot source.'; $script:queries++
    if ($mode -eq 'deferred-list' -and $queries -eq 1) { return }
    $id = if ($mode -eq 'foreign-snapshot') { $plan.VmId } else { $script:parent }; [pscustomobject]@{Id=$id}
}
function Set-VMDvdDrive { [CmdletBinding()]param($VMDvdDrive,$Path)
    Assert-Result ([object]::ReferenceEquals($VMDvdDrive,$script:dvd) -and $Path -ceq $iso) 'Wrong DVD target.'
    $ops.Add('mount'); $script:mounted=$Path
    if ($mode -eq 'uncertain-mount') { throw 'Authored failure after mount.' }
    if ($mode -eq 'veto-before-start') { [IO.File]::WriteAllText([IO.Path]::Combine($root,'STOP'),'stop') }
}
function Start-VM { [CmdletBinding()]param($VM)
    Assert-Result ([object]::ReferenceEquals($VM,$script:vm)) 'Wrong start target.'; $ops.Add('start')
    if ($mode -ne 'off-before-capture') { $script:state='Running'; $script:vm.State='Running' }
}
function Get-VM { [CmdletBinding()]param([guid]$Id)
    Assert-Result ($Id -eq $plan.VmId) 'Wrong observation target.'; $script:vm
}
function Get-HvConsoleFrame([guid]$VmId,[switch]$AllowPending) {
    Assert-Result ($VmId -eq $plan.VmId) 'Wrong console source.'; $ops.Add('capture')
    if ($mode -eq 'async-frame' -and $AllowPending) { return }
    if ($mode -eq 'foreign-frame') { $VmId=$checkpoint }
    [pscustomobject]@{VmId=$VmId;CapturedUtc=[datetime]::UtcNow;Width=1024;Height=768;ImageData=[byte[]]::new(1024*768*2)}
}
function Invoke-Case { Invoke-StockDisklessAttempt $plan $digest $root $box $iso }
function Assert-Blocked { $caught=$false; try { $null=Invoke-Case } catch { $caught=$true }; Assert-Result $caught "Did not block: $mode" }
try {
    foreach ($case in 'cancel','changed-drive','contender','veto-before-start','uncertain-mount','foreign-snapshot','foreign-frame') {
        Begin-Case $case; Assert-Blocked
        $expected = switch ($case) { 'foreign-snapshot' { 'checkpoint' } 'veto-before-start' { 'checkpoint,mount' } 'uncertain-mount' { 'checkpoint,mount' } 'foreign-frame' { 'checkpoint,mount,start,capture' } default { '' } }
        Assert-Result (($ops -join ',') -ceq $expected) "Unexpected external effects for $case."
        if ($case -eq 'contender') { Assert-Result ([IO.File]::ReadAllText([IO.Path]::Combine($records,'01-intent.json')) -ceq 'prior intent') 'Overwrote existing intent.' }
        if ($case -eq 'foreign-frame') { Assert-Result (![IO.File]::Exists([IO.Path]::Combine($records,'05-console.png'))) 'Kept foreign screen.' }
        if ($case -eq 'uncertain-mount') {
            Assert-Result ([IO.File]::Exists([IO.Path]::Combine($records,'stopped.json')) -and ![IO.File]::Exists([IO.Path]::Combine($records,'03-dvd.json'))) 'Invented or lost a partial result.'
            $script:parent=[guid]::Empty; $script:mounted=''; Assert-Blocked
            Assert-Result (($ops -join ',') -ceq 'checkpoint,mount') 'Replayed a spent attempt.'
        }
    }
    Begin-Case 'off-before-capture'; $null=Invoke-Case
    Assert-Result ([IO.File]::Exists([IO.Path]::Combine($records,'05-off.json')) -and ($ops -join ',') -ceq 'checkpoint,mount,start') 'Off was reported as a guest observation.'
    Begin-Case 'async-frame'; $null=Invoke-Case
    Assert-Result ([IO.File]::Exists([IO.Path]::Combine($records,'05-frame-pending.json')) -and [IO.File]::Exists([IO.Path]::Combine($records,'06-capture.json')) -and ($ops -join ',') -ceq 'checkpoint,mount,start,capture,capture') 'Pending frame inferred success or repeated a boot.'
    Begin-Case 'deferred-list'; $null=Invoke-Case
    $meta=ConvertFrom-Json ([IO.File]::ReadAllText([IO.Path]::Combine($records,'06-capture.json'))); $png=[IO.Path]::Combine($records,'05-console.png')
    Assert-Result (($ops -join ',') -ceq 'checkpoint,mount,start,capture' -and $queries -eq 2 -and $meta.guestVerdict -ceq 'requires independent review' -and $meta.sha256 -ieq (Get-FileHash $png).Hash) 'Capture, disposition or checkpoint visibility mismatch.'
    'PASS: attended trial custody, spent intents, partial effects, STOP, checkpoint visibility and source-bound capture (authored machine; no Hyper-V).'
} finally { [IO.Directory]::Delete($box,$true) }
