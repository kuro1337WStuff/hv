#Requires -Version 5.1
# Declarations only. This module reads protected data; it cannot operate a VM.
$w04Static = 'Invoke-W04Investigation.ps1','W04InvestigationLedger.ps1','W04InvestigationBench.ps1','Invoke-WindowsBootCampaign.ps1','WindowsBootCampaign.ps1','HvConsole.ps1','campaign.plan','code.manifest','grant.id','media'
$w04Phases = 'preserve-intent','saved','poweroff-intent','poweroff','off','boot-intent','start-intent','boot'
$w04Observation = '[A-Za-z0-9][A-Za-z0-9 .,():/_+-]{0,159}'

function Get-W04CampaignRoot([string]$Campaign) {
    if ($Campaign -cnotmatch "\A$wcRun\z") { throw 'Invalid investigation directory identity.' }
    return Join-Path ([Environment]::GetFolderPath('ProgramFiles')) "HvW04Investigations-A\$Campaign"
}

function Get-W04Plan([string]$Path) {
    $f=Get-WindowsCampaignFile -Path $Path -Text
    $m=[regex]::Match($f.Text,"\Aw04-investigation-v(?<version>[12])\ncampaign=($wcRun)\nbench=A\nvm=$wcVm\nissue=219\ngate=W04\nexpires=($wcUtc)\nattempts=([1-9][0-9]{0,2})\nfirstTrial=([1-9][0-9]{0,8})\nsourceRun=($wcRun)\nsourceBoot=($wcHash)\nsourceFrame=($wcHash)\nsourceMedia=($wcHash)\nsourceParent=($wcGuid)\nsourceTree=($wcHash)\nmanifest=($wcHash)\npolicy=($wcHash)\n\z")
    if (!$m.Success) { throw 'Expected an exact LF-only, A/#219/W04 investigation plan.' }
    $g=$m.Groups
    $c=@{Version=[int]$g['version'].Value; Campaign=$g[1].Value; Expires=$g[2].Value; MaxAttempts=[int]$g[3].Value; FirstTrial=[int]$g[4].Value;
        SourceRun=$g[5].Value; SourceBoot=$g[6].Value; SourceFrame=$g[7].Value; SourceMedia=$g[8].Value; SourceParent=$g[9].Value;
        SourceTree=$g[10].Value; ManifestSha256=$g[11].Value; PolicySha256=$g[12].Value; PlanSha256=$f.Hash; VmId=$wcVm;
        Scope='w04-investigation'; Rows=@(@{gate='W04'}); Inputs=@{}}
    if ($c.MaxAttempts -lt 2 -or $c.MaxAttempts -gt 256 -or $c.Campaign -cin $c.SourceRun,('0'*32) -or $c.SourceRun -ceq ('0'*32) -or $c.SourceParent -ceq [guid]::Empty.ToString()) { throw 'Invalid investigation budget or identity.' }
    $c.Expiry=ConvertTo-WindowsCampaignTime $c.Expires
    # Replay historical v1 activations byte for byte. Only a new plan can cover
    # removing the working saved state after verifying a separate rollback point.
    $preservation=if ($c.Version -eq 2) {
        'Preserve the attributed Running or Saved terminal in a new Standard checkpoint. Verify and retain that Saved child before one TurnOff (Running) or removal of only the working VM saved state (Saved)'
    } else {
        'Preserve and verify the attributed running terminal, TurnOff once'
    }
    $c.OwnerText="AUTHORIZE W04 INVESTIGATION v$($c.Version): ledger=13 bench=A vm=HV-SVM-L1-A:$wcVm campaign=$($c.Campaign) plan=$($c.PlanSha256) manifest=$($c.ManifestSha256) policy=$($c.PolicySha256) expires=$($c.Expires) attempts=$($c.MaxAttempts) first-trial=$($c.FirstTrial) source-boot=$($c.SourceBoot); one task decision covers manager-directed host builds, tests and fixes, guest boots, captures, checkpoints, fresh verification, manager review, reports, publication and handoffs. Manager may select new commit and hash-pinned guest ISO revisions for 219/W04 after activation; these and foreground operator restarts are not scope changes. $preservation, independently verify Off, mount and cold boot once per slot. Foreground only; B held; STOP veto; no retries, W05 or other targets. Goal requires reviewed same-run L2 kernel evidence."
    return $c
}

# The foreground entry owns Handles. Pin the object (no write/delete sharing), not
# merely its path. Retain one digest per invocation even for multi-GB media.
function Read-W04Input($C,[string]$Root,[string]$Leaf,[switch]$Text) {
    $path=Join-Path $Root $Leaf
    if ($C.Inputs.ContainsKey($path)) {
        $cached=$C.Inputs[$path]
        if ($Text -and !$cached.ContainsKey('Text')) { throw 'Inconsistent record type.' }; return $cached
    }
    Assert-WindowsCampaignProtection $path $Root
    $f=Open-WindowsCampaignFile $path
    try {
        if (!$f.Length -or ($Text -and $f.Length -gt 64KB) -or ($Leaf.EndsWith('.png') -and $f.Length -gt 16MB)) { throw 'Empty or oversized investigation input.' }
        $sha=[Security.Cryptography.SHA256]::Create()
        try { $r=@{Hash=[BitConverter]::ToString($sha.ComputeHash($f)).Replace('-','').ToLowerInvariant()} } finally { $sha.Dispose() }
        if ($Text) {
            $f.Position=0; $reader=[IO.StreamReader]::new($f,[Text.UTF8Encoding]::new($false,$true),$false,4096,$true)
            try { $r.Text=$reader.ReadToEnd() } finally { $reader.Dispose() }
        }
        $C.Handles.Add($f); $C.Inputs.Add($path,$r); return $r
    } catch { $f.Dispose(); throw }
}

function Get-W04ActivationText($C,[string]$Issued) {
    return "w04-investigation-activation-v$($C.Version)`nledger=13`nowner=kuro1337WStuff`ncomment=$($C.GrantId)`nissued=$Issued`nbody=$($C.OwnerText)`n"
}

function Assert-W04InstallBinding($C) {
    if ($C.Root -cne (Get-W04CampaignRoot $C.Campaign) -or $null -eq $C.Handles) { throw 'Authority requires the fixed campaign directory and foreground input handles.' }
    Assert-WindowsCampaignProtection $C.Root ([IO.Path]::GetDirectoryName($C.Root))
    Assert-WindowsCampaignProtection $C.Root $C.Root
    if ((Read-W04Input $C $C.Root 'campaign.plan' -Text).Hash -cne $C.PlanSha256 -or (Read-W04Input $C $C.Root 'code.manifest' -Text).Hash -cne $C.ManifestSha256) { throw 'Installed plan or manifest changed.' }
    $selector=(Read-W04Input $C $C.Root 'grant.id' -Text).Text
    if ($selector -cnotmatch '\A[1-9][0-9]{0,18}\z' -or [long]$selector -le $wc155Grant) { throw 'Require a distinct canonical #13 selector (digits, no LF).' }
    $C.GrantId=[long]$selector
}

function Read-W04Activation($C) {
    $record=Read-W04Input $C $C.Root 'campaign.activation' -Text
    $m=[regex]::Match($record.Text,"(?m)^issued=($wcUtc)$")
    if (!$m.Success -or $record.Text -cne (Get-W04ActivationText $C $m.Groups[1].Value)) { throw 'Unbound or partial investigation activation.' }
    $C.Issued=ConvertTo-WindowsCampaignTime $m.Groups[1].Value
    if ($C.Expiry -le $C.Issued -or $C.Expiry -gt $C.Issued.AddDays(90)) { throw 'Campaign cutoff must be after issue and within 90 days.' }
}

function Write-W04NewFile($C,[string]$Leaf,[string]$Text) {
    $path=Join-Path $C.Root $Leaf
    Assert-WindowsCampaignProtection $C.Root $C.Root
    $bytes=[Text.UTF8Encoding]::new($false,$true).GetBytes($Text)
    $f=[IO.FileStream]::new($path,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None,4096,[IO.FileOptions]::WriteThrough)
    try { $f.Write($bytes,0,$bytes.Length); $f.Flush($true) } finally { $f.Dispose() }
    $r=Read-W04Input $C $C.Root $Leaf -Text
    if ($r.Text -cne $Text) { throw 'Receipt readback mismatch.' }; return $r.Hash
}

function Open-W04Activation($C,[switch]$Activate) {
    Assert-W04InstallBinding $C
    if ($C.CheckVeto -isnot [scriptblock]) { throw 'Missing foreground veto check.' }; & $C.CheckVeto $C
    if ($Activate) {
        foreach ($entry in [IO.Directory]::EnumerateFileSystemEntries($C.Root)) {
            if ([IO.Path]::GetFileName($entry) -cnotin $w04Static) { throw 'Activation requires a pristine unspent campaign.' }
        }
        if ([IO.Directory]::GetFileSystemEntries((Join-Path $C.Root 'media')).Length) { throw 'Stage candidates and their media only after activation.' }
        # Validate protected predecessor custody before the only online call.
        $null=Get-W04InitialSource $C
        $issued=Get-WindowsLedgerIssueTime $C.GrantId $C.OwnerText (Read-WindowsCampaignOwnerComment $C.GrantId)
        $now=[datetimeoffset]::UtcNow
        if ($now -lt $issued -or $now -ge $C.Expiry -or $C.Expiry -gt $issued.AddDays(90)) { throw 'Owner grant not current or exceeds the 90-day cutoff.' }
        & $C.CheckVeto $C
        $null=Write-W04NewFile $C 'campaign.activation' (Get-W04ActivationText $C $issued.UtcDateTime.ToString('yyyy-MM-ddTHH:mm:ssZ'))
    }
    Read-W04Activation $C
    $C.Clock=[Diagnostics.Stopwatch]::StartNew(); $C.Remaining=$C.Expiry-[datetimeoffset]::UtcNow
    Assert-W04Authority $C
}

function Assert-W04Authority($C) {
    if ($C.Root -cne (Get-W04CampaignRoot $C.Campaign) -or $C.CheckVeto -isnot [scriptblock] -or $null -eq $C.Clock) { throw 'Unbound investigation context.' }
    Read-W04Activation $C
    $now=[datetimeoffset]::UtcNow
    if ($now -lt $C.Issued -or $now -ge $C.Expiry -or $C.Clock.Elapsed -ge $C.Remaining) { throw 'Investigation lease is not current.' }
    & $C.CheckVeto $C
    if ($C['CurrentRow'] -and $C['CheckRowVeto']) { & $C.CheckRowVeto $C $C.CurrentRow }
}

function Write-W04Record($C,[string]$Leaf,[string]$Text) {
    if ($Leaf -cnotmatch '\Aslot-([1-9][0-9]{0,2})\.([a-z-]+)\z' -or [int]$Matches[1] -gt $C.MaxAttempts -or $Matches[2] -cnotin $w04Phases) { throw 'Not a bounded host phase record.' }
    Assert-W04Authority $C
    return Write-W04NewFile $C $Leaf $Text
}

function Get-W04PhaseHead($C,$D,[string]$Phase) {
    $s=$D.Source
    return "w04-phase-v$($C.Version) $Phase`nplan=$($C.PlanSha256)`ngrant=$($C.GrantId)`nslot=$($D.Slot)`nrun=$($D.Row.Run)`ncandidate=$($D.Row.CandidateHash)`npriorReview=$($D.PriorReview)`nsource=$($s.Run) $($s.Boot) $($s.Frame) $($s.Media) $($s.Parent) $($s.Tree)`n"
}

function Write-W04Phase($C,$D,[string]$Phase,[string]$Body) {
    return Write-W04Record $C "slot-$($D.Slot).$Phase" ((Get-W04PhaseHead $C $D $Phase)+$Body)
}

function Read-W04Phase($C,$D,[string]$Phase,[string]$Pattern) {
    $r=Read-W04Input $C $C.Root "slot-$($D.Slot).$Phase" -Text
    $m=[regex]::Match($r.Text,'\A'+[regex]::Escape((Get-W04PhaseHead $C $D $Phase))+$Pattern+'\z')
    if (!$m.Success) { throw "Changed or disconnected slot $($D.Slot) $Phase witness." }
    return @{Hash=$r.Hash;Values=$m.Groups}
}

function Read-W04Candidate($C,[int]$Slot,$Source) {
    $r=Read-W04Input $C $C.Root "candidate-$Slot.txt" -Text; $trial=$C.FirstTrial+$Slot-1
    $m=[regex]::Match($r.Text,"\Aw04-candidate-v1\nslot=$Slot\ntrial=$trial\nrun=($wcRun)\ngate=W04\nissue=219\ncommit=([0-9a-f]{40})\niso=($wcHash)\npriorBoot=$($Source.Boot)\nobservation=($w04Observation)\n\z")
    if (!$m.Success) { throw 'Stale, malformed or out-of-scope candidate.' }
    $g=$m.Groups; $sha=$g[3].Value
    if ((Read-W04Input $C $C.Root "media\$sha.iso").Hash -cne $sha) { throw 'Candidate media digest mismatch.' }
    return @{Run=$g[1].Value; Trial=$trial; Sha256=$sha; Commit=$g[2].Value; Observation=$g[4].Value; CandidateHash=$r.Hash}
}

function Read-W04Review($C,$D,$Boot,$Files) {
    $n=$D.Slot; $run=$D.Row.Run
    $r=Read-W04Input $C $C.Root "review-$n.txt" -Text
    $head="w04-review-v1`nplan=$($C.PlanSha256)`nslot=$n`nrun=$run`nboot=$($Boot.Boot)`nframe=$($Boot.Frame)`n"
    $m=[regex]::Match($r.Text,'\A'+[regex]::Escape($head)+"reviewer=[A-Za-z0-9][A-Za-z0-9._-]{0,63}\ndisposition=(iterate|goal|hold)\nevidence=(none|$wcHash)\n\z")
    if (!$m.Success) { throw 'Manager review not attributed to this slot and terminal frame.' }
    $outcome=$m.Groups[1].Value; $pin=$m.Groups[2].Value
    if ($outcome -ceq 'goal') {
        $name="evidence-$n.txt"
        if (!$Files.Remove($name)) { throw 'Goal requires a protected guest transcript.' }
        $proof=Read-W04Input $C $C.Root $name -Text
        $build='10\.0\.(?:10240|10586|14393|15063|16299|17134|17763|18362|18363|1904[1-5])(?:\.(?:0|[1-9][0-9]{0,5}))?'
        if ($proof.Hash -cne $pin -or $proof.Text -cnotmatch "\Awindows-10-l2-guest-v1\nrun=$run\nsource=L2-kernel\nevent=kernel-start-after-loader\nbuild=$build\n\z") { throw 'No reviewed same-run L2 Windows kernel event/build.' }
    } elseif ($pin -cne 'none') { throw 'Only a goal review may attribute a guest pass.' }
    return @{Disposition=$outcome; Hash=$r.Hash}
}

# Replay only evidence, never effects. At each return all remaining filenames
# must have been consumed. This rejects gaps, orphan frames and future spends.
function Get-W04LedgerState($C,$Source) {
    $files=[Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($p in [IO.Directory]::EnumerateFileSystemEntries($C.Root)) {
        $name=[IO.Path]::GetFileName($p)
        if ($name -cnotin $w04Static -and $name -cne 'campaign.activation') { $null=$files.Add($name) }
    }
    foreach ($p in [IO.Directory]::EnumerateFileSystemEntries((Join-Path $C.Root 'media'))) {
        if ([IO.Path]::GetFileName($p) -cnotmatch "\A$wcHash\.iso\z" -or ![IO.File]::Exists($p)) { throw 'Media directory permits only hash-named ISO data.' }
    }
    $runs=@{}; foreach ($id in $C.Campaign,$Source.Run,('0'*32)) { $runs[$id]=$true }
    $media=@{}; $media[$Source.Media]=$true
    $parents=@{}; $parents[$Source.Parent]=$true; $prior='none'
    for ($n=1;$n -le $C.MaxAttempts;$n++) {
        $d=@{Slot=$n; Source=$Source; Row=$null; PriorReview=$prior; Action='NeedCandidate'}
        if (!$files.Remove("candidate-$n.txt")) { break }
        $row=Read-W04Candidate $C $n $Source; $d.Row=$row
        if ($runs.ContainsKey($row.Run) -or $media.ContainsKey($row.Sha256)) { throw 'Duplicate campaign run or ISO digest.' }
        $runs.Add($row.Run,$true); $media.Add($row.Sha256,$true)
        $count=0
        foreach ($phase in $w04Phases) { if (!$files.Remove("slot-$n.$phase")) { break }; $count++ }
        if (!$count) { $d.Action='Preserve'; break }
        if ($count -notin 4,5,8) { throw "Partial slot $n effect intent: spent, never replay." }
        $origins=if ($C.Version -eq 2) { 'live|savedSource' } else { 'live' }
        $intent=Read-W04Phase $C $d 'preserve-intent' "($origins)=($wcHash)\nexpectedSaved=($wcHash)\npid=([1-9][0-9]{0,9})\n"
        $origin=$intent.Values[1].Value; $current=$intent.Values[2].Value; $plane=$intent.Values[3].Value; $d.ApplyPid=[int]$intent.Values[4].Value
        if ($origin -ceq 'savedSource' -and $current -cne $plane) { throw 'Working saved state differs from the predicted rollback display.' }
        $saved=Read-W04Phase $C $d saved "intent=$($intent.Hash)\nchild=($wcGuid)\ntree=($wcHash)\n$origin=$current\nsaved=$plane\n"
        $d.PreservedState=if ($origin -ceq 'savedSource') { 'Saved' } else { 'Running' }
        $child=$saved.Values[1].Value; $tree=$saved.Values[2].Value
        if ($parents.ContainsKey($child) -or $child -ceq [guid]::Empty.ToString() -or $tree -ceq $Source.Tree) { throw 'Saved witness does not identify a new retained child and tree.' }
        $parents.Add($child,$true); $d.SavedChild=$child; $d.SavedTree=$tree; $d.SavedPlane=$plane
        $stop=Read-W04Phase $C $d 'poweroff-intent' "saved=$($saved.Hash)\n"
        $power=Read-W04Phase $C $d 'poweroff' "intent=$($stop.Hash)\nchild=$child\ntree=$tree\nobserved=([1-9][0-9]{17})\n"
        $d.PowerHash=$power.Hash; $d.Observed=[long]$power.Values[1].Value
        if ($d.Observed -lt $C.Issued.UtcDateTime.Ticks -or $d.Observed -ge $C.Expiry.UtcDateTime.Ticks -or $d.Observed -gt [datetime]::UtcNow.Ticks) { throw 'Power-off observation outside grant.' }
        if ($count -eq 4) { $d.Action='VerifyOff'; break }
        $off=Read-W04Phase $C $d off "poweroff=$($power.Hash)\nchild=$child\ntree=$tree\npid=([1-9][0-9]{0,9})\nstart=([1-9][0-9]{17})\nverified=([1-9][0-9]{17})\n"
        $verify=[int]$off.Values[1].Value; $start=[long]$off.Values[2].Value; $at=[long]$off.Values[3].Value
        if ($verify -eq $d.ApplyPid -or $start -le $d.Observed -or $at -lt $start -or $at -gt [datetime]::UtcNow.Ticks -or $at -ge $C.Expiry.UtcDateTime.Ticks) { throw 'Off was not independently verified by a fresh process within the lease.' }
        $d.OffHash=$off.Hash
        if ($count -eq 5) { $d.Action='Boot'; break }
        $mount=Read-W04Phase $C $d 'boot-intent' "off=$($off.Hash)\n"
        $startIntent=Read-W04Phase $C $d 'start-intent' "mount=$($mount.Hash)\n"
        $boot=Read-W04Phase $C $d boot "intent=$($startIntent.Hash)\nchild=$child\ntree=$tree\nframe1=($wcHash)\nframe5=($wcHash)\nframe15=($wcHash)\n"
        $i=0
        foreach ($sec in 1,5,15) {
            $i++; $name="$($row.Run).console-$sec.png"
            if (!$files.Remove($name) -or (Read-W04Input $C $C.Root $name).Hash -cne $boot.Values[$i].Value) { throw 'Missing or changed same-run boot capture.' }
        }
        $Source=@{Run=$row.Run; Boot=$boot.Hash; Frame=$boot.Values[3].Value; Media=$row.Sha256; Parent=$child; Tree=$tree;
            FramePath=(Join-Path $C.Root $name); DvdPath=(Join-Path $C.Root "media\$($row.Sha256).iso")}
        $d.CompletedSource=$Source
        if (!$files.Remove("review-$n.txt")) {
            # Publishing the transcript first is safe; it never grants an action.
            if ($files.Remove("evidence-$n.txt")) { $null=Read-W04Input $C $C.Root "evidence-$n.txt" -Text }
            $d.Action='NeedReview'; break
        }
        $review=Read-W04Review $C $d $Source $files; $d.Disposition=$review.Disposition; $prior=$review.Hash
        if ($review.Disposition -ceq 'hold') { $d.Action='Blocked'; break }
        if ($review.Disposition -ceq 'goal') { $d.Action='Done'; break }
        if ($n -eq $C.MaxAttempts) { $d.Action='Exhausted'; break }
    }
    if ($files.Count) { throw 'Unexpected, partial or future artifact in investigation store.' }
    return $d
}

function Get-W04LegacySource($C,[string]$Root) {
    $planPath=Join-Path $Root 'campaign.plan'
    $planPin=Read-W04Input $C $Root 'campaign.plan' -Text
    $old=Get-WindowsCampaignPlan $planPath
    if (!$old.Post155 -or $old.PlanSha256 -cne $planPin.Hash) { throw 'Initial source requires a protected Post155 completed cold boot.' }
    $old.Root=$Root; $old.Pins=@{}
    $selector=(Read-W04Input $C $Root 'grant.id' -Text).Text
    if ($selector -cnotmatch '\A[1-9][0-9]{0,18}\z' -or [long]$selector -le $wc155Grant -or $C.GrantId -le [long]$selector) { throw 'Predecessor selector cannot authorize this investigation.' }
    $old.GrantId=[long]$selector
    $null=Read-W04Input $C $Root 'campaign.activation' -Text
    Open-Post155Activation $old
    if ((Read-W04Input $C $Root 'campaign.bound' -Text).Text -cne (Get-WindowsCampaignBinding $old)) { throw 'Predecessor store not bound.' }
    $prior='none'; $lastChild=$null; $source=$null
    foreach ($row in $old.Rows) {
        if ($source) {
            if ([IO.Directory]::GetFileSystemEntries($Root,"$($row.run).*").Length) { throw 'A later predecessor row already has artifacts.' }; continue
        }
        if ($row.gate -cne 'W04') { throw 'Only an attributed W04 boot can supply a terminal.' }
        $run=$row.run; $intent=Read-W04Input $C $Root "$run.intent" -Text
        if ($intent.Text -cne (Get-WindowsCampaignIntent $old $row $prior)) { throw 'Disconnected historical row intent.' }
        $complete=Read-W04Input $C $Root "$run.complete" -Text
        $body=Read-W04Input $C $Root "$run.boot.json" -Text
        $boot=Read-WindowsCampaignBoot $old $row $body.Hash
        if ($complete.Text -cne "windows-10-l2-complete-v1 $($intent.Hash) Observed $($body.Hash) $($boot.Effects)`n" -or
            ($lastChild -and $boot.Parent -cne $lastChild) -or $boot.Child -ceq [guid]::Empty.ToString()) { throw 'Historical boot does not match its completed protected row.' }
        $lastChild=$boot.Child
        if ($run -cne $C.SourceRun) {
            $review=Read-WindowsCampaignReview $old $row $complete $body.Hash $boot.Finished
            if ($review.Outcome -cne 'kernel') { throw 'Invalid historical W04 continuation.' }; $prior=$review.Hash; continue
        }
        $frame="$run.console-15.png"; $media="media\$($row.sha256).iso"
        if ($C.FirstTrial -le $row.trial -or $body.Hash -cne $C.SourceBoot -or $C.SourceParent -cne $lastChild -or $C.SourceMedia -cne $row.sha256 -or
            (Read-W04Input $C $Root $media).Hash -cne $row.sha256 -or (Read-W04Input $C $Root $frame).Hash -cne $C.SourceFrame) { throw 'Source run, boot, frame, media, parent or next trial mismatch.' }
        $source=@{Run=$run; Boot=$body.Hash; Frame=$C.SourceFrame; Media=$row.sha256; Parent=$lastChild; Tree=$C.SourceTree; FramePath=(Join-Path $Root $frame); DvdPath=(Join-Path $Root $media)}
    }
    if (!$source) { throw 'Source run not in the historical plan.' }; return $source
}

# Source selectors are IDs and digests only. Resolve solely in protected fixed
# stores. A previous lease never supplies authority: replay its sealed evidence
# without invoking its code, contacting its owner or reviving its clock.
function Get-W04InitialSource($C) {
    if ($C.ContainsKey('Seed')) { return $C.Seed }
    $legacy=Get-Post155Root
    $name="$($C.SourceRun).console-15.png"
    $matchesAt=[Collections.Generic.List[string]]::new()
    if ([IO.Directory]::Exists($legacy) -and [IO.Directory]::GetFileSystemEntries($legacy,$name).Length) { $matchesAt.Add($legacy) }
    $base=[IO.Path]::GetDirectoryName($C.Root)
    foreach ($dir in [IO.Directory]::EnumerateDirectories($base)) {
        $id=[IO.Path]::GetFileName($dir)
        if ($id -cnotmatch "\A$wcRun\z" -or $id -ceq $C.Campaign) { continue }
        Assert-WindowsCampaignPlainPath $dir
        if ([IO.Directory]::GetFileSystemEntries($dir,$name).Length) { $matchesAt.Add($dir) }
    }
    if ($matchesAt.Count -ne 1) { throw 'No unique protected predecessor store for the selected source run.' }
    $root=$matchesAt[0]
    if ($root -ceq $legacy) { $s=Get-W04LegacySource $C $legacy }
    else {
        $old=Get-W04Plan (Join-Path $root 'campaign.plan')
        $old.Root=$root; $old.Handles=$C.Handles; $old.Inputs=$C.Inputs
        Assert-W04InstallBinding $old; Read-W04Activation $old
        # Strict decreasing IDs preclude cycles in the historical graph.
        if ($old.GrantId -ge $C.GrantId) { throw 'Prior campaign requires a distinct older grant.' }
        $d=Get-W04LedgerState $old (Get-W04InitialSource $old)
        if ($d.Action -cnotin 'Done','Blocked','Exhausted' -or !$d.ContainsKey('CompletedSource')) { throw 'Prior investigation has not sealed a completed terminal.' }
        $s=$d.CompletedSource
        if ($d.Row.Trial -ge $C.FirstTrial -or $s.Run -cne $C.SourceRun -or $s.Boot -cne $C.SourceBoot -or $s.Frame -cne $C.SourceFrame -or
            $s.Parent -cne $C.SourceParent -or $s.Media -cne $C.SourceMedia -or $s.Tree -cne $C.SourceTree) { throw 'Prior campaign terminal does not match new source pins.' }
    }
    $C.Seed=$s; return $s
}

function Get-W04Decision($C) {
    $C.CurrentRow=$null
    Assert-W04Authority $C
    $d=Get-W04LedgerState $C (Get-W04InitialSource $C)
    if ($d.Action -cin 'Preserve','VerifyOff','Boot') {
        $C.CurrentRow=$d.Row
        Assert-W04Authority $C
    }
    return $d
}
