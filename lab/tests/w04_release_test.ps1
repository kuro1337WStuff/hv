#Requires -Version 5.1
# Host-only: load just the worker's filesystem guards, not its privileged entry point.
# No enrollment, public API call, Hyper-V command or protected/live file access.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$lab = Split-Path -Parent $PSScriptRoot
$tokens=$null; $errors=$null
$worker = [Management.Automation.Language.Parser]::ParseFile((Join-Path $lab 'Invoke-HvQueue.ps1'),[ref]$tokens,[ref]$errors)
if ($errors.Count) { throw 'Could not parse the worker.' }
foreach ($name in 'Assert-PlainPath','Initialize-SessionMedia') {
    $def = @($worker.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -ceq $name })
    if ($def.Count -ne 1) { throw "Missing worker guard $name." }; . ([scriptblock]::Create($def[0].Extent.Text))
}
Initialize-SessionMedia
. (Join-Path $lab 'HvW04Release.ps1')

function Denied([scriptblock]$Action, [string]$Message) {
    try { $null = & $Action } catch {
        if ($Message -ceq 'missing') {
            if ($_.Exception.GetBaseException() -isnot [IO.FileNotFoundException]) { throw }
        } elseif (!$_.Exception.Message.Contains($Message)) { throw }
        return
    }
    throw "Expected refusal: $Message"
}

$root = Join-Path ([IO.Path]::GetTempPath()) ('w04-release-'+[guid]::NewGuid().ToString('N'))
$ascii = [Text.Encoding]::ASCII
try {
    $r = @{Store=(Join-Path $root 'preservation'); SessionRoot=(Join-Path $root 'session'); Operations=(Join-Path $root 'operations'); Phase=-1; CheckpointId=$null; Pins=@{};
           WorkerHash=('1'*64); ModuleHash=('2'*64); VmId=[guid]'af1b9ae6-ff90-4d62-9aab-43cb3794bf97'; SavedId=[guid]'92c2c656-8364-4eb6-90ec-0170b3a16ae1'; BaselineId=[guid]$w04Child; Ids=@($w04Child)}
    $r.Package = Join-Path $r.Store '146-R2'; $r.Selector = Join-Path $r.SessionRoot '148-W04.approval'
    $r.Stage = Join-Path $r.SessionRoot ('1'*32); $r.Lane = Join-Path $root 'lane'
    $oldEvidence=Join-Path $r.Operations 'evidence\147'; $newEvidence=Join-Path $r.Operations 'evidence\148'
    $sourceRun='3a77382b28295313ba55d492d971ed8f'
    foreach ($p in $r.Package,$r.Stage,(Join-Path $r.Store 'requests\148'),$oldEvidence,$newEvidence,
            (Join-Path $r.Lane "build\runs\$sourceRun"),(Join-Path $r.SessionRoot "10a3a9840e9a43b4991220422a43f643\runs\$sourceRun")) { $null=[IO.Directory]::CreateDirectory($p) }
    $oldSender = [IO.Directory]::CreateDirectory((Join-Path $r.Lane "build\runs\$w04SpentRun")).FullName
    [IO.File]::WriteAllText((Join-Path $oldEvidence 'submission.json'),'spent',$ascii)
    [IO.File]::WriteAllText((Join-Path $r.SessionRoot '147-W04.approval'),'8000000000',$ascii)
    $id = 8000000123L
    Denied { Read-W04Selector $r.Selector } 'missing'
    foreach ($invalid in '7204015719','7244196859',"$id`n",('0'+$id)) {
        [IO.File]::WriteAllText($r.Selector,$invalid,$ascii); Denied { Read-W04Selector $r.Selector } 'Invalid W04 enrollment selector'
    }
    [IO.File]::WriteAllText($r.Selector,[string]$id,$ascii); $r.Enrolled = Read-W04Selector $r.Selector

    $identity = 'run=2f7673deb7ef55c7bdab6cb772c3272c reservation=7244196859 release=5db0c4fc0b377f8db40eddabe91e2f26d954bc36ea896ec511319f4fab7ba3f3 spent=f3b138183f45d03a0d1e016cd56cb12f1ea766a95289d4f9e280f908cf435dd2 child=21280e98-fbc9-476c-bf88-a1dee93f81cd baseline=98b777b31c2e291c026826c83bd4ce1c28e2d007266905d4d58f52dcb7501af7'
    $policyRelease = "148-W04 bench=A issue=224 $identity"
    $policy = [pscustomobject]@{milestone='windows-10-l2'; gates=@{W04='Windows kernel starts'}; benches=@{A=@{held=$false;release=$policyRelease};B=@{held=$true}};
        admissions=[pscustomobject]@{'224'=[pscustomobject]@{gate='W04';observation=$w04Observation}}}
    Assert-W04Policy $policy
    foreach ($wrong in "146-R2C Off $w04Off",$policyRelease.Replace($w04Baseline,('0'*64)),$policyRelease.Replace('7244196859','7204015719')) {
        $policy.benches.A.release=$wrong; Denied { Assert-W04Policy $policy } 'No exact bench A'
    }
    $policy.benches.A.release=$policyRelease
    $policy.benches.A.held = $true; Denied { Assert-W04Policy $policy } 'No exact bench A'; $policy.benches.A.held=$false
    $policy.admissions.'224'.observation = 'W04 PASS'; Denied { Assert-W04Policy $policy } 'No exact bench A'; $policy.admissions.'224'.observation=$w04Observation
    $policyPath = Join-Path $r.Operations 'windows_l2.json'; [IO.File]::WriteAllText($policyPath,($policy | ConvertTo-Json -Depth 6),$ascii)
    $r.PolicyHash=(Read-W04File $policyPath).Hash; $r.Pins.Add($policyPath,$r.PolicyHash)
    $body = Get-W04Commitment $r
    $now = [datetimeoffset]::Parse('2026-12-02T01:00:00Z'); $issuedText='2026-12-02T00:00:00Z'
    $comment = @{id=$id; user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';
        html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$id";body=$body;created_at=$issuedText;updated_at=$issuedText}
    $r.Issued = Get-W04GrantTime $comment $id $body $now
    if (!$body.Contains($identity) -or !$body.StartsWith('AUTHORIZE 148-W04:') -or !$body.Contains('retiring it before replacement; no second broker.')) { throw 'Missing fixed 148 grant scope.' }
    $oldGrant="AUTHORIZE 147-W04: bench=A issue=224 gate=W04 one checkpoint,mount,firmware,boot; retain root STOP generation=$w04StopTicks; no retry, reference, B or kernel PASS. run=$w04SpentRun reservation=7204015719 release=$w04Off worker=$($r.WorkerHash) module=$($r.ModuleHash) policy=$($r.PolicyHash)"
    foreach ($badBody in $oldGrant,$body.Replace('bench=A','bench=B'),$body.Replace('reservation=7244196859','reservation=1'),$body.Replace($r.WorkerHash,('3'*64)),
              ($body+[char]0x00ad),$body.Replace($w04Baseline,('0'*64)),$body.Replace($w04Spent,('0'*64)),$body.Replace($w04Child,'wrong-child'),
              $body.Replace($w04Off,('5'*64)),$body.Replace($r.PolicyHash,('6'*64)),$body.Replace($w04Run,'different-run'),
              $body.Replace($r.ModuleHash,('4'*64)),$body.Replace([string]$w04StopTicks,'0'),$body.Replace('one checkpoint,mount,firmware,boot','power off only')) {
        $comment.body = $badBody; Denied { Get-W04GrantTime $comment $id $body $now } 'No distinct, unedited'; $comment.body=$body
    }
    $comment.id=7244196859L; $comment.html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-7244196859"
    Denied { Get-W04GrantTime $comment 7244196859L $body $now } 'No distinct, unedited'
    $comment.id=$id; $comment.html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$id"
    $comment.author_association='MEMBER'; Denied { Get-W04GrantTime $comment $id $body $now } 'No distinct, unedited'; $comment.author_association='OWNER'
    $comment.updated_at='2026-12-02T00:01:00Z'; Denied { Get-W04GrantTime $comment $id $body $now } 'No distinct, unedited'; $comment.updated_at=$issuedText
    Denied { Get-W04GrantTime $comment $id $body $r.Issued.AddHours(24) } 'not current'
    Denied { Get-W04GrantTime $comment $id $body $r.Issued.AddTicks(-1) } 'not current'

    $off=@{vm=$r.VmId.ToString();checkpoint=$r.SavedId.ToString();ids=@(18..1 | ForEach-Object { '00000000-0000-0000-0000-{0:d12}' -f $_ })}
    $spent=@{phase='intent';trial=147;run=$w04SpentRun;reservation=7204015719L;release_sha256=$w04Off;stop_ticks=$w04StopTicks;vm=$off.vm;saved=$off.checkpoint;checkpoint=$null}
    Assert-W04SpentIntent $spent $off
    $spent.vm=[guid]::NewGuid().ToString(); Denied { Assert-W04SpentIntent $spent $off } 'does not anchor'; $spent.vm=$off.vm
    $spent.checkpoint=$w04Child; Denied { Assert-W04SpentIntent $spent $off } 'does not anchor'; $spent.checkpoint=$null
    $oldIntent=Join-Path $r.Store '147-W04.intent.json'; [IO.File]::WriteAllText($oldIntent,($spent|ConvertTo-Json -Compress),$ascii)
    $r.Pins[$oldIntent]=(Read-W04File $oldIntent).Hash
    Denied { Get-W04BaselineIds $off $off.ids[0] $off.ids[1] } '19-ID baseline digest'
    # Independent synthetic digest exercises canonical ordering and the terminal LF, without loading the private inventory.
    & {
        $w04Baseline='959e04f4f9c0e1ccb632b49323b20b1f419315680b595a5caa49180fde849717'
        $actual=Get-W04BaselineIds $off $off.ids[0] $off.ids[1]
        if ($actual.Count -ne 19 -or $actual[0] -cne $off.ids[-1] -or $actual[-1] -cne $w04Child) { throw 'Incorrect canonical inventory.' }
    }
    $off.ids[-1]=$w04Child; Denied { Get-W04BaselineIds $off $off.ids[0] $off.ids[1] } 'Incomplete W04 release inventory'

    $stop = Join-Path $r.Operations 'STOP'; $stamp = [datetime]::new($w04StopTicks,[DateTimeKind]::Utc)
    Denied { Assert-W04Freeze $stop } 'missing'
    [IO.File]::WriteAllBytes($stop,[byte[]]@()); [IO.File]::SetCreationTimeUtc($stop,$stamp); [IO.File]::SetLastWriteTimeUtc($stop,$stamp)
    Assert-W04Local $r
    [IO.File]::SetLastWriteTimeUtc($stop,$stamp.AddTicks(1)); Denied { Assert-W04Local $r } 'campaign STOP'; [IO.File]::SetLastWriteTimeUtc($stop,$stamp)
    [IO.File]::SetCreationTimeUtc($stop,$stamp.AddTicks(1)); Denied { Assert-W04Local $r } 'campaign STOP'; [IO.File]::SetCreationTimeUtc($stop,$stamp)
    [IO.File]::WriteAllText($stop,'x',$ascii); [IO.File]::SetLastWriteTimeUtc($stop,$stamp); Denied { Assert-W04Local $r } 'campaign STOP'
    [IO.File]::WriteAllBytes($stop,[byte[]]@()); [IO.File]::SetLastWriteTimeUtc($stop,$stamp); Assert-W04Local $r
    foreach ($veto in (Join-Path $r.SessionRoot '147-W04.REVOKED'),(Join-Path $r.Lane '148-W04.STOP'),(Join-Path $oldEvidence 'STOP'),
            (Join-Path $oldSender 'STOP'),(Join-Path $newEvidence 'submission.json'),(Join-Path $r.Store 'requests\148\REVOKED')) {
        [IO.File]::WriteAllText($veto,''); Denied { Assert-W04Local $r } 'blocked by existing'; [IO.File]::Delete($veto)
    }
    foreach ($phase in 'checkpoint','mount','firmware','boot','unknown') {
        $extra=Join-Path $r.Store "147-W04.$phase.json"; [IO.File]::WriteAllText($extra,'')
        Denied { Assert-W04Local $r } 'Unexpected protected 147 receipt'; [IO.File]::Delete($extra)
    }
    $oldPin=$r.Pins[$oldIntent]; $r.Pins[$oldIntent]=$w04Spent
    Denied { Assert-W04Local $r } 'decision inputs changed'; $r.Pins[$oldIntent]=$oldPin
    [IO.File]::AppendAllText($policyPath,' '); Denied { Assert-W04Local $r } 'decision inputs changed'
    [IO.File]::WriteAllText($policyPath,($policy | ConvertTo-Json -Depth 6),$ascii); Assert-W04Local $r
    [IO.File]::WriteAllText($r.Selector,[string]($id+1),$ascii); Denied { Assert-W04Local $r } 'enrollment changed'
    [IO.File]::Delete($r.Selector); Denied { Assert-W04Local $r } 'missing'
    [IO.File]::WriteAllText($r.Selector,[string]$id,$ascii); $r.Enrolled=Read-W04Selector $r.Selector; Assert-W04Local $r

    # A partial marker of any phase (including an empty file) consumes the fixed store.
    $partial = Join-Path $r.Store '148-W04.firmware.json'; [IO.File]::WriteAllText($partial,''); Denied { Assert-W04Unused $r } 'blocked by existing'; [IO.File]::Delete($partial)
    $other = $r.Clone(); Assert-W04Unused $r; Write-W04Receipt $r intent
    $intent = Join-Path $r.Store '148-W04.intent.json'; $digest=(Read-W04File $intent).Hash
    Assert-W04Local $r
    [IO.File]::WriteAllText($partial,''); Denied { Assert-W04Local $r } 'blocked by existing'; [IO.File]::Delete($partial)
    Denied { Assert-W04Unused $other } 'blocked by existing'; Denied { Write-W04Receipt $other intent } 'blocked by existing'
    Denied { Write-W04Receipt $r mount } 'out of order'; Denied { Write-W04Receipt $r checkpoint } 'No fresh'
    Denied { Write-W04Receipt $r checkpoint $r.BaselineId } 'No fresh'
    $checkpoint=[guid]::NewGuid(); Write-W04Receipt $r checkpoint $checkpoint
    # Even a stale process with a matching in-memory cursor cannot replace a published receipt.
    $other.Phase=0
    try { Write-W04Receipt $other checkpoint ([guid]::NewGuid()); throw 'Overwrote a published checkpoint.' }
    catch { if ($_.Exception.GetBaseException() -isnot [IO.IOException]) { throw } }
    foreach ($phase in 'mount','firmware','boot') { Write-W04Receipt $r $phase }
    $boot=(Read-W04File (Join-Path $r.Store '148-W04.boot.json') -Text).Text | ConvertFrom-Json
    if ($boot.trial -ne 148 -or $boot.run -cne $w04Run -or $boot.reservation -ne 7244196859L -or $boot.phase -cne 'boot' -or
        $boot.checkpoint -cne $checkpoint.ToString() -or $boot.approval_id -ne $id -or $boot.baseline -cne $w04Child -or
        $boot.spent_intent_sha256 -cne $w04Spent -or $boot.baseline_sha256 -cne $w04Baseline -or $boot.release_sha256 -cne $w04Off -or
        (Read-W04File $intent).Hash -cne $digest -or (Read-W04File $oldIntent).Hash -cne $oldPin) { throw 'Broken durable receipt binding.' }
    [IO.File]::AppendAllText($intent,' '); Denied { Assert-W04Local $r } 'decision inputs changed'
    'W04 148 host controls: scoped grant, authenticated prior lineage, vetoes and exclusive receipts.'
} finally {
    if ([IO.Directory]::Exists($root)) { [IO.Directory]::Delete($root,$true) }
}
