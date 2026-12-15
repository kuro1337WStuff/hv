#Requires -Version 5.1
# No installed paths, network, Hyper-V, or real approvals. Fixture source is a
# completed protected-store-format Post155 row, not a stubbed Source object.
$ErrorActionPreference='Stop'; Set-StrictMode -Version Latest
$lab=Split-Path -Parent $PSScriptRoot
. (Join-Path $lab 'WindowsBootCampaign.ps1')
. (Join-Path $lab 'W04InvestigationLedger.ps1')
$top=[IO.Directory]::CreateDirectory((Join-Path ([IO.Path]::GetTempPath()) ('w04-ledger-'+[guid]::NewGuid().ToString('N')))).FullName
$stores=[IO.Directory]::CreateDirectory((Join-Path $top 'stores')).FullName
$legacy=[IO.Directory]::CreateDirectory((Join-Path $top 'legacy')).FullName
$utf8=[Text.UTF8Encoding]::new($false,$true); $sessions=[Collections.Generic.List[object]]::new()
$issue=[datetimeoffset]::UtcNow.AddMinutes(-3); $cutoff=$issue.AddDays(90); $queries=0; $veto=$false; $rowVeto=$false
function Check([bool]$Ok,[string]$Message) { if (!$Ok) { throw $Message } }
function Reject([scriptblock]$Body,[string]$Pattern) { try { $null=& $Body } catch { if ($_.Exception.Message -notmatch $Pattern) { throw }; return }; throw "Missing refusal: $Pattern" }
function Test-PathBoundary([string]$Path) { if (![IO.Path]::GetFullPath($Path).StartsWith($top+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Not in sandbox.' } }
function Assert-WindowsCampaignProtection([string]$Path,[string]$Root) { Test-PathBoundary $Path; Test-PathBoundary $Root; Assert-WindowsCampaignPlainPath $Path }
function Put([string]$Path,[string]$Data) { Test-PathBoundary $Path; [IO.File]::WriteAllText($Path,$Data,$utf8) }
function Digest([string]$Path) { Test-PathBoundary $Path; return (Get-FileHash -LiteralPath $Path).Hash.ToLowerInvariant() }
function Stamp([datetimeoffset]$Time) { return $Time.UtcDateTime.ToString('yyyy-MM-ddTHH:mm:ssZ') }
function Get-W04CampaignRoot([string]$Campaign) { if ($Campaign -cnotmatch "\A$wcRun\z") { throw 'Bad ID' }; Join-Path $stores $Campaign }
function Get-Post155Root { return $legacy }
function Get-Post154Roots { return @{Next=$legacy} }
function Read-WindowsCampaignOwnerComment([long]$Id) {
    $script:queries++; if ($Id -notin 8300000002L,8300000003L) { throw 'Wrong lookup' }
    return @{id=$Id;user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';
        html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$Id";body=$script:owner;created_at=(Stamp $issue);updated_at=(Stamp $issue)}
}
function Open-Context([string]$Root) {
    $c=Get-W04Plan (Join-Path $Root 'campaign.plan'); $c.Root=$Root; $c.Handles=[Collections.Generic.List[IDisposable]]::new()
    $c.CheckVeto={param($ctx) if ($script:veto) { throw 'test STOP' }}
    $c.CheckRowVeto={param($ctx,$row) if (!$row.Run -or $script:rowVeto) { throw 'test lane veto' }}
    $sessions.Add($c); return $c
}
function Close-Context($C) { foreach ($handle in $C.Handles) { $handle.Dispose() }; $C.Handles.Clear() }
function New-Context([int]$Budget=2,[datetimeoffset]$End=$cutoff,[int]$Version=1) {
    $id=[guid]::NewGuid().ToString('N'); $root=Get-W04CampaignRoot $id
    $null=[IO.Directory]::CreateDirectory((Join-Path $root 'media'))
    Put (Join-Path $root 'code.manifest') 'manifest checked by foreground entry'; $manifest=Digest (Join-Path $root 'code.manifest')
    Put (Join-Path $root 'grant.id') '8300000002'
    $lines="w04-investigation-v$Version","campaign=$id",'bench=A',"vm=$wcVm",'issue=219','gate=W04',"expires=$(Stamp $End)","attempts=$Budget",'firstTrial=157',
        "sourceRun=$srcRun","sourceBoot=$srcBoot","sourceFrame=$srcFrame","sourceMedia=$srcMedia","sourceParent=$srcChild",('sourceTree='+('3'*64)),"manifest=$manifest",('policy='+('4'*64))
    Put (Join-Path $root 'campaign.plan') (($lines -join "`n")+"`n"); return Open-Context $root
}
function Add-Candidate($C,[string]$Prior=$C.SourceBoot) {
    $pin=Get-WindowsCampaignLineHash @('candidate bytes'); Put (Join-Path $C.Root "media\$pin.iso") "candidate bytes`n"
    $text="w04-candidate-v1`nslot=1`ntrial=157`nrun=$('c'*32)`ngate=W04`nissue=219`ncommit=$('d'*40)`niso=$pin`npriorBoot=$Prior`nobservation=Measure kernel entry`n"
    Put (Join-Path $C.Root 'candidate-1.txt') $text
}
try {
    # The fixture ID inventory is local test data, not a new production pin.
    $ids=@((1..25 | ForEach-Object { '00000000-0000-0000-0000-{0:d12}' -f $_ })) + $wc155Child
    $wc155Ids=Get-WindowsCampaignLineHash $ids
    $srcRun='b'*32; $srcChild='11111111-1111-1111-1111-111111111111'; $srcMedia=Get-WindowsCampaignLineHash @('old DVD')
    $null=[IO.Directory]::CreateDirectory((Join-Path $legacy 'media')); Put (Join-Path $legacy "media\$srcMedia.iso") "old DVD`n"
    $lp=@($wcPost155,('campaign='+('a'*32)),'bench=A',"vm=HV-SVM-L1-A:$wcVm","expires=$(Stamp $issue.AddHours(1))",('manifest='+('1'*64)),('policy='+('2'*64)),
        "parent=$wc155Child",('ids='+($ids -join ',')),"dvd=protected-155 $wcDevice","row=156 $srcRun 219 W04 $srcMedia")
    Put (Join-Path $legacy 'campaign.plan') (($lp -join "`n")+"`n")
    $old=Get-WindowsCampaignPlan (Join-Path $legacy 'campaign.plan'); $old.Root=$legacy; $old.GrantId=8300000001L
    Put (Join-Path $legacy 'grant.id') ([string]$old.GrantId); Put (Join-Path $legacy 'campaign.activation') (Get-Post155Activation $old $issue.AddHours(-1))
    Put (Join-Path $legacy 'campaign.bound') (Get-WindowsCampaignBinding $old); Put (Join-Path $legacy "$srcRun.intent") (Get-WindowsCampaignIntent $old $old.Rows[0] none)
    $frames=@(); $now=$issue.AddSeconds(-10).UtcDateTime.ToString('o')
    foreach ($t in 1,5,15) {
        $name="$srcRun.console-$t.png"; Put (Join-Path $legacy $name) "synthetic attributed frame $t"; $srcFrame=Digest (Join-Path $legacy $name)
        $frames+=@{file=$name;utc=$now;sha256=$srcFrame}
    }
    $effects=@()
    foreach ($phase in 'checkpoint','mount','firmware','started','boot') {
        $data=@{parent=$wc155Child;child=$srcChild}
        if ($phase -cin 'started','boot') { $data.startUtc=$now; $data.state='Running' }
        if ($phase -ceq 'boot') { $data.iso="$srcMedia.iso"; $data.console=$frames }
        $p=Join-Path $legacy "$srcRun.$phase.json"; Put $p (ConvertTo-Json -Depth 5 -Compress -InputObject @{trial=156;run=$srcRun;vm=$wcVm;media=$srcMedia;phase=$phase;utc=$now;data=$data})
        if ($phase -cne 'boot') { $effects+=Digest $p } else { $srcBoot=Digest $p }
    }
    Put (Join-Path $legacy "$srcRun.complete") ("windows-10-l2-complete-v1 $(Digest (Join-Path $legacy "$srcRun.intent")) Observed $srcBoot $($effects -join ' ')`n")
    Reject { New-Context 1 } 'budget'; Reject { New-Context 257 } 'budget'
    $wide=New-Context 256; $owner=$wide.OwnerText; Open-W04Activation $wide -Activate
    Check ($queries -eq 1 -and $wide.MaxAttempts -eq 256) 'wide bounded task required more than one online decision'
    $late=New-Context 2 $cutoff.AddSeconds(1); $owner=$late.OwnerText; Reject { Open-W04Activation $late -Activate } '90-day'
    Check (![IO.File]::Exists((Join-Path $late.Root 'campaign.activation'))) 'overlong grant was persisted'
    $c=New-Context; $owner=$c.OwnerText+' '; Reject { Open-W04Activation $c -Activate } 'owner decision'
    $owner=$c.OwnerText; Open-W04Activation $c -Activate; $q=$queries
    Reject { Open-W04Activation $c -Activate } 'pristine'; Check ($queries -eq $q) 'spent activation contacted network'
    $d=Get-W04Decision $c; Check ($d.Action -ceq 'NeedCandidate' -and $d.Source.Parent -ceq $srcChild -and $d.Source.Frame -ceq $srcFrame -and $d.Source.Media -ceq $srcMedia) 'wrong historical source'
    $veto=$true; Reject { Get-W04Decision $c } 'STOP'; $veto=$false
    Add-Candidate $c; $d=Get-W04Decision $c; Check ($d.Action -ceq 'Preserve' -and $d.Slot -eq 1 -and $d.Row.Trial -eq 157) 'new candidate did not bind'
    $rowVeto=$true; Reject { Assert-W04Authority $c } 'lane veto'; $rowVeto=$false
    # A pinned input cannot be replaced or corrupted under the active foreground process.
    Reject { Put (Join-Path $c.Root 'candidate-1.txt') 'modified' } 'used by another process|sharing|denied'
    $orphan=Join-Path $c.Root 'slot-2.off'; Put $orphan 'unattributed'; Reject { Get-W04Decision $c } 'future artifact'; [IO.File]::Delete($orphan)
    $null=Write-W04Phase $c $d 'preserve-intent' "live=$('a'*64)`nexpectedSaved=$('b'*64)`npid=1`n"
    Reject { Write-W04Phase $c $d 'preserve-intent' 'replacement' } 'exist|used by another process'; Reject { Get-W04Decision $c } 'never replay'
    Close-Context $c; $again=Open-Context $c.Root; Open-W04Activation $again; Reject { Get-W04Decision $again } 'never replay'; Check ($q -eq $queries) 'offline resume used HTTP'
    $again.Remaining=[timespan]::Zero; Reject { Assert-W04Authority $again } 'not current'
    $bad=New-Context; $owner=$bad.OwnerText; Open-W04Activation $bad -Activate; Add-Candidate $bad ('f'*64); Reject { Get-W04Decision $bad } 'Stale'
    $broken=New-Context; $owner=$broken.OwnerText; Put (Join-Path $broken.Root 'campaign.activation') 'partial'; Reject { Open-W04Activation $broken } 'partial'; Reject { Open-W04Activation $broken -Activate } 'pristine'
    # An entirely separate lease can select an intact, sealed investigation
    # terminal. Simulated receipt writers below do not operate any provider.
    $prior=New-Context; $owner=$prior.OwnerText; Open-W04Activation $prior -Activate; Add-Candidate $prior
    $d=Get-W04Decision $prior; $live='a'*64; $plane='b'*64; $tree='c'*64; $child='22222222-2222-2222-2222-222222222222'
    $h=Write-W04Phase $prior $d preserve-intent "live=$live`nexpectedSaved=$plane`npid=1`n"
    $h=Write-W04Phase $prior $d saved "intent=$h`nchild=$child`ntree=$tree`nlive=$live`nsaved=$plane`n"
    $h=Write-W04Phase $prior $d poweroff-intent "saved=$h`n"; $at=[datetime]::UtcNow.AddSeconds(-5).Ticks
    $h=Write-W04Phase $prior $d poweroff "intent=$h`nchild=$child`ntree=$tree`nobserved=$at`n"
    $d=Get-W04Decision $prior; Check ($d.Action -ceq 'VerifyOff') 'fresh verification not required'
    $h=Write-W04Phase $prior $d off "poweroff=$h`nchild=$child`ntree=$tree`npid=2`nstart=$($at+1)`nverified=$($at+2)`n"
    $d=Get-W04Decision $prior; Check ($d.Action -ceq 'Boot') 'verified Off did not bind'
    $h=Write-W04Phase $prior $d boot-intent "off=$h`n"; $h=Write-W04Phase $prior $d start-intent "mount=$h`n"
    $body="intent=$h`nchild=$child`ntree=$tree`n"
    foreach ($t in 1,5,15) {
        $p=Join-Path $prior.Root "$($d.Row.Run).console-$t.png"; Put $p "fixture frame $t"; $body+="frame$t=$(Digest $p)`n"
    }
    $h=Write-W04Phase $prior $d boot $body; $d=Get-W04Decision $prior
    Check ($d.Action -ceq 'NeedReview' -and $d.CompletedSource.Boot -ceq $h) 'boot alone must not pass W04'
    # A v2 successor must still replay the actual sealed v1 history, and cannot
    # recast its own saved-source authority as a v1 grant or receipt.
    $roll=New-Context -Version 2; $pp=Join-Path $roll.Root 'campaign.plan'; $text=[IO.File]::ReadAllText($pp)
    foreach ($pair in @(
        @('sourceRun',$d.CompletedSource.Run),@('sourceBoot',$h),@('sourceMedia',$d.Row.Sha256),
        @('sourceParent',$child),@('sourceFrame',$d.CompletedSource.Frame),@('sourceTree',$tree),@('firstTrial','158'))) {
        $text=[regex]::Replace($text,("(?m)^"+$pair[0]+"=.*$"),($pair[0]+'='+$pair[1]))
    }
    Put $pp $text; Put (Join-Path $roll.Root 'grant.id') '8300000003'; $roll=Open-Context $roll.Root; $owner=$roll.OwnerText
    Reject { Open-W04Activation $roll -Activate } 'not sealed'
    $rv="w04-review-v1`nplan=$($prior.PlanSha256)`nslot=1`nrun=$($d.Row.Run)`nboot=$h`nframe=$($d.CompletedSource.Frame)`nreviewer=fixture`ndisposition=goal`nevidence="
    Put (Join-Path $prior.Root 'review-1.txt') ($rv+('0'*64)+"`n")
    Reject { Get-W04Decision $prior } 'guest transcript'
    # Replace only the fixture's deliberately invalid review, after all sandbox
    # handles (including the failed handoff's read locks) have been released.
    Close-Context $roll; Close-Context $prior
    Put (Join-Path $prior.Root 'review-1.txt') ($rv.Replace('disposition=goal','disposition=hold')+"none`n")
    $roll=Open-Context $roll.Root; Open-W04Activation $roll -Activate
    $next=Get-W04Decision $roll; Check ($next.Action -ceq 'NeedCandidate' -and $next.Source.Boot -ceq $h -and $next.Source.Tree -ceq $tree) 'new task did not resolve sealed predecessor'
    $wrong=New-Context -Version 2; $owner=$wrong.OwnerText.Replace('INVESTIGATION v2:', 'INVESTIGATION v1:')
    Reject { Open-W04Activation $wrong -Activate } 'owner decision'
    # The working save might already be gone. A new process must not infer Off
    # or issue a second removal from a saved receipt and an intent alone.
    $partial=New-Context -Version 2; $owner=$partial.OwnerText; Open-W04Activation $partial -Activate; Add-Candidate $partial
    $d=Get-W04Decision $partial
    $h=Write-W04Phase $partial $d preserve-intent "savedSource=$plane`nexpectedSaved=$plane`npid=1`n"
    $h=Write-W04Phase $partial $d saved "intent=$h`nchild=$child`ntree=$tree`nsavedSource=$plane`nsaved=$plane`n"
    $null=Write-W04Phase $partial $d poweroff-intent "saved=$h`n"
    Close-Context $partial; $reopened=Open-Context $partial.Root; Open-W04Activation $reopened
    Reject { Get-W04Decision $reopened } 'never replay'
    foreach ($version in 1,2) {
        $badSave=New-Context -Version $version; $owner=$badSave.OwnerText; Open-W04Activation $badSave -Activate; Add-Candidate $badSave
        $d=Get-W04Decision $badSave
        $current=if ($version -eq 1) { $plane } else { $live }
        $h=Write-W04Phase $badSave $d preserve-intent "savedSource=$current`nexpectedSaved=$plane`npid=1`n"
        $h=Write-W04Phase $badSave $d saved "intent=$h`nchild=$child`ntree=$tree`nsavedSource=$current`nsaved=$plane`n"
        $h=Write-W04Phase $badSave $d poweroff-intent "saved=$h`n"
        $null=Write-W04Phase $badSave $d poweroff "intent=$h`nchild=$child`ntree=$tree`nobserved=$at`n"
        $why=if ($version -eq 1) { 'disconnected.*preserve-intent' } else { 'differs from the predicted rollback' }
        Reject { Get-W04Decision $badSave } $why
    }
    foreach ($ctx in $sessions) { Close-Context $ctx }
    Put (Join-Path $legacy "$srcRun.complete") 'incomplete'; $fresh=New-Context; $owner=$fresh.OwnerText
    Reject { Open-W04Activation $fresh -Activate } 'completed protected row'
    Check (![IO.File]::Exists((Join-Path $fresh.Root 'campaign.activation'))) 'broken historical source minted authority'
} finally {
    foreach ($ctx in $sessions) { Close-Context $ctx }; [IO.Directory]::Delete($top,$true)
}
'PASS: native W04 investigation ledger and historical-source fixtures; no bench, network or real grant.'
