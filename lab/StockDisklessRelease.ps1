#Requires -Version 5.1
# Data parser only. Supply the independent operator digest, not a digest from the plan.
function Read-StockDisklessRelease {
    param(
        [Parameter(Mandatory)][byte[]] $Bytes,
        [Parameter(Mandatory)][string] $PlanSha256,
        [Parameter(Mandatory)][DateTimeOffset] $NowUtc
    )

    if ($Bytes.Length -eq 0 -or $Bytes.Length -gt 2048) { throw 'Invalid release byte length.' }
    if ($PlanSha256 -cnotmatch '\A[0-9a-f]{64}\z') { throw 'Invalid operator plan digest.' }
    $sha = [Security.Cryptography.SHA256]::Create()
    try { $digest = [BitConverter]::ToString($sha.ComputeHash($Bytes)).Replace('-', '').ToLowerInvariant() }
    finally { $sha.Dispose() }
    if ($digest -cne $PlanSha256) { throw 'Release bytes do not match the operator plan digest.' }

    # ASCII decoding maps non-ASCII bytes to '?', which occurs nowhere in this grammar.
    $grammar = '\Astock-ovmf-diskless-v1\n' +
        'run_id=(?<run>[0-9a-f]{32})\n' +
        'vm_id=(?<vm>[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})\n' +
        'expires_utc=(?<expiry>[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z)\n' +
        'runner_sha256=(?<runner>[0-9a-f]{64})\n' +
        'iso_sha256=(?<iso>[0-9a-f]{64})\n' +
        'efi_sha256=(?<efi>[0-9a-f]{64})\n' +
        'code_sha256=(?<code>[0-9a-f]{64})\n' +
        'vars_sha256=(?<vars>[0-9a-f]{64})\n' +
        'source_commit=(?<source>[0-9a-f]{40})\n\z'
    $fields = [regex]::Match([Text.Encoding]::ASCII.GetString($Bytes), $grammar)
    if (-not $fields.Success) { throw 'Release is not canonical stock-ovmf-diskless-v1 data.' }
    $g = $fields.Groups
    $vm = [guid]::ParseExact($g['vm'].Value, 'D')
    if ($vm -eq [guid]::Empty -or [guid]::ParseExact($g['run'].Value, 'N') -eq [guid]::Empty) {
        throw 'Empty release identifier.'
    }
    $expiry = [DateTimeOffset]::ParseExact($g['expiry'].Value, "yyyy-MM-dd'T'HH:mm:ss'Z'",
        [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::AssumeUniversal)
    $remaining = $expiry - $NowUtc
    if ($remaining -le [TimeSpan]::Zero -or $remaining -gt [TimeSpan]::FromHours(24)) {
        throw 'Release must expire within the next 24 hours.'
    }
    if ($g['code'].Value -cne '0d8702e744ae752ba72454a42613df0bf82c5a8831fd6ee52e3c55fa5ea4cfdf' -or
        $g['vars'].Value -cne '5d2ac383371b408398accee7ec27c8c09ea5b74a0de0ceea6513388b15be5d1e') {
        throw 'Guest flash is not the pinned stock OVMF pair.'
    }
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($key in 'runner', 'iso', 'efi', 'code', 'vars') {
        $value = $g[$key].Value
        if ($value -cmatch '\A0{64}\z' -or -not $seen.Add($value)) { throw 'Empty or duplicate artifact SHA256.' }
    }
    if ($g['source'].Value -cmatch '\A0{40}\z') { throw 'Empty source commit.' }

    [pscustomobject]@{
        RunId = $g['run'].Value; VmId = $vm; ExpiresUtc = $expiry
        RunnerSha256 = $g['runner'].Value
        IsoSha256 = $g['iso'].Value; EfiSha256 = $g['efi'].Value
        CodeSha256 = $g['code'].Value; VarsSha256 = $g['vars'].Value; SourceCommit = $g['source'].Value
    }
}
