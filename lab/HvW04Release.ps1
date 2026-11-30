#Requires -Version 5.1
# Loaded only by the staged worker. Its Assert-PlainPath and HvSessionImage.OpenRead
# reject aliases/reparse points; the latter checks the single-link file on the open handle.
$w04Run = 'e7e42cda4d7a4a81b2b1e765c8c5f1b0'
$w04Reservation = 7284387194L
$w04PriorRun = '1f0eceeb4492541ab6a0b8bc6b49bd17'
$w04PriorSpent = 'f3b138183f45d03a0d1e016cd56cb12f1ea766a95289d4f9e280f908cf435dd2'
$w04PriorChild = '21280e98-fbc9-476c-bf88-a1dee93f81cd'
$w04PriorBaseline = '98b777b31c2e291c026826c83bd4ce1c28e2d007266905d4d58f52dcb7501af7'
$w04SpentRun = '2f7673deb7ef55c7bdab6cb772c3272c'
$w04Spent = 'c70ef09728c8a6611d66ea316db053eb34b02e7d721ba8ea693950f3a2872157'
$w04Child = '60fa598d-3424-4bb3-b9ee-1c96d3cab1a5'
$w04Baseline = 'a516ac3b5dfaf89848ae793673d0d9b442388558851c69ffd8c48a68198bf04e'
$w04Off = '5db0c4fc0b377f8db40eddabe91e2f26d954bc36ea896ec511319f4fab7ba3f3'
$w04Identity = "run=$w04Run reservation=$w04Reservation release=$w04Off spent=$w04Spent child=$w04Child baseline=$w04Baseline"
$w04StopTicks = 639312592452835964L
$w04Observation = 'Witness same-invocation HandleProtocol return to RVA 0x31245 with restored RSP and full 64-bit EFI_STATUS, or record the first bounded stop and what was not witnessed; not a W04 kernel PASS.'
$w04Phases = 'intent','checkpoint','mount','firmware','boot'
$w04ScopedVetoes = 'REVOKED','W04.STOP','W04.REVOKED','147-W04.STOP','147-W04.REVOKED','148-W04.STOP','148-W04.REVOKED','149-W04.STOP','149-W04.REVOKED'
$w04Vetoes = @('STOP') + $w04ScopedVetoes

function Assert-W04Protection([string]$Path, [string]$Root) {
    Assert-PlainPath $Path
    if ($Path -ine $Root -and !$Path.StartsWith($Root+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Outside protected W04 tree.' }
    $trusted = 'S-1-5-18','S-1-5-32-544'
    $readOnly = [int][Security.AccessControl.FileSystemRights]'ReadAndExecute,Synchronize'
    for ($p = $Path; ; $p = [IO.Path]::GetDirectoryName($p)) {
        $acl = Get-Acl -LiteralPath $p -ErrorAction Stop
        $owner = $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value
        $rules = @($acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier]))
        $ownerRestricted = $false
        $fileInherits = $false
        if (!$rules.Count) { throw 'Missing protected W04 ACL.' }
        foreach ($rule in $rules) {
            $sid = $rule.IdentityReference.Value
            if ($rule.AccessControlType -ne 'Allow' -or ($sid -notin $trusted -and (([int]$rule.FileSystemRights) -band (-bnot $readOnly)))) { throw 'Writable or unexpected W04 ACL.' }
            if ($sid -eq 'S-1-3-4' -and !($rule.PropagationFlags -band [Security.AccessControl.PropagationFlags]::InheritOnly)) { $ownerRestricted = $true }
            if ($sid -in $trusted -and ($rule.InheritanceFlags -band [Security.AccessControl.InheritanceFlags]::ObjectInherit)) { $fileInherits = $true }
        }
        if ($owner -notin $trusted -and !$ownerRestricted) { throw 'Unrestricted W04 owner.' }
        if ($p -ieq $Root) {
            # Without an inheritable file ACE a new receipt can receive the token default DACL.
            if (!$acl.AreAccessRulesProtected -or !$fileInherits -or $owner -notin $trusted) { throw 'Unprotected W04 root.' }; break
        }
    }
}

function Read-W04File([string]$Path, [switch]$Text) {
    Assert-PlainPath $Path
    $f = [HvSessionImage]::OpenRead($Path)
    try {
        if ($f.Length -gt 131072) { throw 'Oversized W04 input.' }
        $result = @{Hash=(Get-FileHash -InputStream $f -Algorithm SHA256).Hash.ToLowerInvariant(); Length=$f.Length;
                    Created=[IO.File]::GetCreationTimeUtc($Path).Ticks; Written=[IO.File]::GetLastWriteTimeUtc($Path).Ticks}
        if ($Text) {
            $f.Position = 0
            $reader = [IO.StreamReader]::new($f,[Text.UTF8Encoding]::new($false,$true),$true,4096,$true)
            try { $result.Text = $reader.ReadToEnd() } finally { $reader.Dispose() }
        }
        return $result
    } finally { $f.Dispose() }
}

function Read-W04Proof($Release, [string]$Root, [string]$Path, [string]$Pin) {
    Assert-W04Protection $Path $Root
    $record = Read-W04File $Path -Text
    if ($Pin -cnotmatch '\A[0-9a-f]{64}\z' -or $record.Hash -cne $Pin) { throw 'W04 release evidence digest mismatch.' }
    $Release.Pins.Add($Path,$Pin)
    return (ConvertFrom-Json -InputObject $record.Text -ErrorAction Stop)
}

function Assert-W04Absent([string]$Parent, [string[]]$Leaf) {
    # Inspect the directory entry, including a dangling link; only absence permits proceeding.
    Assert-PlainPath $Parent
    foreach ($name in $Leaf) {
        if ([IO.Directory]::GetFileSystemEntries($Parent,$name).Length) { throw "W04 blocked by existing $name." }
    }
}

function Assert-W04Unused($Release) {
    Assert-W04Absent $Release.Store '149-W04.*.json'
}

function Assert-W04Freeze([string]$Path) {
    $entry = Read-W04File $Path
    if ($entry.Length -ne 0 -or $entry.Created -ne $w04StopTicks -or $entry.Written -ne $w04StopTicks) { throw 'W04 campaign STOP was changed or reasserted.' }
}

function Assert-W04Policy($Policy) {
    $a = $Policy.admissions.'224'
    if ($Policy.milestone -cne 'windows-10-l2' -or $Policy.gates.W04 -isnot [string] -or !$Policy.gates.W04 -or
        $Policy.benches.A.held -isnot [bool] -or $Policy.benches.A.held -or $Policy.benches.B.held -isnot [bool] -or !$Policy.benches.B.held -or
        $Policy.benches.A.release -isnot [string] -or ![string]::Equals($Policy.benches.A.release,"149-W04 bench=A issue=224 $w04Identity",[StringComparison]::Ordinal) -or
        $Policy.admissions -isnot [pscustomobject] -or @($Policy.admissions.PSObject.Properties).Count -ne 1 -or
        $a -isnot [pscustomobject] -or @($a.PSObject.Properties).Count -ne 2 -or $a.gate -isnot [string] -or $a.gate -cne 'W04' -or
        $a.observation -isnot [string] -or ![string]::Equals($a.observation,$w04Observation,[StringComparison]::Ordinal)) { throw 'No exact bench A W04 admission for #224.' }
}

function Read-W04Selector([string]$Path) {
    $record = Read-W04File $Path -Text
    # ASCII digits only, including on disk (no BOM, line ending or surrounding whitespace).
    if ($record.Text -cnotmatch '\A[1-9][0-9]{0,18}\z' -or $record.Length -ne $record.Text.Length -or [long]$record.Text -le $w04Reservation) { throw 'Invalid W04 enrollment selector.' }
    return $record
}

function Get-W04DescriptorPin([string]$Path, [string]$Stage) {
    $record = Read-W04File $Path -Text
    # The publisher writes six ASCII scalar members. Count them before parsing:
    # Windows PowerShell can collapse duplicate keys or unwrap singleton arrays.
    $space = '[ \t\r\n]*'
    $member = '"[A-Za-z]+"' + $space + ':' + $space + '(?:"[0-9a-f]+"|0|[1-9][0-9]*)'
    $format = '\A' + $space + '\{' + $space + $member + '(?:' + $space + ',' + $space + $member + '){5}' + $space + '\}' + $space + '\z'
    if ($record.Length -gt 4096 -or $record.Length -ne $record.Text.Length -or ![regex]::IsMatch($record.Text,$format)) { throw 'Invalid W04 session binding.' }
    # Exceptions from a parser may contain private descriptor text.
    try { $descriptor = ConvertFrom-Json -InputObject $record.Text -ErrorAction Stop } catch { throw 'Invalid W04 session binding.' }
    foreach ($name in 'pid','port','handoffSerial','token','stage','runOnce') {
        $property=$descriptor.PSObject.Properties[$name]
        if (!$property -or ![string]::Equals($property.Name,$name,[StringComparison]::Ordinal)) { throw 'Invalid W04 session binding.' }
    }
    foreach ($value in $descriptor.pid,$descriptor.port,$descriptor.handoffSerial) {
        if ($value -isnot [int] -and $value -isnot [long]) { throw 'Invalid W04 session binding.' }
    }
    if ($descriptor.pid -lt 1 -or $descriptor.pid -gt 4294967295L -or $descriptor.port -lt 1 -or $descriptor.port -gt 65535 -or $descriptor.handoffSerial -ne 0 -or
        $descriptor.token -isnot [string] -or $descriptor.token -cnotmatch '\A[0-9a-f]{32}\z' -or $descriptor.stage -isnot [string] -or $descriptor.stage -cnotmatch '\A[0-9a-f]{32}\z' -or
        ![string]::Equals($descriptor.stage,[IO.Path]::GetFileName($Stage),[StringComparison]::Ordinal) -or $descriptor.runOnce -isnot [string] -or
        ![string]::Equals($descriptor.runOnce,$w04Run,[StringComparison]::Ordinal)) { throw 'Invalid W04 session binding.' }
    return $record.Hash
}

function Assert-W04LeaseWriter([string]$Stage) {
    Assert-W04Absent $Stage 'session.pending'
    $path = Join-Path $Stage 'ready.lease'
    # The checked read handle permits the broker's writer, but prevents deletion
    # or a new exclusive reader from manufacturing a sharing violation.
    try { $guard = [HvSessionImage]::Lease($path) } catch { throw 'W04 live lease inaccessible.' }
    try {
        if ($guard.Length -ne 0) { throw 'Invalid W04 live lease length.' }
        try { $probe = [IO.File]::Open($path,'Open','Read','Read') } catch {
            $cause = $_.Exception.GetBaseException()
            if ($cause -is [IO.IOException] -and $cause.HResult -eq -2147024864) { return } # HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION)
            throw
        }
        $probe.Dispose()
        throw 'No live W04 stage writer.'
    } finally { $guard.Dispose() }
}

function Get-W04Commitment($Release) {
    return "AUTHORIZE 149-W04: bench=A issue=224 gate=W04 one A-only cutover from the verified idle 148 stage to the reviewed single-use worker/module, retiring it before replacement; no second broker. Then one checkpoint,mount,firmware,boot; retain root STOP generation=$w04StopTicks; no retry, reference, B or kernel PASS. $w04Identity worker=$($Release.WorkerHash) module=$($Release.ModuleHash) policy=$($Release.PolicyHash)"
}

function Assert-W04Time([datetimeoffset]$Issued, [datetimeoffset]$Now) {
    if ($Now -lt $Issued -or $Now -ge $Issued.AddHours(24)) { throw 'W04 authorization is not current.' }
}

function Get-W04GrantTime($Comment, [long]$Id, [string]$Body, [datetimeoffset]$Now) {
    if ($Id -le $w04Reservation -or [string]$Comment.id -cne [string]$Id -or $Comment.user.login -cne 'kuro1337WStuff' -or
        $Comment.author_association -cne 'OWNER' -or $Comment.issue_url -cne 'https://api.github.com/repos/kuro1337WStuff/hv/issues/13' -or
        $Comment.html_url -cne "https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$Id" -or $Comment.body -isnot [string] -or ![string]::Equals($Comment.body,$Body,[StringComparison]::Ordinal) -or
        $Comment.created_at -isnot [string] -or $Comment.created_at -cne $Comment.updated_at) { throw 'No distinct, unedited W04 owner grant on #13.' }
    $issued = [datetimeoffset]::ParseExact($Comment.created_at,"yyyy-MM-dd'T'HH:mm:ss'Z'",[Globalization.CultureInfo]::InvariantCulture,[Globalization.DateTimeStyles]::AssumeUniversal)
    Assert-W04Time $issued $Now
    return $issued
}

function Assert-W04Local($Release) {
    Assert-W04Freeze (Join-Path $Release.Operations 'STOP')
    $evidence = Join-Path $Release.Operations 'evidence'
    $olderEvidence = Join-Path $evidence '147'; $oldEvidence = Join-Path $evidence '148'; $newEvidence = Join-Path $evidence '149'
    $candidate = Join-Path $Release.Operations 'candidates\224-d4f15d71d3866648'; $requests = Join-Path $Release.Store 'requests'
    Assert-W04Absent $Release.Operations $w04ScopedVetoes
    foreach ($dir in $Release.Store,$Release.SessionRoot,$Release.Package,$Release.Stage,$Release.Lane,$evidence,$olderEvidence,$oldEvidence,$newEvidence,$candidate,$requests) {
        Assert-W04Absent $dir $w04Vetoes
    }
    # The old plain submission is spent history, not a veto. A fresh plain
    # submission instead of the pinned sender's exclusive claim is still a veto.
    Assert-W04Absent $newEvidence 'submission.json'
    $sourceRun = '3a77382b28295313ba55d492d971ed8f'
    foreach ($source in (Join-Path $Release.Lane "build\runs\$sourceRun"),(Join-Path $Release.SessionRoot "10a3a9840e9a43b4991220422a43f643\runs\$sourceRun")) { Assert-W04Absent $source $w04Vetoes }
    foreach ($oldRun in $w04PriorRun,$w04SpentRun) {
        $sender = Join-Path $Release.Lane "build\runs\$oldRun"
        Assert-W04Absent $sender $w04Vetoes
    }
    $runsRoot = Join-Path $Release.Lane 'build\runs'
    if ([IO.Directory]::GetFileSystemEntries($runsRoot,$w04Run).Length) {
        Assert-W04Absent (Join-Path $runsRoot $w04Run) $w04Vetoes
    }
    foreach ($trial in '147','148') {
        foreach ($path in [IO.Directory]::GetFileSystemEntries($Release.Store,"$trial-W04.*.json")) {
            if ([IO.Path]::GetFileName($path) -cne "$trial-W04.intent.json") { throw "Unexpected protected $trial receipt." }
        }
    }
    # Only receipts written and pinned by this invocation may exist, including after a partial failure.
    foreach ($path in [IO.Directory]::GetFileSystemEntries($Release.Store,'149-W04.*.json')) {
        if (!$Release.Pins.ContainsKey($path)) { throw 'W04 blocked by existing unclaimed 149 receipt.' }
    }
    foreach ($old in [IO.Directory]::GetDirectories($Release.SessionRoot)) {
        if ([IO.Path]::GetFileName($old) -notmatch '\A[0-9a-f]{32}\z') { continue }
        Assert-PlainPath $old
        if ([IO.Directory]::GetFileSystemEntries($old,'runs').Length) {
            $runs = Join-Path $old 'runs'
            if ($old -ine $Release.Stage) { Assert-W04Absent $runs $w04Run }
            foreach ($knownRun in $w04PriorRun,$w04SpentRun,$w04Run) {
                if ([IO.Directory]::GetFileSystemEntries($runs,$knownRun).Length) {
                    Assert-W04Absent (Join-Path $runs $knownRun) $w04Vetoes
                }
            }
        }
    }
    foreach ($leaf in '146-R2.STOP','146-R2.REVOKED','146-R2C.STOP','146-R2C.REVOKED','146-R2.saved.json','146-R2.off.json') { Assert-W04Absent $Release.Package $leaf }
    foreach ($leaf in 'live146-R1.STOP','live146-R1.REVOKED','live146-R2.STOP','live146-R2.REVOKED','live146-preserved.json','live146-R1.intent.json','live146-R1.saved.json','live146-R1.off.json') { Assert-W04Absent $Release.SessionRoot $leaf }
    foreach ($trial in '146','147','148','149') {
        if ([IO.Directory]::GetFileSystemEntries($requests,$trial).Length) {
            Assert-W04Absent (Join-Path $requests $trial) $w04Vetoes
        }
    }
    $selector = Read-W04Selector $Release.Selector
    if ($selector.Hash -cne $Release.Enrolled.Hash -or $selector.Created -ne $Release.Enrolled.Created -or $selector.Written -ne $Release.Enrolled.Written) { throw 'W04 enrollment changed.' }
    foreach ($path in $Release.Pins.Keys) {
        if ((Read-W04File $path).Hash -cne $Release.Pins[$path]) { throw 'W04 decision inputs changed.' }
    }
}

function Assert-W04Authority([hashtable]$Release) {
    Assert-W04Protection $Release.Selector $Release.SessionRoot
    Assert-W04Protection $Release.Store $Release.Store
    foreach ($path in $Release.Pins.Keys) {
        foreach ($root in $Release.Store,$Release.SessionRoot) {
            if ($path.StartsWith($root+'\',[StringComparison]::OrdinalIgnoreCase)) { Assert-W04Protection $path $root }
        }
    }
    Assert-W04Local $Release
    Assert-W04Protection (Join-Path $Release.Stage 'ready.lease') $Release.SessionRoot
    Assert-W04LeaseWriter $Release.Stage
    Assert-W04Time $Release.Issued ([datetimeoffset]::UtcNow)
}

function Get-W04BaselineIds($Off, [guid]$SavedId, [guid]$SavedParent) {
    $ids = [Collections.Generic.HashSet[guid]]::new()
    $canonical = [string[]]@(foreach ($v in $Off.ids) {
        $g = [guid]::ParseExact($v,'D'); if ($g -eq [guid]::Empty -or !$ids.Add($g)) { throw 'Invalid W04 release inventory.' }; $g.ToString('D')
    }; $w04PriorChild; $w04Child)
    if ($ids.Count -ne 18 -or !$ids.Contains($SavedParent) -or !$ids.Contains($SavedId) -or $SavedParent -eq $SavedId -or
        !$ids.Add([guid]$w04PriorChild) -or !$ids.Add([guid]$w04Child)) { throw 'Incomplete W04 release inventory.' }
    # Native inspection hashes sorted lower-case D GUIDs, each followed by LF (including the last).
    [Array]::Sort($canonical,[StringComparer]::Ordinal)
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $digest = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::ASCII.GetBytes(($canonical -join "`n")+"`n"))).Replace('-','').ToLowerInvariant() }
    finally { $sha.Dispose() }
    if ($digest -cne $w04Baseline) { throw 'Wrong W04 20-ID baseline digest.' }
    return ,$canonical
}

function Assert-W04SpentIntent($Spent, $Off, [ValidateSet('147','148')][int]$Trial) {
    if ($Trial -eq 147) {
        $run=$w04PriorRun; $reservation=7204015719L; $nextReservation=7244196859L
    } else {
        $run=$w04SpentRun; $reservation=7244196859L; $nextReservation=$w04Reservation
        if ($Spent.spent_intent_sha256 -cne $w04PriorSpent -or $Spent.baseline_sha256 -cne $w04PriorBaseline -or
            $Spent.baseline -cne $w04PriorChild) { throw 'Spent 148 intent does not bind the 147 predecessor.' }
    }
    if ($Spent.phase -cne 'intent' -or $Spent.trial -ne $Trial -or $Spent.run -cne $run -or $Spent.reservation -ne $reservation -or
        $Spent.approval_id -isnot [long] -or $Spent.approval_id -le $reservation -or $Spent.approval_id -ge $nextReservation -or
        $Spent.release_sha256 -cne $w04Off -or $Spent.stop_ticks -ne $w04StopTicks -or $Spent.vm -cne 'af1b9ae6-ff90-4d62-9aab-43cb3794bf97' -or
        $Spent.saved -cne '92c2c656-8364-4eb6-90ec-0170b3a16ae1' -or $Spent.vm -cne $Off.vm -or
        $Spent.saved -cne $Off.checkpoint -or $null -ne $Spent.checkpoint) { throw "Spent $Trial W04 intent does not anchor the released VM." }
}

function Open-W04Release([string]$SessionRoot, [string]$Operations, [string]$WorkerPath) {
    # Bind the operations sibling to the very same checkout-derived Program Files root as the broker.
    foreach ($path in $Operations,$WorkerPath,$SessionRoot) {
        if ($path -notmatch '\A[A-Za-z]:\\' -or [IO.Path]::GetFullPath($path) -ine $path) { throw 'Noncanonical W04 path.' }; Assert-PlainPath $path
    }
    $lane = Join-Path ([IO.Path]::GetDirectoryName($Operations)) 'hv-lane-a'
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $key = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($lane.ToLowerInvariant()))).Replace('-','').Substring(0,20).ToLowerInvariant() } finally { $sha.Dispose() }
    $pf = [Environment]::GetFolderPath('ProgramFiles'); $stage = [IO.Path]::GetDirectoryName($WorkerPath)
    if ([IO.Path]::GetFileName($Operations) -ine 'hv-operations' -or $SessionRoot -ine (Join-Path $pf "HvLabSession-$key") -or
        [IO.Path]::GetDirectoryName($stage) -ine $SessionRoot -or [IO.Path]::GetFileName($stage) -cnotmatch '\A[0-9a-f]{32}\z' -or
        [IO.Path]::GetFileName($WorkerPath) -ine 'Invoke-HvQueue.ps1') { throw 'Unexpected W04 receiver or operations location.' }
    $store = Join-Path $pf 'HvLabPreservation-A'; $package = Join-Path $store '146-R2'
    $r = @{Store=$store; Package=$package; SessionRoot=$SessionRoot; Operations=$Operations; Lane=$lane; Stage=$stage; Selector=(Join-Path $SessionRoot '149-W04.approval'); Pins=@{}; Phase=-1; CheckpointId=$null}
    # The fixed preservation DACL is inherited. An individual default owner could
    # otherwise reclaim WRITE_DAC on its newly created receipts after elevation ends.
    if ([Security.Principal.WindowsIdentity]::GetCurrent().Owner.Value -notin 'S-1-5-18','S-1-5-32-544') { throw 'Unsafe default owner for immutable W04 receipts.' }
    Assert-W04Protection $r.Selector $SessionRoot
    Assert-W04Protection $store $store
    Assert-W04Unused $r
    $r.Enrolled = Read-W04Selector $r.Selector
    $descriptorPath = Join-Path $SessionRoot 'session.json'
    Assert-W04Protection (Join-Path $stage 'ready.lease') $SessionRoot
    Assert-W04LeaseWriter $stage
    Assert-W04Protection $descriptorPath $SessionRoot
    $r.Pins.Add($descriptorPath,(Get-W04DescriptorPin $descriptorPath $stage))
    $off = Read-W04Proof $r $store (Join-Path $package '146-R2C.off.json') $w04Off
    $intent = Read-W04Proof $r $store (Join-Path $package '146-R2.intent.json') $off.r2_intent
    $completion = Read-W04Proof $r $store (Join-Path $package '146-R2C.intent.json') $off.intent_sha256
    # R2 intent has no parent field. Its authenticated pre-preservation inspection does.
    $inspection = Read-W04Proof $r $SessionRoot (Join-Path $SessionRoot 'live146-inspection.json') $intent.inspection_sha256
    if ($off.stage -cne '146-R2C' -or $off.phase -cne 'off' -or $off.state -cne 'Off' -or $intent.phase -cne 'intent' -or
        $completion.phase -cne 'intent' -or $completion.approval_id -ne $off.approval_id -or $completion.checkpoint -cne $off.checkpoint -or
        $off.vm -cne $inspection.vm -or $off.run -cne $inspection.run -or $intent.vm -cne $off.vm -or $intent.source -cne $off.run) { throw 'W04 release chain mismatch.' }
    $r.VmId = [guid]::ParseExact($off.vm,'D'); $r.SavedId = [guid]::ParseExact($off.checkpoint,'D'); $r.SavedParent = [guid]::ParseExact($inspection.parent,'D')
    $older = Read-W04Proof $r $store (Join-Path $store '147-W04.intent.json') $w04PriorSpent
    Assert-W04SpentIntent $older $off 147
    $spent = Read-W04Proof $r $store (Join-Path $store '148-W04.intent.json') $w04Spent
    Assert-W04SpentIntent $spent $off 148
    $r.PriorId = [guid]$w04PriorChild
    $r.BaselineId = [guid]$w04Child
    $r.Ids = Get-W04BaselineIds $off $r.SavedId $r.SavedParent
    $module = Join-Path $stage 'HvW04Release.ps1'; $policyPath = Join-Path $Operations 'windows_l2.json'
    foreach ($file in $WorkerPath,$module) { Assert-W04Protection $file $SessionRoot; $r.Pins.Add($file,(Read-W04File $file).Hash) }
    $policy = Read-W04File $policyPath -Text; Assert-W04Policy (ConvertFrom-Json -InputObject $policy.Text -ErrorAction Stop)
    $r.WorkerHash=$r.Pins[$WorkerPath]; $r.ModuleHash=$r.Pins[$module]; $r.PolicyHash=$policy.Hash; $r.Pins.Add($policyPath,$policy.Hash)
    Assert-W04Local $r
    # Only this exact selected public comment is read, once. No auth, discovery, redirects or mutation.
    $id = [long]$r.Enrolled.Text
    $comment = Invoke-RestMethod -UseBasicParsing -Method Get -MaximumRedirection 0 -TimeoutSec 10 -ErrorAction Stop -Uri "https://api.github.com/repos/kuro1337WStuff/hv/issues/comments/$id" -Headers @{'User-Agent'='HvLab-149-W04';'Cache-Control'='no-cache'}
    $r.Issued = Get-W04GrantTime $comment $id (Get-W04Commitment $r) ([datetimeoffset]::UtcNow)
    Assert-W04Authority $r; Assert-W04Unused $r
    return $r
}

function Write-W04Receipt([hashtable]$Release, [ValidateSet('intent','checkpoint','mount','firmware','boot')][string]$Phase, [guid]$CheckpointId = [guid]::Empty) {
    $next = [Array]::IndexOf($w04Phases,$Phase)
    if ($next -lt 0 -or $next -ne $Release.Phase+1) { throw 'W04 receipt out of order.' }
    if ($next -eq 0) { Assert-W04Unused $Release }
    if ($Phase -ceq 'checkpoint') {
        if ($CheckpointId -eq [guid]::Empty -or $Release.Ids -contains $CheckpointId.ToString('D')) { throw 'No fresh W04 checkpoint identity.' }
    } elseif ($CheckpointId -ne [guid]::Empty -and $CheckpointId.ToString('D') -cne $Release.CheckpointId) { throw 'Inconsistent W04 checkpoint in receipt.' }
    if ($Phase -ceq 'checkpoint') { $Release.CheckpointId = $CheckpointId.ToString('D') }
    $receipt = [ordered]@{trial=149;run=$w04Run;reservation=$w04Reservation;phase=$Phase;utc=[datetime]::UtcNow.ToString('o');approval_id=[long]$Release.Enrolled.Text;issued=$Release.Issued.ToString('o');release_sha256=$w04Off;prior_intent_sha256=$w04PriorSpent;spent_intent_sha256=$w04Spent;baseline_sha256=$w04Baseline;prior=$Release.PriorId.ToString();baseline=$Release.BaselineId.ToString();worker_sha256=$Release.WorkerHash;module_sha256=$Release.ModuleHash;policy_sha256=$Release.PolicyHash;stop_ticks=$w04StopTicks;vm=$Release.VmId.ToString();saved=$Release.SavedId.ToString();checkpoint=$Release.CheckpointId}
    $bytes = [Text.Encoding]::UTF8.GetBytes(($receipt | ConvertTo-Json -Compress))
    # Existence, even of a zero-length file after failure, spends the run. Never repair or truncate it.
    $path = Join-Path $Release.Store "149-W04.$Phase.json"
    $file = [IO.File]::Open($path,'CreateNew','Write','None')
    try { $file.Write($bytes,0,$bytes.Length); $file.Flush($true) } finally { $file.Dispose() }
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $Release.Pins.Add($path,[BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-','').ToLowerInvariant()) } finally { $sha.Dispose() }
    $Release.Phase = $next
}
