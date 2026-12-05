#Requires -Version 5.1
# Internal functions for the protected, attended first stock-firmware attempt.

function Write-StockRecord([string]$Directory,[string]$File,$Fields) {
    $bytes = [Text.Encoding]::UTF8.GetBytes(($Fields | ConvertTo-Json -Depth 4 -Compress) + "`n")
    $stream = [IO.File]::Open([IO.Path]::Combine($Directory,$File),'CreateNew','Write','None')
    try { $stream.Write($bytes,0,$bytes.Length); $stream.Flush($true) } finally { $stream.Dispose() }
}

function Assert-StockTrialOpen($Plan,[string]$Root) {
    if ([DateTimeOffset]::UtcNow -ge $Plan.ExpiresUtc) { throw 'Release expired; do not retry a spent attempt.' }
    # GetFileSystemEntries fails on an unreadable root instead of treating it as no veto.
    if ([IO.Directory]::GetFileSystemEntries($Root,'STOP').Length) { throw 'Stock operator STOP is present.' }
}

function Assert-StockHostCapacity([string]$Store) {
    $os = Get-CimInstance -ClassName Win32_OperatingSystem -Property FreePhysicalMemory -ErrorAction Stop
    $drive = [IO.DriveInfo]::new([IO.Path]::GetPathRoot($Store))
    if ([uint64]$os.FreePhysicalMemory * 1KB -lt 22GB -or $drive.DriveType -ne 'Fixed' -or $drive.AvailableFreeSpace -lt 16GB) {
        throw 'Requires 22 GiB available RAM and 16 GiB free on the fixed stock store volume.'
    }
}

function Invoke-StockDisklessAttempt($Plan,[string]$Digest,[string]$Root,[string]$Store,[string]$Iso) {
    # Caller holds read-only handles excluding writers/deleters on the approved plan and ISO.
    # Only the native foreground entry calls this. Names are fixed; no script, VM target,
    # or path comes from release content except a validated ISO digest in the filename.
    $records = [IO.Path]::Combine($Root,'evidence')
    $empty = [guid]::Empty
    $point = 'stock-diskless-' + $Plan.RunId
    Assert-StockTrialOpen $Plan $Root
    $view = Get-StockDisklessMachine -VmId $Plan.VmId -Store $Store -DvdPath '' -CheckpointId $empty -State Off
    $dvdId = $view.DVD.Id
    if ([IO.Directory]::GetFileSystemEntries($records).Length) { throw 'First stock attempt evidence already exists. Do not repeat.' }
    if ((Read-Host "Type $($Plan.RunId) to spend this diskless attempt") -cne $Plan.RunId) { throw 'Not confirmed; no attempt spent.' }

    # Two operators can review and confirm simultaneously. Only the create-new intent
    # winner may issue any mutating command; a truncated intent also permanently spends it.
    $stamp = { [DateTimeOffset]::UtcNow.ToString('o') }
    $view = Get-StockDisklessMachine -VmId $Plan.VmId -Store $Store -DvdPath '' -CheckpointId $empty -State Off
    if ($view.DVD.Id -ne $dvdId) { throw 'Stock DVD changed during confirmation.' }
    Assert-StockHostCapacity $Store
    Assert-StockTrialOpen $Plan $Root
    Write-StockRecord $records '01-intent.json' ([ordered]@{utc=(& $stamp); run=$Plan.RunId; vm=$Plan.VmId.ToString(); dvd=$dvdId; plan=$Digest; runner=$Plan.RunnerSha256; source=$Plan.SourceCommit; iso=$Plan.IsoSha256; efi=$Plan.EfiSha256; code=$Plan.CodeSha256; vars=$Plan.VarsSha256; snapshotName=$point; preflight='Off, diskless, first DVD empty'})
    try {
        Assert-StockTrialOpen $Plan $Root
        $snap = @(Checkpoint-VM -VM $view.VM -SnapshotName $point -Confirm:$false -Passthru -ErrorAction Stop)
        if ($snap.Count -ne 1 -or $snap[0].Name -cne $point -or !$snap[0].Id -or [guid]$snap[0].Id -eq $empty) { throw 'Checkpoint result did not identify the issued snapshot.' }
        $id = [guid]$snap[0].Id
        Write-StockRecord $records '02-checkpoint.json' ([ordered]@{utc=(& $stamp); id=$id.ToString(); name=$point})
        # Hyper-V can publish the new parent before listing its snapshot. Wait only
        # on the old, empty inventory. Never issue another checkpoint, or poll drift.
        $timer = [Diagnostics.Stopwatch]::StartNew()
        do {
            $tree = @(Get-VMSnapshot -VM $view.VM -ErrorAction Stop)
            if ($tree.Count) {
                if ($tree.Count -ne 1 -or $tree[0].Id -ne $id) { throw 'Unexpected checkpoint inventory; do not mount.' }
                break
            }
            if ($timer.Elapsed.TotalSeconds -ge 5) { throw 'Checkpoint not visible; retain partial attempt.' }
            Start-Sleep -Milliseconds 100
        } while ($true)
        $view = Get-StockDisklessMachine -VmId $Plan.VmId -Store $Store -DvdPath '' -CheckpointId $id -State Off
        if ($view.DVD.Id -ne $dvdId) { throw 'Stock DVD changed after checkpoint.' }
        Assert-StockTrialOpen $Plan $Root
        Set-VMDvdDrive -VMDvdDrive $view.DVD -Path $Iso -ErrorAction Stop
        Write-StockRecord $records '03-dvd.json' ([ordered]@{utc=(& $stamp); iso=$Plan.IsoSha256})
        $view = Get-StockDisklessMachine -VmId $Plan.VmId -Store $Store -DvdPath $Iso -CheckpointId $id -State Off
        if ($view.DVD.Id -ne $dvdId) { throw 'Stock DVD changed after mount.' }
        Assert-StockHostCapacity $Store
        Assert-StockTrialOpen $Plan $Root
        $beforeStart = [DateTimeOffset]::UtcNow
        Start-VM -VM $view.VM -ErrorAction Stop
        Write-StockRecord $records '04-start.json' ([ordered]@{requested=$beforeStart.ToString('o'); returned=(& $stamp); vm=$Plan.VmId.ToString()})
        if ((Read-Host 'Observe the dedicated VM. Type CAPTURE at the firmware terminal; anything else retains this partial attempt') -cne 'CAPTURE') { throw 'No terminal capture requested.' }
        # Evidence read only from here, even if release expired. No console input,
        # automatic power-off, eject, restore, retry, or verdict from pixels.
        $observed = Get-VM -Id $Plan.VmId -ErrorAction Stop
        $view = Get-StockDisklessMachine -VmId $Plan.VmId -Store $Store -DvdPath $Iso -CheckpointId $id -State ([string]$observed.State)
        if ($view.DVD.Id -ne $dvdId) { throw 'Stock DVD changed before observation.' }
        if ($observed.State -eq 'Off') {
            Write-StockRecord $records '05-off.json' ([ordered]@{utc=(& $stamp); state='Off'; guestVerdict='unobserved'})
            return 'Off before capture; guest outcome unobserved.'
        }
        $frame = Get-HvConsoleFrame -VmId $Plan.VmId -AllowPending
        if ($null -eq $frame) {
            Write-StockRecord $records '05-frame-pending.json' ([ordered]@{utc=(& $stamp); provider=4096; guestVerdict='no frame'})
            if ((Read-Host 'Thumbnail pending without a job handle. Type CAPTURE for one fresh read of this same VM; no boot will be repeated') -cne 'CAPTURE') { throw 'No completed console frame.' }
            $view = Get-StockDisklessMachine -VmId $Plan.VmId -Store $Store -DvdPath $Iso -CheckpointId $id -State Running
            if ($view.DVD.Id -ne $dvdId) { throw 'Stock DVD changed before fresh capture.' }
            $frame = Get-HvConsoleFrame -VmId $Plan.VmId
        }
        if ($frame.VmId -ne $Plan.VmId -or $frame.CapturedUtc.ToUniversalTime() -lt $beforeStart.UtcDateTime) { throw 'Console frame does not belong to this VM and time window.' }
        $png = [IO.Path]::Combine($records,'05-console.png')
        Save-HvConsoleFrame -Frame $frame -Path $png
        $hash = (Get-FileHash -LiteralPath $png -Algorithm SHA256 -ErrorAction Stop).Hash.ToLowerInvariant()
        Write-StockRecord $records '06-capture.json' ([ordered]@{utc=$frame.CapturedUtc.ToUniversalTime().ToString('o'); sha256=$hash; guestVerdict='requires independent review'})
        return 'Captured stock console; guest outcome requires independent review. VM unchanged after capture.'
    } catch {
        # The intent is never removed. An already-issued external operation can have
        # completed even when its receipt is missing. Do not reconstruct or replay it.
        Write-StockRecord $records 'stopped.json' ([ordered]@{utc=(& $stamp); reason=$_.Exception.Message})
        throw
    }
}
