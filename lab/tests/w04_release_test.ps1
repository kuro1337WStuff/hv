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
           WorkerHash=('1'*64); ModuleHash=('2'*64); VmId=[guid]'af1b9ae6-ff90-4d62-9aab-43cb3794bf97'; SavedId=[guid]'92c2c656-8364-4eb6-90ec-0170b3a16ae1'; PriorId=[guid]$w04PriorChild; BaselineId=[guid]$w04Child; Ids=@($w04PriorChild,$w04Child)}
    $r.Package = Join-Path $r.Store '146-R2'; $r.Selector = Join-Path $r.SessionRoot '149-W04.approval'
    $r.Stage = Join-Path $r.SessionRoot ('1'*32); $r.Lane = Join-Path $root 'lane'
    $olderEvidence=Join-Path $r.Operations 'evidence\147'; $oldEvidence=Join-Path $r.Operations 'evidence\148'; $newEvidence=Join-Path $r.Operations 'evidence\149'
    $sourceRun='3a77382b28295313ba55d492d971ed8f'
    $olderSender=Join-Path $r.Lane "build\runs\$w04PriorRun"; $sender=Join-Path $r.Lane "build\runs\$w04Run"
    $retiredRuns=Join-Path $r.SessionRoot (('2'*32)+'\runs'); $oldReceiver=Join-Path $retiredRuns $w04SpentRun
    $olderReceiver=Join-Path $retiredRuns $w04PriorRun; $candidate=Join-Path $r.Operations 'candidates\224-d4f15d71d3866648'
    $sourceSender=Join-Path $r.Lane "build\runs\$sourceRun"; $sourceReceiver=Join-Path $r.SessionRoot "10a3a9840e9a43b4991220422a43f643\runs\$sourceRun"
    $receiver=Join-Path $r.Stage "runs\$w04Run"
    foreach ($p in $r.Package,$r.Stage,(Join-Path $r.Store 'requests\146'),(Join-Path $r.Store 'requests\147'),(Join-Path $r.Store 'requests\148'),(Join-Path $r.Store 'requests\149'),
            $olderEvidence,$oldEvidence,$newEvidence,$olderSender,$sender,$olderReceiver,$oldReceiver,$receiver,$sourceSender,$sourceReceiver,$candidate) { $null=[IO.Directory]::CreateDirectory($p) }
    $oldSender = [IO.Directory]::CreateDirectory((Join-Path $r.Lane "build\runs\$w04SpentRun")).FullName
    [IO.File]::WriteAllText((Join-Path $olderEvidence 'submission.json'),'spent',$ascii)
    [IO.File]::WriteAllText((Join-Path $oldEvidence 'submission.json'),'spent',$ascii)
    [IO.File]::WriteAllText((Join-Path $r.SessionRoot '147-W04.approval'),'8000000000',$ascii)
    [IO.File]::WriteAllText((Join-Path $r.SessionRoot '148-W04.approval'),'8000000001',$ascii)
    $id = 8000000123L
    Denied { Read-W04Selector $r.Selector } 'missing'
    foreach ($invalid in '7204015719','7204015720','7244196859','7244196860','7284387194',"$id`n",('0'+$id)) {
        [IO.File]::WriteAllText($r.Selector,$invalid,$ascii); Denied { Read-W04Selector $r.Selector } 'Invalid W04 enrollment selector'
    }
    [IO.File]::WriteAllText($r.Selector,[string]$id,$ascii); $r.Enrolled = Read-W04Selector $r.Selector

    $descriptorPath=Join-Path $r.SessionRoot 'session.json'; $stageName=[IO.Path]::GetFileName($r.Stage)
    $fields=@{stage=$stageName;runOnce=$w04Run;pid=42;port=50123;handoffSerial=0;token=('a'*32)}
    $descriptor=$fields | ConvertTo-Json -Compress
    Denied { Get-W04DescriptorPin $descriptorPath $r.Stage } 'missing'
    foreach ($invalid in '{}','{broken','null',('['+$descriptor+']'),('{"stage":"'+$stageName+'"}'),('{"runOnce":"'+$w04Run+'"}'),
            ((@{stage=$stageName;runOnce=$w04Run})|ConvertTo-Json -Compress),$descriptor.Replace('}',',"pid":42}'),$descriptor.Replace('"token"','"port"'),
            $descriptor.Replace($stageName,$r.Stage.Replace('\','\\')),$descriptor.Replace($stageName,('2'*32)),
            $descriptor.Replace($w04Run,$w04SpentRun),$descriptor.Replace($w04Run,$w04Run.ToUpperInvariant()),$descriptor.Replace('runOnce','RunOnce')) {
        [IO.File]::WriteAllText($descriptorPath,$invalid,$ascii); Denied { Get-W04DescriptorPin $descriptorPath $r.Stage } 'Invalid W04 session binding'
    }
    foreach ($case in @('pid',0),@('pid',4294967296L),@('pid','42'),@('port',65536),@('port',$true),@('port',0),
                      @('token','unknown'),@('token',1),@('token',('A'*32)),@('handoffSerial',1),@('handoffSerial',$false),@('handoffSerial','0')) {
        $altered=$fields.Clone(); $altered[$case[0]]=$case[1]
        [IO.File]::WriteAllText($descriptorPath,($altered|ConvertTo-Json -Compress),$ascii); Denied { Get-W04DescriptorPin $descriptorPath $r.Stage } 'Invalid W04 session binding'
    }
    [IO.File]::WriteAllText($descriptorPath,$descriptor,$ascii)
    $r.Pins.Add($descriptorPath,(Get-W04DescriptorPin $descriptorPath $r.Stage))

    $lease=Join-Path $r.Stage 'ready.lease'; $pending=Join-Path $r.Stage 'session.pending'
    Denied { Assert-W04LeaseWriter $r.Stage } 'W04 live lease inaccessible'
    [IO.File]::WriteAllBytes($lease,[byte[]]@()); Denied { Assert-W04LeaseWriter $r.Stage } 'No live W04 stage writer'
    $reader=[IO.File]::Open($lease,'Open','Read','Read')
    try { Denied { Assert-W04LeaseWriter $r.Stage } 'No live W04 stage writer' } finally { $reader.Dispose() }
    $reader=[IO.File]::Open($lease,'Open','Read','None')
    try { Denied { Assert-W04LeaseWriter $r.Stage } 'W04 live lease inaccessible' } finally { $reader.Dispose() }
    $writer=[IO.File]::Open($lease,'Open','Write','Read')
    try {
        Assert-W04LeaseWriter $r.Stage
        [IO.File]::WriteAllText($pending,''); Denied { Assert-W04LeaseWriter $r.Stage } 'blocked by existing'; [IO.File]::Delete($pending)
        $writer.WriteByte(1); $writer.Flush()
        # The worker's native reader rejects a nonempty lease before returning a handle.
        Denied { [HvSessionImage]::Lease($lease) } 'Session readiness lease must be empty'
        Denied { Assert-W04LeaseWriter $r.Stage } 'W04 live lease inaccessible'
        $writer.SetLength(0); $writer.Flush(); Assert-W04LeaseWriter $r.Stage
    } finally { $writer.Dispose() }
    Denied { Assert-W04LeaseWriter $r.Stage } 'No live W04 stage writer'

    $identity = 'run=e7e42cda4d7a4a81b2b1e765c8c5f1b0 reservation=7284387194 release=5db0c4fc0b377f8db40eddabe91e2f26d954bc36ea896ec511319f4fab7ba3f3 spent=c70ef09728c8a6611d66ea316db053eb34b02e7d721ba8ea693950f3a2872157 child=60fa598d-3424-4bb3-b9ee-1c96d3cab1a5 baseline=a516ac3b5dfaf89848ae793673d0d9b442388558851c69ffd8c48a68198bf04e'
    $oldIdentity = "run=$w04SpentRun reservation=7244196859 release=$w04Off spent=$w04PriorSpent child=$w04PriorChild baseline=$w04PriorBaseline"
    $policyRelease = "149-W04 bench=A issue=224 $identity"
    $policy = [pscustomobject]@{milestone='windows-10-l2'; gates=@{W04='Windows kernel starts'}; benches=@{A=@{held=$false;release=$policyRelease};B=@{held=$true}};
        admissions=[pscustomobject]@{'224'=[pscustomobject]@{gate='W04';observation=$w04Observation}}}
    Assert-W04Policy $policy
    foreach ($wrong in "146-R2C Off $w04Off","148-W04 bench=A issue=224 $oldIdentity",$policyRelease.Replace($w04Baseline,('0'*64)),$policyRelease.Replace('7284387194','7244196859')) {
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
    $expectedBody="AUTHORIZE 149-W04: bench=A issue=224 gate=W04 one A-only cutover from the verified idle 148 stage to the reviewed single-use worker/module, retiring it before replacement; no second broker. Then one checkpoint,mount,firmware,boot; retain root STOP generation=639312592452835964; no retry, reference, B or kernel PASS. $identity worker=$($r.WorkerHash) module=$($r.ModuleHash) policy=$($r.PolicyHash)"
    if (![string]::Equals($body,$expectedBody,[StringComparison]::Ordinal)) { throw 'Wrong complete 149 grant scope.' }
    $oldGrant="AUTHORIZE 148-W04: bench=A issue=224 gate=W04 one A-only cutover from the verified idle 147 stage to the reviewed worker/module, retiring it before replacement; no second broker. Then one checkpoint,mount,firmware,boot; retain root STOP generation=$w04StopTicks; no retry, reference, B or kernel PASS. $oldIdentity worker=$($r.WorkerHash) module=$($r.ModuleHash) policy=$($r.PolicyHash)"
    foreach ($badBody in $oldGrant,$body.Replace('single-use worker','worker'),$body.Replace('bench=A','bench=B'),$body.Replace('reservation=7284387194','reservation=1'),$body.Replace($r.WorkerHash,('3'*64)),
              ($body+[char]0x00ad),$body.Replace($w04Baseline,('0'*64)),$body.Replace($w04Spent,('0'*64)),$body.Replace($w04Child,'wrong-child'),
              $body.Replace($w04Off,('5'*64)),$body.Replace($r.PolicyHash,('6'*64)),$body.Replace($w04Run,'different-run'),
              $body.Replace($r.ModuleHash,('4'*64)),$body.Replace([string]$w04StopTicks,'0'),$body.Replace('one checkpoint,mount,firmware,boot','power off only')) {
        $comment.body = $badBody; Denied { Get-W04GrantTime $comment $id $body $now } 'No distinct, unedited'; $comment.body=$body
    }
    foreach ($spentId in 7204015720L,7244196859L,7244196860L,7284387194L) {
        $comment.id=$spentId; $comment.html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$spentId"
        Denied { Get-W04GrantTime $comment $spentId $body $now } 'No distinct, unedited'
    }
    $comment.id=$id; $comment.html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$id"
    $comment.author_association='MEMBER'; Denied { Get-W04GrantTime $comment $id $body $now } 'No distinct, unedited'; $comment.author_association='OWNER'
    $comment.updated_at='2026-12-02T00:01:00Z'; Denied { Get-W04GrantTime $comment $id $body $now } 'No distinct, unedited'; $comment.updated_at=$issuedText
    Denied { Get-W04GrantTime $comment $id $body $r.Issued.AddHours(24) } 'not current'
    Denied { Get-W04GrantTime $comment $id $body $r.Issued.AddTicks(-1) } 'not current'

    $off=@{vm=$r.VmId.ToString();checkpoint=$r.SavedId.ToString();ids=@(18..1 | ForEach-Object { '00000000-0000-0000-0000-{0:d12}' -f $_ })}
    $older=@{phase='intent';trial=147;run=$w04PriorRun;reservation=7204015719L;approval_id=7204015720L;release_sha256=$w04Off;stop_ticks=$w04StopTicks;vm=$off.vm;saved=$off.checkpoint;checkpoint=$null}
    $spent=@{phase='intent';trial=148;run=$w04SpentRun;reservation=7244196859L;approval_id=7244196860L;release_sha256=$w04Off;stop_ticks=$w04StopTicks;vm=$off.vm;saved=$off.checkpoint;checkpoint=$null;
             spent_intent_sha256=$w04PriorSpent;baseline_sha256=$w04PriorBaseline;baseline=$w04PriorChild}
    $olderIntent=Join-Path $r.Store '147-W04.intent.json'; $oldIntent=Join-Path $r.Store '148-W04.intent.json'
    foreach ($record in $older,$spent) {
        $trial=$record.trial
        Assert-W04SpentIntent $record $off $trial
        $wrong=@{trial=149;phase='boot';run=$w04Run;reservation=$w04Reservation;approval_id=$record.reservation;release_sha256=$w04Spent;stop_ticks=1L;vm=$off.checkpoint;saved=$w04Child;checkpoint=$w04Child}
        foreach ($key in $wrong.Keys) {
            $altered=$record.Clone(); $altered[$key]=$wrong[$key]; Denied { Assert-W04SpentIntent $altered $off $trial } 'does not anchor'
        }
        $path=Join-Path $r.Store "$trial-W04.intent.json"; [IO.File]::WriteAllText($path,($record|ConvertTo-Json -Compress),$ascii)
        $r.Pins[$path]=(Read-W04File $path).Hash
    }
    foreach ($key in 'spent_intent_sha256','baseline_sha256','baseline') {
        $altered=$spent.Clone(); $altered[$key]='wrong'; Denied { Assert-W04SpentIntent $altered $off 148 } 'does not bind the 147 predecessor'
    }
    Denied { Get-W04BaselineIds $off $off.ids[0] $off.ids[1] } '20-ID baseline digest'
    # Independent synthetic digest exercises canonical ordering and the terminal LF, without loading the private inventory.
    & {
        $w04Baseline='3a3c7c7418bf82c7bb5757f8a807a7579eab8431691717087fefa642049f0a11'
        $actual=Get-W04BaselineIds $off $off.ids[0] $off.ids[1]
        if ($actual.Count -ne 20 -or $actual[0] -cne $off.ids[-1] -or $actual[-2] -cne $w04PriorChild -or $actual[-1] -cne $w04Child) { throw 'Incorrect canonical inventory.' }
    }
    foreach ($duplicate in $w04PriorChild,$w04Child) {
        $off.ids[-1]=$duplicate; Denied { Get-W04BaselineIds $off $off.ids[0] $off.ids[1] } 'Incomplete W04 release inventory'
    }

    $stop = Join-Path $r.Operations 'STOP'; $stamp = [datetime]::new($w04StopTicks,[DateTimeKind]::Utc)
    Denied { Assert-W04Freeze $stop } 'missing'
    [IO.File]::WriteAllBytes($stop,[byte[]]@()); [IO.File]::SetCreationTimeUtc($stop,$stamp); [IO.File]::SetLastWriteTimeUtc($stop,$stamp)
    Assert-W04Local $r
    [IO.File]::SetLastWriteTimeUtc($stop,$stamp.AddTicks(1)); Denied { Assert-W04Local $r } 'campaign STOP'; [IO.File]::SetLastWriteTimeUtc($stop,$stamp)
    [IO.File]::SetCreationTimeUtc($stop,$stamp.AddTicks(1)); Denied { Assert-W04Local $r } 'campaign STOP'; [IO.File]::SetCreationTimeUtc($stop,$stamp)
    [IO.File]::WriteAllText($stop,'x',$ascii); [IO.File]::SetLastWriteTimeUtc($stop,$stamp); Denied { Assert-W04Local $r } 'campaign STOP'
    [IO.File]::WriteAllBytes($stop,[byte[]]@()); [IO.File]::SetLastWriteTimeUtc($stop,$stamp); Assert-W04Local $r
    foreach ($veto in (Join-Path $r.SessionRoot '147-W04.REVOKED'),(Join-Path $r.Lane '148-W04.STOP'),(Join-Path $r.Store '149-W04.REVOKED'),
            (Join-Path $olderEvidence 'STOP'),(Join-Path $oldEvidence 'STOP'),(Join-Path $newEvidence 'STOP'),(Join-Path $olderSender 'STOP'),
            (Join-Path $oldSender 'REVOKED'),(Join-Path $sender 'STOP'),(Join-Path $oldReceiver 'STOP'),(Join-Path $receiver 'REVOKED'),
            (Join-Path $candidate 'STOP'),(Join-Path $candidate 'REVOKED'),(Join-Path $r.Package '146-R2.STOP'),(Join-Path $r.Package '146-R2.REVOKED'),
            (Join-Path $r.SessionRoot 'live146-R1.REVOKED'),(Join-Path $r.SessionRoot 'live146-R2.REVOKED'),
            (Join-Path $sourceSender '149-W04.REVOKED'),(Join-Path $sourceReceiver 'W04.STOP'),
            (Join-Path $olderReceiver '147-W04.REVOKED'),(Join-Path $oldReceiver '148-W04.STOP'),
            (Join-Path $olderSender '149-W04.STOP'),(Join-Path $oldSender '147-W04.REVOKED'),
            (Join-Path $r.Store 'requests\STOP'),(Join-Path $r.Store 'requests\146\148-W04.REVOKED'),(Join-Path $r.Store 'requests\147\149-W04.STOP'),
            (Join-Path $newEvidence 'submission.json'),(Join-Path $r.Store 'requests\148\REVOKED'),(Join-Path $r.Store 'requests\149\STOP')) {
        [IO.File]::WriteAllText($veto,''); Denied { Assert-W04Local $r } 'blocked by existing'; [IO.File]::Delete($veto)
    }
    $replay=Join-Path $retiredRuns $w04Run; $null=[IO.Directory]::CreateDirectory($replay)
    Denied { Assert-W04Local $r } 'blocked by existing'; [IO.Directory]::Delete($replay)
    foreach ($trial in '147','148') {
        foreach ($phase in 'checkpoint','mount','firmware','boot','unknown') {
            $extra=Join-Path $r.Store "$trial-W04.$phase.json"; [IO.File]::WriteAllText($extra,'')
            Denied { Assert-W04Local $r } "Unexpected protected $trial receipt"; [IO.File]::Delete($extra)
        }
    }
    $olderPin=$r.Pins[$olderIntent]; $oldPin=$r.Pins[$oldIntent]
    foreach ($path in $olderIntent,$oldIntent,$descriptorPath) {
        $bytes=[IO.File]::ReadAllBytes($path); [IO.File]::Delete($path); Denied { Assert-W04Local $r } 'missing'
        [IO.File]::WriteAllText($path,'{}',$ascii); Denied { Assert-W04Local $r } 'decision inputs changed'; [IO.File]::WriteAllBytes($path,$bytes)
    }
    [IO.File]::AppendAllText($policyPath,' '); Denied { Assert-W04Local $r } 'decision inputs changed'
    [IO.File]::WriteAllText($policyPath,($policy | ConvertTo-Json -Depth 6),$ascii); Assert-W04Local $r
    [IO.File]::WriteAllText($r.Selector,[string]($id+1),$ascii); Denied { Assert-W04Local $r } 'enrollment changed'
    [IO.File]::Delete($r.Selector); Denied { Assert-W04Local $r } 'missing'
    [IO.File]::WriteAllText($r.Selector,[string]$id,$ascii); $r.Enrolled=Read-W04Selector $r.Selector; Assert-W04Local $r

    # A partial marker of any phase (including an empty file) consumes the fixed store.
    foreach ($phase in 'intent','checkpoint','mount','firmware','boot','unknown') {
        $partial = Join-Path $r.Store "149-W04.$phase.json"; [IO.File]::WriteAllText($partial,'')
        Denied { Assert-W04Unused $r } 'blocked by existing'; [IO.File]::Delete($partial)
    }
    $other = $r.Clone(); Assert-W04Unused $r; Write-W04Receipt $r intent
    $intent = Join-Path $r.Store '149-W04.intent.json'; $digest=(Read-W04File $intent).Hash
    Assert-W04Local $r
    $partial=Join-Path $r.Store '149-W04.firmware.json'; [IO.File]::WriteAllText($partial,''); Denied { Assert-W04Local $r } 'blocked by existing'; [IO.File]::Delete($partial)
    Denied { Assert-W04Unused $other } 'blocked by existing'; Denied { Write-W04Receipt $other intent } 'blocked by existing'
    Denied { Write-W04Receipt $r mount } 'out of order'; Denied { Write-W04Receipt $r checkpoint } 'No fresh'
    Denied { Write-W04Receipt $r checkpoint $r.BaselineId } 'No fresh'
    Denied { Write-W04Receipt $r checkpoint $r.PriorId } 'No fresh'
    $checkpoint=[guid]::NewGuid(); Write-W04Receipt $r checkpoint $checkpoint
    # Even a stale process with a matching in-memory cursor cannot replace a published receipt.
    $other.Phase=0
    try { Write-W04Receipt $other checkpoint ([guid]::NewGuid()); throw 'Overwrote a published checkpoint.' }
    catch { if ($_.Exception.GetBaseException() -isnot [IO.IOException]) { throw } }
    foreach ($phase in 'mount','firmware','boot') { Write-W04Receipt $r $phase }
    $boot=(Read-W04File (Join-Path $r.Store '149-W04.boot.json') -Text).Text | ConvertFrom-Json
    if ($boot.trial -ne 149 -or $boot.run -cne $w04Run -or $boot.reservation -ne 7284387194L -or $boot.phase -cne 'boot' -or
        $boot.checkpoint -cne $checkpoint.ToString() -or $boot.approval_id -ne $id -or $boot.baseline -cne $w04Child -or
        $boot.spent_intent_sha256 -cne $w04Spent -or $boot.baseline_sha256 -cne $w04Baseline -or $boot.release_sha256 -cne $w04Off -or
        $boot.prior -cne $w04PriorChild -or $boot.prior_intent_sha256 -cne $w04PriorSpent -or (Read-W04File $olderIntent).Hash -cne $olderPin -or
        (Read-W04File $intent).Hash -cne $digest -or (Read-W04File $oldIntent).Hash -cne $oldPin) { throw 'Broken durable receipt binding.' }
    [IO.File]::AppendAllText($intent,' '); Denied { Assert-W04Local $r } 'decision inputs changed'
    'W04 149 host controls: single-use grant, both historical intents, vetoes and exclusive receipts.'
} finally {
    if ([IO.Directory]::Exists($root)) { [IO.Directory]::Delete($root,$true) }
}
