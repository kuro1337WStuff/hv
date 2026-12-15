#Requires -Version 5.1
# Native host-only test. The child is this same test file, not an installed
# runner or any file supplied in a candidate. No network, Hyper-V or elevation.
param([string]$VerifierSandbox)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
# Fail before module autoload even if an entrypoint regresses into a live call.
function Deny-LiveProvider { throw "Host scenario forbids $($MyInvocation.InvocationName)." }
foreach ($name in 'Get-VM','Checkpoint-VM','Start-VM','Stop-VM','Remove-VMSavedState','Restore-VMSnapshot','Set-VMDvdDrive','Set-VMFirmware',
    'Get-CimInstance','Get-CimAssociatedInstance','Invoke-CimMethod','Invoke-WebRequest','Invoke-RestMethod') {
    Set-Alias -Scope Script -Name $name -Value Deny-LiveProvider
}
$lab=Split-Path -Parent $PSScriptRoot
. (Join-Path $lab 'Invoke-WindowsBootCampaign.ps1')
. (Join-Path $lab 'WindowsBootCampaign.ps1')
. (Join-Path $lab 'W04InvestigationLedger.ps1')
. (Join-Path $lab 'Invoke-W04Investigation.ps1')

$campaignId='aecf72e8af454af88f944ad45bf818bb'
$grantSelector=8912345671L
$baseDir=[IO.Path]::GetTempPath().TrimEnd('\')
if ($VerifierSandbox) {
    $sandbox=[IO.Path]::GetFullPath($VerifierSandbox)
    if ([IO.Path]::GetDirectoryName($sandbox) -ine $baseDir -or [IO.Path]::GetFileName($sandbox) -cnotmatch '\Aw04-scenario-[0-9a-f]{32}\z') { throw 'Not a scenario sandbox.' }
    Assert-WindowsCampaignPlainPath $sandbox
} else {
    $sandbox=Join-Path $baseDir ('w04-scenario-'+[guid]::NewGuid().ToString('N'))
    # Keep all fixture inputs (including the simulated #13 reply) private to
    # this identity. The production owner requirement is NOT weakened.
    $me=[Security.Principal.WindowsIdentity]::GetCurrent().User
    $acl=[Security.AccessControl.DirectorySecurity]::new()
    $acl.SetAccessRuleProtection($true,$false)
    $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($me,'FullControl','ContainerInherit,ObjectInherit','None','Allow'))
    $null=[IO.Directory]::CreateDirectory($sandbox,$acl)
}
$pf=Join-Path $sandbox 'program-files'
$installBase=Join-Path $pf 'HvW04Investigations-A'
$root=Join-Path $installBase $campaignId
$lane=Join-Path $sandbox 'lane-A'
$sessionRoot=Join-Path $pf 'session'
$legacy=Join-Path $sandbox 'predecessor'
$ops=Join-Path $sandbox 'ops'
$boardPath=Join-Path $ops 'windows_l2.json'
$planPath=Join-Path $root 'campaign.plan'
$statePath=Join-Path $sandbox 'machine.json'
$tracePath=Join-Path $sandbox 'effects.log'
$ownerReads=Join-Path $sandbox 'owner-reads.log'
$utf8=[Text.UTF8Encoding]::new($false,$true)

function Check([bool]$Ok,[string]$Reason) { if (!$Ok) { throw "Scenario failed: $Reason" } }
function SandboxPath([string]$Path) {
    if (![IO.Path]::GetFullPath($Path).StartsWith($sandbox+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Outside scenario sandbox.' }
}
function Put([string]$Path,[string]$Text) { SandboxPath $Path; [IO.File]::WriteAllText($Path,$Text,$utf8) }
function Get-Digest([string]$Path) { SandboxPath $Path; (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Remove-Fixture([string]$Path) { SandboxPath $Path; [IO.File]::Delete($Path) }
function Get-Trace { [IO.File]::ReadAllText($tracePath) }
function Event([int]$Slot,[string]$Name) { [IO.File]::AppendAllText($tracePath,"${Slot}:$Name`n",$utf8) }
function Get-EffectsState {
    # Leave the intentionally varied candidate/review/board data out. Refusals
    # may not change *any* existing activation/phase/frame, or call the bench.
    $proofs=foreach ($file in [IO.Directory]::GetFiles($root) | Sort-Object) {
        if ([IO.Path]::GetFileName($file) -cmatch '^(slot-|campaign\.activation|.*\.console-)') { "$file $(Get-Digest $file)" }
    }
    return ((Get-Trace)+($proofs -join "`n")+(Get-Digest $statePath))
}
function Must-Refuse([scriptblock]$Call,[string]$Why,[string]$Reason) {
    $before=Get-EffectsState
    try { $null=& $Call } catch {
        if ($_.Exception.Message -notmatch $Reason) { throw "Wrong refusal for ${Why}: $($_.Exception.Message)" }
        Check ((Get-EffectsState) -ceq $before) "$Why changed the machine or ledger"
        return
    }
    throw "Accepted $Why"
}
function Get-W04CampaignRoot([string]$Campaign) {
    if ($Campaign -cne $script:campaignId) { throw 'Unknown fixture campaign.' }; return $script:root
}
# Substitute only the protected installation identity, not file validation or
# the parser. Reads still use the native single-link, canonical-path opener.
function Assert-WindowsCampaignProtection([string]$Path,[string]$Root) {
    SandboxPath $Root; SandboxPath $Path; Assert-WindowsCampaignPlainPath $Path
    if ($Path -ine $Root -and !$Path.StartsWith($Root+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Escaped fixture protection root.' }
}
function Read-WindowsCampaignOwnerComment([long]$Id) {
    [IO.File]::AppendAllText($ownerReads,"$Id`n",$utf8)
    if ($VerifierSandbox -or $Id -ne $grantSelector -or [IO.File]::ReadAllLines($ownerReads).Length -ne 1) { throw 'Unexpected online lookup.' }
    return Import-Clixml -LiteralPath (Join-Path $sandbox 'owner.xml')
}
function Get-W04InitialSource($C) {
    # The legacy store is a separate fixture. Later sources MUST come from the
    # accepted boot, never this fixture. All referenced artifacts really exist.
    $s=Import-Clixml -LiteralPath (Join-Path $legacy 'source.xml')
    foreach ($key in 'Run','Boot','Frame','Media','Parent','Tree') { Check ($s[$key] -ceq $C["Source$key"]) "wrong initial source $key" }
    Check ((Get-Digest $s.FramePath) -ceq $s.Frame -and (Get-Digest $s.DvdPath) -ceq $s.Media) 'source artifact binding'
    Check ((Get-Digest (Join-Path $legacy "$($s.Run).boot.json")) -ceq $s.Boot) 'initial boot binding'
    return $s
}
function Open-Scenario([switch]$Online) {
    $ctx=Get-W04Plan $planPath; $ctx.Root=Get-W04CampaignRoot $ctx.Campaign
    $ctx.CheckVeto={param($context) Assert-W04SiteVeto $context}
    $ctx.Lane=$lane
    $ctx.Handles=[Collections.Generic.List[IDisposable]]::new()
    try { $null=Open-W04Activation $ctx -Activate:$Online }
    catch { foreach ($file in $ctx.Handles) { $file.Dispose() }; throw }
    return $ctx
}
function Put-Frame([string]$Path,[string]$Observation) {
    # Real PNG of a synthetic diagnostic, NOT a Windows/kernel witness.
    SandboxPath $Path; Add-Type -AssemblyName System.Drawing
    $image=[Drawing.Bitmap]::new(320,48)
    try {
        $g=[Drawing.Graphics]::FromImage($image)
        try {
            $g.Clear([Drawing.Color]::Black)
            $g.DrawString($Observation,[Drawing.SystemFonts]::DefaultFont,[Drawing.Brushes]::White,1,1)
        } finally { $g.Dispose() }
        $image.Save($Path,[Drawing.Imaging.ImageFormat]::Png)
    } finally { $image.Dispose() }
    return Get-Digest $Path
}
function Save-Machine($Machine) { Put $statePath (ConvertTo-Json $Machine -Depth 4 -Compress) }
function Invoke-W04BenchAction($C,$D) {
    # This is the only VM substitute. Use the SAME create-only production
    # phase writers/readers as the real adapter. Model state out of ledger so
    # reopening cannot reset the machine, checkpoint identity or effect trace.
    $machine=ConvertFrom-Json ([IO.File]::ReadAllText($statePath)); $s=$D.Source; $n=$D.Slot
    Event $n "dispatch-$($D.Action)"
    $target=Join-Path $C.Root "media\$($D.Row.Sha256).iso"
    Check ((Get-Digest $target) -ceq $D.Row.Sha256) 'selected different media bytes'
    Check ($s.Run -ceq $machine.run -and $s.Boot -ceq $machine.boot -and $s.Frame -ceq $machine.frame -and $s.Media -ceq $machine.media) 'wrong source for retained machine'
    switch -CaseSensitive ($D.Action) {
        Preserve {
            Check ($machine.state -cin 'Running','Saved' -and $machine.parent -ceq $s.Parent -and $machine.tree -ceq $s.Tree) 'preserve is not the attributed terminal'
            Check ((Get-Digest $s.FramePath) -ceq $s.Frame -and (Get-Digest $s.DvdPath) -ceq $s.Media) 'preserve did not retain source artifacts'
            $live=Get-WindowsCampaignLineHash @("live:$($s.Frame)"); $saved=Get-WindowsCampaignLineHash @("saved:$($s.Frame)")
            $working=if ($machine.state -ceq 'Saved') { "savedSource=$saved" } else { "live=$live" }
            $intent=Write-W04Phase $C $D 'preserve-intent' "$working`nexpectedSaved=$saved`npid=$PID`n"
            $child=[guid]::NewGuid().ToString('D'); $tree=Get-WindowsCampaignLineHash @($s.Tree,"$child|$($s.Parent)|Saved")
            Event $n 'checkpoint'; $machine.parent=$child; $machine.tree=$tree; Save-Machine $machine
            $receipt=Write-W04Phase $C $D 'saved' "intent=$intent`nchild=$child`ntree=$tree`n$working`nsaved=$saved`n"
            $turnoff=Write-W04Phase $C $D 'poweroff-intent' "saved=$receipt`n"
            if ($machine.state -ceq 'Saved') { Event $n 'remove-working-save' } else { Event $n 'turnoff' }
            $machine.state='Off'; Save-Machine $machine
            $null=Write-W04Phase $C $D 'poweroff' "intent=$turnoff`nchild=$child`ntree=$tree`nobserved=$([datetime]::UtcNow.Ticks)`n"
        }
        VerifyOff {
            $start=[Diagnostics.Process]::GetCurrentProcess().StartTime.ToUniversalTime().Ticks
            Check ($VerifierSandbox -and $D.ApplyPid -ne $PID -and $start -gt $D.Observed) 'verifier is not fresh'
            Check ($machine.state -ceq 'Off' -and $machine.parent -ceq $D.SavedChild -and $machine.tree -ceq $D.SavedTree) 'verifier did not observe retained Off machine'
            $null=Write-W04Phase $C $D 'off' "poweroff=$($D.PowerHash)`nchild=$($machine.parent)`ntree=$($machine.tree)`npid=$PID`nstart=$start`nverified=$([datetime]::UtcNow.Ticks)`n"
            Event $n 'verify-off'
        }
        Boot {
            Check ($machine.state -ceq 'Off' -and $machine.parent -ceq $D.SavedChild -and $machine.tree -ceq $D.SavedTree) 'cold boot without retained Off machine'
            $mount=Write-W04Phase $C $D 'boot-intent' "off=$($D.OffHash)`n"
            Event $n 'mount'; $machine.media=$D.Row.Sha256; Save-Machine $machine
            $start=Write-W04Phase $C $D 'start-intent' "mount=$mount`n"
            Event $n 'start'; $machine.state='Running'; $machine.run=$D.Row.Run
            $body="intent=$start`nchild=$($machine.parent)`ntree=$($machine.tree)`n"
            foreach ($at in 1,5,15) {
                $path=Join-Path $C.Root "$($D.Row.Run).console-$at.png"
                $frame=Put-Frame $path "Fixture row $n at ${at}s: $($D.Row.Observation)"
                Event $n "capture-$at"; $body+="frame$at=$frame`n"
            }
            $machine.frame=$frame; $machine.boot=Write-W04Phase $C $D 'boot' $body; Save-Machine $machine
        }
        default { throw "Non-effect decision dispatched to bench: $($D.Action)" }
    }
}

function Step([switch]$OnlyVerify) {
    $c=Open-Scenario
    try { return Invoke-W04InvestigationStep $c -VerifyOff:$OnlyVerify }
    finally { foreach ($file in $c.Handles) { $file.Dispose() } }
}
function Expect-Idle([string]$Action) {
    $before=Get-EffectsState; $d=Step
    Check ($d.Action -ceq $Action) "expected $Action, got $($d.Action)"
    Check ((Get-EffectsState) -ceq $before) "$Action is not side-effect free"
}
function Expect-Phase([int]$Slot,[string]$Phase) {
    $d=Step
    Check ($d.Action -ceq 'Advanced' -and $d.Slot -eq $Slot -and $d.Phase -ceq $Phase) "expected slot $Slot $Phase only"
}
function Drive-Slot([int]$Slot) {
    Expect-Phase $Slot Preserve
    Expect-Idle VerifyOff
    Expect-Idle VerifyOff   # Two ordinary foreground opens cannot turn off twice or verify themselves.
    & (Join-Path $PSHOME 'powershell.exe') -NoLogo -NoProfile -NonInteractive -File $PSCommandPath -VerifierSandbox $sandbox
    if ($LASTEXITCODE -ne 0) { throw "Fresh verifier failed for slot $Slot" }
    Must-Refuse { Step -OnlyVerify } 'second verification of the same Off' 'no pending.*verification'
    Expect-Phase $Slot Boot
    Expect-Idle NeedReview
    Expect-Idle NeedReview  # A completed boot is never its own review.
}
function New-Candidate([int]$Slot,[string]$PriorBoot,[string]$Observation) {
    $run=[guid]::NewGuid().ToString('N')
    $bytes="isolated W04 guest bytes: synthetic revision $Slot`n"
    $iso=Get-WindowsCampaignLineHash @($bytes.TrimEnd("`n"))
    $commit=([string]$Slot)*40
    $descriptor="w04-candidate-v1`nslot=$Slot`ntrial=$(170+$Slot-1)`nrun=$run`ngate=W04`nissue=219`ncommit=$commit`niso=$iso`npriorBoot=$PriorBoot`nobservation=$Observation`n"
    return @{Run=$run; Iso=$iso; Media=(Join-Path $root "media\$iso.iso"); Bytes=$bytes; Path=(Join-Path $root "candidate-$Slot.txt"); Text=$descriptor; Commit=$commit}
}
function Review([int]$Slot,$Candidate) {
    $boot=Get-Digest (Join-Path $root "slot-$Slot.boot")
    $frame=Get-Digest (Join-Path $root "$($Candidate.Run).console-15.png")
    return "w04-review-v1`nplan=$(Get-Digest $planPath)`nslot=$Slot`nrun=$($Candidate.Run)`nboot=$boot`nframe=$frame`nreviewer=fixture-manager`ndisposition=iterate`nevidence=none`n"
}

if ($VerifierSandbox) {
    $result=Step -OnlyVerify
    Check ($result.Action -ceq 'Advanced' -and $result.Phase -ceq 'VerifyOff') 'fresh observer did not verify Off'
    return
}

try {
    foreach ($dir in $legacy,$lane,$sessionRoot,(Join-Path $root 'media'),(Join-Path $ops 'evidence')) { $null=[IO.Directory]::CreateDirectory($dir) }
    Put $tracePath ''; Put $ownerReads ''
    $names='Invoke-W04Investigation.ps1','W04InvestigationLedger.ps1','W04InvestigationBench.ps1','Invoke-WindowsBootCampaign.ps1','WindowsBootCampaign.ps1','HvConsole.ps1'
    $manifest=foreach ($name in $names) {
        $dest=Join-Path $root $name
        [IO.File]::Copy((Join-Path $lab $name),$dest)
        "$(Get-Digest $dest)  $name"
    }
    $manifestPath=Join-Path $root 'code.manifest'; Put $manifestPath (($manifest -join "`n")+"`n")
    $board=@{milestone='windows-10-l2';benches=@{A=@{held=$false;release="windows-10-l2 campaign=$campaignId bench=A w04-investigation"};B=@{held=$true;release='B held'}};
        gates=@{W04=$wcKernel;W05=$wcInstalled};admissions=@{'219'=@{gate='W04';observation=$wcKernel}}}
    $boardText=ConvertTo-Json $board -Depth 5 -Compress; Put $boardPath $boardText
    $priorRun=[guid]::NewGuid().ToString('N'); $priorParent=[guid]::NewGuid().ToString('D')
    $priorFramePath=Join-Path $legacy "$priorRun.console-15.png"
    $priorFrame=Put-Frame $priorFramePath 'Fixture: original stopped diagnostic'
    $priorMedia=Get-WindowsCampaignLineHash @('fixture predecessor DVD'); $priorDvd=Join-Path $legacy "$priorMedia.iso"
    Put $priorDvd "fixture predecessor DVD`n"
    $priorReceipt=Join-Path $legacy "$priorRun.boot.json"
    Put $priorReceipt (ConvertTo-Json @{run=$priorRun;media=$priorMedia;vm=$wcVm;parent=$priorParent;frame=$priorFrame;state='Running'} -Compress)
    $source=@{Run=$priorRun;Boot=(Get-Digest $priorReceipt);Frame=$priorFrame;Media=$priorMedia;Parent=$priorParent;
        Tree=(Get-WindowsCampaignLineHash @("$priorParent||off"));DvdPath=$priorDvd;FramePath=$priorFramePath}
    $source | Export-Clixml -LiteralPath (Join-Path $legacy 'source.xml')
    Save-Machine @{state='Running';run=$priorRun;boot=$source.Boot;frame=$priorFrame;media=$priorMedia;parent=$priorParent;tree=$source.Tree}

    $issued=[datetime]::UtcNow.AddMinutes(-1).ToString("yyyy-MM-ddTHH:mm:ssZ")
    $expires=[datetime]::UtcNow.AddHours(1).ToString("yyyy-MM-ddTHH:mm:ssZ")
    $planLines=@('w04-investigation-v2',"campaign=$campaignId",'bench=A',"vm=$wcVm",'issue=219','gate=W04',"expires=$expires",'attempts=2','firstTrial=170',
        "sourceRun=$priorRun","sourceBoot=$($source.Boot)","sourceFrame=$priorFrame","sourceMedia=$priorMedia","sourceParent=$priorParent","sourceTree=$($source.Tree)",
        "manifest=$(Get-Digest $manifestPath)","policy=$(Get-Digest $boardPath)")
    $planText=($planLines -join "`n")+"`n"; Put $planPath $planText
    $planHash=Get-Digest $planPath
    $owner=@{id=$grantSelector;body=(Get-W04Plan $planPath).OwnerText;author_association='OWNER';user=@{login='kuro1337WStuff'};
        issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$grantSelector";created_at=$issued;updated_at=$issued}
    $owner | Export-Clixml -LiteralPath (Join-Path $sandbox 'owner.xml')
    Put (Join-Path $root 'grant.id') ([string]$grantSelector)
    Put $planPath $planText.Replace('bench=A','bench=B')
    Must-Refuse { Open-Scenario -Online } 'wrong bench' 'A/#219/W04'
    Check ([IO.File]::ReadAllText($ownerReads) -ceq '') 'wrong bench consulted owner'
    Put $planPath $planText
    $activated=Open-Scenario -Online
    try { Check ((Invoke-W04InvestigationStep $activated).Action -ceq 'NeedCandidate') 'activate before either ISO exists' }
    finally { foreach ($file in $activated.Handles) { $file.Dispose() } }
    $activationPin=Get-Digest (Join-Path $root 'campaign.activation')
    Expect-Idle NeedCandidate
    Must-Refuse { Open-Scenario -Online } 'second activation' 'pristine|spent'
    $orphan=Join-Path $root "$priorRun.console-5.png"; Put $orphan 'unbound capture'
    Must-Refuse { Step } 'capture with no owning row' 'unexpected|orphan'
    Remove-Fixture $orphan

    $one=New-Candidate 1 $source.Boot 'Fixture diagnostic A'
    Put $one.Media $one.Bytes
    Put $one.Path $one.Text.Replace('gate=W04','gate=W05').Replace('issue=219','issue=263')
    Must-Refuse { Step } 'candidate outside W04 and issue 219' 'out-of-scope candidate'
    Put $one.Path $one.Text
    Put $one.Media 'wrong bytes at the advertised content address'
    Must-Refuse { Step } 'unbound candidate ISO' 'media digest'
    Put $one.Media $one.Bytes

    # The live, already-open authority must notice all three vetoes. Merely
    # reopening after each would not test the foreground controller boundary.
    $live=Open-Scenario
    try {
        $stop=Join-Path $ops 'STOP'; Put $stop 'fixture veto'
        Must-Refuse { Invoke-W04InvestigationStep $live } 'local STOP' 'STOP|revocation'
        Remove-Fixture $stop
        Put $boardPath ($boardText+"`n")
        Must-Refuse { Invoke-W04InvestigationStep $live } 'changed board bytes' 'board changed'
        Put $boardPath $boardText
        $live.Remaining=[timespan]::Zero   # Elapsed monotonic cutoff without sleeping or changing system time.
        Must-Refuse { Invoke-W04InvestigationStep $live } 'elapsed lease' 'lease.*not current|expired'
    } finally { foreach ($file in $live.Handles) { $file.Dispose() } }
    Drive-Slot 1
    $firstState=ConvertFrom-Json ([IO.File]::ReadAllText($statePath))
    Check ($firstState.state -ceq 'Running' -and $firstState.run -ceq $one.Run -and $firstState.media -ceq $one.Iso) 'first diagnostic not retained'
    $reviewPath=Join-Path $root 'review-1.txt'; $review=Review 1 $one
    Put $reviewPath $review.Replace("run=$($one.Run)","run=$priorRun")
    Must-Refuse { Step } 'review of a different run' 'review not attributed'
    Put $reviewPath $review.Replace("frame=$($firstState.frame)","frame=$priorFrame")
    Must-Refuse { Step } 'review of a different terminal' 'review not attributed'
    Put $reviewPath $review
    Expect-Idle NeedCandidate

    # Manager selects a new build based on the actual boot/frame, only after
    # the exact iterate review. No extra issue comment, plan, or activation.
    $two=New-Candidate 2 $firstState.boot 'Fixture revised diagnostic B'
    Check ($one.Commit -cne $two.Commit -and $one.Iso -cne $two.Iso) 'second candidate did not change build and ISO'
    Put $two.Media $two.Bytes
    Put $two.Path $two.Text.Replace("priorBoot=$($firstState.boot)","priorBoot=$($source.Boot)")
    Must-Refuse { Step } 'revision based on stale diagnostic' 'stale.*candidate'
    Put $two.Path $two.Text
    # A host shutdown saved the first terminal before any second-slot intent.
    $firstState.state='Saved'; Save-Machine $firstState
    Drive-Slot 2
    $secondState=ConvertFrom-Json ([IO.File]::ReadAllText($statePath))
    Check ($secondState.state -ceq 'Running' -and $secondState.run -ceq $two.Run -and $secondState.media -ceq $two.Iso) 'second run did not use the revised media'
    Put (Join-Path $root 'review-2.txt') (Review 2 $two)
    Expect-Idle Exhausted
    Expect-Idle Exhausted
    $three=New-Candidate 3 $secondState.boot 'Out of budget'
    Put $three.Media $three.Bytes; Put $three.Path $three.Text
    Must-Refuse { Step } 'third candidate on a two-attempt lease' 'unexpected|future artifact|budget'
    $trace=foreach ($n in 1,2) {
        $transition=if ($n -eq 1) { 'turnoff' } else { 'remove-working-save' }
        foreach ($effect in 'dispatch-Preserve','checkpoint',$transition,'dispatch-VerifyOff','verify-off','dispatch-Boot','mount','start','capture-1','capture-5','capture-15') { "${n}:$effect" }
    }
    Check ((Get-Trace) -ceq (($trace -join "`n")+"`n")) 'wrong retention, independent verification, boot or capture order/count'
    Check ([IO.File]::ReadAllText($ownerReads) -ceq "$grantSelector`n") 'expected exactly one online owner read across both builds and all processes'
    Check ((Get-Digest $planPath) -ceq $planHash -and (Get-Digest (Join-Path $root 'campaign.activation')) -ceq $activationPin) 'plan or activation changed'
    'PASS: one fixture owner decision, two post-activation builds, fresh verification and bounded offline re-entry; no real VM or guest result.'
} finally { [IO.Directory]::Delete($sandbox,$true) }
