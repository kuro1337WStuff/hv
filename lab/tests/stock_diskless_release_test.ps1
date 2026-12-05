#Requires -Version 5.1
# From the checkout root: powershell.exe -NoProfile -File lab\tests\stock_diskless_release_test.ps1
# In-memory fixtures only; never read or create an installed plan or contact a VM.
$ErrorActionPreference = 'Stop'
$PSModuleAutoLoadingPreference = 'None'
. ([IO.Path]::Combine([IO.Path]::GetDirectoryName($PSScriptRoot), 'StockDisklessRelease.ps1'))

function Get-TestDigest([byte[]] $Data) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { [BitConverter]::ToString($sha.ComputeHash($Data)).Replace('-', '').ToLowerInvariant() }
    finally { $sha.Dispose() }
}
function Assert-Rejected([string] $Case, [byte[]] $Data, [string] $Digest, [string] $ExpectedError) {
    try { $null = Read-StockDisklessRelease -Bytes $Data -PlanSha256 $Digest -NowUtc $now }
    catch {
        if ($ExpectedError -and $_.Exception.Message -cne $ExpectedError) { throw }
        return
    }
    throw "Accepted $Case"
}

$ascii = [Text.Encoding]::ASCII
$now = [DateTimeOffset]::new(2000, 1, 1, 12, 0, 0, [TimeSpan]::Zero)
$run = '44bd24623077454d84842227b2b6e9c9'
$vm = 'cd17692c-46d5-497b-a692-debcb5075df1'
$expiryText = '2000-01-02T12:00:00Z' # Inclusive upper bound.
$iso = 'a' * 64
$efi = 'b' * 64
$code = '0d8702e744ae752ba72454a42613df0bf82c5a8831fd6ee52e3c55fa5ea4cfdf'
$vars = '5d2ac383371b408398accee7ec27c8c09ea5b74a0de0ceea6513388b15be5d1e'
$source = 'c' * 40
$runner = 'e' * 64
$text = (@('stock-ovmf-diskless-v1', "run_id=$run", "vm_id=$vm", "expires_utc=$expiryText",
    "runner_sha256=$runner",
    "iso_sha256=$iso", "efi_sha256=$efi", "code_sha256=$code", "vars_sha256=$vars", "source_commit=$source", '') -join "`n")
$data = $ascii.GetBytes($text)
$digest = Get-TestDigest $data
$items = @(Read-StockDisklessRelease -Bytes $data -PlanSha256 $digest -NowUtc $now)
if ($items.Count -ne 1) { throw 'Expected exactly one parsed object.' }
$r = $items[0]
if (($r.PSObject.Properties.Name -join ',') -cne 'RunId,VmId,ExpiresUtc,RunnerSha256,IsoSha256,EfiSha256,CodeSha256,VarsSha256,SourceCommit' -or
    $r.RunId -isnot [string] -or $r.RunId -cne $run -or $r.VmId -isnot [guid] -or $r.VmId -ne [guid]$vm -or
    $r.ExpiresUtc -isnot [DateTimeOffset] -or $r.ExpiresUtc.Offset -ne [TimeSpan]::Zero -or $r.ExpiresUtc -ne $now.AddDays(1) -or
    $r.RunnerSha256 -cne $runner -or
    $r.IsoSha256 -cne $iso -or $r.EfiSha256 -cne $efi -or $r.CodeSha256 -cne $code -or
    $r.VarsSha256 -cne $vars -or $r.SourceCommit -cne $source) { throw 'Unexpected parsed release fields.' }

# Still syntactically valid, still pinned stock flash; only the independent digest catches this edit.
$mismatch = 'Release bytes do not match the operator plan digest.'
Assert-Rejected 'changed ISO with original digest' ($ascii.GetBytes($text.Replace($iso, ('d' * 64)))) $digest $mismatch
Assert-Rejected 'changed runner with original digest' ($ascii.GetBytes($text.Replace($runner, ('f' * 64)))) $digest $mismatch
Assert-Rejected 'mismatch before interpreting malformed text' ($ascii.GetBytes('#')) $digest $mismatch
Assert-Rejected 'uppercase operator digest' $data $digest.ToUpperInvariant()
Assert-Rejected 'short operator digest' $data $digest.Substring(1)

# Recompute the digest so each case tests the grammar or semantic policy, not a stale checksum.
$badText = [ordered]@{
    'unrecognized header' = $text.Replace('stock-ovmf-diskless-v1', 'stock-ovmf-diskless-v2')
    'missing runner' = $text.Replace("runner_sha256=$runner`n", '')
    'uppercase runner digest' = $text.Replace($runner, $runner.ToUpperInvariant())
    'short runner digest' = $text.Replace($runner, $runner.Substring(1))
    'zero runner digest' = $text.Replace($runner, ('0' * 64))
    'duplicate runner and ISO' = $text.Replace($runner, $iso)
    'CRLF' = $text.Replace("`n", "`r`n")
    'missing final LF' = $text.Substring(0, $text.Length - 1)
    'trailing LF' = $text + "`n"
    'trailing NUL' = $text + [char]0
    'comment' = "# release`n" + $text
    'oversize' = $text + ('x' * 2048)
    'extra path' = $text + "path=C:\test.iso`n"
    'extra script' = $text + "script=Do-Not-Run`n"
    'duplicate field' = $text + "iso_sha256=$iso`n"
    'missing field' = $text.Replace("efi_sha256=$efi`n", '')
    'reordered fields' = $text.Replace("iso_sha256=$iso`nefi_sha256=$efi", "efi_sha256=$efi`niso_sha256=$iso")
    'uppercase key' = $text.Replace('run_id=', 'RUN_ID=')
    'path run ID' = $text.Replace($run, '..\unsafe')
    'zero run ID' = $text.Replace($run, ('0' * 32))
    'uppercase run ID' = $text.Replace($run, $run.ToUpperInvariant())
    'braced VM ID' = $text.Replace($vm, ('{' + $vm + '}'))
    'uppercase VM ID' = $text.Replace($vm, $vm.ToUpperInvariant())
    'zero VM ID' = $text.Replace($vm, [guid]::Empty.ToString('D'))
    'expired' = $text.Replace($expiryText, '2000-01-01T11:59:59Z')
    'expires at now' = $text.Replace($expiryText, '2000-01-01T12:00:00Z')
    'over 24 hours' = $text.Replace($expiryText, '2000-01-02T12:00:01Z')
    'invalid calendar date' = $text.Replace($expiryText, '2000-01-00T12:00:00Z')
    'fractional expiry' = $text.Replace($expiryText, '2000-01-02T12:00:00.0Z')
    'numeric timezone' = $text.Replace($expiryText, '2000-01-02T12:00:00+00:00')
    'different stock CODE' = $text.Replace($code, ('1' * 64))
    'different stock VARS' = $text.Replace($vars, ('2' * 64))
    'zero ISO' = $text.Replace($iso, ('0' * 64))
    'duplicate ISO and EFI' = $text.Replace($efi, $iso)
    'duplicate EFI and CODE' = $text.Replace($efi, $code)
    'uppercase EFI' = $text.Replace($efi, $efi.ToUpperInvariant())
    'zero source' = $text.Replace($source, ('0' * 40))
    'short source' = $text.Replace($source, $source.Substring(1))
    'uppercase source' = $text.Replace($source, $source.ToUpperInvariant())
}
foreach ($case in $badText.GetEnumerator()) {
    $bad = $ascii.GetBytes($case.Value)
    Assert-Rejected $case.Key $bad (Get-TestDigest $bad)
}
$bom = [byte[]](@(0xef, 0xbb, 0xbf) + $data)
Assert-Rejected 'UTF-8 BOM' $bom (Get-TestDigest $bom)
$nonAscii = [byte[]]$data.Clone()
$nonAscii[$text.IndexOf($run)] = 0xff
Assert-Rejected 'non-ASCII byte' $nonAscii (Get-TestDigest $nonAscii)
'Stock diskless release: exact bytes, typed fields, bounded UTC expiry, pinned flash and identifiers checked.'
