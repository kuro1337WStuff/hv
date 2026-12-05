#Requires -Version 5.1
# Exercise the protected-entry predicates without installing into Program Files or loading Hyper-V.
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
$entry=Join-Path $PSScriptRoot '..\Invoke-StockDisklessTrial.ps1'
$tokens=$null; $errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($entry,[ref]$tokens,[ref]$errors)
if ($errors.Count) { throw $errors[0] }
foreach ($name in 'Assert-StockAcl','Assert-StockProtectedItem','Open-StockFile','Get-StockHash') {
    $fn=$ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -ceq $name },$false)
    . ([scriptblock]::Create($fn.Extent.Text))
}
function Test-Permissions([string]$Sddl,[bool]$ForReceipts,[bool]$Accept) {
    $acl=[Security.AccessControl.DirectorySecurity]::new(); $acl.SetSecurityDescriptorSddlForm($Sddl)
    $passed=$true
    try { Assert-StockAcl $acl 'test descriptor' $ForReceipts } catch { $passed=$false }
    if ($passed -ne $Accept) { throw "Unexpected custody decision for $Sddl" }
}
$base='O:BAG:SYD:P(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)'
$owner='(A;OICI;RC;;;OW)'
Test-Permissions ($base+$owner) $true $true
Test-Permissions ($base+$owner+'(A;OICI;FR;;;BU)') $true $true
Test-Permissions $base $false $true
Test-Permissions $base $true $false
Test-Permissions ($base+'(A;CI;RC;;;OW)') $true $false
foreach ($right in 'FW','WD','WO','DC','GA') { Test-Permissions ($base+$owner+"(A;OICI;$right;;;BU)") $true $false }
Test-Permissions (($base+$owner).Replace('O:BA','O:BU')) $true $false
Test-Permissions ($base+'(A;OICI;FA;;;OW)') $true $false

$dir=[IO.Directory]::CreateDirectory([IO.Path]::Combine([IO.Path]::GetTempPath(),[guid]::NewGuid().ToString('N'))).FullName
$path=[IO.Path]::Combine($dir,'sample.bin'); $handles=[Collections.Generic.List[IO.FileStream]]::new()
try {
    [IO.File]::WriteAllBytes($path,[byte[]](0x61,0x62,0x63))
    # Use the real reader and FileShare mask in an ordinary-user temp folder; only
    # expected path ownership is substituted after testing the actual ACL predicate above.
    function Assert-StockProtectedItem([string]$Path,[bool]$Directory,[bool]$Receipts=$false) {
        if ($Path -cne $script:path -or $Directory -or $Receipts) { throw 'Unexpected fixture path.' }
    }
    $s=Open-StockFile $path
    $sha=[Security.Cryptography.SHA256]::Create()
    try { $h=Get-StockHash ($sha.ComputeHash($s)) } finally { $sha.Dispose() }
    if ($h -cne 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad' -or $handles.Count -ne 1) { throw 'Wrong locked input.' }
    $writer=$null; try { $writer=[IO.File]::Open($path,'Open','Write','ReadWrite') } catch [IO.IOException] {}
    if ($writer) { $writer.Dispose(); throw 'Competing writer was admitted.' }
    $renamed=$false; try { [IO.File]::Move($path,$path+'.other'); $renamed=$true } catch [IO.IOException] {}
    if ($renamed) { throw 'Admitted media could be replaced.' }
    $s.Dispose(); [IO.File]::Move($path,$path+'.other')
    'PASS: protected ACL decisions and actual NTFS media write/rename exclusion.'
} finally { foreach ($h in $handles) { $h.Dispose() }; [IO.Directory]::Delete($dir,$true) }
