#Requires -Version 5.1
# Ordinary host only. All selections, receipts, decisions and transcripts below
# belong to a private throwaway fixture. No Hyper-V, network or live board access.
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$lab=Split-Path -Parent $PSScriptRoot
. (Join-Path $lab 'WindowsBootCampaign.ps1')
$temp=[IO.Directory]::CreateDirectory((Join-Path ([IO.Path]::GetTempPath()) ('hv-campaign-controls-'+[guid]::NewGuid().ToString('N')))).FullName
$utf8=[Text.UTF8Encoding]::new($false,$true)
$fixtureId=8000000500L
$parentId='aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa'
$loaderPin='d4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98'
$returnPin='d4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e'
$fixtureIssued=[datetimeoffset]::UtcNow.AddMinutes(-1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
$fixtureExpires=[datetimeoffset]::UtcNow.AddHours(1).ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
$post155Parent='1fe1ebba-e245-4e6f-bf23-bc9c1e4786d9'
$post155Dvd='06272053c598cf359b86e36208fa206dc07d2e02829bd259ccb4d254bb3d73d6'
# These are public history, not a cache, approval, or purported Off receipt.
$post155Ids=@(
    '009c7358-17ce-438b-81a0-cd27ca68ca19','0207180f-0daf-4819-a476-c9defea58d9d',$post155Parent,
    '21280e98-fbc9-476c-bf88-a1dee93f81cd','4739bf01-7636-4769-9692-0a093937b8c9','4bdb3b05-c089-4bde-8485-4afdc0cdf748',
    '4d63d1cf-0e01-4815-bc88-b9361456b8aa','55562d4f-b3a0-462f-a0c6-48b48c6bb02f','5a21cf57-912e-497e-9cc8-a8f0bd9a76c5',
    '60fa598d-3424-4bb3-b9ee-1c96d3cab1a5','7102c8c3-4c2b-49f2-8faa-ae795d910448','74170909-a42b-429f-9008-dc9b0ff40aa6',
    '7d366a5e-7727-4fa9-a1e1-a1e2bd7cd644','8312e5e6-56d6-4767-ba83-a016a6c72e72','832df5c0-682d-4529-9236-27119ed80f76',
    '84323afa-d57d-4ba3-8922-2fe2449bb064','8753393d-52d2-4c57-a0e9-0fbcd42b66ab','92c2c656-8364-4eb6-90ec-0170b3a16ae1',
    'b08f185f-4e1e-4f04-a643-ffe747384077','b81fb187-74aa-4c4b-93d0-33dd456bc783','c17bd829-be23-45d4-b2b9-f251fe77ad6f',
    'd3b0fc45-b4ac-4b0b-a461-9bd6f08378c0','e9f3b920-056c-4b07-bad8-23e6e973fe48','f309b97c-6c45-487e-86aa-8f7147bcecbb',
    'f99d1bc6-5030-42ca-ac09-e2c4a33620c6','fb96cd1b-4f79-4fdb-a562-d046f0158f4b')
$post155Root=Join-Path $temp 'not-selected'
$transportCount=0
$offlineOnly=$false

function Check([bool]$Ok,[string]$Why) { if (!$Ok) { throw "Fixture check failed: $Why" } }
function Refuses([scriptblock]$Action,[string]$Reason) {
    try { $null=& $Action } catch {
        if ($Reason -and !$_.Exception.Message.Contains($Reason)) { throw "Unexpected refusal (expected '$Reason'): $($_.Exception.Message)" }
        return
    }; throw "Missing refusal: $Reason"
}
function Assert-FixturePath([string]$Path) {
    if (![IO.Path]::GetFullPath($Path).StartsWith($temp+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Fixture cannot touch paths outside its disposable directory.' }
}
function Put([string]$Path,[string]$Data) { Assert-FixturePath $Path; [IO.File]::WriteAllText($Path,$Data,$utf8) }
function Remove-FixtureFile([string]$Path) { Assert-FixturePath $Path; [IO.File]::Delete($Path) }
function Fixture-Digest([string]$Path) { Assert-FixturePath $Path; return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
# Compare names and bytes, including absent receipts, the grant selector, and
# scoped STOPs. The simulated owner record must also survive review unchanged.
function Get-FixtureState($F) {
    $files=foreach ($dir in $F.root,$F.ops) {
        Assert-FixturePath $dir
        foreach ($file in (Get-ChildItem -LiteralPath $dir -Recurse -Force | Sort-Object FullName)) {
            if ($file.PSIsContainer) { "directory $($file.FullName)" } else { "$($file.FullName) $(Fixture-Digest $file.FullName)" }
        }
    }
    return (($files -join "`n")+"`n"+(ConvertTo-Json $fixtureGrant -Depth 4 -Compress))
}
function Open-Fixture($F,[switch]$Activate) {
    return Open-WindowsBootCampaign $F.root $F.board $F.ops $F.pin $wcVm ([Collections.Generic.List[IO.Stream]]::new()) -Activate:$Activate
}
function Assert-FixtureVeto($F,$C,[string]$Case) {
    $before=Get-FixtureState $F
    Refuses { Open-Fixture $F } ''
    Check ((Get-FixtureState $F) -ceq $before) "$Case survives open without spending"
    Refuses { Get-WindowsCampaignDecision $C } ''
    Check ((Get-FixtureState $F) -ceq $before) "$Case survives live decision without spending"
}
function New-Fixture([int]$Count,[bool]$Installed,[switch]$Held,[string]$Issued=$fixtureIssued,[string]$Expires=$fixtureExpires,[switch]$Post155) {
    $base=Join-Path $temp ([guid]::NewGuid().ToString('N')); $f=@{root=(Join-Path $base 'protected');ops=(Join-Path $base 'operations')}
    $null=[IO.Directory]::CreateDirectory($f.root); $null=[IO.Directory]::CreateDirectory($f.ops)
    $f.board=Join-Path $f.ops 'windows_l2.json'; $campaign=[guid]::NewGuid().ToString('N'); $manifest=''
    $scripts=@($wcScripts); $schema='windows-10-l2-campaign-v2'; $scope='bounded-post-149'
    $baseParent=$parentId; $ids=$parentId; $dvd="loader $loaderPin"; $last=149
    if ($Post155) {
        $script:post155Root=$f.root
        $scripts+='Post155Terminal.ps1'; $schema='windows-10-l2-post155-campaign-v1'; $scope='bounded-post-155'
        $baseParent=$post155Parent; $ids=$post155Ids -join ','; $dvd="protected-155 $post155Dvd"; $last=155
        $media=[IO.Directory]::CreateDirectory((Join-Path $f.root 'media')).FullName
    }
    foreach ($name in $scripts) {
        $path=Join-Path $f.root $name; Assert-FixturePath $path; [IO.File]::Copy((Join-Path $lab $name),$path)
        $manifest+=(Fixture-Digest $path)+"  $name`n"
    }
    $mp=Join-Path $f.root 'code.manifest'; Put $mp $manifest
    $f.policy=[ordered]@{milestone='windows-10-l2';benches=@{A=@{held=$Held.IsPresent;release="windows-10-l2 campaign=$campaign bench=A $scope"};B=@{held=$true;release='B remains held'}};
        gates=@{W04=$wcKernel;W05=$wcInstalled};admissions=@{'219'=@{gate='W04';observation=$wcKernel}}}
    if ($Installed) { $f.policy.admissions.Add('263',@{gate='W05';observation=$wcInstalled}) }
    Put $f.board (ConvertTo-Json $f.policy -Depth 5 -Compress)
    $lines=@($schema,"campaign=$campaign",'bench=A',"vm=HV-SVM-L1-A:$wcVm","expires=$Expires",('manifest='+(Fixture-Digest $mp)),('policy='+(Fixture-Digest $f.board)),"parent=$baseParent","ids=$ids","dvd=$dvd")
    for ($i=1;$i -le $Count;$i++) {
        $gate=if ($Installed -and $i -eq $Count) { '263 W05' } else { '219 W04' }
        $pin=[string]$i*64
        if ($Post155) {
            $content="test media $campaign $i"; $pin=Get-WindowsCampaignLineHash @($content)
            Put (Join-Path $media "$pin.iso") "$content`n"
        }
        $lines+='row='+[string]($last+$i)+' '+([string]$i*32)+' '+$gate+' '+$pin
    }
    $f.plan=Join-Path $f.root 'campaign.plan'; $f.bytes=($lines -join "`n")+"`n"; Put $f.plan $f.bytes; $f.pin=Fixture-Digest $f.plan
    $p=Get-WindowsCampaignPlan $f.plan
    $script:fixtureGrant=@{id=$fixtureId;user=@{login='kuro1337WStuff'};author_association='OWNER';issue_url='https://api.github.com/repos/kuro1337WStuff/hv/issues/13';
        html_url="https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$fixtureId";created_at=$Issued;updated_at=$Issued;body=$p.OwnerText}
    Put (Join-Path $f.root 'grant.id') ([string]$fixtureId)
    return $f
}
function Put-FixtureBoot($C,$Row) {
    # Minimal binary captures are only checked as attributed bytes, never as proof.
    $now=[datetime]::UtcNow.ToString('o'); $console=@(); $parent=$parentId
    foreach ($prior in $C.Rows) { if ($prior.run -ceq $Row.run) { break }; $parent=[guid]::ParseExact($prior.run,'N').ToString('D') }
    $phaseData=@{parent=$parent;child=[guid]::ParseExact($Row.run,'N').ToString('D')}
    foreach ($s in 1,5,15) {
        $leaf=$Row.run+'.console-'+$s+'.png'; $path=Join-Path $C.Root $leaf; Assert-FixturePath $path
        [IO.File]::WriteAllBytes($path,[Convert]::FromBase64String('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aXYAAAAAASUVORK5CYII='))
        $console+=@{file=$leaf;utc=$now;sha256=(Fixture-Digest $path)}
    }
    foreach ($phase in 'checkpoint','mount','firmware','started','boot') {
        $data=$phaseData.Clone(); if ($phase -in 'started','boot') { $data.state='Running';$data.startUtc=$now }
        if ($phase -ceq 'boot') { $data.console=$console;$data.iso=$Row.iso }
        $path=Join-Path $C.Root ($Row.run+'.'+$phase+'.json')
        Put $path (ConvertTo-Json -InputObject @{vm=$C.VmId;run=$Row.run;trial=$Row.trial;media=$Row.sha256;phase=$phase;utc=$now;data=$data} -Depth 5 -Compress)
    }
    return Fixture-Digest $path
}
function Put-FixtureReview($C,$Row,[string]$Outcome,[string]$Guest,[string]$Off='yes') {
    $path=Join-Path $C.Root ($Row.run+'.guest'); Put $path $Guest
    $g=Fixture-Digest $path; $done=Fixture-Digest (Join-Path $C.Root ($Row.run+'.complete')); $boot=Fixture-Digest (Join-Path $C.Root ($Row.run+'.boot.json'))
    $now=[datetimeoffset]::UtcNow.ToString("yyyy-MM-dd'T'HH:mm:ss'Z'")
    $record="windows-10-l2-review-v1`nplan=$($C.PlanSha256)`ntrial=$($Row.trial)`nrun=$($Row.run)`nvm=$($C.VmId)`nmedia=$($Row.sha256)`ncompletion=$done`nboot=$boot`nguest=$g`nreviewer=fixture-only`nutc=$now`nresult=$Outcome`norderlyOff=$Off`n"
    Put (Join-Path $C.Root ($Row.run+'.review')) $record
}
function Kernel-Transcript($Row) { return "windows-10-l2-guest-v1`nrun=$($Row.run)`nsource=L2-kernel`nevent=kernel-start-after-loader`nbuild=10.0.19045.1`n" }
function Installed-Transcript($Row) { return "windows-10-l2-guest-v1`nrun=$($Row.run)`nsource=L2-user-process`nboot=cold-installed-not-WinPE-or-Setup`nprocess=GuestWitness.exe`nbuild=10.0.19045.1`nvolume=Volume{12345678-abcd-abcd-abcd-123456789abc}`n" }

try {
    # Production guard must reject ordinary writable storage. The only stand-ins
    # below are the privilege boundary and the remote owner API, never the parser,
    # checked file handles, decision engine or durable state transitions.
    $unsafe=[IO.Directory]::CreateDirectory((Join-Path $temp 'unsafe')).FullName
    Refuses { Assert-WindowsCampaignProtection $unsafe $unsafe } ''
    function Assert-WindowsCampaignProtection([string]$Path,[string]$Root) {
        Assert-FixturePath $Root; Assert-FixturePath $Path; Assert-WindowsCampaignPlainPath $Path
        if ($Path -ine $Root -and !$Path.StartsWith($Root+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Fixture escaped.' }
    }
    function Read-WindowsCampaignOwnerComment([long]$Id) {
        $script:transportCount++
        if ($offlineOnly) { throw 'Unexpected owner transport in offline campaign.' }
        if ($Id -ne $fixtureId) { throw 'Unexpected fixture lookup.' }
        if ($null -eq $fixtureGrant) { throw 'No fixture owner comment at selected ID.' }
        if ($stopDuringLookup) { Put $stopDuringLookup 'scoped fixture veto' }
        return $fixtureGrant
    }
    function Invoke-RestMethod { throw 'Host control fixtures never contact a network.' }
    function Get-Post155Root { return $post155Root }
    function Get-Post154Roots {
        return @{Next=(Join-Path $temp 'original-155');Source=(Join-Path $temp 'original-154');Custody=(Join-Path $temp 'custody-154')}
    }
    function Assert-Post155Source($C,$Handles) {
        Assert-FixturePath $C.Source; Assert-FixturePath $C.Root
        Check ($null -ne $Handles -and $C.Source -ceq (Join-Path $temp 'original-155')) 'selected original fixture source only'
        Check ($C.Baseline.parent -ceq $post155Parent -and ($C.Baseline.ids -join ',') -ceq ($post155Ids -join ',') -and $C.Baseline.dvdSha256 -ceq $post155Dvd) 'original running 155 handoff'
        foreach ($r in $C.Rows) { Check ((Fixture-Digest (Join-Path $C.Root "media\$($r.iso)")) -ceq $r.sha256) 'listed fixture ISO' }
    }
    function Get-Post155TerminalStage($C) { Assert-FixturePath $C.Root; return $terminalStage }
    function Get-Post155VerifiedBase($C) {
        Check ($terminalStage -ceq 'VerifiedOff') 'cold-base handoff follows simulated fresh verification'
        return @{parent=$parentId;ids=@($C.Baseline.ids)+$parentId}
    }
    $stopDuringLookup=$null
    # Model the permanent operations file, not the implementation's name predicate.
    $f=New-Fixture 1 $false
    $lock=Join-Path $f.ops 'stop-writer.lock'; Put $lock ''
    $before=Get-FixtureState $f
    $c=Open-Fixture $f
    $ready=Get-WindowsCampaignDecision $c
    Check ($ready.Action -ceq 'Ready' -and $ready.Row.run -ceq $c.Rows[0].run) 'idle operations writer lock permits the selected row'
    Check ((Get-FixtureState $f) -ceq $before) 'idle writer lock, authority and unspent store unchanged'

    # Match the producer's read/write handle and compatible sharing so that
    # only ownership of byte range [0,1), not the open handle, explains refusal.
    $owner=[IO.File]::Open($lock,[IO.FileMode]::Open,[IO.FileAccess]::ReadWrite,[IO.FileShare]::ReadWrite)
    try {
        Check ((Get-WindowsCampaignDecision $c).Action -ceq 'Ready') 'open handle alone is not an active producer'
        $owner.Lock(0,1)
        try {
            Refuses { Open-Fixture $f } ''
            Refuses { Get-WindowsCampaignDecision $c } ''
        } finally { $owner.Unlock(0,1) }
        Check ((Get-WindowsCampaignDecision $c).Action -ceq 'Ready') 'releasing the byte range restores readiness'
    } finally { $owner.Dispose() }
    Check ((Get-FixtureState $f) -ceq $before) 'contended writer lock and unspent store unchanged'

    $media=[IO.Directory]::CreateDirectory((Join-Path $f.root 'media')).FullName
    $evidence=[IO.Directory]::CreateDirectory((Join-Path $f.ops 'evidence')).FullName
    $trial=[IO.Directory]::CreateDirectory((Join-Path $evidence '150')).FullName
    foreach ($dir in $f.root,$media,$evidence,$trial) {
        $wrong=Join-Path $dir 'stop-writer.lock'; Put $wrong ''
        Assert-FixtureVeto $f $c "writer lock in $dir"
        Remove-FixtureFile $wrong
    }
    foreach ($name in 'stop-writer.lock.bak','W04.STOP','W04.REVOKED') {
        $marker=Join-Path $f.ops $name; Put $marker ''
        Assert-FixtureVeto $f $c "$name beside canonical writer lock"
        Remove-FixtureFile $marker
    }
    Put $lock 'not an idle lock'
    Assert-FixtureVeto $f $c 'nonempty canonical writer lock'
    Remove-FixtureFile $lock
    $caseAlias=Join-Path $f.ops 'STOP-writer.lock'; Put $caseAlias ''
    Assert-FixtureVeto $f $c 'case variant of canonical writer lock'
    Remove-FixtureFile $caseAlias
    $null=[IO.Directory]::CreateDirectory($lock)
    Assert-FixtureVeto $f $c 'directory at canonical writer lock path'

    $held=New-Fixture 1 $false -Held
    $p=Get-WindowsCampaignPlan $held.plan; $p.GrantId=$fixtureId
    $before=Get-FixtureState $held
    Check ($p.PolicySha256 -ceq (Fixture-Digest $held.board)) 'held board is the selected board, not a stale digest'
    $issued=Assert-WindowsCampaignGrant $p $fixtureGrant ([datetimeoffset]::UtcNow)
    Check ($issued -eq (ConvertTo-WindowsCampaignTime $fixtureIssued)) 'valid owner grant independent of board hold'
    Refuses { Open-Fixture $held } 'missing exact A release'
    Check ((Get-FixtureState $held) -ceq $before) 'owner grant cannot open or spend a held board'

    $fixed=New-Fixture 1 $false -Issued '2026-10-01T00:00:00Z' -Expires '2026-10-01T15:00:00Z'
    $p=Get-WindowsCampaignPlan $fixed.plan; $p.GrantId=$fixtureId
    $before=Get-FixtureState $fixed
    $at=ConvertTo-WindowsCampaignTime '2026-10-01T15:00:00Z'
    $issued=Assert-WindowsCampaignGrant $p $fixtureGrant ($at.AddTicks(-1))
    Check ($issued -eq (ConvertTo-WindowsCampaignTime '2026-10-01T00:00:00Z')) '15-hour grant current one tick before expiry'
    Refuses { Assert-WindowsCampaignGrant $p $fixtureGrant $at } 'expired'
    Refuses { Assert-WindowsCampaignGrant $p $fixtureGrant ($at.AddTicks(1)) } 'expired'
    Check ((Get-FixtureState $fixed) -ceq $before) 'expiry checks cannot alter release or spend'
    $f=New-Fixture 2 $true; $p=Get-WindowsCampaignPlan $f.plan
    Check ($p.Rows.Count -eq 2 -and $p.MaxAttempts -eq 4 -and $p.PlanSha256 -ceq $f.pin -and $p.OwnerText.Contains($p.ManifestSha256)) 'unsigned queue review'
    foreach ($dvdProfile in 'loader','return') {
        $pin=if ($dvdProfile -ceq 'loader') { $loaderPin } else { $returnPin }
        Put $f.plan ($f.bytes.Replace("dvd=loader $loaderPin","dvd=$dvdProfile $pin"))
        $plan=Get-WindowsCampaignPlan $f.plan
        $expected='C:\Users\Loki\projects\hv-lane-a\lab\media\hv-l1-w04-'+$dvdProfile+'-'+$pin.ToUpperInvariant()+'.iso'
        Check ($plan.Baseline.dvdPath -ceq $expected -and $plan.Baseline.dvdSha256 -ceq $pin -and $plan.Baseline.dvdProfile -ceq $dvdProfile -and $plan.OwnerText.Contains("dvd=$dvdProfile $pin ")) 'exact reviewed baseline'
    }
    Refuses { Open-Fixture $f } 'selected campaign bytes'
    $badPlans=@($f.bytes.Replace('row=150','row=149'),$f.bytes.Replace('row=151','row=150'),$f.bytes.Replace(('2'*32)+' 263',('1'*32)+' 263'),
        $f.bytes.Replace(('2'*64)+"`n",('1'*64)+"`n"),$f.bytes.Replace('219 W04','263 W05'),$f.bytes.Replace('219 W04','224 W04'),$f.bytes.Replace('bench=A','bench=B'),
        $f.bytes.Replace($wcVm,'00000000-0000-0000-0000-000000000000'),$f.bytes.Replace(('1'*32)+' 219','e7e42cda4d7a4a81b2b1e765c8c5f1b0 219'),
        $f.bytes.Replace('row=150','command=ignored row=150'),$f.bytes.Replace("`n","`r`n"),$f.bytes.TrimEnd(),($f.bytes+("row=152 "+('4'*32)+' 263 W05 '+('4'*64)+"`n")*3))
    $record="dvd=loader $loaderPin"
    foreach ($badDvd in "dvd=$loaderPin","dvd=unknown $loaderPin","dvd=..\loader $loaderPin","dvd=LOADER $loaderPin","dvd=return $loaderPin","dvd=loader $returnPin","$record`ndvd=return $returnPin") {
        $badPlans+=$f.bytes.Replace($record,$badDvd)
    }
    $badPlans+=$f.bytes.Replace("$record`n",'')
    $badPlans+=$f.bytes.Replace('campaign-v2','campaign-v1').Replace($record,"dvd=$loaderPin")
    $badPlans+=$f.bytes.Replace(('1'*64)+"`n","$loaderPin`n")
    foreach ($bad in $badPlans) { Put $f.plan $bad; Refuses { Get-WindowsCampaignPlan $f.plan } '' }; Put $f.plan $f.bytes
    $selector=Join-Path $f.root 'grant.id'; Remove-FixtureFile $selector
    $before=Get-FixtureState $f
    Assert-WindowsCampaignBoard $p ([IO.File]::ReadAllText($f.board))
    Check ($p.PolicySha256 -ceq (Fixture-Digest $f.board)) 'released board is the exact selected policy'
    Refuses { Open-Fixture $f } ''
    Check ((Get-FixtureState $f) -ceq $before) 'released board without installed grant stays unspent and unenrolled'
    foreach ($bad in '7290059031','7284387194',"$fixtureId`n") { Put $selector $bad; Refuses { Open-Fixture $f } 'distinct' }; Put $selector ([string]$fixtureId)
    $comment=$fixtureGrant; $fixtureGrant=$null; $before=Get-FixtureState $f
    Refuses { Open-Fixture $f } 'No fixture owner comment'
    Check ((Get-FixtureState $f) -ceq $before) 'released board and selector alone cannot admit a row'
    $fixtureGrant=$comment
    $signed=$fixtureGrant.body
    foreach ($bad in 'AUTHORIZE 149-W04:',($signed.Replace($f.pin,'0'*64)),($signed+' ')) { $fixtureGrant.body=$bad; Refuses { Open-Fixture $f } 'owner decision' }; $fixtureGrant.body=$signed
    foreach ($field in 'author_association','issue_url','updated_at') { $save=$fixtureGrant[$field]; $fixtureGrant[$field]='wrong'; Refuses { Open-Fixture $f } 'owner decision'; $fixtureGrant[$field]=$save }
    $before=Get-FixtureState $f
    $c=Open-Fixture $f; $r=$c.Rows[0]; $next=$c.Rows[1]
    $ready=Get-WindowsCampaignDecision $c
    Check ($ready.Action -ceq 'Ready' -and $ready.Row.run -ceq $r.run -and $null -eq $ready.Previous) 'review selects first W04 without spending it'
    Check ((Get-FixtureState $f) -ceq $before) 'opening and reviewing the matching release does not bind or spend'
    $saved=$c.Expiry; $c.Expiry=(ConvertTo-WindowsCampaignTime $fixtureIssued).AddHours(15).AddSeconds(1)
    Refuses { Assert-WindowsCampaignGrant $c $fixtureGrant ([datetimeoffset]::UtcNow) } 'longer than 15 hours'; $c.Expiry=$saved
    $c.Expiry=[datetimeoffset]::UtcNow.AddSeconds(-1); Refuses { Get-WindowsCampaignDecision $c } 'lease'
    Refuses { Start-WindowsCampaignAttempt $c $r } 'lease'
    Check ((Get-FixtureState $f) -ceq $before) 'expired lease cannot bind or spend a reviewed row'
    $c.Expiry=$saved
    $board=[IO.File]::ReadAllText($f.board)
    foreach ($bad in $board.Replace('"held":false','"held":true'),$board.Replace('"held":true','"held":false'),$board.Replace('bounded-post-149','149-W04'),
        $board.Replace('"263":','"224":'),$board.Replace('"219":','"219":{},"219":'),$board.Replace('"gate":"W05"','"gate":"W04"')) { Refuses { Assert-WindowsCampaignBoard $c $bad } '' }
    Put $f.board ($board+' '); Refuses { Get-WindowsCampaignDecision $c } 'bytes changed'; Put $f.board $board
    $scripts=Join-Path $f.root 'HvConsole.ps1'; $source=[IO.File]::ReadAllBytes($scripts); Put $scripts 'wrong manifest bytes'; Refuses { Get-WindowsCampaignDecision $c } 'bytes changed'; [IO.File]::WriteAllBytes($scripts,$source)
    $ev=[IO.Directory]::CreateDirectory((Join-Path $f.ops 'evidence\151')).FullName
    foreach ($veto in (Join-Path $f.root 'STOP'),(Join-Path $f.ops 'W04.REVOKED'),(Join-Path $ev '151-W05.STOP')) {
        Put $veto ''; Refuses { Get-WindowsCampaignDecision $c } 'STOP'; Remove-FixtureFile $veto
    }
    $orphan=Join-Path $f.root ($next.run+'.started.json'); Put $orphan '{}'
    Refuses { Start-WindowsCampaignAttempt $c $r } 'future spend'; Remove-FixtureFile $orphan
    $before=Get-FixtureState $f
    Refuses { Start-WindowsCampaignAttempt $c $next } 'not the next'
    Check ((Get-FixtureState $f) -ceq $before) 'wrong row leaves release and store unchanged'
    $ev=[IO.Directory]::CreateDirectory((Join-Path $f.ops 'evidence\150')).FullName
    $stop=Join-Path $ev '150-W04.STOP'; Put $stop 'scoped fixture veto'; $stopped=Get-FixtureState $f
    Refuses { Get-WindowsCampaignDecision $c } 'STOP'
    Check ((Get-FixtureState $f) -ceq $stopped) 'STOP reasserted after Ready survives review'
    # Reassert the same STOP during the mandatory grant reread, after Start's
    # own Ready check. The final live check must precede even campaign.bound.
    Remove-FixtureFile $stop; $stopDuringLookup=$stop
    Refuses { Start-WindowsCampaignAttempt $c $r } 'STOP'
    $stopDuringLookup=$null
    Check ((Get-FixtureState $f) -ceq $stopped) 'last-moment STOP remains intact without a bind or intent'
    Remove-FixtureFile $stop
    $fixtureGrant.body='now revoked'; $revoked=Get-FixtureState $f
    Refuses { Start-WindowsCampaignAttempt $c $r } 'owner decision'
    Check ((Get-FixtureState $f) -ceq $revoked) 'invalidated grant cannot cause a bind or intent'
    $fixtureGrant.body=$signed
    Start-WindowsCampaignAttempt $c $r
    $intent=Join-Path $f.root ($r.run+'.intent')
    Check ([IO.File]::Exists($intent)) 'spend fixture starts with an actual intent'
    $spent=Get-FixtureState $f
    $other=Open-Fixture $f; Refuses { Get-WindowsCampaignDecision $other } 'partial attempt'; Refuses { Complete-WindowsCampaignAttempt $other $other.Rows[0] Failed } 'Only this invocation'
    Refuses { Start-WindowsCampaignAttempt $other $other.Rows[0] } 'partial attempt'
    Refuses { Start-WindowsCampaignAttempt $c $r } 'partial attempt'
    Refuses { Complete-WindowsCampaignAttempt $c $r Observed ('e'*64) } ''
    Check ((Get-FixtureState $f) -ceq $spent) 'reopened and original contexts preserve spent intent, binding and release inputs'
    $boot=Put-FixtureBoot $c $r; Complete-WindowsCampaignAttempt $c $r Observed $boot
    Check ((Get-WindowsCampaignDecision $c).Action -ceq 'Wait') 'real boot alone cannot earn next row'
    $png=Join-Path $f.root ($r.run+'.console-1.png'); $frame=[IO.File]::ReadAllBytes($png); Put $png 'tampered'; Refuses { Get-WindowsCampaignDecision $c } 'changed attributed capture'; [IO.File]::WriteAllBytes($png,$frame)
    foreach ($bad in 'PASS','kernel logo',(Kernel-Transcript $next)) { Put-FixtureReview $c $r kernel $bad; Refuses { Get-WindowsCampaignDecision $c } 'qualifying guest' }
    Put-FixtureReview $c $r kernel (Kernel-Transcript $r) no; Refuses { Get-WindowsCampaignDecision $c } 'orderly Off'
    Put-FixtureReview $c $r kernel (Kernel-Transcript $r)
    $ready=Get-WindowsCampaignDecision $c; Check ($ready.Action -ceq 'Ready' -and $ready.Previous.run -ceq $r.run -and $ready.Row.run -ceq $next.run) 'reviewed W04 permits W05'
    Start-WindowsCampaignAttempt $c $next; $boot=Put-FixtureBoot $c $next; Complete-WindowsCampaignAttempt $c $next Observed $boot
    $guest=Installed-Transcript $next
    foreach ($bad in 'PASS',(Kernel-Transcript $next),$guest.Replace('Volume{12345678-abcd-abcd-abcd-123456789abc}','C:'),
        $guest.Replace('cold-installed-not-WinPE-or-Setup','WinPE'),$guest.Replace('10.0.19045.1','unknown'),$guest.Replace($next.run,$r.run)) {
        Put-FixtureReview $c $next installed $bad; Refuses { Get-WindowsCampaignDecision $c } 'qualifying guest'
    }
    Put-FixtureReview $c $next installed $guest no
    Check ((Get-WindowsCampaignDecision $c).Action -ceq 'Done') 'reviewed installed L2 user process, build and volume close the campaign'
    $reopen=Open-Fixture $f; Check ((Get-WindowsCampaignDecision $reopen).Action -ceq 'Done') 'completed campaign cannot replay after restart'
    Refuses { Start-WindowsCampaignAttempt $reopen $reopen.Rows[1] } 'not the next'
    $f=New-Fixture 4 $false; $c=Open-Fixture $f
    foreach ($r in $c.Rows) { Start-WindowsCampaignAttempt $c $r; $boot=Put-FixtureBoot $c $r; Complete-WindowsCampaignAttempt $c $r Observed $boot; Put-FixtureReview $c $r kernel (Kernel-Transcript $r) }
    Check ((Get-WindowsCampaignDecision $c).Action -ceq 'Exhausted') 'four spent boots never imply installed completion'; Refuses { Start-WindowsCampaignAttempt $c $c.Rows[3] } 'not the next'
    $f=New-Fixture 1 $false; $c=Open-Fixture $f; $r=$c.Rows[0]; Start-WindowsCampaignAttempt $c $r
    $boot=Put-FixtureBoot $c $r; Complete-WindowsCampaignAttempt $c $r Observed $boot
    Put-FixtureReview $c $r ambiguous (Kernel-Transcript $r); Refuses { Get-WindowsCampaignDecision $c } 'failed or ambiguous'
    $other=Open-Fixture $f; Refuses { Get-WindowsCampaignDecision $other } 'failed or ambiguous'
    Put-FixtureReview $c $r kernel (Kernel-Transcript $r); Refuses { Get-WindowsCampaignDecision $c } 'evidence bytes changed'
    $f=New-Fixture 1 $false; $c=Open-Fixture $f; Start-WindowsCampaignAttempt $c $c.Rows[0]; Complete-WindowsCampaignAttempt $c $c.Rows[0] Failed
    Refuses { Get-WindowsCampaignDecision $c } 'Failed, partial or ambiguous'

    # No legacy approval, package or selector substitutes for explicit activation.
    $f=New-Fixture 2 $true -Post155
    foreach ($term in 'ledger=13',$f.pin,$post155Parent,$post155Dvd,'running 155','Standard','Saved','TurnOff',
        'verify Off','rows=2','cold boots','offline','STOP','B held','no retries') {
        Check ($fixtureGrant.body.Contains($term)) "unsigned review exposes exact consent scope: $term"
    }
    $terminalStage='Preserve'; $record=Join-Path $f.root 'campaign.activation'
    $calls=$transportCount; $pristine=Get-FixtureState $f
    Refuses { Open-Fixture $f } ''
    Check ($transportCount -eq $calls -and (Get-FixtureState $f) -ceq $pristine) 'missing activation does not search, arm or spend'
    $selector=Join-Path $f.root 'grant.id'; Put $selector '7417236500'
    Refuses { Open-Fixture $f -Activate } ''
    Check ($transportCount -eq $calls -and ![IO.File]::Exists($record)) 'spent 155 selector cannot activate'
    Put $selector ([string]$fixtureId)
    $signed=$fixtureGrant.body; $fixtureGrant.body='approve only the running terminal'
    Refuses { Open-Fixture $f -Activate } 'owner decision'
    $fixtureGrant.body=$signed
    Check ((Get-FixtureState $f) -ceq $pristine) 'partial owner consent cannot mint offline authority'
    $stopDuringLookup=Join-Path $f.ops 'W04.REVOKED'
    Refuses { Open-Fixture $f -Activate } 'STOP'
    Check (![IO.File]::Exists($record)) 'local veto arriving during lookup prevents activation'
    Remove-FixtureFile $stopDuringLookup; $stopDuringLookup=$null
    $calls=$transportCount
    $c=Open-Fixture $f -Activate
    Check ($transportCount -eq $calls+1 -and [IO.File]::Exists($record)) 'explicit activation looks up one selected decision'
    $offlineOnly=$true; $calls=$transportCount; $fixtureGrant=$null
    $receipt=[IO.File]::ReadAllText($record)
    Check (![IO.File]::Exists((Join-Path $f.root 'campaign.bound')) -and !@(Get-ChildItem -LiteralPath $f.root -Filter '*.intent').Count) 'activation does not spend a row'
    $activated=Get-FixtureState $f
    Refuses { Open-Fixture $f -Activate } ''
    foreach ($terminalStage in 'Preserve','VerifyOff') {
        Check ((Get-WindowsCampaignDecision $c).Action -ceq $terminalStage) 'no row before independently verified Off'
        Refuses { Start-WindowsCampaignAttempt $c $c.Rows[0] } ''
    }
    Check ((Get-FixtureState $f) -ceq $activated) 'activation replay and premature row spend leave inputs alone'
    $terminalStage='VerifiedOff'
    foreach ($badReceipt in ($receipt.Replace($f.pin,('0'*64))),($receipt+'unexpected')) {
        Put $record $badReceipt
        Assert-FixtureVeto $f $c 'changed protected activation record'
        Refuses { Start-WindowsCampaignAttempt $c $c.Rows[0] } ''
    }
    Remove-FixtureFile $record
    Assert-FixtureVeto $f $c 'missing protected activation record'
    Put $record $receipt
    $c=Open-Fixture $f
    $r=$c.Rows[0]; $next=$c.Rows[1]
    Check ((Get-WindowsCampaignDecision $c).Action -ceq 'Ready') 'offline reopen consumes protected activation'
    foreach ($leaf in 'STOP','W04.REVOKED') {
        $marker=Join-Path $f.ops $leaf; Put $marker 'fixture local veto'
        $before=Get-FixtureState $f
        Assert-FixtureVeto $f $c $leaf
        Refuses { Start-WindowsCampaignAttempt $c $r } 'STOP'
        Check ((Get-FixtureState $f) -ceq $before) 'offline veto cannot bind or spend'
        Remove-FixtureFile $marker
    }
    $before=Get-FixtureState $f
    $saved=$c.Expiry; $c.Expiry=[datetimeoffset]::UtcNow.AddSeconds(-1)
    Refuses { Get-WindowsCampaignDecision $c } 'lease'
    Refuses { Start-WindowsCampaignAttempt $c $r } 'lease'
    Check ((Get-FixtureState $f) -ceq $before) 'offline expiry cannot bind or spend'
    $c.Expiry=$saved
    $remaining=$c.Remaining; $c.Remaining=[timespan]::Zero
    Refuses { Start-WindowsCampaignAttempt $c $r } 'lease'
    Check ((Get-FixtureState $f) -ceq $before) 'elapsed monotonic cutoff cannot bind or spend'
    $c.Remaining=$remaining
    Start-WindowsCampaignAttempt $c $r
    $other=Open-Fixture $f
    Refuses { Start-WindowsCampaignAttempt $other $other.Rows[0] } 'partial attempt'
    $boot=Put-FixtureBoot $c $r; Complete-WindowsCampaignAttempt $c $r Observed $boot
    Check ((Get-WindowsCampaignDecision $other).Action -ceq 'Wait') 'offline restart cannot confuse observed boot with guest review'
    Refuses { Start-WindowsCampaignAttempt $other $other.Rows[1] } 'not the next'
    Put-FixtureReview $c $r kernel (Kernel-Transcript $r)
    $c=Open-Fixture $f
    $next=$c.Rows[1]; $decision=Get-WindowsCampaignDecision $c
    Check ($decision.Action -ceq 'Ready' -and $decision.Previous.run -ceq $r.run -and $decision.Row.run -ceq $next.run) 'offline restart continues exactly the next approved row'
    Start-WindowsCampaignAttempt $c $next; $boot=Put-FixtureBoot $c $next; Complete-WindowsCampaignAttempt $c $next Observed $boot
    Put-FixtureReview $c $next installed (Installed-Transcript $next) no
    $c=Open-Fixture $f
    Check ((Get-WindowsCampaignDecision $c).Action -ceq 'Done') 'reviewed installed result is durable offline'
    Refuses { Start-WindowsCampaignAttempt $c $c.Rows[1] } 'not the next'
    Remove-FixtureFile $record; $spent=Get-FixtureState $f
    Refuses { Open-Fixture $f } ''
    Refuses { Open-Fixture $f -Activate } ''
    Check ((Get-FixtureState $f) -ceq $spent) 'lost cache after a spend cannot rearm even with Activate'
    $other=New-Fixture 2 $true -Post155
    Put (Join-Path $other.root 'campaign.activation') $receipt
    $before=Get-FixtureState $other
    Refuses { Open-Fixture $other } ''
    Check ((Get-FixtureState $other) -ceq $before -and $transportCount -eq $calls) 'different campaign cannot reuse cache; no post-activation checks or rows contacted transport'
    'Windows campaign host controls passed (disposable files only; no live authority, VM, or guest evidence).'
} finally { if ([IO.Directory]::Exists($temp)) { [IO.Directory]::Delete($temp,$true) } }
