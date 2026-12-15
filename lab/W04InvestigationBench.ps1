#Requires -Version 5.1
# Declarations only. The installed controller owns both locks and the validated
# single-use ledger decision; no VM or host action occurs when loading this file.
function Open-W04BenchPin($Files,[string]$Path,[string]$Root,[string]$Hash,[switch]$Png) {
    Assert-WindowsCampaignProtection $Path $Root
    $stream=Open-WindowsCampaignFile $Path
    $Files.Add($stream)
    if ($Png -and ($stream.Length -lt 1 -or $stream.Length -gt 16MB)) { throw 'Invalid protected PNG size.' }
    if ((Get-CampaignHash $stream) -cne $Hash) { throw 'Protected bench input digest mismatch.' }
    $stream.Position=0
    return $stream
}

function Get-W04PlaneHash($Bytes) {
    $size=1024*768*2
    if ($Bytes -isnot [byte[]] -or $Bytes.Length -lt $size) { throw 'Incomplete RGB565 plane.' }
    $stream=[IO.MemoryStream]::new($Bytes,$Bytes.Length-$size,$size,$false)
    try { return Get-CampaignHash $stream } finally { $stream.Dispose() }
}

# Independent prediction from the HELD predecessor PNG, not a new live frame.
function Get-W04PngWitness([IO.Stream]$Stream) {
    Add-Type -AssemblyName PresentationCore -ErrorAction Stop
    $png=[Windows.Media.Imaging.PngBitmapDecoder]::new($Stream,[Windows.Media.Imaging.BitmapCreateOptions]::IgnoreColorProfile,[Windows.Media.Imaging.BitmapCacheOption]::OnDemand)
    if ($png.Frames.Count -ne 1 -or $png.Frames[0].PixelWidth -ne 1024 -or $png.Frames[0].PixelHeight -ne 768) { throw 'Original PNG geometry mismatch.' }
    $image=[Windows.Media.Imaging.FormatConvertedBitmap]::new($png.Frames[0],[Windows.Media.PixelFormats]::Bgra32,$null,0)
    $bgra=[byte[]]::new(1024*768*4); $image.CopyPixels($bgra,4096,0)
    if (!('HvW04InvestigationPixels' -as [type])) {
        Add-Type -ErrorAction Stop -TypeDefinition @'
public static class HvW04InvestigationPixels {
    public static void Pack(byte[] bgra, byte[] live, byte[] saved) {
        for (int i=0,j=0; i<bgra.Length; i+=4,j+=2) {
            int p=((bgra[i+2]>>3)<<11)|((bgra[i+1]>>2)<<5)|(bgra[i]>>3);
            live[j]=(byte)p; live[j+1]=(byte)(p>>8);
            p=(p>>1)&0x7bef;
            saved[j]=(byte)p; saved[j+1]=(byte)(p>>8);
        }
    }
}
'@
    }
    $live=[byte[]]::new(1024*768*2); $saved=[byte[]]::new($live.Length)
    [HvW04InvestigationPixels]::Pack($bgra,$live,$saved)
    return @{Live=(Get-W04PlaneHash $live); Saved=(Get-W04PlaneHash $saved)}
}

function Get-W04SnapshotTree($Snapshots,[string]$Omit='') {
    $rows=[Collections.Generic.List[string]]::new(); $ids=[Collections.Generic.HashSet[string]]::new()
    foreach ($s in $Snapshots) {
        $id=Get-BenchGuid $s.Id
        if ((Get-BenchGuid $s.VMId) -cne $wcVm -or [string]$s.SnapshotType -cne 'Standard' -or !$ids.Add($id)) { throw 'Foreign, duplicate or non-Standard checkpoint.' }
        $parent=[string]$s.ParentSnapshotId; if ($parent) { $parent=Get-BenchGuid $parent }
        if ($id -cne $Omit) { $rows.Add("$id|$parent|$(([string]$s.State).ToLowerInvariant())") }
    }
    $rows.Sort([StringComparer]::Ordinal)
    return Get-WindowsCampaignLineHash $rows.ToArray()
}

function Get-W04SavedPlane($Snap,[string]$Name) {
    $id=Get-BenchGuid $Snap.Id; $ns='root/virtualization/v2'
    $identity='(?:^|[^0-9a-f-])'+[regex]::Escape($id)+'(?:$|[^0-9a-f-])'
    $settings=@(Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemSettingData -Filter "ElementName='$Name'" -ErrorAction Stop | Where-Object {
        $_.ElementName -ceq $Name -and $_.VirtualSystemType -like '*Snapshot*' -and $_.InstanceID -imatch $identity
    })
    $svc=@(Get-CimInstance -Namespace $ns -ClassName Msvm_VirtualSystemManagementService -ErrorAction Stop)
    if ($settings.Count -ne 1 -or $svc.Count -ne 1) { throw 'No unique Saved CIM checkpoint binding.' }
    $pic=Invoke-CimMethod -InputObject $svc[0] -MethodName GetVirtualSystemThumbnailImage -Arguments @{
        TargetSystem=$settings[0]; WidthPixels=[uint16]1024; HeightPixels=[uint16]768
    } -ErrorAction Stop
    if ($pic.ReturnValue -ne 0) { throw 'Saved CIM thumbnail unavailable.' }; return Get-W04PlaneHash $pic.ImageData
}

function Get-W04LiveFrame {
    $frame=Get-HvConsoleFrame -VmId $benchId
    if (!(Test-HvConsoleFrame $frame) -or $frame.VmId -ne $benchId) { throw 'Wrong console target or geometry.' }; return $frame
}

# Prove the exact pre-existing tree even after an append. A matching child GUID
# alone never proves its contents, parents, live DVD, or the current VM pointer.
function Get-W04ActionView($C,$D,[string]$State,[string]$Dvd,$Witness,[string]$Child,[switch]$Pending,[switch]$Terminal) {
    Assert-W04Authority $C
    $source=$D.Source; $name="W04 investigation preserved $($source.Run)"
    $v=Get-BenchView $State $Dvd '' -FirstBoot -Post154View
    if ((Get-BenchGuid $v.VM.Id) -cne $wcVm -or $v.VM.Name -cne 'HV-SVM-L1-A') { throw 'Wrong investigation VM target.' }
    $parent=Get-BenchGuid $v.VM.ParentSnapshotId
    $named=@($v.Snaps | Where-Object { $_.Name -ieq $name })
    if (@($v.Snaps | Where-Object { (Get-BenchGuid $_.Id) -ceq $source.Parent }).Count -ne 1 -or (Get-W04SnapshotTree $v.Snaps $Child) -cne $source.Tree) { throw 'Source checkpoint tree mismatch.' }
    $tree=$source.Tree; $saved=$null; $current=$null
    if ($Child) {
        if ($Pending -and !$named.Count -and $parent -cin $source.Parent,$Child -and !@($v.Snaps | Where-Object { [string]$_.Id -ieq $Child }).Count) { return $null }
        if ($parent -cne $Child -or $named.Count -ne 1 -or $named[0].Name -cne $name -or (Get-BenchGuid $named[0].Id) -cne $Child -or
            (Get-BenchGuid $named[0].ParentSnapshotId) -cne $source.Parent -or [string]$named[0].State -cne 'Saved') { throw 'Unexpected Saved checkpoint identity or lineage.' }
        $dvdAtSnapshot=@(Get-VMDvdDrive -VMSnapshot $named[0] -ErrorAction Stop)
        # Get-BenchView pins the exact live controller and address. Hyper-V
        # substitutes the checkpoint ID for the VM ID in a snapshot device ID.
        $prefix="Microsoft:$($wcVm.ToUpperInvariant())\"
        $liveId=[string]$v.DVD.Id
        if (!$liveId.StartsWith($prefix,[StringComparison]::Ordinal)) { throw 'Wrong live DVD owner.' }
        $savedId="Microsoft:$($Child.ToUpperInvariant())\"+$liveId.Substring($prefix.Length)
        if ($dvdAtSnapshot.Count -ne 1 -or $dvdAtSnapshot[0].Path -cne $source.DvdPath -or $dvdAtSnapshot[0].Id -cne $savedId) { throw 'Saved predecessor DVD mismatch.' }
        $tree=Get-W04SnapshotTree $v.Snaps
        if ($Witness) {
            $saved=Get-W04SavedPlane $named[0] $name
            if ($saved -cne $Witness.Saved) { throw 'Saved thumbnail differs from original PNG prediction.' }
        }
    } elseif ($named.Count -or $parent -cne $source.Parent) { throw 'Not the original terminal parent.' }
    if ($Terminal) {
        # The realized VM and a Standard checkpoint are distinct CIM objects.
        # A host save dims the realized display just like the checkpoint display.
        $frame=Get-W04LiveFrame; $current=Get-W04PlaneHash $frame.ImageData
        if ($State -ceq 'Saved') {
            if ($current -cne $Witness.Saved) { throw 'Working saved thumbnail differs from original PNG prediction.' }
        } elseif ($current -cne $Witness.Live) { throw 'Live thumbnail differs from original PNG.' }
    }
    return @{VM=$v.VM; DVD=$v.DVD; Tree=$tree; Current=$current; Saved=$saved}
}

function Get-W04RetainedView($C,$D,[string]$State,[string]$Dvd,$Witness) {
    $v=Get-W04ActionView $C $D $State $Dvd $Witness $D.SavedChild
    if ($v.Tree -cne $D.SavedTree) { throw 'Verified inventory changed.' }; return $v
}

function Write-W04BenchPhase($C,$D,[string]$Phase,[string]$Body) {
    Assert-W04Authority $C
    return Write-W04Phase $C $D $Phase $Body
}

# Select the source once, before any intent. Never resume it to take a checkpoint
# or switch paths after a state change. A refused checkpoint spends the intent.
function Invoke-W04Preserve($C,$D,$Witness) {
    $dvd=$D.Source.DvdPath; $name="W04 investigation preserved $($D.Source.Run)"
    $state=[string](Get-VM -Id $benchId -ErrorAction Stop).State
    if ($state -cnotin 'Running','Saved' -or ($state -ceq 'Saved' -and $C.Version -ne 2)) { throw 'Terminal state not covered by the investigation plan.' }
    $origin=if ($state -ceq 'Saved') { 'savedSource' } else { 'live' }
    $v=Get-W04ActionView $C $D $state $dvd $Witness '' -Terminal
    $intent=Write-W04BenchPhase $C $D preserve-intent "$origin=$($v.Current)`nexpectedSaved=$($Witness.Saved)`npid=$PID`n"
    $v=Get-W04ActionView $C $D $state $dvd $Witness '' -Terminal
    Assert-W04Authority $C
    $ret=@(Checkpoint-VM -VM $v.VM -SnapshotName $name -Passthru -Confirm:$false -ErrorAction Stop)
    if ($ret.Count -ne 1 -or (Get-BenchGuid $ret[0].VMId) -cne $wcVm) { throw 'Uncorroborated checkpoint return.' }
    $child=Get-BenchGuid $ret[0].Id; $clock=[Diagnostics.Stopwatch]::StartNew()
    do {
        $v=Get-W04ActionView $C $D $state $dvd $Witness $child -Pending -Terminal
        if ($clock.Elapsed.TotalSeconds -ge 30) { throw 'Checkpoint not verified before timeout; intent spent.' }
        if (!$v) { Start-Sleep -Milliseconds 250 }
    } until ($v)
    $saved=Write-W04BenchPhase $C $D saved "intent=$intent`nchild=$child`ntree=$($v.Tree)`n$origin=$($v.Current)`nsaved=$($v.Saved)`n"
    $power=Write-W04BenchPhase $C $D poweroff-intent "saved=$saved`n"
    $v=Get-W04ActionView $C $D $state $dvd $Witness $child -Terminal
    # Both thumbnails were read after the inventory. Recheck the pointer and
    # tree under the exclusive bench lease; Hyper-V has no conditional discard.
    $fresh=Get-BenchView $state $dvd '' -FirstBoot -Post154View
    if ((Get-BenchGuid $fresh.VM.ParentSnapshotId) -cne $child -or (Get-W04SnapshotTree $fresh.Snaps) -cne $v.Tree) {
        throw 'Rollback inventory changed during terminal verification.'
    }
    Assert-W04Authority $C
    if ($state -ceq 'Saved') {
        # Hyper-V's -VMSnapshot parameter would destroy the rollback state.
        # Only the working VM can transition to Off here.
        $null=Remove-VMSavedState -VM $fresh.VM -Confirm:$false -ErrorAction Stop
    } else {
        $null=Stop-VM -VM $fresh.VM -TurnOff -Force -Confirm:$false -ErrorAction Stop
    }
    $v=Get-W04ActionView $C $D Off $dvd $Witness $child
    $null=Write-W04BenchPhase $C $D poweroff "intent=$power`nchild=$child`ntree=$($v.Tree)`nobserved=$([datetime]::UtcNow.Ticks)`n"
}

function Wait-W04Capture($C,$Clock,[int]$At) {
    Assert-W04Authority $C
    do {
        $remaining=[int][Math]::Ceiling($At*1000-$Clock.Elapsed.TotalMilliseconds)
        if ($remaining -gt 0) { Start-Sleep -Milliseconds ([Math]::Min(1000,$remaining)) }
    } while ($remaining -gt 0)
}

function Invoke-W04ColdBoot($C,$D,$Witness,[string]$Target,$Files) {
    $child=$D.SavedChild; $tree=$D.SavedTree; $old=$D.Source.DvdPath
    $null=Get-W04RetainedView $C $D Off $old $Witness
    $mount=Write-W04BenchPhase $C $D boot-intent "off=$($D.OffHash)`n"
    $v=Get-W04RetainedView $C $D Off $old $Witness
    Assert-W04Authority $C
    $null=Set-VMDvdDrive -VMDvdDrive $v.DVD -Path $Target -Confirm:$false -ErrorAction Stop
    $null=Get-W04RetainedView $C $D Off $Target $Witness
    $startIntent=Write-W04BenchPhase $C $D start-intent "mount=$mount`n"
    $v=Get-W04RetainedView $C $D Off $Target $Witness
    Assert-W04Authority $C
    $started=[datetime]::UtcNow; $clock=[Diagnostics.Stopwatch]::StartNew()
    $null=Start-VM -VM $v.VM -Confirm:$false -ErrorAction Stop
    $last=$started; $body="intent=$startIntent`nchild=$child`ntree=$tree`n"
    foreach ($at in 1,5,15) {
        Wait-W04Capture $C $clock $at
        $null=Get-W04RetainedView $C $D Running $Target $null
        Assert-W04Authority $C
        $before=[datetime]::UtcNow; $frame=Get-W04LiveFrame
        $end=if ($at -eq 1) { 5 } elseif ($at -eq 5) { 15 } else { 45 }
        if ($frame.CapturedUtc -isnot [datetime] -or $frame.CapturedUtc.Kind -ne 'Utc' -or $frame.CapturedUtc -lt $before -or
            $frame.CapturedUtc -le $last -or $frame.CapturedUtc -gt [datetime]::UtcNow -or $clock.Elapsed.TotalSeconds -ge $end) { throw 'Stale or late capture.' }
        $last=$frame.CapturedUtc; $path=Join-Path $C.Root "$($D.Row.Run).console-$at.png"
        Assert-W04Authority $C
        Save-HvConsoleFrame $frame $path
        Assert-WindowsCampaignProtection $path $C.Root
        $stream=Open-WindowsCampaignFile $path; $Files.Add($stream)
        if ($stream.Length -lt 1 -or $stream.Length -gt 16MB) { throw 'Invalid console PNG size.' }
        $body+="frame$at=$(Get-CampaignHash $stream)`n"
    }
    $null=Get-W04RetainedView $C $D Running $Target $Witness
    $null=Write-W04BenchPhase $C $D boot $body
}

function Invoke-W04BenchAction($C,$D) {
    $ErrorActionPreference='Stop'
    $benchId=[guid]'af1b9ae6-ff90-4d62-9aab-43cb3794bf97'; $benchName='HV-SVM-L1-A'
    $vmStore=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HvLabMachine-HV-SVM-L1-A'
    Assert-W04Authority $C
    if ($D.Action -cnotin 'Preserve','VerifyOff','Boot' -or $D.Row.Run -cnotmatch '\A[0-9a-f]{32}\z' -or $D.Source.Run -cnotmatch '\A[0-9a-f]{32}\z' -or
        $D.Row.Sha256 -cnotmatch '\A[0-9a-f]{64}\z' -or $D.Source.Media -cnotmatch '\A[0-9a-f]{64}\z' -or $D.Source.Media -ceq $D.Row.Sha256) { throw 'Invalid investigation decision.' }
    $root=[IO.Path]::GetDirectoryName($D.Source.FramePath)
    $base=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HvW04Investigations-A'
    if ($root -cne (Get-Post155Root) -and ([IO.Path]::GetDirectoryName($root) -cne $base -or [IO.Path]::GetFileName($root) -cnotmatch '\A[0-9a-f]{32}\z')) { throw 'Unexpected predecessor root.' }
    if ($D.Source.FramePath -cne (Join-Path $root "$($D.Source.Run).console-15.png") -or $D.Source.DvdPath -cne (Join-Path $root "media\$($D.Source.Media).iso")) { throw 'Unexpected predecessor artifact path.' }
    $files=[Collections.Generic.List[IDisposable]]::new()
    try {
        $null=Open-W04BenchPin $files $D.Source.DvdPath $root $D.Source.Media
        $png=Open-W04BenchPin $files $D.Source.FramePath $root $D.Source.Frame -Png
        $witness=Get-W04PngWitness $png
        if ($D.Action -ceq 'Preserve') { Invoke-W04Preserve $C $D $witness; return }
        if ($D.SavedPlane -cne $witness.Saved) { throw 'Prior Saved witness no longer matches original PNG.' }
        if ($D.Action -ceq 'VerifyOff') {
            $proc=[Diagnostics.Process]::GetCurrentProcess()
            try { $start=$proc.StartTime.ToUniversalTime().Ticks } finally { $proc.Dispose() }
            if ($PID -eq $D.ApplyPid -or $start -le $D.Observed) { throw 'Verification requires a fresh process after the recorded poweroff.' }
            $null=Get-W04RetainedView $C $D Off $D.Source.DvdPath $witness
            $null=Write-W04BenchPhase $C $D off "poweroff=$($D.PowerHash)`nchild=$($D.SavedChild)`ntree=$($D.SavedTree)`npid=$PID`nstart=$start`nverified=$([datetime]::UtcNow.Ticks)`n"
            return
        }
        $target=Join-Path $C.Root "media\$($D.Row.Sha256).iso"
        $null=Open-W04BenchPin $files $target $C.Root $D.Row.Sha256
        Invoke-W04ColdBoot $C $D $witness $target $files
    } finally { foreach ($f in $files) { $f.Dispose() } }
}
