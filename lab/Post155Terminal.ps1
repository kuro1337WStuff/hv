#Requires -Version 5.1
# Declarations for the installed foreground controller only. It owns both A locks,
# holds the exact v4 plan/boot/completion and DVDs, and supplies the activated C.
$t155Name='W04 trial 155 preserved terminal'
$t155Prior='b81fb187-74aa-4c4b-93d0-33dd456bc783'
$t155Png='4f46d77ed81b26d142bb5c7b792670c889ffb13928f88d31bbe328e971241774'
# From the original protected 155 console-15.png above, NOT from a new live
# capture. Pack top-down RGB as little-endian R5:G6:B5. The independent Saved
# prediction halves each quantized channel: (pixel >> 1) & 0x7bef. It is not
# evidence until a thumbnail of the actual named Saved child matches it.
$t155Live='64bf050f77a4e0df221b68d72192a1ff7da4b0e3a2073894e9fdaf0f8c877556'
$t155Saved='772c1f1690908452a61ad3b2276d4b3e0a18a157a780b5803882405840656621'

function Assert-Post155TerminalContext($C) {
    if (!$C.Post155 -or $C.Root -cne (Get-Post155Root) -or $C.Source -cne (Get-Post154Roots).Next -or
        $C.VmId -cne $wcVm -or $C.GrantId -le $wc155Grant -or $C.PlanSha256 -cnotmatch "\A$wcHash\z" -or
        $C.Baseline.parent -cne $wc155Child -or $C.Baseline.ids.Count -ne 26 -or (Get-WindowsCampaignLineHash $C.Baseline.ids) -cne $wc155Ids -or
        $C.Baseline.dvdSha256 -cne $wcDevice -or $C.Baseline.dvdPath -cne (Join-Path $C.Source "media\$wcDevice.iso")) { throw 'Not the fixed post-155 installation and original running baseline.' }
    Assert-WindowsCampaignProtection $C.Root $C.Root
}

function Open-Post155OriginalFrame($C) {
    $path=Join-Path $C.Source "$wc155Run.console-15.png"
    Assert-WindowsCampaignProtection $path $C.Source
    $f=Open-WindowsCampaignFile $path
    try {
        if ($f.Length -gt 16MB -or (Get-CampaignHash $f) -cne $t155Png) { throw 'Wrong original 155 terminal PNG.' }
        return $f
    } catch { $f.Dispose(); throw }
}

function Get-Post155PlaneHash($Pixels) {
    $size=1024*768*2
    if ($Pixels -isnot [byte[]] -or $Pixels.Length -lt $size) { throw 'Incomplete 155 RGB565 plane.' }
    $stream=[IO.MemoryStream]::new($Pixels,$Pixels.Length-$size,$size,$false)
    try { return Get-CampaignHash $stream } finally { $stream.Dispose() }
}

function Get-Post155SavedObservation($Snap) {
    $sid=Get-BenchGuid $Snap.Id; $ns='root/virtualization/v2'
    $identity='(?:^|[^a-f0-9-])'+[regex]::Escape($sid)+'(?:$|[^a-f0-9-])'
    $settings=@(Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemSettingData -Filter "ElementName='$t155Name'" | Where-Object {
        $_.ElementName -ceq $t155Name -and $_.VirtualSystemType -like '*Snapshot*' -and $_.InstanceID -imatch $identity
    })
    $svc=@(Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemManagementService)
    if ($settings.Count -ne 1 -or $svc.Count -ne 1) { throw 'No unique CIM binding for the actual 155 Saved child.' }
    $pic=Invoke-CimMethod -InputObject $svc[0] -MethodName GetVirtualSystemThumbnailImage -Arguments @{
        TargetSystem=$settings[0];WidthPixels=[uint16]1024;HeightPixels=[uint16]768
    }
    if ($pic.ReturnValue -ne 0) { throw '155 Saved thumbnail unavailable.' }
    $hash=Get-Post155PlaneHash $pic.ImageData
    if ($hash -cne $t155Saved) { throw '155 Saved frame differs from the independent prediction.' }
    return $hash
}

# Check the immutable subtree even if later rows have appended descendants.
# The caller separately checks the full inventory and the current live parent.
function Assert-Post155OriginalTree($C,$View) {
    $old=@($View.Snaps | Where-Object { (Get-BenchGuid $_.Id) -cin $C.Baseline.ids } | Sort-Object Id)
    if ($old.Count -ne 26 -or (@($old | ForEach-Object { Get-BenchGuid $_.Id }) -join ',') -cne ($C.Baseline.ids -join ',')) { throw 'Original 155 inventory changed.' }
    $edges=@(foreach ($s in $old) {
        if ((Get-BenchGuid $s.VMId) -cne $wcVm -or [string]$s.SnapshotType -cne 'Standard') { throw 'Foreign or non-Standard historical checkpoint.' }
        if ($s.Name -imatch "\A(?:HvQueue|Windows campaign) before ($wcRun)\z" -and ($Matches[1] -iin $C.Rows.run -or $Matches[1] -ieq $C.Campaign)) { throw 'Campaign or row identity already appears in the original tree.' }
        if ((Get-BenchGuid $s.Id) -cnotin $t155Prior,$wc155Child) { "$(Get-BenchGuid $s.Id)|$(([string]$s.ParentSnapshotId).ToLowerInvariant())|$($s.State)" }
    })
    if ($edges.Count -ne 24 -or (Get-WindowsCampaignLineHash $edges) -cne $wc154Tree) { throw 'Historical checkpoint edges or states changed.' }
    $r153=Get-Post153Roots; $r154=Get-Post154Roots
    $loader="C:\Users\Loki\projects\hv-lane-a\lab\media\hv-l1-w04-loader-$($wcDvdPins.loader.ToUpperInvariant()).iso"
    $dvd153=Join-Path $r153.Source "media\$($wcDvdPins.return).iso"; $dvd154=Join-Path $r154.Source "media\$wcCaller.iso"
    $cold153=@($old | Where-Object { (Get-BenchGuid $_.Id) -ceq $wcSourceChild })
    # This particular parent is authenticated by the exact 24-edge digest above.
    $null=Get-Post154Checkpoint $View $wcSourceChild "Windows campaign before $wcSourceRun" (Get-BenchGuid $cold153[0].ParentSnapshotId) 'Off' $loader
    $saved153='8312e5e6-56d6-4767-ba83-a016a6c72e72'
    $null=Get-Post154Checkpoint $View $saved153 'W04 trial 153 preserved terminal' $wcSourceChild 'Saved' $dvd153
    $null=Get-Post154Checkpoint $View $wc154Child "Windows campaign before $wc154Run" $saved153 'Off' $dvd153
    $prior=Get-Post154Checkpoint $View $t155Prior 'W04 trial 154 preserved terminal' $wc154Child 'Saved' $dvd154
    Assert-Post154SavedFrame $prior
    $null=Get-Post154Checkpoint $View $wc155Child "Windows campaign before $wc155Run" $t155Prior 'Off' $dvd154
}

function Assert-Post155RetainedTree($C,$View,[string]$VerifiedParent) {
    Assert-Post155OriginalTree $C $View
    if (!$VerifiedParent -or $VerifiedParent -cin $C.Baseline.ids) { throw 'Expected a new verified 155 Saved identity.' }
    $snap=Get-Post154Checkpoint $View $VerifiedParent $t155Name $wc155Child 'Saved' $C.Baseline.dvdPath
    $null=Get-Post155SavedObservation $snap
}

function Get-Post155TerminalView($C,[string]$State,[string]$Saved,[switch]$Pending) {
    $v=Get-BenchView $State $C.Baseline.dvdPath '' -FirstBoot -Post154View
    Assert-Post155OriginalTree $C $v
    $ids=@($v.Snaps | ForEach-Object { Get-BenchGuid $_.Id } | Sort-Object)
    $parent=Get-BenchGuid $v.VM.ParentSnapshotId
    $named=@($v.Snaps | Where-Object Name -eq $t155Name)
    $observedSaved=$null; $observedLive=$null
    if ($Saved) {
        if ($Saved -cin $C.Baseline.ids) { throw '155 checkpoint return is not a new child.' }
        if ($Pending -and $ids.Count -eq 26 -and !$named.Count -and $parent -cin $wc155Child,$Saved) { return $null }
        if ($ids.Count -ne 27 -or $parent -cne $Saved) { throw 'Wrong 155 Saved inventory or current parent.' }
        $s=Get-Post154Checkpoint $v $Saved $t155Name $wc155Child 'Saved' $C.Baseline.dvdPath
        $observedSaved=Get-Post155SavedObservation $s
    } elseif ($ids.Count -ne 26 -or $named.Count -or $parent -cne $wc155Child) { throw 'Expected untouched running 155 tree.' }
    if ($State -ceq 'Running') {
        $frame=Get-HvConsoleFrame -VmId $benchId
        if ($frame.VmId -ne $benchId -or $frame.Width -ne 1024 -or $frame.Height -ne 768) { throw 'Wrong 155 live capture target or dimensions.' }
        $observedLive=Get-Post155PlaneHash $frame.ImageData
        if ($observedLive -cne $t155Live) { throw '155 live frame differs from its original terminal PNG.' }
    }
    return @{VM=$v.VM;Ids=$ids;Parent=$parent;DvdPath=[string]$v.DVD.Path;Live=$observedLive;Saved=$observedSaved}
}

function Get-Post155ReceiptHead($C,[string]$Phase) {
    return "windows-10-l2-post155-terminal-v1 $Phase`nplan=$($C.PlanSha256)`ngrant=$($C.GrantId)`nvm=$wcVm`nrun=$wc155Run`nsource=$wc155Plan $wc155Boot $wc155Complete`noriginal=$wc155Child $wcDevice $t155Png`n"
}

function Read-Post155Record($C,[string]$Phase) {
    $path=Join-Path $C.Root "post155-terminal.$Phase"
    $record=Get-WindowsCampaignFile $path $C.Root -Text
    $head=Get-Post155ReceiptHead $C $Phase
    if ($record.Length -gt 4096 -or !$record.Text.StartsWith($head,[StringComparison]::Ordinal) -or
        ($C.Pins.ContainsKey($path) -and $C.Pins[$path] -cne $record.Hash)) { throw "Changed or unbound 155 $Phase receipt." }
    $C.Pins[$path]=$record.Hash
    return @{Body=$record.Text.Substring($head.Length);Hash=$record.Hash}
}

function Write-Post155Record($C,[ValidateSet('intent','saved','poweroff','off')][string]$Phase,[string]$Body) {
    $path=Join-Path $C.Root "post155-terminal.$Phase"
    $bytes=[Text.UTF8Encoding]::new($false,$true).GetBytes((Get-Post155ReceiptHead $C $Phase)+$Body)
    Assert-RunnerLive $C $C.Rows[0]
    $f=[IO.FileStream]::new($path,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None,4096,[IO.FileOptions]::WriteThrough)
    try { $f.Write($bytes,0,$bytes.Length); $f.Flush($true) } finally { $f.Dispose() }
    $r=Read-Post155Record $C $Phase
    if ($r.Body -cne $Body) { throw 'Terminal receipt readback mismatch.' }; return $r.Hash
}

function Get-Post155OffFields($C,$View) {
    return "state=Off`nparent=$($View.Parent)`nids=$($View.Ids -join ',')`ndvd=$($View.DvdPath)`nsha256=$($C.Baseline.dvdSha256)`nobserved-saved=$($View.Saved)`n"
}

# Only the complete intent->saved->poweroff chain admits verification. Intent
# alone is spent, not resumable, even if no checkpoint happens to be visible.
function Read-Post155Transition($C) {
    Assert-Post155TerminalContext $C
    $phases='intent','saved','poweroff','off'; $seen=@{}; $rowArtifacts=$false
    foreach ($entry in [IO.Directory]::EnumerateFileSystemEntries($C.Root)) {
        $leaf=[IO.Path]::GetFileName($entry)
        if ($leaf -ilike 'post155-terminal*') {
            if ($leaf -cnotmatch '\Apost155-terminal\.(intent|saved|poweroff|off)\z') { throw 'Unexpected terminal receipt name.' }
            $seen.Add($Matches[1],$true)
        }
        if ($leaf -ieq 'campaign.bound' -or $leaf -imatch "\A$wcRun\.") { $rowArtifacts=$true }
    }
    $shape=(@($phases | Where-Object { $seen.ContainsKey($_) }) -join ',')
    if ($shape -cne 'intent,saved,poweroff,off' -and $rowArtifacts) { throw 'Cold row artifacts predate verified 155 Off.' }
    if (!$shape) { return @{Stage='Preserve'} }
    if ($shape -cnotin 'intent,saved,poweroff','intent,saved,poweroff,off') { throw 'Partial terminal transition: spent, never replay.' }
    $intent=Read-Post155Record $C 'intent'
    if ($intent.Body -cnotmatch "\Aobserved-live=$t155Live\nexpected-saved=$t155Saved\napply-pid=([1-9][0-9]{0,9})\n\z") { throw 'Invalid 155 intent or original live witness.' }
    $apply=[int]$Matches[1]
    $saved=Read-Post155Record $C 'saved'
    if ($saved.Body -cnotmatch "\Aintent=$($intent.Hash)\nchild=($wcGuid)\nobserved-live=$t155Live\nobserved-saved=$t155Saved\n\z") { throw 'Invalid 155 Saved witness.' }
    $child=$Matches[1]
    if ($child -ceq [guid]::Empty.ToString() -or $child -cin $C.Baseline.ids) { throw '155 Saved witness does not identify a new checkpoint.' }
    $exIds=(@(@($C.Baseline.ids)+$child | Sort-Object) -join ',')
    $offExpr="state=Off\nparent=$child\nids=($([regex]::Escape($exIds)))\ndvd=($([regex]::Escape($C.Baseline.dvdPath)))\nsha256=($wcDevice)\nobserved-saved=$t155Saved\n"
    $power=Read-Post155Record $C 'poweroff'
    if ($power.Body -cnotmatch "\Asaved=$($saved.Hash)\n${offExpr}observed-ticks=([1-9][0-9]{17})\n\z") { throw 'Invalid 155 poweroff receipt or inventory.' }
    $ticks=[long]$Matches[4]
    if ($ticks -lt $C.Issued.UtcDateTime.Ticks -or $ticks -ge $C.Expiry.UtcDateTime.Ticks -or $ticks -gt [datetime]::UtcNow.Ticks) { throw 'Invalid Off observation time.' }
    $state=@{Stage='VerifyOff';Parent=$child;Apply=$apply;Power=$power.Hash;Observed=$ticks}
    if (!$seen.ContainsKey('off')) { return $state }
    $off=Read-Post155Record $C 'off'
    if ($off.Body -cnotmatch "\Apoweroff=$($power.Hash)\n${offExpr}verify-pid=([1-9][0-9]{0,9})\nprocess-start-ticks=([1-9][0-9]{17})\nverified-ticks=([1-9][0-9]{17})\n\z") { throw 'Invalid independent Off witness.' }
    $verify=[int]$Matches[4]; $start=[long]$Matches[5]; $verified=[long]$Matches[6]
    if ($verify -eq $apply -or $start -le $ticks -or $verified -lt $start -or $verified -ge $C.Expiry.UtcDateTime.Ticks -or $verified -gt [datetime]::UtcNow.Ticks) { throw 'Off verifier was not a fresh process within the grant.' }
    $state.Stage='VerifiedOff'; $state.Base=@{parent=$child;ids=$Matches[1].Split(',');dvdPath=$Matches[2];dvdSha256=$Matches[3]}
    return $state
}

function Get-Post155TerminalStage($C) { return (Read-Post155Transition $C).Stage }
function Get-Post155VerifiedBase($C) {
    $r=Read-Post155Transition $C
    if ($r.Stage -cne 'VerifiedOff') { throw 'No independently verified 155 cold baseline.' }; return $r.Base
}

function Invoke-Post155Preserve($C) {
    if ((Get-Post155TerminalStage $C) -cne 'Preserve') { throw 'Terminal preservation already spent.' }
    Assert-RunnerLive $C $C.Rows[0]
    $original=Open-Post155OriginalFrame $C
    try {
        $v=Get-Post155TerminalView $C 'Running' ''
        $intent=Write-Post155Record $C intent "observed-live=$($v.Live)`nexpected-saved=$t155Saved`napply-pid=$PID`n"
        $v=Get-Post155TerminalView $C 'Running' ''
        Assert-RunnerLive $C $C.Rows[0]
        $returned=@(Checkpoint-VM -VM $v.VM -SnapshotName $t155Name -Passthru -Confirm:$false -ErrorAction Stop)
        if ($returned.Count -ne 1 -or (Get-BenchGuid $returned[0].VMId) -cne $wcVm) { throw 'Uncorroborated 155 checkpoint return.' }
        $child=Get-BenchGuid $returned[0].Id
        $watch=[Diagnostics.Stopwatch]::StartNew()
        do {
            Assert-RunnerLive $C $C.Rows[0]
            $v=Get-Post155TerminalView $C 'Running' $child -Pending
            if ($watch.Elapsed.TotalSeconds -ge 30) { throw '155 checkpoint verification timed out; intent is spent.' }
            if (!$v) { Start-Sleep -Milliseconds 250 }
        } until ($v)
        $saved=Write-Post155Record $C saved "intent=$intent`nchild=$($v.Parent)`nobserved-live=$($v.Live)`nobserved-saved=$($v.Saved)`n"
        $v=Get-Post155TerminalView $C 'Running' $child
        Assert-RunnerLive $C $C.Rows[0]
        $null=Stop-VM -VM $v.VM -TurnOff -Force -Confirm:$false -ErrorAction Stop
        $v=Get-Post155TerminalView $C 'Off' $child
        $null=Write-Post155Record $C poweroff ("saved=$saved`n"+(Get-Post155OffFields $C $v)+"observed-ticks=$([datetime]::UtcNow.Ticks)`n")
    } finally { $original.Dispose() }
}

function Confirm-Post155Off($C) {
    $r=Read-Post155Transition $C
    if ($r.Stage -cne 'VerifyOff') { throw 'No complete preservation awaiting fresh verification.' }
    $process=[Diagnostics.Process]::GetCurrentProcess()
    try { $start=$process.StartTime.ToUniversalTime().Ticks } finally { $process.Dispose() }
    if ($r.Apply -eq $PID -or $start -le $r.Observed) { throw 'Off verification needs a fresh process started after the recorded Off observation.' }
    Assert-RunnerLive $C $C.Rows[0]
    $original=Open-Post155OriginalFrame $C
    try {
        $v=Get-Post155TerminalView $C 'Off' $r.Parent
        $pin=Write-Post155Record $C off ("poweroff=$($r.Power)`n"+(Get-Post155OffFields $C $v)+"verify-pid=$PID`nprocess-start-ticks=$start`nverified-ticks=$([datetime]::UtcNow.Ticks)`n")
        $base=Get-Post155VerifiedBase $C
        return [pscustomobject]@{Action='VerifiedOff';Parent=$base.parent;ReceiptSha256=$pin}
    } finally { $original.Dispose() }
}
